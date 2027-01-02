#include "ospkg.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static void print_usage(void)
{
    fprintf(stderr,
            "Usage: ospkg [--root <dir>] [--platform <name>] [--repo-conf <path>] [--dev-repo <url>] [--timeout <sec>] [--retries <n>] [--force] [--allow-downgrade] [--dry-run] [--no-time-sync] [--ntp-server <host[:port]>] [-q|--quiet] <command> [args]\n"
            "Options:\n"
            "  -q, --quiet          Disable progress output (auto-off when stderr is not a TTY)\n"
            "Commands:\n"
            "  sync-time            Calibrate system clock via SNTP / HTTP Date\n"
            "  update               Sync remote INDEX.txt\n"
            "  list                 List available and installed packages (read-only)\n"
            "  install <name>...    Install or upgrade package(s) and dependencies\n"
            "  upgrade [name]       Upgrade installed package(s)\n"
            "  rollback <name>      Roll back a package to its previous snapshot\n"
            "  remove <name>        Remove an installed package (keep config residue)\n"
            "  purge <name>         Remove package and its configuration residue\n"
            "  autoremove           Remove unused automatic dependencies\n"
            "  owner <path>         Show file owners (read-only)\n"
            "  files <name>         Show package file list (read-only)\n"
            "  verify               Verify installed files (read-only)\n"
            "  recover              Recover an incomplete transaction\n");
}

static bool upgrade_candidate(const ospkg_index_entry_t *e,
                              const ospkg_db_entry_t *inst,
                              bool dev_repo_mode)
{
    int cmp = ospkg_cmp_ver(&e->version, &inst->version);
    if (cmp > 0) return true;
    if (cmp < 0) return false;
    if (e->format == 2 && inst->format == 2) {
        if (e->revision > inst->revision) return true;
        if (dev_repo_mode && e->revision == inst->revision &&
            e->sha256[0] != '\0' && inst->sha256[0] != '\0' &&
            strcmp(e->sha256, inst->sha256) != 0) {
            return true;
        }
    }
    return false;
}

static int cmd_update(const ospkg_ctx_t *ctx)
{
    if (ctx->dev_repo_mode) {
        ospkg_maybe_sync_clock_for_url(ctx, ctx->dev_repo_url);
        ospkg_index_t didx;
        ospkg_progress_stage("fetching dev-repo index");
        int rc = ospkg_fetch_dev_index(ctx, &didx);
        ospkg_progress_clear();
        if (rc != OSPKG_OK) {
            return rc;
        }
        printf("ospkg: dev-repo index reachable (%zu packages for %s, snapshot %s; not persisted)\n",
               didx.count, ctx->arch, didx.snapshot);
        ospkg_index_free(&didx);
        return OSPKG_OK;
    }
    if (ospkg_repo_conf_exists(ctx)) {
        char repo_url[OSPKG_MAX_URL];
        char channel[16];
        if (ospkg_load_repo_conf(ctx, repo_url, sizeof(repo_url),
                                 channel, sizeof(channel)) == 0) {
            ospkg_maybe_sync_clock_for_url(ctx, repo_url);
        }
        int rc = ospkg_update_signed_repo(ctx);
        if (rc != OSPKG_OK) {
            return rc;
        }
        if (ospkg_load_repo_conf(ctx, repo_url, sizeof(repo_url),
                                 channel, sizeof(channel)) != 0) {
            return OSPKG_ERR_IO;
        }
        ospkg_index_t sidx;
        if (ospkg_load_signed_index(ctx, channel, &sidx) != OSPKG_OK) {
            fprintf(stderr, "ospkg: signed index failed verification after update\n");
            return OSPKG_ERR_VERIFY;
        }
        size_t count = sidx.count;
        char snap[OSPKG_MAX_SNAPSHOT];
        snprintf(snap, sizeof(snap), "%s", sidx.snapshot);
        ospkg_index_free(&sidx);
        printf("ospkg: updated signed index (%zu packages for %s, snapshot %s)\n",
               count, ctx->arch, snap);
        return OSPKG_OK;
    }
    char repo_url[OSPKG_MAX_URL];
    if (ospkg_load_sources_conf(ctx, repo_url, sizeof(repo_url)) != 0) {
        fprintf(stderr, "ospkg: invalid or missing /var/lib/pkg/sources.conf\n");
        return OSPKG_ERR_IO;
    }
    ospkg_maybe_sync_clock_for_url(ctx, repo_url);

    char cache_dir[OSPKG_MAX_PATH];
    if (ospkg_pkg_path(ctx, "cache", cache_dir, sizeof(cache_dir)) != 0 ||
        ospkg_mkdir_p(cache_dir, 0755) != 0) {
        return OSPKG_ERR_IO;
    }

    char url[OSPKG_MAX_URL + 64];
    snprintf(url, sizeof(url), "%s/%s/INDEX.txt", repo_url, ctx->arch);

    char tmp_idx[OSPKG_MAX_PATH], final_idx[OSPKG_MAX_PATH];
    if (ospkg_pkg_path(ctx, "cache/INDEX.txt.new", tmp_idx, sizeof(tmp_idx)) != 0 ||
        ospkg_pkg_path(ctx, "cache/INDEX.txt", final_idx, sizeof(final_idx)) != 0) {
        return OSPKG_ERR_IO;
    }

    ospkg_progress_download_begin("fetching INDEX.txt", 0);
    int rc = ospkg_fetch_url(url, tmp_idx, OSPKG_INDEX_MAX_BYTES);
    if (rc != OSPKG_OK) {
        ospkg_progress_clear();
        fprintf(stderr, "ospkg: failed to fetch %s\n", url);
        return rc;
    }

    ospkg_progress_stage("verifying INDEX.txt");
    char *buf = NULL;
    size_t len = 0;
    if (ospkg_read_file_all(tmp_idx, OSPKG_INDEX_MAX_BYTES, &buf, &len) != 0) {
        ospkg_progress_clear();
        remove(tmp_idx);
        return OSPKG_ERR_IO;
    }

    ospkg_index_t idx;
    if (ospkg_parse_index_buf(buf, len, ctx->arch, &idx) != 0) {
        ospkg_progress_clear();
        free(buf);
        remove(tmp_idx);
        fprintf(stderr, "ospkg: remote INDEX.txt failed validation\n");
        return OSPKG_ERR_VERIFY;
    }
    size_t count = idx.count;
    ospkg_index_free(&idx);
    free(buf);

    if (rename(tmp_idx, final_idx) != 0) {
        ospkg_progress_clear();
        remove(tmp_idx);
        return OSPKG_ERR_IO;
    }
    (void)ospkg_fsync_dir_of(final_idx);
    ospkg_progress_clear();
    printf("ospkg: updated index (%zu packages for %s)\n", count, ctx->arch);
    return OSPKG_OK;
}

