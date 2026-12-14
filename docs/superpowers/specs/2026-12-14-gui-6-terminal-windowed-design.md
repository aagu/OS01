# GUI-6 设计规格：`terminal` 窗口化（`libwm` Surface、焦点键盘路由、缩放 `SIGWINCH` 与生命周期隔离）

- **状态**：Approved（已通过独立 Subagent 三轮评审）
- **日期**：2026-12-14
- **归属**：Roadmap P3 `GUI-6`
- **基线依赖**：
  - `GUI-5a` 命名 `AF_UNIX` `SOCK_STREAM` + `SO_PEERCRED` ✅
  - `GUI-5b` `/dev/gfx0` 合成器独占租约、`/dev/fb` 旁路收紧、`wm_proto` v1、`libwm.a`/`libwm.so` ✅
  - `GUI-5c` 可信 Window Server + 合成器 `user/wm`（Z-order、SSD、移动/缩放、焦点、`WM_EVT_CLOSE`、`POLLHUP` 回收）✅
  - `memfd_create` + `F_SEAL_SHRINK` + `SCM_RIGHTS`（`WM_CAP_SHM_FD`）✅
  - PTY 多实例（`PTY_MAX = 8`，`TIOCGPTN` / `ptsname_r`）与 `TIOCSWINSZ` 触发前台进程组 `SIGWINCH`（`kernel/tty/pty.c:148-150`）✅
  - `terminal_core`（VT100 + CSI + `\e[?1049h/l` alt-screen + `term_core_resize()`）与嵌入式 PSF2 字体 ✅
- **目标架构**：`x86_64-clang` 与 `aarch64-clang` 双架构中立编译；QEMU E2E 覆盖 `x86_64` SMP=1/2（与 `SUITE=wm` / `SUITE=terminal-present` 基线一致）

---

## 1. 背景、目标与非目标

当前 `user/terminal`（`/bin/terminal`）仅支持**全屏回退模式**：直接打开 `/dev/tty`、`/dev/fb` 与 `/dev/gfx0`，构造单个全屏 `gfx` 视图并注册 `GFX_REGISTER_FALLBACK`；且硬编码打开 `/dev/pts0`，无法同时运行多个终端实例。在 `GUI-5c` 合成器 `user/wm` 接管屏幕后，用户需要可以在窗口系统中并存、可聚焦、可缩放、可关闭的多实例终端窗口，同时不破坏系统启动时的全屏回退控制台（`/etc/inittab` 的 `tty1:respawn:/bin/terminal`）。

### 1.1 明确目标

1. **双模式并存与零回归**：
   - **全屏回退模式（默认）**：无 `--windowed` / `--socket` 参数且未设置 `WM_SOCKET` 环境变量（或显式指定 `--fullscreen`）时，100% 保持现有 `/dev/tty` + `/dev/fb` + `/dev/gfx0` + `GFX_REGISTER_FALLBACK` + 分辨率切换恢复路径，确保 `test-qemu SUITE=terminal-present`、`test_resolution_switcher` 与 `inittab` 崩溃回退零回归。
   - **窗口化模式**：显式传入 `--windowed` 或 `--socket <path>`，或未传 `--fullscreen` 且环境变量 `WM_SOCKET` 非空时进入窗口化模式。窗口化模式下**绝不打开 `/dev/fb`、`/dev/gfx0`、`/dev/keyboard` 或 `/dev/tty`**，完全遵守 GUI-5b 图形旁路收紧契约。
2. **多实例 PTY 分配与严格会话隔离**：
   - 将硬编码 `open("/dev/pts0", O_RDWR)` 替换为 `ptsname_r(pty_fd, slave_path, sizeof(slave_path))`（注意 `libc/termios/pty.c` 返回 `0` 表示成功、正 `errno` 表示失败，调用方判断 `!= 0`），支持并发分配独立 `/dev/pts{N}`（最多 `PTY_MAX = 8`）。
   - **窗口化模式不在父进程打开 `slave_path`**（避免 `ptsN_open` 覆盖父进程 `ctty`）：父进程 `open("/dev/ptmx", O_RDWR)` → `ptsname_r()` → 设置初始 `TIOCSWINSZ` → 创建同步管道 `sync_pipe[2]` → `fork()`；子进程先调用 `setsid()`，再打开 `slave_path` 并调用 `ioctl(slave, TIOCSCTTY, 0)`（内核自动将 `pty->pgrp` 设为子进程独立进程组 `ash_pid`），写 1 字节状态回 `sync_pipe[1]` 并 `dup2(slave, 0/1/2)`，随后显式关闭所有 `fd >= 3`（上限 `64`，并守卫 `slave > 2`；不依赖内核在 `exec` 时执行 `FD_CLOEXEC`），恢复 `SIGINT`/`SIGTERM`/`SIGPIPE` 为 `SIG_DFL` 后 `exec`。父进程等待 `sync_pipe[0]` 收到子进程就绪后再进入事件循环，彻底消除 `getpgid` / `TIOCSPGRP` 竞态。
3. **窗口 Surface 渲染与双缓冲零陈旧保证**：
   - 复用 `term_core_t`（VT100/CSI/alt-screen/resize）与嵌入式 PSF2 字体（`terminal_font.psf`），通过独立的纯 CPU 离屏渲染与双缓冲同步模块 `terminal_wm_render.{h,c}` 将输出渲染到 `libwm` 窗口 surface（`WM_FORMAT_XRGB8888`）。
   - 抽取零 `<gfx.h>` 依赖的公共值类型头 `terminal_types.h`（承载 `psf2_t`、`term_damage_rect_t`、`term_damage_t` 与 `TERM_DAMAGE_MAX_RECTS`），供 `terminal_render.h` 与 `terminal_wm_render.h` 共同包含。
   - 维护持久化离屏像素缓冲（`shadow`）及每个 `wm_buffer` 槽位（`slot 0` / `slot 1`）的独立脏矩形集合与 `buffer_gen` 追踪：双缓冲交替提交时绝不出现跨帧陈旧像素；支持局部脏矩形提交、`EAGAIN` 背压重试、像素滚屏、alt-screen 整帧清屏与重绘、以及右/下余量像素背景色填充。
