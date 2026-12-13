#include <gui/gui_platform.h>
#include <gui/gui_resource.h>
#include <gui_font_private.h>
#include <gui_input_private.h>
#include <gui_platform_private.h>
#include <gui_pool_private.h>
#include <gui_render_private.h>
#include <gui_tick.h>
#include <gui_widget_private.h>
#include <gfx.h>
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

    if (mode != GUI_MODE_ONSCREEN && mode != GUI_MODE_OFFSCREEN) {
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
    if (mode == GUI_MODE_OFFSCREEN) {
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
    platform->buffer_lines = lines;
    platform->pixel_format = GUI_PIXEL_FORMAT_XRGB8888;
    platform->draw_buf = (uint32_t *)MAP_FAILED;
    platform->shadow_canvas = (uint32_t *)MAP_FAILED;

    {
        static const char *const renderer_names[2] = { "os01-gfx0", "os01-offscreen" };
        const char *name = renderer_names[mode == GUI_MODE_OFFSCREEN ? 1 : 0];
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

    /* 5. 屏幕模式 gfx 初始化 */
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
    }

    /* 6. 分配绘制条带缓冲与离屏影子画布 */
    platform->draw_buf = (uint32_t *)mmap(NULL, draw_bytes, PROT_READ | PROT_WRITE,
                                          MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (platform->draw_buf == MAP_FAILED) {
        saved = errno;
        goto rollback;
    }
    platform->draw_buf_bytes = draw_bytes;

    if (mode == GUI_MODE_OFFSCREEN) {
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

    gui_pool_destroy(platform->pool);
    platform->pool = NULL;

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

uint32_t gui_platform_get_pixel(const gui_platform_t *platform, uint32_t x, uint32_t y)
{
    if (!platform || platform->mode != GUI_MODE_OFFSCREEN) {
        errno = EINVAL;
        return 0xFFFFFFFFu;
    }
    if (x >= platform->width || y >= platform->height) {
        errno = EINVAL;
        return 0xFFFFFFFFu;
    }
    size_t offset = (size_t)y * (size_t)platform->width + (size_t)x;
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

    uint64_t t_before = 0;
    if (gui_tick_now_ms(&t_before) != 0) {
        return enter_terminal_state(platform, GUI_STATUS_ERROR, errno);
    }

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
        platform->pending_present = false;
        return compute_wait_and_return(platform, GUI_STATUS_OK, input_delay_ms, out_next_delay_ms);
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

            errno = 0;
            int prc;
            if (platform->dirty_overflow || platform->dirty_count == 0) {
                prc = gfx_present(platform->gfx);
            } else {
                uint32_t completed = 0;
                prc = gfx_present_rects(platform->gfx, platform->dirty_rects,
                                        platform->dirty_count, &completed);
            }
            if (prc == 0) {
                platform->pending_present = false;
                platform->retry_deadline_ms = 0;
                platform->dirty_count = 0;
                platform->dirty_overflow = false;
                ret_status = GUI_STATUS_OK;
            } else {
                int err = errno ? errno : EIO;
                gfx_client_verdict_t verdict = gfx_client_classify(err);
                if (verdict == GFX_CLIENT_RETRY) {
                    uint64_t now_after = 0;
                    if (gui_tick_now_ms(&now_after) != 0) {
                        return enter_terminal_state(platform, GUI_STATUS_ERROR, errno);
                    }
                    platform->retry_deadline_ms = now_after + GFX_CLIENT_RETRY_MS;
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
