#include <gui/gui_platform.h>
#include <gui/gui_resource.h>
#include <gui_font_private.h>
#include <gui_input_private.h>
#include <gui_platform_private.h>
#include <gui_pool_private.h>
#include <gui_resource_private.h>
#include <gui_render_private.h>
#include <gui_tick.h>
#include <gui_widget_private.h>
#include <gfx.h>
#include <wm/wm_scale.h>
#include "gfx_client_policy.h"
#include <uapi/fb.h>

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

static gui_platform_t *g_active_platform = NULL;

/* ── 平台内部辅助 ─────────────────────────────────────────────────── */

bool gui_platform_alive(const gui_platform_t *platform)
{
    if (!platform) {
        return false;
    }
    return platform->terminal_status == GUI_STATUS_OK;
}

bool gui_platform_input_attached(const gui_platform_t *platform)
{
    if (!platform) {
        return false;
    }
    return platform->input != NULL;
}

void gui_platform_attach_input(gui_platform_t *platform, gui_input_t *input)
{
    if (!platform) {
        return;
    }
    platform->input = input;
}

void gui_platform_detach_input(gui_platform_t *platform, gui_input_t *input)
{
    if (!platform) {
        return;
    }
    if (platform->input == input) {
        platform->input = NULL;
    }
}

gfx_handle_t *gui_platform_gfx_handle(gui_platform_t *platform)
{
    if (!platform) {
        return NULL;
    }
    return platform->gfx;
}

wm_client_t *gui_platform_wm_client(gui_platform_t *platform)
{
    if (!platform) {
        return NULL;
    }
    return platform->wm_client;
}

/* ── 窗口模式（libwm）事件回调 ────────────────────────────────────── */

static void wm_on_configure(wm_surface_t *surface,
                            const wm_evt_configure_t *ev,
                            void *user_data)
{
    gui_platform_t *p = (gui_platform_t *)user_data;
    if (!p || !ev || surface != p->wm_surface) {
        return;
    }
    p->wm_pending_configure = true;
    p->wm_pending_cfg_serial = ev->serial;
    p->wm_pending_cfg_w = ev->width;
    p->wm_pending_cfg_h = ev->height;
}

static void wm_on_key(wm_surface_t *surface,
                      const wm_evt_key_t *ev,
                      void *user_data)
{
    gui_platform_t *p = (gui_platform_t *)user_data;
    if (!p || !ev || surface != p->wm_surface || !p->input) {
        return;
    }
    gui_input_wm_enqueue_key(p->input, ev->physical_key, ev->modifiers,
                             ev->codepoint, ev->action);
}

static void wm_on_pointer(wm_surface_t *surface,
                          const wm_evt_pointer_t *ev,
                          void *user_data)
{
    gui_platform_t *p = (gui_platform_t *)user_data;
    if (!p || !ev || surface != p->wm_surface || !p->input) {
        return;
    }
    gui_input_wm_enqueue_pointer(p->input, ev->x, ev->y, ev->kind,
                                 ev->buttons, ev->changed_buttons, ev->wheel);
}

static void wm_on_focus(wm_surface_t *surface,
                        const wm_evt_focus_t *ev,
                        void *user_data)
{
    gui_platform_t *p = (gui_platform_t *)user_data;
    if (!p || !ev || surface != p->wm_surface || !p->input) {
        return;
    }
    gui_input_wm_on_focus(p->input, ev->focused != 0u);
}

static void wm_on_close(wm_surface_t *surface, void *user_data)
{
    gui_platform_t *p = (gui_platform_t *)user_data;
    if (!p || surface != p->wm_surface) {
        return;
    }
    p->wm_closed = true;
}

static void wm_on_disconnect(wm_client_t *client, int err, void *user_data)
{
    gui_platform_t *p = (gui_platform_t *)user_data;
    if (!p || client != p->wm_client) {
        return;
    }
    p->wm_closed = true;
    if (p->wm_disconnect_errno == 0) {
        p->wm_disconnect_errno = err ? err : ECONNRESET;
    }
}

static void wm_on_output_scale(wm_client_t *client,
                               const wm_evt_output_scale_t *ev,
                               void *user_data)
{
    gui_platform_t *p = (gui_platform_t *)user_data;
    if (!p || !ev || client != p->wm_client) {
        return;
    }
    p->wm_pending_scale = true;
    p->wm_pending_scale_pct = wm_scale_normalize(ev->scale_pct);
}

static const wm_callbacks_t g_wm_callbacks = {
    .on_configure    = wm_on_configure,
    .on_key          = wm_on_key,
    .on_pointer      = wm_on_pointer,
    .on_focus        = wm_on_focus,
    .on_grab_state   = NULL,
    .on_close        = wm_on_close,
    .on_error        = NULL,
    .on_disconnect   = wm_on_disconnect,
    .on_output_scale = wm_on_output_scale,
};

int gui_platform_acquire_view(gui_platform_t *platform, bool *acquired_here)
{
    if (!platform) {
        errno = EINVAL;
        return -1;
    }
    if (acquired_here) {
        *acquired_here = false;
    }
    if (!platform->gfx) {
        errno = EINVAL;
        return -1;
    }
    if (platform->acquired) {
        return 0;
    }

    errno = 0;
    if (gfx_acquire(platform->gfx) != 0) {
        errno = errno ? errno : EIO;
        return -1;
    }
    platform->acquired = true;
    if (acquired_here) {
        *acquired_here = true;
    }
    return 0;
}

void *gui_platform_pool_alloc(gui_platform_t *platform, size_t size)
{
    if (!platform) {
        errno = EINVAL;
        return NULL;
    }
    return gui_pool_alloc(platform->pool, size);
}

void gui_platform_pool_free(gui_platform_t *platform, void *ptr)
{
    if (!platform) {
        return;
    }
    gui_pool_free(platform->pool, ptr);
}

void gui_platform_pool_stats(const gui_platform_t *platform, gui_pool_stats_t *out)
{
    if (!out) {
        return;
    }
    if (!platform) {
        memset(out, 0, sizeof(*out));
        return;
    }
    gui_pool_get_stats(platform->pool, out);
}

