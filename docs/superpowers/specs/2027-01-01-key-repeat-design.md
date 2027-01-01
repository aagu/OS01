# OS01 Keyboard Auto-Repeat (Key Repeat) Design Spec

- **Date**: 2027-01-01
- **Target Branch**: `feat/key-repeat`
- **Target Repo Path**: `docs/superpowers/specs/2027-01-01-key-repeat-design.md`
- **Status**: Approved (Subagent Reviewed)

---

## 1. Motivation & Problem Statement

In OS01, holding down a keyboard key (such as Backspace to continuously delete characters or Arrow keys to continuously move the cursor) currently fails to trigger continuous key events across almost all real-world usage paths:

1. **GUI Path (`user/wm` → `/dev/keyboard` `ACTIVE` lease → `libinput` → `WM_EVT_KEY`) — Broken on ALL architectures and ALL keyboards**:
   - `libinput/src/ps2.c:131-132` (`ps2_emit()`) explicitly suppresses duplicate make frames (`if (ps2_is_pressed(st, slot)) return 0;`), enforced by `hosttests/cases/test_libinput.c:38`.
   - `user/wm/wm_main.c` only registers two on-demand `EVFILT_TIMER` timers (`WM_TIMER_FRAME` and `WM_TIMER_PS2`) and has no software key-repeat timer.
   - Meanwhile, the entire upper GUI stack is already repeat-aware:
     - `libinput/include/input/input.h` defines `INPUT_KEY_REPEAT = 2`.
     - `libwm/proto/wm.ipc` defines `WM_KEY_REPEAT = 2` (and `tools/wm-viewer/wm_viewer_sdl.c:667` already emits `WM_KEY_REPEAT` from host SDL2).
     - `user/wm/wm_scene.c:2753` already suppresses `WM_KEY_REPEAT` for intercepted global hotkeys and forwards non-suppressed repeats to the active target window.
     - `user/terminal/terminal_key.c` already accepts `WM_KEY_REPEAT` for Backspace, Arrow keys, navigation keys, characters, and `Shift+PageUp/PageDown/Home/End` scrollback, while gating `Ctrl+Shift+C/V/Zoom` to `WM_KEY_DOWN` only (`terminal_key.c:108`).
     - `libui/src/ui_widgets_input.c:343` (`TextField`) already accepts `UI_KEY_ACTION_REPEAT` for Backspace, Delete, Left/Right, and text input, while gating Enter submission to `UI_KEY_ACTION_DOWN`.
     - `user/wm_shell/shell_wm_bridge.c:71` already accepts `WM_KEY_DOWN || WM_KEY_REPEAT`, and `user/doom/doom_input.c:250` already ignores `INPUT_KEY_REPEAT`.

2. **TUI / Console Path (`/bin/console`, `ash`, `dte` → `/dev/tty` via `NORMAL` sink) — Broken on ALL USB HID keyboards (including AArch64)**:
   - On `x86_64` PS/2 (`i8042`), the keyboard controller emits hardware typematic make bytes and `kernel/driver/input_route.c:886-887` explicitly passes them through (`if (!(source == INPUT_SRC_PS2 && (prev_owners & INPUT_SRC_PS2))) return;`), relying on unconfigured BIOS/i8042 defaults (~500 ms delay, ~10.9 Hz rate).
   - On USB HID keyboards (`kernel/driver/xhci_hid.c` + `kernel/driver/usb_hid_report.c`) — which are the **only** physical keyboards on `aarch64` (Raspberry Pi 5, Orange Pi 6 Plus, QEMU `virt`) and common on `x86_64` — USB HID Boot Protocol reports are stateful snapshots (`report[2..7]`). `usb_hid_keyboard_update()` emits only edge transitions (make on `0 -> 1`, break on `1 -> 0`), and `input_route.c:886-887` drops non-PS/2 repeated makes. Thus USB HID keyboards produce **zero** repeats in TUI mode.

### Goals

- Support deterministic, consistent key auto-repeat on **both GUI (`user/wm`) and TUI (`/dev/tty` / `/bin/console`) paths**.
- Provide identical feel across **both PS/2 (`i8042`) and USB HID (`xhci_hid`)** keyboards on **both `x86_64-clang` and `aarch64-clang`**.
- Preserve all existing OS01 hard invariants:
  - Zero `wm.ipc` wire protocol breakage (reuse `WM_KEY_REPEAT = 2`).
  - Zero idle wakeups in `user/wm` (`kqueue` `EVFILT_TIMER | EV_ONESHOT` armed only while a repeatable key is held).
  - Zero floating-point instructions in `libinput.a` and kernel code.
  - Zero lock-order inversions or SMP data races under `CONFIG_KERNEL_LOCKDEP=1` and SMP.
  - Zero regression to `user/doom`, `tools/wm-viewer`, or `libgui` ABI parity.

