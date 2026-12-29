#include "terminal_key.h"
#include <input/ps2.h>
#include <string.h>

static bool emit_bytes(term_key_result_t *out, const char *s, size_t n)
{
    if (n == 0u || n > sizeof(out->bytes)) return false;
    memcpy(out->bytes, s, n);
    out->len = n;
    return true;
}

static bool emit_byte(term_key_result_t *out, uint8_t b)
{
    out->bytes[0] = b;
    out->len = 1u;
    return true;
}

bool term_key_translate(const wm_evt_key_t *ev, bool focused, term_key_result_t *out)
{
    if (!out) return false;
    memset(out, 0, sizeof(*out));

    if (!ev || !focused || ev->action == WM_KEY_UP) return false;

    uint32_t sc = ev->physical_key;
    uint32_t mods = ev->modifiers;

    /* 1. Ignore pure modifier keys. */
    if (input_ps2_is_modifier_key(sc)) return false;

    /* 1b. Scrollback shortcuts: exact Shift (no Ctrl/Alt), repeat allowed.
     * Fallback VT100 bytes are also populated so alt-screen apps can receive them. */
    if ((mods & TERM_MOD_SHIFT) != 0u &&
        (mods & (TERM_MOD_CTRL | TERM_MOD_ALT)) == 0u) {
        switch (sc) {
        case 0x149u: /* Shift+Page Up */
            out->action = TERM_KEY_ACTION_SCROLL_PAGE_UP;
            return emit_bytes(out, "\x1b[5~", 4u);
        case 0x151u: /* Shift+Page Down */
            out->action = TERM_KEY_ACTION_SCROLL_PAGE_DOWN;
            return emit_bytes(out, "\x1b[6~", 4u);
        case 0x147u: /* Shift+Home */
            out->action = TERM_KEY_ACTION_SCROLL_TOP;
            return emit_bytes(out, "\x1b[H", 3u);
        case 0x14Fu: /* Shift+End */
            out->action = TERM_KEY_ACTION_SCROLL_BOTTOM;
            return emit_bytes(out, "\x1b[F", 3u);
        default:
            break;
        }
    }

    /* 2. Fixed control keys and VT100 navigation keys (independent of Ctrl/Alt). */
    switch (sc) {
    case 0x1Cu:  /* Enter */
    case 0x11Cu: /* Keypad Enter */
        return emit_byte(out, (uint8_t)'\n');
    case 0x0Eu:  /* Backspace */
        return emit_byte(out, (uint8_t)'\b');
    case 0x0Fu:  /* Tab */
        return emit_byte(out, (uint8_t)'\t');
    case 0x01u:  /* Esc */
        return emit_byte(out, 0x1Bu);
    case 0x148u: /* Up */
        return emit_bytes(out, "\x1b[A", 3u);
    case 0x150u: /* Down */
        return emit_bytes(out, "\x1b[B", 3u);
    case 0x14Du: /* Right */
        return emit_bytes(out, "\x1b[C", 3u);
    case 0x14Bu: /* Left */
        return emit_bytes(out, "\x1b[D", 3u);
    case 0x147u: /* Home */
        return emit_bytes(out, "\x1b[H", 3u);
    case 0x14Fu: /* End */
        return emit_bytes(out, "\x1b[F", 3u);
    case 0x153u: /* Delete */
        return emit_bytes(out, "\x1b[3~", 4u);
    case 0x149u: /* Page Up */
        return emit_bytes(out, "\x1b[5~", 4u);
    case 0x151u: /* Page Down */
        return emit_bytes(out, "\x1b[6~", 4u);
    case 0x135u: /* Keypad '/' */
        return emit_byte(out, (uint8_t)'/');
    default:
        break;
    }

    /* 2b. Clipboard & zoom shortcuts: exact Ctrl+Shift (no Alt) before plain Ctrl. */
    if ((mods & TERM_MOD_CTRL) != 0u &&
        (mods & TERM_MOD_SHIFT) != 0u &&
        (mods & TERM_MOD_ALT) == 0u) {
        char base = (char)input_ps2_scancode_to_ascii(sc, 0, 0);
        term_key_action_t act = TERM_KEY_ACTION_NONE;
        if (base == 'c') {
            act = TERM_KEY_ACTION_COPY;
        } else if (base == 'v') {
            act = TERM_KEY_ACTION_PASTE;
        } else if (base == '=' || sc == 0x4Eu) {
            act = TERM_KEY_ACTION_ZOOM_IN;
        } else if (base == '-' || sc == 0x4Au) {
            act = TERM_KEY_ACTION_ZOOM_OUT;
        } else if (base == '0') {
            act = TERM_KEY_ACTION_ZOOM_RESET;
        }
        if (act != TERM_KEY_ACTION_NONE) {
            if (ev->action != WM_KEY_DOWN) {
                return false;
            }
            out->action = act;
            out->len = 0u;
            out->send_sigint = false;
            return true;
        }
    }

    /* 3. Ctrl combinations (libinput sets codepoint=0 when Ctrl is held). */
    if ((mods & TERM_MOD_CTRL) != 0u) {
        char base = (char)input_ps2_scancode_to_ascii(sc, 0, 0);
        if (base >= 'a' && base <= 'z') {
            uint8_t ctrl = (uint8_t)(base - 'a' + 1);
            if (base == 'c') out->send_sigint = true;
            return emit_byte(out, ctrl);
        }
        switch (base) {
        case '[':  return emit_byte(out, 0x1Bu);
        case '\\': return emit_byte(out, 0x1Cu);
        case ']':  return emit_byte(out, 0x1Du);
        case '6':  return emit_byte(out, 0x1Eu);
        case '-':
        case '/':  return emit_byte(out, 0x1Fu);
        case '2':  /* Ignore Ctrl+2 so no NUL byte is injected. */
        default:   return false;
        }
    }

    /* 4. Alt combinations (libinput sets codepoint=0 when Alt is held). */
    if ((mods & TERM_MOD_ALT) != 0u) {
        char ch = (char)input_ps2_scancode_to_ascii(
            sc,
            (mods & TERM_MOD_SHIFT) != 0u,
            (mods & TERM_MOD_CAPS)  != 0u);
        if (ch == 0 && ev->codepoint >= 0x20u && ev->codepoint <= 0x7Eu) {
            ch = (char)ev->codepoint;
        }
        if (ch >= 0x20 && ch <= 0x7E) {
            out->bytes[0] = 0x1Bu;
            out->bytes[1] = (uint8_t)ch;
            out->len = 2u;
            return true;
        }
        return false;
    }

    /* 5. Printable ASCII codepoint. */
    if (ev->codepoint >= 0x20u && ev->codepoint <= 0x7Eu) {
        return emit_byte(out, (uint8_t)ev->codepoint);
    }

    /* 6. Keypad operators when codepoint == 0. */
    switch (sc) {
    case 0x37u: return emit_byte(out, (uint8_t)'*');
    case 0x4Au: return emit_byte(out, (uint8_t)'-');
    case 0x4Eu: return emit_byte(out, (uint8_t)'+');
    default:    return false;
    }
}
