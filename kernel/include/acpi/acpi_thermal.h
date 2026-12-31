#ifndef _KERNEL_ACPI_THERMAL_H
#define _KERNEL_ACPI_THERMAL_H

/*
 * kernel/include/acpi/acpi_thermal.h — uACPI ThermalZone._TMP backend
 *
 * Enumerates ACPI ThermalZone objects exposing _TMP (tenths of a Kelvin)
 * after full-mode uACPI namespace initialization, aggregates the maximum
 * valid temperature across all healthy zones, and isolates persistently
 * failing zones so one misbehaving firmware thermal zone never stalls
 * whole-system thermal monitoring.
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define ACPI_THERMAL_MAX_ZONES       16U
#define ACPI_THERMAL_MIN_DK          2232ULL /* -50.0 C */
#define ACPI_THERMAL_MAX_DK          4232ULL /* +150.0 C */
#define ACPI_THERMAL_MAX_ZONE_ERRORS 5U

/*
 * Convert an ACPI _TMP reading (tenths of a Kelvin) to millidegrees Celsius.
 * Returns:
 *   0       on success
 *  -EINVAL  if out_temp_mc is NULL
 *  -ERANGE  if raw_dk is outside [ACPI_THERMAL_MIN_DK, ACPI_THERMAL_MAX_DK]
 */
int acpi_thermal_dk_to_mc(uint64_t raw_dk, int32_t *out_temp_mc);

#if defined(OS01_HAS_AML) && (OS01_HAS_AML != 0)

/* Probe DSDT/SSDT for ThermalZone objects with _TMP and notify arch thermal. */
int    acpi_thermal_probe(void);
bool   acpi_thermal_available(void);
size_t acpi_thermal_zone_count(void);

/*
 * Evaluate _TMP on all active ThermalZones and store the maximum valid
 * temperature (in millidegrees Celsius) into *out_temp_mc.
 * Must be called from a sleepable kernel thread context (never under spinlock
 * or in IRQ context).
 *
 * Returns:
 *   0       at least one zone returned a valid reading
 *  -EINVAL  out_temp_mc is NULL
 *  -ENODEV  no ACPI thermal zones are registered
 *  -EIO     all discovered zones have been disabled due to consecutive errors
 *  -EAGAIN  active zones remain, but none succeeded on this poll
 */
int acpi_thermal_read_max_mc(int32_t *out_temp_mc);

#ifdef OS01_HOST_TEST
void acpi_thermal_reset_for_test(void);
#endif

#else /* !OS01_HAS_AML */

static inline int acpi_thermal_probe(void)
{
    return 0;
}

static inline bool acpi_thermal_available(void)
{
    return false;
}

static inline size_t acpi_thermal_zone_count(void)
{
    return 0U;
}

static inline int acpi_thermal_read_max_mc(int32_t *out_temp_mc)
{
    (void)out_temp_mc;
    return -ENODEV;
}

#endif /* OS01_HAS_AML */

#endif /* _KERNEL_ACPI_THERMAL_H */
