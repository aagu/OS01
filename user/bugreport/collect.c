#include "bugreport.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/time.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static uint64_t monotonic_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0)
        return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000L);
    return 0;
}

static uint64_t realtime_sec(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) == 0 && ts.tv_sec > 0)
        return (uint64_t)ts.tv_sec;
    return monotonic_ms() / 1000u;
}

static void record_item(struct bugreport_manifest *mf, const char *rel_path,
                        const char *status, uint64_t bytes,
                        uint64_t dur_ms, int err_code)
{
    if (!mf || mf->item_count >= BUGREPORT_MAX_ITEMS)
        return;
    struct bugreport_item *it = &mf->items[mf->item_count++];
    snprintf(it->path, sizeof(it->path), "%s", rel_path);
    snprintf(it->status, sizeof(it->status), "%s", status);
    it->bytes = bytes;
    it->duration_ms = dur_ms;
    it->err_code = err_code;
}

static int ensure_dir(const char *path)
{
    if (mkdir(path, 0755) == 0 || errno == EEXIST)
        return 0;
    return -errno;
}

static void read_small_text(const char *path, char *out, size_t cap,
                            const char *fallback)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        snprintf(out, cap, "%s", fallback);
        return;
    }
    ssize_t n = read(fd, out, cap - 1u);
    close(fd);
    if (n <= 0) {
        snprintf(out, cap, "%s", fallback);
        return;
    }
    out[n] = '\0';
    while (n > 0 && (out[n - 1] == '\n' || out[n - 1] == '\r' || out[n - 1] == ' ')) {
        out[n - 1] = '\0';
        n--;
    }
    if (out[0] == '\0')
        snprintf(out, cap, "%s", fallback);
}

static void collect_file(struct bugreport_manifest *mf, const char *stage_dir,
                         const char *src_path, const char *rel_dst,
                         size_t max_bytes, bool treat_enoent_skipped,
                         uint8_t *io_buf)
{
    uint64_t t0 = monotonic_ms();
    int sfd = open(src_path, O_RDONLY);
    if (sfd < 0) {
        int e = errno;
        const char *st = (treat_enoent_skipped && e == ENOENT) ? "skipped" : "error";
        record_item(mf, rel_dst, st, 0, monotonic_ms() - t0, e);
        return;
    }

    char dst_path[256];
    snprintf(dst_path, sizeof(dst_path), "%s/%s", stage_dir, rel_dst);
    int dfd = open(dst_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (dfd < 0) {
        int e = errno;
        close(sfd);
        record_item(mf, rel_dst, "error", 0, monotonic_ms() - t0, e);
        return;
    }

    uint64_t total = 0;
    int err = 0;
    while (total < (uint64_t)max_bytes) {
        size_t want = BUGREPORT_IO_BUF_SIZE;
        if ((uint64_t)want > (uint64_t)max_bytes - total)
            want = (size_t)((uint64_t)max_bytes - total);
        ssize_t n = read(sfd, io_buf, want);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            err = errno;
            break;
        }
        if (n == 0)
            break;
        ssize_t off = 0;
        while (off < n) {
            ssize_t w = write(dfd, io_buf + off, (size_t)(n - off));
            if (w < 0) {
                if (errno == EINTR)
                    continue;
                err = errno;
                break;
            }
            off += w;
        }
        if (err != 0)
            break;
        total += (uint64_t)n;
    }

    close(dfd);
    close(sfd);
    record_item(mf, rel_dst, (err == 0) ? "ok" : "error",
                total, monotonic_ms() - t0, err);
}

