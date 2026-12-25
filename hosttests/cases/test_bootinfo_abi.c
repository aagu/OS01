/* @os01-test
 * id: test_bootinfo_abi
 * layer: host
 * subsystem: framework
 * timing: strict
 * tier: nightly
 * link: bootinfo-abi
 * framework: none
 * scenarios: [framework.bootinfo.abi]
 */
/*
 * Host unit test for shared/include/core/bootinfo.h frozen v6 ABI.
 */
#include <core/bootinfo.h>
#include "../include/test_framework.h"
#include <stdio.h>
#include <string.h>

_Static_assert(BOOT_CONTEXT_MAGIC == UINT32_C(0x4f533031), "magic");
_Static_assert(BOOT_CONTEXT_VERSION_V3 == 3u, "v3 version");
_Static_assert(BOOT_CONTEXT_V3_SIZE == 200u, "v3 size");
_Static_assert(BOOT_CONTEXT_VERSION == 6u, "v6 version");
_Static_assert(BOOT_CONTEXT_SIZE == 216u, "v6 size");
_Static_assert(BOOT_CONTEXT_HAS_EXT == (1u << 9), "HAS_EXT bit 9");
_Static_assert(offsetof(struct boot_context, boot_device) == 136u, "boot_device");
_Static_assert(offsetof(struct boot_context, early_mmio) == 176u, "early_mmio");
_Static_assert(offsetof(struct boot_context, ext) == 200u, "ext");
_Static_assert(sizeof(struct boot_context) == 216u, "sizeof boot_context");

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL: %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        return 1; \
    } \
} while (0)

static int run_bootinfo_abi_checks(void)
{
    struct boot_context ctx;

    /* 1. Default init produces valid v6 with zeroed ext */
    boot_context_init(&ctx);
    CHECK(ctx.magic == BOOT_CONTEXT_MAGIC);
    CHECK(ctx.version == BOOT_CONTEXT_VERSION);
    CHECK(ctx.size == BOOT_CONTEXT_SIZE);
    CHECK(ctx.flags == 0u);
    CHECK(ctx.ext.phys == 0u && ctx.ext.size == 0u && ctx.ext.reserved == 0u);
    CHECK(boot_context_valid(&ctx));

    /* 2. Reject NULL / bad magic / retired v4 & v5 */
    CHECK(!boot_context_valid(NULL));
    ctx.magic = 0u;
    CHECK(!boot_context_valid(&ctx));
    ctx.magic = BOOT_CONTEXT_MAGIC;

    ctx.version = 4u;
    ctx.size = 240u;
    CHECK(!boot_context_valid(&ctx));
    ctx.version = 5u;
    ctx.size = 248u;
    CHECK(!boot_context_valid(&ctx));

    /* 3. Legacy v3/200 compatibility */
    memset(&ctx, 0, sizeof(ctx));
    ctx.magic = BOOT_CONTEXT_MAGIC;
    ctx.version = BOOT_CONTEXT_VERSION_V3;
    ctx.size = BOOT_CONTEXT_V3_SIZE;
    CHECK(boot_context_valid(&ctx));
    ctx.flags = BOOT_CONTEXT_HAS_EXT;
    CHECK(!boot_context_valid(&ctx));
    ctx.flags = 0u;
    ctx.size = BOOT_CONTEXT_SIZE;
    CHECK(!boot_context_valid(&ctx));

    /* 4. v6 without HAS_EXT rejects any non-zero ext field */
    boot_context_init(&ctx);
    ctx.ext.phys = UINT64_C(0x1000);
    CHECK(!boot_context_valid(&ctx));
    ctx.ext.phys = 0u;
    ctx.ext.size = 16u;
    CHECK(!boot_context_valid(&ctx));
    ctx.ext.size = 0u;
    ctx.ext.reserved = 1u;
    CHECK(!boot_context_valid(&ctx));
    ctx.ext.reserved = 0u;
    CHECK(boot_context_valid(&ctx));

    /* 5. v6 with HAS_EXT requires aligned phys != 0, size in [16, 64KiB] 8B-aligned, reserved == 0 */
    ctx.flags = BOOT_CONTEXT_HAS_EXT;
    CHECK(!boot_context_valid(&ctx)); /* phys == 0, size == 0 */

    ctx.ext.phys = UINT64_C(0x10100);
    ctx.ext.size = 0u;
    CHECK(!boot_context_valid(&ctx)); /* size == 0 forbidden */

    ctx.ext.size = 8u;
    CHECK(!boot_context_valid(&ctx)); /* < 16 */

    ctx.ext.size = 20u;
    CHECK(!boot_context_valid(&ctx)); /* non-8B-aligned */

    ctx.ext.size = BOOT_EXT_MAX_SIZE + 8u;
    CHECK(!boot_context_valid(&ctx)); /* > 64 KiB */

    ctx.ext.size = 24u;
    ctx.ext.phys = UINT64_C(0x10104);
    CHECK(!boot_context_valid(&ctx)); /* phys not 8B-aligned */

    ctx.ext.phys = UINT64_C(0x10100);
    ctx.ext.reserved = 1u;
    CHECK(!boot_context_valid(&ctx));

    ctx.ext.reserved = 0u;
    CHECK(boot_context_valid(&ctx));

    ctx.size = BOOT_CONTEXT_V3_SIZE;
    CHECK(!boot_context_valid(&ctx));

    printf("PASS: test_bootinfo_abi\n");
    return 0;
}

static void case_bootinfo_abi_checks(void)
{
    assert_eq(0, run_bootinfo_abi_checks());
}

HOST_CASE(bootinfo_abi, bootinfo_abi_checks, NULL, case_bootinfo_abi_checks, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
