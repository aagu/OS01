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
           strcmp(s, "dragon-q8b") == 0 ||
           strcmp(s, "opi6plus") == 0;
}

bool ospkg_validate_abi(const char *s)
{
    if (!s || !s[0] || strlen(s) >= OSPKG_MAX_ABI) return false;
    if (!((s[0] >= 'a' && s[0] <= 'z') || (s[0] >= '0' && s[0] <= '9'))) return false;
    for (size_t i = 1; s[i]; i++) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) {
            return false;
        }
    }
    return true;
}

bool ospkg_validate_domain(const char *s)
{
    return s && (strcmp(s, "runtime") == 0 || strcmp(s, "host") == 0 ||
                 strcmp(s, "tool") == 0 || strcmp(s, "sdk") == 0);
}

bool ospkg_validate_target(const char *s)
{
    if (!s || !s[0] || strlen(s) >= OSPKG_MAX_TARGET) return false;
    if (!((s[0] >= 'a' && s[0] <= 'z') || (s[0] >= '0' && s[0] <= '9'))) return false;
    for (size_t i = 1; s[i]; i++) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) {
            return false;
        }
    }
    return true;
}

bool ospkg_validate_abs_path(const char *s)
{
    if (!s || s[0] != '/' || s[1] == '\0') return false;
    size_t len = strlen(s);
    if (len >= OSPKG_MAX_PATH || s[len - 1] == '/') return false;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20 || c == 0x7f || c == '\\') return false;
    }
    const char *seg = s + 1;
    for (size_t i = 1; i <= len; i++) {
        if (i == len || s[i] == '/') {
            size_t sl = (size_t)(&s[i] - seg);
            if (sl == 0) return false;
            if ((sl == 1 && seg[0] == '.') ||
                (sl == 2 && seg[0] == '.' && seg[1] == '.')) {
                return false;
            }
            seg = &s[i + 1];
        }
    }
    return true;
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
    return ospkg_parse_deps_ex(s, false, out, max_deps, out_count);
}

