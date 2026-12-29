#ifndef _GUI_INPUT_PS2_H
#define _GUI_INPUT_PS2_H

#include <stdint.h>

#include <gui/gui_input.h>
#include <input/ps2.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ═══════════════════════════════════════════════════════════════
 *  纯用户态 PS/2 Set 1 键盘解码器（libgui 兼容封装层）
 *
 *  唯一真实实现（SSOT）位于独立基础库 libinput（<input/ps2.h>）。
 *  本头文件保留原有 gui_ps2_* 常量、类型布局与函数 ABI，供既有
 *  libgui 消费者零破坏继续编译链接；新代码应直接包含 <input/ps2.h>
 *  并链接 -linput。
 * ═══════════════════════════════════════════════════════════════ */

#define GUI_PS2_KEY_E0         INPUT_PS2_KEY_E0

#define GUI_PS2_KEY_LSHIFT     INPUT_PS2_KEY_LSHIFT
#define GUI_PS2_KEY_RSHIFT     INPUT_PS2_KEY_RSHIFT
#define GUI_PS2_KEY_LCTRL      INPUT_PS2_KEY_LCTRL
#define GUI_PS2_KEY_RCTRL      INPUT_PS2_KEY_RCTRL
#define GUI_PS2_KEY_LALT       INPUT_PS2_KEY_LALT
#define GUI_PS2_KEY_RALT       INPUT_PS2_KEY_RALT
#define GUI_PS2_KEY_CAPS       INPUT_PS2_KEY_CAPS
#define GUI_PS2_KEY_NUMLOCK    INPUT_PS2_KEY_NUMLOCK
#define GUI_PS2_KEY_SCROLLLOCK INPUT_PS2_KEY_SCROLLLOCK
#define GUI_PS2_KEY_LSUPER     INPUT_PS2_KEY_LSUPER
#define GUI_PS2_KEY_RSUPER     INPUT_PS2_KEY_RSUPER

static inline int gui_ps2_is_modifier_key(uint32_t physical_key)
{
    return input_ps2_is_modifier_key(physical_key);
}

typedef input_ps2_ascii_t gui_ps2_ascii_t;

static inline uint32_t gui_ps2_scancode_to_ascii(uint32_t physical_key,
                                                 int shift, int caps)
{
    return input_ps2_scancode_to_ascii(physical_key, shift, caps);
}

#define GUI_PS2_KEY_SLOTS         INPUT_PS2_KEY_SLOTS
#define GUI_PS2_KEY_SLOT_E0_BASE  INPUT_PS2_KEY_SLOT_E0_BASE
#define GUI_PS2_PREFIX_TIMEOUT_MS INPUT_PS2_PREFIX_TIMEOUT_MS

typedef input_ps2_state_t gui_ps2_state_t;

static inline unsigned gui_ps2_key_slot(uint16_t physical_key)
{
    return input_ps2_key_slot(physical_key);
}

void gui_ps2_init(gui_ps2_state_t *st, uint16_t initial_modifiers);

int gui_ps2_feed(gui_ps2_state_t *st, uint8_t byte, uint64_t now_ms,
                 gui_key_event_t *out);

void gui_ps2_expire(gui_ps2_state_t *st, uint64_t now_ms);

#ifdef __cplusplus
}
#endif

#endif /* _GUI_INPUT_PS2_H */
