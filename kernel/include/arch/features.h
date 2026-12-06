#ifndef ARCH_FEATURES_H
#define ARCH_FEATURES_H

/*
 * Architecture Feature Gates
 *
 * Explicit 0 or 1 definitions representing platform subsystem availability.
 * Defaults are per-architecture, but can be overridden by build flags.
 */

#ifndef OS01_HAS_VFS
#if defined(__x86_64__)
#define OS01_HAS_VFS        1
#elif defined(__aarch64__)
/* 2026-11-18: M4-remaining "aarch64 opens the VFS gate" — the arch-neutral
 * fs/ stack (vfs/devfs/ext2/fat/tmpfs/procfs), tty core and block layer now
 * link into the aarch64 product kernel.  /bin/init userspace stays behind
 * OS01_HAS_USERSPACE (still 0) until the aarch64 userland build chain
 * (crt0/linker/libc) exists. */
#define OS01_HAS_VFS        1
#else
#error "Unsupported architecture for OS01_HAS_VFS default"
#endif
#endif

#ifndef OS01_HAS_USERSPACE
#if defined(__x86_64__)
#define OS01_HAS_USERSPACE  1
#elif defined(__aarch64__)
/* 2026-11-19: M4-remaining product userspace — the aarch64 userland
 * build chain (crt0/linker/libc), the VFS-backed spawn and the product
 * exec path exist; /bin/init loads from the rootfs at boot-5. */
#define OS01_HAS_USERSPACE  1
#else
#error "Unsupported architecture for OS01_HAS_USERSPACE default"
#endif
#endif

/* OS01_HAS_NET: the lwIP-backed socket fd paths inside kernel/fs/file.c
 * (the lwIP includes + weak socket_free() fallback, the file_free()
 * socket teardown, and the file_read()/file_write() FD_SOCKET cases),
 * the 13 socket syscall table entries in kernel/syscall/dispatch.c and
 * the network service bring-up (net_device_init() / net_lwip_init()).
 *
 * 2026-12-05 (roadmap P2 task 2): the aarch64 PRODUCT kernel opens this
 * gate through its Kbuild flags (-DOS01_HAS_NET=$(ARCH_ENABLE_LWIP),
 * kernel/Makefile's aarch64 ALL_CFLAGS branch).  The bare header default
 * stays 0, so an aarch64 translation unit compiled without that flag —
 * the KERNEL_SELFTEST=1 variants and every standalone header probe —
 * keeps the frozen no-network contract.
 *
 * kernel/fs/poll.c is deliberately NOT gated: its FD_SOCKET branch
 * compiles on both architectures and is only runtime-unreachable when
 * no socket fd can exist (aarch64 selftest variants, where the socket
 * syscalls stay hidden behind OS01_SYSCALL_A64_SUBSET). */
#ifndef OS01_HAS_NET
#if defined(__x86_64__)
#define OS01_HAS_NET        1
#elif defined(__aarch64__)
#define OS01_HAS_NET        0
#else
#error "Unsupported architecture for OS01_HAS_NET default"
#endif
#endif

/* OS01_HAS_PCI / OS01_HAS_USB: device-node registration surfaces on top of
 * devfs (pci_devfs_register_all / usb_devfs_register_all).
 *
 * OS01_HAS_PCI is 1 on both architectures since the 2026-11-27 PCIe phase-1
 * landing (QEMU virt ECAM + DTB interrupt-map INTx + GICv2m MSI-X + AHCI).
 *
 * OS01_HAS_USB only gates usb_devfs_register_all() — i.e. the /dev/usb
 * attribute tree.  It does NOT gate the USB stack itself: the xHCI
 * controller core, the PCI frontend, MSC and HID are architecture-neutral
 * since 2026-11-28 and build into the aarch64 kernel too
 * (kernel/driver/xhci*.c).
 *
 * 2026-11-29: the gate opened on aarch64 as well.  driver/usb_devfs.c
 * joined the aarch64 source list, so aarch64 publishes the same per-device
 * attribute nodes as x86_64 and the user-space /bin/lsusb tool works on
 * both architectures.  The aarch64 HID path keeps its own /dev/keyboard
 * and /dev/mouse nodes through the shared input route
 * (kernel/arch/aarch64/boot/main.c). */
