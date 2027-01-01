#include "cli_common.h"
#include "gpt_fmt.h"

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void usage(FILE *out)
{
    fprintf(out,
            "Usage: mkpart --gpt-esp-ext2 [--esp-mb <N>] [--yes] [--image-file] <device>\n"
            "\n"
            "Creates a GPT partition table with:\n"
            "  Partition 1: EFI System Partition (FAT32-ready, default 64 MiB)\n"
            "  Partition 2: OS01 Root (Linux filesystem, remaining space)\n");
}

int main(int argc, char **argv)
{
    bool mode_esp_ext2 = false;
    bool assume_yes = false;
    bool image_file = false;
    uint32_t esp_mb = GPT_FMT_DEFAULT_ESP_MB;
    const char *device = NULL;

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
            usage(stdout);
            return 0;
        } else if (strcmp(a, "--gpt-esp-ext2") == 0) {
            mode_esp_ext2 = true;
        } else if (strcmp(a, "--yes") == 0 || strcmp(a, "-y") == 0) {
            assume_yes = true;
        } else if (strcmp(a, "--image-file") == 0) {
            image_file = true;
        } else if (strcmp(a, "--esp-mb") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "mkpart: --esp-mb requires an argument\n");
                return 1;
            }
            char *end = NULL;
            unsigned long v = strtoul(argv[++i], &end, 10);
            if (!end || *end != '\0' || v < GPT_FMT_MIN_ESP_MB || v > 1048576UL) {
                fprintf(stderr, "mkpart: invalid --esp-mb value '%s' (min %u)\n",
                        argv[i], GPT_FMT_MIN_ESP_MB);
                return 1;
            }
            esp_mb = (uint32_t)v;
        } else if (a[0] == '-') {
            fprintf(stderr, "mkpart: unknown option '%s'\n", a);
            usage(stderr);
            return 1;
        } else if (!device) {
            device = a;
        } else {
            fprintf(stderr, "mkpart: unexpected extra argument '%s'\n", a);
            return 1;
        }
    }

    if (!mode_esp_ext2 || !device) {
        usage(stderr);
        return 1;
    }

    if (!image_file) {
        if (diskfmt_cli_check_target("mkpart", device, true, true) < 0)
            return 1;
    }

    diskfmt_fd_target_t target;
    diskfmt_io_t io;
    if (diskfmt_cli_open("mkpart", device, image_file, &target, &io) < 0)
        return 1;

    if (diskfmt_cli_confirm("mkpart", "create GPT (ESP + EXT2) partition table",
                            device, target.total_bytes, assume_yes) < 0) {
        close(target.fd);
        return 1;
    }

    gpt_esp_ext2_opts_t opts = { .esp_mb = esp_mb };
    gpt_esp_ext2_result_t res;
    int rc = gpt_fmt_esp_ext2(&io, &opts, &res);
    if (rc < 0) {
        fprintf(stderr, "mkpart: GPT formatting failed on %s: %s\n",
                device, strerror(-rc));
        close(target.fd);
        return 1;
    }

    if (diskfmt_cli_finish("mkpart", &target, true) < 0)
        return 1;

    printf("mkpart: wrote GPT on %s (%llu MiB)\n",
           device, (unsigned long long)(res.total_sectors / 2048ULL));
    printf("  p1 (EFI System): LBA %llu..%llu (%llu MiB)\n",
           (unsigned long long)res.esp_start_lba,
           (unsigned long long)res.esp_end_lba,
           (unsigned long long)((res.esp_end_lba - res.esp_start_lba + 1ULL) / 2048ULL));
    printf("  p2 (OS01 Root):  LBA %llu..%llu (%llu MiB)\n",
           (unsigned long long)res.root_start_lba,
           (unsigned long long)res.root_end_lba,
           (unsigned long long)((res.root_end_lba - res.root_start_lba + 1ULL) / 2048ULL));
    return 0;
}
