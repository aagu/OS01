#include "bugreport.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void print_usage(void)
{
    printf("Usage: bugreport [options]\n"
           "  --server <url>    LAN server URL (e.g. http://192.168.1.10:8088)\n"
           "  --token <str>     Optional X-Bugreport-Token header\n"
           "  --note <text>     Optional human description in manifest.json\n"
           "  --out <path>      Save archive to path and keep local copy\n"
           "  --no-upload       Collect locally only without uploading\n"
           "  --timeout <sec>   Network timeout in seconds (1..300, default 15)\n"
           "  --help            Show this help\n");
}

static const char *path_basename(const char *p)
{
    const char *s = strrchr(p, '/');
    return s ? (s + 1) : p;
}

int main(int argc, char **argv)
{
    /* Prevent SIGPIPE termination if /bin/gzip or peer closes early */
    signal(SIGPIPE, SIG_IGN);

    struct bugreport_config cfg;
    bugreport_config_init(&cfg);
    (void)bugreport_config_load_file(BUGREPORT_DEFAULT_CONF, &cfg);

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            print_usage();
            return 0;
        } else if (strcmp(argv[i], "--server") == 0 && i + 1 < argc) {
            snprintf(cfg.server_url, sizeof(cfg.server_url), "%s", argv[++i]);
        } else if (strcmp(argv[i], "--token") == 0 && i + 1 < argc) {
            snprintf(cfg.token, sizeof(cfg.token), "%s", argv[++i]);
        } else if (strcmp(argv[i], "--note") == 0 && i + 1 < argc) {
            snprintf(cfg.note, sizeof(cfg.note), "%s", argv[++i]);
        } else if (strcmp(argv[i], "--out") == 0 && i + 1 < argc) {
            snprintf(cfg.out_path, sizeof(cfg.out_path), "%s", argv[++i]);
            cfg.keep_local = true;
        } else if (strcmp(argv[i], "--no-upload") == 0) {
            cfg.no_upload = true;
            cfg.keep_local = true;
        } else if (strcmp(argv[i], "--timeout") == 0 && i + 1 < argc) {
            int t = atoi(argv[++i]);
            if (t < 1 || t > BUGREPORT_MAX_TIMEOUT) {
                fprintf(stderr, "bugreport: --timeout must be 1..%d\n",
                        BUGREPORT_MAX_TIMEOUT);
                return 1;
            }
            cfg.timeout_sec = t;
        } else {
            fprintf(stderr, "bugreport: unknown or incomplete option: %s\n", argv[i]);
            print_usage();
            return 1;
        }
    }

    struct bugreport_url url;
    if (!cfg.no_upload) {
        if (cfg.server_url[0] == '\0') {
            fprintf(stderr,
                    "bugreport: no server configured (pass --server http://<ip>:<port> "
                    "or set server= in %s, or use --no-upload)\n",
                    BUGREPORT_DEFAULT_CONF);
            return 1;
        }
        if (bugreport_parse_url(cfg.server_url, &url) != 0) {
            fprintf(stderr,
                    "bugreport: invalid server URL '%s' (expected http://<ipv4>[:<port>])\n",
                    cfg.server_url);
            return 1;
        }
    }

    struct bugreport_manifest *mf =
        (struct bugreport_manifest *)calloc(1, sizeof(*mf));
    if (!mf) {
        fprintf(stderr, "bugreport: out of memory\n");
        return 2;
    }

    char stage_dir[128];
    snprintf(stage_dir, sizeof(stage_dir), "/tmp/bugreport-stage-%d", (int)getpid());
    bugreport_rm_rf(stage_dir);

    int rc = bugreport_collect_all(stage_dir, cfg.note, mf);
    if (rc < 0) {
        fprintf(stderr, "bugreport: collection failed (err=%d)\n", -rc);
        bugreport_rm_rf(stage_dir);
        free(mf);
        return 2;
    }

    char boot8[9];
    size_t bi = 0;
    for (size_t i = 0; mf->boot_id[i] && bi < 8u; i++) {
        if (mf->boot_id[i] != '-')
            boot8[bi++] = mf->boot_id[i];
    }
    boot8[bi] = '\0';
    if (bi == 0)
        strcpy(boot8, "nobootid");

    char root_prefix[64];
    snprintf(root_prefix, sizeof(root_prefix), "bugreport-%s-%llu",
             boot8, (unsigned long long)mf->timestamp_utc);

    if (cfg.out_path[0] == '\0') {
        snprintf(cfg.out_path, sizeof(cfg.out_path), "/tmp/%s.tar.gz", root_prefix);
    }

    /* Check if gzip will be used so manifest.json matches actual archive */
    struct stat gz_st;
    if (stat("/bin/gzip", &gz_st) != 0 || !S_ISREG(gz_st.st_mode)) {
        snprintf(mf->compression, sizeof(mf->compression), "none");
        if (!cfg.keep_local) {
            snprintf(cfg.out_path, sizeof(cfg.out_path), "/tmp/%s.tar", root_prefix);
        }
    }

    rc = bugreport_write_manifest(stage_dir, mf);
    if (rc < 0) {
        fprintf(stderr, "bugreport: failed to write manifest.json (err=%d)\n", -rc);
        bugreport_rm_rf(stage_dir);
        free(mf);
        return 2;
    }

    bool used_gzip = false;
    rc = bugreport_create_archive(stage_dir, root_prefix, cfg.out_path, &used_gzip);
    bugreport_rm_rf(stage_dir);
    free(mf);

    if (rc < 0) {
        fprintf(stderr, "bugreport: failed to create archive '%s' (err=%d)\n",
                cfg.out_path, -rc);
        (void)unlink(cfg.out_path);
        return 2;
    }

    if (cfg.no_upload) {
        printf("bugreport: saved locally to %s\n", cfg.out_path);
        return 0;
    }

    const char *ctype = used_gzip ? "application/gzip" : "application/x-tar";
    int http_status = 0;
    char resp_body[512];
    rc = bugreport_http_upload(&url, cfg.out_path, path_basename(cfg.out_path),
                               ctype, cfg.token, cfg.timeout_sec,
                               &http_status, resp_body, sizeof(resp_body));
    if (rc != 0) {
        fprintf(stderr,
                "bugreport: upload to %s:%u failed (err=%d, http=%d); local archive preserved at %s\n",
                url.host, (unsigned)url.port, -rc, http_status, cfg.out_path);
        if (resp_body[0] != '\0')
            fprintf(stderr, "server response: %s\n", resp_body);
        return 3;
    }

    printf("bugreport: uploaded %s (HTTP %d)\n", path_basename(cfg.out_path), http_status);
    if (resp_body[0] != '\0')
        printf("%s", resp_body);

    if (!cfg.keep_local)
        (void)unlink(cfg.out_path);
    return 0;
}