### Non-Goals (Out of Scope for v1)

- Runtime user-configurable delay/rate via `/bin/settings` or `wm.ipc` protocol extensions (deferred to a follow-up `desktop_config` + `WM_REQ_SHELL_SET_CONFIG` extension; data structures in this spec expose `delay_ms` / `interval_ms` fields so configuration can be wired later without ABI churn).
- Hardware PS/2 `0xF3` typematic rate programming (superseded by unified software repeat).
- Per-key repeat curves or acceleration.

---

## 2. Architectural Decision: Dual-Domain Software Repeat

We evaluated two architectures:

| Option | Design | Pros | Cons | Verdict |
| :--- | :--- | :--- | :--- | :--- |
| **A. Kernel-only synthesis into `/dev/keyboard`** | Synthesize repeated Set 1 make bytes in `input_route.c` for both `NORMAL` and `ACTIVE` queues. | Single timer in kernel. | Kernel has no visibility into WM focus changes, window closes, `Alt+Tab`, or keyboard grabs (causing phantom repeats into newly focused windows); breaks `libinput/src/ps2.c` pure-edge contract (`test_libinput.c:38`) and leaks synthetic repeats to raw `/dev/keyboard` readers such as `user/doom`. | **Rejected** |
| **B. Dual-domain software repeat (Compositor for GUI + `input_route` `NORMAL` for TUI)** | Keep raw `/dev/keyboard` & `libinput` PS/2 decoder purely edge-triggered; run software repeat in `user/wm` for GUI (`ACTIVE` lease) and in `input_route.c` **strictly for `NORMAL` TTY translation** when `!route.lease_active`. | Clean Wayland + Linux VT separation; focus/grab/hotkey cancellation is atomic inside `user/wm`; zero phantom repeats on focus switch; zero raw `/dev/keyboard` pollution; PS/2 and USB HID behave identically in both TUI and GUI; remote `wm-viewer` (SDL2) does not double-repeat. | Two small, independent repeat state machines (one pure C11 in `libinput`, one kernel timer in `input_route.c`). | **Selected** |

### Default Timing Parameters (Unified Across GUI and TUI)

| Parameter | Value | Rationale |
| :--- | :--- | :--- |
| **Initial delay (`delay_ms`)** | `400 ms` | Standard desktop/terminal ergonomics; exact `40` ticks at `OS01_TICK_HZ = 100` (10 ms/tick). |
| **Repeat interval (`interval_ms`)** | `40 ms` (`25 Hz`) | Smooth deletion/navigation without saturating PTY/WM queues; exact `4` ticks at `OS01_TICK_HZ = 100` with zero rounding jitter. |

---

## 3. Domain 1: GUI Path (`libinput` + `user/wm`)

### 3.1 Pure Repeat State Machine in `libinput` (`<input/repeat.h>`, `libinput/src/repeat.c`)

To keep `user/wm` clean and make all repeat edge cases 100% unit-testable in hosttests without `kqueue` or `/dev/keyboard`, add a pure, stack-allocatable, zero-IO, zero-lock, zero-FP state machine to `libinput.a`:

