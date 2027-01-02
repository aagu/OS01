#ifndef OSPKG_H
#define OSPKG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

/* v2 internal mode for test-only local repo (host tests or OS01_SYSTEST) */
#if defined(OS01_HOST_TEST) || defined(OS01_SYSTEST)
#define OSPKG_TEST_LOCAL_REPO 1
#endif

/* Standard exit codes (design-spec §7) */
#define OSPKG_OK          0
#define OSPKG_ERR_IO      1
#define OSPKG_ERR_VERIFY  2
#define OSPKG_ERR_LOCK    3
#define OSPKG_ERR_RECOVER 4

/* Hard parsing and extraction limits (design-spec §2.2, §3.1, §3.2) */
#define OSPKG_INDEX_MAX_BYTES     (1024U * 1024U)
#define OSPKG_INDEX_MAX_LINE      1024U
#define OSPKG_INDEX_MAX_RECORDS   4096U

#define OSPKG_PKGINFO_MAX_BYTES   8192U
#define OSPKG_PKGINFO_MAX_LINE    1024U

#define OSPKG_MAX_DEPS            16U
#define OSPKG_MAX_NAME            65U
#define OSPKG_MAX_VER             48U
#define OSPKG_MAX_ARCH            16U
#define OSPKG_MAX_PLATFORM        32U
#define OSPKG_MAX_ABI             32U
#define OSPKG_MAX_DOMAIN          16U
#define OSPKG_MAX_TARGET          32U
#define OSPKG_MAX_SNAPSHOT        64U
#define OSPKG_MAX_DISPOSITION     32U
#define OSPKG_MAX_SHA256          65U
#define OSPKG_MAX_PATH            512U
#define OSPKG_MAX_URL             512U
#define OSPKG_MAX_DESC            256U
#define OSPKG_MAX_LICENSE         96U
#define OSPKG_MAX_LIST_RAW        1024U
#define OSPKG_MAX_PARTITION       16U
#define OSPKG_MAX_SYMLINK_TARGET  OSPKG_MAX_PATH

#define OSPKG_MAX_UNPACK_BYTES    (64ULL * 1024ULL * 1024ULL)
#define OSPKG_MAX_FILE_BYTES      (32ULL * 1024ULL * 1024ULL)
#define OSPKG_MAX_ARCHIVE_ENTRIES 1024U

typedef enum {
    OSPKG_TYPE_UNKNOWN = 0,
    OSPKG_TYPE_LIB     = 1,
    OSPKG_TYPE_USER    = 2,
    OSPKG_TYPE_CONFIG  = 3,
    OSPKG_TYPE_KERNEL  = 4,
    OSPKG_TYPE_BOOT    = 5,
} ospkg_type_t;

typedef enum {
    OSPKG_NODE_UNKNOWN = 0,
    OSPKG_NODE_FILE    = 1,
    OSPKG_NODE_SYMLINK = 2,
    OSPKG_NODE_DIR     = 3,
} ospkg_node_kind_t;

typedef enum {
    OSPKG_DEP_ANY = 0,
    OSPKG_DEP_GE  = 1,
    OSPKG_DEP_EQ  = 2,
} ospkg_dep_op_t;

typedef struct {
    uint32_t major;
    uint32_t minor;
    uint32_t patch;
    bool     has_rc;
    uint32_t rc;
} ospkg_ver_t;

typedef struct {
    char           name[OSPKG_MAX_NAME];
    ospkg_dep_op_t op;
    bool           has_min_ver;
    ospkg_ver_t    min_ver;
    char           min_ver_str[OSPKG_MAX_VER];
} ospkg_dep_t;

