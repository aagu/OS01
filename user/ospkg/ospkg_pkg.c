#include "ospkg.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "mbedtls/sha256.h"
#include "ospkg_codec.h"

void ospkg_file_list_free(ospkg_file_list_t *fl)
{
    if (!fl) return;
    free(fl->entries);
    fl->entries = NULL;
    fl->count = 0;
    fl->cap = 0;
}

int ospkg_file_list_push_node(ospkg_file_list_t *fl, const ospkg_file_entry_t *ent)
{
    if (fl->count == fl->cap) {
        size_t ncap = fl->cap ? fl->cap * 2 : 32;
        ospkg_file_entry_t *ne = (ospkg_file_entry_t *)realloc(
            fl->entries, ncap * sizeof(ospkg_file_entry_t));
        if (!ne) return -1;
        fl->entries = ne;
        fl->cap = ncap;
    }
    fl->entries[fl->count++] = *ent;
    return 0;
}

int ospkg_file_list_push(ospkg_file_list_t *fl, const char *path,
                         const char *sha256, mode_t mode, uint64_t size)
{
    ospkg_file_entry_t ent;
    memset(&ent, 0, sizeof(ent));
    ent.kind = OSPKG_NODE_FILE;
    snprintf(ent.partition, sizeof(ent.partition), "root");
    snprintf(ent.path, sizeof(ent.path), "%s", path);
    if (sha256) {
        snprintf(ent.sha256, sizeof(ent.sha256), "%s", sha256);
    }
    ent.mode = mode;
    ent.size = size;
    snprintf(ent.config_baseline, sizeof(ent.config_baseline), "-");
    snprintf(ent.disposition, sizeof(ent.disposition), "managed");
    return ospkg_file_list_push_node(fl, &ent);
}

ospkg_file_entry_t *ospkg_file_list_find(ospkg_file_list_t *fl, const char *path)
{
    for (size_t i = 0; i < fl->count; i++) {
        if (strcmp(fl->entries[i].path, path) == 0) return &fl->entries[i];
    }
    return NULL;
}

const ospkg_file_entry_t *ospkg_file_list_find_const(const ospkg_file_list_t *fl,
                                                     const char *path)
{
    for (size_t i = 0; i < fl->count; i++) {
        if (strcmp(fl->entries[i].path, path) == 0) return &fl->entries[i];
    }
    return NULL;
}

static int parse_u32_dec_str(const char *s, bool allow_zero, uint32_t *out)
{
    if (!s || !s[0]) return -1;
    if (s[0] == '0' && s[1] != '\0') return -1;
    uint64_t v = 0;
    for (size_t i = 0; s[i]; i++) {
        if (s[i] < '0' || s[i] > '9') return -1;
        v = v * 10 + (uint64_t)(s[i] - '0');
        if (v > UINT32_MAX) return -1;
    }
    if (!allow_zero && v == 0) return -1;
    *out = (uint32_t)v;
    return 0;
}

static bool parse_u64_dec_str(const char *s, uint64_t *out)
{
    if (!s || !s[0]) return false;
    uint64_t v = 0;
    for (size_t i = 0; s[i]; i++) {
        if (s[i] < '0' || s[i] > '9') return false;
        uint64_t d = (uint64_t)(s[i] - '0');
        if (v > (UINT64_MAX - d) / 10ULL) return false;
        v = v * 10ULL + d;
    }
    *out = v;
    return true;
}

static bool parse_mode_str(const char *s, mode_t *out)
{
    size_t n = strlen(s);
    if (n < 3 || n > 4) return false;
    unsigned v = 0;
    for (size_t i = 0; i < n; i++) {
        if (s[i] < '0' || s[i] > '7') return false;
        v = (v << 3) | (unsigned)(s[i] - '0');
    }
    if (v > 07777u) return false;
    *out = (mode_t)v;
    return true;
}

static bool validate_list_value(const char *val, int kind)
{
    if (!val || !val[0] || strlen(val) >= OSPKG_MAX_LIST_RAW) return false;
    if (strcmp(val, "-") == 0) return true;
    char tmp[OSPKG_MAX_LIST_RAW];
    memcpy(tmp, val, strlen(val) + 1);
    char *p = tmp;
    for (;;) {
        char *comma = strchr(p, ',');
        if (comma) *comma = '\0';
        size_t tl = strlen(p);
        if (tl == 0) return false;
        for (size_t i = 0; i < tl; i++) {
            unsigned char c = (unsigned char)p[i];
            if (c < 0x20 || c == 0x7f) return false;
        }
        if (kind == 1) {
            if (!ospkg_validate_abs_path(p)) return false;
        } else if (kind == 2) {
            char *eq = strchr(p, '=');
            if (!eq || eq == p || eq[1] != '/') return false;
        } else if (kind == 3) {
            char *c1 = strchr(p, ':');
            if (!c1 || c1 == p) return false;
            char *c2 = strchr(c1 + 1, ':');
            if (!c2 || c2 == c1 + 1 || !c2[1]) return false;
            char act[16];
            size_t al = (size_t)(c2 - (c1 + 1));
            if (al >= sizeof(act)) return false;
            memcpy(act, c1 + 1, al);
            act[al] = '\0';
            if (strcmp(act, "sysinit") != 0 && strcmp(act, "wait") != 0 &&
                strcmp(act, "once") != 0 && strcmp(act, "respawn") != 0 &&
                strcmp(act, "askfirst") != 0) {
                return false;
            }
        } else if (kind == 4) {
            if (tl > 64) return false;
            for (size_t i = 0; i < tl; i++) {
                char c = p[i];
                if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                      (c >= '0' && c <= '9') || c == '_' || c == '.' ||
                      c == '+' || c == '-' || c == '[' || c == ']')) {
                    return false;
                }
            }
        }
        if (!comma) break;
        p = comma + 1;
    }
    return true;
}

bool ospkg_pkginfo_list_has(const char *raw, const char *item)
{
    if (!raw || !item || strcmp(raw, "-") == 0 || !item[0]) return false;
    size_t ilen = strlen(item);
    const char *p = raw;
    for (;;) {
        const char *comma = strchr(p, ',');
        size_t tl = comma ? (size_t)(comma - p) : strlen(p);
        if (tl == ilen && memcmp(p, item, ilen) == 0) return true;
        if (!comma) break;
        p = comma + 1;
    }
    return false;
}

