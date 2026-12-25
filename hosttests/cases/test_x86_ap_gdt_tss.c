/* @os01-test
 * id: test_x86_ap_gdt_tss
 * layer: host
 * subsystem: intr
 * timing: strict
 * tier: pr
 * link: x86-ap-gdt-tss
 * scenarios: [intr.x86_ap_gdt_tss.unit]
 */
/* hosttests/cases/test_x86_ap_gdt_tss.c — remove-nr-cpus P4 Task 9.
 *
 * Pins the per-AP GDT/TSS/IST construction contract (spec §3.4.1):
 *   - every AP gets its own GDT whose first eight descriptors mirror the
 *     BSP's, with its own 16-byte TSS descriptor at the fixed index 8
 *     (selector 0x40, identical to the BSP's TSS selector);
 *   - the descriptor base resolves to that AP's TSS, limit is 103, and
 *     the type byte is the available 64-bit TSS (0x89);
 *   - IST1..IST7 point at seven dedicated stacks: each top is 16-byte
 *     aligned, belongs to that AP's own storage, is unique within the
 *     AP, and never aliases the BSP's static IST stacks;
 *   - CPU 64 (the highest CPU the phase-4 matrix boots) is built
 *     independently from another AP: bases and stack tops do not
 *     collide;
 *   - the magic-tagged identity lookup only accepts a live AP state.
 *
 * The builder is pure computation (no asm), so the host exercises the
 * exact function the x86 SMP boot path calls before each SIPI.
 */
#include "test_framework.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <arch/x86_64/tss.h>

#ifndef OS01_KERNEL_SRC
#define OS01_KERNEL_SRC "."
#endif

/* The BSP's static IST stack tops from INIT_TSS: an AP must never reuse
 * these (they belong to the BSP) and must never reuse each other's. */
static const uint64_t bsp_static_ist_top[3] = {
    UINT64_C(0xffff800000007c00),   /* ist1 */
    UINT64_C(0xffff800000006c00),   /* ist2 */
    UINT64_C(0xffff800000005c00),   /* ist3 */
};

static void decode_tss_descriptor(const uint64_t desc[2], uint64_t *base,
                                  uint64_t *limit)
{
    uint64_t low = desc[0];
    uint64_t hi = desc[1];

    *limit = (low & 0xffff) | (((low >> 48) & 0xf) << 16);
    *base = ((low >> 16) & 0xffff)
          | (((low >> 32) & 0xff) << 16)
          | (((low >> 56) & 0xff) << 24)
          | ((hi & 0xffffffff) << 32);
}

static void fill_bsp_gdt(uint64_t gdt[X86_AP_TSS_INDEX])
{
    for (uint32_t i = 0; i < X86_AP_TSS_INDEX; i++)
        gdt[i] = UINT64_C(0x0000a50000000000) | i;
}

static struct x86_ap_boot_state *alloc_state(void)
{
    struct x86_ap_boot_state *st = calloc(1, sizeof(*st));
    if (!st) {
        printf("  [FAIL] cannot allocate x86_ap_boot_state\n");
        exit(1);
    }
    return st;
}

TEST_FUNC(test_ap64_gdt_and_tss_descriptor)
{
    uint64_t bsp_gdt[X86_AP_TSS_INDEX];
    struct tss_struct bsp_tss;
    fill_bsp_gdt(bsp_gdt);
    memset(&bsp_tss, 0, sizeof(bsp_tss));
    bsp_tss.ist1 = bsp_static_ist_top[0];
    bsp_tss.ist2 = bsp_static_ist_top[1];
    bsp_tss.ist3 = bsp_static_ist_top[2];

    struct x86_ap_boot_state *st = alloc_state();
    x86_ap_boot_state_build(st, 64, bsp_gdt, &bsp_tss);

    assert_eq(X86_AP_BOOT_STATE_MAGIC, st->magic);
    assert_eq(64, st->cpu_id);

    /* The standard selectors 0x08/0x10/0x28/0x30 keep their BSP values. */
    for (uint32_t i = 0; i < X86_AP_TSS_INDEX; i++)
        assert_eq(bsp_gdt[i], st->gdt[i]);

    uint64_t base = 0, limit = 0;
    decode_tss_descriptor(&st->gdt[X86_AP_TSS_INDEX], &base, &limit);
    assert_eq((uint64_t)(uintptr_t)&st->tss, base);
    assert_eq(103, limit);
    assert_eq(UINT64_C(0x89), (st->gdt[X86_AP_TSS_INDEX] >> 40) & 0xffu);
    assert_eq(X86_AP_TSS_SELECTOR, 0x40);

    /* The TSS base is this AP's own state, never the BSP's. */
    assert_true((uintptr_t)&st->tss != (uintptr_t)&bsp_tss);
    assert_eq(0, st->tss.rsp0);
    assert_eq(0, st->tss.rsp1);
    assert_eq(0, st->tss.rsp2);

    free(st);
}