4. **焦点感知键盘路由、非阻塞 PTY 写入与控制序列翻译**：
   - 仅消费来自 `user/wm` 的 `WM_EVT_KEY` 事件，并在客户端侧叠加 `focused` 守卫。
   - 新增纯逻辑、宿主可测的 `terminal_key.{h,c}`：将 `wm_evt_key_t` 准确翻译为终端字节流，覆盖可打印 ASCII、Enter/Backspace/Tab/Esc、方向键与导航键 VT100 转义序列、`Ctrl+<key>`（含 `Ctrl-C` → `0x03` + 向 PTY 前台进程组派发 `SIGINT`）以及 `Alt+<key>`（`ESC` 前缀）。
   - 鉴于内核 `pty_master_file_write()`（`kernel/fs/file.c:1385-1389`）走阻塞式 `pipe_write_internal()` 且忽略 `O_NONBLOCK`，客户端在 `terminal_wm` 中维护 4 KiB 非阻塞 PTY 发送环形缓冲（`pty_tx_buf`）：`on_key` 仅将字节入队，主 `poll()` 在 `pty_tx_len > 0` 时监听 `pty_fd` 的 `POLLOUT`，每次 `POLLOUT` 就绪仅保证内核管道至少有 1 字节空位且 `pipe_write_impl()` 不做短写返回，因此循环逐字节（单次 `write(pty_fd, &ch, 1)`）排空，每次写入前用 `poll(&pfd, 1, 0)` 复检 `POLLOUT`（每轮事件循环上限 256 字节），彻底保证永不阻塞事件循环。
5. **原子动态缩放、PTY `winsize` 同步与 `SIGWINCH`**：
   - 收到 `WM_EVT_CONFIGURE` 时立即回复 `wm_surface_ack_configure(surface, ev->serial)`。
   - 采用两阶段原子缩放事务：先预分配 `new_shadow`（不释放旧 `shadow`）→ 调用 `wm_surface_resize()`（`libwm` 自身已原子）→ 调用 `term_core_resize()`（检查返回值）；仅在三者全部成功后提交新 `shadow` 并释放旧 `shadow`。任一步骤失败均保持旧几何完整一致并回滚中间状态。
   - 尺寸变化后立即通过 `ioctl(pty_fd, TIOCSWINSZ, &ws)` 更新全部 4 个字段（`ws_row`, `ws_col`, `ws_xpixel`, `ws_ypixel`），触发内核向 PTY 前台进程组派发 `SIGWINCH`；若瞬时失败则置 `pending_winsize = true` 按 250 ms 重试。
6. **窗口关闭、断连与 Shell 存活契约**：
   - **`Ctrl-C`**：查询 `ioctl(pty_fd, TIOCGPGRP, &fg_pgrp)`；仅当 `fg_pgrp > 0 && fg_pgrp != getpgrp()` 时调用 `killpg(fg_pgrp, SIGINT)`，否则若 `ash_pid > 0` 回退 `kill(ash_pid, SIGINT)`，并入队 `0x03` 到 PTY 发送缓冲。中断前台命令的同时交互式 `ash` 存活。
   - **子 Shell 主动退出**：PTY master 读尽残留输出后遇 EOF，提交最后一帧（若仍连接），`waitpid` 回收子进程，销毁 `wm_surface`、断开 `wm_client` 并退出 `0`。
   - **窗口关闭（`WM_EVT_CLOSE`）或合成器断连（`on_disconnect`）或 `SIGINT`/`SIGTERM`**：先查询 `fg_pgrp`（带 `fg_pgrp != getpgrp()` 守卫），关闭 `pty_fd`（令子进程 stdin 收到 EOF），向子进程组发送 `SIGHUP`，有界等待退出（500 ms 后升级 `SIGTERM` 等待 200 ms，再升级 `SIGKILL` 并阻塞 `waitpid` 回收）；其他并存终端窗口的 Shell 完全隔离、持续存活。
7. **独立验收**：
   - 宿主单测 `test_terminal_wm`（纳入 `test-host` 与 `check-test-catalog`）。
   - QEMU E2E `qemutests/terminal_wm_e2e.py`（注册为 `SUITE=terminal-wm`，SMP=1 & SMP=2）。

### 1.2 非目标

- 不修改 `wm_proto` v1 线协议 ABI，也不修改内核 PTY / `user/wm` 核心合成语义。
- 不实现终端回滚历史（scrollback）、UTF-8 多字节字形、256 色/真彩色 SGR 或鼠标选区复制粘贴。
- 不修改 `terminal_render.c` / `terminal_display.c` 的全屏 `libgfx` 行为契约，不破坏现有 `test_terminal_core` / `test_terminal_render` / `test_terminal_display` 宿主测试。

---

## 2. 模块划分与边界

