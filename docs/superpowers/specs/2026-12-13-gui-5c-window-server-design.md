# GUI-5c 设计规格：Window Server + 合成器（`user/wm`）、多客户端接入与 QEMU E2E

- **状态**：Approved（已通过独立 Subagent 评审）
- **日期**：2026-12-13
- **归属**：Roadmap P3 `GUI-5c`（拆自 GUI-5 阶段 3）
- **基线依赖**：
  - `GUI-5a` 命名 `AF_UNIX` `SOCK_STREAM` + `SO_PEERCRED` + `MSG_DONTWAIT`/`MSG_NOSIGNAL` + `POLLHUP` 清理 ✅
  - `GUI-5b` `/dev/gfx0` 合成器独占租约（`GFX_ACQUIRE_EX` + `GFX_ACQUIRE_FLAG_COMPOSITOR`）、`/dev/fb` 旁路收紧、`wm_proto` v1、`libwm.a`/`libwm.so`、`libgui` `GUI_MODE_WINDOWED` / `GUI_INPUT_WINDOWED` ✅
  - `GUI-4` 原生 `libgui`（含公共 `gui_ps2_*` 解码器）✅
- **下游消费者**：`GUI-6`（`terminal` 窗口化）及后续所有图形客户端
- **目标架构**：`x86_64-clang` 与 `aarch64-clang` 双架构中立编译；QEMU E2E 覆盖 `x86_64` SMP=1/2（与现有 `gui` / `gui-desktop` 套件基线一致）

---

## 1. 背景、目标与非目标

GUI-5（Window Server + Compositor）按三个可独立合入的阶段推进：GUI-5a 补齐了命名 `AF_UNIX` IPC 与 `SO_PEERCRED`；GUI-5b 收紧了 `/dev/fb` 与 `/dev/gfx0` 旁路并定版了 `wm_proto` v1、`libwm` 客户端库与 `libgui` 窗口化后端。**GUI-5c（本规格）** 交付真正的可信 Window Server + 合成器 `user/wm`，并接入多进程客户端与 `desktop` 入口，完成多窗口桌面闭环。

### 1.1 明确目标

1. **可信 Window Server + 合成器 `user/wm`**：
   - 通过 `/dev/fb` 读取屏幕分辨率，打开全屏 `/dev/gfx0` 视图，获取合成器独占租约 `gfx_acquire_compositor()`（`GFX_ACQUIRE_EX(COMPOSITOR)`）与物理输入独占租约 `gfx_bind_input()`（`/dev/keyboard` + 可选 `/dev/mouse`）。
   - 单线程 `poll()` 事件循环统一复用：`AF_UNIX` 监听套接字（默认 `/tmp/wm.sock`，支持 `--socket <path>`）、所有客户端连接 fd、`/dev/keyboard` 与 `/dev/mouse`。
   - 严格实现 `wm_proto` v1 全部 10 条请求的服务端语义：`SO_PEERCRED` 凭证绑定、shm 命名校验与打开后立即 `shm_unlink`、双缓冲 `(buffer_id, buffer_gen)` 跟踪与活跃槽位替换时的精准 `WM_EVT_BUFFER_RELEASE`。
2. **窗口管理、SSD、交互与输入抓取**：
   - Z-order 窗口栈（底→顶，单调提升）、初始级联排布（cascade placement）、服务端装饰（SSD：边框、标题栏、标题文字、关闭按钮、右下角缩放手柄、激活/非激活配色；空标题窗口默认显示 `"OS01 Window"`）。
   - 标题栏左键拖拽移动、关闭按钮点击发 `WM_EVT_CLOSE`、右下角手柄左键拖拽缩放（发 `WM_EVT_CONFIGURE` + 等待客户端 `ACK_CONFIGURE` 与新尺寸 `COMMIT` 后原子对齐几何，不拉伸旧缓冲）。
   - 键盘焦点管理（点击/新窗口首帧置顶并聚焦、`WM_EVT_FOCUS` 成对切换、焦点窗口关闭/崩溃自动回落到顶层存活窗口）。
   - 指针事件路由（`ENTER`/`LEAVE`/`MOTION`/`BUTTON`/`WHEEL`，surface 局部绝对坐标）与显式指针/键盘 grab（`WM_REQ_REQUEST_GRAB` → `WM_EVT_GRAB_STATE`，支持授权、释放、失焦/销毁/断连自动回收与服务端安全逃生键）。
3. **不透明遮挡裁剪与 `GFX_PRESENT_RECTS` 批提交**：
   - 全部窗口（`XRGB8888`）视为不透明矩形；通过纯函数矩形差集管线对脏区域减去上方所有不透明窗口外框，跳过被完全遮挡的下层像素绘制，仅向内核提交最小可见脏矩形集合（单次 `gfx_present_rects()`，上限 `GFX_PRESENT_RECTS_MAX = 64`）。
4. **客户端异常退出（`SIGKILL`）原子回收**：
   - 客户端被 `SIGKILL` 或异常关闭连接后，`poll()` 收到 `POLLHUP`/`POLLERR` 或 `recv`/`send` 返回 `0`/`EPIPE`/`ECONNRESET` 时，原子回收该客户端全部 surface、解除全部 shm `munmap`、撤销其指针/键盘 grab 与拖拽状态、将旧窗口外框区域标脏以重绘下层窗口与壁纸、切换焦点至新顶层窗口，且合成器自身零崩溃、零泄漏。
   - `user/wm` 退出或被 `SIGKILL` 时，内核通过 GUI-5b 的 `fb_owner_detach` 自动解除合成器租约并回退至 `terminal.elf`/console，且正常信号退出（`SIGINT`/`SIGTERM`）时清理套接字路径。
5. **多进程客户端接入与 `desktop` 入口衔接**：
   - **原生 `libwm` 客户端**（零 `libgui` 依赖）：新增 `user/wm_demo`（仅链接 `-lwm`，纯像素绘制色块/边框/动态标记，支持命令行标题/颜色/初始尺寸/grab 测试触发与状态探针文件，用于验证非 `libgui` 原生客户端协议兼容）。
   - **`libgui` 窗口化客户端与 `desktop` 入口衔接**：
     - 扩展 `user/desktop/desktop.c` 支持 `--windowed` 参数（以及未指定 `smoke`/`probe` 且环境变量 `WM_SOCKET` 显式存在时的窗口化模式），走 `GUI_MODE_WINDOWED` + `GUI_INPUT_WINDOWED`，使用 `desktop` 现有公共 `libgui` 控件树运行在合成器窗口内；不赋值 `window_title`（保持零初始化 `NULL`，由 `user/wm` 回退渲染默认标题），无参数且未设 `WM_SOCKET` 时 100% 保持既有全屏 `GUI_MODE_ONSCREEN` 行为（`test-qemu SUITE=gui-desktop` 与 `test_desktop_audit` 零回归、不放宽任何审计规则）。
     - 同时新增轻量 `libgui` 窗口化示例/测试客户端 `user/wm_gui_app`（链接 `-lgui -lwm -lgfx`，含可点击按钮/标签与按键计数器），便于在 E2E 中与 `desktop --windowed`、`wm_demo` 同时运行 2+ 独立进程。
