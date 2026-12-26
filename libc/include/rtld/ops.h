#ifndef _OS01_RTLD_OPS_H
#define _OS01_RTLD_OPS_H

#include <stdint.h>

#define OS01_RTLD_OPS_ABI_V1 1U

struct os01_rtld_ops {
    uint32_t abi_version;
    uint32_t reserved;
    void (*run_init)(int argc, char **argv, char **envp);
    void (*run_fini)(void);
};

/* Registered by ld.so before transferring control to AT_ENTRY. */
void __os01_rtld_register(const struct os01_rtld_ops *ops);

/* Invoked by libc startup (__libc_start_main) and exit(3). */
void __os01_rtld_run_init(int argc, char **argv, char **envp);
void __os01_rtld_run_fini(void);

/* Itanium C++ / SysV ABI exit-handler hooks (also used by atexit). */
int  __cxa_atexit(void (*func)(void *), void *arg, void *dso_handle);
void __cxa_finalize(void *dso_handle);

#endif /* _OS01_RTLD_OPS_H */