| 文件 | 归属层 | 职责 | 外部依赖 |
|---|---|---|---|
| `user/terminal/terminal_types.h` | 共享值类型头 | 定义 `PSF2_MAGIC`、`psf2_t`、`TERM_DAMAGE_MAX_RECTS`、`term_damage_rect_t`、`term_damage_t` | 仅 `<stdint.h>`, `<stdbool.h>`, `<stddef.h>`（零 `<gfx.h>` 依赖） |
| `user/terminal/terminal_key.h`, `terminal_key.c` | 纯逻辑层 | `wm_evt_key_t` → VT100/ASCII 字节流翻译 + `Ctrl-C` `SIGINT` 标记 + `focused` 守卫 | 仅 `<stdint.h>`, `<stddef.h>`, `<stdbool.h>`, `<wm/wm_proto.h>` |
| `user/terminal/terminal_wm_render.h`, `terminal_wm_render.c` | 纯渲染/缓冲层 | 持久化 `shadow` 离屏缓冲、PSF2 字形/光标（含 `term_wm_render_cursor_update`）/滚屏/清屏光栅化、每槽位（2 slots）独立 `term_damage_t` 合并与按需局部拷贝到 `wm_buffer_t`、两阶段缩放预分配/提交 | `<stdint.h>`, `<stdbool.h>`, `terminal_core.h`, `terminal_types.h`, `<wm/wm.h>`（仅值类型） |
| `user/terminal/terminal_wm.h`, `terminal_wm.c` | 窗口化运行层 | CLI 参数结构体、`libwm` 连接与回调、`poll()` 事件循环（`wm_fd` + `pty_fd` 双向读写）、4 KiB PTY 非阻塞发送环形缓冲、`commit_backpressure` 重试、原子缩放与 `TIOCSWINSZ` 重试、子进程 `setsid`/`TIOCSCTTY`/全 fd 清理/关闭回收、`--probe` 原子快照与 `--winch-probe` 辅助模式 | `<wm/wm.h>`, `terminal_core.h`, `terminal_key.h`, `terminal_wm_render.h`, POSIX `pty`/`poll`/`signal` |
| `user/terminal/terminal.c` | 统一入口 | **先解析 CLI 并分发 `--winch-probe`**（在 `signal(SIGINT, SIG_IGN)` 之前），再路由至 `terminal_wm_run()` 或既有全屏回退模式（全屏模式同步将硬编码 `/dev/pts0` 升级为 `ptsname_r`） | `terminal_wm.h` 及既有全屏依赖 |
| `user/terminal/terminal_render.h` | 既有全屏渲染头 | 改为 `#include "terminal_types.h"` 复用 `psf2_t` / `term_damage_t`，其余签名与实现零改动 | `<gfx.h>`, `terminal_core.h`, `terminal_types.h` |
| `user/terminal/app.mk` | 构建清单 | 将 `terminal_key.c`、`terminal_wm_render.c`、`terminal_wm.c` 加入 `APP_SOURCES`，`APP_LDLIBS := -lgfx -lwm` | `user/apps.mk` 自动发现 |

> **关键不变量**：`terminal_key.c` 与 `terminal_wm_render.c` 零 POSIX syscall、零 `<gfx.h>` 依赖，可直接编入 `hosttests` 宿主二进制确定性单测；`terminal_render.c` 与 `terminal_display.c` 行为完全不变。

---

## 3. CLI 参数与模式选择策略

### 3.1 参数列表

| 参数 / 环境变量 | 默认值 | 说明 |
|---|---|---|
| `--windowed` | 否 | 强制启用窗口化模式（连接 `user/wm`） |
| `--fullscreen` | 否 | 强制启用全屏回退模式（覆盖 `WM_SOCKET` 环境变量） |
| `--socket <path>` | `getenv("WM_SOCKET")` 或 `WM_DEFAULT_SOCKET_PATH`（`"/tmp/wm.sock"`） | 指定合成器 `AF_UNIX` 套接字路径；显式传入 `--socket` 时隐含启用窗口化模式 |
| `--width <px>` | `640` | 窗口化初始内容区宽度（8×16 字体下为 80 列）；钳位至 `[font->width, WM_MAX_SURFACE_DIM]` |
| `--height <px>` | `400` | 窗口化初始内容区高度（8×16 字体下为 25 行）；钳位至 `[font->height, WM_MAX_SURFACE_DIM]` |
| `--title <str>` | `"Terminal"` | 窗口 SSD 标题（截断至 `WM_TITLE_MAX - 1`） |
| `--exec <cmd>` | `NULL`（启动交互式 `ash`/`sh`） | 窗口化模式下以 `/bin/sh -c <cmd>` 启动子进程 |
| `--probe <path>` | `NULL` | 窗口化模式下原子写入 `key=value` 状态快照（`<path>.tmp` → `rename`） |
| `--winch-probe <path> [secs]` | `NULL` | 轻量前台 PTY 探针模式（默认 15 秒，上限 60 秒）：注册 `SIGWINCH` / `SIGINT` / `SIGTERM` 处理（在 `main()` 忽略 `SIGINT` 之前分发），记录初始与每次 `SIGWINCH` 后的 `TIOCGWINSZ` 四字段与信号计数到 `<path>`，收到终止信号或超时退出 |

### 3.2 模式判定顺序（在 `signal(SIGINT, SIG_IGN)` 之前执行）

1. 若传入 `--winch-probe`：直接执行前台 `SIGWINCH` 探针并返回。
2. 若显式传入 `--fullscreen`：进入全屏回退模式（随后执行原有 `signal(SIGINT, SIG_IGN)`）。
3. 否则若显式传入 `--windowed` 或 `--socket <path>`，或 `getenv("WM_SOCKET")` 非空：进入窗口化模式。
4. 否则：进入全屏回退模式（与现有 `/etc/inittab` 100% 兼容）。

> **失败策略**：窗口化模式下若 `wm_connect()` 或 `wm_surface_create()` 失败，向 `stderr` 打印错误并以非零码退出，**绝不**擅自回退抢占 `/dev/fb` 或 `/dev/tty`。

---

## 4. 键盘翻译与焦点隔离（`terminal_key`）

### 4.1 输入事件契约

`user/wm` 使用 `libgui` 的 `gui_ps2_feed()` 解码 PS/2 Set 1 扫描码并填充 `wm_evt_key_t`：
- `physical_key`：主键区为 `0x00..0x7F`，`E0` 扩展键为 `0x100 | code`。
- `modifiers`：与 `gui_modifier_t`（`libgui/include/gui/gui_input.h:50-58`）位序严格一致，在 `terminal_key.h` 定义镜像常量 `TERM_MOD_LSHIFT (1u<<0)` .. `TERM_MOD_CAPS (1u<<6)`。
- `codepoint`：仅当无 Ctrl/Alt 且为主键区可打印字符时非零；Ctrl/Alt 组合键或功能/导航/控制键时恒为 `0`。
- `action`：`WM_KEY_DOWN(0)`、`WM_KEY_UP(1)`、`WM_KEY_REPEAT(2)`（注：当前 `user/wm` 的 `gui_ps2_feed` 仅发射 `DOWN`/`UP`，处理 `WM_KEY_REPEAT` 属于前向兼容设计，宿主测试覆盖但 E2E 不依赖服务端 repeat）。

