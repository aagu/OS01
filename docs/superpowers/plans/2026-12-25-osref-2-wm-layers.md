# OSREF-2 ② wm_proto 分层与独立壁纸实施计划

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal** 让 user/wm 同屏合成独立壁纸、普通窗口、顶部状态栏和居中弹窗，支持工作区预留与旧客户端互通。

**Architecture** 通过新能力位协商分层创建。一个场景数组统一决定绘制、遮挡、命中和焦点。壁纸进程使用与其他客户端相同的 SHM 提交路径。

**Tech Stack** C11、libwm、libgfx、AF_UNIX、TCP、kqueue、Make、hosttests、Python QEMU/QMP。

**Spec** [OSREF-2 ② 设计](../specs/2026-12-25-osref-2-wm-layers-design.md)。执行时同时阅读设计，以下任务按依赖顺序实施。

## 全局约束

- 以现有手写协议为基线。若 ① 先合入，任务 1 改用该版本的 IDL 源和生成检查入口。② 单独验收，③ 另行实施。
- 单屏 XRGB8888。保留旧 CREATE 的 88 字节布局、零保留字段、旧桌面交互、SHM 和 TCP RAW/LZ4。v1 控制帧上限 4096，v2 帧上限 65536。TCP HELLO 的 client_version 为 2，控制请求使用 v1 帧头。
- 最大维度 8192，单槽 64 MiB，TCP 每连接总额 64 MiB。先做宽类型检查，再分配或修改状态。角色和 zone 创建后固定。
- 复用现有 suite 和场景。新增 HOST_CASE 在原 suite 注册，更新场景描述并运行 `make regen-test-catalog`。不手写生成目录。先按根目录 AGENTS.md 使用 CodeGraph 定位代码。源码构建显式传 `PACKAGES_DIR=/home/aagu/os01-packages`。
- 每任务先写测试，确认预期失败，再实施并复跑。每次提交只包含本任务路径和相应生成物。首次在新 worktree 执行 `make PROFILE=x86_64-clang lib`。下文 H 表示运行以下命令，要求两套件均通过，新增 case 实际执行。

```sh
make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES="test_wm_suite test_wm_tcp"
```

## 评审重点

1. 旧 desktop 和自动壁纸同时出现时，点击桌面仍可切换焦点，壁纸始终在下层（任务 2）。
2. 客户端占用预留名额后第二槽超额，销毁后另一客户端能立即申请（任务 4）。
3. 状态栏在拖动中映射，后续鼠标释放不能触发旧的关闭或缩放操作（任务 2）。
4. 区域裁剪后，合成仍从正确的源行取色，移除上层时下层和光标都能恢复（任务 3）。
5. 壁纸子进程在 WM 退出前已经被回收，不能误杀其他进程或残留 socket（任务 6）。

## 文件与职责

| 路径 | 职责 |
| --- | --- |
| `libwm/include/wm/{wm_proto,wm}.h`、`libwm/src/{wm_proto,wm_client,wm_surface}.c`、`libwm/internal/wm_internal.h` | ABI、静态校验、协商和创建 |
| `user/wm/wm_scene.[ch]`、`wm_render.[ch]`、`wm_server.c` | 场景、几何和输入、合成、服务端分派 |
| `user/wm/{wm_main.c,app.mk}`、`user/wm_wallpaper/`、`user/Makefile`、`config/packages/desktop/recipe.json` | 子进程、资源和镜像 |
| `user/wm_demo/wm_demo.c`、`qemutests/{wm_e2e_test,terminal_wm_e2e}.py` | 客户端探针、双架构本地与远程回归 |
| `hosttests/cases/test_wm_suite.c`、`test_wm_tcp.c`、`hosttests/mk/wm.mk` | 宿主测试与生产对象链接 |
| `config/test-scenarios.json`、生成目录、`docs/gui/gui.md`、`docs/roadmap.md` | 验收入口与当前能力 |

---

### 任务 1　协议 ABI 与纯校验

