# DUP-5 VirtIO-net Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**目标**　让 PCI Legacy 与现代 MMIO 的生产网卡共用协议核心，满足双架构网络与设备隔离验收。

**架构**　核心从适配器获取 split-ring 视图，以统一的 `net_device_ops` 处理协议、pbuf 与 DMA 所有权。PCI 与 MMIO 各自沿用发现、协商、IRQ 和寄存器时序，并向核心报告 teardown 是否安全。

**技术栈**　OS01 内核 C、lwIP、hosttests、QEMU。

**规格**　[已批准的 DUP-5 spec](../specs/2026-12-12-dup-5-virtio-net-core-design.md)。

## 全局约束

- 所有命令从仓库根目录执行。开新工作树按 AGENTS.md 初始化本地子模块与测试依赖，先跑 `make PROFILE=x86_64-clang lib`。两处归档 `docs/superpowers/` 和 `docs/archive/` 只读。
- 核心和核心头保留架构中立，独立于 PCI/MMIO 寄存器与 I/O 端口。NET 探测保持原有 PCI / MMIO 启动模型及块设备行为。MMIO 接线固定为 `SUBSYS_PHASE_STORAGE`、`SUBSYS_FLAG_OPTIONAL`、`device-boot`。
- RX DMA descriptor 长度 2048，TX 使用一个 4 KiB 包页，MTU 1500。PCI 头 10 字节、RX payload 1–1599、队列上限 256、poll 上限 64。MMIO 头 12 字节、RX payload 1–1600、队列深度 4–64 且为二次幂、单次消费上限 16。
- 已发表 DMA 页仅在软件在途归零、IRQ 静止及复位读零后回收。启用、失败回滚和重探测规则按规格逐入口执行。保留 ARCH-9 BDF 观测以及 MMIO QEMU 日志和 netstat 归因。

## 评审重点

- PCI RX 深度 256 且 used index 跨 `UINT16_MAX`，布局覆盖 10244 字节，计数及地址仍一致。任务 1。
- TX completion 跨回卷且乱序，按原 ID 回收。过多 completion 或无主 ID 使该环故障，其他实例保持可用。任务 1。
- 在 pbuf 交付期间调用 remove/shutdown，门关闭且对象保留。AP 与 BSP 中断上下文约束必须由生产入口体现。任务 1。
- MMIO RX 在一个快照内有重复 ID，且重复位置超过首轮 16 的消费量，第一轮也不得返还该快照的任何 descriptor。任务 2。
- MMIO 的 slot 0 无法确认 IRQ 撤销或初始复位，仍持有的 IRQ 可以确认但不唤醒，健康槽正常接入。任务 2。

## 变更路径

| 路径 | 职责 |
|---|---|
| `kernel/include/bus/virtio/vring.h` | split-ring 布局、访问 helper 与位定义 |
| `kernel/include/driver/virtio_net_core.h`、`kernel/driver/virtio_net_core.c` | 核心实例、窄传输契约、收发、注册和停止 |
| `kernel/arch/x86_64/driver/virtio-net.c`、`kernel/include/driver/virtio-net.h` | PCI BAR0、Legacy ring 分配、PCI IRQ 及隔离 |
| `kernel/driver/virtio_net_mmio.c`、`kernel/include/driver/virtio_net_mmio.h` | MMIO 时序、扫描、IRQ 及退役管理 |
| `kernel/include/driver/virtio_mmio.h`、`kernel/driver/virtio_blk.c` | 沿用现有 helper 并引用提取后的 ring 布局 |
| `kernel/Makefile`、`hosttests/mk/net.mk` | 生产核心随 lwIP 编译，宿主用真实核心和适配器链接 |
| `hosttests/cases/test_virtio_net_instances.c`、`hosttests/mock/arch9/virtio_runtime.h` | 扩展既有 PCI fixture，模拟 PA/VA、完成、IRQ 和错误 |
| `hosttests/cases/test_virtio_net_mmio.c`、`config/test-scenarios.json`、测试目录生成物 | 新增真实 MMIO 网卡适配器宿主用例 |
| `docs/net/network.md` | 验收后更新两条生产路径的维护入口 |

