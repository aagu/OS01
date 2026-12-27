# GUI-6C: Shell 管理协议、特权 FD 注入与 Layer V2 增强设计规格（Spec）

> 对应目标路径：`docs/superpowers/specs/2026-12-27-gui-6c-shell-protocol-design.md`
> 基准仓库：`aagu/OS01`（`master @ e32508e`，`GUI-6A` 与 `GUI-6B` 已合入）

## 1. 范围与目标

`GUI-6C` 作为 M2（协议闭环 + 三形态 Shell）的第一半片，承接已合入的 `GUI-6B`（`user/wm` 正交窗口状态机、三形态布局引擎、Material 3 SSD 与全局快捷键引擎）与 `OSREF-2 ①/②`（`.ipc` IDL 单一真源与 Layer V2 协议），完成以下三大能力闭环，为 `GUI-6D`（三形态 Desktop Shell + 统一 Launcher / Overview / Control Center）提供安全、零状态漂移的协议与客户端接口：

1. **不可伪造的 Shell 特权 FD 注入与信任模型**：`wm_proto` Shell 管理通道（`WM_CAP_SHELL_MGMT`）严禁依赖客户端自报，而是由启动链路通过 `socketpair(AF_UNIX, SOCK_STREAM)` 预连接特权 fd 注入 `user/wm` 与受信任的 `user/desktop`；普通 `/tmp/wm.sock` 与 TCP 客户端永远无法协商或调用任何 `WM_REQ_SHELL_*` 请求。
2. **IDL 驱动的 Shell 管理协议**：在 `libwm/proto/wm.ipc` 中声明窗口快照推送（`WM_EVT_SHELL_WINDOW_LIST`）、窗口管理动作（`WM_REQ_SHELL_WINDOW_ACTION`）、按需快照查询（`WM_REQ_SHELL_LIST_WINDOWS`）、全局 Shell 热键转发（`WM_EVT_SHELL_HOTKEY`，对接 `GUI-6B` 预留的 `on_shell_hotkey`）以及实时外观/缩放配置更新（`WM_REQ_SHELL_SET_CONFIG`），并同步增强 `scripts/gen_ipc.py` 对结构体尾载荷元素的逐项字段校验，严格遵守 `GUI-6_MASTER_DESIGN.md` §2.1“窗口状态单一真源”铁律。
3. **Layer V2 局部命中（`input_rect`）与 Overlay 外部点击自动 Dismiss**：在不破坏既有 116 字节 `WM_REQ_CREATE_LAYER_SURFACE_V2` ABI 的前提下，新增 `WM_REQ_SET_INPUT_RECT` 支持局部可点击区域与透明穿透（含 `0×0` 空区域），并新增 `WM_SURFACE_FLAG_AUTO_DISMISS` + `WM_EVT_DISMISS` 实现 Overlay 外部点击自动关闭，同时通过 `suppressed_buttons` 完整吞掉本次按下及其配对释放事件，消除弹出层“点击外部触发底层误操作、孤儿释放事件或切换按钮关闭后立刻重开”的竞态。

### 1.1 明确不做（留给后续专题）
- 不改造 `user/desktop` 的三形态 UI、Launcher、Overview、Control Center 或移除壳内应用（归属 `GUI-6D`）。
- 不向 TCP 传输开放 `WM_CAP_SHELL_MGMT`（特权管理通道严格限定本地 `AF_UNIX` 注入连接）。
- 不引入多矩形/任意形状输入区域（单个 `wm_rect_t` 已满足 M3 Shell 03 全部顶栏/Dock/Rail/Overlay 需求，且保持零堆分配）。
- 不改变 `/bin/wm` 默认无参启动“零子进程”的行为（仅在显式传入 `--shell <path>` 时派生单一受信任 Shell 进程；默认模式与 `--shell-fd <N>` 均不 fork）。
- 严禁运行时浮点运算与动态堆分配热路径，不向 `user/wm` 引入 `libgui` 控件/主题/平台运行时。

---

## 2. 特权 Shell FD 注入与信任模型

### 2.1 为什么不能依赖文件系统 Socket 或客户端自报
OS01 当前为单用户环境，`/tmp/wm.sock` 对本机所有用户态进程可连接；若仅凭 `WM_REQ_HELLO` 中的能力位或额外监听路径鉴权，任何恶意或普通应用进程均可伪造 Shell 身份关闭或操纵其他窗口。因此遵循 `GUI-6_MASTER_DESIGN.md` §2.7，采用基于内核能力传递（Capability-based FD Inheritance）的 `socketpair(AF_UNIX, SOCK_STREAM, 0, sv)` 预连接注入方案。

### 2.2 两种启动链路（覆盖外部 Supervisor / 测试与 CLI 启动）

| 模式 | CLI / API 入口 | 适用场景 | 生命周期与清理 |
|---|---|---|---|
| **模式 A：外部注入（核心原语）** | `wm --shell-fd <N>` + `wm_server_attach_privileged_fd(srv, fd)` | C 启动器、`init`、宿主 `hosttests`、QEMU 集成测试 | 父进程创建 `socketpair`，将 `sv[0]`（清 `FD_CLOEXEC`）传给 `wm --shell-fd N`，将 `sv[1]` 传给受信任 Shell（`WM_SHELL_FD` / `--shell-fd`）。`wm` 不 fork 子进程。 |
| **模式 B：WM 受控派生单一 Shell** | `wm --shell <path>`（与 `--shell-fd` 互斥） | 交互式 `busybox ash` 启动（POSIX sh 无法直接调用 `socketpair(2)`） | `wm` 在 `wm_server_listen` 成功且 `kqueue` 就绪后，创建 `socketpair(AF_UNIX, SOCK_STREAM, 0, sv)`：`sv[0]` 注入 `wm_server_attach_privileged_fd()`；`fork()` 后父进程关闭 `sv[1]` 并显式将 `srv.clients[srv.shell_client_idx].peer_pid = (uint32_t)shell_pid`；子进程仅保留 `0/1/2` 与 `sv[1]`（清除 `sv[1]` 的 `FD_CLOEXEC`，其余 fd 已设 `FD_CLOEXEC`），设置环境变量 `WM_SHELL_FD=<sv[1]>` 与 `WM_SOCKET=<sock_path>`，恢复信号掩码与默认处置后 `execv(<path>, ...)`。 |

