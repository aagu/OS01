# GUI-6 实施计划：`terminal` 窗口化（`libwm` Surface、焦点键盘路由、缩放 `SIGWINCH` 与生命周期隔离）

- **状态**：Approved（已通过独立 Subagent 两轮评审）
- **日期**：2026-12-14
- **对应规格**：[`docs/superpowers/specs/2026-12-14-gui-6-terminal-windowed-design.md`](../specs/2026-12-14-gui-6-terminal-windowed-design.md)（已通过三轮 Subagent 评审 `APPROVE`）
- **开发分支**：`feat/gui-6-terminal-windowed`
- **提交作者**：`aagu <aaguisme@gmail.com>`

---

## 1. 总体分期与提交规划

按职责解耦、每步可独立编译与验证的原则，将 GUI-6 拆分为 **6 个原子提交**：

| 序号 | 提交主题 | 核心改动文件 | 阶段验证门禁 |
|---|---|---|---|
| **Commit 1** | `docs(gui-6): add approved design spec and implementation plan for windowed terminal` | `docs/superpowers/specs/2026-12-14-gui-6-terminal-windowed-design.md`<br>`docs/superpowers/plans/2026-12-14-gui-6-terminal-windowed.md` | 文档自洽性检查 |
| **Commit 2** | `user/terminal: extract terminal_types.h and add terminal_key + terminal_wm_render` | `user/terminal/terminal_types.h`<br>`user/terminal/terminal_render.h`<br>`user/terminal/terminal_key.{h,c}`<br>`user/terminal/terminal_wm_render.{h,c}` | `test_terminal_core`、`test_terminal_render`、`test_terminal_display` 零回归 |
| **Commit 3** | `hosttests: add test_terminal_wm unit suite for key translation and double-buffered surface rendering` | `hosttests/cases/test_terminal_wm.c`<br>`hosttests/mk/terminal.mk`<br>`config/test-scenarios.json`（手动新增 `gui.terminal.windowed`）<br>`config/test-catalog.json`、`config/test-ci-schedule.json`、`mk/generated/test-registry.mk`（经 `make regen-test-catalog`） | `test_terminal_wm.elf` 全绿 + `check-test-catalog` |
| **Commit 4** | `user/terminal: add windowed libwm backend, multi-PTY ptsname_r, atomic resize SIGWINCH, and lifecycle isolation` | `user/terminal/terminal_wm.{h,c}`<br>`user/terminal/terminal.c`<br>`user/terminal/app.mk` | `x86_64-clang` 与 `aarch64-clang` 双架构 `lib` + `user` 编译通过 + `test-host` 全绿 |
| **Commit 5** | `qemutests: add terminal-wm E2E suite (focus, Ctrl-C, alt-screen, resize SIGWINCH, close)` | `qemutests/terminal_wm_e2e.py`<br>`qemutests/suites.py`<br>`qemutests/run_test.py`<br>`mk/components/test-qemu.mk`<br>`config/test-scenarios.json`（手动新增 `gui.terminal.wm_e2e`）<br>`mk/generated/test-dispatch.mk`、`config/test-catalog.json`、`config/test-ci-schedule.json`（经 `make regen-test-catalog`） | `make test-qemu SUITE=terminal-wm`（SMP=1 & SMP=2）+ `SUITE=wm` + `SUITE=terminal-present` 全绿 |
| **Commit 6** | `docs(roadmap): mark GUI-6 windowed terminal complete` | `docs/roadmap.md`<br>`docs/gui/gui.md` | `git diff --check` + `check-test-catalog` + 最终回归复验 |

---

## 2. 逐提交详细实施步骤

### Commit 1：规格与实施计划入库

- 确认设计规格与实施计划均已通过独立 Subagent `APPROVE` 并更新状态字段为 `Approved`。
- 提交两份文档至 `feat/gui-6-terminal-windowed`。

---

