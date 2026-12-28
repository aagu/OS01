# GUI-6G: Settings, System Service Bridge & `/bin/setscale` Integration — Design Spec (v1.2)

- **Date**: 2026-12-28
- **Revision**: v1.2 (addresses Round 2 Spec & Plan review findings)
- **Status**: Approved
- **Base**: `master` (`9607406`)
- **Branch**: `feat/gui-6g-settings-bridge`

## 1. Goals & Scope

Implement **GUI-6G** from `docs/roadmap.md`:

### 1.1 Standalone `/bin/settings` WM Client (`user/settings/`)
- Material Design 3 system settings application with 4 sections:
  1. **Appearance**: 4 M3 seeds (`sage`, `slate`, `orchid`, `clay`, matching `libgfx/gfx_tokens.h:20-23`), Dark/Light mode toggle, focus ring width (`0 / 1 / 2 dp`), wallpaper picker enumerating `/usr/share/wallpapers/`.
  2. **Display & Scale**: HiDPI scale presets (`100% / 125% / 150% / 200%`), GUI-only vs. GUI+TTY sync toggle (`tty_sync`), display resolution listing and switching via `/bin/setres`.
  3. **Network & Services**: read-only IPv4 address summary via `SYS_getifaddr`, SSH (`dropbear`) real process probe and start/stop control, external `/mnt/*` mountpoint summary from `/proc/mounts`.
  4. **System & About**: kernel/arch (`uname()`), monotonic uptime (`clock_gettime(CLOCK_MONOTONIC)`), memory summary (`/proc/meminfo`), async `/bin/bugreport` runner, and confirmation-gated `/bin/reboot` & `/bin/poweroff`.
- Pure C11, zero floating point, `GUI_SURFACE_BUDGET_BYTES = 16 MiB` (`libgui/include/gui/gui_resource.h:142`).
- **Window-local** 3-form-factor responsive layout:
  - Wide: `>= 600 dp` (left navigation rail + content pane)
  - Compact: `420–599 dp` (narrow navigation rail + content pane)
  - Mobile: `< 420 dp` (top section tabs + stacked content, all interactive touch targets `>= 44 dp`)
  - *Note*: These are window-local breakpoints for the `/bin/settings` application window, intentionally distinct from `wm_shell`'s screen-global breakpoints (`>= 1024 dp` / `600–1023 dp` / `< 600 dp` in `user/wm_shell/shell_layout.h`).

### 1.2 Shared Configuration & System Service Bridge (`user/common/`)
- `desktop_config.{h,c}`: atomic `/etc/os01-desktop.conf` reader/writer (`scale`, `seed`, `dark`, `focus_ring`, `wallpaper`, `tty_sync`) with race-safe change watcher and self-write suppression.
- `sys_service.{h,c}`: OS01-accurate `/proc/<pid>/status` (+ `/proc/<pid>/cmdline` fallback) SSH (`dropbear`) detection and start/stop control, `/proc/mounts` external `/mnt/*` mount summary, `/proc/meminfo` + `clock_gettime(CLOCK_MONOTONIC)` + `uname()` system info, `/usr/share/wallpapers/` enumeration, `setres -l` parser, and `SYS_getifaddr` IPv4 snapshot.

### 1.3 Live Linkage, Security Boundaries & Wallpaper Reload
- **Privilege isolation preserved (`GUI-6C`)**: `WM_REQ_SHELL_SET_CONFIG` stays strictly restricted to `WM_CAP_SHELL_MGMT` (privileged `WM_SHELL_FD` held only by `/bin/wm_shell`); `libwm/proto/wm.ipc` is unchanged.
- **Scale linkage (`WM_REQ_SET_SCALE` & `/bin/setscale`)**:
  - `user/wm/wm_server.c:2028-2039` intentionally permits `WM_REQ_SET_SCALE` from local AF_UNIX clients (`!c->is_tcp`) while denying TCP clients.
  - When `tty_sync == 0`, `/bin/settings` applies scale immediately via `wm_client_set_scale()`.
  - When `tty_sync == 1`, `/bin/settings` runs `/bin/setscale <pct> --all` asynchronously. Because `user/setscale/setscale.c:268-276` returns `0` as long as *either* the WM socket or `/tmp/terminal-tty1.sock` responds, `/bin/settings` treats a missing TTY socket gracefully as success when WM scale applies.
