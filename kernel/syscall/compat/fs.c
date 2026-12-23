#include <syscall/compat.h>
#include <uapi/syscall.h>
#include "internal.h"

int64_t compat_sys_pipe(syscall_ctx_t *ctx)
{
    ctx->args[1] = 0;
    ctx->nr = SYS_pipe2;
    return syscall_dispatch(ctx);
}
