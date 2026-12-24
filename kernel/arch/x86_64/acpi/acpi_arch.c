#include <acpi/acpi_core.h>
#include <acpi/acpi_iova.h>
#include <arch/spinlock.h>
#include <arch/x86_64/boot.h>
#include <arch/x86_64/mmu.h>
#include <arch/x86_64/port_io.h>
#include <arch/x86_64/pte.h>
#include <arch/x86_64/vmm.h>
#include <intr/interrupt.h>
#include <kasan/kasan.h>
#include <memory/memory.h>
#include <memory/pmm.h>
#include <memory/vmm.h>
#include <percpu/percpu.h>
#include <errno.h>

#include <uacpi/kernel_api.h>

/*
 * Dedicated 64 MiB VA window inside PGD[256] at PUD[448] (448 GiB above
 * ARCH_PAGE_OFFSET). Because kernel_map[256] is populated during vmm_init()
 * and copied verbatim into every user process PGD on fork/exec, installing
 * 4 KiB PTEs under PUD[448] is automatically visible across all address
 * spaces (kernel threads and user syscalls alike) without ever splitting
 * 2 MiB HHDM huge pages.
 */
#define X86_ACPI_IOVA_BASE UINT64_C(0xffff807000000000)

static bool       s_x86_iova_ready;
static spinlock_T s_x86_acpi_pt_lock;

static void x86_acpi_ensure_iova_init(void)
{
    if (!s_x86_iova_ready) {
        spin_init(&s_x86_acpi_pt_lock);
        acpi_iova_init(X86_ACPI_IOVA_BASE);
        s_x86_iova_ready = true;
    }
}

static int x86_acpi_map_4k(uint64_t pa, uint64_t va, uint64_t pte_flags)
{
    size_t l0 = (size_t)(va >> PAGE_PGD_SHIFT) & 0x1ffu;
    size_t l1 = (size_t)(va >> PAGE_1G_SHIFT)  & 0x1ffu;
    size_t l2 = (size_t)(va >> PAGE_2M_SHIFT)  & 0x1ffu;
    size_t l3 = (size_t)(va >> PAGE_4K_SHIFT)  & 0x1ffu;

    int rc = kasan_shadow_prepare(va, PAGE_4K_SIZE);
    if (rc != 0)
        return rc;

    unsigned long irq_flags = spin_lock_irqsave(&s_x86_acpi_pt_lock);

    uint64_t pud_pa = 0;
    uint64_t pmd_pa = 0;
    uint64_t pte_pa = 0;

    rc = vmm_get_next_level_checked(kernel_map, l0, PAGE_KERNEL_PGD, &pud_pa);
    if (rc != 0)
        goto out;
    uint64_t *pud = (uint64_t *)Phy_To_Virt(pud_pa);

    rc = vmm_get_next_level_checked(pud, l1, PAGE_KERNEL_PUD, &pmd_pa);
    if (rc != 0)
        goto out;
    uint64_t *pmd = (uint64_t *)Phy_To_Virt(pmd_pa);

    if (pmd[l2] & PAGE_HUGE) {
        rc = -EEXIST;
        goto out;
    }

    rc = vmm_get_next_level_checked(pmd, l2, PAGE_KERNEL_PUD, &pte_pa);
    if (rc != 0)
        goto out;
    uint64_t *pte_table = (uint64_t *)Phy_To_Virt(pte_pa);

    pte_table[l3] = x86_pte_4k_make(pa, pte_flags);
    arch_flush_tlb_page((uintptr_t)va);
    rc = 0;

out:
    spin_unlock_irqrestore(&s_x86_acpi_pt_lock, irq_flags);
    return rc;
}

static void x86_acpi_unmap_4k(uint64_t va)
{
    size_t l0 = (size_t)(va >> PAGE_PGD_SHIFT) & 0x1ffu;
    size_t l1 = (size_t)(va >> PAGE_1G_SHIFT)  & 0x1ffu;
    size_t l2 = (size_t)(va >> PAGE_2M_SHIFT)  & 0x1ffu;
    size_t l3 = (size_t)(va >> PAGE_4K_SHIFT)  & 0x1ffu;

    unsigned long irq_flags = spin_lock_irqsave(&s_x86_acpi_pt_lock);

    if (!(kernel_map[l0] & PAGE_VALID))
        goto out;
    uint64_t *pud = (uint64_t *)Phy_To_Virt(x86_pte_4k_pa(kernel_map[l0]));

    if (!(pud[l1] & PAGE_VALID))
        goto out;
    uint64_t *pmd = (uint64_t *)Phy_To_Virt(x86_pte_4k_pa(pud[l1]));

    if (!(pmd[l2] & PAGE_VALID) || (pmd[l2] & PAGE_HUGE))
        goto out;
    uint64_t *pte_table = (uint64_t *)Phy_To_Virt(x86_pte_4k_pa(pmd[l2]));

    pte_table[l3] = 0;
    arch_flush_tlb_page((uintptr_t)va);

out:
    spin_unlock_irqrestore(&s_x86_acpi_pt_lock, irq_flags);
}

uint64_t arch_acpi_get_rsdp(void)
{
    return arch_boot_rsdp;
}

