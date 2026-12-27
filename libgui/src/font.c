/*
 * font.c — GUI-4 UTF-8 解码、.gfont 按需加载、LRU 字形缓存与文本排版测量
 *
 * 严格使用 OS01 libc 已导出 POSIX 符号（open / fstat / lseek / read / close /
 * calloc / malloc / free），不依赖 pread，不依赖浮点运算。
 */

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <gui_font_private.h>
#include <gui_cursor_icon.h>
#include <wm/wm_scale.h>
#include <gfx_font.h>

/* ── LRU 字形缓存节点 ──────────────────────────────────────────────── */

typedef struct gfont_cache_node {
    uint32_t codepoint;
    uint16_t width;
    uint16_t height;
    int8_t   bearing_x;
    int8_t   bearing_y;
    uint8_t  advance;
    uint32_t bitmap_bytes;
    uint8_t *bitmap;
    struct gfont_cache_node *prev; /* MRU 方向 */
    struct gfont_cache_node *next; /* LRU 方向 */
    struct gfont_cache_node *hash_next;
} gfont_cache_node_t;

#define GFONT_HASH_BUCKETS 256u

struct gui_font {
    int fd;
    uint16_t pixel_height;
    int16_t  ascender;
    int16_t  descender;
    uint16_t line_height;
    uint32_t glyph_count;
    uint32_t bitmap_offset;
    uint64_t file_size;
    gfont_entry_t *index; /* glyph_count 项，按 codepoint 严格升序 */

    size_t cache_limit;
    size_t cache_used;
    gfont_cache_node_t *mru_head;
    gfont_cache_node_t *lru_tail;
    gfont_cache_node_t *buckets[GFONT_HASH_BUCKETS];

    uint32_t refcount;
};

/* ── 低层精确文件读取（lseek + 循环 read，无 pread 依赖） ─────────── */

static int read_exact_at(int fd, uint64_t off, void *buf, size_t len)
{
    if (len == 0)
        return 0;
    if (off > (uint64_t)INT64_MAX) {
        errno = EINVAL;
        return -1;
    }
    if (lseek(fd, (int64_t)off, SEEK_SET) < 0)
        return -1;

    uint8_t *dst = (uint8_t *)buf;
    size_t done = 0;
    while (done < len) {
        ssize_t n = read(fd, dst + done, len - done);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        if (n == 0) {
            errno = EIO;
            return -1;
        }
        done += (size_t)n;
    }
    return 0;
}

/* ── LRU 辅助操作 ─────────────────────────────────────────────────── */

static uint32_t gfont_hash(uint32_t cp)
{
    cp ^= cp >> 16;
    cp *= 0x7FEB352Du;
    cp ^= cp >> 15;
    return cp & (GFONT_HASH_BUCKETS - 1u);
}

static void lru_unlink(struct gui_font *f, gfont_cache_node_t *node)
{
    if (node->prev)
        node->prev->next = node->next;
    else
        f->mru_head = node->next;

    if (node->next)
        node->next->prev = node->prev;
    else
        f->lru_tail = node->prev;

    node->prev = NULL;
    node->next = NULL;
}

static void lru_push_front(struct gui_font *f, gfont_cache_node_t *node)
{
    node->prev = NULL;
    node->next = f->mru_head;
    if (f->mru_head)
        f->mru_head->prev = node;
    else
        f->lru_tail = node;
    f->mru_head = node;
}

static void cache_evict_one(struct gui_font *f)
{
    gfont_cache_node_t *victim = f->lru_tail;
    if (!victim)
        return;

    lru_unlink(f, victim);

    uint32_t b = gfont_hash(victim->codepoint);
    gfont_cache_node_t **pp = &f->buckets[b];
    while (*pp) {
        if (*pp == victim) {
            *pp = victim->hash_next;
            break;
        }
        pp = &(*pp)->hash_next;
    }

    size_t cost = sizeof(gfont_cache_node_t) + (size_t)victim->bitmap_bytes;
    if (f->cache_used >= cost)
        f->cache_used -= cost;
    else
        f->cache_used = 0;

    free(victim->bitmap);
    free(victim);
}

static void cache_clear_all(struct gui_font *f)
{
    while (f->lru_tail)
        cache_evict_one(f);
}