### Commit 2：抽离共享值类型头 + 纯逻辑键盘翻译与双缓冲渲染层

1. **新建 `user/terminal/terminal_types.h`**：
   - 迁移 `PSF2_MAGIC`、`psf2_t`（含 `_Static_assert(sizeof(psf2_t) == 32, ...)`）、`TERM_DAMAGE_MAX_RECTS (64u)`、`term_damage_rect_t`、`term_damage_t`。
   - 仅包含 `<stdint.h>`、`<stdbool.h>`、`<stddef.h>`，零 `<gfx.h>` 依赖。
2. **更新 `user/terminal/terminal_render.h`**：
   - `#include "terminal_types.h"` 并删除重复的类型定义，保持 `term_render_t` 与全部函数原型完全不变。
3. **新建 `user/terminal/terminal_key.h` 与 `user/terminal/terminal_key.c`**：
   - 定义与 `gui_modifier_t` 对齐的 `TERM_MOD_LSHIFT (1u << 0)` .. `TERM_MOD_CAPS (1u << 6)` 常量与 `term_key_result_t { uint8_t bytes[16]; size_t len; bool send_sigint; }`。
   - 实现 `term_key_translate(const wm_evt_key_t *ev, bool focused, term_key_result_t *out)`：
     - 严格执行规格 §4.2 优先级：焦点/UP 过滤 → 纯修饰键过滤 → 固定控制键与 VT100 导航键（Enter `\n`、Backspace `\b`、Tab `\t`、Esc `\x1b`、Up/Down/Right/Left `\x1b[A/B/C/D`、Home `\x1b[H`、End `\x1b[F`、Delete `\x1b[3~`、PgUp `\x1b[5~`、PgDn `\x1b[6~`、KP `/` `'/'`）→ Ctrl 组合键（Set 1 主键区查表，`'a'..'z'` 映 `0x01..0x1A`，`'['/'\\' / ']' / '6' / '-' / '/'`，`Ctrl+C` 置 `send_sigint = true`，`Ctrl+2` 忽略）→ Alt 组合键（`0x1B + ASCII`）→ 普通 `codepoint`（`0x20..0x7E`）与小键盘运算符（`0x37` `'*'`、`0x4A` `'-'`、`0x4E` `'+'`）。
4. **新建 `user/terminal/terminal_wm_render.h` 与 `user/terminal/terminal_wm_render.c`**：
   - 实现 `term_wm_render_t` 及全部接口（规格 §5.1–§5.2）：
     - `term_wm_render_init()` / `term_wm_render_free()`
     - `term_wm_render_alloc_shadow()` / `term_wm_render_commit_shadow()` / `term_wm_render_resize()`
     - `term_wm_render_set_focused()`
     - `term_wm_render_cursor_update()`（比较 `col/row/cursor_visible/focused` 与 `last_cursor_*`，带完整空指针与边界检查）
     - `term_wm_render_flush()`（入口调用 `term_wm_render_cursor_update()` → 检测 `alt_active` 切换清屏并 `term_core_mark_all_dirty()` → 处理 `scroll_lines_pending` 上移 `shadow` 并标记双槽位 `full` → 逐行合并脏列跨度同时并入 `slot_damage[0]` 与 `slot_damage[1]` 并展开 PSF2 字形写入 `shadow` → 绘制聚焦/失焦下划线光标并计入双槽位脏区 → 末尾更新 `last_cursor_*`）
     - `term_wm_render_has_damage()`（检查任一槽位是否存在待提交脏区，供主循环避免无脏区 acquire）
     - `term_wm_render_copy_to_buffer()`（校验 `buffer_id < 2`、`width/height/stride`、检查 `buffer_gen != slot_gen[slot]` 升级 `full = true`、按矩形或全帧逐行 `memcpy` 到 `buf->pixels` 并输出 `wm_rect_t[]`）
     - `term_wm_render_ack_slot()`（仅清空目标槽位 `slot_damage[slot]`）
   - `term_font_validate()` 仅保留在 `terminal_render.c` 中，避免链接 `terminal.elf` 时重复符号；`terminal_wm_render.c` 内部使用 `static` 校验确认 `font && font->width > 0 && font->height > 0 && font->numglyph > 0`。

