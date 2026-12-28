#ifndef _UAPI_FB_H
#define _UAPI_FB_H

#include <stdint.h>
#include <stddef.h>

#ifndef offsetof
#define offsetof(type, member) __builtin_offsetof(type, member)
#endif

#define FB_MAX_MODES 16
#define FB_FORMAT_RGB32 0 /* XRGB8888: 数值0x00RRGGBB，小端字节B,G,R,X */

/* Display backend capability bits (FBIOGET_CAPS / GFX_GET_DISPLAY_CAPS) */
#define FB_CAP_BATCH_FLUSH    (1u << 0)
#define FB_CAP_PAGEFLIP       (1u << 1)
#define FB_CAP_HW_CURSOR      (1u << 2)
#define FB_CAP_DISPLAY_EVENT  (1u << 3)

#define FB_FLUSH_RECTS_MAX    64u
#define FB_CURSOR_MAX_SIZE    64u

struct fb_info {
    uint32_t width, height, stride, bpp, format;
} __attribute__((packed)); /* 20 bytes，旧read ABI不增加字段 */

struct fb_modes_req {
    uint32_t capacity, count, total;
    struct fb_info modes[FB_MAX_MODES];
}; /* 332 bytes，alignment=4 */

struct fb_set_mode_req {
    uint32_t width, height, bpp;
}; /* 12 bytes；bpp=0或32 */

struct fb_state {
    struct fb_info info;
    uint32_t reserved; /* 必须为0 */
    uint64_t generation;
}; /* 32 bytes，generation offset=24 */

struct fb_rect {
    uint32_t x, y, w, h;
}; /* 16 bytes */

struct fb_caps {
    uint32_t flags;
    uint32_t max_cursor_w;
    uint32_t max_cursor_h;
    uint32_t max_flush_rects;
    uint32_t page_count;
    uint32_t reserved;
}; /* 24 bytes */

struct fb_flush_rects_req {
    uint64_t rects;     /* user ptr to struct fb_rect[count] */
    uint32_t count;     /* 1..FB_FLUSH_RECTS_MAX */
    uint32_t y_offset;  /* pixel row offset (0 or active height) */
}; /* 16 bytes */

struct fb_flip_req {
    uint32_t page_index; /* 0 or 1 */
    uint32_t flags;      /* must be 0 */
    uint64_t rects;      /* optional user ptr to struct fb_rect[rect_count] */
    uint32_t rect_count; /* 0 = full page, or 1..FB_FLUSH_RECTS_MAX */
    uint32_t reserved;   /* must be 0 */
}; /* 24 bytes */

struct fb_cursor_image_req {
    uint32_t width;      /* 0 = hide, else 1..FB_CURSOR_MAX_SIZE */
    uint32_t height;     /* 0 = hide, else 1..FB_CURSOR_MAX_SIZE */
    uint32_t hot_x;      /* < width when visible; 0 when hidden */
    uint32_t hot_y;      /* < height when visible; 0 when hidden */
    uint64_t pixels;     /* user ptr to ARGB8888 (width*height*4 bytes) */
    uint32_t flags;      /* must be 0 */
    uint32_t reserved;   /* must be 0 */
}; /* 32 bytes */

struct fb_cursor_move_req {
    int32_t  x;
    int32_t  y;
    uint32_t visible;    /* 0 or 1 */
    uint32_t reserved;   /* must be 0 */
}; /* 16 bytes */

struct fb_display_event {
    uint32_t changed;          /* 1 if host preferred mode changed since last poll */
    uint32_t preferred_width;
    uint32_t preferred_height;
    uint32_t reserved;
    uint64_t event_seq;        /* monotonic event counter */
}; /* 24 bytes */

#define FBIOSURRENDER         0x00004601
#define FBIOGET_MODES         0x00004602
#define FBIOSET_MODE          0x00004603
#define FBIOGET_CURR_MODE     0x00004604
#define FBIOGET_STATE         0x00004605
#define FBIOGET_CAPS          0x00004606
#define FBIOFLUSH_RECTS       0x00004607
#define FBIOFLIP              0x00004608
#define FBIOSET_CURSOR_IMAGE  0x00004609
#define FBIOMOVE_CURSOR       0x0000460A
#define FBIOPOLL_DISPLAY_EVT  0x0000460B

_Static_assert(sizeof(struct fb_info) == 20, "fb_info must be 20 bytes (ABI)");
_Static_assert(sizeof(struct fb_modes_req) == 332, "fb_modes_req must be 332 bytes (ABI)");
_Static_assert(_Alignof(struct fb_modes_req) == 4, "fb_modes_req must have alignment 4 (ABI)");
_Static_assert(sizeof(struct fb_set_mode_req) == 12, "fb_set_mode_req must be 12 bytes (ABI)");
_Static_assert(sizeof(struct fb_state) == 32, "fb_state must be 32 bytes (ABI)");
_Static_assert(offsetof(struct fb_state, generation) == 24, "fb_state generation offset must be 24 (ABI)");
_Static_assert(sizeof(struct fb_rect) == 16, "fb_rect must be 16 bytes (ABI)");
_Static_assert(sizeof(struct fb_caps) == 24, "fb_caps must be 24 bytes (ABI)");
_Static_assert(sizeof(struct fb_flush_rects_req) == 16, "fb_flush_rects_req must be 16 bytes (ABI)");
_Static_assert(offsetof(struct fb_flush_rects_req, count) == 8, "fb_flush_rects_req count offset (ABI)");
_Static_assert(sizeof(struct fb_flip_req) == 24, "fb_flip_req must be 24 bytes (ABI)");
_Static_assert(offsetof(struct fb_flip_req, rects) == 8, "fb_flip_req rects offset (ABI)");
_Static_assert(sizeof(struct fb_cursor_image_req) == 32, "fb_cursor_image_req must be 32 bytes (ABI)");
_Static_assert(offsetof(struct fb_cursor_image_req, pixels) == 16, "fb_cursor_image_req pixels offset (ABI)");
_Static_assert(sizeof(struct fb_cursor_move_req) == 16, "fb_cursor_move_req must be 16 bytes (ABI)");
_Static_assert(sizeof(struct fb_display_event) == 24, "fb_display_event must be 24 bytes (ABI)");
_Static_assert(offsetof(struct fb_display_event, event_seq) == 16, "fb_display_event event_seq offset (ABI)");

#endif /* _UAPI_FB_H */
