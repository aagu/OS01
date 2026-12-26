/* hosttests/mock/ext2_offline.c
 *
 * Compiled strictly with host POSIX headers (isolated from OS01 libc headers).
 */
#define _POSIX_C_SOURCE 200809L

#include "ext2_offline.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define OFFLINE_TIMEOUT_MS 30000

static int write_all(int fd, const uint8_t *buf, size_t len)
{
    size_t done = 0;
    while (done < len) {
        ssize_t n = write(fd, buf + done, len - done);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -errno;
        }
        if (n == 0)
            return -EIO;
        done += (size_t)n;
    }
    return 0;
}

static int read_all(int fd, uint8_t *buf, size_t len)
{
    size_t done = 0;
    while (done < len) {
        ssize_t n = read(fd, buf + done, len - done);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -errno;
        }
        if (n == 0)
            return -EIO;
        done += (size_t)n;
    }
    /* Ensure no trailing bytes exist beyond expected image size. */
    uint8_t extra;
    ssize_t tail = read(fd, &extra, 1);
    if (tail > 0)
        return -EIO;
    if (tail < 0 && errno != EINTR)
        return -errno;
    return 0;
}

static int64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000LL);
}

static int run_tool(char *const argv[], char *diag, size_t diag_cap)
{
    int pfd[2];
    if (pipe(pfd) != 0)
        return -errno;

    pid_t pid = fork();
    if (pid < 0) {
        int err = -errno;
        close(pfd[0]);
        close(pfd[1]);
        return err;
    }

    if (pid == 0) {
        close(pfd[0]);
        if (dup2(pfd[1], STDOUT_FILENO) < 0 || dup2(pfd[1], STDERR_FILENO) < 0)
            _exit(126);
        close(pfd[1]);
        (void)setenv("LC_ALL", "C", 1);
        execvp(argv[0], argv);
        _exit(errno == ENOENT ? 127 : 126);
    }

    close(pfd[1]);
    int flags = fcntl(pfd[0], F_GETFL, 0);
    if (flags >= 0)
        (void)fcntl(pfd[0], F_SETFL, flags | O_NONBLOCK);

    size_t diag_used = 0;
    if (diag && diag_cap > 0)
        diag[0] = '\0';

    int64_t deadline = now_ms() + OFFLINE_TIMEOUT_MS;
    int status = 0;
    int exited = 0;
    int timed_out = 0;

    while (!exited) {
        int64_t rem = deadline - now_ms();
        if (rem <= 0) {
            timed_out = 1;
            kill(pid, SIGKILL);
            break;
        }
        struct pollfd pf = {.fd = pfd[0], .events = POLLIN, .revents = 0};
        (void)poll(&pf, 1, rem > 50 ? 50 : (int)rem);

        char tmp[512];
        for (;;) {
            ssize_t r = read(pfd[0], tmp, sizeof(tmp));
            if (r > 0) {
                if (diag && diag_cap > 1 && diag_used < diag_cap - 1) {
                    size_t copy = (size_t)r;
                    if (copy > (diag_cap - 1) - diag_used)
                        copy = (diag_cap - 1) - diag_used;
                    memcpy(diag + diag_used, tmp, copy);
                    diag_used += copy;
                    diag[diag_used] = '\0';
                }
            } else {
                break;
            }
        }

        pid_t w = waitpid(pid, &status, WNOHANG);
        if (w == pid) {
            exited = 1;
        } else if (w < 0 && errno != EINTR) {
            int err = -errno;
            kill(pid, SIGKILL);
            (void)waitpid(pid, &status, 0);
            close(pfd[0]);
            return err;
        }
    }

    if (timed_out) {
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
        close(pfd[0]);
        return -ETIMEDOUT;
    }

    /* Drain remaining pipe output */
    for (;;) {
        char tmp[512];
        ssize_t r = read(pfd[0], tmp, sizeof(tmp));
        if (r > 0) {
            if (diag && diag_cap > 1 && diag_used < diag_cap - 1) {
                size_t copy = (size_t)r;
                if (copy > (diag_cap - 1) - diag_used)
                    copy = (diag_cap - 1) - diag_used;
                memcpy(diag + diag_used, tmp, copy);
                diag_used += copy;
                diag[diag_used] = '\0';
            }
        } else {
            break;
        }
    }
    close(pfd[0]);

    if (WIFEXITED(status)) {
        int code = WEXITSTATUS(status);
        if (code == 0)
            return 0;
        if (code == 127)
            return -ENOENT;
        return -EIO;
    }
    return -EIO;
}

