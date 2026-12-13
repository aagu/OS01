/*
 * icon_builtin.c — GUI-4 内嵌 16x16 A8 图标资源
 *
 * 每个图标为 16x16（256 字节）A8 alpha 掩码，渲染时按控件前景色着色。
 */

#include <gui_font_private.h>

#define _ 0x00u
#define m 0x99u
#define X 0xFFu

/* GUI_ICON_FOLDER */
static const uint8_t s_icon_folder[GUI_ICON_SIZE * GUI_ICON_SIZE] = {
    _,_,_,_,_,_,_,_,_,_,_,_,_,_,_,_,
    _,_,_,_,_,_,_,_,_,_,_,_,_,_,_,_,
    _,m,X,X,X,X,m,_,_,_,_,_,_,_,_,_,
    _,X,X,X,X,X,X,m,_,_,_,_,_,_,_,_,
    _,X,X,X,X,X,X,X,X,X,X,X,X,X,m,_,
    _,X,X,X,X,X,X,X,X,X,X,X,X,X,X,_,
    _,X,m,m,m,m,m,m,m,m,m,m,m,m,X,_,
    _,X,X,X,X,X,X,X,X,X,X,X,X,X,X,_,
    _,X,X,X,X,X,X,X,X,X,X,X,X,X,X,_,
    _,X,X,X,X,X,X,X,X,X,X,X,X,X,X,_,
    _,X,X,X,X,X,X,X,X,X,X,X,X,X,X,_,
    _,X,X,X,X,X,X,X,X,X,X,X,X,X,X,_,
    _,X,X,X,X,X,X,X,X,X,X,X,X,X,X,_,
    _,m,X,X,X,X,X,X,X,X,X,X,X,X,m,_,
    _,_,_,_,_,_,_,_,_,_,_,_,_,_,_,_,
    _,_,_,_,_,_,_,_,_,_,_,_,_,_,_,_,
};

/* GUI_ICON_TERMINAL (>_) */
static const uint8_t s_icon_terminal[GUI_ICON_SIZE * GUI_ICON_SIZE] = {
    _,_,_,_,_,_,_,_,_,_,_,_,_,_,_,_,
    _,m,X,X,X,X,X,X,X,X,X,X,X,X,m,_,
    _,X,_,_,_,_,_,_,_,_,_,_,_,_,X,_,
    _,X,_,_,_,_,_,_,_,_,_,_,_,_,X,_,
    _,X,_,X,m,_,_,_,_,_,_,_,_,_,X,_,
    _,X,_,_,X,m,_,_,_,_,_,_,_,_,X,_,
    _,X,_,_,_,X,m,_,_,_,_,_,_,_,X,_,
    _,X,_,_,_,_,X,_,_,_,_,_,_,_,X,_,
    _,X,_,_,_,X,m,_,_,_,_,_,_,_,X,_,
    _,X,_,_,X,m,_,_,_,_,_,_,_,_,X,_,
    _,X,_,X,m,_,_,X,X,X,X,X,_,_,X,_,
    _,X,_,_,_,_,_,X,X,X,X,X,_,_,X,_,
    _,X,_,_,_,_,_,_,_,_,_,_,_,_,X,_,
    _,m,X,X,X,X,X,X,X,X,X,X,X,X,m,_,
    _,_,_,_,_,_,_,_,_,_,_,_,_,_,_,_,
    _,_,_,_,_,_,_,_,_,_,_,_,_,_,_,_,
};