## 任务 0　记录基线并验证测试可运行

- [ ] 在实现改动前记录 `git rev-parse HEAD`、profile、编译器、QEMU、UEFI、SMP 拓扑及镜像选项。运行本计划末尾所有既有验收命令（宿主列表此时去掉尚未添加的 `test_virtio_net_mmio`）。保存 runner 生成的日志和逐用例结果，尤其是 aarch64 三种模式的 boot、网络用例、hostfwd 和 netstat。用同一套配置复跑改动后的镜像。
- [ ] 核对基线中 x86 network 11/11 及 PCI Legacy driver-model 的 virtio、two-virtio、modern-only、irq-conflict 实际拓扑。记录任何未执行到的检查。如果 aarch64 启动环境阻塞，保留失败检查点与基线日志，仍执行可运行的构建和宿主覆盖。

## 任务 1　共享核心与 PCI Legacy 切换

**文件**　新增 ring/core 两个头及 core C 文件，修改 PCI 源与头、`kernel/Makefile`、`kernel/include/driver/virtio_mmio.h`、`kernel/driver/virtio_blk.c`、`kernel/driver/virtio_net_mmio.c`（此任务只替换 ring 类型名），以及 PCI fixture、mock 与 `hosttests/mk/net.mk`。

**接口**　ring 类型统一为 `struct vring_desc`、`struct vring_avail`、`struct vring_used_elem` 和 `struct vring_used`。保留现有 `vring_load*`、`vring_store16` 与布局静态断言。两个适配器内嵌 `struct virtio_net_core`。下列契约为本次私有内核接口。

```c
struct virtio_net_ring_view {
    volatile struct vring_desc *desc;
    volatile struct vring_avail *avail;
    volatile struct vring_used *used;
    uint16_t size;
};

struct virtio_net_transport_ops {
    int (*alloc_queue)(void *ctx, uint16_t index, struct virtio_net_ring_view *out);
    int (*publish_queue)(void *ctx, uint16_t index);
    void (*free_queue)(void *ctx, uint16_t index);
    void (*notify_queue)(void *ctx, uint16_t index);
    bool (*ack_irq)(void *ctx);
    int (*read_mac)(void *ctx, uint8_t mac[6]);
    bool (*get_link)(void *ctx);
    int (*stop_allowed)(void *ctx);
    int (*quiesce)(void *ctx);
};

void virtio_net_core_init(struct virtio_net_core *core,
                         const struct virtio_net_transport_ops *ops, void *ctx,
                         const struct virtio_net_profile *profile);
int virtio_net_core_prepare_queues(struct virtio_net_core *core);
int virtio_net_core_prefill_rx(struct virtio_net_core *core);
int virtio_net_core_read_mac(struct virtio_net_core *core);
void virtio_net_core_suppress_queue_irqs(struct virtio_net_core *core);
void virtio_net_core_kick_rx(struct virtio_net_core *core);
int virtio_net_core_prepare_ndev(struct virtio_net_core *core,
                                struct device *parent, enum nic_irq_mode mode);
int virtio_net_core_register_ndev(struct virtio_net_core *core);
void virtio_net_core_irq(struct virtio_net_core *core);
int virtio_net_core_stop(struct virtio_net_core *core);
void virtio_net_core_retire(struct virtio_net_core *core);
int virtio_net_core_release_ndev_boot(struct virtio_net_core *core);
```

