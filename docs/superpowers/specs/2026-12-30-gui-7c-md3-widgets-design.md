# GUI-7C Design Spec: MD3 Golden Widget Set, Virtual List, UTF-8 TextField & `/bin/ui_gallery`

- **Status**: Approved
- **Date**: 2026-12-30
- **Milestone**: `GUI-7C` (M3 of GUI-7: Modern MD3 Widget Kit & Declarative UI Framework)
- **Base Commit**: `bf0f9bd` (`master`, after GUI-7B merge)
- **Branch**: `feat/gui-7c-md3-widgets`

---

## 1. Goal & Scope

Deliver the 80/20 Material Design 3 widget library on top of GUI-7B's declarative `libui.so` core, plus the standalone native showcase & regression app `/bin/ui_gallery`:

1. **Core Input, Focus-Trap & Clipboard Extensions** (`libui/include/ui/{state,ui,wm_bridge}.h`, `ui_state.c`, `ui_core.c`, `ui_wm_bridge.c`):
   - Extended PS/2 Set 1 key constants (`ESC`, `BACKSPACE`, `DELETE`, `LEFT`/`RIGHT`/`UP`/`DOWN`, `HOME`/`END`, `PAGE_UP`/`PAGE_DOWN`, `A`/`C`/`V`/`X`) and `CTRL`/`ALT` modifier masks.
   - Per-frame key event ring (fixed capacity 32, zero per-frame malloc) so focused widgets (`TextField`, `Slider`, `Tabs`, `NavRail`/`NavBar`, `Dialog`/`Popover`) consume keyboard events cleanly during tree build.
   - Programmatic focus API (`ui_set_focus`, `ui_get_focus`, `ui_clear_focus`) and modal focus/hit-test scoping (`UI_FLAG_MODAL_SCOPE` on overlay containers) so open `Dialog` overlays trap `Tab`/`Shift+Tab` and block background clicks.
   - Cross-window UTF-8 clipboard hook interface (`ui_clipboard_hooks_t`, `ui_set_clipboard_hooks`, `UI_INPUT_CLIPBOARD`) wired in `ui_wm_bridge.c` via `WM_CAP_CLIPBOARD` (`wm_clipboard_set_text` / `wm_clipboard_request` / `on_clipboard_data`).
2. **Interactive MD3 Widgets** (`libui/include/ui/widgets.h`, `libui/src/ui_widgets_basic.c`):
   - `Button` (4 variants: `Filled`, `Tonal`, `Outlined`, `Text`; optional leading icon)
   - `IconButton` (4 variants: `Standard`, `Filled`, `Tonal`, `Outlined`)
   - `Switch`
   - `Checkbox`
   - `Radio`
   - `Slider` (pure-integer pointer click/drag + `Left`/`Right`/`Home`/`End` keyboard step)
   - `Chip` (3 variants: `Assist`, `Filter`, `Input`)
3. **Containers, Navigation & Virtual List** (`libui/src/ui_widgets_nav.c`):
   - `Card` (`Elevated`, `Filled`, `Outlined`)
   - `ListItem` (1-line 48dp / 2-line 64dp, 52dp 1-line on Mobile, with leading icon & trailing text)
   - `TopAppBar` (title + optional leading nav icon + trailing action slot)
   - `NavigationRail` (Desktop/Compact vertical rail with `Up`/`Down` keyboard nav)
   - `NavigationBar` (Mobile bottom bar with `Left`/`Right` keyboard nav)
   - `Tabs` (horizontal primary tabs with active indicator bar + `Left`/`Right` keyboard nav)
   - `ScrollView` (`UI_SCROLL_VIEW` with visual vertical scrollbar thumb)
   - `UI_VIRTUAL_LIST` (O(visible) Arena allocation for 10,000+ rows with top/bottom virtual spacers and exact scroll clamping)
4. **Single-Line UTF-8 TextField** (`libui/src/ui_widgets_input.c`):
   - `ui_textfield()` (MD3 `Outlined` & `Filled` variants, label, placeholder, error state, disabled state).
   - Full UTF-8 codepoint cursor/selection editing (`Left`/`Right`/`Home`/`End` + `Shift`, `Backspace`/`Delete`, UTF-8 printable insertion, click-to-caret, horizontal auto-scroll, `Ctrl+A`, `Ctrl+C`/`Ctrl+X`/`Ctrl+V` via `WM_CAP_CLIPBOARD`).
   - Static caret & selection highlight (zero 60fps blink timer).
