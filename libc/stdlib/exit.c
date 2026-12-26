// libc/stdlib/exit.c — POSIX exit(3)
//
// Runs registered atexit/__cxa_atexit handlers in LIFO order, then invokes
// ld.so's registered DSO fini chain (__os01_rtld_run_fini), flushes stdio,
// and terminates the process via _exit().
#include <rtld/ops.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

__attribute__((__noreturn__))
void exit(int status)
{
    __cxa_finalize(NULL);
    __os01_rtld_run_fini();
    fflush(NULL);
    _exit(status);
    __builtin_unreachable();
}
