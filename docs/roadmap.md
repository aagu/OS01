# OS01 优化路线图

> **基准**：`d6376ff`（master，2026-12-15）　**日期**：2026-12-15

本文件**只列未完成 / 进行中**的规划项，且只保留**状态与指针**——每个缺口的现状、证据、文件行号与剩余范围记在专题文档里。已完成工作见 [`changelog.md`](changelog.md)，近期闭环条目另见本文件末尾的「近期闭环索引」，文档全景见 [`README.md`](README.md)。

**专题底账**（改代码前先读对应文档）：[`arch.md`](arch.md)（aarch64 能力齐平）· [`syscall/syscall.md`](syscall/syscall.md)（P5）· [`gui/gui.md`](gui/gui.md)（P3）· [`driver/driver.md`](driver/driver.md)（P4 + aarch64 USB/显示/网卡）· [`net/network.md`](net/network.md)（lwIP + 网卡驱动）· [`build/build.md`](build/build.md)（P1 插桩）· [`libc/libc.md`](libc/libc.md) · [`signal/signal.md`](signal/signal.md) · [`fs/filesystem.md`](fs/filesystem.md) · [`testing/testing-policy.md`](testing/testing-policy.md)

## 待办总览

| 优先级 | 主题 | 未完成项 | 备注 |
|-------|------|---------|------|
| **P0** | 工程与测试基础设施 | 0 | — |
| **P1** | 安全加固 | 1 | UBSan/KASan 后续 3 项（栈插桩 / 全局插桩 / aarch64 接入） |
| **P2** | aarch64 适配 | 4 | 能力齐平 3（[网络栈后续](#aarch64-网络栈接入) / PCIe 二期 / E2E 套件）· 真机阻断 1（GICv2 Group 1 交接取证——仅余 RPi5 侧；Q8B 实为 GICv3，不适用本项） |
| **P2** | 架构治理 / 扩展性 | 8 | [子系统与跨架构治理](#p2-子系统与跨架构治理代码去重与抽象校准)（前四轮 37 项已全部闭环；余第四轮收尾 1 项 + 第五轮图形与显示系统专项新增 7 项：`DUP-16..18` / `ABS-S15..16` / `ABS-D9..10`） |
| **P3** | GUI | 9 | GUI-5a/5b/5c + GUI-6 + 优化验证 4 + aarch64 GUI 栈 1（GUI-4 原生 `libgui` 已闭环；真机显示后端已由 VideoCore mailbox 接管，余 E2E 套件 aarch64 化） |
| **P4** | 硬件适配 | 6 | USB 2 · NVMe · HPET · ACPI S3 · ACPI `_PIC(1)` / `_PRT` |
| **P5** | ABI 扩展 / 兼容性 | 9 | syscall 与 libc 缺口，底账见 [`syscall/syscall.md`](syscall/syscall.md#roadmap-p5-abi-扩展--兼容性缺口技术底账)；`ospkg` 原生包管理客户端已闭环（2026-12-10），但不覆盖本表的 musl / TLS / 线程等 ABI 缺口 |
| **横跨 P0–P5** | [其他 OS 设计借鉴](#其他-os-设计借鉴) | 2 | 权限收紧与事件队列（根设备诊断快照已随 UDM-3 闭环） |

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
| [aarch64 网络栈后续](#aarch64-网络栈接入) | 首期 QEMU `virt` 与双真机（RPi5 `rp1-eth` MSI-X、Dragon Q8B `tc956x` Poll）IRQ/DMA 取证均已闭环。**剩余**：QEMU 端口转发（默认 `127.0.0.1:2222 -> :22`）下的 aarch64 自动化 SSH 登录验收（实机 Dropbear SSH 已在 RPi5 与 Q8B 验证通过） | 复用现有 VFS、用户态、定时器、GIC 和 virtio-mmio |
| PCIe 总线二期 | **软件实现、宿主/双架构编译与 QEMU `root-port`/`virtio-net-pci`（MSI-X + INTx 双模式 DHCP/TCP 数据面）E2E 实跑均已闭环（2026-12-13）**。**剩余**：带非 1:1 `dma-ranges` 窗口的通用 PCIe 端点硬件真机取证（Q8B 仅 TC956x、RPi5 仅板载 RP1）。底账见 [`arch.md`](arch.md#缺口-1pcie-总线二期与设备生态) | PCIe 一期 ✅ |
| E2E 套件 aarch64 化 | `test-qemu` 的 **27 个 x86-only 套件**仍待按需逐套件解禁；aarch64 侧已有 `test-aarch64 MODE=<...>`（**共 21 种 MODE**）+ `test-aarch64-pcie` + `SUITE=aarch64-*` **17 项**（含 `aarch64-systest`）+ `test-contract`；`poll` SMP 竞态修复与 `MODE=systest` CI 门禁已于 2026-12-10 闭环（`aarch64-checks` PR `1 2` 核 + `full-matrix-aarch64` nightly `1 2 4` 核，整包预算 `SYSTEST_TIMEOUT=300`）。**剩余**：按需迁移其余 x86-only E2E 套件（如 `terminal-present` 等） | 无硬前置 |

### aarch64 网络栈接入

首期（QEMU `virt` 上开放 `OS01_HAS_NET` 并跑通 `SUITE=network` 等价验收）已于 2026-12-05 闭环：产品内核开放网络栈与 `/proc/netstat` 唤醒归因，`make PROFILE=aarch64-clang test-aarch64-network`（`qemutests/aarch64_network_e2e.py`）覆盖单核 IRQ、单核轮询回退与双核 SMP 全链路；首期通过 virtio-mmio 接入，独立于 PCIe 二期。闭环记录见 [`changelog.md`](changelog.md#2026-12-05)。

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

四轮治理扫描（`1de664c8` / `77c1948` / `9e6fd29` / `8cd79e6`）识别的 **37 项**原子任务（`DUP-1..15`、`ABS-S1..14`、`ABS-D1..8`）已全部闭环。逐项做了什么、关键结论与验证证据见 [`changelog.md`](changelog.md)，条目名见文末「近期闭环索引」。

最近一轮（第四轮，聚焦进程管理与调度系统）的 9 项落地要点（`DUP-13` 与 `ABS-S11` 同批落地，合并为一行）：

| 任务 | 落地要点 |
|------|----------|
| `DUP-13` + `ABS-S11` | POSIX 信号出队状态机上提至中立 `kernel/sched/signal.c`（`signal_dequeue_action()`），致命信号检测中立化为 `signal_pending_fatal()`——全树零 `arch_signal_pending_fatal` 空桩，aarch64 阻塞管道 / socket / TTY 的 `-EINTR` 静默缺陷闭环 |
| `DUP-14` | 统一 `task_find_by_pid_locked()` 收敛 9 处 PID 查找；`exec` 信号重置上提至 `sched_exec_commit_prepared()` 的 `task_list_lock` 临界区（按 POSIX 保留 `SIG_IGN`） |
| `DUP-15` | 中立 `fpu_area_alloc()` 与 `sched_idle_loop()` 各一份，双架构复用 |
| `ABS-S12` | 中立谓词 `arch_task_migratable()` 取代 `balance.c` 对 `aarch64_vm_task_editing()` 的直接架构耦合 |
| `ABS-S13` | 调度层 13 处 `#ifdef AARCH64_*` 自测钩子收口至 `sched_selftest_hooks.h`（`grep -rn AARCH64_ kernel/sched/` 0 命中） |
| `ABS-S14` | 拆分 `arch/aarch64/cpu/user_task.c`（1540 → 943 行）：`sched/{fork,exec,exit}.c` + `intr/signal.c`，对齐双架构结构 |
| `ABS-D7` | x86 TSS 启动钩子下沉为 `x86_task_{init_early,boot_state,init_platform}`，移出中立 `arch/thread.h` 门面 |
| `ABS-D8` | `arch_context_run_deferred_work()` 去除弱默认、转强链接契约；`sched/{fork,exec}.h` → `sched/process.h`、`arch/{fork,exec,exit}.h` → `arch/process.h` |

**治理收尾残留（1 项，不阻塞主线）**：

| 项 | 现状 | 剩余 |
|----|------|------|
| aarch64 信号投递入口并入 `arch_do_signal_delivery()` 强契约 | `ABS-S11` 已把出队状态机与致命信号检测中立化，但 aarch64 的投递入口仍是架构专名 `aarch64_do_signal_delivery()`（`kernel/arch/aarch64/intr/signal.c`），`kernel/include/arch/thread.h` 的 aarch64 分支仍保留 `arch_do_signal_delivery()` 空桩 | 让 aarch64 提供同名强实现并删除空桩，使 `kernel/tty/tty.c` 的 `arch_do_signal_delivery(NULL)` 清理路径双架构一致——x86_64 已用 `signal_clear_ignored()` 清理被忽略的挂起信号，aarch64 目前为空操作 |

另有两处不影响行为的收敛项未单列：`kernel/sched/balance.c` 内两个静态局部 helper 仍带 `aarch64_` 前缀；`kernel/arch/aarch64/cpu/user_task.c` 943 行未进一步压到 600 行以内。

### 第五轮专项：图形与显示系统（`d6376ff`，2026-12-15，7 项）

本轮聚焦内核显示子系统（`kernel/driver/{fb_state,gfx,bga,vc_mbox_fb}.c`、`kernel/arch/*/driver/{bga,fb_copy}.c`）与用户态图形栈（`libgfx` / `libgui` / `libwm` / `user/wm` / `user/terminal`），拆分为 **7 项**可独立验收的原子任务：

#### 1. 同类对象间的冗余与重复代码（`DUP-16` ~ `DUP-18`）

| 编号 | 优先级 | 现状与位置 | 拆分方案 | 独立验收标准 |
|------|--------|-----------|----------|--------------|
| **`DUP-16`** | **高** | `user/terminal/terminal_render.c`（105–145 行）与 `user/terminal/terminal_wm_render.c`（70–105 行）重复实现损坏矩形合并、排序与光标脏区更新（`try_merge_into()`、`add_damage_span()` vs `add_damage_to_slot()`、`sort_damage()` vs `sort_slot_damage()`），且已出现缺陷分叉：`terminal_wm_render.c` 已修复桥接矩形反复合并死循环，而直写模式 `terminal_render.c` 仍残留未修复路径 | 抽离共享 `user/terminal/terminal_damage.c`（提供 `term_damage_add()`、`term_damage_sort()`、`term_damage_mark_full()` 与统一光标脏区辅助），让直写 FB 渲染器与 WM 窗口渲染器共用唯一实现 | 两份渲染器不再保留私有 `try_merge_into()` / 合并排序逻辑；宿主单测覆盖桥接矩形合并用例，直写模式与 WM 模式均无死循环且输出一致 |
| **`DUP-17`** | **中** | `user/terminal/terminal_key.c`（7–55 行）与 `libgui/src/input_ps2.c` 重复维护 PS/2 Set 1 扫描码到 ASCII 映射表及纯修饰键判定（`sc1_normal[0x3A]`、`sc1_shifted[0x3A]`、`is_pure_modifier_scancode()`，注释直接标明 *"Matches libgui/src/input_ps2.c"*），而 `user/wm/wm_main.c` 已直接复用 `<gui/gui_input_ps2.h>` | 从 `libgui/include/gui/gui_input_ps2.h` 导出轻量的 Set 1 键码转换与修饰键判定接口（或拆出零 `libgui` 控件依赖的共享 PS/2 键码辅助），由 `terminal_key.c` 直接复用 | `terminal_key.c` 删除私有 `sc1_normal` / `sc1_shifted` 表；宿主键盘与 `test_terminal_wm` 单测全绿，终端按键映射无回退 |
| **`DUP-18`** | **中** | `user/wm/wm_render.c`（20–160 行）内嵌私有残缺 8x8 ASCII 位图字体（`ascii_glyph_8x8()`，仅 68 个字符）与硬编码 12x16 箭头光标（`draw_cursor()`），与 `libgui/src/font_builtin.c` 及 `libgui/src/cursor_icon.c`（`tools/gen_cursor_icon.py` 生成的 16x24 ARGB 黄金光标）形成两套视觉资产与渲染路径 | 将生成的光标位图资产与基础等宽 ASCII 位图字形抽离为轻量共享静态资产模块（零控件树依赖），供 `libgui` 与 `user/wm` 共用 | `user/wm/wm_render.c` 移除手工维护的 `ascii_glyph_8x8()` 与硬编码 12x16 光标数组；WM 合成器与桌面共享统一光标与完整 ASCII 标题栏字符，`test_wm_compositor` 与 `SUITE=wm` 通过 |

#### 2. 硬件架构中立抽象过浅 / 抽象泄露（`ABS-S15` ~ `ABS-S16`）

| 编号 | 优先级 | 现状与位置 | 拆分方案 | 独立验收标准 |
|------|--------|-----------|----------|--------------|
| **`ABS-S15`** | **高** | 架构中立的 `kernel/driver/gfx.c`（45、175、178、998、1118 行）直接 `#include <driver/bga.h>` 并硬编码调用 `bochs_dispi_can_pageflip()` / `bochs_dispi_set_y_offset()`，同时在 `OS01_HOST_TEST` 下维护 4 个 `weak` 占位桩（47–75 行）；硬件翻页能力未进入 `struct fb_backend_ops`，非 BGA 后端（RPi5 `vc_mbox_fb.c` 及未来 KMS/VirtIO-GPU）无法通过统一后端接口支持翻页 | 在 `kernel/include/driver/fb_backend.h` 的 `struct fb_backend_ops` 扩展可选回调 `can_pageflip` 与 `set_scanout_y_offset`，经 `fb_state.c` 暴露中立入口 `fb_backend_can_pageflip()` / `fb_backend_set_y_offset()`，由 `kernel/driver/bga.c` 实现并从 `gfx.c` 移除 BGA 直接依赖 | `kernel/driver/gfx.c` 零引用 `<driver/bga.h>` 与 `bochs_dispi_*`；双架构编译、宿主翻页测试及 QEMU 图形启动回归全绿 |
| **`ABS-S16`** | **中** | 双架构 BGA 探测（`kernel/arch/x86_64/driver/bga.c:285-384` 与 `kernel/arch/aarch64/driver/bga.c:125-235`）各自重复编排 VRAM 容量校验、`fb_transition_begin()`、后端注册、`printk_fb_shadow_prepare()` 与 `bochs_dispi_register()`；且 `arch/x86_64/driver/bga.c:26-70` 仍在 x86 目录下保留 `#if !defined(__x86_64__) \|\| defined(OS01_HOST_TEST_NON_X86)` 非 x86 桩分支 | 将 BGA 探测后的公共提交与注册序列收敛到中立 `kernel/driver/bga.c`，双架构 `bga.c` 仅保留传输层（Port I/O vs MMIO BAR2）与 VRAM 映射策略；将非 x86 宿主测试桩迁出生产 `arch/x86_64/driver/bga.c` | 双架构 `bga.c` 不再重复编排 `printk_fb_shadow_prepare()` / `bochs_dispi_register()` 且 `arch/x86_64/driver/bga.c` 无非 x86 桩分支；x86_64 与 aarch64 宿主及 QEMU BGA 探测测试全绿 |

#### 3. 硬件架构中立抽象过深 / 冗余过渡层（`ABS-D9` ~ `ABS-D10`）

| 编号 | 优先级 | 现状与位置 | 拆分方案 | 独立验收标准 |
|------|--------|-----------|----------|--------------|
| **`ABS-D9`** | **高** | `kernel/driver/fb_state.c`（110–168、276–290 行）在已落地中立 `struct fb_backend_ops` / `fb_install_backend_ops()`（`vc_mbox_fb.c:487` 已采用）后，仍保留整套旧 BGA 兼容桥接层：弱符号 `bga_filter_modes()` / `bga_apply_mode()`、`legacy_bga_*`、`s_legacy_bga_ops` 与 `fb_install_backend(const bga_caps_t *, ...)`，仅服务于双架构 `bga.c` 两处旧调用 | 在 `kernel/driver/bga.c` 直接定义并导出 `bga_fb_backend_ops`，将双架构 `bga.c` 迁移至 `fb_install_backend_ops()`，删除 `fb_state.c` 中的 `<driver/bga.h>` 依赖、弱符号与 `legacy_bga_*` / `fb_install_backend()` 兼容壳 | `kernel/driver/fb_state.c` 零引用 `bga`，全部显示后端统一走 `fb_install_backend_ops()`；双架构编译与 `fb_state` / `bga` 宿主测试全绿 |
| **`ABS-D10`** | **中** | `fb_copy_rgb32()` / `fb_zero_rgb32()` 强制经架构分派门面（`kernel/include/arch/fb_copy.h` + `kernel/include/arch/x86_64/fb_copy.h` + 22 行透传壳 `kernel/arch/x86_64/driver/fb_copy.c` + `kernel/arch/aarch64/driver/fb_copy.c`），但双架构实际代码是逐行一致的可移植 64/32 位 `volatile` 宽写循环、零架构指令，形成「三文件一逻辑」的过度分层与跨架构重复 | 将可移植 `fb_copy_rgb32()` / `fb_zero_rgb32()` 上提至单一架构中立实现 `kernel/driver/fb_copy.c`，撤销双架构 `fb_copy.c` 与 `kernel/include/arch/x86_64/fb_copy.h` 私有内联头（未来若单架构需专用指令再引入显式 arch hook） | 仓库内仅保留一份 `fb_copy_rgb32()` / `fb_zero_rgb32()` 实现；x86_64 与 aarch64 构建无缺失/重复符号，宿主 `fb_copy` 回归测试全绿 |

**第五轮建议推进批次**：
1. **缺陷修复优先**：先做 `DUP-16`（消除直写终端残留的损坏矩形死循环分叉）。
2. **内核显示后端解耦（强关联，可同 PR 或连批合入）**：`ABS-D9` → `ABS-S15` → `ABS-S16`（先清掉 `fb_state.c` 旧 BGA 桥接层，再把翻页收进 `fb_backend_ops` 并收敛双架构 BGA 探测）。
3. **轻量化去重与减层**：`ABS-D10`、`DUP-17`、`DUP-18`（相互独立，可并行按需合入）。

## P3 GUI

底账：[`gui/gui.md`](gui/gui.md#p3-gui-后续规划中)

| 项 | 剩余范围 | 依赖 |
|----|----------|------|
| GUI-5a 命名 `AF_UNIX` + `SO_PEERCRED` | 拆自 GUI-5 阶段 1，基于 `master` 已落地的匿名 `socketpair`/`unix_pair_t`（`c430fb0`）增量补齐：命名路径 `socket(AF_UNIX)`/`bind`/`listen`/`accept`/`connect`/`getsockname`/`getpeername`、`SYS_unlink` 回退清理、监听者关闭排空 `accept_q`、`SO_PEERCRED` 凭证、`MSG_DONTWAIT`/`MSG_NOSIGNAL`、`SOCK_CLOEXEC` 校验与 Linux `SYS_socketpair` 兼容映射（同步承接 P5 `AF_UNIX` 命名地址余项）。**独立验收**：扩展 `test_unix_socket` 与 `test_syscall_dispatch` 宿主测试、双架构无网卡离线 QEMU E2E（含 `SIGKILL` 断开与重连）及 `test-libc-api-audit` 全绿。规格见 [`2026-12-13-gui-5a-af-unix-ipc-design.md`](superpowers/specs/2026-12-13-gui-5a-af-unix-ipc-design.md)，计划见 [`2026-12-13-gui-5a-af-unix-ipc.md`](superpowers/plans/2026-12-13-gui-5a-af-unix-ipc.md) | 匿名 `AF_UNIX` `socketpair` ✅ |
| GUI-5b 图形旁路收紧 + 窗口协议与客户端库（`libwm`） ✅ | 已落地：内核 `/dev/gfx0` 合成器独占租约（`GFX_ACQUIRE_EX` + `GFX_ACQUIRE_FLAG_COMPOSITOR`）与 `/dev/fb` 只读 `mmap`/`FBIOSURRENDER`/`FBIOSET_MODE` 旁路收紧（保留崩溃回退 `terminal.elf`/console）；零控件依赖的独立客户端库 `libwm.a`/`libwm.so`（`wm_proto` 线协议 + 服务端 `SO_PEERCRED` 校验与即时 `shm_unlink` 双缓冲）；`libgui` 新增 `GUI_MODE_WINDOWED` 与 `GUI_INPUT_WINDOWED`。规格见 [`2026-12-13-gui-5b-wm-protocol-libwm-design.md`](superpowers/specs/2026-12-13-gui-5b-wm-protocol-libwm-design.md)，计划见 [`2026-12-13-gui-5b-wm-protocol-libwm.md`](superpowers/plans/2026-12-13-gui-5b-wm-protocol-libwm.md) | GUI-5a ✅；`MAP_SHARED`/`shm_open` ✅ |
| GUI-5c Window Server + 合成器 ✅ | 已落地：可信 `user/wm`（`poll` 复用 `AF_UNIX` + `/dev/keyboard` + `/dev/mouse`）、Z-order 窗口栈与服务端装饰（SSD）、移动/缩放、指针/键盘 grab（含 `Ctrl+Alt+Esc` 逃生）、不透明遮挡裁剪与 `GFX_PRESENT_RECTS` 批提交、客户端 `SIGKILL` 经 `POLLHUP` 原子回收；接入 `user/wm_demo`（原生 `libwm`）、`user/wm_gui_app`（`libgui` 窗口化）与 `user/desktop --windowed`；宿主单测 `test_wm_compositor` 与 SMP=1/2 QEMU E2E `SUITE=wm` 闭环验证。规格见 [`2026-12-13-gui-5c-window-server-design.md`](superpowers/specs/2026-12-13-gui-5c-window-server-design.md)，计划见 [`2026-12-13-gui-5c-window-server.md`](superpowers/plans/2026-12-13-gui-5c-window-server.md) | GUI-5b ✅ |
| GUI-6 terminal 窗口化 ✅ | 已落地：保留 PTY/VT100 核心（`term_core_t` + alt-screen）与内嵌 PSF2 字体，新增 `libwm` 窗口化后端（`--windowed` / `--socket` / `WM_SOCKET`，SHM 双缓冲增量脏矩形提交，零 `/dev/fb`/`/dev/gfx0`/`/dev/keyboard`/`/dev/tty` 旁路）；以 `ptsname_r()` 取代 `/dev/pts0` 硬编码支持多终端实例；窗口缩放同步 `TIOCSWINSZ` + `SIGWINCH`；焦点隔离键入、`Ctrl-C` 前台进程组信号、alt-screen 与 SSD 关闭隔离（`WM_EVT_CLOSE` 仅关闭当前终端）；完整保留全屏回退模式。宿主单测 `test_terminal_wm` 与 SMP=1/2 QEMU E2E `SUITE=terminal-wm` 闭环验证。规格见 [`2026-12-14-gui-6-terminal-windowed-design.md`](superpowers/specs/2026-12-14-gui-6-terminal-windowed-design.md)，计划见 [`2026-12-14-gui-6-terminal-windowed.md`](superpowers/plans/2026-12-14-gui-6-terminal-windowed.md) | GUI-5c ✅ |
| 帧耗时与呈现能力 | **仍缺跨分辨率帧耗时分布统计与统一帧时序子系统**——现有计时均为诊断级（内核 present 统计、`GFX_TEST_PRESENT_AB`、terminal `[term-present]`、Tetris `elapsed_ns`），全树无 frame-timing 符号 | — |
| 内存池与资源生命周期 | 原生池已随 GUI-4 改为**每平台 1 MiB 匿名 mmap**（`GUI_NATIVE_POOL_BYTES`），不再是每进程静态 BSS 数组；但**资源生命周期管理仍缺**（`.gfont` 按需加载已带 LRU 与引用计数，图片解码器、layer/surface 对象仍无）；反复创建/销毁、低内存、池耗尽测试均未做 | — |
| libc / 可选能力 | ① `lseek` 归位到 `libc/include/unistd.h`（声明仍在 `libc/include/sys/stat.h`）② pthread 后端（现仅非递归 mutex）③ 图片解码库（FreeType / ThorVG 等）随 LVGL 移除后全树无 vendored 源码，若要支持需重新引入并逐项审计 | — |
| 构建与版本维护 | **「归档成员 == 当前对象清单」无断言目标**；`libk.a` 直接 `ar rcs` 不删包——删源码后旧成员残留（`libc.a` / `libm.a` 已修） | — |
| aarch64 GUI 栈 | 显示驱动（Bochs Display PCIe + RPi5 VideoCore mailbox，`setres -l` 真机已取证）已就绪；**仍缺**：`gfx`/`gui`/`gui-desktop` E2E 套件仍是 x86-only | 显示驱动 ✅ |

顺序：**GUI-5a** → **GUI-5b** → **GUI-5c** → **GUI-6**；GUI-5 拆为三个可独立合入与验收的阶段，不与首版单进程桌面捆绑。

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
| AF_UNIX/socketpair | **剩余**：命名地址、`SOCK_CLOEXEC`（校验）与 Linux 兼容表映射由 P3 **GUI-5a** 增量承接；抽象地址、数据报（`SOCK_DGRAM`）、辅助消息（`SCM_RIGHTS` 等）待后续按需补齐 |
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
  - **KASAN/构建**：KASAN leg 会在共享 `build/x86_64-clang` 留下 ASAN 对象，其后非 KASAN 套件链接失败，需 `make clean` 或隔离 build root；全用户态 KASAN `sched_unblock_blocked` #GP 的既有债已于 2026-11-30 根因闭环并修复——根因不是链表写坏，而是 KASan 构建把栈保护 guard 切成 linux-gnu 三元组的 TLS guard（`%fs:0x28`），内核态无 FS base，修复为 `-mstack-protector-guard=global`（见 [`build/build.md`](build/build.md) 的 `san-ubsan` / `san-kasan` 段与定位报告）。
  - **代码 minor**：`gic_send_sgi_mask` GICv2 分支合成 `1u<<cpu` 而非 banked target byte；`gic_irq_config` v3 把 legacy `uint8_t targets` 当逻辑 CPU。
  - **其它**：`user/monitor/collect.h` 保留 `MONITOR_MAX_CPU=8` 与 1024 字节 `/proc/stat` 读取上限，65 核下 monitor 读不全；`test_aarch64_sched_tick` / `test_aarch64_user_migration` 的 256 槽诊断 arena 对 >256 核拓扑无界。

- **Craton 改名暂缓（2026-11-17 用户决定）**：
  - README + boot logo 已改（`13c379be`）并验收；**GitHub repo 名与其余 OS01 字符串（2026-11-17 实测 5159 处 / 926 文件：docs 317、kernel 207、hosttests 154、qemutests 99、user 42、libc 23）明确暂缓**，含 `OS01_*` 构建标识符族（`OS01_PROFILE_FILE` / `OS01_SYSTEST` / `OS01_SELFTEST` 等）、include 路径 `<os01/compiler_rt.h>`、LICENSE/README/AGENTS.md 标题行。机械但广面的替换，宜与 repo 重命名同批做。
  - aarch64 boot logo 字标区缝隙透出灰色 (152,152,152) 底层小字（2026-11-08 起既有，疑为固件/早期控制台文字残留，logo 不做整带清除）：可作日后清理项（画字标前清带）。


## 近期闭环索引（2026-12-12 ~ 2026-12-13）

完整「做了什么 / 关键结论 / 验证」见 [`changelog.md`](changelog.md)；此处只列条目名。窗口外的更早条目同样可在 changelog 中查到。

| 闭环项 | 日期 | 详情 |
|--------|------|------|
| **子系统与跨架构治理 DUP-13 + ABS-S11：信号出队状态机上提中立层 + 致命信号检测中立化**（`signal_dequeue_action()` 收敛双架构 POSIX 信号出队与默认动作分发；`signal_pending_fatal()` 取代 `arch_signal_pending_fatal()`，全树零 aarch64 空桩，aarch64 阻塞管道 / socket / TTY 的 `-EINTR` 静默缺陷闭环） | 12-13 | [changelog](changelog.md#2026-12-13) |
| **子系统与跨架构治理 DUP-14：全局进程链表 PID 查找统一 + `exec` 信号重置上提**（`task_find_by_pid_locked()` 收敛 9 处手写 PID 查找；`signal_reset_exec()` 移入 `sched_exec_commit_prepared()` 的 `task_list_lock` 临界区并按 POSIX 保留 `SIG_IGN`） | 12-13 | [changelog](changelog.md#2026-12-13) |
| **子系统与跨架构治理 DUP-15：双架构 FPU 保存区分配与 idle 停机主循环统一**（中立 `fpu_area_alloc()` 与 `sched_idle_loop()` 各一份，双架构复用） | 12-13 | [changelog](changelog.md#2026-12-13) |
| **子系统与跨架构治理 ABS-S12：负载均衡器去 `aarch64_vm_task_editing()` 直接架构耦合**（新增中立谓词 `arch_task_migratable()`） | 12-13 | [changelog](changelog.md#2026-12-13) |
| **子系统与跨架构治理 ABS-S13：调度层 13 处 `#ifdef AARCH64_*` 自测钩子收口至 `sched_selftest_hooks.h`**（`grep -rn AARCH64_ kernel/sched/` 0 命中） | 12-13 | [changelog](changelog.md#2026-12-13) |
| **子系统与跨架构治理 ABS-S14：拆分 aarch64 巨石文件 `user_task.c`**（1540 → 943 行，拆出 `sched/{fork,exec,exit}.c` 与 `intr/signal.c`） | 12-13 | [changelog](changelog.md#2026-12-13) |
| **子系统与跨架构治理 ABS-D7：x86 TSS 启动钩子下沉出中立 `arch/thread.h`**（`x86_task_{init_early,boot_state,init_platform}`） | 12-13 | [changelog](changelog.md#2026-12-13) |
| **子系统与跨架构治理 ABS-D8：消除 `core.c` 弱符号 `arch_context_run_deferred_work()` + 收敛进程生命周期碎片头**（`sched/process.h` / `arch/process.h`） | 12-13 | [changelog](changelog.md#2026-12-13) |
| **GUI-4 原生 `libgui` 与字体资源（去 LVGL 化）**（一次性移除 LVGL 依赖、submodule 与 `config/lv_conf.h`，切换原生 C11 控件 / 布局 / 渲染 / 输入引擎；内嵌 5 档 A8 ASCII 字体与 16×16 图标；`.gfont` v1 按需加载 + LRU 缓存 + 引用计数 + 回退链） | 12-13 | [changelog](changelog.md#2026-12-13) · [gui](gui/gui.md) |
| **BusyBox HTTPS 端到端验收（x86_64）**（冻结 BusyBox 内建 TLS 路线；`SUITE=network` 新增 `wget_https`，guest 经 `10.0.2.2:18443` 下载已知 payload，host fixture 记录本轮 TLS 请求） | 12-13 | [changelog](changelog.md#2026-12-13) |
| **AF_UNIX 匿名流式 socketpair 首版**（`SYS_socketpair = 89` + `FD_UNIX_SOCKET` 双向有界环；`socket()` 对非 `AF_INET` 在就绪检查前返回 `EAFNOSUPPORT`） | 12-13 | [changelog](changelog.md#2026-12-13) |
| **aarch64 `MODE=el0-selftest` 回归修复**（`SYS_wait4` 拆为独立号 88 以恢复 `SYS_waitpid` 严格 3 参语义；`aarch64_user_waitpid` / `exec_retire` 调度竞态修复） | 12-13 | [changelog](changelog.md#2026-12-13) |
| **`test_aarch64_geni_console` 宿主用例红灯闭环**（GENI SPCR iface ID 恢复，`9e6fd298`；复跑 `total=8 passed=8 failed=0`、75/75 断言全过，`test-host` 恢复全绿） | 12-12 | [changelog](changelog.md#2026-12-12) |
| **子系统与跨架构治理 DUP-9：双架构 CPU 特性缓存 / 熵降级状态机与 `file.c`/`poll.c` FD 分发收敛**（新增中立 `kernel/arch/cpu_features.c` 与 `kernel/arch/random.c` 收敛原子缓存与 STRONG×4/WEAK×4/NONE 降级状态机；`file.h` 引入 `struct file_ops` 消除 `file.c`/`poll.c` 集中式 `switch (f->type)` 扇出；双架构 `systest`、`test-host` 全绿） | 12-13 | [changelog](changelog.md#2026-12-13) |
| **子系统与跨架构治理 ABS-S10：devfs 延迟发布注册表与 `main.c` 解耦**（`devfs_register_publisher()` / `devfs_publish_deferred()` 在 `fs_boot_prepare()` 自动刷出 `pci_devfs` / `usb_devfs` / `fan`，`kernel/core/main.c` 零硬编码 `*_devfs_register_all()` 调用；`test-aarch64-pcie` 与双架构 `systest` 全绿） | 12-13 | [changelog](changelog.md#2026-12-13) |
| **子系统与跨架构治理 ABS-S8 + DUP-11：AArch64 PCI MSI 独立域分发与 GICv2 SPI 生命周期 / MSI-X 表空解绑共享**（新增 `pci_msi.c` 以强 getter 有序表（`gicv3_its` → `gicv2m` → `bcm2712_mip`）唯一实现 `arch_pci_msi_domain()`，失配/NULL 回退 GICv2m，`gicv2m_msi.c` 退回纯后端；`gic_spi_msi.c` 收敛 GICv2m 与 BCM2712 MIP 逐行重复的 SPI bind/unbind（v2m 钉目标位 `0x01`，MIP 传 BSP 目标位）；`pci_msi_table.c` 三后端共用 `aarch64_msi_unmap_table_noop()`，MIP 删弱 mapper 声明改直调） | 12-13 | [changelog](changelog.md#2026-12-13) |
| **子系统与跨架构治理 ABS-S9：净化 `arch/thermal.h` 的 x86 MSR 泄漏并上提 `timekeeping_epoch_to_datetime()`** | 12-13 | [changelog](changelog.md#2026-12-13) |
| **子系统与跨架构治理 ABS-S7：`e1000.c` 迁至中立 `kernel/driver/` 并复用 `pci_map_bar_mmio()` / `arch_irq_register_gsi()`** | 12-13 | [changelog](changelog.md#2026-12-13) · [net](net/network.md) |
| **RPi5 真机取证（`rp1-eth` MSI-X + 8 MiB DMA SHA256 / UDM `/proc/devices` / VideoCore `setres -l` / `ospkg` 热更新）** | 12-13 | [changelog](changelog.md#2026-12-13) · [driver](driver/driver.md#rpi5-板载千兆网卡cadence-gem--macb2026-12-09) |
| **PCIe 总线二期（Type 1 桥 INTx swizzle / 祖先 BME / `dma-ranges` / Modern `virtio-pci` & `virtio-net-pci` + QEMU MSI-X & INTx 数据面 E2E）** | 12-13 | [changelog](changelog.md#2026-12-13) · [arch](arch.md#缺口-1pcie-总线二期与设备生态) |
| **子系统与跨架构治理 DUP-10：aarch64 日志格式化并回中立 `log/log.c`**（删除 `arch/aarch64/runtime/{log_impl,memcpy,strcmp}.c` 历史副本（与 `-lk` 冗余），`kernel/log/log.c` 迁入 `NEUTRAL_KERNEL_C_SOURCES`；统一 `%lx`/SMP 行级锁/`g_log_level`；修复 `Pos.lock` BSS 零值=已锁导致 aarch64 FB 路径首调挂死的潜伏缺陷；Q8B 取证的 `%04u` 原样打印异常随之消除） | 12-12 | [changelog](changelog.md#2026-12-12) |
| **子系统与跨架构治理 ABS-D6：拍平 RTC 双层透传封装**（删除 `kernel/driver/rtc.c` 弱默认 + 判空转发与空壳 `<arch/rtc.h>`，双架构 `rtc_cmos.c` / `platform/rtc.c` 直接实现 `<driver/rtc.h>` 的 `rtc_read/write_datetime` 强契约；头文件四层收敛两层；x86 补 NULL 守卫） | 12-12 | [changelog](changelog.md#2026-12-12) |
| **子系统与跨架构治理 ABS-D5：删除 PCI 旧 MSI-X 双轨抽象层**（删除 `pci/core.c` 150 行零调用者的 `pci_msix_{find_table,prepare,unmask,enable}` 与双架构 `arch_pci_msix_{map,unmap}` / `arch_pci_msi_address` 弱/强钩子（含中立层硬编码 LAPIC 地址的弱默认），全树收敛至唯一 `arch_pci_msi_domain()` 抽象；宿主 mock 并入 `pci_msi_domain_ops`，GICv2m 宿主用例改 `aarch64_v2m_query()`） | 12-12 | [changelog](changelog.md#2026-12-12) |
| **子系统与跨架构治理 DUP-12：清理 `e1000.c` 零调用者的旧单实例 lwIP/启动双轨代码**（删除 7 个零外部调用者的旧过渡 API 与全局单例及仅服务旧路径的实例字段，仅保留单一 `net_device` + `pci_driver` 路径；为 `ABS-S7` 中立化迁移解障） | 12-12 | [changelog](changelog.md#2026-12-12) |
| **子系统与跨架构治理 DUP-5：VirtIO-net 协议层与传输层解耦**（架构中立核心 `kernel/driver/virtio_net_core.c` + `kernel/include/driver/virtio_net_core.h` + `kernel/include/bus/virtio/vring.h`；PCI Legacy `kernel/arch/x86_64/driver/virtio-net.c` 与 virtio-mmio `kernel/driver/virtio_net_mmio.c` 只留传输附着，差异经 `struct virtio_net_profile` 表达；新增宿主用例 `test_virtio_net_mmio` 与场景 `net.virtio.mmio_core`） | 12-12 | [changelog](changelog.md#2026-12-12) · [net](net/network.md#网卡驱动面现状2026-12-11-复核) |
| **Dragon Q8B 真机取证（UDM `/proc/devices` + TC956x 网卡 DMA + xHCI / USB 根盘 / HID）**（TF 卡与 U 盘两轮启动；8 MiB 往返 sha256 一致；`irq_mode=poll` 属设计内；收方向 50 ms 轮询节奏限制已定位） | 12-12 | [changelog](changelog.md#2026-12-12) · [driver](driver/driver.md#dragon-q8b-pcie-网卡tc956x--qps6152026-12-11) |
