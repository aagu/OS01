# GUI Multi-Style Cursor Shapes Design Spec

**Date**: 2026-12-31
**Track**: GUI / Window Manager & Declarative UI
**Status**: Approved

---

## 1. Overview & Motivation

Currently, OS01 GUI mode only supports a single static arrow cursor (`libgfx/gfx_cursor_icon.{h,c}`, top-left hotspot `(0, 0)`), regardless of whether the pointer hovers over a text input, a clickable widget, or a window's bottom-right resize grip.

Meanwhile, the kernel display stack (`kernel/driver/fb.c`, `kernel/driver/virtio_gpu_pci.c`, `kernel/include/uapi/fb.h`) and `libgfx/gfx.c` (`gfx_cursor_set_image`) **already support arbitrary cursor bitmaps (up to `FB_CURSOR_MAX_SIZE = 64`) and arbitrary hotspots (`hot_x < width`, `hot_y < height`)**.

This spec introduces end-to-end multi-style cursor support purely in userland and host tooling, with **zero kernel ABI changes**, covering:
- **`libgfx`**: 9 system cursor shapes × 4 HiDPI scales (`100%/125%/150%/200%`) with per-shape hotspot metadata.
- **`libwm`**: `WM_CAP_CURSOR` capability negotiation and `WM_REQ_SET_CURSOR` (`0x0019`) protocol request.
- **`user/wm`**: Deterministic compositor cursor arbitration (SSD resize grip / buttons / active drags vs. client-requested cursor) across both VirtIO-GPU hardware cursor and software cursor fallback paths.
- **`libui`**: Automatic flag-driven cursor resolution (`UI_FLAG_TEXT_INPUT`, `UI_FLAG_INTERACTIVE`, `UI_FLAG_DISABLED`) plus explicit per-frame `ui_set_cursor()` override and `ui_wm_bridge` synchronization.
- **Apps & Remote Viewer**: `user/terminal`, `user/ui_gallery` (automatic via `libui`), and `tools/wm-viewer` (SDL2 host system cursor synchronization over TCP).

---

## 2. Cursor Shape Taxonomy

All layers share an identical 9-shape canonical integer mapping (`0..8`) so conversions are direct and auditable:

| Value | `libgfx` (`gfx_cursor_shape_t`) | `libwm` (`wm_cursor_shape_t`) | `libui` (`ui_cursor_t`) | SDL2 (`wm-viewer`) | Hotspot | Primary Usage |
|---|---|---|---|---|---|---|
| `0` | `GFX_CURSOR_ARROW` | `WM_CURSOR_ARROW` | `UI_CURSOR_ARROW` | `SDL_SYSTEM_CURSOR_ARROW` | Top-left `(0, 0)` | Default desktop, titlebar, non-interactive areas |
| `1` | `GFX_CURSOR_TEXT` | `WM_CURSOR_TEXT` | `UI_CURSOR_TEXT` | `SDL_SYSTEM_CURSOR_IBEAM` | Center | `ui_textfield`, `terminal` client area |
| `2` | `GFX_CURSOR_POINTER` | `WM_CURSOR_POINTER` | `UI_CURSOR_POINTER` | `SDL_SYSTEM_CURSOR_HAND` | Index fingertip | Clickable buttons, switches, chips, tabs, SSD buttons |
| `3` | `GFX_CURSOR_RESIZE_NWSE` | `WM_CURSOR_RESIZE_NWSE` | `UI_CURSOR_RESIZE_NWSE` | `SDL_SYSTEM_CURSOR_SIZENWSE` | Center | Window bottom-right resize grip (`WM_HIT_RESIZE_BR`) & active resize |
| `4` | `GFX_CURSOR_RESIZE_NESW` | `WM_CURSOR_RESIZE_NESW` | `UI_CURSOR_RESIZE_NESW` | `SDL_SYSTEM_CURSOR_SIZENESW` | Center | Reserved for top-right / bottom-left diagonal resize |
| `5` | `GFX_CURSOR_RESIZE_EW` | `WM_CURSOR_RESIZE_EW` | `UI_CURSOR_RESIZE_EW` | `SDL_SYSTEM_CURSOR_SIZEWE` | Center | Reserved for horizontal edge / split-pane resize |
| `6` | `GFX_CURSOR_RESIZE_NS` | `WM_CURSOR_RESIZE_NS` | `UI_CURSOR_RESIZE_NS` | `SDL_SYSTEM_CURSOR_SIZENS` | Center | Reserved for vertical edge / split-pane resize |
| `7` | `GFX_CURSOR_MOVE` | `WM_CURSOR_MOVE` | `UI_CURSOR_MOVE` | `SDL_SYSTEM_CURSOR_SIZEALL` | Center | Active window titlebar drag (`WM_INTERACT_MOVE` / `TEAROFF`) |
| `8` | `GFX_CURSOR_NOT_ALLOWED` | `WM_CURSOR_NOT_ALLOWED` | `UI_CURSOR_NOT_ALLOWED` | `SDL_SYSTEM_CURSOR_NO` | Center | Disabled interactive widgets (`UI_FLAG_DISABLED`) |

