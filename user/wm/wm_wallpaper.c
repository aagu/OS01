#include "wm_wallpaper.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* ── Helpers ─────────────────────────────────────────────────────────────── */

static inline uint8_t clamp_u8(int32_t v)
{
    if (v < 0) {
        return 0u;
    }
    if (v > 255) {
        return 255u;
    }
    return (uint8_t)v;
}

static inline uint32_t pack_xrgb(uint8_t r, uint8_t g, uint8_t b)
{
    return ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}

static inline uint16_t rd_be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static inline uint16_t rd_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t rd_le32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static bool valid_dims(uint32_t w, uint32_t h)
{
    if (w == 0u || h == 0u || w > WM_WALLPAPER_MAX_DIM || h > WM_WALLPAPER_MAX_DIM) {
        return false;
    }
    uint64_t bytes = (uint64_t)w * (uint64_t)h * 4ull;
    return bytes <= (uint64_t)WM_WALLPAPER_MAX_DIM * (uint64_t)WM_WALLPAPER_MAX_DIM * 4ull;
}

/* ── Binary PPM (P6) Decoder ─────────────────────────────────────────────── */

static bool ppm_skip_ws_and_comments(const uint8_t *data, size_t len, size_t *pos)
{
    while (*pos < len) {
        uint8_t c = data[*pos];
        if (c == '#') {
            while (*pos < len && data[*pos] != '\n') {
                (*pos)++;
            }
        } else if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            (*pos)++;
        } else {
            return true;
        }
    }
    return false;
}

static bool ppm_read_u32(const uint8_t *data, size_t len, size_t *pos, uint32_t *out)
{
    if (!ppm_skip_ws_and_comments(data, len, pos)) {
        return false;
    }
    if (*pos >= len || data[*pos] < '0' || data[*pos] > '9') {
        return false;
    }
    uint64_t val = 0;
    while (*pos < len && data[*pos] >= '0' && data[*pos] <= '9') {
        val = val * 10ull + (uint64_t)(data[*pos] - '0');
        if (val > 0xFFFFFFFFull) {
            return false;
        }
        (*pos)++;
    }
    *out = (uint32_t)val;
    return true;
}

static int decode_ppm(const uint8_t *data, size_t len,
                      uint32_t **out_pixels, uint32_t *out_w, uint32_t *out_h)
{
    if (len < 11u || data[0] != 'P' || data[1] != '6') {
        return -1;
    }
    size_t pos = 2u;
    uint32_t w = 0u, h = 0u, maxval = 0u;
    if (!ppm_read_u32(data, len, &pos, &w) ||
        !ppm_read_u32(data, len, &pos, &h) ||
        !ppm_read_u32(data, len, &pos, &maxval)) {
        return -1;
    }
    if (!valid_dims(w, h) || maxval != 255u) {
        return -1;
    }
    /* Exactly one whitespace character separates maxval from raw RGB bytes. */
    if (pos >= len) {
        return -1;
    }
    uint8_t sep = data[pos];
    if (sep != ' ' && sep != '\t' && sep != '\r' && sep != '\n') {
        return -1;
    }
    pos++;

    size_t npx = (size_t)w * (size_t)h;
    if (len - pos < npx * 3u) {
        return -1;
    }

    uint32_t *pix = (uint32_t *)malloc(npx * sizeof(uint32_t));
    if (!pix) {
        return -1;
    }
    const uint8_t *src = data + pos;
    for (size_t i = 0; i < npx; ++i) {
        pix[i] = pack_xrgb(src[i * 3u], src[i * 3u + 1u], src[i * 3u + 2u]);
    }
    *out_pixels = pix;
    *out_w = w;
    *out_h = h;
    return 0;
}

/* ── Uncompressed 24/32-bit BMP Decoder ──────────────────────────────────── */

static int decode_bmp(const uint8_t *data, size_t len,
                      uint32_t **out_pixels, uint32_t *out_w, uint32_t *out_h)
{
    if (len < 54u || data[0] != 'B' || data[1] != 'M') {
        return -1;
    }
    uint32_t data_off = rd_le32(data + 10u);
    uint32_t dib_size = rd_le32(data + 14u);
    if (dib_size < 40u || data_off > len) {
        return -1;
    }
    int32_t raw_w = (int32_t)rd_le32(data + 18u);
    int32_t raw_h = (int32_t)rd_le32(data + 22u);
    uint16_t planes = rd_le16(data + 26u);
    uint16_t bpp = rd_le16(data + 28u);
    uint32_t comp = rd_le32(data + 30u);

    if (planes != 1u || raw_w <= 0 || raw_h == 0 || raw_h == INT32_MIN) {
        return -1;
    }
    bool top_down = (raw_h < 0);
    uint32_t w = (uint32_t)raw_w;
    uint32_t h = (uint32_t)(top_down ? -raw_h : raw_h);
    if (!valid_dims(w, h)) {
        return -1;
    }
    if (bpp != 24u && bpp != 32u) {
        return -1;
    }
    if (comp != 0u && !(comp == 3u && bpp == 32u)) {
        return -1;
    }

    uint64_t row_bytes_u64 = (((uint64_t)w * (uint64_t)bpp + 31ull) / 32ull) * 4ull;
    if (row_bytes_u64 > len || (uint64_t)h * row_bytes_u64 > (uint64_t)(len - data_off)) {
        return -1;
    }
    size_t row_bytes = (size_t)row_bytes_u64;

    uint32_t *pix = (uint32_t *)malloc((size_t)w * (size_t)h * sizeof(uint32_t));
    if (!pix) {
        return -1;
    }

    size_t px_step = (bpp == 32u) ? 4u : 3u;
    for (uint32_t y = 0u; y < h; ++y) {
        uint32_t src_row = top_down ? y : (h - 1u - y);
        const uint8_t *row = data + data_off + (size_t)src_row * row_bytes;
        uint32_t *dst = pix + (size_t)y * (size_t)w;
        for (uint32_t x = 0u; x < w; ++x) {
            uint8_t b = row[x * px_step + 0u];
            uint8_t g = row[x * px_step + 1u];
            uint8_t r = row[x * px_step + 2u];
            dst[x] = pack_xrgb(r, g, b);
        }
    }

    *out_pixels = pix;
    *out_w = w;
    *out_h = h;
    return 0;
}