- **Config persistence & anti-feedback-loop sync**:
  - `/bin/settings` writes `/etc/os01-desktop.conf` atomically whenever Appearance or Display settings change.
  - `/bin/wm_shell` loads `/etc/os01-desktop.conf` at startup, persists Control Center theme/seed/scale changes to it, and immediately calls `desktop_config_watch_mark_saved()` so its own write never re-triggers a reload loop.
  - `/bin/wm_shell` polls `desktop_config_watch_poll()` periodically (500 ms cadence in `wm_shell.c` / `shell_wm_bridge.c`); on external change (detected via `(st_ino, st_mtime, st_size)` plus `desktop_config_equals()` comparison against the last applied config), `wm_shell` updates its state and pushes live `WM_REQ_SHELL_SET_CONFIG` over `WM_SHELL_FD`.
- **Wallpaper live reload**:
  - CLI `--no-wallpaper` (`br->cfg.no_wallpaper == true`) remains sticky for the `wm_shell` session; external `cfg.wallpaper` edits do not override an explicit `--no-wallpaper` launch flag.
  - When `!br->cfg.no_wallpaper` and `cfg.wallpaper` changes in the watcher, `wm_shell` stops the running `/bin/wm_wallpaper` cleanly—closing `br->wallpaper_pipe_w`, sending `SIGTERM` if needed, and waiting in a bounded reap loop (up to 200 ms via `waitpid(..., WNOHANG)`) so two wallpaper instances never contend on the wallpaper layer—then updates `br->cfg.wallpaper_path`, and if the new path is non-empty and not `"none"`, calls `start_wallpaper(br)`.
  - `br->cfg.wallpaper_mode` (default `"cover"`, or CLI `--wallpaper-mode`) is preserved and not overridden by `/etc/os01-desktop.conf`.
- **Control Center real service bridge & golden isolation**:
  - `shell_apps.c`, `shell_layout.c`, `shell_state.c`, and `shell_render.c` remain pure (zero dependency on `desktop_config.{h,c}` or `sys_service.{h,c}`, zero host `/etc` or `/proc` I/O), guaranteeing zero drift in `tools/tests/test_shell_m3_golden.sh`.
  - Control Center interactions emit intents (`SHELL_INTENT_WM_SET_CONFIG`, `SHELL_INTENT_TOGGLE_SSH`, `SHELL_INTENT_REFRESH_SERVICES`) handled exclusively inside `shell_wm_bridge.c`: SSH toggles `dropbear` via `sys_service`, USB refreshes `/mnt/*` mounts, and Wi-Fi honestly reports unavailable (no kernel wireless driver stack).

## 2. Architecture & Modules

### 2.1 `user/common/desktop_config.{h,c}`
- Default path: `/etc/os01-desktop.conf` (overridable via `OS01_DESKTOP_CONF` or explicit path argument).
- Format: plain `key=value` lines (`scale=150`, `seed=sage`, `dark=0`, `focus_ring=2`, `tty_sync=0`, `wallpaper=/usr/share/wallpapers/default.jpg`).
- **Atomic save**: write to unique per-process temp file `<path>.tmp.<pid>` (using `(long)getpid()`), call `fflush(fp)` and `fsync(fileno(fp))` before `fclose(fp)`, then atomically `rename(tmp, path)`. On write/fsync failure, `unlink(tmp)` and return `-1`.
- **Defaults & Validation**: missing or invalid values fall back to safe defaults (`scale=100`, `seed=sage`, `dark=0`, `focus_ring=2`, `tty_sync=0`, `wallpaper="/usr/share/wallpapers/default.jpg"` via `DESKTOP_CONF_DEFAULT_WP`). Explicit `wallpaper=none` disables the wallpaper cleanly.
- **Watcher (`desktop_config_watch_t`)**:
  - Tracks `st_ino`, `st_mtime`, `st_size`, and `last_cfg` (`desktop_config_t`).
  - `desktop_config_watch_init(w, path, initial_cfg)`: snapshots current `stat()` metadata and `initial_cfg`.
  - `desktop_config_watch_mark_saved(w, saved_cfg)`: refreshes `stat()` metadata and `last_cfg` immediately after a self-write so the next poll does not self-trigger.
  - `desktop_config_watch_poll(w, out_cfg)`: re-`stat()`s the file; if `st_ino`, `st_mtime`, or `st_size` changed (atomic `rename()` always allocates a new inode on a fresh temp file, catching same-second/same-size edits), reloads the file and returns `1` iff `!desktop_config_equals(&new_cfg, &w->last_cfg)`.