5. **Overlays** (`libui/src/ui_widgets_overlay.c`):
   - `UI_DIALOG` (scrim backdrop, L2 elevation, 28dp radius, focus-ring trap, `Escape` / backdrop dismiss).
   - `UI_POPOVER` (anchor-positioned floating card, L2 elevation, 12dp radius, automatic viewport clamping/flip, `Escape` / outside-click dismiss).
6. **Native Showcase App `/bin/ui_gallery`** (`user/ui_gallery/`):
   - Pure `libui.so` + `libwm.so` + `libgfx.so` dynamic PIE (**zero `libgui.so`**, **zero `libinput.a`**).
   - Responsive across Desktop (`NavigationRail`), Compact (`NavigationRail` @ 150%), and Mobile (`NavigationBar`), covering all 4 widget sections (Controls, Navigation & 10,000-row Virtual List, TextField, Dialog/Popover).
   - Wired into `user/Makefile` (`USER_DYNAMIC_PROGRAMS`) and `config/packages/desktop/recipe.json` (rev 2) (`rootfs.product.manifest`).

### Non-Goals (Out of Scope)

- Migrating existing apps (`settings`, `files`, `packages`, `monitor`, `wm_shell`) — deferred to **GUI-7D**.
- Multi-line rich text editor, IME, on-screen virtual keyboard, runtime Monet extraction, Gaussian blur — deferred post-GUI-7.
- Modifying `libgui` or breaking `libui_theme.a` ABI or existing 6 Golden PPM suites (26 scenes).

---

## 2. Hard Architectural Invariants

1. **Zero Floating-Point & Zero SIMD in `libui`**:
   - Both `x86_64-clang` (`-mno-sse -mno-sse2 -mno-mmx`) and `aarch64-clang` (`-mgeneral-regs-only`) must emit **0 FP instructions** in `libui.so` and `libui.a`.
2. **Strict `DT_NEEDED` Contract**:
   - `libui.so`: `SONAME /lib/libui.so`, `DT_NEEDED` strictly `/lib/libwm.so`, `/lib/libgfx.so`, `/lib/libc.so`.
   - `/bin/ui_gallery` (`ui_gallery.elf`): dynamic PIE, `DT_NEEDED` strictly `/lib/libui.so`, `/lib/libwm.so`, `/lib/libgfx.so`, `/lib/libc.so` (**zero `libgui.so`**, **zero `libinput.a`**).
3. **Zero Per-Frame Heap Allocation**:
   - All widget nodes, text copies, virtual-list spacers, and commands allocate exclusively in the frame-scoped Arena.
   - `UI_VIRTUAL_LIST` with 10,000+ rows must keep `arena_used` O(visible_items), well under the default 256 KiB Arena.
4. **Event-Driven Zero Busy-Spin**:
   - No 60fps timers for cursor blinking or ripple animations; MD3 state layers and focus rings are purely state-driven.
   - Identical idle frames in `/bin/ui_gallery` must yield `0` dirty rects.
5. **16 MiB Surface Budget**:
   - Enforced by `ui_wm_app_surface_budget_ok()` in `ui_wm_bridge.c`.

---

## 3. Detailed Design

### 3.1 Core Extensions (`state.h`, `ui.h`, `ui_internal.h`, `ui_state.c`, `ui_core.c`, `ui_wm_bridge.c`)

#### Keycodes & Modifiers (`libui/include/ui/state.h`)
Add PS/2 Set 1 scancodes matching `libinput/include/input/ps2.h` and `libwm` (without depending on `libinput`):
- `UI_KEY_ESC = 0x01u`, `UI_KEY_BACKSPACE = 0x0Eu`, `UI_KEY_A = 0x1Eu`, `UI_KEY_X = 0x2Du`, `UI_KEY_C = 0x2Eu`, `UI_KEY_V = 0x2Fu`
- Extended (`0x100u | scancode`): `UI_KEY_HOME = 0x147u`, `UI_KEY_UP = 0x148u`, `UI_KEY_PAGE_UP = 0x149u`, `UI_KEY_LEFT = 0x14Bu`, `UI_KEY_RIGHT = 0x14Du`, `UI_KEY_END = 0x14Fu`, `UI_KEY_DOWN = 0x150u`, `UI_KEY_PAGE_DOWN = 0x151u`, `UI_KEY_DELETE = 0x153u`
- Modifiers: `UI_MOD_LCTRL = (1u << 2)`, `UI_MOD_RCTRL = (1u << 3)`, `UI_MOD_CTRL = (UI_MOD_LCTRL | UI_MOD_RCTRL)`, `UI_MOD_LALT = (1u << 4)`, `UI_MOD_RALT = (1u << 5)`, `UI_MOD_ALT = (UI_MOD_LALT | UI_MOD_RALT)`.
- New input kind: `UI_INPUT_CLIPBOARD = 8`, carrying `const char *clip_utf8; size_t clip_len;` in `ui_input_event_t`.

