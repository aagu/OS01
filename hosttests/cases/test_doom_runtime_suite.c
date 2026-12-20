/* @os01-test
 * id: test_doom_runtime_suite
 * layer: host
 * subsystem: doom
 * timing: strict
 * tier: nightly
 * link: doom-runtime-suite
 * framework: none
 * scenarios: [doom.platform.runtime, doom.diag.observation, doom.platform.video]
 */
/*
 * test_doom_runtime_suite.c — Aggregated Doom runtime & diagnostic host suite.
 *
 * Aggregates:
 *   - test_doom_runtime.c (9 cases, 47 static asserts)
 *   - test_doom_diag.c    (6 cases, 33 static asserts)
 */
/*
 * test_doom_runtime.c — Doom platform runtime & shutdown host tests (T3)
 *
 * Verifies:
 *   - failure_at_each_stage: cleanup releases resources in order unbind -> close kbd -> release -> close gfx, exactly once
 *   - double_cleanup: repeated cleanup is idempotent with no double close or free
 *   - signal_handler_only_flag: SIGINT/SIGTERM handlers only set volatile sig_atomic_t flag, no IO
 *   - clock_failure_fatal: clock failure terminates rather than faking time
 *   - sleep_eintr_remaining: nanosleep resumes on EINTR with remaining time, returns early on exit signal
 */

#include <errno.h>
#include <fcntl.h>
#include <setjmp.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "test_framework.h"
#include <uapi/fb.h>
#include <gfx.h>
#include "doom_runtime.h"
#include "doom_video.h"
#include "doom_os01.h"
#include "diag.h"

#define HOSTTEST_SUITE_ID "hosttests"

extern ssize_t __real_read(int fd, void *buf, size_t count);
extern int __real_close(int fd);
static bool g_diag_mode = false;
static bool g_video_mode = false;

/* Video mock state (folded from test_doom_video.c) */
static struct fb_info g_mock_fb_info;
static bool g_mock_fb_open_fail;
static int g_mock_fb_open_errno;
static bool g_mock_fb_read_fail;
static int g_mock_fb_read_errno;
static bool g_mock_fb_short_read;
static int g_mock_fb_close_count;
static int g_mock_gfx_open_count;
static bool g_mock_gfx_open_fail;
static int g_mock_gfx_open_errno;
static int g_mock_gfx_close_count;
static int g_mock_acquire_count;
static int g_mock_acquire_errno;
static int g_mock_release_count;
static int g_mock_fill_rect_count;
static int g_mock_sprite_blit_count;
static int32_t g_mock_last_blit_dx;
static int32_t g_mock_last_blit_dy;
static uint32_t g_mock_last_blit_w;
static uint32_t g_mock_last_blit_h;
static uint32_t g_mock_captured_pixels[960 * 600];
static int g_mock_present_count;
static int g_mock_present_errno;
static int g_mock_present_rect_count;
static int g_mock_present_rect_errno;
static uint32_t g_mock_last_rect_x;
static uint32_t g_mock_last_rect_y;
static uint32_t g_mock_last_rect_w;
static uint32_t g_mock_last_rect_h;

static void reset_video_mocks(void)
{
    memset(&g_mock_fb_info, 0, sizeof(g_mock_fb_info));
    g_mock_fb_info.width = 1024;
    g_mock_fb_info.height = 768;
    g_mock_fb_info.stride = 1024 * 4;
    g_mock_fb_info.bpp = 32;
    g_mock_fb_info.format = FB_FORMAT_RGB32;
    g_mock_fb_open_fail = false;
    g_mock_fb_open_errno = 0;
    g_mock_fb_read_fail = false;
    g_mock_fb_read_errno = 0;
    g_mock_fb_short_read = false;
    g_mock_fb_close_count = 0;
    g_mock_gfx_open_count = 0;
    g_mock_gfx_open_fail = false;
    g_mock_gfx_open_errno = 0;
    g_mock_gfx_close_count = 0;
    g_mock_acquire_count = 0;
    g_mock_acquire_errno = 0;
    g_mock_release_count = 0;
    g_mock_fill_rect_count = 0;
    g_mock_sprite_blit_count = 0;
    g_mock_last_blit_dx = 0;
    g_mock_last_blit_dy = 0;
    g_mock_last_blit_w = 0;
    g_mock_last_blit_h = 0;
    memset(g_mock_captured_pixels, 0, sizeof(g_mock_captured_pixels));
    g_mock_present_count = 0;
    g_mock_present_errno = 0;
    g_mock_present_rect_count = 0;
    g_mock_present_rect_errno = 0;
    g_mock_last_rect_x = 0;
    g_mock_last_rect_y = 0;
    g_mock_last_rect_w = 0;
    g_mock_last_rect_h = 0;
}

