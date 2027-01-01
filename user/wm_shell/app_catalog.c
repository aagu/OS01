#include "app_catalog.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef S_IXUGO
#define S_IXUGO (S_IXUSR | S_IXGRP | S_IXOTH)
#endif

#define APP_FILE_MAX_BYTES    4096u
#define APP_NAME_MAX_LEN      96u
#define APP_KEYWORDS_MAX_LEN  256u
#define APP_PATH_MAX_LEN      255u
#define APP_ARG_MAX_COUNT     15u
#define APP_ARG_MAX_LEN       255u
#define APP_ROLE_MAX_LEN      63u
#define APP_ICON_MAX_LEN      255u
#define APP_CONFIG_MAX_BYTES  8192u
#define APP_CATALOG_MAX_PINS  64u
#define APP_ROLE_COUNT        4u

enum {
    ROLE_TERMINAL = 0,
    ROLE_SYSTEM_MONITOR = 1,
    ROLE_FILE_MANAGER = 2,
    ROLE_SETTINGS = 3,
};

static const char *const s_role_names[APP_ROLE_COUNT] = {
    "terminal", "system-monitor", "file-manager", "settings",
};

static const char *const s_builtin_default_ids[APP_ROLE_COUNT] = {
    "terminal", "pulse", "files", "settings",
};

static const char *const s_builtin_pins[3][5] = {
    { "terminal", "pulse", "files", NULL, NULL },
    { "terminal", "pulse", "files", "packages", "settings" },
    { "terminal", "pulse", "files", NULL, NULL },
};

static const size_t s_builtin_pin_counts[3] = { 3u, 5u, 3u };

typedef struct app_policy {
    char pin_ids[3][APP_CATALOG_MAX_PINS][WM_APP_ID_MAX];
    size_t pin_count[3];
    char default_ids[APP_ROLE_COUNT][WM_APP_ID_MAX];
} app_policy_t;

typedef struct app_entry_owned {
    app_entry_t pub;
    char *name;
    char *keywords;
    char *role;
    char *icon_name;
    char **argv;
    uint32_t *argb;
} app_entry_owned_t;

struct app_catalog {
    app_entry_owned_t *entries;
    size_t count;
    size_t capacity;
    app_policy_t policy;
};

static void policy_set_builtin_defaults(app_policy_t *p)
{
    memset(p, 0, sizeof(*p));
    for (size_t form = 0; form < 3u; form++) {
        p->pin_count[form] = s_builtin_pin_counts[form];
        for (size_t i = 0; i < p->pin_count[form]; i++) {
            snprintf(p->pin_ids[form][i], sizeof(p->pin_ids[form][i]), "%s",
                     s_builtin_pins[form][i]);
        }
    }
    for (size_t r = 0; r < APP_ROLE_COUNT; r++) {
        snprintf(p->default_ids[r], sizeof(p->default_ids[r]), "%s",
                 s_builtin_default_ids[r]);
    }
}

static bool id_valid_bytes(const char *s, size_t len)
{
    if (!s || len == 0u || len >= WM_APP_ID_MAX) {
        return false;
    }
    char c0 = s[0];
    if (!((c0 >= 'a' && c0 <= 'z') || (c0 >= '0' && c0 <= '9'))) {
        return false;
    }
    for (size_t i = 1u; i < len; i++) {
        char c = s[i];
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '_' || c == '-') {
            continue;
        }
        return false;
    }
    return true;
}

static bool utf8_valid(const uint8_t *s, size_t n)
{
    size_t i = 0u;
    while (i < n) {
        uint8_t c = s[i];
        if (c < 0x80u) {
            i++;
            continue;
        }
        size_t extra;
        uint32_t cp;
        if ((c & 0xE0u) == 0xC0u) {
            extra = 1u;
            cp = (uint32_t)(c & 0x1Fu);
            if (cp < 2u) return false;
        } else if ((c & 0xF0u) == 0xE0u) {
            extra = 2u;
            cp = (uint32_t)(c & 0x0Fu);
        } else if ((c & 0xF8u) == 0xF0u) {
            extra = 3u;
            cp = (uint32_t)(c & 0x07u);
        } else {
            return false;
        }
        if (i + extra >= n) {
            return false;
        }
        for (size_t j = 1u; j <= extra; j++) {
            uint8_t cont = s[i + j];
            if ((cont & 0xC0u) != 0x80u) {
                return false;
            }
            cp = (cp << 6) | (uint32_t)(cont & 0x3Fu);
        }
        if (extra == 2u && cp < 0x800u) return false;
        if (extra == 3u && cp < 0x10000u) return false;
        if (cp >= 0xD800u && cp <= 0xDFFFu) return false;
        if (cp > 0x10FFFFu) return false;
        i += extra + 1u;
    }
    return true;
}

