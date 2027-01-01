#include "ospkg.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef OS01_HOST_TEST
#include <sys/file.h>
#endif

void ospkg_db_free(ospkg_db_t *db)
{
    if (!db) return;
    free(db->entries);
    db->entries = NULL;
    db->count = 0;
    db->cap = 0;
}

static int db_parse_u32_str(const char *s, bool allow_zero, uint32_t *out)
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

static bool db_valid_token(const char *s, size_t max_len)
{
    if (!s || !s[0] || strlen(s) >= max_len) return false;
    for (size_t i = 0; s[i]; i++) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
              c == '_' || c == '-' || c == '.')) {
            return false;
        }
    }
    return true;
}

static bool db_parse_u64_str(const char *s, uint64_t *out)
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

int ospkg_db_parse_entry_line(const char *line, ospkg_db_entry_t *out)
{
    memset(out, 0, sizeof(*out));
    char buf[OSPKG_INDEX_MAX_LINE + 1];
    size_t len = strlen(line);
    if (len == 0 || len >= sizeof(buf)) return -1;
    memcpy(buf, line, len + 1);

    char *fields[14];
    size_t fi = 0;
    char *cur = buf;
    for (;;) {
        if (fi >= 14) return -1;
        fields[fi++] = cur;
        char *tab = strchr(cur, '\t');
        if (!tab) break;
        *tab = '\0';
        cur = tab + 1;
    }
    if (fi == 7) {
        out->format = 1;
        snprintf(out->domain, sizeof(out->domain), "runtime");
        snprintf(out->conflicts_raw, sizeof(out->conflicts_raw), "-");
        snprintf(out->disposition, sizeof(out->disposition), "explicit");
        if (!ospkg_validate_name(fields[0])) return -1;
        snprintf(out->name, sizeof(out->name), "%s", fields[0]);
        if (ospkg_parse_ver(fields[1], &out->version) != 0) return -1;
        snprintf(out->version_str, sizeof(out->version_str), "%s", fields[1]);
        if (!ospkg_validate_arch(fields[2])) return -1;
        snprintf(out->arch, sizeof(out->arch), "%s", fields[2]);
        out->type = ospkg_type_from_str(fields[3]);
        if (out->type == OSPKG_TYPE_UNKNOWN) return -1;
        if (!ospkg_validate_sha256(fields[4])) return -1;
        snprintf(out->sha256, sizeof(out->sha256), "%s", fields[4]);
        uint64_t ep = 0;
        if (!db_parse_u64_str(fields[5], &ep)) return -1;
        out->install_epoch = ep;
        if (ospkg_parse_deps(fields[6], out->deps, OSPKG_MAX_DEPS, &out->dep_count) != 0) {
            return -1;
        }
        snprintf(out->deps_raw, sizeof(out->deps_raw), "%s", fields[6]);
        return 0;
    }
    if (fi != 14) return -1;
    out->format = 2;
    if (!ospkg_validate_name(fields[0])) return -1;
    snprintf(out->name, sizeof(out->name), "%s", fields[0]);
    if (ospkg_parse_ver(fields[1], &out->version) != 0) return -1;
    snprintf(out->version_str, sizeof(out->version_str), "%s", fields[1]);
    uint32_t rev = 0;
    if (db_parse_u32_str(fields[2], false, &rev) != 0) return -1;
    out->revision = (int)rev;
    if (!ospkg_validate_domain(fields[3])) return -1;
    snprintf(out->domain, sizeof(out->domain), "%s", fields[3]);
    if (!ospkg_validate_arch(fields[4])) return -1;
    snprintf(out->arch, sizeof(out->arch), "%s", fields[4]);
    if (!ospkg_validate_platform(fields[5])) return -1;
    snprintf(out->platform, sizeof(out->platform), "%s", fields[5]);
    if (!ospkg_validate_abi(fields[6])) return -1;
    snprintf(out->abi, sizeof(out->abi), "%s", fields[6]);
    out->type = ospkg_type_from_str(fields[7]);
    if (out->type == OSPKG_TYPE_UNKNOWN) return -1;
    if (!ospkg_validate_sha256(fields[8])) return -1;
    snprintf(out->sha256, sizeof(out->sha256), "%s", fields[8]);
    uint64_t ep = 0;
    if (!db_parse_u64_str(fields[9], &ep)) return -1;
    out->install_epoch = ep;
    if (!db_valid_token(fields[10], sizeof(out->disposition))) return -1;
    snprintf(out->disposition, sizeof(out->disposition), "%s", fields[10]);
    if (strlen(fields[11]) >= sizeof(out->deps_raw) ||
        ospkg_parse_deps_ex(fields[11], true, out->deps, OSPKG_MAX_DEPS,
                            &out->dep_count) != 0) return -1;
    snprintf(out->deps_raw, sizeof(out->deps_raw), "%s", fields[11]);
    if (strlen(fields[12]) >= sizeof(out->conflicts_raw) ||
        ospkg_parse_deps_ex(fields[12], true, out->conflicts, OSPKG_MAX_DEPS,
                            &out->conflict_count) != 0) return -1;
    snprintf(out->conflicts_raw, sizeof(out->conflicts_raw), "%s", fields[12]);
    if (!ospkg_validate_sha256(fields[13])) return -1;
    snprintf(out->manifest_sha256, sizeof(out->manifest_sha256), "%s", fields[13]);
    return 0;
}

int ospkg_db_format_entry(const ospkg_db_entry_t *ent, char *out, size_t out_sz)
{
    if (ent->format == 2) {
        const char *disp = ent->disposition[0] ? ent->disposition : "explicit";
        int n = snprintf(out, out_sz,
                         "%s\t%s\t%d\t%s\t%s\t%s\t%s\t%s\t%s\t%llu\t%s\t%s\t%s\t%s",
                         ent->name, ent->version_str, ent->revision,
                         ent->domain[0] ? ent->domain : "runtime",
                         ent->arch,
                         ent->platform[0] ? ent->platform : "any",
                         ent->abi[0] ? ent->abi : "any",
                         ospkg_type_to_str(ent->type),
                         ent->sha256,
                         (unsigned long long)ent->install_epoch,
                         disp,
                         ent->deps_raw[0] ? ent->deps_raw : "-",
                         ent->conflicts_raw[0] ? ent->conflicts_raw : "-",
                         ent->manifest_sha256[0] ? ent->manifest_sha256 : "-");
        return (n < 0 || (size_t)n >= out_sz) ? -1 : 0;
    }
    int n = snprintf(out, out_sz, "%s\t%s\t%s\t%s\t%s\t%llu\t%s",
                     ent->name,
                     ent->version_str,
                     ent->arch,
                     ospkg_type_to_str(ent->type),
                     ent->sha256,
                     (unsigned long long)ent->install_epoch,
                     ent->deps_raw[0] ? ent->deps_raw : "-");
    if (n < 0 || (size_t)n >= out_sz) {
        return -1;
    }
    return 0;
}

static bool db_kv_token(const char *line, const char *key, char *out, size_t out_sz)
{
    /* line is without leading "# " */
    char tmp[OSPKG_INDEX_MAX_LINE + 1];
    if (strlen(line) >= sizeof(tmp)) return false;
    snprintf(tmp, sizeof(tmp), "%s", line);
    char *p = tmp;
    for (;;) {
        char *sp = strchr(p, ' ');
        if (sp) *sp = '\0';
        char *eq = strchr(p, '=');
        if (eq) {
            *eq = '\0';
            if (strcmp(p, key) == 0) {
                size_t vl = strlen(eq + 1);
                if (vl >= out_sz) return false;
                memcpy(out, eq + 1, vl + 1);
                return true;
            }
        }
        if (!sp) break;
        p = sp + 1;
    }
    return false;
}

int ospkg_db_load(const ospkg_ctx_t *ctx, ospkg_db_t *db)
{
    memset(db, 0, sizeof(*db));
    char p[OSPKG_MAX_PATH];
    if (ospkg_pkg_path(ctx, "installed.db", p, sizeof(p)) != 0) {
        return -1;
    }
    char *buf = NULL;
    size_t len = 0;
    if (ospkg_read_file_all(p, OSPKG_INDEX_MAX_BYTES, &buf, &len) != 0) {
        if (errno == ENOENT) {
            return 0; /* empty DB */
        }
        return -1;
    }

    const char *v2header = "# ospkg-db-v2";
    if (len >= strlen(v2header) && memcmp(buf, v2header, strlen(v2header)) == 0) {
        db->format = 2;
    } else {
        db->format = 1;
    }
    bool have_meta = false;
    size_t pos = 0;
    while (pos < len) {
        const char *nl = (const char *)memchr(buf + pos, '\n', len - pos);
        size_t l = nl ? (size_t)(nl - (buf + pos)) : (len - pos);
        if (l > 0 && buf[pos + l - 1] == '\r') {
            free(buf);
            ospkg_db_free(db);
            return -1;
        }
        if (l == 0) {
            pos += (nl ? 1 : 0);
            continue;
        }
        if (buf[pos] == '#') {
            if (db->format == 2 && l > 2 && buf[pos + 1] == ' ') {
                char line[OSPKG_INDEX_MAX_LINE + 1];
                if (l - 2 >= sizeof(line)) { free(buf); ospkg_db_free(db); return -1; }
                memcpy(line, buf + pos + 2, l - 2);
                line[l - 2] = '\0';
                if (strncmp(line, "format=", 7) == 0) {
                    char val[OSPKG_MAX_TARGET];
                    if (!db_kv_token(line, "format", val, sizeof(val)) ||
                        strcmp(val, "2") != 0) {
                        free(buf); ospkg_db_free(db); return -1;
                    }
                    if (!db_kv_token(line, "target", db->target, sizeof(db->target)) ||
                        !db_kv_token(line, "arch", db->arch, sizeof(db->arch)) ||
                        !db_kv_token(line, "platform", db->platform, sizeof(db->platform)) ||
                        !db_kv_token(line, "abi", db->abi, sizeof(db->abi)) ||
                        !db_kv_token(line, "snapshot", db->snapshot, sizeof(db->snapshot))) {
                        free(buf); ospkg_db_free(db); return -1;
                    }
                    have_meta = true;
                }
            }
            pos += l + (nl ? 1 : 0);
            continue;
        }
        if (l >= OSPKG_INDEX_MAX_LINE) {
            free(buf);
            ospkg_db_free(db);
            return -1;
        }
        char line[OSPKG_INDEX_MAX_LINE + 1];
        memcpy(line, buf + pos, l);
        line[l] = '\0';

        ospkg_db_entry_t ent;
        if (ospkg_db_parse_entry_line(line, &ent) != 0) {
            free(buf);
            ospkg_db_free(db);
            return -1;
        }
        if (db->format == 2 && ent.format != 2) {
            free(buf);
            ospkg_db_free(db);
            return -1;
        }
        if (ospkg_db_upsert(db, &ent) != 0) {
            free(buf);
            ospkg_db_free(db);
            return -1;
        }
        pos += l + (nl ? 1 : 0);
    }
    free(buf);
    if (db->format == 2 && !have_meta) {
        ospkg_db_free(db);
        return -1;
    }
    return 0;
}

