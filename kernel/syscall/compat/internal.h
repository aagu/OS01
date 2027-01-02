#ifndef _SYSCALL_COMPAT_INTERNAL_H
#define _SYSCALL_COMPAT_INTERNAL_H

#include <syscall/compat.h>
#include <uapi/syscall.h>

extern const compat_syscall_nr_t linux_x86_64_table[LINUX_X86_64_NR_MAX];

/* Domain adapters */
int64_t compat_sys_rt_sigaction(syscall_ctx_t *ctx);
int64_t compat_sys_rt_sigqueueinfo(syscall_ctx_t *ctx);
int64_t compat_sys_pipe(syscall_ctx_t *ctx);
int64_t compat_sys_clone(syscall_ctx_t *ctx);
int64_t compat_sys_wait4(syscall_ctx_t *ctx);
int64_t compat_sys_uname(syscall_ctx_t *ctx);
int64_t compat_sys_getuid(syscall_ctx_t *ctx);
int64_t compat_sys_getgid(syscall_ctx_t *ctx);
int64_t compat_sys_geteuid(syscall_ctx_t *ctx);
int64_t compat_sys_getegid(syscall_ctx_t *ctx);
int64_t compat_sys_futex(syscall_ctx_t *ctx);
int64_t compat_sys_set_tid_address(syscall_ctx_t *ctx);
int64_t compat_sys_prlimit64(syscall_ctx_t *ctx);

#endif /* _SYSCALL_COMPAT_INTERNAL_H */
