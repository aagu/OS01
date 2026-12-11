// lsblk — list block devices from /proc/block and /proc/mounts
//
// Options:
//   -a         include non-present devices
//   -b         print SIZE in bytes rather than human-readable units
//   -f         output info about filesystems (NAME, FSTYPE, MOUNTPOINT)
//   -i         use ASCII characters for tree formatting
//   -l         use list format output (no tree)
//   -n         do not print a header line
//   -o <cols>  comma-separated columns (NAME,SIZE,RO,TYPE,FSTYPE,MOUNTPOINT,SECSZ,SECTORS)
//   -h         display this help and exit

#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define PROC_BLOCK_PATH   "/proc/block"
#define PROC_MOUNTS_PATH  "/proc/mounts"
#define LSBLK_MAX_DEVS    64
#define LSBLK_MAX_MOUNTS  64
#define LSBLK_MAX_COLS    16
#define LSBLK_MAX_FILTERS 16
#define LSBLK_BUF_CAP     8192

enum lsblk_col_id {
    COL_NAME = 0,
    COL_SIZE,
    COL_RO,
    COL_TYPE,
    COL_FSTYPE,
    COL_MOUNTPOINT,
    COL_SECSZ,
    COL_SECTORS,
};

struct lsblk_dev {
    char     name[32];
    char     kind[16];
    char     parent[32];
    uint32_t sector_size;
    uint64_t sector_count;
    uint8_t  ro;
    uint8_t  present;
    char     fstype[32];
    char     mountpoint[256];
};

struct lsblk_mount {
    char dev_name[32];
    char mountpoint[256];
    char fstype[32];
};

struct lsblk_row {
    char cells[LSBLK_MAX_COLS][288];
};

struct lsblk_opts {
    bool show_all;
    bool bytes;
    bool fs_mode;
    bool ascii;
    bool list_mode;
    bool no_header;
    enum lsblk_col_id cols[LSBLK_MAX_COLS];
    size_t ncol;
    const char *filters[LSBLK_MAX_FILTERS];
    size_t nfilters;
};

static const struct {
    const char *name;
    enum lsblk_col_id id;
    bool right_align;
} kColTable[] = {
    { "NAME",       COL_NAME,       false },
    { "SIZE",       COL_SIZE,       true  },
    { "RO",         COL_RO,         true  },
    { "TYPE",       COL_TYPE,       false },
    { "FSTYPE",     COL_FSTYPE,     false },
    { "MOUNTPOINT", COL_MOUNTPOINT, false },
    { "SECSZ",      COL_SECSZ,      true  },
    { "SECTORS",    COL_SECTORS,    true  },
};

static int read_text_file(const char *path, char *buf, size_t cap)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return -1;
    size_t off = 0;
    while (off + 1 < cap) {
        ssize_t n = read(fd, buf + off, cap - 1 - off);
        if (n < 0) {
            close(fd);
            return -1;
        }
        if (n == 0)
            break;
        off += (size_t)n;
    }
    close(fd);
    buf[off] = '\0';
    return (int)off;
}

static size_t utf8_display_width(const char *s)
{
    size_t w = 0;
    for (; *s; s++) {
        if (((unsigned char)*s & 0xc0u) != 0x80u)
            w++;
    }
    return w;
}

static const char *strip_dev_prefix(const char *s)
{
    if (strncmp(s, "/dev/", 5) == 0)
        return s + 5;
    return s;
}

int lsblk_format_size(uint64_t bytes, bool raw_bytes, char *out, size_t outsz)
{
    if (!out || outsz == 0)
        return -1;
    if (raw_bytes)
        return snprintf(out, outsz, "%llu", (unsigned long long)bytes);

    static const char units[] = { 'B', 'K', 'M', 'G', 'T', 'P' };
    size_t u = 0;
    uint64_t rem = 0;
    uint64_t val = bytes;
    while (val >= 1024 && u + 1 < sizeof(units)) {
        rem = val % 1024;
        val /= 1024;
        u++;
    }
    if (u == 0 || val >= 10) {
        return snprintf(out, outsz, "%llu%c", (unsigned long long)val, units[u]);
    }
    uint64_t tenths = (rem * 10 + 512) / 1024;
    if (tenths >= 10) {
        val += 1;
        tenths = 0;
        return snprintf(out, outsz, "%llu%c", (unsigned long long)val, units[u]);
    }
    if (tenths == 0)
        return snprintf(out, outsz, "%llu%c", (unsigned long long)val, units[u]);
    return snprintf(out, outsz, "%llu.%llu%c",
                    (unsigned long long)val, (unsigned long long)tenths, units[u]);
}

