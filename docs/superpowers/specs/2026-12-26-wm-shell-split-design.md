# wm 桌面壳层拆分：单 shell 进程 + 多模块窗口

## 范围

`user/desktop` 是在引入 `user/wm` 之前做的单进程全屏 Material 桌面：一个整屏表面在 HOME / DRAWER / SETTINGS / APP 之间来回销毁重建，状态栏、壁纸色块、欢迎卡片、启动器和应用都长在同一棵控件树里。本设计按现代桌面（Android SystemUI / KDE plasmashell 式）把它拆成一个受信任的 shell 进程里的多个模块/窗口：

- `wm` 只做合成器与窗口策略，不启动任何子进程；
- `/bin/desktop` 继续存在，但只作为 wm 客户端运行，内部模块化管理顶栏、底部任务栏、抽屉和工作区内容；
- 背景仍由独立的 `/bin/wm_wallpaper` 客户端负责，由 shell 连上 wm 后拉起；
- 本阶段只拆壳层：文件、终端、系统、设置仍是壳内应用，但不在整屏表面里显示，而是显示在顶栏与底部任务栏之间的工作区；
- 继续使用 `libgui` 的 Material 令牌与原生控件，不引入新 UI 框架。

明确不做（以后另案）：

- 把文件/终端/系统/设置拆成独立应用进程或普通窗口客户端；
- 窗外挂（taskbar 列出运行中窗口）、多显示器、透明/模糊、通知、锁屏、overlay 弹层；
- 用设置项选择/切换壁纸文件（`wm_wallpaper` 仍由 shell 启动参数控制）；
- 保留无 wm 的全屏桌面、`smoke`、`probe` 模式或 `--windowed`/`--desktop` 旧入口。

## 已确定的决策

| 主题 | 决定 |
| --- | --- |
| 进程模型 | 单个受信任的 shell 进程 `/bin/desktop`，内部按模块拆成多个窗口/表面；`wm` 是独立合成器 |
| 背景 | 独立 `/bin/wm_wallpaper` 客户端，保持 `BACKGROUND` 被动层 |
| 启动顺序 | 外部先启动 `wm`；shell 启动并连上 wm 后再 fork/exec `/bin/wm_wallpaper` |
| 壳层拆分范围 | 顶栏、底部任务栏、抽屉；背景由壁纸客户端负责 |
| 应用形态 | 现有壳内应用保留在 shell 进程内，显示在顶栏/底部任务栏之间的工作区；顶栏和任务栏始终可见 |
| 旧模式 | 不再保留 `/bin/desktop` 的全屏独占、`smoke`、`probe` 模式；`/bin/desktop` 只作为 wm 客户端 |
| 视觉风格 | 继续使用 libgui Material 令牌（色彩角色、字体层级、间距、圆角、elevation）；不改用像素绘制或外部 UI 库 |

## 进程与启动

```
启动脚本/用户
  ├─ /bin/wm                      纯合成器（无子进程）
  └─ /bin/desktop                 shell 进程
       ├─ 顶栏模块     TOP 层，贴顶，exclusive_zone = 32
       ├─ 底部任务栏模块 TOP 层，贴底，exclusive_zone = 96
       ├─ 内容模块     NORMAL 层，占据工作区（抽屉 / 应用共享）
       └─ fork/exec ── /bin/wm_wallpaper   BACKGROUND 被动层
```

`/bin/desktop` 的命令行只保留：

```
/bin/desktop [--socket PATH]
             [--wallpaper PATH|""] [--wallpaper-mode MODE] [--no-wallpaper]
```

- shell 只接受 Unix socket 路径或 `unix://` 地址。取非空 `--socket`、`WM_SOCKET`、libgui 默认地址（`/tmp/wm.sock`）中的第一项，显式空 socket、缺参、未知选项和 TCP 地址报错。所有模块和壁纸使用同一解析结果。
- 壁纸默认路径为 `/usr/share/wallpapers/default.jpg`，默认模式为 `cover`，另支持 `contain`、`stretch`、`center`。按参数顺序处理，`--wallpaper` 清除禁用标记并记录显式路径，`--no-wallpaper` 禁用。`--wallpaper ""` 是合法参数，最终禁用或路径为空时不启动。无效模式在启动前报错。显式非空路径传 `--explicit`，失败输出诊断，默认路径失败静默。壁纸失败不影响面板启动。
- 删除 `--windowed`、`--desktop`、`--width`、`--height`、`smoke`、`probe` 以及“窗口化按下 Terminal 按钮另起 `/bin/terminal`”的分支。shell 的 Terminal 应用就是壳内终端。

