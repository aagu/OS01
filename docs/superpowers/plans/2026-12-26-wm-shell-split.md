# wm 桌面壳层拆分实施计划

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 把 `/bin/desktop` 拆成只作为 wm 客户端的单个受信任 shell 进程，内部由顶栏、底部任务栏、工作区内容模块组成独立窗口，背景由 shell 拉起的独立 `/bin/wm_wallpaper` 提供。

**Architecture:** `wm` 保持纯合成器，新增能力协商的分层 v2（anchor/margin/多边 exclusive_zone/keyboard）与四边工作区；libgui 允许一个进程内有多个 windowed 平台并通过公开 API 表达窗口角色；desktop 每个模块是独立 libgui windowed 平台，共享进程内状态，顶栏/任务栏常驻，抽屉/应用共享工作区内容窗口。

**Tech Stack:** C11、libwm、libgui、libgfx、AF_UNIX、TCP/v2、kqueue、Make、hosttests、Python QEMU/QMP。

**Spec:** [wm 桌面壳层拆分设计](../specs/2026-12-26-wm-shell-split-design.md)。执行时同时阅读设计与本计划；任务按依赖顺序实施。

## 全局约束

- 先在独立 worktree 实施（`superpowers:using-git-worktrees`）；fresh worktree 首次执行 `make PROFILE=x86_64-clang lib`。子模块按 AGENTS.md 用本地引用初始化。在实施 worktree 中先 `export PACKAGES_DIR=/home/aagu/os01-packages`，后续 make 命令继承该值。
- `wm` 不再 fork 任何子进程：删除 `--wallpaper`、`--wallpaper-mode`、`--no-wallpaper`、`--exec`、壁纸子进程及 SIGCHLD 回收逻辑。`/bin/desktop` 只作为 wm 客户端；删除 `--windowed`、`--desktop`、`--width`、`--height`、`smoke`、`probe` 及窗口化另起 `/bin/terminal` 分支。
- 单屏、不透明 XRGB8888、固定尺寸 surface：顶栏 `W×32` 顶边 `exclusive_zone=32`；底部任务栏 `W×96` 底边 `exclusive_zone=96`；内容窗口 `W×（H-128）`，四边锚点、margin 上 32/下 96/左右 0。标题固定为 `TopBar`、`TaskBar`、`Drawer`、`App: <registry name>`；壁纸为 `Wallpaper`。
- 分层 v2：`WM_CAP_LAYER_V2 = (1u << 5)`，`WM_REQ_CREATE_LAYER_SURFACE_V2 = 0x0011u`，载荷 116 字节 = 旧 88 字节前缀 + 7 个 uint32（`anchor, margin_top, margin_left, margin_bottom, margin_right, zone_edge, keyboard_interactivity`）。anchor 位依次 top/left/bottom/right = bit0..3；keyboard 依次 none=0/on_demand=1/exclusive=2。
- 预留仅允许 TOP 正 `exclusive_zone`；同边最多一项；合并后工作区宽至少 `WM_MIN_CONTENT_W + 2*WM_SSD_BORDER`（100），高至少 `WM_MIN_WORK_AREA_H`（90）。校验失败不得改变窗口、级联序号、焦点、工作区或损伤。
- shell 只接受 Unix socket/unix://；socket 取非空 `--socket` > 非空 `WM_SOCKET` > `/tmp/wm.sock`。显式空 socket、缺参、未知选项、TCP 地址报错退出。
- 所有模块只使用 `gui_theme` Material 令牌和 libgui 公共 API：不出现私有 libgui 头、后端符号、字面量颜色/字号；审计 ⑤ 放行 `window_title`，继续禁止 `minimize`/`maximize`/`window_decoration`/`title_bar`/`close_button`/`minimize_button`/`maximize_button` 与 `desktop_shell_focus_*`。
- 复用现有 suite/场景，不手写 `register_host_test`/`TEST_BINS`。新增或修改场景后运行 `make regen-test-catalog`，并运行 `make check-scenarios`。以下 `H-WM` 表示依次运行两条宿主命令并核对新增 case 实际执行。扩展已有 suite 时使用其 `HOST_CASE`，同步更新原场景的断言。红测可先因接口缺失而编译失败，须核对首个错误与本任务有关：

```sh
make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES="test_wm_suite test_wm_tcp"
make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES="test_gui_windowed test_desktop_suite"
```

- 每任务先写测试并确认按预期失败，再实现、复跑、提交。涉及用户程序或库时，提交前从根目录依次运行 `make PROFILE=x86_64-clang lib`、`make PROFILE=x86_64-clang sysroot`、`make PROFILE=x86_64-clang user`。提交只包含本任务文件及相关生成物。

## 评审重点

1. 同进程创建/销毁多个 windowed 平台时，`ONSCREEN`/`OFFSCREEN` 仍独占进程且混用返回 EBUSY；单个窗口失败或销毁不能清除其他平台的时钟故障或残留连接（任务 5）。
2. CREATE、首帧、DESTROY 等有界等待在服务端持续发送无关事件、不回 PONG 时必须按单调绝对截止时间超时，不能被无关事件重置（任务 3、4、5）。
3. anchor/margin 算术溢出、同边 zone 冲突、顶+底合并后工作区低于 100×90 时必须拒绝，且不修改场景/焦点/损伤/级联序号（任务 1、2、4）。
4. shell 切换内容时旧内容先确认 DESTROY 再建新窗口；shell 被 SIGKILL 后壁纸通过 `--parent-fd` 管道 EOF 退出，正常退出/wm 断连时回收子进程且无僵尸、无重复壁纸（任务 7、8）。
5. `TOP on_demand` 面板不抢 NORMAL 的映射焦点；销毁内容或点击空白后回到可交互 TOP/TaskBar；HOME 下点壁纸后 ESC/Ctrl+Q 仍到达 shell（任务 2、7、8）。

## 文件与职责

| 路径 | 职责 |
| --- | --- |
| `libwm/include/wm/{wm_proto,wm}.h`、`libwm/src/{wm_proto,wm_client,wm_surface}.c`、`libwm/internal/wm_internal.h` | v2 ABI/校验、能力协商、同步等待、客户端 v2 创建 |
| `user/wm/{wm_scene.[ch],wm_server.[ch],wm_main.c}` | 锚点/工作区/焦点、服务端 v2、纯合成器与探针 |
| `libgui/include/gui/gui_platform.h`、`libgui/src/{platform.c,render.c,input.c}`、`libgui/internal/*` | 多 windowed 平台、中性窗口角色、握手/首帧/销毁确认 |
| `user/desktop/`（`desktop.c`、`desktop_shell.*`、`desktop_state.*`、`desktop_registry.*`、`desktop_apps.*`、`shell_*.[ch]`） | shell 进程、模块窗口、内容/抽屉/应用、壁纸子进程与 CLI |
| `user/wm_wallpaper/main.c` | `--parent-fd` 父进程存活监测 |
| `hosttests/cases/{test_wm_suite,test_wm_tcp,test_gui_windowed,test_desktop_suite}.c`、`hosttests/mk/*.mk`、`hosttests/mock/` | 宿主测试与多连接 mock wm |
| `qemutests/{wm_e2e_test,gui_desktop_test,terminal_wm_e2e,run_test,suites}.py`、`config/test-*`、`docs/gui/gui.md` | QEMU 回归、场景、文档 |

