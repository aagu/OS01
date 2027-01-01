/*
 * repeat.c — Pure userspace software key-repeat state machine
 *
 * Zero device IO, zero locks, zero libgfx/libwm/FP dependency.
 */

#include <stdbool.h>
#include <stdint.h>

#include <input/repeat.h>

#include "ps2_internal.h"

void input_repeat_init(input_repeat_state_t *st,
                       uint32_t delay_ms, uint32_t interval_ms)
{
    if (!st)
        return;

    st->delay_ms     = delay_ms;
    st->interval_ms  = interval_ms;
    st->active       = false;
    st->physical_key = 0;
    st->next_fire_ms = 0;
}

void input_repeat_cancel(input_repeat_state_t *st)
{
    if (!st)
        return;

    st->active       = false;
    st->physical_key = 0;
    st->next_fire_ms = 0;
}

void input_repeat_on_key(input_repeat_state_t *st,
                         const input_key_event_t *ev,
                         uint64_t now_ms,
                         bool allow_repeat)
{
    if (!st || !ev)
        return;

    if (ev->action == INPUT_KEY_DOWN) {
        if (input_ps2_is_modifier_key(ev->physical_key))
            return;

        if (allow_repeat && st->delay_ms > 0u && st->interval_ms > 0u) {
            st->active       = true;
            st->physical_key = (uint16_t)ev->physical_key;
            st->next_fire_ms = now_ms + (uint64_t)st->delay_ms;
        } else {
            input_repeat_cancel(st);
        }
        return;
    }

    if (ev->action == INPUT_KEY_UP) {
        if (st->active && (uint16_t)ev->physical_key == st->physical_key)
            input_repeat_cancel(st);
    }
}

bool input_repeat_next_timeout_ms(const input_repeat_state_t *st,
                                  uint64_t now_ms,
                                  uint64_t *out_delay_ms)
{
    if (!st || !st->active)
        return false;

    uint64_t rem = (st->next_fire_ms > now_ms) ? (st->next_fire_ms - now_ms) : 0u;
    if (out_delay_ms)
        *out_delay_ms = rem;
    return true;
}

int input_repeat_tick(input_repeat_state_t *st,
                      uint64_t now_ms,
                      uint16_t current_modifiers,
                      input_key_event_t *out_ev)
{
    if (!st || !out_ev || !st->active)
        return 0;

    if (st->interval_ms == 0u) {
        input_repeat_cancel(st);
        return 0;
    }

    if (now_ms < st->next_fire_ms)
        return 0;

    out_ev->physical_key = st->physical_key;
    out_ev->modifiers    = current_modifiers;
    out_ev->codepoint    = input_ps2_translate_key(st->physical_key,
                                                   current_modifiers);
    out_ev->action       = INPUT_KEY_REPEAT;

    uint64_t next = st->next_fire_ms + (uint64_t)st->interval_ms;
    if (next <= now_ms)
        next = now_ms + (uint64_t)st->interval_ms;
    st->next_fire_ms = next;

    return 1;
}
