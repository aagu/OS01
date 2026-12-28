/*
 * user/common/desktop_config.c — Atomic desktop configuration (/etc/os01-desktop.conf)
 */
#include "desktop_config.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

void desktop_config_defaults(desktop_config_t *cfg)
{
    if (!cfg) return;
    memset(cfg, 0, sizeof(*cfg));
    cfg->scale_pct = 100u;
    cfg->theme_seed = 0u; /* sage */
    cfg->dark_mode = false;
    cfg->focus_ring_dp = 2u;
    cfg->tty_sync = false;
    snprintf(cfg->wallpaper, sizeof(cfg->wallpaper), "%s", DESKTOP_CONF_DEFAULT_WP);
}

const char *desktop_config_default_path(void)
{
    const char *env = getenv("OS01_DESKTOP_CONF");
    if (env && env[0] != '\0') {
        return env;
    }
    return DESKTOP_CONF_DEFAULT_PATH;
}

bool desktop_config_equals(const desktop_config_t *a, const desktop_config_t *b)
{
    if (!a || !b) return false;
    return a->scale_pct == b->scale_pct &&
           a->theme_seed == b->theme_seed &&
           a->dark_mode == b->dark_mode &&
           a->focus_ring_dp == b->focus_ring_dp &&
           a->tty_sync == b->tty_sync &&
           strcmp(a->wallpaper, b->wallpaper) == 0;
}

const char *desktop_config_seed_to_str(uint32_t seed)
{
    switch (seed) {
    case 1u: return "slate";
    case 2u: return "orchid";
    case 3u: return "clay";
    default: return "sage";
    }
}

bool desktop_config_parse_seed(const char *s, uint32_t *out_seed)
{
    if (!s || !out_seed) return false;
    if (strcmp(s, "sage") == 0 || strcmp(s, "0") == 0) {
        *out_seed = 0u;
        return true;
    }
    if (strcmp(s, "slate") == 0 || strcmp(s, "1") == 0) {
        *out_seed = 1u;
        return true;
    }
    if (strcmp(s, "orchid") == 0 || strcmp(s, "2") == 0) {
        *out_seed = 2u;
        return true;
    }
    if (strcmp(s, "clay") == 0 || strcmp(s, "3") == 0) {
        *out_seed = 3u;
        return true;
    }
    return false;
}

bool desktop_config_scale_is_valid(uint32_t scale_pct)
{
    return scale_pct == 100u || scale_pct == 125u ||
           scale_pct == 150u || scale_pct == 200u;
}

static void trim_eol(char *s)
{
    size_t len = strlen(s);
    while (len > 0u && (s[len - 1u] == '\n' || s[len - 1u] == '\r' ||
                        s[len - 1u] == ' '  || s[len - 1u] == '\t')) {
        s[--len] = '\0';
    }
}

static bool wallpaper_value_is_valid(const char *v)
{
    if (!v || v[0] == '\0') return false;
    if (strcmp(v, "none") == 0) return true;
    if (v[0] != '/') return false;
    size_t len = strlen(v);
    if (len >= DESKTOP_CONF_PATH_MAX) return false;
    for (size_t i = 0u; i < len; i++) {
        if ((unsigned char)v[i] < 0x20u) return false;
    }
    const char *seg = v;
    while (*seg != '\0') {
        while (*seg == '/') seg++;
        if (*seg == '\0') break;
        const char *end = seg;
        while (*end != '\0' && *end != '/') end++;
        if ((size_t)(end - seg) == 2u && seg[0] == '.' && seg[1] == '.') {
            return false;
        }
        seg = end;
    }
    return true;
}

static bool parse_strict_ulong(const char *v, unsigned long *out)
{
    if (!v || !out || v[0] < '0' || v[0] > '9') return false;
    errno = 0;
    char *end = NULL;
    unsigned long val = strtoul(v, &end, 10);
    if (errno != 0 || end == v || *end != '\0') return false;
    *out = val;
    return true;
}