/* ── Baseline JPEG (SOF0) Decoder ────────────────────────────────────────── */

static const uint8_t k_jpeg_zigzag[64] = {
     0,  1,  8, 16,  9,  2,  3, 10,
    17, 24, 32, 25, 18, 11,  4,  5,
    12, 19, 26, 33, 40, 48, 41, 34,
    27, 20, 13,  6,  7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36,
    29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46,
    53, 60, 61, 54, 47, 55, 62, 63,
};

typedef struct jpeg_huff {
    bool     valid;
    uint8_t  counts[16];
    uint8_t  symbols[256];
    uint32_t max_code[17];
    int32_t  delta[17];
    uint16_t fast_sym[256]; /* bit 8..15: code len (0 = slow path), bit 0..7: sym */
} jpeg_huff_t;

typedef struct jpeg_comp {
    uint8_t id;
    uint8_t h_samp;
    uint8_t v_samp;
    uint8_t qt_id;
    uint8_t dc_id;
    uint8_t ac_id;
    int32_t dc_pred;
} jpeg_comp_t;

typedef struct jpeg_dec {
    const uint8_t *data;
    size_t         len;
    size_t         pos;

    uint32_t       bit_buf;
    int            bit_cnt;
    bool           marker_hit;
    uint8_t        marker_val;

    uint32_t       width;
    uint32_t       height;
    uint8_t        ncomp;
    uint8_t        max_h;
    uint8_t        max_v;
    jpeg_comp_t    comp[3];

    bool           qt_valid[4];
    uint16_t       qt[4][64];

    jpeg_huff_t    dc_huff[4];
    jpeg_huff_t    ac_huff[4];

    uint16_t       restart_interval;
} jpeg_dec_t;

static int jpeg_build_huff(jpeg_huff_t *ht, const uint8_t counts[16],
                           const uint8_t *syms, size_t nsym)
{
    memset(ht, 0, sizeof(*ht));
    memcpy(ht->counts, counts, 16u);
    if (nsym > 256u) {
        return -1;
    }
    if (nsym > 0u) {
        memcpy(ht->symbols, syms, nsym);
    }

    uint32_t code = 0u;
    size_t k = 0u;
    for (int bits = 1; bits <= 16; ++bits) {
        if ((uint64_t)code + (uint64_t)counts[bits - 1] > (1ull << bits)) {
            return -1;
        }
        ht->delta[bits] = (int32_t)k - (int32_t)code;
        for (uint8_t j = 0u; j < counts[bits - 1]; ++j) {
            if (k >= nsym) {
                return -1;
            }
            if (bits <= 8) {
                uint32_t fill = 1u << (8 - bits);
                uint32_t base = code << (8 - bits);
                for (uint32_t f = 0u; f < fill; ++f) {
                    ht->fast_sym[base + f] = (uint16_t)(((uint16_t)bits << 8) | syms[k]);
                }
            }
            code++;
            k++;
        }
        ht->max_code[bits] = code;
        code <<= 1;
    }
    ht->valid = true;
    return 0;
}

static void jpeg_refill_bits(jpeg_dec_t *d)
{
    while (d->bit_cnt <= 24) {
        if (d->marker_hit || d->pos >= d->len) {
            /* Pad with zero bits after marker/EOF so decode terminates cleanly. */
            d->bit_cnt += 8;
            continue;
        }
        uint8_t b = d->data[d->pos++];
        if (b == 0xFFu) {
            while (d->pos < d->len && d->data[d->pos] == 0xFFu) {
                d->pos++;
            }
            if (d->pos >= d->len) {
                d->marker_hit = true;
                d->marker_val = 0xD9u;
                d->bit_cnt += 8;
                continue;
            }
            uint8_t next = d->data[d->pos++];
            if (next != 0x00u) {
                d->marker_hit = true;
                d->marker_val = next;
                d->bit_cnt += 8;
                continue;
            }
        }
        d->bit_buf |= ((uint32_t)b << (24 - d->bit_cnt));
        d->bit_cnt += 8;
    }
}

static inline uint32_t jpeg_peek_bits(jpeg_dec_t *d, int n)
{
    if (d->bit_cnt < n) {
        jpeg_refill_bits(d);
    }
    return d->bit_buf >> (32 - n);
}

static inline void jpeg_drop_bits(jpeg_dec_t *d, int n)
{
    d->bit_buf <<= n;
    d->bit_cnt -= n;
}

static inline int32_t jpeg_read_bits(jpeg_dec_t *d, int n)
{
    if (n <= 0) {
        return 0;
    }
    uint32_t v = jpeg_peek_bits(d, n);
    jpeg_drop_bits(d, n);
    return (int32_t)v;
}

