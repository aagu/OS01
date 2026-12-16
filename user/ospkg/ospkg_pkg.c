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
#include "zstd.h"
#include "lz4frame.h"

void ospkg_file_list_free(ospkg_file_list_t *fl)
{
    if (!fl) return;
    free(fl->entries);
    fl->entries = NULL;
    fl->count = 0;
    fl->cap = 0;
}

int ospkg_file_list_push(ospkg_file_list_t *fl, const char *path,
                         const char *sha256, mode_t mode, uint64_t size)
{
    if (fl->count == fl->cap) {
        size_t ncap = fl->cap ? fl->cap * 2 : 32;
        ospkg_file_entry_t *ne = (ospkg_file_entry_t *)realloc(
            fl->entries, ncap * sizeof(ospkg_file_entry_t));
        if (!ne) return -1;
        fl->entries = ne;
        fl->cap = ncap;
    }
    ospkg_file_entry_t *e = &fl->entries[fl->count++];
    memset(e, 0, sizeof(*e));
    snprintf(e->path, sizeof(e->path), "%s", path);
    if (sha256) {
        snprintf(e->sha256, sizeof(e->sha256), "%s", sha256);
    }
    e->mode = mode;
    e->size = size;
    return 0;
}

static bool has_ctrl_char(const char *s, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20 || c == 0x7f) {
            return true;
        }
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

    unsigned seen_mask = 0;
    enum {
        K_FMT   = 1u << 0,
        K_NAME  = 1u << 1,
        K_VER   = 1u << 2,
        K_ARCH  = 1u << 3,
        K_PLAT  = 1u << 4,
        K_TYPE  = 1u << 5,
        K_REB   = 1u << 6,
        K_DEPS  = 1u << 7,
        K_DESC  = 1u << 8,
    };
    const unsigned REQUIRED = K_FMT | K_NAME | K_VER | K_ARCH | K_PLAT | K_TYPE | K_REB | K_DEPS;

    size_t pos = 0;
    while (pos < len) {
        const char *nl = (const char *)memchr(buf + pos, '\n', len - pos);
        size_t l = nl ? (size_t)(nl - (buf + pos)) : (len - pos);
        if (l > OSPKG_PKGINFO_MAX_LINE) {
            return -1;
        }
        if (l > 0 && buf[pos + l - 1] == '\r') {
            return -1;
        }
        if (l == 0 || buf[pos] == '#') {
            pos += l + (nl ? 1 : 0);
            continue;
        }

        char line[OSPKG_PKGINFO_MAX_LINE + 1];
        memcpy(line, buf + pos, l);
        line[l] = '\0';

        char *eq = strchr(line, '=');
        if (!eq || eq == line) {
            return -1;
        }
        *eq = '\0';
        const char *key = line;
        const char *val = eq + 1;
        size_t vlen = strlen(val);
        if (has_ctrl_char(val, vlen)) {
            return -1;
        }

        if (strcmp(key, "pkg_format") == 0) {
            if (seen_mask & K_FMT) return -1;
            seen_mask |= K_FMT;
            if (strcmp(val, "1") != 0) return -1;
            out->pkg_format = 1;
        } else if (strcmp(key, "name") == 0) {
            if (seen_mask & K_NAME) return -1;
            seen_mask |= K_NAME;
            if (!ospkg_validate_name(val)) return -1;
            snprintf(out->name, sizeof(out->name), "%s", val);
        } else if (strcmp(key, "version") == 0) {
            if (seen_mask & K_VER) return -1;
            seen_mask |= K_VER;
            if (vlen >= sizeof(out->version_str)) return -1;
            if (ospkg_parse_ver(val, &out->version) != 0) return -1;
            snprintf(out->version_str, sizeof(out->version_str), "%s", val);
        } else if (strcmp(key, "arch") == 0) {
            if (seen_mask & K_ARCH) return -1;
            seen_mask |= K_ARCH;
            if (!ospkg_validate_arch(val)) return -1;
            snprintf(out->arch, sizeof(out->arch), "%s", val);
        } else if (strcmp(key, "platform") == 0) {
            if (seen_mask & K_PLAT) return -1;
            seen_mask |= K_PLAT;
            if (!ospkg_validate_platform(val)) return -1;
            snprintf(out->platform, sizeof(out->platform), "%s", val);
        } else if (strcmp(key, "type") == 0) {
            if (seen_mask & K_TYPE) return -1;
            seen_mask |= K_TYPE;
            out->type = ospkg_type_from_str(val);
            if (out->type == OSPKG_TYPE_UNKNOWN) return -1;
        } else if (strcmp(key, "reboot_required") == 0) {
            if (seen_mask & K_REB) return -1;
            seen_mask |= K_REB;
            if (strcmp(val, "0") == 0) out->reboot_required = 0;
            else if (strcmp(val, "1") == 0) out->reboot_required = 1;
            else return -1;
        } else if (strcmp(key, "deps") == 0) {
            if (seen_mask & K_DEPS) return -1;
            seen_mask |= K_DEPS;
            if (vlen >= sizeof(out->deps_raw)) return -1;
            if (ospkg_parse_deps(val, out->deps, OSPKG_MAX_DEPS, &out->dep_count) != 0) return -1;
            snprintf(out->deps_raw, sizeof(out->deps_raw), "%s", val);
        } else if (strcmp(key, "description") == 0) {
            if (seen_mask & K_DESC) return -1;
            seen_mask |= K_DESC;
            if (vlen >= sizeof(out->description)) return -1;
            snprintf(out->description, sizeof(out->description), "%s", val);
        } else {
            return -1; /* closed key whitelist: unknown key rejected */
        }

        pos += l + (nl ? 1 : 0);
    }

    if ((seen_mask & REQUIRED) != REQUIRED) {
        return -1;
    }
    if ((out->type == OSPKG_TYPE_KERNEL || out->type == OSPKG_TYPE_BOOT) &&
        out->reboot_required != 1) {
        return -1;
    }
    return 0;
}

