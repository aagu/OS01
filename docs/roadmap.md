# OS01 优化路线图

> **基准**：`84568479`（master，2026-12-28）　**日期**：2026-12-28

本文件**只列未完成 / 进行中**的规划项，且只保留**状态与指针**——每个缺口的现状、证据、文件行号与剩余范围记在专题文档里。已完成工作见 [`changelog.md`](changelog.md)，近期闭环条目另见本文件末尾的「近期闭环索引」，文档全景见 [`README.md`](README.md)。

**专题底账**（改代码前先读对应文档）：[`arch.md`](arch.md)（aarch64 能力齐平）· [`syscall/syscall.md`](syscall/syscall.md)（P5）· [`gui/gui.md`](gui/gui.md)（P3）· [`gui6/GUI-6_MASTER_DESIGN.md`](gui6/GUI-6_MASTER_DESIGN.md)（GUI-6）· [`driver/driver.md`](driver/driver.md)（P4 + aarch64 USB/显示/网卡）· [`net/network.md`](net/network.md)（lwIP + 网卡驱动）· [`build/build.md`](build/build.md)（P1 插桩）· [`libc/libc.md`](libc/libc.md) · [`signal/signal.md`](signal/signal.md) · [`fs/filesystem.md`](fs/filesystem.md) · [`testing/testing-policy.md`](testing/testing-policy.md)

## 待办总览