bool gui_platform_checked_mul_size(size_t a, size_t b, size_t *out)
{
#if defined(__has_builtin) && __has_builtin(__builtin_mul_overflow)
    return !__builtin_mul_overflow(a, b, out);
#else
    if (a != 0 && b > SIZE_MAX / a) return false;
    *out = a * b;
    return true;
#endif
}

/* ── 字体回退绑定（gui_resource.h） ───────────────────────────────── */

int gui_font_set_fallback(gui_platform_t *platform, gui_theme_font_t role, gui_font_t *font)
{
    if (!platform) {
        errno = EINVAL;
        return -1;
    }
    if ((unsigned int)role >= GUI_THEME_FONT_COUNT) {
        errno = EINVAL;
        return -1;
    }
    gui_font_t *old = platform->fallback_fonts[role];
    if (old == font) {
        return 0;
    }
    if (font) {
        gui_font_ref_inc(font);
    }
    platform->fallback_fonts[role] = font;
    if (old) {
        gui_font_ref_dec(old);
    }
    gui_platform_mark_full_dirty(platform);
    return 0;
}

/* ── 平台生命周期 ─────────────────────────────────────────────────── */

gui_platform_t *gui_platform_create(const gui_config_t *cfg)
{
    /* 1. 单例检查 */
    if (g_active_platform != NULL) {
        errno = EBUSY;
        return NULL;
    }
    gui_tick_reset();

    gui_mode_t mode = GUI_MODE_ONSCREEN;
    uint32_t req_w = 0;
    uint32_t req_h = 0;
    uint32_t req_lines = 0;

    if (cfg != NULL) {
        mode = cfg->mode;
        req_w = cfg->width;
        req_h = cfg->height;
        req_lines = cfg->buffer_lines;
    }

    if (mode != GUI_MODE_ONSCREEN && mode != GUI_MODE_OFFSCREEN &&
        mode != GUI_MODE_WINDOWED) {
        errno = EINVAL;
        return NULL;
    }

    if (mode == GUI_MODE_ONSCREEN) {
        if (req_w != 0 || req_h != 0) {
            errno = EINVAL;
            return NULL;
        }

        int fb_fd = open("/dev/fb", O_RDONLY);
        if (fb_fd < 0) {
            return NULL;
        }

        struct fb_info fb;
        ssize_t n = read(fb_fd, &fb, sizeof(fb));
        int saved_read_err = errno;
        close(fb_fd);

        if (n < 0) {
            errno = saved_read_err;
            return NULL;
        }
        if ((size_t)n < sizeof(fb) || fb.width == 0 || fb.height == 0 ||
            fb.format != FB_FORMAT_RGB32) {
            errno = EINVAL;
            return NULL;
        }

        req_w = fb.width;
        req_h = fb.height;
    } else {
        if (req_w == 0 || req_h == 0) {
            errno = EINVAL;
            return NULL;
        }
    }

    /* 2. 尺寸与缓冲上限检查 */
    if (req_w > 16383 || req_h > 65535) {
        errno = EOVERFLOW;
        return NULL;
    }

    uint32_t lines = req_lines ? req_lines : 40;
    if (lines > req_h) {
        lines = req_h;
    }
    if (lines > UINT16_MAX) {
        errno = EOVERFLOW;
        return NULL;
    }

    size_t stride = 0;
    if (!gui_platform_checked_mul_size((size_t)req_w, sizeof(uint32_t), &stride)) {
        errno = EOVERFLOW;
        return NULL;
    }

    size_t draw_bytes = 0;
    if (!gui_platform_checked_mul_size(stride, (size_t)lines, &draw_bytes)) {
        errno = EOVERFLOW;
        return NULL;
    }
    if (draw_bytes == 0 || draw_bytes > UINT32_MAX) {
        errno = EOVERFLOW;
        return NULL;
    }

    size_t canvas_bytes = 0;
    if (mode == GUI_MODE_OFFSCREEN || mode == GUI_MODE_WINDOWED) {
        if (!gui_platform_checked_mul_size(stride, (size_t)req_h, &canvas_bytes)) {
            errno = EOVERFLOW;
            return NULL;
        }
        if (canvas_bytes == 0) {
            errno = EOVERFLOW;
            return NULL;
        }
    }

    /* 3. 时钟可用性 */
    uint64_t init_now = 0;
    if (gui_tick_now_ms(&init_now) != 0) {
        return NULL;
    }

    /* 4. 分配平台结构 */
    gui_platform_t *platform = (gui_platform_t *)calloc(1, sizeof(gui_platform_t));
    if (!platform) {
        errno = ENOMEM;
        return NULL;
    }

    platform->mode = mode;
    platform->width = req_w;
    platform->height = req_h;
    platform->scale_pct = WM_SCALE_PCT_100;
    platform->phys_w = req_w;
    platform->phys_h = req_h;
    gui_timing_init(&platform->timing, req_w, req_h);
    platform->buffer_lines = lines;
    platform->pixel_format = GUI_PIXEL_FORMAT_XRGB8888;
    platform->draw_buf = (uint32_t *)MAP_FAILED;
    platform->shadow_canvas = (uint32_t *)MAP_FAILED;

    {
        const char *name = "os01-gfx0";
        if (mode == GUI_MODE_OFFSCREEN) {
            name = "os01-offscreen";
        } else if (mode == GUI_MODE_WINDOWED) {
            name = "os01-wm";
        }
        size_t n = strlen(name);
        if (n >= sizeof(platform->renderer_name)) {
            n = sizeof(platform->renderer_name) - 1;
        }
        memcpy(platform->renderer_name, name, n);
        platform->renderer_name[n] = '\0';
        platform->renderer_version_major = GUI_NATIVE_RENDERER_VERSION_MAJOR;
        platform->renderer_version_minor = GUI_NATIVE_RENDERER_VERSION_MINOR;
        platform->renderer_version_patch = GUI_NATIVE_RENDERER_VERSION_PATCH;
    }

    int saved = 0;

    /* 5. 屏幕模式 gfx 初始化 / 窗口模式 libwm 连接与表面创建 */
    if (mode == GUI_MODE_ONSCREEN) {
        platform->gfx = gfx_open(0, 0, req_w, req_h);
        if (!platform->gfx) {
            saved = errno;
            goto rollback;
        }

        gfx_info_t info = gfx_get_info(platform->gfx);
        if (info.width != req_w || info.height != req_h ||
            info.stride != (uint32_t)stride || info.format != GFX_FORMAT_RGB32) {
            saved = EINVAL;
            goto rollback;
        }
    } else if (mode == GUI_MODE_WINDOWED) {
        const char *sock_path = cfg ? cfg->wm_socket_path : NULL;
        const char *win_title = cfg ? cfg->window_title : NULL;
        uint32_t win_flags = cfg ? cfg->window_flags : 0u;

        platform->wm_client = wm_connect(sock_path, &g_wm_callbacks, platform);
        if (!platform->wm_client) {
            saved = errno ? errno : EIO;
            goto rollback;
        }
        wm_screen_info_t si;
        if (wm_client_get_screen_info(platform->wm_client, &si) == 0) {
            platform->scale_pct = wm_scale_normalize(si.scale_pct);
        }
        platform->phys_w = wm_scale_to_phys_u32(req_w, platform->scale_pct);
        platform->phys_h = wm_scale_to_phys_u32(req_h, platform->scale_pct);
        if (platform->phys_w == 0u || platform->phys_h == 0u ||
            platform->phys_w > WM_MAX_SURFACE_DIM || platform->phys_h > WM_MAX_SURFACE_DIM) {
            saved = EOVERFLOW;
            goto rollback;
        }
        size_t phys_stride = 0;
        if (!gui_platform_checked_mul_size((size_t)platform->phys_w, sizeof(uint32_t), &phys_stride) ||
            !gui_platform_checked_mul_size(phys_stride, (size_t)platform->phys_h, &canvas_bytes) ||
            canvas_bytes == 0 || canvas_bytes > WM_MAX_SHM_BYTES) {
            saved = EOVERFLOW;
            goto rollback;
        }
        platform->wm_surface = wm_surface_create_scaled(platform->wm_client,
                                                        req_w, req_h,
                                                        platform->scale_pct,
                                                        win_flags, win_title);
        if (!platform->wm_surface) {
            saved = errno ? errno : EIO;
            goto rollback;
        }
        platform->wm_slot_full_sync[0] = true;
        platform->wm_slot_full_sync[1] = true;
        platform->wm_last_committed_slot = -1;
    }

    /* 6. 分配绘制条带缓冲（窗口模式不需 draw_buf）与影子画布 */
    if (mode != GUI_MODE_WINDOWED) {
        platform->draw_buf = (uint32_t *)mmap(NULL, draw_bytes, PROT_READ | PROT_WRITE,
                                              MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (platform->draw_buf == MAP_FAILED) {
            saved = errno;
            goto rollback;
        }
        platform->draw_buf_bytes = draw_bytes;
    }

    if (mode == GUI_MODE_OFFSCREEN || mode == GUI_MODE_WINDOWED) {
        platform->shadow_canvas = (uint32_t *)mmap(NULL, canvas_bytes, PROT_READ | PROT_WRITE,
                                                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (platform->shadow_canvas == MAP_FAILED) {
            saved = errno;
            goto rollback;
        }
        platform->shadow_canvas_bytes = canvas_bytes;
        memset(platform->shadow_canvas, 0, canvas_bytes);
    }

    /* 7. 初始化 1 MiB 原生内存池 */
    platform->pool = gui_pool_create(GUI_NATIVE_POOL_BYTES);
    if (!platform->pool) {
        saved = errno ? errno : ENOMEM;
        goto rollback;
    }

    /* 8. 建立原生控件注册表 */
    if (gui_widget_registry_init(platform) != 0) {
        saved = errno ? errno : ENOMEM;
        goto rollback;
    }

    /* 首帧标记为全屏脏，确保第一次 step 即绘出壁纸与控件 */
    platform->render_full_dirty = true;
    platform->needs_layout = true;

    g_active_platform = platform;
    return platform;

rollback:
    gui_widget_registry_fini(platform);
    gui_pool_destroy(platform->pool);
    platform->pool = NULL;
    if (platform->shadow_canvas != MAP_FAILED && platform->shadow_canvas_bytes > 0) {
        munmap(platform->shadow_canvas, platform->shadow_canvas_bytes);
        platform->shadow_canvas = (uint32_t *)MAP_FAILED;
    }
    if (platform->draw_buf != MAP_FAILED && platform->draw_buf_bytes > 0) {
        munmap(platform->draw_buf, platform->draw_buf_bytes);
        platform->draw_buf = (uint32_t *)MAP_FAILED;
    }
    if (platform->wm_surface) {
        wm_surface_destroy(platform->wm_surface);
        platform->wm_surface = NULL;
    }
    if (platform->wm_client) {
        wm_disconnect(platform->wm_client);
        platform->wm_client = NULL;
    }
    if (platform->gfx) {
        if (platform->acquired) {
            gfx_release(platform->gfx);
        }
        gfx_close(platform->gfx);
        platform->gfx = NULL;
    }
    free(platform);
    errno = saved;
    return NULL;
}

void gui_platform_destroy(gui_platform_t *platform)
{
    if (!platform) return;

    if (platform->input) {
        gui_input_destroy(platform->input);
    }

    gui_widget_registry_destroy_tree(platform);
    gui_widget_registry_fini(platform);

    for (uint32_t i = 0; i < GUI_THEME_FONT_COUNT; i++) {
        if (platform->fallback_fonts[i]) {
            gui_font_ref_dec(platform->fallback_fonts[i]);
            platform->fallback_fonts[i] = NULL;
        }
    }

    /* WB-4: 必须在销毁原生内存池之前解绑图层并迁出池内表面，避免悬空指针 */
    gui_resource_detach_all(platform);

    gui_pool_destroy(platform->pool);
    platform->pool = NULL;

    if (platform->wm_surface) {
        wm_surface_destroy(platform->wm_surface);
        platform->wm_surface = NULL;
    }
    if (platform->wm_client) {
        wm_disconnect(platform->wm_client);
        platform->wm_client = NULL;
    }
    if (platform->gfx) {
        if (platform->acquired) {
            gfx_release(platform->gfx);
            platform->acquired = false;
        }
        gfx_close(platform->gfx);
        platform->gfx = NULL;
    }

    if (platform->shadow_canvas != MAP_FAILED && platform->shadow_canvas_bytes > 0) {
        munmap(platform->shadow_canvas, platform->shadow_canvas_bytes);
        platform->shadow_canvas = (uint32_t *)MAP_FAILED;
    }
    if (platform->draw_buf != MAP_FAILED && platform->draw_buf_bytes > 0) {
        munmap(platform->draw_buf, platform->draw_buf_bytes);
        platform->draw_buf = (uint32_t *)MAP_FAILED;
    }

    if (g_active_platform == platform) {
        g_active_platform = NULL;
    }
    gui_tick_reset();
    free(platform);
}

uint32_t gui_platform_get_width(const gui_platform_t *platform)
{
    if (!platform) {
        errno = EINVAL;
        return 0;
    }
    return platform->width;
}

uint32_t gui_platform_get_height(const gui_platform_t *platform)
{
    if (!platform) {
        errno = EINVAL;
        return 0;
    }
    return platform->height;
}

gui_mode_t gui_platform_get_mode(const gui_platform_t *platform)
{
    if (!platform) {
        errno = EINVAL;
        return GUI_MODE_ONSCREEN;
    }
    return platform->mode;
}

uint32_t gui_platform_get_scale_pct(const gui_platform_t *platform)
{
    if (!platform) {
        errno = EINVAL;
        return WM_SCALE_PCT_100;
    }
    return platform->scale_pct;
}

uint32_t gui_platform_get_physical_width(const gui_platform_t *platform)
{
    if (!platform) {
        errno = EINVAL;
        return 0;
    }
    return platform->phys_w;
}

uint32_t gui_platform_get_physical_height(const gui_platform_t *platform)
{
    if (!platform) {
        errno = EINVAL;
        return 0;
    }
    return platform->phys_h;
}

int gui_platform_set_scale_pct(gui_platform_t *platform, uint32_t scale_pct)
{
    if (!platform || !wm_scale_is_valid(scale_pct)) {
        errno = EINVAL;
        return -1;
    }
    if (platform->mode == GUI_MODE_WINDOWED) {
        if (!platform->wm_client) {
            errno = ENOTCONN;
            return -1;
        }
        return wm_client_set_scale(platform->wm_client, scale_pct);
    }
    if (scale_pct == platform->scale_pct) {
        return 0;
    }
    if (platform->mode == GUI_MODE_OFFSCREEN) {
        uint32_t new_pw = wm_scale_to_phys_u32(platform->width, scale_pct);
        uint32_t new_ph = wm_scale_to_phys_u32(platform->height, scale_pct);
        if (new_pw == 0u || new_ph == 0u || new_pw > 16383u || new_ph > 65535u) {
            errno = EOVERFLOW;
            return -1;
        }
        size_t stride = 0, new_bytes = 0;
        if (!gui_platform_checked_mul_size((size_t)new_pw, sizeof(uint32_t), &stride) ||
            !gui_platform_checked_mul_size(stride, (size_t)new_ph, &new_bytes) ||
            new_bytes == 0) {
            errno = EOVERFLOW;
            return -1;
        }
        uint32_t *new_canvas = (uint32_t *)mmap(NULL, new_bytes, PROT_READ | PROT_WRITE,
                                                MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (new_canvas == MAP_FAILED) {
            return -1;
        }
        memset(new_canvas, 0, new_bytes);
        if (platform->shadow_canvas != MAP_FAILED && platform->shadow_canvas_bytes > 0) {
            munmap(platform->shadow_canvas, platform->shadow_canvas_bytes);
        }
        platform->shadow_canvas = new_canvas;
        platform->shadow_canvas_bytes = new_bytes;
        platform->scale_pct = scale_pct;
        platform->phys_w = new_pw;
        platform->phys_h = new_ph;
        gui_platform_mark_layout_dirty(platform);
        return 0;
    }
    /* GUI_MODE_ONSCREEN: physical display stays fixed, logical viewport adjusts */
    uint32_t new_lw = wm_scale_to_logical_floor_u32(platform->phys_w, scale_pct);
    uint32_t new_lh = wm_scale_to_logical_floor_u32(platform->phys_h, scale_pct);
    if (new_lw == 0u || new_lh == 0u) {
        errno = EINVAL;
        return -1;
    }
    platform->scale_pct = scale_pct;
    platform->width = new_lw;
    platform->height = new_lh;
    if (platform->input) {
        gui_input_on_resize(platform->input, new_lw, new_lh);
    }
    gui_platform_mark_layout_dirty(platform);
    return 0;
}

uint32_t gui_platform_get_pixel(const gui_platform_t *platform, uint32_t x, uint32_t y)
{
    if (!platform || platform->mode != GUI_MODE_OFFSCREEN) {
        errno = EINVAL;
        return 0xFFFFFFFFu;
    }
    if (x >= platform->phys_w || y >= platform->phys_h) {
        errno = EINVAL;
        return 0xFFFFFFFFu;
    }
    size_t offset = (size_t)y * (size_t)platform->phys_w + (size_t)x;
    return platform->shadow_canvas[offset] & 0x00FFFFFFu;
}

int gui_platform_get_stats(gui_platform_t *platform, gui_platform_stats_t *out)
{
    if (!out) {
        errno = EINVAL;
        return -1;
    }
    memset(out, 0, sizeof(*out));

    if (!platform || !platform->registry) {
        errno = EINVAL;
        return -1;
    }

    out->format = platform->pixel_format;
    out->width = platform->width;
    out->height = platform->height;
    out->widget_count = (uint32_t)platform->stat_widgets_live;

    gui_pool_stats_t pstats;
    gui_pool_get_stats(platform->pool, &pstats);
    out->pool_total = pstats.total;
    out->pool_used = pstats.used;
    out->pool_max_used = pstats.max_used;

    out->registry_bytes = (uint64_t)sizeof(gui_widget_registry_t);

    memcpy(out->renderer_name, platform->renderer_name, sizeof(out->renderer_name));
    out->renderer_name[sizeof(out->renderer_name) - 1] = '\0';
    out->renderer_version_major = platform->renderer_version_major;
    out->renderer_version_minor = platform->renderer_version_minor;
    out->renderer_version_patch = platform->renderer_version_patch;
    return 0;
}

const char *gui_platform_status_reason(gui_status_t status)
{
    switch (status) {
    case GUI_STATUS_OK:              return gfx_client_verdict_reason(GFX_CLIENT_OK);
    case GUI_STATUS_EAGAIN:          return gfx_client_verdict_reason(GFX_CLIENT_RETRY);
    case GUI_STATUS_LOST_OWNERSHIP:  return gfx_client_verdict_reason(GFX_CLIENT_LOST_OWNERSHIP);
    case GUI_STATUS_DISPLAY_CHANGED: return gfx_client_verdict_reason(GFX_CLIENT_DISPLAY_CHANGED);
    case GUI_STATUS_CLOSED:          return "window closed";
    case GUI_STATUS_ERROR:           return gfx_client_verdict_reason(GFX_CLIENT_FATAL);
    }
    return gfx_client_verdict_reason(GFX_CLIENT_FATAL);
}

static gui_status_t enter_terminal_state(gui_platform_t *platform, gui_status_t status, int err)
{
    int saved_errno = err;
    if (platform->input) {
        gui_input_stop(platform->input, saved_errno);
    }
    if (platform->wm_surface) {
        wm_surface_destroy(platform->wm_surface);
        platform->wm_surface = NULL;
    }
    if (platform->wm_client) {
        wm_disconnect(platform->wm_client);
        platform->wm_client = NULL;
    }
    if (platform->gfx) {
        if (platform->acquired) {
            gfx_release(platform->gfx);
            platform->acquired = false;
        }
        gfx_close(platform->gfx);
        platform->gfx = NULL;
    }
    platform->pending_present = false;
    platform->retry_deadline_ms = 0;
    platform->dirty_count = 0;
    platform->dirty_overflow = false;
    platform->terminal_status = status;
    platform->terminal_errno = saved_errno;
    errno = saved_errno;
    return status;
}

static gui_status_t compute_wait_and_return(gui_platform_t *platform, gui_status_t status,
                                            uint32_t input_delay_ms, uint32_t *out_next_delay_ms)
{
    uint64_t now = 0;
    if (gui_tick_now_ms(&now) != 0) {
        return enter_terminal_state(platform, GUI_STATUS_ERROR, errno);
    }

    uint32_t wait_ms = 100;
    if (input_delay_ms != UINT32_MAX && input_delay_ms < wait_ms) {
        wait_ms = input_delay_ms;
    }

    if (platform->pending_present && platform->retry_deadline_ms != 0) {
        if (now >= platform->retry_deadline_ms) {
            wait_ms = 0;
        } else {
            uint64_t rem = platform->retry_deadline_ms - now;
            uint32_t rem_ms = rem > 100 ? 100 : (uint32_t)rem;
            if (rem_ms < wait_ms) {
                wait_ms = rem_ms;
            }
        }
    }

    if (out_next_delay_ms) {
        *out_next_delay_ms = wait_ms;
    }
    return status;
}

static gui_status_t platform_step_body(gui_platform_t *platform, uint32_t *out_next_delay_ms);

gui_status_t gui_platform_step(gui_platform_t *platform, uint32_t *out_next_delay_ms)
{
    if (!platform) {
        if (out_next_delay_ms) {
            *out_next_delay_ms = 100;
        }
        errno = EINVAL;
        return GUI_STATUS_ERROR;
    }

    if (platform->step_depth > 0) {
        errno = EBUSY;
        return GUI_STATUS_ERROR;
    }

    if (platform->terminal_status != GUI_STATUS_OK) {
        errno = platform->terminal_errno;
        return platform->terminal_status;
    }

    platform->step_depth++;
    gui_status_t status = platform_step_body(platform, out_next_delay_ms);
    platform->step_depth--;

    platform->stat_steps++;
    if (status == GUI_STATUS_OK && out_next_delay_ms) {
        platform->stat_last_delay_ms = *out_next_delay_ms;
    }
    return status;
}

static void wm_copy_rect(uint32_t *dst, uint32_t dst_stride_px,
                         const uint32_t *src, uint32_t width, uint32_t height,
                         const gfx_rect_t *r)
{
    if (!dst || !src || !r || r->w == 0 || r->h == 0) {
        return;
    }
    if (r->x >= width || r->y >= height) {
        return;
    }
    uint32_t cw = r->w;
    uint32_t ch = r->h;
    if (cw > width - r->x) cw = width - r->x;
    if (ch > height - r->y) ch = height - r->y;
    for (uint32_t row = 0; row < ch; row++) {
        uint32_t y = r->y + row;
        memcpy(dst + (size_t)y * (size_t)dst_stride_px + (size_t)r->x,
               src + (size_t)y * (size_t)width + (size_t)r->x,
               (size_t)cw * sizeof(uint32_t));
    }
}

static int wm_apply_pending_configure(gui_platform_t *platform)
{
    bool had_cfg = platform->wm_pending_configure;
    bool had_scale = platform->wm_pending_scale;
    if (!had_cfg && !had_scale) {
        return 0;
    }
    platform->wm_pending_configure = false;
    platform->wm_pending_scale = false;

    uint32_t serial = platform->wm_pending_cfg_serial;
    uint32_t target_w = (had_cfg && platform->wm_pending_cfg_w > 0)
                            ? platform->wm_pending_cfg_w : platform->width;
    uint32_t target_h = (had_cfg && platform->wm_pending_cfg_h > 0)
                            ? platform->wm_pending_cfg_h : platform->height;
    uint32_t target_scale = had_scale
                            ? wm_scale_normalize(platform->wm_pending_scale_pct)
                            : platform->scale_pct;

    uint32_t new_phys_w = wm_scale_to_phys_u32(target_w, target_scale);
    uint32_t new_phys_h = wm_scale_to_phys_u32(target_h, target_scale);

    bool geom_changed = (target_w != platform->width || target_h != platform->height ||
                         new_phys_w != platform->phys_w || new_phys_h != platform->phys_h);
    bool scale_changed = (target_scale != platform->scale_pct);

    if (geom_changed || scale_changed) {
        if (new_phys_w == 0 || new_phys_h == 0 ||
            new_phys_w > WM_MAX_SURFACE_DIM || new_phys_h > WM_MAX_SURFACE_DIM) {
            errno = EINVAL;
            return -1;
        }
        size_t stride = 0;
        size_t new_bytes = 0;
        if (!gui_platform_checked_mul_size((size_t)new_phys_w, sizeof(uint32_t), &stride) ||
            !gui_platform_checked_mul_size(stride, (size_t)new_phys_h, &new_bytes) ||
            new_bytes == 0 || new_bytes > WM_MAX_SHM_BYTES) {
            errno = EOVERFLOW;
            return -1;
        }

        if (new_phys_w != platform->phys_w || new_phys_h != platform->phys_h) {
            uint32_t *new_canvas = (uint32_t *)mmap(NULL, new_bytes, PROT_READ | PROT_WRITE,
                                                    MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (new_canvas == MAP_FAILED) {
                return -1;
            }

            if (wm_surface_resize(platform->wm_surface, new_phys_w, new_phys_h) != 0) {
                int saved = errno;
                munmap(new_canvas, new_bytes);
                errno = saved ? saved : EIO;
                return -1;
            }

            memset(new_canvas, 0, new_bytes);
            if (platform->shadow_canvas != MAP_FAILED && platform->shadow_canvas_bytes > 0) {
                munmap(platform->shadow_canvas, platform->shadow_canvas_bytes);
            }
            platform->shadow_canvas = new_canvas;
            platform->shadow_canvas_bytes = new_bytes;
        }

        if (scale_changed) {
            if (wm_surface_set_buffer_scale(platform->wm_surface, target_scale) != 0) {
                return -1;
            }
        }

        platform->width = target_w;
        platform->height = target_h;
        platform->scale_pct = target_scale;
        platform->phys_w = new_phys_w;
        platform->phys_h = new_phys_h;
        gui_timing_on_resize(&platform->timing, target_w, target_h);

        if (platform->input) {
            gui_input_on_resize(platform->input, target_w, target_h);
        }

        platform->wm_slot_full_sync[0] = true;
        platform->wm_slot_full_sync[1] = true;
        platform->wm_last_committed_slot = -1;
        platform->wm_prev_dirty_count = 0;
        platform->wm_prev_dirty_full = false;
        platform->dirty_count = 0;
        platform->dirty_overflow = false;
        gui_platform_mark_layout_dirty(platform);
    }

    if (had_cfg) {
        if (wm_surface_ack_configure(platform->wm_surface, serial) != 0) {
            return -1;
        }
    }
    return 0;
}

static gui_status_t platform_step_body(gui_platform_t *platform, uint32_t *out_next_delay_ms)
{
    if (platform->terminal_status != GUI_STATUS_OK) {
        errno = platform->terminal_errno;
        return platform->terminal_status;
    }

    if (gui_tick_error() != 0) {
        int err = gui_tick_error();
        return enter_terminal_state(platform, GUI_STATUS_ERROR, err);
    }

    if (platform->mode == GUI_MODE_WINDOWED) {
        if (platform->wm_client && wm_client_dispatch(platform->wm_client) < 0) {
            if (!platform->wm_closed) {
                platform->wm_closed = true;
                platform->wm_disconnect_errno = errno ? errno : EIO;
            }
        }
        if (platform->wm_closed) {
            return enter_terminal_state(platform, GUI_STATUS_CLOSED,
                                        platform->wm_disconnect_errno);
        }
        if (wm_apply_pending_configure(platform) != 0) {
            return enter_terminal_state(platform, GUI_STATUS_ERROR,
                                        errno ? errno : EIO);
        }
    }

    uint64_t t_step_ns = 0;
    if (gui_tick_now_ns(&t_step_ns) != 0) {
        return enter_terminal_state(platform, GUI_STATUS_ERROR, errno);
    }
    uint64_t t_before = t_step_ns / 1000000ULL;

    uint32_t input_delay_ms = UINT32_MAX;
    if (platform->input) {
        gui_status_t input_status = gui_input_advance(platform->input, t_before, &input_delay_ms);
        if (input_status != GUI_STATUS_OK) {
            int err = errno ? errno : EIO;
            return enter_terminal_state(platform, input_status, err);
        }
    }

    if (platform->input) {
        gui_input_focus_refresh(platform->input);
    }

    /* 原生布局与光栅化 */
    gui_render_frame(platform);

    if (gui_tick_error() != 0) {
        int err = gui_tick_error();
        return enter_terminal_state(platform, GUI_STATUS_ERROR, err);
    }
    if (platform->flush_error != 0) {
        int err = platform->flush_error;
        return enter_terminal_state(platform, GUI_STATUS_ERROR, err);
    }

    if (platform->mode == GUI_MODE_OFFSCREEN) {
        if (platform->step_timing.rendered) {
            gui_frame_sample_t sample;
            memset(&sample, 0, sizeof(sample));
            sample.layout_ns = platform->step_timing.layout_ns;
            sample.draw_ns = platform->step_timing.draw_ns;
            sample.total_ns = gui_timing_sat_add(sample.layout_ns, sample.draw_ns);
            sample.upload_bytes = platform->step_timing.upload_bytes;
            sample.dirty_rects = platform->step_timing.dirty_rects;
            sample.full_frame = platform->step_timing.full_frame;
            gui_timing_record(&platform->timing, &sample);
        }
        platform->pending_present = false;
        return compute_wait_and_return(platform, GUI_STATUS_OK, input_delay_ms, out_next_delay_ms);
    }

    if (platform->mode == GUI_MODE_WINDOWED) {
        gui_status_t wstatus = GUI_STATUS_OK;
        if (platform->pending_present) {
            wm_buffer_t buf;
            memset(&buf, 0, sizeof(buf));
            errno = 0;
            uint64_t t_acq0 = 0, t_acq1 = 0;
            bool has_acq0 = (gui_tick_now_ns(&t_acq0) == 0);
            uint64_t present_ns = 0;
            uint64_t blit_ns = 0;
            uint64_t copy_bytes = 0;
            if (wm_surface_acquire_buffer(platform->wm_surface, &buf) != 0) {
                int err = errno ? errno : EIO;
                if (has_acq0 && gui_tick_now_ns(&t_acq1) == 0) {
                    present_ns = gui_timing_delta_ns(t_acq0, t_acq1);
                }
                if (err == EAGAIN) {
                    wstatus = GUI_STATUS_EAGAIN;
                    gui_frame_sample_t sample;
                    memset(&sample, 0, sizeof(sample));
                    sample.layout_ns = platform->step_timing.layout_ns;
                    sample.draw_ns = platform->step_timing.draw_ns;
                    sample.present_ns = present_ns;
                    sample.total_ns = gui_timing_sat_add(
                        gui_timing_sat_add(sample.layout_ns, sample.draw_ns),
                        sample.present_ns);
                    sample.dirty_rects = platform->step_timing.rendered
                        ? platform->step_timing.dirty_rects
                        : (platform->dirty_overflow || platform->dirty_count == 0u ? 1u : platform->dirty_count);
                    sample.full_frame = platform->step_timing.rendered
                        ? platform->step_timing.full_frame
                        : ((platform->dirty_overflow || platform->dirty_count == 0u) ? 1u : 0u);
                    sample.present_retried = 1u;
                    gui_timing_record(&platform->timing, &sample);
                } else {
                    return enter_terminal_state(platform, GUI_STATUS_ERROR, err);
                }
            } else {
                if (has_acq0 && gui_tick_now_ns(&t_acq1) == 0) {
                    present_ns = gui_timing_delta_ns(t_acq0, t_acq1);
                }
                uint32_t slot = buf.buffer_id & 1u;
                if ((int)slot == platform->wm_last_committed_slot) {
                    platform->wm_slot_full_sync[1u - slot] = true;
                }

                uint32_t dst_stride_px = buf.stride / 4u;
                bool full_copy = platform->wm_slot_full_sync[slot] ||
                                 platform->dirty_overflow ||
                                 platform->wm_prev_dirty_full ||
                                 platform->dirty_count == 0u;
                uint64_t t_blit0 = 0, t_blit1 = 0;
                bool has_blit0 = (gui_tick_now_ns(&t_blit0) == 0);
                if (full_copy) {
                    gfx_rect_t full = { 0, 0, platform->phys_w, platform->phys_h };
                    wm_copy_rect(buf.pixels, dst_stride_px,
                                 platform->shadow_canvas,
                                 platform->phys_w, platform->phys_h, &full);
                    copy_bytes = (uint64_t)platform->phys_w * (uint64_t)platform->phys_h * 4ULL;
                } else {
                    for (uint32_t i = 0; i < platform->wm_prev_dirty_count; i++) {
                        wm_copy_rect(buf.pixels, dst_stride_px,
                                     platform->shadow_canvas,
                                     platform->phys_w, platform->phys_h,
                                     &platform->wm_prev_dirty[i]);
                        copy_bytes = gui_timing_sat_add(copy_bytes,
                            (uint64_t)platform->wm_prev_dirty[i].w *
                            (uint64_t)platform->wm_prev_dirty[i].h * 4ULL);
                    }
                    for (uint32_t i = 0; i < platform->dirty_count; i++) {
                        wm_copy_rect(buf.pixels, dst_stride_px,
                                     platform->shadow_canvas,
                                     platform->phys_w, platform->phys_h,
                                     &platform->dirty_rects[i]);
                        copy_bytes = gui_timing_sat_add(copy_bytes,
                            (uint64_t)platform->dirty_rects[i].w *
                            (uint64_t)platform->dirty_rects[i].h * 4ULL);
                    }
                }
                if (has_blit0 && gui_tick_now_ns(&t_blit1) == 0) {
                    blit_ns = gui_timing_delta_ns(t_blit0, t_blit1);
                }

                uint64_t t_com0 = 0, t_com1 = 0;
                bool has_com0 = (gui_tick_now_ns(&t_com0) == 0);
                int drc;
                uint32_t commit_rects = 1u;
                uint8_t commit_full = 1u;
                if (platform->dirty_overflow || platform->dirty_count == 0u) {
                    wm_rect_t full = { 0, 0, platform->phys_w, platform->phys_h };
                    drc = wm_surface_damage(platform->wm_surface, &full, 1u);
                } else {
                    wm_rect_t wrects[GUI_DIRTY_MAX];
                    for (uint32_t i = 0; i < platform->dirty_count; i++) {
                        wrects[i].x = platform->dirty_rects[i].x;
                        wrects[i].y = platform->dirty_rects[i].y;
                        wrects[i].w = platform->dirty_rects[i].w;
                        wrects[i].h = platform->dirty_rects[i].h;
                    }
                    drc = wm_surface_damage(platform->wm_surface, wrects,
                                            platform->dirty_count);
                    commit_rects = platform->dirty_count;
                    commit_full = 0u;
                }

                if (drc != 0 || wm_surface_commit(platform->wm_surface, &buf) != 0) {
                    int err = errno ? errno : EIO;
                    return enter_terminal_state(platform, GUI_STATUS_ERROR, err);
                }
                if (has_com0 && gui_tick_now_ns(&t_com1) == 0) {
                    present_ns = gui_timing_sat_add(present_ns, gui_timing_delta_ns(t_com0, t_com1));
                }

                gui_frame_sample_t sample;
                memset(&sample, 0, sizeof(sample));
                sample.layout_ns = platform->step_timing.layout_ns;
                sample.draw_ns = platform->step_timing.draw_ns;
                sample.blit_ns = blit_ns;
                sample.present_ns = present_ns;
                sample.total_ns = gui_timing_sat_add(
                    gui_timing_sat_add(sample.layout_ns, sample.draw_ns),
                    gui_timing_sat_add(sample.blit_ns, sample.present_ns));
                sample.upload_bytes = copy_bytes;
                sample.dirty_rects = commit_rects;
                sample.full_frame = commit_full;
                gui_timing_record(&platform->timing, &sample);

                if (platform->dirty_overflow || platform->dirty_count == 0u) {
                    platform->wm_prev_dirty_full = true;
                    platform->wm_prev_dirty_count = 0;
                } else {
                    platform->wm_prev_dirty_full = false;
                    platform->wm_prev_dirty_count = platform->dirty_count;
                    memcpy(platform->wm_prev_dirty, platform->dirty_rects,
                           platform->dirty_count * sizeof(gfx_rect_t));
                }
                platform->wm_slot_full_sync[slot] = false;
                platform->wm_last_committed_slot = (int)slot;
                platform->pending_present = false;
                platform->dirty_count = 0;
                platform->dirty_overflow = false;
            }
        }

        if (platform->wm_client && wm_client_has_pending_tx(platform->wm_client)) {
            (void)wm_client_flush(platform->wm_client);
        }
        return compute_wait_and_return(platform, wstatus, input_delay_ms, out_next_delay_ms);
    }

    gui_status_t ret_status = GUI_STATUS_OK;

    if (platform->pending_present) {
        uint64_t now = 0;
        if (gui_tick_now_ms(&now) != 0) {
            return enter_terminal_state(platform, GUI_STATUS_ERROR, errno);
        }

        if (platform->retry_deadline_ms != 0 && now < platform->retry_deadline_ms) {
            ret_status = GUI_STATUS_EAGAIN;
        } else {
            if (!platform->acquired) {
                errno = 0;
                if (gfx_acquire(platform->gfx) != 0) {
                    int err = errno ? errno : EIO;
                    return enter_terminal_state(platform, GUI_STATUS_ERROR, err);
                }
                platform->acquired = true;
            }

            uint64_t t_pres0 = 0, t_pres1 = 0;
            bool has_pres0 = (gui_tick_now_ns(&t_pres0) == 0);
            bool full_pres = (platform->dirty_overflow || platform->dirty_count == 0);
            uint32_t pres_rects = full_pres ? 1u : platform->dirty_count;
            uint64_t retry_bytes = 0;
            if (!platform->step_timing.rendered) {
                if (full_pres) {
                    retry_bytes = (uint64_t)platform->phys_w * (uint64_t)platform->phys_h * 4ULL;
                } else {
                    for (uint32_t i = 0; i < platform->dirty_count; i++) {
                        retry_bytes = gui_timing_sat_add(retry_bytes,
                            (uint64_t)platform->dirty_rects[i].w *
                            (uint64_t)platform->dirty_rects[i].h * 4ULL);
                    }
                }
            }

            errno = 0;
            int prc;
            if (full_pres) {
                prc = gfx_present(platform->gfx);
            } else {
                uint32_t completed = 0;
                prc = gfx_present_rects(platform->gfx, platform->dirty_rects,
                                        platform->dirty_count, &completed);
            }
            if (prc == 0) {
                uint64_t present_ns = 0;
                if (has_pres0 && gui_tick_now_ns(&t_pres1) == 0) {
                    present_ns = gui_timing_delta_ns(t_pres0, t_pres1);
                }
                gui_frame_sample_t sample;
                memset(&sample, 0, sizeof(sample));
                sample.layout_ns = platform->step_timing.layout_ns;
                sample.draw_ns = platform->step_timing.draw_ns;
                sample.blit_ns = platform->step_timing.blit_ns;
                sample.present_ns = present_ns;
                sample.total_ns = gui_timing_sat_add(
                    gui_timing_sat_add(sample.layout_ns, sample.draw_ns),
                    gui_timing_sat_add(sample.blit_ns, sample.present_ns));
                sample.upload_bytes = platform->step_timing.rendered
                    ? platform->step_timing.upload_bytes : retry_bytes;
                sample.dirty_rects = platform->step_timing.rendered
                    ? platform->step_timing.dirty_rects : pres_rects;
                sample.full_frame = platform->step_timing.rendered
                    ? platform->step_timing.full_frame : (full_pres ? 1u : 0u);
                gui_timing_record(&platform->timing, &sample);

                platform->pending_present = false;
                platform->retry_deadline_ms = 0;
                platform->dirty_count = 0;
                platform->dirty_overflow = false;
                ret_status = GUI_STATUS_OK;
            } else {
                int err = errno ? errno : EIO;
                gfx_client_verdict_t verdict = gfx_client_classify(err);
                if (verdict == GFX_CLIENT_RETRY) {
                    uint64_t now_after_ns = 0;
                    if (gui_tick_now_ns(&now_after_ns) != 0) {
                        return enter_terminal_state(platform, GUI_STATUS_ERROR, errno);
                    }
                    uint64_t present_ns = has_pres0
                        ? gui_timing_delta_ns(t_pres0, now_after_ns) : 0ULL;
                    gui_frame_sample_t sample;
                    memset(&sample, 0, sizeof(sample));
                    sample.layout_ns = platform->step_timing.layout_ns;
                    sample.draw_ns = platform->step_timing.draw_ns;
                    sample.blit_ns = platform->step_timing.blit_ns;
                    sample.present_ns = present_ns;
                    sample.total_ns = gui_timing_sat_add(
                        gui_timing_sat_add(sample.layout_ns, sample.draw_ns),
                        gui_timing_sat_add(sample.blit_ns, sample.present_ns));
                    sample.upload_bytes = platform->step_timing.rendered
                        ? platform->step_timing.upload_bytes : retry_bytes;
                    sample.dirty_rects = platform->step_timing.rendered
                        ? platform->step_timing.dirty_rects : pres_rects;
                    sample.full_frame = platform->step_timing.rendered
                        ? platform->step_timing.full_frame : (full_pres ? 1u : 0u);
                    sample.present_retried = 1u;
                    gui_timing_record(&platform->timing, &sample);

                    platform->retry_deadline_ms = (now_after_ns / 1000000ULL) + GFX_CLIENT_RETRY_MS;
                    ret_status = GUI_STATUS_EAGAIN;
                } else if (verdict == GFX_CLIENT_LOST_OWNERSHIP) {
                    return enter_terminal_state(platform, GUI_STATUS_LOST_OWNERSHIP, EACCES);
                } else if (verdict == GFX_CLIENT_DISPLAY_CHANGED) {
                    return enter_terminal_state(platform, GUI_STATUS_DISPLAY_CHANGED, ESTALE);
                } else {
                    return enter_terminal_state(platform, GUI_STATUS_ERROR, err);
                }
            }
        }
    }

    return compute_wait_and_return(platform, ret_status, input_delay_ms, out_next_delay_ms);
}