6. **独立验收**：
   - 宿主测试（`test_wm_compositor`）：覆盖矩形差集/不透明遮挡裁剪、Z-order 与命中测试、SSD 几何、拖拽移动/缩放状态机、焦点与指针/键盘 grab、全部 10 条服务端协议请求校验、全遮挡与同 tick 连续提交下的 `BUFFER_RELEASE` 无死锁保障、重复未提交 resize 的 `pending_slots` 回收，以及 `SIGKILL`/断连原子回收。
   - QEMU E2E（`qemutests/wm_e2e_test.py`，接入 `suites.py` 为 `wm` 套件，SMP=1 与 SMP=2）：覆盖 `user/wm` 独占启动、多窗口重叠与 Z-order 点击提升、拖拽移动与右下角缩放、焦点切换与 grab 拦截、客户端 `SIGKILL` 崩溃回收、旁路拒绝（`/dev/fb` 只读 `mmap`、`FBIOSURRENDER`、`FBIOSET_MODE` 与 `/dev/gfx0` `GFX_CREATE_VIEW` 全返回 `EACCES`）、以及 `wm` 退出后显示回退。

### 1.2 非目标

- 不修改 `wm_proto` v1 线协议 ABI（不新增或重排任何消息/结构体）。
- 不改造 `user/terminal` 接入窗口（属 `GUI-6`）。
- 不支持 Alpha 半透明混合、窗口阴影模糊、跨进程剪贴板或运行期动态改分辨率。
- 不修改或放宽 `hosttests/cases/test_desktop_audit.c`，不在 `user/desktop/` 内引入任何禁用符号（包括 `window_title`、`title_bar`、`minimize`、`maximize`、`window_decoration`、`gfx_*`、私有 `libgui` 头或颜色字面量）。

---

## 2. `user/wm` 模块划分与边界

为保证合成器核心逻辑可在宿主机上 100% 脱离 `/dev/gfx0` 与 `/dev/keyboard` 单元测试，`user/wm/` 严格分为**纯逻辑层**与**OS/显示适配层**：

| 文件 | 归属层 | 职责 | 外部依赖 |
|---|---|---|---|
| `user/wm/wm_rect.h`, `wm_rect.c` | 纯逻辑层 | 2D 整数矩形裁剪、交集、并集、单矩形差集（最多 4 块）、多窗口不透明遮挡裁剪、脏矩形集合合并与上限（64）收敛 | 仅 `<stdint.h>`, `<stddef.h>`, `<stdbool.h>` |
| `user/wm/wm_scene.h`, `wm_scene.c` | 纯逻辑层 | Z-order 窗口栈、SSD 几何、命中测试、级联初始布局、移动/缩放交互状态机、焦点/悬停/指针与键盘 grab 路由、事件发射回调抽象 | 仅 `<wm/wm_proto.h>` 与 `wm_rect.h` |
| `user/wm/wm_server.h`, `wm_server.c` | 协议/传输层 | `AF_UNIX` 监听/接收、`SO_PEERCRED` 校验、非阻塞每客户端 RX/TX 缓冲、全部 10 条 `wm_proto` 请求校验与分发、shm `shm_open`+`fstat`+`mmap`+立即 `shm_unlink`、双缓冲槽位与 `BUFFER_RELEASE` 释放队列、`POLLHUP` 原子回收 | `<wm/wm_proto.h>`, `wm_scene.h`, POSIX socket/shm/mmap |
| `user/wm/wm_render.h`, `wm_render.c` | 合成渲染层 | 壁纸填充、SSD 边框/标题栏/内置 8×8 ASCII 位图文字/关闭按钮/缩放手柄绘制、遮挡裁剪后 `gfx_sprite_blit`、16×16 指针光标叠加与光标脏区管理、`gfx_present_rects` 单次批提交 | `<gfx.h>`, `wm_scene.h`, `wm_server.h` |
| `user/wm/wm_main.c` | 进程入口与循环 | CLI 解析（`--socket`/`--probe`/`--exec`）、`/dev/fb` 分辨率探测、`gfx_open`+`gfx_acquire_compositor`+`gfx_bind_input`、`/dev/keyboard`（`gui_ps2_*`）+ `/dev/mouse`（`mouse_event_t`）+ `AF_UNIX` 统一 `poll()` 循环、每 tick 排空 `BUFFER_RELEASE` 队列、信号清理与探针快照 | `<gfx.h>`, `<gui/gui_input_ps2.h>`, `<uapi/fb.h>`, `<uapi/mouse.h>` |
| `user/wm/app.mk` | 构建清单 | `APP_LDLIBS := -lwm -lgfx -lgui`（使用 `libgui` 仅限公共 `gui_ps2_*` 纯解码器，不链接或调用任何 `libgui` 平台/控件 API） | `user/apps.mk` 自动发现 |

> **关键不变量**：`wm_rect.c` 与 `wm_scene.c` 不包含任何 `<sys/socket.h>`、`<sys/mman.h>`、`<gfx.h>` 或 POSIX 文件描述符调用，可直接编入 `hosttests` 宿主二进制进行确定性单测；`wm_server.c` 通过真实 `AF_UNIX` + `shm_open` 在宿主机测试完整 IPC + SHM 生命周期。

---

## 3. 几何、SSD、Z-Order 与交互状态机（`wm_scene`）

### 3.1 常量与容量上限

| 常量 | 值 | 说明 |
|---|---|---|
| `WM_MAX_CLIENTS` | `16` | 同时连接的客户端上限（单进程内固定数组，无动态碎片） |
| `WM_MAX_WINDOWS` | `32` | 全局同时存活的窗口 surface 上限 |
| `WM_CLIENT_RX_CAP` | `8192` | 每客户端读缓冲字节数（`> 16 + WM_MAX_PAYLOAD_BYTES`） |
| `WM_CLIENT_TX_CAP` | `16384` | 每客户端非阻塞写队列字节数；满载时断开慢客户端防合成器阻塞 |
| `WM_PENDING_RELEASE_CAP` | `16` | 每窗口待发送 `WM_EVT_BUFFER_RELEASE` 环形/定长队列上限 |
| `WM_SSD_BORDER` | `2` | 装饰窗口左/右/下边框厚度（像素） |
| `WM_SSD_TITLE_H` | `24` | 装饰窗口顶部标题栏高度（含顶边 2 px） |
| `WM_SSD_CLOSE_W` / `H` | `20` / `18` | 标题栏右侧关闭按钮热区（距右内边 3 px、顶边 3 px） |
| `WM_SSD_RESIZE_GRIP` | `12` | 右下角缩放热区边长（仅 `WM_SURFACE_FLAG_RESIZABLE`） |
| `WM_MIN_CONTENT_W` / `H` | `96` / `64` | 缩放时内容区最小宽高 |
| `WM_TITLE_KEEP_VISIBLE` | `32` | 拖拽移动时标题栏至少保留在屏幕内的最小可见宽度 |