**文件** `libwm/include/wm/wm_proto.h`、`libwm/src/wm_proto.c`、`hosttests/cases/test_wm_suite.c`。

**接口** 复用 `wm_proto_validate_surface_dims(uint32_t width, uint32_t height, uint32_t stride, uint32_t format, uint32_t byte_size)`。新增 `int wm_proto_validate_layer(const wm_req_create_layer_surface_t *req, uint32_t screen_w, uint32_t screen_h)`，成功 0，失败 -1。调用者另查帧头、能力、ID 冲突和场景容量。

- [ ] 在 proto 组注册 `test_wm_layer_wire`。构造 TOP 请求，ID 7，宽 800，高 32，flags 0，zone 32，标题 Bar。用 `wm_proto_encode_frame` 编码后断言头部和载荷各字段的小端字节，逐字节截断时解码返回 0，完整时返回 1 并消费 104 字节。

```c
assert_eq(WM_CAP_LAYERS, 16u);
assert_eq(WM_REQ_CREATE_LAYER_SURFACE, 0x10u);
assert_eq(sizeof(wm_req_create_layer_surface_t), 88u);
assert_eq(offsetof(wm_req_create_layer_surface_t, layer), 16u);
assert_eq(offsetof(wm_req_create_layer_surface_t, exclusive_zone), 20u);
assert_eq(offsetof(wm_req_create_layer_surface_t, title), 24u);
```

- [ ] 注册 `test_wm_layer_limits`。对同一请求逐项改值，断言下列边界。分别验证 4096×4096 与 4096×4097 的 NORMAL，前者成功、后者超额。拒绝零 ID、未终止标题、维度 0/8193、未知 flags、旧 BACKGROUND 位及 layer 4/UINT32_MAX。

```c
assert_eq(wm_proto_validate_layer(&bar, 800, 122), 0);
assert_eq(wm_proto_validate_layer(&bar, 800, 121), -1);
assert_eq(wm_proto_validate_layer(&bar, 800, 31), -1);
bar.exclusive_zone = 0;
assert_eq(wm_proto_validate_layer(&bar, 800, 32), 0);
assert_eq(wm_proto_validate_layer(&bar, 800, 31), -1);
bar.height = bar.exclusive_zone = 1;
assert_eq(wm_proto_validate_layer(&bar, 800, 90), -1);
assert_eq(wm_proto_validate_layer(&bar, 800, 91), 0);
```

- [ ] 运行 H，确认新增类型和校验函数缺失。
- [ ] 定义 `WM_LAYER_BACKGROUND=0, WM_LAYER_NORMAL=1, WM_LAYER_TOP=2, WM_LAYER_OVERLAY=3` 和上述能力、opcode、结构体。字段顺序为六个 uint32_t `surface_id,width,height,flags,layer,exclusive_zone` 与 `char title[WM_TITLE_MAX]`。加 ABI 断言，保留原结构体。
- [ ] 实现校验。按 spec 角色表检查尺寸、标志、zone。TOP 全宽且高度 ≤ H，正 zone 必须等于高度且 H ≥ 90、zone ≤ H−90。用命名常量表达 90，任务 2 用静态断言对齐 SSD 最小 frame。明确拒绝 UINT32_MAX zone 和非 TOP 的非零 zone。
- [ ] 运行 `make regen-test-catalog` 和 H，检查两个新 case 及原 ABI 测试通过。提交 `feat(wm): define layered surface wire contract`。

### 任务 2　场景分层、布局和输入

**文件** `user/wm/wm_scene.[ch]`、`hosttests/cases/test_wm_suite.c`。

**接口** 保留 `wm_scene_create_window`，新增

```c
wm_window_t *wm_scene_create_layer_window(wm_scene_t *scene, uint32_t client_idx,
                                          const wm_req_create_layer_surface_t *req);
wm_irect_t wm_scene_visible_frame(const wm_scene_t *scene, const wm_window_t *win);
```