`wm` 一侧删除壁纸启动逻辑：`--wallpaper`、`--wallpaper-mode`、`--no-wallpaper`、`--exec` 及子进程回收/跟踪（`start_wallpaper`、`wp_pid`、SIGCHLD 壁纸分支）。`wm` 不再 fork 任何进程。探针 `wallpaper` 字段改义为“当前存在已映射的被动 BACKGROUND 窗口”，`wallpaper_pid` 取其客户端 `peer_pid`（按 z_order 从上往下取第一个，未映射或 PID 未知时取 0），不再表示子进程 PID。

### 壁纸子进程生命周期

两条面板首帧确认后，shell 按参数最多启动一次 `/bin/wm_wallpaper`。启动时建立管道，父进程立即关闭读端，写端设为 close-on-exec 并持有到退出。子进程立即关闭写端及继承的 shell 连接和其他模块 fd，仅保留标准流与可跨 exec 的读端，通过 `--parent-fd N` 传入。恢复子进程信号掩码和默认处置，exec 失败用 `_exit(127)`，fork 失败关闭两端。

壁纸校验可选读端，在连接前检查父进程存活，运行时与 wm fd 一起 poll，EOF、HUP 或读端错误触发清理。独立启动时省略该参数。shell 主循环用 `waitpid(wp_pid, ..., WNOHANG)` 回收并清空 PID，处理 EINTR，不自动重启。退出信号处理器只置标志，主循环在有限等待内检查。正常退出或 wm 断开时关闭写端，对尚未回收的子进程发 SIGTERM，限时等待，超时发 SIGKILL 并回收，再销毁模块。shell 被 SIGKILL 时由管道断开触发壁纸退出，重启验证须等待旧背景消失。

## shell 进程内部结构

`user/desktop/` 拆成控制器 + 模块 + 共用数据：

| 文件 | 职责 |
| --- | --- |
| `desktop.c` | 参数解析、连接 wm、启动壁纸子进程、多窗口事件循环、退出清理 |
| `shell_window.[ch]` | 一个模块窗口的封装：libgui windowed 平台 + windowed 输入 + 窗口角色/标题/几何 + 显示/隐藏/销毁 |
| `shell_controller.[ch]`（或改造 `desktop_shell.c`） | 状态机、挂起意图/设置、跨模块共享的 `desktop_app_state_t`、控制各模块创建/销毁；回调只投递意图 |
| `shell_topbar.[ch]` | 顶栏控件树：时钟、OS01 标题、平台/渲染器指示、Exit 按钮 |
| `shell_taskbar.[ch]` | 底部任务栏控件树：启动器应用按钮 + Apps 抽屉按钮 |
| `shell_content.[ch]` | 工作区内容窗口：按状态构建抽屉、设置或应用表面 |
| `desktop_apps.c/.h` | 文件/终端/系统/设置应用界面（按工作区尺寸布局，不再假设全屏或顶部状态栏） |
| `desktop_registry.c/.h`、`desktop_state.c/.h` | 应用注册表、状态机（纯 C，尽量不改语义） |

### 事件模型

