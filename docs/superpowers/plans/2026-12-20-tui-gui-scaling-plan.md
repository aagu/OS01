# Userland TUI & GUI HiDPI Scaling — Phased Implementation Plan

- **Date**: 2026-12-20
- **Spec**: `docs/superpowers/specs/2026-12-20-tui-gui-scaling-design.md` (Approved)
- **Branch**: `feat/tui-gui-scaling`
- **Commit Author**: `aagu <aaguisme@gmail.com>`

---

## Phase Breakdown & Commit Map

The work is split into **6 self-contained, bisect-clean commits** (each leaving dual-arch builds and `test-host` green):

1. **Commit 1 (`docs`)**: Design spec & phased implementation plan under `docs/superpowers/{specs,plans}/`.
2. **Commit 2 (`libwm` + `libgfx`)**: Pure-integer `wm_scale.h`, `wm_proto` v2 `WM_CAP_SCALE` extensions (`WM_REQ_SET_SCALE`, `WM_REQ_SET_BUFFER_SCALE`, `WM_EVT_OUTPUT_SCALE`), mechanical `.reserved` → `.scale_pct` initializer updates in `wm_server.c` / `test_gui_windowed.c` / `test_wm_client.c` (preserving bisectability), `libwm` client API (`wm_client_set_scale`, `wm_surface_set_buffer_scale`, `wm_surface_create_scaled`), and `libgfx` `gfx_sprite_blit_scaled()` + unit tests in `test_wm_proto.c` and `test_gfx_primitives.c`.
3. **Commit 3 (`tools` + `libgui` assets & HiDPI)**: Deterministic scaled assets (`tools/gen_cursor_icon.py` 16×24/20×30/24×36/32×48, `tools/gen_gfont.py` 15-size A8 font ladder), `libgui` logical/physical split (`platform.c`, `render.c`, `font.c`, `cursor_icon.c`), runtime `WM_EVT_OUTPUT_SCALE` two-phase reload, and scale tests in `test_gui_platform.c` / `test_gui_windowed.c`.
4. **Commit 4 (`user/wm`)**: Dual-coordinate `wm_scene_t` (`phys_w/h`, `screen_w/h`, `phys_ptr_x/y`, `ptr_x/y`), `wm_main.c` CLI `--scale` / `OS01_SCALE` / physical mouse accumulation, `wm_server.c` commit-size reconciliation & `WM_REQ_SET_SCALE` / `WM_REQ_SET_BUFFER_SCALE` / `WM_EVT_OUTPUT_SCALE` broadcast, `wm_render.c` physical SSD + scaled cursor + `gfx_sprite_blit_scaled` fallback, `Ctrl+Alt+=/-/0` hotkeys, and scale tests in `test_wm_compositor.c` / `test_wm_client.c`.
5. **Commit 5 (`user/terminal`)**: Deterministic PSF2 font generator `tools/gen_term_fonts.py` (`10×20`, `12×24`, `16×32`), `$(OBJ_CPY)` embedding in `user/terminal/app.mk` (`APP_EXTRA_OBJS`), `OSC 701;scale=...` parser in `terminal_core.c`, fullscreen `/tmp/terminal-tty1.sock` control socket + `terminal_display_set_scale()`, windowed `WM_CAP_SCALE` + `Ctrl+Shift+=/-/0` local zoom + physical selection hit-testing, and scale tests in `test_terminal_{core,display,render,wm}.c`.
6. **Commit 6 (`user/setscale` + desktop package recipe + E2E)**: Unified `/bin/setscale` CLI tool (`user/setscale/{setscale.c,app.mk}`), `config/packages/desktop/recipe.json` packaging entry, `hosttests/cases/test_setscale.c` + `hosttests/mk/display.mk` + `config/test-scenarios.json` + `regen-test-catalog`, and headless QEMU E2E verification (`x86_64` & `aarch64`).

---

## Detailed Task Steps

### Phase 1 — Shared Scale Primitives, `wm_proto` v2 Extensions, and `libgfx` Scaled Blit