int desktop_config_load(const char *path, desktop_config_t *cfg)
{
    if (!cfg) return -1;
    desktop_config_defaults(cfg);

    const char *p = (path && path[0] != '\0') ? path : desktop_config_default_path();
    FILE *fp = fopen(p, "r");
    if (!fp) {
        return -1;
    }

    char line[384];
    while (fgets(line, (int)sizeof(line), fp) != NULL) {
        if (strchr(line, '\n') == NULL && !feof(fp)) {
            int ch;
            while ((ch = fgetc(fp)) != EOF && ch != '\n') {
                /* discard remainder of oversized line */
            }
            continue;
        }
        trim_eol(line);
        if (line[0] == '\0' || line[0] == '#') {
            continue;
        }
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        const char *k = line;
        const char *v = eq + 1;

        if (strcmp(k, "scale") == 0) {
            unsigned long val = 0ul;
            if (parse_strict_ulong(v, &val) && desktop_config_scale_is_valid((uint32_t)val)) {
                cfg->scale_pct = (uint32_t)val;
            }
        } else if (strcmp(k, "seed") == 0) {
            uint32_t s = 0u;
            if (desktop_config_parse_seed(v, &s)) {
                cfg->theme_seed = s;
            }
        } else if (strcmp(k, "dark") == 0) {
            if (strcmp(v, "1") == 0 || strcmp(v, "true") == 0) {
                cfg->dark_mode = true;
            } else if (strcmp(v, "0") == 0 || strcmp(v, "false") == 0) {
                cfg->dark_mode = false;
            }
        } else if (strcmp(k, "focus_ring") == 0) {
            unsigned long val = 0ul;
            if (parse_strict_ulong(v, &val) && val <= 2ul) {
                cfg->focus_ring_dp = (uint8_t)val;
            }
        } else if (strcmp(k, "tty_sync") == 0) {
            if (strcmp(v, "1") == 0 || strcmp(v, "true") == 0) {
                cfg->tty_sync = true;
            } else if (strcmp(v, "0") == 0 || strcmp(v, "false") == 0) {
                cfg->tty_sync = false;
            }
        } else if (strcmp(k, "wallpaper") == 0) {
            if (wallpaper_value_is_valid(v)) {
                snprintf(cfg->wallpaper, sizeof(cfg->wallpaper), "%s", v);
            }
        }
    }

    fclose(fp);
    return 0;
}

int desktop_config_save(const char *path, const desktop_config_t *cfg)
{
    if (!cfg) return -1;
    const char *p = (path && path[0] != '\0') ? path : desktop_config_default_path();
    char tmp[DESKTOP_CONF_PATH_MAX + 32u];
    int n = snprintf(tmp, sizeof(tmp), "%s.tmp.%ld", p, (long)getpid());
    if (n <= 0 || (size_t)n >= sizeof(tmp)) {
        return -1;
    }

    int flags = O_WRONLY | O_CREAT | O_EXCL;
#ifdef O_NOFOLLOW
    flags |= O_NOFOLLOW;
#endif
    int fd = open(tmp, flags, 0644);
    if (fd < 0) {
        return -1;
    }
    FILE *fp = fdopen(fd, "w");
    if (!fp) {
        (void)close(fd);
        (void)unlink(tmp);
        return -1;
    }

    uint32_t sc = desktop_config_scale_is_valid(cfg->scale_pct) ? cfg->scale_pct : 100u;
    uint32_t sd = (cfg->theme_seed <= 3u) ? cfg->theme_seed : 0u;
    uint8_t fr = (cfg->focus_ring_dp <= 2u) ? cfg->focus_ring_dp : 2u;
    const char *wp = wallpaper_value_is_valid(cfg->wallpaper)
                         ? cfg->wallpaper
                         : DESKTOP_CONF_DEFAULT_WP;

    int w = fprintf(fp,
                    "# Craton OS01 Desktop Configuration\n"
                    "scale=%u\n"
                    "seed=%s\n"
                    "dark=%d\n"
                    "focus_ring=%u\n"
                    "tty_sync=%d\n"
                    "wallpaper=%s\n",
                    (unsigned)sc,
                    desktop_config_seed_to_str(sd),
                    cfg->dark_mode ? 1 : 0,
                    (unsigned)fr,
                    cfg->tty_sync ? 1 : 0,
                    wp);
    if (w < 0 || fflush(fp) != 0 || fsync(fileno(fp)) != 0) {
        fclose(fp);
        (void)unlink(tmp);
        return -1;
    }
    if (fclose(fp) != 0) {
        (void)unlink(tmp);
        return -1;
    }

    if (rename(tmp, p) != 0) {
        (void)unlink(tmp);
        return -1;
    }

    /* Best-effort parent directory fsync */
    const char *slash = strrchr(p, '/');
    char dir[DESKTOP_CONF_PATH_MAX];
    if (!slash) {
        snprintf(dir, sizeof(dir), ".");
    } else if (slash == p) {
        snprintf(dir, sizeof(dir), "/");
    } else {
        size_t dlen = (size_t)(slash - p);
        if (dlen < sizeof(dir)) {
            memcpy(dir, p, dlen);
            dir[dlen] = '\0';
        } else {
            dir[0] = '\0';
        }
    }
    if (dir[0] != '\0') {
        int dfd = open(dir, O_RDONLY);
        if (dfd >= 0) {
            if (fsync(dfd) != 0 && errno != EINVAL && errno != EBADF && errno != EROFS) {
                /* ignore non-fatal dir fsync error after successful rename */
            }
            (void)close(dfd);
        }
    }
    return 0;
}