static char *dup_bytes(const char *s, size_t len)
{
    char *out = (char *)malloc(len + 1u);
    if (!out) {
        return NULL;
    }
    if (len > 0u) {
        memcpy(out, s, len);
    }
    out[len] = '\0';
    return out;
}

static void free_entry_owned(app_entry_owned_t *e)
{
    if (!e) return;
    free(e->name);
    free(e->keywords);
    free(e->role);
    free(e->icon_name);
    if (e->argv) {
        for (size_t i = 0; e->argv[i] != NULL; i++) {
            free(e->argv[i]);
        }
        free(e->argv);
    }
    free(e->argb);
    memset(e, 0, sizeof(*e));
}

static bool key_matches(const uint8_t *key, size_t key_len, const char *name)
{
    size_t nlen = strlen(name);
    return key_len == nlen && memcmp(key, name, nlen) == 0;
}

static int read_capped_file(const char *path, uint8_t *buf, size_t cap,
                            size_t *out_len)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        return -1;
    }
    size_t total = 0u;
    while (total < cap) {
        ssize_t n = read(fd, buf + total, cap - total);
        if (n < 0) {
            if (errno == EINTR) continue;
            close(fd);
            return -1;
        }
        if (n == 0) {
            break;
        }
        total += (size_t)n;
    }
    /* If we filled cap, check whether more data remains (over-limit). */
    if (total == cap) {
        uint8_t extra;
        ssize_t n = read(fd, &extra, 1u);
        if (n < 0 && errno == EINTR) {
            n = read(fd, &extra, 1u);
        }
        if (n > 0) {
            close(fd);
            return -1;
        }
    }
    close(fd);
    *out_len = total;
    return 0;
}

