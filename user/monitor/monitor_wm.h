#ifndef MONITOR_WM_H
#define MONITOR_WM_H

#include <stdint.h>
#include "monitor_wm_theme.h"

#ifdef __cplusplus
extern "C" {
#endif

struct monitor_wm_config {
    const char *socket_path;
    const char *title;
    const char *probe_path;
    uint32_t    width;
    uint32_t    height;
    int              samples;     /* < 0: run until q/Close/signal; >= 0: finite rounds */
    gfx_seed_t       seed;        /* M3 palette seed (default GFX_SEED_SAGE) */
    int              dark;        /* 0 = light, 1 = dark */
    monitor_wm_tab_t initial_tab; /* Overview / CPUs / Procs */
    uint32_t         instance;    /* 0 = unnamed, >=1 = "System Monitor #<N>" */
};

int monitor_wm_run(const struct monitor_wm_config *cfg);

#ifdef __cplusplus
}
#endif

#endif /* MONITOR_WM_H */
