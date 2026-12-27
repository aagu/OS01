# GUI-6D: 三形态 Desktop Shell 与统一 Launcher / Overview / Control Center 设计规格（Spec）

> 对应目标路径：`docs/superpowers/specs/2026-12-27-gui-6d-desktop-shell-design.md`
> 基准仓库：`aagu/OS01`（`master @ 5e2565f`，`GUI-6A`、`GUI-6B` 与 `GUI-6C` 均已合入）
> 总纲与原型基准：`docs/gui6/GUI-6_MASTER_DESIGN.md`、`docs/gui6/craton/index.html`（Shell 03）

---

## 1. 范围与目标

`GUI-6D` 作为 M2（协议闭环 + 三形态 Shell）的第二半片，承接 `GUI-6A`（Material Design 3 视觉令牌、13 核心控件、22 图标图集、500 字 CJK 字体、16 MiB Overlay 预算池）、`GUI-6B`（WM 正交状态机、三形态布局引擎、Material 3 + Fluent `8 dp` SSD、全局快捷键）与 `GUI-6C`（`WM_CAP_SHELL_MGMT` 特权 FD 注入、`WM_EVT_SHELL_WINDOW_LIST`/`WM_EVT_SHELL_HOTKEY`/`WM_REQ_SHELL_*`、Layer V2 `input_rect` 与 Overlay `AUTO_DISMISS`），彻底新增 `/bin/wm_shell`（`user/wm_shell/`，替代并移除旧 `user/desktop/`）为基于 `libwm` + `libgui`（Material 3 控件库）+ `libgfx` 的**三形态纯 C11 桌面外壳**：

1. **废除壳内应用与旧 LVGL 壳层**：移除 `user/desktop/desktop_apps.{c,h}` 的壳内应用实现及旧 GUI-3/GUI-4 LVGL 窗口壳（`desktop_shell.{c,h}`、`shell_topbar/taskbar/content/widget/window.{c,h}`），`user/wm_shell` 不再包含或依赖任何 LVGL 控件树或平行焦点表，直接面向 `wm_buffer_t` 包装的 `gfx_surface_t` 使用 `gui_m3_widgets.h` + `libgfx` 渲染，严格保持纯 C11 零浮点、零运行时模糊。
2. **单一特权连接与窗口状态单一真源**：`user/wm_shell` 通过单一 `wm_client_t *`（优先继承 `WM_SHELL_FD` / `--shell-fd` 经 `wm_connect_fd()` 协商 `WM_CAP_SHELL_MGMT`）承载所有常驻壳层表面与按需 Overlay 表面；严禁自行维护第二套窗口列表，所有运行中应用列表、焦点、形态、缩放与深色模式状态完全以 `WM_EVT_SHELL_WINDOW_LIST` 快照为唯一真源。
3. **三形态自适应壳层（严格对齐 Shell 03 与 `GUI-6_MASTER_DESIGN.md` §3）**：
   - **Desktop（`logical_w >= 1024 dp`）**：顶部 TopBar（`32 dp`）+ 底部居中悬浮 M3 Shelf（`54 dp` 胶囊 + `8 dp` 底垫，总高 `62 dp`）+ 右下角独立 Control Center 触发胶囊（`44 dp`）。
   - **Compact 7"（`600 <= logical_w < 1024 dp`，如 RPi 5 `1280×720 @ 150%` = `853×480 dp`）**：顶部 TopBar（`32 dp`，右侧含 Control Center 触发器）+ 左侧 NavigationRail（`68 dp`，顶部 Launcher 按钮 + 中部固定应用 + 底部 50/50 分屏与 Overview 按钮）。
   - **Mobile（`logical_w < 600 dp`，如 `390×844 @ 100%`）**：顶部 Mobile StatusBar（`36 dp`，点击触发 Control Center；应用全屏运行时右上角提供独立 Settings 入口且不联动 Control Center）+ 底部 NavigationBar（`54 dp`，返回 / 主屏胶囊 / Overview）+ 仅放 Widget 的主屏（时钟、实时监控卡片、存储/SSH 状态卡片 + 底部统一 `16 dp` squircle Dock，无平铺应用网格）。
4. **三大统一按需 Overlay（全局互斥、打开创建、关闭即释放）**：
   - **Launcher（所有应用启动器）**：支持搜索过滤、3 列应用网格、快速新建终端、Compact 分屏入口与电源菜单（`Super+Space` 切换）。
   - **Running Apps Overview（正在运行的应用概览）**：三形态统一的 `layers` 按钮与 `Super+Tab` 入口，实时镜像 `WM_EVT_SHELL_WINDOW_LIST`，支持单窗切换/关闭、显示桌面（`WM_SHELL_ACT_SHOW_DESKTOP`）与全部关闭（`WM_SHELL_ACT_CLOSE_ALL`）。
   - **Control Center（控制中心）**：2×2 快捷磁贴（Wi-Fi、Dropbear SSH、浅/深色主题、USB MSC）、4 种 Material You 种子色选择器、亮度/音量滑块、HiDPI 缩放分段按钮（`100% / 125% / 150% / 200%`，经 `WM_REQ_SHELL_SET_CONFIG` 实时驱动 WM 重算形态与重排）及通知列表。

