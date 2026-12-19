/* @os01-test
 * id: test_doom_input_suite
 * layer: host
 * subsystem: doom
 * timing: strict
 * tier: nightly
 * link: doom-input-suite
 * framework: none
 * scenarios: [doom.platform.input, doom.platform.input_engine]
 */
/*
 * test_doom_input_suite.c — aggregated Doom PS/2 input adapter and
 * engine event-loop integration host test suite (2 -> 1).
 */

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "test_framework.h"
#include <uapi/fb.h>
#include <gfx.h>
#include "doom_input.h"
#include "d_event.h"
#include "doomkeys.h"

void I_GetEvent(void);

#define HOSTTEST_SUITE_ID "hosttests"

/* ==================== DOOM INPUT ==================== */

#define FAKE_KBD_FD 777
#define DUMMY_HANDLE ((gfx_handle_t *)(uintptr_t)0x12340000)

#ifndef KEY_FIRE
#define KEY_FIRE 0xa3
#endif
#ifndef KEY_USE
#define KEY_USE 0xa2
#endif
#ifndef KEY_RSHIFT
#define KEY_RSHIFT (0x80+0x36)
#endif
#ifndef KEY_LALT
#define KEY_LALT (0x80+0x38)
#endif
#ifndef KEY_UPARROW
#define KEY_UPARROW 0xad
#endif
#ifndef KEY_DOWNARROW
#define KEY_DOWNARROW 0xaf
#endif
#ifndef KEY_LEFTARROW
#define KEY_LEFTARROW 0xac
#endif
#ifndef KEY_RIGHTARROW
#define KEY_RIGHTARROW 0xae
#endif
#ifndef KEY_ENTER
#define KEY_ENTER 13
#endif
#ifndef KEY_ESCAPE
#define KEY_ESCAPE 27
#endif
#ifndef KEY_TAB
#define KEY_TAB 9
#endif
#ifndef KEY_BACKSPACE
#define KEY_BACKSPACE 127
#endif

/* Mock state */
static uint8_t g_mock_kbd_buf[2048];
static size_t  g_mock_kbd_pos;
static size_t  g_mock_kbd_len;
static int     g_mock_kbd_read_err;
static int     g_mock_kbd_close_count;

static int      g_mock_bind_count;
static int      g_mock_bind_err;
static uint32_t g_mock_initial_modifiers;
static int      g_mock_unbind_count;

static uint32_t g_mock_display_flags;
static int      g_mock_display_state_err;

static void reset_mocks(void)
{
    memset(g_mock_kbd_buf, 0, sizeof(g_mock_kbd_buf));
    g_mock_kbd_pos = 0;
    g_mock_kbd_len = 0;
    g_mock_kbd_read_err = 0;
    g_mock_kbd_close_count = 0;

    g_mock_bind_count = 0;
    g_mock_bind_err = 0;
    g_mock_initial_modifiers = 0;
    g_mock_unbind_count = 0;

    g_mock_display_flags = GFX_DISPLAY_STATE_FOREGROUND;
    g_mock_display_state_err = 0;
}

static void feed_bytes(const uint8_t *bytes, size_t count)
{
    if (g_mock_kbd_len + count <= sizeof(g_mock_kbd_buf)) {
        memcpy(g_mock_kbd_buf + g_mock_kbd_len, bytes, count);
        g_mock_kbd_len += count;
    }
}

/* Wrapped libc functions */
int __wrap_open(const char *path, int flags, ...)
{
    if (path && strcmp(path, "/dev/keyboard") == 0) {
        return FAKE_KBD_FD;
    }
    return -1;
}

ssize_t __wrap_read(int fd, void *buf, size_t count)
{
    if (fd == FAKE_KBD_FD) {
        if (g_mock_kbd_read_err) {
            errno = g_mock_kbd_read_err;
            return -1;
        }
        if (g_mock_kbd_pos >= g_mock_kbd_len) {
            errno = EAGAIN;
            return -1;
        }
        size_t avail = g_mock_kbd_len - g_mock_kbd_pos;
        size_t n = count < avail ? count : avail;
        memcpy(buf, g_mock_kbd_buf + g_mock_kbd_pos, n);
        g_mock_kbd_pos += n;
        return (ssize_t)n;
    }
    return -1;
}

