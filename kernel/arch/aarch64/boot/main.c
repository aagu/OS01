/* UEFI-only AArch64 BSP entry. APs enter secondary_idle independently. */
#include <stdint.h>
#include <string.h>
#include <arch/boot.h>
#include <kasan/kasan.h>
#include <arch/boot_memory.h>
#include <arch/aarch64/boot_direct_map.h>
#include <arch/aarch64/boot_layout.h>
#include <arch/aarch64/boot_mmio.h>
#include <arch/aarch64/uefi_memory_map.h>
#include <arch/virtio_mmio.h>          // arch_virtio_mmio_map_early (pre-SMP MMIO window)
#include <arch/aarch64/virtio_mmio.h>  // aarch64_virtio_mmio_prepare
#include <arch/aarch64/pcie.h>         // aarch64_pcie_prepare
#include <device/device.h>             // DEVICE_UNSAFE
#include <arch/aarch64/rp1_eth.h>
#include <arch/aarch64/thermal_dtb.h>
#include <arch/aarch64/rp1_xhci.h>     // aarch64_rp1_xhci_prepare
#include <arch/aarch64/q8b_xhci.h>     // aarch64_q8b_xhci_prepare
#include <arch/aarch64/sky1_xhci.h>    // aarch64_sky1_xhci_prepare
#include <arch/aarch64/smmuv3_check.h> // aarch64_smmuv3_prepare
#include <arch/aarch64/q8b_sdhci.h>    // aarch64_q8b_sdhci_prepare
#include <arch/aarch64/q8b_fan.h>       // aarch64_q8b_fan_prepare
#include <arch/aarch64/rp1_pcie.h>     // aarch64_rp1_pcie_prepare
#include <arch/aarch64/rpi5_fb.h>      // aarch64_rpi5_fb_prepare
#include <arch/aarch64/console.h>      // aarch64_console_detect_mode
#include <arch/aarch64/page_table_selftest.h>
#include <core/bootinfo.h>
#include <arch/aarch64/boot_ext.h>
#include <arch/aarch64/rtc.h>
#include <log/log.h>      /* for log_err/log_info macros */
#include <core/printk.h>  /* for serial_printk (selftest markers) */
#include <arch/identity.h>            /* ARCH_NAME */
#include <driver/logo.h>              /* boot_logo_show */
#include <driver/fb.h>                /* fb_ops */
#include <driver/fb_state.h>          /* fb_bootstrap_state, fb_publish_initial_mapping */
#include <driver/gfx.h>               /* gfx_ops, gfx_init */
#include <core/selftest.h> /* for selftest_run_all (OS01_SELFTEST builds) */
#include <selftest/ktest.h>
#include <sync/lockdep.h>
#include <selftest/result.h> /* protocol-v1 coordinator (OS01_SELFTEST builds) */
#include <memory/memory.h>   /* for struct boot_context / Virt_To_Phy */
#include <memory/pmm.h>      /* for PMMngr, struct Page, alloc_pages, free_pages, ZONE_NORMAL */
#include <memory/pmm_arch.h> /* for pmm_arch_normalize (preflight caller) */
#include <memory/vmm.h>      /* for arch_vmm_init (M3.5 Task 24 production call) */
#include <arch/cpu.h>
#include <arch/irq.h>
#include <arch/aarch64/dtb.h>
#include <arch/aarch64/gicv3_its.h>
#include <arch/aarch64/device_window.h>
#include <arch/aarch64/early_arena.h>
#include <arch/aarch64/early_mmu.h>
#include <arch/aarch64/reg.h>   /* midr_el1 / midr_arch_version */
#include <arch/aarch64/capacity.h>
#include <arch/aarch64/boot/shootdown_probe.h>    /* aarch64_shootdown_probe (M3.5 Task 25) */
#include <arch/aarch64/page_table.h>
#include <arch/aarch64/ram.h>
#include <arch/aarch64/smp.h>
#include <arch/aarch64/task_arch.h>
#include <arch/aarch64/ap_sched.h>
#include <arch/aarch64/vmm_gate.h> /* smp_starting_enter / ipi_ready_publish_and_count (M3 Task 11) */
#include <percpu/percpu.h>        /* percpu_data / num_cpus (M3 Task 11) */
#include <sched/task.h>           /* init_task_union / STACK_SIZE */
#include <selftest/boot_contract_fixture.h>
#include <subsys/subsys.h>
#include <fs/devfs.h>            /* devfs_register_chrdev (/dev/mem) */
#include <driver/keyboard.h>
#include <driver/mouse.h>
#include <errno.h>   /* SUBSYS_PHASE_4 macro + subsys_init_phase() decl
                              * for SUBSYS_INITCALL Task 2 R3-1 register+dispatch
                              * pair. Lightweight header — only <stdint.h>
                              * transitively; does NOT pull in <arch/subsys.h>. */
#include <arch/aarch64/vmm_backend.h>  /* arch_vmm_* semantic backend (Task 2) */
#include <arch/aarch64/mmu.h>          /* arch_get_page_table (root read) */

void pl011_init(void);
#include <arch/aarch64/uart.h>
extern char exception_vectors[];

/* Forward declarations for boot_log helpers + GIC dispatch probes
 * (Task 2.2).  Defined in kernel/include/arch/aarch64/boot_log.h / irq_probe.c
 * (the latter is OS01_SELFTEST-gated). */
void kputs(const char *s);
void kputu(uint64_t v);
/* Forward declarations for the arch-neutral clocksource framework
 * (aarch64 Generic Timer Task 2.2 GREEN). We intentionally do NOT
 * `#include <time/clocksource.h>` here because its transitive
 * `<time/timer.h>` pulls in `<list.h>`, which the aarch64 kernel
 * profile does not expose (no libc sysroot). The forward decls are
 * enough for our 3-line marker-print below. */
extern bool     clocksource_active;
extern uint64_t clocksource_freq_hz(void);
extern uint32_t clocksource_mult;
extern uint32_t clocksource_shift;
#if OS01_SELFTEST
void gic_clobber_probe(void);
void gic_unexpected_probe(void);
void gic_spi_test_init(void);
void gic_ipi_test(uint32_t cpu_count);
#endif

#if OS01_SELFTEST
static uint64_t s_raw_bootctx_pa;
static uint64_t s_raw_boot_ext_pa;
#endif

#if OS01_SELFTEST
/* ── Boot-map selftest (M0) ────────────────────────────────────────
 * Validates the descriptors installed in the active TTBR0
 * root. The early builder fills all 512 PMD_low1 slots before the MMU is
 * enabled; this walk proves the installed descriptors match the
 * spec contract (complete descriptor encoding) for PMD_low1[1..511].
 *
 * The walk reads the ACTUAL installed entries — not a constructor's
 * return value: PGD[0] → PUD[0] → PMD_low0 and PUD[1] → PMD_low1,
 * each link checked for table-descriptor type (bits[1:0]=11) and a
 * sane physical base before being followed through ARCH_PAGE_OFFSET.
 *
 * Special low-map leaves use field-wise checks for precise mismatch
 * reasons; PMD_low1[1..511] use exact descriptor equality so no
 * unexpected or reserved bit can pass unnoticed.
 * Expected full descriptors at the default boot base (device slots
 * follow the RUNTIME device window from the boot handoff):
 *   PMD_low0[0]    = 0x60000000000705  (PA=0,          Normal 0x705, PXN|UXN)
 *   PMD_low0[0x40] = 0x60000008000401  (PA=0x08000000, Device 0x401, PXN|UXN)
 *   PMD_low1[0]    = 0x40000040000705  (PA=0x40000000, Normal 0x705, UXN only)
 *   PMD_low1[i]    = 0x60000000000705 | (0x40000000 + i*0x200000)
 *                    for i=1..511        (Normal 0x705, PXN|UXN)
 * ──────────────────────────────────────────────────────────────── */