static gfont_cache_node_t *cache_find(struct gui_font *f, uint32_t cp)
{
    uint32_t b = gfont_hash(cp);
    for (gfont_cache_node_t *n = f->buckets[b]; n; n = n->hash_next) {
        if (n->codepoint == cp) {
            if (f->mru_head != n) {
                lru_unlink(f, n);
                lru_push_front(f, n);
            }
            return n;
        }
    }
    return NULL;
}

static const gfont_entry_t *index_bsearch(const struct gui_font *f, uint32_t cp)
{
    uint32_t lo = 0;
    uint32_t hi = f->glyph_count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        uint32_t mid_cp = f->index[mid].codepoint;
        if (mid_cp == cp)
            return &f->index[mid];
        if (mid_cp < cp)
            lo = mid + 1u;
        else
            hi = mid;
    }
    return NULL;
}

static bool gfont_get_glyph(struct gui_font *f, uint32_t cp, gui_glyph_view_t *out)
{
    if (!f || !out)
        return false;

    gfont_cache_node_t *hit = cache_find(f, cp);
    if (hit) {
        out->bitmap = hit->bitmap;
        out->width = hit->width;
        out->height = hit->height;
        out->bearing_x = hit->bearing_x;
        out->bearing_y = hit->bearing_y;
        out->advance = hit->advance;
        out->is_tofu = false;
        return true;
    }

    const gfont_entry_t *e = index_bsearch(f, cp);
    if (!e)
        return false;

    uint32_t bmp_bytes = (uint32_t)e->width * (uint32_t)e->height;
    size_t cost = sizeof(gfont_cache_node_t) + (size_t)bmp_bytes;
    if (cost > f->cache_limit)
        return false;

    while (f->lru_tail && f->cache_used + cost > f->cache_limit)
        cache_evict_one(f);

    gfont_cache_node_t *node = (gfont_cache_node_t *)calloc(1, sizeof(*node));
    if (!node)
        return false;

    if (bmp_bytes > 0) {
        node->bitmap = (uint8_t *)malloc(bmp_bytes);
        if (!node->bitmap) {
            free(node);
            return false;
        }
        uint64_t off = (uint64_t)f->bitmap_offset + (uint64_t)e->data_offset;
        if (read_exact_at(f->fd, off, node->bitmap, bmp_bytes) != 0) {
            free(node->bitmap);
            free(node);
            return false;
        }
    }

    node->codepoint = e->codepoint;
    node->width = e->width;
    node->height = e->height;
    node->bearing_x = e->bearing_x;
    node->bearing_y = e->bearing_y;
    node->advance = e->advance;
    node->bitmap_bytes = bmp_bytes;

    uint32_t b = gfont_hash(cp);
    node->hash_next = f->buckets[b];
    f->buckets[b] = node;
    lru_push_front(f, node);
    f->cache_used += cost;

    out->bitmap = node->bitmap;
    out->width = node->width;
    out->height = node->height;
    out->bearing_x = node->bearing_x;
    out->bearing_y = node->bearing_y;
    out->advance = node->advance;
    out->is_tofu = false;
    return true;
}

/* ── 公共 API：gui_font_load_file / gui_font_unload ───────────────── */

