/*
 * dyn_m1.c — DYNLINK-M1 end-to-end guest fixture.
 *
 * Links 10 shared libraries via relative DT_NEEDED across:
 *   - default /lib (libm1_0..5, libm1_9: --hash-style=gnu)
 *   - DT_RUNPATH=$ORIGIN/../opt/test/m1lib (libm1_6..7: --hash-style=both)
 *   - LD_LIBRARY_PATH=/opt/test/m1env (libm1_8: --hash-style=sysv)
 *   - cross-path (st_dev, st_ino) dedup (dyn_m1 -> libm1_9.so,
 *     libm1_0.so -> /lib/libm1_9.so)
 *   - >80-byte exported symbol resolution
 */

#include <stdint.h>

#define SYS_write 1L
#define SYS_exit  2L

extern int m1_fn_0(void);
extern int m1_fn_1(void);
extern int m1_fn_2(void);
extern int m1_fn_3(void);
extern int m1_fn_4(void);
extern int m1_fn_5(void);
extern int m1_fn_6(void);
extern int m1_fn_7(void);
extern int m1_fn_8(void);
extern int m1_fn_9(void);
extern int *m1_shared_counter_ptr(void);
extern int *m1_0_get_9_ptr(void);
extern int m1_very_long_exported_symbol_name_exceeding_sixty_four_bytes_for_zero_copy_validation_check(void);

static long sysc3(long n, long a, long b, long c)
{
    long r;
#if defined(__aarch64__)
    register long x8 __asm__("x8") = n;
    register long x0 __asm__("x0") = a;
    register long x1 __asm__("x1") = b;
    register long x2 __asm__("x2") = c;
    __asm__ __volatile__("svc #0"
                         : "=r"(x0)
                         : "0"(x0), "r"(x1), "r"(x2), "r"(x8)
                         : "memory", "cc");
    r = x0;
#else
    __asm__ __volatile__("int $0x80"
                         : "=a"(r)
                         : "a"(n), "D"(a), "S"(b), "d"(c)
                         : "memory");
#endif
    return r;
}

static void put_line(const char *s, unsigned len)
{
    sysc3(SYS_write, 1, (long)s, (long)len);
}

static void exit_raw(long code)
{
    sysc3(SYS_exit, code, 0, 0);
    for (;;)
        ;
}

void interp_probe_main(uint64_t orig_rsp)
{
    (void)orig_rsp;

    int sum = m1_fn_0() + m1_fn_1() + m1_fn_2() + m1_fn_3() + m1_fn_4() +
              m1_fn_5() + m1_fn_6() + m1_fn_7() + m1_fn_8() + m1_fn_9();
    if (sum != 1045) {
        put_line("[DYNM1-FAIL-SUM]\n", 17);
        exit_raw(81);
    }

    int long_v = m1_very_long_exported_symbol_name_exceeding_sixty_four_bytes_for_zero_copy_validation_check();
    if (long_v != 777) {
        put_line("[DYNM1-FAIL-LONG]\n", 18);
        exit_raw(82);
    }

    int *p_direct = m1_shared_counter_ptr();
    int *p_via_0 = m1_0_get_9_ptr();
    if (!p_direct || p_direct != p_via_0 || *p_direct != 909) {
        put_line("[DYNM1-FAIL-DEDUP]\n", 19);
        exit_raw(83);
    }

    put_line("[DYNM1-OK]\n", 11);
    exit_raw(0);
}
