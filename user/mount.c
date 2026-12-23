// mount — mount a filesystem or display /proc/mounts
//
// Usage:
//   mount
//   mount [-r] [-t fstype] [-o opt[,opt...]] <source> <target>

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <unistd.h>

static void print_usage(FILE *out)
{
    fprintf(out,
            "Usage: mount [-r] [-t fstype] [-o opts] <source> <target>\n"
            "       mount\n");
}

static int show_mounts(void)
{
    int fd = open("/proc/mounts", O_RDONLY);
    if (fd < 0) {
        fprintf(stderr, "mount: cannot open /proc/mounts: %s\n", strerror(errno));
        return 1;
    }
    char buf[4096];
    for (;;) {
        ssize_t n = read(fd, buf, sizeof(buf));
        if (n < 0) {
            fprintf(stderr, "mount: read /proc/mounts failed: %s\n", strerror(errno));
            close(fd);
            return 1;
        }
        if (n == 0)
            break;
        size_t off = 0;
        while (off < (size_t)n) {
            ssize_t w = write(STDOUT_FILENO, buf + off, (size_t)n - off);
            if (w <= 0) {
                close(fd);
                return 1;
            }
            off += (size_t)w;
        }
    }
    close(fd);
    return 0;
}

static int parse_mount_opts(const char *opts, unsigned long *flags_out)
{
    if (!opts || !*opts)
        return 0;
    const char *p = opts;
    while (*p) {
        const char *comma = strchr(p, ',');
        size_t len = comma ? (size_t)(comma - p) : strlen(p);
        if (len > 0) {
            if (len == 2 && strncmp(p, "ro", 2) == 0) {
                *flags_out |= MS_RDONLY;
            } else if (len == 2 && strncmp(p, "rw", 2) == 0) {
                *flags_out &= ~MS_RDONLY;
            } else if (len == 6 && strncmp(p, "nosuid", 6) == 0) {
                *flags_out |= MS_NOSUID;
            } else if (len == 5 && strncmp(p, "nodev", 5) == 0) {
                *flags_out |= MS_NODEV;
            } else if (len == 6 && strncmp(p, "noexec", 6) == 0) {
                *flags_out |= MS_NOEXEC;
            } else if (len == 4 && strncmp(p, "sync", 4) == 0) {
                *flags_out |= MS_SYNCHRONOUS;
            } else if (len == 8 && strncmp(p, "defaults", 8) == 0) {
                /* no-op */
            } else {
                fprintf(stderr, "mount: unsupported option '%.*s'\n", (int)len, p);
                return -1;
            }
        }
        if (!comma)
            break;
        p = comma + 1;
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 1)
        return show_mounts();

    const char *fstype = NULL;
    unsigned long flags = 0;
    const char *pos[2] = { NULL, NULL };
    int npos = 0;

    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (strcmp(arg, "-h") == 0 || strcmp(arg, "--help") == 0) {
            print_usage(stdout);
            return 0;
        } else if (strcmp(arg, "-r") == 0) {
            flags |= MS_RDONLY;
        } else if (strcmp(arg, "-w") == 0) {
            flags &= ~MS_RDONLY;
        } else if (strcmp(arg, "-t") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "mount: -t requires a filesystem type\n");
                return 2;
            }
            fstype = argv[++i];
        } else if (strncmp(arg, "-t", 2) == 0 && arg[2] != '\0') {
            fstype = arg + 2;
        } else if (strcmp(arg, "-o") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "mount: -o requires an option list\n");
                return 2;
            }
            if (parse_mount_opts(argv[++i], &flags) < 0)
                return 2;
        } else if (strncmp(arg, "-o", 2) == 0 && arg[2] != '\0') {
            if (parse_mount_opts(arg + 2, &flags) < 0)
                return 2;
        } else if (arg[0] == '-' && arg[1] != '\0') {
            fprintf(stderr, "mount: unknown option '%s'\n", arg);
            print_usage(stderr);
            return 2;
        } else {
            if (npos >= 2) {
                fprintf(stderr, "mount: too many arguments\n");
                print_usage(stderr);
                return 2;
            }
            pos[npos++] = arg;
        }
    }

    if (npos != 2) {
        print_usage(stderr);
        return 2;
    }

    const char *source = pos[0];
    const char *target = pos[1];

    if (fstype) {
        if (mount(source, target, fstype, flags, NULL) == 0)
            return 0;
        fprintf(stderr, "mount: mounting %s on %s (%s) failed: %s\n",
                source, target, fstype, strerror(errno));
        return 1;
    }

    /* Probe common block filesystems in order when -t is omitted. */
    static const char *const kProbeTypes[] = { "ext2", "fat32" };
    int last_err = EINVAL;
    for (size_t i = 0; i < sizeof(kProbeTypes) / sizeof(kProbeTypes[0]); i++) {
        if (mount(source, target, kProbeTypes[i], flags, NULL) == 0)
            return 0;
        last_err = errno;
        if (last_err == ENOENT || last_err == ENODEV ||
            last_err == ENOTDIR || last_err == EBUSY || last_err == EPERM) {
            break;
        }
    }

    fprintf(stderr, "mount: mounting %s on %s failed: %s\n",
            source, target, strerror(last_err));
    return 1;
}
