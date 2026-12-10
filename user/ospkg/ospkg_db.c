#include "ospkg.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef OS01_HOST_TEST
#include <sys/file.h>
#endif

void ospkg_db_free(ospkg_db_t *db)
{
    if (!db) return;
    free(db->entries);
    db->entries = NULL;
    db->count = 0;
    db->cap = 0;
}

int ospkg_db_parse_entry_line(const char *line, ospkg_db_entry_t *out)
{
    memset(out, 0, sizeof(*out));
    char buf[OSPKG_INDEX_MAX_LINE + 1];
    size_t len = strlen(line);
    if (len == 0 || len >= sizeof(buf)) {
        return -1;
    }
    memcpy(buf, line, len + 1);

    char *fields[7];
    size_t fi = 0;
    char *cur = buf;
    for (;;) {
        if (fi >= 7) return -1;
        fields[fi++] = cur;
        char *tab = strchr(cur, '\t');
        if (!tab) break;
        *tab = '\0';
        cur = tab + 1;
    }
    if (fi != 7) return -1;

    if (!ospkg_validate_name(fields[0])) return -1;
    snprintf(out->name, sizeof(out->name), "%s", fields[0]);

    if (ospkg_parse_ver(fields[1], &out->version) != 0) return -1;
    snprintf(out->version_str, sizeof(out->version_str), "%s", fields[1]);

    if (!ospkg_validate_arch(fields[2])) return -1;
    snprintf(out->arch, sizeof(out->arch), "%s", fields[2]);

    out->type = ospkg_type_from_str(fields[3]);
    if (out->type == OSPKG_TYPE_UNKNOWN) return -1;

    if (!ospkg_validate_sha256(fields[4])) return -1;
    snprintf(out->sha256, sizeof(out->sha256), "%s", fields[4]);

    char *endp = NULL;
    unsigned long long ep = strtoull(fields[5], &endp, 10);
    if (!endp || *endp != '\0') return -1;
    out->install_epoch = (uint64_t)ep;

    if (ospkg_parse_deps(fields[6], out->deps, OSPKG_MAX_DEPS, &out->dep_count) != 0) {
        return -1;
    }
    snprintf(out->deps_raw, sizeof(out->deps_raw), "%s", fields[6]);
    return 0;
}

int ospkg_db_format_entry(const ospkg_db_entry_t *ent, char *out, size_t out_sz)
{
    int n = snprintf(out, out_sz, "%s\t%s\t%s\t%s\t%s\t%llu\t%s",
                     ent->name,
                     ent->version_str,
                     ent->arch,
                     ospkg_type_to_str(ent->type),
                     ent->sha256,
                     (unsigned long long)ent->install_epoch,
                     ent->deps_raw[0] ? ent->deps_raw : "-");
    if (n < 0 || (size_t)n >= out_sz) {
        return -1;
    }
    return 0;
}

int ospkg_db_load(const ospkg_ctx_t *ctx, ospkg_db_t *db)
{
    memset(db, 0, sizeof(*db));
    char p[OSPKG_MAX_PATH];
    if (ospkg_pkg_path(ctx, "installed.db", p, sizeof(p)) != 0) {
        return -1;
    }
    char *buf = NULL;
    size_t len = 0;
    if (ospkg_read_file_all(p, OSPKG_INDEX_MAX_BYTES, &buf, &len) != 0) {
        if (errno == ENOENT) {
            return 0; /* empty DB */
        }
        return -1;
    }

    size_t pos = 0;
    while (pos < len) {
        const char *nl = (const char *)memchr(buf + pos, '\n', len - pos);
        size_t l = nl ? (size_t)(nl - (buf + pos)) : (len - pos);
        if (l > 0 && buf[pos + l - 1] == '\r') {
            free(buf);
            ospkg_db_free(db);
            return -1;
        }
        if (l == 0 || buf[pos] == '#') {
            pos += l + (nl ? 1 : 0);
            continue;
        }
        if (l >= OSPKG_INDEX_MAX_LINE) {
            free(buf);
            ospkg_db_free(db);
            return -1;
        }
        char line[OSPKG_INDEX_MAX_LINE + 1];
        memcpy(line, buf + pos, l);
        line[l] = '\0';

        ospkg_db_entry_t ent;
        if (ospkg_db_parse_entry_line(line, &ent) != 0) {
            free(buf);
            ospkg_db_free(db);
            return -1;
        }
        if (ospkg_db_upsert(db, &ent) != 0) {
            free(buf);
            ospkg_db_free(db);
            return -1;
        }
        pos += l + (nl ? 1 : 0);
    }
    free(buf);
    return 0;
}