int __wrap_close(int fd)
{
    if (fd == FAKE_KBD_FD) {
        g_mock_kbd_close_count++;
        return 0;
    }
    return 0;
}

/* Mock libgfx input functions */
int gfx_bind_input(gfx_handle_t *h, int keyboard_fd, int mouse_fd,
                   gfx_input_state_t *out_state)
{
    (void)h; (void)keyboard_fd; (void)mouse_fd;
    g_mock_bind_count++;
    if (g_mock_bind_err) {
        errno = g_mock_bind_err;
        return -1;
    }
    if (out_state) {
        out_state->generation = 1;
        out_state->initial_modifiers = g_mock_initial_modifiers;
        out_state->reserved = 0;
    }
    return 0;
}

int gfx_unbind_input(gfx_handle_t *h)
{
    (void)h;
    g_mock_unbind_count++;
    return 0;
}

int gfx_get_display_state(gfx_handle_t *h, gfx_display_state_t *out)
{
    (void)h;
    if (g_mock_display_state_err) {
        errno = g_mock_display_state_err;
        return -1;
    }
    if (out) {
        out->generation = 1;
        out->flags = g_mock_display_flags;
        out->reserved = 0;
    }
    return 0;
}

/* ── Test Cases ─────────────────────────────────────────────── */

static void test_two_ctrl_one_release(void)
{
    reset_mocks();
    doom_input_t in;
    int rc = doom_input_open(&in, DUMMY_HANDLE);
    assert_eq(0, rc);
    assert_eq(1, g_mock_bind_count);

    /* 1. Left Ctrl press (0x1D) */
    uint8_t lctrl_make[] = { 0x1D };
    feed_bytes(lctrl_make, sizeof(lctrl_make));
    rc = doom_input_pump(&in, 10);
    assert_eq(0, rc);

    int pressed = -1;
    unsigned char key = 0;
    assert_eq(1, doom_input_pop(&in, &pressed, &key));
    assert_eq(1, pressed);
    assert_eq(KEY_FIRE, (int)key);

    /* Queue should be empty now */
    assert_eq(0, doom_input_pop(&in, &pressed, &key));

    /* 2. Right Ctrl press (0xE0, 0x1D) */
    uint8_t rctrl_make[] = { 0xE0, 0x1D };
    feed_bytes(rctrl_make, sizeof(rctrl_make));
    rc = doom_input_pump(&in, 20);
    assert_eq(0, rc);

    /* Should NOT emit duplicate DOWN */
    assert_eq(0, doom_input_pop(&in, &pressed, &key));

    /* 3. Left Ctrl release (0x9D) */
    uint8_t lctrl_break[] = { 0x9D };
    feed_bytes(lctrl_break, sizeof(lctrl_break));
    rc = doom_input_pump(&in, 30);
    assert_eq(0, rc);

    /* Should NOT emit UP yet because Right Ctrl is still held */
    assert_eq(0, doom_input_pop(&in, &pressed, &key));

    /* 4. Right Ctrl release (0xE0, 0x9D) */
    uint8_t rctrl_break[] = { 0xE0, 0x9D };
    feed_bytes(rctrl_break, sizeof(rctrl_break));
    rc = doom_input_pump(&in, 40);
    assert_eq(0, rc);

    /* NOW it must emit exactly one UP */
    assert_eq(1, doom_input_pop(&in, &pressed, &key));
    assert_eq(0, pressed);
    assert_eq(KEY_FIRE, (int)key);
    assert_eq(0, doom_input_pop(&in, &pressed, &key));

    doom_input_close(&in);
    assert_eq(1, g_mock_unbind_count);
    assert_eq(1, g_mock_kbd_close_count);
}

static void test_e0_release_identity(void)
{
    reset_mocks();
    doom_input_t in;
    assert_eq(0, doom_input_open(&in, DUMMY_HANDLE));

    /* Up arrow press: E0 48 */
    uint8_t up_make[] = { 0xE0, 0x48 };
    feed_bytes(up_make, sizeof(up_make));
    assert_eq(0, doom_input_pump(&in, 10));

    int pressed = -1;
    unsigned char key = 0;
    assert_eq(1, doom_input_pop(&in, &pressed, &key));
    assert_eq(1, pressed);
    assert_eq(KEY_UPARROW, (int)key);

    /* Up arrow release: E0 C8 */
    uint8_t up_break[] = { 0xE0, 0xC8 };
    feed_bytes(up_break, sizeof(up_break));
    assert_eq(0, doom_input_pump(&in, 20));

    assert_eq(1, doom_input_pop(&in, &pressed, &key));
    assert_eq(0, pressed);
    assert_eq(KEY_UPARROW, (int)key); /* Exact same key identity on UP */

    doom_input_close(&in);
}