gui_font_t *gui_font_load_file(const char *path, size_t cache_bytes)
{
    if (!path || path[0] == '\0') {
        errno = EINVAL;
        return NULL;
    }
    if (cache_bytes == 0)
        cache_bytes = GUI_FONT_DEFAULT_CACHE_BYTES;
    else if (cache_bytes < GFONT_MIN_CACHE_BYTES) {
        errno = EINVAL;
        return NULL;
    }

    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return NULL;

    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size < 32) {
        close(fd);
        errno = EINVAL;
        return NULL;
    }
    uint64_t file_size = (uint64_t)st.st_size;

    uint8_t raw_hdr[32];
    if (read_exact_at(fd, 0, raw_hdr, sizeof(raw_hdr)) != 0) {
        int saved = errno;
        close(fd);
        errno = saved;
        return NULL;
    }

    if (raw_hdr[0] != GFONT_MAGIC_0 || raw_hdr[1] != GFONT_MAGIC_1 ||
        raw_hdr[2] != GFONT_MAGIC_2 || raw_hdr[3] != GFONT_MAGIC_3) {
        close(fd);
        errno = EINVAL;
        return NULL;
    }

    uint16_t version       = gui_rd_u16_le(raw_hdr + 4);
    uint16_t flags         = gui_rd_u16_le(raw_hdr + 6);
    uint16_t pixel_height  = gui_rd_u16_le(raw_hdr + 8);
    int16_t  ascender      = gui_rd_i16_le(raw_hdr + 10);
    int16_t  descender     = gui_rd_i16_le(raw_hdr + 12);
    uint16_t line_height   = gui_rd_u16_le(raw_hdr + 14);
    uint32_t glyph_count   = gui_rd_u32_le(raw_hdr + 16);
    uint32_t index_offset  = gui_rd_u32_le(raw_hdr + 20);
    uint32_t bitmap_offset = gui_rd_u32_le(raw_hdr + 24);
    uint32_t reserved      = gui_rd_u32_le(raw_hdr + 28);

    if (version != GFONT_VERSION ||
        (flags & GFONT_FLAG_A8) == 0 ||
        pixel_height == 0 || pixel_height > GFONT_MAX_PIXEL_HEIGHT ||
        line_height == 0 ||
        glyph_count == 0 || glyph_count > GFONT_MAX_GLYPH_COUNT ||
        reserved != 0 ||
        index_offset < 32u || (index_offset & 3u) != 0) {
        close(fd);
        errno = EINVAL;
        return NULL;
    }

    uint64_t index_bytes = (uint64_t)glyph_count * 16u;
    uint64_t index_end = (uint64_t)index_offset + index_bytes;
    if (index_end < (uint64_t)index_offset ||
        index_end > (uint64_t)bitmap_offset ||
        (uint64_t)bitmap_offset > file_size) {
        close(fd);
        errno = EINVAL;
        return NULL;
    }

    uint8_t *raw_idx = (uint8_t *)malloc((size_t)index_bytes);
    if (!raw_idx) {
        close(fd);
        errno = ENOMEM;
        return NULL;
    }
    if (read_exact_at(fd, index_offset, raw_idx, (size_t)index_bytes) != 0) {
        int saved = errno;
        free(raw_idx);
        close(fd);
        errno = saved;
        return NULL;
    }

    gfont_entry_t *index = (gfont_entry_t *)malloc((size_t)glyph_count * sizeof(*index));
    if (!index) {
        free(raw_idx);
        close(fd);
        errno = ENOMEM;
        return NULL;
    }

    for (uint32_t i = 0; i < glyph_count; i++) {
        const uint8_t *p = raw_idx + (size_t)i * 16u;
        gfont_entry_t *e = &index[i];
        e->codepoint   = gui_rd_u32_le(p + 0);
        e->data_offset = gui_rd_u32_le(p + 4);
        e->width       = gui_rd_u16_le(p + 8);
        e->height      = gui_rd_u16_le(p + 10);
        e->bearing_x   = (int8_t)p[12];
        e->bearing_y   = (int8_t)p[13];
        e->advance     = p[14];
        e->reserved    = p[15];

        if (e->reserved != 0 ||
            e->width > GFONT_MAX_GLYPH_DIM ||
            e->height > GFONT_MAX_GLYPH_DIM) {
            free(index);
            free(raw_idx);
            close(fd);
            errno = EINVAL;
            return NULL;
        }
        if (i > 0 && e->codepoint <= index[i - 1u].codepoint) {
            free(index);
            free(raw_idx);
            close(fd);
            errno = EINVAL;
            return NULL;
        }
        uint64_t bmp_len = (uint64_t)e->width * (uint64_t)e->height;
        uint64_t bmp_end = (uint64_t)bitmap_offset + (uint64_t)e->data_offset + bmp_len;
        if (bmp_end < (uint64_t)bitmap_offset || bmp_end > file_size) {
            free(index);
            free(raw_idx);
            close(fd);
            errno = EINVAL;
            return NULL;
        }
    }
    free(raw_idx);

    struct gui_font *font = (struct gui_font *)calloc(1, sizeof(*font));
    if (!font) {
        free(index);
        close(fd);
        errno = ENOMEM;
        return NULL;
    }

    font->fd = fd;
    font->pixel_height = pixel_height;
    font->ascender = ascender;
    font->descender = descender;
    font->line_height = line_height;
    font->glyph_count = glyph_count;
    font->bitmap_offset = bitmap_offset;
    font->file_size = file_size;
    font->index = index;
    font->cache_limit = cache_bytes;
    return font;
}

