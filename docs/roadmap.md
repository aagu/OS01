# OS01 优化路线图

> **基准**：`ea6f4c2`（master，2026-12-17）　**日期**：2026-12-17

本文件**只列未完成 / 进行中**的规划项，且只保留**状态与指针**——每个缺口的现状、证据、文件行号与剩余范围记在专题文档里。已完成工作见 [`changelog.md`](changelog.md)，近期闭环条目另见本文件末尾的「近期闭环索引」，文档全景见 [`README.md`](README.md)。

**专题底账**（改代码前先读对应文档）：[`arch.md`](arch.md)（aarch64 能力齐平）· [`syscall/syscall.md`](syscall/syscall.md)（P5）· [`gui/gui.md`](gui/gui.md)（P3）· [`driver/driver.md`](driver/driver.md)（P4 + aarch64 USB/显示/网卡）· [`net/network.md`](net/network.md)（lwIP + 网卡驱动）· [`build/build.md`](build/build.md)（P1 插桩）· [`libc/libc.md`](libc/libc.md) · [`signal/signal.md`](signal/signal.md) · [`fs/filesystem.md`](fs/filesystem.md) · [`testing/testing-policy.md`](testing/testing-policy.md)

## 待办总览

| 优先级 | 主题 | 未完成项 | 备注 |
|-------|------|---------|------|
| **P0** | 工程与测试基础设施 | 0 | — |
| **P1** | 安全加固 | 1 | UBSan/KASan 后续 3 项（栈插桩 / 全局插桩 / aarch64 接入） |
| **P2** | aarch64 适配 | 4 | 能力齐平 3（[网络栈后续](#aarch64-网络栈接入) / PCIe 二期 / E2E 套件）· 真机阻断 1（GICv2 Group 1 交接取证——仅余 RPi5 侧；Q8B 实为 GICv3，不适用本项） |
| **P2** | 架构治理 / 扩展性 | 1 | [子系统与跨架构治理](#p2-子系统与跨架构治理代码去重与抽象校准)（前五轮 44 项及第六轮 4 项 `ABS-D11` / `DUP-19` / `ABS-S17` / `DUP-20` 已闭环；第六轮余 1 项：`DUP-21`） |
| **P3** | GUI | 5 | 优化验证 4 + aarch64 GUI 栈 1（GUI-4 / GUI-5a / GUI-5b / GUI-5c / GUI-6 均已闭环；真机显示后端已由 VideoCore mailbox 接管，余 E2E 套件 aarch64 化） |
| **P4** | 硬件适配 | 6 | USB 2 · NVMe · HPET · ACPI S3 · ACPI `_PIC(1)` / `_PRT` |
| **P5** | ABI 扩展 / 兼容性 | 9 | syscall 与 libc 缺口，底账见 [`syscall/syscall.md`](syscall/syscall.md#roadmap-p5-abi-扩展--兼容性缺口技术底账) |
| **主线 A（方向三）** | [可验证双架构参考内核](#主线-a可验证双架构参考内核方向三) | 5 | `VER-1` ~ `VER-5`（AArch64 跨核 IPI quiesce / 崩溃一致性 / 锁序与确定性并发 / UDM+DUP-21 收尾 / 实机 Bring-up 手册） |
| **主线 B（方向四）** | [垂直整合极简图形工作台](#主线-b垂直整合极简图形工作台方向四) | 4 | `WB-1` ~ `WB-4`（事件驱动合成器 / 原生开发者工作台闭环 / 网络透明 `wm_proto` / `libgui` 资源与帧时序收口） |
| **横跨 P0–P5** | [其他 OS 设计借鉴](#其他-os-设计借鉴) | 2 | 权限收紧与事件队列（其中事件队列与 `WB-1` 联动） |

推进顺序：聚焦 **主线 A（可验证双架构参考内核）** 与 **主线 B（垂直整合极简图形工作台）** 双轨并进；原有 P1–P5 遗留项按需服务于两条主线，不盲目扩张通用 Linux 兼容清单。

---

## 长期差异化主线与任务拆解（2026-12-17 确立）

OS01 已具备双架构实机运行、SMP 多线程、动态链接、SSH、`ospkg`、自研合成器 `user/wm`、`tcc` 与 `dte` 等完备基座。为避免个人项目陷入无止境的“低配版 Linux 兼容清单”，后续聚焦**两条可长期维持且互为支撑的差异化主线**：

- **范围守门原则**：① **拒绝非必要大依赖**——不为了移植重型通用桌面/GNU 套件引入庞大兼容层；② **新机制必带自动化门禁**——内核与 IPC 改动同步固化 hosttest 或双架构 QEMU E2E 回归；③ **小步独立交付**——每项任务控制在 1–2 周可合并粒度，保持 `master` 随时可实机启动。

### 主线 A：可验证双架构参考内核（方向三）

目标：打造开源界稀缺的“纯 C 现代代码 + 真双架构实机运行 + 确定性高可测”内核工程范本。

| 编号 | 优先级 | 任务与范围 | 前置 / 关联 | 独立验收标准 |
|------|--------|-----------|------------|--------------|
| **`VER-1`** | **高** | **AArch64 跨核 IPI 远程 `mm` / TLB Quiesce**：替换当前 `PF_THREAD` 在 AArch64 下的同核 `allowed_cpus` 绑定，实现基于跨核 IPI 的 `aarch64_user_mm_quiesce` 与远程 TLB 同步，解除双架构多线程并发语义的最后一块不对称 | 已有 GICv2/GICv3 IPI 与 `vm_edit_lock` | 移除 `PF_THREAD` 同核限制后，AArch64 `SMP=2/4` 下多线程 `mmap`/`munmap`/`exec`/`exit` 压测与 `aarch64-systest` 连续多轮 0 失败 |
| **`VER-2`** | **高** | **文件系统掉电崩溃一致性测试框架（Crash Consistency）**：在 hosttest 块设备模拟层新增写入点故障注入与重放校验器，覆盖 `ext2`（含 `ext2_free_batch_t`、`bcache_write_sectors()`、`unlink`/`rename`/`truncate`），定位并修复任意扇区断电后的元数据不一致（必要时引入轻量写序 barrier） | 已有 `hosttests/cases/test_bcache.c` 与 `ext2` 批量化改动 | 宿主测试可在数秒内穷举/采样关键元数据写点断电，断言重挂后目录树、位图与孤儿 inode 一致，纳入 `test-host` 门禁 |
| **`VER-3`** | **中** | **轻量级锁序检查器（mini-lockdep）与确定性并发测试**：在调试构建 / hosttest 为 `spinlock`/`mutex` 增加锁类依赖有向图检测与可控调度点注入，覆盖 `bcache`/VFS/`futex`/调度器热路径，将 SMP 死锁与丢唤醒转为可 100% 复现的单元测试 | 已有 340+ hosttests 与 `ARCH6` 锁序契约 | 构造负向用例可确定性捕获 AB-BA 锁序反转；正向回归覆盖 `bcache` / `unix_socket` / `futex` 热路径全绿且非调试构建零开销 |
| **`VER-4`** | **中** | **Serial/TTY 驱动模型 Phase 2 接线与 `DUP-21` 收尾**：将已完成的一期 `uart_ops`/`uart_port`/`serial_core.c` 与中立 `uart_{ns16550,pl011,geni}.c` 接入双架构生产启动路径，并完成第六轮最后 1 项治理 `DUP-21`（`ospkg` 宿主与目标端共享压缩魔数与流式解压核心） | UDM Phase 1 ✅ · 第六轮余 `DUP-21` | 双架构串口路径统一经 `serial_core` 分发且 QEMU/实机控制台无回归；`tools/ospkg_compress.c` 与 `user/ospkg/ospkg_pkg.c` 共用解压状态机，`ospkg-e2e` 全绿 |
| **`VER-5`** | **中** | **现代双架构实机 Bring-up 架构手册与驱动接入模板**：沉淀 RPi 5（BCM2712/RP1/MIP/VideoCore mailbox）、Dragon Q8B（SC8280XP/ACPI/GICv3 ITS/SPMI/SDHCI-MSM）与 `x86_64` 的共性硬件抽象文档与极简驱动接入范例 | 已有三平台实机取证与 `docs/driver/` | 输出可独立阅读的双架构实机 Bring-up 指南与标准驱动接入清单，并纳入 `docs/README.md` 索引 |

### 主线 B：垂直整合极简图形工作台（方向四）

目标：不追逐 X11/Wayland/浏览器生态，围绕自研 `user/wm` + `libwm` + `libgui` + `terminal` + `dte` + `tcc` 打造低延迟、架构纯净的极简开发者工作台。

| 编号 | 优先级 | 任务与范围 | 前置 / 关联 | 独立验收标准 |
|------|--------|-----------|------------|--------------|
| **`WB-1`** | **高** | **事件驱动合成器与唤醒原语（消除 20ms 轮询）**：基于已落地的 `SCM_RIGHTS` + `memfd_create`/`F_SEAL_SHRINK` 零拷贝底座，引入轻量内核事件唤醒原语（`eventfd`/`signalfd` 或首版 `kqueue` 定时器+FD 订阅），替换 `user/wm/wm_main.c:349` 固定的 `poll_timeout = 20`，实现空闲零唤醒与低延迟合成 | 关联「其他 OS 设计借鉴」事件队列 | `user/wm` 空闲时 `poll()` 阻塞无 20ms 空转；鼠标/键盘/客户端 surface 提交延迟显著降低；`SUITE=wm` / `SUITE=terminal-wm` 双架构 SMP=1/2 全绿 |
| **`WB-2`** | **中** | **原生开发者工作台闭环（`terminal` + `dte` + `tcc` + `monitor`）**：依托已落地的真彩窗口化终端、`/bin/dte` 与 `/bin/tcc`，补齐跨窗口文本剪贴板 IPC、将 `user/monitor` 接入 `libwm`/`libgui` 窗口化面板，并解禁 aarch64 `wm`/`terminal-wm` E2E 套件 | `terminal` SGR/RGB ✅ · `dte` ✅ · `tcc` ✅ | 在 `user/wm` 下可多窗口并行完成 `dte` 编辑 → 剪贴板粘贴 → `tcc` 编译运行 → `monitor` 实时观测；`wm`/`terminal-wm` 在 x86_64 与 aarch64 均通过 E2E |
| **`WB-3`** | **中** | **`wm_proto` 网络透明传输（v2）**：将 `libwm` 与 `user/wm` 的传输层抽象为支持本地 `AF_UNIX` 与 TCP/SSH 隧道转发（无共享内存通道自动回退为脏矩形 `lz4` 压缩增量帧），支持在主力机远程低延迟操作 RPi 5 / Dragon Q8B 上的原生 GUI 窗口 | 已有 `libwm`、`thirdpart/lz4`、Dropbear SSH | 本地 `AF_UNIX` 零拷贝路径保持零退化；经 TCP/SSH 转发可远程渲染并交互操作 `terminal` / `monitor` 窗口，配套 host/QEMU 协议回归全绿 |
| **`WB-4`** | **低** | **`libgui` 资源生命周期、帧时序与归档审计收口**：补齐统一帧耗时统计、surface/layer 显式引用计数与反复创建销毁/低内存/池耗尽回归测试，并修复 `libk.a` 删源码残留与补齐归档成员一致性断言（收口原 P3 优化验证项） | 对应原 P3 优化验证遗留项 | 新增 `libgui` 生命周期/池耗尽 hosttest 全绿；`libk.a` 与 `libc.a` 均通过「归档成员 == 当前对象清单」构建审计 |

### 推荐三阶段推进节奏

1. **阶段一（近期收敛）**：`VER-1`（AArch64 跨核 IPI quiesce）与 `WB-1`（消除 `user/wm` 20ms 轮询）——先消除双架构并发与合成器主循环的最后两处明显妥协。
2. **阶段二（建立硬核壁垒）**：`VER-2`（`ext2`/`bcache` 崩溃一致性测试框架）→ `VER-3`（mini-lockdep 与确定性并发测试）→ `VER-4`（UDM Phase 2 + `DUP-21`）。
3. **阶段三（工作台惊艳闭环与沉淀）**：`WB-2`（多窗口开发者工作台 + aarch64 WM E2E）→ `WB-3`（网络透明 `wm_proto`）→ `VER-5` / `WB-4`（实机 Bring-up 手册与 `libgui` 收口）。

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

### 第六轮扫描：多线程、libc 并发原语与 ospkg 压缩栈（`ea6f4c2`，2026-12-17，余 1 项）

本轮基于 `d6376ff..a00492d` 新增的单进程多线程内核/libc 栈、`fcntl` 记录锁与 `ospkg` zstd/lz4 压缩链路扫描，共拆分 5 项原子任务；其中 `ABS-D11` / `DUP-19` / `ABS-S17`（libc 线程与并发层收敛）与 `DUP-20`（内核用户线程 prepare/discard 上提中立层 + x86 选核去重，`d585965`）均已闭环，剩余 **1 项**低优先级任务待推进：

| 编号 | 优先级 | 现状与位置 | 拆分方案 | 独立验收标准 |
|------|--------|-----------|----------|--------------|
| **`DUP-21`** | **低** | `tools/ospkg_compress.c`（108–169、255–321 行）与 `user/ospkg/ospkg_pkg.c`（297–336、480–509 行）各自维护 zstd/lz4 魔数常量与流式解压循环（帧结束、尾随字节与截断错误判定） | 抽离共享的压缩魔数头文件与可复用流式解压核心（供宿主工具 `tools/ospkg_compress.c` 与目标端 `user/ospkg/ospkg_pkg.c` 共编） | 宿主压缩工具与目标端 `ospkg` 共用同一份魔数与流式解压状态机；宿主 `ospkg` 单测与双架构 `ospkg-e2e` 全绿 |

## P3 GUI

底账：[`gui/gui.md`](gui/gui.md#p3-gui-后续规划中)

| 项 | 剩余范围 | 依赖 |
|----|----------|------|
| 帧耗时与呈现能力 | **仍缺跨分辨率帧耗时分布统计与统一帧时序子系统**——现有计时均为诊断级（内核 present 统计、`GFX_TEST_PRESENT_AB`、terminal `[term-present]`、Tetris `elapsed_ns`），全树无 frame-timing 符号 | — |
| 内存池与资源生命周期 | 原生池已随 GUI-4 改为**每平台 1 MiB 匿名 mmap**（`GUI_NATIVE_POOL_BYTES`），不再是每进程静态 BSS 数组；但**资源生命周期管理仍缺**（`.gfont` 按需加载已带 LRU 与引用计数，图片解码器、layer/surface 对象仍无）；反复创建/销毁、低内存、池耗尽测试均未做 | — |
| libc / 可选能力 | ① `lseek` 归位到 `libc/include/unistd.h`（声明仍在 `libc/include/sys/stat.h`）② 图片解码库（FreeType / ThorVG 等）随 LVGL 移除后全树无 vendored 源码，若要支持需重新引入并逐项审计（`pthread` v1 含递归 mutex / cond / TSD 已于单进程多线程专题闭环） | — |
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

依赖链：`ELF loader ✅ → 动态链接器 T1/T2/T3/T4 ✅（双架构）→ Alpine apk/musl`；`futex ✅ → 原生 1:1 线程 + pthread v1 ✅（剩余 Linux SYS_clone 与 rwlock/barrier/atfork）`；`socket ✅ → AF_UNIX 流式 + SCM_RIGHTS + memfd_create ✅`；`mbedTLS ✅（仅入库为 `libmbedtls.a`；`ospkg` 已直接使用其 SHA-256 做包校验，但未接入 BusyBox）→ HTTPS`；`ospkg ✅（原生包管理客户端，2026-12-10）→ 自有包生态`。

| 项 | 剩余范围 |
|----|----------|
| 动态链接器 | **剩余**：① dlopen/dlsym ② GNU hash（库侧严格拒绝）③ `.so` 内 TLS ④ lazy PLT（当前 eager）⑤ 解释器 ABI 裁决——GNU-note 主镜像 + PT_INTERP 维持 exec 两入口 `-ENOEXEC`，打开前须先裁决「解释器任务级 ABI 分流」 |
| rt_sigaction | 现代信号语义（SA_RESTART / si_value / 实时信号）——**载体已有**（`sys_native_signal` 存取 `sa_flags`/`sa_mask`/`sa_restorer`，trap 侧合入 `sa_mask`，libc `sigaction()` 是真实入口），**但三项语义 0/3**：内核仍无原生 `SYS_sigaction`，兼容层只转发到 `SYS_signal`，`SA_RESTART` 全树零消费、无 `si_value`、无实时信号（`NSIG 32`） |
| clone/pthread | **原生多线程 + `pthread` v1 已闭环**（`SYS_thread_create`/`gettid`/`thread_exit`/`sched_yield`/`tgkill` + `pthread_create`/`join`/`detach`/`mutex`[NORMAL/RECURSIVE/ERRORCHECK]/`cond`/`once`/TSD）；**剩余**：Linux 兼容 `SYS_clone`（nr 56 仍映射 `SYS_fork`）、`pthread_rwlock_*` / `pthread_barrier_*` / `pthread_atfork` / POSIX 信号量，以及 AArch64 跨核 IPI `mm` quiesce |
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


## 近期闭环索引（2026-12-15 ~ 2026-12-17）

完整「做了什么 / 关键结论 / 验证」见 [`changelog.md`](changelog.md)；此处只列条目名。窗口外的更早条目同样可在 changelog 中查到。

| 闭环项 | 日期 | 详情 |
|--------|------|------|
| **`user/terminal` 终端仿真与登录环境升级（SGR 16/256/RGB 色彩、粗体与反显、多参数 CSI/SGR/OSC/UTF-8、alt-screen 光标隔离、`ash -l` + `/etc/profile`）**（`ea6f4c2` / `bb6073c` / `82c09ef` / `5925821`，直写与 WM 双渲染器同步支持，配套 `test_terminal_core` 新增用例） | 12-17 | [changelog](changelog.md#2026-12-17) |
| **`user/dte` 文本编辑器移植（`craigbarnes/dte` v1.11.1 双架构 static-PIE `/bin/dte`）与 `libc` 配套修复**（`cb1ed1b` / `0de84cf` / `0cd20de` / `d4aab97`：新增 `thirdpart/dte` 子模块、`config/dte/` 含内置 POSIX 正则引擎与最小补丁、`mk/components/dte.mk`；`libc/stdio/vsprintf.c` 补齐 C99 `%j`/`%t` 长度修饰符，`libc/include/signal.h` 修正 `sigaction.sa_mask` 类型） | 12-17 | [changelog](changelog.md#2026-12-17) |
| **AArch64 流式 ELF 加载与 `mm/cow` 精确末次释放修复**（`c9b37ba`：用按页流式读取与按段映射替代 `aarch64_exec_read_elf()` 整文件预读，消除 `AARCH64_SPAWN_ELF_MAX_BYTES` 上限；`3a9e24f`：`mm/cow` 精确上报 last-free 状态以消除 aarch64 `user-runtime` SMP TOCTOU） | 12-17 | [changelog](changelog.md#2026-12-17) |
| **子系统与跨架构治理 DUP-20：内核用户线程 prepare/discard 上提中立层 + x86 选核去重**（`d585965`：将双架构重复的参数校验与 `fpu_save`/`mm` 生命周期上提至 `kernel/sched/thread.c`，收敛 x86 选核辅助） | 12-17 | [changelog](changelog.md#2026-12-17) |
| **子系统与跨架构治理 ABS-D11 + DUP-19 + ABS-S17：`libc` 线程与并发层收敛（清退手写原子分派层、收口三处 futex 锁、抽离 `libc_arch/tls.h` 与独立线程入口汇编）**（`09e9891` / `9508c5d`） | 12-17 | [changelog](changelog.md#2026-12-17) |
| **底层稳定性与构建修复集**（`6ebbb25` x86_64 `head.S` 进入 C 前清零 `.bss`、`e78e88b` `kallsyms` 修复未初始化 `symbol_entry`、`35938a4` `tools/mkdisk` 调整 `debugfs -R` 选项顺序兼容非 glibc 宿主、`14327dd` `sqlite3` 按需拉取前置依赖、`eb9f223` `systest` 对齐 aarch64 栈 ASLR 槽粒度） | 12-17 | [changelog](changelog.md#2026-12-17) |
| **`ext2` / `bcache` / `libc` `FILE*` I/O 性能优化**（`4566503` / `0c523bb`：非标准 `FILE*` 惰性 4 KiB 写缓冲、`bcache` 扩容至 8 MiB / 16384 扇区 + 32 KiB 顺序预读 + `bcache_write_sectors()` 批量写、`ext2_free_batch_t` 批量释放块与整块对齐覆写跳过多余读） | 12-16 | [changelog](changelog.md#2026-12-16) |
| **子系统与跨架构治理 DUP-18：`user/wm` 复用 `libgui` 内嵌 16x24 光标资产与完整 ASCII 字形**（移除 `wm_render.c` 私有 `ascii_glyph_8x8()` 与硬编码 12x16 光标数组，从 `<gui/gui_resource.h>` 导出零控件依赖 `gui_cursor_icon_get()` / `gui_builtin_ascii_glyph()`；`test_wm_compositor` / `test_gui_input_lvgl` / `test_desktop_audit` / `test_cursor_icon.py` 与双架构 `make user` 全绿） | 12-15 | [changelog](changelog.md#2026-12-15) |
| **子系统与跨架构治理 DUP-17：`terminal_key.c` 复用 `<gui/gui_input_ps2.h>` 共享 PS/2 Set 1 键码转换与修饰键判定**（删除私有 `sc1_normal`/`sc1_shifted` 与 `is_pure_modifier_scancode()`，零 `libgui` 链接依赖；`test_gui_input_decode` / `test_terminal_wm` / `test_desktop_audit` 与双架构 `make user` 全绿） | 12-15 | [changelog](changelog.md#2026-12-15) |
| **子系统与跨架构治理 ABS-D10：`fb_copy_rgb32()` / `fb_zero_rgb32()` 上提为单一中立实现 `kernel/driver/fb_copy.c`**（撤销双架构 `fb_copy.c` 与 `kernel/include/arch/x86_64/fb_copy.h`；双架构 `validate-kernel` 与 `fb_copy` 宿主回归全绿） | 12-15 | [changelog](changelog.md#2026-12-15) |
| **子系统与跨架构治理 ABS-D9 + ABS-S15 + ABS-S16：内核显示后端解耦（`fb_state` 去 BGA 桥接、翻页入 `fb_backend_ops`、双架构 BGA 探测提交收敛）**（`fb_state.c` 零引用 `bga`，`gfx.c` 零引用 `bga`/`bochs_dispi`，`arch/x86_64/driver/bga.c` 移除非 x86 桩；双架构 `validate-kernel` 与全量 `test-host` 全绿） | 12-15 | [changelog](changelog.md#2026-12-15) |
| **子系统与跨架构治理 DUP-16：终端直写与 WM 渲染器共用 `terminal_damage` 损坏矩形与光标脏区模块**（抽离 `user/terminal/terminal_damage.{c,h}`，消除直写终端 `terminal_render.c` 桥接矩形合并死循环分叉；`test_terminal_render` / `test_terminal_wm` / `test_terminal_display` / `test_terminal_core` 全绿） | 12-15 | [changelog](changelog.md#2026-12-15) |
| **子系统与跨架构治理 DUP-13 + ABS-S11 收尾：aarch64 信号投递入口并入 `arch_do_signal_delivery()` 强契约**（删除 `arch/thread.h` 中 aarch64 内联空桩与 `aarch64_do_signal_delivery()` 专名，aarch64 `NULL`/非 `EL0t` 帧复用 `signal_clear_ignored()` 使 `tty.c` 双架构行为一致；双架构 ELF 强符号审计 + 生产 TU 宿主测试 `test_aarch64_signal_delivery` 全绿） | 12-15 | [changelog](changelog.md#2026-12-15) |