int ospkg_parse_pkginfo_buf(const char *buf, size_t len, ospkg_pkginfo_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!buf || len == 0 || len > OSPKG_PKGINFO_MAX_BYTES) {
        return -1;
    }
    if (memchr(buf, '\0', len) != NULL) {
        return -1;
    }
    char *copy = (char *)malloc(len + 1);
    if (!copy) return -1;
    memcpy(copy, buf, len);
    copy[len] = '\0';

    char *keys[40];
    char *vals[40];
    size_t pair_count = 0;
    size_t pos = 0;
    while (pos < len) {
        size_t line_start = pos;
        const char *nl = (const char *)memchr(copy + pos, '\n', len - pos);
        size_t l = nl ? (size_t)(nl - (copy + pos)) : (len - pos);
        char *line = copy + line_start;
        pos += l + (nl ? 1 : 0);
        line[l] = '\0';
        if (l > OSPKG_PKGINFO_MAX_LINE) { free(copy); return -1; }
        if (l > 0 && line[l - 1] == '\r') { free(copy); return -1; }
        if (l == 0 || line[0] == '#') continue;
        char *eq = strchr(line, '=');
        if (!eq || eq == line) { free(copy); return -1; }
        *eq = '\0';
        char *key = line;
        char *val = eq + 1;
        for (size_t i = 0; key[i]; i++) {
            char c = key[i];
            if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) {
                free(copy);
                return -1;
            }
        }
        for (size_t i = 0; val[i]; i++) {
            unsigned char c = (unsigned char)val[i];
            if (c < 0x20 || c == 0x7f || c == '\t') { free(copy); return -1; }
        }
        for (size_t i = 0; i < pair_count; i++) {
            if (strcmp(keys[i], key) == 0) { free(copy); return -1; }
        }
        if (pair_count >= 40) { free(copy); return -1; }
        keys[pair_count] = key;
        vals[pair_count] = val;
        pair_count++;
    }

    const char *fmt_val = NULL;
    for (size_t i = 0; i < pair_count; i++) {
        if (strcmp(keys[i], "pkg_format") == 0) fmt_val = vals[i];
    }
    if (!fmt_val || (strcmp(fmt_val, "1") != 0 && strcmp(fmt_val, "2") != 0)) {
        free(copy);
        return -1;
    }
    int fmt = (strcmp(fmt_val, "2") == 0) ? 2 : 1;
    out->pkg_format = fmt;
    snprintf(out->domain, sizeof(out->domain), "runtime");
    snprintf(out->conflicts_raw, sizeof(out->conflicts_raw), "-");
    snprintf(out->license_files_raw, sizeof(out->license_files_raw), "-");
    snprintf(out->config_files_raw, sizeof(out->config_files_raw), "-");
    snprintf(out->instance_dirs_raw, sizeof(out->instance_dirs_raw), "-");
    snprintf(out->services_raw, sizeof(out->services_raw), "-");
    snprintf(out->startup_raw, sizeof(out->startup_raw), "-");
    snprintf(out->applets_raw, sizeof(out->applets_raw), "-");

    unsigned seen = 0;
    enum {
        K_FMT = 1u << 0, K_NAME = 1u << 1, K_VER = 1u << 2, K_ARCH = 1u << 3,
        K_PLAT = 1u << 4, K_TYPE = 1u << 5, K_REB = 1u << 6, K_DEPS = 1u << 7,
        K_DESC = 1u << 8,
    };
    const unsigned V1_REQUIRED = K_FMT | K_NAME | K_VER | K_ARCH | K_PLAT | K_TYPE | K_REB | K_DEPS;

    for (size_t i = 0; i < pair_count; i++) {
        const char *key = keys[i];
        const char *val = vals[i];
        size_t vlen = strlen(val);
        unsigned bit = 0;
        if (strcmp(key, "pkg_format") == 0) bit = K_FMT;
        else if (strcmp(key, "name") == 0) bit = K_NAME;
        else if (strcmp(key, "version") == 0) bit = K_VER;
        else if (strcmp(key, "arch") == 0) bit = K_ARCH;
        else if (strcmp(key, "platform") == 0) bit = K_PLAT;
        else if (strcmp(key, "type") == 0) bit = K_TYPE;
        else if (strcmp(key, "reboot_required") == 0) bit = K_REB;
        else if (strcmp(key, "deps") == 0) bit = K_DEPS;
        else if (strcmp(key, "description") == 0) bit = K_DESC;
        else if (fmt == 2) {
            if (strcmp(key, "revision") == 0) { bit = 1u << 9; }
            else if (strcmp(key, "domain") == 0) { bit = 1u << 10; }
            else if (strcmp(key, "abi") == 0) { bit = 1u << 11; }
            else if (strcmp(key, "conflicts") == 0) { bit = 1u << 12; }
            else if (strcmp(key, "manifest_sha256") == 0) { bit = 1u << 13; }
            else if (strcmp(key, "protected") == 0) { bit = 1u << 14; }
            else if (strcmp(key, "test_only") == 0) { bit = 1u << 15; }
            else if (strcmp(key, "license") == 0) { bit = 1u << 16; }
            else if (strcmp(key, "license_files") == 0) { bit = 1u << 17; }
            else if (strcmp(key, "config_files") == 0) { bit = 1u << 18; }
            else if (strcmp(key, "instance_dirs") == 0) { bit = 1u << 19; }
            else if (strcmp(key, "services") == 0) { bit = 1u << 20; }
            else if (strcmp(key, "startup") == 0) { bit = 1u << 21; }
            else if (strcmp(key, "applets") == 0) { bit = 1u << 22; }
            else if (strcmp(key, "replaces") == 0) { bit = 1u << 23; }
        }
        if (!bit) { free(copy); return -1; }
        if (seen & bit) { free(copy); return -1; }
        seen |= bit;

        if (strcmp(key, "pkg_format") == 0) {
            if (strcmp(val, "1") != 0 && strcmp(val, "2") != 0) { free(copy); return -1; }
        } else if (strcmp(key, "name") == 0) {
            if (!ospkg_validate_name(val)) { free(copy); return -1; }
            snprintf(out->name, sizeof(out->name), "%s", val);
        } else if (strcmp(key, "version") == 0) {
            if (vlen >= sizeof(out->version_str)) { free(copy); return -1; }
            if (ospkg_parse_ver(val, &out->version) != 0) { free(copy); return -1; }
            snprintf(out->version_str, sizeof(out->version_str), "%s", val);
        } else if (strcmp(key, "arch") == 0) {
            if (!ospkg_validate_arch(val)) { free(copy); return -1; }
            snprintf(out->arch, sizeof(out->arch), "%s", val);
        } else if (strcmp(key, "platform") == 0) {
            if (!ospkg_validate_platform(val)) { free(copy); return -1; }
            snprintf(out->platform, sizeof(out->platform), "%s", val);
        } else if (strcmp(key, "type") == 0) {
            out->type = ospkg_type_from_str(val);
            if (out->type == OSPKG_TYPE_UNKNOWN) { free(copy); return -1; }
        } else if (strcmp(key, "reboot_required") == 0) {
            if (strcmp(val, "0") == 0) out->reboot_required = 0;
            else if (strcmp(val, "1") == 0) out->reboot_required = 1;
            else { free(copy); return -1; }
        } else if (strcmp(key, "deps") == 0) {
            if (vlen >= sizeof(out->deps_raw)) { free(copy); return -1; }
            if (ospkg_parse_deps_ex(val, fmt == 2, out->deps, OSPKG_MAX_DEPS,
                                    &out->dep_count) != 0) { free(copy); return -1; }
            snprintf(out->deps_raw, sizeof(out->deps_raw), "%s", val);
        } else if (strcmp(key, "description") == 0) {
            if (vlen >= sizeof(out->description)) { free(copy); return -1; }
            snprintf(out->description, sizeof(out->description), "%s", val);
        } else if (strcmp(key, "revision") == 0) {
            uint32_t rev = 0;
            if (parse_u32_dec_str(val, false, &rev) != 0) { free(copy); return -1; }
            out->revision = (int)rev;
        } else if (strcmp(key, "domain") == 0) {
            if (!ospkg_validate_domain(val)) { free(copy); return -1; }
            snprintf(out->domain, sizeof(out->domain), "%s", val);
        } else if (strcmp(key, "abi") == 0) {
            if (!ospkg_validate_abi(val)) { free(copy); return -1; }
            snprintf(out->abi, sizeof(out->abi), "%s", val);
        } else if (strcmp(key, "conflicts") == 0) {
            if (vlen >= sizeof(out->conflicts_raw)) { free(copy); return -1; }
            if (ospkg_parse_deps_ex(val, true, out->conflicts, OSPKG_MAX_DEPS,
                                    &out->conflict_count) != 0) { free(copy); return -1; }
            snprintf(out->conflicts_raw, sizeof(out->conflicts_raw), "%s", val);
        } else if (strcmp(key, "manifest_sha256") == 0) {
            if (!ospkg_validate_sha256(val)) { free(copy); return -1; }
            snprintf(out->manifest_sha256, sizeof(out->manifest_sha256), "%s", val);
        } else if (strcmp(key, "protected") == 0 || strcmp(key, "test_only") == 0) {
            if (strcmp(val, "0") != 0 && strcmp(val, "1") != 0) { free(copy); return -1; }
            if (key[0] == 'p') out->protected_flag = (strcmp(val, "1") == 0);
            else out->test_only = (strcmp(val, "1") == 0);
        } else if (strcmp(key, "license") == 0) {
            if (vlen == 0 || vlen >= sizeof(out->license) || strchr(val, ',')) {
                free(copy);
                return -1;
            }
            snprintf(out->license, sizeof(out->license), "%s", val);
        } else if (strcmp(key, "license_files") == 0 ||
                   strcmp(key, "config_files") == 0 ||
                   strcmp(key, "instance_dirs") == 0 ||
                   strcmp(key, "services") == 0 ||
                   strcmp(key, "startup") == 0 ||
                   strcmp(key, "applets") == 0) {
            int kind = 0;
            if (strcmp(key, "license_files") == 0 || strcmp(key, "config_files") == 0 ||
                strcmp(key, "instance_dirs") == 0) kind = 1;
            else if (strcmp(key, "services") == 0) kind = 2;
            else if (strcmp(key, "startup") == 0) kind = 3;
            else kind = 4;
            if (!validate_list_value(val, kind)) { free(copy); return -1; }
            if (strcmp(key, "license_files") == 0)
                snprintf(out->license_files_raw, sizeof(out->license_files_raw), "%s", val);
            else if (strcmp(key, "config_files") == 0)
                snprintf(out->config_files_raw, sizeof(out->config_files_raw), "%s", val);
            else if (strcmp(key, "instance_dirs") == 0)
                snprintf(out->instance_dirs_raw, sizeof(out->instance_dirs_raw), "%s", val);
            else if (strcmp(key, "services") == 0)
                snprintf(out->services_raw, sizeof(out->services_raw), "%s", val);
            else if (strcmp(key, "startup") == 0)
                snprintf(out->startup_raw, sizeof(out->startup_raw), "%s", val);
            else
                snprintf(out->applets_raw, sizeof(out->applets_raw), "%s", val);
        } else if (strcmp(key, "replaces") == 0) {
            if (vlen == 0 || vlen >= sizeof(out->replaces_raw)) { free(copy); return -1; }
            snprintf(out->replaces_raw, sizeof(out->replaces_raw), "%s", val);
            if (strcmp(val, "-") != 0) {
                char rbuf[OSPKG_INDEX_MAX_LINE];
                snprintf(rbuf, sizeof(rbuf), "%s", val);
                char *tok = rbuf;
                while (*tok) {
                    char *comma = strchr(tok, ',');
                    if (comma) *comma = '\0';
                    if (!ospkg_validate_name(tok)) { free(copy); return -1; }
                    if (out->replace_count >= OSPKG_MAX_DEPS) { free(copy); return -1; }
                    for (size_t ri = 0; ri < out->replace_count; ri++) {
                        if (strcmp(out->replaces[ri], tok) == 0) { free(copy); return -1; }
                    }
                    snprintf(out->replaces[out->replace_count++], OSPKG_MAX_NAME, "%s", tok);
                    if (!comma) break;
                    tok = comma + 1;
                    if (*tok == '\0') { free(copy); return -1; }
                }
            }
        }
    }
    free(copy);

    if (fmt == 1) {
        if ((seen & V1_REQUIRED) != V1_REQUIRED) return -1;
    } else {
        const unsigned V2_ALL = (1u << 23) - 1u;
        if ((seen & V2_ALL) != V2_ALL) return -1;
        if (strcmp(out->license, "") == 0) return -1;
        if (out->manifest_sha256[0] == '\0') return -1;
        for (size_t ri = 0; ri < out->replace_count; ri++) {
            if (strcmp(out->replaces[ri], out->name) == 0) return -1;
        }
    }
    if ((out->type == OSPKG_TYPE_KERNEL || out->type == OSPKG_TYPE_BOOT) &&
        out->reboot_required != 1) {
        return -1;
    }
    return 0;
}

