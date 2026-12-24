#include <acpi/acpi_core.h>
#include <acpi/acpi_wq.h>
#include <errno.h>
#include <log/log.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if !defined(UACPI_BAREBONES_MODE) && !defined(UACPI_REDUCED_HARDWARE)

#include <uacpi/event.h>
#include <uacpi/osi.h>
#include <uacpi/status.h>

static acpi_work_item_t      *s_pwrbtn_work = NULL;
static uint64_t               s_pwrbtn_count = 0;
static uint8_t                s_pwrbtn_pending = 0;
static acpi_ec_init_hook_t    s_ec_hook = NULL;
static acpi_osi_policy_hook_t s_osi_hook = NULL;

static void acpi_power_button_work(void *ctx)
{
    (void)ctx;
    log_info("acpi: power button event -> S5 poweroff\n");

    int rc = acpi_power_off();
    if (rc != 0) {
        log_warn("acpi: power button S5 poweroff failed (%d)\n", rc);
        __atomic_store_n(&s_pwrbtn_pending, 0u, __ATOMIC_RELEASE);
    }
}

static uacpi_interrupt_ret acpi_power_button_isr(uacpi_handle ctx)
{
    (void)ctx;
    __atomic_fetch_add(&s_pwrbtn_count, 1u, __ATOMIC_RELAXED);

    if (__atomic_exchange_n(&s_pwrbtn_pending, 1u, __ATOMIC_ACQ_REL) == 0u) {
        acpi_work_item_t *item =
            __atomic_load_n(&s_pwrbtn_work, __ATOMIC_ACQUIRE);
        if (item) {
            acpi_wq_schedule(ACPI_WQ_NOTIFY, item, acpi_power_button_work, NULL);
        } else {
            __atomic_store_n(&s_pwrbtn_pending, 0u, __ATOMIC_RELEASE);
        }
    }

    return UACPI_INTERRUPT_HANDLED;
}

static uacpi_bool acpi_osi_bridge(const uacpi_char *name, uacpi_bool supported)
{
    acpi_osi_policy_hook_t hook =
        __atomic_load_n(&s_osi_hook, __ATOMIC_ACQUIRE);
    if (!hook)
        return supported;

    return hook(name, supported ? true : false) ? UACPI_TRUE : UACPI_FALSE;
}

int acpi_ec_register_hook(acpi_ec_init_hook_t hook)
{
    __atomic_store_n(&s_ec_hook, hook, __ATOMIC_RELEASE);
    return 0;
}

int acpi_osi_set_policy_hook(acpi_osi_policy_hook_t hook)
{
    __atomic_store_n(&s_osi_hook, hook, __ATOMIC_RELEASE);
    uacpi_status st = uacpi_set_interface_query_handler(
        hook ? acpi_osi_bridge : UACPI_NULL);
    return uacpi_unlikely_error(st) ? -EIO : 0;
}

uint64_t acpi_events_power_button_count(void)
{
    return __atomic_load_n(&s_pwrbtn_count, __ATOMIC_RELAXED);
}

int acpi_events_init(void)
{
    if (!__atomic_load_n(&s_pwrbtn_work, __ATOMIC_ACQUIRE)) {
        acpi_work_item_t *item = acpi_wq_create_item();
        if (!item) {
            log_warn("acpi: failed to allocate power button work item\n");
            return -ENOMEM;
        }
        __atomic_store_n(&s_pwrbtn_work, item, __ATOMIC_RELEASE);
    }

    uacpi_status st = uacpi_install_fixed_event_handler(
        UACPI_FIXED_EVENT_POWER_BUTTON, acpi_power_button_isr, UACPI_NULL);
    if (uacpi_unlikely_error(st)) {
        log_warn("acpi: power button fixed event install returned: %s\n",
                 uacpi_status_to_string(st));
    } else {
        log_info("acpi: power button fixed event installed\n");
    }

    acpi_ec_init_hook_t ec_hook = __atomic_load_n(&s_ec_hook, __ATOMIC_ACQUIRE);
    if (ec_hook) {
        int ec_rc = ec_hook();
        if (ec_rc != 0)
            log_warn("acpi: EC init hook returned %d\n", ec_rc);
    }

    st = uacpi_finalize_gpe_initialization();
    if (uacpi_unlikely_error(st)) {
        log_warn("acpi: uacpi_finalize_gpe_initialization failed: %s\n",
                 uacpi_status_to_string(st));
        return -EIO;
    }

    log_info("acpi: GPE initialization finalized\n");
    return 0;
}

#else /* UACPI_BAREBONES_MODE || UACPI_REDUCED_HARDWARE */

int acpi_events_init(void)
{
    return 0;
}

uint64_t acpi_events_power_button_count(void)
{
    return 0;
}

int acpi_ec_register_hook(acpi_ec_init_hook_t hook)
{
    (void)hook;
    return -ENOTSUP;
}

int acpi_osi_set_policy_hook(acpi_osi_policy_hook_t hook)
{
    (void)hook;
    return -ENOTSUP;
}

#endif /* !UACPI_BAREBONES_MODE && !UACPI_REDUCED_HARDWARE */