int ospkg_db_serialize(const ospkg_ctx_t *ctx, const ospkg_db_t *db,
                       char **out_buf, size_t *out_len)
{
    if (!ctx || !db || !out_buf) return -1;
    *out_buf = NULL;
    if (out_len) *out_len = 0;

    size_t cap = 4096;
    char *out = (char *)malloc(cap);
    if (!out) return -1;
    size_t used = 0;
    bool v2 = (db->format == 2);

    if (v2) {
        char hdr[OSPKG_MAX_PATH * 2];
        const char *target = db->target[0] ? db->target : ctx->target;
        const char *arch = db->arch[0] ? db->arch : ctx->arch;
        const char *platform = db->platform[0] ? db->platform : ctx->platform;
        const char *abi = db->abi[0] ? db->abi : ctx->abi;
        const char *snapshot = db->snapshot[0] ? db->snapshot : "-";
        int hn = snprintf(hdr, sizeof(hdr),
                          "# ospkg-db-v2\n# format=2 target=%s arch=%s platform=%s abi=%s snapshot=%s\n",
                          target, arch, platform, abi, snapshot);
        if (hn < 0 || (size_t)hn >= sizeof(hdr)) { free(out); return -1; }
        if ((size_t)hn + 1 > cap) {
            while ((size_t)hn + 1 > cap) cap *= 2;
            char *nb = (char *)realloc(out, cap);
            if (!nb) { free(out); return -1; }
            out = nb;
        }
        memcpy(out, hdr, (size_t)hn);
        used = (size_t)hn;
    }

    for (size_t i = 0; i < db->count; i++) {
        ospkg_db_entry_t copy = db->entries[i];
        if (v2) {
            copy.format = 2;
            if (!copy.disposition[0]) snprintf(copy.disposition, sizeof(copy.disposition), "explicit");
            if (!copy.domain[0]) snprintf(copy.domain, sizeof(copy.domain), "runtime");
            if (!copy.platform[0]) snprintf(copy.platform, sizeof(copy.platform), "any");
            if (!copy.abi[0]) snprintf(copy.abi, sizeof(copy.abi), "any");
        } else {
            copy.format = 1;
        }
        char line[OSPKG_INDEX_MAX_LINE + 2];
        if (ospkg_db_format_entry(&copy, line, sizeof(line) - 1) != 0) {
            free(out);
            return -1;
        }
        size_t l = strlen(line);
        line[l++] = '\n';
        if (used + l + 1 > cap) {
            while (used + l + 1 > cap) cap *= 2;
            char *nb = (char *)realloc(out, cap);
            if (!nb) {
                free(out);
                return -1;
            }
            out = nb;
        }
        memcpy(out + used, line, l);
        used += l;
    }

    *out_buf = out;
    if (out_len) *out_len = used;
    return 0;
}

int ospkg_db_content_sha256(const ospkg_ctx_t *ctx, const ospkg_db_t *db,
                            char out_hex[OSPKG_MAX_SHA256])
{
    char *buf = NULL;
    size_t len = 0;
    if (ospkg_db_serialize(ctx, db, &buf, &len) != 0) return -1;
    int rc = ospkg_sha256_buf(buf, len, out_hex);
    free(buf);
    return rc;
}

int ospkg_db_file_sha256(const ospkg_ctx_t *ctx,
                         char out_hex[OSPKG_MAX_SHA256])
{
    char p[OSPKG_MAX_PATH];
    if (ospkg_pkg_path(ctx, "installed.db", p, sizeof(p)) != 0) {
        return -1;
    }
    return ospkg_sha256_file(p, out_hex);
}

int ospkg_db_save(const ospkg_ctx_t *ctx, const ospkg_db_t *db)
{
    char dir[OSPKG_MAX_PATH];
    if (ospkg_pkg_path(ctx, "", dir, sizeof(dir)) != 0 ||
        ospkg_mkdir_p(dir, 0755) != 0) {
        return -1;
    }
    char p[OSPKG_MAX_PATH];
    if (ospkg_pkg_path(ctx, "installed.db", p, sizeof(p)) != 0) {
        return -1;
    }
    char *out = NULL;
    size_t used = 0;
    if (ospkg_db_serialize(ctx, db, &out, &used) != 0) {
        return -1;
    }
    int rc = ospkg_write_file_atomic(p, out, used, 0644);
    free(out);
    return rc;
}

ospkg_db_entry_t *ospkg_db_find(ospkg_db_t *db, const char *name)
{
    for (size_t i = 0; i < db->count; i++) {
        if (strcmp(db->entries[i].name, name) == 0) {
            return &db->entries[i];
        }
    }
    return NULL;
}

const ospkg_db_entry_t *ospkg_db_find_const(const ospkg_db_t *db, const char *name)
{
    for (size_t i = 0; i < db->count; i++) {
        if (strcmp(db->entries[i].name, name) == 0) {
            return &db->entries[i];
        }
    }
    return NULL;
}

int ospkg_db_upsert(ospkg_db_t *db, const ospkg_db_entry_t *ent)
{
    ospkg_db_entry_t *ex = ospkg_db_find(db, ent->name);
    if (ex) {
        *ex = *ent;
        return 0;
    }
    if (db->count == db->cap) {
        size_t ncap = db->cap ? db->cap * 2 : 32;
        ospkg_db_entry_t *ne = (ospkg_db_entry_t *)realloc(
            db->entries, ncap * sizeof(ospkg_db_entry_t));
        if (!ne) return -1;
        db->entries = ne;
        db->cap = ncap;
    }
    db->entries[db->count++] = *ent;
    return 0;
}

int ospkg_db_remove(ospkg_db_t *db, const char *name)
{
    for (size_t i = 0; i < db->count; i++) {
        if (strcmp(db->entries[i].name, name) == 0) {
            if (i + 1 < db->count) {
                memmove(&db->entries[i], &db->entries[i + 1],
                        (db->count - i - 1) * sizeof(ospkg_db_entry_t));
            }
            db->count--;
            return 0;
        }
    }
    return -1;
}

static bool db_valid_partition(const char *s)
{
    if (!s || !s[0] || strlen(s) >= OSPKG_MAX_PARTITION) return false;
    for (size_t i = 0; s[i]; i++) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
              c == '_' || c == '-')) return false;
    }
    return true;
}

static bool db_valid_disposition_v2(const char *s)
{
    return s && (strcmp(s, "managed") == 0 || strcmp(s, "config") == 0 ||
                 strcmp(s, "protected") == 0);
}

static bool db_parse_mode_str(const char *s, mode_t *out)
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

static bool db_valid_v2_symlink_target(const char *tgt)
{
    if (!tgt || !tgt[0]) return false;
    size_t tl = strlen(tgt);
    if (tl >= OSPKG_MAX_SYMLINK_TARGET || tgt[0] == '/') return false;
    for (size_t i = 0; i < tl; i++) {
        unsigned char c = (unsigned char)tgt[i];
        if (c < 0x20 || c == 0x7f || c == '\\') return false;
    }
    const char *seg = tgt;
    for (size_t i = 0; i <= tl; i++) {
        if (i == tl || tgt[i] == '/') {
            size_t sl = (size_t)(&tgt[i] - seg);
            if (sl == 0) return false;
            if (sl == 1 && seg[0] == '.') return false;
            seg = &tgt[i + 1];
        }
    }
    return true;
}

static size_t *db_sorted_entry_indices(const ospkg_file_list_t *fl)
{
    if (fl->count == 0) return NULL;
    size_t *idx = (size_t *)malloc(fl->count * sizeof(size_t));
    if (!idx) return NULL;
    for (size_t i = 0; i < fl->count; i++) idx[i] = i;
    for (size_t i = 1; i < fl->count; i++) {
        size_t cur = idx[i];
        size_t j = i;
        while (j > 0 && strcmp(fl->entries[idx[j - 1]].path,
                                fl->entries[cur].path) > 0) {
            idx[j] = idx[j - 1];
            j--;
        }
        idx[j] = cur;
    }
    return idx;
}

