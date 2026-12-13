#ifndef _GUI_CURSOR_ICON_H
#define _GUI_CURSOR_ICON_H

/*
 * gui_cursor_icon.h — 桌面鼠标光标的图像资源（内部头，不进 sysroot）。
 *
 * 资源是一张 16x24 的 ARGB8888 图像，由 tools/gen_cursor_icon.py 从
 * libgui/assets/cursor-arrow.png 离线生成到 libgui/src/cursor_icon.c。
 * 热点在左上角 (0,0)。
 */

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint16_t width;
    uint16_t height;
    const uint32_t *pixels; /* straight alpha 0xAARRGGBB，行优先 */
} gui_bitmap_argb8888_t;

extern const gui_bitmap_argb8888_t gui_cursor_icon;

#ifdef __cplusplus
}
#endif

#endif /* _GUI_CURSOR_ICON_H */