### 1.1 明确不做（留给后续专题）
- 不实现独立进程版 `Files`、`Packages`（归属 `GUI-6F`）或 `Settings`（归属 `GUI-6G`）；在对应二进制尚未就绪时，点击启动项通过 M3 Snackbar 给出清晰状态提示，且只要目标路径 `/bin/{files,packages,settings,editor}` 存在可执行文件即自动拉起，无需修改 Shell 代码。
- 不实现 `/bin/terminal` 与 `/bin/monitor` 内部的 Material 3 主题重绘（归属 `GUI-6E`）；本专题直接拉起现有 `/bin/terminal` 与 `/bin/monitor` 独立进程，并支持多实例启动与 Overview 管理。
- 不实现硬件背光/音频驱动或 `/bin/setscale` 持久化写盘（归属 `GUI-6G`）；Control Center 滑块先维护会话内状态并通过通知/探针反映，缩放与主题变更通过 `WM_REQ_SHELL_SET_CONFIG` 即时生效。
- 不实现中文输入法（IME）、屏幕虚拟键盘、图形化代码编辑器（Editor）、运行时动态取色或高斯模糊（推迟至 `GUI-7`）。

---

## 2. 进程模型、连接信任链与 CLI 契约

### 2.1 特权连接与降级模式

`user/wm_shell` 启动时按以下优先级建立唯一的 `wm_client_t *` 连接：

1. **显式特权 FD**：CLI 传入 `--shell-fd <N>`（与 `--socket` 互斥；要求 `N >= 3` 且 `getsockopt(N, SOL_SOCKET, SO_TYPE, ...)` 返回 `SOCK_STREAM`）→ 调用 `wm_connect_fd(N, &callbacks, ctx)`。
2. **继承特权 FD**：环境变量 `WM_SHELL_FD` 非空（由 `wm --shell /bin/wm_shell` 注入）→ 解析正整数 `fd >= 3` 并校验 `SO_TYPE == SOCK_STREAM` → 调用 `wm_connect_fd(fd, &callbacks, ctx)`。
3. **普通连接降级模式**：未提供特权 FD 时，沿用 `shell_cli_resolve_socket()`（`--socket` > `WM_SOCKET` > `/tmp/wm.sock`）调用 `wm_connect()`。此时 `wm_client_has_capability(client, WM_CAP_SHELL_MGMT)` 为 `false`：
   - 屏幕尺寸由 `wm_client_get_screen_info()` 获取；`scale_pct` 从环境变量 `OS01_SCALE` 读取并经 `gui_clamp_scale_pct()` 夹取至 `[100, 300]`（未设置或非法时默认 `100`）；`form_factor` 由 `logical_w = screen_w * 100 / scale_pct` 按 `>= 1024` / `600..1023` / `< 600` 本地推导（与 `wm_scene.c` 完全一致）。
   - Shell 正常渲染三形态常驻壳层与 Launcher（应用启动不受影响），但 Control Center 的 WM 配置写入与 Overview 的窗口管理请求被禁用，点击时弹出 Snackbar `"未连接特权 Shell 通道"`，绝不发送未协商的 `WM_REQ_SHELL_*` 导致 `WM_ERR_PROTOCOL` 断连。
   - 若显式传入非法 `--shell-fd`（如 `< 3` 或非 socket）则立即报错退出（exit code 1），不静默回退。

### 2.2 特权 FD 隔离与子进程派生安全

- 连接成功后立即对 `wm_client_get_fd(client)` 设置 `FD_CLOEXEC`（`wm_connect_fd` 内部与 Shell 侧双重保证），且在 `fork()` 启动任何应用或 `/bin/wm_wallpaper` 时，子进程关闭所有 `fd >= 3`（壁纸子进程仅保留 `--parent-fd` 管道读端在 fd 3），并 `unsetenv("WM_SHELL_FD")`。
- 确保任何被 Shell 拉起的普通应用进程（`/bin/terminal`、`/bin/monitor` 等）**绝对无法继承特权 Shell FD**，维持 `GUI-6C` 确立的零提权安全边界。
- 子进程派生时传递 `WM_SOCKET`（供应用连接 `/tmp/wm.sock`）与 `OS01_SCALE=<scale_pct>`，恢复默认信号掩码与处理器后 `execv()`（失败 `_exit(127)`）。主循环通过 `SIGCHLD` 标志触发非阻塞 `waitpid(-1, &st, WNOHANG)` 回收所有子进程，杜绝僵尸进程。

### 2.3 CLI 扩展（`user/wm_shell/shell_cli.{h,c}`）

保留全部既有参数并向后兼容扩展：

| 参数 | 语义 | 默认值 / 校验 |
|---|---|---|
| `--shell-fd <N>` | 指定预连接特权 `AF_UNIX` FD（与 `--socket` 互斥） | 未设时检查 `WM_SHELL_FD`；要求 `N >= 3` |
| `--socket <path>` | 普通模式 WM socket 路径（拒绝 `tcp://`） | `WM_SOCKET` 或 `/tmp/wm.sock` |
| `--wallpaper <path>` / `--no-wallpaper` / `--wallpaper-mode <mode>` | 沿用现有壁纸控制，启动 `/bin/wm_wallpaper` | `/usr/share/wallpapers/default.jpg`, `cover` |
| `--seed <sage\|slate\|orchid\|clay>` | 初始 Material You 色板种子 | `sage` |
| `--dark` / `--light` | 初始深浅色模式 | `light`（收到 WM 首帧快照后以 WM `WM_SHELL_STATE_DARK_MODE` 为准） |
| `--high-contrast` | 启用 2 dp 主色高对比焦点环 | 关闭（`focus_ring_dp = 0`） |
| `--probe <path>` | 变更时写入原子探针 KV 文件供 E2E 校验 | 关闭 |