---

## 3. Layer-by-Layer Design

### 3.1 `libgfx`: Cursor Assets & Hotspot API

#### Files
- `libgfx/gfx_cursor_icon.h`
- `libgfx/gfx_cursor_icon.c` (generated)
- `tools/gen_cursor_icon.py`

#### Public API
Preserve existing `gfx_bitmap_argb8888_t`, `gfx_cursor_icon_get(void)`, and `gfx_cursor_icon_get_scaled(uint32_t scale_pct)` unchanged for backward compatibility (returning `GFX_CURSOR_ARROW`).

Add:
```c
typedef enum gfx_cursor_shape {
    GFX_CURSOR_ARROW       = 0,
    GFX_CURSOR_TEXT        = 1,
    GFX_CURSOR_POINTER     = 2,
    GFX_CURSOR_RESIZE_NWSE = 3,
    GFX_CURSOR_RESIZE_NESW = 4,
    GFX_CURSOR_RESIZE_EW   = 5,
    GFX_CURSOR_RESIZE_NS   = 6,
    GFX_CURSOR_MOVE        = 7,
    GFX_CURSOR_NOT_ALLOWED = 8,
    GFX_CURSOR_SHAPE_COUNT = 9
} gfx_cursor_shape_t;

typedef struct gfx_cursor_icon {
    uint16_t        width;
    uint16_t        height;
    uint16_t        hot_x;
    uint16_t        hot_y;
    const uint32_t *pixels;
} gfx_cursor_icon_t;

const gfx_cursor_icon_t *gfx_cursor_get(gfx_cursor_shape_t shape);
const gfx_cursor_icon_t *gfx_cursor_get_scaled(gfx_cursor_shape_t shape,
                                               uint32_t scale_pct);
```

- Invalid `shape` values (`>= GFX_CURSOR_SHAPE_COUNT`) safely fall back to `GFX_CURSOR_ARROW`.
- `scale_pct` maps `125 -> 125%`, `150 -> 150%`, `200 -> 200%`, all others -> `100%`.

#### Asset Generation (`tools/gen_cursor_icon.py`)
- **`ARROW`**: Retains the exact existing PNG pipeline from `libgfx/assets/cursor-arrow.png` and golden verification against `libgfx/assets/cursor-arrow-16x24.txt` (16×24, 20×30, 24×36, 32×48; hotspot `(0, 0)`). Zero regression to existing arrow appearance.
- **Other 8 shapes**: Procedurally rasterized in `tools/gen_cursor_icon.py` using pure Python stdlib (8×8 supersampled geometric coverage) with the exact same high-contrast dual-tone palette (`FILL_RGB = 0x1A1C1E`, `OUTLINE_RGB = 0xFDFCFF`) so cursors remain legible on both light and dark MD3 surfaces.
- **Dimensions**: `20×20` (100%), `25×25` (125%), `30×30` (150%), `40×40` (200%) — all strictly `<= FB_CURSOR_MAX_SIZE (64)` and compact (~113 KiB total `.rodata` for all 8 shapes × 4 scales).
- **Hotspot invariants**:
  - `ARROW`: `(0, 0)`.
  - `TEXT`, `RESIZE_NWSE`, `RESIZE_NESW`, `RESIZE_EW`, `RESIZE_NS`, `MOVE`, `NOT_ALLOWED`: exact geometric center `(width // 2, height // 2)`.
  - `POINTER`: index fingertip coordinates scaled proportionally (`hot_x = round(7 * width / 20)`, `hot_y = round(2 * height / 20)`), guaranteed `< width` and `< height`.