static int cmd_list(const ospkg_ctx_t *ctx)
{
    /* Strictly read-only: no lock, no disk writes, warn on pending txn.log */
    if (ospkg_has_incomplete_txn(ctx)) {
        fprintf(stderr, "ospkg: warning: incomplete transaction detected; run 'ospkg recover'\n");
    }

    ospkg_db_t db;
    if (ospkg_db_load(ctx, &db) != 0) {
        fprintf(stderr, "ospkg: failed to read installed.db\n");
        return OSPKG_ERR_IO;
    }

    ospkg_index_t idx;
    bool have_idx = false;
    if (ctx->dev_repo_mode) {
        have_idx = (ospkg_fetch_dev_index(ctx, &idx) == OSPKG_OK);
    } else
#ifdef OSPKG_TEST_LOCAL_REPO
    if (ctx->local_repo_mode) {
        have_idx = (ospkg_load_local_repo_index(ctx, ctx->local_repo, &idx) == 0);
    } else
#endif
    if (ospkg_repo_conf_exists(ctx)) {
        char repo_url[OSPKG_MAX_URL];
        char channel[16];
        have_idx = (ospkg_load_repo_conf(ctx, repo_url, sizeof(repo_url),
                                         channel, sizeof(channel)) == 0 &&
                    ospkg_load_signed_index(ctx, channel, &idx) == OSPKG_OK);
    } else {
        have_idx = (ospkg_load_index(ctx, &idx) == 0);
    }

    ospkg_progress_clear();
    if (have_idx) {
        for (size_t i = 0; i < idx.count; i++) {
            const ospkg_index_entry_t *e = &idx.entries[i];
            const char *chan_plat = ospkg_channel_platform(ctx);
            if (strcmp(e->platform, "any") != 0) {
                if (!ctx->has_platform ||
                    (strcmp(e->platform, ctx->platform) != 0 &&
                     strcmp(e->platform, chan_plat) != 0)) {
                    continue;
                }
            }
            const ospkg_db_entry_t *inst = ospkg_db_find_const(&db, e->name);
            if (!inst) {
                printf("%-20s %-12s %-8s %s\n",
                       e->name, e->version_str, ospkg_type_to_str(e->type), "[available]");
            } else if (upgrade_candidate(e, inst, ctx->dev_repo_mode)) {
                printf("%-20s %-12s %-8s [upgradable: %s -> %s]\n",
                       e->name, inst->version_str, ospkg_type_to_str(e->type),
                       inst->version_str, e->version_str);
            } else {
                printf("%-20s %-12s %-8s [installed]\n",
                       e->name, e->version_str, ospkg_type_to_str(e->type));
            }
        }
    } else {
        for (size_t i = 0; i < db.count; i++) {
            const ospkg_db_entry_t *inst = &db.entries[i];
            printf("%-20s %-12s %-8s [installed]\n",
                   inst->name, inst->version_str, ospkg_type_to_str(inst->type));
        }
    }

    if (have_idx) ospkg_index_free(&idx);
    ospkg_db_free(&db);
    return OSPKG_OK;
}