static inline int32_t jpeg_extend_sign(int32_t v, int bits)
{
    if (bits <= 0) {
        return 0;
    }
    int32_t vt = 1 << (bits - 1);
    if (v < vt) {
        return v + (-1 << bits) + 1;
    }
    return v;
}

static int jpeg_huff_decode(jpeg_dec_t *d, const jpeg_huff_t *ht)
{
    if (d->bit_cnt < 16) {
        jpeg_refill_bits(d);
    }
    uint32_t fast_idx = d->bit_buf >> 24;
    uint16_t fast = ht->fast_sym[fast_idx];
    if (fast != 0u) {
        int len = (int)(fast >> 8);
        jpeg_drop_bits(d, len);
        return (int)(fast & 0xFFu);
    }

    uint32_t code = 0u;
    for (int bits = 1; bits <= 16; ++bits) {
        code = (code << 1) | (d->bit_buf >> 31);
        jpeg_drop_bits(d, 1);
        if (code < ht->max_code[bits]) {
            int32_t idx = (int32_t)code + ht->delta[bits];
            if (idx < 0 || idx >= 256) {
                return -1;
            }
            return (int)ht->symbols[idx];
        }
    }
    return -1;
}

static int jpeg_decode_block(jpeg_dec_t *d, jpeg_comp_t *c, int16_t out[64])
{
    const jpeg_huff_t *dc_ht = &d->dc_huff[c->dc_id];
    const jpeg_huff_t *ac_ht = &d->ac_huff[c->ac_id];
    const uint16_t *qt = d->qt[c->qt_id];

    memset(out, 0, 64u * sizeof(int16_t));

    int t = jpeg_huff_decode(d, dc_ht);
    if (t < 0 || t > 11) {
        return -1;
    }
    int32_t diff = 0;
    if (t > 0) {
        diff = jpeg_extend_sign(jpeg_read_bits(d, t), t);
    }
    c->dc_pred += diff;
    out[0] = (int16_t)(c->dc_pred * (int32_t)qt[0]);

    int k = 1;
    while (k < 64) {
        int rs = jpeg_huff_decode(d, ac_ht);
        if (rs < 0) {
            return -1;
        }
        int r = rs >> 4;
        int s = rs & 0x0F;
        if (s == 0) {
            if (r == 15) {
                k += 16;
                continue;
            }
            break; /* EOB */
        }
        k += r;
        if (k >= 64) {
            return -1;
        }
        int32_t val = jpeg_extend_sign(jpeg_read_bits(d, s), s);
        out[k_jpeg_zigzag[k]] = (int16_t)(val * (int32_t)qt[k]);
        k++;
    }
    return 0;
}

/*
 * Standard 12-bit fixed-point integer 8x8 2D IDCT (Loeffler/Chen-Wang).
 * Outputs 8-bit unsigned sample values in [0, 255].
 */
#define JPEG_F2F(x) ((int32_t)((x) * 4096.0 + 0.5))

static void jpeg_idct_8x8(const int16_t in[64], uint8_t out[64])
{
    int32_t ws[64];

    /* Pass 1: columns */
    for (int col = 0; col < 8; ++col) {
        int32_t s0 = in[col +  0];
        int32_t s1 = in[col +  8];
        int32_t s2 = in[col + 16];
        int32_t s3 = in[col + 24];
        int32_t s4 = in[col + 32];
        int32_t s5 = in[col + 40];
        int32_t s6 = in[col + 48];
        int32_t s7 = in[col + 56];

        if ((s1 | s2 | s3 | s4 | s5 | s6 | s7) == 0) {
            int32_t dc = s0 * 4;
            ws[col +  0] = dc;
            ws[col +  8] = dc;
            ws[col + 16] = dc;
            ws[col + 24] = dc;
            ws[col + 32] = dc;
            ws[col + 40] = dc;
            ws[col + 48] = dc;
            ws[col + 56] = dc;
            continue;
        }

        int32_t p1 = (s2 + s6) * 2217; /* cos(3pi/8)*sqrt(2) * 4096 */
        int32_t t2 = p1 + s6 * -7567;
        int32_t t3 = p1 + s2 * 3135;
        int32_t t0 = (s0 + s4) * 4096;
        int32_t t1 = (s0 - s4) * 4096;

        int32_t x0 = t0 + t3 + 512;
        int32_t x3 = t0 - t3 + 512;
        int32_t x1 = t1 + t2 + 512;
        int32_t x2 = t1 - t2 + 512;

        t0 = s7;
        t1 = s5;
        t2 = s3;
        t3 = s1;

        int32_t p1b = t0 + t3;
        int32_t p2  = t1 + t2;
        int32_t p3  = t0 + t2;
        int32_t p4  = t1 + t3;
        int32_t p5  = (p3 + p4) * 4816;

        t0 = t0 * 1223;
        t1 = t1 * 8410;
        t2 = t2 * 12586;
        t3 = t3 * 6149;

        p1b = p1b * -3685;
        p2  = p2  * -10497;
        p3  = p3  * -8034;
        p4  = p4  * -1597;

        p3 += p5;
        p4 += p5;

        t0 += p1b + p3;
        t1 += p2  + p4;
        t2 += p2  + p3;
        t3 += p1b + p4;

        ws[col +  0] = (x0 + t3) >> 10;
        ws[col + 56] = (x0 - t3) >> 10;
        ws[col +  8] = (x1 + t2) >> 10;
        ws[col + 48] = (x1 - t2) >> 10;
        ws[col + 16] = (x2 + t1) >> 10;
        ws[col + 40] = (x2 - t1) >> 10;
        ws[col + 24] = (x3 + t0) >> 10;
        ws[col + 32] = (x3 - t0) >> 10;
    }

    /* Pass 2: rows */
    for (int row = 0; row < 8; ++row) {
        const int32_t *w = &ws[row * 8];
        uint8_t *o = &out[row * 8];

        int32_t t0 = (w[0] + w[4]) * 4096 + 65536 + (128 << 17);
        int32_t t1 = (w[0] - w[4]) * 4096 + 65536 + (128 << 17);
        int32_t p1 = (w[2] + w[6]) * 2217;
        int32_t t2 = p1 + w[6] * -7567;
        int32_t t3 = p1 + w[2] * 3135;

        int32_t x0 = t0 + t3;
        int32_t x3 = t0 - t3;
        int32_t x1 = t1 + t2;
        int32_t x2 = t1 - t2;

        t0 = w[7];
        t1 = w[5];
        t2 = w[3];
        t3 = w[1];

        int32_t p1b = t0 + t3;
        int32_t p2  = t1 + t2;
        int32_t p3  = t0 + t2;
        int32_t p4  = t1 + t3;
        int32_t p5  = (p3 + p4) * 4816;

        t0 = t0 * 1223;
        t1 = t1 * 8410;
        t2 = t2 * 12586;
        t3 = t3 * 6149;

        p1b = p1b * -3685;
        p2  = p2  * -10497;
        p3  = p3  * -8034;
        p4  = p4  * -1597;

        p3 += p5;
        p4 += p5;

        t0 += p1b + p3;
        t1 += p2  + p4;
        t2 += p2  + p3;
        t3 += p1b + p4;

        o[0] = clamp_u8((x0 + t3) >> 17);
        o[7] = clamp_u8((x0 - t3) >> 17);
        o[1] = clamp_u8((x1 + t2) >> 17);
        o[6] = clamp_u8((x1 - t2) >> 17);
        o[2] = clamp_u8((x2 + t1) >> 17);
        o[5] = clamp_u8((x2 - t1) >> 17);
        o[3] = clamp_u8((x3 + t0) >> 17);
        o[4] = clamp_u8((x3 - t0) >> 17);
    }
}

