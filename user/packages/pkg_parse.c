#include "pkg_parse.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void copy_slice(char *dst, size_t cap, const char *src, size_t len) {
    if (!dst || cap == 0u) return;
    if (len >= cap) len = cap - 1u;
    if (len > 0u) memcpy(dst, src, len);
    dst[len] = '\0';
}

static bool contains_icase(const char *hay, const char *needle) {
    if (!needle || !needle[0]) return true;
    if (!hay || !hay[0]) return false;
    size_t nlen = strlen(needle);
    size_t hlen = strlen(hay);
    if (nlen > hlen) return false;
    for (size_t i = 0; i + nlen <= hlen; i++) {
        bool ok = true;
        for (size_t j = 0; j < nlen; j++) {
            if (tolower((unsigned char)hay[i + j]) != tolower((unsigned char)needle[j])) {
                ok = false;
                break;
            }
        }
        if (ok) return true;
    }
    return false;
}

void pkg_list_clear(pkg_list_t *list) {
    if (!list) return;
    memset(list, 0, sizeof(*list));
}

bool pkg_parse_list_line(const char *line, pkg_item_t *out) {
    if (!line || !out) return false;
    memset(out, 0, sizeof(*out));

    /* Trim leading whitespace */
    while (*line == ' ' || *line == '\t') line++;
    if (*line == '\0' || *line == '\n' || *line == '\r') return false;

    /* Find status bracket '[' */
    const char *lbr = strrchr(line, '[');
    const char *rbr = lbr ? strchr(lbr, ']') : NULL;
    if (!lbr || !rbr || rbr <= lbr + 1) return false;

    /* Extract first 3 whitespace-separated tokens before '[' */
    const char *p = line;
    const char *toks[3] = {NULL, NULL, NULL};
    size_t tlens[3] = {0u, 0u, 0u};
    for (int t = 0; t < 3; t++) {
        while (p < lbr && (*p == ' ' || *p == '\t')) p++;
        if (p >= lbr) return false;
        toks[t] = p;
        while (p < lbr && *p != ' ' && *p != '\t') p++;
        tlens[t] = (size_t)(p - toks[t]);
        if (tlens[t] == 0u) return false;
    }

    copy_slice(out->name, sizeof(out->name), toks[0], tlens[0]);
    copy_slice(out->version, sizeof(out->version), toks[1], tlens[1]);
    copy_slice(out->type, sizeof(out->type), toks[2], tlens[2]);

    /* Parse bracket tag: [available], [installed], [upgradable: old -> new] */
    const char *tag = lbr + 1;
    size_t tag_len = (size_t)(rbr - tag);
    if (tag_len == 9u && strncmp(tag, "available", 9u) == 0) {
        out->status = PKG_STATUS_AVAILABLE;
        return true;
    }
    if (tag_len == 9u && strncmp(tag, "installed", 9u) == 0) {
        out->status = PKG_STATUS_INSTALLED;
        return true;
    }
    if (tag_len > 11u && strncmp(tag, "upgradable:", 11u) == 0) {
        out->status = PKG_STATUS_UPGRADABLE;
        const char *arrow = strstr(tag + 11, "->");
        if (arrow && arrow + 2 < rbr) {
            const char *nv = arrow + 2;
            while (nv < rbr && (*nv == ' ' || *nv == '\t')) nv++;
            const char *ne = rbr;
            while (ne > nv && (ne[-1] == ' ' || ne[-1] == '\t')) ne--;
            copy_slice(out->avail_version, sizeof(out->avail_version), nv, (size_t)(ne - nv));
        }
        return true;
    }
    return false;
}

void pkg_parse_list_text(const char *text, pkg_list_t *out) {
    if (!out) return;
    pkg_list_clear(out);
    if (!text) return;

    const char *p = text;
    while (*p && out->count < PKG_MAX_ITEMS) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        char line[512];
        if (len >= sizeof(line)) len = sizeof(line) - 1u;
        memcpy(line, p, len);
        line[len] = '\0';
        if (len > 0u && line[len - 1u] == '\r') line[len - 1u] = '\0';

        pkg_item_t item;
        if (pkg_parse_list_line(line, &item)) {
            out->items[out->count++] = item;
            if (item.status == PKG_STATUS_INSTALLED) {
                out->installed_count++;
            } else if (item.status == PKG_STATUS_UPGRADABLE) {
                out->upgradable_count++;
                out->installed_count++;
            } else {
                out->available_count++;
            }
        }
        if (!nl) break;
        p = nl + 1;
    }
}