int lsblk_parse_mounts_text(const char *text, struct lsblk_mount *mounts, size_t max_mounts)
{
    if (!text || !mounts || max_mounts == 0)
        return 0;
    size_t count = 0;
    const char *p = text;
    while (*p && count < max_mounts) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        if (len > 0 && p[0] != '#') {
            char line[384];
            if (len >= sizeof(line))
                len = sizeof(line) - 1;
            memcpy(line, p, len);
            line[len] = '\0';

            char src[128], tgt[256], fst[32];
            if (sscanf(line, "%127s %255s %31s", src, tgt, fst) == 3) {
                const char *dev = strip_dev_prefix(src);
                if (strncmp(src, "/dev/", 5) == 0 && dev[0] != '\0') {
                    struct lsblk_mount *m = &mounts[count++];
                    snprintf(m->dev_name, sizeof(m->dev_name), "%s", dev);
                    snprintf(m->mountpoint, sizeof(m->mountpoint), "%s", tgt);
                    snprintf(m->fstype, sizeof(m->fstype), "%s", fst);
                }
            }
        }
        if (!eol)
            break;
        p = eol + 1;
    }
    return (int)count;
}

int lsblk_parse_block_text(const char *text, struct lsblk_dev *devs, size_t max_devs)
{
    if (!text || !devs || max_devs == 0)
        return 0;
    size_t count = 0;
    const char *p = text;
    while (*p && count < max_devs) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        if (len > 0 && p[0] != '#') {
            char line[256];
            if (len >= sizeof(line))
                len = sizeof(line) - 1;
            memcpy(line, p, len);
            line[len] = '\0';

            char name[32], kind[16], parent[32];
            unsigned sec_sz = 0, ro = 0, present = 0;
            unsigned long long sec_cnt = 0;
            if (sscanf(line, "%31s %15s %31s %u %llu %u %u",
                       name, kind, parent, &sec_sz, &sec_cnt, &ro, &present) == 7) {
                struct lsblk_dev *d = &devs[count++];
                memset(d, 0, sizeof(*d));
                snprintf(d->name, sizeof(d->name), "%s", name);
                snprintf(d->kind, sizeof(d->kind), "%s", kind);
                if (strcmp(parent, "-") != 0)
                    snprintf(d->parent, sizeof(d->parent), "%s", parent);
                d->sector_size = (uint32_t)sec_sz;
                d->sector_count = (uint64_t)sec_cnt;
                d->ro = (uint8_t)(ro ? 1 : 0);
                d->present = (uint8_t)(present ? 1 : 0);
            }
        }
        if (!eol)
            break;
        p = eol + 1;
    }
    return (int)count;
}

static void attach_mounts(struct lsblk_dev *devs, size_t ndevs,
                          const struct lsblk_mount *mounts, size_t nmounts)
{
    for (size_t i = 0; i < ndevs; i++) {
        for (size_t j = 0; j < nmounts; j++) {
            if (strcmp(devs[i].name, mounts[j].dev_name) == 0) {
                snprintf(devs[i].fstype, sizeof(devs[i].fstype), "%s", mounts[j].fstype);
                snprintf(devs[i].mountpoint, sizeof(devs[i].mountpoint), "%s", mounts[j].mountpoint);
                break;
            }
        }
    }
}

static bool dev_matches_filters(const struct lsblk_dev *d, const struct lsblk_opts *opts)
{
    if (opts->nfilters == 0)
        return true;
    for (size_t i = 0; i < opts->nfilters; i++) {
        const char *f = strip_dev_prefix(opts->filters[i]);
        if (strcmp(d->name, f) == 0)
            return true;
    }
    return false;
}

