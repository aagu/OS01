# OS01 Keyboard Auto-Repeat (Key Repeat) Implementation Plan

* **Date**: 2027-01-01

* **Spec**: `docs/superpowers/specs/2027-01-01-key-repeat-design.md` (Approved)

* **Target Repo Path**: `docs/superpowers/plans/2027-01-01-key-repeat-plan.md`

* **Target Branch**: `feat/key-repeat`

* **Commit Author**: `aagu <aaguisme@gmail.com>`

## Milestone Overview (Vertical Slices)

Each milestone is a self-contained vertical slice covering implementation, build/test wiring, and automated acceptance:

| Milestone | Scope | Independent Acceptance Gate | 
| ----- | ----- | ----- | 
| **`KREP-M1`** | `libinput` pure repeat state machine (`<input/repeat.h>`, `repeat.c`, `ps2_internal.h`) + hosttests + dual-arch zero-FP/archive audits | `test_libinput`, `test_gfx_input`, dual-arch `lib` & `test-archive-audit`, `repeat.o` zero-FP check | 
| **`KREP-M2`** | `user/wm` on-demand `EVFILT_TIMER` repeat (`WM_TIMER_KEY_REPEAT`), `wm_scene_key_target()`, `bool wm_scene_handle_key()` + WM hosttests + dual-arch QEMU `terminal-wm` E2E | `test_wm_hotkeys`, `test_wm_state_machine`, `test_wm_suite`, `test_terminal_suite`, `test_ui_widgets`, dual-arch `x86_64`/`aarch64` `terminal-wm` QEMU E2E (zero idle `loop_wakes` + hold-and-release) | 
| **`KREP-M3`** | Kernel `timer_mod()`, `input_route_kbd_sink_t.repeat`, `input_route.c` `NORMAL`-path unified software repeat (PS/2 + USB HID), all 4 `input_route` hosttests/mocks, `KERNEL_LOCKDEP=1` dual-arch builds + QEMU TUI E2E + docs sync | `test_itimer_suite`, `test_input_route`, `test_gfx_input`, `test_i8042_demux`, `test_mouse_init`, `check-test-catalog`, `KERNEL_LOCKDEP=0/1` dual-arch builds, `aarch64` USB HID `/bin/console` E2E | 

## Milestone 1 (`KREP-M1`): Pure `libinput` Key-Repeat State Machine

### Planned Commit

1. **`libinput: add pure key-repeat state machine and unit tests (KREP-M1)`**

   * *(Also commit `docs/superpowers/specs/2027-01-01-key-repeat-design.md` and `docs/superpowers/plans/2027-01-01-key-repeat-plan.md` either as a preceding `docs(input): ...` commit or bundled at the head of `KREP-M1`.)*

### File-Level Changes

1. **`libinput/src/ps2_internal.h` (new, private header — not installed to sysroot)**:

   * Extract `ps2_ctrl_alt_active(uint16_t modifiers)` and `input_ps2_translate_key(uint16_t physical_key, uint16_t modifiers)` from `libinput/src/ps2.c:67-83`.

   * Update `libinput/src/ps2.c` to include `"ps2_internal.h"` and call `input_ps2_translate_key()` in `ps2_emit()`. Keep `if (ps2_is_pressed(st, slot)) return 0;` (`libinput/src/ps2.c:131-132`) unchanged.

2. **`libinput/include/input/repeat.h` & `libinput/src/repeat.c` (new)**:

   * Implement `input_repeat_init`, `input_repeat_cancel`, `input_repeat_on_key`, `input_repeat_next_timeout_ms`, and `input_repeat_tick` per Spec §3.1.

   * Default timing constants: `INPUT_REPEAT_DEFAULT_DELAY_MS = 400u`, `INPUT_REPEAT_DEFAULT_INTERVAL_MS = 40u`.

   * Use `input_ps2_is_modifier_key()` and `input_ps2_translate_key()` for modifier immunity and live `codepoint` recomputation.

   * Clamp `next_fire_ms = now_ms + interval_ms` on stall/lag so at most 1 repeat is emitted per tick (no burst catch-up storm).

3. **`libinput/Makefile`**:

   * Add `$(LIBINPUT_DIR)/src/repeat.c` to `INPUT_SOURCES` (`libinput/Makefile:30-32`).

   * Add `$(LIBINPUT_DIR)/include/input/repeat.h` to `PUBLIC_HEADERS` (`libinput/Makefile:36-39`).

   * Ensure `$(BUILD_DIR)/%.o` depends on `$(LIBINPUT_DIR)/src/ps2_internal.h` (alongside `-MMD -MP` for clean incremental rebuilds).

