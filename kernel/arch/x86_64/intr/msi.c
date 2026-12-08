/* kernel/arch/x86_64/intr/msi.c — x86_64 LAPIC PCI MSI / MSI-X domain backend */
#include <arch/pci_msi.h>
#include <bus/pci/pci.h>
#include <arch/x86_64/irq_route.h>
#include <arch/x86_64/apic.h>
#include <arch/x86_64/pci.h>
#include <errno.h>
#include <string.h>

#if defined(OS01_HOST_TEST)
#define X86_MSI_LOCK_IRQ(flags)   do { (void)(flags); } while (0)
#define X86_MSI_UNLOCK_IRQ(flags) do { (void)(flags); } while (0)
#else
#include <arch/spinlock.h>
static spinlock_T s_x86_msi_lock = { .lock = 1UL };
#define X86_MSI_LOCK_IRQ(flags)   do { (flags) = spin_lock_irqsave(&s_x86_msi_lock); } while (0)
#define X86_MSI_UNLOCK_IRQ(flags) spin_unlock_irqrestore(&s_x86_msi_lock, (flags))
#endif

struct x86_msi_slot {
    bool               allocated;
    pci_irq_handler_fn handler;
    void              *ctx;
};

static struct x86_msi_slot s_x86_msi_slots[X86_IRQ_ROUTE_EXT_COUNT];

#if defined(OS01_HOST_TEST)
static int     s_test_apic_override = -1;
static uint8_t s_test_bsp_lapic_id = 0;

void x86_msi_set_apic_override_for_test(int ready, uint8_t bsp_id)
{
    s_test_apic_override = ready;
    s_test_bsp_lapic_id = bsp_id;
}
#endif

static bool x86_msi_apic_ready(void)
{
#if defined(OS01_HOST_TEST)
    if (s_test_apic_override >= 0) {
        return s_test_apic_override != 0;
    }
#endif
    return apic_available() != 0;
}

static bool x86_msi_supported(const struct pci_device *pdev)
{
    if (!pdev) {
        return false;
    }
    return x86_msi_apic_ready();
}

static uint64_t x86_msi_doorbell_addr(void)
{
#if defined(OS01_HOST_TEST)
    if (s_test_apic_override >= 0) {
        return 0xFEE00000ULL | ((uint64_t)s_test_bsp_lapic_id << 12);
    }
#endif
    uint32_t bsp_lapic_id = (lapic_read(LAPIC_ID) >> 24) & 0xFFU;
    return 0xFEE00000ULL | ((uint64_t)bsp_lapic_id << 12);
}

static int x86_msi_alloc_vectors(const struct pci_device *pdev,
                                 uint16_t count,
                                 bool contiguous_pow2,
                                 struct pci_msi_vector *out_vecs)
{
    if (!pdev || !out_vecs || count == 0 || count > X86_IRQ_ROUTE_EXT_COUNT) {
        return -EINVAL;
    }
    if (!x86_msi_apic_ready()) {
        return -ENOTSUP;
    }

    uint64_t addr = x86_msi_doorbell_addr();

    if (contiguous_pow2) {
        uint8_t base_vec = 0;
        int rc = x86_ext_vector_alloc(count, true, &base_vec);
        if (rc != 0) {
            return rc;
        }
        uint64_t flags = 0;
        X86_MSI_LOCK_IRQ(flags);
        for (uint16_t i = 0; i < count; i++) {
            uint8_t vec = (uint8_t)(base_vec + i);
            uint32_t idx = (uint32_t)(vec - X86_IRQ_ROUTE_EXT_VEC_FIRST);
            s_x86_msi_slots[idx].allocated = true;
            s_x86_msi_slots[idx].handler = NULL;
            s_x86_msi_slots[idx].ctx = NULL;
            out_vecs[i].arch_irq = vec;
            out_vecs[i].msg.address = addr;
            out_vecs[i].msg.data = vec;
        }
        X86_MSI_UNLOCK_IRQ(flags);
        return 0;
    }

    /* Non-contiguous allocation (MSI-X or single-vector MSI): allocate 1 by 1. */
    uint16_t done = 0;
    for (; done < count; done++) {
        uint8_t vec = 0;
        int rc = x86_ext_vector_alloc(1, false, &vec);
        if (rc != 0) {
            uint64_t flags = 0;
            X86_MSI_LOCK_IRQ(flags);
            for (uint16_t j = 0; j < done; j++) {
                uint8_t v = (uint8_t)out_vecs[j].arch_irq;
                uint32_t idx = (uint32_t)(v - X86_IRQ_ROUTE_EXT_VEC_FIRST);
                s_x86_msi_slots[idx].allocated = false;
                s_x86_msi_slots[idx].handler = NULL;
                s_x86_msi_slots[idx].ctx = NULL;
            }
            X86_MSI_UNLOCK_IRQ(flags);
            for (uint16_t j = 0; j < done; j++) {
                x86_ext_vector_free((uint8_t)out_vecs[j].arch_irq, 1);
                out_vecs[j].arch_irq = 0;
            }
            return rc;
        }
        uint64_t flags = 0;
        X86_MSI_LOCK_IRQ(flags);
        uint32_t idx = (uint32_t)(vec - X86_IRQ_ROUTE_EXT_VEC_FIRST);
        s_x86_msi_slots[idx].allocated = true;
        s_x86_msi_slots[idx].handler = NULL;
        s_x86_msi_slots[idx].ctx = NULL;
        X86_MSI_UNLOCK_IRQ(flags);

        out_vecs[done].arch_irq = vec;
        out_vecs[done].msg.address = addr;
        out_vecs[done].msg.data = vec;
    }

