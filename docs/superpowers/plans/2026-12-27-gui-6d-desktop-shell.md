# GUI-6D: 三形态 Desktop Shell 与统一 Launcher / Overview / Control Center 实施计划（Plan）

## 1. 实施概览与分支约定
- **前置基准**：`master @ 5e2565f`（已合入 `GUI-6A`、`GUI-6B` 与 `GUI-6C`）；已批准 Spec：`docs/gui6/GUI-6_MASTER_DESIGN.md`、`docs/superpowers/specs/2026-12-27-gui-6d-desktop-shell-design.md`。
- **工作分支**：`feat/gui-6d-desktop-shell`
- **Git 提交作者**：`user.name = aagu`，`user.email = aaguisme@gmail.com`
- **提交拆分原则**：按垂直切片拆分为 5 个原子阶段（Phase 1–5，对应 5 个独立可编译、可单测、可回滚 Commit）。Phase 1–2 采用“向后兼容增量引入”策略（保留旧 `wm_shell.c` 可编译直至 Phase 3 切换），确保每个中间 Commit 均能通过 `test-host` 与双架构编译；凡新增宿主测试文件，均按 `@os01-test` 元数据头声明 `link:` 与 `scenarios:`，同步注册 `config/test-scenarios.json` 并运行 `make regen-test-catalog` 更新 `mk/generated/test-*.mk`。

---

## 2. 分阶段实施计划（Phase 1–5）

### Phase 1（Commit 1）：CLI/特权 FD 解析、6 应用注册表与三形态纯整数布局/预算底座

