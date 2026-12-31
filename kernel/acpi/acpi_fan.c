/*
 * kernel/acpi/acpi_fan.c — ACPI Fan driver (PNP0C0B / INTC1044 / INT3404)
 *
 * Bridges standard ACPI v4 (_FIF/_FPS/_FSL/_FST) and ACPI v1 (_ON/_OFF)
 * cooling fan devices into kernel/driver/fan.c (/dev/fan0).
 *
 * Concurrency contract:
 *   fan_write_impl() and fan_watchdog_cb() invoke dev->ops->set_raw() while
 *   holding spin_lock_irqsave(&dev->lock) (including timer softirq context).
 *   Therefore acpi_fan_op_set_raw() NEVER sleeps or invokes uACPI AML
 *   directly: it atomically stores target_raw/target_seq and coalesces a
 *   single pre-allocated acpi_work_item_t onto ACPI_WQ_NOTIFY.
 *
 * Graceful shutdown contract:
 *   On non-host builds, acpi_fan_probe() registers a lightweight UDM
 *   platform_driver/platform_device ("acpi-fan" / "acpi-fan-0") whose
 *   .shutdown callback invokes acpi_fan_shutdown() during 5-stage shutdown
 *   (device_shutdown_all()). acpi_fan_shutdown() calls fan_shutdown() to
 *   request failsafe 100% duty and then synchronously drains the queued
 *   work before IRQs are disabled and PSCI/ACPI poweroff executes.
 */

#include <acpi/acpi_fan.h>
#include <acpi/acpi_wq.h>
#include <driver/fan.h>
#include <errno.h>
#include <log/log.h>
#include <list.h>
#include <string.h>

#ifndef OS01_HOST_TEST
#include <bus/platform/platform.h>
#include <device/device.h>
#endif

uint32_t acpi_fan_map_duty_to_control(uint32_t duty_pct,
                                      bool fine_grain,
                                      uint32_t step_size,
                                      const uint32_t *fps_controls,
                                      size_t fps_count)
{
    if (duty_pct > 100U)
        duty_pct = 100U;

    if (fine_grain) {
        if (step_size <= 1U)
            return duty_pct;
        if (duty_pct == 0U)
            return 0U;
        uint32_t aligned = ((duty_pct + step_size - 1U) / step_size) * step_size;
        return aligned > 100U ? 100U : aligned;
    }

    if (fps_controls && fps_count > 0U) {
        if (duty_pct == 0U && fps_controls[0] == 0U)
            return 0U;
        for (size_t i = 0; i < fps_count; ++i) {
            if (fps_controls[i] >= duty_pct)
                return fps_controls[i];
        }
        return fps_controls[fps_count - 1U];
    }

    return duty_pct;
}

#ifndef UACPI_BAREBONES_MODE

#include <uacpi/namespace.h>
#include <uacpi/types.h>
#include <uacpi/uacpi.h>
#include <uacpi/utilities.h>

struct acpi_fan_state {
    uacpi_namespace_node *node;
    char                  name[5];
    acpi_fan_mode_t       mode;
    bool                  fine_grain;
    uint32_t              step_size;
    uint32_t              fps_controls[ACPI_FAN_MAX_FPS_LEVELS];
    size_t                fps_count;
    bool                  has_fst;
    int                   last_cix_mode;

    struct fan_device    *fan_dev;
    acpi_work_item_t      work_item;
    uint32_t              target_raw;
    uint32_t              target_seq;
    bool                  work_scheduled;
    bool                  available;
};

static struct acpi_fan_state s_acpi_fan;

static void acpi_fan_insert_fps_level(struct acpi_fan_state *st, uint32_t ctrl)
{
    if (ctrl > 100U)
        return;

    /* Deduplicate and maintain ascending order. */
    size_t pos = 0U;
    while (pos < st->fps_count && st->fps_controls[pos] < ctrl)
        pos++;
    if (pos < st->fps_count && st->fps_controls[pos] == ctrl)
        return;
    if (st->fps_count >= ACPI_FAN_MAX_FPS_LEVELS)
        return;

    for (size_t j = st->fps_count; j > pos; --j)
        st->fps_controls[j] = st->fps_controls[j - 1U];
    st->fps_controls[pos] = ctrl;
    st->fps_count++;
}

