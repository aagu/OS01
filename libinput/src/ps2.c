/*
 * ps2.c — Pure userspace PS/2 Set 1 keyboard decoder (SSOT)
 *
 * Zero device IO, zero locks, zero libgui/libgfx/libwm/FP dependency.
 */

#include <errno.h>
#include <stdint.h>
#include <string.h>

#include <input/ps2.h>

#define PS2_E0 0xE0u
#define PS2_E1 0xE1u

#define PS2_PS_MAKE_TAIL  0x37u
#define PS2_PS_BREAK_TAIL 0xAAu
#define PS2_PAUSE_CTRL    0x1Du
#define PS2_PAUSE_KEY     0x45u
#define PS2_PAUSE_TAIL_1  0x9Du
#define PS2_PAUSE_TAIL_2  0xC5u

enum {
    PS2_PH_IDLE = 0,
    PS2_PH_E0,
    PS2_PH_PS_MAKE,
    PS2_PH_PS_MAKE_E0,
    PS2_PH_PS_BREAK,
    PS2_PH_PS_BREAK_E0,
    PS2_PH_PAUSE_1D,
    PS2_PH_PAUSE_45,
    PS2_PH_PAUSE_E1,
    PS2_PH_PAUSE_9D,
    PS2_PH_PAUSE_C5
};

static int ps2_is_pressed(const input_ps2_state_t *st, unsigned slot)
{
    return (st->pressed[slot >> 3] >> (slot & 7u)) & 1u;
}

static void ps2_set_pressed(input_ps2_state_t *st, unsigned slot)
{
    st->pressed[slot >> 3] |= (uint8_t)(1u << (slot & 7u));
}

static void ps2_clear_pressed(input_ps2_state_t *st, unsigned slot)
{
    st->pressed[slot >> 3] &= (uint8_t)~(1u << (slot & 7u));
}

static uint16_t ps2_modifier_bit(uint16_t physical)
{
    switch (physical) {
    case INPUT_PS2_KEY_LSHIFT: return INPUT_MOD_LSHIFT;
    case INPUT_PS2_KEY_RSHIFT: return INPUT_MOD_RSHIFT;
    case INPUT_PS2_KEY_LCTRL:  return INPUT_MOD_LCTRL;
    case INPUT_PS2_KEY_RCTRL:  return INPUT_MOD_RCTRL;
    case INPUT_PS2_KEY_LALT:   return INPUT_MOD_LALT;
    case INPUT_PS2_KEY_RALT:   return INPUT_MOD_RALT;
    case INPUT_PS2_KEY_LSUPER: return INPUT_MOD_LSUPER;
    case INPUT_PS2_KEY_RSUPER: return INPUT_MOD_RSUPER;
    default:                   return 0;
    }
}

static int ps2_ctrl_alt_active(uint16_t modifiers)
{
    return (modifiers & (INPUT_MOD_LCTRL  | INPUT_MOD_RCTRL |
                         INPUT_MOD_LALT   | INPUT_MOD_RALT |
                         INPUT_MOD_LSUPER | INPUT_MOD_RSUPER)) != 0;
}

static uint32_t ps2_translate(uint8_t code, int extended, uint16_t modifiers)
{
    if (extended)
        return 0;

    return input_ps2_scancode_to_ascii(
        code,
        (modifiers & (INPUT_MOD_LSHIFT | INPUT_MOD_RSHIFT)) != 0,
        (modifiers & INPUT_MOD_CAPS) != 0);
}

static void ps2_sequence_done(input_ps2_state_t *st)
{
    st->phase  = PS2_PH_IDLE;
    st->prefix = 0;
}

static int ps2_corrupt(input_ps2_state_t *st)
{
    ps2_sequence_done(st);
    return 0;
}

static int ps2_swallow(input_ps2_state_t *st)
{
    ps2_sequence_done(st);
    return 0;
}

static int ps2_emit(input_ps2_state_t *st, uint8_t code, int is_break, int extended,
                    input_key_event_t *out)
{
    uint16_t physical = extended ? (uint16_t)(INPUT_PS2_KEY_E0 | code)
                                 : (uint16_t)code;
    unsigned slot = input_ps2_key_slot(physical);
    uint16_t modbit = ps2_modifier_bit(physical);
    uint32_t codepoint;

    if (is_break) {
        int was_pressed = ps2_is_pressed(st, slot);

        if (modbit)
            st->modifiers &= (uint16_t)~modbit;

        if (!was_pressed)
            return 0;

        ps2_clear_pressed(st, slot);
        st->cached[slot] = 0;

        out->physical_key = physical;
        out->modifiers    = st->modifiers;
        out->codepoint    = 0;
        out->action       = INPUT_KEY_UP;
        return 1;
    }

    if (ps2_is_pressed(st, slot))
        return 0;
    ps2_set_pressed(st, slot);

    if (physical == INPUT_PS2_KEY_CAPS)
        st->modifiers ^= INPUT_MOD_CAPS;
    else if (modbit)
        st->modifiers |= modbit;

    codepoint = 0;
    if (!modbit && physical != INPUT_PS2_KEY_CAPS && !ps2_ctrl_alt_active(st->modifiers))
        codepoint = ps2_translate(code, extended, st->modifiers);

    st->cached[slot] = (uint8_t)codepoint;

    out->physical_key = physical;
    out->modifiers    = st->modifiers;
    out->codepoint    = codepoint;
    out->action       = INPUT_KEY_DOWN;
    return 1;
}

