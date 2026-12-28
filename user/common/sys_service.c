/*
 * user/common/sys_service.c — Shared system service & hardware query bridge (GUI-6G)
 */
#include "sys_service.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static bool is_all_digits(const char *s)
{
    if (!s || s[0] == '\0') return false;
    for (size_t i = 0; s[i] != '\0'; i++) {
        if (s[i] < '0' || s[i] > '9') return false;
    }
    return true;
}

static bool has_image_ext(const char *name)
{
    if (!name) return false;
    const char *dot = strrchr(name, '.');
    if (!dot) return false;
    return strcmp(dot, ".jpg") == 0 || strcmp(dot, ".jpeg") == 0 ||
           strcmp(dot, ".bmp") == 0 || strcmp(dot, ".ppm") == 0;
}

static bool status_matches_dropbear(const char *status_path)
{
    FILE *fp = fopen(status_path, "r");
    if (!fp) return false;
    char line[160];
    bool matched = false;
    bool is_zombie = false;
    while (fgets(line, (int)sizeof(line), fp) != NULL) {
        if (strncmp(line, "Name:", 5) == 0) {
            const char *p = line + 5;
            while (*p == ' ' || *p == '\t') p++;
            char name[64];
            size_t len = 0u;
            while (p[len] != '\0' && p[len] != '\n' && p[len] != '\r' &&
                   p[len] != ' ' && p[len] != '\t' && len + 1u < sizeof(name)) {
                name[len] = p[len];
                len++;
            }
            name[len] = '\0';
            if (strcmp(name, "dropbear") == 0) {
                matched = true;
            }
        } else if (strncmp(line, "State:", 6) == 0) {
            const char *p = line + 6;
            while (*p == ' ' || *p == '\t') p++;
            if (*p == 'Z') {
                is_zombie = true;
            }
        }
    }
    fclose(fp);
    return matched && !is_zombie;
}

static bool cmdline_matches_dropbear(const char *cmdline_path)
{
    FILE *fp = fopen(cmdline_path, "r");
    if (!fp) return false;
    char buf[256];
    size_t n = fread(buf, 1u, sizeof(buf) - 1u, fp);
    fclose(fp);
    if (n == 0u) return false;
    buf[n] = '\0';

    /* argv[0] is NUL-terminated (or space-terminated in flat cmdline formats) */
    size_t arg0_len = 0u;
    while (arg0_len < n && buf[arg0_len] != '\0' && buf[arg0_len] != ' ' &&
           buf[arg0_len] != '\n' && buf[arg0_len] != '\r') {
        arg0_len++;
    }
    buf[arg0_len] = '\0';
    const char *base = strrchr(buf, '/');
    const char *prog = base ? (base + 1) : buf;
    return strcmp(prog, "dropbear") == 0;
}

sys_ssh_status_t sys_service_probe_ssh_in(const char *proc_root)
{
    sys_ssh_status_t res = { .running = false, .pid = 0 };
    const char *root = (proc_root && proc_root[0] != '\0') ? proc_root : "/proc";
    DIR *d = opendir(root);
    if (!d) {
        return res;
    }

    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (!is_all_digits(ent->d_name)) {
            continue;
        }
        char pbuf[SYS_SVC_PATH_MAX];
        struct stat st;
        int n = snprintf(pbuf, sizeof(pbuf), "%s/%s/status", root, ent->d_name);
        if (n > 0 && (size_t)n < sizeof(pbuf) && stat(pbuf, &st) == 0) {
            if (status_matches_dropbear(pbuf)) {
                res.running = true;
                res.pid = (int64_t)strtoll(ent->d_name, NULL, 10);
                break;
            }
            continue;
        }
        n = snprintf(pbuf, sizeof(pbuf), "%s/%s/cmdline", root, ent->d_name);
        if (n > 0 && (size_t)n < sizeof(pbuf) && cmdline_matches_dropbear(pbuf)) {
            res.running = true;
            res.pid = (int64_t)strtoll(ent->d_name, NULL, 10);
            break;
        }
    }

    closedir(d);
    return res;
}

sys_ssh_status_t sys_service_probe_ssh(void)
{
    return sys_service_probe_ssh_in("/proc");
}