1. **`libwm/include/wm/wm_scale.h`** (new):
   - Define `WM_SCALE_PCT_100` (`100u`), `WM_SCALE_PCT_125` (`125u`), `WM_SCALE_PCT_150` (`150u`), `WM_SCALE_PCT_200` (`200u`).
   - Implement pure-integer `static inline` helpers: `wm_scale_is_valid`, `wm_scale_index`, `wm_scale_parse`, `wm_scale_step`, `wm_scale_step_n`, `wm_scale_to_phys_u32`, `wm_scale_to_phys_i32`, `wm_scale_to_logical_floor_u32`, `wm_scale_to_logical_round_u32`, `wm_scale_to_logical_i32`, and `wm_scale_rect_to_phys`.
   - Update **`libwm/Makefile`**: add `$(LIBWM_DIR)/include/wm/wm_scale.h` to all header prerequisites (lines 78, 87, 96, 104) and `install:` target (lines 115–116).
2. **`libwm/include/wm/wm_proto.h`** + **bisect-safe caller updates**:
   - Add `#define WM_CAP_SCALE (1u << 4)`.
   - Add `WM_REQ_SET_SCALE = 0x0010u`, `WM_REQ_SET_BUFFER_SCALE = 0x0011u`, `WM_EVT_OUTPUT_SCALE = 0x010Cu`.
   - Rename `wm_evt_welcome_t.reserved` → `uint32_t scale_pct` (size remains 24 bytes).
   - Add `wm_req_set_scale_t` (8B), `wm_req_set_buffer_scale_t` (8B), `wm_evt_output_scale_t` (24B) with `_Static_assert` checks.
   - **Update all 3 existing `.reserved` designated initializers in the same commit** so Commit 2 builds cleanly:
     - `user/wm/wm_server.c:1065` (`.reserved = 0` → `.scale_pct = 0u`)
     - `hosttests/cases/test_gui_windowed.c:194` (`.reserved = 0u` → `.scale_pct = 0u`)
     - `hosttests/cases/test_wm_client.c:104` (`.reserved = 0u` → `.scale_pct = 0u`)
3. **`libwm/include/wm/wm.h` & `libwm/src/{wm_client.c,wm_surface.c}`**:
   - Add `uint32_t scale_pct` to `wm_screen_info_t`, `on_output_scale` to `wm_callbacks_t`.
   - Auto-advertise `WM_CAP_SCALE` in `wm_connect()` iff `callbacks && callbacks->on_output_scale != NULL`.
   - Normalize `screen_info.scale_pct = (welcome.scale_pct != 0u) ? welcome.scale_pct : 100u`.
   - Implement `wm_client_set_scale(client, scale_pct)`, `wm_surface_set_buffer_scale(surface, scale_pct)`, `wm_surface_create_scaled(client, logical_w, logical_h, scale_pct, flags, title)`.
   - Handle `WM_EVT_OUTPUT_SCALE` in `wm_client.c` `dispatch_frame()`, updating cached `client->screen_info.{scale_pct, width, height}` before invoking `callbacks.on_output_scale`.
4. **`libgfx/gfx.h` & `libgfx/sprite.c`**:
   - Add `gfx_sprite_blit_scaled(h, dst_x, dst_y, dst_w, dst_h, src, src_stride, src_w, src_h)` with 64-bit integer nearest-neighbor sampling strictly clipped to `h->clip ∩ view`, plus exact 2× integer fast path (`dst_w == 2*src_w && dst_h == 2*src_h`).
5. **Host tests** (extending existing test suites rather than creating redundant standalone binaries; keeps test-catalog churn minimal):
   - Extend `hosttests/cases/test_wm_proto.c` with `wm_scale.h` conversion/adjacency/overflow tests and new `WM_CAP_SCALE` / `WM_REQ_SET_SCALE` / `WM_REQ_SET_BUFFER_SCALE` / `WM_EVT_OUTPUT_SCALE` framing tests.
   - Extend `hosttests/cases/test_gfx_primitives.c` with `gfx_sprite_blit_scaled` (1×, 1.25×, 1.5×, 2× fast path, partial clip invariance) and `gfx_draw_glyph` `mask_stride == 2` tests.

