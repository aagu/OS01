/* user/gui_catalog_probe/shell_probe.c — testd wrapper launching wm_shell with a probe. */
#include <unistd.h>

int main(void)
{
    char *argv[] = { (char *)"wm_shell", (char *)"--probe", (char *)"/tmp/shell.state", NULL };
    execv("/bin/wm_shell", argv);
    _exit(127);
}
