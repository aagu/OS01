#include "cli_common.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <unistd.h>

#define CLI_PROC_BUF_CAP 8192

static const char *strip_dev_prefix(const char *s)
{
    if (strncmp(s, "/dev/", 5) == 0)
        return s + 5;
    return s;
}

static int read_proc_file(const char *path, char *buf, size_t cap)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return -1;
    size_t off = 0;
    while (off + 1 < cap) {
        ssize_t n = read(fd, buf + off, cap - 1 - off);
        if (n < 0) {
            close(fd);
            return -1;
        }
        if (n == 0)
            break;
        off += (size_t)n;
    }
    close(fd);
    buf[off] = '\0';
    return (int)off;
}

int diskfmt_cli_check_target(const char *prog, const char *dev_path,
                             bool require_disk, bool allow_disk)
{
    const char *target_name = strip_dev_prefix(dev_path);
    if (!target_name || target_name[0] == '\0') {
        fprintf(stderr, "%s: invalid device path '%s'\n", prog, dev_path);
        return -1;
    }

    char *buf = (char *)malloc(CLI_PROC_BUF_CAP);
    if (!buf) {
        fprintf(stderr, "%s: out of memory\n", prog);
        return -1;
    }

    /* 1. Check /proc/block to verify disk vs partition */
    bool found_in_proc_block = false;
    bool is_disk = false;
    char child_names[16][32];
    size_t nchildren = 0;

    if (read_proc_file("/proc/block", buf, CLI_PROC_BUF_CAP) >= 0) {
        const char *p = buf;
        while (*p) {
            const char *eol = strchr(p, '\n');
            size_t len = eol ? (size_t)(eol - p) : strlen(p);
            if (len > 0 && p[0] != '#') {
                char line[256];
                if (len >= sizeof(line)) len = sizeof(line) - 1;
                memcpy(line, p, len);
                line[len] = '\0';

                char name[32], kind[16], parent[32];
                unsigned sec_sz = 0, ro = 0, present = 0;
                unsigned long long sec_cnt = 0;
                if (sscanf(line, "%31s %15s %31s %u %llu %u %u",
                           name, kind, parent, &sec_sz, &sec_cnt, &ro, &present) == 7) {
                    if (strcmp(name, target_name) == 0) {
                        found_in_proc_block = true;
                        is_disk = (strcmp(kind, "disk") == 0);
                        if (ro) {
                            fprintf(stderr, "%s: %s is read-only\n", prog, dev_path);
                            free(buf);
                            return -1;
                        }
                    } else if (strcmp(parent, target_name) == 0 && nchildren < 16) {
                        snprintf(child_names[nchildren++], 32, "%s", name);
                    }
                }
            }
            if (!eol) break;
            p = eol + 1;
        }
    }

    if (found_in_proc_block) {
        if (require_disk && !is_disk) {
            fprintf(stderr, "%s: %s is a partition, not a whole disk\n", prog, dev_path);
            free(buf);
            return -1;
        }
        if (!require_disk && is_disk && !allow_disk) {
            fprintf(stderr, "%s: %s is a whole disk; pass --force to format a whole disk\n",
                    prog, dev_path);
            free(buf);
            return -1;
        }
    }

    /* 2. Check /proc/mounts to refuse mounted device or mounted child partition */
    if (read_proc_file("/proc/mounts", buf, CLI_PROC_BUF_CAP) >= 0) {
        const char *p = buf;
        while (*p) {
            const char *eol = strchr(p, '\n');
            size_t len = eol ? (size_t)(eol - p) : strlen(p);
            if (len > 0 && p[0] != '#') {
                char line[384];
                if (len >= sizeof(line)) len = sizeof(line) - 1;
                memcpy(line, p, len);
                line[len] = '\0';

                char src[128], tgt[256], fst[32];
                if (sscanf(line, "%127s %255s %31s", src, tgt, fst) == 3 &&
                    strncmp(src, "/dev/", 5) == 0) {
                    const char *mdev = strip_dev_prefix(src);
                    if (strcmp(mdev, target_name) == 0) {
                        fprintf(stderr, "%s: refusing to modify mounted device %s (mounted at %s)\n",
                                prog, dev_path, tgt);
                        free(buf);
                        return -1;
                    }
                    for (size_t i = 0; i < nchildren; i++) {
                        if (strcmp(mdev, child_names[i]) == 0) {
                            fprintf(stderr, "%s: refusing to modify %s: partition /dev/%s is mounted at %s\n",
                                    prog, dev_path, child_names[i], tgt);
                            free(buf);
                            return -1;
                        }
                    }
                }
            }
            if (!eol) break;
            p = eol + 1;
        }
    }

    free(buf);
    return 0;
}

int diskfmt_cli_confirm(const char *prog, const char *action,
                        const char *dev_path, uint64_t total_bytes,
                        bool assume_yes)
{
    if (assume_yes)
        return 0;
    if (!isatty(STDIN_FILENO)) {
        fprintf(stderr, "%s: destructive operation on %s requires --yes in non-interactive mode\n",
                prog, dev_path);
        return -1;
    }

    printf("%s: about to %s on %s (%llu MiB). ALL DATA WILL BE LOST.\n",
           prog, action, dev_path, (unsigned long long)(total_bytes / (1024ULL * 1024ULL)));
    printf("Type 'yes' to continue: ");
    fflush(stdout);

    char line[32];
    if (!fgets(line, sizeof(line), stdin)) {
        fprintf(stderr, "%s: aborted\n", prog);
        return -1;
    }
    if (strcmp(line, "yes\n") != 0 && strcmp(line, "yes") != 0) {
        fprintf(stderr, "%s: aborted\n", prog);
        return -1;
    }
    return 0;
}

