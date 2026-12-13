# GUI-5b 设计规格：图形旁路收紧、二进制窗口协议、`libwm` 客户端库与 `libgui` 窗口后端

- **状态**：Approved（已通过 Subagent Round-2 评审）
- **日期**：2026-12-13
- **归属**：Roadmap P3 `GUI-5b`（拆自 GUI-5 阶段 2）
- **基线依赖**：`GUI-5a` 命名 `AF_UNIX` `SOCK_STREAM` + `SO_PEERCRED` + `MSG_DONTWAIT`/`MSG_NOSIGNAL` ✅；`shm_open`（`/tmp/.shm_*`）+ `MAP_SHARED` ✅；`GUI-4` 原生 `libgui` ✅
- **下游消费者**：`GUI-5c`（Window Server + 合成器 `user/wm`）、`GUI-6`（`terminal` 窗口化）及任意原生 `libwm` 客户端
- **目标架构**：`x86_64-clang` 与 `aarch64-clang` 双架构中立

---

## 1. 背景与范围

GUI-5（Window Server + Compositor）按三个可独立合入与验收的阶段推进：

1. **GUI-5a**（已完成）：命名 `AF_UNIX` `SOCK_STREAM`、`SO_PEERCRED`、`MSG_DONTWAIT`/`MSG_NOSIGNAL`、`SIGPIPE` 策略。
2. **GUI-5b（本规格）**：
   - 收紧 `/dev/fb`（只读 `mmap`、`FBIOSURRENDER`、`FBIOSET_MODE`）与 `/dev/gfx0`（合成器独占租约、防未授权 `GFX_ACQUIRE` 与重叠 view 旁路，保留崩溃回退 `terminal.elf`/console）；
   - 定版二进制窗口协议 `wm_proto` v1（surface、`/tmp/.shm_*` + `MAP_SHARED` 双缓冲与 `buffer_gen` 防 ABA、damage commit、`configure`/`ack_configure`、buffer release、输入/焦点/抓取事件）；
   - 实现零控件依赖、可独立链接的 `libwm`（`.a` 与 `.so`）并接入双架构 sysroot / rootfs；
   - 实现 `libgui` 的 `GUI_MODE_WINDOWED` 后端与 `GUI_INPUT_WINDOWED` 输入模式，复用 `libwm` 对接窗口协议。
3. **GUI-5c（后续）**：可信 Window Server + 合成器（`user/wm`）、Z-order、SSD、拖拽缩放、遮挡裁剪与多窗口 QEMU E2E。

### 1.1 明确目标

1. **内核显示安全边界（新增标志位独占）**：
   - 新增 `GFX_ACQUIRE_EX` ioctl 与 `GFX_ACQUIRE_FLAG_COMPOSITOR` 标志位，使可信合成器获得全屏独占租约；
   - 租约生效期间，拒绝未授权进程的 `/dev/fb` 只读 `mmap`、`FBIOSURRENDER`、`FBIOSET_MODE`、`/dev/gfx0` 的 `GFX_ACQUIRE` / `GFX_ACQUIRE_EX` / `GFX_REGISTER_FALLBACK` / `GFX_REPLACE_FALLBACK` 以及当前模式代内的 `GFX_CREATE_VIEW`；
   - 保持无合成器时存量全屏应用（`desktop`、`tetris`、`test_gui`、`terminal`）与 `FB_RESOLUTION_TEST` 100% 向后兼容；
   - 合成器主动 `GFX_RELEASE`、异常退出（`SIGKILL` / 最终 `close` 触发 `fb_owner_detach`）或后端故障（`fb_mark_failed`）时，原子清除独占租约并自动回退至 `g_fallback`（`terminal.elf`）或内核 console。
2. **稳定二进制窗口协议（`wm_proto` v1）**：
   - 固定小端定宽结构体 + `_Static_assert` 校验；无 `SCM_RIGHTS` 依赖，通过 `/tmp/.shm_*` 短名与 `MAP_SHARED` 共享像素缓冲，由**服务端**在完成 `shm_open` + `fstat` 校验 + `mmap` 后立即 `shm_unlink` 清理路径，杜绝客户端异常退出后的 `/tmp` 残留；
   - 在 `ATTACH_SHM` / `COMMIT` / `BUFFER_RELEASE` 中携带单调递增的 `buffer_gen`，彻底消除 resize 跨代 `BUFFER_RELEASE` 的 ABA 竞态；
   - 覆盖 `HELLO`/`WELCOME` 握手、surface 生命周期、双缓冲 `ATTACH_SHM`/`DAMAGE`/`COMMIT`/`BUFFER_RELEASE`、`CONFIGURE`/`ACK_CONFIGURE` 串行号同步、键盘/指针/焦点/关闭/抓取（grab）事件与协议错误回报。