/* Returns 0 valid, 1 invalid descriptor, -1 allocation failure. */
static int parse_descriptor(const char *path, const char *expected_id,
                            app_entry_owned_t *out)
{
    memset(out, 0, sizeof(*out));
    uint8_t buf[APP_FILE_MAX_BYTES + 1u];
    size_t len = 0u;
    if (read_capped_file(path, buf, sizeof(buf), &len) != 0) {
        return 1;
    }
    if (len == 0u || len > APP_FILE_MAX_BYTES) {
        return 1;
    }
    if (memchr(buf, '\0', len) != NULL) {
        return 1;
    }
    if (!utf8_valid(buf, len)) {
        return 1;
    }

    const uint8_t *vals[7] = { NULL, NULL, NULL, NULL, NULL, NULL, NULL };
    size_t vlens[7] = { 0u, 0u, 0u, 0u, 0u, 0u, 0u };
    bool seen[7] = { false, false, false, false, false, false, false };
    const uint8_t *arg_vals[APP_ARG_MAX_COUNT + 1u];
    size_t arg_lens[APP_ARG_MAX_COUNT + 1u];
    size_t arg_count = 0u;

    size_t pos = 0u;
    while (pos < len) {
        size_t start = pos;
        while (pos < len && buf[pos] != '\n') {
            pos++;
        }
        size_t line_len = pos - start;
        if (pos < len) {
            pos++;
        }
        if (line_len == 0u || buf[start] == '#') {
            continue;
        }
        const uint8_t *eq = memchr(buf + start, '=', line_len);
        if (!eq) {
            return 1;
        }
        size_t key_len = (size_t)(eq - (buf + start));
        if (key_len == 0u) {
            return 1;
        }
        const uint8_t *val = eq + 1u;
        size_t val_len = line_len - key_len - 1u;
        const uint8_t *key = buf + start;

        int field = -1;
        if (key_matches(key, key_len, "Version")) field = 0;
        else if (key_matches(key, key_len, "Id")) field = 1;
        else if (key_matches(key, key_len, "Name")) field = 2;
        else if (key_matches(key, key_len, "Keywords")) field = 3;
        else if (key_matches(key, key_len, "Icon")) field = 4;
        else if (key_matches(key, key_len, "Exec")) field = 5;
        else if (key_matches(key, key_len, "Role")) field = 6;

        if (field >= 0) {
            if (seen[field]) {
                return 1;
            }
            seen[field] = true;
            vals[field] = val;
            vlens[field] = val_len;
        } else if (key_matches(key, key_len, "Arg")) {
            if (arg_count >= APP_ARG_MAX_COUNT) {
                return 1;
            }
            arg_vals[arg_count] = val;
            arg_lens[arg_count] = val_len;
            arg_count++;
        } else {
            /* Unknown keys are ignored. */
        }
    }

    if (!seen[0] || !seen[1] || !seen[2] || !seen[5]) {
        return 1;
    }
    if (vlens[0] != 1u || vals[0][0] != '1') {
        return 1;
    }
    if (!id_valid_bytes((const char *)vals[1], vlens[1]) ||
        vlens[1] != strlen(expected_id) ||
        memcmp(vals[1], expected_id, vlens[1]) != 0) {
        return 1;
    }
    if (vlens[2] == 0u || vlens[2] > APP_NAME_MAX_LEN) {
        return 1;
    }
    if (seen[3] && vlens[3] > APP_KEYWORDS_MAX_LEN) {
        return 1;
    }
    if (seen[4] && vlens[4] > APP_ICON_MAX_LEN) {
        return 1;
    }
    if (vlens[5] == 0u || vlens[5] > APP_PATH_MAX_LEN || vals[5][0] != '/') {
        return 1;
    }
    if (seen[6] && vlens[6] > APP_ROLE_MAX_LEN) {
        return 1;
    }
    for (size_t i = 0; i < arg_count; i++) {
        if (arg_lens[i] > APP_ARG_MAX_LEN) {
            return 1;
        }
    }

    memcpy(out->pub.id, expected_id, strlen(expected_id) + 1u);
    out->name = dup_bytes((const char *)vals[2], vlens[2]);
    if (!out->name) goto oom;
    size_t kw_len = seen[3] ? vlens[3] : 0u;
    out->keywords = dup_bytes(seen[3] ? (const char *)vals[3] : "", kw_len);
    if (!out->keywords) goto oom;
    if (seen[6] && vlens[6] > 0u) {
        out->role = dup_bytes((const char *)vals[6], vlens[6]);
        if (!out->role) goto oom;
    }
    if (seen[4] && vlens[4] > 0u) {
        out->icon_name = dup_bytes((const char *)vals[4], vlens[4]);
        if (!out->icon_name) goto oom;
    }

    size_t total_args = arg_count + 1u;
    out->argv = (char **)calloc(total_args + 1u, sizeof(char *));
    if (!out->argv) goto oom;
    out->argv[0] = dup_bytes((const char *)vals[5], vlens[5]);
    if (!out->argv[0]) goto oom;
    for (size_t i = 0; i < arg_count; i++) {
        out->argv[i + 1u] = dup_bytes((const char *)arg_vals[i], arg_lens[i]);
        if (!out->argv[i + 1u]) goto oom;
    }
    out->argv[total_args] = NULL;
    out->pub.name = out->name;
    out->pub.keywords = out->keywords;
    out->pub.role = out->role;
    out->pub.argv = out->argv;
    gfx_icon_id_t icon = GFX_ICON_APPS;
    if (out->icon_name) {
        (void)gfx_icon_from_name(out->icon_name, &icon);
    }
    out->pub.icon = icon;
    out->pub.argb = NULL;
    return 0;

oom:
    free_entry_owned(out);
    return -1;
}

/* Returns 0 on success (argb possibly NULL), -1 on allocation failure. */
static int load_custom_icon(const char *directory, const char *id,
                            uint32_t **out_argb)
{
    *out_argb = NULL;
    char path[1024];
    int n = snprintf(path, sizeof(path), "%s/icons/%s.argb", directory, id);
    if (n <= 0 || (size_t)n >= sizeof(path)) {
        return 0;
    }
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode) ||
        (uint64_t)st.st_size != 4096u) {
        return 0;
    }
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        return 0;
    }
    uint8_t raw[4096];
    size_t got = 0u;
    while (got < sizeof(raw)) {
        ssize_t r = read(fd, raw + got, sizeof(raw) - got);
        if (r < 0) {
            if (errno == EINTR) continue;
            close(fd);
            return 0;
        }
        if (r == 0) {
            break;
        }
        got += (size_t)r;
    }
    close(fd);
    if (got != sizeof(raw)) {
        return 0;
    }
    uint32_t *pixels = (uint32_t *)malloc(1024u * sizeof(uint32_t));
    if (!pixels) {
        return -1;
    }
    for (size_t i = 0; i < 1024u; i++) {
        const uint8_t *p = &raw[i * 4u];
        pixels[i] = (uint32_t)p[0] |
                    ((uint32_t)p[1] << 8) |
                    ((uint32_t)p[2] << 16) |
                    ((uint32_t)p[3] << 24);
    }
    *out_argb = pixels;
    return 0;
}

