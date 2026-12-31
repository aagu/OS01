/*
 * kernel/acpi/acpi_thermal.c — uACPI ThermalZone._TMP backend
 *
 * Discovers ACPI ThermalZone objects with _TMP in the loaded namespace,
 * converts tenths-of-Kelvin readings to millidegrees Celsius, aggregates
 * the maximum healthy reading across zones, and isolates zones that fail
 * ACPI_THERMAL_MAX_ZONE_ERRORS consecutive times.
 */

#include <acpi/acpi_thermal.h>
#include <arch/thermal.h>
#include <errno.h>
#include <log/log.h>
#include <string.h>

int acpi_thermal_dk_to_mc(uint64_t raw_dk, int32_t *out_temp_mc)
{
    if (!out_temp_mc)
        return -EINVAL;
    if (raw_dk < ACPI_THERMAL_MIN_DK || raw_dk > ACPI_THERMAL_MAX_DK)
        return -ERANGE;

    int64_t mc = ((int64_t)raw_dk - 2732LL) * 100LL;
    *out_temp_mc = (int32_t)mc;
    return 0;
}

#ifndef UACPI_BAREBONES_MODE

#include <uacpi/namespace.h>
#include <uacpi/uacpi.h>

struct acpi_thermal_zone {
    uacpi_namespace_node *node;
    char                  name[5];
    uint32_t              consec_errors;
    bool                  disabled;
};

static struct acpi_thermal_zone s_zones[ACPI_THERMAL_MAX_ZONES];
static size_t                   s_zone_count;
static bool                     s_available;

static uacpi_iteration_decision acpi_thermal_collect_cb(
    void *user, uacpi_namespace_node *node, uacpi_u32 depth)
{
    (void)user;
    (void)depth;

    if (s_zone_count >= ACPI_THERMAL_MAX_ZONES)
        return UACPI_ITERATION_DECISION_BREAK;

    uacpi_namespace_node *tmp_node = UACPI_NULL;
    if (uacpi_namespace_node_find(node, "_TMP", &tmp_node) != UACPI_STATUS_OK ||
        tmp_node == UACPI_NULL) {
        return UACPI_ITERATION_DECISION_CONTINUE;
    }

    struct acpi_thermal_zone *z = &s_zones[s_zone_count++];
    z->node = node;
    z->consec_errors = 0U;
    z->disabled = false;

    uacpi_object_name seg = uacpi_namespace_node_name(node);
    memcpy(z->name, seg.text, 4U);
    z->name[4] = '\0';

    return UACPI_ITERATION_DECISION_CONTINUE;
}

int acpi_thermal_probe(void)
{
    memset(s_zones, 0, sizeof(s_zones));
    s_zone_count = 0U;
    __atomic_store_n(&s_available, false, __ATOMIC_RELEASE);

    uacpi_namespace_node *root = uacpi_namespace_root();
    if (!root)
        return 0;

    uacpi_status st = uacpi_namespace_for_each_child(
        root,
        acpi_thermal_collect_cb,
        UACPI_NULL,
        UACPI_OBJECT_THERMAL_ZONE_BIT,
        UACPI_MAX_DEPTH_ANY,
        UACPI_NULL);
    if (uacpi_unlikely_error(st) && s_zone_count == 0U) {
        log_warn("acpi: thermal zone enumeration failed: %s\n",
                 uacpi_status_to_string(st));
        return -EIO;
    }

    if (s_zone_count == 0U)
        return 0;

    /* Initial sanity probe: record first failure without disabling yet. */
    size_t ok_count = 0U;
    for (size_t i = 0; i < s_zone_count; ++i) {
        uacpi_u64 dk = 0;
        int32_t mc = 0;
        uacpi_status est = uacpi_eval_simple_integer(s_zones[i].node, "_TMP", &dk);
        if (est == UACPI_STATUS_OK && acpi_thermal_dk_to_mc(dk, &mc) == 0) {
            s_zones[i].consec_errors = 0U;
            ok_count++;
        } else {
            s_zones[i].consec_errors = 1U;
        }
    }

    __atomic_store_n(&s_available, true, __ATOMIC_RELEASE);
    log_info("acpi: thermal discovered %u ThermalZone(s) with _TMP (%u valid on probe)\n",
             (unsigned)s_zone_count, (unsigned)ok_count);

    (void)arch_thermal_on_acpi_ready();
    return 0;
}

bool acpi_thermal_available(void)
{
    return __atomic_load_n(&s_available, __ATOMIC_ACQUIRE);
}

size_t acpi_thermal_zone_count(void)
{
    return s_zone_count;
}

int acpi_thermal_read_max_mc(int32_t *out_temp_mc)
{
    if (!out_temp_mc)
        return -EINVAL;
    if (!__atomic_load_n(&s_available, __ATOMIC_ACQUIRE) || s_zone_count == 0U)
        return -ENODEV;

    size_t active_zones = 0U;
    size_t ok_zones = 0U;
    int32_t max_mc = 0;

    for (size_t i = 0; i < s_zone_count; ++i) {
        struct acpi_thermal_zone *z = &s_zones[i];
        if (z->disabled)
            continue;

        uacpi_u64 dk = 0;
        int32_t mc = 0;
        uacpi_status st = uacpi_eval_simple_integer(z->node, "_TMP", &dk);
        if (st == UACPI_STATUS_OK && acpi_thermal_dk_to_mc(dk, &mc) == 0) {
            z->consec_errors = 0U;
            if (ok_zones == 0U || mc > max_mc)
                max_mc = mc;
            ok_zones++;
            active_zones++;
        } else {
            z->consec_errors++;
            if (z->consec_errors >= ACPI_THERMAL_MAX_ZONE_ERRORS) {
                z->disabled = true;
                log_warn("acpi: thermal zone %s disabled after %u consecutive errors\n",
                         z->name, (unsigned)z->consec_errors);
            } else {
                active_zones++;
            }
        }
    }

    if (ok_zones > 0U) {
        *out_temp_mc = max_mc;
        return 0;
    }
    if (active_zones == 0U)
        return -EIO;
    return -EAGAIN;
}

#ifdef OS01_HOST_TEST
void acpi_thermal_reset_for_test(void)
{
    memset(s_zones, 0, sizeof(s_zones));
    s_zone_count = 0U;
    __atomic_store_n(&s_available, false, __ATOMIC_RELEASE);
}
#endif

#else /* UACPI_BAREBONES_MODE */

int acpi_thermal_probe(void)
{
    return 0;
}

bool acpi_thermal_available(void)
{
    return false;
}

size_t acpi_thermal_zone_count(void)
{
    return 0U;
}

int acpi_thermal_read_max_mc(int32_t *out_temp_mc)
{
    (void)out_temp_mc;
    return -ENODEV;
}

#endif /* !UACPI_BAREBONES_MODE */
