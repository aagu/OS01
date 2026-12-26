#ifndef _OS01_RTLD_OPS_H
#define _OS01_RTLD_OPS_H

#include <stddef.h>
#include <stdint.h>

#define OS01_RTLD_OPS_ABI_V3 3U

struct os01_rtld_ops {
    uint32_t abi_version;
    uint32_t reserved;
    void  (*run_init)(int argc, char **argv, char **envp);
    void  (*run_fini)(void);
    void *(*dlopen)(const char *filename, int flags, void *caller_addr,
                    char *errbuf, size_t errlen);
    void *(*dlsym)(void *handle, const char *symbol, void *caller_addr,
                   char *errbuf, size_t errlen);
    int   (*dlclose)(void *handle, char *errbuf, size_t errlen);
    int   (*dladdr)(const void *addr, void *dl_info_out);
    void  (*tls_layout)(size_t *out_bytes, size_t *out_align);
    int   (*tls_init_thread)(void *block_base, size_t block_size,
                             void **out_tcb, void **out_tp);
    void  (*tls_fini_thread)(void *tcb);
    void *(*tls_get_addr)(void *tls_index);
};

/* Registered by ld.so before transferring control to AT_ENTRY. */
void __os01_rtld_register(const struct os01_rtld_ops *ops);

/* Invoked by libc startup (__libc_start_main) and exit(3). */
void __os01_rtld_run_init(int argc, char **argv, char **envp);
void __os01_rtld_run_fini(void);

/* Internal accessors for libc/dlfcn/dlfcn.c. */
int   __os01_rtld_is_registered(void);
void *__os01_rtld_dlopen(const char *filename, int flags, void *caller_addr,
                         char *errbuf, size_t errlen);
void *__os01_rtld_dlsym(void *handle, const char *symbol, void *caller_addr,
                        char *errbuf, size_t errlen);
int   __os01_rtld_dlclose(void *handle, char *errbuf, size_t errlen);
int   __os01_rtld_dladdr(const void *addr, void *dl_info_out);

/* Internal accessors for libc/pthread/thread.c TLS lifecycle. */
void  __os01_rtld_tls_layout(size_t *out_bytes, size_t *out_align);
int   __os01_rtld_tls_init_thread(void *block_base, size_t block_size,
                                  void **out_tcb, void **out_tp);
void  __os01_rtld_tls_fini_thread(void *tcb);

/* ELF General-Dynamic / Local-Dynamic TLS accessor. */
void *__tls_get_addr(void *tls_index);

/* Itanium C++ / SysV ABI exit-handler hooks (also used by atexit). */
int  __cxa_atexit(void (*func)(void *), void *arg, void *dso_handle);
void __cxa_finalize(void *dso_handle);

#endif /* _OS01_RTLD_OPS_H */
