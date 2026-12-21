#include "bugreport.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

void bugreport_config_init(struct bugreport_config *cfg)
{
    if (!cfg)
        return;
    memset(cfg, 0, sizeof(*cfg));
    cfg->timeout_sec = BUGREPORT_DEFAULT_TIMEOUT;
}

static void trim_ws(char *s)
{
    if (!s)
        return;
    char *start = s;
    while (*start && isspace((unsigned char)*start))
        start++;
    if (start != s)
        memmove(s, start, strlen(start) + 1u);
    size_t len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1u])) {
        s[len - 1u] = '\0';
        len--;
    }
}

int bugreport_config_parse_buf(const char *buf, struct bugreport_config *cfg)
{
    if (!buf || !cfg)
        return -EINVAL;

    const char *p = buf;
    char line[384];
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        if (len >= sizeof(line))
            len = sizeof(line) - 1u;
        memcpy(line, p, len);
        line[len] = '\0';
        p = nl ? (nl + 1) : (p + len);

        trim_ws(line);
        if (line[0] == '\0' || line[0] == '#')
            continue;

        char *eq = strchr(line, '=');
        if (!eq)
            continue;
        *eq = '\0';
        char *key = line;
        char *val = eq + 1;
        trim_ws(key);
        trim_ws(val);

        if (strcmp(key, "server") == 0) {
            snprintf(cfg->server_url, sizeof(cfg->server_url), "%s", val);
        } else if (strcmp(key, "token") == 0) {
            snprintf(cfg->token, sizeof(cfg->token), "%s", val);
        } else if (strcmp(key, "timeout") == 0 && val[0] != '\0') {
            char *end = NULL;
            long t = strtol(val, &end, 10);
            if (end && *end == '\0' && t >= 1 && t <= BUGREPORT_MAX_TIMEOUT)
                cfg->timeout_sec = (int)t;
        }
    }
    return 0;
}

int bugreport_config_load_file(const char *path, struct bugreport_config *cfg)
{
    if (!path || !cfg)
        return -EINVAL;
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return -errno;

    char buf[2048];
    size_t total = 0;
    while (total + 1u < sizeof(buf)) {
        ssize_t n = read(fd, buf + total, sizeof(buf) - 1u - total);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            int e = errno;
            close(fd);
            return -e;
        }
        if (n == 0)
            break;
        total += (size_t)n;
    }
    close(fd);
    buf[total] = '\0';
    return bugreport_config_parse_buf(buf, cfg);
}

int bugreport_parse_url(const char *url, struct bugreport_url *out)
{
    if (!url || !out)
        return -EINVAL;
    memset(out, 0, sizeof(*out));

    if (strncmp(url, "http://", 7) != 0)
        return -EINVAL;

    const char *host_start = url + 7;
    if (*host_start == '\0' || *host_start == '/' || *host_start == ':')
        return -EINVAL;

    const char *slash = strchr(host_start, '/');
    const char *authority_end = slash ? slash : (host_start + strlen(host_start));
    const char *colon = NULL;
    for (const char *c = host_start; c < authority_end; c++) {
        if (*c == ':') {
            colon = c;
            break;
        }
    }

    size_t host_len = colon ? (size_t)(colon - host_start)
                            : (size_t)(authority_end - host_start);
    if (host_len == 0 || host_len >= sizeof(out->host))
        return -EINVAL;
    memcpy(out->host, host_start, host_len);
    out->host[host_len] = '\0';

    if (colon) {
        const char *port_str = colon + 1;
        size_t port_len = (size_t)(authority_end - port_str);
        if (port_len == 0 || port_len > 5)
            return -EINVAL;
        unsigned long port_val = 0;
        for (size_t i = 0; i < port_len; i++) {
            if (port_str[i] < '0' || port_str[i] > '9')
                return -EINVAL;
            port_val = port_val * 10u + (unsigned long)(port_str[i] - '0');
        }
        if (port_val < 1u || port_val > 65535u)
            return -EINVAL;
        out->port = (uint16_t)port_val;
    } else {
        out->port = 80;
    }

    if (slash) {
        size_t plen = strlen(slash);
        while (plen > 1u && slash[plen - 1u] == '/')
            plen--;
        static const char suffix[] = "/api/v1/reports";
        size_t slen = sizeof(suffix) - 1u;
        if (plen == 1u && slash[0] == '/') {
            snprintf(out->path, sizeof(out->path), "%s", suffix);
        } else if (plen >= slen &&
                   memcmp(slash + plen - slen, suffix, slen) == 0) {
            if (plen >= sizeof(out->path))
                return -EINVAL;
            memcpy(out->path, slash, plen);
            out->path[plen] = '\0';
        } else {
            if (plen + slen >= sizeof(out->path))
                return -EINVAL;
            memcpy(out->path, slash, plen);
            memcpy(out->path + plen, suffix, slen + 1u);
        }
    } else {
        snprintf(out->path, sizeof(out->path), "/api/v1/reports");
    }

    return 0;
}

size_t bugreport_json_escape(const char *src, char *dst, size_t dst_cap)
{
    if (!dst || dst_cap == 0)
        return 0;
    if (!src) {
        dst[0] = '\0';
        return 0;
    }

    size_t out = 0;
    for (const unsigned char *p = (const unsigned char *)src; *p; p++) {
        const char *rep = NULL;
        char ubuf[7];
        switch (*p) {
        case '"':  rep = "\\\""; break;
        case '\\': rep = "\\\\"; break;
        case '\b': rep = "\\b";  break;
        case '\f': rep = "\\f";  break;
        case '\n': rep = "\\n";  break;
        case '\r': rep = "\\r";  break;
        case '\t': rep = "\\t";  break;
        default:
            if (*p < 0x20u) {
                snprintf(ubuf, sizeof(ubuf), "\\u%04x", (unsigned)*p);
                rep = ubuf;
            }
            break;
        }
        if (rep) {
            size_t rlen = strlen(rep);
            if (out + rlen >= dst_cap)
                break;
            memcpy(dst + out, rep, rlen);
            out += rlen;
        } else {
            if (out + 1u >= dst_cap)
                break;
            dst[out++] = (char)*p;
        }
    }
    dst[out] = '\0';
    return out;
}
