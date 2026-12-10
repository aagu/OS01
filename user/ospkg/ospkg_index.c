#include "ospkg.h"

#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

bool ospkg_validate_name(const char *s)
{
    if (!s || !s[0]) {
        return false;
    }
    size_t len = strlen(s);
    if (len > 64) {
        return false;
    }
    if (!((s[0] >= 'a' && s[0] <= 'z') || (s[0] >= '0' && s[0] <= '9'))) {
        return false;
    }
    for (size_t i = 1; i < len; i++) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
              c == '.' || c == '_' || c == '-')) {
            return false;
        }
    }
    return true;
}

bool ospkg_validate_sha256(const char *s)
{
    if (!s || strlen(s) != 64) {
        return false;
    }
    for (int i = 0; i < 64; i++) {
        char c = s[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
            return false;
        }
    }
    return true;
}

bool ospkg_validate_arch(const char *s)
{
    if (!s) {
        return false;
    }
    return strcmp(s, "x86_64") == 0 ||
           strcmp(s, "aarch64") == 0 ||
           strcmp(s, "any") == 0;
}

bool ospkg_validate_platform(const char *s)
{
    if (!s) {
        return false;
    }
    return strcmp(s, "any") == 0 ||
           strcmp(s, "x86_64-uefi") == 0 ||
           strcmp(s, "qemu-virt") == 0 ||
           strcmp(s, "rpi5") == 0 ||
           strcmp(s, "dragon-q8b") == 0;
}

bool ospkg_validate_filename(const char *s)
{
    if (!s || !s[0] || s[0] == '/') {
        return false;
    }
    size_t len = strlen(s);
    if (len >= OSPKG_MAX_PATH || s[len - 1] == '/') {
        return false;
    }
    const char *seg_start = s;
    for (size_t i = 0; i <= len; i++) {
        char c = s[i];
        if (c == '/' || c == '\0') {
            size_t seg_len = (size_t)(&s[i] - seg_start);
            if (seg_len == 0) {
                return false; /* "//" */
            }
            if ((seg_len == 1 && seg_start[0] == '.') ||
                (seg_len == 2 && seg_start[0] == '.' && seg_start[1] == '.')) {
                return false;
            }
            seg_start = &s[i + 1];
        } else {
            if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-')) {
                return false;
            }
        }
    }
    return true;
}

ospkg_type_t ospkg_type_from_str(const char *s)
{
    if (!s) return OSPKG_TYPE_UNKNOWN;
    if (strcmp(s, "lib") == 0)    return OSPKG_TYPE_LIB;
    if (strcmp(s, "user") == 0)   return OSPKG_TYPE_USER;
    if (strcmp(s, "config") == 0) return OSPKG_TYPE_CONFIG;
    if (strcmp(s, "kernel") == 0) return OSPKG_TYPE_KERNEL;
    if (strcmp(s, "boot") == 0)   return OSPKG_TYPE_BOOT;
    return OSPKG_TYPE_UNKNOWN;
}

const char *ospkg_type_to_str(ospkg_type_t t)
{
    switch (t) {
    case OSPKG_TYPE_LIB:    return "lib";
    case OSPKG_TYPE_USER:   return "user";
    case OSPKG_TYPE_CONFIG: return "config";
    case OSPKG_TYPE_KERNEL: return "kernel";
    case OSPKG_TYPE_BOOT:   return "boot";
    default:                return "unknown";
    }
}

static int parse_u32_strict(const char *s, size_t len, bool allow_zero, uint32_t *out)
{
    if (len == 0) {
        return -1;
    }
    if (len > 1 && s[0] == '0') {
        return -1; /* leading zero forbidden */
    }
    uint64_t val = 0;
    for (size_t i = 0; i < len; i++) {
        if (s[i] < '0' || s[i] > '9') {
            return -1;
        }
        val = val * 10ULL + (uint64_t)(s[i] - '0');
        if (val > UINT32_MAX) {
            return -1;
        }
    }
    if (!allow_zero && val == 0) {
        return -1;
    }
    *out = (uint32_t)val;
    return 0;
}