static void format_cell(const struct lsblk_dev *d, enum lsblk_col_id col,
                        const char *tree_prefix, const struct lsblk_opts *opts,
                        char *out, size_t outsz)
{
    uint64_t bytes = d->sector_count * (uint64_t)d->sector_size;
    switch (col) {
    case COL_NAME:
        snprintf(out, outsz, "%s%s", tree_prefix ? tree_prefix : "", d->name);
        break;
    case COL_SIZE:
        lsblk_format_size(bytes, opts->bytes, out, outsz);
        break;
    case COL_RO:
        snprintf(out, outsz, "%u", (unsigned)d->ro);
        break;
    case COL_TYPE:
        snprintf(out, outsz, "%s", d->kind);
        break;
    case COL_FSTYPE:
        snprintf(out, outsz, "%s", d->fstype);
        break;
    case COL_MOUNTPOINT:
        snprintf(out, outsz, "%s", d->mountpoint);
        break;
    case COL_SECSZ:
        snprintf(out, outsz, "%u", (unsigned)d->sector_size);
        break;
    case COL_SECTORS:
        snprintf(out, outsz, "%llu", (unsigned long long)d->sector_count);
        break;
    }
}

static int parse_columns(const char *spec, enum lsblk_col_id *cols, size_t *ncol)
{
    if (!spec || !*spec)
        return -1;
    char tmp[256];
    snprintf(tmp, sizeof(tmp), "%s", spec);

    size_t n = 0;
    char *tok = tmp;
    while (tok && *tok) {
        char *comma = strchr(tok, ',');
        if (comma)
            *comma = '\0';
        bool found = false;
        for (size_t i = 0; i < sizeof(kColTable) / sizeof(kColTable[0]); i++) {
            if (strcmp(tok, kColTable[i].name) == 0) {
                if (n >= LSBLK_MAX_COLS)
                    return -1;
                cols[n++] = kColTable[i].id;
                found = true;
                break;
            }
        }
        if (!found)
            return -1;
        tok = comma ? (comma + 1) : NULL;
    }
    if (n == 0)
        return -1;
    *ncol = n;
    return 0;
}

static void emit_row(const struct lsblk_dev *d, const char *prefix,
                     const struct lsblk_opts *opts, struct lsblk_row *rows,
                     size_t *nrows, size_t max_rows)
{
    if (*nrows >= max_rows)
        return;
    struct lsblk_row *r = &rows[(*nrows)++];
    for (size_t c = 0; c < opts->ncol; c++) {
        format_cell(d, opts->cols[c], prefix, opts, r->cells[c], sizeof(r->cells[c]));
    }
}

