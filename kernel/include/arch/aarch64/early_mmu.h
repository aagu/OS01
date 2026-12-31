#ifndef OS01_AARCH64_EARLY_MMU_H
#define OS01_AARCH64_EARLY_MMU_H

#include <stdbool.h>
#include <stdint.h>
#include <arch/aarch64/boot_layout.h>

struct boot_context;

bool aarch64_boot_handoff_span_valid(uint64_t pa, uint32_t wire_size);
bool aarch64_boot_validate_handoff(const struct boot_context *ctx);
bool aarch64_boot_validate_handoff_at(uint64_t ctx_pa,
                                      const struct boot_context *ctx,
                                      const void *ext_base);

/* device_base/device_end: the early Device window (2 MiB-aligned),
 * from the parked boot_context handoff or the compile-time QEMU
 * constants (head.S resolves the fallback). */
void aarch64_build_boot_page_tables(uint64_t zeroed_tables[AARCH64_BOOT_PT_COUNT][512],
                                    uint64_t boot_base,
                                    uint64_t device_base,
                                    uint64_t device_end,
                                    const struct boot_context *ctx_pa);

/* M0 stage-2: map the chosen early_arena [base_pa, end_pa) into boot_page_tables
 * before pmm_init() writes PMM metadata. Pure table-mutation helper is exposed
 * for host tests; aarch64_early_mmu_map_arena() applies it to the live boot
 * tables via their high-half alias and invalidates TLBs. */
void aarch64_early_mmu_map_arena_into(uint64_t tables[AARCH64_BOOT_PT_COUNT][512],
                                      uint64_t base_pa,
                                      uint64_t end_pa);
void aarch64_early_mmu_map_arena(uint64_t base_pa, uint64_t end_pa);

/* Add one more Device window to the tables the builder above laid out:
 * the Device window itself when it sits above the identity map, or the
 * console's 2 MiB block when it lies outside that window. `table` is one
 * of the two reserved L2 pages and only matters for a window
 * above [0, AARCH64_BOOT_MAP_END): it is hung off the window's 1 GiB L1
 * slot, where blocks outside the window stay invalid; a second window in
 * the same slot extends the table already there. head.S validates the
 * window's shape before calling. */
void aarch64_build_boot_window(uint64_t zeroed_tables[AARCH64_BOOT_PT_COUNT][512], unsigned table,
                               uint64_t base, uint64_t end);

#endif
