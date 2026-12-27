# GUI-6C: Shell 管理协议、特权 FD 注入与 Layer V2 增强实施计划（Plan）

## 1. 实施概览与分支约定
- **前置基准**：`master @ e32508e`（已合入 `GUI-6A` 与 `GUI-6B`）；已批准 Spec：`docs/gui6/GUI-6_MASTER_DESIGN.md`、`docs/superpowers/specs/2026-12-27-gui-6c-shell-protocol-design.md`。
- **工作分支**：`feat/gui-6c-shell-protocol`
- **Git 提交作者**：`user.name = aagu`，`user.email = aaguisme@gmail.com`
- **提交拆分原则**：按垂直切片拆分为 5 个原子阶段（Phase 1–5，对应 5 个独立可编译、可单测、可回滚 Commit）。凡新增宿主测试文件，均按 `hosttests/cases/test_wm_hotkeys.c` 的 `@os01-test` 元数据头格式声明 `link: wm-suite`（或相应 link group），同步在 `config/test-scenarios.json` 注册新场景 ID，并运行 `make regen-test-catalog` 更新 `mk/generated/test-*.mk`。

---

## 2. 分阶段实施计划（Phase 1–5）

### Phase 1（Commit 1）：`scripts/gen_ipc.py` 尾载荷校验增强、`libwm/proto/wm.ipc` 协议扩展与生成产物对齐

- **目标**：扩展 `.ipc` 代码生成器以支持结构体尾载荷逐项字段校验，在 `libwm/proto/wm.ipc` 中声明全部 GUI-6C 协议消息与标志位，重新生成 6 份 C11 IDL 产物，更新 `wm_proto_validate_layer_v2()` 与 `wm-viewer` 回调表，并补齐生成器与协议线缆级单测。
- **修改/新增文件**：
  - `scripts/gen_ipc.py`：
    - 在 `emit_encode_fn()` 与 `emit_decode_fn()` 中，当 `m.tail` 的元素类型属于 `ast.struct_map` 且对应 `StructDecl` 存在任意带约束字段（`enum`、`cstr`、`zero`、`min/max/mask`）时，追加循环 `for (size_t i = 0; i < (size_t)count; ++i)` 并逐项复用 `emit_field_validation()` 校验每个元素的全部约束字段；对无约束结构体（如 `wm_rect`）保持零额外循环开销。
  - `tools/tests/test_gen_ipc.py`：
    - 新增单测用例，验证结构体尾载荷的 `enum`、`cstr`（NUL 终结）、`mask` 与 `zero` 字段在生成代码中均产出逐项校验，以及无约束尾载荷结构体不生成冗余循环。
  - `libwm/proto/wm.ipc`：
    - 新增常量 `WM_SHELL_MAX_WINDOWS = 32`；
    - 向 `wm_surface_flags` 追加 `WM_SURFACE_FLAG_AUTO_DISMISS = 1 << 3`；向 `wm_cap_flags` 追加 `WM_CAP_SHELL_MGMT = 1 << 6`；
    - 新增标志/枚举：`wm_input_rect_flags`（`WM_INPUT_RECT_CUSTOM`）、`wm_dismiss_reason`（`WM_DISMISS_OUTSIDE_CLICK = 1`）、`wm_shell_win_flags`（bit 0..4）、`wm_shell_state_flags`（bit 0..2）、`wm_shell_win_mode`（`0..4`）、`wm_shell_action`（`0..10`）、`wm_shell_hotkey_id`（`1..2`）、`wm_shell_cfg_mask`（bit 0..3）；
    - 新增结构体 `struct wm_shell_window_info`（100 字节，零隐式 padding）；
    - 扩展既有请求 `0x0011 create_layer_surface_v2` 的 `flags` 掩码加入 `WM_SURFACE_FLAG_AUTO_DISMISS`（保持 116 字节 ABI 不变，`0x0002` / `0x0010` 掩码保持不变）；
    - 新增请求：`0x0012 set_input_rect`（`surface`, `ready`, `any`, `WM_CAP_LAYER_V2`, 24 B）、`0x0013 shell_list_windows`（`root`, `ready`, `unix`, `WM_CAP_SHELL_MGMT`, 8 B）、`0x0014 shell_window_action`（`root`, `ready`, `unix`, `WM_CAP_SHELL_MGMT`, 16 B）、`0x0015 shell_set_config`（`root`, `ready`, `unix`, `WM_CAP_SHELL_MGMT`, 24 B）；
    - 新增事件：`0x010C shell_window_list`（`root`, `ready`, `unix`, `WM_CAP_SHELL_MGMT`, `24 + 100 * count <= 3224 <= 4096` B）、`0x010D shell_hotkey`（`root`, `ready`, `unix`, `WM_CAP_SHELL_MGMT`, 8 B）、`0x010E dismiss`（`surface`, `ready`, `any`, `WM_CAP_LAYER_V2`, 8 B）。
  - 重新生成 6 份 IDL 产物：
    `python3 scripts/gen_ipc.py --input libwm/proto/wm.ipc --header-dir libwm/include/wm --client-src libwm/src --server-src libwm/server --include-prefix wm/ --source-label libwm/proto/wm.ipc`
  - `libwm/src/wm_proto.c`：
    - 更新 `wm_proto_validate_layer_v2()`：仅在 `req->layer == WM_LAYER_OVERLAY` 时放行 `WM_SURFACE_FLAG_AUTO_DISMISS`（其余层仍要求 `base->flags == 0u`，避免 `BACKGROUND`/`TOP`/`NORMAL` 误设）。
  - `tools/wm-viewer/wm_viewer_core.c`：
    - 在 `s_viewer_req_ops` 中为 4 个新请求回调显式置 `NULL`（viewer 不协商 `WM_CAP_LAYER_V2` / `WM_CAP_SHELL_MGMT`，由分发器直接返回 `WM_ERR_PROTOCOL`）。
  - `hosttests/cases/test_wm_suite.c`：
    - 新增线缆级往返与边界用例：覆盖 `0x0012`–`0x0015`、`0x010C`–`0x010E` 正常编解码、`sizeof(wm_shell_window_info_t) == 100` 与 `sizeof(wm_req_create_layer_surface_v2_t) == 116` 静态布局断言、截断包、非零 `reserved`、尾载荷中非法 `layer`/`mode`/`flags` 或未 NUL 终结 `title`、`count > 32`、以及 `WM_SURFACE_FLAG_AUTO_DISMISS` 在 `TOP`/`BACKGROUND`/`0x0002`/`0x0010` 上被拒绝。
