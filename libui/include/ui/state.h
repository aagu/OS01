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

/* PS/2 Set 1 scancodes matching libinput/include/input/ps2.h & libwm */
#define UI_KEY_ESC       0x01u
#define UI_KEY_BACKSPACE 0x0Eu
#define UI_KEY_TAB       0x0Fu
#define UI_KEY_ENTER     0x1Cu
#define UI_KEY_A         0x1Eu
#define UI_KEY_X         0x2Du
#define UI_KEY_C         0x2Eu
#define UI_KEY_V         0x2Fu
#define UI_KEY_SPACE     0x39u

/* Extended PS/2 Set 1 scancodes (0x100u | scancode) */
#define UI_KEY_HOME      0x147u
#define UI_KEY_UP        0x148u
#define UI_KEY_PAGE_UP   0x149u
#define UI_KEY_LEFT      0x14Bu
#define UI_KEY_RIGHT     0x14Du
#define UI_KEY_END       0x14Fu
#define UI_KEY_DOWN      0x150u
#define UI_KEY_PAGE_DOWN 0x151u
#define UI_KEY_DELETE    0x153u

/* Key actions matching WM_KEY_DOWN / UP / REPEAT */
#define UI_KEY_ACTION_DOWN   0u
#define UI_KEY_ACTION_UP     1u
#define UI_KEY_ACTION_REPEAT 2u

/* Modifier bitmask matching libinput/include/input/input.h & libwm */
#define UI_MOD_LSHIFT (1u << 0)
#define UI_MOD_RSHIFT (1u << 1)
#define UI_MOD_SHIFT  (UI_MOD_LSHIFT | UI_MOD_RSHIFT)
#define UI_MOD_LCTRL  (1u << 2)
#define UI_MOD_RCTRL  (1u << 3)
#define UI_MOD_CTRL   (UI_MOD_LCTRL | UI_MOD_RCTRL)
#define UI_MOD_LALT   (1u << 4)
#define UI_MOD_RALT   (1u << 5)
#define UI_MOD_ALT    (UI_MOD_LALT | UI_MOD_RALT)

/* Pointer button bits matching libwm */
#define UI_MOUSE_LEFT   (1u << 0)
#define UI_MOUSE_RIGHT  (1u << 1)
#define UI_MOUSE_MIDDLE (1u << 2)

/* Maximum UTF-8 clipboard payload (matches WM_CLIPBOARD_MAX_BYTES) */
#define UI_CLIPBOARD_MAX_BYTES 3840u
#define UI_MAX_FRAME_KEYS      32u

typedef enum ui_input_kind {
    UI_INPUT_POINTER_MOVE   = 0,
    UI_INPUT_POINTER_BUTTON = 1,
    UI_INPUT_POINTER_WHEEL  = 2,
    UI_INPUT_KEY            = 3,
    UI_INPUT_FOCUS          = 4,
    UI_INPUT_RESIZE         = 5,
    UI_INPUT_SCALE          = 6,
    UI_INPUT_THEME          = 7,
    UI_INPUT_CLIPBOARD      = 8
} ui_input_kind_t;

typedef struct ui_key_event {
    uint32_t key;
    uint32_t modifiers;
    uint32_t codepoint;
    uint8_t  action;   /* UI_KEY_ACTION_DOWN / UP / REPEAT */
    bool     consumed;
} ui_key_event_t;

typedef struct ui_clipboard_hooks {
    void (*set_text)(const char *utf8, size_t len, void *user_data);
    void (*request_paste)(void *user_data);
    void *user_data;
} ui_clipboard_hooks_t;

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
    const char     *clip_utf8;       /* for UI_INPUT_CLIPBOARD */
    size_t          clip_len;        /* for UI_INPUT_CLIPBOARD */
} ui_input_event_t;

#ifdef __cplusplus
}
#endif

#endif /* _LIBUI_UI_STATE_H */
