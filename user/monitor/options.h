#ifndef MONITOR_OPTIONS_H
#define MONITOR_OPTIONS_H

/* Decimal values are bounded to keep the accumulator in range. */
static inline int monitor_parse_count(const char *s, int *out)
{
    if (!s || !*s)
        return -1;
    int value = 0;
    for (; *s; ++s) {
        if (*s < '0' || *s > '9')
            return -1;
        value = value * 10 + (*s - '0');
        if (value > 1000000)
            return -1;
    }
    *out = value;
    return 0;
}

#endif