static int parse_u64_strict(const char *s, size_t len, bool allow_zero, uint64_t *out)
{
    if (len == 0) {
        return -1;
    }
    if (len > 1 && s[0] == '0') {
        return -1;
    }
    uint64_t val = 0;
    for (size_t i = 0; i < len; i++) {
        if (s[i] < '0' || s[i] > '9') {
            return -1;
        }
        uint64_t d = (uint64_t)(s[i] - '0');
        if (val > (UINT64_MAX - d) / 10ULL) {
            return -1;
        }
        val = val * 10ULL + d;
    }
    if (!allow_zero && val == 0) {
        return -1;
    }
    *out = val;
    return 0;
}

int ospkg_parse_ver(const char *s, ospkg_ver_t *out)
{
    if (!s || !out) {
        return -1;
    }
    memset(out, 0, sizeof(*out));
    const char *d1 = strchr(s, '.');
    if (!d1) return -1;
    const char *d2 = strchr(d1 + 1, '.');
    if (!d2) return -1;

    if (parse_u32_strict(s, (size_t)(d1 - s), true, &out->major) != 0) {
        return -1;
    }
    if (parse_u32_strict(d1 + 1, (size_t)(d2 - (d1 + 1)), true, &out->minor) != 0) {
        return -1;
    }

    const char *dash = strchr(d2 + 1, '-');
    if (!dash) {
        if (parse_u32_strict(d2 + 1, strlen(d2 + 1), true, &out->patch) != 0) {
            return -1;
        }
        out->has_rc = false;
        return 0;
    }

    if (parse_u32_strict(d2 + 1, (size_t)(dash - (d2 + 1)), true, &out->patch) != 0) {
        return -1;
    }
    if (strncmp(dash, "-rc", 3) != 0) {
        return -1;
    }
    if (parse_u32_strict(dash + 3, strlen(dash + 3), false, &out->rc) != 0) {
        return -1; /* -rc0 or -rc01 rejected */
    }
    out->has_rc = true;
    return 0;
}

int ospkg_cmp_ver(const ospkg_ver_t *a, const ospkg_ver_t *b)
{
    if (a->major != b->major) return (a->major < b->major) ? -1 : 1;
    if (a->minor != b->minor) return (a->minor < b->minor) ? -1 : 1;
    if (a->patch != b->patch) return (a->patch < b->patch) ? -1 : 1;
    if (!a->has_rc && !b->has_rc) return 0;
    if (!a->has_rc &&  b->has_rc) return 1;  /* release > -rcN */
    if ( a->has_rc && !b->has_rc) return -1;
    if (a->rc != b->rc) return (a->rc < b->rc) ? -1 : 1;
    return 0;
}

int ospkg_parse_deps(const char *s, ospkg_dep_t *out, size_t max_deps, size_t *out_count)
{
    if (!s || !out || !out_count) {
        return -1;
    }
    *out_count = 0;
    if (strcmp(s, "-") == 0) {
        return 0;
    }
    if (!s[0]) {
        return -1;
    }

    size_t count = 0;
    const char *p = s;
    for (;;) {
        const char *comma = strchr(p, ',');
        size_t tok_len = comma ? (size_t)(comma - p) : strlen(p);
        if (tok_len == 0 || tok_len >= 128) {
            return -1;
        }
        if (count >= max_deps) {
            return -1;
        }

        char tok[128];
        memcpy(tok, p, tok_len);
        tok[tok_len] = '\0';

        for (size_t i = 0; i < tok_len; i++) {
            if ((unsigned char)tok[i] <= 0x20 || tok[i] == 0x7f) {
                return -1;
            }
        }

        ospkg_dep_t dep;
        memset(&dep, 0, sizeof(dep));

        const char *ge = strstr(tok, ">=");
        if (ge) {
            size_t nlen = (size_t)(ge - tok);
            if (nlen == 0 || nlen >= sizeof(dep.name)) {
                return -1;
            }
            memcpy(dep.name, tok, nlen);
            dep.name[nlen] = '\0';
            const char *vstr = ge + 2;
            if (strlen(vstr) >= sizeof(dep.min_ver_str)) {
                return -1;
            }
            if (ospkg_parse_ver(vstr, &dep.min_ver) != 0) {
                return -1;
            }
            snprintf(dep.min_ver_str, sizeof(dep.min_ver_str), "%s", vstr);
            dep.has_min_ver = true;
        } else {
            if (strchr(tok, '>') || strchr(tok, '<') || strchr(tok, '=')) {
                return -1; /* only >= supported in Phase 1 */
            }
            if (tok_len >= sizeof(dep.name)) {
                return -1;
            }
            memcpy(dep.name, tok, tok_len + 1);
            dep.has_min_ver = false;
        }

        if (!ospkg_validate_name(dep.name)) {
            return -1;
        }
        for (size_t i = 0; i < count; i++) {
            if (strcmp(out[i].name, dep.name) == 0) {
                return -1; /* duplicate dep name */
            }
        }
        out[count++] = dep;

        if (!comma) {
            break;
        }
        p = comma + 1;
    }

    *out_count = count;
    return 0;
}