**Gate**:
```bash
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang lib
TMPDIR=/tmp make -j4 PROFILE=aarch64-clang lib
for c in test_wm_proto test_wm_client test_wm_compositor test_gui_windowed test_gfx_primitives; do
  TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case CASE=$c
done
```

---

### Phase 2 — Scaled Assets (`gen_cursor_icon.py`, `gen_gfont.py`) & `libgui` Native HiDPI

1. **`tools/gen_cursor_icon.py` & `libgui/src/cursor_icon.c` & `libgui/include/gui/gui_resource.h`**:
   - Extend `gen_cursor_icon.py` to generate 4 ARGB8888 cursor bitmaps (`16×24`, `20×30`, `24×36`, `32×48`) from `libgui/assets/cursor-arrow.png` and keep `--check` green.
   - Add `const gui_bitmap_argb8888_t *gui_cursor_icon_get_scaled(uint32_t scale_pct);` (keeping `gui_cursor_icon_get()` as 100% wrapper).
2. **`tools/gen_gfont.py` & `libgui/src/{font_builtin.c,font.c}` & `libgui/include/gui/gui_resource.h`**:
   - Extend `gen_gfont.py --c-builtin` to emit the 15 deduplicated ASCII A8 font sizes `{12, 14, 15, 16, 18, 20, 21, 24, 25, 28, 30, 32, 36, 40, 48}` and a `g_gui_builtin_fonts_scaled[4][5]` pointer table; verify `--check`.
   - Implement `gui_font_get_builtin_scaled(role, scale_pct)`, `gui_builtin_ascii_glyph_scaled(role, scale_pct, cp, out)`, and `gui_font_measure_text_scaled(role, fallback, scale_pct, text)`.
3. **`libgui/include/gui/gui_platform.h` & `libgui/internal/gui_platform_private.h` & `libgui/src/{platform.c,render.c,layout.c}`**:
   - Add `uint32_t scale_pct` to `gui_config_t` (0 = auto), plus `gui_platform_get_scale`, `gui_platform_get_phys_width`, `gui_platform_get_phys_height`.
   - Store `scale_pct`, `phys_w`, `phys_h` in `struct gui_platform`; keep `width`, `height` logical.
   - In `gui_platform_create()` (`GUI_MODE_WINDOWED`): call `wm_connect()` first (with `wm_on_output_scale` callback), resolve `scale_pct`, compute `phys_w/phys_h` & `canvas_bytes` (validated against `GUI_SURFACE_BUDGET_BYTES`), then call `wm_surface_create_scaled()` and `mmap(shadow_canvas)`.
   - Update `gui_platform_get_pixel()` to check `[0, phys_w) × [0, phys_h)` and index with stride `phys_w`.
   - In `gui_render_frame()` (`render.c`): convert logical `render_dirty[]` → physical `dirty_rects[]` via `wm_scale_rect_to_phys`, set `gui_raster_target_t` to `(phys_w, phys_h, stride=phys_w)`, scale widget rects/borders/radii/shadows/padding and fetch fonts via `gui_font_get_builtin_scaled()`, and draw `ONSCREEN`/`OFFSCREEN` cursor with `gui_cursor_icon_get_scaled()`.
   - In `platform.c` flush paths: update `wm_copy_rect`, `wm_surface_damage`, and `ONSCREEN` stripe uploader to operate on physical `phys_w`, `phys_h`, and physical `dirty_rects[]`.
   - In `platform.c` `gui_platform_step()`: handle `wm_pending_scale` (coalesced with `wm_pending_configure` if both set) via rollback-safe two-phase `shadow_canvas` + `wm_surface_resize` + `wm_surface_set_buffer_scale` swap, marking full layout + redraw dirty.
   - Update `layout.c` text-sizing calls to use `gui_font_measure_text_scaled(..., platform->scale_pct)`.
