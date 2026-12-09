# DUP-8 VirtIO-MMIO UDM Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans. Track implementation steps with the checkboxes.

**目标**　让共享 VirtIO-MMIO 层枚举与绑定 UDM 设备，块驱动只承担块盘功能与启动接线。

**架构**　保留 VirtIO bus 匹配流程，在共享 MMIO 层为每个槽位持有传输和设备资源，通过单设备 bind 返回精确的 probe 结果。块驱动借用 MMIO 状态并独立持有 DMA 和块盘状态。

**技术栈**　OS01 内核 C、现有 UDM 和 hosttests、Python QEMU runner。

**Spec**　[已评审的 DUP-8 spec](../specs/2026-12-09-dup-8-virtio-mmio-udm-design.md)。

## 全局约束

- BSP 启动期串行，先注册匹配驱动，再按 ID 调用一次扫描。块侧传 `VIRTIO_DEV_BLK`、`"virtio_blk"`、4，保持 `SUBSYS_PHASE_STORAGE` 依赖 `device-boot`。
- 保留 v1 和 v2 块协商、队列及 512 字节扇区行为。块盘名称 `hda` 至 `hdd`，Inspect 名称 `virtio_blk0` 至 `virtio_blk3`，按成功绑定的槽位顺序分配。
- 复位未经确认时保留 DMA 及传输对象。仓库已有 aarch64 DTB 早期映射和网卡 IRQ/轮询入口，网卡迁移交给 DUP-5。
- 全部命令从仓库根目录执行。新鲜验收工作树先用 `make PROFILE=x86_64-clang lib` 初始化宿主测试依赖。两处仓库文档归档 `docs/superpowers/` 和 `docs/archive/` 只读。

## 评审重点

- 混合类型槽位和匹配边界。空槽、坏 magic、未知版本、读取断点和非目标类型均不得触发 MMIO 写入或错误 probe。
- 配置空间末尾与大偏移。偏移 `0xff` 的单字节有效，跨过窗口及整数溢出请求返回 `-EINVAL`。
- 适配器与块后端所有权。失败 probe 期间取得的 UDM 引用可延长传输对象寿命，已卸载的块后端读写返回 `-ENODEV`。
- 扫描错误与 DMA。普通失败可继续，内存不足与任一隔离信号停扫。复位先于已发布 DMA 的释放。
- 真实根盘归属。QEMU 的 PCI 枚举通过、shell 出现或命令被回显，都不足以证明 VirtIO 根盘由预期驱动挂载。

## 任务 1　共享适配器与通用扫描

**文件**

- 修改 `kernel/driver/virtio_mmio.c`、`kernel/include/driver/virtio_mmio.h`。
- 扩展 `hosttests/cases/test_virtio_blk_udm.c`，沿用 `hosttests/mk/drivers.mk` 现有 `LINK_GROUP_virtio-blk-udm`。该组已链接真实 MMIO、VirtIO bus、device core 和块驱动，无需增加编译单元。

**接口**

```c
int virtio_mmio_scan(uint32_t device_id, const char *name_prefix,
                     uint32_t max_bound);
struct virtio_mmio_dev *virtio_mmio_from_device(struct virtio_device *vdev);
const struct arch_virtio_mmio_slot *
virtio_mmio_slot_from_device(struct virtio_device *vdev);
```

