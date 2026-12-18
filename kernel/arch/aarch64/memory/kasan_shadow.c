// kernel/arch/aarch64/memory/kasan_shadow.c — aarch64 phase-2 KASan shadow
//
// Replaces the head.S / boot_direct_map phase-1 read-only zero-shadow
// window (L0[440]) on the active TTBR1_EL1 runtime root with real per-frame
// writable shadow covering RAM, device windows (D0/D1), and the
// framebuffer / command-DB slots, then registers globals and arms poisoning.
//
// Compiled WITHOUT instrumentation (SAN_RUNTIME_LIST in sanitizer-exclude.mk).

#include <kasan/kasan.h>

#ifdef OS01_KASAN

#include <arch/kasan.h>
#include <arch/aarch64/boot_direct_map.h>
#include <arch/aarch64/device_window.h>
#include <arch/aarch64/page_table.h>
#include <arch/aarch64/spinlock.h>
#include <memory/memory.h>
#include <memory/pmm.h>
#include <memory/pmm_arch.h>
#include <core/bootinfo.h>
#include <core/panic.h>
#include <log/log.h>
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define A64_SHADOW_TABLE_FLAGS (AARCH64_PT_DESC_VALID | AARCH64_PT_DESC_TABLE)
#define A64_SHADOW_PA_MASK     UINT64_C(0x0000fffffffff000)
#define A64_SHADOW_BLOCK_PA    UINT64_C(0x0000ffffffe00000)

#define A64_SHADOW_L0_DIRECT   440U /* shadow(0xffff000000000000) = 0xffffdc0000000000 */
#define A64_SHADOW_L0_SELFTEST 472U /* shadow(0xffff800000000000) = 0xffffec0000000000 */
#define A64_SHADOW_L0_FB       476U /* shadow(0xffff900000000000) = 0xffffee0000000000 */

static int kasan_shadow_installed;
static spinlock_T kasan_shadow_lock = SPINLOCK_INIT;

static inline uint64_t *a64_ttbr1_root(void)
{
    uint64_t raw = aarch64_read_ttbr1();
    uint64_t pa = raw & A64_SHADOW_PA_MASK;
    return (uint64_t *)Phy_To_Virt(pa);
}

static inline void a64_tlb_sync(void)
{
    __asm__ __volatile__(
        "dsb ishst\n\ttlbi vmalle1is\n\tdsb ish\n\tisb"
        ::: "memory");
}

static int a64_slot_supported(size_t l0)
{
    return l0 == A64_SHADOW_L0_DIRECT ||
           l0 == A64_SHADOW_L0_SELFTEST ||
           l0 == A64_SHADOW_L0_FB;
}

static int a64_ensure_table(uint64_t *parent, size_t idx, uint64_t **out_tbl)
{
    uint64_t desc = parent[idx];
    if ((desc & AARCH64_PT_DESC_VALID) != 0) {
        if ((desc & AARCH64_PT_DESC_TABLE) == 0)
            return -EINVAL;
        *out_tbl = (uint64_t *)Phy_To_Virt(desc & A64_SHADOW_PA_MASK);
        return 0;
    }
    void *page = calloc(1, PAGE_4K_SIZE);
    if (page == NULL)
        return -ENOMEM;
    uint64_t pa = Virt_To_Phy((uint64_t)(uintptr_t)page);
    parent[idx] = (pa & A64_SHADOW_PA_MASK) | A64_SHADOW_TABLE_FLAGS;
    *out_tbl = (uint64_t *)page;
    return 0;
}

static int a64_ensure_shadow_block(uint64_t *l1, uint64_t shadow_va,
                                   unsigned long *frames)
{
    size_t l1_idx = (size_t)((shadow_va >> 30) & 511U);
    size_t l2_idx = (size_t)((shadow_va >> 21) & 511U);
    uint64_t *l2 = NULL;
    int rc = a64_ensure_table(l1, l1_idx, &l2);
    if (rc != 0)
        return rc;
    if ((l2[l2_idx] & AARCH64_PT_DESC_VALID) != 0)
        return 0;
    struct Page *pg = alloc_pages(ZONE_NORMAL, 1, 0);
    if (pg == NULL)
        return -ENOMEM;
    uint64_t frame_pa = pg->phy_address;
    memset((void *)Phy_To_Virt(frame_pa), 0, PAGE_2M_SIZE);
    l2[l2_idx] = aarch64_pt_encode_block_desc(frame_pa, AARCH64_PT_KERNEL_RW, 0);
    (*frames)++;
    return 0;
}

static int a64_map_va_span_shadow(uint64_t *l1, uintptr_t va_start,
                                  uintptr_t va_end, unsigned long *frames)
{
    uint64_t sh_lo = ((va_start >> 3) + KASAN_SHADOW_OFFSET) & PAGE_2M_MASK;
    uint64_t sh_hi = (((va_end >> 3) + KASAN_SHADOW_OFFSET) + PAGE_2M_SIZE - 1)
                     & PAGE_2M_MASK;
    for (uint64_t sv = sh_lo; sv < sh_hi; sv += PAGE_2M_SIZE) {
        int rc = a64_ensure_shadow_block(l1, sv, frames);
        if (rc != 0)
            return rc;
    }
    return 0;
}

