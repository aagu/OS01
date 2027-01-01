#include "os01_install.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int join_path(const char *root, const char *abs_path,
                     char *out, size_t out_sz)
{
    int n;
    if (!root || !root[0] || strcmp(root, "/") == 0) {
        n = snprintf(out, out_sz, "%s", abs_path);
    } else {
        n = snprintf(out, out_sz, "%s%s", root, abs_path);
    }
    return (n > 0 && (size_t)n < out_sz) ? 0 : -1;
}

static bool has_suffix(const char *s, const char *suf)
{
    size_t sl = strlen(s);
    size_t fl = strlen(suf);
    return sl >= fl && strcmp(s + sl - fl, suf) == 0;
}

static bool is_excluded_live_path(const char *abs_path)
{
    if (!abs_path || abs_path[0] != '/') return true;
    /* /boot is handled separately by os01_install_boot_copy() */
    if (strcmp(abs_path, "/boot") == 0 || strncmp(abs_path, "/boot/", 6) == 0) return true;
    /* Runtime / pseudo filesystems */
    if (strncmp(abs_path, "/proc/", 6) == 0 || strncmp(abs_path, "/dev/", 5) == 0 ||
        strncmp(abs_path, "/tmp/", 5) == 0 || strncmp(abs_path, "/mnt/", 5) == 0) {
        return true;
    }
    /* Logs and transient package state */
    if (strncmp(abs_path, "/var/log/", 9) == 0) return true;
    if (strncmp(abs_path, "/var/lib/pkg/cache/", 19) == 0 ||
        strncmp(abs_path, "/var/lib/pkg/backup/", 20) == 0 ||
        strncmp(abs_path, "/var/lib/pkg/stage/", 19) == 0 ||
        strncmp(abs_path, "/var/lib/pkg/state/", 19) == 0 ||
        strcmp(abs_path, "/var/lib/pkg/txn.log") == 0 ||
        strcmp(abs_path, "/var/lib/pkg/lock") == 0) {
        return true;
    }
    /* Machine-unique SSH host keys must regenerate on first boot */
    if (strncmp(abs_path, "/etc/dropbear/", 14) == 0 &&
        has_suffix(abs_path, "_host_key")) {
        return true;
    }
    return false;
}

static int ensure_parent(const char *path)
{
    char buf[OS01_INSTALL_MAX_PATH];
    size_t len = strlen(path);
    if (len >= sizeof(buf)) return -1;
    memcpy(buf, path, len + 1);
    char *sl = strrchr(buf, '/');
    if (!sl || sl == buf) return 0;
    *sl = '\0';
    return os01_install_mkdir_p(buf, 0755);
}

static int clone_node(const char *src_root, const char *dst_root,
                      const char *abs_path, bool expect_symlink,
                      const char *list_target)
{
    if (is_excluded_live_path(abs_path)) return 0;

    char src[OS01_INSTALL_MAX_PATH], dst[OS01_INSTALL_MAX_PATH];
    if (join_path(src_root, abs_path, src, sizeof(src)) != 0 ||
        join_path(dst_root, abs_path, dst, sizeof(dst)) != 0) {
        return -1;
    }

    struct stat st;
    if (lstat(src, &st) != 0) {
        if (expect_symlink && list_target && list_target[0]) {
            /* Shadowed or missing symlink on live system; recreate if dst missing */
            struct stat dst_st;
            if (lstat(dst, &dst_st) == 0) return 0;
            if (ensure_parent(dst) != 0) return -1;
            return symlink(list_target, dst);
        }
        /* Skip absent optional/shadowed entries */
        if (errno == ENOENT) return 0;
        return -1;
    }

    if (S_ISLNK(st.st_mode)) {
        char tgt[OS01_INSTALL_MAX_PATH];
        ssize_t rl = readlink(src, tgt, sizeof(tgt) - 1);
        if (rl < 0) return -1;
        tgt[rl] = '\0';
        if (ensure_parent(dst) != 0) return -1;
        (void)unlink(dst);
        return symlink(tgt, dst);
    }

    if (S_ISREG(st.st_mode)) {
        /* If a file already exists on dst as a symlink (e.g. system.list processed earlier), replace it */
        struct stat dst_st;
        if (lstat(dst, &dst_st) == 0 && S_ISLNK(dst_st.st_mode)) {
            (void)unlink(dst);
        }
        return os01_install_copy_file(src, dst, st.st_mode & 07777u);
    }

    return 0;
}

