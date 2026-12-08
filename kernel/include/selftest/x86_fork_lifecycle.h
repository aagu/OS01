#ifndef KERNEL_SELFTEST_X86_FORK_LIFECYCLE_H
#define KERNEL_SELFTEST_X86_FORK_LIFECYCLE_H

#include <stdint.h>

#if defined(OS01_SELFTEST) && defined(__x86_64__)
void x86_fork_lifecycle_on_syscall_enter(void);
void x86_fork_lifecycle_on_syscall_return(int64_t ret);
#else
static inline void x86_fork_lifecycle_on_syscall_enter(void) {}
static inline void x86_fork_lifecycle_on_syscall_return(int64_t ret) { (void)ret; }
#endif

#endif /* KERNEL_SELFTEST_X86_FORK_LIFECYCLE_H */