static int db_format_file_row(const ospkg_file_list_t *fl,
                              const ospkg_file_entry_t *e,
                              char *out, size_t out_sz)
{
    const char *owner = e->owner[0] ? e->owner : fl->owner;
    const char *part = e->partition[0] ? e->partition : "root";
    const char *disp = e->disposition[0] ? e->disposition : "managed";
    if (e->kind == OSPKG_NODE_SYMLINK) {
        int n = snprintf(out, out_sz,
                         "symlink\t%s\t%s\t%s\t%s\t-\t0\t-\t%s",
                         part, e->path, owner, e->target, disp);
        return (n < 0 || (size_t)n >= out_sz) ? -1 : 0;
    }
    const char *baseline = "-";
    if (strcmp(disp, "config") == 0) {
        baseline = (e->config_baseline[0] && strcmp(e->config_baseline, "-") != 0)
                       ? e->config_baseline : e->sha256;
    } else if (e->config_baseline[0] && strcmp(e->config_baseline, "-") != 0) {
        baseline = e->config_baseline;
    }
    int n = snprintf(out, out_sz,
                     "file\t%s\t%s\t%s\t%04o\t%s\t%llu\t%s\t%s",
                     part, e->path, owner, (unsigned)(e->mode & 07777u),
                     e->sha256, (unsigned long long)e->size, baseline, disp);
    return (n < 0 || (size_t)n >= out_sz) ? -1 : 0;
}

int ospkg_files_list_load(const char *path, ospkg_file_list_t *out)
{
    memset(out, 0, sizeof(*out));
    char *buf = NULL;
    size_t len = 0;
    if (ospkg_read_file_all(path, OSPKG_INDEX_MAX_BYTES, &buf, &len) != 0) {
        if (errno == ENOENT) return 0;
        return -1;
    }
    if (memchr(buf, '\0', len) != NULL) {
        free(buf);
        return -1;
    }
    bool v2 = false;
    const char *hdr = "# ospkg-files-v2";
    size_t hdr_len = strlen(hdr);
    if (len >= hdr_len && memcmp(buf, hdr, hdr_len) == 0 &&
        (len == hdr_len || buf[hdr_len] == '\n')) {
        v2 = true;
    }

    size_t pos = 0;
    bool have_header = false;
    bool have_meta = false;
    while (pos < len) {
        const char *nl = (const char *)memchr(buf + pos, '\n', len - pos);
        size_t l = nl ? (size_t)(nl - (buf + pos)) : (len - pos);
        if (l > OSPKG_INDEX_MAX_LINE) goto fail;
        if (l > 0 && buf[pos + l - 1] == '\r') goto fail;
        if (l == 0) {
            pos += l + (nl ? 1 : 0);
            continue;
        }
        char line[OSPKG_INDEX_MAX_LINE + 1];
        memcpy(line, buf + pos, l);
        line[l] = '\0';

        if (v2) {
            if (!have_header) {
                if (strcmp(line, "# ospkg-files-v2") != 0) goto fail;
                have_header = true;
                pos += l + (nl ? 1 : 0);
                continue;
            }
            if (!have_meta) {
                const char *prefix = "# format=2 owner=";
                size_t pl = strlen(prefix);
                if (strncmp(line, prefix, pl) != 0 || strlen(line) <= pl) goto fail;
                const char *owner = line + pl;
                if (!ospkg_validate_name(owner)) goto fail;
                snprintf(out->owner, sizeof(out->owner), "%s", owner);
                out->format = 2;
                have_meta = true;
                pos += l + (nl ? 1 : 0);
                continue;
            }
            if (line[0] == '#') goto fail;
            char *fields[10];
            size_t fi = 0;
            char *cur = line;
            for (;;) {
                if (fi >= 10) goto fail;
                fields[fi++] = cur;
                char *tab = strchr(cur, '\t');
                if (!tab) break;
                *tab = '\0';
                cur = tab + 1;
            }
            if (fi != 9) goto fail;
            if (!db_valid_partition(fields[1])) goto fail;
            if (!ospkg_validate_abs_path(fields[2])) goto fail;
            if (!ospkg_validate_name(fields[3]) ||
                strcmp(fields[3], out->owner) != 0) goto fail;
            if (ospkg_file_list_find(out, fields[2])) goto fail;
            ospkg_file_entry_t ent;
            memset(&ent, 0, sizeof(ent));
            snprintf(ent.partition, sizeof(ent.partition), "%s", fields[1]);
            snprintf(ent.path, sizeof(ent.path), "%s", fields[2]);
            snprintf(ent.owner, sizeof(ent.owner), "%s", fields[3]);
            if (!db_valid_disposition_v2(fields[8])) goto fail;
            snprintf(ent.disposition, sizeof(ent.disposition), "%s", fields[8]);
            snprintf(ent.config_baseline, sizeof(ent.config_baseline), "-");
            if (strcmp(fields[0], "file") == 0) {
                mode_t mode = 0;
                if (!db_parse_mode_str(fields[4], &mode)) goto fail;
                if (!ospkg_validate_sha256(fields[5])) goto fail;
                uint64_t size = 0;
                if (!db_parse_u64_str(fields[6], &size)) goto fail;
                if (strcmp(fields[8], "config") == 0) {
                    if (!ospkg_validate_sha256(fields[7])) goto fail;
                    snprintf(ent.config_baseline, sizeof(ent.config_baseline),
                             "%s", fields[7]);
                } else if (strcmp(fields[7], "-") != 0) {
                    goto fail;
                }
                ent.kind = OSPKG_NODE_FILE;
                ent.mode = mode;
                ent.size = size;
                snprintf(ent.sha256, sizeof(ent.sha256), "%s", fields[5]);
            } else if (strcmp(fields[0], "symlink") == 0) {
                if (!db_valid_v2_symlink_target(fields[4])) goto fail;
                if (strcmp(fields[5], "-") != 0 ||
                    strcmp(fields[6], "0") != 0 ||
                    strcmp(fields[7], "-") != 0) goto fail;
                if (strcmp(fields[8], "config") == 0) goto fail;
                ent.kind = OSPKG_NODE_SYMLINK;
                snprintf(ent.target, sizeof(ent.target), "%s", fields[4]);
                ent.mode = 0;
                ent.size = 0;
            } else {
                goto fail;
            }
            if (ospkg_file_list_push_node(out, &ent) != 0) goto fail;
        } else {
            if (line[0] == '#') goto fail;
            char *tab = strchr(line, '\t');
            if (!tab) goto fail;
            *tab = '\0';
            const char *sha = line;
            const char *fp = tab + 1;
            if (!ospkg_validate_sha256(sha) ||
                !ospkg_validate_abs_path(fp) ||
                ospkg_file_list_find(out, fp)) goto fail;
            if (ospkg_file_list_push(out, fp, sha, 0644, 0) != 0) goto fail;
        }
        pos += l + (nl ? 1 : 0);
    }
    free(buf);
    if (v2 && (!have_header || !have_meta)) {
        ospkg_file_list_free(out);
        return -1;
    }
    return 0;

fail:
    free(buf);
    ospkg_file_list_free(out);
    return -1;
}

int ospkg_files_list_save(const char *path, const ospkg_file_list_t *fl)
{
    size_t cap = 4096;
    char *buf = (char *)malloc(cap);
    if (!buf) return -1;
    size_t used = 0;
    bool v2 = (fl->format == 2);
    if (v2) {
        if (!ospkg_validate_name(fl->owner)) {
            free(buf);
            return -1;
        }
        char hdr[256];
        int hn = snprintf(hdr, sizeof(hdr),
                          "# ospkg-files-v2\n# format=2 owner=%s\n", fl->owner);
        if (hn < 0 || (size_t)hn >= sizeof(hdr) || (size_t)hn + 1 > cap) {
            free(buf);
            return -1;
        }
        memcpy(buf, hdr, (size_t)hn);
        used = (size_t)hn;
    }
    size_t *order = db_sorted_entry_indices(fl);
    if (fl->count > 0 && !order) {
        free(buf);
        return -1;
    }
    for (size_t oi = 0; oi < fl->count; oi++) {
        size_t i = order ? order[oi] : oi;
        const ospkg_file_entry_t *e = &fl->entries[i];
        char line[OSPKG_MAX_PATH + 256];
        int n;
        if (v2) {
            n = db_format_file_row(fl, e, line, sizeof(line));
            if (n == 0) {
                size_t l = strlen(line);
                if (l >= sizeof(line) - 1) {
                    free(order);
                    free(buf);
                    return -1;
                }
                line[l++] = '\n';
                line[l] = '\0';
                n = (int)l;
            } else {
                n = -1;
            }
        } else {
            n = snprintf(line, sizeof(line), "%s\t%s\n", e->sha256, e->path);
            if (n < 0 || (size_t)n >= sizeof(line)) n = -1;
        }
        if (n < 0) {
            free(order);
            free(buf);
            return -1;
        }
        if (used + (size_t)n + 1 > cap) {
            while (used + (size_t)n + 1 > cap) cap *= 2;
            char *nb = (char *)realloc(buf, cap);
            if (!nb) {
                free(order);
                free(buf);
                return -1;
            }
            buf = nb;
        }
        memcpy(buf + used, line, (size_t)n);
        used += (size_t)n;
    }
    free(order);
    int rc = ospkg_write_file_atomic(path, buf, used, 0644);
    free(buf);
    return rc;
}