3. **独立、零控件依赖的 `libwm`（`.a` + `.so`）**：
   - 不依赖 `libgui` 或 `libgfx`，仅依赖标准 `libc`（含 `AF_UNIX`、`poll`、`shm_open`、`mmap`）；
   - 同时产出 `libwm.a` 与 `libwm.so`（SONAME `/lib/libwm.so`），进入双架构 sysroot staging 与 rootfs `/lib/libwm.so`，供 `libgui`、`GUI-6`（`terminal`）与原生客户端直接链接。
4. **`libgui` 窗口化后端（`GUI_MODE_WINDOWED`）**：
   - 保持 `GUI_MODE_ONSCREEN` 与 `GUI_MODE_OFFSCREEN` 语义零破坏；
   - 新增 `GUI_MODE_WINDOWED` 与 `GUI_INPUT_WINDOWED`，以持久化 `shadow_canvas` + 增量同步双缓冲保证无残影与 `EAGAIN` 零丢脏区，以绝对坐标指针路径 + 抑制软件光标避免双光标，并将 `WM_EVT_CLOSE`/断连收敛至 `GUI_STATUS_CLOSED`。

### 1.2 非目标（本阶段不做）

- 不实现真正的合成器进程 `user/wm`（属 GUI-5c）；本阶段仅提供协议定义、`libwm` 客户端库、服务端编解码辅助及宿主 mock server。
- 不修改 `user/terminal` 接入窗口（属 GUI-6），不改造 `user/desktop` 为多进程入口（属 GUI-5c）。
- 不新增 `SCM_RIGHTS` 文件描述符传递（按 GUI-5a 既定边界，走 `/tmp/.shm_*` 名称 + 服务端校验/清理）。
- 不支持 Alpha 透明合成或跨客户端剪切板（v1 像素格式固定为 `XRGB8888`，后续版本通过 `HELLO` capabilities 扩展）。

---

## 2. 内核图形旁路收紧与合成器独占租约

### 2.1 UAPI 增量（`kernel/include/uapi/gfx.h` 与 `libgfx/gfx.h`）

在 `kernel/include/uapi/gfx.h` 追加（不改变任何既有 ioctl 编号与结构体布局）：

```c
/* GUI-5b: extended foreground acquire with compositor-exclusive lease. */
#define GFX_ACQUIRE_EX 0x470E

#define GFX_ACQUIRE_FLAG_COMPOSITOR (1u << 0)

/* Added to gfx_display_state_t.flags when caller holds compositor lease. */
#define GFX_DISPLAY_STATE_COMPOSITOR (1u << 2)

typedef struct {
    uint32_t flags;     /* 0 or GFX_ACQUIRE_FLAG_COMPOSITOR */
    uint32_t reserved;  /* must be 0 */
} gfx_acquire_req_t;

_Static_assert(sizeof(gfx_acquire_req_t) == 8,
               "gfx_acquire_req_t must be 8 bytes (ABI)");
_Static_assert(offsetof(gfx_acquire_req_t, flags) == 0, "flags offset");
_Static_assert(offsetof(gfx_acquire_req_t, reserved) == 4, "reserved offset");
```

在 `libgfx/gfx.h` 新增薄封装：

```c
int gfx_acquire_compositor(gfx_handle_t *h);
```

- `h == NULL` → 返回 `-1`，`errno = EINVAL`，不发 ioctl；
- 否则构造 `gfx_acquire_req_t req = { .flags = GFX_ACQUIRE_FLAG_COMPOSITOR, .reserved = 0 }`，调用 `ioctl(h->fd, GFX_ACQUIRE_EX, &req)`。

### 2.2 状态机、快照扩展与锁序（`kernel/driver/fb_state.c`）

在 `kernel/include/driver/fb_state.h`（已包含 `<uapi/gfx.h>`）的 `fb_snapshot_t` 中追加只读快照字段（与 `state.generation` 及 `state.info` 在**同一把 `display_state_lock`** 下原子采样，彻底消除 `gfx_ioctl_create_view()` 的 TOCTOU 窗口）：

```c
typedef struct fb_snapshot {
    struct fb_state state;
    uint32_t *addr;
    uint64_t mapped_size;
    bool compositor_active;
} fb_snapshot_t;
```

在 `kernel/driver/fb_state.c` 的 `display_state_lock` 下新增：

- `static bool g_owner_is_compositor;`（初始 `false`）
- `static uint64_t g_compositor_mode_seq;`（记录合成器取得租约时的 `g_fb_state.generation`，非合成器态为 `0`）

新增内核协调接口（声明于 `kernel/include/driver/fb_state.h`）：

```c
int  fb_owner_acquire_ex(const void *cookie, uint64_t expected_mode,
                         uint32_t flags, const gfx_view_desc_t *view_rect);
bool fb_is_compositor_active(void);
```

