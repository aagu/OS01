#include "ospkg.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

const char *ospkg_op_to_str(ospkg_op_t op)
{
    switch (op) {
    case OSPKG_OP_INSTALL:  return "install";
    case OSPKG_OP_UPGRADE:  return "upgrade";
    case OSPKG_OP_REMOVE:   return "remove";
    case OSPKG_OP_ROLLBACK: return "rollback";
    case OSPKG_OP_PURGE:    return "purge";
    case OSPKG_OP_RETIRE:   return "retire";
    default:                return "none";
    }
}

ospkg_op_t ospkg_op_from_str(const char *s)
{
    if (!s) return OSPKG_OP_NONE;
    if (strcmp(s, "install") == 0)  return OSPKG_OP_INSTALL;
    if (strcmp(s, "upgrade") == 0)  return OSPKG_OP_UPGRADE;
    if (strcmp(s, "remove") == 0)   return OSPKG_OP_REMOVE;
    if (strcmp(s, "rollback") == 0) return OSPKG_OP_ROLLBACK;
    if (strcmp(s, "purge") == 0)    return OSPKG_OP_PURGE;
    if (strcmp(s, "retire") == 0)   return OSPKG_OP_RETIRE;
    return OSPKG_OP_NONE;
}

const char *ospkg_state_to_str(ospkg_state_t st)
{
    switch (st) {
    case OSPKG_STATE_DOWNLOAD:       return "DOWNLOAD";
    case OSPKG_STATE_VERIFY:         return "VERIFY";
    case OSPKG_STATE_STAGE:          return "STAGE";
    case OSPKG_STATE_BACKUP:         return "BACKUP";
    case OSPKG_STATE_COMMIT:         return "COMMIT";
    case OSPKG_STATE_ROLLBACK_APPLY: return "ROLLBACK_APPLY";
    case OSPKG_STATE_CLEANUP:        return "CLEANUP";
    case OSPKG_STATE_COMMITTED:      return "COMMITTED";
    default:                         return "IDLE";
    }
}

ospkg_state_t ospkg_state_from_str(const char *s)
{
    if (!s) return OSPKG_STATE_IDLE;
    if (strcmp(s, "DOWNLOAD") == 0)       return OSPKG_STATE_DOWNLOAD;
    if (strcmp(s, "VERIFY") == 0)         return OSPKG_STATE_VERIFY;
    if (strcmp(s, "STAGE") == 0)          return OSPKG_STATE_STAGE;
    if (strcmp(s, "BACKUP") == 0)         return OSPKG_STATE_BACKUP;
    if (strcmp(s, "COMMIT") == 0)         return OSPKG_STATE_COMMIT;
    if (strcmp(s, "ROLLBACK_APPLY") == 0) return OSPKG_STATE_ROLLBACK_APPLY;
    if (strcmp(s, "CLEANUP") == 0)        return OSPKG_STATE_CLEANUP;
    if (strcmp(s, "COMMITTED") == 0)      return OSPKG_STATE_COMMITTED;
    return OSPKG_STATE_IDLE;
}

bool ospkg_txn_exists(const ospkg_ctx_t *ctx)
{
    char p[OSPKG_MAX_PATH];
    if (ospkg_pkg_path(ctx, "state/txn.log", p, sizeof(p)) != 0) {
        return false;
    }
    struct stat st;
    return stat(p, &st) == 0;
}

bool ospkg_retire_pending_exists(const ospkg_ctx_t *ctx)
{
    char p[OSPKG_MAX_PATH];
    if (ospkg_pkg_path(ctx, "state/retire.pending", p, sizeof(p)) != 0) {
        return false;
    }
    struct stat st;
    return stat(p, &st) == 0;
}

bool ospkg_has_incomplete_txn(const ospkg_ctx_t *ctx)
{
    return ospkg_txn_exists(ctx) || ospkg_retire_pending_exists(ctx);
}

void ospkg_txn_clean_orphan_tmp(const ospkg_ctx_t *ctx)
{
    char p[OSPKG_MAX_PATH];
    if (ospkg_pkg_path(ctx, "state/txn.log.new", p, sizeof(p)) == 0) {
        (void)unlink(p);
    }
}

