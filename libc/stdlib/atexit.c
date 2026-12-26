#include <rtld/ops.h>
#include <stdlib.h>

#define CXA_ATEXIT_MAX 128

struct cxa_atexit_entry {
    void (*func)(void *);
    void *arg;
    void *dso_handle;
    int   used;
};

static struct cxa_atexit_entry g_cxa_entries[CXA_ATEXIT_MAX];
static int g_cxa_count = 0;

static void atexit_trampoline(void *arg)
{
    void (*fn)(void) = (void (*)(void))arg;
    if (fn)
        fn();
}

int __cxa_atexit(void (*func)(void *), void *arg, void *dso_handle)
{
    if (!func)
        return 0;
    if (g_cxa_count >= CXA_ATEXIT_MAX)
        return -1;
    g_cxa_entries[g_cxa_count].func = func;
    g_cxa_entries[g_cxa_count].arg = arg;
    g_cxa_entries[g_cxa_count].dso_handle = dso_handle;
    g_cxa_entries[g_cxa_count].used = 1;
    g_cxa_count++;
    return 0;
}

void __cxa_finalize(void *dso_handle)
{
    /* Drain LIFO, tolerating re-entrant __cxa_atexit registrations during callbacks. */
    for (;;) {
        int picked = -1;
        for (int i = g_cxa_count - 1; i >= 0; i--) {
            if (!g_cxa_entries[i].used)
                continue;
            if (dso_handle == NULL || g_cxa_entries[i].dso_handle == dso_handle) {
                picked = i;
                break;
            }
        }
        if (picked < 0)
            break;
        void (*fn)(void *) = g_cxa_entries[picked].func;
        void *arg = g_cxa_entries[picked].arg;
        g_cxa_entries[picked].used = 0;
        g_cxa_entries[picked].func = NULL;
        g_cxa_entries[picked].arg = NULL;
        g_cxa_entries[picked].dso_handle = NULL;
        if (fn)
            fn(arg);
    }
    if (dso_handle == NULL)
        g_cxa_count = 0;
}

int atexit(void (*function)(void))
{
    if (!function)
        return 0;
    return __cxa_atexit(atexit_trampoline, (void *)function, NULL);
}

void __call_atexit_handlers(void)
{
    __cxa_finalize(NULL);
}
