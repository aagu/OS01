#ifndef _GUI_FONT_PRIVATE_H
#define _GUI_FONT_PRIVATE_H

/*
 * gui_font_private.h — GUI-4 字体与图标内部契约（不进入 sysroot）
 *
 * 包含：
 *   1. .gfont v1 二进制格式结构（32 B 头 + 16 B 升序索引条目）与小端解包；
 *   2. 内嵌 5 档 ASCII A8 位图字体表结构；
 *   3. 外部 .gfont 按需加载（lseek + read + 定容 LRU 缓存）与引用计数；
 *   4. UTF-8 解码、字形回退查找与文本排版测量；
 *   5. 内嵌 16x16 A8 图标表。
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <gui/gui_resource.h>
#include <gui/gui_theme.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ── .gfont v1 二进制格式 ─────────────────────────────────────────── */

#define GFONT_MAGIC_0 'G'
#define GFONT_MAGIC_1 'F'
#define GFONT_MAGIC_2 'N'
#define GFONT_MAGIC_3 'T'
#define GFONT_VERSION 1u
#define GFONT_FLAG_A8 (1u << 0)

#define GFONT_MAX_PIXEL_HEIGHT 96u
#define GFONT_MAX_GLYPH_DIM    128u
#define GFONT_MAX_GLYPH_COUNT  65536u
#define GFONT_MIN_CACHE_BYTES  4096u

typedef struct {
    uint8_t  magic[4];      /* "GFNT" */
    uint16_t version;       /* 1 */
    uint16_t flags;         /* bit0 = 1 表示 A8 抗锯齿位图 */
    uint16_t pixel_height;  /* 名义字号（1..96） */
    int16_t  ascender;      /* 基线以上高度（正值） */
    int16_t  descender;     /* 基线以下深度（负值或 0） */
    uint16_t line_height;   /* 行距（px） */
    uint32_t glyph_count;   /* 字形总数（1..65536） */
    uint32_t index_offset;  /* 索引表文件偏移（>= 32，4 字节对齐） */
    uint32_t bitmap_offset; /* 位图数据区文件偏移 */
    uint32_t reserved;      /* 必须为 0 */
} gfont_header_t;

typedef struct {
    uint32_t codepoint;     /* Unicode 码点，严格升序 */
    uint32_t data_offset;   /* 相对 header.bitmap_offset 的字节偏移 */
    uint16_t width;         /* 位图宽（px，<= 128） */
    uint16_t height;        /* 位图高（px，<= 128） */
    int8_t   bearing_x;     /* 相对笔位 X 偏移 */
    int8_t   bearing_y;     /* 相对基线 Y 偏移（向上为正） */
    uint8_t  advance;       /* 水平步进（px） */
    uint8_t  reserved;      /* 必须为 0 */
} gfont_entry_t;

#ifndef __cplusplus
_Static_assert(sizeof(gfont_header_t) == 32, "gfont_header_t must be 32 bytes");
_Static_assert(sizeof(gfont_entry_t) == 16, "gfont_entry_t must be 16 bytes");
#endif

static inline uint16_t gui_rd_u16_le(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline int16_t gui_rd_i16_le(const uint8_t *p)
{
    return (int16_t)gui_rd_u16_le(p);
}

static inline uint32_t gui_rd_u32_le(const uint8_t *p)
{
    return (uint32_t)p[0]
         | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16)
         | ((uint32_t)p[3] << 24);
}

/* ── 内嵌 ASCII A8 位图字体 ───────────────────────────────────────── */

#define GUI_BUILTIN_ASCII_FIRST 0x20u
#define GUI_BUILTIN_ASCII_LAST  0x7Eu
#define GUI_BUILTIN_ASCII_COUNT (GUI_BUILTIN_ASCII_LAST - GUI_BUILTIN_ASCII_FIRST + 1u)
#define GUI_THEME_FONT_ROLE_COUNT 5u