### 3.2 坐标系与 SSD 布局

- 屏幕坐标系：左上角 `(0, 0)`，宽高 `(screen_w, screen_h)`。
- 对窗口 `w`：
  - 若 `(w->flags & WM_SURFACE_FLAG_DECORATED) != 0`：
    - `frame_w = content_w + 2 * WM_SSD_BORDER`
    - `frame_h = content_h + WM_SSD_TITLE_H + WM_SSD_BORDER`
    - 内容区左上角：`content_x = frame_x + WM_SSD_BORDER`，`content_y = frame_y + WM_SSD_TITLE_H`
  - 否则（无装饰窗口）：
    - `frame_w = content_w`，`frame_h = content_h`
    - `content_x = frame_x`，`content_y = frame_y`
- **标题回退**：若客户端创建的窗口 `title[0] == '\0'`（如 `user/desktop` 在 `--windowed` 下不设置 `window_title`），SSD 标题栏默认绘制 `"OS01 Window"`。
- **可见性规则**：窗口在 `WM_REQ_CREATE_SURFACE` 时分配并入栈，但仅在**至少完成一次有效 `WM_REQ_COMMIT`**（`mapped == true`）后参与渲染与命中测试，避免未绘制前的黑框闪烁。
- **级联初始位置**：每次新窗口创建按递增 `cascade_idx` 计算初始 `frame_x = 40 + (cascade_idx % 8) * 28`，`frame_y = 40 + (cascade_idx % 8) * 24`；若超出屏幕则回折夹紧，确保左上角至少在 `[0, screen_w - 32] × [0, screen_h - 24]` 内。

### 3.3 Z-Order 与命中测试

- 场景维护 `z_order[WM_MAX_WINDOWS]`（存储窗口全局句柄 `win_handle`，下标 `0` 为最底层、`z_count - 1` 为最顶层）。
- `wm_scene_raise(scene, win)` 将 `win` 移至 `z_order[z_count - 1]`，并将 `win` 的 `frame_rect` 标脏（使先前被其他窗口遮挡的部分重新绘制）。
- `wm_scene_hit_test(scene, px, py, &out_win)` 从 `z_count - 1` 向下遍历所有 `mapped == true` 的窗口，取第一个 `frame_rect` 包含 `(px, py)` 的窗口并细分区域：
  1. 若无装饰：返回 `WM_HIT_CLIENT`。
  2. 若有装饰且 `WM_SURFACE_FLAG_RESIZABLE`，且 `(px, py)` 落入右下角 `[frame_x + frame_w - WM_SSD_RESIZE_GRIP, frame_x + frame_w) × [frame_y + frame_h - WM_SSD_RESIZE_GRIP, frame_y + frame_h)`：返回 `WM_HIT_RESIZE_BR`。
  3. 若落入关闭按钮矩形：返回 `WM_HIT_CLOSE_BTN`。
  4. 若落入标题栏 `[frame_x, frame_x + frame_w) × [frame_y, frame_y + WM_SSD_TITLE_H)`：返回 `WM_HIT_TITLEBAR`。
  5. 若落入内容区 `[content_x, content_x + content_w) × [content_y, content_y + content_h)`：返回 `WM_HIT_CLIENT`。
  6. 其余（左/右/下边框）：返回 `WM_HIT_BORDER`。

### 3.4 拖拽移动与拖拽缩放状态机

场景维护唯一交互态 `interact`：

1. **`WM_INTERACT_NONE`（空闲）**：
   - 左键按下（`changed_buttons & 1` 且 `buttons & 1`）：
     - 若存在客户端指针 grab（`pointer_grab_win != 0`）：直接将按钮事件路由给 `pointer_grab_win`，不进入服务端拖拽（保障菜单/弹窗交互不被标题栏截胡）。
     - 否则执行命中测试：
       - `WM_HIT_NONE`：点击壁纸；若当前有聚焦窗口，发送 `WM_EVT_FOCUS(0)` 并清空焦点。
       - 命中窗口 `w`：提升 `w` 至顶层并设为焦点（详见 §3.5），随后按命中区分支：
         - `WM_HIT_TITLEBAR`：进入 `WM_INTERACT_MOVE`，记录 `anchor_ptr_x/y`、`orig_frame_x/y`。
         - `WM_HIT_CLOSE_BTN`：进入 `WM_INTERACT_CLOSE_PRESS`（记录目标窗口，松开时若仍在关闭按钮内则发 `WM_EVT_CLOSE`）。
         - `WM_HIT_RESIZE_BR`：进入 `WM_INTERACT_RESIZE`，记录 `anchor_ptr_x/y`、`orig_content_w/h`、`last_cfg_w/h`。
         - `WM_HIT_CLIENT`：将 `WM_POINTER_BUTTON` 发给 `w`。
         - `WM_HIT_BORDER`：仅提升与聚焦，不转发给客户端。
2. **`WM_INTERACT_MOVE`**：
   - 指针移动：计算 `new_x = orig_frame_x + (ptr_x - anchor_ptr_x)`、`new_y = orig_frame_y + (ptr_y - anchor_ptr_y)`；夹紧保证 `new_y >= 0`、`new_y <= screen_h - WM_SSD_TITLE_H`、`new_x + frame_w >= WM_TITLE_KEEP_VISIBLE`、`new_x <= screen_w - WM_TITLE_KEEP_VISIBLE`。
   - 将旧 `frame_rect` 与新 `frame_rect` 均加入场景脏区。
   - 左键释放：退出至 `WM_INTERACT_NONE`，重新同步悬停态（hover）。
3. **`WM_INTERACT_RESIZE`**：
   - 指针移动：计算目标内容尺寸：
     - `target_w = clamp(orig_content_w + (ptr_x - anchor_ptr_x), WM_MIN_CONTENT_W, min(screen_w, WM_MAX_SURFACE_DIM))`
     - `target_h = clamp(orig_content_h + (ptr_y - anchor_ptr_y), WM_MIN_CONTENT_H, min(screen_h, WM_MAX_SURFACE_DIM))`
   - 仅当 `(target_w != last_cfg_w || target_h != last_cfg_h)` 时，递增 `next_serial`（跳过 0），记录 `pending_cfg_serial`，向窗口发射 `WM_EVT_CONFIGURE(serial, target_w, target_h, WM_STATE_ACTIVATED | WM_STATE_RESIZING)`。
   - 左键释放：退出至 `WM_INTERACT_NONE`，若曾修改过尺寸则补发终态 `WM_EVT_CONFIGURE(next_serial, last_cfg_w, last_cfg_h, WM_STATE_ACTIVATED)`（去掉 `WM_STATE_RESIZING`）。
   - **原子几何提交不变量**：在客户端收到 `CONFIGURE` 并完成新尺寸 shm `ATTACH_SHM` + `ACK_CONFIGURE` + `COMMIT` 之前，合成器**保持旧 `content_w/h` 与旧外框尺寸**；当新尺寸 buffer `COMMIT` 到达时，将旧 `frame_rect` 标脏、原子更新 `content_w/h` 与 `frame_w/h`、再将新 `frame_rect` 标脏。这保证渲染器永远不会用新尺寸越界读取旧 shm 缓冲。