/* GUI_ICON_SYSTEM (CPU/chip) */
static const uint8_t s_icon_system[GUI_ICON_SIZE * GUI_ICON_SIZE] = {
    _,_,_,_,X,_,_,X,_,_,X,_,_,_,_,_,
    _,_,_,_,X,_,_,X,_,_,X,_,_,_,_,_,
    _,_,_,m,X,X,X,X,X,X,X,X,m,_,_,_,
    _,_,_,X,_,_,_,_,_,_,_,_,X,_,_,_,
    _,X,X,X,_,m,X,X,X,X,m,_,X,X,X,_,
    _,_,_,X,_,X,X,X,X,X,X,_,X,_,_,_,
    _,_,_,X,_,X,X,X,X,X,X,_,X,_,_,_,
    _,X,X,X,_,X,X,X,X,X,X,_,X,X,X,_,
    _,_,_,X,_,X,X,X,X,X,X,_,X,_,_,_,
    _,_,_,X,_,X,X,X,X,X,X,_,X,_,_,_,
    _,X,X,X,_,m,X,X,X,X,m,_,X,X,X,_,
    _,_,_,X,_,_,_,_,_,_,_,_,X,_,_,_,
    _,_,_,m,X,X,X,X,X,X,X,X,m,_,_,_,
    _,_,_,_,X,_,_,X,_,_,X,_,_,_,_,_,
    _,_,_,_,X,_,_,X,_,_,X,_,_,_,_,_,
    _,_,_,_,_,_,_,_,_,_,_,_,_,_,_,_,
};

/* GUI_ICON_SETTINGS (gear) */
static const uint8_t s_icon_settings[GUI_ICON_SIZE * GUI_ICON_SIZE] = {
    _,_,_,_,_,_,_,X,X,_,_,_,_,_,_,_,
    _,_,_,_,_,_,_,X,X,_,_,_,_,_,_,_,
    _,_,_,X,m,_,X,X,X,X,_,m,X,_,_,_,
    _,_,X,X,X,X,X,X,X,X,X,X,X,X,_,_,
    _,_,m,X,X,X,m,_,_,m,X,X,X,m,_,_,
    _,_,_,X,X,m,_,_,_,_,m,X,X,_,_,_,
    _,_,X,X,X,_,_,_,_,_,_,X,X,X,_,_,
    _,X,X,X,X,_,_,_,_,_,_,X,X,X,X,_,
    _,X,X,X,X,_,_,_,_,_,_,X,X,X,X,_,
    _,_,X,X,X,_,_,_,_,_,_,X,X,X,_,_,
    _,_,_,X,X,m,_,_,_,_,m,X,X,_,_,_,
    _,_,m,X,X,X,m,_,_,m,X,X,X,m,_,_,
    _,_,X,X,X,X,X,X,X,X,X,X,X,X,_,_,
    _,_,_,X,m,_,X,X,X,X,_,m,X,_,_,_,
    _,_,_,_,_,_,_,X,X,_,_,_,_,_,_,_,
    _,_,_,_,_,_,_,X,X,_,_,_,_,_,_,_,
};

/* GUI_ICON_BACK (left arrow) */
static const uint8_t s_icon_back[GUI_ICON_SIZE * GUI_ICON_SIZE] = {
    _,_,_,_,_,_,_,_,_,_,_,_,_,_,_,_,
    _,_,_,_,_,_,_,_,_,_,_,_,_,_,_,_,
    _,_,_,_,_,_,_,m,X,_,_,_,_,_,_,_,
    _,_,_,_,_,_,m,X,X,_,_,_,_,_,_,_,
    _,_,_,_,_,m,X,X,_,_,_,_,_,_,_,_,
    _,_,_,_,m,X,X,_,_,_,_,_,_,_,_,_,
    _,_,_,m,X,X,_,_,_,_,_,_,_,_,_,_,
    _,_,m,X,X,X,X,X,X,X,X,X,X,X,_,_,
    _,_,m,X,X,X,X,X,X,X,X,X,X,X,_,_,
    _,_,_,m,X,X,_,_,_,_,_,_,_,_,_,_,
    _,_,_,_,m,X,X,_,_,_,_,_,_,_,_,_,
    _,_,_,_,_,m,X,X,_,_,_,_,_,_,_,_,
    _,_,_,_,_,_,m,X,X,_,_,_,_,_,_,_,
    _,_,_,_,_,_,_,m,X,_,_,_,_,_,_,_,
    _,_,_,_,_,_,_,_,_,_,_,_,_,_,_,_,
    _,_,_,_,_,_,_,_,_,_,_,_,_,_,_,_,
};

