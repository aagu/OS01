#ifndef _INPUT_INPUT_H
#define _INPUT_INPUT_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Kernel input-lease initial_modifiers bit 0 represents Caps Lock latch. */
#define INPUT_LEASE_MOD_CAPS 0x1u

/**
 * @brief Physical keyboard key action.
 *
 * Fixed numeric values matching legacy gui_key_action_t and WM_KEY_*.
 */
typedef enum {
    INPUT_KEY_DOWN   = 0,
    INPUT_KEY_UP     = 1,
    INPUT_KEY_REPEAT = 2
} input_key_action_t;

/**
 * @brief Keyboard modifier bitmasks.
 *
 * Fixed bit order matching legacy gui_modifier_t and WM_MOD_*.
 */
typedef enum {
    INPUT_MOD_LSHIFT = 1 << 0,
    INPUT_MOD_RSHIFT = 1 << 1,
    INPUT_MOD_LCTRL  = 1 << 2,
    INPUT_MOD_RCTRL  = 1 << 3,
    INPUT_MOD_LALT   = 1 << 4,
    INPUT_MOD_RALT   = 1 << 5,
    INPUT_MOD_CAPS   = 1 << 6,
    INPUT_MOD_LSUPER = 1 << 7,
    INPUT_MOD_RSUPER = 1 << 8
} input_modifier_t;

/**
 * @brief Decoded physical keyboard event.
 *
 * Layout is ABI-identical to legacy gui_key_event_t.
 */
typedef struct {
    uint16_t           physical_key; /* Set 1 scancode; E0 keys use 0x100 | scancode */
    uint16_t           modifiers;    /* Snapshot of input_modifier_t bits at event time */
    uint32_t           codepoint;    /* Printable US ASCII or 0 (always 0 on UP) */
    input_key_action_t action;       /* INPUT_KEY_DOWN / INPUT_KEY_UP / INPUT_KEY_REPEAT */
} input_key_event_t;

/**
 * @brief Integrated absolute pointer event.
 *
 * Layout is ABI-identical to legacy gui_pointer_event_t.
 */
typedef struct {
    int32_t x;               /* Clamped pointer X coordinate */
    int32_t y;               /* Clamped pointer Y coordinate */
    uint8_t buttons;         /* Current pressed button bitmask */
    uint8_t changed_buttons; /* Buttons that changed on this event */
    int8_t  wheel;           /* Vertical wheel delta */
} input_pointer_event_t;

#ifdef __cplusplus
}
#endif

#endif /* _INPUT_INPUT_H */
