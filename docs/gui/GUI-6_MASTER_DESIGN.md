# GUI-6: Craton Desktop Environment 总体设计方案

> 2027-01-01 注：本设计文档中涉及的 `libgui` 库、`/bin/gui_gallery` 与旧版 GUI-6 黄金回归均已退役删除；现行实现基于 `libgfx` + `libinput` + `libwm` + `libui`。下文保留设计历史。

## 1. 背景与目标
- **代码基线**：Craton OS01 `master @ 5a3ee222`（设计定稿；当前实现进度见 §4：`GUI-6A`–`GUI-6H` 已全部闭环，`GUI-6H` 7 寸屏真机回归与性能验收已于 2026-12-31 在 OPI6 Plus 上完成）。
- **交互定稿基准**：Shell 03 高保真原型（Material Design 3 主导 + Fluent Design 2 窗口 `8 dp` 小圆角，零背景模糊纯色层级渲染，面向 RPi 5 7" `1280×720 @ 150%` 逻辑 `853×480 dp` 与桌面/移动端三形态）。
- **文档职责**：作为跨会话防走偏总纲，锁定 `GUI-6A`–`GUI-6H` 所有细分 Spec 必须遵守的架构边界、视觉与交互契约、内存预算及工程门禁。
- **高保真原型参考**：[`docs/gui/craton/index.html`](craton/index.html)（独立 HTML，零外部依赖，Shell 03 交互与视觉基线）。

## 2. 架构边界与铁律（Non-Negotiable Invariants）

1. **窗口状态单一真源（Single Source of Truth）**
   - `user/wm` 唯一持有窗口生命周期、几何、Z-order、焦点、`mode`（`FLOATING / MAXIMIZED / TILED / FULLSCREEN`）与正交标志 `minimized`（最小化后恢复保持原布局模式）。
   - `user/wm_shell`（GUI-6D 起的三形态 Desktop Shell，取代旧 `user/desktop/`）只消费 WM 推送的窗口快照并发出管理请求，严禁自行维护第二套窗口列表。

2. **统一独立进程应用模型**
   - 废除旧 `user/desktop/desktop_apps.h` 的壳内应用模式（`GUI-6D` 已整体退役 `user/desktop/`）；Terminal、Monitor、Files、Packages、Settings 均作为独立 WM 客户端进程运行（支持多实例）。
   - `editor` 图标位在 6A 预留，但图形化代码编辑器明确推迟至 `GUI-7` 之后的扩展项。

3. **共享视觉令牌，禁止反向依赖**
   - 唯一规范共享令牌头文件为 `libgfx/gfx_tokens.h`（仓库扁平布局；色板数据单 TU 定义于 `libgfx/gfx_tokens.c`，安装至 `$(SYSROOT)/usr/include/`）。
   - `libgui` 与 `user/wm`（服务端窗口装饰 SSD）共同依赖 `libgfx/gfx_tokens.h`，`user/wm` 严禁引入 `libgui` 运行时。

4. **纯 C11 零浮点与双架构对齐**
   - `libgfx`、`libgui`、`user/wm` 核心渲染与布局路径禁止浮点运算（延续 WB-4 `gui_timing.h` 零浮点原则）。
   - 所有帧缓冲与共享内存结构保证 4 字节/8 字节自然对齐，满足 `aarch64` 严格对齐与 PIE 无重定位要求（`tools/tests/audit_user_pie.py --machine aarch64`）。