static int jpeg_parse_dqt(jpeg_dec_t *d, size_t seg_end)
{
    while (d->pos < seg_end) {
        uint8_t pq_tq = d->data[d->pos++];
        uint8_t pq = pq_tq >> 4;
        uint8_t tq = pq_tq & 0x0Fu;
        if (tq >= 4u || (pq != 0u && pq != 1u)) {
            return -1;
        }
        size_t need = (pq == 0u) ? 64u : 128u;
        if (seg_end - d->pos < need) {
            return -1;
        }
        for (int i = 0; i < 64; ++i) {
            if (pq == 0u) {
                d->qt[tq][i] = d->data[d->pos++];
            } else {
                d->qt[tq][i] = rd_be16(d->data + d->pos);
                d->pos += 2u;
            }
        }
        d->qt_valid[tq] = true;
    }
    return 0;
}

static int jpeg_parse_dht(jpeg_dec_t *d, size_t seg_end)
{
    while (d->pos < seg_end) {
        if (seg_end - d->pos < 17u) {
            return -1;
        }
        uint8_t tc_th = d->data[d->pos++];
        uint8_t tc = tc_th >> 4;
        uint8_t th = tc_th & 0x0Fu;
        if (tc > 1u || th >= 4u) {
            return -1;
        }
        uint8_t counts[16];
        size_t total = 0u;
        for (int i = 0; i < 16; ++i) {
            counts[i] = d->data[d->pos++];
            total += counts[i];
        }
        if (total > 256u || seg_end - d->pos < total) {
            return -1;
        }
        jpeg_huff_t *ht = (tc == 0u) ? &d->dc_huff[th] : &d->ac_huff[th];
        if (jpeg_build_huff(ht, counts, d->data + d->pos, total) != 0) {
            return -1;
        }
        d->pos += total;
    }
    return 0;
}

static int jpeg_parse_sof0(jpeg_dec_t *d, size_t seg_end)
{
    if (seg_end - d->pos < 6u) {
        return -1;
    }
    uint8_t prec = d->data[d->pos++];
    uint16_t h = rd_be16(d->data + d->pos);
    d->pos += 2u;
    uint16_t w = rd_be16(d->data + d->pos);
    d->pos += 2u;
    uint8_t nf = d->data[d->pos++];

    if (prec != 8u || !valid_dims(w, h) || (nf != 1u && nf != 3u)) {
        return -1;
    }
    if (seg_end - d->pos < (size_t)nf * 3u) {
        return -1;
    }

    d->width = w;
    d->height = h;
    d->ncomp = nf;
    d->max_h = 1u;
    d->max_v = 1u;

    for (uint8_t i = 0u; i < nf; ++i) {
        uint8_t cid = d->data[d->pos++];
        uint8_t hv = d->data[d->pos++];
        uint8_t tq = d->data[d->pos++];
        uint8_t hs = hv >> 4;
        uint8_t vs = hv & 0x0Fu;
        if ((hs != 1u && hs != 2u) || (vs != 1u && vs != 2u) || tq >= 4u) {
            return -1;
        }
        for (uint8_t prev = 0u; prev < i; ++prev) {
            if (d->comp[prev].id == cid) {
                return -1;
            }
        }
        d->comp[i].id = cid;
        d->comp[i].h_samp = hs;
        d->comp[i].v_samp = vs;
        d->comp[i].qt_id = tq;
        d->comp[i].dc_pred = 0;
        if (hs > d->max_h) {
            d->max_h = hs;
        }
        if (vs > d->max_v) {
            d->max_v = vs;
        }
    }
    return 0;
}

