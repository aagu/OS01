/* kernel/device/boot.c — Phase 6 multi-bus device coordinator (UDM-1/UDM-2)
 *
 * Completely bus-agnostic: registers built-in bus_type backends (PCI,
 * Platform, USB, VirtIO via weak hooks so minimal hosttests can link
 * subsets cleanly) and orchestrates enumerate -> bind -> tally uniformly
 * across all registered buses.
 */
#include <arch/features.h>
#include <device/boot.h>
#include <device/device.h>
#include <device/inspect.h>
#include <block/blockdev.h>
#include <bus/pci/pci.h>
#if OS01_HAS_NET
#include <net/net.h>
#include <net/device.h>
#endif
#include <core/panic.h>
#include <log/log.h>
#include <errno.h>
#include <stdbool.h>
#include <string.h>

static bool s_device_boot_initialized = false;
static int s_device_boot_result = 0;
static struct device_boot_summary s_summary;

/* Weak bus registration entry points so each bus owns its own bus_type
 * implementation while minimal hosttests only link the buses they test. */
extern int device_classes_init(void) __attribute__((weak));
extern int pci_bus_init(void) __attribute__((weak));
extern int platform_bus_init(void) __attribute__((weak));
extern int usb_bus_init(void) __attribute__((weak));
extern int virtio_bus_init(void) __attribute__((weak));
extern void device_inspect_set_root_diag(enum root_diag_stage stage,
                                         const char *source,
                                         unsigned int candidates,
                                         const char *selected_disk,
                                         const char *selected_part,
                                         int last_error) __attribute__((weak));
extern size_t device_inspect_format_root_diag(char *buf, size_t cap,
                                              int64_t fatal_rc) __attribute__((weak));

#ifdef OS01_HOST_TEST
void device_boot_reset_for_test(void)
{
    s_device_boot_initialized = false;
    s_device_boot_result = 0;
    memset(&s_summary, 0, sizeof(s_summary));
    device_core_reset_for_test();
}
#endif

void device_fail_unsafe(struct device *dev, const char *reason)
{
    s_device_boot_result = DEVICE_UNSAFE;
    if (dev) {
        dev->state = DEV_FAILED;
        dev->last_error = DEVICE_UNSAFE;
    }
    if (device_inspect_format_root_diag) {
        char diag[192];
        if (device_inspect_format_root_diag(diag, sizeof(diag), (int64_t)DEVICE_UNSAFE) > 0) {
            log_err("[boot-3] %s\n", diag);
        }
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

static int register_builtin_bus(int (*init_fn)(void))
{
    if (!init_fn)
        return 0;
    int rc = init_fn();
    return (rc == -EEXIST) ? 0 : rc;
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

    if (device_classes_init) {
        ret = device_classes_init();
        if (ret != 0) {
            s_device_boot_result = ret;
            s_device_boot_initialized = true;
            return ret;
        }
    }

    block_device_init();

#if OS01_HAS_NET
    net_device_init();
#endif

    /* 2. Register all linked built-in buses (idempotent) */
    int (*const builtin_buses[])(void) = {
        pci_bus_init,
        platform_bus_init,
        usb_bus_init,
        virtio_bus_init,
    };
    for (unsigned i = 0; i < sizeof(builtin_buses) / sizeof(builtin_buses[0]); i++) {
        ret = register_builtin_bus(builtin_buses[i]);
        if (ret != 0) {
            s_device_boot_result = ret;
            s_device_boot_initialized = true;
            return ret;
        }
    }

    /* 3. Orchestrate every registered bus: enumerate -> bind -> tally */
    if (device_inspect_set_root_diag) {
        device_inspect_set_root_diag(ROOT_DIAG_BUS_ENUM, "none", 0u, NULL, NULL, 0);
    }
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
