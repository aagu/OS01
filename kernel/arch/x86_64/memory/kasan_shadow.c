// kernel/arch/x86_64/memory/kasan_shadow.c — phase-2 KASan shadow install
//
// Called from x86_64_boot_memory() once the boot direct map is up.  The
// head.S static tables (phase 1) map PML4 slot 472 to a read-only 1 GiB
// zero-shadow window; this stage replaces it with real per-frame shadow
// covering exactly the RAM the direct map covers.
//
// Ordering contract: the fresh PUD chain is built OFF-LINE (phase-1 zero
// shadow stays live for instrumented code, including any interrupt handler,
// until the single atomic store into kernel_map), then tlb_shootdown.
// Poisoning only starts after this — see kernel/include/kasan/kasan.h.
//
// Compiled WITHOUT instrumentation (object-specific rule in kernel/Makefile).

#include <kasan/kasan.h>

#ifdef OS01_KASAN
// Only built under KERNEL_KASAN=1 (object-specific de-instrumented rule);
// outside it the file is an empty TU.

#include <arch/boot_memory.h>
#include <memory/memory.h>
#include <memory/pmm.h>          /* PAGE_2M_SIZE */
#include <memory/vmm.h>          /* tlb_shootdown */
#include <arch/x86_64/vmm.h>     /* kernel_map, vmm_get_next_level_checked */
#include <arch/x86_64/pte.h>
#include <arch/x86_64/spinlock.h>
#include <core/bootinfo.h>       /* bootctx graphics / early_mmio spans */
#include <percpu/percpu.h>       /* num_cpus */
#include <log/log.h>
#include <core/panic.h>
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>        /* calloc */
#include <string.h>

static int kasan_shadow_installed;
static spinlock_T kasan_shadow_lock = SPINLOCK_INIT;

#ifdef OS01_HOST_TEST
void kasan_shadow_mark_installed_for_test(void)
{
    kasan_shadow_installed = 1;
}
#endif

// A span of direct-map-band VAs whose shadow must exist.  Shadow VAs are
// computed per span as [(pa >> 3) + KASAN_SHADOW_BASE, +(span/8 rounded to
// 2 MiB)).
struct kasan_shadow_span {
    uint64_t pa_start;   // physical (for direct-map band)
    uint64_t pa_end;     // exclusive
};

// One PMD-level 2 MiB shadow mapping inside a PUD chain (helper shared by
// both the slot-472 band and the slot-500 framebuffer window).
static int kasan_map_shadow_va(uint64_t *pud, uint64_t shadow_va,
                               uint64_t frame_pa, unsigned long *frames)
{
    uint64_t pd_pa;
    int rc = vmm_get_next_level_checked(pud,
        (size_t)((shadow_va >> 30) & 511), PAGE_KERNEL_PUD, &pd_pa);
    if (rc != 0)
        return rc;
    uint64_t *pd = (uint64_t *)Phy_To_Virt(pd_pa);
    pd[(size_t)((shadow_va >> 21) & 511)] =
        x86_pte_2m_make(frame_pa, PAGE_KERNEL_PMD);
    (*frames)++;
    return 0;
}

// Map the shadow of one physical span [pa_start, pa_end) into `pud`.
static int kasan_map_span_shadow(uint64_t *pud, uint64_t pa_start,
                                 uint64_t pa_end, unsigned long *frames)
{
    uint64_t shadow_lo = ((pa_start >> 3) + KASAN_SHADOW_BASE) & PAGE_2M_MASK;
    uint64_t shadow_hi = (((pa_end >> 3) + KASAN_SHADOW_BASE) + PAGE_2M_SIZE - 1)
                         & PAGE_2M_MASK;
    for (uint64_t shadow_va = shadow_lo; shadow_va < shadow_hi;
         shadow_va += PAGE_2M_SIZE) {
        struct Page *pg = alloc_pages(ZONE_NORMAL, 1, 0);
        if (pg == NULL) {
            log_err("kasan: shadow frame allocation failed at shadow=%#lx\n",
                    (unsigned long)shadow_va);
            return -ENOMEM;
        }
        uint64_t frame_pa = pg->phy_address;
        memset((void *)Phy_To_Virt(frame_pa), 0, PAGE_2M_SIZE);
        int rc = kasan_map_shadow_va(pud, shadow_va, frame_pa, frames);
        if (rc != 0)
            return rc;
    }
    return 0;
}

