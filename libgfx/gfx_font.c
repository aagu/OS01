/*
 * libgfx/gfx_font.c — Unified TrueType/OpenType Vector Font Engine (FONT-1)
 *
 * Features:
 *   - Deterministic path resolution (absolute -> process override ->
 *     OS01_FONT_DIR -> /usr/share/fonts -> optional OS01_HOST_FONT_DIR).
 *   - Read-only MAP_PRIVATE mmap with immediate close(fd) and malloc+read
 *     fallback when mmap fails.
 *   - 256-bucket hash table + bounded LRU cache keyed by (pixel_height, cp).
 *   - Lazy default face singletons (sans.ttf / cjk.ttf / mono.ttf / icons.ttf).
 *   - Safe Tofu fallback when a codepoint or disk font file is unavailable.
 */

#include "gfx_font.h"
#include "gfx_ttf_backend.h"
#include "gfx_simd.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define GFX_FONT_BUCKETS      256u
#define GFX_FONT_PATH_MAX     512u

typedef struct gfx_glyph_entry {
    uint32_t                codepoint;
    uint16_t                pixel_height;
    uint16_t                width;
    uint16_t                height;
    int16_t                 bearing_x;
    int16_t                 bearing_y;
    uint16_t                advance;
    bool                    is_tofu;
    uint8_t                *bitmap;
    size_t                  bitmap_bytes;
    struct gfx_glyph_entry *hash_next;
    struct gfx_glyph_entry *lru_prev;
    struct gfx_glyph_entry *lru_next;
} gfx_glyph_entry_t;

struct gfx_font_face {
    uint32_t           refcount;
    uint8_t           *file_data;
    size_t             file_size;
    bool               mapped;
    gfx_ttf_backend_t *backend;

    size_t             cache_limit;
    size_t             cache_used;
    gfx_glyph_entry_t *buckets[GFX_FONT_BUCKETS];
    gfx_glyph_entry_t *lru_head; /* most recently used */
    gfx_glyph_entry_t *lru_tail; /* least recently used */
};

static char             g_search_dir[GFX_FONT_PATH_MAX];
static gfx_font_face_t *g_default_faces[GFX_FONT_FAMILY_COUNT];
static bool             g_default_attempted[GFX_FONT_FAMILY_COUNT];

static const char *const g_default_names[GFX_FONT_FAMILY_COUNT] = {
    "sans.ttf",
    "cjk.ttf",
    "mono.ttf",
    "icons.ttf",
};

static uint32_t cache_hash(uint16_t pixel_height, uint32_t codepoint)
{
    uint32_t h = codepoint * 2654435761u ^ ((uint32_t)pixel_height * 40503u);
    return (h ^ (h >> 16)) & (GFX_FONT_BUCKETS - 1u);
}

static bool join_path(const char *dir, const char *name,
                      char *out_buf, size_t out_sz)
{
    if (!dir || !dir[0] || !name || !name[0] || !out_buf || out_sz == 0u) {
        return false;
    }
    size_t dlen = strlen(dir);
    size_t nlen = strlen(name);
    bool need_slash = (dir[dlen - 1u] != '/');
    size_t total = dlen + (need_slash ? 1u : 0u) + nlen + 1u;
    if (total > out_sz) {
        return false;
    }
    memcpy(out_buf, dir, dlen);
    size_t pos = dlen;
    if (need_slash) {
        out_buf[pos++] = '/';
    }
    memcpy(out_buf + pos, name, nlen + 1u);
    return true;
}