4. **Hosttests (`hosttests/mk/gui.mk:333-349`, `hosttests/cases/test_libinput.c`)**:

   * Add a `$(GUI_HOST_DIR)/libinput_repeat.o` compile rule in `hosttests/mk/gui.mk` and append it to `LINK_GROUP_libinput`.

   * Add unit tests in `hosttests/cases/test_libinput.c`:

     * Initial delay (`399 ms` → no event; `400 ms` → `INPUT_KEY_REPEAT`) and steady interval (`440 ms`, `480 ms`).

     * Backspace (`0x0E`, `codepoint = 0`), Arrow keys (`0x148`/`0x150`/`0x14B`/`0x14D`, `codepoint = 0`), and printable ASCII (`'a'`, `codepoint = 'a'`).

     * Last-key-wins: pressing `b` while `a` is repeating switches target to `b` and resets deadline to `now + 400 ms`; releasing `a` afterward does not stop `b`.

     * Modifier immunity & live recomputation: pressing/releasing Shift while holding `a` does not cancel repeat and updates `modifiers` + `codepoint` (`'a'` ↔ `'A'`); pressing Ctrl sets `codepoint = 0`.

     * Hotkey suppression (`allow_repeat = false`): cancels any previously active repeat and does not arm the hotkey.

     * Anti-burst stall clamp: jumping `now_ms` by `+2000 ms` emits exactly 1 event and sets `next_fire_ms = now_ms + interval_ms`.

     * Disabled mode (`delay_ms = 0` or `interval_ms = 0`): never arms.

### Verification Gate (`KREP-M1`)

```
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang lib test-archive-audit
TMPDIR=/tmp make -j4 PROFILE=aarch64-clang lib test-archive-audit
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES="test_libinput test_gfx_input"
# Verify zero FP instructions in repeat.o on aarch64
llvm-objdump -d build/aarch64-clang/libinput/repeat.o | grep -E '\b(fmov|fadd|fmul|scvtf|ucvtf)\b' && exit 1 || true

```

## Milestone 2 (`KREP-M2`): GUI Compositor (`user/wm`) Software Key Repeat

### Planned Commit

2. **`wm: wire on-demand EVFILT_TIMER key repeat with focus and hotkey guards (KREP-M2)`**

### File-Level Changes

1. **`user/wm/wm_scene.h` & `user/wm/wm_scene.c`**:

   * Declare and implement `wm_win_handle_t wm_scene_key_target(const wm_scene_t *scene);` returning `scene->keyboard_grab_win != 0 ? scene->keyboard_grab_win : scene->focused_win`.

   * Change `wm_scene_handle_key()` return type from `void` to `bool`:

     * Return `false` on all early returns (null args, suppressed hotkey UP/REPEAT, intercepted global hotkeys, `target == 0`, `!scene->ops.emit_key`, `w == NULL`).

     * Return `true` inside `if (w)` (`user/wm/wm_scene.c:2896-2899`) immediately after `scene->ops.emit_key(scene->ops_ctx, w, key)`.

2. **`user/wm/wm_main.c`** *(note: `user/wm/app.mk:2` already links `-linput`, so no `app.mk` change is needed)*:

   * Include `<input/repeat.h>`.

   * Add `#define WM_TIMER_KEY_REPEAT 3u` (`user/wm/wm_main.c:28-30`).

   * Update `wm_kq_sync_clients(&srv, changes, (int)WM_MAX_CHANGES - 3)` (reserving 3 timer slots out of `WM_MAX_CHANGES = 4u + 2u * WM_MAX_CLIENTS`).

   * Add `wm_kbd_ctx_t` passed to `on_input_key()`:

     * Calls `bool forwarded = wm_scene_handle_key(ctx->scene, &out);`.

     * Calls `input_repeat_on_key(ctx->repeat, kev, ctx->now_ms, forwarded);`.

     * Syncs `*ctx->repeat_target = ctx->repeat->active ? wm_scene_key_target(ctx->scene) : 0u;`.

   * In the `kevent()` loop:

     * Defer `WM_TIMER_KEY_REPEAT` handling via `bool repeat_timer_fired = false;` (setting `key_repeat_timer_armed = false; repeat_timer_fired = true;` inside the `EVFILT_TIMER` branch).

     * After the `for (int ei = 0; ei < nev; ++ei)` loop drains `WM_UDATA_KBD`, `WM_UDATA_MOUSE`, and all client events (and before `wm_server_flush_all(&srv)`):

       1. Target invalidation check: if `key_repeat.active && wm_scene_key_target(&srv.scene) != key_repeat_target`, call `input_repeat_cancel(&key_repeat); key_repeat_target = 0u;`.

       2. If `repeat_timer_fired && key_repeat.active`: call `input_repeat_tick(&key_repeat, monotonic_ms(), ps2.modifiers, &rep_ev)`. If emitted, dispatch `WM_KEY_REPEAT` via `wm_scene_handle_key(&srv.scene, &out); immediate_present = true;`.

     * Before `kevent()`: re-check target invalidation, then arm/update `WM_TIMER_KEY_REPEAT` (`EV_ADD | EV_ONESHOT`) only when `key_repeat.active` and `(!key_repeat_timer_armed || key_repeat_armed_deadline_ms != key_repeat.next_fire_ms)`, or `EV_DELETE` when `!key_repeat.active && key_repeat_timer_armed`.

   * Cancel `key_repeat` cleanly on shutdown.