static bool has_forbidden_url_char(const char *s, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c <= 0x20 || c >= 0x7f) {
            return true;
        }
        if (strchr(";|&$`\"'\\<>()!*?[]{}~", (int)c) != NULL) {
            return true;
        }
    }
    return false;
}

int ospkg_parse_sources_conf(const char *buf, size_t len, char *out_url, size_t out_sz)
{
    if (!buf || !out_url || out_sz == 0) {
        return -1;
    }
    if (memchr(buf, '\0', len) != NULL) {
        return -1;
    }
    bool found = false;
    size_t pos = 0;
    while (pos < len) {
        const char *nl = (const char *)memchr(buf + pos, '\n', len - pos);
        size_t l = nl ? (size_t)(nl - (buf + pos)) : (len - pos);
        if (l > 0 && buf[pos + l - 1] == '\r') {
            return -1; /* LF-only */
        }
        if (l == 0 || buf[pos] == '#') {
            pos += l + (nl ? 1 : 0);
            continue;
        }
        if (found) {
            return -1; /* Phase 1: exactly 1 URL allowed */
        }
        if (l >= out_sz) {
            return -1;
        }
        char line[OSPKG_MAX_URL];
        if (l >= sizeof(line)) {
            return -1;
        }
        memcpy(line, buf + pos, l);
        line[l] = '\0';

        if (has_forbidden_url_char(line, l)) {
            return -1;
        }
        bool ok_scheme = (strncmp(line, "http://", 7) == 0 && l > 7);
#ifdef OS01_HOST_TEST
        if (strncmp(line, "file://", 7) == 0 && l > 7) {
            ok_scheme = true;
        }
#endif
        if (!ok_scheme) {
            return -1;
        }
        while (l > 7 && line[l - 1] == '/') {
            line[--l] = '\0';
        }
        memcpy(out_url, line, l + 1);
        found = true;
        pos += l + (nl ? 1 : 0);
    }
    return found ? 0 : -1;
}

int ospkg_load_sources_conf(const ospkg_ctx_t *ctx, char *out_url, size_t out_sz)
{
    char p[OSPKG_MAX_PATH];
    if (ospkg_pkg_path(ctx, "sources.conf", p, sizeof(p)) != 0) {
        return -1;
    }
    char *buf = NULL;
    size_t len = 0;
    if (ospkg_read_file_all(p, 8192, &buf, &len) != 0) {
        return -1;
    }
    int rc = ospkg_parse_sources_conf(buf, len, out_url, out_sz);
    free(buf);
    return rc;
}

void ospkg_index_free(ospkg_index_t *idx)
{
    if (!idx) return;
    free(idx->entries);
    idx->entries = NULL;
    idx->count = 0;
    idx->cap = 0;
}

static bool field_has_bad_char(const char *s, size_t len)
{
    if (len == 0) return true;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c <= 0x20 || c == 0x7f) {
            return true;
        }
    }
    return false;
}

typedef struct {
    char name[OSPKG_MAX_NAME];
    char arch[OSPKG_MAX_ARCH];
} seen_pair_t;

