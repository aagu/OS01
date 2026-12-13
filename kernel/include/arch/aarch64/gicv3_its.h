/* kernel/include/arch/aarch64/gicv3_its.h — AArch64 GICv3 LPI & ITS driver API */
#ifndef OS01_AARCH64_GICV3_ITS_H
#define OS01_AARCH64_GICV3_ITS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <arch/regs.h>

struct boot_context;
struct pci_msi_domain_ops;

/* GICv3 LPI infrastructure (PROPBASER / PENDBASER / EnableLPIs). */
int  gicv3_lpi_init(void);
int  gicv3_lpi_init_cpu(uint32_t cpu_id);
void gicv3_lpi_dispatch(uint32_t intid, pt_regs_t *regs);

/* GICv3 ITS controller init (BSP + per-AP Collection MAPC/INVALL/SYNC). */
int  gicv3_its_init(const struct boot_context *bootctx);
int  gicv3_its_init_cpu(uint32_t cpu_id);
bool gicv3_its_ready(void);

/* PCI MSI/MSI-X domain backend ops (probed directly by the dispatcher in
 * pci_msi.c; no weak references anywhere). */
const struct pci_msi_domain_ops *gicv3_its_msi_domain_ops(void);

#ifdef OS01_HOST_TEST
struct gic_dev;
struct gicv3_redist_info;
struct aarch64_pcie_topology;

typedef void (*gicv3_its_cache_hook_fn)(void *va, size_t bytes);
typedef void (*gicv3_its_cwriter_hook_fn)(uint32_t its_idx, uint64_t cwriter_val);
typedef uint64_t (*gicv3_its_read64_hook_fn)(volatile void *base, uint32_t off, uint64_t raw_val);
typedef int  (*gicv3_its_mmio_map_fn)(uint64_t phys, uint64_t size, volatile void **out_va);
typedef int  (*gicv3_its_redist_lookup_fn)(uint32_t cpu, struct gicv3_redist_info *out);

void gicv3_its_reset_for_test(void);
void gicv3_its_set_gic_dev_for_test(struct gic_dev *dev);
void gicv3_its_set_topology_for_test(const struct aarch64_pcie_topology *topo);
void gicv3_its_set_redist_lookup_for_test(gicv3_its_redist_lookup_fn fn);
void gicv3_its_set_mmio_map_for_test(gicv3_its_mmio_map_fn fn);
void gicv3_its_set_cache_hooks_for_test(gicv3_its_cache_hook_fn flush_fn,
                                        gicv3_its_cache_hook_fn flush_inval_fn);
void gicv3_its_set_cwriter_hook_for_test(gicv3_its_cwriter_hook_fn fn);
void gicv3_its_set_read64_hook_for_test(gicv3_its_read64_hook_fn fn);

bool     gicv3_lpi_is_ready_for_test(void);
bool     gicv3_lpi_is_non_coherent_for_test(void);
uint8_t *gicv3_lpi_get_prop_table_for_test(void);
bool     gicv3_its_is_non_coherent_for_test(uint32_t its_idx);
void    *gicv3_its_get_cmd_queue_for_test(uint32_t its_idx);
uint32_t gicv3_its_get_l2_alloc_count_for_test(uint32_t its_idx);
#endif

#endif /* OS01_AARCH64_GICV3_ITS_H */