typedef struct {
    int          format;              /* 1 (legacy INDEX.txt) or 2 (INDEX.v2) */
    char         name[OSPKG_MAX_NAME];
    char         version_str[OSPKG_MAX_VER];
    ospkg_ver_t  version;
    int          revision;
    char         domain[OSPKG_MAX_DOMAIN];
    char         arch[OSPKG_MAX_ARCH];
    char         platform[OSPKG_MAX_PLATFORM];
    char         abi[OSPKG_MAX_ABI];
    ospkg_type_t type;
    uint64_t     size;
    char         sha256[OSPKG_MAX_SHA256];
    char         filename[OSPKG_MAX_PATH];
    char         deps_raw[OSPKG_INDEX_MAX_LINE];
    ospkg_dep_t  deps[OSPKG_MAX_DEPS];
    size_t       dep_count;
    char         conflicts_raw[OSPKG_INDEX_MAX_LINE];
    ospkg_dep_t  conflicts[OSPKG_MAX_DEPS];
    size_t       conflict_count;
    char         manifest_sha256[OSPKG_MAX_SHA256];
} ospkg_index_entry_t;

typedef struct {
    int          format;
    char         snapshot[OSPKG_MAX_SNAPSHOT];
    char         target[OSPKG_MAX_TARGET];
    char         arch[OSPKG_MAX_ARCH];
    char         platform[OSPKG_MAX_PLATFORM];
    char         abi[OSPKG_MAX_ABI];
    ospkg_index_entry_t *entries;
    size_t               count;
    size_t               cap;
} ospkg_index_t;

typedef struct {
    int          pkg_format;
    char         domain[OSPKG_MAX_DOMAIN];
    char         name[OSPKG_MAX_NAME];
    char         version_str[OSPKG_MAX_VER];
    ospkg_ver_t  version;
    int          revision;
    char         arch[OSPKG_MAX_ARCH];
    char         platform[OSPKG_MAX_PLATFORM];
    char         abi[OSPKG_MAX_ABI];
    ospkg_type_t type;
    int          reboot_required;
    char         deps_raw[OSPKG_PKGINFO_MAX_LINE];
    ospkg_dep_t  deps[OSPKG_MAX_DEPS];
    size_t       dep_count;
    char         conflicts_raw[OSPKG_PKGINFO_MAX_LINE];
    ospkg_dep_t  conflicts[OSPKG_MAX_DEPS];
    size_t       conflict_count;
    char         description[OSPKG_MAX_DESC];
    char         manifest_sha256[OSPKG_MAX_SHA256];
    int          protected_flag;
    int          test_only;
    char         license[OSPKG_MAX_LICENSE];
    char         license_files_raw[OSPKG_MAX_LIST_RAW];
    char         config_files_raw[OSPKG_MAX_LIST_RAW];
    char         instance_dirs_raw[OSPKG_MAX_LIST_RAW];
    char         services_raw[OSPKG_MAX_LIST_RAW];
    char         startup_raw[OSPKG_MAX_LIST_RAW];
    char         applets_raw[OSPKG_MAX_LIST_RAW];
    char         replaces_raw[OSPKG_INDEX_MAX_LINE];
    char         replaces[OSPKG_MAX_DEPS][OSPKG_MAX_NAME];
    size_t       replace_count;
} ospkg_pkginfo_t;

typedef struct {
    int          format;              /* 1 (legacy installed.db) or 2 */
    char         name[OSPKG_MAX_NAME];
    char         version_str[OSPKG_MAX_VER];
    ospkg_ver_t  version;
    int          revision;
    char         domain[OSPKG_MAX_DOMAIN];
    char         arch[OSPKG_MAX_ARCH];
    char         platform[OSPKG_MAX_PLATFORM];
    char         abi[OSPKG_MAX_ABI];
    ospkg_type_t type;
    char         sha256[OSPKG_MAX_SHA256];
    uint64_t     install_epoch;
    char         disposition[OSPKG_MAX_DISPOSITION];
    char         deps_raw[OSPKG_INDEX_MAX_LINE];
    ospkg_dep_t  deps[OSPKG_MAX_DEPS];
    size_t       dep_count;
    char         conflicts_raw[OSPKG_INDEX_MAX_LINE];
    ospkg_dep_t  conflicts[OSPKG_MAX_DEPS];
    size_t       conflict_count;
    char         manifest_sha256[OSPKG_MAX_SHA256];
} ospkg_db_entry_t;

typedef struct {
    int              format;
    char             target[OSPKG_MAX_TARGET];
    char             arch[OSPKG_MAX_ARCH];
    char             platform[OSPKG_MAX_PLATFORM];
    char             abi[OSPKG_MAX_ABI];
    char             snapshot[OSPKG_MAX_SNAPSHOT];
    ospkg_db_entry_t *entries;
    size_t            count;
    size_t            cap;
} ospkg_db_t;

