#ifndef OS01_WM_CONTROL_H
#define OS01_WM_CONTROL_H

#include <stdint.h>
#include <uapi/wm_control.h>
#include "wm_server.h"

#ifdef __cplusplus
extern "C" {
#endif

void wm_control_dispatch(wm_server_t *srv, wm_ctl_msg_t *msg);
int  wm_control_drain(wm_server_t *srv, int fd);

#ifdef __cplusplus
}
#endif

#endif /* OS01_WM_CONTROL_H */
