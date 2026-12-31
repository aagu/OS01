#define _POSIX_C_SOURCE 200809L
/* user/fand/main.c — Radxa Dragon Q8B thermal fan control daemon
 *
 * Reads /proc/thermal every poll_sec (default 2s), computes target duty
 * via fand_curve (3-sample moving average + 3C hysteresis + fail-safe),
 * and writes duty/feed commands to /dev/fan0.
 *
 * Exits silently with status 0 if /dev/fan0 does not exist (ENOENT), so
 * shared aarch64 inittab images stay quiet on QEMU and RPi5.
 */
#include "fand_curve.h"
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define FAND_DEFAULT_CONFIG_PATH  "/etc/fand.conf"
#define FAND_DEFAULT_FAN_DEV      "/dev/fan0"
#define FAND_DEFAULT_THERMAL_PATH "/proc/thermal"

static volatile int g_stop = 0;

static void fand_on_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

static uint64_t monotonic_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
        return 0ULL;
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

static int read_entire_file(const char *path, char *buf, size_t cap)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return -1;

    size_t total = 0U;
    while (total + 1U < cap) {
        ssize_t n = read(fd, buf + total, cap - 1U - total);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            close(fd);
            return -1;
        }
        if (n == 0)
            break;
        total += (size_t)n;
    }
    close(fd);
    buf[total] = '\0';
    return (int)total;
}

static int write_fan_cmd(int fd, const char *cmd)
{
    size_t len = strlen(cmd);
    ssize_t n = write(fd, cmd, len);
    return (n == (ssize_t)len) ? 0 : -1;
}

static void print_usage(void)
{
    printf("Usage: fand [--config PATH] [--fan-dev PATH] [--thermal-path PATH] "
           "[--wait-sec N] [--oneshot] [--dry-run] [--verbose]\n");
}

int main(int argc, char **argv)
{
    const char *config_path = FAND_DEFAULT_CONFIG_PATH;
    const char *fan_dev_path = FAND_DEFAULT_FAN_DEV;
    const char *thermal_path = FAND_DEFAULT_THERMAL_PATH;
    uint32_t wait_sec = 0U;
    bool oneshot = false;
    bool dry_run = false;
    bool verbose = false;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--config") == 0 && i + 1 < argc) {
            config_path = argv[++i];
        } else if (strcmp(argv[i], "--fan-dev") == 0 && i + 1 < argc) {
            fan_dev_path = argv[++i];
        } else if (strcmp(argv[i], "--thermal-path") == 0 && i + 1 < argc) {
            thermal_path = argv[++i];
        } else if (strcmp(argv[i], "--wait-sec") == 0 && i + 1 < argc) {
            char *endp = NULL;
            unsigned long v = strtoul(argv[++i], &endp, 10);
            if (!endp || *endp != '\0' || v > 60UL) {
                fprintf(stderr, "fand: invalid --wait-sec value (expected 0..60)\n");
                return 2;
            }
            wait_sec = (uint32_t)v;
        } else if (strcmp(argv[i], "--oneshot") == 0) {
            oneshot = true;
        } else if (strcmp(argv[i], "--dry-run") == 0) {
            dry_run = true;
        } else if (strcmp(argv[i], "--verbose") == 0) {
            verbose = true;
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            print_usage();
            return 0;
        } else {
            fprintf(stderr, "fand: unknown option: %s\n", argv[i]);
            return 2;
        }
    }

    /* Install signal handlers before any device wait so SIGTERM/SIGINT
     * interrupts --wait-sec cleanly instead of terminating by default. */
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = fand_on_signal;
    (void)sigaction(SIGTERM, &sa, NULL);
    (void)sigaction(SIGINT, &sa, NULL);

    int fan_fd = -1;
    if (!dry_run) {
        uint64_t deadline_ms = monotonic_ms() + (uint64_t)wait_sec * 1000ULL;
        for (;;) {
            fan_fd = open(fan_dev_path, O_RDWR);
            if (fan_fd >= 0)
                break;
            if (errno != ENOENT) {
                fprintf(stderr, "fand: open %s failed (errno=%d)\n", fan_dev_path, errno);
                return 1;
            }
            if (oneshot || wait_sec == 0U || g_stop || monotonic_ms() >= deadline_ms)
                return 0; /* Platform without fan hardware: exit cleanly */

            struct timespec req = { 0, 250000000L }; /* 250 ms */
            (void)nanosleep(&req, NULL);
        }
    }

    struct fand_config cfg;
    fand_default_config(&cfg);
    char cfg_buf[1024];
    if (read_entire_file(config_path, cfg_buf, sizeof(cfg_buf)) > 0) {
        if (fand_parse_config(cfg_buf, &cfg) != 0 && verbose)
            fprintf(stderr, "fand: invalid config %s, using defaults\n", config_path);
    }

    if (!dry_run) {
        char cmd[32];
        if (cfg.has_invert) {
            snprintf(cmd, sizeof(cmd), "invert %u\n", cfg.invert ? 1U : 0U);
            (void)write_fan_cmd(fan_fd, cmd);
        }
        if (cfg.has_watchdog) {
            snprintf(cmd, sizeof(cmd), "watchdog %u\n", (unsigned)cfg.watchdog_sec);
            (void)write_fan_cmd(fan_fd, cmd);
        }
    }

    struct fand_state st;
    fand_state_init(&st, &cfg);

    bool have_written = false;
    uint32_t last_written_duty = 0U;
    uint64_t last_write_ms = 0ULL;
    uint64_t feed_interval_ms =
        (cfg.watchdog_sec >= 3U) ? ((uint64_t)cfg.watchdog_sec * 1000ULL / 3ULL) : 10000ULL;

    char therm_buf[512];
    while (!g_stop) {
        uint64_t now_ms = monotonic_ms();
        struct fand_thermal_sample sample;
        memset(&sample, 0, sizeof(sample));

        if (read_entire_file(thermal_path, therm_buf, sizeof(therm_buf)) > 0)
            (void)fand_parse_thermal(therm_buf, &sample);

        uint32_t target_duty = fand_step(&st, &cfg, &sample, now_ms);

        if (verbose || dry_run) {
            printf("fand: ok=%d temp_mc=%d duty=%u%% failsafe=%d\n",
                   sample.ok ? 1 : 0, (int)sample.temp_mc,
                   (unsigned)target_duty, st.failsafe ? 1 : 0);
        }

        if (!dry_run) {
            if (!have_written || target_duty != last_written_duty) {
                char cmd[32];
                snprintf(cmd, sizeof(cmd), "duty %u\n", (unsigned)target_duty);
                if (write_fan_cmd(fan_fd, cmd) == 0) {
                    have_written = true;
                    last_written_duty = target_duty;
                    last_write_ms = now_ms;
                }
            } else if (now_ms >= last_write_ms &&
                       (now_ms - last_write_ms) >= feed_interval_ms) {
                if (write_fan_cmd(fan_fd, "feed\n") == 0)
                    last_write_ms = now_ms;
            }
        }

        if (oneshot)
            break;

        struct timespec req;
        req.tv_sec = (long)cfg.poll_sec;
        req.tv_nsec = 0;
        (void)nanosleep(&req, NULL);
    }

    if (!dry_run && fan_fd >= 0) {
        if (!oneshot) {
            /* Graceful termination fail-safe: command 100% before exit */
            (void)write_fan_cmd(fan_fd, "duty 100\n");
        }
        close(fan_fd);
    }

    return 0;
}
