/* kernel/bus/pci/bus.c — PCI bus_type integration for UDM-2
 *
 * Owns pci_bus_type so kernel/device/boot.c stays completely bus-agnostic.
 * Bridges the existing ARCH-9 .pci_drivers linker section, BDF observation
 * fixture, pci_enumerate(), and pci_bind_all() onto struct bus_type, and
 * mirrors valid PCI BARs into each pci_device's UDM-1 resource table.
 */
#include <bus/pci/pci.h>
#include <bus/pci/driver.h>
#include <device/device.h>
#include <device/test_fault.h>
#include <core/debug.h>
#include <errno.h>
#include <stddef.h>

extern const struct pci_driver *__pci_drivers_start[] __attribute__((weak));
extern const struct pci_driver *__pci_drivers_end[] __attribute__((weak));

#ifdef OS01_HOST_TEST
const struct pci_driver **g_test_pci_drivers_start = NULL;
const struct pci_driver **g_test_pci_drivers_end = NULL;
#define PCI_BUS_DRIVERS_START (g_test_pci_drivers_start ? g_test_pci_drivers_start : __pci_drivers_start)
#define PCI_BUS_DRIVERS_END   (g_test_pci_drivers_end ? g_test_pci_drivers_end : __pci_drivers_end)
#else
#define PCI_BUS_DRIVERS_START __pci_drivers_start
#define PCI_BUS_DRIVERS_END   __pci_drivers_end
#endif

/* Mirror valid PCI BAR base addresses into the UDM-1 resource table.
 * NOTE (UDM production-wiring follow-up): struct pci_bar does not yet
 * probe BAR window sizes, so 1ULL is recorded as a non-zero placeholder
 * size until BAR size probing is wired; similarly, PCI devices stay in
 * pci_device_get() until migrated onto device_register(). */
static void pci_populate_udm_resources(struct bus_type *bus, struct pci_device *pdev)
{
    if (!pdev)
        return;

    pdev->dev.bus = bus;
    if (pdev->dev.num_resources > 0)
        return;

    static const char *const bar_names[6] = {
        "bar0", "bar1", "bar2", "bar3", "bar4", "bar5"
    };

    for (unsigned i = 0; i < 6; i++) {
        const struct pci_bar *bar = &pdev->bars[i];
        if (!bar->valid || bar->address == 0)
            continue;
        struct resource r;
        if (bar->kind == PCI_BAR_IO) {
            /* Placeholder size (1ULL) until struct pci_bar probes window size. */
            r = resource_pio(bar->address, 1ULL, 0, bar_names[i]);
        } else if (bar->kind == PCI_BAR_MMIO32 || bar->kind == PCI_BAR_MMIO64) {
            uint32_t flags = (bar->kind == PCI_BAR_MMIO64) ? RESOURCE_F_64BIT : 0u;
            /* Placeholder size (1ULL) until struct pci_bar probes window size. */
            r = resource_mmio(bar->address, 1ULL, flags, bar_names[i]);
        } else {
            continue;
        }
        (void)device_add_resource(&pdev->dev, &r);
    }
}

static int pci_bus_enumerate(struct bus_type *bus)
{
    if (PCI_BUS_DRIVERS_START && PCI_BUS_DRIVERS_END) {
        unsigned n = (unsigned)(PCI_BUS_DRIVERS_END - PCI_BUS_DRIVERS_START);
        arch9_fault_on_pci_enumerate_begin(n);
        for (const struct pci_driver **p = PCI_BUS_DRIVERS_START;
             p < PCI_BUS_DRIVERS_END; p++) {
            if (*p) {
                int r = pci_register_driver(*p);
                if (r != 0)
                    return r;
            }
        }
    }

    int ret = pci_enumerate();
    if (ret != 0)
        return ret;

    unsigned dev_count = pci_device_count();
    for (unsigned i = 0; i < dev_count; i++) {
        struct pci_device *pdev = pci_device_get(i);
        if (!pdev)
            continue;
        pci_populate_udm_resources(bus, pdev);
        uint16_t bdf_key = arch9_obs_bdf_encode(pdev->bus, pdev->slot, pdev->fn);
        arch9_fault_register_bdf(bdf_key,
                                 (uint16_t)pdev->vendor,
                                 (uint16_t)pdev->device);
    }

    return 0;
}

static int pci_bus_bind_all_cb(struct bus_type *bus)
{
    (void)bus;
    return pci_bind_all();
}

static void pci_bus_tally(struct bus_type *bus,
                          unsigned int *total,
                          unsigned int *bound,
                          unsigned int *failed,
                          unsigned int *unbound,
                          unsigned int *skipped_absent_drivers)
{
    (void)bus;
    unsigned dev_count = pci_device_count();
    if (total)
        *total += dev_count;
    for (unsigned i = 0; i < dev_count; i++) {
        struct pci_device *pdev = pci_device_get(i);
        if (!pdev)
            continue;
        if (pdev->dev.state == DEV_BOUND) {
            if (bound) (*bound)++;
        } else if (pdev->dev.state == DEV_FAILED) {
            if (failed) (*failed)++;
        } else if (pdev->dev.state == DEV_UNBOUND) {
            if (unbound) (*unbound)++;
        }
    }

    if (PCI_BUS_DRIVERS_START && PCI_BUS_DRIVERS_END) {
        for (const struct pci_driver **p = PCI_BUS_DRIVERS_START;
             p < PCI_BUS_DRIVERS_END; p++) {
            const struct pci_driver *drv = *p;
            if (!drv)
                continue;

            unsigned candidates = 0;
            for (unsigned i = 0; i < dev_count; i++) {
                struct pci_device *pdev = pci_device_get(i);
                if (pdev && pci_match_id(drv, pdev) != NULL)
                    candidates++;
            }
            if (candidates == 0) {
                if (skipped_absent_drivers) (*skipped_absent_drivers)++;
                debug_block("device-boot: driver '%s' SKIPPED_ABSENT\n", drv->name);
            }
        }
    }
}

static struct bus_type s_pci_bus_type = {
    .name          = "pci",
    .enumerate     = pci_bus_enumerate,
    .match         = NULL,
    .probe         = NULL,
    .remove        = NULL,
    .bind_all      = pci_bus_bind_all_cb,
    .tally_summary = pci_bus_tally,
};

struct bus_type *pci_bus_type_get(void)
{
    return &s_pci_bus_type;
}

int pci_bus_init(void)
{
    if (bus_find(s_pci_bus_type.name))
        return 0;
    return bus_register(&s_pci_bus_type);
}
