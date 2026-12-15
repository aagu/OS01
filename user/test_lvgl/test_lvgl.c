/* user/test_lvgl/test_lvgl.c — Native libgui graphical showcase & compatibility smoke test */

#include <gui/gui.h>

#include <errno.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static int32_t btn_sample_x = 100;
static int32_t btn_sample_y = 80;
static gui_widget_t showcase_label = GUI_WIDGET_NONE;

static int get_monotonic_ms(uint64_t *out_ms)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return -1;
    }
    *out_ms = (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
    return 0;
}

#define TEST_ASSERT(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "ASSERTION FAILED (%s:%d): %s\n", __FILE__, __LINE__, #cond); \
        ret = 1; \
        goto cleanup; \
    } \
} while (0)

static int handle_terminal_status(gui_status_t status, int *ret)
{
    if (status != GUI_STATUS_LOST_OWNERSHIP &&
        status != GUI_STATUS_DISPLAY_CHANGED &&
        status != GUI_STATUS_ERROR) {
        return 0;
    }
    fprintf(stderr, "[test_lvgl] %s (errno=%d); exiting\n",
            gui_platform_status_reason(status), errno);
    *ret = 1;
    return 1;
}

static gui_widget_t build_showcase_ui(gui_platform_t *platform, uint32_t w, uint32_t h)
{
    gui_widget_t root = GUI_WIDGET_NONE;
    if (gui_widget_create(platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root) != 0) {
        return GUI_WIDGET_NONE;
    }

    gui_geometry_t root_geom = { 0, 0, GUI_SIZE_PX(w), GUI_SIZE_PX(h) };
    gui_widget_set_geometry(platform, root, &root_geom);

    gui_appearance_t root_app = {
        .variant = GUI_VARIANT_PANEL,
        .bg_role = GUI_COLOR_SURFACE,
        .text_role = GUI_COLOR_ON_SURFACE,
        .border_role = GUI_COLOR_OUTLINE_VARIANT,
        .font = GUI_THEME_FONT_BODY,
        .radius = GUI_THEME_RADIUS_SM,
        .elevation = GUI_THEME_ELEVATION_0,
        .filled = true,
        .rounded = false,
        .bordered = false,
    };
    gui_widget_set_appearance(platform, root, &root_app);

    /* Primary blue button covering x in [60, 260), y in [60, 120) */
    gui_widget_t btn = GUI_WIDGET_NONE;
    if (gui_widget_create(platform, root, GUI_WIDGET_BUTTON, &btn) != 0) {
        return GUI_WIDGET_NONE;
    }
    gui_geometry_t btn_geom = { 60, 60, GUI_SIZE_PX(200), GUI_SIZE_PX(60) };
    gui_widget_set_geometry(platform, btn, &btn_geom);
    gui_widget_t btn_lbl = GUI_WIDGET_NONE;
    if (gui_widget_create(platform, btn, GUI_WIDGET_LABEL, &btn_lbl) == 0) {
        gui_geometry_t lbl_geom = { 12, 18, GUI_SIZE_PX(176), GUI_SIZE_PX(24) };
        gui_widget_set_geometry(platform, btn_lbl, &lbl_geom);
        gui_widget_set_text(platform, btn_lbl, "OS01 Native GUI");
        showcase_label = btn_lbl;
    }
    btn_sample_x = 70;
    btn_sample_y = 65;

    if (w >= 640 && h >= 480) {
        gui_widget_t hdr = GUI_WIDGET_NONE;
        if (gui_widget_create(platform, root, GUI_WIDGET_LABEL, &hdr) == 0) {
            gui_geometry_t g = { 60, 20, GUI_SIZE_PX(w - 120), GUI_SIZE_PX(32) };
            gui_widget_set_geometry(platform, hdr, &g);
            gui_widget_set_text(platform, hdr, "OS01 Native libgui Showcase");
        }

        gui_widget_t slider = GUI_WIDGET_NONE;
        if (gui_widget_create(platform, root, GUI_WIDGET_SLIDER, &slider) == 0) {
            gui_geometry_t g = { 60, 150, GUI_SIZE_PX(260), GUI_SIZE_PX(28) };
            gui_widget_set_geometry(platform, slider, &g);
            gui_slider_set_range(platform, slider, 0, 100);
            gui_slider_set_value(platform, slider, 65);
        }

        gui_widget_t input = GUI_WIDGET_NONE;
        if (gui_widget_create(platform, root, GUI_WIDGET_TEXTINPUT, &input) == 0) {
            gui_geometry_t g = { 60, 200, GUI_SIZE_PX(260), GUI_SIZE_PX(40) };
            gui_widget_set_geometry(platform, input, &g);
            gui_widget_set_text(platform, input, "Native A8 Font Engine");
        }
    }

    return btn;
}