int ospkg_parse_manifest_buf(const char *buf, size_t len, ospkg_file_list_t *out)
{
    memset(out, 0, sizeof(*out));
    out->format = 2;
    if (!buf || memchr(buf, '\0', len) != NULL || memchr(buf, '\r', len) != NULL) {
        return -1;
    }
    if (len > OSPKG_MAX_FILE_BYTES) return -1;
    size_t pos = 0;
    while (pos < len) {
        const char *nl = (const char *)memchr(buf + pos, '\n', len - pos);
        size_t l = nl ? (size_t)(nl - (buf + pos)) : (len - pos);
        if (l > 1024) goto fail;
        if (l == 0) {
            pos += (nl ? 1 : 0);
            continue;
        }
        char line[1025];
        memcpy(line, buf + pos, l);
        line[l] = '\0';
        char *fields[6];
        size_t fi = 0;
        char *cur = line;
        for (;;) {
            if (fi >= 6) goto fail;
            fields[fi++] = cur;
            char *tab = strchr(cur, '\t');
            if (!tab) break;
            *tab = '\0';
            cur = tab + 1;
        }
        ospkg_file_entry_t ent;
        memset(&ent, 0, sizeof(ent));
        snprintf(ent.partition, sizeof(ent.partition), "root");
        snprintf(ent.config_baseline, sizeof(ent.config_baseline), "-");
        snprintf(ent.disposition, sizeof(ent.disposition), "managed");
        if (strcmp(fields[0], "file") == 0) {
            if (fi != 5) goto fail;
            if (!ospkg_validate_abs_path(fields[1])) goto fail;
            mode_t mode = 0;
            if (!parse_mode_str(fields[2], &mode)) goto fail;
            uint64_t size = 0;
            if (!parse_u64_dec_str(fields[3], &size)) goto fail;
            if (!ospkg_validate_sha256(fields[4])) goto fail;
            ent.kind = OSPKG_NODE_FILE;
            snprintf(ent.path, sizeof(ent.path), "%s", fields[1]);
            ent.mode = mode;
            ent.size = size;
            snprintf(ent.sha256, sizeof(ent.sha256), "%s", fields[4]);
        } else if (strcmp(fields[0], "symlink") == 0) {
            if (fi != 3) goto fail;
            if (!ospkg_validate_abs_path(fields[1])) goto fail;
            const char *tgt = fields[2];
            size_t tl = strlen(tgt);
            if (tl == 0 || tl >= OSPKG_MAX_SYMLINK_TARGET || tgt[0] == '/') goto fail;
            for (size_t i = 0; i < tl; i++) {
                unsigned char c = (unsigned char)tgt[i];
                if (c < 0x20 || c == 0x7f || c == '\\') goto fail;
            }
            const char *seg = tgt;
            for (size_t i = 0; i <= tl; i++) {
                if (i == tl || tgt[i] == '/') {
                    size_t sl = (size_t)(&tgt[i] - seg);
                    if (sl == 0) goto fail;
                    if (sl == 1 && seg[0] == '.') goto fail;
                    seg = &tgt[i + 1];
                }
            }
            ent.kind = OSPKG_NODE_SYMLINK;
            snprintf(ent.path, sizeof(ent.path), "%s", fields[1]);
            snprintf(ent.target, sizeof(ent.target), "%s", tgt);
            ent.mode = 0;
            ent.size = 0;
        } else {
            goto fail;
        }
        if (ospkg_file_list_find(out, ent.path)) goto fail;
        if (ospkg_file_list_push_node(out, &ent) != 0) goto fail;
        pos += l + (nl ? 1 : 0);
    }
    return 0;
fail:
    ospkg_file_list_free(out);
    return -1;
}