4. **Host tests**:
   - Extend `hosttests/cases/test_gui_platform.c` and `hosttests/cases/test_gui_windowed.c` to verify 125/150/200% offscreen rendering, physical `gui_platform_get_pixel`, scaled text measurement, and live `WM_EVT_OUTPUT_SCALE` reload.
   - Run all `test_gui_*` cases to verify zero 100%-scale regression.

**Gate**: `python3 tools/gen_cursor_icon.py --check && python3 tools/gen_gfont.py --check` + targeted `test_gui_*` hosttests + dual-arch `make lib`.

---

### Phase 3 — `user/wm` Dual-Coordinate Compositor & Runtime Scale Switching

1. **`user/wm/wm_scene.h` & `user/wm/wm_scene.c`**:
   - Add `phys_w`, `phys_h`, `scale_pct`, `phys_ptr_x`, `phys_ptr_y` to `wm_scene_t`; add `on_scale_request` callback to `wm_scene_ops_t`.
   - Add `wm_scene_init_scaled(scene, phys_w, phys_h, scale_pct, ops, ops_ctx)` (keeping `wm_scene_init` as 100% wrapper).
   - Add `wm_scene_handle_pointer_phys(scene, phys_x, phys_y, buttons, changed, wheel)` and `wm_scene_set_scale(scene, new_scale_pct)` (recomputes logical `screen_w/h`, cancels active interact mode, re-clamps all windows to logical screen bounds, recomputes `ptr_x/y`, marks full physical damage).
   - Add `wm_scene_damage_logical()` and `wm_scene_damage_buffer()` helpers (converting to physical damage rects clamped to `phys_w × phys_h`).
   - Add `Ctrl+Alt+=`, `Ctrl+Alt+-`, `Ctrl+Alt+0` hotkeys in `wm_scene_handle_key()` (even under keyboard grab).
2. **`user/wm/wm_server.h` & `user/wm/wm_server.c`**:
   - Add `uint32_t buffer_scale_pct` to `wm_shm_slot_t` and `uint32_t pending_buffer_scale_pct` to `wm_win_shm_state_t` (default `100`).
   - Update `handle_hello` to negotiate `WM_CAP_SCALE` and populate `welcome.scale_pct` (and logical `screen_width/height`).
   - Handle `WM_REQ_SET_SCALE` (local `AF_UNIX` only; reject TCP with `WM_ERR_PERMISSION`) → call `wm_server_set_scale(srv, new_scale_pct)`.
   - Handle `WM_REQ_SET_BUFFER_SCALE` → validate `wm_scale_is_valid`, store `wst->pending_buffer_scale_pct`.
   - Update `handle_commit`: latch `active->buffer_scale_pct`, reconcile `(active->width, active->height)` against `win->content_w/h` without 1px drift, and use `wm_scene_damage_logical` for full-surface damage / `wm_scene_damage_buffer` for partial damage.
   - Implement `wm_server_set_scale()`: calls `wm_scene_set_scale()`, broadcasts `WM_EVT_OUTPUT_SCALE` to `WM_CAP_SCALE` clients, and emits `WM_EVT_CONFIGURE` for mapped windows that were clamped or belong to `WM_CAP_SCALE` clients.
3. **`user/wm/wm_render.c` & `user/wm/wm_main.c`**:
   - `wm_render.c`: bump `WM_GLYPH_MAX_DIM` and `WM_CURSOR_MAX_DIM` to `64u`; render SSD and occlusion rects in physical coordinates via `wm_scale_rect_to_phys`; draw titlebar text via `gui_builtin_ascii_glyph_scaled`; draw cursor at `(phys_ptr_x, phys_ptr_y)` via `gui_cursor_icon_get_scaled`; use 1:1 `gfx_sprite_blit` when `slot->width == pcr.w && slot->height == pcr.h` and `gfx_sprite_blit_scaled` otherwise.
   - `wm_main.c`: parse `--scale <pct>` (and fallback to `OS01_SCALE`), update `drain_mouse()` to accumulate from `phys_ptr_x/y` clamped to `phys_w/phys_h` and call `wm_scene_handle_pointer_phys()`, update cursor-dirty comparison (`wm_main.c:563-565`) to compare `rs.prev_cursor_rect.{x,y}` against `phys_ptr_x/y`, and add `scale_pct`, `phys_w`, `phys_h` to `write_probe_state()`.