`wm_window_t` 增加 uint32_t layer、exclusive_zone 和 bool passive。旧桌面由 `WM_SURFACE_FLAG_BACKGROUND` 识别。场景保存 uint32_t work_top。新入口接收已校验请求，重复预留或容量不足返回 NULL。任务 4 在调用前区分错误。

- [ ] 在 compositor 组注册 `test_wm_layer_order_and_focus`。以 800×600 场景分别创建旧桌面、NORMAL、TOP、OVERLAY，最后创建被动背景。映射后从低到高断言顺序，重新提升 NORMAL 也不能越层。验证旧桌面点击、TOP 指针输入、OVERLAY 键盘输入及销毁后的焦点回退。被动背景单独存在时点击空白清焦点。

```c
assert_eq(sc.z_order[0], wallpaper->handle);
assert_eq(sc.z_order[1], desktop->handle);
assert_eq(sc.z_order[2], normal->handle);
assert_eq(sc.z_order[3], bar->handle);
assert_eq(sc.z_order[4], popup->handle);
assert_eq(wm_scene_request_grab(&sc, wallpaper->handle, WM_GRAB_POINTER, 0), -1);
assert_eq(wm_scene_request_grab(&sc, bar->handle, WM_GRAB_KEYBOARD, 0), -1);
```

- [ ] 注册 `test_wm_layer_work_area`。先映射 NORMAL，进入标题拖动，再创建并映射 64 像素正预留 TOP。检查创建到首帧间不改变布局，映射后取消拖动、产生全屏损伤并重新命中。再用关闭按压和 resize 重复验证，释放按键不再触发旧操作。检查另一个 0 zone TOP 可映射，移除正预留后保持 NORMAL 坐标，复用句柄不继承角色。

```c
assert_eq(sc.work_top, 0u);
wm_scene_mark_mapped(&sc, bar->handle);
assert_eq(sc.work_top, 64u);
assert_eq(normal->frame_y, 64);
assert_eq(sc.interact_mode, WM_INTERACT_NONE);
assert_eq(wm_scene_visible_frame(&sc, normal).y, 64);
assert_eq(wm_scene_hit_test(&sc, 50, 63, &hit), WM_HIT_CLIENT);
assert_eq(hit, bar->handle);
wm_scene_destroy_window(&sc, bar->handle);
assert_eq(sc.work_top, 0u);
assert_eq(normal->frame_y, 64);
```

- [ ] 运行 H，确认场景新入口缺失。
- [ ] 抽取公共窗口初始化，按被动背景、旧桌面、NORMAL、TOP、OVERLAY 插入。旧桌面插组底，其他插组顶。限制 `wm_scene_raise` 只提升 NORMAL 和 OVERLAY 到本组顶。验证旧桌面新建和点击不越层。未映射对象不参与命中。
- [ ] 实现工作区更新和可见矩形。首帧与销毁时更新 work_top，重新夹取 NORMAL 的 y，取消 SSD 操作并标记全屏 damage。级联、移动和 resize 使用工作区边界，几何按 spec。使用 `wm_scene_visible_frame` 限制内容损伤和命中。
- [ ] 在 `wm_scene_mark_mapped`、`wm_scene_set_focus`、焦点回退和点击路径统一过滤焦点资格。保留 grab 优先级和 Ctrl+Alt+Esc。调用 `sync_hover` 处理映射、销毁、换序、尺寸变化和交互结束。用现有事件记录器验证静止指针下目标变化只发一组 LEAVE/ENTER，grab 释放后恢复同步。
- [ ] 运行 `make regen-test-catalog` 和 H，检查新旧场景用例。提交 `feat(wm): constrain stacking and input by layer`。

### 任务 3　合成裁剪和像素回归

**文件** `user/wm/wm_render.c`、`hosttests/mk/wm.mk`、`hosttests/cases/test_wm_suite.c`，新增 `hosttests/cases/wm_render_fixture.c`。

**接口** 使用任务 2 的 `wm_scene_visible_frame` 和现有 `void wm_render_frame(gfx_handle_t *gfx, wm_server_t *srv, wm_render_state_t *rs)`。测试辅助函数 `void test_wm_layer_render(void)` 在 fixture 定义，由 suite 注册。