static bool is_zero_block(const uint8_t blk[512])
{
    for (int i = 0; i < 512; i++) {
        if (blk[i] != 0) return false;
    }
    return true;
}

/* ---- Streaming archive decompressor (zstd / lz4 shared core, gzip legacy) ---- */

/* Upper bound on total decompressed stream bytes (payload + tar headers/padding) */
#define OSPKG_MAX_STREAM_BYTES (OSPKG_MAX_UNPACK_BYTES + (4ULL * 1024ULL * 1024ULL))

typedef struct {
    ospkg_codec_t codec;
    int arch_fd;
    /* Pre-read magic prefix supplied back to the shared decoder */
    uint8_t magic_prefix[OSPKG_CODEC_MAGIC_LEN];
    size_t magic_len;
    size_t magic_pos;
    ospkg_codec_stream_t codec_stream;
    bool codec_ready;
    /* Legacy gzip child process */
    int pipe_rfd;
    pid_t gunzip_pid;
    /* Total decompressed bytes emitted (gzip path) */
    uint64_t total_out;
} ospkg_stream_t;

static const char *find_gunzip_bin(void)
{
    struct stat st;
    if (stat("/bin/gunzip", &st) == 0) return "/bin/gunzip";
    if (stat("/usr/bin/gunzip", &st) == 0) return "/usr/bin/gunzip";
    return "/bin/gunzip";
}

static int ospkg_fd_read_cb(void *ctx, uint8_t *buf, size_t cap, size_t *got)
{
    ospkg_stream_t *st = (ospkg_stream_t *)ctx;
    *got = 0;
    if (st->magic_pos < st->magic_len) {
        size_t n = st->magic_len - st->magic_pos;
        if (n > cap) {
            n = cap;
        }
        memcpy(buf, st->magic_prefix + st->magic_pos, n);
        st->magic_pos += n;
        *got = n;
        return 0;
    }
    for (;;) {
        ssize_t r = read(st->arch_fd, buf, cap);
        if (r < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        *got = (size_t)r;
        return 0;
    }
}

static void ospkg_stream_close(ospkg_stream_t *st)
{
    if (!st) return;
    if (st->codec_ready) {
        ospkg_codec_stream_close(&st->codec_stream);
        st->codec_ready = false;
    }
    if (st->arch_fd >= 0) {
        close(st->arch_fd);
        st->arch_fd = -1;
    }
    if (st->pipe_rfd >= 0) {
        close(st->pipe_rfd);
        st->pipe_rfd = -1;
    }
    if (st->gunzip_pid > 0) {
        kill(st->gunzip_pid, SIGKILL);
        int wst = 0;
        while (waitpid(st->gunzip_pid, &wst, 0) < 0 && errno == EINTR) {}
        st->gunzip_pid = -1;
    }
}

static int ospkg_stream_open(ospkg_stream_t *st, const char *archive_path)
{
    memset(st, 0, sizeof(*st));
    st->arch_fd = -1;
    st->pipe_rfd = -1;
    st->gunzip_pid = -1;

    int fd = open(archive_path, O_RDONLY);
    if (fd < 0) {
        return OSPKG_ERR_IO;
    }
    st->arch_fd = fd;

    /* Read 4-byte magic prefix to detect compression format */
    uint8_t magic[4];
    size_t got = 0;
    while (got < sizeof(magic)) {
        ssize_t r = read(fd, magic + got, sizeof(magic) - got);
        if (r < 0) {
            if (errno == EINTR) continue;
            ospkg_stream_close(st);
            return OSPKG_ERR_IO;
        }
        if (r == 0) {
            break;
        }
        got += (size_t)r;
    }
    if (got < OSPKG_CODEC_MAGIC_LEN) {
        ospkg_stream_close(st);
        return OSPKG_ERR_VERIFY;
    }

    st->codec = ospkg_codec_detect(magic, got);
    if (st->codec == OSPKG_CODEC_NONE) {
        ospkg_stream_close(st);
        return OSPKG_ERR_VERIFY;
    }

    if (st->codec == OSPKG_CODEC_ZSTD || st->codec == OSPKG_CODEC_LZ4) {
        memcpy(st->magic_prefix, magic, OSPKG_CODEC_MAGIC_LEN);
        st->magic_len = OSPKG_CODEC_MAGIC_LEN;
        st->magic_pos = 0;
        if (ospkg_codec_stream_init(&st->codec_stream, st->codec,
                                    ospkg_fd_read_cb, st,
                                    OSPKG_MAX_STREAM_BYTES) != 0) {
            ospkg_stream_close(st);
            return OSPKG_ERR_IO;
        }
        st->codec_ready = true;
        return OSPKG_OK;
    }

    /* Legacy gzip fallback: rewind arch_fd and fork/execve gunzip -c */
    if (lseek(fd, 0, SEEK_SET) != 0) {
        ospkg_stream_close(st);
        return OSPKG_ERR_IO;
    }
    int pipefd[2];
    if (pipe(pipefd) != 0) {
        ospkg_stream_close(st);
        return OSPKG_ERR_IO;
    }
    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        ospkg_stream_close(st);
        return OSPKG_ERR_IO;
    }
    if (pid == 0) {
        dup2(fd, STDIN_FILENO);
        dup2(pipefd[1], STDOUT_FILENO);
        close(fd);
        close(pipefd[0]);
        close(pipefd[1]);
        const char *gbin = find_gunzip_bin();
        char *const argv_g[] = { (char *)"gunzip", (char *)"-c", NULL };
        char *const envp_g[] = { (char *)"PATH=/bin:/usr/bin:/sbin:/usr/sbin", NULL };
        execve(gbin, argv_g, envp_g);
        _exit(127);
    }
    close(fd);
    st->arch_fd = -1;
    close(pipefd[1]);
    st->pipe_rfd = pipefd[0];
    st->gunzip_pid = pid;
    return OSPKG_OK;
}

/* Read up to len decompressed bytes. Returns >0 bytes read, 0 on clean EOF, -1 on error. */
static ssize_t ospkg_stream_read(ospkg_stream_t *st, void *dst, size_t len)
{
    if (len == 0) return 0;

    if (st->codec == OSPKG_CODEC_GZIP) {
        for (;;) {
            ssize_t r = read(st->pipe_rfd, dst, len);
            if (r < 0) {
                if (errno == EINTR) continue;
                return -1;
            }
            if (r > 0) {
                if (st->total_out + (uint64_t)r > OSPKG_MAX_STREAM_BYTES) {
                    return -1;
                }
                st->total_out += (uint64_t)r;
            }
            return r;
        }
    }

    if (!st->codec_ready) {
        return -1;
    }
    return ospkg_codec_stream_read(&st->codec_stream, dst, len);
}