### 4.2 翻译规则与优先级

```c
typedef struct term_key_result {
    uint8_t bytes[16];
    size_t  len;
    bool    send_sigint;
} term_key_result_t;

void term_key_translate(const wm_evt_key_t *ev, bool focused, term_key_result_t *out);
```

按以下严格顺序判定：

1. **焦点与动作过滤**：若 `!ev || !focused` 或 `ev->action == WM_KEY_UP`，返回 `len = 0, send_sigint = false`。
2. **纯修饰键过滤**：`0x2A`（LShift）、`0x36`（RShift）、`0x1D`（LCtrl）、`0x11D`（RCtrl）、`0x38`（LAlt）、`0x138`（RAlt）、`0x3A`（Caps）返回 `len = 0`。
3. **固定控制键与 VT100 导航键**：
   - `0x1C`（Enter） / `0x11C`（KP Enter）→ `"\n"`（与 `kernel/driver/keyboard.c:96,114` 一致）
   - `0x0E`（Backspace）→ `"\b"`（`0x08`，与 `kernel/driver/keyboard.c:89` 一致）
   - `0x0F`（Tab）→ `"\t"`
   - `0x01`（Escape）→ `"\x1b"`
   - `0x148`（Up）→ `"\x1b[A"`、`0x150`（Down）→ `"\x1b[B"`、`0x14D`（Right）→ `"\x1b[C"`、`0x14B`（Left）→ `"\x1b[D"`
   - `0x147`（Home）→ `"\x1b[H"`、`0x14F`（End）→ `"\x1b[F"`
   - `0x153`（Delete）→ `"\x1b[3~"`（有意采用标准 VT100 删除键序列供 `ash` 行编辑使用，不同于 `keyboard.c:125` 的 `0x7f`）
   - `0x149`（PageUp）→ `"\x1b[5~"`、`0x151`（PageDown）→ `"\x1b[6~"`
   - `0x135`（KP `/`）→ `'/'`
4. **Ctrl 组合键**（`(ev->modifiers & (TERM_MOD_LCTRL | TERM_MOD_RCTRL)) != 0` 且 `(physical_key & 0x100) == 0`）：
   - 通过内置 Set 1 US 主键区映射表将 `physical_key` 还原为基准字符 `base`：
     - `'a'..'z'` → `base - 'a' + 1`（`Ctrl+C` (`0x2E`) → `0x03`，`Ctrl+D` (`0x20`) → `0x04`，`Ctrl+L` (`0x26`) → `0x0C`，`Ctrl+Z` (`0x2C`) → `0x1A`）
     - `'['` (`0x1A`) → `0x1B`，`'\\'` (`0x2B`) → `0x1C`，`']'` (`0x1B`) → `0x1D`，`'6'` (`0x07`) → `0x1E`，`'-'` (`0x0C`) 或 `'/'` (`0x35`) → `0x1F`，`'2'` (`0x03`) → 忽略（不发送 NUL，与 `keyboard.c:235` 一致）
   - 若产出字节为 `0x03`，设置 `out->send_sigint = true`。
5. **Alt 组合键**（`(ev->modifiers & (TERM_MOD_LALT | TERM_MOD_RALT)) != 0` 且无 Ctrl，`(physical_key & 0x100) == 0`）：
   - 按 `Shift`/`Caps` 查 US 主键区表得到可打印 ASCII `ch`；若有效则输出 2 字节 `{ 0x1B, ch }`。
6. **普通可打印字符**：
   - 若 `ev->codepoint >= 0x20u && ev->codepoint <= 0x7Eu`，输出 1 字节 `(uint8_t)ev->codepoint`。
   - 否则若 `ev->codepoint == 0` 且为小键盘非 E0 运算符（`0x37` `'*'`、`0x4A` `'-'`、`0x4E` `'+'`），输出对应 ASCII。
7. **其余未识别扫描码**：静默忽略（`len = 0`）。

### 4.3 `Ctrl-C` 信号投递与非阻塞 PTY 发送缓冲

- 当 `term_key_translate()` 返回 `send_sigint == true` 时：
  1. 查询 `ioctl(pty_fd, TIOCGPGRP, &fg_pgrp)`。
  2. 仅当 `fg_pgrp > 0 && fg_pgrp != getpgrp()` 时调用 `killpg(fg_pgrp, SIGINT)`；否则若 `ash_pid > 0` 回退调用 `kill(ash_pid, SIGINT)`（绝不误杀父进程组）。
- 所有翻译产出的字节（含 `Ctrl-C` 的 `0x03`）统一写入 4 KiB 环形发送缓冲 `pty_tx_buf`（缓冲满时丢弃新字节并计警告，绝不在 `on_key` 回调内阻塞 `write()`）；主循环在 `pty_fd` `POLLOUT` 就绪时逐字节排空（每次 `write(pty_fd, &ch, 1)` 前用 `poll(&pfd, 1, 0)` 复检 `POLLOUT`，单轮最多 256 字节），因 `terminal_wm` 是 `master_to_slave` 的唯一写者，`POLLOUT` 保证单字节写入在单次加锁路径内完成、绝不进入 `schedule()`。

---

## 5. 双缓冲 Surface 渲染与脏区同步（`terminal_wm_render`）

### 5.1 数据结构

```c
#define TERM_WM_SLOTS 2u

typedef struct term_wm_render {
    uint32_t      *shadow;           /* width * height 个 XRGB8888 像素 */
    uint32_t       width;
    uint32_t       height;
    const psf2_t  *font;
    term_core_t   *core;
    uint32_t       fg;
    uint32_t       bg;
    uint32_t       unfocused_cursor_fg;
    bool           focused;
    int            last_cursor_col;
    int            last_cursor_row;
    bool           last_cursor_visible;
    bool           last_cursor_focused;
    bool           last_alt_active;
    term_damage_t  slot_damage[TERM_WM_SLOTS];
    uint32_t       slot_gen[TERM_WM_SLOTS];
} term_wm_render_t;
```