int ospkg_check_file_conflicts(const ospkg_ctx_t *ctx, const char *self_name,
                               const ospkg_file_list_t *new_files)
{
    char files_dir[OSPKG_MAX_PATH];
    if (ospkg_pkg_path(ctx, "files", files_dir, sizeof(files_dir)) != 0) {
        return OSPKG_ERR_IO;
    }
    DIR *d = opendir(files_dir);
    if (!d) {
        return (errno == ENOENT) ? OSPKG_OK : OSPKG_ERR_IO;
    }
    char self_file[OSPKG_MAX_NAME + 8];
    snprintf(self_file, sizeof(self_file), "%s.list", self_name);

    struct dirent *de;
    int rc = OSPKG_OK;
    while ((de = readdir(d)) != NULL) {
        size_t nlen = strlen(de->d_name);
        if (nlen <= 5 || strcmp(de->d_name + nlen - 5, ".list") != 0) {
            continue;
        }
        if (strcmp(de->d_name, self_file) == 0) {
            continue;
        }
        bool is_system = (strcmp(de->d_name, "system.list") == 0);
        char list_path[OSPKG_MAX_PATH];
        int n = snprintf(list_path, sizeof(list_path), "%s/%s", files_dir, de->d_name);
        if (n < 0 || (size_t)n >= sizeof(list_path)) continue;

        ospkg_file_list_t other;
        if (ospkg_files_list_load(list_path, &other) != 0) {
            rc = OSPKG_ERR_VERIFY;
            break;
        }
        for (size_t i = 0; i < new_files->count && rc == OSPKG_OK; i++) {
            const ospkg_file_entry_t *ne = &new_files->entries[i];
            for (size_t j = 0; j < other.count; j++) {
                const ospkg_file_entry_t *oe = &other.entries[j];
                if (strcmp(ne->path, oe->path) != 0) continue;
                /* System-managed command links may be shadowed by a native
                 * package node; they are restored when it is removed. */
                if (is_system && oe->kind == OSPKG_NODE_SYMLINK) {
                    continue;
                }
                fprintf(stderr, "ospkg: file conflict: %s already owned by %.*s\n",
                        ne->path, (int)(nlen - 5), de->d_name);
                rc = OSPKG_ERR_VERIFY;
                break;
            }
        }
        ospkg_file_list_free(&other);
        if (rc != OSPKG_OK) break;
    }
    closedir(d);
    return rc;
}

int ospkg_check_disk_conflicts(const ospkg_ctx_t *ctx,
                               const ospkg_file_list_t *new_files)
{
    for (size_t i = 0; i < new_files->count; i++) {
        const char *abs_p = new_files->entries[i].path;
        if (!ospkg_validate_abs_path(abs_p)) {
            fprintf(stderr, "ospkg: invalid path: %s\n", abs_p);
            return OSPKG_ERR_VERIFY;
        }
        /* Check every parent directory component for symlinks or non-dir */
        char walk[OSPKG_MAX_PATH];
        snprintf(walk, sizeof(walk), "%s", abs_p);
        for (char *s = walk + 1; *s; s++) {
            if (*s == '/') {
                *s = '\0';
                char full_parent[OSPKG_MAX_PATH];
                if (ospkg_join_root(ctx, walk, full_parent, sizeof(full_parent)) != 0) {
                    return OSPKG_ERR_VERIFY;
                }
                struct stat pst;
                if (lstat(full_parent, &pst) == 0) {
                    if (!S_ISDIR(pst.st_mode)) {
                        fprintf(stderr, "ospkg: parent path conflict: %s\n", walk);
                        return OSPKG_ERR_VERIFY;
                    }
                }
                *s = '/';
            }
        }

        char full[OSPKG_MAX_PATH];
        if (ospkg_join_root(ctx, abs_p, full, sizeof(full)) != 0) {
            return OSPKG_ERR_VERIFY;
        }
        struct stat st;
        if (lstat(full, &st) == 0) {
            if (!S_ISREG(st.st_mode) && !S_ISLNK(st.st_mode)) {
                fprintf(stderr, "ospkg: target path type conflict: %s\n", abs_p);
                return OSPKG_ERR_VERIFY;
            }
        }
    }
    return OSPKG_OK;
}

int ospkg_system_list_resolve_read_path(const ospkg_ctx_t *ctx,
                                        char *out, size_t out_sz)
{
    if (!ctx || !out || out_sz == 0) return -1;
    struct stat st;
    if (ospkg_pkg_path(ctx, "files/system.list", out, out_sz) == 0 &&
        lstat(out, &st) == 0) {
        return 0;
    }
    if (ospkg_pkg_path(ctx, "system.list", out, out_sz) == 0 &&
        lstat(out, &st) == 0) {
        return 0;
    }
    (void)ospkg_pkg_path(ctx, "files/system.list", out, out_sz);
    errno = ENOENT;
    return -1;
}

int ospkg_system_link_lookup(const ospkg_ctx_t *ctx, const char *abs_path,
                             char *out_target, size_t out_sz)
{
    char p[OSPKG_MAX_PATH];
    if (ospkg_system_list_resolve_read_path(ctx, p, sizeof(p)) != 0) return -1;
    ospkg_file_list_t fl;
    if (ospkg_files_list_load(p, &fl) != 0) return -1;
    int rc = -1;
    for (size_t i = 0; i < fl.count; i++) {
        const ospkg_file_entry_t *e = &fl.entries[i];
        if (e->kind == OSPKG_NODE_SYMLINK &&
            strcmp(e->path, abs_path) == 0) {
            if (out_target && out_sz > 0) {
                int n = snprintf(out_target, out_sz, "%s", e->target);
                if (n < 0 || (size_t)n >= out_sz) rc = -1;
                else rc = 0;
            } else {
                rc = 0;
            }
            break;
        }
    }
    ospkg_file_list_free(&fl);
    return rc;
}

static bool db_db_owns_path(const ospkg_ctx_t *ctx, const ospkg_db_t *db,
                            const char *path, const char *skip_owner)
{
    for (size_t i = 0; i < db->count; i++) {
        const char *name = db->entries[i].name;
        if (skip_owner && strcmp(name, skip_owner) == 0) continue;
        char rel[OSPKG_MAX_PATH];
        snprintf(rel, sizeof(rel), "files/%s.list", name);
        char lp[OSPKG_MAX_PATH];
        if (ospkg_pkg_path(ctx, rel, lp, sizeof(lp)) != 0) continue;
        ospkg_file_list_t fl;
        if (ospkg_files_list_load(lp, &fl) != 0) continue;
        bool hit = (ospkg_file_list_find_const(&fl, path) != NULL);
        ospkg_file_list_free(&fl);
        if (hit) return true;
    }
    return false;
}

int ospkg_restore_system_links(const ospkg_ctx_t *ctx, const ospkg_db_t *db,
                               const char *skip_owner)
{
    char p[OSPKG_MAX_PATH];
    if (ospkg_system_list_resolve_read_path(ctx, p, sizeof(p)) != 0) {
        if (errno == ENOENT) return OSPKG_OK;
        return OSPKG_ERR_IO;
    }
    ospkg_file_list_t sys;
    if (ospkg_files_list_load(p, &sys) != 0) {
        return OSPKG_ERR_VERIFY;
    }
    int rc = OSPKG_OK;
    for (size_t i = 0; i < sys.count; i++) {
        const ospkg_file_entry_t *e = &sys.entries[i];
        if (e->kind != OSPKG_NODE_SYMLINK) continue;
        if (db && db_db_owns_path(ctx, db, e->path, skip_owner)) {
            continue;
        }
        char full[OSPKG_MAX_PATH];
        if (ospkg_join_root(ctx, e->path, full, sizeof(full)) != 0) {
            rc = OSPKG_ERR_IO;
            break;
        }
        struct stat st;
        if (lstat(full, &st) == 0) {
            if (S_ISLNK(st.st_mode)) {
                char cur[OSPKG_MAX_SYMLINK_TARGET];
                ssize_t rl = readlink(full, cur, sizeof(cur) - 1);
                if (rl >= 0) {
                    cur[rl] = '\0';
                    if (strcmp(cur, e->target) == 0) continue;
                }
            } else {
                /* Do not overwrite an unmanaged file. */
                rc = OSPKG_ERR_VERIFY;
                break;
            }
        }
        char parent[OSPKG_MAX_PATH];
        snprintf(parent, sizeof(parent), "%s", full);
        char *sl = strrchr(parent, '/');
        if (sl && sl != parent) {
            *sl = '\0';
            if (ospkg_mkdir_p(parent, 0755) != 0) {
                rc = OSPKG_ERR_IO;
                break;
            }
        }
        if (ospkg_write_symlink_atomic(full, e->target) != 0) {
            rc = OSPKG_ERR_IO;
            break;
        }
    }
    ospkg_file_list_free(&sys);
    return rc;
}

/* ---- Unified system state sync (/etc/inittab + applet symlinks + files/system.list) ---- */

typedef struct {
    char id[64];
    char line[OSPKG_MAX_PATH + 128];
} sync_inittab_row_t;

typedef struct {
    char path[OSPKG_MAX_PATH];
    char target[OSPKG_MAX_SYMLINK_TARGET];
} sync_symlink_row_t;

typedef struct {
    char **items;
    size_t count;
    size_t cap;
} sync_str_list_t;

static void sync_str_list_free(sync_str_list_t *sl)
{
    if (!sl) return;
    for (size_t i = 0; i < sl->count; i++) free(sl->items[i]);
    free(sl->items);
    sl->items = NULL;
    sl->count = 0;
    sl->cap = 0;
}

static bool sync_str_list_has(const sync_str_list_t *sl, const char *s)
{
    for (size_t i = 0; i < sl->count; i++) {
        if (strcmp(sl->items[i], s) == 0) return true;
    }
    return false;
}

static int sync_str_list_add_unique(sync_str_list_t *sl, const char *s)
{
    if (sync_str_list_has(sl, s)) return 0;
    if (sl->count == sl->cap) {
        size_t ncap = sl->cap ? sl->cap * 2 : 32;
        char **ni = (char **)realloc(sl->items, ncap * sizeof(char *));
        if (!ni) return -1;
        sl->items = ni;
        sl->cap = ncap;
    }
    size_t len = strlen(s);
    char *cp = (char *)malloc(len + 1);
    if (!cp) return -1;
    memcpy(cp, s, len + 1);
    sl->items[sl->count++] = cp;
    return 0;
}