既有 `fb_owner_acquire(cookie, expected_mode)` 直接转发为 `fb_owner_acquire_ex(cookie, expected_mode, 0, NULL)`。

#### `fb_owner_acquire_ex(cookie, expected_mode, flags, view_rect)` 语义

所有模式代校验、全屏几何校验与所有权冲突校验**均在 `display_state_lock` 下按固定优先级执行**（彻底消除 `gfx.c` 解锁读快照带来的 TOCTOU 与 `-EINVAL`/`-ESTALE` 错乱）：

1. **参数前置校验**：
   - `!cookie` 或 `(flags & ~GFX_ACQUIRE_FLAG_COMPOSITOR) != 0` → `-EINVAL`；
   - 若请求 `GFX_ACQUIRE_FLAG_COMPOSITOR` 且 `view_rect == NULL` → `-EINVAL`；
2. **取 `fb_control_lock()`**；检查 `g_initialized`（`-EAGAIN`）、`g_backend_failed`（`-EIO`）；
3. **在 `display_state_lock` 下按严格顺序校验**：
   - `g_raw_writable_mmap_seen` → `-EBUSY`；
   - **`expected_mode != 0 && expected_mode != g_fb_state.generation` → `-ESTALE`**（优先于几何校验，旧模式视图必定返回 `-ESTALE`）；
   - 若请求 `GFX_ACQUIRE_FLAG_COMPOSITOR`：
     - `cookie == g_fallback` → `-EINVAL`（fallback 角色与合成器角色严格分离，防止终端兼任合成器后失去崩溃回退目标）；
     - `view_rect->x != 0 || view_rect->y != 0 || view_rect->w != g_fb_state.info.width || view_rect->h != g_fb_state.info.height` → `-EINVAL`（必须全屏）；
   - 若 `g_owner == cookie`：
     - 若已持合成器租约，或本次 `flags == 0`：幂等返回 `0`（不降级已持有的 `g_owner_is_compositor`）；
     - 若当前为普通前台所有者且本次请求 `GFX_ACQUIRE_FLAG_COMPOSITOR`：进入提交段原位升级为合成器租约；
   - 若 `g_owner != NULL && g_owner != g_fallback && g_owner != cookie`：
     - 若 `g_owner_is_compositor` 为真 → 返回 **`-EACCES`**（明确区分「合成器独占拦截」与普通前景竞争）；
     - 否则 → 维持既有 **`-EBUSY`**（兼容存量测试）。
4. **提交段**（严格遵循既有锁序 `fb_control_lock` → `fb_transition_begin(false)` → `Pos.lock` → `display_state_lock`）：
   - 二次校验 `g_backend_failed` / `g_raw_writable_mmap_seen` / `expected_mode` / 几何（若 compositor）/ `g_owner` 冲突；
   - 切换所有者时调用 `fb_input_revoke_locked(EACCES)` 吊销旧所有者的物理输入租约；
   - 写入 `g_owner = cookie`、`g_owner_is_compositor = ((flags & GFX_ACQUIRE_FLAG_COMPOSITOR) != 0)`、`g_compositor_mode_seq = g_owner_is_compositor ? g_fb_state.generation : 0`、`g_owner_generation++`、`fb_update_console_ownership_locked()`。

#### 释放、故障与模式切换闭环

- **`fb_owner_release(cookie)`**：当 `g_owner == cookie` 时，在提交段清除 `g_owner_is_compositor = false`、`g_compositor_mode_seq = 0`，吊销输入租约，将 `g_owner` 恢复为 `g_fallback`（若存在）或 `NULL`（恢复内核 console），递增 `g_owner_generation`。
- **`fb_owner_detach(cookie)`**（`gfx_release_file()` 在 `file_t` 最终关闭、进程正常退出或 `SIGKILL` 回收 FD 时自动调用）：当 `g_owner == cookie` 时，原子清除 `g_owner_is_compositor = false`、`g_compositor_mode_seq = 0`，吊销输入租约，恢复 `g_owner = g_fallback`（或 `NULL`），递增 `g_owner_generation` 并刷新 console 所有权。
- **`fb_mark_failed()`**：在 `display_state_lock` 下同步清除 `g_owner_is_compositor = false`、`g_compositor_mode_seq = 0`，防止后端故障后残留无效租约标志。
- **`fb_commit_layout_locked()`**：若未来通过授权路径触发模式切换导致 `g_fb_state.generation` 推进，清除 `g_owner_is_compositor = false`、`g_compositor_mode_seq = 0`。
- **`fb_owner_get_state(cookie, out)`**：若 `g_owner == cookie && g_owner_is_compositor`，额外置位 `GFX_DISPLAY_STATE_COMPOSITOR`。
- **`fb_owner_register_fallback(cookie, expected_mode)`**：当 `g_owner_is_compositor` 为真时返回 `-EACCES`，防止合成器运行期间恶意进程抢注空置 fallback 槽位。
- **`fb_owner_replace_fallback(old_cookie, new_cookie, expected_mode)`**：当 `g_owner_is_compositor` 为真时返回 `-EACCES`；同时在任意状态下均拒绝 `new_cookie == g_owner`（返回 `-EINVAL`），从不变量上保证 `g_fallback != g_owner`。
- **`fb_set_mode(req)`**：在 `fb_control_lock()` 内检查 `fb_is_compositor_active()`，若合成器租约激活则直接返回 **`-EACCES`**。