/* GUI_ICON_CLOSE (X) */
static const uint8_t s_icon_close[GUI_ICON_SIZE * GUI_ICON_SIZE] = {
    _,_,_,_,_,_,_,_,_,_,_,_,_,_,_,_,
    _,_,_,_,_,_,_,_,_,_,_,_,_,_,_,_,
    _,_,X,X,m,_,_,_,_,_,_,m,X,X,_,_,
    _,_,X,X,X,m,_,_,_,_,m,X,X,X,_,_,
    _,_,m,X,X,X,m,_,_,m,X,X,X,m,_,_,
    _,_,_,_,X,X,X,m,m,X,X,X,_,_,_,_,
    _,_,_,_,_,X,X,X,X,X,X,_,_,_,_,_,
    _,_,_,_,_,_,X,X,X,X,_,_,_,_,_,_,
    _,_,_,_,_,_,X,X,X,X,_,_,_,_,_,_,
    _,_,_,_,_,X,X,X,X,X,X,_,_,_,_,_,
    _,_,_,_,X,X,X,m,m,X,X,X,_,_,_,_,
    _,_,m,X,X,X,m,_,_,m,X,X,X,m,_,_,
    _,_,X,X,X,m,_,_,_,_,m,X,X,X,_,_,
    _,_,X,X,m,_,_,_,_,_,_,m,X,X,_,_,
    _,_,_,_,_,_,_,_,_,_,_,_,_,_,_,_,
    _,_,_,_,_,_,_,_,_,_,_,_,_,_,_,_,
};

/* GUI_ICON_CHECK (checkmark) */
static const uint8_t s_icon_check[GUI_ICON_SIZE * GUI_ICON_SIZE] = {
    _,_,_,_,_,_,_,_,_,_,_,_,_,_,_,_,
    _,_,_,_,_,_,_,_,_,_,_,_,_,_,_,_,
    _,_,_,_,_,_,_,_,_,_,_,_,_,_,_,_,
    _,_,_,_,_,_,_,_,_,_,_,_,_,m,X,_,
    _,_,_,_,_,_,_,_,_,_,_,_,m,X,X,_,
    _,_,_,_,_,_,_,_,_,_,_,m,X,X,m,_,
    _,_,_,_,_,_,_,_,_,_,m,X,X,m,_,_,
    _,m,X,_,_,_,_,_,_,m,X,X,m,_,_,_,
    _,X,X,m,_,_,_,_,m,X,X,m,_,_,_,_,
    _,_,X,X,m,_,_,m,X,X,m,_,_,_,_,_,
    _,_,_,X,X,m,m,X,X,m,_,_,_,_,_,_,
    _,_,_,_,X,X,X,X,m,_,_,_,_,_,_,_,
    _,_,_,_,_,X,X,m,_,_,_,_,_,_,_,_,
    _,_,_,_,_,_,_,_,_,_,_,_,_,_,_,_,
    _,_,_,_,_,_,_,_,_,_,_,_,_,_,_,_,
    _,_,_,_,_,_,_,_,_,_,_,_,_,_,_,_,
};

#undef _
#undef m
#undef X

const uint8_t *gui_icon_get_bitmap(gui_icon_id_t icon)
{
    switch (icon) {
    case GUI_ICON_FOLDER:   return s_icon_folder;
    case GUI_ICON_TERMINAL: return s_icon_terminal;
    case GUI_ICON_SYSTEM:   return s_icon_system;
    case GUI_ICON_SETTINGS: return s_icon_settings;
    case GUI_ICON_BACK:     return s_icon_back;
    case GUI_ICON_CLOSE:    return s_icon_close;
    case GUI_ICON_CHECK:    return s_icon_check;
    default:                return NULL;
    }
}
