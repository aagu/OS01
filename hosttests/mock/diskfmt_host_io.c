#define _POSIX_C_SOURCE 200809L

#include "diskfmt_host_io.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/wait.h>
#include <unistd.h>

int host_img_create(const char *tag, uint64_t size_bytes, char *path_out, size_t path_cap)
{
    snprintf(path_out, path_cap, "/tmp/os01_test_diskfmt_%s_%d.img",
             tag, (int)getpid());
    int fd = open(path_out, O_RDWR | O_CREAT | O_TRUNC, 0600);
    if (fd < 0)
        return -1;
    if (ftruncate(fd, (off_t)size_bytes) < 0) {
        close(fd);
        unlink(path_out);
        return -1;
    }
    return fd;
}

void host_img_destroy(int fd, const char *path)
{
    if (fd >= 0)
        close(fd);
    if (path && path[0] != '\0')
        unlink(path);
}

int host_img_pread(int fd, uint64_t off, void *buf, size_t len)
{
    uint8_t *p = (uint8_t *)buf;
    size_t done = 0;
    while (done < len) {
        ssize_t n = pread(fd, p + done, len - done, (off_t)(off + done));
        if (n <= 0)
            return -EIO;
        done += (size_t)n;
    }
    return 0;
}

int host_img_pwrite(int fd, uint64_t off, const void *buf, size_t len)
{
    const uint8_t *p = (const uint8_t *)buf;
    size_t done = 0;
    while (done < len) {
        ssize_t n = pwrite(fd, p + done, len - done, (off_t)(off + done));
        if (n <= 0)
            return -EIO;
        done += (size_t)n;
    }
    return 0;
}

int host_img_fsync(int fd)
{
    return fsync(fd) == 0 ? 0 : -EIO;
}

int host_img_run_fsck(const char *tool_path, const char *arg1, const char *img_path)
{
    if (access(tool_path, X_OK) != 0)
        return 0;

    pid_t pid = fork();
    if (pid < 0)
        return -1;
    if (pid == 0) {
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            close(devnull);
        }
        execl(tool_path, tool_path, arg1, img_path, (char *)NULL);
        _exit(127);
    }
    int status = 0;
    if (waitpid(pid, &status, 0) < 0)
        return -1;
    if (!WIFEXITED(status))
        return -1;
    return WEXITSTATUS(status);
}