typedef struct {
    ospkg_node_kind_t kind;
    char     partition[OSPKG_MAX_PARTITION];
    char     sha256[OSPKG_MAX_SHA256];
    char     target[OSPKG_MAX_SYMLINK_TARGET];
    char     path[OSPKG_MAX_PATH]; /* canonical absolute path starting with '/' */
    char     owner[OSPKG_MAX_NAME];
    mode_t   mode;
    uint64_t size;
    char     config_baseline[OSPKG_MAX_SHA256];
    char     disposition[OSPKG_MAX_DISPOSITION];
} ospkg_file_entry_t;

typedef struct {
    int                format;       /* 1 (sha<TAB>path) or 2 */
    char               owner[OSPKG_MAX_NAME];
    ospkg_file_entry_t *entries;
    size_t             count;
    size_t             cap;
} ospkg_file_list_t;

typedef enum {
    OSPKG_OP_NONE = 0,
    OSPKG_OP_INSTALL,
    OSPKG_OP_UPGRADE,
    OSPKG_OP_REMOVE,
    OSPKG_OP_ROLLBACK,
    OSPKG_OP_PURGE,
    OSPKG_OP_RETIRE,
} ospkg_op_t;

typedef enum {
    OSPKG_STATE_IDLE = 0,
    OSPKG_STATE_DOWNLOAD,
    OSPKG_STATE_VERIFY,
    OSPKG_STATE_STAGE,
    OSPKG_STATE_BACKUP,
    OSPKG_STATE_COMMIT,
    OSPKG_STATE_ROLLBACK_APPLY,
    OSPKG_STATE_CLEANUP,
    OSPKG_STATE_COMMITTED,
} ospkg_state_t;

typedef struct {
    char          txn_id[64];
    ospkg_op_t    op;
    ospkg_state_t state;
    char          name[OSPKG_MAX_NAME];
    char          target_version[OSPKG_MAX_VER];
    char          prev_version[OSPKG_MAX_VER];
    ospkg_type_t  type;
    char          pkg_sha256[OSPKG_MAX_SHA256];
    char          commit_db_sha256[OSPKG_MAX_SHA256];
    int           backup_manifest;
    int           commit_db_changed;
    int           post_commit_links;
    int           reboot_required;
    int           discard_backup;
} ospkg_txn_t;

typedef struct {
    int  fd;
    bool using_flock;
    bool using_dir_lock;
    char lock_path[OSPKG_MAX_PATH];
} ospkg_lock_t;

typedef struct {
    char root[OSPKG_MAX_PATH];     /* "" for "/", or "/tmp/..." without trailing '/' */
    char arch[OSPKG_MAX_ARCH];
    char platform[OSPKG_MAX_PLATFORM];
    char abi[OSPKG_MAX_ABI];
    char target[OSPKG_MAX_TARGET];
    char snapshot[OSPKG_MAX_SNAPSHOT];
    bool has_platform;
    char boot_id[64];
    bool force;
    bool allow_downgrade;
    bool dry_run;
    bool local_repo_mode;
    char local_repo[OSPKG_MAX_PATH];
    bool dev_repo_mode;
    char dev_repo_url[OSPKG_MAX_URL];
    bool no_time_sync;
    char ntp_server[256];
    char repo_conf_override[OSPKG_MAX_PATH];
    uint32_t fetch_timeout_sec;
    uint32_t fetch_retries;
} ospkg_ctx_t;

typedef struct {
    const char *key_id;
    const char *channel;
    const char *public_key;
} ospkg_trust_key_t;

typedef struct {
    int  sequence;
    char channel[16];
    char arch[OSPKG_MAX_ARCH];
    char platform[OSPKG_MAX_PLATFORM];
    char abi[OSPKG_MAX_ABI];
    char snapshot[OSPKG_MAX_SNAPSHOT];
    char release_sha256[OSPKG_MAX_SHA256];
    char key_id[64];
} ospkg_channel_current_t;