static void collect_statfs(struct bugreport_manifest *mf, const char *stage_dir)
{
    uint64_t t0 = monotonic_ms();
#ifdef OS01_HOST_TEST
    struct statfs sf;
    if (statfs("/", &sf) != 0) {
        record_item(mf, "proc/statfs.txt", "error", 0, monotonic_ms() - t0, errno);
        return;
    }

    char dst_path[256];
    snprintf(dst_path, sizeof(dst_path), "%s/proc/statfs.txt", stage_dir);
    int fd = open(dst_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        record_item(mf, "proc/statfs.txt", "error", 0, monotonic_ms() - t0, errno);
        return;
    }

    char txt[512];
    int n = snprintf(txt, sizeof(txt),
                     "mount=/\n"
                     "f_type=0x%lx\n"
                     "f_bsize=%ld\n"
                     "f_blocks=%ld\n"
                     "f_bfree=%ld\n"
                     "f_bavail=%ld\n"
                     "f_files=%ld\n"
                     "f_ffree=%ld\n",
                     (unsigned long)sf.f_type, sf.f_bsize, sf.f_blocks,
                     sf.f_bfree, sf.f_bavail, sf.f_files, sf.f_ffree);
    uint64_t written = 0;
    if (n > 0) {
        size_t len = (size_t)n;
        if (len >= sizeof(txt))
            len = sizeof(txt) - 1u;
        ssize_t w = write(fd, txt, len);
        if (w > 0)
            written = (uint64_t)w;
    }
    close(fd);
    record_item(mf, "proc/statfs.txt", "ok", written, monotonic_ms() - t0, 0);
#else
    (void)stage_dir;
    record_item(mf, "proc/statfs.txt", "missing", 0, monotonic_ms() - t0, ENOSYS);
#endif
}

static bool is_numeric_name(const char *s)
{
    if (!s || s[0] == '\0')
        return false;
    for (const char *p = s; *p; p++) {
        if (!isdigit((unsigned char)*p))
            return false;
    }
    return true;
}

static void collect_pid_fds(struct bugreport_manifest *mf, const char *stage_dir,
                            const char *pid_str, const char *rel_dst)
{
    uint64_t t0 = monotonic_ms();
    char fd_dir[128];
    snprintf(fd_dir, sizeof(fd_dir), "/proc/%s/fd", pid_str);

    DIR *d = opendir(fd_dir);
    if (!d) {
        int e = errno;
        record_item(mf, rel_dst, (e == ENOENT) ? "skipped" : "error",
                    0, monotonic_ms() - t0, e);
        return;
    }

    char dst_path[256];
    snprintf(dst_path, sizeof(dst_path), "%s/%s", stage_dir, rel_dst);
    int out_fd = open(dst_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (out_fd < 0) {
        int e = errno;
        closedir(d);
        record_item(mf, rel_dst, "error", 0, monotonic_ms() - t0, e);
        return;
    }

    uint64_t total = 0;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (!is_numeric_name(ent->d_name))
            continue;
        char entry_path[160];
        snprintf(entry_path, sizeof(entry_path), "%s/%s", fd_dir, ent->d_name);
        char target[192];
        ssize_t n = readlink(entry_path, target, sizeof(target) - 1u);
        if (n < 0 && errno == EINVAL) {
            /* OS01 procfs currently exposes /proc/<pid>/fd/<n> as a VFS_FILE */
            int efd = open(entry_path, O_RDONLY | O_NONBLOCK);
            if (efd < 0)
                continue;
            n = read(efd, target, sizeof(target) - 1u);
            close(efd);
        }
        if (n <= 0)
            continue;
        target[n] = '\0';
        while (n > 0 && (target[n - 1] == '\n' || target[n - 1] == '\r')) {
            target[n - 1] = '\0';
            n--;
        }
        char line[256];
        int ln = snprintf(line, sizeof(line), "%s -> %s\n", ent->d_name, target);
        if (ln > 0) {
            size_t len = (size_t)ln;
            if (len >= sizeof(line))
                len = sizeof(line) - 1u;
            ssize_t w = write(out_fd, line, len);
            if (w > 0)
                total += (uint64_t)w;
        }
    }

    closedir(d);
    close(out_fd);
    record_item(mf, rel_dst, "ok", total, monotonic_ms() - t0, 0);
}

static void collect_pids(struct bugreport_manifest *mf, const char *stage_dir,
                         uint8_t *io_buf)
{
    DIR *d = opendir("/proc");
    if (!d)
        return;

    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (!is_numeric_name(ent->d_name))
            continue;
        char pid_dir[256];
        snprintf(pid_dir, sizeof(pid_dir), "%s/proc/pids/%s", stage_dir, ent->d_name);
        if (ensure_dir(pid_dir) != 0)
            continue;

        char src[128];
        char rel[128];

        snprintf(src, sizeof(src), "/proc/%s/status", ent->d_name);
        snprintf(rel, sizeof(rel), "proc/pids/%s/status.txt", ent->d_name);
        collect_file(mf, stage_dir, src, rel, BUGREPORT_ITEM_CAP, true, io_buf);

        snprintf(src, sizeof(src), "/proc/%s/maps", ent->d_name);
        snprintf(rel, sizeof(rel), "proc/pids/%s/maps.txt", ent->d_name);
        collect_file(mf, stage_dir, src, rel, BUGREPORT_ITEM_CAP, true, io_buf);

        snprintf(rel, sizeof(rel), "proc/pids/%s/fd.txt", ent->d_name);
        collect_pid_fds(mf, stage_dir, ent->d_name, rel);
    }
    closedir(d);
}