static void test_ring_capacity_256(void)
{
    reset_mocks();
    doom_input_t in;
    assert_eq(0, doom_input_open(&in, DUMMY_HANDLE));

    /* Fill the queue to capacity (256 items).
     * We can toggle a key (make, break) 128 times = 256 events. */
    uint8_t toggle[256];
    for (int i = 0; i < 128; i++) {
        toggle[i * 2]     = 0x1E; /* 'a' make */
        toggle[i * 2 + 1] = 0x9E; /* 'a' break */
    }
    feed_bytes(toggle, 256);
    assert_eq(0, doom_input_pump(&in, 10));
    assert_eq(256, in.count);

    /* Pushing 257th event: should overflow and latch error */
    uint8_t extra[] = { 0x1F }; /* 's' make */
    feed_bytes(extra, sizeof(extra));
    int rc = doom_input_pump(&in, 20);
    assert_eq(-1, rc);

    /* After overflow, queue must be cleared and pop returns -1 */
    int pressed;
    unsigned char key;
    assert_eq(-1, doom_input_pop(&in, &pressed, &key));

    doom_input_close(&in);
}

static void test_lease_error_clears_pending(void)
{
    reset_mocks();
    doom_input_t in;
    assert_eq(0, doom_input_open(&in, DUMMY_HANDLE));

    /* Pump some valid keys into queue */
    uint8_t keys[] = { 0x10, 0x90 }; /* 'q' make, break */
    feed_bytes(keys, sizeof(keys));
    assert_eq(0, doom_input_pump(&in, 10));
    assert_eq(2, in.count);

    /* Now inject EOVERFLOW error on next read */
    g_mock_kbd_read_err = EOVERFLOW;
    int rc = doom_input_pump(&in, 20);
    assert_eq(-1, rc);

    /* Pending events must be purged, pop returns -1 */
    int pressed;
    unsigned char key;
    assert_eq(-1, doom_input_pop(&in, &pressed, &key));

    doom_input_close(&in);
}

static void test_owner_revoked_between_pump_pop(void)
{
    reset_mocks();
    doom_input_t in;
    assert_eq(0, doom_input_open(&in, DUMMY_HANDLE));

    /* Pump valid keys */
    uint8_t keys[] = { 0x1E, 0x9E };
    feed_bytes(keys, sizeof(keys));
    assert_eq(0, doom_input_pump(&in, 10));
    assert_eq(2, in.count);

    /* Revoke foreground owner before pop is called (no new pump/frame) */
    g_mock_display_flags = 0; /* no foreground */

    int pressed;
    unsigned char key;
    /* Pop must check owner, detect loss, clear queue and return -1 */
    int rc = doom_input_pop(&in, &pressed, &key);
    assert_eq(-1, rc);
    assert_eq(0, in.count);

    doom_input_close(&in);
}

static void test_typematic_ignored(void)
{
    reset_mocks();
    doom_input_t in;
    assert_eq(0, doom_input_open(&in, DUMMY_HANDLE));

    /* Make followed by repeated makes */
    uint8_t typematic[] = { 0x1E, 0x1E, 0x1E, 0x1E };
    feed_bytes(typematic, sizeof(typematic));
    assert_eq(0, doom_input_pump(&in, 10));

    int pressed;
    unsigned char key;
    assert_eq(1, doom_input_pop(&in, &pressed, &key));
    assert_eq(1, pressed);
    assert_eq('a', (int)key);

    /* No more events! Typematic was ignored */
    assert_eq(0, doom_input_pop(&in, &pressed, &key));

    doom_input_close(&in);
}

/* ==================== DOOM INPUT ENGINE ==================== */

static doom_input_t g_test_input;

/* DG_GetKey definition required by i_input.c */
int DG_GetKey(int *pressed, unsigned char *key)
{
    int rc = doom_input_pop(&g_test_input, pressed, key);
    if (rc < 0) {
        return 0;
    }
    return rc;
}

