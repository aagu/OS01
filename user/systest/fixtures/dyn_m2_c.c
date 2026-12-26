#include <stdint.h>

extern void m2_log_append(const char *s);
extern void m2_fini_write(const char *s);
extern int m2_b_data_arr[4];

/* Strong symbol overriding libm2_b.so's weak m2_weak_overridden */
int m2_weak_overridden(void)
{
    return 20;
}

/* Hidden symbol: must NOT be visible to external lookups */
__attribute__((visibility("hidden")))
int m2_hidden_fn(void)
{
    return 301;
}

/* Signed non-zero addend R_*_ABS64 pointers (positive and negative) */
int *m2_c_pos_ptr = &m2_b_data_arr[2];
char *m2_c_neg_ptr = (char *)m2_b_data_arr - 4;

int m2_c_check_hidden_internal(void)
{
    return m2_hidden_fn();
}

__attribute__((constructor))
static void m2_c_init(void)
{
    m2_log_append("C,");
}

__attribute__((destructor))
static void m2_c_fini(void)
{
    m2_fini_write("C_FINI,");
}
