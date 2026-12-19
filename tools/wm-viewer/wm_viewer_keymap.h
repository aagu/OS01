#ifndef OS01_WM_VIEWER_KEYMAP_H
#define OS01_WM_VIEWER_KEYMAP_H

#include <stdint.h>

/* OS01 gui_modifier_t bit positions (libgui/include/gui/gui_input.h) */
#define WM_VIEWER_MOD_LSHIFT (1u << 0)
#define WM_VIEWER_MOD_RSHIFT (1u << 1)
#define WM_VIEWER_MOD_LCTRL  (1u << 2)
#define WM_VIEWER_MOD_RCTRL  (1u << 3)
#define WM_VIEWER_MOD_LALT   (1u << 4)
#define WM_VIEWER_MOD_RALT   (1u << 5)
#define WM_VIEWER_MOD_CAPS   (1u << 6)

#ifndef WM_VIEWER_HEADLESS_ONLY
#include <SDL.h>

/* Map SDL_Keymod to OS01 gui_modifier_t bitmask. */
static inline uint16_t wm_viewer_sdl_mods_to_os01(uint16_t sdl_mod)
{
    uint16_t out = 0;
    if (sdl_mod & KMOD_LSHIFT) out |= WM_VIEWER_MOD_LSHIFT;
    if (sdl_mod & KMOD_RSHIFT) out |= WM_VIEWER_MOD_RSHIFT;
    if (sdl_mod & KMOD_LCTRL)  out |= WM_VIEWER_MOD_LCTRL;
    if (sdl_mod & KMOD_RCTRL)  out |= WM_VIEWER_MOD_RCTRL;
    if (sdl_mod & KMOD_LALT)   out |= WM_VIEWER_MOD_LALT;
    if (sdl_mod & KMOD_RALT)   out |= WM_VIEWER_MOD_RALT;
    if (sdl_mod & KMOD_CAPS)   out |= WM_VIEWER_MOD_CAPS;
    return out;
}

/*
 * Map SDL_Scancode to OS01 PS/2 Set 1 physical_key (E0 keys use 0x100 | sc).
 * Returns 0 if unmapped.
 */