- 每个模块窗口是独立的 `gui_platform_t`（`GUI_MODE_WINDOWED`）+ 独立 `gui_input_t`（`GUI_INPUT_WINDOWED`），各有自己的 wm 连接/表面、控件树、焦点引擎和渲染缓冲。它们共享同一进程地址空间和共享状态（注册表、应用状态、设置、意图队列），因此仍是“一个 shell 进程”。
- 启动先用公开的 `gui_query_screen(endpoint, ...)` 只做握手，返回尺寸和分层能力后断开，无需预设宽高或创建表面。验证能力、面板布局和工作区下限后，依次创建并确认 TopBar、TaskBar，进入 HOME，再启动壁纸。各模块连接核对相同屏幕尺寸。任一面板失败都回滚全部资源并非零退出。
- 每轮用 `gui_input_get_pollfds` 收集活跃窗口的 fd，超时取各平台建议延迟、时钟、应用刷新和子进程检查期限的最小值。poll 只报告就绪集合。按顶栏、任务栏、内容顺序将各自的结果传给 `gui_input_dispatch`，同时推进到期或需重绘的平台，避免漏掉无输入时的刷新和待发送数据。每轮末尾按投递顺序执行意图，退出优先。下一轮重新收集 fd。
- 每个窗口独占控件、焦点和回调上下文。控制器在整个 shell 生命周期内保留设置和应用数据（包括终端历史与输出），内容窗口销毁时清空对应控件句柄和回调引用，丢弃旧内容代次的待处理事件。文件导航仍校验目录版本。设置变化只刷新受影响的模块，面板连接和表面常驻。
- 分层 v2 走有界同步创建。libgui 通过 `on_error` 按对象和请求类型记录错误，libwm 在 CREATE 后先用 `wm_client_roundtrip` 等待同连接的 PONG。CREATE 被拒绝时只释放本地对象。确认创建后再绑定缓冲并确认 ATTACH，首次成功提交后确认映射。PONG 表示此前请求已处理，各阶段还须检查对应的错误。
- 已确认创建的窗口在失败回滚和正常切换时都先发 DESTROY，在原连接确认销毁后断开。清理阶段单独记录错误，保留首个失败原因。旧内容确认销毁后才能创建新内容。内容构建失败且清理成功时回到 HOME，面板失效或远端状态无法确认时退出 shell。
- 同步等待使用单调时钟绝对截止时间，发送、poll、收包和 EINTR 重试共享同一预算，不能因收到无关事件重置超时。libwm 需在持续收发的循环内检查截止时间。断连或超时均视为失败。

### 窗口角色

| 模块 | wm 层 | 锚点/几何 | 键盘策略 | 标题（探针可读） |
| --- | --- | --- | --- | --- |
| 壁纸 | `BACKGROUND`（被动） | 全屏 | none | `Wallpaper` |
| 顶栏 | `TOP` | 上、左、右锚定，全屏宽 × 32，`exclusive_zone=32` | `on_demand` | `TopBar` |
| 底部任务栏 | `TOP` | 下、左、右锚定，全屏宽 × 96，`exclusive_zone=96` | `on_demand` | `TaskBar` |
| 内容 | `NORMAL`（无装饰、固定尺寸） | 四边锚定，边距上 32、下 96、左右 0，宽 `W`，高 `H - 128` | 普通可聚焦 | `Drawer` / `App: <Name>` |

内容窗口只在 `DRAWER`、`APP` 状态存在；`HOME` 状态没有内容窗口，屏幕只显示壁纸、顶栏和底部任务栏。现有欢迎卡片随整屏表面一起移除，主屏信息入口由顶栏/任务栏/抽屉承担。Settings 只有一个入口：Settings 应用；删除独立的 `DESKTOP_STATE_SETTINGS` / `DESKTOP_INTENT_OPEN_SETTINGS` 状态与表面，设置项实现仍由 Settings 应用复用。

状态机随常驻任务栏扩展（本方案决定）：

| 当前状态 | OPEN_APP(id) | OPEN_DRAWER | BACK / ESC | NONE |
| --- | --- | --- | --- | --- |
| HOME | APP(id) | DRAWER | HOME | HOME |
| DRAWER | APP(id) | HOME | HOME | DRAWER |
| APP | APP(id) | DRAWER | HOME | 原应用 |

`OPEN_APP` 只接受注册表中的 id，重复打开当前应用保持原内容。未知 id、非法状态或意图返回 `DESKTOP_STATE_INVALID`，不改变界面。宿主测试穷举迁移表。文件应用在非根目录先消费返回按钮或 ESC 进行上级导航，到根目录才投递返回意图。

### 交互语义

- 顶栏：时钟（跟随 `DESKTOP_SETTING_CLOCK_FORMAT`）、系统名、指示区、Exit 按钮；点击 Exit 或 Ctrl+Q 退出 shell（同时终止壁纸子进程）。
- 底部任务栏：沿用启动器的 Material 图标按钮（Files、Terminal、Settings），点击在内容区打开对应应用；新增 Apps 按钮打开/关闭抽屉；应用图标按 `desktop_registry` 的启动器子集显示。
- 抽屉：点击 Apps 按钮或对应意图后在内容窗口显示全部应用列表（含 System），支持鼠标点击、Tab/Enter 和 ESC 关闭；选择应用后抽屉销毁并创建应用内容窗口。
- 应用：文件、终端、系统、设置显示在内容窗口内；Settings 应用就是唯一设置入口。设置项删除“壁纸配色”（背景已归 `wm_wallpaper`，shell 不绘制壁纸色）；保留时钟格式和密度，密度同时影响 shell 模块的间距度量。
- 所有模块注册同一套 shell 快捷键处理。按下 Ctrl+Q 优先请求退出，ESC 先交给当前内容处理文件导航，再按迁移表处理。只有内容模块把普通按键交给应用，避免任务栏 Enter 被终端消费。各模块独立处理 Tab/Enter，启动时若无其他焦点，后映射的 TaskBar 获得焦点。仅有 shell 窗口时，关闭内容后焦点回到同组最上层的 TaskBar。Tab 可到达 Apps 和启动器，顶栏可点击聚焦。快捷键只在 shell 窗口收到按键时生效。
- 回调仍只投递意图，控件树只能在主循环的意图执行阶段销毁/重建。

