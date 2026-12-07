# OS01 优化路线图

> **基准**：`77c1948`（master，2026-12-07）　**日期**：2026-12-07

本文件**只列未完成 / 进行中**的规划项，且只保留**状态与指针**——每个缺口的现状、证据、文件行号与剩余范围记在专题文档里。已完成工作见 [`changelog.md`](changelog.md)，近期闭环条目另见本文件末尾的「近期闭环索引」，文档全景见 [`README.md`](README.md)。

**专题底账**（改代码前先读对应文档）：[`arch.md`](arch.md)（aarch64 能力齐平）· [`syscall/syscall.md`](syscall/syscall.md)（P5）· [`gui/gui.md`](gui/gui.md)（P3）· [`driver/driver.md`](driver/driver.md)（P4 + aarch64 USB/显示）· [`build/build.md`](build/build.md)（P1 插桩）· [`libc/libc.md`](libc/libc.md) · [`signal/signal.md`](signal/signal.md) · [`fs/filesystem.md`](fs/filesystem.md) · [`testing/testing-policy.md`](testing/testing-policy.md)

## 待办总览

| 优先级 | 主题 | 未完成项 | 备注 |
|-------|------|---------|------|
| **P0** | 工程与测试基础设施 | 0 | — |
| **P1** | 安全加固 | 1 | UBSan/KASan 后续 3 项（栈插桩 / 全局插桩 / aarch64 接入） |
| **P2** | aarch64 适配 | 4 | 能力齐平 3（[网络栈后续](#aarch64-网络栈接入) / PCIe 二期 / E2E 套件）· 真机阻断 1（GICv2 Group 1 交接取证；非 BSP `psci` 为有意不支持的边界，不计待办） |
| **P2** | 架构治理 / 扩展性 | 12 | [UDM 生产接线与驱动迁移](#udm-生产接线与驱动迁移arch-9-二期后续)（PCI/VirtIO-MMIO/Platform-xHCI/USB-HID/Inspect 已完成生产接线与宿主+x86 QEMU 验收；剩余 RPi5/Dragon Q8B 真机 `cat /proc/devices` 实机取证及后续新驱动如 NVMe） · [子系统与跨架构治理](#p2-子系统与跨架构治理代码去重与抽象校准)（第一轮 `DUP-1..4` / `ABS-S1..4` 已闭环；当前待办 11 项：代码去重 `DUP-5..9` · 抽象过浅 `ABS-S5..6` · 抽象过深 `ABS-D1..4`） |
| **P3** | GUI | 8 | GUI-4/5/6 + 优化验证 4 + aarch64 GUI 栈 1 |
| **P4** | 硬件适配 | 5 | USB 2 · NVMe · HPET · ACPI S3 |
| **P5** | ABI 扩展 / 兼容性 | 9 | syscall 与 libc 缺口，底账见 [`syscall/syscall.md`](syscall/syscall.md#roadmap-p5-abi-扩展--兼容性缺口技术底账) |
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
| [aarch64 网络栈后续](#aarch64-网络栈接入) | 首期 QEMU `virt`（1A / 1B / 任务 2 / 任务 3）已闭环。**剩余**：① aarch64 SSH 实际登录验证（Dropbear 已随两架构镜像装盘并由 `inittab` 自启）② RPi5 与 Dragon Q8B 真机网卡驱动及 IRQ / DMA 验证 | 复用现有 VFS、用户态、定时器、GIC 和 virtio-mmio |
| PCIe 总线二期 | **剩余**：① Type 1 桥（`pcie-root-port`）INTx swizzle（全树无实现）② 更多 PCIe 驱动跨架构（`virtio-pci` 未接；virtio-blk 已跨架构共用 `virtio-mmio` 门面，但那不是 virtio-pci）③ **`dma-ranges` 翻译**（全树零命中）。底账见 [`arch.md`](arch.md#缺口-1pcie-总线二期与设备生态) | PCIe 一期 ✅ |
| E2E 套件 aarch64 化 | `test-qemu` 的 **27 个 x86-only 套件**全部未解禁（较上次复核的 25 个新增 `dynamic-smp` / `dynamic-smp-product`，二者均为 x86-only，属新增而非解禁，aarch64 覆盖面未退步）；aarch64 侧有 `test-aarch64 MODE=<...>`（**共 21 种 MODE**）+ `test-aarch64-pcie` + `SUITE=aarch64-*` 16 项 + `test-contract`。**`systest` 已接入**，但 harness 已改为**动态解析** `total/failed`（旧的 `total=122 passed=121` 固定口径已失效）；**2026-12-05 补齐 T1/T2/T3/T3B 动态链接夹具并跑通 aarch64 QEMU E2E**（aarch64 侧 `ld.so` + `libc.so` 随镜像发布，动态链接能力与 x86_64 齐平）；**SMP `--cpus 2` 下 `poll` 偶发挂起待排查**——且 **`MODE=systest` 未进入任何 CI job**（CI 只跑 `smp` / `gic-spi` / `sync-fault` / `m3-probe` / `sched` / `no-ack` / `sched-ap` / `sched-wake` / `sched-tick` / `m1-*` / `boot-contract`），该挂起目前无自动门禁可捕获 | 无硬前置 |

### aarch64 网络栈接入

首期（QEMU `virt` 上开放 `OS01_HAS_NET` 并跑通 `SUITE=network` 等价验收）已于 2026-12-05 闭环：产品内核开放网络栈与 `/proc/netstat` 唤醒归因，`make PROFILE=aarch64-clang test-aarch64-network`（`qemutests/aarch64_network_e2e.py`）覆盖单核 IRQ、单核轮询回退与双核 SMP 全链路；首期通过 virtio-mmio 接入，独立于 PCIe 二期。闭环记录见 [`changelog.md`](changelog.md#2026-12-05)。

| 后续项 | 剩余范围与验收 |
|--------|----------------|
| aarch64 SSH 登录验证 | Dropbear 已随两架构镜像装盘（`config/rootfs.mk` 的 `/bin/dropbear`）并由 `config/inittab` 的 `sshd:once` 自启，`mk/components/dropbear.mk` 支持 aarch64；**剩余**为 QEMU 端口转发（`SSH=on`）下的实际登录验证 |
| 真机联网 | RPi5 与 Dragon Q8B 各自的网卡驱动及 IRQ、DMA 验证 |

### 真机阻断：树莓派 5 & Radxa Dragon Q8B

两块真机的早期内核路径与 USB 根盘启动均已打通：RPi5 与 Dragon Q8B 均已通过真机 USB 根盘引导至 `init` → BusyBox ash；Q8B 另已通过 ACPI `MCFG` → PCIe ECAM 的 `lspci` 验收。

| 问题 | 类别 | 状态 / 剩余解法 | 底账 |
|------|------|-----------------|------|
| **GICv2 Group 0 / NS Group 1 交接取证** | 条件阻断 | ✅ 软件侧已就绪（PMR 写后读回审计已在代码中）；**仍待** TF-A Group 1 实测 + 实机 IRQ 覆盖（CNTP 每核 / 定向 SGI / **物理 SError 注入**）——其中 **PL011 RX→TTY 已由 RPi5 取得真机证据**（2026-11-28，MSI-X 路径，**不属** TF-A Group 1 交接） | [`arch.md`](arch.md#aarch64-serror-与-gicv2-phase-22026-11-21) · [RP1 IRQ](testing/aarch64-rp1-irq.md) |
| **非 BSP CPU 强制 `enable-method=psci`** | 平台边界 | ⚠️ **有意不支持**（非待修 bug）——DTB 解析在「多于一个非 psci CPU」或「唯一非 psci CPU 不是 BSP」时返回 `-3` FATAL；全树**无 spin-table 实现**。如需支持须新写 AP 启动路径。RPi5 走 PSCI 不触发该门 | [`arch.md`](arch.md) |

**平台能力上限（非阻断）**：PA 上限 40-bit / 1 TiB（未实现 `PARange` 动态探测——全树无 `ID_AA64MMFR0` 读取，IPS 为编译期硬编码）；identity map 默认 [0x0, 0x80000000)，启动块 ≥ 0x80000000 时扩到 [0x0, 0xC0000000)。详见 [`arch.md`](arch.md#平台能力上限非阻断选型需知)。

### UDM 生产接线与驱动迁移（ARCH-9 二期后续）

UDM-1..4 底座及首批生产驱动（PCI 枚举/BAR 探测、`root_diag` + `/proc/devices` 快照、VirtIO MMIO `virtio-blk`、RP1/Q8B Platform xHCI、USB Boot HID 与任务上下文 `device_hot_unplug()`）已完成生产接线并通过全部宿主测试与 x86_64 QEMU 验收。剩余仅实机/后续范围：

| 任务 | 剩余范围 | 前置 |
|------|----------|------|
| **UDM 真机取证与后续驱动扩展** | ① RPi5 与 Dragon Q8B 真机入 ash 采集 `cat /proc/devices`（核对 `os01,rp1-xhci` / `os01,q8b-xhci` 与 USB 根盘/HID 条目，本环境无真机未测；另 headless aarch64 QEMU 在 `[sched] idle-ready` 卡死属 `10e3c32b` 基线既有问题）；② 后续新硬件（NVMe、ACPI S3 等）按 [`driver/driver.md`](driver/driver.md#udm-生产接线2026-12-06) 接入 UDM | UDM 生产接线 ✅ |

## P2 子系统与跨架构治理（代码去重与抽象校准）

第一轮（`1de664c8`）识别的 13 项中已有 **8 项闭环**（`DUP-1..4` 与 `ABS-S1..4`，见 [`changelog.md`](changelog.md) 与文末「近期闭环索引」）。基于 `77c1948`（含 UDM-1..4 生产接线与第一轮重构后树状）复扫，保留第一轮未闭环的 5 项（`DUP-5..6`、`ABS-D1..3`），并新增第二轮识别的 **6 项可独立验收原子任务**（`DUP-7..9`、`ABS-S5..6`、`ABS-D4`），合计 **11 项**。所有任务均默认保持双架构零行为回归，且不阻塞主线功能开发。

### 一、同类对象冗余与重复代码收敛（DUP-5 .. DUP-9）

| 任务 | 冗余对象与现状证据 | 重构范围与目标 | 独立验收标准 | 依赖 |
|---|---|---|---|---|
| **DUP-5：VirtIO-net 协议层与传输层解耦（PCI Legacy vs MMIO）** | `kernel/arch/x86_64/driver/virtio-net.c`（685 行，PCI BAR0 I/O）与 `kernel/driver/virtio_net_mmio.c`（773 行，virtio-mmio）各自重复实现 `virtio_net_hdr` 封装、RX/TX 环形队列管理、lwIP `pbuf` 收发桥接、`net_device` 注册与隔离/回收状态机 | 抽取中立核心承载 VirtIO-net 协议与 lwIP 桥接逻辑，定义薄传输接口 `struct virtio_net_transport_ops`（队列发布/通知/中断确认/MAC 读取/复位），由 PCI Legacy 与 MMIO 各自实现轻量适配器。**落位待定**：核心放 `kernel/driver/`（与 `virtio_net_mmio.c` 同层）还是 `kernel/net/` | ① 中立核心不含任何 I/O 端口或 MMIO 寄存器偏移 ② x86_64 `SUITE=network`（11/11）与 `test-aarch64-network` 既有通过项零退步 ③ 设备隔离/故障注入 hosttests 全绿 | 可独立推进；与 DUP-8 / UDM VirtIO 总线衔接 |
| **DUP-6：AArch64 板级 xHCI 附着、DMA 与 Unwind/Early-FB 去重** | ① `kernel/arch/aarch64/driver/rp1_xhci.c`（371 行）与 `q8b_xhci.c`（311 行）重复实现 DWC3 Host 校验（`dwc3_is_host` vs `q8b_dwc3_is_host`）、MMIO 附着与 `SUBSYS_INITCALL` 骨架——两者现已同经 UDM `platform_bus` 绑定 ② `kernel/driver/xhci_dma.c`（180 行）与 `kernel/arch/aarch64/driver/xhci_dma.c`（129 行）同名跨层，两者仍各有 `#if defined(__aarch64__)` 屏障 ③ `kernel/arch/{x86_64,aarch64}/intr/unwind.c`（236 vs 209 行）重复栈帧遍历与符号打印；`kernel/arch/*/runtime/printk_fb.c` 重复 `Pos` 初始化 | 拆为两小步落地：① 抽取 DWC3/Platform xHCI 公共附着辅助（须与 `platform_bus` 抽象对齐，不另造门面）并将非一致 DMA cache 维护收敛至 `<arch/cache.h>`（消除 `driver/xhci_dma.c` 内联汇编）② 抽取中立 `kernel/core/unwind.c` 帧遍历骨架（架构仅提供 `arch_unwind_step` 与 fault fixup）及 `printk_fb` 公共初始化 | ① `rp1_xhci`/`q8b_xhci` hosttests 与 aarch64 `test-aarch64-usb-hid` 全绿 ② `kernel/driver/xhci_dma.c` 零 `#ifdef __aarch64__` ③ 双架构 `unwind` 自测（含 `trace_probe` / `fault_probe`）全绿 | 无 |
| **DUP-7：UEFI GOP 显示模式优选逻辑双架构收敛** | `boot/uefi/arch/x86_64/boot.c:77-123` 与 `boot/uefi/arch/aarch64/boot.c:631-669` 的 `arch_setup_graphics()` 各自重复实现 GOP `LocateProtocol` → `QueryMode` 遍历优选 → `SetMode` → `capture_graphics(ctx)`（而 `capture_graphics` 本身已中立于 `boot/uefi/main.c:86`），且两架构分辨率打平策略与无 GOP 容错口径漂移 | 将 GOP 模式遍历与 `SetMode` 逻辑上提至 `boot/uefi/main.c`（如 `uefi_setup_graphics(ctx, config, strict)`），双架构 `arch_setup_graphics()` 仅传策略参数或直接复用 | ① 双架构 `boot/uefi/arch/*/boot.c` 删除重复 GOP 循环，统一分辨率打平规则 ② 双架构 UEFI 引导镜像编译通过，x86_64 `SUITE=gfx` 与 aarch64 QEMU 显示/无头双模式启动均通过 | 无 |
| **DUP-8：UDM VirtIO-MMIO 传输适配器上提（消除 `virtio_blk` 私有绑定）** | `kernel/driver/virtio_blk.c:373` 在块驱动内部私自实现通用 `s_virtio_mmio_transport_ops`（`struct virtio_transport_ops`）并直接触发 `virtio_device_register()` + `bus_bind_all(virtio_bus_type_get())`；同层 `kernel/driver/virtio_mmio.c` 与 `virtio_net_mmio.c` 均未共享该适配器，导致每类 VirtIO-MMIO 设备需重复包装传输层 | 将 `virtio_mmio` 的 `struct virtio_transport_ops` 实现与 MMIO 槽位枚举/注册上提至 `kernel/bus/virtio/`（或 `kernel/driver/virtio_mmio.c`），让 `virtio_blk` 仅保留块设备 `virtio_driver` 逻辑，并为 `virtio_net_mmio`（配合 `DUP-5`）提供现成 UDM 传输底座 | ① `kernel/driver/virtio_blk.c` 不再定义 `struct virtio_transport_ops` ② `test_udm_buses`、aarch64 `virtio-blk` 根盘挂载与 `/proc/devices` VirtIO 条目输出全部通过 | 无（先于或协同 `DUP-5`） |
| **DUP-9：双架构 CPU 特性缓存 / 熵降级状态机与 `file.c`/`poll.c` FD 分发收敛** | ① `kernel/arch/{x86_64,aarch64}/cpu/features.c`（48 vs 40 行，61.4% 相似）重复实现原子单例缓存；`kernel/arch/{x86_64,aarch64}/cpu/random.c`（114 vs 159 行，51.3% 相似）重复「强源×4 → 弱源×4 → 失败清零」状态机 ② `kernel/fs/file.c`（1561 行，第 872/1225/1453 行共 3 处大型 `switch (f->type)`）与 `kernel/fs/poll.c:190` 按 `FD_*` 枚举集中扇出，新增 FD 类型须跨 4 处同步修改 | 拆为两小步独立验收：① 将 `cpu_features` 缓存与 `random` 降级状态机上提为中立实现（架构仅提供单次探测/64 位取数原语）② 为 `file_t` 引入轻量 `struct file_ops`（`read`/`write`/`ioctl`/`poll`/`close`），收敛 `file.c` 与 `poll.c` 中的重复 `switch (f->type)` 扇出 | ① `test_entropy_quality` / `test_at_random*` / `test_aarch64_rndr_encoding` 与双架构 `cpu_features` hosttests 全绿 ② `file.c`/`poll.c` 消除集中式 `switch (f->type)`，双架构 `systest`（含 pipe/pty/socket/regular/devfs/poll/select）全绿 | 无 |

### 二、硬件架构中立抽象过浅治理（ABS-S5 .. ABS-S6）

| 任务 | 过浅表现与架构泄漏证据 | 收口目标 | 独立验收标准 | 依赖 |
|---|---|---|---|---|
| **ABS-S5：清零中立内核目录残余的 10 处架构 `#ifdef`** | `ABS-S1..4` 后中立目录仍残余 7 文件 / 10 处条件编译：① `kernel/include/memory/uaccess.h:88,116`（ABS-S1 仅将 `gfx.c` 的 `#ifdef __x86_64__` 与 `__builtin_memcpy` 移入中立头）② `kernel/include/driver/ahci.h:231`（手写 `dsb st`）与 `kernel/driver/xhci_dma.c:11`（手写 `dsb sy`）绕过 `<arch/barrier.h>` ③ `kernel/driver/xhci.c:513` 的 `xhci_delay_ms()` 按 `#if defined(__aarch64__)` 分叉 ④ `kernel/driver/xhci_msc.c:208` 与 `xhci_hid.c:1018` 在中立 USB 类驱动硬编码 `{ "device-boot", "rp1-xhci", "q8b-xhci" }` ⑤ `kernel/syscall/sys_native.c:17,53,57` 残留 3 处 `OS01_SELFTEST && !defined(__aarch64__)` | ① 将 `uaccess_fault_begin/end` 实现下沉至 `<arch/*/uaccess.h>` ② 用 `<arch/barrier.h>` 替换 `ahci.h`/`xhci_dma.c` 手写 `dsb` ③ 提供中立 `kernel/time/delay`（`mdelay`/`udelay`）替换 `xhci_delay_ms` 分支 ④ `xhci_{msc,hid}` 依赖改为中立阶段或 `usb` 总线就绪而非板级驱动名 ⑤ 将 `sys_native.c` 自测钩子收口为中立空内联 hook | ① `grep -rn -e '__x86_64__' -e '__aarch64__' kernel/ --exclude-dir=arch --exclude-dir=selftest`（排除 `kernel/include/arch/`）返回 **0 命中** ② 补入边界审计防回潮 ③ 双架构全量构建、`hosttests`、x86_64 `SUITE=gfx,usb-boot,usb-hid` 与 aarch64 `test-aarch64-usb-hid` 全绿 | 与 `DUP-6` 协同处理 `xhci_dma.c` |
| **ABS-S6：将 AArch64 专属头 `kernel/include/arch/aarch_percpu.h` 下沉至 `arch/aarch64/`** | `ABS-S3` 下沉了 x86 专有头，但遗漏 161 行的 `kernel/include/arch/aarch_percpu.h`：该头直接 `#include <arch/aarch64/{boot_offsets,dtb,spinlock}.h>`，全部 4 个内核调用方均在 `kernel/arch/aarch64/`（另 1 处为 `hosttests/cases/test_aarch64_boot_desc.c`），滞留中立头目录破坏 `include/arch/` 对称性 | 将 `kernel/include/arch/aarch_percpu.h` 移至 `kernel/include/arch/aarch64/boot_percpu.h`（更新 5 处引用），并在头文件边界审计中禁止任一架构专有头滞留 `kernel/include/arch/` 顶层 | ① `kernel/include/arch/aarch_percpu.h` 不再存在 ② 双架构全量构建 + `test_aarch64_boot_desc` 等全部 `hosttests` 通过 ③ 头文件边界审计同时覆盖 x86 与 aarch64 专有头 | 无 |

### 三、硬件架构中立抽象过深治理（ABS-D1 .. ABS-D4）

| 任务 | 过深表现与冗余分层证据 | 简化目标 | 独立验收标准 | 依赖 |
|---|---|---|---|---|
| **ABS-D1：拍平微型单函数转发文件与过碎门面** | ① `kernel/arch/{x86_64,aarch64}/cpu/auxv.c`（各 8 行，仅返回架构名字符串）+ `<arch/auxv.h>` ② `kernel/arch/{x86_64,aarch64}/platform/subsys.c`（各 22 行，函数体完全一致，仅 x86 夹带 `arch_boot_rsdp` 迫使 `<arch/subsys.h>` 暴露 x86 符号）③ `kernel/arch/x86_64/platform/clocksource.c`（7 行转发）+ `kernel/arch/aarch64/platform/clocksource.c`（14 行重写 `cycles*mult>>shift`）+ `<arch/clocksource.h>` ④ `kernel/sched/arch_kernel_thread_entry.c`（20 行 panic 弱桩，双架构均已有强汇编实现）与 `kernel/sched/context_return.c`（15 行 3 跳薄壳） | ① 用编译期常量/内联宏（如 `ARCH_AUXV_PLATFORM`）取代双 `auxv.c` ② 将 `subsys_register_initcalls(__subsys_init_start, __subsys_init_end)` 收归 `kernel/subsys/subsys.c`，`arch_boot_rsdp` 下沉至 `arch/x86_64/` ③ 将 `clocksource_read_ns()` 统一回 `kernel/time/clocksource.c`（x86 仅提供 1 行 `arch_cycle_offset()`，删除双 `platform/clocksource.c`）④ 移除多余的 `arch_kernel_thread_entry.c` 弱桩（改为强契约链接报错）并将 `context_return.c` 并入 `sched/core.c` | ① 删除至少 7 个微型转发 `.c` 文件及对应冗余门面头 ② `hosttests`（含 `test_clocksource`）与双架构全量编译、QEMU 冒烟通过 ③ `kernel/include/arch/subsys.h` 不再暴露 `arch_boot_rsdp` | 无 |
| **ABS-D2：收敛中断分发过度分层与危险 weak 弱桩** | 中断路径横跨 6 个 TU：`kernel/intr/{dispatch,irq,arch_irq_hooks,vector_dispatch}.c` + `kernel/arch/{x86_64,aarch64}/intr/dispatch.c`。其中 `kernel/intr/arch_irq_hooks.c`（69 行）用 6 个 weak 桩将「架构漏接 IRQ 钩子」从链接期错误推迟为运行期静默丢中断或 halt；`kernel/intr/vector_dispatch.c`（31 行）硬编码 x86 256 向量表却挂在中立 `kernel/intr/` 下（其头 `kernel/include/intr/vector_dispatch.h` 同在中立目录） | ① 将 `vector_dispatch.c` 下沉至 `kernel/arch/x86_64/intr/`（它是 x86 256-vector 模型，非中立抽象）② 审计 `arch_irq_hooks.c` 中 6 个 weak 默认：对必须由架构实现的钩子（`arch_irq_select_controller`/`arch_irq_dispatch`）去除 weak 默认改为强链接契约，仅保留确有合理默认语义的转换函数 ③ 合并 `kernel/intr/dispatch.c` 中仅一层转调的薄壳 | ① `kernel/intr/` 目录零 x86 256-vector 硬编码 ② 故意省略架构 IRQ 后端时链接期直接报错（可由 `kernel_build_probe.py` 验证）③ 修复既有 `test-aarch64-audit` 中 `intr-dispatch-audit` 漂移检查与双架构中断/GIC/APIC 回归全绿 | 建议与 Parked 中 `intr-dispatch-audit` 既有失败一并评估 |
| **ABS-D3：清理伪通用单实现弱门面（`arch_fb_write` 与 `kernel/arch/thermal.c` 归位）** | **部分完成**：验收 ② 已随 ABS-S2 达成——`kernel/core/printk.c` 改用特性门控 `OS01_HAS_FB_WRITER_LEASE`，不再有 `#if defined(__x86_64__)`。**剩余** ① `kernel/driver/arch_fb_write.c`（72 行，含 `arch_fb_write_begin/end` 与 `fb_copy_rgb32` 三个 weak 桩）仍为 aarch64 提供伪通用默认，抽象未闭合却平添一层弱符号间接调用 ② `kernel/arch/thermal.c`（174 行）仍孤立在 `kernel/arch/` 根目录（不被 `ARCHDIR` 通配符扫描，需 `kernel/Makefile` 硬编码特例），且目前仅 x86 有实现 | ① 让 `fb_write_begin/end` 直接由中立 `kernel/driver/fb_state.c` 统一托管（无 display coordinator 时自然退化为直接读写，移除 `arch_fb_write.c`）② 将 `kernel/arch/thermal.c` 移入中立 `kernel/driver/thermal.c`（或 `kernel/subsys/thermal.c`），消除 `kernel/arch/*.c` 根目录特例 | ① 移除 `kernel/driver/arch_fb_write.c` 与 `kernel/arch/thermal.c` 根目录特例 ② `printk.c` 中 `PRINTK_FB_WRITER_LEASE` 不再依赖 `#ifdef __x86_64__`（已达成，随 ① 加回归保护） ③ x86_64 `test_thermal_*` / `SUITE=gfx` 与 aarch64 framebuffer 启动冒烟全绿 | 剩余范围可独立验收 |
| **ABS-D4：收敛 UDM `pci_bus_type` 与旧 `pci_core` 双轨注册桥接层** | `kernel/bus/pci/bus.c`（196 行）的 `s_pci_bus_type` 目前仅作为旧 `kernel/bus/pci/core.c`（1214 行，含独立 `s_pci_drivers_head` 链表、`pci_register_driver()`、`pci_bind_all()`）之上的二次桥接：枚举时先注册旧驱动链表、再镜像 `pci_bar` 到 `device.resources[]`、再调 `device_register()` 并额外 `device_get()` 维持双所有权，形成「UDM 总线层 → PCI 桥接层 → 旧 PCI 注册表」三层叠加 | 让 `pci_bus_type` 直接消费统一 `device/core.c` 设备与驱动注册表完成匹配与绑定（保留 `.pci_drivers` 链接段声明与 `PCI_DRIVER_DECLARE` 宏兼容），消除 `bus.c`/`core.c` 之间的双所有权与重复驱动链表 | ① 删除 `pci/core.c` 中独立的 `s_pci_drivers_head` 双轨绑定循环（由 `bus_bind_all()` 统一调度）② `test_udm_buses` / `test_udm_core` / PCI 故障注入 hosttests 全绿 ③ x86_64 全量设备启动与 aarch64 `test-aarch64-pcie` 零回归 | 无 |

**推荐推进批次**（全部可按单任务开独立 PR 验收）：
1. **高收益快赢（低风险、立即可并行）**：`ABS-S6`、`ABS-D1`、`DUP-7`、`ABS-S5`
2. **驱动与总线结构收口（中风险、显著减债）**：`DUP-8`、`DUP-6`、`ABS-D3`、`ABS-D4`
3. **深水区架构收敛（高收益、需完整双架构 E2E 门禁）**：`DUP-5`、`DUP-9`、`ABS-D2`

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
| aarch64 GUI 栈 | **显示基础已就绪**（2026-11-28，Bochs Display PCIe 驱动 + aarch64 默认 QEMU 显示）。**仍缺**：① `gfx`/`gui`/`gui-desktop` E2E 套件仍是 x86-only ② 真机分辨率仍受 TF 卡 VideoCore `config.txt` 约束 | 显示驱动 ✅ |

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

依赖链：`ELF loader ✅ → 动态链接器 T1/T2/T3/T4 ✅（双架构）→ Alpine apk/musl`；`futex ✅ → clone → pthread`；`socket ✅ → AF_UNIX`；`mbedTLS ✅（仅入库为 `libmbedtls.a`，未接入 BusyBox）→ HTTPS`。

| 项 | 剩余范围 |
|----|----------|
| 动态链接器 | **T1/T2/T3 已闭环（2026-11-28，x86_64）；T4 aarch64 对齐已闭环（2026-12-05）**——aarch64 `user_elf.c` 支持 `PT_INTERP` 装载，`ld.so` + `libc.so` 随 aarch64 镜像发布，`MODE=systest` 的 T1/T2/T3/T3B 动态链接夹具跑通 QEMU E2E。剩余：① dlopen/dlsym ② GNU hash（库侧严格拒绝）③ `.so` 内 TLS ④ lazy PLT（当前 eager）⑤ 解释器 ABI 裁决——GNU-note 主镜像 + PT_INTERP 维持 exec 两入口 `-ENOEXEC`，打开前须先裁决「解释器任务级 ABI 分流」 |
| rt_sigaction | 现代信号语义（SA_RESTART / si_value / 实时信号）——**载体已有**（`sys_native_signal` 存取 `sa_flags`/`sa_mask`/`sa_restorer`，trap 侧合入 `sa_mask`，libc `sigaction()` 是真实入口），**但三项语义 0/3**：内核仍无原生 `SYS_sigaction`，兼容层只转发到 `SYS_signal`，`SA_RESTART` 全树零消费、无 `si_value`、无实时信号（`NSIG 32`） |
| clone/pthread | 内核无 `SYS_clone`（Linux nr 56 直接映射到 `SYS_fork`）；libc 只声明 mutex 一族，无 `pthread_create` / 线程 / 条件变量 / 信号量 / 递归 mutex。**x86_64 线程上下文前置已闭环**（2026-11-24） |
| FIFO 命名管道 | `S_IFIFO` 语义 + mkfifo（当前仅有 pipe 的合成 stat，无 mkfifo） |
| 作业控制（剩余） | **只剩 stop/continue 状态机 + SIGCONT 恢复 + shell 的 bg/fg/jobs**——`TASK_STOPPED` 有定义但内核无任何置位点，TTY 明确丢弃 VSUSP 字符。**控制终端与前台进程组语义已具备**（`fg_pgrp`、`tcsetpgrp`、`SYS_setpgid` 自动同步、`tcsetpgrp` 的 guest 侧覆盖），无需重做 |
| /proc 完善 | `/proc/<pid>/stat` 不存在；`status` 仍缺 signal mask 与 utime/stime（`task_t` 用户/内核 tick 记账前置已随 itimer 闭环）；`cmdline` 完全缺失。相邻进展：per-open 的 `/proc/<pid>/maps` 快照已就绪，但**不属**本项范围 |
| HTTPS/TLS | **HTTPS 能力本身已具备**（BusyBox 1.36 自带 TLS 客户端）；`libmbedtls.a` 已入库但 wget 不链接它。**剩余二选一——接进 BusyBox，或改用 BusyBox 内建 TLS 并放弃 mbedTLS 路线**（现状事实上已冻结为「库侧入库但未链接」）；**并补 guest 端 HTTPS 端到端验证**（当前无 guest 端 `wget https://` 实测证据） |
| AF_UNIX/socketpair | `socketpair()` 是 ENOSYS 桩；内核 `socket_alloc()` **不校验 domain**，请求 `AF_UNIX` 会拿到 TCP/UDP socket 而非报错——**这是正确性缺口，不只是缺功能** |
| Alpine apk/musl | musl 二进制包兼容路线——前置裁决见「动态链接器」行的解释器 ABI 裁决 |

## 其他 OS 设计借鉴

| 建议优先级 | 新任务与首版范围 | 完成条件 | 设计来源 |
|---|---|---|---|
| P1 | **让用户程序主动收紧系统调用权限**。借鉴单向收紧原则，首版允许程序在打开输入后放弃后续路径打开权限；原生和兼容入口共用策略，限制随 fork/exec 继承。 | 两架构 systest 证明：已打开的 FD 仍可读，`open` 和 `openat` 均被拒绝，子进程和替换后的程序维持限制，再次调用也无法恢复权限。兼容入口在支持它的 profile 上覆盖。 | OpenBSD 允许进程逐步放弃一组操作。[pledge(2)](https://man.openbsd.org/pledge.2) |
| P5 | **为用户态事件循环提供持久订阅**。在现有 poll 就绪判定上试做 BSD 风格的事件队列，首版只接管道可读和单调时钟定时器，供终端或桌面循环一次等待两类事件。 | systest 覆盖先写后订阅、先订阅后写、定时器到期和删除订阅；关闭管道再复用同一 FD 编号时，新管道不得收到旧订阅的通知。**前置**：aarch64 SMP 验收前先关闭上文的 poll 偶发挂起问题，并把 `MODE=systest` 纳入 CI，否则该挂起无门禁可捕获。 | BSD kqueue 的注册、就绪检查与批量取回机制。[kqueue(2)](https://man.openbsd.org/kqueue.2) |

权限收紧和事件队列涉及新用户态 ABI，各自先用一个调用方验证语义，再扩大覆盖范围。

---

## Parked（未闭环 follow-on，随时可拾起）

当前仍挂起项（均不阻塞主线）：

- **aarch64 RP1 MSI-X / 控制台 RX 中断评审 deferred minors（2026-11-28）**：
  - RPi5 实机 `rp1_irq_probe` A/B 诊断计数对比（可选）：标准镜像已完成 RPi5 实机冷启动 `PL011 console RX armed via RP1 source=25 intid=160` 与 `ash` 交互验证；如需留存 `irq` vs `poll` 字节计数对比，可再重编诊断镜像执行 `tools/tests/aarch64_rp1_irq_board.py`（详见 `testing/aarch64-rp1-irq.md`）。

- **GUI QEMU suite 中 guest 侧 `test_lvgl` 的用户态 SIGSEGV（2026-10-22 偶发）**：
  - 第二轮修复期间观察到一次（SMP 1 `smoke` 报 `rc=139`，`0x49884D` memset），后续运行与最终干净门禁均未复现。未修、未声称已修。后续需在能复现时抓寄存器/栈再定位。详见 [GUI-2 验证报告](superpowers/reports/2026-10-22-gui-2-validation.md) §7.5。

- **测试配置 QEMU 中 ash 用户态 SIGSEGV（2026-10-24 偶发）**：
  - 验证 terminal ARM 时观察到一次，后续放慢命令发送后通过。尚未定位，详见 [terminal ARM 调查](debug/2026-10-24-fbtest-terminal-arm-validation.md)。

- **消除 NR_CPUS / 动态 SMP 评审 deferred minors（2026-11-29，均 Minor，不阻塞主线）**：
  - **验证/框架**：`qemutests/run_hosttests.py::legacy_errors` 对「打印 `[FAIL]` 但不输出 summary」的 host 二进制仍判 PASS；先修既有 `hosttests/cases/test_xhci_init.c:495` 的同类假绿，再全局收紧。`kernel/selftest/test_bcache.c` 的 `bc_gate[cpu]` 无上界检查（>256 核 AArch64 拓扑会 OOB）。`kernel/selftest/test_aarch64_user_migration.c` 只由既有已坏的 `MODE=user-runtime USER_RUNTIME_CASE=migration` 变体编译，需手工确认链接后再修该变体。`hosttests/cases/test_boot_contract_cpu_prepare.c::main` 仍 `return 0`（失败仅靠 summary banner）。
  - **高核数覆盖**：spec §3.5.3 的 128 核 sched 选核 / IPI 目标遍历 / TLB shootdown 单测未单独存在（65 核已覆盖多字路径，`cpumask` 有 128 核用例）。x86 `dynamic-smp` 无 bit64 握手行（靠 online/ipi_ready/scheduler_ok + 末核证据覆盖）。AArch64 GICv3 16/65 未进 CI，建议加 nightly job。
  - **测试夹具**：host mock 用固定 128 槽 arena 而非 spec 的动态分配（fail-closed，65/128 已覆盖）；`mock_set_num_cpus(TEST_MAX_CPUS+1)` 的拒绝路径无负例测试；`hosttests/mock/pmm_boot_include/percpu/percpu.h` 重复定义 `TEST_MAX_CPUS`（被 `-Wno-macro-redefined` 静默）；新增 `-Wsign-compare` 噪音（`test_boot_services_spawn.c:338`、`test_mbox_interruptible.c:117`、`switch_complete_test_runtime.h:800`）。
  - **KASAN/构建**：KASAN leg 会在共享 `build/x86_64-clang` 留下 ASAN 对象，其后非 KASAN 套件链接失败，需 `make clean` 或隔离 build root；全用户态 KASAN `sched_unblock_blocked` #GP 的既有债已于 2026-11-30 根因闭环并修复——根因不是链表写坏，而是 KASan 构建把栈保护 guard 切成 linux-gnu 三元组的 TLS guard（`%fs:0x28`），内核态无 FS base，修复为 `-mstack-protector-guard=global`（见 [`build/build.md`](build/build.md) 的 `san-ubsan` / `san-kasan` 段与定位报告）。
  - **代码 minor**：`cpumask_alloc_n` 分配的掩码被按全局 `num_cpus` 宽度的 helper 读写，需 capacity 契约或 `_n` 变体；`subsys_cpu_prepare_result()` 按当前 `num_cpus` 拷贝 prepare 时分配的掩码字数（理论耦合）；`benchmark_state_init` re-grow 不释放旧表；PT-root registry 扩容不释放旧表；`sched_balance_init` 在 x86 分配未使用的候选缓冲；`BALANCE_DEBUG_TRACE` 脚手架残留；`aarch64_user_vm_cpu_id` 哨兵与 `g_irq_depth_capacity` 比较而非 `num_cpus`；`gic_send_sgi_mask` GICv2 分支合成 `1u<<cpu` 而非 banked target byte；`gic_irq_config` v3 把 legacy `uint8_t targets` 当逻辑 CPU；`ipi_send_logical` GICv3 两字 128 核掩码上限；UEFI `gicd_base + 0x10000` 无溢出守卫与死分支；`irq_probe.c` GICv2/v3 哨兵 asm 窗口重复约 50 行；stale comments（`kernel/include/arch/smp.h:88` 第三项检查、`trap.c`/`irq_probe.c` 的 `gic_cpu_init`、`kernel/Makefile:600` 的 `gate.h set_tss64`）；`kernel/net/net.c` 与 `kernel/include/arch/aarch64/smp_boot_core.h` 缺文件尾换行；`test_gicv3_mpidr_ipi` 的 SGI1R oracle 复用生产编码器；`hosttests/mock/vmm_gate_test_runtime.h` 的 `void kfree` 与生产 `size_t kfree` 签名漂移。
  - **其它**：`user/monitor/collect.h` 保留 `MONITOR_MAX_CPU=8` 与 1024 字节 `/proc/stat` 读取上限，65 核下 monitor 读不全；`test_aarch64_sched_tick` / `test_aarch64_user_migration` 的 256 槽诊断 arena 对 >256 核拓扑无界；既有 `test_gfx_runner` hash-guard 断言与 `run.mk` 现有文本不一致（分支未触碰 `run.mk` 该段）。

- **Craton 改名暂缓（2026-11-17 用户决定）**：
  - README + boot logo 已改（`13c379be`）并验收；**GitHub repo 名与其余 OS01 字符串（2026-11-17 实测 5159 处 / 926 文件：docs 317、kernel 207、hosttests 154、qemutests 99、user 42、libc 23）明确暂缓**，含 `OS01_*` 构建标识符族（`OS01_PROFILE_FILE` / `OS01_SYSTEST` / `OS01_SELFTEST` 等）、include 路径 `<os01/compiler_rt.h>`、LICENSE/README/AGENTS.md 标题行。机械但广面的替换，宜与 repo 重命名同批做。
  - aarch64 boot logo 字标区缝隙透出灰色 (152,152,152) 底层小字（2026-11-08 起既有，疑为固件/早期控制台文字残留，logo 不做整带清除）：可作日后清理项（画字标前清带）。

- **aarch64 审计门与 EL0 自测的既有失败（2026-12-05 网络任务 2 验收时复核，均未修、未声称已修）**：
  - `make PROFILE=aarch64-clang test-aarch64-audit` 失败于 `intr-dispatch-audit` 的 3 条错误：aarch64 **产品**镜像里 `do_futex_wait` / `do_futex_wake` 为强定义（`SYS_futex` 应留在 x86-only 块）、`arch_context_run_deferred_work` 非弱定义。**与本轮网络改动无因果关系**：任务 1 前的基线产品内核（= 改动前 master）与合并后的 master 各自复跑，得到的 3 条错误完全相同。该失败使目标在 intr-dispatch 之后中止、后续套件不执行；同目标里的 `stack-frame-audit` 单独跑为 `PASS (limit=512B, audited 2123 functions, 2 baseline exceptions tracked, 0 new violations)`。
  - `make PROFILE=aarch64-clang test-aarch64 MODE=el0-selftest` 报 `total=29 passed=24 failed=5`，失败集为 `aarch64_el0_irq` / `aarch64_el0_preempt` / `aarch64_el0_task` / `aarch64_user_mm` / `aarch64_user_fork_cow`；用主仓库未改动的 m4-1 镜像对照，失败集完全相同。既有记录见 [changelog](changelog.md#2026-12-05)，此处补状态指针。

- **clang 23 工具链重建的 aarch64 用户态：busybox `wget` 真实下载路径必崩（2026-12-06 发现，未修）**：
  - **现象**：本机（clang 23.1.5 + lld）重建 `aarch64-uefi` 产品镜像后，`/bin/wget` 真实下载 100% 崩（`--help` 正常、DHCP/DNS/TCP echo 全通）：EL0 写翻译故障 `esr=0x92000046 far=0x44`（NULL+0x44），wget 子进程死于信号 14（ash 报 `WRC=242`），输出文件不创建；`test-aarch64-network` 三场景因此固定 9/11（仅 `wget`/`wget_stalled` fail），`/proc/netstat` 归因、入站 `hostfwd`、SMP 上线等全过。
  - **证据链**：临时插桩内核取故障寄存器（诊断后已还原）——一次 `elr` 落 busybox vaddr `0x1d5e0`＝`read_key`（ash 行编辑代码，与 wget 无关）、`lr` 落 `shell_common.c`；另两次 `elr` 高位漂移（`0xa6ba5e0` / `0xf0605e0`）但页偏移同为 0x5e0 → 控制流污染/野跳转，非确定性高位。
  - **非补丁回归（双重对照）**：无补丁基线 `be1ae1ab` + 同工具链重建镜像崩溃完全相同（同 esr/far）；同机同 clang 23 的 x86_64 `SUITE=network` 11/11 全绿（`wget: PASS`）→ **aarch64 特有**（疑 static-pie 代码生成或 aarch64 exec/COW 链路，未定位）。任务 3 外部沙箱报告的 10/11（仅 DNS fail）来自旧工具链镜像（沙箱 clang 14 无法构建完整 `aarch64-uefi` 镜像）。
  - **修复方向与复验配方**：排查 busybox static-pie（crt0 自重定位）与 aarch64 exec 加载路径的交互；复验＝可写镜像副本 + `qemutests` 的 `generate_diagnostic_dtb`/`qemu_command` + PL011 分片喂 `/bin/wget -O /home/t.out http://10.0.2.2:18080/payload`（宿主起 18080 payload 端点），基线 `be1ae1ab` 重建即可复现。

## 近期闭环索引（2026-12-05 ~ 2026-12-06）

完整「做了什么 / 关键结论 / 验证」见 [`changelog.md`](changelog.md)；此处只列条目名。

| 闭环项 | 日期 | 详情 |
|--------|------|------|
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