#include <stddef.h>
#include <string.h>

void *memrchr(const void *s, int c, size_t n)
{
    const unsigned char *p = (const unsigned char *)s;
    unsigned char ch = (unsigned char)c;

    while (n > 0) {
        n--;
        if (p[n] == ch) {
            return (void *)(p + n);
        }
    }
    return NULL;
}
