#include <stddef.h>
#include <stdint.h>
#include <unistd.h>

static char g_init_log[128];
static size_t g_init_len = 0;
static int g_fini_fd = -1;

void m2_log_append(const char *s)
{
    while (*s && g_init_len + 1 < sizeof(g_init_log)) {
        g_init_log[g_init_len++] = *s++;
    }
    g_init_log[g_init_len] = '\0';
}

const char *m2_get_init_log(void)
{
    return g_init_log;
}

void m2_set_fini_fd(int fd)
{
    g_fini_fd = fd;
}

void m2_fini_write(const char *s)
{
    if (g_fini_fd < 0)
        return;
    size_t n = 0;
    while (s[n])
        n++;
    (void)write(g_fini_fd, s, n);
}

/* Global data targeted by R_*_COPY from dyn_m2_copy.c */
int m2_copy_var = 0x12345678;

int *m2_b_copy_var_addr(void)
{
    return &m2_copy_var;
}

int m2_b_read_copy_var(void)
{
    return m2_copy_var;
}

/* Global array targeted by signed non-zero addend R_*_ABS64 in libm2_c.so */
int m2_b_data_arr[4] = { 10, 20, 30, 40 };

/* Weak definition overridden by strong symbol in libm2_c.so */
__attribute__((weak)) int m2_weak_overridden(void)
{
    return 10;
}

/* Symbol also defined in main (200) and -Bsymbolic libm2_a.so (300) */
int m2_sym_conflict(void)
{
    return 100;
}

__attribute__((constructor))
static void m2_b_init(void)
{
    m2_log_append("B,");
}

__attribute__((destructor))
static void m2_b_fini(void)
{
    m2_fini_write("B_FINI,");
}