### 2.3 旁路拦截矩阵（`/dev/fb` 与 `/dev/gfx0`）

| 路径 | 合成器租约未激活（存量兼容态） | 合成器租约激活期间（`fb_is_compositor_active()`） |
|---|---|---|
| `fb_mmap(PROT_WRITE)` | `!fb_is_raw_writable_allowed()` → `-EPERM`；有 owner/fallback → `-EBUSY` | `!fb_is_raw_writable_allowed()` → `-EPERM`；否则 → **`-EACCES`** |
| `fb_mmap(PROT_READ)` | 允许（兼容现有 `test_fb_writers` / `fb_pixel_test`） | 拒绝，返回 **`-EACCES`**（防止跨进程抓屏旁路） |
| `fb_ioctl(FBIOSURRENDER)` | 允许（兼容 `test_resolution` / `fb_pixel_test` / `test_fb_resolution_ioctl`） | 在 `fb_control_lock()` 下检查，拒绝返回 **`-EACCES`** |
| `fb_ioctl(FBIOSET_MODE)` | 允许（既有模式切换语义） | 在 `fb_control_lock()` 下检查，拒绝返回 **`-EACCES`** |
| `gfx_ioctl(GFX_CREATE_VIEW)` | 允许（最多 16 槽位） | `fb_snapshot_read(&snap)` 原子采样 `snap.compositor_active` 为真时，拒绝返回 **`-EACCES`** |
| `gfx_ioctl(GFX_ACQUIRE)` / `GFX_ACQUIRE_EX` | 既有语义（冲突返回 `-EBUSY`） | 非持有者返回 **`-EACCES`**；持有者幂等返回 `0` |
| `gfx_ioctl(GFX_REGISTER_FALLBACK)` / `GFX_REPLACE_FALLBACK` | 既有语义（并禁止 `new_cookie == g_owner`） | 拒绝返回 **`-EACCES`** |
| `gfx_ioctl(GFX_PRESENT*)` / `GFX_BIND_INPUT` | 非 `g_owner` 返回 `-EACCES` | 维持非 `g_owner` 返回 `-EACCES`（既有防御） |

---

## 3. 二进制窗口协议（`wm_proto` v1）

协议头位于 `libwm/include/wm/wm_proto.h`（纯 C11、仅依赖 `<stdint.h>` 与 `<stddef.h>`，客户端 `libwm` 与未来 `GUI-5c` 服务端 `user/wm` 共用同一头文件，零重复定义）。

### 3.1 传输层与端点约定

- **传输**：命名 `AF_UNIX` `SOCK_STREAM`（GUI-5a）。
- **默认套接字路径**：`#define WM_DEFAULT_SOCKET_PATH "/tmp/wm.sock"`（客户端优先读取环境变量 `WM_SOCKET`，未设置时回退到 `WM_DEFAULT_SOCKET_PATH`）。
- **凭证鉴别**：服务端在 `accept()` 后通过 `getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len)` 获取可信 `pid/uid/gid`，不信任客户端自报 PID。
- **字节序与对齐**：本机小端（`x86_64` 与 `aarch64` 均为小端），所有结构体定宽、无隐式填充空洞，全部带 `_Static_assert(sizeof(...) == ...)`。

### 3.2 通用帧头（Wire Framing）

