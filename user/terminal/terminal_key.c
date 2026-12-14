#include "terminal_key.h"
#include <string.h>

/* PS/2 Set 1 main scancode to unshifted/shifted ASCII tables (0x00..0x39).
 * Matches libgui/src/input_ps2.c so Ctrl/Alt combinations work even when
 * libgui clears codepoint to 0. */
static const char sc1_normal[0x3A] = {
    [0x02] = '1', [0x03] = '2', [0x04] = '3', [0x05] = '4', [0x06] = '5',
    [0x07] = '6', [0x08] = '7', [0x09] = '8', [0x0A] = '9', [0x0B] = '0',
    [0x0C] = '-', [0x0D] = '=',
    [0x10] = 'q', [0x11] = 'w', [0x12] = 'e', [0x13] = 'r', [0x14] = 't',
    [0x15] = 'y', [0x16] = 'u', [0x17] = 'i', [0x18] = 'o', [0x19] = 'p',
    [0x1A] = '[', [0x1B] = ']',
    [0x1E] = 'a', [0x1F] = 's', [0x20] = 'd', [0x21] = 'f', [0x22] = 'g',
    [0x23] = 'h', [0x24] = 'j', [0x25] = 'k', [0x26] = 'l', [0x27] = ';',
    [0x28] = '\'', [0x29] = '`',
    [0x2B] = '\\',
    [0x2C] = 'z', [0x2D] = 'x', [0x2E] = 'c', [0x2F] = 'v', [0x30] = 'b',
    [0x31] = 'n', [0x32] = 'm', [0x33] = ',', [0x34] = '.', [0x35] = '/',
    [0x39] = ' ',
};

static const char sc1_shifted[0x3A] = {
    [0x02] = '!', [0x03] = '@', [0x04] = '#', [0x05] = '$', [0x06] = '%',
    [0x07] = '^', [0x08] = '&', [0x09] = '*', [0x0A] = '(', [0x0B] = ')',
    [0x0C] = '_', [0x0D] = '+',
    [0x10] = 'Q', [0x11] = 'W', [0x12] = 'E', [0x13] = 'R', [0x14] = 'T',
    [0x15] = 'Y', [0x16] = 'U', [0x17] = 'I', [0x18] = 'O', [0x19] = 'P',
    [0x1A] = '{', [0x1B] = '}',
    [0x1E] = 'A', [0x1F] = 'S', [0x20] = 'D', [0x21] = 'F', [0x22] = 'G',
    [0x23] = 'H', [0x24] = 'J', [0x25] = 'K', [0x26] = 'L', [0x27] = ':',
    [0x28] = '"', [0x29] = '~',
    [0x2B] = '|',
    [0x2C] = 'Z', [0x2D] = 'X', [0x2E] = 'C', [0x2F] = 'V', [0x30] = 'B',
    [0x31] = 'N', [0x32] = 'M', [0x33] = '<', [0x34] = '>', [0x35] = '?',
    [0x39] = ' ',
};

static bool is_pure_modifier_scancode(uint32_t sc)
{
    switch (sc) {
    case 0x2Au:  /* LShift */
    case 0x36u:  /* RShift */
    case 0x1Du:  /* LCtrl */
    case 0x11Du: /* RCtrl */
    case 0x38u:  /* LAlt */
    case 0x138u: /* RAlt */
    case 0x3Au:  /* CapsLock */
    case 0x45u:  /* NumLock */
    case 0x46u:  /* ScrollLock */
    case 0x15Bu: /* LSuper */
    case 0x15Cu: /* RSuper */
        return true;
    default:
        return false;
    }
}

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
    if (is_pure_modifier_scancode(sc)) return false;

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

    /* 3. Ctrl combinations (libgui sets codepoint=0 when Ctrl is held). */
    if ((mods & TERM_MOD_CTRL) != 0u) {
        char base = (sc < 0x3Au) ? sc1_normal[sc] : 0;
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

    /* 4. Alt combinations (libgui sets codepoint=0 when Alt is held). */
    if ((mods & TERM_MOD_ALT) != 0u) {
        char ch = 0;
        if (sc < 0x3Au) {
            bool shift = (mods & TERM_MOD_SHIFT) != 0u;
            bool caps  = (mods & TERM_MOD_CAPS)  != 0u;
            char norm = sc1_normal[sc];
            if (norm >= 'a' && norm <= 'z') {
                ch = (shift ^ caps) ? sc1_shifted[sc] : norm;
            } else {
                ch = shift ? sc1_shifted[sc] : norm;
            }
        }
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