### 3.5 焦点、悬停与指针/键盘 Grab 策略

1. **键盘焦点（`focused_win`）**：
   - `wm_scene_set_focus(scene, new_win)`：若 `new_win == focused_win` 则无操作；否则：
     - 若旧 `focused_win != 0`：若旧窗口持有 `WM_GRAB_KEYBOARD`，先撤销其键盘 grab 并发送 `WM_EVT_GRAB_STATE`；发送 `WM_EVT_FOCUS(0)`；标脏旧窗口标题栏（切换非激活配色）。
     - 更新 `focused_win = new_win`。
     - 若 `new_win != 0`：发送 `WM_EVT_FOCUS(1)`；标脏新窗口标题栏（切换激活配色）。
   - 窗口首次 `COMMIT`（由未映射变为 `mapped`）：若当前无正在进行的拖拽且无其他窗口持有 `WM_GRAB_KEYBOARD`，自动置顶并调用 `wm_scene_set_focus`。
   - 窗口销毁 / 客户端断连：若被销毁窗口是 `focused_win`，将焦点切换至剩余 `mapped` 窗口中 Z-order 最顶层者（无则置 0）。
2. **显式 Grab（`WM_REQ_REQUEST_GRAB`）**：
   - `req.flags != 0` 或 `(req.grab_mask & ~(WM_GRAB_POINTER | WM_GRAB_KEYBOARD)) != 0` → 回复 `WM_EVT_ERROR(WM_ERR_INVALID_ARG)`。
   - **安全授权条件**：
     - 申请 `WM_GRAB_POINTER`：窗口须为 `mapped`，且（当前处于聚焦态或当前处于指针悬停态），且当前无服务端拖拽，且指针 grab 未被其他窗口持有（否则拒绝，回复 `WM_EVT_GRAB_STATE(0, 0)`）。
     - 申请 `WM_GRAB_KEYBOARD`：窗口须为 `mapped` 且为当前 `focused_win`，且键盘 grab 未被其他窗口持有（否则拒绝，回复 `WM_EVT_GRAB_STATE(0, 0)`）。
     - `req.grab_mask == 0`：释放该窗口当前持有的全部 grab，回复 `WM_EVT_GRAB_STATE(0, 0)`。
   - **防死锁安全逃生键**：合成器保留 `Ctrl + Alt + Esc`（在键盘事件路由前拦截）：若当前存在任意客户端 grab，强制撤销全部 grab 并通知客户端 `WM_EVT_GRAB_STATE(0, 0)`。
3. **指针路由**：
   - 若 `pointer_grab_win != 0`：所有 `MOTION`/`BUTTON`/`WHEEL` 均转换到 `pointer_grab_win` 的内容区局部坐标（允许负值或超界）并发送给该窗口。
   - 否则：根据 `wm_scene_hit_test` 的内容区命中结果维护 `hovered_win`：
     - 离开旧窗口内容区 → 向旧窗口发 `WM_POINTER_LEAVE`；
     - 进入新窗口内容区 → 向新窗口发 `WM_POINTER_ENTER`；
     - 在内容区内移动/按键/滚轮 → 发送对应事件。
4. **键盘路由**：
   - 若 `keyboard_grab_win != 0`：路由给 `keyboard_grab_win`；
   - 否则若 `focused_win != 0`：路由给 `focused_win`；
   - 否则丢弃。

---

## 4. 不透明遮挡裁剪与 `GFX_PRESENT_RECTS` 批提交

### 4.1 矩形差集与遮挡裁剪算法（`wm_rect.c`）

- 所有屏幕级合成脏区与裁剪均使用屏幕内裁剪后的闭开区间 `[x, x+w) × [y, y+h)`（空矩形 `w == 0 || h == 0` 直接丢弃）。
- **单矩形差集 `wm_rect_subtract(a, b, out[4])`**：
  - 若 `a` 与 `b` 不相交：输出 `[a]`（1 个）；
  - 若 `b` 完全包含 `a`：输出空（0 个）；
  - 否则沿 `b` 的上下左右边切分 `a \ b` 为最多 4 个互不重叠的子矩形（上条、下条、左中块、右中块），保证无重叠且面积精确等于 `area(a) - area(a ∩ b)`。
- **遮挡裁剪管线 `wm_occlude_rects(in_rects, in_count, occluders, occ_count, out_rects, out_cap)`**：
  - 对每个上层不透明遮挡矩形 `occ`（即位于目标层之上的所有 `mapped` 窗口的 `frame_rect`），将当前工作集中的每个矩形减去 `occ`；
  - 若中间结果数量超过工作上限（`WM_OCCLUDE_WORK_MAX = 128`），将当前工作集折叠合并为其最小包围盒（bounding box）再继续，保证时间与空间复杂度严格有界、零堆分配、零 OOM。

### 4.2 帧合成、单次批提交与 `BUFFER_RELEASE` 单一不变量（`wm_render.c`）

在事件循环每轮处理完所有就绪的 `poll()` 事件后：

1. **收集总脏区（仅当 `scene->damage_count > 0` 或光标移动时执行渲染）**：
   - 合并 `scene->damage[]`、上一帧光标旧矩形（若移动）与本帧光标新矩形；
   - 合并相邻/重叠矩形，若数量超过 `GFX_PRESENT_RECTS_MAX`（64），回退收敛为最小外包络矩形（1 个），确保必定可在**单次 `gfx_present_rects()`** 内原子提交。
2. **分层遮挡绘制（仅绘制可见部分）**：
   - **壁纸层**：将总脏区减去**全部** `mapped` 窗口的 `frame_rect`，仅对未被任何窗口覆盖的残余矩形调用 `gfx_fill_rect()` 填充壁纸底色。
   - **窗口层（按 Z-order 遍历每个 `mapped` 窗口 `i`）**：
     - 计算本窗口受本次脏区影响的局部交集，并减去所有位于其上方（`j > i`）窗口的 `frame_rect`，得到本窗口真正可见的子矩形列表 `vis[]`。
     - 若 `vis` 为空（窗口被上层完全遮挡）：**完全跳过该窗口的 SSD 与 shm 像素拷贝**。
     - 否则对每个 `r ∈ vis`：
       - 设置 `gfx_set_clip(gfx, r.x, r.y, r.w, r.h)`；
       - 若有装饰且 `r` 与非内容区相交，绘制 SSD 边框、标题栏（激活/非激活色）、8×8 内置位图标题文字、关闭按钮（`X`）及缩放手柄；
       - 若 `r` 与内容区相交且窗口有有效已提交 shm 缓冲，计算交集 `c = r ∩ content_rect`，直接用 `gfx_sprite_blit(gfx, c.x, c.y, buf_pixels + src_y * stride_px + src_x, buf_stride, c.w, c.h, false, 0)` 零中间拷贝贴图。
   - **指针光标层**：重置 clip 至全屏，在 `(ptr_x, ptr_y)` 处用 16×16 轮廓+填充掩码绘制合成器唯一软件光标（客户端窗口在 `GUI_MODE_WINDOWED` 下已抑制自身软件光标，杜绝双光标）。
   - 若 `present_count > 0`，调用单次 `gfx_present_rects(gfx, present_rects, present_count, &completed)`。