int ospkg_db_save(const ospkg_ctx_t *ctx, const ospkg_db_t *db)
{
    char dir[OSPKG_MAX_PATH];
    if (ospkg_pkg_path(ctx, "", dir, sizeof(dir)) != 0 ||
        ospkg_mkdir_p(dir, 0755) != 0) {
        return -1;
    }
    char p[OSPKG_MAX_PATH];
    if (ospkg_pkg_path(ctx, "installed.db", p, sizeof(p)) != 0) {
        return -1;
    }

    size_t cap = 4096;
    char *out = (char *)malloc(cap);
    if (!out) return -1;
    size_t used = 0;

    for (size_t i = 0; i < db->count; i++) {
        char line[OSPKG_INDEX_MAX_LINE + 2];
        if (ospkg_db_format_entry(&db->entries[i], line, sizeof(line) - 1) != 0) {
            free(out);
            return -1;
        }
        size_t l = strlen(line);
        line[l++] = '\n';
        if (used + l + 1 > cap) {
            while (used + l + 1 > cap) cap *= 2;
            char *nb = (char *)realloc(out, cap);
            if (!nb) {
                free(out);
                return -1;
            }
            out = nb;
        }
        memcpy(out + used, line, l);
        used += l;
    }

    int rc = ospkg_write_file_atomic(p, out, used, 0644);
    free(out);
    return rc;
}

ospkg_db_entry_t *ospkg_db_find(ospkg_db_t *db, const char *name)
{
    for (size_t i = 0; i < db->count; i++) {
        if (strcmp(db->entries[i].name, name) == 0) {
            return &db->entries[i];
        }
    }
    return NULL;
}

const ospkg_db_entry_t *ospkg_db_find_const(const ospkg_db_t *db, const char *name)
{
    for (size_t i = 0; i < db->count; i++) {
        if (strcmp(db->entries[i].name, name) == 0) {
            return &db->entries[i];
        }
    }
    return NULL;
}

int ospkg_db_upsert(ospkg_db_t *db, const ospkg_db_entry_t *ent)
{
    ospkg_db_entry_t *ex = ospkg_db_find(db, ent->name);
    if (ex) {
        *ex = *ent;
        return 0;
    }
    if (db->count == db->cap) {
        size_t ncap = db->cap ? db->cap * 2 : 32;
        ospkg_db_entry_t *ne = (ospkg_db_entry_t *)realloc(
            db->entries, ncap * sizeof(ospkg_db_entry_t));
        if (!ne) return -1;
        db->entries = ne;
        db->cap = ncap;
    }
    db->entries[db->count++] = *ent;
    return 0;
}

int ospkg_db_remove(ospkg_db_t *db, const char *name)
{
    for (size_t i = 0; i < db->count; i++) {
        if (strcmp(db->entries[i].name, name) == 0) {
            if (i + 1 < db->count) {
                memmove(&db->entries[i], &db->entries[i + 1],
                        (db->count - i - 1) * sizeof(ospkg_db_entry_t));
            }
            db->count--;
            return 0;
        }
    }
    return -1;
}

int ospkg_files_list_load(const char *path, ospkg_file_list_t *out)
{
    memset(out, 0, sizeof(*out));
    char *buf = NULL;
    size_t len = 0;
    if (ospkg_read_file_all(path, OSPKG_INDEX_MAX_BYTES, &buf, &len) != 0) {
        if (errno == ENOENT) return 0;
        return -1;
    }
    size_t pos = 0;
    while (pos < len) {
        const char *nl = (const char *)memchr(buf + pos, '\n', len - pos);
        size_t l = nl ? (size_t)(nl - (buf + pos)) : (len - pos);
        if (l == 0) {
            pos += l + (nl ? 1 : 0);
            continue;
        }
        if (l >= OSPKG_MAX_PATH + 80) {
            free(buf);
            ospkg_file_list_free(out);
            return -1;
        }
        char line[OSPKG_MAX_PATH + 80];
        memcpy(line, buf + pos, l);
        line[l] = '\0';
        char *tab = strchr(line, '\t');
        if (!tab) {
            free(buf);
            ospkg_file_list_free(out);
            return -1;
        }
        *tab = '\0';
        const char *sha = line;
        const char *fp  = tab + 1;
        if (!ospkg_validate_sha256(sha) || fp[0] != '/') {
            free(buf);
            ospkg_file_list_free(out);
            return -1;
        }
        if (ospkg_file_list_push(out, fp, sha, 0644, 0) != 0) {
            free(buf);
            ospkg_file_list_free(out);
            return -1;
        }
        pos += l + (nl ? 1 : 0);
    }
    free(buf);
    return 0;
}

