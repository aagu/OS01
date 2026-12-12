// kernel/arch/aarch64/runtime/printk_fb.c — aarch64 frame-buffer MMIO
// mapping and Ping-Pong 4 KiB dynamic remapping.
//
// Per-arch TU supplying frame_buffer_init/early_init and the
// aarch64_fb_remap_{prepare,commit,abort} helpers for dynamic display
// backends (e.g. Raspberry Pi 5 VideoCore Mailbox).
//
// All mappings use uniform 4 KiB Device-nGnRnE leaves inside two 64 MiB
// Ping-Pong VA slots starting at AARCH64_FB_VIRT_BASE. Avoiding 2 MiB
// blocks ensures that repeated unmap/remap cycles never hit AARCH64_PT_EEXIST
// from retained L3 page-table descriptors.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <errno.h>

#include <core/printk.h>                    /* Pos, frame_buffer_init decl */
#include <driver/fb_cache.h>                /* fb_cache_policy_{get,set}   */
#include <memory/pmm.h>                     /* PAGE_4K_SIZE                */
#include <arch/aarch64/fb_remap.h>          /* AARCH64_FB_SLOT_SIZE        */
#include <arch/aarch64/page_table.h>        /* aarch64_pt_map_4k_ext,
                                               aarch64_pt_unmap_4k,
                                               AARCH64_PT_KERNEL_RW,
                                               AARCH64_PT_DEVICE,
                                               AARCH64_PT_PA_LIMIT,
                                               AARCH64_FB_VIRT_BASE,
                                               AARCH64_TTBR_BASE_MASK      */
#include <arch/aarch64/boot_direct_map.h>   /* aarch64_read_ttbr1          */
#include <arch/aarch64/boot_log.h>          /* kputs                       */
#include <arch/mmu.h>                       /* ARCH_PAGE_OFFSET            */

struct aarch64_fb_slot {
    uint64_t va;
    uint64_t pa;
    uint64_t aligned_len;
    bool mapped;
};

static struct aarch64_fb_slot s_slots[2] = {
    { .va = AARCH64_FB_VIRT_BASE,                        .pa = 0, .aligned_len = 0, .mapped = false },
    { .va = AARCH64_FB_VIRT_BASE + AARCH64_FB_SLOT_SIZE, .pa = 0, .aligned_len = 0, .mapped = false },
};
static int s_active_slot = 0;

static uint64_t *fb_ttbr1_root(void)
{
    uint64_t ttbr_raw = aarch64_read_ttbr1();
    uint64_t root_pa  = ttbr_raw & AARCH64_TTBR_BASE_MASK;
    return (uint64_t *)(uintptr_t)(root_pa + ARCH_PAGE_OFFSET);
}

static void fb_unmap_range_4k(uint64_t *root, uint64_t va, uint64_t aligned_len)
{
    for (uint64_t off = 0; off < aligned_len; off += PAGE_4K_SIZE) {
        (void)aarch64_pt_unmap_4k(root, va + off, NULL, NULL);
    }
}

static uint32_t fb_perm_for_policy(fb_cache_policy_t policy)
{
    switch (policy) {
    case FB_CACHE_POLICY_WRITECOMBINE:
        return AARCH64_PT_KERNEL_RW | AARCH64_PT_NORMAL_NC;
    case FB_CACHE_POLICY_WRITEBACK:
        return AARCH64_PT_KERNEL_RW;
    default:
        return AARCH64_PT_KERNEL_RW | AARCH64_PT_DEVICE;
    }
}

static int fb_map_range_4k(uint64_t *root, uint64_t va, uint64_t pa,
                           uint64_t aligned_len)
{
    /* Note: AArch64 /dev/fb user mmap is not yet wired (arch_vmm_map_user_io_4k
     * currently restricts PAs to [0x08000000, 0x0a200000) VM_NOCACHE). When
     * AArch64 /dev/fb mmap is enabled, it must also map via AARCH64_PT_NORMAL_NC
     * when fb_cache_policy_get() == FB_CACHE_POLICY_WRITECOMBINE. */
    uint32_t perm = fb_perm_for_policy(fb_cache_policy_get());
    uint64_t off = 0;

    while (off < aligned_len) {
        int rc = aarch64_pt_map_4k_ext(root, va + off, pa + off, perm, 0);
        if (rc != AARCH64_PT_OK) {
            fb_unmap_range_4k(root, va, off);
            return rc;
        }
        off += PAGE_4K_SIZE;
    }

    return AARCH64_PT_OK;
}