---

### Commit 3：宿主单元测试 `test_terminal_wm`

1. **新建 `hosttests/cases/test_terminal_wm.c`**：
   - 添加 `@os01-test` 元数据头（`id: test_terminal_wm`, `layer: host`, `subsystem: gui`, `timing: strict`, `tier: pr`, `scenarios: [gui.terminal.windowed]`）。
   - 提供 `__wrap_malloc` 注入点（与 `test_terminal_render.c` 同模式），用于在 OOM 测试用例中精确触发 `term_wm_render_alloc_shadow` 或 `term_core_resize` 分配失败并验证旧状态完好无损。
   - 构造最小合法内存 PSF2 字体（8×16，含 ASCII `' '`..`'~'` 区分位图），完全脱离文件系统。
   - 覆盖规格 §8.1 全部用例：
     - `test_key_printable_and_focus_guard`
     - `test_key_special_and_vt100_nav`
     - `test_key_ctrl_combinations_and_sigint`
     - `test_key_alt_and_keypad_and_ignore_up_mods`
     - `test_wm_render_double_buffer_sync_no_stale_slot`
     - `test_wm_render_partial_damage_and_backpressure_retry`
     - `test_wm_render_cursor_move_visibility_and_focus_color`
     - `test_wm_render_alt_screen_clear_and_restore`
     - `test_wm_render_scroll_and_bounds_clipping`
     - `test_wm_render_two_phase_resize_padding_and_oom`（使用 `__wrap_malloc` 真实注入 OOM）
2. **更新 `hosttests/mk/terminal.mk`**：
   - 增加 `terminal_key.o`、`terminal_wm_render.o`、`test_terminal_wm.o` 与 `test_terminal_wm.elf` 编译链接规则：
     - 头文件仅需 `-I$(TESTS_DIR)/user/terminal -I$(TESTS_DIR)/libwm/include`（零 `<gfx.h>` 依赖）；
     - 链接对象包含 `$(TEST_BLD)/terminal_core.o`、`$(TEST_BLD)/terminal_key.o`、`$(TEST_BLD)/terminal_wm_render.o`、`$(TEST_BLD)/test_terminal_wm.o`；
     - 链接标志包含 `-Wl,--wrap=malloc` 以支持真实 OOM 注入测试。
   - 将 `$(TEST_BLD)/test_terminal_wm.elf` 纳入 `test-terminal-display` 目标。
3. **手动更新 `config/test-scenarios.json` 并重新生成测试目录**：
   - `config/test-scenarios.json` 为手工维护文件（无生成器），先在其中新增 `owner: "host"` 的 `gui.terminal.windowed` 场景条目（镜像 `gui.wm.client` 格式，指向 `hosttests/cases/test_terminal_wm.c` / `test_terminal_wm`）。
   - 运行 `TMPDIR=/tmp make regen-test-catalog && TMPDIR=/tmp make check-test-catalog`，同步更新生成的 `config/test-catalog.json`、`config/test-ci-schedule.json` 与 `mk/generated/test-registry.mk`。
   - 实跑 `test_terminal_wm.elf`、`test_terminal_core.elf`、`test_terminal_render.elf`、`test_terminal_display.elf` 全绿。

---

### Commit 4：窗口化运行层 `terminal_wm`、多实例 PTY 与 `terminal.c` 接入