int gfx_font_set_search_dir(const char *dir)
{
    if (!dir || !dir[0]) {
        g_search_dir[0] = '\0';
        return 0;
    }
    size_t len = strlen(dir);
    if (len >= sizeof(g_search_dir)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    memcpy(g_search_dir, dir, len + 1u);
    return 0;
}

bool gfx_font_resolve_path(const char *rel_name, char *out_buf, size_t out_sz)
{
    if (!rel_name || !rel_name[0] || !out_buf || out_sz == 0u) {
        return false;
    }
    if (rel_name[0] == '/') {
        size_t len = strlen(rel_name);
        if (len + 1u > out_sz) {
            return false;
        }
        if (access(rel_name, R_OK) == 0) {
            memcpy(out_buf, rel_name, len + 1u);
            return true;
        }
        return false;
    }

    if (g_search_dir[0] && join_path(g_search_dir, rel_name, out_buf, out_sz)) {
        if (access(out_buf, R_OK) == 0) {
            return true;
        }
    }

    const char *env_dir = getenv("OS01_FONT_DIR");
    if (env_dir && env_dir[0] && join_path(env_dir, rel_name, out_buf, out_sz)) {
        if (access(out_buf, R_OK) == 0) {
            return true;
        }
    }

    if (join_path("/usr/share/fonts", rel_name, out_buf, out_sz)) {
        if (access(out_buf, R_OK) == 0) {
            return true;
        }
    }

#ifdef OS01_HOST_FONT_DIR
    if (join_path(OS01_HOST_FONT_DIR, rel_name, out_buf, out_sz)) {
        if (access(out_buf, R_OK) == 0) {
            return true;
        }
    }
#endif

    return false;
}

static bool load_file_bytes(const char *path,
                            uint8_t **out_data,
                            size_t *out_size,
                            bool *out_mapped)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        return false;
    }

    struct stat st;
    if (fstat(fd, &st) != 0) {
        int saved = errno;
        close(fd);
        errno = saved;
        return false;
    }
    if (!S_ISREG(st.st_mode) || st.st_size < 12 ||
        (uint64_t)st.st_size > (uint64_t)GFX_FONT_MAX_FILE_BYTES) {
        close(fd);
        errno = EINVAL;
        return false;
    }

    size_t sz = (size_t)st.st_size;
    void *mapped = mmap(NULL, sz, PROT_READ, MAP_PRIVATE, fd, 0);
    if (mapped != MAP_FAILED && mapped != NULL) {
        close(fd);
        *out_data = (uint8_t *)mapped;
        *out_size = sz;
        *out_mapped = true;
        return true;
    }

    /* Fallback to malloc + read loop if mmap is unavailable. */
    uint8_t *buf = (uint8_t *)malloc(sz);
    if (!buf) {
        close(fd);
        errno = ENOMEM;
        return false;
    }
    size_t total = 0u;
    while (total < sz) {
        ssize_t n = read(fd, buf + total, sz - total);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            int saved = errno;
            free(buf);
            close(fd);
            errno = saved;
            return false;
        }
        if (n == 0) {
            free(buf);
            close(fd);
            errno = EINVAL;
            return false;
        }
        total += (size_t)n;
    }
    close(fd);
    *out_data = buf;
    *out_size = sz;
    *out_mapped = false;
    return true;
}

static void lru_unlink(gfx_font_face_t *face, gfx_glyph_entry_t *e)
{
    if (e->lru_prev) {
        e->lru_prev->lru_next = e->lru_next;
    } else {
        face->lru_head = e->lru_next;
    }
    if (e->lru_next) {
        e->lru_next->lru_prev = e->lru_prev;
    } else {
        face->lru_tail = e->lru_prev;
    }
    e->lru_prev = NULL;
    e->lru_next = NULL;
}

static void lru_push_front(gfx_font_face_t *face, gfx_glyph_entry_t *e)
{
    e->lru_prev = NULL;
    e->lru_next = face->lru_head;
    if (face->lru_head) {
        face->lru_head->lru_prev = e;
    } else {
        face->lru_tail = e;
    }
    face->lru_head = e;
}

static void hash_unlink(gfx_font_face_t *face, gfx_glyph_entry_t *e)
{
    uint32_t b = cache_hash(e->pixel_height, e->codepoint);
    gfx_glyph_entry_t **pp = &face->buckets[b];
    while (*pp) {
        if (*pp == e) {
            *pp = e->hash_next;
            e->hash_next = NULL;
            return;
        }
        pp = &(*pp)->hash_next;
    }
}

static void cache_evict_until(gfx_font_face_t *face, size_t max_bytes)
{
    while (face->lru_tail && face->cache_used > max_bytes) {
        gfx_glyph_entry_t *victim = face->lru_tail;
        lru_unlink(face, victim);
        hash_unlink(face, victim);
        size_t cost = sizeof(*victim) + victim->bitmap_bytes;
        face->cache_used = (face->cache_used >= cost) ? (face->cache_used - cost) : 0u;
        free(victim->bitmap);
        free(victim);
    }
}

