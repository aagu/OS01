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

/* Arch-specific OSL hooks implemented in kernel/arch/<arch>/acpi/acpi_arch.c. */
uint64_t arch_acpi_get_rsdp(void);
void    *arch_acpi_map(uint64_t phys_addr, size_t len);
void     arch_acpi_unmap(void *virt_addr, size_t len);

#if defined(__aarch64__)
void     aarch64_acpi_set_rsdp(uint64_t rsdp_phys);
#endif

#if defined(OS01_HAS_AML) && (OS01_HAS_AML != 0)

/*
 * Stage 0: initialize uACPI early table access (barebones-safe; requires only
 * get_rsdp, map, unmap, log). Returns 0 on success, negative errno on error.
 */
int  acpi_aml_init_early(void);
bool acpi_aml_early_available(void);

#else /* !OS01_HAS_AML */

static inline int  acpi_aml_init_early(void)      { return -95; /* -ENOTSUP */ }
static inline bool acpi_aml_early_available(void) { return false; }

#endif /* OS01_HAS_AML */

#endif /* _KERNEL_ACPI_CORE_H */