/* Recursively collect missing or under-versioned dependencies into plan[] */
static int collect_install_plan(const ospkg_index_t *idx,
                                const ospkg_db_t *db,
                                const char *name,
                                const ospkg_index_entry_t **plan,
                                size_t *plan_count,
                                size_t plan_cap,
                                bool is_root_target,
                                bool dev_repo_mode)
{
    const ospkg_index_entry_t *e = ospkg_index_find(idx, name);
    if (!e) {
        fprintf(stderr, "ospkg: package '%s' not found in local index\n", name);
        return OSPKG_ERR_IO;
    }

    for (size_t i = 0; i < *plan_count; i++) {
        if (strcmp(plan[i]->name, name) == 0) {
            return OSPKG_OK;
        }
    }
    if (*plan_count >= plan_cap) {
        return OSPKG_ERR_IO;
    }

    /* Add this node before recursing so cycles are caught cleanly by ospkg_topo_sort */
    const ospkg_db_entry_t *inst = ospkg_db_find_const(db, name);
    bool need_add = is_root_target || !inst;
    if (!need_add && inst) {
        if (upgrade_candidate(e, inst, dev_repo_mode)) {
            need_add = true;
        }
    }
    if (need_add) {
        plan[(*plan_count)++] = e;
    }

    for (size_t d = 0; d < e->dep_count; d++) {
        const ospkg_dep_t *dep = &e->deps[d];
        const ospkg_db_entry_t *dinst = ospkg_db_find_const(db, dep->name);
        const ospkg_index_entry_t *didx = ospkg_index_find(idx, dep->name);
        bool dep_ok = false;
        if (dinst && ospkg_dep_satisfied(dinst->version_str, dep)) {
            dep_ok = true;
            if (dev_repo_mode && didx && upgrade_candidate(didx, dinst, true)) {
                dep_ok = false;
            }
        }
        if (!dep_ok) {
            if (!didx) {
                fprintf(stderr, "ospkg: missing dependency '%s' for '%s'\n", dep->name, name);
                return OSPKG_ERR_IO;
            }
            if (!ospkg_dep_satisfied(didx->version_str, dep)) {
                fprintf(stderr, "ospkg: dependency '%s' cannot be satisfied (index has %s)\n",
                        dep->name, didx->version_str);
                return OSPKG_ERR_IO;
            }
            int rc = collect_install_plan(idx, db, dep->name, plan, plan_count,
                                          plan_cap, false, dev_repo_mode);
            if (rc != OSPKG_OK) return rc;
        }
    }
    return OSPKG_OK;
}

static int check_downgrade_rdeps(const ospkg_db_t *db,
                                 const ospkg_index_entry_t *target)
{
    for (size_t i = 0; i < db->count; i++) {
        if (strcmp(db->entries[i].name, target->name) == 0) continue;
        for (size_t d = 0; d < db->entries[i].dep_count; d++) {
            const ospkg_dep_t *dep = &db->entries[i].deps[d];
            if (strcmp(dep->name, target->name) == 0 && dep->has_min_ver) {
                if (!ospkg_dep_satisfied(target->version_str, dep)) {
                    fprintf(stderr, "ospkg: downgrading '%s' to %s breaks '%s' (requires %s%s)\n",
                            target->name, target->version_str,
                            db->entries[i].name,
                            dep->op == OSPKG_DEP_EQ ? "=" : ">=",
                            dep->min_ver_str);
                    return OSPKG_ERR_IO;
                }
            }
        }
    }
    return OSPKG_OK;
}

static int execute_plan_legacy(const ospkg_ctx_t *ctx,
                               const char *repo_url,
                               const ospkg_index_entry_t **plan,
                               size_t plan_count,
                               ospkg_db_t *db)
{
    if (plan_count == 0) {
        return OSPKG_OK;
    }

    size_t *order = (size_t *)malloc(plan_count * sizeof(size_t));
    if (!order) return OSPKG_ERR_IO;

    if (ospkg_topo_sort(plan, plan_count, order) != 0) {
        free(order);
        fprintf(stderr, "ospkg: dependency cycle detected\n");
        return OSPKG_ERR_VERIFY;
    }

    int final_rc = OSPKG_OK;
    for (size_t k = 0; k < plan_count; k++) {
        const ospkg_index_entry_t *e = plan[order[k]];
        const ospkg_db_entry_t *inst = ospkg_db_find_const(db, e->name);
        ospkg_op_t op = inst ? OSPKG_OP_UPGRADE : OSPKG_OP_INSTALL;
        int rc = ospkg_apply_package(ctx, repo_url, e, db, op);
        if (rc != OSPKG_OK) {
            fprintf(stderr, "ospkg: failed on '%s' (%zu/%zu committed before failure)\n",
                    e->name, k, plan_count);
            final_rc = rc;
            break;
        }
        printf("ospkg: %s %s (%s)\n",
               op == OSPKG_OP_UPGRADE ? "upgraded" : "installed",
               e->name, e->version_str);
    }

    free(order);
    return final_rc;
}

