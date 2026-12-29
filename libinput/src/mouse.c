/*
 * mouse.c — Pure pointer integrator for 8-byte kernel mouse_event_t packets
 */

#include <errno.h>
#include <stdint.h>

#include <input/mouse.h>

static int32_t clamp_coord(int32_t v, int32_t bound)
{
    if (v < 0)
        return 0;
    if (bound > 0 && v >= bound)
        return bound - 1;
    return v;
}

void input_mouse_init(input_mouse_state_t *st, int32_t x, int32_t y,
                      int32_t bounds_w, int32_t bounds_h)
{
    if (!st)
        return;

    st->bounds_w = bounds_w > 0 ? bounds_w : 0;
    st->bounds_h = bounds_h > 0 ? bounds_h : 0;
    st->x = clamp_coord(x, st->bounds_w);
    st->y = clamp_coord(y, st->bounds_h);
    st->buttons = 0u;
}

void input_mouse_set_bounds(input_mouse_state_t *st,
                            int32_t bounds_w, int32_t bounds_h)
{
    if (!st)
        return;

    st->bounds_w = bounds_w > 0 ? bounds_w : 0;
    st->bounds_h = bounds_h > 0 ? bounds_h : 0;
    st->x = clamp_coord(st->x, st->bounds_w);
    st->y = clamp_coord(st->y, st->bounds_h);
}

int input_mouse_feed(input_mouse_state_t *st, const mouse_event_t *raw,
                     input_pointer_event_t *out)
{
    if (!st || !raw || !out) {
        errno = EINVAL;
        return -1;
    }

    uint8_t changed = (uint8_t)(st->buttons ^ raw->buttons);
    st->x = clamp_coord(st->x + (int32_t)raw->dx, st->bounds_w);
    st->y = clamp_coord(st->y + (int32_t)raw->dy, st->bounds_h);
    st->buttons = raw->buttons;

    out->x = st->x;
    out->y = st->y;
    out->buttons = st->buttons;
    out->changed_buttons = changed;
    out->wheel = raw->wheel;
    return 0;
}