- [ ] **先扩充测试。** 在 `test_virtio_blk_udm.c` 注册仅匹配 `VIRTIO_DEV_NET` 的测试驱动。保持块驱动 fixture 原有 probe。测试共享扫描 `virtio_mmio_scan(VIRTIO_DEV_NET, "virtio_test", 1)`，设置空槽、坏 magic、v3、合法块、合法网卡和第二个合法网卡。断言只 probe 一次、只有 `virtio_test0`、VendorID 为 `0x554d4551`、MMIO 资源大小为 `0x200`、IRQ 等于槽位值且 metadata 保留 trigger/coherency/qemu_virt。对未绑定槽比较寄存器数组。再用合法零 IRQ 槽断言无 IRQ 资源。扩大 mock register 数组到 `0x200 / 4`，为 fake map/get 加计数、错误注入与完整槽位赋值。
- [ ] **添加错误和引用断言。** 零槽位断言返回 0 且不调用 map；map 失败 `-EIO` 原样返回且不调用 get；中途 get 的 `-ENOENT` 停止且返回 0。预填 `DEVICE_MAX_DEVICES` 个 UDM 对象，注册失败断言 `-ENOMEM`，零 probe 且无新增设备。测试 probe 先用 `device_get()` 保留引用再返回 `-EIO`，扫描后通过持有的引用检查传输仍有效，随后 `device_put()`，同时断言后继可复用 `virtio_test0`。分别测试 probe 仅返回 `DEVICE_UNSAFE`、仅通过 `device_quarantine()` 设置隔离并返回 `-EIO`，两者均断言返回 `DEVICE_UNSAFE`、对象仍在 registry、`state == DEV_FAILED`、`last_error == DEVICE_UNSAFE`、后续槽未 probe，第二种保留 fixture 的 retained owner。
- [ ] **添加 transport 断言。** 在成功绑定的 v1/v2 fixture 上经 `virtio_*` wrappers 覆盖八项 transport ops。v1 读 feature 后断言 selector 为 0 和高字为 0，finalize 后不写高字或 FEATURES_OK。v2 的普通 RAM fixture 对两次读取均返回同一已知字（例如 `0x13579bdf`）。断言返回 `0x13579bdf13579bdf`、读取 selector 为 1、finalize 写入预期高字和 FEATURES_OK，状态 read/set、reset 和 notify 直接检查寄存器。真实设备的 selector 行为交给 QEMU，块侧拒绝 FEATURES_OK 在任务 2 单独注入。对配置偏移 `0xff, len=1` 往返写读 `0xa5`，拒绝 `0xff, len=2`、`UINT32_MAX, len=1`、`offset=1, len=SIZE_MAX`、非空长度的 NULL buffer。断言失败写未改寄存器。以非 MMIO `virtio_device` 验证两个 accessor 返回 NULL。
- [ ] **运行 RED。** `make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES=test_virtio_blk_udm`，预期新增扫描接口尚未声明或链接，先解决与此无关的编译失败。
- [ ] **实现适配器。** 定义私有对象容纳 `virtio_device`、`virtio_mmio_dev`、`arch_virtio_mmio_slot`。`transport_priv` 指向该对象，accessor 核对 ops 表身份。先新增八个共享 callback，现有块私有表及其 callback 留到任务 2 一起移除。任务 1 结束时新扫描入口和原生产块路径各自可测。在头中补 `VMMIO_VENDOR_ID = 0x00c`、`VMMIO_REG_SPAN = 0x200` 和上述前置声明。配置按 `offset <= span - config` 及 `len <= span - config - offset` 预检，再各字节访问。v2 finalize 保持拒绝 FEATURES_OK 时返回 `-ENODEV`。reset 只写 0，确认由调用它的驱动负责。
- [ ] **实现扫描。** 拒绝 ID 0、`VIRTIO_DEV_ANY`、空前缀/NULL、限额 0，名称使用 `snprintf`，按 `sizeof(vdev.dev.name)` 检查截断并返回 `-ENAMETOOLONG`。传入的前缀在本次扫描内有效，由 `device_init` 复制生成的名称。零初始化 `arch_virtio_mmio_slot` 后读取，先只读 probe 再分配对象；达到上限后不再读取槽位。依次执行 `device_init`、安装 release（释放整个适配器对象）、添加资源、`virtio_device_register`、`bus_bind_device`。添加资源或注册错误走 `device_put` 并上报。probe 成功才增序号，安全失败走 unregister，遇 `-ENOMEM` 停扫。优先判断 `DEVICE_UNSAFE` 或隔离标志，必要时以适配器对象作为 fallback retained owner，原 owner 保留，规范化为未绑定、`DEV_FAILED`、`last_error = DEVICE_UNSAFE` 并停扫。这些在 BSP 串行启动上下文完成。
- [ ] **验证。** `make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES='test_udm_buses test_virtio_blk_udm'`，预期两个测试 0 失败。fixture 每轮在 core reset 之前通过 `device_for_each()` 注销持有的设备；对隔离对象仅在宿主 fixture 断言之后解除模拟隔离并注销。避免 core reset 直接丢掉动态对象。

## 任务 2　切换块驱动并固定生命周期

**文件**

- 修改 `kernel/driver/virtio_blk.c`、`hosttests/cases/test_virtio_blk_udm.c`、`hosttests/mk/drivers.mk`、`config/test-scenarios.json`。

**接口**

- `virtio_blk_init(void)` 保留原签名和一次性语义。内部继续使用 `virtio_blk_udm_probe(struct virtio_device *vdev)`、`virtio_blk_udm_remove(struct virtio_device *vdev)`。消费任务 1 的 scan 与 MMIO accessor。

