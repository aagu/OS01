/* kernel/device/boot.c — Phase 6 multi-bus device coordinator (UDM-1) */
#include <arch/features.h>
#include <device/boot.h>
#include <device/device.h>
#include <device/test_fault.h>
#include <block/blockdev.h>
#include <bus/pci/pci.h>
#include <bus/pci/driver.h>
#if OS01_HAS_NET
#include <net/net.h>
#include <net/device.h>
#endif
#include <core/debug.h>
#include <core/panic.h>
#include <errno.h>
#include <stdbool.h>
#include <string.h>

static bool s_device_boot_initialized = false;
static int s_device_boot_result = 0;
static struct device_boot_summary s_summary;

/* Weak reference to declared PCI drivers section */
extern const struct pci_driver *__pci_drivers_start[] __attribute__((weak));
extern const struct pci_driver *__pci_drivers_end[] __attribute__((weak));

#ifdef OS01_HOST_TEST
const struct pci_driver **g_test_pci_drivers_start = NULL;
const struct pci_driver **g_test_pci_drivers_end = NULL;
#define PCI_DRIVERS_START (g_test_pci_drivers_start ? g_test_pci_drivers_start : __pci_drivers_start)
#define PCI_DRIVERS_END   (g_test_pci_drivers_end ? g_test_pci_drivers_end : __pci_drivers_end)

void device_boot_reset_for_test(void)
{
    s_device_boot_initialized = false;
    s_device_boot_result = 0;
    memset(&s_summary, 0, sizeof(s_summary));
    device_core_reset_for_test();
}
#else
#define PCI_DRIVERS_START __pci_drivers_start
#define PCI_DRIVERS_END   __pci_drivers_end
#endif

/* ── Transitional PCI bus_type adapter (UDM-1 -> UDM-2) ────────────────
 * Adapts the existing ARCH-9 PCI section-registration, enumeration, BDF
 * observation fixture, and binding flow onto struct bus_type so that
 * device_boot_init() orchestrates all registered buses uniformly.
 * UDM-2 will move pci_bus_type ownership into kernel/bus/pci/. */

static int pci_boot_bus_enumerate(struct bus_type *bus)
{
    (void)bus;

    if (PCI_DRIVERS_START && PCI_DRIVERS_END) {
        unsigned n = (unsigned)(PCI_DRIVERS_END - PCI_DRIVERS_START);
        arch9_fault_on_pci_enumerate_begin(n);
        for (const struct pci_driver **p = PCI_DRIVERS_START; p < PCI_DRIVERS_END; p++) {
            if (*p) {
                int r = pci_register_driver(*p);
                if (r != 0) {
                    return r;
                }
            }
        }
    }

    int ret = pci_enumerate();
    if (ret != 0) {
        return ret;
    }

    /* Register every enumerated BDF with the observation fixture before
     * binding so the matrix can observe both matched and unmatched devices. */
    unsigned dev_count = pci_device_count();
    for (unsigned i = 0; i < dev_count; i++) {
        struct pci_device *pdev = pci_device_get(i);
        if (!pdev) continue;
        uint16_t bdf_key = arch9_obs_bdf_encode(pdev->bus,
                                                pdev->slot,
                                                pdev->fn);
        arch9_fault_register_bdf(bdf_key,
                                 (uint16_t)pdev->vendor,
                                 (uint16_t)pdev->device);
    }

    return 0;
}

static int pci_boot_bus_bind_all(struct bus_type *bus)
{
    (void)bus;
    return pci_bind_all();
}

static void pci_boot_bus_tally(struct bus_type *bus,
                               unsigned int *total,
                               unsigned int *bound,
                               unsigned int *failed,
                               unsigned int *unbound,
                               unsigned int *skipped_absent_drivers)
{
    (void)bus;
    unsigned dev_count = pci_device_count();
    if (total) *total += dev_count;
    for (unsigned i = 0; i < dev_count; i++) {
        struct pci_device *pdev = pci_device_get(i);
        if (!pdev) continue;
        if (pdev->dev.state == DEV_BOUND) {
            if (bound) (*bound)++;
        } else if (pdev->dev.state == DEV_FAILED) {
            if (failed) (*failed)++;
        } else if (pdev->dev.state == DEV_UNBOUND) {
            if (unbound) (*unbound)++;
        }
    }

    if (PCI_DRIVERS_START && PCI_DRIVERS_END) {
        for (const struct pci_driver **p = PCI_DRIVERS_START; p < PCI_DRIVERS_END; p++) {
            const struct pci_driver *drv = *p;
            if (!drv) continue;

            unsigned candidates = 0;
            for (unsigned i = 0; i < dev_count; i++) {
                struct pci_device *pdev = pci_device_get(i);
                if (pdev && pci_match_id(drv, pdev) != NULL) {
                    candidates++;
                }
            }
            if (candidates == 0) {
                if (skipped_absent_drivers) (*skipped_absent_drivers)++;
                debug_block("device-boot: driver '%s' SKIPPED_ABSENT\n", drv->name);
            }
        }
    }
}