static int load_index_and_repo(const ospkg_ctx_t *ctx, char *repo_url,
                               size_t repo_sz, ospkg_index_t *idx,
                               ospkg_ctx_t *out_ctx)
{
    *out_ctx = *ctx;
    if (ctx->dev_repo_mode) {
        ospkg_maybe_sync_clock_for_url(ctx, ctx->dev_repo_url);
        int rc = ospkg_fetch_dev_index(ctx, idx);
        if (rc != OSPKG_OK) {
            return rc;
        }
        snprintf(repo_url, repo_sz, "%s", ctx->dev_repo_url);
        if (idx->snapshot[0]) {
            snprintf(out_ctx->snapshot, sizeof(out_ctx->snapshot), "%s", idx->snapshot);
        }
        return OSPKG_OK;
    }
#ifdef OSPKG_TEST_LOCAL_REPO
    if (ctx->local_repo_mode) {
        if (ospkg_load_local_repo_index(ctx, ctx->local_repo, idx) != 0) {
            fprintf(stderr, "ospkg: local repo failed validation\n");
            return OSPKG_ERR_VERIFY;
        }
        repo_url[0] = '\0';
        if (idx->snapshot[0]) {
            snprintf(out_ctx->snapshot, sizeof(out_ctx->snapshot), "%s", idx->snapshot);
        }
        return OSPKG_OK;
    }
#endif
    if (ospkg_repo_conf_exists(ctx)) {
        char channel[16];
        if (ospkg_load_repo_conf(ctx, repo_url, repo_sz,
                                 channel, sizeof(channel)) != 0) {
            fprintf(stderr, "ospkg: invalid /etc/ospkg/repo.conf\n");
            return OSPKG_ERR_IO;
        }
        if (ospkg_load_signed_index(ctx, channel, idx) != OSPKG_OK) {
            fprintf(stderr,
                    "ospkg: verified signed index missing or invalid; run 'ospkg update' first\n");
            return OSPKG_ERR_IO;
        }
        if (idx->snapshot[0]) {
            snprintf(out_ctx->snapshot, sizeof(out_ctx->snapshot), "%s", idx->snapshot);
        }
        return OSPKG_OK;
    }
    if (ospkg_load_sources_conf(ctx, repo_url, repo_sz) != 0) {
        fprintf(stderr, "ospkg: invalid or missing /var/lib/pkg/sources.conf\n");
        return OSPKG_ERR_IO;
    }
    if (ospkg_load_index(ctx, idx) != 0) {
        fprintf(stderr, "ospkg: local INDEX.txt missing or invalid; run 'ospkg update' first\n");
        return OSPKG_ERR_IO;
    }
    if (idx->snapshot[0]) {
        snprintf(out_ctx->snapshot, sizeof(out_ctx->snapshot), "%s", idx->snapshot);
    }
    return OSPKG_OK;
}

static int promote_explicit_roots(const ospkg_ctx_t *ctx, ospkg_db_t *db,
                                  const char *const *root_names, size_t root_count,
                                  bool dry_run)
{
    if (db->format != 2) return OSPKG_OK;
    bool changed = false;
    for (size_t i = 0; i < root_count; i++) {
        ospkg_db_entry_t *ent = ospkg_db_find(db, root_names[i]);
        if (!ent) continue;
        if (strcmp(ent->disposition, "dependency") == 0) {
            if (dry_run) {
                printf("dry-run: promote %s explicit\n", root_names[i]);
                continue;
            }
            snprintf(ent->disposition, sizeof(ent->disposition), "explicit");
            changed = true;
        }
    }
    if (changed) {
        if (ospkg_db_save(ctx, db) != 0) {
            fprintf(stderr, "ospkg: failed to update explicit disposition\n");
            return OSPKG_ERR_IO;
        }
    }
    return OSPKG_OK;
}

static int run_plan_or_legacy(const ospkg_ctx_t *ctx, const char *repo_url,
                              const ospkg_index_entry_t **plan, size_t plan_count,
                              const char *const *root_names, size_t root_count,
                              ospkg_db_t *db)
{
    if (plan_count == 0) return OSPKG_OK;
    bool use_v2 = db->format == 2 || plan[0]->format == 2 || ctx->dev_repo_mode;
#ifdef OSPKG_TEST_LOCAL_REPO
    if (ctx->local_repo_mode) use_v2 = true;
#endif
    if (use_v2 || ctx->dry_run) {
        return ospkg_apply_plan(ctx, repo_url, plan, plan_count,
                                root_names, root_count, db);
    }
    return execute_plan_legacy(ctx, repo_url, plan, plan_count, db);
}

static int cmd_install(const ospkg_ctx_t *ctx, const char *const *names,
                       size_t name_count)
{
    char repo_url[OSPKG_MAX_URL];
    ospkg_index_t idx;
    ospkg_ctx_t c;
    int rc = load_index_and_repo(ctx, repo_url, sizeof(repo_url), &idx, &c);
    if (rc != OSPKG_OK) return rc;
    ospkg_maybe_sync_clock_for_url(&c, repo_url);
    ospkg_db_t db;
    if (ospkg_db_load(&c, &db) != 0) {
        ospkg_index_free(&idx);
        return OSPKG_ERR_IO;
    }

    const ospkg_index_entry_t *plan[OSPKG_INDEX_MAX_RECORDS];
    const char *roots[64];
    size_t plan_count = 0;
    size_t root_count = 0;
    bool any_action = false;

    rc = OSPKG_OK;
    for (size_t ni = 0; ni < name_count && rc == OSPKG_OK; ni++) {
        const char *name = names[ni];
        if (root_count < sizeof(roots) / sizeof(roots[0])) roots[root_count++] = name;
        const ospkg_index_entry_t *target = ospkg_index_find(&idx, name);
        if (!target) {
            fprintf(stderr, "ospkg: package '%s' not found in index\n", name);
            rc = OSPKG_ERR_IO;
            break;
        }
        const ospkg_db_entry_t *inst = ospkg_db_find_const(&db, name);
        bool need = true;
        if (inst) {
            int cmp = ospkg_cmp_ver(&target->version, &inst->version);
            if (cmp < 0) {
                if (!ctx->allow_downgrade && !ctx->force) {
                    fprintf(stderr, "ospkg: refusing downgrade of %s (%s -> %s) without --allow-downgrade\n",
                            name, inst->version_str, target->version_str);
                    rc = OSPKG_ERR_IO;
                    break;
                }
                if (!ctx->force && check_downgrade_rdeps(&db, target) != OSPKG_OK) {
                    rc = OSPKG_ERR_IO;
                    break;
                }
            } else if (cmp == 0) {
                bool rev_newer = upgrade_candidate(target, inst, ctx->dev_repo_mode);
                if (!rev_newer && !ctx->force) {
                    if (ctx->dry_run && db.format == 2 &&
                        strcmp(inst->disposition, "dependency") == 0) {
                        printf("dry-run: promote %s explicit\n", name);
                    }
                    printf("ospkg: %s (%s) is already installed\n", name, inst->version_str);
                    need = false;
                }
            }
        }
        if (need) {
            any_action = true;
            rc = collect_install_plan(&idx, &db, name, plan, &plan_count,
                                      OSPKG_INDEX_MAX_RECORDS, true, ctx->dev_repo_mode);
        }
    }

    if (rc == OSPKG_OK && any_action && plan_count > 0) {
        rc = run_plan_or_legacy(&c, repo_url, plan, plan_count,
                                roots, root_count, &db);
        if (rc == OSPKG_OK) {
            rc = promote_explicit_roots(&c, &db, roots, root_count, ctx->dry_run);
        }
    } else if (rc == OSPKG_OK && !any_action) {
        rc = promote_explicit_roots(&c, &db, roots, root_count, ctx->dry_run);
    }

    ospkg_index_free(&idx);
    ospkg_db_free(&db);
    return rc;
}

