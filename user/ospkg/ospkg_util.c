#include "ospkg.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef OS01_HOST_TEST
#include <sys/syscall.h>
#else
#include <sys/file.h>
#endif

#include "mbedtls/sha256.h"

static void trim_trailing_ws(char *s)
{
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r' ||
                     s[n - 1] == ' '  || s[n - 1] == '\t')) {
        s[--n] = '\0';
    }
}

void ospkg_ctx_init(ospkg_ctx_t *ctx, const char *root_opt)
{
    memset(ctx, 0, sizeof(*ctx));

    const char *r = root_opt;
    if (!r || !r[0]) {
        r = getenv("OSPKG_ROOT");
    }
    if (r && r[0] && strcmp(r, "/") != 0) {
        size_t len = strlen(r);
        while (len > 1 && r[len - 1] == '/') {
            len--;
        }
        if (len >= sizeof(ctx->root)) {
            len = sizeof(ctx->root) - 1;
        }
        memcpy(ctx->root, r, len);
        ctx->root[len] = '\0';
    }

#ifdef OS01_HOST_TEST
    const char *env_arch = getenv("OSPKG_ARCH");
    if (env_arch && env_arch[0]) {
        snprintf(ctx->arch, sizeof(ctx->arch), "%s", env_arch);
    } else
#endif
    {
#if defined(__aarch64__)
        snprintf(ctx->arch, sizeof(ctx->arch), "aarch64");
#elif defined(__x86_64__)
        snprintf(ctx->arch, sizeof(ctx->arch), "x86_64");
#else
        snprintf(ctx->arch, sizeof(ctx->arch), "unknown");
#endif
    }

    /* v2 target/ABI: derived from arch on target, overridable in host tests. */
    if (strcmp(ctx->arch, "aarch64") == 0) {
        snprintf(ctx->abi, sizeof(ctx->abi), "aarch64-aapcs");
        snprintf(ctx->target, sizeof(ctx->target), "aarch64-clang");
    } else if (strcmp(ctx->arch, "x86_64") == 0) {
        snprintf(ctx->abi, sizeof(ctx->abi), "x86_64-sysv");
        snprintf(ctx->target, sizeof(ctx->target), "x86_64-clang");
    }
#ifdef OS01_HOST_TEST
    const char *env_abi = getenv("OSPKG_ABI");
    if (env_abi && env_abi[0]) {
        snprintf(ctx->abi, sizeof(ctx->abi), "%s", env_abi);
    }
    const char *env_target = getenv("OSPKG_TARGET");
    if (env_target && env_target[0]) {
        snprintf(ctx->target, sizeof(ctx->target), "%s", env_target);
    }
#endif

    if (ospkg_read_platform(ctx, ctx->platform, sizeof(ctx->platform)) == 0) {
        ctx->has_platform = true;
    } else {
        ctx->platform[0] = '\0';
        ctx->has_platform = false;
    }

    if (ospkg_read_boot_id(ctx, ctx->boot_id, sizeof(ctx->boot_id)) != 0) {
        snprintf(ctx->boot_id, sizeof(ctx->boot_id), "unknown");
    }
}

bool ospkg_is_offline_root(const ospkg_ctx_t *ctx)
{
    if (!ctx || !ctx->root[0]) return false;
#ifndef OS01_HOST_TEST
    return true;
#else
    char p[OSPKG_MAX_PATH];
    if (ospkg_join_root(ctx, "/proc/boot_id", p, sizeof(p)) != 0) {
        return true;
    }
    struct stat st;
    return stat(p, &st) != 0;
#endif
}

/* All AArch64 platforms share the canonical aarch64-clang userland channel. */
const char *ospkg_channel_platform(const ospkg_ctx_t *ctx)
{
    if (!ctx) return "";
    if (strcmp(ctx->arch, "aarch64") == 0) return "qemu-virt";
    return ctx->platform;
}

int ospkg_join_root(const ospkg_ctx_t *ctx, const char *abs_path,
                    char *out, size_t out_sz)
{
    if (!abs_path || abs_path[0] != '/') {
        return -1;
    }
    int n;
    if (ctx && ctx->root[0]) {
        n = snprintf(out, out_sz, "%s%s", ctx->root, abs_path);
    } else {
        n = snprintf(out, out_sz, "%s", abs_path);
    }
    if (n < 0 || (size_t)n >= out_sz) {
        return -1;
    }
    return 0;
}

