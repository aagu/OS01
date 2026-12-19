#ifndef _GUI_RESOURCE_PRIVATE_H
#define _GUI_RESOURCE_PRIVATE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <gui/gui_resource.h>
#include <gui_render_private.h>

#ifdef __cplusplus
extern "C" {
#endif

struct gui_surface {
    gui_platform_t    *platform;
    struct gui_surface *prev;
    struct gui_surface *next;
    uint32_t           refcount;
    uint32_t           width;
    uint32_t           height;
    uint32_t           stride_px;
    gui_pixel_format_t format;
    uint64_t           bytes;
    size_t             mmap_size;
    bool               backed_by_pool;
    uint32_t          *pixels;
};

struct gui_layer {
    gui_platform_t   *platform;
    struct gui_layer *prev;
    struct gui_layer *next;
    uint32_t          refcount;
    bool              attached;
    bool              visible;
    uint8_t           opacity;
    int32_t           x;
    int32_t           y;
    int32_t           z_order;
    uint64_t          create_seq;
    gui_surface_t    *surface;
};

/* 平台销毁前解绑所有存活 layer 并迁出 pool-backed surface（必须在 gui_pool_destroy 之前调用） */
void gui_resource_detach_all(gui_platform_t *platform);

/* 将附着到 platform 的可见图层按 (z_order, create_seq) 升序合成到光栅目标：
 * above_widgets == false 合成 z_order < 0；above_widgets == true 合成 z_order >= 0。 */
void gui_layer_composite_pass(const gui_platform_t *platform,
                              const gui_raster_target_t *dst,
                              bool above_widgets);

#ifdef __cplusplus
}
#endif

#endif /* _GUI_RESOURCE_PRIVATE_H */
