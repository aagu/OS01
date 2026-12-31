#include <errno.h>
#include <arch/boot_memory.h>
#include <arch/aarch64/boot_direct_map.h>
#include <arch/aarch64/boot_layout.h>
#include <arch/aarch64/early_arena.h>
#include <arch/aarch64/device_window.h>
#include <arch/aarch64/page_table_selftest.h>
#include <arch/aarch64/page_table.h>
#include <arch/spinlock.h>
#include <arch/cpu.h>
#include <memory/memory.h>
#include <memory/pmm.h>
#include <memory/pmm_arch.h>
#include <log/log.h>
#include <selftest/ktest.h>

#define PA_MASK UINT64_C(0x000000fffffff000)
#define NX_FLAGS UINT64_C(0x60000000000705)
#define SENTINEL UINT64_C(0x4d3150524f424531)
static struct Page *probe_frame;
static spinlock_T marker_lock;
static bool probe_finished;
static volatile uint64_t *scalar(uint64_t address)
{
    return (volatile uint64_t *)Phy_To_Virt(address);
}

#if OS01_SELFTEST

/* ── M1 prune probe candidate (Task 4) ─────────────────────────
 * The probe PA proves the old M0-only block is unmapped after the
 * TTBR1 switch. PA 0 is a legal candidate, so validity travels in an
 * independent flag, never in the PA value itself. */
static struct {
    bool have;
    uint64_t pa;
} prune_candidate;

static bool prune_pa_reserved(uint64_t pa, const struct MEMORY_RANGE *ram,
                              size_t count)
{
    struct aarch64_device_windows dev;
    size_t i, k;

    if (pa < (uint64_t)AARCH64_BOOT_BLOCK_END &&
        pa + PAGE_2M_SIZE > (uint64_t)AARCH64_BOOT_BLOCK_BASE)
        return true;    /* inside the boot block B */
    aarch64_device_windows_get(&dev);
    for (k = 0; k < dev.count && k < AARCH64_DEVICE_WINDOWS; k++) {
        if (pa < dev.window[k].end_pa &&
            pa + PAGE_2M_SIZE > dev.window[k].base_pa)
            return true;    /* inside a device window D */
    }
    for (i = 0; i < count; i++) {
        if (pa < ram[i].phys_end && pa + PAGE_2M_SIZE > ram[i].phys_start)
            return true;    /* overlaps a range about to be installed */
    }
    return false;
}

static void prune_candidate_select(const struct MEMORY_RANGE *ram, size_t count)
{
    uint64_t pa;

    prune_candidate.have = false;
    prune_candidate.pa = 0;

    if (!prune_pa_reserved(UINT64_C(0x00200000), ram, count) &&
        (aarch64_at_translation(ARCH_PAGE_OFFSET + UINT64_C(0x00200000)) & 1) == 0) {
        prune_candidate.have = true;
        prune_candidate.pa = UINT64_C(0x00200000);
        return;
    }
    /* Otherwise the first M0-mapped 2 MiB block by PA that belongs to neither
     * B, D nor R (with LMAP-M4 M0 whitelist, e.g. a UEFI handoff block). */
    for (pa = PAGE_2M_SIZE; pa < (uint64_t)AARCH64_BOOT_MAP_END; pa += PAGE_2M_SIZE) {
        if (!prune_pa_reserved(pa, ram, count) &&
            (aarch64_at_translation(ARCH_PAGE_OFFSET + pa) & 1) == 0) {
            prune_candidate.have = true;
            prune_candidate.pa = pa;
            return;
        }
    }
}