```c
/* libinput/include/input/repeat.h */
#ifndef _INPUT_REPEAT_H
#define _INPUT_REPEAT_H

#include <stdbool.h>
#include <stdint.h>
#include <input/input.h>

#define INPUT_REPEAT_DEFAULT_DELAY_MS    400u
#define INPUT_REPEAT_DEFAULT_INTERVAL_MS 40u

typedef struct {
    uint32_t delay_ms;       /* Initial delay before first repeat (0 = disabled) */
    uint32_t interval_ms;    /* Interval between subsequent repeats (0 = disabled) */
    bool     active;         /* True while a repeatable key is tracked */
    uint16_t physical_key;   /* Currently repeating Set 1 physical key */
    uint64_t next_fire_ms;   /* Monotonic deadline (ms) for next repeat */
} input_repeat_state_t;

void input_repeat_init(input_repeat_state_t *st,
                       uint32_t delay_ms, uint32_t interval_ms);

void input_repeat_cancel(input_repeat_state_t *st);

/* Notify the state machine of a physical key edge event.
 * - On INPUT_KEY_DOWN:
 *     - If input_ps2_is_modifier_key(ev->physical_key) is true: do NOT alter
 *       active repeat target (modifiers never repeat and do not cancel an
 *       already-held repeatable key).
 *     - Else if allow_repeat is true && st->delay_ms > 0 && st->interval_ms > 0:
 *       arm/replace active repeat target (last-key-wins) with
 *       next_fire_ms = now_ms + delay_ms.
 *     - Else (e.g., intercepted WM hotkey or repeat disabled): cancel any
 *       active repeat so a hotkey chord never leaves a stale repeat running.
 * - On INPUT_KEY_UP:
 *     - If st->active && ev->physical_key == st->physical_key: cancel.
 * - On INPUT_KEY_REPEAT: no-op.
 */
void input_repeat_on_key(input_repeat_state_t *st,
                         const input_key_event_t *ev,
                         uint64_t now_ms,
                         bool allow_repeat);

/* Compute remaining milliseconds until next repeat fire.
 * Returns false if not active (caller must disarm/delete timer).
 * Returns true and writes *out_delay_ms (>= 1u when remaining > 0, or 0u if
 * due immediately) when active. */
bool input_repeat_next_timeout_ms(const input_repeat_state_t *st,
                                  uint64_t now_ms,
                                  uint64_t *out_delay_ms);

/* Check if a repeat is due at now_ms.
 * If due, fills *out_ev with:
 *   - physical_key = st->physical_key
 *   - modifiers    = current_modifiers (live snapshot from input_ps2_state_t)
 *   - codepoint    = recomputed ASCII from (physical_key, current_modifiers)
 *                    via shared internal helper input_ps2_translate_key()
 *                    (0 if extended, modifier/lock, or Ctrl/Alt/Super active)
 *   - action       = INPUT_KEY_REPEAT
 * Advances next_fire_ms by interval_ms (clamped to now_ms + interval_ms if
 * stall/lag skipped multiple periods, preventing burst catch-up storms).
 * Returns 1 if an event was emitted, 0 otherwise. */
int input_repeat_tick(input_repeat_state_t *st,
                      uint64_t now_ms,
                      uint16_t current_modifiers,
                      input_key_event_t *out_ev);
#endif
```

**Shared Translation Helper (`libinput/src/ps2_internal.h`)**:
- Extract `ps2_ctrl_alt_active()` (`libinput/src/ps2.c:67-72`) and `ps2_translate()` (`libinput/src/ps2.c:74-83`) into a private header `libinput/src/ps2_internal.h` (`static inline uint32_t input_ps2_translate_key(uint16_t physical_key, uint16_t modifiers)`), returning `0` when `input_ps2_is_modifier_key(physical_key)`, `(physical_key & INPUT_PS2_KEY_E0) != 0`, or Ctrl/Alt/Super is active, else calling `input_ps2_scancode_to_ascii()`.
- Both `ps2.c` and `repeat.c` call `input_ps2_translate_key()`, guaranteeing bit-exact `codepoint` parity between initial `INPUT_KEY_DOWN` and subsequent `INPUT_KEY_REPEAT` events.

**Key Invariants of `input_repeat`**:
1. **No Burst Catch-Up Storm**: If the system stalls (e.g., QEMU pause or heavy frame) and `now_ms >= st->next_fire_ms + st->interval_ms`, `input_repeat_tick()` emits **at most 1** repeat event per tick and resets `st->next_fire_ms = now_ms + st->interval_ms`.
2. **Live Modifier Recomputation**: Recomputing `codepoint` from `current_modifiers` ensures that releasing or pressing `Shift`/`Ctrl`/`Alt` while holding a key immediately updates the repeated `modifiers` and `codepoint`.
3. **Pure Edge Contract Preserved in `ps2.c`**: `input_ps2_feed()` continues to return `0` on duplicate make bytes (`hosttests/cases/test_libinput.c:38` remains intact; `user/doom` and `libgui` are unaffected).
4. **Build & Audit Compliance**: Add `repeat.c` and `include/input/repeat.h` to `libinput/Makefile`; zero FP instructions (`-mgeneral-regs-only` / `-mno-sse`), zero external deps beyond `libc`.

### 3.2 `user/wm` Integration (`wm_scene.{h,c}` + `wm_main.c`)