int DG_GetKey(int *pressed, unsigned char *key);
uint32_t *DG_ScreenBuffer = NULL;

#define FAKE_FB_FD  555
#define FAKE_KBD_FD 777
#define DUMMY_HANDLE ((gfx_handle_t *)(uintptr_t)0x12340000)

typedef enum {
    TRACE_UNBIND = 1,
    TRACE_CLOSE_KBD,
    TRACE_RELEASE,
    TRACE_CLOSE_GFX
} trace_step_t;

static trace_step_t g_trace[32];
static int          g_trace_count;

static bool g_fail_fb_open;
static bool g_fail_gfx_open;
static bool g_fail_acquire;
static bool g_fail_kbd_open;
static bool g_fail_bind;

static bool g_clock_fail;
static int  g_nanosleep_eintr_count;
static int  g_nanosleep_call_count;

static struct fb_info g_fb_info;

static uint32_t g_mock_display_flags;

static void reset_runtime_mocks(void)
{
    memset(g_trace, 0, sizeof(g_trace));
    g_trace_count = 0;

    g_mock_display_flags = GFX_DISPLAY_STATE_FOREGROUND;

    g_fail_fb_open = false;
    g_fail_gfx_open = false;
    g_fail_acquire = false;
    g_fail_kbd_open = false;
    g_fail_bind = false;

    g_clock_fail = false;
    g_nanosleep_eintr_count = 0;
    g_nanosleep_call_count = 0;
    doom_runtime_install_signals();

    memset(&g_fb_info, 0, sizeof(g_fb_info));
    g_fb_info.width = 1024;
    g_fb_info.height = 768;
    g_fb_info.stride = 1024 * 4;
    g_fb_info.bpp = 32;
    g_fb_info.format = FB_FORMAT_RGB32;
}

static void record_trace(trace_step_t step)
{
    if (g_trace_count < (int)(sizeof(g_trace) / sizeof(g_trace[0]))) {
        g_trace[g_trace_count++] = step;
    }
}

/* Wrapped libc functions */
int __wrap_open(const char *path, int flags, ...)
{
    if (g_video_mode) {
        if (path && strcmp(path, "/dev/fb") == 0) {
            if (g_mock_fb_open_fail) {
                errno = g_mock_fb_open_errno ? g_mock_fb_open_errno : ENODEV;
                return -1;
            }
            return FAKE_FB_FD;
        }
        return -1;
    }
    if (path && strcmp(path, "/dev/fb") == 0) {
        if (g_fail_fb_open) {
            errno = ENODEV;
            return -1;
        }
        return FAKE_FB_FD;
    }
    if (path && strcmp(path, "/dev/keyboard") == 0) {
        if (g_fail_kbd_open) {
            errno = EACCES;
            return -1;
        }
        return FAKE_KBD_FD;
    }
    return -1;
}

ssize_t __wrap_read(int fd, void *buf, size_t count)
{
    if (g_diag_mode) return __real_read(fd, buf, count);
    if (g_video_mode) {
        if (fd == FAKE_FB_FD) {
            if (g_mock_fb_read_fail) {
                errno = g_mock_fb_read_errno ? g_mock_fb_read_errno : EIO;
                return -1;
            }
            if (g_mock_fb_short_read) {
                if (count > sizeof(g_mock_fb_info) / 2) count = sizeof(g_mock_fb_info) / 2;
            } else {
                if (count > sizeof(g_mock_fb_info)) count = sizeof(g_mock_fb_info);
            }
            memcpy(buf, &g_mock_fb_info, count);
            return (ssize_t)count;
        }
        return -1;
    }
    if (fd == FAKE_FB_FD) {
        size_t n = count < sizeof(g_fb_info) ? count : sizeof(g_fb_info);
        memcpy(buf, &g_fb_info, n);
        return (ssize_t)n;
    }
    if (fd == FAKE_KBD_FD) {
        errno = EAGAIN;
        return -1;
    }
    return -1;
}

int __wrap_close(int fd)
{
    if (g_diag_mode) return __real_close(fd);
    if (g_video_mode) {
        if (fd == FAKE_FB_FD) {
            g_mock_fb_close_count++;
            return 0;
        }
        return 0;
    }
    if (fd == FAKE_KBD_FD) {
        record_trace(TRACE_CLOSE_KBD);
        return 0;
    }
    return 0;
}

