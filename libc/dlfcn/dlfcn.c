#include <dlfcn.h>
#include <pthread/tcb.h>
#include <rtld/ops.h>
#include <stddef.h>
#include <string.h>

static char g_fallback_errbuf[OS01_DLERROR_BUF_SIZE];
static int  g_fallback_errpending;

static char *dl_errbuf_slot(int **out_pending)
{
    os01_tcb_t *tcb = __libc_tcb_current();
    if (tcb) {
        if (out_pending)
            *out_pending = &tcb->dlerror_pending;
        return tcb->dlerror_buf;
    }
    if (out_pending)
        *out_pending = &g_fallback_errpending;
    return g_fallback_errbuf;
}

static void dl_set_error(const char *msg)
{
    int *pending = NULL;
    char *buf = dl_errbuf_slot(&pending);
    if (!msg || msg[0] == '\0')
        msg = "dynamic linker error";
    size_t len = strlen(msg);
    if (len >= OS01_DLERROR_BUF_SIZE)
        len = OS01_DLERROR_BUF_SIZE - 1;
    memcpy(buf, msg, len);
    buf[len] = '\0';
    *pending = 1;
}

void *dlopen(const char *filename, int flags)
{
    if (!__os01_rtld_is_registered()) {
        dl_set_error("dlopen: dynamic linker not available");
        return NULL;
    }
    char errbuf[OS01_DLERROR_BUF_SIZE];
    errbuf[0] = '\0';
    void *caller = __builtin_return_address(0);
    void *h = __os01_rtld_dlopen(filename, flags, caller, errbuf, sizeof(errbuf));
    if (!h && errbuf[0] != '\0')
        dl_set_error(errbuf);
    return h;
}

void *dlsym(void *handle, const char *symbol)
{
    if (!__os01_rtld_is_registered()) {
        dl_set_error("dlsym: dynamic linker not available");
        return NULL;
    }
    char errbuf[OS01_DLERROR_BUF_SIZE];
    errbuf[0] = '\0';
    void *caller = __builtin_return_address(0);
    void *sym = __os01_rtld_dlsym(handle, symbol, caller, errbuf, sizeof(errbuf));
    if (errbuf[0] != '\0')
        dl_set_error(errbuf);
    return sym;
}

int dlclose(void *handle)
{
    if (!__os01_rtld_is_registered()) {
        dl_set_error("dlclose: dynamic linker not available");
        return -1;
    }
    char errbuf[OS01_DLERROR_BUF_SIZE];
    errbuf[0] = '\0';
    int rc = __os01_rtld_dlclose(handle, errbuf, sizeof(errbuf));
    if (rc != 0)
        dl_set_error(errbuf[0] != '\0' ? errbuf : "dlclose: invalid handle");
    return rc;
}

char *dlerror(void)
{
    int *pending = NULL;
    char *buf = dl_errbuf_slot(&pending);
    if (!*pending)
        return NULL;
    *pending = 0;
    return buf;
}

int dladdr(const void *addr, Dl_info *info)
{
    if (!addr || !info)
        return 0;
    if (!__os01_rtld_is_registered())
        return 0;
    return __os01_rtld_dladdr(addr, info);
}
