#ifndef _INPUT_PS2_H
#define _INPUT_PS2_H

#include <stdint.h>

#include <input/input.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ═══════════════════════════════════════════════════════════════
 *  Pure userspace PS/2 Set 1 keyboard decoder (SSOT)
 *
 *  Zero device IO, zero locks, zero libgui/libgfx/libwm/FP dependency.
 *  Can be used directly by user/wm, user/doom, user/terminal, and
 *  legacy libgui compatibility shims.
 * ═══════════════════════════════════════════════════════════════ */

#define INPUT_PS2_KEY_E0         0x100u

#define INPUT_PS2_KEY_LSHIFT     0x02Au
#define INPUT_PS2_KEY_RSHIFT     0x036u
#define INPUT_PS2_KEY_LCTRL      0x01Du
#define INPUT_PS2_KEY_RCTRL      0x11Du
#define INPUT_PS2_KEY_LALT       0x038u
#define INPUT_PS2_KEY_RALT       0x138u
#define INPUT_PS2_KEY_CAPS       0x03Au
#define INPUT_PS2_KEY_NUMLOCK    0x045u
#define INPUT_PS2_KEY_SCROLLLOCK 0x046u
#define INPUT_PS2_KEY_LSUPER     0x15Bu
#define INPUT_PS2_KEY_RSUPER     0x15Cu

/**
 * @brief Return 1 if physical_key is a pure modifier or lock key, 0 otherwise.
 */
static inline int input_ps2_is_modifier_key(uint32_t physical_key)
{
    switch (physical_key) {
    case INPUT_PS2_KEY_LSHIFT:
    case INPUT_PS2_KEY_RSHIFT:
    case INPUT_PS2_KEY_LCTRL:
    case INPUT_PS2_KEY_RCTRL:
    case INPUT_PS2_KEY_LALT:
    case INPUT_PS2_KEY_RALT:
    case INPUT_PS2_KEY_CAPS:
    case INPUT_PS2_KEY_NUMLOCK:
    case INPUT_PS2_KEY_SCROLLLOCK:
    case INPUT_PS2_KEY_LSUPER:
    case INPUT_PS2_KEY_RSUPER:
        return 1;
    default:
        return 0;
    }
}

typedef struct {
    char    base;
    char    shifted;
    uint8_t alpha;
} input_ps2_ascii_t;

/* Implementation lookup table (internal linkage, no gui_* symbol export). */
static const input_ps2_ascii_t input_ps2_ascii_map[0x80] = {
    [0x02] = { '1', '!', 0 },  [0x03] = { '2', '@', 0 },
    [0x04] = { '3', '#', 0 },  [0x05] = { '4', '$', 0 },
    [0x06] = { '5', '%', 0 },  [0x07] = { '6', '^', 0 },
    [0x08] = { '7', '&', 0 },  [0x09] = { '8', '*', 0 },
    [0x0A] = { '9', '(', 0 },  [0x0B] = { '0', ')', 0 },
    [0x0C] = { '-', '_', 0 },  [0x0D] = { '=', '+', 0 },
    [0x10] = { 'q', 'Q', 1 },  [0x11] = { 'w', 'W', 1 },
    [0x12] = { 'e', 'E', 1 },  [0x13] = { 'r', 'R', 1 },
    [0x14] = { 't', 'T', 1 },  [0x15] = { 'y', 'Y', 1 },
    [0x16] = { 'u', 'U', 1 },  [0x17] = { 'i', 'I', 1 },
    [0x18] = { 'o', 'O', 1 },  [0x19] = { 'p', 'P', 1 },
    [0x1A] = { '[', '{', 0 },  [0x1B] = { ']', '}', 0 },
    [0x1E] = { 'a', 'A', 1 },  [0x1F] = { 's', 'S', 1 },
    [0x20] = { 'd', 'D', 1 },  [0x21] = { 'f', 'F', 1 },
    [0x22] = { 'g', 'G', 1 },  [0x23] = { 'h', 'H', 1 },
    [0x24] = { 'j', 'J', 1 },  [0x25] = { 'k', 'K', 1 },
    [0x26] = { 'l', 'L', 1 },  [0x27] = { ';', ':', 0 },
    [0x28] = { '\'', '"', 0 }, [0x29] = { '`', '~', 0 },
    [0x2B] = { '\\', '|', 0 }, [0x2C] = { 'z', 'Z', 1 },
    [0x2D] = { 'x', 'X', 1 },  [0x2E] = { 'c', 'C', 1 },
    [0x2F] = { 'v', 'V', 1 },  [0x30] = { 'b', 'B', 1 },
    [0x31] = { 'n', 'N', 1 },  [0x32] = { 'm', 'M', 1 },
    [0x33] = { ',', '<', 0 },  [0x34] = { '.', '>', 0 },
    [0x35] = { '/', '?', 0 },  [0x39] = { ' ', ' ', 0 },
};

/**
 * @brief Translate a primary-zone Set 1 physical key to US ASCII (0 = none).
 */
static inline uint32_t input_ps2_scancode_to_ascii(uint32_t physical_key,
                                                   int shift, int caps)
{
    if (physical_key >= 0x80u)
        return 0;

    const input_ps2_ascii_t *entry = &input_ps2_ascii_map[physical_key];
    if (entry->base == 0)
        return 0;

    if (entry->alpha)
        return (uint32_t)(((shift != 0) ^ (caps != 0)) ? entry->shifted : entry->base);

    return (uint32_t)(shift ? entry->shifted : entry->base);
}

#define INPUT_PS2_KEY_SLOTS        256
#define INPUT_PS2_KEY_SLOT_E0_BASE 128u
#define INPUT_PS2_PREFIX_TIMEOUT_MS 100u

/**
 * @brief Stack-allocatable PS/2 Set 1 decoder state.
 */
typedef struct {
    uint8_t  prefix;      /* Pending prefix: 0 = none, 0xE0 / 0xE1 */
    uint8_t  phase;       /* Internal parser phase */
    uint64_t prefix_ms;   /* Start timestamp of pending prefix (ms) */
    uint16_t modifiers;   /* Current input_modifier_t bitmask */
    uint8_t  pressed[INPUT_PS2_KEY_SLOTS / 8]; /* Pressed bitmap */
    uint8_t  cached[INPUT_PS2_KEY_SLOTS];      /* Cached DOWN codepoint */
} input_ps2_state_t;

static inline unsigned input_ps2_key_slot(uint16_t physical_key)
{
    if (physical_key & INPUT_PS2_KEY_E0)
        return INPUT_PS2_KEY_SLOT_E0_BASE + (unsigned)(physical_key & 0x7Fu);
    return (unsigned)(physical_key & 0x7Fu);
}

/**
 * @brief Initialize PS/2 Set 1 decoder state.
 *
 * Caller precondition: initial_modifiers should only be 0 or INPUT_MOD_CAPS.
 */
void input_ps2_init(input_ps2_state_t *st, uint16_t initial_modifiers);

/**
 * @brief Feed one raw PS/2 Set 1 byte.
 *
 * @return 1 if an edge event was emitted to *out; 0 if no event; -1 on EINVAL.
 */
int input_ps2_feed(input_ps2_state_t *st, uint8_t byte, uint64_t now_ms,
                   input_key_event_t *out);

/**
 * @brief Expire a truncated E0/E1 prefix older than INPUT_PS2_PREFIX_TIMEOUT_MS.
 */
void input_ps2_expire(input_ps2_state_t *st, uint64_t now_ms);

#ifdef __cplusplus
}
#endif

#endif /* _INPUT_PS2_H */