4. **Host tests**:
   - Extend `hosttests/cases/test_wm_compositor.c` and `hosttests/cases/test_wm_client.c` to test `WM_CAP_SCALE`, live scale switch, window clamping, commit-size reconciliation at 125%/150%/200%, TCP `WM_ERR_PERMISSION`, and `Ctrl+Alt+=/-/0` hotkeys.

**Gate**: `test_wm_compositor`, `test_wm_client`, `test_wm_tcp` pass + dual-arch `user/wm` builds cleanly.

---

### Phase 4 — Userland TUI Scaling (`/bin/terminal` Fullscreen + Windowed)

1. **`tools/gen_term_fonts.py`** (new):
   - Generate `user/terminal/terminal_font_10x20.psf`, `terminal_font_12x24.psf`, and `terminal_font_16x32.psf` (PSF2, 128 ASCII glyphs, deterministic binarization from DejaVu Sans Mono / Liberation Mono) with `--check` mode.
2. **`user/terminal/app.mk` & `user/terminal/terminal_fonts.{h,c}`**:
   - Embed the 3 new PSF2 files via the exact existing `$(OBJ_CPY)` + `TERM_FONT_OBJCOPY_FLAGS` rule in `user/terminal/app.mk:10-20`, adding `$(OBJ_DIR)/terminal/terminal_font_10x20.o`, `terminal_font_12x24.o`, and `terminal_font_16x32.o` to `APP_EXTRA_OBJS`.
   - Reference the generated linker symbols `_binary_terminal_font_{10x20,12x24,16x32}_psf_{start,end}` (alongside existing `_binary_terminal_font_psf_{start,end}`) in `term_font_for_scale(uint32_t scale_pct)`.
3. **`user/terminal/terminal_core.h` & `user/terminal/terminal_core.c`**:
   - Extend `CS_OSC` header matcher (`terminal_core.c:558-571`) to recognize both 3-byte `"52;"` and 4-byte `"701;"` inside existing `uint8_t osc_hdr[4]` (`terminal_core.h:78`).
   - Parse `scale=<100|125|150|200|up|down|reset>` payload and invoke `on_scale_request` callback.
4. **Fullscreen `/bin/terminal` (`user/terminal/terminal.c`, `terminal_display.{h,c}`, `terminal_render.c`)**:
   - Parse `--scale <pct>`, `--ctl-socket <path>` (default `/tmp/terminal-tty1.sock`), and `OS01_SCALE`.
   - Implement `terminal_display_set_scale()` atomic transaction (font switch → `term_core_resize` with rollback on ENOMEM → full clear/dirty/present → `TIOCSWINSZ`).
   - Add non-blocking `AF_UNIX` control socket listener (`0600`, `unlink` on startup/exit) as 3rd `pollfd` in `terminal.c` handling `get\n` and `scale <arg>\n`.
   - Scale underline cursor height (`1px` for `font->height <= 16`, `2px` for `font->height > 16`) in `terminal_render.c`.
5. **Windowed `/bin/terminal --windowed` (`user/terminal/terminal_wm.{h,c}`, `terminal_wm_render.c`)**:
   - Register `on_output_scale` callback (enabling `WM_CAP_SCALE`).
   - Track `wm_scale_pct` + `local_zoom_steps` (`Ctrl+Shift+=`, `Ctrl+Shift+-`, `Ctrl+Shift+0`), allocate physical SHM buffers with `wm_surface_set_buffer_scale(surface, wm_scale_pct)`, update pointer-to-cell hit-testing with `wm_scale_to_phys_i32`, and wire `OSC 701;scale=...` to local zoom.
   - Scale underline cursor height in `terminal_wm_render.c`.
