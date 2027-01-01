#include "ospkg.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define SNTP_PACKET_LEN      48U
#define NTP_UNIX_EPOCH_DELTA 2208988800ULL /* 1900-01-01 -> 1970-01-01 */
#define SNTP_TIMEOUT_MS      2000
#define HTTP_TIMEOUT_MS      5000
#define HTTP_HEADER_BUF_MAX  4096U

static const char *const k_default_ntp_servers[] = {
    "time.google.com",
    "time.cloudflare.com",
    "pool.ntp.org",
};

static const char *const k_default_http_date_urls[] = {
    "http://connectivitycheck.gstatic.com/generate_204",
    "http://clients3.google.com/generate_204",
};

static bool g_auto_sync_attempted = false;

#ifdef OS01_HOST_TEST
static int (*g_hook_get_rt)(uint64_t *out_epoch) = NULL;
static int (*g_hook_set_rt)(uint64_t epoch) = NULL;

void ospkg_time_set_hooks(int (*get_rt)(uint64_t *out_epoch),
                          int (*set_rt)(uint64_t epoch))
{
    g_hook_get_rt = get_rt;
    g_hook_set_rt = set_rt;
}

void ospkg_time_reset_auto_guard(void)
{
    g_auto_sync_attempted = false;
}
#endif

static int get_realtime_epoch(uint64_t *out_epoch)
{
#ifdef OS01_HOST_TEST
    if (g_hook_get_rt) {
        return g_hook_get_rt(out_epoch);
    }
#endif
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0) {
        return -1;
    }
    if (ts.tv_sec < 0) {
        *out_epoch = 0;
        return 0;
    }
    *out_epoch = (uint64_t)ts.tv_sec;
    return 0;
}

static int set_realtime_epoch(uint64_t epoch)
{
#ifdef OS01_HOST_TEST
    if (g_hook_set_rt) {
        return g_hook_set_rt(epoch);
    }
#endif
    struct timespec ts;
    ts.tv_sec = (time_t)epoch;
    ts.tv_nsec = 0;
    return clock_settime(CLOCK_REALTIME, &ts);
}

static bool is_leap_year(int y)
{
    return (y % 4 == 0 && y % 100 != 0) || (y % 400 == 0);
}

static int days_in_month(int y, int m)
{
    static const int k_mdays[12] = {
        31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31
    };
    if (m < 1 || m > 12) return 0;
    if (m == 2 && is_leap_year(y)) return 29;
    return k_mdays[m - 1];
}

static uint64_t civil_to_epoch(int y, int m, int d, int hh, int mm, int ss)
{
    int64_t yr = (m <= 2) ? ((int64_t)y - 1) : (int64_t)y;
    int64_t era = (yr >= 0 ? yr : yr - 399) / 400;
    uint64_t yoe = (uint64_t)(yr - era * 400);
    uint64_t doy = (153ULL * (uint64_t)(m + (m > 2 ? -3 : 9)) + 2ULL) / 5ULL +
                   (uint64_t)d - 1ULL;
    uint64_t doe = yoe * 365ULL + yoe / 4ULL - yoe / 100ULL + doy;
    int64_t days = era * 146097LL + (int64_t)doe - 719468LL;
    return (uint64_t)days * 86400ULL + (uint64_t)hh * 3600ULL +
           (uint64_t)mm * 60ULL + (uint64_t)ss;
}

static void format_utc_epoch(uint64_t epoch, char *out, size_t out_sz)
{
    uint64_t days = epoch / 86400ULL;
    uint64_t rem = epoch % 86400ULL;
    int hh = (int)(rem / 3600ULL);
    rem %= 3600ULL;
    int mm = (int)(rem / 60ULL);
    int ss = (int)(rem % 60ULL);

    int64_t z = (int64_t)days + 719468LL;
    int64_t era = (z >= 0 ? z : z - 146096LL) / 146097LL;
    uint64_t doe = (uint64_t)(z - era * 146097LL);
    uint64_t yoe = (doe - doe / 1460ULL + doe / 36524ULL - doe / 146096ULL) / 365ULL;
    int64_t y = (int64_t)yoe + era * 400LL;
    uint64_t doy = doe - (365ULL * yoe + yoe / 4ULL - yoe / 100ULL);
    uint64_t mp = (5ULL * doy + 2ULL) / 153ULL;
    int d = (int)(doy - (153ULL * mp + 2ULL) / 5ULL + 1ULL);
    int m = (int)(mp + (mp < 10ULL ? 3ULL : (uint64_t)-9));
    if (m <= 2) y += 1;

    snprintf(out, out_sz, "%04lld-%02d-%02d %02d:%02d:%02d UTC",
             (long long)y, m, d, hh, mm, ss);
}

