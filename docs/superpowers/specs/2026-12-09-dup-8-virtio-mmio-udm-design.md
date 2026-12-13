# DUP-8 VirtIO-MMIO UDM 传输适配器设计

## 目标

[路线图 DUP-8](../../../docs/roadmap.md) 要求将 VirtIO-MMIO 的 UDM 适配、槽位枚举和注册从块驱动上提。现有 `kernel/driver/virtio_mmio.c` 已供块和网卡复用寄存器、状态、队列和中断原语。本次在此基础上提供可按 VirtIO device ID 调用的启动期扫描入口，由真实的 `virtio_driver` 经 VirtIO bus 匹配。DUP-5 可用这个入口迁移网卡，届时再迁移现有网卡的特性协商、IRQ 和 DMA 生命周期。

## 落位与启动契约

- 低层和 UDM MMIO 适配均放在 `kernel/driver/virtio_mmio.c`，公用声明放在 `kernel/include/driver/virtio_mmio.h`。共享现有端口只需一处拥有寄存器约定。另建 `kernel/bus/virtio/mmio.c` 可隔离 UDM 依赖，但会拆开同一传输的两套接口。VirtIO bus 核心继续提供传输无关的注册、匹配及 probe 分发。
- 采用按 ID 扫描的启动入口。参数为 device ID、UDM 名称前缀和最大成功绑定数，调用者在 BSP 串行启动阶段注册匹配驱动后，对该设备类型调用一次。块驱动传 `VIRTIO_DEV_BLK`、`"virtio_blk"`、4。保留 `virtio-blk` 的 `SUBSYS_PHASE_STORAGE` 与 `device-boot` 依赖，沿用 `device-boot` 的 block core 初始化。全槽位无条件注册会提前发布当前由网卡路径单独管理的设备，也会改变 Inspect 结果和匹配时序。
- 入口按现有 arch 槽位顺序工作。零槽位直接成功，无需映射。先调用 `arch_virtio_mmio_map_early()`，映射失败原样返回，随后逐个调用 `arch_virtio_mmio_slot_get()`。槽位读取失败结束扫描。以只读 probe 过滤 magic、目标 ID 和版本 1/2。空槽、坏 magic、其他类型和不支持的版本均跳过，且不分配设备对象、不写状态或队列寄存器。
- 合格槽位由适配器构造 `virtio_device`，写入实际的 device ID、VendorID 和 `0x200` 字节 MMIO 资源。有非零 IRQ 时同时发布 IRQ 资源。UDM 名称使用前缀加成功绑定序号（从 0 开始）。调用 `virtio_device_register()` 后用 `bus_bind_device()` 绑定当前设备，直接处理该次 probe 结果。此调用只在启动期使用，驱动必须在扫描前注册。
- scan 成功绑定一个设备才增加序号。安全失败撤销注册，继续扫描且复用名称序号。映射错误、适配器分配或注册失败、probe 的 `-ENOMEM` 立即上报，已绑定的设备保留。若 probe 返回 `DEVICE_UNSAFE` 或已设置隔离状态，适配器保留设备注册、必要时用 `device_quarantine()` 补齐隔离标志并标记 `DEV_FAILED` 与 `last_error = DEVICE_UNSAFE`，随后停扫并返回 `DEVICE_UNSAFE`。保留已有 retained owner。块初始化是非可选 STORAGE 节点，致命错误会阻止生产启动进入 shell，保留失败对象用于启动诊断或宿主检查。成功数达到限额即停扫。
- `virtio_blk_init()` 保留现有一次性 guard。x86 无 MMIO 槽位时经弱 arch hook 自然返回，PCI 路径照常。aarch64 的 DTB、早期映射及网卡 IRQ/轮询路径保持现状。

## 传输与块驱动的所有权