6. **Host tests**:
   - Extend `hosttests/cases/test_terminal_core.c`, `test_terminal_display.c`, `test_terminal_render.c`, and `test_terminal_wm.c`.

**Gate**: `python3 tools/gen_term_fonts.py --check` + `test_terminal_*` hosttests + dual-arch `user/terminal` build.

---

### Phase 5 — Unified `/bin/setscale` CLI & v2 Desktop Package Wiring

1. **`user/setscale/setscale.c` & `user/setscale/app.mk`** (new):
   - Implement `setscale` CLI (`get`, `<100|125|150|200|up|down|reset>`, `--wm`, `--tty`, `--all`, `--osc`, `--socket`, `--ctl-socket`).
   - Link against `libwm` + `libc` (same pattern as `user/wm_demo/app.mk`).
   - Note: `user/apps.mk:4` auto-discovers `user/*/app.mk` and `config/rootfs.mk:9-10` auto-expands `USER_PROGRAMS`, so no manual edits to `user/apps.mk`, `config/rootfs.mk`, or `mk/components/image.mk` are needed.
2. **v2 Package Recipe (Required)**:
   - Add `{"from": "artifact/setscale.elf", "mode": "0755", "path": "/bin/setscale"}` to **`config/packages/desktop/recipe.json`** (lines 12–43, alongside `/bin/terminal` and `/bin/wm`).
3. **Host test & catalog registration**:
   - Add `hosttests/cases/test_setscale.c` (CLI argument parsing, target dispatch, mock WM/TTY socket responses).
   - Add build/link rule in **`hosttests/mk/display.mk`** (mirroring `test_setres`).
   - Add scenario entry in **`config/test-scenarios.json`**.
   - Regenerate the test catalog & registry via **`TMPDIR=/tmp make PROFILE=x86_64-clang regen-test-catalog`** (which runs `tools/tests/scan_tests.py --emit` and `qemutests/scenario_catalog.py --check`).

**Gate**: `make PROFILE=x86_64-clang check-test-catalog`, `test_setscale`, `audit_libc_api.py --audit`, `audit_user_pie.py` on `setscale`, `wm`, `terminal`.

---

### Phase 6 — Dual-Arch Build, Full Host Test Suite, and Headless QEMU E2E

1. **Generator & static audits**:
   ```bash
   python3 tools/gen_term_fonts.py --check
   python3 tools/gen_gfont.py --check
   python3 tools/gen_cursor_icon.py --check
   python3 scripts/audit_libc_api.py --audit
   ```
2. **Host test suite**:
   ```bash
   TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog test-host HOST_TEST_JOBS=4
   ```
3. **Dual-arch userland builds** (note: if sandbox Clang 14 hits C23 syntax in unrelated `user/tetris/tetris.c`, build all scaling targets explicitly and document Clang 16+ for full disk image):
   ```bash
   TMPDIR=/tmp make -j4 PROFILE=x86_64-clang lib
   TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=rpi5 lib
   # Build wm, terminal, setscale, desktop, monitor, wm_gui_app on both x86_64-clang and aarch64-clang
   ```
4. **Headless QEMU E2E verification**:
   - Boot desktop image at `1280×720` (or default resolution), run:
     - Fullscreen `/bin/terminal`: `/bin/setscale --tty 150`, verify `ok 150 ...`; `/bin/setscale --tty 200`, verify `ok 200 ...`; `/bin/setscale --tty 100`.
     - Windowed GUI: `/bin/wm --scale 150 --probe scale --exec "/bin/terminal --windowed"`, verify probe `scale_pct=150`, run `/bin/setscale --wm 200` and `/bin/setscale --wm 100`, verify live scale transition without crash or client disconnect.
5. **Patch series export**:
   - Export clean `git format-patch` series with `APPLY.md` (`git am`, generator checks, dual-arch verification commands, and RPi 5 live test instructions).