static void cache_clear(gfx_font_face_t *face)
{
    gfx_glyph_entry_t *cur = face->lru_head;
    while (cur) {
        gfx_glyph_entry_t *next = cur->lru_next;
        free(cur->bitmap);
        free(cur);
        cur = next;
    }
    memset(face->buckets, 0, sizeof(face->buckets));
    face->lru_head = NULL;
    face->lru_tail = NULL;
    face->cache_used = 0u;
}

gfx_font_face_t *gfx_font_face_open(const char *path_or_name,
                                    uint32_t ttc_index,
                                    size_t cache_bytes)
{
    if (!path_or_name || !path_or_name[0]) {
        errno = EINVAL;
        return NULL;
    }

    char resolved[GFX_FONT_PATH_MAX];
    if (!gfx_font_resolve_path(path_or_name, resolved, sizeof(resolved))) {
        errno = ENOENT;
        return NULL;
    }

    uint8_t *file_data = NULL;
    size_t file_size = 0u;
    bool mapped = false;
    if (!load_file_bytes(resolved, &file_data, &file_size, &mapped)) {
        return NULL;
    }

    gfx_ttf_backend_t *backend = gfx_ttf_backend_create(file_data, file_size, ttc_index);
    if (!backend) {
        if (mapped) {
            munmap(file_data, file_size);
        } else {
            free(file_data);
        }
        errno = EINVAL;
        return NULL;
    }

    gfx_font_face_t *face = (gfx_font_face_t *)calloc(1u, sizeof(*face));
    if (!face) {
        gfx_ttf_backend_destroy(backend);
        if (mapped) {
            munmap(file_data, file_size);
        } else {
            free(file_data);
        }
        errno = ENOMEM;
        return NULL;
    }

    face->refcount = 1u;
    face->file_data = file_data;
    face->file_size = file_size;
    face->mapped = mapped;
    face->backend = backend;
    if (cache_bytes == 0u) {
        face->cache_limit = GFX_FONT_DEFAULT_CACHE_BYTES;
    } else if (cache_bytes < GFX_FONT_MIN_CACHE_BYTES) {
        face->cache_limit = GFX_FONT_MIN_CACHE_BYTES;
    } else {
        face->cache_limit = cache_bytes;
    }
    return face;
}

void gfx_font_face_ref(gfx_font_face_t *face)
{
    if (face) {
        face->refcount++;
    }
}

int gfx_font_face_unref(gfx_font_face_t *face)
{
    if (!face) {
        errno = EINVAL;
        return -1;
    }
    if (face->refcount > 1u) {
        face->refcount--;
        return 0;
    }
    cache_clear(face);
    gfx_ttf_backend_destroy(face->backend);
    if (face->file_data) {
        if (face->mapped) {
            munmap(face->file_data, face->file_size);
        } else {
            free(face->file_data);
        }
    }
    free(face);
    return 0;
}

uint32_t gfx_font_face_refcount(const gfx_font_face_t *face)
{
    return face ? face->refcount : 0u;
}

uint32_t gfx_font_face_glyph_count(const gfx_font_face_t *face)
{
    if (!face || !face->backend) {
        return 0u;
    }
    return gfx_ttf_backend_num_glyphs(face->backend);
}

static uint16_t clamp_pixel_height(uint16_t pixel_height)
{
    if (pixel_height < 1u) {
        return 1u;
    }
    if (pixel_height > GFX_FONT_MAX_PIXEL_HEIGHT) {
        return GFX_FONT_MAX_PIXEL_HEIGHT;
    }
    return pixel_height;
}

bool gfx_font_get_metrics(gfx_font_face_t *face, uint16_t pixel_height,
                          gfx_font_metrics_t *out)
{
    if (!out) {
        return false;
    }
    uint16_t px = clamp_pixel_height(pixel_height);
    if (!face || !face->backend ||
        !gfx_ttf_backend_vmetrics(face->backend, px,
                                  &out->ascender, &out->descender,
                                  &out->line_gap, &out->line_height,
                                  &out->advance_mono)) {
        int16_t asc = (int16_t)((px * 4u + 2u) / 5u);
        int16_t desc = (int16_t)(asc - (int16_t)px);
        out->ascender = asc;
        out->descender = desc;
        out->line_gap = 0;
        out->line_height = px;
        out->advance_mono = 0u;
        return false;
    }
    return true;
}