static int jpeg_parse_sos(jpeg_dec_t *d, size_t seg_end)
{
    if (d->ncomp == 0u || seg_end - d->pos < 1u) {
        return -1;
    }
    uint8_t ns = d->data[d->pos++];
    if (ns != d->ncomp || seg_end - d->pos < (size_t)ns * 2u + 3u) {
        return -1;
    }
    for (uint8_t i = 0u; i < ns; ++i) {
        uint8_t cs = d->data[d->pos++];
        uint8_t td_ta = d->data[d->pos++];
        uint8_t td = td_ta >> 4;
        uint8_t ta = td_ta & 0x0Fu;
        if (td >= 4u || ta >= 4u) {
            return -1;
        }
        bool matched = false;
        for (uint8_t ci = 0u; ci < d->ncomp; ++ci) {
            if (d->comp[ci].id == cs) {
                d->comp[ci].dc_id = td;
                d->comp[ci].ac_id = ta;
                matched = true;
                break;
            }
        }
        if (!matched) {
            return -1;
        }
    }
    uint8_t ss = d->data[d->pos++];
    uint8_t se = d->data[d->pos++];
    uint8_t ah_al = d->data[d->pos++];
    if (ss != 0u || se != 63u || ah_al != 0u) {
        return -1; /* Baseline sequential only */
    }
    d->pos = seg_end;

    for (uint8_t ci = 0u; ci < d->ncomp; ++ci) {
        if (!d->qt_valid[d->comp[ci].qt_id] ||
            !d->dc_huff[d->comp[ci].dc_id].valid ||
            !d->ac_huff[d->comp[ci].ac_id].valid) {
            return -1;
        }
    }
    return 0;
}