static int ospkg_stream_read_exact(ospkg_stream_t *st, void *buf, size_t n)
{
    uint8_t *p = (uint8_t *)buf;
    size_t got = 0;
    while (got < n) {
        ssize_t r = ospkg_stream_read(st, p + got, n - got);
        if (r < 0) {
            return -1;
        }
        if (r == 0) {
            return (got == 0) ? 0 : -1; /* 0 = clean EOF, -1 = truncated */
        }
        got += (size_t)r;
    }
    return 1;
}

static int ospkg_stream_finish(ospkg_stream_t *st)
{
    if (st->codec == OSPKG_CODEC_GZIP) {
        if (st->pipe_rfd >= 0) {
            close(st->pipe_rfd);
            st->pipe_rfd = -1;
        }
        int status = 0;
        pid_t pid = st->gunzip_pid;
        st->gunzip_pid = -1;
        if (pid > 0) {
            while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
            if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
                return -1;
            }
        }
        return 0;
    }

    if (!st->codec_ready) {
        return -1;
    }
    return ospkg_codec_stream_finish(&st->codec_stream);
}

static int parse_tar_octal(const uint8_t *field, size_t len, uint64_t *out)
{
    /* Reject GNU base-256 binary encoding (high bit set) */
    if (len > 0 && (field[0] & 0x80u)) {
        return -1;
    }
    size_t i = 0;
    while (i < len && (field[i] == ' ' || field[i] == '\0')) {
        i++;
    }
    if (i == len) {
        *out = 0;
        return 0;
    }
    uint64_t val = 0;
    bool any = false;
    while (i < len && field[i] != '\0' && field[i] != ' ') {
        if (field[i] < '0' || field[i] > '7') {
            return -1;
        }
        if (val > (UINT64_MAX >> 3)) {
            return -1;
        }
        val = (val << 3) | (uint64_t)(field[i] - '0');
        any = true;
        i++;
    }
    while (i < len) {
        if (field[i] != '\0' && field[i] != ' ') {
            return -1;
        }
        i++;
    }
    if (!any) {
        return -1;
    }
    *out = val;
    return 0;
}

static bool verify_ustar_header(const uint8_t hdr[512])
{
    /* Magic: "ustar\0" + "00" or "ustar " */
    bool ok_magic = (memcmp(hdr + 257, "ustar\0", 6) == 0 &&
                     memcmp(hdr + 263, "00", 2) == 0) ||
                    (memcmp(hdr + 257, "ustar ", 6) == 0);
    if (!ok_magic) {
        return false;
    }

    uint64_t stored_sum = 0;
    if (parse_tar_octal(hdr + 148, 8, &stored_sum) != 0) {
        return false;
    }
    uint64_t calc = 0;
    for (int i = 0; i < 512; i++) {
        if (i >= 148 && i < 156) {
            calc += ' ';
        } else {
            calc += (uint64_t)hdr[i];
        }
    }
    return calc == stored_sum;
}

static bool validate_tar_rel_path(const char *s, bool allow_trailing_slash)
{
    size_t len = strlen(s);
    if (len == 0 || len > 255 || s[0] == '/') {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20 || c == 0x7f) {
            return false;
        }
    }
    if (!allow_trailing_slash && s[len - 1] == '/') {
        return false;
    }
    size_t eff_len = (allow_trailing_slash && s[len - 1] == '/') ? len - 1 : len;
    if (eff_len == 0) {
        return false;
    }
    const char *seg = s;
    for (size_t i = 0; i <= eff_len; i++) {
        if (i == eff_len || s[i] == '/') {
            size_t sl = (size_t)(&s[i] - seg);
            if (sl == 0) return false; /* "//" */
            if ((sl == 1 && seg[0] == '.') ||
                (sl == 2 && seg[0] == '.' && seg[1] == '.')) {
                return false;
            }
            seg = &s[i + 1];
        }
    }
    return true;
}

static int build_tar_path(const uint8_t hdr[512], bool is_dir,
                          char out[256])
{
    char name[101];
    char prefix[156];
    memcpy(name, hdr + 0, 100);
    name[100] = '\0';
    memcpy(prefix, hdr + 345, 155);
    prefix[155] = '\0';

    if (prefix[0]) {
        if (!validate_tar_rel_path(prefix, false)) {
            return -1;
        }
        int n = snprintf(out, 256, "%s/%s", prefix, name);
        if (n < 0 || n >= 256) {
            return -1;
        }
    } else {
        int n = snprintf(out, 256, "%s", name);
        if (n < 0 || n >= 256) {
            return -1;
        }
    }
    if (!validate_tar_rel_path(out, is_dir)) {
        return -1;
    }
    return 0;
}

static bool path_is_under_boot(const char *abs_path)
{
    return strcmp(abs_path, "/boot") == 0 ||
           strncmp(abs_path, "/boot/", 6) == 0;
}

static void sha256_bytes_to_hex(const uint8_t d[32], char out[OSPKG_MAX_SHA256])
{
    static const char h[] = "0123456789abcdef";
    for (int i = 0; i < 32; i++) {
        out[i * 2]     = h[(d[i] >> 4) & 0x0F];
        out[i * 2 + 1] = h[d[i] & 0x0F];
    }
    out[64] = '\0';
}

static int resolve_symlink_escapes(const char *link_path, const char *target,
                                     char *out, size_t out_sz)
{
    char combined[OSPKG_MAX_PATH * 2];
    char parent[OSPKG_MAX_PATH];
    snprintf(parent, sizeof(parent), "%s", link_path);
    char *sl = strrchr(parent, '/');
    if (sl && sl != parent) *sl = '\0';
    else snprintf(parent, sizeof(parent), "/");
    int n = snprintf(combined, sizeof(combined), "%s/%s", parent, target);
    if (n < 0 || (size_t)n >= sizeof(combined)) return -1;

    char stack[64][OSPKG_MAX_NAME + 8];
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
            if (l > OSPKG_MAX_NAME || depth >= 64) return -1;
            memcpy(stack[depth], p, l);
            stack[depth][l] = '\0';
            depth++;
        }
        p = q;
    }
    size_t used = 0;
    if (out_sz < 2) return -1;
    out[0] = '\0';
    for (size_t i = 0; i < depth; i++) {
        int w = snprintf(out + used, out_sz - used, "/%s", stack[i]);
        if (w < 0 || (size_t)w >= out_sz - used) return -1;
        used += (size_t)w;
    }
    if (depth == 0) {
        if (out_sz < 2) return -1;
        out[0] = '/'; out[1] = '\0';
    }
    return 0;
}

static int read_member_buffer(ospkg_stream_t *st, uint64_t fsize, size_t fsize_max,
                              size_t pad, char **out_buf, size_t *out_len)
{
    if (fsize > fsize_max) return -1;
    char *buf = (char *)malloc((size_t)fsize + 1);
    if (!buf) return -1;
    if (fsize > 0 && ospkg_stream_read_exact(st, buf, (size_t)fsize) != 1) {
        free(buf);
        return -1;
    }
    buf[fsize] = '\0';
    if (pad > 0) {
        uint8_t ptmp[512];
        if (ospkg_stream_read_exact(st, ptmp, pad) != 1) {
            free(buf);
            return -1;
        }
    }
    *out_buf = buf;
    *out_len = (size_t)fsize;
    return 0;
}

