#include "os01_install.h"
#include "cli_common.h"
#include "image_sets_gen.h"

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static void usage(FILE *out)
{
    fprintf(out,
            "Usage: os01-install [options] <device>\n"
            "\n"
            "Installs OS01 onto a target whole-disk block device (GPT: ESP FAT32 + Root EXT2).\n"
            "\n"
            "Modes (mutually exclusive):\n"
            "  --from-repo              Install packages from repository via ospkg (default)\n"
            "  --from-live              Clone currently running OS01 root filesystem offline\n"
            "\n"
            "Options:\n"
            "  --profile <name>         Package set for --from-repo: base|ssh|desktop|compat (default: base)\n"
            "  --pkgs <p1,p2,...>       Explicit comma-separated package list for --from-repo\n"
            "  --repo-conf <path>       Custom repo.conf path passed to ospkg\n"
            "  --dev-repo <url>         Unsigned dev repository URL passed to ospkg\n"
            "  --platform <name>        Target platform override passed to ospkg\n"
            "  --esp-mb <N>             EFI System Partition size in MiB (default: %u, min: %u)\n"
            "  --boot-mb <N>            Alias for --esp-mb\n"
            "  --dry-run                Validate target safety gates and print plan without writing\n"
            "  --yes, -y                Skip interactive confirmation prompt\n"
            "  -h, --help               Show this help message\n",
            OS01_INSTALL_DEFAULT_ESP_MB, OS01_INSTALL_MIN_ESP_MB);
}

static const char *current_arch(void)
{
#if defined(__aarch64__)
    return "aarch64";
#elif defined(__x86_64__)
    return "x86_64";
#else
    return "unknown";
#endif
}

static int run_cmd(char *const argv[])
{
    pid_t pid = fork();
    if (pid < 0) {
        fprintf(stderr, "os01-install: fork failed for %s: %s\n",
                argv[0], strerror(errno));
        return -1;
    }
    if (pid == 0) {
        execv(argv[0], argv);
        fprintf(stderr, "os01-install: execv(%s) failed: %s\n",
                argv[0], strerror(errno));
        _exit(127);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno == EINTR) continue;
        fprintf(stderr, "os01-install: waitpid(%s) failed: %s\n",
                argv[0], strerror(errno));
        return -1;
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        int code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
        fprintf(stderr, "os01-install: command '%s' failed (exit %d)\n",
                argv[0], code);
        return -1;
    }
    return 0;
}

static int wait_for_device(const char *path)
{
    struct stat st;
    for (int i = 0; i < 20; i++) {
        if (stat(path, &st) == 0) return 0;
        { struct timespec ts = { 0, 100000000L }; nanosleep(&ts, NULL); }
    }
    fprintf(stderr, "os01-install: partition node %s did not appear after mkpart\n", path);
    return -1;
}

static int parse_custom_pkgs(const char *csv, char *buf, size_t buf_sz,
                             const char **out_pkgs, size_t max_pkgs, size_t *out_count)
{
    size_t len = strlen(csv);
    if (len == 0 || len >= buf_sz) return -1;
    memcpy(buf, csv, len + 1);
    size_t n = 0;
    char *p = buf;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == ',') p++;
        if (!*p) break;
        char *end = strchr(p, ',');
        if (end) *end = '\0';
        size_t tl = strlen(p);
        while (tl > 0 && (p[tl - 1] == ' ' || p[tl - 1] == '\t')) {
            p[--tl] = '\0';
        }
        if (tl > 0) {
            if (n >= max_pkgs) return -1;
            out_pkgs[n++] = p;
        }
        if (!end) break;
        p = end + 1;
    }
    if (n == 0) return -1;
    *out_count = n;
    return 0;
}