void kasan_shadow_install(const struct boot_context *bootctx)
{
    if (kasan_shadow_installed) {
        log_warn("kasan: shadow already installed\n");
        return;
    }

    const struct MEMORY_RANGE *ranges = NULL;
    size_t count = 0;
    int rc = arch_boot_direct_map_ranges(&ranges, &count);
    if (rc != 0 || count == 0) {
        kpanic("kasan: direct map ranges unavailable (rc=%d); shadow cannot install\n",
               rc);
        return;
    }

    // Collect every physical span instrumented code can reach through the
    // direct-map band: RAM (the direct map itself), the fixed early
    // framebuffer window (VIRT_FRAMEBUFFER_EARLY - it is RAM-mapped
    // geometry), the handoff framebuffer range and the early-MMIO device
    // window when the loader provided them.
    struct kasan_shadow_span spans[8];
    size_t span_count = 0;
    for (size_t i = 0; i < count && span_count < 8; i++)
        spans[span_count++] = (struct kasan_shadow_span){
            .pa_start = ranges[i].phys_start,
            .pa_end = ranges[i].phys_end,
        };
    if (bootctx && (bootctx->flags & BOOT_CONTEXT_HAS_FRAMEBUFFER) != 0 &&
        bootctx->graphics.FrameBufferSize != 0 && span_count < 8) {
        uint64_t fb = bootctx->graphics.FrameBufferBase;
        spans[span_count++] = (struct kasan_shadow_span){
            .pa_start = fb & PAGE_2M_MASK,
            .pa_end = (fb + bootctx->graphics.FrameBufferSize +
                       PAGE_2M_SIZE - 1) & PAGE_2M_MASK,
        };
    }
    if (bootctx && (bootctx->flags & BOOT_CONTEXT_HAS_EARLY_MMIO) != 0 &&
        bootctx->early_mmio.device_blocks != 0 && span_count < 8) {
        uint64_t dev = bootctx->early_mmio.device_base;
        spans[span_count++] = (struct kasan_shadow_span){
            .pa_start = dev,
            .pa_end = dev + (uint64_t)bootctx->early_mmio.device_blocks *
                                 PAGE_2M_SIZE,
        };
    }
    // The early FB window is used before the handoff framebuffer is
    // remapped; always cover its fixed PA band.
    if (span_count < 8) {
        spans[span_count++] = (struct kasan_shadow_span){
            .pa_start = KASAN_FB_EARLY_PA,
            .pa_end = KASAN_FB_EARLY_PA + KASAN_FB_EARLY_BYTES,
        };
    }

    // Merge overlapping/adjacent spans (the QEMU framebuffer overlaps the
    // fixed early window) so one shadow VA is never mapped twice.
    for (size_t i = 0; i < span_count; i++) {
        for (size_t j = i + 1; j < span_count; j++) {
            if (spans[j].pa_start < spans[i].pa_end &&
                spans[i].pa_start < spans[j].pa_end) {
                if (spans[j].pa_start < spans[i].pa_start)
                    spans[i].pa_start = spans[j].pa_start;
                if (spans[j].pa_end > spans[i].pa_end)
                    spans[i].pa_end = spans[j].pa_end;
                spans[j] = spans[--span_count];
                j--;
            }
        }
    }

    // Instrumented code runs from the first C instruction and every check
    // reads the shadow window; the phase-1 static tables cover 1 GiB of
    // shadow VAs = 8 GiB of kernel VA space.  Spans past that bound would
    // fault on their first checked access — refuse fail-closed.
    for (size_t i = 0; i < span_count; i++) {
        if (spans[i].pa_end > (KASAN_PHASE1_SHADOW_BYTES << 3)) {
            kpanic("kasan: physical span above 8 GiB unsupported "
                   "(pa_end=%#lx)\n", (unsigned long)spans[i].pa_end);
            return;
        }
    }

    // Fresh PUD chain for the slot-472 shadow band, built off-line.
    void *pud_va = calloc(1, PAGE_4K_SIZE);
    if (pud_va == NULL) {
        kpanic("kasan: shadow PUD allocation failed\n");
        return;
    }
    uint64_t *pud = (uint64_t *)pud_va;
    uint64_t pud_pa = Virt_To_Phy((uint64_t)pud_va);

    unsigned long frames = 0;
    for (size_t i = 0; i < span_count; i++) {
        rc = kasan_map_span_shadow(pud, spans[i].pa_start, spans[i].pa_end,
                                   &frames);
        if (rc != 0) {
            kpanic("kasan: shadow mapping failed (rc=%d)\n", rc);
            return;
        }
    }

    // The remapped framebuffer lives at VIRT_FRAMEBUFFER_OFFSET (PML4 slot
    // 500) — a second shadow chain for its VA range, then both roots are
    // swapped in atomically.
    uint64_t fb_va_lo = ((KASAN_FB_OFFSET_VA >> 3) + KASAN_SHADOW_OFFSET)
                        & PAGE_2M_MASK;
    uint64_t fb_va_hi = fb_va_lo + (((KASAN_FB_OFFSET_BYTES >> 3) +
                                     PAGE_2M_SIZE - 1) & PAGE_2M_MASK);
    void *fbpud_va = calloc(1, PAGE_4K_SIZE);
    if (fbpud_va == NULL) {
        kpanic("kasan: fb shadow PUD allocation failed\n");
        return;
    }
    uint64_t fbpud_pa = Virt_To_Phy((uint64_t)fbpud_va);
    for (uint64_t shadow_va = fb_va_lo; shadow_va < fb_va_hi;
         shadow_va += PAGE_2M_SIZE) {
        struct Page *pg = alloc_pages(ZONE_NORMAL, 1, 0);
        if (pg == NULL) {
            kpanic("kasan: fb shadow frame allocation failed\n");
            return;
        }
        uint64_t frame_pa = pg->phy_address;
        memset((void *)Phy_To_Virt(frame_pa), 0, PAGE_2M_SIZE);
        if (kasan_map_shadow_va((uint64_t *)fbpud_va, shadow_va, frame_pa,
                                &frames) != 0) {
            kpanic("kasan: fb shadow PD allocation failed\n");
            return;
        }
    }

    // Atomic swap: phase-1 static windows (RO zero shadow) replaced by the
    // real writable shadow in two PML4 stores, then flush.  Poisoning arms
    // only after the flush so no write can land on the phase-1 RO frame.
    kernel_map[KASAN_SHADOW_PML4_INDEX] = pud_pa | PAGE_KERNEL_PGD;
    kernel_map[KASAN_FB_PML4_INDEX] = fbpud_pa | PAGE_KERNEL_PGD;
    tlb_shootdown();
    kasan_shadow_installed = 1;
    kasan_register_image_globals();
    kasan_poison_arm();

    log_info("kasan: real shadow installed (%lu 2MiB frames, %u spans)\n",
             frames, (unsigned)span_count);
}

