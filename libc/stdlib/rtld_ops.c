#include <rtld/ops.h>
#include <stddef.h>

static struct os01_rtld_ops g_rtld_ops;
static int g_rtld_registered;

void __os01_rtld_register(const struct os01_rtld_ops *ops)
{
    if (!ops || ops->abi_version != OS01_RTLD_OPS_ABI_V3)
        return;
    g_rtld_ops = *ops;
    g_rtld_registered = 1;
}

int __os01_rtld_is_registered(void)
{
    return g_rtld_registered;
}

void __os01_rtld_run_init(int argc, char **argv, char **envp)
{
    if (g_rtld_registered && g_rtld_ops.run_init)
        g_rtld_ops.run_init(argc, argv, envp);
}

void __os01_rtld_run_fini(void)
{
    if (g_rtld_registered && g_rtld_ops.run_fini)
        g_rtld_ops.run_fini();
}

void *__os01_rtld_dlopen(const char *filename, int flags, void *caller_addr,
                         char *errbuf, size_t errlen)
{
    if (g_rtld_registered && g_rtld_ops.dlopen)
        return g_rtld_ops.dlopen(filename, flags, caller_addr, errbuf, errlen);
    return NULL;
}

void *__os01_rtld_dlsym(void *handle, const char *symbol, void *caller_addr,
                        char *errbuf, size_t errlen)
{
    if (g_rtld_registered && g_rtld_ops.dlsym)
        return g_rtld_ops.dlsym(handle, symbol, caller_addr, errbuf, errlen);
    return NULL;
}

int __os01_rtld_dlclose(void *handle, char *errbuf, size_t errlen)
{
    if (g_rtld_registered && g_rtld_ops.dlclose)
        return g_rtld_ops.dlclose(handle, errbuf, errlen);
    return -1;
}

int __os01_rtld_dladdr(const void *addr, void *dl_info_out)
{
    if (g_rtld_registered && g_rtld_ops.dladdr)
        return g_rtld_ops.dladdr(addr, dl_info_out);
    return 0;
}

void __os01_rtld_tls_layout(size_t *out_bytes, size_t *out_align)
{
    if (g_rtld_registered && g_rtld_ops.tls_layout) {
        g_rtld_ops.tls_layout(out_bytes, out_align);
        return;
    }
    if (out_bytes)
        *out_bytes = 0;
    if (out_align)
        *out_align = 16;
}

int __os01_rtld_tls_init_thread(void *block_base, size_t block_size,
                                void **out_tcb, void **out_tp)
{
    if (g_rtld_registered && g_rtld_ops.tls_init_thread)
        return g_rtld_ops.tls_init_thread(block_base, block_size, out_tcb, out_tp);
    return -1;
}

void __os01_rtld_tls_fini_thread(void *tcb)
{
    if (g_rtld_registered && g_rtld_ops.tls_fini_thread)
        g_rtld_ops.tls_fini_thread(tcb);
}

void *__tls_get_addr(void *tls_index)
{
    if (g_rtld_registered && g_rtld_ops.tls_get_addr)
        return g_rtld_ops.tls_get_addr(tls_index);
    return NULL;
}