- [ ] 在 hosttests/mk/wm.mk 中将 fixture 和生产 wm_render.o 加入 wm-suite。沿用 terminal-suite 的 libgfx 三个 production 对象、libgfx/internal.h 和 mock handle 初始化方式。只给新 TU 加 libgfx、libgui/include 和 kernel/include 的头路径，保持原 suite 的宿主 ABI。以空字体和可移动的 1×1 不透明光标 GUI stub 隔离资源，用无设备的内存 handle 检查 present 前后的像素。 在 wm-suite 链接参数加 `-Wl,--wrap=gfx_sprite_blit`，fixture 的 `__wrap_gfx_sprite_blit` 按源缓冲地址识别 NORMAL，记录目标范围后将原参数传给 `__real_gfx_sprite_blit`。通过 `GFX_CLIENT_PROD_CFLAGS` 引用 display.mk 规则并检查生成的窄选依赖。
- [ ] 注册 `test_wm_layer_render`。用 320×200 画布，模拟已映射的 NORMAL 在 x=−4、y=20，源像素按行列编码。先画其上方的 32 像素 TOP 和居中 80×60 OVERLAY。以独立颜色标识各层。再移除弹窗，检查原区域恢复。在所有窗口映射后注入该几何并标记全屏损伤，避免布局夹取掩盖源偏移错误。令 TOP 左侧样本像素为 bar_color，并在测试中额外检查 `wm_scene_visible_frame` 的 y 为 32。 先独立测试裁剪，场景只映射 NORMAL，人工设置 work_top=32 模拟已预留区域，避免 TOP 遮挡掩盖错误。检查实际写入边界后再恢复工作区并走完整映射路径。

```c
assert_eq(normal_blit_min_y, 32);
assert_eq(pixels[31 * 320 + 10], 0x001B2838u);
assert_eq(pixels[32 * 320 + 10], source[12 * stride_px + 14]);
// 完整场景另行检查
assert_eq(pixels[31 * 320 + 10], bar_color);
assert_eq(pixels[32 * 320 + 10], source[12 * stride_px + 14]);
assert_eq(pixels[100 * 320 + 160], popup_color);
```

- [ ] 先运行 `make regen-test-catalog`，确认 `mk/generated/test-scope.mk` 中 test_wm_suite 包含 display.mk。运行 H，旧渲染器应从 y=20 开始 blit，触发 y=32 断言。另加溢出回归，构造多个分离损伤岛和跨层遮挡，验证被合并的可见矩形仍不能越过工作区。 将光标从 (10,32) 移至 (12,32)，确认前者恢复源像素，后者为光标色。
- [ ] 在 `wm_render_frame` 收集 frame 时调用 `wm_scene_visible_frame`，过滤空矩形。遮挡结果再次与可见 frame 相交后设 clip，使用未裁剪 content 原点计算源偏移。保留 SSD、原有底图和最后的光标绘制顺序，任务 6 再移除内置壁纸。
- [ ] 运行 `make regen-test-catalog` 和 H，确认真实 blit 和遮挡测试通过。提交 `fix(wm): clip composed windows to their visible layer bounds`。

### 任务 4　服务端协商、创建和缓冲检查

**文件** `user/wm/wm_server.c`、`hosttests/cases/test_wm_suite.c`、`hosttests/cases/test_wm_tcp.c`。

**接口** 在 `dispatch_frame` 接收任务 1 的新请求，调用任务 2 的 `wm_scene_create_layer_window`。共享 `static bool layer_size_matches(const wm_window_t *win, uint32_t width, uint32_t height)`。旧桌面与 NORMAL 始终允许原有尺寸变更。