typedef struct {
    char profile[OSPKG_MAX_TARGET];
    char target[OSPKG_MAX_TARGET];
    char arch[OSPKG_MAX_ARCH];
    char platform[OSPKG_MAX_PLATFORM];
    char abi[OSPKG_MAX_ABI];
    char recipes_commit[41];
    char sdk_sha256[OSPKG_MAX_SHA256];
    char index[OSPKG_MAX_PATH];
    char index_sha256[OSPKG_MAX_SHA256];
} ospkg_release_target_t;

/* ---- ospkg_util.c ---- */
void ospkg_ctx_init(ospkg_ctx_t *ctx, const char *root_opt);
bool ospkg_is_offline_root(const ospkg_ctx_t *ctx);
const char *ospkg_channel_platform(const ospkg_ctx_t *ctx);
int  ospkg_join_root(const ospkg_ctx_t *ctx, const char *abs_path,
                     char *out, size_t out_sz);
int  ospkg_pkg_path(const ospkg_ctx_t *ctx, const char *rel,
                    char *out, size_t out_sz);
int  ospkg_read_platform(const ospkg_ctx_t *ctx, char *out, size_t out_sz);
int  ospkg_read_boot_id(const ospkg_ctx_t *ctx, char *out, size_t out_sz);
void ospkg_sync_all(void);
int  ospkg_fsync_dir_of(const char *path);
int  ospkg_fsync_dir(const char *dir_path);
int  ospkg_mkdir_p(const char *path, mode_t mode);
int  ospkg_rm_rf(const char *path);
int  ospkg_read_file_all(const char *path, size_t max_bytes,
                         char **out_buf, size_t *out_len);
int  ospkg_write_file_atomic(const char *path, const void *data, size_t len, mode_t mode);
int  ospkg_copy_file(const char *src, const char *dst, mode_t mode);
int  ospkg_sha256_buf(const void *data, size_t len, char out_hex[OSPKG_MAX_SHA256]);
int  ospkg_sha256_file(const char *path, char out_hex[OSPKG_MAX_SHA256]);
int  ospkg_boot_alt_path(const char *boot_path, const char *ext3,
                         char *out, size_t out_sz);
bool ospkg_is_protected_dir(const char *abs_path);
void ospkg_maybe_fail(const char *failpoint);
int  ospkg_write_symlink_atomic(const char *path, const char *target);
int  ospkg_lock_probe_readonly(const ospkg_ctx_t *ctx);

/* ---- ospkg_progress.c ---- */
void ospkg_progress_init(bool quiet);
bool ospkg_progress_enabled(void);
void ospkg_progress_clear(void);
void ospkg_progress_stage(const char *fmt, ...);
void ospkg_progress_download_begin(const char *fmt, uint64_t total, ...);
void ospkg_progress_download_update(uint64_t received);
void ospkg_progress_work(const char *label, size_t done, size_t total);
#ifdef OS01_HOST_TEST
void ospkg_progress_test_force(bool enabled);
void ospkg_progress_test_clear_force(void);
#endif

/* ---- ospkg_index.c ---- */
bool ospkg_validate_name(const char *s);
bool ospkg_validate_sha256(const char *s);
bool ospkg_validate_arch(const char *s);
bool ospkg_validate_platform(const char *s);
bool ospkg_validate_abi(const char *s);
bool ospkg_validate_domain(const char *s);
bool ospkg_validate_target(const char *s);
bool ospkg_validate_filename(const char *s);
bool ospkg_validate_abs_path(const char *s);
ospkg_type_t ospkg_type_from_str(const char *s);
const char  *ospkg_type_to_str(ospkg_type_t t);
int  ospkg_parse_ver(const char *s, ospkg_ver_t *out);
int  ospkg_cmp_ver(const ospkg_ver_t *a, const ospkg_ver_t *b);
int  ospkg_parse_deps(const char *s, ospkg_dep_t *out, size_t max_deps, size_t *out_count);
int  ospkg_parse_deps_ex(const char *s, bool allow_eq, ospkg_dep_t *out,
                         size_t max_deps, size_t *out_count);