static bool ascii_ieq_n(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        unsigned char ca = (unsigned char)a[i];
        unsigned char cb = (unsigned char)b[i];
        if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb - 'A' + 'a');
        if (ca != cb) return false;
    }
    return true;
}

static int parse_digits_n(const char *s, size_t n, int *out)
{
    int v = 0;
    for (size_t i = 0; i < n; i++) {
        if (s[i] < '0' || s[i] > '9') return -1;
        v = v * 10 + (s[i] - '0');
    }
    *out = v;
    return 0;
}

int ospkg_parse_sntp_reply(const uint8_t *buf, size_t len,
                           const uint8_t expected_orig[8],
                           uint64_t *out_epoch)
{
    if (!buf || !expected_orig || !out_epoch || len < SNTP_PACKET_LEN) {
        return -1;
    }

    uint8_t li = (uint8_t)((buf[0] >> 6) & 0x3U);
    uint8_t mode = (uint8_t)(buf[0] & 0x7U);
    uint8_t stratum = buf[1];

    if (li == 3U || mode != 4U || stratum == 0U || stratum > 15U) {
        return -1;
    }

    if (memcmp(buf + 24, expected_orig, 8) != 0) {
        return -1;
    }

    uint32_t tx_sec = ((uint32_t)buf[40] << 24) |
                      ((uint32_t)buf[41] << 16) |
                      ((uint32_t)buf[42] << 8)  |
                      (uint32_t)buf[43];
    uint32_t tx_frac = ((uint32_t)buf[44] << 24) |
                       ((uint32_t)buf[45] << 16) |
                       ((uint32_t)buf[46] << 8)  |
                       (uint32_t)buf[47];

    if (tx_sec == 0U && tx_frac == 0U) {
        return -1;
    }

    uint64_t epoch;
    if ((tx_sec & 0x80000000U) != 0U) {
        /* RFC 4330 Era 0: 1968..2036 */
        if ((uint64_t)tx_sec < NTP_UNIX_EPOCH_DELTA) {
            return -1;
        }
        epoch = (uint64_t)tx_sec - NTP_UNIX_EPOCH_DELTA;
    } else {
        /* RFC 4330 Era 1: 2036..2104 */
        epoch = (uint64_t)tx_sec + (0x100000000ULL - NTP_UNIX_EPOCH_DELTA);
    }

    if (epoch < OSPKG_TIME_FLOOR_EPOCH || epoch > OSPKG_TIME_CEIL_EPOCH) {
        return -1;
    }

    *out_epoch = epoch;
    return 0;
}

int ospkg_parse_http_date(const char *val, uint64_t *out_epoch)
{
    static const char *const k_wdays[7] = {
        "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"
    };
    static const char *const k_months[12] = {
        "Jan", "Feb", "Mar", "Apr", "May", "Jun",
        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
    };

    if (!val || !out_epoch) return -1;

    while (*val == ' ' || *val == '\t') val++;
    size_t len = strlen(val);
    while (len > 0 && (val[len - 1] == ' ' || val[len - 1] == '\t' ||
                       val[len - 1] == '\r' || val[len - 1] == '\n')) {
        len--;
    }

    /* Exact IMF-fixdate: "Sun, 06 Nov 1994 08:49:37 GMT" -> 29 chars */
    if (len != 29U) return -1;

    bool wday_ok = false;
    for (int i = 0; i < 7; i++) {
        if (memcmp(val, k_wdays[i], 3) == 0) {
            wday_ok = true;
            break;
        }
    }
    if (!wday_ok) return -1;
    if (val[3] != ',' || val[4] != ' ' || val[7] != ' ' ||
        val[11] != ' ' || val[16] != ' ' || val[19] != ':' ||
        val[22] != ':' || memcmp(val + 25, " GMT", 4) != 0) {
        return -1;
    }

    int day = 0, year = 0, hh = 0, mm = 0, ss = 0;
    if (parse_digits_n(val + 5, 2, &day) != 0 ||
        parse_digits_n(val + 12, 4, &year) != 0 ||
        parse_digits_n(val + 17, 2, &hh) != 0 ||
        parse_digits_n(val + 20, 2, &mm) != 0 ||
        parse_digits_n(val + 23, 2, &ss) != 0) {
        return -1;
    }

    int month = 0;
    for (int i = 0; i < 12; i++) {
        if (memcmp(val + 8, k_months[i], 3) == 0) {
            month = i + 1;
            break;
        }
    }
    if (month == 0) return -1;
    if (year < 1970 || year > 2100) return -1;
    if (day < 1 || day > days_in_month(year, month)) return -1;
    if (hh < 0 || hh > 23 || mm < 0 || mm > 59 || ss < 0 || ss > 59) return -1;

    uint64_t epoch = civil_to_epoch(year, month, day, hh, mm, ss);
    if (epoch < OSPKG_TIME_FLOOR_EPOCH || epoch > OSPKG_TIME_CEIL_EPOCH) {
        return -1;
    }

    *out_epoch = epoch;
    return 0;
}