int main(int argc, char **argv)
{
    bool mode_repo = false;
    bool mode_live = false;
    bool dry_run = false;
    bool assume_yes = false;
    const char *profile_name = "base";
    const char *custom_pkgs_csv = NULL;
    const char *repo_conf_opt = NULL;
    const char *dev_repo_opt = NULL;
    const char *platform_opt = NULL;
    const char *device = NULL;
    uint32_t esp_mb = OS01_INSTALL_DEFAULT_ESP_MB;

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
            usage(stdout);
            return 0;
        } else if (strcmp(a, "--from-repo") == 0) {
            mode_repo = true;
        } else if (strcmp(a, "--from-live") == 0) {
            mode_live = true;
        } else if (strcmp(a, "--dry-run") == 0) {
            dry_run = true;
        } else if (strcmp(a, "--yes") == 0 || strcmp(a, "-y") == 0) {
            assume_yes = true;
        } else if (strcmp(a, "--profile") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "os01-install: --profile requires an argument\n");
                return 1;
            }
            profile_name = argv[++i];
        } else if (strcmp(a, "--pkgs") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "os01-install: --pkgs requires an argument\n");
                return 1;
            }
            custom_pkgs_csv = argv[++i];
        } else if (strcmp(a, "--repo-conf") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "os01-install: --repo-conf requires an argument\n");
                return 1;
            }
            repo_conf_opt = argv[++i];
        } else if (strcmp(a, "--dev-repo") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "os01-install: --dev-repo requires an argument\n");
                return 1;
            }
            dev_repo_opt = argv[++i];
        } else if (strcmp(a, "--platform") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "os01-install: --platform requires an argument\n");
                return 1;
            }
            platform_opt = argv[++i];
        } else if (strcmp(a, "--esp-mb") == 0 || strcmp(a, "--boot-mb") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "os01-install: %s requires an argument\n", a);
                return 1;
            }
            char *end = NULL;
            unsigned long v = strtoul(argv[++i], &end, 10);
            if (!end || *end != '\0' || v < OS01_INSTALL_MIN_ESP_MB || v > 1048576UL) {
                fprintf(stderr, "os01-install: invalid %s value '%s' (min %u)\n",
                        a, argv[i], OS01_INSTALL_MIN_ESP_MB);
                return 1;
            }
            esp_mb = (uint32_t)v;
        } else if (a[0] == '-') {
            fprintf(stderr, "os01-install: unknown option '%s'\n", a);
            usage(stderr);
            return 1;
        } else if (!device) {
            device = a;
        } else {
            fprintf(stderr, "os01-install: unexpected argument '%s'\n", a);
            usage(stderr);
            return 1;
        }
    }

    if (mode_repo && mode_live) {
        fprintf(stderr, "os01-install: --from-repo and --from-live are mutually exclusive\n");
        return 1;
    }
    if (!mode_repo && !mode_live) {
        mode_repo = true;
    }
    if (!device) {
        fprintf(stderr, "os01-install: missing target <device>\n");
        usage(stderr);
        return 1;
    }

    const char *pkg_list[64];
    size_t pkg_count = 0;
    char custom_buf[1024];
    if (mode_repo) {
        if (custom_pkgs_csv) {
            if (parse_custom_pkgs(custom_pkgs_csv, custom_buf, sizeof(custom_buf),
                                  pkg_list, 64, &pkg_count) != 0) {
                fprintf(stderr, "os01-install: invalid --pkgs list '%s'\n", custom_pkgs_csv);
                return 1;
            }
        } else {
            const os01_install_profile_t *prof = os01_install_find_profile(profile_name);
            if (!prof) {
                fprintf(stderr, "os01-install: unknown profile '%s' (expected base|ssh|desktop|compat)\n",
                        profile_name);
                return 1;
            }
            if (prof->count > 64) {
                fprintf(stderr, "os01-install: profile '%s' exceeds max package limit (%zu > 64)\n",
                        profile_name, prof->count);
                return 1;
            }
            pkg_count = prof->count;
            for (size_t i = 0; i < pkg_count; i++) {
                pkg_list[i] = prof->packages[i];
            }
        }
    }

    /* Safety Gates 1, 2, 3: whole disk, non-readonly, unmounted (self + child partitions) */
    if (diskfmt_cli_check_target("os01-install", device, true, false) != 0) {
        return 1;
    }

    /* Safety Gate 4: open block device to verify minimum capacity (esp_mb + 64 MiB) */
    diskfmt_fd_target_t target;
    diskfmt_io_t io;
    if (diskfmt_cli_open("os01-install", device, false, &target, &io) != 0) {
        return 1;
    }
    uint64_t total_bytes = target.total_bytes;
    close(target.fd);
    target.fd = -1;

    if (!os01_install_check_capacity(total_bytes, esp_mb)) {
        fprintf(stderr, "os01-install: %s is too small (%llu MiB); need at least %u MiB\n",
                device, (unsigned long long)(total_bytes / (1024ULL * 1024ULL)),
                esp_mb + OS01_INSTALL_MIN_ROOT_MB);
        return 1;
    }

    char p1[OS01_INSTALL_MAX_PATH], p2[OS01_INSTALL_MAX_PATH];
    if (os01_install_partition_paths(device, p1, sizeof(p1), p2, sizeof(p2)) != 0) {
        fprintf(stderr, "os01-install: invalid device path '%s'\n", device);
        return 1;
    }

    const char *arch = current_arch();
    if (dry_run) {
        printf("os01-install: DRY RUN (no changes written)\n");
        printf("  target:    %s (%llu MiB, arch=%s)\n",
               device, (unsigned long long)(total_bytes / (1024ULL * 1024ULL)), arch);
        printf("  esp:       %s (FAT32, %u MiB)\n", p1, esp_mb);
        printf("  root:      %s (EXT2, remaining space)\n", p2);
        printf("  mode:      %s\n", mode_live ? "from-live" : "from-repo");
        if (mode_repo) {
            printf("  profile:   %s (%zu packages)\n",
                   custom_pkgs_csv ? "custom" : profile_name, pkg_count);
        }
        return 0;
    }

    /* Safety Gate 5: interactive TTY confirmation or --yes */
    if (diskfmt_cli_confirm("os01-install", "install OS01 (ERASE ALL DATA)",
                            device, total_bytes, assume_yes) != 0) {
        return 1;
    }

    int rc = 1;
    bool root_mounted = false;
    bool boot_mounted = false;
    char mnt_root[OS01_INSTALL_MAX_PATH];
    char mnt_boot[OS01_INSTALL_MAX_PATH];
    snprintf(mnt_root, sizeof(mnt_root), "/tmp/os01-install.%d", (int)getpid());
    snprintf(mnt_boot, sizeof(mnt_boot), "%s/boot", mnt_root);

    /* Step 1: Partition target disk */
    char esp_str[32];
    snprintf(esp_str, sizeof(esp_str), "%u", esp_mb);
    printf("os01-install: [1/6] partitioning %s (ESP %u MiB + Root EXT2)...\n",
           device, esp_mb);
    {
        char *mkpart_argv[] = {
            "/bin/mkpart", "--gpt-esp-ext2", "--esp-mb", esp_str,
            "--yes", (char *)device, NULL
        };
        if (run_cmd(mkpart_argv) != 0) goto cleanup;
    }

    if (wait_for_device(p1) != 0 || wait_for_device(p2) != 0) goto cleanup;

    /* Step 2: Format ESP (FAT32) and Root (EXT2) */
    printf("os01-install: [2/6] formatting %s (FAT32) and %s (EXT2)...\n", p1, p2);
    {
        char *vfat_argv[] = {
            "/bin/mkfs.vfat", "-n", "OS01_ESP", "--yes", p1, NULL
        };
        if (run_cmd(vfat_argv) != 0) goto cleanup;
    }
    {
        char *ext2_argv[] = {
            "/bin/mkfs.ext2", "-L", "OS01_ROOT", "--yes", p2, NULL
        };
        if (run_cmd(ext2_argv) != 0) goto cleanup;
    }

    /* Step 3: Mount target root, create skeleton, mount target /boot */
    printf("os01-install: [3/6] mounting target filesystems at %s...\n", mnt_root);
    if (os01_install_mkdir_p(mnt_root, 0755) != 0) {
        fprintf(stderr, "os01-install: failed to create %s: %s\n",
                mnt_root, strerror(errno));
        goto cleanup;
    }
    if (mount(p2, mnt_root, "ext2", 0, NULL) != 0) {
        fprintf(stderr, "os01-install: mount(%s -> %s, ext2) failed: %s\n",
                p2, mnt_root, strerror(errno));
        goto cleanup;
    }
    root_mounted = true;

    if (os01_install_create_skeleton(mnt_root) != 0) {
        fprintf(stderr, "os01-install: failed to create root skeleton\n");
        goto cleanup;
    }

    if (mount(p1, mnt_boot, "vfat", 0, NULL) != 0) {
        fprintf(stderr, "os01-install: mount(%s -> %s, vfat) failed: %s\n",
                p1, mnt_boot, strerror(errno));
        goto cleanup;
    }
    boot_mounted = true;

    /* Step 4: Populate target rootfs (--from-live or --from-repo) */
    if (mode_live) {
        printf("os01-install: [4/6] cloning live OS01 root filesystem...\n");
        if (os01_install_live_clone("/", mnt_root) != 0) {
            fprintf(stderr, "os01-install: live clone failed\n");
            goto cleanup;
        }
    } else {
        printf("os01-install: [4/6] installing %zu package(s) from repository...\n", pkg_count);
        /* Run ospkg update first for signed/configured repos (not needed for --dev-repo) */
        if (!dev_repo_opt) {
            char *upd_argv[16];
            size_t ui = 0;
            upd_argv[ui++] = "/bin/ospkg";
            upd_argv[ui++] = "-q";
            upd_argv[ui++] = "--root";
            upd_argv[ui++] = mnt_root;
            if (platform_opt) {
                upd_argv[ui++] = "--platform";
                upd_argv[ui++] = (char *)platform_opt;
            }
            if (repo_conf_opt) {
                upd_argv[ui++] = "--repo-conf";
                upd_argv[ui++] = (char *)repo_conf_opt;
            }
            upd_argv[ui++] = "update";
            upd_argv[ui] = NULL;
            if (run_cmd(upd_argv) != 0) goto cleanup;
        }

        char *inst_argv[96];
        size_t ii = 0;
        inst_argv[ii++] = "/bin/ospkg";
        inst_argv[ii++] = "-q";
        inst_argv[ii++] = "--root";
        inst_argv[ii++] = mnt_root;
        if (platform_opt) {
            inst_argv[ii++] = "--platform";
            inst_argv[ii++] = (char *)platform_opt;
        }
        if (repo_conf_opt) {
            inst_argv[ii++] = "--repo-conf";
            inst_argv[ii++] = (char *)repo_conf_opt;
        }
        if (dev_repo_opt) {
            inst_argv[ii++] = "--dev-repo";
            inst_argv[ii++] = (char *)dev_repo_opt;
        }
        inst_argv[ii++] = "install";
        for (size_t k = 0; k < pkg_count && ii + 1 < 96; k++) {
            inst_argv[ii++] = (char *)pkg_list[k];
        }
        inst_argv[ii] = NULL;
        if (run_cmd(inst_argv) != 0) goto cleanup;

        /* Ensure target has /etc/ospkg/repo.conf for future online updates */
        char dst_rc[OS01_INSTALL_MAX_PATH];
        snprintf(dst_rc, sizeof(dst_rc), "%s/etc/ospkg/repo.conf", mnt_root);
        struct stat st;
        if (stat(dst_rc, &st) != 0) {
            const char *src_rc = repo_conf_opt ? repo_conf_opt : "/etc/ospkg/repo.conf";
            if (stat(src_rc, &st) == 0 && S_ISREG(st.st_mode)) {
                (void)os01_install_copy_file(src_rc, dst_rc, 0644);
            }
        }
    }

    /* Step 5: Deploy architecture-specific /boot artifacts */
    printf("os01-install: [5/6] copying /boot artifacts for %s...\n", arch);
    if (os01_install_boot_copy("/boot", mnt_boot, arch) != 0) {
        goto cleanup;
    }

    /* Step 6: Verify installed files via ospkg --root verify */
    printf("os01-install: [6/6] verifying installed system...\n");
    {
        char *ver_argv[] = {
            "/bin/ospkg", "-q", "--root", mnt_root, "verify", NULL
        };
        if (run_cmd(ver_argv) != 0) goto cleanup;
    }

    rc = 0;

cleanup:
    sync();
    if (boot_mounted) {
        if (umount(mnt_boot) != 0) {
            fprintf(stderr, "os01-install: warning: umount(%s) failed: %s\n",
                    mnt_boot, strerror(errno));
            rc = 1;
        }
    }
    if (root_mounted) {
        if (umount(mnt_root) != 0) {
            fprintf(stderr, "os01-install: warning: umount(%s) failed: %s\n",
                    mnt_root, strerror(errno));
            rc = 1;
        }
    }
    (void)rmdir(mnt_root);

    if (rc == 0) {
        printf("os01-install: installation to %s complete. You may now reboot from %s.\n",
               device, device);
    }
    return rc;
}
