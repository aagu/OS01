#ifndef OS01_AARCH64_ACPI_H
#define OS01_AARCH64_ACPI_H

#include <stdbool.h>
#include <stdint.h>

#define AARCH64_ACPI_SPCR_IFACE_PL011     0x03u
#define AARCH64_ACPI_SPCR_IFACE_SBSA      0x0Eu
#define AARCH64_ACPI_SPCR_IFACE_QCOM_GENI 0x13u
#define AARCH64_ACPI_GIC_MAX_REDIST_REGIONS 4u

struct aarch64_acpi_gic_region {
    uint64_t base;
    uint64_t size;   /* 0 = unknown (GICC distributor base); derive from CPUs */
};

struct aarch64_acpi_info {
    uint64_t spcr_base;
    uint32_t spcr_gsiv;
    uint8_t  spcr_iface;
    uint8_t  gic_version;
    uint64_t gicd_base;
    uint64_t gicc_base;
    uint64_t gicr_base;
    uint32_t gicr_len;
    uint32_t cntp_ppi;
    uint32_t cntv_ppi;
    uint32_t cpu_count;
    uint64_t *cpu_mpidr;
    uint32_t cpu_mpidr_capacity;
    /* Complete MADT GICR discovery ranges (type 0x0E) and/or the GICC
     * redistributor base (type 0x0B) — spec §3.4.3 point 1. */
    uint32_t gicr_region_count;
    struct aarch64_acpi_gic_region gicr_region[AARCH64_ACPI_GIC_MAX_REDIST_REGIONS];
};

/* Parse ACPI 2.0 RSDP -> XSDT -> SPCR / MADT(APIC) / GTDT within [0, max_phys).
 * Freestanding & host-linkable. Returns 0 on success, -1 on invalid tables. */
int aarch64_acpi_parse(uint64_t rsdp_phys, uint64_t max_phys,
                       struct aarch64_acpi_info *out);

#endif /* OS01_AARCH64_ACPI_H */