bool ospkg_dep_satisfied(const char *installed_version, const ospkg_dep_t *dep);
int  ospkg_parse_sources_conf(const char *buf, size_t len, char *out_url, size_t out_sz);
int  ospkg_load_sources_conf(const ospkg_ctx_t *ctx, char *out_url, size_t out_sz);
void ospkg_index_free(ospkg_index_t *idx);
int  ospkg_parse_index_buf(const char *buf, size_t len, const char *host_arch,
                           ospkg_index_t *out);
int  ospkg_parse_index_v2_buf(const char *buf, size_t len,
                              const char *req_arch, const char *req_platform,
                              const char *req_abi, const char *req_target,
                              ospkg_index_t *out);
int  ospkg_parse_index_v2_signed_buf(const char *buf, size_t len,
                                     const ospkg_ctx_t *ctx, const char *snapshot,
                                     ospkg_index_t *out);
int  ospkg_load_index(const ospkg_ctx_t *ctx, ospkg_index_t *out);
#ifdef OSPKG_TEST_LOCAL_REPO
int  ospkg_load_local_repo_index(const ospkg_ctx_t *ctx, const char *repo_dir,
                                 ospkg_index_t *out);
#endif
const ospkg_index_entry_t *ospkg_index_find(const ospkg_index_t *idx, const char *name);
int  ospkg_topo_sort(const ospkg_index_entry_t *const *items, size_t count,
                     size_t *out_order);

/* ---- ospkg_pkg.c ---- */
void ospkg_file_list_free(ospkg_file_list_t *fl);
int  ospkg_file_list_push(ospkg_file_list_t *fl, const char *path,
                          const char *sha256, mode_t mode, uint64_t size);
int  ospkg_file_list_push_node(ospkg_file_list_t *fl, const ospkg_file_entry_t *ent);
ospkg_file_entry_t *ospkg_file_list_find(ospkg_file_list_t *fl, const char *path);
const ospkg_file_entry_t *ospkg_file_list_find_const(const ospkg_file_list_t *fl,
                                                     const char *path);
int  ospkg_parse_pkginfo_buf(const char *buf, size_t len, ospkg_pkginfo_t *out);
int  ospkg_parse_manifest_buf(const char *buf, size_t len, ospkg_file_list_t *out);
bool ospkg_pkginfo_list_has(const char *raw, const char *item);
int  ospkg_verify_and_stage_pkg(const ospkg_ctx_t *ctx,
                                const char *archive_path,
                                const ospkg_index_entry_t *expected,
                                const char *stage_dir,
                                ospkg_pkginfo_t *out_info,
                                ospkg_file_list_t *out_files,
                                uint64_t *out_total_bytes);
int  ospkg_verify_and_scan_pkg(const ospkg_ctx_t *ctx,
                               const char *archive_path,
                               const ospkg_index_entry_t *expected,
                               bool stage_files,
                               const char *stage_dir,
                               ospkg_pkginfo_t *out_info,
                               ospkg_file_list_t *out_files,
                               uint64_t *out_total_bytes);

/* ---- ospkg_db.c ---- */
void ospkg_db_free(ospkg_db_t *db);
int  ospkg_db_load(const ospkg_ctx_t *ctx, ospkg_db_t *db);
int  ospkg_db_serialize(const ospkg_ctx_t *ctx, const ospkg_db_t *db,
                        char **out_buf, size_t *out_len);
int  ospkg_db_content_sha256(const ospkg_ctx_t *ctx, const ospkg_db_t *db,
                             char out_hex[OSPKG_MAX_SHA256]);
int  ospkg_db_file_sha256(const ospkg_ctx_t *ctx,
                          char out_hex[OSPKG_MAX_SHA256]);
int  ospkg_db_save(const ospkg_ctx_t *ctx, const ospkg_db_t *db);
ospkg_db_entry_t *ospkg_db_find(ospkg_db_t *db, const char *name);
const ospkg_db_entry_t *ospkg_db_find_const(const ospkg_db_t *db, const char *name);
int  ospkg_db_upsert(ospkg_db_t *db, const ospkg_db_entry_t *ent);
int  ospkg_db_remove(ospkg_db_t *db, const char *name);
int  ospkg_db_format_entry(const ospkg_db_entry_t *ent, char *out, size_t out_sz);
int  ospkg_db_parse_entry_line(const char *line, ospkg_db_entry_t *out);