/* Descriptor field masks. */
#define BOOT_MAP_TABLE_TYPE     UINT64_C(0x3)               /* bits[1:0]=11: table link  */
#define BOOT_MAP_BLOCK_TYPE     UINT64_C(0x1)               /* bits[1:0]=01: 2 MiB block */
#define BOOT_MAP_TABLE_PA_MASK  UINT64_C(0x000000FFFFFFF000) /* 40-bit PA bits [39:12] */
#define BOOT_MAP_BLOCK_PA_MASK  UINT64_C(0x000000FFFFE00000) /* 40-bit PA bits [39:21] */
#define BOOT_MAP_LOW_MASK       UINT64_C(0x7FF)              /* low flags bits [10:0];
 * AttrIndx is encoded at bits [4:2] and is included in this check. */
#define BOOT_MAP_PXN_BIT        UINT64_C(0x20000000000000)    /* bit 53                  */
#define BOOT_MAP_UXN_BIT        UINT64_C(0x40000000000000)    /* bit 54                  */
#define BOOT_MAP_CONTIG_BIT     UINT64_C(0x10000000000000)    /* bit 52: Contiguous hint */

/* Format a uint64 as decimal into buf. The aarch64 libk subset has no
 * snprintf, so the L2-table walk uses this to build a per-slot `what`
 * prefix ("PMD_low1[123]") in a caller-owned buffer —
 * boot_map_check_exact_block writes its reason into its OWN static
 * buffer, so the prefix must not live there. */
static void boot_map_fmt_u64(char *buf, uint64_t v)
{
    char tmp[24];
    int n = 0;
    int i = 0;
    if (v == 0) {
        buf[0] = '0';
        buf[1] = '\0';
        return;
    }
    while (v != 0) {
        tmp[n++] = (char)('0' + (v % 10));
        v /= 10;
    }
    while (n > 0) {
        buf[i++] = tmp[--n];
    }
    buf[i] = '\0';
}

/* Validate one intermediate table descriptor (a PGD/PUD link).
 * Requires bits[1:0]=11 (table) and a nonzero, 4 KiB-aligned
 * next-table PA below 1 TiB. On success stores the PA in *next_pa
 * and returns NULL; on failure returns a static-buffer reason
 * string prefixed with `what`. BSP pre-SMP single-threaded, so the
 * static buffer is safe. */
static const char *boot_map_check_table(const char *what, uint64_t desc,
                                        uint64_t *next_pa)
{
    static char reason[96];

    if ((desc & BOOT_MAP_TABLE_TYPE) != BOOT_MAP_TABLE_TYPE) {
        strcpy(reason, what);
        strcat(reason, ": not a table descriptor (bits[1:0] != 11)");
        return reason;
    }
    uint64_t pa = desc & BOOT_MAP_TABLE_PA_MASK;
    if (pa == 0
        || (pa & (PAGE_4K_SIZE - 1)) != 0
        || pa >= (UINT64_C(1) << 40)) {
        strcpy(reason, what);
        strcat(reason, ": next-table PA invalid");
        return reason;
    }
    *next_pa = pa;
    return NULL;
}

/* Validate one installed 2 MiB block descriptor (a PMD leaf).
 * Requires bits[1:0]=01 (block), PA field (bits [39:21]) equal to
 * expected_pa, low flags (bits [10:0]) equal to expected_low, bit 52
 * clear, and the PXN/UXN bits matching expected_exec. On success
 * returns NULL; on failure returns a static-buffer reason string
 * prefixed with `what`. expected_pa is a MASKED PA field (bits
 * [39:21]), not an address — mask before passing. */
/* Validate a block descriptor whose complete encoding is part of the
 * bootstrap contract, including reserved or otherwise unexpected bits. */
static const char *boot_map_check_exact_block(const char *what, uint64_t desc,
                                              uint64_t expected_desc)
{
    static char reason[96];

    if (desc != expected_desc) {
        strcpy(reason, what);
        strcat(reason, ": descriptor mismatch (unexpected bits or fields)");
        return reason;
    }
    return NULL;
}

/* Walk one installed L2 table in place: every one of the 512 slots must
 * match the layout contract exactly, classified by what the slot covers:
 *   - a device window — the handoff's, plus the console's own block when
 *     it lies outside it (the slots its PA range covers in this table):
 *     Device, PXN|UXN;
 *   - the configured boot region B ([AARCH64_BOOT_BLOCK_BASE,
 *     AARCH64_BOOT_BLOCK_END)): Normal, UXN set, PXN clear;
 *   - everything else: plain Normal PXN|UXN.
 * No assumption is made about where B sits relative to the two tables —
 * a B=0 build must route its executable blocks through PMD_low0 exactly
 * like a 1..2 GiB B routes through PMD_low1. */
struct boot_map_normal_span {
    uint64_t base_pa;
    uint64_t end_pa;
};

struct boot_map_normal_list {
    struct boot_map_normal_span span[4];
    unsigned count;
};

static void boot_map_add_normal_span(struct boot_map_normal_list *list,
                                     uint64_t start, uint64_t len)
{
    const uint64_t block = UINT64_C(0x200000);
    if (list->count >= 4u || len == 0ULL || start > UINT64_MAX - len)
        return;
    uint64_t end_raw = start + len;
    if (end_raw > UINT64_MAX - (block - 1ULL))
        return;
    uint64_t b = start & ~(block - 1ULL);
    uint64_t e = (end_raw + (block - 1ULL)) & ~(block - 1ULL);
    if (b < block)
        b = block;
    if (e > (uint64_t)AARCH64_BOOT_MAP_END)
        e = (uint64_t)AARCH64_BOOT_MAP_END;
    if (e > b) {
        list->span[list->count].base_pa = b;
        list->span[list->count].end_pa = e;
        list->count++;
    }
}

static const char *boot_map_walk_pmd_table(const uint64_t *pmd,
                                           const char *name,
                                           uint64_t pa_base,
                                           const struct aarch64_device_windows *dev,
                                           const struct boot_map_normal_list *norm)
{
    for (unsigned i = 0; i < 512; i++) {
        char what[32];
        uint64_t pa = pa_base + (uint64_t)i * UINT64_C(0x200000);
        uint64_t expected_desc;
        unsigned device = 0;
        unsigned normal_wl = 0;

        strcpy(what, name);
        boot_map_fmt_u64(what + strlen(what), i);
        strcat(what, "]");

        for (unsigned k = 0; !device && k < dev->count; k++) {
            device = pa >= dev->window[k].base_pa && pa < dev->window[k].end_pa;
        }
        for (unsigned k = 0; !normal_wl && k < norm->count; k++) {
            normal_wl = pa >= norm->span[k].base_pa && pa < norm->span[k].end_pa;
        }

        if (pa == 0)
            expected_desc = 0;
        else if (device)
            expected_desc = pa | UINT64_C(0x60000000000401);
        else if (pa >= (uint64_t)AARCH64_BOOT_BLOCK_BASE && pa < (uint64_t)AARCH64_BOOT_BLOCK_END)
            expected_desc = pa | UINT64_C(0x40000000000705);
        else if (normal_wl)
            expected_desc = pa | UINT64_C(0x60000000000705);
        else
            expected_desc = 0;

        const char *r = boot_map_check_exact_block(what, pmd[i],
                                                   expected_desc);
        if (r != NULL)
            return r;
    }
    return NULL;
}

/* Pre-SMP validation of the installed boot page tables. Runs after
 * the PMM alloc/free smoke and before the 4 KiB page-table smoke.
 * On any malformed table link or descriptor mismatch it logs the
 * FATAL marker and halts before GIC/SMP bring-up. */