3. **Hosttests (`hosttests/cases/test_wm_hotkeys.c`, `hosttests/cases/test_wm_state_machine.c`)**:

   * Verify `wm_scene_handle_key()` returns `false` for intercepted hotkeys (`Alt+Tab`, `Ctrl+Alt+Esc`, `Ctrl+Alt+=/-`, `Super+Left/Right`) and when no target window exists, and `true` when forwarded to a focused or grabbing window.

   * Verify `wm_scene_key_target()` tracks focus switches, window destruction, and keyboard grab acquire/release.

4. **QEMU E2E (`qemutests/`)**:

   * Extend the `terminal-wm` / `wm` QEMU E2E test (or add a targeted subcheck) to send a QMP key hold (`backspace` / `left` arrow press → wait 600 ms → release), verify multiple repeated deletions/moves occur, verify repeat stops after release and on focus switch, and verify idle `loop_wakes` remains 0 when no key is held.

### Verification Gate (`KREP-M2`)

```
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case \
    HOST_TEST_BINARIES="test_wm_hotkeys test_wm_state_machine test_wm_suite test_terminal_suite test_ui_widgets"
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang user
TMPDIR=/tmp make -j4 PROFILE=aarch64-clang user
# Dual-arch headless QEMU E2E (x86_64 terminal-wm & aarch64 test-aarch64-terminal-wm, SMP=1 & 2)

```

## Milestone 3 (`KREP-M3`): Kernel `timer_mod()` + TUI `NORMAL`-Path Software Repeat

### Planned Commits

3. **`kernel/time: add SMP-safe timer_mod() primitive (KREP-M3)`**

   * Add `void timer_mod(timer_t *timer, uint64_t delay_ticks);` to `kernel/include/time/timer.h` and `kernel/time/timer.c` per Spec §4.2 (under `timer_lock`, clamping `jiffies + delay_ticks` at `UINT64_MAX`, never touching `func`, `data`, `type`, or `running`).

   * Add unit tests for `timer_mod()` in `hosttests/cases/test_itimer_suite.c` (`LINK_GROUP_itimer-suite`, which already compiles the real `kernel/time/timer.c` via `itimer_protocol_timer.o` at `hosttests/mk/sched.mk:1281-1306`), covering: idle arm, active reschedule (re-sorted in `timer_list_head`), `UINT64_MAX` overflow clamp, and preservation of `func`/`data`/`type`/`running`.

