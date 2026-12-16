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

static int do_abort_cleanup(const ospkg_ctx_t *ctx, const ospkg_txn_t *txn)
{
    /* If BACKUP crashed mid-swap (.prev.old exists and .prev missing), restore .prev */
    char prev_dir[OSPKG_MAX_PATH], old_dir[OSPKG_MAX_PATH], tmp_dir[OSPKG_MAX_PATH];
    if (make_backup_dir(ctx, txn->name, "prev", prev_dir, sizeof(prev_dir)) == 0 &&
        make_backup_dir(ctx, txn->name, "prev.old", old_dir, sizeof(old_dir)) == 0 &&
        make_backup_dir(ctx, txn->name, "prev.tmp", tmp_dir, sizeof(tmp_dir)) == 0) {
        struct stat st_prev, st_old;
        if (stat(old_dir, &st_old) == 0 && stat(prev_dir, &st_prev) != 0) {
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
        return OSPKG_ERR_RECOVER;
    }
    return OSPKG_OK;
}

static int do_cleanup(const ospkg_ctx_t *ctx, const ospkg_txn_t *txn)
{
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

    if (txn->op == OSPKG_OP_ROLLBACK) {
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
        return OSPKG_ERR_RECOVER;
    }
    return OSPKG_OK;
}

/* ---- Idempotent ROLLBACK_APPLY (used by crash recovery and ospkg rollback) ---- */

static int do_rollback_apply(const ospkg_ctx_t *ctx, ospkg_txn_t *txn)
{
    bool is_boot = (txn->type == OSPKG_TYPE_KERNEL || txn->type == OSPKG_TYPE_BOOT);

    txn->state = OSPKG_STATE_ROLLBACK_APPLY;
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
                struct stat bst;
                if (stat(bak_file, &bst) != 0) {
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
        (void)unlink(fl_path);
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

    if (ospkg_db_save(ctx, &db) != 0) {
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

int ospkg_recover(const ospkg_ctx_t *ctx)
{
    if (!ospkg_txn_exists(ctx)) {
        return OSPKG_OK;
    }
    ospkg_txn_t txn;
    if (ospkg_txn_load(ctx, &txn) != 0) {
        fprintf(stderr, "ospkg: corrupted txn.log\n");
        return OSPKG_ERR_RECOVER;
    }

    fprintf(stderr, "ospkg: recovering incomplete transaction %s (op=%s, pkg=%s, state=%s)\n",
            txn.txn_id, ospkg_op_to_str(txn.op), txn.name, ospkg_state_to_str(txn.state));

    switch (txn.state) {
    case OSPKG_STATE_DOWNLOAD:
    case OSPKG_STATE_VERIFY:
    case OSPKG_STATE_STAGE:
    case OSPKG_STATE_BACKUP:
        return do_abort_cleanup(ctx, &txn);
    case OSPKG_STATE_COMMIT:
    case OSPKG_STATE_ROLLBACK_APPLY:
        return do_rollback_apply(ctx, &txn);
    case OSPKG_STATE_CLEANUP:
        return do_cleanup(ctx, &txn);
    default:
        return OSPKG_ERR_RECOVER;
    }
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

/* ---- Install / Upgrade ---- */

int ospkg_apply_package(const ospkg_ctx_t *ctx,
                        const char *repo_url,
                        const ospkg_index_entry_t *entry,
                        ospkg_db_t *db,
                        ospkg_op_t op)
{
    bool is_boot = (entry->type == OSPKG_TYPE_KERNEL || entry->type == OSPKG_TYPE_BOOT);

    /* Platform pre-check before download */
    if (strcmp(entry->platform, "any") != 0) {
        if (!ctx->has_platform || strcmp(entry->platform, ctx->platform) != 0) {
            fprintf(stderr, "ospkg: package %s requires platform '%s' (host is '%s')\n",
                    entry->name, entry->platform,
                    ctx->has_platform ? ctx->platform : "<unknown>");
            return OSPKG_ERR_VERIFY;
        }
    }

    /* Reboot-pending guard for kernel/boot */
    if (is_boot && !ctx->force) {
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

    if (ospkg_txn_save(ctx, &txn) != 0) {
        return OSPKG_ERR_IO;
    }

    /* ---- [DOWNLOAD] ---- */
    char url[OSPKG_MAX_URL + OSPKG_MAX_PATH];
    snprintf(url, sizeof(url), "%s/%s/%s", repo_url, ctx->arch, entry->filename);
    char pkg_path[OSPKG_MAX_PATH];
    if (make_cache_pkg_path(ctx, entry->name, entry->version_str,
                            pkg_archive_suffix(entry->filename),
                            pkg_path, sizeof(pkg_path)) != 0) {
        (void)do_abort_cleanup(ctx, &txn);
        return OSPKG_ERR_IO;
    }

    int rc = ospkg_fetch_url(url, pkg_path, entry->size);
    if (rc != OSPKG_OK) {
        fprintf(stderr, "ospkg: download failed for %s (%s)\n", entry->name, url);
        (void)do_abort_cleanup(ctx, &txn);
        return rc;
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
    rc = ospkg_verify_and_stage_pkg(ctx, pkg_path, entry, stage_dir,
                                    &info, &new_files, &unpacked_bytes);
    if (rc != OSPKG_OK) {
        (void)do_abort_cleanup(ctx, &txn);
        return rc;
    }

    /* Cross-package file ownership & disk lstat conflict checks */
    rc = ospkg_check_file_conflicts(ctx, entry->name, &new_files);
    if (rc == OSPKG_OK) {
        rc = ospkg_check_disk_conflicts(ctx, &new_files);
    }
    if (rc != OSPKG_OK) {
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

    char btmp_dir[OSPKG_MAX_PATH], bprev_dir[OSPKG_MAX_PATH], bold_dir[OSPKG_MAX_PATH];
    if (make_backup_dir(ctx, entry->name, "prev.tmp", btmp_dir, sizeof(btmp_dir)) != 0 ||
        make_backup_dir(ctx, entry->name, "prev", bprev_dir, sizeof(bprev_dir)) != 0 ||
        make_backup_dir(ctx, entry->name, "prev.old", bold_dir, sizeof(bold_dir)) != 0) {
        ospkg_file_list_free(&prev_files);
        ospkg_file_list_free(&new_files);
        (void)do_abort_cleanup(ctx, &txn);
        return OSPKG_ERR_IO;
    }

    (void)ospkg_rm_rf(btmp_dir);
    if (ospkg_mkdir_p(btmp_dir, 0755) != 0) {
        ospkg_file_list_free(&prev_files);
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
            ospkg_file_list_free(&prev_files);
            ospkg_file_list_free(&new_files);
            (void)do_abort_cleanup(ctx, &txn);
            return OSPKG_ERR_IO;
        }
        size_t dl = strlen(dbline);
        dbline[dl++] = '\n';
        if (ospkg_write_file_atomic(p_pkgprev, dbline, dl, 0644) != 0) {
            ospkg_file_list_free(&prev_files);
            ospkg_file_list_free(&new_files);
            (void)do_abort_cleanup(ctx, &txn);
            return OSPKG_ERR_IO;
        }
    } else {
        if (ospkg_write_file_atomic(p_pkgprev, "NONE\n", 5, 0644) != 0) {
            ospkg_file_list_free(&prev_files);
            ospkg_file_list_free(&new_files);
            (void)do_abort_cleanup(ctx, &txn);
            return OSPKG_ERR_IO;
        }
    }
    if (ospkg_files_list_save(p_flprev, &prev_files) != 0) {
        ospkg_file_list_free(&prev_files);
        ospkg_file_list_free(&new_files);
        (void)do_abort_cleanup(ctx, &txn);
        return OSPKG_ERR_IO;
    }

    /* Compute added.list, removed.list, and back up existing files */
    ospkg_file_list_t added_list, removed_list, boot_baks;
    memset(&added_list, 0, sizeof(added_list));
    memset(&removed_list, 0, sizeof(removed_list));
    memset(&boot_baks, 0, sizeof(boot_baks));

    for (size_t i = 0; i < new_files.count; i++) {
        char dst[OSPKG_MAX_PATH];
        if (ospkg_join_root(ctx, new_files.entries[i].path, dst, sizeof(dst)) != 0) {
            goto backup_fail;
        }
        struct stat st;
        if (lstat(dst, &st) != 0) {
            if (errno == ENOENT) {
                if (ospkg_file_list_push(&added_list, new_files.entries[i].path, NULL, 0644, 0) != 0) {
                    goto backup_fail;
                }
                continue;
            }
            goto backup_fail;
        }
        /* File exists on disk: back it up */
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
                ospkg_file_list_push(&boot_baks, new_files.entries[i].path, bsha, 0644, 0) != 0) {
                goto backup_fail;
            }
        } else {
            char bak_dst[OSPKG_MAX_PATH];
            if (snprintf(bak_dst, sizeof(bak_dst), "%s/rootfs%s",
                         btmp_dir, new_files.entries[i].path) >= (int)sizeof(bak_dst)) {
                goto backup_fail;
            }
            if (ensure_parent_dir(bak_dst) != 0 ||
                ospkg_copy_file(dst, bak_dst, (st.st_mode & 0755u) | 0600u) != 0) {
                goto backup_fail;
            }
        }
    }

    /* Files present in prev_files but absent in new_files -> removed.list + backup */
    for (size_t i = 0; i < prev_files.count; i++) {
        if (file_list_contains(&new_files, prev_files.entries[i].path, NULL)) {
            continue;
        }
        if (ospkg_file_list_push(&removed_list, prev_files.entries[i].path, NULL, 0644, 0) != 0) {
            goto backup_fail;
        }
        char dst[OSPKG_MAX_PATH];
        if (ospkg_join_root(ctx, prev_files.entries[i].path, dst, sizeof(dst)) != 0) {
            goto backup_fail;
        }
        struct stat st;
        if (lstat(dst, &st) != 0) {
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
                ospkg_file_list_push(&boot_baks, prev_files.entries[i].path, bsha, 0644, 0) != 0) {
                goto backup_fail;
            }
        } else {
            char bak_dst[OSPKG_MAX_PATH];
            if (snprintf(bak_dst, sizeof(bak_dst), "%s/rootfs%s",
                         btmp_dir, prev_files.entries[i].path) >= (int)sizeof(bak_dst)) {
                goto backup_fail;
            }
            if (ensure_parent_dir(bak_dst) != 0 ||
                ospkg_copy_file(dst, bak_dst, (st.st_mode & 0755u) | 0600u) != 0) {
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
    for (int pass = 0; pass < (is_libc ? 2 : 1); pass++) {
        for (size_t i = 0; i < new_files.count; i++) {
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

            if (is_boot) {
                if (atomic_install_boot_file(src, dst, fe->sha256, fe->mode) != 0) {
                    goto commit_fail;
                }
            } else if (entry->type == OSPKG_TYPE_CONFIG && !ctx->force) {
                const ospkg_file_entry_t *old_fe = NULL;
                struct stat st;
                if (file_list_contains(&prev_files, fe->path, &old_fe) &&
                    lstat(dst, &st) == 0 && S_ISREG(st.st_mode)) {
                    char disk_sha[OSPKG_MAX_SHA256];
                    if (ospkg_sha256_file(dst, disk_sha) == 0 &&
                        strcmp(disk_sha, old_fe->sha256) != 0) {
                        /* User modified config locally: write .ospkg.new */
                        char hint[OSPKG_MAX_PATH];
                        if (snprintf(hint, sizeof(hint), "%s.ospkg.new", dst) >= (int)sizeof(hint)) {
                            goto commit_fail;
                        }
                        if (atomic_install_ext2_file(src, hint, fe->mode) != 0) {
                            goto commit_fail;
                        }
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

    /* Update files/<name>.list and installed.db */
    if (ospkg_files_list_save(prev_fl_path, &new_files) != 0) {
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

    if (ospkg_db_upsert(db, &new_db_ent) != 0 || ospkg_db_save(ctx, db) != 0) {
        goto commit_fail;
    }

    if (is_boot || info.reboot_required) {
        (void)ospkg_reboot_pending_write(ctx);
    }

    ospkg_file_list_free(&added_list);
    ospkg_file_list_free(&removed_list);
    ospkg_file_list_free(&boot_baks);
    ospkg_file_list_free(&prev_files);
    ospkg_file_list_free(&new_files);

    /* ---- [CLEANUP] ---- */
    txn.state = OSPKG_STATE_CLEANUP;
    if (ospkg_txn_save(ctx, &txn) != 0) {
        return OSPKG_ERR_RECOVER;
    }
    return do_cleanup(ctx, &txn);

backup_fail:
    ospkg_file_list_free(&added_list);
    ospkg_file_list_free(&removed_list);
    ospkg_file_list_free(&boot_baks);
    ospkg_file_list_free(&prev_files);
    ospkg_file_list_free(&new_files);
    (void)do_abort_cleanup(ctx, &txn);
    return OSPKG_ERR_IO;

commit_fail:
    ospkg_file_list_free(&added_list);
    ospkg_file_list_free(&removed_list);
    ospkg_file_list_free(&boot_baks);
    ospkg_file_list_free(&prev_files);
    ospkg_file_list_free(&new_files);
    fprintf(stderr, "ospkg: commit failed for %s; rolling back\n", entry->name);
    int rrc = do_rollback_apply(ctx, &txn);
    return (rrc == OSPKG_OK) ? OSPKG_ERR_IO : OSPKG_ERR_RECOVER;
}

/* ---- Remove ---- */

int ospkg_apply_remove(const ospkg_ctx_t *ctx, const char *name, ospkg_db_t *db)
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

    if (ospkg_txn_save(ctx, &txn) != 0) {
        return OSPKG_ERR_IO;
    }

    char fl_path[OSPKG_MAX_PATH];
    ospkg_file_list_t fl;
    memset(&fl, 0, sizeof(fl));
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
        (void)do_abort_cleanup(ctx, &txn);
        return OSPKG_ERR_IO;
    }

    (void)ospkg_rm_rf(btmp_dir);
    if (ospkg_mkdir_p(btmp_dir, 0755) != 0) {
        ospkg_file_list_free(&fl);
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
                         btmp_dir, fl.entries[i].path) < (int)sizeof(bak_dst)) {
                (void)ensure_parent_dir(bak_dst);
                (void)ospkg_copy_file(dst, bak_dst, (st.st_mode & 0755u) | 0600u);
            }
        }
    }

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
    if (ospkg_db_save(ctx, db) != 0) {
        return do_rollback_apply(ctx, &txn);
    }

    txn.state = OSPKG_STATE_CLEANUP;
    (void)ospkg_txn_save(ctx, &txn);
    return do_cleanup(ctx, &txn);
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

    return do_rollback_apply(ctx, &txn);
}
