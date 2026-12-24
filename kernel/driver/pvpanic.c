/* kernel/driver/pvpanic.c — QEMU pvpanic (PCI MMIO + arch ISA fallback) driver
 *
 * Uses "[pvpanic] " log prefix (never "pvpanic: ") to avoid false-positive
 * matches in serial log panic scanners. */
#include <driver/pvpanic.h>
#include <stddef.h>
#include <stdint.h>

#ifndef OS01_HOST_TEST
#include <bus/pci/pci.h>
#include <bus/pci/devres.h>
#include <bus/pci/driver.h>
#include <core/debug.h>
#include <errno.h>
#include <log/log.h>
#endif

static volatile uint8_t *g_pvpanic_mmio = NULL;
static int g_pvpanic_isa = 0;
static uint8_t g_pvpanic_events = 0u;
static int g_pvpanic_ready = 0;

__attribute__((weak)) uint8_t arch_pvpanic_isa_probe(void)
{
    return 0u;
}

__attribute__((weak)) void arch_pvpanic_isa_notify(uint8_t events)
{
    (void)events;
}

int pvpanic_present(void)
{
    return g_pvpanic_ready;
}

void pvpanic_notify(uint8_t events)
{
    if (!g_pvpanic_ready)
        return;
    uint8_t masked = (uint8_t)(events & g_pvpanic_events);
    if (masked == 0u)
        masked = (uint8_t)(PVPANIC_PANICKED & g_pvpanic_events);
    if (masked == 0u)
        return;
    __asm__ __volatile__("" ::: "memory");
    if (g_pvpanic_mmio) {
        *g_pvpanic_mmio = masked;
    } else if (g_pvpanic_isa) {
        arch_pvpanic_isa_notify(masked);
    }
}

#ifndef OS01_HOST_TEST
#define PVPANIC_PCI_VENDOR_ID 0x1b36u
#define PVPANIC_PCI_DEVICE_ID 0x0011u

static int pvpanic_pci_probe(struct pci_device *pdev, const struct pci_device_id *id)
{
    (void)id;
    if (!pdev)
        return -EINVAL;
    if (g_pvpanic_ready)
        return 0;

    (void)pci_set_decode(pdev, false, true);

    uint64_t mmio_phys = 0;
    void *mmio_virt = NULL;
    uint64_t mmio_len = 0;
    int rc = devm_pci_map_bar_mmio(pdev, 0, 1ULL, &mmio_phys, &mmio_virt, &mmio_len);
    if (rc != 0 || !mmio_virt) {
        log_warn("[pvpanic] BAR0 MMIO map failed (%d), staying inactive\n", rc);
        return rc != 0 ? rc : -EIO;
    }

    volatile uint8_t *reg = (volatile uint8_t *)mmio_virt;
    uint8_t cap = *reg;
    if (cap == 0u) {
        log_warn("[pvpanic] device reported no supported events\n");
        return -ENODEV;
    }

    g_pvpanic_mmio = reg;
    g_pvpanic_isa = 0;
    g_pvpanic_events = cap;
    g_pvpanic_ready = 1;
    log_info("[pvpanic] bound BAR0=0x%llx cap=0x%02x\n",
             (unsigned long long)mmio_phys, (unsigned)cap);
    return 0;
}

static void pvpanic_pci_remove(struct pci_device *pdev)
{
    (void)pdev;
    if (g_pvpanic_mmio) {
        g_pvpanic_ready = 0;
        g_pvpanic_mmio = NULL;
        g_pvpanic_events = 0u;
    }
}

static const struct pci_device_id pvpanic_pci_ids[] = {
    {
        .vendor = PVPANIC_PCI_VENDOR_ID,
        .device = PVPANIC_PCI_DEVICE_ID,
        .subvendor = PCI_ID_ANY,
        .subdevice = PCI_ID_ANY,
        .class_value = 0,
        .class_mask = 0,
    },
};

const struct pci_driver pvpanic_pci_driver = {
    .name = "pvpanic",
    .id_table = pvpanic_pci_ids,
    .id_count = sizeof(pvpanic_pci_ids) / sizeof(pvpanic_pci_ids[0]),
    .probe = pvpanic_pci_probe,
    .remove = pvpanic_pci_remove,
    .shutdown = NULL,
};

PCI_DRIVER_DECLARE(pvpanic_pci_driver);

void pvpanic_init(void)
{
    if (!g_pvpanic_ready) {
        uint8_t cap = arch_pvpanic_isa_probe();
        if (cap != 0x00u && cap != 0xFFu) {
            g_pvpanic_mmio = NULL;
            g_pvpanic_isa = 1;
            g_pvpanic_events = cap;
            g_pvpanic_ready = 1;
            log_info("[pvpanic] bound ISA cap=0x%02x\n", (unsigned)cap);
        }
    }
}
#else
void pvpanic_init(void) {}
#endif

void pvpanic_set_mmio_for_test(volatile uint8_t *reg)
{
    g_pvpanic_mmio = reg;
    g_pvpanic_isa = 0;
    g_pvpanic_events = reg ? *reg : 0u;
    g_pvpanic_ready = (reg != NULL && g_pvpanic_events != 0u) ? 1 : 0;
}

void pvpanic_reset_for_test(void)
{
    g_pvpanic_mmio = NULL;
    g_pvpanic_isa = 0;
    g_pvpanic_events = 0u;
    g_pvpanic_ready = 0;
}