static int read_entire_file(const char *path, char **out_buf, size_t *out_len)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        return -1;
    }
    size_t sz = (size_t)st.st_size;
    if (sz > 8u * 1024u * 1024u) {
        close(fd);
        return -1;
    }
    char *buf = (char *)malloc(sz + 1);
    if (!buf) {
        close(fd);
        return -1;
    }
    size_t off = 0;
    while (off < sz) {
        ssize_t r = read(fd, buf + off, sz - off);
        if (r < 0) {
            if (errno == EINTR) continue;
            free(buf);
            close(fd);
            return -1;
        }
        if (r == 0) break;
        off += (size_t)r;
    }
    close(fd);
    buf[off] = '\0';
    *out_buf = buf;
    *out_len = off;
    return 0;
}

static int clone_entries_from_list_file(const char *list_path,
                                        const char *src_root,
                                        const char *dst_root)
{
    char *buf = NULL;
    size_t len = 0;
    if (read_entire_file(list_path, &buf, &len) != 0) {
        return -1;
    }

    int rc = 0;
    size_t pos = 0;
    while (pos < len) {
        const char *nl = (const char *)memchr(buf + pos, '\n', len - pos);
        size_t l = nl ? (size_t)(nl - (buf + pos)) : (len - pos);
        while (l > 0 && (buf[pos + l - 1] == '\r')) l--;
        if (l > 0 && buf[pos] != '#') {
            char line[1024];
            if (l >= sizeof(line)) l = sizeof(line) - 1;
            memcpy(line, buf + pos, l);
            line[l] = '\0';

            /* Parse v2 row: kind \t partition \t path \t owner \t mode_or_target ... */
            char *fields[10];
            size_t fi = 0;
            char *cur = line;
            while (fi < 10) {
                fields[fi++] = cur;
                char *tab = strchr(cur, '\t');
                if (!tab) break;
                *tab = '\0';
                cur = tab + 1;
            }
            if (fi >= 5 && (strcmp(fields[0], "file") == 0 || strcmp(fields[0], "symlink") == 0)) {
                bool is_sym = (strcmp(fields[0], "symlink") == 0);
                if (strcmp(fields[1], "root") == 0) {
                    if (clone_node(src_root, dst_root, fields[2], is_sym,
                                   is_sym ? fields[4] : NULL) != 0) {
                        rc = -1;
                        break;
                    }
                }
            } else if (fi >= 1 && fields[0][0] == '/') {
                /* Legacy v1 single-column or path-first list */
                if (clone_node(src_root, dst_root, fields[0], false, NULL) != 0) {
                    rc = -1;
                    break;
                }
            }
        }
        pos += (nl ? (size_t)(nl - (buf + pos)) + 1 : len - pos);
    }

    free(buf);
    return rc;
}

