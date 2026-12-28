/*
 * user/files/files_fs.c — POSIX filesystem & /proc/mounts adapter (GUI-6F)
 */
#include "files_fs.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef OS01_HOST_TEST
#include <sys/mount.h>
#endif

bool files_name_is_valid(const char *name)
{
    if (!name || name[0] == '\0') {
        return false;
    }
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
        return false;
    }
    size_t len = strlen(name);
    if (len >= FILES_NAME_MAX) {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)name[i];
        if (c == '/' || c < 0x20u || c == 0x7Fu) {
            return false;
        }
    }
    return true;
}

int files_path_normalize(const char *in, char *out, size_t cap)
{
    if (!in || !out || cap < 2u) {
        return -EINVAL;
    }
    if (cap > FILES_PATH_MAX) {
        cap = FILES_PATH_MAX;
    }

    const char *segs[64];
    size_t      lens[64];
    size_t      depth = 0u;

    const char *p = in;
    while (*p != '\0') {
        while (*p == '/') {
            p++;
        }
        if (*p == '\0') {
            break;
        }
        const char *start = p;
        while (*p != '\0' && *p != '/') {
            p++;
        }
        size_t slen = (size_t)(p - start);
        if (slen == 1u && start[0] == '.') {
            continue;
        }
        if (slen == 2u && start[0] == '.' && start[1] == '.') {
            if (depth > 0u) {
                depth--;
            }
            continue;
        }
        if (depth >= 64u) {
            return -ENAMETOOLONG;
        }
        segs[depth] = start;
        lens[depth] = slen;
        depth++;
    }

    if (depth == 0u) {
        out[0] = '/';
        out[1] = '\0';
        return 0;
    }

    size_t pos = 0u;
    for (size_t i = 0; i < depth; i++) {
        if (pos + 1u + lens[i] + 1u > cap) {
            return -ENAMETOOLONG;
        }
        out[pos++] = '/';
        memcpy(out + pos, segs[i], lens[i]);
        pos += lens[i];
    }
    out[pos] = '\0';
    return 0;
}

int files_path_join(const char *dir, const char *name, char *out, size_t cap)
{
    if (!dir || !name || !out || cap < 2u) {
        return -EINVAL;
    }
    char raw[FILES_PATH_MAX * 2u];
    int n;
    if (strcmp(dir, "/") == 0) {
        n = snprintf(raw, sizeof(raw), "/%s", name);
    } else {
        n = snprintf(raw, sizeof(raw), "%s/%s", dir, name);
    }
    if (n < 0 || (size_t)n >= sizeof(raw)) {
        return -ENAMETOOLONG;
    }
    return files_path_normalize(raw, out, cap);
}

int files_path_parent(const char *path, char *out, size_t cap)
{
    if (!path || !out || cap < 2u) {
        return -EINVAL;
    }
    char norm[FILES_PATH_MAX];
    int rc = files_path_normalize(path, norm, sizeof(norm));
    if (rc != 0) {
        return rc;
    }
    if (strcmp(norm, "/") == 0) {
        out[0] = '/';
        out[1] = '\0';
        return 0;
    }
    char *slash = strrchr(norm, '/');
    if (!slash || slash == norm) {
        out[0] = '/';
        out[1] = '\0';
        return 0;
    }
    *slash = '\0';
    size_t len = strlen(norm);
    if (len + 1u > cap) {
        return -ENAMETOOLONG;
    }
    memcpy(out, norm, len + 1u);
    return 0;
}

int files_fs_list_dir(const char *dir_path, bool show_hidden,
                      files_entry_t *out, size_t cap, size_t *out_count)
{
    if (!dir_path || !out || !out_count) {
        return -EINVAL;
    }
    *out_count = 0u;

    DIR *dp = opendir(dir_path);
    if (!dp) {
        return -errno;
    }

    size_t count = 0u;
    struct dirent *de;
    while ((de = readdir(dp)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) {
            continue;
        }
        if (!show_hidden && de->d_name[0] == '.') {
            continue;
        }
        size_t name_len = strlen(de->d_name);
        if (name_len >= FILES_NAME_MAX) {
            continue;
        }
        if (count >= cap || count >= FILES_MAX_ENTRIES) {
            break;
        }

        char full[FILES_PATH_MAX];
        if (files_path_join(dir_path, de->d_name, full, sizeof(full)) != 0) {
            continue;
        }

        files_entry_t *ent = &out[count];
        memset(ent, 0, sizeof(*ent));
        memcpy(ent->name, de->d_name, name_len + 1u);

        struct stat st;
        if (lstat(full, &st) == 0) {
            if (S_ISDIR(st.st_mode)) {
                ent->kind = FILES_KIND_DIR;
            } else if (S_ISLNK(st.st_mode)) {
                ent->kind = FILES_KIND_SYMLINK;
            } else if (S_ISREG(st.st_mode)) {
                ent->kind = FILES_KIND_FILE;
            } else {
                ent->kind = FILES_KIND_OTHER;
            }
            ent->size  = (st.st_size > 0) ? (uint64_t)st.st_size : 0u;
            ent->mode  = (uint32_t)(st.st_mode & 07777u);
            ent->mtime = (int64_t)st.st_mtime;
        } else {
            ent->kind = FILES_KIND_OTHER;
        }
        count++;
    }

    closedir(dp);
    *out_count = count;
    return 0;
}