- `python3 tools/gen_cursor_icon.py --check` validates both `gfx_cursor_icon.c` and all hotspot/dimension invariants.

---

### 3.2 `libwm`: Protocol & Client API

#### `libwm/proto/wm.ipc`
1. Add capability flag:
   ```
   WM_CAP_CURSOR = 1 << 9,
   ```
2. Add cursor enum:
   ```
   enum wm_cursor_shape : u32 {
       WM_CURSOR_ARROW       = 0,
       WM_CURSOR_TEXT        = 1,
       WM_CURSOR_POINTER     = 2,
       WM_CURSOR_RESIZE_NWSE = 3,
       WM_CURSOR_RESIZE_NESW = 4,
       WM_CURSOR_RESIZE_EW   = 5,
       WM_CURSOR_RESIZE_NS   = 6,
       WM_CURSOR_MOVE        = 7,
       WM_CURSOR_NOT_ALLOWED = 8,
   }
   ```
3. Add request (default `transport=any`, allowed on both `unix` and `tcp`):
   ```
   req 0x0019 set_cursor [obj=surface, cap=WM_CAP_CURSOR] {
       enum wm_cursor_shape shape;
       zero u32 reserved;
   }
   ```
4. Regenerate generated wire/client/server headers and sources via `scripts/gen_ipc.py` and verify `--check`.

#### Client API (`libwm/include/wm/wm.h`, `libwm/src/wm_client.c`)
- `wm_connect()` / `wm_connect_fd()` include `WM_CAP_CURSOR` in `WM_REQ_HELLO.capabilities` (for both Unix and TCP transports).
- Add:
  ```c
  int wm_surface_set_cursor(wm_surface_t *surface, wm_cursor_shape_t shape);
  ```
- Validation & error handling:
  - Null `surface` or `shape > WM_CURSOR_NOT_ALLOWED` -> return `-1`, `errno = EINVAL`.
  - Server did not negotiate `WM_CAP_CURSOR` -> return `-1`, `errno = ENOTSUP`.
  - Client-side deduplication: `wm_surface_t` stores `wm_cursor_shape_t cursor_shape` (default `WM_CURSOR_ARROW`) and `bool cursor_sent`. If `surface->cursor_sent && surface->cursor_shape == shape`, return `0` without sending IPC.
  - Only update `cursor_shape` and `cursor_sent = true` after the frame is queued successfully.
- **Boundary guarantee**: `libwm.so` still links **only** `/lib/libc.so`.

---

### 3.3 `user/wm`: Compositor Arbitration, HW/SW Rendering & Dirty Tracking

#### Scene State & Arbitration (`user/wm/wm_scene.{h,c}`, `user/wm/wm_server.c`)
- Add `wm_cursor_shape_t client_cursor;` to `wm_window_t` (initialized to `WM_CURSOR_ARROW` in `wm_scene_create_window` / `wm_scene_create_layer_window`).
- Add helper `bool wm_scene_set_window_cursor(wm_scene_t *scene, wm_window_t *win, wm_cursor_shape_t shape);` returning `true` if the window's cursor changed.
- Add `wm_cursor_shape_t wm_scene_effective_cursor(const wm_scene_t *scene);` with strict priority order:
  1. **Active WM interaction** (prevents flicker during drags):
     - `WM_INTERACT_RESIZE` -> `WM_CURSOR_RESIZE_NWSE`
     - `WM_INTERACT_MOVE` or `WM_INTERACT_TEAROFF` -> `WM_CURSOR_MOVE`
     - `WM_INTERACT_CLOSE_PRESS`, `WM_INTERACT_MAX_PRESS`, `WM_INTERACT_MIN_PRESS` -> `WM_CURSOR_POINTER`
  2. **Active pointer grab**:
     - If `scene->pointer_grab_win != 0`, resolve that window and return `w->client_cursor` (fallback `WM_CURSOR_ARROW`).
  3. **Hit-test at `(scene->ptr_x, scene->ptr_y)`**:
     - `WM_HIT_RESIZE_BR` -> `WM_CURSOR_RESIZE_NWSE`
     - `WM_HIT_CLOSE_BTN`, `WM_HIT_MAX_BTN`, `WM_HIT_MIN_BTN` -> `WM_CURSOR_POINTER`
     - `WM_HIT_CLIENT` -> `hit_win->client_cursor`
     - `WM_HIT_TITLEBAR`, `WM_HIT_BORDER`, `WM_HIT_NONE` -> `WM_CURSOR_ARROW`