int ospkg_verify_and_scan_pkg(const ospkg_ctx_t *ctx,
                              const char *archive_path,
                              const ospkg_index_entry_t *expected,
                              bool stage_files,
                              const char *stage_dir,
                              ospkg_pkginfo_t *out_info,
                              ospkg_file_list_t *out_files,
                              uint64_t *out_total_bytes)
{
    memset(out_info, 0, sizeof(*out_info));
    memset(out_files, 0, sizeof(*out_files));
    if (out_total_bytes) *out_total_bytes = 0;
    if (stage_files && (!stage_dir || !stage_dir[0])) return OSPKG_ERR_IO;

    /* 1. Verify archive SHA-256 (and size for v2 records). */
    if (expected) {
        char actual_sha[OSPKG_MAX_SHA256];
        if (ospkg_sha256_file(archive_path, actual_sha) != 0) {
            return OSPKG_ERR_IO;
        }
        if (strcmp(actual_sha, expected->sha256) != 0) {
            fprintf(stderr, "ospkg: SHA-256 mismatch for %s\n", expected->name);
            return OSPKG_ERR_VERIFY;
        }
        if (expected->format == 2) {
            struct stat ast;
            if (stat(archive_path, &ast) != 0 ||
                (uint64_t)ast.st_size != expected->size) {
                fprintf(stderr, "ospkg: size mismatch for %s\n", expected->name);
                return OSPKG_ERR_VERIFY;
            }
        }
    }

    if (stage_files) {
        if (ospkg_rm_rf(stage_dir) != 0 || ospkg_mkdir_p(stage_dir, 0755) != 0) {
            return OSPKG_ERR_IO;
        }
    }

    ospkg_stream_t stream;
    int open_rc = ospkg_stream_open(&stream, archive_path);
    if (open_rc != OSPKG_OK) {
        if (stage_files) (void)ospkg_rm_rf(stage_dir);
        return open_rc;
    }

    bool saw_pkginfo = false;
    bool saw_manifest = false;
    bool saw_eof = false;
    bool saw_dir = false;
    uint32_t entry_count = 0;
    uint64_t total_unpacked = 0;
    int rc = OSPKG_ERR_VERIFY;
    char *pkginfo_buf = NULL;
    size_t pkginfo_len = 0;
    char *manifest_buf = NULL;
    size_t manifest_len = 0;

    uint8_t hdr[512];
    for (;;) {
        int rr = ospkg_stream_read_exact(&stream, hdr, 512);
        if (rr <= 0) goto fail;
        if (is_zero_block(hdr)) {
            uint8_t hdr2[512];
            if (ospkg_stream_read_exact(&stream, hdr2, 512) != 1 || !is_zero_block(hdr2)) {
                goto fail;
            }
            uint8_t extra[512];
            for (;;) {
                ssize_t tr = ospkg_stream_read(&stream, extra, sizeof(extra));
                if (tr < 0) goto fail;
                if (tr == 0) break;
                for (ssize_t i = 0; i < tr; i++) {
                    if (extra[i] != 0) goto fail;
                }
            }
            saw_eof = true;
            break;
        }

        if (++entry_count > OSPKG_MAX_ARCHIVE_ENTRIES) goto fail;
        if (!verify_ustar_header(hdr)) goto fail;

        char typeflag = (char)hdr[156];
        bool is_reg = (typeflag == '0' || typeflag == '\0');
        bool is_dir = (typeflag == '5');
        if (!is_reg && !is_dir) goto fail;

        uint64_t fsize = 0;
        uint64_t fmode_raw = 0;
        if (parse_tar_octal(hdr + 124, 12, &fsize) != 0 ||
            parse_tar_octal(hdr + 100, 8, &fmode_raw) != 0) {
            goto fail;
        }
        if (is_dir && fsize != 0) goto fail;
        if (fsize > OSPKG_MAX_FILE_BYTES) goto fail;
        if (total_unpacked + fsize > OSPKG_MAX_UNPACK_BYTES) goto fail;
        total_unpacked += fsize;

        char rel_path[256];
        if (build_tar_path(hdr, is_dir, rel_path) != 0) goto fail;
        mode_t mode = is_dir ? (mode_t)((fmode_raw & 0755u) | 0700u)
                             : (mode_t)((fmode_raw & 0755u) | 0600u);
        size_t pad = (512u - (size_t)(fsize % 512u)) % 512u;

        if (strcmp(rel_path, "PKGINFO") == 0) {
            if (!is_reg || saw_pkginfo || fsize == 0 ||
                fsize > OSPKG_PKGINFO_MAX_BYTES) {
                goto fail;
            }
            if (read_member_buffer(&stream, fsize, OSPKG_PKGINFO_MAX_BYTES,
                                   pad, &pkginfo_buf, &pkginfo_len) != 0) {
                rc = OSPKG_ERR_IO;
                goto fail;
            }
            saw_pkginfo = true;
            continue;
        }

        if (strcmp(rel_path, "MANIFEST") == 0) {
            if (!is_reg || saw_manifest || fsize == 0 ||
                fsize > OSPKG_INDEX_MAX_BYTES) {
                goto fail;
            }
            if (read_member_buffer(&stream, fsize, OSPKG_INDEX_MAX_BYTES,
                                   pad, &manifest_buf, &manifest_len) != 0) {
                rc = OSPKG_ERR_IO;
                goto fail;
            }
            saw_manifest = true;
            continue;
        }

        if (strcmp(rel_path, "rootfs") == 0 || strcmp(rel_path, "rootfs/") == 0) {
            if (!is_dir) goto fail;
            saw_dir = true;
            continue;
        }
        if (strncmp(rel_path, "rootfs/", 7) != 0) goto fail;
        const char *sub = rel_path + 7;
        size_t sub_len = strlen(sub);
        if (is_dir && sub_len > 0 && sub[sub_len - 1] == '/') sub_len--;
        if (sub_len == 0) {
            saw_dir = true;
            continue;
        }

        char abs_target[OSPKG_MAX_PATH];
        int an = snprintf(abs_target, sizeof(abs_target), "/%.*s", (int)sub_len, sub);
        if (an < 0 || (size_t)an >= sizeof(abs_target)) goto fail;

        if (is_dir) {
            saw_dir = true;
            if (stage_files) {
                char stage_path[OSPKG_MAX_PATH];
                int sn = snprintf(stage_path, sizeof(stage_path), "%s/rootfs%s",
                                  stage_dir, abs_target);
                if (sn < 0 || (size_t)sn >= sizeof(stage_path)) goto fail;
                if (ospkg_mkdir_p(stage_path, mode) != 0) {
                    rc = OSPKG_ERR_IO;
                    goto fail;
                }
            }
            continue;
        }

        for (size_t i = 0; i < out_files->count; i++) {
            if (strcmp(out_files->entries[i].path, abs_target) == 0) goto fail;
        }

        int wfd = -1;
        if (stage_files) {
            char stage_path[OSPKG_MAX_PATH];
            int sn = snprintf(stage_path, sizeof(stage_path), "%s/rootfs%s",
                              stage_dir, abs_target);
            if (sn < 0 || (size_t)sn >= sizeof(stage_path)) goto fail;
            char parent[OSPKG_MAX_PATH];
            snprintf(parent, sizeof(parent), "%s", stage_path);
            char *sl = strrchr(parent, '/');
            if (sl && sl != parent) {
                *sl = '\0';
                if (ospkg_mkdir_p(parent, 0755) != 0) {
                    rc = OSPKG_ERR_IO;
                    goto fail;
                }
            }
            wfd = open(stage_path, O_WRONLY | O_CREAT | O_TRUNC, mode);
            if (wfd < 0) {
                rc = OSPKG_ERR_IO;
                goto fail;
            }
        }

        mbedtls_sha256_context sctx;
        mbedtls_sha256_init(&sctx);
        mbedtls_sha256_starts(&sctx, 0);
        uint64_t rem = fsize;
        uint8_t io_buf[8192];
        while (rem > 0) {
            size_t chunk = (rem > sizeof(io_buf)) ? sizeof(io_buf) : (size_t)rem;
            if (ospkg_stream_read_exact(&stream, io_buf, chunk) != 1) {
                mbedtls_sha256_free(&sctx);
                if (wfd >= 0) close(wfd);
                goto fail;
            }
            mbedtls_sha256_update(&sctx, io_buf, chunk);
            if (wfd >= 0) {
                size_t off = 0;
                while (off < chunk) {
                    ssize_t w = write(wfd, io_buf + off, chunk - off);
                    if (w < 0) {
                        if (errno == EINTR) continue;
                        mbedtls_sha256_free(&sctx);
                        close(wfd);
                        rc = OSPKG_ERR_IO;
                        goto fail;
                    }
                    off += (size_t)w;
                }
            }
            rem -= chunk;
        }
        if (pad > 0) {
            uint8_t ptmp[512];
            if (ospkg_stream_read_exact(&stream, ptmp, pad) != 1) {
                mbedtls_sha256_free(&sctx);
                if (wfd >= 0) close(wfd);
                goto fail;
            }
        }
        if (wfd >= 0 && (fsync(wfd) != 0 || close(wfd) != 0)) {
            mbedtls_sha256_free(&sctx);
            rc = OSPKG_ERR_IO;
            goto fail;
        }
        uint8_t digest[32];
        mbedtls_sha256_finish(&sctx, digest);
        mbedtls_sha256_free(&sctx);
        char hex[OSPKG_MAX_SHA256];
        sha256_bytes_to_hex(digest, hex);

        ospkg_file_entry_t ent;
        memset(&ent, 0, sizeof(ent));
        ent.kind = OSPKG_NODE_FILE;
        snprintf(ent.partition, sizeof(ent.partition), "root");
        snprintf(ent.path, sizeof(ent.path), "%s", abs_target);
        snprintf(ent.sha256, sizeof(ent.sha256), "%s", hex);
        ent.mode = mode;
        ent.size = fsize;
        snprintf(ent.config_baseline, sizeof(ent.config_baseline), "-");
        snprintf(ent.disposition, sizeof(ent.disposition), "managed");
        if (ospkg_file_list_push_node(out_files, &ent) != 0) {
            rc = OSPKG_ERR_IO;
            goto fail;
        }
    }

    if (ospkg_stream_finish(&stream) != 0) goto fail;
    ospkg_stream_close(&stream);

    if (!saw_eof || !saw_pkginfo) goto fail;
    if (ospkg_parse_pkginfo_buf(pkginfo_buf, pkginfo_len, out_info) != 0) {
        fprintf(stderr, "ospkg: invalid PKGINFO\n");
        goto fail;
    }

    bool is_v2 = (out_info->pkg_format == 2);
    if (is_v2 && saw_dir) {
        fprintf(stderr, "ospkg: v2 package contains tar directory entry\n");
        goto fail;
    }
    if (!is_v2 && saw_manifest) {
        fprintf(stderr, "ospkg: v1 package must not contain MANIFEST\n");
        goto fail;
    }

    if (is_v2) {
        if (!saw_manifest || !manifest_buf) {
            fprintf(stderr, "ospkg: v2 package missing MANIFEST\n");
            goto fail;
        }
        char manifest_hex[OSPKG_MAX_SHA256];
        if (ospkg_sha256_buf(manifest_buf, manifest_len, manifest_hex) != 0 ||
            strcmp(manifest_hex, out_info->manifest_sha256) != 0) {
            fprintf(stderr, "ospkg: MANIFEST digest mismatch for %s\n", out_info->name);
            goto fail;
        }
        if (expected && expected->format == 2 &&
            strcmp(manifest_hex, expected->manifest_sha256) != 0) {
            fprintf(stderr, "ospkg: MANIFEST digest mismatch against INDEX.v2 for %s\n",
                    expected->name);
            goto fail;
        }
        ospkg_file_list_t manifest_fl;
        if (ospkg_parse_manifest_buf(manifest_buf, manifest_len, &manifest_fl) != 0) {
            fprintf(stderr, "ospkg: invalid MANIFEST for %s\n", out_info->name);
            goto fail;
        }
        ospkg_file_list_t final_fl;
        memset(&final_fl, 0, sizeof(final_fl));
        final_fl.format = 2;
        snprintf(final_fl.owner, sizeof(final_fl.owner), "%s", out_info->name);
        for (size_t i = 0; i < manifest_fl.count; i++) {
            const ospkg_file_entry_t *me = &manifest_fl.entries[i];
            ospkg_file_entry_t fe;
            memset(&fe, 0, sizeof(fe));
            snprintf(fe.partition, sizeof(fe.partition), "root");
            snprintf(fe.path, sizeof(fe.path), "%s", me->path);
            snprintf(fe.owner, sizeof(fe.owner), "%s", out_info->name);
            snprintf(fe.config_baseline, sizeof(fe.config_baseline), "-");
            bool cfg = ospkg_pkginfo_list_has(out_info->config_files_raw, me->path);
            const char *disp = cfg ? "config" :
                               (out_info->protected_flag ? "protected" : "managed");
            snprintf(fe.disposition, sizeof(fe.disposition), "%s", disp);
            if (me->kind == OSPKG_NODE_FILE) {
                const ospkg_file_entry_t *pe = ospkg_file_list_find_const(out_files, me->path);
                if (!pe || pe->kind != OSPKG_NODE_FILE ||
                    pe->size != me->size || strcmp(pe->sha256, me->sha256) != 0) {
                    fprintf(stderr, "ospkg: payload mismatch for %s\n", me->path);
                    ospkg_file_list_free(&manifest_fl);
                    ospkg_file_list_free(&final_fl);
                    goto fail;
                }
                fe.kind = OSPKG_NODE_FILE;
                fe.mode = me->mode;
                fe.size = me->size;
                snprintf(fe.sha256, sizeof(fe.sha256), "%s", me->sha256);
                if (cfg) {
                    snprintf(fe.config_baseline, sizeof(fe.config_baseline), "%s", me->sha256);
                }
            } else if (me->kind == OSPKG_NODE_SYMLINK) {
                fe.kind = OSPKG_NODE_SYMLINK;
                snprintf(fe.target, sizeof(fe.target), "%s", me->target);
                fe.mode = 0;
                fe.size = 0;
                char resolved[OSPKG_MAX_PATH * 2];
                if (resolve_symlink_escapes(fe.path, fe.target, resolved,
                                            sizeof(resolved)) != 0 || resolved[0] != '/') {
                    fprintf(stderr, "ospkg: symlink escapes root: %s\n", fe.path);
                    ospkg_file_list_free(&manifest_fl);
                    ospkg_file_list_free(&final_fl);
                    goto fail;
                }
            } else {
                ospkg_file_list_free(&manifest_fl);
                ospkg_file_list_free(&final_fl);
                goto fail;
            }
            if (ospkg_file_list_push_node(&final_fl, &fe) != 0) {
                ospkg_file_list_free(&manifest_fl);
                ospkg_file_list_free(&final_fl);
                rc = OSPKG_ERR_IO;
                goto fail;
            }
        }
        for (size_t i = 0; i < out_files->count; i++) {
            const ospkg_file_entry_t *me = ospkg_file_list_find_const(
                &manifest_fl, out_files->entries[i].path);
            if (!me || me->kind != OSPKG_NODE_FILE) {
                fprintf(stderr, "ospkg: undeclared payload %s in %s\n",
                        out_files->entries[i].path, out_info->name);
                ospkg_file_list_free(&manifest_fl);
                ospkg_file_list_free(&final_fl);
                goto fail;
            }
        }
        for (size_t i = 0; i < final_fl.count; i++) {
            char parent[OSPKG_MAX_PATH];
            snprintf(parent, sizeof(parent), "%s", final_fl.entries[i].path);
            for (;;) {
                char *sl = strrchr(parent, '/');
                if (!sl || sl == parent) break;
                *sl = '\0';
                if (ospkg_file_list_find_const(&final_fl, parent)) {
                    fprintf(stderr, "ospkg: path conflict inside package: %s and %s\n",
                            parent, final_fl.entries[i].path);
                    ospkg_file_list_free(&manifest_fl);
                    ospkg_file_list_free(&final_fl);
                    goto fail;
                }
            }
        }
        for (size_t i = 0; i < manifest_fl.count; i++) {
            const ospkg_file_entry_t *me = &manifest_fl.entries[i];
            if (me->kind == OSPKG_NODE_FILE &&
                strcmp(out_info->license_files_raw, "-") != 0 &&
                ospkg_pkginfo_list_has(out_info->license_files_raw, me->path)) {
                /* present */
            }
        }
        const char *path_lists[2] = {
            out_info->license_files_raw, out_info->config_files_raw
        };
        for (int li = 0; li < 2; li++) {
            if (strcmp(path_lists[li], "-") == 0) continue;
            char tmp[OSPKG_MAX_LIST_RAW];
            snprintf(tmp, sizeof(tmp), "%s", path_lists[li]);
            char *p = tmp;
            for (;;) {
                char *comma = strchr(p, ',');
                if (comma) *comma = '\0';
                const ospkg_file_entry_t *fe = ospkg_file_list_find_const(&final_fl, p);
                if (!fe || fe->kind != OSPKG_NODE_FILE) {
                    fprintf(stderr, "ospkg: package %s declares missing file %s\n",
                            out_info->name, p);
                    ospkg_file_list_free(&manifest_fl);
                    ospkg_file_list_free(&final_fl);
                    goto fail;
                }
                if (!comma) break;
                p = comma + 1;
            }
        }
        ospkg_file_list_free(&manifest_fl);
        ospkg_file_list_free(out_files);
        *out_files = final_fl;
    } else {
        if (expected) {
            if (expected->format == 2) {
                fprintf(stderr, "ospkg: v1 package does not match INDEX.v2\n");
                goto fail;
            }
            if (strcmp(out_info->name, expected->name) != 0 ||
                strcmp(out_info->version_str, expected->version_str) != 0 ||
                strcmp(out_info->arch, expected->arch) != 0 ||
                strcmp(out_info->platform, expected->platform) != 0 ||
                out_info->type != expected->type ||
                strcmp(out_info->deps_raw, expected->deps_raw) != 0) {
                fprintf(stderr, "ospkg: PKGINFO mismatch against INDEX.txt for %s\n",
                        expected->name);
                goto fail;
            }
        }
    }

    /* Cross-check v2 identity against INDEX.v2. */
    if (expected && expected->format == 2) {
        if (!is_v2 ||
            strcmp(out_info->name, expected->name) != 0 ||
            strcmp(out_info->version_str, expected->version_str) != 0 ||
            out_info->revision != expected->revision ||
            strcmp(out_info->domain, expected->domain) != 0 ||
            strcmp(out_info->arch, expected->arch) != 0 ||
            strcmp(out_info->platform, expected->platform) != 0 ||
            strcmp(out_info->abi, expected->abi) != 0 ||
            out_info->type != expected->type ||
            strcmp(out_info->deps_raw, expected->deps_raw) != 0 ||
            strcmp(out_info->conflicts_raw, expected->conflicts_raw) != 0 ||
            strcmp(out_info->manifest_sha256, expected->manifest_sha256) != 0) {
            fprintf(stderr, "ospkg: PKGINFO mismatch against INDEX.v2 for %s\n",
                    expected->name);
            goto fail;
        }
    }

    /* Arch/platform/ABI and domain checks. */
    if (strcmp(out_info->arch, "any") != 0 && strcmp(out_info->arch, ctx->arch) != 0) {
        fprintf(stderr, "ospkg: arch mismatch (%s != %s)\n", out_info->arch, ctx->arch);
        goto fail;
    }
    if (strcmp(out_info->platform, "any") != 0) {
        const char *chan_plat = ospkg_channel_platform(ctx);
        if (!ctx->has_platform ||
            (strcmp(out_info->platform, ctx->platform) != 0 &&
             strcmp(out_info->platform, chan_plat) != 0)) {
            fprintf(stderr, "ospkg: platform mismatch (%s != %s)\n",
                    out_info->platform, ctx->has_platform ? ctx->platform : "<unknown>");
            goto fail;
        }
    }
    if (is_v2) {
        if (strcmp(out_info->abi, "any") != 0 && strcmp(out_info->abi, ctx->abi) != 0) {
            fprintf(stderr, "ospkg: abi mismatch (%s != %s)\n", out_info->abi, ctx->abi);
            goto fail;
        }
        if (strcmp(out_info->domain, "runtime") != 0) {
            fprintf(stderr, "ospkg: package %s domain '%s' is not allowed in a runtime image\n",
                    out_info->name, out_info->domain);
            goto fail;
        }
    }

    bool want_boot = (out_info->type == OSPKG_TYPE_KERNEL || out_info->type == OSPKG_TYPE_BOOT);
    for (size_t i = 0; i < out_files->count; i++) {
        bool in_boot = path_is_under_boot(out_files->entries[i].path);
        if (want_boot && !in_boot) {
            fprintf(stderr, "ospkg: %s package contains non-/boot path: %s\n",
                    ospkg_type_to_str(out_info->type), out_files->entries[i].path);
            goto fail;
        }
        if (!want_boot && in_boot) {
            fprintf(stderr, "ospkg: %s package must not touch /boot: %s\n",
                    ospkg_type_to_str(out_info->type), out_files->entries[i].path);
            goto fail;
        }
    }

    if (out_total_bytes) *out_total_bytes = total_unpacked;
    free(pkginfo_buf);
    free(manifest_buf);
    return OSPKG_OK;

fail:
    ospkg_stream_close(&stream);
    free(pkginfo_buf);
    free(manifest_buf);
    ospkg_file_list_free(out_files);
    if (stage_files) (void)ospkg_rm_rf(stage_dir);
    return rc;
}

int ospkg_verify_and_stage_pkg(const ospkg_ctx_t *ctx,
                               const char *archive_path,
                               const ospkg_index_entry_t *expected,
                               const char *stage_dir,
                               ospkg_pkginfo_t *out_info,
                               ospkg_file_list_t *out_files,
                               uint64_t *out_total_bytes)
{
    return ospkg_verify_and_scan_pkg(ctx, archive_path, expected, true, stage_dir,
                                     out_info, out_files, out_total_bytes);
}