int gui_font_unload(gui_font_t *font)
{
    if (!font) {
        errno = EINVAL;
        return -1;
    }
    if (font->refcount > 0) {
        errno = EBUSY;
        return -1;
    }
    cache_clear_all(font);
    free(font->index);
    if (font->fd >= 0)
        close(font->fd);
    free(font);
    return 0;
}

void gui_font_ref_inc(gui_font_t *font)
{
    if (font)
        font->refcount++;
}

void gui_font_ref_dec(gui_font_t *font)
{
    if (font && font->refcount > 0)
        font->refcount--;
}

/* ── 内嵌字体访问、UTF-8 解码与字形回退链 ──────────────────────────── */

static uint16_t gui_font_role_pixel_height(gui_theme_font_t role, uint32_t scale_pct)
{
    static const uint16_t k_role_px[GUI_THEME_FONT_ROLE_COUNT] = {
        24u, 20u, 16u, 14u, 12u
    };
    unsigned idx = (unsigned)role;
    if (idx >= GUI_THEME_FONT_ROLE_COUNT)
        idx = (unsigned)GUI_THEME_FONT_BODY;
    uint32_t sc = wm_scale_normalize(scale_pct);
    uint32_t px = ((uint32_t)k_role_px[idx] * sc + 50u) / 100u;
    if (px < 1u)
        px = 1u;
    if (px > GFX_FONT_MAX_PIXEL_HEIGHT)
        px = GFX_FONT_MAX_PIXEL_HEIGHT;
    return (uint16_t)px;
}

void gui_font_get_metrics_scaled(gui_theme_font_t role, uint32_t scale_pct,
                                 gui_font_metrics_t *out)
{
    if (!out)
        return;
    uint16_t px = gui_font_role_pixel_height(role, scale_pct);
    out->pixel_height = px;
    gfx_font_face_t *sans = gfx_font_default(GFX_FONT_FAMILY_SANS);
    gfx_font_metrics_t fm;
    if (sans && gfx_font_get_metrics(sans, px, &fm)) {
        out->ascender = fm.ascender;
        out->descender = fm.descender;
        out->line_height = fm.line_height >= px ? fm.line_height : px;
        return;
    }
    out->ascender = (int16_t)((px * 4u) / 5u);
    out->descender = (int16_t)(out->ascender - (int16_t)px);
    out->line_height = (uint16_t)((px * 5u + 3u) / 4u);
    if (out->line_height < px)
        out->line_height = px;
}

void gui_font_get_metrics(gui_theme_font_t role, gui_font_metrics_t *out)
{
    gui_font_get_metrics_scaled(role, WM_SCALE_PCT_100, out);
}

const gui_bitmap_argb8888_t *gui_cursor_icon_get(void)
{
    return &gui_cursor_icon;
}

const gui_bitmap_argb8888_t *gui_cursor_icon_get_scaled(uint32_t scale_pct)
{
    return &gui_cursor_icons_scaled[wm_scale_index(scale_pct)];
}

bool gui_builtin_ascii_glyph_scaled(gui_theme_font_t role, uint32_t scale_pct,
                                    uint32_t codepoint,
                                    gui_builtin_ascii_glyph_t *out)
{
    if (!out)
        return false;
    gui_font_metrics_t fm;
    gui_font_get_metrics_scaled(role, scale_pct, &fm);
    if (codepoint < GUI_BUILTIN_ASCII_FIRST || codepoint > GUI_BUILTIN_ASCII_LAST)
        codepoint = '?';
    gfx_font_face_t *sans = gfx_font_default(GFX_FONT_FAMILY_SANS);
    gfx_glyph_view_t gv;
    if (sans && gfx_font_get_glyph(sans, fm.pixel_height, codepoint, &gv) && !gv.is_tofu) {
        out->bitmap      = gv.bitmap;
        out->width       = gv.width;
        out->height      = gv.height;
        out->bearing_x   = gv.bearing_x;
        out->bearing_y   = gv.bearing_y;
        out->advance     = gv.advance;
        out->ascender    = fm.ascender;
        out->line_height = fm.line_height;
        return true;
    }
    uint16_t tw = (uint16_t)((fm.pixel_height * 3u) / 5u);
    if (tw < 6u)
        tw = 6u;
    uint16_t th = (uint16_t)(fm.ascender > 4 ? fm.ascender - 2 : fm.pixel_height);
    out->bitmap      = NULL;
    out->width       = tw;
    out->height      = th;
    out->bearing_x   = 1;
    out->bearing_y   = (int16_t)th;
    out->advance     = (uint16_t)(tw + 2u);
    out->ascender    = fm.ascender;
    out->line_height = fm.line_height;
    return true;
}