int __wrap_nanosleep(const struct timespec *req, struct timespec *rem)
{
    g_nanosleep_call_count++;
    if (g_nanosleep_eintr_count > 0) {
        g_nanosleep_eintr_count--;
        if (rem) {
            rem->tv_sec = req->tv_sec / 2;
            rem->tv_nsec = req->tv_nsec / 2;
        }
        errno = EINTR;
        return -1;
    }
    return 0;
}

int __wrap_clock_gettime(clockid_t clk_id, struct timespec *tp)
{
    (void)clk_id;
    if (g_clock_fail) {
        errno = EINVAL;
        return -1;
    }
    if (tp) {
        tp->tv_sec = 100;
        tp->tv_nsec = 500000000L;
    }
    return 0;
}

/* Mock gfx functions */
gfx_handle_t *gfx_open(uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    (void)x; (void)y; (void)w; (void)h;
    if (g_video_mode) {
        g_mock_gfx_open_count++;
        if (g_mock_gfx_open_fail) {
            errno = g_mock_gfx_open_errno ? g_mock_gfx_open_errno : ENODEV;
            return NULL;
        }
        return DUMMY_HANDLE;
    }
    if (g_fail_gfx_open) {
        errno = ENOMEM;
        return NULL;
    }
    return DUMMY_HANDLE;
}

void gfx_close(gfx_handle_t *h)
{
    if (g_video_mode) {
        if (h) g_mock_gfx_close_count++;
        return;
    }
    if (h) {
        record_trace(TRACE_CLOSE_GFX);
    }
}

int gfx_acquire(gfx_handle_t *h)
{
    (void)h;
    if (g_video_mode) {
        g_mock_acquire_count++;
        if (g_mock_acquire_errno) {
            errno = g_mock_acquire_errno;
            return -1;
        }
        return 0;
    }
    if (g_fail_acquire) {
        errno = EBUSY;
        return -1;
    }
    return 0;
}

int gfx_release(gfx_handle_t *h)
{
    (void)h;
    if (g_video_mode) {
        g_mock_release_count++;
        return 0;
    }
    record_trace(TRACE_RELEASE);
    return 0;
}

int gfx_bind_input(gfx_handle_t *h, int keyboard_fd, int mouse_fd,
                   gfx_input_state_t *out_state)
{
    (void)h; (void)keyboard_fd; (void)mouse_fd;
    if (g_fail_bind) {
        errno = EACCES;
        return -1;
    }
    if (out_state) {
        out_state->generation = 1;
        out_state->initial_modifiers = 0;
        out_state->reserved = 0;
    }
    return 0;
}

int gfx_unbind_input(gfx_handle_t *h)
{
    (void)h;
    record_trace(TRACE_UNBIND);
    return 0;
}

int gfx_get_display_state(gfx_handle_t *h, gfx_display_state_t *out)
{
    (void)h;
    if (out) {
        out->generation = 1;
        out->flags = g_mock_display_flags;
        out->reserved = 0;
    }
    return 0;
}

void gfx__fill_rect_impl(gfx_handle_t *h, int32_t x, int32_t y,
                         uint32_t w, uint32_t h_, uint32_t color)
{
    (void)h; (void)x; (void)y; (void)w; (void)h_; (void)color;
    if (g_video_mode) {
        g_mock_fill_rect_count++;
    }
}

void gfx_sprite_blit(gfx_handle_t *h, int32_t dx, int32_t dy,
                     const uint32_t *src, uint32_t src_stride,
                     uint32_t src_w, uint32_t src_h,
                     bool use_color_key, uint32_t color_key)
{
    (void)h; (void)src_stride; (void)use_color_key; (void)color_key;
    if (g_video_mode) {
        g_mock_sprite_blit_count++;
        g_mock_last_blit_dx = dx;
        g_mock_last_blit_dy = dy;
        g_mock_last_blit_w = src_w;
        g_mock_last_blit_h = src_h;
        size_t copy_pixels = (size_t)src_w * src_h;
        if (copy_pixels > sizeof(g_mock_captured_pixels) / sizeof(uint32_t)) {
            copy_pixels = sizeof(g_mock_captured_pixels) / sizeof(uint32_t);
        }
        memcpy(g_mock_captured_pixels, src, copy_pixels * sizeof(uint32_t));
    }
}

int gfx_present(gfx_handle_t *h)
{
    (void)h;
    if (g_video_mode) {
        g_mock_present_count++;
        if (g_mock_present_errno) {
            errno = g_mock_present_errno;
            return -1;
        }
    }
    return 0;
}

