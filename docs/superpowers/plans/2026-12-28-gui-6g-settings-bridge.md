# GUI-6G Implementation Plan (v1.2)

- **Spec**: `docs/superpowers/specs/2026-12-28-gui-6g-settings-bridge-design.md` (v1.2)
- **Branch**: `feat/gui-6g-settings-bridge` (base `9607406`)
- **Author**: `aagu <aaguisme@gmail.com>`

## Build & Isolation Invariants
- Shared modules under `user/common/` MUST be wired with `APP_SHARED_SOURCES := common/desktop_config.c common/sys_service.c` in both `user/wm_shell/app.mk` and `user/settings/app.mk` (per `user/apps.mk:53,66`). `user/Makefile:30` already passes `-Icommon` globally with CWD `user/`, so do NOT add `-I../common` to `APP_CFLAGS`.
- `user/wm_shell/shell_{apps,layout,state,render}.c` MUST NOT include `desktop_config.h` or `sys_service.h` or read `/etc` or `/proc`; all config/service I/O lives in `shell_wm_bridge.c` and `wm_shell.c`. This keeps `tools/tests/test_shell_m3_golden.sh` completely untouched and deterministic.
- `mk/profiles/aarch64-clang.mk` only excludes `netmodeltest`, so adding `settings` to `USER_DYNAMIC_PROGRAMS` in `user/Makefile` automatically enables both `x86_64-clang` and `aarch64-clang` builds.

## Commit Breakdown

1. **Commit 1**: `docs(gui-6g): add Settings and system service bridge design spec and plan`
   - `docs/superpowers/specs/2026-12-28-gui-6g-settings-bridge-design.md` (v1.2)
   - `docs/superpowers/plans/2026-12-28-gui-6g-settings-bridge.md` (v1.2)

2. **Commit 2**: `feat(common): add desktop_config and sys_service shared modules with hosttests`
   - `user/common/desktop_config.{h,c}`:
     - 4 M3 seeds (`sage`, `slate`, `orchid`, `clay`, matching `libgfx/gfx_tokens.h:20-23`); default wallpaper `DESKTOP_CONF_DEFAULT_WP` (`"/usr/share/wallpapers/default.jpg"`), with explicit `wallpaper=none` disabling wallpaper.
     - Atomic save via `<path>.tmp.<pid>` + `fflush` + `fsync(fileno(fp))` + `fclose` + `rename`.
     - Watcher (`desktop_config_watch_t`) tracking `(st_ino, st_mtime, st_size)` + `last_cfg` with `desktop_config_equals()` and `desktop_config_watch_mark_saved()` to prevent self-write feedback loops and same-second/same-size missed updates.
   - `user/common/sys_service.{h,c}`:
     - SSH probe parsing `Name:\t` from `/proc/<pid>/status` (with `/proc/<pid>/cmdline` fallback; no `/proc/<pid>/comm`).
     - System info uptime via `clock_gettime(CLOCK_MONOTONIC)` (no `/proc/uptime`), memory from `/proc/meminfo`, host/kernel from `uname()`.
     - IPv4 via `syscall(SYS_getifaddr, 0, 0, 0)`, mounts from `/proc/mounts`, wallpapers from `/usr/share/wallpapers`, `setres -l` parser.
   - `hosttests/cases/test_gui6g_sys_service.c` (`gui.gui6g.desktop_config_and_services`):
     - Covers config load/save/validation, same-second/same-size atomic overwrite detection, `mark_saved` self-write suppression, `/proc/<pid>/status` + `cmdline` SSH probing, `/proc/mounts`, `/proc/meminfo`, `setres -l`, and wallpaper listing.
   - Wire `hosttests/mk/gui.mk`, `config/test-scenarios.json`, regenerate `config/test-catalog.json` and `mk/generated/test-*.mk`.
   - Verify: `check-test-catalog`, `check-scenarios`, `test_gui6g_sys_service`.