## wm / libwm 协议与场景扩展

现有 layer 只支持固定角色：`TOP` 恒在 `(0,0)`、无锚点/边距、仅允许一个正 `exclusive_zone`、`TOP` 不能获得键盘焦点、`NORMAL` 用级联定位，无法表达顶栏+任务栏+工作区内容。需要向后兼容地扩展。

### 分层创建 v2

保留旧请求和 `wm_surface_create_layer()`。分层 v2 是新增能力，Unix 仍用协议 v1，TCP 仍用协议 v2，像素传输方式沿用原协议。两种传输均在 HELLO 请求 `WM_CAP_LAYERS` 和 `WM_CAP_LAYER_V2`（`1u << 5`），服务端仅在双方支持时回送新能力，并按实际协商结果检查请求。未协商时 `wm_surface_create_layer_ex()` 本地返回 `ENOTSUP`，不发帧、不分配对象。旧客户端和未提供分层能力的 viewer 仍走原路径。

`WM_REQ_CREATE_LAYER_SURFACE_V2`（`0x0011`）的头部 `object_id=0`，载荷沿用旧请求的 88 字节前缀，追加以下七个小端 `uint32_t`，总长 116 字节。固定尺寸，所有角色 `flags=0`，沿用原尺寸、标题和缓冲预算校验。服务端和 libwm 均拒绝尺寸不符的缓冲或调整尺寸，包含 NORMAL。

- `anchor` 位图，按上、左、下、右依次为 bit 0–3。
- `margin_top/left/bottom/right`，单位为像素。
- `zone_edge`，取 0 或单个锚点位，显式指定预留边。
- `keyboard_interactivity`，依次为 `none=0`、`on_demand=1`、`exclusive=2`。

定位以屏幕为基准，按 `wm_window_frame_rect()` 坐标系计算。单边锚定时从该边向内偏移相应 margin。双边锚定时要求尺寸加两侧 margin 恰好等于屏幕对应尺寸。未锚定边的 margin 必须为零。某轴无锚点时，TOP 取原点，OVERLAY 居中向下取整，NORMAL 沿用工作区级联并夹取到屏幕内。用宽整数验证加减和边界，拒绝未知位、枚举越界和越屏。BACKGROUND 只接受全屏、无锚点和边距、`none`，始终被动。两条面板和内容均显式使用 `on_demand`，面板四边 margin 均为 0。

### 工作区与预留

- 仅 TOP 可设正 `exclusive_zone`。预留边必须锚定，对边不得锚定，预留边 margin 为零。顶/底预留等于高度，左/右预留等于宽度。其他轴可任意合法锚定。零 zone 要求 `zone_edge=0`。旧正 zone TOP 按顶边处理。
- 创建时按所有已分配窗口（含未映射）检查，每边最多一项。合并后的剩余宽度至少为 `WM_MIN_CONTENT_W + 2 * WM_SSD_BORDER`（100），高度至少为 `WM_MIN_WORK_AREA_H`（90）。在服务端与场景共用预检，拒绝时不改变窗口、级联序号、焦点、工作区或损伤。销毁或断连释放名额。
- 只有已映射的预留影响实际工作区。四边均为向内的像素数，工作区为 `[left, W-right) × [top, H-bottom)`。保留 `work_top` 作为顶边兼容值。变化时重新夹取普通 NORMAL，取消 SSD 交互、刷新悬停并全屏损伤。级联、移动、调整大小都按新边界计算，保留标题可见约束。渲染、遮挡、命中与损伤统一使用 `wm_scene_visible_frame()`，源像素偏移仍相对未裁剪的内容原点。
- v2 NORMAL 的锚定轴保持屏幕坐标，未锚定轴按工作区夹取。固定内容遇到额外左/右预留时按工作区裁剪，预留撤销后恢复可见范围。shell 的布局按仅有两条面板的工作区设计。
- 帧长度错误、非零头 `object_id`、重复对象返回 `PROTOCOL`。未协商返回 `PERMISSION`，字段或预留冲突返回 `INVALID_ARG`，容量或传输预算不足返回 `NO_MEMORY`。