- [ ] 注册 `test_wm_layer_server_unix`。沿用剪贴板用例的原始 Unix 连接，逐帧检查 WELCOME、ERROR 和 PONG。未请求能力时新 CREATE 返回 PERMISSION。请求后断言能力位，检查 87/89 字节、非零头 ID、非法字段、旧 reserved 非零、重复 ID 和第 33 个窗口。分段写入合法帧，完整前无对象，完整后还未映射。两个连接用同一 ID 各建窗口，跨连接销毁不存在的 ID 返回 INVALID_OBJECT。
- [ ] 对同一测试追加命名 SHM 和带 fd 的 800×31 挂载，目标为 800×32 TOP。检查错误码、fd 数、pending 和 active。成功提交 800×32 后再发错误尺寸，原 active 和预留保持。杀掉连接，断言工作区、焦点和 grab 均按 spec 清理。

```c
assert_eq(err.code, WM_ERR_INVALID_ARG);
assert_eq(err.req_type, WM_REQ_ATTACH_SHM_FD);
assert_eq(srv.scene.work_top, 32u);
assert_eq(wm_server_get_active_slot(&srv, handle)->buffer_gen, original_gen);
```

- [ ] 在 TCP 子套件 A 注册 `test_wm_layer_inline_budget`。复用 loopback 线程与原始帧工具，给 wm_srv_start 增加屏幕宽高参数，保留旧调用的 1024×768，本用例用 4096×4096。已占用一槽 16 MiB 后，创建 4096×2048、zone 2048 的 TOP，每槽 32 MiB。第一槽成功，第二槽超额。验证另一连接在销毁前后申请同一正 zone 的结果，追加一次未映射对象断连重试。检查服务端状态时使用现有互斥同步。

```c
assert_eq(err.code, WM_ERR_NO_MEMORY);
assert_eq(err.req_type, WM_REQ_ATTACH_INLINE);
assert_eq(conn->inline_bytes_total, 48u * 1024u * 1024u);
assert_eq(scene->work_top, 0u);
```

- [ ] 运行 `make regen-test-catalog`，核对两个新增 case 出现在目录中，再运行 H，确认新请求未被识别。
- [ ] 在 HELLO 处理中只对请求该位的连接回送 WM_CAP_LAYERS。保持 Unix 的 SHM/clipboard 宣告和 TCP 其他能力交集。新 CREATE 按 spec 顺序检查长度、能力、字段、重复、名额、容量。重复 ID 与长度错误用 PROTOCOL，字段和名额错误用 INVALID_ARG。新旧入口共用现有对象查找。
- [ ] 三种 ATTACH 先检查固定尺寸，再执行原有资源处理。带 fd 错误路径关闭收到的 fd，inline 拒绝不修改额度。保持 `handle_commit` 的首帧映射和 generation 规则。错误后发 PING 验证同一连接仍可继续处理。
- [ ] 运行 `make regen-test-catalog` 和 H，提交 `feat(wm): negotiate layers and validate server-side surfaces`。

### 任务 5　libwm 分层 API 和 viewer 兼容

**文件** `libwm/include/wm/wm.h`、`libwm/internal/wm_internal.h`、`libwm/src/{wm_client,wm_surface}.c`、`hosttests/cases/{test_wm_suite,test_wm_tcp}.c`。

**接口**

```c
wm_surface_t *wm_surface_create_layer(wm_client_t *client, uint32_t width,
                                     uint32_t height, uint32_t flags,
                                     uint32_t layer, uint32_t exclusive_zone,
                                     const char *title);
```

沿用 `wm_client_has_capability`、`wm_client_roundtrip` 和回调。新增私有 bool fixed_size。显式创建在没有能力时返回 NULL / ENOTSUP。

- [ ] 扩展 suite 的模拟旧服务端和 TCP 子套件 B。旧端无能力，调用失败后继续走 `wm_surface_create`，检查未发额外请求、未消耗 ID。保留原 viewer 的 PPM、输入、剪贴板和压缩断言。

```c
assert_true(!wm_client_has_capability(cli_a, WM_CAP_LAYERS));
assert_true(wm_surface_create_layer(cli_a, 80, 60, 0, WM_LAYER_OVERLAY, 0, "P") == NULL);
assert_eq(errno, ENOTSUP);
```