static bool is_zero_block(const uint8_t blk[512])
{
    for (int i = 0; i < 512; i++) {
        if (blk[i] != 0) return false;
    }
    return true;
}

/* ---- Streaming archive decompressor (zstd / lz4 in-process, gzip legacy) ---- */

typedef enum {
    OSPKG_COMP_NONE = 0,
    OSPKG_COMP_ZSTD,
    OSPKG_COMP_LZ4,
    OSPKG_COMP_GZIP,
} ospkg_comp_t;

#define OSPKG_STREAM_IN_CAP  16384u
#define OSPKG_STREAM_OUT_CAP 16384u
/* Upper bound on total decompressed stream bytes (payload + tar headers/padding) */
#define OSPKG_MAX_STREAM_BYTES (OSPKG_MAX_UNPACK_BYTES + (4ULL * 1024ULL * 1024ULL))

typedef struct {
    ospkg_comp_t codec;
    int arch_fd;
    /* In-process codecs (zstd / lz4) */
    ZSTD_DCtx *zctx;
    LZ4F_dctx *lctx;
    uint8_t *in_buf;
    size_t in_cap;
    size_t in_size;
    size_t in_pos;
    uint8_t *out_buf;
    size_t out_cap;
    size_t out_size;
    size_t out_pos;
    bool in_eof;
    bool frame_done;
    bool stream_eof;
    /* Legacy gzip child process */
    int pipe_rfd;
    pid_t gunzip_pid;
    /* Total decompressed bytes emitted */
    uint64_t total_out;
} ospkg_stream_t;

static const char *find_gunzip_bin(void)
{
    struct stat st;
    if (stat("/bin/gunzip", &st) == 0) return "/bin/gunzip";
    if (stat("/usr/bin/gunzip", &st) == 0) return "/usr/bin/gunzip";
    return "/bin/gunzip";
}