int ospkg_pkg_path(const ospkg_ctx_t *ctx, const char *rel,
                   char *out, size_t out_sz)
{
    char abs_buf[OSPKG_MAX_PATH];
    int n;
    if (rel && rel[0]) {
        n = snprintf(abs_buf, sizeof(abs_buf), "/var/lib/pkg/%s", rel);
    } else {
        n = snprintf(abs_buf, sizeof(abs_buf), "/var/lib/pkg");
    }
    if (n < 0 || (size_t)n >= sizeof(abs_buf)) {
        return -1;
    }
    return ospkg_join_root(ctx, abs_buf, out, out_sz);
}

int ospkg_read_platform(const ospkg_ctx_t *ctx, char *out, size_t out_sz)
{
    char p[OSPKG_MAX_PATH];
    if (ospkg_join_root(ctx, "/proc/platform", p, sizeof(p)) != 0) {
        return -1;
    }
    struct stat st;
    if (stat(p, &st) != 0) {
#ifndef OS01_HOST_TEST
        if (ctx && ctx->root[0] && stat("/proc/platform", &st) == 0) {
            snprintf(p, sizeof(p), "/proc/platform");
        } else
#endif
        {
            return -1;
        }
    }
    char *buf = NULL;
    size_t len = 0;
    if (ospkg_read_file_all(p, 128, &buf, &len) != 0) {
        return -1;
    }
    trim_trailing_ws(buf);
    if (!buf[0] || !ospkg_validate_platform(buf) || strcmp(buf, "any") == 0) {
        free(buf);
        return -1;
    }
    int n = snprintf(out, out_sz, "%s", buf);
    free(buf);
    return (n > 0 && (size_t)n < out_sz) ? 0 : -1;
}

int ospkg_read_boot_id(const ospkg_ctx_t *ctx, char *out, size_t out_sz)
{
    char p[OSPKG_MAX_PATH];
    if (ospkg_join_root(ctx, "/proc/boot_id", p, sizeof(p)) != 0) {
        return -1;
    }
    struct stat st;
    if (stat(p, &st) != 0) {
#ifndef OS01_HOST_TEST
        if (ctx && ctx->root[0] && stat("/proc/boot_id", &st) == 0) {
            snprintf(p, sizeof(p), "/proc/boot_id");
        } else
#endif
        {
            return -1;
        }
    }
    char *buf = NULL;
    size_t len = 0;
    if (ospkg_read_file_all(p, 128, &buf, &len) != 0) {
        return -1;
    }
    trim_trailing_ws(buf);
    if (!buf[0]) {
        free(buf);
        return -1;
    }
    int n = snprintf(out, out_sz, "%s", buf);
    free(buf);
    return (n > 0 && (size_t)n < out_sz) ? 0 : -1;
}

void ospkg_sync_all(void)
{
    (void)sync();
}

int ospkg_fsync_dir(const char *dir_path)
{
    int fd = open(dir_path, O_RDONLY);
    if (fd < 0) {
        return -1;
    }
    int rc = fsync(fd);
    close(fd);
    return rc;
}

int ospkg_fsync_dir_of(const char *path)
{
    char buf[OSPKG_MAX_PATH];
    size_t len = strlen(path);
    if (len >= sizeof(buf)) {
        return -1;
    }
    memcpy(buf, path, len + 1);
    char *slash = strrchr(buf, '/');
    if (!slash) {
        return ospkg_fsync_dir(".");
    }
    if (slash == buf) {
        buf[1] = '\0';
    } else {
        *slash = '\0';
    }
    return ospkg_fsync_dir(buf);
}

int ospkg_mkdir_p(const char *path, mode_t mode)
{
    char buf[OSPKG_MAX_PATH];
    size_t len = strlen(path);
    if (len == 0 || len >= sizeof(buf)) {
        return -1;
    }
    memcpy(buf, path, len + 1);

    for (char *p = buf + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(buf, mode) != 0 && errno != EEXIST) {
                return -1;
            }
            *p = '/';
        }
    }
    if (mkdir(buf, mode) != 0 && errno != EEXIST) {
        return -1;
    }
    return 0;
}