> **互斥、校验与 `kqueue` 容量规则**：
> - 同时传入 `--shell-fd` 与 `--shell` 时，`wm` 立即报错退出（exit code 1）。
> - `--shell-fd <N>` 要求 `N >= 3`（拒绝 stdin/stdout/stderr），且 `getsockopt(N, SOL_SOCKET, SO_TYPE, &stype, &slen)` 返回 `0` 且 `stype == SOCK_STREAM`；失败时打印诊断并退出，不启动事件循环。
> - 模式 B 下，`wm_main.c` 将 `init_ev[7]` 扩容为 **`struct kevent init_ev[8]`**（避免当 `tcp_listen_fd >= 0` 且 `mouse_fd >= 0` 时与 `SIGCHLD` 越界），并将 `SIGCHLD` 预先加入 `sigprocmask(SIG_BLOCK)` 后注册 `EVFILT_SIGNAL`。收到 `SIGCHLD` 时用 `waitpid(shell_pid, &st, WNOHANG)` 非阻塞回收并清空 `shell_pid`（不自动重启）；`wm` 正常退出时若 `shell_pid > 0`，先发送 `SIGTERM` 并限时等待（最多 500 ms 轮询 `waitpid(WNOHANG)`），超时发送 `SIGKILL` 并回收，防止僵尸进程。

### 2.3 服务端特权连接约束（`user/wm/wm_server.{h,c}`）

在 `wm_client_conn_t` 与 `wm_server_t` 中增加最小状态：
- `wm_client_conn_t.is_privileged_shell`（`bool`，默认 `false`）
- `wm_server_t.shell_client_idx`（`uint32_t`，未连接时为 `WM_MAX_CLIENTS`）
- `wm_server_t.shell_list_gen`（`uint32_t`，单调递增，每次推送 `WM_EVT_SHELL_WINDOW_LIST` 加 1）
- `wm_server_t.shell_list_dirty`（`bool`，场景变更置位，由 `wm_server_flush_shell_events()` 合并发射）

**初始化与安全不变量**：
1. **显式初始化**：`wm_server_init()` 在 `memset(srv, 0, sizeof(*srv))` 之后**必须显式设置 `srv->shell_client_idx = WM_MAX_CLIENTS;`**（否则默认 `0` 会误将 `clients[0]` 视为特权槽并导致首次注入误报 `EBUSY`）。
2. **单特权槽位**：`wm_server_attach_privileged_fd(srv, fd)` 检查 `srv->shell_client_idx == WM_MAX_CLIENTS`，若已存在特权连接则拒绝返回 `-1`（`errno = EBUSY`）。校验 `fd` 为有效的 `SOCK_STREAM` 后，设置 `O_NONBLOCK` 与 `FD_CLOEXEC`，读取 `SO_PEERCRED`（若返回 `cred.pid > 0` 则记录 `peer_pid`，否则允许 `0`；注：OS01 `socketpair` 的 `SO_PEERCRED` 记录的是创建者 PID，因此模式 A 下 `peer_pid` 为启动器 PID，模式 B 下由父进程在 `fork()` 后显式覆盖为子进程 `shell_pid`），分配空闲 `clients[slot]`，置 `c->is_privileged_shell = true`、`srv->shell_client_idx = slot`、`c->chan.transport = WM_PROTO_TRANSPORT_UNIX`。
3. **普通连接零提权**：`wm_server_accept_pending()` 与 `wm_server_accept_tcp_pending()` 接受的连接恒有 `is_privileged_shell = false`。
4. **握手能力裁剪（`srv_on_hello`）**：
   - 仅当 `!c->is_tcp && c->is_privileged_shell && (req->capabilities & WM_CAP_SHELL_MGMT) != 0u` 时，服务端才在 `welcome_caps` 中置入 `WM_CAP_SHELL_MGMT`。
   - 普通 UNIX 连接或 TCP 连接即便在 `WM_REQ_HELLO` 中携带 `WM_CAP_SHELL_MGMT`，服务端也必须静默剥离（`WELCOME` 不回送该位，`chan.negotiated_caps` 不含该位），随后若该连接发送任何 `WM_REQ_SHELL_*` 请求，由 IDL 生成的分发器 `wm_proto_dispatch_req()` 在步骤 4（能力检查）直接拦截并返回 `WM_ERR_PROTOCOL`。
5. **首帧同步快照**：特权连接完成 `WM_REQ_HELLO` 协商 `WM_CAP_SHELL_MGMT` 后，紧随 `WM_EVT_WELCOME` 立即置 `srv->shell_list_dirty = true` 并调用 `wm_server_flush_shell_events(srv)`，确保 Shell 无需额外轮询即可获知当前全部已映射 `NORMAL` 窗口与三形态/主题/缩放状态。
6. **断连清理**：`wm_server_drop_client(srv, client_idx)` 若发现 `client_idx == srv->shell_client_idx`，立即重置 `srv->shell_client_idx = WM_MAX_CLIENTS` 与 `srv->shell_list_dirty = false`。

---

## 3. `wm_proto` 协议扩展（`libwm/proto/wm.ipc` 单一真源）

所有新增常量、枚举、结构体、请求与事件均声明于 `libwm/proto/wm.ipc`，通过 `scripts/gen_ipc.py` 自动生成六份 C11 产物（零隐式 padding、LP64 对齐断言与最大载荷静态断言）。

### 3.1 `scripts/gen_ipc.py` 结构体尾载荷校验增强