- `wm_server.c`:
  - Advertise `WM_CAP_CURSOR` in `handle_hello` whenever requested by client.
  - Wire `.on_set_cursor = handle_set_cursor` in `s_wm_req_ops`: locate window by `(client_idx, surface_id)` (send `WM_ERR_INVALID_OBJECT` if missing), update `client_cursor` via `wm_scene_set_window_cursor`.

#### Render State & Hotspot Clipping (`user/wm/wm_render.{h,c}`, `user/wm/wm_main.c`)
- Extend `wm_render_state_t`:
  ```c
  typedef struct wm_render_state {
      bool              has_prev_cursor;
      wm_irect_t        prev_cursor_rect;
      int32_t           prev_cursor_ptr_x;
      int32_t           prev_cursor_ptr_y;
      wm_cursor_shape_t prev_cursor_shape;
      uint32_t          prev_cursor_scale_pct;
      /* DISP-1A hardware cursor plane state */
      bool              hw_cursor_active;
      uint32_t          hw_cursor_scale_pct;
      uint32_t          hw_cursor_max_w;
      uint32_t          hw_cursor_max_h;
      wm_cursor_shape_t hw_cursor_shape;
      int32_t           hw_cursor_x;
      int32_t           hw_cursor_y;
  } wm_render_state_t;
  ```
- **Hotspot-aware software cursor**:
  - `cursor_rect_at(ptr_x, ptr_y, shape, scale_pct)`:
    `{ ptr_x - (int32_t)icon->hot_x, ptr_y - (int32_t)icon->hot_y, (int32_t)icon->width, (int32_t)icon->height }`.
  - `draw_cursor(...)` blits at `(ptr_x - (int32_t)icon->hot_x, ptr_y - (int32_t)icon->hot_y)` via `gfx_sprite_blit_argb()` (verified to clip negative `dx`/`dy` safely via `int64_t` `intersect_rect()`).
  - **Idle-loop repaint bug prevention**: Replace the raw `rs.prev_cursor_rect.x != srv.scene.ptr_x` check in `wm_main.c` with `wm_render_cursor_dirty(&srv, &rs)` comparing `(prev_cursor_ptr_x, prev_cursor_ptr_y, prev_cursor_shape, prev_cursor_scale_pct)` against current `(ptr_x, ptr_y, effective_shape, norm_scale)`.
  - Inside `wm_render_frame()`, trigger old+new cursor rect damage whenever position, shape, scale, or clamped rect changed.
- **Hardware cursor plane (`wm_render_enable_hw_cursor`, `wm_render_sync_hw_cursor`)**:
  - `wm_render_enable_hw_cursor()` stores `rs->hw_cursor_max_w = caps.max_cursor_w`, `rs->hw_cursor_max_h = caps.max_cursor_h`, and `rs->hw_cursor_shape = WM_CURSOR_ARROW`, and passes `icon->hot_x, icon->hot_y` to `gfx_cursor_set_image()`.
  - `upload_hw_cursor_icon(gfx, shape, scale_pct, max_w, max_h)` checks `icon->width <= max_w && icon->height <= max_h` (and `<= FB_CURSOR_MAX_SIZE`) before calling `gfx_cursor_set_image(gfx, icon->width, icon->height, icon->hot_x, icon->hot_y, icon->pixels)`.
  - `wm_render_sync_hw_cursor()` queries `want_shape = wm_scene_effective_cursor(scene)`; if `norm_scale != rs->hw_cursor_scale_pct || want_shape != rs->hw_cursor_shape`, re-uploads the new icon + hotspot. On failure, cleanly disables HW cursor and damages the SW cursor rect.

