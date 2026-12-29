#ifndef _INPUT_DEVICE_H
#define _INPUT_DEVICE_H

#include <stdint.h>

#include <input/input.h>
#include <input/ps2.h>
#include <input/mouse.h>

#ifdef __cplusplus
extern "C" {
#endif

#define INPUT_DEV_KEYBOARD_PATH "/dev/keyboard"
#define INPUT_DEV_MOUSE_PATH    "/dev/mouse"

typedef void (*input_key_cb_t)(const input_key_event_t *ev, void *userdata);
typedef void (*input_pointer_cb_t)(const input_pointer_event_t *ev, void *userdata);

/**
 * @brief Open /dev/keyboard with O_RDONLY | O_NONBLOCK | O_CLOEXEC.
 */
int input_dev_open_keyboard(void);

/**
 * @brief Open /dev/mouse with O_RDONLY | O_NONBLOCK | O_CLOEXEC.
 */
int input_dev_open_mouse(void);

/**
 * @brief Non-blockingly drain raw PS/2 Set 1 bytes from kbd_fd and invoke cb per edge event.
 *
 * @return Number of emitted key events (>= 0), or -1 on EINVAL.
 */
int input_dev_drain_keyboard(int kbd_fd, input_ps2_state_t *ps2, uint64_t now_ms,
                             input_key_cb_t cb, void *userdata);

/**
 * @brief Non-blockingly drain mouse_event_t packets from mouse_fd with motion coalescing.
 *
 * Consecutive pure-motion packets (changed_buttons == 0 && wheel == 0) are
 * coalesced into a single callback at the next button/wheel event or drain end.
 *
 * @return Number of emitted pointer callbacks (>= 0), or -1 on EINVAL.
 */
int input_dev_drain_mouse(int mouse_fd, input_mouse_state_t *ms,
                          input_pointer_cb_t cb, void *userdata);

#ifdef __cplusplus
}
#endif

#endif /* _INPUT_DEVICE_H */
