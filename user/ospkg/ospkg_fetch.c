#include "ospkg.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define OSPKG_FETCH_ERRBUF_CAP 256u

static uint32_t g_fetch_timeout_override = 0;
static uint32_t g_fetch_retries = OSPKG_FETCH_DEFAULT_RETRIES;

void ospkg_fetch_set_policy(uint32_t max_time_sec, uint32_t retries)
{
    if (max_time_sec != 0) {
        if (max_time_sec < OSPKG_FETCH_MIN_TIMEOUT_SEC) {
            max_time_sec = OSPKG_FETCH_MIN_TIMEOUT_SEC;
        } else if (max_time_sec > OSPKG_FETCH_MAX_TIMEOUT_SEC) {
            max_time_sec = OSPKG_FETCH_MAX_TIMEOUT_SEC;
        }
    }
    if (retries > OSPKG_FETCH_MAX_RETRIES) {
        retries = OSPKG_FETCH_MAX_RETRIES;
    }
    g_fetch_timeout_override = max_time_sec;
    g_fetch_retries = retries;
}

static const char *find_curl_bin(void)
{
#ifdef OS01_HOST_TEST
    const char *override = getenv("OSPKG_TEST_CURL_BIN");
    if (override && override[0]) {
        return override;
    }
#endif
    struct stat st;
    if (stat("/bin/curl", &st) == 0) return "/bin/curl";
    if (stat("/usr/bin/curl", &st) == 0) return "/usr/bin/curl";
    return "/bin/curl";
}

static bool is_wouldblock(int err)
{
    if (err == EAGAIN) return true;
#ifdef EWOULDBLOCK
    if (err == EWOULDBLOCK) return true;
#endif
    return false;
}

static void set_nonblock(int fd)
{
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) {
        (void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }
}

static void append_errbuf(char *errbuf, size_t *errlen, const uint8_t *data, size_t n)
{
    for (size_t i = 0; i < n && *errlen < OSPKG_FETCH_ERRBUF_CAP; i++) {
        char c = (char)data[i];
        if (c == '\r' || c == '\n' || c == '\t') {
            c = ' ';
        } else if ((unsigned char)c < 0x20u || (unsigned char)c >= 0x7fu) {
            continue;
        }
        if (c == ' ' && (*errlen == 0 || errbuf[*errlen - 1] == ' ')) {
            continue;
        }
        errbuf[(*errlen)++] = c;
    }
    errbuf[*errlen] = '\0';
}

static void trim_trailing_space(char *s)
{
    size_t n = strlen(s);
    while (n > 0 && s[n - 1] == ' ') {
        s[--n] = '\0';
    }
}

static bool errbuf_has_http_code_class(const char *errbuf, const char *needle)
{
    if (!errbuf || !errbuf[0]) return false;
    const char *p = errbuf;
    size_t nlen = strlen(needle);
    while ((p = strstr(p, needle)) != NULL) {
        bool left_ok = (p == errbuf) || (p[-1] == ' ' || p[-1] == ':');
        char after = p[nlen];
        bool right_ok = (after == '\0' || after == ' ' || after == ',' ||
                         after == ';' || after == ')' ||
                         (nlen == 1 && after >= '0' && after <= '9'));
        if (left_ok && right_ok) {
            return true;
        }
        p += nlen;
    }
    return false;
}

static bool is_retryable_curl_exit(int exit_code, const char *errbuf)
{
    switch (exit_code) {
    case 6:  /* Could not resolve host */
    case 7:  /* Failed to connect */
    case 18: /* Partial file */
    case 28: /* Operation timeout / speed-limit stall */
    case 52: /* Empty reply from server */
    case 55: /* Failed sending network data */
    case 56: /* Failure in receiving network data */
        return true;
    case 22: /* HTTP page not retrieved (-f) */
        if (errbuf_has_http_code_class(errbuf, "429") ||
            errbuf_has_http_code_class(errbuf, "500") ||
            errbuf_has_http_code_class(errbuf, "502") ||
            errbuf_has_http_code_class(errbuf, "503") ||
            errbuf_has_http_code_class(errbuf, "504")) {
            return true;
        }
        return false;
    case 127: /* curl missing */
    default:
        return false;
    }
}

