#include "ospkg.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef OS01_HOST_TEST
#include <sys/statfs.h>
#endif
#include <time.h>
#include <unistd.h>

/* ---- Internal path helpers ---- */

static int make_stage_dir(const ospkg_ctx_t *ctx, const char *name,
                          char *out, size_t out_sz)
{
    char rel[OSPKG_MAX_PATH];
    snprintf(rel, sizeof(rel), "stage/%s", name);
    return ospkg_pkg_path(ctx, rel, out, out_sz);
}

static int make_backup_dir(const ospkg_ctx_t *ctx, const char *name,
                           const char *suffix, char *out, size_t out_sz)
{
    char rel[OSPKG_MAX_PATH];
    snprintf(rel, sizeof(rel), "backup/%s.%s", name, suffix);
    return ospkg_pkg_path(ctx, rel, out, out_sz);
}

static int make_pkg_meta_path(const ospkg_ctx_t *ctx, const char *name,
                              const char *ext, char *out, size_t out_sz)
{
    char rel[OSPKG_MAX_PATH];
    int n = snprintf(rel, sizeof(rel), "meta/%s.%s", name, ext);
    if (n < 0 || (size_t)n >= sizeof(rel)) return -1;
    return ospkg_pkg_path(ctx, rel, out, out_sz);
}

static int pkg_meta_backup(const ospkg_ctx_t *ctx, const char *name,
                           const char *btmp_dir)
{
    static const char *const exts[1] = { "applets" };
    for (int i = 0; i < 1; i++) {
        char src[OSPKG_MAX_PATH], dst[OSPKG_MAX_PATH];
        if (make_pkg_meta_path(ctx, name, exts[i], src, sizeof(src)) != 0) return -1;
        struct stat st;
        if (lstat(src, &st) != 0) continue;
        if (!S_ISREG(st.st_mode)) continue;
        int n = snprintf(dst, sizeof(dst), "%s/meta.%s.prev", btmp_dir, exts[i]);
        if (n < 0 || (size_t)n >= sizeof(dst)) return -1;
        if (ospkg_copy_file(src, dst, 0644) != 0) return -1;
    }
    return 0;
}

static int pkg_meta_restore(const ospkg_ctx_t *ctx, const char *name,
                            const char *prev_dir)
{
    static const char *const exts[2] = { "startup", "applets" };
    char mdir[OSPKG_MAX_PATH];
    if (ospkg_pkg_path(ctx, "meta", mdir, sizeof(mdir)) != 0) return -1;
    for (int i = 0; i < 2; i++) {
        char src[OSPKG_MAX_PATH], dst[OSPKG_MAX_PATH];
        int n = snprintf(src, sizeof(src), "%s/meta.%s.prev", prev_dir, exts[i]);
        if (n < 0 || (size_t)n >= sizeof(src)) return -1;
        if (make_pkg_meta_path(ctx, name, exts[i], dst, sizeof(dst)) != 0) return -1;
        struct stat st;
        if (lstat(src, &st) == 0 && S_ISREG(st.st_mode)) {
            if (ospkg_mkdir_p(mdir, 0755) != 0) return -1;
            if (ospkg_copy_file(src, dst, 0644) != 0) return -1;
        } else {
            (void)unlink(dst);
        }
    }
    return 0;
}

static void pkg_meta_remove(const ospkg_ctx_t *ctx, const char *name)
{
    char p[OSPKG_MAX_PATH];
    if (make_pkg_meta_path(ctx, name, "startup", p, sizeof(p)) == 0) (void)unlink(p);
    if (make_pkg_meta_path(ctx, name, "applets", p, sizeof(p)) == 0) (void)unlink(p);
}

static int pkg_meta_resolve_applet_provider(const char *pkg_name,
                                            const ospkg_file_list_t *new_files,
                                            char *out_rel, size_t out_sz)
{
    char preferred[OSPKG_MAX_PATH];
    snprintf(preferred, sizeof(preferred), "/bin/%s", pkg_name);
    const char *sole_bin = NULL;
    size_t bin_count = 0;
    for (size_t i = 0; i < new_files->count; i++) {
        const ospkg_file_entry_t *e = &new_files->entries[i];
        if (e->kind != OSPKG_NODE_FILE) continue;
        if (strncmp(e->path, "/bin/", 5) != 0) continue;
        if (strchr(e->path + 5, '/') != NULL) continue;
        if (strcmp(e->path, preferred) == 0) {
            int n = snprintf(out_rel, out_sz, "%s", e->path + 5);
            return (n > 0 && (size_t)n < out_sz) ? 0 : -1;
        }
        sole_bin = e->path + 5;
        bin_count++;
    }
    if (bin_count == 1 && sole_bin) {
        int n = snprintf(out_rel, out_sz, "%s", sole_bin);
        return (n > 0 && (size_t)n < out_sz) ? 0 : -1;
    }
    return -1;
}

static int pkg_meta_write(const ospkg_ctx_t *ctx, const char *name,
                          const ospkg_pkginfo_t *info,
                          const ospkg_file_list_t *new_files)
{
    char mdir[OSPKG_MAX_PATH], apath[OSPKG_MAX_PATH];
    if (ospkg_pkg_path(ctx, "meta", mdir, sizeof(mdir)) != 0 ||
        make_pkg_meta_path(ctx, name, "applets", apath, sizeof(apath)) != 0) {
        return -1;
    }

    /* applets */
    if (info && info->applets_raw[0] && strcmp(info->applets_raw, "-") != 0) {
        char provider[OSPKG_MAX_SYMLINK_TARGET];
        if (pkg_meta_resolve_applet_provider(name, new_files, provider, sizeof(provider)) != 0) {
            fprintf(stderr, "ospkg: package '%s' declares applets but has no unambiguous /bin target\n", name);
            return -1;
        }
        if (ospkg_mkdir_p(mdir, 0755) != 0) return -1;
        size_t alen = strlen(info->applets_raw);
        size_t cap = strlen(provider) + 16 + alen + 4;
        char *buf = (char *)malloc(cap);
        if (!buf) return -1;
        int hdr_n = snprintf(buf, cap, "provider=%s\n", provider);
        if (hdr_n < 0 || (size_t)hdr_n >= cap) {
            free(buf);
            return -1;
        }
        size_t off = (size_t)hdr_n;
        size_t app_count = 0;
        const char *p = info->applets_raw;
        while (*p) {
            while (*p == ' ' || *p == '\t' || *p == ',') p++;
            if (!*p) break;
            const char *end = strchr(p, ',');
            size_t tok_len = end ? (size_t)(end - p) : strlen(p);
            while (tok_len > 0 && (p[tok_len - 1] == ' ' || p[tok_len - 1] == '\t')) {
                tok_len--;
            }
            if (tok_len > 0) {
                memcpy(buf + off, p, tok_len);
                off += tok_len;
                buf[off++] = '\n';
                app_count++;
            }
            if (!end) break;
            p = end + 1;
        }
        int rc = (app_count > 0) ? ospkg_write_file_atomic(apath, buf, off, 0644) : 0;
        if (app_count == 0) (void)unlink(apath);
        free(buf);
        if (rc != 0) return -1;
    } else {
        (void)unlink(apath);
    }

    return 0;
}

static int make_files_list_path(const ospkg_ctx_t *ctx, const char *name,
                                char *out, size_t out_sz)
{
    char rel[OSPKG_MAX_PATH];
    snprintf(rel, sizeof(rel), "files/%s.list", name);
    return ospkg_pkg_path(ctx, rel, out, out_sz);
}

static const char *pkg_archive_suffix(const char *filename)
{
    if (!filename) return ".tar.zst";
    size_t len = strlen(filename);
    if (len >= 8 && strcmp(filename + len - 8, ".tar.zst") == 0) return ".tar.zst";
    if (len >= 8 && strcmp(filename + len - 8, ".tar.lz4") == 0) return ".tar.lz4";
    if (len >= 7 && strcmp(filename + len - 7, ".tar.gz") == 0)  return ".tar.gz";
    return ".tar.zst";
}

static int make_cache_pkg_path(const ospkg_ctx_t *ctx, const char *name,
                               const char *ver, const char *suffix,
                               char *out, size_t out_sz)
{
    char rel[OSPKG_MAX_PATH];
    snprintf(rel, sizeof(rel), "cache/%s-%s%s", name, ver,
             (suffix && suffix[0]) ? suffix : ".tar.zst");
    return ospkg_pkg_path(ctx, rel, out, out_sz);
}

static void unlink_cache_pkg_variants(const ospkg_ctx_t *ctx, const char *name,
                                      const char *ver)
{
    static const char *const k_exts[] = { ".tar.zst", ".tar.lz4", ".tar.gz" };
    for (size_t i = 0; i < sizeof(k_exts) / sizeof(k_exts[0]); i++) {
        char pkg_path[OSPKG_MAX_PATH], part_path[OSPKG_MAX_PATH];
        if (make_cache_pkg_path(ctx, name, ver, k_exts[i],
                                pkg_path, sizeof(pkg_path)) == 0) {
            (void)unlink(pkg_path);
            if (snprintf(part_path, sizeof(part_path), "%s.part", pkg_path) < (int)sizeof(part_path)) {
                (void)unlink(part_path);
            }
        }
    }
}

static bool file_list_contains(const ospkg_file_list_t *fl, const char *path,
                               const ospkg_file_entry_t **out_ent)
{
    for (size_t i = 0; i < fl->count; i++) {
        if (strcmp(fl->entries[i].path, path) == 0) {
            if (out_ent) *out_ent = &fl->entries[i];
            return true;
        }
    }
    return false;
}

static int write_path_lines(const char *path, const ospkg_file_list_t *fl)
{
    size_t cap = 1024;
    char *buf = (char *)malloc(cap);
    if (!buf) return -1;
    size_t used = 0;
    for (size_t i = 0; i < fl->count; i++) {
        size_t l = strlen(fl->entries[i].path);
        if (used + l + 2 > cap) {
            while (used + l + 2 > cap) cap *= 2;
            char *nb = (char *)realloc(buf, cap);
            if (!nb) {
                free(buf);
                return -1;
            }
            buf = nb;
        }
        memcpy(buf + used, fl->entries[i].path, l);
        buf[used + l] = '\n';
        used += l + 1;
    }
    int rc = ospkg_write_file_atomic(path, buf, used, 0644);
    free(buf);
    return rc;
}

static int read_path_lines(const char *path, ospkg_file_list_t *out)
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
        if (l > 0 && l < OSPKG_MAX_PATH) {
            char line[OSPKG_MAX_PATH];
            memcpy(line, buf + pos, l);
            line[l] = '\0';
            if (line[0] == '/') {
                if (ospkg_file_list_push(out, line, NULL, 0644, 0) != 0) {
                    free(buf);
                    ospkg_file_list_free(out);
                    return -1;
                }
            }
        }
        pos += l + (nl ? 1 : 0);
    }
    free(buf);
    return 0;
}

static void prune_empty_parent_dirs(const ospkg_ctx_t *ctx, const char *abs_file)
{
    char dir[OSPKG_MAX_PATH];
    snprintf(dir, sizeof(dir), "%s", abs_file);
    for (;;) {
        char *sl = strrchr(dir, '/');
        if (!sl || sl == dir) break;
        *sl = '\0';
        if (ospkg_is_protected_dir(dir)) break;
        char full[OSPKG_MAX_PATH];
        if (ospkg_join_root(ctx, dir, full, sizeof(full)) != 0) break;
        if (rmdir(full) != 0) {
            break; /* non-empty or cannot remove */
        }
    }
}

/* Remove stale *.ospkg.tmp files in directories touched by a file list */
static void clean_stale_tmp_for_list(const ospkg_ctx_t *ctx,
                                     const ospkg_file_list_t *fl,
                                     bool is_boot)
{
    for (size_t i = 0; i < fl->count; i++) {
        char full[OSPKG_MAX_PATH];
        if (ospkg_join_root(ctx, fl->entries[i].path, full, sizeof(full)) != 0) {
            continue;
        }
        char tmp[OSPKG_MAX_PATH];
        if (is_boot) {
            if (ospkg_boot_alt_path(full, "NEW", tmp, sizeof(tmp)) == 0) {
                (void)unlink(tmp);
            }
            if (ospkg_boot_alt_path(full, "BKT", tmp, sizeof(tmp)) == 0) {
                (void)unlink(tmp);
            }
        } else {
            int n = snprintf(tmp, sizeof(tmp), "%s.ospkg.tmp", full);
            if (n > 0 && (size_t)n < sizeof(tmp)) {
                (void)unlink(tmp);
            }
        }
    }
}

static int ensure_parent_dir(const char *full_path)
{
    char parent[OSPKG_MAX_PATH];
    snprintf(parent, sizeof(parent), "%s", full_path);
    char *sl = strrchr(parent, '/');
    if (sl && sl != parent) {
        *sl = '\0';
        return ospkg_mkdir_p(parent, 0755);
    }
    return 0;
}

static int atomic_install_ext2_file(const char *src_path, const char *dst_path, mode_t mode)
{
    if (ensure_parent_dir(dst_path) != 0) {
        return -1;
    }
    char tmp[OSPKG_MAX_PATH];
    int n = snprintf(tmp, sizeof(tmp), "%s.ospkg.tmp", dst_path);
    if (n < 0 || (size_t)n >= sizeof(tmp)) {
        return -1;
    }
    if (ospkg_copy_file(src_path, tmp, mode) != 0) {
        return -1;
    }
    if (rename(tmp, dst_path) != 0) {
        unlink(tmp);
        return -1;
    }
    (void)ospkg_fsync_dir_of(dst_path);
    return 0;
}

static int atomic_install_boot_file(const char *src_path, const char *dst_path,
                                    const char *expected_sha256, mode_t mode)
{
    if (ensure_parent_dir(dst_path) != 0) {
        return -1;
    }
    char new_path[OSPKG_MAX_PATH];
    if (ospkg_boot_alt_path(dst_path, "NEW", new_path, sizeof(new_path)) != 0) {
        return -1;
    }
    if (ospkg_copy_file(src_path, new_path, mode) != 0) {
        return -1;
    }
    ospkg_sync_all();

    /* Read back and verify SHA-256 before atomic rename */
    char actual_sha[OSPKG_MAX_SHA256];
    if (ospkg_sha256_file(new_path, actual_sha) != 0 ||
        strcmp(actual_sha, expected_sha256) != 0) {
        unlink(new_path);
        return -1;
    }

    if (rename(new_path, dst_path) != 0) {
        unlink(new_path);
        return -1;
    }
    ospkg_sync_all();
    return 0;
}

/* ---- ABORT_CLEANUP & CLEANUP ---- */

static bool backup_marker_matches(const char *prev_dir, const char *txn_id)
{
    char marker[OSPKG_MAX_PATH];
    if (snprintf(marker, sizeof(marker), "%s/txn_id", prev_dir) >= (int)sizeof(marker)) {
        return false;
    }
    char *buf = NULL;
    size_t len = 0;
    if (ospkg_read_file_all(marker, 256, &buf, &len) != 0) {
        return false;
    }
    while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r' ||
                       buf[len - 1] == ' ' || buf[len - 1] == '\t')) {
        buf[--len] = '\0';
    }
    bool match = (strcmp(buf, txn_id) == 0);
    free(buf);
    return match;
}

static int do_abort_cleanup(const ospkg_ctx_t *ctx, const ospkg_txn_t *txn)
{
    ospkg_progress_stage("aborting transaction");
    /* If BACKUP crashed mid-swap, discard the incomplete new snapshot and
     * restore the previous one. Never remove a snapshot owned by another txn. */
    char prev_dir[OSPKG_MAX_PATH], old_dir[OSPKG_MAX_PATH], tmp_dir[OSPKG_MAX_PATH];
    if (make_backup_dir(ctx, txn->name, "prev", prev_dir, sizeof(prev_dir)) == 0 &&
        make_backup_dir(ctx, txn->name, "prev.old", old_dir, sizeof(old_dir)) == 0 &&
        make_backup_dir(ctx, txn->name, "prev.tmp", tmp_dir, sizeof(tmp_dir)) == 0) {
        struct stat st_prev, st_old;
        bool have_prev = (stat(prev_dir, &st_prev) == 0);
        bool have_old = (stat(old_dir, &st_old) == 0);
        if (have_prev && backup_marker_matches(prev_dir, txn->txn_id)) {
            (void)ospkg_rm_rf(prev_dir);
            have_prev = false;
        }
        if (have_old && !have_prev) {
            (void)rename(old_dir, prev_dir);
        }
        (void)ospkg_rm_rf(tmp_dir);
    }

    char stage_dir[OSPKG_MAX_PATH];
    if (make_stage_dir(ctx, txn->name, stage_dir, sizeof(stage_dir)) == 0) {
        (void)ospkg_rm_rf(stage_dir);
    }

    if (txn->target_version[0] && strcmp(txn->target_version, "-") != 0) {
        unlink_cache_pkg_variants(ctx, txn->name, txn->target_version);
    }

    /* NOTE: NEVER delete cache/INDEX.txt */
    if (ospkg_txn_remove(ctx) != 0) {
        ospkg_progress_clear();
        return OSPKG_ERR_RECOVER;
    }
    ospkg_progress_clear();
    return OSPKG_OK;
}

static int do_cleanup(const ospkg_ctx_t *ctx, const ospkg_txn_t *txn)
{
    ospkg_progress_stage("cleaning up transaction");
    ospkg_maybe_fail("CLEANUP_MID");

    char stage_dir[OSPKG_MAX_PATH];
    if (make_stage_dir(ctx, txn->name, stage_dir, sizeof(stage_dir)) == 0) {
        (void)ospkg_rm_rf(stage_dir);
    }

    char old_dir[OSPKG_MAX_PATH], tmp_dir[OSPKG_MAX_PATH];
    if (make_backup_dir(ctx, txn->name, "prev.old", old_dir, sizeof(old_dir)) == 0) {
        (void)ospkg_rm_rf(old_dir);
    }
    if (make_backup_dir(ctx, txn->name, "prev.tmp", tmp_dir, sizeof(tmp_dir)) == 0) {
        (void)ospkg_rm_rf(tmp_dir);
    }

    if (txn->target_version[0] && strcmp(txn->target_version, "-") != 0) {
        unlink_cache_pkg_variants(ctx, txn->name, txn->target_version);
    }

    if (txn->op == OSPKG_OP_ROLLBACK || txn->discard_backup) {
        char prev_dir[OSPKG_MAX_PATH];
        if (make_backup_dir(ctx, txn->name, "prev", prev_dir, sizeof(prev_dir)) == 0) {
            /* Clean consumed boot .BAK files listed in boot_bak.sha256 */
            char bak_manifest[OSPKG_MAX_PATH];
            if (snprintf(bak_manifest, sizeof(bak_manifest), "%s/boot_bak.sha256", prev_dir) < (int)sizeof(bak_manifest)) {
                ospkg_file_list_t baks;
                if (ospkg_files_list_load(bak_manifest, &baks) == 0) {
                    for (size_t i = 0; i < baks.count; i++) {
                        char full[OSPKG_MAX_PATH], bak[OSPKG_MAX_PATH];
                        if (ospkg_join_root(ctx, baks.entries[i].path, full, sizeof(full)) == 0 &&
                            ospkg_boot_alt_path(full, "BAK", bak, sizeof(bak)) == 0) {
                            (void)unlink(bak);
                        }
                    }
                    ospkg_file_list_free(&baks);
                }
            }
            (void)ospkg_rm_rf(prev_dir);
        }
    }

    if (ospkg_txn_remove(ctx) != 0) {
        ospkg_progress_clear();
        return OSPKG_ERR_RECOVER;
    }
    return OSPKG_OK;
}

/* ---- Idempotent ROLLBACK_APPLY (used by crash recovery and ospkg rollback) ---- */

static bool rollback_file_exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

static bool backup_manifest_has_path(const char *prev_dir, const char *abs_path)
{
    char mp[OSPKG_MAX_PATH];
    if (snprintf(mp, sizeof(mp), "%s/backup.sha256", prev_dir) >= (int)sizeof(mp)) {
        return false;
    }
    ospkg_file_list_t m;
    if (ospkg_files_list_load(mp, &m) != 0) return false;
    bool hit = (ospkg_file_list_find_const(&m, abs_path) != NULL);
    ospkg_file_list_free(&m);
    return hit;
}

