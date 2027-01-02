#include "ospkg.h"
#include "../common/time_sync.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool g_auto_sync_attempted = false;

#ifdef OS01_HOST_TEST
void ospkg_time_set_hooks(int (*get_rt)(uint64_t *out_epoch),
                          int (*set_rt)(uint64_t epoch))
{
    time_sync_set_hooks(get_rt, set_rt);
}

void ospkg_time_reset_auto_guard(void)
{
    g_auto_sync_attempted = false;
}
#endif

int ospkg_parse_sntp_reply(const uint8_t *buf, size_t len,
                           const uint8_t expected_orig[8],
                           uint64_t *out_epoch)
{
    return time_sync_parse_sntp_reply(buf, len, expected_orig, out_epoch);
}

int ospkg_parse_http_date(const char *val, uint64_t *out_epoch)
{
    return time_sync_parse_http_date(val, out_epoch);
}

int ospkg_parse_http_date_headers(const char *headers, size_t len,
                                  uint64_t *out_epoch)
{
    return time_sync_parse_http_date_headers(headers, len, out_epoch);
}

static void ospkg_time_sync_progress(const char *stage, void *arg)
{
    (void)arg;
    if (stage) {
        ospkg_progress_stage("syncing system clock via %s", stage);
    } else {
        ospkg_progress_clear();
    }
}

int ospkg_sync_time(const ospkg_ctx_t *ctx, const char *ntp_override,
                    uint64_t *out_epoch)
{
    (void)ctx;
    bool prog = ospkg_progress_enabled();
    if (prog) {
        time_sync_set_progress_callback(ospkg_time_sync_progress, NULL);
    }
    int rc = time_sync_now(ntp_override, NULL, false, out_epoch);
    if (prog) {
        time_sync_set_progress_callback(NULL, NULL);
        ospkg_progress_clear();
    }
    return rc == 0 ? OSPKG_OK : OSPKG_ERR_IO;
}

void ospkg_maybe_sync_clock_for_url(const ospkg_ctx_t *ctx, const char *url)
{
    if (!url || strncmp(url, "https://", 8) != 0) {
        return;
    }
    if (ctx && ctx->no_time_sync) {
        return;
    }
    const char *env_no = getenv("OSPKG_NO_TIME_SYNC");
    if (env_no && strcmp(env_no, "1") == 0) {
        return;
    }
    if (g_auto_sync_attempted) {
        return;
    }

    uint64_t now = 0;
    if (time_sync_get_realtime_epoch(&now) == 0 && now >= OSPKG_TIME_FLOOR_EPOCH) {
        return;
    }

    g_auto_sync_attempted = true;
    const char *ntp_override = (ctx && ctx->ntp_server[0]) ? ctx->ntp_server : NULL;
    if (ospkg_sync_time(ctx, ntp_override, NULL) != OSPKG_OK) {
        fprintf(stderr,
                "ospkg: warning: system clock appears invalid and automatic sync failed; "
                "TLS certificate verification may fail (try 'sync-time')\n");
    }
}