int gfx_present_rect(gfx_handle_t *h, uint32_t x, uint32_t y,
                     uint32_t w, uint32_t h_)
{
    (void)h;
    if (g_video_mode) {
        g_mock_present_rect_count++;
        g_mock_last_rect_x = x;
        g_mock_last_rect_y = y;
        g_mock_last_rect_w = w;
        g_mock_last_rect_h = h_;
        if (g_mock_present_rect_errno) {
            errno = g_mock_present_rect_errno;
            return -1;
        }
    }
    return 0;
}

/* ── Test Cases ─────────────────────────────────────────────── */

static void test_failure_at_each_stage(void)
{
    doom_runtime_t rt;

    /* 1. Failure at open(/dev/fb) */
    reset_runtime_mocks();
    g_fail_fb_open = true;
    assert_eq(-1, doom_runtime_open(&rt, 0));
    assert_eq(0, g_trace_count); /* no resources acquired */

    /* 2. Failure at gfx_open */
    reset_runtime_mocks();
    g_fail_gfx_open = true;
    assert_eq(-1, doom_runtime_open(&rt, 0));
    assert_eq(0, g_trace_count);

    /* 3. Failure at gfx_acquire */
    reset_runtime_mocks();
    g_fail_acquire = true;
    assert_eq(-1, doom_runtime_open(&rt, 0));
    /* gfx_open succeeded, so gfx_close must have been called */
    assert_eq(1, g_trace_count);
    assert_eq(TRACE_CLOSE_GFX, g_trace[0]);

    /* 4. Failure at open(/dev/keyboard) */
    reset_runtime_mocks();
    g_fail_kbd_open = true;
    assert_eq(-1, doom_runtime_open(&rt, 0));
    /* video acquired, so release -> close gfx */
    assert_eq(2, g_trace_count);
    assert_eq(TRACE_RELEASE, g_trace[0]);
    assert_eq(TRACE_CLOSE_GFX, g_trace[1]);

    /* 5. Failure at gfx_bind_input */
    reset_runtime_mocks();
    g_fail_bind = true;
    assert_eq(-1, doom_runtime_open(&rt, 0));
    /* kbd opened, video acquired -> close kbd -> release -> close gfx */
    assert_eq(3, g_trace_count);
    assert_eq(TRACE_CLOSE_KBD, g_trace[0]);
    assert_eq(TRACE_RELEASE, g_trace[1]);
    assert_eq(TRACE_CLOSE_GFX, g_trace[2]);

    /* 6. Success: all stages pass, then cleanup */
    reset_runtime_mocks();
    assert_eq(0, doom_runtime_open(&rt, 0));
    assert_eq(0, g_trace_count); /* acquired, not released yet */

    doom_runtime_cleanup();
    /* Cleanup sequence must be: UNBIND -> CLOSE_KBD -> RELEASE -> CLOSE_GFX */
    assert_eq(4, g_trace_count);
    assert_eq(TRACE_UNBIND, g_trace[0]);
    assert_eq(TRACE_CLOSE_KBD, g_trace[1]);
    assert_eq(TRACE_RELEASE, g_trace[2]);
    assert_eq(TRACE_CLOSE_GFX, g_trace[3]);
}

static void test_double_cleanup(void)
{
    reset_runtime_mocks();
    doom_runtime_t rt;
    assert_eq(0, doom_runtime_open(&rt, 0));

    doom_runtime_cleanup();
    assert_eq(4, g_trace_count);

    /* Second cleanup call must be a safe no-op */
    doom_runtime_cleanup();
    assert_eq(4, g_trace_count);
}

static void test_signal_handler_only_flag(void)
{
    reset_runtime_mocks();
    doom_runtime_install_signals();
    assert_eq(0, doom_runtime_should_exit());

    /* Raise SIGINT directly */
    raise(SIGINT);
    assert_eq(1, doom_runtime_should_exit());

    /* Verify handler did not perform any cleanup / trace */
    assert_eq(0, g_trace_count);
}

static jmp_buf g_abort_jmp;
static bool    g_abort_caught;

void __wrap_abort(void)
{
    g_abort_caught = true;
    longjmp(g_abort_jmp, 1);
}

static void test_clock_failure_fatal(void)
{
    reset_runtime_mocks();
    g_clock_fail = true;
    g_abort_caught = false;

    if (setjmp(g_abort_jmp) == 0) {
        doom_runtime_now_ms();
    }
    assert_true(g_abort_caught);
}

