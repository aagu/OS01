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

static const char *find_curl_bin(void)
{
    struct stat st;
    if (stat("/bin/curl", &st) == 0) return "/bin/curl";
    if (stat("/usr/bin/curl", &st) == 0) return "/usr/bin/curl";
    return "/bin/curl";
}

int ospkg_fetch_url(const char *url, const char *dest_path, uint64_t max_bytes)
{
    char part_path[OSPKG_MAX_PATH];
    int n = snprintf(part_path, sizeof(part_path), "%s.part", dest_path);
    if (n < 0 || (size_t)n >= sizeof(part_path)) {
        return OSPKG_ERR_IO;
    }

    /* Always unlink stale .part before starting */
    (void)unlink(part_path);

#ifdef OS01_HOST_TEST
    if (strncmp(url, "file://", 7) == 0) {
        const char *src = url + 7;
        int sfd = open(src, O_RDONLY);
        if (sfd < 0) {
            return OSPKG_ERR_IO;
        }
        int dfd = open(part_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (dfd < 0) {
            close(sfd);
            return OSPKG_ERR_IO;
        }
        uint8_t buf[8192];
        uint64_t total = 0;
        for (;;) {
            ssize_t r = read(sfd, buf, sizeof(buf));
            if (r < 0) {
                if (errno == EINTR) continue;
                close(sfd);
                close(dfd);
                unlink(part_path);
                return OSPKG_ERR_IO;
            }
            if (r == 0) break;
            total += (uint64_t)r;
            if (total > max_bytes) {
                close(sfd);
                close(dfd);
                unlink(part_path);
                return OSPKG_ERR_VERIFY;
            }
            size_t off = 0;
            while (off < (size_t)r) {
                ssize_t w = write(dfd, buf + off, (size_t)r - off);
                if (w < 0) {
                    if (errno == EINTR) continue;
                    close(sfd);
                    close(dfd);
                    unlink(part_path);
                    return OSPKG_ERR_IO;
                }
                off += (size_t)w;
            }
            ospkg_progress_download_update(total);
        }
        close(sfd);
        if (fsync(dfd) != 0 || close(dfd) != 0) {
            unlink(part_path);
            return OSPKG_ERR_IO;
        }
        if (rename(part_path, dest_path) != 0) {
            unlink(part_path);
            return OSPKG_ERR_IO;
        }
        (void)ospkg_fsync_dir_of(dest_path);
        return OSPKG_OK;
    }
#endif

    int pipefd[2];
    if (pipe(pipefd) != 0) {
        return OSPKG_ERR_IO;
    }

    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return OSPKG_ERR_IO;
    }
    if (pid == 0) {
        dup2(pipefd[1], STDOUT_FILENO);
        close(pipefd[0]);
        close(pipefd[1]);
        const char *cbin = find_curl_bin();
        char *const argv_c[] = {
            (char *)"curl",
            (char *)"-f",
            (char *)"-s",
            (char *)"-L",
            (char *)"--max-time", (char *)"180",
            (char *)"-o", (char *)"-",
            (char *)url,
            NULL
        };
        char *const envp_c[] = { (char *)"PATH=/bin:/usr/bin:/sbin:/usr/sbin", NULL };
        execve(cbin, argv_c, envp_c);
        _exit(127);
    }

    close(pipefd[1]);
    int rfd = pipefd[0];

    int dfd = open(part_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (dfd < 0) {
        close(rfd);
        kill(pid, SIGKILL);
        int st = 0;
        while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
        return OSPKG_ERR_IO;
    }

    uint8_t buf[8192];
    uint64_t total = 0;
    int rc = OSPKG_OK;

    for (;;) {
        ssize_t r = read(rfd, buf, sizeof(buf));
        if (r < 0) {
            if (errno == EINTR) continue;
            rc = OSPKG_ERR_IO;
            break;
        }
        if (r == 0) {
            break;
        }
        total += (uint64_t)r;
        if (total > max_bytes) {
            rc = OSPKG_ERR_VERIFY;
            break;
        }
        size_t off = 0;
        while (off < (size_t)r) {
            ssize_t w = write(dfd, buf + off, (size_t)r - off);
            if (w < 0) {
                if (errno == EINTR) continue;
                rc = OSPKG_ERR_IO;
                break;
            }
            off += (size_t)w;
        }
        if (rc != OSPKG_OK) break;
        ospkg_progress_download_update(total);
    }

    close(rfd);
    if (rc != OSPKG_OK) {
        close(dfd);
        unlink(part_path);
        kill(pid, SIGKILL);
        int st = 0;
        while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
        return rc;
    }

    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
        close(dfd);
        unlink(part_path);
        return OSPKG_ERR_IO;
    }

    if (fsync(dfd) != 0 || close(dfd) != 0) {
        unlink(part_path);
        return OSPKG_ERR_IO;
    }
    if (rename(part_path, dest_path) != 0) {
        unlink(part_path);
        return OSPKG_ERR_IO;
    }
    (void)ospkg_fsync_dir_of(dest_path);
    return OSPKG_OK;
}