typedef struct {
    uint32_t data_offset;
    uint8_t  width;
    uint8_t  height;
    int8_t   bearing_x;
    int8_t   bearing_y;
    uint8_t  advance;
} gui_builtin_glyph_t;

typedef struct {
    uint16_t pixel_height;
    int16_t  ascender;
    int16_t  descender;
    uint16_t line_height;
    const gui_builtin_glyph_t *glyphs; /* GUI_BUILTIN_ASCII_COUNT 项 */
    const uint8_t *bitmap_data;
} gui_builtin_font_t;

extern const gui_builtin_font_t g_gui_builtin_fonts[GUI_THEME_FONT_ROLE_COUNT];
extern const gui_builtin_font_t g_gui_builtin_fonts_scaled[4][GUI_THEME_FONT_ROLE_COUNT];

/* ── 统一字形视图（供光栅化与排版使用） ───────────────────────────── */

typedef struct {
    const uint8_t *bitmap; /* A8 数据；NULL 表示空白字形或 tofu 占位符 */
    uint16_t width;
    uint16_t height;
    int16_t  bearing_x;
    int16_t  bearing_y;
    uint16_t advance;
    bool     is_tofu;      /* true：缺失字形，渲染空心方框占位符 */
} gui_glyph_view_t;

/* ── 内部字体接口（font.c 实现） ─────────────────────────────────── */

const gui_builtin_font_t *gui_font_get_builtin(gui_theme_font_t role);
const gui_builtin_font_t *gui_font_get_builtin_scaled(gui_theme_font_t role,
                                                      uint32_t scale_pct);

/**
 * @brief 解码 UTF-8 字符串中的下一个码点并推进指针
 *
 * 遇到结尾 '\0' 返回 0 且不推进指针；遇到非法 UTF-8 序列消耗 1 字节并
 * 返回 U+FFFD。
 */
uint32_t gui_font_utf8_next(const char **cursor);

/**
 * @brief 查找字形：优先内嵌 ASCII，缺失时查询外部 fallback 字体，仍缺失输出 tofu
 */
void gui_font_lookup_glyph(gui_theme_font_t role, gui_font_t *fallback,
                           uint32_t codepoint, gui_glyph_view_t *out);
void gui_font_lookup_glyph_scaled(gui_theme_font_t role, uint32_t scale_pct,
                                  gui_font_t *fallback, uint32_t codepoint,
                                  gui_glyph_view_t *out);

/**
 * @brief 测量文本包围盒（像素）
 *
 * @param role      主题字号角色
 * @param fallback  可选外部回退字体（可为 NULL）
 * @param text      UTF-8 字符串（可为 NULL）
 * @param max_width >0 且 wrap==true 时按该宽度折行；否则单行
 * @param wrap      是否启用折行
 * @param out_w     输出宽度（可为 NULL）
 * @param out_h     输出高度（可为 NULL）
 */
void gui_font_measure_text(gui_theme_font_t role, gui_font_t *fallback,
                           const char *text, int32_t max_width, bool wrap,
                           int32_t *out_w, int32_t *out_h);
void gui_font_measure_text_scaled(gui_theme_font_t role, uint32_t scale_pct,
                                  gui_font_t *fallback, const char *text,
                                  int32_t max_width, bool wrap,
                                  int32_t *out_w, int32_t *out_h);

/**
 * @brief 外部字体引用计数管理（供 platform / widget 绑定与解绑使用）
 */
void gui_font_ref_inc(gui_font_t *font);
void gui_font_ref_dec(gui_font_t *font);

/* ── 内嵌 16x16 A8 图标表（icon_builtin.c 实现） ─────────────────── */

#define GUI_ICON_SIZE 16u

/**
 * @brief 取得内嵌图标的 16x16 A8 位图（GUI_ICON_NONE 或越界返回 NULL）
 */
const uint8_t *gui_icon_get_bitmap(gui_icon_id_t icon);

#ifdef __cplusplus
}
#endif

#endif /* _GUI_FONT_PRIVATE_H */