int ospkg_rm_rf(const char *path)
{
    struct stat st;
    if (lstat(path, &st) != 0) {
        return (errno == ENOENT) ? 0 : -1;
    }
    if (!S_ISDIR(st.st_mode)) {
        return unlink(path);
    }
    DIR *d = opendir(path);
    if (!d) {
        return -1;
    }
    struct dirent *de;
    int err = 0;
    while ((de = readdir(d)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) {
            continue;
        }
        char child[OSPKG_MAX_PATH];
        int n = snprintf(child, sizeof(child), "%s/%s", path, de->d_name);
        if (n < 0 || (size_t)n >= sizeof(child)) {
            err = -1;
            continue;
        }
        if (ospkg_rm_rf(child) != 0) {
            err = -1;
        }
    }
    closedir(d);
    if (rmdir(path) != 0) {
        err = -1;
    }
    return err;
}

int ospkg_read_file_all(const char *path, size_t max_bytes,
                        char **out_buf, size_t *out_len)
{
    *out_buf = NULL;
    if (out_len) {
        *out_len = 0;
    }
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        return -1;
    }
    size_t cap = 4096;
    if (cap > max_bytes + 1) {
        cap = max_bytes + 1;
    }
    char *buf = (char *)malloc(cap);
    if (!buf) {
        close(fd);
        return -1;
    }
    size_t total = 0;
    for (;;) {
        if (total == cap) {
            if (total > max_bytes) {
                free(buf);
                close(fd);
                errno = EFBIG;
                return -1;
            }
            size_t new_cap = cap * 2;
            if (new_cap > max_bytes + 2) {
                new_cap = max_bytes + 2;
            }
            char *nb = (char *)realloc(buf, new_cap);
            if (!nb) {
                free(buf);
                close(fd);
                return -1;
            }
            buf = nb;
            cap = new_cap;
        }
        ssize_t r = read(fd, buf + total, cap - total);
        if (r < 0) {
            if (errno == EINTR) {
                continue;
            }
            free(buf);
            close(fd);
            return -1;
        }
        if (r == 0) {
            break;
        }
        total += (size_t)r;
        if (total > max_bytes) {
            free(buf);
            close(fd);
            errno = EFBIG;
            return -1;
        }
    }
    close(fd);
    if (total == cap) {
        char *nb = (char *)realloc(buf, total + 1);
        if (!nb) {
            free(buf);
            return -1;
        }
        buf = nb;
    }
    buf[total] = '\0';
    *out_buf = buf;
    if (out_len) {
        *out_len = total;
    }
    return 0;
}

static int write_all_fd(int fd, const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(fd, p + off, len - off);
        if (w < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        off += (size_t)w;
    }
    return 0;
}

int ospkg_write_file_atomic(const char *path, const void *data, size_t len, mode_t mode)
{
    char tmp[OSPKG_MAX_PATH];
    int n = snprintf(tmp, sizeof(tmp), "%s.new", path);
    if (n < 0 || (size_t)n >= sizeof(tmp)) {
        return -1;
    }
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, mode);
    if (fd < 0) {
        return -1;
    }
    if (write_all_fd(fd, data, len) != 0) {
        close(fd);
        unlink(tmp);
        return -1;
    }
    if (fsync(fd) != 0) {
        close(fd);
        unlink(tmp);
        return -1;
    }
    if (close(fd) != 0) {
        unlink(tmp);
        return -1;
    }
    if (rename(tmp, path) != 0) {
        unlink(tmp);
        return -1;
    }
    (void)ospkg_fsync_dir_of(path);
    return 0;
}

int ospkg_copy_file(const char *src, const char *dst, mode_t mode)
{
    int sfd = open(src, O_RDONLY);
    if (sfd < 0) {
        return -1;
    }
    int dfd = open(dst, O_WRONLY | O_CREAT | O_TRUNC, mode);
    if (dfd < 0) {
        close(sfd);
        return -1;
    }
    uint8_t buf[8192];
    for (;;) {
        ssize_t r = read(sfd, buf, sizeof(buf));
        if (r < 0) {
            if (errno == EINTR) {
                continue;
            }
            close(sfd);
            close(dfd);
            unlink(dst);
            return -1;
        }
        if (r == 0) {
            break;
        }
        if (write_all_fd(dfd, buf, (size_t)r) != 0) {
            close(sfd);
            close(dfd);
            unlink(dst);
            return -1;
        }
    }
    close(sfd);
    if (fsync(dfd) != 0) {
        close(dfd);
        unlink(dst);
        return -1;
    }
    if (close(dfd) != 0) {
        unlink(dst);
        return -1;
    }
    return 0;
}