static void test_sleep_eintr_remaining(void)
{
    reset_runtime_mocks();
    /* Force 2 EINTR returns before succeeding */
    g_nanosleep_eintr_count = 2;
    g_nanosleep_call_count = 0;

    doom_runtime_sleep_ms(100);
    /* It should have called nanosleep 3 times (2 retries + 1 success) */
    assert_eq(3, g_nanosleep_call_count);

    /* Now test that exit signal aborts the sleep early */
    reset_runtime_mocks();
    g_nanosleep_eintr_count = 5;
    g_nanosleep_call_count = 0;
    doom_runtime_request_exit();

    doom_runtime_sleep_ms(100);
    /* Should have stopped after 1 call because exit was requested */
    assert_eq(1, g_nanosleep_call_count);
}

static jmp_buf g_exit_jmp;
static bool    g_exit_caught;
static int     g_exit_status;

void __wrap_exit(int status)
{
    g_exit_caught = true;
    g_exit_status = status;
    longjmp(g_exit_jmp, 1);
}

static void test_reject_unsafe_engine_args(void)
{
    doom_os01_config_t cfg;
    int out_argc = 0;
    char **out_argv = NULL;

    /* -scaling rejected */
    char *args1[] = { "doom", "-scaling", "2" };
    assert_eq(-1, doom_os01_parse_args(3, args1, &cfg, &out_argc, &out_argv));

    /* -gfxmode rejected */
    char *args2[] = { "doom", "-gfxmode", "640x400" };
    assert_eq(-1, doom_os01_parse_args(3, args2, &cfg, &out_argc, &out_argv));

    /* @response-file rejected */
    char *args3[] = { "doom", "@args.txt" };
    assert_eq(-1, doom_os01_parse_args(2, args3, &cfg, &out_argc, &out_argv));

    /* --os01-scale without argument rejected */
    char *args4[] = { "doom", "--os01-scale" };
    assert_eq(-1, doom_os01_parse_args(2, args4, &cfg, &out_argc, &out_argv));

    /* --os01-scale 4 (invalid range) rejected */
    char *args5[] = { "doom", "--os01-scale", "4" };
    assert_eq(-1, doom_os01_parse_args(3, args5, &cfg, &out_argc, &out_argv));

    /* --os01-data-dir without argument rejected */
    char *args6[] = { "doom", "--os01-data-dir" };
    assert_eq(-1, doom_os01_parse_args(2, args6, &cfg, &out_argc, &out_argv));
}

static void test_iwad_before_chdir(void)
{
    doom_os01_config_t cfg;
    int out_argc = 0;
    char **out_argv = NULL;

    char *args[] = { "doom", "-iwad", "relative/game.wad", "--os01-scale", "2" };
    assert_eq(0, doom_os01_parse_args(5, args, &cfg, &out_argc, &out_argv));
    assert_eq(2, cfg.scale);
    assert_true(cfg.iwad_path[0] == '/'); /* Must be absolute! */
    assert_true(strstr(cfg.iwad_path, "relative/game.wad") != NULL);
}

static void test_missing_iwad_no_acquire(void)
{
    reset_runtime_mocks();
    /* Non-existent IWAD path */
    const char *non_existent = "/tmp/does_not_exist_doom_12345.wad";
    int rc = doom_os01_verify_iwad(non_existent);
    assert_eq(-1, rc);

    /* Verify no gfx acquisition occurred */
    assert_eq(0, g_trace_count);
}

static void test_dg_getkey_error_exits(void)
{
    reset_runtime_mocks();
    doom_runtime_t rt;
    assert_eq(0, doom_runtime_open(&rt, 0));

    /* Revoke foreground owner */
    g_mock_display_flags = 0;

    int pressed = 0;
    unsigned char key = 0;
    g_exit_caught = false;

    if (setjmp(g_exit_jmp) == 0) {
        DG_GetKey(&pressed, &key);
    }

    assert_true(g_exit_caught);
    assert_eq(1, g_exit_status);

    doom_runtime_cleanup();
}

/* ── Group 2: test_doom_diag ── */

/* Define dummy key variables for host test linkage */
int key_fire = 157;
int key_use = 57;
int key_speed = 182;
int key_strafe = 184;
int key_right = 205;
int key_left = 203;
int key_up = 200;
int key_down = 208;

static int pipe_fds[2];

static void setup_pipe(void)
{
    g_diag_mode = true;
    g_video_mode = false;
    if (pipe(pipe_fds) < 0) {
        perror("pipe");
        exit(1);
    }
    doom_diag_set_output_fd(pipe_fds[1]);
}

static void teardown_pipe(void)
{
    close(pipe_fds[0]);
    close(pipe_fds[1]);
    doom_diag_set_output_fd(-1);
    g_diag_mode = false;
}

static void read_line(char *buf, size_t max_len)
{
    size_t idx = 0;
    while (idx + 1 < max_len) {
        char ch;
        ssize_t n = read(pipe_fds[0], &ch, 1);
        if (n <= 0) break;
        buf[idx++] = ch;
        if (ch == '\n') break;
    }
    buf[idx] = '\0';
}