static int decode_jpeg(const uint8_t *data, size_t len,
                       uint32_t **out_pixels, uint32_t *out_w, uint32_t *out_h)
{
    if (len < 4u || data[0] != 0xFFu || data[1] != 0xD8u) {
        return -1;
    }

    jpeg_dec_t *d = (jpeg_dec_t *)calloc(1u, sizeof(jpeg_dec_t));
    if (!d) {
        return -1;
    }
    d->data = data;
    d->len = len;
    d->pos = 2u;

    bool found_sos = false;
    while (d->pos + 1u < d->len) {
        if (d->data[d->pos] != 0xFFu) {
            free(d);
            return -1;
        }
        while (d->pos < d->len && d->data[d->pos] == 0xFFu) {
            d->pos++;
        }
        if (d->pos >= d->len) {
            break;
        }
        uint8_t marker = d->data[d->pos++];
        if (marker == 0xD9u) { /* EOI before SOS */
            break;
        }
        if (marker == 0x01u || (marker >= 0xD0u && marker <= 0xD7u)) {
            continue;
        }
        if (d->pos + 2u > d->len) {
            free(d);
            return -1;
        }
        uint16_t seg_len = rd_be16(d->data + d->pos);
        if (seg_len < 2u || d->pos + seg_len > d->len) {
            free(d);
            return -1;
        }
        size_t seg_end = d->pos + seg_len;
        d->pos += 2u;

        if (marker == 0xDBu) { /* DQT */
            if (jpeg_parse_dqt(d, seg_end) != 0) {
                free(d);
                return -1;
            }
        } else if (marker == 0xC4u) { /* DHT */
            if (jpeg_parse_dht(d, seg_end) != 0) {
                free(d);
                return -1;
            }
        } else if (marker == 0xC0u) { /* SOF0 baseline */
            if (jpeg_parse_sof0(d, seg_end) != 0) {
                free(d);
                return -1;
            }
        } else if (marker == 0xC2u) { /* SOF2 progressive (unsupported) */
            free(d);
            return -1;
        } else if (marker == 0xDDu) { /* DRI */
            if (seg_len != 4u) {
                free(d);
                return -1;
            }
            d->restart_interval = rd_be16(d->data + d->pos);
        } else if (marker == 0xDAu) { /* SOS */
            if (jpeg_parse_sos(d, seg_end) != 0) {
                free(d);
                return -1;
            }
            found_sos = true;
            break;
        }
        d->pos = seg_end;
    }

    if (!found_sos || !valid_dims(d->width, d->height)) {
        free(d);
        return -1;
    }

    uint32_t *pix = (uint32_t *)malloc((size_t)d->width * (size_t)d->height * sizeof(uint32_t));
    if (!pix) {
        free(d);
        return -1;
    }

    uint32_t mcu_w = (uint32_t)d->max_h * 8u;
    uint32_t mcu_h = (uint32_t)d->max_v * 8u;
    uint32_t mcus_x = (d->width + mcu_w - 1u) / mcu_w;
    uint32_t mcus_y = (d->height + mcu_h - 1u) / mcu_h;

    uint32_t mcu_todo = d->restart_interval;
    uint8_t next_rst = 0u;

    /* Per-MCU decoded planes (max 16x16 per component) */
    uint8_t plane[3][16 * 16];
    int16_t coeff[64];
    uint8_t blk[64];

    for (uint32_t my = 0u; my < mcus_y; ++my) {
        for (uint32_t mx = 0u; mx < mcus_x; ++mx) {
            for (uint8_t ci = 0u; ci < d->ncomp; ++ci) {
                jpeg_comp_t *c = &d->comp[ci];
                uint32_t cw = (uint32_t)c->h_samp * 8u;
                for (uint8_t by = 0u; by < c->v_samp; ++by) {
                    for (uint8_t bx = 0u; bx < c->h_samp; ++bx) {
                        if (jpeg_decode_block(d, c, coeff) != 0) {
                            free(pix);
                            free(d);
                            return -1;
                        }
                        jpeg_idct_8x8(coeff, blk);
                        for (uint32_t r = 0u; r < 8u; ++r) {
                            memcpy(&plane[ci][(by * 8u + r) * cw + bx * 8u],
                                   &blk[r * 8u], 8u);
                        }
                    }
                }
            }

            /* Convert MCU to XRGB8888 */
            uint32_t base_x = mx * mcu_w;
            uint32_t base_y = my * mcu_h;
            uint32_t max_y = (base_y + mcu_h <= d->height) ? mcu_h : (d->height - base_y);
            uint32_t max_x = (base_x + mcu_w <= d->width) ? mcu_w : (d->width - base_x);

            if (d->ncomp == 1u) {
                for (uint32_t y = 0u; y < max_y; ++y) {
                    uint32_t *dst = pix + (size_t)(base_y + y) * (size_t)d->width + base_x;
                    const uint8_t *yrow = &plane[0][y * 8u];
                    for (uint32_t x = 0u; x < max_x; ++x) {
                        uint8_t v = yrow[x];
                        dst[x] = pack_xrgb(v, v, v);
                    }
                }
            } else {
                uint32_t cw0 = (uint32_t)d->comp[0].h_samp * 8u;
                uint32_t cw1 = (uint32_t)d->comp[1].h_samp * 8u;
                uint32_t cw2 = (uint32_t)d->comp[2].h_samp * 8u;
                uint32_t sx0 = (d->comp[0].h_samp == d->max_h) ? 0u : 1u;
                uint32_t sy0 = (d->comp[0].v_samp == d->max_v) ? 0u : 1u;
                uint32_t sx1 = (d->comp[1].h_samp == d->max_h) ? 0u : 1u;
                uint32_t sy1 = (d->comp[1].v_samp == d->max_v) ? 0u : 1u;
                uint32_t sx2 = (d->comp[2].h_samp == d->max_h) ? 0u : 1u;
                uint32_t sy2 = (d->comp[2].v_samp == d->max_v) ? 0u : 1u;

                for (uint32_t y = 0u; y < max_y; ++y) {
                    uint32_t *dst = pix + (size_t)(base_y + y) * (size_t)d->width + base_x;
                    const uint8_t *p0 = &plane[0][(y >> sy0) * cw0];
                    const uint8_t *p1 = &plane[1][(y >> sy1) * cw1];
                    const uint8_t *p2 = &plane[2][(y >> sy2) * cw2];
                    for (uint32_t x = 0u; x < max_x; ++x) {
                        int32_t Y  = (int32_t)p0[x >> sx0];
                        int32_t Cb = (int32_t)p1[x >> sx1] - 128;
                        int32_t Cr = (int32_t)p2[x >> sx2] - 128;

                        int32_t r = Y + ((91881 * Cr + 32768) >> 16);
                        int32_t g = Y - ((22554 * Cb + 46802 * Cr + 32768) >> 16);
                        int32_t b = Y + ((116130 * Cb + 32768) >> 16);
                        dst[x] = pack_xrgb(clamp_u8(r), clamp_u8(g), clamp_u8(b));
                    }
                }
            }

            if (d->restart_interval > 0u) {
                mcu_todo--;
                if (mcu_todo == 0u && !(mx + 1u == mcus_x && my + 1u == mcus_y)) {
                    /* Discard remaining bits and consume RSTm marker if present. */
                    d->bit_buf = 0u;
                    d->bit_cnt = 0;
                    for (uint8_t ci = 0u; ci < d->ncomp; ++ci) {
                        d->comp[ci].dc_pred = 0;
                    }
                    if (d->marker_hit) {
                        if (d->marker_val == (uint8_t)(0xD0u + next_rst)) {
                            d->marker_hit = false;
                            d->marker_val = 0u;
                        }
                    } else {
                        while (d->pos + 1u < d->len) {
                            if (d->data[d->pos] == 0xFFu) {
                                uint8_t m = d->data[d->pos + 1u];
                                if (m == 0x00u) {
                                    d->pos += 2u;
                                    continue;
                                }
                                if (m == 0xFFu) {
                                    d->pos++;
                                    continue;
                                }
                                if (m >= 0xD0u && m <= 0xD7u) {
                                    d->pos += 2u;
                                }
                                break;
                            }
                            d->pos++;
                        }
                    }
                    next_rst = (uint8_t)((next_rst + 1u) & 7u);
                    mcu_todo = d->restart_interval;
                }
            }
        }
    }

    *out_pixels = pix;
    *out_w = d->width;
    *out_h = d->height;
    free(d);
    return 0;
}

/* ── Scaling & Fit Modes ─────────────────────────────────────────────────── */