- [ ] **补生产路径测试。** 原混合 v1/v2 用例补重复调用 `virtio_blk_init()` 无再 bind、有效设备的块名和 Inspect 名正确。安全注册失败用例断言失败槽 reset 后才释放页、四块成功且从 `virtio_blk0` 开始，额外槽超过限额时保持原寄存器。用例只监视失败槽 0，从 `free_4k_page` 检查该槽 status 已为 0，并记录释放页数。移除旧的遍历所有活跃槽的启发式。`reset_env` 清理上轮设备后再清掉监视目标及计数。fatal DMA OOM 断言 `-ENOMEM`、无失败设备残留、后续槽状态仍为 0。用 `device_class_set_devfs_hooks_for_test` 让 block 发布返回 `-EIO`，并在用例中设 devfs ready，断言第一个 backend 仍为 `hda`、设备仍为 `DEV_BOUND`，下一个 backend 为 `hdb`。
- [ ] **验证 v2 拒绝 FEATURES_OK。** 通过 `LINK_LDFLAGS_virtio-blk-udm += -Wl,--wrap=virtio_mmio_read_status` 增加 `__wrap_virtio_mmio_read_status(const struct virtio_mmio_dev *d)`。默认委托给 `__real_virtio_mmio_read_status`，仅当指定 fixture 槽的 `refuse_features_ok` 置位时清除读到的 FEATURES_OK。块协商使用跨编译单元的 `virtio_mmio_read_status` 调用，故可精确拦截其读回。断言该槽无队列发布、无 UDM 设备残留，后一正常槽成为 `virtio_blk0` 和 `hda`。
- [ ] **补块 DMA 隔离和卸载测试。** 替换老测试中 `transport_priv == NULL` 的假块设备。用现有 `block_device_register` fixture 在真实 v2 probe 正发布 backend 时，以 `device_find_by_name("virtio_blk0")` 取得当前对象，临时把 `vdev->transport` 换成旧 fixture 的 `s_stuck_transport` 并令块注册返回 `-EIO`。该替换发生在块驱动取得 MMIO 指针之后。断言 5 个页仍占用、释放数为 0、`DEVICE_UNSAFE`、隔离对象仍注册及下一槽状态为 0。测试结束恢复 ops、清除模拟状态并注销。在另一正常绑定用例保留块 backend、经 `virtio_device_unregister()` 触发 remove，断言 status 清零、5 页释放，注销后以 1 扇区有效请求调用旧 backend 的 read/write 并断言 `-ENODEV`。非 MMIO 测试设备不得生成新 backend。
- [ ] **运行 RED。** `make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES=test_virtio_blk_udm`，非 MMIO 用例先调用 `virtio_blk_init()` 注册块驱动，再手工注册匹配块 ID 的非 MMIO fixture 并调用 `bus_bind_device()`。旧行为返回 0 且错误发布 backend，新行为返回 `-ENODEV` 且无 backend。
- [ ] **迁移私有状态与 probe。** 将 `virtio_blk_dev.mmio` 改为借用的 `struct virtio_mmio_dev *`，所有 queue、transfer、状态调用传指针。删除私有 transport 表及八个 callback、`virtio_blk_udm_slot` 和旧 claim/find/probe_slot。块私有数组保留四个独立的 `virtio_blk_dev`，probe 在协商前校验 MMIO 和容量。抽 `static int virtio_blk_negotiate(struct virtio_mmio_dev *mmio)`，搬移原握手写序，保留 v1 只协商低字 0 和 v2 VERSION_1/FEATURES_OK 校验。拒绝协商用 `-ENODEV`，保持早期失败不可见且继续扫描。用 `vdev->dev.driver_data` 关联块状态，经 `virtio_read_config(vdev, 0, &capacity, sizeof(capacity))` 读取容量。在队列准备后照常发布 DRIVER_OK 和 backend。检查 `device_class_bind_node` 的返回值，失败记录 `log_warn`，仍提交成功的块盘和索引。安全失败清理临时的 driver_data 和块状态。正式接线函数只注册原 `virtio_driver`，并返回 `virtio_mmio_scan(VIRTIO_DEV_BLK, "virtio_blk", 4)`；移除重复 block core 初始化及 arch hook 调用。
- [ ] **序列化卸载。** 块读写拿 `spin_lock_irqsave(&d->lock)` 后检查 ready 和有效请求，再执行 transfer。remove 拿同一把锁、关 ready、执行现有有界 reset，确认后回收 DMA 并清 MMIO 引用和 driver_data；静态块槽仍有效。块注册失败路径用同一 reset 规则。任一复位超时调用 `device_quarantine(&vdev->dev, d)`，保留指针和 DMA，probe 以 `DEVICE_UNSAFE` 返回。继续让 modern 队列在全部资源到齐后发布，让 legacy 部分分配失败先撤 PFN 再释放 ring。把测试 reset 缩为清理静态块状态和 guard，由 fixture 管理模拟 UDM 对象释放。
- [ ] **验收代码与宿主测试。** 更新已有 `drivers.udm.virtio_blk` 的 assertions 和 failure_modes，反映覆盖变更；保持测试 ID、link group 与 metadata 不变。运行 `make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES='test_udm_buses test_virtio_blk_udm test_aarch64_virtio_mmio_map'` 和 `make check-test-catalog check-scenarios`，预期三例及登记全通过。以下搜索预期无匹配。

  ```bash
  rg -n 'struct virtio_transport_ops|arch_virtio_mmio_|virtio_device_register|bus_bind_' kernel/driver/virtio_blk.c
  ```

