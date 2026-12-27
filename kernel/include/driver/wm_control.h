#ifndef _DRIVER_WM_CONTROL_H
#define _DRIVER_WM_CONTROL_H

#include <stdbool.h>
#include <stdint.h>
#include <uapi/wm_control.h>

struct file;
struct poll_table;

/* Kernel-private WM control transaction queue.
 *
 * `view` is an opaque compositor view identity (gfx_view_t *); it is
 * never dereferenced by this module.  Callers holding display_state_lock
 * call wm_ctl_bind() and wm_ctl_revoke() (lock order:
 * display_state_lock -> wm_ctl lock). */

void     wm_ctl_init(void);
int      wm_ctl_publish(void);
bool     wm_ctl_is_file(const struct file *f);
int      wm_ctl_bind(const void *view);
int      wm_ctl_unbind(const void *view);
void     wm_ctl_revoke(const void *view);
uint64_t wm_ctl_epoch(void);
int      wm_ctl_submit(wm_ctl_msg_t *msg);
int      wm_ctl_take(const void *view, void *user);
int      wm_ctl_reply(const void *view, const void *user);
uint32_t wm_ctl_poll(const void *view, uint32_t requested, struct poll_table *pt);

#endif /* _DRIVER_WM_CONTROL_H */