void aarch64_page_table_prune_warm(const struct MEMORY_RANGE *ram, size_t count)
{
    prune_candidate_select(ram, count);
    if (!prune_candidate.have) {
        log_info("M1 PRUNE SKIP reason=no-candidate\n");
        return;
    }
    /* Pre-switch: the boot root must still translate the candidate. */
    if (aarch64_at_translation(ARCH_PAGE_OFFSET + prune_candidate.pa) & 1) {
        log_err("M1 FATAL reason=prune-precondition\n");
        for (;;)
            arch_cpu_halt();
    }
}
static int frame_rw(struct Page *p)
{
    uint64_t pa = p->phy_address;
    for (unsigned end = 0; end < 2; end++) {
        volatile uint64_t *v =
            (volatile uint64_t *)Phy_To_Virt(pa + (end ? PAGE_2M_SIZE - PAGE_4K_SIZE : 0));
        for (size_t i = 0; i < 512; i++)
            v[i] = SENTINEL ^ pa ^ i ^ end;
        for (size_t i = 0; i < 512; i++)
            if (v[i] != (SENTINEL ^ pa ^ i ^ end))
                return -EIO;
    }
    return 0;
}
static bool frame_mapped(uint64_t root_pa, uint64_t pa)
{
    uint64_t *t = (uint64_t *)Phy_To_Virt(root_pa);
    uint64_t va = ARCH_PAGE_OFFSET + pa;
    for (unsigned shift = 39; shift >= 30; shift -= 9) {
        uint64_t d = t[(va >> shift) & 511];
        if ((d & 3) != 3)
            return false;
        t = (uint64_t *)Phy_To_Virt(d & PA_MASK);
    }
    return t[(va >> 21) & 511] == (pa | NX_FLAGS);
}
static int smoke(uint64_t root_pa)
{
    uint64_t *root = (uint64_t *)Phy_To_Virt(root_pa);
    if (root[256])
        return -EIO;
    uint64_t data = alloc_4k_page();
    int rc = data ? 0 : -ENOMEM;
    if (!data) {
        log_err("M1 allocator normal=%u zones=%lu bits=%lx\n", ZONE_NORMAL_INDEX,
                (unsigned long)PMMngr.zones_size, (unsigned long)PMMngr.bits_map[0]);
        for (size_t i = 0; i < PMMngr.zones_size; i++)
            log_err("M1 allocator zone=%lu free=%lu using=%lu\n", (unsigned long)i,
                    (unsigned long)PMMngr.zones_struct[i].page_free_count,
                    (unsigned long)PMMngr.zones_struct[i].page_using_count);
    }
    if (data) {
        rc = aarch64_pt_map_4k(root, AARCH64_PT_SELFTEST_VA, data, AARCH64_PT_KERNEL_RW);
        if (!rc) {
            volatile uint64_t *alias = (volatile uint64_t *)(uintptr_t)AARCH64_PT_SELFTEST_VA;
            volatile uint64_t *direct = (volatile uint64_t *)Phy_To_Virt(data);
            *alias = SENTINEL;
            if (*direct != SENTINEL || *alias != SENTINEL)
                rc = -EIO;
            if (!rc && aarch64_pt_map_4k(root, AARCH64_PT_SELFTEST_VA, data,
                                         AARCH64_PT_KERNEL_RW) != AARCH64_PT_EEXIST)
                rc = -EIO;
            uint64_t qpa = 0;
            uint32_t perm = 0;
            if (!rc && (aarch64_pt_query_4k(root, AARCH64_PT_SELFTEST_VA, &qpa, &perm) ||
                        qpa != data || perm != AARCH64_PT_KERNEL_RW))
                rc = -EIO;
            if (!rc && aarch64_pt_unmap_4k(root, AARCH64_PT_SELFTEST_VA, &qpa, &perm))
                rc = -EIO;
        }
    }
    /* Even partial map allocation owns a partial chain under slot256. */
    int cleanup = aarch64_page_table_smoke_cleanup(root, data);
    if (cleanup) {
        log_err("M1 smoke cleanup error=%lu\n", (unsigned long)(-cleanup));
        return cleanup;
    }
    if (root[256])
        return -EIO;
    if (rc) {
        log_err("M1 smoke error=%lu\n", (unsigned long)(-rc));
        return rc;
    }
    log_info("UEFI-A64: pt map smoke OK\n");
    log_info("M1 CLEANUP PASS slot=256\n");
    return 0;
}
int aarch64_page_table_selftest(uint64_t root_pa)
{
    /* Post-switch prune: the SAME candidate selected by the pre-switch
     * warm-up must now fault (the M1 tree maps only B ∪ D ∪ R). */
    if (prune_candidate.have) {
        if (!(aarch64_at_translation(ARCH_PAGE_OFFSET + prune_candidate.pa) & 1))
            return -EIO;
        log_info("M1 PRUNE PASS pa=%lx before=valid after=fault\n",
                 (unsigned long)prune_candidate.pa);
    }
    if (aarch64_at_translation(ARCH_PAGE_OFFSET + UINT64_C(0x08000000)) & 1)
        return -EIO;
    int rc = smoke(root_pa);
    if (rc)
        return rc;
    uint64_t total = 0;
    for (size_t i = 0; i < PMMngr.zones_size; i++) {
        const struct Zone *z = &PMMngr.zones_struct[i];
        for (uint64_t pa = z->zone_start_address; pa < z->zone_end_address; pa += PAGE_2M_SIZE) {
            if (!frame_mapped(root_pa, pa))
                return -EIO;
            total++;
        }
        struct Page *first =
            pmm_claim_free_frame(z->zone_start_address, z->zone_end_address, false);
        if (!first)
            return -ENOMEM;
        rc = frame_rw(first);
        uint64_t first_pa = first->phy_address;
        /* Keep first claimed while selecting last; single-free frame is tested once. */
        struct Page *last = pmm_claim_free_frame(z->zone_start_address, z->zone_end_address, true);
        uint64_t last_pa = last ? last->phy_address : first_pa;
        if (!rc && last)
            rc = frame_rw(last);
        free_pages(first, 1);
        if (last)
            free_pages(last, 1);
        if (rc)
            return rc;
        log_info("M1 EDGE PASS zone=%lu first=%lx last=%lx\n", (unsigned long)i,
                 (unsigned long)first_pa, (unsigned long)last_pa);
    }
    log_info("M1 WALK PASS frames=%lu\n", (unsigned long)total);
    if (KTEST_FAILPOINT("aarch64.m1.sparse")) {
        uint64_t *t = (uint64_t *)Phy_To_Virt(root_pa);
        t = (uint64_t *)Phy_To_Virt(t[0] & PA_MASK);
        t = (uint64_t *)Phy_To_Virt(t[1] & PA_MASK);
        if (t[(UINT64_C(0x50000000) >> 21) & 511])
            return -EIO;
        struct Page *left = pmm_claim_free_frame(0x4fe00000, 0x50000000, false);
        struct Page *right = pmm_claim_free_frame(0x50200000, 0x50400000, false);
        if (!left || !right) {
            if (left)
                free_pages(left, 1);
            if (right)
                free_pages(right, 1);
            return -ENOMEM;
        }
        rc = frame_rw(left);
        if (!rc)
            rc = frame_rw(right);
        free_pages(left, 1);
        free_pages(right, 1);
        if (rc)
            return rc;
        log_info("M1 SPARSE PASS left=0x4fe00000 right=0x50200000 hole=absent\n");
    }
    log_info("M1 SELFTEST PASS\n");
    return 0;
}
#else
void aarch64_page_table_prune_warm(const struct MEMORY_RANGE *ram, size_t count)
{
    (void)ram;
    (void)count;
}
int aarch64_page_table_selftest(uint64_t root_pa)
{
    (void)root_pa;
    return 0;
}
#endif