> `--probe <path>` 仅在状态变更时写入临时文件并 `rename()` 原子替换，包含键：`connected`, `privileged`, `form_factor`, `scale_pct`, `seed`, `dark_mode`, `win_count`, `focused_handle`, `active_overlay`, `chrome_surfaces`, `budget_used_bytes`, `budget_max_bytes`, `snackbar_text`。

---

## 3. 应用注册表与多实例启动模型（`shell_apps.{h,c}`）

废除 `desktop_apps.{c,h}` 壳内应用，建立纯数据独立进程应用目录 `g_shell_apps[SHELL_APP_COUNT]`（零颜色字面量，统一使用 `gfx_icon_id_t`）：

| `id` | 显示名 | 英文别名（搜索匹配） | 可执行路径 | 图标 (`gfx_icon_id_t`) | Desktop Shelf | Compact Rail | Mobile Dock | 状态说明 |
|---|---|---|---|---|---|---|---|---|
| `SHELL_APP_TERMINAL` | 终端 | `terminal`, `sh` | `/bin/terminal` | `GFX_ICON_TERMINAL` | 固定 | 固定 | 固定 | 已可用，支持多实例 |
| `SHELL_APP_MONITOR` | 系统监控 | `monitor`, `cpu` | `/bin/monitor` | `GFX_ICON_MONITOR` | 固定 | 固定 | 固定 | 已可用，支持多实例 |
| `SHELL_APP_FILES` | 文件 | `files`, `folder` | `/bin/files` | `GFX_ICON_FILES` | 固定 | 固定 | 固定 | GUI-6F 就绪前弹 Snackbar |
| `SHELL_APP_PACKAGES` | 软件包 | `packages`, `ospkg` | `/bin/packages` | `GFX_ICON_PACKAGES` | 固定 | 固定 | Launcher 内 | GUI-6F 就绪前弹 Snackbar |
| `SHELL_APP_SETTINGS` | 系统设置 | `settings`, `config` | `/bin/settings` | `GFX_ICON_SETTINGS` | 固定 | 固定 | 应用顶栏/Launcher | GUI-6G 就绪前弹 Snackbar |
| `SHELL_APP_EDITOR` | 编辑器 | `editor`, `code` | `/bin/editor` | `GFX_ICON_EDITOR` | Launcher 内 | Launcher 内 | Launcher 内 | GUI-7 预留占位 |

**窗口与应用的关联规则（单一真源）**：
- `shell_app_match_title(const char *title)` 按大小写不敏感前缀/关键字将 `wm_shell_window_info_t.title` 映射到 `shell_app_id_t`（无法匹配时返回 `SHELL_APP_UNKNOWN`，Overview 仍展示该窗口并使用 `GFX_ICON_APPS` 图标，绝不丢弃第三方窗口如 `/bin/wm_demo` 或 `/bin/gui_gallery`）。
- **Shelf / Rail 点击语义**：
  - 若该应用当前无运行实例 → 调用 `shell_app_launch()` 启动新实例。
  - 若该应用有 1 个运行实例且当前未聚焦或已最小化 → 发送 `WM_SHELL_ACT_ACTIVATE`。
  - 若该应用有 1 个运行实例且当前正聚焦 → Desktop 下发送 `WM_SHELL_ACT_MINIMIZE`；Compact 下保持聚焦或切换焦点。
  - 若该应用有 `>= 2` 个运行实例 → 在该应用的运行实例间按 MRU 循环激活下一个窗口（新建多实例可通过 Launcher 底部 `＋ 终端` 按钮或 Launcher 网格点击触发）。

---

## 4. 三形态表面拓扑与 Layer V2 布局契约（`shell_layout.{h,c}`）

所有坐标与尺寸均为纯整数 `int32_t`，由 `gui_dp_to_px(dp, scale_pct)` 计算（`scale_pct` 统一经 `gui_clamp_scale_pct()` 夹取至 `[100, 300]`，与 `wm_scene.c` 一致；Control Center 仅通过 `WM_REQ_SHELL_SET_CONFIG` 写入 `100/125/150/200`）。**形态判定唯一真源为 `WM_EVT_SHELL_WINDOW_LIST.form_factor`**（降级模式下由本地逻辑宽度推导）。

### 4.1 三形态常驻表面矩阵（严格满足 `wm_proto_validate_layer_v2()`）

`libwm/src/wm_proto.c` 中的 `wm_proto_validate_layer_v2()` 强制以下不变量：
1. 同一 `zone_edge`（`WM_LAYER_ANCHOR_{TOP,LEFT,BOTTOM,RIGHT}`）仅允许一个 `exclusive_zone > 0` 的 `WM_LAYER_TOP` 表面；
2. 凡 `exclusive_zone > 0` 时，对应 `zone_edge` 上的 `margin` **必须为 `0`**，且 `TOP/BOTTOM` 边缘要求 `exclusive_zone == height`，`LEFT/RIGHT` 边缘要求 `exclusive_zone == width`；
3. 双边锚定轴（如 `LEFT|RIGHT`）要求 `width + margin_left + margin_right == screen_w`；
4. `WM_LAYER_TOP` 与 `WM_LAYER_OVERLAY` 在 `wm_render.c` 中按不透明 `XRGB8888` 合成，因此所有含圆角/阴影的表面（`dock`、`status_pill`、Overlay）绘制前必须先以 `scheme->surface` 填充外围底色，避免四角出现 `0x000000` 黑边。