int  ospkg_files_list_load(const char *path, ospkg_file_list_t *out);
int  ospkg_files_list_save(const char *path, const ospkg_file_list_t *fl);
int  ospkg_check_file_conflicts(const ospkg_ctx_t *ctx, const char *self_name,
                                const ospkg_file_list_t *new_files);
int  ospkg_check_file_conflicts_ex(const ospkg_ctx_t *ctx, const char *self_name,
                                   const ospkg_file_list_t *new_files,
                                   const char *const *exempt_owners,
                                   size_t exempt_count);
int  ospkg_check_disk_conflicts(const ospkg_ctx_t *ctx,
                                const ospkg_file_list_t *new_files);
int  ospkg_system_list_resolve_read_path(const ospkg_ctx_t *ctx,
                                         char *out, size_t out_sz);
int  ospkg_system_link_lookup(const ospkg_ctx_t *ctx, const char *abs_path,
                              char *out_target, size_t out_sz);
int  ospkg_restore_system_links(const ospkg_ctx_t *ctx, const ospkg_db_t *db,
                                const char *skip_owner);
int  ospkg_sync_system_links(const ospkg_ctx_t *ctx, const ospkg_db_t *db);
int  ospkg_owner_query(const ospkg_ctx_t *ctx, const char *abs_path);
int  ospkg_files_query(const ospkg_ctx_t *ctx, const char *name);
int  ospkg_verify_installed(const ospkg_ctx_t *ctx);

int  ospkg_reboot_pending_read(const ospkg_ctx_t *ctx, char *out_bid, size_t out_sz);
int  ospkg_reboot_pending_write(const ospkg_ctx_t *ctx);
int  ospkg_reboot_pending_clear(const ospkg_ctx_t *ctx);
void ospkg_reboot_pending_reconcile(const ospkg_ctx_t *ctx);

int  ospkg_lock_acquire(const ospkg_ctx_t *ctx, ospkg_lock_t *lk);
void ospkg_lock_release(ospkg_lock_t *lk);

/* ---- ospkg_txn.c ---- */
const char   *ospkg_op_to_str(ospkg_op_t op);
ospkg_op_t    ospkg_op_from_str(const char *s);
const char   *ospkg_state_to_str(ospkg_state_t st);
ospkg_state_t ospkg_state_from_str(const char *s);
bool ospkg_txn_exists(const ospkg_ctx_t *ctx);
bool ospkg_retire_pending_exists(const ospkg_ctx_t *ctx);
bool ospkg_has_incomplete_txn(const ospkg_ctx_t *ctx);
int  ospkg_txn_load(const ospkg_ctx_t *ctx, ospkg_txn_t *out);
int  ospkg_txn_save(const ospkg_ctx_t *ctx, const ospkg_txn_t *txn);
int  ospkg_txn_remove(const ospkg_ctx_t *ctx);
void ospkg_txn_clean_orphan_tmp(const ospkg_ctx_t *ctx);

/* ---- ospkg_fetch.c ---- */
#define OSPKG_FETCH_DEFAULT_TIMEOUT_SEC     300u
#define OSPKG_FETCH_DEFAULT_MEM_TIMEOUT_SEC 60u
#define OSPKG_FETCH_DEFAULT_RETRIES         2u
#define OSPKG_FETCH_MIN_TIMEOUT_SEC         5u
#define OSPKG_FETCH_MAX_TIMEOUT_SEC         3600u
#define OSPKG_FETCH_MAX_RETRIES             10u

void ospkg_fetch_set_policy(uint32_t max_time_sec, uint32_t retries);
int  ospkg_fetch_url(const char *url, const char *dest_path, uint64_t max_bytes);
int  ospkg_fetch_url_mem(const char *url, size_t max_bytes,
                         char **out_buf, size_t *out_len);

/* ---- ospkg_time.c ---- */
#define OSPKG_TIME_FLOOR_EPOCH 1735689600ULL /* 2025-01-01T00:00:00Z */
#define OSPKG_TIME_CEIL_EPOCH  4102444800ULL /* 2100-01-01T00:00:00Z */