1. **新建 `user/terminal/terminal_wm.h` 与 `user/terminal/terminal_wm.c`**：
   - 定义 `terminal_wm_config_t`（`socket_path`, `title`, `exec_cmd`, `probe_path`, `width`, `height`）。
   - 实现 `terminal_winch_probe_run(const char *out_path, int secs)`：
     - 安装 `SIGWINCH`、`SIGINT`、`SIGTERM` handler（使用 `sigaction`，不设 `SA_RESTART` 以便快速响应信号）。
     - 立即查询 `ioctl(0, TIOCGWINSZ, &ws)` 并原子写入 `<out_path>.tmp` → `rename`（`ready=1, sigwinch_count=0, ws_row/col/xpixel/ypixel`）。
     - 在 `secs`（钳位 `1..60`）秒内循环 `poll(NULL, 0, 100)`，每当 `g_winch_flag` 置位则重新 `ioctl(0, TIOCGWINSZ, &ws)` 递增 `sigwinch_count` 并原子刷新输出文件。
   - 实现 `terminal_wm_run(const terminal_wm_config_t *cfg, const psf2_t *font)`：
     - **信号初始化**：`signal(SIGPIPE, SIG_IGN)`、`signal(SIGINT, on_wm_stop)`、`signal(SIGTERM, on_wm_stop)`。
     - **WM 连接与建窗**：`wm_connect(sock_path, &cbs, &app)` → `wm_surface_create(..., WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE, title)`。
     - **PTY 与无竞态子进程启动**（严格遵循规格 §6.1）：
       - `pty_fd = open("/dev/ptmx", O_RDWR)`
       - `ptsname_r(pty_fd, slave_path, sizeof(slave_path)) != 0` 失败即清理退出
       - 初始 `ioctl(pty_fd, TIOCSWINSZ, &init_ws)`
       - `pipe(sync_pipe)` → `fork()`：
         - 子进程：`close(sync_pipe[0])` → `setsid()` → `slave = open(slave_path, O_RDWR)` → 失败写 `'E'` 到 `sync_pipe[1]` 并 `_exit(127)` → `ioctl(slave, TIOCSCTTY, 0)` → `dup2(slave, 0/1/2)` → 写 `'O'` 到 `sync_pipe[1]` → `for (int fd = 3; fd < 64; ++fd) close(fd)` → `SIGINT`/`SIGTERM`/`SIGPIPE` 恢复 `SIG_DFL` → `exec` `ash`/`sh`（或 `--exec` 的 `/bin/sh -c <cmd>`）。
         - 父进程：`close(sync_pipe[1])` → 读取 `sync_pipe[0]` 1 字节验证 `'O'` → `close(sync_pipe[0])` → `fcntl(pty_fd, F_SETFL, flags | O_NONBLOCK)`。
     - **4 KiB 非阻塞 PTY TX 环形缓冲**（严格遵循规格 §4.3 & §6.2）：
       - `on_key` 调用 `term_key_translate(ev, app->focused, &kr)`；若 `kr.send_sigint` 则查 `TIOCGPGRP` 并带 `fg_pgrp > 0 && fg_pgrp != getpgrp()` 守卫发 `killpg(fg_pgrp, SIGINT)`（回退 `kill(ash_pid, SIGINT)`）；将 `kr.bytes[0..kr.len)` 压入 `pty_tx_buf`。
       - 主循环 `pty_fd` `POLLOUT` 就绪时，在单轮最多 `256` 字节预算内逐字节排空：首字节已由外层 `POLLOUT` 保证非阻塞，后续每字节写入前调用 `poll(&pfd, 1, 0)` 复检 `POLLOUT`，单次 `write(pty_fd, &ch, 1)`，绝不触发 `pipe_write_impl()` 的 `schedule()`。
     - **两阶段原子缩放（`on_configure`）**（严格遵循规格 §6.3）：
       - 必答 `wm_surface_ack_configure()` → `alloc_shadow` → `wm_surface_resize` → 检查 `term_core_resize` 返回值（失败回滚）→ `commit_shadow` + `term_core_mark_all_dirty` → 立即 `TIOCSWINSZ`（失败置 `pending_winsize` 重试）+ `immediate_present = true`。
     - **事件循环提交门控与背压重试**（严格遵循规格 §6.2）：
       - 在 `poll()` 迭代中、`dirty_pending || commit_backpressure` 帧提交门控之前，显式调用 `if (term_wm_render_cursor_update(&render)) dirty_pending = true;`，确保纯光标移动或聚焦/失焦颜色切换始终触发提交。
       - 提交时调用 `term_wm_render_flush()` + `term_wm_render_has_damage()`；仅在存在脏区时 `wm_surface_acquire_buffer()`；遇 `EAGAIN` 置 `commit_backpressure = true`，在下次 `wm_fd` `POLLIN` 派发后或帧间隔到期时重试。
     - **退出与有界子进程回收**（严格遵循规格 §6.4）：
       - `shell_exited`：提交末帧 → `waitpid(ash_pid, &wst, 0)` → 清理 WM 与 PTY。
       - `close_requested` / `disconnected` / `g_stop`：查询 `fg_pgrp`（守卫 `!= getpgrp()`）→ 关闭 `pty_fd` → 发 `SIGHUP` → 500 ms 轮询回收 → 升级 `SIGTERM`（200 ms）→ 升级 `SIGKILL` + 阻塞 `waitpid` → 清理 WM 与 `core`/`render`。