- **目标**：向后兼容扩展 `shell_cli.{h,c}`，新增独立进程应用注册表 `shell_apps.{h,c}` 与三形态几何/安全区/16 MiB 预算模块 `shell_layout.{h,c}`，并补齐纯算法宿主单测，不破坏既有 `wm_shell.elf` 与 `test_desktop_suite`。
- **修改/新增文件**：
  - `user/wm_shell/shell_cli.{h,c}`：
    - 在 `shell_cli_config_t` 尾部追加 `int shell_fd;`、`bool shell_fd_explicit;`、`gfx_seed_t seed;`、`bool dark_mode;`、`bool dark_explicit;`、`bool high_contrast;`、`char probe_path[SHELL_WALLPAPER_PATH_MAX];`、`bool probe_explicit;`（保留既有字段与 `shell_cli_parse()`/`shell_cli_resolve_socket()`/`shell_cli_wallpaper_enabled()` 签名完全不变）；
    - 扩展 `shell_cli_parse()` 支持 `--shell-fd <N>`（与 `--socket` 互斥，要求 `N >= 3`）、`--seed <sage|slate|orchid|clay>`、`--dark`、`--light`、`--high-contrast`、`--probe <path>`；
    - 新增 `shell_cli_resolve_shell_fd(const shell_cli_config_t *cfg, const char *env_shell_fd, int *out_fd)`（优先 `--shell-fd`，其次 `WM_SHELL_FD`；无效值返回 `-1`）与 `shell_cli_resolve_scale_pct(const char *env_scale)`（调用 `gui_clamp_scale_pct()` 夹取至 `[100, 300]`，缺省 `100`）。
  - `user/wm_shell/shell_apps.{h,c}`：
    - 定义 `shell_app_id_t`（`TERMINAL`, `MONITOR`, `FILES`, `PACKAGES`, `SETTINGS`, `EDITOR`, `COUNT`, `UNKNOWN`）与纯数据表 `g_shell_apps[SHELL_APP_COUNT]`（含中文名、英文搜索别名、`/bin/*` 路径、`gfx_icon_id_t` 与三形态固定位掩码）；
    - 实现 `shell_app_match_title(const char *title)`（大小写不敏感前缀/关键字匹配，未命中返回 `SHELL_APP_UNKNOWN`）、`shell_app_filter(const char *query, shell_app_id_t *out_ids, size_t max_ids)`、`shell_app_exists(shell_app_id_t id)`（`access(path, X_OK) == 0`）；
    - 实现 `shell_app_launch(shell_app_id_t id, const char *wm_socket, uint32_t scale_pct, pid_t *out_pid)`（`fork()` 子进程关闭所有 `fd >= 3`、`unsetenv("WM_SHELL_FD")`、设置 `WM_SOCKET` 与 `OS01_SCALE`、恢复默认信号掩码后 `execv()`，失败 `_exit(127)`；支持编译期/函数指针注入以便宿主单测验证无真实 `execv`）与 `shell_apps_reap_children(void)`（非阻塞 `waitpid(-1, &st, WNOHANG)` 循环）。
  - `user/wm_shell/shell_layout.{h,c}`：
    - 纯整数 `int32_t` 计算（零浮点，`gui_dp_to_px()` + `gui_clamp_scale_pct()` `[100, 300]`）：
      - `shell_layout_derive_form_factor(uint32_t screen_w, uint32_t scale_pct)`（与 `wm_scene.c` 一致：`>=1024` Desktop、`600..1023` Compact、`<600` Mobile）；
      - `shell_layout_compute_chrome(...)`：输出三形态常驻表面 `wm_layer_surface_params_t` 拓扑（Desktop `topbar` + `dock` `margin_bottom=0, height=exclusive_zone=dp(62), input_rect=(0,0,dock_w,dp(54))` + `status_pill`；Compact `topbar` + `rail` `68 dp`；Mobile `status_bar` `36 dp` + `nav_bar` `54 dp` + `mobile_home`）；
      - `shell_layout_compute_overlay(...)`：输出三大统一 Overlay 几何（Desktop Launcher 使用 `WM_LAYER_ANCHOR_BOTTOM` 由 WM 自动水平居中；Compact 严格落在 `left >= 76 dp, top >= 40 dp, right >= 8 dp, bottom >= 8 dp` 安全区内且 `<= 769×432 dp`；窄屏夹取下限 `>= 120 px` 且确保 `margin + size <= screen`）；
      - 热区命中计算（TopBar、Dock/Rail 按钮、Mobile StatusBar 右上角 `dp(40)` Settings 热区、Launcher 3 列网格、Overview 3/2/1 列卡片与关闭按钮、Control Center 2×2 磁贴/种子色圆点/滑块/缩放分段按钮/通知清除）；
    - 实现 `shell_budget_t`（上限 `GUI_M3_OVERLAY_BUDGET_BYTES = 16 MiB`）：`shell_budget_surface_bytes(w, h)`（`uint64_t` `2 * w * h * 4`）、`shell_budget_try_reserve()`、`shell_budget_release()`。
  - 新增 `hosttests/cases/test_shell_layout_and_apps.c`（`link: shell-core-suite`，`scenarios: [gui.desktop.layout_and_apps]`），在 `hosttests/mk/gui.mk` 新增轻量链接组 `LINK_CFLAGS_shell-core-suite = $(GUI_HOST_CFLAGS) -I$(TESTS_DIR)/user/wm_shell -I$(TESTS_DIR)/libwm/include -I$(TESTS_DIR)/libwm/internal` 与 `LINK_GROUP_shell-core-suite = $(GUI_DESKTOP_DIR)/shell_cli.o $(GUI_DESKTOP_DIR)/shell_apps.o $(GUI_DESKTOP_DIR)/shell_layout.o $(GUI_HOST_DIR)/gfx_tokens.o $(WM_HOST_DIR)/wm_proto.o $(WM_HOST_DIR)/wm_proto_common_gen.o`，并在 `config/test-scenarios.json` 注册 `gui.desktop.layout_and_apps` 后运行 `make regen-test-catalog`：
    - 覆盖 `--shell-fd` 与 `--socket` 互斥/边界、`OS01_SCALE` `[100, 300]` 夹取、`shell_app_match_title` 与搜索过滤、三形态常驻与 Overlay 几何参数逐项通过 `wm_proto_validate_layer_v2()` 校验、Compact 7" `1280×720 @ 150%` 安全区（`114/60/12 px` → `1154×648 px` = `769×432 dp`）、以及 16 MiB 预算记账与超限拒绝回滚。
- **阶段验收**：
  - `make PROFILE=x86_64-clang check-test-catalog check-scenarios test-host`
  - `x86_64-clang` & `aarch64-clang` 编译 `user/wm_shell` 通过（旧 `wm_shell.elf` 零回归）。

---

### Phase 2（Commit 2）：纯状态机、非重入意图队列、Material 3 渲染器与 6 场景无头视觉黄金回归

