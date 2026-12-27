#ifndef _UAPI_WM_CONTROL_H
#define _UAPI_WM_CONTROL_H

#include <stddef.h>
#include <stdint.h>

/* /dev/wm/resize and /dev/wm/clipboard control ABI.
 *
 * Fixed-width, pointer-free transaction message shared between the kernel
 * and the compositor via /dev/gfx0 ioctls.  All unused trailing bytes and
 * reserved fields must be zero. */

#define WM_CTL_CLIP_MAX 3840u
#define WM_CTL_SIZE_MAX 32u

/* Request/reply operation codes. */
#define WM_CTL_GET_SIZE   1u
#define WM_CTL_SET_SIZE   2u
#define WM_CTL_GET_CLIP   3u
#define WM_CTL_SET_CLIP   4u
#define WM_CTL_CLEAR_CLIP 5u

/* Control node and compositor service ioctls. */
#define WM_CTL_CLEAR   0x5701u
#define GFX_WM_BIND    0x470Fu
#define GFX_WM_TAKE    0x4710u
#define GFX_WM_REPLY   0x4711u
#define GFX_WM_UNBIND  0x4712u

typedef struct {
    uint64_t epoch;
    uint64_t id;
    uint32_t op;
    int32_t  status;
    uint32_t len;
    uint32_t reserved;
    uint8_t  data[WM_CTL_CLIP_MAX];
} wm_ctl_msg_t;

_Static_assert(sizeof(wm_ctl_msg_t) == 3872,
               "wm_ctl_msg_t must be 3872 bytes (ABI)");
_Static_assert(offsetof(wm_ctl_msg_t, epoch)    == 0,  "epoch offset");
_Static_assert(offsetof(wm_ctl_msg_t, id)       == 8,  "id offset");
_Static_assert(offsetof(wm_ctl_msg_t, op)       == 16, "op offset");
_Static_assert(offsetof(wm_ctl_msg_t, status)   == 20, "status offset");
_Static_assert(offsetof(wm_ctl_msg_t, len)      == 24, "len offset");
_Static_assert(offsetof(wm_ctl_msg_t, reserved) == 28, "reserved offset");
_Static_assert(offsetof(wm_ctl_msg_t, data)     == 32, "data offset");

#endif /* _UAPI_WM_CONTROL_H */
