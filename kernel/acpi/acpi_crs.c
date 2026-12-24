#include <acpi/acpi_core.h>
#include <errno.h>
#include <stddef.h>

#ifndef OS01_HOST_TEST
#include <log/log.h>
#endif

#ifndef UACPI_BAREBONES_MODE

#include <uacpi/namespace.h>
#include <uacpi/resources.h>
#include <uacpi/status.h>
#include <uacpi/uacpi.h>
#include <uacpi/utilities.h>

static void crs_zero_resources(struct acpi_crs_resources *out)
{
    uint8_t *p = (uint8_t *)out;
    for (size_t i = 0; i < sizeof(*out); i++)
        p[i] = 0;
}

static void crs_add_irq(struct acpi_crs_resources *out, uint32_t gsi,
                        uint8_t trigger_mode, uint8_t polarity, bool shareable)
{
    if (out->irq_count >= ACPI_CRS_MAX_IRQS)
        return;
    struct acpi_crs_irq *e = &out->irqs[out->irq_count++];
    e->gsi = gsi;
    e->trigger_mode = trigger_mode;
    e->polarity = polarity;
    e->shareable = shareable;
}

static void crs_add_mmio(struct acpi_crs_resources *out, uint64_t base,
                         uint64_t length, bool writable)
{
    if (length == 0u || out->mmio_count >= ACPI_CRS_MAX_MMIOS)
        return;
    struct acpi_crs_mmio *e = &out->mmios[out->mmio_count++];
    e->base = base;
    e->length = length;
    e->writable = writable;
}

static uacpi_iteration_decision crs_collect_cb(void *user, uacpi_resource *res)
{
    struct acpi_crs_resources *out = (struct acpi_crs_resources *)user;

    switch (res->type) {
    case UACPI_RESOURCE_TYPE_EXTENDED_IRQ:
        for (uacpi_u8 i = 0; i < res->extended_irq.num_irqs; i++) {
            crs_add_irq(out,
                        (uint32_t)res->extended_irq.irqs[i],
                        (uint8_t)res->extended_irq.triggering,
                        (uint8_t)res->extended_irq.polarity,
                        res->extended_irq.sharing != 0);
        }
        break;
    case UACPI_RESOURCE_TYPE_IRQ:
        for (uacpi_u8 i = 0; i < res->irq.num_irqs; i++) {
            crs_add_irq(out,
                        (uint32_t)res->irq.irqs[i],
                        (uint8_t)res->irq.triggering,
                        (uint8_t)res->irq.polarity,
                        res->irq.sharing != 0);
        }
        break;
    case UACPI_RESOURCE_TYPE_FIXED_MEMORY32:
        crs_add_mmio(out,
                     (uint64_t)res->fixed_memory32.address,
                     (uint64_t)res->fixed_memory32.length,
                     res->fixed_memory32.write_status != 0);
        break;
    case UACPI_RESOURCE_TYPE_MEMORY32:
        crs_add_mmio(out,
                     (uint64_t)res->memory32.minimum,
                     (uint64_t)res->memory32.length,
                     res->memory32.write_status != 0);
        break;
    case UACPI_RESOURCE_TYPE_ADDRESS32:
        if (res->address32.common.type == UACPI_RANGE_MEMORY &&
            res->address32.address_length > 0u) {
            crs_add_mmio(out,
                         (uint64_t)res->address32.minimum +
                             (uint64_t)res->address32.translation_offset,
                         (uint64_t)res->address32.address_length,
                         true);
        }
        break;
    case UACPI_RESOURCE_TYPE_ADDRESS64:
        if (res->address64.common.type == UACPI_RANGE_MEMORY &&
            res->address64.address_length > 0u) {
            crs_add_mmio(out,
                         (uint64_t)res->address64.minimum +
                             (uint64_t)res->address64.translation_offset,
                         (uint64_t)res->address64.address_length,
                         true);
        }
        break;
    default:
        break;
    }

    return UACPI_ITERATION_DECISION_CONTINUE;
}

typedef struct crs_find_ctx {
    struct acpi_crs_resources *out;
    bool                       found;
} crs_find_ctx_t;

