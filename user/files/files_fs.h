/*
 * user/files/files_fs.h — POSIX filesystem & /proc/mounts adapter (GUI-6F)
 *
 * Pure C11, zero floating-point, bounded PATH_MAX (256) path handling.
 */
#ifndef OS01_FILES_FS_H
#define OS01_FILES_FS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FILES_PATH_MAX          256u
#define FILES_NAME_MAX          128u
#define FILES_MAX_ENTRIES       1024u
#define FILES_MAX_MOUNTS        16u
#define FILES_PREVIEW_MAX_BYTES 32768u

typedef enum {
    FILES_KIND_FILE = 0,
    FILES_KIND_DIR,
    FILES_KIND_SYMLINK,
    FILES_KIND_OTHER,
} files_entry_kind_t;

typedef struct files_entry {
    char               name[FILES_NAME_MAX];
    files_entry_kind_t kind;
    uint64_t           size;
    uint32_t           mode;
    int64_t            mtime;
} files_entry_t;

typedef struct files_mount {
    char device[64];
    char mountpoint[FILES_PATH_MAX];
    char fstype[32];
    bool external; /* true for /mnt/ or removable block mounts */
} files_mount_t;

typedef struct files_preview {
    char     text[FILES_PREVIEW_MAX_BYTES + 1u];
    size_t   len;
    uint64_t total_size;
    bool     is_binary;
    bool     truncated;
} files_preview_t;

/* Path validation & normalization (locked to FILES_PATH_MAX = 256). */
int  files_path_normalize(const char *in, char *out, size_t cap);
int  files_path_join(const char *dir, const char *name, char *out, size_t cap);
int  files_path_parent(const char *path, char *out, size_t cap);
bool files_name_is_valid(const char *name);

/* Directory listing & /proc/mounts parsing. */
int  files_fs_list_dir(const char *dir_path, bool show_hidden,
                       files_entry_t *out, size_t cap, size_t *out_count);
int  files_fs_parse_mounts_stream(FILE *fp, files_mount_t *out,
                                  size_t cap, size_t *out_count);
int  files_fs_read_mounts(files_mount_t *out, size_t cap, size_t *out_count);

/* File operations. */
int  files_fs_mkdir(const char *dir_path, const char *name);
int  files_fs_rename(const char *dir_path, const char *old_name, const char *new_name);
int  files_fs_delete(const char *full_path, bool is_dir);
int  files_fs_copy_file(const char *src_path, const char *dst_dir, const char *dst_name);
int  files_fs_move_entry(const char *src_path, const char *dst_dir, const char *dst_name);
int  files_fs_unmount(const char *mountpoint);

/* Read-only preview (up to 32 KiB) & binary sniffing. */
bool files_fs_sniff_binary(const uint8_t *buf, size_t len);
int  files_fs_read_preview(const char *full_path, files_preview_t *out);

/* Integer-only human-readable size formatter (e.g. "4.2 KiB", "128 B"). */
void files_fmt_size(uint64_t bytes, char *out, size_t cap);
const char *files_kind_label(files_entry_kind_t kind);

#ifdef __cplusplus
}
#endif

#endif /* OS01_FILES_FS_H */