---

### 任务 1　分层 v2 协议 ABI 与纯校验

**Files:** `libwm/include/wm/wm_proto.h`、`libwm/src/wm_proto.c`、`hosttests/cases/test_wm_suite.c`。

**Interfaces:**
- Consumes: 现有 `wm_proto_validate_layer()`、`wm_proto_validate_surface_dims()`。
- Produces:

```c
#define WM_CAP_LAYER_V2                 (1u << 5)
#define WM_REQ_CREATE_LAYER_SURFACE_V2  0x0011u
#define WM_MIN_WORK_AREA_W              100u
#define WM_LAYER_ANCHOR_TOP    (1u << 0)
#define WM_LAYER_ANCHOR_LEFT   (1u << 1)
#define WM_LAYER_ANCHOR_BOTTOM (1u << 2)
#define WM_LAYER_ANCHOR_RIGHT  (1u << 3)
#define WM_LAYER_ANCHOR_MASK   (0xFu)
#define WM_KEYBOARD_NONE       0u
#define WM_KEYBOARD_ON_DEMAND  1u
#define WM_KEYBOARD_EXCLUSIVE  2u
int wm_proto_validate_layer_v2(const wm_req_create_layer_surface_v2_t *req,
                               uint32_t screen_w, uint32_t screen_h);
```

新结构体 `wm_req_create_layer_surface_v2_t` 以 `wm_req_create_layer_surface_t base` 为偏移 0 的旧 88 字节前缀，后追加 7 个 uint32，总长 116；偏移：anchor=88、margin_top=92、margin_left=96、margin_bottom=100、margin_right=104、zone_edge=108、keyboard_interactivity=112。旧结构和旧校验保持不变。

- [ ] 在 proto 组注册 `test_wm_layer_v2_wire`：断言能力位、opcode、`sizeof(wm_req_create_layer_surface_v2_t)==116` 与各字段 `offsetof`；编码 800×32 顶栏请求（anchor TOP|LEFT|RIGHT、zone 32、zone_edge TOP、keyboard ON_DEMAND），核对头部 type/object_id=0/length=116 和字段小端字节；逐字节截断解码返回 0，完整时返回 1。
- [ ] 注册 `test_wm_layer_v2_validate`：表驱动验证合法顶栏、底栏、工作区内容（NORMAL 800×472，anchor 全边，margin top 32/bottom 96，keyboard ON_DEMAND）、居中 OVERLAY；逐项改值断言拒绝：flags≠0、未知 anchor 位、未锚定边 margin≠0、双边锚定 `size+margin≠screen`、UINT32_MAX 溢出、zone_edge 与零 zone 共存、zone_edge 未锚定/对边已锚定/margin≠0、zone 不等于高度或宽度、非 TOP 正 zone、BACKGROUND 非全屏或有 anchor/margin/keyboard、keyboard=3、layer=4；同时断言旧 `wm_proto_validate_layer` 返回值不变。
- [ ] 运行 `H-WM`，确认新类型/函数缺失导致失败。
- [ ] 实现结构体、常量、ABI 断言与校验。复用通用尺寸、标题和缓冲校验，单独处理 v2 角色。不得套用旧 TOP 必须铺满全宽或旧 NORMAL 允许装饰的校验。正 zone 的 `zone_edge` 必须是已锚定的唯一单 bit，另测左/右预留、非法多 bit 和正方形角点。`WM_MIN_WORK_AREA_H` 检查沿用现有 90；校验所有加减用 64 位宽整数。
- [ ] 运行 `make regen-test-catalog` 和 `H-WM`，两个新 case 与原 proto 用例通过。提交 `feat(wm): define layered surface v2 wire contract`。

### 任务 2　场景锚点定位、四边工作区与键盘焦点

**Files:** `user/wm/wm_scene.[ch]`、`hosttests/cases/test_wm_suite.c`。

**Interfaces:**
- Consumes: 任务 1 的 `wm_req_create_layer_surface_v2_t`、常量与 `wm_proto_validate_layer_v2()`。
- Produces:

```c
wm_irect_t wm_scene_work_area(const wm_scene_t *scene);
int wm_scene_validate_layer_v2(const wm_scene_t *scene,
                               const wm_req_create_layer_surface_v2_t *req);
wm_window_t *wm_scene_create_layer_window_v2(wm_scene_t *scene, uint32_t client_idx,
                                             const wm_req_create_layer_surface_v2_t *req);
```

`wm_scene_t` 增加工作区四边值字段 `uint32_t work_left, work_right, work_bottom`（保留 `work_top`），`wm_scene_work_area()` 返回 `{x=work_left,y=work_top,w=screen_w-work_left-work_right,h=screen_h-work_top-work_bottom}`；`wm_window_t` 增加 `anchor/margin_top/margin_left/margin_bottom/margin_right/zone_edge/keyboard_interactivity` 与 `bool fixed_size`。`wm_scene_validate_layer_v2` 返回 0 合法，-1 表示同边 zone 冲突/合并工作区低于 100×90 等；容量由创建函数返回 NULL 表示。