- **目标**：实现零 socket I/O、100% 宿主可测的 `shell_state.{h,c}` 状态机与 `shell_render.{h,c}` 纯 `gfx_surface_t` Material 3 渲染器，并建立 6 场景离线 PPM 视觉回归套件。
- **修改/新增文件**：
  - `user/wm_shell/shell_state.{h,c}`：
    - 定义 `shell_state_t`：镜像 `wm_shell_window_info_t windows[WM_SHELL_MAX_WINDOWS]`、`focused_handle`、`form_factor`、`scale_pct`、`dark_mode`、`compact_split`、`show_desktop_hidden`、`visible_normal_count`、`active_overlay`（`NONE / LAUNCHER / OVERVIEW / CONTROL`）、Launcher 搜索串与焦点索引、Control Center 磁贴/种子色/亮度(默认 88%)/音量(默认 65%)/4 条环形通知队列、Snackbar 文本与过期时间戳、3 秒电源二次确认计时、脏表面位掩码及固定容量非重入意图队列 `shell_intent_queue_t`（`REBUILD_CHROME`, `SYNC_MOBILE_HOME`, `SWITCH_OVERLAY`, `WM_WINDOW_ACTION`, `WM_SET_CONFIG`, `LAUNCH_APP`, `POWEROFF`）；
    - 实现事件输入处理：
      - `shell_state_apply_window_list()`：以 WM 快照为唯一真源更新窗口表与 `visible_normal_count`，检测 `form_factor`/`scale_pct` 变更投递 `REBUILD_CHROME`，检测 Mobile 可见窗 `0 <-> >0` 切换投递 `SYNC_MOBILE_HOME`；
      - `shell_state_handle_hotkey()`：`Super+Space` 切换 Launcher、`Super+Tab` 切换 Overview（自动互斥关闭另一 Overlay）；
      - `shell_state_handle_dismiss()`：清除 `active_overlay` 并标记需销毁 Overlay；
      - `shell_state_handle_pointer()` 与 `shell_state_handle_key()`：覆盖三形态常驻栏点击、Shelf/Rail 多实例 MRU 循环逻辑、Mobile 应用态右上角 Settings 独立启动（不打开 Control Center）、Mobile Home/Back 与 Overview `"显示桌面"` **仅在 `visible_normal_count > 0` 时发射 `WM_SHELL_ACT_SHOW_DESKTOP`**（避免反向恢复）、Control Center 主题/种子色/缩放写入、降级模式下拦截 `WM_REQ_SHELL_*` 并弹 Snackbar `"未连接特权 Shell 通道"`、OOM 回调 `shell_state_notify_overlay_oom()` 回滚为 `SHELL_OVERLAY_NONE` 并记录提示。
  - `user/wm_shell/shell_render.{h,c}`：
    - 所有渲染函数接收 `gfx_surface_t *dst`、`const shell_state_t *st`、`const shell_layout_t *layout` 与 `const gui_m3_theme_t *theme`，零浮点、零运行时模糊；
    - 严格遵守不透明 `XRGB8888` 合成约束：含圆角/阴影的表面（`dock`、`status_pill`、三大 Overlay）先以 `scheme->surface` 填充整张画布，再绘制圆角胶囊/卡片与 9-slice 阴影，杜绝黑角；
    - 完整绘制：Desktop `topbar` / `dock`（顶部 `54 dp` 胶囊 + 底部 `8 dp` 穿透底垫）/ `status_pill`；Compact `topbar` / `rail`（`68 dp` 左侧栏 + 分屏切换 + Overview 按钮）；Mobile `status_bar`（含应用态右上角 `GFX_ICON_SETTINGS`）/ `nav_bar` / `mobile_home`（仅时钟、监控进度条、USB/SSH 状态卡片 + 底部 `16 dp` squircle 4 键 Dock，无平铺应用网格）；以及 Launcher、Overview（Fluent `8 dp` 卡片圆角，无黑描边聚焦框）、Control Center 与内联/TopBar Snackbar。
  - 新增无头黄金回归套件：
    - `tools/tests/shell_m3_golden_runner.c`：直接链接 `shell_layout.c`、`shell_apps.c`、`shell_state.c`、`shell_render.c`、`libgui` M3 控件与 `libgfx` 生产对象，将常驻壳层与活动 Overlay 离线合成至整屏 P6 PPM，覆盖 6 个典型场景：
      1. `desktop_1280x720_sage_light_launcher`
      2. `desktop_1280x720_sage_dark_control`
      3. `compact_1280x720_150_rail_overview`
      4. `compact_1280x720_150_control`
      5. `mobile_390x844_slate_light_home_widgets`
      6. `mobile_390x844_slate_light_overview`
    - `tools/tests/test_shell_m3_golden.sh`（参照 `test_wm_m3_golden.sh` 复用 `GFX_FLAGS` 编译 `libgfx` 生产对象，并显式编译 4 份 `libgui/src/gui_m3_{buttons,nav,inputs,overlays}.c` 与 `user/wm_shell/shell_{apps,layout,state,render}.c`；支持 `--update` 与校验模式，断言 6 张 PPM 尺寸下限、6 份 SHA-256 互异并与清单精确匹配）与 `tests/golden/gui6d/manifest.sha256`。
