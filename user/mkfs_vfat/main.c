#include "cli_common.h"
#include "fat32_fmt.h"

#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void usage(FILE *out)
{
    fprintf(out,
            "Usage: mkfs.vfat [-n LABEL] [--force] [--yes] [--image-file] <device>\n"
            "\n"
            "Formats a partition (or image file) as FAT32.\n");
}

int main(int argc, char **argv)
{
    const char *label = NULL;
    bool force = false;
    bool assume_yes = false;
    bool image_file = false;
    const char *device = NULL;

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
            usage(stdout);
            return 0;
        } else if (strcmp(a, "-n") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "mkfs.vfat: -n requires a volume label\n");
                return 1;
            }
            label = argv[++i];
        } else if (strcmp(a, "--force") == 0 || strcmp(a, "-f") == 0) {
            force = true;
        } else if (strcmp(a, "--yes") == 0 || strcmp(a, "-y") == 0) {
            assume_yes = true;
        } else if (strcmp(a, "--image-file") == 0) {
            image_file = true;
        } else if (a[0] == '-') {
            fprintf(stderr, "mkfs.vfat: unknown option '%s'\n", a);
            usage(stderr);
            return 1;
        } else if (!device) {
            device = a;
        } else {
            fprintf(stderr, "mkfs.vfat: unexpected extra argument '%s'\n", a);
            return 1;
        }
    }

    if (!device) {
        usage(stderr);
        return 1;
    }

    if (!image_file) {
        if (diskfmt_cli_check_target("mkfs.vfat", device, false, force) < 0)
            return 1;
    }

    diskfmt_fd_target_t target;
    diskfmt_io_t io;
    if (diskfmt_cli_open("mkfs.vfat", device, image_file, &target, &io) < 0)
        return 1;

    if (diskfmt_cli_confirm("mkfs.vfat", "format FAT32 filesystem",
                            device, target.total_bytes, assume_yes) < 0) {
        close(target.fd);
        return 1;
    }

    fat32_fmt_opts_t opts = { .label = label };
    fat32_fmt_result_t res;
    int rc = fat32_fmt_format(&io, &opts, &res);
    if (rc < 0) {
        fprintf(stderr, "mkfs.vfat: FAT32 formatting failed on %s: %s\n",
                device, strerror(-rc));
        close(target.fd);
        return 1;
    }

    if (diskfmt_cli_finish("mkfs.vfat", &target, false) < 0)
        return 1;

    printf("mkfs.vfat: formatted %s (FAT32, %u sectors, %u sec/cluster, %u clusters, vol_id=%08X)\n",
           device, res.total_sectors, res.sectors_per_cluster,
           res.cluster_count, res.volume_id);
    return 0;
}
