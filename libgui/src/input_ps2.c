/*
 * input_ps2.c — libgui PS/2 Set 1 decoder compatibility shim
 *
 * Delegates all PS/2 Set 1 decoding to libinput (input_ps2_*) while
 * preserving the exported gui_ps2_init / gui_ps2_feed / gui_ps2_expire
 * ABI for legacy libgui consumers and decoder-only link audits.
 */

#include <errno.h>
#include <stddef.h>
#include <stdint.h>

#include <gui/gui_input.h>
#include <gui/gui_input_ps2.h>
#include <input/ps2.h>

/* Compile-time ABI parity guards between libgui and libinput types. */
_Static_assert((int)GUI_KEY_DOWN   == (int)INPUT_KEY_DOWN,   "key action DOWN mismatch");
_Static_assert((int)GUI_KEY_UP     == (int)INPUT_KEY_UP,     "key action UP mismatch");
_Static_assert((int)GUI_KEY_REPEAT == (int)INPUT_KEY_REPEAT, "key action REPEAT mismatch");

_Static_assert((unsigned)GUI_MOD_LSHIFT == (unsigned)INPUT_MOD_LSHIFT, "LSHIFT bit mismatch");
_Static_assert((unsigned)GUI_MOD_RSHIFT == (unsigned)INPUT_MOD_RSHIFT, "RSHIFT bit mismatch");
_Static_assert((unsigned)GUI_MOD_LCTRL  == (unsigned)INPUT_MOD_LCTRL,  "LCTRL bit mismatch");
_Static_assert((unsigned)GUI_MOD_RCTRL  == (unsigned)INPUT_MOD_RCTRL,  "RCTRL bit mismatch");
_Static_assert((unsigned)GUI_MOD_LALT   == (unsigned)INPUT_MOD_LALT,   "LALT bit mismatch");
_Static_assert((unsigned)GUI_MOD_RALT   == (unsigned)INPUT_MOD_RALT,   "RALT bit mismatch");
_Static_assert((unsigned)GUI_MOD_CAPS   == (unsigned)INPUT_MOD_CAPS,   "CAPS bit mismatch");
_Static_assert((unsigned)GUI_MOD_LSUPER == (unsigned)INPUT_MOD_LSUPER, "LSUPER bit mismatch");
_Static_assert((unsigned)GUI_MOD_RSUPER == (unsigned)INPUT_MOD_RSUPER, "RSUPER bit mismatch");

_Static_assert(sizeof(gui_key_event_t) == sizeof(input_key_event_t),
               "key_event struct size mismatch");
_Static_assert(offsetof(gui_key_event_t, physical_key) ==
               offsetof(input_key_event_t, physical_key),
               "key_event.physical_key offset mismatch");
_Static_assert(offsetof(gui_key_event_t, modifiers) ==
               offsetof(input_key_event_t, modifiers),
               "key_event.modifiers offset mismatch");
_Static_assert(offsetof(gui_key_event_t, codepoint) ==
               offsetof(input_key_event_t, codepoint),
               "key_event.codepoint offset mismatch");
_Static_assert(offsetof(gui_key_event_t, action) ==
               offsetof(input_key_event_t, action),
               "key_event.action offset mismatch");

void gui_ps2_init(gui_ps2_state_t *st, uint16_t initial_modifiers)
{
    input_ps2_init(st, initial_modifiers);
}

void gui_ps2_expire(gui_ps2_state_t *st, uint64_t now_ms)
{
    input_ps2_expire(st, now_ms);
}

int gui_ps2_feed(gui_ps2_state_t *st, uint8_t byte, uint64_t now_ms,
                 gui_key_event_t *out)
{
    if (!st || !out) {
        errno = EINVAL;
        return -1;
    }

    input_key_event_t ev;
    int rc = input_ps2_feed(st, byte, now_ms, &ev);
    if (rc == 1) {
        out->physical_key = ev.physical_key;
        out->modifiers    = ev.modifiers;
        out->codepoint    = ev.codepoint;
        out->action       = (gui_key_action_t)ev.action;
    }
    return rc;
}