### 5.2 核心接口与不变量

1. **初始化（`term_wm_render_init`）**：
   - 校验 `width >= font->width`、`height >= font->height`、`(uint64_t)width * height * 4 <= WM_MAX_SHM_BYTES`。
   - 分配 `shadow` 并整屏填充 `bg`（含右/下余量区），置 `slot_damage[0..1].full = true`、`slot_gen[0..1] = 0`、`last_cursor_row = -1`、`last_cursor_col = -1`、`last_cursor_visible = false`、`last_cursor_focused = false`、`last_alt_active = core->alt_active`。
2. **两阶段原子缩放辅助（`term_wm_render_alloc_shadow` + `term_wm_render_commit_shadow`）**：
   - `uint32_t *term_wm_render_alloc_shadow(uint32_t width, uint32_t height, const psf2_t *font, uint32_t bg)`：仅校验尺寸并分配、用 `bg` 填充新 `shadow`，不触碰既有 `r` 状态。
   - `void term_wm_render_commit_shadow(term_wm_render_t *r, uint32_t *new_shadow, uint32_t new_w, uint32_t new_h)`：释放旧 `r->shadow`、切换为 `new_shadow` 与 `(new_w, new_h)`、重置 `slot_damage[0..1].full = true`、`slot_gen[0..1] = 0`、`last_cursor_row = -1`、`last_cursor_col = -1`、`last_cursor_visible = false`、`last_alt_active = r->core->alt_active`。
   - 同时保留便捷封装 `term_wm_render_resize(r, w, h)` 供单测与无需外部事务的场景使用（内部调用上述两步）。
3. **聚焦状态与光标差异检测（`term_wm_render_set_focused` + `term_wm_render_cursor_update`）**：
   - `term_wm_render_set_focused(r, focused)`：仅更新 `r->focused = focused;`（不直接操作 `core->dirty`）。
   - `bool term_wm_render_cursor_update(term_wm_render_t *r)`：检查 `core` 与 `core->dirty` 非空且 `rows > 0 && cols > 0`；比较 `(core->col, core->row, core->cursor_visible, r->focused)` 与 `(r->last_cursor_col, r->last_cursor_row, r->last_cursor_visible, r->last_cursor_focused)`：
     - 若任一项变化：对界内的旧光标单元格 `(last_cursor_row, last_cursor_col)` 与新光标单元格 `(core->row, core->col)` 标脏，并返回 `true`；否则返回 `false`。
4. **增量光栅化到 `shadow`（`term_wm_render_flush`）**：
   - 函数入口先调用 `term_wm_render_cursor_update(r)`，确保光标移动、显隐切换或焦点变化必然擦除旧下划线并重绘新下划线。
   - **Alt-screen 切换检测**：若 `core->alt_active != r->last_alt_active`，整屏填充 `shadow` 为 `bg`，两槽位 `slot_damage` 置 `full = true`，清零 `core->scroll_lines_pending`，更新 `r->last_alt_active`，重置 `last_cursor_row = -1`、`last_cursor_visible = false`，并调用 `term_core_mark_all_dirty(core)`。
   - **像素滚屏**：若 `core->scroll_lines_pending > 0`，上移 `shadow` 像素并填充底部空行为 `bg`（若 `k >= core->rows` 则整屏清空并标脏），两槽位 `slot_damage` 置 `full = true`，将随滚屏上移的旧光标残留单元格标脏并重置 `last_cursor_row = -1`、`last_cursor_visible = false`。
   - **脏单元格绘制**：逐行扫描 `[min_col..max_col]` 合并像素跨度，并入 `slot_damage[0]` 与 `slot_damage[1]`（各槽位独立按 `TERM_DAMAGE_MAX_RECTS = 64` 退化为 `full = true`），随后展开 PSF2 位图写入 `shadow`（严格裁剪至 `width × height`）并清除 `core` 脏位。
   - **光标绘制**：若 `core->cursor_visible` 且光标在界内，在光标单元格最底像素行绘制 1 px 下划线（聚焦用 `fg = 0x00FFFFFF`，失焦用 `unfocused_cursor_fg = 0x00808080`），并将该 `font->width × 1` 跨度并入两槽位 `slot_damage`。
   - **末尾记录快照**：更新 `r->last_cursor_col = core->col`、`r->last_cursor_row = core->row`、`r->last_cursor_visible = core->cursor_visible`、`r->last_cursor_focused = r->focused`。
5. **拷贝到 `wm_buffer_t` 并按槽位确认（`term_wm_render_copy_to_buffer` / `term_wm_render_ack_slot`）**：
   - 校验 `buf->buffer_id < TERM_WM_SLOTS`、`buf->width == r->width`、`buf->height == r->height`、`buf->stride >= r->width * 4u`。
   - 若 `buf->buffer_gen != r->slot_gen[slot]`：置 `slot_damage[slot].full = true` 并更新 `r->slot_gen[slot] = buf->buffer_gen`。
   - 若 `slot_damage[slot].full`：逐行 `memcpy` 整幅 `shadow` 到 `buf->pixels`，输出单个 damage 矩形 `{0, 0, width, height}`。
   - 否则若 `slot_damage[slot].count > 0`：对每个矩形逐行 `memcpy` 到 `buf->pixels`，输出对应 `wm_rect_t` 数组（上限 `WM_MAX_DAMAGE_RECTS = 64`）。
   - 否则返回 `0`（无脏区）。
   - **仅在 `wm_surface_commit()` 成功后**调用 `term_wm_render_ack_slot(r, slot)` 清空该槽位 `slot_damage[slot]`；若 `wm_surface_acquire_buffer()` 返回 `EAGAIN` 或 `commit` 失败，保留 `slot_damage` 供下次重试。

