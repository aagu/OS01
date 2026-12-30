# OS01 `libterm` / `console` / `terminal` 拆分设计规范（Design Spec v2）

- **日期**：2026-12-30
- **状态**：Approved（已通过 2 轮 Subagent 评审并结合实仓代码对齐）
- **目标仓库**：`aagu/OS01`（Craton）
- **影响范围**：`user/terminal/`、`user/apps.mk`、`user/Makefile`、`user/init.c`、`config/inittab*`、`config/packages/desktop/recipe.json`、`hosttests/`

## 1. 背景、目标与非目标

### 1.1 当前痛点
当前 `user/terminal/` 将 TUI 全屏控制台与 GUI 窗口终端耦合在单个 `terminal.elf` 中：
1. `terminal.c` 同时承担 `/dev/tty` + `/dev/fb` + `/dev/gfx0` 全屏控制台以及 `--windowed` / `WM_SOCKET` GUI 分发入口，迫使 TUI 路径链接 `-lwm -lui_theme` 并包含全部 `terminal_wm*` 与 `terminal_key.c` 代码。
2. `terminal.c` 与 `terminal_wm.c` 各自维护了一套 `/dev/ptmx` + `ptsname_r` + `TIOCSWINSZ` + `fork` + `setsid` + `TIOCSCTTY` + `execve` PTY 会话启动与回收代码。
3. GUI 终端 `terminal.elf` 被迫携带全屏 TUI 的 `terminal_display.c`、`terminal_render.c`、`/dev/fb`、`/dev/tty` 与 `/tmp/terminal-tty1.sock` 逻辑。

### 1.2 设计目标
保留 `user/terminal/` 单目录，不新增顶层 `libterm/` 目录、不导出 sysroot 公开头文件，同目录产出三个独立目标：
1. **`libterm.a`**（`$(OBJ_DIR)/terminal/libterm.a`）：构建期私有静态库，`-fPIC`，纯 C11，0 FP/SIMD 指令，**仅依赖 `libc`**，汇总：
   - `terminal_core.{h,c}`：纯内存 VT100/CSI/UTF-8/备选屏/scrollback/OSC 52（只写，拦截 `?` 读查询）/OSC 缩放解析器（零 syscall）。
   - `terminal_damage.{h,c}` & `terminal_types.h`：共享脏矩形跟踪与 PSF2 头部定义（零 syscall）。
   - `terminal_pty.{h,c}`：统一 OS01 PTY 会话封装（`O_NOCTTY`、`O_CLOEXEC`、`sync_pipe`、`TIOCSWINSZ`、`setsid` + `TIOCSCTTY`、`if (slave > 2) close(slave)`、信号与掩码复位、无歧义非阻塞读写返回契约、防僵尸升级回收）。
   - `terminal_scale.h`：纯整型 HiDPI 缩放辅助（从 `<wm/wm_scale.h>` 解耦，避免 `console.elf` 依赖 `libwm` 头文件）。
2. **`console.elf`**（`/bin/console`）：TUI 全屏控制台，链接 `libterm.a` + `-lgfx -lm` + `libc.so`，**严禁链接 `-lwm` 或 `-lui_theme`**，保留 `/dev/gfx0` `gfx_register_fallback` 显示所有权仲裁、`/dev/tty`、`/tmp/terminal-tty1.sock`、`OS01_SCALE` / `--scale` / `--ctl-socket` 及 `terminal-present` E2E 能力。
3. **`terminal.elf`**（`/bin/terminal`）：纯 GUI 窗口终端，链接 `libterm.a` + `-lgfx -lwm -lui_theme -lm` + `libc.so`，彻底剥离 `terminal_display.c`、`terminal_render.c`、`/dev/fb`、`/dev/tty` 与 `/tmp/terminal-tty1.sock` 逻辑，专注 `libwm` 窗口、MD3 主题热更新、剪贴板 IPC/OSC 52、鼠标选区与滚动条。

### 1.3 非目标
- 不将 `libterm` 提升为顶层库或公开 sysroot ABI。
- 不在本阶段修改内核 PTY/TTY ABI 或将 VT100 仿真移入内核。
- 不在本阶段用 `libui` 重写 `terminal.elf`（本次拆分为 GUI-7C+ 迁移扫清障碍）。