static void ospkg_stream_close(ospkg_stream_t *st)
{
    if (!st) return;
    if (st->zctx) {
        ZSTD_freeDCtx(st->zctx);
        st->zctx = NULL;
    }
    if (st->lctx) {
        LZ4F_freeDecompressionContext(st->lctx);
        st->lctx = NULL;
    }
    free(st->in_buf);
    free(st->out_buf);
    st->in_buf = NULL;
    st->out_buf = NULL;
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
    if (got < 4) {
        ospkg_stream_close(st);
        return OSPKG_ERR_VERIFY;
    }

    if (magic[0] == 0x28u && magic[1] == 0xB5u &&
        magic[2] == 0x2Fu && magic[3] == 0xFDu) {
        st->codec = OSPKG_COMP_ZSTD;
    } else if (magic[0] == 0x04u && magic[1] == 0x22u &&
               magic[2] == 0x4Du && magic[3] == 0x18u) {
        st->codec = OSPKG_COMP_LZ4;
    } else if (magic[0] == 0x1Fu && magic[1] == 0x8Bu) {
        st->codec = OSPKG_COMP_GZIP;
    } else {
        ospkg_stream_close(st);
        return OSPKG_ERR_VERIFY;
    }

    if (st->codec == OSPKG_COMP_ZSTD || st->codec == OSPKG_COMP_LZ4) {
        st->in_cap = OSPKG_STREAM_IN_CAP;
        st->out_cap = OSPKG_STREAM_OUT_CAP;
        st->in_buf = (uint8_t *)malloc(st->in_cap);
        st->out_buf = (uint8_t *)malloc(st->out_cap);
        if (!st->in_buf || !st->out_buf) {
            ospkg_stream_close(st);
            return OSPKG_ERR_IO;
        }
        memcpy(st->in_buf, magic, 4);
        st->in_size = 4;
        st->in_pos = 0;

        if (st->codec == OSPKG_COMP_ZSTD) {
            st->zctx = ZSTD_createDCtx();
            if (!st->zctx) {
                ospkg_stream_close(st);
                return OSPKG_ERR_IO;
            }
        } else {
            LZ4F_errorCode_t err = LZ4F_createDecompressionContext(&st->lctx, LZ4F_VERSION);
            if (LZ4F_isError(err)) {
                ospkg_stream_close(st);
                return OSPKG_ERR_IO;
            }
        }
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

static int stream_check_no_trailing_input(ospkg_stream_t *st)
{
    if (st->in_pos < st->in_size) {
        return -1; /* unconsumed trailing bytes after frame end */
    }
    if (!st->in_eof) {
        uint8_t extra;
        for (;;) {
            ssize_t r = read(st->arch_fd, &extra, 1);
            if (r < 0) {
                if (errno == EINTR) continue;
                return -1;
            }
            if (r == 0) {
                st->in_eof = true;
                break;
            }
            return -1; /* trailing bytes after frame end */
        }
    }
    return 0;
}

static int stream_fill_input(ospkg_stream_t *st)
{
    if (st->in_pos < st->in_size || st->in_eof) {
        return 0;
    }
    for (;;) {
        ssize_t r = read(st->arch_fd, st->in_buf, st->in_cap);
        if (r < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (r == 0) {
            st->in_eof = true;
            st->in_pos = 0;
            st->in_size = 0;
            return 0;
        }
        st->in_pos = 0;
        st->in_size = (size_t)r;
        return 0;
    }
}

/* Read up to len decompressed bytes. Returns >0 bytes read, 0 on clean EOF, -1 on error. */
static ssize_t ospkg_stream_read(ospkg_stream_t *st, void *dst, size_t len)
{
    if (len == 0) return 0;

    if (st->codec == OSPKG_COMP_GZIP) {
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

    for (;;) {
        if (st->out_pos < st->out_size) {
            size_t avail = st->out_size - st->out_pos;
            size_t take = (avail < len) ? avail : len;
            memcpy(dst, st->out_buf + st->out_pos, take);
            st->out_pos += take;
            if (st->total_out + (uint64_t)take > OSPKG_MAX_STREAM_BYTES) {
                return -1;
            }
            st->total_out += (uint64_t)take;
            return (ssize_t)take;
        }

        if (st->stream_eof) {
            return 0;
        }

        if (st->frame_done) {
            if (stream_check_no_trailing_input(st) != 0) {
                return -1;
            }
            st->stream_eof = true;
            return 0;
        }

        if (stream_fill_input(st) != 0) {
            return -1;
        }
        if (st->in_pos == st->in_size && st->in_eof) {
            /* Reached EOF before compressed frame terminated -> truncated archive */
            return -1;
        }

        st->out_pos = 0;
        st->out_size = 0;

        if (st->codec == OSPKG_COMP_ZSTD) {
            ZSTD_inBuffer input = { st->in_buf, st->in_size, st->in_pos };
            ZSTD_outBuffer output = { st->out_buf, st->out_cap, 0 };
            size_t ret = ZSTD_decompressStream(st->zctx, &output, &input);
            if (ZSTD_isError(ret)) {
                return -1;
            }
            st->in_pos = input.pos;
            st->out_size = output.pos;
            if (ret == 0) {
                st->frame_done = true;
            } else if (output.pos == 0 && st->in_pos == st->in_size && st->in_eof) {
                return -1;
            }
        } else {
            size_t src_sz = st->in_size - st->in_pos;
            size_t dst_sz = st->out_cap;
            size_t ret = LZ4F_decompress(st->lctx, st->out_buf, &dst_sz,
                                         st->in_buf + st->in_pos, &src_sz, NULL);
            if (LZ4F_isError(ret)) {
                return -1;
            }
            st->in_pos += src_sz;
            st->out_size = dst_sz;
            if (ret == 0) {
                st->frame_done = true;
            } else if (src_sz == 0 && dst_sz == 0) {
                return -1;
            }
        }
    }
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
    if (st->codec == OSPKG_COMP_GZIP) {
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

    if (!st->frame_done || !st->stream_eof) {
        return -1;
    }
    return stream_check_no_trailing_input(st);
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

int ospkg_verify_and_stage_pkg(const ospkg_ctx_t *ctx,
                               const char *archive_path,
                               const ospkg_index_entry_t *expected,
                               const char *stage_dir,
                               ospkg_pkginfo_t *out_info,
                               ospkg_file_list_t *out_files,
                               uint64_t *out_total_bytes)
{
    memset(out_info, 0, sizeof(*out_info));
    memset(out_files, 0, sizeof(*out_files));
    if (out_total_bytes) *out_total_bytes = 0;

    /* 1. Verify archive SHA-256 */
    if (expected) {
        char actual_sha[OSPKG_MAX_SHA256];
        if (ospkg_sha256_file(archive_path, actual_sha) != 0) {
            return OSPKG_ERR_IO;
        }
        if (strcmp(actual_sha, expected->sha256) != 0) {
            fprintf(stderr, "ospkg: SHA-256 mismatch for %s\n", expected->name);
            return OSPKG_ERR_VERIFY;
        }
    }

    if (ospkg_rm_rf(stage_dir) != 0 || ospkg_mkdir_p(stage_dir, 0755) != 0) {
        return OSPKG_ERR_IO;
    }

    ospkg_stream_t stream;
    int open_rc = ospkg_stream_open(&stream, archive_path);
    if (open_rc != OSPKG_OK) {
        (void)ospkg_rm_rf(stage_dir);
        return open_rc;
    }

    bool saw_pkginfo = false;
    bool saw_eof = false;
    uint32_t entry_count = 0;
    uint64_t total_unpacked = 0;
    int rc = OSPKG_ERR_VERIFY;

    uint8_t hdr[512];
    for (;;) {
        int rr = ospkg_stream_read_exact(&stream, hdr, 512);
        if (rr <= 0) {
            /* Unexpected EOF before two zero blocks */
            goto fail;
        }
        if (is_zero_block(hdr)) {
            uint8_t hdr2[512];
            if (ospkg_stream_read_exact(&stream, hdr2, 512) != 1 || !is_zero_block(hdr2)) {
                goto fail;
            }
            /* Reject any non-zero trailing data after EOF blocks */
            uint8_t extra[512];
            for (;;) {
                ssize_t tr = ospkg_stream_read(&stream, extra, sizeof(extra));
                if (tr < 0) {
                    goto fail;
                }
                if (tr == 0) break;
                for (ssize_t i = 0; i < tr; i++) {
                    if (extra[i] != 0) goto fail;
                }
            }
            saw_eof = true;
            break;
        }

        if (++entry_count > OSPKG_MAX_ARCHIVE_ENTRIES) {
            goto fail;
        }
        if (!verify_ustar_header(hdr)) {
            goto fail;
        }

        char typeflag = (char)hdr[156];
        bool is_reg = (typeflag == '0' || typeflag == '\0');
        bool is_dir = (typeflag == '5');
        if (!is_reg && !is_dir) {
            /* Reject symlinks, hardlinks, devices, FIFOs, PAX/GNU extended headers */
            goto fail;
        }

        uint64_t fsize = 0;
        uint64_t fmode_raw = 0;
        if (parse_tar_octal(hdr + 124, 12, &fsize) != 0 ||
            parse_tar_octal(hdr + 100, 8, &fmode_raw) != 0) {
            goto fail;
        }
        if (is_dir && fsize != 0) {
            goto fail;
        }
        if (fsize > OSPKG_MAX_FILE_BYTES) {
            goto fail;
        }
        if (total_unpacked + fsize > OSPKG_MAX_UNPACK_BYTES) {
            goto fail;
        }
        total_unpacked += fsize;

        char rel_path[256];
        if (build_tar_path(hdr, is_dir, rel_path) != 0) {
            goto fail;
        }

        mode_t mode = is_dir ? (mode_t)((fmode_raw & 0755u) | 0700u)
                             : (mode_t)((fmode_raw & 0755u) | 0600u);

        size_t pad = (512u - (size_t)(fsize % 512u)) % 512u;

        if (strcmp(rel_path, "PKGINFO") == 0) {
            if (!is_reg || saw_pkginfo || fsize == 0 || fsize > OSPKG_PKGINFO_MAX_BYTES) {
                goto fail;
            }
            char *pbuf = (char *)malloc((size_t)fsize + 1);
            if (!pbuf) {
                rc = OSPKG_ERR_IO;
                goto fail;
            }
            if (ospkg_stream_read_exact(&stream, pbuf, (size_t)fsize) != 1) {
                free(pbuf);
                goto fail;
            }
            pbuf[fsize] = '\0';
            if (pad > 0) {
                uint8_t ptmp[512];
                if (ospkg_stream_read_exact(&stream, ptmp, pad) != 1) {
                    free(pbuf);
                    goto fail;
                }
            }
            if (ospkg_parse_pkginfo_buf(pbuf, (size_t)fsize, out_info) != 0) {
                free(pbuf);
                goto fail;
            }
            free(pbuf);
            saw_pkginfo = true;
            continue;
        }

        /* Must be "rootfs/" placeholder or "rootfs/<subpath>" */
        if (strcmp(rel_path, "rootfs") == 0 || strcmp(rel_path, "rootfs/") == 0) {
            if (!is_dir) goto fail;
            continue;
        }
        if (strncmp(rel_path, "rootfs/", 7) != 0) {
            goto fail;
        }
        const char *sub = rel_path + 7;
        size_t sub_len = strlen(sub);
        if (is_dir && sub_len > 0 && sub[sub_len - 1] == '/') {
            sub_len--;
        }
        if (sub_len == 0) {
            continue;
        }

        char abs_target[OSPKG_MAX_PATH];
        int an = snprintf(abs_target, sizeof(abs_target), "/%.*s", (int)sub_len, sub);
        if (an < 0 || (size_t)an >= sizeof(abs_target)) {
            goto fail;
        }

        char stage_path[OSPKG_MAX_PATH];
        int sn = snprintf(stage_path, sizeof(stage_path), "%s/rootfs%s", stage_dir, abs_target);
        if (sn < 0 || (size_t)sn >= sizeof(stage_path)) {
            goto fail;
        }

        if (is_dir) {
            if (ospkg_mkdir_p(stage_path, mode) != 0) {
                rc = OSPKG_ERR_IO;
                goto fail;
            }
            continue;
        }

        /* Reject duplicate regular file path inside archive */
        for (size_t i = 0; i < out_files->count; i++) {
            if (strcmp(out_files->entries[i].path, abs_target) == 0) {
                goto fail;
            }
        }

        /* Create parent directory in stage_dir */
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

        int wfd = open(stage_path, O_WRONLY | O_CREAT | O_TRUNC, mode);
        if (wfd < 0) {
            rc = OSPKG_ERR_IO;
            goto fail;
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
                close(wfd);
                goto fail;
            }
            mbedtls_sha256_update(&sctx, io_buf, chunk);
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
            rem -= chunk;
        }
        if (pad > 0) {
            uint8_t ptmp[512];
            if (ospkg_stream_read_exact(&stream, ptmp, pad) != 1) {
                mbedtls_sha256_free(&sctx);
                close(wfd);
                goto fail;
            }
        }
        if (fsync(wfd) != 0 || close(wfd) != 0) {
            mbedtls_sha256_free(&sctx);
            rc = OSPKG_ERR_IO;
            goto fail;
        }

        uint8_t digest[32];
        mbedtls_sha256_finish(&sctx, digest);
        mbedtls_sha256_free(&sctx);
        char hex[OSPKG_MAX_SHA256];
        sha256_bytes_to_hex(digest, hex);

        if (ospkg_file_list_push(out_files, abs_target, hex, mode, fsize) != 0) {
            rc = OSPKG_ERR_IO;
            goto fail;
        }
    }

    if (ospkg_stream_finish(&stream) != 0) {
        goto fail;
    }
    ospkg_stream_close(&stream);

    if (!saw_eof || !saw_pkginfo) {
        goto fail;
    }

    /* Cross-check 6 fields against INDEX.txt */
    if (expected) {
        if (strcmp(out_info->name, expected->name) != 0 ||
            strcmp(out_info->version_str, expected->version_str) != 0 ||
            strcmp(out_info->arch, expected->arch) != 0 ||
            strcmp(out_info->platform, expected->platform) != 0 ||
            out_info->type != expected->type ||
            strcmp(out_info->deps_raw, expected->deps_raw) != 0) {
            fprintf(stderr, "ospkg: PKGINFO mismatch against INDEX.txt for %s\n", expected->name);
            goto fail;
        }
    }

    /* Arch check */
    if (strcmp(out_info->arch, "any") != 0 && strcmp(out_info->arch, ctx->arch) != 0) {
        fprintf(stderr, "ospkg: arch mismatch (%s != %s)\n", out_info->arch, ctx->arch);
        goto fail;
    }

    /* Platform check (fail-closed) */
    if (strcmp(out_info->platform, "any") != 0) {
        if (!ctx->has_platform || strcmp(out_info->platform, ctx->platform) != 0) {
            fprintf(stderr, "ospkg: platform mismatch (%s != %s)\n",
                    out_info->platform, ctx->has_platform ? ctx->platform : "<unknown>");
            goto fail;
        }
    }

    /* Type-based path ownership rules */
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

    if (out_total_bytes) {
        *out_total_bytes = total_unpacked;
    }
    return OSPKG_OK;

fail:
    ospkg_stream_close(&stream);
    ospkg_file_list_free(out_files);
    (void)ospkg_rm_rf(stage_dir);
    return rc;
}