#### Per-Frame Key Event Queue & Pointer Edge Queries (`ui_internal.h`, `ui_state.c`, `ui_core.c`)
- Define `ui_key_event_t` in `libui/include/ui/state.h`:
  ```c
  typedef struct ui_key_event {
      uint32_t key;
      uint32_t modifiers;
      uint32_t codepoint;
      uint8_t  action;   /* UI_KEY_ACTION_DOWN / UI_KEY_ACTION_UP / UI_KEY_ACTION_REPEAT */
      bool     consumed;
  } ui_key_event_t;
  ```
- `ui_ctx_t` gains:
  - `ui_key_event_t pending_keys[32]` / `pending_key_count` (captured during `ui_push_input(UI_INPUT_KEY)`), promoted to `frame_keys[32]` / `frame_key_count` at `ui_begin_frame()` and cleared at `ui_end_frame()`.
  - `bool pending_pointer_pressed` / `frame_pointer_pressed` (set on left-button press edge, promoted at `ui_begin_frame()`, cleared at `ui_end_frame()`) + `int32_t pointer_x, pointer_y` accessors (`ui_pointer_pos(ctx, &x, &y)`, `ui_pointer_pressed(ctx)`), enabling `TextField` click-to-caret, `Slider` drag tracking, and `Popover` outside-click dismissal without widgets reaching into private structs.
  - `char pending_clip_buf[3840]` / `pending_clip_len` (clamped to `<= 3840u` = `WM_CLIPBOARD_MAX_BYTES`) / `pending_clip_ready`, handled in `case UI_INPUT_CLIPBOARD:` of `ui_state_handle_input()`, promoted to `frame_clip_buf` / `frame_clip_len` / `frame_clip_ready` at `ui_begin_frame()` and cleared at `ui_end_frame()`.
  - `ui_clipboard_hooks_t clip_hooks` registered via `ui_set_clipboard_hooks(ctx, &hooks)`.
- Public input/focus helpers declared in `libui/include/ui/ui.h`: `ui_set_focus(ctx, id)`, `ui_get_focus(ctx)`, `ui_clear_focus(ctx)`, `ui_pointer_pos(ctx, &x, &y)`, `ui_pointer_pressed(ctx)`, `ui_frame_key_count(ctx)`, `ui_frame_key_at(ctx, idx)`, `ui_consume_frame_key(ctx, idx)`, `ui_set_clipboard_hooks(ctx, &hooks)`.
- Note on `UI_KEY_SPACE` / `UI_KEY_ENTER` activation in `ui_state.c`:
  - `UI_FLAG_TEXT_INPUT = (1u << 5)` added to `layout.h`. When the currently focused node has `UI_FLAG_TEXT_INPUT`, `ui_state.c` suppresses `pending_clicked_id` on both `UI_KEY_SPACE` and `UI_KEY_ENTER` (so `Space` inserts `' '` and `Enter` submits exclusively via `frame_keys` without double-firing `interact.clicked`).

#### Modal Focus Trap & Hit-Test Barrier
- Add `UI_FLAG_MODAL_SCOPE = (1u << 6)` and internal `uint32_t modal_min_paint_order` / `uint32_t modal_min_focus_order` reset to `0u` at the start of every `ui_state_sync_tree()` call and updated for the topmost active modal container in the tree.
- When visiting a node with `UI_FLAG_MODAL_SCOPE`: record `modal_min_paint_order = n->paint_order` and `modal_min_focus_order = *focus_seq` (the next focusable sequence index assigned to descendants, so non-focusable modal backdrops still establish a valid focus barrier).
- When `modal_min_paint_order > 0`:
  - `hit_test_flag()` ignores entries with `paint_order < modal_min_paint_order`.
  - `cycle_focus()` only visits focusable entries with `focus_order >= modal_min_focus_order` (trapping `Tab` / `Shift+Tab` inside the topmost open `Dialog`; if 0 focusable descendants exist inside the modal, `Tab` clears focus rather than wrapping back to background widgets).
  - If the currently focused widget lies outside the modal scope (`focus_order < modal_min_focus_order`), `Tab` immediately focuses the first focusable widget inside the modal.