int ospkg_parse_http_date_headers(const char *headers, size_t len,
                                  uint64_t *out_epoch)
{
    if (!headers || !out_epoch || len == 0) return -1;

    size_t pos = 0;
    while (pos < len) {
        size_t line_start = pos;
        while (pos < len && headers[pos] != '\n') pos++;
        size_t line_end = pos;
        if (pos < len && headers[pos] == '\n') pos++;
        if (line_end > line_start && headers[line_end - 1] == '\r') {
            line_end--;
        }
        size_t line_len = line_end - line_start;
        if (line_len == 0) {
            break; /* end of headers */
        }
        if (line_len > 5 && ascii_ieq_n(headers + line_start, "Date:", 5)) {
            char val[128];
            size_t vlen = line_len - 5;
            if (vlen >= sizeof(val)) vlen = sizeof(val) - 1;
            memcpy(val, headers + line_start + 5, vlen);
            val[vlen] = '\0';
            if (ospkg_parse_http_date(val, out_epoch) == 0) {
                return 0;
            }
        }
    }
    return -1;
}

static int parse_host_port(const char *host_port, const char *default_port,
                           char *host_out, size_t host_sz,
                           char *port_out, size_t port_sz)
{
    if (!host_port || !host_port[0] || !host_out || !port_out) return -1;

    const char *colon = strchr(host_port, ':');
    if (colon) {
        size_t hlen = (size_t)(colon - host_port);
        const char *pstr = colon + 1;
        size_t plen = strlen(pstr);
        if (hlen == 0 || hlen >= host_sz || plen == 0 || plen >= port_sz) {
            return -1;
        }
        memcpy(host_out, host_port, hlen);
        host_out[hlen] = '\0';
        memcpy(port_out, pstr, plen + 1);
    } else {
        size_t hlen = strlen(host_port);
        size_t plen = strlen(default_port);
        if (hlen == 0 || hlen >= host_sz || plen >= port_sz) {
            return -1;
        }
        memcpy(host_out, host_port, hlen + 1);
        memcpy(port_out, default_port, plen + 1);
    }
    return 0;
}

static void fill_sntp_nonce(uint8_t nonce[8])
{
    if (getrandom(nonce, 8, 0) == 8) {
        /* Avoid all-zero nonce */
        bool all_zero = true;
        for (int i = 0; i < 8; i++) {
            if (nonce[i] != 0) {
                all_zero = false;
                break;
            }
        }
        if (!all_zero) return;
    }
    struct timespec ts = { 0, 0 };
    (void)clock_gettime(CLOCK_MONOTONIC, &ts);
    uint64_t v = ((uint64_t)ts.tv_sec << 32) ^ (uint64_t)ts.tv_nsec ^
                 ((uint64_t)getpid() * 0x9e3779b97f4a7c15ULL);
    if (v == 0) v = 0x55aa55aa55aa55aaULL;
    for (int i = 0; i < 8; i++) {
        nonce[i] = (uint8_t)(v >> (56 - i * 8));
    }
}