int ospkg_parse_index_buf(const char *buf, size_t len, const char *host_arch,
                          ospkg_index_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!buf || !host_arch) {
        return -1;
    }
    if (len > OSPKG_INDEX_MAX_BYTES) {
        return -1;
    }
    if (memchr(buf, '\0', len) != NULL) {
        return -1;
    }

    seen_pair_t *seen = (seen_pair_t *)calloc(OSPKG_INDEX_MAX_RECORDS, sizeof(seen_pair_t));
    if (!seen) {
        return -1;
    }
    size_t seen_count = 0;

    size_t pos = 0;
    while (pos < len) {
        const char *nl = (const char *)memchr(buf + pos, '\n', len - pos);
        size_t l = nl ? (size_t)(nl - (buf + pos)) : (len - pos);
        if (l > OSPKG_INDEX_MAX_LINE) {
            goto fail;
        }
        if (l > 0 && buf[pos + l - 1] == '\r') {
            goto fail; /* CRLF rejected */
        }
        if (l == 0 || buf[pos] == '#') {
            pos += l + (nl ? 1 : 0);
            continue;
        }

        if (seen_count >= OSPKG_INDEX_MAX_RECORDS) {
            goto fail;
        }

        char line[OSPKG_INDEX_MAX_LINE + 1];
        memcpy(line, buf + pos, l);
        line[l] = '\0';

        /* Split into exactly 9 tab-separated fields */
        char *fields[9];
        size_t fidx = 0;
        char *cur = line;
        for (;;) {
            if (fidx >= 9) {
                goto fail;
            }
            fields[fidx++] = cur;
            char *tab = strchr(cur, '\t');
            if (!tab) {
                break;
            }
            *tab = '\0';
            cur = tab + 1;
        }
        if (fidx != 9) {
            goto fail;
        }
        for (int i = 0; i < 9; i++) {
            if (field_has_bad_char(fields[i], strlen(fields[i]))) {
                goto fail;
            }
        }

        ospkg_index_entry_t ent;
        memset(&ent, 0, sizeof(ent));

        if (!ospkg_validate_name(fields[0])) goto fail;
        snprintf(ent.name, sizeof(ent.name), "%s", fields[0]);

        if (strlen(fields[1]) >= sizeof(ent.version_str)) goto fail;
        if (ospkg_parse_ver(fields[1], &ent.version) != 0) goto fail;
        snprintf(ent.version_str, sizeof(ent.version_str), "%s", fields[1]);

        if (!ospkg_validate_arch(fields[2])) goto fail;
        snprintf(ent.arch, sizeof(ent.arch), "%s", fields[2]);

        if (!ospkg_validate_platform(fields[3])) goto fail;
        snprintf(ent.platform, sizeof(ent.platform), "%s", fields[3]);

        ent.type = ospkg_type_from_str(fields[4]);
        if (ent.type == OSPKG_TYPE_UNKNOWN) goto fail;

        if (parse_u64_strict(fields[5], strlen(fields[5]), false, &ent.size) != 0) goto fail;

        if (!ospkg_validate_sha256(fields[6])) goto fail;
        snprintf(ent.sha256, sizeof(ent.sha256), "%s", fields[6]);

        if (!ospkg_validate_filename(fields[7])) goto fail;
        snprintf(ent.filename, sizeof(ent.filename), "%s", fields[7]);

        if (strlen(fields[8]) >= sizeof(ent.deps_raw)) goto fail;
        if (ospkg_parse_deps(fields[8], ent.deps, OSPKG_MAX_DEPS, &ent.dep_count) != 0) goto fail;
        snprintf(ent.deps_raw, sizeof(ent.deps_raw), "%s", fields[8]);

        /* Check duplicate (name, arch) across entire INDEX.txt */
        for (size_t i = 0; i < seen_count; i++) {
            if (strcmp(seen[i].name, ent.name) == 0 &&
                strcmp(seen[i].arch, ent.arch) == 0) {
                goto fail;
            }
        }
        snprintf(seen[seen_count].name, sizeof(seen[seen_count].name), "%s", ent.name);
        snprintf(seen[seen_count].arch, sizeof(seen[seen_count].arch), "%s", ent.arch);
        seen_count++;

        /* Filter by host_arch: skip non-matching arch silently after validation */
        bool is_host = (strcmp(ent.arch, host_arch) == 0);
        bool is_any  = (strcmp(ent.arch, "any") == 0);
        if (is_host || is_any) {
            ssize_t existing = -1;
            for (size_t i = 0; i < out->count; i++) {
                if (strcmp(out->entries[i].name, ent.name) == 0) {
                    existing = (ssize_t)i;
                    break;
                }
            }
            if (existing >= 0) {
                /* Prefer host_arch over any */
                if (is_host) {
                    out->entries[existing] = ent;
                }
            } else {
                if (out->count == out->cap) {
                    size_t ncap = out->cap ? out->cap * 2 : 32;
                    ospkg_index_entry_t *ne = (ospkg_index_entry_t *)realloc(
                        out->entries, ncap * sizeof(ospkg_index_entry_t));
                    if (!ne) goto fail;
                    out->entries = ne;
                    out->cap = ncap;
                }
                out->entries[out->count++] = ent;
            }
        }

        pos += l + (nl ? 1 : 0);
    }

    free(seen);
    return 0;

