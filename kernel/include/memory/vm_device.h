#ifndef _KERNEL_VM_DEVICE_H
#define _KERNEL_VM_DEVICE_H

#include <stdint.h>

/* ── Semantic device-mapping request (mm-architecture-boundaries) ──
 *
 * A device mmap request crosses the device → VFS → MM boundary.  The
 * request carries SEMANTIC information only: the first page's physical
 * address plus which memory class the device pages belong to.  Hardware
 * descriptor encodings (x86 PCD/PWT, ARM descriptor attributes) are
 * derived by the owning architecture's commit side, so no PTE word can
 * leak across the device/VFS/MM boundary.
 *
 *   UC (uncacheable):     device registers and conservative MMIO fallback.
 *   WB (write-back):      ordinary RAM behind a device BAR.
 *   WC (write-combining): linear framebuffer VRAM (x86_64 PAT WC /
 *                         AArch64 Normal Inner/Outer Non-Cacheable).
 */
enum vm_device_cache {
    VM_DEVICE_CACHE_UC = 0,
    VM_DEVICE_CACHE_WB = 1,
    VM_DEVICE_CACHE_WC = 2,
};

#endif /* _KERNEL_VM_DEVICE_H */