- **阶段验收**：
  - `python3 -m unittest discover -s tools/tests -p test_gen_ipc.py`
  - `make check-wm-proto`
  - `make PROFILE=x86_64-clang test-host`
  - `x86_64-clang` & `aarch64-clang` 编译 `libwm` 与 `wm-viewer-headless` 通过。

---

### Phase 2（Commit 2）：Layer V2 局部命中（`input_rect`）与 Overlay 外部点击自动 Dismiss

- **目标**：在 `user/wm/wm_scene.{h,c}` 与 `user/wm/wm_server.c` 中实现单矩形局部输入命中（含 `0×0` 空区域穿透、`apply_commit_size` 夹取、即时 `sync_hover`）与 Overlay 外部点击自动关闭（`WM_SURFACE_FLAG_AUTO_DISMISS` + `WM_EVT_DISMISS` + `suppressed_buttons` 按键成对吞并），同时埋设 `on_shell_windows_changed` 变更通知钩子。
- **修改/新增文件**：
  - `user/wm/wm_scene.h`：
    - 在 `wm_window_t` 新增 `bool has_input_rect;`、`wm_rect_t input_rect;`、`bool auto_dismiss;`；
    - 在 `wm_scene_t` 新增 `uint8_t suppressed_buttons;`；
    - 在 `wm_scene_ops_t` 新增可选回调：`void (*emit_dismiss)(void *ctx, const wm_window_t *win, uint32_t reason);` 与 `void (*on_shell_windows_changed)(void *ctx);`；
    - 声明 `int wm_scene_set_input_rect(wm_scene_t *scene, wm_win_handle_t handle, bool custom, uint32_t x, uint32_t y, uint32_t w, uint32_t h);`（`wm_scene_create_layer_window_v2()` 已直接接收 `const wm_req_create_layer_surface_v2_t *req`，无需变更签名即可直接计算 `w->auto_dismiss`）。
  - `user/wm/wm_scene.c`：
    - 新增内部辅助 `wm_scene_window_input_rect(const wm_scene_t *scene, const wm_window_t *w)`：无自定义时返回 `vf = wm_scene_visible_frame(scene, w)`；否则以 `content_rect` 为基准构造屏幕坐标 `ir` 并调用 `wm_irect_intersect(vf, ir, &clipped)`（不相交返回空矩形）；
    - 更新 `wm_scene_hit_test()`：遍历 `z_order` 时若 `!wm_irect_contains(wm_scene_window_input_rect(scene, w), px, py)` 直接 `continue`，实现透明点击与悬停穿透；
    - 实现 `wm_scene_set_input_rect()`：拒绝 `WM_LAYER_BACKGROUND` 与带 SSD 装饰的 `NORMAL` 窗口；`custom == false` 要求 `x/y/w/h == 0` 并清零 `has_input_rect`；`custom == true` 用 `uint64_t` 校验 `x + w <= content_w` 与 `y + h <= content_h`（允许 `w == 0 || h == 0`）；窗口已映射且当前无 `pointer_grab_win` 与 `interact_mode == WM_INTERACT_NONE` 时调用 `sync_hover()` 即时刷新 `LEAVE/ENTER`；
    - 在 `wm_scene_apply_commit_size()` 中对无装饰可缩放窗口缩小后的 `input_rect` 执行边界夹取（`x >= new_w || y >= new_h` 退化为空矩形 `0×0`）；
    - 在 `wm_scene_handle_pointer_at()` 中（更新 `ptr_x/ptr_y/ptr_buttons` 后、无 `interact_mode` 且无 `pointer_grab_win` 时）：
      1. 先对 `scene->suppressed_buttons` 执行配对释放吞并（`swallow_rel = released & suppressed_buttons`，剥离出 `changed_buttons` 并在无其他变化时直接返回，防止孤儿 release 泄漏至下层窗口）；
      2. 对 `newly_pressed = changed_buttons & buttons` 执行自顶向下扫描 `z_order` 直到 `hit_win`：对位于 `hit_win` 之上的每个已映射且 `auto_dismiss == true` 的 `WM_LAYER_OVERLAY` 触发 `ops.emit_dismiss(ops_ctx, w, WM_DISMISS_OUTSIDE_CLICK)`；若至少触发 1 个，置 `suppressed_buttons |= newly_pressed` 并直接消费本次点击返回；
      3. 确保 hover、滚轮、`pointer_grab_win != 0` 与 `interact_mode != WM_INTERACT_NONE` 均不触发 `AUTO_DISMISS`；
    - 新增内部辅助 `notify_shell_windows_changed(scene)`，在所有导致已映射 `NORMAL` 窗口集合、标题、焦点、Z-order、模式、最小化、`show_desktop_hidden`、几何、`scale_pct`、`form_factor`、`compact_split` 变更的路径调用。
  - `user/wm/wm_server.c`：
    - 接入 `ops_emit_dismiss()` 编码发送 `WM_EVT_DISMISS`；
    - 实现 `srv_on_set_input_rect()` 路由至 `wm_scene_set_input_rect()`；
    - 在 `wm_scene_create_layer_window_v2()` 中依据 `req->layer == WM_LAYER_OVERLAY && (req->flags & WM_SURFACE_FLAG_AUTO_DISMISS)` 设置 `w->auto_dismiss`。
  - 新增 `hosttests/cases/test_wm_layer_v2_input.c`（`link: wm-suite`，`scenarios: [gui.wm.layer_v2_input]`），在 `config/test-scenarios.json` 注册 `gui.wm.layer_v2_input` 并运行 `make regen-test-catalog`：
    - 覆盖局部命中与点击穿透、空 `0×0` 穿透、映射前/后调用、重置全区域、越界/`uint32_t` 溢出/SSD 窗口/`BACKGROUND` 拒绝、动态更新即时触发 `LEAVE/ENTER`、`apply_commit_size` 缩小夹取；
    - 覆盖 `AUTO_DISMISS` 外部点击触发 `WM_EVT_DISMISS(WM_DISMISS_OUTSIDE_CLICK)` 并消费按下及配对释放事件（验证底层窗口 0 按钮事件且无孤儿 release）、内部点击正常投递不 dismiss、hover/滚轮/pointer grab 期间不误触发、多层 `AUTO_DISMISS` Overlay 依次通知。
