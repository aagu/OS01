#include <string.h>
char *stpncpy(char *d, const char *s, size_t n) {
    size_t i = 0;
    for (; i < n && s[i]; i++)
        d[i] = s[i];
    size_t end = i;            /* index of the terminating NUL in d */
    for (; i < n; i++)
        d[i] = 0;
    return d + end;
}
