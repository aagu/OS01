#include "shell_widget.h"

#include <string.h>

gui_appearance_t shell_widget_make_appearance(gui_variant_t variant,
                                              gui_color_role_t bg,
                                              gui_color_role_t text,
                                              gui_theme_font_t font,
                                              gui_theme_radius_t radius,
                                              gui_theme_elevation_t elevation,
                                              bool filled, bool rounded,
                                              bool bordered)
{
    gui_appearance_t ap;
    ap.variant = variant;
    ap.bg_role = bg;
    ap.text_role = text;
    ap.border_role = GUI_COLOR_OUTLINE_VARIANT;
    ap.font = font;
    ap.radius = radius;
    ap.elevation = elevation;
    ap.filled = filled;
    ap.rounded = rounded;
    ap.bordered = bordered;
    return ap;
}

gui_color_role_t shell_widget_elevation_role(gui_theme_elevation_t elevation)
{
    switch (elevation) {
    case GUI_THEME_ELEVATION_0: return GUI_COLOR_SURFACE;
    case GUI_THEME_ELEVATION_1: return GUI_COLOR_SURFACE_CONTAINER_LOW;
    case GUI_THEME_ELEVATION_2: return GUI_COLOR_SURFACE_CONTAINER;
    case GUI_THEME_ELEVATION_3: return GUI_COLOR_SURFACE_CONTAINER_HIGH;
    case GUI_THEME_ELEVATION_4:
    case GUI_THEME_ELEVATION_5:
    default:                    return GUI_COLOR_SURFACE_CONTAINER_HIGHEST;
    }
}

gui_appearance_t shell_widget_card_appearance(gui_theme_elevation_t elevation,
                                              gui_color_role_t bg_role)
{
    return shell_widget_make_appearance(GUI_VARIANT_CARD, bg_role,
                                        GUI_COLOR_ON_SURFACE,
                                        GUI_THEME_FONT_BODY,
                                        GUI_THEME_RADIUS_LG, elevation,
                                        true, true, true);
}

gui_widget_t shell_widget_make(gui_platform_t *platform, gui_widget_t parent,
                               gui_widget_kind_t kind)
{
    gui_widget_t widget = GUI_WIDGET_NONE;
    if (!platform || gui_widget_create(platform, parent, kind, &widget) != 0) {
        return GUI_WIDGET_NONE;
    }
    return widget;
}

bool shell_widget_apply_appearance(gui_platform_t *platform, gui_widget_t widget,
                                   const gui_appearance_t *appearance)
{
    return platform && appearance &&
           gui_widget_set_appearance(platform, widget, appearance) == 0;
}

bool shell_widget_set_geometry(gui_platform_t *platform, gui_widget_t widget,
                               int32_t x, int32_t y, int32_t width, int32_t height)
{
    gui_geometry_t geometry;
    geometry.x = x;
    geometry.y = y;
    geometry.width = GUI_SIZE_PX(width);
    geometry.height = GUI_SIZE_PX(height);
    return platform && gui_widget_set_geometry(platform, widget, &geometry) == 0;
}

bool shell_widget_set_position(gui_platform_t *platform, gui_widget_t widget,
                               int32_t x, int32_t y)
{
    gui_geometry_t geometry;
    geometry.x = x;
    geometry.y = y;
    geometry.width = GUI_SIZE_CONTENT;
    geometry.height = GUI_SIZE_CONTENT;
    return platform && gui_widget_set_geometry(platform, widget, &geometry) == 0;
}

bool shell_widget_set_geometry_width(gui_platform_t *platform, gui_widget_t widget,
                                     int32_t x, int32_t y, int32_t width)
{
    gui_geometry_t geometry;
    geometry.x = x;
    geometry.y = y;
    geometry.width = GUI_SIZE_PX(width);
    geometry.height = GUI_SIZE_CONTENT;
    return platform && gui_widget_set_geometry(platform, widget, &geometry) == 0;
}

