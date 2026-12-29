#ifndef _TERMINAL_KEY_H
#define _TERMINAL_KEY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <wm/wm_proto.h>

/* Modifier bitmasks matching input_modifier_t in libinput/include/input/input.h */
#define TERM_MOD_LSHIFT (1u << 0)
#define TERM_MOD_RSHIFT (1u << 1)
#define TERM_MOD_LCTRL  (1u << 2)
#define TERM_MOD_RCTRL  (1u << 3)
#define TERM_MOD_LALT   (1u << 4)
#define TERM_MOD_RALT   (1u << 5)
#define TERM_MOD_CAPS   (1u << 6)

#define TERM_MOD_SHIFT  (TERM_MOD_LSHIFT | TERM_MOD_RSHIFT)
#define TERM_MOD_CTRL   (TERM_MOD_LCTRL  | TERM_MOD_RCTRL)
#define TERM_MOD_ALT    (TERM_MOD_LALT   | TERM_MOD_RALT)

typedef enum {
    TERM_KEY_ACTION_NONE             = 0,
    TERM_KEY_ACTION_COPY             = 1,
    TERM_KEY_ACTION_PASTE            = 2,
    TERM_KEY_ACTION_SCROLL_PAGE_UP   = 3,
    TERM_KEY_ACTION_SCROLL_PAGE_DOWN = 4,
    TERM_KEY_ACTION_SCROLL_TOP       = 5,
    TERM_KEY_ACTION_SCROLL_BOTTOM    = 6,
    TERM_KEY_ACTION_ZOOM_IN          = 7,
    TERM_KEY_ACTION_ZOOM_OUT         = 8,
    TERM_KEY_ACTION_ZOOM_RESET       = 9,
} term_key_action_t;

typedef struct {
    uint8_t           bytes[16];
    size_t            len;
    bool              send_sigint; /* true for Ctrl+C so caller can deliver SIGINT to fg pgrp */
    term_key_action_t action;      /* local terminal action (e.g. Ctrl+Shift+C/V) */
} term_key_result_t;

/* Translate a libwm key event into VT100/ASCII bytes for the PTY master or a
 * local terminal action.  Returns true if at least one byte was produced
 * (out->len > 0) or a local action was triggered (out->action != NONE), false
 * if the event should be ignored (unfocused, key release, pure modifier, etc.). */
bool term_key_translate(const wm_evt_key_t *ev, bool focused, term_key_result_t *out);

#endif /* _TERMINAL_KEY_H */