1. **`user/wm/wm_scene.{h,c}`**:
   - Add a helper:
     ```c
     wm_win_handle_t wm_scene_key_target(const wm_scene_t *scene);
     ```
     returning `scene->keyboard_grab_win != 0 ? scene->keyboard_grab_win : scene->focused_win`.
   - Change `wm_scene_handle_key()` return type from `void` to `bool`:
     - Returns `true` **only** inside `if (w)` (`user/wm/wm_scene.c:2896-2899`) after `scene->ops.emit_key(scene->ops_ctx, w, key)` is invoked.
     - Returns `false` if intercepted by a global hotkey (`Ctrl+Alt+Esc`, `Ctrl+Alt+=/-/0`, `Alt+Tab`, `Alt+F4`, `Super+*`, etc.), suppressed, or no target window exists (`target == 0` or `w == NULL`).
   - Verified callers across the repository (`user/wm/wm_main.c:221`, `hosttests/cases/test_desktop_wm_e2e.c`, `hosttests/cases/test_wm_hotkeys.c`, `hosttests/cases/test_wm_shell_protocol.c`, `hosttests/cases/test_wm_suite.c`) remain source-compatible (ignoring the `bool` return where unused).

2. **`user/wm/wm_main.c`**:
   - Define `#define WM_TIMER_KEY_REPEAT 3u`.
   - Reserve 3 timer slots in `wm_kq_sync_clients(&srv, changes, (int)WM_MAX_CHANGES - 3)` (`WM_MAX_CHANGES` is `4u + 2u * WM_MAX_CLIENTS`, so 3 timer slots fit safely with 1 spare).
   - Maintain:
     ```c
     input_repeat_state_t key_repeat;
     wm_win_handle_t      key_repeat_target = 0;
     bool                 key_repeat_timer_armed = false;
     uint64_t             key_repeat_armed_deadline_ms = 0;
     ```
     initialized via `input_repeat_init(&key_repeat, INPUT_REPEAT_DEFAULT_DELAY_MS, INPUT_REPEAT_DEFAULT_INTERVAL_MS)`.
   - **Inside `on_input_key()`**:
     - Pass a small context struct `{ wm_scene_t *scene; input_repeat_state_t *repeat; wm_win_handle_t *repeat_target; uint64_t now_ms; }` to `input_dev_drain_keyboard()`.
     - Call `bool forwarded = wm_scene_handle_key(scene, &out);`.
     - Call `input_repeat_on_key(repeat, kev, now_ms, forwarded);`.
     - If `repeat->active`, record `*repeat_target = wm_scene_key_target(scene);`; else `*repeat_target = 0;`.
   - **Same-Batch Ordering Guard (`KEY_UP` & Focus Changes Beat Timer)**:
     - Inside the `for (int ei = 0; ei < nev; ++ei)` `kevent()` loop, when `ev->filter == EVFILT_TIMER && ev->ident == WM_TIMER_KEY_REPEAT`, set `key_repeat_timer_armed = false; repeat_timer_fired = true;` without dispatching immediately.
     - **After** the `for (ei)` loop finishes draining `WM_UDATA_KBD`, `WM_UDATA_MOUSE`, and all client reads/disconnects (and before `wm_server_flush_all(&srv)`):
       1. Check focus/target invalidation: if `key_repeat.active && wm_scene_key_target(&srv.scene) != key_repeat_target`, call `input_repeat_cancel(&key_repeat); key_repeat_target = 0;`.
       2. If `repeat_timer_fired && key_repeat.active`: call `input_repeat_tick(&key_repeat, monotonic_ms(), ps2.modifiers, &rep_ev)`. If emitted, convert to `wm_evt_key_t` (`action = WM_KEY_REPEAT`) and call `wm_scene_handle_key(&srv.scene, &out); immediate_present = true;`.
     - This guarantees: (a) a `KEY_UP` in the same `kevent()` batch cancels repeat before it can fire; (b) a mouse click, client disconnect, `Alt+Tab`, window close, or grab change in the same batch cancels repeat before it can fire; (c) the emitted `WM_EVT_KEY` is flushed immediately in the same iteration.
   - **On-Demand `EVFILT_TIMER` Management**:
     - Verified in `kernel/fs/kqueue.c:427-445`: `EV_ADD | EV_ONESHOT` on an existing `EVFILT_TIMER` knote updates `period_ns` and `deadline_ns` in-place (no `EV_DELETE` needed when replacing a deadline).
     - Before `kevent()`:
       - First re-check target invalidation (`if (key_repeat.active && wm_scene_key_target(&srv.scene) != key_repeat_target) { input_repeat_cancel(&key_repeat); key_repeat_target = 0; }`).
       - If `key_repeat.active`:
         - Compute `rem` via `input_repeat_next_timeout_ms(&key_repeat, now_ms, &rem)`.
         - If `!key_repeat_timer_armed || key_repeat_armed_deadline_ms != key_repeat.next_fire_ms`:
           emit `EV_SET(&changes[nchanges++], WM_TIMER_KEY_REPEAT, EVFILT_TIMER, EV_ADD | EV_ONESHOT, 0, (int64_t)(rem > 0 ? rem : 1u), NULL);`
           set `key_repeat_timer_armed = true; key_repeat_armed_deadline_ms = key_repeat.next_fire_ms;`.
       - Else if `key_repeat_timer_armed`:
         - emit `EV_SET(&changes[nchanges++], WM_TIMER_KEY_REPEAT, EVFILT_TIMER, EV_DELETE, 0, 0, NULL);`
         - set `key_repeat_timer_armed = false; key_repeat_armed_deadline_ms = 0;`.
   - **Remote `wm-viewer` Isolation**: TCP clients inject `WM_EVT_KEY` directly via `wm_server.c` (`WM_KEY_REPEAT` already generated by host SDL2), completely bypassing `key_repeat`.
   - **Shutdown / Error Note**: `drain_keyboard()` (`user/wm/wm_main.c:224-227`) / `input_dev_drain_keyboard()` (`libinput/src/device.c:24-51`) currently stops reading on `read() <= 0` without a lease-reset path; on WM exit or any future lease-recovery reset, call `input_repeat_cancel(&key_repeat)`.