---

### 3.4 `libui`: Declarative Cursor Resolution & Bridge Sync

#### Files
- `libui/include/ui/ui.h`
- `libui/internal/ui_internal.h`
- `libui/src/ui_core.c`
- `libui/src/ui_state.c`
- `libui/src/ui_wm_bridge.c`

#### Core API & Automatic Flag-Driven Resolution
- Define `ui_cursor_t` in `libui/include/ui/ui.h` (`UI_CURSOR_ARROW = 0` .. `UI_CURSOR_NOT_ALLOWED = 8`).
- Add `ui_cursor_t desired_cursor;` and `bool cursor_override;` to `struct ui_ctx`, reset in `ui_begin_frame()` (`desired_cursor = UI_CURSOR_ARROW`, `cursor_override = false`).
- Add public API:
  ```c
  void        ui_set_cursor(ui_ctx_t *ctx, ui_cursor_t cursor);
  ui_cursor_t ui_get_cursor(const ui_ctx_t *ctx);
  ```
- **Centralized hit-test resolution (`ui_state_compute_cursor` in `libui/src/ui_state.c`)**:
  Because `ui_state.c:186` intentionally excludes `UI_FLAG_DISABLED` nodes from `hovered_id` (so disabled controls do not trigger hover state layers), automatic cursor resolution runs a dedicated read-only scan over `ctx->state_pool` at the end of `ui_end_frame()` (after `ui_state_sync_tree()`), skipped only if `ctx->cursor_override == true`:
  1. If `ctx->active_id != 0`, look up `active_id` in `state_pool`: if `last_seen_frame == ctx->frame_index` and `(e->flags & UI_FLAG_DISABLED) == 0`, return `(e->flags & UI_FLAG_TEXT_INPUT) ? UI_CURSOR_TEXT : UI_CURSOR_POINTER`. (Keeps `POINTER` while dragging a `ui_slider` even if pointer leaves the track.)
  2. If `ctx->pointer_x < 0 || ctx->pointer_y < 0`, return `UI_CURSOR_ARROW`.
  3. Scan all occupied `state_pool` entries with `last_seen_frame == ctx->frame_index`, `(e->flags & (UI_FLAG_INTERACTIVE | UI_FLAG_DISABLED)) != 0`, `modal_min_paint_order` check (`ctx->modal_min_paint_order == 0 || e->paint_order >= ctx->modal_min_paint_order`), and `ui_rect_contains(e->last_hit_rect, ctx->pointer_x, ctx->pointer_y)`. Pick the entry with the highest `paint_order`:
     - `(e->flags & UI_FLAG_DISABLED) != 0` -> `UI_CURSOR_NOT_ALLOWED`
     - `(e->flags & UI_FLAG_TEXT_INPUT) != 0` -> `UI_CURSOR_TEXT`
     - Otherwise (`UI_FLAG_INTERACTIVE`) -> `UI_CURSOR_POINTER`
  4. If no entry matches, return `UI_CURSOR_ARROW`.
- This automatically covers `ui_textfield` (`TEXT` / `NOT_ALLOWED`) and all interactive widgets (`ui_button`, `ui_icon_button`, `ui_switch`, `ui_checkbox`, `ui_radio`, `ui_slider`, `ui_chip`, `ui_list_item`, `ui_tabs`, `ui_nav_rail`, `ui_nav_bar`) with zero per-widget boilerplate, while still allowing custom containers (such as `UI_CARD` or custom canvases) to opt in via `ui_set_cursor()`.

#### WM Bridge (`libui/src/ui_wm_bridge.c`)
- Add `wm_cursor_shape_t last_cursor;` and `bool cursor_synced;` to `struct ui_wm_app`.
- In `present_frame()` (invoked by `ui_wm_app_step_once()`), immediately after `ui_end_frame()`:
  - Map `ui_get_cursor(app->ctx)` to `wm_cursor_shape_t`.
  - If `!app->cursor_synced || want_wm != app->last_cursor`, call `(void)wm_surface_set_cursor(app->surface, want_wm)` and update `last_cursor` / `cursor_synced`.
