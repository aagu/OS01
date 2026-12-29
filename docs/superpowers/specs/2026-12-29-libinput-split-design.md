# `libinput` Split Design Spec (Pre-GUI-7B)

- **Date**: 2026-12-29
- **Branch**: `feat/libinput-split` (stacked on `feat/gui-7a-theme-broadcast` `90de6ed`)
- **Status**: Approved for Implementation

## 1. Motivation & Goals

In `GUI-7A`, OS01 locked in the 4-library GUI architecture (`libgfx` / `libinput` / `libwm` / `libui`, with `libgui` frozen as a legacy compatibility layer slated for retirement). Before starting `GUI-7B` (`libui.so` declarative UI core), raw physical input decoding still lives inside `libgui`:

- `user/wm/wm_main.c`, `user/doom/doom_input.{h,c}`, and `user/terminal/terminal_key.c` all include `<gui/gui_input_ps2.h>` (which transitively pulls in `<gui/gui_input.h>` and `<gui/gui_platform.h>`).
- `user/doom` links `-lgui` solely for `gui_ps2_*`.
- Raw `/dev/keyboard` and `/dev/mouse` non-blocking open, packet draining, bounds clamping, and motion coalescing are duplicated across `user/wm/wm_main.c` and `libgui/src/input.c`.

Splitting out a standalone, `libc`-only **`libinput`** (`libinput.a`, `<input/*.h>`) eliminates this coupling so `user/wm`, `user/terminal`, `user/doom`, and future direct-FB/bare-metal tools never depend on `libgui` for physical input.

## 2. Architecture & Dependency Boundaries

| Library | Allowed Dependencies | Responsibility |
| :--- | :--- | :--- |
| **`libinput`** (`libinput.a`) | `kernel-headers` (`<uapi/mouse.h>`), `libc` | Physical input event types, pure PS/2 Set 1 decoder SSOT, `/dev/mouse` pointer accumulator/clamping, and non-blocking `/dev/keyboard` & `/dev/mouse` open/drain helpers. **Zero `libgfx`, zero `libwm`, zero `libgui`, zero FP.** |
| **`libgfx`** | `kernel-headers`, `libc`, `libm` | Retains `gfx_bind_input()` / `gfx_unbind_input()` because the kernel input-lease ioctl is bound to the `/dev/fb` compositor handle (`gfx_handle_t`). |
| **`libgui`** (frozen) | `libinput`, `libwm`, `libgfx`, `libc` | Keeps `<gui/gui_input_ps2.h>` and `gui_ps2_*` as thin ABI-compatible wrappers delegating to `libinput.a` (single source of truth, zero duplicate state machine). |

### Hard Invariants

1. **Zero Floating-Point**: `libinput.a` compiles with `-mgeneral-regs-only` on `aarch64` and must emit zero FP instructions on both `x86_64` and `aarch64`.
2. **Pure `libc` + UAPI only**: `libinput/Makefile` only sees `$(STAGING_DIR)/kernel-headers/usr/include` and `$(STAGING_DIR)/libc/usr/include`.
3. **ABI Parity**: `input_key_action_t`, `input_modifier_t`, `input_key_event_t`, `input_pointer_event_t`, and `input_ps2_state_t` match `gui_key_action_t`, `gui_modifier_t`, `gui_key_event_t`, `gui_pointer_event_t`, and `gui_ps2_state_t` bit-for-bit, enforced via `_Static_assert` in `libgui/src/input_ps2.c`.
4. **No Regressions**: All existing `gui_build_audit.py` decoder-only link-map checks, archive-member audits, Golden PPM suites, hosttests, and dual-arch QEMU E2E suites must pass.

## 3. Public API Surface (`libinput/include/input/`)

### 3.1 `<input/input.h>` — Core Physical Input Types

- `INPUT_LEASE_MOD_CAPS` (`0x1u`) — bit 0 of `gfx_input_state_t.initial_modifiers`
- `input_key_action_t`: `INPUT_KEY_DOWN = 0`, `INPUT_KEY_UP = 1`, `INPUT_KEY_REPEAT = 2`
- `input_modifier_t`: `INPUT_MOD_LSHIFT (1<<0)` .. `INPUT_MOD_RSUPER (1<<8)`
- `input_key_event_t`: `{ uint16_t physical_key; uint16_t modifiers; uint32_t codepoint; input_key_action_t action; }`
- `input_pointer_event_t`: `{ int32_t x; int32_t y; uint8_t buttons; uint8_t changed_buttons; int8_t wheel; }`