- [ ] 在 TCP 子套件 A 增加新 API 创建、roundtrip、双缓冲提交和销毁。通过固定色块检查服务端 active 像素，检查旧 Unix 和 TCP 并存。另用独立连接以 4096×2048 与 4096×2049 NORMAL 验证 32 MiB 边界。本地超过上限返回 ENOMEM，非法 zone 返回 EINVAL。固定尺寸 resize 返回 EINVAL。对第二槽错误检查 on_error，停止提交，销毁后重试。
- [ ] 运行 H，确认新 API 未声明。
- [ ] 修改 `wm_client.c` 的两条 HELLO 路径，保持其他能力位。重构 `wm_surface_create` 的公共 ID、注册、发帧、分配和回滚流程。按新旧 API 选择 opcode，保持旧请求的保留字段为零。新 API 在注册前检查协商、静态约束和 TCP 双槽预算，设置 fixed_size。通过 `wm_client_send_msg` 发控制消息。
- [ ] 调整 resize 的固定尺寸检查。公开头写明异步错误和初始挂载确认流程。若创建后分配失败，发送 DESTROY，清理注册和已分配槽；无法排队销毁时断开连接。
- [ ] 运行 H 和 `make PROFILE=x86_64-clang wm-viewer-headless`，确认真实 viewer core 仍能服务普通窗口。提交 `feat(libwm): expose opt-in layer creation`。

### 任务 6　独立壁纸与进程生命周期

**文件** 移动 `user/wm/wm_wallpaper.[ch]` 到 `user/wm_wallpaper/`，新建该目录的 `app.mk`、`main.c`。修改 `user/wm/{app.mk,wm_main.c,wm_render.c,wm_render.h}`、`user/Makefile`、`config/packages/desktop/recipe.json`、`hosttests/mk/wm.mk`、`qemutests/{wm_e2e_test,terminal_wm_e2e}.py`。

**接口** `/bin/wm_wallpaper --socket PATH --wallpaper PATH --wallpaper-mode MODE`，默认使用 `/tmp/wm.sock`、`/usr/share/wallpapers/default.jpg`、cover。WM 另传 `--explicit` 标记用户指定路径。进程入口 `int main(int argc, char **argv)`，WM 新增 `static pid_t start_wallpaper(const char *socket_path, const char *path, const char *mode, bool explicit_path)`，失败返回 0。