int sys_service_start_ssh(const char *dropbear_bin)
{
    const char *bin = (dropbear_bin && dropbear_bin[0] != '\0') ? dropbear_bin : "/bin/dropbear";
    pid_t pid = fork();
    if (pid < 0) {
        return -1;
    }
    if (pid == 0) {
        pid_t grand = fork();
        if (grand < 0) {
            _exit(127);
        }
        if (grand > 0) {
            _exit(0);
        }

        sigset_t empty;
        sigemptyset(&empty);
        (void)sigprocmask(SIG_SETMASK, &empty, NULL);
        (void)signal(SIGPIPE, SIG_DFL);
        (void)signal(SIGINT, SIG_DFL);
        (void)signal(SIGTERM, SIG_DFL);
        (void)signal(SIGCHLD, SIG_DFL);

        (void)setsid();

        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            (void)dup2(devnull, STDIN_FILENO);
            (void)dup2(devnull, STDOUT_FILENO);
            (void)dup2(devnull, STDERR_FILENO);
            if (devnull > STDERR_FILENO) {
                (void)close(devnull);
            }
        }

        int max_fd = 256;
#ifdef _SC_OPEN_MAX
        long sc = sysconf(_SC_OPEN_MAX);
        if (sc > 3 && sc <= 1024) {
            max_fd = (int)sc;
        }
#endif
        for (int fd = 3; fd < max_fd; fd++) {
            (void)close(fd);
        }
        char *const argv[] = { (char *)bin, "-R", "-F", NULL };
        execv(bin, argv);
        _exit(127);
    }

    int st = 0;
    while (waitpid(pid, &st, 0) < 0) {
        if (errno != EINTR) {
            return -1;
        }
    }
    return (WIFEXITED(st) && WEXITSTATUS(st) == 0) ? 0 : -1;
}

int sys_service_stop_ssh(int64_t pid)
{
    if (pid <= 1) {
        return -1;
    }
    return kill((pid_t)pid, SIGTERM);
}

size_t sys_service_parse_external_mounts(FILE *fp, sys_mount_entry_t *out, size_t cap)
{
    if (!fp) return 0u;
    size_t count = 0u;
    char line[512];
    while (fgets(line, (int)sizeof(line), fp) != NULL) {
        if (strchr(line, '\n') == NULL && !feof(fp)) {
            int ch;
            while ((ch = fgetc(fp)) != EOF && ch != '\n') {
                /* discard remainder of oversized line */
            }
            continue;
        }
        char dev[64] = {0};
        char mp[SYS_SVC_PATH_MAX] = {0};
        char fst[32] = {0};
        if (sscanf(line, "%63s %255s %31s", dev, mp, fst) < 3) {
            continue;
        }
        if (strncmp(mp, "/mnt/", 5) != 0 || mp[5] == '\0') {
            continue;
        }
        if (out && count < cap) {
            snprintf(out[count].device, sizeof(out[count].device), "%s", dev);
            snprintf(out[count].mountpoint, sizeof(out[count].mountpoint), "%s", mp);
            snprintf(out[count].fstype, sizeof(out[count].fstype), "%s", fst);
        }
        count++;
    }
    return count;
}

size_t sys_service_list_external_mounts(sys_mount_entry_t *out, size_t cap)
{
    FILE *fp = fopen("/proc/mounts", "r");
    if (!fp) return 0u;
    size_t n = sys_service_parse_external_mounts(fp, out, cap);
    fclose(fp);
    return n;
}

void sys_service_parse_meminfo(FILE *fp, uint64_t *out_total_kb, uint64_t *out_avail_kb)
{
    uint64_t total = 0ULL;
    uint64_t avail = 0ULL;
    uint64_t free_kb = 0ULL;
    bool have_avail = false;

    if (fp) {
        char line[160];
        while (fgets(line, (int)sizeof(line), fp) != NULL) {
            unsigned long long val = 0ULL;
            if (sscanf(line, "MemTotal: %llu", &val) == 1) {
                total = (uint64_t)val;
            } else if (sscanf(line, "MemAvailable: %llu", &val) == 1) {
                avail = (uint64_t)val;
                have_avail = true;
            } else if (sscanf(line, "MemFree: %llu", &val) == 1) {
                free_kb = (uint64_t)val;
            }
        }
    }
    if (out_total_kb) *out_total_kb = total;
    if (out_avail_kb) *out_avail_kb = have_avail ? avail : free_kb;
}

static void read_ipv4(char *out, size_t cap, bool *has_ip)
{
    if (has_ip) *has_ip = false;
    if (out && cap > 0u) {
        snprintf(out, cap, "Unavailable");
    }
#if !defined(OS01_HOST_TEST) && defined(SYS_getifaddr)
    int64_t ip = syscall(SYS_getifaddr, 0, 0, 0);
    if (ip > 0 && out && cap >= 16u) {
        const unsigned char *b = (const unsigned char *)&ip;
        snprintf(out, cap, "%u.%u.%u.%u",
                 (unsigned)b[0], (unsigned)b[1], (unsigned)b[2], (unsigned)b[3]);
        if (has_ip) *has_ip = true;
    }
#endif
}