/* 64 distinct physical key make codes */
static const uint16_t g_64_keys[64] = {
    /* 26 Letters */
    0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, /* q..p */
    0x1E, 0x1F, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26,       /* a..l */
    0x2C, 0x2D, 0x2E, 0x2F, 0x30, 0x31, 0x32,                   /* z..m */
    /* 10 Digits */
    0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, /* 1..0 */
    /* 11 Punctuation */
    0x0C, 0x0D, 0x1A, 0x1B, 0x27, 0x28, 0x29, 0x2B, 0x33, 0x34, 0x35,
    /* 9 Special keys */
    0x01, 0x0E, 0x0F, 0x1C, 0x39, /* Esc, Bksp, Tab, Enter, Space */
    0x148, 0x14B, 0x14D, 0x150,   /* Up, Left, Right, Down */
    /* 8 Function keys */
    0x3B, 0x3C, 0x3D, 0x3E, 0x3F, 0x40, 0x41, 0x42 /* F1..F8 */
};

static void test_engine_batch_preserves_64_down_up(void)
{
    reset_mocks();
    int rc = doom_input_open(&g_test_input, DUMMY_HANDLE);
    assert_eq(0, rc);

    /* Feed 64 DOWNs followed by 64 UPs into kbd buffer */
    for (int i = 0; i < 64; i++) {
        uint16_t pk = g_64_keys[i];
        if (pk & 0x100) {
            uint8_t seq[2] = { 0xE0, (uint8_t)(pk & 0x7F) };
            feed_bytes(seq, 2);
        } else {
            uint8_t b = (uint8_t)pk;
            feed_bytes(&b, 1);
        }
    }
    for (int i = 0; i < 64; i++) {
        uint16_t pk = g_64_keys[i];
        if (pk & 0x100) {
            uint8_t seq[2] = { 0xE0, (uint8_t)((pk & 0x7F) | 0x80) };
            feed_bytes(seq, 2);
        } else {
            uint8_t b = (uint8_t)(pk | 0x80);
            feed_bytes(&b, 1);
        }
    }

    /* Pump all bytes into g_test_input queue */
    rc = doom_input_pump(&g_test_input, 100);
    assert_eq(0, rc);
    assert_eq(128, g_test_input.count);

    /* Now run simulated engine tics: I_GetEvent() followed by D_PopEvent() drain */
    int total_received = 0;
    int max_batch = 0;
    int held_keys[256] = {0};

    int tics = 0;
    while (tics < 200 && total_received < 128) {
        tics++;
        I_GetEvent();

        int batch = 0;
        event_t *ev;
        while ((ev = D_PopEvent()) != NULL) {
            batch++;
            total_received++;
            assert_true(ev->data1 > 0 && ev->data1 < 256);
            if (ev->type == ev_keydown) {
                held_keys[ev->data1]++;
            } else if (ev->type == ev_keyup) {
                held_keys[ev->data1]--;
            }
        }
        if (batch > max_batch) max_batch = batch;
        assert_true(batch <= 16);
        if (batch == 0 && total_received < 128) {
            /* Unexpected stall */
            break;
        }
    }

    assert_eq(128, total_received);
    assert_true(max_batch <= 16);
    assert_true(max_batch > 0);

    /* Verify no keys are still held */
    bool stuck = false;
    for (int i = 0; i < 256; i++) {
        if (held_keys[i] != 0) {
            stuck = true;
            printf("Key %d stuck: refcount %d\n", i, held_keys[i]);
            break;
        }
    }
    assert_false(stuck);

    doom_input_close(&g_test_input);
}

HOST_CASE(HOSTTEST_SUITE_ID, test_two_ctrl_one_release, reset_mocks, test_two_ctrl_one_release, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_e0_release_identity, reset_mocks, test_e0_release_identity, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_ring_capacity_256, reset_mocks, test_ring_capacity_256, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_lease_error_clears_pending, reset_mocks, test_lease_error_clears_pending, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_owner_revoked_between_pump_pop, reset_mocks, test_owner_revoked_between_pump_pop, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_typematic_ignored, reset_mocks, test_typematic_ignored, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_engine_batch_preserves_64_down_up, reset_mocks, test_engine_batch_preserves_64_down_up, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