int main(int argc, char **argv)
{
    int ret = 0;
    gui_platform_t *platform = NULL;

    uint64_t app_start_ms = 0;
    if (get_monotonic_ms(&app_start_ms) != 0) {
        fprintf(stderr, "[test_lvgl] clock_gettime failed at startup\n");
        return 1;
    }

    bool wait_mode = false;
    bool watch_display = false;
    bool smoke_mode = false;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--smoke") == 0 || strcmp(argv[i], "smoke") == 0) {
            smoke_mode = true;
        } else if (strcmp(argv[i], "--watch-display") == 0) {
            watch_display = true;
        } else if (strcmp(argv[i], "-w") == 0 || strcmp(argv[i], "wait") == 0 ||
                   strcmp(argv[i], "--wait") == 0 || strcmp(argv[i], "gui") == 0) {
            wait_mode = true;
        }
    }

    if (smoke_mode) {
        printf("[test_lvgl] Starting native libgui smoke test...\n");
    } else {
        printf("[test_lvgl] Starting native libgui showcase...\n");
    }

    gui_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    if (smoke_mode) {
        cfg.mode = GUI_MODE_OFFSCREEN;
        cfg.width = 320;
        cfg.height = 240;
        cfg.buffer_lines = 40;
    } else {
        cfg.mode = GUI_MODE_ONSCREEN;
        cfg.width = 0;
        cfg.height = 0;
        cfg.buffer_lines = 40;
    }

    platform = gui_platform_create(&cfg);
    if (!platform) {
        int err = errno;
        if (err == EBUSY) {
            fprintf(stderr, "[test_lvgl] display busy (another GUI active); exiting\n");
        } else {
            fprintf(stderr, "[test_lvgl] gui_platform_create failed (errno=%d): %s\n", err, strerror(err));
        }
        ret = 1;
        goto cleanup;
    }

    uint32_t screen_w = gui_platform_get_width(platform);
    uint32_t screen_h = gui_platform_get_height(platform);
    gui_widget_t btn = build_showcase_ui(platform, screen_w, screen_h);
    TEST_ASSERT(btn.id != 0);

    uint32_t expect_bg = gui_theme_elevation_surface(GUI_THEME_ELEVATION_0);
    uint32_t expect_btn = 0x000B57D0u;

    if (smoke_mode) {
        bool pixel_assert_passed = false;
        while (1) {
            uint64_t now_ms = 0;
            if (get_monotonic_ms(&now_ms) != 0) {
                fprintf(stderr, "[test_lvgl] monotonic clock error\n");
                ret = 2;
                goto cleanup;
            }
            if (now_ms - app_start_ms >= 1000ULL) {
                fprintf(stderr, "[test_lvgl] smoke test timed out within 1s budget\n");
                ret = 2;
                goto cleanup;
            }

            uint32_t delay_ms = 100;
            gui_status_t status = gui_platform_step(platform, &delay_ms);
            if (status != GUI_STATUS_OK) {
                fprintf(stderr, "[test_lvgl] step failed (status=%d, errno=%d)\n", (int)status, errno);
                ret = 1;
                goto cleanup;
            }

            uint32_t px_bg = gui_platform_get_pixel(platform, 10, 10);
            uint32_t px_btn = gui_platform_get_pixel(platform, (uint32_t)btn_sample_x, (uint32_t)btn_sample_y);
            if (px_bg == expect_bg && px_btn == expect_btn) {
                pixel_assert_passed = true;
                break;
            }

            uint64_t elapsed = now_ms - app_start_ms;
            uint64_t rem = (elapsed < 1000ULL) ? (1000ULL - elapsed) : 0;
            if (delay_ms > rem) delay_ms = (uint32_t)rem;
            int pret = poll(NULL, 0, (int)delay_ms);
            if (pret < 0 && errno != EINTR) {
                fprintf(stderr, "[test_lvgl] poll failed (errno=%d)\n", errno);
                ret = 1;
                goto cleanup;
            }
        }

        if (!pixel_assert_passed) {
            fprintf(stderr, "[test_lvgl] pixel assertions failed\n");
            ret = 1;
            goto cleanup;
        }

        printf("[test_lvgl] Rendering and pixel assertions passed.\n");

        gui_platform_stats_t stats;
        TEST_ASSERT(gui_platform_get_stats(platform, &stats) == 0);
        unsigned used_pct = stats.pool_total > 0
            ? (unsigned)((stats.pool_used * 100ULL) / stats.pool_total) : 0u;
        printf("[test_lvgl] Memory pool: total=%llu, free=%llu, used_pct=%u%%\n",
               (unsigned long long)stats.pool_total,
               (unsigned long long)(stats.pool_total - stats.pool_used),
               used_pct);

        TEST_ASSERT(stats.pool_total >= (1024ULL * 1024ULL - 65536ULL));
        TEST_ASSERT(stats.pool_used > 0 && stats.pool_used < stats.pool_total / 2ULL);

        printf("[TEST PASS] LVGL compatibility smoke test succeeded.\n");
        fflush(stdout);

        ret = 0;
        goto cleanup;
    }

    /* Onscreen mode: render initial frames */
    for (int frame = 0; frame < 5; frame++) {
        uint32_t delay_ms = 20;
        gui_status_t status = gui_platform_step(platform, &delay_ms);
        if (handle_terminal_status(status, &ret)) goto cleanup;
        int pret = poll(NULL, 0, (int)delay_ms);
        if (pret < 0 && errno != EINTR) {
            fprintf(stderr, "[test_lvgl] poll failed (errno=%d)\n", errno);
            ret = 1;
            goto cleanup;
        }
    }

    gui_platform_stats_t stats;
    TEST_ASSERT(gui_platform_get_stats(platform, &stats) == 0);
    unsigned used_pct = stats.pool_total > 0
        ? (unsigned)((stats.pool_used * 100ULL) / stats.pool_total) : 0u;
    printf("[test_lvgl] Memory pool: total=%llu, free=%llu, used_pct=%u%%\n",
           (unsigned long long)stats.pool_total,
           (unsigned long long)(stats.pool_total - stats.pool_used),
           used_pct);

    TEST_ASSERT(stats.pool_total >= (1024ULL * 1024ULL - 65536ULL));
    TEST_ASSERT(stats.pool_used > 0 && stats.pool_used < stats.pool_total / 2ULL);

    printf("[TEST PASS] LVGL compatibility smoke test succeeded.\n");
    fflush(stdout);

    if (wait_mode || watch_display) {
        if (watch_display) {
            printf("[test_lvgl] Watching display changes (stdin unused)...\n");
        } else {
            printf("[test_lvgl] Interactive mode: Press 'q' or ESC to exit...\n");
        }
        uint32_t watch_tick = 0;
        while (1) {
            if (watch_display && showcase_label.id != 0) {
                /* Update the label child: gui_widget_set_text only accepts
                 * LABEL/TEXTINPUT, and a real text change marks layout dirty
                 * so every tick produces a present (and observes ESTALE). */
                gui_widget_set_text(platform, showcase_label,
                                    (watch_tick++ & 1u) ? "OS01 Native GUI" : "OS01 Native GUI ");
            }
            uint32_t delay_ms = 100;
            gui_status_t status = gui_platform_step(platform, &delay_ms);
            if (handle_terminal_status(status, &ret)) goto cleanup;

            struct pollfd pfd = { .fd = STDIN_FILENO, .events = POLLIN, .revents = 0 };
            int pret = watch_display ? poll(NULL, 0, 250)
                                     : poll(&pfd, 1, (int)delay_ms);
            if (pret < 0) {
                if (errno == EINTR) continue;
                fprintf(stderr, "[test_lvgl] poll stdin failed (errno=%d)\n", errno);
                ret = 1;
                goto cleanup;
            }
            if (pret > 0) {
                if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) break;
                if (pfd.revents & POLLIN) {
                    char ch = 0;
                    ssize_t n = read(STDIN_FILENO, &ch, 1);
                    if (n > 0) {
                        if (ch == 'q' || ch == 'Q' || ch == 27 || ch == 3) break;
                    } else if (n == 0) {
                        break;
                    } else if (errno != EINTR && errno != EAGAIN) {
                        break;
                    }
                }
            }
        }
    } else {
        uint64_t hold_start_ms = 0;
        if (get_monotonic_ms(&hold_start_ms) != 0) {
            ret = 1;
            goto cleanup;
        }
        while (1) {
            uint64_t hold_now_ms = 0;
            if (get_monotonic_ms(&hold_now_ms) != 0) {
                ret = 1;
                goto cleanup;
            }
            if (hold_now_ms - hold_start_ms >= 1000ULL) break;
            uint32_t delay_ms = 100;
            gui_status_t status = gui_platform_step(platform, &delay_ms);
            if (handle_terminal_status(status, &ret)) goto cleanup;
            uint64_t elapsed = hold_now_ms - hold_start_ms;
            uint64_t rem = (elapsed < 1000ULL) ? (1000ULL - elapsed) : 0;
            if (delay_ms > rem) delay_ms = (uint32_t)rem;
            int pret = poll(NULL, 0, (int)delay_ms);
            if (pret < 0 && errno != EINTR) {
                fprintf(stderr, "[test_lvgl] poll failed (errno=%d)\n", errno);
                ret = 1;
                goto cleanup;
            }
        }
    }

    ret = 0;

cleanup:
    if (platform) {
        gui_platform_destroy(platform);
        platform = NULL;
    }
    return ret;
}