据此锁定精确表面配置：

| 形态 | 表面名称 | Layer | Anchor (`WM_LAYER_ANCHOR_*`) | Margins (px) | `zone_edge` / `exclusive_zone` | 尺寸 (px) | 键盘交互 (`WM_KEYBOARD_*`) |
|---|---|---|---|---|---|---|---|
| **Desktop** (`>=1024 dp`) | `topbar` | `WM_LAYER_TOP` | `TOP\|LEFT\|RIGHT` | `0,0,0,0` | `TOP` / `dp(32)` | `screen_w × dp(32)` | `WM_KEYBOARD_NONE` |
| **Desktop** | `dock` | `WM_LAYER_TOP` | `BOTTOM\|LEFT` | `left=(screen_w-dock_w)/2`, `bottom=0` | `BOTTOM` / `dp(62)` | `dock_w × dp(62)`（胶囊高 `dp(54)` + 底垫 `dp(8)`，`input_rect` 设为 `0,0,dock_w,dp(54)`） | `WM_KEYBOARD_ON_DEMAND` |
| **Desktop** | `status_pill` | `WM_LAYER_TOP` | `BOTTOM\|RIGHT` | `right=dp(14)`, `bottom=dp(12)` | `0` / `0` | `dp(148) × dp(44)` | `WM_KEYBOARD_NONE` |
| **Compact 7"** (`600–1023 dp`) | `topbar` | `WM_LAYER_TOP` | `TOP\|LEFT\|RIGHT` | `0,0,0,0` | `TOP` / `dp(32)` | `screen_w × dp(32)` | `WM_KEYBOARD_NONE` |
| **Compact 7"** | `rail` | `WM_LAYER_TOP` | `LEFT\|TOP` | `top=dp(32)`, `left=0` | `LEFT` / `dp(68)` | `dp(68) × (screen_h - dp(32))` | `WM_KEYBOARD_ON_DEMAND` |
| **Mobile** (`<600 dp`) | `status_bar` | `WM_LAYER_TOP` | `TOP\|LEFT\|RIGHT` | `0,0,0,0` | `TOP` / `dp(36)` | `screen_w × dp(36)` | `WM_KEYBOARD_NONE` |
| **Mobile** | `nav_bar` | `WM_LAYER_TOP` | `BOTTOM\|LEFT\|RIGHT` | `0,0,0,0` | `BOTTOM` / `dp(54)` | `screen_w × dp(54)` | `WM_KEYBOARD_ON_DEMAND` |
| **Mobile**（仅无可见应用时映射） | `mobile_home` | `WM_LAYER_TOP` | `TOP\|LEFT` | `top=dp(36)`, `left=0` | `0` / `0` | `screen_w × (screen_h - dp(36) - dp(54))` | `WM_KEYBOARD_ON_DEMAND` |

> **关键设计说明**：
> 1. **Desktop 底部双独立表面**：`dock` 以 `margin_bottom = 0`、`height = exclusive_zone = dp(62)` 严格通过 `wm_proto_validate_layer_v2()`，内部在 `y = 0..dp(54)` 绘制 M3 悬浮胶囊并通过 `wm_surface_set_input_rect(dock, true, 0, 0, dock_w, dp(54))` 使底部 `8 dp` 区域穿透；右下角 `status_pill` 为独立 `exclusive_zone = 0` 表面，中间空白完全穿透不拦截点击。
> 2. **Mobile 主屏按需生命周期**：`WM_LAYER_BACKGROUND` 在 WM 中恒为 `passive`（不接收点击），因此 Mobile 可点击 Widget 主屏作为 `WM_LAYER_TOP` 表面按需存在：**当且仅当当前无可见（非最小化、非 show-desktop 隐藏）`NORMAL` 窗口时映射**；一旦应用窗口可见，Shell 立即销毁 `mobile_home`（同步释放约 `2.24 MiB` 缓冲），避免遮挡全屏应用；当用户点击 `nav_bar` 的 Home 胶囊/返回键时，仅在 `visible_normal_count > 0` 时发送 `WM_SHELL_ACT_SHOW_DESKTOP`（避免触发 `wm_scene_toggle_show_desktop()` 的反向恢复）；若已在主屏（`visible_normal_count == 0`）则保持停留 `mobile_home` 不发射请求。当所有应用被隐藏或关闭最后一个应用时重建 `mobile_home`。
> 3. **Mobile 应用态右上角 Settings 独立入口（锁定规则 #4）**：当 Mobile 下存在可见应用时，`status_bar` 最右侧（宽 `dp(40)` 热区）显示 `GFX_ICON_SETTINGS` 图标，点击直接拉起 `SHELL_APP_SETTINGS`，**不联动打开 Control Center**；点击 `status_bar` 其余区域则打开 Control Center。
> 4. **形态/缩放热切换**：当 `WM_EVT_SHELL_WINDOW_LIST` 上报的 `form_factor` 或 `scale_pct` 相对当前壳层发生变化时，主循环执行原子重建：先销毁活动 Overlay，再按 `wm_surface_destroy_confirmed()` 拆除旧常驻表面，随后按新 `form_factor` 与 `scale_pct` 重建新形态常驻表面并重绘。

### 4.2 三大统一 Overlay 几何与安全区规则

所有 Overlay 均创建在 `WM_LAYER_OVERLAY`，携带 `WM_SURFACE_FLAG_AUTO_DISMISS`（外部点击自动收到 `WM_EVT_DISMISS(WM_DISMISS_OUTSIDE_CLICK)` 且由 WM 成对吞掉按下/释放事件），并受全局互斥约束（**同一时刻最多存在 1 个 Overlay**）：