static struct bus_type s_pci_boot_bus = {
    .name          = "pci",
    .enumerate     = pci_boot_bus_enumerate,
    .match         = NULL,
    .probe         = NULL,
    .remove        = NULL,
    .bind_all      = pci_boot_bus_bind_all,
    .tally_summary = pci_boot_bus_tally,
};

void device_fail_unsafe(struct device *dev, const char *reason)
{
    s_device_boot_result = DEVICE_UNSAFE;
    if (dev) {
        dev->state = DEV_FAILED;
        dev->last_error = DEVICE_UNSAFE;
    }
    kpanic("device: unsafe failure: %s\n", reason ? reason : "unspecified");
}

int device_boot_result(void)
{
    return s_device_boot_result;
}

const struct device_boot_summary *device_boot_get_summary(void)
{
    return &s_summary;
}

int device_boot_init(void)
{
    if (s_device_boot_initialized) {
        return s_device_boot_result;
    }

    memset(&s_summary, 0, sizeof(s_summary));

    /* 1. Core, block, and network device-class registries */
    int ret = device_core_init();
    if (ret != 0) {
        s_device_boot_result = ret;
        s_device_boot_initialized = true;
        return ret;
    }

    block_device_init();

#if OS01_HAS_NET
    net_device_init();
#endif

    /* 2. Ensure the built-in PCI bus adapter is registered (idempotent) */
    if (!bus_find(s_pci_boot_bus.name)) {
        ret = bus_register(&s_pci_boot_bus);
        if (ret != 0 && ret != -EEXIST) {
            s_device_boot_result = ret;
            s_device_boot_initialized = true;
            return ret;
        }
    }

    /* 3. Orchestrate every registered bus: enumerate -> bind -> tally */
    unsigned int n_buses = bus_count();
    for (unsigned int b = 0; b < n_buses; b++) {
        struct bus_type *bus = bus_get(b);
        if (!bus) {
            continue;
        }

        int enum_rc = 0;
        if (bus->enumerate) {
            enum_rc = bus->enumerate(bus);
            if (enum_rc != 0 && enum_rc != BUS_UNAVAILABLE) {
                s_device_boot_result = enum_rc;
                s_device_boot_initialized = true;
                return enum_rc;
            }
        }

        if (enum_rc == 0) {
            int bind_rc = bus_bind_all(bus);
            if (bind_rc == DEVICE_UNSAFE) {
                device_fail_unsafe(NULL, "DEVICE_UNSAFE reported during bus binding");
                s_device_boot_result = DEVICE_UNSAFE;
                s_device_boot_initialized = true;
                return DEVICE_UNSAFE;
            } else if (bind_rc != 0) {
                s_device_boot_result = bind_rc;
                s_device_boot_initialized = true;
                return bind_rc;
            }

            if (bus->tally_summary) {
                bus->tally_summary(bus,
                                   &s_summary.total_devices,
                                   &s_summary.bound_devices,
                                   &s_summary.failed_devices,
                                   &s_summary.unbound_devices,
                                   &s_summary.skipped_absent_drivers);
            } else {
                bus_tally_generic(bus,
                                  &s_summary.total_devices,
                                  &s_summary.bound_devices,
                                  &s_summary.failed_devices,
                                  &s_summary.unbound_devices,
                                  &s_summary.skipped_absent_drivers);
            }
        }
    }

    s_device_boot_result = 0;
    s_device_boot_initialized = true;
    return 0;
}

#ifndef OS01_HOST_TEST
#include <subsys/subsys.h>

static int _device_boot_subsys_init(void)
{
    return device_boot_init();
}

static int _device_boot_register(void)
{
    return register_subsys("device-boot", _device_boot_subsys_init,
                           SUBSYS_PHASE_6, 0 /* non-OPTIONAL */);
}
SUBSYS_INITCALL(_device_boot_register);
#endif