static int fb_align_and_check(uint64_t pa, uint64_t len, uint64_t *aligned_out)
{
    if (pa == 0 || len == 0)
        return -EINVAL;
    if ((pa & (PAGE_4K_SIZE - 1)) != 0)
        return -EINVAL;
    if (len > AARCH64_FB_SLOT_SIZE)
        return -ENOMEM;

    uint64_t aligned = (len + PAGE_4K_SIZE - 1) & ~(PAGE_4K_SIZE - 1);
    if (aligned == 0 || aligned > AARCH64_FB_SLOT_SIZE)
        return -ENOMEM;
    if (pa > AARCH64_PT_PA_LIMIT || aligned > AARCH64_PT_PA_LIMIT - pa)
        return -EINVAL;

    *aligned_out = aligned;
    return 0;
}

/* aarch64 has no early-init variant. The x86_64 path calls this between
 * booting and booting_vmm; the aarch64 path keeps PL011 as the boot
 * console, so this body is intentionally empty. */
void frame_buffer_early_init(void)
{
    /* no-op: see file-level comment */
}

/* Map the initial GOP framebuffer into Ping-Pong Slot 0 using uniform 4 KiB
 * Device-nGnRnE leaves. Updates Pos.FB_length to the 4 KiB-aligned mapped
 * byte length so fb_publish_initial_mapping() records the exact mapped size.
 *
 * Called from aarch64_boot_fb_init AFTER arch_vmm_init, so TTBR1_EL1
 * holds the M1 runtime root and PMM is ready. */
void frame_buffer_init(void)
{
    uint64_t pa = (uint64_t)Pos.Phy_addr;
    uint64_t len = Pos.FB_length;
    uint64_t aligned_len = 0;

    if (pa == 0 || len == 0) {
        kputs("[fb] no-op: Pos.Phy_addr or Pos.FB_length is zero\n");
        Pos.FB_addr = NULL;
        return;
    }

    if (fb_align_and_check(pa, len, &aligned_len) != 0) {
        kputs("[fb] invalid initial framebuffer PA/size; color_printk disabled\n");
        Pos.FB_addr = NULL;
        return;
    }

    fb_cache_policy_set(FB_CACHE_POLICY_WRITECOMBINE);
    uint64_t *root = fb_ttbr1_root();
    if (fb_map_range_4k(root, s_slots[0].va, pa, aligned_len) != AARCH64_PT_OK) {
        kputs("[fb] map failed; Pos.FB_addr=NULL, color_printk disabled\n");
        Pos.FB_addr = NULL;
        return;
    }

    s_slots[0].pa = pa;
    s_slots[0].aligned_len = aligned_len;
    s_slots[0].mapped = true;
    s_slots[1].pa = 0;
    s_slots[1].aligned_len = 0;
    s_slots[1].mapped = false;
    s_active_slot = 0;

    Pos.FB_addr = (uint32_t *)(uintptr_t)s_slots[0].va;
    Pos.FB_length = aligned_len;
}

int aarch64_fb_remap_prepare(uint64_t new_pa, uint64_t new_len,
                             uint32_t **out_va, uint64_t *out_mapped_size)
{
    if (!out_va || !out_mapped_size)
        return -EINVAL;

    uint64_t aligned_len = 0;
    int rc = fb_align_and_check(new_pa, new_len, &aligned_len);
    if (rc != 0)
        return rc;

    int next = s_active_slot ^ 1;
    if (s_slots[next].mapped)
        return -EBUSY;

    uint64_t *root = fb_ttbr1_root();
    int pt_rc = fb_map_range_4k(root, s_slots[next].va, new_pa, aligned_len);
    if (pt_rc != AARCH64_PT_OK)
        return -ENOMEM;

    s_slots[next].pa = new_pa;
    s_slots[next].aligned_len = aligned_len;
    s_slots[next].mapped = true;

    *out_va = (uint32_t *)(uintptr_t)s_slots[next].va;
    *out_mapped_size = aligned_len;
    return 0;
}

void aarch64_fb_remap_commit(void)
{
    int old = s_active_slot;
    int next = old ^ 1;

    if (!s_slots[next].mapped)
        return;

    uint64_t *root = fb_ttbr1_root();
    if (s_slots[old].mapped) {
        fb_unmap_range_4k(root, s_slots[old].va, s_slots[old].aligned_len);
        s_slots[old].pa = 0;
        s_slots[old].aligned_len = 0;
        s_slots[old].mapped = false;
    }

    s_active_slot = next;
}

void aarch64_fb_remap_abort(void)
{
    int next = s_active_slot ^ 1;

    if (!s_slots[next].mapped)
        return;

    uint64_t *root = fb_ttbr1_root();
    fb_unmap_range_4k(root, s_slots[next].va, s_slots[next].aligned_len);
    s_slots[next].pa = 0;
    s_slots[next].aligned_len = 0;
    s_slots[next].mapped = false;
}