int ospkg_txn_load(const ospkg_ctx_t *ctx, ospkg_txn_t *out)
{
    memset(out, 0, sizeof(*out));
    char p[OSPKG_MAX_PATH];
    if (ospkg_pkg_path(ctx, "state/txn.log", p, sizeof(p)) != 0) {
        return -1;
    }
    char *buf = NULL;
    size_t len = 0;
    if (ospkg_read_file_all(p, 4096, &buf, &len) != 0) {
        return -1;
    }

    char *cur = buf;
    while (*cur) {
        char *nl = strchr(cur, '\n');
        if (nl) *nl = '\0';
        char *eq = strchr(cur, '=');
        if (eq) {
            *eq = '\0';
            const char *k = cur;
            const char *v = eq + 1;
            if (strcmp(k, "txn_id") == 0) {
                snprintf(out->txn_id, sizeof(out->txn_id), "%s", v);
            } else if (strcmp(k, "op") == 0) {
                out->op = ospkg_op_from_str(v);
            } else if (strcmp(k, "state") == 0) {
                out->state = ospkg_state_from_str(v);
            } else if (strcmp(k, "name") == 0) {
                snprintf(out->name, sizeof(out->name), "%s", v);
            } else if (strcmp(k, "target_version") == 0) {
                snprintf(out->target_version, sizeof(out->target_version), "%s", v);
            } else if (strcmp(k, "prev_version") == 0) {
                snprintf(out->prev_version, sizeof(out->prev_version), "%s", v);
            } else if (strcmp(k, "type") == 0) {
                out->type = ospkg_type_from_str(v);
            } else if (strcmp(k, "pkg_sha256") == 0) {
                snprintf(out->pkg_sha256, sizeof(out->pkg_sha256), "%s", v);
            } else if (strcmp(k, "commit_db_sha256") == 0) {
                if (strcmp(v, "-") != 0) {
                    if (!ospkg_validate_sha256(v)) {
                        free(buf);
                        return -1;
                    }
                    snprintf(out->commit_db_sha256, sizeof(out->commit_db_sha256), "%s", v);
                }
            } else if (strcmp(k, "backup_manifest") == 0) {
                out->backup_manifest = (strcmp(v, "1") == 0) ? 1 : 0;
            } else if (strcmp(k, "commit_db_changed") == 0) {
                out->commit_db_changed = (strcmp(v, "1") == 0) ? 1 : 0;
            } else if (strcmp(k, "post_commit_links") == 0) {
                out->post_commit_links = (strcmp(v, "1") == 0) ? 1 : 0;
            } else if (strcmp(k, "reboot_required") == 0) {
                out->reboot_required = (strcmp(v, "1") == 0) ? 1 : 0;
            } else if (strcmp(k, "discard_backup") == 0) {
                out->discard_backup = (strcmp(v, "1") == 0) ? 1 : 0;
            }
        }
        if (!nl) break;
        cur = nl + 1;
    }
    free(buf);

    if (out->op == OSPKG_OP_NONE || out->state == OSPKG_STATE_IDLE ||
        !ospkg_validate_name(out->name)) {
        return -1;
    }
    return 0;
}

int ospkg_txn_save(const ospkg_ctx_t *ctx, const ospkg_txn_t *txn)
{
    char sdir[OSPKG_MAX_PATH];
    if (ospkg_pkg_path(ctx, "state", sdir, sizeof(sdir)) != 0 ||
        ospkg_mkdir_p(sdir, 0755) != 0) {
        return -1;
    }
    char p[OSPKG_MAX_PATH];
    if (ospkg_pkg_path(ctx, "state/txn.log", p, sizeof(p)) != 0) {
        return -1;
    }
    char body[4096];
    int n = snprintf(body, sizeof(body),
                     "txn_id=%s\n"
                     "op=%s\n"
                     "state=%s\n"
                     "name=%s\n"
                     "target_version=%s\n"
                     "prev_version=%s\n"
                     "type=%s\n"
                     "pkg_sha256=%s\n"
                     "commit_db_sha256=%s\n"
                     "backup_manifest=%d\n"
                     "commit_db_changed=%d\n"
                     "post_commit_links=%d\n"
                     "reboot_required=%d\n"
                     "discard_backup=%d\n",
                     txn->txn_id[0] ? txn->txn_id : "0",
                     ospkg_op_to_str(txn->op),
                     ospkg_state_to_str(txn->state),
                     txn->name,
                     txn->target_version[0] ? txn->target_version : "-",
                     txn->prev_version[0] ? txn->prev_version : "-",
                     ospkg_type_to_str(txn->type),
                     txn->pkg_sha256[0] ? txn->pkg_sha256 : "-",
                     txn->commit_db_sha256[0] ? txn->commit_db_sha256 : "-",
                     txn->backup_manifest ? 1 : 0,
                     txn->commit_db_changed ? 1 : 0,
                     txn->post_commit_links ? 1 : 0,
                     txn->reboot_required ? 1 : 0,
                     txn->discard_backup ? 1 : 0);
    if (n <= 0 || (size_t)n >= sizeof(body)) {
        return -1;
    }
    return ospkg_write_file_atomic(p, body, (size_t)n, 0644);
}

int ospkg_txn_remove(const ospkg_ctx_t *ctx)
{
    char p[OSPKG_MAX_PATH];
    if (ospkg_pkg_path(ctx, "state/txn.log", p, sizeof(p)) != 0) {
        return -1;
    }
    if (unlink(p) != 0 && errno != ENOENT) {
        return -1;
    }
    (void)ospkg_fsync_dir_of(p);
    return 0;
}