static void aarch64_boot_map_selftest(const struct boot_context *bootctx)
{
    const char *fail_reason = NULL;
    const char *r = NULL;
    uint64_t ttbr_raw = 0;
    uint64_t ttbr_pa = 0;
    uint64_t pud_pa = 0;
    uint64_t pmd_pa = 0;
    uint64_t *root = NULL;
    uint64_t *pud = NULL;
    const uint64_t *pmd_low0 = NULL;
    const uint64_t *pmd_low1 = NULL;
    struct aarch64_device_windows dev;

    /* Step 1: read raw TTBR0_EL1 and validate it exactly the way
     * aarch64_pt_smoke_test() does. */
    ttbr_raw = (uint64_t)(uintptr_t)arch_get_page_table();
    if ((ttbr_raw & ~AARCH64_TTBR_ALLOWED_MASK) != 0) {
        fail_reason = "ttbr_raw has disallowed bits";
        goto fail;
    }
    ttbr_pa = ttbr_raw & AARCH64_TTBR_BASE_MASK;
    if (ttbr_pa == 0
        || (ttbr_pa & (PAGE_4K_SIZE - 1)) != 0
        || ttbr_pa >= (UINT64_C(1) << 40)) {
        fail_reason = "ttbr_pa invalid";
        goto fail;
    }
    root = (uint64_t *)(uintptr_t)(ttbr_pa + ARCH_PAGE_OFFSET);

    /* Step 2: follow the ACTUAL installed table descriptors.
     * PGD[0] is the shared TTBR0/TTBR1 root → PUD_low. */
    r = boot_map_check_table("PGD[0]", root[0], &pud_pa);
    if (r != NULL) {
        fail_reason = r;
        goto fail;
    }
    pud = (uint64_t *)(uintptr_t)(pud_pa + ARCH_PAGE_OFFSET);

    /* PUD[0] → PMD_low0 (physical 0..1 GiB). */
    r = boot_map_check_table("PUD[0]", pud[0], &pmd_pa);
    if (r != NULL) {
        fail_reason = r;
        goto fail;
    }
    pmd_low0 = (const uint64_t *)(uintptr_t)(pmd_pa + ARCH_PAGE_OFFSET);

    /* PUD[1] → PMD_low1 (physical 1..2 GiB). */
    r = boot_map_check_table("PUD[1]", pud[1], &pmd_pa);
    if (r != NULL) {
        fail_reason = r;
        goto fail;
    }
    pmd_low1 = (const uint64_t *)(uintptr_t)(pmd_pa + ARCH_PAGE_OFFSET);

    /* Step 3: walk BOTH installed L2 tables in place — all 1024 full
     * descriptors classified by B / D / plain Normal (Task 3). The
     * configured range [AARCH64_BOOT_BLOCK_BASE, AARCH64_BOOT_BLOCK_END)
     * decides which blocks are executable; a B in the low table (e.g. B=0)
     * must not be misclassified by any "low slot 0 is never executable"
     * assumption. */
    {
        struct boot_map_normal_list norm = { .count = 0u };
        const struct boot_context *handoff = arch_boot_context_virt(bootctx);
        const struct aarch64_early_arena *arena = aarch64_early_arena_get();
        if (bootctx != NULL && boot_context_valid(handoff)) {
            uint64_t ctx_pa = s_raw_bootctx_pa ? s_raw_bootctx_pa
                                               : (uint64_t)(uintptr_t)bootctx;
            if (ctx_pa >= ARCH_PAGE_OFFSET)
                ctx_pa -= ARCH_PAGE_OFFSET;
            boot_map_add_normal_span(&norm, ctx_pa, handoff->size);
            if ((handoff->flags & BOOT_CONTEXT_HAS_EXT) != 0U &&
                handoff->ext.size != 0U) {
                uint64_t ext_pa = s_raw_boot_ext_pa ? s_raw_boot_ext_pa
                                                    : handoff->ext.phys;
                if (ext_pa != 0ULL)
                    boot_map_add_normal_span(&norm, ext_pa, handoff->ext.size);
            }
            if ((handoff->flags & BOOT_CONTEXT_HAS_MEMORY_MAP) != 0U &&
                handoff->memory.entries != 0ULL &&
                handoff->memory.entry_count != 0U &&
                handoff->memory.entry_size != 0U) {
                uint64_t map_bytes = (uint64_t)handoff->memory.entry_count *
                                     (uint64_t)handoff->memory.entry_size;
                boot_map_add_normal_span(&norm, handoff->memory.entries, map_bytes);
            }
        }
        if (arena != NULL && arena->end_pa > arena->base_pa) {
            boot_map_add_normal_span(&norm, arena->base_pa,
                                     arena->end_pa - arena->base_pa);
        }
        aarch64_device_windows_get(&dev);
        r = boot_map_walk_pmd_table(pmd_low0, "PMD_low0[", 0, &dev, &norm);
        if (r != NULL) {
            fail_reason = r;
            goto fail;
        }
        r = boot_map_walk_pmd_table(pmd_low1, "PMD_low1[",
                                    UINT64_C(0x40000000), &dev, &norm);
        if (r != NULL) {
            fail_reason = r;
            goto fail;
        }
    }

    /* Step 4: a PUD slot above the identity map carries nothing unless a
     * device window sits there; one that does must be exactly that window
     * — every 2 MiB block inside a window Device, every other block of the
     * 1 GiB slot invalid (head.S gives each such window its own L2 table). */
    for (unsigned slot = 2; slot < 512; slot++) {
        uint64_t slot_base = (uint64_t)slot << 30;
        unsigned touches = 0;

        for (unsigned k = 0; k < dev.count && k < AARCH64_DEVICE_WINDOWS; k++) {
            touches |= dev.window[k].base_pa < slot_base + UINT64_C(0x40000000) &&
                       dev.window[k].end_pa > slot_base;
        }
        if (!touches) {
            if (pud[slot] != 0) {
                fail_reason = "PUD slot above the identity map is mapped without a window";
                goto fail;
            }
            continue;
        }
        r = boot_map_check_table("PUD[high]", pud[slot], &pmd_pa);
        if (r != NULL) {
            fail_reason = r;
            goto fail;
        }
        const uint64_t *pmd_high = (const uint64_t *)(uintptr_t)(pmd_pa + ARCH_PAGE_OFFSET);
        for (unsigned i = 0; i < 512; i++) {
            char what[40];
            uint64_t pa = slot_base + (uint64_t)i * UINT64_C(0x200000);
            unsigned device = 0;

            strcpy(what, "PMD_high[");
            boot_map_fmt_u64(what + strlen(what), i);
            strcat(what, "]");
            for (unsigned k = 0; !device && k < dev.count && k < AARCH64_DEVICE_WINDOWS; k++) {
                device = pa >= dev.window[k].base_pa && pa < dev.window[k].end_pa;
            }
            r = boot_map_check_exact_block(what, pmd_high[i],
                                           device ? pa | UINT64_C(0x60000000000401) : 0);
            if (r != NULL) {
                fail_reason = r;
                goto fail;
            }
        }
    }

    /* Check once that the exact-descriptor helper rejects a PA bit that
     * lies above this 40-bit physical-address configuration. */
    uint64_t probe_expected_desc = UINT64_C(0x60000000000705)
                                 + UINT64_C(0x40000000)
                                 + UINT64_C(0x200000);
    const uint64_t probe_entry = probe_expected_desc | (UINT64_C(1) << 40);
    r = boot_map_check_exact_block("bit40-probe", probe_entry,
                                   probe_expected_desc);
    if (r == NULL) {
        fail_reason = "PA bit 40 mutation was accepted";
        goto fail;
    }

    log_info("UEFI-A64: boot map selftest OK\n");
    return;

fail:
    log_err("[smp] FATAL: aarch64 boot map selftest: %s\n", fail_reason);
    for (;;) arch_cpu_halt();
}
#endif

/* Populate Pos from the UEFI-handoff graphics info and map the
 * framebuffer MMIO. Gate on BOOT_CONTEXT_HAS_FRAMEBUFFER so a system
 * without ramfb (or with broken GOP) still boots cleanly via PL011.
 *
 * Called once from the kernel_main boot sequence, after arch_vmm_init returns success. */