---

## 4. Domain 2: TUI / Console Path (Kernel `timer.c` + `input_route.c` + `keyboard.c`)

### 4.1 Scope & Contract

- Software key repeat in the kernel applies **exclusively to the `NORMAL` (unleased) TTY translation path** (`!route.lease_active`).
- It does **not** inject synthetic repeat bytes into `/dev/keyboard`'s `ACTIVE` queue or into `keyboard.c`'s `scancode_ring` (raw `/dev/keyboard` readers continue to see clean edge frames only).
- Both `INPUT_SRC_PS2` and `INPUT_SRC_USB` are treated identically: PS/2 hardware typematic repeats are suppressed at `route_publish_frame_locked()`, and a single kernel `timer_t` inside `input_route.c` drives TUI repeat for whichever source pressed the key.

### 4.2 SMP-Safe Timer Modification Primitive (`kernel/include/time/timer.h` & `kernel/time/timer.c`)

`init_timer()` (`kernel/time/timer.c:57-66`) writes `timer->list`, `timer->func`, `timer->data`, `timer->active = 0`, and `timer->running = 0` **without holding `timer_lock`**. Calling `init_timer()` on a shared `timer_t` whose callback may be executing on another CPU (`do_timer()` at `kernel/time/timer.c:150-156`) causes a data race and clobbers `timer->running`.

Therefore, add a `timer_lock`-protected helper in `kernel/time/timer.c` and declare it in `kernel/include/time/timer.h`:

```c
/* Atomically (re-)arm an already-initialized generic timer to fire after
 * `delay_ticks` ticks from current `jiffies`. Safe to call whether the timer
 * is idle, active (removes and re-inserts), or currently executing its
 * callback on this or another CPU; never modifies func, data, type, or
 * running. */
void timer_mod(timer_t *timer, uint64_t delay_ticks)
{
    if (!timer)
        return;

    uint64_t flags = spin_lock_irqsave(&timer_lock);
    timer_remove_locked(timer);
    uint64_t cur = jiffies;
    timer->expire_jiffies = (delay_ticks > UINT64_MAX - cur)
                                ? UINT64_MAX
                                : (cur + delay_ticks);
    timer_insert_locked(timer);
    spin_unlock_irqrestore(&timer_lock, flags);
}
```

### 4.3 Sink Interface Extension (`kernel/include/driver/input_route.h` & `kernel/driver/keyboard.c`)

Extend `input_route_kbd_sink_t` with an optional `repeat` callback (designated initializers in existing mocks remain backward-compatible; `NULL` is a no-op):

```c
typedef struct {
    void     (*publish)(const input_ps2_frame_t *frame, uint32_t modifiers);
    void     (*repeat)(const input_ps2_frame_t *frame, uint32_t modifiers);
    int      (*read)(uint64_t offset, uint64_t size, void *buf);
    uint32_t (*poll)(uint32_t requested, struct poll_table *pt);
    void     (*reset)(void); /* drain raw backlog and wake old NORMAL pollers */
} input_route_kbd_sink_t;
```

In `kernel/driver/keyboard.c`:
```c
static void keyboard_repeat_normal_frame(const input_ps2_frame_t *frame,
                                         uint32_t modifiers)
{
    if (kbd_tty) {
        keyboard_translate_frame(frame, modifiers);
    }
}
```
Wire `.repeat = keyboard_repeat_normal_frame` into `keyboard_route_sink`.
Result:
- Initial press (`publish`) pushes raw bytes to `scancode_ring` + translates to `kbd_tty`.
- Software repeat (`repeat`) translates directly to `kbd_tty` (Backspace `\b`, Arrow VT100 `\x1b[A/B/C/D`, Home/End, Delete `\x7f`, ASCII/Ctrl chars) without filling or overflowing `scancode_ring`.

