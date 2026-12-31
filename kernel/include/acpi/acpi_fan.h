#ifndef _KERNEL_ACPI_FAN_H
#define _KERNEL_ACPI_FAN_H

/*
 * kernel/include/acpi/acpi_fan.h — ACPI Fan (PNP0C0B / INTC1044 / INT3404)
 *
 * Bridges standard ACPI v4 (_FIF/_FPS/_FSL/_FST) and ACPI v1 (_ON/_OFF)
 * fan devices into the generic /dev/fan0 subsystem (kernel/driver/fan.c)
 * via an IRQ-safe coalescing workqueue bridge onto ACPI_WQ_NOTIFY.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define ACPI_FAN_MAX_FPS_LEVELS 16U

typedef enum acpi_fan_mode {
    ACPI_FAN_MODE_NONE = 0,
    ACPI_FAN_MODE_FSL,      /* ACPI v4 _FSL (+ optional _FIF/_FPS/_FST) */
    ACPI_FAN_MODE_ONOFF,    /* ACPI v1 _ON / _OFF binary fallback */
    ACPI_FAN_MODE_CIX_EC,   /* CIX Sky1 EC0 (CIXHA015) SFMT/SFAT/SFPF */
} acpi_fan_mode_t;

/*
 * Pure helper: map a requested duty percentage (0..100) to an ACPI _FSL
 * control value using optional _FIF fine-grain stepping or sorted _FPS
 * discrete control levels.
 */
uint32_t acpi_fan_map_duty_to_control(uint32_t duty_pct,
                                      bool fine_grain,
                                      uint32_t step_size,
                                      const uint32_t *fps_controls,
                                      size_t fps_count);

#if defined(OS01_HAS_AML) && (OS01_HAS_AML != 0)

int             acpi_fan_probe(void);
bool            acpi_fan_available(void);
acpi_fan_mode_t acpi_fan_mode(void);
void            acpi_fan_shutdown(void);

#ifdef OS01_HOST_TEST
void acpi_fan_reset_for_test(void);
#endif

#else /* !OS01_HAS_AML */

static inline int acpi_fan_probe(void)
{
    return 0;
}

static inline bool acpi_fan_available(void)
{
    return false;
}

static inline acpi_fan_mode_t acpi_fan_mode(void)
{
    return ACPI_FAN_MODE_NONE;
}

static inline void acpi_fan_shutdown(void)
{
}

#endif /* OS01_HAS_AML */

#endif /* _KERNEL_ACPI_FAN_H */
