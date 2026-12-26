#ifndef _DLFCN_H
#define _DLFCN_H

#ifdef __cplusplus
extern "C" {
#endif

/* Binding & scope flags for dlopen(3).
 * RTLD_LAZY is accepted and treated as eager RTLD_NOW binding on OS01. */
#define RTLD_LAZY     0x0001
#define RTLD_NOW      0x0002
#define RTLD_NOLOAD   0x0004
#define RTLD_GLOBAL   0x0100
#define RTLD_LOCAL    0x0000
#define RTLD_NODELETE 0x1000

/* Pseudo-handles for dlsym(3). */
#define RTLD_DEFAULT  ((void *)0)
#define RTLD_NEXT     ((void *)-1)

typedef struct {
    const char *dli_fname;  /* Pathname of shared object containing address */
    void       *dli_fbase;  /* Load base address of shared object */
    const char *dli_sname;  /* Name of nearest symbol with addr <= given addr */
    void       *dli_saddr;  /* Exact address of symbol named in dli_sname */
} Dl_info;

void *dlopen(const char *filename, int flags);
void *dlsym(void *handle, const char *symbol);
int   dlclose(void *handle);
char *dlerror(void);
int   dladdr(const void *addr, Dl_info *info);

#ifdef __cplusplus
}
#endif

#endif /* _DLFCN_H */
