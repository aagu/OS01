#if !defined(__is_libk)
#include <pthread/tcb.h>

int *__errno_location(void)
{
    return &__libc_tcb_current()->errno_val;
}
#endif
