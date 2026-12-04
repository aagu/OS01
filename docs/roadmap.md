# OS01 优化路线图

> **基准**：`03a71ae8`（master，2026-11-29）　**日期**：2026-11-29

本文件**只列未完成 / 进行中**的规划项，且只保留**状态与指针**——每个缺口的现状、证据、文件行号与剩余范围记在专题文档里。已完成工作见 [`changelog.md`](changelog.md)（含最近 2 天的闭环索引），文档全景见 [`README.md`](README.md)。

**专题底账**（改代码前先读对应文档）：[`arch.md`](arch.md)（aarch64 能力齐平）· [`syscall/syscall.md`](syscall/syscall.md)（P5）· [`gui/gui.md`](gui/gui.md)（P3）· [`driver/driver.md`](driver/driver.md)（P4 + aarch64 USB/显示）· [`build/build.md`](build/build.md)（P1 插桩）· [`libc/libc.md`](libc/libc.md) · [`signal/signal.md`](signal/signal.md) · [`fs/filesystem.md`](fs/filesystem.md) · [`testing/testing-policy.md`](testing/testing-policy.md)

## 待办总览

| 优先级 | 主题 | 未完成项 | 备注 |
|-------|------|---------|------|
| **P0** | 工程与测试基础设施 | 2 | flake 账本已于 2026-11-21 闭环；两个内核 flaky 已定位未修（`kernel-selftest` / `systest`，见 [专题文档](debug/2026-12-04-x86-fork-truncate-and-exec-replace-hangs.md)） |
| **P1** | 安全加固 | 1 | UBSan/KASan 后续 3 项（v1 已闭环；原 ④「偶发 LAPIC 影子 `0xff`」已于 2026-11-30 关闭） |
| **P2** | aarch64 适配 | 7 | 能力齐平 4（网络 / 输入设备 / PCIe 二期 / E2E 套件）· 真机阻断 3 |
| **P2** | 架构治理 / 扩展性 | 0 | 新增治理项沿 AAGU 编号追加，先记入 [`decisions.md`](decisions.md) 与 [`changelog.md`](changelog.md) |
| **P2** | [进程生命周期与用户 VM 统一](#p2-进程生命周期与用户-vm-统一) | 8 | 生命周期 3 · 用户 VM 3 · procfs / monitor 2 |
| **P3** | GUI | 8 | GUI-4/5/6 + 优化验证 4 + aarch64 GUI 栈 1 |
| **P4** | 硬件适配 | 5 | USB 2 · NVMe · HPET · ACPI S3 |
| **P5** | ABI 扩展 / 兼容性 | 10 | syscall 与 libc 缺口（`readv/writev`、`openat/dup3/pipe2`、`alarm/setitimer/getitimer` 已闭环） |
| **横跨 P0–P5** | [其他 OS 设计借鉴](#其他-os-设计借鉴) | 3 | 根设备诊断快照、权限收紧与事件队列 |
| **P2** | [host 侧剩余源码钉](#-p2-测试治理host-侧剩余源码钉2026-12-02-裁决后仍开放) | 0 | 组 A–E（18 项）已于 2026-12-03 全部闭环 |

推进顺序：**P0 → P1 → P2 → P3 / P4 → P5**；P3 与 P4 可并行。

---

## 🔒 P1 安全加固

| 项 | 剩余范围 | 底账 |
|----|----------|------|
| UBSan + KASan 后续项 | ① 栈插桩（需 Linux 式早期文件排除清单）② 全局插桩 / 全局红 zone（需 `.init_array.1` 扫描）③ aarch64 接入（UBSan 运行时架构中立，但两个 knob 门禁在 x86_64 profile） | [`build/build.md`](build/build.md#插桩剩余项roadmap-p1-待办) |

## 🏗 P2 aarch64 适配

底账：[`arch.md`](arch.md#aarch64-能力齐平剩余缺口roadmap-p2-的技术底账) · [`driver/driver.md`](driver/driver.md#aarch64-usb--hid--显示接入2026-11-28)

### 能力齐平：对标 x86_64 的剩余缺口

| 任务 | 剩余范围 | 前置 |
|------|----------|------|
| 网络栈接入（`OS01_HAS_NET` 0→1） | ① lwIP 纳入 aarch64 profile ② virtio-net 传输层（现为 x86 PCI legacy IO-port，需 MMIO transport 或先抽公共 virtio 核心）③ 翻门解锁 `kernel/fs/file.c` 的 4 处 FD_SOCKET 块与 13 项 socket syscall 隐藏 | 独立 |
| 输入设备 | **xHCI Boot HID 已闭环（2026-12-03）**——xHCI Boot HID 已跨架构，aarch64 无条件注册 `/dev/keyboard` 与 `/dev/mouse`，`OS01_HAS_USB=1` 已翻开，`/dev/usb` 与 `/bin/lsusb` 两架构齐平，`test-aarch64-usb-hid` 已实跑通过（`case=direct smp=1 result=PASS errors=0`）并接入 CI `full-matrix`。**剩余**：若改走 virtio-input 路线需新写生产者（全树无 virtio-input 代码） | 独立 |
| PCIe 总线二期 | 一期已闭环。**剩余**：① Type 1 桥（`pcie-root-port`）INTx swizzle ② Dragon Q8B ACPI `MCFG` 接入 ③ 更多 PCIe 驱动跨架构（`virtio-pci` 未接）与 **`dma-ranges` 翻译**（全树零命中）。**RPi5 `brcm,bcm2712-pcie` RC 间接配置与 Outbound ATU 已闭环**（真机实测通过） | PCIe 一期 ✅ |
| E2E 套件 aarch64 化 | `test-qemu` 的 **25 个 x86-only 套件**全部未解禁；aarch64 侧有 `test-aarch64 MODE=<...>`（**共 20 种 MODE**）+ `test-aarch64-pcie` + `SUITE=aarch64-*` 16 项 + `test-contract`。**`systest` 已接入**（UP `--cpus 1`：`total=122 passed=121 failed=0 skipped=1`）；**SMP `--cpus 2` 下 `poll` 偶发挂起待排查**；其余套件逐个跟进 | 无硬前置 |

### 真机阻断：树莓派 5 & Radxa Dragon Q8B

两块真机的早期内核路径已打通。**RPi5 已跨过根文件系统阻断**（2026-11-28 真机 USB 根盘 → `init` → BusyBox ash）；**Dragon Q8B 仍停在 `boot-3` `stage=fs component=root rc=-19`**。

| 问题 | 类别 | 状态 / 剩余解法 | 底账 |
|------|------|-----------------|------|
| **Dragon Q8B 无块设备** | 硬阻断 | ❌ **仍开放**——该板无 NVMe/USB 块驱动，待存储或内存根方案。RPi5 同类阻断已于 2026-11-28 用 RP1 xHCI + USB MSC 打通 | [USB 引导复验](driver/aarch64-usb-boot-qualification.md) |
| **GICv2 Group 0 / NS Group 1 交接取证** | 条件阻断 | ✅ 软件侧已就绪；**仍待** TF-A Group 1 实测 + PMR 读回审计 + 实机 IRQ 覆盖（CNTP / 定向 SGI / PL011 RX→TTY）与物理 SError 注入 | [`arch.md`](arch.md#aarch64-serror-与-gicv2-phase-22026-11-21) · [RP1 IRQ](testing/aarch64-rp1-irq.md) |
| **非 BSP CPU 强制 `enable-method=psci`** | 条件阻断 | ❌ **仍开放**——spin-table 平台全部 AP 拒启（`-3` FATAL）；RPi5 走 PSCI 不阻断本板 | [`arch.md`](arch.md) |

已闭环的真机推进项（RPi5 4 核 PSCI SMP、串口 RX 中断、Cortex-A76 PAN 异常）已并入 [`changelog.md`](changelog.md#2026-11-28)。

**平台能力上限（非阻断）**：PA 上限 40-bit / 1 TiB（未实现 `PARange` 动态探测）；identity map 默认 [0x0, 0x80000000)，启动块 ≥ 0x80000000 时扩到 [0x0, 0xC0000000)。详见 [`arch.md`](arch.md#平台能力上限非阻断选型需知)。

## P2 进程生命周期与用户 VM 统一

x86_64 早期为简化用户映像装载和页表管理，使用 2 MiB 页。后来 ELF 和堆切到 4 KiB，用户栈仍以 2 MiB 大页建立和复制。aarch64 采用 4 KiB 用户映射和显式驻留记录，记录涵盖 ELF、栈、匿名页、共享后备页和设备页。两边的差异来自不同阶段的 VM 策略。统一后的公共层负责进程发布、地址空间生命周期、映射所有权和页大小语义。寄存器帧、页表描述符、异常解码、CR3 / TTBR0 与 TLB 同步由架构后端实现。 [x86_64 ELF 与堆演进](superpowers/specs/2026-10-01-user-heap-elf-isolation-design.md) · [x86_64 fork](../kernel/arch/x86_64/sched/fork.c) · [aarch64 驻留记录](../kernel/include/arch/aarch64/user_vm_policy.h)

每项可单独合入和验收。先完成生命周期与 VM 两组，再导出 RSS，最后接入 monitor。表中依赖只列直接前置。

| 任务 | 直接前置 | 交付 | 独立验收 |
|------|----------|------|----------|
| **生命周期 1 · fork 与子任务发布** | — | 复用公共任务发布入口，统一 PID、父子关系、任务表和运行队列的提交与回滚。各架构构造子地址空间和返回帧，资源齐备后再发布。 | 双架构 QEMU 验证子进程返回值为 0、父进程拿到子 PID。注入子地址空间构造失败和发布失败，校验父进程映射、引用数、任务表和运行队列恢复。 |
| **生命周期 2 · exec 与地址空间替换** | — | 统一 `exec` 的准备、提交和退休边界，并提供锁内读取标量或持有 `mm` 引用的公共契约，供进程状态读取方使用。各架构完成映像装载、根切换和用户帧初始化。 | 双架构 QEMU 验证成功替换保留 PID / `birth_id`，失败保留旧映像与映射。x86_64 同时覆盖现有 `PT_INTERP` 路径。并发读取进程状态时，每个快照只对应旧映像或新映像，旧根切离后才可回收。 |
| **生命周期 3 · exit 与 waitpid 回收** | 生命周期 2 | 共用地址空间摘除契约，复用公共退出发布与 `waitpid` 路径，统一僵尸发布、孤儿接管和最终回收的顺序。 | 双架构 QEMU 验证正常退出、信号退出、父进程先退出和重复 `waitpid`。SMP 并发读进程状态时，已摘除地址空间的僵尸仍可读取身份，页表根和任务资源各回收一次。 |
| **用户 VM 1 · 驻留页所有权** | — | 统一独占页、COW 引用、共享后备页和借用设备页的映射与释放契约。描述实际页跨度和 `PROT_NONE` 保留页；撤映射后按后端同步要求释放。 | 宿主夹具逐类验证 4 KiB、x86_64 2 MiB、权限暂存及分配失败。检查撤映射、TLB 同步和释放顺序，断言设备页只撤销映射，自有页和引用各释放一次。 |
| **用户 VM 2 · 统一映射策略** | 用户 VM 1 | 上提 VMA 区间编辑、缺页提交、COW、`MAP_SHARED` 及 `brk` 的公共策略，复用 `shared_backing`。显式表达 eager / demand 提交，存量 `brk` 的分配时机和 OOM 行为先按各架构现有契约验证。 | 双架构验证 `mmap` → 触页 → `mprotect` → `munmap`、`brk` 增缩、fork 后私有页写入，以及独立进程映射同一对象后的可见性。注入 `MAP_FIXED` 和 COW 分配失败，检查原映射与引用。 |
| **用户 VM 3 · x86_64 用户栈迁移** | 生命周期 2、用户 VM 1 | 将早期 2 MiB 用户栈迁入公共用户页管理，使用 4 KiB 页并纳入通用 fork 和回收策略。保留现有栈的用户可见边界与入口 ABI，保留 VMM 的大页能力。 | x86_64 宿主或内核自测检查栈映射粒度与失败回滚。QEMU 验证 `argv` / `envp`、栈边界、fork 后父子栈写隔离、exec 和退出回收。 |
| **RSS 1 · 内核记账与 procfs** | 生命周期 1、生命周期 3、用户 VM 2、用户 VM 3 | 在 `mm` 中按提交结果维护驻留字节数。已驻留的普通用户 RAM 按映射跨度计入，COW 和共享页按进程计，仍有物理页的 `PROT_NONE` 计入，设备页排除。`/proc/<pid>/status` 在 `Version: 1` 下增补可选 `VmRSS: <数值> kB`，通过生命周期快照读取。 | 宿主验证格式、快照和零值。双架构 QEMU 用受控映射精确比对触页、`munmap`、COW 写入、`exec`、退出及失败回滚前后的差值，并验证共享页在父子行各计一次。 |
| **RSS 2 · monitor 进程内存列** | RSS 1 | `monitor` 复用现有 status 采集，将 RSS 传到进程模型和显示列。旧内核缺字段时显示 `--`，真实零值显示 `0`。 | 扩展 `test-monitor-host` 的 `collect`、`model`、`render` 用例，覆盖缺字段、零值、溢出与窄终端。用 x86_64 `SUITE=monitor` 和 aarch64 产品 QEMU 路径端到端验证，受控子进程触页及撤映射时，对照同 PID 的 status 与 monitor 行。 |

生命周期与 VM 的回归入口沿用顶层 `make OS01_SYSTEST=1 test-syscall`（x86_64）及 `make PROFILE=aarch64-clang test-aarch64 MODE=systest`。内核自测与 syscall E2E 分开构建。共享后备对象可沿用 aarch64 的 `MODE=user-runtime USER_RUNTIME_CASE=map-shared`，为 x86_64 增补对应覆盖。 [测试规范](testing/testing-policy.md) · [构建与测试入口](build/build.md)

## 🖥 P3 GUI

底账：[`gui/gui.md`](gui/gui.md#p3-gui-后续规划中)

| 项 | 剩余范围 | 依赖 |
|----|----------|------|
| GUI-4 字体与资源 | 裁剪的抗锯齿位图字体与编译内置图标；单列中文字符集、字库容量与输入方案。**当前仍只有 LVGL 内置 `lv_font_montserrat_{12,14,16,20,24}`（产物实为 6 个），无中文字形、无自建裁剪位图字体**——唯一自建位图资源是图标而非字体 | GUI-1/2/2b/3 ✅ |
| GUI-5 Window Server + compositor | surface、IPC、缓冲共享、损伤区域、Z-order、移动/缩放、遮挡、焦点/输入抓取、进程退出回收；收紧 `/dev/fb` 与重叠 gfx view 的旁路访问 | GUI-1/2/2b ✅ |
| GUI-6 terminal 窗口化 | 渲染输出接入窗口 surface；键盘只投递到焦点终端；缩放时更新 PTY winsize 并接通 SIGWINCH（SIGWINCH ✅ 已闭环） | GUI-5 |
| 帧耗时与呈现能力 | **仍缺跨分辨率帧耗时分布统计与统一帧时序子系统**——现有计时均为诊断级，全树无 frame-timing 符号 | — |
| 内存池与资源生命周期 | 4 MiB TLSF 池实体是**每进程静态 BSS 数组**；**资源生命周期管理完全缺失**（无字体/图片加载器、无 layer/surface 对象、无引用计数；LVGL 全部图片解码器关闭）；反复创建/销毁、低内存、池耗尽测试均未做 | — |
| libc / 可选 LVGL 能力 | ① `lseek` 归位到 `libc/include/unistd.h` ② pthread 后端（现仅非递归 mutex）③ FreeType/ThorVG/图片解码库逐项审计 | — |
| 构建与版本维护 | **「归档成员 == 当前对象清单」无断言目标**；`libk.a` 直接 `ar rcs` 不删包——删源码后旧成员残留（`libc.a` / `libm.a` 已修） | — |
| aarch64 GUI 栈 | **显示基础已就绪**（2026-11-28，Bochs Display PCIe 驱动 + aarch64 默认 QEMU 显示）。**仍缺**：① `gfx`/`gui`/`gui-desktop` E2E 套件仍是 x86-only ② 真机分辨率仍受 TF 卡 VideoCore `config.txt` 约束 | 显示驱动 ✅ |

顺序：**GUI-4** → **GUI-5** → **GUI-6**；GUI-5/6 是独立系统工程，不与首版单进程桌面捆绑。

## 🔧 P4 硬件适配

底账：[`driver/driver.md`](driver/driver.md#roadmap-p4-硬件适配待办技术底账)

| 项 | 剩余范围 | 借鉴 |
|----|----------|------|
| 真机启动 (USB) | x86_64 侧仍需制作实机可引导 USB 盘，验证 UEFI + bootloader + xHCI 实机自举路径，并采集控制器 BDF、固件版本、外设 `VID:PID`、协商速度、拓扑与热拔插日志。代码路径与 QEMU 验收已闭环（`SUITE=usb-boot` 6/6 + `SUITE=usb-hid`）；**aarch64 侧已先行闭环** | Tilck |
| USB 大容量存储覆盖 | 现仅 **BOT**（协议 0x50）、**512 字节逻辑块**、**32 位 LBA**；**无 UAS**、**无 4Kn**、**无 >2 TiB**、**无热插拔重探测**（`xhci_msc_probe_controller()` 仅 init 调用一次），**无用户态挂载入口**（无 `mount` syscall） | Linux usb-storage |
| NVMe 驱动 | PCIe NVMe 1.4+ 控制器，Admin/IO 队列对与 Doorbell 机制，替代 AHCI 成为高性能块设备（`kernel/` 下无任何 nvme 代码） | Linux nvme / HelenOS |
| HPET clocksource | 真实硬件跨平台高精度定时器源（全树无 hpet 实现） | — |
| ACPI 电源管理（休眠） | **FADT 仅取 offset 64 的 PM1a 块**、**MADT entry 全量解析**，**DSDT/AML 未解析**；**S5 关机已闭环**。**剩余 S3 睡眠/唤醒**（SLP_TYP 选择、进入与唤醒路径、真机验证） | — |

## 📐 P5 ABI 扩展/兼容性

底账：[`syscall/syscall.md`](syscall/syscall.md#roadmap-p5-abi-扩展--兼容性缺口技术底账) · [`libc/libc.md`](libc/libc.md#5-已知限制) · [`signal/signal.md`](signal/signal.md#信号侧缺口汇总roadmap-p5) · [`fs/filesystem.md`](fs/filesystem.md#procfs-缺口roadmap-p5)

依赖链：`ELF loader ✅ → 动态链接器 T1/T2/T3 ✅（仅 x86_64）→ **T4 aarch64 对齐（未做）** → Alpine apk/musl`；`futex ✅ → clone → pthread`；`socket ✅ → AF_UNIX`；`mbedTLS ✅（仅入库为 `libmbedtls.a`，未接入 BusyBox）→ HTTPS`。

| 项 | 剩余范围 |
|----|----------|
| 动态链接器 | **T1/T2/T3 已闭环（2026-11-28，仅 x86_64）**。剩余：① **T4 aarch64 对齐**（aarch64 目前全静态）② dlopen/dlsym ③ GNU hash（库侧严格拒绝）④ `.so` 内 TLS ⑤ lazy PLT（当前 eager）⑥ 解释器 ABI 裁决——GNU-note 主镜像 + PT_INTERP 维持 exec 两入口 `-ENOEXEC`，打开前须先裁决「解释器任务级 ABI 分流」 |
| rt_sigaction | 现代信号语义（SA_RESTART / si_value / 实时信号）——现兼容层只做转发到 `SYS_signal` |
| x86_64 signal 帧 FPU 区 | `struct sigframe` 仅 200 B 通用寄存器 + blocked 掩码，无 x87/SSE 状态——handler 用 FP 会毁掉被打断上下文。aarch64 已闭环（816 B 帧含 `fp[528]@288`），本项为 x86_64 对齐任务 |
| clone/pthread | 内核无 `SYS_clone`（Linux nr 56 直接映射到 `SYS_fork`）；libc 只声明 mutex 一族，无 `pthread_create` / 线程 / 条件变量 / 信号量 / 递归 mutex。**x86_64 线程上下文前置已闭环**（2026-11-24） |
| FIFO 命名管道 | `S_IFIFO` 语义 + mkfifo（当前仅有 pipe 的合成 stat，无 mkfifo） |
| 作业控制（剩余） | SIGTSTP/SIGCONT 完整作业控制（bg/fg/jobs）——`TASK_STOPPED` 有定义但内核无任何置位点，TTY 明确丢弃 VSUSP 字符；控制终端与前台进程组完整语义 |
| /proc 完善 | `/proc/<pid>/stat` 不存在；`status` 仍缺 signal mask 与 utime/stime（`task_t` 用户/内核 tick 记账前置已随 itimer 闭环）；`cmdline` 完全缺失 |
| HTTPS/TLS | **HTTPS 能力本身已具备**（BusyBox 1.36 自带 TLS 客户端）；`libmbedtls.a` 已入库但 wget 不链接它。剩余二选一——接进 BusyBox，或改用 BusyBox 内建 TLS 并放弃 mbedTLS 路线；**并补 guest 端 HTTPS 端到端验证**（当前无 guest 端 `wget https://` 实测证据） |
| AF_UNIX/socketpair | `socketpair()` 是 ENOSYS 桩；内核 `socket_alloc()` **不校验 domain**，请求 `AF_UNIX` 会拿到 TCP/UDP socket 而非报错——**这是正确性缺口，不只是缺功能** |
| Alpine apk/musl | musl 二进制包兼容路线——前置裁决见「动态链接器」行的解释器 ABI 裁决 |

## 其他 OS 设计借鉴

| 建议优先级 | 新任务与首版范围 | 完成条件 | 设计来源 |
|---|---|---|---|
| P2 | **输出可查询的根设备诊断快照**。沿 PCI 枚举、块设备注册、根分区匹配三步记录设备来源、候选数和最近错误。挂载失败时从早期串口导出，启动成功后从只读 procfs 节点读取相同字段。 | 用 QEMU 准备无块设备、有盘但根 GUID 不匹配、正常挂载三种配置。前两种仅凭串口即可区分停在哪一步；成功配置可从 shell 查到选中的块设备和分区。 | Fuchsia Inspect 让组件发布可按层次读取的当前状态。[Inspect](https://fuchsia.dev/fuchsia-src/development/diagnostics/inspect) |
| P1 | **让用户程序主动收紧系统调用权限**。借鉴单向收紧原则，首版允许程序在打开输入后放弃后续路径打开权限；原生和兼容入口共用策略，限制随 fork/exec 继承。 | 两架构 systest 证明：已打开的 FD 仍可读，`open` 和 `openat` 均被拒绝，子进程和替换后的程序维持限制，再次调用也无法恢复权限。兼容入口在支持它的 profile 上覆盖。 | OpenBSD 允许进程逐步放弃一组操作。[pledge(2)](https://man.openbsd.org/pledge.2) |
| P5 | **为用户态事件循环提供持久订阅**。在现有 poll 就绪判定上试做 BSD 风格的事件队列，首版只接管道可读和单调时钟定时器，供终端或桌面循环一次等待两类事件。 | systest 覆盖先写后订阅、先订阅后写、定时器到期和删除订阅；关闭管道再复用同一 FD 编号时，新管道不得收到旧订阅的通知。aarch64 SMP 验收前先关闭上文的 poll 偶发挂起问题。 | BSD kqueue 的注册、就绪检查与批量取回机制。[kqueue(2)](https://man.openbsd.org/kqueue.2) |

根设备诊断可随两块 ARM 板的 rootfs 联调推进，首次验收可在 QEMU 完成。权限收紧和事件队列涉及新用户态 ABI，各自先用一个调用方验证语义，再扩大覆盖范围。

---

## Parked（未闭环 follow-on，随时可拾起）

当前仍挂起项（均不阻塞主线）：

- **两个内核 flaky 待裁决（2026-12-04，均未修、未声称已修）**：
  - `kernel-selftest` 的 `x86_fork_truncate`：协调者与子进程各持一个**独立起算**的 500 jiffies 预算（协调者从写 GO 起算，子进程从抵达暂停点起算），CI 超卖（4 vCPU host 跑 `-smp 8` guest）下探针 fork 迟到即让子进程自行超时，`fork()` 返回 `-ETIMEDOUT`。
  - `systest` 的 `exec_replace`：父进程读 `/proc/<pid>/maps` 与子进程 `mmap`/`munmap` 循环并发时硬死锁——x86_64 的 maps 读者用 `spin_lock_irqsave(&mm->lock)` **关中断**自旋整段遍历，而 OS01 的 `spin_lock()` **不关抢占**，持锁的子进程在单核上再也拿不到 CPU。
  - 症状、CI 证据、复现率与候选修复方向见 [专题文档](debug/2026-12-04-x86-fork-truncate-and-exec-replace-hangs.md)；两条已在 `config/flake-ledger.json` 登记为 `open`，等待裁决（修 / 降级 / 豁免）。

- **生命周期 1 · fork 与子任务发布统一评审 deferred minors（2026-12-02，均 Minor，不阻塞主线）**：
  - `hosttests/cases/test_sched_fork.c`：`g_discard_files_at_discard` 类型为 `task_t *` 而非 `files_t *`（纯测试变量类型瑕疵，断言仍校验指针值）。
  - `kernel/arch/x86_64/memory/vmm.c`：`OS01_SELFTEST` 下 `x86_vmm_release_owned_4k` 在 `g_watch_free_root != NULL` 时未按 `pgdir` 过滤即扣减 `SCHED_FORK_RES_X86_PRIVATE_4K`（串行 `boot_late` 自测下安全，若并发进程退出与 x86 fork 回滚自测重叠才可能多扣）。
  - `kernel/selftest/test_aarch64_user_fork_cow.c`：`fc_snap_page()` 重复了 `fc_record()` 的 `resident_list` 遍历。
  - `kernel/selftest/test_x86_fork_lifecycle.c`：`check_rollback_observation()` 在成功对照路径检查了 `base_fb` 的 `page_cow_refs` 不变性，未显式检查 `base_shared[0..1]`（共享后备页不使用 PMM COW 引用，且失败回滚路径均已核对）。
  - `hosttests/cases/test_fork_user_map.c`：文件头部与注释中仍保留 `kernel/sched/task.c` / `task.c` 旧路径描述（断言本身已迁至 `kernel/arch/x86_64/sched/fork.c`）。

- **aarch64 RP1 MSI-X / 控制台 RX 中断评审 deferred minors（2026-11-28）**：
  - `kernel/arch/x86_64/mm/kasan_boot.c`：x86_64 既有文件（本分支未改动）。
  - `aarch64` 既有函数栈帧超 512 B：`aarch64_pcie_prepare`（896 B）与 `aarch64_uart_select_from_handoff`（608 B）在 `aarch64-clang` `kernel.elf` 上超出 `qemutests/stack_frame_audit.py` 512 B 上限（源自 `master` 既有实现，未纳入 `BASELINE_EXCEPTIONS`，本分支未引入；`dtb_init` 已压回 `720 B <= 768 B` 基线）。
  - RPi5 实机 `rp1_irq_probe` A/B 诊断计数对比（可选）：标准镜像已完成 RPi5 实机冷启动 `PL011 console RX armed via RP1 source=25 intid=160` 与 `ash` 交互验证；如需留存 `irq` vs `poll` 字节计数对比，可再重编诊断镜像执行 `tools/tests/aarch64_rp1_irq_board.py`（详见 `testing/aarch64-rp1-irq.md`）。

- **GUI QEMU suite 中 guest 侧 `test_lvgl` 的用户态 SIGSEGV（2026-10-22 偶发）**：
  - 第二轮修复期间观察到一次（SMP 1 `smoke` 报 `rc=139`，`0x49884D` memset），后续运行与最终干净门禁均未复现。未修、未声称已修。后续需在能复现时抓寄存器/栈再定位。详见 [GUI-2 验证报告](superpowers/reports/2026-10-22-gui-2-validation.md) §7.5。

- **测试配置 QEMU 中 ash 用户态 SIGSEGV（2026-10-24 偶发）**：
  - 验证 terminal ARM 时观察到一次，后续放慢命令发送后通过。尚未定位，详见 [terminal ARM 调查](debug/2026-10-24-fbtest-terminal-arm-validation.md)。

- **monitor 计划遗留 parked 项（2026-10-11）**：
  - **正确性防护**：② `file_free` 仅在 `f->node` 非空时调 `vfs_file_release`，`fs_private` 有值而无 node 的理论状态会泄漏快照（open 契约保证不可达）。
  - **验证强度缺口**：⑥ monitor QEMU 双核绑核验证弱（亚 0.2s 迁移漏检可被 epoch 探测错过；需补受限内核 spin 自测）。
  - **语义/契约选择备案**：⑪ `monitor_collect` 在 `opendir("/proc")` 失败时返回 0 + 空进程列表，与"无进程"不可区分；⑫ thermal `stale` 标记与进程 `stale` 字段等待独立 thermal 计划激活。

- **x86 PTE 权限评审 deferred minors（2026-11-13，4 项，均 Minor）**：
  - ① `kernel/selftest/{test_uaccess,test_deep_copy_argv}.c` 中间表 PA 仍用 `PAGE_4K_MASK`（如 `kernel/selftest/test_uaccess.c:257,268,303,321`）；② `kernel/include/arch/x86_64/pte.h:22` 遗留含糊 `PAGE_PAT` 别名（零用户——`pte_bits.h:30-32` 已用 `PAGE_PAT_LARGE` 取代含糊名，但旧别名仍在）；③ `hosttests/cases/test_x86_vmm_backend.c` 缺文件尾换行。
  - ~~原第 ③ 项「`trap.c` 无 VMA COW resolve 未走 `x86_pte_4k_make`」已闭环~~：VMA COW resolve 的 privatize 与 in-place upgrade 两个分支现均走 `x86_pte_4k_make`（`kernel/arch/x86_64/intr/trap.c:622,628`）。

- **内存管理架构边界评审 deferred minors（2026-11-14，M-1..M-5）**：
  - ~~① `memory/user_vm.h` 首行 guard 外 include ARM `vmm_backend.h`~~ **已闭环**：该头已归位到 `kernel/include/arch/aarch64/user_vm.h`，且不再 include ARM `vmm_backend.h`；② ~9 个夹具 + `printk_fb.c` 注释级旧路径（`printk_fb.c` 现按架构落在 `kernel/arch/x86_64/runtime/` 与 `kernel/arch/aarch64/runtime/`，自身头部路径已更新）；③ syscall 审计豁免是仓库级非按文件；④ `mm_header_boundary.py` flag 传递依赖全 dash 前缀（`qemutests/mm_header_boundary.py:98-103` 的 argparse 全为 `--` 前缀）；⑤ ARM fixture shadow mmu.h 用 bool 无 stdbool.h（`hosttests/mock/page_table_aarch64_include/arch/aarch64/mmu.h`，`bool` 有 2 处、`stdbool.h` 未 include）。
  - **中立目录归位第二轮**：`driver/serial.c`（仍 include `intr/apic.h` + `arch/io.h` 等 x86 专属头）等 x86-only 文件仍在原目录；**2026-11-22 输入消费面解耦后已先行清掉一批**——`i8042.c` / `ps2_kbd.c` / `ps2_mouse.c` 下沉到 `kernel/arch/x86_64/driver/`，`kernel/driver/keyboard.c` 与 `mouse.c` 改为只消费 `input_route` / `input_ps2` / `mouse_proto` 中立面（`kernel/driver/keyboard.c` 现只 include `arch/spinlock.h` 等架构中立头）。剩余整体迁移可另开一轮。

- **消除 NR_CPUS / 动态 SMP 评审 deferred minors（2026-11-29，均 Minor，不阻塞主线）**：
  - **验证/框架**：`qemutests/run_hosttests.py::legacy_errors` 对「打印 `[FAIL]` 但不输出 summary」的 host 二进制仍判 PASS；先修既有 `hosttests/cases/test_xhci_init.c:495` 的同类假绿，再全局收紧。`kernel/selftest/test_bcache.c` 的 `bc_gate[cpu]` 无上界检查（>256 核 AArch64 拓扑会 OOB）。`kernel/selftest/test_aarch64_user_migration.c` 只由既有已坏的 `MODE=user-runtime USER_RUNTIME_CASE=migration` 变体编译，需手工确认链接后再修该变体。`hosttests/cases/test_boot_contract_cpu_prepare.c::main` 仍 `return 0`（失败仅靠 summary banner）。
  - **高核数覆盖**：spec §3.5.3 的 128 核 sched 选核 / IPI 目标遍历 / TLB shootdown 单测未单独存在（65 核已覆盖多字路径，`cpumask` 有 128 核用例）。x86 `dynamic-smp` 无 bit64 握手行（靠 online/ipi_ready/scheduler_ok + 末核证据覆盖）。AArch64 GICv3 16/65 未进 CI，建议加 nightly job。
  - **测试夹具**：host mock 用固定 128 槽 arena 而非 spec 的动态分配（fail-closed，65/128 已覆盖）；`mock_set_num_cpus(TEST_MAX_CPUS+1)` 的拒绝路径无负例测试；`hosttests/mock/pmm_boot_include/percpu/percpu.h` 重复定义 `TEST_MAX_CPUS`（被 `-Wno-macro-redefined` 静默）；新增 `-Wsign-compare` 噪音（`test_boot_services_spawn.c:338`、`test_mbox_interruptible.c:117`、`switch_complete_test_runtime.h:800`）。
  - **KASAN/构建**：KASAN leg 会在共享 `build/x86_64-clang` 留下 ASAN 对象，其后非 KASAN 套件链接失败，需 `make clean` 或隔离 build root；全用户态 KASAN `sched_unblock_blocked` #GP 的既有债已于 2026-11-30 根因闭环并修复——根因不是链表写坏，而是 KASan 构建把栈保护 guard 切成 linux-gnu 三元组的 TLS guard（`%fs:0x28`），内核态无 FS base，修复为 `-mstack-protector-guard=global`（见 [`build/build.md`](build/build.md) 的 `san-ubsan` / `san-kasan` 段与定位报告）。
  - **代码 minor**：`cpumask_alloc_n` 分配的掩码被按全局 `num_cpus` 宽度的 helper 读写，需 capacity 契约或 `_n` 变体；`subsys_cpu_prepare_result()` 按当前 `num_cpus` 拷贝 prepare 时分配的掩码字数（理论耦合）；`kernel/arch/aarch64/intr/irq_probe.c` GICv3 自发 SGI 缺 Aff0<16 守卫；`benchmark_state_init` re-grow 不释放旧表；PT-root registry 扩容不释放旧表；`sched_balance_init` 在 x86 分配未使用的候选缓冲；`BALANCE_DEBUG_TRACE` 脚手架残留；`aarch64_user_vm_cpu_id` 哨兵与 `g_irq_depth_capacity` 比较而非 `num_cpus`；`gic_send_sgi_mask` GICv2 分支合成 `1u<<cpu` 而非 banked target byte；`gic_irq_config` v3 把 legacy `uint8_t targets` 当逻辑 CPU；`ipi_send_logical` GICv3 两字 128 核掩码上限；UEFI `gicd_base + 0x10000` 无溢出守卫与死分支；`irq_probe.c` GICv2/v3 哨兵 asm 窗口重复约 50 行；stale comments（`kernel/include/arch/smp.h:88` 第三项检查、`trap.c`/`irq_probe.c` 的 `gic_cpu_init`、`kernel/Makefile:600` 的 `gate.h set_tss64`）；`kernel/net/net.c` 与 `kernel/include/arch/aarch64/smp_boot_core.h` 缺文件尾换行；`test_gicv3_mpidr_ipi` 的 SGI1R oracle 复用生产编码器；`hosttests/mock/vmm_gate_test_runtime.h` 的 `void kfree` 与生产 `size_t kfree` 签名漂移。
  - **其它**：`user/monitor/collect.h` 保留 `MONITOR_MAX_CPU=8` 与 1024 字节 `/proc/stat` 读取上限，65 核下 monitor 读不全；`test_aarch64_sched_tick` / `test_aarch64_user_migration` 的 256 槽诊断 arena 对 >256 核拓扑无界；既有 `test_gfx_runner` hash-guard 断言与 `run.mk` 现有文本不一致（分支未触碰 `run.mk` 该段）。

- **Craton 改名暂缓（2026-11-17 用户决定）**：
  - README + boot logo 已改（`13c379be`）并验收；**GitHub repo 名与其余 OS01 字符串（2026-11-17 实测 5159 处 / 926 文件：docs 317、kernel 207、hosttests 154、qemutests 99、user 42、libc 23）明确暂缓**，含 `OS01_*` 构建标识符族（`OS01_PROFILE_FILE` / `OS01_SYSTEST` / `OS01_SELFTEST` 等）、include 路径 `<os01/compiler_rt.h>`、LICENSE/README/AGENTS.md 标题行。机械但广面的替换，宜与 repo 重命名同批做。
  - aarch64 boot logo 字标区缝隙透出灰色 (152,152,152) 底层小字（2026-11-08 起既有，疑为固件/早期控制台文字残留，logo 不做整带清除）：可作日后清理项（画字标前清带）。


## 🔧 P2 测试治理：host 侧剩余源码钉（2026-12-02 裁决后仍开放）

2026-12-02 的「消除源码文本钉」批次已把 **Python 侧**钉清零（门禁从 19 个文件降到 3 个结构不变量豁免），并把 C 侧已覆盖的 10 个源码钉删除、1 个换成行为测试（`test_elf_load_4k.c` 的 ELF over-cap）。下表是**仍然开放**的 C 侧源码钉：它们钉住的代码**没有被任何 host 测试链接**，因此单次编译/链接证明不了，需要新建 host 链接档或实机行为测试。

| 组 | 用例 | 钉住的生产 TU | 现状 | 闭合方案 |
|---|---|---|---|---|
| A | ~~`test_fork_user_map.c` 的 12 个 `test_fork_*` / `test_x86_arch_fork_*`~~ | `kernel/arch/x86_64/sched/fork.c`（**已链接**） | **已闭环（2026-12-03）** | 在 `test_arch_fork_validate`（链接真实 `fork.c` + `-DARCH_PAGE_OFFSET=0` + `-Wl,--wrap=calloc`）新增 4 组行为用例：`test_arch_fork_clone_success_leaf_policies`（2 MiB 私有副本、RO/ELF 4K 私有副本、可写页双端 COW、既有 COW 引用递增、`VMA_IO` 借用与 `arch_fork_prepare_child`）、`test_arch_fork_clone_vma_oom_before_table_work`、`test_arch_fork_clone_2m_oom_no_fallback`、`test_arch_fork_clone_publish_fail_restores_parent_and_cow`；已从 `test_fork_user_map.c` 删除全部 11 个 `fork.c` 源码钉及 `slurp_task_c` |
| B | ~~`test_fork_user_map.c::test_retirement_and_signal_source_contract`~~ | `kernel/arch/x86_64/intr/trap.c` + `kernel/sched/exit.c` + `kernel/arch/x86_64/sched/exit.c` | **已闭环（2026-12-03）** | `trap.c` 侧由 `test_arch_signal_delivery` 覆盖（CPL0/ring3/NULL 帧；ring3 特权 `sti` 为 host 不可观测边界）；`exit.c` 侧已在 `test_x86_aslr_exec` 链接真实 `kernel/sched/exit.c` 与 `kernel/arch/x86_64/sched/exit.c`，新增 `test_sched_process_exit_retirement_order` 验证 `task_list_lock` 持有下先清 `tsk->mm` 再 `arch_switch_mm(init_mm.pgdir)`、解锁后再 `mm_put(old_mm)`；已删除 `test_fork_user_map.c` 中的 `test_retirement_and_signal_source_contract` 及源码扫描辅助函数 |
| C | ~~`test_smp_boot_unified.c` 的 2 个 `test_*_arch_progress_fill_source_contract`~~ | `kernel/arch/x86_64/smp/smp.c`、`kernel/arch/aarch64/smp/smp.c` | **已闭环（2026-12-03）** | 在 `kernel/core/smp.c` 启动验收中追加 `st->arch_rc == 0` 与 `arch_smp_status_consistent(st)` 校验，并在 `OS01_SELFTEST` 下打印 `[boot-1] smp_status requested=... online=... failed_stage=... arch_rc=...`；已从 `test_smp_boot_unified.c` 删除 2 个源码扫描用例及 `smp_src_slurp` / `assert_order` / `assert_between` |
| D | ~~`test_process_image_lifecycle.c` 的 2 个 `*_calls_mm_init_user_heap`~~ | `kernel/arch/x86_64/sched/exec.c`（spawn/exec 路径） | **已闭环（2026-12-03）** | `test_x86_aslr_exec` 已链接真实 `kernel/arch/x86_64/memory/brk.c` 与 `kernel/memory/vm_area.c` 并移除 `mm_init_user_heap` 桩，改为 `assert_single_zero_heap_vma` 行为断言（`sched_exec` PIE/ET_EXEC 与 `spawn_user_task` 后恰好一个零长 `VMA_HEAP` 落在 `ALIGN_UP(end_code, 4096)`）；已删除 `test_process_image_lifecycle.c` 的 2 个源码钉 |
| E | ~~`test_user_protected_ranges.c::test_wiring_order_in_vma_c`（device 分支）~~ | `kernel/arch/x86_64/memory/mmap.c`（**已链接**） | **已闭环（2026-12-03）** | 已替换为行为测试 `test_device_mmap_rejects_protected_ranges_before_callback`：覆盖 `MAP_FIXED` 受保护区间拒接、非 fixed 跳过保留区及 `-ENOMEM` 路径下 `_dev_mmap` 回调零调用 |

> 处置依据与逐项裁决见 [`testing/audit-dispositions.md`](testing/audit-dispositions.md)；本表只记录**状态与闭合方案**，不复制证据。

## 近期闭环索引（最近 2 天：2026-11-27 ~ 2026-11-29）

完整「做了什么 / 关键结论 / 验证」见 [`changelog.md`](changelog.md)；此处只列条目名。

| 闭环项 | 日期 | 详情 |
|--------|------|------|
| **中断/异常 dispatch 第一期遗留闭环**（host 测试补强：decoder 行名诊断 · x86 CPL0+U/S=1 判 KERNEL · ARM OTHER EC 无效 FAR 与有效 FAR 地址/有效位断言 · host 现场与布局假设显式化 · ARM backend 变异 RED 证据；调用链审计：重复边按重数聚合、间接边带调用点标识、4 条 fixture 单测；维护性收尾：ARM 私有头统一 `pt_regs_t *` · `test_uaccess.c` 分配注释按实际粒度校正 · `intr.mk` 头依赖限定范围说明与 prerequisite 补齐） | 11-29 | [changelog](changelog.md#2026-11-29) |
| **POSIX itimer 评审 deferred minors 闭环**（poll/select 的等待打断判定统一到 `signal_abort_mask()` · itimer 诊断观察点的迁移重检与锁序修正 · `signal.md` / `changelog.md` / `decisions.md` 表述与计数校正） | 11-29 | [changelog](changelog.md#2026-11-29) · [signal](signal/signal.md#可中断等待判定与锁序) |
| **统一 SMP 启动评审 deferred minors 闭环**（失败路径 `requested`/`online`/`online_mask` 快照补全为真实进度 + 两架构共用架构中立 helper + 全树退役路径注释清理） | 11-29 | [changelog](changelog.md#2026-11-29) · [smp](smp/smp.md#统一-smp-启动状态快照契约) · [spec](superpowers/specs/2026-11-29-smp-boot-status-failure-snapshot-design.md) |
| **POSIX 间隔定时器（`alarm` / `setitimer` / `getitimer`）**（`ITIMER_REAL` / `ITIMER_VIRTUAL` / `ITIMER_PROF` 跨 x86_64 与 aarch64 闭环，支持可中断等待 `EINTR` 与 BusyBox `wget -T`） | 11-28 | [changelog](changelog.md#2026-11-28) · [signal](signal/signal.md) |
| **aarch64 USB 引导 + xHCI 核心跨架构共用**（QEMU `virt` 的 `qemu-xhci` + `usb-storage` 引导；`usba` 发布与 ESP GUID 选盘；`test-aarch64-usb-boot` 三组含 GUID 不匹配闭门负例） | 11-28 | [changelog](changelog.md#2026-11-28) · [driver](driver/driver.md#aarch64-usb--hid--显示接入2026-11-28) |
| **RPi5 RP1 PCIe RC 接管 + xHCI 主机 + MSI-X 控制台 RX**（RC 间接配置与 Outbound ATU；真机 `source=25 intid=160 probe=ok`；真机 USB 根盘 → `init` → BusyBox ash） | 11-28 | [changelog](changelog.md#2026-11-28) · [USB 引导](driver/aarch64-usb-boot-qualification.md) · [RP1 IRQ](testing/aarch64-rp1-irq.md) |
| **Cortex-A76（ARMv8.1-PAN）用户态写权限异常**（`SYS_getrandom` 改走内核缓冲回填；真机从 Data Abort 恢复到拉起 `init`） | 11-28 | [changelog](changelog.md#2026-11-28) |
| **aarch64 显示基础就绪**（Bochs Display PCIe MMIO 驱动 + aarch64 默认 QEMU 显示 + `/dev/fb` / `/dev/gfx0` 注册） | 11-28 | [changelog](changelog.md#2026-11-28) · [gui](gui/gui.md#aarch64-gui-栈) |
| **aarch64 xHCI Boot HID 键盘与鼠标**（`kernel/driver/xhci_hid.c` 升为架构中立；aarch64 无条件注册 `/dev/keyboard` 与 `/dev/mouse`；`usb_hid_probe` 解禁） | 11-28 | [changelog](changelog.md#2026-11-28) · [driver](driver/driver.md#aarch64-usb--hid--显示接入2026-11-28) |
| **动态链接器 T1/T2/T3 全链闭环（仅 x86_64）**（T1 exec `PT_INTERP` · T2 ld.so 符号重定位与 `DT_NEEDED` · T3 共享 libc + MAP_PRIVATE file-backed 装库；解释器运行时常驻每个 x86 镜像，`/bin/date` 即动态版） | 11-28 | [changelog](changelog.md#2026-11-28) · [syscall](syscall/syscall.md#动态链接器t1t2t3-已闭环仅-x86_64) |
| **AArch64 PCIe 一期、DTB `interrupt-map` INTx、`pci_iomap_range()`、AHCI 跨架构与 GICv2m MSI-X**（`OS01_HAS_PCI=1`；QEMU `virt` ECAM 枚举、`/dev/pci`、`lspci`、`ich9-ahci` `/dev/hdb`） | 11-27 | [changelog](changelog.md#2026-11-27) · [spec](superpowers/specs/2026-11-27-aarch64-pcie-bus-design.md) |
| **Radxa Dragon Q8B（SC8280XP）早期内核打通 + GICv3 + ACPI 拓扑回退 + GENI UART**（停在 `boot-3` 根文件系统 `-ENODEV`） | 11-27 | [changelog](changelog.md#2026-11-27) |
| **aarch64 `systest` E2E 接入与 GUI/gfx sysroot 解禁**（`MODE=systest` UP 121/122 PASS） | 11-27 | [changelog](changelog.md#2026-11-27) |
| **aarch64 双平台 UEFI 启动配置（ESP `/config.txt`）+ bring-up 构建开关退役** | 11-26 | [changelog](changelog.md#2026-11-26) · [spec](superpowers/specs/2026-11-25-aarch64-uefi-boot-config-design.md) |