    return 0;
}

static void x86_msi_free_vectors(const struct pci_device *pdev,
                                 struct pci_msi_vector *vecs,
                                 uint16_t count)
{
    (void)pdev;
    if (!vecs || count == 0) {
        return;
    }

    for (uint16_t i = 0; i < count; i++) {
        uint32_t v = vecs[i].arch_irq;
        if (!x86_is_extended_irq_vector(v)) {
            continue;
        }
        uint32_t idx = v - X86_IRQ_ROUTE_EXT_VEC_FIRST;
        uint64_t flags = 0;
        X86_MSI_LOCK_IRQ(flags);
        s_x86_msi_slots[idx].handler = NULL;
        s_x86_msi_slots[idx].ctx = NULL;
        s_x86_msi_slots[idx].allocated = false;
        X86_MSI_UNLOCK_IRQ(flags);

        x86_ext_vector_free((uint8_t)v, 1);
    }
}

static int x86_msi_bind_handler(const struct pci_device *pdev,
                                struct pci_msi_vector *vec,
                                pci_irq_handler_fn handler,
                                void *ctx,
                                const char *name)
{
    (void)pdev;
    (void)name;
    if (!vec || !handler || !x86_is_extended_irq_vector(vec->arch_irq)) {
        return -EINVAL;
    }
    uint32_t idx = vec->arch_irq - X86_IRQ_ROUTE_EXT_VEC_FIRST;
    uint64_t flags = 0;
    X86_MSI_LOCK_IRQ(flags);
    if (!s_x86_msi_slots[idx].allocated) {
        X86_MSI_UNLOCK_IRQ(flags);
        return -EINVAL;
    }
    s_x86_msi_slots[idx].handler = handler;
    s_x86_msi_slots[idx].ctx = ctx;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    X86_MSI_UNLOCK_IRQ(flags);
    return 0;
}

static int x86_msi_unbind_handler(const struct pci_device *pdev,
                                  struct pci_msi_vector *vec)
{
    (void)pdev;
    if (!vec || !x86_is_extended_irq_vector(vec->arch_irq)) {
        return -EINVAL;
    }
    uint32_t idx = vec->arch_irq - X86_IRQ_ROUTE_EXT_VEC_FIRST;
    uint64_t flags = 0;
    X86_MSI_LOCK_IRQ(flags);
    /* Keep slot->allocated = true until free_vectors so late edge MSIs still EOI. */
    s_x86_msi_slots[idx].handler = NULL;
    s_x86_msi_slots[idx].ctx = NULL;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    X86_MSI_UNLOCK_IRQ(flags);
    return 0;
}

static int x86_msi_map_table(const struct pci_device *pdev,
                             uint64_t table_phys,
                             uint64_t table_bytes,
                             void **out_virt)
{
    if (!pdev || !out_virt || table_bytes == 0 || table_phys > UINT64_MAX - table_bytes) {
        return -EINVAL;
    }
#if defined(OS01_HOST_TEST)
    (void)table_phys;
    (void)table_bytes;
    return -ENOTSUP;
#else
    return x86_pci_map_mmio(pdev->domain, table_phys, table_bytes, out_virt);
#endif
}

static void x86_msi_unmap_table(const struct pci_device *pdev,
                                void *virt,
                                uint64_t table_bytes)
{
    /* Shared 2 MiB PMD mappings stay intact across PCI devices. */
    (void)pdev;
    (void)virt;
    (void)table_bytes;
}

bool x86_msi_dispatch(pt_regs_t *regs, uint64_t hwirq)
{
    if (!x86_is_extended_irq_vector(hwirq)) {
        return false;
    }
    uint32_t idx = (uint32_t)(hwirq - X86_IRQ_ROUTE_EXT_VEC_FIRST);

    uint64_t flags = 0;
    X86_MSI_LOCK_IRQ(flags);
    bool allocated = s_x86_msi_slots[idx].allocated;
    pci_irq_handler_fn fn = s_x86_msi_slots[idx].handler;
    void *ctx = s_x86_msi_slots[idx].ctx;
    X86_MSI_UNLOCK_IRQ(flags);

    if (!allocated) {
        return false;
    }

    if (fn != NULL) {
        fn((uint32_t)hwirq, ctx, regs);
    }

    /* Always EOI allocated MSI vectors even if handler is NULL (in-flight edge MSI). */
    lapic_eoi();
    return true;
}

static const struct pci_msi_domain_ops s_x86_msi_domain_ops = {
    .supported = x86_msi_supported,
    .alloc_vectors = x86_msi_alloc_vectors,
    .free_vectors = x86_msi_free_vectors,
    .bind_handler = x86_msi_bind_handler,
    .unbind_handler = x86_msi_unbind_handler,
    .map_msix_table = x86_msi_map_table,
    .unmap_msix_table = x86_msi_unmap_table,
};

const struct pci_msi_domain_ops *arch_pci_msi_domain(const struct pci_device *pdev)
{
    (void)pdev;
    return &s_x86_msi_domain_ops;
}

#if defined(OS01_HOST_TEST)
void x86_msi_reset_for_test(void)
{
    memset(s_x86_msi_slots, 0, sizeof(s_x86_msi_slots));
    s_test_apic_override = -1;
    s_test_bsp_lapic_id = 0;
}
#endif