2. **更新 `user/terminal/terminal.c`**：
   - 将 `main(void)` 改为 `main(int argc, char **argv)`。
   - **在 `signal(SIGINT, SIG_IGN)` 之前**完成 CLI 解析并分发 `--winch-probe` / 窗口化模式（`--windowed`、`--socket`、或未传 `--fullscreen` 且 `getenv("WM_SOCKET")` 非空）。
   - 全屏回退路径保持完全不变，仅将硬编码 `open("/dev/pts0", O_RDWR)` 替换为 `ptsname_r(pty_fd, slave_path, sizeof(slave_path))`（检查 `!= 0`）。
3. **更新 `user/terminal/app.mk`**：
   - `APP_SOURCES := terminal.c terminal_core.c terminal_render.c terminal_display.c terminal_key.c terminal_wm_render.c terminal_wm.c`
   - `APP_LDLIBS := -lgfx -lwm`（`terminal` 属于 `USER_DYNAMIC_PROGRAMS`，且 `libwm` 已在 `SYSROOT_STAGES` 中于 `user` 前就绪，双架构均可直接动态链接）。
4. **双架构编译验证**：
   - `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang lib user`
   - `TMPDIR=/tmp make -j4 PROFILE=aarch64-clang lib user`
   - `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host HOST_TEST_JOBS=4`

---

### Commit 5：QEMU 端到端测试套件 `terminal-wm`（SMP=1 & SMP=2）