### 4.4 Kernel Timer State Machine in `kernel/driver/input_route.c`

Add missing lock/super key definitions alongside `kernel/driver/input_route.c:87-93`:
```c
#define KBD_NUMLOCK    0x45
#define KBD_SCROLLLOCK 0x46
#define KBD_SUPER_L    (INPUT_PS2_KEY_E0 | 0x5B)
#define KBD_SUPER_R    (INPUT_PS2_KEY_E0 | 0x5C)
```

Add to `static struct { ... } route;`:
```c
#define INPUT_ROUTE_REPEAT_DELAY_TICKS    ((400ULL * OS01_TICK_HZ + 999ULL) / 1000ULL) /* 40 ticks = 400ms */
#define INPUT_ROUTE_REPEAT_INTERVAL_TICKS ((40ULL  * OS01_TICK_HZ + 999ULL) / 1000ULL) /* 4 ticks  = 40ms  */

timer_t           repeat_timer;
int               repeat_active;
uint16_t          repeat_slot;
uint64_t          repeat_epoch;
uint64_t          repeat_next_jiffies;
input_ps2_frame_t repeat_frame;
```

#### Repeatable Key Filter

Exclude non-repeatable keys (`route_key_is_repeatable(const input_ps2_frame_t *frame, uint16_t slot)`):
- `frame->is_special` (PrintScreen, Pause) → `false`
- Modifiers and locks: `KBD_SHIFT_L`, `KBD_SHIFT_R`, `KBD_CTRL_L`, `KBD_CTRL_R`, `KBD_ALT_L`, `KBD_ALT_R`, `KBD_CAPS`, `KBD_NUMLOCK`, `KBD_SCROLLLOCK`, `KBD_SUPER_L`, `KBD_SUPER_R` → `false`
- All other ordinary keys (Backspace `0x0E`, Arrows `0x148`/`0x150`/`0x14B`/`0x14D`, Delete `0x153`, Home/End, PageUp/PageDown, Enter, Tab, Space, printable ASCII, etc.) → `true`.

#### Lifecycle & State Transitions

1. **One-Time Timer Initialization (`input_route_init()`)**:
   - `input_route_init()` is single-threaded boot / hosttest-reset only.
   - If `route.initialized`, call `del_timer_sync(&route.repeat_timer)` **outside** `route.lock` before `memset(&route, 0, sizeof(route))` so no in-flight callback or dangling list node can survive a reset.
   - After `spin_init(&route.lock)` and `list_init(&route.poll)`, initialize the timer **once**:
     `init_timer(&route.repeat_timer, route_repeat_timer_cb, NULL, 0);`
   - `repeat_timer.func`, `repeat_timer.data`, and `repeat_timer.type` are **never mutated again**.

2. **`route_repeat_stop_locked()`** (under `route.lock`):
   - `route.repeat_active = 0;`
   - `del_timer(&route.repeat_timer);` (non-blocking; safe under `route.lock`).

3. **`route_repeat_start_locked(const input_ps2_frame_t *frame, uint16_t slot)`** (under `route.lock`):
   - `route.repeat_active = 1;`
   - `route.repeat_slot = slot;`
   - `route.repeat_epoch = route.epoch;`
   - `route.repeat_frame = *frame;`
   - `route.repeat_next_jiffies = jiffies + INPUT_ROUTE_REPEAT_DELAY_TICKS;`
   - `timer_mod(&route.repeat_timer, INPUT_ROUTE_REPEAT_DELAY_TICKS);`

4. **In `route_publish_frame_locked()`**:
   - Step 4 (edge filtering at `input_route.c:883-895`): Change from allowing PS/2 typematic to **strict aggregate edge filtering for all sources**:
     ```c
     if (tracked) {
         if (frame->is_make) {
             if (prev_down)
                 return;
         } else {
             if (new_down)
                 return;
         }
         if (!frame->is_special)
             route.logical_down[slot] = frame->is_make ? 1 : 0;
     }
     ```
   - After Step 5 (`publish`), if `!route.lease_active && tracked`:
     - If `frame->is_make`:
       - If `route_key_is_repeatable(frame, slot)` → `route_repeat_start_locked(frame, slot)`.
       - (Modifier press/release does **not** cancel an active repeat; the next timer fire reads the live `route_logical_snapshot_locked()`.)
     - Else (`!frame->is_make`, aggregate `1 -> 0` release):
       - If `route.repeat_active && route.repeat_slot == slot` → `route_repeat_stop_locked()`.
   - Also in Steps 2 & 3 (cross-epoch / isolated break): if `route.repeat_active && route.repeat_slot == slot && prev_down && !new_down`, call `route_repeat_stop_locked()`.