static int sync_load_managed_applets(const ospkg_ctx_t *ctx, sync_str_list_t *out,
                                     bool *out_existed)
{
    *out_existed = false;
    char p[OSPKG_MAX_PATH];
    if (ospkg_pkg_path(ctx, "meta/.managed_applets", p, sizeof(p)) != 0) return 0;
    struct stat st;
    if (lstat(p, &st) != 0) return 0;
    *out_existed = true;
    char *buf = NULL;
    size_t len = 0;
    if (ospkg_read_file_all(p, OSPKG_INDEX_MAX_BYTES, &buf, &len) != 0) return 0;
    size_t pos = 0;
    while (pos < len) {
        const char *nl = (const char *)memchr(buf + pos, '\n', len - pos);
        size_t l = nl ? (size_t)(nl - (buf + pos)) : (len - pos);
        while (l > 0 && (buf[pos + l - 1] == '\r' || buf[pos + l - 1] == ' ' ||
                         buf[pos + l - 1] == '\t')) {
            l--;
        }
        if (l > 0 && l < OSPKG_MAX_PATH) {
            char line[OSPKG_MAX_PATH];
            memcpy(line, buf + pos, l);
            line[l] = '\0';
            if (ospkg_validate_abs_path(line)) {
                (void)sync_str_list_add_unique(out, line);
            }
        }
        pos += (nl ? (size_t)(nl - (buf + pos)) + 1 : len - pos);
    }
    free(buf);
    return 0;
}

static int sync_save_managed_applets(const ospkg_ctx_t *ctx, const sync_str_list_t *sl,
                                     bool old_existed)
{
    char p[OSPKG_MAX_PATH];
    if (ospkg_pkg_path(ctx, "meta/.managed_applets", p, sizeof(p)) != 0) {
        return -1;
    }
    if (sl->count == 0) {
        if (old_existed) (void)unlink(p);
        return 0;
    }
    char mdir[OSPKG_MAX_PATH];
    if (ospkg_pkg_path(ctx, "meta", mdir, sizeof(mdir)) != 0 ||
        ospkg_mkdir_p(mdir, 0755) != 0) {
        return -1;
    }
    size_t total = 0;
    for (size_t i = 0; i < sl->count; i++) total += strlen(sl->items[i]) + 1;
    char *buf = (char *)malloc(total + 1);
    if (!buf) return -1;
    size_t off = 0;
    for (size_t i = 0; i < sl->count; i++) {
        size_t l = strlen(sl->items[i]);
        memcpy(buf + off, sl->items[i], l);
        off += l;
        buf[off++] = '\n';
    }
    buf[off] = '\0';
    int rc = ospkg_write_file_atomic(p, buf, off, 0644);
    free(buf);
    return rc;
}

static bool sync_valid_applet_name(const char *s)
{
    if (!s || !s[0]) return false;
    if (strcmp(s, ".") == 0 || strcmp(s, "..") == 0) return false;
    for (size_t i = 0; s[i]; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '/' || c <= 0x20 || c == 0x7f || c == '\\') return false;
    }
    return true;
}

static int sync_push_inittab_row(sync_inittab_row_t **rows, size_t *count, size_t *cap,
                                 const char *id, const char *full_line)
{
    for (size_t i = 0; i < *count; i++) {
        if (strcmp((*rows)[i].id, id) == 0) return 0; /* deduplicate by id */
    }
    if (*count == *cap) {
        size_t ncap = *cap ? (*cap * 2) : 16;
        sync_inittab_row_t *nr = (sync_inittab_row_t *)realloc(*rows, ncap * sizeof(*nr));
        if (!nr) return -1;
        *rows = nr;
        *cap = ncap;
    }
    snprintf((*rows)[*count].id, sizeof((*rows)[*count].id), "%s", id);
    snprintf((*rows)[*count].line, sizeof((*rows)[*count].line), "%s", full_line);
    (*count)++;
    return 0;
}

static int sync_push_symlink_row(sync_symlink_row_t **rows, size_t *count, size_t *cap,
                                 const char *path, const char *target)
{
    for (size_t i = 0; i < *count; i++) {
        if (strcmp((*rows)[i].path, path) == 0) return 0;
    }
    if (*count == *cap) {
        size_t ncap = *cap ? (*cap * 2) : 64;
        sync_symlink_row_t *nr = (sync_symlink_row_t *)realloc(*rows, ncap * sizeof(*nr));
        if (!nr) return -1;
        *rows = nr;
        *cap = ncap;
    }
    snprintf((*rows)[*count].path, sizeof((*rows)[*count].path), "%s", path);
    snprintf((*rows)[*count].target, sizeof((*rows)[*count].target), "%s", target);
    (*count)++;
    return 0;
}

static bool sync_target_binary_exists(const ospkg_ctx_t *ctx, const char *cmd)
{
    if (!cmd) return false;
    while (*cmd == ' ' || *cmd == '\t') cmd++;
    if (*cmd != '/') return false;
    char bin[OSPKG_MAX_PATH];
    size_t n = 0;
    while (cmd[n] && cmd[n] != ' ' && cmd[n] != '\t' && n + 1 < sizeof(bin)) {
        bin[n] = cmd[n];
        n++;
    }
    bin[n] = '\0';
    char full[OSPKG_MAX_PATH];
    if (ospkg_join_root(ctx, bin, full, sizeof(full)) != 0) return false;
    struct stat st;
    return lstat(full, &st) == 0;
}