### 键盘交互与焦点

- `none` 不能获得键盘焦点或 grab，非被动窗口仍可接收指针事件。`on_demand` 可点击聚焦、参与回退并按现有资格规则申请 grab。TOP 的 `on_demand` 仅在当前无焦点或焦点属于 TOP 时首次映射聚焦，NORMAL 和 OVERLAY 保留映射聚焦行为。所有映射聚焦仍受现有 SSD 交互和键盘 grab 限制。
- `exclusive` 在首次映射时取得焦点，之后按 `on_demand` 处理，允许其他窗口取得焦点。旧 TOP 保留仅指针行为，旧 NORMAL、OVERLAY 和主动 BACKGROUND 沿用原输入资格。
- 销毁当前焦点窗口时，按 z_order 从上到下优先选可聚焦 NORMAL/OVERLAY，其次选可交互 TOP，再选旧主动 BACKGROUND，最后清零。点击空白（`WM_HIT_NONE`）只选最上层可交互 TOP，找不到则清零。被动背景始终排除。保留已有 grab 路由及释放规则。
- 壳层面板和内容在几何上互不遮挡。窗口内按原 z_order 命中，普通应用可在内容之上显示，OVERLAY 仍在 TOP 之上。

### 探针

`user/wm --probe` 不变的基础上：

- `wallpaper/wallpaper_pid` 改由场景中“已映射的被动 BACKGROUND 窗口”计算（不再依赖 wm 启动的子进程）；
- 输出 `work_left/work_top/work_right/work_bottom` 四边预留值，纳入探针变化检测。窗口条目保留 `layer/zone/passive/pid/title` 和几何字段。按标题 `TopBar`、`TaskBar`、`Drawer`、`App: <Name>` 定位，应用名取注册表 `name`。

## libgui / libwm 改动

1. **多窗口生命周期**。同一线程串行操作多个 `GUI_MODE_WINDOWED` 平台。ONSCREEN 和 OFFSCREEN 仍独占进程，任一方向混用均返回 `EBUSY`。首个平台创建前和最后一个平台销毁后重置全局 tick。中途创建失败或销毁单个窗口不得清除其他平台的时钟故障。每个平台独立管理连接、输入、焦点、渲染与错误状态。平台销毁负责释放仍挂接的输入对象。
2. **公开接口**。保留 `gui_config_t` 布局与 `gui_platform_create()` 入口，兼容已链接的调用方。新增窗口模式扩展入口，接收原配置和独立的中性角色参数，包含层、锚点、边距、预留值及预留边、键盘策略。未传角色走原 `wm_surface_create()` 路径，显式角色走分层 v2。新增握手查询及确认首帧和销毁的接口。shell 只用公开 `gui_*` API，libgui 内部转换 wm 类型。
3. **libwm 与 wm**。补充分层 v2 参数、校验、能力协商和 ABI 断言。更新场景、渲染、命中、焦点及探针。删除壁纸和 `--exec` 子进程逻辑。

### 构建与审计

更新 `user/desktop/app.mk`、`hosttests/mk/gui.mk` 和 `test_desktop_suite.c` 的源码与审计清单。核对两架构 testd 镜像和 desktop 包内的程序、共享库及默认壁纸。同步更新 `config/rootfs.mk` 中的壁纸说明。离屏宿主测试逐个构建模块，跨窗口交互使用多连接 mock wm。

`hosttests/cases/test_desktop_suite.c` 的审计 ⑤ 原先禁止 `window_title`、`title_bar`、`window_decoration` 等标识（为了防止无窗口系统时桌面自绘窗口装饰）。新设计允许模块把标题作为 wm 元数据设置（探针可读），因此审计 ⑤ 收窄为禁止**绘制装饰**相关标识（`minimize`/`maximize`/`window_decoration`/`title_bar`/`close_button`/`minimize_button`/`maximize_button` 仍禁止），放行 `window_title`（及 `gui_config_t` 里的等价标题字段）；同时仍禁止 `desktop_shell_focus_*` 等旧符号。

## Material 风格约束