3. **`WM_EVT_BUFFER_RELEASE` 单一不变量与无死锁排空**：
   - **单一不变量**：服务端**仅在当前活跃槽位 `(active_slot, active_gen)` 被一条新的有效 `WM_REQ_COMMIT` 替换时**，对被替换的旧 `(old_slot, old_gen)` 发射 `WM_EVT_BUFFER_RELEASE(old_slot, old_gen)`；服务端**永远不**释放当前唯一正在显示的活跃槽位（保障后续窗口移动或遮挡暴露重绘时零撕裂）。
   - **与 `libwm` 双缓冲的精确对齐**：`libwm` 每个 surface 分配 2 个槽位（`slot 0`、`slot 1`）。帧 1 提交 `slot 0`（`slot 0` 变为活跃前缓冲，不发射释放；`slot 1` 仍为空闲 `busy=false`）；帧 2 客户端无阻塞获取 `slot 1` 提交，`COMMIT(slot 1)` 替换 `slot 0`，服务端将 `(0, gen0)` 写入该窗口的 `pending_release[]` 释放队列，本轮合成后发射 `WM_EVT_BUFFER_RELEASE(0, gen0)`，`slot 0` 变为空闲、`slot 1` 成为新活跃前缓冲。
   - **两大边界防死锁**：
     1. **同 tick 连续提交（pipelined commits）**：客户端在同一轮 `poll()` 内尚未进入渲染前连续发送 `COMMIT(slot 0)` 与 `COMMIT(slot 1)` 时，第二条 `COMMIT` 替换第一条活跃槽的瞬间即立刻将 `(0, gen0)` 入队 `pending_release[]`，不会丢失释放通知。
     2. **全遮挡窗口 / `present_count == 0` 帧**：`wm_server_drain_releases()` 在每轮事件循环尾部（紧随 `wm_render_frame()` 之后）**无条件**遍历全部窗口排空 `pending_release[]` 并入队发送 `WM_EVT_BUFFER_RELEASE`，不受该窗口是否被完全遮挡、也不受本帧 `present_count` 是否为 `0` 影响，彻底杜绝后台全遮挡客户端 `wm_surface_acquire_buffer() -> EAGAIN` 死锁。

---

## 5. 服务端协议、SHM 生命周期与崩溃回收（`wm_server`）

### 5.1 连接握手与凭证绑定

1. 服务端创建 `socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0)`，先 `unlink(sock_path)` 清理可能遗留的旧路径，再 `bind()` + `listen(fd, 16)`。
2. `accept()` 后立即：
   - 设置新 fd 为 `O_NONBLOCK`；
   - 调用 `getsockopt(cfd, SOL_SOCKET, SO_PEERCRED, &cred, &len)`，验证 `cred.pid > 0`；失败则立即关闭连接；
   - 将 `peer_pid = (uint32_t)cred.pid` 绑定到 `wm_client_conn_t`，作为该连接所有 `WM_REQ_ATTACH_SHM` 的唯一可信 PID 来源。
3. 帧解析与握手约束：
   - 对收到的数据流循环调用 `wm_proto_try_decode_frame()`；其内部自动校验 `WM_PROTO_MAGIC`、`WM_PROTO_VERSION` 与 `hdr.length <= WM_MAX_PAYLOAD_BYTES`，若返回 `< 0`，回复 `WM_EVT_ERROR(WM_ERR_PROTOCOL)` 并断开连接。
   - 握手完成（收到合法 `WM_REQ_HELLO` 并回复 `WM_EVT_WELCOME`）前，若收到除 `WM_REQ_HELLO` 外的任何请求，回复 `WM_EVT_ERROR(WM_ERR_PROTOCOL)` 并断开连接；已握手后重复收到 `WM_REQ_HELLO` 回复 `WM_EVT_ERROR(WM_ERR_PROTOCOL)`。

### 5.2 全部 10 条 `WM_REQ_*` 服务端校验与响应契约