- 适配器按合格槽位分配对象，持有 `virtio_device`、`virtio_mmio_dev` 与完整槽位描述。`transport_priv` 指向适配器自己的状态。通过检查传输表身份的 MMIO accessor 将寄存器状态和只读槽位描述借给驱动，有效期随设备引用。由共享层承载现有的八个 transport op。配置读写保持逐字节访问，并以减法校验请求完全落在 `[0x100, 0x200)`，越界、空 buffer 返回 `-EINVAL`。对 v1 只访问低 32 位特性，v2 保留双字读写和 `FEATURES_OK` 读回。
- 设备初始化引用在成功注册后交给 UDM，注册前失败由适配器 `device_put()`，安全 probe 失败由 `virtio_device_unregister()` 丢掉注册引用，最后一个引用释放适配器对象。隔离对象保留。DMA 复位确认和页回收属于类驱动。
- 块驱动在 `virtio_blk_udm_probe()` 取 MMIO 状态，非 MMIO transport 返回 `-ENODEV`。用 `device.driver_data` 关联块私有状态，将现有 v1/v2 块特性协商移到 probe 内，在发布队列前完成。保持原来的复位后一次写入 ACKNOWLEDGE|DRIVER、v1 接受零可选特性、v2 只接受 VERSION_1 并检查 FEATURES_OK。继续沿用已实现的队列和 I/O，块设备仍以 firmware 槽位顺序生成 `hda` 至 `hdd`，保留 class、devfs 和根盘选择行为。块 backend 一经发布即占用名称和私有槽。沿用现有 class 绑定失败策略，记录告警并保留已发布的 backend，probe 仍返回成功，后续启动路径仍能发现磁盘。
- 块私有状态用四个静态启动期槽位保存，已发布过的后端指针可在块设备表内长期存在。probe 先检查容量，再初始化下一个私有槽。只有成功发布块盘才递增计数。安全失败清除 driver_data 和临时状态，隔离失败保留状态且不再继续扫描。通用 UDM 卸载也能调用 remove。块读写和 remove 共用现有块锁，读写在锁内检查 ready，remove 先等在途传输完成、再在锁内撤销 ready 并执行 bounded reset。确认复位后归还 DMA 页并清除 MMIO 引用，已发布过的块私有槽仍保持有效，旧后端的读写返回 `-ENODEV`。未确认复位时由块驱动调用 `device_quarantine()`，保留关联状态和 DMA 内存。保留现有启动期存储模型，运行期块盘热拔插支持不在 DUP-8 范围。
- 队列 setup 已有失败回滚，包括 legacy 先撤 PFN 再归还已发布的 ring。block backend 注册失败后先复位并确认，再释放页并继续。若复位超时，返回 `DEVICE_UNSAFE`，保留 MMIO、块状态与 DMA，后续槽位不可被触碰。

## 验收

1. `virtio_blk.c` 只实现块驱动及其启动接线，无 transport ops、arch 槽位遍历、VirtIO 设备注册或 bus bind 调用。
2. 既有 `test_udm_buses` 通过。扩展 `test_virtio_blk_udm` 覆盖 v1/v2、跳槽和同名序号复用、无槽和映射失败、内存不足停扫、已发布 DMA 的安全回滚与隔离、卸载后旧 backend I/O 的错误返回。以注册在 VirtIO bus 的最小非块驱动验证同一入口可绑定其他 ID，捕捉错误匹配和寄存器写入。
3. 在 aarch64 QEMU virt 上用实际 `virtio-blk-device` 正常引导。串口 shell 读取 `/proc/devices`，同一快照须看到 `root_diag stage=mounted ... disk=hda part=hda2 err=0`，以及 `name=virtio_blk0 bus=virtio class=block driver=virtio-blk state=bound` 和其 MMIO 资源。用已有 `test-aarch64-pcie` 的 `ecam-virt` 和 `no-ecam` 生产拓扑收集并自动校验这段证据。
4. x86_64 QEMU 启动冒烟验证零槽位兼容性，aarch64 网卡既有 E2E 验证共享低层零回归。测试命令和仓库测试登记留在 plan。