- [ ] 在 compositor 组注册 `test_wm_layer_v2_geometry`：800×600 场景创建并映射顶栏（TOP 800×32 anchor TOP|LEFT|RIGHT）、底栏（TOP 800×96 anchor BOTTOM|LEFT|RIGHT）、内容（NORMAL 800×472 anchor 四边 margin 上 32/下 96）。断言 rect 分别为 `(0,0,800,32)`、`(0,504,800,96)`、`(0,32,800,472)`；断言 OVERLAY 无锚点居中向下取整、单边锚点从对应边偏移 margin、某轴无锚点的 NORMAL 用工作区级联并夹取、任意轴越屏或双边尺寸不符被拒；固定尺寸 v2 surface 的 `wm_scene_apply_commit_size` 不改尺寸。
- [ ] 注册 `test_wm_layer_v2_work_area`：先把两个预留分配到场景但未映射，断言 `wm_scene_work_area` 仍为全屏；映射顶栏后 `work_top=32`，映射底栏后 `work_bottom=96`、工作区 `(0,32,800,472)`；断言 `work_left/work_right` 同理；同边第二个正 zone 在 validate 阶段失败且不改变窗口/级联序号/焦点/损伤；合并后高度 89 拒绝（H=217）、90 接受（H=218），宽度边界 99/100 同理；未映射预留不影响工作区但占用名额；销毁/断连释放名额并重新夹取 NORMAL、取消 SSD 交互、全屏损伤；旧正 zone TOP 按顶边处理；级联/拖动/resize/hit-test/`wm_scene_visible_frame` 均按 `wm_scene_work_area()` 裁剪，源坐标偏移仍相对内容原点。
- [ ] 注册 `test_wm_layer_v2_focus_keyboard`：断言 `keyboard=none` 的 TOP 可接收指针但不可聚焦/不可 grab；`on_demand` TOP 首次映射仅在无焦点或焦点为 TOP 时取得焦点，不抢已聚焦 NORMAL，点击后聚焦并可申请 keyboard/pointer grab；`exclusive` 首次映射取得焦点，之后其他窗口可取得焦点；旧 TOP 仍不可聚焦，旧 NORMAL/OVERLAY/主动 BACKGROUND 行为不变；销毁焦点窗口回退顺序为 NORMAL/OVERLAY（自上而下）→ 可交互 TOP → 旧主动 BACKGROUND → 0；`WM_HIT_NONE` 点击只选最上层可交互 TOP，否则清 0；被动背景排除；保留 grab 撤销和 Ctrl+Alt+Esc。
- [ ] 运行 `H-WM`，确认新场景入口缺失导致失败。
- [ ] 实现窗口初始化/定位/工作区计算/焦点规则，将所有现有 `work_top` 布局引用替换为完整工作区矩形，旧窗口保留原有定位策略，普通 NORMAL 按新工作区夹取。v2 NORMAL 的锚定轴保留屏幕坐标，未锚定轴按工作区级联并夹取到屏幕内。固定内容遇左右预留只裁剪，撤销后恢复。旧、新创建共用按边预检，未映射也占名额，只有映射才改变工作区。覆盖旧 TOP 与 v2 底栏共存、双向同边冲突、取消交互后重算悬停及裁剪源偏移。
- [ ] 运行 `make regen-test-catalog` 与 `H-WM`，新增与旧 compositor 用例通过。提交 `feat(wm): add anchored layers, multi-edge work area and keyboard policy`。

### 任务 3　libwm 有界等待、wm 纯合成器与探针字段

**Files:** `user/wm/wm_main.c`、`user/wm/wm_server.[ch]`、`libwm/src/wm_client.c`、`libwm/internal/wm_internal.h`、`hosttests/cases/test_wm_suite.c`、`hosttests/cases/test_wm_tcp.c`。

**Interfaces:**
- Consumes: 任务 2 的场景与现有 PING/PONG 协议。
- Produces:

```c
bool wm_server_mapped_passive_background(const wm_server_t *srv, uint32_t *out_pid);
```

`wm_server_mapped_passive_background` 按 z_order 从上到下找首个已映射 `WM_LAYER_BACKGROUND && passive` 窗口，找到返回 true 并把客户端 `peer_pid`（未知写 0）写入 `*out_pid`。`wm_client_roundtrip(client, timeout_ms)` 语义改为绝对单调截止时间，超时返回 -1 且 `errno=ETIMEDOUT`。

- [ ] 注册 `test_wm_probe_background_helper`：在 wm_server/scene 测试中分别放入未映射背景、映射被动背景、旧主动桌面、多个被动背景，断言 helper 取 z_order 最上层已映射被动背景的 peer_pid、无背景或仅未映射时返回 false/0。注册 `test_wm_roundtrip_deadline`（test_wm_tcp 或 wm_suite 的 loopback server）：mock 服务端每 10ms 发送无关事件但不回 PONG，`timeout_ms=80` 时断言在约 80–250ms 内返回 -1/ETIMEDOUT；正常回 PONG 时返回 0。另测连续可读、发送阻塞、EINTR 和无响应握手。模拟服务端设独立停止期限，红测时也能结束并回收线程。
- [ ] 运行 `H-WM`，确认新 helper 与 deadline 行为失败/超时不符合。
- [ ] `wm_main.c` 删除壁纸路径/flags/启动函数、`--exec` 分支、子进程 PID 跟踪、SIGCHLD 注册与回收逻辑；删除退出时杀壁纸子进程代码。探针改用 `wm_server_mapped_passive_background()` 填 `wallpaper/wallpaper_pid`，新增 `work_left/work_right/work_bottom` 并纳入 hash/输出，保留 `work_top`。未知参数返回 1。
- [ ] `wm_client_roundtrip` 使用 `clock_gettime(CLOCK_MONOTONIC)` 计算绝对截止时间，发送/flush/poll/dispatch/EINTR 重试共享同一预算。抽取内部 deadline 版本，向握手、发送（含 FD）、轮询和收包传递剩余时间，在持续收发循环内也检查截止时间。保留 `timeout_ms<=0` 使用 `WM_HANDSHAKE_TIMEOUT_MS` 的约定。单次同步操作内各阶段共用同一截止时间。
- [ ] 运行 `make regen-test-catalog` 与 `H-WM`，并运行 `make PROFILE=x86_64-clang lib sysroot user` 与 `make PROFILE=aarch64-clang lib sysroot user` 确认 `wm` 编译通过。将 `lib`、`sysroot`、`user` 分开依次执行。提交 `refactor(wm): make compositor child-free and bound client roundtrips`。

### 任务 4　libwm v2 客户端、服务端协商与缓冲尺寸检查

**Files:** `libwm/include/wm/wm.h`、`libwm/src/{wm_client,wm_surface}.c`、`libwm/internal/wm_internal.h`、`user/wm/wm_server.c`、`user/wm/wm_scene.c`、`hosttests/cases/test_wm_suite.c`、`hosttests/cases/test_wm_tcp.c`。

**Interfaces:**
- Consumes: 任务 1、2 的类型/校验/场景创建函数与任务 3 的有界 roundtrip。
- Produces:

```c
typedef struct wm_layer_params {
    uint32_t layer;
    uint32_t exclusive_zone;
    uint32_t flags;
    uint32_t anchor;
    uint32_t margin_top;
    uint32_t margin_left;
    uint32_t margin_bottom;
    uint32_t margin_right;
    uint32_t zone_edge;
    uint32_t keyboard_interactivity;
} wm_layer_params_t;

wm_surface_t *wm_surface_create_layer_ex(wm_client_t *client, uint32_t width, uint32_t height,
                                         const wm_layer_params_t *params, const char *title);
int wm_surface_destroy_confirmed(wm_surface_t *surface, int timeout_ms);
```

