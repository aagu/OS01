# GUI-7C Implementation Plan — MD3 Golden Widget Set & `/bin/ui_gallery`

> **Design Spec**: `docs/superpowers/specs/2026-12-30-gui-7c-md3-widgets-design.md`
> **Target Branch**: `feat/gui-7c-md3-widgets` (based on `bf0f9bd`)
> **Architecture Invariants**:
> - Pure C11, **0 FP instructions** in `libui.so`/`libui.a` on both `x86_64-clang` and `aarch64-clang`.
> - `libui.so` `DT_NEEDED`: strictly `/lib/libwm.so`, `/lib/libgfx.so`, `/lib/libc.so`.
> - `/bin/ui_gallery` (`ui_gallery.elf`): dynamic PIE, `DT_NEEDED` strictly `/lib/libui.so`, `/lib/libwm.so`, `/lib/libgfx.so`, `/lib/libc.so` (**zero `libgui.so`**, **zero `libinput.a`**).
> - Zero per-frame heap allocation; `UI_VIRTUAL_LIST` stays O(visible_items) at 10,000+ rows.
> - Event-driven `poll()`, 0 dirty rects on identical idle frames, 16 MiB surface budget, 0 drift across all 6 existing Golden PPM suites.

---

## Commit Sequence (C1–C6)

### Commit 1: `docs(gui-7c): add MD3 widget kit design spec and implementation plan`
- **Files**:
  - `docs/superpowers/specs/2026-12-30-gui-7c-md3-widgets-design.md`
  - `docs/superpowers/plans/2026-12-30-gui-7c-md3-widgets.md`
- **Gate**: Subagent `APPROVE` on both spec and plan.

### Commit 2: `libui: add extended key/clipboard input, modal focus trap, and overlay positioning`
- **Files**:
  - `libui/include/ui/state.h`: Add extended PS/2 Set 1 keycodes (`ESC`, `BACKSPACE`, `DELETE`, arrows, `HOME`, `END`, `PAGE_UP`, `PAGE_DOWN`, `A`/`C`/`V`/`X`), `CTRL`/`ALT` modifiers, `UI_INPUT_CLIPBOARD`, `ui_key_event_t`, `ui_clipboard_hooks_t`.
  - `libui/include/ui/layout.h`: Add `UI_FLAG_TEXT_INPUT = (1u << 5)` and `UI_FLAG_MODAL_SCOPE = (1u << 6)` (keeping `ui_style_t` ABI unchanged).
  - `libui/include/ui/ui.h`: Declare `ui_set_focus`, `ui_get_focus`, `ui_clear_focus`, `ui_pointer_pos`, `ui_pointer_pressed`, `ui_frame_key_count`, `ui_frame_key_at`, `ui_consume_frame_key`, `ui_set_clipboard_hooks`, `ui_begin_overlay_box`.
  - `libui/internal/ui_internal.h`: Add `is_overlay`, `overlay_x_px`, `overlay_y_px` to `ui_node_t`; add per-frame key queue (`pending_keys[32]` / `frame_keys[32]`), pointer press edge, clipboard buffer (`3840` bytes) & hooks, and `modal_min_paint_order` / `modal_min_focus_order` to `ui_ctx_t`.
  - `libui/src/ui_state.c`: Handle `UI_INPUT_KEY` queue + `UI_INPUT_CLIPBOARD` + pointer press edge; suppress `pending_clicked_id` on `Space`/`Enter` when focused node has `UI_FLAG_TEXT_INPUT`; reset & enforce `modal_min_paint_order` / `modal_min_focus_order` (`*focus_seq`) in `ui_state_sync_tree`, `hit_test_flag`, and `cycle_focus`.
  - `libui/src/ui_layout.c`: Exclude `is_overlay` nodes from parent sizing, Flex distribution, and scroll `content_w`/`content_h`; position overlays at `(overlay_x_px, overlay_y_px)` clipped to root viewport.
  - `libui/src/ui_core.c`: Promote pending keys/pointer-edge/clipboard in `ui_begin_frame()`, clear in `ui_end_frame()`, implement public focus/input/clipboard/overlay helpers.
  - `libui/src/ui_wm_bridge.c`: Wire `wm_callbacks_t.on_clipboard_data` (`WM_CLIP_MIME_TEXT_UTF8`, `app->needs_frame = true`) and `ui_clipboard_hooks_t` (`wm_clipboard_set_text`, `wm_clipboard_request`).
- **Verification**:
  - `make PROFILE=x86_64-clang PKG_CACHE=/tmp/os01-cache/objects/sha256 lib`
  - `make PROFILE=aarch64-clang PKG_CACHE=/tmp/os01-cache/objects/sha256 lib`
  - `make PROFILE=x86_64-clang PKG_CACHE=/tmp/os01-cache/objects/sha256 test-host-case HOST_TEST_BINARIES="test_ui_core test_ui_theme"`

