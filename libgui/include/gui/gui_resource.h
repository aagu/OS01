#ifndef _GUI_RESOURCE_H
#define _GUI_RESOURCE_H

/*
 * gui_resource.h — 字体与图标资源公共接口（GUI-4）
 *
 * 本头定义外部 .gfont A8 位图字体的按需加载接口与内嵌 16x16 A8 图标枚举。
 * 内嵌 5 档 ASCII A8 字体随库内置，无需文件系统即可工作；中文等大字符集
 * 可打包为 .gfont 文件，通过 gui_font_load_file() + gui_font_set_fallback()
 * 按需加载并缓存。
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <gfx_cursor_icon.h>
#include <gui/gui_platform.h>
#include <gui/gui_theme.h>
#include <gui/gui_widget.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 不透明外部字体句柄（由 .gfont 文件按需加载） */
typedef struct gui_font gui_font_t;

/* 默认按需字形缓存容量：128 KiB */
#define GUI_FONT_DEFAULT_CACHE_BYTES (128u * 1024u)

/**
 * @brief 从文件系统打开 .gfont 位图字体文件并建立 LRU 字形缓存
 *
 * 仅将文件头与紧凑字形索引表常驻内存，A8 字形位图在首次绘制该码点时
 * 通过 lseek() + read() 按需读入缓存。
 *
 * @param path        .gfont 文件路径（不可为 NULL）
 * @param cache_bytes 字形位图 LRU 缓存上限字节数（0 使用默认 128 KiB，最小 4 KiB）
 * @return 成功返回字体句柄；失败返回 NULL 并设置 errno（EINVAL/ENOENT/ENOMEM/EIO）
 */
gui_font_t *gui_font_load_file(const char *path, size_t cache_bytes);

/**
 * @brief 卸载外部字体并释放索引表、缓存与文件描述符
 *
 * 调用方必须先通过 gui_font_set_fallback(..., NULL) 或销毁平台解除绑定。
 * font == NULL 返回 -1（errno = EINVAL）。
 * 若该字体仍被任何存活平台引用，返回 -1（errno = EBUSY）且不释放。
 *
 * @param font 外部字体句柄
 * @return 0 成功；-1 失败（errno：EINVAL / EBUSY）
 */
int gui_font_unload(gui_font_t *font);

/**
 * @brief 为指定主题字号角色绑定（或清除）外部回退字体（如中文字体）
 *
 * 当内嵌 ASCII 字体中不存在目标码点时，渲染器自动查询该角色的回退字体。
 * font == NULL 表示清除该角色的回退字体。
 * 同一 gui_font_t 可绑定至多个 (platform, role) 槽位，每个槽位独立持有
 * 1 次引用计数；对同一 (platform, role) 重复绑定同一 font 为幂等操作。
 * 平台销毁时自动解除对所有已绑定外部字体的引用，但不自动卸载外部字体。
 *
 * @param platform 平台上下文句柄
 * @param role     主题字号角色
 * @param font     外部字体句柄（NULL 表示清除）
 * @return 0 成功；-1 失败（errno：EINVAL）
 */
int gui_font_set_fallback(gui_platform_t *platform, gui_theme_font_t role,
                          gui_font_t *font);

/**
 * @brief 内嵌 16x16 A8 图标枚举
 */
typedef enum {
    GUI_ICON_NONE = 0,
    GUI_ICON_FOLDER,
    GUI_ICON_TERMINAL,
    GUI_ICON_SYSTEM,
    GUI_ICON_SETTINGS,
    GUI_ICON_BACK,
    GUI_ICON_CLOSE,
    GUI_ICON_CHECK,
    GUI_ICON_COUNT /* 非法哨兵 */
} gui_icon_id_t;

/**
 * @brief ARGB8888 位图资产（straight alpha 0xAARRGGBB，行优先）
 *
 * Delegates to libgfx's shared cursor bitmap type so the cursor resource has
 * one definition across the legacy libgui facade and the active libgfx API.
 */
typedef gfx_bitmap_argb8888_t gui_bitmap_argb8888_t;

/**
 * @brief 获取内嵌 16x24 ARGB8888 箭头光标资产（零控件依赖）
 */
const gui_bitmap_argb8888_t *gui_cursor_icon_get(void);
const gui_bitmap_argb8888_t *gui_cursor_icon_get_scaled(uint32_t scale_pct);

/**
 * @brief 内嵌 ASCII A8 字形视图（零控件依赖）
 */
typedef struct {
    const uint8_t *bitmap;      /* A8 行优先位图；空白字形为 NULL */
    uint16_t       width;
    uint16_t       height;
    int16_t        bearing_x;
    int16_t        bearing_y;
    uint16_t       advance;
    int16_t        ascender;
    uint16_t       line_height;
} gui_builtin_ascii_glyph_t;

