#ifndef OS01_WM_WALLPAPER_H
#define OS01_WM_WALLPAPER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WM_DEFAULT_WALLPAPER_PATH "/usr/share/wallpapers/default.jpg"
#define WM_WALLPAPER_MAX_DIM      4096u
#define WM_WALLPAPER_MAX_BYTES    (16u * 1024u * 1024u)

typedef enum wm_wallpaper_mode {
    WM_WALLPAPER_COVER = 0,
    WM_WALLPAPER_CONTAIN,
    WM_WALLPAPER_STRETCH,
    WM_WALLPAPER_CENTER,
} wm_wallpaper_mode_t;

typedef struct wm_wallpaper {
    uint32_t *pixels; /* XRGB8888 (0x00RRGGBB), row-major, stride = width * 4 */
    uint32_t  width;
    uint32_t  height;
} wm_wallpaper_t;

void wm_wallpaper_init(wm_wallpaper_t *wp);
void wm_wallpaper_free(wm_wallpaper_t *wp);

/* Parse "cover", "contain", "stretch", or "center". Returns 0 on success, -1 on unknown. */
int wm_wallpaper_parse_mode(const char *name, wm_wallpaper_mode_t *out);

/*
 * Decode a baseline JPEG, uncompressed 24/32-bit BMP, or binary PPM (P6)
 * image from memory into a newly allocated XRGB8888 buffer (caller frees).
 * Returns 0 on success, -1 on malformed/unsupported input or OOM.
 */
int wm_wallpaper_decode_mem(const uint8_t *data, size_t len,
                            uint32_t **out_pixels,
                            uint32_t *out_w, uint32_t *out_h);

/*
 * Decode from memory and fit/scale into a dst_w x dst_h wallpaper buffer.
 * On failure, leaves *wp untouched and returns -1.
 */
int wm_wallpaper_load_mem(wm_wallpaper_t *wp,
                          const uint8_t *data, size_t len,
                          uint32_t dst_w, uint32_t dst_h,
                          wm_wallpaper_mode_t mode,
                          uint32_t fallback_color);

/*
 * Load a wallpaper image from a filesystem path and fit/scale to dst_w x dst_h.
 * On failure, leaves *wp untouched and returns -1.
 */
int wm_wallpaper_load_file(wm_wallpaper_t *wp,
                           const char *path,
                           uint32_t dst_w, uint32_t dst_h,
                           wm_wallpaper_mode_t mode,
                           uint32_t fallback_color);

#ifdef __cplusplus
}
#endif

#endif /* OS01_WM_WALLPAPER_H */