#### WM Bridge Clipboard Integration (`libui/src/ui_wm_bridge.c`)
- Register `on_clipboard_data` callback in `wm_callbacks_t` (`void (*on_clipboard_data)(wm_client_t *client, const wm_evt_clipboard_data_t *ev, const uint8_t *data, void *user_data)`); `libwm` unconditionally advertises `WM_CAP_CLIPBOARD` in its hello handshake.
- Bind `ui_clipboard_hooks_t` in `ui_wm_app_create()`:
  - `set_text`: calls `wm_clipboard_set_text(app->client, utf8, len)`.
  - `request_paste`: calls `wm_clipboard_request(app->client, NULL)`.
- When `on_clipboard_data` fires with `ev->mime_type == WM_CLIP_MIME_TEXT_UTF8` and `ev->byte_len > 0`, push `UI_INPUT_CLIPBOARD` (`clip_utf8 = (const char *)data`, `clip_len = ev->byte_len`) into `app->ctx` and mark `app->needs_frame = true`.

---

### 3.2 MD3 Widget API (`libui/include/ui/widgets.h`)

All widgets follow a consistent, ergonomic C11 immediate-declarative pattern:
- Colors, radii, spacing, and state layers are sourced exclusively from `ui_get_theme(ctx)` (`<ui/theme.h>`).
- Responsive touch targets: interactive controls enforce `>= 44dp` height on `UI_FORM_MOBILE` and standard MD3 heights (`40dp` buttons, `32dp` chips, `56dp`/`72dp` list items) on Desktop/Compact.
- Every interactive widget sets `UI_FLAG_INTERACTIVE | UI_FLAG_FOCUSABLE | UI_FLAG_STATE_LAYER` (or `UI_FLAG_DISABLED` when disabled) and renders a high-contrast 2dp focus border (`sc->primary`) when `focused == true`.

#### A. Basic Interactive Controls (`ui_widgets_basic.c`)
1. **Button**:
   ```c
   typedef enum ui_btn_variant {
       UI_BTN_FILLED = 0,
       UI_BTN_TONAL,
       UI_BTN_OUTLINED,
       UI_BTN_TEXT
   } ui_btn_variant_t;

   bool ui_button(ui_ctx_t *ctx, const char *id, const char *label,
                  gfx_icon_id_t icon, ui_btn_variant_t variant, bool enabled);
   ```
   - `Filled`: `bg = primary`, `fg = on_primary`.
   - `Tonal`: `bg = secondary_container`, `fg = on_secondary_container`.
   - `Outlined`: `bg = 0`, `border = outline` (1dp), `fg = primary`.
   - `Text`: `bg = 0`, `fg = primary`.
   - Disabled: muted `surface_container_high` fill (for Filled/Tonal) and `on_surface_variant` text, `UI_FLAG_DISABLED`.

2. **IconButton**:
   ```c
   typedef enum ui_icon_btn_variant {
       UI_ICON_BTN_STANDARD = 0,
       UI_ICON_BTN_FILLED,
       UI_ICON_BTN_TONAL,
       UI_ICON_BTN_OUTLINED
   } ui_icon_btn_variant_t;

   bool ui_icon_button(ui_ctx_t *ctx, const char *id, gfx_icon_id_t icon,
                       ui_icon_btn_variant_t variant, bool selected, bool enabled);
   ```
   - Square `40×40dp` (`44×44dp` on Mobile), full circle (`radius_dp = 22`).

3. **Switch**:
   ```c
   bool ui_switch(ui_ctx_t *ctx, const char *id, const char *label,
                  bool *checked, bool enabled);
   ```
   - 52×32dp pill track (`primary` when checked; `surface_container_highest` + 2dp `outline` border when unchecked) + centered thumb (`24dp` `on_primary` when checked, `16dp` `outline` when unchecked), optional trailing label. Click or `Space`/`Enter` toggles `*checked`.

4. **Checkbox**:
   ```c
   bool ui_checkbox(ui_ctx_t *ctx, const char *id, const char *label,
                    bool *checked, bool enabled);
   ```
   - 18×18dp rounded square (`radius_dp = 2`) inside a 40dp row with optional label; when checked, filled `primary` with crisp integer checkmark drawn via `UI_CUSTOM_CANVAS` (static `content_version` keyed on `(checked, color)` so idle frames emit 0 dirty rects!).