bool shell_widget_set_alignment(gui_platform_t *platform, gui_widget_t widget,
                                gui_align_t anchor, int32_t x_offset,
                                int32_t y_offset)
{
    gui_alignment_t alignment;
    alignment.anchor = anchor;
    alignment.x_offset = x_offset;
    alignment.y_offset = y_offset;
    return platform && gui_widget_set_alignment(platform, widget, &alignment) == 0;
}

bool shell_widget_set_layout_none(gui_platform_t *platform, gui_widget_t widget,
                                  int32_t pad_top, int32_t pad_bottom,
                                  int32_t pad_left, int32_t pad_right)
{
    gui_layout_t layout;
    layout.flow = GUI_FLOW_NONE;
    layout.main_align = GUI_FLOW_ALIGN_START;
    layout.cross_align = GUI_FLOW_ALIGN_START;
    layout.grow = 0u;
    layout.gap = 0;
    layout.pad_top = pad_top;
    layout.pad_bottom = pad_bottom;
    layout.pad_left = pad_left;
    layout.pad_right = pad_right;
    return platform && gui_widget_set_layout(platform, widget, &layout) == 0;
}

bool shell_widget_set_layout_column(gui_platform_t *platform, gui_widget_t widget,
                                    int32_t gap, int32_t pad_top,
                                    int32_t pad_bottom, int32_t pad_left,
                                    int32_t pad_right)
{
    gui_layout_t layout;
    layout.flow = GUI_FLOW_COLUMN;
    layout.main_align = GUI_FLOW_ALIGN_START;
    layout.cross_align = GUI_FLOW_ALIGN_START;
    layout.grow = 0u;
    layout.gap = gap;
    layout.pad_top = pad_top;
    layout.pad_bottom = pad_bottom;
    layout.pad_left = pad_left;
    layout.pad_right = pad_right;
    return platform && gui_widget_set_layout(platform, widget, &layout) == 0;
}

bool shell_widget_set_scroll_both(gui_platform_t *platform, gui_widget_t widget)
{
    gui_scroll_t scroll;
    scroll.horizontal = true;
    scroll.vertical = true;
    scroll.text_mode = GUI_TEXT_MODE_WRAP;
    scroll.text_align = GUI_TEXT_ALIGN_LEFT;
    return platform && gui_widget_set_scroll(platform, widget, &scroll) == 0;
}

bool shell_widget_set_scroll_none(gui_platform_t *platform, gui_widget_t widget)
{
    gui_scroll_t scroll;
    scroll.horizontal = false;
    scroll.vertical = false;
    scroll.text_mode = GUI_TEXT_MODE_WRAP;
    scroll.text_align = GUI_TEXT_ALIGN_LEFT;
    return platform && gui_widget_set_scroll(platform, widget, &scroll) == 0;
}

bool shell_widget_set_label_scroll(gui_platform_t *platform, gui_widget_t widget,
                                   gui_text_mode_t mode, gui_text_align_t align)
{
    gui_scroll_t scroll;
    scroll.horizontal = false;
    scroll.vertical = false;
    scroll.text_mode = mode;
    scroll.text_align = align;
    return platform && gui_widget_set_scroll(platform, widget, &scroll) == 0;
}

gui_widget_t shell_widget_make_label(gui_platform_t *platform, gui_widget_t parent,
                                     const char *text, gui_theme_font_t font,
                                     gui_color_role_t color)
{
    gui_widget_t label = shell_widget_make(platform, parent, GUI_WIDGET_LABEL);
    gui_appearance_t appearance;
    if (label.id == 0) {
        return GUI_WIDGET_NONE;
    }
    appearance = shell_widget_make_appearance(GUI_VARIANT_PLAIN,
                                              GUI_COLOR_SURFACE, color, font,
                                              GUI_THEME_RADIUS_MD,
                                              GUI_THEME_ELEVATION_0,
                                              false, false, false);
    if (!shell_widget_apply_appearance(platform, label, &appearance) ||
        !shell_widget_set_scroll_none(platform, label)) {
        return GUI_WIDGET_NONE;
    }
    if (text != NULL && gui_widget_set_text(platform, label, text) != 0) {
        return GUI_WIDGET_NONE;
    }
    return label;
}
