#ifndef MONITOR_WM_H
#define MONITOR_WM_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct monitor_wm_config {
    const char *socket_path;
    const char *title;
    const char *probe_path;
    uint32_t    width;
    uint32_t    height;
    int         samples; /* < 0: run until q/Close/signal; >= 0: finite rounds */
};

int monitor_wm_run(const struct monitor_wm_config *cfg);

#ifdef __cplusplus
}
#endif

#endif /* MONITOR_WM_H */