TEST_FUNC(test_ap64_ist_stacks_are_independent)
{
    uint64_t bsp_gdt[X86_AP_TSS_INDEX];
    struct tss_struct bsp_tss;
    fill_bsp_gdt(bsp_gdt);
    memset(&bsp_tss, 0, sizeof(bsp_tss));
    bsp_tss.ist1 = bsp_static_ist_top[0];
    bsp_tss.ist2 = bsp_static_ist_top[1];
    bsp_tss.ist3 = bsp_static_ist_top[2];

    struct x86_ap_boot_state *st = alloc_state();
    x86_ap_boot_state_build(st, 64, bsp_gdt, &bsp_tss);

    const uint64_t tops[X86_AP_IST_STACK_COUNT] = {
        st->tss.ist1, st->tss.ist2, st->tss.ist3, st->tss.ist4,
        st->tss.ist5, st->tss.ist6, st->tss.ist7,
    };

    for (uint32_t i = 0; i < X86_AP_IST_STACK_COUNT; i++) {
        uintptr_t low = (uintptr_t)&st->ist_stacks[i][0];
        uintptr_t expected_top = low + X86_AP_IST_STACK_SIZE;

        assert_eq(expected_top, (uintptr_t)tops[i]);
        assert_true((tops[i] % 16u) == 0);   /* 16-byte stack alignment */
        assert_true(tops[i] > low);

        /* Never the BSP's static stacks. */
        for (uint32_t b = 0; b < 3; b++)
            assert_true(tops[i] != bsp_static_ist_top[b]);

        /* Never another IST slot of this AP. */
        for (uint32_t j = i + 1; j < X86_AP_IST_STACK_COUNT; j++)
            assert_true(tops[i] != tops[j]);
    }

    /* The stacks themselves are distinct disjoint 4 KiB ranges. */
    for (uint32_t i = 0; i < X86_AP_IST_STACK_COUNT; i++) {
        for (uint32_t j = i + 1; j < X86_AP_IST_STACK_COUNT; j++) {
            uintptr_t a = (uintptr_t)&st->ist_stacks[i][0];
            uintptr_t b = (uintptr_t)&st->ist_stacks[j][0];
            assert_true(a + X86_AP_IST_STACK_SIZE <= b ||
                        b + X86_AP_IST_STACK_SIZE <= a);
        }
    }

    free(st);
}

TEST_FUNC(test_ap64_and_ap63_are_distinct)
{
    uint64_t bsp_gdt[X86_AP_TSS_INDEX];
    struct tss_struct bsp_tss;
    fill_bsp_gdt(bsp_gdt);
    memset(&bsp_tss, 0, sizeof(bsp_tss));

    struct x86_ap_boot_state *a = alloc_state();
    struct x86_ap_boot_state *b = alloc_state();
    x86_ap_boot_state_build(a, 64, bsp_gdt, &bsp_tss);
    x86_ap_boot_state_build(b, 63, bsp_gdt, &bsp_tss);

    assert_true(&a->tss != &b->tss);
    assert_true(a->gdt != b->gdt);

    const uint64_t tops_a[X86_AP_IST_STACK_COUNT] = {
        a->tss.ist1, a->tss.ist2, a->tss.ist3, a->tss.ist4,
        a->tss.ist5, a->tss.ist6, a->tss.ist7,
    };
    const uint64_t tops_b[X86_AP_IST_STACK_COUNT] = {
        b->tss.ist1, b->tss.ist2, b->tss.ist3, b->tss.ist4,
        b->tss.ist5, b->tss.ist6, b->tss.ist7,
    };
    for (uint32_t i = 0; i < X86_AP_IST_STACK_COUNT; i++) {
        assert_true(tops_a[i] != tops_b[i]);
        assert_true(tops_a[i] != 0 && tops_b[i] != 0);
    }

    assert_true(x86_ap_boot_state_from_tss(&a->tss) == a);
    assert_true(x86_ap_boot_state_from_tss(&b->tss) == b);
    assert_true(x86_ap_boot_state_from_tss(&a->tss) != b);

    free(a);
    free(b);
}