static void test_diag_emit_and_sequence(void)
{
    doom_diag_init("testnonce123");
    char line[512];

    doom_diag_emit("test", "key=val");
    read_line(line, sizeof(line));

    assert_true(strstr(line, "[doom-diag] v=1") != NULL);
    assert_true(strstr(line, "nonce=testnonce123") != NULL);
    assert_true(strstr(line, "seq=1") != NULL);
    assert_true(strstr(line, "type=test") != NULL);
    assert_true(strstr(line, "key=val\n") != NULL);

    /* Second emit must have seq=2 */
    doom_diag_emit("test2", "a=b");
    read_line(line, sizeof(line));
    assert_true(strstr(line, "seq=2") != NULL);
    assert_true(strstr(line, "type=test2") != NULL);
}

static void test_diag_first_frame(void)
{
    doom_diag_init("ffnonce");
    char line[512];

    assert_eq(0, doom_diag_first_frame_done());
    doom_diag_first_frame();
    assert_eq(1, doom_diag_first_frame_done());

    read_line(line, sizeof(line));
    assert_true(strstr(line, "type=ready") != NULL);
    assert_true(strstr(line, "frames=1") != NULL);

    /* Subsequent first_frame calls must be idempotent (no duplicate ready emit) */
    doom_diag_first_frame();
    assert_eq(1, doom_diag_first_frame_done());
}

static void test_diag_tic(void)
{
    doom_diag_init("ticnonce");
    char line[512];

    /* Tic with forwardmove=25 */
    doom_diag_tic(10, 5, 1, 1, 100, 200, 3000, 25, 0, 0, 0);
    read_line(line, sizeof(line));
    assert_true(strstr(line, "type=tic") != NULL);
    assert_true(strstr(line, "gametic=10") != NULL);
    assert_true(strstr(line, "fwd=25") != NULL);

    /* Key release (forwardmove=0) must still emit to prove UP zeroing */
    doom_diag_tic(11, 6, 1, 1, 105, 200, 3000, 0, 0, 0, 0);
    read_line(line, sizeof(line));
    assert_true(strstr(line, "type=tic") != NULL);
    assert_true(strstr(line, "gametic=11") != NULL);
    assert_true(strstr(line, "fwd=0") != NULL);
}

static void test_diag_save_and_load(void)
{
    doom_diag_init("saveload");
    char line[512];

    doom_diag_save(0, "slot0name", 1, 50, 60, 1000, 100);
    read_line(line, sizeof(line));
    assert_true(strstr(line, "type=save") != NULL);
    assert_true(strstr(line, "slot=0") != NULL);
    assert_true(strstr(line, "desc=slot0name") != NULL);
    assert_true(strstr(line, "hp=100") != NULL);

    doom_diag_load(0, 1, 50, 60, 1000, 100);
    read_line(line, sizeof(line));
    assert_true(strstr(line, "type=load") != NULL);
    assert_true(strstr(line, "slot=0") != NULL);
    assert_true(strstr(line, "hp=100") != NULL);
}

static void test_diag_bindings(void)
{
    doom_diag_init("bindnonce");
    char line[512];

    doom_diag_bindings();
    read_line(line, sizeof(line));
    assert_true(strstr(line, "type=bindings") != NULL);
    assert_true(strstr(line, "fire=157") != NULL);
    assert_true(strstr(line, "use=57") != NULL);
    assert_true(strstr(line, "speed=182") != NULL);
}

static void test_diag_summary(void)
{
    doom_diag_init("summnonce");
    char line[512];

    doom_diag_present_stat(0, 0, 0);
    /* first present emits ready */
    read_line(line, sizeof(line));

    doom_diag_present_stat(1, EAGAIN, 0);
    doom_diag_present_stat(-1, EIO, 0);
    doom_diag_summary();
    read_line(line, sizeof(line));
    assert_true(strstr(line, "type=summary") != NULL);
    assert_true(strstr(line, "frames=1") != NULL);
    assert_true(strstr(line, "eagain=1") != NULL);
    assert_true(strstr(line, "errs=1") != NULL);
}

static void setup_runtime_case(void)
{
    g_diag_mode = false;
    g_video_mode = false;
    reset_runtime_mocks();
}

static void setup_video_case(void)
{
    g_diag_mode = false;
    g_video_mode = true;
    reset_video_mocks();
}