int ospkg_files_list_save(const char *path, const ospkg_file_list_t *fl)
{
    size_t cap = 4096;
    char *buf = (char *)malloc(cap);
    if (!buf) return -1;
    size_t used = 0;
    for (size_t i = 0; i < fl->count; i++) {
        char line[OSPKG_MAX_PATH + 80];
        int n = snprintf(line, sizeof(line), "%s\t%s\n",
                         fl->entries[i].sha256, fl->entries[i].path);
        if (n < 0 || (size_t)n >= sizeof(line)) {
            free(buf);
            return -1;
        }
        if (used + (size_t)n + 1 > cap) {
            while (used + (size_t)n + 1 > cap) cap *= 2;
            char *nb = (char *)realloc(buf, cap);
            if (!nb) {
                free(buf);
                return -1;
            }
            buf = nb;
        }
        memcpy(buf + used, line, (size_t)n);
        used += (size_t)n;
    }
    int rc = ospkg_write_file_atomic(path, buf, used, 0644);
    free(buf);
    return rc;
}

int ospkg_check_file_conflicts(const ospkg_ctx_t *ctx, const char *self_name,
                               const ospkg_file_list_t *new_files)
{
    char files_dir[OSPKG_MAX_PATH];
    if (ospkg_pkg_path(ctx, "files", files_dir, sizeof(files_dir)) != 0) {
        return OSPKG_ERR_IO;
    }
    DIR *d = opendir(files_dir);
    if (!d) {
        return (errno == ENOENT) ? OSPKG_OK : OSPKG_ERR_IO;
    }
    char self_file[OSPKG_MAX_NAME + 8];
    snprintf(self_file, sizeof(self_file), "%s.list", self_name);

    struct dirent *de;
    int rc = OSPKG_OK;
    while ((de = readdir(d)) != NULL) {
        size_t nlen = strlen(de->d_name);
        if (nlen <= 5 || strcmp(de->d_name + nlen - 5, ".list") != 0) {
            continue;
        }
        if (strcmp(de->d_name, self_file) == 0) {
            continue;
        }
        char list_path[OSPKG_MAX_PATH];
        int n = snprintf(list_path, sizeof(list_path), "%s/%s", files_dir, de->d_name);
        if (n < 0 || (size_t)n >= sizeof(list_path)) continue;

        ospkg_file_list_t other;
        if (ospkg_files_list_load(list_path, &other) != 0) {
            rc = OSPKG_ERR_VERIFY;
            break;
        }
        for (size_t i = 0; i < new_files->count && rc == OSPKG_OK; i++) {
            for (size_t j = 0; j < other.count; j++) {
                if (strcmp(new_files->entries[i].path, other.entries[j].path) == 0) {
                    fprintf(stderr, "ospkg: file conflict: %s already owned by %.*s\n",
                            new_files->entries[i].path, (int)(nlen - 5), de->d_name);
                    rc = OSPKG_ERR_VERIFY;
                    break;
                }
            }
        }
        ospkg_file_list_free(&other);
        if (rc != OSPKG_OK) break;
    }
    closedir(d);
    return rc;
}

int ospkg_check_disk_conflicts(const ospkg_ctx_t *ctx,
                               const ospkg_file_list_t *new_files)
{
    for (size_t i = 0; i < new_files->count; i++) {
        const char *abs_p = new_files->entries[i].path;
        /* Check every parent directory component for symlinks or non-dir */
        char walk[OSPKG_MAX_PATH];
        snprintf(walk, sizeof(walk), "%s", abs_p);
        for (char *s = walk + 1; *s; s++) {
            if (*s == '/') {
                *s = '\0';
                char full_parent[OSPKG_MAX_PATH];
                if (ospkg_join_root(ctx, walk, full_parent, sizeof(full_parent)) != 0) {
                    return OSPKG_ERR_VERIFY;
                }
                struct stat pst;
                if (lstat(full_parent, &pst) == 0) {
                    if (S_ISLNK(pst.st_mode) || !S_ISDIR(pst.st_mode)) {
                        fprintf(stderr, "ospkg: parent path conflict: %s\n", walk);
                        return OSPKG_ERR_VERIFY;
                    }
                }
                *s = '/';
            }
        }

        /* Check target path itself */
        char full[OSPKG_MAX_PATH];
        if (ospkg_join_root(ctx, abs_p, full, sizeof(full)) != 0) {
            return OSPKG_ERR_VERIFY;
        }
        struct stat st;
        if (lstat(full, &st) == 0) {
            if (S_ISLNK(st.st_mode) || !S_ISREG(st.st_mode)) {
                fprintf(stderr, "ospkg: target path type conflict: %s\n", abs_p);
                return OSPKG_ERR_VERIFY;
            }
        }
    }
    return OSPKG_OK;
}