3. **Commit 3**: `feat(wm_shell): bridge Control Center to sys_service and sync desktop_config`
   - `user/wm_shell/shell_state.{h,c}`: add pure intents `SHELL_INTENT_TOGGLE_SSH` and `SHELL_INTENT_REFRESH_SERVICES`; Wi-Fi tile keeps `wifi_enabled = false` and shows honest unavailable snackbar.
   - `user/wm_shell/shell_wm_bridge.{h,c}` & `user/wm_shell/wm_shell.c`:
     - Load `/etc/os01-desktop.conf` at startup; save + `desktop_config_watch_mark_saved()` on Control Center theme/seed/scale changes.
     - Poll `desktop_config_watch_poll()` periodically (500 ms) to push live `WM_REQ_SHELL_SET_CONFIG` over `WM_SHELL_FD`.
     - On `wallpaper` change (unless CLI `--no-wallpaper` is set), cleanly stop `/bin/wm_wallpaper` (close pipe + `SIGTERM` if needed + bounded reap loop up to 200 ms), update `wallpaper_path`, and restart `/bin/wm_wallpaper` if non-empty and not `"none"` (preserving CLI `wallpaper_mode`).
     - Handle `SHELL_INTENT_TOGGLE_SSH` / `SHELL_INTENT_REFRESH_SERVICES` via `sys_service`.
   - `user/wm_shell/app.mk`: add `APP_SHARED_SOURCES := common/desktop_config.c common/sys_service.c`.
   - `hosttests/mk/gui.mk`: add `$(GUI_COMMON_DIR)/desktop_config.o $(GUI_COMMON_DIR)/sys_service.o` to `LINK_GROUP_desktop-wm-e2e` (and `LINK_GROUP_desktop-suite` if it links `shell_wm_bridge.o`).
   - `hosttests/cases/test_desktop_wm_e2e.c`: add E2E test verifying `desktop_config` watcher → `WM_REQ_SHELL_SET_CONFIG` dispatch and self-write suppression.
   - Verify: `test_shell_layout_and_apps`, `test_desktop_suite`, `test_desktop_wm_e2e`, and `tools/tests/test_shell_m3_golden.sh` (zero regression).

4. **Commit 4**: `feat(settings): add Settings CLI, model, 3-form-factor layout, and hosttests`
   - `user/settings/{settings_cli,settings_model,settings_layout}.{h,c}`.
   - `hosttests/cases/test_gui6g_settings.c` (`gui.gui6g.settings_model_and_layout`):
     - Covers CLI parsing, all 4 sections, config persistence, 3-form-factor layout & hit-testing (`>= 44 dp` touch targets on Mobile), confirmation dialog, and async command runner success + non-zero exit/error paths.
   - Wire `hosttests/mk/gui.mk`, `config/test-scenarios.json`, regenerate `config/test-catalog.json` and `mk/generated/test-*.mk`.
   - Verify: `check-test-catalog`, `check-scenarios`, `test_gui6g_settings`.

5. **Commit 5**: `feat(settings): add Settings M3 renderer, WM client loop, and desktop package wiring`
   - `user/settings/{settings_render.{h,c},settings_main.c,app.mk}` (using `APP_SHARED_SOURCES := common/desktop_config.c common/sys_service.c`).
   - Wire `settings` into `user/Makefile` (`USER_DYNAMIC_PROGRAMS`) and `config/packages/desktop/recipe.json` (`/bin/settings`).
   - Build dual-arch (`x86_64-clang` & `aarch64-clang`) `settings.elf` & `wm_shell.elf`.
   - Run `python3 tools/tests/audit_user_pie.py` on **both** `--machine x86_64 --allow-dynamic` and `--machine aarch64 --allow-dynamic` for `settings.elf` and `wm_shell.elf`.

6. **Commit 6**: `test(gui-6g): add 4-scene headless PPM golden tests and update GUI-6G docs`
   - `tools/tests/gui6g_golden_runner.c`, `tools/tests/test_gui6g_golden.sh`, `tests/golden/gui6g/manifest.sha256`.
   - Update `docs/roadmap.md`, `docs/gui/gui.md`, `docs/gui6/GUI-6_MASTER_DESIGN.md`, `docs/changelog.md`.
   - Run all 6 mandatory engineering gates (including all 4 golden scripts: `test_gui_gallery_golden.sh`, `test_wm_m3_golden.sh`, `test_shell_m3_golden.sh`, `test_gui6g_golden.sh`) + export patch tarball.