static void acpi_fan_parse_fif(struct acpi_fan_state *st)
{
    uacpi_object *pkg = UACPI_NULL;
    uacpi_status status = uacpi_eval_simple_typed(
        st->node, "_FIF", UACPI_OBJECT_PACKAGE_BIT, &pkg);
    if (status != UACPI_STATUS_OK || !pkg)
        return;

    uacpi_object_array arr;
    if (uacpi_object_get_package(pkg, &arr) == UACPI_STATUS_OK) {
        uacpi_u64 val = 0;
        if (arr.count >= 2U &&
            uacpi_object_get_integer(arr.objects[1], &val) == UACPI_STATUS_OK) {
            st->fine_grain = (val != 0ULL);
        }
        if (arr.count >= 3U &&
            uacpi_object_get_integer(arr.objects[2], &val) == UACPI_STATUS_OK) {
            st->step_size = (val > 100ULL) ? 100U : (uint32_t)val;
        }
    }
    uacpi_object_unref(pkg);
}

static void acpi_fan_parse_fps(struct acpi_fan_state *st)
{
    uacpi_object *pkg = UACPI_NULL;
    uacpi_status status = uacpi_eval_simple_typed(
        st->node, "_FPS", UACPI_OBJECT_PACKAGE_BIT, &pkg);
    if (status != UACPI_STATUS_OK || !pkg)
        return;

    uacpi_object_array arr;
    if (uacpi_object_get_package(pkg, &arr) == UACPI_STATUS_OK && arr.count >= 2U) {
        /* arr.objects[0] is Revision; arr.objects[1..N-1] are 5-int subpackages. */
        for (uacpi_size i = 1U; i < arr.count; ++i) {
            uacpi_object_array sub;
            if (uacpi_object_get_package(arr.objects[i], &sub) != UACPI_STATUS_OK)
                continue;
            if (sub.count < 5U)
                continue;
            uacpi_u64 ctrl = 0;
            if (uacpi_object_get_integer(sub.objects[0], &ctrl) == UACPI_STATUS_OK)
                acpi_fan_insert_fps_level(st, (uint32_t)ctrl);
        }
    }
    uacpi_object_unref(pkg);
}

static bool acpi_fan_read_fst_control(struct acpi_fan_state *st, uint32_t *out_ctrl)
{
    uacpi_object *pkg = UACPI_NULL;
    uacpi_status status = uacpi_eval_simple_typed(
        st->node, "_FST", UACPI_OBJECT_PACKAGE_BIT, &pkg);
    if (status != UACPI_STATUS_OK || !pkg)
        return false;

    bool ok = false;
    uacpi_object_array arr;
    if (uacpi_object_get_package(pkg, &arr) == UACPI_STATUS_OK && arr.count >= 2U) {
        uacpi_u64 ctrl = 0;
        if (uacpi_object_get_integer(arr.objects[1], &ctrl) == UACPI_STATUS_OK) {
            *out_ctrl = (ctrl > 100ULL) ? 100U : (uint32_t)ctrl;
            ok = true;
        }
    }
    uacpi_object_unref(pkg);
    return ok;
}