当前 `scripts/gen_ipc.py` 的 `emit_encode_fn()` / `emit_decode_fn()` 仅对定长头部 `m.fields` 生成字段约束校验，未对 `tail <struct> items[count]` 中每个结构体元素的 `enum` / `cstr` / `zero` / `range` / `mask` 字段生成校验。为保持 `.ipc` 单一真源并避免手工校验遗漏：
- 扩展 `scripts/gen_ipc.py`：当消息的 `m.tail` 元素类型为 `ast.struct_map` 中的 `StructDecl` 且结构体存在任意带约束字段（`enum`、`cstr`、`zero`、`min/max/mask`）时，在生成的 `encode` 与 `decode` 函数中追加循环 `for (size_t i = 0; i < (size_t)count; ++i)`，逐项复用 `emit_field_validation()` 校验每个元素的全部字段（包括 `wm_shell_window_info.layer`、`wm_shell_window_info.mode` 的枚举合法性及 `title[64]` 的 NUL 终结）。
- 对无约束结构体尾载荷（如现有 `wm_rect` 的 `damage` 消息），零额外循环开销，既有生成代码保持等价。

### 3.2 新增常量、标志位与枚举

```ipc
const WM_SHELL_MAX_WINDOWS = 32;

// 追加至现有 flags wm_surface_flags : u32
WM_SURFACE_FLAG_AUTO_DISMISS = 1 << 3

// 追加至现有 flags wm_cap_flags : u32
WM_CAP_SHELL_MGMT = 1 << 6

flags wm_input_rect_flags : u32 {
    WM_INPUT_RECT_CUSTOM = 1 << 0,
}

enum wm_dismiss_reason : u32 {
    WM_DISMISS_OUTSIDE_CLICK = 1,
}

flags wm_shell_win_flags : u32 {
    WM_SHELL_WIN_FOCUSED    = 1 << 0,
    WM_SHELL_WIN_MINIMIZED  = 1 << 1,
    WM_SHELL_WIN_RESIZABLE  = 1 << 2,
    WM_SHELL_WIN_DECORATED  = 1 << 3,
    WM_SHELL_WIN_FIXED_SIZE = 1 << 4,
}

flags wm_shell_state_flags : u32 {
    WM_SHELL_STATE_COMPACT_SPLIT = 1 << 0,
    WM_SHELL_STATE_DARK_MODE     = 1 << 1,
    WM_SHELL_STATE_SHOW_DESKTOP  = 1 << 2,
}

enum wm_shell_win_mode : u32 {
    WM_SHELL_MODE_FLOATING    = 0,
    WM_SHELL_MODE_MAXIMIZED   = 1,
    WM_SHELL_MODE_TILED_LEFT  = 2,
    WM_SHELL_MODE_TILED_RIGHT = 3,
    WM_SHELL_MODE_FULLSCREEN  = 4,
}

enum wm_shell_action : u32 {
    WM_SHELL_ACT_ACTIVATE             = 0,
    WM_SHELL_ACT_MINIMIZE             = 1,
    WM_SHELL_ACT_RESTORE              = 2,
    WM_SHELL_ACT_TOGGLE_MAXIMIZE      = 3,
    WM_SHELL_ACT_TOGGLE_FULLSCREEN    = 4,
    WM_SHELL_ACT_TILE_LEFT            = 5,
    WM_SHELL_ACT_TILE_RIGHT           = 6,
    WM_SHELL_ACT_CLOSE                = 7,
    WM_SHELL_ACT_SHOW_DESKTOP         = 8,
    WM_SHELL_ACT_TOGGLE_COMPACT_SPLIT = 9,
    WM_SHELL_ACT_CLOSE_ALL            = 10,
}

enum wm_shell_hotkey_id : u32 {
    WM_SHELL_HK_LAUNCHER = 1,
    WM_SHELL_HK_OVERVIEW = 2,
}

flags wm_shell_cfg_mask : u32 {
    WM_SHELL_CFG_SCALE      = 1 << 0,
    WM_SHELL_CFG_THEME_SEED = 1 << 1,
    WM_SHELL_CFG_DARK_MODE  = 1 << 2,
    WM_SHELL_CFG_FOCUS_RING = 1 << 3,
}

struct wm_shell_window_info {
    u32 handle;
    u32 pid;
    enum wm_layer layer;
    enum wm_shell_win_mode mode;
    u32 flags [mask=WM_SHELL_WIN_FOCUSED | WM_SHELL_WIN_MINIMIZED | WM_SHELL_WIN_RESIZABLE | WM_SHELL_WIN_DECORATED | WM_SHELL_WIN_FIXED_SIZE];
    i32 frame_x;
    i32 frame_y;
    u32 frame_w;
    u32 frame_h;
    cstr[WM_TITLE_MAX] title;
}
```

> **静态布局与容量校验**：
> - `sizeof(wm_shell_window_info_t) == 100` 字节（9 个 4 字节标量 + 64 字节 `title`，4 字节对齐，零隐式填充）。
> - 在 `user/wm/wm_server.c` 中通过 `_Static_assert` 断言 `WM_SHELL_MODE_*` 与 `WM_WIN_MODE_*`、`WM_SHELL_HK_*` 与 `WM_SHELL_HOTKEY_*` 数值一一相等。

### 3.3 新增请求与事件门控总表

