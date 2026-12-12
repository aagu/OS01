# OS01 优化路线图

> **基准**：`9e6fd29`（master，2026-12-12）　**日期**：2026-12-12

本文件**只列未完成 / 进行中**的规划项，且只保留**状态与指针**——每个缺口的现状、证据、文件行号与剩余范围记在专题文档里。已完成工作见 [`changelog.md`](changelog.md)，近期闭环条目另见本文件末尾的「近期闭环索引」，文档全景见 [`README.md`](README.md)。

**专题底账**（改代码前先读对应文档）：[`arch.md`](arch.md)（aarch64 能力齐平）· [`syscall/syscall.md`](syscall/syscall.md)（P5）· [`gui/gui.md`](gui/gui.md)（P3）· [`driver/driver.md`](driver/driver.md)（P4 + aarch64 USB/显示/网卡）· [`net/network.md`](net/network.md)（lwIP + 网卡驱动）· [`build/build.md`](build/build.md)（P1 插桩）· [`libc/libc.md`](libc/libc.md) · [`signal/signal.md`](signal/signal.md) · [`fs/filesystem.md`](fs/filesystem.md) · [`testing/testing-policy.md`](testing/testing-policy.md)

## 待办总览

| 优先级 | 主题 | 未完成项 | 备注 |
|-------|------|---------|------|
| **P0** | 工程与测试基础设施 | 0 | — |
| **P1** | 安全加固 | 1 | UBSan/KASan 后续 3 项（栈插桩 / 全局插桩 / aarch64 接入） |
| **P2** | aarch64 适配 | 4 | 能力齐平 3（[网络栈后续](#aarch64-网络栈接入) / PCIe 二期 / E2E 套件）· 真机阻断 1（GICv2 Group 1 交接取证——Q8B 实为 GICv3 不适用、余 RPi5 侧；非 BSP `psci` 为有意不支持的边界，不计待办） |
| **P2** | 架构治理 / 扩展性 | 11 | [UDM 生产接线与驱动迁移](#udm-生产接线与驱动迁移arch-9-二期后续)（PCI/VirtIO-MMIO/Platform-xHCI/USB-HID/Inspect 已完成生产接线与宿主+x86 QEMU 验收；剩余 RPi5 真机 `cat /proc/devices` 取证（Dragon Q8B 已于 2026-12-12 完成）及后续新驱动如 NVMe） · [子系统与跨架构治理](#p2-子系统与跨架构治理代码去重与抽象校准)（第一轮 `DUP-1..4` / `ABS-S1..4` 与第二轮 10 项均已闭环；当前待办 **10 项**：第二轮遗留 `DUP-9` + 第三轮基于 `9e6fd29` 新增 **9 项**：代码去重 `DUP-10..12`、抽象过浅 `ABS-S7..10`、抽象过深 `ABS-D5..6`） |
| **P3** | GUI | 8 | GUI-4/5/6 + 优化验证 4 + aarch64 GUI 栈 1（真机显示后端已由 VideoCore mailbox 接管，余 E2E 套件 aarch64 化） |
| **P4** | 硬件适配 | 5 | USB 2 · NVMe · HPET · ACPI S3 |
| **P5** | ABI 扩展 / 兼容性 | 9 | syscall 与 libc 缺口，底账见 [`syscall/syscall.md`](syscall/syscall.md#roadmap-p5-abi-扩展--兼容性缺口技术底账)；`ospkg` 原生包管理客户端已闭环（2026-12-10），但不覆盖本表的 musl / TLS / 线程等 ABI 缺口 |
| **横跨 P0–P5** | [其他 OS 设计借鉴](#其他-os-设计借鉴) | 2 | 权限收紧与事件队列（根设备诊断快照已随 UDM-3 闭环） |

推进顺序：**P0 → P1 → P2 → P3 / P4 → P5**；P3 与 P4 可并行。

---

## P1 安全加固

| 项 | 剩余范围 | 底账 |
|----|----------|------|
| UBSan + KASan 后续项 | ① 栈插桩（需 Linux 式早期文件排除清单——当前去插桩 TU 是 `kernel/Makefile` 里 4 条硬编码规则，尚非可维护的排除清单机制）② 全局插桩 / 全局红 zone（需 `.init_array.1` 扫描；当前 `-mllvm -asan-globals=0` 直接关闭）③ aarch64 接入（UBSan 运行时架构中立，但两个 knob 门禁在 x86_64 profile） | [`build/build.md`](build/build.md#插桩剩余项roadmap-p1-待办) |

## P2 aarch64 适配

底账：[`arch.md`](arch.md#aarch64-能力齐平剩余缺口roadmap-p2-的技术底账) · [`driver/driver.md`](driver/driver.md#aarch64-usb--hid--显示接入2026-11-28)

### 能力齐平：对标 x86_64 的剩余缺口

| 任务 | 剩余范围 | 前置 |
|------|----------|------|
| [aarch64 网络栈后续](#aarch64-网络栈接入) | 首期 QEMU `virt`（1A / 1B / 任务 2 / 任务 3）已闭环。**剩余**：① aarch64 SSH 实际登录验证（Dropbear 已随两架构镜像装盘，aarch64 侧也已由 `config/inittab.aarch64` 的 `sshd:once` 自启）② **两块真机的网卡驱动均已落地**——RPi5 侧为架构中立 `kernel/driver/cadence_gem.c` + aarch64 板级 `kernel/arch/aarch64/driver/rp1_eth.c`（2026-12-09），Dragon Q8B 侧为 PCIe 网卡 `kernel/driver/tc956x_net.c` + 中立 XGMAC 核心 `kernel/driver/dwxgmac.c`（2026-12-11），剩余为**真机 IRQ / DMA 取证** | 复用现有 VFS、用户态、定时器、GIC 和 virtio-mmio |
| PCIe 总线二期 | **剩余**：① Type 1 桥（`pcie-root-port`）INTx swizzle（全树无实现）② 更多 PCIe 驱动跨架构（`virtio-pci` 未接；virtio-blk 已跨架构共用 `virtio-mmio` 门面，但那不是 virtio-pci；**已有首个真实 PCIe 跨架构驱动样本**——Dragon Q8B 的 TC956x/QPS615 网卡，2026-12-11）③ **`dma-ranges` 翻译**（全树零命中）。**跨架构 MSI / MSI-X 中断核心已就位**（2026-12-08），后续驱动接入不再受中断机制阻挡。底账见 [`arch.md`](arch.md#缺口-1pcie-总线二期与设备生态) | PCIe 一期 ✅ |
| E2E 套件 aarch64 化 | `test-qemu` 的 **27 个 x86-only 套件**仍待按需逐套件解禁；aarch64 侧有 `test-aarch64 MODE=<...>`（**共 21 种 MODE**）+ `test-aarch64-pcie` + `SUITE=aarch64-*` **17 项**（含 `aarch64-systest`）+ `test-contract`。**2026-12-10 已闭环 `poll` SMP 竞态排查与 `MODE=systest` CI 门禁**：`wait_queue_disarm_wq()` 持 `wq->lock` 串行摘链、`poll_core_release()` 先清理订阅再摘链、`do_poll_core()` 在 `schedule()` 返回后显式开中断；`qemutests/aarch64_systest.py` 支持 `QEMU_SMP_MATRIX` 多核矩阵、`RunArchive`/`RunReport` 归档与 `poll`/`select_*` 显式门禁，`MODE=systest` 已进入 `aarch64-checks`（PR `1 2` 核）与 `full-matrix-aarch64`（nightly `1 2 4` 核）并由 `check_ci_schedule.py` 强制校验；两个作业的**整包超时预算**钉为 `SYSTEST_TIMEOUT=300`（每档位一个预算跑完整个 149 用例套件，实测单档位约 89 s、负载 runner 上约 147 s）。**剩余**：按需迁移其余 x86-only E2E 套件（如 `terminal-present` 等） | 无硬前置 |

### aarch64 网络栈接入

首期（QEMU `virt` 上开放 `OS01_HAS_NET` 并跑通 `SUITE=network` 等价验收）已于 2026-12-05 闭环：产品内核开放网络栈与 `/proc/netstat` 唤醒归因，`make PROFILE=aarch64-clang test-aarch64-network`（`qemutests/aarch64_network_e2e.py`）覆盖单核 IRQ、单核轮询回退与双核 SMP 全链路；首期通过 virtio-mmio 接入，独立于 PCIe 二期。闭环记录见 [`changelog.md`](changelog.md#2026-12-05)。

| 后续项 | 剩余范围与验收 |
|--------|----------------|
| aarch64 SSH 登录验证 | Dropbear 已随两架构镜像装盘（`config/rootfs.mk` 的 `/bin/dropbear`）并由 `config/inittab` 的 `sshd:once` 自启，`mk/components/dropbear.mk` 支持 aarch64；**2026-12-09 补齐 `config/inittab.aarch64` 的 `dropbear_dir` / `sshd:once`**（此前 aarch64 只装盘不拉起）；**剩余**为 QEMU 端口转发（`SSH=on`）下的实际登录验证 |
| 真机联网 | **两块真机的网卡驱动均已落地**：RPi5 侧为架构中立 Cadence GEM 协议层 + aarch64 板级附着（2026-12-09，`rp1_irq` MSI-X 接入），Dragon Q8B 侧为 PCIe 网卡 TC956x/QPS615 + 中立 XGMAC 核心（2026-12-11）；**Q8B XGMAC 路径已于 2026-12-12 完成真机取证**（链路 100M FD、DHCP、8 MiB 往返 sha256 一致的 DMA 完整性、`irq_mode=poll` 设计内轮询；剩余为 50 ms 轮询节奏造成的收方向吞吐/时延限制与 MSI-X / ITS 升级）；**RPi5 GEM 路径仍待真机 IRQ / DMA 取证**。底账见 [`driver/driver.md`](driver/driver.md#rpi5-板载千兆网卡cadence-gem--macb2026-12-09) 与 [`driver/driver.md`](driver/driver.md#dragon-q8b-pcie-网卡tc956x--qps6152026-12-11) |

### 真机阻断：树莓派 5 & Radxa Dragon Q8B

两块真机的早期内核路径与 USB 根盘启动均已打通：RPi5 与 Dragon Q8B 均已通过真机 USB 根盘引导至 `init` → BusyBox ash；Q8B 另已通过 ACPI `MCFG` → PCIe ECAM 的 `lspci` 验收。

| 问题 | 类别 | 状态 / 剩余解法 | 底账 |
|------|------|-----------------|------|
| **GICv2 Group 0 / NS Group 1 交接取证** | 条件阻断 | ✅ 软件侧已就绪（PMR 写后读回审计已在代码中）；**仍待** TF-A Group 1 实测 + 实机 IRQ 覆盖（CNTP 每核 / 定向 SGI / **物理 SError 注入**）——其中 **PL011 RX→TTY 已由 RPi5 取得真机证据**（2026-11-28，MSI-X 路径，**不属** TF-A Group 1 交接）；**Q8B 实为 GICv3（`intids=992`）不适用本项**，其 CNTP 每核 / 跨核 shootdown / `dynamic_smp_probe` 已于 2026-12-12 取得真机证据，物理 SError 注入仍未做 | [`arch.md`](arch.md#aarch64-serror-与-gicv2-phase-22026-11-21) · [RP1 IRQ](testing/aarch64-rp1-irq.md) |
| **非 BSP CPU 强制 `enable-method=psci`** | 平台边界 | ⚠️ **有意不支持**（非待修 bug）——DTB 解析在「多于一个非 psci CPU」或「唯一非 psci CPU 不是 BSP」时返回 `-3` FATAL；全树**无 spin-table 实现**。如需支持须新写 AP 启动路径。RPi5 走 PSCI 不触发该门 | [`arch.md`](arch.md) |

**平台能力上限（非阻断）**：PA 上限 40-bit / 1 TiB（未实现 `PARange` 动态探测——全树无 `ID_AA64MMFR0` 读取，IPS 为编译期硬编码）；identity map 默认 [0x0, 0x80000000)，启动块 ≥ 0x80000000 时扩到 [0x0, 0xC0000000)。详见 [`arch.md`](arch.md#平台能力上限非阻断选型需知)。

### UDM 生产接线与驱动迁移（ARCH-9 二期后续）

UDM-1..4 底座及首批生产驱动（PCI 枚举/BAR 探测、`root_diag` + `/proc/devices` 快照、VirtIO MMIO `virtio-blk`、RP1/Q8B Platform xHCI、USB Boot HID 与任务上下文 `device_hot_unplug()`）已完成生产接线并通过全部宿主测试与 x86_64 QEMU 验收。剩余仅实机/后续范围：

| 任务 | 剩余范围 | 前置 |
|------|----------|------|
| **UDM 真机取证与后续驱动扩展** | ① **Dragon Q8B 已完成**（2026-12-12：TF 卡启动 `devices=8 bound=3 failed=0`、U 盘启动 `devices=10 bound=5 failed=0`，含 `q8b-xhci-0` + `xhci-hid-kbd` / `xhci-hid-mouse` 与 `usba` / `usba1` / `usba2`；匹配键 `os01,q8b-xhci` 在快照中体现为设备名 `q8b-xhci-0`）；**RPi5 侧仍未测**（本环境无 RPi5 真机；另 headless aarch64 QEMU 在 `[sched] idle-ready` 卡死属 `10e3c32b` 基线既有问题）；② 后续新硬件（NVMe、ACPI S3 等）按 [`driver/driver.md`](driver/driver.md#udm-生产接线2026-12-06) 接入 UDM——**首个按此路径接入的新驱动是 Dragon Q8B 的 TC956x PCIe 网卡（2026-12-11）** | UDM 生产接线 ✅ |

## P2 子系统与跨架构治理（代码去重与抽象校准）

第一轮（`1de664c8`）识别的 13 项中已有 **8 项闭环**（`DUP-1..4` 与 `ABS-S1..4`）；第二轮识别的 11 项中已有 **10 项闭环**（`DUP-5..8`、`ABS-S5..6`、`ABS-D1..4`，闭环详情见 [`changelog.md`](changelog.md) 与文末「近期闭环索引」），遗留 `DUP-9`。第三轮基于 `9e6fd29`（含新落地的 GICv3/ITS、TC956x/XGMAC、Cadence GEM、SDHCI/Q8B、Fan 子系统与 RTC/Thermal 演进）复扫全树，新增 **9 项**可独立验收原子任务，合计当前待办 **10 项**。所有任务均默认保持双架构零行为回归，且不阻塞主线功能开发。

### 一、同类对象冗余与重复代码收敛（DUP-9 ~ DUP-12）

| 任务 | 冗余对象与现状证据 | 重构范围与目标 | 独立验收标准 | 依赖 |
|---|---|---|---|---|
| **DUP-9：双架构 CPU 特性缓存 / 熵降级状态机与 `file.c`/`poll.c` FD 分发收敛** | ① `kernel/arch/{x86_64,aarch64}/cpu/features.c`（48 vs 40 行，61.4% 相似）重复实现原子单例缓存；`kernel/arch/{x86_64,aarch64}/cpu/random.c`（114 vs 159 行，51.3% 相似）重复「强源×4 → 弱源×4 → 失败清零」状态机 ② `kernel/fs/file.c`（1525 行，第 847/1189/1417 行共 3 处大型 `switch (f->type)`）与 `kernel/fs/poll.c:191` 按 `FD_*` 枚举集中扇出，新增 FD 类型须跨 4 处同步修改 | 拆为两小步独立验收：① 将 `cpu_features` 缓存与 `random` 降级状态机上提为中立实现（架构仅提供单次探测/64 位取数原语）② 为 `file_t` 引入轻量 `struct file_ops`（`read`/`write`/`ioctl`/`poll`/`close`），收敛 `file.c` 与 `poll.c` 中的重复 `switch (f->type)` 扇出 | ① `test_entropy_quality` / `test_at_random*` / `test_aarch64_rndr_encoding` 与双架构 `cpu_features` hosttests 全绿 ② `file.c`/`poll.c` 消除集中式 `switch (f->type)`，双架构 `systest`（含 pipe/pty/socket/regular/devfs/poll/select）全绿 | 无 |
| **DUP-10：AArch64 日志格式化与基础字符串运行时并回中立 `kernel/log/log.c` 与 `-lk`** | `kernel/arch/aarch64/make.config:45` 已与 x86_64 一致链接 `-nostdlib -lk`（且 `kernel/fs/procfs_fmt.c:28` 在双架构下均已调用 `vsnprintf`），但 `kernel/Makefile:280` 仍仅在 x86_64 分支编译 `kernel/log/log.c`（138 行）；aarch64 长期维护历史副本 `kernel/arch/aarch64/runtime/log_impl.c`（216 行手写 `vlog`/`emit_hex`，注释仍称“no vsnprintf”）、`memcpy.c`（22 行）与 `strcmp.c`（24 行），导致新驱动频繁补格式符（如 `35453f6`），且存在跨架构语义分叉（`log_impl.c` 缺 `log_lock`/`serial_lock` SMP 行级互斥、`%lx` 强加 `0x` 前缀、`g_log_level` 默认值不同） | 将 `kernel/log/log.c` 迁入 `NEUTRAL_KERNEL_C_SOURCES`（串口/early console 输出走统一中立接口），删除 `kernel/arch/aarch64/runtime/{log_impl.c,memcpy.c,strcmp.c}`，统一双架构 `log_*` 格式化语义、SMP 行级锁与默认日志级别 | `kernel/arch/aarch64/runtime/{log_impl.c,memcpy.c,strcmp.c}` 已移除；双架构共享 `kernel/log/log.c`；双架构编译、hosttest 与 QEMU SMP 启动日志无交错且 `%lx`/`%llx`/`%p` 格式一致 | 无 |
| **DUP-11：AArch64 GICv2m 与 BCM2712 MIP MSI 后端抽提共享 SPI 绑定/解绑辅助** | `kernel/arch/aarch64/intr/gicv2m_msi.c:226-310` 与 `kernel/arch/aarch64/intr/bcm2712_mip_msi.c:165-280` 几乎逐行重复 GICv2 SPI 型 MSI 向量的 `bind_handler` / `unbind_handler`（校验 `GIC_INTID_SPI_FIRST..nr_intids` → 注册 trampoline → `publish_handlers` → `gic_spi_set_edge(true)` → `gic_clear_pending` → `gic_irq_config*` → 失败回滚）；且 `gicv2m_msi.c:319`、`bcm2712_mip_msi.c:309`、`gicv3_its.c:1629` 三处均各自重复 `unmap_msix_table` 空实现与 `aarch64_pci_map_mmio_dev()` 包装 | 在 `kernel/arch/aarch64/intr/` 下抽提共享的 `gic_spi_msi_bind_handler()` / `gic_spi_msi_unbind_handler()` 与通用 `aarch64_msi_unmap_table_noop()`，令 `gicv2m_msi.c` 与 `bcm2712_mip_msi.c` 仅保留硬件门铃地址与槽位分配差异 | GICv2m 与 BCM2712 MIP 共享同一套 GIC SPI 绑定/解绑实现；`gicv2m_msi`、`bcm2712_mip_msi`、`gicv3_its` hosttest 及 QEMU GICv2m/GICv3-ITS PCI MSI E2E 门禁全绿 | 无（可与 `ABS-S8` 同批） |
| **DUP-12：清理 `e1000.c` 零调用者的旧单实例 lwIP/启动双轨代码** | `kernel/arch/x86_64/driver/e1000.c` 已完成 `net_device_ops` + PCI UDM 迁移，但第 698–860 行与 `kernel/include/driver/e1000.h:203-208` 仍保留零外部调用者的旧过渡 API（`e1000_legacy_init` / `e1000_init` / `e1000_poll_rx` / `e1000_process_rx` / `e1000_xmit` / `e1000_netif_input` / `e1000_netif_init`），与 `e1000_probe` / `e1000_ndev_poll_rx` 重复实现 BAR 映射、IRQ/MSI 绑定与 RX `pbuf` 分发（`kernel/net/net.c:30` 已标注其被替代） | 删除 `e1000.c:698-860` 与 `e1000.h:203-208` 中的旧单实例过渡 API、全局 `s_legacy_instance` 及冗余 `lwip/etharp.h` 胶水，仅保留单一 `net_device` + `pci_driver` 路径 | 全树 `grep -rn -e e1000_netif_init -e e1000_legacy_init -e e1000_poll_rx` 为 0 命中；`e1000` hosttest 与 x86_64 QEMU 网络烟测全绿 | 无（为 `ABS-S7` 前置清理） |

### 二、硬件架构中立抽象过浅治理（ABS-S7 ~ ABS-S10）

| 任务 | 架构边界泄漏与现状证据 | 重构范围与目标 | 独立验收标准 | 依赖 |
|---|---|---|---|---|
| **ABS-S7：将架构中立的 PCI 网卡 `e1000.c` 迁至 `kernel/driver/` 并复用 `pci_map_bar_mmio()`** | `kernel/bus/pci/core.c:741` 已提供跨架构 `pci_map_bar_mmio()`（已被 `tc956x_net.c:800,810` 与 `xhci_pci.c:63` 复用），`e1000.c` 的中断（`pci_alloc_irq_vectors`/`pci_irq_request`）、屏障与 `net_device` 均已中立；仅因 `e1000.c:9-10,433` 硬编码 `<arch/x86_64/pte.h>` / `x86_vmm_map_2m(..., PAGE_KERNEL_PMD_NOCACHE)` 而滞留 `kernel/arch/x86_64/driver/e1000.c` | 将 BAR0 映射改为 `pci_map_bar_mmio(pdev, 0, 0x20000ULL, ...)`，移除 `<arch/x86_64/{pte,vmm}.h>` 依赖，将文件迁至 `kernel/driver/e1000.c` 并纳入 `NEUTRAL_KERNEL_C_SOURCES` | `kernel/driver/e1000.c` 零 `arch/x86_64` 头文件引用；x86_64 e1000 回归全绿，aarch64 编译链接通过（并可探活 QEMU `-device e1000`） | 建议先完成 `DUP-12` |
| **ABS-S8：将 AArch64 `arch_pci_msi_domain()` 路由从 `gicv2m_msi.c` 弱符号链拆分为独立分发层** | `kernel/arch/aarch64/intr/gicv2m_msi.c:342-361` 既实现具体 GICv2m 硬件驱动，又承担全局 `arch_pci_msi_domain()` 路由职责，通过 `__attribute__((weak))` 声明硬编码探测 `gicv3_its_msi_domain_ops()` 与 `bcm2712_mip_msi_domain_ops()` 并回退自身；三套 MSI 控制器反向耦合在单一具体驱动内，后续扩展或裁剪易触发静默回退 | 在 `kernel/arch/aarch64/intr/` 新增独立路由模块 `pci_msi.c` 唯一实现 `arch_pci_msi_domain()`（维护显式有序后端表 `gicv3_its` → `gicv2m` → `bcm2712_mip`）；`gicv2m_msi.c` 退回纯硬件后端并导出 `gicv2m_msi_domain_ops()` | `gicv2m_msi.c` 不再定义 `arch_pci_msi_domain` 或声明其他后端的 `weak` 符号；`gicv2m`/`gicv3_its`/`bcm2712_mip` hosttest 与 QEMU PCI MSI E2E 全绿 | 无（可与 `DUP-11` 同批） |
| **ABS-S9：净化 `include/arch/thermal.h` 中的 x86 MSR 泄漏并上提 `epoch_to_datetime()` 至中立时间层** | ① `kernel/include/arch/thermal.h:106` 直接暴露 Intel DTS 专有函数 `thermal_decode_core(target, status, temp_mc)`（语义绑定 `MSR_TEMPERATURE_TARGET` TjMax 与 `IA32_THERM_STATUS`，AArch64 解码器已放 `<arch/aarch64/thermal_dtb.h>`），且 `enum thermal_reason` 混入 `NO_DTS`/`MSR`/`TARGET` 等 x86 硬件词汇 ② `kernel/include/arch/aarch64/rtc.h:25` 的纯公历换算 `aarch64_rtc_epoch_to_datetime()` 与中立 `kernel/time/timekeeping.c:34` 的 `timekeeping_datetime_to_epoch()` 互为反函数却拆落两处 | ① 将 `thermal_decode_core()` 下沉至 `kernel/include/arch/x86_64/thermal.h`，并将 `enum thermal_reason` 硬件专有枚举收敛为中立错误码（保持 `/proc/thermal` 输出兼容）② 将 `aarch64_rtc_epoch_to_datetime()` 上提为 `timekeeping_epoch_to_datetime()` 收入 `kernel/time/timekeeping.c` 与 `<time/timekeeping.h>` | `kernel/include/arch/thermal.h` 零 Intel MSR/TjMax 专有符号；`timekeeping_{datetime_to_epoch,epoch_to_datetime}` 成对提供并通过往返单测；双架构 `thermal`/`rtc`/`procfs` 测试全绿 | 无 |
| **ABS-S10：消除 `kernel/core/main.c` 中逐子系统硬编码的 `*_devfs_register_all()` 启动挂钩** | `kernel/fs/boot.c:77,116` 已建立 UDM 延迟发布机制（`device_class_set_devfs_ready(true)` + `device_class_publish_all()`），但 `kernel/core/main.c:134-139` 仍需按外设子系统手工堆叠 `pci_devfs_register_all()`、`usb_devfs_register_all()`、`fan_devfs_register_all()`（及 `#if OS01_HAS_PCI`/`OS01_HAS_USB` 门控），每新增子系统均须改 `main.c` 并在 hosttest 中补桩（如 `9e6fd29` 刚因漏桩导致 CI 失败） | 将 `pci_devfs`、`usb_devfs`、`fan` 的 devfs 节点发布统一接入 UDM `device_class`（或 `devfs` 延迟发布注册表），在 `fs_boot_prepare()` 就绪后自动刷出；从 `kernel/core/main.c` 移除三处硬编码调用与冗余 hosttest 桩 | `kernel/core/main.c` 零 `*_devfs_register_all()` 直接调用；`/dev/pci/*`、`/dev/usb/*`、`/dev/fan0` 在双架构 QEMU 与 hosttest 中行为不变 | 无 |

### 三、硬件架构中立抽象过深治理（ABS-D5 ~ ABS-D6）

| 任务 | 过深抽象表现与现状证据 | 简化范围与目标 | 独立验收标准 | 依赖 |
|---|---|---|---|---|
| **ABS-D5：删除 `pci/core.c` 与 `pci/platform.c` 残留的零调用者旧 MSI-X 双轨抽象层** | 跨架构 `struct pci_msi_domain_ops` + `kernel/bus/pci/msi.c` 已完全接管 PCI MSI/MSI-X，但 `kernel/bus/pci/core.c:910-1060` 仍残留 150 行零调用者的 `pci_msix_find_table` / `pci_msix_prepare` / `pci_msix_unmask` / `pci_msix_enable`，连带在 `kernel/include/arch/pci.h:55-57`、`kernel/bus/pci/platform.c:24-41`、`kernel/arch/x86_64/bus/pci.c:172-198` 与 `kernel/arch/aarch64/bus/pci.c:1089-1118` 四处维持 `arch_pci_msix_map` / `arch_pci_msix_unmap` / `arch_pci_msi_address` 三组弱/强钩子（`platform.c:40` 甚至在中立层硬编码返回 x86 LAPIC 地址 `0xFEE00000`） | 删除零调用者的旧 `pci_msix_{prepare,unmask,enable}` 及其依赖的 `arch_pci_msix_map` / `arch_pci_msix_unmap` / `arch_pci_msi_address` 声明、弱默认与双架构实现，全树收敛至唯一的 `arch_pci_msi_domain()` 抽象 | 全树 `grep -rn -e pci_msix_prepare -e pci_msix_enable -e arch_pci_msix_map -e arch_pci_msi_address` 为 0 命中；双架构编译、`pci`/`msi` hosttest 与 QEMU PCI MSI/MSI-X E2E 全绿 | 无 |
| **ABS-D6：拍平 `kernel/driver/rtc.c` 与 `include/arch/rtc.h` 无语义双层透传封装** | `kernel/driver/rtc.c`（48 行，近半为过期注释仍称“aarch64 未接入 RTC”）仅对 `arch_rtc_read()`/`arch_rtc_write()` 做非空检查后直接转发，叠出 `include/driver/rtc.h` → `include/arch/rtc.h`（27 行）→ `include/arch/{x86_64,aarch64}/rtc.h` 四层头文件；而双架构（`rtc_cmos.c` 与 `aarch64/platform/rtc.c`）均已提供强实现 | 消除无业务逻辑的 `rtc_*` → `arch_rtc_*` 透传层与空壳 `<arch/rtc.h>`（由架构直接实现 `<driver/rtc.h>` 强契约，或将 `kernel/driver/rtc.c` 升级为承载共享日期合法性校验/后端注册的实际中立层，与 `ABS-S9` 协同） | 不再存在纯判空转发的 `rtc_*` → `arch_rtc_*` 双层壳与过期注释；双架构 `rtc` / `date` 测试全绿 | 可与 `ABS-S9` 协同 |

**推荐推进批次**（全部可按单任务开独立 PR 验收）：
1. **高收益快赢（低风险清理双轨死代码与薄层）**：`DUP-12` → `ABS-D5` → `ABS-D6`
2. **跨架构统一与边界校准（中立层净化与驱动解锁）**：`DUP-10` → `ABS-S7` → `ABS-S9`
3. **MSI 与启动发布机制收口（结构解耦）**：`ABS-S8` + `DUP-11` → `ABS-S10`
4. **深水区架构收敛（高收益、需完整双架构 E2E 门禁）**：`DUP-9`

## P3 GUI

底账：[`gui/gui.md`](gui/gui.md#p3-gui-后续规划中)

| 项 | 剩余范围 | 依赖 |
|----|----------|------|
| GUI-4 字体与资源 | 裁剪的抗锯齿位图字体与编译内置图标；单列中文字符集、字库容量与输入方案。**当前仍只有 LVGL 内置 `lv_font_montserrat_{12,14,16,20,24}`（产物实为 6 个），无中文字形、无自建裁剪位图字体**——唯一自建位图资源是图标而非字体 | GUI-1/2/2b/3 ✅ |
| GUI-5 Window Server + compositor | surface、IPC、缓冲共享、损伤区域、Z-order、移动/缩放、遮挡、焦点/输入抓取、进程退出回收；收紧 `/dev/fb` 与重叠 gfx view 的旁路访问。设备层的损伤矩形与批量提交已就绪，但合成层仍缺 | GUI-1/2/2b ✅ |
| GUI-6 terminal 窗口化 | 渲染输出接入窗口 surface；键盘只投递到焦点终端；缩放时更新 PTY winsize 并接通 SIGWINCH（SIGWINCH ✅ 已闭环）。当前 terminal 仍直接构造单个全屏 gfx view | GUI-5 |
| 帧耗时与呈现能力 | **仍缺跨分辨率帧耗时分布统计与统一帧时序子系统**——现有计时均为诊断级（内核 present 统计、`GFX_TEST_PRESENT_AB`、terminal `[term-present]`、Tetris `elapsed_ns`），全树无 frame-timing 符号 | — |
| 内存池与资源生命周期 | 4 MiB TLSF 池实体是**每进程静态 BSS 数组**；**资源生命周期管理完全缺失**（无字体/图片加载器、无 layer/surface 对象、无引用计数；LVGL 全部图片解码器关闭）；反复创建/销毁、低内存、池耗尽测试均未做 | — |
| libc / 可选 LVGL 能力 | ① `lseek` 归位到 `libc/include/unistd.h`（声明仍在 `libc/include/sys/stat.h`）② pthread 后端（现仅非递归 mutex）③ FreeType/ThorVG/图片解码库逐项审计（源码已 vendor 但配置全关，且无审计文档） | — |
| 构建与版本维护 | **「归档成员 == 当前对象清单」无断言目标**；`libk.a` 直接 `ar rcs` 不删包——删源码后旧成员残留（`libc.a` / `libm.a` 已修） | — |
| aarch64 GUI 栈 | **显示基础已就绪**（2026-11-28，Bochs Display PCIe 驱动 + aarch64 默认 QEMU 显示；2026-12-10 追加 RPi5 真机后端——架构中立 VideoCore 属性 mailbox 帧缓冲核心 `kernel/driver/vc_mbox_fb.c` + BCM2712 mailbox 传输 + `rpi5_fb.c` 板级附着，内核可自行设置显示模式）。**仍缺**：① `gfx`/`gui`/`gui-desktop` E2E 套件仍是 x86-only ② 真机显示模式需在 RPi5 实机上取证（mailbox 路径已具备，但 TF 卡 `config.txt` 仍可能影响固件初始模式与 DTB 侧配置） | 显示驱动 ✅ |

顺序：**GUI-4** → **GUI-5** → **GUI-6**；GUI-5/6 是独立系统工程，不与首版单进程桌面捆绑。

## P4 硬件适配

底账：[`driver/driver.md`](driver/driver.md#roadmap-p4-硬件适配待办技术底账)

| 项 | 剩余范围 | 借鉴 |
|----|----------|------|
| 真机启动 (USB) | x86_64 侧仍需制作实机可引导 USB 盘，验证 UEFI + bootloader + xHCI 实机自举路径，并采集控制器 BDF、固件版本、外设 `VID:PID`、协商速度、拓扑与热拔插日志。代码路径与 QEMU 验收已闭环（`SUITE=usb-boot` 6/6 + `SUITE=usb-hid`）；**aarch64 侧已先行闭环**（RPi5 真机 USB 根盘） | Tilck |
| USB 大容量存储覆盖 | 现仅 **BOT**（协议 0x50）、**512 字节逻辑块**、**32 位 LBA**；**无 UAS**、**无 4Kn**、**无 >2 TiB**、**无热插拔重探测**（`xhci_msc_probe_controller()` 仅 init 调用一次），**无用户态挂载入口**（无 `mount` syscall） | Linux usb-storage |
| NVMe 驱动 | PCIe NVMe 1.4+ 控制器，Admin/IO 队列对与 Doorbell 机制，替代 AHCI 成为高性能块设备（`kernel/` 下无任何 nvme 代码） | Linux nvme / HelenOS |
| HPET clocksource | 真实硬件跨平台高精度定时器源（全树无 hpet 实现） | — |
| ACPI 电源管理（休眠） | **FADT 仅取 offset 64 的 PM1a 块**、**MADT entry 全量解析**，**DSDT/AML 未解析**；**S5 关机已闭环**。**剩余 S3 睡眠/唤醒**（SLP_TYP 选择、进入与唤醒路径、真机验证） | — |

## P5 ABI 扩展/兼容性

底账：[`syscall/syscall.md`](syscall/syscall.md#roadmap-p5-abi-扩展--兼容性缺口技术底账) · [`libc/libc.md`](libc/libc.md#5-已知限制) · [`signal/signal.md`](signal/signal.md#信号侧缺口汇总roadmap-p5) · [`fs/filesystem.md`](fs/filesystem.md#procfs-缺口roadmap-p5)

依赖链：`ELF loader ✅ → 动态链接器 T1/T2/T3/T4 ✅（双架构）→ Alpine apk/musl`；`futex ✅ → clone → pthread`；`socket ✅ → AF_UNIX`；`mbedTLS ✅（仅入库为 `libmbedtls.a`；`ospkg` 已直接使用其 SHA-256 做包校验，但未接入 BusyBox）→ HTTPS`；`ospkg ✅（原生包管理客户端，2026-12-10）→ 自有包生态`。

| 项 | 剩余范围 |
|----|----------|
| 动态链接器 | **T1/T2/T3 已闭环（2026-11-28，x86_64）；T4 aarch64 对齐已闭环（2026-12-05）**——aarch64 `user_elf.c` 支持 `PT_INTERP` 装载，`ld.so` + `libc.so` 随 aarch64 镜像发布，`MODE=systest` 的 T1/T2/T3/T3B 动态链接夹具跑通 QEMU E2E。剩余：① dlopen/dlsym ② GNU hash（库侧严格拒绝）③ `.so` 内 TLS ④ lazy PLT（当前 eager）⑤ 解释器 ABI 裁决——GNU-note 主镜像 + PT_INTERP 维持 exec 两入口 `-ENOEXEC`，打开前须先裁决「解释器任务级 ABI 分流」 |
| rt_sigaction | 现代信号语义（SA_RESTART / si_value / 实时信号）——**载体已有**（`sys_native_signal` 存取 `sa_flags`/`sa_mask`/`sa_restorer`，trap 侧合入 `sa_mask`，libc `sigaction()` 是真实入口），**但三项语义 0/3**：内核仍无原生 `SYS_sigaction`，兼容层只转发到 `SYS_signal`，`SA_RESTART` 全树零消费、无 `si_value`、无实时信号（`NSIG 32`） |
| clone/pthread | 内核无 `SYS_clone`（Linux nr 56 直接映射到 `SYS_fork`）；libc 只声明 mutex 一族，无 `pthread_create` / 线程 / 条件变量 / 信号量 / 递归 mutex。**x86_64 线程上下文前置已闭环**（2026-11-24） |
| FIFO 命名管道 | `S_IFIFO` 语义 + mkfifo（当前仅有 pipe 的合成 stat，无 mkfifo） |
| 作业控制（剩余） | **只剩 stop/continue 状态机 + SIGCONT 恢复 + shell 的 bg/fg/jobs**——`TASK_STOPPED` 有定义但内核无任何置位点，TTY 明确丢弃 VSUSP 字符。**控制终端与前台进程组语义已具备**（`fg_pgrp`、`tcsetpgrp`、`SYS_setpgid` 自动同步、`tcsetpgrp` 的 guest 侧覆盖），无需重做 |
| /proc 完善 | `/proc/<pid>/stat` 不存在；`status` 仍缺 signal mask 与 utime/stime（`task_t` 用户/内核 tick 记账前置已随 itimer 闭环）；`cmdline` 完全缺失。相邻进展：per-open 的 `/proc/<pid>/maps` 快照已就绪，但**不属**本项范围；`/proc/platform` 与 `/proc/boot_id` 已随 `ospkg` 落地（2026-12-10），属平台/启动标识而非本项的 per-pid 内容 |
| HTTPS/TLS | **HTTPS 能力本身已具备**（BusyBox 1.36 自带 TLS 客户端）；`libmbedtls.a` 已入库但 wget 不链接它。**剩余二选一——接进 BusyBox，或改用 BusyBox 内建 TLS 并放弃 mbedTLS 路线**（现状事实上已冻结为「库侧入库但未链接」）；**并补 guest 端 HTTPS 端到端验证**（当前无 guest 端 `wget https://` 实测证据）。相邻进展：mbedTLS 代码首次进入用户态链接——`ospkg` 直接编译 `thirdpart/mbedtls/library/sha256.c` 做包完整性校验（2026-12-10），但**不含 TLS 握手**，故不改变本项的路线裁决 |
| AF_UNIX/socketpair | `socketpair()` 是 ENOSYS 桩；内核 `socket_alloc()` **不校验 domain**，请求 `AF_UNIX` 会拿到 TCP/UDP socket 而非报错——**这是正确性缺口，不只是缺功能** |
| Alpine apk/musl | musl 二进制包兼容路线——前置裁决见「动态链接器」行的解释器 ABI 裁决。相邻进展：OS01 原生包管理路线 `ospkg`（static-PIE 客户端，2026-12-10）已闭环，但走自有索引与包格式，**不等价于** apk 仓库兼容 |

## 其他 OS 设计借鉴

| 建议优先级 | 新任务与首版范围 | 完成条件 | 设计来源 |
|---|---|---|---|
| P1 | **让用户程序主动收紧系统调用权限**。借鉴单向收紧原则，首版允许程序在打开输入后放弃后续路径打开权限；原生和兼容入口共用策略，限制随 fork/exec 继承。 | 两架构 systest 证明：已打开的 FD 仍可读，`open` 和 `openat` 均被拒绝，子进程和替换后的程序维持限制，再次调用也无法恢复权限。兼容入口在支持它的 profile 上覆盖。 | OpenBSD 允许进程逐步放弃一组操作。[pledge(2)](https://man.openbsd.org/pledge.2) |
| P5 | **为用户态事件循环提供持久订阅**。在现有 poll 就绪判定上试做 BSD 风格的事件队列，首版只接管道可读和单调时钟定时器，供终端或桌面循环一次等待两类事件。 | systest 覆盖先写后订阅、先订阅后写、定时器到期和删除订阅；关闭管道再复用同一 FD 编号时，新管道不得收到旧订阅的通知。**前置**：`poll` SMP 竞态修复与 `MODE=systest` PR/nightly CI 门禁已于 2026-12-10 闭环。 | BSD kqueue 的注册、就绪检查与批量取回机制。[kqueue(2)](https://man.openbsd.org/kqueue.2) |

权限收紧和事件队列涉及新用户态 ABI，各自先用一个调用方验证语义，再扩大覆盖范围。

---

## Parked（未闭环 follow-on，随时可拾起）

当前仍挂起项（均不阻塞主线）：

- **`make PROFILE=aarch64-clang test-aarch64-pcie` 的 `bochs-virt` 超时既有问题（2026-12-12 复核，未修）**：
  - `qemutests/aarch64_pcie_test.py` 的 `bochs-virt` 检查在 `subsys: init thermal ... ok` 之后无输出直至 120 s 超时（同轮 `ecam-virt` / `ahci-virt` / `usb-devfs` / `no-ecam` 均 PASS；`no framebuffer in handoff` / `[logo] skipped`），待后续定位。

- **`test_aarch64_geni_console` 宿主用例红灯——master 既有问题，与 DUP-5 无关（2026-12-12 复核，未修）**：
  - `make PROFILE=x86_64-clang test-host`（332 个二进制）中唯一失败项：`child exited with status 1` + `printed summary reports 57 failure(s)` + `7 case(s) reported FAIL`，套件行为 `total=8 passed=1 failed=7 skipped=0`（只有 `test_pl011_type_avoids_geni_mmio` PASS）。
  - 症状：`aarch64_uart_is_geni()` 在 fixture 中返回假（`hosttests/cases/test_aarch64_geni_console.c:253`），GENI SE 寄存器读全 0（`:371` / `:381` / `:410` / `:423` / `:424` 期望 `START_READ_CMD` / `S_RX_FIFO_LAST_EN`），控制台 RX 通道始终不投递字节（`test_console_rx_pending()` 为假、`test_console_rx_getc()` 返 0）。
  - **不是 DUP-5 引入**：在合并前的干净 master `cfcb8dfa` 上单独跑同一用例，失败签名逐字一致（57 failures / 7 cases FAIL）；DUP-5 分支未触碰任何 geni / serial 文件。该用例最近三次改动来自 master 的 serial 重构链（`84939033` 架构中立 `uart_ops` + `serial_core`、`b4e4f64d` RX drain/poll 统一、`2fbae369` master CI 红灯修复）——具体根因待定位。
  - 复现：`make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES='test_aarch64_geni_console'`（合并前后均可复现）；完整 `test-host` 日志见 SDD 归档 `.superpowers/sdd/2026-12-12-dup-5-virtio-net-core/task-4-rebase/04-test-host.log`（工作区产物，未入库）。

- **aarch64 RP1 MSI-X / 控制台 RX 中断评审 deferred minors（2026-11-28）**：
  - RPi5 实机 `rp1_irq_probe` A/B 诊断计数对比（可选）：标准镜像已完成 RPi5 实机冷启动 `PL011 console RX armed via RP1 source=25 intid=160` 与 `ash` 交互验证；如需留存 `irq` vs `poll` 字节计数对比，可再重编诊断镜像执行 `tools/tests/aarch64_rp1_irq_board.py`（详见 `testing/aarch64-rp1-irq.md`）。

- **GUI QEMU suite 中 guest 侧 `test_lvgl` 的用户态 SIGSEGV（2026-10-22 偶发）**：
  - 第二轮修复期间观察到一次（SMP 1 `smoke` 报 `rc=139`，`0x49884D` memset），后续运行与最终干净门禁均未复现。未修、未声称已修。后续需在能复现时抓寄存器/栈再定位。详见 [GUI-2 验证报告](superpowers/reports/2026-10-22-gui-2-validation.md) §7.5。

- **测试配置 QEMU 中 ash 用户态 SIGSEGV（2026-10-24 偶发）**：
  - 验证 terminal ARM 时观察到一次，后续放慢命令发送后通过。尚未定位，详见 [terminal ARM 调查](debug/2026-10-24-fbtest-terminal-arm-validation.md)。

- **消除 NR_CPUS / 动态 SMP 评审 deferred minors（2026-11-29，均 Minor，不阻塞主线）**：
  - **验证/框架**：`kernel/selftest/test_aarch64_user_migration.c` 只由既有已坏的 `MODE=user-runtime USER_RUNTIME_CASE=migration` 变体编译，需手工确认链接后再修该变体。
  - **高核数覆盖**：spec §3.5.3 的 128 核 sched 选核 / IPI 目标遍历 / TLB shootdown 单测未单独存在（65 核已覆盖多字路径，`cpumask` 有 128 核用例）。x86 `dynamic-smp` 无 bit64 握手行（靠 online/ipi_ready/scheduler_ok + 末核证据覆盖）。AArch64 GICv3 16/65 未进 CI，建议加 nightly job。
  - **测试夹具**：host mock 用固定 128 槽 arena 而非 spec 的动态分配（fail-closed，65/128 已覆盖）。
  - **KASAN/构建**：KASAN leg 会在共享 `build/x86_64-clang` 留下 ASAN 对象，其后非 KASAN 套件链接失败，需 `make clean` 或隔离 build root；全用户态 KASAN `sched_unblock_blocked` #GP 的既有债已于 2026-11-30 根因闭环并修复——根因不是链表写坏，而是 KASan 构建把栈保护 guard 切成 linux-gnu 三元组的 TLS guard（`%fs:0x28`），内核态无 FS base，修复为 `-mstack-protector-guard=global`（见 [`build/build.md`](build/build.md) 的 `san-ubsan` / `san-kasan` 段与定位报告）。
  - **代码 minor**：`gic_send_sgi_mask` GICv2 分支合成 `1u<<cpu` 而非 banked target byte；`gic_irq_config` v3 把 legacy `uint8_t targets` 当逻辑 CPU。
  - **其它**：`user/monitor/collect.h` 保留 `MONITOR_MAX_CPU=8` 与 1024 字节 `/proc/stat` 读取上限，65 核下 monitor 读不全；`test_aarch64_sched_tick` / `test_aarch64_user_migration` 的 256 槽诊断 arena 对 >256 核拓扑无界。

- **Craton 改名暂缓（2026-11-17 用户决定）**：
  - README + boot logo 已改（`13c379be`）并验收；**GitHub repo 名与其余 OS01 字符串（2026-11-17 实测 5159 处 / 926 文件：docs 317、kernel 207、hosttests 154、qemutests 99、user 42、libc 23）明确暂缓**，含 `OS01_*` 构建标识符族（`OS01_PROFILE_FILE` / `OS01_SYSTEST` / `OS01_SELFTEST` 等）、include 路径 `<os01/compiler_rt.h>`、LICENSE/README/AGENTS.md 标题行。机械但广面的替换，宜与 repo 重命名同批做。
  - aarch64 boot logo 字标区缝隙透出灰色 (152,152,152) 底层小字（2026-11-08 起既有，疑为固件/早期控制台文字残留，logo 不做整带清除）：可作日后清理项（画字标前清带）。

- **aarch64 审计门与 EL0 自测的既有失败（2026-12-05 网络任务 2 验收时复核，均未修、未声称已修）**：
  - ~~`make PROFILE=aarch64-clang test-aarch64-audit` 失败于 `intr-dispatch-audit` 的 3 条错误~~（**已随 ABS-D2 修复并在完整 `aarch64-clang` `kernel.elf` 实测 `PASS: intr-dispatch-audit`，2026-12-10**）：aarch64 **产品**镜像里 `do_futex_wait` / `do_futex_wake` 为强定义（`SYS_futex` 应留在 x86-only 块）、`arch_context_run_deferred_work` 非弱定义。**与本轮网络改动无因果关系**：任务 1 前的基线产品内核（= 改动前 master）与合并后的 master 各自复跑，得到的 3 条错误完全相同。该失败使目标在 intr-dispatch 之后中止、后续套件不执行；同目标里的 `stack-frame-audit` 单独跑为 `PASS (limit=512B, audited 2123 functions, 2 baseline exceptions tracked, 0 new violations)`。
  - `make PROFILE=aarch64-clang test-aarch64 MODE=el0-selftest` 报 `total=29 passed=24 failed=5`，失败集为 `aarch64_el0_irq` / `aarch64_el0_preempt` / `aarch64_el0_task` / `aarch64_user_mm` / `aarch64_user_fork_cow`；用主仓库未改动的 m4-1 镜像对照，失败集完全相同。既有记录见 [changelog](changelog.md#2026-12-05)，此处补状态指针。


## 近期闭环索引（2026-12-05 ~ 2026-12-12）

完整「做了什么 / 关键结论 / 验证」见 [`changelog.md`](changelog.md)；此处只列条目名。

| 闭环项 | 日期 | 详情 |
|--------|------|------|
| **子系统与跨架构治理 DUP-5：VirtIO-net 协议层与传输层解耦**（架构中立核心 `kernel/driver/virtio_net_core.c` + `kernel/include/driver/virtio_net_core.h` + `kernel/include/bus/virtio/vring.h`；PCI Legacy `kernel/arch/x86_64/driver/virtio-net.c` 与 virtio-mmio `kernel/driver/virtio_net_mmio.c` 只留传输附着，差异经 `struct virtio_net_profile` 表达；新增宿主用例 `test_virtio_net_mmio` 与场景 `net.virtio.mmio_core`） | 12-12 | [changelog](changelog.md#2026-12-12) · [net](net/network.md#网卡驱动面现状2026-12-11-复核) |
| **Dragon Q8B 真机取证（UDM `/proc/devices` + TC956x 网卡 DMA + xHCI / USB 根盘 / HID）**（TF 卡与 U 盘两轮启动；8 MiB 往返 sha256 一致；`irq_mode=poll` 属设计内；收方向 50 ms 轮询节奏限制已定位） | 12-12 | [changelog](changelog.md#2026-12-12) · [driver](driver/driver.md#dragon-q8b-pcie-网卡tc956x--qps6152026-12-11) |
| **子系统与跨架构治理 ABS-D2：收敛中断分发过度分层与危险 weak 弱桩**（`kernel/intr/vector_dispatch.c` 下沉 x86_64；`arch_irq_select_controller` / `arch_irq_dispatch` 去掉 weak 桩改强链接契约；`arch_irq_hooks.c` 只留 4 个恒等映射弱默认；新增链接期契约验证用例） | 12-10 | [changelog](changelog.md#2026-12-10) · [arch](arch.md#中断-hook-三段式) |
| **子系统与跨架构治理 DUP-6 / DUP-8（xHCI 附着与 DMA / unwind 去重、VirtIO-MMIO 传输适配器上提）**（共享 DWC3 探测与 platform xHCI 附着前端；非一致 DMA cache 维护收敛到 `<arch/cache.h>`；中立 `kernel/core/unwind.c` 帧遍历骨架与 printk_fb 公共初始化；`struct virtio_transport_ops` 上提到 `kernel/include/bus/virtio/` 并由 `kernel/driver/virtio_mmio.c` 统一实现） | 12-09 | [changelog](changelog.md#2026-12-09) |
| **Dragon Q8B PCIe 网卡 TC956x / QPS615 + 中立 dwxgmac XGMAC 核心**（Synopsys XGMAC v3.01a 协议层上提为架构中立 `kernel/driver/dwxgmac.c`；`kernel/driver/tc956x_net.c` 覆盖 QPS615 / TC9564 与 QCA8081 PHY；UEFI 侧采集 PCI BAR 并预映射 BAR0/BAR4） | 12-11 | [changelog](changelog.md#2026-12-11) · [driver](driver/driver.md#dragon-q8b-pcie-网卡tc956x--qps6152026-12-11) |
| **`poll` SMP 阻塞唤醒竞态修复 + aarch64 `MODE=systest` CI 门禁**（`wait_queue_disarm_wq()` 持 `wq->lock` 串行摘链；`poll_core_release()` 先清订阅再摘链；`do_poll_core()` 在 `schedule()` 返回后显式开中断；`MODE=systest` 进入 PR 与 nightly 矩阵并由 `check_ci_schedule.py` 强制校验；整包超时预算钉为 `SYSTEST_TIMEOUT=300`） | 12-10 ~ 12-11 | [changelog](changelog.md#2026-12-10) · [arch](arch.md#缺口-2e2e-套件-aarch64-化) |
| **RPi5 真机 HDMI 显示后端（VideoCore 属性 mailbox）**（架构中立 `kernel/driver/vc_mbox_fb.c` 帧缓冲核心 + `fb_backend_ops` 后端解耦 + BCM2712 mailbox 传输 + `rpi5_fb.c` 板级附着，4K ping-pong 重映射与 fb writer lease） | 12-10 | [changelog](changelog.md#2026-12-10) · [driver](driver/driver.md#帧缓冲驱动) |
| **`ospkg` 原生包管理客户端 + 其前置契约**（static-PIE 用户态客户端，mbedTLS SHA-256 校验包完整性，事务化安装/升级/回滚；前置补齐 FAT32 同目录原子 `rename()`、`/proc/platform`、`/proc/boot_id` 与 BusyBox `gunzip`） | 12-10 | [changelog](changelog.md#2026-12-10) · [ospkg](ospkg/design-spec.md) |
| **5 阶段优雅关机（init / net / UDM 联动）** | 12-10 | [changelog](changelog.md#2026-12-10) |
| **子系统与跨架构治理 DUP-7 / ABS-D1 / ABS-S6 / ABS-S5（第二轮治理 4 项闭环）**（GOP 模式优选上提至 `boot/uefi/main.c` 的 `uefi_setup_graphics()`；微型转发文件与过碎门面拍平（删 8 个 `.c` + 2 个门面头）；`aarch_percpu.h` 下沉至 `arch/aarch64/boot_percpu.h`；中立内核目录 10 处架构 `#ifdef` 归零） | 12-07 ~ 12-08 | [changelog](changelog.md#2026-12-07) · [changelog](changelog.md#2026-12-08) |
| **跨架构 PCI MSI / MSI-X 中断核心**（中立核心 + x86_64 LAPIC / aarch64 GICv2m / RPi 5 BCM2712 MIP 三个后端 + 双架构 QEMU E2E） | 12-08 | [changelog](changelog.md#2026-12-08) · [driver](driver/driver.md#跨架构-pci-msi--msi-x-中断核心2026-12-08) |
| **RPi5 板载千兆网卡（Cadence GEM / MACB）驱动**（中立协议层 `kernel/driver/cadence_gem.c` + aarch64 板级附着 `rp1_eth.c`；真机 IRQ / DMA 取证待做） | 12-09 | [changelog](changelog.md#2026-12-09) · [driver](driver/driver.md#rpi5-板载千兆网卡cadence-gem--macb2026-12-09) |
| **aarch64 `wget` 必崩闭环 + aarch64 dropbear 自启**（关闭 `BB_GLOBAL_CONST` 消除 Clang 误优化导致的控制流污染；`config/inittab.aarch64` 补 `dropbear_dir` / `sshd:once`） | 12-09 | [changelog](changelog.md#2026-12-09) |
| **ABS-D4：收敛 UDM `pci_bus_type` 与旧 `pci_core` 双轨注册桥接层**（删除 `pci/core.c` 的 `s_pci_drivers_head` 与重复绑定循环，由 `device/core.c` `bus_bind_all()` 统一按匹配优先级绑定；`pci_bus_type` 消除 `device_get()` 双所有权；保留 `.pci_drivers` 段与 `PCI_DRIVER_DECLARE` 兼容） | 12-11 | [changelog](changelog.md#2026-12-11) · [driver](driver/driver.md#udm-2-多总线并网pci--platform--usb--virtio2026-12-06) |
| **ABS-D3：帧缓冲写入视图归位 + thermal 共享缓存归位**（删除 `arch_fb_write` 弱门面，视图 API 进 `kernel/driver/fb_state.c`，双架构强 `fb_copy_rgb32`；共享 thermal 缓存 TU 迁至 `kernel/driver/thermal.c`；`aarch64_boot_logo.py` 补 virtio-rng 并改标记驱动截图） | 12-11 | [changelog](changelog.md#2026-12-11) |
| **子系统与跨架构治理 DUP-1..4（重复代码收敛）**（`kernel/sync/futex.c` / `kernel/syscall/sys_misc.c` / `kernel/intr/bad_event.c` / `kernel/core/boot_contract.c` / `kernel/memory/aslr.c` / `kernel/fs/elf_pie.c` / `kernel/fs/elf_load.c` / `kernel/memory/user_stack_build.c` 上提为架构中立实现，双架构重复实现 638 → 314 行；Bochs DISPI 模式引擎合并为中立 `kernel/driver/bga.c`，全树仅一份 `s_candidate_modes[]`） | 12-06 | [changelog](changelog.md#2026-12-06) |
| **子系统与跨架构治理 ABS-S1..4（架构抽象校准）**（`gfx.c` / `xhci_pci.c` 架构 `#ifdef` 归零；调度观测桩收敛为中立 `sched_selftest_hooks.h`；x86 专有头下沉 `arch/x86_64/`、`arch/io.h` 拆出 `port_io.h`；`features.h` 齐平门控无条件化、`kernel/Makefile` 统一为共享 `NEUTRAL_KERNEL_C_SOURCES`，并闭环 Parked 的 `ARCH_ENABLE_LWIP` 透传缺口） | 12-06 | [changelog](changelog.md#2026-12-06) |
| **根设备诊断快照（Fuchsia Inspect 借鉴项）**（`root_diag` 沿总线枚举 → 块设备注册 → 根分区匹配 → 挂载四阶段记录来源 / 候选数 / 选中盘与分区 / 最近错误；挂载失败经早期串口 `[boot-3] root_diag` 导出，启动成功后从只读 `/proc/devices` 读取相同字段） | 12-06 | [changelog](changelog.md#2026-12-06) · [driver](driver/driver.md#udm-生产接线2026-12-06) |
| **UDM-4 动态热插拔与电源管理**（新增 `kernel/include/device/pm.h` + `kernel/device/pm.c`：`device_open_acquire`/`release` 活跃句柄计数与热拔出 `-ENODEV` 优雅降级、`device_hot_unplug()` 自底向上子树安全拔出并保留隔离保护、`device_pm_suspend_all`/`resume_all` 自底向上挂起（失败自动自顶向下回滚）与自顶向下恢复衔接 ACPI S3；新增 `test_udm_hotplug_pm` 宿主单测） | 12-06 | [changelog](changelog.md#2026-12-06) · [driver](driver/driver.md#udm-4-动态热插拔与设备树电源管理2026-12-06) |
| **UDM-3 设备类与自动发布**（规范 `tty`/`block`/`net`/`input`/`display` 五大设备类，由类核心统一延迟/即时发布 `/dev` 节点；新增 Inspect 风格只读设备树与根设备诊断快照 `device_inspect_format()` 并暴露 `/proc/devices`；新增 `test_udm_class_inspect` 宿主单测） | 12-06 | [changelog](changelog.md#2026-12-06) · [driver](driver/driver.md#udm-3-五大设备类devfs-自动发布与-inspect-诊断快照2026-12-06) |
| **UDM-2 多总线并网**（`pci_bus_type` 迁入 `kernel/bus/pci/bus.c` 并填充 BAR 资源表，`device/boot.c` 彻底去 PCI 硬编码；新增架构中立 `platform`（DTB `compatible` + ACPI `_HID`）、`usb`（VID/PID + Interface Class/SubClass/Protocol）、`virtio`（统一 MMIO/PCI `virtio_transport_ops`）三总线及 `test_udm_buses` 宿主单测） | 12-06 | [changelog](changelog.md#2026-12-06) · [driver](driver/driver.md#udm-2-多总线并网pci--platform--usb--virtio2026-12-06) |
| **UDM-1 核心对象与资源模型**（新增 `kernel/include/device/resource.h` 统一 MMIO/PIO/IRQ/DMA 资源；扩展 `struct device` 支持父子设备树、原子引用计数、`release`/隔离保护与内联资源表；抽象 `struct bus_type` / `struct device_driver` / `struct device_class` 与多总线 `device_boot_init()` 协调器；新增 `test_udm_core` 宿主单测） | 12-06 | [changelog](changelog.md#2026-12-06) · [driver](driver/driver.md#arch-9-驱动模型pci-总线--pci_driver--net_device--块层解耦) |
| **串口与 TTY 链路微重构（Phase 1–4）**（抽取架构中立 `uart_ops` / `serial_core.c` 与三款纯芯片驱动 `uart_{ns16550,pl011,geni}.c`；收敛统一 RX 排空与 100 Hz 轮询；解耦 `tty_driver_ops`、双架构共享 `console_sink` 并统一 `OPOST\|ONLCR`；新增 `serial_x86_leak` / `uart_hw_type_dispatch` 边界审计规则） | 12-06 | [changelog](changelog.md#2026-12-06) · [driver](driver/driver.md#串口与控制台-tty-链路) |
| **中立目录归位第二轮**（`kernel/driver/{serial,pit,virtio-net}.c` 下沉 `kernel/arch/x86_64/driver/`，移除 `kernel/Makefile` 的 `filter-out driver/pit.c` 特例与 `ARCH_PLATFORM_C_SOURCES` 中的 `driver/pit.c`；`kernel/driver/*.c` 全量通过 aarch64 `-fsyntax-only` 且中立目录零 `<arch/io.h>` / `<intr/apic.h>` 残留） | 12-05 | [changelog](changelog.md#2026-12-05) |
| **x86_64 signal 帧 FPU 区闭环**（`struct sigframe` 200→720 B 含 16B 对齐 `fp[512]@208`；交付堆上 `fxsave64` 保存、sigreturn 两段复制 + `MXCSR` 保留位清洗 + `fxrstor64` 恢复；双架构对齐） | 12-05 | [changelog](changelog.md#2026-12-05) · [signal](signal/signal.md) |
| **aarch64 网络栈 1A · 接入 lwIP 构建**（产品内核纳入 `kernel/net/` + `ipc/mbox.c` + `syscall/sys_net.c` 与 45 个 lwIP 对象；端口头 `SSIZE_MAX` 宏重定义消除；自测变体仍关闭网络；`OS01_HAS_NET` 仍为 0） | 12-05 | [changelog](changelog.md#2026-12-05) |
| **aarch64 网络栈任务 2 · 接通启动与 socket ABI**（产品内核 `OS01_HAS_NET=1`、13 项 native socket syscall 52–64 开放、自测仍 0；`net_lwip_start()` 记录 netif up 与 `dhcp_start` 结果；单核 QEMU 有卡 / 无卡产品态探针双模式通过，含宿主 TCP 实收实发与负向控制） | 12-05 | [changelog](changelog.md#2026-12-05) |
| **Dragon Q8B ACPI `MCFG` → PCIe ECAM 闭环**（UEFI 可选打包 `MCFG` + 共享 `parse_mcfg()` + 内核 `s_pcie_topology` 写入 + UEFI PCI BDF 白名单；Q8B 真机 `lspci` 验收通过） | 12-05 | [changelog](changelog.md#2026-12-05) |
| **Dragon Q8B USB 根盘启动闭环**（`q8b-xhci` 接管 SC8280XP DWC3 + SMMUv2 只读校验；真机 `root=usba2` / `boot=usba1`、8 核 PSCI SMP、拉起 `init` / `terminal` / BusyBox `ash`） | 12-05 | [USB 引导复验](driver/aarch64-usb-boot-qualification.md) |
| **Dragon Q8B GENI SE 串口 RX 闭环**（按上游 `qcom_geni_serial` console-poll 算法补轮询 RX；真机键入/回显正常） | 12-05 | [changelog](changelog.md#2026-12-05) |
| **aarch64 网络栈任务 3 · 移植网络 E2E**（`qemutests/aarch64_network_e2e.py` 三场景 + `/proc/netstat` IRQ/轮询归因 + `restore_pt_regs` 中断竞态修复） | 12-05 | [changelog](changelog.md#2026-12-05) |
| **RSS 1 + RSS 2 闭环**（`mm` 驻留字节记账 + `/proc/<pid>/status` 可选 `VmRSS` + monitor 进程内存列；宿主契约 + 双架构 QEMU/systest 差值覆盖） | 12-04 ~ 12-05 | [changelog](changelog.md#2026-12-05) · [memory](memory/memory.md#rss-记账与进程内存列2026-12-04--2026-12-05-闭环) |
| **动态链接器 T4 aarch64 对齐闭环**（aarch64 `PT_INTERP` 装载 + `libc.so` / `ld.so` 随镜像发布 + T1/T2/T3/T3B systest 夹具跑通 QEMU E2E；标准用户程序改动态链接 `libc.so`） | 12-05 | [changelog](changelog.md#2026-12-05) · [syscall](syscall/syscall.md#动态链接器t1t2t3t4-已闭环双架构) |
| **内存管理架构边界评审 minors 闭环（M-2..M-5）**（夹具旧路径注释清理；`mm_header_boundary.py` flag 传递重构为 `--` 手工切分 + 整条编译命令逐字透传 + harness 单测；shadow mmu.h 补 stdbool；M-3 审计粒度裁决维持目录级并记入处置台账） | 12-05 | [changelog](changelog.md#2026-12-05) · [处置台账](testing/audit-dispositions.md) |
| **monitor 计划遗留 parked 项闭环（②⑥⑪）**（新增 late 内核自测 `sched_accounting`：tick 粒度钉死跨 CPU busy/idle 归因、守恒与 epoch 幂等；`monitor_sample.procs_valid` 区分「扫描未跑」与「真无进程」，model 未扫描轮保留行；file_free 理论态 invariant 注记 + 宿主契约钉死安全行为） | 12-05 | [changelog](changelog.md#2026-12-05) |
| **x86 PTE 权限评审 deferred minors 闭环**（selftest 中间表 PA 提取 `PAGE_4K_MASK` → `X86_PTE_4K_PA_MASK` 共 10 处；删除零用户含糊别名 `PAGE_PAT`；`test_x86_vmm_backend.c` 补文件尾换行） | 12-05 | [changelog](changelog.md#2026-12-05) |