- On `WM_POINTER_LEAVE` in `on_wm_pointer()`: reset `app->last_cursor = WM_CURSOR_ARROW; app->cursor_synced = false;`.

---

### 3.5 Applications & Host Viewer

1. **`user/terminal/terminal_wm.c`**:
   - On `WM_POINTER_ENTER`, call `(void)wm_surface_set_cursor(surface, WM_CURSOR_TEXT)`.
   - On `WM_POINTER_LEAVE`, call `(void)wm_surface_set_cursor(surface, WM_CURSOR_ARROW)`.
2. **`user/ui_gallery`**:
   - Automatically gets `UI_CURSOR_TEXT` on `ui_textfield`, `UI_CURSOR_POINTER` on enabled controls, and `UI_CURSOR_NOT_ALLOWED` on disabled controls via `libui`.
3. **`tools/wm-viewer`**:
   - `wm_viewer_core.h`: add optional callback `void (*on_surface_cursor)(wm_viewer_core_t *core, uint32_t viewer_win_id, wm_cursor_shape_t shape, void *user_data);`.
   - `wm_viewer_core.c`: negotiate `WM_CAP_CURSOR` in `handle_hello`, store `wm_cursor_shape_t cursor_shape` per `viewer_surface_t`, handle `WM_REQ_SET_CURSOR` in `s_viewer_req_ops` and invoke `on_surface_cursor`.
   - `wm_viewer_sdl.c`:
     - Lazily create and cache `SDL_Cursor *sys_cursors[9]` via `SDL_CreateSystemCursor(...)` (destroyed at shutdown).
     - Track `wm_cursor_shape_t client_cursor` per `sdl_window_slot_t`.
     - Recompute and apply effective SDL cursor on `SDL_MOUSEMOTION`, `on_surface_cursor`, and resize drag:
       - Active resize drag or `WM_VIEWER_CHROME_HIT_RESIZE_BR` -> `RESIZE_NWSE`
       - `WM_VIEWER_CHROME_HIT_CLOSE` / `MAX` / `MIN` -> `POINTER`
       - `WM_VIEWER_CHROME_HIT_CLIENT` -> `slot->client_cursor`
       - Otherwise -> `ARROW`

---

## 4. Verification Plan

1. **Generator & IDL Consistency**:
   - `python3 tools/gen_cursor_icon.py --check`
   - `python3 scripts/gen_ipc.py --input libwm/proto/wm.ipc --header-dir libwm/include/wm --client-src libwm/src --server-src libwm/server --include-prefix wm/ --source-label libwm/proto/wm.ipc --check`
2. **Host Tests**:
   - `test_gfx_libgfx_suite`: verify all 9 shapes × 4 scales have non-NULL pixels, `width/height <= 64`, `hot_x < width`, `hot_y < height`, invalid shape fallback, and backward-compatible `gfx_cursor_icon_get_scaled`.
   - `test_wm_suite` & `test_wm_tcp`: verify `WM_CAP_CURSOR` negotiation, `WM_REQ_SET_CURSOR` round-trip, invalid shape rejection, client dedup, `wm_scene_effective_cursor()` priority, hotspot-offset SW cursor dirty tracking (including stationary non-zero hotspot zero-repaint check), and `wm_viewer_core` cursor callback over TCP.
   - `test_ui_core` & `test_ui_widgets`: verify `ui_set_cursor`/`ui_get_cursor` frame reset and override, `ui_textfield` hover -> `UI_CURSOR_TEXT`, disabled `ui_textfield` / `ui_button` hover -> `UI_CURSOR_NOT_ALLOWED`, enabled `ui_button`/`ui_slider` hover -> `UI_CURSOR_POINTER`, and modal overlay blocking background cursor.
3. **Dual-Arch & Library Audits**:
   - `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang lib` + `user/wm` + `user/terminal` + `user/ui_gallery`
   - `TMPDIR=/tmp make -j4 PROFILE=aarch64-clang lib` + `user/wm` + `user/terminal` + `user/ui_gallery`
   - Verify `libwm.so` `DT_NEEDED` contains only `/lib/libc.so`, and `libui.so` has zero floating-point symbols and strict 3-dep boundary.
