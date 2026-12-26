#include <stdint.h>

extern void m2_log_append(const char *s);
extern void m2_fini_write(const char *s);
extern int m2_c_check_hidden_internal(void);

/* Linked with -Bsymbolic: internal call must bind to 300, not main's 200 */
int m2_sym_conflict(void)
{
    return 300;
}

int m2_a_call_conflict(void)
{
    return m2_sym_conflict();
}

/* R_*_IRELATIVE (IFUNC): compiled with -fno-stack-protector */
static volatile int m2_a_ifunc_pick = 1;

static int m2_a_ifunc_impl(int a, int b)
{
    return a * 10 + b;
}

static int m2_a_ifunc_impl_zero(int a, int b)
{
    (void)a;
    (void)b;
    return 0;
}

static __attribute__((used)) int (*m2_a_ifunc_resolver(void))(int, int)
{
    return m2_a_ifunc_pick ? m2_a_ifunc_impl : m2_a_ifunc_impl_zero;
}

static int m2_a_ifunc_local(int a, int b)
    __attribute__((ifunc("m2_a_ifunc_resolver")));

int m2_a_ifunc_add(int a, int b)
{
    return m2_a_ifunc_local(a, b);
}

/* PT_GNU_RELRO target inside .data.rel.ro */
static int m2_a_relro_target(void)
{
    return 77;
}

int (*const m2_a_relro_fnptr)(void) = m2_a_relro_target;

void *m2_a_get_relro_addr(void)
{
    return (void *)&m2_a_relro_fnptr;
}

int m2_a_touch_c(void)
{
    return m2_c_check_hidden_internal();
}

__attribute__((constructor))
static void m2_a_init(void)
{
    m2_log_append("A,");
}

__attribute__((destructor))
static void m2_a_fini(void)
{
    m2_fini_write("A_FINI,");
}