| Opcode | 名称 | 方向 | `obj` | `phase` | `transport` | `min_ver` | `cap` | 载荷布局与约束 |
|---|---|---|---|---|---|---|---|---|
| `0x0011` | `create_layer_surface_v2` | req（既有扩展） | `root` | `ready` | `any` | 1 | `WM_CAP_LAYER_V2` | 保持 116 字节 ABI 不变；`wm.ipc` 中 `flags [mask=...]` 追加 `WM_SURFACE_FLAG_AUTO_DISMISS`；`libwm/src/wm_proto.c` 的 `wm_proto_validate_layer_v2()` 仅对 `WM_LAYER_OVERLAY` 放行该位 |
| `0x0012` | `set_input_rect` | req | `surface` | `ready` | `any` | 1 | `WM_CAP_LAYER_V2` | `u32 flags [mask=WM_INPUT_RECT_CUSTOM]`, `u32 x`, `u32 y`, `u32 w`, `u32 h`, `zero u32 reserved`（24 B） |
| `0x0013` | `shell_list_windows` | req | `root` | `ready` | `unix` | 1 | `WM_CAP_SHELL_MGMT` | `u32 serial`, `zero u32 reserved`（8 B） |
| `0x0014` | `shell_window_action` | req | `root` | `ready` | `unix` | 1 | `WM_CAP_SHELL_MGMT` | `u32 target_handle`, `enum wm_shell_action action`, `zero u32 reserved0`, `zero u32 reserved1`（16 B） |
| `0x0015` | `shell_set_config` | req | `root` | `ready` | `unix` | 1 | `WM_CAP_SHELL_MGMT` | `u32 field_mask [mask=WM_SHELL_CFG_SCALE \| WM_SHELL_CFG_THEME_SEED \| WM_SHELL_CFG_DARK_MODE \| WM_SHELL_CFG_FOCUS_RING]`, `u32 scale_pct`, `u32 theme_seed`, `u32 dark_mode`, `u32 focus_ring_dp`, `zero u32 reserved`（24 B） |
| `0x010C` | `shell_window_list` | evt | `root` | `ready` | `unix` | 1 | `WM_CAP_SHELL_MGMT` | `u32 generation`, `u32 focused_handle`, `u32 form_factor [range=0..2]`, `u32 scale_pct`, `u32 flags [mask=0x7]`, `u32 count [max=32]`, `tail wm_shell_window_info windows[count]`（24 + 100×count ≤ 3224 ≤ 4096 B） |
| `0x010D` | `shell_hotkey` | evt | `root` | `ready` | `unix` | 1 | `WM_CAP_SHELL_MGMT` | `enum wm_shell_hotkey_id hotkey`, `zero u32 reserved`（8 B） |
| `0x010E` | `dismiss` | evt | `surface` | `ready` | `any` | 1 | `WM_CAP_LAYER_V2` | `enum wm_dismiss_reason reason`, `zero u32 reserved`（8 B） |

> **事件侧门控说明与 `tools/wm-viewer` 兼容性**：
> - `wm_proto_dispatch_req()` 严格强制检查 `transport`、`min_ver`、`cap`、`obj`、`phase` 与字段约束；`wm_proto_dispatch_evt()` 仅检查 `direction`、`phase`、`obj` 与字段约束（事件上的 `cap`/`transport` 作为协议元数据与服务端发送侧保证）。
> - `tools/wm-viewer/wm_viewer_core.c` 不协商 `WM_CAP_LAYER_V2` 与 `WM_CAP_SHELL_MGMT`，其 `s_viewer_req_ops` 对 4 个新请求回调显式置 `NULL`（由 IDL 分发器在能力门控阶段直接返回 `WM_ERR_PROTOCOL`），不增加任何 viewer 运行时逻辑。
> - `WM_REQ_CREATE_SURFACE`（`0x0002`）与 `WM_REQ_CREATE_LAYER_SURFACE`（`0x0010`）的 `flags` 掩码保持不变，仍拒绝 `WM_SURFACE_FLAG_AUTO_DISMISS`。

### 3.4 Shell 管理语义细则

1. **`WM_EVT_SHELL_WINDOW_LIST` 快照内容与合并发射**：
   - 仅枚举满足 `w->in_use && w->mapped && w->layer == WM_LAYER_NORMAL` 的窗口（`BACKGROUND`/`TOP`/`OVERLAY` 不纳入应用任务列表，避免 Shell 自己的面板或弹窗污染任务栏/Overview）。
   - **排序顺序**：按 `scene->z_order` **自顶向下（MRU 顺序）**填充，即最近聚焦/最上层应用排在索引 0，Shell 的 Dock/Overview 无需二次排序。
   - **头部元数据**：
     - `generation`：每次实际发送时递增（从 1 起，溢出回绕跳过 0）。
     - `focused_handle`：当前 `scene->focused_win` 若属于已映射 `NORMAL` 窗口则填其 `handle`，否则为 `0`。
     - `form_factor`：`scene->form_factor`（`0=Desktop, 1=Compact, 2=Mobile`）。
     - `scale_pct`：`scene->scale_pct`（100..250）。
     - `flags`：`WM_SHELL_STATE_COMPACT_SPLIT`（`scene->compact_split`）、`WM_SHELL_STATE_DARK_MODE`（`scene->dark_mode`）、`WM_SHELL_STATE_SHOW_DESKTOP`（存在至少一个 `show_desktop_hidden == true` 的已映射 `NORMAL` 窗口）。
   - **触发与合并机制**：
     - `wm_scene_ops_t` 新增可选回调 `void (*on_shell_windows_changed)(void *ctx)`。在 `wm_scene.c` 中，凡导致已映射 `NORMAL` 窗口集合、标题、焦点、Z-order、模式、最小化、`show_desktop_hidden`、几何（`apply_commit_size` / 移动结束 / 布局变化）、`scale_pct`、`form_factor`、`compact_split` 发生改变的路径，均调用 `notify_shell_windows_changed(scene)`，服务端仅置位 `srv->shell_list_dirty = true`。
     - `wm_server_flush_shell_events(wm_server_t *srv)` 在特权 Shell 已握手且 `shell_list_dirty == true` 时编码并入队一帧 `WM_EVT_SHELL_WINDOW_LIST`，然后清零 `shell_list_dirty`。在 `wm_server_handle_client_read()` 末尾、`wm_server_drain_releases()` 末尾以及 `wm_main.c` 每轮渲染/刷新前调用，既合并同一操作内的多次状态变更（如最小化同时触发焦点切换与 Z-order 调整只推 1 帧），又保证单测与主循环均确定性刷新。
     - 收到 `WM_REQ_SHELL_LIST_WINDOWS` 时，立即强制置 `shell_list_dirty = true` 并调用 `wm_server_flush_shell_events(srv)`（即使此前无变化也回推一份最新快照）。