static void sha256_to_hex(const uint8_t digest[32], char out_hex[OSPKG_MAX_SHA256])
{
    static const char hex[] = "0123456789abcdef";
    for (int i = 0; i < 32; i++) {
        out_hex[i * 2]     = hex[(digest[i] >> 4) & 0x0F];
        out_hex[i * 2 + 1] = hex[digest[i] & 0x0F];
    }
    out_hex[64] = '\0';
}

int ospkg_sha256_buf(const void *data, size_t len, char out_hex[OSPKG_MAX_SHA256])
{
    mbedtls_sha256_context ctx;
    uint8_t digest[32];
    mbedtls_sha256_init(&ctx);
    if (mbedtls_sha256_starts(&ctx, 0) != 0 ||
        mbedtls_sha256_update(&ctx, (const unsigned char *)data, len) != 0 ||
        mbedtls_sha256_finish(&ctx, digest) != 0) {
        mbedtls_sha256_free(&ctx);
        return -1;
    }
    mbedtls_sha256_free(&ctx);
    sha256_to_hex(digest, out_hex);
    return 0;
}

int ospkg_sha256_file(const char *path, char out_hex[OSPKG_MAX_SHA256])
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        return -1;
    }
    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    if (mbedtls_sha256_starts(&ctx, 0) != 0) {
        mbedtls_sha256_free(&ctx);
        close(fd);
        return -1;
    }
    uint8_t buf[8192];
    for (;;) {
        ssize_t r = read(fd, buf, sizeof(buf));
        if (r < 0) {
            if (errno == EINTR) {
                continue;
            }
            mbedtls_sha256_free(&ctx);
            close(fd);
            return -1;
        }
        if (r == 0) {
            break;
        }
        if (mbedtls_sha256_update(&ctx, buf, (size_t)r) != 0) {
            mbedtls_sha256_free(&ctx);
            close(fd);
            return -1;
        }
    }
    close(fd);
    uint8_t digest[32];
    if (mbedtls_sha256_finish(&ctx, digest) != 0) {
        mbedtls_sha256_free(&ctx);
        return -1;
    }
    mbedtls_sha256_free(&ctx);
    sha256_to_hex(digest, out_hex);
    return 0;
}

/*
 * Generate an 8.3-safe sibling filename for FAT32 /boot files by replacing
 * the extension (e.g. "/boot/KERNEL.BIN" + "NEW" -> "/boot/KERNEL.NEW",
 * "/boot/EFI/BOOT/BOOTAA64.EFI" + "BAK" -> "/boot/EFI/BOOT/BOOTAA64.BAK").
 */
int ospkg_boot_alt_path(const char *boot_path, const char *ext3,
                        char *out, size_t out_sz)
{
    const char *slash = strrchr(boot_path, '/');
    const char *base  = slash ? slash + 1 : boot_path;
    const char *dot   = strrchr(base, '.');
    size_t stem_len   = dot ? (size_t)(dot - boot_path) : strlen(boot_path);
    int n = snprintf(out, out_sz, "%.*s.%s", (int)stem_len, boot_path, ext3);
    if (n < 0 || (size_t)n >= out_sz) {
        return -1;
    }
    return 0;
}

bool ospkg_is_protected_dir(const char *abs_path)
{
    static const char *const protected_dirs[] = {
        "/", "/bin", "/sbin", "/lib", "/usr", "/usr/bin", "/usr/sbin",
        "/usr/lib", "/etc", "/var", "/var/lib", "/var/lib/pkg",
        "/boot", "/boot/EFI", "/boot/EFI/BOOT", "/proc", "/dev", "/tmp",
    };
    for (size_t i = 0; i < sizeof(protected_dirs) / sizeof(protected_dirs[0]); i++) {
        if (strcmp(abs_path, protected_dirs[i]) == 0) {
            return true;
        }
    }
    return false;
}

