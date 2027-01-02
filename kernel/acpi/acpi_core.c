#include <acpi/acpi_core.h>
#include <acpi/acpi_thermal.h>
#include <acpi/acpi_fan.h>
#include <acpi/acpi_cppc.h>
#include <log/log.h>
#include <errno.h>

#ifndef UACPI_BAREBONES_MODE
#include <acpi/acpi_wq.h>
#include <bus/pci/pci.h>
#include <sched/task.h>
#include <time/clocksource.h>

#include <uacpi/status.h>
#include <uacpi/uacpi.h>
#include <uacpi/utilities.h>

static volatile bool s_acpi_aml_ready;

static void acpi_aml_probe_prt_summary(void)
{
    unsigned count = pci_device_count();
    unsigned routed = 0;

    for (unsigned i = 0; i < count; i++) {
        struct pci_device *pdev = pci_device_get(i);
        if (!pdev || pdev->bus != 0)
            continue;

        uint32_t reg = 0;
        if (pci_config_read32(pdev, 0x3CU, &reg) != 0)
            continue;
        uint8_t int_pin = (uint8_t)((reg >> 8) & 0xFFU);
        if (int_pin < 1U || int_pin > 4U)
            continue;

        uint32_t gsi = 0;
        if (acpi_prt_route_gsi(pdev->domain, pdev->bus, pdev->slot,
                               int_pin, &gsi) == 0) {
            routed++;
            if (routed <= 8U) {
                log_info("acpi: _PRT routed %02x:%02x.%u pin=INT%c -> GSI %u\n",
                         (unsigned)pdev->bus, (unsigned)pdev->slot,
                         (unsigned)pdev->fn, (int)('A' + int_pin - 1),
                         (unsigned)gsi);
            }
        }
    }

    log_info("acpi: _PRT summary routed=%u devices\n", routed);
}

int acpi_aml_init_full(void)
{
    if (__atomic_load_n(&s_acpi_aml_ready, __ATOMIC_ACQUIRE))
        return 0;

    if (!current || !clocksource_active) {
        log_err("acpi: acpi_aml_init_full called before scheduler/clocksource ready\n");
        return -EAGAIN;
    }

    if (arch_acpi_get_rsdp() == 0u) {
        log_info("acpi: no RSDP present; skipping uACPI full init\n");
        return -ENOENT;
    }

    int rc = acpi_wq_init();
    if (rc != 0) {
        log_warn("acpi: acpi_wq_init failed (%d); degrading to static ACPI\n", rc);
        return rc;
    }

#ifdef UACPI_REDUCED_HARDWARE
    uacpi_u64 init_flags = UACPI_FLAG_NO_OSI;
#else
    uacpi_u64 init_flags = 0;
#endif

    uacpi_status st = uacpi_initialize(init_flags);
    if (uacpi_unlikely_error(st)) {
        log_warn("acpi: uacpi_initialize failed: %s; degrading to static ACPI\n",
                 uacpi_status_to_string(st));
        return -EIO;
    }

#ifdef UACPI_REDUCED_HARDWARE
    uacpi_bool is_reduced = UACPI_FALSE;
    st = uacpi_is_platform_reduced_hardware(&is_reduced);
    if (uacpi_unlikely_error(st) || !is_reduced) {
        log_warn("acpi: firmware does not advertise HW_REDUCED_ACPI (%s); degrading to static ACPI\n",
                 uacpi_status_to_string(st));
        return -ENOTSUP;
    }
#endif

    st = uacpi_namespace_load();
    if (uacpi_unlikely_error(st)) {
        log_warn("acpi: uacpi_namespace_load failed: %s; degrading to static ACPI\n",
                 uacpi_status_to_string(st));
        return -EIO;
    }

    st = uacpi_namespace_initialize();
    if (uacpi_unlikely_error(st)) {
        log_warn("acpi: uacpi_namespace_initialize failed: %s; degrading to static ACPI\n",
                 uacpi_status_to_string(st));
        return -EIO;
    }

#ifndef UACPI_REDUCED_HARDWARE
    st = uacpi_set_interrupt_model(UACPI_INTERRUPT_MODEL_IOAPIC);
    if (uacpi_unlikely_error(st)) {
        log_warn("acpi: uacpi_set_interrupt_model(IOAPIC) returned: %s\n",
                 uacpi_status_to_string(st));
    }
#endif

    __atomic_store_n(&s_acpi_aml_ready, true, __ATOMIC_RELEASE);
#ifdef UACPI_REDUCED_HARDWARE
    log_info("acpi: uACPI HW_REDUCED_ACPI namespace initialized (v%u.%u.%u)\n",
             UACPI_MAJOR, UACPI_MINOR, UACPI_PATCH);
#else
    log_info("acpi: uACPI namespace initialized (v%u.%u.%u)\n",
             UACPI_MAJOR, UACPI_MINOR, UACPI_PATCH);
#endif

    acpi_aml_probe_prt_summary();
    (void)acpi_crs_probe_summary();
    (void)acpi_thermal_probe();
    (void)acpi_fan_probe();
    (void)acpi_cppc_probe();
#ifndef UACPI_REDUCED_HARDWARE
    (void)acpi_events_init();
#endif
    return 0;
}

static uint64_t acpi_aml_init_worker(uint64_t arg)
{
    (void)arg;
    (void)acpi_aml_init_full();
    return 0;
}

int acpi_aml_start_async(void)
{
    if (arch_acpi_get_rsdp() == 0u)
        return 0;

    int pid = kernel_thread_on_cpu(acpi_aml_init_worker, 0, 0U);
    if (pid < 0) {
        log_warn("acpi: failed to spawn CPU0 acpi_init worker (%d)\n", pid);
        return pid;
    }
    return 0;
}

bool acpi_aml_available(void)
{
    return __atomic_load_n(&s_acpi_aml_ready, __ATOMIC_ACQUIRE);
}

#else /* UACPI_BAREBONES_MODE */

int acpi_aml_init_full(void)
{
    return -ENOTSUP;
}

int acpi_aml_start_async(void)
{
    return 0;
}

bool acpi_aml_available(void)
{
    return false;
}

#endif /* !UACPI_BAREBONES_MODE */