// ── runtime mapping hook ─────────────────────────────────────
// Only the direct-map band (shadow slot 472) and the remapped-framebuffer
// band (shadow slot 476) carry installed shadow roots.  A runtime mapping
// elsewhere is skipped (its VAs are only touched by de-instrumented code).

// Ensure one 2 MiB shadow page exists in the chain rooted at `pud`.
static int kasan_ensure_shadow_page(uint64_t *pud, uint64_t shadow_va,
                                    unsigned long *frames)
{
    uint64_t pd_pa;
    int rc = vmm_get_next_level_checked(pud, (size_t)((shadow_va >> 30) & 511),
                                        PAGE_KERNEL_PUD, &pd_pa);
    if (rc != 0)
        return rc;
    uint64_t *pd = (uint64_t *)Phy_To_Virt(pd_pa);
    size_t pmd_idx = (size_t)((shadow_va >> 21) & 511);
    if (pd[pmd_idx] & PAGE_VALID)
        return 0; // already covered (RAM span or a previous mapping)
    struct Page *pg = alloc_pages(ZONE_NORMAL, 1, 0);
    if (pg == NULL)
        return -ENOMEM;
    uint64_t frame_pa = pg->phy_address;
    memset((void *)Phy_To_Virt(frame_pa), 0, PAGE_2M_SIZE);
    pd[pmd_idx] = x86_pte_2m_make(frame_pa, PAGE_KERNEL_PMD);
    (*frames)++;
    return 0;
}