int ospkg_reboot_pending_read(const ospkg_ctx_t *ctx, char *out_bid, size_t out_sz)
{
    char p[OSPKG_MAX_PATH];
    if (ospkg_pkg_path(ctx, "state/reboot_pending", p, sizeof(p)) != 0) {
        return -1;
    }
    char *buf = NULL;
    size_t len = 0;
    if (ospkg_read_file_all(p, 128, &buf, &len) != 0) {
        return -1;
    }
    while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r')) {
        buf[--len] = '\0';
    }
    int n = snprintf(out_bid, out_sz, "%s", buf);
    free(buf);
    return (n > 0 && (size_t)n < out_sz) ? 0 : -1;
}

int ospkg_reboot_pending_write(const ospkg_ctx_t *ctx)
{
    char sdir[OSPKG_MAX_PATH];
    if (ospkg_pkg_path(ctx, "state", sdir, sizeof(sdir)) != 0 ||
        ospkg_mkdir_p(sdir, 0755) != 0) {
        return -1;
    }
    char p[OSPKG_MAX_PATH];
    if (ospkg_pkg_path(ctx, "state/reboot_pending", p, sizeof(p)) != 0) {
        return -1;
    }
    char line[96];
    int n = snprintf(line, sizeof(line), "%s\n", ctx->boot_id);
    if (n <= 0 || (size_t)n >= sizeof(line)) return -1;
    return ospkg_write_file_atomic(p, line, (size_t)n, 0644);
}

int ospkg_reboot_pending_clear(const ospkg_ctx_t *ctx)
{
    char p[OSPKG_MAX_PATH];
    if (ospkg_pkg_path(ctx, "state/reboot_pending", p, sizeof(p)) != 0) {
        return -1;
    }
    if (unlink(p) != 0 && errno != ENOENT) {
        return -1;
    }
    (void)ospkg_fsync_dir_of(p);
    return 0;
}

void ospkg_reboot_pending_reconcile(const ospkg_ctx_t *ctx)
{
    char stored[64];
    if (ospkg_reboot_pending_read(ctx, stored, sizeof(stored)) == 0) {
        if (strcmp(stored, ctx->boot_id) != 0) {
            (void)ospkg_reboot_pending_clear(ctx);
        }
    }
}

static bool lock_file_is_stale(const ospkg_ctx_t *ctx, const char *lock_path)
{
    char *buf = NULL;
    size_t len = 0;
    if (ospkg_read_file_all(lock_path, 256, &buf, &len) != 0) {
        return false;
    }
    long pid_val = -1;
    char bid[64] = {0};

    char *p = buf;
    while (*p) {
        char *nl = strchr(p, '\n');
        if (nl) *nl = '\0';
        if (strncmp(p, "pid=", 4) == 0) {
            pid_val = strtol(p + 4, NULL, 10);
        } else if (strncmp(p, "boot_id=", 8) == 0) {
            snprintf(bid, sizeof(bid), "%s", p + 8);
        }
        if (!nl) break;
        p = nl + 1;
    }
    free(buf);

    if (bid[0] && strcmp(bid, ctx->boot_id) != 0) {
        return true; /* lock from a previous boot */
    }
    if (pid_val > 0) {
        if (kill((pid_t)pid_val, 0) == -1 && errno == ESRCH) {
            return true; /* holder process no longer exists */
        }
    }
    return false;
}