int lsblk_render_buf(const struct lsblk_dev *devs, size_t ndevs,
                     const struct lsblk_opts *opts, char *out, size_t outsz)
{
    if (!opts || !out || outsz == 0)
        return -1;
    out[0] = '\0';

    struct lsblk_row *rows = calloc(LSBLK_MAX_DEVS, sizeof(*rows));
    if (!rows)
        return -1;
    size_t nrows = 0;

    if (opts->list_mode || opts->nfilters > 0) {
        for (size_t i = 0; i < ndevs; i++) {
            if (!opts->show_all && !devs[i].present)
                continue;
            if (!dev_matches_filters(&devs[i], opts))
                continue;
            emit_row(&devs[i], "", opts, rows, &nrows, LSBLK_MAX_DEVS);
        }
    } else {
        const char *mid = opts->ascii ? "|-" : "\xe2\x94\x9c\xe2\x94\x80";
        const char *end = opts->ascii ? "`-" : "\xe2\x94\x94\xe2\x94\x80";

        bool used[LSBLK_MAX_DEVS];
        memset(used, 0, sizeof(used));

        for (size_t i = 0; i < ndevs; i++) {
            if (!opts->show_all && !devs[i].present)
                continue;
            if (devs[i].parent[0] != '\0')
                continue;
            used[i] = true;
            emit_row(&devs[i], "", opts, rows, &nrows, LSBLK_MAX_DEVS);

            size_t child_idx[LSBLK_MAX_DEVS];
            size_t nchildren = 0;
            for (size_t j = 0; j < ndevs; j++) {
                if (!opts->show_all && !devs[j].present)
                    continue;
                if (strcmp(devs[j].parent, devs[i].name) == 0) {
                    child_idx[nchildren++] = j;
                    used[j] = true;
                }
            }
            for (size_t c = 0; c < nchildren; c++) {
                const char *pfx = (c + 1 == nchildren) ? end : mid;
                emit_row(&devs[child_idx[c]], pfx, opts, rows, &nrows, LSBLK_MAX_DEVS);
            }
        }

        for (size_t i = 0; i < ndevs; i++) {
            if (used[i])
                continue;
            if (!opts->show_all && !devs[i].present)
                continue;
            emit_row(&devs[i], "", opts, rows, &nrows, LSBLK_MAX_DEVS);
        }
    }

    if (opts->nfilters > 0 && nrows == 0) {
        free(rows);
        return -1;
    }

    size_t widths[LSBLK_MAX_COLS];
    for (size_t c = 0; c < opts->ncol; c++) {
        widths[c] = opts->no_header ? 0 : utf8_display_width(kColTable[opts->cols[c]].name);
        for (size_t r = 0; r < nrows; r++) {
            size_t len = utf8_display_width(rows[r].cells[c]);
            if (len > widths[c])
                widths[c] = len;
        }
    }

    size_t off = 0;
    #define APPEND(fmt, ...) do { \
        if (off < outsz) { \
            int __n = snprintf(out + off, outsz - off, fmt, ##__VA_ARGS__); \
            if (__n > 0) off += ((size_t)__n < outsz - off) ? (size_t)__n : (outsz - off - 1); \
        } \
    } while (0)
    #define APPEND_PAD(n) do { \
        for (size_t __p = 0; __p < (n); __p++) APPEND(" "); \
    } while (0)

    if (!opts->no_header) {
        for (size_t c = 0; c < opts->ncol; c++) {
            const char *hdr = kColTable[opts->cols[c]].name;
            size_t w = utf8_display_width(hdr);
            size_t pad = (widths[c] > w) ? (widths[c] - w) : 0;
            bool ra = kColTable[opts->cols[c]].right_align;
            if (c + 1 == opts->ncol && !ra) {
                APPEND("%s", hdr);
            } else if (ra) {
                APPEND_PAD(pad);
                APPEND("%s", hdr);
            } else {
                APPEND("%s", hdr);
                APPEND_PAD(pad);
            }
            if (c + 1 < opts->ncol)
                APPEND(" ");
        }
        APPEND("\n");
    }

    for (size_t r = 0; r < nrows; r++) {
        for (size_t c = 0; c < opts->ncol; c++) {
            const char *val = rows[r].cells[c];
            size_t w = utf8_display_width(val);
            size_t pad = (widths[c] > w) ? (widths[c] - w) : 0;
            bool ra = kColTable[opts->cols[c]].right_align;
            if (c + 1 == opts->ncol && !ra) {
                APPEND("%s", val);
            } else if (ra) {
                APPEND_PAD(pad);
                APPEND("%s", val);
            } else {
                APPEND("%s", val);
                APPEND_PAD(pad);
            }
            if (c + 1 < opts->ncol)
                APPEND(" ");
        }
        APPEND("\n");
    }
    #undef APPEND_PAD
    #undef APPEND

    free(rows);
    return 0;
}

int lsblk_render(const struct lsblk_dev *devs, size_t ndevs,
                 const struct lsblk_opts *opts, FILE *out)
{
    if (!out)
        return -1;
    char *buf = malloc(LSBLK_BUF_CAP);
    if (!buf)
        return -1;
    int rc = lsblk_render_buf(devs, ndevs, opts, buf, LSBLK_BUF_CAP);
    if (rc == 0)
        fputs(buf, out);
    free(buf);
    return rc;
}

#ifndef OS01_HOST_TEST
static void print_usage(void)
{
    printf("usage: lsblk [-abfilnh] [-o cols] [device...]\n"
           "  -a         include non-present devices\n"
           "  -b         print SIZE in bytes\n"
           "  -f         output filesystem columns\n"
           "  -i         use ASCII tree characters\n"
           "  -l         use list format output\n"
           "  -n         do not print header\n"
           "  -o <cols>  columns (NAME,SIZE,RO,TYPE,FSTYPE,MOUNTPOINT,SECSZ,SECTORS)\n"
           "  -h         display this help\n");
}

