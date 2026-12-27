#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <uapi/wm_control.h>

#define WMCLIP_PATH "/dev/wm/clipboard"

static int read_stdin_bounded(uint8_t *buf, size_t max_bytes, size_t *out_len)
{
    size_t total = 0;
    while (total <= max_bytes) {
        size_t want = (max_bytes + 1u) - total;
        ssize_t n = read(STDIN_FILENO, buf + total, want);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            fprintf(stderr, "wmclip: read failed: errno=%d\n", errno);
            return -1;
        }
        if (n == 0)
            break;
        total += (size_t)n;
    }
    if (total > max_bytes) {
        fprintf(stderr, "wmclip: input exceeds %u bytes\n", (unsigned)max_bytes);
        return -1;
    }
    *out_len = total;
    return 0;
}

int main(int argc, char **argv)
{
    bool clear_only = false;
    if (argc == 1) {
        clear_only = false;
    } else if (argc == 2 && strcmp(argv[1], "--clear") == 0) {
        clear_only = true;
    } else {
        fprintf(stderr, "usage: wmclip [--clear]\n");
        return 2;
    }

    uint8_t buf[WM_CTL_CLIP_MAX + 1u];
    size_t len = 0;
    if (!clear_only) {
        if (read_stdin_bounded(buf, WM_CTL_CLIP_MAX, &len) != 0)
            return 1;
        if (len == 0)
            clear_only = true;
    }

    int fd = open(WMCLIP_PATH, O_WRONLY | O_CLOEXEC);
    if (fd < 0) {
        fprintf(stderr, "wmclip: open %s failed: errno=%d\n", WMCLIP_PATH, errno);
        return 1;
    }

    int rc = 0;
    if (clear_only) {
        if (ioctl(fd, WM_CTL_CLEAR, (uint64_t)0) < 0) {
            fprintf(stderr, "wmclip: clear failed: errno=%d\n", errno);
            rc = 1;
        }
    } else {
        ssize_t written = write(fd, buf, len);
        if (written < 0) {
            fprintf(stderr, "wmclip: write failed: errno=%d\n", errno);
            rc = 1;
        } else if ((size_t)written != len) {
            fprintf(stderr, "wmclip: short write (%ld/%zu)\n", (long)written, len);
            rc = 1;
        }
    }

    close(fd);
    return rc;
}