- **阶段验收**：
  - `make PROFILE=x86_64-clang check-test-catalog check-scenarios test-host`
  - `x86_64-clang` & `aarch64-clang` 编译 `user/wm` 通过。

---

### Phase 3（Commit 3）：特权 Shell FD 注入、Shell 管理协议服务端实现与 `user/wm` CLI / `--probe` 扩展

- **目标**：实现不可伪造的 `socketpair` 特权 FD 注入模型、服务端完整 Shell 管理协议（快照合并推送、11 种窗口动作、原子配置更新、全局热键转发）以及 `user/wm/wm_main.c` 的 `--shell-fd` / `--shell` / `SIGCHLD` / `--probe` 扩展。
- **修改/新增文件**：
  - `user/wm/wm_server.h`：
    - 在 `wm_client_conn_t` 新增 `bool is_privileged_shell;`；
    - 在 `wm_server_t` 新增 `uint32_t shell_client_idx;`、`uint32_t shell_list_gen;`、`bool shell_list_dirty;`；
    - 声明 `int wm_server_attach_privileged_fd(wm_server_t *srv, int fd);` 与 `void wm_server_flush_shell_events(wm_server_t *srv);`。
  - `user/wm/wm_server.c`：
    - 添加 `_Static_assert` 断言 `WM_SHELL_MODE_* == WM_WIN_MODE_*` 与 `WM_SHELL_HK_* == WM_SHELL_HOTKEY_*`；
    - 在 `wm_server_init()` `memset` 之后显式初始化 `srv->shell_client_idx = WM_MAX_CLIENTS;`；
    - 实现 `wm_server_attach_privileged_fd(srv, fd)`：检查单槽位（已占用返回 `-1` / `errno = EBUSY`）、校验 `SO_TYPE == SOCK_STREAM`、设置 `O_NONBLOCK | FD_CLOEXEC`、读取 `SO_PEERCRED`（`>0` 记录，否则 `0`）、绑定空闲槽位并置 `is_privileged_shell = true`、`shell_client_idx = slot`、`chan.transport = WM_PROTO_TRANSPORT_UNIX`；失败时不关闭调用方 `fd`；
    - 更新 `srv_on_hello()`：仅当 `!c->is_tcp && c->is_privileged_shell && (req->capabilities & WM_CAP_SHELL_MGMT)` 时授予 `WM_CAP_SHELL_MGMT`，普通 UNIX 与 TCP 连接一律静默剥离；特权 Shell 握手完成后紧随 `WM_EVT_WELCOME` 置 `shell_list_dirty = true` 并调用 `wm_server_flush_shell_events(srv)`；
    - 更新 `wm_server_drop_client()`：特权槽断连时立即复位 `srv->shell_client_idx = WM_MAX_CLIENTS` 与 `srv->shell_list_dirty = false`；
    - 实现 `wm_server_flush_shell_events(srv)`：自顶向下按 `z_order` 填充所有 `in_use && mapped && layer == WM_LAYER_NORMAL` 窗口至 `wm_shell_window_info_t[WM_SHELL_MAX_WINDOWS]`，递增 `shell_list_gen`（溢出回绕跳过 0），填充 `focused_handle`、`form_factor`、`scale_pct` 与 `WM_SHELL_STATE_*` 标志位并发送 `WM_EVT_SHELL_WINDOW_LIST`，清零 `shell_list_dirty`；在 `wm_server_handle_client_read()` 与 `wm_server_drain_releases()` 末尾统一调用；
    - 接入 `ops_on_shell_windows_changed()`（置位 `srv->shell_list_dirty = true`）与 `ops_on_shell_hotkey(void *ctx, wm_shell_hotkey_t hk)`（保持 `void` 签名，向已握手特权 Shell 发送 `WM_EVT_SHELL_HOTKEY`，无连接时静默丢弃）；
    - 实现 3 个服务端请求回调：
      - `srv_on_shell_list_windows()`：强制置 `shell_list_dirty = true` 并立即调用 `wm_server_flush_shell_events(srv)`；
      - `srv_on_shell_window_action()`：实现全部 11 种动作（全局动作校验 `target_handle == 0`，`TOGGLE_COMPACT_SPLIT` 显式守卫 `form_factor == WM_FORM_COMPACT` 非该形态严格 no-op，`CLOSE_ALL` 先收集句柄快照再逐一 `emit_close`；单窗动作校验句柄存在/已映射/`NORMAL` 层，`fixed_size` 或非 `RESIZABLE` 失败返回 `WM_ERR_INVALID_ARG`）；
      - `srv_on_shell_set_config()`：先原子预校验 `field_mask != 0` 与全部置位字段合法性（`scale_pct ∈ [100,250]`、`theme_seed <= GFX_SEED_CLAY`、`dark_mode <= 1`、`focus_ring_dp <= 2`），任一非法整体返回 `WM_ERR_INVALID_ARG`；校验通过后一次性应用（含 `wm_scene_set_scale()` 或全屏损伤并置 `shell_list_dirty = true`）。
  - `user/wm/wm_main.c`：
    - 解析互斥参数 `--shell-fd <N>`（要求 `N >= 3` 且 `SO_TYPE == SOCK_STREAM`）与 `--shell <path>`；同时传入报错退出（exit 1）；
    - 模式 B（`--shell <path>`）：`wm_server_listen` 与 `kqueue` 就绪后创建 `socketpair(AF_UNIX, SOCK_STREAM, 0, sv)`，注入 `sv[0]`，`fork()` 后父进程关闭 `sv[1]` 并显式写入 `srv.clients[srv.shell_client_idx].peer_pid = (uint32_t)shell_pid`；子进程仅保留 `0/1/2` 与 `sv[1]`（清除 `FD_CLOEXEC`，其余 fd 已带 `FD_CLOEXEC`），设置 `WM_SHELL_FD` 与 `WM_SOCKET`，恢复信号掩码与默认处置后 `execv()`（失败 `_exit(127)`）；
    - 将 `struct kevent init_ev[7]` 扩容为 **`struct kevent init_ev[8]`**，预先 `sigprocmask(SIG_BLOCK)` 屏蔽 `SIGCHLD` 并注册 `EVFILT_SIGNAL`，收到 `SIGCHLD` 非阻塞 `waitpid(shell_pid, &st, WNOHANG)` 回收且不自动重启；WM 退出时对存活 `shell_pid` 发 `SIGTERM` 并限时 500 ms 轮询回收，超时 `SIGKILL`；
    - 在事件循环每轮渲染/刷新前调用 `wm_server_flush_shell_events(&srv)`；
    - 扩展 `write_probe_state()`：追加 `shell_connected=%d`、`shell_pid=%u`、`shell_list_gen=%u` 并纳入 FNV-1a 状态哈希（不改动既有键名与 `win_N=` 格式）。
  - 新增 `hosttests/cases/test_wm_shell_protocol.c`（`link: wm-suite`，`scenarios: [gui.wm.shell_protocol]`），在 `config/test-scenarios.json` 注册 `gui.wm.shell_protocol` 并运行 `make regen-test-catalog`：
    - 覆盖特权 FD 注入成功、重复注入返回 `EBUSY`、断连后复位允许重连、普通 UNIX 连接请求 `WM_CAP_SHELL_MGMT` 被剥离且发 `WM_REQ_SHELL_*` 返回 `WM_ERR_PROTOCOL`；
    - 覆盖首帧快照与多变更合并（MRU 顺序 + `generation` 递增）、全部 11 种 `wm_shell_action`（含非 Compact 下 `TOGGLE_COMPACT_SPLIT` 严格 no-op、`fixed_size`/无效句柄/非 `NORMAL` 拒绝）、`WM_REQ_SHELL_SET_CONFIG` 原子校验与生效、`Super+Space`/`Super+Tab` 转发 `WM_EVT_SHELL_HOTKEY`。
  - `hosttests/cases/test_wm_tcp.c`：
    - 追加用例验证 TCP 客户端请求 `WM_CAP_SHELL_MGMT` 被静默剥离，发送 `WM_REQ_SHELL_LIST_WINDOWS` 返回 `WM_ERR_PROTOCOL`。