2. **`WM_REQ_SHELL_WINDOW_ACTION` 执行与错误码**：
   - **全局动作**（`SHOW_DESKTOP`、`TOGGLE_COMPACT_SPLIT`、`CLOSE_ALL`）：
     - 要求 `target_handle == 0u`，否则返回 `WM_ERR_INVALID_ARG`。
     - `SHOW_DESKTOP`：调用 `wm_scene_toggle_show_desktop(&srv->scene)`。
     - `TOGGLE_COMPACT_SPLIT`：**显式检查 `if (srv->scene.form_factor == WM_FORM_COMPACT)`** 再调用 `wm_scene_toggle_compact_split(&srv->scene)`；非 Compact 形态下为严格无副作用 no-op（不翻转 `compact_split`、不触发全屏损伤、返回成功）。
     - `CLOSE_ALL`：收集当前所有 `in_use && mapped && layer == WM_LAYER_NORMAL` 的窗口句柄快照，逐一通过 `ops.emit_close` 发送 `WM_EVT_CLOSE`（优雅关闭，由应用自行退出并回收资源）。
   - **单窗口动作**（`ACTIVATE`、`MINIMIZE`、`RESTORE`、`TOGGLE_MAXIMIZE`、`TOGGLE_FULLSCREEN`、`TILE_LEFT`、`TILE_RIGHT`、`CLOSE`）：
     - 要求 `target_handle != 0u`，否则返回 `WM_ERR_INVALID_ARG`。
     - 查找 `wm_scene_get_window(&srv->scene, req->target_handle)`：不存在或 `!w->mapped` 返回 `WM_ERR_INVALID_OBJECT`；`w->layer != WM_LAYER_NORMAL` 返回 `WM_ERR_INVALID_ARG`。
     - `ACTIVATE`：若 `w->minimized` 则调用 `wm_scene_restore_window(&srv->scene, h)`，否则调用 `wm_scene_raise(&srv->scene, h)` + `wm_scene_set_focus(&srv->scene, h)`。
     - `MINIMIZE`：`wm_scene_set_minimized(&srv->scene, h, true)`。
     - `RESTORE`：若 `w->minimized` 则 `wm_scene_restore_window(&srv->scene, h)`；否则若 `w->mode != WM_WIN_MODE_FLOATING` 则 `wm_scene_set_window_mode(&srv->scene, h, WM_WIN_MODE_FLOATING)`（已在 `FLOATING` 且未最小化时仍置顶聚焦）。
     - `TOGGLE_MAXIMIZE` / `TOGGLE_FULLSCREEN` / `TILE_LEFT` / `TILE_RIGHT`：调用对应 `wm_scene_*` API；若因 `fixed_size` 或非 `RESIZABLE` 返回 `-1`，则向 Shell 回送 `WM_ERR_INVALID_ARG`。
     - `CLOSE`：调用 `ops_emit_close(srv, w)` 发送 `WM_EVT_CLOSE`。

3. **`WM_REQ_SHELL_SET_CONFIG` 运行时配置更新**：
   - `field_mask == 0u` 返回 `WM_ERR_INVALID_ARG`。
   - 先完整预校验所有置位字段（原子性：任一字段非法则整体拒绝返回 `WM_ERR_INVALID_ARG`，不产生部分生效）：
     - `WM_SHELL_CFG_SCALE`：`scale_pct` 必须在 `[100, 250]`。
     - `WM_SHELL_CFG_THEME_SEED`：`theme_seed <= (uint32_t)GFX_SEED_CLAY`（0..3）。
     - `WM_SHELL_CFG_DARK_MODE`：`dark_mode <= 1u`。
     - `WM_SHELL_CFG_FOCUS_RING`：`focus_ring_dp <= 2u`。
   - 预校验通过后一次性应用至 `srv->scene`：更新 `theme_seed` / `dark_mode` / `focus_ring_dp`；若 `WM_SHELL_CFG_SCALE` 置位则调用 `wm_scene_set_scale(&srv->scene, req->scale_pct)`（自动重算 `form_factor`、所有窗口 SSD 度量与三形态重排），否则显式调用 `wm_scene_damage_screen(&srv->scene, (wm_irect_t){0, 0, srv->scene.screen_w, srv->scene.screen_h})` 触发全屏 SSD 重绘，并置 `srv->shell_list_dirty = true`（`WM_EVT_SHELL_WINDOW_LIST` 回显最新 `scale_pct`、`form_factor` 与 `WM_SHELL_STATE_DARK_MODE`；`theme_seed` 与 `focus_ring_dp` 由 `--probe` 观测）。

4. **`WM_EVT_SHELL_HOTKEY` 热键转发**：
   - `wm_server.c` 在 `wm_scene_ops_t` 中接入 `ops_on_shell_hotkey(void *ctx, wm_shell_hotkey_t hk)`（保持 `GUI-6B` 定义的 `void` 回调签名，不破坏 `test_wm_hotkeys.c`）。
   - 当 `srv->shell_client_idx < WM_MAX_CLIENTS` 且该特权连接已协商 `WM_CAP_SHELL_MGMT` 时，编码并入队 `WM_EVT_SHELL_HOTKEY(hotkey = hk)`；若无特权 Shell 连接则静默丢弃。

---

## 4. Layer V2 增强：`input_rect` 与 Overlay 外部点击 Dismiss

### 4.1 `WM_REQ_SET_INPUT_RECT`（局部命中与点击穿透）

- **数据模型（`wm_window_t`）**：
  - `bool has_input_rect;`（默认 `false`，表示整块可见区域可命中）
  - `wm_rect_t input_rect;`（相对于窗口 `content_rect` 左上角的局部坐标 `{x, y, w, h}`）