- [ ] 在 `WmCaseRunner.run_all` 增加 `wm_wallpaper_lifecycle`。以默认资源启动，独立 PID 与 Unix peer_pid 一致，等待映射后检查无遮挡区域的截图，避开光标，轮询直到出现非底色图案。用 `kill -9` 杀掉壁纸，等待 PID、窗口和连接清零，检查底色。分别验证禁用、显式坏路径和自定义 socket。用 shell 写入纯色 2×2 PPM，stretch 模式验证已知 RGB。正常停止时检查子进程消失、socket 清理、显示租约归还。覆盖已回收子进程与独立 `--exec` 子进程并存。
- [ ] 修改两份探针解析器，将 layer、zone、passive、pid 当整数解析。应用列表排除 passive，统计列保留所有连接和映射窗口。原三应用场景期望 4 个映射窗口，杀掉 DemoA 后 3 个窗口和 3 个连接。终端关闭 TermB 后剩 2 个窗口，TermA 仍存活。等待谓词和最终断言都要修改。
- [ ] 运行 `make PROFILE=x86_64-clang test-qemu SUITE=wm`，确认旧探针没有独立壁纸证据。
- [ ] 移动解码器，更新 hosttests/mk/wm.mk 的源路径和 include。保留原解码用例。新 app.mk 使用 `APP_SOURCES := main.c wm_wallpaper.c`、`APP_LDLIBS := -lwm`。在 USER_DYNAMIC_PROGRAMS 加 wm_wallpaper，桌面包加入 `artifact/wm_wallpaper.elf` 到 `/bin/wm_wallpaper`，权限 0755。testd 由 user/apps.mk 自动发现，核对两种镜像实际包含新程序。
- [ ] 在客户端按 WELCOME 尺寸调用 `wm_wallpaper_load_file`，使用原有四种模式和 0x001B2838 底色。建立 BACKGROUND、flags 0、zone 0 的 surface，roundtrip 并检查异步错误。按 stride 复制行，提交全帧，释放临时像素。阻塞 poll 只按需监听 POLLOUT，遇到错误、断连、HUP 或终止信号退出。禁止 TCP 端点。
- [ ] WM 保留原 CLI 解析，模式校验与客户端共享，解码器只链接到客户端。删除 wm_render_state_t 的 wallpaper、`wm_render_load_wallpaper` 和底图分支，未覆盖区域填充 0x001B2838。监听、kqueue、首帧之后和 `--exec` 之前调用 start_wallpaper。子进程恢复信号掩码和 SIGPIPE，关闭所有非标准 fd，直接 exec。用 SIGCHLD 的 waitpid 返回值更新 PID，退出时只对仍未回收的壁纸子进程发终止信号并等待，处理 EINTR。失败后继续服务。
- [ ] 修改 `write_probe_state`，输出 wallpaper_pid、work_top，wallpaper 由映射的被动背景及匹配 peer_pid 推导。按映射窗口顺序紧凑编号，新增字段置于 title 前。将新增值、映射状态、身份和标题纳入变化检测。保持原 loop_wakes 采样。
- [ ] 运行 H、`make PROFILE=x86_64-clang test-qemu SUITE=wm` 和 `make PROFILE=x86_64-clang test-qemu SUITE=terminal-wm`。确认壁纸、回退和原有终端阶段都通过。提交 `feat(wm): launch wallpaper as an independent client`。

### 任务 7　双架构分层与远程显示验收

**文件** `user/wm_demo/wm_demo.c`、`qemutests/wm_e2e_test.py`、`mk/components/{test-aarch64,test-qemu}.mk`、`config/test-scenarios.json`。

**接口** 给 wm_demo 增加 `--layer top|overlay` 和 `--exclusive-zone N`。TOP 宽度取 WELCOME，使用 `--height`，OVERLAY 使用原宽高。默认保持普通窗口。增加 `--viewer-check` 用于远程测试，检查能力缺失、ENOTSUP 后继续普通窗口提交。探针增加 `buttons` 计数和 `viewer_check` 成功标志。

- [ ] 在 WM E2E 的原三应用场景前加入 `wm_layer_focus_and_clip`。用独立临时路径和 PID 启动普通 demo、全宽 TOP 高 64 zone 64、居中 OVERLAY 宽 120 高 80。用 QMP 点击与键盘验证 TOP 收到按钮但焦点仍为 NORMAL，弹窗获得焦点后在外部点击 NORMAL 也不能越层。再次点击弹窗后关闭它，验证焦点回退和下层重绘。最后关闭 TOP，work_top 回到 0，清理测试客户端。新场景单独启动和退出 WM，避免污染原三应用场景的级联索引。

```python
assert int(state["work_top"]) == 64
assert normal["fy"] >= 64
assert int(state["focused"]) == overlay["id"]
assert [w["layer"] for w in wins] == [0, 1, 2, 3]
```