---

## 6. 窗口事件循环、原子缩放 `SIGWINCH` 与生命周期（`terminal_wm`）

### 6.1 初始化与无竞态子进程启动序列

1. 校验嵌入式 PSF2 字体（`term_font_validate()`）。
2. 连接窗口服务器：`wm_connect(sock_path, &cbs, &app)`。
3. 创建窗口表面：`wm_surface_create(client, init_w, init_h, WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE, title)`。
4. 计算初始终端行列：`cols = init_w / font->width`，`rows = init_h / font->height`（至少 `1×1`）。
5. 初始化 `term_core_init(&core, rows, cols)` 与 `term_wm_render_init(&render, init_w, init_h, font, &core, fg, bg)`。
6. 分配 PTY 主端并设置初始尺寸：
   - `pty_fd = open("/dev/ptmx", O_RDWR)`
   - `ptsname_r(pty_fd, slave_path, sizeof(slave_path)) != 0` → 失败清理退出
   - `ioctl(pty_fd, TIOCSWINSZ, &init_ws)`（`ws_row=rows, ws_col=cols, ws_xpixel=init_w, ws_ypixel=init_h`）
   - 创建就绪同步管道 `int sync_pipe[2]; pipe(sync_pipe);`
7. `fork()` 启动子进程：
   - **子进程**：
     1. `close(sync_pipe[0]);`
     2. `setsid();`（创建新会话与进程组 `pgrp == ash_pid`）
     3. `int slave = open(slave_path, O_RDWR);`（仅在子进程内打开，绝不污染父进程 `ctty`）
     4. 若 `slave < 0`：向 `sync_pipe[1]` 写 1 字节错误码 `'E'` 后 `_exit(127)`。
     5. `ioctl(slave, TIOCSCTTY, 0);`（将 `pty->pgrp` 原子设置为 `ash_pid`）
     6. `dup2(slave, 0); dup2(slave, 1); dup2(slave, 2);`
     7. 向 `sync_pipe[1]` 写 1 字节 `'O'` 表示就绪，随后关闭所有 `fd >= 3`（循环 `for (int fd = 3; fd < 64; ++fd) close(fd);`，自动涵盖 `slave > 2`、`pty_fd`、`wm_fd`、`sync_pipe[1]` 与任何额外继承 fd）。
     8. 恢复 `SIGINT`、`SIGTERM`、`SIGPIPE` 为 `SIG_DFL`，`exec` `ash`/`sh`（或 `--exec` 的 `/bin/sh -c <cmd>`）。
   - **父进程**：
     1. `close(sync_pipe[1]);`
     2. 阻塞读取 `sync_pipe[0]` 1 字节（收到 `'O'` 说明子进程已完成 `setsid` + `open(slave)` + `TIOCSCTTY`；若收到 `'E'` 或 EOF 说明子进程初始化失败，回收后退出），随后 `close(sync_pipe[0])`。
     3. 为 `pty_fd` 设置 `O_NONBLOCK`（用于非阻塞读排空；写路径由 `POLLOUT` + `pty_tx_buf` 保护）。
8. 提交首帧（让 `user/wm` 将窗口 `mapped = true` 并置顶聚焦）+ `wm_client_flush()`，写入初始 `--probe` 快照。

### 6.2 `poll()` 事件循环与背压重试

单线程 `poll()` 监听两个 fd：
- `fds[0]`：`wm_fd`，关注 `POLLIN | (wm_client_has_pending_tx(client) ? POLLOUT : 0)`
- `fds[1]`：`pty_fd`，关注 `POLLIN | (pty_tx_len > 0 ? POLLOUT : 0)`

客户端状态额外维护：
- `bool dirty_pending`：有新的 PTY 输出或光标/聚焦/缩放变更尚未成功提交。
- `bool commit_backpressure`：上次 `wm_surface_acquire_buffer()` 返回 `-1` 且 `errno == EAGAIN`（双缓冲槽位均被合成器占用）；因 `libwm` 内部消费 `WM_EVT_BUFFER_RELEASE` 无外部回调，每次 `wm_fd` 收到 `POLLIN` 并执行 `wm_client_dispatch()` 后（或帧间隔到期时），若 `commit_backpressure` 为 `true` 即立刻重试 `acquire + commit`，成功提交后清零 `commit_backpressure`。
- `bool immediate_present`：首帧或完成缩放后置 `true`，绕过 33 ms 帧率节流立即提交。

超时计算：
- 若 `(dirty_pending || commit_backpressure)`:
  - 若 `immediate_present`：`timeout = 0`
  - 否则按 `FRAME_INTERVAL_MS (33 ms) - elapsed` 计算 `0..33 ms`
- 若 `pending_winsize`：钳位至 `<= 250 ms`
- 否则：`250 ms`

每轮迭代顺序：
1. 若 `wm_fd` 就绪：
   - `POLLIN | POLLERR | POLLHUP` → `wm_client_dispatch(client)`（处理 `configure`/`key`/`focus`/`close`/`disconnect` 以及内部 `BUFFER_RELEASE`）。
   - `POLLOUT` → `wm_client_flush(client)`。
2. 若 `pty_fd` `POLLOUT` 就绪且 `pty_tx_len > 0`：
   - 在单轮最多 256 字节预算内逐字节排空 `pty_tx_buf`：首字节已由外层 `POLLOUT` 保证非阻塞，后续每字节写入前以 `poll(&pfd, 1, 0)` 复检 `POLLOUT`（若未就绪则立即停手，等待下一轮 `poll`）；每次调用 `write(pty_fd, &ch, 1)`，遇 `EINTR` 重试，遇 `EPIPE`/`EIO` 标记 `shell_exited = true`。
3. 若 `pty_fd` `POLLIN` 或 `POLLHUP` 就绪：
   - 批量非阻塞排空（每帧最多 `32 × 2048 B = 64 KiB`），逐字节喂入 `term_core_input(&core, byte)`。
   - 若读到 `EOF`（`n == 0`）或 `POLLHUP` 且无更多可读字节：标记 `shell_exited = true`。