void sys_service_read_sysinfo(sys_info_snapshot_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));

    struct utsname u;
    if (uname(&u) == 0) {
        snprintf(out->sysname, sizeof(out->sysname), "%s", u.sysname);
        snprintf(out->release, sizeof(out->release), "%s", u.release);
        snprintf(out->machine, sizeof(out->machine), "%s", u.machine);
    } else {
        snprintf(out->sysname, sizeof(out->sysname), "OS01");
        snprintf(out->release, sizeof(out->release), "unknown");
        snprintf(out->machine, sizeof(out->machine), "unknown");
    }

    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0 && ts.tv_sec >= 0) {
        out->uptime_sec = (uint64_t)ts.tv_sec;
    }

    FILE *fp = fopen("/proc/meminfo", "r");
    if (fp) {
        sys_service_parse_meminfo(fp, &out->mem_total_kb, &out->mem_avail_kb);
        fclose(fp);
    }

    read_ipv4(out->ip_addr, sizeof(out->ip_addr), &out->has_ip);
    out->wifi_available = false; /* No wireless driver stack in OS01 kernel */
}

size_t sys_service_list_wallpapers(const char *dir_path,
                                   char out_paths[][SYS_SVC_PATH_MAX],
                                   size_t cap)
{
    const char *dir = (dir_path && dir_path[0] != '\0') ? dir_path : "/usr/share/wallpapers";
    DIR *d = opendir(dir);
    if (!d) return 0u;

    size_t count = 0u;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (ent->d_name[0] == '.' || !has_image_ext(ent->d_name)) {
            continue;
        }
        if (out_paths && count < cap) {
            int n = snprintf(out_paths[count], SYS_SVC_PATH_MAX, "%s/%s", dir, ent->d_name);
            if (n <= 0 || (size_t)n >= SYS_SVC_PATH_MAX) {
                continue;
            }
        }
        count++;
    }
    closedir(d);

    /* Simple deterministic insertion sort by path */
    if (out_paths && count > 1u) {
        size_t limit = (count < cap) ? count : cap;
        for (size_t i = 1u; i < limit; i++) {
            char key[SYS_SVC_PATH_MAX];
            memcpy(key, out_paths[i], sizeof(key));
            size_t j = i;
            while (j > 0u && strcmp(out_paths[j - 1u], key) > 0) {
                memcpy(out_paths[j], out_paths[j - 1u], sizeof(key));
                j--;
            }
            memcpy(out_paths[j], key, sizeof(key));
        }
    }
    if (!out_paths) {
        return count;
    }
    return (count < cap) ? count : cap;
}

static bool parse_wxh_token(const char *s, uint32_t *out_w, uint32_t *out_h)
{
    if (!s || !out_w || !out_h) return false;
    while (*s != '\0') {
        if (*s >= '0' && *s <= '9') {
            unsigned long w = 0ul;
            const char *p = s;
            while (*p >= '0' && *p <= '9') {
                w = w * 10ul + (unsigned long)(*p - '0');
                p++;
                if (w > 7680ul) {
                    while (*p >= '0' && *p <= '9') p++;
                    break;
                }
            }
            if (w <= 7680ul && (*p == 'x' || *p == 'X') && p[1] >= '0' && p[1] <= '9') {
                p++;
                unsigned long h = 0ul;
                while (*p >= '0' && *p <= '9') {
                    h = h * 10ul + (unsigned long)(*p - '0');
                    p++;
                    if (h > 4320ul) {
                        while (*p >= '0' && *p <= '9') p++;
                        break;
                    }
                }
                if (w >= 320ul && h >= 200ul && h <= 4320ul) {
                    *out_w = (uint32_t)w;
                    *out_h = (uint32_t)h;
                    return true;
                }
            }
            s = p;
        } else {
            s++;
        }
    }
    return false;
}

void sys_service_parse_setres_list(const char *text, sys_display_modes_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    if (!text) return;

    const char *p = text;
    while (*p != '\0') {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        char line[160];
        if (len >= sizeof(line)) len = sizeof(line) - 1u;
        memcpy(line, p, len);
        line[len] = '\0';

        uint32_t w = 0u, h = 0u;
        if (parse_wxh_token(line, &w, &h)) {
            if (strstr(line, "current") != NULL || strstr(line, "Current") != NULL ||
                strchr(line, '*') != NULL) {
                out->current_w = w;
                out->current_h = h;
                out->has_current = true;
            }
            /* Deduplicate into mode list */
            bool dup = false;
            for (size_t i = 0; i < out->count; i++) {
                if (out->modes[i].width == w && out->modes[i].height == h) {
                    dup = true;
                    break;
                }
            }
            if (!dup && out->count < SYS_SVC_MAX_MODES) {
                out->modes[out->count].width = w;
                out->modes[out->count].height = h;
                out->count++;
            }
        }

        if (!nl) break;
        p = nl + 1;
    }
}