/* Validate every artifact required for rollback before changing any state. */
static int prevalidate_rollback(const ospkg_ctx_t *ctx, const ospkg_txn_t *txn)
{
    bool is_boot = (txn->type == OSPKG_TYPE_KERNEL || txn->type == OSPKG_TYPE_BOOT);
    bool require_all = (txn->backup_manifest != 0);
    char prev_dir[OSPKG_MAX_PATH];
    if (make_backup_dir(ctx, txn->name, "prev", prev_dir, sizeof(prev_dir)) != 0) {
        return OSPKG_ERR_RECOVER;
    }
    struct stat st_prev;
    if (stat(prev_dir, &st_prev) != 0 || !S_ISDIR(st_prev.st_mode)) {
        fprintf(stderr, "ospkg: no rollback snapshot found for %s\n", txn->name);
        return OSPKG_ERR_RECOVER;
    }

    char marker[OSPKG_MAX_PATH];
    snprintf(marker, sizeof(marker), "%s/txn_id", prev_dir);
    if (require_all) {
        if (!rollback_file_exists(marker)) {
            fprintf(stderr, "ospkg: rollback snapshot marker missing for %s\n", txn->name);
            return OSPKG_ERR_RECOVER;
        }
        if (txn->op != OSPKG_OP_ROLLBACK) {
            char *mb = NULL;
            size_t ml = 0;
            if (ospkg_read_file_all(marker, 256, &mb, &ml) != 0) {
                fprintf(stderr, "ospkg: cannot read rollback snapshot marker for %s\n",
                        txn->name);
                return OSPKG_ERR_RECOVER;
            }
            while (ml > 0 && (mb[ml - 1] == '\n' || mb[ml - 1] == '\r' ||
                              mb[ml - 1] == ' ' || mb[ml - 1] == '\t')) {
                mb[--ml] = '\0';
            }
            bool same = (strcmp(mb, txn->txn_id) == 0 && txn->txn_id[0] != '\0');
            free(mb);
            if (!same) {
                fprintf(stderr, "ospkg: rollback snapshot does not belong to txn %s\n",
                        txn->txn_id);
                return OSPKG_ERR_RECOVER;
            }
        }
    }

    char p_pkginfo[OSPKG_MAX_PATH], p_prevlist[OSPKG_MAX_PATH], p_added[OSPKG_MAX_PATH];
    snprintf(p_pkginfo, sizeof(p_pkginfo), "%s/PKGINFO.prev", prev_dir);
    snprintf(p_prevlist, sizeof(p_prevlist), "%s/files.prev.list", prev_dir);
    snprintf(p_added, sizeof(p_added), "%s/added.list", prev_dir);
    if (require_all &&
        (!rollback_file_exists(p_pkginfo) || !rollback_file_exists(p_prevlist) ||
         !rollback_file_exists(p_added))) {
        fprintf(stderr, "ospkg: required rollback metadata missing for %s\n", txn->name);
        return OSPKG_ERR_RECOVER;
    }

    /* Validate PKGINFO.prev parses. */
    char *pbuf = NULL;
    size_t plen = 0;
    if (ospkg_read_file_all(p_pkginfo, OSPKG_INDEX_MAX_LINE + 16, &pbuf, &plen) != 0) {
        fprintf(stderr, "ospkg: cannot read PKGINFO.prev for %s\n", txn->name);
        return OSPKG_ERR_RECOVER;
    }
    while (plen > 0 && (pbuf[plen - 1] == '\n' || pbuf[plen - 1] == '\r')) {
        pbuf[--plen] = '\0';
    }
    if (strcmp(pbuf, "NONE") != 0) {
        ospkg_db_entry_t pe;
        if (ospkg_db_parse_entry_line(pbuf, &pe) != 0) {
            fprintf(stderr, "ospkg: invalid PKGINFO.prev for %s\n", txn->name);
            free(pbuf);
            return OSPKG_ERR_RECOVER;
        }
    }
    free(pbuf);

    /* Validate added list and previous file list parse. */
    ospkg_file_list_t tmp;
    memset(&tmp, 0, sizeof(tmp));
    if (read_path_lines(p_added, &tmp) != 0) {
        fprintf(stderr, "ospkg: invalid added.list for %s\n", txn->name);
        return OSPKG_ERR_RECOVER;
    }
    ospkg_file_list_free(&tmp);
    memset(&tmp, 0, sizeof(tmp));
    if (ospkg_files_list_load(p_prevlist, &tmp) != 0) {
        fprintf(stderr, "ospkg: invalid files.prev.list for %s\n", txn->name);
        return OSPKG_ERR_RECOVER;
    }
    ospkg_file_list_free(&tmp);

    /* Validate installed.db is readable before touching payload. */
    ospkg_db_t db;
    if (ospkg_db_load(ctx, &db) != 0) {
        fprintf(stderr, "ospkg: cannot read installed.db before rollback of %s\n", txn->name);
        return OSPKG_ERR_RECOVER;
    }
    ospkg_db_free(&db);

    /* Verify every recorded backup file matches its recorded digest. */
    if (require_all) {
        char mpath[OSPKG_MAX_PATH];
        snprintf(mpath, sizeof(mpath), "%s/backup.sha256", prev_dir);
        if (!rollback_file_exists(mpath)) {
            fprintf(stderr, "ospkg: backup manifest missing for %s\n", txn->name);
            return OSPKG_ERR_RECOVER;
        }
        ospkg_file_list_t manifest;
        if (ospkg_files_list_load(mpath, &manifest) != 0) {
            fprintf(stderr, "ospkg: invalid backup manifest for %s\n", txn->name);
            return OSPKG_ERR_RECOVER;
        }
        for (size_t i = 0; i < manifest.count; i++) {
            const ospkg_file_entry_t *me = &manifest.entries[i];
            if (!ospkg_validate_abs_path(me->path)) {
                fprintf(stderr, "ospkg: invalid backup path %s\n", me->path);
                ospkg_file_list_free(&manifest);
                return OSPKG_ERR_RECOVER;
            }
            char bf[OSPKG_MAX_PATH];
            if (snprintf(bf, sizeof(bf), "%s/rootfs%s", prev_dir, me->path) >=
                (int)sizeof(bf)) {
                ospkg_file_list_free(&manifest);
                return OSPKG_ERR_RECOVER;
            }
            char sha[OSPKG_MAX_SHA256];
            if (ospkg_sha256_file(bf, sha) != 0 || strcmp(sha, me->sha256) != 0) {
                fprintf(stderr, "ospkg: backup corrupted: %s\n", bf);
                ospkg_file_list_free(&manifest);
                return OSPKG_ERR_RECOVER;
            }
        }
        ospkg_file_list_free(&manifest);
    }

    /* Verify all boot .BAK files before modifying anything. */
    if (is_boot) {
        char bmanifest[OSPKG_MAX_PATH];
        snprintf(bmanifest, sizeof(bmanifest), "%s/boot_bak.sha256", prev_dir);
        if (require_all && !rollback_file_exists(bmanifest)) {
            fprintf(stderr, "ospkg: boot backup manifest missing for %s\n", txn->name);
            return OSPKG_ERR_RECOVER;
        }
        ospkg_file_list_t baks;
        if (ospkg_files_list_load(bmanifest, &baks) != 0) {
            fprintf(stderr, "ospkg: invalid boot backup manifest for %s\n", txn->name);
            return OSPKG_ERR_RECOVER;
        }
        for (size_t i = 0; i < baks.count; i++) {
            char dst[OSPKG_MAX_PATH], bak[OSPKG_MAX_PATH], sha[OSPKG_MAX_SHA256];
            if (ospkg_join_root(ctx, baks.entries[i].path, dst, sizeof(dst)) != 0 ||
                ospkg_boot_alt_path(dst, "BAK", bak, sizeof(bak)) != 0) {
                ospkg_file_list_free(&baks);
                return OSPKG_ERR_RECOVER;
            }
            if (ospkg_sha256_file(bak, sha) != 0 ||
                strcmp(sha, baks.entries[i].sha256) != 0) {
                fprintf(stderr, "ospkg: boot backup corrupted: %s\n", bak);
                ospkg_file_list_free(&baks);
                return OSPKG_ERR_RECOVER;
            }
        }
        ospkg_file_list_free(&baks);
    }
    return OSPKG_OK;
}

static int do_rollback_apply_inner(const ospkg_ctx_t *ctx, ospkg_txn_t *txn)
{
    bool is_boot = (txn->type == OSPKG_TYPE_KERNEL || txn->type == OSPKG_TYPE_BOOT);

    int pvrc = prevalidate_rollback(ctx, txn);
    if (pvrc != OSPKG_OK) {
        return pvrc;
    }

    txn->state = OSPKG_STATE_ROLLBACK_APPLY;
    txn->discard_backup = 1;
    if (ospkg_txn_save(ctx, txn) != 0) {
        return OSPKG_ERR_RECOVER;
    }

    char prev_dir[OSPKG_MAX_PATH];
    if (make_backup_dir(ctx, txn->name, "prev", prev_dir, sizeof(prev_dir)) != 0) {
        return OSPKG_ERR_RECOVER;
    }
    struct stat st_prev;
    if (stat(prev_dir, &st_prev) != 0 || !S_ISDIR(st_prev.st_mode)) {
        fprintf(stderr, "ospkg: no rollback snapshot found for %s\n", txn->name);
        return OSPKG_ERR_RECOVER;
    }

    /* 1. Delete files added in the failed/rolled-back transaction */
    char added_path[OSPKG_MAX_PATH];
    snprintf(added_path, sizeof(added_path), "%s/added.list", prev_dir);
    ospkg_file_list_t added;
    if (read_path_lines(added_path, &added) != 0) {
        return OSPKG_ERR_RECOVER;
    }
    clean_stale_tmp_for_list(ctx, &added, is_boot);
    for (size_t i = 0; i < added.count; i++) {
        char full[OSPKG_MAX_PATH];
        if (ospkg_join_root(ctx, added.entries[i].path, full, sizeof(full)) == 0) {
            if (unlink(full) != 0 && errno != ENOENT) {
                ospkg_file_list_free(&added);
                return OSPKG_ERR_RECOVER;
            }
            if (!is_boot) {
                prune_empty_parent_dirs(ctx, added.entries[i].path);
            }
        }
    }
    ospkg_file_list_free(&added);

    ospkg_maybe_fail("ROLLBACK_MID");

    /* 2. Restore overwritten & removed files non-destructively (copy -> rename) */
    char prev_files_path[OSPKG_MAX_PATH];
    snprintf(prev_files_path, sizeof(prev_files_path), "%s/files.prev.list", prev_dir);
    ospkg_file_list_t prev_files;
    if (ospkg_files_list_load(prev_files_path, &prev_files) != 0) {
        return OSPKG_ERR_RECOVER;
    }
    clean_stale_tmp_for_list(ctx, &prev_files, is_boot);

    if (is_boot) {
        char bak_manifest[OSPKG_MAX_PATH];
        snprintf(bak_manifest, sizeof(bak_manifest), "%s/boot_bak.sha256", prev_dir);
        ospkg_file_list_t baks;
        if (ospkg_files_list_load(bak_manifest, &baks) != 0) {
            ospkg_file_list_free(&prev_files);
            return OSPKG_ERR_RECOVER;
        }
        for (size_t i = 0; i < baks.count; i++) {
            char dst[OSPKG_MAX_PATH], bak[OSPKG_MAX_PATH];
            if (ospkg_join_root(ctx, baks.entries[i].path, dst, sizeof(dst)) != 0 ||
                ospkg_boot_alt_path(dst, "BAK", bak, sizeof(bak)) != 0) {
                ospkg_file_list_free(&baks);
                ospkg_file_list_free(&prev_files);
                return OSPKG_ERR_RECOVER;
            }
            /* Verify .BAK matches boot_bak.sha256 before copying to .NEW */
            char bak_sha[OSPKG_MAX_SHA256];
            if (ospkg_sha256_file(bak, bak_sha) != 0 ||
                strcmp(bak_sha, baks.entries[i].sha256) != 0) {
                fprintf(stderr, "ospkg: boot backup corrupted: %s\n", bak);
                ospkg_file_list_free(&baks);
                ospkg_file_list_free(&prev_files);
                return OSPKG_ERR_RECOVER;
            }
            if (atomic_install_boot_file(bak, dst, baks.entries[i].sha256, 0644) != 0) {
                ospkg_file_list_free(&baks);
                ospkg_file_list_free(&prev_files);
                return OSPKG_ERR_RECOVER;
            }
        }
        ospkg_file_list_free(&baks);
    } else {
        /* If libc, restore /lib/ld.so before /lib/libc.so */
        bool is_libc = (strcmp(txn->name, "libc") == 0);
        for (int pass = 0; pass < (is_libc ? 2 : 1); pass++) {
            for (size_t i = 0; i < prev_files.count; i++) {
                bool is_ld = (strcmp(prev_files.entries[i].path, "/lib/ld.so") == 0);
                if (is_libc && ((pass == 0 && !is_ld) || (pass == 1 && is_ld))) {
                    continue;
                }
                char bak_file[OSPKG_MAX_PATH];
                int n = snprintf(bak_file, sizeof(bak_file), "%s/rootfs%s",
                                 prev_dir, prev_files.entries[i].path);
                if (n < 0 || (size_t)n >= sizeof(bak_file)) {
                    ospkg_file_list_free(&prev_files);
                    return OSPKG_ERR_RECOVER;
                }
                if (prev_files.format == 2 &&
                    prev_files.entries[i].kind == OSPKG_NODE_SYMLINK) {
                    bool required = txn->backup_manifest &&
                        backup_manifest_has_path(prev_dir, prev_files.entries[i].path);
                    if (txn->backup_manifest && !required) continue;
                    char *tbuf = NULL;
                    size_t tlen = 0;
                    if (ospkg_read_file_all(bak_file, OSPKG_MAX_SYMLINK_TARGET,
                                            &tbuf, &tlen) != 0) {
                        if (required) {
                            ospkg_file_list_free(&prev_files);
                            return OSPKG_ERR_RECOVER;
                        }
                        continue;
                    }
                    char dst[OSPKG_MAX_PATH];
                    if (ospkg_join_root(ctx, prev_files.entries[i].path, dst, sizeof(dst)) != 0) {
                        free(tbuf);
                        ospkg_file_list_free(&prev_files);
                        return OSPKG_ERR_RECOVER;
                    }
                    char parent[OSPKG_MAX_PATH];
                    snprintf(parent, sizeof(parent), "%s", dst);
                    char *sl = strrchr(parent, '/');
                    if (sl && sl != parent) {
                        *sl = '\0';
                        (void)ospkg_mkdir_p(parent, 0755);
                    }
                    int src = ospkg_write_symlink_atomic(dst, tbuf);
                    free(tbuf);
                    if (src != 0) {
                        ospkg_file_list_free(&prev_files);
                        return OSPKG_ERR_RECOVER;
                    }
                    continue;
                }
                bool required = txn->backup_manifest &&
                    backup_manifest_has_path(prev_dir, prev_files.entries[i].path);
                if (txn->backup_manifest && !required) continue;
                struct stat bst;
                if (stat(bak_file, &bst) != 0) {
                    if (required) {
                        ospkg_file_list_free(&prev_files);
                        return OSPKG_ERR_RECOVER;
                    }
                    continue; /* wasn't backed up (e.g. unchanged) */
                }
                char dst[OSPKG_MAX_PATH];
                if (ospkg_join_root(ctx, prev_files.entries[i].path, dst, sizeof(dst)) != 0) {
                    ospkg_file_list_free(&prev_files);
                    return OSPKG_ERR_RECOVER;
                }
                mode_t m = (bst.st_mode & 0755u) | 0600u;
                if (atomic_install_ext2_file(bak_file, dst, m) != 0) {
                    ospkg_file_list_free(&prev_files);
                    return OSPKG_ERR_RECOVER;
                }
            }
        }
        if (is_libc) {
            ospkg_sync_all();
        }
    }

    /* 3. Restore files/<name>.list and installed.db from PKGINFO.prev */
    char pkginfo_prev_path[OSPKG_MAX_PATH];
    snprintf(pkginfo_prev_path, sizeof(pkginfo_prev_path), "%s/PKGINFO.prev", prev_dir);
    char *pbuf = NULL;
    size_t plen = 0;
    if (ospkg_read_file_all(pkginfo_prev_path, OSPKG_INDEX_MAX_LINE + 16, &pbuf, &plen) != 0) {
        ospkg_file_list_free(&prev_files);
        return OSPKG_ERR_RECOVER;
    }
    while (plen > 0 && (pbuf[plen - 1] == '\n' || pbuf[plen - 1] == '\r')) {
        pbuf[--plen] = '\0';
    }

    ospkg_db_t db;
    if (ospkg_db_load(ctx, &db) != 0) {
        free(pbuf);
        ospkg_file_list_free(&prev_files);
        return OSPKG_ERR_RECOVER;
    }

    char fl_path[OSPKG_MAX_PATH];
    if (make_files_list_path(ctx, txn->name, fl_path, sizeof(fl_path)) != 0) {
        free(pbuf);
        ospkg_db_free(&db);
        ospkg_file_list_free(&prev_files);
        return OSPKG_ERR_RECOVER;
    }

    if (strcmp(pbuf, "NONE") == 0) {
        (void)ospkg_db_remove(&db, txn->name);
        if (prev_files.count == 0) {
            (void)unlink(fl_path);
        } else {
            char fdir[OSPKG_MAX_PATH];
            if (ospkg_pkg_path(ctx, "files", fdir, sizeof(fdir)) != 0 ||
                ospkg_mkdir_p(fdir, 0755) != 0 ||
                ospkg_files_list_save(fl_path, &prev_files) != 0) {
                free(pbuf);
                ospkg_db_free(&db);
                ospkg_file_list_free(&prev_files);
                return OSPKG_ERR_RECOVER;
            }
        }
    } else {
        ospkg_db_entry_t prev_ent;
        if (ospkg_db_parse_entry_line(pbuf, &prev_ent) != 0 ||
            ospkg_db_upsert(&db, &prev_ent) != 0) {
            free(pbuf);
            ospkg_db_free(&db);
            ospkg_file_list_free(&prev_files);
            return OSPKG_ERR_RECOVER;
        }
        char fdir[OSPKG_MAX_PATH];
        if (ospkg_pkg_path(ctx, "files", fdir, sizeof(fdir)) != 0 ||
            ospkg_mkdir_p(fdir, 0755) != 0 ||
            ospkg_files_list_save(fl_path, &prev_files) != 0) {
            free(pbuf);
            ospkg_db_free(&db);
            ospkg_file_list_free(&prev_files);
            return OSPKG_ERR_RECOVER;
        }
    }
    free(pbuf);
    ospkg_file_list_free(&prev_files);

    (void)pkg_meta_restore(ctx, txn->name, prev_dir);
    if (ospkg_db_save(ctx, &db) != 0) {
        ospkg_db_free(&db);
        return OSPKG_ERR_RECOVER;
    }
    if (ospkg_sync_system_links(ctx, &db) != OSPKG_OK) {
        ospkg_db_free(&db);
        return OSPKG_ERR_RECOVER;
    }
    ospkg_db_free(&db);

    if (is_boot) {
        char stored_bid[64];
        if (ospkg_reboot_pending_read(ctx, stored_bid, sizeof(stored_bid)) == 0 &&
            strcmp(stored_bid, ctx->boot_id) == 0) {
            (void)ospkg_reboot_pending_clear(ctx);
        }
    }

    /* 4. Transition to CLEANUP */
    txn->state = OSPKG_STATE_CLEANUP;
    if (ospkg_txn_save(ctx, txn) != 0) {
        return OSPKG_ERR_RECOVER;
    }
    return do_cleanup(ctx, txn);
}

static int do_rollback_apply(const ospkg_ctx_t *ctx, ospkg_txn_t *txn)
{
    ospkg_progress_stage("rolling back %s", txn->name);
    return do_rollback_apply_inner(ctx, txn);
}

static int do_finish_commit_inner(const ospkg_ctx_t *ctx, ospkg_txn_t *txn)
{
    if (txn->state == OSPKG_STATE_COMMIT) {
        if (txn->post_commit_links) {
            ospkg_db_t db;
            if (ospkg_db_load(ctx, &db) != 0) {
                fprintf(stderr, "ospkg: cannot load installed.db to finish commit\n");
                return OSPKG_ERR_RECOVER;
            }
            int lrc = ospkg_sync_system_links(ctx, &db);
            ospkg_db_free(&db);
            if (lrc != OSPKG_OK) {
                fprintf(stderr, "ospkg: failed to synchronize system state\n");
                return OSPKG_ERR_RECOVER;
            }
        }
        if (txn->reboot_required && !ospkg_is_offline_root(ctx)) {
            if (ospkg_reboot_pending_write(ctx) != 0) {
                fprintf(stderr, "ospkg: failed to record reboot_pending\n");
                return OSPKG_ERR_RECOVER;
            }
        }
        txn->state = OSPKG_STATE_COMMITTED;
        if (ospkg_txn_save(ctx, txn) != 0) {
            return OSPKG_ERR_RECOVER;
        }
    }
    if (txn->state == OSPKG_STATE_COMMITTED) {
        txn->state = OSPKG_STATE_CLEANUP;
        if (ospkg_txn_save(ctx, txn) != 0) {
            return OSPKG_ERR_RECOVER;
        }
    }
    return do_cleanup(ctx, txn);
}

static int do_finish_commit(const ospkg_ctx_t *ctx, ospkg_txn_t *txn)
{
    ospkg_progress_stage("finalizing %s", txn->name);
    return do_finish_commit_inner(ctx, txn);
}

static int retire_pending_drain(const ospkg_ctx_t *ctx);

int ospkg_recover(const ospkg_ctx_t *ctx)
{
    if (!ospkg_has_incomplete_txn(ctx)) {
        return OSPKG_OK;
    }
    if (!ospkg_txn_exists(ctx)) {
        return retire_pending_drain(ctx);
    }
    ospkg_txn_t txn;
    if (ospkg_txn_load(ctx, &txn) != 0) {
        fprintf(stderr, "ospkg: corrupted txn.log\n");
        return OSPKG_ERR_RECOVER;
    }

    fprintf(stderr, "ospkg: recovering incomplete transaction %s (op=%s, pkg=%s, state=%s)\n",
            txn.txn_id, ospkg_op_to_str(txn.op), txn.name, ospkg_state_to_str(txn.state));

    int rc = OSPKG_ERR_RECOVER;
    switch (txn.state) {
    case OSPKG_STATE_DOWNLOAD:
    case OSPKG_STATE_VERIFY:
    case OSPKG_STATE_STAGE:
    case OSPKG_STATE_BACKUP:
        rc = do_abort_cleanup(ctx, &txn);
        break;
    case OSPKG_STATE_COMMIT: {
        bool published = false;
        if (txn.commit_db_changed && txn.commit_db_sha256[0]) {
            char cur[OSPKG_MAX_SHA256];
            if (ospkg_db_file_sha256(ctx, cur) == 0 &&
                strcmp(cur, txn.commit_db_sha256) == 0) {
                published = true;
            }
        }
        if (published) {
            rc = do_finish_commit(ctx, &txn);
        } else {
            rc = do_rollback_apply(ctx, &txn);
        }
        break;
    }
    case OSPKG_STATE_COMMITTED:
    case OSPKG_STATE_CLEANUP:
        rc = do_cleanup(ctx, &txn);
        break;
    case OSPKG_STATE_ROLLBACK_APPLY:
        rc = do_rollback_apply(ctx, &txn);
        break;
    default:
        return OSPKG_ERR_RECOVER;
    }
    if (rc == OSPKG_OK && ospkg_retire_pending_exists(ctx)) {
        rc = retire_pending_drain(ctx);
    }
    return rc;
}

/* ---- Space pre-check ---- */

static int check_free_space(const char *path, uint64_t required_bytes)
{
#ifdef OS01_HOST_TEST
    struct statfs sf;
    if (statfs(path, &sf) != 0) {
        return 0;
    }
    if (sf.f_bsize == 0) return 0;
    uint64_t avail = (uint64_t)sf.f_bavail * (uint64_t)sf.f_bsize;
    if (avail < required_bytes) {
        fprintf(stderr, "ospkg: insufficient space on %s (need %llu, avail %llu)\n",
                path, (unsigned long long)required_bytes, (unsigned long long)avail);
        return -1;
    }
#else
    (void)path;
    (void)required_bytes;
#endif
    return 0;
}

/* ---- v2 helper checks ---- */

/* Return 0 if disk node matches recorded entry (kind and content/target). */
static int disk_node_matches(const char *full, const ospkg_file_entry_t *e,
                             const struct stat *st)
{
    if (!S_ISDIR(st->st_mode)) {
        /* handled below */
    } else {
        return 2;
    }
    if (e->kind == OSPKG_NODE_SYMLINK) {
        if (!S_ISLNK(st->st_mode)) return 2;
        char cur[OSPKG_MAX_SYMLINK_TARGET];
        ssize_t rl = readlink(full, cur, sizeof(cur) - 1);
        if (rl < 0) return 2;
        cur[rl] = '\0';
        return strcmp(cur, e->target) == 0 ? 0 : 2;
    }
    if (!S_ISREG(st->st_mode)) return 2;
    char sha[OSPKG_MAX_SHA256];
    if (ospkg_sha256_file(full, sha) != 0) return 2;
    return strcmp(sha, e->sha256) == 0 ? 0 : 2;
}

static int record_backup_manifest(ospkg_file_list_t *manifest,
                                  const char *bak_dst, const char *abs_path)
{
    if (!manifest) return 0;
    char sha[OSPKG_MAX_SHA256];
    if (ospkg_sha256_file(bak_dst, sha) != 0) return -1;
    return ospkg_file_list_push(manifest, abs_path, sha, 0644, 0);
}

static int write_backup_snapshot_meta(const char *btmp_dir, const char *txn_id,
                                      const ospkg_file_list_t *manifest)
{
    char p[OSPKG_MAX_PATH];
    if (snprintf(p, sizeof(p), "%s/txn_id", btmp_dir) >= (int)sizeof(p)) {
        return -1;
    }
    char line[128];
    int n = snprintf(line, sizeof(line), "%s\n", txn_id);
    if (n <= 0 || (size_t)n >= sizeof(line) ||
        ospkg_write_file_atomic(p, line, (size_t)n, 0644) != 0) {
        return -1;
    }
    if (snprintf(p, sizeof(p), "%s/backup.sha256", btmp_dir) >= (int)sizeof(p)) {
        return -1;
    }
    return ospkg_files_list_save(p, manifest);
}

/* Backup an existing node so rollback can restore it.
 * Symlinks are stored as their target text (as do_rollback_apply expects),
 * regular files as content copies. */