static void aarch64_boot_fb_init(const struct boot_context *handoff)
{
    /* printk_boot_fb_init() runs spin_init(&Pos.lock) on every boot path —
     * including the no-framebuffer branch — because color_printk callers
     * (slab.c error paths) will spin_lock(&Pos.lock) unconditionally.  BSS
     * zero-init leaves .lock == 0, which means LOCKED per spinlock_T's
     * contract (1=unlocked); the explicit init keeps the lock usable on
     * every code path. */
    if (handoff->flags & BOOT_CONTEXT_HAS_FRAMEBUFFER) {
        struct GRAPHICS_INFO gfx_copy = handoff->graphics;
        printk_boot_fb_init(&gfx_copy);
    } else {
        printk_boot_fb_init(NULL);
    }

    if (!(handoff->flags & BOOT_CONTEXT_HAS_FRAMEBUFFER)) {
        log_info("[fb] no framebuffer in handoff; color_printk disabled\n");
    } else {
        frame_buffer_init();
        if (!Pos.FB_addr) {
            log_warn("[fb] mapping failed; color_printk disabled\n");
        } else {
            struct fb_info gop_info = {
                .width  = (uint32_t)Pos.XResolution,
                .height = (uint32_t)Pos.YResolution,
                .stride = (uint32_t)Pos.XResolution * 4U,
                .bpp    = 32U,
                .format = FB_FORMAT_RGB32,
            };
            fb_bootstrap_state((uint64_t)Pos.Phy_addr, Pos.FB_length, &gop_info);
            fb_publish_initial_mapping(Pos.FB_addr, Pos.FB_length);
            printk_fb_shadow_prepare();
        }
    }

    /* OS01 boot logo.  Drawn FIRST so the [fb] banner below lands under
     * it (the logo advances Pos.YPosition past the wordmark).  The driver
     * is silent; the boot path reports the outcome. */
    if (boot_logo_show() == 0)
        log_info("[logo] boot logo drawn (%s, %ux%u)\n", ARCH_NAME,
                 (unsigned)Pos.XResolution, (unsigned)Pos.YResolution);
    else
        log_info("[logo] skipped: no framebuffer\n");

    if (Pos.FB_addr) {
        /* Screen test pattern: render test banner expected by
         * qemutests/aarch64_boot_logo.py (check: fb-visible). */
        color_printk(WHITE, BLUE,
                     "[fb] aarch64 color_printk active (%ux%u)\n",
                     Pos.XResolution, Pos.YResolution);
        log_info("[fb] frame buffer remap succeed (banner on screen)\n");
    }
}

void arch_early_panic(const char *msg)
{
    (void)msg;
    pl011_init();
    log_err("UEFI-A64: corrupt handoff\n");
    log_err("[smp] FATAL: invalid UEFI handoff\n");
    for (;;) arch_cpu_halt();
}

/* Task 3 interface: returns the entry address the low boot path
 * recorded (adr _start after the BSS clear, before MMU enable). The
 * reader lives in boot_symbols.S so high-half C avoids the
 * adrp relocation range problem for low-VMA .boot.bss symbols. */
extern uint64_t aarch64_boot_observed_entry(void);

void arch_early_init(const struct boot_context *bootctx)
{
    arch_local_irq_disable();
    percpu_init_bsp_early();
    aarch64_uart_select_from_handoff(bootctx);
    pl011_init();
    uint64_t vbar = (uint64_t)(uintptr_t)exception_vectors;
    __asm__ __volatile__("msr vbar_el1, %0\n\tisb" :: "r"(vbar) : "memory");

    /* Task 3 layout evidence: the recorded entry (PC-relative adr
     * _start from the low boot path) must match the configured boot
     * block, and the dynamically allocated boot_context pointer must
     * lie inside the early identity map [0, AARCH64_BOOT_MAP_END) and
     * outside the kernel boot block [AARCH64_BOOT_BLOCK_BASE,
     * AARCH64_BOOT_BLOCK_END). Only the OBSERVED values are printed,
     * never the configuration constants. */
    {
        uint64_t observed_entry = aarch64_boot_observed_entry();
        uint64_t observed_context = (uint64_t)(uintptr_t)bootctx;
        uint32_t wire_size = bootctx->size;
        uint64_t ctx_end = observed_context + (uint64_t)wire_size;

        if (observed_entry != (uint64_t)AARCH64_KERNEL_ENTRY ||
            observed_context == 0 ||
            (observed_context & UINT64_C(7)) != 0 ||
            wire_size < BOOT_CONTEXT_V3_SIZE ||
            ctx_end < observed_context ||
            ctx_end > (uint64_t)AARCH64_BOOT_MAP_END ||
            (observed_context < (uint64_t)AARCH64_BOOT_BLOCK_END &&
             ctx_end > (uint64_t)AARCH64_BOOT_BLOCK_BASE)) {
            log_err("UEFI-A64: layout mismatch entry=%lx context=%lx size=%u\n",
                    (unsigned long)observed_entry,
                    (unsigned long)observed_context,
                    (unsigned)wire_size);
            for (;;)
                arch_cpu_halt();
        }
        log_info("UEFI-A64: layout entry=%lx context=%lx size=%u\n",
                 (unsigned long)observed_entry,
                 (unsigned long)observed_context,
                 (unsigned)wire_size);
    }

    /* Which core are we running on?  Early boot only gates on the MIDR_EL1
     * architecture field (0xF = AArch64, i.e. ARMv8-A and later); print
     * the raw MIDR so the running part is visible in the boot log. */
    log_info("[cpu] MIDR_EL1 = %lx (arch=%lx)\n",
             (unsigned long)midr_el1(), (unsigned long)midr_arch_version());

    /* Install the runtime early device window from the handoff
     * (loader-derived from the firmware FDT; falls back to the
     * compile-time QEMU window when the handoff carries none). Must
     * run before the arena preflight and the M0 boot-map selftest,
     * both of which consume the window. */
    aarch64_device_window_init(bootctx);
    {
        struct aarch64_device_window dev;
        aarch64_device_window_get(&dev);
        log_info("[boot] early device window base=%lx end=%lx\n",
                 (unsigned long)dev.base_pa, (unsigned long)dev.end_pa);
    }

    /* Turn the raw UEFI memory map into the published 2 MiB-aligned
     * aarch64_ram_map before any further hardware bring-up. The
     * helper halts the BSP on failure, so a non-zero return here
     * means the BSP is already gone. */
    /* Load optional early ktest config from boot_ext before RAM normalization
     * so KTEST_FAILPOINT("aarch64.m1.sparse") is visible to aarch64_ram_init. */
    ktest_config_init_early(arch_boot_context_virt(bootctx));
    aarch64_ram_init(bootctx);
}

__attribute__((noinline))
static void aarch64_early_arena_preflight(const struct boot_context *handoff)
{
    struct MEMORY_RANGE scratch[MEMORY_RANGE_MAX];
    size_t n = pmm_arch_normalize(handoff, scratch);
    if (n == 0) {
        log_err("[smp] FATAL: pmm_arch_normalize returned no ranges\n");
        for (;;) arch_cpu_halt();
    }
    if (aarch64_early_arena_prepare(scratch, n) != 0) {
        log_err("[smp] FATAL: aarch64 M1 arena preflight failed\n");
        for (;;) arch_cpu_halt();
    }
}

/* Map UEFI/firmware handoff normal-memory buffers that may live outside usable
 * 2 MiB RAM zones (UEFI memory map, boot_ext TLV stream, DTB, ACPI RSDP and
 * ACPI Reclaim/NVS regions) into the active M1 TTBR1 direct map via 4 KiB
 * leaves so post-M1 consumers work with TTBR0_EL1 revoked. Never maps PA
 * [0, 2 MiB). */
static void aarch64_map_handoff_normal_range(uint64_t *root, uint64_t phys, uint64_t len)
{
    if (!root || phys < (uint64_t)PAGE_2M_SIZE || len == 0ULL || phys > UINT64_MAX - len)
        return;
    uint64_t start = phys & ~(uint64_t)(PAGE_4K_SIZE - 1);
    uint64_t end_raw = phys + len;
    if (end_raw > UINT64_MAX - (uint64_t)(PAGE_4K_SIZE - 1))
        return;
    uint64_t end = (end_raw + (uint64_t)(PAGE_4K_SIZE - 1)) & ~(uint64_t)(PAGE_4K_SIZE - 1);
    if (end > (uint64_t)AARCH64_PT_PA_LIMIT)
        return;
    for (uint64_t pa = start; pa < end; pa += PAGE_4K_SIZE) {
        int rc = aarch64_pt_map_4k(root, ARCH_PAGE_OFFSET + pa, pa, AARCH64_PT_KERNEL_RW);
        if (rc != AARCH64_PT_OK && rc != AARCH64_PT_EEXIST && rc != AARCH64_PT_ECONFLICT) {
            log_warn("[boot] handoff map_4k failed pa=%lx rc=%d\n",
                     (unsigned long)pa, rc);
            break;
        }
    }
}

