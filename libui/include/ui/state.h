/* libui/include/ui/state.h — 64-bit ID hashing, input events, and interaction state.
 *
 * Pure C11, zero libinput dependency. Keycodes and modifier bits match
 * libwm / PS/2 Set 1 scancodes used across OS01.
 */
#ifndef _LIBUI_UI_STATE_H
#define _LIBUI_UI_STATE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <ui/layout.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef uint64_t ui_id_t;

/* ── FNV-1a 64-bit Hierarchical ID Hash Helpers ──────────────────── */

#define UI_ID_FNV_OFFSET 14695981039346656037ULL
#define UI_ID_FNV_PRIME  1099511628211ULL

static inline ui_id_t ui_id_hash_bytes(uint64_t seed, const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint64_t h = seed ? seed : UI_ID_FNV_OFFSET;
    for (size_t i = 0; i < len; i++) {
        h ^= (uint64_t)p[i];
        h *= UI_ID_FNV_PRIME;
    }
    return h ? h : 1ULL;
}

static inline ui_id_t ui_id_hash_str(uint64_t seed, const char *s)
{
    if (!s || s[0] == '\0') return 0;
    uint64_t h = seed ? seed : UI_ID_FNV_OFFSET;
    /* Domain separator prevents ("ab","c") colliding with ("a","bc") */
    h ^= 0xFFu;
    h *= UI_ID_FNV_PRIME;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        h ^= (uint64_t)(*p);
        h *= UI_ID_FNV_PRIME;
    }
    return h ? h : 1ULL;
}

static inline ui_id_t ui_id_hash_u64(uint64_t seed, uint64_t v)
{
    uint64_t h = seed ? seed : UI_ID_FNV_OFFSET;
    h ^= 0xFEu;
    h *= UI_ID_FNV_PRIME;
    for (int i = 0; i < 8; i++) {
        h ^= (v >> (i * 8)) & 0xFFu;
        h *= UI_ID_FNV_PRIME;
    }
    return h ? h : 1ULL;
}

/* ── Interaction State Snapshot (Returned by Leaf/Query APIs) ────── */

typedef struct ui_interact {
    ui_id_t   id;
    ui_rect_t rect;
    bool      hovered;
    bool      active;
    bool      focused;
    bool      clicked;
    int32_t   scroll_x;
    int32_t   scroll_y;
    int32_t   content_w;
    int32_t   content_h;
} ui_interact_t;

/* ── Input Event Types & Key Constants ───────────────────────────── */

/* PS/2 Set 1 scancodes matching libinput/include/input/input.h & libwm */
#define UI_KEY_TAB     15u
#define UI_KEY_ENTER   28u
#define UI_KEY_SPACE   57u

/* Key actions matching WM_KEY_DOWN / UP / REPEAT */
#define UI_KEY_ACTION_DOWN   0u
#define UI_KEY_ACTION_UP     1u
#define UI_KEY_ACTION_REPEAT 2u

/* Modifier bitmask: LSHIFT (1<<0) | RSHIFT (1<<1) */
#define UI_MOD_LSHIFT (1u << 0)
#define UI_MOD_RSHIFT (1u << 1)
#define UI_MOD_SHIFT  (UI_MOD_LSHIFT | UI_MOD_RSHIFT)

/* Pointer button bits matching libwm */
#define UI_MOUSE_LEFT   (1u << 0)
#define UI_MOUSE_RIGHT  (1u << 1)
#define UI_MOUSE_MIDDLE (1u << 2)

typedef enum ui_input_kind {
    UI_INPUT_POINTER_MOVE   = 0,
    UI_INPUT_POINTER_BUTTON = 1,
    UI_INPUT_POINTER_WHEEL  = 2,
    UI_INPUT_KEY            = 3,
    UI_INPUT_FOCUS          = 4,
    UI_INPUT_RESIZE         = 5,
    UI_INPUT_SCALE          = 6,
    UI_INPUT_THEME          = 7
} ui_input_kind_t;

typedef struct ui_input_event {
    ui_input_kind_t kind;
    int32_t         x;
    int32_t         y;
    uint32_t        buttons;         /* current button mask */
    uint32_t        changed_buttons; /* bitmask of buttons that changed */
    int32_t         wheel;           /* positive = scroll up, negative = scroll down */
    uint32_t        key;             /* physical key scancode */
    uint32_t        modifiers;       /* UI_MOD_* */
    uint32_t        codepoint;       /* UTF-32 codepoint (optional) */
    uint32_t        action;          /* UI_KEY_ACTION_* */
    bool            focused;         /* for UI_INPUT_FOCUS */
    int32_t         width;           /* for UI_INPUT_RESIZE */
    int32_t         height;          /* for UI_INPUT_RESIZE */
    uint32_t        scale_pct;       /* for UI_INPUT_SCALE */
    ui_seed_t       theme_seed;      /* for UI_INPUT_THEME */
    bool            theme_dark;      /* for UI_INPUT_THEME */
} ui_input_event_t;

#ifdef __cplusplus
}
#endif

#endif /* _LIBUI_UI_STATE_H */