5. **零模糊纯色渲染与 16 MiB 表面内存预算**
   - 严禁运行时高斯模糊（Acrylic/Mica）；用 Material 3 五级 `surface_container*` 纯色层级 + 缓存式九宫格阴影表达景深。
   - `GUI_SURFACE_BUDGET_BYTES = 16 MiB` 为**单进程（per-process）**`libgui` `gui_surface_t` 分配池上限；WM 自身合成缓冲与 32 窗口上限独立管控。
   - ARGB32 表面内存账本：
     - `1280×720` 全屏表面 = `3.52 MiB`；`1440×900` 全屏表面 = `4.94 MiB`。
     - Desktop Shell 常驻表面（TopBar + Dock/Rail + Wallpaper/Desktop）约 `1.8 MiB`（`1280×720`）至 `2.4 MiB`（`1440×900`）。
     - **Overlay 按需分配**：Launcher、Control Center、Overview 采用 `gui_surface_t` 引用计数，**打开时创建、关闭时释放**，同一时刻最多激活 1 个 Overlay（瞬态增量 `<= 1.5 MiB`）。
     - **OOM 降级契约**：分配超出预算或 SHM/`mmap` 失败时，`gui_surface_create()` 返回 `NULL`，Shell/客户端平稳拒绝打开新弹窗或回退轻量提示，严禁导致 WM 或 Shell 崩溃。

6. **HiDPI 复用现有基础设施**
   - 统一复用现有 `OS01_SCALE` / `--scale` 与 `/bin/setscale`（`--wm` / `--osc` / `--tty` / `--all`），不另造平行缩放机制。

7. **Shell 权限与 Layer V2 协议安全（为 `GUI-6C` 锁定）**
   - `wm_proto` Shell 管理特权通道不依赖客户端自报，而由启动链路通过 WM 预打开的特权 fd 注入给受信任的 `user/wm_shell` 进程（`GUI-6D` 起；原设计术语为 `user/desktop`）。
   - Layer V2 补充 `input_rect`（支持局部命中）与 Overlay 外部点击自动 dismiss 语义，避免 Shell 拦截全屏输入。

## 3. 三形态布局与交互契约（与 Shell 03 严格对齐）

| 维度 | Desktop（`>= 1024 dp`） | Compact 7"（`600–1023 dp`，如 RPi 5 `853×480 dp`） | Mobile（`< 600 dp`） |
|---|---|---|---|
| 顶部栏 | TopBar `32 dp` | TopBar `32 dp` | Mobile StatusBar `36 dp` |
| 主导航 | 底部居中 Dock `54 dp` | 左侧 NavigationRail `68 dp` | 底部 NavigationBar `54 dp` |
| 桌面内容 | 壁纸 + 浮动/最大化/分屏窗口 | 壁纸 + 默认最大化/双栏分屏 | 仅放 Widget（时钟/Monitor），应用统一收进“所有应用” |
| “显示桌面/最近应用”按钮 | 统一为 **正在运行的应用概览（Overview）** | 同左 | 同左 |
| 悬浮窗安全区与间距 | 与 TopBar/Dock 保持 `8 dp` gap；控制中心在右下角 | 左避让 `68+8 dp`，上避让 `32+8 dp`，最大尺寸 `<= 769×432 dp` | 底部抽屉/全宽 Sheet（应用右上角设置按钮不联动控制中心） |
| 选中窗口外观 | 无黑色描边（默认 `focus_ring_dp = 0`），通过标题栏 `surface_container_high` 提亮 + Level-2 阴影区分焦点 | 同左 | 全屏单应用无边框 |

## 4. 八大专题与 4 个垂直切片里程碑（M1–M4）

> **实现状态（2026-12-31）**：M1（`GUI-6A` / `GUI-6B`）、M2（`GUI-6C` / `GUI-6D`）、M3（`GUI-6E` / `GUI-6F`）与 M4（`GUI-6G` / `GUI-6H`）已全部闭环；`GUI-6H` 双架构 QEMU/Golden/PIE 已于 2026-12-29 验收，7 寸屏真机回归与性能验收已于 2026-12-31 在 Orange Pi 6 Plus 上完成。实现总结与验证入口见 [`docs/gui/gui.md`](../gui/gui.md)，闭环记录见 [`docs/changelog.md`](../changelog.md)，路线图见 [`docs/roadmap.md`](../roadmap.md)。