`prepare_queues` 依次 alloc/publish RX=0、TX=1。每个适配器对失败调用仍须保全自己的已分配记录，`free_queue` 对空槽安全。`core_stop` 先调用可选 `stop_allowed`，再关门，区分在途 `-EAGAIN` 与 `quiesce` 的 `DEVICE_UNSAFE`。`retire` 在已关闭或启动期未发布的状态下锁定终态，供 PCI void 入口及 MMIO 初始复位超时使用。适配器给 `prepare_ndev` 提供实际 mode，核心用此决定 PCI TX 后是否 poll。核心填 MAC、MTU、parent、ops、priv 并将对象放入 `core->ndev`，供 PCI 在注册前记录 BDF、候选名称和实际 IRQ 模式。MMIO 向 `ndev->irq_mode` 发布实际模式。PCI 的 `ndev->irq_mode` 保留既有零值 `NIC_MSIX`，与私有实际模式独立，保持 `/proc/netstat` 现有输出。`register_ndev` 在注册时对 link 查询开放 gate，成功后记为 published。启动期 release 对已注册的对象先调用 `net_device_unregister_boot`，只有注销成功或对象从未发布才归还 ndev 并清指针，注销失败原样返回并保留对象。运行期 stop 保留 ndev。`virtio_net_profile` 参数为 `header_size`、`rx_payload_max`、`poll_limit`、`tx_reserved`、`rx_num_buffers`、`poll_returns_delivered`、`poll_after_xmit`、`report_irq_count`。PCI 依次取 10、1599、64、1、false、false、true、false；MMIO 取 12、1600、16、0、true、true、false、true。

