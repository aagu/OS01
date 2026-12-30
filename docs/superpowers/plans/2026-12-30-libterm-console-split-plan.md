# OS01 `libterm` / `console` / `terminal` 拆分实施计划（Implementation Plan v2）

- **日期**：2026-12-30
- **关联规范**：`docs/superpowers/specs/2026-12-30-libterm-console-split-design.md`
- **开发分支**：`feat/libterm-console-split`
- **提交身份**：`user.name = aagu`, `user.email = aaguisme@gmail.com`

## 里程碑分解（垂直切片）

### M1：`libterm.a` 私有静态库（`terminal_core` + `terminal_damage` + 新增 `terminal_pty` + `terminal_scale.h`）与单测
- 新增 `user/terminal/terminal_pty.{h,c}` 与 `user/terminal/terminal_scale.h`。
- 在 `user/terminal/app.mk` 构建 `$(OBJ_DIR)/terminal/libterm.a` 及 `libterm.objlist.stamp`（`libterm` 对象强制 `-fPIC -mno-sse -mno-sse2 -mno-mmx -mno-x87` / `-fPIC -mgeneral-regs-only`，仅依赖 `libc`）。
- 新增 `hosttests/cases/test_terminal_pty.c` 并注册 `test-catalog.json` / `hosttests/mk/terminal.mk`，通过 `check-test-catalog`、`test-host`（`test_terminal_suite`、`test_terminal_pty`、`test_gui6e_terminal_monitor`）与双架构 `lib` + `user` 构建。

### M2：产出独立 `console.elf`（`/bin/console`）与 `terminal.elf`（`/bin/terminal`）并完成解耦
- 将原 `user/terminal/terminal.c` 拆分为：
  - `user/terminal/console.c`（TUI 全屏控制台，调用 `term_pty_*` 与 `terminal_scale.h`，零 `libwm`/`libui_theme` 依赖）。
  - `user/terminal/terminal_main.c`（纯 GUI 入口，移除所有 `/dev/fb`/`/dev/tty`/`terminal_display`/`terminal_render` 代码），并将 `terminal_wm.c` 的 PTY 启动/回收迁移到 `term_pty_*`。
- 更新 `user/terminal/app.mk`、`user/apps.mk`、`user/Makefile`：同目录产出 `libterm.a`、`console.elf`、`terminal.elf`，且 `console.elf` 仅链 `libterm.a -lgfx -lm libc.so`（零 `-lwm`、零 `-lui_theme`）。
- 更新 `config/inittab`、`config/inittab.aarch64`、`config/packages/desktop/recipe.json` 与 `user/init.c`（`tty1:respawn:/bin/console`）。

### M3：双架构审计、主机单测全绿与补丁交付
- 运行双架构 `lib`、`user`、`audit_user_pie.py`、`readelf -d`（确认 `console.elf` 不含 `libwm.so`）、`objdump`（确认 `libterm.a` 0 FP/SIMD 指令）、`audit_archive_members.py`（检查 `libterm.a`）、`check-test-catalog` 与 `test-host`。
- 显式 `git add` 整理逻辑清晰的 commit 历史（禁止 `git add -A`），导出 `git format-patch` 与 `APPLY.md`。
