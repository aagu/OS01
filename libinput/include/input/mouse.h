#ifndef _INPUT_MOUSE_H
#define _INPUT_MOUSE_H

#include <stdint.h>

#include <uapi/mouse.h>
#include <input/input.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Stack-allocatable pointer integrator state for /dev/mouse packets.
 */
typedef struct {
    int32_t x;
    int32_t y;
    int32_t bounds_w;
    int32_t bounds_h;
    uint8_t buttons;
} input_mouse_state_t;

/**
 * @brief Initialize pointer integrator state and clamp initial position.
 */
void input_mouse_init(input_mouse_state_t *st, int32_t x, int32_t y,
                      int32_t bounds_w, int32_t bounds_h);

/**
 * @brief Update viewport bounds and clamp current position.
 */
void input_mouse_set_bounds(input_mouse_state_t *st,
                            int32_t bounds_w, int32_t bounds_h);

/**
 * @brief Integrate one raw 8-byte kernel mouse_event_t into an absolute pointer event.
 *
 * @return 0 on success, -1 on EINVAL.
 */
int input_mouse_feed(input_mouse_state_t *st, const mouse_event_t *raw,
                     input_pointer_event_t *out);

#ifdef __cplusplus
}
#endif

#endif /* _INPUT_MOUSE_H */