static int sntp_query_server(const char *host_port, int timeout_ms,
                             uint64_t *out_epoch)
{
    char host[256];
    char port[16];
    if (parse_host_port(host_port, "123", host, sizeof(host),
                        port, sizeof(port)) != 0) {
        return -1;
    }

    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;

    struct addrinfo *res = NULL;
    if (getaddrinfo(host, port, &hints, &res) != 0 || !res) {
        return -1;
    }

    int rc = -1;
    int fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (fd < 0) {
        freeaddrinfo(res);
        return -1;
    }

    uint8_t req[SNTP_PACKET_LEN];
    memset(req, 0, sizeof(req));
    req[0] = 0x23U; /* LI=0, VN=4, Mode=3 (client) */
    uint8_t nonce[8];
    fill_sntp_nonce(nonce);
    memcpy(req + 40, nonce, 8);

    ssize_t sent = sendto(fd, req, sizeof(req), 0, res->ai_addr, res->ai_addrlen);
    if (sent == (ssize_t)sizeof(req)) {
        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        int pr = poll(&pfd, 1, timeout_ms);
        if (pr > 0 && (pfd.revents & POLLIN) != 0) {
            uint8_t rep[SNTP_PACKET_LEN + 16];
            ssize_t n = recvfrom(fd, rep, sizeof(rep), 0, NULL, NULL);
            if (n >= (ssize_t)SNTP_PACKET_LEN) {
                if (ospkg_parse_sntp_reply(rep, (size_t)n, nonce, out_epoch) == 0) {
                    rc = 0;
                }
            }
        }
    }

    close(fd);
    freeaddrinfo(res);
    return rc;
}

static int parse_http_url(const char *url,
                          char *host_out, size_t host_sz,
                          char *port_out, size_t port_sz,
                          char *path_out, size_t path_sz)
{
    if (!url || strncmp(url, "http://", 7) != 0) return -1;
    const char *p = url + 7;
    const char *slash = strchr(p, '/');
    char host_port[256];
    if (slash) {
        size_t hplen = (size_t)(slash - p);
        if (hplen == 0 || hplen >= sizeof(host_port)) return -1;
        memcpy(host_port, p, hplen);
        host_port[hplen] = '\0';
        size_t plen = strlen(slash);
        if (plen >= path_sz) return -1;
        memcpy(path_out, slash, plen + 1);
    } else {
        size_t hplen = strlen(p);
        if (hplen == 0 || hplen >= sizeof(host_port)) return -1;
        memcpy(host_port, p, hplen + 1);
        if (path_sz < 2) return -1;
        path_out[0] = '/';
        path_out[1] = '\0';
    }
    return parse_host_port(host_port, "80", host_out, host_sz, port_out, port_sz);
}

static int http_date_query_url(const char *url, uint64_t *out_epoch)
{
    char host[256];
    char port[16];
    char path[256];
    if (parse_http_url(url, host, sizeof(host), port, sizeof(port),
                       path, sizeof(path)) != 0) {
        return -1;
    }

    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;

    struct addrinfo *res = NULL;
    if (getaddrinfo(host, port, &hints, &res) != 0 || !res) {
        return -1;
    }

    int rc = -1;
    int fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (fd < 0) {
        freeaddrinfo(res);
        return -1;
    }

    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) {
        (void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }

    int cr = connect(fd, res->ai_addr, res->ai_addrlen);
    if (cr != 0 && errno != EINPROGRESS) {
        close(fd);
        freeaddrinfo(res);
        return -1;
    }

    if (cr != 0) {
        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = POLLOUT;
        pfd.revents = 0;
        int pr = poll(&pfd, 1, HTTP_TIMEOUT_MS);
        if (pr <= 0) {
            close(fd);
            freeaddrinfo(res);
            return -1;
        }
        int so_err = 0;
        socklen_t so_len = (socklen_t)sizeof(so_err);
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &so_len) != 0 || so_err != 0) {
            close(fd);
            freeaddrinfo(res);
            return -1;
        }
    }

    char req[640];
    int rlen = snprintf(req, sizeof(req),
                        "HEAD %s HTTP/1.0\r\n"
                        "Host: %s\r\n"
                        "Connection: close\r\n"
                        "\r\n",
                        path, host);
    if (rlen <= 0 || (size_t)rlen >= sizeof(req)) {
        close(fd);
        freeaddrinfo(res);
        return -1;
    }

    size_t sent = 0;
    while (sent < (size_t)rlen) {
        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = POLLOUT;
        pfd.revents = 0;
        if (poll(&pfd, 1, HTTP_TIMEOUT_MS) <= 0) {
            close(fd);
            freeaddrinfo(res);
            return -1;
        }
        ssize_t w = send(fd, req + sent, (size_t)rlen - sent, 0);
        if (w <= 0) {
            if (w < 0 && (errno == EINTR || errno == EAGAIN)) continue;
            close(fd);
            freeaddrinfo(res);
            return -1;
        }
        sent += (size_t)w;
    }

    char buf[HTTP_HEADER_BUF_MAX];
    size_t total = 0;
    while (total + 1 < sizeof(buf)) {
        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        int pr = poll(&pfd, 1, HTTP_TIMEOUT_MS);
        if (pr <= 0) break;
        ssize_t n = recv(fd, buf + total, sizeof(buf) - 1 - total, 0);
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN) continue;
            break;
        }
        if (n == 0) break;
        total += (size_t)n;
        buf[total] = '\0';
        if (strstr(buf, "\r\n\r\n") != NULL || strstr(buf, "\n\n") != NULL) {
            break;
        }
    }

    if (total > 0 && ospkg_parse_http_date_headers(buf, total, out_epoch) == 0) {
        rc = 0;
    }

    close(fd);
    freeaddrinfo(res);
    return rc;
}

