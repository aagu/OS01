# OS01 优化路线图

> **基准**：`22c8ca00`（master，2026-12-29）　**日期**：2026-12-29

本文件**只列未完成 / 进行中**的规划项，且只保留**状态与指针**——每个缺口的现状、证据、文件行号与剩余范围记在专题文档里。已完成工作见 [`changelog.md`](changelog.md)，近期闭环条目另见本文件末尾的「近期闭环索引」，文档全景见 [`README.md`](README.md)。

**专题底账**（改代码前先读对应文档）：[`arch.md`](arch.md)（aarch64 能力齐平）· [`syscall/syscall.md`](syscall/syscall.md)（P5）· [`gui/gui.md`](gui/gui.md)（P3）· [`gui6/GUI-6_MASTER_DESIGN.md`](gui6/GUI-6_MASTER_DESIGN.md)（GUI-6）· [`driver/driver.md`](driver/driver.md)（P4 + aarch64 USB/显示/网卡）· [`net/network.md`](net/network.md)（lwIP + 网卡驱动）· [`build/build.md`](build/build.md)（P1 插桩）· [`libc/libc.md`](libc/libc.md) · [`signal/signal.md`](signal/signal.md) · [`fs/filesystem.md`](fs/filesystem.md) · [`testing/testing-policy.md`](testing/testing-policy.md)

## 待办总览

