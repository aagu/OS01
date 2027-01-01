# GUI Multi-Style Cursor Shapes Implementation Plan

**Spec**: `docs/superpowers/specs/2026-12-31-gui-cursor-shapes-design.md`
**Branch**: `feat/gui-cursor-shapes`
**Date**: 2026-12-31

---

## Commit Breakdown

### Commit 1: `docs(gui): add multi-style cursor shapes design spec and implementation plan`
- Add `docs/superpowers/specs/2026-12-31-gui-cursor-shapes-design.md`.
- Add `docs/superpowers/plans/2026-12-31-gui-cursor-shapes.md`.

### Commit 2: `feat(libgfx): add 9 system cursor shapes with HiDPI assets and hotspot API`
- **`libgfx/gfx_cursor_icon.h`**:
  - Preserve `gfx_bitmap_argb8888_t`, `gfx_cursor_icon_get()`, `gfx_cursor_icon_get_scaled()`.
  - Add `gfx_cursor_shape_t` (`0..8`, `GFX_CURSOR_SHAPE_COUNT = 9`) and `gfx_cursor_icon_t` (`width`, `height`, `hot_x`, `hot_y`, `pixels`).
  - Declare `gfx_cursor_get(shape)` and `gfx_cursor_get_scaled(shape, scale_pct)`.
- **`tools/gen_cursor_icon.py`** & **`libgfx/gfx_cursor_icon.c`** (regenerated):
  - Keep `ARROW` generation from `libgfx/assets/cursor-arrow.png` and `libgfx/assets/cursor-arrow-16x24.txt` golden check intact.
  - Add pure-stdlib 8×8 supersampled geometric rasterizer for the other 8 shapes (`TEXT`, `POINTER`, `RESIZE_NWSE`, `RESIZE_NESW`, `RESIZE_EW`, `RESIZE_NS`, `MOVE`, `NOT_ALLOWED`) at `20×20` (100%), `25×25` (125%), `30×30` (150%), `40×40` (200%) using `#1A1C1E` fill and `#FDFCFF` outline.
  - Emit `gfx_cursor_icons[GFX_CURSOR_SHAPE_COUNT][4]` table + `gfx_cursor_get()` / `gfx_cursor_get_scaled()` in `libgfx/gfx_cursor_icon.c`.
  - Validate `width/height <= 64` and `hot_x < width && hot_y < height` in `--check` mode.
- **Verification**:
  - `python3 tools/gen_cursor_icon.py --check`
  - Add unit test in `hosttests/cases/test_gfx_libgfx_suite.c` verifying all 9 shapes × 4 scales, hotspot bounds, invalid-shape fallback, and legacy API parity.

### Commit 3: `feat(libwm): add WM_CAP_CURSOR and WM_REQ_SET_CURSOR protocol support`
- **`libwm/proto/wm.ipc`**:
  - Add `WM_CAP_CURSOR = 1 << 9` to `flags wm_cap_flags`.
  - Add `enum wm_cursor_shape : u32` (`0..8`).
  - Add `req 0x0019 set_cursor [obj=surface, cap=WM_CAP_CURSOR] { enum wm_cursor_shape shape; zero u32 reserved; }`.
- **Codegen**:
  - Run `python3 scripts/gen_ipc.py --input libwm/proto/wm.ipc --header-dir libwm/include/wm --client-src libwm/src --server-src libwm/server --include-prefix wm/ --source-label libwm/proto/wm.ipc`.
  - Verify `--check` passes.
- **`libwm/include/wm/wm.h`**, **`libwm/internal/wm_internal.h`**, **`libwm/src/wm_client.c`**:
  - Include `WM_CAP_CURSOR` in `WM_REQ_HELLO.capabilities` for both Unix and TCP connections.
  - Add `cursor_shape` / `cursor_sent` dedup state to `struct wm_surface` in `libwm/internal/wm_internal.h`.
  - Implement `wm_surface_set_cursor(wm_surface_t *surface, wm_cursor_shape_t shape)` with `EINVAL` / `ENOTSUP` checks and dedup.
- **Verification**:
  - Verify `libwm.so` `DT_NEEDED` contains only `/lib/libc.so`.
  - Add protocol codec & capability tests in `hosttests/cases/test_wm_suite.c`.

### Commit 4: `feat(wm): arbitrate SSD/client cursor shapes across HW and SW cursor paths`
- **`user/wm/wm_scene.{h,c}`**:
  - Add `wm_cursor_shape_t client_cursor` to `wm_window_t` (initialized to `WM_CURSOR_ARROW`).
  - Add `wm_scene_set_window_cursor()` and `wm_scene_effective_cursor()` implementing strict priority (active interact > pointer grab > SSD hit-zone > client cursor > default).
- **`user/wm/wm_server.c`**:
  - Negotiate `WM_CAP_CURSOR` in `handle_hello()`.
  - Implement `handle_set_cursor()` and wire `.on_set_cursor` in `s_wm_req_ops`.