static uint32_t sample_bilinear(const uint32_t *src, uint32_t sw, uint32_t sh,
                                uint64_t fx16, uint64_t fy16)
{
    uint32_t x0 = (uint32_t)(fx16 >> 16);
    uint32_t y0 = (uint32_t)(fy16 >> 16);
    if (x0 >= sw) {
        x0 = sw - 1u;
    }
    if (y0 >= sh) {
        y0 = sh - 1u;
    }
    uint32_t x1 = (x0 + 1u < sw) ? (x0 + 1u) : x0;
    uint32_t y1 = (y0 + 1u < sh) ? (y0 + 1u) : y0;

    uint32_t wx = (uint32_t)((fx16 & 0xFFFFu) >> 8); /* 0..255 */
    uint32_t wy = (uint32_t)((fy16 & 0xFFFFu) >> 8); /* 0..255 */
    uint32_t inv_wx = 256u - wx;
    uint32_t inv_wy = 256u - wy;

    uint32_t c00 = src[(size_t)y0 * (size_t)sw + x0];
    uint32_t c10 = src[(size_t)y0 * (size_t)sw + x1];
    uint32_t c01 = src[(size_t)y1 * (size_t)sw + x0];
    uint32_t c11 = src[(size_t)y1 * (size_t)sw + x1];

    uint32_t w00 = inv_wx * inv_wy;
    uint32_t w10 = wx * inv_wy;
    uint32_t w01 = inv_wx * wy;
    uint32_t w11 = wx * wy;

    uint32_t r = (((c00 >> 16) & 0xFFu) * w00 +
                  ((c10 >> 16) & 0xFFu) * w10 +
                  ((c01 >> 16) & 0xFFu) * w01 +
                  ((c11 >> 16) & 0xFFu) * w11 + 32768u) >> 16;
    uint32_t g = (((c00 >> 8) & 0xFFu) * w00 +
                  ((c10 >> 8) & 0xFFu) * w10 +
                  ((c01 >> 8) & 0xFFu) * w01 +
                  ((c11 >> 8) & 0xFFu) * w11 + 32768u) >> 16;
    uint32_t b = ((c00 & 0xFFu) * w00 +
                  (c10 & 0xFFu) * w10 +
                  (c01 & 0xFFu) * w01 +
                  (c11 & 0xFFu) * w11 + 32768u) >> 16;

    return pack_xrgb((uint8_t)r, (uint8_t)g, (uint8_t)b);
}

static uint32_t *fit_wallpaper(const uint32_t *src, uint32_t sw, uint32_t sh,
                               uint32_t dw, uint32_t dh,
                               wm_wallpaper_mode_t mode,
                               uint32_t fallback_color)
{
    uint32_t *dst = (uint32_t *)malloc((size_t)dw * (size_t)dh * sizeof(uint32_t));
    if (!dst) {
        return NULL;
    }

    if (sw == dw && sh == dh) {
        memcpy(dst, src, (size_t)dw * (size_t)dh * sizeof(uint32_t));
        return dst;
    }

    if (mode == WM_WALLPAPER_CENTER) {
        for (size_t i = 0; i < (size_t)dw * (size_t)dh; ++i) {
            dst[i] = fallback_color;
        }
        int32_t ox = ((int32_t)dw - (int32_t)sw) / 2;
        int32_t oy = ((int32_t)dh - (int32_t)sh) / 2;
        for (uint32_t y = 0u; y < dh; ++y) {
            int32_t sy = (int32_t)y - oy;
            if (sy < 0 || sy >= (int32_t)sh) {
                continue;
            }
            for (uint32_t x = 0u; x < dw; ++x) {
                int32_t sx = (int32_t)x - ox;
                if (sx >= 0 && sx < (int32_t)sw) {
                    dst[(size_t)y * (size_t)dw + x] = src[(size_t)sy * (size_t)sw + (size_t)sx];
                }
            }
        }
        return dst;
    }

    if (mode == WM_WALLPAPER_CONTAIN) {
        for (size_t i = 0; i < (size_t)dw * (size_t)dh; ++i) {
            dst[i] = fallback_color;
        }
        uint32_t rw, rh;
        if ((uint64_t)sw * (uint64_t)dh >= (uint64_t)dw * (uint64_t)sh) {
            rw = dw;
            rh = (uint32_t)(((uint64_t)sh * (uint64_t)dw + (sw / 2u)) / (uint64_t)sw);
        } else {
            rh = dh;
            rw = (uint32_t)(((uint64_t)sw * (uint64_t)dh + (sh / 2u)) / (uint64_t)sh);
        }
        if (rw == 0u) rw = 1u;
        if (rh == 0u) rh = 1u;
        if (rw > dw) rw = dw;
        if (rh > dh) rh = dh;
        uint32_t ox = (dw - rw) / 2u;
        uint32_t oy = (dh - rh) / 2u;

        uint64_t step_x = ((uint64_t)sw << 16) / (uint64_t)rw;
        uint64_t step_y = ((uint64_t)sh << 16) / (uint64_t)rh;
        for (uint32_t y = 0u; y < rh; ++y) {
            uint64_t fy = y * step_y;
            uint32_t *row = dst + (size_t)(oy + y) * (size_t)dw + ox;
            for (uint32_t x = 0u; x < rw; ++x) {
                row[x] = sample_bilinear(src, sw, sh, x * step_x, fy);
            }
        }
        return dst;
    }

    /* WM_WALLPAPER_COVER or WM_WALLPAPER_STRETCH */
    uint64_t src_x0_16 = 0ull;
    uint64_t src_y0_16 = 0ull;
    uint64_t step_x = ((uint64_t)sw << 16) / (uint64_t)dw;
    uint64_t step_y = ((uint64_t)sh << 16) / (uint64_t)dh;

    if (mode == WM_WALLPAPER_COVER) {
        if ((uint64_t)sw * (uint64_t)dh > (uint64_t)dw * (uint64_t)sh) {
            /* Source is wider than screen: match height, crop left/right. */
            step_x = step_y;
            uint64_t vis_w_16 = (uint64_t)dw * step_x;
            uint64_t full_w_16 = (uint64_t)sw << 16;
            src_x0_16 = (full_w_16 > vis_w_16) ? ((full_w_16 - vis_w_16) >> 1) : 0ull;
        } else {
            /* Source is taller than screen: match width, crop top/bottom. */
            step_y = step_x;
            uint64_t vis_h_16 = (uint64_t)dh * step_y;
            uint64_t full_h_16 = (uint64_t)sh << 16;
            src_y0_16 = (full_h_16 > vis_h_16) ? ((full_h_16 - vis_h_16) >> 1) : 0ull;
        }
    }

    for (uint32_t y = 0u; y < dh; ++y) {
        uint64_t fy = src_y0_16 + (uint64_t)y * step_y;
        uint32_t *row = dst + (size_t)y * (size_t)dw;
        for (uint32_t x = 0u; x < dw; ++x) {
            row[x] = sample_bilinear(src, sw, sh, src_x0_16 + (uint64_t)x * step_x, fy);
        }
    }
    return dst;
}