4. 检查光标变更：`if (term_wm_render_cursor_update(&render)) dirty_pending = true;`
5. 若 `pending_winsize` 且达到重试时间：执行 `ioctl(pty_fd, TIOCSWINSZ, &ws)`，成功则清除 `pending_winsize`。
6. 帧提交（当 `dirty_pending || commit_backpressure` 且满足 `immediate_present || elapsed >= FRAME_INTERVAL_MS`）：
   - 先调用 `term_wm_render_flush(&render)`（幂等：无新脏单元格时不重复光栅化，保留既有 `slot_damage`）。
   - 调用 `wm_surface_acquire_buffer(surface, &buf)`：
     - 成功：调用 `term_wm_render_copy_to_buffer(&render, &buf, rects, &rect_count)`；若 `rect_count > 0` 则依次 `wm_surface_damage()`、`wm_surface_commit()`、`term_wm_render_ack_slot()`，更新 `last_present_ms`，清除 `dirty_pending = false`、`commit_backpressure = false`、`immediate_present = false`。若 `rect_count == 0`（无脏区），仍需避免持有已获取缓冲或仅在有脏区时 acquire（优化：在调用 `wm_surface_acquire_buffer` 前先检查 `term_wm_render_has_damage(&render)`！若两槽位均无脏区则直接清零 `dirty_pending` 跳过 acquire）。
     - 失败且 `errno == EAGAIN`：置 `commit_backpressure = true`（保留 `slot_damage`，下次 `wm_fd` 读事件或帧间隔重试）。
   - 若 `wm_client_has_pending_tx(client)`，调用 `wm_client_flush(client)`。
7. 若 `probe_dirty`：原子更新 `--probe` 快照。

### 6.3 原子缩放事务（`on_configure`）

当 `user/wm` 下发 `WM_EVT_CONFIGURE(serial, width, height, state_flags)`：
1. **必答**：立即调用 `wm_surface_ack_configure(surface, ev->serial)`。
2. **尺寸校验**：若 `ev->width == 0 || ev->height == 0` 或钳位后的 `(new_w, new_h)` 与当前 `(cur_w, cur_h)` 相同，不重建缓冲。
3. **几何计算**：
   - `new_w = clamp(ev->width, font->width, WM_MAX_SURFACE_DIM)`
   - `new_h = clamp(ev->height, font->height, WM_MAX_SURFACE_DIM)`
   - `new_cols = (int)(new_w / font->width)`，`new_rows = (int)(new_h / font->height)`
4. **原子提交顺序**：
   1. `uint32_t *new_shadow = term_wm_render_alloc_shadow(new_w, new_h, font, bg);`（失败 → 直接返回，旧状态零改动）
   2. `if (wm_surface_resize(surface, new_w, new_h) != 0) { free(new_shadow); return; }`（`libwm` 已保证失败时旧 slots 与旧尺寸完整保留）
   3. 若 `(new_rows, new_cols) != (core.rows, core.cols)` 且 `term_core_resize(&core, new_rows, new_cols) != 0`：
      - `free(new_shadow);`
      - 尝试 `wm_surface_resize(surface, old_w, old_h)` 恢复旧表面尺寸；若恢复亦失败则置 `should_quit = true`（避免 `render` 与 `surface` 尺寸脱节）；若恢复成功则调用 `term_core_mark_all_dirty(&core)` 保持旧尺寸继续运行。
      - 返回。
   4. `term_wm_render_commit_shadow(&render, new_shadow, new_w, new_h);`（绝不失败）
   5. 调用 `term_core_mark_all_dirty(&core)`（确保即便仅像素余量变化、行列未变时，新 `shadow` 也能完整重绘所有字符）。
   6. 更新 `cur_w = new_w`、`cur_h = new_h`，递增 `resize_count`，置 `dirty_pending = true`、`immediate_present = true`、`pending_winsize = true`，并立即尝试 `ioctl(pty_fd, TIOCSWINSZ, &ws)` 通知内核派发 `SIGWINCH`。

### 6.4 退出与子进程回收

1. **`shell_exited == true`**（Shell 主动退出）：
   - 若仍连接合成器，提交最后一次画面更新 + `wm_client_flush()`。
   - 阻塞 `waitpid(ash_pid, &wst, 0)` 回收子进程。
   - 销毁 `wm_surface`、断开 `wm_client`、关闭 `pty_fd`、释放 `render` 与 `core`，写最终 `--probe` 快照，退出 `0`。
2. **`close_requested == true` / `disconnected == true` / `g_stop != 0`**（用户点关闭按钮、合成器退出或收到信号）：
   - 查询 `fg_pgrp`（`ioctl(pty_fd, TIOCGPGRP, &fg_pgrp)`），随后关闭 `pty_fd`（令子进程读 stdin 收到 EOF）。
   - 发送 `SIGHUP`：若 `fg_pgrp > 0 && fg_pgrp != getpgrp() && fg_pgrp != ash_pid` 向 `fg_pgrp` 组发 `SIGHUP`，并向 `ash_pid` 进程组（`killpg(ash_pid, SIGHUP)`，失败回退 `kill(ash_pid, SIGHUP)`）发 `SIGHUP`。
   - 有界等待（最多 50 次 × 10 ms = 500 ms）`waitpid(ash_pid, &wst, WNOHANG)`；若仍未退出则发送 `SIGTERM` 再等待 200 ms；若仍未退出则发送 `SIGKILL` 并阻塞 `waitpid(ash_pid, &wst, 0)`。
   - 销毁 `wm_surface`、断开 `wm_client`、释放 `render` 与 `core`，写最终 `--probe` 快照，退出 `0`。

---

## 7. `--probe` 与 `--winch-probe` 快照格式

`--probe <path>`（`<path>.tmp` + `rename` 原子写入）：
```text
ready=1
focused=1
width=640
height=400
rows=25
cols=80
alt_active=0
key_events=12
resize_count=1
close_received=0
shell_pid=42
pty_path=/dev/pts1
```