static int role_index(const char *role)
{
    if (!role) return -1;
    for (size_t i = 0; i < APP_ROLE_COUNT; i++) {
        if (strcmp(role, s_role_names[i]) == 0) {
            return (int)i;
        }
    }
    return -1;
}

static void parse_config_text(app_policy_t *p, const char *text, size_t len)
{
    size_t pos = 0u;
    while (pos < len) {
        size_t start = pos;
        while (pos < len && text[pos] != '\n') {
            pos++;
        }
        size_t line_len = pos - start;
        if (pos < len) {
            pos++;
        }
        if (line_len == 0u || text[start] == '#') {
            continue;
        }
        const char *eq = memchr(text + start, '=', line_len);
        if (!eq) {
            continue;
        }
        size_t key_len = (size_t)(eq - (text + start));
        const char *key = text + start;
        const char *val = eq + 1u;
        size_t val_len = line_len - key_len - 1u;

        int form = -1;
        if (key_matches((const uint8_t *)key, key_len, "PinDesktop")) form = 0;
        else if (key_matches((const uint8_t *)key, key_len, "PinCompact")) form = 1;
        else if (key_matches((const uint8_t *)key, key_len, "PinMobile")) form = 2;

        if (form >= 0) {
            p->pin_count[form] = 0u;
            size_t t = 0u;
            while (t <= val_len) {
                size_t tstart = t;
                while (t < val_len && val[t] != ';') {
                    t++;
                }
                size_t tok_len = t - tstart;
                if (tok_len > 0u && id_valid_bytes(val + tstart, tok_len)) {
                    if (p->pin_count[form] < APP_CATALOG_MAX_PINS) {
                        size_t idx = p->pin_count[form]++;
                        memcpy(p->pin_ids[form][idx], val + tstart, tok_len);
                        p->pin_ids[form][idx][tok_len] = '\0';
                    }
                }
                if (t == val_len) {
                    break;
                }
                t++; /* skip ';' */
            }
            continue;
        }

        static const char prefix[] = "Default.";
        size_t plen = sizeof(prefix) - 1u;
        if (key_len > plen && memcmp(key, prefix, plen) == 0) {
            char role_buf[32];
            size_t rlen = key_len - plen;
            int ridx = -1;
            if (rlen < sizeof(role_buf)) {
                memcpy(role_buf, key + plen, rlen);
                role_buf[rlen] = '\0';
                ridx = role_index(role_buf);
            }
            if (ridx >= 0) {
                if (val_len > 0u && val_len < WM_APP_ID_MAX &&
                    id_valid_bytes(val, val_len)) {
                    memcpy(p->default_ids[ridx], val, val_len);
                    p->default_ids[ridx][val_len] = '\0';
                } else {
                    p->default_ids[ridx][0] = '\0';
                }
            }
        }
    }
}

static void read_config_into_policy(app_policy_t *p, const char *path)
{
    uint8_t buf[APP_CONFIG_MAX_BYTES];
    size_t len = 0u;
    if (read_capped_file(path, buf, sizeof(buf), &len) != 0) {
        return;
    }
    if (len == 0u) {
        return;
    }
    parse_config_text(p, (const char *)buf, len);
}

static const app_entry_t *find_entry(const app_catalog_t *catalog, const char *id)
{
    if (!catalog || !id || id[0] == '\0') {
        return NULL;
    }
    for (size_t i = 0; i < catalog->count; i++) {
        if (strcmp(catalog->entries[i].pub.id, id) == 0) {
            return &catalog->entries[i].pub;
        }
    }
    return NULL;
}

const app_entry_t *app_catalog_find(const app_catalog_t *catalog, const char *id)
{
    return find_entry(catalog, id);
}

static bool str_contains_ci(const char *haystack, const char *needle)
{
    if (!haystack || !needle) return false;
    size_t nlen = strlen(needle);
    if (nlen == 0u) return true;
    size_t hlen = strlen(haystack);
    if (nlen > hlen) return false;
    for (size_t i = 0; i + nlen <= hlen; i++) {
        size_t j = 0u;
        while (j < nlen) {
            char a = haystack[i + j];
            char b = needle[j];
            if (a >= 'A' && a <= 'Z') a = (char)(a + ('a' - 'A'));
            if (b >= 'A' && b <= 'Z') b = (char)(b + ('a' - 'A'));
            if (a != b) break;
            j++;
        }
        if (j == nlen) return true;
    }
    return false;
}