void input_ps2_init(input_ps2_state_t *st, uint16_t initial_modifiers)
{
    if (!st)
        return;

    st->prefix    = 0;
    st->phase     = PS2_PH_IDLE;
    st->prefix_ms = 0;
    st->modifiers = initial_modifiers;
    memset(st->pressed, 0, sizeof(st->pressed));
    memset(st->cached, 0, sizeof(st->cached));
}

void input_ps2_expire(input_ps2_state_t *st, uint64_t now_ms)
{
    if (!st || st->prefix == 0)
        return;

    if (now_ms - st->prefix_ms >= INPUT_PS2_PREFIX_TIMEOUT_MS) {
        st->phase  = PS2_PH_IDLE;
        st->prefix = 0;
    }
}

int input_ps2_feed(input_ps2_state_t *st, uint8_t byte, uint64_t now_ms,
                   input_key_event_t *out)
{
    if (!st || !out) {
        errno = EINVAL;
        return -1;
    }

    input_ps2_expire(st, now_ms);

    switch (st->phase) {
    case PS2_PH_IDLE:
        if (byte == PS2_E0) {
            st->prefix    = PS2_E0;
            st->phase     = PS2_PH_E0;
            st->prefix_ms = now_ms;
            return 0;
        }
        if (byte == PS2_E1) {
            st->prefix    = PS2_E1;
            st->phase     = PS2_PH_PAUSE_1D;
            st->prefix_ms = now_ms;
            return 0;
        }
        return ps2_emit(st, (uint8_t)(byte & 0x7Fu), (byte & 0x80u) != 0, 0, out);

    case PS2_PH_E0:
        if (byte == 0x2Au) {
            st->phase = PS2_PH_PS_MAKE;
            return 0;
        }
        if (byte == 0xB7u) {
            st->phase = PS2_PH_PS_BREAK;
            return 0;
        }
        if (byte == PS2_E0 || byte == PS2_E1)
            return ps2_corrupt(st);
        ps2_sequence_done(st);
        return ps2_emit(st, (uint8_t)(byte & 0x7Fu), (byte & 0x80u) != 0, 1, out);

    case PS2_PH_PS_MAKE:
        if (byte != PS2_E0)
            return ps2_corrupt(st);
        st->phase = PS2_PH_PS_MAKE_E0;
        return 0;

    case PS2_PH_PS_MAKE_E0:
        if (byte != PS2_PS_MAKE_TAIL)
            return ps2_corrupt(st);
        return ps2_swallow(st);

    case PS2_PH_PS_BREAK:
        if (byte != PS2_E0)
            return ps2_corrupt(st);
        st->phase = PS2_PH_PS_BREAK_E0;
        return 0;

    case PS2_PH_PS_BREAK_E0:
        if (byte != PS2_PS_BREAK_TAIL)
            return ps2_corrupt(st);
        return ps2_swallow(st);

    case PS2_PH_PAUSE_1D:
        if (byte != PS2_PAUSE_CTRL)
            return ps2_corrupt(st);
        st->phase = PS2_PH_PAUSE_45;
        return 0;

    case PS2_PH_PAUSE_45:
        if (byte != PS2_PAUSE_KEY)
            return ps2_corrupt(st);
        st->phase = PS2_PH_PAUSE_E1;
        return 0;

    case PS2_PH_PAUSE_E1:
        if (byte != PS2_E1)
            return ps2_corrupt(st);
        st->phase = PS2_PH_PAUSE_9D;
        return 0;

    case PS2_PH_PAUSE_9D:
        if (byte != PS2_PAUSE_TAIL_1)
            return ps2_corrupt(st);
        st->phase = PS2_PH_PAUSE_C5;
        return 0;

    case PS2_PH_PAUSE_C5:
        if (byte != PS2_PAUSE_TAIL_2)
            return ps2_corrupt(st);
        return ps2_swallow(st);

    default:
        return ps2_corrupt(st);
    }
}