5. **Radio**:
   ```c
   bool ui_radio(ui_ctx_t *ctx, const char *id, const char *label,
                 int32_t *group_value, int32_t option_value, bool enabled);
   ```
   - 20×20dp circle border (2dp `primary` when selected, `on_surface_variant` otherwise) with 10×10dp inner `primary` circle when selected.

6. **Slider**:
   ```c
   bool ui_slider(ui_ctx_t *ctx, const char *id, int32_t *value,
                  int32_t min_val, int32_t max_val, int32_t step, bool enabled);
   ```
   - Pure-integer proportion: `frac_px = ((int64_t)(val - min) * track_w) / (max - min)`.
   - Pointer interaction: when `active == true` (captured on press, tracks drag via `ui_pointer_pos`), maps `(pointer_x - track_x)` back to `[min_val, max_val]` with half-step rounding and clamps to `[min_val, max_val]`.
   - Keyboard interaction: when `focused == true`, `Left`/`Down` decrements by `step`, `Right`/`Up` increments by `step`, `Home` jumps to `min_val`, `End` jumps to `max_val`.
   - Rendered via `UI_CUSTOM_CANVAS` with `content_version` hashing `(value, min, max, hovered, active, focused, enabled, theme_seed, dark)` for 0-dirty idle frames.

7. **Chip**:
   ```c
   typedef enum ui_chip_variant {
       UI_CHIP_ASSIST = 0,
       UI_CHIP_FILTER,
       UI_CHIP_INPUT
   } ui_chip_variant_t;

   bool ui_chip(ui_ctx_t *ctx, const char *id, const char *label,
                gfx_icon_id_t icon, ui_chip_variant_t variant,
                bool *selected, bool enabled);
   ```
   - 32dp height (`36dp` on Mobile), 8dp radius; selected `Filter` chip uses `secondary_container` fill without outline; unselected uses `outline` border.

#### B. Containers, Navigation & Virtual List (`ui_widgets_nav.c`)
1. **Card**:
   ```c
   typedef enum ui_card_variant {
       UI_CARD_ELEVATED = 0,
       UI_CARD_FILLED,
       UI_CARD_OUTLINED
   } ui_card_variant_t;

   ui_style_t ui_card_style(const ui_ctx_t *ctx, ui_card_variant_t variant, ui_style_t base);
   #define UI_CARD(ctx, id, variant, style) \
       UI_COLUMN((ctx), (id), ui_card_style((ctx), (variant), (style)))
   ```
2. **ListItem**:
   ```c
   bool ui_list_item(ui_ctx_t *ctx, const char *id,
                     const char *headline, const char *supporting,
                     gfx_icon_id_t leading_icon, const char *trailing_text,
                     bool selected, bool enabled);
   ```
3. **TopAppBar**:
   ```c
   void ui_begin_top_app_bar(ui_ctx_t *ctx, const char *id, const char *title,
                             gfx_icon_id_t nav_icon, bool *out_nav_clicked);
   void ui_end_top_app_bar(ui_ctx_t *ctx);
   #define UI_TOP_APP_BAR(ctx, id, title, nav_icon, out_nav_clicked) ...
   ```
4. **NavigationRail / NavigationBar / Tabs**:
   ```c
   typedef struct ui_nav_item {
       gfx_icon_id_t icon;
       const char   *label;
   } ui_nav_item_t;

   bool ui_nav_rail(ui_ctx_t *ctx, const char *id,
                    const ui_nav_item_t *items, uint32_t count, int32_t *selected);
   bool ui_nav_bar(ui_ctx_t *ctx, const char *id,
                   const ui_nav_item_t *items, uint32_t count, int32_t *selected);
   bool ui_tabs(ui_ctx_t *ctx, const char *id,
                const char *const *labels, uint32_t count, int32_t *selected);
   ```
   - Keyboard arrow navigation: when any item inside `ui_nav_rail` has focus, `Up`/`Down` moves `*selected` (wrapping or clamping cleanly) and moves focus to the newly selected item; `ui_nav_bar` and `ui_tabs` handle `Left`/`Right` identically.
5. **ScrollView**:
   - `UI_SCROLL_VIEW(ctx, id, style)`: wraps `UI_SCROLL` inside a `UI_STACK` so a thin 6dp vertical scrollbar thumb is overlaid on the right edge when `content_h > inner_h`.