static void aarch64_map_handoff_regions(const struct boot_context *bootctx)
{
    const struct boot_context *handoff = arch_boot_context_virt(bootctx);
    if (!boot_context_valid(handoff))
        return;
    uint64_t root_pa = aarch64_installed_root();
    if (!root_pa)
        return;
    uint64_t *root = (uint64_t *)Phy_To_Virt(root_pa);

    if ((handoff->flags & BOOT_CONTEXT_HAS_MEMORY_MAP) != 0U &&
        handoff->memory.entries != 0ULL &&
        handoff->memory.entry_size >= AARCH64_UEFI_MEM_DESC_MIN_SIZE &&
        handoff->memory.entry_count != 0U &&
        (uint64_t)handoff->memory.entry_count <= UINT64_MAX / handoff->memory.entry_size) {
        uint64_t map_bytes = (uint64_t)handoff->memory.entry_count * handoff->memory.entry_size;
        aarch64_map_handoff_normal_range(root, handoff->memory.entries, map_bytes);
    }

    if ((handoff->flags & BOOT_CONTEXT_HAS_EXT) != 0U &&
        handoff->ext.phys != 0ULL && handoff->ext.size != 0U) {
        aarch64_map_handoff_normal_range(root, handoff->ext.phys, handoff->ext.size);
    }

    if ((handoff->flags & BOOT_CONTEXT_HAS_DTB) != 0U &&
        handoff->firmware.dtb >= (uint64_t)PAGE_2M_SIZE &&
        handoff->firmware.dtb < (uint64_t)AARCH64_BOOT_MAP_END &&
        40ULL <= (uint64_t)AARCH64_BOOT_MAP_END - handoff->firmware.dtb) {
        uint64_t dtb_pa = handoff->firmware.dtb;
        aarch64_map_handoff_normal_range(root, dtb_pa, 40ULL);
        const uint8_t *b = (const uint8_t *)(uintptr_t)Phy_To_Virt(dtb_pa);
        uint32_t dtb_size = ((uint32_t)b[4] << 24) | ((uint32_t)b[5] << 16) |
                            ((uint32_t)b[6] << 8) | (uint32_t)b[7];
        if (dtb_size >= 40U && dtb_size <= (uint64_t)AARCH64_BOOT_MAP_END - dtb_pa) {
            aarch64_map_handoff_normal_range(root, dtb_pa, dtb_size);
        }
    }

    if ((handoff->flags & BOOT_CONTEXT_HAS_ACPI) != 0U &&
        handoff->firmware.acpi_rsdp >= (uint64_t)PAGE_2M_SIZE) {
        aarch64_map_handoff_normal_range(root, handoff->firmware.acpi_rsdp, PAGE_4K_SIZE);
        if ((handoff->flags & BOOT_CONTEXT_HAS_MEMORY_MAP) != 0U &&
            handoff->memory.format == BOOT_MEMORY_FORMAT_UEFI_RAW &&
            handoff->memory.entries != 0ULL &&
            handoff->memory.entry_size >= AARCH64_UEFI_MEM_DESC_MIN_SIZE &&
            handoff->memory.entry_count != 0U) {
            const void *mmap = (const void *)(uintptr_t)Phy_To_Virt(handoff->memory.entries);
            for (uint32_t i = 0; i < handoff->memory.entry_count; i++) {
                struct aarch64_uefi_mem_desc d;
                uint64_t end = 0;
                if (!aarch64_uefi_decode_desc(mmap, handoff->memory.entry_size, i, &d, &end))
                    continue;
                if ((d.type == AARCH64_UEFI_MEM_ACPI_RECLAIM ||
                     d.type == AARCH64_UEFI_MEM_ACPI_NVS) &&
                    d.phys_start >= (uint64_t)PAGE_2M_SIZE && end > d.phys_start) {
                    aarch64_map_handoff_normal_range(root, d.phys_start, end - d.phys_start);
                }
            }
        }
    }
}

void arch_boot_memory(const struct boot_context *bootctx)
{
    extern char _text_start[], _text_end[];
    extern char _rodata_end[];
    extern char _data_end[];
    extern char _kernel_end[];

    if ((uint64_t)&_text_start < ARCH_PAGE_OFFSET) {
        log_err("[smp] FATAL: aarch64 identity map not active\n");
        arch_cpu_halt();
    }

    PMMngr.start_code  = (uint64_t)&_text_start;
    PMMngr.end_code    = (uint64_t)&_text_end;
    PMMngr.end_data    = (uint64_t)&_data_end;
    PMMngr.end_rodata  = (uint64_t)&_rodata_end;
    PMMngr.start_brk   = (uint64_t)&_kernel_end;

    aarch64_early_arena_preflight(bootctx);
    {
        const struct aarch64_early_arena *arena = aarch64_early_arena_get();
        if (!arena) {
            log_err("[smp] FATAL: early arena missing after preflight\n");
            for (;;) arch_cpu_halt();
        }
        aarch64_early_mmu_map_arena(arena->base_pa, arena->end_pa);
    }

    pmm_init(arch_boot_context_virt(bootctx));

#if OS01_SELFTEST
    {
        struct Page *p = alloc_pages(ZONE_NORMAL, 1, 0);
        if (p) { free_pages(p, 1); log_info("UEFI-A64: pmm alloc smoke OK\n"); }
        else   { log_err("UEFI-A64: pmm alloc smoke FAIL\n"); }
    }
    aarch64_boot_map_selftest(bootctx);
#endif

    if (arch_boot_direct_map_init()) {
        log_err("M1 FATAL reason=runtime-init\n");
        for (;;) arch_cpu_halt();
    }

    aarch64_map_handoff_regions(bootctx);

    kasan_shadow_install(bootctx);

    {
        int rc = arch_vmm_init();
        if (rc) {
            kputs("FATAL: arch_vmm_init rc=-");
            kputu((uint64_t)(-(int64_t)rc));
            kputs("\n");
            for (;;) arch_cpu_halt();
        }
    }

    aarch64_boot_fb_init(bootctx);
    if (aarch64_page_table_probe_prepare()) {
        log_err("M1 FATAL reason=probe\n");
        for (;;) arch_cpu_halt();
    }
}

#if defined(OS01_SELFTEST)
__attribute__((noinline))
static void aarch64_sync_fault_inner(void)
{
    uint64_t probed;
    __asm__ __volatile__(
        ".globl aarch64_sync_fault_probe_pc\n\t"
        "aarch64_sync_fault_probe_pc:\n\t"
        "ldr %0, [%2]\n\t"
        : "=r"(probed)
        : "m"(*(volatile uint64_t *)(uintptr_t)AARCH64_PT_SELFTEST_VA),
          "r"((uint64_t)(uintptr_t)AARCH64_PT_SELFTEST_VA)
        : "memory");
    (void)probed;
    __asm__ __volatile__("" ::: "memory");
}

__attribute__((noinline))
static void aarch64_sync_fault_middle(void)
{
    aarch64_sync_fault_inner();
    __asm__ __volatile__("" ::: "memory");
}

__attribute__((noinline))
static void aarch64_sync_fault_outer(void)
{
    aarch64_sync_fault_middle();
    __asm__ __volatile__("" ::: "memory");
}
#endif