int main(int argc, char **argv)
{
    struct lsblk_opts opts;
    memset(&opts, 0, sizeof(opts));
    opts.cols[0] = COL_NAME;
    opts.cols[1] = COL_SIZE;
    opts.cols[2] = COL_RO;
    opts.cols[3] = COL_TYPE;
    opts.cols[4] = COL_MOUNTPOINT;
    opts.ncol = 5;

    bool custom_cols = false;
    int i = 1;
    for (; i < argc; i++) {
        const char *arg = argv[i];
        if (arg[0] != '-' || strcmp(arg, "-") == 0)
            break;
        if (strcmp(arg, "--") == 0) {
            i++;
            break;
        }
        for (size_t k = 1; arg[k] != '\0'; k++) {
            switch (arg[k]) {
            case 'a': opts.show_all = true; break;
            case 'b': opts.bytes = true; break;
            case 'f': opts.fs_mode = true; break;
            case 'i': opts.ascii = true; break;
            case 'l': opts.list_mode = true; break;
            case 'n': opts.no_header = true; break;
            case 'h':
                print_usage();
                return 0;
            case 'o': {
                const char *spec = NULL;
                if (arg[k + 1] != '\0') {
                    spec = &arg[k + 1];
                    k = strlen(arg) - 1;
                } else if (i + 1 < argc) {
                    spec = argv[++i];
                } else {
                    fprintf(stderr, "lsblk: option -o requires an argument\n");
                    return 2;
                }
                if (parse_columns(spec, opts.cols, &opts.ncol) != 0) {
                    fprintf(stderr, "lsblk: invalid column list '%s'\n", spec);
                    return 2;
                }
                custom_cols = true;
                break;
            }
            default:
                fprintf(stderr, "lsblk: unknown option -%c\n", arg[k]);
                return 2;
            }
        }
    }

    if (opts.fs_mode && !custom_cols) {
        opts.cols[0] = COL_NAME;
        opts.cols[1] = COL_FSTYPE;
        opts.cols[2] = COL_MOUNTPOINT;
        opts.ncol = 3;
    }

    for (; i < argc; i++) {
        if (opts.nfilters >= LSBLK_MAX_FILTERS) {
            fprintf(stderr, "lsblk: too many device arguments\n");
            return 2;
        }
        opts.filters[opts.nfilters++] = argv[i];
    }

    char *blk_buf = malloc(LSBLK_BUF_CAP);
    char *mnt_buf = malloc(LSBLK_BUF_CAP);
    if (!blk_buf || !mnt_buf) {
        free(blk_buf);
        free(mnt_buf);
        fprintf(stderr, "lsblk: out of memory\n");
        return 1;
    }

    if (read_text_file(PROC_BLOCK_PATH, blk_buf, LSBLK_BUF_CAP) < 0) {
        free(blk_buf);
        free(mnt_buf);
        fprintf(stderr, "lsblk: cannot open %s\n", PROC_BLOCK_PATH);
        return 1;
    }

    struct lsblk_dev devs[LSBLK_MAX_DEVS];
    int ndevs = lsblk_parse_block_text(blk_buf, devs, LSBLK_MAX_DEVS);

    if (read_text_file(PROC_MOUNTS_PATH, mnt_buf, LSBLK_BUF_CAP) >= 0) {
        struct lsblk_mount mounts[LSBLK_MAX_MOUNTS];
        int nmounts = lsblk_parse_mounts_text(mnt_buf, mounts, LSBLK_MAX_MOUNTS);
        attach_mounts(devs, (size_t)ndevs, mounts, (size_t)nmounts);
    }

    int rc = lsblk_render(devs, (size_t)ndevs, &opts, stdout);
    free(blk_buf);
    free(mnt_buf);
    if (rc != 0) {
        fprintf(stderr, "lsblk: not a block device\n");
        return 1;
    }
    return 0;
}
#endif