int ospkg_sync_system_state(const ospkg_ctx_t *ctx, const ospkg_db_t *db)
{
    if (!ctx || !db) return OSPKG_ERR_IO;

    ospkg_file_list_t old_sys;
    memset(&old_sys, 0, sizeof(old_sys));
    bool old_sys_existed = false;
    bool old_sys_had_inittab = false;
    char old_sys_path[OSPKG_MAX_PATH];
    if (ospkg_system_list_resolve_read_path(ctx, old_sys_path, sizeof(old_sys_path)) == 0) {
        old_sys_existed = true;
        if (ospkg_files_list_load(old_sys_path, &old_sys) != 0) {
            return OSPKG_ERR_VERIFY;
        }
        if (ospkg_file_list_find_const(&old_sys, "/etc/inittab") != NULL) {
            old_sys_had_inittab = true;
        }
    }

    sync_str_list_t old_managed = {0};
    sync_str_list_t new_managed = {0};
    bool old_managed_existed = false;
    (void)sync_load_managed_applets(ctx, &old_managed, &old_managed_existed);

    sync_inittab_row_t *inittab_rows = NULL;
    size_t inittab_count = 0, inittab_cap = 0;
    sync_symlink_row_t *sym_rows = NULL;
    size_t sym_count = 0, sym_cap = 0;

    int rc = OSPKG_OK;

    /* 1. Scan meta/<pkg>.startup and meta/<pkg>.applets for all installed packages */
    for (size_t i = 0; i < db->count; i++) {
        const char *pkg = db->entries[i].name;
        char rel[OSPKG_MAX_PATH], mp[OSPKG_MAX_PATH];

        /* 1a. meta/<pkg>.startup */
        snprintf(rel, sizeof(rel), "meta/%s.startup", pkg);
        if (ospkg_pkg_path(ctx, rel, mp, sizeof(mp)) == 0) {
            struct stat st;
            if (lstat(mp, &st) == 0 && S_ISREG(st.st_mode)) {
                char *buf = NULL;
                size_t len = 0;
                if (ospkg_read_file_all(mp, OSPKG_INDEX_MAX_BYTES, &buf, &len) == 0) {
                    size_t pos = 0;
                    while (pos < len) {
                        const char *nl = (const char *)memchr(buf + pos, '\n', len - pos);
                        size_t l = nl ? (size_t)(nl - (buf + pos)) : (len - pos);
                        while (l > 0 && (buf[pos + l - 1] == '\r' ||
                                         buf[pos + l - 1] == ' ' ||
                                         buf[pos + l - 1] == '\t')) {
                            l--;
                        }
                        if (l > 0 && l < OSPKG_MAX_PATH + 120) {
                            char line[OSPKG_MAX_PATH + 128];
                            memcpy(line, buf + pos, l);
                            line[l] = '\0';
                            /* Split on first two ':' only so command may contain ':' */
                            char *c1 = strchr(line, ':');
                            char *c2 = c1 ? strchr(c1 + 1, ':') : NULL;
                            if (c1 && c2 && c1 > line && c2 > c1 + 1 && c2[1] != '\0') {
                                char id[64];
                                size_t idl = (size_t)(c1 - line);
                                if (idl < sizeof(id)) {
                                    memcpy(id, line, idl);
                                    id[idl] = '\0';
                                    if (sync_target_binary_exists(ctx, c2 + 1)) {
                                        if (sync_push_inittab_row(&inittab_rows, &inittab_count,
                                                                  &inittab_cap, id, line) != 0) {
                                            free(buf);
                                            rc = OSPKG_ERR_IO;
                                            goto done;
                                        }
                                    }
                                }
                            }
                        }
                        pos += (nl ? (size_t)(nl - (buf + pos)) + 1 : len - pos);
                    }
                    free(buf);
                }
            }
        }

        /* 1b. meta/<pkg>.applets */
        snprintf(rel, sizeof(rel), "meta/%s.applets", pkg);
        if (ospkg_pkg_path(ctx, rel, mp, sizeof(mp)) == 0) {
            struct stat st;
            if (lstat(mp, &st) == 0 && S_ISREG(st.st_mode)) {
                char *buf = NULL;
                size_t len = 0;
                if (ospkg_read_file_all(mp, OSPKG_INDEX_MAX_BYTES, &buf, &len) == 0) {
                    char provider[OSPKG_MAX_SYMLINK_TARGET];
                    provider[0] = '\0';
                    size_t pos = 0;
                    while (pos < len) {
                        const char *nl = (const char *)memchr(buf + pos, '\n', len - pos);
                        size_t l = nl ? (size_t)(nl - (buf + pos)) : (len - pos);
                        while (l > 0 && (buf[pos + l - 1] == '\r' ||
                                         buf[pos + l - 1] == ' ' ||
                                         buf[pos + l - 1] == '\t')) {
                            l--;
                        }
                        if (l > 0 && l < OSPKG_MAX_PATH) {
                            char line[OSPKG_MAX_PATH];
                            memcpy(line, buf + pos, l);
                            line[l] = '\0';
                            if (strncmp(line, "provider=", 9) == 0) {
                                const char *pv = line + 9;
                                if (db_valid_v2_symlink_target(pv)) {
                                    snprintf(provider, sizeof(provider), "%s", pv);
                                }
                            } else if (provider[0] && sync_valid_applet_name(line)) {
                                char link_path[OSPKG_MAX_PATH];
                                int n = snprintf(link_path, sizeof(link_path), "/bin/%s", line);
                                if (n > 0 && (size_t)n < sizeof(link_path)) {
                                    if (sync_str_list_add_unique(&new_managed, link_path) != 0 ||
                                        sync_push_symlink_row(&sym_rows, &sym_count, &sym_cap,
                                                              link_path, provider) != 0) {
                                        free(buf);
                                        rc = OSPKG_ERR_IO;
                                        goto done;
                                    }
                                }
                            }
                        }
                        pos += (nl ? (size_t)(nl - (buf + pos)) + 1 : len - pos);
                    }
                    free(buf);
                }
            }
        }
    }

    /* Preserve legacy/manual symlinks from old_sys not managed by meta applets */
    for (size_t i = 0; i < old_sys.count; i++) {
        const ospkg_file_entry_t *e = &old_sys.entries[i];
        if (e->kind != OSPKG_NODE_SYMLINK) continue;
        if (sync_str_list_has(&old_managed, e->path)) continue;
        if (sync_push_symlink_row(&sym_rows, &sym_count, &sym_cap,
                                  e->path, e->target) != 0) {
            rc = OSPKG_ERR_IO;
            goto done;
        }
    }

    /* Sort inittab rows lexicographically by id */
    for (size_t i = 1; i < inittab_count; i++) {
        sync_inittab_row_t cur = inittab_rows[i];
        size_t j = i;
        while (j > 0 && strcmp(inittab_rows[j - 1].id, cur.id) > 0) {
            inittab_rows[j] = inittab_rows[j - 1];
            j--;
        }
        inittab_rows[j] = cur;
    }

    /* Fallback tty1 entry if init is installed, no tty1 exists, and /bin/busybox exists */
    bool has_init = (ospkg_db_find_const(db, "init") != NULL);
    bool has_tty1 = false;
    for (size_t i = 0; i < inittab_count; i++) {
        if (strcmp(inittab_rows[i].id, "tty1") == 0) {
            has_tty1 = true;
            break;
        }
    }
    if (has_init && !has_tty1 && sync_target_binary_exists(ctx, "/bin/busybox")) {
        if (sync_push_inittab_row(&inittab_rows, &inittab_count, &inittab_cap,
                                  "tty1", "tty1:respawn:/bin/busybox ash") != 0) {
            rc = OSPKG_ERR_IO;
            goto done;
        }
    }

    ospkg_file_list_t new_sys;
    memset(&new_sys, 0, sizeof(new_sys));
    new_sys.format = 2;
    snprintf(new_sys.owner, sizeof(new_sys.owner), "system");

    /* 2. Atomically write <root>/etc/inittab and record it in new_sys.
     * Preserve pre-existing composed /etc/inittab when no meta startup files exist. */
    bool preserve_old_inittab = (inittab_count == 0 && old_sys_had_inittab);
    if (preserve_old_inittab) {
        const ospkg_file_entry_t *old_ie = ospkg_file_list_find_const(&old_sys, "/etc/inittab");
        if (old_ie && ospkg_file_list_push_node(&new_sys, old_ie) != 0) {
            ospkg_file_list_free(&new_sys);
            rc = OSPKG_ERR_IO;
            goto done;
        }
    }
    bool want_inittab = !preserve_old_inittab && (inittab_count > 0 || has_init);
    if (want_inittab) {
        const char *hdr =
            "# OS01 /etc/inittab\n"
            "# Format: id:action:process\n"
            "# Actions: sysinit, wait, once, respawn, askfirst\n"
            "# Managed by ospkg sync-system\n\n";
        size_t total = strlen(hdr);
        for (size_t i = 0; i < inittab_count; i++) {
            total += strlen(inittab_rows[i].line) + 1;
        }
        char *ibuf = (char *)malloc(total + 1);
        if (!ibuf) {
            ospkg_file_list_free(&new_sys);
            rc = OSPKG_ERR_IO;
            goto done;
        }
        size_t off = strlen(hdr);
        memcpy(ibuf, hdr, off);
        for (size_t i = 0; i < inittab_count; i++) {
            size_t l = strlen(inittab_rows[i].line);
            memcpy(ibuf + off, inittab_rows[i].line, l);
            off += l;
            ibuf[off++] = '\n';
        }
        ibuf[off] = '\0';

        char etc_dir[OSPKG_MAX_PATH], inittab_full[OSPKG_MAX_PATH];
        if (ospkg_join_root(ctx, "/etc", etc_dir, sizeof(etc_dir)) != 0 ||
            ospkg_join_root(ctx, "/etc/inittab", inittab_full, sizeof(inittab_full)) != 0 ||
            ospkg_mkdir_p(etc_dir, 0755) != 0 ||
            ospkg_write_file_atomic(inittab_full, ibuf, off, 0644) != 0) {
            free(ibuf);
            ospkg_file_list_free(&new_sys);
            rc = OSPKG_ERR_IO;
            goto done;
        }

        char isha[OSPKG_MAX_SHA256];
        if (ospkg_sha256_buf(ibuf, off, isha) != 0) {
            free(ibuf);
            ospkg_file_list_free(&new_sys);
            rc = OSPKG_ERR_IO;
            goto done;
        }
        free(ibuf);

        ospkg_file_entry_t ie;
        memset(&ie, 0, sizeof(ie));
        ie.kind = OSPKG_NODE_FILE;
        snprintf(ie.partition, sizeof(ie.partition), "root");
        snprintf(ie.path, sizeof(ie.path), "/etc/inittab");
        snprintf(ie.owner, sizeof(ie.owner), "system");
        ie.mode = 0644;
        snprintf(ie.sha256, sizeof(ie.sha256), "%s", isha);
        ie.size = (uint64_t)off;
        snprintf(ie.config_baseline, sizeof(ie.config_baseline), "%s", isha);
        snprintf(ie.disposition, sizeof(ie.disposition), "config");
        if (ospkg_file_list_push_node(&new_sys, &ie) != 0) {
            ospkg_file_list_free(&new_sys);
            rc = OSPKG_ERR_IO;
            goto done;
        }
    }

    /* 3. Remove stale managed applet symlinks that are no longer active */
    for (size_t i = 0; i < old_managed.count; i++) {
        const char *p = old_managed.items[i];
        if (sync_str_list_has(&new_managed, p)) continue;
        if (db_db_owns_path(ctx, db, p, NULL)) continue;
        char full[OSPKG_MAX_PATH];
        if (ospkg_join_root(ctx, p, full, sizeof(full)) == 0) {
            struct stat st;
            if (lstat(full, &st) == 0 && S_ISLNK(st.st_mode)) {
                (void)unlink(full);
            }
        }
    }

    /* 4. Create/update active non-shadowed symlinks and record all system symlinks in new_sys */
    for (size_t i = 0; i < sym_count; i++) {
        ospkg_file_entry_t se;
        memset(&se, 0, sizeof(se));
        se.kind = OSPKG_NODE_SYMLINK;
        snprintf(se.partition, sizeof(se.partition), "root");
        snprintf(se.path, sizeof(se.path), "%s", sym_rows[i].path);
        snprintf(se.owner, sizeof(se.owner), "system");
        snprintf(se.target, sizeof(se.target), "%s", sym_rows[i].target);
        snprintf(se.config_baseline, sizeof(se.config_baseline), "-");
        snprintf(se.disposition, sizeof(se.disposition), "managed");
        if (ospkg_file_list_push_node(&new_sys, &se) != 0) {
            ospkg_file_list_free(&new_sys);
            rc = OSPKG_ERR_IO;
            goto done;
        }

        if (db_db_owns_path(ctx, db, sym_rows[i].path, NULL)) {
            continue;
        }
        char full[OSPKG_MAX_PATH];
        if (ospkg_join_root(ctx, sym_rows[i].path, full, sizeof(full)) != 0) {
            ospkg_file_list_free(&new_sys);
            rc = OSPKG_ERR_IO;
            goto done;
        }
        struct stat st;
        if (lstat(full, &st) == 0) {
            if (S_ISLNK(st.st_mode)) {
                char cur[OSPKG_MAX_SYMLINK_TARGET];
                ssize_t rl = readlink(full, cur, sizeof(cur) - 1);
                if (rl >= 0) {
                    cur[rl] = '\0';
                    if (strcmp(cur, sym_rows[i].target) == 0) continue;
                }
            } else {
                ospkg_file_list_free(&new_sys);
                rc = OSPKG_ERR_VERIFY;
                goto done;
            }
        }
        char parent[OSPKG_MAX_PATH];
        snprintf(parent, sizeof(parent), "%s", full);
        char *sl = strrchr(parent, '/');
        if (sl && sl != parent) {
            *sl = '\0';
            if (ospkg_mkdir_p(parent, 0755) != 0) {
                ospkg_file_list_free(&new_sys);
                rc = OSPKG_ERR_IO;
                goto done;
            }
        }
        if (ospkg_write_symlink_atomic(full, sym_rows[i].target) != 0) {
            ospkg_file_list_free(&new_sys);
            rc = OSPKG_ERR_IO;
            goto done;
        }
    }

    /* 5. Single atomic write of canonical <root>/var/lib/pkg/files/system.list */
    if (new_sys.count > 0 || old_sys_existed) {
        char fdir[OSPKG_MAX_PATH], sys_out[OSPKG_MAX_PATH];
        if (ospkg_pkg_path(ctx, "files", fdir, sizeof(fdir)) != 0 ||
            ospkg_pkg_path(ctx, "files/system.list", sys_out, sizeof(sys_out)) != 0 ||
            ospkg_mkdir_p(fdir, 0755) != 0 ||
            ospkg_files_list_save(sys_out, &new_sys) != 0) {
            ospkg_file_list_free(&new_sys);
            rc = OSPKG_ERR_IO;
            goto done;
        }
    }
    if (sync_save_managed_applets(ctx, &new_managed, old_managed_existed) != 0) {
        ospkg_file_list_free(&new_sys);
        rc = OSPKG_ERR_IO;
        goto done;
    }

    ospkg_file_list_free(&new_sys);

done:
    free(inittab_rows);
    free(sym_rows);
    sync_str_list_free(&old_managed);
    sync_str_list_free(&new_managed);
    ospkg_file_list_free(&old_sys);
    return rc;
}

