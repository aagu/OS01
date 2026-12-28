/*
 * user/common/sys_service.h — Shared system service & hardware query bridge (GUI-6G)
 *
 * Used by both /bin/settings and /bin/wm_shell Control Center.
 * Pure C11, zero floating-point, bounded fixed buffers.
 */
#ifndef OS01_SYS_SERVICE_H
#define OS01_SYS_SERVICE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SYS_SVC_MAX_MOUNTS      12u
#define SYS_SVC_MAX_WALLPAPERS  16u
#define SYS_SVC_MAX_MODES       16u
#define SYS_SVC_PATH_MAX        256u

typedef struct sys_ssh_status {
    bool    running;
    int64_t pid;
} sys_ssh_status_t;

typedef struct sys_mount_entry {
    char device[64];
    char mountpoint[SYS_SVC_PATH_MAX];
    char fstype[32];
} sys_mount_entry_t;

typedef struct sys_display_mode {
    uint32_t width;
    uint32_t height;
} sys_display_mode_t;

typedef struct sys_display_modes {
    sys_display_mode_t modes[SYS_SVC_MAX_MODES];
    size_t             count;
    uint32_t           current_w;
    uint32_t           current_h;
    bool               has_current;
} sys_display_modes_t;

typedef struct sys_info_snapshot {
    char     sysname[64];
    char     release[64];
    char     machine[64];
    char     ip_addr[32];
    bool     has_ip;
    uint64_t uptime_sec;
    uint64_t mem_total_kb;
    uint64_t mem_avail_kb;
    bool     wifi_available;
} sys_info_snapshot_t;

/* SSH (dropbear) detection (/proc/<pid>/status + cmdline fallback) and start/stop control */
sys_ssh_status_t sys_service_probe_ssh_in(const char *proc_root);
sys_ssh_status_t sys_service_probe_ssh(void);
int sys_service_start_ssh(const char *dropbear_bin);
int sys_service_stop_ssh(int64_t pid);

/* External mounts under /mnt/ */
size_t sys_service_parse_external_mounts(FILE *fp, sys_mount_entry_t *out, size_t cap);
size_t sys_service_list_external_mounts(sys_mount_entry_t *out, size_t cap);

/* System info snapshot (uname + CLOCK_MONOTONIC + /proc/meminfo + SYS_getifaddr) */
void sys_service_parse_meminfo(FILE *fp, uint64_t *out_total_kb, uint64_t *out_avail_kb);
void sys_service_read_sysinfo(sys_info_snapshot_t *out);

/* Wallpaper enumeration */
size_t sys_service_list_wallpapers(const char *dir_path,
                                   char out_paths[][SYS_SVC_PATH_MAX],
                                   size_t cap);

/* Display mode parser for `setres -l` output */
void sys_service_parse_setres_list(const char *text, sys_display_modes_t *out);

#ifdef __cplusplus
}
#endif

#endif /* OS01_SYS_SERVICE_H */