void kasan_shadow_install(const struct boot_context *bootctx)
{
    (void)bootctx;
    if (kasan_shadow_installed) {
        log_warn("kasan: shadow already installed\n");
        return;
    }

    uint64_t *root = a64_ttbr1_root();
    uint64_t *direct_l1 = (uint64_t *)calloc(1, PAGE_4K_SIZE);
    uint64_t *fb_l1 = (uint64_t *)calloc(1, PAGE_4K_SIZE);
    if (direct_l1 == NULL || fb_l1 == NULL) {
        kpanic("kasan: shadow L1 allocation failed\n");
        return;
    }

    unsigned long frames = 0;
    {
        uintptr_t bs = (uintptr_t)ARCH_PAGE_OFFSET + (uintptr_t)AARCH64_BOOT_BLOCK_BASE;
        uintptr_t be = (uintptr_t)ARCH_PAGE_OFFSET + (uintptr_t)AARCH64_BOOT_BLOCK_END;
        if (a64_map_va_span_shadow(direct_l1, bs, be, &frames) != 0) {
            kpanic("kasan: boot block shadow mapping failed\n");
            return;
        }
    }

    static struct MEMORY_RANGE ram[MEMORY_RANGE_MAX];
    size_t ram_count = pmm_arch_normalize(NULL, ram);
    for (size_t i = 0; i < ram_count; i++) {
        if (ram[i].type != MEMORY_TYPE_RAM)
            continue;
        uintptr_t vs = (uintptr_t)ARCH_PAGE_OFFSET + ram[i].phys_start;
        uintptr_t ve = (uintptr_t)ARCH_PAGE_OFFSET + ram[i].phys_end;
        if (a64_map_va_span_shadow(direct_l1, vs, ve, &frames) != 0) {
            kpanic("kasan: RAM shadow mapping failed\n");
            return;
        }
    }

    struct aarch64_device_windows devs;
    aarch64_device_windows_get(&devs);
    for (uint32_t i = 0; i < devs.count && i < AARCH64_DEVICE_WINDOWS; i++) {
        uintptr_t vs = (uintptr_t)ARCH_PAGE_OFFSET + devs.window[i].base_pa;
        uintptr_t ve = (uintptr_t)ARCH_PAGE_OFFSET + devs.window[i].end_pa;
        if (a64_map_va_span_shadow(direct_l1, vs, ve, &frames) != 0) {
            kpanic("kasan: device window shadow mapping failed\n");
            return;
        }
    }

    if (a64_map_va_span_shadow(fb_l1, (uintptr_t)AARCH64_FB_VIRT_BASE,
                               (uintptr_t)AARCH64_FB_VIRT_BASE + 0x01000000ULL,
                               &frames) != 0) {
        kpanic("kasan: FB shadow mapping failed\n");
        return;
    }

    uint64_t direct_l1_pa = Virt_To_Phy((uint64_t)(uintptr_t)direct_l1);
    uint64_t fb_l1_pa = Virt_To_Phy((uint64_t)(uintptr_t)fb_l1);
    root[A64_SHADOW_L0_DIRECT] = (direct_l1_pa & A64_SHADOW_PA_MASK) | A64_SHADOW_TABLE_FLAGS;
    root[A64_SHADOW_L0_FB]     = (fb_l1_pa & A64_SHADOW_PA_MASK) | A64_SHADOW_TABLE_FLAGS;
    a64_tlb_sync();

    kasan_shadow_installed = 1;
    kasan_register_image_globals();
    kasan_poison_arm();

    log_info("kasan: aarch64 real shadow installed (%lu 2MiB frames)\n", frames);
}

