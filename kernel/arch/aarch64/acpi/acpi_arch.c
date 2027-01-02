#include <acpi/acpi_core.h>
#include <acpi/acpi_map.h>
#include <arch/aarch64/mmu.h>
#include <arch/aarch64/ram.h>
#include <arch/aarch64/vmm_backend.h>
#include <errno.h>

#include <uacpi/kernel_api.h>

/*
 * Dedicated 64 MiB VA window outside AARCH64_PAGE_OFFSET direct map, following
 * AARCH64_FB_VIRT_BASE (0xffff900000000000) and AARCH64_CMD_DB_VIRT_BASE
 * (0xffff910000000000).
 */
#define AARCH64_ACPI_IOVA_BASE       UINT64_C(0xffff920000000000)
#define AARCH64_ACPI_HANDOFF_MAX_LEN UINT64_C(0x400000) /* 4 MiB */

static uint64_t s_aarch64_boot_rsdp;

/*
 * Return true when [phys_base, phys_base + span) lies in normal RAM or the
 * UEFI-relocated ACPI table buffer (mapped Normal WB so unaligned table/AML
 * loads never fault), and false for MMIO ranges (mapped Device-nGnRnE).
 */
static bool a64_phys_is_normal_memory(uint64_t phys_base, size_t num_pages)
{
    uint64_t span = (uint64_t)num_pages * ACPI_IOVA_PAGE_SIZE;
    if (phys_base > UINT64_MAX - span)
        return false;
    uint64_t phys_end = phys_base + span;

    if (s_aarch64_boot_rsdp != 0u) {
        uint64_t hbase = s_aarch64_boot_rsdp & ~(ACPI_IOVA_PAGE_SIZE - 1u);
        uint64_t hend = (hbase <= UINT64_MAX - AARCH64_ACPI_HANDOFF_MAX_LEN)
                            ? (hbase + AARCH64_ACPI_HANDOFF_MAX_LEN)
                            : UINT64_MAX;
        if (phys_base >= hbase && phys_end <= hend)
            return true;
    }

    const struct aarch64_ram_map *rm = aarch64_ram_map_get();
    if (rm) {
        for (uint32_t i = 0u; i < rm->count && i < AARCH64_RAM_MAX_RANGES; i++) {
            if (phys_base >= rm->ranges[i].start &&
                phys_end <= rm->ranges[i].end)
                return true;
        }
    }

    return false;
}

void aarch64_acpi_set_rsdp(uint64_t rsdp_phys)
{
    s_aarch64_boot_rsdp = rsdp_phys;
}

uint64_t arch_acpi_get_rsdp(void)
{
    return s_aarch64_boot_rsdp;
}

/*
 * arch_vmm_map_4k_new() / arch_vmm_unmap_4k() on kernel_map acquire their own
 * page-table lock and issue SMP TLB shootdowns that require IRQs enabled, so
 * do not hold an irqsave spinlock across them; acpi_iova_* already serializes
 * disjoint VA range allocation (the neutral map layer holds no lock here).
 */
static uint64_t a64_acpi_pte_flags_for_range(uint64_t phys_base,
                                             size_t   num_pages)
{
    return a64_phys_is_normal_memory(phys_base, num_pages)
               ? (uint64_t)(VM_KERNEL_RW | VM_NO_EXEC)
               : (uint64_t)VM_DEVICE;
}

static int a64_acpi_map_page(uint64_t phys, uint64_t virt, uint64_t flags)
{
    return arch_vmm_map_4k_new(kernel_map, phys, virt, (uint32_t)flags);
}

static void a64_acpi_unmap_page(uint64_t virt)
{
    (void)arch_vmm_unmap_4k(kernel_map, virt, NULL, NULL);
}

/*
 * DUP-23: shared align/alloc/rollback/free orchestration lives in
 * kernel/acpi/acpi_map.c; arch_vmm_unmap_4k() broadcasts its own TLB
 * shootdown, so post_unmap_sync stays unset.
 */
static const acpi_map_ops_t s_a64_acpi_map_ops = {
    .iova_base           = AARCH64_ACPI_IOVA_BASE,
    .arch_init           = NULL,
    .pte_flags_for_range = a64_acpi_pte_flags_for_range,
    .map_page            = a64_acpi_map_page,
    .unmap_page          = a64_acpi_unmap_page,
    .post_unmap_sync     = NULL,
};

void *arch_acpi_map(uint64_t phys_addr, size_t len)
{
    if (!kernel_map)
        return UACPI_MAP_FAILED;
    return acpi_map_range(&s_a64_acpi_map_ops, phys_addr, len);
}

void arch_acpi_unmap(void *virt_addr, size_t len)
{
    if (!kernel_map)
        return;
    acpi_unmap_range(&s_a64_acpi_map_ops, virt_addr, len);
}

/*
 * ABS-S19: aarch64 has no legacy I/O port space, so it keeps the neutral
 * -ENOTSUP weak defaults in kernel/acpi/uacpi_osal.c instead of per-width
 * stubs; only the IRQ facade (absent GIC/SCI wiring) remains explicit here.
 */
int arch_acpi_irq_install(uint32_t gsi, arch_acpi_irq_trampoline_t trampoline,
                          void *slot, void **out_handle)
{
    (void)gsi;
    (void)trampoline;
    (void)slot;
    if (out_handle)
        *out_handle = NULL;
    return -ENOTSUP;
}

int arch_acpi_irq_uninstall(uint32_t gsi, void *handle)
{
    (void)gsi;
    (void)handle;
    return -ENOTSUP;
}
