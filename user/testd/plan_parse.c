#include "plan_parse.h"

#include <stdlib.h>
#include <string.h>

static void copy_str(char *dst, size_t cap, const char *src, size_t len)
{
    if (cap == 0u)
        return;
    size_t n = (len < cap - 1u) ? len : (cap - 1u);
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static int parse_step_line(const char *line, size_t len, struct testd_step *st)
{
    memset(st, 0, sizeof(*st));
    st->timeout_s = 30u;
    st->required = 1;

    const char *p = line;
    const char *end = line + len;

    while (p < end) {
        while (p < end && (*p == ' ' || *p == '\t'))
            p++;
        if (p >= end)
            break;

        if ((size_t)(end - p) >= 4u && strncmp(p, "cmd=", 4) == 0) {
            p += 4;
            copy_str(st->cmd, sizeof(st->cmd), p, (size_t)(end - p));
            break;
        }

        const char *tok_start = p;
        while (p < end && *p != ' ' && *p != '\t')
            p++;
        size_t tlen = (size_t)(p - tok_start);

        if (tlen > 3u && strncmp(tok_start, "id=", 3) == 0) {
            copy_str(st->id, sizeof(st->id), tok_start + 3, tlen - 3u);
        } else if (tlen > 8u && strncmp(tok_start, "timeout=", 8) == 0) {
            char num[16];
            copy_str(num, sizeof(num), tok_start + 8, tlen - 8u);
            long v = strtol(num, NULL, 10);
            if (v <= 0)
                return -1;
            st->timeout_s = (uint32_t)v;
        } else if (tlen > 4u && strncmp(tok_start, "req=", 4) == 0) {
            if (tok_start[4] == '0')
                st->required = 0;
            else if (tok_start[4] == '1')
                st->required = 1;
            else
                return -1;
        } else {
            return -1;
        }
    }

    if (st->id[0] == '\0' || st->cmd[0] == '\0')
        return -1;
    return 0;
}

int testd_parse_plan(const char *text, size_t len, struct testd_plan *out)
{
    if (!text || !out)
        return -1;
    memset(out, 0, sizeof(*out));
    copy_str(out->suite, sizeof(out->suite), "testd", 5u);

    const char *p = text;
    const char *end = text + len;

    while (p < end) {
        const char *nl = p;
        while (nl < end && *nl != '\n')
            nl++;
        size_t llen = (size_t)(nl - p);
        if (llen > 0u && p[llen - 1u] == '\r')
            llen--;

        /* Trim leading whitespace */
        const char *s = p;
        while (llen > 0u && (*s == ' ' || *s == '\t')) {
            s++;
            llen--;
        }

        if (llen > 0u && s[0] != '#') {
            if (llen > 6u && strncmp(s, "suite=", 6) == 0) {
                copy_str(out->suite, sizeof(out->suite), s + 6, llen - 6u);
            } else if (llen > 5u && strncmp(s, "mode=", 5) == 0) {
                if (llen == 16u && strncmp(s + 5, "interactive", 11) == 0) {
                    out->interactive = 1;
                } else if (llen == 9u && strncmp(s + 5, "plan", 4) == 0) {
                    out->interactive = 0;
                } else {
                    return -1;
                }
            } else if (llen > 5u && strncmp(s, "step ", 5) == 0) {
                if (out->step_count >= TESTD_MAX_STEPS)
                    return -1;
                if (parse_step_line(s + 5, llen - 5u, &out->steps[out->step_count]) != 0)
                    return -1;
                out->step_count++;
            } else {
                return -1;
            }
        }

        p = (nl < end) ? (nl + 1) : end;
    }

    return 0;
}
