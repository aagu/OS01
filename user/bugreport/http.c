#include "bugreport.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

static uint64_t monotonic_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0)
        return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000L);
    return 0;
}

static int wait_socket(int fd, short events, uint64_t deadline_ms)
{
    for (;;) {
        uint64_t now = monotonic_ms();
        if (now >= deadline_ms)
            return -ETIMEDOUT;
        int rem = (int)(deadline_ms - now);
        struct pollfd p = { .fd = fd, .events = events, .revents = 0 };
        int rc = poll(&p, 1, rem);
        if (rc < 0) {
            if (errno == EINTR)
                continue;
            return -errno;
        }
        if (rc == 0)
            return -ETIMEDOUT;
        if (p.revents & POLLERR)
            return -ECONNRESET;
        if ((events & POLLOUT) && (p.revents & POLLHUP))
            return -EPIPE;
        if (p.revents & (events | POLLHUP))
            return 0;
    }
}

static int send_all_nb(int fd, const void *buf, size_t len, uint64_t deadline_ms)
{
    const uint8_t *p = (const uint8_t *)buf;
    size_t off = 0;
    while (off < len) {
        int wrc = wait_socket(fd, POLLOUT, deadline_ms);
        if (wrc < 0)
            return wrc;
        ssize_t n = send(fd, p + off, len - off, 0);
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN)
                continue;
            return -errno;
        }
        if (n == 0)
            return -EPIPE;
        off += (size_t)n;
    }
    return 0;
}

int bugreport_http_upload(const struct bugreport_url *url,
                          const char *archive_path,
                          const char *filename,
                          const char *content_type,
                          const char *token,
                          int timeout_sec,
                          int *out_status,
                          char *resp_body,
                          size_t resp_body_cap)
{
    if (!url || !archive_path || !filename || !content_type || !out_status)
        return -EINVAL;

    *out_status = 0;
    if (resp_body && resp_body_cap > 0)
        resp_body[0] = '\0';

    struct stat st;
    if (stat(archive_path, &st) != 0)
        return -errno;
    if (st.st_size <= 0)
        return -EINVAL;
    uint64_t file_size = (uint64_t)st.st_size;

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(url->port);
    if (inet_aton(url->host, &addr.sin_addr) == 0)
        return -EINVAL;

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return -errno;

    int fl = fcntl(fd, F_GETFL, 0);
    if (fl >= 0)
        (void)fcntl(fd, F_SETFL, fl | O_NONBLOCK);

    uint64_t deadline_ms = monotonic_ms() + (uint64_t)timeout_sec * 1000u;

    /* Note: OS01 libc does not define SO_ERROR and kernel do_getsockopt() is a
     * no-op stub. Rely on poll(POLLOUT|POLLERR|POLLHUP) + first send/recv error. */
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        if (errno != EINPROGRESS && errno != EAGAIN) {
            int e = errno;
            close(fd);
            return -e;
        }
        int crc = wait_socket(fd, POLLOUT, deadline_ms);
        if (crc < 0) {
            close(fd);
            return crc;
        }
    }

    char header[1024];
    int hlen;
    if (token && token[0] != '\0') {
        hlen = snprintf(header, sizeof(header),
                        "POST %s HTTP/1.1\r\n"
                        "Host: %s:%u\r\n"
                        "User-Agent: OS01-bugreport/0.1\r\n"
                        "Content-Type: %s\r\n"
                        "Content-Length: %llu\r\n"
                        "X-Bugreport-Filename: %s\r\n"
                        "X-Bugreport-Token: %s\r\n"
                        "Connection: close\r\n\r\n",
                        url->path, url->host, (unsigned)url->port,
                        content_type, (unsigned long long)file_size,
                        filename, token);
    } else {
        hlen = snprintf(header, sizeof(header),
                        "POST %s HTTP/1.1\r\n"
                        "Host: %s:%u\r\n"
                        "User-Agent: OS01-bugreport/0.1\r\n"
                        "Content-Type: %s\r\n"
                        "Content-Length: %llu\r\n"
                        "X-Bugreport-Filename: %s\r\n"
                        "Connection: close\r\n\r\n",
                        url->path, url->host, (unsigned)url->port,
                        content_type, (unsigned long long)file_size,
                        filename);
    }
    if (hlen < 0 || (size_t)hlen >= sizeof(header)) {
        close(fd);
        return -ENAMETOOLONG;
    }

    int rc = send_all_nb(fd, header, (size_t)hlen, deadline_ms);
    if (rc < 0) {
        close(fd);
        return rc;
    }

    int afd = open(archive_path, O_RDONLY);
    if (afd < 0) {
        int e = errno;
        close(fd);
        return -e;
    }

    uint8_t *io_buf = (uint8_t *)malloc(BUGREPORT_IO_BUF_SIZE);
    if (!io_buf) {
        close(afd);
        close(fd);
        return -ENOMEM;
    }

    uint64_t sent = 0;
    while (sent < file_size) {
        ssize_t n = read(afd, io_buf, BUGREPORT_IO_BUF_SIZE);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            rc = -errno;
            break;
        }
        if (n == 0)
            break;
        rc = send_all_nb(fd, io_buf, (size_t)n, deadline_ms);
        if (rc < 0)
            break;
        sent += (uint64_t)n;
    }
    free(io_buf);
    close(afd);

    if (rc < 0) {
        close(fd);
        return rc;
    }

    /* Read HTTP response */
    char resp[1024];
    size_t rlen = 0;
    uint64_t resp_deadline = monotonic_ms() + (uint64_t)timeout_sec * 1000u;
    while (rlen + 1u < sizeof(resp)) {
        int wrc = wait_socket(fd, POLLIN, resp_deadline);
        if (wrc < 0) {
            if (rlen > 0)
                break;
            close(fd);
            return wrc;
        }
        ssize_t n = recv(fd, resp + rlen, sizeof(resp) - 1u - rlen, 0);
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN)
                continue;
            if (rlen > 0)
                break;
            int e = errno;
            close(fd);
            return -e;
        }
        if (n == 0)
            break;
        rlen += (size_t)n;
    }
    close(fd);
    resp[rlen] = '\0';

    if (strncmp(resp, "HTTP/1.", 7) != 0)
        return -EPROTO;
    const char *sp = strchr(resp, ' ');
    if (!sp)
        return -EPROTO;
    *out_status = atoi(sp + 1);

    const char *body_start = strstr(resp, "\r\n\r\n");
    if (body_start && resp_body && resp_body_cap > 0) {
        body_start += 4;
        snprintf(resp_body, resp_body_cap, "%s", body_start);
    }

    return (*out_status >= 200 && *out_status < 300) ? 0 : -EIO;
}