static void fetch_backoff_sleep(uint32_t attempt_idx)
{
#ifdef OS01_HOST_TEST
    const char *ns = getenv("OSPKG_TEST_NO_SLEEP");
    if (ns && ns[0] && strcmp(ns, "0") != 0) {
        return;
    }
#endif
    unsigned int secs = 1u << (attempt_idx < 2u ? attempt_idx : 2u); /* 1s, 2s, 4s */
    (void)sleep(secs);
}

static pid_t spawn_curl(const char *url, uint32_t timeout_sec,
                        int outpipe[2], int errpipe[2])
{
    char timeout_buf[16];
    snprintf(timeout_buf, sizeof(timeout_buf), "%u", timeout_sec);

    pid_t pid = fork();
    if (pid != 0) {
        return pid;
    }

    dup2(outpipe[1], STDOUT_FILENO);
    dup2(errpipe[1], STDERR_FILENO);
    close(outpipe[0]);
    close(outpipe[1]);
    close(errpipe[0]);
    close(errpipe[1]);

    const char *cbin = find_curl_bin();
    char *const argv_c[] = {
        (char *)"curl",
        (char *)"-f",
        (char *)"-s",
        (char *)"-S",
        (char *)"-L",
        (char *)"--connect-timeout", (char *)"15",
        (char *)"--speed-limit", (char *)"1024",
        (char *)"--speed-time", (char *)"30",
        (char *)"--max-time", timeout_buf,
        (char *)"-o", (char *)"-",
        (char *)url,
        NULL
    };
#ifdef OS01_HOST_TEST
    const char *state_env = getenv("OSPKG_TEST_CURL_STATE");
    char state_kv[512];
    char *envp_c[3];
    int ei = 0;
    envp_c[ei++] = (char *)"PATH=/bin:/usr/bin:/sbin:/usr/sbin";
    if (state_env && state_env[0]) {
        snprintf(state_kv, sizeof(state_kv), "OSPKG_TEST_CURL_STATE=%s", state_env);
        envp_c[ei++] = state_kv;
    }
    envp_c[ei] = NULL;
    execve(cbin, argv_c, envp_c);
#else
    char *const envp_c[] = { (char *)"PATH=/bin:/usr/bin:/sbin:/usr/sbin", NULL };
    execve(cbin, argv_c, envp_c);
#endif
    _exit(127);
}

static int wait_child_status(pid_t pid, bool kill_first, int *exit_code_out)
{
    if (kill_first) {
        (void)kill(pid, SIGKILL);
    }
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    if (exit_code_out) {
        if (WIFEXITED(st)) {
            *exit_code_out = WEXITSTATUS(st);
        } else if (WIFSIGNALED(st)) {
            *exit_code_out = 128 + WTERMSIG(st);
        } else {
            *exit_code_out = -1;
        }
    }
    return st;
}

static int write_all_fd(int dfd, const uint8_t *buf, size_t n)
{
    size_t off = 0;
    while (off < n) {
        ssize_t w = write(dfd, buf + off, n - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            return OSPKG_ERR_IO;
        }
        off += (size_t)w;
    }
    return OSPKG_OK;
}