| 优先级 | 主题 | 未完成项 | 备注 |
|-------|------|---------|------|
| **P0** | 工程与测试基础设施 | 0 | — |
| **P1** | 安全加固 | 0 | — |
| **P2** | aarch64 适配 | 2 | 能力齐平 2（PCIe 二期 / E2E 套件） |
| **P3** | GUI | 2 | 优化验证 1（可选能力：FreeType2 TTF 后端已随 FONT-2 落地，图片解码库仍缺）+ aarch64 GUI 栈 1（GUI-4/5/6、WB-4 帧时序/surface-layer 生命周期/归档审计与 `libgfx`→`libm` 契约均已闭环；余可选图片解码库与 E2E 套件 aarch64 化） |
| **P4** | 硬件适配 | 5 | USB 2 · NVMe · HPET · ACPI S3 |
| **P5** | ABI 扩展 / 兼容性 | 4 | syscall 与 libc 缺口，底账见 [`syscall/syscall.md`](syscall/syscall.md#roadmap-p5-abi-扩展--兼容性缺口技术底账) |
| **专题（GUI-6）** | [Craton Desktop Environment](#gui-6craton-desktop-environment) | 1 | 仅余 `GUI-6H` RPi 5 7" 真机回归与性能验收；`GUI-6A`–`GUI-6G`（M1–M3 与 GUI-6G）已闭环，`GUI-6H` 双架构 QEMU/Golden/PIE 已验收；Shell 03 高保真原型见 [`docs/gui6/craton/index.html`](gui6/craton/index.html) |
| **专题（DISP-1）** | [2D 显示呈现加速与双架构 SIMD 光栅化](#disp-12d-显示呈现加速与双架构-simd-光栅化) | 0 | **已闭环**：`DISP-1A`（双架构 `virtio-gpu-pci` + 脏区批量提交/翻页/硬件光标）与 `DISP-1B`（`libgfx` SSE2/NEON 双架构 SIMD 2D 光栅化）均已闭环 |
| **专题（GUI-7）** | [现代化 MD3 控件库与声明式 UI 框架](#gui-7现代化-md3-控件库与声明式-ui-框架) | 1 | `GUI-7A`（四库边界 + `libui_theme.a` + 主题广播）、`GUI-7B`（`libui.so` 声明式内核）与 `GUI-7C`（MD3 黄金控件集 + 虚拟列表 + UTF-8 TextField + `/bin/ui_gallery`）已闭环；余 `GUI-7D`（原生应用迁移与双架构 QEMU E2E；`libinput` 独立静态库已前置拆分闭环） |
| **专题（OPI6P）** | [Orange Pi 6 Plus（CIX P1 CD8160）真机硬件适配](#opi6porange-pi-6-pluscix-p1-cd8160真机硬件适配) | 4 | `OPI6P-M1`–`OPI6P-M4`（替代损坏的 Dragon Q8B，对标 RPi5 适配度：平台/DBG2/IORT/MCFG 底座 → DWC3 xHCI + TF/键鼠 → 双 RTL8126 5GbE + SSH → 温控/风扇与真机回归）；硬件采集基线见 [`2026-12-29-orangepi6plus-uefi-hardware-info.md`](superpowers/reports/2026-12-29-orangepi6plus-uefi-hardware-info.md) |
| **横跨 P0–P5** | [其他 OS 设计借鉴](#其他-os-设计借鉴) | 3 | 3 项架构借鉴（`OSREF-0` / `OSREF-2` / `OSREF-3` / `OSREF-4` 已闭环；事件队列 P5 已随 `WB-1` 闭环） |

推进顺序：下一阶段重点推进 [GUI-7：现代化 MD3 控件库与声明式 UI 框架](#gui-7现代化-md3-控件库与声明式-ui-框架)（余 `GUI-7D`）与 [DISP-1：2D 显示呈现加速与双架构 SIMD 光栅化](#disp-12d-显示呈现加速与双架构-simd-光栅化)（`DISP-1B`），并完成 [GUI-6：Craton Desktop Environment](#gui-6craton-desktop-environment) 仅余的 `GUI-6H` RPi 5 7" 真机验收；物理机硬件适配侧以 [OPI6P：Orange Pi 6 Plus（CIX P1 CD8160）真机硬件适配](#opi6porange-pi-6-pluscix-p1-cd8160真机硬件适配)（`OPI6P-M1`–`OPI6P-M4`）接替已损坏退役的 Radxa Dragon Q8B，目标对标 RPi5 同等适配度；[其他 OS 设计借鉴](#其他-os-设计借鉴) 剩余 `OSREF-1` / `OSREF-5`（② 显式内核契约）/ `OSREF-6` 及原有 P2–P5 遗留项继续按需承接，不盲目扩张通用 Linux 兼容清单。

---

## P2 aarch64 适配

底账：[`arch.md`](arch.md#aarch64-能力齐平剩余缺口roadmap-p2-的技术底账) · [`driver/driver.md`](driver/driver.md#aarch64-usb--hid--显示接入2026-11-28)

### 能力齐平：对标 x86_64 的剩余缺口

| 任务 | 剩余范围 | 前置 |
|------|----------|------|
| PCIe 总线二期 | **剩余**：带非 1:1 `dma-ranges` 窗口的通用 PCIe 端点硬件真机取证（Q8B 仅 TC956x、RPi5 仅板载 RP1）。底账见 [`arch.md`](arch.md#缺口-1pcie-总线二期与设备生态) | PCIe 一期 ✅ |
| E2E 套件 aarch64 化 | `test-qemu` 的 **19 个 x86-only 套件**仍待按需逐套件解禁；aarch64 侧已有 `test-aarch64 MODE=<...>` + `test-aarch64-pcie` + `SUITE=aarch64-*` **10 项**（含 `aarch64-wm`、`aarch64-terminal-wm`、`aarch64-systest`、`aarch64-job-control-e2e`）+ `test-contract`。**剩余**：按需迁移其余 x86-only E2E 套件（如 `terminal-present` 等） | 无硬前置 |

**平台能力上限（非阻断）**：PA 上限 40-bit / 1 TiB（未实现 `PARange` 动态探测——全树无 `ID_AA64MMFR0` 读取，IPS 为编译期硬编码）；identity map 默认 [0x0, 0x80000000)，启动块 ≥ 0x80000000 时扩到 [0x0, 0xC0000000)。详见 [`arch.md`](arch.md#平台能力上限非阻断选型需知)。

## P3 GUI

底账：[`gui/gui.md`](gui/gui.md#p3-gui-后续规划中)

| 项 | 剩余范围 | 依赖 |
|----|----------|------|
| 可选能力（图片解码库） | 图片解码库（PNG / JPEG / ThorVG 等）随 LVGL 移除后全树无 vendored 源码，若要支持需重新引入并逐项审计（`lseek` 声明归位、`pthread` v1、帧时序、surface/layer 生命周期与归档审计均已闭环；`FONT-2` 已引入裁剪 FreeType2 2.15.0 作为 `libgfx` TTF hinting 后端，不等于图片解码） | — |
| aarch64 GUI 栈 | 显示驱动（Bochs Display PCIe + RPi5 VideoCore mailbox，`setres -l` 真机已取证）与 `DISP-1A` 双架构 `virtio-gpu-pci`（`AARCH64_QEMU_DISPLAY=virtio-gpu-pci`）已就绪；`aarch64-wm` / `aarch64-terminal-wm` E2E 已闭环；**仍缺**：`gfx`/`gui`/`gui-desktop` E2E 套件仍是 x86-only | 显示驱动 ✅ |

> 桌面与显示加速专题见 [GUI-6：Craton Desktop Environment](#gui-6craton-desktop-environment)、[DISP-1：2D 显示呈现加速与双架构 SIMD 光栅化](#disp-12d-显示呈现加速与双架构-simd-光栅化) 与 [GUI-7：现代化 MD3 控件库与声明式 UI 框架](#gui-7现代化-md3-控件库与声明式-ui-框架)。

## GUI-6：Craton Desktop Environment

> 总纲：[`gui6/GUI-6_MASTER_DESIGN.md`](gui6/GUI-6_MASTER_DESIGN.md) · 原型：[`gui6/craton/index.html`](gui6/craton/index.html)。
> 目标：以 Shell 03（Material Design 3 + Fluent 8 dp 窗口圆角、零高斯模糊纯色层级、RPi 5 7" `1280×720 @ 150%` 及 Desktop / Compact / Mobile 三形态）为基线，重建 `libgfx` 视觉底座、`libgui` 组件体系、`user/wm` 窗口管理、`user/wm_shell` 三形态 Shell 与独立进程系统应用。
> 状态（2026-12-29）：`GUI-6A`–`GUI-6G`（M1–M3 与 GUI-6G）已闭环；`GUI-6H` 双架构 QEMU/Golden/PIE 已验收，**仅余 RPi 5 7" 真机回归与性能验收**。实现记录见 [`docs/gui/gui.md`](gui/gui.md) 与 [`changelog.md`](changelog.md)。

### 剩余范围

| 里程碑 | 子专题 | 剩余范围 |
|--------|--------|----------|
| **M4 端到端验收** | `GUI-6H` 双架构 QEMU + RPi 5 7" 回归与性能验收 | **剩余**：RPi 5 7" 真机回归与性能验收。双架构 QEMU/Golden/PIE 已于 2026-12-29 验收：`audit_libc_api`、`check-test-catalog`、5 套 23 场景黄金 PPM、双架构 13 ELF `--allow-dynamic` PIE 审计、x86_64 `wm`/`terminal-wm`/`gui-desktop` 与 aarch64 `test-aarch64-wm`/`test-aarch64-terminal-wm` SMP=1/2 全绿，修复 `gui_desktop_test.py` 陈旧 `windows==4`/`work_top==32` 断言（`test-host` 246/247，仅非 GUI `test_unwind_aarch64` 失败） |

**统一工程门禁（每个 GUI-6 专题必过）**：`python3 scripts/audit_libc_api.py --audit`；`make PROFILE=x86_64-clang check-test-catalog test-host`；`x86_64-clang`/`aarch64-clang` 完整构建；`python3 tools/tests/audit_user_pie.py --machine aarch64`；`config/rootfs.mk` 与 `mk/components/image.mk`（`rootfs.product.manifest`）同步校验；`tools/wm-viewer` 无头 PPM 黄金回归。
**架构约束**：`user/wm` 是窗口状态单一真源；`user/wm_shell` 为三形态 Shell；Terminal/Monitor/Files/Packages/Settings 为独立 WM 客户端；`libgfx`/`libgui`/`user/wm` 核心渲染零浮点、4/8 字节自然对齐、无 PIE 非法重定位；`GUI_SURFACE_BUDGET_BYTES = 16 MiB` per-process，Overlay 按需创建/关闭释放，OOM 返回 `NULL` 平稳降级。
**明确推迟至 `GUI-7` 及后续**：中文输入法（IME）、屏幕虚拟键盘、图形化代码编辑器（Editor）、运行时动态莫奈取色算法、运行时高斯模糊效果（`GUI-7` 核心里程碑 `7A`–`7D` 先聚焦声明式 UI 框架与 MD3 控件库，上述重型能力作为 `GUI-7` 之后的扩展项按需承接）。

## DISP-1：2D 显示呈现加速与双架构 SIMD 光栅化

> 定位：与 `GUI-7` 并行解耦的 2D 显示呈现与光栅化加速专题；`DISP-1A` 已闭环（[spec](superpowers/specs/2026-12-28-disp-1a-virtio-gpu-accel-design.md) / [plan](superpowers/plans/2026-12-28-disp-1a-virtio-gpu-accel.md)），详见 [`driver/driver.md`](driver/driver.md) 与 [`changelog.md`](changelog.md)。
> 目标：在不引入 Virgl3D / Venus / Mesa 重型 3D 驱动栈的前提下，从「`virtio-gpu` 2D 显示呈现」与「`libgfx` 双架构 SIMD 软光栅化」两层补齐 2D 性能，同时覆盖 QEMU 双架构与物理机（RPi 5 / x86 UEFI）。

### 剩余里程碑（DISP-1B）

| 里程碑 | 子专题 | 当前状态 / 剩余范围 |
|--------|--------|---------------------|
| **DISP-1B 光栅化 SIMD 加速** | `libgfx` SSE2（`x86_64`）与 NEON（`aarch64`）2D 热路径 | **已闭环**（[spec](superpowers/specs/2026-12-29-disp-1b-libgfx-simd-design.md) / [plan](superpowers/plans/2026-12-29-disp-1b-libgfx-simd.md)）：新增私有 `libgfx/gfx_simd.{h,c}` 实现基线 SSE2（`x86_64`，零 SSSE3/SSE4/AVX/FP）与基线 ARMv8-A NEON（`aarch64`，零 FP）双架构整数 2D span 内核（`fill_u32` / `blit_opaque` / `blit_argb_over` / `draw_glyph_alpha` / `blend_const_u32`），以 `(x + (x >> 8)) >> 8` 实现全 `[0..255]³` 与 `(num + 127) / 255` 100% 逐位等价并接入 `line`/`sprite`/`gfx_font`/`gfx_m3_primitives`/`gfx_m3_bridge` 五条热路径；新增 `test_gfx_simd`（9 用例 `133,441` 断言全绿，`-O2` 微基准 `blit_argb` `3.56x` / `draw_glyph_alpha` `3.15x` / `blend_const` `2.50x`）；5 套 23 场景黄金 PPM SHA-256 100% 一致，双架构构建/归档/PIE/反汇编审计与双架构 QEMU `wm` & `terminal-wm`（`SMP=1/2`）E2E 全量通过 |

**统一工程门禁**：`python3 scripts/audit_libc_api.py --audit`；`make PROFILE=x86_64-clang check-test-catalog test-host`；`x86_64-clang`/`aarch64-clang` 内核、UEFI 与用户态构建 + `audit_user_pie.py`；既有 GUI-6B/6D 无头 PPM Golden 哈希 100% 一致；双架构 QEMU E2E 验证 `virtio-gpu-pci` 脏区提交与硬件光标。
**架构边界**：`virtio-gpu` 2D 仅负责呈现加速（DMA 脏区提交、硬件光标、翻页与动态分辨率），像素光栅化统一由 `libgfx` 承担；明确不引入 `virtio-gpu-gl-pci`（Virgl3D/Venus）与重型 3D 着色器栈。

## GUI-7：现代化 MD3 控件库与声明式 UI 框架

> 定位：接续 `GUI-6` 的应用层 UI 基础设施专题；前置：`GUI-6E` ✅、`FONT-1`/`FONT-2` ✅（`gfx_font` TTF 管线与 FreeType2 hinting 后端）、`OSREF-2` ✅（`wm.ipc` v2）；`GUI-7A`（四库边界 + `libui_theme.a`）、`GUI-7B`（`libui.so` 声明式内核）与 `GUI-7C`（MD3 黄金控件集 + `/bin/ui_gallery`）已闭环，`libinput` 已独立拆分。
> 目标：提供纯 C11 共享库 `libui.so`，采用「混合声明式 API（C11 作用域宏描述树）+ 帧级 Arena 分配 + ID 索引持久化交互状态池 + Command List 脏矩形 Diff」架构，消除新增程序重复适配 MD3 主题与手绘控件的样板代码，天然适配 Desktop / Compact / Mobile 三形态与 HiDPI 缩放。

### 剩余里程碑（GUI-7D）

| 里程碑 | 子专题 | 当前状态 / 剩余范围 |
|--------|--------|---------------------|
| **M4 真实应用迁移** | `GUI-7D` 原生应用迁移验证与双架构 QEMU E2E | 待 Spec/实施：使用 `libui.so` 迁移或新建 1~2 个高频原生应用（如 `Settings` / `monitor` 或 `wm_shell` Overlay 面板），以真实业务反哺并冻结 `libui` v1 API；验证样板代码收敛、运行时 SHM 占用与双架构交互/换肤回归 |

**GUI-7D 实现注意事项**：
- **覆盖层声明顺序**：`ui_begin_overlay_box()` 目前总是把 `Dialog` / `Popover` 节点挂到 `ctx->root` 末尾，且模态焦点/命中屏障基于 paint/focus order。应用必须在页面内容**之后**声明 `UI_DIALOG` / `UI_POPOVER`；若在页面之前声明，后续流式节点会获得更高的 paint/focus order，可能盖住覆盖层并绕过模态焦点陷阱。迁移原生应用时遵守「覆盖层后置」约定，或作为 `GUI-7D` 候选改进把 overlay 统一收集到独立绘制/焦点层（按声明次序在所有流程节点之后渲染）。

**统一工程门禁（每个 GUI-7 专题必过）**：`python3 scripts/audit_libc_api.py --audit`；`make PROFILE=x86_64-clang check-test-catalog test-host`；`x86_64-clang`/`aarch64-clang` 完整构建与 `audit_user_pie.py`；`config/rootfs.mk` 与 `mk/components/image.mk`（`rootfs.product.manifest`）同步校验；`libui` / `ui_gallery` 无头 PPM 黄金回归；`GUI-7D` 补齐双架构 QEMU E2E。
**架构约束与边界**：保持 `poll()` 事件驱动重绘（零 60fps 空转）；核心布局与渲染保持纯整数确定性以消除跨架构 Golden 抖动；与 `DISP-1` 通过「`dirty_rect` 输出 + `libgfx` 绘制」完全解耦；严守 `GUI_SURFACE_BUDGET_BYTES = 16 MiB` per-process；克制 60fps 涟漪动画（以 MD3 静态 State Layer 为主）；不引入脚本引擎或 GC 运行时；终端/实时波形等特化视图通过 `UI_CUSTOM_CANVAS` 嵌入。IME、屏幕虚拟键盘、图形化代码编辑器、运行时莫奈取色与高斯模糊作为 `GUI-7` 之后的扩展项。

## OPI6P：Orange Pi 6 Plus（CIX P1 CD8160）真机硬件适配

> 硬件基线：[`superpowers/reports/2026-12-29-orangepi6plus-uefi-hardware-info.md`](superpowers/reports/2026-12-29-orangepi6plus-uefi-hardware-info.md)（`BiosV1.4-W20260130-97268c4c`，EDK II UEFI v2.70，纯 ACPI 无 DTB，12 核 `CIX P1 CD8160`，16 GB LPDDR5）。
> 目标：替代已损坏退役的 Radxa Dragon Q8B，作为主力 AArch64 UEFI/ACPI 物理验证平台，分 4 个垂直切片达到与 Raspberry Pi 5 同等的硬件适配度（内核自举 + 12 核 SMP/GICv4 + UEFI GOP GUI + USB 键鼠/存储/板载 TF + 有线网卡/SSH + 温控与优雅关机）。

### 里程碑（OPI6P-M1–M4）

| 里程碑 | 子专题 | 当前状态 / 剩余范围 |
|--------|--------|---------------------|
| **M1 平台底座与最小启动闭环** | `OPI6P-M1` 平台配置、`0xA8000000` 布局、`DBG2` 串口、`IORT` 两跳、`MCFG` 多区间 | 代码与宿主机/QEMU 门禁已闭环（待香橙派 6 Plus 真机串口取证）：已落地 新增 `AARCH64_PLATFORM=opi6plus` / `UEFI_BOOT_PLATFORM_OPI6PLUS`，将 `AARCH64_BOOT_BLOCK_BASE` 设为 `0xA8000000`（避开 `0xA0000000–0xA7FFFFFF` Reserved 空洞，沿用 `AARCH64_BOOT_MAP_END=0xC0000000`）并解耦 `arch_platform_name()`；`boot/uefi/arch/aarch64/acpi_early.c` 与 `shared/src/acpi_parse.c` 补齐 `DBG2` 搬运与解析（`0x040D0000` PL011，`SPCR` 默认关闭时的 fallback）；`parse_iort()` 补齐 `Type 2 (RC) -> Type 4 (SMMUv3) -> Type 0 (ITS)` 两跳 ID 映射；`kernel/arch/aarch64/bus/pci.c` 的 `find_ready_root()` 改为按 `(domain, bus)` 匹配以支持同 `Segment 0` 下 `Bus 0x30–0x4F` 与 `0x60–0x7F` 双非连续 ECAM 区间；实机验证 12 核非递增 MPIDR（`0xA00/0xB00/0x000..0x900`）+ GICv4 256 KB stride + UEFI GOP（`0x84800000`, `1920×1080`）+ PSCI SMC 关机重启与 `SOC Watchdog`（`0x16003000`）安全处理 |
| **M2 USB xHCI 与存储/键鼠闭环** | `OPI6P-M2` 补采 `DSDT`/`SSDT` + `sky1_xhci`（`PNP0D10`）+ 键鼠/U 盘/板载 TF | 代码与宿主机/QEMU 门禁已闭环（待香橙派 6 Plus 真机外设取证）：已完成 `DSDT0000.dsl`/`SSDT0000.dsl`/`SSDT0001.dsl` 采集并确认 10 个板载 xHCI 控制器均为标准 `_HID="PNP0D10"`、`_CCA=0`、32 KiB `Memory32Fixed`（`0x09018000`–`0x092F8000`）与 GICv4 Level/ActiveHigh SPI（GSIV `272`–`312`）；已将 `XHCI_MAX_CONTROLLERS` 与 `XHCI_HID_MAX_CONTROLLERS` 提升至 `16`；新增 `kernel/arch/aarch64/driver/sky1_xhci.c` 接入 `xhci_platform.c`、非一致 DMA 维护（按 `AC64` 自动裁剪 4 GiB 窗口）、GIC SPI 注册与轮询降级，并在 `main.c` 挂载 `aarch64_sky1_xhci_prepare` 与 `sky1-xhci -> usb-host -> usb-msc` 启动序；新增 `test_sky1_xhci` 宿主机单测；待香橙派 6 Plus 实机验证 USB 键鼠（HID）、USB Hub 热插拔、U 盘与板载 Genesys USB 读卡器（`05e3:0761`）TF 卡 ext2 rootfs 启动挂载 |
| **M3 有线网卡与 SSH 闭环** | `OPI6P-M3` 双 Realtek RTL8126 5GbE（`10ec:8126`）驱动 + SMMUv3 核查 + lwIP/SSH | 真机已打通 SMMUv3 / 双网口探测 / `eth0` DHCP / `wget` / `curl` / Dropbear SSH（待 `eth1` 链路、MSI-X 中断与 `opi6plus` `ospkg` channel 补齐）：已落地设计规格（`docs/superpowers/specs/2026-12-30-opi6p-m3-rtl8126-smmuv3-design.md`）；扩展 `shared/src/acpi_parse.c` 解析全部 IORT Type 4 SMMUv3 节点（`0x0B010000`/`0x0B1B0000`）并新增 `kernel/arch/aarch64/driver/smmuv3_check.c` 在 Stage-3 静默中断并核验 bypass 模式（防 `BiosV1.4` 事件风暴）；修复 `kernel/arch/aarch64/platform/dtb.c` 多根 `(domain, bus)` `_CRS` 匹配与 Sky1 连续 MMIO32/MMIO64 窗口兜底，并在 `kernel/arch/aarch64/bus/pci.c` 新增 RTL8126 BAR2/BAR4 预映射与上游桥 MEM+BME 使能（消除 M1 `BAR translate failed (rc=-2)`）；新增总线无关核心 + PCIe 前端驱动 `kernel/driver/rtl8126.c`（`10ec:8126`、64-bit TX/RX 环、MSI-X/MSI/INTx + 轮询降级、零拷贝 `pbuf` 发送与 `kernel/net/device.c` + lwIP 接入，固件微码待实机链路评估）；新增 `test_aarch64_smmuv3` 与 `test_rtl8126` 宿主机单测；**香橙派 6 Plus 实机验证**：双 SMMUv3（`0x0B010000`/`0x0B1B0000`）均 `bypass=ok`、`cr0/gbpa/irq/gerr=0`；双 RTL8126 成功注册 `eth0`（`0000:31:00.0`，`c0:74:2b:fa:30:21`，`link=UP speed=100Mbps irq=MSIX`）与 `eth1`（`0000:61:00.0`，`c0:74:2b:fa:30:20`，`link=DOWN irq=MSIX`）；`eth0` DHCP 获取 `192.168.2.143`（ICMP 0% 丢包、RTT 46–98 ms；注：`/proc/netstat` 显示 `irq_count=0`，当前由定时器轮询收包 `timer_rx_frames=951`）；`busybox wget` 与 `curl/8.24.0` 局域网 HTTP 均返回 `RC=0`，公网 DNS 与 HTTP（`storage.googleapis.com` `200 OK`）通畅（HTTPS 因板载 RTC 未校准报证书未生效）；通过局域网下发 `dropbear-0.2.5`（`v2026.94`）并注入临时 ed25519 公钥后，宿主机 `ssh root@192.168.2.143` 公钥登录成功（自动生成 `/etc/dropbear/dropbear_ed25519_host_key`）；待验收 `eth1` 链路、MSI-X 中断投递排查与发布 `aarch64/opi6plus` `ospkg` channel |
| **M4 温控、风扇与 RPi5 齐平验收** | `OPI6P-M4` ACPI/SCMI 温控、`cix-ec-fan` 风扇与 Workbench 真机回归 | 真机已打通 uACPI 加载与 `ThermalZone._TMP` 温控（无标准 ACPI Fan；待 Workbench 与优雅关机验收）：已落地设计规格与实施计划（`docs/superpowers/specs/2026-12-31-opi6p-m4-thermal-fan-workbench-design.md`）；新增 uACPI `ThermalZone._TMP` 后端（`kernel/acpi/acpi_thermal.{h,c}`）并延迟绑定至 `kernel/arch/aarch64/cpu/thermal.c`（`AARCH64_THERMAL_BACKEND_ACPI_TZ`），接入 `/proc/thermal` 与 `/bin/monitor`；新增 ACPI Fan 驱动（`kernel/acpi/acpi_fan.{h,c}`，支持 `PNP0C0B`/`INTC1044`/`INT3404`、ACPI v4 `_FIF`/`_FPS`/`_FSL`/`_FST` 与 v1 `_ON`/`_OFF` 回退、经 `ACPI_WQ_NOTIFY` 合并工作队列桥接 `/dev/fan0` 并注册 UDM `platform_driver.shutdown` failsafe 钩子）；为 `user/fand` 新增 `--wait-sec N` 异步设备就绪等待（`config/inittab.aarch64`：`fand:once:/bin/fand --wait-sec 5`）；新增合成 DSDT AML 端到端宿主单测 `test_acpi_thermal_fan` 并更新测试目录与场景 ID（`drivers.acpi.thermal_fan`）；已修复 `LMAP-M4` 在 `boot/uefi/arch/aarch64/boot.c` 将打包 ACPI 副本改为 `EfiACPIReclaimMemory` 分配（根治 `parse_iort` `0xffff0000bffe6000` L3 缺页）；**香橙派 6 Plus 实机验证**：uACPI 7.0.0 加载 3 个 AML blob（12730 ops / 68 ms，265 devices，13 thermal zones），`acpi_thermal` 发现 13/13 个有效 `ThermalZone._TMP` 并成功 arm，`/proc/thermal` 连续采样正常（`State: ok`、`Source: soc_sensor`、`TempMilliC: 29000`，`SampleNs` 持续递增）；确认板载 DSDT 无匹配的 `PNP0C0B`/`INTC1044`/`INT3404` 风扇设备（无 `/dev/fan0`，`fand --wait-sec 5` 正常退出不阻塞启动）；待后续按需接入 `cix-ec-fan` 并验收 GUI Workbench（`wm` + `wm_shell` + `terminal` + `monitor`）与 5 阶段优雅关机 + PSCI SMC 关机/重启 |

**统一工程门禁（每个 OPI6P 里程碑必过）**：`python3 scripts/audit_libc_api.py --audit`；`make PROFILE=x86_64-clang check-test-catalog test-host`；`aarch64-clang` 全平台（`qemu-virt` / `rpi5` / `dragon-q8b` / `opi6plus`）内核与 `BOOTAA64.EFI` 构建；对应宿主单测（`DBG2` 解析、`IORT` 两跳、`MCFG` 多区间、`rtl8126` 沙箱）；无头 QEMU `aarch64` 回归零破坏与香橙派 6 Plus 真机串口/网络取证。
**明确推迟（非 RPi5 齐平阻断项）**：M.2 PCIe NVMe 驱动（复用 P4 NVMe 项单列推进，不阻塞先以 TF/USB 根盘对标 RPi5）、板载 M.2 Wi-Fi（RTL8852BE）、Mali-G720 3D / 周易 NPU 驱动，以及 12 核异构大核优先调度（前期按平权 SMP 跑通）。

## P4 硬件适配

底账：[`driver/driver.md`](driver/driver.md#roadmap-p4-硬件适配待办技术底账)

| 项 | 剩余范围 | 借鉴 |
|----|----------|------|
| 真机启动 (USB) | x86_64 侧仍需制作实机可引导 USB 盘，验证 UEFI + bootloader + xHCI 实机自举路径，并采集控制器 BDF、固件版本、外设 `VID:PID`、协商速度、拓扑与热拔插日志。代码路径与 QEMU 验收已闭环（`SUITE=usb-boot` 6/6 + `SUITE=usb-hid`）；**aarch64 侧已先行闭环**（RPi5 真机 USB 根盘） | Tilck |
| USB 大容量存储覆盖 | 现仅 **BOT**（协议 0x50）、**512 字节逻辑块**、**32 位 LBA**；**无 UAS**、**无 4Kn**、**无 >2 TiB**（热插拔重探测与用户态挂载入口已闭环：`xhci_msc` 动态插拔 + `SYS_mount`/`SYS_umount2` + `/bin/mount` & `/bin/umount`） | Linux usb-storage |
| NVMe 驱动 | PCIe NVMe 1.4+ 控制器，Admin/IO 队列对与 Doorbell 机制，替代 AHCI 成为高性能块设备（`kernel/` 下无任何 nvme 代码） | Linux nvme / HelenOS |
| HPET clocksource | 真实硬件跨平台高精度定时器源（全树无 hpet 实现） | — |
| ACPI 电源管理（休眠） | uACPI 7.0.0 AML 集成已落地（`_PRT`/`_CRS`、`_S5` 关机、FADT 重启、共享 SCI/电源键事件与 GPE）；**剩余 S3 睡眠/唤醒**（SLP_TYP 选择、进入与唤醒路径、真机验证；实机回归清单见 [`driver/acpi-aml-hw-regression.md`](driver/acpi-aml-hw-regression.md)） | — |

## P5 ABI 扩展/兼容性

底账：[`syscall/syscall.md`](syscall/syscall.md#roadmap-p5-abi-扩展--兼容性缺口技术底账) · [`libc/libc.md`](libc/libc.md#5-已知限制) · [`signal/signal.md`](signal/signal.md#信号侧缺口汇总roadmap-p5) · [`fs/filesystem.md`](fs/filesystem.md#procfs-缺口roadmap-p5)

依赖链：`ELF loader ✅ → 动态链接器 T1–T4 + DYNLINK-M1–M4 ✅（双架构：搜索路径/DT_GNU_HASH/RELRO/构造析构/dlopen/共享库 TLS）→ Alpine apk/musl`；`futex ✅ → 原生 1:1 线程 + pthread + Linux SYS_clone(CLONE_THREAD) + sem_* ✅`；`socket ✅ → AF_UNIX 流式 + SCM_RIGHTS + memfd_create ✅`；`curl ✅（CURL-1–CURL-6 闭环：双架构 HTTP/HTTPS + mbedTLS + CA bundle 受控 QEMU 验收）· mbedTLS ✅（os01-packages 配方为 curl 提供 HTTPS 后端；OS01 侧 libmbedtls.a 仍供 ospkg 复用 SHA-256，BusyBox 走内建 TLS）→ HTTPS`；`ospkg ✅（原生包管理客户端，2026-12-10）→ 自有包生态`；`作业控制 ✅（stop/continue 状态机 + SIGTTIN/SIGTTOU/VSUSP + /bin/os01-sh bg/fg/jobs，双架构 QEMU/LOCKDEP E2E 闭环，2026-12-27，见 superpowers/reports/2026-12-27-job-control-report.md）`。

aarch64 的 BusyBox wget HTTPS 按需验证。双架构 HTTPS 与证书校验由 `test-curl-tls` 覆盖，见[网络与套接字](net/network.md)。

| 项 | 剩余范围 |
|----|----------|
| rt_sigaction | 现代信号语义（SA_RESTART / si_value / 实时信号）——**载体已有**（`sys_native_signal` 存取 `sa_flags`/`sa_mask`/`sa_restorer`，trap 侧合入 `sa_mask`，libc `sigaction()` 是真实入口），**但三项语义 0/3**：内核仍无原生 `SYS_sigaction`，兼容层只转发到 `SYS_signal`，`SA_RESTART` 全树零消费、无 `si_value`、无实时信号（`NSIG 32`） |
| FIFO 命名管道 | `S_IFIFO` 语义 + mkfifo（当前仅有 pipe 的合成 stat，无 mkfifo） |
| AF_UNIX/socketpair | **剩余**：抽象地址、数据报（`SOCK_DGRAM`）待后续按需补齐 |
| Alpine apk/musl | musl 二进制包兼容路线——前置裁决：GNU-note 主镜像 + `PT_INTERP` 维持 exec 两入口 `-ENOEXEC`，打开 GNU-note 动态二进制前须先裁决解释器任务级 `PF_LINUX_ABI` 分流（现状见 [`syscall/syscall.md`](syscall/syscall.md#roadmap-p5-abi-扩展--兼容性缺口技术底账) 动态链接器小节）。**相邻但不覆盖本项**：OS01 原生包管理路线 `ospkg`（static-PIE 客户端）已闭环，但走自有索引与包格式，**不等价于** apk 仓库兼容 |

## 其他 OS 设计借鉴

围绕 OS01「可验证双架构参考内核 + 垂直整合极简图形工作台」的双主线定位，筛选出 5 项**实现体量可控、正交性强、非重型 Linux 兼容负担**的外部 OS 设计纳入后续路线图（下表仅列仍待实施的 3 项；`OSREF-0` / `OSREF-2` / `OSREF-3` / `OSREF-4` 等已闭环项见 [`changelog.md`](changelog.md)）。**执行原则**：每项均按垂直切片独立完成「设计方案（Spec/Plan）→ 核心实现 → 自动化验收（`hosttests` / `KERNEL_LOCKDEP=1` / 双架构 QEMU E2E）」闭环后再合入 `master`。

**下一阶段重点**：`OSREF-2` ①②③ 已全部闭环；其余方向（`OSREF-1` / `OSREF-5` / `OSREF-6`）作为后续排期按需承接。

| 编号 | 建议优先级 | 方向与首版垂直切片范围 | 独立验收标准 | 设计来源 |
|------|-----------|----------------------|--------------|----------|
| **OSREF-1** | P2（方向 1） | **目录级路径沙箱（`unveil`）与可选能力模式（Capsicum）**。在 `os01_pledge` v1 基础上新增进程级定长路径白名单前缀表（`r/w/x/c` 掩码），在 VFS `namei` 解析入口强制校验并支持单调锁死；评估基于目录 fd 的相对 `openat` 防 `..` 逃逸模式，首批接入 `dropbear`/`ospkg`/`wm` 缩窄权限边界。 | `hosttests` 与双架构 `systest` 覆盖白名单收紧、符号链接/`..` 逃逸拦截、子进程继承与越权 `-EACCES`/`-ENOENT` 行为；接入首个守护进程并过双架构 QEMU E2E。 | OpenBSD [unveil(2)](https://man.openbsd.org/unveil.2) · FreeBSD Capsicum |
| **OSREF-5** | P2（方向 5，① 已闭环） | **显式内核契约**：配合 `KERNEL_LOCKDEP=1` 补齐 `preempt_count`/`irq_depth` 与 `ASSERT_CAN_SLEEP()` 显式运行时契约。① 每核无锁二进制事件追踪、`/proc/trace` 与 Chrome Trace 导出已于 2026-12-27 闭环（[报告](superpowers/reports/2026-12-27-osref-5-percpu-events-report.md)） | ② 待验收：中断/关抢占上下文误睡眠触发 `ASSERT_CAN_SLEEP()` 负向用例通过 | Linux `ftrace` ring buffer · `might_sleep()` · seL4 显式契约 |
| **OSREF-6** | P2（方向 6） | **UEFI A/B 双槽原子更新与启动失败自动回滚**。在 `boot/uefi` 与 ESP 分区引入轻量 `bootstate`（`active_slot`/`pending_slot`/`boot_tries`），`ospkg` 更新内核或系统基础包时写入非活动槽位并置尝试计数；用户态 `init` 启动至健康点后写入 `boot_ok` 提交，若早期崩溃则下次上电自动回滚旧槽位，提升 RPi5 与 x86_64 实机迭代效率。 | `hosttests` 覆盖状态机切换、尝试计数耗尽回滚与坏配置容错；双架构 QEMU 模拟坏内核槽位自动回滚到可用槽位 E2E 通过，并在物理机验证远程更新与回滚闭环。 | Android A/B Boot Slots · OSTree |

**推进与范围约束**：
- **优先级节奏**：`OSREF-2` 已全部闭环（①/②/③）；随后结合实机调优需求推进 `OSREF-6` / `OSREF-5`（② 显式内核契约），以及安全深化项 `OSREF-1`。
- **明确不引入项**：不照搬 Linux 重型设备/控制面抽象（完整 `kobject/sysfs`、`cgroups`/`namespaces`、`io_uring`）、不盲目扩张完整 POSIX/glibc/Wayland 兼容层、不做将 `bcache`/`ext2`/TCP 全部拆至用户态的极端微内核重构。

---

## Parked（未闭环 follow-on，随时可拾起）

当前仍挂起项（均不阻塞主线）：

- **aarch64 RP1 MSI-X / 控制台 RX 中断评审 deferred minors（2026-11-28）**：
  - RPi5 实机 `rp1_irq_probe` A/B 诊断计数对比（可选）：标准镜像已完成 RPi5 实机冷启动 `PL011 console RX armed via RP1 source=25 intid=160` 与 `ash` 交互验证；如需留存 `irq` vs `poll` 字节计数对比，可再重编诊断镜像执行 `tools/tests/aarch64_rp1_irq_board.py`（详见 `archive/aarch64/aarch64-rp1-irq.md`）。

- **测试配置 QEMU 中 ash 用户态 SIGSEGV（2026-10-24 偶发）**：
  - 验证 terminal ARM 时观察到一次，后续放慢命令发送后通过。尚未定位，详见 [terminal ARM 调查](archive/debugging/2026-10-24-fbtest-terminal-arm-validation.md)。

- **USB 热插拔实机回归余项（2026-12-24 归档）**：
  - x86_64（Ryzen 7845HX）实机回归清单尚未执行；RPi5 实机 `irq_mode=poll`（`rp1_irq_prepare(src=31/36)` 返回 `-EBUSY`，疑为 EDK2 固件残留 RP1 APB/PBA 中断使能）待冷启动区分与接管修复。详见 [`driver/usb-hotplug-hw-regression.md`](driver/usb-hotplug-hw-regression.md)。
- **ACPI 实机回归（Ryzen 7845HX）待执行**：uACPI 7.0.0 AML 栈已完成宿主与 QEMU 验收；实机回归清单见 [`driver/acpi-aml-hw-regression.md`](driver/acpi-aml-hw-regression.md)。

- **物理 SError 真机递送待验证（2026-12-27）**：
  - 软件侧 SError 三入口（EL1t/EL1h/EL0t）首错诊断与停驻已由 QEMU `MODE=serror` 合成入口验收；RPi5 使用 VideoCore + WoR UEFI（无 TF-A），其 GICv2 NS Group 1 交接与实机 IRQ 覆盖已于 2026-12-27 取证，但 RPi5 / Dragon Q8B 均无文档化 SError 注入通路（现场亦无调试注入器），物理 SError 递送尚未取得真机证据；待具备文档化注入能力的平台或调试接口。详见 [`arch.md`](arch.md#aarch64-serror-与-gicv2-phase-22026-11-21)。

- **Craton 改名暂缓（2026-11-17 用户决定）**：
  - README + boot logo 已改（`13c379be`）并验收；**GitHub repo 名与其余 OS01 字符串（2026-11-17 实测 5159 处 / 926 文件：docs 317、kernel 207、hosttests 154、qemutests 99、user 42、libc 23）明确暂缓**，含 `OS01_*` 构建标识符族（`OS01_PROFILE_FILE` / `OS01_SYSTEST` / `OS01_SELFTEST` 等）、include 路径 `<os01/compiler_rt.h>`、LICENSE/README/AGENTS.md 标题行。机械但广面的替换，宜与 repo 重命名同批做。

- **双架构早期低地址映射收敛与 Sky1 `[0, 0x200000)` 根因治理（`LMAP-M1`–`LMAP-M4`，2026-12-31，代码与 QEMU/宿主验证已闭环，待 OPI6P 实机回归）**：
  - 已完成根因收敛与双架构治理（详见 [`superpowers/specs/2026-12-31-dual-arch-early-low-map-hardening-design.md`](superpowers/specs/2026-12-31-dual-arch-early-low-map-hardening-design.md) 与 [`superpowers/plans/2026-12-31-dual-arch-early-low-map-hardening-plan.md`](superpowers/plans/2026-12-31-dual-arch-early-low-map-hardening-plan.md)）：
    - `LMAP-M1`：统一 `x86_64` / `aarch64` 高半区 `boot_context` 归一化，并将 AArch64 `PA [0, 2 MiB)` 未映射收敛为全平台通用契约；
    - `LMAP-M2`：全量收口 AArch64 低半区 VA 访问、将 handoff/DTB/ACPI 显式映射至 `TTBR1_EL1`，并在 M1/AP 入口立即将 `TTBR0_EL1` 切换至只读空页表（零页）；
    - `LMAP-M3`：`x86_64` 在 `arch_boot_runtime()`（Post-SMP）原子撤销 `kernel_map[0]` 并执行 `tlb_shootdown()`，保留与 `kernel_map[256]` 共享的高半区 PUD；
    - `LMAP-M4`：AArch64 M0 页表改为两阶段最小白名单映射（开 MMU 前仅映射 `B ∪ D ∪ {ctx, ext, mmap}`，`early_arena_preflight` 后补映 `early_arena`），彻底消除低地址空洞/未知 MMIO 的推测读取窗口。详见实机基线 [`superpowers/reports/2026-12-30-opi6p-smp-hardware-validation.md`](superpowers/reports/2026-12-30-opi6p-smp-hardware-validation.md)。

## 近期闭环索引（2026-12-28 ~ 2026-12-29）

完整「做了什么 / 关键结论 / 验证」见 [`changelog.md`](changelog.md)；此处只列条目名。窗口外的更早条目同样可在 changelog 中查到。

| 闭环项 | 日期 | 详情 |
|--------|------|------|
| **`GUI-7B`：`libui.so` 声明式 UI 内核、纯整数 Flexbox 布局与脏区 Diff 闭环**（帧级 Arena 零逐帧分配、C11 作用域宏 DSL、`UI_CUSTOM_CANVAS`、纯整数三趟 Flexbox 与 UTF-8/CJK 折行、三形态响应式断点、64-bit ID 持久化状态池与原地墓碑重哈希、Command List 64-bit 哈希脏区 Diff 与阴影外扩、事件驱动 `poll()` WM 桥接与 16 MiB 表面预算；双架构 `libui.so`/`libui.a` 零浮点、严格 `DT_NEEDED` 仅 `/lib/libwm.so`+`/lib/libgfx.so`+`/lib/libc.so`；`test_ui_core` 8 用例与 3 场景黄金 PPM 通过，既有 5 套 23 场景黄金 PPM 零漂移） | 12-30 | [changelog](changelog.md#2026-12-30) · [gui](gui/gui.md) · [spec](superpowers/specs/2026-12-30-gui-7b-declarative-core-design.md) |
| **`DISP-1B`：`libgfx` 双架构 SIMD 2D 光栅化快路径闭环（`DISP-1` 全部闭环）**（私有 `libgfx/gfx_simd.{h,c}` 实现基线 SSE2 与基线 ARMv8-A NEON 五大纯整数 span 内核，接入 `fill_rect` / `blit_opaque` / `blit_argb_alpha` / `draw_glyph_alpha` / 圆角矩形内部填充；`test_gfx_simd` 9 用例 `133,441` 断言逐位等价、`-O2` alpha 混合加速 `2.50x`–`3.56x`；5 套 23 场景黄金 PPM 零漂移、双架构 ISA/归档/PIE 审计与 QEMU `wm`/`terminal-wm` `SMP=1/2` 全绿） | 12-29 | [changelog](changelog.md#2026-12-29) · [gui](gui/gui.md) · [spec](superpowers/specs/2026-12-29-disp-1b-libgfx-simd-design.md) |
| **路线图清理（2026-12-29，GUI-6 M3/M4、DISP-1A、GUI-7A 闭环）**：移除已完成 `GUI-6E`/`GUI-6F`/`GUI-6G` 里程碑与 `GUI-6H` 已完成验收描述（GUI-6 未完成项 4→1，仅余 RPi 5 7" 真机验收），移除 `DISP-1A` 行（DISP-1 2→1），移除 `GUI-7A` 行（保留 `GUI-7B`–`GUI-7D`）；基准更新至 `22c8ca00`；测试目录计数刷新为 `config/test-catalog.json` 637 条目 / `config/test-scenarios.json` 626 场景（0 空 `scenarios`）；同步 gui/gui6/driver/structure/testing/changelog 文档 | 12-29 | [changelog](changelog.md#2026-12-29) |
| **`FONT-2`：`libgfx` TTF 后端切换至 FreeType2 2.15.0 hinting 闭环**（裁剪内存-only FreeType2：TrueType/CFF/TTC + `FT_LOAD_FORCE_AUTOHINT` 回退；`gfx_ttf_stb.c` 与 vendored `stb_truetype.h` 移除，6 个隐藏 `gfx_ttf_backend_*` 入口隔离符号；终端 ASCII 墨迹边界扫描；5 套 23 场景黄金 PPM 重基线，9 个宿主单测与双架构静态/动态 PIE 审计通过） | 12-29 | [report](superpowers/reports/2026-12-29-font-2-freetype-report.md) · [spec](superpowers/specs/2026-12-28-font-2-freetype-hinting-design.md) |
| **`GUI-6H`：双架构 QEMU 端到端验收闭环**（`audit_libc_api`、`check-test-catalog`、5 套 23 场景黄金 PPM、双架构 13 ELF `--allow-dynamic` PIE 审计、x86_64 `wm`/`terminal-wm`/`gui-desktop` 与 aarch64 `test-aarch64-wm`/`test-aarch64-terminal-wm` SMP=1/2 全绿，修复 `gui_desktop_test.py` 陈旧窗口/工作区断言；`test-host` 246/247 仅非 GUI `test_unwind_aarch64` 失败；余 RPi 5 7" 真机回归与性能验收） | 12-29 | [roadmap](roadmap.md) · [changelog](changelog.md#2026-12-29) |
| **`GUI-7A`：四库架构边界、MD3 Theme Token 单一真源与 `wm.ipc` 主题广播闭环**（`libui_theme.a` + `WM_CAP_THEME`/`WM_REQ_SHELL_SET_THEME`/`WM_EVT_THEME_CHANGED` + `wm_ssd_style_t` 解耦；`wm_shell` 下发 SSD 参数、`terminal` 实时换肤；`libinput` 独立静态库拆分与 `wm`/`terminal`/`doom` 迁移同步闭环） | 12-29 | [gui](gui/gui.md) · [changelog](changelog.md#2026-12-29) |
| **`DISP-1A`：双架构 `virtio-gpu-pci` 呈现链路加速闭环**（`/dev/fb` 与 `/dev/gfx0` 扩展能力查询、脏区批量提交、双缓冲翻页、动态分辨率事件与 `cursorq` 硬件光标；`libgfx`/`user/wm` 接入硬件光标并保留软件光标降级；`bochs-display`/RPi 5/Golden 零回归） | 12-29 | [spec](superpowers/specs/2026-12-28-disp-1a-virtio-gpu-accel-design.md) · [driver](driver/driver.md) |
| **`GUI-6E`：Terminal & Monitor 多实例与 M3 主题化闭环**（M3 四色种子 + Dark/Light、`--seed`/`--dark`/`--light`/`--instance`、`OS01_THEME_SEED`/`OS01_THEME_DARK` 启动透传、Monitor 3-Tab 视图与热键；`test_gui6e_terminal_monitor` 及 GUI-6H 全量验收通过） | 12-29 | [gui](gui/gui.md) · [changelog](changelog.md#2026-12-29) |
| **`GUI-6G`：系统设置 `/bin/settings`、系统服务桥接与 `/bin/setscale` 联动闭环**（`desktop_config`/`sys_service`、四板块三形态 M3 客户端、Control Center 桥接与配置热同步、4 场景黄金 PPM） | 12-28 | [gui](gui/gui.md) · [changelog](changelog.md#2026-12-28) |
| **`GUI-6F`：独立进程版 `/bin/files` 与 `/bin/packages` 闭环**（M3 三形态文件管理器与异步双管道包管理器、双架构动态 PIE、6 场景黄金 PPM） | 12-28 | [gui](gui/gui.md) · [changelog](changelog.md#2026-12-28) |