5. **In `input_route_bind()`**:
   - Immediately call `route_repeat_stop_locked()` when transitioning from `NORMAL` to `ACTIVE` lease so no TUI repeat can fire after GUI takes ownership.

6. **USB Hot-Unplug Safety**:
   - When a USB keyboard is unplugged while a key is held, `xhci_hid_emit_pending_releases()` emits break frames via `input_route_keyboard_usb_frames()`, driving `phys_owners[slot]` to `0` and calling `route_repeat_stop_locked()`.

#### Timer Callback & Lock-Order Proof (`KERNEL_LOCKDEP=1` & SMP)

```c
static void route_repeat_timer_cb(void *unused)
{
    (void)unused;
    uint64_t flags = spin_lock_irqsave(&route.lock);

    if (!route.repeat_active ||
        route.lease_active ||
        route.epoch != route.repeat_epoch ||
        route.repeat_slot >= ROUTE_KEY_SLOTS ||
        route.phys_owners[route.repeat_slot] == 0 ||
        route.isolated[route.repeat_slot]) {
        route.repeat_active = 0;
        spin_unlock_irqrestore(&route.lock, flags);
        return;
    }

    /* Stale callback guard: if a newer key press pushed repeat_next_jiffies
     * forward via timer_mod() while this callback was waiting for route.lock,
     * do not fire early; timer_mod() already scheduled the new deadline. */
    uint64_t now = jiffies;
    if ((int64_t)(now - route.repeat_next_jiffies) < 0) {
        spin_unlock_irqrestore(&route.lock, flags);
        return;
    }

    if (route.kbd_sink && route.kbd_sink->repeat) {
        route.kbd_sink->repeat(&route.repeat_frame,
                               route_logical_snapshot_locked());
    }

    route.repeat_next_jiffies = now + INPUT_ROUTE_REPEAT_INTERVAL_TICKS;
    timer_mod(&route.repeat_timer, INPUT_ROUTE_REPEAT_INTERVAL_TICKS);

    spin_unlock_irqrestore(&route.lock, flags);
}
```

**Deadlock-Freedom & SMP Race-Freedom Proof**:
- Verified in `kernel/time/timer.c:150-156`: `do_timer()` sets `timer->running = 1`, **releases `timer_lock`**, invokes `timer->func(timer->data)` unlocked, then re-acquires `timer_lock` and clears `timer->running = 0`.
- Every call site (`route_repeat_timer_cb`, `route_publish_frame_locked`, `input_route_bind`) acquires `route.lock` first and then calls `timer_mod()` or `del_timer()`, which acquire `timer_lock`. Global lock order is strictly **`i8042_lock` (if PS/2 IRQ) → `route.lock` → `{timer_lock, NORMAL sink/tty lock}`**, never inverted.
- Because `init_timer()` is called **only once** during `input_route_init()`, `timer_mod()` never touches `timer->func`, `timer->data`, `timer->type`, or `timer->running`, eliminating all unlocked struct-mutation races.
- Because `del_timer_sync()` is **never** called under `route.lock`, a concurrent callback on another CPU waiting for `route.lock` acquires it after the stopper unlocks, sees either `!route.repeat_active` or `(int64_t)(now - route.repeat_next_jiffies) < 0`, and exits cleanly.

### 4.5 Hosttest Mock Compatibility for `input_route.c`

`kernel/driver/input_route.c` is host-compiled into 4 hosttest binaries (`hosttests/mk/gui.mk:127,153,177` and `hosttests/mk/drivers.mk:59,70,106`):
1. `test_input_route.elf` (`hosttests/mock/input_route_test_runtime.{h,c}`)
2. `test_gfx_input.elf` (shares `input_route_production.o` + `input_route_runtime.o`)
3. `test_i8042_demux.elf` (`hosttests/mk/drivers.mk` `input_route_kbd_production.o` + `hosttests/mock/kbd_include/`)
4. `test_mouse_init.elf` (shares `input_route_kbd_production.o`)

