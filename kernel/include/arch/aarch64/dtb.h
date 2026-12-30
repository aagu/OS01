#ifndef OS01_AARCH64_DTB_H
#define OS01_AARCH64_DTB_H

#include <stdint.h>
#include <stdbool.h>
#include <config/limits.h>

#define AARCH64_MPIDR_AFFINITY_MASK UINT64_C(0x000000ff00ffffff)
#define AARCH64_GIC_MAX_REDIST_REGIONS 16u
struct aarch64_gic_region {
    uint64_t base;
    uint64_t size;
    bool     from_gicc;
};
enum psci_conduit { PSCI_CONDUIT_NONE, PSCI_CONDUIT_SMC, PSCI_CONDUIT_HVC };
struct aarch64_topology {
    uint64_t *mpidr;
    uint32_t mpidr_capacity;
    uint32_t cpu_count;
    enum psci_conduit conduit;
    bool psci_compatible;
};
#define AARCH64_VIRTIO_MMIO_MAX 32   // QEMU virt exposes 32 virtio-mmio slots
struct aarch64_virtio_mmio_slot {
    uint64_t base;         /* device register window base (512-byte window) */
    uint32_t spi;          /* GIC SPI INTID (32 + DTB nr), 0 = unknown/poll */
    uint32_t trigger;      /* DTB interrupt flags (1 = edge, 4 = level), 0 = unknown */
    bool     dma_coherent; /* node carries a zero-length `dma-coherent` property */
};
struct aarch64_platform_info {
    struct aarch64_topology topology;
    uint64_t gicd_base, gicc_base, gicr_base, pl011_base;
    uint32_t cntp_ppi;
    uint32_t pl011_spi;    /* PL011 RX GIC SPI INTID (QEMU virt: 33) */
    uint32_t pl011_clock;  /* PL011 uartclk in Hz (0 if unspecified in DTB) */
    uint8_t gic_version;   /* 0/2 = GICv2, >=3 = GICv3/GICv4 */
    /* GICv3 discovery: complete GICD span and every redistributor region
     * from the `arm,gic-v3` reg property (spec §3.4.3 point 1/2). */
    uint64_t gicd_size;
    uint32_t gicr_stride;  /* bytes; 0 => driver default 0x20000 / VLPIS adaptive */
    uint32_t gicr_region_count;
    struct aarch64_gic_region gicr_region[AARCH64_GIC_MAX_REDIST_REGIONS];
    /* Optional virtio-mmio transport slots (QEMU virt: 0x0a000000 + i*0x200,
     * SPI 48 + i).  Collected, not validated against fixed constants: the
     * consumer probes MAGIC/VERSION/DEVICEID at runtime. */
    struct aarch64_virtio_mmio_slot virtio_mmio[AARCH64_VIRTIO_MMIO_MAX];
    uint32_t virtio_mmio_count;
    uint64_t mbox_base;    /* BCM2835/BCM2712 VideoCore mailbox MMIO base */
    uint64_t mbox_size;    /* BCM2835/BCM2712 VideoCore mailbox MMIO size */
    uint64_t pl031_base;   /* ARM PrimeCell PL031 RTC MMIO base (optional) */
    uint64_t pl031_size;   /* ARM PrimeCell PL031 RTC MMIO size */
    uint64_t wdt_refresh_base; /* ARM SBSA Generic Watchdog refresh frame (optional) */
    uint64_t wdt_control_base; /* ARM SBSA Generic Watchdog control frame (optional) */
    bool qemu_virt;        /* root compatible contains `linux,dummy-virt` */
};

/* 0 success; -1 malformed blob; -2 topology; -3 PSCI; -4 platform.
 * Every failure clears out when non-NULL. No hardware or global state. */
int aarch64_dtb_count_cpus(const void *blob, uint32_t size,
                           uint32_t *cpu_count_out);
int aarch64_dtb_parse(const void *blob, uint32_t size, uint64_t bsp,
                      struct aarch64_platform_info *out);
int aarch64_dtb_parse_for_console(const void *blob, uint32_t size,
                                  uint64_t bsp, uint64_t console_pa,
                                  bool firmware_configured,
                                  struct aarch64_platform_info *out);
struct boot_context;
void dtb_init(const struct boot_context *handoff);
const struct aarch64_topology *dtb_topology(void);
uint32_t dtb_cpu_count(void);
uint64_t dtb_mpidr(uint32_t i);
uint32_t mpidr_to_logical_id(uint64_t mpidr);
uint64_t dtb_gicd_base(void);
uint64_t dtb_gicc_base(void);
uint64_t dtb_gicr_base(void);
uint64_t dtb_gicd_size(void);
uint32_t dtb_gicr_stride(void);
uint32_t dtb_gicr_region_count(void);
uint64_t dtb_gicr_region_base(uint32_t index);
uint64_t dtb_gicr_region_size(uint32_t index);
bool dtb_gicr_region_from_gicc(uint32_t index);
uint8_t dtb_gic_version(void);
uint64_t dtb_pl011_base(void);
uint32_t dtb_pl011_spi(void);
uint32_t dtb_pl011_clock(void);
uint32_t dtb_cntp_ppi(void);
/* virtio-mmio transport slots discovered in the DTB (optional nodes). */
uint32_t dtb_virtio_mmio_count(void);
const struct aarch64_virtio_mmio_slot *dtb_virtio_mmio_get(uint32_t i);
uint64_t dtb_mbox_base(void);
uint64_t dtb_mbox_size(void);
uint64_t dtb_pl031_base(void);
uint64_t dtb_pl031_size(void);
uint64_t dtb_wdt_control_base(void);
uint64_t dtb_wdt_refresh_base(void);
uint32_t dtb_smmuv3_count(void);
uint64_t dtb_smmuv3_base(uint32_t i);
bool dtb_is_qemu_virt(void);
enum psci_conduit dtb_psci_conduit(void);
/* Legacy accessor encoding: SMC=0, HVC=1, unavailable=UINT32_MAX. */
uint32_t dtb_psci_method(void);

#endif