static int backup_node_for_rollback(const char *full,
                                    const ospkg_file_entry_t *old,
                                    const char *btmp_dir,
                                    ospkg_file_list_t *manifest)
{
    struct stat st;
    if (lstat(full, &st) != 0) {
        return (errno == ENOENT) ? 0 : -1;
    }
    if (S_ISDIR(st.st_mode)) return -1;
    char bak_dst[OSPKG_MAX_PATH];
    if (snprintf(bak_dst, sizeof(bak_dst), "%s/rootfs%s", btmp_dir,
                 old->path) >= (int)sizeof(bak_dst)) {
        return -1;
    }
    if (ensure_parent_dir(bak_dst) != 0) return -1;
    if (old->kind == OSPKG_NODE_SYMLINK) {
        const char *tgt = old->target;
        char cur[OSPKG_MAX_SYMLINK_TARGET];
        if (S_ISLNK(st.st_mode)) {
            ssize_t rl = readlink(full, cur, sizeof(cur) - 1);
            if (rl >= 0) {
                cur[rl] = '\0';
                if (strcmp(cur, old->target) != 0 && tgt[0]) {
                    /* Keep recorded target for package rollback determinism. */
                }
            }
        }
        if (ospkg_write_file_atomic(bak_dst, tgt, strlen(tgt), 0600) != 0) {
            return -1;
        }
        return record_backup_manifest(manifest, bak_dst, old->path);
    }
    if (!S_ISREG(st.st_mode)) return -1;
    if (ospkg_copy_file(full, bak_dst, (st.st_mode & 0755u) | 0600u) != 0) {
        return -1;
    }
    return record_backup_manifest(manifest, bak_dst, old->path);
}

static bool is_v2_config_node(const ospkg_file_list_t *fl,
                              const ospkg_file_entry_t *e)
{
    return fl && fl->format == 2 && e->kind == OSPKG_NODE_FILE &&
           strcmp(e->disposition, "config") == 0;
}

/* Lexically resolve a relative symlink target against its absolute link path.
 * Returns 0 on success and writes canonical absolute path. */
static int resolve_symlink_abs(const char *link_path, const char *target,
                               char *out, size_t out_sz)
{
    char combined[OSPKG_MAX_PATH * 2];
    char parent[OSPKG_MAX_PATH];
    if (snprintf(parent, sizeof(parent), "%s", link_path) >= (int)sizeof(parent)) {
        return -1;
    }
    char *sl = strrchr(parent, '/');
    if (sl && sl != parent) *sl = '\0';
    else snprintf(parent, sizeof(parent), "/");
    if (snprintf(combined, sizeof(combined), "%s/%s", parent, target) >=
        (int)sizeof(combined)) {
        return -1;
    }
    char stack[128][OSPKG_MAX_NAME + 8];
    size_t depth = 0;
    const char *p = combined;
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        const char *q = p;
        while (*q && *q != '/') q++;
        size_t l = (size_t)(q - p);
        if (l == 1 && p[0] == '.') {
            /* skip */
        } else if (l == 2 && p[0] == '.' && p[1] == '.') {
            if (depth == 0) return -1;
            depth--;
        } else {
            if (l > OSPKG_MAX_NAME || depth >= 128) return -1;
            memcpy(stack[depth], p, l);
            stack[depth][l] = '\0';
            depth++;
        }
        p = q;
    }
    size_t used = 0;
    out[0] = '\0';
    for (size_t i = 0; i < depth; i++) {
        int w = snprintf(out + used, out_sz - used, "/%s", stack[i]);
        if (w < 0 || (size_t)w >= out_sz - used) return -1;
        used += (size_t)w;
    }
    if (depth == 0) {
        if (out_sz < 2) return -1;
        out[0] = '/';
        out[1] = '\0';
    }
    return 0;
}

static bool path_is_child_of(const char *child, const char *parent)
{
    size_t pl = strlen(parent);
    if (pl == 0) return false;
    if (strncmp(child, parent, pl) != 0) return false;
    if (child[pl] != '/') return false;
    return true;
}

/* ---- Install / Upgrade ---- */

static int apply_package_internal(const ospkg_ctx_t *ctx,
                                  const char *repo_url,
                                  const ospkg_index_entry_t *entry,
                                  ospkg_db_t *db,
                                  ospkg_op_t op,
                                  const char *forced_disposition,
                                  const char *prepared_archive_path,
                                  const char *const *exempt_owners,
                                  size_t exempt_count)
{
    bool is_boot = (entry->type == OSPKG_TYPE_KERNEL || entry->type == OSPKG_TYPE_BOOT);
    bool is_v2_pkg = (entry->format == 2);

    if (is_v2_pkg && db && db->format == 1 && db->count > 0) {
        fprintf(stderr, "ospkg: refusing to mix v2 packages into a v1 database\n");
        return OSPKG_ERR_VERIFY;
    }
    if (!is_v2_pkg && db && db->format == 2) {
        fprintf(stderr, "ospkg: refusing to install legacy v1 package into a v2 database\n");
        return OSPKG_ERR_VERIFY;
    }
#ifdef OSPKG_TEST_LOCAL_REPO
    if (ctx->local_repo_mode && !is_v2_pkg) {
        fprintf(stderr, "ospkg: local repo only accepts v2 packages\n");
        return OSPKG_ERR_VERIFY;
    }
#endif

    /* Platform pre-check before download */
    if (strcmp(entry->platform, "any") != 0) {
        const char *chan_plat = ospkg_channel_platform(ctx);
        if (!ctx->has_platform ||
            (strcmp(entry->platform, ctx->platform) != 0 &&
             strcmp(entry->platform, chan_plat) != 0)) {
            fprintf(stderr, "ospkg: package %s requires platform '%s' (host is '%s')\n",
                    entry->name, entry->platform,
                    ctx->has_platform ? ctx->platform : "<unknown>");
            return OSPKG_ERR_VERIFY;
        }
    }

    /* Reboot-pending guard for kernel/boot */
    if (is_boot && !ctx->force && !ospkg_is_offline_root(ctx)) {
        char stored_bid[64];
        if (ospkg_reboot_pending_read(ctx, stored_bid, sizeof(stored_bid)) == 0 &&
            strcmp(stored_bid, ctx->boot_id) == 0) {
            fprintf(stderr, "ospkg: reboot pending from previous kernel/boot update; "
                            "reboot first or pass --force\n");
            return OSPKG_ERR_IO;
        }
    }

    /* Ensure base directories exist */
    char cache_dir[OSPKG_MAX_PATH], stage_root[OSPKG_MAX_PATH],
         backup_root[OSPKG_MAX_PATH], files_dir[OSPKG_MAX_PATH];
    if (ospkg_pkg_path(ctx, "cache", cache_dir, sizeof(cache_dir)) != 0 ||
        ospkg_pkg_path(ctx, "stage", stage_root, sizeof(stage_root)) != 0 ||
        ospkg_pkg_path(ctx, "backup", backup_root, sizeof(backup_root)) != 0 ||
        ospkg_pkg_path(ctx, "files", files_dir, sizeof(files_dir)) != 0 ||
        ospkg_mkdir_p(cache_dir, 0755) != 0 ||
        ospkg_mkdir_p(stage_root, 0755) != 0 ||
        ospkg_mkdir_p(backup_root, 0755) != 0 ||
        ospkg_mkdir_p(files_dir, 0755) != 0) {
        return OSPKG_ERR_IO;
    }

    /* Pre-check space for download */
    if (check_free_space(cache_dir, entry->size + 65536ULL) != 0) {
        return OSPKG_ERR_IO;
    }

    const ospkg_db_entry_t *prev_db = ospkg_db_find_const(db, entry->name);

    ospkg_txn_t txn;
    memset(&txn, 0, sizeof(txn));
    snprintf(txn.txn_id, sizeof(txn.txn_id), "%llu-%ld",
             (unsigned long long)time(NULL), (long)getpid());
    txn.op = op;
    txn.state = OSPKG_STATE_DOWNLOAD;
    snprintf(txn.name, sizeof(txn.name), "%s", entry->name);
    snprintf(txn.target_version, sizeof(txn.target_version), "%s", entry->version_str);
    snprintf(txn.prev_version, sizeof(txn.prev_version), "%s",
             prev_db ? prev_db->version_str : "-");
    txn.type = entry->type;
    snprintf(txn.pkg_sha256, sizeof(txn.pkg_sha256), "%s", entry->sha256);
    txn.backup_manifest = 1;

    if (ospkg_txn_save(ctx, &txn) != 0) {
        return OSPKG_ERR_IO;
    }

    /* ---- [DOWNLOAD] ---- */
    char url[OSPKG_MAX_URL + OSPKG_MAX_PATH];
    char pkg_path[OSPKG_MAX_PATH];
    int rc = OSPKG_OK;
    if (prepared_archive_path && prepared_archive_path[0]) {
        if (snprintf(pkg_path, sizeof(pkg_path), "%s", prepared_archive_path) >=
            (int)sizeof(pkg_path)) {
            (void)do_abort_cleanup(ctx, &txn);
            return OSPKG_ERR_IO;
        }
        struct stat pst;
        if (stat(pkg_path, &pst) != 0 || !S_ISREG(pst.st_mode)) {
            fprintf(stderr, "ospkg: prepared archive missing for %s\n", entry->name);
            (void)do_abort_cleanup(ctx, &txn);
            return OSPKG_ERR_IO;
        }
#ifdef OSPKG_TEST_LOCAL_REPO
    } else if (ctx->local_repo_mode && ctx->local_repo[0] &&
               is_v2_pkg && !prepared_archive_path) {
        if (snprintf(pkg_path, sizeof(pkg_path), "%s/%s",
                     ctx->local_repo, entry->filename) >= (int)sizeof(pkg_path)) {
            (void)do_abort_cleanup(ctx, &txn);
            return OSPKG_ERR_IO;
        }
        struct stat pst;
        if (stat(pkg_path, &pst) != 0 || !S_ISREG(pst.st_mode)) {
            fprintf(stderr, "ospkg: local repo object missing for %s\n", entry->name);
            (void)do_abort_cleanup(ctx, &txn);
            return OSPKG_ERR_IO;
        }
#endif
    } else {
        if (entry->format == 2) {
            if (snprintf(url, sizeof(url), "%s/%s", repo_url, entry->filename) >=
                (int)sizeof(url)) {
                (void)do_abort_cleanup(ctx, &txn);
                return OSPKG_ERR_IO;
            }
        } else if (snprintf(url, sizeof(url), "%s/%s/%s", repo_url, ctx->arch,
                            entry->filename) >= (int)sizeof(url)) {
            (void)do_abort_cleanup(ctx, &txn);
            return OSPKG_ERR_IO;
        }
        if (make_cache_pkg_path(ctx, entry->name, entry->version_str,
                                pkg_archive_suffix(entry->filename),
                                pkg_path, sizeof(pkg_path)) != 0) {
            (void)do_abort_cleanup(ctx, &txn);
            return OSPKG_ERR_IO;
        }
        ospkg_progress_download_begin("downloading %s", entry->size, entry->name);
        rc = ospkg_fetch_url(url, pkg_path, entry->size);
        if (rc != OSPKG_OK) {
            ospkg_progress_clear();
            fprintf(stderr, "ospkg: download failed for %s (%s)\n", entry->name, url);
            (void)do_abort_cleanup(ctx, &txn);
            return rc;
        }
    }
    ospkg_maybe_fail("DOWNLOAD");

    /* ---- [VERIFY] & [STAGE] ---- */
    txn.state = OSPKG_STATE_VERIFY;
    if (ospkg_txn_save(ctx, &txn) != 0) {
        (void)do_abort_cleanup(ctx, &txn);
        return OSPKG_ERR_IO;
    }
    ospkg_maybe_fail("VERIFY");

    char stage_dir[OSPKG_MAX_PATH];
    if (make_stage_dir(ctx, entry->name, stage_dir, sizeof(stage_dir)) != 0) {
        (void)do_abort_cleanup(ctx, &txn);
        return OSPKG_ERR_IO;
    }

    txn.state = OSPKG_STATE_STAGE;
    if (ospkg_txn_save(ctx, &txn) != 0) {
        (void)do_abort_cleanup(ctx, &txn);
        return OSPKG_ERR_IO;
    }

    ospkg_pkginfo_t info;
    ospkg_file_list_t new_files;
    uint64_t unpacked_bytes = 0;
    ospkg_progress_stage("staging %s", entry->name);
    rc = ospkg_verify_and_stage_pkg(ctx, pkg_path, entry, stage_dir,
                                    &info, &new_files, &unpacked_bytes);
    if (rc != OSPKG_OK) {
        ospkg_progress_clear();
        (void)do_abort_cleanup(ctx, &txn);
        return rc;
    }
    ospkg_progress_stage("checking files for %s", entry->name);
    if (is_v2_pkg) {
        new_files.format = 2;
        snprintf(new_files.owner, sizeof(new_files.owner), "%s", entry->name);
        for (size_t i = 0; i < new_files.count; i++) {
            snprintf(new_files.entries[i].owner, sizeof(new_files.entries[i].owner),
                     "%s", entry->name);
        }
    }

    /* Cross-package file ownership & disk lstat conflict checks */
    rc = ospkg_check_file_conflicts_ex(ctx, entry->name, &new_files, exempt_owners, exempt_count);
    if (rc == OSPKG_OK) {
        rc = ospkg_check_disk_conflicts(ctx, &new_files);
    }
    if (rc != OSPKG_OK) {
        ospkg_progress_clear();
        ospkg_file_list_free(&new_files);
        (void)do_abort_cleanup(ctx, &txn);
        return rc;
    }
    ospkg_maybe_fail("STAGE");

    /* Boot space check: sum(old_size_i + new_size_i + 64 KiB) */
    if (is_boot) {
        char boot_dir[OSPKG_MAX_PATH];
        if (ospkg_join_root(ctx, "/boot", boot_dir, sizeof(boot_dir)) != 0 ||
            ospkg_mkdir_p(boot_dir, 0755) != 0) {
            ospkg_file_list_free(&new_files);
            (void)do_abort_cleanup(ctx, &txn);
            return OSPKG_ERR_IO;
        }
        uint64_t boot_need = 0;
        for (size_t i = 0; i < new_files.count; i++) {
            char dst[OSPKG_MAX_PATH];
            uint64_t old_sz = 0;
            if (ospkg_join_root(ctx, new_files.entries[i].path, dst, sizeof(dst)) == 0) {
                struct stat st;
                if (stat(dst, &st) == 0 && st.st_size > 0) {
                    old_sz = (uint64_t)st.st_size;
                }
            }
            boot_need += old_sz + new_files.entries[i].size + 65536ULL;
        }
        if (check_free_space(boot_dir, boot_need) != 0) {
            ospkg_file_list_free(&new_files);
            (void)do_abort_cleanup(ctx, &txn);
            return OSPKG_ERR_IO;
        }
    }

    /* ---- [BACKUP] (ZERO fork/exec from here onward!) ---- */
    txn.state = OSPKG_STATE_BACKUP;
    if (ospkg_txn_save(ctx, &txn) != 0) {
        ospkg_file_list_free(&new_files);
        (void)do_abort_cleanup(ctx, &txn);
        return OSPKG_ERR_IO;
    }

    char prev_fl_path[OSPKG_MAX_PATH];
    ospkg_file_list_t prev_files;
    memset(&prev_files, 0, sizeof(prev_files));
    if (make_files_list_path(ctx, entry->name, prev_fl_path, sizeof(prev_fl_path)) == 0) {
        (void)ospkg_files_list_load(prev_fl_path, &prev_files);
    }

    ospkg_file_list_t *exempt_lists = NULL;
    if (exempt_owners && exempt_count > 0) {
        exempt_lists = (ospkg_file_list_t *)calloc(exempt_count, sizeof(ospkg_file_list_t));
        if (exempt_lists) {
            for (size_t ei = 0; ei < exempt_count; ei++) {
                char epath[OSPKG_MAX_PATH];
                if (exempt_owners[ei] &&
                    make_files_list_path(ctx, exempt_owners[ei], epath, sizeof(epath)) == 0) {
                    (void)ospkg_files_list_load(epath, &exempt_lists[ei]);
                }
            }
        }
    }

    char btmp_dir[OSPKG_MAX_PATH], bprev_dir[OSPKG_MAX_PATH], bold_dir[OSPKG_MAX_PATH];
    if (make_backup_dir(ctx, entry->name, "prev.tmp", btmp_dir, sizeof(btmp_dir)) != 0 ||
        make_backup_dir(ctx, entry->name, "prev", bprev_dir, sizeof(bprev_dir)) != 0 ||
        make_backup_dir(ctx, entry->name, "prev.old", bold_dir, sizeof(bold_dir)) != 0) {
        ospkg_file_list_free(&prev_files); if (exempt_lists) { for (size_t _ei = 0; _ei < exempt_count; _ei++) ospkg_file_list_free(&exempt_lists[_ei]); free(exempt_lists); exempt_lists = NULL; }
        ospkg_file_list_free(&new_files);
        (void)do_abort_cleanup(ctx, &txn);
        return OSPKG_ERR_IO;
    }

    (void)ospkg_rm_rf(btmp_dir);
    if (ospkg_mkdir_p(btmp_dir, 0755) != 0) {
        ospkg_file_list_free(&prev_files); if (exempt_lists) { for (size_t _ei = 0; _ei < exempt_count; _ei++) ospkg_file_list_free(&exempt_lists[_ei]); free(exempt_lists); exempt_lists = NULL; }
        ospkg_file_list_free(&new_files);
        (void)do_abort_cleanup(ctx, &txn);
        return OSPKG_ERR_IO;
    }

    /* Write PKGINFO.prev and files.prev.list */
    char p_pkgprev[OSPKG_MAX_PATH], p_flprev[OSPKG_MAX_PATH];
    snprintf(p_pkgprev, sizeof(p_pkgprev), "%s/PKGINFO.prev", btmp_dir);
    snprintf(p_flprev, sizeof(p_flprev), "%s/files.prev.list", btmp_dir);
    if (prev_db) {
        char dbline[OSPKG_INDEX_MAX_LINE + 2];
        if (ospkg_db_format_entry(prev_db, dbline, sizeof(dbline) - 1) != 0) {
            ospkg_file_list_free(&prev_files); if (exempt_lists) { for (size_t _ei = 0; _ei < exempt_count; _ei++) ospkg_file_list_free(&exempt_lists[_ei]); free(exempt_lists); exempt_lists = NULL; }
            ospkg_file_list_free(&new_files);
            (void)do_abort_cleanup(ctx, &txn);
            return OSPKG_ERR_IO;
        }
        size_t dl = strlen(dbline);
        dbline[dl++] = '\n';
        if (ospkg_write_file_atomic(p_pkgprev, dbline, dl, 0644) != 0) {
            ospkg_file_list_free(&prev_files); if (exempt_lists) { for (size_t _ei = 0; _ei < exempt_count; _ei++) ospkg_file_list_free(&exempt_lists[_ei]); free(exempt_lists); exempt_lists = NULL; }
            ospkg_file_list_free(&new_files);
            (void)do_abort_cleanup(ctx, &txn);
            return OSPKG_ERR_IO;
        }
    } else {
        if (ospkg_write_file_atomic(p_pkgprev, "NONE\n", 5, 0644) != 0) {
            ospkg_file_list_free(&prev_files); if (exempt_lists) { for (size_t _ei = 0; _ei < exempt_count; _ei++) ospkg_file_list_free(&exempt_lists[_ei]); free(exempt_lists); exempt_lists = NULL; }
            ospkg_file_list_free(&new_files);
            (void)do_abort_cleanup(ctx, &txn);
            return OSPKG_ERR_IO;
        }
    }
    if (ospkg_files_list_save(p_flprev, &prev_files) != 0 ||
        pkg_meta_backup(ctx, entry->name, btmp_dir) != 0) {
        ospkg_file_list_free(&prev_files); if (exempt_lists) { for (size_t _ei = 0; _ei < exempt_count; _ei++) ospkg_file_list_free(&exempt_lists[_ei]); free(exempt_lists); exempt_lists = NULL; }
        ospkg_file_list_free(&new_files);
        (void)do_abort_cleanup(ctx, &txn);
        return OSPKG_ERR_IO;
    }

    /* Compute added.list, removed.list, and back up existing files */
    ospkg_file_list_t added_list, removed_list, boot_baks, backup_manifest;
    memset(&added_list, 0, sizeof(added_list));
    memset(&removed_list, 0, sizeof(removed_list));
    memset(&boot_baks, 0, sizeof(boot_baks));
    memset(&backup_manifest, 0, sizeof(backup_manifest));
    int backup_fail_rc = OSPKG_ERR_IO;
    int commit_fail_rc = OSPKG_ERR_IO;
    char pkg_progress_label[96];
    snprintf(pkg_progress_label, sizeof(pkg_progress_label), "backing up %s", entry->name);

    for (size_t i = 0; i < new_files.count; i++) {
        ospkg_progress_work(pkg_progress_label, i + 1, new_files.count);
        const ospkg_file_entry_t *fe = &new_files.entries[i];
        char dst[OSPKG_MAX_PATH];
        if (ospkg_join_root(ctx, fe->path, dst, sizeof(dst)) != 0) {
            goto backup_fail;
        }
        struct stat st;
        if (lstat(dst, &st) != 0) {
            if (errno == ENOENT) {
                if (ospkg_file_list_push(&added_list, fe->path, NULL, 0644, 0) != 0) {
                    goto backup_fail;
                }
                continue;
            }
            goto backup_fail;
        }
        if (is_v2_pkg) {
            if (S_ISDIR(st.st_mode)) {
                fprintf(stderr, "ospkg: target path is a directory: %s\n", fe->path);
                backup_fail_rc = OSPKG_ERR_VERIFY;
                goto backup_fail;
            }
            const ospkg_file_entry_t *old_fe = NULL;
            bool old_owned = file_list_contains(&prev_files, fe->path, &old_fe);
            if (!old_owned && exempt_lists) {
                for (size_t ei = 0; ei < exempt_count; ei++) {
                    if (file_list_contains(&exempt_lists[ei], fe->path, &old_fe)) {
                        old_owned = true;
                        break;
                    }
                }
            }
            if (!old_owned) {
                char sys_tgt[OSPKG_MAX_SYMLINK_TARGET];
                bool sys_shadow = false;
                if (ospkg_system_link_lookup(ctx, fe->path, sys_tgt, sizeof(sys_tgt)) == 0 &&
                    S_ISLNK(st.st_mode)) {
                    char cur[OSPKG_MAX_SYMLINK_TARGET];
                    ssize_t rl = readlink(dst, cur, sizeof(cur) - 1);
                    if (rl >= 0) {
                        cur[rl] = '\0';
                        if (strcmp(cur, sys_tgt) == 0) sys_shadow = true;
                    }
                }
                if (!sys_shadow) {
                    fprintf(stderr, "ospkg: unregistered file already exists: %s\n", fe->path);
                    backup_fail_rc = OSPKG_ERR_VERIFY;
                    goto backup_fail;
                }
                /* System command link shadow: rollback removes the new node and
                 * restore_system_links recreates the system symlink. */
                if (ospkg_file_list_push(&added_list, fe->path, NULL, 0644, 0) != 0) {
                    goto backup_fail;
                }
                continue;
            }
            if (old_fe->kind != fe->kind) {
                fprintf(stderr, "ospkg: path type change refused: %s\n", fe->path);
                backup_fail_rc = OSPKG_ERR_VERIFY;
                goto backup_fail;
            }
            if (disk_node_matches(dst, old_fe, &st) != 0) {
                bool old_cfg = (old_fe->kind == OSPKG_NODE_FILE &&
                                strcmp(old_fe->disposition, "config") == 0);
                if (!old_cfg) {
                    fprintf(stderr, "ospkg: managed file modified locally: %s\n", fe->path);
                    backup_fail_rc = OSPKG_ERR_VERIFY;
                    goto backup_fail;
                }
            }
            if (is_boot) {
                char bkt[OSPKG_MAX_PATH], bak[OSPKG_MAX_PATH];
                if (ospkg_boot_alt_path(dst, "BKT", bkt, sizeof(bkt)) != 0 ||
                    ospkg_boot_alt_path(dst, "BAK", bak, sizeof(bak)) != 0) {
                    goto backup_fail;
                }
                if (ospkg_copy_file(dst, bkt, 0644) != 0) goto backup_fail;
                ospkg_sync_all();
                if (rename(bkt, bak) != 0) { unlink(bkt); goto backup_fail; }
                ospkg_sync_all();
                char bsha[OSPKG_MAX_SHA256];
                if (ospkg_sha256_file(bak, bsha) != 0 ||
                    ospkg_file_list_push(&boot_baks, fe->path, bsha, 0644, 0) != 0) {
                    goto backup_fail;
                }
            } else if (backup_node_for_rollback(dst, old_fe, btmp_dir, &backup_manifest) != 0) {
                goto backup_fail;
            }
            continue;
        }
        /* v1 legacy behavior: overwrite existing path after backing it up */
        if (is_boot) {
            char bkt[OSPKG_MAX_PATH], bak[OSPKG_MAX_PATH];
            if (ospkg_boot_alt_path(dst, "BKT", bkt, sizeof(bkt)) != 0 ||
                ospkg_boot_alt_path(dst, "BAK", bak, sizeof(bak)) != 0) {
                goto backup_fail;
            }
            if (ospkg_copy_file(dst, bkt, 0644) != 0) {
                goto backup_fail;
            }
            ospkg_sync_all();
            if (rename(bkt, bak) != 0) {
                unlink(bkt);
                goto backup_fail;
            }
            ospkg_sync_all();
            char bsha[OSPKG_MAX_SHA256];
            if (ospkg_sha256_file(bak, bsha) != 0 ||
                ospkg_file_list_push(&boot_baks, fe->path, bsha, 0644, 0) != 0) {
                goto backup_fail;
            }
        } else {
            char bak_dst[OSPKG_MAX_PATH];
            if (snprintf(bak_dst, sizeof(bak_dst), "%s/rootfs%s",
                         btmp_dir, fe->path) >= (int)sizeof(bak_dst)) {
                goto backup_fail;
            }
            if (ensure_parent_dir(bak_dst) != 0 ||
                ospkg_copy_file(dst, bak_dst, (st.st_mode & 0755u) | 0600u) != 0) {
                goto backup_fail;
            }
            if (record_backup_manifest(&backup_manifest, bak_dst, fe->path) != 0) {
                goto backup_fail;
            }
        }
    }

    /* Files present in prev_files but absent in new_files -> removed.list + backup */
    for (size_t i = 0; i < prev_files.count; i++) {
        const ospkg_file_entry_t *old_fe = &prev_files.entries[i];
        if (file_list_contains(&new_files, old_fe->path, NULL)) {
            continue;
        }
        char dst[OSPKG_MAX_PATH];
        if (ospkg_join_root(ctx, old_fe->path, dst, sizeof(dst)) != 0) {
            goto backup_fail;
        }
        struct stat st;
        bool exists = (lstat(dst, &st) == 0);
        if (!exists && errno != ENOENT) {
            goto backup_fail;
        }
        if (is_v2_pkg) {
            if (exists && old_fe->kind == OSPKG_NODE_SYMLINK) {
                bool modified = true;
                if (S_ISLNK(st.st_mode)) {
                    char cur[OSPKG_MAX_SYMLINK_TARGET];
                    ssize_t rl = readlink(dst, cur, sizeof(cur) - 1);
                    if (rl >= 0) {
                        cur[rl] = '\0';
                        modified = (strcmp(cur, old_fe->target) != 0);
                    }
                }
                if (modified && !ctx->force) {
                    fprintf(stderr, "ospkg: managed symlink modified locally: %s\n",
                            old_fe->path);
                    backup_fail_rc = OSPKG_ERR_VERIFY;
                    goto backup_fail;
                }
                if (S_ISDIR(st.st_mode)) {
                    fprintf(stderr, "ospkg: cannot remove directory path: %s\n", old_fe->path);
                    backup_fail_rc = OSPKG_ERR_VERIFY;
                    goto backup_fail;
                }
            } else if (exists) {
                if (!S_ISREG(st.st_mode)) {
                    if (!ctx->force || S_ISDIR(st.st_mode)) {
                        fprintf(stderr, "ospkg: managed file type modified: %s\n",
                                old_fe->path);
                        backup_fail_rc = OSPKG_ERR_VERIFY;
                        goto backup_fail;
                    }
                } else {
                    char disk_sha[OSPKG_MAX_SHA256];
                    if (ospkg_sha256_file(dst, disk_sha) != 0) {
                        backup_fail_rc = OSPKG_ERR_VERIFY;
                        goto backup_fail;
                    }
                    if (strcmp(disk_sha, old_fe->sha256) != 0) {
                        bool old_cfg = (old_fe->kind == OSPKG_NODE_FILE &&
                                        strcmp(old_fe->disposition, "config") == 0);
                        if (old_cfg) {
                            printf("ospkg: locally modified config preserved: %s\n",
                                   old_fe->path);
                            continue;
                        }
                        if (!ctx->force) {
                            fprintf(stderr, "ospkg: managed file modified locally: %s\n",
                                    old_fe->path);
                            backup_fail_rc = OSPKG_ERR_VERIFY;
                            goto backup_fail;
                        }
                    }
                }
            }
            if (ospkg_file_list_push(&removed_list, old_fe->path, NULL, 0644, 0) != 0) {
                goto backup_fail;
            }
            if (exists && backup_node_for_rollback(dst, old_fe, btmp_dir, &backup_manifest) != 0) {
                goto backup_fail;
            }
            continue;
        }
        /* v1 legacy behavior */
        if (ospkg_file_list_push(&removed_list, old_fe->path, NULL, 0644, 0) != 0) {
            goto backup_fail;
        }
        if (!exists) {
            continue;
        }
        if (is_boot) {
            char bkt[OSPKG_MAX_PATH], bak[OSPKG_MAX_PATH];
            if (ospkg_boot_alt_path(dst, "BKT", bkt, sizeof(bkt)) != 0 ||
                ospkg_boot_alt_path(dst, "BAK", bak, sizeof(bak)) != 0) {
                goto backup_fail;
            }
            if (ospkg_copy_file(dst, bkt, 0644) != 0) goto backup_fail;
            ospkg_sync_all();
            if (rename(bkt, bak) != 0) {
                unlink(bkt);
                goto backup_fail;
            }
            ospkg_sync_all();
            char bsha[OSPKG_MAX_SHA256];
            if (ospkg_sha256_file(bak, bsha) != 0 ||
                ospkg_file_list_push(&boot_baks, old_fe->path, bsha, 0644, 0) != 0) {
                goto backup_fail;
            }
        } else {
            char bak_dst[OSPKG_MAX_PATH];
            if (snprintf(bak_dst, sizeof(bak_dst), "%s/rootfs%s",
                         btmp_dir, old_fe->path) >= (int)sizeof(bak_dst)) {
                goto backup_fail;
            }
            if (ensure_parent_dir(bak_dst) != 0 ||
                ospkg_copy_file(dst, bak_dst, (st.st_mode & 0755u) | 0600u) != 0) {
                goto backup_fail;
            }
            if (record_backup_manifest(&backup_manifest, bak_dst, old_fe->path) != 0) {
                goto backup_fail;
            }
        }
    }

    char p_added[OSPKG_MAX_PATH], p_removed[OSPKG_MAX_PATH];
    snprintf(p_added, sizeof(p_added), "%s/added.list", btmp_dir);
    snprintf(p_removed, sizeof(p_removed), "%s/removed.list", btmp_dir);
    if (write_path_lines(p_added, &added_list) != 0 ||
        write_path_lines(p_removed, &removed_list) != 0) {
        goto backup_fail;
    }
    if (is_boot) {
        char p_bbak[OSPKG_MAX_PATH];
        snprintf(p_bbak, sizeof(p_bbak), "%s/boot_bak.sha256", btmp_dir);
        if (ospkg_files_list_save(p_bbak, &boot_baks) != 0) {
            goto backup_fail;
        }
    }
    if (write_backup_snapshot_meta(btmp_dir, txn.txn_id, &backup_manifest) != 0) {
        goto backup_fail;
    }
    (void)ospkg_fsync_dir(btmp_dir);

    ospkg_maybe_fail("BACKUP_PRE_SWAP");

    /* Atomically swap .prev.tmp into .prev (saving old .prev as .prev.old) */
    (void)ospkg_rm_rf(bold_dir);
    struct stat st_prev;
    if (stat(bprev_dir, &st_prev) == 0) {
        if (rename(bprev_dir, bold_dir) != 0) {
            goto backup_fail;
        }
    }
    if (rename(btmp_dir, bprev_dir) != 0) {
        (void)rename(bold_dir, bprev_dir);
        goto backup_fail;
    }
    (void)ospkg_fsync_dir(backup_root);

    ospkg_maybe_fail("BACKUP_POST_SWAP");

    /* ---- [COMMIT] ---- */
    txn.state = OSPKG_STATE_COMMIT;
    if (ospkg_txn_save(ctx, &txn) != 0) {
        goto commit_fail;
    }

    bool is_libc = (strcmp(entry->name, "libc") == 0);
    char commit_label[96];
    snprintf(commit_label, sizeof(commit_label), "installing %s", entry->name);
    size_t commit_total = new_files.count * (is_libc ? 2u : 1u);
    size_t commit_done = 0;
    for (int pass = 0; pass < (is_libc ? 2 : 1); pass++) {
        for (size_t i = 0; i < new_files.count; i++) {
            commit_done++;
            ospkg_progress_work(commit_label, commit_done, commit_total);
            const ospkg_file_entry_t *fe = &new_files.entries[i];
            bool is_ld = (strcmp(fe->path, "/lib/ld.so") == 0);
            if (is_libc && ((pass == 0 && !is_ld) || (pass == 1 && is_ld))) {
                continue;
            }

            char src[OSPKG_MAX_PATH], dst[OSPKG_MAX_PATH];
            if (snprintf(src, sizeof(src), "%s/rootfs%s", stage_dir, fe->path) >= (int)sizeof(src) ||
                ospkg_join_root(ctx, fe->path, dst, sizeof(dst)) != 0) {
                goto commit_fail;
            }

            bool is_cfg = is_v2_pkg
                              ? is_v2_config_node(&new_files, fe)
                              : (entry->type == OSPKG_TYPE_CONFIG);
            if (fe->kind == OSPKG_NODE_SYMLINK) {
                if (is_boot || ensure_parent_dir(dst) != 0 ||
                    ospkg_write_symlink_atomic(dst, fe->target) != 0) {
                    goto commit_fail;
                }
            } else if (is_boot) {
                if (atomic_install_boot_file(src, dst, fe->sha256, fe->mode) != 0) {
                    goto commit_fail;
                }
            } else if (is_cfg && !ctx->force) {
                const ospkg_file_entry_t *old_fe = NULL;
                struct stat st;
                if (file_list_contains(&prev_files, fe->path, &old_fe) &&
                    lstat(dst, &st) == 0 && S_ISREG(st.st_mode)) {
                    const char *base_sha = old_fe->sha256;
                    if (is_v2_pkg && old_fe->config_baseline[0] &&
                        strcmp(old_fe->config_baseline, "-") != 0) {
                        base_sha = old_fe->config_baseline;
                    }
                    char disk_sha[OSPKG_MAX_SHA256];
                    if (ospkg_sha256_file(dst, disk_sha) == 0 &&
                        strcmp(disk_sha, base_sha) != 0) {
                        /* User modified config locally: write .ospkg.new */
                        char hint[OSPKG_MAX_PATH];
                        if (snprintf(hint, sizeof(hint), "%s.ospkg.new", dst) >= (int)sizeof(hint)) {
                            goto commit_fail;
                        }
                        struct stat hst;
                        if (lstat(hint, &hst) == 0) {
                            fprintf(stderr, "ospkg: candidate config already exists: %s\n", hint);
                            commit_fail_rc = OSPKG_ERR_VERIFY;
                            goto commit_fail;
                        }
                        if (errno != ENOENT) goto commit_fail;
                        if (atomic_install_ext2_file(src, hint, fe->mode) != 0) {
                            goto commit_fail;
                        }
                        ospkg_progress_clear();
                        printf("ospkg: %s modified locally; new config saved as %s.ospkg.new\n",
                               fe->path, fe->path);
                        continue;
                    }
                }
                if (atomic_install_ext2_file(src, dst, fe->mode) != 0) {
                    goto commit_fail;
                }
            } else {
                if (atomic_install_ext2_file(src, dst, fe->mode) != 0) {
                    goto commit_fail;
                }
            }

            if (i == 0) {
                ospkg_maybe_fail("COMMIT_MID");
            }
        }
    }

    if (is_libc) {
        ospkg_sync_all();
    }

    /* Unlink removed orphan files and prune empty private dirs */
    for (size_t i = 0; i < removed_list.count; i++) {
        char dst[OSPKG_MAX_PATH];
        if (ospkg_join_root(ctx, removed_list.entries[i].path, dst, sizeof(dst)) == 0) {
            (void)unlink(dst);
            if (!is_boot) {
                prune_empty_parent_dirs(ctx, removed_list.entries[i].path);
            }
        }
    }

    /* Update files/<name>.list, meta/<name>.applets, and installed.db */
    if (ospkg_files_list_save(prev_fl_path, &new_files) != 0) {
        goto commit_fail;
    }
    if (is_v2_pkg && pkg_meta_write(ctx, entry->name, &info, &new_files) != 0) {
        goto commit_fail;
    }

    ospkg_db_entry_t new_db_ent;
    memset(&new_db_ent, 0, sizeof(new_db_ent));
    snprintf(new_db_ent.name, sizeof(new_db_ent.name), "%s", entry->name);
    snprintf(new_db_ent.version_str, sizeof(new_db_ent.version_str), "%s", entry->version_str);
    new_db_ent.version = entry->version;
    snprintf(new_db_ent.arch, sizeof(new_db_ent.arch), "%s", entry->arch);
    new_db_ent.type = entry->type;
    snprintf(new_db_ent.sha256, sizeof(new_db_ent.sha256), "%s", entry->sha256);
    new_db_ent.install_epoch = (uint64_t)time(NULL);
    snprintf(new_db_ent.deps_raw, sizeof(new_db_ent.deps_raw), "%s", entry->deps_raw);
    new_db_ent.dep_count = entry->dep_count;
    memcpy(new_db_ent.deps, entry->deps, entry->dep_count * sizeof(ospkg_dep_t));

    if (is_v2_pkg) {
        new_db_ent.format = 2;
        new_db_ent.revision = entry->revision;
        snprintf(new_db_ent.domain, sizeof(new_db_ent.domain), "%s", entry->domain);
        snprintf(new_db_ent.platform, sizeof(new_db_ent.platform), "%s", entry->platform);
        snprintf(new_db_ent.abi, sizeof(new_db_ent.abi), "%s", entry->abi);
        if (forced_disposition && forced_disposition[0]) {
            snprintf(new_db_ent.disposition, sizeof(new_db_ent.disposition),
                     "%s", forced_disposition);
        } else if (info.protected_flag) {
            snprintf(new_db_ent.disposition, sizeof(new_db_ent.disposition), "protected");
        } else if (prev_db && prev_db->disposition[0] &&
                   strcmp(prev_db->disposition, "protected") != 0) {
            snprintf(new_db_ent.disposition, sizeof(new_db_ent.disposition),
                     "%s", prev_db->disposition);
        } else {
            snprintf(new_db_ent.disposition, sizeof(new_db_ent.disposition), "explicit");
        }
        snprintf(new_db_ent.conflicts_raw, sizeof(new_db_ent.conflicts_raw),
                 "%s", entry->conflicts_raw[0] ? entry->conflicts_raw : "-");
        new_db_ent.conflict_count = entry->conflict_count;
        memcpy(new_db_ent.conflicts, entry->conflicts,
               entry->conflict_count * sizeof(ospkg_dep_t));
        snprintf(new_db_ent.manifest_sha256, sizeof(new_db_ent.manifest_sha256),
                 "%s", entry->manifest_sha256);
        if (db->format != 2) db->format = 2;
        if (ctx->target[0]) snprintf(db->target, sizeof(db->target), "%s", ctx->target);
        if (ctx->arch[0]) snprintf(db->arch, sizeof(db->arch), "%s", ctx->arch);
        if (ctx->platform[0]) {
            snprintf(db->platform, sizeof(db->platform), "%s", ctx->platform);
        } else if (!db->platform[0]) {
            snprintf(db->platform, sizeof(db->platform), "%s", entry->platform);
        }
        if (ctx->abi[0]) snprintf(db->abi, sizeof(db->abi), "%s", ctx->abi);
        if (ctx->snapshot[0]) {
            snprintf(db->snapshot, sizeof(db->snapshot), "%s", ctx->snapshot);
        } else if (!db->snapshot[0]) {
            snprintf(db->snapshot, sizeof(db->snapshot), "-");
        }
    }

    if (ospkg_db_upsert(db, &new_db_ent) != 0) {
        goto commit_fail;
    }
    if (ospkg_db_content_sha256(ctx, db, txn.commit_db_sha256) != 0) {
        goto commit_fail;
    }
    txn.commit_db_changed = 1;
    txn.post_commit_links = (is_v2_pkg || db->format == 2) ? 1 : 0;
    txn.reboot_required = (is_boot || info.reboot_required) ? 1 : 0;
    if (ospkg_txn_save(ctx, &txn) != 0) {
        goto commit_fail;
    }
    if (ospkg_db_save(ctx, db) != 0) {
        goto commit_fail;
    }
    ospkg_maybe_fail("DB_PUBLISHED");

    ospkg_file_list_free(&added_list);
    ospkg_file_list_free(&removed_list);
    ospkg_file_list_free(&boot_baks);
    ospkg_file_list_free(&backup_manifest);
    ospkg_file_list_free(&prev_files); if (exempt_lists) { for (size_t _ei = 0; _ei < exempt_count; _ei++) ospkg_file_list_free(&exempt_lists[_ei]); free(exempt_lists); exempt_lists = NULL; }
    ospkg_file_list_free(&new_files);

    return do_finish_commit(ctx, &txn);

backup_fail:
    ospkg_progress_clear();
    ospkg_file_list_free(&added_list);
    ospkg_file_list_free(&removed_list);
    ospkg_file_list_free(&boot_baks);
    ospkg_file_list_free(&backup_manifest);
    ospkg_file_list_free(&prev_files); if (exempt_lists) { for (size_t _ei = 0; _ei < exempt_count; _ei++) ospkg_file_list_free(&exempt_lists[_ei]); free(exempt_lists); exempt_lists = NULL; }
    ospkg_file_list_free(&new_files);
    (void)do_abort_cleanup(ctx, &txn);
    return backup_fail_rc;

commit_fail:
    ospkg_progress_clear();
    ospkg_file_list_free(&added_list);
    ospkg_file_list_free(&removed_list);
    ospkg_file_list_free(&boot_baks);
    ospkg_file_list_free(&backup_manifest);
    ospkg_file_list_free(&prev_files); if (exempt_lists) { for (size_t _ei = 0; _ei < exempt_count; _ei++) ospkg_file_list_free(&exempt_lists[_ei]); free(exempt_lists); exempt_lists = NULL; }
    ospkg_file_list_free(&new_files);
    fprintf(stderr, "ospkg: commit failed for %s; rolling back\n", entry->name);
    int rrc = do_rollback_apply(ctx, &txn);
    return (rrc == OSPKG_OK) ? commit_fail_rc : OSPKG_ERR_RECOVER;
}

