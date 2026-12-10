#include "ospkg.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void print_usage(void)
{
    fprintf(stderr,
            "Usage: ospkg [--root <dir>] [--force] [--allow-downgrade] <command> [args]\n"
            "Commands:\n"
            "  update               Sync remote INDEX.txt\n"
            "  list                 List available and installed packages (read-only)\n"
            "  install <name>       Install or upgrade a package and its dependencies\n"
            "  upgrade [name]       Upgrade installed package(s)\n"
            "  rollback <name>      Roll back a package to its previous snapshot\n"
            "  remove <name>        Remove an installed package\n"
            "  recover              Recover an incomplete transaction\n");
}

static int cmd_update(const ospkg_ctx_t *ctx)
{
    char repo_url[OSPKG_MAX_URL];
    if (ospkg_load_sources_conf(ctx, repo_url, sizeof(repo_url)) != 0) {
        fprintf(stderr, "ospkg: invalid or missing /var/lib/pkg/sources.conf\n");
        return OSPKG_ERR_IO;
    }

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

    int rc = ospkg_fetch_url(url, tmp_idx, OSPKG_INDEX_MAX_BYTES);
    if (rc != OSPKG_OK) {
        fprintf(stderr, "ospkg: failed to fetch %s\n", url);
        return rc;
    }

    char *buf = NULL;
    size_t len = 0;
    if (ospkg_read_file_all(tmp_idx, OSPKG_INDEX_MAX_BYTES, &buf, &len) != 0) {
        remove(tmp_idx);
        return OSPKG_ERR_IO;
    }

    ospkg_index_t idx;
    if (ospkg_parse_index_buf(buf, len, ctx->arch, &idx) != 0) {
        free(buf);
        remove(tmp_idx);
        fprintf(stderr, "ospkg: remote INDEX.txt failed validation\n");
        return OSPKG_ERR_VERIFY;
    }
    size_t count = idx.count;
    ospkg_index_free(&idx);
    free(buf);

    if (rename(tmp_idx, final_idx) != 0) {
        remove(tmp_idx);
        return OSPKG_ERR_IO;
    }
    (void)ospkg_fsync_dir_of(final_idx);
    printf("ospkg: updated index (%zu packages for %s)\n", count, ctx->arch);
    return OSPKG_OK;
}

