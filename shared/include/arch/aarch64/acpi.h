#ifndef OS01_AARCH64_ACPI_H
#define OS01_AARCH64_ACPI_H

#include <stdbool.h>
#include <stdint.h>

#define AARCH64_ACPI_SPCR_IFACE_PL011     0x03u
#define AARCH64_ACPI_SPCR_IFACE_SBSA      0x0Eu
#define AARCH64_ACPI_SPCR_IFACE_QCOM_GENI 0x13u
#define AARCH64_ACPI_GIC_MAX_REDIST_REGIONS 4u
#define AARCH64_ACPI_MAX_MCFG_ALLOCS 8u

struct aarch64_acpi_mcfg_alloc {
    uint64_t base_addr; /* Raw MCFG Bus-0 ECAM physical base address (PCI Firmware Spec §4.1.2) */
    uint16_t segment;
    uint8_t  bus_start;
    uint8_t  bus_end;
};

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
    uint32_t mcfg_count;
    struct aarch64_acpi_mcfg_alloc mcfg[AARCH64_ACPI_MAX_MCFG_ALLOCS];
};

/* Parse ACPI 2.0 RSDP -> XSDT -> SPCR / MADT(APIC) / GTDT / optional MCFG
 * within [0, max_phys).
 * Freestanding & host-linkable. Returns 0 on success, -1 on invalid tables.
 *
 * `*out` is fully zeroed before parsing (an uninitialized caller struct is
 * safe).  The logical-CPU MPIDR table is an explicit parameter rather than
 * being read out of `*out`: pass `cpu_mpidr == NULL` for a count-only parse
 * (cpu_count is still populated), or a caller-owned array of at least
 * `cpu_mpidr_capacity` entries to also collect the per-CPU MPIDRs.  The table
 * and its capacity are recorded back into `out->cpu_mpidr`/
 * `out->cpu_mpidr_capacity`. */
int aarch64_acpi_parse(uint64_t rsdp_phys, uint64_t max_phys,
                       struct aarch64_acpi_info *out,
                       uint64_t *cpu_mpidr, uint32_t cpu_mpidr_capacity);

#endif /* OS01_AARCH64_ACPI_H */