- **阶段验收**：
  - `make PROFILE=x86_64-clang check-test-catalog check-scenarios test-host`
  - `x86_64-clang` & `aarch64-clang` 编译 `user/wm` 通过。

---

### Phase 4（Commit 4）：`libwm` 与 `libgui` 客户端接口及端到端集成测试

- **目标**：向 `libwm` 与 `libgui` 暴露简洁、向后兼容的特权连接、Shell 管理、局部 `input_rect` 与 Overlay `dismiss` 客户端 API，保持 `libwm.so` 仅依赖 `/lib/libc.so` 且与 `libwm_server.a` 符号隔离，并用宿主端到端测试闭环验证。
- **修改/新增文件**：
  - `libwm/include/wm/wm.h`：
    - 在 `wm_callbacks_t` 尾部追加 `on_dismiss`、`on_shell_window_list`、`on_shell_hotkey`；
    - 声明 `wm_connect_fd()`、`wm_surface_set_input_rect()`、`wm_shell_list_windows()`、`wm_shell_window_action()`、`wm_shell_set_config()`。
  - `libwm/src/wm_client.c`：
    - 抽取连接初始化公共逻辑，实现 `wm_connect_fd(int fd, const wm_callbacks_t *callbacks, void *user_data)`：校验 `fd >= 0`，仅在 `wm_connect_fd()` 的 `WM_REQ_HELLO` 中附加 `WM_CAP_SHELL_MGMT`（普通 `wm_connect()` 不请求该位），成功接管 `fd`、失败不关闭调用方 `fd`；
    - 接入客户端事件分派：`cli_on_dismiss`、`cli_on_shell_window_list`、`cli_on_shell_hotkey`；
    - 实现 `wm_shell_list_windows()`、`wm_shell_window_action()`、`wm_shell_set_config()`（未协商 `WM_CAP_SHELL_MGMT` 时本地直接返回 `-1` 并置 `errno = ENOTSUP`）。
  - `libwm/src/wm_surface.c`：
    - 实现 `wm_surface_set_input_rect()`（未协商 `WM_CAP_LAYER_V2` 返回 `-1`/`ENOTSUP`；`!custom` 且非全零返回 `-1`/`EINVAL`）。
  - `libgui/include/gui/gui_platform.h`：
    - 在 `gui_window_role_t` 尾部追加 `bool auto_dismiss;`；
    - 声明 `typedef void (*gui_dismiss_cb_t)(gui_platform_t *platform, uint32_t reason, void *userdata);`、`gui_platform_set_input_rect()`、`gui_platform_set_dismiss_callback()`。
  - `libgui/src/platform.c`：
    - 在 `gui_role_to_wm_params()` 中仅允许 `GUI_WINDOW_LAYER_OVERLAY` 携带 `auto_dismiss = true`（映射为 `WM_SURFACE_FLAG_AUTO_DISMISS`），非 Overlay 置 `true` 时返回 `false`（由调用方转为 `errno = EINVAL` 回滚）；
    - 在 `g_wm_callbacks.on_dismiss` 中安全转调 `platform->dismiss_cb(platform, reason, platform->dismiss_userdata)`；
    - 实现 `gui_platform_set_input_rect()` 与 `gui_platform_set_dismiss_callback()`。
  - 集成测试补齐：
    - `hosttests/cases/test_wm_shell_protocol.c`：追加真实 `socketpair` + `wm_connect_fd()` 客户端-服务端闭环测试（验证 `on_shell_window_list`、`on_shell_hotkey`、`wm_shell_window_action`、`wm_shell_set_config`、`wm_surface_set_input_rect`、`on_dismiss` 以及普通 `wm_connect()` 调用 `wm_shell_*` 返回 `ENOTSUP`）；
    - `hosttests/cases/test_gui_platform.c` / `hosttests/cases/test_gui_windowed.c`：追加 `role.auto_dismiss`（Overlay 放行、Top/Normal 返回 `EINVAL`）、`gui_platform_set_input_rect()` 与 `gui_platform_set_dismiss_callback()` 回调闭环用例。
