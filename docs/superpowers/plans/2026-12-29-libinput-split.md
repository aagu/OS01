# `libinput` Split Implementation Plan

- **Spec**: `docs/superpowers/specs/2026-12-29-libinput-split-design.md`
- **Branch**: `feat/libinput-split` (base `90de6ed`)

## Commit Breakdown

1. **`docs(libinput): add design spec and implementation plan`**
   - Add spec and plan documents.

2. **`libinput: scaffold standalone libinput.a with PS/2 decoder, mouse integrator, device helpers, and hosttests`**
   - Create `libinput/include/input/{input,ps2,mouse,device}.h`, `libinput/src/{ps2,mouse,device}.c`, `libinput/Makefile`.
   - Wire `LIBINPUT_BUILD_DIR` into `mk/profiles/{x86_64-clang,aarch64-clang}.mk`, `libinput` stage into `mk/components/sysroot.mk`, and `libinput.a` into `mk/components/test-static.mk` (`archive-audit`).
   - Add `hosttests/cases/test_libinput.c`, link group in `hosttests/mk/gui.mk`, and regenerate test catalog (`scripts/gen_test_catalog.py`).

3. **`libgui: delegate PS/2 decoder to libinput.a while preserving legacy ABI and audit contracts`**
   - Update `libgui/include/gui/gui_input_ps2.h` and `libgui/src/input_ps2.c` to delegate to `<input/ps2.h>` / `input_ps2_*` with `_Static_assert` ABI checks.
   - Add `libinput` staging dependency and include path to `libgui/Makefile` and `mk/components/sysroot.mk`.
   - Update `qemutests/gui_build_audit.py` decoder-only audit for `<input/ps2.h>` + `-linput` (`libinput.a(ps2.o)`).
   - Add `-linput` to legacy `-lgui` apps (`user/{files,gui_gallery,monitor,packages,settings,test_gui_fault,test_gui_input,test_lvgl,wm_gui_app,wm_shell}/app.mk`) and `libinput/src/ps2.c` to `hosttests/mk/gui.mk`.

4. **`wm,terminal,doom: migrate raw input and PS/2 decoding to libinput`**
   - Migrate `user/wm/wm_main.c` + `user/wm/app.mk` to `libinput`.
   - Migrate `user/terminal/terminal_key.{h,c}` + `hosttests/mk/terminal.mk` to `<input/ps2.h>`.
   - Migrate `user/doom/doom_input.{h,c}` + `user/doom/app.mk` + `hosttests/mk/doom.mk` to `libinput` (dropping `-lgui` from `user/doom`).

5. **`docs(gui): mark libinput split complete in architecture docs and roadmap`**
   - Update `docs/gui/gui.md`, `docs/roadmap.md`, and `docs/changelog.md`.

## Verification Gates

- `python3 scripts/audit_libc_api.py --audit`
- `make PROFILE=x86_64-clang check-test-catalog`
- Hosttests: `test_libinput`, `test_gui_input_suite`, `test_terminal_suite`, `test_doom_input_suite`, `test_doom_runtime_suite`, `test_wm_suite`, `test_wm_hotkeys`, `test_wm_theme_broadcast`, `test_ui_theme`
- Dual-arch (`x86_64-clang` & `aarch64-clang`): `lib`, `test-archive-audit`, `user`, `audit_user_pie.py`
- `x86_64-clang` `test-gui-build-audit`
- Dual-arch QEMU E2E: `x86_64` (`wm`, `terminal-wm`, `gui-desktop`, `SMP=1,2`) and `aarch64` (`test-aarch64-wm`, `test-aarch64-terminal-wm`, `SMP=1,2`)