static int acpi_fan_apply_hw(struct acpi_fan_state *st, uint32_t raw)
{
    if (!st || !st->node)
        return -ENODEV;

    if (st->mode == ACPI_FAN_MODE_FSL) {
        uint32_t ctrl = acpi_fan_map_duty_to_control(
            raw, st->fine_grain, st->step_size, st->fps_controls, st->fps_count);
        uacpi_object *arg = uacpi_object_create_integer((uacpi_u64)ctrl);
        if (!arg)
            return -ENOMEM;

        uacpi_object *arg_list[1] = { arg };
        uacpi_object_array args = {
            .objects = arg_list,
            .count = 1U,
        };
        uacpi_status status = uacpi_execute(st->node, "_FSL", &args);
        uacpi_object_unref(arg);
        return (status == UACPI_STATUS_OK) ? 0 : -EIO;
    }

    if (st->mode == ACPI_FAN_MODE_ONOFF) {
        const char *method = (raw > 0U) ? "_ON" : "_OFF";
        uacpi_status status = uacpi_execute_simple(st->node, method);
        return (status == UACPI_STATUS_OK) ? 0 : -EIO;
    }

    if (st->mode == ACPI_FAN_MODE_CIX_EC) {
        int cix_mode = (raw <= 33U) ? 0 : (raw <= 66U) ? 1 : 2;
        if (cix_mode == st->last_cix_mode)
            return 0;
        const char *method = (cix_mode == 0) ? "SFMT" :
                             (cix_mode == 1) ? "SFAT" : "SFPF";
        uacpi_status status = uacpi_execute_simple(st->node, method);
        log_info("acpi: fan %s exec %s status=%s (%u) raw=%u\n",
                 st->name, method, uacpi_status_to_string(status),
                 (unsigned)status, (unsigned)raw);
        if (status == UACPI_STATUS_OK) {
            st->last_cix_mode = cix_mode;
            return 0;
        }
        return -EIO;
    }

    return -ENODEV;
}

static void acpi_fan_apply_work(void *ctx)
{
    struct acpi_fan_state *st = (struct acpi_fan_state *)ctx;
    if (!st)
        return;

    for (;;) {
        uint32_t seq = __atomic_load_n(&st->target_seq, __ATOMIC_ACQUIRE);
        uint32_t raw = __atomic_load_n(&st->target_raw, __ATOMIC_ACQUIRE);

        (void)acpi_fan_apply_hw(st, raw);

        __atomic_store_n(&st->work_scheduled, false, __ATOMIC_RELEASE);
        if (__atomic_load_n(&st->target_seq, __ATOMIC_ACQUIRE) == seq)
            break;
        if (__atomic_exchange_n(&st->work_scheduled, true, __ATOMIC_ACQ_REL))
            break;
    }
}

/*
 * Called by fan_write_impl() / fan_watchdog_cb() under dev->lock with IRQs
 * disabled. Must NEVER sleep or invoke uACPI AML directly.
 */
static int acpi_fan_op_set_raw(struct fan_device *dev, uint32_t raw)
{
    struct acpi_fan_state *st = (struct acpi_fan_state *)fan_get_priv(dev);
    if (!st || !st->node)
        return -ENODEV;

    __atomic_store_n(&st->target_raw, raw, __ATOMIC_RELEASE);
    __atomic_fetch_add(&st->target_seq, 1U, __ATOMIC_ACQ_REL);
    if (!__atomic_exchange_n(&st->work_scheduled, true, __ATOMIC_ACQ_REL)) {
        acpi_wq_schedule(ACPI_WQ_NOTIFY, &st->work_item, acpi_fan_apply_work, st);
    }
    return 0;
}

static int acpi_fan_op_get_raw(struct fan_device *dev, uint32_t *out_raw, bool *out_enabled)
{
    struct acpi_fan_state *st = (struct acpi_fan_state *)fan_get_priv(dev);
    if (!st || !st->node)
        return -ENODEV;

    uint32_t raw = __atomic_load_n(&st->target_raw, __ATOMIC_ACQUIRE);
    if (out_raw)
        *out_raw = raw;
    if (out_enabled)
        *out_enabled = (raw > 0U);
    return 0;
}

static const struct fan_ops s_acpi_fan_ops = {
    .set_raw = acpi_fan_op_set_raw,
    .get_raw = acpi_fan_op_get_raw,
};

#ifndef OS01_HOST_TEST
static struct platform_device s_acpi_fan_pdev;

static int acpi_fan_platform_probe(struct platform_device *pdev)
{
    (void)pdev;
    return 0;
}

static void acpi_fan_platform_shutdown(struct platform_device *pdev)
{
    (void)pdev;
    acpi_fan_shutdown();
}

