#ifndef KERNEL_SELFTEST_X86_FORK_LIFECYCLE_H
#define KERNEL_SELFTEST_X86_FORK_LIFECYCLE_H

#if defined(OS01_SELFTEST) && !defined(__aarch64__)
#include <stdint.h>

void x86_fork_lifecycle_on_syscall_enter(void);
void x86_fork_lifecycle_on_syscall_return(int64_t ret);
#endif

#endif /* KERNEL_SELFTEST_X86_FORK_LIFECYCLE_H */