bool gui_builtin_ascii_glyph(gui_theme_font_t role, uint32_t codepoint,
                             gui_builtin_ascii_glyph_t *out)
{
    return gui_builtin_ascii_glyph_scaled(role, WM_SCALE_PCT_100, codepoint, out);
}

uint32_t gui_font_utf8_next(const char **cursor)
{
    if (!cursor || !*cursor)
        return 0;
    const uint8_t *s = (const uint8_t *)*cursor;
    uint8_t b0 = s[0];
    if (b0 == 0)
        return 0;

    if (b0 < 0x80u) {
        *cursor = (const char *)(s + 1);
        return b0;
    }
    if ((b0 & 0xE0u) == 0xC0u) {
        uint8_t b1 = s[1];
        if ((b1 & 0xC0u) == 0x80u) {
            uint32_t cp = ((uint32_t)(b0 & 0x1Fu) << 6) | (uint32_t)(b1 & 0x3Fu);
            if (cp >= 0x80u) {
                *cursor = (const char *)(s + 2);
                return cp;
            }
        }
        *cursor = (const char *)(s + 1);
        return 0xFFFDu;
    }
    if ((b0 & 0xF0u) == 0xE0u) {
        uint8_t b1 = s[1];
        if ((b1 & 0xC0u) == 0x80u) {
            uint8_t b2 = s[2];
            if ((b2 & 0xC0u) == 0x80u) {
                uint32_t cp = ((uint32_t)(b0 & 0x0Fu) << 12) |
                              ((uint32_t)(b1 & 0x3Fu) << 6) |
                              (uint32_t)(b2 & 0x3Fu);
                if (cp >= 0x800u && !(cp >= 0xD800u && cp <= 0xDFFFu)) {
                    *cursor = (const char *)(s + 3);
                    return cp;
                }
            }
        }
        *cursor = (const char *)(s + 1);
        return 0xFFFDu;
    }
    if ((b0 & 0xF8u) == 0xF0u) {
        uint8_t b1 = s[1];
        if ((b1 & 0xC0u) == 0x80u) {
            uint8_t b2 = s[2];
            if ((b2 & 0xC0u) == 0x80u) {
                uint8_t b3 = s[3];
                if ((b3 & 0xC0u) == 0x80u) {
                    uint32_t cp = ((uint32_t)(b0 & 0x07u) << 18) |
                                  ((uint32_t)(b1 & 0x3Fu) << 12) |
                                  ((uint32_t)(b2 & 0x3Fu) << 6) |
                                  (uint32_t)(b3 & 0x3Fu);
                    if (cp >= 0x10000u && cp <= 0x10FFFFu) {
                        *cursor = (const char *)(s + 4);
                        return cp;
                    }
                }
            }
        }
        *cursor = (const char *)(s + 1);
        return 0xFFFDu;
    }

    *cursor = (const char *)(s + 1);
    return 0xFFFDu;
}

