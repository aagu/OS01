/* @os01-test
 * id: test_bugreport_logic
 * layer: host
 * subsystem: monitor
 * timing: strict
 * tier: pr
 * link: bugreport-logic
 * framework: none
 * scenarios: [userland.bugreport.host]
 */

#include <assert.h>
#include "../include/test_framework.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "bugreport.h"

static void test_config_parse(void)
{
    struct bugreport_config cfg;
    bugreport_config_init(&cfg);
    assert(cfg.timeout_sec == BUGREPORT_DEFAULT_TIMEOUT);

    const char *text =
        "# comment line\n"
        "\n"
        "server = http://192.168.1.50:8088 \n"
        "token=my-lan-token\n"
        "timeout = 42\n"
        "unknown_key=ignored\n";
    assert(bugreport_config_parse_buf(text, &cfg) == 0);
    assert(strcmp(cfg.server_url, "http://192.168.1.50:8088") == 0);
    assert(strcmp(cfg.token, "my-lan-token") == 0);
    assert(cfg.timeout_sec == 42);

    /* Out-of-range timeout is ignored */
    assert(bugreport_config_parse_buf("timeout=9999\n", &cfg) == 0);
    assert(cfg.timeout_sec == 42);
}

static void test_url_parse(void)
{
    struct bugreport_url u;
    assert(bugreport_parse_url("http://10.0.2.2:8088", &u) == 0);
    assert(strcmp(u.host, "10.0.2.2") == 0);
    assert(u.port == 8088);
    assert(strcmp(u.path, "/api/v1/reports") == 0);

    assert(bugreport_parse_url("http://192.168.1.10/", &u) == 0);
    assert(strcmp(u.host, "192.168.1.10") == 0);
    assert(u.port == 80);
    assert(strcmp(u.path, "/api/v1/reports") == 0);

    assert(bugreport_parse_url("http://192.168.1.10:9000/prefix/", &u) == 0);
    assert(u.port == 9000);
    assert(strcmp(u.path, "/prefix/api/v1/reports") == 0);

    assert(bugreport_parse_url("http://10.0.2.2:8088/api/v1/reports", &u) == 0);
    assert(u.port == 8088);
    assert(strcmp(u.path, "/api/v1/reports") == 0);

    assert(bugreport_parse_url("http://10.0.2.2:8088/api/v1/reports/", &u) == 0);
    assert(strcmp(u.path, "/api/v1/reports") == 0);

    /* Reject non-http, empty host, bad ports */
    assert(bugreport_parse_url("https://10.0.2.2:8088", &u) != 0);
    assert(bugreport_parse_url("http://:8088", &u) != 0);
    assert(bugreport_parse_url("http://10.0.2.2:0", &u) != 0);
    assert(bugreport_parse_url("http://10.0.2.2:70000", &u) != 0);
    assert(bugreport_parse_url("http://10.0.2.2:abc", &u) != 0);
}

static void test_json_escape(void)
{
    char out[64];
    size_t n = bugreport_json_escape("a\"b\\c\nd\te", out, sizeof(out));
    assert(n == strlen(out));
    assert(strcmp(out, "a\\\"b\\\\c\\nd\\te") == 0);
}

static void test_ustar_header(void)
{
    uint8_t hdr[512];
    assert(bugreport_tar_format_header(hdr, "bugreport-1/manifest.json",
                                       0644u, 1234u, 1700000000u, '0') == 0);
    assert(memcmp(hdr, "bugreport-1/manifest.json", 25) == 0);
    assert(memcmp(hdr + 257, "ustar", 6) == 0);
    assert(hdr[156] == '0');

    /* Verify standard ustar unsigned-byte checksum */
    unsigned int stored = 0;
    for (int i = 0; i < 6; i++)
        stored = stored * 8u + (unsigned int)(hdr[148 + i] - '0');

    unsigned int recomputed = 0;
    for (size_t i = 0; i < 512u; i++) {
        if (i >= 148u && i < 156u)
            recomputed += ' ';
        else
            recomputed += hdr[i];
    }
    assert(stored == recomputed);

    /* Reject empty or >100 byte names */
    assert(bugreport_tar_format_header(hdr, "", 0644u, 0, 0, '0') != 0);
    char longname[120];
    memset(longname, 'x', sizeof(longname) - 1u);
    longname[sizeof(longname) - 1u] = '\0';
    assert(bugreport_tar_format_header(hdr, longname, 0644u, 0, 0, '0') != 0);
}

HOST_CASE(bugreport_logic, test_config_parse, NULL, test_config_parse, NULL);
HOST_CASE(bugreport_logic, test_url_parse, NULL, test_url_parse, NULL);
HOST_CASE(bugreport_logic, test_json_escape, NULL, test_json_escape, NULL);
HOST_CASE(bugreport_logic, test_ustar_header, NULL, test_ustar_header, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