static const char *const s_acpi_fan_compat[] = {
    "os01,acpi-fan",
    NULL,
};

static struct platform_driver s_acpi_fan_pdrv = {
    .driver = {
        .name = "acpi-fan",
    },
    .compat_table = s_acpi_fan_compat,
    .probe        = acpi_fan_platform_probe,
    .shutdown     = acpi_fan_platform_shutdown,
};

static void acpi_fan_register_udm_shutdown(void)
{
    int drv_rc = platform_driver_register(&s_acpi_fan_pdrv);
    if (drv_rc != 0 && drv_rc != -EEXIST) {
        log_warn("acpi: fan platform_driver_register failed (%d)\n", drv_rc);
        return;
    }

    memset(&s_acpi_fan_pdev, 0, sizeof(s_acpi_fan_pdev));
    device_init(&s_acpi_fan_pdev.dev, "acpi-fan-0", NULL);
    strncpy(s_acpi_fan_pdev.compatible, "os01,acpi-fan",
            sizeof(s_acpi_fan_pdev.compatible) - 1U);

    int reg_rc = platform_device_register(&s_acpi_fan_pdev);
    if (reg_rc != 0) {
        log_warn("acpi: fan platform_device_register failed (%d)\n", reg_rc);
        return;
    }

    int bind_rc = bus_bind_device(&s_acpi_fan_pdev.dev);
    if (bind_rc != 0) {
        log_warn("acpi: fan UDM bind failed (%d)\n", bind_rc);
    }
}
#endif /* !OS01_HOST_TEST */

static bool acpi_fan_has_child(uacpi_namespace_node *node, const char *child)
{
    uacpi_namespace_node *found = UACPI_NULL;
    return uacpi_namespace_node_find(node, child, &found) == UACPI_STATUS_OK &&
           found != UACPI_NULL;
}

static uacpi_iteration_decision acpi_fan_find_cb(
    void *user, uacpi_namespace_node *node, uacpi_u32 depth)
{
    (void)depth;
    struct acpi_fan_state *st = (struct acpi_fan_state *)user;

    if (acpi_fan_has_child(node, "_FSL")) {
        st->node = node;
        st->mode = ACPI_FAN_MODE_FSL;
    } else if (acpi_fan_has_child(node, "_ON") && acpi_fan_has_child(node, "_OFF")) {
        st->node = node;
        st->mode = ACPI_FAN_MODE_ONOFF;
    } else if (acpi_fan_has_child(node, "SFMT") &&
               acpi_fan_has_child(node, "SFAT") &&
               acpi_fan_has_child(node, "SFPF")) {
        st->node = node;
        st->mode = ACPI_FAN_MODE_CIX_EC;
    } else {
        return UACPI_ITERATION_DECISION_CONTINUE;
    }

    uacpi_object_name seg = uacpi_namespace_node_name(node);
    memcpy(st->name, seg.text, 4U);
    st->name[4] = '\0';
    return UACPI_ITERATION_DECISION_BREAK;
}