static bool is_pseudo_fstype(const char *fstype)
{
    if (!fstype) {
        return true;
    }
    return strcmp(fstype, "proc") == 0 ||
           strcmp(fstype, "procfs") == 0 ||
           strcmp(fstype, "sysfs") == 0 ||
           strcmp(fstype, "devfs") == 0 ||
           strcmp(fstype, "devtmpfs") == 0 ||
           strcmp(fstype, "devpts") == 0;
}

int files_fs_parse_mounts_stream(FILE *fp, files_mount_t *out,
                                 size_t cap, size_t *out_count)
{
    if (!fp || !out || !out_count) {
        return -EINVAL;
    }
    *out_count = 0u;

    char line[512];
    size_t count = 0u;
    while (fgets(line, sizeof(line), fp) != NULL && count < cap && count < FILES_MAX_MOUNTS) {
        size_t len = strlen(line);
        if (len == sizeof(line) - 1u && line[len - 1u] != '\n') {
            int ch;
            while ((ch = fgetc(fp)) != EOF && ch != '\n') {}
            continue;
        }
        char dev[64];
        char mnt[FILES_PATH_MAX];
        char fstype[32];
        if (sscanf(line, "%63s %255s %31s", dev, mnt, fstype) < 3) {
            continue;
        }
        if (is_pseudo_fstype(fstype)) {
            continue;
        }
        if (strcmp(mnt, "/") == 0) {
            continue;
        }
        files_mount_t *m = &out[count];
        memset(m, 0, sizeof(*m));
        snprintf(m->device, sizeof(m->device), "%s", dev);
        snprintf(m->mountpoint, sizeof(m->mountpoint), "%s", mnt);
        snprintf(m->fstype, sizeof(m->fstype), "%s", fstype);
        m->external = (strncmp(mnt, "/mnt/", 5) == 0 || strncmp(mnt, "/media/", 7) == 0);
        count++;
    }

    *out_count = count;
    return 0;
}

int files_fs_read_mounts(files_mount_t *out, size_t cap, size_t *out_count)
{
    if (!out || !out_count) {
        return -EINVAL;
    }
    *out_count = 0u;
    FILE *fp = fopen("/proc/mounts", "r");
    if (!fp) {
        return -errno;
    }
    int rc = files_fs_parse_mounts_stream(fp, out, cap, out_count);
    fclose(fp);
    return rc;
}

int files_fs_mkdir(const char *dir_path, const char *name)
{
    if (!files_name_is_valid(name)) {
        return -EINVAL;
    }
    char full[FILES_PATH_MAX];
    int rc = files_path_join(dir_path, name, full, sizeof(full));
    if (rc != 0) {
        return rc;
    }
    if (mkdir(full, 0755) != 0) {
        return -errno;
    }
    return 0;
}

int files_fs_rename(const char *dir_path, const char *old_name, const char *new_name)
{
    if (!files_name_is_valid(old_name) || !files_name_is_valid(new_name)) {
        return -EINVAL;
    }
    char old_full[FILES_PATH_MAX];
    char new_full[FILES_PATH_MAX];
    int rc = files_path_join(dir_path, old_name, old_full, sizeof(old_full));
    if (rc != 0) {
        return rc;
    }
    rc = files_path_join(dir_path, new_name, new_full, sizeof(new_full));
    if (rc != 0) {
        return rc;
    }
    if (strcmp(old_full, new_full) == 0) {
        return 0;
    }
    struct stat st;
    if (lstat(new_full, &st) == 0) {
        return -EEXIST;
    }
    if (rename(old_full, new_full) != 0) {
        return -errno;
    }
    return 0;
}

