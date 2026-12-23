// umount — unmount a filesystem
//
// Usage:
//   umount [-f] [-l] <target>

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/mount.h>

static void print_usage(FILE *out)
{
    fprintf(out, "Usage: umount [-f] [-l] <target>\n");
}

int main(int argc, char **argv)
{
    int flags = 0;
    const char *target = NULL;

    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (strcmp(arg, "-h") == 0 || strcmp(arg, "--help") == 0) {
            print_usage(stdout);
            return 0;
        } else if (arg[0] == '-' && arg[1] != '\0') {
            for (const char *p = arg + 1; *p; p++) {
                if (*p == 'f') {
                    flags |= MNT_FORCE;
                } else if (*p == 'l') {
                    flags |= MNT_DETACH;
                } else {
                    fprintf(stderr, "umount: unknown option '-%c'\n", *p);
                    print_usage(stderr);
                    return 2;
                }
            }
        } else {
            if (target) {
                fprintf(stderr, "umount: too many arguments\n");
                print_usage(stderr);
                return 2;
            }
            target = arg;
        }
    }

    if (!target) {
        print_usage(stderr);
        return 2;
    }

    if (umount2(target, flags) != 0) {
        fprintf(stderr, "umount: %s: %s\n", target, strerror(errno));
        return 1;
    }
    return 0;
}
