/*
 * ps2_internal.h — Private PS/2 translation helpers shared between ps2.c and repeat.c
 *
 * Not installed into sysroot.
 */
#ifndef _INPUT_PS2_INTERNAL_H
#define _INPUT_PS2_INTERNAL_H

#include <stdint.h>

#include <input/ps2.h>

static inline int input_ps2_ctrl_alt_active(uint16_t modifiers)
{
    return (modifiers & (INPUT_MOD_LCTRL  | INPUT_MOD_RCTRL |
                         INPUT_MOD_LALT   | INPUT_MOD_RALT |
                         INPUT_MOD_LSUPER | INPUT_MOD_RSUPER)) != 0;
}

static inline uint32_t input_ps2_translate_key(uint16_t physical_key,
                                               uint16_t modifiers)
{
    if (input_ps2_is_modifier_key(physical_key))
        return 0;
    if ((physical_key & INPUT_PS2_KEY_E0) != 0)
        return 0;
    if (input_ps2_ctrl_alt_active(modifiers))
        return 0;

    return input_ps2_scancode_to_ascii(
        (uint32_t)(physical_key & 0x7Fu),
        (modifiers & (INPUT_MOD_LSHIFT | INPUT_MOD_RSHIFT)) != 0,
        (modifiers & INPUT_MOD_CAPS) != 0);
}

#endif /* _INPUT_PS2_INTERNAL_H */
