#include <sys/types.h>
#include <unistd.h>

pid_t host_fork_for_test(void)
{
    return fork();
}

void host_exit_for_test(int code)
{
    _exit(code);
}