int32_t gfx_font_find_glyph_index(const gfx_font_face_t *face, uint32_t codepoint)
{
    if (!face || !face->backend) {
        return 0;
    }
    return gfx_ttf_backend_find_glyph(face->backend, codepoint);
}

bool gfx_font_has_codepoint(const gfx_font_face_t *face, uint32_t codepoint)
{
    return gfx_font_find_glyph_index(face, codepoint) > 0;
}

static uint16_t tofu_advance_for(uint16_t px)
{
    uint32_t adv = (uint32_t)px * 3u / 5u;
    if (adv < 6u) {
        adv = 6u;
    }
    return (uint16_t)adv;
}

static void fill_tofu_view(uint16_t px, gfx_glyph_view_t *out)
{
    out->bitmap = NULL;
    out->width = 0u;
    out->height = 0u;
    out->bearing_x = 0;
    out->bearing_y = 0;
    out->advance = tofu_advance_for(px);
    out->is_tofu = true;
}

bool gfx_font_get_glyph(gfx_font_face_t *face, uint16_t pixel_height,
                        uint32_t codepoint, gfx_glyph_view_t *out)
{
    if (!out) {
        return false;
    }
    uint16_t px = clamp_pixel_height(pixel_height);
    if (!face || !face->backend) {
        fill_tofu_view(px, out);
        return false;
    }

    uint32_t bucket = cache_hash(px, codepoint);
    for (gfx_glyph_entry_t *e = face->buckets[bucket]; e; e = e->hash_next) {
        if (e->pixel_height == px && e->codepoint == codepoint) {
            if (face->lru_head != e) {
                lru_unlink(face, e);
                lru_push_front(face, e);
            }
            out->bitmap = e->bitmap;
            out->width = e->width;
            out->height = e->height;
            out->bearing_x = e->bearing_x;
            out->bearing_y = e->bearing_y;
            out->advance = e->advance;
            out->is_tofu = e->is_tofu;
            return !e->is_tofu;
        }
    }

    int32_t gid = gfx_ttf_backend_find_glyph(face->backend, codepoint);
    if (gid <= 0) {
        fill_tofu_view(px, out);
        return false;
    }

    uint8_t *bmp = NULL;
    uint16_t w = 0u, h = 0u, adv = 0u;
    int16_t bx = 0, by = 0;
    if (!gfx_ttf_backend_rasterize(face->backend, gid, px,
                                   &bmp, &w, &h, &bx, &by, &adv)) {
        fill_tofu_view(px, out);
        return false;
    }

    size_t bmp_bytes = (size_t)w * (size_t)h;
    size_t entry_cost = sizeof(gfx_glyph_entry_t) + bmp_bytes;
    if (entry_cost > face->cache_limit) {
        free(bmp);
        fill_tofu_view(px, out);
        return false;
    }

    gfx_glyph_entry_t *entry = (gfx_glyph_entry_t *)calloc(1u, sizeof(*entry));
    if (!entry) {
        free(bmp);
        fill_tofu_view(px, out);
        return false;
    }

    if (face->cache_limit >= entry_cost) {
        cache_evict_until(face, face->cache_limit - entry_cost);
    }

    entry->codepoint = codepoint;
    entry->pixel_height = px;
    entry->width = w;
    entry->height = h;
    entry->bearing_x = bx;
    entry->bearing_y = by;
    entry->advance = adv;
    entry->is_tofu = false;
    entry->bitmap = bmp;
    entry->bitmap_bytes = bmp_bytes;

    entry->hash_next = face->buckets[bucket];
    face->buckets[bucket] = entry;
    lru_push_front(face, entry);
    face->cache_used += entry_cost;

    out->bitmap = entry->bitmap;
    out->width = entry->width;
    out->height = entry->height;
    out->bearing_x = entry->bearing_x;
    out->bearing_y = entry->bearing_y;
    out->advance = entry->advance;
    out->is_tofu = false;
    return true;
}

gfx_font_face_t *gfx_font_default(gfx_font_family_t family)
{
    if (family < 0 || family >= GFX_FONT_FAMILY_COUNT) {
        return NULL;
    }
    if (!g_default_attempted[family]) {
        g_default_attempted[family] = true;
        g_default_faces[family] = gfx_font_face_open(g_default_names[family], 0u,
                                                     GFX_FONT_DEFAULT_CACHE_BYTES);
    }
    return g_default_faces[family];
}

