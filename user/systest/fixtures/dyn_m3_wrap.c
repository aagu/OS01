/* DYNLINK-M3 fixture: RTLD_NEXT interposer calling into libm3_global.so. */

#include <dlfcn.h>
#include <stddef.h>

int m3_chain_fn(void)
{
    int (*next_fn)(void) = (int (*)(void))dlsym(RTLD_NEXT, "m3_chain_fn");
    if (!next_fn)
        return -1;
    return next_fn() + 1;
}
