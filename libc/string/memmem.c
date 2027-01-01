#include <stddef.h>
#include <stdint.h>
#include <string.h>

/*
 * Two-Way string matching algorithm (Crochemore & Perrin, 1991) for
 * O(haystacklen + needlelen) worst-case time and O(1) auxiliary space.
 */
static size_t max_suffix(const unsigned char *x, size_t m, int rev, size_t *period)
{
    size_t ms = (size_t)-1;
    size_t j = 0;
    size_t k = 1;
    size_t p = 1;

    while (j + k < m) {
        unsigned char a = x[j + k];
        unsigned char b = x[ms + k];
        int cmp;
        if (a == b) {
            cmp = 0;
        } else if (rev ? (a > b) : (a < b)) {
            cmp = -1;
        } else {
            cmp = 1;
        }

        if (cmp < 0) {
            j += k;
            k = 1;
            p = j - ms;
        } else if (cmp == 0) {
            if (k != p) {
                k++;
            } else {
                j += p;
                k = 1;
            }
        } else {
            ms = j;
            j = ms + 1;
            k = 1;
            p = 1;
        }
    }

    *period = p;
    return ms;
}

void *memmem(const void *haystack, size_t haystacklen,
             const void *needle, size_t needlelen)
{
    const unsigned char *h = (const unsigned char *)haystack;
    const unsigned char *n = (const unsigned char *)needle;

    if (needlelen == 0) {
        return (void *)h;
    }
    if (haystacklen < needlelen) {
        return NULL;
    }
    if (needlelen == 1) {
        return memchr(h, n[0], haystacklen);
    }

    size_t p1 = 1, p2 = 1;
    size_t ms1 = max_suffix(n, needlelen, 0, &p1);
    size_t ms2 = max_suffix(n, needlelen, 1, &p2);

    size_t ell, p;
    if (ms1 + 1 > ms2 + 1) {
        ell = ms1 + 1;
        p = p1;
    } else {
        ell = ms2 + 1;
        p = p2;
    }

    if (memcmp(n, n + p, ell) == 0) {
        size_t pos = 0;
        size_t mem = 0;
        while (pos <= haystacklen - needlelen) {
            size_t i = (ell > mem) ? ell : mem;
            while (i < needlelen && n[i] == h[pos + i]) {
                i++;
            }
            if (i < needlelen) {
                pos += i - ell + 1;
                mem = 0;
            } else {
                size_t j = ell;
                while (j > mem && n[j - 1] == h[pos + j - 1]) {
                    j--;
                }
                if (j <= mem) {
                    return (void *)(h + pos);
                }
                pos += p;
                mem = needlelen - p;
            }
        }
    } else {
        size_t q = (ell > needlelen - ell ? ell : needlelen - ell) + 1;
        size_t pos = 0;
        while (pos <= haystacklen - needlelen) {
            size_t i = ell;
            while (i < needlelen && n[i] == h[pos + i]) {
                i++;
            }
            if (i < needlelen) {
                pos += i - ell + 1;
            } else {
                size_t j = ell;
                while (j > 0 && n[j - 1] == h[pos + j - 1]) {
                    j--;
                }
                if (j == 0) {
                    return (void *)(h + pos);
                }
                pos += q;
            }
        }
    }

    return NULL;
}