- **阶段验收**：
  - `tools/tests/test_shell_m3_golden.sh --update` 生成并验证 `tools/tests/test_shell_m3_golden.sh` 一次通过；
  - `make PROFILE=x86_64-clang test-host` 通过。

---

### Phase 3（Commit 3）：单连接 `shell_wm_bridge`、`wm_shell.c` 切换与旧 LVGL 壳层全面清理

- **目标**：实现单 `wm_client_t *` 桥接层 `shell_wm_bridge.{h,c}` 与 `poll()` 主循环 `wm_shell.c`，彻底移除废除的 `desktop_apps.{c,h}` 及旧 GUI-3/GUI-4 LVGL 壳层文件，更新 `user/wm_shell/app.mk`、`hosttests/mk/gui.mk` 与 `hosttests/cases/test_desktop_suite.c`，完成双架构编译验证。
- **修改/新增文件**：
  - 新增 `user/wm_shell/shell_wm_bridge.{h,c}`：
    - 管理唯一 `wm_client_t *`（优先 `--shell-fd` / `WM_SHELL_FD` 经 `wm_connect_fd()`，否则降级 `wm_connect()`，并对 client fd 设置 `FD_CLOEXEC`）；
    - 实现 `libwm` 回调（`on_pointer`, `on_key`, `on_dismiss`, `on_shell_window_list`, `on_shell_hotkey`, `on_disconnect`），严格只更新 `shell_state_t` 与投递意图，绝不在回调栈内销毁或重建表面；
    - 实现 `shell_wm_bridge_apply_intents()`：按固定顺序执行常驻壳层原子重建（先 `wm_surface_destroy_confirmed()` 旧表面并归还 `shell_budget_t`）、Mobile `mobile_home` 按需创建/销毁、Overlay 互斥先毁后建（含预算超限与 `wm_surface_create_layer_ex() == NULL` 的 OOM 优雅降级）、Desktop `dock` 调用 `wm_surface_set_input_rect(dock, true, 0, 0, dock_w, dp(54))`、发射 `wm_shell_window_action()` / `wm_shell_set_config()`、拉起应用进程、以及脏表面双缓冲渲染提交（`EAGAIN` 时保留 `dirty = true` 下轮重试）；
    - 接管 `/bin/wm_wallpaper` 生命周期（保留 `--parent-fd` 管道存活绑定与优雅退出回收）与 `--probe <path>` 临时文件 + `rename()` 原子状态落盘；
    - 读取 `/proc/stat` 与 `/proc/meminfo`（缺失时平滑回退 `0%`）及 `/mnt/usb0`、`/etc/dropbear` 探测供 Mobile Widget 与 Control Center 展示。
  - 重写 `user/wm_shell/wm_shell.c`：
    - 解析 `shell_cli_parse()`、安装 `SIGINT`/`SIGTERM`/`SIGCHLD` 标志处理器、初始化 `shell_wm_bridge_t`，运行单一 `poll()` 主循环（`POLLIN | (pending_tx ? POLLOUT : 0)`，超时取 `min(clock_next_tick_ms, snackbar_expire_ms, 500)`），每轮 `wm_client_dispatch()` 后执行 `shell_wm_bridge_apply_intents()` 与 `shell_apps_reap_children()`。
  - 删除废除旧文件：
    - `user/desktop/desktop_apps.{c,h}`、`user/desktop/desktop_shell.{c,h}`、`user/desktop/desktop_registry.{c,h}`、`user/desktop/desktop_state.{c,h}`、`user/desktop/shell_topbar.{c,h}`、`user/desktop/shell_taskbar.{c,h}`、`user/desktop/shell_content.{c,h}`、`user/desktop/shell_widget.{c,h}`、`user/desktop/shell_window.{c,h}`。
  - 更新 `user/wm_shell/app.mk`：
    - `APP_SOURCES := desktop.c shell_cli.c shell_apps.c shell_layout.c shell_state.c shell_render.c shell_wm_bridge.c`
    - 保持 `APP_LDLIBS := -lgui -lwm -lgfx`（零 LVGL 头路径）。
  - 更新 `hosttests/mk/gui.mk` 与 `hosttests/cases/test_desktop_suite.c`：
    - 将 `GUI_DESKTOP_OBJS` 切换为 `$(GUI_DESKTOP_DIR)/shell_{cli,apps,layout,state,render}.o`，在 `hosttests/mk/gui.mk` 显式定义 `GUI_GFX_M3_OBJS := $(GUI_HOST_DIR)/gfx_{tokens,m3_primitives,m3_shadow,icon,cjk_font}.o $(TEST_BLD)/libgfx_{gfx,line,sprite}_production.o`，使 `LINK_GROUP_desktop-suite = $(GUI_DESKTOP_OBJS) $(GUI_M3_WIDGET_OBJS) $(GUI_GFX_M3_OBJS)`，同时更新 `LINK_LDFLAGS_desktop-suite = -lpthread -lm -lrt` 移除已废弃的 `$(GUI_INTEGRATION_WRAPS)`、`gui_test_runtime.o`、`platform.o` 与 `gui_native_fixture.o`；
    - 重写 `hosttests/cases/test_desktop_suite.c`（保留 `@os01-test` 场景 `[gui.desktop.state, gui.desktop.audit, gui.desktop.shell]`），全面覆盖：三形态状态机与意图队列、`visible_normal_count == 0` 下 `SHOW_DESKTOP` 幂等守卫、Mobile 右上角 Settings 不联动 Control Center、降级模式阻断越权请求、源码静态审计（零浮点字面量/零 LVGL include/零 `desktop_apps.h` 引用）以及三形态 `shell_render` 像素非黑角与非空契约。