- [ ] 在 test_wm_suite 的 server 组注册 `test_wm_layer_v2_server_unix`：复用原始 Unix 连接/PONG 工具，连接 HELLO 同时请求 `WM_CAP_LAYERS | WM_CAP_LAYER_V2` 后断言 WELCOME 同时回送两位；未请求 v2 时发送 v2 返回 PERMISSION；请求后按序验证 115/117 字节长度与非法 object_id 返回 PROTOCOL、非法字段/同边 zone 冲突/合并工作区不足返回 INVALID_ARG、重复 ID 返回 PROTOCOL、容量满返回 NO_MEMORY；验证拒绝前后窗口、级联序号、焦点、工作区、损伤不变；验证顶栏+底栏映射后四边工作区、固定尺寸 NORMAL 的 ATTACH 尺寸不符（如 800×471）被拒且既有 active/额度不变，错误尺寸带 fd 被关闭；销毁与断连释放预留。用第二连接验证旧 TOP 与 v2 底栏双向共存、同边冲突和销毁后复用名额。客户端侧断言 `wm_surface_create_layer_ex` 在未协商 v2 时本地返回 NULL/ENOTSUP 不发帧，静态非法返回 EINVAL，TCP 双缓冲预算超限返回 ENOMEM；`wm_surface_resize` 对所有 v2 表面返回 EINVAL，旧 v1 NORMAL 仍可 resize。
- [ ] 在 test_wm_tcp 注册 `test_wm_layer_v2_inline_budget`：沿用 loopback/v2 帧工具，验证 TCP HELLO/WELCOME 的 `WM_CAP_LAYER_V2` 交集；用同一条原始 TCP 连接发送 `ATTACH_INLINE`，先占一槽 16 MiB，再创建 4096×2048 v2 表面，第一槽成功、第二槽返回 NO_MEMORY 且 `inline_bytes_total` 保持 48 MiB。销毁 16 MiB 表面并用 PONG 确认后，在同一连接重试第二槽成功，额度为 64 MiB。另测错误尺寸拒绝与断连释放预留。
- [ ] 在 `test_wm_suite.c` 用可记录帧序的 mock 断言 CREATE → PING/PONG → ATTACH 两槽 → PING/PONG。CREATE 拒绝时无 ATTACH、无 DESTROY。ATTACH 失败时只发一次 DESTROY 并确认。另测创建和清理阶段各自的错误、丢失 PONG、断连和本地分配失败，验证远端状态未知时连接失效及原始 errno 保留。
- [ ] 运行 `H-WM`，确认 v2 请求与客户端 API 未实现失败。
- [ ] 客户端 HELLO 在 Unix/TCP 均追加 `WM_CAP_LAYER_V2`；服务端仅在请求时回送，按协商结果保存和检查分层能力，不能直接信任 `hello.capabilities`。保留 Unix 既有 SHM/剪贴板通告及旧请求的权限检查。Unix HELLO 维持 v1，TCP HELLO 维持 v2，控制请求沿用现有帧编码。新增服务端 `WM_REQ_CREATE_LAYER_SURFACE_V2` 分派：按长度/能力/object_id/字段/重复/预留/容量语义返回规定错误码；成功调用任务 2 的 `wm_scene_create_layer_window_v2`。libwm 实现 `wm_surface_create_layer_ex`：检查能力、调用 `wm_proto_validate_layer_v2`、TCP 预算、注册表面、标记 `fixed_size=true`（含 NORMAL）、发送 116 字节请求。服务端对 v2 固定尺寸窗口拒绝任何尺寸不符的 SHM/FD/inline ATTACH，在替换 pending/额度前检查；保持旧 v1 路径与 viewer 行为。
- [ ] 将 v2 创建与旧 `wm_surface_create_common` 的立即分配路径分开。libwm 在各阶段按对象和请求类型记录首个 `WM_EVT_ERROR`，继续调用原 `on_error`。PONG 确认处理顺序后再检查阶段错误。CREATE 明确被拒时只注销并释放本地对象。只有确认成功才调用 `wm_surface_alloc_pair`，两槽确认后才返回表面。已创建后失败走一次确认销毁，避免旧回滚路径重复发送。阶段错误和清理错误分开记录。PERMISSION→EACCES、INVALID_ARG→EINVAL、NO_MEMORY→ENOMEM、PROTOCOL→EPROTO。
- [ ] `wm_surface_destroy_confirmed` 消费表面，检查 DESTROY 发送结果、PONG 和对应错误，始终释放本地对象。创建失败返回 NULL，若远端状态不明或清理无法确认，先标记连接失效，让调用方通过 `wm_client_is_connected` 区分可恢复失败。确认销毁失败返回 -1，禁止继续复用该连接。保留旧异步入口。
- [ ] 运行 `make regen-test-catalog` 与 `H-WM`，检查 Unix/TCP、旧协议兼容和 ABI 断言。提交 `feat(wm): wire layered surface v2 with fixed-size buffers`。

### 任务 5　libgui 多 windowed 平台与公开窗口角色/确认接口

**Files:** `libgui/include/gui/gui_platform.h`、`libgui/src/platform.c`、`libgui/src/render.c`（如需）、`libgui/src/input.c`（如需）、`libgui/internal/*`、`hosttests/cases/test_gui_windowed.c`、`hosttests/cases/test_gui_platform.c`、`hosttests/mock/mock_wm_multi.[ch]`、`hosttests/mk/gui.mk`。

**Interfaces:**
- Consumes: 任务 4 的 `wm_surface_create_layer_ex()`、`wm_surface_create()`、`wm_surface_destroy_confirmed()` 与任务 3 的有界 `wm_client_roundtrip()`。
- Produces:

```c
typedef enum {
    GUI_WINDOW_LAYER_NORMAL = 0,
    GUI_WINDOW_LAYER_TOP = 1,
    GUI_WINDOW_LAYER_BACKGROUND = 2,
    GUI_WINDOW_LAYER_OVERLAY = 3
} gui_window_layer_t;
#define GUI_WINDOW_ANCHOR_TOP    (1u << 0)
#define GUI_WINDOW_ANCHOR_LEFT   (1u << 1)
#define GUI_WINDOW_ANCHOR_BOTTOM (1u << 2)
#define GUI_WINDOW_ANCHOR_RIGHT  (1u << 3)
typedef enum {
    GUI_WINDOW_KEYBOARD_NONE = 0,
    GUI_WINDOW_KEYBOARD_ON_DEMAND = 1,
    GUI_WINDOW_KEYBOARD_EXCLUSIVE = 2
} gui_window_keyboard_t;
typedef struct {
    gui_window_layer_t layer;
    uint32_t anchor;
    uint32_t exclusive_zone;
    uint32_t zone_edge;
    uint32_t margin_top;
    uint32_t margin_left;
    uint32_t margin_bottom;
    uint32_t margin_right;
    gui_window_keyboard_t keyboard;
} gui_window_role_t;
typedef struct {
    uint32_t width;
    uint32_t height;
    bool supports_layers;
    bool supports_layer_v2;
} gui_screen_info_t;

int gui_query_screen(const char *wm_socket_path, gui_screen_info_t *out_info);
gui_platform_t *gui_platform_create_windowed(const gui_config_t *cfg,
                                             const gui_window_role_t *role,
                                             const gui_screen_info_t *expected,
                                             bool *out_remote_uncertain);
int gui_platform_confirm_first_frame(gui_platform_t *platform, uint32_t timeout_ms);
int gui_platform_destroy_confirmed(gui_platform_t *platform, uint32_t timeout_ms);
```