- **允许的对象与时机**：
  - 允许在 `WM_LAYER_TOP`、`WM_LAYER_OVERLAY` 以及无装饰 `WM_LAYER_NORMAL`（`(w->flags & WM_SURFACE_FLAG_DECORATED) == 0u`）上调用；在 `WM_LAYER_BACKGROUND` 或带服务端装饰（SSD）的 `NORMAL` 窗口上调用返回 `WM_ERR_INVALID_ARG`（防止破坏 SSD 标题栏与窗口按钮命中）。
  - 允许在窗口首次 `commit` 映射**之前**或**之后**随时调用，便于 Shell 在首帧显示前即锁定精确命中区，也支持弹窗内容尺寸或悬浮胶囊展开时动态更新。
- **参数校验（64 位防溢出）**：
  - `flags == 0u`（恢复全区域）：要求 `x == 0 && y == 0 && w == 0 && h == 0`，否则返回 `WM_ERR_INVALID_ARG`；成功后置 `win->has_input_rect = false`。
  - `flags == WM_INPUT_RECT_CUSTOM`：
    - 校验 `(uint64_t)x + (uint64_t)w <= (uint64_t)win->content_w` 且 `(uint64_t)y + (uint64_t)h <= (uint64_t)win->content_h`，越界返回 `WM_ERR_INVALID_ARG`。
    - **显式允许 `w == 0 || h == 0`**：表示空输入区域（整张表面完全穿透点击与悬停，例如纯视觉浮层或临时禁用的覆层）。
  - **动态尺寸变更保护**：若无装饰可缩放 `NORMAL` 窗口后续经 `wm_scene_apply_commit_size()` 缩小导致原 `input_rect` 超出新 `content_w / content_h`，按新内容边界夹取 `input_rect`（若 `x >= new_w` 或 `y >= new_h` 则退化为空矩形 `w=0, h=0`），绝不产生越界命中。
- **命中测试与 Hover 同步（`user/wm/wm_scene.c`）**：
  - 新增内部辅助 `static wm_irect_t wm_scene_window_input_rect(const wm_scene_t *scene, const wm_window_t *w)`：
    - 先取 `vf = wm_scene_visible_frame(scene, w)`；
    - 若 `!w->has_input_rect` 直接返回 `vf`；
    - 否则取 `cr = wm_window_content_rect(w)`，构造屏幕坐标 `ir = { cr.x + (int32_t)w->input_rect.x, cr.y + (int32_t)w->input_rect.y, (int32_t)w->input_rect.w, (int32_t)w->input_rect.h }`，调用 `wm_irect_t clipped; if (!wm_irect_intersect(vf, ir, &clipped)) return (wm_irect_t){0, 0, 0, 0}; return clipped;`。
  - `wm_scene_hit_test()` 在遍历 `z_order` 时，若 `!wm_irect_contains(wm_scene_window_input_rect(scene, w), px, py)` 则直接 `continue`，使光标与点击自然穿透至下层窗口。
  - `wm_scene_set_input_rect()` 成功后，若窗口已映射且当前无 `pointer_grab_win` 且 `interact_mode == WM_INTERACT_NONE`，立即调用 `sync_hover(scene, scene->ptr_x, scene->ptr_y, scene->ptr_buttons)`，确保悬停状态即时切换（及时发出 `WM_POINTER_LEAVE` / `WM_POINTER_ENTER`）。

### 4.2 Overlay 外部点击自动 Dismiss（`WM_SURFACE_FLAG_AUTO_DISMISS` + `WM_EVT_DISMISS`）

- **声明方式**：
  - 客户端调用 `WM_REQ_CREATE_LAYER_SURFACE_V2` 创建 `WM_LAYER_OVERLAY` 表面时，可在 `flags` 中设置 `WM_SURFACE_FLAG_AUTO_DISMISS`（`1u << 3`）。
  - `libwm/src/wm_proto.c` 中的 `wm_proto_validate_layer_v2()` 仅对 `req->layer == WM_LAYER_OVERLAY` 放行 `WM_SURFACE_FLAG_AUTO_DISMISS`（其余层仍要求 `base->flags == 0u`）。
  - `wm_window_t` 记录 `bool auto_dismiss = (req->layer == WM_LAYER_OVERLAY) && ((req->flags & WM_SURFACE_FLAG_AUTO_DISMISS) != 0u);`。
- **触发条件与按键成对抑制（`suppressed_buttons`）**：
  - 在 `wm_scene_t` 中新增 `uint8_t suppressed_buttons;`（与 `suppressed_keys[32]` 镜像对称，用于记录因外部点击 dismiss 被吞掉的鼠标按键位）。
  - 在 `wm_scene_handle_pointer_at()` 中（在更新 `ptr_x / ptr_y / ptr_buttons` 之后、无 `interact_mode` 且无 `pointer_grab_win` 时）：
    1. **先处理配对释放抑制**：若 `scene->suppressed_buttons != 0u`，计算 `uint8_t released = (uint8_t)(changed_buttons & ~buttons); uint8_t swallow_rel = (uint8_t)(released & scene->suppressed_buttons);`。若 `swallow_rel != 0u`，清除 `scene->suppressed_buttons &= (uint8_t)~swallow_rel;`，并从 `changed_buttons` 中剥离 `swallow_rel`（若剥离后无其他按键变化、无移动且无滚轮，直接 `return`，防止孤儿 release 事件误投递到底层 TopBar/Dock 或应用窗口）。
    2. **处理新按下触发 Dismiss**：计算 `uint8_t newly_pressed = (uint8_t)(changed_buttons & buttons);`。当 `newly_pressed != 0u` 时：
       - 先执行 `wm_hit_zone_t zone = wm_scene_hit_test(scene, px, py, &hit_win)`；
       - 自顶向下扫描 `scene->z_order`：若遇到 `h == hit_win` 停止扫描；若遇到已映射的 `WM_LAYER_OVERLAY` 且 `w->auto_dismiss == true`，因其位于 `hit_win` 之上且未被命中（即点击落在其有效 `input_rect` 之外），通过 `scene->ops.emit_dismiss(scene->ops_ctx, w, WM_DISMISS_OUTSIDE_CLICK)` 发送 `WM_EVT_DISMISS`，并递增 `dismissed_count`。
       - 若 `dismissed_count > 0`：记录 `scene->suppressed_buttons |= newly_pressed;`，**消费本次按键按下事件**并直接返回（不向底层窗口转发 `WM_POINTER_BUTTON`，不切换焦点或触发底层 SSD 拖拽）。
    3. 鼠标移动（hover）与滚轮不触发 `AUTO_DISMISS`；当 `pointer_grab_win != 0` 或 `interact_mode != WM_INTERACT_NONE` 时不触发 `AUTO_DISMISS`。