static int cmd_upgrade(const ospkg_ctx_t *ctx, const char *opt_name)
{
    char repo_url[OSPKG_MAX_URL];
    ospkg_index_t idx;
    ospkg_ctx_t c;
    int rc = load_index_and_repo(ctx, repo_url, sizeof(repo_url), &idx, &c);
    if (rc != OSPKG_OK) return rc;
    ospkg_maybe_sync_clock_for_url(&c, repo_url);
    ospkg_db_t db;
    if (ospkg_db_load(&c, &db) != 0) {
        ospkg_index_free(&idx);
        return OSPKG_ERR_IO;
    }

    const ospkg_index_entry_t *plan[OSPKG_INDEX_MAX_RECORDS];
    size_t plan_count = 0;
    rc = OSPKG_OK;

    if (opt_name) {
        const ospkg_db_entry_t *inst = ospkg_db_find_const(&db, opt_name);
        if (!inst) {
            fprintf(stderr, "ospkg: '%s' is not installed (use 'ospkg install %s')\n",
                    opt_name, opt_name);
            ospkg_index_free(&idx);
            ospkg_db_free(&db);
            return OSPKG_ERR_IO;
        }
        const ospkg_index_entry_t *e = ospkg_index_find(&idx, opt_name);
        if (!e) {
            fprintf(stderr, "ospkg: '%s' not found in index\n", opt_name);
            ospkg_index_free(&idx);
            ospkg_db_free(&db);
            return OSPKG_ERR_IO;
        }
        if (!upgrade_candidate(e, inst, ctx->dev_repo_mode) && !ctx->force) {
            printf("ospkg: %s (%s) is up to date\n", opt_name, inst->version_str);
            ospkg_index_free(&idx);
            ospkg_db_free(&db);
            return OSPKG_OK;
        }
        rc = collect_install_plan(&idx, &db, opt_name, plan, &plan_count,
                                  OSPKG_INDEX_MAX_RECORDS, true, ctx->dev_repo_mode);
    } else {
        for (size_t i = 0; i < db.count && rc == OSPKG_OK; i++) {
            const ospkg_index_entry_t *e = ospkg_index_find(&idx, db.entries[i].name);
            if (!e) continue;
            const char *chan_plat = ospkg_channel_platform(ctx);
            if (strcmp(e->platform, "any") != 0 &&
                (!ctx->has_platform ||
                 (strcmp(e->platform, ctx->platform) != 0 &&
                  strcmp(e->platform, chan_plat) != 0))) {
                continue;
            }
            if (upgrade_candidate(e, &db.entries[i], ctx->dev_repo_mode)) {
                rc = collect_install_plan(&idx, &db, e->name, plan, &plan_count,
                                          OSPKG_INDEX_MAX_RECORDS, true, ctx->dev_repo_mode);
            }
        }
        if (plan_count == 0 && rc == OSPKG_OK) {
            printf("ospkg: all packages are up to date\n");
        }
    }

    if (rc == OSPKG_OK && plan_count > 0) {
        bool use_v2 = db.format == 2 || plan[0]->format == 2 || ctx->dev_repo_mode;
#ifdef OSPKG_TEST_LOCAL_REPO
        if (ctx->local_repo_mode) use_v2 = true;
#endif
        if (use_v2 || ctx->dry_run) {
            rc = ospkg_apply_plan(&c, repo_url, plan, plan_count,
                                  NULL, 0, &db);
        } else {
            rc = execute_plan_legacy(&c, repo_url, plan, plan_count, &db);
        }
    }

    ospkg_index_free(&idx);
    ospkg_db_free(&db);
    return rc;
}