- `gui_query_screen` 只握手后断开。空/缺省路径沿用 libwm 默认地址。失败返回 -1 并保留 errno。
- `gui_platform_create_windowed` 要求 `cfg->mode==GUI_MODE_WINDOWED`，保留 `gui_config_t` 布局。role 为 NULL 时走旧路径，显式角色要求 `window_flags=0`，逐项转换 GUI 枚举（GUI NORMAL=0，WM BACKGROUND=0，禁止直接强转）。shell 传入握手结果 expected，在发 CREATE 前核对本次连接的屏幕尺寸和能力。v2 使用任务 4 的分阶段确认。
- 创建入口先将必填的 `*out_remote_uncertain` 置 false。若已发送请求且连接失效或回滚未确认，在断开前置 true。已确认创建后发生本地分配失败也要确认销毁。调用方据此决定回 HOME 或退出，保留首次失败的 errno。
- `gui_platform_confirm_first_frame` 在同一截止时间内驱动有效提交，处理 EAGAIN、待发送数据和缓冲释放，检查 COMMIT 对应错误及 PONG。确认期间和其后的异步错误按对象和请求类型锁存，交给 step 或同步入口处理。
- `gui_platform_destroy_confirmed` 消费平台和挂接的输入，调用任务 4 的确认销毁后断开连接。确认成功返回 0，失败返回 -1 并完成本地清理。对已进入终止态的窗口，保留远端状态及错误，避免 `enter_terminal_state` 提前断连或重复销毁。连接已断且未确认销毁时必须返回失败。
- ONSCREEN/OFFSCREEN 独占进程，混用返回 EBUSY。同一线程可有多个 windowed 平台。首个平台创建前与最后一个平台销毁后重置全局 tick，中途失败或单个销毁不能清除其他平台的时钟故障。

- [ ] 提取共享多连接 mock 到 `hosttests/mock/mock_wm_multi.[ch]`，在 `hosttests/mk/gui.mk` 将对象链接到 `test_gui_windowed.elf` 和 `LINK_GROUP_desktop-suite`。保留原单连接测试的 1024×768 配置。新 mock 设 800×600，HELLO 回送两项分层能力，沿用具名 `WM_REQ_ATTACH_SHM`，不通告 SHM_FD。监听端在查询连接断开后继续接收连接，同时处理三个持久连接，各自记录帧序、注入错误、延迟或丢弃 PONG。退出时回收线程和映射。给 `test_gui_windowed.elf` 单独加 `--wrap=clock_gettime`，只在指定测试线程的一次 tick 读时注入故障，其他调用转发给真实时钟。断言前禁止 reset tick。
- [ ] 在 `test_gui_windowed.c` 注册 `test_windowed_multi_platform_lifecycle`：用多连接 mock wm（扩展现有 mock 支持多个客户端、v2 创建、PING/PONG、DESTROY 确认和错误注入）同时创建 3 个 windowed 平台（顶栏 TOP、任务栏 TOP、内容 NORMAL v2），分别创建控件、步进、注入键盘/指针并交错销毁；断言各平台宽高/模式/统计独立；`gui_query_screen` 返回 800×600 和 v2 能力；两个 OFFSCREEN、OFFSCREEN 与 WINDOWED 双向混用及 WINDOWED 后创建 ONSCREEN 返回 EBUSY；制造一个平台 tick 错误后销毁另一个平台，错误平台仍报告原时钟错误。注册 `test_windowed_create_confirm_and_errors`：mock 对 v2 CREATE 返回 INVALID_ARG，`gui_platform_create_windowed` 返回 NULL/EINVAL 且不泄漏连接；ATTACH 失败、DESTROY 无 PONG、DESTROY 返回错误、持续无关事件无 PONG 分别断言有界超时 `ETIMEDOUT` 与 errno/清理行为；确认成功后 `gui_platform_destroy_confirmed` 返回 0。另测屏幕变化、枚举转换、创建失败的远端状态、首帧 EAGAIN/COMMIT 拒绝、终止态断连及销毁后无重复请求。
- [ ] 在 `test_gui_platform.c` 用现有 `gui_test_runtime` 的 fb/gfx 桩成功创建 ONSCREEN，再分别尝试 ONSCREEN、WINDOWED，断言 EBUSY，且未发起 wm 连接。`test_gui_windowed.c` 的 gfx 桩只用于验证未触碰设备。
- [ ] 运行 `H-WM` 和 `make PROFILE=x86_64-clang test-gui-host CASE=platform`，确认新接口与多平台失败。
- [ ] 修改 `platform.c` 全局单例/计数与 tick 重置；新增 `wm_on_error` 记录 object/req/错误码并映射 errno；`gui_platform_create_windowed` 使用角色创建 v2 表面并在创建阶段同步确认；新增 `gui_platform_confirm_first_frame`/`gui_platform_destroy_confirmed`；公开头保持 `gui_config_t` 布局不变，新增中性类型/函数；多平台时所有平台状态（input/surface/buffers/error/terminal_status）完全独立；不改变现有 offscreen/onscreen 行为。
- [ ] 运行 `make regen-test-catalog`、`H-WM` 和 `make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES="test_gui_platform test_gui_lifecycle test_gui_input_suite"`。提交 `feat(libgui): support multiple windowed platforms and role-aware windows`。

### 任务 6　desktop 应用布局与 Material 模块构建器

**Files:** `user/desktop/desktop_apps.[ch]`、`desktop_shell.[ch]`、新增 `shell_widget.[ch]`、`shell_topbar.[ch]`、`shell_taskbar.[ch]`、`shell_content.[ch]`、`user/desktop/app.mk`、`hosttests/mk/gui.mk`、`hosttests/cases/test_desktop_suite.c`。