| Overlay | Desktop (`>=1024 dp`) | Compact 7" (`600–1023 dp`，安全区 `left>=76 dp, top>=40 dp, right>=8 dp, bottom>=8 dp`，最大 `769×432 dp`) | Mobile (`<600 dp`) |
|---|---|---|---|
| **Launcher** | `BOTTOM`（不设 `LEFT/RIGHT`，由 `wm_scene.c` 对 `WM_LAYER_OVERLAY` 自动水平居中），`margin_bottom=dp(70)`，`w=min(dp(420), screen_w-dp(32))`，`h=min(dp(400), screen_h-dp(118))`，`WM_KEYBOARD_EXCLUSIVE` | `TOP\|LEFT`，`margin_top=dp(40)`，`margin_left=dp(76)`，`w=min(dp(356), safe_w)`，`h=min(dp(396), safe_h)`，`WM_KEYBOARD_EXCLUSIVE` | `BOTTOM\|LEFT`，`margin_bottom=dp(62)`，`margin_left=dp(10)`，`w=screen_w-dp(20)`，`h=min(dp(420), screen_h-dp(114))`，`WM_KEYBOARD_EXCLUSIVE` |
| **Control Center** | `BOTTOM\|RIGHT`，`margin_bottom=dp(70)`，`margin_right=dp(14)`，`w=min(dp(344), screen_w-dp(28))`，`h=min(dp(468), screen_h-dp(118))`，`WM_KEYBOARD_ON_DEMAND` | `TOP\|RIGHT`，`margin_top=dp(40)`，`margin_right=dp(8)`，`w=min(dp(326), safe_w)`，`h=min(dp(424), safe_h)`，`WM_KEYBOARD_ON_DEMAND` | `TOP\|LEFT`，`margin_top=dp(42)`，`margin_left=dp(10)`，`w=screen_w-dp(20)`，`h=min(dp(480), screen_h-dp(104))`，`WM_KEYBOARD_ON_DEMAND` |
| **Overview** | `TOP\|LEFT`，`margin_top=dp(40)`，`margin_left=dp(24)`，`w=screen_w-dp(48)`，`h=screen_h-dp(118)`，`WM_KEYBOARD_ON_DEMAND` | `TOP\|LEFT`，`margin_top=dp(40)`，`margin_left=dp(76)`，`w=safe_w`，`h=safe_h`（`<= 769×432 dp`），`WM_KEYBOARD_ON_DEMAND` | `TOP\|LEFT`，`margin_top=dp(44)`，`margin_left=dp(10)`，`w=screen_w-dp(20)`，`h=screen_h-dp(106)`，`WM_KEYBOARD_ON_DEMAND` |

> **溢出与窄屏保护**：所有 `safe_w` / `safe_h` 与 Overlay 宽高计算采用有符号 `int32_t` 夹取（下限 `>= 120 px` 且严格满足 `margin + size <= screen`），绝不产生负数、无符号下溢或被 `wm_proto_validate_layer_v2()` 拒绝。

---

## 5. 三大 Overlay、Snackbar 与 Mobile 主屏交互规格（`shell_state.{h,c}` + `shell_render.{h,c}`）

### 5.1 统一 Launcher（`SHELL_OVERLAY_LAUNCHER`）

- **触发方式**：Desktop Shelf 左侧 `Apps` 圆形主色按钮、Compact Rail 顶部 `44×44 dp` squircle 按钮、Mobile Home Dock 左侧 `All Apps` 按钮、全局热键 `Super+Space`（`WM_EVT_SHELL_HOTKEY(WM_SHELL_HK_LAUNCHER)`）。
- **内容布局**（全部由 `gui_m3_widgets.h` + `libgfx` 绘制）：
  1. 顶部 `gui_m3_search_bar_t`（圆角 `GFX_RADIUS_PILL`，占位符 `"搜索应用 · Enter 打开"`），接收键盘可打印 ASCII 字符追加查询、`Backspace` 删字、`Esc` 清空搜索（已空则关闭 Launcher）、`Enter` 启动当前高亮/首个匹配应用、`Tab`/方向键移动网格焦点。
  2. 分区标题 `"所有应用"` + 3 列应用网格：每项绘制 `48×48 dp` 圆角 `16 dp`（`GFX_RADIUS_MOBILE_ICON`）`primary_container` 图标底板 + 居中的 `24 dp` `gfx_draw_icon()` + 下方 `12 sp` 应用名（`gfx_cjk_draw_text()`）。无匹配时居中提示 `"未找到应用"`。
  3. 底部操作栏（顶部分隔线 `outline_variant`）：
     - Desktop 左侧显示用户胶囊（`A` 圆形头像 + `"Craton OS01"`）；Compact/Mobile 隐藏用户胶囊以节省宽度（与 Shell 03 一致）。
     - 右侧按钮组：`＋ 终端`（`GUI_M3_BTN_TONAL`，直接新开一个 `/bin/terminal` 实例并关闭 Launcher）、Compact 专属 `并排平铺`（`GUI_M3_BTN_TONAL`，发送 `WM_SHELL_ACT_TOGGLE_COMPACT_SPLIT` 并关闭 Launcher）、电源按钮（`GUI_M3_ICON_BTN_OUTLINED`，`GFX_ICON_POWER`，首次点击显示确认提示，3 秒内再次点击调用 `/bin/poweroff`）。