- **`user/wm/wm_render.{h,c}`** & **`user/wm/wm_main.c`**:
  - Track `prev_cursor_ptr_x`, `prev_cursor_ptr_y`, `prev_cursor_shape`, `prev_cursor_scale_pct`, `hw_cursor_shape`, `hw_cursor_max_w`, `hw_cursor_max_h` in `wm_render_state_t`.
  - Add `wm_render_cursor_dirty()` and switch `wm_main.c` to use it (preventing stationary non-zero-hotspot repaint loops).
  - Update `cursor_rect_at()`, `draw_cursor()`, `upload_hw_cursor_icon()`, `wm_render_enable_hw_cursor()`, `wm_render_sync_hw_cursor()`, and `wm_render_frame()` to use `gfx_cursor_get_scaled()` with hotspot offsets.
- **Stub & Fixture Updates**:
  - Update **`hosttests/cases/wm_render_fixture.c`** and **`tools/tests/wm_m3_golden_runner.c`** to also provide `gfx_cursor_get()` and `gfx_cursor_get_scaled()` stubs alongside `gfx_cursor_icon_get*`.
- **Verification**:
  - Add scene arbitration & hotspot SW cursor dirty tests in `hosttests/cases/test_wm_suite.c`.
  - Run `test_wm_m3_ssd_render` and `test_wm_suite`.

### Commit 5: `feat(libui): add automatic flag-driven cursor resolution and wm_bridge sync`
- **`libui/include/ui/ui.h`**:
  - Add `ui_cursor_t` (`0..8`), `ui_set_cursor()`, and `ui_get_cursor()`.
- **`libui/internal/ui_internal.h`**, **`libui/src/ui_core.c`**, **`libui/src/ui_state.c`**:
  - Add `desired_cursor` and `cursor_override` to `struct ui_ctx`, reset in `ui_begin_frame()`.
  - Implement `ui_state_compute_cursor(const ui_ctx_t *ctx)` in `ui_state.c` handling `active_id`, `UI_FLAG_DISABLED` -> `UI_CURSOR_NOT_ALLOWED`, `UI_FLAG_TEXT_INPUT` -> `UI_CURSOR_TEXT`, `UI_FLAG_INTERACTIVE` -> `UI_CURSOR_POINTER`, respecting `modal_min_paint_order` and `paint_order`.
  - Invoke in `ui_end_frame()` after `ui_state_sync_tree()` unless `cursor_override` is set.
- **`libui/src/ui_wm_bridge.c`**:
  - Sync `ui_get_cursor(app->ctx)` to `wm_surface_set_cursor()` inside `present_frame()` with dedup; reset cache on `WM_POINTER_LEAVE`.
- **Verification**:
  - Add tests in `hosttests/cases/test_ui_core.c` and `hosttests/cases/test_ui_widgets.c` covering `ui_textfield` (`TEXT` / `NOT_ALLOWED`), `ui_button` / `ui_slider` (`POINTER` / `NOT_ALLOWED`), modal blocking, and explicit `ui_set_cursor()` override.

### Commit 6: `feat(gui): wire terminal I-beam cursor and wm-viewer SDL2 system cursor sync`
- **`user/terminal/terminal_wm.c`**:
  - Set `WM_CURSOR_TEXT` on `WM_POINTER_ENTER`, reset to `WM_CURSOR_ARROW` on `WM_POINTER_LEAVE`.
- **`tools/wm-viewer/wm_viewer_core.{h,c}`**:
  - Add `on_surface_cursor` callback to `wm_viewer_callbacks_t`.
  - Negotiate `WM_CAP_CURSOR` in `handle_hello()`, store `cursor_shape` on `viewer_surface_t`, implement `handle_set_cursor()` in `s_viewer_req_ops`.
- **`tools/wm-viewer/wm_viewer_sdl.c`**:
  - Cache `SDL_Cursor *sys_cursors[9]` via `SDL_CreateSystemCursor()`, destroy on shutdown.
  - Track `client_cursor` per `sdl_window_slot_t`, update active SDL cursor on `SDL_MOUSEMOTION`, `on_surface_cursor`, and resize drags (`RESIZE_NWSE` on resize grip/drag, `POINTER` on titlebar buttons, `client_cursor` on client area, `ARROW` elsewhere).
- **Verification**:
  - Extend `hosttests/cases/test_wm_tcp.c` to verify `WM_CAP_CURSOR` + `WM_REQ_SET_CURSOR` over TCP through `wm_viewer_core`.

---

## Final Gate Checklist

- `python3 tools/gen_cursor_icon.py --check`
- `python3 scripts/gen_ipc.py --input libwm/proto/wm.ipc --header-dir libwm/include/wm --client-src libwm/src --server-src libwm/server --include-prefix wm/ --source-label libwm/proto/wm.ipc --check`
- Targeted & full `test-host` (`test_gfx_libgfx_suite`, `test_wm_suite`, `test_wm_m3_ssd_render`, `test_wm_tcp`, `test_ui_core`, `test_ui_widgets`, plus `check-test-catalog`)
- Dual-arch builds (`x86_64-clang` and `aarch64-clang`): `lib`, `user/wm`, `user/terminal`, `user/ui_gallery`
- Dynamic-library audits (`libwm.so` `DT_NEEDED`, `libui.so` zero-FP & 3-dep audit)
- Export `git format-patch` archive + `APPLY.md`
