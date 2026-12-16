/* config/tinycc/tcc_os01_compat.c — minimal runtime helpers for TinyCC on OS01. */
#include <stdint.h>

long double ldexpl(long double x, int exp)
{
    if (x == 0.0L || exp == 0 || x != x)
        return x;

    while (exp >= 512) {
        x *= 0x1p512L;
        exp -= 512;
        if (x == x * 2.0L)
            return x;
    }
    while (exp <= -512) {
        x *= 0x1p-512L;
        exp += 512;
        if (x == 0.0L)
            return x;
    }

    if (exp > 0) {
        long double factor = 2.0L;
        unsigned int e = (unsigned int)exp;
        while (e) {
            if (e & 1U)
                x *= factor;
            e >>= 1;
            if (e)
                factor *= factor;
        }
    } else if (exp < 0) {
        long double factor = 0.5L;
        unsigned int e = (unsigned int)(-exp);
        while (e) {
            if (e & 1U)
                x *= factor;
            e >>= 1;
            if (e)
                factor *= factor;
        }
    }
    return x;
}

#ifdef __aarch64__
int __unordtf2(long double a, long double b)
{
    union {
        long double ld;
        struct { uint64_t lo, hi; } u;
    } ua = { a }, ub = { b };
    int a_nan = ((ua.u.hi & 0x7fff000000000000ULL) == 0x7fff000000000000ULL) &&
                (((ua.u.hi & 0x0000ffffffffffffULL) != 0) || (ua.u.lo != 0));
    int b_nan = ((ub.u.hi & 0x7fff000000000000ULL) == 0x7fff000000000000ULL) &&
                (((ub.u.hi & 0x0000ffffffffffffULL) != 0) || (ub.u.lo != 0));
    return a_nan || b_nan;
}

void __clear_cache(void *beg, void *end)
{
    uintptr_t start = (uintptr_t)beg;
    uintptr_t stop  = (uintptr_t)end;
    uint64_t ctr = 0;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    uintptr_t dline = (uintptr_t)4U << ((ctr >> 16) & 0xfU);
    uintptr_t iline = (uintptr_t)4U << (ctr & 0xfU);

    for (uintptr_t p = start & ~(dline - 1); p < stop; p += dline)
        __asm__ volatile("dc cvau, %0" :: "r"(p) : "memory");
    __asm__ volatile("dsb ish" ::: "memory");

    for (uintptr_t p = start & ~(iline - 1); p < stop; p += iline)
        __asm__ volatile("ic ivau, %0" :: "r"(p) : "memory");
    __asm__ volatile("dsb ish" ::: "memory");
    __asm__ volatile("isb" ::: "memory");
}
#endif
