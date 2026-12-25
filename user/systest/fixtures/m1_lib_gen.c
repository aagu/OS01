/*
 * m1_lib_gen.c — DYNLINK-M1 shared library fixture generator.
 *
 * Compiled 10 times with -DM1_LIB_ID=0..9 to exercise:
 *   - 0..5: --hash-style=gnu, /lib, relative DT_NEEDED (default search)
 *   - 6..7: --hash-style=both, /opt/test/m1lib, DT_RUNPATH=$ORIGIN/../opt/test/m1lib
 *   - 8:    --hash-style=sysv, /opt/test/m1env, LD_LIBRARY_PATH=/opt/test/m1env
 *   - 9:    --hash-style=gnu, /lib, referenced both as relative "libm1_9.so"
 *           (from dyn_m1) and absolute "/lib/libm1_9.so" (from libm1_0.so)
 *           to verify (st_dev, st_ino) cross-path deduplication, plus an
 *           >80-byte exported symbol name for zero-copy strtab resolution.
 */

#ifndef M1_LIB_ID
#define M1_LIB_ID 0
#endif

#define M1_CAT2(a, b) a##b
#define M1_CAT(a, b)  M1_CAT2(a, b)

int M1_CAT(m1_fn_, M1_LIB_ID)(void)
{
    return 100 + M1_LIB_ID;
}

#if M1_LIB_ID == 9
static int m1_shared_counter = 909;

int *m1_shared_counter_ptr(void)
{
    return &m1_shared_counter;
}

int m1_very_long_exported_symbol_name_exceeding_sixty_four_bytes_for_zero_copy_validation_check(void)
{
    return 777;
}
#endif

#if M1_LIB_ID == 0
extern int *m1_shared_counter_ptr(void);

int *m1_0_get_9_ptr(void)
{
    return m1_shared_counter_ptr();
}
#endif