int kasan_shadow_prepare(uintptr_t va, unsigned long size)
{
    if (size == 0 || va > UINTPTR_MAX - size)
        return -EINVAL;
    if (!kasan_shadow_installed)
        return 0;

    uintptr_t end_va = va + (uintptr_t)size;
    // User-half VAs have no KASan shadow (only de-instrumented uaccess
    // touches them).  Reject spans that cross the user/kernel boundary.
    if (va < KASAN_KERNEL_VA_BASE)
        return (end_va > KASAN_KERNEL_VA_BASE) ? -EINVAL : 0;

    // Validate every covered 2 MiB chunk against the installed shadow bands
    // before acquiring the lock or allocating any pages.
    uintptr_t start_2m = va & PAGE_2M_MASK;
    for (uintptr_t cur = start_2m; cur < end_va; ) {
        uint64_t shadow_va = (cur >> 3) + KASAN_SHADOW_OFFSET;
        size_t slot = (size_t)((shadow_va >> 39) & 511);
        if (slot != KASAN_SHADOW_PML4_INDEX && slot != KASAN_FB_PML4_INDEX)
            return -EINVAL;
        if (!(kernel_map[slot] & PAGE_VALID))
            return -EINVAL;
        if (cur > UINTPTR_MAX - PAGE_2M_SIZE)
            break;
        cur += PAGE_2M_SIZE;
    }

    int rc = 0;
    unsigned long frames = 0;
    uint64_t irq_flags = spin_lock_irqsave(&kasan_shadow_lock);
    for (uintptr_t cur = start_2m; cur < end_va; ) {
        uint64_t shadow_va = (cur >> 3) + KASAN_SHADOW_OFFSET;
        size_t slot = (size_t)((shadow_va >> 39) & 511);
        uint64_t *root = (uint64_t *)Phy_To_Virt(x86_pte_4k_pa(kernel_map[slot]));
        rc = kasan_ensure_shadow_page(root, shadow_va, &frames);
        if (rc != 0)
            break;
        if (cur > UINTPTR_MAX - PAGE_2M_SIZE)
            break;
        cur += PAGE_2M_SIZE;
    }
    spin_unlock_irqrestore(&kasan_shadow_lock, irq_flags);

    if (frames != 0 && num_cpus > 1)
        tlb_shootdown();
    return rc;
}

void kasan_shadow_release(uintptr_t va, unsigned long size)
{
    if (!kasan_shadow_installed || size == 0 || va < KASAN_KERNEL_VA_BASE ||
        va > UINTPTR_MAX - size)
        return;

    uint64_t shadow_cur = ((uint64_t)va >> 3) + KASAN_SHADOW_OFFSET;
    uint64_t shadow_end = (((uint64_t)va + (uint64_t)size) >> 3) + KASAN_SHADOW_OFFSET;
    if (shadow_end <= shadow_cur)
        return;

    uint64_t irq_flags = spin_lock_irqsave(&kasan_shadow_lock);
    while (shadow_cur < shadow_end) {
        size_t slot = (size_t)((shadow_cur >> 39) & 511);
        uint64_t next_2m = (shadow_cur & PAGE_2M_MASK) + PAGE_2M_SIZE;
        uint64_t chunk_end = (shadow_end < next_2m) ? shadow_end : next_2m;
        if ((slot == KASAN_SHADOW_PML4_INDEX || slot == KASAN_FB_PML4_INDEX) &&
            (kernel_map[slot] & PAGE_VALID)) {
            uint64_t *pud = (uint64_t *)Phy_To_Virt(x86_pte_4k_pa(kernel_map[slot]));
            size_t pud_idx = (size_t)((shadow_cur >> 30) & 511);
            if ((pud[pud_idx] & PAGE_VALID) && !(pud[pud_idx] & PAGE_HUGE)) {
                uint64_t *pd = (uint64_t *)Phy_To_Virt(x86_pte_4k_pa(pud[pud_idx]));
                size_t pmd_idx = (size_t)((shadow_cur >> 21) & 511);
                if ((pd[pmd_idx] & (PAGE_VALID | PAGE_HUGE)) ==
                    (PAGE_VALID | PAGE_HUGE)) {
                    uint64_t frame_pa = x86_pte_2m_pa(pd[pmd_idx]);
                    uint64_t off = shadow_cur & (PAGE_2M_SIZE - 1);
                    memset((uint8_t *)Phy_To_Virt(frame_pa) + off, 0,
                           (size_t)(chunk_end - shadow_cur));
                }
            }
        }
        shadow_cur = chunk_end;
    }
    spin_unlock_irqrestore(&kasan_shadow_lock, irq_flags);
}