### 2.2 `user/common/sys_service.{h,c}`
- **SSH (`dropbear`)**: scan numeric `/proc/<pid>` entries, parse `Name:\t<comm>` from `/proc/<pid>/status` (matching `kernel/fs/procfs_fmt.c:87`), and fall back to `/proc/<pid>/cmdline` if `status` is absent. Do **not** rely on `/proc/<pid>/comm` (not implemented in OS01's `kernel/fs/procfs.c`). Start via `fork` + `setsid` + `execv("/bin/dropbear", {"/bin/dropbear", "-R", "-F", NULL})`; stop via `kill(pid, SIGTERM)`.
- **Storage / USB**: parse `/proc/mounts` for mountpoints prefixed with `/mnt/`.
- **System Info**: read `uname()`, uptime via `clock_gettime(CLOCK_MONOTONIC, &ts)` (matching `user/wm_shell/wm_shell.c:40`; `/proc/uptime` does not exist in OS01's `procfs`), and `/proc/meminfo` (`MemTotal`, `MemAvailable`/`MemFree`).
- **Wallpapers**: enumerate `.jpg`/`.bmp`/`.ppm` under `/usr/share/wallpapers`.
- **Display Modes**: parse `setres -l` output (`WxH` list + active mode).
- **Network**: read IPv4 interface address via `syscall(SYS_getifaddr, 0, 0, 0)` (matching `user/ipaddr.c:8`, `libc/include/sys/syscall.h:75`), with graceful unavailable fallback when unconfigured or on host tests.

### 2.3 `user/settings/`
- `settings_cli.{h,c}`: `--socket`, `--probe`, `--width`, `--height`, `--scale`, `--seed`, `--dark|--light`, `--config`, `--section appearance|display|services|system`.
- `settings_model.{h,c}`: pure state machine for 4 sections, async command runner (`fork` + non-blocking pipe polled via `poll()` for `setscale`, `setres`, `bugreport`), reboot/poweroff confirmation dialog, snackbar feedback.
- `settings_layout.{h,c}`: pure-integer responsive geometry and hit testing across Wide / Compact / Mobile (`>= 44 dp` touch targets on Mobile).
- `settings_render.{h,c}`: M3 zero-float renderer using `libgui`/`libgfx` tokens and widgets.
- `settings_main.c`: single-threaded `poll()` WM client loop (idle infinite wait, 100 ms tick only while async job or snackbar active).

### 2.4 Build & Package Wiring
- Both `user/wm_shell/app.mk` and `user/settings/app.mk` reference shared sources via `APP_SHARED_SOURCES := common/desktop_config.c common/sys_service.c` (per `user/apps.mk:53,66`, never `../common/...` in `APP_SOURCES`). Because `user/Makefile:30` already passes `-Icommon` globally with CWD `user/`, no extra `-I../common` flag is added to `APP_CFLAGS`.
- `user/Makefile`: add `settings` to `USER_DYNAMIC_PROGRAMS` (builds automatically on both `x86_64-clang` and `aarch64-clang`, since `mk/profiles/aarch64-clang.mk` only excludes `netmodeltest`).
- `config/packages/desktop/recipe.json`: include `/bin/settings` alongside `/bin/wm_shell`, `/bin/files`, and `/bin/packages`.

## 3. Verification & Gates

1. `python3 scripts/audit_libc_api.py --audit`
2. `make PROFILE=x86_64-clang check-test-catalog check-scenarios` + hosttests: `test_gui6g_sys_service`, `test_gui6g_settings`, `test_shell_layout_and_apps`, `test_desktop_suite`, `test_desktop_wm_e2e`
3. Dual-arch (`x86_64-clang` & `aarch64-clang`) dynamic PIE builds of `settings.elf` and `wm_shell.elf`
4. `python3 tools/tests/audit_user_pie.py` on **both** `x86_64` (`--machine x86_64 --allow-dynamic`) and `aarch64` (`--machine aarch64 --allow-dynamic`) for `settings.elf` and `wm_shell.elf`
5. `config/packages/desktop/recipe.json` & `user/Makefile` sync check
6. Golden regression suite: `tools/tests/test_gui6g_golden.sh` (4-scene headless PPM manifest `tests/golden/gui6g/manifest.sha256`) plus zero regression on `tools/tests/test_gui_gallery_golden.sh`, `tools/tests/test_wm_m3_golden.sh`, and `tools/tests/test_shell_m3_golden.sh`.