void arch_pre_subsys_selftest(const struct boot_context *bootctx)
{
    (void)bootctx;
#if defined(OS01_SELFTEST)
    {
        selftest_begin_run(arch_selftest_expected_late());
        (void)selftest_run_all();
    }
#endif

#if defined(OS01_SELFTEST)
    if (KTEST_FAILPOINT("aarch64.sync_fault")) {
        uint64_t ttbr_raw = aarch64_read_ttbr1();
        if ((ttbr_raw & ~AARCH64_TTBR_ALLOWED_MASK) != 0) {
            kputs("[aarch64-sync-test] precondition FAIL: ttbr_raw has disallowed bits\n");
            for (;;) arch_cpu_halt();
        }
        uint64_t ttbr_pa = ttbr_raw & AARCH64_TTBR_BASE_MASK;
        if (ttbr_pa == 0
            || (ttbr_pa & (PAGE_4K_SIZE - 1)) != 0
            || ttbr_pa >= (UINT64_C(1) << 40)) {
            kputs("[aarch64-sync-test] precondition FAIL: ttbr_pa invalid\n");
            for (;;) arch_cpu_halt();
        }
        uint64_t *root = (uint64_t *)(uintptr_t)(ttbr_pa + ARCH_PAGE_OFFSET);
        uint64_t pa_q = 0;
        uint32_t perm_q = 0;
        int rc = aarch64_pt_query_4k(root, AARCH64_PT_SELFTEST_VA,
                                     &pa_q, &perm_q);
        if (rc != AARCH64_PT_ENOENT) {
            kputs("[aarch64-sync-test] precondition FAIL: VA not absent\n");
            for (;;) arch_cpu_halt();
        }
        kputs("[aarch64-sync-test] armed\n");
        aarch64_sync_fault_outer();
        kputs("[aarch64-sync-test] returned\n");
        for (;;) arch_cpu_halt();
    }
#endif
#if defined(OS01_SELFTEST)
    if (KTEST_FAILPOINT("aarch64.exception_trace.read")) {
        extern void aarch64_exception_trace_read_run(void);
        aarch64_exception_trace_read_run();
    } else if (KTEST_FAILPOINT("aarch64.exception_trace.bad_fp")) {
        extern void aarch64_exception_trace_bad_fp_run(void);
        aarch64_exception_trace_bad_fp_run();
    }
#endif
}

static struct boot_context s_hi_bootctx;
static uint8_t s_hi_boot_ext[4096] __attribute__((aligned(16)));

const struct boot_context *aarch64_hi_bootctx(const struct boot_context *ctx)
{
    if (!ctx)
        return NULL;
    if ((uintptr_t)ctx >= UINT64_C(0xffff000000000000))
        return ctx;
    const struct boot_context *ctx_hi = (const struct boot_context *)Phy_To_Virt(ctx);
#if OS01_SELFTEST
    s_raw_bootctx_pa = (uint64_t)(uintptr_t)ctx;
    s_raw_boot_ext_pa = ((ctx_hi->flags & BOOT_CONTEXT_HAS_EXT) != 0U &&
                         ctx_hi->ext.phys < UINT64_C(0xffff000000000000))
        ? ctx_hi->ext.phys : 0ULL;
#endif
    s_hi_bootctx = *ctx_hi;
    if ((s_hi_bootctx.flags & BOOT_CONTEXT_HAS_EXT) != 0U &&
        s_hi_bootctx.ext.phys != 0ULL &&
        s_hi_bootctx.ext.size > 0U &&
        s_hi_bootctx.ext.size <= sizeof(s_hi_boot_ext)) {
        const void *ext_hi = (s_hi_bootctx.ext.phys < UINT64_C(0xffff000000000000))
            ? (const void *)Phy_To_Virt(s_hi_bootctx.ext.phys)
            : (const void *)(uintptr_t)s_hi_bootctx.ext.phys;
        memcpy(s_hi_boot_ext, ext_hi, s_hi_bootctx.ext.size);
        s_hi_bootctx.ext.phys = (uint64_t)(uintptr_t)s_hi_boot_ext;
    }
    return &s_hi_bootctx;
}

const struct boot_context *arch_boot_context_virt(const struct boot_context *bootctx)
{
    return aarch64_hi_bootctx(bootctx);
}

static struct aarch64_boot_mmio_ctx s_runtime_mmio_ctx;
static bool s_runtime_mmio_ready;

int arch_mmio_map(uint64_t phys, uint64_t length, void **out_virt)
{
    if (!out_virt) {
        return -EINVAL;
    }
    *out_virt = NULL;
    if (length == 0ULL || phys > UINT64_MAX - length) {
        return -EINVAL;
    }
    if (!s_runtime_mmio_ready) {
        return -ENODEV;
    }
    int rc = aarch64_boot_mmio_map(&s_runtime_mmio_ctx, phys, length);
    if (rc != 0) {
        return rc;
    }
    *out_virt = (void *)(uintptr_t)(ARCH_PAGE_OFFSET + phys);
    return 0;
}

void arch_mmio_unmap(void *virt, uint64_t length)
{
    (void)virt;
    (void)length;
}

void arch_boot_controllers(const struct boot_context *bootctx)
{
    bootctx = aarch64_hi_bootctx(bootctx);
    s_runtime_mmio_ready = (aarch64_boot_mmio_ctx_init(bootctx, &s_runtime_mmio_ctx) == 0);
    dtb_init(bootctx);
    pl011_init();
    /* Safely quiesce firmware-armed ARM SBSA Generic Watchdog (e.g. Orange Pi
     * 6 Plus GTDT Type 1 @ 0x16003000) before long bring-up phases. */
    {
        uint64_t wdt_ctrl = dtb_wdt_control_base();
        if (wdt_ctrl != 0ULL) {
            void *wdt_va = NULL;
            if (arch_mmio_map(wdt_ctrl, 0x1000ULL, &wdt_va) == 0 && wdt_va != NULL) {
                volatile uint32_t *wcs = (volatile uint32_t *)wdt_va;
                uint32_t val = *wcs;
                if ((val & 1U) != 0U) {
                    *wcs = val & ~1U;
                    __asm__ __volatile__("dsb sy\n\tisb" ::: "memory");
                    log_info("[wdt] disabled ARM SBSA generic watchdog @ %lx\n",
                             (unsigned long)wdt_ctrl);
                }
            } else {
                log_warn("[wdt] failed to map SBSA watchdog control @ %lx\n",
                         (unsigned long)wdt_ctrl);
            }
        }
    }
    /* Quiesce SMMUv3 (if any) before PCIe/usb controllers programming or
     * DMA can start: firmware may leave a SMMUv3 event IRQ armed. */
    (void)aarch64_smmuv3_prepare(bootctx);
    {
        int vio_rc = aarch64_virtio_mmio_prepare(bootctx);
        if (vio_rc != 0) {
            log_err("FATAL: virtio-mmio map failed rc=%d\n", vio_rc);
            for (;;) arch_cpu_halt();
        }
    }
    if (aarch64_pcie_prepare(bootctx) == DEVICE_UNSAFE) {
        log_err("FATAL: aarch64_pcie_prepare unsafe BAR state\n");
        for (;;) arch_cpu_halt();
    }
    aarch64_console_detect_mode(bootctx);
    aarch64_rp1_pcie_prepare(bootctx);
    (void)aarch64_rp1_xhci_prepare(bootctx);
    (void)aarch64_rp1_eth_prepare(bootctx);
    (void)aarch64_thermal_prepare(bootctx);
    (void)aarch64_q8b_xhci_prepare(bootctx);
    (void)aarch64_sky1_xhci_prepare(bootctx);
    (void)aarch64_q8b_sdhci_prepare(bootctx);
    (void)aarch64_q8b_fan_prepare(bootctx);
    (void)aarch64_rpi5_fb_prepare(bootctx);
    aarch64_rtc_prepare(bootctx);
    if ((bootctx->flags & BOOT_CONTEXT_HAS_EARLY_MMIO) != 0u &&
        bootctx->early_mmio.reserved != 0u) {
        aarch64_shootdown_probe_set_scratch_pa(
            (uint64_t)bootctx->early_mmio.reserved << 21);
    }
    __asm__ __volatile__("msr daifclr, #4\n\tisb" ::: "memory");
#if defined(OS01_SELFTEST)
    {
        extern void aarch64_serror_test_record_daif(uint32_t cpu_id, uint64_t daif);
        uint64_t daif = 0;
        __asm__ __volatile__("mrs %0, daif" : "=r"(daif));
        aarch64_serror_test_record_daif(0, daif);
    }
#endif
    log_info("OS01 aarch64 uefi handoff ok\n");
    log_info("OS01 aarch64 phase1 boot ok\n");
    /* Task 11 (spec §3.4.3 point 1): topology and controller admission are
     * complete after dtb_init(); ready the logical-CPU -> MPIDR/redistributor
     * table and the dynamic IAR evidence storage BEFORE gic_init().  This is
     * also the GICv2 > 8 fail-closed point, before any CPU_ON can be issued. */
    if (gic_prepare_targets(dtb_cpu_count()) != 0) {
        log_err("[gic] FATAL: target preparation rejected candidate cpus=");
        kputu(dtb_cpu_count());
        kputs("\n");
        for (;;) arch_cpu_halt();
    }
    gic_init();
    if (gic_is_v3()) {
        if (gicv3_lpi_init() == 0) {
            (void)gicv3_its_init(bootctx);
        }
    }

    extern void arch_register_subsys(void);
    arch_register_subsys();
    boot4_test_register();
    subsys_init_phase(SUBSYS_PHASE_CONTROLLERS);
}