int ospkg_owner_query(const ospkg_ctx_t *ctx, const char *abs_path)
{
    if (!ospkg_validate_abs_path(abs_path)) {
        fprintf(stderr, "ospkg: invalid path '%s'\n", abs_path);
        return OSPKG_ERR_VERIFY;
    }
    char files_dir[OSPKG_MAX_PATH];
    if (ospkg_pkg_path(ctx, "files", files_dir, sizeof(files_dir)) != 0) {
        return OSPKG_ERR_IO;
    }
    DIR *d = opendir(files_dir);
    if (!d) {
        if (errno == ENOENT) return OSPKG_OK;
        return OSPKG_ERR_IO;
    }
    char **names = (char **)calloc(OSPKG_INDEX_MAX_RECORDS, sizeof(char *));
    if (!names) {
        closedir(d);
        return OSPKG_ERR_IO;
    }
    size_t count = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        size_t nlen = strlen(de->d_name);
        if (nlen <= 5 || strcmp(de->d_name + nlen - 5, ".list") != 0) continue;
        if (count >= OSPKG_INDEX_MAX_RECORDS) break;
        names[count] = (char *)malloc(nlen + 1);
        if (!names[count]) {
            closedir(d);
            for (size_t i = 0; i < count; i++) free(names[i]);
            free(names);
            return OSPKG_ERR_IO;
        }
        memcpy(names[count], de->d_name, nlen + 1);
        count++;
    }
    closedir(d);
    for (size_t i = 1; i < count; i++) {
        char *cur = names[i];
        size_t j = i;
        while (j > 0 && strcmp(names[j - 1], cur) > 0) {
            names[j] = names[j - 1];
            j--;
        }
        names[j] = cur;
    }
    int rc = OSPKG_OK;
    for (size_t i = 0; i < count; i++) {
        char lp[OSPKG_MAX_PATH];
        int n = snprintf(lp, sizeof(lp), "%s/%s", files_dir, names[i]);
        if (n < 0 || (size_t)n >= sizeof(lp)) continue;
        ospkg_file_list_t fl;
        if (ospkg_files_list_load(lp, &fl) != 0) {
            rc = OSPKG_ERR_VERIFY;
            break;
        }
        const ospkg_file_entry_t *e = ospkg_file_list_find_const(&fl, abs_path);
        if (e) {
            char fallback_owner[OSPKG_MAX_NAME];
            size_t nlen2 = strlen(names[i]);
            snprintf(fallback_owner, sizeof(fallback_owner), "%.*s",
                     (int)(nlen2 > 5 ? nlen2 - 5 : nlen2), names[i]);
            const char *owner = e->owner[0] ? e->owner :
                                (fl.owner[0] ? fl.owner : fallback_owner);
            const char *kind = (e->kind == OSPKG_NODE_SYMLINK) ? "symlink" : "file";
            const char *val = (e->kind == OSPKG_NODE_SYMLINK) ? e->target : e->sha256;
            printf("%s\t%s\t%s\t%s\t%s\n", e->path, owner, kind,
                   e->disposition[0] ? e->disposition : "managed", val);
        }
        ospkg_file_list_free(&fl);
    }
    for (size_t i = 0; i < count; i++) free(names[i]);
    free(names);
    return rc;
}

int ospkg_files_query(const ospkg_ctx_t *ctx, const char *name)
{
    if (!ospkg_validate_name(name)) {
        fprintf(stderr, "ospkg: invalid package name '%s'\n", name);
        return OSPKG_ERR_VERIFY;
    }
    char rel[OSPKG_MAX_PATH];
    snprintf(rel, sizeof(rel), "files/%s.list", name);
    char p[OSPKG_MAX_PATH];
    if (ospkg_pkg_path(ctx, rel, p, sizeof(p)) != 0) return OSPKG_ERR_IO;
    struct stat st;
    if (lstat(p, &st) != 0) {
        fprintf(stderr, "ospkg: package '%s' has no file list\n", name);
        return OSPKG_ERR_IO;
    }
    ospkg_file_list_t fl;
    if (ospkg_files_list_load(p, &fl) != 0) {
        fprintf(stderr, "ospkg: invalid file list for '%s'\n", name);
        return OSPKG_ERR_VERIFY;
    }
    size_t *order = db_sorted_entry_indices(&fl);
    if (fl.count > 0 && !order) {
        ospkg_file_list_free(&fl);
        return OSPKG_ERR_IO;
    }
    int rc = OSPKG_OK;
    for (size_t oi = 0; oi < fl.count; oi++) {
        size_t i = order ? order[oi] : oi;
        char row[OSPKG_MAX_PATH + 256];
        if (db_format_file_row(&fl, &fl.entries[i], row, sizeof(row)) != 0) {
            rc = OSPKG_ERR_VERIFY;
            break;
        }
        printf("%s\n", row);
    }
    free(order);
    ospkg_file_list_free(&fl);
    return rc;
}

static bool db_verify_node(const ospkg_ctx_t *ctx, const char *pkg,
                           const ospkg_file_entry_t *e, bool skip_symlink)
{
    char full[OSPKG_MAX_PATH];
    if (ospkg_join_root(ctx, e->path, full, sizeof(full)) != 0) return false;
    struct stat st;
    if (lstat(full, &st) != 0) {
        printf("missing\t%s\t%s\n", pkg, e->path);
        return false;
    }
    if (e->kind == OSPKG_NODE_SYMLINK) {
        if (skip_symlink) return true;
        if (!S_ISLNK(st.st_mode)) {
            printf("type-mismatch\t%s\t%s\n", pkg, e->path);
            return false;
        }
        char cur[OSPKG_MAX_SYMLINK_TARGET];
        ssize_t rl = readlink(full, cur, sizeof(cur) - 1);
        if (rl < 0) {
            printf("unreadable\t%s\t%s\n", pkg, e->path);
            return false;
        }
        cur[rl] = '\0';
        if (strcmp(cur, e->target) != 0) {
            printf("modified\t%s\t%s\n", pkg, e->path);
            return false;
        }
        return true;
    }
    if (!S_ISREG(st.st_mode)) {
        printf("type-mismatch\t%s\t%s\n", pkg, e->path);
        return false;
    }
    if ((st.st_mode & 07777u) != (e->mode & 07777u)) {
        printf("mode-mismatch\t%s\t%s\n", pkg, e->path);
        return false;
    }
    char sha[OSPKG_MAX_SHA256];
    if (ospkg_sha256_file(full, sha) != 0) {
        printf("unreadable\t%s\t%s\n", pkg, e->path);
        return false;
    }
    if (strcmp(sha, e->sha256) != 0) {
        if (strcmp(e->disposition, "config") == 0) {
            printf("modified-config\t%s\t%s\n", pkg, e->path);
        } else {
            printf("modified\t%s\t%s\n", pkg, e->path);
        }
        return false;
    }
    return true;
}

int ospkg_verify_installed(const ospkg_ctx_t *ctx)
{
    ospkg_db_t db;
    if (ospkg_db_load(ctx, &db) != 0) {
        fprintf(stderr, "ospkg: failed to read installed.db\n");
        return OSPKG_ERR_IO;
    }
    bool bad = false;

    for (size_t i = 0; i < db.count; i++) {
        const char *name = db.entries[i].name;
        char rel[OSPKG_MAX_PATH];
        snprintf(rel, sizeof(rel), "files/%s.list", name);
        char lp[OSPKG_MAX_PATH];
        if (ospkg_pkg_path(ctx, rel, lp, sizeof(lp)) != 0) {
            bad = true;
            continue;
        }
        struct stat lst;
        if (lstat(lp, &lst) != 0) {
            printf("missing-list\t%s\n", name);
            bad = true;
            continue;
        }
        ospkg_file_list_t fl;
        if (ospkg_files_list_load(lp, &fl) != 0) {
            printf("invalid-list\t%s\n", name);
            bad = true;
            continue;
        }
        if (db.format == 2 &&
            (fl.format != 2 || strcmp(fl.owner, name) != 0)) {
            printf("untrusted-list\t%s\n", name);
            bad = true;
            ospkg_file_list_free(&fl);
            continue;
        }
        for (size_t j = 0; j < fl.count; j++) {
            if (!db_verify_node(ctx, name, &fl.entries[j], false)) bad = true;
        }
        ospkg_file_list_free(&fl);
    }

    /* Verify system.list records; shadowed system links are exempt. */
    char sysp[OSPKG_MAX_PATH];
    if (ospkg_system_list_resolve_read_path(ctx, sysp, sizeof(sysp)) == 0) {
        {
            ospkg_file_list_t sys;
            if (ospkg_files_list_load(sysp, &sys) != 0) {
                printf("invalid-list\tsystem\n");
                bad = true;
            } else if (db.format == 2 &&
                       (sys.format != 2 || strcmp(sys.owner, "system") != 0)) {
                printf("untrusted-list\tsystem\n");
                bad = true;
                ospkg_file_list_free(&sys);
            } else {
                for (size_t j = 0; j < sys.count; j++) {
                    const ospkg_file_entry_t *e = &sys.entries[j];
                    bool shadowed = false;
                    if (e->kind == OSPKG_NODE_SYMLINK) {
                        shadowed = db_db_owns_path(ctx, &db, e->path, NULL);
                    }
                    if (!db_verify_node(ctx, "system", e, shadowed)) bad = true;
                }
                ospkg_file_list_free(&sys);
            }
        }
    }

    ospkg_db_free(&db);
    return bad ? OSPKG_ERR_VERIFY : OSPKG_OK;
}

