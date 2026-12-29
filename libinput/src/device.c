/*
 * device.c — Raw /dev/keyboard and /dev/mouse open and non-blocking drain helpers
 */

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <unistd.h>

#include <input/device.h>

int input_dev_open_keyboard(void)
{
    return open(INPUT_DEV_KEYBOARD_PATH, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
}

int input_dev_open_mouse(void)
{
    return open(INPUT_DEV_MOUSE_PATH, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
}

int input_dev_drain_keyboard(int kbd_fd, input_ps2_state_t *ps2, uint64_t now_ms,
                             input_key_cb_t cb, void *userdata)
{
    if (!ps2) {
        errno = EINVAL;
        return -1;
    }
    if (kbd_fd < 0)
        return 0;

    uint8_t buf[64];
    int emitted = 0;

    for (;;) {
        ssize_t n = read(kbd_fd, buf, sizeof(buf));
        if (n <= 0)
            break;
        for (ssize_t i = 0; i < n; ++i) {
            input_key_event_t kev;
            if (input_ps2_feed(ps2, buf[i], now_ms, &kev) == 1) {
                emitted++;
                if (cb)
                    cb(&kev, userdata);
            }
        }
    }
    return emitted;
}

int input_dev_drain_mouse(int mouse_fd, input_mouse_state_t *ms,
                          input_pointer_cb_t cb, void *userdata)
{
    if (!ms) {
        errno = EINVAL;
        return -1;
    }
    if (mouse_fd < 0)
        return 0;

    mouse_event_t evs[32];
    input_pointer_event_t pending;
    bool has_pending_motion = false;
    int emitted = 0;

    for (;;) {
        ssize_t n = read(mouse_fd, evs, sizeof(evs));
        if (n <= 0)
            break;
        size_t count = (size_t)n / sizeof(mouse_event_t);
        for (size_t i = 0; i < count; ++i) {
            input_pointer_event_t pev;
            if (input_mouse_feed(ms, &evs[i], &pev) != 0)
                continue;
            if (pev.changed_buttons == 0u && pev.wheel == 0) {
                pending = pev;
                has_pending_motion = true;
                continue;
            }
            has_pending_motion = false;
            emitted++;
            if (cb)
                cb(&pev, userdata);
        }
    }

    if (has_pending_motion) {
        emitted++;
        if (cb)
            cb(&pending, userdata);
    }

    return emitted;
}