4. **`kernel/input: add unified NORMAL-path software key repeat for PS/2 and USB HID (KREP-M3)`**

   * **`kernel/include/driver/input_route.h`**: Add `void (*repeat)(const input_ps2_frame_t *frame, uint32_t modifiers);` to `input_route_kbd_sink_t`.

   * **`kernel/driver/keyboard.c`**: Implement `keyboard_repeat_normal_frame()` calling `keyboard_translate_frame(frame, modifiers)` directly (without touching `scancode_ring`) and wire `.repeat = keyboard_repeat_normal_frame` into `keyboard_route_sink`.

   * **`kernel/driver/input_route.c`**:

     * Include `<time/timer.h>` and `<time/clockevent.h>`.

     * Add `KBD_NUMLOCK`, `KBD_SCROLLLOCK`, `KBD_SUPER_L`, `KBD_SUPER_R` definitions alongside `input_route.c:87-93`.

     * Add `repeat_timer`, `repeat_active`, `repeat_slot`, `repeat_epoch`, `repeat_next_jiffies`, `repeat_frame` to `route`.

     * In `input_route_init()`: if `route.initialized`, call `del_timer_sync(&route.repeat_timer)` outside `route.lock` before `memset(&route, 0, sizeof(route))`; then call `init_timer(&route.repeat_timer, route_repeat_timer_cb, NULL, 0)` once.

     * Suppress PS/2 hardware typematic pass-through at `input_route.c:886-887` (`if (prev_down) return;` uniformly for all sources).

     * Implement `route_key_is_repeatable()`, `route_repeat_start_locked()`, `route_repeat_stop_locked()`, and `route_repeat_timer_cb()` per Spec §4.4.

     * Stop repeat on aggregate `1 -> 0` break (including cross-epoch/isolated break and USB hot-unplug release) and in `input_route_bind()`.

   * **Hosttest Mocks & Build Wiring**:

     * **`hosttests/mk/gui.mk:134-137`**: Add `-D_KERNEL_TIMER_H -D_KERNEL_CLOCKEVENT_H` to `ROUTE_HOST_CFLAGS` (matching the existing `-D__SPINLOCK_H__` guard) so `input_route_test_runtime.h` cleanly shadows `<time/timer.h>` and `<time/clockevent.h>` without colliding with the real kernel headers in `test_input_route` and `test_gfx_input`.

     * **`hosttests/mock/input_route_test_runtime.{h,c}`**: Add virtual-tick `jiffies`, `OS01_TICK_HZ`, `timer_t`, `init_timer`, `timer_mod`, `del_timer`, `del_timer_sync`, mock `timer_lock` recording, `.repeat` sink recording, and `input_route_test_advance_ticks()`.

     * **`hosttests/mock/kbd_include/time/{timer,clockevent}.h` (new)** + update `$(TEST_BLD)/input_route_kbd_production.o` prerequisites in `hosttests/mk/drivers.mk:59-65` so `test_i8042_demux` and `test_mouse_init` compile cleanly.

     * **`hosttests/cases/test_input_route.c`**: Update line 1273-1278 assertion and add cases for:

       * USB HID TUI repeat at `40` ticks (`400 ms`) + `4` ticks (`40 ms`) without polluting raw `scancode_ring`.

       * PS/2 TUI repeat at identical cadence with hardware typematic make suppressed.

       * Modifier keys / Caps / PrintScreen / Pause do not arm repeat; changing Shift mid-hold updates `modifiers` snapshot on next repeat.

       * `input_route_bind()` immediately disarms TUI repeat (no leak into `ACTIVE` lease).

       * USB unplug release stops repeat immediately.

       * Stale callback race (`now < repeat_next_jiffies`) exits cleanly without firing early.

       * Recording spinlock asserts `route.lock → timer_lock` order with zero inversion.

5. **`docs(input): record keyboard auto-repeat completion in roadmap and changelog`**

   * Update `docs/roadmap.md` and `docs/changelog.md` once all dual-arch builds, hosttests, and QEMU E2E gates pass.

### Verification Gate (`KREP-M3` & Full Regression)

```
python3 scripts/audit_libc_api.py --audit
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case \
    HOST_TEST_BINARIES="test_itimer_suite test_input_route test_gfx_input test_i8042_demux test_mouse_init"
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host HOST_TEST_JOBS=4

# Dual-arch kernel builds (LOCKDEP=0 and LOCKDEP=1)
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang KERNEL_LOCKDEP=0 lib kernel.bin user
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang KERNEL_LOCKDEP=1 kernel.bin
TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=qemu-virt KERNEL_LOCKDEP=0 lib aarch64-uefi-kernel user
TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=qemu-virt KERNEL_LOCKDEP=1 aarch64-uefi-kernel
TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=rpi5 KERNEL_LOCKDEP=0 aarch64-uefi-kernel

# Dual-arch headless QEMU E2E
# - x86_64: console TUI (PS/2 & USB HID hold Backspace/Arrow) + wm / terminal-wm (SMP=1,2)
# - aarch64: console TUI (USB HID hold Backspace/Arrow) + test-aarch64-terminal-wm (SMP=1,2)

```

## Rollback & Risk Mitigation

* **Zero wire-protocol risk**: `wm.ipc` is untouched (`WM_KEY_REPEAT = 2` is already frozen in `v1`/`v2`), so `libwm.so` ABI and `tools/wm-viewer` stay 100% compatible.

* **Independent rollback per domain**: `KREP-M1/M2` (GUI) and `KREP-M3` (kernel TUI) are cleanly decoupled; either milestone can be reverted independently without breaking the other.

* **SMP / Lockdep safety**: All kernel timer mutations use `timer_mod()` / `del_timer()` under `route.lock` with monotonic lock order `i8042_lock → route.lock → {timer_lock, NORMAL sink}` and zero `del_timer_sync()` calls under lock.