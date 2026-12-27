/* test_wm_control.c — testd-only syscall boundary probe for /dev/wm/{resize,clipboard}.
 *
 * Modes:
 *   absent  - verify opening both nodes fails with ENODEV when WM is not running
 *   fd      - verify real syscalls: writev, zero-len, lseek, F_SETFL, O_CLOEXEC,
 *             dup snapshot sharing, E2BIG, EBADF, EINVAL, WM_CTL_CLEAR
 *   restart <ready_file> <go_file>
 *           - open /dev/wm/clipboard, create ready_file, wait for go_file,
 *             then verify old fd returns ENODEV while newly opened fd works.
 */

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>

#include <uapi/wm_control.h>

#define RESIZE_PATH "/dev/wm/resize"
#define CLIP_PATH   "/dev/wm/clipboard"

static int fail_errno(const char *msg, int got, int expected)
{
    fprintf(stderr, "FAIL: %s (got=%d expected=%d)\n", msg, got, expected);
    return 1;
}

static int mode_absent(void)
{
    const char *paths[2] = { RESIZE_PATH, CLIP_PATH };
    for (int i = 0; i < 2; i++) {
        errno = 0;
        int fd = open(paths[i], O_RDONLY);
        if (fd >= 0) {
            close(fd);
            return fail_errno("open without WM should fail", 0, ENODEV);
        }
        if (errno != ENODEV)
            return fail_errno(paths[i], errno, ENODEV);
    }
    printf("OK absent\n");
    return 0;
}

static int mode_fd(void)
{
    /* O_APPEND must be rejected with EINVAL. */
    errno = 0;
    int fd = open(CLIP_PATH, O_WRONLY | O_APPEND);
    if (fd >= 0) {
        close(fd);
        return fail_errno("open O_APPEND", 0, EINVAL);
    }
    if (errno != EINVAL)
        return fail_errno("open O_APPEND errno", errno, EINVAL);

    /* O_CLOEXEC sets FD_CLOEXEC. */
    fd = open(CLIP_PATH, O_RDWR | O_CLOEXEC);
    if (fd < 0)
        return fail_errno("open CLIP O_RDWR|O_CLOEXEC", errno, 0);
    int fd_flags = fcntl(fd, F_GETFD, 0);
    if (fd_flags < 0 || (fd_flags & FD_CLOEXEC) == 0) {
        close(fd);
        return fail_errno("F_GETFD missing FD_CLOEXEC", fd_flags, FD_CLOEXEC);
    }

    /* lseek returns ESPIPE. */
    errno = 0;
    if (lseek(fd, 0, SEEK_SET) != -1 || errno != ESPIPE) {
        close(fd);
        return fail_errno("lseek ESPIPE", errno, ESPIPE);
    }

    /* F_SETFL rejects O_APPEND. */
    errno = 0;
    if (fcntl(fd, F_SETFL, O_APPEND) != -1 || errno != EINVAL) {
        close(fd);
        return fail_errno("F_SETFL O_APPEND", errno, EINVAL);
    }

    /* Zero-length read/write allow NULL. */
    if (write(fd, NULL, 0) != 0) {
        close(fd);
        return fail_errno("zero-length write NULL", errno, 0);
    }
    if (read(fd, NULL, 0) != 0) {
        close(fd);
        return fail_errno("zero-length read NULL", errno, 0);
    }

    /* Multi-segment writev rejected with EINVAL before first write. */
    const char a[] = "abc", b[] = "def";
    struct iovec iov2[2] = {
        { (void *)a, 3 },
        { (void *)b, 3 },
    };
    errno = 0;
    if (writev(fd, iov2, 2) != -1 || errno != EINVAL) {
        close(fd);
        return fail_errno("multi-segment writev", errno, EINVAL);
    }

    /* Single-segment writev succeeds atomically. */
    struct iovec iov1[1] = { { (void *)"snap-v1", 7 } };
    if (writev(fd, iov1, 1) != 7) {
        close(fd);
        return fail_errno("single-segment writev", errno, 7);
    }

    /* Over-limit write returns E2BIG. */
    uint8_t big[WM_CTL_CLIP_MAX + 1u];
    memset(big, 'x', sizeof(big));
    errno = 0;
    if (write(fd, big, sizeof(big)) != -1 || errno != E2BIG) {
        close(fd);
        return fail_errno("write 3841 E2BIG", errno, E2BIG);
    }

    /* dup shares snapshot cursor even after clipboard is replaced. */
    int rfd1 = open(CLIP_PATH, O_RDONLY);
    if (rfd1 < 0) {
        close(fd);
        return fail_errno("open rfd1", errno, 0);
    }
    int rfd2 = dup(rfd1);
    if (rfd2 < 0) {
        close(rfd1);
        close(fd);
        return fail_errno("dup rfd1", errno, 0);
    }
    char part[16];
    memset(part, 0, sizeof(part));
    if (read(rfd1, part, 4) != 4 || memcmp(part, "snap", 4) != 0) {
        close(rfd2);
        close(rfd1);
        close(fd);
        return fail_errno("read first 4", errno, 4);
    }
    if (write(fd, "snap-v2", 7) != 7) {
        close(rfd2);
        close(rfd1);
        close(fd);
        return fail_errno("write snap-v2", errno, 7);
    }
    memset(part, 0, sizeof(part));
    if (read(rfd2, part, 16) != 3 || memcmp(part, "-v1", 3) != 0) {
        close(rfd2);
        close(rfd1);
        close(fd);
        return fail_errno("dup shared snapshot tail", errno, 3);
    }
    close(rfd2);
    close(rfd1);

    /* WM_CTL_CLEAR clears clipboard. */
    if (ioctl(fd, WM_CTL_CLEAR, (uint64_t)0) < 0) {
        close(fd);
        return fail_errno("WM_CTL_CLEAR", errno, 0);
    }
    int rfd3 = open(CLIP_PATH, O_RDONLY);
    if (rfd3 < 0) {
        close(fd);
        return fail_errno("open rfd3", errno, 0);
    }
    if (read(rfd3, part, sizeof(part)) != 0) {
        close(rfd3);
        close(fd);
        return fail_errno("read after clear EOF", errno, 0);
    }
    close(rfd3);

    /* Direction errors: write on O_RDONLY -> EBADF. */
    rfd3 = open(CLIP_PATH, O_RDONLY);
    if (rfd3 >= 0) {
        errno = 0;
        if (write(rfd3, "x", 1) != -1 || errno != EBADF) {
            close(rfd3);
            close(fd);
            return fail_errno("write on O_RDONLY EBADF", errno, EBADF);
        }
        close(rfd3);
    }

    close(fd);
    printf("OK fd\n");
    return 0;
}

