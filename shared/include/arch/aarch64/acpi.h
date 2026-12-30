#ifndef OS01_SHARED_AARCH64_ACPI_H
#define OS01_SHARED_AARCH64_ACPI_H

#include <stdint.h>
#include <stdbool.h>

/* Minimal ACPI 2.0+ RSDP/XSDT/SPCR/MADT/GTDT/MCFG/IORT parser shared by
 * UEFI boot and the aarch64 kernel. Zero heap, zero UEFI headers.
 * Physical pointers are read directly, so every table referenced must lie
 * inside the caller's mapped window (max_phys, or 0 for unchecked). */

#define AARCH64_ACPI_SPCR_IFACE_PL011     0x03u
#define AARCH64_ACPI_SPCR_IFACE_SBSA_32   0x0Du
#define AARCH64_ACPI_SPCR_IFACE_SBSA      0x0Eu
#define AARCH64_ACPI_SPCR_IFACE_QCOM_GENI 0x13u
#define AARCH64_ACPI_DBG2_PORT_SERIAL     0x8000u

#define AARCH64_ACPI_GIC_MAX_REDIST_REGIONS 16u
#define AARCH64_ACPI_MAX_MCFG_ALLOCS        8u
#define AARCH64_ACPI_MAX_ITS                4u
#define AARCH64_ACPI_MAX_IORT_MAPS          16u
#define AARCH64_ACPI_MAX_SMMUV3             4u

struct aarch64_acpi_gic_region {
    uint64_t base;
    uint64_t size;
    bool     from_gicc;
};

struct aarch64_acpi_mcfg_alloc {
    uint64_t base_addr;
    uint16_t segment;
    uint8_t  bus_start;
    uint8_t  bus_end;
};

struct aarch64_acpi_its_desc {
    uint32_t its_id;
    uint64_t base_addr;
    uint64_t size;
};

struct aarch64_acpi_iort_map {
    uint32_t segment;
    uint32_t input_base;
    uint32_t id_count;
    uint32_t output_base;
    uint32_t its_id;
    bool     single_map;
};

struct aarch64_acpi_smmuv3_desc {
    uint64_t base_addr;
    uint32_t flags;
    uint32_t event_gsiv;
    uint32_t pri_gsiv;
    uint32_t gerr_gsiv;
    uint32_t sync_gsiv;
};

struct aarch64_acpi_info {
    uint64_t spcr_base;
    uint32_t spcr_gsiv;
    uint8_t  spcr_iface;
    uint64_t dbg2_base;
    uint8_t  dbg2_iface;
    uint64_t wdt_refresh_base;
    uint64_t wdt_control_base;
    uint64_t gicd_base;
    uint64_t gicc_base;
    uint64_t gicr_base;
    uint32_t gicr_len;
    uint8_t  gic_version;
    uint32_t gicr_region_count;
    struct aarch64_acpi_gic_region gicr_region[AARCH64_ACPI_GIC_MAX_REDIST_REGIONS];
    uint32_t cntp_ppi;
    uint32_t cntv_ppi;
    /* Caller-owned MPIDR destination table. When cpu_mpidr is NULL the
     * parser counts enabled CPUs into cpu_count without storing MPIDRs
     * (first pass of the two-pass discovery flow). */
    uint64_t *cpu_mpidr;
    uint32_t  cpu_mpidr_capacity;
    uint32_t  cpu_count;
    uint32_t  mcfg_count;
    struct aarch64_acpi_mcfg_alloc mcfg[AARCH64_ACPI_MAX_MCFG_ALLOCS];
    uint32_t  its_count;
    struct aarch64_acpi_its_desc its[AARCH64_ACPI_MAX_ITS];
    uint32_t  iort_map_count;
    struct aarch64_acpi_iort_map iort_maps[AARCH64_ACPI_MAX_IORT_MAPS];
    uint32_t  smmuv3_count;
    struct aarch64_acpi_smmuv3_desc smmuv3[AARCH64_ACPI_MAX_SMMUV3];
    /* Populated by UEFI acpi_early.c handoff planner/packer (AML-3). */
    bool      psci_use_hvc;
    bool      hw_reduced_acpi;
    bool      aml_packed;
    bool      tables_truncated;
    uint32_t  packed_table_count;
};

/* Returns 0 on success (RSDP+XSDT valid and any present MADT valid), -1 on
 * error (corrupt header, out-of-range table, duplicate MPIDR, or overflow of
 * cpu_mpidr_capacity when cpu_mpidr is non-NULL). Always zeroes *out before
 * filling it. */
int aarch64_acpi_parse(uint64_t rsdp_phys, uint64_t max_phys,
                       struct aarch64_acpi_info *out,
                       uint64_t *cpu_mpidr, uint32_t cpu_mpidr_capacity);

#endif