void desktop_config_watch_init(desktop_config_watch_t *w,
                               const char *path,
                               const desktop_config_t *initial_cfg)
{
    if (!w) return;
    memset(w, 0, sizeof(*w));
    const char *p = (path && path[0] != '\0') ? path : desktop_config_default_path();
    int pn = snprintf(w->path, sizeof(w->path), "%s", p);
    if (pn <= 0 || (size_t)pn >= sizeof(w->path)) {
        w->path[0] = '\0';
        return;
    }

    if (initial_cfg) {
        w->last_cfg = *initial_cfg;
        w->has_last_cfg = true;
    } else if (desktop_config_load(w->path, &w->last_cfg) == 0) {
        w->has_last_cfg = true;
    }

    struct stat st;
    if (stat(w->path, &st) == 0) {
        w->last_ino = (uint64_t)st.st_ino;
        w->last_mtime = (int64_t)st.st_mtime;
        w->last_size = (int64_t)st.st_size;
        w->initialized = true;
    }
}

void desktop_config_watch_mark_saved(desktop_config_watch_t *w,
                                     const desktop_config_t *saved_cfg)
{
    if (!w || w->path[0] == '\0') return;
    if (saved_cfg) {
        w->last_cfg = *saved_cfg;
        w->has_last_cfg = true;
    }
    struct stat st;
    if (stat(w->path, &st) == 0) {
        w->last_ino = (uint64_t)st.st_ino;
        w->last_mtime = (int64_t)st.st_mtime;
        w->last_size = (int64_t)st.st_size;
        w->initialized = true;
    }
}

bool desktop_config_watch_poll(desktop_config_watch_t *w, desktop_config_t *out_cfg)
{
    if (!w || !out_cfg || w->path[0] == '\0') return false;
    struct stat st;
    if (stat(w->path, &st) != 0) {
        return false;
    }
    uint64_t ino = (uint64_t)st.st_ino;
    int64_t mtime = (int64_t)st.st_mtime;
    int64_t size = (int64_t)st.st_size;
    if (!w->initialized || ino != w->last_ino ||
        mtime != w->last_mtime || size != w->last_size) {
        w->last_ino = ino;
        w->last_mtime = mtime;
        w->last_size = size;
        w->initialized = true;
        desktop_config_t next;
        if (desktop_config_load(w->path, &next) != 0) {
            return false;
        }
        if (w->has_last_cfg && desktop_config_equals(&next, &w->last_cfg)) {
            return false;
        }
        w->last_cfg = next;
        w->has_last_cfg = true;
        *out_cfg = next;
        return true;
    }
    return false;
}
