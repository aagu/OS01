# OS01 优化路线图

> **基准**：`a00492d`（master，2026-12-16）　**日期**：2026-12-17

本文件**只列未完成 / 进行中**的规划项，且只保留**状态与指针**——每个缺口的现状、证据、文件行号与剩余范围记在专题文档里。已完成工作见 [`changelog.md`](changelog.md)，近期闭环条目另见本文件末尾的「近期闭环索引」，文档全景见 [`README.md`](README.md)。

**专题底账**（改代码前先读对应文档）：[`arch.md`](arch.md)（aarch64 能力齐平）· [`syscall/syscall.md`](syscall/syscall.md)（P5）· [`gui/gui.md`](gui/gui.md)（P3）· [`driver/driver.md`](driver/driver.md)（P4 + aarch64 USB/显示/网卡）· [`net/network.md`](net/network.md)（lwIP + 网卡驱动）· [`build/build.md`](build/build.md)（P1 插桩）· [`libc/libc.md`](libc/libc.md) · [`signal/signal.md`](signal/signal.md) · [`fs/filesystem.md`](fs/filesystem.md) · [`testing/testing-policy.md`](testing/testing-policy.md)

## 待办总览

| 优先级 | 主题 | 未完成项 | 备注 |
|-------|------|---------|------|
| **P0** | 工程与测试基础设施 | 0 | — |
| **P1** | 安全加固 | 1 | UBSan/KASan 后续 3 项（栈插桩 / 全局插桩 / aarch64 接入） |
| **P2** | aarch64 适配 | 4 | 能力齐平 3（[网络栈后续](#aarch64-网络栈接入) / PCIe 二期 / E2E 套件）· 真机阻断 1（GICv2 Group 1 交接取证——仅余 RPi5 侧；Q8B 实为 GICv3，不适用本项） |
| **P2** | 架构治理 / 扩展性 | 5 | [子系统与跨架构治理](#p2-子系统与跨架构治理代码去重与抽象校准)（前五轮 44 项 `DUP-1..18` / `ABS-S1..16` / `ABS-D1..10` 已全部闭环；第六轮基于多线程、`libc` 与 `ospkg` 新提交新增 5 项：`DUP-19..21` / `ABS-S17` / `ABS-D11`） |
| **P3** | GUI | 5 | 优化验证 4 + aarch64 GUI 栈 1（GUI-4 / GUI-5a / GUI-5b / GUI-5c / GUI-6 均已闭环；真机显示后端已由 VideoCore mailbox 接管，余 E2E 套件 aarch64 化） |
| **P4** | 硬件适配 | 6 | USB 2 · NVMe · HPET · ACPI S3 · ACPI `_PIC(1)` / `_PRT` |
| **P5** | ABI 扩展 / 兼容性 | 9 | syscall 与 libc 缺口，底账见 [`syscall/syscall.md`](syscall/syscall.md#roadmap-p5-abi-扩展--兼容性缺口技术底账) |
| **横跨 P0–P5** | [其他 OS 设计借鉴](#其他-os-设计借鉴) | 2 | 权限收紧与事件队列 |

推进顺序：**P0 → P1 → P2 → P3 / P4 → P5**；P3 与 P4 可并行。

---

## P1 安全加固

| 项 | 剩余范围 | 底账 |
|----|----------|------|
| UBSan + KASan 后续项 | ① 栈插桩（需 Linux 式早期文件排除清单——当前去插桩 TU 是 `kernel/Makefile` 里逐文件硬编码规则：运行时 4 条 + `KERNEL_KASAN=1` 下 `uaccess.c` / `pmm_arch.c` 2 条，尚非可维护的排除清单机制）② 全局插桩 / 全局红 zone（需 `.init_array.1` 扫描；当前 `-mllvm -asan-globals=0` 直接关闭）③ aarch64 接入（UBSan 运行时架构中立，但两个 knob 门禁在 x86_64 profile） | [`build/build.md`](build/build.md#插桩剩余项roadmap-p1-待办) |

## P2 aarch64 适配

底账：[`arch.md`](arch.md#aarch64-能力齐平剩余缺口roadmap-p2-的技术底账) · [`driver/driver.md`](driver/driver.md#aarch64-usb--hid--显示接入2026-11-28)

### 能力齐平：对标 x86_64 的剩余缺口

| 任务 | 剩余范围 | 前置 |
|------|----------|------|
| [aarch64 网络栈后续](#aarch64-网络栈接入) | **剩余**：QEMU 端口转发（默认 `127.0.0.1:2222 -> :22`）下的 aarch64 自动化 SSH 登录验收（实机 Dropbear SSH 已在 RPi5 与 Q8B 验证通过） | 复用现有 VFS、用户态、定时器、GIC 和 virtio-mmio |
| PCIe 总线二期 | **剩余**：带非 1:1 `dma-ranges` 窗口的通用 PCIe 端点硬件真机取证（Q8B 仅 TC956x、RPi5 仅板载 RP1）。底账见 [`arch.md`](arch.md#缺口-1pcie-总线二期与设备生态) | PCIe 一期 ✅ |
| E2E 套件 aarch64 化 | `test-qemu` 的 **27 个 x86-only 套件**仍待按需逐套件解禁；aarch64 侧已有 `test-aarch64 MODE=<...>`（**共 21 种 MODE**）+ `test-aarch64-pcie` + `SUITE=aarch64-*` **17 项**（含 `aarch64-systest`）+ `test-contract`。**剩余**：按需迁移其余 x86-only E2E 套件（如 `terminal-present` 等） | 无硬前置 |

### aarch64 网络栈接入

首期 QEMU `virt` 网络栈与双真机（RPi5 `rp1-eth` MSI-X、Dragon Q8B `tc956x` Poll）IRQ/DMA 取证已完成（闭环记录见 [`changelog.md`](changelog.md#2026-12-05)）。

| 后续项 | 剩余范围与验收 |
|--------|----------------|
| aarch64 SSH 登录验证 | Dropbear 已随两架构镜像装盘（`config/rootfs.mk` 的 `/bin/dropbear`）并由 `config/inittab.aarch64` 的 `sshd:once` 自启，`mk/components/dropbear.mk` 支持 aarch64；实机 Dropbear SSH 已在 RPi5 与 Dragon Q8B 验证通过；**剩余**为 QEMU 端口转发（默认 `127.0.0.1:2222 -> :22`）下的自动化登录验收 |

### 真机阻断：树莓派 5 & Radxa Dragon Q8B

两块真机的早期内核路径与 USB 根盘启动均已打通（RPi5 与 Dragon Q8B 均已引导至 `init` → BusyBox ash；Q8B 另已通过 ACPI `MCFG` → PCIe ECAM 的 `lspci` 验收）。

| 问题 | 类别 | 状态 / 剩余解法 | 底账 |
|------|------|-----------------|------|
| **GICv2 Group 0 / NS Group 1 交接取证** | 条件阻断 | ✅ 软件侧已就绪（PMR 写后读回审计已在代码中）；**仍待** TF-A Group 1 实测 + 实机 IRQ 覆盖（CNTP 每核 / 定向 SGI / **物理 SError 注入**）——**仅余 RPi5 侧**（PL011 RX→TTY 已由 RPi5 取得真机证据，2026-11-28，MSI-X 路径，**不属** TF-A Group 1 交接）；**Q8B 实为 GICv3（`intids=992`）不适用本项**，其 CNTP 每核 / 跨核 shootdown / `dynamic_smp_probe` 已于 2026-12-12 取得真机证据 | [`arch.md`](arch.md#aarch64-serror-与-gicv2-phase-22026-11-21) · [RP1 IRQ](testing/aarch64-rp1-irq.md) |

**平台能力上限（非阻断）**：PA 上限 40-bit / 1 TiB（未实现 `PARange` 动态探测——全树无 `ID_AA64MMFR0` 读取，IPS 为编译期硬编码）；identity map 默认 [0x0, 0x80000000)，启动块 ≥ 0x80000000 时扩到 [0x0, 0xC0000000)。详见 [`arch.md`](arch.md#平台能力上限非阻断选型需知)。

## P2 子系统与跨架构治理（代码去重与抽象校准）

前五轮治理扫描识别的 **44 项**原子任务（`DUP-1..18`、`ABS-S1..16`、`ABS-D1..10` 及第四轮信号投递收尾）已全部闭环（详见 [`changelog.md`](changelog.md) 与文末「近期闭环索引」）。

### 第六轮扫描：多线程、libc 并发原语与 ospkg 压缩栈（`a00492d`，2026-12-17，5 项）

本轮基于 `d6376ff..a00492d` 新增的单进程多线程内核/libc 栈、`fcntl` 记录锁与 `ospkg` zstd/lz4 压缩链路扫描，拆分为 **5 项**可独立验收的原子任务（已跳过 `roadmap.md` 末尾已单独建档的 AArch64 跨核 IPI quiesce 与流式 ELF 加载）：

#### 1. 同类对象间的冗余与重复代码（`DUP-19` ~ `DUP-21`）

| 编号 | 优先级 | 现状与位置 | 拆分方案 | 独立验收标准 |
|------|--------|-----------|----------|--------------|
| **`DUP-19`** | **高** | `libc/` 内三处各自复制了完全相同的三态（`0/1/2`）futex 互斥锁加解锁循环：`libc/pthread/mutex.c`（33–40、66–71 行）、`libc/stdio/stdio_file.c`（74–91 行 `stdio_futex_lock`/`unlock`）与 `libc/stdlib/malloc.c`（60–77 行 `malloc_lock_acquire`/`release`） | 抽离内部共享头文件 `libc/include/pthread/futex_lock.h`（提供 `static inline` 的 `__libc_futex_lock(int *)` / `__libc_futex_unlock(int *)`），由 `mutex.c`、`stdio_file.c` 与 `malloc.c` 统一复用 | 三处源码不再各自实现三态 futex 状态机；双架构 `libc` 构建与 `systest` 多线程套件（`test_thread`）全绿 |
| **`DUP-20`** | **中** | 双架构用户线程准备与丢弃路径（`kernel/arch/x86_64/sched/thread.c:37-56, 77-92` 与 `kernel/arch/aarch64/sched/thread.c:59-89, 116-133`）重复实现相同的用户指针边界与 16 字节栈对齐校验（`entry`/`stack_top`/`tls_base`/`clear_child_tid`）以及 `fpu_area_alloc()` + `mm_get()` / `kfree(fpu_save)` + `mm_put()` 生命周期管理；同时 x86 `arch_thread_pick_cpu()`（16–28 行）与 `arch_fork_pick_cpu()`（`x86_64/sched/fork.c:574-587`）重复同一套全核 `cpumask_alloc` + `sched_pick_cpu_mask` 逻辑 | 将共享的 `parent->addr_limit` 参数校验、`fpu_area_alloc()` 与 `mm_get()`/`mm_put()`、`kfree(fpu_save)` 上提至中立 `kernel/sched/thread.c`（`sched_thread_task_prepare`/`discard`），双架构仅保留寄存器帧、TLS 与 `aarch64_user_task` 初始化；x86 侧收敛 `arch_thread_pick_cpu()` 与 `arch_fork_pick_cpu()` 的全核选核逻辑 | 双架构 `sched/thread.c` 不再重复参数校验与 `fpu_save`/`mm` 引用管理；双架构编译、宿主测试与 `systest` `test_thread` 全绿 |
| **`DUP-21`** | **低** | `tools/ospkg_compress.c`（108–169、255–321 行）与 `user/ospkg/ospkg_pkg.c`（297–336、480–509 行）各自维护 zstd/lz4 魔数常量与流式解压循环（帧结束、尾随字节与截断错误判定） | 抽离共享的压缩魔数头文件与可复用流式解压核心（供宿主工具 `tools/ospkg_compress.c` 与目标端 `user/ospkg/ospkg_pkg.c` 共编） | 宿主压缩工具与目标端 `ospkg` 共用同一份魔数与流式解压状态机；宿主 `ospkg` 单测与双架构 `ospkg-e2e` 全绿 |

#### 2. 硬件架构中立抽象过浅 / 抽象泄露（`ABS-S17`）

| 编号 | 优先级 | 现状与位置 | 拆分方案 | 独立验收标准 |
|------|--------|-----------|----------|--------------|
| **`ABS-S17`** | **高** | 中立文件 `libc/pthread/thread.c` 内嵌 4 处 `#if defined(__x86_64__)` / `#elif defined(__aarch64__)` 条件编译与内联汇编（17–20 行 `OS01_ARCH_SET_FS/GET_FS`、39–60 行 `install_main_tls()`、79–83 行 `__libc_tcb_current()` 的 `movq %%fs:0` / `mrs tpidr_el0`、149–168 行 `__pthread_entry_stub()` 裸汇编入口），破坏 `libc/include/libc_arch/` 既有的架构隔离边界 | 新增 `libc/include/libc_arch/tls.h`（分派至 `libc_arch/{x86_64,aarch64}/tls.h`）封装 `libc_arch_tls_get()` / `libc_arch_tls_set()`，并将 `__pthread_entry_stub` 迁至 `libc/arch/{x86_64,aarch64}/` 独立汇编或架构头文件 | `grep -rn "__x86_64__\|__aarch64__" libc/pthread/` 返回 0 命中；双架构 `libc` 构建与 `systest` `test_thread` / `test_tls` 全绿 |

#### 3. 硬件架构中立抽象过深 / 冗余封装（`ABS-D11`）

| 编号 | 优先级 | 现状与位置 | 拆分方案 | 独立验收标准 |
|------|--------|-----------|----------|--------------|
| **`ABS-D11`** | **中** | `libc/include/libc_arch/atomic.h` 连同 `libc_arch/x86_64/atomic.h`（32 行）与 `libc_arch/aarch64/atomic.h`（59 行）仅为 3 个 32 位原语（`libc_atomic_xchg32` / `cas32` / `store32_release`）维护三文件架构分派层与手写汇编；但 `x86_64/atomic.h:29` 本身已直接调 `__atomic_store_n`，且同批 `libc/pthread/{mutex,cond,thread,once,key}.c` 与 `libc/stdio/stdio_file.c` 已全面采用 Clang 标准 `__atomic_*` 内建原语，导致两套原子 API 混用 | 结合 `DUP-19` 将 3 个原语统一替换为中立的 Clang `__atomic_exchange_n` / `__atomic_compare_exchange_n` / `__atomic_store_n`（ARMv8.0-A 目标下 Clang 默认生成等价 `ldaxr`/`stlxr` 且不依赖 LSE），删除 `libc/include/libc_arch/{x86_64,aarch64}/atomic.h` 冗余分派层 | `libc/` 统一使用 `__atomic_*` 风格，删除 `libc_arch/*/atomic.h`；确认 aarch64 目标反汇编无 LSE 指令且双架构 `test_thread` 全绿 |

**第六轮建议推进批次**：
1. **libc 线程与并发层收敛（强关联，可同 PR 合入）**：`ABS-D11` + `DUP-19` + `ABS-S17`（清退手写原子分派层 → 收口三处 futex 锁 → 抽离 `libc_arch/tls.h` 彻底净化 `libc/pthread/`）。
2. **内核线程创建去重**：`DUP-20`（独立内核改动，双架构 `test_thread` 验收）。
3. **ospkg 解压共享**：`DUP-21`（低优先级，可在下次扩展压缩格式或包结构时顺带合入）。

## P3 GUI

底账：[`gui/gui.md`](gui/gui.md#p3-gui-后续规划中)

| 项 | 剩余范围 | 依赖 |
|----|----------|------|
| 帧耗时与呈现能力 | **仍缺跨分辨率帧耗时分布统计与统一帧时序子系统**——现有计时均为诊断级（内核 present 统计、`GFX_TEST_PRESENT_AB`、terminal `[term-present]`、Tetris `elapsed_ns`），全树无 frame-timing 符号 | — |
| 内存池与资源生命周期 | 原生池已随 GUI-4 改为**每平台 1 MiB 匿名 mmap**（`GUI_NATIVE_POOL_BYTES`），不再是每进程静态 BSS 数组；但**资源生命周期管理仍缺**（`.gfont` 按需加载已带 LRU 与引用计数，图片解码器、layer/surface 对象仍无）；反复创建/销毁、低内存、池耗尽测试均未做 | — |
| libc / 可选能力 | ① `lseek` 归位到 `libc/include/unistd.h`（声明仍在 `libc/include/sys/stat.h`）② pthread 后端（现仅非递归 mutex）③ 图片解码库（FreeType / ThorVG 等）随 LVGL 移除后全树无 vendored 源码，若要支持需重新引入并逐项审计 | — |
| 构建与版本维护 | **「归档成员 == 当前对象清单」无断言目标**；`libk.a` 直接 `ar rcs` 不删包——删源码后旧成员残留（`libc.a` / `libm.a` 已修） | — |
| aarch64 GUI 栈 | 显示驱动（Bochs Display PCIe + RPi5 VideoCore mailbox，`setres -l` 真机已取证）已就绪；**仍缺**：`gfx`/`gui`/`gui-desktop` E2E 套件仍是 x86-only | 显示驱动 ✅ |

## P4 硬件适配

底账：[`driver/driver.md`](driver/driver.md#roadmap-p4-硬件适配待办技术底账)

| 项 | 剩余范围 | 借鉴 |
|----|----------|------|
| 真机启动 (USB) | x86_64 侧仍需制作实机可引导 USB 盘，验证 UEFI + bootloader + xHCI 实机自举路径，并采集控制器 BDF、固件版本、外设 `VID:PID`、协商速度、拓扑与热拔插日志。代码路径与 QEMU 验收已闭环（`SUITE=usb-boot` 6/6 + `SUITE=usb-hid`）；**aarch64 侧已先行闭环**（RPi5 真机 USB 根盘） | Tilck |
| USB 大容量存储覆盖 | 现仅 **BOT**（协议 0x50）、**512 字节逻辑块**、**32 位 LBA**；**无 UAS**、**无 4Kn**、**无 >2 TiB**、**无热插拔重探测**（`xhci_msc_probe_controller()` 仅 init 调用一次），**无用户态挂载入口**（无 `mount` syscall） | Linux usb-storage |
| NVMe 驱动 | PCIe NVMe 1.4+ 控制器，Admin/IO 队列对与 Doorbell 机制，替代 AHCI 成为高性能块设备（`kernel/` 下无任何 nvme 代码） | Linux nvme / HelenOS |
| HPET clocksource | 真实硬件跨平台高精度定时器源（全树无 hpet 实现） | — |
| ACPI 电源管理（休眠） | **FADT 仅取 offset 64 的 PM1a 块**、**MADT entry 全量解析**，**DSDT/AML 未解析**；**S5 关机已闭环**。**剩余 S3 睡眠/唤醒**（SLP_TYP 选择、进入与唤醒路径、真机验证） | — |
| ACPI `_PIC(1)` 与 DSDT `_PRT` 中断路由 | 当前无 AML 解释器，x86_64 `x86_pci_route_gsi()` 优先信任固件写入 `0x3C` 的 `int_line`，未分配时回退 Q35 公式（`16 + ((slot + pin - 1) & 3)`），未切换 `\_PIC(1)` APIC 模式且 `arch_irq_register_gsi()` 不支持共享 GSI。**剩余**：接入轻量 AML 解释器（如 uACPI / LAI）→ 切 ACPI 模式并执行 `\_PIC(1)` → 按桥拓扑求值 `_PRT` / `LNKx._CRS` → 同步 IOAPIC 触发极性与共享 GSI 链，以覆盖真机 UEFI 与多级 PCIe 桥 | Linux ACPI PCI IRQ / uACPI |

## P5 ABI 扩展/兼容性

底账：[`syscall/syscall.md`](syscall/syscall.md#roadmap-p5-abi-扩展--兼容性缺口技术底账) · [`libc/libc.md`](libc/libc.md#5-已知限制) · [`signal/signal.md`](signal/signal.md#信号侧缺口汇总roadmap-p5) · [`fs/filesystem.md`](fs/filesystem.md#procfs-缺口roadmap-p5)

依赖链：`ELF loader ✅ → 动态链接器 T1/T2/T3/T4 ✅（双架构）→ Alpine apk/musl`；`futex ✅ → clone → pthread`；`socket ✅ → AF_UNIX`；`mbedTLS ✅（仅入库为 `libmbedtls.a`；`ospkg` 已直接使用其 SHA-256 做包校验，但未接入 BusyBox）→ HTTPS`；`ospkg ✅（原生包管理客户端，2026-12-10）→ 自有包生态`。

| 项 | 剩余范围 |
|----|----------|
| 动态链接器 | **剩余**：① dlopen/dlsym ② GNU hash（库侧严格拒绝）③ `.so` 内 TLS ④ lazy PLT（当前 eager）⑤ 解释器 ABI 裁决——GNU-note 主镜像 + PT_INTERP 维持 exec 两入口 `-ENOEXEC`，打开前须先裁决「解释器任务级 ABI 分流」 |
| rt_sigaction | 现代信号语义（SA_RESTART / si_value / 实时信号）——**载体已有**（`sys_native_signal` 存取 `sa_flags`/`sa_mask`/`sa_restorer`，trap 侧合入 `sa_mask`，libc `sigaction()` 是真实入口），**但三项语义 0/3**：内核仍无原生 `SYS_sigaction`，兼容层只转发到 `SYS_signal`，`SA_RESTART` 全树零消费、无 `si_value`、无实时信号（`NSIG 32`） |
| clone/pthread | **剩余**：内核无 `SYS_clone`（Linux nr 56 直接映射到 `SYS_fork`）；libc 只声明 mutex 一族，无 `pthread_create` / 线程 / 条件变量 / 信号量 / 递归 mutex |
| FIFO 命名管道 | `S_IFIFO` 语义 + mkfifo（当前仅有 pipe 的合成 stat，无 mkfifo） |
| 作业控制（剩余） | **只剩 stop/continue 状态机 + SIGCONT 恢复 + shell 的 bg/fg/jobs**——`TASK_STOPPED` 有定义但内核无任何置位点，TTY 明确丢弃 VSUSP 字符（控制终端与前台进程组语义已具备，无需重做） |
| /proc 完善 | **剩余**：`/proc/<pid>/stat` 不存在；`status` 仍缺 signal mask 与 utime/stime；`cmdline` 完全缺失。**相邻但不属本项**：per-open 的 `/proc/<pid>/maps` 快照、`/proc/platform` 与 `/proc/boot_id`（平台/启动标识而非 per-pid 内容） |
| HTTPS/TLS | **剩余**：aarch64 网络套件不启用 HTTPS 用例（矩阵维持 11 项）；`libmbedtls.a` 仍未链接，`ospkg` 只复用其 SHA-256（不含握手） |
| AF_UNIX/socketpair | **剩余**：抽象地址、数据报（`SOCK_DGRAM`）待后续按需补齐 |
| Alpine apk/musl | musl 二进制包兼容路线——前置裁决见「动态链接器」行的解释器 ABI 裁决。**相邻但不覆盖本项**：OS01 原生包管理路线 `ospkg`（static-PIE 客户端）已闭环，但走自有索引与包格式，**不等价于** apk 仓库兼容 |

## 其他 OS 设计借鉴

| 建议优先级 | 新任务与首版范围 | 完成条件 | 设计来源 |
|---|---|---|---|
| P1 | **让用户程序主动收紧系统调用权限**。借鉴单向收紧原则，首版允许程序在打开输入后放弃后续路径打开权限；原生和兼容入口共用策略，限制随 fork/exec 继承。 | 两架构 systest 证明：已打开的 FD 仍可读，`open` 和 `openat` 均被拒绝，子进程和替换后的程序维持限制，再次调用也无法恢复权限。兼容入口在支持它的 profile 上覆盖。 | OpenBSD 允许进程逐步放弃一组操作。[pledge(2)](https://man.openbsd.org/pledge.2) |
| P5 | **为用户态事件循环提供持久订阅**。在现有 poll 就绪判定上试做 BSD 风格的事件队列，首版只接管道可读和单调时钟定时器，供终端或桌面循环一次等待两类事件。 | systest 覆盖先写后订阅、先订阅后写、定时器到期和删除订阅；关闭管道再复用同一 FD 编号时，新管道不得收到旧订阅的通知。**前置**：`poll` SMP 竞态修复与 `MODE=systest` PR/nightly CI 门禁已于 2026-12-10 闭环。 | BSD kqueue 的注册、就绪检查与批量取回机制。[kqueue(2)](https://man.openbsd.org/kqueue.2) |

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
  - **验证/框架**：`kernel/selftest/test_aarch64_user_migration.c` 只由既有已坏的 `MODE=user-runtime USER_RUNTIME_CASE=migration` 变体编译，需手工确认链接后再修该变体。
  - **高核数覆盖**：spec §3.5.3 的 128 核 sched 选核 / IPI 目标遍历 / TLB shootdown 单测未单独存在（65 核已覆盖多字路径，`cpumask` 有 128 核用例）。x86 `dynamic-smp` 无 bit64 握手行（靠 online/ipi_ready/scheduler_ok + 末核证据覆盖）。AArch64 GICv3 16/65 未进 CI，建议加 nightly job。
  - **测试夹具**：host mock 用固定 128 槽 arena 而非 spec 的动态分配（fail-closed，65/128 已覆盖）。
  - **KASAN/构建**：KASAN leg 会在共享 `build/x86_64-clang` 留下 ASAN 对象，其后非 KASAN 套件链接失败，需 `make clean` 或隔离 build root（栈保护 guard 已固定为 `-mstack-protector-guard=global`，见 [`build/build.md`](build/build.md) 的 `san-ubsan` / `san-kasan` 段）。
  - **代码 minor**：`gic_send_sgi_mask` GICv2 分支合成 `1u<<cpu` 而非 banked target byte；`gic_irq_config` v3 把 legacy `uint8_t targets` 当逻辑 CPU。
  - **其它**：`user/monitor/collect.h` 保留 `MONITOR_MAX_CPU=8` 与 1024 字节 `/proc/stat` 读取上限，65 核下 monitor 读不全；`test_aarch64_sched_tick` / `test_aarch64_user_migration` 的 256 槽诊断 arena 对 >256 核拓扑无界。

- **跨架构治理收尾 minor（不影响行为）**：
  - `kernel/sched/balance.c` 内两个静态 helper（`aarch64_rq_ready_locked` / `pull_aarch64_user_task`）仍带 `aarch64_` 前缀。
  - `kernel/arch/aarch64/cpu/user_task.c` 943 行，未进一步压到 600 行以内。

- **Craton 改名暂缓（2026-11-17 用户决定）**：
  - README + boot logo 已改（`13c379be`）并验收；**GitHub repo 名与其余 OS01 字符串（2026-11-17 实测 5159 处 / 926 文件：docs 317、kernel 207、hosttests 154、qemutests 99、user 42、libc 23）明确暂缓**，含 `OS01_*` 构建标识符族（`OS01_PROFILE_FILE` / `OS01_SYSTEST` / `OS01_SELFTEST` 等）、include 路径 `<os01/compiler_rt.h>`、LICENSE/README/AGENTS.md 标题行。机械但广面的替换，宜与 repo 重命名同批做。
  - aarch64 boot logo 字标区缝隙透出灰色 (152,152,152) 底层小字（2026-11-08 起既有，疑为固件/早期控制台文字残留，logo 不做整带清除）：可作日后清理项（画字标前清带）。


## 近期闭环索引（2026-12-15）

完整「做了什么 / 关键结论 / 验证」见 [`changelog.md`](changelog.md)；此处只列条目名。窗口外的更早条目同样可在 changelog 中查到。

| 闭环项 | 日期 | 详情 |
|--------|------|------|
| **子系统与跨架构治理 DUP-18：`user/wm` 复用 `libgui` 内嵌 16x24 光标资产与完整 ASCII 字形**（移除 `wm_render.c` 私有 `ascii_glyph_8x8()` 与硬编码 12x16 光标数组，从 `<gui/gui_resource.h>` 导出零控件依赖 `gui_cursor_icon_get()` / `gui_builtin_ascii_glyph()`；`test_wm_compositor` / `test_gui_input_lvgl` / `test_desktop_audit` / `test_cursor_icon.py` 与双架构 `make user` 全绿） | 12-15 | [changelog](changelog.md#2026-12-15) |
| **子系统与跨架构治理 DUP-17：`terminal_key.c` 复用 `<gui/gui_input_ps2.h>` 共享 PS/2 Set 1 键码转换与修饰键判定**（删除私有 `sc1_normal`/`sc1_shifted` 与 `is_pure_modifier_scancode()`，零 `libgui` 链接依赖；`test_gui_input_decode` / `test_terminal_wm` / `test_desktop_audit` 与双架构 `make user` 全绿） | 12-15 | [changelog](changelog.md#2026-12-15) |
| **子系统与跨架构治理 ABS-D10：`fb_copy_rgb32()` / `fb_zero_rgb32()` 上提为单一中立实现 `kernel/driver/fb_copy.c`**（撤销双架构 `fb_copy.c` 与 `kernel/include/arch/x86_64/fb_copy.h`；双架构 `validate-kernel` 与 `fb_copy` 宿主回归全绿） | 12-15 | [changelog](changelog.md#2026-12-15) |
| **子系统与跨架构治理 ABS-D9 + ABS-S15 + ABS-S16：内核显示后端解耦（`fb_state` 去 BGA 桥接、翻页入 `fb_backend_ops`、双架构 BGA 探测提交收敛）**（`fb_state.c` 零引用 `bga`，`gfx.c` 零引用 `bga`/`bochs_dispi`，`arch/x86_64/driver/bga.c` 移除非 x86 桩；双架构 `validate-kernel` 与全量 `test-host` 全绿） | 12-15 | [changelog](changelog.md#2026-12-15) |
| **子系统与跨架构治理 DUP-16：终端直写与 WM 渲染器共用 `terminal_damage` 损坏矩形与光标脏区模块**（抽离 `user/terminal/terminal_damage.{c,h}`，消除直写终端 `terminal_render.c` 桥接矩形合并死循环分叉；`test_terminal_render` / `test_terminal_wm` / `test_terminal_display` / `test_terminal_core` 全绿） | 12-15 | [changelog](changelog.md#2026-12-15) |
| **子系统与跨架构治理 DUP-13 + ABS-S11 收尾：aarch64 信号投递入口并入 `arch_do_signal_delivery()` 强契约**（删除 `arch/thread.h` 中 aarch64 内联空桩与 `aarch64_do_signal_delivery()` 专名，aarch64 `NULL`/非 `EL0t` 帧复用 `signal_clear_ignored()` 使 `tty.c` 双架构行为一致；双架构 ELF 强符号审计 + 生产 TU 宿主测试 `test_aarch64_signal_delivery` 全绿） | 12-15 | [changelog](changelog.md#2026-12-15) |

## Single-Process Multithreading Follow-ups

- **AArch64 Cross-Core IPI Remote `mm` / TLB Quiesce**: Replace the v1 same-core `allowed_cpus` pinning for `PF_THREAD` tasks on AArch64 with an IPI-based remote `mm` and TLB quiesce barrier so threads within one process can execute concurrently across multiple AArch64 cores.
- **Additional POSIX Synchronization Primitives**: Implement `pthread_rwlock_*`, `pthread_barrier_*`, and `pthread_atfork` on top of the exact-address futex and TCB infrastructure.

## AArch64 ELF Loader Follow-up

- **Streaming / Demand-Paged ELF Loading (Align with x86_64)**: Replace `aarch64_exec_read_elf()`'s whole-file buffer pre-read (currently `kmalloc` up to 1 MiB and 2 MiB PMM pages above 1 MiB) with streaming `elf64_ehdr_t` / `elf64_phdr_t` reads and per-`PT_LOAD` page mapping/demand-fault loading like `kernel/arch/x86_64/fs/elf.c`, eliminating the contiguous multi-megabyte kernel buffer allocation and `AARCH64_SPAWN_ELF_MAX_BYTES` ceiling.