- [ ] **扩展 PCI fixture 并先跑 RED。** 保留既有 two instances、modern BAR 拒绝、IRQ 冲突、feature/queue/注册失败、复位保留、预算与 IRQ-only 用例。以 `ndev->priv` 获真实核心及环，PCI ownership 经 IRQ 槽与配置读回验证。替换将宿主 VA 当 PA 的 `Phy_To_Virt` mock，使用保留整段连续空间的真实粒度 fixture，建立独立低、4 KiB 对齐的 fake PA 映射。IRQ 冲突用例同时断言实际模式为 `NIC_POLL` 且 `ndev->irq_mode == NIC_MSIX`。对深度 256 断言 used 偏移 8192、末端 10244、写入 PFN 与 fake PA 一致、页数配对为 2。故障输入 `(UINT64_C(1) << 44)` 或未对齐 PA 时断言未发布 PFN。运行 `make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES=test_virtio_net_instances`，新增接口/断言应指向未实现项。
- [ ] **固定数据面断言。** 在 PCI 增加 `test_tx_wrap_and_ownership`，令 used 游标从 65535 到 1，完成两个在途 ID，断言按 used ID 归还恰好两页；补满环、16 位 avail 回卷、过多完成与无主 ID。用真实 pbuf 链的宿主模拟覆盖跨节点复制，并断言总长为 4087 或短复制时不动 avail、不 notify，短复制释放未发布页。增加 `test_rx_wrap_and_pbuf_ownership`，从 65535 开始跨回卷验证有效长度 1 和 1599，丢弃 0、1600 与 pbuf_copy-in 失败，按 PCI 规则返回消费量，拒收恰好释放一次 pbuf。构造深度 256、ID 255 与重复 ID 样本验证位图边界和预检。旧 64 预算用例跨四个 16 项本地 batch，保持原断言。
- [ ] **固定清理断言。** `test_pci_cleanup_containment` 注入 RX PFN 已发布而 TX 失败、注册失败、复位不读零、bus master 写失败或读回仍为 1。记录 reset、解除 IRQ、PCI_COMMAND 写与读回、free 的相对顺序。断言任一未确认静止的隔离无 free，复位失败但 master off 为 `-EIO`，复位已确认但 master 读回仍为 1 时隔离为 `-EIO`，未发布 PFN 的配置回滚失败同样隔离为 `-EIO`，已暴露且复位与 master off 均未确认为 `DEVICE_UNSAFE`，正常失败返回原 errno。把旧 `test_reset_unconfirmed_quarantines` 的 IRQ 已注销断言改成 handler、BAR0 decode 及参数仍存在；其后注入可读清的队列 IRQ，断言 ISR 被清除、wake 不增加。 `test_pci_stop_context` 在 RX 交栈回调触发 void remove/shutdown 以制造实际在途，断言保留对象且另一网卡仍可收发。模拟 BSP/AP 执行环境，断言 AP 的 IRQ owner 保留且 stopped INTx 仍读清 ISR、wake 计数不变。确认已撤销实例的旧回调入口无新分发，重复停止无双重释放。增加 `test_pci_remove_retains_published_ndev`，模拟运行期读者先取得 ndev 指针且未进入 core op。remove 后通过旧指针调用 ops 得到停止态，注册表、ndev 和 owner 仍有效。同一用例模拟启动期注销失败，断言 ndev 未释放、owner 被隔离。
- [ ] **实现核心与构建接线。** 提取 ring 类型/屏障访问 helper 并替换旧名字。将 core 与现有 MMIO 网卡列在 `ARCH_ENABLE_LWIP` 分支。在 `hosttests/mk/net.mk` 用现有 `VIRTIO_HOST_CFLAGS` 编译 `virtio_net_core_production.o`，把该对象加到 `test_virtio_net_instances.elf` 的依赖。分离 RX/TX/操作门锁，任何栈交付在 ring 锁外完成，核心保留在途引用至交付返回。RX 记录 snapshot end 跨预算处理，使用 4 个 `uint64_t` 预检最多 256 个 ID，小批最多 16 个 pbuf。写 avail 和读 used 遵守 spec 屏障。TX 用 16 位 used 游标、busy 位和独立在途数处理 out-of-order completion，遇到无主 ID 或过多完成进入队列故障。IRQ 总先 ack，再根据门状态记数和唤醒；仅 MMIO 通过 `get_irq_count` 报告计数，PCI 通过相同 ops 的读数保持 0。状态字段的读写均在门锁下，锁与 IRQ 答复按 spec 的生命周期转换，释放前置条件集中由 core_stop 判定。
- [ ] **实现 PCI 适配。** 保留 probe 的匹配、BDF 观测、有效 I/O BAR0 及 ARCH-9 路由。以 `pci_set_bus_master`、`pci_set_decode` 和 PCI_COMMAND 读回检查启用与清理。保持复位/ACK/FEATURES_OK → 选队列与 PFN → RX 预填 → DRIVER_OK → 读 MAC → RX kick → MSI-X/MSI/INTx 选型 → 准备及注册 ndev。每环按 `align_up(16 * qsize + 4 + 2 * qsize, 4096)` 算 used 起点，清零到 `used_offset + 4 + 8 * qsize`。沿用 `alloc_pages(ZONE_NORMAL, 2, 0)` 与成对的 `free_pages(..., 2)`，基址和 PFN 先校验再发布。回调经 `virtio_net_core_irq`，INTx 读清后只以队列位触发唤醒。用 `rg` 检查 PCI 单例入口无外部引用后删除该链。
- [ ] **实现 PCI 清理与入口约束。** probe 由启动期 UDM bind 调用，remove 由同步 unbind 调用，shutdown 由 `SYS_reboot` 的设备关机路径调用。这些控制入口保持线程/启动上下文契约，IRQ 入口只调用 core IRQ handler。在 `arch_local_irq_save()` 后以 `this_cpu() && cpu_id() == 0` 确认有 IRQ owner 的实例正在安装回调的 BSP 上，检查与 quiesce 不可跨 CPU 迁移。异核隔离保留回调与 decode。BSP 顺序为先 reset 读零，再撤销持有的回调并检查 PCI 中断禁用；复位失败时保留回调，仍清 master 并读回。失败按暴露/复位/master 三项判定。只要仍有 INTx owner，保留 I/O decode 以供 read-to-clear；对未获 IRQ 或已撤销 IRQ 且无需再访问状态寄存器的实例，probe 回滚和 remove 可关闭 decode 并读回。decode 清除失败时保留 owner，通过同一隔离判定。PCI void remove/shutdown 若得到 `-EAGAIN` 调 retire 并关联设备隔离。remove 的 ndev 回收进一步要求本地 IRQ 屏蔽下处于 BSP 且 `vfs_bootstrap_active()` 为真。该标志在 `kernel_start_userspace()` 内、任何 `boot_services_prepare()` 的网络启动操作与 `sched_boot_start()` 发布 BSP 的 `scheduler_ok` 前永久清除。已有运行期扫描的 remove 可以 quiesce，但是保持已发表对象与 owner 并隔离以防重绑。启动期注销失败同样隔离，清理成功才清 `pdev->driver_data`。
- [ ] **验证阶段产物。** `make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES='test_virtio_net_instances test_virtio_blk_udm test_pci_msi_core test_pci_driver_model'` 退出 0；两种 profile 分别运行 `validate-kernel`，均无未定义符号。核对 PCI 生产 IRQ 路由测试路径仍来自真实 PCI driver。

