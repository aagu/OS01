/*
 * resource.c — 显式引用计数 Surface / Layer 与平台资源预算生命周期管理（WB-4）
 */

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#include <gui/gui_resource.h>
#include <gui_platform_private.h>
#include <gui_pool_private.h>
#include <gui_render_private.h>
#include <gui_resource_private.h>

#define GUI_PAGE_SIZE 4096u

static size_t align_page(size_t n)
{
    if (n == 0u) {
        return GUI_PAGE_SIZE;
    }
    size_t rem = n % GUI_PAGE_SIZE;
    if (rem == 0u) {
        return n;
    }
    if (SIZE_MAX - n < (GUI_PAGE_SIZE - rem)) {
        return 0u;
    }
    return n + (GUI_PAGE_SIZE - rem);
}

static bool valid_surface_format(gui_pixel_format_t fmt)
{
    return fmt == GUI_PIXEL_FORMAT_XRGB8888 || fmt == GUI_PIXEL_FORMAT_ARGB8888;
}

static void mark_layer_dirty(gui_platform_t *p, int32_t x, int32_t y,
                             const gui_surface_t *surf)
{
    if (!p || !surf || surf->width == 0u || surf->height == 0u) {
        return;
    }
    int32_t x1 = x;
    int32_t y1 = y;
    int64_t x2 = (int64_t)x + (int64_t)surf->width;
    int64_t y2 = (int64_t)y + (int64_t)surf->height;

    if (x1 < 0) x1 = 0;
    if (y1 < 0) y1 = 0;
    if (x2 > (int64_t)p->width) x2 = (int64_t)p->width;
    if (y2 > (int64_t)p->height) y2 = (int64_t)p->height;

    if (x2 > x1 && y2 > y1) {
        gui_platform_mark_dirty_rect(p, (uint32_t)x1, (uint32_t)y1,
                                     (uint32_t)(x2 - x1), (uint32_t)(y2 - y1));
    }
}

/* ── Surface ─────────────────────────────────────────────────────── */

