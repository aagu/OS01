#ifndef OS01_BUGREPORT_H
#define OS01_BUGREPORT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define BUGREPORT_DEFAULT_CONF     "/etc/bugreport.conf"
#define BUGREPORT_DEFAULT_TIMEOUT  15
#define BUGREPORT_MAX_TIMEOUT      300
#define BUGREPORT_CMD_TIMEOUT_MS   5000
#define BUGREPORT_IO_BUF_SIZE      4096u
#define BUGREPORT_DMESG_CAP        (128u * 1024u)
#define BUGREPORT_ITEM_CAP         (64u * 1024u)
#define BUGREPORT_MAX_ITEMS        256u

struct bugreport_config {
    char server_url[256];
    char token[128];
    char note[256];
    char out_path[256];
    int  timeout_sec;
    bool no_upload;
    bool keep_local;
};

struct bugreport_url {
    char     host[128];
    uint16_t port;
    char     path[128];
};

struct bugreport_item {
    char     path[128];
    char     status[16]; /* "ok", "skipped", "timeout", "error" */
    uint64_t bytes;
    uint64_t duration_ms;
    int      err_code;
};

struct bugreport_manifest {
    uint64_t timestamp_utc;
    char     boot_id[64];
    char     platform[64];
    char     sysname[64];
    char     nodename[64];
    char     release[64];
    char     version[64];
    char     machine[64];
    char     note[256];
    char     compression[16]; /* "gzip" or "none" */
    struct bugreport_item items[BUGREPORT_MAX_ITEMS];
    size_t   item_count;
};

/* config.c — host-testable pure logic */
void bugreport_config_init(struct bugreport_config *cfg);
int  bugreport_config_parse_buf(const char *buf, struct bugreport_config *cfg);
int  bugreport_config_load_file(const char *path, struct bugreport_config *cfg);
int  bugreport_parse_url(const char *url, struct bugreport_url *out);
size_t bugreport_json_escape(const char *src, char *dst, size_t dst_cap);

/* tar.c — ustar header encoder (host-testable) + streaming gzip writer */
int  bugreport_tar_format_header(uint8_t hdr[512], const char *name,
                                 uint32_t mode, uint64_t size,
                                 uint64_t mtime, char typeflag);
int  bugreport_create_archive(const char *stage_dir, const char *root_prefix,
                              const char *out_path, bool *used_gzip);

/* collect.c — fault-isolated diagnostic collector */
int  bugreport_collect_all(const char *stage_dir, const char *note,
                           struct bugreport_manifest *mf);
int  bugreport_write_manifest(const char *stage_dir,
                              const struct bugreport_manifest *mf);
void bugreport_rm_rf(const char *path);

/* http.c — non-blocking HTTP/1.1 LAN uploader */
int  bugreport_http_upload(const struct bugreport_url *url,
                           const char *archive_path,
                           const char *filename,
                           const char *content_type,
                           const char *token,
                           int timeout_sec,
                           int *out_status,
                           char *resp_body,
                           size_t resp_body_cap);

#endif /* OS01_BUGREPORT_H */