static int cmd_list(const ospkg_ctx_t *ctx)
{
    /* Strictly read-only: no lock, no disk writes, warn on pending txn.log */
    if (ospkg_txn_exists(ctx)) {
        fprintf(stderr, "ospkg: warning: incomplete transaction detected; run 'ospkg recover'\n");
    }

    ospkg_db_t db;
    if (ospkg_db_load(ctx, &db) != 0) {
        fprintf(stderr, "ospkg: failed to read installed.db\n");
        return OSPKG_ERR_IO;
    }

    ospkg_index_t idx;
    bool have_idx = (ospkg_load_index(ctx, &idx) == 0);

    if (have_idx) {
        for (size_t i = 0; i < idx.count; i++) {
            const ospkg_index_entry_t *e = &idx.entries[i];
            if (strcmp(e->platform, "any") != 0) {
                if (!ctx->has_platform || strcmp(e->platform, ctx->platform) != 0) {
                    continue;
                }
            }
            const ospkg_db_entry_t *inst = ospkg_db_find_const(&db, e->name);
            if (!inst) {
                printf("%-20s %-12s %-8s %s\n",
                       e->name, e->version_str, ospkg_type_to_str(e->type), "[available]");
            } else if (ospkg_cmp_ver(&e->version, &inst->version) > 0) {
                printf("%-20s %-12s %-8s [upgradable: %s -> %s]\n",
                       e->name, inst->version_str, ospkg_type_to_str(e->type),
                       inst->version_str, e->version_str);
            } else {
                printf("%-20s %-12s %-8s [installed]\n",
                       e->name, inst->version_str, ospkg_type_to_str(e->type));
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
                                bool is_root_target)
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
        if (ospkg_cmp_ver(&e->version, &inst->version) > 0) {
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
        if (dinst) {
            if (!dep->has_min_ver || ospkg_cmp_ver(&dinst->version, &dep->min_ver) >= 0) {
                dep_ok = true;
            }
        }
        if (!dep_ok) {
            if (!didx) {
                fprintf(stderr, "ospkg: missing dependency '%s' for '%s'\n", dep->name, name);
                return OSPKG_ERR_IO;
            }
            if (dep->has_min_ver && ospkg_cmp_ver(&didx->version, &dep->min_ver) < 0) {
                fprintf(stderr, "ospkg: dependency '%s>=%s' cannot be satisfied (index has %s)\n",
                        dep->name, dep->min_ver_str, didx->version_str);
                return OSPKG_ERR_IO;
            }
            int rc = collect_install_plan(idx, db, dep->name, plan, plan_count, plan_cap, true);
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
                if (ospkg_cmp_ver(&target->version, &dep->min_ver) < 0) {
                    fprintf(stderr, "ospkg: downgrading '%s' to %s breaks '%s' (requires >=%s)\n",
                            target->name, target->version_str,
                            db->entries[i].name, dep->min_ver_str);
                    return OSPKG_ERR_IO;
                }
            }
        }
    }
    return OSPKG_OK;
}

static int execute_plan(const ospkg_ctx_t *ctx,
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

static int cmd_install(const ospkg_ctx_t *ctx, const char *name)
{
    char repo_url[OSPKG_MAX_URL];
    if (ospkg_load_sources_conf(ctx, repo_url, sizeof(repo_url)) != 0) {
        fprintf(stderr, "ospkg: invalid or missing /var/lib/pkg/sources.conf\n");
        return OSPKG_ERR_IO;
    }
    ospkg_index_t idx;
    if (ospkg_load_index(ctx, &idx) != 0) {
        fprintf(stderr, "ospkg: local INDEX.txt missing or invalid; run 'ospkg update' first\n");
        return OSPKG_ERR_IO;
    }
    ospkg_db_t db;
    if (ospkg_db_load(ctx, &db) != 0) {
        ospkg_index_free(&idx);
        return OSPKG_ERR_IO;
    }

    const ospkg_index_entry_t *target = ospkg_index_find(&idx, name);
    if (!target) {
        fprintf(stderr, "ospkg: package '%s' not found in index\n", name);
        ospkg_index_free(&idx);
        ospkg_db_free(&db);
        return OSPKG_ERR_IO;
    }

    const ospkg_db_entry_t *inst = ospkg_db_find_const(&db, name);
    if (inst) {
        int cmp = ospkg_cmp_ver(&target->version, &inst->version);
        if (cmp == 0 && !ctx->force) {
            printf("ospkg: %s (%s) is already installed\n", name, inst->version_str);
            ospkg_index_free(&idx);
            ospkg_db_free(&db);
            return OSPKG_OK;
        }
        if (cmp < 0) {
            if (!ctx->allow_downgrade && !ctx->force) {
                fprintf(stderr, "ospkg: refusing downgrade of %s (%s -> %s) without --allow-downgrade\n",
                        name, inst->version_str, target->version_str);
                ospkg_index_free(&idx);
                ospkg_db_free(&db);
                return OSPKG_ERR_IO;
            }
            if (!ctx->force && check_downgrade_rdeps(&db, target) != OSPKG_OK) {
                ospkg_index_free(&idx);
                ospkg_db_free(&db);
                return OSPKG_ERR_IO;
            }
        }
    }

    const ospkg_index_entry_t *plan[OSPKG_INDEX_MAX_RECORDS];
    size_t plan_count = 0;
    int rc = collect_install_plan(&idx, &db, name, plan, &plan_count,
                                  OSPKG_INDEX_MAX_RECORDS, true);
    if (rc == OSPKG_OK) {
        rc = execute_plan(ctx, repo_url, plan, plan_count, &db);
    }

    ospkg_index_free(&idx);
    ospkg_db_free(&db);
    return rc;
}

static int cmd_upgrade(const ospkg_ctx_t *ctx, const char *opt_name)
{
    char repo_url[OSPKG_MAX_URL];
    if (ospkg_load_sources_conf(ctx, repo_url, sizeof(repo_url)) != 0) {
        fprintf(stderr, "ospkg: invalid or missing /var/lib/pkg/sources.conf\n");
        return OSPKG_ERR_IO;
    }
    ospkg_index_t idx;
    if (ospkg_load_index(ctx, &idx) != 0) {
        fprintf(stderr, "ospkg: local INDEX.txt missing or invalid; run 'ospkg update' first\n");
        return OSPKG_ERR_IO;
    }
    ospkg_db_t db;
    if (ospkg_db_load(ctx, &db) != 0) {
        ospkg_index_free(&idx);
        return OSPKG_ERR_IO;
    }

    const ospkg_index_entry_t *plan[OSPKG_INDEX_MAX_RECORDS];
    size_t plan_count = 0;
    int rc = OSPKG_OK;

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
        if (ospkg_cmp_ver(&e->version, &inst->version) <= 0 && !ctx->force) {
            printf("ospkg: %s (%s) is up to date\n", opt_name, inst->version_str);
            ospkg_index_free(&idx);
            ospkg_db_free(&db);
            return OSPKG_OK;
        }
        rc = collect_install_plan(&idx, &db, opt_name, plan, &plan_count,
                                  OSPKG_INDEX_MAX_RECORDS, true);
    } else {
        for (size_t i = 0; i < db.count && rc == OSPKG_OK; i++) {
            const ospkg_index_entry_t *e = ospkg_index_find(&idx, db.entries[i].name);
            if (!e) continue;
            if (strcmp(e->platform, "any") != 0 &&
                (!ctx->has_platform || strcmp(e->platform, ctx->platform) != 0)) {
                continue;
            }
            if (ospkg_cmp_ver(&e->version, &db.entries[i].version) > 0) {
                rc = collect_install_plan(&idx, &db, e->name, plan, &plan_count,
                                          OSPKG_INDEX_MAX_RECORDS, true);
            }
        }
        if (plan_count == 0 && rc == OSPKG_OK) {
            printf("ospkg: all packages are up to date\n");
        }
    }

    if (rc == OSPKG_OK && plan_count > 0) {
        rc = execute_plan(ctx, repo_url, plan, plan_count, &db);
    }

    ospkg_index_free(&idx);
    ospkg_db_free(&db);
    return rc;
}

int ospkg_main(int argc, char **argv)
{
    const char *root_opt = NULL;
    bool force = false;
    bool allow_downgrade = false;
    const char *pos_args[8];
    int pos_count = 0;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--root") == 0) {
            if (i + 1 >= argc) {
                print_usage();
                return OSPKG_ERR_IO;
            }
            root_opt = argv[++i];
        } else if (strcmp(argv[i], "--force") == 0) {
            force = true;
        } else if (strcmp(argv[i], "--allow-downgrade") == 0) {
            allow_downgrade = true;
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            print_usage();
            return OSPKG_OK;
        } else if (argv[i][0] == '-') {
            fprintf(stderr, "ospkg: unknown option '%s'\n", argv[i]);
            return OSPKG_ERR_IO;
        } else {
            if (pos_count < 8) {
                pos_args[pos_count++] = argv[i];
            }
        }
    }

    if (pos_count < 1) {
        print_usage();
        return OSPKG_ERR_IO;
    }

    ospkg_ctx_t ctx;
    ospkg_ctx_init(&ctx, root_opt);
    ctx.force = force;
    ctx.allow_downgrade = allow_downgrade;

    const char *cmd = pos_args[0];

    /* Read-only command: no lock, no disk mutations */
    if (strcmp(cmd, "list") == 0) {
        return cmd_list(&ctx);
    }

    /* Mutating commands: acquire lock -> clean orphan txn.log.new -> reconcile reboot_pending -> recover */
    ospkg_lock_t lk;
    int lrc = ospkg_lock_acquire(&ctx, &lk);
    if (lrc != OSPKG_OK) {
        fprintf(stderr, "ospkg: another ospkg instance holds the lock\n");
        return lrc;
    }

    ospkg_txn_clean_orphan_tmp(&ctx);
    ospkg_reboot_pending_reconcile(&ctx);

    if (strcmp(cmd, "recover") == 0) {
        int rrc = ospkg_recover(&ctx);
        ospkg_lock_release(&lk);
        return rrc;
    }

    if (ospkg_txn_exists(&ctx)) {
        int rrc = ospkg_recover(&ctx);
        if (rrc != OSPKG_OK) {
            ospkg_lock_release(&lk);
            return rrc;
        }
    }

    int rc = OSPKG_ERR_IO;
    if (strcmp(cmd, "update") == 0) {
        rc = cmd_update(&ctx);
    } else if (strcmp(cmd, "install") == 0) {
        if (pos_count < 2) {
            fprintf(stderr, "ospkg: install requires a package name\n");
            rc = OSPKG_ERR_IO;
        } else {
            rc = cmd_install(&ctx, pos_args[1]);
        }
    } else if (strcmp(cmd, "upgrade") == 0) {
        rc = cmd_upgrade(&ctx, (pos_count >= 2) ? pos_args[1] : NULL);
    } else if (strcmp(cmd, "remove") == 0) {
        if (pos_count < 2) {
            fprintf(stderr, "ospkg: remove requires a package name\n");
            rc = OSPKG_ERR_IO;
        } else {
            ospkg_db_t db;
            if (ospkg_db_load(&ctx, &db) == 0) {
                rc = ospkg_apply_remove(&ctx, pos_args[1], &db);
                ospkg_db_free(&db);
            }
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

#ifndef OS01_HOST_TEST
int main(int argc, char **argv)
{
    return ospkg_main(argc, argv);
}
#endif