| 请求码 | 负载与边界校验 | 服务端行为与响应 |
|---|---|---|
| `WM_REQ_HELLO` (`0x0001`) | `hdr.length == sizeof(wm_req_hello_t)`、`hdr.object_id == 0`、`client_version == WM_PROTO_VERSION` | 标记已握手，回复 `WM_EVT_WELCOME(WM_PROTO_VERSION, 0, screen_w, screen_h, WM_FORMAT_XRGB8888, 0)`；版本不匹配返 `WM_EVT_ERROR(WM_ERR_PROTOCOL)` 并断开 |
| `WM_REQ_CREATE_SURFACE` (`0x0002`) | `hdr.length == sizeof(wm_req_create_surface_t)`、`req.surface_id != 0`、同客户端 `surface_id` 未重复、`width/height` 在 `[1, WM_MAX_SURFACE_DIM]`、`flags` 仅含 `WM_SURFACE_FLAG_DECORATED \| WM_SURFACE_FLAG_RESIZABLE`、`reserved0 == 0 && reserved1 == 0`、`title` 须在 `WM_TITLE_MAX` 内 NUL 结尾、全局窗口数 `< WM_MAX_WINDOWS` | 分配窗口（未映射 `mapped = false`），按级联规则分配初始坐标；满额返 `WM_EVT_ERROR(WM_ERR_NO_MEMORY)`，非法参数返 `WM_ERR_INVALID_ARG`，重复 ID 返 `WM_ERR_PROTOCOL` |
| `WM_REQ_DESTROY_SURFACE` (`0x0003`) | `hdr.length == 0`、`(client, hdr.object_id)` 对应窗口存在 | 原子销毁窗口：`munmap` 全部 `slots[]`/`pending_slots[]`、撤销 grab/拖拽/悬停、将旧 `frame_rect` 标脏、重算焦点并向新顶层发 `WM_EVT_FOCUS(1)`；不存在返 `WM_ERR_INVALID_OBJECT` |
| `WM_REQ_SET_TITLE` (`0x0004`) | `hdr.length == sizeof(wm_req_set_title_t)`、窗口存在、`title` 在 `WM_TITLE_MAX` 内 NUL 结尾 | 更新窗口标题；若 `mapped && decorated`，将标题栏区域标脏 |
| `WM_REQ_ATTACH_SHM` (`0x0005`) | 详见 §5.3 | 校验命名与尺寸、`shm_open` + 立即 `shm_unlink` + `fstat` + `mmap` 并挂载到 `slots[]` 或 `pending_slots[]` |
| `WM_REQ_DAMAGE` (`0x0006`) | 变长帧：先检查 `hdr.length >= sizeof(wm_req_damage_t)`、读 `wm_req_damage_t` 后校验 `1 <= count <= WM_MAX_DAMAGE_RECTS`、`reserved == 0`、`hdr.length == sizeof(wm_req_damage_t) + count * sizeof(wm_rect_t)`、窗口存在 | 对每个 `wm_rect_t` 用无符号/64 位防溢出算术夹紧到当前内容区（`x >= 0, y >= 0`，超出部分截断，空矩形忽略）并累积至该窗口的 `pending_damage[]`（超 64 个时合并包围盒） |
| `WM_REQ_COMMIT` (`0x0007`) | `hdr.length == sizeof(wm_req_commit_t)`、窗口存在、`buffer_id < 2`、`buffer_gen != 0`、`flags == 0`、`(buffer_id, buffer_gen)` 必须命中该窗口的 `slots[buffer_id]` 或 `pending_slots[buffer_id]`（否则返 `WM_ERR_INVALID_ARG`） | 若命中 `pending_slots[buffer_id]`，先将旧 `active_slot` 记入 `pending_release[]` 并 `munmap` 已被淘汰的旧代际槽位、晋升 `pending_slots` 为 `slots`；若命中 `slots[buffer_id]` 且与旧 `active_slot` 不同（或代际不同），将旧 `(active_slot, active_gen)` 记入 `pending_release[]`。若尺寸变化，旧 `frame_rect` 标脏 → 原子更新 `content_w/h` 与 `frame_w/h` → 新 `frame_rect` 标脏。若本次 `COMMIT` 前无待处理 `pending_damage`，默认将整个内容区标脏；否则将 `pending_damage` 转换至屏幕坐标标脏并清空。若首次映射，置 `mapped = true` 并置顶/聚焦（满足 §3.5 条件） |
| `WM_REQ_ACK_CONFIGURE` (`0x0008`) | `hdr.length == sizeof(wm_req_ack_configure_t)`、窗口存在、`serial != 0`、`reserved == 0` | 记录 `win->acked_cfg_serial = req.serial` |
| `WM_REQ_REQUEST_GRAB` (`0x0009`) | `hdr.length == sizeof(wm_req_grab_t)`、窗口存在、`flags == 0`、`grab_mask` 仅含 `WM_GRAB_POINTER \| WM_GRAB_KEYBOARD` | 按 §3.5.2 规则授权或拒绝并回复 `WM_EVT_GRAB_STATE(effective_mask, active)` |
| `WM_REQ_PING` (`0x000A`) | `hdr.length == sizeof(wm_req_ping_t)`、`hdr.object_id == 0`、`reserved == 0` | 立即回复 `WM_EVT_PONG(req.serial, 0)`（支撑 `wm_client_roundtrip()` 同步屏障） |

- 未知 `hdr.type`：回复 `WM_EVT_ERROR(WM_ERR_PROTOCOL, hdr.type, 0, 0)`。

### 5.3 SHM 校验、映射与即时 `shm_unlink`

收到 `WM_REQ_ATTACH_SHM(object_id = surface_id)` 时：

1. 查找 `(client, surface_id)` 对应窗口，校验 `hdr.length == sizeof(wm_req_attach_shm_t)`、`buffer_id < 2`、`buffer_gen != 0`、`reserved == 0`、`shm_name` NUL 结尾。
2. 调用 `wm_proto_validate_shm_name(req.shm_name, client->peer_pid)` 与 `wm_proto_validate_surface_dims(req.width, req.height, req.stride, req.format, req.byte_size)`。
3. 构造栈上 POSIX 路径 `"/<shm_name>"`，调用 `shm_open(posix_name, O_RDONLY, 0)`。
4. **只要 `shm_open` 成功，无条件立即调用 `shm_unlink(posix_name)`**（无论后续 `fstat` 或 `mmap` 成功与否），彻底杜绝 `/tmp/.shm_*` 残留。
5. `fstat(fd, &st)` 校验 `S_ISREG(st.st_mode)` 且 `(uint64_t)st.st_size >= req.byte_size`；通过后 `mmap(NULL, req.byte_size, PROT_READ, MAP_SHARED, fd, 0)` 并 `close(fd)`。
6. 双缓冲与 resize 槽位管理（`slots[2]` + `pending_slots[2]`）：
   - 若目标槽位 `slots[slot]` 当前**不是**窗口的活跃前缓冲（或尚未映射）：先 `munmap` 旧 `slots[slot]`（如有），直接将新映射写入 `slots[slot]`；
   - 若 `slots[slot]` 当前**正是**活跃前缓冲（典型场景：`wm_surface_resize()` 连续发送 `ATTACH_SHM(0, new_gen)` 与 `ATTACH_SHM(1, new_gen)`，尚未 `COMMIT`）：将新映射存入 `pending_slots[slot]`，保持 `slots[active_slot]` 完整可用直至新尺寸 `COMMIT` 到达；
   - **连续多次未提交 resize 防泄漏**：在写入 `pending_slots[slot]` 之前，若 `pending_slots[slot]` 上已存在更早的未晋升映射，必须先 `munmap` 该旧 `pending_slots[slot]` 再覆盖写入，杜绝地址空间泄漏。

### 5.4 `POLLHUP` / `SIGKILL` 原子回收

当 `poll()` 对某客户端 fd 返回 `POLLHUP | POLLERR | POLLNVAL`，或非阻塞 `recv()` 返回 `0` / 非 `EAGAIN` 错误，或 `send(..., MSG_NOSIGNAL | MSG_DONTWAIT)` 返回 `EPIPE` / `ECONNRESET` / TX 队列溢出时，调用 `wm_server_drop_client(server, client)`：

1. 遍历该客户端拥有的全部窗口：
   - 若窗口正处于服务端拖拽（`DRAG_MOVE`/`DRAG_RESIZE`/`CLOSE_PRESS`），立即复位交互态至 `WM_INTERACT_NONE`；
   - 若窗口持有指针/键盘 grab，清除 grab；
   - 若窗口是 `hovered_win`，清除 `hovered_win`；
   - 若窗口曾 `mapped`，将其 `frame_rect` 加入场景脏区；
   - 从 Z-order 栈移除窗口，若其为 `focused_win`，将焦点切换至新顶层存活窗口并向新顶层发送 `WM_EVT_FOCUS(1)`；
   - `munmap` 该窗口所有已映射的 shm 槽位（`slots[]` 与 `pending_slots[]`），清空 `pending_release[]`。
2. `close(client->fd)`，清空 `wm_client_conn_t` 槽位。
3. 下一帧合成自动重绘被暴露的下层窗口与壁纸，并由 `gfx_present_rects()` 提交。

