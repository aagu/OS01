#include <acpi/acpi_core.h>
#include <log/log.h>
#include <errno.h>

#if !defined(UACPI_BAREBONES_MODE) && !defined(UACPI_REDUCED_HARDWARE)

#include <uacpi/sleep.h>
#include <uacpi/status.h>

int acpi_power_off(void)
{
    if (!acpi_aml_available())
        return -ENOTSUP;

    log_info("acpi: entering S5 sleep state via uACPI\n");
    uacpi_status st = uacpi_enter_sleep_state_simple(UACPI_SLEEP_STATE_S5);
    if (uacpi_unlikely_error(st)) {
        log_warn("acpi: uACPI S5 poweroff failed: %s\n",
                 uacpi_status_to_string(st));
        return -EIO;
    }

    return 0;
}

int acpi_power_reboot(void)
{
    if (!acpi_aml_available())
        return -ENOTSUP;

    log_info("acpi: triggering reboot via uACPI FADT reset\n");
    uacpi_status st = uacpi_reboot();
    if (uacpi_unlikely_error(st)) {
        log_warn("acpi: uACPI reboot failed: %s\n",
                 uacpi_status_to_string(st));
        return -EIO;
    }

    return 0;
}

#else /* UACPI_BAREBONES_MODE || UACPI_REDUCED_HARDWARE */

int acpi_power_off(void)
{
    return -ENOTSUP;
}

int acpi_power_reboot(void)
{
    return -ENOTSUP;
}

#endif /* !UACPI_BAREBONES_MODE && !UACPI_REDUCED_HARDWARE */