| 优先级 | 主题 | 未完成项 | 备注 |
|-------|------|---------|------|
| **P0** | 工程与测试基础设施 | 0 | — |
| **P1** | 安全加固 | 0 | — |
| **P2** | aarch64 适配 | 2 | 能力齐平 2（PCIe 二期 / E2E 套件） |
| **P3** | GUI | 2 | 优化验证 1（可选能力）+ aarch64 GUI 栈 1（GUI-4/5/6、WB-4 帧时序/surface-layer 生命周期/归档审计与 `libgfx`→`libm` 契约均已闭环；余可选解码库与 E2E 套件 aarch64 化） |
| **P4** | 硬件适配 | 5 | USB 2 · NVMe · HPET · ACPI S3 |
| **P5** | ABI 扩展 / 兼容性 | 4 | syscall 与 libc 缺口，底账见 [`syscall/syscall.md`](syscall/syscall.md#roadmap-p5-abi-扩展--兼容性缺口技术底账) |
| **专题（GUI-6）** | [Craton Desktop Environment](#gui-6craton-desktop-environment) | 4 | `GUI-6E`–`GUI-6H`（M3–M4）；`GUI-6A`–`GUI-6D`（M1–M2）已闭环；Shell 03 高保真原型见 [`docs/gui6/craton/index.html`](gui6/craton/index.html) |
| **专题（DISP-1）** | [2D 显示呈现加速与双架构 SIMD 光栅化](#disp-12d-显示呈现加速与双架构-simd-光栅化) | 2 | `DISP-1A`（aarch64 `virtio-gpu-pci` 对齐 + 脏区提交/硬件光标/双缓冲）· `DISP-1B`（`libgfx` SSE2/NEON SIMD 2D 光栅化）；与 `GUI-7` 并行解耦 |
| **专题（GUI-7）** | [现代化 MD3 控件库与声明式 UI 框架](#gui-7现代化-md3-控件库与声明式-ui-框架) | 3 | `GUI-7A` 已闭环（四库边界锁定 + `libui_theme.a` + `WM_CAP_THEME`/`WM_EVT_THEME_CHANGED` + WM SSD 策略解耦）；余 `GUI-7B`–`GUI-7D`（`libui.so` 声明式内核 → MD3 黄金控件集 → 原生应用迁移；`libinput` 独立静态库已前置拆分闭环） |
| **专题（OPI6P）** | [Orange Pi 6 Plus（CIX P1 CD8160）真机硬件适配](#opi6porange-pi-6-pluscix-p1-cd8160真机硬件适配) | 4 | `OPI6P-M1`–`OPI6P-M4`（替代损坏的 Dragon Q8B，对标 RPi5 适配度：平台/DBG2/IORT/MCFG 底座 → DWC3 xHCI + TF/键鼠 → 双 RTL8126 5GbE + SSH → 温控/风扇与真机回归）；硬件采集基线见 [`2026-12-29-orangepi6plus-uefi-hardware-info.md`](superpowers/reports/2026-12-29-orangepi6plus-uefi-hardware-info.md) |
| **横跨 P0–P5** | [其他 OS 设计借鉴](#其他-os-设计借鉴) | 3 | 3 项架构借鉴（`OSREF-0` / `OSREF-2` / `OSREF-3` / `OSREF-4` 已闭环；事件队列 P5 已随 `WB-1` 闭环） |

推进顺序：主线 A/B 首轮闭环后，下一阶段重点推进 [GUI-6：Craton Desktop Environment](#gui-6craton-desktop-environment) 剩余 M3/M4（`GUI-6E`/`GUI-6F` → `GUI-6G`/`GUI-6H`），可并行推进 [DISP-1：2D 显示呈现加速与双架构 SIMD 光栅化](#disp-12d-显示呈现加速与双架构-simd-光栅化)（`DISP-1A`–`DISP-1B`），随后接续 [GUI-7：现代化 MD3 控件库与声明式 UI 框架](#gui-7现代化-md3-控件库与声明式-ui-框架)（`GUI-7A`–`GUI-7D`）；物理机硬件适配侧以 [OPI6P：Orange Pi 6 Plus（CIX P1 CD8160）真机硬件适配](#opi6porange-pi-6-pluscix-p1-cd8160真机硬件适配)（`OPI6P-M1`–`OPI6P-M4`）接替已损坏退役的 Radxa Dragon Q8B，目标对标 RPi5 同等适配度；[其他 OS 设计借鉴](#其他-os-设计借鉴) 剩余 `OSREF-1` / `OSREF-5`（② 显式内核契约）/ `OSREF-6` 及原有 P2–P5 遗留项继续按需承接，不盲目扩张通用 Linux 兼容清单。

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
| 可选能力（图片解码库） | 图片解码库（FreeType / ThorVG 等）随 LVGL 移除后全树无 vendored 源码，若要支持需重新引入并逐项审计（`lseek` 声明归位、`pthread` v1、帧时序、surface/layer 生命周期与归档审计均已闭环） | — |
| aarch64 GUI 栈 | 显示驱动（Bochs Display PCIe + RPi5 VideoCore mailbox，`setres -l` 真机已取证）已就绪；`aarch64-wm` / `aarch64-terminal-wm` E2E 已闭环；**仍缺**：`gfx`/`gui`/`gui-desktop` E2E 套件仍是 x86-only | 显示驱动 ✅ |

> 桌面与显示加速专题见 [GUI-6：Craton Desktop Environment](#gui-6craton-desktop-environment)、[DISP-1：2D 显示呈现加速与双架构 SIMD 光栅化](#disp-12d-显示呈现加速与双架构-simd-光栅化) 与 [GUI-7：现代化 MD3 控件库与声明式 UI 框架](#gui-7现代化-md3-控件库与声明式-ui-框架)。

## GUI-6：Craton Desktop Environment

> 总纲：[`gui6/GUI-6_MASTER_DESIGN.md`](gui6/GUI-6_MASTER_DESIGN.md) · GUI-6A：[`spec`](superpowers/specs/2026-12-26-gui-6a-material3-design.md) / [`plan`](superpowers/plans/2026-12-26-gui-6a-material3.md) · GUI-6B：[`spec`](superpowers/specs/2026-12-27-gui-6b-wm-upgrade-design.md) / [`plan`](superpowers/plans/2026-12-27-gui-6b-wm-upgrade.md) · GUI-6C：[`spec`](superpowers/specs/2026-12-27-gui-6c-shell-protocol-design.md) / [`plan`](superpowers/plans/2026-12-27-gui-6c-shell-protocol.md) · GUI-6D：[`spec`](superpowers/specs/2026-12-27-gui-6d-desktop-shell-design.md) / [`plan`](superpowers/plans/2026-12-27-gui-6d-desktop-shell.md) · 原型：[`gui6/craton/index.html`](gui6/craton/index.html)。
> 目标：以 Shell 03（Material Design 3 + Fluent 8 dp 窗口圆角、零高斯模糊纯色层级、RPi 5 7" `1280×720 @ 150%` 及 Desktop / Compact / Mobile 三形态）为基线，重建 `libgfx` 视觉底座、`libgui` 组件体系、`user/wm` 窗口管理、`user/wm_shell` 三形态 Shell 与独立进程系统应用。另见 [高保真原型参考](gui6/craton/index.html)。

### 里程碑（M1–M4）

| 里程碑 | 子专题 | 当前状态 / 剩余范围 |
|--------|--------|---------------------|
| **M1 视觉底座 + 窗口管理升级** | `GUI-6A` Material 3 视觉基础设施 + `/bin/gui_gallery`；`GUI-6B` WM 状态机、三形态布局、SSD 重构、全局快捷键 | **已闭环**（2026-12-27）：`GUI-6A`（Design Tokens / M3 原语与阴影 / 图标与 CJK 子集 / 13 组件 / `/bin/gui_gallery` 黄金回归）与 `GUI-6B`（正交窗口状态机、三形态布局、M3 SSD、全局快捷键与 3 场景黄金图）；详情见 [`docs/gui/gui.md`](gui/gui.md) 与 [`changelog.md`](changelog.md#2026-12-27) |
| **M2 协议闭环 + 三形态 Shell** | `GUI-6C` Shell 管理协议与特权 fd 注入 + Layer V2 `input_rect`/Overlay 外部点击 dismiss；`GUI-6D` 三形态 Shell + 统一 Launcher/Overview/Control Center | **已闭环**（2026-12-27）：`GUI-6C`（`WM_CAP_SHELL_MGMT`、特权 FD 注入、Layer V2 交互）与 `GUI-6D`（`/bin/wm_shell`，退役旧 `user/desktop/`，三形态 chrome、统一浮层与 Shell 03 对齐）；详情见 [`docs/gui/gui.md`](gui/gui.md) 与 [`changelog.md`](changelog.md#2026-12-27) |
| **M3 核心系统应用产品化** | `GUI-6E` Terminal & Monitor 多实例与 M3 主题化；`GUI-6F` 独立进程版 Files 与 Packages | **GUI-6E**：已实施（Terminal/Monitor 接入 M3 四色种子 + Dark/Light 主题、`--seed`/`--dark`/`--light`/`--instance`、`OS01_THEME_SEED`/`OS01_THEME_DARK` 环境变量传递、Monitor 3-Tab 视图切换与热键、`wm_shell` 启动透传），并通过 `audit_libc_api`、`check-test-catalog`、`test_gui6e_terminal_monitor`（ASan+UBSan）、`test_monitor_wm_format` 及双架构 `clang -fsyntax-only`（完整 `test-host` / 双架构链接 / PIE 审计 / QEMU 验收待具备完整包缓存与 Clang 16+ 的宿主环境复跑）；**GUI-6F**：已实施（独立进程 `/bin/files` 文件管理器与 `/bin/packages` 软件包管理器，双架构动态 PIE 构建与 `audit_user_pie` 通过，新增 `test_gui6f_files`、`test_gui6f_packages` 与 6 场景黄金回归 `tools/tests/test_gui6f_golden.sh`，详情见 [`docs/gui/gui.md`](gui/gui.md) 与 [`changelog.md`](changelog.md#2026-12-28)） |
| **M4 系统设置 + 端到端验收** | `GUI-6G` Settings + 系统服务桥接 + `/bin/setscale` 联动；`GUI-6H` 双架构 QEMU + RPi 5 7" 回归与性能验收 | **GUI-6G**：已闭环（共享 `desktop_config`/`sys_service`、`/bin/settings` 四板块三形态 M3 客户端、`wm_shell` Control Center 服务桥接与配置热同步、双架构构建/PIE 审计与 4 场景黄金 PPM 回归）；**GUI-6H**：双架构 QEMU/Golden/PIE 已验收（2026-12-29：`audit_libc_api`、`check-test-catalog`、5 套 23 场景黄金 PPM、双架构 13 ELF `--allow-dynamic` PIE 审计、x86_64 `wm`/`terminal-wm`/`gui-desktop` 与 aarch64 `test-aarch64-wm`/`test-aarch64-terminal-wm` SMP=1/2 全绿，修复 `gui_desktop_test.py` 陈旧 `windows==4`/`work_top==32` 断言；`test-host` 246/247，仅非 GUI `test_unwind_aarch64` 失败），待 RPi 5 7" 真机验收 |

**统一工程门禁（每个 GUI-6 专题必过）**：`python3 scripts/audit_libc_api.py --audit`；`make PROFILE=x86_64-clang check-test-catalog test-host`；`x86_64-clang`/`aarch64-clang` 完整构建；`python3 tools/tests/audit_user_pie.py --machine aarch64`；`config/rootfs.mk` 与 `mk/components/image.mk`（`rootfs.product.manifest`）同步校验；`tools/wm-viewer` 无头 PPM 黄金回归。
**架构约束**：`user/wm` 是窗口状态单一真源；`user/wm_shell` 为三形态 Shell；Terminal/Monitor/Files/Packages/Settings 为独立 WM 客户端；`libgfx`/`libgui`/`user/wm` 核心渲染零浮点、4/8 字节自然对齐、无 PIE 非法重定位；`GUI_SURFACE_BUDGET_BYTES = 16 MiB` per-process，Overlay 按需创建/关闭释放，OOM 返回 `NULL` 平稳降级。
**明确推迟至 `GUI-7` 及后续**：中文输入法（IME）、屏幕虚拟键盘、图形化代码编辑器（Editor）、运行时动态莫奈取色算法、运行时高斯模糊效果（`GUI-7` 核心里程碑 `7A`–`7D` 先聚焦声明式 UI 框架与 MD3 控件库，上述重型能力作为 `GUI-7` 之后的扩展项按需承接）。

## DISP-1：2D 显示呈现加速与双架构 SIMD 光栅化

> 定位：与 `GUI-7` 并行解耦的 2D 显示呈现与光栅化加速专题；前置：`GUI-6E`、`x86_64` 默认 `virtio-gpu-pci`（`87b0ae9a`）。
> 目标：在不引入 Virgl3D / Venus / Mesa 重型 3D 驱动栈的前提下，从「`virtio-gpu` 2D 显示呈现」与「`libgfx` 双架构 SIMD 软光栅化」两层补齐 2D 性能，同时覆盖 QEMU 双架构与物理机（RPi 5 / x86 UEFI）。

### 里程碑（DISP-1A–1B）

| 里程碑 | 子专题 | 当前状态 / 剩余范围 |
|--------|--------|---------------------|
| **DISP-1A 呈现链路加速** | 双架构 `virtio-gpu-pci` 对齐 + 脏区提交 / 硬件光标 / 双缓冲 | 已完成（`docs/superpowers/specs/2026-12-28-disp-1a-virtio-gpu-accel-design.md`）：双架构（`x86_64` + `aarch64`，含无 GOP 启动自举与 `AARCH64_QEMU_DISPLAY=virtio-gpu-pci`）支持 `virtio-gpu-pci`；补齐 `/dev/fb` 与 `/dev/gfx0` 扩展 ioctl（能力查询、脏矩形批量提交、双缓冲翻页防撕裂、动态分辨率事件轮询及 `cursorq` 硬件光标平面）；`libgfx` 与 `user/wm` 接入硬件光标零底图重绘并在无硬件光标后端保留自动软件降级，`bochs-display` / RPi 5 / Golden 零回归 |
| **DISP-1B 光栅化 SIMD 加速** | `libgfx` SSE2（`x86_64`）与 NEON（`aarch64`）2D 热路径 | 待 Spec/实施：为 `fill_rect`、`blit_opaque`、`blit_argb_alpha`（Porter-Duff `src-over`）、`draw_glyph_alpha`（TTF 抗锯齿字形混合）及圆角矩形内部填充补齐双架构 SIMD 快路径；保留标量参考实现，在 `test-host` 中建立标量 vs SIMD 逐像素等价断言与微基准对照 |

**统一工程门禁**：`python3 scripts/audit_libc_api.py --audit`；`make PROFILE=x86_64-clang check-test-catalog test-host`；`x86_64-clang`/`aarch64-clang` 内核、UEFI 与用户态构建 + `audit_user_pie.py`；既有 GUI-6B/6D 无头 PPM Golden 哈希 100% 一致；双架构 QEMU E2E 验证 `virtio-gpu-pci` 脏区提交与硬件光标。
**架构边界**：`virtio-gpu` 2D 仅负责呈现加速（DMA 脏区提交、硬件光标、翻页与动态分辨率），像素光栅化统一由 `libgfx` 承担；明确不引入 `virtio-gpu-gl-pci`（Virgl3D/Venus）与重型 3D 着色器栈。

## GUI-7：现代化 MD3 控件库与声明式 UI 框架

> 定位：接续 `GUI-6` 的应用层 UI 基础设施专题；前置：`GUI-6E`、`FONT-1`（`gfx_font` TTF 矢量字体管线）、`OSREF-2`（`wm.ipc` v2）。
> 目标：提供纯 C11 共享库 `libui.so`，采用「混合声明式 API（C11 作用域宏描述树）+ 帧级 Arena 分配 + ID 索引持久化交互状态池 + Command List 脏矩形 Diff」架构，消除新增程序重复适配 MD3 主题与手绘控件的样板代码，天然适配 Desktop / Compact / Mobile 三形态与 HiDPI 缩放。

### 里程碑（GUI-7A–7D）

| 里程碑 | 子专题 | 当前状态 / 剩余范围 |
|--------|--------|---------------------|
| **M1 主题单一真源** | `GUI-7A` MD3 Theme Token 单一真源 + `wm.ipc` 主题广播 + WM SSD 策略解耦 | **已闭环**（[spec](superpowers/specs/2026-12-29-gui-7a-theme-broadcast-design.md) / [plan](superpowers/plans/2026-12-29-gui-7a-theme-broadcast.md)）：锁定四库架构边界（`libgfx` / `libinput` 已独立拆分 / `libwm` / `libui`，`libgui` 冻结待退役）；新建 `libui/` 交付零依赖 `libui_theme.a`（`<ui/theme.h>`）；`wm.ipc` 新增 `WM_CAP_THEME`、`WM_REQ_SHELL_SET_THEME` 与 `WM_EVT_THEME_CHANGED`；`user/wm` 抽离 `wm_ssd_style_t` 解耦 SSD 渲染策略且不链接 `libui_theme.a`；`wm_shell` 推送 MD3 SSD 参数、`terminal` 接入实时换肤热重载；双架构库/PIE 构建、`test-archive-audit`、`test-wm-proto-idl` 与宿主回归全量通过 |
| **M2 声明式框架内核** | `GUI-7B` `libui.so` 内核、纯整数 Flexbox 布局与脏区 Diff | 待 Spec/实施：实现帧级 Arena 节点分配器（零 `malloc`/`free` 碎片）、C11 作用域宏声明式 DSL（`UI_ROW`/`UI_COLUMN` 等）、纯整数 Flexbox 布局引擎（`Fixed`/`Fit`/`Grow`/`Percent` + `gfx_font` 文本折行度量 + 三形态响应式断点）、ID 索引持久化交互状态池（`hovered`/`active`/`focused`/`scroll`）、Command List 脏矩形 Diff 输出最小 `dirty_rect`，以及 `UI_CUSTOM_CANVAS` 自定义画布逃生舱 |
| **M3 MD3 黄金控件集** | `GUI-7C` 核心 MD3 控件、虚拟列表、文本输入与 `/bin/ui_gallery` | 待 Spec/实施：实现首批 80/20 高频控件——交互类（`Button` 四变体/`IconButton`/`Switch`/`Checkbox`/`Radio`/`Slider`/`Chip`）、容器与导航类（`Card`/`ListItem`/`TopAppBar`/`NavigationRail`/`NavigationBar`/`Tabs`/`ScrollView`/`UI_VIRTUAL_LIST`/`Dialog`/`Popover`）、输入类（单行 UTF-8 `TextField`，接入 `WM_CAP_CLIPBOARD` 剪贴板）；内置统一键盘焦点环（`Tab`/`Shift+Tab`）与方向键导航；交付回归展厅 `/bin/ui_gallery` |
| **M4 真实应用迁移** | `GUI-7D` 原生应用迁移验证与双架构 QEMU E2E | 待 Spec/实施：使用 `libui.so` 迁移或新建 1~2 个高频原生应用（如 `Settings` / `monitor` 或 `wm_shell` Overlay 面板），以真实业务反哺并冻结 `libui` v1 API；验证样板代码收敛、运行时 SHM 占用与双架构交互/换肤回归 |

**统一工程门禁（每个 GUI-7 专题必过）**：`python3 scripts/audit_libc_api.py --audit`；`make PROFILE=x86_64-clang check-test-catalog test-host`；`x86_64-clang`/`aarch64-clang` 完整构建与 `audit_user_pie.py`；`config/rootfs.mk` 与 `mk/components/image.mk`（`rootfs.product.manifest`）同步校验；`libui` / `ui_gallery` 无头 PPM 黄金回归；`GUI-7D` 补齐双架构 QEMU E2E。
**架构约束与边界**：保持 `poll()` 事件驱动重绘（零 60fps 空转）；核心布局与渲染保持纯整数确定性以消除跨架构 Golden 抖动；与 `DISP-1` 通过「`dirty_rect` 输出 + `libgfx` 绘制」完全解耦；严守 `GUI_SURFACE_BUDGET_BYTES = 16 MiB` per-process；克制 60fps 涟漪动画（以 MD3 静态 State Layer 为主）；不引入脚本引擎或 GC 运行时；终端/实时波形等特化视图通过 `UI_CUSTOM_CANVAS` 嵌入。IME、屏幕虚拟键盘、图形化代码编辑器、运行时莫奈取色与高斯模糊作为 `GUI-7` 之后的扩展项。

## OPI6P：Orange Pi 6 Plus（CIX P1 CD8160）真机硬件适配

> 硬件基线：[`superpowers/reports/2026-12-29-orangepi6plus-uefi-hardware-info.md`](superpowers/reports/2026-12-29-orangepi6plus-uefi-hardware-info.md)（`BiosV1.4-W20260130-97268c4c`，EDK II UEFI v2.70，纯 ACPI 无 DTB，12 核 `CIX P1 CD8160`，16 GB LPDDR5）。
> 目标：替代已损坏退役的 Radxa Dragon Q8B，作为主力 AArch64 UEFI/ACPI 物理验证平台，分 4 个垂直切片达到与 Raspberry Pi 5 同等的硬件适配度（内核自举 + 12 核 SMP/GICv4 + UEFI GOP GUI + USB 键鼠/存储/板载 TF + 有线网卡/SSH + 温控与优雅关机）。

### 里程碑（OPI6P-M1–M4）

| 里程碑 | 子专题 | 当前状态 / 剩余范围 |
|--------|--------|---------------------|
| **M1 平台底座与最小启动闭环** | `OPI6P-M1` 平台配置、`0xA8000000` 布局、`DBG2` 串口、`IORT` 两跳、`MCFG` 多区间 | 待 Spec/实施：新增 `AARCH64_PLATFORM=opi6plus` / `UEFI_BOOT_PLATFORM_OPI6PLUS`，将 `AARCH64_BOOT_BLOCK_BASE` 设为 `0xA8000000`（避开 `0xA0000000–0xA7FFFFFF` Reserved 空洞，沿用 `AARCH64_BOOT_MAP_END=0xC0000000`）并解耦 `arch_platform_name()`；`boot/uefi/arch/aarch64/acpi_early.c` 与 `shared/src/acpi_parse.c` 补齐 `DBG2` 搬运与解析（`0x040D0000` PL011，`SPCR` 默认关闭时的 fallback）；`parse_iort()` 补齐 `Type 2 (RC) -> Type 4 (SMMUv3) -> Type 0 (ITS)` 两跳 ID 映射；`kernel/arch/aarch64/bus/pci.c` 的 `find_ready_root()` 改为按 `(domain, bus)` 匹配以支持同 `Segment 0` 下 `Bus 0x30–0x4F` 与 `0x60–0x7F` 双非连续 ECAM 区间；实机验证 12 核非递增 MPIDR（`0xA00/0xB00/0x000..0x900`）+ GICv4 256 KB stride + UEFI GOP（`0x84800000`, `1920×1080`）+ PSCI SMC 关机重启与 `SOC Watchdog`（`0x16003000`）安全处理 |
| **M2 USB xHCI 与存储/键鼠闭环** | `OPI6P-M2` 补采 `DSDT`/`SSDT` + `sky1_xhci`（DWC3）+ 键鼠/U 盘/板载 TF | 待 Spec/实施：通过 Linux 或带存储的 UEFI Shell 补充导出 `DSDT`/`SSDT`，锁定 10 个 DWC3 xHCI 控制器（`CIXH5010`）`_CRS` MMIO/IRQ 与 PCIe `_CRS`/`_PRT`；参考 `q8b_xhci.c` 实现 `sky1_xhci` 接入共享 `kernel/driver/xhci_platform.c`；实机验证 USB 键鼠（HID）、USB Hub 热插拔、U 盘与板载 Genesys USB 读卡器（`05e3:0761`）TF 卡 ext2 rootfs 启动挂载 |
| **M3 有线网卡与 SSH 闭环** | `OPI6P-M3` 双 Realtek RTL8126 5GbE（`10ec:8126`）驱动 + SMMUv3 核查 + lwIP/SSH | 待 Spec/实施：新增 PCIe `rtl8126` 驱动（主动使能 `00:31:00.0`/`00:61:00.0` 及上游桥 `00:30:00.0`/`00:60:00.0` 的 Memory Space 与 Bus Master，接入 GICv3 ITS MSI/MSI-X 与 64-bit DMA 描述符环，按实机链路稳定性决定是否内嵌开源 `rtl_nic` 微码）；确认 UEFI `ExitBootServices` 后 SMMUv3（`0x0B010000`）处于 bypass/无中断风暴状态；接入 `kernel/net/device.c` + lwIP，实机验收 DHCP、`wget`/`curl` 与 Dropbear SSH 登录 |
| **M4 温控、风扇与 RPi5 齐平验收** | `OPI6P-M4` ACPI/SCMI 温控、`cix-ec-fan` 风扇与 Workbench 真机回归 | 待 Spec/实施：基于 `DSDT` 为 `kernel/arch/aarch64/cpu/thermal.c` 新增温控后端（优先 uACPI `ThermalZone._TMP`，若无则评估精简 SCMI Mailbox）并接入 `/bin/monitor`；按需通过 EC/ACPI 接入 `cix-ec-fan` 至 `/dev/fan0` + `user/fand`；完成 GUI Workbench（`wm` + `wm_shell` + `terminal` + `monitor`）与 5 阶段优雅关机真机回归 |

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
- **优先级节奏**：下一阶段重点推进 `OSREF-2`（①/② 已闭环，剩余 ③ 虚拟控制接口）；随后结合实机调优需求推进 `OSREF-6` / `OSREF-5`，以及安全深化项 `OSREF-1`。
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

## 近期闭环索引（2026-12-22 ~ 2026-12-27）

完整「做了什么 / 关键结论 / 验证」见 [`changelog.md`](changelog.md)；此处只列条目名。窗口外的更早条目同样可在 changelog 中查到。

| 闭环项 | 日期 | 详情 |
|--------|------|------|
| **`libgfx` 依赖 `libm` 契约闭环与过时零浮点审计清理**（移除 `scripts/audit_libm_asm.py` 与 `test-libm-asm`；`libm` 新增 `cos`/`acos`/`pow` 至 19 符号并补齐 glibc ULP 对拍；`libgfx/gfx_ttf_stb.c` 清除全部手写 `gfx_stb_*` 改用 `<math.h>`；12 个 `user/*/app.mk`、`qemutests/gui_build_audit.py` 与 `hosttests/mk/terminal.mk` 对齐 `-lm`） | 12-27 | [libc](libc/libc.md#4-libm) · [gui](gui/gui.md) |
| **路线图清理（2026-12-27，GUI-6 M1/M2 闭环）**：移除 `GUI-6A`–`GUI-6D` 已完成任务与 GUI-6A Phase 表，GUI-6 未完成项 8→4（余 `GUI-6E`–`GUI-6H`），P5 计数 5→4；基准更新至 `89dbacb2`；同步 gui/gui6/testing/libc/driver/changelog 文档 | 12-27 | [changelog](changelog.md#2026-12-27) |
| **GUI-6D：三形态 M3 Shell（`/bin/wm_shell`）与统一 Launcher / Overview / Control Center 闭环**（`user/wm_shell/` 替代并退役 `user/desktop/`；单特权连接 + 非重入意图队列；Desktop/Compact/Mobile 三形态 chrome 与三形态浮层、16 MiB SHM 预算与 OOM 降级；Shell 03 Desktop/Dock/Control Center 对齐；6 场景 M3 黄金 PPM 与双架构构建门禁） | 12-27 | [`docs/gui/gui.md`](gui/gui.md) · [`changelog`](changelog.md#2026-12-27) |
| **GUI-6C：Shell 管理协议、特权 FD 注入与 Layer V2 交互增强闭环**（`WM_CAP_SHELL_MGMT` + `WM_REQ_SHELL_*`/`WM_EVT_SHELL_*` IDL 消息；`socketpair` 特权 FD 注入与普通/TCP 连接防提权；`WM_REQ_SET_INPUT_RECT` 局部命中与 Overlay `AUTO_DISMISS` 成对吞并按键；`libwm`/`libgui` 客户端接口与宿主回归） | 12-27 | [changelog](changelog.md#2026-12-27) · [spec](superpowers/specs/2026-12-27-gui-6c-shell-protocol-design.md) |
| **GUI-6B：WM 正交状态机、三形态布局、Material 3 SSD 与全局快捷键闭环**（`WM_STATE_*` 扩展、`FLOATING/MAXIMIZED/TILED_*/FULLSCREEN` + `minimized`；Desktop/Compact/Mobile 响应式布局；M3 + Fluent 8 dp 圆角 SSD 与受控 `libgfx` 桥接；`GUI_MOD_*SUPER` 与全局热键引擎；3 场景无头 M3 黄金 PPM） | 12-27 | [changelog](changelog.md#2026-12-27) · [spec](superpowers/specs/2026-12-27-gui-6b-wm-upgrade-design.md) |
| **GUI-6A：Material 3 视觉底座与 `/bin/gui_gallery` 闭环**（`gfx_tokens` 8 色板 / 全整数排版；AA 圆角/胶囊/九宫格阴影与圆角裁剪；22 图标 Alpha Mask + 500 字 CJK 子集；`libgui` 13 个 Material 3 组件与 16 MiB Overlay 池；`/bin/gui_gallery` 4 场景黄金回归） | 12-27 | [changelog](changelog.md#2026-12-27) · [spec](superpowers/specs/2026-12-26-gui-6a-material3-design.md) |
| **POSIX 作业控制闭环（P5）**（`TASK_STOPPED` 进程组停滞/恢复状态机、孤儿进程组 `SIGHUP+SIGCONT`、`waitpid(WUNTRACED\|WCONTINUED)`、TTY/PTY `VSUSP` 与后台 `SIGTTIN`/`SIGTTOU`/`TOSTOP`、`/bin/os01-sh` `&`/`jobs`/`fg`/`bg`；双架构 QEMU + `KERNEL_LOCKDEP=1` PTY E2E 与夜间 CI suite） | 12-27 | [report](superpowers/reports/2026-12-27-job-control-report.md) · [signal](signal/signal.md#信号侧缺口汇总roadmap-p5) |
| **`OSREF-2` ③：工作台虚拟控制节点闭环（`OSREF-2` 全部闭环）**（`/dev/wm/resize` 与 `/dev/wm/clipboard` 固定宽度事务队列、kqueue I/O 与合成器所有权绑定；`/bin/wmclip` 流式剪贴板工具；双架构 `wm`/`terminal-wm` E2E 与 lockdep 矩阵全绿） | 12-27 | [report](superpowers/reports/2026-12-27-osref-2-wm-control.md) · [changelog](changelog.md#2026-12-27) |
| **`OSREF-5` ①：零锁 Per-CPU 二进制事件追踪与 `/proc/trace` 双架构实采闭环**（`KERNEL_EVENT_TRACE=1` 每核无锁事件环、调度/IRQ/TLB/futex/WM 埋点、Chrome Trace JSON 导出与 `scripts/trace_to_perfetto.py`；`test-event-trace` 双架构验证） | 12-27 | [report](superpowers/reports/2026-12-27-osref-5-percpu-events-report.md) · [fs](fs/filesystem.md) |
| **GICv2 Group 0 / NS Group 1 交接取证（RPi5 侧）闭环**（VideoCore + WoR UEFI v0.3 `RPI_EFI.fd`，GICv2 `SecurityExtn=1`、`GICD_TYPER=0xfc69`、`PIDR2=0x2b`；NS 写 `GICC_PMR=0xff` 读回 `0xf0`，每核 target `0x1/0x2/0x4/0x8`、`GICC_CTLR=1`；4 核 CNTP 每核 ~100 Hz、BSP↔AP1..3 双向定向 SGI4 `handler_hits=1` 且完整 `IAR/EOIR` 匹配、PL011 RX 经 MSI-X SPI intid=161 两次 TTY 消费；物理 SError 注入单列 Parked） | 12-27 | [changelog](changelog.md#2026-12-27) · [arch](arch.md#aarch64-serror-与-gicv2-phase-22026-11-21) · `test-results/rpi5-gicv2/` |
| **路线图清理（2026-12-27，GICv2 交接取证）**：移除 P2 真机阻断「GICv2 Group 0 / NS Group 1 交接取证」行与子节，P2 未完成项 3→2；物理 SError 注入移入 Parked；同步 arch/changelog 文档 | 12-27 | [changelog](changelog.md#2026-12-27) |
| **aarch64 SSH 登录验证闭环**（`test-aarch64-ssh`：`IMAGE_SET=ssh` 离线校验含 `/bin/dropbear` 且无内嵌凭据；私有 scratch 仅注入临时 ed25519 `authorized_keys`；QEMU hostfwd `127.0.0.1:2222 -> :22` 下 root 公钥登录成功，远程 shell/`uname -a` aarch64/`/proc/1/status` `Name: init`/`Pid: 1`/运行时 `dropbear_ed25519_host_key` 生成与 Dropbear inittab 启动项全绿；源镜像 SHA-256 前后一致） | 12-27 | [report](superpowers/reports/2026-12-27-aarch64-ssh-login.md) · [net](net/network.md) |
| **`CURL-5`/`CURL-6`：双架构 TLS/HTTPS QEMU 验收闭环**（`test-curl-tls` 独立入口；宿主双 CA 四证书 TLS 1.2 夹具；`/bin/curl` 验证 `--version` mbedTLS/HTTPS、HTTP 回归、默认 CA/`--cacert` 成功及未知 CA/主机名不匹配/过期证书 rc=60 且无请求；`user/test_curl_tls` 最小 mbedTLS 探针经目标 `-lmbedtls` 链接验证 PSA/`getrandom`/PEM CA/RTC 与 verify flags `0x08`/`0x04`；x86_64/aarch64 PASS，登记 `curl-tls-x86_64`/`curl-tls-aarch64` 夜间 suite 与 CI） | 12-27 | [report](superpowers/reports/2026-12-27-curl-5-6-tls-qemu.md) · [net](net/network.md) |
| **`OSREF-2` ①：声明式 `.ipc` IDL 与 `wm_proto` 三端统一重构**（`scripts/gen_ipc.py` + `libwm/proto/wm.ipc` 28 条消息 SSOT 生成 wire/client/server 编解码与 `libwm_server.a`；`libwm`/`user/wm`/`tools/wm-viewer` 迁移到 `wm_proto_dispatch_req()`/`dispatch_evt()` 回调表；`check-wm-proto` 与双架构 `test-wm-proto-idl` 静态门禁） | 12-26 | [changelog](changelog.md#2026-12-26) · [spec](superpowers/specs/2026-12-26-osref-2-wm-ipc-idl-design.md) |
| **`DYNLINK-M1`–`M4` 动态链接器演进全量闭环**（搜索路径与 `DT_GNU_HASH`/`(dev,ino)` 去重/动态 DSO 表 256 上限；`ABS64`/`COPY`/`IRELATIVE`/`PT_GNU_RELRO`/`DT_INIT_ARRAY`/`DT_FINI_ARRAY` 与 `__cxa_atexit`；`dlopen`/`dlsym`/`dlclose`/`dladdr`/`<dlfcn.h>`/空 `libdl.a`；统一 `os01_tcb_t` 与双架构共享库 TLS/DTV/`R_AARCH64_TLSDESC`；宿主 `test_ldso_units`/`test_elf_load_4k` 与双架构 `systest` `exec_dyn_m1..m4` 全绿） | 12-26 | [changelog](changelog.md#2026-12-26) · [syscall](syscall/syscall.md#动态链接器t1t2t3t4-已闭环双架构) |
| **`OSREF-3`：ext2 写乱序与挂载中拔盘崩溃一致性深化闭环**（`crash_disk` M4 脚本化回放与 flush/write `-EIO` 故障注入；`ext2` 单扇区原位改名与增长 barrier→inode→size 发布序；`test_ext2_bcache_suite` 覆盖 9 类 M4 工作负载与挂载中拔盘矩阵，`ext2_fsck_checker` + 离线 `e2fsck -fn` 双检；双架构 `KERNEL_LOCKDEP=1` USBHP-5 5d/5e RW 改名拔盘恢复 PASS） | 12-26 | [report](superpowers/reports/2026-12-26-osref-3-ext2-hot-unplug.md) · [fs](fs/filesystem.md) |
| **`OSREF-2` ②：分层表面、工作区与独立壁纸客户端**（`WM_CAP_LAYERS` + `WM_REQ_CREATE_LAYER_SURFACE`，`BACKGROUND`/`NORMAL`/`TOP`/`OVERLAY` 层叠裁剪与 `exclusive_zone` 工作区；`/bin/wm_wallpaper` 拆为独立客户端；双架构 WM/terminal-wm E2E 覆盖独立壁纸、焦点层叠与远程 `wm-viewer` 兼容） | 12-25 | [changelog](changelog.md#2026-12-25) · [spec](superpowers/specs/2026-12-25-osref-2-wm-layers-design.md) |
| **`CURL-2`：双架构同步 IPv4 DNS 验收闭环**（隔离 QEMU DHCP/ARP/DNS 夹具与 `test-curl-dns` 入口；libc `getaddrinfo()` 覆盖 IPv4 字面量/A 记录/NXDOMAIN/无应答超时，双架构 testd schema-v2 PASS，登记 `curl-dns-x86_64`/`curl-dns-aarch64` 夜间 suite） | 12-25 | [report](superpowers/reports/2026-12-25-curl-2-ipv4-dns.md) · [testing](testing/suites.md) |
| **CURL-3/4 闭环与 curl/mbedTLS 集成**（os01-packages PR #3 merge `00a792f` 合入 curl 8.24.0 static PIE 配方与双架构 HTTP/1.1 CLI 验收、目标依赖摘要锁定与缓存键、mbedTLS PSA Crypto/FS_IO/getrandom 配置；PR #4 merge `7a6fa18` 合入 HTTPS 后端与 `ca-certificates`；OS01 compat 镜像纳入 `/bin/curl` 与默认 CA bundle（`2c26c7cf`）；`CURL-5`/`CURL-6` 于 2026-12-27 闭环） | 12-26 | [net](net/network.md) · [changelog](changelog.md#2026-12-26) |
| **`/proc` 完善闭环**（新增 `/proc/<pid>/stat` 与 `/proc/<pid>/cmdline`——`exec` 时序列化 `argv`、fork 继承；`/proc/<pid>/status` 补齐 `UTimeTicks`/`STimeTicks` 与 `SigPnd`/`SigBlk`/`SigIgn`/`SigCgt`；`cmdline` 置于 `task_t` 尾部以保持 x86 `#PF` 汇编偏移不变；宿主 `test_procfs_suite` 与双架构 QEMU `systest` 全绿） | 12-25 | [syscall](syscall/syscall.md#文件系统接口缺口) |
| **`clone/pthread` 剩余项闭环**（Linux 兼容 `SYS_clone` nr 56 支持 `CLONE_VM\|CLONE_FILES\|CLONE_SIGHAND\|CLONE_THREAD` 与 `CLONE_SETTLS`/`CLONE_PARENT_SETTID`/`CLONE_CHILD_SETTID`/`CLONE_CHILD_CLEARTID`，复用 `sched_clone_thread` 路径并保留 fork 等价分支；libc 补齐 `pthread_rwlock_*`、`pthread_barrier_*`、`pthread_atfork`、`libc/unistd/fork.c` 与 `<semaphore.h>` 无名 POSIX 信号量 `sem_*`；`test_compat_linux`、双架构 `audit_libc_api` 与 QEMU `systest` 全绿） | 12-25 | [syscall](syscall/syscall.md#进程与线程模型缺口) · [libc](libc/libc.md#5-已知限制) |
| **`OSREF-4`：UDM 设备托管资源（`devres`）与宿主机驱动沙箱 Phase 1–4 全量闭环**（`kernel/device/devres.c` LIFO 托管资源核心与 `udm_sandbox` 宿主沙箱；Phase 2 `devm_quarantine_retain_*` 隔离保留、`devm_mmio_map` 与 PCI 托管 IRQ/MMIO 接口；Phase 3 `pvpanic`/`ahci`/`e1000`/`virtio_pci`+`virtio_net_pci` 全量迁移；Phase 4 `virtio_blk`/`xhci_platform`/`rp1_xhci`/`q8b_xhci`/`rp1_eth`/`q8b_sdhci`/`q8b_fan`/`xhci_hid` 迁移，达成 UDM 驱动 `devres` 全覆盖；15 组宿主测试、`HOST_SANITIZE=1` 与双架构 QEMU E2E 全绿） | 12-24 ~ 12-25 | [changelog](changelog.md#2026-12-25) |
| **ACPI uACPI 7.0.0 AML-1–4 集成闭环**（引入 `thirdpart/uacpi` 子模块；双架构 OSL、`ksem_t`/`ksleep_ms`、CPU0 绑定 `acpi_wq`、独立 VA 映射与 PCI 8/16-bit RMW；AArch64 UEFI 透传 `FACP`/`DSDT`/`SSDT` 并启用 `HW_REDUCED_ACPI`；x86_64 `_PRT` 路由、`_S5` 关机与 FADT 重启、`MAX_GSI=64` + `IRQF_SHARED` 共享 SCI、电源键固定事件与 GPE 终态；宿主/QEMU 双架构 E2E 与 Ryzen 7845HX 实机回归清单落地） | 12-24 ~ 12-25 | [changelog](changelog.md#2026-12-25) · [acpi-aml-hw-regression](driver/acpi-aml-hw-regression.md) |
| **USB 热插拔完整支持（`USBHP-1`–`USBHP-5`）闭环**（控制器级事件队列与 `/dev/usb` 安全生命周期；HID 键鼠重连与多级 Hub 拓扑；MSC U 盘运行期安全热插拔；xHCI 中断驱动化与轮询回退；`SYS_mount`/`SYS_umount2` 动态挂载与 RPi5 实机回归归档） | 12-23 ~ 12-24 | [changelog](changelog.md#2026-12-23) · [usb-hotplug-hw-regression](driver/usb-hotplug-hw-regression.md) |
| **`OSREF-0`：`os01_pledge` v1 实现**（`SYS_pledge=100` 与 `OS01_PLEDGE_{STDIO,PATH_OPEN,ALL}` 单向收紧 ABI、进程级共享与 fork/exec 继承、原生与 Linux 兼容入口共用策略门禁；8 组宿主测试、x86_64 `systest` total=184 passed=183 failed=0 skipped=1（含 `pledge_path_open` 与 `pledge_linux_abi_compat`）与 aarch64 `systest` total=162 passed=161 failed=0 skipped=1（含 `pledge_path_open`）的完整镜像 QEMU E2E 全绿） | 12-23 ~ 12-26 | [changelog](changelog.md#2026-12-26) · [pledge spec](superpowers/specs/2026-12-22-syscall-pledge-design.md) |
| **wm-viewer 窗口外观**（SDL2 前端改为无边框窗口自绘客户端装饰：24px 标题栏 + 2px 边框，四角统一直角，对齐 `user/wm` SSD；标题栏拖动/关闭、右下角缩放握柄与内容坐标换算；headless 像素输出与 `wm_proto`/guest 零改动；宿主 `test_wm_tcp` 覆盖装饰布局与命中测试） | 12-26 | [changelog](changelog.md#2026-12-26) · [gui](gui/gui.md) |
| **测试框架 Schema v2 全量迁移与防漂移门禁收口（TEST-3，已闭环）**：完成 M1–M10 全量迁移：全量 QEMU runner 切至 `MachineSession` 与 `RunReport(schema_version=2)`（M1–M5）；`user/systest`（188 用例 `.systest_cases`）、`kernel/selftest`（`.ktest_cases`）与 `hosttests/cases/test_*.c`（222 文件 `HOST_CASE`）三层自注册收口（M6–M8）；`scan_tests.py` 场景反向派生与 670/670 目录条目全量绑定 581 条 schema-v2 场景（0 空 `scenarios`、0 缺失 `distinct_risk`，M9）；`assertion_policy_audit.py` 与 `scan_tests.py` 启用 fail-closed 防漂移门禁并退役旧注册路径（M10） | 12-25 | [testing-policy](testing/testing-policy.md#93-schema-v2-全量迁移与防漂移门禁test-3已闭环) |
| **测试套件合并与去宏化（TEST-2，进行中）**：完成两阶段 `ktest_config_init_early()` + AArch64 `boot_ext` TLV、`.ktest_cases` 调度器、`OS01_USERSPACE_TEST=1`、`console-scrape-legacy` 豁免清零（0 条）；彻底迁移并删除 37 个编译期故障宏（`ARCH6_FSSTRESS_TEST` 并入 userspace-test 镜像、`TERM_PRESENT_TEST` 退役；`CAPACITY_TEST`/`FB_RESOLUTION_TEST` 为记录理由的显式例外）；删除 `config/test-bridge.json` 并迁移 226/226 legacy 条目；落地 `HOST_CASE` 聚合套件，harness 单测 84 模块并入 14 个域套件、5 个兼容宿主测试并入域套件、30 处重复对象编译去重；`audit-test-overlap`（617 场景 0 缺失 `distinct_risk`）与 628/628 目录条目场景绑定；`TEST_MANIFEST` 47→25；宿主手写规则 `link:` 元数据化 167 条（`framework: none` 字段）；当前 `hosttests/mk` 9,516 行、`hosttests/cases/test_*.c` 236、host 目录条目 240；尚余 Phase 4.5 二进制聚合（306→80–120）与 `.mk` `< 1,500` 行收口、终态全量回归 | 12-25 ~ 12-26 | [testing-policy](testing/testing-policy.md) |
| **`CURL-1`：IPv4 非阻塞 TCP connect 与 `getsockopt(SOL_SOCKET, SO_ERROR)`**（`a719eb35`：`socket_t.so_error` + `NETCONN_EVT_ERROR` 映射 `ECONNREFUSED`、重复 connect 守卫、一次性 `SO_ERROR`；`user/nettest.c` `tcp_nonblock` 探针覆盖成功/拒绝/超时，双架构网络 E2E 门禁） | 12-23 | [changelog](changelog.md#2026-12-23) |
| **`lseek` 声明归位到 `libc/include/unistd.h`**（`3b599987` 将声明从 `sys/stat.h` 迁出，`b8ca11fd` 清理 hosttest 重复 extern；配套 SDK/包锁同步） | 12-22 | [changelog](changelog.md#2026-12-22) |
| **路线图清理（2026-12-27，aarch64 网络栈）**：移除 aarch64 网络栈后续 / SSH 登录验证条目与章节，P2 能力齐平 3→2、总未完成 4→3；同步 net/testing/changelog 文档 | 12-27 | [changelog](changelog.md#2026-12-27) |
| **路线图清理（2026-12-27）**：移除 curl 专题（`CURL-5`/`CURL-6` 已闭环），基准更新至 `5a3ee222`；同步 net/syscall/testing/suites/changelog 等配套文档 | 12-27 | [changelog](changelog.md#2026-12-27) |
| **路线图清理（2026-12-26）**：移除已闭环 `DYNLINK-M1`–`M4` 专题章节与 P5 行、`OSREF-3` 行、`CURL-2`/`CURL-3`/`CURL-4` 行；`OSREF-2` 收窄为剩余 ③；基准更新至 `e11a88b6`；同步 syscall/libc/arch/net/testing/changelog 等配套文档 | 12-26 | [changelog](changelog.md#2026-12-26) |
| **路线图清理（2026-12-25）**：移除已完成主线 A/B、USB 热插拔、`OSREF-4`、ACPI `_PIC(1)`/`_PRT`、`CURL-1` 与 `lseek` 归位条目；同步更新配套底账与实机回归清单索引 | 12-25 | [changelog](changelog.md#2026-12-25) |