static int fd_read_at(void *ctx, uint64_t byte_offset, void *buf, size_t len)
{
    diskfmt_fd_target_t *t = (diskfmt_fd_target_t *)ctx;
    if (lseek(t->fd, (off_t)byte_offset, SEEK_SET) < 0)
        return -errno;
    uint8_t *p = (uint8_t *)buf;
    size_t done = 0;
    while (done < len) {
        ssize_t n = read(t->fd, p + done, len - done);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -errno;
        }
        if (n == 0)
            return -EIO;
        done += (size_t)n;
    }
    return 0;
}

static int fd_write_at(void *ctx, uint64_t byte_offset, const void *buf, size_t len)
{
    diskfmt_fd_target_t *t = (diskfmt_fd_target_t *)ctx;
    if (lseek(t->fd, (off_t)byte_offset, SEEK_SET) < 0)
        return -errno;
    const uint8_t *p = (const uint8_t *)buf;
    size_t done = 0;
    while (done < len) {
        ssize_t n = write(t->fd, p + done, len - done);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -errno;
        }
        if (n == 0)
            return -EIO;
        done += (size_t)n;
    }
    return 0;
}

static int fd_sync(void *ctx)
{
    diskfmt_fd_target_t *t = (diskfmt_fd_target_t *)ctx;
    if (fsync(t->fd) < 0)
        return -errno;
    return 0;
}

static int fd_get_random(void *ctx, void *buf, size_t len)
{
    (void)ctx;
    uint8_t *p = (uint8_t *)buf;
    size_t done = 0;
    while (done < len) {
        ssize_t n = getrandom(p + done, len - done, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -errno;
        }
        if (n == 0)
            return -EIO;
        done += (size_t)n;
    }
    return 0;
}

int diskfmt_cli_open(const char *prog, const char *path, bool image_file,
                     diskfmt_fd_target_t *target, diskfmt_io_t *io)
{
    memset(target, 0, sizeof(*target));
    memset(io, 0, sizeof(*io));
    target->fd = -1;
    target->is_image_file = image_file;

    int fd = open(path, O_RDWR);
    if (fd < 0) {
        fprintf(stderr, "%s: failed to open %s: %s\n", prog, path, strerror(errno));
        return -1;
    }

    uint64_t bytes = 0;
    uint32_t ssz = 512;

    if (image_file) {
        struct stat st;
        if (fstat(fd, &st) < 0) {
            fprintf(stderr, "%s: fstat %s failed: %s\n", prog, path, strerror(errno));
            close(fd);
            return -1;
        }
        if (st.st_size <= 0) {
            fprintf(stderr, "%s: image file %s is empty\n", prog, path);
            close(fd);
            return -1;
        }
        bytes = (uint64_t)st.st_size;
    } else {
        int ro = 0;
        if (ioctl(fd, BLKROGET, &ro) == 0 && ro != 0) {
            fprintf(stderr, "%s: %s is read-only\n", prog, path);
            close(fd);
            return -1;
        }
        int ssz_i = 0;
        if (ioctl(fd, BLKSSZGET, &ssz_i) < 0) {
            fprintf(stderr, "%s: BLKSSZGET failed on %s: %s\n", prog, path, strerror(errno));
            close(fd);
            return -1;
        }
        if (ssz_i != 512) {
            fprintf(stderr, "%s: unsupported sector size %d on %s (only 512 supported)\n",
                    prog, ssz_i, path);
            close(fd);
            return -1;
        }
        ssz = (uint32_t)ssz_i;
        if (ioctl(fd, BLKGETSIZE64, &bytes) < 0) {
            fprintf(stderr, "%s: BLKGETSIZE64 failed on %s: %s\n", prog, path, strerror(errno));
            close(fd);
            return -1;
        }
    }

    target->fd          = fd;
    target->total_bytes = bytes;
    target->sector_size = ssz;

    io->ctx         = target;
    io->total_bytes = bytes;
    io->sector_size = ssz;
    io->read_at     = fd_read_at;
    io->write_at    = fd_write_at;
    io->sync        = fd_sync;
    io->get_random  = fd_get_random;
    return 0;
}

int diskfmt_cli_finish(const char *prog, diskfmt_fd_target_t *target, bool reread_parts)
{
    int rc = 0;
    if (fsync(target->fd) < 0) {
        fprintf(stderr, "%s: fsync failed: %s\n", prog, strerror(errno));
        rc = -1;
    }
    if (rc == 0 && reread_parts && !target->is_image_file) {
        if (ioctl(target->fd, BLKRRPART) < 0) {
            fprintf(stderr, "%s: BLKRRPART failed: %s\n", prog, strerror(errno));
            rc = -1;
        }
    }
    if (close(target->fd) < 0) {
        fprintf(stderr, "%s: close failed: %s\n", prog, strerror(errno));
        rc = -1;
    }
    target->fd = -1;
    return rc;
}