void arch_boot_percpu(void)
{
    extern void percpu_init(uint32_t cpu, uint32_t apic_id);
    uint32_t mpidr_bsp;
    __asm__ __volatile__("mrs %0, mpidr_el1" : "=r"(mpidr_bsp));
    /* The candidate topology was admitted by the controller stage
     * (gic_prepare_targets fail-closes GICv2 > 8 and rejects aliasing
     * Aff0 >= 16 for GICv3), so the runtime capacity is exactly the
     * discovered count (spec §4 P4 row). */
    if (dtb_cpu_count() == 0u)
        arch_early_panic("SMP: discovered CPU count is zero\n");
    if (percpu_alloc_table(dtb_cpu_count()) != 0)
        arch_early_panic("SMP: failed to allocate percpu_data\n");
    /* percpu_alloc_table() already installed the BSP GS/TPIDR base at
     * the table switch — no second install here (BOOT-2 single-install
     * contract, same as the x86 side). */
    /* BOOT-1: percpu_init only PREPARES data (online stays 0); this
     * release store is the BSP's explicit runtime online publication —
     * the single BSP publication point (spec §5.1).  APs publish their
     * own online in secondary_idle before their boot ACK. */
    percpu_init(0, mpidr_bsp);
    aarch64_cpu_capacity_record_self(0);
    __atomic_store_n(&percpu_data[0].online, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&num_cpus, dtb_cpu_count(), __ATOMIC_RELEASE);
    {
        extern int sched_init_bsp_cpumask(uint32_t ncpus);
        extern int tlb_shootdown_init(uint32_t ncpus);
        extern int aarch64_mm_quiesce_init(uint32_t ncpus);
        extern int sched_balance_init(uint32_t ncpus);
        extern int ap_work_init(uint32_t ncpus);
        extern int aarch64_uaccess_init(uint32_t ncpus);
        extern int aarch64_user_vm_percpu_init(uint32_t ncpus);
        if (sched_init_bsp_cpumask(num_cpus) != 0)
            arch_early_panic("SMP: failed to allocate BSP cpumask\n");
        if (tlb_shootdown_init(num_cpus) != 0)
            arch_early_panic("SMP: failed to allocate TLB shootdown buffers\n");
        if (aarch64_mm_quiesce_init(num_cpus) != 0)
            arch_early_panic("SMP: failed to allocate mm quiesce buffers\n");
        /* §3.3.2: grow the published-root registry (the M1 root from
         * arch_boot_direct_map_init sits in the early table) before any
         * AP can publish a root. */
        if (aarch64_pt_registry_init(num_cpus) != 0)
            arch_early_panic("SMP: failed to grow the PT root registry\n");
        /* P3 §3.3.1: per-CPU tables for the approved count — all must
         * be ready before the first AP starts. */
        if (ap_work_init(num_cpus) != 0)
            arch_early_panic("SMP: failed to allocate AP work slots\n");
        if (aarch64_uaccess_init(num_cpus) != 0)
            arch_early_panic("SMP: failed to allocate uaccess windows\n");
        if (aarch64_user_vm_percpu_init(num_cpus) != 0)
            arch_early_panic("SMP: failed to allocate user-vm IRQ state\n");
        if (sched_balance_init(num_cpus) != 0)
            arch_early_panic("SMP: failed to allocate balance buffers\n");
    }
    smp_starting_enter();
}

void arch_boot_devices(const struct boot_context *bootctx)
{
    (void)bootctx;
    extern void softirq_init(void);
    softirq_init();

    subsys_init_phase(SUBSYS_PHASE_TIME);
    subsys_init_phase(SUBSYS_PHASE_DEVICE_IRQ);
    subsys_init_phase(SUBSYS_PHASE_STORAGE);
}

static int aarch64_usb_host_init(void)
{
    return 0;
}

static const char *const aarch64_usb_host_requires[] = {
    "device-boot", "rp1-xhci", "q8b-xhci", "sky1-xhci", "virtio-blk"
};

static int aarch64_usb_host_register(void)
{
    return register_subsys_deps("usb-host", aarch64_usb_host_init,
                                SUBSYS_PHASE_STORAGE, SUBSYS_FLAG_OPTIONAL,
                                aarch64_usb_host_requires,
                                (unsigned)(sizeof(aarch64_usb_host_requires) /
                                           sizeof(aarch64_usb_host_requires[0])));
}
SUBSYS_INITCALL(aarch64_usb_host_register);

void arch_boot_smp_prepare(void)
{
    /* N/A for AArch64: BSP timer/IRQ/accounting are initialized post-SMP */
}

/* arch_boot_aps() is the unified kernel/core/smp.c orchestrator since
 * the SMP boot unification (spec 2026-11-19); the aarch64 backend
 * implements the arch/smp.h strong overrides in smp/smp.c.  The NO_ACK
 * fault (aarch64.smp.no_ack) is a stage-8 Fail-Closed stop
 * now — no runtime-qualification observation survives it. */

void arch_boot_runtime(void)
{
    if (clocksource_active) {
        kputs("[clocksource] active=true\n");
        kputs("[clocksource] freq=");
        kputu(clocksource_freq_hz());
        kputs("\n");
        kputs("[clocksource] mult=");
        kputu((uint64_t)clocksource_mult);
        kputs(" shift=");
        kputu((uint64_t)clocksource_shift);
        kputs("\n");
    }

    if (!arch_tick_start()) {
        log_err("[smp] FATAL: BSP timer initialization failed\n");
        for (;;) arch_cpu_halt();
    }
    /* Single-CPU boot: the SKIP line is a pure print — emit it BEFORE the
     * SPI selftest arms and IRQs come up, so the harness-injected RX byte
     * (which pends until [IRQ] enabled and prints its handled line right
     * after) can never interleave mid-line with this kputs. */
    bool shootdown_skip = dtb_cpu_count() < 2;
    if (shootdown_skip)
        kputs("SHOOTDOWN-PROBE: SKIP (single-CPU boot)\n");

#if OS01_SELFTEST
    gic_spi_test_init();
#endif
    log_info("[IRQ] enabled (DAIF.IRQ cleared)\n");
    arch_local_irq_enable();
    __asm__ __volatile__("isb" ::: "memory");
    ipi_ready_publish_and_count(0);

    if (!shootdown_skip) {
        aarch64_shootdown_probe();
    }
}

#if defined(OS01_SELFTEST)
/* The SERROR diagnostic deliberately exercises exactly the BSP and the
 * first AP (the post-check reads samples 0 and 1).  Its per-CPU sample
 * storage is therefore bounded by the DIAGNOSTIC's fixed participation
 * set, not by a compile-time global CPU capacity. */
#define A64_SERROR_SAMPLE_CPUS 2u
static volatile uint64_t serror_daif_sample[A64_SERROR_SAMPLE_CPUS];
static volatile uint32_t serror_daif_valid[A64_SERROR_SAMPLE_CPUS];