void ospkg_maybe_fail(const char *failpoint)
{
#if defined(OS01_HOST_TEST) || defined(OS01_SYSTEST)
    const char *env = getenv("OSPKG_TEST_FAIL_AT");
    if (env && failpoint && strcmp(env, failpoint) == 0) {
        fprintf(stderr, "ospkg: [SYSTEST] injected crash at %s\n", failpoint);
        fflush(stderr);
        _exit(99);
    }
#else
    (void)failpoint;
#endif
}

int ospkg_write_symlink_atomic(const char *path, const char *target)
{
    char tmp[OSPKG_MAX_PATH];
    int n = snprintf(tmp, sizeof(tmp), "%s.ospkg.tmp", path);
    if (n < 0 || (size_t)n >= sizeof(tmp)) {
        return -1;
    }
    (void)unlink(tmp);
    if (symlink(target, tmp) != 0) {
        return -1;
    }
    if (rename(tmp, path) != 0) {
        (void)unlink(tmp);
        return -1;
    }
    (void)ospkg_fsync_dir_of(path);
    return 0;
}

int ospkg_lock_probe_readonly(const ospkg_ctx_t *ctx)
{
    char lock_path[OSPKG_MAX_PATH];
    if (ospkg_pkg_path(ctx, "lock", lock_path, sizeof(lock_path)) != 0) {
        return OSPKG_ERR_IO;
    }
    struct stat st;
    if (lstat(lock_path, &st) != 0) {
        return (errno == ENOENT) ? OSPKG_OK : OSPKG_ERR_IO;
    }
    if (S_ISDIR(st.st_mode)) {
        char owner_path[OSPKG_MAX_PATH];
        if (snprintf(owner_path, sizeof(owner_path), "%s/owner", lock_path) >=
            (int)sizeof(owner_path)) {
            return OSPKG_ERR_LOCK;
        }
        char *buf = NULL;
        size_t len = 0;
        if (ospkg_read_file_all(owner_path, 256, &buf, &len) != 0) {
            /* A lock directory without readable owner is treated as held. */
            return OSPKG_ERR_LOCK;
        }
        long pid_val = -1;
        char bid[64] = {0};
        char *p = buf;
        while (*p) {
            char *nl = strchr(p, '\n');
            if (nl) *nl = '\0';
            if (strncmp(p, "pid=", 4) == 0) pid_val = strtol(p + 4, NULL, 10);
            else if (strncmp(p, "boot_id=", 8) == 0) snprintf(bid, sizeof(bid), "%s", p + 8);
            if (!nl) break;
            p = nl + 1;
        }
        free(buf);
        if (bid[0] && strcmp(bid, ctx->boot_id) == 0 && pid_val > 0 &&
            kill((pid_t)pid_val, 0) == 0) {
            return OSPKG_ERR_LOCK;
        }
        return OSPKG_OK;
    }
    if (!S_ISREG(st.st_mode)) {
        return OSPKG_OK;
    }
#ifdef OS01_HOST_TEST
    int fd = open(lock_path, O_RDONLY);
    if (fd < 0) {
        return (errno == ENOENT) ? OSPKG_OK : OSPKG_ERR_IO;
    }
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        int e = errno;
        close(fd);
        if (e == EWOULDBLOCK || e == EAGAIN) {
            return OSPKG_ERR_LOCK;
        }
        return OSPKG_ERR_IO;
    }
    (void)flock(fd, LOCK_UN);
    close(fd);
#else
    char *buf = NULL;
    size_t len = 0;
    if (ospkg_read_file_all(lock_path, 256, &buf, &len) == 0) {
        long pid_val = -1;
        char bid[64] = {0};
        char *p = buf;
        while (*p) {
            char *nl = strchr(p, '\n');
            if (nl) *nl = '\0';
            if (strncmp(p, "pid=", 4) == 0) pid_val = strtol(p + 4, NULL, 10);
            else if (strncmp(p, "boot_id=", 8) == 0) snprintf(bid, sizeof(bid), "%s", p + 8);
            if (!nl) break;
            p = nl + 1;
        }
        free(buf);
        if (bid[0] && strcmp(bid, ctx->boot_id) == 0 && pid_val > 0 &&
            kill((pid_t)pid_val, 0) == 0) {
            return OSPKG_ERR_LOCK;
        }
    }
#endif
    return OSPKG_OK;
}