**Interfaces:**
- Consumes: 现有 `desktop_app_build()` 及 libgui 公共控件/焦点/主题 API（不依赖任务 5 的平台创建）。
- Produces:
  - 共享控件辅助 `shell_widget.h`：`gui_widget_t shell_widget_make(gui_platform_t *, gui_widget_t parent, gui_widget_kind_t)` 等从旧 `desktop_shell.c` 迁出的 appearance/geometry/helper。
  - `shell_topbar.h`：`bool shell_topbar_build(gui_platform_t *platform, gui_input_t *input, desktop_shell_t *shell, gui_widget_t *out_root, gui_widget_t *out_clock, gui_widget_t *out_exit); bool shell_topbar_refresh(gui_platform_t *platform, gui_widget_t clock, time_t now, bool clock_24h);`
  - `shell_taskbar.h`：`bool shell_taskbar_build(gui_platform_t *platform, gui_input_t *input, desktop_shell_t *shell, gui_widget_t *out_root);` 按钮点击投递 `OPEN_APP`/`OPEN_DRAWER`。
  - `shell_content.h`：`bool shell_content_build(gui_platform_t *platform, gui_input_t *input, desktop_shell_t *shell, gui_widget_t *out_root);` 按当前状态构建抽屉或应用（DRAWER 列表含全部注册应用；APP 调 `desktop_app_build`）。
  - 本任务保留旧状态枚举、设置项及调用入口，使 `desktop.c` 和现有测试仍可构建。模块构建器通过已有 `desktop_shell_t` 访问控制器数据，使用传入的 platform/input，模块根与回调上下文分别归各自窗口。从 `desktop_shell_create` 提取只初始化数据、不构建 HOME 的入口。旧入口调用该初始化函数后照常构建 HOME。任务 7 在同一提交中迁移调用者并删除旧入口。

- [ ] 在 `test_desktop_suite.c` 注册模块构建器离屏测试 `test_desktop_module_builders`：用 800×32 离屏平台构建顶栏，断言时钟/Exit 位置与颜色令牌、时钟刷新文本；用 800×96 构建任务栏，断言启动器子集按钮与 Apps 按钮存在/可聚焦、点击投递意图；用 800×352 分别构建 DRAWER、Files/System/Settings 应用内容，断言根尺寸、列表/应用表面存在、焦点项可 Tab 循环、设置应用含时钟/密度；断言无字面量字号、无私有头/后端符号；审计 ⑤ 按 spec 放行 `window_title` 并保留装饰禁用词。
- [ ] 更新 `test_desktop_suite.c` 的 `g_files[]` 和 `hosttests/mk/gui.mk`、`user/desktop/app.mk` 的新源文件清单，补齐新增模块的测试对象及审计范围。运行 `H-WM`，确认缺失构建器导致失败。
- [ ] 从 `desktop_shell.c` 提取共享控件构建逻辑。离屏测试直接按各模块尺寸创建 OFFSCREEN 与 SYNTHETIC 输入，用无 HOME 的初始化入口准备控制器，显式设置待测状态。每次只创建一个平台，销毁后再测下一模块。内容按传入根的尺寸布局，应用栏 40px，工作区内不预留状态栏。旧入口在任务 7 前继续使用原有外层布局。保留文件导航、终端输入、设置联动与旧测试，任务 7 再移除壁纸配色。
- [ ] 运行 `make regen-test-catalog` 与 `H-WM`，按全局约束构建用户程序。提交 `refactor(desktop): extract Material module builders`。

### 任务 7　shell 进程：window 封装、控制器、多窗口事件循环、CLI 与壁纸子进程

**Files:** `user/desktop/{desktop.c,desktop_shell.[ch],desktop_state.[ch],desktop_registry.[ch],desktop_apps.[ch],shell_cli.[ch],shell_window.[ch],shell_topbar.[ch],shell_taskbar.[ch],shell_content.[ch]}`、`user/wm_wallpaper/main.c`、`hosttests/mock/mock_wm_multi.[ch]`、`hosttests/cases/test_desktop_suite.c`、`hosttests/mk/gui.mk`、`user/desktop/app.mk`、`config/packages/desktop/recipe.json`（若链接/启动说明需改）。

**Interfaces:**
- Consumes: 任务 5 的 libgui API 与任务 6 的模块构建器。
- Produces:
  - `desktop_state_t` 删除 `DESKTOP_STATE_SETTINGS`；`desktop_intent_t` 删除 `DESKTOP_INTENT_OPEN_SETTINGS`；`desktop_state_next()` 按 spec 迁移表：三状态 `OPEN_APP(valid id)`→APP；`OPEN_DRAWER`：HOME/APP→DRAWER、DRAWER→HOME；`BACK/ESC`：HOME→HOME、DRAWER/APP→HOME；`NONE` 保持；`OPEN_APP` 用 `desktop_app_id_from_name()` 校验注册表 id，未知 id/非法状态/非法意图返回 `DESKTOP_STATE_INVALID`。Settings 应用成为唯一设置入口。控制器在已是 `APP` 且目标 id 等于当前应用时保留现有内容窗口，不销毁重建。
  - `shell_window.h`:

```c
typedef struct shell_window {
    gui_platform_t *platform;
    gui_input_t *input;
    gui_widget_t root;
    const char *title;
    bool live;
} shell_window_t;
bool shell_window_open(shell_window_t *w, const char *socket_path, const char *title,
                       uint32_t width, uint32_t height, const gui_window_role_t *role,
                       const gui_screen_info_t *expected, bool *out_remote_uncertain,
                       gui_key_handler_t key_handler, void *key_ud);
bool shell_window_confirm(shell_window_t *w, uint32_t timeout_ms);
int shell_window_close(shell_window_t *w, uint32_t timeout_ms);
```

  - 改造 `desktop_shell.[ch]` 为控制器，保留 `desktop_shell_*` 命名，顶栏、任务栏常驻，内容窗口按状态创建/销毁；控制器持有共享设置（clock_24h/density）、应用状态、意图队列、内容代次。
  - 将 CLI 纯解析提取到 `shell_cli.[ch]`，由 `desktop.c` 调用，宿主测试直接链接 `shell_cli.o`，避免引入 `main`。严格按 spec：只接受 `--socket`、`--wallpaper`、`--wallpaper-mode`、`--no-wallpaper`；socket/壁纸语义、参数顺序、错误退出、同 socket 传所有模块与壁纸。
  - `/bin/wm_wallpaper` 增加可选 `--parent-fd N`；`wm_wallpaper/main.c` 在连接前检查父 fd 可读/存活，poll 同时监听 wm fd 与 parent fd，EOF/HUP/错误退出清理；独立启动省略参数。shell 创建管道并把读端通过 `--parent-fd` 传给子进程，子进程关闭继承 shell 连接/模块 fd 与写端，仅保留标准流+读端；shell 在两条面板首帧确认后按参数最多启动一次壁纸；回收/退出/wm 断连按 spec：SIGTERM 限时等待→SIGKILL 回收，正常退出关闭写端，SIGKILL shell 由管道 EOF 使子进程退出。