/**
 * @brief 查询内嵌 ASCII A8 字形（覆盖全部 0x20..0x7E，零控件依赖）
 *
 * 非可打印 ASCII 码点回退到 '?'。
 */
bool gui_builtin_ascii_glyph(gui_theme_font_t role, uint32_t codepoint,
                             gui_builtin_ascii_glyph_t *out);
bool gui_builtin_ascii_glyph_scaled(gui_theme_font_t role, uint32_t scale_pct,
                                    uint32_t codepoint,
                                    gui_builtin_ascii_glyph_t *out);

/**
 * @brief 给按钮或标签设置内嵌图标（GUI_ICON_NONE 表示清除）
 *
 * @param platform 平台上下文句柄
 * @param widget   控件句柄（BUTTON 或 LABEL）
 * @param icon     图标枚举值
 * @return 0 成功；-1 失败（errno：EINVAL 参数/枚举非法，EOPNOTSUPP 控件种类不支持）
 */
int gui_widget_set_icon(gui_platform_t *platform, gui_widget_t widget,
                        gui_icon_id_t icon);


/* ── WB-4: 显式引用计数 Surface / Layer 与平台资源预算 ──────────── */

/* 平台级表面像素预算上限：16 MiB */
#define GUI_SURFACE_BUDGET_BYTES   (16u * 1024u * 1024u)
/* 表面单边最大尺寸（与平台视口上限一致） */
#define GUI_SURFACE_MAX_DIM        4096u
/* 单平台最大并发附着图层数 */
#define GUI_LAYER_MAX              32u
/* 小于等于此阈值的表面优先从平台原生内存池分配，更大表面走独立匿名 mmap */
#define GUI_SURFACE_POOL_THRESHOLD (64u * 1024u)

typedef struct gui_surface gui_surface_t;
typedef struct gui_layer   gui_layer_t;

/* Surface（引用计数像素缓冲） */
gui_surface_t     *gui_surface_create(gui_platform_t *platform,
                                      uint32_t width, uint32_t height,
                                      gui_pixel_format_t format);
gui_surface_t     *gui_surface_ref(gui_surface_t *surface);
void               gui_surface_unref(gui_surface_t *surface);
uint32_t           gui_surface_refcount(const gui_surface_t *surface);
uint32_t           gui_surface_get_width(const gui_surface_t *surface);
uint32_t           gui_surface_get_height(const gui_surface_t *surface);
uint32_t           gui_surface_get_stride_px(const gui_surface_t *surface);
gui_pixel_format_t gui_surface_get_format(const gui_surface_t *surface);
uint32_t          *gui_surface_pixels(gui_surface_t *surface);

/* Layer（引用计数合成图层） */
gui_layer_t       *gui_layer_create(gui_platform_t *platform,
                                    int32_t x, int32_t y, int32_t z_order);
gui_layer_t       *gui_layer_ref(gui_layer_t *layer);
void               gui_layer_unref(gui_layer_t *layer);
uint32_t           gui_layer_refcount(const gui_layer_t *layer);
int                gui_layer_set_surface(gui_layer_t *layer, gui_surface_t *surface);
gui_surface_t     *gui_layer_get_surface(const gui_layer_t *layer);
int                gui_layer_set_pos(gui_layer_t *layer, int32_t x, int32_t y);
int                gui_layer_set_z_order(gui_layer_t *layer, int32_t z_order);
int                gui_layer_set_opacity(gui_layer_t *layer, uint8_t opacity);
int                gui_layer_set_visible(gui_layer_t *layer, bool visible);
int                gui_layer_detach(gui_layer_t *layer);

/* 资源生命周期与内存预算快照 */
typedef struct {
    uint32_t live_surfaces;
    uint32_t live_layers;
    uint32_t attached_layers;
    uint32_t reserved;
    uint64_t surface_bytes;          /* 当前存活表面总像素字节数（mmap + pool） */
    uint64_t surface_max_bytes;      /* 历史峰值表面字节数 */
    uint64_t surface_budget_bytes;   /* 预算上限（GUI_SURFACE_BUDGET_BYTES） */
    uint64_t surface_mmap_bytes;     /* 其中走匿名 mmap 的字节数 */
    uint64_t surface_pool_bytes;     /* 其中走原生内存池的字节数 */
} gui_resource_stats_t;

int gui_platform_get_resource_stats(const gui_platform_t *platform,
                                    gui_resource_stats_t *out);

#ifdef __cplusplus
}
#endif

#endif /* _GUI_RESOURCE_H */