| 里程碑 | 子专题 | 状态 |
|---|---|---|
| **M1（视觉底座 + 窗口管理升级）** | `GUI-6A`（Material 3 视觉系统 + `/bin/gui_gallery`）+ `GUI-6B`（WM 状态机、三形态布局、SSD 重构、全局快捷键） | ✅ 已闭环（2026-12-27） |
| **M2（协议闭环 + 三形态 Shell）** | `GUI-6C`（Shell 管理协议与特权 fd + Layer V2 增强）+ `GUI-6D`（三形态 `/bin/wm_shell` + 统一 Launcher/Overview/Control Center） | ✅ 已闭环（2026-12-27） |
| **M3（核心系统应用产品化）** | `GUI-6E`（Terminal & Monitor 多实例与 M3 主题化）+ `GUI-6F`（独立进程版 Files 与 Packages） | ✅ 已闭环（`GUI-6E` 2026-12-27 实施 / 2026-12-29 验收收口；`GUI-6F` 2026-12-28） |
| **M4（系统设置 + 端到端验收）** | `GUI-6G`（Settings + 系统服务桥接 + `/bin/setscale` 联动）+ `GUI-6H`（双架构 QEMU + 7 寸屏真机回归与性能验收） | `GUI-6G` ✅ 已闭环（2026-12-28）；`GUI-6H` ✅ 已闭环（双架构 QEMU/Golden/PIE 2026-12-29；OPI6 Plus + 7 寸屏真机验收 2026-12-31） |

- **M1（视觉底座 + 窗口管理升级）**：`GUI-6A` Material 3 视觉系统 + `/bin/gui_gallery`（[spec](../superpowers/specs/2026-12-26-gui-6a-material3-design.md) / [plan](../superpowers/plans/2026-12-26-gui-6a-material3.md)）+ `GUI-6B`（[spec](../superpowers/specs/2026-12-27-gui-6b-wm-upgrade-design.md) / [plan](../superpowers/plans/2026-12-27-gui-6b-wm-upgrade.md)）。
- **M2（协议闭环 + 三形态 Shell）**：`GUI-6C`（[spec](../superpowers/specs/2026-12-27-gui-6c-shell-protocol-design.md) / [plan](../superpowers/plans/2026-12-27-gui-6c-shell-protocol.md)）+ `GUI-6D`（[spec](../superpowers/specs/2026-12-27-gui-6d-desktop-shell-design.md) / [plan](../superpowers/plans/2026-12-27-gui-6d-desktop-shell.md)）。
- **M3（核心系统应用产品化）**：`GUI-6E`（Terminal & Monitor 多实例与 M3 主题化）+ `GUI-6F`（Files：`user/files/`；Packages：`user/packages/`，[spec](../superpowers/specs/2026-12-28-gui-6f-files-packages-design.md) / [plan](../superpowers/plans/2026-12-28-gui-6f-files-packages.md)）。
- **M4（系统设置 + 端到端验收）**：`GUI-6G`（Settings + 系统服务桥接 + `/bin/setscale` 联动，[spec](../superpowers/specs/2026-12-28-gui-6g-settings-bridge-design.md) / [plan](../superpowers/plans/2026-12-28-gui-6g-settings-bridge.md)）+ `GUI-6H`（双架构 QEMU + 7 寸屏真机回归与性能验收，2026-12-31 于 OPI6 Plus 完成）。
- **明确推迟至 `GUI-7` 之后的扩展项**：中文输入法（IME）、屏幕虚拟键盘、图形化代码编辑器（Editor）、运行时动态莫奈取色算法、运行时高斯模糊效果。

## 5. 统一工程门禁（每个专题必过）

1. `python3 scripts/audit_libc_api.py --audit`
2. `make PROFILE=x86_64-clang check-test-catalog test-host`
3. 双架构完整编译：`PROFILE=x86_64-clang` 与 `PROFILE=aarch64-clang`
4. `python3 tools/tests/audit_user_pie.py --machine aarch64`
5. `config/rootfs.mk` 与 `mk/components/image.mk`（`rootfs.product.manifest`）同步校验
6. 视觉回归：复用 `tools/wm-viewer` 无头 PPM 导出进行黄金比对（具体无头 CLI 参数在实现阶段核对 `tools/wm-viewer` 源码后锁定）