- [ ] 复用任务 5 的 `hosttests/mock/mock_wm_multi`，在 `test_desktop_suite.c` 注册 `test_shell_multi_window_lifecycle`：mock 提供多连接 v2/wm 协议、PING/PONG、ATTACH/COMMIT/DESTROY 确认和错误注入；在 `gui_test_reset()` 后、启动 mock 前关闭 `g_gui_test_intercept_clock`，使用真实单调时钟直到线程收尾，再恢复原值。期间不再重置 fixture。用真实 libgui windowed 平台和控制器启动模拟 shell，以可注入的壁纸启动回调记录调用次数和顺序，实际 fork/exec 由 QEMU 验证，断言启动顺序为查询屏幕→确认能力/尺寸/工作区下限→依次确认 TopBar、TaskBar 首帧→HOME→启动壁纸；顶栏/任务栏各一连接且标题/层/zone/键盘策略正确、HOME 无内容窗口、OPEN_APP/DRAWER 产生并销毁内容连接（旧 DESTROY 确认后才开新）、重复打开当前应用不重建内容、设置变化只刷新受影响模块、关闭/断连清理、无泄漏；键盘路由断言 Ctrl+Q 优先退出、ESC 先交给内容文件导航再回退、只有内容模块把普通按键交给应用、各模块独立 Tab/Enter 焦点、启动时后映射的 TaskBar 获得焦点。用 `shell_cli` 纯解析函数测试 CLI 和壁纸参数顺序：socket 优先级、显式空 socket/TCP/未知选项/无效模式报错、`--wallpaper ""`/`--no-wallpaper`/显式路径 `--explicit` 语义；`--parent-fd` 的 EOF 退出与 SIGTERM 回收由任务 8 的 QEMU 生命周期用例端到端验证。
- [ ] 先更新三状态穷举、注册表及 Settings 测试，删除旧全屏、欢迎卡片和壁纸色块断言。迁移文件 97 项焦点、两级导航、过期目录版本、构建失败回滚、终端输入与历史、时钟及密度联动用例。补测同轮多意图、退出优先、内容代次失效、CREATE 拒绝后回 HOME 和无法确认清理时退出。更新 `g_files[]`、用户和宿主链接清单，运行 `H-WM` 确认新 shell API 缺失失败。
- [ ] 同步迁移 `desktop.c`、`desktop_shell.[ch]`、`desktop_apps.[ch]` 和测试调用者。删除 SETTINGS 状态、独立设置意图、壁纸配色配置与注册表描述、旧 probe 快照和终端启动回调。保留模块局部坐标的宿主测试辅助。应用数据跨重建保留，销毁时清空控件句柄和回调上下文，丢弃旧内容代次的意图。
- [ ] 实现 `shell_window` 用 `gui_platform_create_windowed`（传入 expected，检查 out_remote_uncertain）、windowed input、角色/标题映射；实现控制器按任务 6 模块构建、状态迁移与内容窗口生命周期（旧内容 `shell_window_close(w, timeout_ms)` 成功后再创建新内容，内容构建失败清理成功后回 HOME，面板失效/远端不可确认退出）；`desktop.c` 启动用 `gui_query_screen()` 校验屏幕尺寸、`supports_layers && supports_layer_v2` 与最小工作区后依次创建并确认 TopBar、TaskBar，进入 HOME 再启动壁纸子进程；主循环用 `gui_input_get_pollfds` 收集活跃窗口 fd、超时取各平台建议延迟/时钟/应用刷新/子进程检查的最小值，poll 结果按顶栏→任务栏→内容顺序传入各自 `gui_input_dispatch`，同时推进到期或需重绘的平台；每轮末尾按投递顺序执行意图、退出优先；共享快捷键在收到按键的模块内先处理 Ctrl+Q，再处理 ESC（内容先文件导航再迁移），普通按键只交给内容模块的应用；应用时钟/终端刷新、壁纸子进程 `waitpid(WNOHANG)` 回收与 EINTR 处理；正常退出/wm 断连关闭写端、SIGTERM 限时等待→SIGKILL、清理模块并返回首个失败原因。
- [ ] `wm_wallpaper/main.c` 实现 `--parent-fd` 与 poll 循环。父进程立即关闭读端，写端设 close-on-exec，fork 失败关闭两端。子进程复位信号状态，保留读端跨 exec，失败用 `_exit(127)`。退出信号处理器只置标志，主循环有限等待并处理 EINTR。回收后清空 PID，禁止自动重启。确认 `config/packages/desktop/recipe.json` 仍部署 `desktop/wm_wallpaper/wm.elf` 与默认壁纸，`app.mk` 源文件更新。
- [ ] 运行 `make regen-test-catalog` 与 `H-WM`，全通过。提交 `feat(desktop): run shell modules as wm clients and own wallpaper child`。

### 任务 8　QEMU 双架构回归与旧套件迁移

**Files:** `qemutests/wm_e2e_test.py`、`qemutests/gui_desktop_test.py`、`qemutests/terminal_wm_e2e.py`、`qemutests/run_test.py`、`qemutests/suites.py`、`qemutests/test_run_test_harness.py`、`qemutests/test_gui_and_gfx_runners_suite.py`、`.github/workflows/ci.yml`（若调度变化）、`config/test-scenarios.json`、`config/flake-ledger.json`、`config/test-catalog.json`（由生成器刷新）。

**Interfaces:**
- Consumes: 任务 3 的 wm 探针字段、任务 7 的 shell CLI/模块标题/壁纸生命周期。
- Produces: 更新后的 x86_64 `wm-all`、`gui-desktop` 与 AArch64 `test-aarch64-wm`、`test-aarch64-terminal-wm` 场景；旧 `desktop smoke/probe` 断言与 `run_test.py` Step D 移除或替换。