- **阶段验收**：
  - `make PROFILE=x86_64-clang test-host`
  - `python3 scripts/audit_wm_proto_idl.py --repo-root . --libwm-dir build/x86_64-clang/libwm/lib --llvm-nm llvm-nm`（确认 `libwm.so` / `libwm.a` 无服务端分发符号）
  - `x86_64-clang` & `aarch64-clang` 编译 `libwm`、`libgui`、`user/desktop` 通过。

---

### Phase 5（Commit 5）：文档同步、QEMU E2E 增量与全套双架构/静态门禁收口

- **目标**：同步更新 GUI 文档与路线图，补充特权 Shell FD + `input_rect` + Overlay `AUTO_DISMISS` 的 QEMU E2E 验证用例，并完成双架构构建、PIE 重定位审计、libc 边界审计与全量宿主测试收口。
- **修改/新增文件**：
  - `docs/gui/gui.md`：记录 GUI-6C 协议消息（`0x0012`–`0x0015`、`0x010C`–`0x010E`）、`--shell-fd` / `--shell` 启动模式、`--probe` 新增键以及 `libwm` / `libgui` 新增接口。
  - `docs/roadmap.md`：更新 `GUI-6C` 实施状态与验证记录。
  - `qemutests/`：保持 `wm_e2e_test.py` 与 `terminal_wm_e2e.py` 零回归；在具备 QEMU 镜像构建环境时新增或扩展验证 `--shell-fd` / `--shell` 探针字段（`shell_connected=1`、`shell_list_gen>=1`）与 Overlay `AUTO_DISMISS` / `input_rect` 交互的回归测试。