6. **Virtual List (`UI_VIRTUAL_LIST`)**:
   ```c
   typedef struct ui_vlist_range {
       uint32_t first;
       uint32_t end;        /* exclusive */
       int32_t  top_pad_dp;
       int32_t  bot_pad_dp;
   } ui_vlist_range_t;

   ui_vlist_range_t ui_vlist_begin(ui_ctx_t *ctx, const char *id,
                                   uint32_t total_count, int32_t item_h_dp,
                                   ui_style_t style);
   void ui_vlist_end(ui_ctx_t *ctx, const char *id, int32_t bot_pad_dp);
   ```
   - Reads persisted `scroll_y` and `inner_h` (converted to dp via `ui_px_to_dp` using `ctx->scale_pct`, falling back to `viewport_h` on frame 1 before `inner_h` is known).
   - Computes `first = max(0, scroll_y_dp / item_h_dp - 1)` and `end = min(total_count, (scroll_y_dp + view_h_dp) / item_h_dp + 2)`.
   - Emits a fixed-height top spacer `first * item_h_dp` (using `int64_t` clamping), iterates `for (uint32_t idx = r.first; idx < r.end; idx++)` with `UI_ID_INDEX(ctx, idx)`, then emits a fixed-height bottom spacer `(total_count - end) * item_h_dp` in `ui_vlist_end()`.
   - Result: `content_h` equals the exact total virtual height (`total_count * item_h_px`), wheel scrolling and clamping work seamlessly, and Arena memory stays O(visible_items) even at `total_count = 100,000`!

#### C. Single-Line UTF-8 TextField (`ui_widgets_input.c`)
```c
typedef enum ui_textfield_variant {
    UI_TEXTFIELD_OUTLINED = 0,
    UI_TEXTFIELD_FILLED
} ui_textfield_variant_t;

#define UI_TEXTFIELD_NONE      0u
#define UI_TEXTFIELD_CHANGED   (1u << 0)
#define UI_TEXTFIELD_SUBMITTED (1u << 1)

typedef struct ui_textfield_state {
    char   *buf;
    size_t  cap;        /* buffer capacity including NUL terminator */
    size_t  len;        /* current byte length (< cap) */
    size_t  cursor;     /* byte offset on UTF-8 boundary (0..len) */
    size_t  sel_anchor; /* byte offset; == cursor when no selection */
    int32_t scroll_x_px;/* horizontal pixel scroll offset */
} ui_textfield_state_t;

typedef struct ui_textfield_opts {
    const char            *label;
    const char            *placeholder;
    ui_textfield_variant_t variant;
    bool                   enabled;
    bool                   error;
} ui_textfield_opts_t;

uint32_t ui_textfield(ui_ctx_t *ctx, const char *id,
                      ui_textfield_state_t *st, const ui_textfield_opts_t *opts);
```
- **UTF-8 Safety**:
  - Sanitizes `len`, `cursor`, `sel_anchor` to valid UTF-8 boundaries within `[0, cap - 1]` and ensures `buf[len] == '\0'`.
  - `utf8_prev(buf, pos)` / `utf8_next(buf, len, pos)` step by full UTF-8 codepoints (1–4 bytes).
  - `utf8_encode(cp, out[4])` encodes printable Unicode codepoints (`cp >= 0x20 && cp != 0x7F && cp <= 0x10FFFF && !(cp >= 0xD800 && cp <= 0xDFFF)`).
- **Editing & Clipboard**:
  - Selection active iff `sel_anchor != cursor`; `sel_lo = min(cursor, sel_anchor)`, `sel_hi = max(cursor, sel_anchor)`.
  - `Left` / `Right` / `Home` / `End`: with `UI_MOD_SHIFT` extends selection; without `Shift`, collapses selection (or steps 1 codepoint).
  - `Backspace` / `Delete`: deletes selection if active, otherwise deletes previous/next UTF-8 codepoint.
  - `Ctrl+A`: selects all (`sel_anchor = 0`, `cursor = len`).
  - `Ctrl+C`: copies selected range (or entire text if no selection? Standard UX: copies selected range when non-empty) via `clip_hooks.set_text`.
  - `Ctrl+X`: copies selected range via `clip_hooks.set_text` and deletes it.
  - `Ctrl+V`: calls `clip_hooks.request_paste`. When `UI_INPUT_CLIPBOARD` arrives on a frame while this `TextField` is focused, replaces selection (if any) and inserts UTF-8 bytes up to `cap - 1`, replacing/stripping `\r` and `\n` with spaces so single-line invariant holds.
  - `Enter`: sets `UI_TEXTFIELD_SUBMITTED`.
  - Pointer click inside text area: maps `(pointer_x - text_x + scroll_x_px)` against cumulative UTF-8 glyph advances to place `cursor` (and resets `sel_anchor = cursor`).