Required mock updates:
- **`hosttests/mock/input_route_test_runtime.{h,c}`**:
  - Provide deterministic virtual-tick timer support (`jiffies`, `OS01_TICK_HZ = 100ULL`, `timer_t`, `init_timer`, `timer_mod`, `del_timer`, `del_timer_sync`) plus test helpers `input_route_test_advance_ticks(uint64_t ticks)`, `input_route_test_normal_repeat_count()`, and `input_route_test_normal_repeat_last_key()`.
  - Acquire/release a mock `timer_lock` inside `timer_mod()` / `del_timer()` so the recording spinlock verifies `route.lock → timer_lock` order.
  - Wire `.repeat` into `input_route_test_kbd_sink` (`hosttests/mock/input_route_test_runtime.c:422-427`).
- **`hosttests/mock/kbd_include/time/{timer,clockevent}.h`**:
  - Provide minimal inline stubs (`OS01_TICK_HZ = 100ULL`, `jiffies`, `timer_t`, `init_timer`, `timer_mod`, `del_timer`, `del_timer_sync`) and add them as prerequisites of `$(TEST_BLD)/input_route_kbd_production.o` in `hosttests/mk/drivers.mk:59-65`.
- **`hosttests/cases/test_input_route.c`**:
  - Update the old assertion at `test_input_route.c:1273-1278` (`PS/2 typematic repeat still goes to NORMAL`) to verify the unified software-repeat contract: PS/2 hardware typematic make bytes are suppressed while held, and advancing virtual ticks fires `repeat` callbacks for **both** PS/2 and USB HID at `40` ticks (400 ms) and every `4` ticks (40 ms) thereafter.

---

## 5. Consumer Audit & Edge Cases

| Consumer | Current Repeat Handling | Action Needed |
| :--- | :--- | :--- |
| `user/terminal/terminal_key.c` | Accepts `WM_KEY_REPEAT` for Backspace, Arrows, Delete, Home/End, ASCII, Shift+PgUp/PgDn; rejects `WM_KEY_REPEAT` for `Ctrl+Shift+C/V/Zoom`. | None (already ready). |
| `user/terminal/console.c` | Reads translated bytes from `/dev/tty` (`tty_push_input`). | None (automatically gains TUI repeat on PS/2 and USB HID). |
| `libui/src/ui_widgets_input.c` | `TextField` accepts `UI_KEY_ACTION_REPEAT` for Backspace, Delete, Left/Right, text; Enter is `DOWN`-only. | None (already ready). |
| `user/wm_shell/shell_wm_bridge.c` | Accepts `WM_KEY_DOWN \|\| WM_KEY_REPEAT`. | None (already ready). |
| `user/doom/doom_input.c` | Explicitly ignores `INPUT_KEY_REPEAT` and reads `/dev/keyboard` directly. | None (unaffected). |
| `tools/wm-viewer/wm_viewer_sdl.c` | Sends `WM_KEY_REPEAT` from host SDL2 over TCP. | None (bypasses WM local repeat timer; no double repeat). |

---

## 6. Verification & Acceptance Criteria

1. **API & Static Audits**:
   - `python3 scripts/audit_libc_api.py --audit`
   - `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog`
   - Dual-arch `test-archive-audit` (`x86_64-clang` & `aarch64-clang`) and zero-FP check on `libinput.a` (`repeat.o`).
2. **Hosttests (C Unit & Concurrency)**:
   - `test_libinput` (expanded with `input_repeat_*` cases: delay/interval, last-key-wins, modifier immunity, live Shift/Ctrl recomputation, stall anti-burst, cancel).
   - `test_input_route` (expanded with TUI software repeat for USB HID + PS/2, lease-bind cancellation, USB unplug release cancellation, stale-callback guard, `route.lock → timer_lock` order).
   - `test_gfx_input`, `test_i8042_demux`, `test_mouse_init`, `test_wm_hotkeys`, `test_wm_state_machine`, `test_wm_suite`, `test_terminal_suite`, `test_ui_widgets`.
3. **Dual-Arch Kernel & Userspace Builds**:
   - `x86_64-clang` with `KERNEL_LOCKDEP=0` and `KERNEL_LOCKDEP=1` (`lib`, `kernel.bin`, `user`).
   - `aarch64-clang` (`qemu-virt` with `KERNEL_LOCKDEP=0` & `1`, `rpi5` with `KERNEL_LOCKDEP=0`; `lib`, `aarch64-uefi-kernel`, `user`).
4. **Dual-Arch Headless QEMU E2E**:
   - `x86_64` & `aarch64` `terminal-wm` / `wm` suites: verify zero idle `loop_wakes` regression, plus QMP key hold-and-release test verifying multiple Backspace deletions / arrow cursor moves during hold and immediate stop on release and focus switch.
   - `aarch64` USB HID TUI (`/bin/console`): verify holding Backspace / Arrow keys via QMP `input-send-event` (press → sleep 600 ms → release) produces multiple deletes / cursor movements on `ash`.
