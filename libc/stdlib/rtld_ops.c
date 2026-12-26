#include <rtld/ops.h>
#include <stddef.h>

static struct os01_rtld_ops g_rtld_ops;
static int g_rtld_registered;

void __os01_rtld_register(const struct os01_rtld_ops *ops)
{
    if (!ops || ops->abi_version != OS01_RTLD_OPS_ABI_V1)
        return;
    g_rtld_ops = *ops;
    g_rtld_registered = 1;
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