- 所有模块只使用 `gui_theme` 的色彩角色、字体层级、间距、圆角和 elevation；不出现字面量颜色/字号（沿用 `test_desktop_suite` 的审计规则并扩展到新文件）。
- 顶栏/底部任务栏/抽屉/应用沿用现有 Material 表面：`SURFACE_CONTAINER` 类 token + 对应 elevation；应用栏 `40px`、顶栏 `32px`、任务栏 `96px` 作为首版度量，密度设置只影响间距/紧凑程度。
- 不使用 `libgui` 私有头或后端符号；不依赖 LVGL 头。

## 验收

| 层次 | 可观测结果 |
| --- | --- |
| 宿主：libgui | 三个窗口独立创建、步进、输入和交错销毁。覆盖失败回滚、全局 tick 故障、混合模式 EBUSY、CREATE 拒绝、ATTACH 失败、DESTROY 失败及持续收到其他事件却没有 PONG 时的确认超时。 |
| 宿主：wm_proto/scene | Unix/TCP 协商、旧协议兼容、ABI 断言、非法锚点和溢出、同边冲突、未映射预留及合并下限。覆盖四边工作区、固定尺寸缓冲校验、裁剪源偏移、拖动、命中、焦点回退及 grab。 |
| 宿主：desktop | 穷举状态迁移，检验同轮意图顺序、过期事件、设置联动、文件导航、终端输入和模块几何。审计所有模块对 Material 令牌和公共接口的使用。 |
| 双架构 QEMU WM+shell | 先启动 `wm --probe <nonce>`，确认纯色底且无客户端，再启动 desktop。用探针核对两条面板的 PID、层、尺寸、预留、工作区与焦点。点击 Apps 打开抽屉，ESC 返回，逐个打开四个应用，验证任务栏直接切换、面板持续可见、单一内容窗口和快捷键。用 QMP 截图验证颜色和布局。 |
| 生命周期 | 用 `/proc/<wallpaper_pid>/status` 的 PPid 对照独立记录的 desktop PID，核对壁纸窗口和探针。覆盖默认 JPEG、自定义 PPM stretch、禁用、空路径、坏路径和自定义 socket。杀掉壁纸后验证回收、纯色底及面板可用。覆盖 Exit、Ctrl+Q、SIGINT/SIGTERM、wm 断开和 shell SIGKILL 后重启。确认旧窗口及子进程消失、无僵尸，正常退出 shell 后 wm 仍可用。 |

### 回归入口

- 双架构共用 `qemutests/wm_e2e_test.py` 的 shell 场景，随 `make PROFILE=x86_64-clang test-qemu SUITE=wm-all` 和 `make PROFILE=aarch64-clang test-aarch64-wm` 跑 SMP=1/2。用探针几何计算点击位置，采样工作区内避开光标的像素。等待映射和实际画面更新，保存截图及 QMP 记录。
- 独立层测试显式启动 `wm_wallpaper`，验证旧分层、焦点及断连。三普通窗口重叠测试用第二个 `wm_demo` 代替旧窗口化 desktop，按实际客户端数断言。wm 退出后运行 `/bin/test_lvgl` 的 onscreen 默认模式验证租约归还。更新 `terminal_wm_e2e.py` 的窗口计数，保留终端、monitor 和 viewer 回归。
- 重写 x86 `gui_desktop_test.py`，保留 `SUITE=gui-desktop` 的正反向键盘导航、97 项焦点循环、两级文件导航和终端 Enter 回归。ESC 返回 HOME 后断言 TaskBar 获得焦点，纯键盘重开终端并验证历史保留。以焦点高亮截图和操作结果替代旧 desktop 探针，宿主测试逐项核对焦点顺序。清理 `run_test.py` 的旧 smoke 步骤，同步更新 runner 单测及进程收尾检查。
- 更新 `suites.py`、`config/test-scenarios.json`、`config/flake-ledger.json`、CI 调度与 `docs/gui/gui.md`，通过 `make regen-test-catalog` 刷新目录及生成物并校验场景。

## 实现者自行决定的细节

- shell 内部控制器文件命名与 `desktop_shell_*` 公开/测试 API 的保留程度（只要纯逻辑和模块构建可宿测试）。
- 任务栏按钮的精确布局、Apps 按钮 glyph、是否显示当前应用标题；保持 Material 令牌与现有度量即可。
- libgui 扩展接口的具体命名。
- 模块内部控件和回调上下文的组织方式。