void gfx_font_default_reset_for_test(void)
{
    for (int i = 0; i < GFX_FONT_FAMILY_COUNT; i++) {
        if (g_default_faces[i]) {
            gfx_font_face_unref(g_default_faces[i]);
            g_default_faces[i] = NULL;
        }
        g_default_attempted[i] = false;
    }
}

uint32_t gfx_utf8_decode(const char **cursor)
{
    if (!cursor || !*cursor) {
        return 0u;
    }
    const uint8_t *s = (const uint8_t *)(*cursor);
    uint8_t c0 = s[0];
    if (c0 == 0u) {
        return 0u;
    }
    if (c0 < 0x80u) {
        *cursor += 1;
        return (uint32_t)c0;
    }
    if ((c0 & 0xE0u) == 0xC0u) {
        uint8_t c1 = s[1];
        if ((c1 & 0xC0u) == 0x80u) {
            uint32_t cp = (((uint32_t)(c0 & 0x1Fu)) << 6) | (uint32_t)(c1 & 0x3Fu);
            if (cp >= 0x80u) {
                *cursor += 2;
                return cp;
            }
        }
        *cursor += 1;
        return 0xFFFDu;
    }
    if ((c0 & 0xF0u) == 0xE0u) {
        uint8_t c1 = s[1];
        uint8_t c2 = (c1 != 0u) ? s[2] : 0u;
        if ((c1 & 0xC0u) == 0x80u && (c2 & 0xC0u) == 0x80u) {
            uint32_t cp = (((uint32_t)(c0 & 0x0Fu)) << 12) |
                          (((uint32_t)(c1 & 0x3Fu)) << 6) |
                          (uint32_t)(c2 & 0x3Fu);
            if (cp >= 0x800u && !(cp >= 0xD800u && cp <= 0xDFFFu)) {
                *cursor += 3;
                return cp;
            }
        }
        *cursor += 1;
        return 0xFFFDu;
    }
    if ((c0 & 0xF8u) == 0xF0u) {
        uint8_t c1 = s[1];
        uint8_t c2 = (c1 != 0u) ? s[2] : 0u;
        uint8_t c3 = (c2 != 0u) ? s[3] : 0u;
        if ((c1 & 0xC0u) == 0x80u && (c2 & 0xC0u) == 0x80u &&
            (c3 & 0xC0u) == 0x80u) {
            uint32_t cp = (((uint32_t)(c0 & 0x07u)) << 18) |
                          (((uint32_t)(c1 & 0x3Fu)) << 12) |
                          (((uint32_t)(c2 & 0x3Fu)) << 6) |
                          (uint32_t)(c3 & 0x3Fu);
            if (cp >= 0x10000u && cp <= 0x10FFFFu) {
                *cursor += 4;
                return cp;
            }
        }
        *cursor += 1;
        return 0xFFFDu;
    }
    *cursor += 1;
    return 0xFFFDu;
}

static void draw_tofu_box(gfx_surface_t *s, int32_t x, int32_t y,
                          int32_t box_w, int32_t box_h, uint32_t argb)
{
    if (!s || !s->pixels || box_w < 3 || box_h < 3) {
        return;
    }
    int32_t inset = (box_h >= 24) ? 2 : 1;
    int32_t stroke = (box_h >= 24) ? 2 : 1;
    int32_t w = box_w - inset * 2;
    int32_t h = box_h - inset * 2;
    if (w < 2 || h < 2) {
        return;
    }
    gfx_m3_stroke_rrect(s, x + inset, y + inset, w, h, 1, stroke, argb);
}

