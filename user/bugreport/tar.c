#include "bugreport.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static void write_octal(uint8_t *dst, size_t width, uint64_t val)
{
    if (width == 0)
        return;
    memset(dst, '0', width - 1u);
    dst[width - 1u] = '\0';
    size_t i = width - 1u;
    while (i > 0) {
        i--;
        dst[i] = (uint8_t)('0' + (val & 7u));
        val >>= 3;
    }
}

int bugreport_tar_format_header(uint8_t hdr[512], const char *name,
                                uint32_t mode, uint64_t size,
                                uint64_t mtime, char typeflag)
{
    if (!hdr || !name || name[0] == '\0')
        return -EINVAL;

    size_t nlen = strlen(name);
    if (nlen > 100u)
        return -ENAMETOOLONG;

    memset(hdr, 0, 512u);
    memcpy(hdr + 0, name, nlen);
    write_octal(hdr + 100, 8u, (uint64_t)(mode & 07777u));
    write_octal(hdr + 108, 8u, 0u);  /* uid */
    write_octal(hdr + 116, 8u, 0u);  /* gid */
    write_octal(hdr + 124, 12u, size);
    write_octal(hdr + 136, 12u, mtime);

    /* Checksum field filled with spaces during computation */
    memset(hdr + 148, ' ', 8u);
    hdr[156] = (uint8_t)typeflag;
    memcpy(hdr + 257, "ustar", 6u);
    hdr[263] = '0';
    hdr[264] = '0';
    memcpy(hdr + 265, "root", 5u);
    memcpy(hdr + 297, "root", 5u);

    uint32_t sum = 0;
    for (size_t i = 0; i < 512u; i++)
        sum += hdr[i];

    /* Standard ustar checksum: 6 octal digits + NUL + space */
    write_octal(hdr + 148, 7u, sum);
    hdr[155] = ' ';
    return 0;
}

static int write_all(int fd, const void *buf, size_t len)
{
    const uint8_t *p = (const uint8_t *)buf;
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, p + off, len - off);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -errno;
        }
        if (n == 0)
            return -EIO;
        off += (size_t)n;
    }
    return 0;
}

static int cmp_strptr(const void *a, const void *b)
{
    const char *sa = *(const char *const *)a;
    const char *sb = *(const char *const *)b;
    return strcmp(sa, sb);
}