```c
#define WM_PROTO_MAGIC       0x4D573130u  /* "01WM" little-endian */
#define WM_PROTO_VERSION     1u
#define WM_MAX_PAYLOAD_BYTES 4096u        /* 单帧负载上限，防 OOM/恶意大包 */
#define WM_MAX_DAMAGE_RECTS  64u          /* 与 GUI_DIRTY_MAX / GFX_PRESENT_RECTS_MAX 对齐 */
#define WM_TITLE_MAX         64u          /* 含 NUL 终止符 */
#define WM_SHM_NAME_MAX      64u          /* 含 NUL 终止符，仅短名（不含 '/'） */
#define WM_MAX_SURFACE_DIM   8192u        /* 宽/高单边硬上限，防 stride*h 溢出 */
#define WM_MAX_SHM_BYTES     (64u * 1024u * 1024u) /* 单缓冲最大 64 MiB */

typedef struct {
    uint32_t magic;       /* 必须为 WM_PROTO_MAGIC */
    uint16_t version;     /* 必须为 WM_PROTO_VERSION */
    uint16_t type;        /* wm_msg_type_t */
    uint32_t length;      /* 后续负载字节数（0..WM_MAX_PAYLOAD_BYTES） */
    uint32_t object_id;   /* 0 = display/连接级；非 0 = surface_id */
} wm_msg_hdr_t;           /* 16 bytes */

_Static_assert(sizeof(wm_msg_hdr_t) == 16, "wm_msg_hdr_t ABI");
```

### 3.3 消息类型表

客户端 → 服务端请求（`0x0001..0x00FF`）：

| 常量 | 值 | `object_id` | 负载结构 | 说明 |
|---|---|---|---|---|
| `WM_REQ_HELLO` | `0x0001` | `0` | `wm_req_hello_t` (16 B) | 握手：协议版本、能力掩码、保留字段 |
| `WM_REQ_CREATE_SURFACE` | `0x0002` | `0` | `wm_req_create_surface_t` (88 B) | 分配新窗口 surface（初始宽/高、flags、标题、非零 `surface_id`） |
| `WM_REQ_DESTROY_SURFACE` | `0x0003` | `surface_id` | 无（`length == 0`） | 销毁 surface 并释放其缓冲与抓取状态 |
| `WM_REQ_SET_TITLE` | `0x0004` | `surface_id` | `wm_req_set_title_t` (64 B) | 更新窗口标题（NUL 结尾 UTF-8/ASCII） |
| `WM_REQ_ATTACH_SHM` | `0x0005` | `surface_id` | `wm_req_attach_shm_t` (96 B) | 将 shm 短名绑定到槽位 `buffer_id`（`0` 或 `1`）及单调 `buffer_gen` |
| `WM_REQ_DAMAGE` | `0x0006` | `surface_id` | `wm_req_damage_t` + `wm_rect_t[count]` | 追加 surface 局部脏矩形（`1..WM_MAX_DAMAGE_RECTS`，`hdr.length == 8 + count * 16`） |
| `WM_REQ_COMMIT` | `0x0007` | `surface_id` | `wm_req_commit_t` (12 B) | 原子提交指定 `(buffer_id, buffer_gen)` 与此前累积的 damage + ack |
| `WM_REQ_ACK_CONFIGURE` | `0x0008` | `surface_id` | `wm_req_ack_configure_t` (8 B) | 确认收到指定 `serial` 的 `WM_EVT_CONFIGURE` |
| `WM_REQ_REQUEST_GRAB` | `0x0009` | `surface_id` | `wm_req_grab_t` (8 B) | 请求/释放指针或键盘抓取（供菜单/拖拽/全屏交互） |
| `WM_REQ_PING` | `0x000A` | `0` | `wm_req_ping_t` (8 B) | 活性探测 / 同步栅栏（带 `serial`） |

服务端 → 客户端事件（`0x0100..0x01FF`）：

| 常量 | 值 | `object_id` | 负载结构 | 说明 |
|---|---|---|---|---|
| `WM_EVT_WELCOME` | `0x0100` | `0` | `wm_evt_welcome_t` (24 B) | 握手确认：协商版本、能力掩码、屏幕宽/高、像素格式 |
| `WM_EVT_ERROR` | `0x0101` | `0` 或 `surface_id` | `wm_evt_error_t` (16 B) | 协议/参数错误码（`wm_err_t`）+ 出错请求类型 + 保留字段 |
| `WM_EVT_CONFIGURE` | `0x0102` | `surface_id` | `wm_evt_configure_t` (24 B) | 下发建议/强制几何 `width, height`、`state_flags` 与单调 `serial` |
| `WM_EVT_BUFFER_RELEASE` | `0x0103` | `surface_id` | `wm_evt_buffer_release_t` (8 B) | 通知 `(buffer_id, buffer_gen)` 已被服务端合成完成，客户端可安全复写 |
| `WM_EVT_KEY` | `0x0104` | `surface_id` | `wm_evt_key_t` (16 B) | 键盘事件（对齐 `gui_key_event_t`：`physical_key`, `modifiers`, `codepoint`, `action`） |
| `WM_EVT_POINTER` | `0x0105` | `surface_id` | `wm_evt_pointer_t` (24 B) | 指针事件（`kind`: enter/leave/motion/button/wheel，surface 局部绝对 `x, y`, `buttons`, `changed_buttons`, `wheel`） |
| `WM_EVT_FOCUS` | `0x0106` | `surface_id` | `wm_evt_focus_t` (8 B) | 窗口获得/失去键盘焦点（`focused`: 0/1） |
| `WM_EVT_GRAB_STATE` | `0x0107` | `surface_id` | `wm_evt_grab_state_t` (8 B) | 抓取授权/取消通知（`grab_mask`, `active`） |
| `WM_EVT_CLOSE` | `0x0108` | `surface_id` | 无（`length == 0`） | 服务端（如标题栏关闭按钮）请求关闭窗口 |
| `WM_EVT_PONG` | `0x0109` | `0` | `wm_evt_pong_t` (8 B) | 回复 `WM_REQ_PING` 的 `serial` |

