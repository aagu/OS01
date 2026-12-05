/* @os01-test
 * id: test_q8b_xhci_resources
 * layer: host
 * subsystem: drivers
 * timing: strict
 * tier: nightly
 * link: q8b-xhci-resources
 * scenarios: [driver.aarch64.q8b_xhci_resources]
 */
#include "test_framework.h"
#undef Phy_To_Virt
#undef Virt_To_Phy
#undef spin_lock_irqsave
#undef spin_unlock_irqrestore
#define spin_lock_irqsave(l, f) do { (void)(l); (f) = 0; } while (0)
#define spin_unlock_irqrestore(l, f) do { (void)(l); (void)(f); } while (0)
#include <arch/aarch64/boot_direct_map.h>
#include <arch/aarch64/boot_layout.h>
#include <arch/aarch64/boot_mmio.h>
#include <arch/aarch64/page_table.h>
#include <arch/aarch64/q8b_usb_profile.h>
#include <arch/aarch64/q8b_xhci.h>
#include <arch/aarch64/uefi_memory_map.h>
#include <arch/aarch64/vmm_gate.h>
#include <arch/mmu.h>
#include <core/bootinfo.h>
#include <arch/aarch64/boot_ext.h>
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

static uint8_t *s_pt_arena;
static size_t s_pt_arena_used;
static const size_t s_pt_arena_size = 2u * 1024u * 1024u;

static uint8_t *s_mmap_low;
static uint64_t s_mock_root_pa;
static uint64_t *s_mock_root;

struct test_efi_desc {
    uint32_t type;
    uint32_t pad;
    uint64_t phys_start;
    uint64_t virt_start;
    uint64_t num_pages;
    uint64_t attribute;
};

int g_log_level = 3;
void _log_err_impl(const char *fmt, ...) { (void)fmt; }
void _log_warn_impl(const char *fmt, ...) { (void)fmt; }
void _log_info_impl(const char *fmt, ...) { (void)fmt; }

uint64_t alloc_4k_page(void)
{
    if (!s_pt_arena || s_pt_arena_used + 0x1000u > s_pt_arena_size)
        return 0;
    uint64_t pa = s_pt_arena_used + 0x100000u;
    memset(s_pt_arena + s_pt_arena_used, 0, 0x1000u);
    s_pt_arena_used += 0x1000u;
    return pa;
}

void free_4k_page(uint64_t phys) { (void)phys; }

uint64_t aarch64_read_ttbr1(void) { return s_mock_root_pa; }

void *Phy_To_Virt(uint64_t phy)
{
    return (void *)(uintptr_t)(ARCH_PAGE_OFFSET + phy);
}

uint64_t Virt_To_Phy(void *virt)
{
    return (uint64_t)(uintptr_t)virt - ARCH_PAGE_OFFSET;
}

bool aarch64_pt_root_is_published(const uint64_t *root)
{
    (void)root;
    return false;
}

void vmm_gate_check(void) {}

