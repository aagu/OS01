#ifndef _GUI_THEME_PRIVATE_H
#define _GUI_THEME_PRIVATE_H

/*
 * gui_theme_private.h — 原生主题解析器内部接口（GUI-4）
 *
 * 将 Material 3 设计令牌（gui_theme.h）与控件的外观描述、交互状态
 * （normal / hovered / pressed / focused / disabled）合并解析为光栅化层
 * 可直接消费的确定视觉参数。
 */

#include <stdbool.h>
#include <stdint.h>

#include <gui/gui_layout.h>
#include <gui/gui_theme.h>
#include <gui/gui_widget.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t bg_rgb;
    uint8_t  bg_opa;

    uint32_t text_rgb;
    uint8_t  text_opa;

    uint32_t border_rgb;
    int32_t  border_w;
    uint8_t  border_opa;

    uint32_t focus_ring_rgb;
    int32_t  focus_ring_w;
    uint8_t  focus_ring_opa;

    int32_t  radius;

    uint32_t shadow_rgb;
    int32_t  shadow_w;
    int32_t  shadow_offset_y;
    uint8_t  shadow_opa;

    gui_theme_font_t font;
} gui_resolved_style_t;

uint32_t gui_theme_color_role_rgb(gui_color_role_t role);

void gui_theme_resolve_style(gui_widget_kind_t kind, const gui_appearance_t *ap,
                             bool enabled, bool focused, bool hovered, bool pressed,
                             gui_resolved_style_t *out);

#ifdef __cplusplus
}
#endif

#endif /* _GUI_THEME_PRIVATE_H */