/* ── Public API ──────────────────────────────────────────────────────────── */

void wm_wallpaper_init(wm_wallpaper_t *wp)
{
    if (wp) {
        memset(wp, 0, sizeof(*wp));
    }
}

void wm_wallpaper_free(wm_wallpaper_t *wp)
{
    if (!wp) {
        return;
    }
    free(wp->pixels);
    wp->pixels = NULL;
    wp->width = 0u;
    wp->height = 0u;
}

int wm_wallpaper_parse_mode(const char *name, wm_wallpaper_mode_t *out)
{
    if (!name || !out) {
        return -1;
    }
    if (strcmp(name, "cover") == 0) {
        *out = WM_WALLPAPER_COVER;
        return 0;
    }
    if (strcmp(name, "contain") == 0) {
        *out = WM_WALLPAPER_CONTAIN;
        return 0;
    }
    if (strcmp(name, "stretch") == 0) {
        *out = WM_WALLPAPER_STRETCH;
        return 0;
    }
    if (strcmp(name, "center") == 0) {
        *out = WM_WALLPAPER_CENTER;
        return 0;
    }
    return -1;
}

int wm_wallpaper_decode_mem(const uint8_t *data, size_t len,
                            uint32_t **out_pixels,
                            uint32_t *out_w, uint32_t *out_h)
{
    if (!data || len < 4u || len > WM_WALLPAPER_MAX_BYTES ||
        !out_pixels || !out_w || !out_h) {
        return -1;
    }
    if (data[0] == 0xFFu && data[1] == 0xD8u) {
        return decode_jpeg(data, len, out_pixels, out_w, out_h);
    }
    if (data[0] == 'B' && data[1] == 'M') {
        return decode_bmp(data, len, out_pixels, out_w, out_h);
    }
    if (data[0] == 'P' && data[1] == '6') {
        return decode_ppm(data, len, out_pixels, out_w, out_h);
    }
    return -1;
}

int wm_wallpaper_load_mem(wm_wallpaper_t *wp,
                          const uint8_t *data, size_t len,
                          uint32_t dst_w, uint32_t dst_h,
                          wm_wallpaper_mode_t mode,
                          uint32_t fallback_color)
{
    if (!wp || !valid_dims(dst_w, dst_h)) {
        return -1;
    }
    uint32_t *decoded = NULL;
    uint32_t sw = 0u, sh = 0u;
    if (wm_wallpaper_decode_mem(data, len, &decoded, &sw, &sh) != 0) {
        return -1;
    }
    uint32_t *fitted = fit_wallpaper(decoded, sw, sh, dst_w, dst_h, mode, fallback_color);
    free(decoded);
    if (!fitted) {
        return -1;
    }
    free(wp->pixels);
    wp->pixels = fitted;
    wp->width = dst_w;
    wp->height = dst_h;
    return 0;
}

int wm_wallpaper_load_file(wm_wallpaper_t *wp,
                           const char *path,
                           uint32_t dst_w, uint32_t dst_h,
                           wm_wallpaper_mode_t mode,
                           uint32_t fallback_color)
{
    if (!wp || !path || path[0] == '\0' || !valid_dims(dst_w, dst_h)) {
        return -1;
    }
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        return -1;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size <= 0 ||
        (uint64_t)st.st_size > (uint64_t)WM_WALLPAPER_MAX_BYTES) {
        close(fd);
        return -1;
    }
    size_t fsize = (size_t)st.st_size;
    uint8_t *buf = (uint8_t *)malloc(fsize);
    if (!buf) {
        close(fd);
        return -1;
    }
    size_t got = 0u;
    while (got < fsize) {
        ssize_t n = read(fd, buf + got, fsize - got);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            free(buf);
            close(fd);
            return -1;
        }
        if (n == 0) {
            break;
        }
        got += (size_t)n;
    }
    close(fd);
    if (got != fsize) {
        free(buf);
        return -1;
    }

    uint32_t *decoded = NULL;
    uint32_t sw = 0u, sh = 0u;
    int rc = wm_wallpaper_decode_mem(buf, fsize, &decoded, &sw, &sh);
    free(buf);
    if (rc != 0) {
        return -1;
    }
    uint32_t *fitted = fit_wallpaper(decoded, sw, sh, dst_w, dst_h, mode, fallback_color);
    free(decoded);
    if (!fitted) {
        return -1;
    }
    free(wp->pixels);
    wp->pixels = fitted;
    wp->width = dst_w;
    wp->height = dst_h;
    return 0;
}