### 5.2 统一 Running Apps Overview（`SHELL_OVERLAY_OVERVIEW`）

- **触发方式**：三形态统一的 `GFX_ICON_OVERVIEW`（layers）按钮（Desktop Shelf 右侧、Compact Rail 底部、Mobile NavBar 右侧）与全局热键 `Super+Tab`（`WM_EVT_SHELL_HOTKEY(WM_SHELL_HK_OVERVIEW)`）。
- **内容布局**：
  1. 顶部标题行：`GFX_ICON_OVERVIEW` + `"正在运行的应用 (N)"`；右侧两个 M3 按钮：`"显示桌面"`（`GUI_M3_BTN_TONAL`，仅在 `visible_normal_count > 0` 时发送 `WM_SHELL_ACT_SHOW_DESKTOP` 后关闭 Overview；若已无可见窗口则仅关闭 Overview，避免反向恢复）与 `"全部关闭"`（`GUI_M3_BTN_OUTLINED`，发送 `WM_SHELL_ACT_CLOSE_ALL` 后关闭 Overview）。
  2. 窗口卡片网格（Desktop 3 列、Compact 2 列、Mobile 1 列），严格按 `WM_EVT_SHELL_WINDOW_LIST` 的 MRU 顺序渲染每条 `wm_shell_window_info_t`：
     - 卡片圆角使用 Fluent `8 dp`（`GFX_RADIUS_WINDOW`，呼应窗口外圆角），聚焦窗口卡片使用 `surface_container_high` 提亮（不画黑色描边）。
     - 顶部：应用图标（`32×32 dp` 圆角 `10 dp`）+ 窗口标题（截断防溢出）+ 右上角关闭按钮（`GFX_ICON_CLOSE`，点击发送 `WM_SHELL_ACT_CLOSE(handle)`，不立即关闭 Overview 以便连续清理多个窗口）。
     - 预览区：`surface` 纯色微缩区，显示窗口模式标签（`浮动 / 最大化 / 左分屏 / 右分屏 / 全屏` + `最小化` 徽标）与几何尺寸（如 `640×420 · PID 42`）。
     - 点击卡片主体 → 发送 `WM_SHELL_ACT_ACTIVATE(handle)` 并关闭 Overview。
  3. 空态（`count == 0`）：居中显示 `"暂无运行中的应用"` 与 `"打开终端"` 快速启动按钮。

### 5.3 统一 Control Center（`SHELL_OVERLAY_CONTROL`）

- **触发方式**：Desktop 右下角 `status_pill`、Compact TopBar 右侧状态按钮、Mobile Top `status_bar`（除应用态右上角 Settings 按钮外）。
- **内容布局**：
  1. **2×2 快捷磁贴**（圆角 `20 dp`，激活态 `primary_container` / 未激活态 `surface_container`）：
     - `Wi-Fi`（`GFX_ICON_WIFI`，会话开关态 + 状态副标题）
     - `Dropbear SSH`（`GFX_ICON_SSH`，探测 `/etc/dropbear` 或会话状态）
     - `浅色主题 / 深色主题`（`GFX_ICON_SUN` / `GFX_ICON_MOON`，点击立即翻转 `dark_mode` 并发送 `WM_REQ_SHELL_SET_CONFIG(WM_SHELL_CFG_DARK_MODE)`）
     - `USB MSC`（`GFX_ICON_USB`，检测 `/mnt/usb0` 挂载状态）
  2. **动态色种子选择器**：4 个圆点按钮（`Sage / Slate / Orchid / Clay`），点击发送 `WM_REQ_SHELL_SET_CONFIG(WM_SHELL_CFG_THEME_SEED)` 并即时切换 Shell `gui_m3_theme_t`。
  3. **亮度与音量滑块**：两个 `gui_m3_slider_t`（`亮度 20..100%` 默认 `88%`，`音量 0..100%` 默认 `65%`），支持鼠标点击/拖拽与键盘方向键步进（硬件驱动桥接留给 `GUI-6G`）。
  4. **HiDPI 缩放分段控制器**：`gui_m3_segmented_button_t` 4 档（`100% / 125% / 150% / 200%`），点击发送 `WM_REQ_SHELL_SET_CONFIG(WM_SHELL_CFG_SCALE)`，随后由 WM 推送新 `scale_pct` 与 `form_factor` 触发三形态壳层无缝重建。
  5. **通知区**：顶部 `"通知"` + `"全部清除"` 按钮，最多保留最近 4 条环形通知队列（例如应用未就绪提示、缩放切换提示、特权状态提示）。

### 5.4 Snackbar 瞬态提示呈现策略（零额外表面）
- 当活动 Overlay 打开时：在当前 Overlay 底部内联绘制 `gui_m3_snackbar_t`（3 秒后自动隐藏）。
- 当无 Overlay 打开时：在 TopBar / Mobile StatusBar 中央偏右位置绘制瞬态胶囊提示条（3 秒后自动隐藏并恢复原标题），同时写入 Control Center 的 4 条环形通知队列，既零额外 SHM 表面开销，又保证三形态提示始终可见。

### 5.5 Mobile 仅 Widget 主屏（`mobile_home`）

