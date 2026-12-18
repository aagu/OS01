/* kernel/selftest/ktest_config.c — Runtime test config & fault-point parser */
#include <selftest/ktest.h>
#include <stddef.h>
#include <string.h>

#define KTEST_STR_MAX 64
#define KTEST_FW_CFG_BUF_MAX 256

static char g_ktest_fault[KTEST_STR_MAX];
static char g_ktest_suite[KTEST_STR_MAX];
static int g_ktest_expect_panic = 0;
static char g_ktest_fw_buf[KTEST_FW_CFG_BUF_MAX];

static void copy_tok(char *dst, size_t cap, const char *src, size_t len)
{
    size_t n = (len < cap - 1u) ? len : (cap - 1u);
    memcpy(dst, src, n);
    dst[n] = '\0';
}

void ktest_config_reset(void)
{
    g_ktest_fault[0] = '\0';
    g_ktest_suite[0] = '\0';
    g_ktest_expect_panic = 0;
}

int ktest_config_parse(const char *str)
{
    if (!str)
        return -1;

    const char *p = str;
    while (*p != '\0') {
        while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r' || *p == ',')
            p++;
        if (*p == '\0')
            break;

        const char *start = p;
        while (*p != '\0' && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r' && *p != ',')
            p++;
        size_t len = (size_t)(p - start);

        if (len > 12u && strncmp(start, "ktest.fault=", 12) == 0) {
            copy_tok(g_ktest_fault, sizeof(g_ktest_fault), start + 12, len - 12u);
        } else if (len > 12u && strncmp(start, "ktest.suite=", 12) == 0) {
            copy_tok(g_ktest_suite, sizeof(g_ktest_suite), start + 12, len - 12u);
        } else if (len > 19u && strncmp(start, "ktest.expect_panic=", 19) == 0) {
            g_ktest_expect_panic = (start[19] == '1') ? 1 : 0;
        }
    }
    return 0;
}

int ktest_config_init(void)
{
#ifndef OS01_HOST_TEST
    int n = arch_fw_cfg_read_file("opt/os01/test", g_ktest_fw_buf,
                                  (uint32_t)(sizeof(g_ktest_fw_buf) - 1u));
    if (n > 0) {
        g_ktest_fw_buf[n] = '\0';
        return ktest_config_parse(g_ktest_fw_buf);
    }
#endif
    (void)g_ktest_fw_buf;
    return 0;
}

int ktest_fault_active(const char *name)
{
    if (!name || name[0] == '\0' || g_ktest_fault[0] == '\0')
        return 0;
    if (strcmp(g_ktest_fault, "*") == 0)
        return 1;
    return (strcmp(g_ktest_fault, name) == 0) ? 1 : 0;
}

const char *ktest_fault_name(void)
{
    return (g_ktest_fault[0] != '\0') ? g_ktest_fault : NULL;
}

int ktest_expect_panic(void)
{
    return g_ktest_expect_panic;
}

const char *ktest_suite_filter(void)
{
    return (g_ktest_suite[0] != '\0') ? g_ktest_suite : NULL;
}