int  ospkg_parse_sntp_reply(const uint8_t *buf, size_t len,
                            const uint8_t expected_orig[8],
                            uint64_t *out_epoch);
int  ospkg_parse_http_date(const char *val, uint64_t *out_epoch);
int  ospkg_parse_http_date_headers(const char *headers, size_t len,
                                   uint64_t *out_epoch);
int  ospkg_sync_time(const ospkg_ctx_t *ctx, const char *ntp_override,
                     uint64_t *out_epoch);
void ospkg_maybe_sync_clock_for_url(const ospkg_ctx_t *ctx, const char *url);
#ifdef OS01_HOST_TEST
void ospkg_time_set_hooks(int (*get_rt)(uint64_t *out_epoch),
                          int (*set_rt)(uint64_t epoch));
void ospkg_time_reset_auto_guard(void);
#endif

/* ---- ospkg_verify.c (statically linked mbedTLS ECDSA P-256) ---- */
int  ospkg_verify_ecdsa_sha256(const char *public_key_hex,
                               const char *r_hex, const char *s_hex,
                               const void *msg, size_t msg_len);
bool ospkg_validate_snapshot_id(const char *s);
int  ospkg_parse_verify_current(const ospkg_ctx_t *ctx, const char *channel,
                                const char *buf, size_t len,
                                ospkg_channel_current_t *out);
int  ospkg_verify_release(const ospkg_ctx_t *ctx,
                          const ospkg_channel_current_t *current,
                          const char *release_buf, size_t release_len,
                          const char *sig_buf, size_t sig_len,
                          ospkg_release_target_t *out);

/* ---- ospkg_repo.c (signed channel configuration, cache and update) ---- */
int  ospkg_repo_conf_exists(const ospkg_ctx_t *ctx);
int  ospkg_load_repo_conf(const ospkg_ctx_t *ctx, char *out_url, size_t url_sz,
                          char *out_channel, size_t channel_sz);
int  ospkg_update_signed_repo(const ospkg_ctx_t *ctx);
int  ospkg_load_signed_index(const ospkg_ctx_t *ctx, const char *channel,
                             ospkg_index_t *out);
bool ospkg_is_valid_repo_url(const char *u);
int  ospkg_fetch_dev_index(const ospkg_ctx_t *ctx, ospkg_index_t *out);

/* ---- ospkg_apply.c ---- */
int  ospkg_apply_package(const ospkg_ctx_t *ctx,
                         const char *repo_url,
                         const ospkg_index_entry_t *entry,
                         ospkg_db_t *db,
                         ospkg_op_t op);
int  ospkg_apply_remove(const ospkg_ctx_t *ctx, const char *name, ospkg_db_t *db);
int  ospkg_apply_rollback(const ospkg_ctx_t *ctx, const char *name, ospkg_db_t *db);
int  ospkg_recover(const ospkg_ctx_t *ctx);
int  ospkg_preflight_plan(const ospkg_ctx_t *ctx, ospkg_db_t *db,
                          const ospkg_index_entry_t *const *plan,
                          size_t plan_count,
                          const char *const *root_names, size_t root_count,
                          const ospkg_pkginfo_t *infos,
                          const ospkg_file_list_t *file_lists);
int  ospkg_apply_plan(const ospkg_ctx_t *ctx, const char *repo_url,
                      const ospkg_index_entry_t *const *plan, size_t plan_count,
                      const char *const *root_names, size_t root_count,
                      ospkg_db_t *db);
int  ospkg_apply_remove_ex(const ospkg_ctx_t *ctx, const char *name,
                           ospkg_db_t *db, bool purge, bool dry_run);
int  ospkg_apply_autoremove(const ospkg_ctx_t *ctx, ospkg_db_t *db, bool dry_run);
int  ospkg_prepare_archive_path(const ospkg_ctx_t *ctx, const char *repo_url,
                                const ospkg_index_entry_t *entry, bool dry_run,
                                char *out_path, size_t out_sz);

/* Entry point exposed for host tests */
int  ospkg_main(int argc, char **argv);

#endif /* OSPKG_H */