void gui_font_lookup_glyph_scaled(gui_theme_font_t role, uint32_t scale_pct,
                                  gui_font_t *fallback, uint32_t codepoint,
                                  gui_glyph_view_t *out)
{
    gui_font_metrics_t fm;
    gui_font_get_metrics_scaled(role, scale_pct, &fm);

    gfx_font_face_t *sans = gfx_font_default(GFX_FONT_FAMILY_SANS);
    gfx_glyph_view_t gv;
    if (sans && gfx_font_has_codepoint(sans, codepoint) &&
        gfx_font_get_glyph(sans, fm.pixel_height, codepoint, &gv) && !gv.is_tofu) {
        out->bitmap = gv.bitmap;
        out->width = gv.width;
        out->height = gv.height;
        out->bearing_x = gv.bearing_x;
        out->bearing_y = gv.bearing_y;
        out->advance = gv.advance;
        out->is_tofu = false;
        return;
    }

    if (fallback && gfont_get_glyph(fallback, codepoint, out))
        return;

    gfx_font_face_t *cjk = gfx_font_default(GFX_FONT_FAMILY_CJK);
    if (cjk && gfx_font_has_codepoint(cjk, codepoint) &&
        gfx_font_get_glyph(cjk, fm.pixel_height, codepoint, &gv) && !gv.is_tofu) {
        out->bitmap = gv.bitmap;
        out->width = gv.width;
        out->height = gv.height;
        out->bearing_x = gv.bearing_x;
        out->bearing_y = gv.bearing_y;
        out->advance = gv.advance;
        out->is_tofu = false;
        return;
    }

    /* Tofu 占位符 */
    uint16_t tw = (uint16_t)((fm.pixel_height * 3u) / 5u);
    if (tw < 6u)
        tw = 6u;
    uint16_t th = (uint16_t)(fm.ascender > 4 ? fm.ascender - 2 : fm.pixel_height);
    out->bitmap = NULL;
    out->width = tw;
    out->height = th;
    out->bearing_x = 1;
    out->bearing_y = (int16_t)th;
    out->advance = (uint16_t)(tw + 2u);
    out->is_tofu = true;
}

void gui_font_lookup_glyph(gui_theme_font_t role, gui_font_t *fallback,
                           uint32_t codepoint, gui_glyph_view_t *out)
{
    gui_font_lookup_glyph_scaled(role, WM_SCALE_PCT_100, fallback, codepoint, out);
}

static int32_t phys_to_logical_ceil(int32_t phys, uint32_t scale_pct)
{
    uint32_t sc = wm_scale_normalize(scale_pct);
    if (phys <= 0 || sc == WM_SCALE_PCT_100)
        return phys;
    return (int32_t)(((uint64_t)(uint32_t)phys * 100ULL + (uint64_t)sc - 1ULL) / (uint64_t)sc);
}

void gui_font_measure_text_scaled(gui_theme_font_t role, uint32_t scale_pct,
                                  gui_font_t *fallback, const char *text,
                                  int32_t max_width, bool wrap,
                                  int32_t *out_w, int32_t *out_h)
{
    uint32_t sc = wm_scale_normalize(scale_pct);
    gui_font_metrics_t fm;
    gui_font_get_metrics_scaled(role, sc, &fm);
    int32_t lh = (int32_t)fm.line_height;

    if (!text || text[0] == '\0') {
        if (out_w) *out_w = 0;
        if (out_h) *out_h = phys_to_logical_ceil(lh, sc);
        return;
    }

    int32_t phys_max_w = (max_width > 0) ? wm_scale_to_phys_i32(max_width, sc) : 0;
    int32_t cur_w = 0;
    int32_t best_w = 0;
    int32_t lines = 1;
    const char *p = text;
    while (*p != '\0') {
        uint32_t cp = gui_font_utf8_next(&p);
        if (cp == '\r')
            continue;
        if (cp == '\n') {
            if (cur_w > best_w)
                best_w = cur_w;
            cur_w = 0;
            lines++;
            continue;
        }
        gui_glyph_view_t g;
        gui_font_lookup_glyph_scaled(role, sc, fallback, cp, &g);
        int32_t adv = (int32_t)g.advance;
        if (wrap && phys_max_w > 0 && cur_w > 0 && cur_w + adv > phys_max_w) {
            if (cur_w > best_w)
                best_w = cur_w;
            cur_w = adv;
            lines++;
        } else {
            cur_w += adv;
        }
    }
    if (cur_w > best_w)
        best_w = cur_w;

    if (out_w) *out_w = phys_to_logical_ceil(best_w, sc);
    if (out_h) *out_h = phys_to_logical_ceil(lines * lh, sc);
}

void gui_font_measure_text(gui_theme_font_t role, gui_font_t *fallback,
                           const char *text, int32_t max_width, bool wrap,
                           int32_t *out_w, int32_t *out_h)
{
    gui_font_measure_text_scaled(role, WM_SCALE_PCT_100, fallback, text,
                                 max_width, wrap, out_w, out_h);
}