void pkg_file_list_clear(pkg_file_list_t *fl) {
    if (!fl) return;
    memset(fl, 0, sizeof(*fl));
}

bool pkg_parse_files_line(const char *line, pkg_file_entry_t *out) {
    if (!line || !out) return false;
    memset(out, 0, sizeof(*out));

    /* 9 tab-separated columns:
     * file\t<part>\t<path>\t<owner>\t<mode>\t<sha256>\t<size>\t<baseline>\t<disp>
     * symlink\t<part>\t<path>\t<owner>\t<target>\t-\t0\t-\t<disp>
     */
    const char *cols[9];
    size_t clens[9];
    const char *p = line;
    for (int c = 0; c < 9; c++) {
        cols[c] = p;
        const char *tab = strchr(p, '\t');
        if (c < 8) {
            if (!tab) return false;
            clens[c] = (size_t)(tab - p);
            p = tab + 1;
        } else {
            size_t rem = strlen(p);
            while (rem > 0u && (p[rem - 1u] == '\n' || p[rem - 1u] == '\r')) rem--;
            clens[c] = rem;
        }
    }

    if (clens[0] == 4u && strncmp(cols[0], "file", 4u) == 0) {
        out->kind = PKG_FILE_REGULAR;
    } else if (clens[0] == 7u && strncmp(cols[0], "symlink", 7u) == 0) {
        out->kind = PKG_FILE_SYMLINK;
    } else {
        return false;
    }

    copy_slice(out->path, sizeof(out->path), cols[2], clens[2]);
    copy_slice(out->mode_or_target, sizeof(out->mode_or_target), cols[4], clens[4]);
    copy_slice(out->disp, sizeof(out->disp), cols[8], clens[8]);

    char sz_buf[32];
    copy_slice(sz_buf, sizeof(sz_buf), cols[6], clens[6]);
    if (sz_buf[0] == '\0' || sz_buf[0] == '-' || isspace((unsigned char)sz_buf[0])) {
        return false;
    }
    errno = 0;
    char *endptr = NULL;
    unsigned long long sz = strtoull(sz_buf, &endptr, 10);
    if (errno != 0 || !endptr || *endptr != '\0') {
        return false;
    }
    out->size = (uint64_t)sz;
    return out->path[0] != '\0';
}

void pkg_parse_files_text(const char *text, pkg_file_list_t *out) {
    if (!out) return;
    pkg_file_list_clear(out);
    if (!text) return;

    const char *p = text;
    while (*p && out->count < PKG_MAX_FILES) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        char line[512];
        if (len >= sizeof(line)) len = sizeof(line) - 1u;
        memcpy(line, p, len);
        line[len] = '\0';
        if (len > 0u && line[len - 1u] == '\r') line[len - 1u] = '\0';

        pkg_file_entry_t e;
        if (pkg_parse_files_line(line, &e)) {
            out->entries[out->count++] = e;
        }
        if (!nl) break;
        p = nl + 1;
    }
}

void pkg_verify_summary_reset(pkg_verify_summary_t *sum) {
    if (!sum) return;
    memset(sum, 0, sizeof(*sum));
}