1. **新建 `qemutests/terminal_wm_e2e.py`**（导出 `test_terminal_wm(tester)`）：
   - 复用 `qemutests/wm_e2e_test.py` 的 QMP 输入辅助（`qmp_key_event`、`qmp_btn_event`、`qmp_rel_event`）、`_find_exposed_point()`、`_move_pointer_to()`、截图对比、`_panic_in`、串行 shell `_run_cmd_with_rc` / `_read_kv_file` 基础设施。
   - 完整实现规格 §8.2 的 6 个验收阶段（`CORE_MATRIX = (1, 2)`），并保证多窗布局几何不遮挡：
     1. 启动 `/bin/wm --socket /tmp/wm.sock --probe <nonce>`，并发启动 `TermA`（`--width 360 --height 240 --title TermA`，初始级联位置 `(40, 40)`，`fw=364, fh=266`）与 `TermB`（`--width 360 --height 240 --title TermB`，初始级联位置 `(68, 64)`），断言两者 `ready=1`、映射成功、`pty_path` 互异、帧缓冲非纯色。
     2. **并排布局与焦点隔离**：先通过 QMP 拖拽 `TermB` 标题栏向右移动（如 `+480, +20` px，移至约 `x=548..912`，与 `TermA` 即使缩放后 `x=40..500` 仍完全无重叠），确保 `TermB` 暴露且处于焦点；通过 QMP 向 `TermB` 键入命令（如 `sh /tmp/s_b.sh` + Enter），断言 `/tmp/gb.txt` 为 `FOCUSED_B` 且 `TermA` 的 `key_events == 0`；再通过 QMP 点击 `TermA` 暴露区域切换焦点，断言 `TermA` `focused=1`、`TermB` `focused=0`，经 QMP 向 `TermA` 键入 `sh /tmp/s_a.sh` + Enter，断言 `/tmp/ga.txt` 为 `FOCUSED_A`。
     3. **Ctrl-C 与 Shell 存活**：向 `TermA` 键入 `sleep 30` + Enter，等待 0.5 s 后发送 QMP `Ctrl+C`（`"ctrl"` down → `"c"` down/up → `"ctrl"` up），再键入 `sh /tmp/s_alive.sh` + Enter，断言 `/tmp/alive.txt` 为 `ALIVE_OK`（证明 `sleep` 已中断且 `ash` 存活）。
     4. **Alt-Screen（`\e[?1049h` / `\e[?1049l`）**：向 `TermA` 键入 `sh /tmp/s_alt.sh` + Enter（脚本进入 `\033[?1049h`、打印高对比标记、写 `/tmp/alt_on` 后 `read dummy` 等待，随后切回 `\033[?1049l` 并写 `/tmp/alt_off`）；等待 `/tmp/alt_on` 后截图并断言 `TermA` `alt_active == 1`；再发送 Enter，等待 `/tmp/alt_off` 后截图对比并断言 `alt_active == 0` 且两帧像素差异显著。
     5. **窗口缩放与 `SIGWINCH`**：向 `TermA` 键入 `/bin/terminal --winch-probe /tmp/winch.txt 20` + Enter，等待 `/tmp/winch.txt` 出现 `ready=1`，通过 QMP 鼠标移动到 `TermA` 右下角缩放手柄并按住左键向右下方拖拽（`+96, +64` px，扩展至约 `x=40..500, y=40..370`，因步骤 2 已移开 `TermB`，绝不遮挡 `TermB` 及其关闭按钮），断言：
        - `TermA` 探针 `resize_count >= 1`、`width/height/rows/cols` 更新并与 `wm` 探针一致；
        - `/tmp/winch.txt` 中 `sigwinch_count >= 1`，且 `ws_row == rows`、`ws_col == cols`、`ws_xpixel == width`、`ws_ypixel == height`。
        - 发送 QMP `Ctrl+C` 结束 `--winch-probe` 返回 `ash`。
     6. **SSD 关闭按钮与窗口隔离**：查询 `wm` 探针确认 `TermB` 关闭按钮 `[fx + fw - 25, fx + fw - 5) × [fy + 3, fy + 21)` 未被遮挡，通过 QMP 鼠标点击 `TermB` 的关闭按钮，断言 `TermB` 退出（`close_received == 1` 或进程消失、`wm` 窗口数降为 1）且 `TermB` 的 `shell_pid` 不再存活；再向聚焦的 `TermA` 键入 `sh /tmp/s_surv.sh` + Enter，断言 `/tmp/surv.txt` 为 `SURVIVED`；最后优雅关闭 `TermA` 与 `/bin/wm`，断言零内核 panic。