- **Rendering**:
  - Draws MD3 Outlined (1dp `outline` border, 2dp `primary` when focused, `error` when `opts->error`) or Filled (`surface_container_highest` + bottom active indicator) container, optional label above, and renders clipped text + selection highlight (`primary_container`) + 2px static caret (`primary`, only when focused) via `UI_CUSTOM_CANVAS` with deterministic `content_version` hashing `(buf[0..len], cursor, sel_anchor, scroll_x_px, focused, hovered, error, enabled, theme)`.

#### D. Overlays (`ui_widgets_overlay.c`)
1. **Dialog**:
   ```c
   bool ui_dialog_begin(ui_ctx_t *ctx, const char *id, const char *title, bool *open);
   void ui_dialog_end(ui_ctx_t *ctx);
   #define UI_DIALOG(ctx, id, title, open_ptr) ...
   ```
   - When `!*open`, returns `false` immediately (emits zero nodes).
   - When `*open`:
     - Checks `Escape` key in `frame_keys` -> sets `*open = false` and closes cleanly.
     - Emits a full-viewport modal backdrop (`UI_FLAG_INTERACTIVE | UI_FLAG_MODAL_SCOPE`, `bg = 0x66000000u`, `justify = CENTER`, `align = CENTER`) positioned over the root via a dedicated overlay stack layer.
     - Clicking the backdrop outside the dialog card dismisses (`*open = false`).
     - Inside the centered dialog card (`min_w = 280dp`, `max_w = 520dp`, `radius_dp = 28`, `elevation = 2`, `bg = surface_container_high`, `padding = 24dp`, `gap = 16dp`), renders optional title and yields body to caller (where caller places content and action buttons).
2. **Popover**:
   ```c
   bool ui_popover_begin(ui_ctx_t *ctx, const char *id, ui_rect_t anchor_rect,
                         int32_t width_dp, bool *open);
   void ui_popover_end(ui_ctx_t *ctx);
   #define UI_POPOVER(ctx, id, anchor_rect, width_dp, open_ptr) ...
   ```
   - Positions floating card directly below `anchor_rect` (`x = anchor_rect.x`, `y = anchor_rect.y + anchor_rect.h + 4px`), clamping horizontally into `[8px, viewport_w - card_w - 8px]` and flipping above `anchor_rect` if `y + est_h > viewport_h - 8px`.
   - `Escape` or pointer press outside both `popover_rect` and `anchor_rect` sets `*open = false`.
   - **Overlay Positioning Mechanism in `ui_layout.c` (Zero `ui_style_t` ABI Change)**:
     - Keep `ui_style_t` ABI completely unchanged; store `bool is_overlay; int32_t overlay_x_px; int32_t overlay_y_px;` exclusively in internal `ui_node_t`, created via `ui_begin_overlay_box(ctx, id, style, x_px, y_px)`.
     - `ui_layout.c` (`pass1_measure_x`, `pass2_allocate_x`, `pass3_measure_y`, `pass3_position`) excludes `is_overlay` children from parent sizing, parent Flex distribution, and scroll `content_w`/`content_h`, lays them out at `(overlay_x_px, overlay_y_px)` relative to the root viewport, and clips them against the root viewport rather than their parent container.

---

### 3.3 `/bin/ui_gallery` Showcase Application (`user/ui_gallery/`)

