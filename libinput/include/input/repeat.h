#ifndef _INPUT_REPEAT_H
#define _INPUT_REPEAT_H

#include <stdbool.h>
#include <stdint.h>

#include <input/input.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ═══════════════════════════════════════════════════════════════
 *  Pure userspace software key-repeat state machine
 *
 *  Zero device IO, zero locks, zero libgfx/libwm/FP dependency.
 *  Driven by monotonic millisecond timestamps from the compositor.
 * ═══════════════════════════════════════════════════════════════ */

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
 *   - action       = INPUT_KEY_REPEAT
 * Advances next_fire_ms by interval_ms (clamped to now_ms + interval_ms if
 * stall/lag skipped multiple periods, preventing burst catch-up storms).
 * Returns 1 if an event was emitted, 0 otherwise. */
int input_repeat_tick(input_repeat_state_t *st,
                      uint64_t now_ms,
                      uint16_t current_modifiers,
                      input_key_event_t *out_ev);

#ifdef __cplusplus
}
#endif

#endif /* _INPUT_REPEAT_H */