## 任务 2　切换 MMIO 与宿主验证

**文件**　修改 `kernel/driver/virtio_net_mmio.c`、`kernel/include/driver/virtio_net_mmio.h`、`hosttests/mk/net.mk`；新增 `hosttests/cases/test_virtio_net_mmio.c`；更新 `config/test-scenarios.json` 与生成物。

**接口**　保留 `int virtio_net_mmio_init(void)`；适配器消费任务 1 的核心接口。用现有 `virtio_mmio_ring_alloc`、`virtio_mmio_queue_program`、`virtio_mmio_ring_free`、`virtio_mmio_queue_notify` 和 `arch_virtio_mmio_irq_request/release`。slot 依旧拥有 `virtio_mmio_dev`、两环分配记录、IRQ ownership 及 core。

- [ ] **接入测试和 RED。** 新宿主用例 metadata 设 `id: test_virtio_net_mmio`、`layer: host`、`subsystem: net`、`timing: strict`、`tier: pr`、`link: virtio-net-mmio`、`scenarios: [net.virtio.mmio_core]`。在 `hosttests/mk/net.mk` 用 `LINK_CFLAGS_virtio-net-mmio` 和 `LINK_GROUP_virtio-net-mmio` 链接实际 `virtio_net_mmio.c`、共享核心和真实 `net_device_production.o`。复用 lwIP/页 mock 的合同，在 fixture 模拟现有 MMIO 硬件 helper 和 arch facade，记录每槽操作顺序（features、ConfigGeneration、QueueReady、IRQ、reset、notify），用公开 init 和注册的 ndev ops 驱动。每个独立场景由父进程在首次 MMIO probe 之前 fork，在子进程完成场景，父进程用 waitpid 检查正常退出且状态为 0（沿用 `test_aarch64_virtio_mmio_map.c` 模式）。同一场景的重扫留在同一子进程以保留静态 `s_instances`。通用低层的真实代码由既有块宿主测试和 QEMU 覆盖。按既有场景 schema 登记、执行 `make regen-test-catalog`。运行 `make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES=test_virtio_net_mmio`，预期现有 MMIO 路径不能满足新增共享核心契约。
- [ ] **覆盖生产适配与协议。** `test_mmio_qemu_slot_and_irq_paths` 断言非 net、v1、非 coherent、非 QEMU slot 零状态写；缺 MAC 或 VERSION_1 无队列发布；深度 3 拒绝、63 取 32、64 取 64；ConfigGeneration 变化 3 次后读得一致 MAC，可选 STATUS 有/无时 link 正确。轮询时两个 avail flags 均有 NO_INTERRUPT，IRQ 申请在 DRIVER_OK 之前，RX 首次 notify 在之后。IRQ raw 使用已知/未知位混合，断言只确认已知位，纯未知位不 wake。 `test_mmio_batch_and_header` 断言 17 项正常快照分成 16+1，两帧的 `num_buffers` 取 0、1，取 2 时丢弃并 refill，1600 成功。超过 16 才出现的重复 ID 要使首轮无 refill/交付；栈拒收时 poll 返回零且释放 pbuf。TX 断言 12 字节零头、4084 字节可提交、4085 返回 `-EMSGSIZE`。记录退役、失败分配和成功停止的 DMA 与 IRQ 计数。
- [ ] **覆盖清理和重扫。** `test_mmio_quarantine` 分别注入初始 reset 超时、IRQ release 失败、已发布 ring 后 reset 超时、`net_device_register` 失败。断言初始超时后不重复访问同一槽、IRQ release 失败不复位且无 free、复位未确认无 free、普通注册失败在 IRQ release 和 reset 确认后归还包页和 ring。健康槽可继续绑定并保持原来的名称分配。模拟非 BSP stop 返回 `-EPERM` 后仍可操作；从交栈 hook 的 BSP stop 返回 `-EAGAIN`，后续调用拒新 I/O，重试成功且仅释放一次。retired 时已拥有的 IRQ 仍确认、不 wake。
- [ ] **实现 MMIO 迁移。** 用 profile 和适配器 ops 替换原本收发、net_device 和 stop 代码。保留至多四个 tracked 实例，准备过程中先跟踪槽位，使用原 reset/ack/现代特性协商。按顺序执行两环准备、最多四次的 MAC/可选 STATUS 一致性读取、预填 RX、IRQ 申请并按需抑制 used 通知、DRIVER_OK、kick、注册。复用原 slot 日志、IRQ fallback 行、netstat 归因及 BSP 限制。保留 initial timeout 的退役状态和安全失败继续扫描。退役的其他阶段通过 core_stop 统一清理。
- [ ] **验证两种传输。** `make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES='test_virtio_net_instances test_virtio_net_mmio test_virtio_blk_udm test_udm_buses'` 全 PASS。执行 `make check-test-catalog check-scenarios` 无漂移。运行 `make PROFILE=aarch64-clang validate-kernel` 并检查 MMIO 和共用核心强链接到内核。