#ifndef OS01_HAS_PCI
#if defined(__x86_64__)
#define OS01_HAS_PCI        1
#elif defined(__aarch64__)
#define OS01_HAS_PCI        1
#else
#error "Unsupported architecture for OS01_HAS_PCI default"
#endif
#endif

#ifndef OS01_HAS_USB
#if defined(__x86_64__)
#define OS01_HAS_USB        1
#elif defined(__aarch64__)
#define OS01_HAS_USB        1
#else
#error "Unsupported architecture for OS01_HAS_USB default"
#endif
#endif

#if (OS01_HAS_VFS != 0 && OS01_HAS_VFS != 1)
#error "OS01_HAS_VFS must be explicitly defined as 0 or 1"
#endif

#if (OS01_HAS_USERSPACE != 0 && OS01_HAS_USERSPACE != 1)
#error "OS01_HAS_USERSPACE must be explicitly defined as 0 or 1"
#endif

#if (OS01_HAS_USERSPACE && !OS01_HAS_VFS)
#error "OS01_HAS_USERSPACE requires OS01_HAS_VFS"
#endif

#if (OS01_HAS_NET != 0 && OS01_HAS_NET != 1)
#error "OS01_HAS_NET must be explicitly defined as 0 or 1"
#endif

#if (OS01_HAS_PCI != 0 && OS01_HAS_PCI != 1)
#error "OS01_HAS_PCI must be explicitly defined as 0 or 1"
#endif

#if (OS01_HAS_USB != 0 && OS01_HAS_USB != 1)
#error "OS01_HAS_USB must be explicitly defined as 0 or 1"
#endif

/* Scheduler vruntime charging policy: x86_64 charges vruntime per schedule()
 * call, whereas aarch64 charges per delivered local tick in
 * kernel/arch/aarch64/cpu/sched_tick.c (charging in schedule() too would
 * double-bill each tick and couple vruntime to yield frequency). */
#ifndef OS01_SCHED_CHARGE_ON_SWITCH
#if defined(__aarch64__)
#define OS01_SCHED_CHARGE_ON_SWITCH 0
#elif defined(__x86_64__)
#define OS01_SCHED_CHARGE_ON_SWITCH 1
#else
#define OS01_SCHED_CHARGE_ON_SWITCH 1
#endif
#endif

/* Cross-CPU user-task pull in kernel/sched/balance.c (aarch64 IRQ-return
 * migratable user tasks, or its host test harness). */
#ifndef OS01_HAS_SCHED_USER_MIGRATION
#if defined(__aarch64__) || defined(SCHED_AARCH64_MIGRATION_HOST)
#define OS01_HAS_SCHED_USER_MIGRATION 1
#else
#define OS01_HAS_SCHED_USER_MIGRATION 0
#endif
#endif

/* Framebuffer writer-lease / snapshot subsystem (driver/fb_state.c). */
#ifndef OS01_HAS_FB_WRITER_LEASE
#if defined(__aarch64__)
#define OS01_HAS_FB_WRITER_LEASE 0
#elif defined(__x86_64__)
#define OS01_HAS_FB_WRITER_LEASE 1
#else
#define OS01_HAS_FB_WRITER_LEASE 0
#endif
#endif

/* Global tick handler performs per-CPU accounting and need_resched (x86_64).
 * On aarch64, per-CPU accounting lives in the local scheduler tick. */
#ifndef OS01_TICK_LOCAL_ACCOUNTING
#if defined(__aarch64__)
#define OS01_TICK_LOCAL_ACCOUNTING 0
#elif defined(__x86_64__)
#define OS01_TICK_LOCAL_ACCOUNTING 1
#else
#define OS01_TICK_LOCAL_ACCOUNTING 0
#endif
#endif

/* Idle task init_mm kernel-half layout metadata (PMMngr/_data/_rodata).
 * x86_64 populates init_mm from PMMngr; aarch64 runs idle on TTBR1. */
#ifndef OS01_HAS_INIT_MM_LAYOUT
#if defined(__aarch64__)
#define OS01_HAS_INIT_MM_LAYOUT 0
#elif defined(__x86_64__)
#define OS01_HAS_INIT_MM_LAYOUT 1
#else
#define OS01_HAS_INIT_MM_LAYOUT 0
#endif
#endif

#endif /* ARCH_FEATURES_H */