`--winch-probe <path> [secs]`（`<path>.tmp` + `rename` 原子写入）：
```text
ready=1
sigwinch_count=1
ws_row=30
ws_col=90
ws_xpixel=720
ws_ypixel=480
```

---

## 8. 测试与验收标准

### 8.1 宿主单元测试（`test_terminal_wm`，纳入 `test-host`）

新增 `hosttests/cases/test_terminal_wm.c`，接入 `hosttests/mk/terminal.mk`、`hosttests/Makefile` 与 `check-test-catalog`：
1. **键盘翻译 (`terminal_key`)**：
   - 普通 ASCII（大小写/数字/标点）、`WM_KEY_DOWN` 与 `WM_KEY_REPEAT` 生效、`WM_KEY_UP` 忽略、纯修饰键忽略、`focused=false` 强制忽略。
   - Enter (`\n`)、Backspace (`\b`)、Tab (`\t`)、Esc (`\x1b`)、方向键 (`\x1b[A/B/C/D`)、Home/End/Delete (`\x1b[3~`)/PgUp/PgDn。
   - `Ctrl+C` (`physical_key=0x2E, codepoint=0, modifiers=TERM_MOD_LCTRL`) → `{0x03}` + `send_sigint=true`；`Ctrl+D/L/Z/[/\`、`Alt+x` (`\x1b x`)。
2. **双缓冲渲染与脏区同步 (`terminal_wm_render`)**：
   - 首帧全量拷贝与 `slot 0` ack；第 2 帧交替获取 `slot 1` 时，`slot 1` 完整包含第 1+2 帧像素（零陈旧像素）。
   - 局部单元格更新仅产出局部 `wm_rect_t`，`ack_slot(0)` 不影响 `slot 1` 脏区；`term_wm_render_has_damage()` 准确反映待提交状态。
   - `EAGAIN` 背压模拟：未 `ack_slot` 时保留全部脏区。
   - 光标移动、显隐切换与焦点切换（`term_wm_render_set_focused` + `term_wm_render_cursor_update`）：验证旧光标下划线被正确擦除、聚焦/失焦颜色切换正确。
   - `alt-screen`（`\e[?1049h` → `\e[?1049l`）触发全量清屏与完整主屏恢复。
   - 像素滚屏触发双槽位全量同步且无越界访问。
   - 两阶段缩放（`alloc_shadow` + `commit_shadow`）：新缓冲填充 `bg`（含右/下余量区）、`slot_gen` 变化触发全量拷贝、OOM 时旧状态保持不变。

### 8.2 QEMU 端到端测试（`qemutests/terminal_wm_e2e.py`，注册为 `SUITE=terminal-wm`）

在 `x86_64` SMP=1 与 SMP=2 上实跑 6 个阶段：
1. **多终端并发与独立 PTY**：启动 `/bin/wm`，并发启动 `TermA` 与 `TermB` 两个 `/bin/terminal --windowed`，验证两者成功映射、拥有互不相同的 `pty_path`、渲染非纯色画面。
2. **焦点键盘隔离**：确认初始焦点在 `TermB`，经 QMP 发送键盘命令 `echo FOCUSED_B > /tmp/gb.txt\n`，验证 `/tmp/gb.txt` 内容正确且 `TermA` 未收到按键（`key_events == 0`）；QMP 鼠标点击 `TermA` 暴露区域切换焦点，再经 QMP 发送 `echo FOCUSED_A > /tmp/ga.txt\n`，验证 `/tmp/ga.txt` 内容正确。
3. **`Ctrl-C` 与 Shell 存活**：向聚焦的 `TermA` 发送 `sleep 30\n`，短暂等待后发送 QMP `Ctrl+C`，再发送 `echo ALIVE_OK > /tmp/alive.txt\n`，验证 `sleep` 被中断且 `TermA` 的 `ash` 存活并生成 `/tmp/alive.txt`。
4. **`alt-screen` 切换与恢复**：在 `TermA` 内切入 `\e[?1049h` 输出标识、截图对比、再切回 `\e[?1049l` 恢复主屏，验证 `alt_active` 从 `0 → 1 → 0` 且像素差异符合预期。
5. **缩放同步 `TIOCSWINSZ` + `SIGWINCH`**：在 `TermA` 内启动前台 `/bin/terminal --winch-probe /tmp/winch.txt 15`，通过 QMP 鼠标拖拽 `TermA` 右下角缩放手柄改变窗口尺寸，验证：
   - `wm` 探针与 `TermA` 探针的 `width`/`height`/`rows`/`cols` 一致更新且 `resize_count >= 1`；
   - `/tmp/winch.txt` 中 `sigwinch_count >= 1`，且最新 `ws_row`/`ws_col`/`ws_xpixel`/`ws_ypixel` 与 `TermA` 新几何精确一致。
6. **窗口关闭与兄弟 Shell 存活**：通过 QMP 鼠标点击 `TermB` 的 SSD 关闭按钮，验证 `TermB` 收到 `WM_EVT_CLOSE`、窗口从 `wm` 场景消失、`TermB` 及其子 `ash` 进程均退出；随后向仍存活的 `TermA` 发送命令 `echo SURVIVED > /tmp/surv.txt\n` 验证 `TermA` 的 Shell 仍正常运行，最后正常退出并验证零内核 panic。

### 8.3 构建与回归门禁

- `python3 scripts/audit_libc_api.py --audit`
- `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog test-host HOST_TEST_JOBS=4`
- `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang user`
- `TMPDIR=/tmp make -j4 PROFILE=aarch64-clang lib user`
- `TMPDIR=/tmp make PROFILE=x86_64-clang test-qemu SUITE=terminal-wm`（SMP=1 & SMP=2）
- `TMPDIR=/tmp make PROFILE=x86_64-clang test-qemu SUITE=wm` 与 `SUITE=terminal-present`（回归校验）
