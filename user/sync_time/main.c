#include "time_sync.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

static void print_usage(void)
{
    fprintf(stderr,
            "Usage: sync-time [--ntp-server <host[:port]>] [--http-url <url>] [--quiet]\n"
            "Calibrate CLOCK_REALTIME via SNTP v4 (UDP/123) with HTTP HEAD Date: fallback.\n");
}

int main(int argc, char **argv)
{
    const char *ntp_server = NULL;
    const char *http_url = NULL;
    bool quiet = false;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--ntp-server") == 0) {
            if (i + 1 >= argc) {
                print_usage();
                return 2;
            }
            ntp_server = argv[++i];
        } else if (strcmp(argv[i], "--http-url") == 0) {
            if (i + 1 >= argc) {
                print_usage();
                return 2;
            }
            http_url = argv[++i];
        } else if (strcmp(argv[i], "-q") == 0 || strcmp(argv[i], "--quiet") == 0) {
            quiet = true;
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            print_usage();
            return 0;
        } else {
            fprintf(stderr, "sync-time: unknown option '%s'\n", argv[i]);
            print_usage();
            return 2;
        }
    }

    return time_sync_now(ntp_server, http_url, quiet, NULL) == 0 ? 0 : 1;
}