int ospkg_parse_deps_ex(const char *s, bool allow_eq, ospkg_dep_t *out,
                        size_t max_deps, size_t *out_count)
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
        const char *eq = allow_eq && !ge ? strchr(tok, '=') : NULL;
        if (ge || eq) {
            const char *opstr = ge ? ge : eq;
            size_t nlen = (size_t)(opstr - tok);
            if (nlen == 0 || nlen >= sizeof(dep.name)) {
                return -1;
            }
            memcpy(dep.name, tok, nlen);
            dep.name[nlen] = '\0';
            const char *vstr = opstr + (ge ? 2 : 1);
            if (strlen(vstr) >= sizeof(dep.min_ver_str)) {
                return -1;
            }
            if (ospkg_parse_ver(vstr, &dep.min_ver) != 0) {
                return -1;
            }
            snprintf(dep.min_ver_str, sizeof(dep.min_ver_str), "%s", vstr);
            dep.has_min_ver = true;
            dep.op = ge ? OSPKG_DEP_GE : OSPKG_DEP_EQ;
        } else {
            if (strchr(tok, '>') || strchr(tok, '<') || strchr(tok, '=')) {
                return -1; /* only >= (and = for v2) supported */
            }
            if (tok_len >= sizeof(dep.name)) {
                return -1;
            }
            memcpy(dep.name, tok, tok_len + 1);
            dep.has_min_ver = false;
            dep.op = OSPKG_DEP_ANY;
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

bool ospkg_dep_satisfied(const char *installed_version, const ospkg_dep_t *dep)
{
    if (!dep) return false;
    if (dep->op == OSPKG_DEP_ANY || !dep->has_min_ver) return true;
    if (!installed_version) return false;
    if (dep->op == OSPKG_DEP_EQ) {
        return strcmp(installed_version, dep->min_ver_str) == 0;
    }
    ospkg_ver_t have;
    if (ospkg_parse_ver(installed_version, &have) != 0) return false;
    return ospkg_cmp_ver(&have, &dep->min_ver) >= 0;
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
    out->format = 1;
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
        ent.format = 1;
        ent.revision = 0;
        snprintf(ent.domain, sizeof(ent.domain), "runtime");
        snprintf(ent.conflicts_raw, sizeof(ent.conflicts_raw), "-");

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

static bool signed_snapshot_starts_local(const char *s)
{
    static const char local[5] = { 'l', 'o', 'c', 'a', 'l' };
    for (int i = 0; i < 5; i++) {
        char c = s[i];
        if (!c) return false;
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        if (c != local[i]) return false;
    }
    return true;
}

static int parse_index_v2_impl(const char *buf, size_t len,
                               const char *req_arch, const char *req_platform,
                               const char *req_abi, const char *req_target,
                               const char *expected_channel,
                               const char *expected_snapshot,
                               bool strict_meta_keys,
                               ospkg_index_t *out)
{
    memset(out, 0, sizeof(*out));
    out->format = 2;
    if (!buf || !req_arch || !req_platform || !req_abi || !req_target ||
        !expected_channel) {
        return -1;
    }
    if (len > OSPKG_INDEX_MAX_BYTES || memchr(buf, '\0', len) != NULL) {
        return -1;
    }

    size_t pos = 0;
    bool first = true;
    bool have_meta = false;
    while (pos < len) {
        const char *nl = (const char *)memchr(buf + pos, '\n', len - pos);
        size_t l = nl ? (size_t)(nl - (buf + pos)) : (len - pos);
        if (l > OSPKG_INDEX_MAX_LINE) goto fail;
        if (l > 0 && buf[pos + l - 1] == '\r') goto fail;
        if (first) {
            if (l != strlen("# ospkg-index-v2") ||
                memcmp(buf + pos, "# ospkg-index-v2", l) != 0) {
                goto fail;
            }
            first = false;
            pos += l + (nl ? 1 : 0);
            continue;
        }
        if (!have_meta) {
            if (l < 2 || buf[pos] != '#' || buf[pos + 1] != ' ') goto fail;
            char line[OSPKG_INDEX_MAX_LINE + 1];
            memcpy(line, buf + pos + 2, l - 2);
            line[l - 2] = '\0';
            if (memchr(line, '\0', l - 2) != NULL) goto fail;
            char *fields[16];
            size_t fi = 0;
            char *cur = line;
            for (;;) {
                if (fi >= 16) goto fail;
                fields[fi++] = cur;
                char *sp = strchr(cur, ' ');
                if (!sp) break;
                *sp = '\0';
                cur = sp + 1;
                if (*cur == '\0') goto fail; /* trailing/duplicate space */
            }
            bool seen_key[7] = {false};
            static const char *const keys[7] = {
                "format", "snapshot", "channel", "target", "arch", "platform", "abi"
            };
            for (size_t i = 0; i < fi; i++) {
                char *eq = strchr(fields[i], '=');
                if (!eq || eq == fields[i]) goto fail;
                *eq = '\0';
                const char *k = fields[i];
                const char *v = eq + 1;
                if (!v[0]) goto fail;
                int ki = -1;
                for (int j = 0; j < 7; j++) {
                    if (strcmp(k, keys[j]) == 0) { ki = j; break; }
                }
                if (ki < 0) {
                    if (strict_meta_keys) goto fail;
                    continue;
                }
                if (seen_key[ki]) goto fail;
                seen_key[ki] = true;
                if (strlen(v) >= OSPKG_MAX_SNAPSHOT && ki == 1) goto fail;
                switch (ki) {
                case 0:
                    if (strcmp(v, "2") != 0) goto fail;
                    break;
                case 1:
                    if (!ospkg_validate_snapshot_id(v)) goto fail;
                    if (expected_snapshot) {
                        if (signed_snapshot_starts_local(v)) goto fail;
                        if (strcmp(v, expected_snapshot) != 0) goto fail;
                    }
                    snprintf(out->snapshot, sizeof(out->snapshot), "%s", v);
                    break;
                case 2:
                    if (strcmp(v, expected_channel) != 0) goto fail;
                    break;
                case 3:
                    if (!ospkg_validate_target(v) || strcmp(v, req_target) != 0) goto fail;
                    snprintf(out->target, sizeof(out->target), "%s", v);
                    break;
                case 4:
                    if (!ospkg_validate_arch(v) || strcmp(v, req_arch) != 0) goto fail;
                    snprintf(out->arch, sizeof(out->arch), "%s", v);
                    break;
                case 5:
                    if (!ospkg_validate_platform(v) || strcmp(v, req_platform) != 0) goto fail;
                    snprintf(out->platform, sizeof(out->platform), "%s", v);
                    break;
                case 6:
                    if (!ospkg_validate_abi(v) || strcmp(v, req_abi) != 0) goto fail;
                    snprintf(out->abi, sizeof(out->abi), "%s", v);
                    break;
                }
            }
            for (int j = 0; j < 7; j++) {
                if (!seen_key[j]) goto fail;
            }
            have_meta = true;
            pos += l + (nl ? 1 : 0);
            continue;
        }
        if (l == 0) {
            pos += l + (nl ? 1 : 0);
            continue;
        }
        if (buf[pos] == '#') goto fail;

        char line[OSPKG_INDEX_MAX_LINE + 1];
        memcpy(line, buf + pos, l);
        line[l] = '\0';
        char *fields[14];
        size_t fi = 0;
        char *cur = line;
        for (;;) {
            if (fi >= 14) goto fail;
            fields[fi++] = cur;
            char *tab = strchr(cur, '\t');
            if (!tab) break;
            *tab = '\0';
            cur = tab + 1;
        }
        if (fi != 14) goto fail;
        for (int i = 0; i < 14; i++) {
            if (field_has_bad_char(fields[i], strlen(fields[i]))) goto fail;
        }

        ospkg_index_entry_t ent;
        memset(&ent, 0, sizeof(ent));
        ent.format = 2;
        if (!ospkg_validate_name(fields[0])) goto fail;
        snprintf(ent.name, sizeof(ent.name), "%s", fields[0]);
        if (strlen(fields[1]) >= sizeof(ent.version_str)) goto fail;
        if (ospkg_parse_ver(fields[1], &ent.version) != 0) goto fail;
        snprintf(ent.version_str, sizeof(ent.version_str), "%s", fields[1]);
        uint32_t rev = 0;
        if (parse_u32_strict(fields[2], strlen(fields[2]), false, &rev) != 0) goto fail;
        ent.revision = (int)rev;
        if (!ospkg_validate_domain(fields[3])) goto fail;
        snprintf(ent.domain, sizeof(ent.domain), "%s", fields[3]);
        if (!ospkg_validate_arch(fields[4])) goto fail;
        if (strcmp(fields[4], "any") != 0 && strcmp(fields[4], req_arch) != 0) goto fail;
        snprintf(ent.arch, sizeof(ent.arch), "%s", fields[4]);
        if (!ospkg_validate_platform(fields[5])) goto fail;
        if (strcmp(fields[5], "any") != 0 && strcmp(fields[5], req_platform) != 0) goto fail;
        snprintf(ent.platform, sizeof(ent.platform), "%s", fields[5]);
        if (!ospkg_validate_abi(fields[6])) goto fail;
        if (strcmp(fields[6], "any") != 0 && strcmp(fields[6], req_abi) != 0) goto fail;
        snprintf(ent.abi, sizeof(ent.abi), "%s", fields[6]);
        ent.type = ospkg_type_from_str(fields[7]);
        if (ent.type == OSPKG_TYPE_UNKNOWN) goto fail;
        if (parse_u64_strict(fields[8], strlen(fields[8]), true, &ent.size) != 0) goto fail;
        if (!ospkg_validate_sha256(fields[9])) goto fail;
        snprintf(ent.sha256, sizeof(ent.sha256), "%s", fields[9]);
        if (!ospkg_validate_filename(fields[10])) goto fail;
        char want_file[OSPKG_MAX_PATH];
        int wf = snprintf(want_file, sizeof(want_file), "objects/sha256/%s", fields[9]);
        if (wf < 0 || (size_t)wf >= sizeof(want_file) || strcmp(fields[10], want_file) != 0) {
            goto fail;
        }
        snprintf(ent.filename, sizeof(ent.filename), "%s", fields[10]);
        if (strlen(fields[11]) >= sizeof(ent.deps_raw)) goto fail;
        if (ospkg_parse_deps_ex(fields[11], true, ent.deps, OSPKG_MAX_DEPS,
                                &ent.dep_count) != 0) goto fail;
        snprintf(ent.deps_raw, sizeof(ent.deps_raw), "%s", fields[11]);
        if (strlen(fields[12]) >= sizeof(ent.conflicts_raw)) goto fail;
        if (ospkg_parse_deps_ex(fields[12], true, ent.conflicts, OSPKG_MAX_DEPS,
                                &ent.conflict_count) != 0) goto fail;
        snprintf(ent.conflicts_raw, sizeof(ent.conflicts_raw), "%s", fields[12]);
        if (!ospkg_validate_sha256(fields[13])) goto fail;
        snprintf(ent.manifest_sha256, sizeof(ent.manifest_sha256), "%s", fields[13]);

        for (size_t i = 0; i < out->count; i++) {
            const ospkg_index_entry_t *pe = &out->entries[i];
            if (strcmp(pe->name, ent.name) == 0) {
                goto fail; /* single candidate per name */
            }
        }
        if (out->count == out->cap) {
            size_t ncap = out->cap ? out->cap * 2 : 32;
            ospkg_index_entry_t *ne = (ospkg_index_entry_t *)realloc(
                out->entries, ncap * sizeof(ospkg_index_entry_t));
            if (!ne) goto fail;
            out->entries = ne;
            out->cap = ncap;
        }
        out->entries[out->count++] = ent;
        pos += l + (nl ? 1 : 0);
    }

    if (!have_meta) goto fail;
    return 0;
fail:
    ospkg_index_free(out);
    return -1;
}

int ospkg_parse_index_v2_buf(const char *buf, size_t len,
                              const char *req_arch, const char *req_platform,
                              const char *req_abi, const char *req_target,
                              ospkg_index_t *out)
{
    return parse_index_v2_impl(buf, len, req_arch, req_platform, req_abi,
                               req_target, "local", NULL, false, out);
}

int ospkg_parse_index_v2_signed_buf(const char *buf, size_t len,
                                     const ospkg_ctx_t *ctx, const char *snapshot,
                                     ospkg_index_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!ctx || !snapshot || !ospkg_validate_snapshot_id(snapshot)) return -1;
    if (signed_snapshot_starts_local(snapshot)) return -1;
    if (!ctx->has_platform || !ctx->platform[0] || !ctx->arch[0] || !ctx->target[0]) {
        return -1;
    }
    const char *chan_plat = ospkg_channel_platform(ctx);
    char alt_target[OSPKG_MAX_TARGET];
    const char *eff_target = ctx->target;
    if (strcmp(ctx->arch, "aarch64") == 0 && strcmp(chan_plat, "qemu-virt") != 0 &&
        strcmp(ctx->target, "aarch64-clang") == 0) {
        int tn = snprintf(alt_target, sizeof(alt_target), "%s-%s", ctx->arch, chan_plat);
        if (tn > 0 && (size_t)tn < sizeof(alt_target)) {
            eff_target = alt_target;
        }
    }
    return parse_index_v2_impl(buf, len, ctx->arch, chan_plat, ctx->abi,
                               eff_target, "snapshot", snapshot, true, out);
}

#ifdef OSPKG_TEST_LOCAL_REPO
typedef struct {
    int  count;
    char keys[16][40];
    char vals[16][256];
} flat_json_t;

static const char *json_skip_ws(const char *p)
{
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
    return p;
}

static int parse_release_json(const char *buf, size_t len, flat_json_t *out)
{
    memset(out, 0, sizeof(*out));
    if (len == 0 || len > 8192 || memchr(buf, '\0', len) != NULL) return -1;
    char tmp[8193];
    memcpy(tmp, buf, len);
    tmp[len] = '\0';
    const char *p = json_skip_ws(tmp);
    if (*p != '{') return -1;
    p++;
    for (;;) {
        p = json_skip_ws(p);
        if (*p == '}') { p++; break; }
        if (*p != '"') return -1;
        p++;
        char key[40];
        size_t kl = 0;
        while (*p && *p != '"') {
            unsigned char c = (unsigned char)*p;
            if (c < 0x21 || c >= 0x7f || c == '\\' || kl + 1 >= sizeof(key)) return -1;
            key[kl++] = *p++;
        }
        if (*p != '"' || kl == 0) return -1;
        key[kl] = '\0';
        p = json_skip_ws(p + 1);
        if (*p != ':') return -1;
        p = json_skip_ws(p + 1);
        char val[256];
        size_t vl = 0;
        if (*p == '"') {
            p++;
            while (*p && *p != '"') {
                unsigned char c = (unsigned char)*p;
                if (c < 0x20 || c >= 0x7f || c == '\\' || vl + 1 >= sizeof(val)) return -1;
                val[vl++] = *p++;
            }
            if (*p != '"') return -1;
            p++;
        } else {
            const char *s = p;
            if (*p == '-') p++;
            if (*p < '0' || *p > '9') return -1;
            while (*p >= '0' && *p <= '9') p++;
            size_t n = (size_t)(p - s);
            if (n == 0 || n >= sizeof(val)) return -1;
            memcpy(val, s, n);
            vl = n;
        }
        val[vl] = '\0';
        if (out->count >= 16) return -1;
        for (int i = 0; i < out->count; i++) {
            if (strcmp(out->keys[i], key) == 0) return -1;
        }
        snprintf(out->keys[out->count], sizeof(out->keys[0]), "%s", key);
        snprintf(out->vals[out->count], sizeof(out->vals[0]), "%s", val);
        out->count++;
        p = json_skip_ws(p);
        if (*p == ',') { p++; continue; }
        if (*p == '}') { p++; break; }
        return -1;
    }
    p = json_skip_ws(p);
    return (*p == '\0') ? 0 : -1;
}

static const char *flat_json_get(const flat_json_t *j, const char *key)
{
    for (int i = 0; i < j->count; i++) {
        if (strcmp(j->keys[i], key) == 0) return j->vals[i];
    }
    return NULL;
}

int ospkg_load_local_repo_index(const ospkg_ctx_t *ctx, const char *repo_dir,
                                ospkg_index_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!ctx || !repo_dir || !repo_dir[0]) return -1;

    char rel_path[OSPKG_MAX_PATH];
    int n = snprintf(rel_path, sizeof(rel_path), "%s/release.json", repo_dir);
    if (n < 0 || (size_t)n >= sizeof(rel_path)) return -1;
    char *rbuf = NULL;
    size_t rlen = 0;
    if (ospkg_read_file_all(rel_path, 8192, &rbuf, &rlen) != 0) {
        fprintf(stderr, "ospkg: cannot read local repo release.json\n");
        return -1;
    }
    flat_json_t j;
    int jrc = parse_release_json(rbuf, rlen, &j);
    free(rbuf);
    if (jrc != 0) {
        fprintf(stderr, "ospkg: invalid local repo release.json\n");
        return -1;
    }
    const char *fmt = flat_json_get(&j, "format");
    const char *channel = flat_json_get(&j, "channel");
    const char *snapshot = flat_json_get(&j, "snapshot");
    const char *target = flat_json_get(&j, "target");
    const char *arch = flat_json_get(&j, "arch");
    const char *platform = flat_json_get(&j, "platform");
    const char *abi = flat_json_get(&j, "abi");
    const char *index_name = flat_json_get(&j, "index");
    const char *index_sha = flat_json_get(&j, "index_sha256");
    if (!fmt || strcmp(fmt, "2") != 0 || !channel || strcmp(channel, "local") != 0 ||
        !snapshot || !snapshot[0] || strlen(snapshot) >= OSPKG_MAX_SNAPSHOT ||
        !target || !ospkg_validate_target(target) ||
        !arch || !ospkg_validate_arch(arch) ||
        !platform || !ospkg_validate_platform(platform) ||
        !abi || !ospkg_validate_abi(abi) ||
        !index_name || strcmp(index_name, "INDEX.v2") != 0 ||
        !index_sha || !ospkg_validate_sha256(index_sha)) {
        fprintf(stderr, "ospkg: local repo release.json metadata is invalid\n");
        return -1;
    }
    if (strcmp(target, ctx->target) != 0 || strcmp(arch, ctx->arch) != 0 ||
        strcmp(platform, ctx->platform) != 0 || strcmp(abi, ctx->abi) != 0) {
        fprintf(stderr, "ospkg: local repo target mismatch (repo %s/%s/%s/%s, host %s/%s/%s/%s)\n",
                target, arch, platform, abi, ctx->target, ctx->arch,
                ctx->platform, ctx->abi);
        return -1;
    }

    n = snprintf(rel_path, sizeof(rel_path), "%s/INDEX.v2", repo_dir);
    if (n < 0 || (size_t)n >= sizeof(rel_path)) return -1;
    char *ibuf = NULL;
    size_t ilen = 0;
    if (ospkg_read_file_all(rel_path, OSPKG_INDEX_MAX_BYTES, &ibuf, &ilen) != 0) {
        fprintf(stderr, "ospkg: cannot read local repo INDEX.v2\n");
        return -1;
    }
    char actual_sha[OSPKG_MAX_SHA256];
    if (ospkg_sha256_buf(ibuf, ilen, actual_sha) != 0 ||
        strcmp(actual_sha, index_sha) != 0) {
        free(ibuf);
        fprintf(stderr, "ospkg: local repo INDEX.v2 digest mismatch\n");
        return -1;
    }
    int rc = ospkg_parse_index_v2_buf(ibuf, ilen, arch, platform, abi, target, out);
    free(ibuf);
    if (rc != 0) {
        fprintf(stderr, "ospkg: local repo INDEX.v2 failed validation\n");
        return -1;
    }
    if (strcmp(out->snapshot, snapshot) != 0) {
        fprintf(stderr, "ospkg: local repo snapshot mismatch\n");
        ospkg_index_free(out);
        return -1;
    }
    return 0;
}
#endif /* OSPKG_TEST_LOCAL_REPO */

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