严格遵守锁定 UX 规则 #3（**无平铺应用网格，所有应用收进底部 Dock 的 All Apps 按钮**）：
1. **时钟卡片**：`42 sp` 大号时间（`HH:MM`）+ `"Craton OS01"` + `"OS01_SCALE <N>%"` 胶囊。
2. **系统监控卡片**（点击启动 `/bin/monitor`）：读取 `/proc/stat` 或 `/proc/meminfo`（宿主机或无 `/proc` 时平稳回退为确定性默认值 `0%`），使用 `gui_m3_progress_t` 展示总体 CPU 与内存占用条。
3. **存储与 SSH 状态卡片**（点击启动 `/bin/files`）：双列键值块展示 `USB MSC`（检测 `/mnt/usb0`）与 `Dropbear SSH` 状态。
4. **底部 Mobile Dock**：圆角 `26 dp`（`GFX_RADIUS_SHEET`）的 `surface_container_high` 胶囊，内含 4 个等距 `52×52 dp`、圆角 `16 dp`（`GFX_RADIUS_MOBILE_ICON`）的图标按钮：`[All Apps (Launcher)]`、`[终端]`、`[监控]`、`[文件]`。

---

## 6. 内存预算（16 MiB）与 OOM 降级契约

延续 `GUI-6_MASTER_DESIGN.md` §2.5，Shell 内部持有 `shell_budget_t`（上限 `GUI_M3_OVERLAY_BUDGET_BYTES = 16 MiB`）：
- **双缓冲记账口径**：每张由 `user/wm_shell` 创建的 WM 表面按 `bytes = 2 × width × height × 4`（双缓冲 XRGB8888 SHM）计入 `used_bytes`，销毁时全额归还；使用 `uint64_t` 乘法防溢出。
- **典型内存账本（三形态全覆盖）**：
  - Desktop `1280×720 @ 100%`：常驻 `topbar (0.31 MiB) + dock (0.22 MiB) + status_pill (0.05 MiB) = 0.58 MiB`；叠加最大 Overlay（Overview `5.66 MiB`）峰值 **`6.24 MiB`**（< 16 MiB）。
  - Compact 7" `1280×720 @ 150%`：常驻 `topbar (0.47 MiB) + rail (0.52 MiB) = 0.99 MiB`；叠加最大 Overlay（Overview `5.70 MiB`）峰值 **`6.69 MiB`**（< 16 MiB）。
  - Mobile `390×844 @ 100%`：常驻 `status_bar (0.11 MiB) + nav_bar (0.16 MiB) + mobile_home (2.24 MiB) = 2.51 MiB`；叠加最大 Overlay（Overview `2.08 MiB`）峰值 **`4.59 MiB`**（< 16 MiB）。
  - Desktop `1440×900 @ 100%`：常驻 `0.63 MiB` + Overview `8.30 MiB` = **`8.93 MiB`**（< 16 MiB）。
- **OOM 降级不变量**：
  - 打开 Overlay 前先校验 `shell_budget_try_reserve(w, h)`；若超限或 `wm_surface_create_layer_ex()` 返回 `NULL`（`ENOMEM`），立即回滚预留字节、置 `active_overlay = SHELL_OVERLAY_NONE`，向 TopBar/通知队列记录 `"内存预算不足，无法打开浮层"`，**严禁崩溃或破坏常驻壳层**。
  - 若 `wm_surface_acquire_buffer()` 返回 `-1 / EAGAIN`（双缓冲忙），跳过本帧提交并保留 `dirty = true`，待下次 `poll()` 周期重试，不阻塞事件循环。

---

## 7. 非重入事件循环与渲染管线（`wm_shell.c` + `shell_wm_bridge.{h,c}`）

1. **单一 `poll()` 主循环**：
   - 监听 `wm_client_get_fd(client)`（`POLLIN`，当 `wm_client_has_pending_tx()` 时叠加 `POLLOUT`），超时 `min(clock_next_tick_ms, snackbar_expire_ms, 500 ms)`。
   - 收到 `SIGINT`/`SIGTERM` 时设置退出标志，优雅销毁所有表面、关闭 `/bin/wm_wallpaper` 子进程（关闭 parent pipe 写端并等待回收）、断开 WM 连接后退出 `0`。
2. **严格非重入意图队列（Intent Queue）**：
   - `libwm` 回调（`on_pointer`、`on_key`、`on_dismiss`、`on_shell_window_list`、`on_shell_hotkey`、`on_disconnect`）**只更新纯状态与投递意图**，严禁在回调栈内直接销毁或重建 WM 表面。
   - 每轮 `wm_client_dispatch()` 返回后，主循环按固定顺序执行 `shell_apply_pending_intents()`：
     1. 形态/缩放变更 → 关闭活动 Overlay 并按 `wm_surface_destroy_confirmed()` 重建常驻壳层；
     2. Mobile 主屏显隐同步（根据 `visible_normal_count == 0` 创建/销毁 `mobile_home`）；
     3. Overlay 开关/切换（严格先 `destroy_confirmed` 旧 Overlay 并归还预算，再创建新 Overlay）；
     4. WM 请求发射（`wm_shell_window_action` / `wm_shell_set_config`）与应用进程拉起（`shell_app_launch`）；
     5. 脏表面批量重绘与提交（仅重绘 `dirty == true` 的表面，提交整张表面 damage 并 `wm_client_flush()`）。

---

## 8. 代码模块拆分与旧代码清理

### 8.1 `user/wm_shell/` 新模块布局（替代旧 `user/desktop/`）

