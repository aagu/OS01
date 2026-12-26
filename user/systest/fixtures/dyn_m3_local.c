/* DYNLINK-M3 fixture: RTLD_LOCAL plugin depending on libm3_dep.so. */

extern void m3_log_event(int code);
extern int m3_dep_val(void);
extern int __cxa_atexit(void (*func)(void *), void *arg, void *dso_handle);

void *__dso_handle = &__dso_handle;

static void m3_local_cxa_fini(void *arg)
{
    m3_log_event((int)(long)arg);
}

int m3_local_fn(void)
{
    return m3_dep_val() + 10;
}

__attribute__((constructor))
static void m3_local_init(void)
{
    m3_log_event(101);
    (void)__cxa_atexit(m3_local_cxa_fini, (void *)201L, &__dso_handle);
}

__attribute__((destructor))
static void m3_local_fini(void)
{
    m3_log_event(301);
}
