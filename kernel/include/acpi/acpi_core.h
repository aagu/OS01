#ifndef _KERNEL_ACPI_CORE_H
#define _KERNEL_ACPI_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * OS01 ACPI / uACPI 7.0.0 core interface (spec: 2026-12-24-uacpi-aml-integration-design.md).
 *
 * When OS01_HAS_AML == 0, all public entry points degrade to inline stubs so
 * non-ACPI platforms (e.g. rpi5) and fallback builds link with zero symbols
 * from thirdpart/uacpi.
 */

typedef void (*arch_acpi_irq_trampoline_t)(void *slot);
typedef int (*acpi_ec_init_hook_t)(void);
typedef bool (*acpi_osi_policy_hook_t)(const char *name, bool default_supported);

#define ACPI_CRS_MAX_IRQS  8U
#define ACPI_CRS_MAX_MMIOS 8U

struct acpi_crs_irq {
    uint32_t gsi;
    uint8_t  trigger_mode; /* 0 = level, 1 = edge */
    uint8_t  polarity;     /* 0 = active-high, 1 = active-low, 2 = active-both */
    bool     shareable;
};

struct acpi_crs_mmio {
    uint64_t base;
    uint64_t length;
    bool     writable;
};

struct acpi_crs_resources {
    struct acpi_crs_irq  irqs[ACPI_CRS_MAX_IRQS];
    uint32_t             irq_count;
    struct acpi_crs_mmio mmios[ACPI_CRS_MAX_MMIOS];
    uint32_t             mmio_count;
};

/* Arch-specific OSL hooks implemented in kernel/arch/<arch>/acpi/acpi_arch.c. */
uint64_t arch_acpi_get_rsdp(void);
void    *arch_acpi_map(uint64_t phys_addr, size_t len);
void     arch_acpi_unmap(void *virt_addr, size_t len);

/*
 * ABS-S19: unified legacy I/O port access, width-parameterized (1/2/4 bytes)
 * instead of six per-width arch symbols. x86_64 provides strong
 * implementations in acpi_arch.c; architectures without a port space keep
 * the neutral -ENOTSUP weak defaults in kernel/acpi/uacpi_osal.c.
 */
int arch_acpi_io_read(uint16_t port, uint32_t width, uint32_t *out);
int arch_acpi_io_write(uint16_t port, uint32_t width, uint32_t value);

int arch_acpi_irq_install(uint32_t gsi, arch_acpi_irq_trampoline_t trampoline,
                          void *slot, void **out_handle);
int arch_acpi_irq_uninstall(uint32_t gsi, void *handle);

void aarch64_acpi_set_rsdp(uint64_t rsdp_phys);

#if defined(OS01_HAS_AML) && (OS01_HAS_AML != 0)

/*
 * Stage 0: initialize uACPI early table access (barebones-safe; requires only
 * get_rsdp, map, unmap, log). Returns 0 on success, negative errno on error.
 */
int  acpi_aml_init_early(void);
bool acpi_aml_early_available(void);

/*
 * Stage 1-2: initialize full uACPI 7.0.0 subsystem, load and initialize AML
 * namespace, and set interrupt model. Must run in a schedulable kernel thread
 * after slab, clocksource, and scheduler are active.
 */
int  acpi_aml_init_full(void);
int  acpi_aml_start_async(void);
bool acpi_aml_available(void);

/*
 * Resolve a PCI device's INTx GSI via ACPI _PRT (supports both direct GSI and
 * PCI Link Device _CRS). `pin` is 1..4 (INTA..INTD).
 * Returns 0 on hit, negative errno on miss/unavailable.
 */
int acpi_prt_route_gsi(uint16_t domain, uint8_t bus, uint8_t slot,
                       uint8_t pin, uint32_t *out_gsi);

/*
 * Query ACPI _CRS resources (Extended IRQ / IRQ and MMIO ranges) for the first
 * device matching _HID or _CID `hid`. Returns 0 on match, negative errno otherwise.
 */
int acpi_crs_find_by_hid(const char *hid, struct acpi_crs_resources *out);
int acpi_crs_probe_summary(void);

/*
 * Power management via uACPI (_S5 sleep state / FADT reset register).
 * On success these do not return; negative errno means caller should fall back.
 */
int acpi_power_off(void);
int acpi_power_reboot(void);

/*
 * Stage 3 (AML-4): fixed event handlers (power button -> deferred S5 on
 * ACPI_WQ_NOTIFY), optional EC init hook, _OSI policy hook, and GPE finalization.
 */
int      acpi_events_init(void);
uint64_t acpi_events_power_button_count(void);
int      acpi_ec_register_hook(acpi_ec_init_hook_t hook);
int      acpi_osi_set_policy_hook(acpi_osi_policy_hook_t hook);

#else /* !OS01_HAS_AML */

static inline int  acpi_aml_init_early(void)      { return -95; /* -ENOTSUP */ }
static inline bool acpi_aml_early_available(void) { return false; }
static inline int  acpi_aml_init_full(void)       { return -95; /* -ENOTSUP */ }
static inline int  acpi_aml_start_async(void)     { return 0; }
static inline bool acpi_aml_available(void)       { return false; }

static inline int acpi_prt_route_gsi(uint16_t domain, uint8_t bus, uint8_t slot,
                                     uint8_t pin, uint32_t *out_gsi)
{
    (void)domain;
    (void)bus;
    (void)slot;
    (void)pin;
    (void)out_gsi;
    return -95; /* -ENOTSUP */
}

static inline int acpi_crs_find_by_hid(const char *hid,
                                       struct acpi_crs_resources *out)
{
    (void)hid;
    (void)out;
    return -95; /* -ENOTSUP */
}

static inline int acpi_crs_probe_summary(void) { return 0; }

static inline int acpi_power_off(void)    { return -95; /* -ENOTSUP */ }
static inline int acpi_power_reboot(void) { return -95; /* -ENOTSUP */ }

static inline int      acpi_events_init(void)               { return 0; }
static inline uint64_t acpi_events_power_button_count(void) { return 0; }
static inline int acpi_ec_register_hook(acpi_ec_init_hook_t hook)
{
    (void)hook;
    return -95; /* -ENOTSUP */
}
static inline int acpi_osi_set_policy_hook(acpi_osi_policy_hook_t hook)
{
    (void)hook;
    return -95; /* -ENOTSUP */
}

#endif /* OS01_HAS_AML */

#endif /* _KERNEL_ACPI_CORE_H */