- **阶段验收**：
  - `make PROFILE=x86_64-clang test-gui-desktop-suite test-host`
  - `make PROFILE=x86_64-clang` 与 `make PROFILE=aarch64-clang` 编译 `user/wm_shell`（`wm_shell.elf`）双架构通过。

---

### Phase 4（Commit 4）：真实 `socketpair` + `wm_server` + `shell_wm_bridge` 端到端宿主集成测试

- **目标**：在不依赖 QEMU 的宿主机环境下，用真实 `socketpair` + `wm_server_attach_privileged_fd()` 将真实 `wm_server`（含 `wm_scene` + `wm_proto_validate_layer_v2`）与真实 `shell_wm_bridge` 对接，闭环验证全协议栈、三形态热切换、Overlay 互斥与外部点击 `AUTO_DISMISS`、热键、Control Center 实时驱动 WM 与降级模式安全性。
- **修改/新增文件**：
  - 新增 `hosttests/cases/test_desktop_wm_e2e.c`（`@os01-test`：`link: desktop-wm-e2e`，`scenarios: [gui.desktop.wm_e2e]`）：
    - 在 `hosttests/mk/gui.mk` 显式定义 `LINK_CFLAGS_desktop-wm-e2e = $(WM_COMP_CFLAGS) -I$(TESTS_DIR)/user/wm_shell -I$(TESTS_DIR)/libgui/include` 与 `LINK_GROUP_desktop-wm-e2e = $(GUI_DESKTOP_OBJS) $(GUI_DESKTOP_DIR)/shell_wm_bridge.o $(GUI_M3_WIDGET_OBJS) $(WM_HOST_DIR)/wm_rect.o $(WM_HOST_DIR)/wm_scene.o $(WM_HOST_DIR)/wm_server.o $(WM_HOST_DIR)/wm_wallpaper.o $(WM_HOST_DIR)/wm_proto_server_gen.o $(WM_HOST_OBJS) $(WM_GFX_M3_OBJS) $(TEST_BLD)/libgfx_gfx_production.o $(TEST_BLD)/libgfx_line_production.o $(TEST_BLD)/libgfx_sprite_production.o`（仅使用单一 `$(WM_GFX_M3_OBJS)` 集合，避免与 `$(GUI_HOST_DIR)/gfx_*.o` 产生符号重定义）及 `LINK_LDFLAGS_desktop-wm-e2e = -lrt -lpthread`；
    - 闭环用例：
      1. **特权握手与首帧形态拓扑**：`socketpair` 注入 `wm_server_attach_privileged_fd()`，驱动 `shell_wm_bridge` 握手并消费 `WM_EVT_SHELL_WINDOW_LIST`，断言 Desktop（`1280×720 @ 100%`）下 `topbar`、`dock`（`input_rect` 已下发）与 `status_pill` 均通过 `wm_proto_validate_layer_v2()` 并映射，且 `budget_used_bytes < 1 MiB`；
      2. **Control Center 实时驱动三形态切换**：模拟点击 `status_pill` 打开 Control Center → 点击 `150%` 缩放档 → `WM_REQ_SHELL_SET_CONFIG(WM_SHELL_CFG_SCALE=150)` 驱动 `wm_scene` 进入 `WM_FORM_COMPACT`（`853×480 dp`）并回推新快照 → `shell_wm_bridge` 原子拆除 `dock`/`status_pill` 并重建 Compact `topbar` + `68 dp` `rail`，且打开 Overview 几何严格满足 `left >= 114 px, top >= 60 px, w <= 1154 px, h <= 648 px`；
      3. **Overlay 互斥与外部点击 `AUTO_DISMISS`**：`Super+Space` 打开 Launcher → `Super+Tab` 自动销毁 Launcher 并打开 Overview（验证服务端始终 `<= 1` 个 Overlay 且预算归还）→ 向 Overview 外部坐标注入指针按下/释放 → `wm_scene` 发送 `WM_EVT_DISMISS(WM_DISMISS_OUTSIDE_CLICK)` 并吞掉成对释放事件 → `shell_wm_bridge` 销毁 Overview，预算归零；
      4. **Mobile 按需 `mobile_home` 与 `SHOW_DESKTOP` 守卫**：切换 `390×844 @ 100%` 验证无应用时映射 `mobile_home`；映射一个普通客户端窗口后验证 `mobile_home` 立即销毁释放内存；点击 `nav_bar` Home 发射 `WM_SHELL_ACT_SHOW_DESKTOP` 隐藏应用并重建 `mobile_home`；再次点击 `nav_bar` Home 验证**不发射** `WM_SHELL_ACT_SHOW_DESKTOP`（应用保持隐藏不被反向恢复）；
      5. **降级普通连接安全**：使用普通 `socketpair`（非特权注入）握手验证 `wm_client_has_capability(WM_CAP_SHELL_MGMT) == false`，点击 Control Center 缩放/主题与 Overview 关闭按钮仅弹 Snackbar，服务端收到 `0` 个 `WM_REQ_SHELL_*` 且不断连；
      6. **OOM 预算保护**：收紧测试预算上限后尝试打开 Overview，验证 `active_overlay == SHELL_OVERLAY_NONE`、预算回滚无泄漏且常驻壳层完好。
  - 更新 `config/test-scenarios.json` 注册 `gui.desktop.wm_e2e`，运行 `make regen-test-catalog` 更新 `mk/generated/test-*.mk`。
