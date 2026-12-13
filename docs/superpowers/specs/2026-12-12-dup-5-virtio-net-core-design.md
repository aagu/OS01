# DUP-5 VirtIO-net 协议核心与传输适配设计

## 范围与落位

[路线图 DUP-5](../../../docs/roadmap.md#一同类对象冗余与重复代码收敛dup-5--dup-9) 要求 PCI Legacy 与现代 MMIO 共用 VirtIO-net 协议核心，同时保留已有网络、IRQ 降级和故障隔离能力。PCI 继续匹配 `1af4:1000` 与有效 I/O BAR0，MMIO 继续在 QEMU virt 的 coherent 槽位接入 v2 网卡。

核心落在 `kernel/driver/virtio_net_core.c`，内部契约放 `kernel/include/driver/virtio_net_core.h`。核心负责 VirtIO-net 描述符、包头、pbuf 与 NIC 生命周期，归属驱动层。`kernel/net/` 持有多种 NIC 使用的注册表和 lwIP 适配，放入 VirtIO 协议会引入设备专属依赖。只抽出 split-ring helper 会留下两套收发、注册和清理路径。沿用现有 PCI 与 MMIO 附着文件，并将 split-ring 类型与访存 helper 从 `driver/virtio_mmio.h` 提取到 `bus/virtio/vring.h`，供网卡与既有 MMIO 调用者共用。

DUP-8 的 `virtio_mmio_*` 机械原语已被两个类驱动复用，本次沿用。通用 `virtio_transport_ops` 的 reset 返回 void，且接口未覆盖队列布局与 IRQ 安全回收，网卡需要带确认结果的窄接口。MMIO 保持 `SUBSYS_PHASE_STORAGE`、`SUBSYS_FLAG_OPTIONAL` 与 `device-boot` 依赖，并沿用现有槽位扫描，继续扫描其他合格槽位，即使单槽分配失败或被隔离。DUP-8 的 UDM scan 在相应失败下会全局停扫，因此将 net 的 UDM 绑定迁移留作独立变更。保持块设备行为，现代 PCI、MMIO v1 网卡、offload、多队列、非一致 DMA 与运行期热拔插留在本次范围之外。

`virtio_net_legacy_init`、`virtio_net_init`、`virtio_netif_init`、`virtio_net_poll_rx` 为 PCI 旧单例链，仓库中只有相互调用；实现前复核源文件、汇编和构建配置的引用后连同旧 `netif_ptr` 路径清理。保留 PCI 注册的 probe/remove/shutdown、MMIO subsystem 注册以及架构的 IRQ 入口。

## 职责与契约

每个设备的附着对象内嵌一个核心实例。核心持有 RX/TX ring 的 CPU 视图、每个描述符的包页所有权、游标、锁、操作门、MAC 与 `net_device`。适配器持有两环的 DMA 分配记录、设备对象、寄存器地址、IRQ 资源以及槽位/PCI 隔离记录。两环分别提供深度和 desc/avail/used 的 CPU 视图给核心，核心不依赖 MMIO ring 类型、PCI 头、IRQ 寄存器或架构分支。DMA 使用架构中立内存屏障与物理页 API。

`struct virtio_net_transport_ops` 接收不透明实例上下文。队列准备分为分配并返回 ring 视图以及按队列号发布地址，单次失败后仍由适配器记录尚存的分配。通知接收队列号。IRQ 确认回调返回本次是否应唤醒，核心只记数及唤醒，处理器入口留在适配器。读 MAC 返回成功或错误，链路回调返回当前值。有返回值的 quiesce 回调执行下文定义的 IRQ 撤销与复位顺序。环释放仅由核心在无在途操作且 quiesce 成功后调用。IRQ 模式选择、特性协商、DRIVER_OK 时序、设备实例分配和扫描均在适配器。核心负责初始化、两队列准备、RX 预填充、发布 `net_device`、运行期 ops、停止与 DMA 回收。核心用传输配置表达下表的协议差别，不按传输名称分派。

| 约定 | PCI Legacy | MMIO v2 |
|---|---|---|
| 协商与 MAC | 低 32 位 MAC 必须、STATUS 可选。保持复位 → ACK/DRIVER → FEATURES_OK 读回验证；拒绝时不发布队列。先读 MAC 再启用 MSI-X，避免配置窗口移位。 | MAC 与 VERSION_1 必须、STATUS 可选。MAC 与可选 status 读取使用 ConfigGeneration 前后确认，最多 4 次。 |
| split-ring | 各队列使用设备查询深度现有上限 256，4 KiB 对齐的 used 区和连续 PFN 布局。深度 256 时 used 偏移 8192 字节，末端 10244 字节。保留 `alloc_pages(..., 2, ...)` / `free_pages(..., 2)` 的 2 MiB PMM 单位配对，清零实际使用范围，校验基址 4 KiB 对齐且右移 12 位后可用 32 位 PFN 精确表示。 | 独立 desc/avail/used 页。深度为设备允许的最大二次幂，范围 4–64。 |
| 帧 | 10 字节零 TX 头，RX payload 范围 1–1599。 | 12 字节零 TX 头。RX payload 范围 1–1600，`num_buffers` 接受 0、1。 |
| 启动与通知 | 保留现有 PFN、预填、DRIVER_OK、MAC、RX kick、IRQ 选型的相对顺序。 | MAC 确认后预填。取得 IRQ 或设置两个环的 NO_INTERRUPT 后置 DRIVER_OK，再 kick RX。 |
| IRQ | MSI-X/MSI → INTx → 轮询。MSI 回调直接请求唤醒，INTx 读清 ISR 且只认队列位。保留 ARCH-9 BDF 探测/注册观测和冲突降级。 | 按 arch facade 申请并释放 IRQ。只确认已定义的 ISR 位，再更新 IRQ 计数并唤醒。保留 netstat 与 QEMU harness 所需的日志字段。 |
| `net_device` | PCI parent、MTU 1500、就绪时 link up。保持现有 IRQ mode 观测。poll 上限 64，返回消费量，轮询模式 TX 提交成功后主动 poll。 | MTU 1500，保留现有无 parent 注册。协商 STATUS 时读取实时 link。单次 poll 消费上限 16，返回成功交给栈的帧数。 |

`net_device_register()` 同步查询 link。核心设置 ready、完整绑定私有状态后才调用它，适配器可在注册之前发出原有观测。未成功注册的对象由失败路径回收。PCI 在启动期 remove 时撤销注册，MMIO 正常 stop 保留已发布的 NIC 对象及归属关系，后续 I/O 门保持关闭。

## 数据面

- 单描述符装一帧，RX DMA 长度 2048。TX 在发布前检查 `tot_len`、头与载荷能否置于一张 4 KiB 页及 pbuf 链是否完整。失败页立即释放，无 avail 变化。满环返回 `-ENOMEM`，保留 PCI 留一槽和 MMIO 使用全部槽的容量。TX reclaim 按 used ID 验证在途所有权并归还对应页，在途计数与 16 位游标分离，跨回卷仍成立。
- 核心按传输配置使用原有 poll 预算和返回语义。RX 先界定 used 快照，检查深度、标识及快照内重复，再按预算消费，未消费完的快照跨 poll 保留。RX 校验用覆盖 256 个 ID 的有界位图。对合法 ID 的非法长度、MMIO 多缓冲头、pbuf 分配/复制失败丢包并归还 RX descriptor。栈成功接收时取得 pbuf 所有权，拒绝时由核心释放。ring 锁内完成拷贝和 refill，小批 pbuf 在锁外交给栈。PCI 可以在一轮处理多个小批直至 64。
- 以 16 位无符号差计算 used 增量。RX 快照超深度、标识越界、重复或无主标识时停止该 RX 队列，不访问可疑缓存或再次发布相应描述符。TX 增量超在途数或完成 ID 无主时停止该 TX 队列。正常 completion、描述符与数据读取保留 acquire 和 DMA 读屏障。发布 avail 先写描述符与 ring，写屏障后更新索引，再有序 notify。IRQ 只确认事件、按模式记数及请求唤醒。只要 INTx 或 MMIO 回调仍被拥有，就确认其已知 IRQ 位，即使数据面门关闭。关闭期间禁止唤醒。数据面校验和 PCI DMA 清理顺序的收敛允许加强错误路径，保持合法流量行为。

## 生命周期与隔离

- 附着的控制路径串行执行。MMIO stop 从非 BSP 返回 `-EPERM`，无状态变更。核心状态为未发布、就绪、停止中、安全停止或隔离。关闭操作门后拒绝新 I/O，已获准的 xmit/poll/link 持有引用直至操作完成（包括锁外交付）。若仍有在途操作，stop 返回 `-EAGAIN` 并保留全部资源。MMIO 显式 stop 可在 BSP 重试；现有 `net_lwip_shutdown` 只记录一次失败。`-EAGAIN` 路径保持门关闭且资源留存，`-EPERM` 路径保持原状态。PCI 的 void remove/shutdown 在仍有引用时隔离并保留全部对象。
- 在途归零后由适配器确认 IRQ 上下文与 DMA 均已静止，随后回收包页和 ring。MMIO 先经 arch facade 撤销拥有的 IRQ，再有界复位并确认读回零。初始复位超时保留 slot，即使尚无 DMA。PCI probe 和 IRQ 安装在 BSP，x86 MSI 门铃与 IOAPIC INTx 的目的地均由安装 CPU 的 LAPIC ID 决定。PCI 撤销仅从同一 BSP 的线程上下文执行，从复位到解除回调保持本地 IRQ 屏蔽。先确认设备复位读回零以停止设备产生新中断，再解除已拥有的回调并检查 PCI 中断禁用。即使复位失败，也尝试清除并读回 PCI_COMMAND 的 bus master 位。复位或 IRQ 静止未确认时保留回调上下文与 DMA。若 stop/remove/shutdown 从 AP 到达且实例有 IRQ，关闭数据面门并隔离留存，原 IRQ ownership 保留。PCI I/O decode 保持至最后一次状态寄存器访问，probe 回滚和 remove 才关闭 decode。安全 stop 幂等。
- PCI 释放时仅操作本实例持有的 GSI 或向量。同核且屏蔽本地 IRQ 的要求来自 MSI 在锁外调用已捕获的回调，以及 INTx 注销的本地语义。PCI 启动期 remove 在注册表无并发读取的调用契约下撤销注册；系统关机的 stop/shutdown 保留已发表的 NIC 对象。setup 失败、net 注册失败、stop、remove、shutdown 均复用核心清理。若尚未暴露给设备或 IRQ 的部分分配失败，原分配器可就地回滚。
- IRQ 静止或设备复位无法确认时，保留回调上下文、ring 和包页，stop 返回 `DEVICE_UNSAFE`。MMIO 保留 retired 槽位并处理后续合格槽。PCI 用 `device_quarantine` 保留 owner 并拒绝重探测。PCI probe 隔离后，只要 DMA 从未暴露、复位已确认、bus master 已清除并读回确认三项中满足任一项，就以 `-EIO` 上报本设备失败并继续其他设备。仅当 DMA 已暴露而复位与 bus master 清除均无法确认时上报 `DEVICE_UNSAFE`，触发既有 device-boot 安全停机。普通、安全回滚保持原 errno。PCI 对 decode/master 的写失败或读回不符均进入相同的所有权判断；即使 bus master 关闭能阻断 DMA，复位未确认的 ring 仍留存。隔离为终态。
## 验收

1. 两个生产附着路径使用同一核心的 `net_device_ops`、RX/TX、注册和 stop。核心及其头无 PCI/MMIO 寄存器定义、I/O 端口操作或架构条件。双架构内核构建及静态审计通过。
2. PCI 的 `test_virtio_net_instances`、既有网络/设备/PCI 故障宿主测试及 MMIO 适配器的生产路径测试通过。覆盖双实例、IRQ 冲突、预算与 pbuf 所有权、深度 256 布局及 PFN 不可表示时拒绝（fixture 的 PA 独立于宿主 VA）、在途数据操作、异核 IRQ 留存及停机门关闭后只确认 IRQ、16 位索引回卷、部分发布、注册失败和 IRQ/复位确认失败时保留 DMA。PCI 验证可遏制的局部失败与 DMA 遏制未确认的启动致命状态。MMIO 验证初始复位超时、退役槽跳过与健康槽继续接入。
3. x86_64 `make PROFILE=x86_64-clang test-qemu SUITE=network` 11/11，并用 `SUITE=driver-model` 的 VirtIO 拓扑验证实际 PCI Legacy 收发与模式降级（默认 network suite 用 e1000）。aarch64 `make PROFILE=aarch64-clang test-aarch64-network AARCH64_NET_E2E_CASE=all` 对 `up-irq`、`up-poll`、`smp-irq` 逐模式零回归。执行时在同工具链、拓扑及参数下记录基线与改动后结果。既有通过项、新增失败和未到达检查点分别列明，无法取得可比实跑证据时保持该门禁待验。