static int copy_meta_dir(const char *src_root, const char *dst_root)
{
    char src_meta[OS01_INSTALL_MAX_PATH], dst_meta[OS01_INSTALL_MAX_PATH];
    if (join_path(src_root, "/var/lib/pkg/meta", src_meta, sizeof(src_meta)) != 0 ||
        join_path(dst_root, "/var/lib/pkg/meta", dst_meta, sizeof(dst_meta)) != 0) {
        return -1;
    }

    DIR *d = opendir(src_meta);
    if (!d) {
        return (errno == ENOENT) ? 0 : -1;
    }
    if (os01_install_mkdir_p(dst_meta, 0755) != 0) {
        closedir(d);
        return -1;
    }

    struct dirent *de;
    int rc = 0;
    while ((de = readdir(d)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        char sp[OS01_INSTALL_MAX_PATH], dp[OS01_INSTALL_MAX_PATH];
        int n1 = snprintf(sp, sizeof(sp), "%s/%s", src_meta, de->d_name);
        int n2 = snprintf(dp, sizeof(dp), "%s/%s", dst_meta, de->d_name);
        if (n1 < 0 || (size_t)n1 >= sizeof(sp) || n2 < 0 || (size_t)n2 >= sizeof(dp)) {
            rc = -1;
            break;
        }
        struct stat st;
        if (lstat(sp, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        if (os01_install_copy_file(sp, dp, st.st_mode & 07777u) != 0) {
            rc = -1;
            break;
        }
    }
    closedir(d);
    return rc;
}

int os01_install_live_clone(const char *src_root, const char *dst_root)
{
    if (!src_root || !dst_root || !dst_root[0]) return -1;

    /* 1. Copy installed.db */
    char src_db[OS01_INSTALL_MAX_PATH], dst_db[OS01_INSTALL_MAX_PATH];
    if (join_path(src_root, "/var/lib/pkg/installed.db", src_db, sizeof(src_db)) != 0 ||
        join_path(dst_root, "/var/lib/pkg/installed.db", dst_db, sizeof(dst_db)) != 0) {
        return -1;
    }
    struct stat st;
    if (stat(src_db, &st) != 0 || !S_ISREG(st.st_mode)) {
        fprintf(stderr, "os01-install: missing live package DB %s\n", src_db);
        return -1;
    }
    if (os01_install_copy_file(src_db, dst_db, 0644) != 0) {
        fprintf(stderr, "os01-install: failed to copy installed.db\n");
        return -1;
    }

    /* 2. Clone all package files/<pkg>.list and their payload files */
    char src_files_dir[OS01_INSTALL_MAX_PATH], dst_files_dir[OS01_INSTALL_MAX_PATH];
    if (join_path(src_root, "/var/lib/pkg/files", src_files_dir, sizeof(src_files_dir)) != 0 ||
        join_path(dst_root, "/var/lib/pkg/files", dst_files_dir, sizeof(dst_files_dir)) != 0) {
        return -1;
    }
    if (os01_install_mkdir_p(dst_files_dir, 0755) != 0) return -1;

    DIR *d = opendir(src_files_dir);
    if (!d) {
        fprintf(stderr, "os01-install: cannot open %s: %s\n",
                src_files_dir, strerror(errno));
        return -1;
    }
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (!has_suffix(de->d_name, ".list")) continue;
        if (strcmp(de->d_name, "system.list") == 0) continue; /* handled in step 3 */
        char sl[OS01_INSTALL_MAX_PATH], dl[OS01_INSTALL_MAX_PATH];
        int n1 = snprintf(sl, sizeof(sl), "%s/%s", src_files_dir, de->d_name);
        int n2 = snprintf(dl, sizeof(dl), "%s/%s", dst_files_dir, de->d_name);
        if (n1 < 0 || (size_t)n1 >= sizeof(sl) || n2 < 0 || (size_t)n2 >= sizeof(dl)) {
            closedir(d);
            return -1;
        }
        if (os01_install_copy_file(sl, dl, 0644) != 0) {
            closedir(d);
            return -1;
        }
        if (clone_entries_from_list_file(sl, src_root, dst_root) != 0) {
            closedir(d);
            return -1;
        }
    }
    closedir(d);

    /* 3. Dual-path system.list read (files/system.list -> system.list), canonical write to files/system.list */
    char src_sys[OS01_INSTALL_MAX_PATH], dst_sys[OS01_INSTALL_MAX_PATH];
    bool have_sys = false;
    if (join_path(src_root, "/var/lib/pkg/files/system.list", src_sys, sizeof(src_sys)) == 0 &&
        stat(src_sys, &st) == 0 && S_ISREG(st.st_mode)) {
        have_sys = true;
    } else if (join_path(src_root, "/var/lib/pkg/system.list", src_sys, sizeof(src_sys)) == 0 &&
               stat(src_sys, &st) == 0 && S_ISREG(st.st_mode)) {
        have_sys = true;
    }
    if (have_sys) {
        if (join_path(dst_root, "/var/lib/pkg/files/system.list", dst_sys, sizeof(dst_sys)) != 0 ||
            os01_install_copy_file(src_sys, dst_sys, 0644) != 0 ||
            clone_entries_from_list_file(src_sys, src_root, dst_root) != 0) {
            return -1;
        }
    }

    /* 4. Copy var/lib/pkg/meta/<files> if present */
    if (copy_meta_dir(src_root, dst_root) != 0) {
        return -1;
    }

    /* 5. Copy /etc/ospkg/repo.conf if present (in case not owned by a package list) */
    char src_rc[OS01_INSTALL_MAX_PATH], dst_rc[OS01_INSTALL_MAX_PATH];
    if (join_path(src_root, "/etc/ospkg/repo.conf", src_rc, sizeof(src_rc)) == 0 &&
        join_path(dst_root, "/etc/ospkg/repo.conf", dst_rc, sizeof(dst_rc)) == 0 &&
        stat(src_rc, &st) == 0 && S_ISREG(st.st_mode)) {
        struct stat dst_st;
        if (lstat(dst_rc, &dst_st) != 0) {
            if (os01_install_copy_file(src_rc, dst_rc, 0644) != 0) return -1;
        }
    }

    return 0;
}