static int stream_tree_to_tar(int out_fd, const char *fs_dir,
                              const char *tar_prefix, uint8_t *io_buf)
{
    /* Emit directory entry */
    char dir_entry[128];
    int dn = snprintf(dir_entry, sizeof(dir_entry), "%s/", tar_prefix);
    if (dn < 0 || (size_t)dn >= sizeof(dir_entry))
        return -ENAMETOOLONG;

    uint8_t hdr[512];
    int rc = bugreport_tar_format_header(hdr, dir_entry, 0755u, 0u, 0u, '5');
    if (rc < 0)
        return rc;
    rc = write_all(out_fd, hdr, sizeof(hdr));
    if (rc < 0)
        return rc;

    DIR *d = opendir(fs_dir);
    if (!d)
        return -errno;

    char *names[128];
    size_t count = 0;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0)
            continue;
        if (count >= 128u)
            break;
        size_t l = strlen(ent->d_name);
        char *dup = (char *)malloc(l + 1u);
        if (!dup)
            continue;
        memcpy(dup, ent->d_name, l + 1u);
        names[count++] = dup;
    }
    closedir(d);

    qsort(names, count, sizeof(names[0]), cmp_strptr);

    for (size_t i = 0; i < count; i++) {
        char child_fs[256];
        char child_tar[128];
        int fn = snprintf(child_fs, sizeof(child_fs), "%s/%s", fs_dir, names[i]);
        int tn = snprintf(child_tar, sizeof(child_tar), "%s/%s", tar_prefix, names[i]);
        if (fn < 0 || (size_t)fn >= sizeof(child_fs) ||
            tn < 0 || (size_t)tn >= sizeof(child_tar)) {
            continue;
        }

        struct stat st;
        if (stat(child_fs, &st) != 0)
            continue;

        if (S_ISDIR(st.st_mode)) {
            rc = stream_tree_to_tar(out_fd, child_fs, child_tar, io_buf);
            if (rc < 0)
                break;
        } else if (S_ISREG(st.st_mode)) {
            uint64_t fsize = (st.st_size > 0) ? (uint64_t)st.st_size : 0u;
            rc = bugreport_tar_format_header(hdr, child_tar, 0644u, fsize,
                                             (uint64_t)st.st_mtime, '0');
            if (rc < 0)
                break;
            rc = write_all(out_fd, hdr, sizeof(hdr));
            if (rc < 0)
                break;

            int ffd = open(child_fs, O_RDONLY);
            if (ffd < 0) {
                rc = -errno;
                break;
            }

            uint64_t remaining = fsize;
            while (remaining > 0) {
                size_t want = (remaining > BUGREPORT_IO_BUF_SIZE)
                                  ? BUGREPORT_IO_BUF_SIZE
                                  : (size_t)remaining;
                ssize_t n = read(ffd, io_buf, want);
                if (n < 0) {
                    if (errno == EINTR)
                        continue;
                    rc = -errno;
                    break;
                }
                if (n == 0)
                    break;
                rc = write_all(out_fd, io_buf, (size_t)n);
                if (rc < 0)
                    break;
                remaining -= (uint64_t)n;
            }
            close(ffd);
            if (rc < 0)
                break;

            /* Pad to 512-byte boundary (and fill any short read with zeros) */
            uint64_t pad = remaining + ((512u - (fsize & 511u)) & 511u);
            if (pad > 0) {
                memset(io_buf, 0, BUGREPORT_IO_BUF_SIZE);
                while (pad > 0) {
                    size_t chunk = (pad > BUGREPORT_IO_BUF_SIZE)
                                       ? BUGREPORT_IO_BUF_SIZE
                                       : (size_t)pad;
                    rc = write_all(out_fd, io_buf, chunk);
                    if (rc < 0)
                        break;
                    pad -= chunk;
                }
                if (rc < 0)
                    break;
            }
        }
    }

    for (size_t i = 0; i < count; i++)
        free(names[i]);

    return rc;
}

static int write_tar_stream(int out_fd, const char *stage_dir,
                            const char *root_prefix)
{
    uint8_t *io_buf = (uint8_t *)malloc(BUGREPORT_IO_BUF_SIZE);
    if (!io_buf)
        return -ENOMEM;

    int rc = stream_tree_to_tar(out_fd, stage_dir, root_prefix, io_buf);
    if (rc == 0) {
        /* Two 512-byte zero blocks terminate a POSIX tar archive */
        memset(io_buf, 0, 1024u);
        rc = write_all(out_fd, io_buf, 1024u);
    }
    free(io_buf);
    return rc;
}

int bugreport_create_archive(const char *stage_dir, const char *root_prefix,
                             const char *out_path, bool *used_gzip)
{
    if (!stage_dir || !root_prefix || !out_path || !used_gzip)
        return -EINVAL;

    struct stat gst;
    bool has_gzip = (stat("/bin/gzip", &gst) == 0);

    int out_fd = open(out_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (out_fd < 0)
        return -errno;

    if (!has_gzip) {
        *used_gzip = false;
        int rc = write_tar_stream(out_fd, stage_dir, root_prefix);
        close(out_fd);
        return rc;
    }

    int pfd[2];
    if (pipe(pfd) != 0) {
        int e = errno;
        close(out_fd);
        return -e;
    }

    pid_t pid = fork();
    if (pid < 0) {
        int e = errno;
        close(pfd[0]);
        close(pfd[1]);
        close(out_fd);
        return -e;
    }

    if (pid == 0) {
        close(pfd[1]);
        if (dup2(pfd[0], STDIN_FILENO) < 0 || dup2(out_fd, STDOUT_FILENO) < 0)
            _exit(126);
        close(pfd[0]);
        close(out_fd);
        char *argv[] = { (char *)"gzip", (char *)"-c", NULL };
        execv("/bin/gzip", argv);
        _exit(127);
    }

    close(pfd[0]);
    close(out_fd);

    int rc = write_tar_stream(pfd[1], stage_dir, root_prefix);
    close(pfd[1]);

    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR)
            break;
    }

    if (rc < 0)
        return rc;
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
        return -EIO;

    *used_gzip = true;
    return 0;
}