pkg_verify_tag_t pkg_parse_verify_line(const char *line) {
    if (!line || !*line) return PKG_VERIFY_TAG_UNKNOWN;
    const char *tab = strchr(line, '\t');
    if (!tab || tab == line) return PKG_VERIFY_TAG_UNKNOWN;
    size_t len = (size_t)(tab - line);

    static const struct {
        const char *name;
        pkg_verify_tag_t tag;
    } k_tags[] = {
        { "missing",         PKG_VERIFY_TAG_MISSING },
        { "type-mismatch",   PKG_VERIFY_TAG_TYPE_MISMATCH },
        { "unreadable",      PKG_VERIFY_TAG_UNREADABLE },
        { "modified",        PKG_VERIFY_TAG_MODIFIED },
        { "mode-mismatch",   PKG_VERIFY_TAG_MODE_MISMATCH },
        { "modified-config", PKG_VERIFY_TAG_MODIFIED_CONFIG },
        { "missing-list",    PKG_VERIFY_TAG_MISSING_LIST },
        { "invalid-list",    PKG_VERIFY_TAG_INVALID_LIST },
        { "untrusted-list",  PKG_VERIFY_TAG_UNTRUSTED_LIST },
    };

    for (size_t i = 0; i < sizeof(k_tags) / sizeof(k_tags[0]); i++) {
        if (strlen(k_tags[i].name) == len && strncmp(line, k_tags[i].name, len) == 0) {
            return k_tags[i].tag;
        }
    }
    return PKG_VERIFY_TAG_UNKNOWN;
}

void pkg_parse_verify_text(const char *text, pkg_verify_summary_t *sum) {
    if (!sum) return;
    pkg_verify_summary_reset(sum);
    if (!text) return;

    const char *p = text;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        char line[512];
        if (len >= sizeof(line)) len = sizeof(line) - 1u;
        memcpy(line, p, len);
        line[len] = '\0';
        if (len > 0u && line[len - 1u] == '\r') line[len - 1u] = '\0';
        pkg_verify_tag_t tag = pkg_parse_verify_line(line);
        if (tag != PKG_VERIFY_TAG_UNKNOWN && tag < PKG_VERIFY_TAG_COUNT) {
            sum->by_tag[tag]++;
            sum->total++;
        }
        if (!nl) break;
        p = nl + 1;
    }
}

bool pkg_item_matches_filter(const pkg_item_t *item, pkg_filter_t filter,
                             const char *query) {
    if (!item) return false;
    switch (filter) {
    case PKG_FILTER_ALL:
        break;
    case PKG_FILTER_INSTALLED:
        if (item->status != PKG_STATUS_INSTALLED && item->status != PKG_STATUS_UPGRADABLE) {
            return false;
        }
        break;
    case PKG_FILTER_UPGRADABLE:
        if (item->status != PKG_STATUS_UPGRADABLE) return false;
        break;
    case PKG_FILTER_AVAILABLE:
        if (item->status != PKG_STATUS_AVAILABLE) return false;
        break;
    default:
        break;
    }
    if (query && query[0]) {
        return contains_icase(item->name, query) ||
               contains_icase(item->type, query) ||
               contains_icase(item->version, query);
    }
    return true;
}

const char *pkg_exit_code_message(int exit_code) {
    switch (exit_code) {
    case PKG_OSPKG_OK:
        return "Completed";
    case PKG_OSPKG_ERR_IO:
        return "I/O or network error (code 1)";
    case PKG_OSPKG_ERR_VERIFY:
        return "Verification or manifest error (code 2)";
    case PKG_OSPKG_ERR_LOCK:
        return "Package manager busy (lock held, code 3)";
    case PKG_OSPKG_ERR_RECOVER:
        return "Incomplete transaction; run 'ospkg recover' (code 4)";
    default:
        return "ospkg failed";
    }
}

void pkg_format_size(uint64_t bytes, char *buf, size_t cap) {
    if (!buf || cap == 0u) return;
    if (bytes < 1024ULL) {
        snprintf(buf, cap, "%llu B", (unsigned long long)bytes);
    } else if (bytes < 1024ULL * 1024ULL) {
        snprintf(buf, cap, "%llu.%u KiB",
                 (unsigned long long)(bytes / 1024ULL),
                 (unsigned)((bytes % 1024ULL) * 10ULL / 1024ULL));
    } else {
        snprintf(buf, cap, "%llu.%u MiB",
                 (unsigned long long)(bytes / (1024ULL * 1024ULL)),
                 (unsigned)((bytes % (1024ULL * 1024ULL)) * 10ULL / (1024ULL * 1024ULL)));
    }
}
