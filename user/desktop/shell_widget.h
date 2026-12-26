#ifndef OS01_SHELL_WIDGET_H
#define OS01_SHELL_WIDGET_H

#include <gui/gui_layout.h>
#include <gui/gui_platform.h>
#include <gui/gui_theme.h>
#include <gui/gui_widget.h>

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

gui_appearance_t shell_widget_make_appearance(gui_variant_t variant,
                                              gui_color_role_t bg,
                                              gui_color_role_t text,
                                              gui_theme_font_t font,
                                              gui_theme_radius_t radius,
                                              gui_theme_elevation_t elevation,
                                              bool filled, bool rounded,
                                              bool bordered);
gui_color_role_t shell_widget_elevation_role(gui_theme_elevation_t elevation);
gui_appearance_t shell_widget_card_appearance(gui_theme_elevation_t elevation,
                                              gui_color_role_t bg_role);
gui_widget_t shell_widget_make(gui_platform_t *platform, gui_widget_t parent,
                               gui_widget_kind_t kind);
bool shell_widget_apply_appearance(gui_platform_t *platform, gui_widget_t widget,
                                   const gui_appearance_t *appearance);
bool shell_widget_set_geometry(gui_platform_t *platform, gui_widget_t widget,
                               int32_t x, int32_t y, int32_t width, int32_t height);
bool shell_widget_set_position(gui_platform_t *platform, gui_widget_t widget,
                               int32_t x, int32_t y);
bool shell_widget_set_geometry_width(gui_platform_t *platform, gui_widget_t widget,
                                     int32_t x, int32_t y, int32_t width);
bool shell_widget_set_alignment(gui_platform_t *platform, gui_widget_t widget,
                                gui_align_t anchor, int32_t x_offset,
                                int32_t y_offset);
bool shell_widget_set_layout_none(gui_platform_t *platform, gui_widget_t widget,
                                  int32_t pad_top, int32_t pad_bottom,
                                  int32_t pad_left, int32_t pad_right);
bool shell_widget_set_layout_column(gui_platform_t *platform, gui_widget_t widget,
                                    int32_t gap, int32_t pad_top,
                                    int32_t pad_bottom, int32_t pad_left,
                                    int32_t pad_right);
bool shell_widget_set_scroll_both(gui_platform_t *platform, gui_widget_t widget);
bool shell_widget_set_scroll_none(gui_platform_t *platform, gui_widget_t widget);
bool shell_widget_set_label_scroll(gui_platform_t *platform, gui_widget_t widget,
                                   gui_text_mode_t mode, gui_text_align_t align);
gui_widget_t shell_widget_make_label(gui_platform_t *platform, gui_widget_t parent,
                                     const char *text, gui_theme_font_t font,
                                     gui_color_role_t color);

#ifdef __cplusplus
}
#endif

#endif /* OS01_SHELL_WIDGET_H */
