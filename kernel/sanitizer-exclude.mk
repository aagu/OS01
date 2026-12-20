# ── sanitizer-exclude.mk — object-level de-instrumentation manifest ──
# Checked source lists drive which objects compile de-instrumented when
# KERNEL_UBSAN / KERNEL_KASAN are on.  Three groups, mutually exclusive:
#
#   SAN_RUNTIME_LIST       sanitizer runtime TUs (handlers must never
#                          re-enter their own instrumentation).
#   SAN_LOW_VA_LIST        TUs that dereference low-half (user/identity)
#                          VAs; the kernel-address shadow of any low VA is
#                          non-canonical (kasan_boot.c).
#   SAN_EARLY_STACK_LIST   TUs that run before the real shadow is
#                          installed (shared zero-shadow window); stack
#                          redzone writes are inline shadow stores, so
#                          these must not write the shared shadow.
#
# Pure data: kernel/Makefile includes this file, optionally re-includes a
# SANITIZER_EXCLUDE_FILE override on top (tests point that variable at a
# temporary manifest), then filters the groups by the actual source set,
# validates them and generates one specific compile rule per effective
# object.  Entries outside the current build (other architectures, modes
# that are off) are skipped by the intersection; a path that is neither
# skipped nor a real file is a parse-time error, as is any path claimed
# by two groups.

SAN_RUNTIME_LIST := \
    ubsan/ubsan.c \
    kasan/kasan.c \
    kasan/globals.c \
    kasan/kasan_boot.c \
    arch/x86_64/memory/kasan_shadow.c \
    arch/aarch64/boot/early_mmu.c \
    arch/aarch64/memory/kasan_shadow.c \
    arch/aarch64/memory/boot_direct_map.c \
    arch/aarch64/memory/runtime_tree.c

SAN_LOW_VA_LIST := \
    arch/x86_64/memory/uaccess.c \
    arch/x86_64/memory/pmm_arch.c \
    arch/aarch64/memory/uaccess.c \
    arch/aarch64/memory/pmm_arch.c \
    arch/aarch64/boot/main.c \
    arch/aarch64/memory/early_arena.c \
    arch/aarch64/memory/ram.c \
    arch/aarch64/platform/pl011.c \
    arch/aarch64/platform/boot_contract.c \
    arch/aarch64/platform/dtb.c \
    arch/aarch64/platform/dtb_parse.c \
    arch/aarch64/platform/dtb_parse_pcie.c \
    arch/aarch64/platform/dtb_parse_rp1.c \
    arch/aarch64/platform/dtb_parse_thermal.c \
    arch/aarch64/runtime/early_print.c \
    arch/aarch64/memory/device_window.c \
    arch/aarch64/memory/boot_mmio.c \
    arch/aarch64/driver/virtio_mmio.c

SAN_EARLY_STACK_LIST := \
    core/main.c \
    core/printk.c \
    core/panic.c \
    core/boot_failure.c \
    log/log.c \
    log/klog_ring.c \
    driver/logo.c \
    driver/serial_core.c \
    memory/pmm.c \
    memory/pmm_boot.c \
    memory/slab.c \
    arch/x86_64/driver/serial.c \
    arch/x86_64/intr/trap.c \
    arch/x86_64/platform/boot.c \
    arch/x86_64/memory/boot.c \
    arch/x86_64/memory/boot_direct_map.c \
    arch/x86_64/memory/vmm.c \
    arch/x86_64/runtime/printk_fb.c \
    arch/aarch64/boot/boot_percpu.c \
    arch/aarch64/memory/ram_core.c \
    arch/aarch64/intr/trap.c \
    arch/aarch64/cpu/features.c