static int fetch_url_once(const char *url, const char *part_path,
                          uint64_t max_bytes, uint32_t timeout_sec,
                          int *curl_exit_out, char *errbuf, size_t errbuf_sz)
{
    *curl_exit_out = -1;
    errbuf[0] = '\0';
    (void)unlink(part_path);

    int outpipe[2];
    int errpipe[2];
    if (pipe(outpipe) != 0) {
        return OSPKG_ERR_IO;
    }
    if (pipe(errpipe) != 0) {
        close(outpipe[0]);
        close(outpipe[1]);
        return OSPKG_ERR_IO;
    }

    pid_t pid = spawn_curl(url, timeout_sec, outpipe, errpipe);
    if (pid < 0) {
        close(outpipe[0]);
        close(outpipe[1]);
        close(errpipe[0]);
        close(errpipe[1]);
        return OSPKG_ERR_IO;
    }

    close(outpipe[1]);
    close(errpipe[1]);
    int rfd = outpipe[0];
    int efd = errpipe[0];
    set_nonblock(rfd);
    set_nonblock(efd);

    int dfd = open(part_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (dfd < 0) {
        close(rfd);
        close(efd);
        (void)wait_child_status(pid, true, curl_exit_out);
        return OSPKG_ERR_IO;
    }

    uint8_t buf[8192];
    uint8_t ebuf[512];
    uint64_t total = 0;
    size_t errlen = 0;
    int rc = OSPKG_OK;
    bool out_open = true;
    bool err_open = true;

    while (out_open || err_open) {
        struct pollfd pfds[2];
        int nfds = 0;
        int out_idx = -1;
        int err_idx = -1;
        if (out_open) {
            out_idx = nfds;
            pfds[nfds].fd = rfd;
            pfds[nfds].events = POLLIN;
            pfds[nfds].revents = 0;
            nfds++;
        }
        if (err_open) {
            err_idx = nfds;
            pfds[nfds].fd = efd;
            pfds[nfds].events = POLLIN;
            pfds[nfds].revents = 0;
            nfds++;
        }

        int pr = poll(pfds, (nfds_t)nfds, -1);
        if (pr < 0) {
            if (errno == EINTR) continue;
            rc = OSPKG_ERR_IO;
            break;
        }

        if (out_idx >= 0 && (pfds[out_idx].revents & (POLLIN | POLLHUP | POLLERR))) {
            for (;;) {
                ssize_t r = read(rfd, buf, sizeof(buf));
                if (r < 0) {
                    if (errno == EINTR) continue;
                    if (is_wouldblock(errno)) break;
                    rc = OSPKG_ERR_IO;
                    break;
                }
                if (r == 0) {
                    out_open = false;
                    break;
                }
                total += (uint64_t)r;
                if (total > max_bytes) {
                    rc = OSPKG_ERR_VERIFY;
                    break;
                }
                if (write_all_fd(dfd, buf, (size_t)r) != OSPKG_OK) {
                    rc = OSPKG_ERR_IO;
                    break;
                }
                ospkg_progress_download_update(total);
            }
            if (rc != OSPKG_OK) break;
        }

        if (err_idx >= 0 && (pfds[err_idx].revents & (POLLIN | POLLHUP | POLLERR))) {
            for (;;) {
                ssize_t r = read(efd, ebuf, sizeof(ebuf));
                if (r < 0) {
                    if (errno == EINTR) continue;
                    if (is_wouldblock(errno)) break;
                    err_open = false;
                    break;
                }
                if (r == 0) {
                    err_open = false;
                    break;
                }
                if (errbuf_sz > 1) {
                    append_errbuf(errbuf, &errlen, ebuf, (size_t)r);
                }
            }
        }
    }

    close(rfd);
    close(efd);
    trim_trailing_space(errbuf);

    if (rc != OSPKG_OK) {
        close(dfd);
        unlink(part_path);
        (void)wait_child_status(pid, true, curl_exit_out);
        return rc;
    }

    int st = wait_child_status(pid, false, curl_exit_out);
    if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
        close(dfd);
        unlink(part_path);
        return OSPKG_ERR_IO;
    }

    if (fsync(dfd) != 0 || close(dfd) != 0) {
        unlink(part_path);
        return OSPKG_ERR_IO;
    }
    return OSPKG_OK;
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
            if (write_all_fd(dfd, buf, (size_t)r) != OSPKG_OK) {
                close(sfd);
                close(dfd);
                unlink(part_path);
                return OSPKG_ERR_IO;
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

    uint32_t timeout_sec = g_fetch_timeout_override
                               ? g_fetch_timeout_override
                               : OSPKG_FETCH_DEFAULT_TIMEOUT_SEC;
    uint32_t max_attempts = 1u + g_fetch_retries;
    char errbuf[OSPKG_FETCH_ERRBUF_CAP + 1];

    for (uint32_t attempt = 0; attempt < max_attempts; attempt++) {
        int curl_exit = -1;
        int rc = fetch_url_once(url, part_path, max_bytes, timeout_sec,
                                &curl_exit, errbuf, sizeof(errbuf));
        if (rc == OSPKG_OK) {
            if (rename(part_path, dest_path) != 0) {
                unlink(part_path);
                return OSPKG_ERR_IO;
            }
            (void)ospkg_fsync_dir_of(dest_path);
            return OSPKG_OK;
        }
        if (rc == OSPKG_ERR_VERIFY) {
            fprintf(stderr, "ospkg: fetch %s exceeded size limit (%llu bytes)\n",
                    url, (unsigned long long)max_bytes);
            return OSPKG_ERR_VERIFY;
        }

        bool can_retry = (attempt + 1u < max_attempts) &&
                         is_retryable_curl_exit(curl_exit, errbuf);
        if (can_retry) {
            fprintf(stderr, "ospkg: fetch %s failed (curl exit %d%s%s), retrying (%u/%u)...\n",
                    url, curl_exit,
                    errbuf[0] ? ": " : "", errbuf[0] ? errbuf : "",
                    attempt + 1u, g_fetch_retries);
            fetch_backoff_sleep(attempt);
            continue;
        }

        fprintf(stderr, "ospkg: fetch %s failed (curl exit %d%s%s)\n",
                url, curl_exit,
                errbuf[0] ? ": " : "", errbuf[0] ? errbuf : "");
        return rc;
    }
    return OSPKG_ERR_IO;
}

#ifdef OS01_HOST_TEST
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
#endif

static int fetch_url_mem_once(const char *url, size_t max_bytes,
                              uint32_t timeout_sec,
                              char **out_buf, size_t *out_len,
                              int *curl_exit_out, char *errbuf, size_t errbuf_sz)
{
    *curl_exit_out = -1;
    errbuf[0] = '\0';
    *out_buf = NULL;
    *out_len = 0;

    int outpipe[2];
    int errpipe[2];
    if (pipe(outpipe) != 0) {
        return OSPKG_ERR_IO;
    }
    if (pipe(errpipe) != 0) {
        close(outpipe[0]);
        close(outpipe[1]);
        return OSPKG_ERR_IO;
    }

    pid_t pid = spawn_curl(url, timeout_sec, outpipe, errpipe);
    if (pid < 0) {
        close(outpipe[0]);
        close(outpipe[1]);
        close(errpipe[0]);
        close(errpipe[1]);
        return OSPKG_ERR_IO;
    }

    close(outpipe[1]);
    close(errpipe[1]);
    int rfd = outpipe[0];
    int efd = errpipe[0];
    set_nonblock(rfd);
    set_nonblock(efd);

    size_t cap = 4096;
    if (cap > max_bytes + 1) cap = max_bytes + 1;
    char *buf = (char *)malloc(cap);
    if (!buf) {
        close(rfd);
        close(efd);
        (void)wait_child_status(pid, true, curl_exit_out);
        return OSPKG_ERR_IO;
    }

    size_t len = 0;
    size_t errlen = 0;
    uint8_t ebuf[512];
    int rc = OSPKG_OK;
    bool out_open = true;
    bool err_open = true;

    while (out_open || err_open) {
        struct pollfd pfds[2];
        int nfds = 0;
        int out_idx = -1;
        int err_idx = -1;
        if (out_open) {
            out_idx = nfds;
            pfds[nfds].fd = rfd;
            pfds[nfds].events = POLLIN;
            pfds[nfds].revents = 0;
            nfds++;
        }
        if (err_open) {
            err_idx = nfds;
            pfds[nfds].fd = efd;
            pfds[nfds].events = POLLIN;
            pfds[nfds].revents = 0;
            nfds++;
        }

        int pr = poll(pfds, (nfds_t)nfds, -1);
        if (pr < 0) {
            if (errno == EINTR) continue;
            rc = OSPKG_ERR_IO;
            break;
        }

        if (out_idx >= 0 && (pfds[out_idx].revents & (POLLIN | POLLHUP | POLLERR))) {
            for (;;) {
                if (len + 1 >= cap) {
                    if (len >= max_bytes) {
                        char extra;
                        ssize_t xr = read(rfd, &extra, 1);
                        if (xr < 0) {
                            if (errno == EINTR) continue;
                            if (is_wouldblock(errno)) break;
                            rc = OSPKG_ERR_IO;
                            break;
                        }
                        if (xr == 0) {
                            out_open = false;
                            break;
                        }
                        rc = OSPKG_ERR_VERIFY;
                        break;
                    }
                    size_t ncap = cap * 2;
                    if (ncap > max_bytes + 1) ncap = max_bytes + 1;
                    char *nbuf = (char *)realloc(buf, ncap);
                    if (!nbuf) {
                        rc = OSPKG_ERR_IO;
                        break;
                    }
                    buf = nbuf;
                    cap = ncap;
                }
                size_t avail = cap - 1 - len;
                ssize_t r = read(rfd, buf + len, avail);
                if (r < 0) {
                    if (errno == EINTR) continue;
                    if (is_wouldblock(errno)) break;
                    rc = OSPKG_ERR_IO;
                    break;
                }
                if (r == 0) {
                    out_open = false;
                    break;
                }
                len += (size_t)r;
            }
            if (rc != OSPKG_OK) break;
        }

        if (err_idx >= 0 && (pfds[err_idx].revents & (POLLIN | POLLHUP | POLLERR))) {
            for (;;) {
                ssize_t r = read(efd, ebuf, sizeof(ebuf));
                if (r < 0) {
                    if (errno == EINTR) continue;
                    if (is_wouldblock(errno)) break;
                    err_open = false;
                    break;
                }
                if (r == 0) {
                    err_open = false;
                    break;
                }
                if (errbuf_sz > 1) {
                    append_errbuf(errbuf, &errlen, ebuf, (size_t)r);
                }
            }
        }
    }

    close(rfd);
    close(efd);
    trim_trailing_space(errbuf);

    if (rc != OSPKG_OK) {
        free(buf);
        (void)wait_child_status(pid, true, curl_exit_out);
        return rc;
    }

    int st = wait_child_status(pid, false, curl_exit_out);
    if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
        free(buf);
        return OSPKG_ERR_IO;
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

    uint32_t timeout_sec = g_fetch_timeout_override
                               ? g_fetch_timeout_override
                               : OSPKG_FETCH_DEFAULT_MEM_TIMEOUT_SEC;
    uint32_t max_attempts = 1u + g_fetch_retries;
    char errbuf[OSPKG_FETCH_ERRBUF_CAP + 1];

    for (uint32_t attempt = 0; attempt < max_attempts; attempt++) {
        int curl_exit = -1;
        int rc = fetch_url_mem_once(url, max_bytes, timeout_sec,
                                    out_buf, out_len,
                                    &curl_exit, errbuf, sizeof(errbuf));
        if (rc == OSPKG_OK) {
            return OSPKG_OK;
        }
        if (rc == OSPKG_ERR_VERIFY) {
            fprintf(stderr, "ospkg: fetch %s exceeded size limit (%zu bytes)\n",
                    url, max_bytes);
            return OSPKG_ERR_VERIFY;
        }

        bool can_retry = (attempt + 1u < max_attempts) &&
                         is_retryable_curl_exit(curl_exit, errbuf);
        if (can_retry) {
            fprintf(stderr, "ospkg: fetch %s failed (curl exit %d%s%s), retrying (%u/%u)...\n",
                    url, curl_exit,
                    errbuf[0] ? ": " : "", errbuf[0] ? errbuf : "",
                    attempt + 1u, g_fetch_retries);
            fetch_backoff_sleep(attempt);
            continue;
        }

        fprintf(stderr, "ospkg: fetch %s failed (curl exit %d%s%s)\n",
                url, curl_exit,
                errbuf[0] ? ": " : "", errbuf[0] ? errbuf : "");
        return rc;
    }
    return OSPKG_ERR_IO;
}