void aarch64_serror_test_record_daif(uint32_t cpu_id, uint64_t daif)
{
    if (cpu_id >= A64_SERROR_SAMPLE_CPUS) return;
    serror_daif_sample[cpu_id] = daif;
    __atomic_store_n(&serror_daif_valid[cpu_id], 1u, __ATOMIC_RELEASE);
}

void aarch64_serror_test_on_returned(void)
{
    kputs("[aarch64-serror-test] returned\n");
}

static void serror_put_hex64(uint64_t v)
{
    char buf[17];
    for (int i = 0; i < 16; i++) {
        unsigned n = (unsigned)((v >> (60 - i * 4)) & 0xfu);
        buf[i] = (char)(n < 10 ? '0' + n : 'a' + (n - 10));
    }
    buf[16] = '\0';
    kputs(buf);
}

extern _Noreturn void aarch64_serror_test_enter(uint64_t slot, uint64_t spsr,
                                                uint64_t test_sp_el0);
#endif

void arch_post_smp_selftest(void)
{
#ifdef CONFIG_KERNEL_LOCKDEP
    (void)lockdep_run_boot_selftest();
#endif
#if defined(OS01_SELFTEST)
    {
        const char *origin = NULL;
        uint64_t slot = 0u;
        uint64_t spsr = 0u;
        if (KTEST_FAILPOINT("aarch64.serror.el1t")) {
            origin = "el1t";
            slot = 0x180u;
            spsr = 0x244u;
        } else if (KTEST_FAILPOINT("aarch64.serror.el1h")) {
            origin = "el1h";
            slot = 0x380u;
            spsr = 0x245u;
        } else if (KTEST_FAILPOINT("aarch64.serror.el0t")) {
            origin = "el0t";
            slot = 0x580u;
            spsr = 0x240u;
        }
        if (origin != NULL) {
            if (dtb_cpu_count() < 2 ||
                __atomic_load_n(&percpu_data[1].online, __ATOMIC_ACQUIRE) == 0) {
                kputs("[aarch64-serror-test] FAIL ap not online\n");
                for (;;) arch_cpu_halt();
            }
            if (__atomic_load_n(&serror_daif_valid[0], __ATOMIC_ACQUIRE) == 0 ||
                __atomic_load_n(&serror_daif_valid[1], __ATOMIC_ACQUIRE) == 0) {
                kputs("[aarch64-serror-test] FAIL missing daif sample\n");
                for (;;) arch_cpu_halt();
            }
            for (uint32_t c = 0; c < 2u; c++) {
                uint64_t d = serror_daif_sample[c];
                uint32_t a = (uint32_t)((d >> 8) & 1u);
                uint32_t i = (uint32_t)((d >> 7) & 1u);
                kputs("[aarch64-serror-test] daif cpu=");
                kputu(c);
                kputs(" a=");
                kputu(a);
                kputs(" i=");
                kputu(i);
                kputs("\n");
            }
            uint64_t mpidr = 0;
            __asm__ __volatile__("mrs %0, mpidr_el1" : "=r"(mpidr));
            kputs("[aarch64-serror-test] armed origin=");
            kputs(origin);
            kputs(" mpidr=0x");
            serror_put_hex64(mpidr);
            kputs("\n");
            aarch64_serror_test_enter(slot, spsr, 0u);
        }
    }
#endif
#if AARCH64_EL0_TEST
    extern int test_aarch64_el0_irq(void);
    extern int test_aarch64_el0_preempt(void);
    selftest_record_late("aarch64_el0_irq", test_aarch64_el0_irq());
    selftest_record_late("aarch64_el0_preempt", test_aarch64_el0_preempt());
#endif
#if OS01_SELFTEST
    {
        extern int test_aarch64_page_table_multicore_run(void);
        (void)test_aarch64_page_table_multicore_run();
    }
#endif

    {
        uint64_t mmfr2 = 0;
        __asm__ __volatile__("mrs %0, ID_AA64MMFR2_EL1" : "=r"(mmfr2));
        kputs("[aarch64] ID_AA64MMFR2_EL1.BBM = ");
        kputu((mmfr2 >> 20) & 0xFUL);
        kputs("\n");
    }

#if OS01_SELFTEST
    kputs("[gic] dispatch ready\n");
    gic_clobber_probe();
    gic_unexpected_probe();
    gic_ipi_test(dtb_cpu_count());
#endif
}

#if OS01_HAS_VFS
/* /dev/mem — the device-memory mapping marker device (M4-remaining
 * device mmap): open(2) on it yields the FD_DEV file the user-VM
 * mmap policy recognizes; reads and writes are refused (the window is
 * mapped, not read). */
static int mem_read(struct vfs_node *n __attribute__((unused)),
                    uint64_t off __attribute__((unused)),
                    uint64_t size, void *buf)
{
    (void)size;
    (void)buf;
    return -EIO;
}

static int mem_write(struct vfs_node *n __attribute__((unused)),
                     uint64_t off __attribute__((unused)),
                     uint64_t size, void *buf)
{
    (void)size;
    (void)buf;
    return -EIO;
}

static const struct devfs_ops mem_dev_ops = {
    .read  = mem_read,
    .write = mem_write,
};

static const void *aarch64_boot_ext_virt(const struct boot_context *bootctx)
{
    if (!bootctx || !(bootctx->flags & BOOT_CONTEXT_HAS_EXT) || !bootctx->ext.phys)
        return NULL;
    uint64_t ext_va = bootctx->ext.phys;
    if (ext_va < UINT64_C(0xffff000000000000))
        ext_va = (uint64_t)(uintptr_t)Phy_To_Virt(ext_va);
    return (const void *)(uintptr_t)ext_va;
}

int arch_boot_ext_check_required(const struct boot_context *bootctx)
{
    const void *ext_base = aarch64_boot_ext_virt(bootctx);
    int rc = aarch64_boot_ext_check_required_at(bootctx, ext_base);
    if (rc == BOOT_EXT_OK)
        return 0;
    return (rc == BOOT_EXT_ERR_UNSUPPORTED) ? -ENOTSUP : -EINVAL;
}

int arch_boot_disk_profile_id(const struct boot_context *bootctx,
                              uint32_t *profile_id_out)
{
    const void *ext_base = aarch64_boot_ext_virt(bootctx);
    int rc = aarch64_boot_disk_profile_id_from_ctx(bootctx, ext_base,
                                                   profile_id_out);
    return (rc == BOOT_EXT_OK) ? 0 : -EINVAL;
}

int arch_boot_device_nodes(void)
{
    int rc = devfs_register_chrdev("mem", NULL, &mem_dev_ops);
    if (rc < 0)
        return rc;
    keyboard_input_init();
    rc = devfs_register_chrdev("keyboard", NULL, &keyboard_ops);
    if (rc != 0 && rc != -EEXIST)
        log_warn("[keyboard] devfs_register_chrdev(\"keyboard\") failed (%d)\n", rc);
    mouse_input_init();
    rc = devfs_register_chrdev("mouse", NULL, &mouse_ops);
    if (rc != 0 && rc != -EEXIST)
        log_warn("[mouse] devfs_register_chrdev(\"mouse\") failed (%d)\n", rc);
    if (Pos.FB_addr) {
        if (devfs_register_chrdev("fb", NULL, &fb_ops) < 0)
            log_warn("[fb] devfs_register_chrdev(\"fb\") failed\n");
        if (devfs_register_chrdev("gfx0", NULL, &gfx_ops) == 0)
            gfx_init();
        else
            log_warn("[gfx] devfs_register_chrdev(\"gfx0\") failed\n");
    }
    return 0;
}
#endif

void arch_start_kernel_idle(void)
{
    arch_local_irq_disable();
    aarch64_ap_sched_prepare();
    arch_aarch64_prepare_bsp_handoff();
    aarch64_bsp_stack_enter((uint64_t)&init_task_union + STACK_SIZE - 16);
    for (;;) arch_cpu_halt();
}