int aarch64_page_table_probe_prepare(void)
{
    spin_init(&marker_lock);
#if OS01_SELFTEST
    bool outside = false;
    for (size_t i = 0; i < PMMngr.zones_size; i++)
        if (PMMngr.zones_struct[i].zone_end_address > 0x80000000)
            outside = true;
    probe_frame = pmm_claim_free_frame(outside ? 0x80000000 : 0, UINT64_C(1) << 40, false);
    if (!probe_frame)
        return -ENOMEM;
    uint64_t pa = probe_frame->phy_address;
    *scalar(aarch64_probe_pa_address()) = pa;
    *scalar(aarch64_probe_expected_address()) = SENTINEL;
    volatile uint64_t *v = (volatile uint64_t *)Phy_To_Virt(pa);
    for (size_t i = 0; i < 512; i++)
        v[i] = SENTINEL;
    for (size_t i = 0; i < 512; i++)
        if (v[i] != SENTINEL)
            return -EIO;
    log_info("M1 PROBE PASS pa=%lx\n", (unsigned long)pa);
#endif
    /* The aarch64.m1.ap_bad_root fault injection lives in the SMP publish
     * stage (arch/aarch64/smp/smp.c) now: the BSP's publish refuses a
     * zero runtime root (Fail-Closed), so the root can only be broken
     * AFTER the AP boot metadata is published. */
    return 0;
}
int aarch64_page_table_ap_verify(unsigned int cpu)
{
    uint64_t root = *scalar(aarch64_runtime_root_address());
    bool ok = root && aarch64_read_ttbr1() == root;
#if OS01_SELFTEST
    uint64_t pa = *scalar(aarch64_probe_pa_address());
    uint64_t expected = *scalar(aarch64_probe_expected_address());
    ok = ok && pa && *(volatile uint64_t *)Phy_To_Virt(pa) == expected;
#endif
    uint64_t flags = spin_lock_irqsave(&marker_lock);
    if (ok) {
#if OS01_SELFTEST
        log_info("M1 AP PASS cpu=%u root=%lx probe=%lx\n", cpu, (unsigned long)root,
                 (unsigned long)pa);
#else
        log_info("M1 AP PASS cpu=%u root=%lx probe=none\n", cpu, (unsigned long)root);
#endif
    } else
        log_err("M1 AP FAIL cpu=%u\n", cpu);
    spin_unlock_irqrestore(&marker_lock, flags);
    return ok ? 0 : -EIO;
}
void aarch64_page_table_probe_finish(bool all_requested_acked)
{
    if (!probe_finished && all_requested_acked) {
        probe_finished = true;
        if (probe_frame) {
            free_pages(probe_frame, 1);
            probe_frame = NULL;
        }
    }
}
void aarch64_publish_cache_ranges(void (*clean)(uint64_t, uint64_t, uint64_t), uint64_t line_size)
{
    const struct aarch64_runtime_tree *tree = aarch64_runtime_tree_get();
    if (!tree) {
        log_err("M1 FATAL reason=publish-before-ready\n");
        for (;;)
            arch_cpu_halt();
    }
    clean((uint64_t)(uintptr_t)Phy_To_Virt(tree->table_base_pa),
          (uint64_t)(uintptr_t)Phy_To_Virt(tree->table_used_end_pa), line_size);
    uint64_t addr = aarch64_runtime_root_address();
    clean(addr, addr + 8, line_size);
#if OS01_SELFTEST
    addr = aarch64_probe_pa_address();
    clean(addr, addr + 8, line_size);
    addr = aarch64_probe_expected_address();
    clean(addr, addr + 8, line_size);
    if (probe_frame) {
        addr = (uint64_t)(uintptr_t)Phy_To_Virt(probe_frame->phy_address);
        clean(addr, addr + 4096, line_size);
    }
#endif
}
