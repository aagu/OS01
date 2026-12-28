#ifndef OS01_PACKAGES_PARSE_H
#define OS01_PACKAGES_PARSE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PKG_MAX_ITEMS      512u
#define PKG_MAX_FILES      512u
#define PKG_NAME_MAX       64u
#define PKG_VER_MAX        48u
#define PKG_TYPE_MAX       24u
#define PKG_FILE_PATH_MAX  256u

typedef enum {
    PKG_STATUS_AVAILABLE = 0,
    PKG_STATUS_INSTALLED,
    PKG_STATUS_UPGRADABLE,
} pkg_status_t;

typedef enum {
    PKG_FILTER_ALL = 0,
    PKG_FILTER_INSTALLED,
    PKG_FILTER_UPGRADABLE,
    PKG_FILTER_AVAILABLE,
    PKG_FILTER_COUNT,
} pkg_filter_t;

typedef struct {
    char name[PKG_NAME_MAX];
    char version[PKG_VER_MAX];
    char avail_version[PKG_VER_MAX];
    char type[PKG_TYPE_MAX];
    pkg_status_t status;
} pkg_item_t;

typedef struct {
    pkg_item_t items[PKG_MAX_ITEMS];
    size_t count;
    size_t installed_count;
    size_t upgradable_count;
    size_t available_count;
} pkg_list_t;

typedef enum {
    PKG_FILE_REGULAR = 0,
    PKG_FILE_SYMLINK,
} pkg_file_kind_t;

typedef struct {
    pkg_file_kind_t kind;
    char path[PKG_FILE_PATH_MAX];
    char mode_or_target[128];
    char disp[24];
    uint64_t size;
} pkg_file_entry_t;

typedef struct {
    pkg_file_entry_t entries[PKG_MAX_FILES];
    size_t count;
} pkg_file_list_t;

/* All 9 ospkg verify anomaly tags from user/ospkg/ospkg_db.c:1110-1236. */
typedef enum {
    PKG_VERIFY_TAG_UNKNOWN = 0,
    PKG_VERIFY_TAG_MISSING,
    PKG_VERIFY_TAG_TYPE_MISMATCH,
    PKG_VERIFY_TAG_UNREADABLE,
    PKG_VERIFY_TAG_MODIFIED,
    PKG_VERIFY_TAG_MODE_MISMATCH,
    PKG_VERIFY_TAG_MODIFIED_CONFIG,
    PKG_VERIFY_TAG_MISSING_LIST,
    PKG_VERIFY_TAG_INVALID_LIST,
    PKG_VERIFY_TAG_UNTRUSTED_LIST,
    PKG_VERIFY_TAG_COUNT,
} pkg_verify_tag_t;

typedef struct {
    uint32_t total;
    uint32_t by_tag[PKG_VERIFY_TAG_COUNT];
} pkg_verify_summary_t;

/* Exit code mapping from user/ospkg/ospkg.h:15-19. */
typedef enum {
    PKG_OSPKG_OK          = 0,
    PKG_OSPKG_ERR_IO      = 1,
    PKG_OSPKG_ERR_VERIFY  = 2,
    PKG_OSPKG_ERR_LOCK    = 3,
    PKG_OSPKG_ERR_RECOVER = 4,
} pkg_ospkg_exit_t;

void pkg_list_clear(pkg_list_t *list);
bool pkg_parse_list_line(const char *line, pkg_item_t *out);
void pkg_parse_list_text(const char *text, pkg_list_t *out);

void pkg_file_list_clear(pkg_file_list_t *fl);
bool pkg_parse_files_line(const char *line, pkg_file_entry_t *out);
void pkg_parse_files_text(const char *text, pkg_file_list_t *out);

void pkg_verify_summary_reset(pkg_verify_summary_t *sum);
pkg_verify_tag_t pkg_parse_verify_line(const char *line);
void pkg_parse_verify_text(const char *text, pkg_verify_summary_t *sum);

bool pkg_item_matches_filter(const pkg_item_t *item, pkg_filter_t filter,
                             const char *query);

const char *pkg_exit_code_message(int exit_code);
void pkg_format_size(uint64_t bytes, char *buf, size_t cap);

#endif
