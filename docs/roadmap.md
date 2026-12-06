# OS01 优化路线图

> **基准**：`dc22f120`（master，2026-12-05）　**日期**：2026-12-06

本文件**只列未完成 / 进行中**的规划项，且只保留**状态与指针**——每个缺口的现状、证据、文件行号与剩余范围记在专题文档里。已完成工作见 [`changelog.md`](changelog.md)（含近期闭环索引），文档全景见 [`README.md`](README.md)。

**专题底账**（改代码前先读对应文档）：[`arch.md`](arch.md)（aarch64 能力齐平）· [`syscall/syscall.md`](syscall/syscall.md)（P5）· [`gui/gui.md`](gui/gui.md)（P3）· [`driver/driver.md`](driver/driver.md)（P4 + aarch64 USB/显示）· [`build/build.md`](build/build.md)（P1 插桩）· [`libc/libc.md`](libc/libc.md) · [`signal/signal.md`](signal/signal.md) · [`fs/filesystem.md`](fs/filesystem.md) · [`testing/testing-policy.md`](testing/testing-policy.md)

## 待办总览

| 优先级 | 主题 | 未完成项 | 备注 |
|-------|------|---------|------|
| **P0** | 工程与测试基础设施 | 0 | — |
| **P1** | 安全加固 | 1 | UBSan/KASan 后续 3 项（v1 已闭环；原 ④「偶发 LAPIC 影子 `0xff`」已于 2026-11-30 关闭） |
| **P2** | aarch64 适配 | 6 | 能力齐平 3（[网络栈](#aarch64-网络栈接入)（任务 1A/1B/2 已闭环，仅剩任务 3 网络 E2E）/ PCIe 二期 / E2E 套件）· 真机阻断 3 |
| **P2** | 架构治理 / 扩展性 | 1 | [ARCH-9 二期统一驱动模型](#架构治理与统一驱动模型arch-9-二期--udm)（UDM-1..4 长期演进；串口与 TTY 微重构 Phase 1–4 已闭环） |
| **P3** | GUI | 8 | GUI-4/5/6 + 优化验证 4 + aarch64 GUI 栈 1 |
| **P4** | 硬件适配 | 5 | USB 2 · NVMe · HPET · ACPI S3 |
| **P5** | ABI 扩展 / 兼容性 | 9 | syscall 与 libc 缺口（`readv/writev`、`openat/dup3/pipe2`、`alarm/setitimer/getitimer`、x86_64 signal 帧 FPU 区已闭环） |
| **横跨 P0–P5** | [其他 OS 设计借鉴](#其他-os-设计借鉴) | 3 | 根设备诊断快照、权限收紧与事件队列 |

推进顺序：**P0 → P1 → P2 → P3 / P4 → P5**；P3 与 P4 可并行。

---

## 🔒 P1 安全加固

| 项 | 剩余范围 | 底账 |
|----|----------|------|
| UBSan + KASan 后续项 | ① 栈插桩（需 Linux 式早期文件排除清单——当前去插桩 TU 是 `kernel/Makefile` 里 4 条硬编码规则，尚非可维护的排除清单机制）② 全局插桩 / 全局红 zone（需 `.init_array.1` 扫描；当前 `-mllvm -asan-globals=0` 直接关闭）③ aarch64 接入（UBSan 运行时架构中立，但两个 knob 门禁在 x86_64 profile） | [`build/build.md`](build/build.md#插桩剩余项roadmap-p1-待办) |

## 🏗 P2 aarch64 适配

底账：[`arch.md`](arch.md#aarch64-能力齐平剩余缺口roadmap-p2-的技术底账) · [`driver/driver.md`](driver/driver.md#aarch64-usb--hid--显示接入2026-11-28)

### 能力齐平：对标 x86_64 的剩余缺口

| 任务 | 剩余范围 | 前置 |
|------|----------|------|
| [aarch64 网络栈接入](#aarch64-网络栈接入) | **首期 QEMU `virt`（1A/1B/任务 2/任务 3）已闭环**；剩余属后续交付（Dropbear SSH 装盘/自启、RPi5 & Dragon Q8B 真机网卡驱动） | 复用现有 VFS、用户态、定时器、GIC 和 virtio-mmio |
| PCIe 总线二期 | 一期已闭环。**剩余**：① Type 1 桥（`pcie-root-port`）INTx swizzle（全树无实现）② Dragon Q8B ACPI `MCFG` 接入（`kernel/` 与 `docs/` 零命中）③ 更多 PCIe 驱动跨架构（`virtio-pci` 未接；virtio-blk 已跨架构共用 `virtio-mmio` 门面，但那不是 virtio-pci）④ **`dma-ranges` 翻译**（全树零命中）。**RPi5 `brcm,bcm2712-pcie` RC 间接配置与 Outbound ATU 已闭环**（真机实测通过） | PCIe 一期 ✅ |
| E2E 套件 aarch64 化 | `test-qemu` 的 **27 个 x86-only 套件**全部未解禁（较上次复核的 25 个新增 `dynamic-smp` / `dynamic-smp-product`，二者均为 x86-only，属新增而非解禁，aarch64 覆盖面未退步）；aarch64 侧有 `test-aarch64 MODE=<...>`（**共 21 种 MODE**）+ `test-aarch64-pcie` + `SUITE=aarch64-*` 16 项 + `test-contract`。**`systest` 已接入**，但 harness 已改为**动态解析** `total/failed`（旧的 `total=122 passed=121` 固定口径已失效）；**2026-12-05 补齐 T1/T2/T3/T3B 动态链接夹具并跑通 aarch64 QEMU E2E**（aarch64 侧 `ld.so` + `libc.so` 随镜像发布，动态链接能力与 x86_64 齐平）；**SMP `--cpus 2` 下 `poll` 偶发挂起待排查**——且 **`MODE=systest` 未进入任何 CI job**（CI 只跑 `smp` / `gic-spi` / `sync-fault` / `m3-probe` / `sched` / `no-ack` / `sched-ap` / `sched-wake` / `sched-tick` / `m1-*` / `boot-contract`），该挂起目前无自动门禁可捕获 | 无硬前置 |

### aarch64 网络栈接入

首期目标是在 QEMU `virt` 上开放 `OS01_HAS_NET` 并跑通 `SUITE=network` 的等价验收。**1A（接入 lwIP 构建）、1B（virtio-net MMIO 驱动）、任务 2（接通启动与 socket ABI）与任务 3（移植网络 E2E）均已于 2026-12-05 闭环**：产品内核已开放网络栈与 `/proc/netstat` 唤醒归因，新增 `make PROFILE=aarch64-clang test-aarch64-network`（`qemutests/aarch64_network_e2e.py`）覆盖单核 IRQ、单核轮询回退与双核 SMP 全链路。首期通过 virtio-mmio 接入，独立于 PCIe 二期。技术底账见 [架构文档](arch.md#缺口-1网络栈接入os01_has_net-01)。

| 任务 | 前置 | 剩余范围与验收 |
|------|------|----------------|
| **1B. 实现 virtio-net MMIO** ✅ **2026-12-05 闭环** | 现有 DTB slot、MMIO 映射与 GIC | 已完成：共享传输层抽取（virtio-blk 行为不变）、MAC / RX-TX split virtqueue / DMA 与内存屏障 / 失败回收、`net_device` 注册、GIC SPI 接管与中断确认、`sys_mbox_wake()` 唤醒。QEMU 侧由 `AARCH64_NET=on` 显式设置 `virtio-mmio.force-legacy=off`（默认 off）。验收已通过：网卡与 virtio 根盘共存、缺网卡时正常启动、GICv2 与 GICv3 两种控制器。双向报文收发取证留给任务 2/3。 |
| **2. 接通启动与 socket ABI** ✅ **2026-12-05 闭环** | 1B ✅（1A ✅） | 已完成：产品内核 `OS01_HAS_NET=1`（`-DOS01_HAS_NET=$(ARCH_ENABLE_LWIP)`），13 项 native socket syscall（52–64）开放，精简自测变体保持 0 且真实 SVC 为 `-ENOSYS`；`net_lwip_start()` 记录 `net: %s netif up` 与 `net: %s dhcp_start rc=%d`，DHCP 失败保留 adapter 与静态地址。验收已通过（单核 QEMU + `qemutests/aarch64_network_boot.py` + `user/aarch64_net_boot_probe.c`，仅专用 `AARCH64_NET_BOOT_TEST=1` 镜像带探针）：有卡启动 PID 1 早于建接口、MMIO `eth0` 注册早于建接口、`dhcp_start rc=0` 早于 `stack online with 1 active adapter(s)`，DHCP 拿到 `10.0.2.20` 后完成阻塞 connect、`fcntl(O_NONBLOCK)` 回读、空读 `EAGAIN`、`poll(POLLIN)==0` / `POLLOUT` 可写、请求应答精确匹配、`close()` 后 `EBADF` 与 `POLLNVAL`，并有宿主 TCP 实收实发记录；无卡启动 `socket()` 返回 `ENETDOWN`、`getifaddr` 返回 0。以任务 1 前产品内核作负向控制时，shell 正常启动但缺 lwIP 证据、探针 `errno=ENOSYS`，不通过。 |
| **3. 移植网络 E2E** ✅ **2026-12-05 闭环** | 2 ✅ | 已完成：抽取共享宿主服务 `qemutests/net_services.py`；内核 `sys_arch.c` 拆分 `MBOX_WAKE_IRQ` / `MBOX_WAKE_TIMER` 统计并通过 `/proc/netstat` 暴露 `irq_wakes`/`timer_wakes`/`irq_rx_frames`/`timer_rx_frames` 及设备 `irq_mode`/`irq_count`；修复 aarch64 `restore_pt_regs` 异常返回前未屏蔽 IRQ 导致的高频中断竞态（`msr daifset, #3`）；新增 `qemutests/aarch64_network_e2e.py`（Make 目标 `test-aarch64-network`，单测 `qemutests/test_aarch64_network_e2e.py`）覆盖 `up-irq`（cpus=1）、`up-poll`（`dtc` 剥离 `virtio_mmio@` `interrupts` 触发 `irq_mode=poll` 回退）与 `smp-irq`（cpus=2）三场景，校验全部 11 项 `/bin/nettest`、入站 `hostfwd`、`wget_stalled` 及 IRQ/轮询独立归因（注：容器内 `/etc/resolv.conf` 对 `localhost` 返回 NXDOMAIN 时仅 `DNS` 项受宿主环境限制，其余 10/11 项、入站 `hostfwd`、双核 SMP 与 `/proc/netstat` 归因已在真实 QEMU 实测通过；clang 23.1.5 重建用户态下 `wget`/`wget_stalled` 必崩为既有缺陷——基线复现、x86_64 同工具链全绿，见 Parked 2026-12-06 条目）。 |

后续验收按交付范围推进。SSH 需要把 Dropbear 装入 aarch64 产品镜像、配置 `inittab` 自启和 QEMU 端口转发，并验证实际登录。RPi5 和 Dragon Q8B 真机联网分别需要对应的网卡驱动及 IRQ、DMA 验证。

### 真机阻断：树莓派 5 & Radxa Dragon Q8B

两块真机的早期内核路径与 USB 根盘启动均已打通。**RPi5**（2026-11-28）与 **Dragon Q8B**（2026-12-05）均已通过真机 USB 根盘引导至 `init` → BusyBox ash。

| 问题 | 类别 | 状态 / 剩余解法 | 底账 |
|------|------|-----------------|------|
| **Dragon Q8B 无块设备** | 硬阻断 | ✅ **已打通（2026-12-05 真机实测）**——按[Dragon Q8B USB 根盘启动设计](superpowers/specs/2026-12-05-dragon-q8b-usb-boot-design.md)实现 `q8b-xhci` 接管固件已配置的 SC8280XP DWC3 host（`0x0a400000`）与 SMMUv2 只读校验（`CB6 SCTLR.M=0` 恒等直通），真机已从 `Kingston DataTraveler 2.0`（`usba`）挂载 `root=usba2`、`boot=usba1`，完成 8 核 PSCI SMP、拉起 `init` / `terminal` / BusyBox `ash` | [USB 引导复验](driver/aarch64-usb-boot-qualification.md) |
| **Dragon Q8B 串口只出不进（GENI SE 无 RX）** | 真机阻断 | ✅ **已闭环（2026-12-05 真机实测）**——SC8280XP 唯一 UART IP 为 QUPv3 GENI SE（SPCR iface=0x13），内核原只有轮询 TX；按上游 `qcom_geni_serial` console-poll 算法补齐轮询 RX（寄存器白名单 6 个、RX_LAST 部分字、LAST 锁存清除后 idle 时重发 `UART_START_READ`，不接管时钟/引脚/packing/stale），console attach 走既有 100Hz 轮询兜底（ACPI 交接无 DTB SPI，中断路径不可行），真机 shell 键入/回显正常 | [changelog](changelog.md#2026-12-05) |
| **GICv2 Group 0 / NS Group 1 交接取证** | 条件阻断 | ✅ 软件侧已就绪（PMR 写后读回审计已在代码中）；**仍待** TF-A Group 1 实测 + 实机 IRQ 覆盖（CNTP 每核 / 定向 SGI / **物理 SError 注入**）——其中 **PL011 RX→TTY 已由 RPi5 取得真机证据**（2026-11-28，MSI-X 路径，**不属** TF-A Group 1 交接） | [`arch.md`](arch.md#aarch64-serror-与-gicv2-phase-22026-11-21) · [RP1 IRQ](testing/aarch64-rp1-irq.md) |
| **非 BSP CPU 强制 `enable-method=psci`** | 平台边界 | ⚠️ **有意不支持**（非待修 bug）——DTB 解析在「多于一个非 psci CPU」或「唯一非 psci CPU 不是 BSP」时返回 `-3` FATAL；全树**无 spin-table 实现**。如需支持须新写 AP 启动路径。RPi5 走 PSCI 不触发该门 | [`arch.md`](arch.md) |

已闭环的真机推进项（RPi5 4 核 PSCI SMP、串口 RX 中断、Cortex-A76 PAN 异常）已并入 [`changelog.md`](changelog.md#2026-11-28)。

**平台能力上限（非阻断）**：PA 上限 40-bit / 1 TiB（未实现 `PARange` 动态探测——全树无 `ID_AA64MMFR0` 读取，IPS 为编译期硬编码）；identity map 默认 [0x0, 0x80000000)，启动块 ≥ 0x80000000 时扩到 [0x0, 0xC0000000)。详见 [`arch.md`](arch.md#平台能力上限非阻断选型需知)。

### 架构治理与统一驱动模型（ARCH-9 二期 / UDM）

设计底账：[`串口/TTY 微重构与 UDM 设计`](superpowers/specs/2026-12-05-serial-tty-driver-model-design.md) · [`分期实施计划`](superpowers/plans/2026-12-05-serial-tty-driver-model.md) · [`driver/driver.md`](driver/driver.md#arch-9-驱动模型pci-总线--pci_driver--net_device--块层解耦)

| 阶段 / 任务 | 状态 | 剩余范围与目标 | 依赖 |
|---|---|---|---|
| **UDM-1 核心对象与资源模型** | 规划中 | 扩展 `kernel/device/device.h` 的 `struct device`（`bus`/`driver`/`class`/`parent`/`children`/引用计数/`struct resource[]`），抽象 `struct bus_type` 与通用 `device_boot_init()` 协调器 | ARCH-9 一期 ✅ |
| **UDM-2 多总线并网** | 规划中 | 将现有 PCIe 适配为 `bus_type`；新增 Platform 总线（消费 DTB `compatible` + ACPI `HID`/SPCR/MCFG）、USB 总线（`usb_driver` 按 Interface Class/SubClass/Protocol 匹配）、VirtIO 总线（统一 MMIO 与 PCI 传输层） | UDM-1 |
| **UDM-3 设备类与自动发布** | 规划中 | 规范五大设备类（`tty/serial`、`block`、`net`、`input`、`display/gfx`），由类核心统一向 `devfs` 注册节点并导出只读设备树状态，直接支撑「根设备诊断快照」 | UDM-2 · 串口/TTY 微重构 ✅ |
| **UDM-4 动态热插拔与电源管理** | 规划中 | 基于 `device_quarantine` 演进引用计数 + `remove()` 安全拔出（USB 外设热拔出 fd 优雅降级）；沿设备树调度 `suspend()`/`resume()` 衔接 ACPI S3 | UDM-3 |

## 🖥 P3 GUI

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

## 🔧 P4 硬件适配

底账：[`driver/driver.md`](driver/driver.md#roadmap-p4-硬件适配待办技术底账)

| 项 | 剩余范围 | 借鉴 |
|----|----------|------|
| 真机启动 (USB) | x86_64 侧仍需制作实机可引导 USB 盘，验证 UEFI + bootloader + xHCI 实机自举路径，并采集控制器 BDF、固件版本、外设 `VID:PID`、协商速度、拓扑与热拔插日志。代码路径与 QEMU 验收已闭环（`SUITE=usb-boot` 6/6 + `SUITE=usb-hid`）；**aarch64 侧已先行闭环**（RPi5 真机 USB 根盘） | Tilck |
| USB 大容量存储覆盖 | 现仅 **BOT**（协议 0x50）、**512 字节逻辑块**、**32 位 LBA**；**无 UAS**、**无 4Kn**、**无 >2 TiB**、**无热插拔重探测**（`xhci_msc_probe_controller()` 仅 init 调用一次），**无用户态挂载入口**（无 `mount` syscall） | Linux usb-storage |
| NVMe 驱动 | PCIe NVMe 1.4+ 控制器，Admin/IO 队列对与 Doorbell 机制，替代 AHCI 成为高性能块设备（`kernel/` 下无任何 nvme 代码） | Linux nvme / HelenOS |
| HPET clocksource | 真实硬件跨平台高精度定时器源（全树无 hpet 实现） | — |
| ACPI 电源管理（休眠） | **FADT 仅取 offset 64 的 PM1a 块**、**MADT entry 全量解析**，**DSDT/AML 未解析**；**S5 关机已闭环**。**剩余 S3 睡眠/唤醒**（SLP_TYP 选择、进入与唤醒路径、真机验证） | — |

## 📐 P5 ABI 扩展/兼容性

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
| P2 | **输出可查询的根设备诊断快照**。沿 PCI 枚举、块设备注册、根分区匹配三步记录设备来源、候选数和最近错误。挂载失败时从早期串口导出，启动成功后从只读 procfs 节点读取相同字段。 | 用 QEMU 准备无块设备、有盘但根 GUID 不匹配、正常挂载三种配置。前两种仅凭串口即可区分停在哪一步；成功配置可从 shell 查到选中的块设备和分区。 | Fuchsia Inspect 让组件发布可按层次读取的当前状态。[Inspect](https://fuchsia.dev/fuchsia-src/development/diagnostics/inspect) |
| P1 | **让用户程序主动收紧系统调用权限**。借鉴单向收紧原则，首版允许程序在打开输入后放弃后续路径打开权限；原生和兼容入口共用策略，限制随 fork/exec 继承。 | 两架构 systest 证明：已打开的 FD 仍可读，`open` 和 `openat` 均被拒绝，子进程和替换后的程序维持限制，再次调用也无法恢复权限。兼容入口在支持它的 profile 上覆盖。 | OpenBSD 允许进程逐步放弃一组操作。[pledge(2)](https://man.openbsd.org/pledge.2) |
| P5 | **为用户态事件循环提供持久订阅**。在现有 poll 就绪判定上试做 BSD 风格的事件队列，首版只接管道可读和单调时钟定时器，供终端或桌面循环一次等待两类事件。 | systest 覆盖先写后订阅、先订阅后写、定时器到期和删除订阅；关闭管道再复用同一 FD 编号时，新管道不得收到旧订阅的通知。**前置**：aarch64 SMP 验收前先关闭上文的 poll 偶发挂起问题，并把 `MODE=systest` 纳入 CI，否则该挂起无门禁可捕获。 | BSD kqueue 的注册、就绪检查与批量取回机制。[kqueue(2)](https://man.openbsd.org/kqueue.2) |

根设备诊断可随两块 ARM 板的 rootfs 联调推进，首次验收可在 QEMU 完成。权限收紧和事件队列涉及新用户态 ABI，各自先用一个调用方验证语义，再扩大覆盖范围。

---

## Parked（未闭环 follow-on，随时可拾起）

当前仍挂起项（均不阻塞主线）：

- **Dropbear SSH 后续优化（2026-12-04）**：
  - ① **终端窗口宽度未对齐**：SSH 会话中的终端窗口宽度没有对齐客户端窗口实际宽度。
  - ② **CPU 占用 100%**：`dropbear` 进程长期占用一个核心 100% 利用率。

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

- **构建变量透传缺口：`ARCH_ENABLE_LWIP` 无法从命令行覆盖（2026-12-05 发现）**：
  - `make PROFILE=aarch64-clang AARCH64_NET_BOOT_TEST=1 ARCH_ENABLE_LWIP=0 aarch64-uefi` **不会**关掉产品内核的网络构建——实测产物 `kernel/.cflags` 仍是 `-DOS01_HAS_NET=1`，`net_lwip_start` / `tcpip_init` / `sys_net_dispatch` / `virtio_net_mmio_init` 四符号齐全。`mk/project.mk:322` 的 `OS01_SUBMAKE_ALLOWED` 白名单未含 `ARCH_ENABLE_LWIP`，推断覆盖在子 make 处被丢弃（未进一步定位丢弃点）。
  - 影响：无法用该变量构造「探针在、内核无网络」的负向控制镜像。**当前可用替代**：把任务 1 前的产品镜像复制一份，`dd` 抽出 133120 扇区起的 ext2 rootfs，`debugfs -w -R "write <probe.elf> /bin/aarch64_net_boot_probe"` + `sif … mode 0100755`，再 `dd … conv=notrunc` 写回（探针是 static-pie，无 `PT_INTERP` 依赖）。若要把该变量做成正式 knob，需先加入白名单。

## 近期闭环索引（2026-12-02 ~ 2026-12-06）

完整「做了什么 / 关键结论 / 验证」见 [`changelog.md`](changelog.md)；此处只列条目名。

| 闭环项 | 日期 | 详情 |
|--------|------|------|
| **串口与 TTY 链路微重构（Phase 1–4）**（抽取架构中立 `uart_ops` / `serial_core.c` 与三款纯芯片驱动 `uart_{ns16550,pl011,geni}.c`；收敛统一 RX 排空与 100 Hz 轮询；解耦 `tty_driver_ops`、双架构共享 `console_sink` 并统一 `OPOST\|ONLCR`；新增 `serial_x86_leak` / `uart_hw_type_dispatch` 边界审计规则） | 12-06 | [changelog](changelog.md#2026-12-06) · [driver](driver/driver.md#串口与控制台-tty-链路) |
| **中立目录归位第二轮**（`kernel/driver/{serial,pit,virtio-net}.c` 下沉 `kernel/arch/x86_64/driver/`，移除 `kernel/Makefile` 的 `filter-out driver/pit.c` 特例与 `ARCH_PLATFORM_C_SOURCES` 中的 `driver/pit.c`；`kernel/driver/*.c` 全量通过 aarch64 `-fsyntax-only` 且中立目录零 `<arch/io.h>` / `<intr/apic.h>` 残留） | 12-05 | [changelog](changelog.md#2026-12-05) |
| **x86_64 signal 帧 FPU 区闭环**（`struct sigframe` 200→720 B 含 16B 对齐 `fp[512]@208`；交付堆上 `fxsave64` 保存、sigreturn 两段复制 + `MXCSR` 保留位清洗 + `fxrstor64` 恢复；双架构对齐） | 12-05 | [changelog](changelog.md#2026-12-05) · [signal](signal/signal.md) |
| **aarch64 网络栈 1A · 接入 lwIP 构建**（产品内核纳入 `kernel/net/` + `ipc/mbox.c` + `syscall/sys_net.c` 与 45 个 lwIP 对象；端口头 `SSIZE_MAX` 宏重定义消除；自测变体仍关闭网络；`OS01_HAS_NET` 仍为 0） | 12-05 | [changelog](changelog.md#2026-12-05) · [arch](arch.md#缺口-1网络栈接入os01_has_net-01) |
| **aarch64 网络栈任务 2 · 接通启动与 socket ABI**（产品内核 `OS01_HAS_NET=1`、13 项 native socket syscall 52–64 开放、自测仍 0；`net_lwip_start()` 记录 netif up 与 `dhcp_start` 结果；单核 QEMU 有卡 / 无卡产品态探针双模式通过，含宿主 TCP 实收实发与负向控制） | 12-05 | [arch](arch.md#缺口-1网络栈接入os01_has_net-01) |
| **RSS 1 + RSS 2 闭环**（`mm` 驻留字节记账 + `/proc/<pid>/status` 可选 `VmRSS` + monitor 进程内存列；宿主契约 + 双架构 QEMU/systest 差值覆盖） | 12-04 ~ 12-05 | [changelog](changelog.md#2026-12-05) · [memory](memory/memory.md#rss-记账与进程内存列2026-12-04--2026-12-05-闭环) |
| **动态链接器 T4 aarch64 对齐闭环**（aarch64 `PT_INTERP` 装载 + `libc.so` / `ld.so` 随镜像发布 + T1/T2/T3/T3B systest 夹具跑通 QEMU E2E；标准用户程序改动态链接 `libc.so`） | 12-05 | [changelog](changelog.md#2026-12-05) · [syscall](syscall/syscall.md#动态链接器t1t2t3t4-已闭环双架构) |
| **Dropbear SSH 运行选项**（`SSH=on/off` 端口转发 + 随镜像自启 + 本地开发密钥生成） | 12-04 | [changelog](changelog.md#2026-12-04) |
| **内存管理架构边界评审 minors 闭环（M-2..M-5）**（夹具旧路径注释清理；`mm_header_boundary.py` flag 传递重构为 `--` 手工切分 + 整条编译命令逐字透传 + harness 单测；shadow mmu.h 补 stdbool；M-3 审计粒度裁决维持目录级并记入处置台账） | 12-05 | [changelog](changelog.md#2026-12-05) · [处置台账](testing/audit-dispositions.md) |
| **monitor 计划遗留 parked 项闭环（②⑥⑪）**（新增 late 内核自测 `sched_accounting`：tick 粒度钉死跨 CPU busy/idle 归因、守恒与 epoch 幂等；`monitor_sample.procs_valid` 区分「扫描未跑」与「真无进程」，model 未扫描轮保留行；file_free 理论态 invariant 注记 + 宿主契约钉死安全行为） | 12-05 | [changelog](changelog.md#2026-12-05) |
| **x86 PTE 权限评审 deferred minors 闭环**（selftest 中间表 PA 提取 `PAGE_4K_MASK` → `X86_PTE_4K_PA_MASK` 共 10 处；删除零用户含糊别名 `PAGE_PAT`；`test_x86_vmm_backend.c` 补文件尾换行） | 12-05 | [changelog](changelog.md#2026-12-05) |
| **进程生命周期统一（生命周期 1/2/3）**（fork 收敛到 `sched_fork()` + `sched_alloc_and_publish_task()` 单一发布点，架构只提供 `arch_fork_*` 六钩子；exec 收敛到 `sched_exec()` 的 prepare/commit/retire 三段，新增 `mm_get`/`mm_put` 引用契约与 `task_mm_get_by_pid()` 读取方契约；exit 收敛到 `sched_process_exit()`，waitpid 复用同一套匹配与就绪判定） | 12-02 | [changelog](changelog.md#2026-12-02) · [sched](sched/scheduler.md) |
| **用户 VM 统一（用户 VM 1/2）**（`user_resident` 驻留页所有权四分类 + 按所有者分流释放；VMA 区间编辑事务、缺页提交与页来源、私有 COW、`brk` 堆调整上提为架构中立模块，`shared_backing` 下沉为架构中立） | 12-02 ~ 12-03 | [changelog](changelog.md#2026-12-03) · [memory](memory/memory.md#用户内存统一层2026-12-02--2026-12-03-闭环) |
| **x86_64 用户栈 4 KiB 化（用户 VM 3）**（迁入公共用户页管理：512 × 4 KiB 驻留叶 + 4 KiB guard 页；有界写入器 `user_stack_write()` 逐页查物理地址，不假设物理连续；aarch64 同步对齐容量） | 12-03 | [changelog](changelog.md#2026-12-03) · [memory](memory/memory.md#用户内存统一层2026-12-02--2026-12-03-闭环) |
| **host 侧源码钉组 A–E 全部闭环**（arch fork / 信号交付 / smp 进度 / brk / device-mmap 五组源码扫描用例换成链接真实生产 TU 的行为测试） | 12-03 | [changelog](changelog.md#2026-12-03) · [处置裁决](testing/audit-dispositions.md) |
| **断言门禁补盲区 + 构建探针**（新增 `qemutests/kernel_build_probe.py`；3 个新源码钉换成差分编译探针；顺带修掉 aarch64 BOOT-2 闸门从未生效的真实构建缺口） | 12-03 | [changelog](changelog.md#2026-12-03) |
| **测试表驱动合并收口**（35 个文件同形用例簇 → 参数表 + `subTest`，方法数 1785 → 1423，运行时断言次数守恒） | 12-03 | [changelog](changelog.md#2026-12-03) |
| **aarch64 xHCI Boot HID 进 CI**（`test-aarch64-usb-hid` 并入 CI `full-matrix` 并实跑通过；aarch64 输入设备能力与 x86_64 齐平） | 12-03 | [changelog](changelog.md#2026-12-03) · [driver](driver/driver.md#aarch64-usb--hid--显示接入2026-11-28) |
| **内核自测 / systest 两个挂起修复**（`x86_fork_truncate` 协调者放行序；`exec_replace` 读 `/proc/<pid>/maps` 时 `mm->lock` 忙则回 `EAGAIN`） | 12-04 | [changelog](changelog.md#2026-12-04) · [排障记录](archive/debugging/2026-12-04-x86-fork-truncate-and-exec-replace-hangs.md) |
| **「消除源码文本钉」批次收口**（Python 侧门禁 19 → 3 条结构不变量豁免；C 侧删 10 个源码钉并新增 2 个真行为测试） | 12-02 | [changelog](changelog.md#2026-12-02) · [处置裁决](testing/audit-dispositions.md) |
| **生命周期 1 · fork 与子任务发布统一评审 deferred minors 闭环**（4 项 Minor 全部处置：测试变量类型纠正、`resident_list` 遍历去重、成功对照路径补齐 `base_shared[0..1]` 核对、`test_fork_user_map.c` 陈旧路径注释按当前实际覆盖重写） | 12-04 | [changelog](changelog.md#2026-12-04) |