static int make_temp_image(char *dir_buf, size_t dir_cap,
                           char *img_buf, size_t img_cap)
{
    if (dir_cap < 32 || img_cap < 64)
        return -EINVAL;
    strcpy(dir_buf, "/tmp/os01-ext2-XXXXXX");
    if (!mkdtemp(dir_buf))
        return -errno;
    int n = snprintf(img_buf, img_cap, "%s/image.ext2", dir_buf);
    if (n <= 0 || (size_t)n >= img_cap) {
        (void)rmdir(dir_buf);
        return -ENAMETOOLONG;
    }
    return 0;
}

static void cleanup_temp_image(const char *dir_path, const char *img_path)
{
    if (img_path && img_path[0])
        (void)unlink(img_path);
    if (dir_path && dir_path[0])
        (void)rmdir(dir_path);
}

int ext2_offline_format(uint8_t *img, size_t bytes)
{
    if (!img || bytes < (1024u * 1024u) || (bytes % 4096u) != 0u)
        return -EINVAL;

    char dir_path[64], img_path[96];
    int rc = make_temp_image(dir_path, sizeof(dir_path), img_path, sizeof(img_path));
    if (rc != 0)
        return rc;

    int fd = open(img_path, O_RDWR | O_CREAT | O_EXCL, 0600);
    if (fd < 0) {
        rc = -errno;
        cleanup_temp_image(dir_path, img_path);
        return rc;
    }
    if (ftruncate(fd, (off_t)bytes) != 0) {
        rc = -errno;
        close(fd);
        cleanup_temp_image(dir_path, img_path);
        return rc;
    }
    close(fd);

    char *argv[] = {
        "mke2fs", "-t", "ext2", "-F", "-q",
        "-b", "4096", "-I", "128", "-N", "128",
        "-O", "none,filetype", img_path, NULL
    };
    char diag[2048];
    rc = run_tool(argv, diag, sizeof(diag));
    if (rc != 0) {
        fprintf(stderr, "[ext2_offline_format] rc=%d diag=%s\n", rc, diag);
        cleanup_temp_image(dir_path, img_path);
        return rc;
    }

    fd = open(img_path, O_RDONLY);
    if (fd < 0) {
        rc = -errno;
        cleanup_temp_image(dir_path, img_path);
        return rc;
    }
    rc = read_all(fd, img, bytes);
    close(fd);
    cleanup_temp_image(dir_path, img_path);
    return rc;
}

int ext2_offline_check(const uint8_t *img, size_t bytes)
{
    if (!img || bytes < (1024u * 1024u) || (bytes % 4096u) != 0u)
        return -EINVAL;

    char dir_path[64], img_path[96];
    int rc = make_temp_image(dir_path, sizeof(dir_path), img_path, sizeof(img_path));
    if (rc != 0)
        return rc;

    int fd = open(img_path, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd < 0) {
        rc = -errno;
        cleanup_temp_image(dir_path, img_path);
        return rc;
    }
    rc = write_all(fd, img, bytes);
    close(fd);
    if (rc != 0) {
        cleanup_temp_image(dir_path, img_path);
        return rc;
    }

    char *argv[] = {"e2fsck", "-fn", img_path, NULL};
    char diag[2048];
    rc = run_tool(argv, diag, sizeof(diag));

    /* Verify tool did not mutate the image file. */
    uint8_t *after = (uint8_t *)malloc(bytes);
    if (!after) {
        cleanup_temp_image(dir_path, img_path);
        return -ENOMEM;
    }
    fd = open(img_path, O_RDONLY);
    if (fd < 0) {
        int err = -errno;
        free(after);
        cleanup_temp_image(dir_path, img_path);
        return rc != 0 ? rc : err;
    }
    int rrc = read_all(fd, after, bytes);
    close(fd);
    int mutated = (rrc != 0 || memcmp(img, after, bytes) != 0);
    free(after);
    cleanup_temp_image(dir_path, img_path);

    if (rc != 0)
        return rc;
    if (mutated)
        return -EIO;
    /* e2fsprogs 1.47.x may exit 0 under -fn for summary-only mismatches
     * (e.g. s_free_blocks_count) after printing "Fix? no". Reject those too. */
    if (strstr(diag, "Fix? no") != NULL || strstr(diag, "wrong (") != NULL)
        return -EIO;
    return 0;
}