static bool filter_matches(const app_entry_t *e, const char *query, const char *role)
{
    if (role && role[0] != '\0') {
        if (!e->role || strcmp(e->role, role) != 0) {
            return false;
        }
    }
    if (query && query[0] != '\0') {
        if (!str_contains_ci(e->name, query) && !str_contains_ci(e->keywords, query)) {
            return false;
        }
    }
    return true;
}

static bool policy_has_pin(const app_policy_t *p, uint32_t form, const char *id)
{
    if (form >= 3u) return false;
    for (size_t i = 0; i < p->pin_count[form]; i++) {
        if (strcmp(p->pin_ids[form][i], id) == 0) {
            return true;
        }
    }
    return false;
}

static bool pin_token_seen_earlier(const app_policy_t *p, uint32_t form,
                                   size_t at, const char *id)
{
    for (size_t i = 0; i < at; i++) {
        if (strcmp(p->pin_ids[form][i], id) == 0) {
            return true;
        }
    }
    return false;
}

static void emit_entry(const app_entry_t *e, const app_entry_t **out,
                       size_t capacity, size_t *count)
{
    if (out && *count < capacity) {
        out[*count] = e;
    }
    (*count)++;
}

static size_t catalog_pinned_internal(const app_catalog_t *catalog, uint32_t form,
                                      const app_entry_t **out, size_t capacity)
{
    if (!catalog || form >= 3u) {
        return 0u;
    }
    size_t count = 0u;
    const app_policy_t *p = &catalog->policy;
    for (size_t i = 0; i < p->pin_count[form]; i++) {
        const char *id = p->pin_ids[form][i];
        if (pin_token_seen_earlier(p, form, i, id)) {
            continue;
        }
        const app_entry_t *e = find_entry(catalog, id);
        if (!e) {
            continue;
        }
        emit_entry(e, out, capacity, &count);
    }
    return count;
}

size_t app_catalog_pinned(const app_catalog_t *catalog, uint32_t form,
                          const app_entry_t **out, size_t capacity)
{
    return catalog_pinned_internal(catalog, form, out, capacity);
}

size_t app_catalog_filter(const app_catalog_t *catalog, const char *query,
                          const char *role, uint32_t form,
                          const app_entry_t **out, size_t capacity)
{
    if (!catalog) {
        return 0u;
    }
    size_t count = 0u;
    if (form < 3u) {
        const app_policy_t *p = &catalog->policy;
        for (size_t i = 0; i < p->pin_count[form]; i++) {
            const char *id = p->pin_ids[form][i];
            if (pin_token_seen_earlier(p, form, i, id)) {
                continue;
            }
            const app_entry_t *e = find_entry(catalog, id);
            if (e && filter_matches(e, query, role)) {
                emit_entry(e, out, capacity, &count);
            }
        }
    }
    for (size_t i = 0; i < catalog->count; i++) {
        const app_entry_t *e = &catalog->entries[i].pub;
        if (form < 3u && policy_has_pin(&catalog->policy, form, e->id)) {
            continue;
        }
        if (filter_matches(e, query, role)) {
            emit_entry(e, out, capacity, &count);
        }
    }
    return count;
}

const app_entry_t *app_catalog_default(const app_catalog_t *catalog, const char *role)
{
    if (!catalog || !role || role[0] == '\0') {
        return NULL;
    }
    int ridx = role_index(role);
    if (ridx < 0) {
        return NULL;
    }
    const app_policy_t *p = &catalog->policy;
    if (p->default_ids[ridx][0] != '\0') {
        const app_entry_t *e = find_entry(catalog, p->default_ids[ridx]);
        if (e && e->role && strcmp(e->role, role) == 0) {
            return e;
        }
    }
    const app_entry_t *only = NULL;
    size_t matches = 0u;
    for (size_t i = 0; i < catalog->count; i++) {
        const app_entry_t *e = &catalog->entries[i].pub;
        if (e->role && strcmp(e->role, role) == 0) {
            only = e;
            matches++;
        }
    }
    return (matches == 1u) ? only : NULL;
}

static int entry_cmp(const void *a, const void *b)
{
    const app_entry_owned_t *ea = (const app_entry_owned_t *)a;
    const app_entry_owned_t *eb = (const app_entry_owned_t *)b;
    return strcmp(ea->pub.id, eb->pub.id);
}