- [ ] 更新 `wm_e2e_test.py`：新增 shell 场景（双架构 `SUITE=wm-all` 与 `test-aarch64-wm`，SMP=1/2）：启动 `wm --socket <sock> --probe <nonce>`，断言纯色底、clients/windows=0；启动 `/bin/desktop --socket <sock>`，轮询探针核对 `TopBar`(pid、layer TOP、32 高、zone 32)、`TaskBar`(TOP、96、zone 96)、`Wallpaper`(BACKGROUND passive、peer_pid 与 `/proc/<pid>/status` PPid 对应 desktop 记录)、`work_left/top/right/bottom` 与工作区 `H-128`；用探针几何计算 QMP 点击 Apps 按钮、断言 `Drawer` NORMAL 窗口及内容区域像素；ESC 返回 HOME；点击壁纸空白处后断言 TaskBar 获得焦点，验证 ESC 留在 HOME、Ctrl+Q 退出，面板消失且 wm 仍显示纯色底。另起 shell 逐个打开 Files/Terminal/Settings，并从 Drawer 打开 System（`App: ...` 标题），验证任务栏直接切换、单一内容窗口、顶栏/任务栏始终可见；验证 Ctrl+Q/Exit、SIGINT/SIGTERM、wm 断开、shell SIGKILL 后旧壁纸/子进程消失、无僵尸、wm 仍可用；覆盖 `--no-wallpaper`、`--wallpaper ""`、默认路径缺失静默、显式坏路径诊断、自定义 PPM stretch、自定义 socket、壁纸被 kill 后回收与纯色回退。等旧 PID 和窗口消失后重启 shell，核对仅一份新壁纸和正确 PPid。用工作区内避开光标的像素检查默认 JPEG、PPM 与纯色，确认面板仍可操作。等待探针与画面分别收敛，保留截图和 QMP 记录。另测旧 wm/desktop 参数拒绝。
- [ ] 重写 `gui_desktop_test.py`（保留 `SUITE=gui-desktop`）：启动 wm+desktop，保留正反向键盘导航、97 项焦点循环、两级文件导航、终端 Enter 回归；ESC 返回 HOME 后断言 TaskBar 获得焦点、纯键盘重开 Terminal 且历史保留；用 QMP 截图/焦点高亮和 wm 探针替代旧 desktop 探针；清理 `run_test.py` 旧 `/bin/desktop smoke` 步骤，保留终端测试后的 `_observe_panic` 尾段，更新 `test_run_test_harness.py`/`test_gui_and_gfx_runners_suite.py` 等 runner 单测的模拟命令与进程收尾检查。
- [ ] 独立 wm 测试显式启动 `wm_wallpaper` 以覆盖旧分层/焦点/断连。三普通窗口重叠测试改用第二个 `wm_demo`，按标题核对，窗口与客户端计数从 4→3 改为 3→2。wm 退出后运行 `/bin/test_lvgl` onscreen 默认模式验证租约归还。删除旧壁纸流程的 `--exec` 和自动启动假设。
- [ ] `terminal_wm_e2e.py` 独立启动 wm，无自动壁纸。双终端、关闭一端、打开 monitor、关闭 monitor 的窗口数依次为 2→1→2→1，按标题核对实际窗口。保留终端及 viewer 回归。
- [ ] 更新 `gui.wm.e2e`、`gui.terminal.wm_e2e` 的场景断言。给 `gui-desktop` 单独登记 `gui.desktop.e2e`，主入口为 `qemutests/gui_desktop_test.py`，selector 为 `gui-desktop`。在 `qemutests/suites.py` 将该 suite 的场景引用从 `gui.qemu.suite` 改为新 ID。核对 `config/flake-ledger.json` 与 CI 调度，按实际 suite/时限变动更新，保留原有运行记录。
- [ ] 运行 `make regen-test-catalog`、`make check-scenarios`、`make check-ci-schedule` 和 `make PROFILE=x86_64-clang test-harness`，核对 runner 单测实际执行，再运行双架构 QEMU：

```sh
make PROFILE=x86_64-clang test-qemu SUITE=wm-all PACKAGES_DIR=/home/aagu/os01-packages
make PROFILE=x86_64-clang test-qemu SUITE=gui-desktop PACKAGES_DIR=/home/aagu/os01-packages
make PROFILE=aarch64-clang test-aarch64-wm PACKAGES_DIR=/home/aagu/os01-packages
make PROFILE=aarch64-clang test-aarch64-terminal-wm PACKAGES_DIR=/home/aagu/os01-packages
```
确认 SMP=1/2 通过、无 panic/孤儿 QEMU。提交 `test(desktop): migrate WM shell E2E and retire legacy desktop probe suite`。

### 任务 9　文档、构建审计与最终收尾

**Files:** `docs/gui/gui.md`、`config/rootfs.mk`（壁纸说明）、`mk/generated/*`（生成）、`docs/roadmap.md`（如状态需更新）、`hosttests/mk/gui.mk` / `hosttests/mk/wm.mk`（若前序任务未完成）、`config/flake-ledger.json` 等。

**Interfaces:**
- Consumes: 前序任务全部产出。
- Produces: 文档与生成物一致、全量验证清单。

- [ ] 更新 `docs/gui/gui.md`：新 shell 架构、wm v2 协议/能力位/字段/工作区/键盘规则、桌面 CLI、壁纸 `--parent-fd` 生命周期、模块标题与探针字段；同步 `config/rootfs.mk` 中壁纸注释与 `docs/roadmap.md` 相关状态（如需要）。
- [ ] 运行 `make regen-test-catalog` 与 `make check-scenarios`，若新增/重命名 host case 同步 `config/test-scenarios.json` 描述；运行 `make check-test-catalog`、`make check-ci-schedule` 和 `make PROFILE=x86_64-clang test-static`，确认无生成物漂移、无字面量字号/私有头审计失败。
- [ ] 核对双架构 `make PROFILE=x86_64-clang lib sysroot user` / `make PROFILE=aarch64-clang lib sysroot user` 可构建，testd 镜像与 desktop 包包含 `/bin/desktop`、`/bin/wm`、`/bin/wm_wallpaper`、`/lib/libgui.so`、`/lib/libwm.so` 与 `/usr/share/wallpapers/default.jpg`；确认 `hosttests/mk/gui.mk`/`wm.mk` 新源与对象链接完整。
- [ ] 按根目录 AGENTS.md 运行最终验证：`make PROFILE=x86_64-clang test-host`、`make PROFILE=x86_64-clang test-harness` 与任务 8 的双架构 QEMU 命令。`test-host` 仅支持 x86-qemu，AArch64 用交叉构建和对应 QEMU 套件验证。如需 lockdep，给 WM 套件传 `KERNEL_LOCKDEP=1`，由构建规则选择 `testd-lockdep`。记录实际结果；若环境缺 PACKAGES_DIR/三方依赖，明确记录未执行项而非声称通过。提交 `docs(gui): document wm shell split and v2 layer protocol`。

## 自检

- **Spec 覆盖**：范围/进程启动（任务 7）、CLI（7）、壁纸生命周期（7、8）、状态/应用/设置删除（6、7）、Material 模块（6、7）、wm v2 协议/工作区/焦点/探针（1-4）、libgui 多窗口/接口（5）、libwm 有界等待（3）、构建审计（5–7、9）、QEMU/回归（8、9）。
- **接口一致性**：`wm_req_create_layer_surface_v2_t` 字段/116 字节在任务 1/2/4 使用一致；`gui_window_role_t` 与 `gui_platform_create_windowed` 在任务 5/7 一致；`shell_topbar_build` 等模块函数在任务 6/7 一致；`wm_server_mapped_passive_background` 在任务 3/8 一致。
- **Review Focus 测试归属**：1→任务 5 多平台/tick/EBUSY 测试；2→任务 3 deadline + 任务 5 confirm/destroy 无 PONG 测试；3→任务 1/2/4 校验/预检/拒绝不变性测试；4→任务 7 多连接 DESTROY 顺序测试 + 任务 8 生命周期 QEMU；5→任务 2 焦点测试 + 任务 7 controller 测试 + 任务 8 键盘/ESC/Ctrl+Q QEMU。