### 3.4 完整负载定义与位标志（全部定宽小端 + `_Static_assert`）

- `WM_FORMAT_XRGB8888 = 0u`
- `WM_STATE_ACTIVATED = 1u << 0`, `WM_STATE_RESIZING = 1u << 1`, `WM_STATE_MAXIMIZED = 1u << 2`
- `WM_SURFACE_FLAG_RESIZABLE = 1u << 0`, `WM_SURFACE_FLAG_DECORATED = 1u << 1`
- `WM_GRAB_POINTER = 1u << 0`, `WM_GRAB_KEYBOARD = 1u << 1`
- `wm_pointer_kind_t`: `ENTER=0, LEAVE=1, MOTION=2, BUTTON=3, WHEEL=4`
- `wm_key_action_t`: `DOWN=0, UP=1, REPEAT=2`
- `wm_err_t`: `OK=0, PROTOCOL=1, INVALID_OBJECT=2, INVALID_ARG=3, SHM_FAILED=4, NO_MEMORY=5, PERMISSION=6`

全量负载结构体布局：
- `wm_rect_t` (16 B)：`uint32_t x, y, w, h;`
- `wm_req_hello_t` (16 B)：`uint32_t client_version, capabilities, reserved0, reserved1;`
- `wm_evt_welcome_t` (24 B)：`uint32_t server_version, capabilities, screen_width, screen_height, format, reserved;`
- `wm_evt_error_t` (16 B)：`uint32_t code, req_type, detail, reserved;`
- `wm_req_create_surface_t` (88 B)：`uint32_t surface_id, width, height, flags, reserved0, reserved1; char title[WM_TITLE_MAX];`
- `wm_req_set_title_t` (64 B)：`char title[WM_TITLE_MAX];`
- `wm_req_attach_shm_t` (96 B)：`uint32_t buffer_id, buffer_gen, width, height, stride, format, byte_size, reserved; char shm_name[WM_SHM_NAME_MAX];`
- `wm_req_damage_t` (8 B 变长头)：`uint32_t count, reserved;` 后紧跟 `count` 个 `wm_rect_t`
- `wm_req_commit_t` (12 B)：`uint32_t buffer_id, buffer_gen, flags;`
- `wm_req_ack_configure_t` (8 B)：`uint32_t serial, reserved;`
- `wm_req_grab_t` (8 B)：`uint32_t grab_mask, flags;`
- `wm_req_ping_t` (8 B)：`uint32_t serial, reserved;`
- `wm_evt_configure_t` (24 B)：`uint32_t serial, width, height, state_flags, reserved0, reserved1;`
- `wm_evt_buffer_release_t` (8 B)：`uint32_t buffer_id, buffer_gen;`
- `wm_evt_key_t` (16 B)：`uint16_t physical_key, modifiers; uint32_t codepoint; uint32_t action, reserved;`
- `wm_evt_pointer_t` (24 B)：`int32_t x, y; uint32_t kind; uint8_t buttons, changed_buttons; int8_t wheel; uint8_t reserved0; uint32_t serial, reserved1;`
- `wm_evt_focus_t` (8 B)：`uint32_t focused, reserved;`
- `wm_evt_grab_state_t` (8 B)：`uint32_t grab_mask, active;`
- `wm_evt_pong_t` (8 B)：`uint32_t serial, reserved;`

### 3.5 无 `SCM_RIGHTS` 下的 `shm_open` 双缓冲安全与服务端清理契约

1. **命名规范与 POSIX 路径包装**：
   - 协议线缆上的 `shm_name` 不含前导 `/`：`wm_<pid>_<surface_id>_<gen>_<slot>`（仅 `[A-Za-z0-9_.-]`，严禁 `/`、空串、`.`、`..`，长度 `< WM_SHM_NAME_MAX` 且 NUL 结尾）。
   - 客户端与服务端调用 `shm_open()` / `shm_unlink()` 时统一在栈上包装为 `"/<shm_name>"`（OS01 `libc/unistd/shm.c` 剥离前导 `/` 映射到 `/tmp/.shm_<name>`；Linux glibc 映射到 `/dev/shm/<name>`）。
   - 客户端以 `O_RDWR | O_CREAT | O_EXCL` + `0600` 创建，遇 `EEXIST` 递增 `gen` 最多重试 8 次；随后 `ftruncate` → `mmap(PROT_READ | PROT_WRITE, MAP_SHARED)` → `close(fd)` → 发送 `WM_REQ_ATTACH_SHM`。
