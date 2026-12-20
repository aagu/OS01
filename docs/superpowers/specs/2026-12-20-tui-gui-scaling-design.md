# Userland TUI & GUI HiDPI Scaling Design Spec

- **Date**: 2026-12-20
- **Status**: Approved
- **Scope**: Userland TUI (`/bin/terminal` fullscreen + windowed), GUI Compositor (`user/wm`), Protocol & Client Library (`libwm`), 2D Graphics Primitives (`libgfx`), Native UI Toolkit (`libgui`), and Unified Runtime Control CLI (`/bin/setscale`).
- **Out of Scope**: Kernel framebuffer console (`kernel/tty/console.c`, `kernel/core/printk.c`), kernel `/dev/fb` or `/dev/gfx0` ioctl ABI, UEFI GOP/bootloader (`boot/uefi/`).

---

## 1. Motivation & Hardware Context

On Raspberry Pi 5 paired with a 7-inch `1024×600` physical display whose EDID/GOP does not advertise `1024×600`, firmware and OS01 fall back to the nearest standard mode **`1280×720`** (hardware-downscaled ~0.8× by the display panel controller).

At 1:1 pixel density on `1280×720` over a 7-inch panel:
- Fullscreen & windowed `/bin/terminal` uses an `8×16` PSF2 font (`160×45` characters), yielding ~1.5–1.8 mm character height — practically unreadable.
- `user/wm` draws hardcoded `24px` titlebars, `12px` title text, `2px` borders, `20×18` close buttons, and a `16×24` cursor.
- `libgui` (`desktop`, `monitor --windowed`, `wm_gui_app`) lays out and rasterizes widgets using fixed 1:1 pixel tokens and `12/14/16/20/24 px` built-in fonts.

Goals:
1. Crisp, zero-blur scaling for **userland TUI** and **GUI** across `100%`, `125%`, `150%`, and `200%` tiers.
2. **Runtime scale switching** in both fullscreen TUI and GUI (local hotkeys/in-band OSC and remote SSH control via `/bin/setscale`).
3. **Pure-C11 integer arithmetic (zero floating point)** across `libgfx`, `libwm`, `user/wm`, `libgui`, and `user/terminal`.
4. **Full backward compatibility** with existing `wm_proto` v1/v2 clients (`wm_demo`, `doom`, `tools/wm-viewer`) and zero kernel ABI changes.

---

## 2. Canonical Scale Model

### 2.1 Discrete Preset Tiers

All layers represent scale as an unsigned integer percentage `uint32_t scale_pct` restricted to four discrete tiers:

| `scale_pct` | Factor | Logical Screen @ `1280×720` | Fullscreen Terminal Font | Fullscreen Grid @ `1280×720` | Notes |
|---:|---:|---:|---:|---:|---|
| `100` | 1.00× | `1280×720` | `8×16` PSF2 | `160×45` | Native default |
| `125` | 1.25× | `1024×576` | `10×20` PSF2 | `128×36` | High-density 7" |
| `150` | 1.50× | `853×480` | `12×24` PSF2 | `106×30` | Recommended 7" default |
| `200` | 2.00× | `640×360` | `16×32` PSF2 | `80×22` | Exact 2× integer, classic 80-col |

Shared header `libwm/include/wm/wm_scale.h` (freestanding C11, zero float, installed by `libwm/Makefile` alongside `wm_proto.h` and `wm.h` in both compile prerequisites and `install:` target):
- `wm_scale_is_valid(uint32_t pct)`: returns `true` iff `pct ∈ {100, 125, 150, 200}`.
- `wm_scale_parse(const char *s, uint32_t *out_pct)`: accepts `"100"`, `"125"`, `"150"`, `"200"`, plus decimal aliases `"1"`, `"1.0"`, `"1.25"`, `"1.5"`, `"2"`, `"2.0"` (pure string/integer matching, zero float).
- `wm_scale_step(uint32_t cur, int dir)`: steps `dir > 0` up (`100→125→150→200`), `dir < 0` down (`200→150→125→100`), clamping at endpoints; invalid `cur` normalizes to `100`.

### 2.2 Integer Coordinate & Dimension Conversion Invariants

All conversions use 64-bit intermediate products to prevent 32-bit overflow:

```c
/* Logical dimension -> physical dimension (round half-up, min 1 when logical > 0) */
static inline uint32_t wm_scale_to_phys_u32(uint32_t logical, uint32_t scale_pct)
{
    if (logical == 0u) return 0u;
    uint64_t v = ((uint64_t)logical * (uint64_t)scale_pct + 50ull) / 100ull;
    return v == 0ull ? 1u : (uint32_t)v;
}

/* Signed logical coordinate -> physical coordinate (symmetric round half-up) */
static inline int32_t wm_scale_to_phys_i32(int32_t logical, uint32_t scale_pct)
{
    if (logical >= 0) {
        return (int32_t)(((int64_t)logical * (int64_t)scale_pct + 50ll) / 100ll);
    }
    return -(int32_t)(((int64_t)(-(int64_t)logical) * (int64_t)scale_pct + 50ll) / 100ll);
}

/* Physical screen dimension -> logical screen dimension (floor; guarantees
 * logical bounds never exceed physical framebuffer) */
static inline uint32_t wm_scale_to_logical_floor_u32(uint32_t phys, uint32_t scale_pct)
{
    if (scale_pct == 0u) return phys;
    return (uint32_t)(((uint64_t)phys * 100ull) / (uint64_t)scale_pct);
}

/* Physical buffer dimension -> logical dimension (round half-up, min 1 when phys > 0) */
static inline uint32_t wm_scale_to_logical_round_u32(uint32_t phys, uint32_t scale_pct)
{
    if (phys == 0u || scale_pct == 0u) return phys;
    uint64_t v = ((uint64_t)phys * 100ull + (uint64_t)scale_pct / 2ull) / (uint64_t)scale_pct;
    return v == 0ull ? 1u : (uint32_t)v;
}

/* Physical pointer coordinate -> logical pointer coordinate (floor toward 0) */
static inline int32_t wm_scale_to_logical_i32(int32_t phys, uint32_t scale_pct)
{
    if (scale_pct == 0u) return phys;
    if (phys >= 0) {
        return (int32_t)(((int64_t)phys * 100ll) / (int64_t)scale_pct);
    }
    return -(int32_t)(((int64_t)(-(int64_t)phys) * 100ll) / (int64_t)scale_pct);
}
```

**Rectangle conversion invariant (`wm_scale_rect_to_phys`)**:
To avoid 1-pixel gaps or overlaps between adjacent logical rectangles `(x, w)` and `(x+w, w2)` at 125%/150%, convert **edges**, not `(x, w)` independently:
- `px0 = wm_scale_to_phys_i32(r.x, scale_pct)`
- `py0 = wm_scale_to_phys_i32(r.y, scale_pct)`
- `px1 = wm_scale_to_phys_i32(r.x + r.w, scale_pct)`
- `py1 = wm_scale_to_phys_i32(r.y + r.h, scale_pct)`
- `pw = (px1 > px0) ? (px1 - px0) : (r.w > 0 ? 1 : 0)`
- `ph = (py1 > py0) ? (py1 - py0) : (r.h > 0 ? 1 : 0)`

This guarantees adjacent logical tiles (`[x, x+w)` and `[x+w, x+w+w2)`) share the exact same physical boundary `px1` with zero cracks and zero 1px overlap.

---

## 3. Part A — Userland TUI Scaling (`/bin/terminal`)

### 3.1 Multi-Size Native PSF2 Font Set

Rather than nearest-neighbor fractional stretching of `8×16` (which distorts stroke widths at 125%/150%), `user/terminal` embeds four crisp monospace PSF2 fonts (128 ASCII glyphs each):
- `100%`: existing `user/terminal/terminal_font.psf` (`8×16`, 2,080 bytes)
- `125%`: `user/terminal/terminal_font_10x20.psf` (`10×20`, 5,152 bytes)
- `150%`: `user/terminal/terminal_font_12x24.psf` (`12×24`, 6,176 bytes)
- `200%`: `user/terminal/terminal_font_16x32.psf` (`16×32`, 8,224 bytes)

Total incremental footprint: **~19.5 KiB** in `terminal.elf` `.rodata`.
A deterministic offline generator `tools/gen_term_fonts.py` (with `--check` CI verification, matching `tools/gen_gfont.py`) generates the `10×20`, `12×24`, and `16×32` PSF2 binaries from a standard monospace TTF (DejaVu Sans Mono / Liberation Mono) with deterministic binarization threshold.

Both `gfx_draw_glyph()` (`libgfx/sprite.c:279-365`) and `draw_glyph_shadow()` (`user/terminal/terminal_wm_render.c:189-208`) already support `mask_stride == 2` (`width > 8`, up to 16px wide), so neither `terminal_render.c` nor `terminal_wm_render.c` needs fractional scaling loops in the glyph hot path.
- Underline cursor thickness scales cleanly (`1px` at `font->height <= 16`, `2px` at `font->height > 16`, drawn inside the bottom rows of the cell).

### 3.2 Startup Scale Resolution

Precedence for `/bin/terminal`:
1. Explicit CLI flag `--scale <100|125|150|200>`
2. Environment variable `OS01_SCALE`
3. Mode default:
   - **Fullscreen mode**: `100`
   - **Windowed mode**: `wm_screen_info_t.scale_pct` reported by `WM_EVT_WELCOME`

### 3.3 Fullscreen Runtime Switching (No Kernel Changes)

Because fullscreen `/bin/terminal` reads `/dev/tty` (cooked/raw ASCII byte stream from `kernel/driver/keyboard.c`, which does not emit distinct sequences for `Ctrl+=`/`Ctrl+-`/`Ctrl+0` or `Alt+...`), runtime switching is provided through **two userland-only channels**:

1. **In-band OSC 701 escape sequence** (parsed in `user/terminal/terminal_core.c` alongside existing OSC 52):
   - Format: `ESC ] 701 ; scale=<val> BEL` (or `ESC \`), where `<val>` is `100`, `125`, `150`, `200`, `up`, `down`, or `reset`.
   - **Parser update (`user/terminal/terminal_core.c:558-571`)**: Existing `CS_OSC` hardcodes `t->osc_hdr_len < 3u` and `memcmp(t->osc_hdr, "52;", 3u) != 0`, while `terminal_core.h:78` already has `uint8_t osc_hdr[4]`. Extend the header matcher to accumulate bytes into `osc_hdr[4]` until `';'` (up to 4 bytes) and match either `"52;"` (len 3 → `OSC_KIND_CLIPBOARD`) or `"701;"` (len 4 → `OSC_KIND_SCALE`), discarding anything else cleanly without treating 4-byte `"701;"` as overflow.
   - When `terminal_core` completes a valid `OSC 701;scale=...` payload, it invokes a registered callback `on_scale_request(ctx, req_kind, value)`.

2. **Out-of-band AF_UNIX control socket** (`/tmp/terminal-tty1.sock`, configurable via `--ctl-socket <path>`):
   - Created with `O_NONBLOCK`, `unlink()`-before-`bind()`, mode `0600`, unlinked on clean exit, polled in `terminal.c`'s existing `poll()` loop (3rd `pollfd`).
   - Single-shot text protocol (max 64 bytes per request, closed immediately after reply, max 1 inline accept+read+write per poll tick, never blocking):
     - `get\n` → `ok <scale_pct> <cols> <rows> <fb_w> <fb_h>\n`
     - `scale <100|125|150|200|up|down|reset>\n` → `ok <scale_pct> <cols> <rows> <fb_w> <fb_h>\n` or `err <reason>\n`
   - Enables **remote SSH** sessions on RPi 5 to inspect and switch the physical display terminal scale without being attached to `tty1`.

### 3.4 Fullscreen Atomic Scale Transaction (`terminal_display_set_scale`)

When a scale change to `new_pct` is requested in fullscreen mode:
1. Validate `wm_scale_is_valid(new_pct)`; if `new_pct == cur_pct`, return `0` (no-op).
2. Select `const psf2_t *new_font = term_font_for_scale(new_pct)`.
3. Compute `new_cols = fb_w / new_font->width`, `new_rows = fb_h / new_font->height` (clamp each `>= 1`).
4. Call `term_core_resize(&core, new_rows, new_cols)`. If it returns `< 0` (`ENOMEM`), leave `cur_pct`, `disp.font`, and `disp.render.font` untouched and return `-1`.
5. Commit: update `disp.font = new_font`, `disp.render.font = new_font`, `cur_scale_pct = new_pct`.
6. Clear the full view (`term_render_clear`), mark all cells dirty (`term_core_mark_all_dirty`), flush, and present (or let the next frame tick present if `gfx_present` returns `EAGAIN`).
7. Issue `ioctl(pty_fd, TIOCSWINSZ, &ws)` with `{ws_row = new_rows, ws_col = new_cols, ws_xpixel = fb_w, ws_ypixel = fb_h}`, triggering `SIGWINCH` to `ash` / `monitor` / TUI apps. If `ioctl` fails, set `disp.pending_winsize = true` for the existing retry loop.

### 3.5 Windowed Terminal (`/bin/terminal --windowed`) Scaling

- Advertises `WM_CAP_SCALE` (by providing `on_output_scale` in `wm_callbacks_t`).
- Tracks:
  - `wm_scale_pct`: compositor's current output scale (initialized from `WM_EVT_WELCOME`, updated on `WM_EVT_OUTPUT_SCALE`).
  - `local_zoom_steps` (`int`, range `-3..+3`, default `0`): optional per-window zoom adjustment via **`Ctrl+Shift+=`** (zoom in), **`Ctrl+Shift+-`** (zoom out), **`Ctrl+Shift+0`** (reset local zoom to 0). (`Ctrl+Shift+C`/`V` remain clipboard copy/paste.)
  - Effective font scale: `font_scale_pct = wm_scale_step_n(wm_scale_pct, local_zoom_steps)`.
- Buffer sizing & commit:
  - Logical window content size is `(logical_w, logical_h)` from `WM_EVT_CONFIGURE` (and initial `WM_REQ_CREATE_SURFACE`).
  - Physical SHM buffer size is `(phys_w, phys_h) = (wm_scale_to_phys_u32(logical_w, wm_scale_pct), wm_scale_to_phys_u32(logical_h, wm_scale_pct))`.
  - Terminal grid is `cols = phys_w / font->width`, `rows = phys_h / font->height` (clamped `>= 1`).
  - Calls `wm_surface_set_buffer_scale(surface, wm_scale_pct)` before `wm_surface_commit()`, ensuring the compositor blits the crisp physical-resolution buffer 1:1.
  - Pointer hit-testing for text selection (`terminal_wm.c`) converts logical pointer `(ev->x, ev->y)` to physical `(px, py)` via `wm_scale_to_phys_i32` before dividing by `(font->width, font->height)`.
  - `OSC 701;scale=...` inside windowed terminal adjusts `local_zoom_steps` (or absolute font tier) cleanly.

---

## 4. Part B — GUI Compositor & `wm_proto` Scaling

### 4.1 `wm_proto` v2 Backward-Compatible Extensions (`libwm/include/wm/wm_proto.h`)

1. **Capability bit**:
   ```c
   #define WM_CAP_SCALE         (1u << 4)
   ```
2. **`wm_evt_welcome_t`** (wire size unchanged: 24 bytes):
   - Rename `uint32_t reserved;` → `uint32_t scale_pct;`
   - `screen_width`, `screen_height` report **logical** screen dimensions (`wm_scale_to_logical_floor_u32(phys_w, scale_pct)`).
   - Server sets `scale_pct` to the current scale (`100/125/150/200`) whenever `WM_CAP_SCALE` is negotiated (and `0` for legacy clients that did not negotiate `WM_CAP_SCALE`); clients normalize `0` to `100`.
3. **New client → server requests**:
   - `WM_REQ_SET_SCALE = 0x0010u` (`object_id = 0`):
     ```c
     typedef struct wm_req_set_scale {
         uint32_t scale_pct; /* 100, 125, 150, 200 */
         uint32_t flags;     /* reserved, must be 0 */
     } wm_req_set_scale_t;   /* 8 bytes */
     ```
     - **Security / Transport policy**: Allowed only on local `AF_UNIX` connections (`!client->is_tcp`). Remote TCP clients receive `WM_ERR_PERMISSION`. Invalid `scale_pct` or non-zero `flags` returns `WM_ERR_INVALID_ARG`.
   - `WM_REQ_SET_BUFFER_SCALE = 0x0011u` (`object_id = surface_id`):
     ```c
     typedef struct wm_req_set_buffer_scale {
         uint32_t scale_pct; /* 100, 125, 150, 200 */
         uint32_t reserved;  /* must be 0 */
     } wm_req_set_buffer_scale_t; /* 8 bytes */
     ```
     - Latched as `pending_buffer_scale_pct` on `wm_win_shm_state_t` and copied onto the active `wm_shm_slot_t.buffer_scale_pct` atomically on the next `WM_REQ_COMMIT`. Default for newly created surfaces is `100`.
     - **Prevents transition glitches**: During a live scale switch (`100 → 150`), a client's already-committed `100%` buffer continues to be upscaled smoothly by the compositor until the client commits a new buffer paired with `WM_REQ_SET_BUFFER_SCALE(150)`.
4. **New server → client event**:
   - `WM_EVT_OUTPUT_SCALE = 0x010Cu` (`object_id = 0`):
     ```c
     typedef struct wm_evt_output_scale {
         uint32_t scale_pct;
         uint32_t logical_screen_w;
         uint32_t logical_screen_h;
         uint32_t phys_screen_w;
         uint32_t phys_screen_h;
         uint32_t reserved;
     } wm_evt_output_scale_t; /* 24 bytes */
     ```
     - Broadcast to every greeted client that negotiated `WM_CAP_SCALE` whenever compositor scale changes.
5. **Coordinate space of existing messages**:
   - `WM_REQ_CREATE_SURFACE.{width, height}`, `WM_EVT_CONFIGURE.{width, height}`, `WM_EVT_POINTER.{x, y}` are strictly **logical** coordinates.
   - `WM_REQ_ATTACH_SHM.{width, height, stride}`, `WM_REQ_ATTACH_INLINE.{width, height, stride}`, `WM_REQ_PUT_PIXELS.{x, y, w, h}`, and `WM_REQ_DAMAGE` rects are strictly **buffer-local pixel** coordinates (at the surface's `buffer_scale_pct`).
6. **Wire validation**:
   - Add `_Static_assert` in `wm_proto.h` for `wm_req_set_scale_t` (8B), `wm_req_set_buffer_scale_t` (8B), and `wm_evt_output_scale_t` (24B).
   - Add payload length validation and dispatch cases in `user/wm/wm_server.c` (`handle_message`) and `libwm/src/wm_client.c` (`dispatch_frame`). (`libwm/src/wm_proto.c` only handles generic frame encode/decode and requires no new validator function.)

### 4.2 `libwm` Client API Additions (`libwm/include/wm/wm.h`)

- `wm_screen_info_t`: add `uint32_t scale_pct;` (normalized to `100` if server returned `0`).
- `wm_callbacks_t`: add optional callback:
  ```c
  void (*on_output_scale)(wm_client_t *client,
                          const wm_evt_output_scale_t *ev,
                          void *user_data);
  ```
- Client functions:
  - `int wm_client_set_scale(wm_client_t *client, uint32_t scale_pct);`
  - `int wm_surface_set_buffer_scale(wm_surface_t *surface, uint32_t scale_pct);`
- `wm_connect()` automatically sets `WM_CAP_SCALE` in `WM_REQ_HELLO.capabilities` iff `callbacks && callbacks->on_output_scale != NULL`. Existing callers (`wm_demo`, `doom`, existing tests) need zero changes and automatically get transparent compositor upscaling.
- Note on `wm_surface_create(client, logical_w, logical_h, flags, title)`:
  - Sends `WM_REQ_CREATE_SURFACE` with logical `(logical_w, logical_h)` and allocates initial SHM buffers at `(logical_w, logical_h)` with `buffer_scale_pct = 100`.
  - Scale-aware clients immediately call `wm_surface_set_buffer_scale(surface, scale_pct)` + `wm_surface_resize(surface, phys_w, phys_h)` before their first commit (or use a helper `wm_surface_create_scaled(client, logical_w, logical_h, scale_pct, flags, title)` that creates the logical surface and allocates the initial SHM slots directly at `(phys_w, phys_h)` with `WM_REQ_SET_BUFFER_SCALE(scale_pct)` to avoid double-allocating SHM!).

### 4.3 `user/wm` Compositor Architecture

#### 4.3.1 Dual Coordinate Space (`wm_scene_t`, `wm_main.c`, `wm_server.c`)
- `wm_scene_t` stores:
  - `int32_t phys_w, phys_h;` (hardware `/dev/fb` dimensions, e.g., `1280×720`)
  - `uint32_t scale_pct;` (`100/125/150/200`)
  - `int32_t screen_w, screen_h;` (logical dimensions: `wm_scale_to_logical_floor_u32(phys_w, scale_pct)`)
  - `int32_t phys_ptr_x, phys_ptr_y;` (clamped to `[0, phys_w - 1] × [0, phys_h - 1]`)
  - `int32_t ptr_x, ptr_y;` (derived logical pointer: `wm_scale_to_logical_i32(phys_ptr_x, scale_pct)`, clamped to `[0, screen_w - 1] × [0, screen_h - 1]`)
- **Pointer input (`user/wm/wm_main.c:156-204`, `563-565`)**:
  - `drain_mouse()` accumulates `acc_x/y` from `scene->phys_ptr_x/y`, clamps to `[0, scene->phys_w - 1] × [0, scene->phys_h - 1]`, and invokes `wm_scene_handle_pointer_phys(scene, acc_x, acc_y, buttons, changed, wheel)`.
  - `wm_scene_handle_pointer_phys()` updates `scene->phys_ptr_x/y`, computes logical `(lx, ly)` clamped to `screen_w/h`, and delegates to `wm_scene_handle_pointer(scene, lx, ly, ...)`.
  - `wm_main.c:563-565` cursor-dirty check compares `rs.prev_cursor_rect.x != srv.scene.phys_ptr_x || rs.prev_cursor_rect.y != srv.scene.phys_ptr_y` (both physical!).
- **Commit size reconciliation (`user/wm/wm_server.c:1001-1017`)**:
  - On `WM_REQ_COMMIT`, latch `active->buffer_scale_pct = wst->pending_buffer_scale_pct` (default `100`).
  - Reconcile buffer pixel dimensions `(active->width, active->height)` against logical `(win->content_w, win->content_h)`:
    - If `wm_scale_to_phys_u32(win->content_w, active->buffer_scale_pct) == active->width && wm_scale_to_phys_u32(win->content_h, active->buffer_scale_pct) == active->height`: logical size matches — do **not** call `wm_scene_apply_commit_size()` (prevents 1px rounding drift at 125%/150%!).
    - Otherwise, compute `uint32_t new_logical_w = wm_scale_to_logical_round_u32(active->width, active->buffer_scale_pct)` and `new_logical_h = wm_scale_to_logical_round_u32(active->height, active->buffer_scale_pct)`, and call `wm_scene_apply_commit_size(&srv->scene, win->handle, new_logical_w, new_logical_h)`.
- **Damage tracking (`wm_scene_t` + `wm_server.c:1012-1017`)**:
  - `scene->damage[]` stores **physical** pixel rects (clamped to `phys_w × phys_h`).
  - `wm_scene_damage_logical(scene, logical_rect)` converts via `wm_scale_rect_to_phys(logical_rect, scene->scale_pct)` (clamped to `phys_w × phys_h`) and pushes to `scene->damage[]`.
  - `wm_scene_damage_buffer(scene, h, buf_rect, buf_scale_pct)`:
    - Converts buffer-local rect `buf_rect` to physical content-relative rect by scaling by `scene->scale_pct / buf_scale_pct` (identity when `buf_scale_pct == scene->scale_pct`; when different, expands by 1px safety margin on fractional ratios), offsets by physical content origin `(pcr.x, pcr.y)`, clamps to `pcr`, and pushes to `scene->damage[]`.
  - In `handle_commit()` (`wm_server.c:1012-1016`): when `wst->pending_damage_count == 0u`, call `wm_scene_damage_logical(&srv->scene, wm_window_content_rect(win))` directly (never passing logical dims into a buffer-space helper!).

#### 4.3.2 Startup & Runtime Scale Switching in `user/wm`
- **Startup precedence**: CLI `--scale <pct>` > `OS01_SCALE` env var > default `100`.
- **Global hotkeys** in `wm_scene_handle_key()` (alongside existing `Ctrl+Alt+Esc` grab release):
  - `Ctrl+Alt+=` (`physical_key == 0x0Du || codepoint == '=' || codepoint == '+'`): step up (`wm_scale_step(scale_pct, +1)`)
  - `Ctrl+Alt+-` (`physical_key == 0x0Cu || codepoint == '-'`): step down (`wm_scale_step(scale_pct, -1)`)
  - `Ctrl+Alt+0` (`physical_key == 0x0Bu || codepoint == '0'`): reset to `100`
  - Consumed by the compositor (not forwarded to focused client), even when a client holds keyboard grab.
- **Live scale transition (`wm_server_set_scale(srv, new_scale_pct)`)**:
  1. Validate `wm_scale_is_valid(new_scale_pct)`; no-op if equal to current.
  2. Update `scene->scale_pct = new_scale_pct`, recompute `scene->screen_w` and `scene->screen_h`.
  3. Cancel any active drag/resize (`interact_mode = WM_INTERACT_NONE`).
  4. Re-clamp every window's `frame_x`, `frame_y`, `content_w`, `content_h` to fit the new logical screen (keeping titlebars reachable via `WM_TITLE_KEEP_VISIBLE` and `content_w/h >= WM_MIN_CONTENT_W/H`).
  5. Recompute `ptr_x, ptr_y` from `phys_ptr_x, phys_ptr_y`.
  6. Mark full physical screen damage (`{0, 0, phys_w, phys_h}`).
  7. Broadcast `WM_EVT_OUTPUT_SCALE` to all `WM_CAP_SCALE`-capable clients.
  8. Emit `WM_EVT_CONFIGURE` to all mapped windows whose logical size was clamped OR whose client negotiated `WM_CAP_SCALE`.
  9. Update probe state file (`scale_pct=%u\nphys_w=%d\nphys_h=%d\n` added to `write_probe_state`).

#### 4.3.3 Compositor Rendering (`user/wm/wm_render.c` & `libgfx/sprite.c`)
- **Wallpaper**: already loaded at physical `(phys_w, phys_h)` — zero reload on scale change.
- **SSD (`draw_window_ssd`)**:
  - Converts logical `frame_rect`, `titlebar_rect`, `close_btn_rect`, `resize_grip_rect` to physical rects via `wm_scale_rect_to_phys`.
  - Titlebar & close button text drawn using `gui_builtin_ascii_glyph_scaled(GUI_THEME_FONT_LABEL, scale_pct, cp, &g)` — native A8 anti-aliased glyphs at `12/15/18/24 px`, zero blur.
  - Bump `WM_GLYPH_MAX_DIM` from `32u` to `64u` and `WM_CURSOR_MAX_DIM` from `32u` to `64u`.
- **Cursor (`draw_cursor`)**:
  - Draws at `(scene->phys_ptr_x, scene->phys_ptr_y)` using `gui_cursor_icon_get_scaled(scene->scale_pct)`.
  - `tools/gen_cursor_icon.py` extended to emit four pre-baked area-weighted ARGB8888 cursors from `libgui/assets/cursor-arrow.png`: `16×24` (100%), `20×30` (125%), `24×36` (150%), `32×48` (200%), with `--check` CI gate preserved.
- **Client surface blit**:
  - Fast path (1:1): when `slot->width == (uint32_t)pcr.w && slot->height == (uint32_t)pcr.h`, call existing `gfx_sprite_blit()` directly (zero overhead).
  - Scaled fallback path (legacy clients or 1-frame transition during runtime scale change): call new `libgfx` primitive:
    ```c
    void gfx_sprite_blit_scaled(gfx_handle_t *h,
                                int32_t dst_x, int32_t dst_y,
                                uint32_t dst_w, uint32_t dst_h,
                                const uint32_t *src, uint32_t src_stride,
                                uint32_t src_w, uint32_t src_h);
    ```
    - Pure integer fixed-point nearest-neighbor sampler clipped strictly to `h->clip` (samples `sx = (uint64_t)(x - dst_x) * src_w / dst_w`, `sy = (uint64_t)(y - dst_y) * src_h / dst_h`, invariant under arbitrary dirty sub-rect clipping), with a 2× integer fast path when `dst_w == 2 * src_w && dst_h == 2 * src_h`.
  - Occlusion culling (`frames[wi]`) runs in **physical** pixel coordinates (`wm_scale_rect_to_phys(wm_window_frame_rect(w), scale_pct)`).

---

## 5. Part C — `libgui` Native HiDPI Scaling

### 5.1 Coordinate & Lifecycle Contract (`libgui/include/gui/gui_platform.h`, `libgui/src/platform.c`)
- **Apps stay in logical coordinates**:
  - `gui_platform_get_width(p)` and `gui_platform_get_height(p)` continue returning **logical** dimensions.
  - `gui_platform_get_scale(p)` returns current `scale_pct` (`100/125/150/200`).
  - `gui_platform_get_phys_width(p)` / `gui_platform_get_phys_height(p)` return physical canvas dimensions.
  - `gui_input` receives logical pointer coordinates from `wm`; widget geometry (`geom_x/y/width/height`) and `gui_layout` remain in logical units.
  - `gui_config_t` gains optional `uint32_t scale_pct;` (0 = auto: adopt `WM_EVT_WELCOME.scale_pct` in `GUI_MODE_WINDOWED`, `OS01_SCALE` env var or `100` in `ONSCREEN`/`OFFSCREEN`).
- **Deferred allocation in `gui_platform_create()` (`libgui/src/platform.c:336-461`)**:
  - In `GUI_MODE_WINDOWED`:
    1. Call `wm_connect()` **first** (with `on_output_scale` registered so `WM_CAP_SCALE` is negotiated).
    2. Resolve `platform->scale_pct = (cfg->scale_pct != 0u) ? cfg->scale_pct : screen_info.scale_pct`.
    3. Compute `phys_w = wm_scale_to_phys_u32(logical_w, scale_pct)`, `phys_h = wm_scale_to_phys_u32(logical_h, scale_pct)`, and `canvas_bytes = (size_t)phys_w * phys_h * 4u` (checked against `GUI_SURFACE_BUDGET_BYTES` = 16 MiB).
    4. Create `wm_surface_create_scaled(client, logical_w, logical_h, scale_pct, ...)` and `mmap(shadow_canvas, canvas_bytes)`.
  - In `GUI_MODE_ONSCREEN`:
    - Open `/dev/fb` & `/dev/gfx0` at physical `(fb_w, fb_h)`, store `phys_w = fb_w`, `phys_h = fb_h`, expose logical `width = wm_scale_to_logical_floor_u32(fb_w, scale_pct)`, `height = wm_scale_to_logical_floor_u32(fb_h, scale_pct)`.
  - In `GUI_MODE_OFFSCREEN`:
    - `cfg->width/height` are logical; `phys_w/phys_h` are `wm_scale_to_phys_u32(...)`; `shadow_canvas` is allocated at `(phys_w, phys_h)`. At default `scale_pct == 100`, `phys == logical` (all existing hosttests unchanged).
- **`gui_platform_get_pixel(platform, x, y)` contract (`libgui/src/platform.c:599-611`)**:
  - Accepts **physical** canvas coordinates `(x, y)` in `[0, phys_w) × [0, phys_h)` and indexes `shadow_canvas[(size_t)y * phys_w + x]`. At `scale_pct == 100`, this is identical to logical coordinates; at `scale_pct > 100`, it allows `test_gui_scale` to inspect exact physical pixels.

### 5.2 Built-in Scaled A8 Fonts (`tools/gen_gfont.py` & `libgui/src/font.c`)
- Base 5 roles at 100%: `DISPLAY=24, HEADLINE=20, TITLE=16, BODY=14, LABEL=12`.
- Scaled pixel sizes across `{100, 125, 150, 200}`:
  - `100%`: `24, 20, 16, 14, 12`
  - `125%`: `30, 25, 20, 18, 15`
  - `150%`: `36, 30, 24, 21, 18`
  - `200%`: `48, 40, 32, 28, 24`
- Deduplicated unique sizes: **`{12, 14, 15, 16, 18, 20, 21, 24, 25, 28, 30, 32, 36, 40, 48}`** (15 unique bitmaps, shared by pointer in `g_gui_builtin_fonts_scaled[4][5]`, ~180 KiB `.rodata`).
- New APIs:
  - `const gui_builtin_font_t *gui_font_get_builtin_scaled(gui_theme_font_t role, uint32_t scale_pct);`
  - `bool gui_builtin_ascii_glyph_scaled(gui_theme_font_t role, uint32_t scale_pct, uint32_t codepoint, gui_builtin_ascii_glyph_t *out);`
  - `gui_font_measure_text_scaled(role, fallback, scale_pct, text)` measures with the physical scaled font and returns ceiling logical pixels `(phys_advance * 100 + scale_pct - 1) / scale_pct`.
  - Existing `gui_font_get_builtin(role)` and `gui_builtin_ascii_glyph(role, cp, out)` remain 100%-scale wrappers.

### 5.3 Rasterizer, Dirty-Rect Handoff & Runtime Scale Reload (`libgui/src/render.c`, `libgui/src/platform.c`)
- **Explicit Logical vs. Physical Dirty-Rect Handoff**:
  - `platform->render_dirty[]` collects **logical** widget damage rects from widget invalidation.
  - Inside `gui_render_frame()` (`libgui/src/render.c:474-511`):
    - If full redraw is requested, `platform->dirty_rects[0] = {0, 0, phys_w, phys_h}`.
    - Otherwise, each logical rect in `render_dirty[]` is converted via `wm_scale_rect_to_phys(r, scale_pct)` (clamped to `phys_w × phys_h`) into `platform->dirty_rects[]` (physical pixel rects).
    - `gui_raster_target_t s` is initialized with `width = phys_w`, `height = phys_h`, `stride_px = phys_w`, and `clip = dirty_rects[i]`.
    - Each widget's logical `(geom_x, geom_y, geom_width, geom_height)` is converted to physical pixels via `wm_scale_rect_to_phys`, border/radius/shadow/padding tokens scaled via `wm_scale_to_phys_u32`, and A8 glyphs fetched via `gui_font_get_builtin_scaled(st->font, scale_pct)`.
    - In `ONSCREEN`/`OFFSCREEN` cursor overlay (`libgui/src/render.c:441-450`), draw `gui_cursor_icon_get_scaled(platform->scale_pct)` at scaled pointer coords `(wm_scale_to_phys_i32(ptr_x, scale_pct), wm_scale_to_phys_i32(ptr_y, scale_pct))`.
  - In `platform.c` (`969-1026` `WINDOWED` flush & `ONSCREEN` stripe upload):
    - `wm_copy_rect()` and `wm_surface_damage()` operate strictly in **physical** coordinates (`phys_w`, `phys_h`, and physical `platform->dirty_rects[]`).
    - `ONSCREEN` stripe uploader iterates over physical `dirty_rects[]` up to `phys_w × phys_h`.
- **Runtime Scale Switch (`WM_EVT_OUTPUT_SCALE` in `platform.c`)**:
  - `wm_on_output_scale` latches `wm_pending_scale_pct = ev->scale_pct` and `wm_pending_scale = true`.
  - On the next `gui_platform_step()`, `platform.c` performs a two-phase rollback-safe reallocation:
    1. Compute new `(new_phys_w, new_phys_h)` from current logical `(width, height)` (or pending configure `(wm_pending_cfg_w, wm_pending_cfg_h)` if both arrived together) and `new_scale_pct`.
    2. Allocate new `shadow_canvas` (`mmap`) and call `wm_surface_resize(wm_surface, new_phys_w, new_phys_h)` + `wm_surface_set_buffer_scale(wm_surface, new_scale_pct)`. On failure, free new canvas and keep old scale/buffer intact.
    3. Swap `shadow_canvas`, update `phys_w`, `phys_h`, `scale_pct`, mark full layout & full screen redraw dirty, and commit on the same step.

---

## 6. Part D — Unified CLI Tool `/bin/setscale`

A small C binary `user/setscale/setscale.c`:
- **Usage**:
  - `setscale` — prints current scale of active WM and/or fullscreen terminal.
  - `setscale <100|125|150|200|up|down|reset>` — auto-detects target:
    - If `/tmp/wm.sock` is connectable, queries `WM_EVT_WELCOME.scale_pct` (needed for `up`/`down`), sends `WM_REQ_SET_SCALE` + `wm_client_roundtrip()`.
    - If `/tmp/terminal-tty1.sock` is connectable (and `--wm` was not exclusively specified, or WM is not running), sends `scale <arg>\n` to the terminal control socket.
    - With `--osc`, emits `ESC ] 701 ; scale=<arg> BEL` directly to stdout.
  - Explicit target flags: `--wm`, `--tty`, `--all`, `--osc`, `--socket <path>`, `--ctl-socket <path>`.
- **Package wiring**: added to `config/packages/desktop/recipe.json` (`{"from": "artifact/setscale.elf", "mode": "0755", "path": "/bin/setscale"}`); `user/apps.mk` auto-discovers `user/*/app.mk` and `config/rootfs.mk` auto-expands `USER_PROGRAMS` across both `x86_64` and `aarch64` (including RPi 5).

---

## 7. Verification & Acceptance Criteria

1. **Generator determinism**:
   - `python3 tools/gen_term_fonts.py --check`
   - `python3 tools/gen_gfont.py --check`
   - `python3 tools/gen_cursor_icon.py --check`
2. **Host unit & contract tests (`test-host`)**:
   - `test_wm_scale`: coordinate/rect round-trip, zero-gap adjacency at 125%/150%/200%, overflow safety, `wm_scale_parse`/`step`.
   - `test_wm_proto`: new `WM_CAP_SCALE`, `WM_REQ_SET_SCALE`, `WM_REQ_SET_BUFFER_SCALE`, `WM_EVT_OUTPUT_SCALE` framing & dispatch, TCP `WM_ERR_PERMISSION` check.
   - `test_wm_scene`: logical bounds clamping on scale switch, `phys_ptr` accumulation, `Ctrl+Alt+=/-/0` hotkeys, `handle_commit` logical-size reconciliation without 1px drift, physical occlusion rects.
   - `test_gfx_scale`: `gfx_sprite_blit_scaled` (1×, 1.25×, 1.5×, 2× fast path, partial clip rect invariance) and `gfx_draw_glyph` with 10×20 / 12×24 / 16×32 PSF2 (`mask_stride == 2`).
   - `test_gui_scale`: `libgui` offscreen rendering at 100/125/150/200%, `gui_platform_get_pixel` physical bounds, text measurement & clipping, runtime scale switch.
   - `test_terminal_scale`: `OSC 701;scale=...` parsing (coexisting with 3-byte `"52;"`), `terminal_display_set_scale` grid recomputation, ENOMEM rollback.
3. **Audits & Dual-Arch Builds**:
   - `python3 scripts/audit_libc_api.py --audit`
   - `make PROFILE=x86_64-clang check-test-catalog test-host`
   - `make PROFILE=x86_64-clang user` and `make PROFILE=aarch64-clang AARCH64_PLATFORM=rpi5 user`
   - `python3 tools/tests/audit_user_pie.py` on `setscale`, `wm`, `terminal`.
4. **Headless QEMU E2E (`x86_64` & `aarch64`)**:
   - Launch `wm --scale 150 --exec "/bin/terminal --windowed"` at `1280×720`, verify probe state (`scale_pct=150`, `screen_w=853`, `screen_h=480`), run `/bin/setscale 200` and `/bin/setscale 100`, verify live scale transition & terminal `TIOCSWINSZ` column/row updates without crash or disconnect.
   - Launch fullscreen `/bin/terminal`, run `/bin/setscale --tty 150` and `200`, verify live grid resize (`106×30`, `80×22`) and clean restore to `100` (`160×45`).