- **与 `GUI-6D` 的协作**：Shell 收到 Overlay 的 `WM_EVT_DISMISS` 后，按既有异步意图队列销毁对应 Overlay 窗口并释放其 `gui_surface_t`（满足 `GUI-6_MASTER_DESIGN.md` §2.5 按需分配/关闭释放预算约束）。

---

## 5. `libwm` 与 `libgui` 客户端接口设计

### 5.1 `libwm` 公开 API（`libwm/include/wm/wm.h`）

1. **特权 FD 连接入口**：
   ```c
   /*
    * Attach to an already-connected AF_UNIX SOCK_STREAM fd (e.g. inherited
    * WM_SHELL_FD socketpair) and complete WM_REQ_HELLO requesting
    * WM_CAP_SHELL_MGMT in addition to standard UNIX capabilities.
    * Takes ownership of fd on success; caller retains fd on failure.
    */
   wm_client_t *wm_connect_fd(int fd,
                              const wm_callbacks_t *callbacks,
                              void *user_data);
   ```
   - `wm_connect()` 继续作为普通连接入口，**不**在 `WM_REQ_HELLO` 中请求 `WM_CAP_SHELL_MGMT`；仅 `wm_connect_fd()` 请求 `WM_CAP_SHELL_MGMT`（与 `WM_CAP_SHM_FD | WM_CAP_CLIPBOARD | WM_CAP_LAYERS | WM_CAP_LAYER_V2`）。
2. **`wm_callbacks_t` 增量扩展（尾部追加，保持已有字段顺序与零初始化兼容）**：
   ```c
   void (*on_dismiss)(wm_surface_t *surface,
                      uint32_t reason,
                      void *user_data);
   void (*on_shell_window_list)(wm_client_t *client,
                                const wm_evt_shell_window_list_t *ev,
                                const wm_shell_window_info_t *windows,
                                void *user_data);
   void (*on_shell_hotkey)(wm_client_t *client,
                           const wm_evt_shell_hotkey_t *ev,
                           void *user_data);
   ```
3. **Layer V2 与 Shell 管理调用函数**：
   ```c
   /* Update surface local hit-test rect (requires WM_CAP_LAYER_V2).
    * custom==false resets to full surface (x/y/w/h must be 0). */
   int wm_surface_set_input_rect(wm_surface_t *surface,
                                 bool custom,
                                 uint32_t x, uint32_t y,
                                 uint32_t w, uint32_t h);

   /* Privileged shell management APIs (require WM_CAP_SHELL_MGMT; return -1/ENOTSUP otherwise). */
   int wm_shell_list_windows(wm_client_t *client, uint32_t serial);
   int wm_shell_window_action(wm_client_t *client,
                              uint32_t target_handle,
                              wm_shell_action_t action);
   int wm_shell_set_config(wm_client_t *client,
                           const wm_req_shell_set_config_t *cfg);
   ```
   - 保持 `libwm.so` 最小依赖（仅 `DT_NEEDED: /lib/libc.so`），且 `libwm_server.a` 与 `libwm.so` 符号物理隔离不变。

### 5.2 `libgui` 公开 API（`libgui/include/gui/gui_platform.h`）

1. 在 `gui_window_role_t` 尾部追加 `bool auto_dismiss;`（仅在 `layer == GUI_WINDOW_LAYER_OVERLAY` 时映射为 `WM_SURFACE_FLAG_AUTO_DISMISS`；非 Overlay 置 `true` 时 `gui_role_to_wm_params()` 返回 `false`（由调用方转为 `EINVAL`））。
2. 新增局部命中与 Dismiss 回调接口：
   ```c
   typedef void (*gui_dismiss_cb_t)(gui_platform_t *platform,
                                    uint32_t reason,
                                    void *userdata);

   int  gui_platform_set_input_rect(gui_platform_t *platform,
                                    bool custom,
                                    uint32_t x, uint32_t y,
                                    uint32_t w, uint32_t h);
   void gui_platform_set_dismiss_callback(gui_platform_t *platform,
                                          gui_dismiss_cb_t cb,
                                          void *userdata);
   ```
   - `libgui/src/platform.c` 在 `g_wm_callbacks.on_dismiss` 中安全转调 `platform->dismiss_cb(platform, reason, platform->dismiss_userdata)`，遵循与 `on_close` 一致的非重入/意图队列约定。

### 5.3 `user/wm --probe` 向后兼容扩展

在 `user/wm/wm_main.c` `write_probe_state()` 中追加 3 个键并纳入状态哈希：
- `shell_connected=0|1`（特权 Shell 是否已连接并协商 `WM_CAP_SHELL_MGMT`）
- `shell_pid=<uint32>`（模式 B `--shell` 下为派生的子进程 PID；模式 A `--shell-fd` 下为 `SO_PEERCRED` 返回的 `socketpair` 创建者 PID；未连接为 `0`）
- `shell_list_gen=<uint32>`（最近一次发出的 `WM_EVT_SHELL_WINDOW_LIST` 代次）

不改变任何既有探针键名或 `win_N=` 格式，保障 `qemutests/wm_e2e_test.py` 与 `terminal_wm_e2e.py` 零回归。