- [ ] 增加 `wm_viewer_remote`。启动宿主 headless viewer，监听 `127.0.0.1:0`，读取 `WM_VIEWER_LISTEN` 的实际端口。QEMU 使用 SLIRP，x86_64 接 e1000，aarch64 接 virtio-net-device。用 `/bin/ipaddr` 等待 DHCP，运行 guest `wm_demo --viewer-check --socket tcp://10.0.2.2:PORT --width 80 --height 60 --color 0x123456` 并指定独立 probe。用 --headless --dump-ppm 指定本轮目录，等待首帧 PPM，解析后断言尺寸 80×60、内点 (20,10) 为 RGB 12/34/56，且 probe 确认显式分层拒绝。检查完成后再停止 viewer，避免首帧即断开导致 probe 竞态。设置超时，finally 回收 viewer 和 guest 进程。
- [ ] 运行 `make PROFILE=x86_64-clang test-qemu SUITE=wm`，确认新用例因缺少 demo 参数支持失败。
- [ ] 实现 wm_demo 参数解析和分层创建。重用颜色绘制、事件回调和探针，严格检查 zone 转换。启用 viewer-check 时只在无能力且分层 API 返回 ENOTSUP 后继续旧 CREATE。记录按钮事件，异步错误使测试失败。
- [ ] 在两架构 `MachineProfile.extra_qemu_args` 加入 `-netdev user,id=net0,dhcpstart=10.0.2.20` 和对应 NIC。保留已有显示与输入参数。在 x86_64 的 wm 子套件执行前和 aarch64 的 test-aarch64-wm 入口构建 `wm-viewer-headless`。以仓库根为基准解析 `build/tools/wm-viewer/wm-viewer-headless`，供两种 runner 入口使用。保持 terminal-wm 独立。为每次 SMP 运行使用单独的 PPM 目录和临时端口。 两个 Make 文件中让 WM 与 terminal-wm 读取同一个变体目录，`KERNEL_LOCKDEP=1` 时为 `testd-lockdep`，否则为 `testd`。x86 修改 `TEST_QEMU_IMG_wm` 和 `TEST_QEMU_IMG_terminal-wm`，aarch64 修改两个 `--image` 参数。
- [ ] 将新断言加入现有 `gui.wm.proto`、`gui.wm.client`、`gui.wm.compositor`、`gui.wm.tcp_transport`、`gui.wm.e2e` 与终端场景描述。执行 `make regen-test-catalog`、`make check-scenarios`、`make check-test-catalog`。执行下面四条命令，确认两种架构 SMP=1/2 均通过。提交 `test(wm): cover layers and remote viewer on both architectures`。

```sh
make PROFILE=x86_64-clang test-qemu SUITE=wm
make PROFILE=x86_64-clang test-qemu SUITE=terminal-wm
make PROFILE=aarch64-clang test-aarch64-wm
make PROFILE=aarch64-clang test-aarch64-terminal-wm
```

### 任务 8　交付门禁和当前文档

**文件** `docs/gui/gui.md`、`docs/roadmap.md`。

**接口** 复用任务 7 的四条命令和现有报告。验收以每架构、每 SMP 的结果为准。

- [ ] 执行 `make PROFILE=x86_64-clang test-host`、`make PROFILE=x86_64-clang test-static`、`make PROFILE=aarch64-clang test-static`。核对目录校验、ABI 和双架构镜像的实际文件清单。
- [ ] 对任务 7 四条命令分别追加 `KERNEL_LOCKDEP=1` 和 `IMAGE_SUBDIR=testd-lockdep`。显式传入子目录可避开 x86 的多词 IMAGE_VARIANT 和 aarch64 的 KERNEL_VARIANT 优先级。确认构建与 runner 都使用 `testd-lockdep/disk.img`，用 `llvm-nm` 核对该次内核 ELF 的 lockdep 符号，并核查启动日志。检查对应 lockdep 变体的镜像、内核和运行日志。每次确认使用本轮产物。核对无 panic、锁依赖错误、缺失用例、非预期跳过或超时。
- [ ] 检查两种架构的独立壁纸 PID、截图、远程 PPM、焦点切换及关闭回收证据。发现失败时修正对应任务并重跑受影响门禁。
- [ ] 在 GUI 文档描述协议、角色限制、启动参数、纯色回退、viewer 兼容和可复现实例。更新 roadmap 的 OSREF-2 ② 状态，保留 ① 和 ③ 的实际进度。仅在所有验收通过后标记 ② 完成。
- [ ] 执行 `git diff --check` 和 `make check-test-catalog`，提交 `docs(wm): document layer surfaces and wallpaper lifecycle`。交付时列出各门禁结果和对应日志路径。