int files_fs_delete(const char *full_path, bool is_dir)
{
    (void)is_dir;
    if (!full_path || full_path[0] == '\0') {
        return -EINVAL;
    }
    char norm[FILES_PATH_MAX];
    int rc = files_path_normalize(full_path, norm, sizeof(norm));
    if (rc != 0) {
        return rc;
    }
    if (strcmp(norm, "/") == 0) {
        return -EINVAL;
    }
    struct stat st;
    if (lstat(norm, &st) != 0) {
        return -errno;
    }
    if (S_ISDIR(st.st_mode)) {
        if (rmdir(norm) != 0) {
            return -errno;
        }
        return 0;
    }
    if (unlink(norm) != 0) {
        return -errno;
    }
    return 0;
}

int files_fs_copy_file(const char *src_path, const char *dst_dir, const char *dst_name)
{
    if (!src_path || !dst_dir || !files_name_is_valid(dst_name)) {
        return -EINVAL;
    }

    int sflags = O_RDONLY;
#ifdef O_NOFOLLOW
    sflags |= O_NOFOLLOW;
#endif
    int sfd = open(src_path, sflags);
    if (sfd < 0) {
        if (errno == ELOOP) {
            return -ENOTSUP;
        }
        return -errno;
    }

    struct stat sst;
    if (fstat(sfd, &sst) != 0) {
        int err = errno;
        close(sfd);
        return -err;
    }
    if (!S_ISREG(sst.st_mode)) {
        close(sfd);
        return -ENOTSUP;
    }

    char dst_full[FILES_PATH_MAX];
    int rc = files_path_join(dst_dir, dst_name, dst_full, sizeof(dst_full));
    if (rc != 0) {
        close(sfd);
        return rc;
    }
    if (strcmp(src_path, dst_full) == 0) {
        close(sfd);
        return -EEXIST;
    }

    struct stat dst_st;
    if (lstat(dst_full, &dst_st) == 0) {
        close(sfd);
        return -EEXIST;
    }

    char tmp_full[FILES_PATH_MAX];
    int dfd = -1;
    int open_err = EEXIST;
    for (unsigned attempt = 0u; attempt < 64u; attempt++) {
        char tmp_name[64];
        snprintf(tmp_name, sizeof(tmp_name), ".files_copy_%ld_%u.tmp",
                 (long)getpid(), attempt);
        rc = files_path_join(dst_dir, tmp_name, tmp_full, sizeof(tmp_full));
        if (rc != 0) {
            close(sfd);
            return rc;
        }
        dfd = open(tmp_full, O_WRONLY | O_CREAT | O_EXCL, (int)(sst.st_mode & 0777u));
        if (dfd >= 0) {
            break;
        }
        open_err = errno;
        if (open_err != EEXIST) {
            break;
        }
    }
    if (dfd < 0) {
        close(sfd);
        return -open_err;
    }

    uint8_t buf[8192];
    int copy_err = 0;
    for (;;) {
        ssize_t nread = read(sfd, buf, sizeof(buf));
        if (nread == 0) {
            break;
        }
        if (nread < 0) {
            if (errno == EINTR) {
                continue;
            }
            copy_err = errno;
            break;
        }
        size_t off = 0u;
        while (off < (size_t)nread) {
            ssize_t nw = write(dfd, buf + off, (size_t)nread - off);
            if (nw < 0) {
                if (errno == EINTR) {
                    continue;
                }
                copy_err = errno;
                break;
            }
            off += (size_t)nw;
        }
        if (copy_err != 0) {
            break;
        }
    }

    close(sfd);
    if (close(dfd) != 0 && copy_err == 0) {
        copy_err = errno;
    }
    if (copy_err != 0) {
        (void)unlink(tmp_full);
        return -copy_err;
    }

    /* Re-verify destination does not exist before moving temp file into place. */
    if (lstat(dst_full, &dst_st) == 0) {
        (void)unlink(tmp_full);
        return -EEXIST;
    }
    if (rename(tmp_full, dst_full) != 0) {
        int err = errno;
        (void)unlink(tmp_full);
        return -err;
    }
    return 0;
}

int files_fs_move_entry(const char *src_path, const char *dst_dir, const char *dst_name)
{
    if (!src_path || !dst_dir || !files_name_is_valid(dst_name)) {
        return -EINVAL;
    }
    char src_norm[FILES_PATH_MAX];
    char dst_full[FILES_PATH_MAX];
    int rc = files_path_normalize(src_path, src_norm, sizeof(src_norm));
    if (rc != 0) {
        return rc;
    }
    rc = files_path_join(dst_dir, dst_name, dst_full, sizeof(dst_full));
    if (rc != 0) {
        return rc;
    }
    if (strcmp(src_norm, dst_full) == 0) {
        return 0;
    }
    struct stat dst_st;
    if (lstat(dst_full, &dst_st) == 0) {
        return -EEXIST;
    }

    if (rename(src_norm, dst_full) == 0) {
        return 0;
    }
    if (errno != EXDEV) {
        return -errno;
    }

    /* EXDEV fallback: atomic copy to temp file + rename, then unlink source. */
    rc = files_fs_copy_file(src_norm, dst_dir, dst_name);
    if (rc != 0) {
        return rc;
    }
    if (unlink(src_norm) != 0) {
        /* Distinct error so caller knows destination copy exists but source remains. */
        return -errno;
    }
    return 0;
}

