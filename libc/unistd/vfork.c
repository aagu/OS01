#include <unistd.h>
#include <errno.h>

/* OS01 has no CLONE_VM/CLONE_VFORK.  fork() satisfies every in-tree
 * vfork() caller (the child only execs or _exits), just without the
 * address-space sharing optimisation. */
pid_t vfork(void)
{
#if defined(__is_libk)
    errno = ENOSYS;
    return -1;
#else
    return (pid_t)fork();
#endif
}