HOST_CASE(HOSTTEST_SUITE_ID, failure_at_each_stage, setup_runtime_case, test_failure_at_each_stage, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, double_cleanup, setup_runtime_case, test_double_cleanup, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, signal_handler_only_flag, setup_runtime_case, test_signal_handler_only_flag, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, clock_failure_fatal, setup_runtime_case, test_clock_failure_fatal, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, sleep_eintr_remaining, setup_runtime_case, test_sleep_eintr_remaining, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, reject_unsafe_engine_args, setup_runtime_case, test_reject_unsafe_engine_args, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, iwad_before_chdir, setup_runtime_case, test_iwad_before_chdir, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, missing_iwad_no_acquire, setup_runtime_case, test_missing_iwad_no_acquire, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, dg_getkey_error_exits, setup_runtime_case, test_dg_getkey_error_exits, NULL);

HOST_CASE(HOSTTEST_SUITE_ID, diag_emit_and_sequence, setup_pipe, test_diag_emit_and_sequence, teardown_pipe);
HOST_CASE(HOSTTEST_SUITE_ID, diag_first_frame, setup_pipe, test_diag_first_frame, teardown_pipe);
HOST_CASE(HOSTTEST_SUITE_ID, diag_tic, setup_pipe, test_diag_tic, teardown_pipe);
HOST_CASE(HOSTTEST_SUITE_ID, diag_save_and_load, setup_pipe, test_diag_save_and_load, teardown_pipe);
HOST_CASE(HOSTTEST_SUITE_ID, diag_bindings, setup_pipe, test_diag_bindings, teardown_pipe);
HOST_CASE(HOSTTEST_SUITE_ID, diag_summary, setup_pipe, test_diag_summary, teardown_pipe);


/* =========================================================================
 * Folded from test_doom_video.c: Doom video presentation & scaling (5 cases)
 * ========================================================================= */
static void test_center_1024_768(void)
{
    reset_video_mocks();
    g_mock_fb_info.width = 1024;
    g_mock_fb_info.height = 768;

    doom_video_t v;
    memset(&v, 0, sizeof(v));

    int rc = doom_video_open(&v, 0); /* 0 = auto scale */
    assert_eq(0, rc);
    assert_eq(1024, v.screen_w);
    assert_eq(768, v.screen_h);
    assert_eq(3, v.scale);
    assert_eq(960, v.scaled_w);
    assert_eq(600, v.scaled_h);
    assert_eq(32, v.offset_x);
    assert_eq(84, v.offset_y);
    assert_true(v.handle != NULL);
    assert_eq(DUMMY_HANDLE, doom_video_handle(&v));

    uint32_t dummy_pixels[320 * 200];
    memset(dummy_pixels, 0x11, sizeof(dummy_pixels));
    rc = doom_video_draw(&v, dummy_pixels);
    assert_eq(0, rc);
    assert_eq(1, g_mock_fb_close_count);
    assert_eq(1, g_mock_fill_rect_count);
    assert_eq(1, g_mock_sprite_blit_count);
    assert_eq(1, g_mock_present_count);
    assert_eq(32, g_mock_last_blit_dx);
    assert_eq(84, g_mock_last_blit_dy);
    assert_eq(960, g_mock_last_blit_w);
    assert_eq(600, g_mock_last_blit_h);

    doom_video_close(&v);
    assert_eq(1, g_mock_release_count);
    assert_eq(1, g_mock_gfx_close_count);
    assert_true(doom_video_handle(&v) == NULL);
}

static void test_nearest_neighbor_1_2_3(void)
{
    uint32_t src[320 * 200];
    for (int y = 0; y < 200; y++) {
        for (int x = 0; x < 320; x++) {
            src[y * 320 + x] = ((uint32_t)y << 16) | (uint32_t)x | 0xFF000000u;
        }
    }

    for (unsigned s = 1; s <= 3; s++) {
        reset_video_mocks();
        g_mock_fb_info.width = 1024;
        g_mock_fb_info.height = 768;

        doom_video_t v;
        memset(&v, 0, sizeof(v));

        int rc = doom_video_open(&v, s);
        assert_eq(0, rc);
        assert_eq(s, v.scale);
        assert_eq(320 * s, v.scaled_w);
        assert_eq(200 * s, v.scaled_h);

        rc = doom_video_draw(&v, src);
        assert_eq(0, rc);
        assert_eq(320 * s, g_mock_last_blit_w);
        assert_eq(200 * s, g_mock_last_blit_h);

        /* Pixel-by-pixel match verification */
        bool match = true;
        for (uint32_t sy = 0; sy < 200 * s; sy++) {
            for (uint32_t sx = 0; sx < 320 * s; sx++) {
                uint32_t expected = src[(sy / s) * 320 + (sx / s)];
                uint32_t actual = g_mock_captured_pixels[sy * (320 * s) + sx];
                if (expected != actual) {
                    match = false;
                    printf("Mismatch at scale=%u (%u, %u): expected 0x%08x, got 0x%08x\n",
                           s, sx, sy, expected, actual);
                    break;
                }
            }
            if (!match) break;
        }
        assert_true(match);

        doom_video_close(&v);
    }
}