int ospkg_reboot_pending_read(const ospkg_ctx_t *ctx, char *out_bid, size_t out_sz)
{
    char p[OSPKG_MAX_PATH];
    if (ospkg_pkg_path(ctx, "state/reboot_pending", p, sizeof(p)) != 0) {
        return -1;
    }
    char *buf = NULL;
    size_t len = 0;
    if (ospkg_read_file_all(p, 128, &buf, &len) != 0) {
        return -1;
    }
    while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r')) {
        buf[--len] = '\0';
    }
    int n = snprintf(out_bid, out_sz, "%s", buf);
    free(buf);
    return (n > 0 && (size_t)n < out_sz) ? 0 : -1;
}

int ospkg_reboot_pending_write(const ospkg_ctx_t *ctx)
{
    char sdir[OSPKG_MAX_PATH];
    if (ospkg_pkg_path(ctx, "state", sdir, sizeof(sdir)) != 0 ||
        ospkg_mkdir_p(sdir, 0755) != 0) {
        return -1;
    }
    char p[OSPKG_MAX_PATH];
    if (ospkg_pkg_path(ctx, "state/reboot_pending", p, sizeof(p)) != 0) {
        return -1;
    }
    char line[96];
    int n = snprintf(line, sizeof(line), "%s\n", ctx->boot_id);
    if (n <= 0 || (size_t)n >= sizeof(line)) return -1;
    return ospkg_write_file_atomic(p, line, (size_t)n, 0644);
}

int ospkg_reboot_pending_clear(const ospkg_ctx_t *ctx)
{
    char p[OSPKG_MAX_PATH];
    if (ospkg_pkg_path(ctx, "state/reboot_pending", p, sizeof(p)) != 0) {
        return -1;
    }
    if (unlink(p) != 0 && errno != ENOENT) {
        return -1;
    }
    (void)ospkg_fsync_dir_of(p);
    return 0;
}

void ospkg_reboot_pending_reconcile(const ospkg_ctx_t *ctx)
{
    char stored[64];
    if (ospkg_reboot_pending_read(ctx, stored, sizeof(stored)) == 0) {
        if (strcmp(stored, ctx->boot_id) != 0) {
            (void)ospkg_reboot_pending_clear(ctx);
        }
    }
}

static bool lock_file_is_stale(const ospkg_ctx_t *ctx, const char *lock_path)
{
    char *buf = NULL;
    size_t len = 0;
    if (ospkg_read_file_all(lock_path, 256, &buf, &len) != 0) {
        return false;
    }
    long pid_val = -1;
    char bid[64] = {0};

    char *p = buf;
    while (*p) {
        char *nl = strchr(p, '\n');
        if (nl) *nl = '\0';
        if (strncmp(p, "pid=", 4) == 0) {
            pid_val = strtol(p + 4, NULL, 10);
        } else if (strncmp(p, "boot_id=", 8) == 0) {
            snprintf(bid, sizeof(bid), "%s", p + 8);
        }
        if (!nl) break;
        p = nl + 1;
    }
    free(buf);

    if (bid[0] && strcmp(bid, ctx->boot_id) != 0) {
        return true; /* lock from a previous boot */
    }
    if (pid_val > 0) {
        if (kill((pid_t)pid_val, 0) == -1 && errno == ESRCH) {
            return true; /* holder process no longer exists */
        }
    }
    return false;
}

static int acquire_link_lock(const ospkg_ctx_t *ctx, ospkg_lock_t *lk)
{
    pid_t me = getpid();
    char tmp[OSPKG_MAX_PATH];
    int n = snprintf(tmp, sizeof(tmp), "%s.%ld.tmp", lk->lock_path, (long)me);
    if (n < 0 || (size_t)n >= sizeof(tmp)) {
        return OSPKG_ERR_IO;
    }

    char body[128];
    int blen = snprintf(body, sizeof(body), "pid=%ld\nboot_id=%s\n",
                        (long)me, ctx->boot_id);
    if (blen <= 0 || (size_t)blen >= sizeof(body)) {
        return OSPKG_ERR_IO;
    }

    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        return OSPKG_ERR_IO;
    }
    ssize_t w = write(fd, body, (size_t)blen);
    int fs = fsync(fd);
    close(fd);
    if (w != blen || fs != 0) {
        unlink(tmp);
        return OSPKG_ERR_IO;
    }

    for (int attempt = 0; attempt < 2; attempt++) {
        errno = 0;
        if (link(tmp, lk->lock_path) == 0) {
            unlink(tmp);
            lk->using_flock = false;
            lk->using_dir_lock = false;
            lk->fd = -1;
            return OSPKG_OK;
        }
        struct stat lst;
        if (errno != EEXIST || stat(lk->lock_path, &lst) != 0) {
            /* OS01 libc link() is a stub; fall back to atomic mkdir() lock */
            unlink(tmp);
            char owner_path[OSPKG_MAX_PATH];
            if (snprintf(owner_path, sizeof(owner_path), "%s/owner", lk->lock_path) >= (int)sizeof(owner_path)) {
                return OSPKG_ERR_IO;
            }
            for (int da = 0; da < 2; da++) {
                if (mkdir(lk->lock_path, 0755) == 0) {
                    (void)ospkg_write_file_atomic(owner_path, body, (size_t)blen, 0644);
                    lk->using_flock = false;
                    lk->using_dir_lock = true;
                    lk->fd = -1;
                    return OSPKG_OK;
                }
                if (errno != EEXIST) {
                    return OSPKG_ERR_IO;
                }
                if (da == 0 && lock_file_is_stale(ctx, owner_path)) {
                    (void)unlink(owner_path);
                    if (rmdir(lk->lock_path) == 0) {
                        continue;
                    }
                }
                return OSPKG_ERR_LOCK;
            }
            return OSPKG_ERR_LOCK;
        }
        if (attempt == 0 && lock_file_is_stale(ctx, lk->lock_path)) {
            char stale[OSPKG_MAX_PATH];
            snprintf(stale, sizeof(stale), "%s.stale.%ld", lk->lock_path, (long)me);
            if (rename(lk->lock_path, stale) == 0) {
                unlink(stale);
                continue;
            }
        }
        unlink(tmp);
        return OSPKG_ERR_LOCK;
    }
    unlink(tmp);
    return OSPKG_ERR_LOCK;
}

int ospkg_lock_acquire(const ospkg_ctx_t *ctx, ospkg_lock_t *lk)
{
    memset(lk, 0, sizeof(*lk));
    lk->fd = -1;

    char dir[OSPKG_MAX_PATH];
    if (ospkg_pkg_path(ctx, "", dir, sizeof(dir)) != 0 ||
        ospkg_mkdir_p(dir, 0755) != 0) {
        return OSPKG_ERR_IO;
    }
    if (ospkg_pkg_path(ctx, "lock", lk->lock_path, sizeof(lk->lock_path)) != 0) {
        return OSPKG_ERR_IO;
    }

#ifdef OS01_HOST_TEST
    const char *force_link = getenv("OSPKG_TEST_FORCE_LINK_LOCK");
    if (!force_link || strcmp(force_link, "1") != 0) {
        int fd = open(lk->lock_path, O_RDWR | O_CREAT, 0644);
        if (fd < 0) {
            return OSPKG_ERR_IO;
        }
        if (flock(fd, LOCK_EX | LOCK_NB) == 0) {
            lk->fd = fd;
            lk->using_flock = true;
            return OSPKG_OK;
        }
        int e = errno;
        close(fd);
        if (e == EWOULDBLOCK || e == EAGAIN) {
            return OSPKG_ERR_LOCK;
        }
        if (e != ENOSYS && e != EOPNOTSUPP) {
            return OSPKG_ERR_IO;
        }
    }
#endif
    return acquire_link_lock(ctx, lk);
}

void ospkg_lock_release(ospkg_lock_t *lk)
{
    if (!lk) return;
    if (lk->using_flock) {
        if (lk->fd >= 0) {
#ifdef OS01_HOST_TEST
            (void)flock(lk->fd, LOCK_UN);
#endif
            close(lk->fd);
            lk->fd = -1;
        }
    } else if (lk->using_dir_lock && lk->lock_path[0]) {
        char owner_path[OSPKG_MAX_PATH];
        if (snprintf(owner_path, sizeof(owner_path), "%s/owner", lk->lock_path) < (int)sizeof(owner_path)) {
            (void)unlink(owner_path);
        }
        (void)rmdir(lk->lock_path);
        lk->lock_path[0] = '\0';
        lk->using_dir_lock = false;
    } else if (lk->lock_path[0]) {
        unlink(lk->lock_path);
        lk->lock_path[0] = '\0';
    }
}
