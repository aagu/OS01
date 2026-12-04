# OS01 优化路线图

> **基准**：`a519543e`（master，2026-12-04）　**日期**：2026-12-04

本文件**只列未完成 / 进行中**的规划项，且只保留**状态与指针**——每个缺口的现状、证据、文件行号与剩余范围记在专题文档里。已完成工作见 [`changelog.md`](changelog.md)（含最近 2 天的闭环索引），文档全景见 [`README.md`](README.md)。

**专题底账**（改代码前先读对应文档）：[`arch.md`](arch.md)（aarch64 能力齐平）· [`syscall/syscall.md`](syscall/syscall.md)（P5）· [`gui/gui.md`](gui/gui.md)（P3）· [`driver/driver.md`](driver/driver.md)（P4 + aarch64 USB/显示）· [`build/build.md`](build/build.md)（P1 插桩）· [`libc/libc.md`](libc/libc.md) · [`signal/signal.md`](signal/signal.md) · [`fs/filesystem.md`](fs/filesystem.md) · [`memory/memory.md`](memory/memory.md)（用户内存统一层）· [`sched/scheduler.md`](sched/scheduler.md)（进程生命周期）· [`testing/testing-policy.md`](testing/testing-policy.md)

## 待办总览

| 优先级 | 主题 | 未完成项 | 备注 |
|-------|------|---------|------|
| **P0** | 工程与测试基础设施 | 0 | — |
| **P1** | 安全加固 | 1 | UBSan/KASan 后续 3 项（v1 已闭环；原 ④「偶发 LAPIC 影子 `0xff`」已于 2026-11-30 关闭） |
| **P2** | aarch64 适配 | 6 | 能力齐平 3（网络 / PCIe 二期 / E2E 套件）· 真机阻断 3 |
| **P2** | 架构治理 / 扩展性 | 0 | 新增治理项沿 AAGU 编号追加，先记入 [`decisions.md`](decisions.md) 与 [`changelog.md`](changelog.md) |
| **P2** | [进程生命周期与用户 VM 统一](#p2-进程生命周期与用户-vm-统一) | 2 | 仅剩 RSS 记账与 monitor 内存列——生命周期 3 项与用户 VM 3 项已于 2026-12-02 ~ 12-03 闭环 |
| **P3** | GUI | 8 | GUI-4/5/6 + 优化验证 4 + aarch64 GUI 栈 1 |
| **P4** | 硬件适配 | 5 | USB 2 · NVMe · HPET · ACPI S3 |
| **P5** | ABI 扩展 / 兼容性 | 10 | syscall 与 libc 缺口（`readv/writev`、`openat/dup3/pipe2`、`alarm/setitimer/getitimer` 已闭环） |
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
| 网络栈接入（`OS01_HAS_NET` 0→1） | ① lwIP 纳入 aarch64 profile（`kernel/arch/aarch64/make.config` 的 `ARCH_ENABLE_LWIP` 仍为 0）② virtio-net 传输层（现为 x86 PCI legacy IO-port，需 MMIO transport 或先抽公共 virtio 核心；aarch64 的 `virtio_mmio.c` 只服务 virtio-blk）③ 翻门解锁 `kernel/fs/file.c` 的 4 处 FD_SOCKET 块与 13 项 socket syscall 隐藏。**x86_64 侧网络栈本身已大幅加固**（Dropbear SSH、非阻塞 accept/poll 竞态修复、`SYS_getpeername` 已实现），但 aarch64 门未开——Dropbear 在 aarch64 仅是构建产物，不能真正提供 SSH 服务 | 独立 |
| PCIe 总线二期 | 一期已闭环。**剩余**：① Type 1 桥（`pcie-root-port`）INTx swizzle（全树无实现）② Dragon Q8B ACPI `MCFG` 接入（`kernel/` 与 `docs/` 零命中）③ 更多 PCIe 驱动跨架构（`virtio-pci` 未接；virtio-blk 已跨架构共用 `virtio-mmio` 门面，但那不是 virtio-pci）④ **`dma-ranges` 翻译**（全树零命中）。**RPi5 `brcm,bcm2712-pcie` RC 间接配置与 Outbound ATU 已闭环**（真机实测通过） | PCIe 一期 ✅ |
| E2E 套件 aarch64 化 | `test-qemu` 的 **27 个 x86-only 套件**全部未解禁（较上次复核的 25 个新增 `dynamic-smp` / `dynamic-smp-product`，二者均为 x86-only，属新增而非解禁，aarch64 覆盖面未退步）；aarch64 侧有 `test-aarch64 MODE=<...>`（**共 21 种 MODE**）+ `test-aarch64-pcie` + `SUITE=aarch64-*` 16 项 + `test-contract`。**`systest` 已接入**，但 harness 已改为**动态解析** `total/failed`（旧的 `total=122 passed=121` 固定口径已失效）；**SMP `--cpus 2` 下 `poll` 偶发挂起待排查**——且 **`MODE=systest` 未进入任何 CI job**，该挂起目前无自动门禁可捕获 | 无硬前置 |

### 真机阻断：树莓派 5 & Radxa Dragon Q8B

两块真机的早期内核路径已打通。**RPi5 已跨过根文件系统阻断**（2026-11-28 真机 USB 根盘 → `init` → BusyBox ash）；**Dragon Q8B 仍停在 `boot-3` `stage=fs component=root rc=-19`**。

| 问题 | 类别 | 状态 / 剩余解法 | 底账 |
|------|------|-----------------|------|
| **Dragon Q8B 无块设备** | 硬阻断 | ❌ **仍开放**——该板无 NVMe/USB 块驱动，待存储或内存根方案。构建侧已有 `dragon-q8b` profile 分支，但存储层缺失。RPi5 同类阻断已于 2026-11-28 用 RP1 xHCI + USB MSC 打通 | [USB 引导复验](driver/aarch64-usb-boot-qualification.md) |
| **GICv2 Group 0 / NS Group 1 交接取证** | 条件阻断 | ✅ 软件侧已就绪（PMR 写后读回审计已在代码中）；**仍待** TF-A Group 1 实测 + 实机 IRQ 覆盖（CNTP 每核 / 定向 SGI / **物理 SError 注入**）——其中 **PL011 RX→TTY 已由 RPi5 取得真机证据**（2026-11-28，MSI-X 路径，**不属** TF-A Group 1 交接） | [`arch.md`](arch.md#aarch64-serror-与-gicv2-phase-22026-11-21) · [RP1 IRQ](testing/aarch64-rp1-irq.md) |
| **非 BSP CPU 强制 `enable-method=psci`** | 平台边界 | ⚠️ **有意不支持**（非待修 bug）——DTB 解析在「多于一个非 psci CPU」或「唯一非 psci CPU 不是 BSP」时返回 `-3` FATAL；全树**无 spin-table 实现**。如需支持须新写 AP 启动路径。RPi5 走 PSCI 不触发该门 | [`arch.md`](arch.md) |

已闭环的真机推进项（RPi5 4 核 PSCI SMP、串口 RX 中断、Cortex-A76 PAN 异常）已并入 [`changelog.md`](changelog.md#2026-11-28)。

**平台能力上限（非阻断）**：PA 上限 40-bit / 1 TiB（未实现 `PARange` 动态探测——全树无 `ID_AA64MMFR0` 读取，IPS 为编译期硬编码）；identity map 默认 [0x0, 0x80000000)，启动块 ≥ 0x80000000 时扩到 [0x0, 0xC0000000)。详见 [`arch.md`](arch.md#平台能力上限非阻断选型需知)。

## P2 进程生命周期与用户 VM 统一

公共层已落地：进程发布、地址空间生命周期、映射所有权与页大小语义统一到架构中立模块——
`kernel/sched/{fork,exec,exit,wait,task_mm}.c` 与 `kernel/memory/{user_resident,user_vm_range,user_vm_fault,user_vm_cow,user_vm_heap,user_stack,shared_backing}.c`；
寄存器帧、页表描述符、异常解码、CR3 / TTBR0 与 TLB 同步仍由架构后端实现。
底账见 [`memory/memory.md`](memory/memory.md#用户内存统一层2026-12-02--2026-12-03-闭环) 与 [`sched/scheduler.md`](sched/scheduler.md)。

**剩余仅两项**，都直接依赖已闭环的映射策略与驻留页所有权，故排在最后。

| 任务 | 直接前置 | 交付 | 独立验收 |
|------|----------|------|----------|
| **RSS 1 · 内核记账与 procfs** | 用户 VM 1 / 2 / 3 ✅ | 在 `mm` 中按提交结果维护驻留字节数。已驻留的普通用户 RAM 按映射跨度计入，COW 和共享页按进程计，仍有物理页的 `PROT_NONE` 计入，设备页排除。`/proc/<pid>/status` 在 `Version: 1` 下增补可选 `VmRSS: <数值> kB`，通过生命周期快照读取 | 宿主验证格式、快照和零值。双架构 QEMU 用受控映射精确比对触页、`munmap`、COW 写入、`exec`、退出及失败回滚前后的差值，并验证共享页在父子行各计一次 |
| **RSS 2 · monitor 进程内存列** | RSS 1 | `monitor` 复用现有 status 采集，将 RSS 传到进程模型和显示列。旧内核缺字段时显示 `--`，真实零值显示 `0` | 扩展 `test-monitor-host` 的 `collect`、`model`、`render` 用例，覆盖缺字段、零值、溢出与窄终端。用 x86_64 `SUITE=monitor` 和 aarch64 产品 QEMU 路径端到端验证，受控子进程触页及撤映射时，对照同 PID 的 status 与 monitor 行 |

**现成的输入接口都已具备，只差汇总**：`kernel/fs/procfs_fmt.c` 的 `procfs_fmt_status()` 产出
`Version/Name/Pid/PPid/State/CPU/Priority/BirthId/StartNs/SampleNs/RuntimeTicks`——**当前无 `VmRSS` 字段**；
`struct procfs_task_snap` 与 `mm_t` 也都没有驻留字节计数器；`user/monitor/` 的采集、模型与渲染三处
（`struct monitor_process_sample` / `monitor_process_row`）同样没有 RSS 字段。
[测试规范](testing/testing-policy.md) · [构建与测试入口](build/build.md)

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

依赖链：`ELF loader ✅ → 动态链接器 T1/T2/T3 ✅（仅 x86_64）→ **T4 aarch64 对齐（未做）** → Alpine apk/musl`；`futex ✅ → clone → pthread`；`socket ✅ → AF_UNIX`；`mbedTLS ✅（仅入库为 `libmbedtls.a`，未接入 BusyBox）→ HTTPS`。

| 项 | 剩余范围 |
|----|----------|
| 动态链接器 | **T1/T2/T3 已闭环（2026-11-28，仅 x86_64）**。剩余：① **T4 aarch64 对齐**（aarch64 目前全静态，`user_elf.c` 遇 `PT_INTERP` 直接拒绝）② dlopen/dlsym ③ GNU hash（库侧严格拒绝）④ `.so` 内 TLS ⑤ lazy PLT（当前 eager）⑥ 解释器 ABI 裁决——GNU-note 主镜像 + PT_INTERP 维持 exec 两入口 `-ENOEXEC`，打开前须先裁决「解释器任务级 ABI 分流」 |
| rt_sigaction | 现代信号语义（SA_RESTART / si_value / 实时信号）——**载体已有**（`sys_native_signal` 存取 `sa_flags`/`sa_mask`/`sa_restorer`，trap 侧合入 `sa_mask`，libc `sigaction()` 是真实入口），**但三项语义 0/3**：内核仍无原生 `SYS_sigaction`，兼容层只转发到 `SYS_signal`，`SA_RESTART` 全树零消费、无 `si_value`、无实时信号（`NSIG 32`） |
| x86_64 signal 帧 FPU 区 | `struct sigframe` 仅 200 B 通用寄存器 + blocked 掩码，无 x87/SSE 状态——handler 用 FP 会毁掉被打断上下文。**注意区分**：任务切换路径已有 FP 保存/恢复（`switch.c` 的 `fxsave64`/`fxrstor64`），缺的是**信号投递时**的保存/恢复。aarch64 已闭环（816 B 帧含 `fp[528]@288`），本项为 x86_64 对齐任务 |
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

- **生命周期 1 · fork 与子任务发布统一评审 deferred minors（2026-12-02，均 Minor，不阻塞主线）**：
  - `hosttests/cases/test_sched_fork.c`：`g_discard_files_at_discard` 类型为 `task_t *` 而非 `files_t *`（纯测试变量类型瑕疵，断言仍校验指针值）。
  - `kernel/selftest/test_aarch64_user_fork_cow.c`：`fc_snap_page()` 重复了 `fc_record()` 的 `resident_list` 遍历。
  - `kernel/selftest/test_x86_fork_lifecycle.c`：`check_rollback_observation()` 在**成功对照路径**只检查了 `base_fb` 的 `page_cow_refs` 不变性，未显式检查 `base_shared[0..1]`（失败回滚路径已核对）。
  - `hosttests/cases/test_fork_user_map.c`：文件头部与注释仍保留 `kernel/sched/task.c` / `task.c` 旧路径描述——该文件已不存在，其描述的源码扫描用例也在 2026-12-03 批次中删除了，**注释比代码更旧**。

- **aarch64 RP1 MSI-X / 控制台 RX 中断评审 deferred minors（2026-11-28）**：
  - RPi5 实机 `rp1_irq_probe` A/B 诊断计数对比（可选）：标准镜像已完成 RPi5 实机冷启动 `PL011 console RX armed via RP1 source=25 intid=160` 与 `ash` 交互验证；如需留存 `irq` vs `poll` 字节计数对比，可再重编诊断镜像执行 `tools/tests/aarch64_rp1_irq_board.py`（详见 `testing/aarch64-rp1-irq.md`）。

- **GUI QEMU suite 中 guest 侧 `test_lvgl` 的用户态 SIGSEGV（2026-10-22 偶发）**：
  - 第二轮修复期间观察到一次（SMP 1 `smoke` 报 `rc=139`，`0x49884D` memset），后续运行与最终干净门禁均未复现。未修、未声称已修。后续需在能复现时抓寄存器/栈再定位。详见 [GUI-2 验证报告](superpowers/reports/2026-10-22-gui-2-validation.md) §7.5。

- **测试配置 QEMU 中 ash 用户态 SIGSEGV（2026-10-24 偶发）**：
  - 验证 terminal ARM 时观察到一次，后续放慢命令发送后通过。尚未定位，详见 [terminal ARM 调查](debug/2026-10-24-fbtest-terminal-arm-validation.md)。

- **monitor 计划遗留 parked 项（2026-10-11）**：
  - **正确性防护**：② `file_free` 仅在 `f->node` 非空时调 `vfs_file_release`，`fs_private` 有值而无 node 的理论状态会泄漏快照（open 契约保证不可达）。
  - **验证强度缺口**：⑥ monitor QEMU 双核绑核验证弱（亚 0.2s 迁移漏检可被 epoch 探测错过；需补受限内核 spin 自测）。
  - **语义/契约选择备案**：⑪ `monitor_collect` 在 `opendir("/proc")` 失败时返回 0 + 空进程列表，与"无进程"不可区分。

- **x86 PTE 权限评审 deferred minors（2026-11-13，3 项，均 Minor）**：
  - ① `kernel/selftest/{test_uaccess,test_deep_copy_argv}.c` 中间表 PA 仍用 `PAGE_4K_MASK`（`test_uaccess.c:263,274,309,327,329`；`test_deep_copy_argv.c:143,155,185,202,204`）；② `kernel/include/arch/x86_64/pte.h:22` 遗留含糊 `PAGE_PAT` 别名（零用户——`pte_bits.h` 已用 `PAGE_PAT_4K` / `PAGE_PAT_LARGE` 取代含糊名，但旧别名仍在）；③ `hosttests/cases/test_x86_vmm_backend.c` 缺文件尾换行。

- **内存管理架构边界评审 deferred minors（2026-11-14，M-2..M-5）**：
  - ② ~9 个夹具 + `printk_fb.c` 注释级旧路径——`printk_fb.c` 自身头部已更新（按架构落在 `kernel/arch/x86_64/runtime/` 与 `kernel/arch/aarch64/runtime/`），但 `hosttests/cases/test_fork_user_map.c`、`hosttests/cases/test_process_image_lifecycle.c`、`hosttests/mock/fork_user_map/*`、`hosttests/mock/elf_load/elf_load_runtime.h` 仍写「opens kernel/sched/task.c」（该文件已不存在）；③ syscall 审计豁免是仓库级非按文件（`qemutests/syscall_boundary_audit.py` 对 0..87 全区间断言）；④ `mm_header_boundary.py` flag 传递依赖全 dash 前缀；⑤ ARM fixture shadow `mmu.h` 用 bool 无 stdbool.h。
  - **中立目录归位第二轮**：`driver/serial.c`（仍 include `intr/apic.h` + `arch/io.h` 等 x86 专属头）等 x86-only 文件仍在原目录；**2026-11-22 输入消费面解耦后已先行清掉一批**——`i8042.c` / `ps2_kbd.c` / `ps2_mouse.c` 下沉到 `kernel/arch/x86_64/driver/`，`kernel/driver/keyboard.c` 与 `mouse.c` 改为只消费 `input_route` / `input_ps2` / `mouse_proto` 中立面。剩余整体迁移可另开一轮。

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

## 近期闭环索引（最近 2 天：2026-12-02 ~ 2026-12-04）

完整「做了什么 / 关键结论 / 验证」见 [`changelog.md`](changelog.md)；此处只列条目名。

| 闭环项 | 日期 | 详情 |
|--------|------|------|
| **进程生命周期统一（生命周期 1/2/3）**（fork 收敛到 `sched_fork()` + `sched_alloc_and_publish_task()` 单一发布点，架构只提供 `arch_fork_*` 六钩子；exec 收敛到 `sched_exec()` 的 prepare/commit/retire 三段，新增 `mm_get`/`mm_put` 引用契约与 `task_mm_get_by_pid()` 读取方契约；exit 收敛到 `sched_process_exit()`，waitpid 复用同一套匹配与就绪判定） | 12-02 | [changelog](changelog.md#2026-12-02) · [sched](sched/scheduler.md) |
| **用户 VM 统一（用户 VM 1/2）**（`user_resident` 驻留页所有权四分类 + 按所有者分流释放；VMA 区间编辑事务、缺页提交与页来源、私有 COW、`brk` 堆调整上提为架构中立模块，`shared_backing` 下沉为架构中立） | 12-02 ~ 12-03 | [changelog](changelog.md#2026-12-03) · [memory](memory/memory.md#用户内存统一层2026-12-02--2026-12-03-闭环) |
| **x86_64 用户栈 4 KiB 化（用户 VM 3）**（迁入公共用户页管理：512 × 4 KiB 驻留叶 + 4 KiB guard 页；有界写入器 `user_stack_write()` 逐页查物理地址，不假设物理连续；aarch64 同步对齐容量） | 12-03 | [changelog](changelog.md#2026-12-03) · [memory](memory/memory.md#用户内存统一层2026-12-02--2026-12-03-闭环) |
| **host 侧源码钉组 A–E 全部闭环**（arch fork / 信号交付 / smp 进度 / brk / device-mmap 五组源码扫描用例换成链接真实生产 TU 的行为测试） | 12-03 | [changelog](changelog.md#2026-12-03) · [处置裁决](testing/audit-dispositions.md) |
| **断言门禁补盲区 + 构建探针**（新增 `qemutests/kernel_build_probe.py`；3 个新源码钉换成差分编译探针；顺带修掉 aarch64 BOOT-2 闸门从未生效的真实构建缺口） | 12-03 | [changelog](changelog.md#2026-12-03) |
| **测试表驱动合并收口**（35 个文件同形用例簇 → 参数表 + `subTest`，方法数 1785 → 1423，运行时断言次数守恒） | 12-03 | [changelog](changelog.md#2026-12-03) |
| **aarch64 xHCI Boot HID 进 CI**（`test-aarch64-usb-hid` 并入 CI `full-matrix` 并实跑通过；aarch64 输入设备能力与 x86_64 齐平） | 12-03 | [changelog](changelog.md#2026-12-03) · [driver](driver/driver.md#aarch64-usb--hid--显示接入2026-11-28) |
| **内核自测 / systest 两个挂起修复**（`x86_fork_truncate` 协调者放行序；`exec_replace` 读 `/proc/<pid>/maps` 时 `mm->lock` 忙则回 `EAGAIN`） | 12-04 | [changelog](changelog.md#2026-12-04) · [排障记录](archive/debugging/2026-12-04-x86-fork-truncate-and-exec-replace-hangs.md) |
| **「消除源码文本钉」批次收口**（Python 侧门禁 19 → 3 条结构不变量豁免；C 侧删 10 个源码钉并新增 2 个真行为测试） | 12-02 | [changelog](changelog.md#2026-12-02) · [处置裁决](testing/audit-dispositions.md) |