static uacpi_iteration_decision crs_match_hid_cb(void *user,
                                                 uacpi_namespace_node *node,
                                                 uacpi_u32 depth)
{
    (void)depth;
    crs_find_ctx_t *ctx = (crs_find_ctx_t *)user;

    uacpi_status st = uacpi_for_each_device_resource(
        node, "_CRS", crs_collect_cb, ctx->out);
    if (st == UACPI_STATUS_OK) {
        ctx->found = true;
        return UACPI_ITERATION_DECISION_BREAK;
    }
    return UACPI_ITERATION_DECISION_CONTINUE;
}

int acpi_crs_find_by_hid(const char *hid, struct acpi_crs_resources *out)
{
    if (!hid || !hid[0] || !out)
        return -EINVAL;

#ifndef OS01_HOST_TEST
    if (!acpi_aml_available())
        return -ENOTSUP;
#endif

    crs_zero_resources(out);

    const uacpi_char *hids[2] = { hid, UACPI_NULL };
    crs_find_ctx_t ctx = {
        .out = out,
        .found = false,
    };

    uacpi_status st = uacpi_find_devices_at(
        uacpi_namespace_root(), hids, crs_match_hid_cb, &ctx);
    if (uacpi_unlikely_error(st) || !ctx.found)
        return -ENOENT;

    return 0;
}

typedef struct crs_summary_ctx {
    uint32_t devices;
    uint32_t irqs;
    uint32_t mmios;
} crs_summary_ctx_t;

static uacpi_iteration_decision crs_count_res_cb(void *user,
                                                 uacpi_resource *res)
{
    crs_summary_ctx_t *sum = (crs_summary_ctx_t *)user;

    switch (res->type) {
    case UACPI_RESOURCE_TYPE_EXTENDED_IRQ:
        sum->irqs += (uint32_t)res->extended_irq.num_irqs;
        break;
    case UACPI_RESOURCE_TYPE_IRQ:
        sum->irqs += (uint32_t)res->irq.num_irqs;
        break;
    case UACPI_RESOURCE_TYPE_FIXED_MEMORY32:
    case UACPI_RESOURCE_TYPE_MEMORY32:
        sum->mmios++;
        break;
    case UACPI_RESOURCE_TYPE_ADDRESS32:
        if (res->address32.common.type == UACPI_RANGE_MEMORY &&
            res->address32.address_length > 0u)
            sum->mmios++;
        break;
    case UACPI_RESOURCE_TYPE_ADDRESS64:
        if (res->address64.common.type == UACPI_RANGE_MEMORY &&
            res->address64.address_length > 0u)
            sum->mmios++;
        break;
    default:
        break;
    }

    return UACPI_ITERATION_DECISION_CONTINUE;
}

static uacpi_iteration_decision crs_probe_dev_cb(void *user,
                                                 uacpi_namespace_node *node,
                                                 uacpi_u32 depth)
{
    (void)depth;
    crs_summary_ctx_t *sum = (crs_summary_ctx_t *)user;
    uint32_t before_irqs = sum->irqs;
    uint32_t before_mmios = sum->mmios;

    uacpi_status st = uacpi_for_each_device_resource(
        node, "_CRS", crs_count_res_cb, sum);
    if (st == UACPI_STATUS_OK &&
        (sum->irqs > before_irqs || sum->mmios > before_mmios)) {
        sum->devices++;
    }
    return UACPI_ITERATION_DECISION_CONTINUE;
}

int acpi_crs_probe_summary(void)
{
#ifndef OS01_HOST_TEST
    if (!acpi_aml_available())
        return -ENOTSUP;
#endif

    crs_summary_ctx_t sum = { 0, 0, 0 };
    (void)uacpi_namespace_for_each_child(
        uacpi_namespace_root(),
        crs_probe_dev_cb,
        UACPI_NULL,
        UACPI_OBJECT_DEVICE_BIT,
        UACPI_MAX_DEPTH_ANY,
        &sum);

#ifndef OS01_HOST_TEST
    log_info("acpi: _CRS summary devices=%u irqs=%u mmios=%u\n",
             sum.devices, sum.irqs, sum.mmios);
#endif
    return 0;
}

#else /* UACPI_BAREBONES_MODE */

int acpi_crs_find_by_hid(const char *hid, struct acpi_crs_resources *out)
{
    (void)hid;
    (void)out;
    return -ENOTSUP;
}

int acpi_crs_probe_summary(void)
{
    return 0;
}

#endif /* !UACPI_BAREBONES_MODE */