static int cmd_rollback_dry(const ospkg_ctx_t *ctx, const char *name)
{
    char rel[OSPKG_MAX_PATH];
    snprintf(rel, sizeof(rel), "backup/%s.prev", name);
    char prev_dir[OSPKG_MAX_PATH];
    if (ospkg_pkg_path(ctx, rel, prev_dir, sizeof(prev_dir)) != 0) {
        return OSPKG_ERR_IO;
    }
    struct stat st;
    if (stat(prev_dir, &st) != 0 || !S_ISDIR(st.st_mode)) {
        fprintf(stderr, "ospkg: no rollback snapshot available for '%s'\n", name);
        return OSPKG_ERR_IO;
    }
    printf("dry-run: rollback %s\n", name);
    return OSPKG_OK;
}

static int ospkg_main_impl(int argc, char **argv)
{
    ospkg_progress_init(true);
    const char *root_opt = NULL;
    const char *platform_opt = NULL;
    const char *repo_conf_opt = NULL;
    bool force = false;
    bool allow_downgrade = false;
    bool dry_run = false;
    bool no_time_sync = false;
    bool quiet = false;
    const char *ntp_server = NULL;
    const char *dev_repo = NULL;
    const char *timeout_opt = NULL;
    const char *retries_opt = NULL;
#ifdef OSPKG_TEST_LOCAL_REPO
    const char *local_repo = NULL;
#endif
    const char *pos_args[64];
    int pos_count = 0;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--root") == 0) {
            if (i + 1 >= argc) {
                print_usage();
                return OSPKG_ERR_IO;
            }
            root_opt = argv[++i];
        } else if (strcmp(argv[i], "--platform") == 0) {
            if (i + 1 >= argc) {
                print_usage();
                return OSPKG_ERR_IO;
            }
            platform_opt = argv[++i];
        } else if (strcmp(argv[i], "--repo-conf") == 0) {
            if (i + 1 >= argc) {
                print_usage();
                return OSPKG_ERR_IO;
            }
            repo_conf_opt = argv[++i];
        } else if (strcmp(argv[i], "--force") == 0) {
            force = true;
        } else if (strcmp(argv[i], "--allow-downgrade") == 0) {
            allow_downgrade = true;
        } else if (strcmp(argv[i], "--dry-run") == 0) {
            dry_run = true;
        } else if (strcmp(argv[i], "--no-time-sync") == 0) {
            no_time_sync = true;
        } else if (strcmp(argv[i], "-q") == 0 || strcmp(argv[i], "--quiet") == 0) {
            quiet = true;
        } else if (strcmp(argv[i], "--ntp-server") == 0) {
            if (i + 1 >= argc) {
                print_usage();
                return OSPKG_ERR_IO;
            }
            ntp_server = argv[++i];
        } else if (strcmp(argv[i], "--dev-repo") == 0) {
            if (i + 1 >= argc) {
                print_usage();
                return OSPKG_ERR_IO;
            }
            dev_repo = argv[++i];
        } else if (strcmp(argv[i], "--timeout") == 0) {
            if (i + 1 >= argc) {
                print_usage();
                return OSPKG_ERR_IO;
            }
            timeout_opt = argv[++i];
        } else if (strcmp(argv[i], "--retries") == 0) {
            if (i + 1 >= argc) {
                print_usage();
                return OSPKG_ERR_IO;
            }
            retries_opt = argv[++i];
#ifdef OSPKG_TEST_LOCAL_REPO
        } else if (strcmp(argv[i], "--local-repo") == 0) {
            if (i + 1 >= argc) {
                print_usage();
                return OSPKG_ERR_IO;
            }
            local_repo = argv[++i];
#endif
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            print_usage();
            return OSPKG_OK;
        } else if (argv[i][0] == '-') {
            fprintf(stderr, "ospkg: unknown option '%s'\n", argv[i]);
            return OSPKG_ERR_IO;
        } else {
            if (pos_count < (int)(sizeof(pos_args) / sizeof(pos_args[0]))) {
                pos_args[pos_count++] = argv[i];
            }
        }
    }

    if (pos_count < 1) {
        print_usage();
        return OSPKG_ERR_IO;
    }

    ospkg_progress_init(quiet);

    ospkg_ctx_t ctx;
    ospkg_ctx_init(&ctx, root_opt);
    if (platform_opt) {
        if (!ospkg_validate_platform(platform_opt) ||
            strcmp(platform_opt, "any") == 0 ||
            strlen(platform_opt) >= sizeof(ctx.platform)) {
            fprintf(stderr, "ospkg: invalid --platform '%s'\n", platform_opt);
            return OSPKG_ERR_IO;
        }
        snprintf(ctx.platform, sizeof(ctx.platform), "%s", platform_opt);
        ctx.has_platform = true;
    }
    if (repo_conf_opt) {
        if (!repo_conf_opt[0] || strlen(repo_conf_opt) >= sizeof(ctx.repo_conf_override)) {
            fprintf(stderr, "ospkg: invalid --repo-conf path\n");
            return OSPKG_ERR_IO;
        }
        snprintf(ctx.repo_conf_override, sizeof(ctx.repo_conf_override), "%s", repo_conf_opt);
    }
    ctx.force = force;
    ctx.allow_downgrade = allow_downgrade;
    ctx.dry_run = dry_run;
    ctx.no_time_sync = no_time_sync;
    ctx.fetch_timeout_sec = 0;
    ctx.fetch_retries = OSPKG_FETCH_DEFAULT_RETRIES;
    {
        const char *ts = timeout_opt ? timeout_opt : getenv("OSPKG_FETCH_TIMEOUT");
        if (ts && ts[0]) {
            char *endp = NULL;
            unsigned long v = strtoul(ts, &endp, 10);
            if (!endp || *endp != '\0' || v < OSPKG_FETCH_MIN_TIMEOUT_SEC || v > OSPKG_FETCH_MAX_TIMEOUT_SEC) {
                fprintf(stderr, "ospkg: invalid timeout '%s' (expected %u..%u)\n",
                        ts, OSPKG_FETCH_MIN_TIMEOUT_SEC, OSPKG_FETCH_MAX_TIMEOUT_SEC);
                return OSPKG_ERR_IO;
            }
            ctx.fetch_timeout_sec = (uint32_t)v;
        }
        const char *rs = retries_opt ? retries_opt : getenv("OSPKG_FETCH_RETRIES");
        if (rs && rs[0]) {
            char *endp = NULL;
            unsigned long v = strtoul(rs, &endp, 10);
            if (!endp || *endp != '\0' || v > OSPKG_FETCH_MAX_RETRIES) {
                fprintf(stderr, "ospkg: invalid retries '%s' (expected 0..%u)\n",
                        rs, OSPKG_FETCH_MAX_RETRIES);
                return OSPKG_ERR_IO;
            }
            ctx.fetch_retries = (uint32_t)v;
        }
        ospkg_fetch_set_policy(ctx.fetch_timeout_sec, ctx.fetch_retries);
    }
    if (ntp_server) {
        if (strlen(ntp_server) >= sizeof(ctx.ntp_server)) {
            fprintf(stderr, "ospkg: --ntp-server value too long\n");
            return OSPKG_ERR_IO;
        }
        snprintf(ctx.ntp_server, sizeof(ctx.ntp_server), "%s", ntp_server);
    }