### 3.2 `<input/ps2.h>` & `libinput/src/ps2.c` — Pure PS/2 Set 1 Decoder (SSOT)

- Constants: `INPUT_PS2_KEY_E0`, `INPUT_PS2_KEY_LSHIFT`..`INPUT_PS2_KEY_RSUPER`, `INPUT_PS2_KEY_SLOTS (256)`, `INPUT_PS2_KEY_SLOT_E0_BASE (128u)`, `INPUT_PS2_PREFIX_TIMEOUT_MS (100u)`.
- Header-only inline helpers (zero link dependency, usable by `user/terminal/terminal_key.c`):
  - `input_ps2_is_modifier_key(uint32_t physical_key)`
  - `input_ps2_scancode_to_ascii(uint32_t physical_key, int shift, int caps)`
  - `input_ps2_key_slot(uint16_t physical_key)`
- State machine (`input_ps2_state_t`, stack-allocatable):
  - `void input_ps2_init(input_ps2_state_t *st, uint16_t initial_modifiers);`
  - `int input_ps2_feed(input_ps2_state_t *st, uint8_t byte, uint64_t now_ms, input_key_event_t *out);`
  - `void input_ps2_expire(input_ps2_state_t *st, uint64_t now_ms);`

### 3.3 `<input/mouse.h>` & `libinput/src/mouse.c` — Pure Mouse Packet Integrator

- `input_mouse_state_t`: `{ int32_t x; int32_t y; int32_t bounds_w; int32_t bounds_h; uint8_t buttons; }`
- `void input_mouse_init(input_mouse_state_t *st, int32_t x, int32_t y, int32_t bounds_w, int32_t bounds_h);`
- `void input_mouse_set_bounds(input_mouse_state_t *st, int32_t bounds_w, int32_t bounds_h);`
- `int input_mouse_feed(input_mouse_state_t *st, const mouse_event_t *raw, input_pointer_event_t *out);`
  - Applies `dx`/`dy`, clamps to `[0, bounds_w - 1]` / `[0, bounds_h - 1]` when `bounds > 0`, computes `changed_buttons = prev ^ raw->buttons`, updates `st->buttons`, emits `out`.

### 3.4 `<input/device.h>` & `libinput/src/device.c` — Raw Device Open & Drain Helpers

- Paths: `INPUT_DEV_KEYBOARD_PATH` (`"/dev/keyboard"`), `INPUT_DEV_MOUSE_PATH` (`"/dev/mouse"`).
- Callbacks:
  - `typedef void (*input_key_cb_t)(const input_key_event_t *ev, void *userdata);`
  - `typedef void (*input_pointer_cb_t)(const input_pointer_event_t *ev, void *userdata);`
- Functions:
  - `int input_dev_open_keyboard(void);` (`O_RDONLY | O_NONBLOCK | O_CLOEXEC`)
  - `int input_dev_open_mouse(void);` (`O_RDONLY | O_NONBLOCK | O_CLOEXEC`)
  - `int input_dev_drain_keyboard(int kbd_fd, input_ps2_state_t *ps2, uint64_t now_ms, input_key_cb_t cb, void *userdata);`
  - `int input_dev_drain_mouse(int mouse_fd, input_mouse_state_t *ms, input_pointer_cb_t cb, void *userdata);`
    - Drains available `mouse_event_t` packets non-blockingly; coalesces consecutive pure-motion packets (`changed_buttons == 0 && wheel == 0`) and flushes immediately on button/wheel changes or at drain end, preserving `user/wm`'s exact low-latency behavior.

## 4. Consumer Migration Scope

- **`user/wm`**: Migrate `wm_main.c` to `<input/ps2.h>`, `<input/mouse.h>`, `<input/device.h>` and link `-linput`. (Note: `wm_render.c` still uses `gui_cursor_icon_get_scaled()` from `<gui/gui_resource.h>`, which belongs to `libgfx` cursor migration in a separate step, so `-lgui` remains in `user/wm/app.mk` only for cursor icons.)
- **`user/terminal`**: Migrate `terminal_key.c` to `<input/ps2.h>`. Removes the last `libgui` header reference from `user/terminal`.
- **`user/doom`**: Migrate `doom_input.{h,c}` to `<input/ps2.h>` and replace `-lgui` with `-linput` in `user/doom/app.mk`. Removes `libgui` dependency from `user/doom` completely.
- **`libgui`**: Keep `<gui/gui_input_ps2.h>` and `libgui/src/input_ps2.c` as thin compatibility wrappers delegating to `libinput.a`, and add `-linput` to legacy `-lgui` apps.