2. **服务端校验与立即 `shm_unlink`**：
   - 校验 `wm_proto_validate_shm_name(shm_name, peer_pid)`（`peer_pid > 0` 来自 `SO_PEERCRED`）及 `wm_proto_validate_surface_dims()`；
   - `shm_open("/<shm_name>", O_RDONLY, 0)` → `fstat` 校验 `S_ISREG` 且 `st_size >= byte_size` → `mmap(PROT_READ, MAP_SHARED)` → `close(fd)`；
   - **只要 `shm_open` 成功，服务端无条件立即调用 `shm_unlink("/<shm_name>")`**（含 `fstat`/`mmap` 失败路径）；
   - 唯一客户端兜底：仅当发送 `WM_REQ_ATTACH_SHM` 前本地出错时由客户端回滚 `shm_unlink`。

### 3.6 双缓冲与 `configure` / `ack_configure` 状态机（防 ABA）

- 每个 surface 维护 2 个缓冲槽 `slot 0/1` 与单调递增 `next_buffer_gen`（跳过 `0`）。
- 提交携带 `(buffer_id, buffer_gen)` 并置 `busy = true`；收到 `WM_EVT_BUFFER_RELEASE(buffer_id, buffer_gen)` 时仅当 `slot[buffer_id].gen == ev.buffer_gen` 才清 `busy = false`，过期代际 release 直接忽略。
- 两槽均 `busy` 时 `wm_surface_acquire_buffer()` 返回 `-1`、`errno = EAGAIN`。
- Resize 时分配新尺寸双槽（新 `buffer_gen`）→ `ATTACH_SHM` → 重绘 → `ACK_CONFIGURE(serial)` → `DAMAGE` + `COMMIT`，旧映射 `munmap`。

---

## 4. `libwm` 客户端库设计（零控件依赖）

### 4.1 目录结构与构建/Sysroot 接入

- `libwm/{Makefile, include/wm/{wm_proto.h, wm.h}, internal/wm_internal.h, src/{wm_proto.c, wm_client.c, wm_surface.c}}`
- 产出 `libwm.a` 与 `libwm.so`（SONAME `/lib/libwm.so`，仅链接 `libc.so`，零 `libgfx`/`libgui` 依赖）。
- `mk/components/sysroot.mk`：`SYSROOT_STAGES` 加入 `libwm`；新增 `libwm-install.stamp`（依赖 `libc-install.stamp`）；`gui-install.stamp` 增加 `libwm-install.stamp` 前置与 `libwm-install.stamp.receipt` 到 `in_key`。
- `mk/profiles/{x86_64,aarch64}-clang.mk`：新增 `LIBWM_BUILD_DIR := $(BUILD_DIR)/libwm`，`aarch64-clang.mk` 的 `SYSROOT_STAGES` 加入 `libwm`。
- `libgui/Makefile`：新增 `-I$(STAGING_DIR)/libwm/usr/include` 与 `$(STAGING_DIR)/libwm/usr/lib/libwm.so`。
- `user/Makefile`（`INTERP_RUNTIME_ELF`、`USER_SHARED_LIBS`）、`mk/components/user.mk`（`USER_INTERP_RUNTIME`）、`config/rootfs.mk`（`/lib/libwm.so`）、`user/{desktop,doom,test_gui_fault,test_gui_input,test_lvgl}/app.mk`（`-lgui -lwm -lgfx`）及 `qemutests/gui_build_audit.py`（`audit_link_probe` 补充 `-lwm`，`audit_decoder_only_link` 维持零 `libwm.a` 成员）同步接入。

### 4.2 公共 C API 与编解码纯函数

- `wm.h` 提供连接（`wm_connect`/`wm_disconnect`/`wm_client_get_fd`/`wm_client_is_connected`/`wm_client_has_pending_tx`/`wm_client_get_screen_info`/`wm_client_flush`/`wm_client_dispatch`/`wm_client_roundtrip`）与 surface（`wm_surface_create`/`destroy`/`get_id`/`get_width`/`get_height`/`set_title`/`ack_configure`/`resize`/`acquire_buffer`/`damage`/`commit`/`request_grab`）。
- `wm_proto.c` 导出纯函数 `wm_proto_encode_frame`、`wm_proto_try_decode_frame`、`wm_proto_validate_shm_name`、`wm_proto_validate_surface_dims` 供客户端与未来 `user/wm` 共用。