gui_surface_t *gui_surface_create(gui_platform_t *platform,
                                  uint32_t width, uint32_t height,
                                  gui_pixel_format_t format)
{
    if (!platform || !valid_surface_format(format) ||
        width == 0u || height == 0u ||
        width > GUI_SURFACE_MAX_DIM || height > GUI_SURFACE_MAX_DIM) {
        errno = EINVAL;
        return NULL;
    }

    uint64_t pixels_count = (uint64_t)width * (uint64_t)height;
    if (pixels_count > UINT64_MAX / 4ULL) {
        errno = EOVERFLOW;
        return NULL;
    }
    uint64_t bytes = pixels_count * 4ULL;
    if (bytes > GUI_SURFACE_BUDGET_BYTES ||
        platform->res_surface_bytes > GUI_SURFACE_BUDGET_BYTES - bytes) {
        errno = ENOMEM;
        return NULL;
    }

    gui_surface_t *surf = (gui_surface_t *)calloc(1u, sizeof(gui_surface_t));
    if (!surf) {
        errno = ENOMEM;
        return NULL;
    }

    uint32_t *pix = NULL;
    bool from_pool = false;
    size_t mmap_sz = 0u;

    if (bytes <= GUI_SURFACE_POOL_THRESHOLD && platform->pool) {
        pix = (uint32_t *)gui_pool_alloc(platform->pool, (size_t)bytes);
        if (pix) {
            memset(pix, 0, (size_t)bytes);
            from_pool = true;
        }
    }

    if (!pix) {
        mmap_sz = align_page((size_t)bytes);
        if (mmap_sz == 0u) {
            free(surf);
            errno = EOVERFLOW;
            return NULL;
        }
        void *mem = mmap(NULL, mmap_sz, PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (mem == MAP_FAILED) {
            int saved = errno ? errno : ENOMEM;
            free(surf);
            errno = saved;
            return NULL;
        }
        memset(mem, 0, (size_t)bytes);
        pix = (uint32_t *)mem;
        from_pool = false;
    }

    surf->platform = platform;
    surf->refcount = 1u;
    surf->width = width;
    surf->height = height;
    surf->stride_px = width;
    surf->format = format;
    surf->bytes = bytes;
    surf->mmap_size = mmap_sz;
    surf->backed_by_pool = from_pool;
    surf->pixels = pix;

    /* 挂入平台表面双向链表头部 */
    surf->prev = NULL;
    surf->next = platform->surface_head;
    if (platform->surface_head) {
        platform->surface_head->prev = surf;
    }
    platform->surface_head = surf;

    platform->res_live_surfaces++;
    platform->res_surface_bytes += bytes;
    if (from_pool) {
        platform->res_surface_pool_bytes += bytes;
    } else {
        platform->res_surface_mmap_bytes += bytes;
    }
    if (platform->res_surface_bytes > platform->res_surface_max_bytes) {
        platform->res_surface_max_bytes = platform->res_surface_bytes;
    }

    return surf;
}

gui_surface_t *gui_surface_ref(gui_surface_t *surface)
{
    if (!surface) {
        errno = EINVAL;
        return NULL;
    }
    if (surface->refcount == UINT32_MAX) {
        errno = EOVERFLOW;
        return NULL;
    }
    surface->refcount++;
    return surface;
}

void gui_surface_unref(gui_surface_t *surface)
{
    if (!surface) {
        return;
    }
    if (surface->refcount > 1u) {
        surface->refcount--;
        return;
    }

    gui_platform_t *p = surface->platform;
    if (p) {
        if (surface->prev) {
            surface->prev->next = surface->next;
        } else {
            p->surface_head = surface->next;
        }
        if (surface->next) {
            surface->next->prev = surface->prev;
        }
        if (p->res_live_surfaces > 0u) {
            p->res_live_surfaces--;
        }
        if (p->res_surface_bytes >= surface->bytes) {
            p->res_surface_bytes -= surface->bytes;
        } else {
            p->res_surface_bytes = 0ULL;
        }
        if (surface->backed_by_pool) {
            if (p->res_surface_pool_bytes >= surface->bytes) {
                p->res_surface_pool_bytes -= surface->bytes;
            } else {
                p->res_surface_pool_bytes = 0ULL;
            }
        } else {
            if (p->res_surface_mmap_bytes >= surface->bytes) {
                p->res_surface_mmap_bytes -= surface->bytes;
            } else {
                p->res_surface_mmap_bytes = 0ULL;
            }
        }
    }

    if (surface->pixels) {
        if (surface->backed_by_pool) {
            if (p && p->pool) {
                gui_pool_free(p->pool, surface->pixels);
            }
        } else if (surface->mmap_size > 0u) {
            munmap(surface->pixels, surface->mmap_size);
        }
        surface->pixels = NULL;
    }

    free(surface);
}

uint32_t gui_surface_refcount(const gui_surface_t *surface)
{
    return surface ? surface->refcount : 0u;
}

uint32_t gui_surface_get_width(const gui_surface_t *surface)
{
    return surface ? surface->width : 0u;
}

uint32_t gui_surface_get_height(const gui_surface_t *surface)
{
    return surface ? surface->height : 0u;
}

uint32_t gui_surface_get_stride_px(const gui_surface_t *surface)
{
    return surface ? surface->stride_px : 0u;
}

gui_pixel_format_t gui_surface_get_format(const gui_surface_t *surface)
{
    return surface ? surface->format : GUI_PIXEL_FORMAT_UNKNOWN;
}

uint32_t *gui_surface_pixels(gui_surface_t *surface)
{
    return surface ? surface->pixels : NULL;
}

/* ── Layer ───────────────────────────────────────────────────────── */

gui_layer_t *gui_layer_create(gui_platform_t *platform,
                              int32_t x, int32_t y, int32_t z_order)
{
    if (!platform) {
        errno = EINVAL;
        return NULL;
    }
    if (platform->res_attached_layers >= GUI_LAYER_MAX) {
        errno = ENOSPC;
        return NULL;
    }

    gui_layer_t *layer = (gui_layer_t *)calloc(1u, sizeof(gui_layer_t));
    if (!layer) {
        errno = ENOMEM;
        return NULL;
    }

    layer->platform = platform;
    layer->refcount = 1u;
    layer->attached = true;
    layer->visible = true;
    layer->opacity = 255u;
    layer->x = x;
    layer->y = y;
    layer->z_order = z_order;
    layer->create_seq = ++platform->layer_next_seq;
    layer->surface = NULL;

    layer->prev = NULL;
    layer->next = platform->layer_head;
    if (platform->layer_head) {
        platform->layer_head->prev = layer;
    }
    platform->layer_head = layer;

    platform->res_live_layers++;
    platform->res_attached_layers++;
    return layer;
}

gui_layer_t *gui_layer_ref(gui_layer_t *layer)
{
    if (!layer) {
        errno = EINVAL;
        return NULL;
    }
    if (layer->refcount == UINT32_MAX) {
        errno = EOVERFLOW;
        return NULL;
    }
    layer->refcount++;
    return layer;
}

static void layer_unlink_from_platform(gui_layer_t *layer)
{
    gui_platform_t *p = layer->platform;
    if (!p || !layer->attached) {
        return;
    }
    if (layer->visible && layer->surface) {
        mark_layer_dirty(p, layer->x, layer->y, layer->surface);
    }
    if (layer->prev) {
        layer->prev->next = layer->next;
    } else {
        p->layer_head = layer->next;
    }
    if (layer->next) {
        layer->next->prev = layer->prev;
    }
    layer->prev = NULL;
    layer->next = NULL;
    layer->attached = false;
    if (p->res_attached_layers > 0u) {
        p->res_attached_layers--;
    }
}

void gui_layer_unref(gui_layer_t *layer)
{
    if (!layer) {
        return;
    }
    if (layer->refcount > 1u) {
        layer->refcount--;
        return;
    }

    gui_platform_t *p = layer->platform;
    if (p) {
        if (layer->attached) {
            layer_unlink_from_platform(layer);
        }
        if (p->res_live_layers > 0u) {
            p->res_live_layers--;
        }
    }

    if (layer->surface) {
        gui_surface_unref(layer->surface);
        layer->surface = NULL;
    }

    free(layer);
}

uint32_t gui_layer_refcount(const gui_layer_t *layer)
{
    return layer ? layer->refcount : 0u;
}

int gui_layer_set_surface(gui_layer_t *layer, gui_surface_t *surface)
{
    if (!layer) {
        errno = EINVAL;
        return -1;
    }
    if (!layer->platform || !layer->attached) {
        errno = ESTALE;
        return -1;
    }
    if (surface == layer->surface) {
        return 0;
    }
    if (surface) {
        if (!gui_surface_ref(surface)) {
            return -1;
        }
    }

    gui_surface_t *old = layer->surface;
    if (layer->visible && old) {
        mark_layer_dirty(layer->platform, layer->x, layer->y, old);
    }
    layer->surface = surface;
    if (layer->visible && surface) {
        mark_layer_dirty(layer->platform, layer->x, layer->y, surface);
    }
    if (old) {
        gui_surface_unref(old);
    }
    return 0;
}

gui_surface_t *gui_layer_get_surface(const gui_layer_t *layer)
{
    return layer ? layer->surface : NULL;
}

int gui_layer_set_pos(gui_layer_t *layer, int32_t x, int32_t y)
{
    if (!layer) {
        errno = EINVAL;
        return -1;
    }
    if (!layer->platform || !layer->attached) {
        errno = ESTALE;
        return -1;
    }
    if (layer->x == x && layer->y == y) {
        return 0;
    }
    if (layer->visible && layer->surface) {
        mark_layer_dirty(layer->platform, layer->x, layer->y, layer->surface);
    }
    layer->x = x;
    layer->y = y;
    if (layer->visible && layer->surface) {
        mark_layer_dirty(layer->platform, layer->x, layer->y, layer->surface);
    }
    return 0;
}

int gui_layer_set_z_order(gui_layer_t *layer, int32_t z_order)
{
    if (!layer) {
        errno = EINVAL;
        return -1;
    }
    if (!layer->platform || !layer->attached) {
        errno = ESTALE;
        return -1;
    }
    if (layer->z_order == z_order) {
        return 0;
    }
    layer->z_order = z_order;
    if (layer->visible && layer->surface) {
        mark_layer_dirty(layer->platform, layer->x, layer->y, layer->surface);
    }
    return 0;
}

int gui_layer_set_opacity(gui_layer_t *layer, uint8_t opacity)
{
    if (!layer) {
        errno = EINVAL;
        return -1;
    }
    if (!layer->platform || !layer->attached) {
        errno = ESTALE;
        return -1;
    }
    if (layer->opacity == opacity) {
        return 0;
    }
    layer->opacity = opacity;
    if (layer->visible && layer->surface) {
        mark_layer_dirty(layer->platform, layer->x, layer->y, layer->surface);
    }
    return 0;
}

int gui_layer_set_visible(gui_layer_t *layer, bool visible)
{
    if (!layer) {
        errno = EINVAL;
        return -1;
    }
    if (!layer->platform || !layer->attached) {
        errno = ESTALE;
        return -1;
    }
    if (layer->visible == visible) {
        return 0;
    }
    layer->visible = visible;
    if (layer->surface) {
        mark_layer_dirty(layer->platform, layer->x, layer->y, layer->surface);
    }
    return 0;
}

int gui_layer_detach(gui_layer_t *layer)
{
    if (!layer) {
        errno = EINVAL;
        return -1;
    }
    if (!layer->platform || !layer->attached) {
        errno = ESTALE;
        return -1;
    }
    layer_unlink_from_platform(layer);
    return 0;
}

/* ── 平台资源统计与销毁解绑 ───────────────────────────────────────── */

int gui_platform_get_resource_stats(const gui_platform_t *platform,
                                    gui_resource_stats_t *out)
{
    if (!out) {
        errno = EINVAL;
        return -1;
    }
    memset(out, 0, sizeof(*out));
    if (!platform) {
        errno = EINVAL;
        return -1;
    }
    out->live_surfaces = platform->res_live_surfaces;
    out->live_layers = platform->res_live_layers;
    out->attached_layers = platform->res_attached_layers;
    out->surface_bytes = platform->res_surface_bytes;
    out->surface_max_bytes = platform->res_surface_max_bytes;
    out->surface_budget_bytes = GUI_SURFACE_BUDGET_BYTES;
    out->surface_mmap_bytes = platform->res_surface_mmap_bytes;
    out->surface_pool_bytes = platform->res_surface_pool_bytes;
    return 0;
}

void gui_resource_detach_all(gui_platform_t *platform)
{
    if (!platform) {
        return;
    }

    /* 1. 解绑所有仍附着在平台上的图层（不销毁调用方持有的引用） */
    gui_layer_t *layer = platform->layer_head;
    while (layer) {
        gui_layer_t *next = layer->next;
        layer->prev = NULL;
        layer->next = NULL;
        layer->attached = false;
        layer->platform = NULL;
        layer = next;
    }
    platform->layer_head = NULL;
    platform->res_attached_layers = 0u;
    platform->res_live_layers = 0u;

    /* 2. 遍历仍存活的表面：pool-backed 固定迁出至独立匿名 mmap，绝不留悬空指针 */
    gui_surface_t *surf = platform->surface_head;
    while (surf) {
        gui_surface_t *next = surf->next;
        surf->prev = NULL;
        surf->next = NULL;

        if (surf->backed_by_pool && surf->pixels) {
            size_t mmap_sz = align_page((size_t)surf->bytes);
            void *migrated = MAP_FAILED;
            if (mmap_sz > 0u) {
                migrated = mmap(NULL, mmap_sz, PROT_READ | PROT_WRITE,
                                MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            }
            if (migrated != MAP_FAILED) {
                memcpy(migrated, surf->pixels, (size_t)surf->bytes);
                if (platform->pool) {
                    gui_pool_free(platform->pool, surf->pixels);
                }
                surf->pixels = (uint32_t *)migrated;
                surf->mmap_size = mmap_sz;
                surf->backed_by_pool = false;
            } else {
                /* 迁出失败：归还原池块并完整清零，防止池销毁后悬空访问 */
                if (platform->pool) {
                    gui_pool_free(platform->pool, surf->pixels);
                }
                surf->pixels = NULL;
                surf->width = 0u;
                surf->height = 0u;
                surf->stride_px = 0u;
                surf->bytes = 0ULL;
                surf->mmap_size = 0u;
                surf->backed_by_pool = false;
            }
        }
        surf->platform = NULL;
        surf = next;
    }
    platform->surface_head = NULL;
    platform->res_live_surfaces = 0u;
    platform->res_surface_bytes = 0ULL;
    platform->res_surface_mmap_bytes = 0ULL;
    platform->res_surface_pool_bytes = 0ULL;
}

/* ── 图层合成（纯整数混合） ──────────────────────────────────────── */

static inline uint32_t blend_pixel(uint32_t dst, uint32_t src_rgb, uint32_t alpha)
{
    if (alpha >= 255u) {
        return 0xFF000000u | (src_rgb & 0x00FFFFFFu);
    }
    if (alpha == 0u) {
        return dst;
    }
    uint32_t inv = 255u - alpha;
    uint32_t sr = (src_rgb >> 16) & 0xFFu;
    uint32_t sg = (src_rgb >> 8) & 0xFFu;
    uint32_t sb = src_rgb & 0xFFu;
    uint32_t dr = (dst >> 16) & 0xFFu;
    uint32_t dg = (dst >> 8) & 0xFFu;
    uint32_t db = dst & 0xFFu;

    uint32_t r = (sr * alpha + dr * inv + 127u) / 255u;
    uint32_t g = (sg * alpha + dg * inv + 127u) / 255u;
    uint32_t b = (sb * alpha + db * inv + 127u) / 255u;
    return 0xFF000000u | (r << 16) | (g << 8) | b;
}

static void composite_one_layer(const gui_raster_target_t *dst, const gui_layer_t *layer)
{
    const gui_surface_t *surf = layer->surface;
    if (!dst || !dst->pixels || !surf || !surf->pixels ||
        surf->width == 0u || surf->height == 0u) {
        return;
    }

    int32_t x1 = layer->x;
    int32_t y1 = layer->y;
    int32_t x2 = layer->x + (int32_t)surf->width;
    int32_t y2 = layer->y + (int32_t)surf->height;

    if (x1 < dst->clip.x1) x1 = dst->clip.x1;
    if (y1 < dst->clip.y1) y1 = dst->clip.y1;
    if (x2 > dst->clip.x2) x2 = dst->clip.x2;
    if (y2 > dst->clip.y2) y2 = dst->clip.y2;

    if (x1 >= x2 || y1 >= y2) {
        return;
    }

    bool has_src_alpha = (surf->format == GUI_PIXEL_FORMAT_ARGB8888);
    uint32_t layer_alpha = layer->opacity;

    for (int32_t gy = y1; gy < y2; gy++) {
        int32_t dy = gy - dst->origin_y;
        if (dy < 0 || dy >= dst->height) {
            continue;
        }
        int32_t sy = gy - layer->y;
        uint32_t *drow = dst->pixels + (size_t)dy * (size_t)dst->stride_px;
        const uint32_t *srow = surf->pixels + (size_t)sy * (size_t)surf->stride_px;

        for (int32_t gx = x1; gx < x2; gx++) {
            int32_t dx = gx - dst->origin_x;
            if (dx < 0 || dx >= dst->width) {
                continue;
            }
            int32_t sx = gx - layer->x;
            uint32_t sp = srow[sx];
            uint32_t eff_alpha;
            if (has_src_alpha) {
                uint32_t sa = (sp >> 24) & 0xFFu;
                eff_alpha = (sa * layer_alpha + 127u) / 255u;
            } else {
                eff_alpha = layer_alpha;
            }
            if (eff_alpha > 0u) {
                drow[dx] = blend_pixel(drow[dx], sp, eff_alpha);
            }
        }
    }
}

void gui_layer_composite_pass(const gui_platform_t *platform,
                              const gui_raster_target_t *dst,
                              bool above_widgets)
{
    if (!platform || !dst || !platform->layer_head) {
        return;
    }

    const gui_layer_t *list[GUI_LAYER_MAX];
    uint32_t n = 0u;

    for (const gui_layer_t *l = platform->layer_head; l && n < GUI_LAYER_MAX; l = l->next) {
        if (!l->attached || !l->visible || !l->surface || !l->surface->pixels || l->opacity == 0u) {
            continue;
        }
        bool is_above = (l->z_order >= 0);
        if (is_above != above_widgets) {
            continue;
        }
        list[n++] = l;
    }

    if (n == 0u) {
        return;
    }

    /* 按 (z_order, create_seq) 升序插入排序 */
    for (uint32_t i = 1u; i < n; i++) {
        const gui_layer_t *key = list[i];
        uint32_t j = i;
        while (j > 0u) {
            const gui_layer_t *prev = list[j - 1u];
            bool prev_greater = (prev->z_order > key->z_order) ||
                (prev->z_order == key->z_order && prev->create_seq > key->create_seq);
            if (!prev_greater) {
                break;
            }
            list[j] = prev;
            j--;
        }
        list[j] = key;
    }

    for (uint32_t i = 0u; i < n; i++) {
        composite_one_layer(dst, list[i]);
    }
}