static void blit_a8_glyph_surface(gfx_surface_t *s,
                                  const gfx_glyph_view_t *g,
                                  int32_t gx, int32_t gy,
                                  uint32_t argb)
{
    if (!s || !s->pixels || !g || !g->bitmap || g->width == 0u || g->height == 0u) {
        return;
    }
    uint8_t src_a = (uint8_t)((argb >> 24) & 0xFFu);
    if (src_a == 0u) {
        return;
    }
    int32_t x0 = gx;
    int32_t y0 = gy;
    int32_t x1 = gx + (int32_t)g->width;
    int32_t y1 = gy + (int32_t)g->height;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > s->width) x1 = s->width;
    if (y1 > s->height) y1 = s->height;
    if (x0 < s->clip.x) x0 = s->clip.x;
    if (y0 < s->clip.y) y0 = s->clip.y;
    if (x1 > s->clip.x + s->clip.w) x1 = s->clip.x + s->clip.w;
    if (y1 > s->clip.y + s->clip.h) y1 = s->clip.y + s->clip.h;
    if (x0 >= x1 || y0 >= y1) {
        return;
    }

    uint32_t rgb = argb & 0x00FFFFFFu;
    if (s->clip.radius_px <= 0 && src_a == 255u) {
        size_t span = (size_t)(x1 - x0);
        size_t gx0 = (size_t)(x0 - gx);
        for (int32_t py = y0; py < y1; py++) {
            uint32_t *row = &s->pixels[(size_t)py * (size_t)s->stride_px];
            const uint8_t *g_row = g->bitmap + (size_t)(py - gy) * (size_t)g->width;
            gfx_simd_draw_glyph_alpha(row + x0, g_row + gx0, span, rgb, 0xFF000000u);
        }
        return;
    }
    for (int32_t py = y0; py < y1; py++) {
        uint32_t *row = &s->pixels[(size_t)py * (size_t)s->stride_px];
        const uint8_t *g_row = g->bitmap + (size_t)(py - gy) * (size_t)g->width;
        for (int32_t px = x0; px < x1; px++) {
            uint8_t ga = g_row[px - gx];
            if (ga == 0u) {
                continue;
            }
            uint8_t a = (src_a == 255u)
                ? ga
                : (uint8_t)(((uint32_t)ga * (uint32_t)src_a + 127u) / 255u);
            if (s->clip.radius_px > 0) {
                uint8_t ca = gfx_clip_alpha_at(&s->clip, px, py);
                if (ca == 0u) {
                    continue;
                }
                if (ca < 255u) {
                    a = (uint8_t)(((uint32_t)a * (uint32_t)ca + 127u) / 255u);
                }
            }
            if (a > 0u) {
                row[px] = gfx_blend_straight_alpha(row[px], rgb, a);
            }
        }
    }
}

static gfx_font_face_t *resolve_glyph_for_cp(gfx_font_face_t *primary,
                                             gfx_font_face_t *fallback,
                                             uint16_t px,
                                             uint32_t cp,
                                             gfx_glyph_view_t *out)
{
    if (primary && gfx_font_get_glyph(primary, px, cp, out)) {
        return primary;
    }
    if (fallback && fallback != primary &&
        gfx_font_get_glyph(fallback, px, cp, out)) {
        return fallback;
    }
    fill_tofu_view(px, out);
    return NULL;
}

int32_t gfx_font_draw_text(gfx_surface_t *s,
                           gfx_font_face_t *primary,
                           gfx_font_face_t *fallback,
                           uint16_t pixel_height,
                           const char *utf8,
                           int32_t x, int32_t y,
                           uint32_t argb)
{
    if (!utf8) {
        return 0;
    }
    uint16_t px = clamp_pixel_height(pixel_height);
    gfx_font_metrics_t pm;
    gfx_font_get_metrics(primary ? primary : fallback, px, &pm);

    int32_t cx = x;
    const char *p = utf8;
    while (*p) {
        uint32_t cp = gfx_utf8_decode(&p);
        if (cp == 0u) {
            break;
        }
        gfx_glyph_view_t gv;
        gfx_font_face_t *used = resolve_glyph_for_cp(primary, fallback, px, cp, &gv);
        if (s && s->pixels && s->clip.w > 0 && s->clip.h > 0) {
            if (gv.is_tofu) {
                draw_tofu_box(s, cx, y, (int32_t)gv.advance, (int32_t)px, argb);
            } else if (gv.bitmap) {
                int32_t gx = cx + (int32_t)gv.bearing_x;
                int32_t gy = y + (int32_t)pm.ascender - (int32_t)gv.bearing_y;
                (void)used;
                blit_a8_glyph_surface(s, &gv, gx, gy, argb);
            }
        }
        cx += (int32_t)gv.advance;
    }
    return cx - x;
}

int32_t gfx_font_measure_text(gfx_font_face_t *primary,
                              gfx_font_face_t *fallback,
                              uint16_t pixel_height,
                              const char *utf8)
{
    return gfx_font_draw_text(NULL, primary, fallback, pixel_height, utf8, 0, 0, 0u);
}