TEST_FUNC(test_tss_install_writes_only_the_tss_base)
{
    uint64_t bsp_gdt[X86_AP_TSS_INDEX];
    struct tss_struct bsp_tss;
    fill_bsp_gdt(bsp_gdt);
    memset(&bsp_tss, 0, sizeof(bsp_tss));

    struct x86_ap_boot_state *st = alloc_state();
    x86_ap_boot_state_build(st, 64, bsp_gdt, &bsp_tss);

    const uint64_t rsp0 = UINT64_C(0xffff800020008000);
    const uint64_t ist[X86_AP_IST_STACK_COUNT] = {
        st->tss.ist1, st->tss.ist2, st->tss.ist3, st->tss.ist4,
        st->tss.ist5, st->tss.ist6, st->tss.ist7,
    };

    /* Production seam: install through the AP helper, which must pass
     * &state->tss (the hardware TSS base, offset 8 of the block). */
    x86_ap_tss_install(st, rsp0);
    assert_eq(X86_AP_BOOT_STATE_MAGIC, st->magic);
    assert_eq(64, st->cpu_id);
    assert_eq(rsp0, st->tss.rsp0);
    assert_eq(0, st->tss.rsp1);
    assert_eq(0, st->tss.rsp2);
    assert_eq(ist[0], st->tss.ist1);
    assert_eq(ist[1], st->tss.ist2);
    assert_eq(ist[2], st->tss.ist3);
    assert_eq(ist[3], st->tss.ist4);
    assert_eq(ist[4], st->tss.ist5);
    assert_eq(ist[5], st->tss.ist6);
    assert_eq(ist[6], st->tss.ist7);
    /* The identity lookup still accepts the state after the install. */
    assert_true(x86_ap_boot_state_from_tss(&st->tss) == st);

    /* Counter-proof: handing set_tss64() the enclosing block (the old
     * bug) writes 8 bytes early and visibly corrupts magic/cpu_id. */
    struct x86_ap_boot_state *bad = alloc_state();
    x86_ap_boot_state_build(bad, 63, bsp_gdt, &bsp_tss);
    set_tss64((void *)bad, rsp0, 0, 0,
              ist[0], ist[1], ist[2], ist[3], ist[4], ist[5], ist[6]);
    assert_true(bad->magic != X86_AP_BOOT_STATE_MAGIC ||
                bad->cpu_id != 63);
    /* The magic can survive (bytes 0..3) while cpu_id is overwritten by
     * the low half of rsp0; unwind's cpu_id identity check must then
     * reject the recovered state. */
    struct x86_ap_boot_state *recovered =
        x86_ap_boot_state_from_tss(&bad->tss);
    assert_true(recovered == NULL || recovered->cpu_id != 63);

    free(st);
    free(bad);
}

TEST_FUNC(test_production_ap_init_uses_the_tss_base)
{
    /* The AP bring-up is not host-linkable; pin the exact seam that the
     * wrong-pointer bug violated: the production call must go through
     * x86_ap_tss_install(state, ...) and never set_tss64(state, ...). */
    const char *path = OS01_KERNEL_SRC "/kernel/arch/x86_64/smp/smp.c";
    FILE *f = fopen(path, "r");
    assert_true(f != NULL);
    if (!f) return;
    size_t cap = 1 << 16, len = 0;
    char *buf = malloc(cap);
    assert_true(buf != NULL);
    if (!buf) { fclose(f); return; }
    for (;;) {
        if (len + 4096 + 1 > cap) {
            cap *= 2;
            char *nb = realloc(buf, cap);
            assert_true(nb != NULL);
            if (!nb) { free(buf); fclose(f); return; }
            buf = nb;
        }
        size_t got = fread(buf + len, 1, 4096, f);
        len += got;
        if (got < 4096)
            break;
    }
    buf[len] = '\0';
    fclose(f);

    assert_true(strstr(buf, "x86_ap_tss_install(apst,") != NULL);
    assert_true(strstr(buf, "set_tss64(apst,") == NULL);
    free(buf);
}

TEST_FUNC(test_identity_lookup_rejects_non_ap_tss)
{
    struct tss_struct plain;
    memset(&plain, 0, sizeof(plain));

    assert_true(x86_ap_boot_state_from_tss(NULL) == NULL);
    assert_true(x86_ap_boot_state_from_tss(&plain) == NULL);

    uint64_t bsp_gdt[X86_AP_TSS_INDEX];
    fill_bsp_gdt(bsp_gdt);
    struct tss_struct bsp_tss;
    memset(&bsp_tss, 0, sizeof(bsp_tss));
    struct x86_ap_boot_state *st = alloc_state();
    x86_ap_boot_state_build(st, 64, bsp_gdt, &bsp_tss);

    assert_true(x86_ap_boot_state_from_tss(&st->tss) == st);

    /* A forged/foreign magic must fail closed. */
    st->magic = 0;
    assert_true(x86_ap_boot_state_from_tss(&st->tss) == NULL);

    free(st);
}

HOST_CASE(x86_ap_gdt_tss, test_ap64_gdt_and_tss_descriptor, NULL, test_ap64_gdt_and_tss_descriptor, NULL);
HOST_CASE(x86_ap_gdt_tss, test_ap64_ist_stacks_are_independent, NULL, test_ap64_ist_stacks_are_independent, NULL);
HOST_CASE(x86_ap_gdt_tss, test_ap64_and_ap63_are_distinct, NULL, test_ap64_and_ap63_are_distinct, NULL);
HOST_CASE(x86_ap_gdt_tss, test_tss_install_writes_only_the_tss_base, NULL, test_tss_install_writes_only_the_tss_base, NULL);
HOST_CASE(x86_ap_gdt_tss, test_production_ap_init_uses_the_tss_base, NULL, test_production_ap_init_uses_the_tss_base, NULL);
HOST_CASE(x86_ap_gdt_tss, test_identity_lookup_rejects_non_ap_tss, NULL, test_identity_lookup_rejects_non_ap_tss, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