int files_fs_unmount(const char *mountpoint)
{
    if (!mountpoint || mountpoint[0] == '\0' || strcmp(mountpoint, "/") == 0) {
        return -EINVAL;
    }
#ifdef OS01_HOST_TEST
    return -EPERM;
#else
    if (umount2(mountpoint, 0) != 0) {
        return -errno;
    }
    return 0;
#endif
}

bool files_fs_sniff_binary(const uint8_t *buf, size_t len)
{
    if (!buf || len == 0u) {
        return false;
    }
    size_t sample = (len < 512u) ? len : 512u;
    size_t ctrl = 0u;
    for (size_t i = 0; i < sample; i++) {
        uint8_t b = buf[i];
        if (b == 0u) {
            return true;
        }
        if (b < 0x20u && b != '\t' && b != '\n' && b != '\r') {
            ctrl++;
        }
    }
    /* > 15% non-printable control bytes -> binary (pure integer). */
    return (ctrl * 100u) > (sample * 15u);
}

int files_fs_read_preview(const char *full_path, files_preview_t *out)
{
    if (!full_path || !out) {
        return -EINVAL;
    }
    memset(out, 0, sizeof(*out));

    int pflags = O_RDONLY | O_NONBLOCK;
#ifdef O_NOFOLLOW
    pflags |= O_NOFOLLOW;
#endif
    int fd = open(full_path, pflags);
    if (fd < 0) {
        if (errno == ELOOP) {
            struct stat lst;
            if (lstat(full_path, &lst) == 0) {
                out->total_size = (lst.st_size > 0) ? (uint64_t)lst.st_size : 0u;
                out->is_binary = true;
                return 0;
            }
        }
        return -errno;
    }

    struct stat st;
    if (fstat(fd, &st) != 0) {
        int err = errno;
        close(fd);
        return -err;
    }
    out->total_size = (st.st_size > 0) ? (uint64_t)st.st_size : 0u;
    if (!S_ISREG(st.st_mode)) {
        close(fd);
        out->is_binary = true;
        return 0;
    }

    size_t total = 0u;
    while (total < FILES_PREVIEW_MAX_BYTES) {
        ssize_t n = read(fd, out->text + total, FILES_PREVIEW_MAX_BYTES - total);
        if (n == 0) {
            break;
        }
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            int err = errno;
            close(fd);
            return -err;
        }
        total += (size_t)n;
    }

    uint8_t extra = 0u;
    ssize_t more;
    do {
        more = read(fd, &extra, 1u);
    } while (more < 0 && errno == EINTR);
    close(fd);

    out->len       = total;
    out->text[total] = '\0';
    out->truncated = (more > 0) || (out->total_size > FILES_PREVIEW_MAX_BYTES);
    out->is_binary = files_fs_sniff_binary((const uint8_t *)out->text, total);
    if (out->is_binary) {
        out->text[0] = '\0';
        out->len = 0u;
    }
    return 0;
}

void files_fmt_size(uint64_t bytes, char *out, size_t cap)
{
    if (!out || cap == 0u) {
        return;
    }
    if (bytes < 1024u) {
        snprintf(out, cap, "%llu B", (unsigned long long)bytes);
        return;
    }
    static const char *const units[] = { "KiB", "MiB", "GiB" };
    uint64_t scaled = bytes;
    size_t u = 0u;
    while (scaled >= 1024u * 1024u && u + 1u < 3u) {
        scaled /= 1024u;
        u++;
    }
    uint64_t whole = scaled / 1024u;
    uint64_t tenths = ((scaled % 1024u) * 10u) / 1024u;
    snprintf(out, cap, "%llu.%llu %s",
             (unsigned long long)whole, (unsigned long long)tenths, units[u]);
}

const char *files_kind_label(files_entry_kind_t kind)
{
    switch (kind) {
    case FILES_KIND_DIR:     return "目录";
    case FILES_KIND_SYMLINK: return "链接";
    case FILES_KIND_FILE:    return "文件";
    default:                 return "设备";
    }
}