static int acquire_link_lock(const ospkg_ctx_t *ctx, ospkg_lock_t *lk)
{
    pid_t me = getpid();
    char tmp[OSPKG_MAX_PATH];
    int n = snprintf(tmp, sizeof(tmp), "%s.%ld.tmp", lk->lock_path, (long)me);
    if (n < 0 || (size_t)n >= sizeof(tmp)) {
        return OSPKG_ERR_IO;
    }

    char body[128];
    int blen = snprintf(body, sizeof(body), "pid=%ld\nboot_id=%s\n",
                        (long)me, ctx->boot_id);
    if (blen <= 0 || (size_t)blen >= sizeof(body)) {
        return OSPKG_ERR_IO;
    }

    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        return OSPKG_ERR_IO;
    }
    ssize_t w = write(fd, body, (size_t)blen);
    int fs = fsync(fd);
    close(fd);
    if (w != blen || fs != 0) {
        unlink(tmp);
        return OSPKG_ERR_IO;
    }

    for (int attempt = 0; attempt < 2; attempt++) {
        errno = 0;
        if (link(tmp, lk->lock_path) == 0) {
            unlink(tmp);
            lk->using_flock = false;
            lk->using_dir_lock = false;
            lk->fd = -1;
            return OSPKG_OK;
        }
        struct stat lst;
        if (errno != EEXIST || stat(lk->lock_path, &lst) != 0) {
            /* OS01 libc link() is a stub; fall back to atomic mkdir() lock */
            unlink(tmp);
            char owner_path[OSPKG_MAX_PATH];
            if (snprintf(owner_path, sizeof(owner_path), "%s/owner", lk->lock_path) >= (int)sizeof(owner_path)) {
                return OSPKG_ERR_IO;
            }
            for (int da = 0; da < 2; da++) {
                if (mkdir(lk->lock_path, 0755) == 0) {
                    (void)ospkg_write_file_atomic(owner_path, body, (size_t)blen, 0644);
                    lk->using_flock = false;
                    lk->using_dir_lock = true;
                    lk->fd = -1;
                    return OSPKG_OK;
                }
                if (errno != EEXIST) {
                    return OSPKG_ERR_IO;
                }
                if (da == 0 && lock_file_is_stale(ctx, owner_path)) {
                    (void)unlink(owner_path);
                    if (rmdir(lk->lock_path) == 0) {
                        continue;
                    }
                }
                return OSPKG_ERR_LOCK;
            }
            return OSPKG_ERR_LOCK;
        }
        if (attempt == 0 && lock_file_is_stale(ctx, lk->lock_path)) {
            char stale[OSPKG_MAX_PATH];
            snprintf(stale, sizeof(stale), "%s.stale.%ld", lk->lock_path, (long)me);
            if (rename(lk->lock_path, stale) == 0) {
                unlink(stale);
                continue;
            }
        }
        unlink(tmp);
        return OSPKG_ERR_LOCK;
    }
    unlink(tmp);
    return OSPKG_ERR_LOCK;
}

int ospkg_lock_acquire(const ospkg_ctx_t *ctx, ospkg_lock_t *lk)
{
    memset(lk, 0, sizeof(*lk));
    lk->fd = -1;

    char dir[OSPKG_MAX_PATH];
    if (ospkg_pkg_path(ctx, "", dir, sizeof(dir)) != 0 ||
        ospkg_mkdir_p(dir, 0755) != 0) {
        return OSPKG_ERR_IO;
    }
    if (ospkg_pkg_path(ctx, "lock", lk->lock_path, sizeof(lk->lock_path)) != 0) {
        return OSPKG_ERR_IO;
    }

#ifdef OS01_HOST_TEST
    const char *force_link = getenv("OSPKG_TEST_FORCE_LINK_LOCK");
    if (!force_link || strcmp(force_link, "1") != 0) {
        int fd = open(lk->lock_path, O_RDWR | O_CREAT, 0644);
        if (fd < 0) {
            return OSPKG_ERR_IO;
        }
        if (flock(fd, LOCK_EX | LOCK_NB) == 0) {
            lk->fd = fd;
            lk->using_flock = true;
            return OSPKG_OK;
        }
        int e = errno;
        close(fd);
        if (e == EWOULDBLOCK || e == EAGAIN) {
            return OSPKG_ERR_LOCK;
        }
        if (e != ENOSYS && e != EOPNOTSUPP) {
            return OSPKG_ERR_IO;
        }
    }
#endif
    return acquire_link_lock(ctx, lk);
}

void ospkg_lock_release(ospkg_lock_t *lk)
{
    if (!lk) return;
    if (lk->using_flock) {
        if (lk->fd >= 0) {
#ifdef OS01_HOST_TEST
            (void)flock(lk->fd, LOCK_UN);
#endif
            close(lk->fd);
            lk->fd = -1;
        }
    } else if (lk->using_dir_lock && lk->lock_path[0]) {
        char owner_path[OSPKG_MAX_PATH];
        if (snprintf(owner_path, sizeof(owner_path), "%s/owner", lk->lock_path) < (int)sizeof(owner_path)) {
            (void)unlink(owner_path);
        }
        (void)rmdir(lk->lock_path);
        lk->lock_path[0] = '\0';
        lk->using_dir_lock = false;
    } else if (lk->lock_path[0]) {
        unlink(lk->lock_path);
        lk->lock_path[0] = '\0';
    }
}