int arch_kasan_shadow_mapped(uintptr_t va, unsigned long size)
{
    if (!kasan_shadow_installed || size == 0 || va < KASAN_KERNEL_VA_BASE ||
        va > UINTPTR_MAX - size)
        return 0;

    uint64_t shadow_cur = ((uint64_t)va >> 3) + KASAN_SHADOW_OFFSET;
    uint64_t shadow_end = (((uint64_t)va + (uint64_t)size) >> 3) + KASAN_SHADOW_OFFSET;
    if (shadow_end <= shadow_cur)
        return 0;

    while (shadow_cur < shadow_end) {
        size_t slot = (size_t)((shadow_cur >> 39) & 511);
        if ((slot != KASAN_SHADOW_PML4_INDEX && slot != KASAN_FB_PML4_INDEX) ||
            !(kernel_map[slot] & PAGE_VALID))
            return 0;
        uint64_t *pud = (uint64_t *)Phy_To_Virt(x86_pte_4k_pa(kernel_map[slot]));
        size_t pud_idx = (size_t)((shadow_cur >> 30) & 511);
        if (!(pud[pud_idx] & PAGE_VALID) || (pud[pud_idx] & PAGE_HUGE))
            return 0;
        uint64_t *pd = (uint64_t *)Phy_To_Virt(x86_pte_4k_pa(pud[pud_idx]));
        size_t pmd_idx = (size_t)((shadow_cur >> 21) & 511);
        if ((pd[pmd_idx] & (PAGE_VALID | PAGE_HUGE)) != (PAGE_VALID | PAGE_HUGE))
            return 0;
        uint64_t next_2m = (shadow_cur & PAGE_2M_MASK) + PAGE_2M_SIZE;
        shadow_cur = (shadow_end < next_2m) ? shadow_end : next_2m;
    }
    return 1;
}

// ── arch diagnostic callback ─────────────────────────────────
// Called from kasan_report_access (fatal path only): walk kernel_map to
// the shadow VA's PMD entry — which physical frame backs this shadow
// window — and print the neighbouring shadow bytes around the access.

void arch_kasan_dump_shadow(uintptr_t va)
{
    unsigned long shadow_va = (va >> 3) + KASAN_SHADOW_OFFSET;
    unsigned long pml4i = (shadow_va >> 39) & 511;
    unsigned long root = kernel_map ? kernel_map[pml4i] : 0;
    if (!(root & 1))
        return;
    unsigned long *pud =
        (unsigned long *)Phy_To_Virt(root & ~((1UL << 12) - 1));
    unsigned long pud_e = pud[(shadow_va >> 30) & 511];
    if (!(pud_e & 1))
        return;
    unsigned long *pd =
        (unsigned long *)Phy_To_Virt(pud_e & ~((1UL << 12) - 1));
    unsigned long pd_e = pd[(shadow_va >> 21) & 511];
    log_err("kasan: shadow_va=%#lx shadow frame pa=%#lx\n",
            shadow_va, pd_e & ~((1UL << 21) - 1));
    unsigned char *sb = (unsigned char *)
        (((va & ~7UL) >> 3) + KASAN_SHADOW_OFFSET);
    log_err("kasan: shadow bytes: %02x %02x %02x %02x %02x %02x %02x %02x\n",
            sb[-4], sb[-3], sb[-2], sb[-1],
            sb[0], sb[1], sb[2], sb[3]);
}

void arch_kasan_image_bounds(uintptr_t *lo, uintptr_t *hi)
{
    extern char _text;
    extern char _end;
    *lo = (uintptr_t)&_text;
    *hi = (uintptr_t)&_end;
}

#endif /* OS01_KASAN */