- **全套收口门禁**：
  1. `python3 scripts/audit_libc_api.py --audit`
  2. `make check-wm-proto` 且 `python3 -m unittest discover -s tools/tests -p test_gen_ipc.py`
  3. `make PROFILE=x86_64-clang check-test-catalog check-scenarios test-host`
  4. `make PROFILE=x86_64-clang` 与 `make PROFILE=aarch64-clang` 双架构构建 `libwm`、`libgui`、`wm.elf`、`desktop.elf`、`wm-viewer-headless` 通过
  5. `python3 tools/tests/audit_user_pie.py --machine aarch64` 校验 `/bin/wm` 与 `/bin/desktop` 零非法重定位
  6. `make PROFILE=x86_64-clang test-archive-audit` 与 `scripts/audit_wm_proto_idl.py` 确认符号物理隔离且 `/bin/wm` 不引入 `libgui` 控件/主题/平台运行时

---

## 3. 风险点与缓解预案

| 风险项 | 影响 | 缓解预案 |
|---|---|---|
| `wm_server_init()` 的 `memset(srv, 0, sizeof(*srv))` 导致 `shell_client_idx == 0` | 首次调用 `wm_server_attach_privileged_fd()` 误判槽位 0 已被占用而返回 `EBUSY` | 在 `wm_server_init()` 的 `memset` 之后显式写入 `srv->shell_client_idx = WM_MAX_CLIENTS;`，并在 Phase 3 单测中以客户端槽位 0 注入为首个用例强制断言。 |
| `wm_main.c` 中 `init_ev[7]` 槽位已满 | 同时启用 `tcp_listen_fd`、`mouse_fd` 与 `--shell`（`SIGCHLD`）时写越界栈破坏 | Phase 3 显式扩容为 `struct kevent init_ev[8]`，并将 `SIGCHLD` 纳入 `sigprocmask(SIG_BLOCK)` 统一管理。 |
| `AUTO_DISMISS` 吞掉按下事件但遗漏配对释放事件 | 孤儿 release 投递至下层 TopBar/Dock 触发“关闭后立刻重开”或误点击 | 在 `wm_scene_t` 新增 `uint8_t suppressed_buttons` 与 `suppressed_keys[32]` 镜像对称，在 `wm_scene_handle_pointer_at()` 入口优先吞并配对释放事件，Phase 2 单测强制断言底层收到 0 个按钮事件。 |
| `scripts/gen_ipc.py` 修改影响既有 6 份生成文件 | 既有 `wm_rect` 等无约束结构体尾载荷产生多余代码或 `check-wm-proto` 漂移 | 仅在尾载荷 `StructDecl` 存在受约束字段时发射校验循环；Phase 1 同步补齐 `tools/tests/test_gen_ipc.py` 并运行 `make check-wm-proto` 校验。 |
| 既有 `test_wm_suite` / `test_wm_hotkeys` / `wm-viewer` 编译或语义回归 | `wm_scene_ops_t` 回调签名或 `wm_proto_server_req_ops_t` 新增字段导致编译报错 | 严格保留 `on_shell_hotkey` 的 `void` 返回签名不变；Phase 1 同步更新 `s_viewer_req_ops` 并全量运行 `test-host`（含 `test_wm_tcp`、`test_wm_hotkeys`、`test_wm_suite`）。 |