static int read_fd_into_mem(int fd, size_t max_bytes, char **out_buf, size_t *out_len)
{
    size_t cap = 4096;
    if (cap > max_bytes + 1) cap = max_bytes + 1;
    char *buf = (char *)malloc(cap);
    if (!buf) return OSPKG_ERR_IO;
    size_t len = 0;

    for (;;) {
        if (len + 1 >= cap) {
            if (len >= max_bytes) {
                /* Probe one extra byte to detect overflow cleanly */
                char extra;
                ssize_t pr = read(fd, &extra, 1);
                if (pr < 0) {
                    if (errno == EINTR) continue;
                    free(buf);
                    return OSPKG_ERR_IO;
                }
                if (pr == 0) break;
                free(buf);
                return OSPKG_ERR_VERIFY;
            }
            size_t ncap = cap * 2;
            if (ncap > max_bytes + 1) ncap = max_bytes + 1;
            char *nbuf = (char *)realloc(buf, ncap);
            if (!nbuf) {
                free(buf);
                return OSPKG_ERR_IO;
            }
            buf = nbuf;
            cap = ncap;
        }
        size_t avail = cap - 1 - len;
        ssize_t r = read(fd, buf + len, avail);
        if (r < 0) {
            if (errno == EINTR) continue;
            free(buf);
            return OSPKG_ERR_IO;
        }
        if (r == 0) break;
        len += (size_t)r;
    }

    buf[len] = '\0';
    *out_buf = buf;
    *out_len = len;
    return OSPKG_OK;
}

int ospkg_fetch_url_mem(const char *url, size_t max_bytes,
                        char **out_buf, size_t *out_len)
{
    if (!url || !out_buf || !out_len || max_bytes == 0) {
        return OSPKG_ERR_IO;
    }
    *out_buf = NULL;
    *out_len = 0;

#ifdef OS01_HOST_TEST
    if (strncmp(url, "file://", 7) == 0) {
        int sfd = open(url + 7, O_RDONLY);
        if (sfd < 0) return OSPKG_ERR_IO;
        int rc = read_fd_into_mem(sfd, max_bytes, out_buf, out_len);
        close(sfd);
        return rc;
    }
#endif

    int pipefd[2];
    if (pipe(pipefd) != 0) {
        return OSPKG_ERR_IO;
    }

    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return OSPKG_ERR_IO;
    }
    if (pid == 0) {
        dup2(pipefd[1], STDOUT_FILENO);
        close(pipefd[0]);
        close(pipefd[1]);
        const char *cbin = find_curl_bin();
        char *const argv_c[] = {
            (char *)"curl",
            (char *)"-f",
            (char *)"-s",
            (char *)"-L",
            (char *)"--max-time", (char *)"180",
            (char *)"-o", (char *)"-",
            (char *)url,
            NULL
        };
        char *const envp_c[] = { (char *)"PATH=/bin:/usr/bin:/sbin:/usr/sbin", NULL };
        execve(cbin, argv_c, envp_c);
        _exit(127);
    }

    close(pipefd[1]);
    int rfd = pipefd[0];
    int rc = read_fd_into_mem(rfd, max_bytes, out_buf, out_len);
    close(rfd);

    if (rc != OSPKG_OK) {
        kill(pid, SIGKILL);
        int st = 0;
        while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
        return rc;
    }

    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
        free(*out_buf);
        *out_buf = NULL;
        *out_len = 0;
        return OSPKG_ERR_IO;
    }
    return OSPKG_OK;
}