## 任务 3　接通真实根盘和 Inspect 验收

**文件**

- 修改 `qemutests/aarch64_pcie_test.py`、`qemutests/test_aarch64_pcie.py`、`config/test-scenarios.json` 和现行 `docs/driver/driver.md`。

- [ ] **先补 harness 用例。** 两种拓扑的好样本都包含 `root_diag stage=mounted source=firmware-guid candidates=1 disk=hda part=hda2 err=0`、独立设备行 `name=virtio_blk0 bus=virtio class=block driver=virtio-blk state=bound`、该设备下的 `res mmio 0x0a003e00..0x0a003fff size=0x200`。加负样本分别移除快照标记、改成其他根盘、移除设备行、挪资源到其他设备、改范围大小，及仅包含 echo 回显。另测试完整合法快照伴随 `__PROC_DEVICES_RC=1__`，必须拒绝。完整串口日志用例调用与生产入口相同的 `check_proc_devices_capture`，同时保留现有 ECAM/no-ECAM 测试。
- [ ] **运行 RED。** `python3 -m unittest qemutests.test_aarch64_pcie`，预期串口快照校验入口尚不存在，现有内容 checker 也会放过缺 VirtIO 根盘证据的快照。
- [ ] **采集根盘快照。** 保留 `_run_qemu_check` 中各原有交互。对 `ecam-virt`、`no-ecam` 在原标记后追加一段 shell 命令，按现有串口分段写入方式发出独立 `__PROC_DEVICES_BEGIN__`、`cat /proc/devices`、独立 `__PROC_DEVICES_RC=<status>__`。使用现有 `''` 拆分标记避免回显误识别。等待任一数字退出码标记，由 `main()` 针对两种 case 调用 `check_proc_devices_capture(text: str, *, expect_ecam: bool) -> list[str]`。该函数用完整行定位开始与退出码，拒绝缺失、空段、颠倒、重复或非零退出码。有效段交给 `check_proc_devices_inspect(text, *, expect_ecam: bool)`，只接受挂载的 hda/hda2，且 `virtio_blk0` 同一设备段含恰当 MMIO 资源，保留已有资源算术和 PCI 存在/缺席验证。
- [ ] **登记并更新当前文档。** 给既有 `drivers.pci.ecam_virt_lspci` 与 `drivers.pci.no_ecam_graceful_fallback` 更新 assertions/failure_modes，记录各自的根盘和 Inspect 验证。更新驱动指南的 VirtIO MMIO UDM 与 virtio-blk 小节，记录共享适配器、现行块 backend 注册、命名、启动相位和复位隔离。
- [ ] **运行最终矩阵并保存结果。** 生产 QEMU 镜像均使用普通配置。各命令应退出 0，PCIe suite 的 `ecam-virt` 和 `no-ecam` 归档须各含完整快照。若出现基线问题，用改动前同配置验证并记录实际结果，保持根盘和 Inspect 门禁。

  ```bash
  make check-test-catalog check-scenarios
  make PROFILE=x86_64-clang test-harness HARNESS_MODULE=qemutests.test_aarch64_pcie
  make PROFILE=x86_64-clang test-host test-static
  make PROFILE=x86_64-clang test-qemu SUITE=phase-0
  make PROFILE=aarch64-clang AARCH64_PLATFORM=qemu-virt test-aarch64-pcie
  make PROFILE=aarch64-clang AARCH64_PLATFORM=qemu-virt test-aarch64-network
  git diff --check
  ```

- [ ] **提交实施改动。** 提交共享适配器、块驱动、测试与现行文档。先查看 diff 和状态，只暂存本任务文件，避免卷入工作区内他人改动。