2. **注册测试套件、分发钩子、镜像哈希豁免与场景目录**：
   - 在 `qemutests/suites.py` 中注册 `terminal-wm` 套件（镜像 `wm` 配置：`flavor: ""`, `image_var: "$(NORMAL_IMAGE)"`, `profile: "x86_64-clang"`, `cpus: (1, 2)`, `memory_mib: 512`, `timeout_s: 150`, `runner_module: "qemutests.terminal_wm_e2e"`, `scenarios: ("gui.terminal.wm_e2e",)`）。
   - 在 `qemutests/run_test.py` 的分发链中新增 `elif args.test_name == "terminal-wm": from qemutests.terminal_wm_e2e import test_terminal_wm; result = test_terminal_wm(tester)`。
   - 在 `mk/components/test-qemu.mk` 的 `TEST_QEMU_SKIP_HASH_SUITES` 中追加 `terminal-wm`（与 `wm`、`terminal-present` 一致，避免重建 `$(NORMAL_IMAGE)` 时被哈希守卫误中断）。
   - 手动在 `config/test-scenarios.json` 中新增 `owner: "qemu_e2e"` 的 `gui.terminal.wm_e2e` 场景条目（镜像 `gui.wm.e2e` 格式）。
   - 运行 `TMPDIR=/tmp make regen-test-catalog && TMPDIR=/tmp make check-test-catalog`，同步更新生成的 `mk/generated/test-dispatch.mk`、`config/test-catalog.json` 与 `config/test-ci-schedule.json`。
3. **运行 QEMU E2E 验证**：
   - `TMPDIR=/tmp make PROFILE=x86_64-clang test-qemu SUITE=terminal-wm`
   - `TMPDIR=/tmp make PROFILE=x86_64-clang test-qemu SUITE=wm`
   - `TMPDIR=/tmp make PROFILE=x86_64-clang test-qemu SUITE=terminal-present`

---

### Commit 6：路线图与文档收尾

- 更新 `docs/roadmap.md` 中 `GUI-6` 行状态为 `✅` 并链接本规格与实施计划，同步调整 P3 未完成项计数。
- 更新 `docs/gui/gui.md` 中 `GUI-6` 条目状态与说明。
- 最终复验 `python3 scripts/audit_libc_api.py --audit`、`check-test-catalog`、`test-host`、`git status` 与 `git diff --check`，并导出 `git format-patch` 补丁包及 `APPLY.md`。

---

## 3. 风险与缓解清单

| 风险 | 缓解措施 |
|---|---|
| `terminal_render.o` 与 `terminal_wm_render.o` 符号冲突 | `term_font_validate()` 仅保留在 `terminal_render.c`；`terminal_wm_render.c` 使用内部 `static` 校验，所有 `terminal_wm_render_*` 函数使用唯一 `term_wm_render_` 前缀 |
| QMP 键入复杂符号（如 `>`、`\033`）受 Shift 序列时序影响 | 在 `terminal_wm_e2e.py` 中对需要 Shift 的字符或转义脚本，预先通过串行 shell 写入可执行短脚本到 `/tmp/s_*.sh`，再通过 QMP 仅键入纯小写字母、下划线与空格（如 `sh /tmp/s_a.sh` + Enter）——彻底消除 QMP Shift 时序抖动，同时仍真实端到端测试聚焦键盘输入、Enter、`Ctrl+C` 和焦点隔离 |
| 多窗缩放后遮挡关闭按钮 | 在 `terminal_wm_e2e.py` 步骤 2 先将 `TermB` 拖拽至右侧（`+480, +20` px），使 `TermA`（缩放后 `x=40..500`）与 `TermB`（`x≈548..912`）完全并排无遮挡 |
| 沙箱 Clang 14 编译 `user/tetris/tetris.c` 的 C23 语法限制 | 若全量 `make user` 因既有 `user/tetris/tetris.c` 在 Clang 14 下失败，记录该已知环境差异，单独构建 `terminal`、`wm`、`wm_demo`、`wm_gui_app` 及相关镜像目标，绝不改动无关的 `tetris.c` |
| `pty_fd` 写入阻塞事件循环 | 严格执行规格 §6.2：4 KiB 环形缓冲 + 单字节 `write(pty_fd, &ch, 1)` + 每次前 `poll(&pfd, 1, 0)` 复检 `POLLOUT` |