## 任务 3　双架构验收与文档

**文件**　验收日志沿 runner 默认输出保存。通过后在 `docs/net/network.md` 更新驱动来源、共享核心入口和当前测试路径。关闭 roadmap 项前需同时具备全部验收证据。

- [ ] **静态核查。** 检视两个适配器只剩传输、附着与顺序控制，生产 `net_device_ops` 都来自核心。检查 `kernel/driver/virtio_net_core.c` 与 `kernel/include/driver/virtio_net_core.h` 无 PCI/MMIO 偏移、I/O 端口操作或按架构的条件。核对 `git diff --check` 与两处归档路径无变动。
- [ ] **执行全量与 E2E。** 从仓库根目录执行下列命令。每条命令单独保存 stdout/stderr 和退出码。

```bash
make PROFILE=x86_64-clang validate-kernel
make PROFILE=aarch64-clang validate-kernel
make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES='test_virtio_net_instances test_virtio_net_mmio test_e1000_instances test_net_device test_net_lwip test_udm_core test_udm_buses test_virtio_blk_udm test_pci_driver_model test_pci_msi_core'
make PROFILE=x86_64-clang test-host
make PROFILE=x86_64-clang test-static
make PROFILE=x86_64-clang test-qemu SUITE=network
make PROFILE=x86_64-clang test-qemu SUITE=driver-model
make PROFILE=aarch64-clang test-aarch64-network AARCH64_NET_E2E_CASE=all
make check-test-catalog check-scenarios
```

- [ ] **对照结果。** 宿主断言和静态检查全绿；基线记录及改动后 x86 network 都为 11/11。确认 driver-model 的 `virtio`、`two-virtio` 实际 DHCP/UDP，`modern-only` 拒绝绑定且无 BAR 写入，`irq-conflict` 首卡保持 INTx、VirtIO 第二卡为 POLL。aarch64 逐一对照 `up-irq`、`up-poll`、`smp-irq` 的 11 项、hostfwd 与 wake/IRQ 归因。保留到不了 shell 的 boot 错误和未验证项；`wget` 历史失败已修复，当前以同配置基线为准。既有失败需要复现并保留两侧日志才可归到基线。未执行或不可比的检查保持待验。
- [ ] **更新现行文档。** 记录 `virtio_net_core.c`、两个附着文件和目前实际支持的传输，链接已有网络验收入口。仅在门禁完成后更新 `docs/roadmap.md` 的 DUP-5 闭环状态及 `docs/changelog.md` 的验证记录。