- **阶段验收**：
  - `make PROFILE=x86_64-clang check-test-catalog check-scenarios test-host` 全绿。

---

### Phase 5（Commit 5）：QEMU E2E 适配、文档/路线图同步与全套 7 项工程门禁收口

- **目标**：更新 `qemutests/gui_desktop_test.py` 适配 `GUI-6D` 的 `/bin/wm --shell /bin/wm_shell` 拓扑与三形态交互契约，同步更新 `docs/gui/gui.md` 与 `docs/roadmap.md`，执行全套静态审计、双架构构建、PIE/归档审计、宿主全量测试与无头黄金视觉回归。
- **修改/新增文件**：
  - `qemutests/gui_desktop_test.py` 与 `config/test-scenarios.json`（`gui.desktop.e2e`）：
    - 适配 Desktop 常驻布局断言（TopBar `32 dp` + Dock `62 dp` 预留工作区、无旧 96px TaskBar）；
    - 验证 `/bin/wm --shell /bin/wm_shell` 探针字段（`shell_connected=1`, `shell_list_gen>=1`）、`Super+Space` 打开 Launcher、`Enter` 启动 `/bin/terminal` 独立进程、`Super+Tab` 打开 Overview 与杀掉 Shell 后 WM 存活无 panic；
    - 保持 `qemutests/test_gui_and_gfx_runners_suite.py` 导入符号与单测零回归。
  - `docs/gui/gui.md`：
    - 记录 `GUI-6D` 三形态 `/bin/wm_shell` 架构、`--shell-fd`/`--seed`/`--dark`/`--probe` CLI、应用注册表、16 MiB 内存预算与无头黄金视觉测试用法。
  - `docs/roadmap.md`：
    - 将 `M2` 下的 `GUI-6D` 状态更新为已实施并记录验证门禁结果。