void *arch_acpi_map(uint64_t phys_addr, size_t len)
{
    uint64_t phys_base = 0;
    size_t off = 0;
    size_t num_pages = 0;

    if (!kernel_map)
        return UACPI_MAP_FAILED;

    if (!acpi_iova_align_range(phys_addr, len, &phys_base, &off, &num_pages))
        return UACPI_MAP_FAILED;

    x86_acpi_ensure_iova_init();

    uint64_t va_base = acpi_iova_alloc_pages(num_pages);
    if (va_base == 0u)
        return UACPI_MAP_FAILED;

    uint64_t pte_flags = PAGE_KERNEL_PTE | PAGE_CACHE_DISABLE | PAGE_WRITE_THROUGH;
    for (size_t i = 0; i < num_pages; i++) {
        uint64_t pa = phys_base + (uint64_t)i * ACPI_IOVA_PAGE_SIZE;
        uint64_t va = va_base + (uint64_t)i * ACPI_IOVA_PAGE_SIZE;
        if (x86_acpi_map_4k(pa, va, pte_flags) != 0) {
            for (size_t j = 0; j < i; j++) {
                uint64_t undo_va = va_base + (uint64_t)j * ACPI_IOVA_PAGE_SIZE;
                x86_acpi_unmap_4k(undo_va);
            }
            (void)acpi_iova_free_pages(va_base, num_pages);
            return UACPI_MAP_FAILED;
        }
    }

    return (void *)(uintptr_t)(va_base + (uint64_t)off);
}

void arch_acpi_unmap(void *virt_addr, size_t len)
{
    if (!virt_addr || virt_addr == UACPI_MAP_FAILED || len == 0 || !kernel_map)
        return;

    uint64_t va_base = 0;
    size_t off = 0;
    size_t num_pages = 0;

    if (!acpi_iova_align_range((uint64_t)(uintptr_t)virt_addr, len,
                               &va_base, &off, &num_pages))
        return;

    if (!acpi_iova_contains(va_base, num_pages))
        return;

    for (size_t i = 0; i < num_pages; i++) {
        uint64_t va = va_base + (uint64_t)i * ACPI_IOVA_PAGE_SIZE;
        x86_acpi_unmap_4k(va);
    }

    if (num_cpus > 1)
        tlb_shootdown();

    (void)acpi_iova_free_pages(va_base, num_pages);
}

int arch_acpi_io_read8(uint16_t port, uint8_t *out)
{
    if (!out)
        return -EINVAL;
    *out = arch_inb(port);
    return 0;
}

int arch_acpi_io_read16(uint16_t port, uint16_t *out)
{
    if (!out)
        return -EINVAL;
    *out = arch_inw(port);
    return 0;
}

int arch_acpi_io_read32(uint16_t port, uint32_t *out)
{
    if (!out)
        return -EINVAL;
    *out = arch_ind(port);
    return 0;
}

int arch_acpi_io_write8(uint16_t port, uint8_t value)
{
    arch_outb(port, value);
    return 0;
}

int arch_acpi_io_write16(uint16_t port, uint16_t value)
{
    arch_outw(port, value);
    return 0;
}

int arch_acpi_io_write32(uint16_t port, uint32_t value)
{
    arch_outd(port, value);
    return 0;
}

/*
 * Single-owner ACPI IRQ bridge (AML-2). AML-4 upgrades irq_desc_t to
 * IRQF_SHARED action chains and expands MAX_GSI to 64.
 */
typedef struct x86_acpi_irq_binding {
    arch_acpi_irq_trampoline_t trampoline;
    void                      *slot;
    bool                       in_use;
} x86_acpi_irq_binding_t;

static x86_acpi_irq_binding_t s_x86_acpi_irqs[MAX_GSI];

static void x86_acpi_irq_dispatch(uint64_t nr, uint64_t parameter,
                                  pt_regs_t *regs)
{
    (void)nr;
    (void)regs;
    uint32_t gsi = (uint32_t)parameter;
    if (gsi >= MAX_GSI)
        return;

    arch_acpi_irq_trampoline_t fn =
        __atomic_load_n(&s_x86_acpi_irqs[gsi].trampoline, __ATOMIC_ACQUIRE);
    void *slot = __atomic_load_n(&s_x86_acpi_irqs[gsi].slot, __ATOMIC_ACQUIRE);
    if (fn && slot)
        fn(slot);
}

int arch_acpi_irq_install(uint32_t gsi, arch_acpi_irq_trampoline_t trampoline,
                          void *slot)
{
    if (gsi >= MAX_GSI || !trampoline || !slot)
        return -EINVAL;

    irq_desc_t *desc = irq_desc_for_gsi(gsi);
    if (!desc)
        return -ENOENT;
    if (desc->handler != NULL || s_x86_acpi_irqs[gsi].in_use)
        return -EBUSY;

    s_x86_acpi_irqs[gsi].slot = slot;
    __atomic_store_n(&s_x86_acpi_irqs[gsi].trampoline, trampoline,
                     __ATOMIC_RELEASE);
    s_x86_acpi_irqs[gsi].in_use = true;

    int32_t rc = register_irq(gsi, NULL, x86_acpi_irq_dispatch,
                              (uint64_t)gsi, IRQF_TRIGGER_LEVEL, "acpi_sci");
    if (rc != 1) {
        __atomic_store_n(&s_x86_acpi_irqs[gsi].trampoline, NULL,
                         __ATOMIC_RELEASE);
        s_x86_acpi_irqs[gsi].slot = NULL;
        s_x86_acpi_irqs[gsi].in_use = false;
        return (rc < 0) ? (int)rc : -EIO;
    }

    return 0;
}

int arch_acpi_irq_uninstall(uint32_t gsi)
{
    if (gsi >= MAX_GSI || !s_x86_acpi_irqs[gsi].in_use)
        return -ENOENT;

    (void)unregister_irq(gsi);
    __atomic_store_n(&s_x86_acpi_irqs[gsi].trampoline, NULL, __ATOMIC_RELEASE);
    s_x86_acpi_irqs[gsi].slot = NULL;
    s_x86_acpi_irqs[gsi].in_use = false;
    return 0;
}