fail:
    free(seen);
    ospkg_index_free(out);
    return -1;
}

int ospkg_load_index(const ospkg_ctx_t *ctx, ospkg_index_t *out)
{
    char p[OSPKG_MAX_PATH];
    if (ospkg_pkg_path(ctx, "cache/INDEX.txt", p, sizeof(p)) != 0) {
        return -1;
    }
    char *buf = NULL;
    size_t len = 0;
    if (ospkg_read_file_all(p, OSPKG_INDEX_MAX_BYTES, &buf, &len) != 0) {
        return -1;
    }
    int rc = ospkg_parse_index_buf(buf, len, ctx->arch, out);
    free(buf);
    return rc;
}

const ospkg_index_entry_t *ospkg_index_find(const ospkg_index_t *idx, const char *name)
{
    if (!idx || !name) return NULL;
    for (size_t i = 0; i < idx->count; i++) {
        if (strcmp(idx->entries[i].name, name) == 0) {
            return &idx->entries[i];
        }
    }
    return NULL;
}

static int type_rank(ospkg_type_t t)
{
    switch (t) {
    case OSPKG_TYPE_LIB:    return 0;
    case OSPKG_TYPE_USER:   return 1;
    case OSPKG_TYPE_CONFIG: return 2;
    case OSPKG_TYPE_KERNEL: return 3;
    case OSPKG_TYPE_BOOT:   return 4;
    default:                return 5;
    }
}

/*
 * Kahn topological sort over `items[0..count-1]`.
 * If A depends on B (and B is in `items`), B comes before A.
 * Ties broken by type_rank (lib -> user -> config -> kernel -> boot), then name.
 * Returns -1 if a cycle is detected.
 */
int ospkg_topo_sort(const ospkg_index_entry_t *const *items, size_t count,
                    size_t *out_order)
{
    if (count == 0) {
        return 0;
    }
    size_t *indeg = (size_t *)calloc(count, sizeof(size_t));
    bool   *used  = (bool *)calloc(count, sizeof(bool));
    if (!indeg || !used) {
        free(indeg);
        free(used);
        return -1;
    }

    for (size_t i = 0; i < count; i++) {
        for (size_t d = 0; d < items[i]->dep_count; d++) {
            for (size_t j = 0; j < count; j++) {
                if (strcmp(items[j]->name, items[i]->deps[d].name) == 0) {
                    if (i == j) {
                        free(indeg);
                        free(used);
                        return -1; /* self-cycle */
                    }
                    indeg[i]++;
                }
            }
        }
    }

    size_t produced = 0;
    while (produced < count) {
        ssize_t best = -1;
        for (size_t i = 0; i < count; i++) {
            if (used[i] || indeg[i] != 0) {
                continue;
            }
            if (best < 0) {
                best = (ssize_t)i;
            } else {
                int ra = type_rank(items[i]->type);
                int rb = type_rank(items[best]->type);
                if (ra < rb || (ra == rb && strcmp(items[i]->name, items[best]->name) < 0)) {
                    best = (ssize_t)i;
                }
            }
        }
        if (best < 0) {
            free(indeg);
            free(used);
            return -1; /* cycle detected */
        }
        used[best] = true;
        out_order[produced++] = (size_t)best;

        /* Decrement indeg of any item depending on items[best] */
        for (size_t i = 0; i < count; i++) {
            if (used[i]) continue;
            for (size_t d = 0; d < items[i]->dep_count; d++) {
                if (strcmp(items[i]->deps[d].name, items[best]->name) == 0) {
                    indeg[i]--;
                }
            }
        }
    }

    free(indeg);
    free(used);
    return 0;
}