static void collect_command(struct bugreport_manifest *mf, const char *stage_dir,
                            const char *rel_dst, const char *bin_path,
                            char *const argv[], uint8_t *io_buf)
{
    uint64_t t0 = monotonic_ms();
    struct stat st;
    if (stat(bin_path, &st) != 0) {
        record_item(mf, rel_dst, "skipped", 0, monotonic_ms() - t0, errno);
        return;
    }

    int pfd[2];
    if (pipe(pfd) != 0) {
        record_item(mf, rel_dst, "error", 0, monotonic_ms() - t0, errno);
        return;
    }

    pid_t pid = fork();
    if (pid < 0) {
        int e = errno;
        close(pfd[0]);
        close(pfd[1]);
        record_item(mf, rel_dst, "error", 0, monotonic_ms() - t0, e);
        return;
    }

    if (pid == 0) {
        close(pfd[0]);
        (void)dup2(pfd[1], STDOUT_FILENO);
        (void)dup2(pfd[1], STDERR_FILENO);
        close(pfd[1]);
        execv(bin_path, argv);
        _exit(127);
    }

    close(pfd[1]);
    int fl = fcntl(pfd[0], F_GETFL, 0);
    if (fl >= 0)
        (void)fcntl(pfd[0], F_SETFL, fl | O_NONBLOCK);

    char dst_path[256];
    snprintf(dst_path, sizeof(dst_path), "%s/%s", stage_dir, rel_dst);
    int dfd = open(dst_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (dfd < 0) {
        int e = errno;
        close(pfd[0]);
        kill(pid, SIGKILL);
        waitpid(pid, NULL, 0);
        record_item(mf, rel_dst, "error", 0, monotonic_ms() - t0, e);
        return;
    }

    uint64_t deadline = t0 + BUGREPORT_CMD_TIMEOUT_MS;
    uint64_t total = 0;
    bool timed_out = false;

    for (;;) {
        uint64_t now = monotonic_ms();
        if (now >= deadline) {
            timed_out = true;
            break;
        }
        int rem_ms = (int)(deadline - now);
        struct pollfd p = { .fd = pfd[0], .events = POLLIN, .revents = 0 };
        int prc = poll(&p, 1, rem_ms);
        if (prc < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (prc == 0) {
            timed_out = true;
            break;
        }
        if (p.revents & (POLLIN | POLLHUP)) {
            ssize_t n = read(pfd[0], io_buf, BUGREPORT_IO_BUF_SIZE);
            if (n > 0) {
                if (total < BUGREPORT_ITEM_CAP) {
                    size_t take = (size_t)n;
                    if (total + take > BUGREPORT_ITEM_CAP)
                        take = (size_t)(BUGREPORT_ITEM_CAP - total);
                    ssize_t w = write(dfd, io_buf, take);
                    if (w > 0)
                        total += (uint64_t)w;
                }
            } else if (n == 0) {
                break;
            } else if (errno != EAGAIN && errno != EINTR) {
                break;
            }
        }
        if (p.revents & POLLERR)
            break;
    }

    close(pfd[0]);
    close(dfd);

    if (timed_out)
        kill(pid, SIGKILL);
    int wstatus = 0;
    while (waitpid(pid, &wstatus, 0) < 0) {
        if (errno != EINTR)
            break;
    }

    const char *status_str = timed_out ? "timeout" : "ok";
    int err_code = timed_out ? ETIMEDOUT : 0;
    if (!timed_out && WIFEXITED(wstatus) && WEXITSTATUS(wstatus) != 0)
        err_code = WEXITSTATUS(wstatus);

    record_item(mf, rel_dst, status_str, total, monotonic_ms() - t0, err_code);
}

int bugreport_collect_all(const char *stage_dir, const char *note,
                          struct bugreport_manifest *mf)
{
    if (!stage_dir || !mf)
        return -EINVAL;

    memset(mf, 0, sizeof(*mf));
    mf->timestamp_utc = realtime_sec();
    snprintf(mf->compression, sizeof(mf->compression), "gzip");
    if (note)
        snprintf(mf->note, sizeof(mf->note), "%s", note);

    struct utsname un;
    if (uname(&un) == 0) {
        snprintf(mf->sysname, sizeof(mf->sysname), "%s", un.sysname);
        snprintf(mf->nodename, sizeof(mf->nodename), "%s", un.nodename);
        snprintf(mf->release, sizeof(mf->release), "%s", un.release);
        snprintf(mf->version, sizeof(mf->version), "%s", un.version);
        snprintf(mf->machine, sizeof(mf->machine), "%s", un.machine);
    }

    read_small_text("/proc/boot_id", mf->boot_id, sizeof(mf->boot_id), "nobootid");
    read_small_text("/proc/platform", mf->platform, sizeof(mf->platform), "unknown");

    char sub[256];
    if (ensure_dir(stage_dir) != 0)
        return -errno;
    const char *subdirs[] = { "kernel", "proc", "proc/pids", "cmd", "etc", "etc/inittab.d" };
    for (size_t i = 0; i < sizeof(subdirs) / sizeof(subdirs[0]); i++) {
        snprintf(sub, sizeof(sub), "%s/%s", stage_dir, subdirs[i]);
        if (ensure_dir(sub) != 0)
            return -errno;
    }

    uint8_t *io_buf = (uint8_t *)malloc(BUGREPORT_IO_BUF_SIZE);
    if (!io_buf)
        return -ENOMEM;

    collect_file(mf, stage_dir, "/proc/dmesg", "kernel/dmesg.txt",
                 BUGREPORT_DMESG_CAP, false, io_buf);

    static const struct { const char *src; const char *dst; } proc_files[] = {
        { "/proc/meminfo",  "proc/meminfo.txt" },
        { "/proc/stat",     "proc/stat.txt" },
        { "/proc/thermal",  "proc/thermal.txt" },
        { "/proc/netstat",  "proc/netstat.txt" },
        { "/proc/devices",  "proc/devices.txt" },
        { "/proc/platform", "proc/platform.txt" },
        { "/proc/boot_id",  "proc/boot_id.txt" },
        { "/proc/block",    "proc/block.txt" },
        { "/proc/mounts",   "proc/mounts.txt" },
    };
    for (size_t i = 0; i < sizeof(proc_files) / sizeof(proc_files[0]); i++) {
        collect_file(mf, stage_dir, proc_files[i].src, proc_files[i].dst,
                     BUGREPORT_ITEM_CAP, true, io_buf);
    }

    collect_statfs(mf, stage_dir);
    collect_pids(mf, stage_dir, io_buf);

    char *argv_lspci[]  = { (char *)"lspci", NULL };
    char *argv_lsusb[]  = { (char *)"lsusb", NULL };
    char *argv_lsblk[]  = { (char *)"lsblk", NULL };
    char *argv_ipaddr[] = { (char *)"ipaddr", NULL };
    char *argv_ospkg[]  = { (char *)"ospkg", (char *)"-q", (char *)"list", NULL };

    collect_command(mf, stage_dir, "cmd/lspci.txt", "/bin/lspci", argv_lspci, io_buf);
    collect_command(mf, stage_dir, "cmd/lsusb.txt", "/bin/lsusb", argv_lsusb, io_buf);
    collect_command(mf, stage_dir, "cmd/lsblk.txt", "/bin/lsblk", argv_lsblk, io_buf);
    collect_command(mf, stage_dir, "cmd/ipaddr.txt", "/bin/ipaddr", argv_ipaddr, io_buf);
    collect_command(mf, stage_dir, "cmd/ospkg_list.txt", "/bin/ospkg", argv_ospkg, io_buf);

    /* Explicit /etc whitelist only — never touch /etc/dropbear files */
    collect_file(mf, stage_dir, "/etc/inittab", "etc/inittab.txt",
                 BUGREPORT_ITEM_CAP, true, io_buf);
    {
        DIR *id = opendir("/etc/inittab.d");
        if (id) {
            struct dirent *ent;
            while ((ent = readdir(id)) != NULL) {
                if (!ent->d_name[0] || ent->d_name[0] == '.')
                    continue;
                char src_p[256], rel_p[256];
                int n1 = snprintf(src_p, sizeof(src_p), "/etc/inittab.d/%s", ent->d_name);
                int n2 = snprintf(rel_p, sizeof(rel_p), "etc/inittab.d/%s", ent->d_name);
                if (n1 > 0 && (size_t)n1 < sizeof(src_p) && n2 > 0 && (size_t)n2 < sizeof(rel_p)) {
                    struct stat st;
                    if (stat(src_p, &st) == 0 && S_ISREG(st.st_mode)) {
                        collect_file(mf, stage_dir, src_p, rel_p,
                                     BUGREPORT_ITEM_CAP, true, io_buf);
                    }
                }
            }
            closedir(id);
        }
    }
    collect_file(mf, stage_dir, "/etc/profile", "etc/profile.txt",
                 BUGREPORT_ITEM_CAP, true, io_buf);

    free(io_buf);
    return 0;
}

int bugreport_write_manifest(const char *stage_dir,
                             const struct bugreport_manifest *mf)
{
    char path[256];
    snprintf(path, sizeof(path), "%s/manifest.json", stage_dir);
    FILE *fp = fopen(path, "w");
    if (!fp)
        return -errno;

    char esc_boot[128], esc_plat[128], esc_note[512];
    char esc_sys[128], esc_node[128], esc_rel[128], esc_ver[128], esc_mach[128];
    bugreport_json_escape(mf->boot_id, esc_boot, sizeof(esc_boot));
    bugreport_json_escape(mf->platform, esc_plat, sizeof(esc_plat));
    bugreport_json_escape(mf->note, esc_note, sizeof(esc_note));
    bugreport_json_escape(mf->sysname, esc_sys, sizeof(esc_sys));
    bugreport_json_escape(mf->nodename, esc_node, sizeof(esc_node));
    bugreport_json_escape(mf->release, esc_rel, sizeof(esc_rel));
    bugreport_json_escape(mf->version, esc_ver, sizeof(esc_ver));
    bugreport_json_escape(mf->machine, esc_mach, sizeof(esc_mach));

    fprintf(fp,
            "{\n"
            "  \"schema_version\": 1,\n"
            "  \"timestamp_utc\": %llu,\n"
            "  \"boot_id\": \"%s\",\n"
            "  \"platform\": \"%s\",\n"
            "  \"uname\": {\n"
            "    \"sysname\": \"%s\",\n"
            "    \"nodename\": \"%s\",\n"
            "    \"release\": \"%s\",\n"
            "    \"version\": \"%s\",\n"
            "    \"machine\": \"%s\"\n"
            "  },\n"
            "  \"note\": \"%s\",\n"
            "  \"compression\": \"%s\",\n"
            "  \"items\": [\n",
            (unsigned long long)mf->timestamp_utc,
            esc_boot, esc_plat,
            esc_sys, esc_node, esc_rel, esc_ver, esc_mach,
            esc_note, mf->compression);

    for (size_t i = 0; i < mf->item_count; i++) {
        char esc_path[256];
        bugreport_json_escape(mf->items[i].path, esc_path, sizeof(esc_path));
        fprintf(fp,
                "    {\"path\":\"%s\",\"status\":\"%s\",\"bytes\":%llu,"
                "\"duration_ms\":%llu,\"error\":%d}%s\n",
                esc_path,
                mf->items[i].status,
                (unsigned long long)mf->items[i].bytes,
                (unsigned long long)mf->items[i].duration_ms,
                mf->items[i].err_code,
                (i + 1u < mf->item_count) ? "," : "");
    }
    fprintf(fp, "  ]\n}\n");
    int rc = (ferror(fp) != 0) ? -EIO : 0;
    fclose(fp);
    return rc;
}

void bugreport_rm_rf(const char *path)
{
    struct stat st;
    if (stat(path, &st) != 0)
        return;
    if (!S_ISDIR(st.st_mode)) {
        (void)unlink(path);
        return;
    }

    DIR *d = opendir(path);
    if (d) {
        struct dirent *ent;
        while ((ent = readdir(d)) != NULL) {
            if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0)
                continue;
            char child[256];
            int n = snprintf(child, sizeof(child), "%s/%s", path, ent->d_name);
            if (n > 0 && (size_t)n < sizeof(child))
                bugreport_rm_rf(child);
        }
        closedir(d);
    }
    (void)rmdir(path);
}