static inline uint16_t wm_viewer_sdl_scancode_to_ps2(SDL_Scancode sc)
{
    switch (sc) {
    /* Control / Escape / Row 0 */
    case SDL_SCANCODE_ESCAPE:       return 0x001u;
    case SDL_SCANCODE_1:            return 0x002u;
    case SDL_SCANCODE_2:            return 0x003u;
    case SDL_SCANCODE_3:            return 0x004u;
    case SDL_SCANCODE_4:            return 0x005u;
    case SDL_SCANCODE_5:            return 0x006u;
    case SDL_SCANCODE_6:            return 0x007u;
    case SDL_SCANCODE_7:            return 0x008u;
    case SDL_SCANCODE_8:            return 0x009u;
    case SDL_SCANCODE_9:            return 0x00Au;
    case SDL_SCANCODE_0:            return 0x00Bu;
    case SDL_SCANCODE_MINUS:        return 0x00Cu;
    case SDL_SCANCODE_EQUALS:       return 0x00Du;
    case SDL_SCANCODE_BACKSPACE:    return 0x00Eu;
    case SDL_SCANCODE_TAB:          return 0x00Fu;

    /* Row 1 (QWERTY) */
    case SDL_SCANCODE_Q:            return 0x010u;
    case SDL_SCANCODE_W:            return 0x011u;
    case SDL_SCANCODE_E:            return 0x012u;
    case SDL_SCANCODE_R:            return 0x013u;
    case SDL_SCANCODE_T:            return 0x014u;
    case SDL_SCANCODE_Y:            return 0x015u;
    case SDL_SCANCODE_U:            return 0x016u;
    case SDL_SCANCODE_I:            return 0x017u;
    case SDL_SCANCODE_O:            return 0x018u;
    case SDL_SCANCODE_P:            return 0x019u;
    case SDL_SCANCODE_LEFTBRACKET:  return 0x01Au;
    case SDL_SCANCODE_RIGHTBRACKET: return 0x01Bu;
    case SDL_SCANCODE_RETURN:       return 0x01Cu;
    case SDL_SCANCODE_LCTRL:        return 0x01Du;

    /* Row 2 (ASDF) */
    case SDL_SCANCODE_A:            return 0x01Eu;
    case SDL_SCANCODE_S:            return 0x01Fu;
    case SDL_SCANCODE_D:            return 0x020u;
    case SDL_SCANCODE_F:            return 0x021u;
    case SDL_SCANCODE_G:            return 0x022u;
    case SDL_SCANCODE_H:            return 0x023u;
    case SDL_SCANCODE_J:            return 0x024u;
    case SDL_SCANCODE_K:            return 0x025u;
    case SDL_SCANCODE_L:            return 0x026u;
    case SDL_SCANCODE_SEMICOLON:    return 0x027u;
    case SDL_SCANCODE_APOSTROPHE:   return 0x028u;
    case SDL_SCANCODE_GRAVE:        return 0x029u;
    case SDL_SCANCODE_LSHIFT:       return 0x02Au;
    case SDL_SCANCODE_BACKSLASH:    return 0x02Bu;

    /* Row 3 (ZXCV) */
    case SDL_SCANCODE_Z:            return 0x02Cu;
    case SDL_SCANCODE_X:            return 0x02Du;
    case SDL_SCANCODE_C:            return 0x02Eu;
    case SDL_SCANCODE_V:            return 0x02Fu;
    case SDL_SCANCODE_B:            return 0x030u;
    case SDL_SCANCODE_N:            return 0x031u;
    case SDL_SCANCODE_M:            return 0x032u;
    case SDL_SCANCODE_COMMA:        return 0x033u;
    case SDL_SCANCODE_PERIOD:       return 0x034u;
    case SDL_SCANCODE_SLASH:        return 0x035u;
    case SDL_SCANCODE_RSHIFT:       return 0x036u;
    case SDL_SCANCODE_KP_MULTIPLY:  return 0x037u;
    case SDL_SCANCODE_LALT:         return 0x038u;
    case SDL_SCANCODE_SPACE:        return 0x039u;
    case SDL_SCANCODE_CAPSLOCK:     return 0x03Au;

    /* Function keys */
    case SDL_SCANCODE_F1:           return 0x03Bu;
    case SDL_SCANCODE_F2:           return 0x03Cu;
    case SDL_SCANCODE_F3:           return 0x03Du;
    case SDL_SCANCODE_F4:           return 0x03Eu;
    case SDL_SCANCODE_F5:           return 0x03Fu;
    case SDL_SCANCODE_F6:           return 0x040u;
    case SDL_SCANCODE_F7:           return 0x041u;
    case SDL_SCANCODE_F8:           return 0x042u;
    case SDL_SCANCODE_F9:           return 0x043u;
    case SDL_SCANCODE_F10:          return 0x044u;
    case SDL_SCANCODE_NUMLOCKCLEAR: return 0x045u;
    case SDL_SCANCODE_SCROLLLOCK:   return 0x046u;
    case SDL_SCANCODE_F11:          return 0x057u;
    case SDL_SCANCODE_F12:          return 0x058u;

    /* Keypad */
    case SDL_SCANCODE_KP_7:         return 0x047u;
    case SDL_SCANCODE_KP_8:         return 0x048u;
    case SDL_SCANCODE_KP_9:         return 0x049u;
    case SDL_SCANCODE_KP_MINUS:     return 0x04Au;
    case SDL_SCANCODE_KP_4:         return 0x04Bu;
    case SDL_SCANCODE_KP_5:         return 0x04Cu;
    case SDL_SCANCODE_KP_6:         return 0x04Du;
    case SDL_SCANCODE_KP_PLUS:      return 0x04Eu;
    case SDL_SCANCODE_KP_1:         return 0x04Fu;
    case SDL_SCANCODE_KP_2:         return 0x050u;
    case SDL_SCANCODE_KP_3:         return 0x051u;
    case SDL_SCANCODE_KP_0:         return 0x052u;
    case SDL_SCANCODE_KP_PERIOD:    return 0x053u;
    case SDL_SCANCODE_KP_ENTER:     return 0x11Cu;
    case SDL_SCANCODE_KP_DIVIDE:    return 0x135u;

    /* E0 Extended Navigation & Right Modifiers */
    case SDL_SCANCODE_RCTRL:        return 0x11Du;
    case SDL_SCANCODE_RALT:         return 0x138u;
    case SDL_SCANCODE_HOME:         return 0x147u;
    case SDL_SCANCODE_UP:           return 0x148u;
    case SDL_SCANCODE_PAGEUP:       return 0x149u;
    case SDL_SCANCODE_LEFT:         return 0x14Bu;
    case SDL_SCANCODE_RIGHT:        return 0x14Du;
    case SDL_SCANCODE_END:          return 0x14Fu;
    case SDL_SCANCODE_DOWN:         return 0x150u;
    case SDL_SCANCODE_PAGEDOWN:     return 0x151u;
    case SDL_SCANCODE_INSERT:       return 0x152u;
    case SDL_SCANCODE_DELETE:       return 0x153u;
    case SDL_SCANCODE_LGUI:         return 0x15Bu;
    case SDL_SCANCODE_RGUI:         return 0x15Cu;

    default:                        return 0u;
    }
}

/* Primary-zone ASCII fallback when SDL_TEXTINPUT is not used (e.g. control combos or sync lookup). */
static inline uint32_t wm_viewer_ps2_to_ascii(uint16_t ps2, uint16_t mods)
{
    if ((mods & (WM_VIEWER_MOD_LCTRL | WM_VIEWER_MOD_RCTRL |
                 WM_VIEWER_MOD_LALT  | WM_VIEWER_MOD_RALT)) != 0u) {
        return 0u;
    }
    if (ps2 >= 0x80u) return 0u;
    int shift = (mods & (WM_VIEWER_MOD_LSHIFT | WM_VIEWER_MOD_RSHIFT)) != 0u;
    int caps  = (mods & WM_VIEWER_MOD_CAPS) != 0u;

    static const struct { char base; char shifted; uint8_t alpha; } tbl[0x80] = {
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
    if (tbl[ps2].base == 0) return 0u;
    if (tbl[ps2].alpha) {
        return (uint32_t)((shift ^ caps) ? tbl[ps2].shifted : tbl[ps2].base);
    }
    return (uint32_t)(shift ? tbl[ps2].shifted : tbl[ps2].base);
}
#endif /* !WM_VIEWER_HEADLESS_ONLY */

#endif /* OS01_WM_VIEWER_KEYMAP_H */