- **全套收口门禁（7 项必过）**：
  1. `python3 scripts/audit_libc_api.py --audit`
  2. `make check-wm-proto`
  3. `make PROFILE=x86_64-clang check-test-catalog check-scenarios`
  4. `make PROFILE=x86_64-clang test-host HOST_TEST_JOBS=4`（含 `test_shell_layout_and_apps`、`test_desktop_suite`、`test_desktop_wm_e2e` 及全量 WM/GUI/Kernel 宿主测试）
  5. `tools/tests/test_shell_m3_golden.sh` 与 `tools/tests/test_wm_m3_golden.sh`（双黄金视觉回归全绿）
  6. `make PROFILE=x86_64-clang` 与 `make PROFILE=aarch64-clang` 双架构构建 `libgfx`、`libwm`、`libgui`、`wm.elf`、`wm_shell.elf` 通过
  7. `python3 tools/tests/audit_user_pie.py --machine aarch64`（校验 `/bin/wm_shell` 与 `/bin/wm` 零非法重定位）+ `make PROFILE=x86_64-clang test-archive-audit` + `python3 -m unittest qemutests/test_gui_and_gfx_runners_suite.py`

---

## 3. 风险点与缓解预案

| 风险项 | 影响 | 缓解预案 |
|---|---|---|
| Phase 1–2 期间旧 `wm_shell.c` 与新模块共存冲突 | 符号重定义或 `hosttests` 编译失败 | 新模块统一采用 `shell_apps_*` / `shell_layout_*` / `shell_state_*` / `shell_render_*` 前缀，Phase 1 对 `shell_cli_config_t` 仅做尾部增量扩展，Phase 3 再一次性切换 `wm_shell.c` 与 `app.mk` 并删除旧文件。 |
| `libwm` 回调栈内销毁或重建表面导致重入 UAF | 形态切换或外部点击 dismiss 时崩溃 | `shell_wm_bridge` 严格遵循非重入意图队列：所有 `libwm` 回调仅写状态与意图，实际 `wm_surface_destroy_confirmed()` / `wm_surface_create_layer_ex()` 统一在 `wm_client_dispatch()` 返回后的 `shell_wm_bridge_apply_intents()` 中执行。 |
| `WM_SHELL_ACT_SHOW_DESKTOP` 双向翻转导致 Mobile Home 误恢复应用 | 用户已在主屏再次点击 Home 键时已隐藏应用突然弹回 | `shell_state` 严格以 `visible_normal_count > 0` 作为发射 `WM_SHELL_ACT_SHOW_DESKTOP` 的前置守卫，并在 Phase 2 与 Phase 4 E2E 单测中强制断言第二次点击发射 `0` 个协议请求。 |
| 不透明 `XRGB8888` 合成导致圆角表面出现黑色边角 | Desktop 悬浮 Dock、StatusPill 与 Overlay 视觉缺陷 | `shell_render` 强制所有圆角表面先以 `scheme->surface` 清底再绘制圆角胶囊与阴影，并在 `test_desktop_suite` 与 6 场景 PPM 黄金测试中断言四角像素非 `0x000000`。 |
| 子进程意外继承特权 Shell FD | 普通应用可伪造 `WM_REQ_SHELL_*` 破坏安全隔离 | 连接后立即对 client fd 设 `FD_CLOEXEC`，`shell_app_launch()` 在 `fork()` 后显式关闭全部 `fd >= 3` 并 `unsetenv("WM_SHELL_FD")`。 |
| `test_gui_and_gfx_runners_suite.py` 对 `gui_desktop_test.py` 存在符号耦合 | 修改 QEMU 测试脚本破坏 runner 单元测试 | Phase 5 保留 `DesktopCaseRunner`、`_ACTIVE_RUNNERS`、`_kill_active_runners` 与 `run_matrix` 等既有导出符号，并在收口门禁强制运行 `python3 -m unittest qemutests/test_gui_and_gfx_runners_suite.py`。 |
