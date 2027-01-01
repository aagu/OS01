#include <stddef.h>
#include <string.h>

static inline unsigned char ascii_tolower(unsigned char c)
{
    if (c >= 'A' && c <= 'Z') {
        return (unsigned char)(c + ('a' - 'A'));
    }
    return c;
}

char *strcasestr(const char *haystack, const char *needle)
{
    const unsigned char *h = (const unsigned char *)haystack;
    const unsigned char *n = (const unsigned char *)needle;

    if (*n == '\0') {
        return (char *)haystack;
    }

    size_t nlen = strlen(needle);
    unsigned char first = ascii_tolower(n[0]);

    for (; *h != '\0'; h++) {
        if (ascii_tolower(*h) == first) {
            size_t i = 1;
            while (i < nlen && h[i] != '\0' &&
                   ascii_tolower(h[i]) == ascii_tolower(n[i])) {
                i++;
            }
            if (i == nlen) {
                return (char *)h;
            }
            if (h[i] == '\0') {
                return NULL;
            }
        }
    }
    return NULL;
}