static void setup_pt_and_mmap(void)
{
    if (!s_pt_arena) {
        s_pt_arena = mmap((void *)(uintptr_t)(ARCH_PAGE_OFFSET + 0x100000u),
                          s_pt_arena_size, PROT_READ | PROT_WRITE,
                          MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
        if (s_pt_arena == MAP_FAILED)
            s_pt_arena = mmap(NULL, s_pt_arena_size, PROT_READ | PROT_WRITE,
                              MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        assert_true(s_pt_arena != MAP_FAILED);
    }
    if (!s_mmap_low) {
        s_mmap_low = mmap((void *)(uintptr_t)0x02000000u, 0x10000u,
                          PROT_READ | PROT_WRITE,
                          MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
        assert_true(s_mmap_low != MAP_FAILED);
    }
    s_pt_arena_used = 0;
    aarch64_pt_init_locks();
    s_mock_root_pa = alloc_4k_page();
    s_mock_root = (uint64_t *)(uintptr_t)(ARCH_PAGE_OFFSET + s_mock_root_pa);
}

static void init_boot_ctx_with_descs(struct boot_context *ctx,
                                     const struct test_efi_desc *descs,
                                     uint32_t count)
{
    memcpy(s_mmap_low, descs, (size_t)count * sizeof(*descs));
    boot_context_init(ctx);
    ctx->flags |= BOOT_CONTEXT_HAS_ACPI | BOOT_CONTEXT_HAS_BOOT_DEVICE |
                  BOOT_CONTEXT_HAS_MEMORY_MAP;
    ctx->memory.entries = (uint64_t)(uintptr_t)s_mmap_low;
    ctx->memory.entry_count = count;
    ctx->memory.entry_size = (uint32_t)sizeof(*descs);
    ctx->memory.format = BOOT_MEMORY_FORMAT_UEFI_RAW;
    ctx->boot_device.partition_guid[0] = 0x55u;
    ctx->boot_device.partition_number = 1u;
    ctx->boot_device.partition_size_lba = 2048u;
    ctx->boot_device.signature_type = 2u;
    static _Alignas(8) uint8_t s_q8b_ext_buf[64];
    uint32_t ext_sz = 0u;
    struct boot_q8b_usb_info q8b = { .profile_id = 1u, .reserved = 0u };
    (void)boot_ext_append_raw(s_q8b_ext_buf, sizeof(s_q8b_ext_buf), &ext_sz,
                              BOOT_EXT_A64_Q8B_USB, 1u, BOOT_EXT_FLAG_REQUIRED,
                              &q8b, sizeof(q8b));
    ctx->ext.phys = (uint64_t)(uintptr_t)s_q8b_ext_buf;
    ctx->ext.size = ext_sz;
    ctx->ext.reserved = 0u;
    ctx->flags |= BOOT_CONTEXT_HAS_EXT;
}

static struct q8b_usb_profile make_valid_profile(void)
{
    struct q8b_usb_profile p;
    memset(&p, 0, sizeof(p));
    p.profile_id = 1u;
    p.root_port = 1u;
    p.depth = 0u;
    p.route = 0u;
    p.xhci_mmio_base = UINT64_C(0x0a400000);
    p.xhci_mmio_size = UINT64_C(0x8000);
    p.dwc3_mmio_base = UINT64_C(0x0a40c100);
    p.dwc3_mmio_size = UINT64_C(0x1000);
    p.smmu_base = UINT64_C(0x15000000);
    p.smmu_size = UINT64_C(0x100000);
    p.smmu_sid = 0x800u;
    p.smmu_sid_mask = 0x0u;
    p.smmu_max_readable_smrg = 4u;
    p.dma_min_pa = UINT64_C(0x80000000);
    p.dma_limit_pa = UINT64_C(0x100000000);
    p.ac64_allowed = false;
    return p;
}

static void q8b_resources_map_limits(void)
{
    struct boot_context ctx;
    struct q8b_usb_profile prof = make_valid_profile();
    struct test_efi_desc descs[4];
    uint64_t l2_desc = 0;

    setup_pt_and_mmap();

    /* 1. Unknown profile ID -> rejected (-ENODEV) */
    memset(descs, 0, sizeof(descs));
    descs[0] = (struct test_efi_desc){
        .type = AARCH64_UEFI_MEM_MMIO,
        .phys_start = UINT64_C(0x0a400000),
        .num_pages = 16u,
    };
    init_boot_ctx_with_descs(&ctx, descs, 1u);
    {
        static _Alignas(8) uint8_t s_q8b_bad_ext[64];
        uint32_t ext_sz = 0u;
        struct boot_q8b_usb_info q8b = { .profile_id = 999u, .reserved = 0u };
        (void)boot_ext_append_raw(s_q8b_bad_ext, sizeof(s_q8b_bad_ext), &ext_sz,
                                  BOOT_EXT_A64_Q8B_USB, 1u, BOOT_EXT_FLAG_REQUIRED,
                                  &q8b, sizeof(q8b));
        ctx.ext.phys = (uint64_t)(uintptr_t)s_q8b_bad_ext;
        ctx.ext.size = ext_sz;
        ctx.flags |= BOOT_CONTEXT_HAS_EXT;
    }
    assert_eq(-ENODEV, aarch64_q8b_xhci_prepare(&ctx));

    /* 2. Resource arithmetic overflow -> rejected (-EINVAL) */
    prof.xhci_mmio_base = UINT64_MAX - 0x1000ULL;
    assert_eq(-EINVAL, q8b_xhci_prepare_profile(&ctx, &prof));
    prof = make_valid_profile();

    /* 3. 2 MiB envelope touching Boot Block (0x40000000) -> rejected (-EFAULT) */
    prof.xhci_mmio_base = UINT64_C(0x40100000);
    assert_eq(-EFAULT, q8b_xhci_prepare_profile(&ctx, &prof));
    prof = make_valid_profile();

    /* 4. 2 MiB envelope touching RAM -> rejected (-EFAULT) */
    descs[0] = (struct test_efi_desc){
        .type = AARCH64_UEFI_MEM_CONVENTIONAL,
        .phys_start = UINT64_C(0x0a500000),
        .num_pages = 1u,
        .attribute = AARCH64_UEFI_ATTR_WB,
    };
    init_boot_ctx_with_descs(&ctx, descs, 1u);
    assert_eq(-EFAULT, q8b_xhci_prepare_profile(&ctx, &prof));

    /* 5. Non-WB EFI_MEM_RESERVED in 2 MiB envelope -> rejected (-EFAULT) */
    descs[0] = (struct test_efi_desc){
        .type = AARCH64_UEFI_MEM_RESERVED,
        .phys_start = UINT64_C(0x0a500000),
        .num_pages = 1u,
        .attribute = 0u,
    };
    init_boot_ctx_with_descs(&ctx, descs, 1u);
    assert_eq(-EFAULT, q8b_xhci_prepare_profile(&ctx, &prof));

    /* 6. Firmware RuntimeServicesData in 2 MiB envelope -> rejected (-EFAULT) */
    descs[0] = (struct test_efi_desc){
        .type = AARCH64_UEFI_MEM_RUNTIME_SERVICES_DATA,
        .phys_start = UINT64_C(0x0a500000),
        .num_pages = 1u,
    };
    init_boot_ctx_with_descs(&ctx, descs, 1u);
    assert_eq(-EFAULT, q8b_xhci_prepare_profile(&ctx, &prof));

    /* 7. Unknown UEFI descriptor type in 2 MiB envelope -> rejected (-EFAULT) */
    descs[0] = (struct test_efi_desc){
        .type = 99u,
        .phys_start = UINT64_C(0x0a500000),
        .num_pages = 1u,
    };
    init_boot_ctx_with_descs(&ctx, descs, 1u);
    assert_eq(-EFAULT, q8b_xhci_prepare_profile(&ctx, &prof));

    /* 8. Existing Normal 2M mapping conflict -> rejected (-EFAULT) */
    descs[0] = (struct test_efi_desc){
        .type = AARCH64_UEFI_MEM_MMIO,
        .phys_start = UINT64_C(0x0a400000),
        .num_pages = 16u,
    };
    init_boot_ctx_with_descs(&ctx, descs, 1u);
    assert_eq(0, aarch64_pt_map_2m_block(s_mock_root,
                                         ARCH_PAGE_OFFSET + UINT64_C(0x0a400000),
                                         UINT64_C(0x0a400000),
                                         AARCH64_PT_KERNEL_RW));
    assert_true(q8b_xhci_prepare_profile(&ctx, &prof) != 0);

    /* 9. Clean MMIO map + existing Device 2M reuse -> succeeds (0) */
    setup_pt_and_mmap();
    init_boot_ctx_with_descs(&ctx, descs, 1u);
    assert_eq(0, aarch64_pt_map_2m_block(s_mock_root,
                                         ARCH_PAGE_OFFSET + UINT64_C(0x15000000),
                                         UINT64_C(0x15000000),
                                         AARCH64_PT_KERNEL_RW | AARCH64_PT_DEVICE));
    assert_eq(0, q8b_xhci_prepare_profile(&ctx, &prof));
    assert_eq(0, aarch64_pt_read_l2_desc(s_mock_root,
                                         ARCH_PAGE_OFFSET + UINT64_C(0x0a400000),
                                         &l2_desc));
    assert_true((l2_desc & 1u) != 0u);
}

struct fake_smmu_state {
    uint32_t scr0;
    uint32_t idr0;
    uint32_t idr1;
    uint32_t smr[8];
    uint32_t s2cr[8];
    uint32_t cb_sctlr[8];
    uint32_t trace_offsets[32];
    size_t trace_count;
    bool inject_read_fail;
    uint32_t max_readable_smrg;
};

static int fake_smmu_read32(void *ctx, uint32_t offset, uint32_t *out)
{
    struct fake_smmu_state *s = (struct fake_smmu_state *)ctx;
    if (s->trace_count < 32u)
        s->trace_offsets[s->trace_count++] = offset;
    if (s->inject_read_fail)
        return -EIO;
    if (offset == Q8B_SMMU_SCR0) {
        *out = s->scr0;
        return 0;
    }
    if (offset == Q8B_SMMU_IDR0) {
        *out = s->idr0;
        return 0;
    }
    if (offset == Q8B_SMMU_IDR1) {
        *out = s->idr1;
        return 0;
    }
    if (offset >= Q8B_SMMU_SMR_BASE && offset < Q8B_SMMU_SMR_BASE + 8u * 4u) {
        uint32_t idx = (offset - Q8B_SMMU_SMR_BASE) / 4u;
        if (idx >= s->max_readable_smrg)
            return -EFAULT;
        *out = s->smr[idx];
        return 0;
    }
    if (offset >= Q8B_SMMU_S2CR_BASE && offset < Q8B_SMMU_S2CR_BASE + 8u * 4u) {
        uint32_t idx = (offset - Q8B_SMMU_S2CR_BASE) / 4u;
        if (idx >= s->max_readable_smrg)
            return -EFAULT;
        *out = s->s2cr[idx];
        return 0;
    }
    /* CB base for idr1=0x60000008 (4K pages, 128 pages = 0x80000) */
    if (offset >= 0x80000u && offset < 0x80000u + 8u * 0x1000u &&
        ((offset - 0x80000u) & 0xfffu) == 0u) {
        uint32_t cb = (offset - 0x80000u) / 0x1000u;
        *out = s->cb_sctlr[cb];
        return 0;
    }
    return -EINVAL;
}

static void q8b_smmu_explicit_bypass_only(void)
{
    struct q8b_usb_profile prof = make_valid_profile();
    struct fake_smmu_state smmu;
    struct q8b_smmu_io io = { .ctx = &smmu, .read32 = fake_smmu_read32 };
    struct aarch64_xhci_dma_window win;

    /* 1. Valid explicit unique bypass: CLIENTPD=0, USFCFG=1, EXIDS=0, NUMSMRG=4 */
    memset(&smmu, 0, sizeof(smmu));
    smmu.scr0 = Q8B_SMMU_SCR0_USFCFG;
    smmu.idr0 = 4u;
    smmu.idr1 = 0x60000008u;
    smmu.max_readable_smrg = 4u;
    smmu.smr[0] = Q8B_SMMU_SMR_VALID | 0x0800u;
    smmu.s2cr[0] = (Q8B_SMMU_S2CR_TYPE_BYPASS << Q8B_SMMU_S2CR_TYPE_SHIFT);
    smmu.smr[1] = Q8B_SMMU_SMR_VALID | 0x0900u;
    smmu.s2cr[1] = (Q8B_SMMU_S2CR_TYPE_TRANS << Q8B_SMMU_S2CR_TYPE_SHIFT);
    assert_eq(0, q8b_xhci_validate_dma(&prof, &io, &win));
    assert_eq(UINT64_C(0x80000000), win.min_pa);
    assert_eq(UINT64_C(0x100000000), win.limit_pa);

    /* 1b. S2CR TYPE=TRANS with CB6_SCTLR.M=0 (identity pass-through) -> accepted */
    smmu.s2cr[0] = (Q8B_SMMU_S2CR_TYPE_TRANS << Q8B_SMMU_S2CR_TYPE_SHIFT) | 6u;
    smmu.cb_sctlr[6] = 0xe0u;
    assert_eq(0, q8b_xhci_validate_dma(&prof, &io, &win));
    smmu.s2cr[0] = (Q8B_SMMU_S2CR_TYPE_BYPASS << Q8B_SMMU_S2CR_TYPE_SHIFT);

    /* 2. Mask overlap (two SMRs match SID 0x800) -> rejected */
    smmu.smr[2] = Q8B_SMMU_SMR_VALID | (0x00ffu << 16) | 0x0800u;
    smmu.s2cr[2] = (Q8B_SMMU_S2CR_TYPE_BYPASS << Q8B_SMMU_S2CR_TYPE_SHIFT);
    assert_true(q8b_xhci_validate_dma(&prof, &io, &win) != 0);
    smmu.smr[2] = 0u;

    /* 3. NUMSMRG > smmu_max_readable_smrg -> rejected WITHOUT reading forbidden group */
    smmu.idr0 = 6u;
    smmu.trace_count = 0u;
    assert_true(q8b_xhci_validate_dma(&prof, &io, &win) != 0);
    for (size_t i = 0; i < smmu.trace_count; i++) {
        assert_true(smmu.trace_offsets[i] < Q8B_SMMU_SMR_BASE + 4u * 4u ||
                    smmu.trace_offsets[i] >= Q8B_SMMU_S2CR_BASE);
    }
    smmu.idr0 = 4u;

    /* 4. Extended SID mode (EXIDS=1) -> rejected */
    smmu.idr0 = 4u | Q8B_SMMU_IDR0_EXIDS;
    assert_true(q8b_xhci_validate_dma(&prof, &io, &win) != 0);
    smmu.idr0 = 4u;

    /* 5. Translation S2CR with CB.SCTLR.M=1 (active stage-1 translation) -> rejected */
    smmu.s2cr[0] = (Q8B_SMMU_S2CR_TYPE_TRANS << Q8B_SMMU_S2CR_TYPE_SHIFT) | 6u;
    smmu.cb_sctlr[6] = 0xe1u;
    assert_true(q8b_xhci_validate_dma(&prof, &io, &win) != 0);

    /* 6. Fault S2CR -> rejected */
    smmu.s2cr[0] = (Q8B_SMMU_S2CR_TYPE_FAULT << Q8B_SMMU_S2CR_TYPE_SHIFT);
    assert_true(q8b_xhci_validate_dma(&prof, &io, &win) != 0);
    smmu.s2cr[0] = (Q8B_SMMU_S2CR_TYPE_BYPASS << Q8B_SMMU_S2CR_TYPE_SHIFT);

    /* 7. Global bypass (CLIENTPD=1) -> rejected */
    smmu.scr0 = Q8B_SMMU_SCR0_CLIENTPD | Q8B_SMMU_SCR0_USFCFG;
    assert_true(q8b_xhci_validate_dma(&prof, &io, &win) != 0);

    /* 8. Unmatched bypass (USFCFG=0) -> rejected */
    smmu.scr0 = 0u;
    assert_true(q8b_xhci_validate_dma(&prof, &io, &win) != 0);
    smmu.scr0 = Q8B_SMMU_SCR0_USFCFG;

    /* 9. Read failure -> rejected */
    smmu.inject_read_fail = true;
    assert_true(q8b_xhci_validate_dma(&prof, &io, &win) != 0);
}

TEST_LIST_BEGIN
    TEST_ENTRY(q8b_resources_map_limits),
    TEST_ENTRY(q8b_smmu_explicit_bypass_only),
TEST_LIST_END

int main(void)
{
    TEST_SUITE("Q8B xHCI Resources & SMMU");
    RUN_ALL_TESTS();
    return __test_stats.failed ? 1 : 0;
}