int kasan_shadow_prepare(uintptr_t va, unsigned long size)
{
    if (size == 0 || va > UINTPTR_MAX - size)
        return -EINVAL;
    if (!kasan_shadow_installed)
        return 0;

    uintptr_t end_va = va + (uintptr_t)size;
    if (va < KASAN_KERNEL_VA_BASE)
        return (end_va > KASAN_KERNEL_VA_BASE) ? -EINVAL : 0;

    uintptr_t start_2m = va & PAGE_2M_MASK;
    for (uintptr_t cur = start_2m; cur < end_va; ) {
        uint64_t sv = (cur >> 3) + KASAN_SHADOW_OFFSET;
        size_t l0 = (size_t)((sv >> 39) & 511U);
        if (!a64_slot_supported(l0))
            return -EINVAL;
        if (cur > UINTPTR_MAX - PAGE_2M_SIZE)
            break;
        cur += PAGE_2M_SIZE;
    }

    int rc = 0;
    unsigned long frames = 0;
    uint64_t irq_flags = spin_lock_irqsave(&kasan_shadow_lock);
    uint64_t *root = a64_ttbr1_root();
    for (uintptr_t cur = start_2m; cur < end_va; ) {
        uint64_t sv = (cur >> 3) + KASAN_SHADOW_OFFSET;
        size_t l0 = (size_t)((sv >> 39) & 511U);
        uint64_t *l1 = NULL;
        rc = a64_ensure_table(root, l0, &l1);
        if (rc != 0)
            break;
        rc = a64_ensure_shadow_block(l1, sv, &frames);
        if (rc != 0)
            break;
        if (cur > UINTPTR_MAX - PAGE_2M_SIZE)
            break;
        cur += PAGE_2M_SIZE;
    }
    spin_unlock_irqrestore(&kasan_shadow_lock, irq_flags);

    if (frames != 0)
        a64_tlb_sync();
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
    uint64_t *root = a64_ttbr1_root();
    while (shadow_cur < shadow_end) {
        size_t l0 = (size_t)((shadow_cur >> 39) & 511U);
        uint64_t next_2m = (shadow_cur & PAGE_2M_MASK) + PAGE_2M_SIZE;
        uint64_t chunk_end = (shadow_end < next_2m) ? shadow_end : next_2m;
        if (a64_slot_supported(l0) &&
            (root[l0] & A64_SHADOW_TABLE_FLAGS) == A64_SHADOW_TABLE_FLAGS) {
            uint64_t *l1 = (uint64_t *)Phy_To_Virt(root[l0] & A64_SHADOW_PA_MASK);
            size_t l1_idx = (size_t)((shadow_cur >> 30) & 511U);
            if ((l1[l1_idx] & A64_SHADOW_TABLE_FLAGS) == A64_SHADOW_TABLE_FLAGS) {
                uint64_t *l2 = (uint64_t *)Phy_To_Virt(l1[l1_idx] & A64_SHADOW_PA_MASK);
                size_t l2_idx = (size_t)((shadow_cur >> 21) & 511U);
                if ((l2[l2_idx] & AARCH64_PT_DESC_VALID) != 0 &&
                    (l2[l2_idx] & AARCH64_PT_DESC_TABLE) == 0) {
                    uint64_t frame_pa = l2[l2_idx] & A64_SHADOW_BLOCK_PA;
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

    uint64_t *root = a64_ttbr1_root();
    while (shadow_cur < shadow_end) {
        size_t l0 = (size_t)((shadow_cur >> 39) & 511U);
        if (!a64_slot_supported(l0) ||
            (root[l0] & A64_SHADOW_TABLE_FLAGS) != A64_SHADOW_TABLE_FLAGS)
            return 0;
        uint64_t *l1 = (uint64_t *)Phy_To_Virt(root[l0] & A64_SHADOW_PA_MASK);
        size_t l1_idx = (size_t)((shadow_cur >> 30) & 511U);
        if ((l1[l1_idx] & A64_SHADOW_TABLE_FLAGS) != A64_SHADOW_TABLE_FLAGS)
            return 0;
        uint64_t *l2 = (uint64_t *)Phy_To_Virt(l1[l1_idx] & A64_SHADOW_PA_MASK);
        size_t l2_idx = (size_t)((shadow_cur >> 21) & 511U);
        if ((l2[l2_idx] & AARCH64_PT_DESC_VALID) == 0 ||
            (l2[l2_idx] & AARCH64_PT_DESC_TABLE) != 0)
            return 0;
        uint64_t next_2m = (shadow_cur & PAGE_2M_MASK) + PAGE_2M_SIZE;
        shadow_cur = (shadow_end < next_2m) ? shadow_end : next_2m;
    }
    return 1;
}

void arch_kasan_dump_shadow(uintptr_t va)
{
    uint64_t shadow_va = (va >> 3) + KASAN_SHADOW_OFFSET;
    size_t l0 = (size_t)((shadow_va >> 39) & 511U);
    size_t l1_idx = (size_t)((shadow_va >> 30) & 511U);
    size_t l2_idx = (size_t)((shadow_va >> 21) & 511U);
    uint64_t *root = a64_ttbr1_root();
    uint64_t l0_e = root[l0];
    uint64_t l1_e = 0, l2_e = 0;
    if ((l0_e & A64_SHADOW_TABLE_FLAGS) == A64_SHADOW_TABLE_FLAGS) {
        uint64_t *l1 = (uint64_t *)Phy_To_Virt(l0_e & A64_SHADOW_PA_MASK);
        l1_e = l1[l1_idx];
        if ((l1_e & A64_SHADOW_TABLE_FLAGS) == A64_SHADOW_TABLE_FLAGS) {
            uint64_t *l2 = (uint64_t *)Phy_To_Virt(l1_e & A64_SHADOW_PA_MASK);
            l2_e = l2[l2_idx];
        }
    }
    log_err("kasan: shadow_va=%#lx (L0[%u]=%#lx L1[%u]=%#lx L2[%u]=%#lx)\n",
            (unsigned long)shadow_va,
            (unsigned)l0, (unsigned long)l0_e,
            (unsigned)l1_idx, (unsigned long)l1_e,
            (unsigned)l2_idx, (unsigned long)l2_e);
}

void arch_kasan_image_bounds(uintptr_t *lo, uintptr_t *hi)
{
    extern char _text_start[];
    extern char _kernel_end[];
    *lo = (uintptr_t)_text_start;
    *hi = (uintptr_t)_kernel_end;
}

#endif /* OS01_KASAN */