---

## 6. 物理输入采集与事件循环（`wm_main`）

1. **启动顺序**：
   - `signal(SIGPIPE, SIG_IGN)`，注册 `SIGINT`/`SIGTERM` 处理函数置 `g_stop = 1`。
   - `open("/dev/fb", O_RDONLY)` + `read()` 获取 `fb_info.width`, `fb_info.height` 并 `close(fb_fd)`。
   - `gfx_open(0, 0, screen_w, screen_h)` → `gfx_acquire_compositor(gfx)`（失败直接报错退出，不降级为普通前台以免破坏独占语义）。
   - `open("/dev/keyboard", O_RDONLY | O_NONBLOCK)`（必需）与 `open("/dev/mouse", O_RDONLY | O_NONBLOCK)`（可选，缺失时降级为纯键盘）。
   - `gfx_bind_input(gfx, kbd_fd, mouse_fd, &input_state)`；用 `input_state.initial_modifiers & 1 ? GUI_MOD_CAPS : 0` 调用 `gui_ps2_init(&ps2, init_mod)`。
   - 启动 `wm_server_listen(sock_path)`。
   - 若指定 `--exec <cmd>`，通过 `fork()` + `setenv("WM_SOCKET", sock_path, 1)` + `execl("/bin/sh", "sh", "-c", cmd, NULL)` 启动会话初始客户端（并在主循环用 `waitpid(-1, NULL, WNOHANG)` 回收已退出子进程，防止僵尸进程）。
   - 若指定 `--probe <nonce>`，在就绪后与每次窗口数/焦点/几何/grab/崩溃回收状态变化时原子写入 `/tmp/wm-probe-<nonce>.state`（临时文件 + `rename`），供 QEMU E2E 精确断言状态而不依赖盲等。
2. **`poll()` 循环**：
   - 监听 `listen_fd`（`POLLIN`）、`kbd_fd`（`POLLIN`）、`mouse_fd`（若有，`POLLIN`）以及所有已连接客户端 fd（`POLLIN`，若 `tx_len > 0` 追加 `POLLOUT`），超时 `20 ms`（兼顾 `gui_ps2_expire()` 与信号退出响应）。
   - 键盘读出原始 Set 1 字节 → `gui_ps2_feed(&ps2, byte, now_ms, &kev)` → 检查 `Ctrl+Alt+Esc` 逃生键 → 转为 `wm_evt_key_t` 送入 `wm_scene_handle_key()`。
   - 鼠标读出 8 字节 `mouse_event_t`（对齐校验）→ 累加 `(dx, dy)` 夹紧至 `[0, screen_w - 1] × [0, screen_h - 1]` → 计算 `changed_buttons` → 送入 `wm_scene_handle_pointer()`。
   - 全部事件处理完毕后：
     1. 若有脏区或光标移动，执行一次 `wm_render_frame()`（遮挡裁剪 + `gfx_present_rects`）；
     2. 无条件执行 `wm_server_drain_releases()` 排空全部窗口的 `pending_release[]`（覆盖全遮挡窗口与同 tick 连续提交）；
     3. 尝试非阻塞 flush 所有客户端 TX 队列。
3. **退出清理**：
   - 断开所有客户端并 `munmap` 所有 shm、`close(listen_fd)`、`unlink(sock_path)`、`gfx_unbind_input(gfx)`、`close(kbd_fd)`/`close(mouse_fd)`、`gfx_release(gfx)`、`gfx_close(gfx)`。

---

## 7. 多进程客户端接入与 `desktop` 入口衔接

### 7.1 `user/desktop` 窗口化衔接（零破坏兼容）

- 在 `user/desktop/desktop.c` 中新增入口判断（不触碰 `desktop_shell.c` / `desktop_apps.c` / `desktop_registry.c`，亦不修改 `hosttests/cases/test_desktop_audit.c`，100% 通过 `test_desktop_audit`）：
  - 若命令行参数为 `--windowed`（可选 `--socket <path>`、`--width <w>`、`--height <h>`），或无 `smoke`/`probe` 参数且环境变量 `WM_SOCKET` 非空：
    - 使用 `pcfg.mode = GUI_MODE_WINDOWED`，默认窗口尺寸 `520 × 360`（可通过参数覆盖），`pcfg.window_flags = WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE`，`pcfg.wm_socket_path = sock_path`；**保持 `pcfg` 中标题字段零初始化（`NULL`）**，避免触碰 `test_desktop_audit.c` 的禁用词检查（`libgui` 与 `libwm` 均原生安全支持 `NULL` 标题，由 `user/wm` 默认渲染 `"OS01 Window"`）；
    - 使用 `icfg.mode = GUI_INPUT_WINDOWED`；
    - 退出码处理：在 `GUI_MODE_WINDOWED` 下将 `status == GUI_STATUS_CLOSED` 单独分支为正常退出（`rc = 0`，不打印错误日志），其他非 `GUI_STATUS_OK` 保持原有错误日志与 `rc = 1`。
  - 否则（无参数且无 `WM_SOCKET`，或 `smoke` / `probe`）：保持既有 `GUI_MODE_ONSCREEN` / `GUI_MODE_OFFSCREEN` 路径完全不变（`gui-desktop` 全屏 E2E 不设 `WM_SOCKET`，零干扰）。

### 7.2 原生 `libwm` 客户端 `user/wm_demo`（零 `libgui` 依赖）

- 位置：`user/wm_demo/{app.mk, wm_demo.c}`，`APP_LDLIBS := -lwm`（**不链接 `libgui` 与 `libgfx`**，直接验证独立 `libwm` 客户端能力）。
- 功能：
  - 支持参数：`--socket <path>`、`--title <name>`、`--color <hex>`（如 `0x2266CC`）、`--width <w>`、`--height <h>`、`--grab-on-key`（按下特定键如 `g` 时请求 `WM_GRAB_POINTER | WM_GRAB_KEYBOARD`，再按 `u` 释放）、`--probe <path>`（将收到的 `configure`/`focus`/`key`/`pointer`/`grab_state`/`close` 计数与当前宽高原子写入探针文件，供 E2E 断言）。
  - 收到 `WM_EVT_CONFIGURE` 后执行 `wm_surface_resize()` + `wm_surface_ack_configure()` + 重绘新尺寸纯色+边框+对角标记并 `COMMIT`。
  - 收到 `WM_EVT_CLOSE` 或断连时干净退出。

### 7.3 轻量 `libgui` 窗口客户端 `user/wm_gui_app`

- 位置：`user/wm_gui_app/{app.mk, wm_gui_app.c}`，`APP_LDLIBS := -lgui -lwm -lgfx`。
- 功能：
  - 使用 `GUI_MODE_WINDOWED` + `GUI_INPUT_WINDOWED` 创建一个带 `GUI_WIDGET_LABEL` 与 `GUI_WIDGET_BUTTON` 的轻量窗口，支持 `--socket <path>`、`--title <name>`、`--width <w>`、`--height <h>`、`--probe <path>`。
  - 验证 `libgui` 窗口化路径在真实 `user/wm` 合成器下的按钮点击、按键计数、窗口缩放重排与关闭退出。

