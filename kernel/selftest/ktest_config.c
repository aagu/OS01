/* kernel/selftest/ktest_config.c — Runtime test config & fault-point parser */
#include <selftest/ktest.h>
#include <stddef.h>
#include <string.h>

#if defined(__aarch64__) && !defined(OS01_HOST_TEST)
#include <core/bootinfo.h>
#include <arch/aarch64/boot_ext.h>
#endif

#define KTEST_STR_MAX 64
#define KTEST_PARAM_MAX 128
#define KTEST_FW_CFG_BUF_MAX 256

static char g_ktest_fault[KTEST_STR_MAX];
static char g_ktest_suite[KTEST_STR_MAX];
static char g_ktest_case[KTEST_STR_MAX];
static char g_ktest_param[KTEST_PARAM_MAX];
static int g_ktest_expect_panic = 0;
static int g_ktest_loaded = 0;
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
    g_ktest_case[0] = '\0';
    g_ktest_param[0] = '\0';
    g_ktest_expect_panic = 0;
    g_ktest_loaded = 0;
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
        } else if (len > 11u && strncmp(start, "ktest.case=", 11) == 0) {
            copy_tok(g_ktest_case, sizeof(g_ktest_case), start + 11, len - 11u);
        } else if (len > 12u && strncmp(start, "ktest.param=", 12) == 0) {
            copy_tok(g_ktest_param, sizeof(g_ktest_param), start + 12, len - 12u);
        } else if (len > 19u && strncmp(start, "ktest.expect_panic=", 19) == 0) {
            g_ktest_expect_panic = (start[19] == '1') ? 1 : 0;
        }
    }
    return 0;
}

int ktest_config_init_early(const void *bootctx)
{
    if (g_ktest_loaded)
        return 0;

#if defined(__aarch64__) && !defined(OS01_HOST_TEST)
    const struct boot_context *ctx = (const struct boot_context *)bootctx;
    if (ctx && (ctx->flags & BOOT_CONTEXT_HAS_EXT) != 0u) {
        const void *ext_base = (const void *)(uintptr_t)ctx->ext.phys;
        const struct boot_ktest_config_info *info = NULL;
        if (aarch64_ktest_config_get(ctx, ext_base, &info) == BOOT_EXT_OK && info) {
            g_ktest_loaded = 1;
            return ktest_config_parse(info->data);
        }
    }
    return 0;
#elif defined(__x86_64__) && !defined(OS01_HOST_TEST)
    (void)bootctx;
    int n = arch_fw_cfg_read_file("opt/os01/test", g_ktest_fw_buf,
                                  (uint32_t)(sizeof(g_ktest_fw_buf) - 1u));
    if (n > 0) {
        g_ktest_fw_buf[n] = '\0';
        g_ktest_loaded = 1;
        return ktest_config_parse(g_ktest_fw_buf);
    }
    return 0;
#else
    (void)bootctx;
    (void)g_ktest_fw_buf;
    return 0;
#endif
}

int ktest_config_init(void)
{
    if (g_ktest_loaded)
        return 0;
#ifndef OS01_HOST_TEST
    int n = arch_fw_cfg_read_file("opt/os01/test", g_ktest_fw_buf,
                                  (uint32_t)(sizeof(g_ktest_fw_buf) - 1u));
    if (n > 0) {
        g_ktest_fw_buf[n] = '\0';
        g_ktest_loaded = 1;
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

const char *ktest_case_filter(void)
{
    return (g_ktest_case[0] != '\0') ? g_ktest_case : NULL;
}

const char *ktest_param_value(void)
{
    return (g_ktest_param[0] != '\0') ? g_ktest_param : NULL;
}

int ktest_config_is_loaded(void)
{
    return g_ktest_loaded;
}