---

## 5. `libgui` 窗口化后端集成（`GUI_MODE_WINDOWED`）

### 5.1 公共头增量与 ABI 兼容规则

- `gui_platform.h`：追加 `GUI_MODE_WINDOWED = 2`、`GUI_STATUS_CLOSED = 4`（及 `gui_platform_status_reason()` 对应文案），`gui_config_t` 尾部追加 `window_title`、`wm_socket_path`、`window_flags`（`mode != GUI_MODE_WINDOWED` 时**绝不读取或校验**）。
- `gui_input.h`：追加 `GUI_INPUT_WINDOWED = 2`。

### 5.2 渲染、双缓冲一致性与 Resize

- `GUI_MODE_WINDOWED` 使用持久化 `shadow_canvas`（不分配 `draw_buf`，`renderer_name = "os01-wm"`），与 `GUI_MODE_OFFSCREEN` 共用线性像素写入路径，保证 `EAGAIN` 不丢脏区。
- 维护每槽同步标志 `wm_slot_full_sync[2]`（初始及 resize 后置 `true`）、`wm_last_committed_slot`（初始 `-1`）与上一帧脏区 `wm_prev_dirty[]` / `wm_prev_dirty_full`：
  - 当连续两帧复用同一槽位（`slot == wm_last_committed_slot`）时，将另一槽置 `wm_slot_full_sync[1 - slot] = true`，避免闲置槽漏掉多帧增量；
  - 提交时若 `wm_slot_full_sync[slot]` / `dirty_overflow` / `wm_prev_dirty_full` 为真则全帧拷贝 `shadow_canvas` → `back_pixels`，否则拷贝 `wm_prev_dirty ∪ dirty_rects` 并向服务端提交本次 `dirty_rects`。
- `WM_EVT_CONFIGURE` 仅在回调中锁存，在 `gui_platform_step()` 顶部统一完成 `shadow_canvas` 重建、`wm_surface_resize()`、`wm_surface_ack_configure()`、`platform->width/height` 与 `input->dispatch.width/height` 更新及全屏标脏。

### 5.3 输入与光标集成

- 抑制软件光标（`cursor_shown = false`），杜绝双光标。
- `gui_input_item_t` 增加绝对坐标字段，`input_dispatch.c` 新增 `gui_input_dispatch_pointer_abs()`（直接夹紧绝对坐标，`WM_POINTER_LEAVE` 清除 `hovered_widget_id`）。
- `gui_input_has_mouse()` 在 `GUI_INPUT_WINDOWED` 下返回 `true`；`gui_input_get_pollfds()` 返回 `wm_client` fd（含按需 `POLLOUT`）；`gui_input_dispatch()` 接受 `wm` fd，通过 FIFO 入队事件、失焦取消按键，并将 `WM_EVT_CLOSE`/`POLLHUP`/`EPIPE` 收敛至 `GUI_STATUS_CLOSED`。

---

## 6. 独立验收标准

1. **内核越权拒绝与崩溃回退宿主测试**：覆盖 `GFX_ACQUIRE_EX(COMPOSITOR)` 全屏/保留位/`fallback`/`-ESTALE` 校验、租约期 `fb_mmap(PROT_READ)`/`FBIOSURRENDER`/`FBIOSET_MODE`/`GFX_CREATE_VIEW`/`GFX_ACQUIRE`/`GFX_REGISTER_FALLBACK`/`GFX_REPLACE_FALLBACK` 全拒绝（`-EACCES`），以及 `GFX_RELEASE`、`fb_owner_detach`（模拟 `SIGKILL`）、`fb_mark_failed` 自动释放与回退恢复。
2. **`libwm` 宿主测试**：`test_wm_proto`（全量 ABI `_Static_assert`、拆包/粘包、畸形包、shm 名与溢出校验）+ `test_wm_client`（mock server 握手、双缓冲、服务端 `shm_unlink` 后二次 `shm_open` 返回 `ENOENT`、`EAGAIN` 背压、resize 跨代过期 `BUFFER_RELEASE` 忽略、configure/ack、输入/关闭与断连）。
3. **`libgui` windowed 宿主测试**：`test_gui_windowed`（持久化 `shadow_canvas` 无残影、无双光标、`EAGAIN` 保留脏区、resize 同步画布与输入边界、绝对坐标指针与 `LEAVE`、`WM_EVT_CLOSE` → `GUI_STATUS_CLOSED`）。
4. **双架构与静态门禁**：`x86_64-clang` 与 `aarch64-clang` `lib` / `sysroot` / `kernel` / `user` 全绿，`check-test-catalog`、`check-scenarios`、`test-host`、`test-gui-host`、`test-libc-api-audit`、`test-static`（含 `gui-build-audit`）全绿。
