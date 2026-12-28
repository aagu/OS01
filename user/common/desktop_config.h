/*
 * user/common/desktop_config.h — Atomic desktop configuration (/etc/os01-desktop.conf)
 *
 * Shared between /bin/settings and /bin/wm_shell (GUI-6G).
 * Pure C11, zero floating-point, bounded paths (256 bytes).
 */
#ifndef OS01_DESKTOP_CONFIG_H
#define OS01_DESKTOP_CONFIG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DESKTOP_CONF_DEFAULT_PATH   "/etc/os01-desktop.conf"
#define DESKTOP_CONF_PATH_MAX       256u
#define DESKTOP_CONF_DEFAULT_WP     "/usr/share/wallpapers/default.jpg"

typedef struct desktop_config {
    uint32_t scale_pct;      /* 100, 125, 150, 200 */
    uint32_t theme_seed;     /* 0=sage, 1=slate, 2=orchid, 3=clay */
    bool     dark_mode;
    uint8_t  focus_ring_dp;  /* 0, 1, or 2 */
    bool     tty_sync;       /* true -> sync scale via setscale --all */
    char     wallpaper[DESKTOP_CONF_PATH_MAX];
} desktop_config_t;

typedef struct desktop_config_watch {
    char             path[DESKTOP_CONF_PATH_MAX];
    uint64_t         last_ino;
    int64_t          last_mtime;
    int64_t          last_size;
    desktop_config_t last_cfg;
    bool             has_last_cfg;
    bool             initialized;
} desktop_config_watch_t;

void desktop_config_defaults(desktop_config_t *cfg);
const char *desktop_config_default_path(void);
bool desktop_config_equals(const desktop_config_t *a, const desktop_config_t *b);

const char *desktop_config_seed_to_str(uint32_t seed);
bool desktop_config_parse_seed(const char *s, uint32_t *out_seed);
bool desktop_config_scale_is_valid(uint32_t scale_pct);

/* Load key=value config from path (NULL -> default path).
 * Returns 0 on success, -1 if file missing/unreadable (cfg still gets defaults). */
int desktop_config_load(const char *path, desktop_config_t *cfg);

/* Atomically save config via <path>.tmp.<pid> + fflush + fsync + rename().
 * Returns 0 on success, -1 on error. */
int desktop_config_save(const char *path, const desktop_config_t *cfg);

/* Change watcher based on stat() (st_ino, st_mtime, st_size) + config equality. */
void desktop_config_watch_init(desktop_config_watch_t *w,
                               const char *path,
                               const desktop_config_t *initial_cfg);
void desktop_config_watch_mark_saved(desktop_config_watch_t *w,
                                     const desktop_config_t *saved_cfg);
bool desktop_config_watch_poll(desktop_config_watch_t *w, desktop_config_t *out_cfg);

#ifdef __cplusplus
}
#endif

#endif /* OS01_DESKTOP_CONFIG_H */
