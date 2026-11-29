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
 * socket teardown, and the file_read()/file_write() FD_SOCKET cases).
 * aarch64 does not build lwIP yet, so those blocks are compiled out
 * while the fs syscalls stay hidden behind OS01_SYSCALL_A64_SUBSET's
 * non-fs entries.
 *
 * kernel/fs/poll.c is deliberately NOT gated: its FD_SOCKET branch
 * compiles on both architectures and is only runtime-unreachable on
 * aarch64, where no socket fd can exist because the socket syscalls stay
 * hidden behind OS01_SYSCALL_A64_SUBSET. */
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

#endif /* ARCH_FEATURES_H */