## 2. 编译隔离与依赖矩阵

| 产物 | 源文件 | 允许链接库 | `DT_NEEDED` 约束 | 额外门禁 |
| :--- | :--- | :--- | :--- | :--- |
| `libterm.a` | `terminal_core.c`, `terminal_damage.c`, `terminal_pty.c` | 无（静态库） | N/A | 0 FP/SIMD 指令（`-mno-sse -mno-sse2 -mno-mmx -mno-x87` / `-mgeneral-regs-only`）+ `libterm.objlist.stamp` 过 `test-archive-audit` |
| `console.elf` | `console.c`, `terminal_display.c`, `terminal_render.c`, `terminal_fonts.c`, `terminal_font.o`, `common/user_log.c` | `libterm.a`, `-lgfx`, `-lm`, `libc.so` | 仅 `/lib/libgfx.so`, `/lib/libm.so`, `/lib/libc.so`（**禁止 `/lib/libwm.so`**） | 双架构 `audit_user_pie.py` |
| `terminal.elf` | `terminal_main.c`, `terminal_wm.c`, `terminal_wm_render.c`, `terminal_wm_theme.c`, `terminal_key.c`, `terminal_fonts.c`, `terminal_font.o`, `common/user_log.c` | `libterm.a`, `-lgfx`, `-lwm`, `-lui_theme`, `-lm`, `libc.so` | `/lib/libgfx.so`, `/lib/libwm.so`, `/lib/libm.so`, `/lib/libc.so` | 双架构 `audit_user_pie.py` |

## 3. `terminal_pty.{h,c}` 统一 PTY 会话契约
- `term_pty_spawn(const term_pty_opts_t *opts, term_pty_t *out)`：
  1. `open("/dev/ptmx", O_RDWR | O_NOCTTY | O_CLOEXEC)` + `ptsname_r()` 解析从设备路径；`fork()` 前先在 master 侧设置 `TIOCSWINSZ(cols, rows)`。
  2. 使用 `sync_pipe` 同步子进程：子进程 `close(master)` → `setsid()` → `open(slave_path, O_RDWR)` → `ioctl(slave, TIOCSCTTY, 0)` → `dup2(slave, 0/1/2)` → `if (slave > 2) close(slave)` → 写入同步字节并关闭 `sync_pipe` → 清空 `sigprocmask` 并复位 `SIGINT`/`SIGQUIT`/`SIGTSTP`/`SIGTTIN`/`SIGTTOU`/`SIGPIPE`/`SIGHUP`/`SIGTERM` 为 `SIG_DFL` → `execve`。
  3. 父进程等待 `sync_pipe` EOF（确保子进程已完成 `setsid` + `TIOCSCTTY` 后再读写 master 或设置前景进程组），并将 master 设为 `O_NONBLOCK`（若 `opts->nonblock`）。
- 无歧义读写接口：`term_pty_read()` / `term_pty_write()` 区分 `> 0`（字节数）、`0`（`EAGAIN`/`EWOULDBLOCK`）与 `-EPIPE`（EOF/`EIO`/`EPIPE`），`EINTR` 最多重试 4 次。
- `term_pty_resize(pty, cols, rows)`：封装 `TIOCSWINSZ`。
- `term_pty_poll_exit(pty, &exit_status)`：非阻塞 `waitpid(pid, &st, WNOHANG)`。
- `term_pty_close(pty)`：关闭 master 触发 `SIGHUP`，轮询回收最多 100 ms，仍存活则向 `-pid` 升级发送 `SIGHUP` / `SIGKILL` 并有限次 `waitpid` 回收防僵尸。

## 4. `init` 与启动配置编排
- `config/inittab`、`config/inittab.aarch64` 与 `config/packages/desktop/recipe.json` 的 `tty1:respawn` 目标统一切换为 `/bin/console`。
- `user/init.c` `setup_fallback_actions()` 默认回退项更新为 `/bin/console`（并在 `/bin/console` 不可执行时由既有 `init` 维护 shell 兜底至 `/bin/busybox ash`）。
- `config/packages/desktop/recipe.json` 同时打包 `artifact/console.elf`（`/bin/console`）与 `artifact/terminal.elf`（`/bin/terminal`），供 TUI 与 GUI 各司其职。