### 7.4 旁路验证工具复用

- 在 `user/wm_demo` 中内嵌 `--probe-bypass <out_path>` 子模式（或独立小探针逻辑，直接调用内核 `open`/`mmap`/`ioctl` 而不依赖 `libgfx`，从而保持 `user/wm_demo` 零 `libgfx`/`libgui` 依赖），在 `user/wm` 持有合成器租约期间依次尝试：
  1. `open("/dev/fb", O_RDONLY)` + `mmap(PROT_READ, MAP_SHARED)` → 必须失败且 `errno == EACCES`；
  2. `open("/dev/fb", O_RDWR)` + `ioctl(FBIOSURRENDER)` → 必须失败且 `errno == EACCES`；
  3. `open("/dev/fb", O_RDWR)` + `ioctl(FBIOSET_MODE)` → 必须失败且 `errno == EACCES`；
  4. `open("/dev/gfx0", O_RDWR)` + `ioctl(GFX_CREATE_VIEW)` → 必须失败且 `errno == EACCES`。
- 并在 `user/wm` 退出后再验证上述路径恢复可用（显示租约归还、内核无 panic）。

---

## 8. 构建、测试注册与打包集成

- **双架构用户态与 rootfs**：`user/wm/app.mk`、`user/wm_demo/app.mk`、`user/wm_gui_app/app.mk` 均遵循 `user/apps.mk` 自动发现规则，`x86_64-clang` 与 `aarch64-clang` 共用 `config/rootfs.mk` 的 `ROOTFS_USER_PROGRAMS` / `ROOTFS_FILES`（`aarch64-clang.mk` 的 `USER_EXCLUDED_PROGRAMS` 仅排除 `netmodeltest`），因此 `/bin/wm`、`/bin/wm_demo`、`/bin/wm_gui_app` 自动进入双架构构建与 rootfs 镜像。
- **宿主单测与测试目录注册**：
  - `hosttests/mk/wm.mk` 新增 `test_wm_compositor.elf`（编译 `user/wm/wm_rect.c`、`user/wm/wm_scene.c`、`user/wm/wm_server.c` 与 `hosttests/cases/test_wm_compositor.c`）；
  - `hosttests/cases/test_wm_compositor.c` 顶部标注 `/* @os01-test ... scenarios: [gui.wm.compositor] */`，并在 `config/test-scenarios.json` 注册 `gui.wm.compositor`；
  - 运行 `make regen-test-catalog` 更新 `config/test-catalog.json` 与 `mk/generated/test-registry.mk`，确保 `check-test-catalog`、`test-gui-host` 与 `test-host` 全绿。
- **QEMU E2E 套件**：`qemutests/wm_e2e_test.py` 接入 `qemutests/suites.py`（`id: "wm"`，`entrypoint: "test-qemu SUITE=wm"`），同步在 `config/test-scenarios.json` 注册并运行 `check-scenarios`。

---

## 9. 独立验收标准

1. **宿主单测（`test_wm_compositor` + 存量 `test_wm_proto` / `test_wm_client` / `test_gui_windowed` / `test_desktop_audit`）**：
   - 矩形差集（不相交、完全覆盖、四向切分、多窗口层叠遮挡、超上限折叠）；
   - Z-order 提升、级联排布、SSD 命中测试（关闭按钮、标题栏、右下角缩放热区、内容区、边框）；
   - 标题栏拖拽移动与屏边夹紧、关闭按钮按下/移出取消/按钮内释放发 `WM_EVT_CLOSE`；
   - 右下角拖拽缩放发 `WM_EVT_CONFIGURE`、resize 期间新 `ATTACH_SHM` 不破坏旧 `active_slot`、连续多次未提交 resize 及时 `munmap` 旧 `pending_slots`、新尺寸 `COMMIT` 后原子切换几何并释放旧槽位；
   - `WM_EVT_BUFFER_RELEASE` 单一不变量：首帧不释放活跃槽、双缓冲交替释放旧槽、同 tick 连续双提交不丢释放、全遮挡窗口照常收到 `BUFFER_RELEASE`；
   - 全部 10 条 `WM_REQ_*` 校验（含 `WM_REQ_PING` → `WM_EVT_PONG`、`WM_REQ_DAMAGE` 变长与溢出夹紧、无 damage 时 `COMMIT` 默认全内容区标脏、非法参数/越界/未握手拒绝）；
   - 焦点切换成对 `WM_EVT_FOCUS(0)/(1)`、指针 `ENTER`/`LEAVE`/`MOTION`/`BUTTON`/`WHEEL`、显式指针/键盘 grab 授权/拒绝/释放/`Ctrl+Alt+Esc` 逃生；
   - 真实 `AF_UNIX` + `shm_open` 服务端测试：`SO_PEERCRED` 校验、非法 shm 名拒绝、`shm_unlink` 即时清理验证、客户端直接 `close`/模拟 `SIGKILL` 后原子回收窗口/shm/grab/focus 并标脏下层区域。
2. **双架构编译与静态审计门禁**：
   - `PROFILE=x86_64-clang` 与 `PROFILE=aarch64-clang` 的 `lib` / `user` 编译全绿；
   - `check-test-catalog`、`check-scenarios`、`test-libc-api-audit`、`test-gui-host`、`test-host`、`test-static`（含 `gui-build-audit`）全绿。
3. **QEMU E2E（`qemutests/wm_e2e_test.py`，`x86_64` SMP=1 与 SMP=2）**：
   - 启动 `/bin/wm --probe <nonce>` 独占显示并验证旁路拒绝（`/dev/fb` 只读 `mmap`、`FBIOSURRENDER`、`FBIOSET_MODE`、`/dev/gfx0` `GFX_CREATE_VIEW` 全返回 `EACCES`）；
   - 同时启动 2+ 独立客户端进程（原生 `libwm` 客户端 `wm_demo` + `libgui` 客户端 `wm_gui_app` + `desktop --windowed`），QMP `screendump` 验证多窗口重叠画面与 SSD 渲染；
   - QMP 注入真实鼠标点击下层窗口验证 Z-order 提升与焦点切换（探针 + 像素变化双证）；
   - QMP 注入真实鼠标拖拽标题栏移动窗口、拖拽右下角缩放手柄验证 `CONFIGURE` + `COMMIT` 尺寸更新；
   - 验证键盘输入精准投递至焦点窗口及 grab 拦截；
   - 对前台客户端发送 `SIGKILL`，验证合成器存活、窗口与 shm 原子回收、焦点自动回落到下层窗口、下层区域重绘；
   - 优雅停止 `/bin/wm`，验证 `/tmp/wm.sock` 清理、显示租约释放且内核无 panic。