static void test_full_present_retry(void)
{
    reset_video_mocks();
    /* Force first present (in open or draw) to return EAGAIN */
    g_mock_present_errno = EAGAIN;

    doom_video_t v;
    memset(&v, 0, sizeof(v));

    int rc = doom_video_open(&v, 0);
    assert_eq(0, rc);

    /* First draw: initial present still pending, should attempt full present */
    uint32_t dummy[320 * 200];
    memset(dummy, 0x22, sizeof(dummy));

    rc = doom_video_draw(&v, dummy);
    /* Returns 1 (EAGAIN, retry) */
    assert_eq(1, rc);
    assert_eq(0, g_mock_present_rect_count); /* must NOT degrade to rect present */

    /* Second draw: present succeeds now */
    g_mock_present_errno = 0;
    rc = doom_video_draw(&v, dummy);
    assert_eq(0, rc);
    assert_eq(0, g_mock_present_rect_count); /* was still full present */

    /* Third draw: now that full present succeeded, normal rect present is used */
    rc = doom_video_draw(&v, dummy);
    assert_eq(0, rc);
    assert_eq(1, g_mock_present_rect_count);
    assert_eq(v.offset_x, g_mock_last_rect_x);
    assert_eq(v.offset_y, g_mock_last_rect_y);
    assert_eq(v.scaled_w, g_mock_last_rect_w);
    assert_eq(v.scaled_h, g_mock_last_rect_h);

    doom_video_close(&v);
}

static void test_fatal_present_cleanup(void)
{
    reset_video_mocks();
    doom_video_t v;
    memset(&v, 0, sizeof(v));

    int rc = doom_video_open(&v, 0);
    assert_eq(0, rc);
    int initial_acquires = g_mock_acquire_count;

    /* First draw succeeds (full present) */
    uint32_t dummy[320 * 200];
    rc = doom_video_draw(&v, dummy);
    assert_eq(0, rc);

    /* Next draw hits fatal error (EACCES) */
    g_mock_present_rect_errno = EACCES;
    rc = doom_video_draw(&v, dummy);
    assert_eq(-1, rc);
    assert_eq(EACCES, errno);
    /* Crucial check: must NOT attempt to re-acquire on fatal error! */
    assert_eq(initial_acquires, g_mock_acquire_count);

    doom_video_close(&v);
    assert_true(doom_video_handle(&v) == NULL);
}

static void test_overflow_and_undersized(void)
{
    /* Undersized screen: 300x200 */
    reset_video_mocks();
    g_mock_fb_info.width = 300;
    g_mock_fb_info.height = 200;
    doom_video_t v;
    memset(&v, 0, sizeof(v));
    int rc = doom_video_open(&v, 0);
    assert_eq(-1, rc);
    assert_eq(0, g_mock_acquire_count);
    assert_eq(0, g_mock_gfx_open_count);

    /* Scale too large to fit: 640x480 with requested scale 3 (needs 960x600) */
    reset_video_mocks();
    g_mock_fb_info.width = 640;
    g_mock_fb_info.height = 480;
    rc = doom_video_open(&v, 3);
    assert_eq(-1, rc);
    assert_eq(0, g_mock_acquire_count);

    /* Invalid scale requested: 4 */
    reset_video_mocks();
    g_mock_fb_info.width = 1920;
    g_mock_fb_info.height = 1080;
    rc = doom_video_open(&v, 4);
    assert_eq(-1, rc);
    assert_eq(0, g_mock_acquire_count);

    /* /dev/fb read failure */
    reset_video_mocks();
    g_mock_fb_read_fail = true;
    rc = doom_video_open(&v, 0);
    assert_eq(-1, rc);
    assert_eq(0, g_mock_acquire_count);
}


HOST_CASE(HOSTTEST_SUITE_ID, video_center_1024_768, setup_video_case, test_center_1024_768, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, video_nearest_neighbor_1_2_3, setup_video_case, test_nearest_neighbor_1_2_3, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, video_full_present_retry, setup_video_case, test_full_present_retry, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, video_fatal_present_cleanup, setup_video_case, test_fatal_present_cleanup, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, video_overflow_and_undersized, setup_video_case, test_overflow_and_undersized, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