static int mode_restart(const char *ready_path, const char *go_path)
{
    int old_fd = open(CLIP_PATH, O_RDWR | O_CLOEXEC);
    if (old_fd < 0)
        return fail_errno("restart open old_fd", errno, 0);

    int rf = open(ready_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (rf < 0) {
        close(old_fd);
        return fail_errno("create ready_path", errno, 0);
    }
    (void)write(rf, "READY\n", 6);
    close(rf);

    for (int i = 0; i < 600; i++) {
        int gf = open(go_path, O_RDONLY);
        if (gf >= 0) {
            close(gf);
            break;
        }
        struct timespec ts = { .tv_sec = 0, .tv_nsec = 50000000L };
        nanosleep(&ts, NULL);
    }

    errno = 0;
    char ch = 0;
    if (read(old_fd, &ch, 1) != -1 || errno != ENODEV) {
        close(old_fd);
        return fail_errno("old_fd read after restart ENODEV", errno, ENODEV);
    }
    close(old_fd);

    int new_fd = open(CLIP_PATH, O_RDWR | O_CLOEXEC);
    if (new_fd < 0)
        return fail_errno("restart open new_fd", errno, 0);
    if (write(new_fd, "restarted", 9) != 9) {
        close(new_fd);
        return fail_errno("restart write new_fd", errno, 9);
    }
    close(new_fd);
    printf("OK restart\n");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "absent") == 0)
        return mode_absent();
    if (argc == 2 && strcmp(argv[1], "fd") == 0)
        return mode_fd();
    if (argc == 4 && strcmp(argv[1], "restart") == 0)
        return mode_restart(argv[2], argv[3]);
    fprintf(stderr, "usage: test_wm_control absent|fd|restart <ready> <go>\n");
    return 2;
}
