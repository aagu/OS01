#include <acpi/acpi_core.h>
#include <log/log.h>
#include <errno.h>

#include <uacpi/kernel_api.h>
#include <uacpi/status.h>
#include <uacpi/tables.h>
#include <uacpi/uacpi.h>

/*
 * OS01 uACPI 7.0.0 OSL (AML-1 barebones layer).
 *
 * Only the 4 barebones callbacks (get_rsdp, map, unmap, log) are compiled when
 * UACPI_BAREBONES_MODE is defined. The remaining 39 callbacks live inside the
 * #ifndef UACPI_BAREBONES_MODE guard and are populated in AML-2 / AML-3.
 */

static uint8_t s_uacpi_early_buf[4096];
static bool    s_uacpi_early_ready;

uacpi_status uacpi_kernel_get_rsdp(uacpi_phys_addr *out_rsdp_address)
{
    if (!out_rsdp_address)
        return UACPI_STATUS_INVALID_ARGUMENT;

    uint64_t rsdp = arch_acpi_get_rsdp();
    if (rsdp == 0u)
        return UACPI_STATUS_NOT_FOUND;

    *out_rsdp_address = (uacpi_phys_addr)rsdp;
    return UACPI_STATUS_OK;
}

void *uacpi_kernel_map(uacpi_phys_addr addr, uacpi_size len)
{
    void *va = arch_acpi_map((uint64_t)addr, (size_t)len);
    return va ? va : UACPI_MAP_FAILED;
}

void uacpi_kernel_unmap(void *addr, uacpi_size len)
{
    if (!addr || addr == UACPI_MAP_FAILED || len == 0)
        return;
    arch_acpi_unmap(addr, (size_t)len);
}

void uacpi_kernel_log(uacpi_log_level level, const uacpi_char *msg)
{
    if (!msg)
        return;

    switch (level) {
    case UACPI_LOG_ERROR:
        log_err("uacpi: %s", msg);
        break;
    case UACPI_LOG_WARN:
        log_warn("uacpi: %s", msg);
        break;
    case UACPI_LOG_INFO:
        log_info("uacpi: %s", msg);
        break;
    default:
        log_debug("uacpi: %s", msg);
        break;
    }
}

int acpi_aml_init_early(void)
{
    if (s_uacpi_early_ready)
        return 0;

    if (arch_acpi_get_rsdp() == 0u)
        return -ENOENT;

    uacpi_status st = uacpi_setup_early_table_access(
        s_uacpi_early_buf, sizeof(s_uacpi_early_buf));
    if (uacpi_unlikely_error(st)) {
        log_warn("uacpi: early table access failed: %s",
                 uacpi_status_to_string(st));
        return -EIO;
    }

    s_uacpi_early_ready = true;
    log_info("uacpi: early table access ready (v%u.%u.%u)",
             UACPI_MAJOR, UACPI_MINOR, UACPI_PATCH);
    return 0;
}

bool acpi_aml_early_available(void)
{
    return s_uacpi_early_ready;
}

#ifndef UACPI_BAREBONES_MODE
/* Full 39 OSL callbacks (semaphore, acpi_wq, PCI, I/O, IRQ) arrive in AML-2. */
#endif /* !UACPI_BAREBONES_MODE */
