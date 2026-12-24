#include <acpi/acpi_core.h>
#include <errno.h>
#include <stddef.h>

#ifndef UACPI_BAREBONES_MODE

#include <uacpi/namespace.h>
#include <uacpi/resources.h>
#include <uacpi/status.h>
#include <uacpi/uacpi.h>
#include <uacpi/utilities.h>

typedef struct prt_root_match {
    uint16_t              target_seg;
    uint8_t               target_bus;
    uacpi_namespace_node *found;
} prt_root_match_t;

static uacpi_iteration_decision prt_match_root_cb(void *user,
                                                  uacpi_namespace_node *node,
                                                  uacpi_u32 depth)
{
    (void)depth;
    prt_root_match_t *m = (prt_root_match_t *)user;

    uacpi_u64 seg = 0;
    uacpi_u64 bbn = 0;
    (void)uacpi_eval_simple_integer(node, "_SEG", &seg);
    (void)uacpi_eval_simple_integer(node, "_BBN", &bbn);

    if ((uint16_t)seg == m->target_seg && (uint8_t)bbn == m->target_bus) {
        m->found = node;
        return UACPI_ITERATION_DECISION_BREAK;
    }
    return UACPI_ITERATION_DECISION_CONTINUE;
}

typedef struct prt_link_irq_ctx {
    uint32_t target_index;
    uint32_t current_index;
    bool     found;
    uint32_t gsi;
} prt_link_irq_ctx_t;

static uacpi_iteration_decision prt_link_irq_cb(void *user,
                                                uacpi_resource *res)
{
    prt_link_irq_ctx_t *ctx = (prt_link_irq_ctx_t *)user;

    if (res->type == UACPI_RESOURCE_TYPE_IRQ) {
        for (uacpi_u8 i = 0; i < res->irq.num_irqs; i++) {
            if (ctx->current_index == ctx->target_index) {
                ctx->gsi = (uint32_t)res->irq.irqs[i];
                ctx->found = true;
                return UACPI_ITERATION_DECISION_BREAK;
            }
            ctx->current_index++;
        }
    } else if (res->type == UACPI_RESOURCE_TYPE_EXTENDED_IRQ) {
        for (uacpi_u8 i = 0; i < res->extended_irq.num_irqs; i++) {
            if (ctx->current_index == ctx->target_index) {
                ctx->gsi = (uint32_t)res->extended_irq.irqs[i];
                ctx->found = true;
                return UACPI_ITERATION_DECISION_BREAK;
            }
            ctx->current_index++;
        }
    }
    return UACPI_ITERATION_DECISION_CONTINUE;
}

int acpi_prt_route_gsi(uint16_t domain, uint8_t bus, uint8_t slot,
                       uint8_t pin, uint32_t *out_gsi)
{
    if (!out_gsi || pin < 1U || pin > 4U || slot >= 32U)
        return -EINVAL;

#ifndef OS01_HOST_TEST
    if (!acpi_aml_available())
        return -ENOTSUP;
#endif

    static const uacpi_char *const pci_root_hids[] = {
        "PNP0A08",
        "PNP0A03",
        UACPI_NULL,
    };

    prt_root_match_t match = {
        .target_seg = domain,
        .target_bus = bus,
        .found = UACPI_NULL,
    };

    uacpi_status st = uacpi_find_devices_at(
        uacpi_namespace_root(), pci_root_hids, prt_match_root_cb, &match);
    if (uacpi_unlikely_error(st) || !match.found)
        return -ENOENT;

    uacpi_pci_routing_table *prt = UACPI_NULL;
    st = uacpi_get_pci_routing_table(match.found, &prt);
    if (uacpi_unlikely_error(st) || !prt)
        return -ENOENT;

    uint8_t target_pin = (uint8_t)(pin - 1U);
    int rc = -ENOENT;

    for (uacpi_size i = 0; i < prt->num_entries; i++) {
        const uacpi_pci_routing_table_entry *e = &prt->entries[i];
        uint32_t entry_slot = (uint32_t)(e->address >> 16) & 0xFFFFU;
        if (entry_slot != (uint32_t)slot || e->pin != target_pin)
            continue;

        if (e->source == UACPI_NULL) {
            *out_gsi = (uint32_t)e->index;
            rc = 0;
            break;
        }

        prt_link_irq_ctx_t lctx = {
            .target_index = (uint32_t)e->index,
            .current_index = 0,
            .found = false,
            .gsi = 0,
        };
        st = uacpi_for_each_device_resource(e->source, "_CRS",
                                            prt_link_irq_cb, &lctx);
        if (st == UACPI_STATUS_OK && lctx.found) {
            *out_gsi = lctx.gsi;
            rc = 0;
            break;
        }
    }

    uacpi_free_pci_routing_table(prt);
    return rc;
}

#else /* UACPI_BAREBONES_MODE */

int acpi_prt_route_gsi(uint16_t domain, uint8_t bus, uint8_t slot,
                       uint8_t pin, uint32_t *out_gsi)
{
    (void)domain;
    (void)bus;
    (void)slot;
    (void)pin;
    (void)out_gsi;
    return -ENOTSUP;
}

#endif /* !UACPI_BAREBONES_MODE */