### Commit 3: `libui: implement MD3 widgets, virtual list, UTF-8 TextField, and overlays`
- **Files**:
  - `libui/include/ui/widgets.h`: Complete public MD3 widget API + scope macros (`UI_CARD`, `UI_TOP_APP_BAR`, `UI_SCROLL_VIEW`, `UI_VIRTUAL_LIST`, `UI_DIALOG`, `UI_POPOVER`).
  - `libui/src/ui_widgets_basic.c`: `ui_button`, `ui_icon_button`, `ui_switch`, `ui_checkbox`, `ui_radio`, `ui_slider`, `ui_chip`.
  - `libui/src/ui_widgets_nav.c`: `ui_card_style`, `ui_list_item`, `ui_begin_top_app_bar`/`ui_end_top_app_bar`, `ui_nav_rail`, `ui_nav_bar`, `ui_tabs`, `ui_scroll_view_begin`/`ui_scroll_view_end`, `ui_vlist_begin`/`ui_vlist_end`.
  - `libui/src/ui_widgets_input.c`: Single-line UTF-8 `ui_textfield` (UTF-8 codepoint cursor/selection, `Left`/`Right`/`Home`/`End` + `Shift`, `Backspace`/`Delete`, `Ctrl+A`/`C`/`X`/`V` with `\r\n` normalization, click-to-caret, horizontal auto-scroll, deterministic `content_version`).
  - `libui/src/ui_widgets_overlay.c`: `ui_dialog_begin`/`ui_dialog_end` (scrim, L2, 28dp radius, focus trap, `Escape`/backdrop dismiss) and `ui_popover_begin`/`ui_popover_end` (viewport clamping/flip, `Escape`/outside-click dismiss).
  - `libui/Makefile`: Add the 4 widget `.c` files to `CORE_SOURCES` and `widgets.h` to `PUBLIC_HEADERS`.
- **Verification**:
  - Dual-arch `lib` build (`x86_64-clang` & `aarch64-clang`).
  - `readelf -d` verifies `libui.so` `DT_NEEDED` strictly `libwm.so`, `libgfx.so`, `libc.so`.
  - `llvm-objdump -d` verifies 0 FP instructions in `libui.so` on both arches.
  - Dual-arch `test-archive-audit`.

### Commit 4: `user/ui_gallery: add declarative MD3 widget showcase app and packaging`
- **Files**:
  - `user/ui_gallery/app.mk` (`APP_LDLIBS := -lui -lwm -lgfx`)
  - `user/ui_gallery/gallery_model.h`, `user/ui_gallery/gallery_model.c`
  - `user/ui_gallery/gallery_ui.c` (shared declarative builder using only `<ui/ui.h>` and `<ui/widgets.h>`)
  - `user/ui_gallery/gallery_main.c` (`ui_wm_app_create` + `ui_wm_app_run`)
  - `user/Makefile` (add `ui_gallery` to `USER_DYNAMIC_PROGRAMS`)
  - `config/packages/desktop/recipe.json` (add `/bin/ui_gallery`, bump `revision` 1 → 2)
- **Verification**:
  - Build `build/x86_64-clang/user/ui_gallery.elf` and `build/aarch64-clang/user/ui_gallery.elf`.
  - `readelf -d` verifies `DT_NEEDED` strictly `/lib/libui.so`, `/lib/libwm.so`, `/lib/libgfx.so`, `/lib/libc.so` (zero `libgui.so`, zero `libinput.a`).
  - `python3 tools/tests/audit_user_pie.py --allow-dynamic` on both arches.
  - `python3 -m unittest tools/tests/test_user_build.py`.

### Commit 5: `test(libui): add test_ui_widgets host suite and ui_gallery golden PPM regression`
- **Files**:
  - `hosttests/cases/test_ui_widgets.c` (`HOST_CASE` + `HOST_CASE_MAIN`, scenario `gui.gui7c.md3_widgets`)
  - `hosttests/mk/gui.mk` (add 4 widget `.o` files to `UI_CORE_HOST_OBJS`, `widgets.h` dep, register `test_ui_widgets`)
  - `config/test-scenarios.json` + regenerated `config/test-catalog.json`
  - `tools/tests/ui_gallery_golden_runner.c`
  - `tools/tests/test_ui_gallery_golden.sh`
  - `tests/golden/gui7c/manifest.sha256` (4 scenes + idle 0-dirty check)
- **Verification**:
  - `make PROFILE=x86_64-clang regen-test-catalog` & `check-test-catalog check-scenarios`.
  - `make PROFILE=x86_64-clang PKG_CACHE=/tmp/os01-cache/objects/sha256 test-host-case HOST_TEST_BINARIES="test_ui_widgets test_ui_core test_ui_theme"`.
  - `bash tools/tests/test_ui_gallery_golden.sh --update` followed by two consecutive verify runs `bash tools/tests/test_ui_gallery_golden.sh`.
  - Run all 6 existing Golden PPM suites (`gui6a`, `gui6b`, `gui6d`, `gui6f`, `gui6g`, `gui7b`) -> 0 drift.

### Commit 6: `docs(gui-7c): mark GUI-7C complete in roadmap, gui architecture doc, and changelog`
- **Files**:
  - `docs/roadmap.md`
  - `docs/gui/gui.md`
  - `docs/changelog.md`
- **Final Gate Matrix**:
  - `python3 scripts/audit_libc_api.py --audit`
  - `make PROFILE=x86_64-clang check-test-catalog check-scenarios`
  - `make PROFILE=x86_64-clang PKG_CACHE=/tmp/os01-cache/objects/sha256 test-gui-build-audit`
  - Dual-arch `lib` + `ui_gallery.elf` + `test-archive-audit` + `audit_user_pie.py` + `DT_NEEDED` + 0-FP objdump
  - Host tests (`test_ui_theme`, `test_ui_core`, `test_ui_widgets`)
  - All 7 Golden PPM suites (30 scenes)
  - Export `/tmp/gui-7c-md3-widgets-patches.tar.gz` (`git format-patch bf0f9bd..HEAD` + `APPLY.md`) via `google:show_file`.