| 文件 | 职责 | 依赖 |
|---|---|---|
| `shell_cli.{h,c}` | CLI 与环境变量解析（保留旧参数 + 新增 `--shell-fd`/`--seed`/`--dark`/`--light`/`--high-contrast`/`--probe`） | libc, `wm_proto.h`, `gfx_tokens.h` |
| `shell_apps.{h,c}` | 6 应用静态注册表、搜索过滤、窗口标题匹配、非阻塞子进程拉起与回收 | libc, `gfx_icon.h` |
| `shell_layout.{h,c}` | 纯整数三形态几何计算、安全区夹取、控件热区命中计算、16 MiB 预算账本 | `gfx_tokens.h`, `wm_proto.h` |
| `shell_state.{h,c}` | 纯状态机、WM 快照镜像、交互逻辑、非重入意图队列、通知与 Snackbar 状态（零 socket I/O，100% 宿主可测） | `shell_apps.h`, `shell_layout.h`, `gui_m3_widgets.h` |
| `shell_render.{h,c}` | 纯 `gfx_surface_t` Material 3 渲染器（覆盖 3 形态全部常驻栏、Mobile Widget 主屏与 3 大 Overlay） | `shell_state.h`, `gui_m3_widgets.h`, `libgfx` |
| `shell_wm_bridge.{h,c}` | 单连接 `libwm` 适配层、Layer V2 表面生命周期、双缓冲提交、壁纸子进程管理、`--probe` 原子输出 | `libwm`, `shell_state.h`, `shell_render.h` |
| `wm_shell.c` | `main()` 入口、信号处理、`poll()` 事件循环 | `shell_cli.h`, `shell_wm_bridge.h` |

### 8.2 清理与测试同步范围
- 移除已废除的旧壳内应用与旧 LVGL 壳层文件：`desktop_apps.{c,h}`、`desktop_shell.{c,h}`、`desktop_registry.{c,h}`、`desktop_state.{c,h}`、`shell_topbar.{c,h}`、`shell_taskbar.{c,h}`、`shell_content.{c,h}`、`shell_widget.{c,h}`、`shell_window.{c,h}`。
- 更新 `user/wm_shell/app.mk`、`hosttests/mk/gui.mk` 与 `hosttests/cases/test_desktop_suite.c`（替换为 GUI-6D 三形态纯状态机、安全区几何、16 MiB 预算/OOM、快捷键/外部点击 dismiss 及渲染契约宿主测试）。
- 新增 `hosttests/cases/test_desktop_wm_e2e.c`（真实 `socketpair` + `wm_server` + `shell_wm_bridge` 端到端集成测试）。
- 更新 `qemutests/gui_desktop_test.py`（适配 `/bin/wm --shell /bin/wm_shell` 架构，保持 `qemutests/test_gui_and_gfx_runners_suite.py` 零回归）。

---

## 9. 验收矩阵与工程门禁

| 层次 | 验收标准 |
|---|---|
| **静态与 API 审计** | 1. `python3 scripts/audit_libc_api.py --audit` 全绿。<br>2. `make check-wm-proto` 全绿。<br>3. `user/wm_shell/` 零浮点指令/字面量、零 LVGL 头文件引用。<br>4. `make PROFILE=x86_64-clang check-test-catalog check-scenarios` 全绿。 |
| **宿主单测（`hosttests`）** | 1. `test_desktop_suite`（覆盖 `shell_cli`、`shell_apps` 标题匹配/搜索、`shell_layout` 三形态与 Compact `769×432 dp` 安全区及 16 MiB 预算/OOM 降级、`shell_state` 全套交互与非重入意图队列、`shell_render` 像素契约）。<br>2. `test_desktop_wm_e2e`（通过真实 `socketpair` + `wm_server_attach_privileged_fd()` 连接真实 `wm_server` 与 `shell_wm_bridge`：验证首帧快照驱动形态切换、Desktop/Compact/Mobile 表面拓扑与 `wm_proto_validate_layer_v2()` 零拒收、Overlay 互斥与外部点击 `AUTO_DISMISS`、`Super+Space`/`Super+Tab` 热键、Control Center 修改 `scale_pct`/`dark_mode`/`theme_seed` 触发 WM 重排与 Shell 重建、降级普通连接不发送越权请求）。<br>3. 全量 `make PROFILE=x86_64-clang test-host HOST_TEST_JOBS=4` 全绿。 |
| **无头视觉黄金回归** | 新增 `tools/tests/shell_m3_golden_runner.c` + `tools/tests/test_shell_m3_golden.sh` + `tests/golden/gui6d/manifest.sha256`，离线渲染 6 张典型场景 P6 PPM（Desktop 常驻+Launcher、Desktop Control Center、Compact 7" 150% Rail+Overview、Compact 7" 150% Control Center、Mobile 390×844 Home Widgets、Mobile 390×844 Overview），校验文件尺寸、6 份 SHA-256 互异且与黄金清单精确一致。 |
| **双架构构建与 PIE/归档审计** | `PROFILE=x86_64-clang` 与 `PROFILE=aarch64-clang` 完整编译 `wm_shell.elf`、`wm.elf`、`libgfx`、`libwm`、`libgui`；通过 `python3 tools/tests/audit_user_pie.py --machine aarch64`、`test-archive-audit`、`config/rootfs.mk` 与 `mk/components/image.mk` 同步检查。 |
| **文档与 QEMU 同步** | 更新 `docs/gui/gui.md`、`docs/roadmap.md`（标记 GUI-6D 完成状态）、`qemutests/gui_desktop_test.py` 并运行 `python3 -m unittest qemutests/test_gui_and_gfx_runners_suite.py` 验证 runner 单测全绿（完整 QEMU 镜像回归在具备 Clang 16+ 环境执行）。 |