int ospkg_sync_time(const ospkg_ctx_t *ctx, const char *ntp_override,
                    uint64_t *out_epoch)
{
    (void)ctx;

    const char *env_ntp = getenv("OSPKG_NTP_SERVER");
    const char *env_http = getenv("OSPKG_TIME_HTTP_URL");
    const char *selected_ntp = NULL;
    if (ntp_override && ntp_override[0]) {
        selected_ntp = ntp_override;
    } else if (env_ntp && env_ntp[0]) {
        selected_ntp = env_ntp;
    }

    uint64_t epoch = 0;
    const char *source_label = NULL;
    bool synced = false;

    /* Tier 1: SNTP v4 (UDP/123) */
    if (selected_ntp) {
        if (sntp_query_server(selected_ntp, SNTP_TIMEOUT_MS, &epoch) == 0) {
            source_label = selected_ntp;
            synced = true;
        }
    } else {
        for (size_t i = 0; i < sizeof(k_default_ntp_servers) / sizeof(k_default_ntp_servers[0]); i++) {
            if (sntp_query_server(k_default_ntp_servers[i], SNTP_TIMEOUT_MS, &epoch) == 0) {
                source_label = k_default_ntp_servers[i];
                synced = true;
                break;
            }
        }
    }

    /* Tier 2: Plaintext HTTP/1.0 HEAD Date: fallback */
    if (!synced) {
        if (env_http && env_http[0]) {
            if (http_date_query_url(env_http, &epoch) == 0) {
                source_label = env_http;
                synced = true;
            }
        } else {
            for (size_t i = 0; i < sizeof(k_default_http_date_urls) / sizeof(k_default_http_date_urls[0]); i++) {
                if (http_date_query_url(k_default_http_date_urls[i], &epoch) == 0) {
                    source_label = k_default_http_date_urls[i];
                    synced = true;
                    break;
                }
            }
        }
    }

    if (!synced) {
        fprintf(stderr, "ospkg: clock sync failed (SNTP and HTTP Date unreachable)\n");
        return OSPKG_ERR_IO;
    }

    if (set_realtime_epoch(epoch) != 0) {
        fprintf(stderr, "ospkg: clock_settime failed (errno=%d)\n", errno);
        return OSPKG_ERR_IO;
    }

    char ts_str[40];
    format_utc_epoch(epoch, ts_str, sizeof(ts_str));
    printf("ospkg: synced clock to %s (source: %s)\n", ts_str, source_label);

    if (out_epoch) {
        *out_epoch = epoch;
    }
    return OSPKG_OK;
}

void ospkg_maybe_sync_clock_for_url(const ospkg_ctx_t *ctx, const char *url)
{
    if (!url || strncmp(url, "https://", 8) != 0) {
        return;
    }
    if (ctx && ctx->no_time_sync) {
        return;
    }
    const char *env_no = getenv("OSPKG_NO_TIME_SYNC");
    if (env_no && strcmp(env_no, "1") == 0) {
        return;
    }
    if (g_auto_sync_attempted) {
        return;
    }

    uint64_t now = 0;
    if (get_realtime_epoch(&now) == 0 && now >= OSPKG_TIME_FLOOR_EPOCH) {
        return;
    }

    g_auto_sync_attempted = true;
    const char *ntp_override = (ctx && ctx->ntp_server[0]) ? ctx->ntp_server : NULL;
    if (ospkg_sync_time(ctx, ntp_override, NULL) != OSPKG_OK) {
        fprintf(stderr,
                "ospkg: warning: system clock appears invalid and automatic sync failed; "
                "TLS certificate verification may fail (try 'ospkg sync-time')\n");
    }
}