---

## 6. 错误处理、边界与安全不变量清单

1. **整数溢出防护**：`set_input_rect` 的 `x + w <= content_w` 与 `y + h <= content_h` 全部使用 `uint64_t` 计算；`shell_window_list` 尾载荷长度由 IDL 生成器用 `uint64_t` 校验并静态断言 `<= 4096`。
2. **结构体尾载荷全字段校验**：`scripts/gen_ipc.py` 生成的代码在编解码 `WM_EVT_SHELL_WINDOW_LIST` 时逐项校验每条 `wm_shell_window_info_t` 的 `layer`、`mode` 枚举范围、`flags` 位掩码以及 `title[WM_TITLE_MAX]` NUL 终结，杜绝越界读与非法枚举注入。
3. **特权 FD 防泄漏**：
   - `wm_server_attach_privileged_fd()` 失败时不关闭调用方 fd，调用方（`wm_main.c`）负责关闭；成功后所有权移交 `wm_server_t`，由 `wm_server_drop_client()` / `wm_server_shutdown()` 关闭。
   - `wm_main.c --shell` 在 `fork()` 失败时立即关闭 `sv[0]` 与 `sv[1]`；`execv()` 失败时子进程 `_exit(127)`。
   - 所有非目标 fd（`listen_fd`、`tcp_listen_fd`、`gfx_fd`、`kbd_fd`、`mouse_fd`、`kq`、`sv[0]`）均设 `FD_CLOEXEC`，杜绝特权硬件或监听句柄泄漏给子进程。
4. **慢客户端断连保护**：若特权 Shell 不读取事件导致 `tx_buf` 溢出，`queue_raw_frame()` 沿用既有慢客户端断连策略（`drop_requested = true`），WM 永不阻塞，普通应用窗口与输入继续正常工作。
5. **无特权 Shell 降级**：未启用 `--shell-fd` / `--shell` 或特权 Shell 退出后，WM 继续稳定运行；既有 `/bin/wm` + `/bin/desktop --socket ...` 启动方式 100% 兼容。

---

## 7. 验收矩阵与工程门禁

| 层次 | 验收范围与通过标准 |
|---|---|
| **IDL 一致性与符号审计** | `scripts/gen_ipc.py --check`（`make check-wm-proto`）全绿（含结构体尾载荷 `enum`/`cstr`/`mask` 逐项校验生成器单测）；`libwm.so` / `libwm.a` 不含服务端分发符号；`python3 scripts/audit_libc_api.py --audit` 全绿。 |
| **宿主单测（`hosttests`）** | 1. **IDL 往返与边界**：覆盖 `0x0012`–`0x0015`、`0x010C`–`0x010E` 正常编解码、ABI 大小/偏移断言、截断包、非零 `reserved`、非法枚举（含尾载荷 `wm_shell_window_info` 中非法 `layer`/`mode`/`flags`/未终结 `title`）、越界 `count > 32`。<br>2. **特权 FD 与防提权**：`socketpair` 注入特权连接成功协商 `WM_CAP_SHELL_MGMT`；普通 `accept()` 与 TCP 连接请求 `WM_CAP_SHELL_MGMT` 被静默剥离，发送任意 `WM_REQ_SHELL_*` 返回 `WM_ERR_PROTOCOL`；重复注入第二条特权 FD 返回 `EBUSY`；断连后 `shell_client_idx` 复位。<br>3. **Shell 管理语义**：首帧快照 + 映射/改标题/焦点/模式/最小化/销毁/重排合并推送（MRU 顺序 + `generation` 单调递增）；全部 11 种 `wm_shell_action`（含非 Compact 下 `TOGGLE_COMPACT_SPLIT` 严格无副作用及 `fixed_size`/无效句柄错误码）；`WM_REQ_SHELL_SET_CONFIG` 原子校验、全屏损伤与生效；`Super+Space`/`Super+Tab` 转发 `WM_EVT_SHELL_HOTKEY`。<br>4. **Layer V2 增强**：`set_input_rect` 局部命中、点击穿透、空 `0×0` 穿透、重置全区域、越界/溢出/SSD 窗口拒绝、动态更新触发 `LEAVE/ENTER`、`apply_commit_size` 缩小夹取；`WM_SURFACE_FLAG_AUTO_DISMISS` 仅允许 `OVERLAY`、外部点击触发 `WM_EVT_DISMISS(OUTSIDE_CLICK)` 并成对抑制按下与释放事件（`suppressed_buttons` 不向底层泄漏孤儿 release）、内部点击正常投递不触发 dismiss、pointer grab 期间不误触发。<br>5. **`libwm` & `libgui` 集成**：`wm_connect_fd()`、`wm_surface_set_input_rect()`、`wm_shell_*()` 与 `gui_platform_set_input_rect()` / `gui_platform_set_dismiss_callback()` / `role.auto_dismiss` 端到端通过。<br>6. **`test_wm_tcp` & `wm-viewer`**：验证 TCP 通道下 `WM_CAP_SHELL_MGMT` 被拒绝、无分层能力 viewer 零回归。 |
| **双架构构建与静态门禁** | `PROFILE=x86_64-clang` 与 `PROFILE=aarch64-clang` 完整编译 `libwm`、`libgui`、`wm.elf`、`desktop.elf` 及 `wm-viewer-headless`；`tools/tests/audit_user_pie.py --machine aarch64`、`test-archive-audit`、`check-test-catalog` 与 `test-host` 全绿。 |
| **端到端验证（QEMU / 无头）** | 更新 `docs/gui/gui.md` 与 `docs/roadmap.md`；保留既有 `wm_e2e_test.py` 与 `terminal_wm_e2e.py` 零回归，并新增特权 `--shell-fd` / `--shell` + `input_rect` + Overlay auto-dismiss 验证用例（在具备 Clang 16+ 镜像构建环境执行全量双架构 QEMU 回归）。 |