int ospkg_apply_package(const ospkg_ctx_t *ctx,
                        const char *repo_url,
                        const ospkg_index_entry_t *entry,
                        ospkg_db_t *db,
                        ospkg_op_t op)
{
    if (entry->format == 2 || (db && db->format == 2)) {
        const ospkg_index_entry_t *plan[1] = { entry };
        const char *roots[1] = { entry->name };
        return ospkg_apply_plan(ctx, repo_url, plan, 1, roots, 1, db);
    }
    return apply_package_internal(ctx, repo_url, entry, db, op, NULL, NULL, NULL, 0);
}

/* ---- Remove (legacy v1) ---- */

static int apply_remove_legacy(const ospkg_ctx_t *ctx, const char *name, ospkg_db_t *db)
{
    const ospkg_db_entry_t *ent = ospkg_db_find_const(db, name);
    if (!ent) {
        fprintf(stderr, "ospkg: package '%s' is not installed\n", name);
        return OSPKG_ERR_IO;
    }

    if (!ctx->force) {
        if (strcmp(name, "libc") == 0 ||
            ent->type == OSPKG_TYPE_KERNEL ||
            ent->type == OSPKG_TYPE_BOOT) {
            fprintf(stderr, "ospkg: refusing to remove protected package '%s' without --force\n", name);
            return OSPKG_ERR_IO;
        }
        /* Reverse dependency check */
        for (size_t i = 0; i < db->count; i++) {
            if (strcmp(db->entries[i].name, name) == 0) continue;
            for (size_t d = 0; d < db->entries[i].dep_count; d++) {
                if (strcmp(db->entries[i].deps[d].name, name) == 0) {
                    fprintf(stderr, "ospkg: cannot remove '%s': required by '%s'\n",
                            name, db->entries[i].name);
                    return OSPKG_ERR_IO;
                }
            }
        }
    }

    bool is_boot = (ent->type == OSPKG_TYPE_KERNEL || ent->type == OSPKG_TYPE_BOOT);

    ospkg_txn_t txn;
    memset(&txn, 0, sizeof(txn));
    snprintf(txn.txn_id, sizeof(txn.txn_id), "%llu-%ld",
             (unsigned long long)time(NULL), (long)getpid());
    txn.op = OSPKG_OP_REMOVE;
    txn.state = OSPKG_STATE_BACKUP;
    snprintf(txn.name, sizeof(txn.name), "%s", name);
    snprintf(txn.target_version, sizeof(txn.target_version), "-");
    snprintf(txn.prev_version, sizeof(txn.prev_version), "%s", ent->version_str);
    txn.type = ent->type;
    snprintf(txn.pkg_sha256, sizeof(txn.pkg_sha256), "%s", ent->sha256);
    txn.backup_manifest = 1;

    if (ospkg_txn_save(ctx, &txn) != 0) {
        return OSPKG_ERR_IO;
    }

    char fl_path[OSPKG_MAX_PATH];
    ospkg_file_list_t fl, backup_manifest;
    memset(&fl, 0, sizeof(fl));
    memset(&backup_manifest, 0, sizeof(backup_manifest));
    if (make_files_list_path(ctx, name, fl_path, sizeof(fl_path)) != 0 ||
        ospkg_files_list_load(fl_path, &fl) != 0) {
        (void)do_abort_cleanup(ctx, &txn);
        return OSPKG_ERR_IO;
    }

    char btmp_dir[OSPKG_MAX_PATH], bprev_dir[OSPKG_MAX_PATH], bold_dir[OSPKG_MAX_PATH];
    if (make_backup_dir(ctx, name, "prev.tmp", btmp_dir, sizeof(btmp_dir)) != 0 ||
        make_backup_dir(ctx, name, "prev", bprev_dir, sizeof(bprev_dir)) != 0 ||
        make_backup_dir(ctx, name, "prev.old", bold_dir, sizeof(bold_dir)) != 0) {
        ospkg_file_list_free(&fl);
        ospkg_file_list_free(&backup_manifest);
        (void)do_abort_cleanup(ctx, &txn);
        return OSPKG_ERR_IO;
    }

    (void)ospkg_rm_rf(btmp_dir);
    if (ospkg_mkdir_p(btmp_dir, 0755) != 0) {
        ospkg_file_list_free(&fl);
        ospkg_file_list_free(&backup_manifest);
        (void)do_abort_cleanup(ctx, &txn);
        return OSPKG_ERR_IO;
    }

    char p_pkgprev[OSPKG_MAX_PATH], p_flprev[OSPKG_MAX_PATH], p_added[OSPKG_MAX_PATH];
    snprintf(p_pkgprev, sizeof(p_pkgprev), "%s/PKGINFO.prev", btmp_dir);
    snprintf(p_flprev, sizeof(p_flprev), "%s/files.prev.list", btmp_dir);
    snprintf(p_added, sizeof(p_added), "%s/added.list", btmp_dir);

    char dbline[OSPKG_INDEX_MAX_LINE + 2];
    ospkg_db_format_entry(ent, dbline, sizeof(dbline) - 1);
    size_t dl = strlen(dbline);
    dbline[dl++] = '\n';

    if (ospkg_write_file_atomic(p_pkgprev, dbline, dl, 0644) != 0 ||
        ospkg_files_list_save(p_flprev, &fl) != 0 ||
        ospkg_write_file_atomic(p_added, "", 0, 0644) != 0) {
        ospkg_file_list_free(&fl);
        ospkg_file_list_free(&backup_manifest);
        (void)do_abort_cleanup(ctx, &txn);
        return OSPKG_ERR_IO;
    }

    for (size_t i = 0; i < fl.count; i++) {
        char dst[OSPKG_MAX_PATH];
        if (ospkg_join_root(ctx, fl.entries[i].path, dst, sizeof(dst)) != 0) continue;
        struct stat st;
        if (lstat(dst, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        if (!is_boot) {
            char bak_dst[OSPKG_MAX_PATH];
            if (snprintf(bak_dst, sizeof(bak_dst), "%s/rootfs%s",
                         btmp_dir, fl.entries[i].path) >= (int)sizeof(bak_dst) ||
                ensure_parent_dir(bak_dst) != 0 ||
                ospkg_copy_file(dst, bak_dst, (st.st_mode & 0755u) | 0600u) != 0 ||
                record_backup_manifest(&backup_manifest, bak_dst,
                                       fl.entries[i].path) != 0) {
                ospkg_file_list_free(&fl);
                ospkg_file_list_free(&backup_manifest);
                (void)do_abort_cleanup(ctx, &txn);
                return OSPKG_ERR_IO;
            }
        }
    }
    if (write_backup_snapshot_meta(btmp_dir, txn.txn_id, &backup_manifest) != 0) {
        ospkg_file_list_free(&fl);
        ospkg_file_list_free(&backup_manifest);
        (void)do_abort_cleanup(ctx, &txn);
        return OSPKG_ERR_IO;
    }
    ospkg_file_list_free(&backup_manifest);
    (void)ospkg_fsync_dir(btmp_dir);

    (void)ospkg_rm_rf(bold_dir);
    struct stat st_prev;
    if (stat(bprev_dir, &st_prev) == 0) {
        if (rename(bprev_dir, bold_dir) != 0) {
            ospkg_file_list_free(&fl);
            (void)do_abort_cleanup(ctx, &txn);
            return OSPKG_ERR_IO;
        }
    }
    if (rename(btmp_dir, bprev_dir) != 0) {
        (void)rename(bold_dir, bprev_dir);
        ospkg_file_list_free(&fl);
        (void)do_abort_cleanup(ctx, &txn);
        return OSPKG_ERR_IO;
    }

    /* ---- [COMMIT] ---- */
    txn.state = OSPKG_STATE_COMMIT;
    if (ospkg_txn_save(ctx, &txn) != 0) {
        ospkg_file_list_free(&fl);
        return do_rollback_apply(ctx, &txn);
    }

    for (size_t i = 0; i < fl.count; i++) {
        char dst[OSPKG_MAX_PATH];
        if (ospkg_join_root(ctx, fl.entries[i].path, dst, sizeof(dst)) == 0) {
            (void)unlink(dst);
            if (!is_boot) {
                prune_empty_parent_dirs(ctx, fl.entries[i].path);
            }
        }
    }
    ospkg_file_list_free(&fl);

    (void)unlink(fl_path);
    (void)ospkg_db_remove(db, name);
    if (ospkg_db_content_sha256(ctx, db, txn.commit_db_sha256) != 0) {
        return do_rollback_apply(ctx, &txn);
    }
    txn.commit_db_changed = 1;
    txn.post_commit_links = 0;
    txn.reboot_required = 0;
    if (ospkg_txn_save(ctx, &txn) != 0) {
        return do_rollback_apply(ctx, &txn);
    }
    if (ospkg_db_save(ctx, db) != 0) {
        return do_rollback_apply(ctx, &txn);
    }
    ospkg_maybe_fail("DB_PUBLISHED");
    return do_finish_commit(ctx, &txn);
}

/* ---- Rollback ---- */

int ospkg_apply_rollback(const ospkg_ctx_t *ctx, const char *name, ospkg_db_t *db)
{
    const ospkg_db_entry_t *ent = ospkg_db_find_const(db, name);
    char prev_dir[OSPKG_MAX_PATH];
    if (make_backup_dir(ctx, name, "prev", prev_dir, sizeof(prev_dir)) != 0) {
        return OSPKG_ERR_IO;
    }
    struct stat st;
    if (stat(prev_dir, &st) != 0 || !S_ISDIR(st.st_mode)) {
        fprintf(stderr, "ospkg: no rollback snapshot available for '%s'\n", name);
        return OSPKG_ERR_IO;
    }

    /* OSPKG-7: essential (disposition=protected) packages allow rollback to a
     * previous installed version, but refuse rollback to NONE (initial install),
     * which would uninstall the essential package. */
    if (ent && ent->format == 2 &&
        strcmp(ent->disposition, "protected") == 0) {
        char p_pkgprev[OSPKG_MAX_PATH];
        snprintf(p_pkgprev, sizeof(p_pkgprev), "%s/PKGINFO.prev", prev_dir);
        char *pbuf = NULL;
        size_t plen = 0;
        if (ospkg_read_file_all(p_pkgprev, OSPKG_INDEX_MAX_LINE + 16, &pbuf, &plen) == 0) {
            while (plen > 0 && (pbuf[plen - 1] == '\n' || pbuf[plen - 1] == '\r')) {
                pbuf[--plen] = '\0';
            }
            bool would_remove = (strcmp(pbuf, "NONE") == 0);
            free(pbuf);
            if (would_remove) {
                fprintf(stderr,
                        "ospkg: refusing rollback that would remove protected package '%s'\n",
                        name);
                return OSPKG_ERR_IO;
            }
        }
    }

    ospkg_txn_t txn;
    memset(&txn, 0, sizeof(txn));
    snprintf(txn.txn_id, sizeof(txn.txn_id), "%llu-%ld",
             (unsigned long long)time(NULL), (long)getpid());
    txn.op = OSPKG_OP_ROLLBACK;
    txn.state = OSPKG_STATE_ROLLBACK_APPLY;
    snprintf(txn.name, sizeof(txn.name), "%s", name);
    snprintf(txn.target_version, sizeof(txn.target_version), "-");
    snprintf(txn.prev_version, sizeof(txn.prev_version), "%s",
             ent ? ent->version_str : "-");
    txn.type = ent ? ent->type : OSPKG_TYPE_USER;
    snprintf(txn.pkg_sha256, sizeof(txn.pkg_sha256), "%s",
             ent ? ent->sha256 : "-");
    {
        char mb[OSPKG_MAX_PATH];
        struct stat mst;
        if (snprintf(mb, sizeof(mb), "%s/backup.sha256", prev_dir) <
                (int)sizeof(mb) &&
            stat(mb, &mst) == 0 && S_ISREG(mst.st_mode)) {
            txn.backup_manifest = 1;
        }
    }

    /* If package was removed or type unknown, infer type from PKGINFO.prev */
    if (!ent) {
        char p_pkgprev[OSPKG_MAX_PATH];
        snprintf(p_pkgprev, sizeof(p_pkgprev), "%s/PKGINFO.prev", prev_dir);
        char *pbuf = NULL;
        size_t plen = 0;
        if (ospkg_read_file_all(p_pkgprev, OSPKG_INDEX_MAX_LINE + 16, &pbuf, &plen) == 0) {
            while (plen > 0 && (pbuf[plen - 1] == '\n' || pbuf[plen - 1] == '\r')) {
                pbuf[--plen] = '\0';
            }
            ospkg_db_entry_t pe;
            if (ospkg_db_parse_entry_line(pbuf, &pe) == 0) {
                txn.type = pe.type;
            }
            free(pbuf);
        }
    }

    int rc = do_rollback_apply(ctx, &txn);
    if (rc == OSPKG_OK &&
        (strcmp(name, "init") == 0 || strcmp(name, "libc") == 0 ||
         txn.type == OSPKG_TYPE_KERNEL || txn.type == OSPKG_TYPE_BOOT)) {
        ospkg_progress_clear();
        printf("ospkg: reboot recommended to activate rolled-back package '%s'\n",
               name);
    }
    return rc;
}


/* ---- v2 batched preflight and plan execution ---- */

typedef struct {
    char path[OSPKG_MAX_PATH];
    char owner[OSPKG_MAX_NAME];
    ospkg_node_kind_t kind;
    char target[OSPKG_MAX_SYMLINK_TARGET];
    char disposition[OSPKG_MAX_DISPOSITION];
    bool planned;
    bool system_link;
} pf_node_t;

static int pf_push_node(pf_node_t **nodes, size_t *count, size_t *cap,
                        const ospkg_file_entry_t *e, const char *owner,
                        bool planned, bool system_link)
{
    if (*count == *cap) {
        size_t ncap = *cap ? *cap * 2 : 64;
        pf_node_t *nn = (pf_node_t *)realloc(*nodes, ncap * sizeof(pf_node_t));
        if (!nn) return -1;
        *nodes = nn;
        *cap = ncap;
    }
    pf_node_t *n = &(*nodes)[(*count)++];
    memset(n, 0, sizeof(*n));
    snprintf(n->path, sizeof(n->path), "%s", e->path);
    snprintf(n->owner, sizeof(n->owner), "%s", owner);
    n->kind = e->kind;
    snprintf(n->target, sizeof(n->target), "%s", e->target);
    snprintf(n->disposition, sizeof(n->disposition), "%s",
             e->disposition[0] ? e->disposition : "managed");
    n->planned = planned;
    n->system_link = system_link;
    return 0;
}

static const pf_node_t *pf_find_node(const pf_node_t *nodes, size_t count,
                                     const char *path)
{
    for (size_t i = 0; i < count; i++) {
        if (strcmp(nodes[i].path, path) == 0) return &nodes[i];
    }
    return NULL;
}

typedef struct {
    const char *name;
    const char *version_str;
    const ospkg_dep_t *deps;
    size_t dep_count;
    const ospkg_dep_t *conflicts;
    size_t conflict_count;
    bool planned;
} pf_pkg_t;

static int pf_find_pkg(const pf_pkg_t *pkgs, size_t count, const char *name)
{
    for (size_t i = 0; i < count; i++) {
        if (strcmp(pkgs[i].name, name) == 0) return (int)i;
    }
    return -1;
}

static bool name_in_list(const char *const *names, size_t count, const char *name)
{
    for (size_t i = 0; i < count; i++) {
        if (names && names[i] && strcmp(names[i], name) == 0) return true;
    }
    return false;
}

static bool plan_contains_name(const ospkg_index_entry_t *const *plan,
                               size_t plan_count, const char *name)
{
    for (size_t i = 0; i < plan_count; i++) {
        if (strcmp(plan[i]->name, name) == 0) return true;
    }
    return false;
}

static int pf_check_identity(const ospkg_index_entry_t *e,
                             const ospkg_pkginfo_t *info)
{
    if (!e || !info) return -1;
    if (e->format == 2) {
        if (info->pkg_format != 2) return -1;
        if (strcmp(info->name, e->name) != 0 ||
            strcmp(info->version_str, e->version_str) != 0 ||
            info->revision != e->revision ||
            strcmp(info->domain, e->domain) != 0 ||
            strcmp(info->arch, e->arch) != 0 ||
            strcmp(info->platform, e->platform) != 0 ||
            strcmp(info->abi, e->abi) != 0 ||
            info->type != e->type ||
            strcmp(info->deps_raw, e->deps_raw) != 0 ||
            strcmp(info->conflicts_raw, e->conflicts_raw) != 0 ||
            strcmp(info->manifest_sha256, e->manifest_sha256) != 0) {
            return -1;
        }
    } else {
        if (info->pkg_format != 1) return -1;
        if (strcmp(info->name, e->name) != 0 ||
            strcmp(info->version_str, e->version_str) != 0 ||
            strcmp(info->arch, e->arch) != 0 ||
            strcmp(info->platform, e->platform) != 0 ||
            info->type != e->type ||
            strcmp(info->deps_raw, e->deps_raw) != 0) {
            return -1;
        }
    }
    return 0;
}

static bool v2_reboot_pending_active(const ospkg_ctx_t *ctx)
{
    char stored_bid[64];
    if (ospkg_reboot_pending_read(ctx, stored_bid, sizeof(stored_bid)) != 0) {
        return false;
    }
    return strcmp(stored_bid, ctx->boot_id) == 0;
}

static bool str_in_list(const char *const *list, size_t count, const char *name)
{
    if (!list || !name) return false;
    for (size_t i = 0; i < count; i++) {
        if (list[i] && strcmp(list[i], name) == 0) return true;
    }
    return false;
}

static int ospkg_preflight_plan_ex(const ospkg_ctx_t *ctx, ospkg_db_t *db,
                                   const ospkg_index_entry_t *const *plan,
                                   size_t plan_count,
                                   const char *const *root_names, size_t root_count,
                                   const ospkg_pkginfo_t *infos,
                                   const ospkg_file_list_t *file_lists,
                                   const char *const *retired_pkgs,
                                   size_t retired_count)
{
    if (plan_count > 0 && (!plan || !infos || !file_lists)) {
        return OSPKG_ERR_VERIFY;
    }
    if (ospkg_has_incomplete_txn(ctx)) {
        fprintf(stderr, "ospkg: incomplete transaction pending; run 'ospkg recover' first\n");
        return OSPKG_ERR_RECOVER;
    }

    bool has_v2 = false;
    bool has_v1 = false;
    for (size_t i = 0; i < plan_count; i++) {
        if (!plan[i]) return OSPKG_ERR_VERIFY;
        if (plan[i]->format == 2) has_v2 = true;
        else has_v1 = true;
    }
    if (has_v2 && has_v1) {
        fprintf(stderr, "ospkg: refusing mixed v1/v2 packages in one transaction\n");
        return OSPKG_ERR_VERIFY;
    }
    if (has_v2 && db && db->format == 1 && db->count > 0) {
        fprintf(stderr, "ospkg: refusing to mix v2 packages into a v1 database\n");
        return OSPKG_ERR_VERIFY;
    }
    if (has_v1 && db && db->format == 2 && db->count > 0) {
        fprintf(stderr, "ospkg: refusing to mix legacy packages into a v2 database\n");
        return OSPKG_ERR_VERIFY;
    }


    if (has_v2 && !ctx->dry_run && v2_reboot_pending_active(ctx)) {
        fprintf(stderr, "ospkg: reboot pending; refusing v2 write transaction\n");
        return OSPKG_ERR_IO;
    }
    if (has_v2) {
        size_t boot_count = 0;
        for (size_t i = 0; i < plan_count; i++) {
            if (plan[i]->type == OSPKG_TYPE_KERNEL ||
                plan[i]->type == OSPKG_TYPE_BOOT) {
                boot_count++;
            }
        }
        if (boot_count > 0 && plan_count != 1) {
            fprintf(stderr, "ospkg: kernel/boot package must be updated alone\n");
            return OSPKG_ERR_VERIFY;
        }
    }

    /* Validate plan names, roots and metadata identity. */
    for (size_t i = 0; i < plan_count; i++) {
        for (size_t j = i + 1; j < plan_count; j++) {
            if (strcmp(plan[i]->name, plan[j]->name) == 0) {
                fprintf(stderr, "ospkg: duplicate package in plan: %s\n", plan[i]->name);
                return OSPKG_ERR_VERIFY;
            }
        }
        if (pf_check_identity(plan[i], &infos[i]) != 0) {
            fprintf(stderr, "ospkg: PKGINFO/INDEX identity mismatch for %s\n",
                    plan[i]->name);
            return OSPKG_ERR_VERIFY;
        }
        if (plan[i]->format == 2 && strcmp(plan[i]->domain, "runtime") != 0) {
            fprintf(stderr, "ospkg: package %s domain '%s' is not runtime\n",
                    plan[i]->name, plan[i]->domain);
            return OSPKG_ERR_VERIFY;
        }
        if (plan[i]->format == 2) {
            if (strcmp(plan[i]->domain, "runtime") != 0) {
                fprintf(stderr, "ospkg: package %s domain '%s' is not runtime\n",
                        plan[i]->name, plan[i]->domain);
                return OSPKG_ERR_VERIFY;
            }
            if (strcmp(plan[i]->arch, ctx->arch) != 0) {
                fprintf(stderr, "ospkg: package %s arch '%s' does not match '%s'\n",
                        plan[i]->name, plan[i]->arch, ctx->arch);
                return OSPKG_ERR_VERIFY;
            }
            bool is_boot_pkg = (plan[i]->type == OSPKG_TYPE_KERNEL ||
                                plan[i]->type == OSPKG_TYPE_BOOT);
            const char *chan_plat = ospkg_channel_platform(ctx);
            bool plat_ok = ctx->has_platform &&
                           (strcmp(plan[i]->platform, ctx->platform) == 0 ||
                            strcmp(plan[i]->platform, chan_plat) == 0);
            if (is_boot_pkg) {
                if (strcmp(plan[i]->platform, "any") == 0 ||
                    !plat_ok ||
                    strcmp(plan[i]->abi, ctx->abi) != 0) {
                    fprintf(stderr,
                            "ospkg: kernel/boot package %s requires platform '%s' abi '%s'\n",
                            plan[i]->name, plan[i]->platform, plan[i]->abi);
                    return OSPKG_ERR_VERIFY;
                }
            } else {
                if (strcmp(plan[i]->platform, "any") != 0 && !plat_ok) {
                    fprintf(stderr, "ospkg: package %s requires platform '%s'\n",
                            plan[i]->name, plan[i]->platform);
                    return OSPKG_ERR_VERIFY;
                }
                if (strcmp(plan[i]->abi, "any") != 0 &&
                    strcmp(plan[i]->abi, ctx->abi) != 0) {
                    fprintf(stderr, "ospkg: package %s requires abi '%s'\n",
                            plan[i]->name, plan[i]->abi);
                    return OSPKG_ERR_VERIFY;
                }
            }
            /* OSPKG-7: essential (disposition=protected) packages allow online
             * atomic upgrade/reinstall; only remove/purge/autoremove are refused. */
        }
        const ospkg_file_list_t *fl = &file_lists[i];
        if (plan[i]->format == 2) {
            if (fl->format != 2 || strcmp(fl->owner, plan[i]->name) != 0) {
                fprintf(stderr, "ospkg: invalid v2 file list for %s\n", plan[i]->name);
                return OSPKG_ERR_VERIFY;
            }
        }
        for (size_t j = 0; j < fl->count; j++) {
            const ospkg_file_entry_t *e = &fl->entries[j];
            if (!ospkg_validate_abs_path(e->path) ||
                (e->partition[0] && strcmp(e->partition, "root") != 0) ||
                (e->kind != OSPKG_NODE_FILE && e->kind != OSPKG_NODE_SYMLINK)) {
                fprintf(stderr, "ospkg: invalid file node %s in %s\n",
                        e->path, plan[i]->name);
                return OSPKG_ERR_VERIFY;
            }
            if (strcmp(e->path, "/var/lib/pkg") == 0 ||
                path_is_child_of(e->path, "/var/lib/pkg")) {
                fprintf(stderr, "ospkg: package %s writes to manager reserved path %s\n",
                        plan[i]->name, e->path);
                return OSPKG_ERR_VERIFY;
            }
            if (plan[i]->format == 2) {
                if (strcmp(e->owner, plan[i]->name) != 0 ||
                    (e->kind == OSPKG_NODE_FILE &&
                     strcmp(e->disposition, "config") == 0 &&
                     !ospkg_validate_sha256(e->config_baseline)) ||
                    (e->kind == OSPKG_NODE_SYMLINK && !e->target[0])) {
                    fprintf(stderr, "ospkg: malformed v2 node %s in %s\n",
                            e->path, plan[i]->name);
                    return OSPKG_ERR_VERIFY;
                }
            }
            for (size_t k = j + 1; k < fl->count; k++) {
                if (strcmp(e->path, fl->entries[k].path) == 0) {
                    fprintf(stderr, "ospkg: duplicate path %s in package %s\n",
                            e->path, plan[i]->name);
                    return OSPKG_ERR_VERIFY;
                }
            }
        }
    }
    for (size_t r = 0; r < root_count; r++) {
        if (!root_names || !root_names[r] || !ospkg_validate_name(root_names[r])) {
            fprintf(stderr, "ospkg: invalid root package name\n");
            return OSPKG_ERR_VERIFY;
        }
        if (!plan_contains_name(plan, plan_count, root_names[r]) &&
            !ospkg_db_find_const(db, root_names[r])) {
            fprintf(stderr, "ospkg: root package '%s' is not in the plan\n",
                    root_names[r]);
            return OSPKG_ERR_VERIFY;
        }
    }

    /* Build final package set: unaffected installed entries + planned entries. */
    size_t final_n = (db ? db->count : 0) + plan_count;
    pf_pkg_t *final = (pf_pkg_t *)calloc(final_n ? final_n : 1, sizeof(pf_pkg_t));
    if (!final) return OSPKG_ERR_IO;
    size_t final_count = 0;
    for (size_t i = 0; i < (db ? db->count : 0); i++) {
        const ospkg_db_entry_t *de = &db->entries[i];
        if (plan_contains_name(plan, plan_count, de->name)) continue;
        if (str_in_list(retired_pkgs, retired_count, de->name)) continue;
        final[final_count].name = de->name;
        final[final_count].version_str = de->version_str;
        final[final_count].deps = de->deps;
        final[final_count].dep_count = de->dep_count;
        final[final_count].conflicts = de->conflicts;
        final[final_count].conflict_count = de->conflict_count;
        final[final_count].planned = false;
        final_count++;
    }
    for (size_t i = 0; i < plan_count; i++) {
        final[final_count].name = plan[i]->name;
        final[final_count].version_str = plan[i]->version_str;
        final[final_count].deps = plan[i]->deps;
        final[final_count].dep_count = plan[i]->dep_count;
        final[final_count].conflicts = plan[i]->conflicts;
        final[final_count].conflict_count = plan[i]->conflict_count;
        final[final_count].planned = true;
        final_count++;
    }

    int rc = OSPKG_ERR_VERIFY;
    pf_node_t *nodes = NULL;
    size_t node_count = 0, node_cap = 0;
    ospkg_file_list_t *retired_lists = NULL;
    ospkg_file_list_t *prev_lists = (ospkg_file_list_t *)calloc(
        plan_count ? plan_count : 1, sizeof(ospkg_file_list_t));
    bool *prev_exists = (bool *)calloc(plan_count ? plan_count : 1, sizeof(bool));
    if (!prev_lists || !prev_exists) {
        rc = OSPKG_ERR_IO;
        goto preflight_done;
    }
    if (retired_count > 0) {
        retired_lists = (ospkg_file_list_t *)calloc(retired_count, sizeof(ospkg_file_list_t));
        if (!retired_lists) {
            rc = OSPKG_ERR_IO;
            goto preflight_done;
        }
        for (size_t ri = 0; ri < retired_count; ri++) {
            char rrel[OSPKG_MAX_PATH], rlp[OSPKG_MAX_PATH];
            snprintf(rrel, sizeof(rrel), "files/%s.list", retired_pkgs[ri]);
            if (ospkg_pkg_path(ctx, rrel, rlp, sizeof(rlp)) == 0) {
                (void)ospkg_files_list_load(rlp, &retired_lists[ri]);
            }
        }
    }

    /* Dependency and conflict checks over the final package set. */
    for (size_t i = 0; i < plan_count; i++) {
        const ospkg_index_entry_t *e = plan[i];
        for (size_t d = 0; d < e->dep_count; d++) {
            const ospkg_dep_t *dep = &e->deps[d];
            int fi = pf_find_pkg(final, final_count, dep->name);
            if (fi < 0) {
                fprintf(stderr, "ospkg: missing dependency '%s' for '%s'\n",
                        dep->name, e->name);
                goto preflight_done;
            }
            if (!ospkg_dep_satisfied(final[fi].version_str, dep)) {
                fprintf(stderr, "ospkg: dependency '%s' version %s does not satisfy '%s' for %s\n",
                        dep->name, final[fi].version_str, dep->min_ver_str, e->name);
                goto preflight_done;
            }
        }
    }
    /* Ensure no remaining installed/planned package still depends on a retired package. */
    if (retired_count > 0) {
        for (size_t i = 0; i < final_count; i++) {
            for (size_t d = 0; d < final[i].dep_count; d++) {
                const ospkg_dep_t *dep = &final[i].deps[d];
                if (str_in_list(retired_pkgs, retired_count, dep->name)) {
                    fprintf(stderr, "ospkg: cannot retire '%s': required by '%s'\n",
                            dep->name, final[i].name);
                    goto preflight_done;
                }
            }
        }
    }
    for (size_t i = 0; i < final_count; i++) {
        for (size_t c = 0; c < final[i].conflict_count; c++) {
            const ospkg_dep_t *cf = &final[i].conflicts[c];
            for (size_t j = 0; j < final_count; j++) {
                if (i == j) continue;
                if (strcmp(final[j].name, cf->name) != 0) continue;
                if (ospkg_dep_satisfied(final[j].version_str, cf)) {
                    fprintf(stderr, "ospkg: conflict: %s conflicts with %s (%s)\n",
                            final[i].name, final[j].name, final[j].version_str);
                    goto preflight_done;
                }
            }
        }
    }

    /* Collect final ownership nodes: existing package/residue lists + planned. */
    char files_dir[OSPKG_MAX_PATH];
    if (ospkg_pkg_path(ctx, "files", files_dir, sizeof(files_dir)) != 0) {
        rc = OSPKG_ERR_IO;
        goto preflight_done;
    }
    DIR *fd = opendir(files_dir);
    if (fd) {
        struct dirent *de;
        while ((de = readdir(fd)) != NULL) {
            size_t nlen = strlen(de->d_name);
            if (nlen <= 5 || strcmp(de->d_name + nlen - 5, ".list") != 0) continue;
            char owner[OSPKG_MAX_NAME];
            if (nlen - 5 >= sizeof(owner)) continue;
            memcpy(owner, de->d_name, nlen - 5);
            owner[nlen - 5] = '\0';
            bool is_sys = (strcmp(owner, "system") == 0);
            if (!is_sys && plan_contains_name(plan, plan_count, owner)) continue;
            if (!is_sys && str_in_list(retired_pkgs, retired_count, owner)) continue;
            char lp[OSPKG_MAX_PATH];
            if (snprintf(lp, sizeof(lp), "%s/%s", files_dir, de->d_name) >=
                (int)sizeof(lp)) {
                closedir(fd);
                rc = OSPKG_ERR_IO;
                goto preflight_done;
            }
            ospkg_file_list_t fl;
            if (ospkg_files_list_load(lp, &fl) != 0) {
                closedir(fd);
                fprintf(stderr, "ospkg: invalid existing file list %s\n", de->d_name);
                goto preflight_done;
            }
            if (fl.format == 2 && strcmp(fl.owner, owner) != 0) {
                ospkg_file_list_free(&fl);
                closedir(fd);
                fprintf(stderr, "ospkg: untrusted file list %s (owner mismatch)\n",
                        de->d_name);
                goto preflight_done;
            }
            if (has_v2) {
                if (fl.format != 2) {
                    ospkg_file_list_free(&fl);
                    closedir(fd);
                    fprintf(stderr, "ospkg: untrusted legacy file list %s on v2 disk\n",
                            de->d_name);
                    goto preflight_done;
                }
                const ospkg_db_entry_t *dbe = is_sys ? NULL : ospkg_db_find_const(db, owner);
                if (!is_sys && !dbe) {
                    /* After remove, only configuration residue is trusted. */
                    for (size_t i = 0; i < fl.count; i++) {
                        const ospkg_file_entry_t *re = &fl.entries[i];
                        if (re->kind != OSPKG_NODE_FILE ||
                            strcmp(re->disposition, "config") != 0) {
                            ospkg_file_list_free(&fl);
                            closedir(fd);
                            fprintf(stderr,
                                    "ospkg: untrusted residue file list %s (non-config entry %s)\n",
                                    de->d_name, re->path);
                            goto preflight_done;
                        }
                    }
                }
            }
            for (size_t i = 0; i < fl.count; i++) {
                const ospkg_file_entry_t *oe = &fl.entries[i];
                if (is_sys && oe->kind == OSPKG_NODE_SYMLINK) {
                    continue; /* system command links may be shadowed */
                }
                if (pf_push_node(&nodes, &node_count, &node_cap, oe, owner,
                                 false, is_sys) != 0) {
                    ospkg_file_list_free(&fl);
                    closedir(fd);
                    rc = OSPKG_ERR_IO;
                    goto preflight_done;
                }
            }
            ospkg_file_list_free(&fl);
        }
        closedir(fd);
    } else if (errno != ENOENT) {
        rc = OSPKG_ERR_IO;
        goto preflight_done;
    }
    for (size_t i = 0; i < plan_count; i++) {
        for (size_t j = 0; j < file_lists[i].count; j++) {
            if (pf_push_node(&nodes, &node_count, &node_cap,
                             &file_lists[i].entries[j], plan[i]->name,
                             true, false) != 0) {
                rc = OSPKG_ERR_IO;
                goto preflight_done;
            }
        }
    }

    /* Pairwise path conflicts (same path or parent/child path). */
    for (size_t i = 0; i < node_count; i++) {
        for (size_t j = i + 1; j < node_count; j++) {
            const pf_node_t *a = &nodes[i];
            const pf_node_t *b = &nodes[j];
            if (strcmp(a->path, b->path) == 0) {
                fprintf(stderr, "ospkg: path conflict: %s owned by %s and %s\n",
                        a->path, a->owner, b->owner);
                goto preflight_done;
            }
            if (path_is_child_of(a->path, b->path) ||
                path_is_child_of(b->path, a->path)) {
                fprintf(stderr, "ospkg: parent path conflict: %s (%s) and %s (%s)\n",
                        a->path, a->owner, b->path, b->owner);
                goto preflight_done;
            }
        }
    }

    /* Symlink target closure: no escape and no cycles. */
    for (size_t i = 0; i < node_count; i++) {
        if (!nodes[i].planned || nodes[i].kind != OSPKG_NODE_SYMLINK) continue;
        char cur_path[OSPKG_MAX_PATH];
        snprintf(cur_path, sizeof(cur_path), "%s", nodes[i].path);
        char cur_target[OSPKG_MAX_SYMLINK_TARGET];
        snprintf(cur_target, sizeof(cur_target), "%s", nodes[i].target);
        char visited[40][OSPKG_MAX_PATH];
        size_t vcount = 0;
        for (int hop = 0; hop < 40; hop++) {
            for (size_t v = 0; v < vcount; v++) {
                if (strcmp(visited[v], cur_path) == 0) {
                    fprintf(stderr, "ospkg: symlink cycle at %s\n", cur_path);
                    goto preflight_done;
                }
            }
            if (vcount < 40) snprintf(visited[vcount++], OSPKG_MAX_PATH, "%s", cur_path);
            char resolved[OSPKG_MAX_PATH];
            if (resolve_symlink_abs(cur_path, cur_target, resolved,
                                    sizeof(resolved)) != 0) {
                fprintf(stderr, "ospkg: symlink escapes root: %s -> %s\n",
                        nodes[i].path, nodes[i].target);
                goto preflight_done;
            }
            const pf_node_t *next = pf_find_node(nodes, node_count, resolved);
            if (!next || next->kind != OSPKG_NODE_SYMLINK) break;
            snprintf(cur_path, sizeof(cur_path), "%s", resolved);
            snprintf(cur_target, sizeof(cur_target), "%s", next->target);
        }
    }

    /* Per-package previous lists and disk/type/modification checks. */
    uint64_t total_new_bytes = 0;
    for (size_t i = 0; i < plan_count; i++) {
        const ospkg_index_entry_t *e = plan[i];
        const ospkg_file_list_t *fl = &file_lists[i];
        bool pkg_v2 = (e->format == 2);
        char rel[OSPKG_MAX_PATH];
        snprintf(rel, sizeof(rel), "files/%s.list", e->name);
        char lp[OSPKG_MAX_PATH];
        if (ospkg_pkg_path(ctx, rel, lp, sizeof(lp)) != 0) {
            rc = OSPKG_ERR_IO;
            goto preflight_done;
        }
        struct stat lst;
        if (lstat(lp, &lst) == 0) {
            prev_exists[i] = true;
            if (ospkg_files_list_load(lp, &prev_lists[i]) != 0) {
                fprintf(stderr, "ospkg: invalid existing file list for %s\n", e->name);
                rc = OSPKG_ERR_VERIFY;
                goto preflight_done;
            }
            if (pkg_v2) {
                if (prev_lists[i].format != 2 ||
                    strcmp(prev_lists[i].owner, e->name) != 0) {
                    fprintf(stderr, "ospkg: untrusted existing file list for %s\n",
                            e->name);
                    rc = OSPKG_ERR_VERIFY;
                    goto preflight_done;
                }
                if (!ospkg_db_find_const(db, e->name)) {
                    for (size_t j = 0; j < prev_lists[i].count; j++) {
                        const ospkg_file_entry_t *re = &prev_lists[i].entries[j];
                        if (re->kind != OSPKG_NODE_FILE ||
                            strcmp(re->disposition, "config") != 0) {
                            fprintf(stderr,
                                    "ospkg: untrusted residue file list for %s (non-config entry %s)\n",
                                    e->name, re->path);
                            rc = OSPKG_ERR_VERIFY;
                            goto preflight_done;
                        }
                    }
                }
            }
        } else if (errno != ENOENT) {
            rc = OSPKG_ERR_IO;
            goto preflight_done;
        }
        if (pkg_v2 && ospkg_db_find_const(db, e->name) && !prev_exists[i]) {
            fprintf(stderr, "ospkg: installed package %s has no file list\n", e->name);
            rc = OSPKG_ERR_VERIFY;
            goto preflight_done;
        }
        if (pkg_v2) {
            if (ospkg_check_disk_conflicts(ctx, fl) != OSPKG_OK) {
                rc = OSPKG_ERR_VERIFY;
                goto preflight_done;
            }
        }
        for (size_t j = 0; j < fl->count; j++) {
            const ospkg_file_entry_t *fe = &fl->entries[j];
            if (fe->kind == OSPKG_NODE_FILE) total_new_bytes += fe->size;
            if (!pkg_v2) continue;
            char dst[OSPKG_MAX_PATH];
            if (ospkg_join_root(ctx, fe->path, dst, sizeof(dst)) != 0) {
                rc = OSPKG_ERR_IO;
                goto preflight_done;
            }
            const ospkg_file_entry_t *old_fe = NULL;
            bool old_owned = prev_exists[i] &&
                (ospkg_file_list_find_const(&prev_lists[i], fe->path) != NULL);
            if (old_owned) {
                old_fe = ospkg_file_list_find_const(&prev_lists[i], fe->path);
            } else if (retired_lists) {
                for (size_t ri = 0; ri < retired_count; ri++) {
                    const ospkg_file_entry_t *rf =
                        ospkg_file_list_find_const(&retired_lists[ri], fe->path);
                    if (rf) {
                        old_owned = true;
                        old_fe = rf;
                        break;
                    }
                }
            }
            struct stat st;
            if (lstat(dst, &st) == 0) {
                if (S_ISDIR(st.st_mode)) {
                    fprintf(stderr, "ospkg: target path is a directory: %s\n", fe->path);
                    goto preflight_done;
                }
                if (old_owned) {
                    if (old_fe->kind != fe->kind) {
                        fprintf(stderr, "ospkg: path type change refused: %s\n", fe->path);
                        goto preflight_done;
                    }
                    if (disk_node_matches(dst, old_fe, &st) != 0) {
                        bool old_cfg = (old_fe->kind == OSPKG_NODE_FILE &&
                                        strcmp(old_fe->disposition, "config") == 0);
                        if (!old_cfg) {
                            fprintf(stderr, "ospkg: managed file modified locally: %s\n",
                                    fe->path);
                            goto preflight_done;
                        }
                        char hint[OSPKG_MAX_PATH];
                        if (snprintf(hint, sizeof(hint), "%s.ospkg.new", dst) >=
                            (int)sizeof(hint)) {
                            rc = OSPKG_ERR_IO;
                            goto preflight_done;
                        }
                        struct stat hst;
                        if (lstat(hint, &hst) == 0) {
                            fprintf(stderr, "ospkg: candidate config already exists: %s\n",
                                    hint);
                            goto preflight_done;
                        }
                        if (errno != ENOENT) {
                            rc = OSPKG_ERR_IO;
                            goto preflight_done;
                        }
                    }
                } else {
                    char sys_tgt[OSPKG_MAX_SYMLINK_TARGET];
                    bool shadow = false;
                    if (ospkg_system_link_lookup(ctx, fe->path, sys_tgt,
                                                 sizeof(sys_tgt)) == 0 &&
                        S_ISLNK(st.st_mode)) {
                        char cur[OSPKG_MAX_SYMLINK_TARGET];
                        ssize_t rl = readlink(dst, cur, sizeof(cur) - 1);
                        if (rl >= 0) {
                            cur[rl] = '\0';
                            if (strcmp(cur, sys_tgt) == 0) shadow = true;
                        }
                    }
                    if (!shadow) {
                        fprintf(stderr, "ospkg: unregistered file already exists: %s\n",
                                fe->path);
                        goto preflight_done;
                    }
                }
            }
        }
        if (pkg_v2 && prev_exists[i]) {
            for (size_t j = 0; j < prev_lists[i].count; j++) {
                const ospkg_file_entry_t *old = &prev_lists[i].entries[j];
                if (ospkg_file_list_find_const(fl, old->path)) continue;
                char dst[OSPKG_MAX_PATH];
                if (ospkg_join_root(ctx, old->path, dst, sizeof(dst)) != 0) {
                    rc = OSPKG_ERR_IO;
                    goto preflight_done;
                }
                struct stat st;
                if (lstat(dst, &st) != 0) {
                    if (errno == ENOENT) continue;
                    rc = OSPKG_ERR_IO;
                    goto preflight_done;
                }
                if (old->kind == OSPKG_NODE_SYMLINK) {
                    bool same = false;
                    if (S_ISLNK(st.st_mode)) {
                        char cur[OSPKG_MAX_SYMLINK_TARGET];
                        ssize_t rl = readlink(dst, cur, sizeof(cur) - 1);
                        if (rl >= 0) {
                            cur[rl] = '\0';
                            same = (strcmp(cur, old->target) == 0);
                        }
                    }
                    if (!same) {
                        fprintf(stderr, "ospkg: managed symlink modified locally: %s\n",
                                old->path);
                        goto preflight_done;
                    }
                } else {
                    if (!S_ISREG(st.st_mode)) {
                        fprintf(stderr, "ospkg: managed file type modified: %s\n",
                                old->path);
                        goto preflight_done;
                    }
                    char sha[OSPKG_MAX_SHA256];
                    if (ospkg_sha256_file(dst, sha) != 0) {
                        rc = OSPKG_ERR_IO;
                        goto preflight_done;
                    }
                    if (strcmp(sha, old->sha256) != 0) {
                        bool old_cfg = (strcmp(old->disposition, "config") == 0);
                        if (!old_cfg) {
                            fprintf(stderr, "ospkg: managed file modified locally: %s\n",
                                    old->path);
                            goto preflight_done;
                        }
                    }
                }
            }
        }
    }
    if (has_v2) {
        const char *space_path = ctx->root[0] ? ctx->root : "/";
        if (check_free_space(space_path, total_new_bytes + 65536ULL) != 0) {
            rc = OSPKG_ERR_IO;
            goto preflight_done;
        }
    }
    rc = OSPKG_OK;

preflight_done:
    if (retired_lists) {
        for (size_t ri = 0; ri < retired_count; ri++) {
            ospkg_file_list_free(&retired_lists[ri]);
        }
        free(retired_lists);
    }
    for (size_t i = 0; i < plan_count; i++) {
        if (prev_lists) ospkg_file_list_free(&prev_lists[i]);
    }
    free(prev_lists);
    free(prev_exists);
    free(nodes);
    free(final);
    return rc;
}

int ospkg_preflight_plan(const ospkg_ctx_t *ctx, ospkg_db_t *db,
                         const ospkg_index_entry_t *const *plan,
                         size_t plan_count,
                         const char *const *root_names, size_t root_count,
                         const ospkg_pkginfo_t *infos,
                         const ospkg_file_list_t *file_lists)
{
    return ospkg_preflight_plan_ex(ctx, db, plan, plan_count, root_names,
                                   root_count, infos, file_lists, NULL, 0);
}

typedef enum {
    OSPKG_CACHE_FRESH = 0,
    OSPKG_CACHE_STALE = 1,
    OSPKG_CACHE_MISSING = 2,
} ospkg_cache_state_t;

static ospkg_cache_state_t ospkg_probe_cached_archive(
    const ospkg_ctx_t *ctx, const ospkg_index_entry_t *entry,
    char *out_path, size_t out_sz)
{
    if (!ctx || !entry) return OSPKG_CACHE_MISSING;
    char pkg_path[OSPKG_MAX_PATH];
    if (make_cache_pkg_path(ctx, entry->name, entry->version_str,
                            pkg_archive_suffix(entry->filename),
                            pkg_path, sizeof(pkg_path)) != 0) {
        return OSPKG_CACHE_MISSING;
    }
    struct stat st;
    if (stat(pkg_path, &st) != 0 || !S_ISREG(st.st_mode)) {
        return OSPKG_CACHE_MISSING;
    }
    if (entry->format == 2) {
        if ((uint64_t)st.st_size != entry->size) {
            return OSPKG_CACHE_STALE;
        }
        char sha[OSPKG_MAX_SHA256];
        if (ospkg_sha256_file(pkg_path, sha) != 0 ||
            strcmp(sha, entry->sha256) != 0) {
            return OSPKG_CACHE_STALE;
        }
    }
    if (out_path && out_sz > 0) {
        if (snprintf(out_path, out_sz, "%s", pkg_path) >= (int)out_sz) {
            return OSPKG_CACHE_MISSING;
        }
    }
    return OSPKG_CACHE_FRESH;
}

int ospkg_prepare_archive_path(const ospkg_ctx_t *ctx, const char *repo_url,
                               const ospkg_index_entry_t *entry, bool dry_run,
                               char *out_path, size_t out_sz)
{
    if (!ctx || !entry || !out_path || out_sz == 0) return OSPKG_ERR_IO;
#ifdef OSPKG_TEST_LOCAL_REPO
    if (ctx->local_repo_mode) {
        if (entry->format != 2) {
            fprintf(stderr, "ospkg: local repo accepts v2 packages only\n");
            return OSPKG_ERR_VERIFY;
        }
        char p[OSPKG_MAX_PATH];
        if (snprintf(p, sizeof(p), "%s/%s", ctx->local_repo, entry->filename) >=
            (int)sizeof(p)) {
            return OSPKG_ERR_IO;
        }
        struct stat st;
        if (stat(p, &st) != 0 || !S_ISREG(st.st_mode)) {
            fprintf(stderr, "ospkg: local repo object missing for %s\n", entry->name);
            return OSPKG_ERR_IO;
        }
        if (snprintf(out_path, out_sz, "%s", p) >= (int)out_sz) return OSPKG_ERR_IO;
        return OSPKG_OK;
    }
#endif

    char pkg_path[OSPKG_MAX_PATH];
    if (make_cache_pkg_path(ctx, entry->name, entry->version_str,
                            pkg_archive_suffix(entry->filename),
                            pkg_path, sizeof(pkg_path)) != 0) {
        return OSPKG_ERR_IO;
    }
    struct stat st;
    bool cached = (stat(pkg_path, &st) == 0 && S_ISREG(st.st_mode));
    if (dry_run) {
        if (!cached) {
            fprintf(stderr, "ospkg: dry-run requires cached archive %s; download disabled\n",
                    pkg_path);
            return OSPKG_ERR_IO;
        }
        if (snprintf(out_path, out_sz, "%s", pkg_path) >= (int)out_sz) {
            return OSPKG_ERR_IO;
        }
        return OSPKG_OK;
    }

    if (entry->format == 2 && cached &&
        (uint64_t)st.st_size == entry->size) {
        char sha[OSPKG_MAX_SHA256];
        if (ospkg_sha256_file(pkg_path, sha) == 0 &&
            strcmp(sha, entry->sha256) == 0) {
            if (snprintf(out_path, out_sz, "%s", pkg_path) >= (int)out_sz) {
                return OSPKG_ERR_IO;
            }
            return OSPKG_OK;
        }
    }

    char cache_dir[OSPKG_MAX_PATH];
    if (ospkg_pkg_path(ctx, "cache", cache_dir, sizeof(cache_dir)) != 0 ||
        ospkg_mkdir_p(cache_dir, 0755) != 0) {
        return OSPKG_ERR_IO;
    }
    if (check_free_space(cache_dir, entry->size + 65536ULL) != 0) {
        return OSPKG_ERR_IO;
    }
    char url[OSPKG_MAX_URL + OSPKG_MAX_PATH];
    if (entry->format == 2) {
        if (snprintf(url, sizeof(url), "%s/%s", repo_url, entry->filename) >=
            (int)sizeof(url)) {
            return OSPKG_ERR_IO;
        }
    } else if (snprintf(url, sizeof(url), "%s/%s/%s", repo_url, ctx->arch,
                        entry->filename) >= (int)sizeof(url)) {
        return OSPKG_ERR_IO;
    }
    ospkg_progress_download_begin("downloading %s", entry->size, entry->name);
    int rc = ospkg_fetch_url(url, pkg_path, entry->size);
    if (rc != OSPKG_OK) {
        ospkg_progress_clear();
        fprintf(stderr, "ospkg: download failed for %s (%s)\n", entry->name, url);
        return rc;
    }
    if (snprintf(out_path, out_sz, "%s", pkg_path) >= (int)out_sz) {
        return OSPKG_ERR_IO;
    }
    return OSPKG_OK;
}


static int cmp_cstr_ptr(const void *a, const void *b)
{
    const char *sa = *(const char *const *)a;
    const char *sb = *(const char *const *)b;
    return strcmp(sa, sb);
}

static int collect_retired_packages(const ospkg_ctx_t *ctx, const ospkg_db_t *db,
                                    const ospkg_index_entry_t *const *plan,
                                    size_t plan_count,
                                    const ospkg_pkginfo_t *infos,
                                    const char ***out_retired,
                                    size_t *out_count)
{
    *out_retired = NULL;
    *out_count = 0;
    if (!db || !infos || plan_count == 0) return OSPKG_OK;

    size_t cap = 0, count = 0;
    const char **list = NULL;
    for (size_t i = 0; i < plan_count; i++) {
        for (size_t j = 0; j < infos[i].replace_count; j++) {
            const char *rname = infos[i].replaces[j];
            if (!rname || !rname[0]) continue;
            if (plan_contains_name(plan, plan_count, rname)) continue;
            const ospkg_db_entry_t *ent = ospkg_db_find_const(db, rname);
            if (!ent) continue;
            if (str_in_list(list, count, rname)) continue;
            if (strcmp(rname, "init") == 0) {
                fprintf(stderr, "ospkg: refusing to retire protected package 'init'\n");
                free(list);
                return OSPKG_ERR_VERIFY;
            }
            if (!ctx->force && strcmp(ent->disposition, "protected") == 0) {
                fprintf(stderr, "ospkg: refusing to retire protected package '%s' (use --force)\n",
                        rname);
                free(list);
                return OSPKG_ERR_VERIFY;
            }
            if (count == cap) {
                size_t ncap = cap ? cap * 2 : 8;
                const char **nl = (const char **)realloc(list, ncap * sizeof(*nl));
                if (!nl) {
                    free(list);
                    return OSPKG_ERR_IO;
                }
                list = nl;
                cap = ncap;
            }
            list[count++] = ent->name;
        }
    }
    if (count > 1) {
        qsort(list, count, sizeof(*list), cmp_cstr_ptr);
    }
    *out_retired = list;
    *out_count = count;
    return OSPKG_OK;
}

static int retire_pending_write(const ospkg_ctx_t *ctx,
                                const char *const *retired, size_t count)
{
    char p[OSPKG_MAX_PATH];
    if (ospkg_pkg_path(ctx, "state/retire.pending", p, sizeof(p)) != 0) {
        return OSPKG_ERR_IO;
    }
    char dir[OSPKG_MAX_PATH];
    if (ospkg_pkg_path(ctx, "state", dir, sizeof(dir)) != 0 ||
        ospkg_mkdir_p(dir, 0755) != 0) {
        return OSPKG_ERR_IO;
    }
    size_t cap = count * (OSPKG_MAX_NAME + 2) + 16;
    char *buf = (char *)malloc(cap);
    if (!buf) return OSPKG_ERR_IO;
    size_t used = 0;
    for (size_t i = 0; i < count; i++) {
        int n = snprintf(buf + used, cap - used, "%s\n", retired[i]);
        if (n < 0 || used + (size_t)n >= cap) {
            free(buf);
            return OSPKG_ERR_IO;
        }
        used += (size_t)n;
    }
    int rc = ospkg_write_file_atomic(p, buf, used, 0644);
    free(buf);
    return (rc == 0) ? OSPKG_OK : OSPKG_ERR_IO;
}

static void retire_pending_clear(const ospkg_ctx_t *ctx)
{
    char p[OSPKG_MAX_PATH];
    if (ospkg_pkg_path(ctx, "state/retire.pending", p, sizeof(p)) == 0) {
        (void)unlink(p);
    }
}

static bool path_owned_by_other_pkg(const ospkg_ctx_t *ctx, const char *self_name,
                                    const char *path)
{
    char files_dir[OSPKG_MAX_PATH];
    if (ospkg_pkg_path(ctx, "files", files_dir, sizeof(files_dir)) != 0) {
        return false;
    }
    DIR *d = opendir(files_dir);
    if (!d) return false;
    char self_file[OSPKG_MAX_NAME + 8];
    snprintf(self_file, sizeof(self_file), "%s.list", self_name);
    bool owned = false;
    struct dirent *de;
    while ((de = readdir(d)) != NULL && !owned) {
        size_t nlen = strlen(de->d_name);
        if (nlen <= 5 || strcmp(de->d_name + nlen - 5, ".list") != 0) continue;
        if (strcmp(de->d_name, self_file) == 0) continue;
        if (strcmp(de->d_name, "system.list") == 0) continue;
        char lp[OSPKG_MAX_PATH];
        if (snprintf(lp, sizeof(lp), "%s/%s", files_dir, de->d_name) >= (int)sizeof(lp)) continue;
        ospkg_file_list_t fl;
        if (ospkg_files_list_load(lp, &fl) == 0) {
            if (ospkg_file_list_find_const(&fl, path) != NULL) {
                owned = true;
            }
            ospkg_file_list_free(&fl);
        }
    }
    closedir(d);
    return owned;
}

static int retire_replaced_package(const ospkg_ctx_t *ctx, const char *name, ospkg_db_t *db)
{
    const ospkg_db_entry_t *ent = ospkg_db_find_const(db, name);
    if (!ent) return OSPKG_OK;

    char fl_path[OSPKG_MAX_PATH];
    if (make_files_list_path(ctx, name, fl_path, sizeof(fl_path)) != 0) {
        return OSPKG_ERR_IO;
    }
    ospkg_file_list_t fl, delete_fl, residue_fl, backup_manifest;
    memset(&fl, 0, sizeof(fl));
    memset(&delete_fl, 0, sizeof(delete_fl));
    memset(&residue_fl, 0, sizeof(residue_fl));
    memset(&backup_manifest, 0, sizeof(backup_manifest));
    (void)ospkg_files_list_load(fl_path, &fl);
    residue_fl.format = 2;
    snprintf(residue_fl.owner, sizeof(residue_fl.owner), "%s", name);
    delete_fl.format = 2;
    snprintf(delete_fl.owner, sizeof(delete_fl.owner), "%s", name);

    int rc = OSPKG_OK;
    for (size_t i = 0; i < fl.count; i++) {
        const ospkg_file_entry_t *fe = &fl.entries[i];
        if (path_owned_by_other_pkg(ctx, name, fe->path)) {
            continue;
        }
        bool is_cfg = (fe->kind == OSPKG_NODE_FILE &&
                       strcmp(fe->disposition, "config") == 0);
        if (is_cfg) {
            if (ospkg_file_list_push_node(&residue_fl, fe) != 0) {
                rc = OSPKG_ERR_IO;
                goto retire_done;
            }
        } else {
            if (ospkg_file_list_push_node(&delete_fl, fe) != 0) {
                rc = OSPKG_ERR_IO;
                goto retire_done;
            }
        }
    }

    ospkg_txn_t txn;
    memset(&txn, 0, sizeof(txn));
    snprintf(txn.txn_id, sizeof(txn.txn_id), "%llu-%ld",
             (unsigned long long)time(NULL), (long)getpid());
    txn.op = OSPKG_OP_RETIRE;
    txn.state = OSPKG_STATE_BACKUP;
    snprintf(txn.name, sizeof(txn.name), "%s", name);
    snprintf(txn.target_version, sizeof(txn.target_version), "%s", "-");
    snprintf(txn.prev_version, sizeof(txn.prev_version), "%s", ent->version_str);
    txn.type = ent->type;
    snprintf(txn.pkg_sha256, sizeof(txn.pkg_sha256), "%s", ent->sha256);
    txn.backup_manifest = 1;
    if (ospkg_txn_save(ctx, &txn) != 0) {
        rc = OSPKG_ERR_IO;
        goto retire_done;
    }

    char btmp_dir[OSPKG_MAX_PATH], bprev_dir[OSPKG_MAX_PATH], bold_dir[OSPKG_MAX_PATH];
    if (make_backup_dir(ctx, name, "prev.tmp", btmp_dir, sizeof(btmp_dir)) != 0 ||
        make_backup_dir(ctx, name, "prev", bprev_dir, sizeof(bprev_dir)) != 0 ||
        make_backup_dir(ctx, name, "prev.old", bold_dir, sizeof(bold_dir)) != 0) {
        (void)do_abort_cleanup(ctx, &txn);
        rc = OSPKG_ERR_IO;
        goto retire_done;
    }
    (void)ospkg_rm_rf(btmp_dir);
    if (ospkg_mkdir_p(btmp_dir, 0755) != 0) {
        (void)do_abort_cleanup(ctx, &txn);
        rc = OSPKG_ERR_IO;
        goto retire_done;
    }
    char p_pkgprev[OSPKG_MAX_PATH], p_flprev[OSPKG_MAX_PATH], p_added[OSPKG_MAX_PATH];
    snprintf(p_pkgprev, sizeof(p_pkgprev), "%s/PKGINFO.prev", btmp_dir);
    snprintf(p_flprev, sizeof(p_flprev), "%s/files.prev.list", btmp_dir);
    snprintf(p_added, sizeof(p_added), "%s/added.list", btmp_dir);
    char dbline[OSPKG_INDEX_MAX_LINE + 2];
    if (ospkg_db_format_entry(ent, dbline, sizeof(dbline) - 1) != 0) {
        (void)do_abort_cleanup(ctx, &txn);
        rc = OSPKG_ERR_IO;
        goto retire_done;
    }
    size_t dl = strlen(dbline);
    dbline[dl++] = '\n';
    if (ospkg_write_file_atomic(p_pkgprev, dbline, dl, 0644) != 0 ||
        ospkg_files_list_save(p_flprev, &fl) != 0 ||
        ospkg_write_file_atomic(p_added, "", 0, 0644) != 0 ||
        pkg_meta_backup(ctx, name, btmp_dir) != 0) {
        (void)do_abort_cleanup(ctx, &txn);
        rc = OSPKG_ERR_IO;
        goto retire_done;
    }
    for (size_t i = 0; i < delete_fl.count; i++) {
        char dst[OSPKG_MAX_PATH];
        if (ospkg_join_root(ctx, delete_fl.entries[i].path, dst, sizeof(dst)) != 0 ||
            backup_node_for_rollback(dst, &delete_fl.entries[i], btmp_dir, &backup_manifest) != 0) {
            (void)do_abort_cleanup(ctx, &txn);
            rc = OSPKG_ERR_IO;
            goto retire_done;
        }
    }
    if (write_backup_snapshot_meta(btmp_dir, txn.txn_id, &backup_manifest) != 0) {
        (void)do_abort_cleanup(ctx, &txn);
        rc = OSPKG_ERR_IO;
        goto retire_done;
    }
    (void)ospkg_fsync_dir(btmp_dir);
    (void)ospkg_rm_rf(bold_dir);
    struct stat st_prev;
    if (stat(bprev_dir, &st_prev) == 0) {
        if (rename(bprev_dir, bold_dir) != 0) {
            (void)do_abort_cleanup(ctx, &txn);
            rc = OSPKG_ERR_IO;
            goto retire_done;
        }
    }
    if (rename(btmp_dir, bprev_dir) != 0) {
        (void)rename(bold_dir, bprev_dir);
        (void)do_abort_cleanup(ctx, &txn);
        rc = OSPKG_ERR_IO;
        goto retire_done;
    }

    txn.state = OSPKG_STATE_COMMIT;
    if (ospkg_txn_save(ctx, &txn) != 0) {
        rc = do_rollback_apply(ctx, &txn);
        rc = (rc == OSPKG_OK) ? OSPKG_ERR_IO : OSPKG_ERR_RECOVER;
        goto retire_done;
    }
    for (size_t i = 0; i < delete_fl.count; i++) {
        char dst[OSPKG_MAX_PATH];
        if (ospkg_join_root(ctx, delete_fl.entries[i].path, dst, sizeof(dst)) != 0 ||
            (unlink(dst) != 0 && errno != ENOENT)) {
            rc = OSPKG_ERR_IO;
            int rr = do_rollback_apply(ctx, &txn);
            rc = (rr == OSPKG_OK) ? rc : OSPKG_ERR_RECOVER;
            goto retire_done;
        }
        prune_empty_parent_dirs(ctx, delete_fl.entries[i].path);
    }
    if (residue_fl.count > 0) {
        if (ospkg_files_list_save(fl_path, &residue_fl) != 0) {
            rc = OSPKG_ERR_IO;
            int rr = do_rollback_apply(ctx, &txn);
            rc = (rr == OSPKG_OK) ? rc : OSPKG_ERR_RECOVER;
            goto retire_done;
        }
    } else {
        (void)unlink(fl_path);
    }
    pkg_meta_remove(ctx, name);
    (void)ospkg_db_remove(db, name);
    if (ospkg_db_content_sha256(ctx, db, txn.commit_db_sha256) != 0) {
        rc = OSPKG_ERR_IO;
        int rr = do_rollback_apply(ctx, &txn);
        rc = (rr == OSPKG_OK) ? rc : OSPKG_ERR_RECOVER;
        goto retire_done;
    }
    txn.commit_db_changed = 1;
    txn.post_commit_links = 1;
    txn.reboot_required = 0;
    if (ospkg_txn_save(ctx, &txn) != 0 || ospkg_db_save(ctx, db) != 0) {
        rc = OSPKG_ERR_IO;
        int rr = do_rollback_apply(ctx, &txn);
        rc = (rr == OSPKG_OK) ? rc : OSPKG_ERR_RECOVER;
        goto retire_done;
    }
    rc = do_finish_commit(ctx, &txn);
    if (rc == OSPKG_OK) {
        printf("ospkg: retired replaced package %s\n", name);
    }

retire_done:
    ospkg_file_list_free(&fl);
    ospkg_file_list_free(&delete_fl);
    ospkg_file_list_free(&residue_fl);
    ospkg_file_list_free(&backup_manifest);
    return rc;
}

static int retire_pending_drain(const ospkg_ctx_t *ctx)
{
    char p[OSPKG_MAX_PATH];
    if (ospkg_pkg_path(ctx, "state/retire.pending", p, sizeof(p)) != 0) {
        return OSPKG_ERR_IO;
    }
    char *buf = NULL;
    size_t len = 0;
    if (ospkg_read_file_all(p, 16384, &buf, &len) != 0) {
        return OSPKG_ERR_RECOVER;
    }
    ospkg_db_t db;
    memset(&db, 0, sizeof(db));
    if (ospkg_db_load(ctx, &db) != 0) {
        free(buf);
        return OSPKG_ERR_RECOVER;
    }
    int rc = OSPKG_OK;
    char *cur = buf;
    while (*cur && rc == OSPKG_OK) {
        char *nl = strchr(cur, '\n');
        if (nl) *nl = '\0';
        if (*cur && ospkg_validate_name(cur)) {
            if (ospkg_db_find_const(&db, cur)) {
                fprintf(stderr, "ospkg: recovering pending retirement of '%s'\n", cur);
                rc = retire_replaced_package(ctx, cur, &db);
            }
        }
        if (!nl) break;
        cur = nl + 1;
    }
    ospkg_db_free(&db);
    free(buf);
    if (rc == OSPKG_OK) {
        retire_pending_clear(ctx);
    }
    return rc;
}

int ospkg_apply_plan(const ospkg_ctx_t *ctx, const char *repo_url,
                     const ospkg_index_entry_t *const *plan, size_t plan_count,
                     const char *const *root_names, size_t root_count,
                     ospkg_db_t *db)
{
    if (plan_count == 0) return OSPKG_OK;
    if (!plan || !db) return OSPKG_ERR_VERIFY;
    if (ctx->dry_run && ospkg_has_incomplete_txn(ctx)) {
        fprintf(stderr, "ospkg: incomplete transaction pending; dry-run will not recover\n");
        return OSPKG_ERR_RECOVER;
    }

    size_t *order = (size_t *)malloc(plan_count * sizeof(size_t));
    char *paths = (char *)calloc(plan_count, OSPKG_MAX_PATH);
    ospkg_pkginfo_t *infos = (ospkg_pkginfo_t *)calloc(plan_count, sizeof(ospkg_pkginfo_t));
    ospkg_file_list_t *fls = (ospkg_file_list_t *)calloc(plan_count, sizeof(ospkg_file_list_t));
    if (!order || !paths || !infos || !fls) {
        free(order); free(paths); free(infos); free(fls);
        return OSPKG_ERR_IO;
    }
    if (ospkg_topo_sort(plan, plan_count, order) != 0) {
        fprintf(stderr, "ospkg: dependency cycle detected\n");
        free(order); free(paths); free(infos); free(fls);
        return OSPKG_ERR_VERIFY;
    }

    if (ctx->dry_run
#ifdef OSPKG_TEST_LOCAL_REPO
        && !ctx->local_repo_mode
#endif
    ) {
        size_t missing_cnt = 0;
        size_t stale_cnt = 0;
        ospkg_cache_state_t *states =
            (ospkg_cache_state_t *)calloc(plan_count, sizeof(ospkg_cache_state_t));
        if (!states) {
            free(order); free(paths); free(infos); free(fls);
            return OSPKG_ERR_IO;
        }
        for (size_t i = 0; i < plan_count; i++) {
            states[i] = ospkg_probe_cached_archive(ctx, plan[i], NULL, 0);
            if (states[i] == OSPKG_CACHE_MISSING) missing_cnt++;
            else if (states[i] == OSPKG_CACHE_STALE) stale_cnt++;
        }
        if (missing_cnt > 0 || stale_cnt > 0) {
            ospkg_progress_clear();
            for (size_t k = 0; k < plan_count; k++) {
                size_t idx = order[k];
                const ospkg_index_entry_t *e = plan[idx];
                const ospkg_db_entry_t *prev = ospkg_db_find_const(db, e->name);
                const char *cache_tag =
                    states[idx] == OSPKG_CACHE_FRESH ? "cached" :
                    (states[idx] == OSPKG_CACHE_STALE ? "stale-cache" : "uncached");
                printf("dry-run: %s %s %s (%s)\n",
                       prev ? "upgrade" : "install",
                       e->name, e->version_str, cache_tag);
            }
            printf("dry-run: %zu package(s) (%zu uncached, %zu stale); "
                   "archive-level file preview skipped (download disabled)\n",
                   plan_count, missing_cnt, stale_cnt);
            printf("dry-run: %zu package(s); no changes written\n", plan_count);
            free(states);
            free(order); free(paths); free(infos); free(fls);
            return OSPKG_OK;
        }
        free(states);
    }

    int rc = OSPKG_OK;
    size_t verified = 0;
    for (size_t i = 0; i < plan_count; i++) {
        char *p = paths + i * OSPKG_MAX_PATH;
        ospkg_progress_stage("preparing %s (%zu/%zu)", plan[i]->name,
                             i + 1, plan_count);
        rc = ospkg_prepare_archive_path(ctx, repo_url, plan[i], ctx->dry_run,
                                        p, OSPKG_MAX_PATH);
        if (rc != OSPKG_OK) {
            ospkg_progress_clear();
            break;
        }
        ospkg_progress_stage("verifying %s (%zu/%zu)", plan[i]->name,
                             i + 1, plan_count);
        rc = ospkg_verify_and_scan_pkg(ctx, p, plan[i], false, NULL,
                                       &infos[i], &fls[i], NULL);
        if (rc != OSPKG_OK) {
            ospkg_progress_clear();
            break;
        }
        verified++;
    }
    const char **retired_pkgs = NULL;
    size_t retired_count = 0;
    if (rc == OSPKG_OK) {
        rc = collect_retired_packages(ctx, db, plan, plan_count, infos,
                                      &retired_pkgs, &retired_count);
        if (rc != OSPKG_OK) ospkg_progress_clear();
    }
    if (rc == OSPKG_OK) {
        ospkg_progress_stage("checking %zu package(s)", plan_count);
        rc = ospkg_preflight_plan_ex(ctx, db, plan, plan_count, root_names,
                                     root_count, infos, fls,
                                     retired_pkgs, retired_count);
        if (rc != OSPKG_OK) ospkg_progress_clear();
    }
    if (rc == OSPKG_OK && ctx->dry_run) {
        ospkg_progress_clear();
        for (size_t k = 0; k < plan_count; k++) {
            size_t idx = order[k];
            const ospkg_index_entry_t *e = plan[idx];
            const ospkg_db_entry_t *prev = ospkg_db_find_const(db, e->name);
            printf("dry-run: %s %s %s\n", prev ? "upgrade" : "install",
                   e->name, e->version_str);
            char rel[OSPKG_MAX_PATH];
            snprintf(rel, sizeof(rel), "files/%s.list", e->name);
            char lp[OSPKG_MAX_PATH];
            ospkg_file_list_t prev_fl;
            memset(&prev_fl, 0, sizeof(prev_fl));
            bool have_prev = false;
            if (ospkg_pkg_path(ctx, rel, lp, sizeof(lp)) == 0 &&
                lstat(lp, &(struct stat){0}) == 0 &&
                ospkg_files_list_load(lp, &prev_fl) == 0) {
                have_prev = true;
            }
            for (size_t j = 0; j < fls[idx].count; j++) {
                const ospkg_file_entry_t *fe = &fls[idx].entries[j];
                const ospkg_file_entry_t *old = have_prev
                    ? ospkg_file_list_find_const(&prev_fl, fe->path) : NULL;
                printf("dry-run: %s %s\n", old ? "replace" : "add", fe->path);
            }
            if (have_prev) {
                for (size_t j = 0; j < prev_fl.count; j++) {
                    const ospkg_file_entry_t *old = &prev_fl.entries[j];
                    if (ospkg_file_list_find_const(&fls[idx], old->path)) continue;
                    if (old->kind == OSPKG_NODE_FILE &&
                        strcmp(old->disposition, "config") == 0) {
                        printf("dry-run: preserve-config %s\n", old->path);
                    } else {
                        printf("dry-run: remove %s\n", old->path);
                    }
                }
            }
            ospkg_file_list_free(&prev_fl);
        }
        for (size_t ri = 0; ri < retired_count; ri++) {
            printf("dry-run: retire %s (replaced)\n", retired_pkgs[ri]);
        }
        printf("dry-run: %zu package(s); no changes written\n", plan_count);
        rc = OSPKG_OK;
    } else if (rc == OSPKG_OK) {
        if (retired_count > 0) {
            rc = retire_pending_write(ctx, retired_pkgs, retired_count);
        }
        bool batch_reboot_required = false;
        for (size_t k = 0; k < plan_count && rc == OSPKG_OK; k++) {
            size_t idx = order[k];
            const ospkg_index_entry_t *e = plan[idx];
            const ospkg_db_entry_t *prev = ospkg_db_find_const(db, e->name);
            ospkg_op_t op = prev ? OSPKG_OP_UPGRADE : OSPKG_OP_INSTALL;
            char disp[OSPKG_MAX_DISPOSITION];
            if (infos[idx].protected_flag) {
                snprintf(disp, sizeof(disp), "protected");
            } else if (prev && prev->disposition[0] &&
                       strcmp(prev->disposition, "dependency") != 0 &&
                       strcmp(prev->disposition, "protected") != 0) {
                snprintf(disp, sizeof(disp), "%s", prev->disposition);
            } else if (prev && strcmp(prev->disposition, "protected") == 0) {
                snprintf(disp, sizeof(disp), "explicit");
            } else if (name_in_list(root_names, root_count, e->name)) {
                snprintf(disp, sizeof(disp), "explicit");
            } else if (prev && prev->disposition[0]) {
                snprintf(disp, sizeof(disp), "%s", prev->disposition);
            } else {
                snprintf(disp, sizeof(disp), "dependency");
            }
            char *p = paths + idx * OSPKG_MAX_PATH;
            ospkg_progress_stage("%s %s (%zu/%zu)",
                                 op == OSPKG_OP_UPGRADE ? "upgrading" : "installing",
                                 e->name, k + 1, plan_count);
            rc = apply_package_internal(ctx, repo_url, e, db, op, disp, p, retired_pkgs, retired_count);
            if (rc != OSPKG_OK) {
                ospkg_progress_clear();
                fprintf(stderr, "ospkg: failed on '%s' (%zu/%zu committed before failure)\n",
                        e->name, k, plan_count);
                break;
            }
            if (infos[idx].reboot_required ||
                e->type == OSPKG_TYPE_KERNEL ||
                e->type == OSPKG_TYPE_BOOT) {
                batch_reboot_required = true;
            }
            ospkg_progress_clear();
            printf("ospkg: %s %s (%s)\n",
                   op == OSPKG_OP_UPGRADE ? "upgraded" : "installed",
                   e->name, e->version_str);
        }
        if (rc == OSPKG_OK && retired_count > 0) {
            for (size_t ri = 0; ri < retired_count && rc == OSPKG_OK; ri++) {
                rc = retire_replaced_package(ctx, retired_pkgs[ri], db);
            }
            if (rc == OSPKG_OK) {
                retire_pending_clear(ctx);
            }
        }
        if (rc == OSPKG_OK && batch_reboot_required && !ospkg_is_offline_root(ctx)) {
            printf("ospkg: reboot required to activate updated system packages (run 'reboot')\n");
        }
    }

    (void)verified;
    for (size_t i = 0; i < plan_count; i++) {
        ospkg_file_list_free(&fls[i]);
    }
    free(retired_pkgs);
    free(order);
    free(paths);
    free(infos);
    free(fls);
    return rc;
}


/* ---- v2 remove / purge and autoremove ---- */

static int remove_legacy_dry_preview(const ospkg_ctx_t *ctx, const char *name,
                                     const ospkg_db_t *db)
{
    const ospkg_db_entry_t *ent = ospkg_db_find_const(db, name);
    if (!ent) {
        fprintf(stderr, "ospkg: package '%s' is not installed\n", name);
        return OSPKG_ERR_IO;
    }
    if (!ctx->force) {
        if (strcmp(name, "libc") == 0 ||
            ent->type == OSPKG_TYPE_KERNEL || ent->type == OSPKG_TYPE_BOOT) {
            fprintf(stderr, "ospkg: refusing to remove protected package '%s' without --force\n",
                    name);
            return OSPKG_ERR_IO;
        }
        for (size_t i = 0; i < db->count; i++) {
            if (strcmp(db->entries[i].name, name) == 0) continue;
            for (size_t d = 0; d < db->entries[i].dep_count; d++) {
                if (strcmp(db->entries[i].deps[d].name, name) == 0) {
                    fprintf(stderr, "ospkg: cannot remove '%s': required by '%s'\n",
                            name, db->entries[i].name);
                    return OSPKG_ERR_IO;
                }
            }
        }
    }
    char fl_path[OSPKG_MAX_PATH];
    ospkg_file_list_t fl;
    memset(&fl, 0, sizeof(fl));
    if (make_files_list_path(ctx, name, fl_path, sizeof(fl_path)) != 0 ||
        ospkg_files_list_load(fl_path, &fl) != 0) {
        return OSPKG_ERR_IO;
    }
    printf("dry-run: remove %s %s\n", name, ent->version_str);
    uint64_t freed = 0;
    for (size_t i = 0; i < fl.count; i++) {
        char dst[OSPKG_MAX_PATH];
        if (ospkg_join_root(ctx, fl.entries[i].path, dst, sizeof(dst)) != 0) continue;
        struct stat st;
        if (lstat(dst, &st) == 0) freed += (uint64_t)st.st_size;
        printf("dry-run: delete %s\n", fl.entries[i].path);
    }
    printf("dry-run: freed-bytes %llu\n", (unsigned long long)freed);
    ospkg_file_list_free(&fl);
    return OSPKG_OK;
}

int ospkg_apply_remove_ex(const ospkg_ctx_t *ctx, const char *name,
                          ospkg_db_t *db, bool purge, bool dry_run)
{
    if (!ctx || !name || !db) return OSPKG_ERR_IO;
    const ospkg_db_entry_t *ent = ospkg_db_find_const(db, name);
    bool is_v2 = (db->format == 2) || (ent && ent->format == 2);
    if (!is_v2) {
        if (dry_run) return remove_legacy_dry_preview(ctx, name, db);
        return apply_remove_legacy(ctx, name, db);
    }
    if (strcmp(ent ? ent->disposition : "", "protected") == 0 ||
        (ent && (ent->type == OSPKG_TYPE_KERNEL || ent->type == OSPKG_TYPE_BOOT)) ||
        strcmp(name, "libc") == 0) {
        fprintf(stderr, "ospkg: refusing to remove protected package '%s'\n", name);
        return OSPKG_ERR_IO;
    }
    if (!ent && !purge) {
        fprintf(stderr, "ospkg: package '%s' is not installed\n", name);
        return OSPKG_ERR_IO;
    }
    if (ent) {
        for (size_t i = 0; i < db->count; i++) {
            const ospkg_db_entry_t *other = &db->entries[i];
            if (strcmp(other->name, name) == 0) continue;
            for (size_t d = 0; d < other->dep_count; d++) {
                if (strcmp(other->deps[d].name, name) == 0) {
                    fprintf(stderr,
                            "ospkg: cannot remove '%s': required by '%s' (%s -> %s)\n",
                            name, other->name, other->name, name);
                    return OSPKG_ERR_IO;
                }
            }
        }
    }

    char fl_path[OSPKG_MAX_PATH];
    if (make_files_list_path(ctx, name, fl_path, sizeof(fl_path)) != 0) {
        return OSPKG_ERR_IO;
    }
    ospkg_file_list_t fl;
    memset(&fl, 0, sizeof(fl));
    struct stat flst;
    bool fl_exists = (lstat(fl_path, &flst) == 0);
    if (fl_exists) {
        if (ospkg_files_list_load(fl_path, &fl) != 0) {
            fprintf(stderr, "ospkg: invalid file list for '%s'\n", name);
            return OSPKG_ERR_VERIFY;
        }
    } else {
        if (ent) {
            fprintf(stderr, "ospkg: installed package %s has no file list\n", name);
            return OSPKG_ERR_VERIFY;
        }
        fprintf(stderr, "ospkg: package '%s' is not installed\n", name);
        return OSPKG_ERR_IO;
    }
    if (fl.format != 2) {
        ospkg_file_list_free(&fl);
        return OSPKG_ERR_VERIFY;
    }
    for (size_t i = 0; i < fl.count; i++) {
        if (fl.entries[i].kind == OSPKG_NODE_FILE &&
            strcmp(fl.entries[i].disposition, "protected") == 0) {
            fprintf(stderr, "ospkg: refusing to remove protected file '%s' from '%s'\n",
                    fl.entries[i].path, name);
            ospkg_file_list_free(&fl);
            return OSPKG_ERR_IO;
        }
    }

    ospkg_file_list_t delete_fl, residue_fl, backup_manifest;
    memset(&delete_fl, 0, sizeof(delete_fl));
    memset(&residue_fl, 0, sizeof(residue_fl));
    memset(&backup_manifest, 0, sizeof(backup_manifest));
    delete_fl.format = 2;
    snprintf(delete_fl.owner, sizeof(delete_fl.owner), "%s", name);
    residue_fl.format = 2;
    snprintf(residue_fl.owner, sizeof(residue_fl.owner), "%s", name);

    int rc = OSPKG_ERR_VERIFY;
    for (size_t i = 0; i < fl.count; i++) {
        const ospkg_file_entry_t *e = &fl.entries[i];
        bool is_cfg = (e->kind == OSPKG_NODE_FILE &&
                       strcmp(e->disposition, "config") == 0);
        char dst[OSPKG_MAX_PATH];
        if (ospkg_join_root(ctx, e->path, dst, sizeof(dst)) != 0) {
            rc = OSPKG_ERR_IO;
            goto remove_done;
        }
        if (is_cfg && !purge) {
            if (ospkg_file_list_push_node(&residue_fl, e) != 0) {
                rc = OSPKG_ERR_IO;
                goto remove_done;
            }
            continue;
        }
        struct stat st;
        if (lstat(dst, &st) != 0) {
            if (errno == ENOENT) continue;
            rc = OSPKG_ERR_IO;
            goto remove_done;
        }
        if (S_ISDIR(st.st_mode)) {
            fprintf(stderr, "ospkg: refusing to remove directory path: %s\n", e->path);
            goto remove_done;
        }
        if (is_cfg) {
            bool modified = true;
            if (S_ISREG(st.st_mode)) {
                char sha[OSPKG_MAX_SHA256];
                const char *base = e->sha256;
                if (e->config_baseline[0] && strcmp(e->config_baseline, "-") != 0) {
                    base = e->config_baseline;
                }
                if (ospkg_sha256_file(dst, sha) == 0 &&
                    strcmp(sha, base) == 0) {
                    modified = false;
                }
            }
            if (modified && !ctx->force) {
                fprintf(stderr,
                        "ospkg: refusing to purge locally modified configuration %s "
                        "(use --force to confirm per-item deletion)\n", e->path);
                goto remove_done;
            }
        } else if (e->kind == OSPKG_NODE_SYMLINK) {
            bool same = false;
            if (S_ISLNK(st.st_mode)) {
                char cur[OSPKG_MAX_SYMLINK_TARGET];
                ssize_t rl = readlink(dst, cur, sizeof(cur) - 1);
                if (rl >= 0) {
                    cur[rl] = '\0';
                    same = (strcmp(cur, e->target) == 0);
                }
            }
            if (!same && !ctx->force) {
                fprintf(stderr, "ospkg: managed symlink modified locally: %s\n", e->path);
                goto remove_done;
            }
        } else {
            bool same = false;
            if (S_ISREG(st.st_mode)) {
                char sha[OSPKG_MAX_SHA256];
                if (ospkg_sha256_file(dst, sha) == 0 &&
                    strcmp(sha, e->sha256) == 0) {
                    same = true;
                }
            }
            if (!same && !ctx->force) {
                fprintf(stderr, "ospkg: refusing to remove locally modified managed file %s\n",
                        e->path);
                goto remove_done;
            }
        }
        if (ospkg_file_list_push_node(&delete_fl, e) != 0) {
            rc = OSPKG_ERR_IO;
            goto remove_done;
        }
    }

    if (dry_run) {
        uint64_t freed = 0;
        printf("dry-run: %s %s %s\n", purge ? "purge" : "remove",
               name, ent ? ent->version_str : "(config residue)");
        for (size_t i = 0; i < residue_fl.count; i++) {
            char dst[OSPKG_MAX_PATH];
            struct stat st;
            if (ospkg_join_root(ctx, residue_fl.entries[i].path, dst, sizeof(dst)) == 0 &&
                lstat(dst, &st) == 0) {
                printf("dry-run: keep-config %s\n", residue_fl.entries[i].path);
            }
        }
        for (size_t i = 0; i < delete_fl.count; i++) {
            char dst[OSPKG_MAX_PATH];
            struct stat st;
            if (ospkg_join_root(ctx, delete_fl.entries[i].path, dst, sizeof(dst)) == 0 &&
                lstat(dst, &st) == 0 && S_ISREG(st.st_mode)) {
                freed += (uint64_t)st.st_size;
            }
            bool is_cfg = (delete_fl.entries[i].kind == OSPKG_NODE_FILE &&
                           strcmp(delete_fl.entries[i].disposition, "config") == 0);
            printf("dry-run: %s %s\n", is_cfg ? "purge-config" : "delete",
                   delete_fl.entries[i].path);
        }
        printf("dry-run: freed-bytes %llu\n", (unsigned long long)freed);
        rc = OSPKG_OK;
        goto remove_done;
    }
    if (v2_reboot_pending_active(ctx)) {
        fprintf(stderr, "ospkg: reboot pending; refusing v2 write transaction\n");
        rc = OSPKG_ERR_IO;
        goto remove_done;
    }

    ospkg_txn_t txn;
    memset(&txn, 0, sizeof(txn));
    snprintf(txn.txn_id, sizeof(txn.txn_id), "%llu-%ld",
             (unsigned long long)time(NULL), (long)getpid());
    txn.op = purge ? OSPKG_OP_PURGE : OSPKG_OP_REMOVE;
    txn.state = OSPKG_STATE_BACKUP;
    snprintf(txn.name, sizeof(txn.name), "%s", name);
    snprintf(txn.target_version, sizeof(txn.target_version), "%s", "-");
    snprintf(txn.prev_version, sizeof(txn.prev_version), "%s",
             ent ? ent->version_str : "-");
    txn.type = ent ? ent->type : OSPKG_TYPE_USER;
    snprintf(txn.pkg_sha256, sizeof(txn.pkg_sha256), "%s",
             ent ? ent->sha256 : "-");
    txn.backup_manifest = 1;
    if (ospkg_txn_save(ctx, &txn) != 0) {
        rc = OSPKG_ERR_IO;
        goto remove_done;
    }

    char btmp_dir[OSPKG_MAX_PATH], bprev_dir[OSPKG_MAX_PATH], bold_dir[OSPKG_MAX_PATH];
    if (make_backup_dir(ctx, name, "prev.tmp", btmp_dir, sizeof(btmp_dir)) != 0 ||
        make_backup_dir(ctx, name, "prev", bprev_dir, sizeof(bprev_dir)) != 0 ||
        make_backup_dir(ctx, name, "prev.old", bold_dir, sizeof(bold_dir)) != 0) {
        (void)do_abort_cleanup(ctx, &txn);
        rc = OSPKG_ERR_IO;
        goto remove_done;
    }
    (void)ospkg_rm_rf(btmp_dir);
    if (ospkg_mkdir_p(btmp_dir, 0755) != 0) {
        (void)do_abort_cleanup(ctx, &txn);
        rc = OSPKG_ERR_IO;
        goto remove_done;
    }

    char p_pkgprev[OSPKG_MAX_PATH], p_flprev[OSPKG_MAX_PATH], p_added[OSPKG_MAX_PATH];
    snprintf(p_pkgprev, sizeof(p_pkgprev), "%s/PKGINFO.prev", btmp_dir);
    snprintf(p_flprev, sizeof(p_flprev), "%s/files.prev.list", btmp_dir);
    snprintf(p_added, sizeof(p_added), "%s/added.list", btmp_dir);
    if (ent) {
        char dbline[OSPKG_INDEX_MAX_LINE + 2];
        if (ospkg_db_format_entry(ent, dbline, sizeof(dbline) - 1) != 0) {
            (void)do_abort_cleanup(ctx, &txn);
            rc = OSPKG_ERR_IO;
            goto remove_done;
        }
        size_t dl = strlen(dbline);
        dbline[dl++] = '\n';
        if (ospkg_write_file_atomic(p_pkgprev, dbline, dl, 0644) != 0) {
            (void)do_abort_cleanup(ctx, &txn);
            rc = OSPKG_ERR_IO;
            goto remove_done;
        }
    } else if (ospkg_write_file_atomic(p_pkgprev, "NONE\n", 5, 0644) != 0) {
        (void)do_abort_cleanup(ctx, &txn);
        rc = OSPKG_ERR_IO;
        goto remove_done;
    }
    if (ospkg_files_list_save(p_flprev, &fl) != 0 ||
        ospkg_write_file_atomic(p_added, "", 0, 0644) != 0 ||
        pkg_meta_backup(ctx, name, btmp_dir) != 0) {
        (void)do_abort_cleanup(ctx, &txn);
        rc = OSPKG_ERR_IO;
        goto remove_done;
    }
    char remove_progress_label[96];
    snprintf(remove_progress_label, sizeof(remove_progress_label),
             "backing up %s", name);
    for (size_t i = 0; i < delete_fl.count; i++) {
        ospkg_progress_work(remove_progress_label, i + 1, delete_fl.count);
        char dst[OSPKG_MAX_PATH];
        if (ospkg_join_root(ctx, delete_fl.entries[i].path, dst, sizeof(dst)) != 0) {
            (void)do_abort_cleanup(ctx, &txn);
            rc = OSPKG_ERR_IO;
            goto remove_done;
        }
        if (backup_node_for_rollback(dst, &delete_fl.entries[i], btmp_dir, &backup_manifest) != 0) {
            (void)do_abort_cleanup(ctx, &txn);
            rc = OSPKG_ERR_IO;
            goto remove_done;
        }
    }
    if (write_backup_snapshot_meta(btmp_dir, txn.txn_id, &backup_manifest) != 0) {
        (void)do_abort_cleanup(ctx, &txn);
        rc = OSPKG_ERR_IO;
        goto remove_done;
    }
    (void)ospkg_fsync_dir(btmp_dir);
    ospkg_maybe_fail("BACKUP_PRE_SWAP");
    (void)ospkg_rm_rf(bold_dir);
    struct stat st_prev;
    if (stat(bprev_dir, &st_prev) == 0) {
        if (rename(bprev_dir, bold_dir) != 0) {
            (void)do_abort_cleanup(ctx, &txn);
            rc = OSPKG_ERR_IO;
            goto remove_done;
        }
    }
    if (rename(btmp_dir, bprev_dir) != 0) {
        (void)rename(bold_dir, bprev_dir);
        (void)do_abort_cleanup(ctx, &txn);
        rc = OSPKG_ERR_IO;
        goto remove_done;
    }
    ospkg_maybe_fail("BACKUP_POST_SWAP");

    txn.state = OSPKG_STATE_COMMIT;
    if (ospkg_txn_save(ctx, &txn) != 0) {
        rc = do_rollback_apply(ctx, &txn);
        rc = (rc == OSPKG_OK) ? OSPKG_ERR_IO : OSPKG_ERR_RECOVER;
        goto remove_done;
    }
    snprintf(remove_progress_label, sizeof(remove_progress_label),
             "removing %s", name);
    for (size_t i = 0; i < delete_fl.count; i++) {
        ospkg_progress_work(remove_progress_label, i + 1, delete_fl.count);
        char dst[OSPKG_MAX_PATH];
        if (ospkg_join_root(ctx, delete_fl.entries[i].path, dst, sizeof(dst)) != 0) {
            rc = OSPKG_ERR_IO;
            int rr = do_rollback_apply(ctx, &txn);
            rc = (rr == OSPKG_OK) ? rc : OSPKG_ERR_RECOVER;
            goto remove_done;
        }
        if (unlink(dst) != 0 && errno != ENOENT) {
            rc = OSPKG_ERR_IO;
            int rr = do_rollback_apply(ctx, &txn);
            rc = (rr == OSPKG_OK) ? rc : OSPKG_ERR_RECOVER;
            goto remove_done;
        }
        prune_empty_parent_dirs(ctx, delete_fl.entries[i].path);
        if (i == 0) ospkg_maybe_fail("COMMIT_MID");
    }
    if (purge) {
        (void)unlink(fl_path);
    } else if (residue_fl.count > 0) {
        if (ospkg_files_list_save(fl_path, &residue_fl) != 0) {
            rc = OSPKG_ERR_IO;
            int rr = do_rollback_apply(ctx, &txn);
            rc = (rr == OSPKG_OK) ? rc : OSPKG_ERR_RECOVER;
            goto remove_done;
        }
    } else {
        (void)unlink(fl_path);
    }
    pkg_meta_remove(ctx, name);
    txn.commit_db_changed = 0;
    txn.commit_db_sha256[0] = '\0';
    if (ent) {
        (void)ospkg_db_remove(db, name);
        if (ospkg_db_content_sha256(ctx, db, txn.commit_db_sha256) != 0) {
            rc = OSPKG_ERR_IO;
            int rr = do_rollback_apply(ctx, &txn);
            rc = (rr == OSPKG_OK) ? rc : OSPKG_ERR_RECOVER;
            goto remove_done;
        }
        txn.commit_db_changed = 1;
    }
    txn.post_commit_links = 1;
    txn.reboot_required = 0;
    if (ospkg_txn_save(ctx, &txn) != 0) {
        rc = OSPKG_ERR_IO;
        int rr = do_rollback_apply(ctx, &txn);
        rc = (rr == OSPKG_OK) ? rc : OSPKG_ERR_RECOVER;
        goto remove_done;
    }
    if (ent) {
        if (ospkg_db_save(ctx, db) != 0) {
            rc = OSPKG_ERR_IO;
            int rr = do_rollback_apply(ctx, &txn);
            rc = (rr == OSPKG_OK) ? rc : OSPKG_ERR_RECOVER;
            goto remove_done;
        }
        ospkg_maybe_fail("DB_PUBLISHED");
    }
    rc = do_finish_commit(ctx, &txn);

remove_done:
    ospkg_progress_clear();
    ospkg_file_list_free(&delete_fl);
    ospkg_file_list_free(&residue_fl);
    ospkg_file_list_free(&backup_manifest);
    ospkg_file_list_free(&fl);
    return rc;
}

int ospkg_apply_remove(const ospkg_ctx_t *ctx, const char *name, ospkg_db_t *db)
{
    return ospkg_apply_remove_ex(ctx, name, db, false, ctx ? ctx->dry_run : false);
}

int ospkg_apply_autoremove(const ospkg_ctx_t *ctx, ospkg_db_t *db, bool dry_run)
{
    if (!ctx || !db) return OSPKG_ERR_IO;
    if (db->count == 0) {
        printf("ospkg: no packages installed\n");
        return OSPKG_OK;
    }
    bool *reachable = (bool *)calloc(db->count, sizeof(bool));
    int *queue = (int *)malloc(db->count * sizeof(int));
    size_t *cand = (size_t *)malloc(db->count * sizeof(size_t));
    bool *taken = (bool *)calloc(db->count, sizeof(bool));
    size_t *order = (size_t *)malloc(db->count * sizeof(size_t));
    if (!reachable || !queue || !cand || !taken || !order) {
        free(reachable); free(queue); free(cand); free(taken); free(order);
        return OSPKG_ERR_IO;
    }
    size_t qh = 0, qt = 0;
    for (size_t i = 0; i < db->count; i++) {
        const char *disp = db->entries[i].disposition;
        if (!disp[0] || strcmp(disp, "dependency") != 0) {
            reachable[i] = true;
            queue[qt++] = (int)i;
        }
    }
    while (qh < qt) {
        int idx = queue[qh++];
        const ospkg_db_entry_t *e = &db->entries[idx];
        for (size_t d = 0; d < e->dep_count; d++) {
            for (size_t j = 0; j < db->count; j++) {
                if (strcmp(db->entries[j].name, e->deps[d].name) == 0) {
                    if (!reachable[j]) {
                        reachable[j] = true;
                        queue[qt++] = (int)j;
                    }
                    break;
                }
            }
        }
    }
    size_t cand_n = 0;
    for (size_t i = 0; i < db->count; i++) {
        if (!reachable[i]) cand[cand_n++] = i;
    }
    if (cand_n == 0) {
        printf("ospkg: no unused automatic dependencies\n");
        free(reachable); free(queue); free(cand); free(taken); free(order);
        return OSPKG_OK;
    }
    /* Leaf-first order among candidates. */
    size_t order_n = 0;
    while (order_n < cand_n) {
        size_t pick = cand_n;
        for (size_t ci = 0; ci < cand_n; ci++) {
            size_t i = cand[ci];
            if (taken[i]) continue;
            bool reused = false;
            for (size_t cj = 0; cj < cand_n; cj++) {
                size_t j = cand[cj];
                if (taken[j] || j == i) continue;
                const ospkg_db_entry_t *other = &db->entries[j];
                for (size_t d = 0; d < other->dep_count; d++) {
                    if (strcmp(other->deps[d].name, db->entries[i].name) == 0) {
                        reused = true;
                        break;
                    }
                }
                if (reused) break;
            }
            if (!reused) { pick = i; break; }
        }
        if (pick == cand_n) {
            for (size_t ci = 0; ci < cand_n; ci++) {
                if (!taken[cand[ci]]) { pick = cand[ci]; break; }
            }
        }
        taken[pick] = true;
        order[order_n++] = pick;
    }

    int rc = OSPKG_OK;
    if (dry_run) {
        ospkg_db_t sim;
        sim = *db;
        sim.entries = (ospkg_db_entry_t *)malloc(db->count * sizeof(ospkg_db_entry_t));
        if (!sim.entries) {
            rc = OSPKG_ERR_IO;
        } else {
            memcpy(sim.entries, db->entries, db->count * sizeof(ospkg_db_entry_t));
            sim.cap = db->count;
            printf("dry-run: autoremove %zu package(s)\n", cand_n);
            for (size_t k = 0; k < order_n && rc == OSPKG_OK; k++) {
                const char *nm = db->entries[order[k]].name;
                rc = ospkg_apply_remove_ex(ctx, nm, &sim, false, true);
                if (rc == OSPKG_OK) (void)ospkg_db_remove(&sim, nm);
            }
            free(sim.entries);
        }
    } else {
        for (size_t k = 0; k < order_n; k++) {
            const char *nm = db->entries[order[k]].name;
            rc = ospkg_apply_remove_ex(ctx, nm, db, false, false);
            if (rc != OSPKG_OK) {
                fprintf(stderr, "ospkg: autoremove failed on '%s'\n", nm);
                break;
            }
            printf("ospkg: removed %s\n", nm);
        }
    }
    free(reachable);
    free(queue);
    free(cand);
    free(taken);
    free(order);
    return rc;
}
