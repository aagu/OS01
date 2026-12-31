#ifndef _ARCH_X86_64_BOOT_H
#define _ARCH_X86_64_BOOT_H

#include <stdint.h>

// Forward declaration — the full definition lives in <core/bootinfo.h>.
// The boot-stage helpers only need a pointer to the boot context; pulling
// the full definition (with all its sub-structs) here would create an
// unwanted include cycle with the arch headers.
struct boot_context;

// ── Boot-time x86 device-node registration ────────────────────
// Pulled out of kernel/core/main.c as part of the kernel-main refactor
// (Task 2).  Registers the keyboard, mouse, and framebuffer chrdevs that
// route through devfs.  Lives under arch/x86_64 because the drivers
// themselves are x86-only (port-I/O keyboard, PS/2 mouse, x86 framebuffer).
//
// The mouse branch is gated on subsys_status("mouse") == 1 or
// xhci_hid_mouse_bound() so USB-only mice still get /dev/mouse when i8042
// has no PS/2 mouse port.
//
// Call order in kernel_main:  fs_boot_prepare(); pty_init();
//                             x86_64_boot_device_nodes(); fs_boot_mounts();
//                             tty_boot_init(); fs_boot_probe_devfs();
// TTY wiring + /dev probe + devfs smoke test live in tty_boot_init()
// + fs_boot_probe_devfs() (Task 3).
int x86_64_boot_device_nodes(void);

/* RSDP physical address captured by x86_64_boot_controllers() for ACPI/APIC. */
extern uint64_t arch_boot_rsdp;

// ── Boot-stage helpers (Task 4) ────────────────────────────────
// The original kernel_main() carried three ordered boot blocks inline:
//   • early      — framebuffer Pos, x86_task_init_early, IDT, serial, NXE
//   • memory     — PMMngr boundaries, early FB + logo, pmm/vmm, FB remap
//   • subsystems — arch_boot_rsdp, arch_register_subsys, subsys_init_all
// Each is now a thin helper that takes the boot context by pointer for
// uniformity (some stages may not reference the pointer; that's fine —
// the parameter is reserved for future symmetry across the family of
// boot_xxx() helpers).  random_init() stays in kernel_main because it
// is a single-shot CSPRNG seed that logically lives next to the canary
// handoff check, not inside an arch-scoped stage.
void x86_64_boot_early(const struct boot_context *bootctx);
void x86_64_boot_memory(const struct boot_context *bootctx);
void x86_64_boot_controllers(const struct boot_context *bootctx);
void x86_64_boot_devices(const struct boot_context *bootctx);

/* Unconditional late selftest cases; conditional registrations
 * (x86_fork_truncate and sched_scan_wake at num_cpus >= 2,
 * dynamic_smp_last_cpu at num_cpus > 8) are added by the caller.
 * Validated at runtime by selftest_begin_run() against the real
 * registrations — keep it in step with selftest.c's late block
 * (monitor parked ⑥ added sched_accounting: 12). */
#ifndef ARCH_SELFTEST_EXPECTED_LATE
#define ARCH_SELFTEST_EXPECTED_LATE 12U
#endif

static inline const struct boot_context *
x86_64_boot_context_virt(const struct boot_context *bootctx)
{
    uintptr_t addr = (uintptr_t)bootctx;
    if (addr == 0U)
        return (const struct boot_context *)0;
    if (addr < UINT64_C(0xffff800000000000))
        return (const struct boot_context *)(addr + UINT64_C(0xffff800000000000));
    return bootctx;
}

static inline unsigned int arch_selftest_expected_late(void) {
    return ARCH_SELFTEST_EXPECTED_LATE;
}

#endif // _ARCH_X86_64_BOOT_H