int acpi_fan_probe(void)
{
    memset(&s_acpi_fan, 0, sizeof(s_acpi_fan));
    s_acpi_fan.last_cix_mode = -1;
    list_init(&s_acpi_fan.work_item.node);
    s_acpi_fan.work_item.queued = false;

    uacpi_namespace_node *root = uacpi_namespace_root();
    if (!root)
        return 0;

    static const uacpi_char *const fan_hids[] = {
        "PNP0C0B",
        "INTC1044",
        "INT3404",
        UACPI_NULL,
    };

    uacpi_status status = uacpi_find_devices_at(
        root, fan_hids, acpi_fan_find_cb, &s_acpi_fan);
    if (uacpi_unlikely_error(status) || !s_acpi_fan.node) {
        static const uacpi_char *const cix_fan_hids[] = {
            "CIXHA015",
            UACPI_NULL,
        };
        status = uacpi_find_devices_at(
            root, cix_fan_hids, acpi_fan_find_cb, &s_acpi_fan);
        if (uacpi_unlikely_error(status) || !s_acpi_fan.node)
            return 0;
    }

    uint32_t initial_raw = 0U;
    if (s_acpi_fan.mode == ACPI_FAN_MODE_FSL) {
        acpi_fan_parse_fif(&s_acpi_fan);
        acpi_fan_parse_fps(&s_acpi_fan);
        s_acpi_fan.has_fst = acpi_fan_read_fst_control(&s_acpi_fan, &initial_raw);
    } else if (s_acpi_fan.mode == ACPI_FAN_MODE_CIX_EC) {
        initial_raw = 50U;
    }
    __atomic_store_n(&s_acpi_fan.target_raw, initial_raw, __ATOMIC_RELEASE);

    struct fan_config cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.driver_name        = "acpi-fan";
    cfg.pwm_max            = 100U;
    cfg.freq_hz            = 0U;
    cfg.default_inverted   = false;
    cfg.default_watchdog_s = 30U;
    cfg.failsafe_duty_pct  = 100U;
    cfg.ops                = &s_acpi_fan_ops;
    cfg.priv               = &s_acpi_fan;

    int rc = fan_register(&cfg, &s_acpi_fan.fan_dev);
    if (rc == -EEXIST) {
        log_info("acpi: fan %s skipped (/dev/fan0 already registered by platform driver)\n",
                 s_acpi_fan.name);
        s_acpi_fan.node = UACPI_NULL;
        s_acpi_fan.mode = ACPI_FAN_MODE_NONE;
        return 0;
    }
    if (rc != 0) {
        log_warn("acpi: fan %s fan_register failed (%d)\n", s_acpi_fan.name, rc);
        s_acpi_fan.node = UACPI_NULL;
        s_acpi_fan.mode = ACPI_FAN_MODE_NONE;
        return rc;
    }

    __atomic_store_n(&s_acpi_fan.available, true, __ATOMIC_RELEASE);
    log_info("acpi: fan %s bound /dev/fan0 (mode=%s, fine=%u, step=%u, fps=%u, init=%u)\n",
             s_acpi_fan.name,
             s_acpi_fan.mode == ACPI_FAN_MODE_FSL ? "v4-fsl" :
             s_acpi_fan.mode == ACPI_FAN_MODE_CIX_EC ? "cix-ec" : "v1-onoff",
             s_acpi_fan.fine_grain ? 1U : 0U,
             (unsigned)s_acpi_fan.step_size,
             (unsigned)s_acpi_fan.fps_count,
             (unsigned)initial_raw);

#ifndef OS01_HOST_TEST
    acpi_fan_register_udm_shutdown();
#endif
    return 0;
}

bool acpi_fan_available(void)
{
    return __atomic_load_n(&s_acpi_fan.available, __ATOMIC_ACQUIRE);
}

acpi_fan_mode_t acpi_fan_mode(void)
{
    return s_acpi_fan.mode;
}

void acpi_fan_shutdown(void)
{
    if (!s_acpi_fan.fan_dev)
        return;

    fan_shutdown(s_acpi_fan.fan_dev);

#ifdef OS01_HOST_TEST
    while (acpi_wq_run_one(ACPI_WQ_NOTIFY)) {
    }
#else
    (void)acpi_wq_wait_for_completion();
#endif
}

#ifdef OS01_HOST_TEST
void acpi_fan_reset_for_test(void)
{
    if (s_acpi_fan.fan_dev) {
        fan_test_reset();
        s_acpi_fan.fan_dev = NULL;
    }
    memset(&s_acpi_fan, 0, sizeof(s_acpi_fan));
    list_init(&s_acpi_fan.work_item.node);
}
#endif

#else /* UACPI_BAREBONES_MODE */

int acpi_fan_probe(void)
{
    return 0;
}

bool acpi_fan_available(void)
{
    return false;
}

acpi_fan_mode_t acpi_fan_mode(void)
{
    return ACPI_FAN_MODE_NONE;
}

void acpi_fan_shutdown(void)
{
}

#endif /* !UACPI_BAREBONES_MODE */