#ifdef OSPKG_TEST_LOCAL_REPO
    if (local_repo && dev_repo) {
        fprintf(stderr, "ospkg: --dev-repo and --local-repo are mutually exclusive\n");
        return OSPKG_ERR_IO;
    }
    if (local_repo) {
        ctx.local_repo_mode = true;
        snprintf(ctx.local_repo, sizeof(ctx.local_repo), "%s", local_repo);
    }
#endif
    if (dev_repo) {
        if (!ospkg_is_valid_repo_url(dev_repo)) {
            fprintf(stderr, "ospkg: invalid --dev-repo URL '%s'\n", dev_repo);
            return OSPKG_ERR_IO;
        }
        size_t vl = strlen(dev_repo);
        while (vl > 7 && dev_repo[vl - 1] == '/') vl--;
        if (vl >= sizeof(ctx.dev_repo_url)) {
            fprintf(stderr, "ospkg: --dev-repo URL too long\n");
            return OSPKG_ERR_IO;
        }
        memcpy(ctx.dev_repo_url, dev_repo, vl);
        ctx.dev_repo_url[vl] = '\0';
        ctx.dev_repo_mode = true;
        fprintf(stderr, "ospkg: WARNING: using unsigned --dev-repo %s (session only, not persisted)\n",
                ctx.dev_repo_url);
    }

    const char *cmd = pos_args[0];

    /* Lockless utility command: sync-time */
    if (strcmp(cmd, "sync-time") == 0) {
        return ospkg_sync_time(&ctx, ctx.ntp_server[0] ? ctx.ntp_server : NULL, NULL);
    }

    /* Read-only commands: no lock, no disk mutations */
    if (strcmp(cmd, "list") == 0) {
        return cmd_list(&ctx);
    }
    if (strcmp(cmd, "owner") == 0) {
        if (pos_count < 2) {
            fprintf(stderr, "ospkg: owner requires a path\n");
            return OSPKG_ERR_IO;
        }
        return ospkg_owner_query(&ctx, pos_args[1]);
    }
    if (strcmp(cmd, "files") == 0) {
        if (pos_count < 2) {
            fprintf(stderr, "ospkg: files requires a package name\n");
            return OSPKG_ERR_IO;
        }
        return ospkg_files_query(&ctx, pos_args[1]);
    }
    if (strcmp(cmd, "verify") == 0) {
        return ospkg_verify_installed(&ctx);
    }

    if (dry_run) {
        if (ospkg_has_incomplete_txn(&ctx)) {
            fprintf(stderr,
                    "ospkg: incomplete transaction pending; dry-run refuses to recover\n");
            return OSPKG_ERR_RECOVER;
        }
        int prc = ospkg_lock_probe_readonly(&ctx);
        if (prc != OSPKG_OK) {
            if (prc == OSPKG_ERR_LOCK) {
                fprintf(stderr, "ospkg: another ospkg instance holds the lock\n");
            } else {
                fprintf(stderr, "ospkg: failed to probe lock (error %d)\n", prc);
            }
            return prc;
        }
        int rc = OSPKG_OK;
        if (strcmp(cmd, "install") == 0) {
            if (pos_count < 2) {
                fprintf(stderr, "ospkg: install requires a package name\n");
                return OSPKG_ERR_IO;
            }
            rc = cmd_install(&ctx, &pos_args[1], (size_t)(pos_count - 1));
        } else if (strcmp(cmd, "upgrade") == 0) {
            rc = cmd_upgrade(&ctx, (pos_count >= 2) ? pos_args[1] : NULL);
        } else if (strcmp(cmd, "remove") == 0 || strcmp(cmd, "purge") == 0) {
            if (pos_count < 2) {
                fprintf(stderr, "ospkg: %s requires a package name\n", cmd);
                return OSPKG_ERR_IO;
            }
            ospkg_db_t db;
            if (ospkg_db_load(&ctx, &db) != 0) {
                fprintf(stderr, "ospkg: failed to read installed.db\n");
                return OSPKG_ERR_IO;
            }
            rc = ospkg_apply_remove_ex(&ctx, pos_args[1], &db,
                                       strcmp(cmd, "purge") == 0, true);
            ospkg_db_free(&db);
        } else if (strcmp(cmd, "autoremove") == 0) {
            ospkg_db_t db;
            if (ospkg_db_load(&ctx, &db) != 0) {
                fprintf(stderr, "ospkg: failed to read installed.db\n");
                return OSPKG_ERR_IO;
            }
            rc = ospkg_apply_autoremove(&ctx, &db, true);
            ospkg_db_free(&db);
        } else if (strcmp(cmd, "rollback") == 0) {
            if (pos_count < 2) {
                fprintf(stderr, "ospkg: rollback requires a package name\n");
                return OSPKG_ERR_IO;
            }
            rc = cmd_rollback_dry(&ctx, pos_args[1]);
        } else if (strcmp(cmd, "update") == 0 || strcmp(cmd, "recover") == 0) {
            fprintf(stderr, "ospkg: --dry-run is not supported for %s\n", cmd);
            rc = OSPKG_ERR_IO;
        } else {
            fprintf(stderr, "ospkg: unknown command '%s'\n", cmd);
            print_usage();
            rc = OSPKG_ERR_IO;
        }
        return rc;
    }

    /* Mutating commands: acquire lock -> clean orphan txn.log.new -> reconcile reboot_pending -> recover */
    ospkg_lock_t lk;
    int lrc = ospkg_lock_acquire(&ctx, &lk);
    if (lrc != OSPKG_OK) {
        if (lrc == OSPKG_ERR_LOCK) {
            fprintf(stderr, "ospkg: another ospkg instance holds the lock\n");
        } else {
            fprintf(stderr, "ospkg: failed to acquire lock (error %d)\n", lrc);
        }
        return lrc;
    }

    ospkg_txn_clean_orphan_tmp(&ctx);
    ospkg_reboot_pending_reconcile(&ctx);

    if (strcmp(cmd, "recover") == 0) {
        int rrc = ospkg_recover(&ctx);
        ospkg_lock_release(&lk);
        return rrc;
    }

    if (ospkg_has_incomplete_txn(&ctx)) {
        int rrc = ospkg_recover(&ctx);
        if (rrc != OSPKG_OK) {
            ospkg_lock_release(&lk);
            return rrc;
        }
    }

    int rc = OSPKG_ERR_IO;
    if (strcmp(cmd, "update") == 0) {
#ifdef OSPKG_TEST_LOCAL_REPO
        if (ctx.local_repo_mode) {
            fprintf(stderr, "ospkg: update is not available for --local-repo\n");
            rc = OSPKG_ERR_IO;
        } else
#endif
        {
            rc = cmd_update(&ctx);
        }
    } else if (strcmp(cmd, "install") == 0) {
        if (pos_count < 2) {
            fprintf(stderr, "ospkg: install requires a package name\n");
            rc = OSPKG_ERR_IO;
        } else {
            rc = cmd_install(&ctx, &pos_args[1], (size_t)(pos_count - 1));
        }
    } else if (strcmp(cmd, "upgrade") == 0) {
        rc = cmd_upgrade(&ctx, (pos_count >= 2) ? pos_args[1] : NULL);
    } else if (strcmp(cmd, "remove") == 0 || strcmp(cmd, "purge") == 0) {
        if (pos_count < 2) {
            fprintf(stderr, "ospkg: %s requires a package name\n", cmd);
            rc = OSPKG_ERR_IO;
        } else {
            ospkg_db_t db;
            if (ospkg_db_load(&ctx, &db) == 0) {
                rc = ospkg_apply_remove_ex(&ctx, pos_args[1], &db,
                                           strcmp(cmd, "purge") == 0, false);
                ospkg_db_free(&db);
            }
        }
    } else if (strcmp(cmd, "autoremove") == 0) {
        ospkg_db_t db;
        if (ospkg_db_load(&ctx, &db) == 0) {
            rc = ospkg_apply_autoremove(&ctx, &db, false);
            ospkg_db_free(&db);
        }
    } else if (strcmp(cmd, "rollback") == 0) {
        if (pos_count < 2) {
            fprintf(stderr, "ospkg: rollback requires a package name\n");
            rc = OSPKG_ERR_IO;
        } else {
            ospkg_db_t db;
            if (ospkg_db_load(&ctx, &db) == 0) {
                rc = ospkg_apply_rollback(&ctx, pos_args[1], &db);
                ospkg_db_free(&db);
            }
        }
    } else {
        fprintf(stderr, "ospkg: unknown command '%s'\n", cmd);
        print_usage();
        rc = OSPKG_ERR_IO;
    }

    ospkg_lock_release(&lk);
    return rc;
}

int ospkg_main(int argc, char **argv)
{
    int rc = ospkg_main_impl(argc, argv);
    ospkg_progress_clear();
    return rc;
}

#ifndef OS01_HOST_TEST
int main(int argc, char **argv)
{
    return ospkg_main(argc, argv);
}
#endif