static int append_owned(app_catalog_t *cat, app_entry_owned_t *e)
{
    if (cat->count == cat->capacity) {
        size_t new_cap = cat->capacity ? cat->capacity * 2u : 8u;
        app_entry_owned_t *grown = (app_entry_owned_t *)realloc(
            cat->entries, new_cap * sizeof(app_entry_owned_t));
        if (!grown) {
            return -1;
        }
        cat->entries = grown;
        cat->capacity = new_cap;
    }
    cat->entries[cat->count++] = *e;
    memset(e, 0, sizeof(*e));
    return 0;
}

static void destroy_entries(app_entry_owned_t *entries, size_t count)
{
    if (!entries) return;
    for (size_t i = 0; i < count; i++) {
        free_entry_owned(&entries[i]);
    }
    free(entries);
}

app_catalog_t *app_catalog_create(void)
{
    app_catalog_t *catalog = (app_catalog_t *)calloc(1, sizeof(*catalog));
    if (!catalog) {
        return NULL;
    }
    policy_set_builtin_defaults(&catalog->policy);
    return catalog;
}

void app_catalog_destroy(app_catalog_t *catalog)
{
    if (!catalog) {
        return;
    }
    destroy_entries(catalog->entries, catalog->count);
    free(catalog);
}

int app_catalog_refresh(app_catalog_t *catalog, const char *directory,
                        const char *user_config)
{
    if (!catalog) {
        return -1;
    }
    app_catalog_t next;
    memset(&next, 0, sizeof(next));
    policy_set_builtin_defaults(&next.policy);

    if (directory && directory[0] != '\0') {
        char defaults_path[1024];
        int n = snprintf(defaults_path, sizeof(defaults_path), "%s/defaults.conf",
                         directory);
        if (n > 0 && (size_t)n < sizeof(defaults_path)) {
            read_config_into_policy(&next.policy, defaults_path);
        }
    }
    if (user_config && user_config[0] == '/') {
        read_config_into_policy(&next.policy, user_config);
    }

    DIR *dir = NULL;
    if (directory && directory[0] != '\0') {
        dir = opendir(directory);
        if (!dir && errno != ENOENT) {
            destroy_entries(next.entries, next.count);
            return -1;
        }
    }
    if (dir) {
        for (;;) {
            errno = 0;
            struct dirent *de = readdir(dir);
            if (!de) {
                if (errno != 0) {
                    closedir(dir);
                    destroy_entries(next.entries, next.count);
                    return -1;
                }
                break;
            }
            const char *name = de->d_name;
            size_t name_len = strlen(name);
            if (name_len <= 4u || strcmp(name + name_len - 4u, ".app") != 0) {
                continue;
            }
            size_t id_len = name_len - 4u;
            if (!id_valid_bytes(name, id_len)) {
                continue;
            }
            char id[WM_APP_ID_MAX];
            memcpy(id, name, id_len);
            id[id_len] = '\0';

            char path[1024];
            int pn = snprintf(path, sizeof(path), "%s/%s", directory, name);
            if (pn <= 0 || (size_t)pn >= sizeof(path)) {
                continue;
            }
            struct stat st;
            if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) {
                continue;
            }
            app_entry_owned_t entry;
            int prc = parse_descriptor(path, id, &entry);
            if (prc == -1) {
                closedir(dir);
                destroy_entries(next.entries, next.count);
                return -1;
            }
            if (prc != 0) {
                continue;
            }
            struct stat est;
            if (stat(entry.argv[0], &est) != 0 || !S_ISREG(est.st_mode) ||
                (est.st_mode & S_IXUGO) == 0u) {
                free_entry_owned(&entry);
                continue;
            }
            uint32_t *argb = NULL;
            if (load_custom_icon(directory, id, &argb) != 0) {
                free_entry_owned(&entry);
                closedir(dir);
                destroy_entries(next.entries, next.count);
                return -1;
            }
            entry.argb = argb;
            entry.pub.argb = argb;
            if (append_owned(&next, &entry) != 0) {
                free_entry_owned(&entry);
                closedir(dir);
                destroy_entries(next.entries, next.count);
                return -1;
            }
        }
        closedir(dir);
    }

    if (next.count > 1u) {
        qsort(next.entries, next.count, sizeof(next.entries[0]), entry_cmp);
    }

    destroy_entries(catalog->entries, catalog->count);
    *catalog = next;
    return 0;
}