Files:
- `user/ui_gallery/app.mk`: `APP_LDLIBS := -lui -lwm -lgfx` (zero `-lgui`, zero `-linput`).
- `user/ui_gallery/gallery_model.h` / `gallery_model.c`: pure C11 state model (`active_tab`, switch/checkbox/radio/slider/chip states, `ui_textfield_state_t` for 2 text fields with prefilled UTF-8/CJK sample text, `dialog_open`, `popover_open`, `selected_vlist_row`, CLI arg parser `--seed`, `--dark`/`--light`, `--scale`, `--tab`, `--open-dialog`, `--open-popover`).
- `user/ui_gallery/gallery_ui.c`: declarative `ui_gallery_build(ui_ctx_t *ctx, gallery_model_t *m)` using **exclusively** `<ui/ui.h>` and `<ui/widgets.h>`. Shared identically between `/bin/ui_gallery` and `tools/tests/ui_gallery_golden_runner.c`.
- `user/ui_gallery/gallery_main.c`: thin `ui_wm_app_create` + `ui_wm_app_run` entry point (~50 lines, demonstrating GUI-7's boilerplate reduction).

Build, Test & Packaging Wiring:
- `libui/Makefile`: add `ui_widgets_basic.c`, `ui_widgets_nav.c`, `ui_widgets_input.c`, `ui_widgets_overlay.c` to `CORE_SOURCES` and `widgets.h` to `PUBLIC_HEADERS`.
- `hosttests/mk/gui.mk`: add the 4 widget `.o` files to `UI_CORE_HOST_OBJS`, include `widgets.h` in `$(GUI_HOST_DIR)/ui_%.o` dependencies, and register `test_ui_widgets`.
- `user/Makefile`: add `ui_gallery` to `USER_DYNAMIC_PROGRAMS` (`user/apps.mk` auto-discovers `user/ui_gallery/app.mk`).
- `config/packages/desktop/recipe.json`: add `/bin/ui_gallery` (`artifact/ui_gallery.elf`, `0755`), bump `revision` 1 → 2 (`config/rootfs.mk`, `mk/components/image.mk`, and `tools/tests/test_user_build.py` require no edits).

---

## 4. Verification & Acceptance Plan

1. **Host Unit Tests (`hosttests/cases/test_ui_widgets.c`, scenario `gui.gui7c.md3_widgets`)**:
   - Interactive controls: `Button` (4 variants, click & disabled), `IconButton`, `Switch` toggle, `Checkbox` toggle, `Radio` group exclusivity, `Slider` pointer drag + keyboard `Left`/`Right`/`Home`/`End` + clamping, `Chip` Filter toggle.
   - Navigation & containers: `Card`, `ListItem`, `TopAppBar` nav click, `NavigationRail` (`Up`/`Down`), `NavigationBar` (`Left`/`Right`), `Tabs` (`Left`/`Right`), `ScrollView`.
   - `UI_VIRTUAL_LIST`: 10,000 rows (`item_h_dp = 48`) -> verifies `arena_used < 64 KiB`, exact `content_h == 480000`, wheel scroll updates visible window `[first, end)`, idle frame yields `0` dirty rects.
   - `TextField`: ASCII & multi-byte UTF-8/CJK insertion, `Left`/`Right`/`Home`/`End` + `Shift` selection, `Backspace`/`Delete`, `Ctrl+A`, `Ctrl+C`/`Ctrl+X`/`Ctrl+V` clipboard hooks + `UI_INPUT_CLIPBOARD` paste with `\r\n` stripping, `Enter` submit, click-to-caret, disabled read-only.
   - Overlays: `Dialog` blocks background clicks, traps `Tab`/`Shift+Tab` focus ring, `Escape` & backdrop click dismiss; `Popover` clamps inside viewport and dismisses on outside click / `Escape`.
2. **Headless Golden PPM Regression (`tools/tests/test_ui_gallery_golden.sh`, `tests/golden/gui7c/manifest.sha256`)**:
   - 4 scenes rendered from the real `user/ui_gallery/gallery_ui.c` + `libui` + `libgfx` (zero `libgui`):
     1. `desktop_controls_sage_light` (1280×720 @ 100%, Sage Light, Tab 0 Controls)
     2. `compact_vlist_slate_dark_150` (1280×720 @ 150%, Slate Dark, Tab 1 Nav & 10,000-row Virtual List)
     3. `desktop_input_dialog_orchid_light` (1280×720 @ 100%, Orchid Light, Tab 2 TextField + Open Dialog)
     4. `mobile_popover_clay_light` (390×844 @ 100%, Clay Light, Tab 3 Mobile NavBar + Open Popover)
   - Every scene also asserts Frame 2 identical idle frame yields `0` dirty rects.
3. **Dual-Arch Build, ABI & Zero-Regression Gates**:
   - `x86_64-clang` & `aarch64-clang`: `lib`, `ui_gallery.elf`, `DT_NEEDED` audit (`libui.so` & `ui_gallery.elf`), `llvm-objdump` 0 FP hits in `libui.so`, `audit_user_pie.py --allow-dynamic`, `test-archive-audit`, `test-gui-build-audit`.
   - `python3 scripts/audit_libc_api.py --audit`, `make PROFILE=x86_64-clang check-test-catalog check-scenarios`, `python3 -m unittest tools/tests/test_user_build.py`.
   - All 6 existing Golden PPM suites (26 scenes: `gui6a`, `gui6b`, `gui6d`, `gui6f`, `gui6g`, `gui7b`) pass with zero drift.
