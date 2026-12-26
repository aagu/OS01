/* DYNLINK-M3 fixture: shared dependency of libm3_local.so. */

extern void m3_log_event(int code);

static int g_dep_inits = 0;

int m3_dep_val(void)
{
    return 77;
}

int m3_dep_inits_get(void)
{
    return g_dep_inits;
}

__attribute__((constructor))
static void m3_dep_init(void)
{
    g_dep_inits++;
    m3_log_event(100);
}

__attribute__((destructor))
static void m3_dep_fini(void)
{
    m3_log_event(300);
}
