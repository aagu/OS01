# ── Architecture ────────────────────────────────────────────
# ARCH is supplied by the root artifact rules (mk/components/kernel.mk for
# x86_64, mk/components/image.mk for aarch64) — the kernel never selects an
# architecture by default.
ARCHDIR     := arch/$(ARCH)

# ── Profile-only contract ───────────────────────────────────
# The root Makefile is the only supported entry; component Makefiles
# require OS01_PROFILE_FILE at parse time. Build dir and toolchain come
# from the selected profile (KERNEL_BUILD_DIR).
LOCAL_MAKEFILE := $(abspath $(lastword $(MAKEFILE_LIST)))
ifeq ($(strip $(OS01_PROFILE_FILE)),)
$(error invoke from the repository root: make PROFILE=x86_64-clang <target>)
endif
ifeq ($(wildcard $(OS01_PROFILE_FILE)),)
$(error OS01_PROFILE_FILE='$(OS01_PROFILE_FILE)' does not exist; invoke from the repository root)
endif
include $(OS01_PROFILE_FILE)
BUILD_DIR := $(KERNEL_BUILD_DIR)

# ── Load architecture configuration ────────────────────────
include $(ARCHDIR)/make.config

# Toolchain picks are architecture-specific and live in arch/<arch>/make.config.
# Keep the generic kernel Makefile free from arch-specific compiler/linker logic.
# x86_64 gets EFFECTIVE_CC/OBJ_CPY from the profile's clang.mk; aarch64 falls
# back to its own CC (from make.config) and llvm-objcopy here.
EFFECTIVE_CC ?= $(CC)
OBJ_CPY ?= llvm-objcopy

# ── KERNEL_KASAN triple retarget ───────────────────────────
# -fsanitize=kernel-address is rejected by the clang driver for the
# freestanding x86_64-unknown-none triple (probe: docs/superpowers/plans/
# 2026-11-22-ubsan-kasan.md) — it needs a linux triple.  The retarget lives
# HERE, kernel-only: the profile is included directly by every component
# sub-make, so a root-level override would leak the linux triple into the
# user/UEFI builds, and TARGET_TRIPLE never crosses the controlled sub-make
# boundary.  The substitution is a no-op string replace for aarch64 (its
# EFFECTIVE_CC carries no x86_64-unknown-none --target).  The .cflags stamp
# records EFFECTIVE_CC, so the flags-cache contract sees the retarget.
ifeq ($(KERNEL_KASAN),1)
ifneq ($(filter x86_64,$(ARCH)),)
EFFECTIVE_CC := $(subst --target=x86_64-unknown-none,--target=x86_64-unknown-linux-gnu,$(EFFECTIVE_CC))
else ifneq ($(filter aarch64,$(ARCH)),)
EFFECTIVE_CC := $(subst aarch64-none-elf,aarch64-unknown-linux-gnu,$(EFFECTIVE_CC))
endif
endif

# Kernel headers path (relative to kernel/ CWD)
KERNEL_HEADERS := include

# ── Source discovery via wildcard (no manual lists!) ───────
# All paths are relative to kernel/ (CWD after make -C kernel)
#
# Arch gate: aarch64 selects only these architecture-neutral sources.
# Architecture implementation files are collected once via ARCH_C_SOURCES.

# DRIVER_MODEL_FAULT — driver-model matrix fault fixture (Task 11).
# project.mk validates DRIVER_MODEL_FAULT and rejects conflict combinations.
# Pass the value to C as a string token so test_fault.h can switch on it.
# `none` is the canonical build and excludes device/test_fault.c from
# the source list so a normal kernel build is byte-identical to one
# without DRIVER_MODEL_FAULT (matches the brief's normal-before/after hash
# invariant).  KERNEL_TEST_FAULT_C_SOURCES is defined here so the
# wildcard collection below picks up test_fault.c when DRIVER_MODEL_FAULT is
# non-none.  The ALL_CFLAGS additions are appended AFTER ALL_CFLAGS is
# defined below (see DRIVER_MODEL_FAULT_FLAGS block after ALL_CFLAGS).
ifneq ($(filter none,$(DRIVER_MODEL_FAULT)),)
ifeq ($(ARCH)-$(KERNEL_SELFTEST),x86_64-1)
DRIVER_MODEL_FAULT_FLAGS := -DOS01_TEST_FAULT=1 '-DDRIVER_MODEL_FAULT_NAME="none"'
KERNEL_TEST_FAULT_C_SOURCES := device/test_fault.c
else
KERNEL_TEST_FAULT_C_SOURCES :=
DRIVER_MODEL_FAULT_FLAGS := -UOS01_TEST_FAULT
endif
else
DRIVER_MODEL_FAULT_FLAGS := -DOS01_TEST_FAULT=1 '-DDRIVER_MODEL_FAULT_NAME="$(DRIVER_MODEL_FAULT)"'
KERNEL_TEST_FAULT_C_SOURCES := device/test_fault.c
endif

# FB_RESOLUTION_TEST — test-only framebuffer fault surface (Task 9).
# driver/fb_test.c provides /dev/fbtest; it is added to the source list and
# compiled with -DFB_RESOLUTION_TEST=1 ONLY for the resolution-test variant.
# Production keeps it out of the wildcard so no injection symbol is linked.
ifeq ($(FB_RESOLUTION_TEST),1)
KERNEL_FB_TEST_C_SOURCES := driver/fb_test.c
FB_RESOLUTION_TEST_FLAGS := -DFB_RESOLUTION_TEST=1
else
KERNEL_FB_TEST_C_SOURCES :=
FB_RESOLUTION_TEST_FLAGS :=
endif

# ── KERNEL_UBSAN / KERNEL_KASAN — sanitizer runtime + probe fixture ──
# Sources selected ONLY when the knobs are on: the normal build links no
# sanitizer runtime and no probe fixture at all (mirrors the fault_probe
# pattern).  The runtime objects are compiled through object-specific rules
# below (they override the %.c pattern rule) with
# -fno-sanitize=address,undefined so the handlers never re-enter their own
# instrumentation.  arch/x86_64/memory/kasan_shadow.c is filtered out of the
# ARCH_C_SOURCES wildcard further down and re-added only here.
SANITIZER_RUNTIME_C_SOURCES :=
KERNEL_SANITIZER_FIXTURE_C_SOURCES :=
KERNEL_SANITIZER_TEST_FLAGS :=
KERNEL_LOCKDEP_C_SOURCES :=
KERNEL_LOCKDEP_CFLAGS :=
ifeq ($(KERNEL_LOCKDEP),1)
KERNEL_LOCKDEP_C_SOURCES += sync/lockdep.c
KERNEL_LOCKDEP_CFLAGS += -DCONFIG_KERNEL_LOCKDEP=1
endif
ifeq ($(KERNEL_UBSAN),1)
SANITIZER_RUNTIME_C_SOURCES += ubsan/ubsan.c
endif
ifeq ($(KERNEL_KASAN),1)
SANITIZER_RUNTIME_C_SOURCES += kasan/kasan.c kasan/globals.c
endif
# Sanitizer boot entry: linked for EITHER knob (GS pre-seed serves both;
# the low-VA handoff copy only matters under KASan).  x86-only.
ifeq ($(KERNEL_KASAN),1)
ifeq ($(ARCH),x86_64)
SANITIZER_RUNTIME_C_SOURCES += arch/x86_64/memory/kasan_shadow.c kasan/kasan_boot.c
endif
ifneq ($(filter aarch64,$(ARCH)),)
SANITIZER_RUNTIME_C_SOURCES += arch/aarch64/memory/kasan_shadow.c
endif
endif
ifeq ($(KERNEL_UBSAN),1)
ifeq ($(ARCH),x86_64)
SANITIZER_RUNTIME_C_SOURCES += kasan/kasan_boot.c
endif
endif
ifeq ($(KERNEL_SANITIZER_TEST),ubsan)
KERNEL_SANITIZER_FIXTURE_C_SOURCES := selftest/test_kernel_sanitizers.c
KERNEL_SANITIZER_TEST_FLAGS := -DKERNEL_SANITIZER_TEST_UBSAN=1
else ifeq ($(KERNEL_SANITIZER_TEST),kasan)
KERNEL_SANITIZER_FIXTURE_C_SOURCES := selftest/test_kernel_sanitizers.c
KERNEL_SANITIZER_TEST_FLAGS := -DKERNEL_SANITIZER_TEST_KASAN=1
else ifeq ($(KERNEL_SANITIZER_TEST),kasan-stack)
KERNEL_SANITIZER_FIXTURE_C_SOURCES := selftest/test_kernel_sanitizers.c
KERNEL_SANITIZER_TEST_FLAGS := -DKERNEL_SANITIZER_TEST_KASAN_STACK=1
else ifeq ($(KERNEL_SANITIZER_TEST),kasan-global)
KERNEL_SANITIZER_FIXTURE_C_SOURCES := selftest/test_kernel_sanitizers.c
KERNEL_SANITIZER_TEST_FLAGS := -DKERNEL_SANITIZER_TEST_KASAN_GLOBAL=1
endif
# De-instrumentation flag for the sanitizer runtime objects.  NB: kernel
# -address is its own sanitizer kind — -fno-sanitize=address does NOT turn
# off -fsanitize=kernel-address (probe-verified: the object keeps
# __asan_report refs).  Spell each knob's kind explicitly.
SAN_RUNTIME_FNO_SANITIZE :=
ifeq ($(KERNEL_UBSAN),1)
SAN_RUNTIME_FNO_SANITIZE += -fno-sanitize=undefined
endif
ifeq ($(KERNEL_KASAN),1)
SAN_RUNTIME_FNO_SANITIZE += -fno-sanitize=kernel-address
endif

# ── Shared arch-neutral kernel C sources (composed by capability) ──────
OS01_ENABLE_USERSPACE := 1
ifeq ($(ARCH),aarch64)
ifneq ($(strip $(KERNEL_SELFTEST)),)
OS01_ENABLE_USERSPACE := 0
endif
endif

NEUTRAL_KERNEL_C_SOURCES := \
    memory/pmm.c memory/pmm_boot.c \
    memory/slab.c memory/tlb.c memory/mm.c memory/aslr.c \
    memory/vm_area.c memory/shared_backing.c \
    memory/user_resident.c memory/user_vm_range.c \
    memory/user_vm_fault.c memory/user_vm_cow.c \
    memory/user_vm_heap.c memory/user_stack.c memory/user_stack_build.c \
    percpu/percpu.c \
    lib/cpumask.c \
    time/clocksource.c time/delay.c time/tick.c time/timer.c \
    time/itimer.c time/timekeeping.c \
    driver/serial_core.c \
    driver/uart_ns16550.c \
    driver/uart_pl011.c \
    driver/uart_geni.c \
    driver/serial_udm.c \
    intr/softirq.c \
    sched/core.c sched/boot.c sched/boot_stdio.c sched/kthread.c \
    sched/fork.c sched/exec.c sched/exit.c sched/thread.c sched/task_mm.c sched/diag.c \
    sched/wait.c sched/signal.c \
    sched/identity.c sched/resource.c \
    sched/fair.c sched/balance.c \
    sched/accounting.c \
    intr/dispatch.c intr/bad_event.c \
    sync/futex.c sync/wait.c sync/mutex.c sync/rwlock.c \
    sync/completion.c sync/seqlock.c \
    syscall/dispatch.c syscall/sys_native.c \
    syscall/sys_mm.c syscall/sys_fs.c syscall/sys_time.c \
    syscall/sys_socket.c \
    syscall/sys_proc.c syscall/sys_resource.c \
    syscall/sys_misc.c \
    core/stack_chk.c \
    core/printk.c \
    log/log.c \
    core/panic.c core/boot_contract.c \
    core/boot_failure.c \
    core/trace_symbols.c \
    core/trace.c \
    core/unwind.c \
    core/main.c \
    core/smp.c \
    driver/logo.c \
    driver/fb.c \
    driver/fb_copy.c \
    driver/fb_state.c \
    driver/vc_mbox_fb.c \
    driver/bga.c \
    driver/gfx.c \
    driver/input_ps2.c \
    driver/input_route.c \
    driver/keyboard.c \
    driver/mouse.c \
    driver/virtio_blk.c \
    driver/virtio_mmio.c \
    driver/virtio_console.c \
    driver/testchan.c \
    driver/pvpanic.c \
    selftest/ktest_config.c \
    driver/ahci.c \
    driver/ahci_lifecycle.c \
    driver/xhci.c \
    driver/xhci_pci.c \
    driver/xhci_platform.c \
    driver/xhci_dma.c \
    driver/xhci_hub.c \
    driver/xhci_hid_desc.c \
    driver/xhci_hid.c \
    driver/usb_hid_report.c \
    driver/xhci_msc.c \
    driver/usb_msc.c \
    driver/usb_msc_bot.c \
    driver/sdhci.c \
    driver/sd_card.c \
    driver/usb_devfs.c \
    subsys/subsys.c \
    arch/cpu_features.c \
    arch/random.c \
    random/random.c \
    driver/thermal.c \
    driver/fan.c \
    ../libc/random/chacha20.c \
    ../runtime/builtins/udivti3.c \
    fs/elf_layout.c fs/elf_pie.c fs/elf_load.c \
    fs/boot.c fs/vfs.c fs/devfs.c fs/dcache.c \
    fs/file.c fs/flock.c fs/fat.c fs/ext2.c fs/tmpfs.c \
    fs/procfs.c fs/procfs_fmt.c fs/procfs_snap.c \
    fs/gpt.c fs/poll.c fs/select.c fs/kqueue.c fs/unix_socket.c \
    tty/tty.c tty/canon.c tty/console.c tty/boot.c tty/pty.c \
    block/blockdev.c block/bcache.c \
    device/core.c device/boot.c device/class.c device/inspect.c device/pm.c \
    bus/pci/core.c bus/pci/bar.c bus/pci/match.c \
    bus/pci/platform.c bus/pci/pci_devfs.c bus/pci/bus.c bus/pci/msi.c \
    bus/platform/core.c bus/usb/core.c bus/virtio/core.c bus/virtio/virtio_pci.c \
    selftest/selftest.c selftest/result.c selftest/ktest_runner.c \
    selftest/test_slab_selftest.c selftest/test_arch_atomic_u64.c \
    selftest/test_exec_retire.c \
    $(KERNEL_TEST_FAULT_C_SOURCES) \
    $(KERNEL_FB_TEST_C_SOURCES)

ifneq ($(ARCH_ENABLE_LWIP),0)
NEUTRAL_KERNEL_C_SOURCES += \
    net/device.c net/lwip.c net/lwip_sys_arch.c net/net.c \
    net/socket.c net/sys_arch.c \
    ipc/mbox.c syscall/sys_net.c \
    driver/virtio_net_core.c driver/virtio_net_mmio.c driver/virtio_net_pci.c \
    driver/cadence_gem.c driver/dwxgmac.c driver/tc956x_net.c driver/e1000.c
endif

ifneq ($(OS01_ENABLE_USERSPACE),0)
NEUTRAL_KERNEL_C_SOURCES += init/userspace.c init/services.c
endif

ifeq ($(OS01_PCI_MSI_SELFTEST),1)
NEUTRAL_KERNEL_C_SOURCES += bus/pci/msi_selftest.c
CFLAGS += -DOS01_PCI_MSI_SELFTEST=1
endif

KERNEL_C_SOURCES := $(NEUTRAL_KERNEL_C_SOURCES)

ifeq ($(ARCH),aarch64)
KERNEL_C_SOURCES += \
    ../shared/src/acpi_parse.c \
    ../libc/list/list.c ../libc/rbtree/rbtree.c \
    selftest/test_aarch64_rndr_encoding.c \
    selftest/test_aarch64_page_table_selftest.c \
    selftest/test_aarch64_el0.c \
    selftest/test_aarch64_user_mm.c \
    selftest/test_aarch64_page_table_multicore.c \
    selftest/test_aarch64_scheduler.c \
    selftest/aarch64_sched_observer.c \
    selftest/test_aarch64_ap_scheduler.c \
    selftest/test_aarch64_ap_wake.c \
    selftest/test_aarch64_vfs.c \
    selftest/test_aarch64_sched_tick.c
ifeq ($(AARCH64_EL0_TEST),1)
KERNEL_C_SOURCES += \
    selftest/test_aarch64_user_task.c \
    selftest/test_aarch64_user_svc_uaccess.c \
    selftest/test_aarch64_user_vm.c \
    selftest/test_aarch64_user_fork_cow.c \
    selftest/test_aarch64_user_waitpid.c \
    selftest/test_aarch64_user_exec.c \
    selftest/test_aarch64_user_signal.c
endif
ifneq ($(strip $(AARCH64_USER_RUNTIME_TEST)),)
KERNEL_C_SOURCES += selftest/test_aarch64_user_runtime.c
ifeq ($(AARCH64_USER_RUNTIME_TEST),migration)
KERNEL_C_SOURCES += selftest/test_aarch64_user_migration.c
endif
endif
else
KERNEL_C_SOURCES += \
    core/kallsyms.c \
    memory/dump.c \
    driver/mouse_proto.c \
    intr/arch_irq_hooks.c intr/irq.c \
    $(wildcard syscall/compat/*.c) \
    selftest/boot_late.c \
    selftest/symlink_selftest.c \
    selftest/test_aslr_mmap.c \
    selftest/test_at_random.c \
    selftest/test_at_random_strong_only.c \
    selftest/test_bcache.c \
    selftest/test_canary_single_source.c \
    selftest/test_deep_copy_argv.c \
    selftest/test_dynamic_smp.c \
    selftest/test_entropy_quality.c \
    selftest/test_fd_refcount.c \
    selftest/test_kthread_self_reap.c \
    selftest/test_msr_safe.c \
    selftest/test_mutex.c \
    selftest/test_pgrp_signal.c \
    selftest/test_sched_accounting.c \
    selftest/test_sched_scan_wake.c \
    selftest/test_sched_boot_probe.c \
    selftest/test_sync.c \
    selftest/test_thermal_affinity.c \
    selftest/test_thermal_decode.c \
    selftest/test_timer.c \
    selftest/test_tty_vintr.c \
    selftest/test_uaccess.c \
    selftest/test_x86_fork_lifecycle.c \
    selftest/test_x86_intr.c \
    $(ARCH_PLATFORM_C_SOURCES)
ifeq ($(CAPACITY_TEST),1)
KERNEL_C_SOURCES += selftest/arch10_capacity_fixture.c
endif
endif

# Architecture C and asm sources: explicit, one-level responsibility groups.
# The x86_64 override additionally collects sched/fs/sync/syscall/driver:
# those subdirs own the x86-only implementations that used to sit in the
# arch-neutral directories (mm-architecture-boundaries follow-up) —
# fork/exec/exit, elf/devfs, futex, the x86 syscall handlers and the x86
# MMIO/display device drivers.  The neutral directories keep only code
# that compiles for BOTH architectures.
# aarch64 collects its own driver/ (virtio_mmio platform facade); x86's driver/ dir
# owns the x86-only MMIO/display device drivers (see mm-arch-boundaries).
ARCH_SOURCE_DIRS := boot intr memory fs smp cpu platform runtime driver sched sync syscall bus
ifeq ($(ARCH),x86_64)
ARCH_SOURCE_DIRS := intr memory smp cpu platform bus runtime sched fs sync syscall driver
endif
# Caller-supplied extra flags (via OS01_SUBMAKE_ALLOWED). Test/debug knob —
# also the contract-test handle for the CFLAGS-stamp invalidation below.
# Declared here (not further down) because the isolated destructive
# probe selection below reads it; the flags themselves are folded into
# ALL_CFLAGS after that variable is defined (see the block below).
KERNEL_EXTRA_CFLAGS ?=

# ── Isolated destructive dispatch probe (Task 5, spec §9.3) ──────
# The probe-selection MACRO arrives through KERNEL_EXTRA_CFLAGS — the
# channel that already crosses the controlled sub-make boundary
# (OS01_SUBMAKE_ALLOWED in mk/project.mk).  The probe source is added
# to the source list ONLY when the macro is present, so the normal
# build contains no probe object and no probe symbol at all.
# The macro NAME is matched (not the whole flag), so the spelling stays
# identical to mk/project.mk, the x86 profile and the C sources'
# `#if defined(X86_INTR_FAULT_TEST_BP)`.
ifneq ($(findstring X86_INTR_FAULT_TEST_BP,$(KERNEL_EXTRA_CFLAGS)),)
KERNEL_X86_INTR_FAULT_C_SOURCES := $(ARCHDIR)/intr/fault_probe.c
else ifneq ($(findstring X86_INTR_FAULT_TEST_NMI,$(KERNEL_EXTRA_CFLAGS)),)
KERNEL_X86_INTR_FAULT_C_SOURCES := $(ARCHDIR)/intr/fault_probe.c
else ifneq ($(findstring X86_INTR_FAULT_TEST_TRACE_READ,$(KERNEL_EXTRA_CFLAGS)),)
KERNEL_X86_INTR_FAULT_C_SOURCES := $(ARCHDIR)/intr/fault_probe.c
else ifneq ($(findstring X86_INTR_FAULT_TEST_TRACE_BAD_FP,$(KERNEL_EXTRA_CFLAGS)),)
KERNEL_X86_INTR_FAULT_C_SOURCES := $(ARCHDIR)/intr/fault_probe.c
KERNEL_X86_INTR_FAULT_S_SOURCES := $(ARCHDIR)/intr/fault_probe_bad_fp.S
else
KERNEL_X86_INTR_FAULT_C_SOURCES :=
KERNEL_X86_INTR_FAULT_S_SOURCES :=
endif
ARCH_C_SOURCES := $(wildcard $(ARCHDIR)/*.c) \
    $(foreach dir,$(ARCH_SOURCE_DIRS),$(wildcard $(ARCHDIR)/$(dir)/*.c))
# The probe is filtered out of the wildcard discovery and re-added
# above ONLY for the dedicated fault variant.
ARCH_C_SOURCES := $(filter-out $(ARCHDIR)/intr/fault_probe.c $(ARCHDIR)/intr/trace_probe.c $(ARCHDIR)/memory/kasan_shadow.c, $(ARCH_C_SOURCES))
ARCH_C_SOURCES += $(KERNEL_X86_INTR_FAULT_C_SOURCES)
ifeq ($(ARCH),aarch64)
ifneq ($(strip $(AARCH64_EXCEPTION_TRACE_TEST)),)
ARCH_C_SOURCES += $(ARCHDIR)/intr/trace_probe.c
endif
endif

# ── BOOT-2 isolation fixture ─────────────────────────────────
# kernel/selftest/boot_irq_time_fixture.c is compiled ONLY for the
# boot-irq-time fault variants; the normal build never links the
# fixture (no fixture symbol, no marker string).
ifneq ($(findstring X86_BOOT_IRQ_TIME_TEST=rtc-timeout,$(KERNEL_EXTRA_CFLAGS)),)
KERNEL_BOOT2_IRQ_TIME_FLAGS := -DX86_BOOT_IRQ_TIME_TEST=1 -DX86_BOOT_IRQ_TIME_RTC_TIMEOUT=1 -DX86_BOOT_IRQ_TIME_FORCE_RTC=1
else ifneq ($(findstring X86_BOOT_IRQ_TIME_TEST=force-rtc,$(KERNEL_EXTRA_CFLAGS)),)
KERNEL_BOOT2_IRQ_TIME_FLAGS := -DX86_BOOT_IRQ_TIME_TEST=1 -DX86_BOOT_IRQ_TIME_FORCE_RTC=1
else ifneq ($(findstring X86_BOOT_IRQ_TIME_TEST=bsp-lapic-fail,$(KERNEL_EXTRA_CFLAGS)),)
KERNEL_BOOT2_IRQ_TIME_FLAGS := -DX86_BOOT_IRQ_TIME_TEST=1 -DX86_BOOT_IRQ_TIME_BSP_LAPIC_FAIL=1
else ifneq ($(findstring X86_BOOT_IRQ_TIME_TEST=unsafe-open,$(KERNEL_EXTRA_CFLAGS)),)
KERNEL_BOOT2_IRQ_TIME_FLAGS := -DX86_BOOT_IRQ_TIME_TEST=1 -DX86_BOOT_IRQ_TIME_UNSAFE_OPEN=1
else
KERNEL_BOOT2_IRQ_TIME_FLAGS :=
endif
ifneq ($(strip $(KERNEL_BOOT2_IRQ_TIME_FLAGS)),)
# (ALL_CFLAGS is redefined below — the flag fold happens in the
# DRIVER_MODEL_FAULT block area after that definition.)
KERNEL_BOOT2_FIXTURE_C_SOURCES := selftest/boot_irq_time_fixture.c
else
KERNEL_BOOT2_FIXTURE_C_SOURCES :=
endif

# ── BOOT-3 failure policy fixture ───────────────────────────
BOOT_FAILURE_CASE ?=
ifneq ($(strip $(BOOT_FAILURE_CASE)),)
KERNEL_BOOT3_FIXTURE_C_SOURCES := selftest/boot_failure_fixture.c
KERNEL_BOOT3_FLAGS := -DBOOT_FAILURE_CASE=\"$(BOOT_FAILURE_CASE)\"
else
KERNEL_BOOT3_FIXTURE_C_SOURCES :=
KERNEL_BOOT3_FLAGS :=
endif

# ── BOOT-4 stage contract fixture ───────────────────────────
BOOT_CONTRACT_CASE ?=
ifneq ($(strip $(BOOT_CONTRACT_CASE)),)
KERNEL_BOOT4_FIXTURE_C_SOURCES := selftest/boot_contract_fixture.c
ifeq ($(BOOT_CONTRACT_CASE),reverse)
KERNEL_BOOT4_FLAGS := -DBOOT_CONTRACT_TEST=reverse -DBOOT_CONTRACT_CASE_REVERSE=1
else ifeq ($(BOOT_CONTRACT_CASE),missing)
KERNEL_BOOT4_FLAGS := -DBOOT_CONTRACT_TEST=missing -DBOOT_CONTRACT_CASE_MISSING=1
else ifeq ($(BOOT_CONTRACT_CASE),cycle)
KERNEL_BOOT4_FLAGS := -DBOOT_CONTRACT_TEST=cycle -DBOOT_CONTRACT_CASE_CYCLE=1
endif
else
KERNEL_BOOT4_FIXTURE_C_SOURCES :=
KERNEL_BOOT4_FLAGS :=
endif

# ── BOOT-5 scheduler and services fixture ───────────────────
BOOT_SERVICES_CASE ?=
ifneq ($(strip $(BOOT_SERVICES_CASE)),)
KERNEL_BOOT5_FIXTURE_C_SOURCES := selftest/boot_services_fixture.c
ifeq ($(BOOT_SERVICES_CASE),overlap)
KERNEL_BOOT5_FLAGS := -DBOOT_SERVICES_TEST=overlap -DBOOT_SERVICES_TEST_OVERLAP=1
endif
else
KERNEL_BOOT5_FIXTURE_C_SOURCES :=
KERNEL_BOOT5_FLAGS :=
endif

ALL_C_SOURCES_EXTRA := $(KERNEL_BOOT2_FIXTURE_C_SOURCES) $(KERNEL_BOOT3_FIXTURE_C_SOURCES) $(KERNEL_BOOT4_FIXTURE_C_SOURCES) $(KERNEL_BOOT5_FIXTURE_C_SOURCES) $(SANITIZER_RUNTIME_C_SOURCES) $(KERNEL_SANITIZER_FIXTURE_C_SOURCES) $(KERNEL_LOCKDEP_C_SOURCES)
ARCH_ASM_SOURCES := $(wildcard $(ARCHDIR)/*.S) \
    $(foreach dir,$(ARCH_SOURCE_DIRS),$(wildcard $(ARCHDIR)/$(dir)/*.S))
# Exclude trampoline.S from normal compilation (special handling below)
ARCH_ASM_SOURCES := $(filter-out $(ARCHDIR)/trampoline.S $(ARCHDIR)/intr/fault_probe_bad_fp.S $(ARCHDIR)/intr/trace_probe_bad_fp.S, $(ARCH_ASM_SOURCES))
ARCH_ASM_SOURCES += $(KERNEL_X86_INTR_FAULT_S_SOURCES)
ifeq ($(ARCH):$(AARCH64_EXCEPTION_TRACE_TEST),aarch64:bad-fp)
ARCH_ASM_SOURCES += $(ARCHDIR)/intr/trace_probe_bad_fp.S
endif

ALL_C_SOURCES   := $(KERNEL_C_SOURCES) $(ARCH_C_SOURCES) $(ALL_C_SOURCES_EXTRA)
# kallsyms is a two-pass build artifact, not a regular source
ALL_C_SOURCES   := $(filter-out core/kallsyms.c, $(ALL_C_SOURCES))
ALL_S_SOURCES   := $(ARCH_ASM_SOURCES)

# ── Object files (under BUILD_DIR) ─────────────────────────
# Path mapping:  kernel/main.c    → build/x86_64/kernel/main.o
#                memory/pmm.c     → build/x86_64/memory/pmm.o
#                arch/x86_64/intr/trap.c → build/x86_64/arch/x86_64/intr/trap.o
C_OBJECTS       := $(patsubst %.c,$(BUILD_DIR)/%.o,$(patsubst ../%.c,ext/%.c,$(ALL_C_SOURCES)))
ASM_OBJECTS     := $(patsubst %.S,$(BUILD_DIR)/%.o,$(ALL_S_SOURCES))

KERNEL_EXTRA_OBJECTS ?=
ifeq ($(ARCH):$(AARCH64_EL0_TEST),aarch64:1)
KERNEL_EXTRA_OBJECTS += $(BUILD_DIR)/generated/aarch64_el0_image.o
KERNEL_EXTRA_OBJECTS += $(BUILD_DIR)/generated/aarch64_user_task_a_image.o
KERNEL_EXTRA_OBJECTS += $(BUILD_DIR)/generated/aarch64_user_task_b_image.o
KERNEL_EXTRA_OBJECTS += $(BUILD_DIR)/generated/aarch64_user_task_c_image.o
KERNEL_EXTRA_OBJECTS += $(BUILD_DIR)/generated/aarch64_user_svc_uaccess_image.o
KERNEL_EXTRA_OBJECTS += $(BUILD_DIR)/generated/aarch64_user_vm_normal_image.o
KERNEL_EXTRA_OBJECTS += $(BUILD_DIR)/generated/aarch64_user_vm_rw_only_image.o
KERNEL_EXTRA_OBJECTS += $(BUILD_DIR)/generated/aarch64_user_vm_none_image.o
KERNEL_EXTRA_OBJECTS += $(BUILD_DIR)/generated/aarch64_user_vm_unmapped_image.o
KERNEL_EXTRA_OBJECTS += $(BUILD_DIR)/generated/aarch64_user_vm_replace_image.o
KERNEL_EXTRA_OBJECTS += $(BUILD_DIR)/generated/aarch64_user_vm_leave_image.o
KERNEL_EXTRA_OBJECTS += $(BUILD_DIR)/generated/aarch64_user_fork_cow_main_image.o
KERNEL_EXTRA_OBJECTS += $(BUILD_DIR)/generated/aarch64_user_fork_cow_cleanup_image.o
KERNEL_EXTRA_OBJECTS += $(BUILD_DIR)/generated/aarch64_user_fork_cow_illegal_image.o
KERNEL_EXTRA_OBJECTS += $(BUILD_DIR)/generated/aarch64_user_fork_cow_short_image.o
KERNEL_EXTRA_OBJECTS += $(BUILD_DIR)/generated/aarch64_user_fork_cow_errpath_image.o
KERNEL_EXTRA_OBJECTS += $(BUILD_DIR)/generated/aarch64_user_waitpid_image.o
KERNEL_EXTRA_OBJECTS += $(BUILD_DIR)/generated/aarch64_exit_retire_image.o
KERNEL_EXTRA_OBJECTS += $(BUILD_DIR)/generated/aarch64_user_exec_main_image.o
KERNEL_EXTRA_OBJECTS += $(BUILD_DIR)/generated/aarch64_user_exec_child_image.o
KERNEL_EXTRA_OBJECTS += $(BUILD_DIR)/generated/aarch64_user_signal_image.o
endif
ifeq ($(ARCH),aarch64)
ifneq ($(strip $(AARCH64_USER_RUNTIME_TEST)),)
ifeq ($(AARCH64_USER_RUNTIME_TEST),migration)
KERNEL_EXTRA_OBJECTS += $(BUILD_DIR)/generated/aarch64_user_migration_image.o
KERNEL_EXTRA_OBJECTS += $(BUILD_DIR)/generated/aarch64_user_migration_exec_image.o
else
KERNEL_EXTRA_OBJECTS += $(BUILD_DIR)/generated/aarch64_user_runtime_image.o
ifeq ($(AARCH64_USER_RUNTIME_TEST),smp)
KERNEL_EXTRA_OBJECTS += $(BUILD_DIR)/generated/aarch64_user_runtime_comp_image.o
endif
endif
endif
endif

KERNEL_OBJECTS := $(C_OBJECTS) $(ASM_OBJECTS) $(KERNEL_EXTRA_OBJECTS)

# ── Flags ──────────────────────────────────────────────────
ALL_CFLAGS   := $(CFLAGS) $(ARCH_CFLAGS)   -I$(KERNEL_HEADERS) -I$(CURDIR)/../shared/include
ifeq ($(ARCH),x86_64)
# The kernel consumes libc headers (<string.h>, <stdlib.h>, ...) through
# the STABLE $(SYSROOT) symlink, not a resolved generation path: -isystem
# lands in .d dependency files and the .cflags fingerprint stamp, so a
# generation-relative path would go stale on every republish and defeat
# header-level incremental rebuilds (roadmap Parked refinement). Header
# changes reach the compile as ordinary timestamp deps through the
# re-pointed symlink; the publisher waits out active generation leases so
# a republish cannot swap headers mid-build. Guarded by ARCH so aarch64
# profile mode never gets an empty -isystem.
ALL_CFLAGS += -isystem $(SYSROOT)/usr/include
# Map the absolute build prefix in __FILE__ etc. to a relative path so that
# source-directory renames (see the 2026-09-12 kernel/ layout restructure) do not change
# the compiled image byte-for-byte.
ALL_CFLAGS += -ffile-prefix-map=$(CURDIR)=.
endif
ifeq ($(ARCH),aarch64)
# The aarch64 phase-1 profile does NOT build a libc sysroot (no
# userspace at all in phase 1), so the x86_64 libc-sysroot -isystem
# block above is gated off for aarch64. Per AAGU-4 cross-boundary
# spec §2.4, the libc canonical header is the SOLE public ABI source
# for both kernel and user — kernel and user include the SAME
# `<X.h>` file (libc/include/X.h). x86_64 reaches libc headers via
# the immutable sysroot generation's -isystem; aarch64 reaches the
# same canonical headers via direct -I on the libc source tree.
#
# AAGU-4.3 closes the kernel/include/compat/* mirror (6 sub-issues
# landed). The compat/ path is no longer needed.
ALL_CFLAGS += -I$(CURDIR)/../libc/include
# Shared boot-block layout (spec 2026-11-17-aarch64-kernel-lma §2): the
# profile-validated AARCH64_BOOT_BLOCK_BASE reaches kernel C AND the
# preprocessed assembly (.S rules use ALL_CFLAGS) as -D; boot_layout.h
# derives every other layout constant. The same flags feed the
# preprocessed linker script (LINKER_SCRIPT below).
ALL_CFLAGS += $(AARCH64_LAYOUT_CFLAGS)
endif
# 网络门（roadmap P2「aarch64 网络栈接入」任务 2）：双架构产品内核的 OS01_HAS_NET
# 与源表门控共用同一个 ARCH_ENABLE_LWIP（x86_64 恒为 1，aarch64 按 KERNEL_SELFTEST 取值）。
ALL_CFLAGS += -DOS01_HAS_NET=$(ARCH_ENABLE_LWIP)
# ../runtime/builtins/udivti3.c (single-source __udivti3, see
# docs/arch/cross-boundary-symbols.md §2.1) includes <os01/compiler_rt.h>
# from the runtime component's own include tree.
ALL_CFLAGS += -I$(CURDIR)/../runtime/include
ALL_CFLAGS += -fno-omit-frame-pointer -mno-omit-leaf-frame-pointer
ALL_ASMFLAGS := $(ASFLAGS) $(ARCH_ASMFLAGS)
ifeq ($(ARCH),x86_64)
# The kernel links -lk through the stable $(SYSROOT) symlink (same reason
# as the -isystem above: flags and .d paths must survive a republish).
ALL_LDFLAGS  := $(LDFLAGS) $(ARCH_LDFLAGS) -L$(SYSROOT)/usr/lib
else
ALL_LDFLAGS  := $(LDFLAGS) $(ARCH_LDFLAGS) -L$(SYSROOT)/usr/lib
endif
KERNEL_EXTRA_LDFLAGS ?=
comma := ,
STAGE1_EXTRA_LDFLAGS := $(foreach f,$(KERNEL_EXTRA_LDFLAGS),$(if $(filter -Wl%,$(f)),$(f),-Wl$(comma)$(f)))
FINAL_EXTRA_LDFLAGS  := $(foreach f,$(KERNEL_EXTRA_LDFLAGS),$(patsubst -Wl$(comma)%,%,$(f)))
ALL_LDFLAGS        += $(STAGE1_EXTRA_LDFLAGS)
KERNEL_RAW_LDFLAGS += $(FINAL_EXTRA_LDFLAGS)
LIBS         := $(ARCH_LIBS)

# ── DEBUG / NDEBUG (align with busybox convention) ────────
# Release (default): compile out log_debug() via -DNDEBUG, -O2.
#   make DEBUG=1  → debug: keep log_debug(), -O0 for GDB.
ifneq ($(DEBUG),1)
ALL_CFLAGS += -DNDEBUG
ALL_CFLAGS += -O2     # Release: shrink stack frames significantly
else
ALL_CFLAGS += -DDEBUG=1
ALL_CFLAGS += -O0 -g  # Debug: source symbols and easy GDB single-stepping
endif

ifneq ($(filter 1,$(KERNEL_CANARY_SELFTEST)),)
ALL_CFLAGS += -DOS01_CANARY_SELFTEST
endif

# Test-only introspection point used by tests/kernel_canary_contract_test.py
# to prove the root's sanitized sub-make preserves the canary variant.
.PHONY: print-canary-contract
print-canary-contract:
	@printf '%s\n' \
	  'KERNEL_CANARY_SELFTEST=$(KERNEL_CANARY_SELFTEST)' \
	  'LLVM_OBJDUMP=$(LLVM_OBJDUMP)' \
	  'KERNEL_BUILD_DIR=$(KERNEL_BUILD_DIR)' \
	  '$(if $(findstring -DOS01_CANARY_SELFTEST,$(ALL_CFLAGS)),OS01_CANARY_SELFTEST=1,OS01_CANARY_SELFTEST=0)'

# ── DRIVER_MODEL_FAULT fixture (Task 11) ──────────────────────────
# Append the fault-fixture flags to ALL_CFLAGS AFTER the variable is
# defined above (KERNEL_TEST_FAULT_C_SOURCES was already wired into
# KERNEL_C_SOURCES by the source-discovery block).
ALL_CFLAGS += $(DRIVER_MODEL_FAULT_FLAGS)

# ── Caller-supplied extra flags ────────────────────────────
# Folded into ALL_CFLAGS AFTER the variable is defined (the isolated
# destructive dispatch probe's selection macro arrives this way — see
# the probe block above).  This is also the flags-cache contract's
# invalidation handle.
ALL_CFLAGS += $(KERNEL_EXTRA_CFLAGS) $(KERNEL_LOCKDEP_CFLAGS)
# ── KERNEL_UBSAN / KERNEL_KASAN sanitizer flags ────────────
# Folded into ALL_CFLAGS so the .cflags fingerprint stamp and every .d
# see them (flags-cache contract: toggling a knob invalidates the whole
# kernel object dir, which the san-* KERNEL_VARIANT also re-keys).  The
# -DOS01_* defines gate the head.S shadow tables, the slab poison hooks
# and the boot-time shadow install.  KASan additionally disables globals
# instrumentation: the kernel has no .init_array iteration, so registered
# global redzones would never be poisoned — plain dead weight (roadmap
# follow-up wires the .init_array.1 scan).
KERNEL_SANITIZER_CFLAGS :=
ifeq ($(KERNEL_UBSAN),1)
# object-size + alignment are excluded: the kernel's freestanding
# type-punned register writes (e.g. tss.h set_tss64 casting unsigned int*
# -> unsigned long*) trip conservative __builtin_object_size reports at
# boot (probe-verified at gate.h:236), and the object-size check rides in
# the alignment-flavored type-mismatch group, so both need -fno-sanitize
# (same policy as Linux's UBSAN_ALIGNMENT=n on x86).  null / overflow /
# shift / bounds / pointer-overflow checks stay on.
KERNEL_SANITIZER_CFLAGS += -fsanitize=undefined -fno-sanitize=object-size -fno-sanitize=alignment -DOS01_UBSAN=1
endif
ifeq ($(KERNEL_KASAN),1)
# -asan-stack=0: stack redzone poisoning is emitted as INLINE shadow stores
# that run from the first instrumented instruction — before the phase-2
# real shadow exists the phase-1 shadow window is a read-only zero frame,
# so every function entry would take a write-protection #PF (observed:
# CR2 in [0xffffec0000000000, ...) with error code 3).  Heap-only coverage
# for v1; stack instrumentation needs a Linux-style early-boot exclusion
# list (roadmap follow-up).  Globals stay off too (no .init_array scan).
# -mstack-protector-guard=global: the KASan build retargets the triple to
# x86_64-unknown-linux-gnu (clang rejects -fsanitize=kernel-address on the
# freestanding x86_64-unknown-none triple).  That triple defaults the stack
# protector to the TLS guard at %fs:0x28, but the kernel runs WITHOUT an FS
# base in kernel mode and owns a single global guard instead
# (kernel/core/stack_chk.c: __stack_chk_guard, reseeded by kernel_main).
# With the TLS guard every protected function reads %fs:0x28 — an unmapped
# linear address (0x28) in the prologue, and a DIFFERENT value in the
# epilogue once a context switch changed FS — which corrupted kernel state
# (observed: a register holding a non-canonical pointer, ending in
# #GP -> #DF -> triple fault with no diagnostic).  -mstack-protector-guard=
# global restores the normal build's contract: a direct __stack_chk_guard
# relocation plus the global __stack_chk_fail the stack-canary audit
# (qemutests/stack_canary_audit.py) requires.
ifeq ($(ARCH),x86_64)
KERNEL_SANITIZER_CFLAGS += -mstack-protector-guard=global
endif
KERNEL_SANITIZER_CFLAGS += -fsanitize=kernel-address -mllvm -asan-globals=1 -mllvm -asan-stack=1 -DOS01_KASAN=1
ifeq ($(ARCH),aarch64)
KERNEL_SANITIZER_CFLAGS += -mllvm -asan-mapping-offset=0xdffffc0000000000
endif
endif
ALL_CFLAGS += $(KERNEL_SANITIZER_CFLAGS)
ALL_CFLAGS += $(KERNEL_SANITIZER_TEST_FLAGS)
# BOOT-2 fixture/case flags: folded AFTER ALL_CFLAGS is defined (same
# pattern as the fault-fixture flags above).
ALL_CFLAGS += $(KERNEL_BOOT2_IRQ_TIME_FLAGS)
ALL_CFLAGS += $(KERNEL_BOOT3_FLAGS)
ALL_CFLAGS += $(KERNEL_BOOT4_FLAGS)
ALL_CFLAGS += $(KERNEL_BOOT5_FLAGS)

# ── FB_RESOLUTION_TEST fault surface (Task 9) ──────────────
# Same pattern: appended after ALL_CFLAGS is defined and after the source
# list was assembled.  Empty for the production (0) build.
ALL_CFLAGS += $(FB_RESOLUTION_TEST_FLAGS)

ifeq ($(CAPACITY_TEST),1)
ALL_CFLAGS += -DOS01_NOFILE_CAPACITY=64 -DCAPACITY_TEST=1
endif

# ── lwIP networking stack ────────────────────────────────────
LWIP_SRC_DIR  := ../thirdpart/lwip/src
LWIP_CORE     := $(wildcard $(LWIP_SRC_DIR)/core/*.c)
LWIP_CORE4    := $(wildcard $(LWIP_SRC_DIR)/core/ipv4/*.c)
LWIP_NETIF    := $(wildcard $(LWIP_SRC_DIR)/netif/*.c)
LWIP_API      := $(wildcard $(LWIP_SRC_DIR)/api/*.c)

# Exclude PPP/SLIP/SLIPIF/ethernetif.c (we provide our own netif)
LWIP_NETIF    := $(filter-out %/ppp.c %/slipif.c %/ethernetif.c, $(LWIP_NETIF))

LWIP_SOURCES  := $(LWIP_CORE) $(LWIP_CORE4) $(LWIP_NETIF) $(LWIP_API)
# Map lwIP sources to build dir: thirdpart/lwip/src/core/tcp.c → build/.../lwip/core/tcp.o
LWIP_OBJECTS  := $(patsubst $(LWIP_SRC_DIR)/%.c,$(BUILD_DIR)/lwip/%.o,$(LWIP_SOURCES))

# lwIP is enabled only on architectures that declare it.
ifneq ($(ARCH_ENABLE_LWIP),0)
KERNEL_OBJECTS += $(LWIP_OBJECTS)
endif

# ── stdint.h injection (see net/arch/cc.h) ─────────────────
# Clang's freestanding builtin <stdint.h> typedefs uint64_t =
# __UINT64_TYPE__ (= `unsigned long` on LP64 x86_64).  OS01's
# libc/include/stdint.h (and net/arch/cc.h by extension) typedef
# uint64_t = `unsigned long long` so kernel+userspace ABIs match
# across syscall / lwIP struct boundaries (sockets, timeval, msghdr).
# Without these two flags, every kernel TU that #includes <stdint.h>
# before net/arch/cc.h hits:
#   typedef redefinition with different types ('unsigned long long'
#   vs 'unsigned long')
# (-D__CLANG_STDINT_H skips Clang's whole builtin; -include forces
#  sysroot's libc stdint.h to be parsed first, so the canonical
#  OS01 libc widths win everywhere in the kernel.)
#
# Stored in ALL_C_ONLY_FLAGS (not ALL_CFLAGS) because the .S → .o
# rule assembles through the C preprocessor, which can't parse C
# typedefs and would choke on libc's stdint.h.
ALL_CFLAGS     += -I$(LWIP_SRC_DIR)/include -I../kernel/include/net
ifeq ($(ARCH),x86_64)
# Kernel-profile stdint injection through the stable $(SYSROOT) symlink
# (profile's KERNEL_STDINT_FLAGS). Guarded by ARCH so aarch64 profile mode
# never references the sysroot.
ALL_C_ONLY_FLAGS := $(KERNEL_STDINT_FLAGS)
endif
ALL_LDFLAGS    +=
ifdef DEBUG_CHANNELS
  comma := ,
  empty :=
  space := $(empty) $(empty)
  CHANNELS := $(subst $(comma),$(space),$(DEBUG_CHANNELS))
  ALL_CFLAGS += $(foreach ch,$(CHANNELS),-DOS01_DEBUG_$(ch)=1)
endif

# ── Built-in selftests (make KERNEL_SELFTEST=1) ────────────────
ifdef KERNEL_SELFTEST
ALL_CFLAGS += -DOS01_SELFTEST=1
ifeq ($(ARCH):$(AARCH64_EL0_TEST),aarch64:1)
ALL_CFLAGS += -DAARCH64_EL0_TEST=1
endif
endif

# AAGU-EL1-sync (spec §5): the dedicated sync-fault variant gates an
# EL1h data-abort probe at runtime. The injection flag is whitelisted
# through OS01_SUBMAKE_ALLOWED so it crosses the controlled sub-make
# boundary, and is only meaningful on aarch64 — x86_64 must never see
# it. The dedicated KERNEL_VARIANT=sync-fault (selected by
# mk/profiles/aarch64-clang.mk) isolates its kernel/image/firmware
# paths so production builds and selftest images stay fault-free.
ifeq ($(ARCH),aarch64)
ifneq ($(filter 1,$(AARCH64_SYNC_FAULT_TEST)),)
ALL_CFLAGS += -DAARCH64_SYNC_FAULT_TEST=1
endif
ifneq ($(strip $(AARCH64_SERROR_TEST)),)
ifeq ($(AARCH64_SERROR_TEST),el1t)
ALL_CFLAGS += -DAARCH64_SERROR_TEST=1 -DAARCH64_SERROR_TEST_ORIGIN_EL1T=1
else ifeq ($(AARCH64_SERROR_TEST),el1h)
ALL_CFLAGS += -DAARCH64_SERROR_TEST=1 -DAARCH64_SERROR_TEST_ORIGIN_EL1H=1
else ifeq ($(AARCH64_SERROR_TEST),el0t)
ALL_CFLAGS += -DAARCH64_SERROR_TEST=1 -DAARCH64_SERROR_TEST_ORIGIN_EL0T=1
endif
endif
ifneq ($(strip $(AARCH64_EXCEPTION_TRACE_TEST)),)
ifeq ($(AARCH64_EXCEPTION_TRACE_TEST),read)
ALL_CFLAGS += -DAARCH64_EXCEPTION_TRACE_TEST=1 -DAARCH64_EXCEPTION_TRACE_READ=1
else ifeq ($(AARCH64_EXCEPTION_TRACE_TEST),bad-fp)
ALL_CFLAGS += -DAARCH64_EXCEPTION_TRACE_TEST=1 -DAARCH64_EXCEPTION_TRACE_BAD_FP=1
else ifeq ($(AARCH64_EXCEPTION_TRACE_TEST),task)
ALL_CFLAGS += -DAARCH64_EXCEPTION_TRACE_TEST=1 -DAARCH64_EXCEPTION_TRACE_TASK=1
endif
endif
# The AArch64 port links the SAME fixed-number syscall table as the
# other architectures, hiding every entry it does not serve: only the
# four shared native entries (exit/getpid/getppid/clock_gettime) remain.
ALL_CFLAGS += -DOS01_SYSCALL_A64_SUBSET=1
# Selftest variants keep the legacy boot path: their frozen contracts
# (aarch64_uefi_smp 15-case, ap-sched, sched-tick, m4-1 28-case) run
# inside arch_aarch64_bsp_handoff and their disks carry no /bin/init.
# Only the plain product build runs the boot-5 userspace chain.
ifneq ($(strip $(KERNEL_SELFTEST)),)
ALL_CFLAGS += -DOS01_HAS_USERSPACE=0
endif
endif

ifneq ($(strip $(AARCH64_M1_TEST)),)
ifeq ($(ARCH),aarch64)
ALL_CFLAGS += $(if $(filter sparse,$(AARCH64_M1_TEST)),-DAARCH64_M1_SPARSE=1)
ALL_CFLAGS += $(if $(filter arena-exhaust,$(AARCH64_M1_TEST)),-DAARCH64_EARLY_ARENA_EXHAUST=1)
ALL_CFLAGS += $(if $(filter table-exhaust,$(AARCH64_M1_TEST)),-DAARCH64_M1_TABLE_EXHAUST=1)
ALL_CFLAGS += $(if $(filter ap-bad-root,$(AARCH64_M1_TEST)),-DAARCH64_M1_AP_BAD_ROOT=1)
endif
endif

# aarch64 EL1 scheduler acceptance (P5 Task 3 / Ruling P5-1): each fault
# selector maps to exactly ONE numeric compile define consumed by the
# compile-gated injection hook in arch/aarch64/cpu/task_arch.c
# (aarch64_sched_fault_inject). `positive` — and every non-fault build
# (normal / ordinary selftest) — contributes no define, so those ELFs
# carry no injection symbol at all (asserted by the harness nm audit).
# The names deliberately do not collide with DRIVER_MODEL_FAULT /
# FB_RESOLUTION_TEST / AARCH64_M1_TEST / AARCH64_SYNC_FAULT_TEST.
ifneq ($(strip $(AARCH64_SCHED_TEST)),)
ifeq ($(ARCH),aarch64)
ALL_CFLAGS += $(if $(filter sp-top,$(AARCH64_SCHED_TEST)),-DAARCH64_SCHED_FAULT_SP_TOP=1)
ALL_CFLAGS += $(if $(filter sp-low,$(AARCH64_SCHED_TEST)),-DAARCH64_SCHED_FAULT_SP_LOW=1)
ALL_CFLAGS += $(if $(filter pc-low,$(AARCH64_SCHED_TEST)),-DAARCH64_SCHED_FAULT_PC_LOW=1)
ALL_CFLAGS += $(if $(filter pc-data,$(AARCH64_SCHED_TEST)),-DAARCH64_SCHED_FAULT_PC_DATA=1)
endif
endif

# P1 AP cooperative scheduler variants (spec §7): `fatal-owner` injects
# the two-CPU no-stack arbitration instrumentation into the fatal
# assembly path; `ap` (P1 Task 4) will select the AP production-test
# driver.  The NORMAL ELF never sees either define (asserted by the
# sched-ap runner's nm audit).
ifneq ($(strip $(AARCH64_AP_SCHED_TEST)),)
ifeq ($(ARCH),aarch64)
ALL_CFLAGS += $(if $(filter fatal-owner,$(AARCH64_AP_SCHED_TEST)),-DAARCH64_AP_SCHED_TEST_FATAL_OWNER=1)
ALL_CFLAGS += $(if $(filter ap,$(AARCH64_AP_SCHED_TEST)),-DAARCH64_AP_SCHED_TEST_AP=1)
ALL_CFLAGS += $(if $(filter wake,$(AARCH64_AP_SCHED_TEST)),-DAARCH64_AP_SCHED_WAKE_TEST=1)
endif
endif

# Per-CPU tick accounting (2026-11-06, Task 4): the dedicated tick
# selftest variant.  AARCH64_SCHED_TICK_TEST=1 selects the product
# evidence producer (kernel/selftest/test_aarch64_sched_tick.c) and the
# observer hooks in the production paths.  The selftest source is an
# EMPTY translation unit in every other variant, so the ordinary
# product ELF never carries the dedicated symbols (asserted by the
# runner's nm audit).
ifneq ($(strip $(AARCH64_SCHED_TICK_TEST)),)
ifeq ($(ARCH),aarch64)
ALL_CFLAGS += -DAARCH64_SCHED_TICK_TEST=1
endif
endif

ifneq ($(strip $(AARCH64_USER_RUNTIME_TEST)),)
ifeq ($(ARCH),aarch64)
ALL_CFLAGS += -DAARCH64_USER_RUNTIME_TEST=1
ALL_CFLAGS += $(if $(filter irq,$(AARCH64_USER_RUNTIME_TEST)),-DAARCH64_USER_RUNTIME_CASE_IRQ=1)
ALL_CFLAGS += $(if $(filter asid,$(AARCH64_USER_RUNTIME_TEST)),-DAARCH64_USER_RUNTIME_CASE_ASID=1)
ALL_CFLAGS += $(if $(filter smp,$(AARCH64_USER_RUNTIME_TEST)),-DAARCH64_USER_RUNTIME_CASE_SMP=1)
ALL_CFLAGS += $(if $(filter migration,$(AARCH64_USER_RUNTIME_TEST)),-DAARCH64_USER_RUNTIME_CASE_MIGRATION=1)
endif
endif

# AAGU-5.6: test-only entropy facade override — force RNDRRS detection
# off so the WEAK-only (RNDR) path is exercised end-to-end on
# QEMU -cpu max (which exposes both RNDR and RNDRRS). Only routes
# through whitelisted env var KERNEL_TEST_FORCE_NO_RNDRRS, so
# untrusted CFLAGS cannot smuggle it in.
ifdef KERNEL_TEST_FORCE_NO_RNDRRS
ALL_CFLAGS += -DKERNEL_TEST_FORCE_NO_RNDRRS=1
endif

# AAGU-5.6: kernel build variant token (no Makefile-side quoting).
# Makefile injects `-DKERNEL_VARIANT_NAME=weak-selftest`; the kernel's
# OS01_STRINGIFY() double-macro turns that token into a C string literal
# "weak-selftest" without shell/Makefile quoting games. Mirrors the
# KERNEL_SELFTEST pattern at the bottom of this section.
ifdef KERNEL_VARIANT
ALL_CFLAGS += -DKERNEL_VARIANT_NAME=$(KERNEL_VARIANT)
endif

ifeq ($(ITIMER_ACCEPTANCE_TRACE),1)
ALL_CFLAGS += -DITIMER_ACCEPTANCE_TRACE=1
endif

# ── Log output target (serial | fb | both) ────────────────
# Helper: non-empty → 1, empty → 0
bool = $(if $1,1,0)

LOG_TARGET ?= both
ALL_CFLAGS += -DLOG_TARGET_SERIAL=$(call bool,$(filter serial both,$(LOG_TARGET)))
ALL_CFLAGS += -DLOG_TARGET_FB=$(call bool,$(filter fb both,$(LOG_TARGET)))

FB_SHADOW ?= 1
ALL_CFLAGS += -DFB_SHADOW=$(call bool,$(filter 1 yes true,$(FB_SHADOW)))

# ── CFLAGS fingerprint stamp ───────────────────────────────
# make tracks file timestamps, not compile commands: a CFLAGS-only change
# (DEBUG channels, LOG_TARGET, KERNEL_EXTRA_CFLAGS probes, the sysroot
# generation -isystem path, ...) would otherwise reuse stale .o silently.
# The stamp is a prerequisite of the compile rules below; its recipe
# rewrites it only when the resolved flags differ, so identical rebuilds
# stay no-ops and any flag change rebuilds every object (same coarse
# policy as the sysroot-generation -B full rebuild). The recipe expands at
# recipe time, so it sees the fully assembled ALL_CFLAGS regardless of the
# += order above. LDFLAGS-only changes are out of scope: they trigger a
# relink only when an object rebuilt, which the parked-item scope accepts.
FLAGS_STAMP := $(BUILD_DIR)/.cflags
# Local always-out-of-date prereq: project.mk's FORCE is root-only, the
# kernel sub-make never sees it (naming mirrors FORCE_KERNEL_RUNTIME_RELINK
# below).
.PHONY: FLAGS_STAMP_FORCE
FLAGS_STAMP_FORCE:
$(FLAGS_STAMP): FLAGS_STAMP_FORCE
	@mkdir -p $(dir $@)
	@printf '%s\n' 'compiler=$(EFFECTIVE_CC) toolchain=$(shell $(EFFECTIVE_CC) --version 2>/dev/null | head -1) deps=system-headers flags=$(strip $(ALL_CFLAGS) $(ALL_C_ONLY_FLAGS)) san-exclude runtime=$(SAN_RUNTIME) low_va=$(SAN_LOW_VA) early_stack=$(SAN_EARLY_STACK)' > $@.new
	@cmp -s $@.new $@ || mv -f $@.new $@

# ── Sanitizer exclusion manifest ────────────────────────────
# Object-level de-instrumentation is data-driven: kernel/sanitizer-exclude.mk
# lists the runtime / low-VA / early-stack groups (pure data), an optional
# SANITIZER_EXCLUDE_FILE override is layered on top (tests point that
# variable at a temporary manifest to redirect paths and groups), and the
# block below filters the groups by the actual source set, validates them
# and generates one specific compile rule per effective object — replacing
# the former six hand-written de-instrumentation rules.  The include point
# is after FLAGS_STAMP so the generated rules can bake the stamp prereq in;
# the stamp recipe reads the effective groups lazily at recipe time, so a
# manifest change moves its content fingerprint and invalidates every
# object without a clean.
include sanitizer-exclude.mk
-include $(SANITIZER_EXCLUDE_FILE)

# Architecture/mode filtering.
# Runtime: intersect with the knob- and arch-selected runtime source list.
SAN_RUNTIME := $(filter $(SANITIZER_RUNTIME_C_SOURCES) $(ALL_C_SOURCES) $(ALL_C_SOURCES_EXTRA),$(SAN_RUNTIME_LIST))
# Low VA: only under KASan, and only for paths this build compiles.
SAN_LOW_VA := $(if $(filter 1,$(KERNEL_KASAN)),\
    $(filter $(ALL_C_SOURCES) $(ALL_C_SOURCES_EXTRA),$(SAN_LOW_VA_LIST)))
# Early stack: only under KASan, any compiled C source is eligible.
SAN_EARLY_STACK := $(if $(filter 1,$(KERNEL_KASAN)),\
    $(filter $(ALL_C_SOURCES) $(ALL_C_SOURCES_EXTRA),$(SAN_EARLY_STACK_LIST)))

# Validation.
# 1. Mutual exclusion on the raw lists: one object, one group.
_san_all_paths := $(SAN_RUNTIME_LIST) $(SAN_LOW_VA_LIST) $(SAN_EARLY_STACK_LIST)
_san_overlap := $(filter $(SAN_RUNTIME_LIST),$(SAN_LOW_VA_LIST)) \
    $(filter $(SAN_RUNTIME_LIST),$(SAN_EARLY_STACK_LIST)) \
    $(filter $(SAN_LOW_VA_LIST),$(SAN_EARLY_STACK_LIST))
ifneq ($(strip $(_san_overlap)),)
$(error sanitizer-exclude: $(_san_overlap) is claimed by more than one group)
endif
# 2. Existence: every listed path must be a real file, except paths of
# OTHER architectures (skipped as "not this arch", not "missing").
_san_missing := $(foreach f,$(_san_all_paths),\
    $(if $(wildcard $(f)),,\
        $(if $(filter-out arch/$(ARCH)/%,$(f)),$(f))))
ifneq ($(strip $(_san_missing)),)
$(error sanitizer-exclude: path does not exist: $(_san_missing))
endif
# 3. Required objects: a mode that needs a de-instrumented TU fails the
# build when the manifest stopped listing it.
ifeq ($(KERNEL_UBSAN),1)
ifneq ($(filter ubsan/ubsan.c,$(SAN_RUNTIME)),)
else
$(error sanitizer-exclude: ubsan/ubsan.c must stay in SAN_RUNTIME under KERNEL_UBSAN=1)
endif
endif
ifeq ($(KERNEL_KASAN),1)
ifneq ($(filter kasan/kasan.c,$(SAN_RUNTIME)),)
else
$(error sanitizer-exclude: kasan/kasan.c must stay in SAN_RUNTIME under KERNEL_KASAN=1)
endif
ifeq ($(ARCH),x86_64)
ifeq ($(words $(filter arch/x86_64/memory/uaccess.c arch/x86_64/memory/pmm_arch.c,$(SAN_LOW_VA))),2)
else
$(error sanitizer-exclude: uaccess.c and pmm_arch.c must stay in SAN_LOW_VA under KERNEL_KASAN=1)
endif
endif
endif

# Per-object final options: runtime drops every ENABLED check kind,
# low-VA drops kernel-address only, early-stack drops stack redzones only.
SAN_RUNTIME_OBJFLAGS := $(SAN_RUNTIME_FNO_SANITIZE)
SAN_LOW_VA_OBJFLAGS := -fno-sanitize=kernel-address
SAN_EARLY_STACK_OBJFLAGS := -mllvm -asan-stack=0

# One specific rule per effective object, mirroring the %.c pattern rule
# (FLAGS_STAMP prereq, -MD -MP, same EFFECTIVE_CC/ALL_CFLAGS order) plus
# the group's options appended last (clang: last flag wins per check
# group) and the manifest override as a prereq when one is set.
define _san_exclude_rule
$(BUILD_DIR)/$(patsubst %.c,%.o,$(1)): $(1) $(FLAGS_STAMP) $(SANITIZER_EXCLUDE_FILE)
	@mkdir -p $$(dir $$@)
	$$(EFFECTIVE_CC) $$(ALL_CFLAGS) $$(ALL_C_ONLY_FLAGS) $(2) -MD -MP -c $$< -o $$@
endef
$(foreach f,$(SAN_RUNTIME),$(eval $(call _san_exclude_rule,$(f),$(SAN_RUNTIME_OBJFLAGS))))
$(foreach f,$(SAN_LOW_VA),$(eval $(call _san_exclude_rule,$(f),$(SAN_LOW_VA_OBJFLAGS))))
$(foreach f,$(SAN_EARLY_STACK),$(eval $(call _san_exclude_rule,$(f),$(SAN_EARLY_STACK_OBJFLAGS))))

LINK_KEY_STAMP := $(BUILD_DIR)/.link_key
.PHONY: LINK_KEY_STAMP_FORCE
LINK_KEY_STAMP_FORCE:
$(LINK_KEY_STAMP): LINK_KEY_STAMP_FORCE
	@mkdir -p $(dir $@)
	@printf '%s\n' 'linker=$(TARGET_LD) ldflags=$(strip $(ALL_LDFLAGS) $(LIBS) $(KERNEL_RAW_LDFLAGS) $(KERNEL_RAW_LIBDIR))' > $@.new
	@cmp -s $@.new $@ || mv -f $@.new $@

# ── Linker script ──────────────────────────────────────────
# x86_64 links its handwritten script directly. AArch64 pre-processes
# the template kernel/arch/aarch64/linker.ld ONCE into
# $(BUILD_DIR)/linker.generated.ld with the SAME layout -D as kernel
# C/asm (AARCH64_LAYOUT_CFLAGS), so stage1 and the final link share one
# generated artifact per effective configuration, and the linker
# ASSERTs evaluate against the real configured entry/handoff bounds.
#
# The publish is cmp-guarded (timestamp only moves when content
# changes): an A→B→A configuration flip must regenerate on every
# content change even though the file NAME never varies — a stale
# B-script surviving an A rebuild would silently link the wrong
# layout. Objects additionally re-key through FLAGS_STAMP, which
# carries the same -D.
ifeq ($(ARCH),aarch64)
LINKER_SCRIPT := $(BUILD_DIR)/linker.generated.ld
# Config-key stamp: carries the EFFECTIVE layout value, cmp-guarded like
# the flags stamp. Without it, an A→B→A configuration flip finds the
# template and header unchanged (older than the generated script) and
# silently keeps the stale B-content script.
AARCH64_LINKER_CFG_STAMP := $(BUILD_DIR)/.linker_cfg
.PHONY: LINKER_CFG_STAMP_FORCE
LINKER_CFG_STAMP_FORCE:
$(AARCH64_LINKER_CFG_STAMP): LINKER_CFG_STAMP_FORCE
	@mkdir -p $(dir $@)
	@printf '%s\n' 'base=$(AARCH64_BOOT_BLOCK_BASE)' > $@.new
	@cmp -s $@.new $@ || mv -f $@.new $@
$(LINKER_SCRIPT): $(ARCHDIR)/linker.ld ../shared/include/arch/aarch64/boot_layout.h $(AARCH64_LINKER_CFG_STAMP)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) -E -P -undef -nostdinc -x c -I$(CURDIR)/include -I$(CURDIR)/../shared/include $(AARCH64_LAYOUT_CFLAGS) $< -o $@.new
	@cmp -s $@.new $@ || mv -f $@.new $@
else
LINKER_SCRIPT := $(ARCHDIR)/$(ARCH_LINKER)
endif

# ── Targets ────────────────────────────────────────────────
.PHONY: all clean install-headers

all: $(BUILD_DIR)/kernel.bin
# The root artifact rule (mk/components/kernel.mk) copies artifacts/kernel.bin
# from the profile build dir; do not copy back into the source tree.
	@true

# ── Compilation rules ──────────────────────────────────────
# .c → .o + .d
# C-only flags carry the stdint.h injection (see CFLAGS comment above);
# ASM files (.S) get ALL_CFLAGS only since the assembler preprocessor
# can't parse a C typedef.
$(BUILD_DIR)/ext/%.o: ../%.c $(FLAGS_STAMP)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(ALL_CFLAGS) $(ALL_C_ONLY_FLAGS) -MD -MP -c $< -o $@

$(BUILD_DIR)/%.o: %.c $(FLAGS_STAMP)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(ALL_CFLAGS) $(ALL_C_ONLY_FLAGS) -MD -MP -c $< -o $@

# ── Sanitizer runtime objects (de-instrumented) ────────────
# The __ubsan_/__asan_ handlers are called BY the instrumentation; if they
# were instrumented themselves, a handler touching memory could re-enter a
# report (KASan) or hide the very UB it is reporting.  Which objects get
# which de-instrumentation flags is decided by sanitizer-exclude.mk (the
# manifest included above already emitted one specific rule per effective
# object, overriding the %.c pattern rule — runtime TUs drop every enabled
# check kind, the low-VA exclusion drops kernel-address only, early-stack
# objects drop stack redzones only).
# KASan low-VA exclusion: copy_to_user_ft / copy_from_user_ft /
# strnlen_user memcpy DIRECTLY through user-half VAs (non-canonical
# shadow — see kernel/kasan/kasan_boot.c), and the UEFI memory-map reader
# walks RAW identity-map low VAs; both TUs are listed in SAN_LOW_VA_LIST.

# .S → .o + .d
$(BUILD_DIR)/%.o: %.S $(FLAGS_STAMP)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(ALL_CFLAGS) -MD -MP -c $< -o $@

# ── Common scheduler TU compile-only check ────────────────────
# aarch64 EL1 scheduler plan Phase 2, Task 3: compile the arch-neutral
# scheduler TUs with the REAL $(ARCH) compiler, production defines and
# freestanding include paths — stopping at .o, into a dedicated
# directory the product link never sees.  The generic %.o rule above
# already covers these paths ($(BUILD_DIR)/sched-compile-check/...), so
# the objects get exactly the production flags for the selected arch.
#
# On aarch64 this is the Phase-2 gate: the TUs are NOT in the aarch64
# product whitelist yet (Phase 3 adds them together with the real
# backends), so unresolved real arch externs in these objects are
# expected and legal — no stub, no code-eliding test macro.  Invoked
# from the root as:
#   make PROFILE=aarch64-clang test-static CASE=sched-common-compile
# (run.mk routes that selector here with ARCH=aarch64; running
# `make -C kernel ... sched-compile-check` under the x86 profile
# compile-checks the same TUs for x86, which the product build already
# covers via the sched/*.c wildcard).
SCHED_COMMON_COMPILE_TUS := \
    sched/core.c \
    sched/boot.c \
    sched/kthread.c \
    sched/wait.c \
    sched/signal.c \
    sched/fair.c \
    sched/balance.c \
    sched/identity.c \
    sched/task_mm.c \
    sched/diag.c \
    sched/accounting.c \
    sched/fork.c \
    sched/exec.c \
    sched/exit.c \
    sched/thread.c
# Objects are flat (core.o, boot.o, ...) so the pattern rule's stem maps
# 1:1 back onto sched/<name>.c.
SCHED_COMPILE_CHECK_OBJS := $(foreach t,$(SCHED_COMMON_COMPILE_TUS),$(BUILD_DIR)/sched-compile-check/$(notdir $(t:.c=.o)))

# Compile-only twin of the generic rule (same production flags): the
# generic $(BUILD_DIR)/%.o stem would rewrite the source path, so this
# explicit pattern owns the sched-compile-check/ directory.
$(BUILD_DIR)/sched-compile-check/%.o: sched/%.c $(FLAGS_STAMP)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(ALL_CFLAGS) $(ALL_C_ONLY_FLAGS) -MD -MP -c $< -o $@

.PHONY: sched-compile-check
sched-compile-check: $(SCHED_COMPILE_CHECK_OBJS)
	@echo "  [sched-compile-check] $(ARCH): $(words $(SCHED_COMPILE_CHECK_OBJS)) common scheduler TUs -> $(BUILD_DIR)/sched-compile-check/"

# ── Public MM header boundary compile check ───────────────────
# mm-architecture-boundaries Task 2: compile each public memory header
# as an independent TU with the REAL target configuration (no host
# overlay) and prove the public boundary — qemutests/
# mm_header_boundary.py owns the positive + forbidden-macro +
# undeclared-symbol probes.  Invoked from the root as
#   make PROFILE=<profile> test-static CASE=mm-header-boundary
# (run.mk routes the selector here with ARCH=x86_64 or ARCH=aarch64).
# Task 3 adds the public uaccess header to the script's header list.
.PHONY: mm-header-boundary
mm-header-boundary:
	@mkdir -p $(BUILD_DIR)/mm-header-boundary
	@python3 $(OS01_ROOT)/qemutests/mm_header_boundary.py \
	    --arch $(ARCH) \
	    --out-dir "$(BUILD_DIR)/mm-header-boundary" \
	    --repo-root "$(OS01_ROOT)" \
	    -- $(EFFECTIVE_CC) $(ALL_CFLAGS) $(ALL_C_ONLY_FLAGS)

# ── lwIP compilation ──────────────────────────────────────────
# lwIP sources live outside kernel/ under thirdpart/lwip/src
LWIP_PATCHED_API_LIB_C := $(BUILD_DIR)/lwip/api/api_lib.patched.c
LWIP_API_LIB_PATCH     := net/lwip-api-lib-interrupt.patch

$(LWIP_PATCHED_API_LIB_C): $(LWIP_SRC_DIR)/api/api_lib.c $(LWIP_API_LIB_PATCH)
	@mkdir -p $(dir $@)
	cp $< $@.tmp
	patch --batch --silent --no-backup-if-mismatch $@.tmp $(LWIP_API_LIB_PATCH) || { rm -f $@.tmp; exit 1; }
	mv -f $@.tmp $@

$(BUILD_DIR)/lwip/api/api_lib.o: $(LWIP_PATCHED_API_LIB_C) $(FLAGS_STAMP)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(ALL_CFLAGS) $(ALL_C_ONLY_FLAGS) -MD -MP -c $< -o $@

$(BUILD_DIR)/lwip/%.o: $(LWIP_SRC_DIR)/%.c $(FLAGS_STAMP)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(ALL_CFLAGS) $(ALL_C_ONLY_FLAGS) -MD -MP -c $< -o $@

# ── Special objects ────────────────────────────────────────
ifeq ($(ARCH):$(AARCH64_EL0_TEST),aarch64:1)
# Compile EL0 selftest TUs with -Os so the m4-1 image stays comfortably
# below the 32 KiB .data.init_task alignment boundary.
$(BUILD_DIR)/selftest/%.o: selftest/%.c $(FLAGS_STAMP)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(ALL_CFLAGS) $(ALL_C_ONLY_FLAGS) -Os -MD -MP -c $< -o $@

AARCH64_EL0_FIXTURE_LDFLAGS := $(RAW_LD_EMULATION) -z max-page-size=4096 --strip-all

$(BUILD_DIR)/generated/aarch64_el0.elf: $(BUILD_DIR)/selftest/fixtures/aarch64_el0.o selftest/fixtures/aarch64_el0.ld
	@mkdir -p $(dir $@)
	$(TARGET_LD) $(AARCH64_EL0_FIXTURE_LDFLAGS) -T $(word 2,$^) $< -o $@

$(BUILD_DIR)/generated/aarch64_el0_image.o: $(BUILD_DIR)/generated/aarch64_el0.elf
	cd $(dir $<) && $(TARGET_LD) $(RAW_LD_EMULATION) -r -b binary $(notdir $<) -o $@

# ── M4 user-task fixtures ───────────────────────────────────────
# One source, three images: the fixture id, the data value and the
# payload mode are compile-time constants, so A, B and the replacement
# image share the SAME VA layout and differ only in their data.
# A: exec sequence after the yields.  B: guard access.  C: leave.
AARCH64_USER_TASK_FIXTURES := a b c

$(BUILD_DIR)/selftest/fixtures/aarch64_user_task_a.o: selftest/fixtures/aarch64_user_task.S
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(ALL_CFLAGS) -DUSER_FIXTURE_ID=1 -DUSER_FIXTURE_VALUE=0xa1a1 -DUSER_FIXTURE_MODE=0 -MD -MP -c $< -o $@

$(BUILD_DIR)/selftest/fixtures/aarch64_user_task_b.o: selftest/fixtures/aarch64_user_task.S
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(ALL_CFLAGS) -DUSER_FIXTURE_ID=2 -DUSER_FIXTURE_VALUE=0xb2b2 -DUSER_FIXTURE_MODE=1 -MD -MP -c $< -o $@

$(BUILD_DIR)/selftest/fixtures/aarch64_user_task_c.o: selftest/fixtures/aarch64_user_task.S
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(ALL_CFLAGS) -DUSER_FIXTURE_ID=3 -DUSER_FIXTURE_VALUE=0xc3c3 -DUSER_FIXTURE_MODE=2 -MD -MP -c $< -o $@

$(BUILD_DIR)/generated/aarch64_user_task_a.elf: $(BUILD_DIR)/selftest/fixtures/aarch64_user_task_a.o selftest/fixtures/aarch64_user_task.ld
	@mkdir -p $(dir $@)
	$(TARGET_LD) $(AARCH64_EL0_FIXTURE_LDFLAGS) -T $(word 2,$^) $< -o $@

$(BUILD_DIR)/generated/aarch64_user_task_b.elf: $(BUILD_DIR)/selftest/fixtures/aarch64_user_task_b.o selftest/fixtures/aarch64_user_task.ld
	@mkdir -p $(dir $@)
	$(TARGET_LD) $(AARCH64_EL0_FIXTURE_LDFLAGS) -T $(word 2,$^) $< -o $@

$(BUILD_DIR)/generated/aarch64_user_task_c.elf: $(BUILD_DIR)/selftest/fixtures/aarch64_user_task_c.o selftest/fixtures/aarch64_user_task.ld
	@mkdir -p $(dir $@)
	$(TARGET_LD) $(AARCH64_EL0_FIXTURE_LDFLAGS) -T $(word 2,$^) $< -o $@

$(BUILD_DIR)/generated/aarch64_user_task_a_image.o: $(BUILD_DIR)/generated/aarch64_user_task_a.elf
	cd $(dir $<) && $(TARGET_LD) $(RAW_LD_EMULATION) -r -b binary $(notdir $<) -o $@

$(BUILD_DIR)/generated/aarch64_user_task_b_image.o: $(BUILD_DIR)/generated/aarch64_user_task_b.elf
	cd $(dir $<) && $(TARGET_LD) $(RAW_LD_EMULATION) -r -b binary $(notdir $<) -o $@

$(BUILD_DIR)/generated/aarch64_user_task_c_image.o: $(BUILD_DIR)/generated/aarch64_user_task_c.elf
	cd $(dir $<) && $(TARGET_LD) $(RAW_LD_EMULATION) -r -b binary $(notdir $<) -o $@

# ── M4 formal SVC + uaccess fixture ─────────────────────────────
# One image: a text page, a two-page RW segment and an unmapped page
# right after it, so the payload can drive the cross-page copy and the
# two -EFAULT shapes (read-only code page, write across the gap).
$(BUILD_DIR)/selftest/fixtures/aarch64_user_svc_uaccess.o: selftest/fixtures/aarch64_user_svc_uaccess.S
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(ALL_CFLAGS) -MD -MP -c $< -o $@

$(BUILD_DIR)/generated/aarch64_user_svc_uaccess.elf: $(BUILD_DIR)/selftest/fixtures/aarch64_user_svc_uaccess.o selftest/fixtures/aarch64_user_svc_uaccess.ld
	@mkdir -p $(dir $@)
	$(TARGET_LD) $(AARCH64_EL0_FIXTURE_LDFLAGS) -T $(word 2,$^) $< -o $@

$(BUILD_DIR)/generated/aarch64_user_svc_uaccess_image.o: $(BUILD_DIR)/generated/aarch64_user_svc_uaccess.elf
	cd $(dir $<) && $(TARGET_LD) $(RAW_LD_EMULATION) -r -b binary $(notdir $<) -o $@

# ── M4 anonymous-VM fixtures ────────────────────────────────────
# One source, six images: the compile-time USER_VM_MODE selects the
# payload.  The LEAVE image is the replacement target of REPLACE.
AARCH64_USER_VM_LD := selftest/fixtures/aarch64_user_task.ld

$(BUILD_DIR)/selftest/fixtures/aarch64_user_vm_normal.o: selftest/fixtures/aarch64_user_vm.S
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(ALL_CFLAGS) -DUSER_VM_MODE=0 -MD -MP -c $< -o $@
$(BUILD_DIR)/selftest/fixtures/aarch64_user_vm_rw_only.o: selftest/fixtures/aarch64_user_vm.S
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(ALL_CFLAGS) -DUSER_VM_MODE=1 -MD -MP -c $< -o $@
$(BUILD_DIR)/selftest/fixtures/aarch64_user_vm_none.o: selftest/fixtures/aarch64_user_vm.S
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(ALL_CFLAGS) -DUSER_VM_MODE=2 -MD -MP -c $< -o $@
$(BUILD_DIR)/selftest/fixtures/aarch64_user_vm_unmapped.o: selftest/fixtures/aarch64_user_vm.S
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(ALL_CFLAGS) -DUSER_VM_MODE=3 -MD -MP -c $< -o $@
$(BUILD_DIR)/selftest/fixtures/aarch64_user_vm_replace.o: selftest/fixtures/aarch64_user_vm.S
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(ALL_CFLAGS) -DUSER_VM_MODE=4 -MD -MP -c $< -o $@
$(BUILD_DIR)/selftest/fixtures/aarch64_user_vm_leave.o: selftest/fixtures/aarch64_user_vm.S
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(ALL_CFLAGS) -DUSER_VM_MODE=5 -MD -MP -c $< -o $@

$(BUILD_DIR)/generated/aarch64_user_vm_normal.elf: $(BUILD_DIR)/selftest/fixtures/aarch64_user_vm_normal.o $(AARCH64_USER_VM_LD)
	@mkdir -p $(dir $@)
	$(TARGET_LD) $(AARCH64_EL0_FIXTURE_LDFLAGS) -T $(word 2,$^) $< -o $@
$(BUILD_DIR)/generated/aarch64_user_vm_rw_only.elf: $(BUILD_DIR)/selftest/fixtures/aarch64_user_vm_rw_only.o $(AARCH64_USER_VM_LD)
	@mkdir -p $(dir $@)
	$(TARGET_LD) $(AARCH64_EL0_FIXTURE_LDFLAGS) -T $(word 2,$^) $< -o $@
$(BUILD_DIR)/generated/aarch64_user_vm_none.elf: $(BUILD_DIR)/selftest/fixtures/aarch64_user_vm_none.o $(AARCH64_USER_VM_LD)
	@mkdir -p $(dir $@)
	$(TARGET_LD) $(AARCH64_EL0_FIXTURE_LDFLAGS) -T $(word 2,$^) $< -o $@
$(BUILD_DIR)/generated/aarch64_user_vm_unmapped.elf: $(BUILD_DIR)/selftest/fixtures/aarch64_user_vm_unmapped.o $(AARCH64_USER_VM_LD)
	@mkdir -p $(dir $@)
	$(TARGET_LD) $(AARCH64_EL0_FIXTURE_LDFLAGS) -T $(word 2,$^) $< -o $@
$(BUILD_DIR)/generated/aarch64_user_vm_replace.elf: $(BUILD_DIR)/selftest/fixtures/aarch64_user_vm_replace.o $(AARCH64_USER_VM_LD)
	@mkdir -p $(dir $@)
	$(TARGET_LD) $(AARCH64_EL0_FIXTURE_LDFLAGS) -T $(word 2,$^) $< -o $@
$(BUILD_DIR)/generated/aarch64_user_vm_leave.elf: $(BUILD_DIR)/selftest/fixtures/aarch64_user_vm_leave.o $(AARCH64_USER_VM_LD)
	@mkdir -p $(dir $@)
	$(TARGET_LD) $(AARCH64_EL0_FIXTURE_LDFLAGS) -T $(word 2,$^) $< -o $@

$(BUILD_DIR)/generated/aarch64_user_vm_normal_image.o: $(BUILD_DIR)/generated/aarch64_user_vm_normal.elf
	cd $(dir $<) && $(TARGET_LD) $(RAW_LD_EMULATION) -r -b binary $(notdir $<) -o $@
$(BUILD_DIR)/generated/aarch64_user_vm_rw_only_image.o: $(BUILD_DIR)/generated/aarch64_user_vm_rw_only.elf
	cd $(dir $<) && $(TARGET_LD) $(RAW_LD_EMULATION) -r -b binary $(notdir $<) -o $@
$(BUILD_DIR)/generated/aarch64_user_vm_none_image.o: $(BUILD_DIR)/generated/aarch64_user_vm_none.elf
	cd $(dir $<) && $(TARGET_LD) $(RAW_LD_EMULATION) -r -b binary $(notdir $<) -o $@
$(BUILD_DIR)/generated/aarch64_user_vm_unmapped_image.o: $(BUILD_DIR)/generated/aarch64_user_vm_unmapped.elf
	cd $(dir $<) && $(TARGET_LD) $(RAW_LD_EMULATION) -r -b binary $(notdir $<) -o $@
$(BUILD_DIR)/generated/aarch64_user_vm_replace_image.o: $(BUILD_DIR)/generated/aarch64_user_vm_replace.elf
	cd $(dir $<) && $(TARGET_LD) $(RAW_LD_EMULATION) -r -b binary $(notdir $<) -o $@
$(BUILD_DIR)/generated/aarch64_user_vm_leave_image.o: $(BUILD_DIR)/generated/aarch64_user_vm_leave.elf
	cd $(dir $<) && $(TARGET_LD) $(RAW_LD_EMULATION) -r -b binary $(notdir $<) -o $@

# ── M4 fork + COW fixtures ──────────────────────────────────────
# One source, four images: MAIN, the exec CLEANUP target, the
# ILLEGAL read-only write and the SHORT second fork.
AARCH64_USER_FORK_COW_LD := selftest/fixtures/aarch64_user_task.ld

$(BUILD_DIR)/selftest/fixtures/aarch64_user_fork_cow_main.o: selftest/fixtures/aarch64_user_fork_cow.S
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(ALL_CFLAGS) -DUSER_FORK_COW_MODE=0 -MD -MP -c $< -o $@
$(BUILD_DIR)/selftest/fixtures/aarch64_user_fork_cow_cleanup.o: selftest/fixtures/aarch64_user_fork_cow.S
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(ALL_CFLAGS) -DUSER_FORK_COW_MODE=1 -MD -MP -c $< -o $@
$(BUILD_DIR)/selftest/fixtures/aarch64_user_fork_cow_illegal.o: selftest/fixtures/aarch64_user_fork_cow.S
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(ALL_CFLAGS) -DUSER_FORK_COW_MODE=2 -MD -MP -c $< -o $@
$(BUILD_DIR)/selftest/fixtures/aarch64_user_fork_cow_short.o: selftest/fixtures/aarch64_user_fork_cow.S
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(ALL_CFLAGS) -DUSER_FORK_COW_MODE=3 -MD -MP -c $< -o $@
$(BUILD_DIR)/selftest/fixtures/aarch64_user_fork_cow_errpath.o: selftest/fixtures/aarch64_user_fork_cow.S
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(ALL_CFLAGS) -DUSER_FORK_COW_MODE=4 -MD -MP -c $< -o $@

$(BUILD_DIR)/generated/aarch64_user_fork_cow_main.elf: $(BUILD_DIR)/selftest/fixtures/aarch64_user_fork_cow_main.o $(AARCH64_USER_FORK_COW_LD)
	@mkdir -p $(dir $@)
	$(TARGET_LD) $(AARCH64_EL0_FIXTURE_LDFLAGS) -T $(word 2,$^) $< -o $@
$(BUILD_DIR)/generated/aarch64_user_fork_cow_cleanup.elf: $(BUILD_DIR)/selftest/fixtures/aarch64_user_fork_cow_cleanup.o $(AARCH64_USER_FORK_COW_LD)
	@mkdir -p $(dir $@)
	$(TARGET_LD) $(AARCH64_EL0_FIXTURE_LDFLAGS) -T $(word 2,$^) $< -o $@
$(BUILD_DIR)/generated/aarch64_user_fork_cow_illegal.elf: $(BUILD_DIR)/selftest/fixtures/aarch64_user_fork_cow_illegal.o $(AARCH64_USER_FORK_COW_LD)
	@mkdir -p $(dir $@)
	$(TARGET_LD) $(AARCH64_EL0_FIXTURE_LDFLAGS) -T $(word 2,$^) $< -o $@
$(BUILD_DIR)/generated/aarch64_user_fork_cow_short.elf: $(BUILD_DIR)/selftest/fixtures/aarch64_user_fork_cow_short.o $(AARCH64_USER_FORK_COW_LD)
	@mkdir -p $(dir $@)
	$(TARGET_LD) $(AARCH64_EL0_FIXTURE_LDFLAGS) -T $(word 2,$^) $< -o $@
$(BUILD_DIR)/generated/aarch64_user_fork_cow_errpath.elf: $(BUILD_DIR)/selftest/fixtures/aarch64_user_fork_cow_errpath.o $(AARCH64_USER_FORK_COW_LD)
	@mkdir -p $(dir $@)
	$(TARGET_LD) $(AARCH64_EL0_FIXTURE_LDFLAGS) -T $(word 2,$^) $< -o $@

$(BUILD_DIR)/generated/aarch64_user_fork_cow_main_image.o: $(BUILD_DIR)/generated/aarch64_user_fork_cow_main.elf
	cd $(dir $<) && $(TARGET_LD) $(RAW_LD_EMULATION) -r -b binary $(notdir $<) -o $@
$(BUILD_DIR)/generated/aarch64_user_fork_cow_cleanup_image.o: $(BUILD_DIR)/generated/aarch64_user_fork_cow_cleanup.elf
	cd $(dir $<) && $(TARGET_LD) $(RAW_LD_EMULATION) -r -b binary $(notdir $<) -o $@
$(BUILD_DIR)/generated/aarch64_user_fork_cow_illegal_image.o: $(BUILD_DIR)/generated/aarch64_user_fork_cow_illegal.elf
	cd $(dir $<) && $(TARGET_LD) $(RAW_LD_EMULATION) -r -b binary $(notdir $<) -o $@
$(BUILD_DIR)/generated/aarch64_user_fork_cow_short_image.o: $(BUILD_DIR)/generated/aarch64_user_fork_cow_short.elf
	cd $(dir $<) && $(TARGET_LD) $(RAW_LD_EMULATION) -r -b binary $(notdir $<) -o $@
$(BUILD_DIR)/generated/aarch64_user_fork_cow_errpath_image.o: $(BUILD_DIR)/generated/aarch64_user_fork_cow_errpath.elf
	cd $(dir $<) && $(TARGET_LD) $(RAW_LD_EMULATION) -r -b binary $(notdir $<) -o $@

$(BUILD_DIR)/selftest/fixtures/aarch64_user_waitpid.o: selftest/fixtures/aarch64_user_waitpid.S
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(ALL_CFLAGS) -MD -MP -c $< -o $@

$(BUILD_DIR)/generated/aarch64_user_waitpid.elf: $(BUILD_DIR)/selftest/fixtures/aarch64_user_waitpid.o $(AARCH64_USER_FORK_COW_LD)
	@mkdir -p $(dir $@)
	$(TARGET_LD) $(AARCH64_EL0_FIXTURE_LDFLAGS) -T $(word 2,$^) $< -o $@

$(BUILD_DIR)/generated/aarch64_user_waitpid_image.o: $(BUILD_DIR)/generated/aarch64_user_waitpid.elf
	cd $(dir $<) && $(TARGET_LD) $(RAW_LD_EMULATION) -r -b binary $(notdir $<) -o $@

$(BUILD_DIR)/selftest/fixtures/aarch64_exit_retire.o: selftest/fixtures/aarch64_exit_retire.S
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(ALL_CFLAGS) -MD -MP -c $< -o $@

$(BUILD_DIR)/generated/aarch64_exit_retire.elf: $(BUILD_DIR)/selftest/fixtures/aarch64_exit_retire.o $(AARCH64_USER_FORK_COW_LD)
	@mkdir -p $(dir $@)
	$(TARGET_LD) $(AARCH64_EL0_FIXTURE_LDFLAGS) -T $(word 2,$^) $< -o $@

$(BUILD_DIR)/generated/aarch64_exit_retire_image.o: $(BUILD_DIR)/generated/aarch64_exit_retire.elf
	cd $(dir $<) && $(TARGET_LD) $(RAW_LD_EMULATION) -r -b binary $(notdir $<) -o $@

$(BUILD_DIR)/selftest/fixtures/aarch64_user_exec_main.o: selftest/fixtures/aarch64_user_exec.S
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(ALL_CFLAGS) -DUSER_EXEC_MODE=0 -MD -MP -c $< -o $@
$(BUILD_DIR)/selftest/fixtures/aarch64_user_exec_child.o: selftest/fixtures/aarch64_user_exec.S
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(ALL_CFLAGS) -DUSER_EXEC_MODE=1 -MD -MP -c $< -o $@

$(BUILD_DIR)/generated/aarch64_user_exec_main.elf: $(BUILD_DIR)/selftest/fixtures/aarch64_user_exec_main.o $(AARCH64_USER_FORK_COW_LD)
	@mkdir -p $(dir $@)
	$(TARGET_LD) $(AARCH64_EL0_FIXTURE_LDFLAGS) -T $(word 2,$^) $< -o $@
$(BUILD_DIR)/generated/aarch64_user_exec_child.elf: $(BUILD_DIR)/selftest/fixtures/aarch64_user_exec_child.o $(AARCH64_USER_FORK_COW_LD)
	@mkdir -p $(dir $@)
	$(TARGET_LD) $(AARCH64_EL0_FIXTURE_LDFLAGS) -T $(word 2,$^) $< -o $@

$(BUILD_DIR)/generated/aarch64_user_exec_main_image.o: $(BUILD_DIR)/generated/aarch64_user_exec_main.elf
	cd $(dir $<) && $(TARGET_LD) $(RAW_LD_EMULATION) -r -b binary $(notdir $<) -o $@
$(BUILD_DIR)/generated/aarch64_user_exec_child_image.o: $(BUILD_DIR)/generated/aarch64_user_exec_child.elf
	cd $(dir $<) && $(TARGET_LD) $(RAW_LD_EMULATION) -r -b binary $(notdir $<) -o $@

$(BUILD_DIR)/selftest/fixtures/aarch64_user_signal.o: selftest/fixtures/aarch64_user_signal.S
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(filter-out -mgeneral-regs-only,$(ALL_CFLAGS)) -MD -MP -c $< -o $@

$(BUILD_DIR)/generated/aarch64_user_signal.elf: $(BUILD_DIR)/selftest/fixtures/aarch64_user_signal.o $(AARCH64_USER_FORK_COW_LD)
	@mkdir -p $(dir $@)
	$(TARGET_LD) $(AARCH64_EL0_FIXTURE_LDFLAGS) -T $(word 2,$^) $< -o $@

$(BUILD_DIR)/generated/aarch64_user_signal_image.o: $(BUILD_DIR)/generated/aarch64_user_signal.elf
	cd $(dir $<) && $(TARGET_LD) $(RAW_LD_EMULATION) -r -b binary $(notdir $<) -o $@
endif

ifeq ($(ARCH),aarch64)
ifneq ($(strip $(AARCH64_USER_RUNTIME_TEST)),)
ifeq ($(AARCH64_USER_RUNTIME_TEST),migration)
$(BUILD_DIR)/selftest/fixtures/aarch64_user_migration.o: selftest/fixtures/aarch64_user_migration.S
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(filter-out -mgeneral-regs-only,$(ALL_CFLAGS)) -MD -MP -c $< -o $@

$(BUILD_DIR)/generated/aarch64_user_migration.elf: $(BUILD_DIR)/selftest/fixtures/aarch64_user_migration.o selftest/fixtures/aarch64_user_task.ld
	@mkdir -p $(dir $@)
	$(TARGET_LD) $(RAW_LD_EMULATION) -z max-page-size=4096 -T $(word 2,$^) $< -o $@

$(BUILD_DIR)/generated/aarch64_user_migration_image.o: $(BUILD_DIR)/generated/aarch64_user_migration.elf
	cd $(dir $<) && $(TARGET_LD) $(RAW_LD_EMULATION) -r -b binary $(notdir $<) -o $@

$(BUILD_DIR)/selftest/fixtures/aarch64_user_migration_exec.o: selftest/fixtures/aarch64_user_migration.S
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(filter-out -mgeneral-regs-only,$(ALL_CFLAGS)) -DAARCH64_USER_MIGRATION_EXEC=1 -MD -MP -c $< -o $@

$(BUILD_DIR)/generated/aarch64_user_migration_exec.elf: $(BUILD_DIR)/selftest/fixtures/aarch64_user_migration_exec.o selftest/fixtures/aarch64_user_task.ld
	@mkdir -p $(dir $@)
	$(TARGET_LD) $(RAW_LD_EMULATION) -z max-page-size=4096 -T $(word 2,$^) $< -o $@

$(BUILD_DIR)/generated/aarch64_user_migration_exec_image.o: $(BUILD_DIR)/generated/aarch64_user_migration_exec.elf
	cd $(dir $<) && $(TARGET_LD) $(RAW_LD_EMULATION) -r -b binary $(notdir $<) -o $@
else
$(BUILD_DIR)/selftest/fixtures/aarch64_user_runtime.o: selftest/fixtures/aarch64_user_runtime.S
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(filter-out -mgeneral-regs-only,$(ALL_CFLAGS)) -MD -MP -c $< -o $@

$(BUILD_DIR)/generated/aarch64_user_runtime.elf: $(BUILD_DIR)/selftest/fixtures/aarch64_user_runtime.o selftest/fixtures/aarch64_user_task.ld
	@mkdir -p $(dir $@)
	$(TARGET_LD) $(RAW_LD_EMULATION) -z max-page-size=4096 -T $(word 2,$^) $< -o $@

$(BUILD_DIR)/generated/aarch64_user_runtime_image.o: $(BUILD_DIR)/generated/aarch64_user_runtime.elf
	cd $(dir $<) && $(TARGET_LD) $(RAW_LD_EMULATION) -r -b binary $(notdir $<) -o $@

ifeq ($(AARCH64_USER_RUNTIME_TEST),smp)
$(BUILD_DIR)/selftest/fixtures/aarch64_user_runtime_comp.o: selftest/fixtures/aarch64_user_runtime.S
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(filter-out -mgeneral-regs-only,$(ALL_CFLAGS)) -DAARCH64_USER_RUNTIME_COMPANION=1 -MD -MP -c $< -o $@

$(BUILD_DIR)/generated/aarch64_user_runtime_comp.elf: $(BUILD_DIR)/selftest/fixtures/aarch64_user_runtime_comp.o selftest/fixtures/aarch64_user_task.ld
	@mkdir -p $(dir $@)
	$(TARGET_LD) $(RAW_LD_EMULATION) -z max-page-size=4096 -T $(word 2,$^) $< -o $@

$(BUILD_DIR)/generated/aarch64_user_runtime_comp_image.o: $(BUILD_DIR)/generated/aarch64_user_runtime_comp.elf
	cd $(dir $<) && $(TARGET_LD) $(RAW_LD_EMULATION) -r -b binary $(notdir $<) -o $@
endif
endif
endif
endif

# PSF font → .o (both arches — kernel/core/printk.c on x86_64 AND
# kernel/arch/aarch64/runtime/printk_fb.c on aarch64 reference these symbols)
# `ld -r -b binary` derives the embedded symbols (_binary_kernel_font_psf_*)
# from the *path string* of the input file. The font asset lives at
# driver/font.psf, but code (printk.c) still references the kernel/font.o-era
# symbol names — and keeping them identical keeps kernel.bin byte-identical.
# Link from a copy placed under generated/kernel/ so lld emits exactly those
# symbol names (same trick as trampoline_bin.o below).
$(BUILD_DIR)/kernel/font.o: driver/font.psf
	@mkdir -p $(dir $@) $(KERNEL_BUILD_DIR)/generated/kernel
	cp $< $(KERNEL_BUILD_DIR)/generated/kernel/font.psf
	cd $(KERNEL_BUILD_DIR)/generated && $(TARGET_LD) $(RAW_LD_EMULATION) -r -b binary kernel/font.psf -o $@

ifeq ($(ARCH),x86_64)
# Trampoline: assemble → link at 0x8000 → binary → embed
$(BUILD_DIR)/$(ARCHDIR)/trampoline.o: $(ARCHDIR)/trampoline.S
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(ALL_CFLAGS) -MD -MP -c $< -o $@

$(BUILD_DIR)/$(ARCHDIR)/trampoline.elf: $(BUILD_DIR)/$(ARCHDIR)/trampoline.o $(ARCHDIR)/trampoline.ld
	$(TARGET_LD) $(RAW_LD_EMULATION) -T $(ARCHDIR)/trampoline.ld $< -o $@

$(BUILD_DIR)/$(ARCHDIR)/trampoline.bin: $(BUILD_DIR)/$(ARCHDIR)/trampoline.elf
	$(OBJ_CPY) -O binary $< $@

# The intermediate binary is generated under the profile build dir (never
# written into the source tree). The kernel's trampoline.h hardcodes the
# linker-derived symbols _binary_arch_x86_64_trampoline_bin_*, which depend
# on the *path string* passed to `ld -r -b binary`. Run the embed link from
# $(KERNEL_BUILD_DIR)/generated with the relative path
# arch/x86_64/trampoline.bin so lld emits exactly those symbol names.
$(BUILD_DIR)/$(ARCHDIR)/trampoline_bin.o: $(BUILD_DIR)/$(ARCHDIR)/trampoline.bin
	@mkdir -p $(KERNEL_BUILD_DIR)/generated/arch/x86_64
	cp $< $(KERNEL_BUILD_DIR)/generated/arch/x86_64/trampoline.bin
	cd $(KERNEL_BUILD_DIR)/generated && $(TARGET_LD) $(RAW_LD_EMULATION) -r -b binary arch/x86_64/trampoline.bin -o $@
endif

# ── Temporary: irq.o avoids .bss section issue ─────────────
# NB: keep the $(FLAGS_STAMP) prerequisite — without it this override rule
# silently keeps a stale object when the compile flags change (e.g. the
# sanitizer variant switching the stack-protector guard), because make sees
# only intr/irq.c as newer than the object.
$(BUILD_DIR)/intr/irq.o: intr/irq.c $(FLAGS_STAMP)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(ALL_CFLAGS) -MD -MP -c $< -o $@

# ── Kallsyms (two-pass link) ───────────────────────────────
# Host build tools for the kallsyms two-pass link (host-only; no target flags).
HOST_CC ?= clang
HOST_NM ?= nm

ifeq ($(ARCH),x86_64)
ifneq ($(KERNEL_RUNTIME_LINK_REQUESTED),)
KERNEL_RUNTIME_INPUT_SHA256 := $(strip $(shell sha256sum "$(KERNEL_RUNTIME_INPUTS)" 2>/dev/null | cut -d' ' -f1))
ifeq ($(KERNEL_RUNTIME_INPUT_SHA256),)
# A dry-run sub-make (make -n kernel.bin, e.g. the build-contract 'targets'
# mode against a cleaned x86_64 tree) only parses this makefile; the runtime
# archive may legitimately not exist yet, so skip the hard digest gate there.
ifneq ($(OS01_KERNEL_SUBMAKE_DRY),)
KERNEL_RUNTIME_INPUT_SHA256 := dry-run-no-archive
else
$(error failed to compute x86_64 kernel runtime input digest for '$(KERNEL_RUNTIME_INPUTS)')
endif
endif
KERNEL_RUNTIME_IDENTITY_FILE := $(BUILD_DIR)/.runtime-link.identity
KERNEL_RUNTIME_IDENTITY := prereq=$(KERNEL_RUNTIME_PREREQ)|input=$(KERNEL_RUNTIME_INPUTS)|sha256=$(KERNEL_RUNTIME_INPUT_SHA256)
KERNEL_RUNTIME_LINKED_IDENTITY := $(strip $(shell cat "$(KERNEL_RUNTIME_IDENTITY_FILE)" 2>/dev/null))
ifneq ($(KERNEL_RUNTIME_LINKED_IDENTITY),$(KERNEL_RUNTIME_IDENTITY))
KERNEL_RUNTIME_RELINK_PREREQ := FORCE_KERNEL_RUNTIME_RELINK
.PHONY: FORCE_KERNEL_RUNTIME_RELINK
FORCE_KERNEL_RUNTIME_RELINK:
endif
endif
endif

# A dry-run sub-make (OS01_KERNEL_SUBMAKE_DRY, set by the root makefile's
# '+'-prefixed recipes when make -n forces them to execute) only parses this
# makefile. Root-owned prerequisites such as libk.a may legitimately not
# exist yet — the root makefile owns building them for real — so give the
# dry parse an empty rule instead of dying on "No rule to make target".
# Never active in a real build: only the dry-run channel defines it.
ifneq ($(OS01_KERNEL_SUBMAKE_DRY),)
$(LIBC_BUILD_DIR)/lib/libk.a:
endif

# Stage 1: link without kallsyms, just to get symbol table.
# $(LIBC_BUILD_DIR)/lib/libk.a is listed so that a libc-only change
# (e.g., editing libc/stdio/vsprintf.c) triggers a relink without an
# explicit kernel-clean.  Without this, make cannot know that -lk has
# new content; the link only re-runs when KERNEL_OBJECTS changes.
$(BUILD_DIR)/kernel.elf.stage1: $(KERNEL_OBJECTS) $(LIBC_BUILD_DIR)/lib/libk.a $(LINKER_SCRIPT) $(LINK_KEY_STAMP) $(KERNEL_RUNTIME_PREREQ) $(KERNEL_RUNTIME_RELINK_PREREQ)
	@set -eu; \
	partial="$(KERNEL_RUNTIME_LINK_RECEIPT).stage1"; \
	complete="$(KERNEL_RUNTIME_LINK_RECEIPT)"; \
	identity="$(KERNEL_RUNTIME_IDENTITY_FILE)"; \
	elf_tmp="$@.tmp.$$$$"; \
	partial_tmp="$$partial.tmp.$$$$"; \
	success=0; \
	mkdir -p "$$(dirname "$$partial")"; \
	cleanup() { rc=$$?; trap - EXIT HUP INT TERM; if [ "$$success" -ne 1 ]; then rm -f "$@" "$(BUILD_DIR)/kernel.elf" "$$partial" "$$complete" "$$identity" "$$elf_tmp" "$$partial_tmp"; fi; exit $$rc; }; \
	trap cleanup EXIT HUP INT TERM; \
	rm -f "$$complete" "$$partial" "$$identity"; \
	write_command() { \
	  label="$$1"; shift; printf '%s=' "$$label"; \
	  for arg do escaped=$$(printf '%s' "$$arg" | sed "s/'/'\\\\''/g"); printf " '%s'" "$$escaped"; done; \
	  printf '\n'; \
	}; \
	set -- $(EFFECTIVE_CC) $(ALL_LDFLAGS) -o "$$elf_tmp" $(KERNEL_OBJECTS) -T $(LINKER_SCRIPT) $(LIBS) $(KERNEL_RUNTIME_INPUTS); \
	if [ "$(KERNEL_LINK_FAULT_INJECT)" = stage1-link ]; then echo "ERROR: injected stage1 link failure" >&2; false; fi; \
	"$$@"; \
	if [ "$(KERNEL_KASAN)" = 1 ]; then \
	  kasan_bin="$$elf_tmp.kasan_init.bin"; \
	  $(OBJ_CPY) --dump-section .kasan_init="$$kasan_bin" "$$elf_tmp" 2>/dev/null || : > "$$kasan_bin"; \
	  python3 -c 'import struct, subprocess, sys; \
	    data = open(sys.argv[1], "rb").read(); \
	    ptrs = [struct.unpack("<Q", data[i:i+8])[0] for i in range(0, len(data), 8) if struct.unpack("<Q", data[i:i+8])[0] != 0]; \
	    nm = subprocess.check_output([sys.argv[2], sys.argv[3]], text=True); \
	    ctors = {int(l.split()[0], 16) for l in nm.splitlines() if len(l.split()) >= 3 and "asan.module_ctor" in l.split()[2]}; \
	    bad = [hex(p) for p in ptrs if p not in ctors]; \
	    sys.exit(0 if not bad else f"ERROR: non-asan.module_ctor entries in .kasan_init: {bad}")' \
	    "$$kasan_bin" "$(HOST_NM)" "$$elf_tmp"; \
	  rm -f "$$kasan_bin"; \
	fi; \
	write_command stage1 "$$@" > "$$partial_tmp"; \
	if [ "$(KERNEL_LINK_FAULT_INJECT)" = stage1-publish ]; then echo "ERROR: injected stage1 publish failure" >&2; false; fi; \
	mv "$$elf_tmp" "$@"; \
	mv "$$partial_tmp" "$$partial"; \
	success=1

# Generate kallsyms object from stage1's nm output
$(BUILD_DIR)/kernel/kallsyms.o: core/kallsyms.c $(BUILD_DIR)/kernel.elf.stage1
	@mkdir -p $(dir $@)
# kallsyms.c is a host build tool, so it must not pick up the OS01
# sysroot flags from the root Makefile.  Its generated kallsyms.S,
# however, is linked into the kernel and must be assembled with the
# selected target compiler.  Strip exported CFLAGS/LDFLAGS in both
# cases, while retaining the target triple for kallsyms.o.
	env -u CFLAGS -u LDFLAGS $(HOST_CC) -o $(BUILD_DIR)/kernel/kallsyms core/kallsyms.c
	$(HOST_NM) -n $(BUILD_DIR)/kernel.elf.stage1 | $(BUILD_DIR)/kernel/kallsyms > $(BUILD_DIR)/kernel/kallsyms.S
	env -u CFLAGS -u LDFLAGS $(EFFECTIVE_CC) -c -o $@ $(BUILD_DIR)/kernel/kallsyms.S
# NB: kernel.elf.stage1 is deliberately KEPT — it is the incremental trigger
# of the kallsyms pass.  The two-pass re-runs only when an object (or the
# linker script) changes, so a no-op `make kernel.bin` does not relink.

# ── Final link ──────────────────────────────────────────────
$(BUILD_DIR)/kernel.elf: $(KERNEL_OBJECTS) $(LIBC_BUILD_DIR)/lib/libk.a $(BUILD_DIR)/kernel/kallsyms.o $(LINKER_SCRIPT) $(LINK_KEY_STAMP) $(KERNEL_RUNTIME_PREREQ) $(KERNEL_RUNTIME_RELINK_PREREQ)
ifeq ($(ARCH),x86_64)
	@set -eu; \
	partial="$(KERNEL_RUNTIME_LINK_RECEIPT).stage1"; \
	receipt="$(KERNEL_RUNTIME_LINK_RECEIPT)"; \
	elf_tmp="$@.tmp.$$$$"; \
	receipt_tmp="$$receipt.tmp.$$$$"; \
	identity="$(KERNEL_RUNTIME_IDENTITY_FILE)"; \
	identity_tmp="$$identity.tmp.$$$$"; \
	success=0; \
	cleanup() { rc=$$?; trap - EXIT HUP INT TERM; if [ "$$success" -ne 1 ]; then rm -f "$(BUILD_DIR)/kernel.elf.stage1" "$@" "$$partial" "$$receipt" "$$identity" "$$elf_tmp" "$$receipt_tmp" "$$identity_tmp"; fi; exit $$rc; }; \
	trap cleanup EXIT HUP INT TERM; \
	rm -f "$$receipt" "$$identity"; \
	if ! test -f "$$partial" || ! test "$$(wc -l < "$$partial")" -eq 1 || ! grep -q '^stage1=.' "$$partial"; then \
	  echo "ERROR: missing or invalid stage1 kernel link receipt: $$partial" >&2; exit 1; \
	fi; \
	if ! tr -d '\000' < "$$partial" | cmp -s - "$$partial"; then \
	  echo "ERROR: stage1 kernel link receipt contains a NUL byte: $$partial" >&2; exit 1; \
	fi; \
	write_command() { \
	  label="$$1"; shift; printf '%s=' "$$label"; \
	  for arg do escaped=$$(printf '%s' "$$arg" | sed "s/'/'\\\\''/g"); printf " '%s'" "$$escaped"; done; \
	  printf '\n'; \
	}; \
	set -- $(TARGET_LD) $(KERNEL_RAW_LDFLAGS) $(KERNEL_RAW_LIBDIR) -o "$$elf_tmp" $(KERNEL_OBJECTS) $(BUILD_DIR)/kernel/kallsyms.o \
	    -T $(LINKER_SCRIPT) -lk $(KERNEL_RUNTIME_INPUTS); \
	if [ "$(KERNEL_LINK_FAULT_INJECT)" = final-link ]; then echo "ERROR: injected final link failure" >&2; false; fi; \
	"$$@"; \
	cat "$$partial" > "$$receipt_tmp"; \
	write_command final "$$@" >> "$$receipt_tmp"; \
	printf '%s\n' '$(KERNEL_RUNTIME_IDENTITY)' > "$$identity_tmp"; \
	if [ "$(KERNEL_LINK_FAULT_INJECT)" = receipt-publish ]; then echo "ERROR: injected receipt publish failure" >&2; false; fi; \
	mv "$$elf_tmp" "$@"; \
	mv "$$receipt_tmp" "$$receipt"; \
	mv "$$identity_tmp" "$$identity"; \
	success=1
else
	$(EFFECTIVE_CC) $(ALL_LDFLAGS) -o $@ $(KERNEL_OBJECTS) $(BUILD_DIR)/kernel/kallsyms.o \
	    -T $(LINKER_SCRIPT) $(LIBS)
endif

$(BUILD_DIR)/kernel.bin: $(BUILD_DIR)/kernel.elf
	$(OBJ_CPY) -I $(OBJFORMAT) -S -R ".eh_frame" -R ".comment" \
	    -O binary $< $@

# Copy kernel.bin to project root via the "all" target above
.PHONY: kernel.bin
kernel.bin: all
	@true

# ── Install headers ────────────────────────────────────────
install-headers:
	@test -n "$(INSTALL_ROOT)" || { echo "ERROR: install-headers (profile mode) requires INSTALL_ROOT (staging tree)"; exit 1; }
	@# Rebuild the staging tree from source so headers removed from
	@# kernel/include/ do not linger in staging (spec: deleted/renamed
	@# headers must vanish from the next generation).
	rm -rf $(INSTALL_ROOT)
	mkdir -p $(INSTALL_ROOT)/usr/include
	cp -R --preserve=timestamps include/. $(INSTALL_ROOT)/usr/include/.
	cp -R --preserve=timestamps ../shared/include/. $(INSTALL_ROOT)/usr/include/.
	@# kernel/include/errno.h is resolved by the kernel build through its own
	@# -Iinclude; in the SHARED sysroot, errno.h is owned by libc (userspace
	@# ABI). Exclude it from the staged kernel headers so the generation
	@# assembler never sees a duplicate destination.
	rm -f $(INSTALL_ROOT)/usr/include/errno.h
	@# The injection hooks are kernel-private even in the test configuration.
	rm -f $(INSTALL_ROOT)/usr/include/driver/fb_test.h
	@# Only the resolution-test sysroot publishes the userspace control ABI.
ifneq ($(FB_RESOLUTION_TEST),1)
	rm -f $(INSTALL_ROOT)/usr/include/uapi/fb_test.h
endif
	@# The physical input ROUTE and the PS/2 Set 1 framer are kernel-private
	@# interfaces: the userspace input ABI is uapi/gfx.h + uapi/mouse.h, and
	@# libgui decodes the raw Set 1 bytes itself (libgui/internal/gui_input_ps2.h
	@# documents that this kernel header is NOT on the userspace include
	@# path).  Publishing them would put the kernel's framing state in front
	@# of every user program, so they are excluded from the staged headers.
	@# driver/input_route.h is excluded with them: it is the only includer.
	@# driver/usb_hid_report.h and driver/xhci_hid.h are also kernel-private.
	rm -f $(INSTALL_ROOT)/usr/include/driver/input_ps2.h $(INSTALL_ROOT)/usr/include/driver/input_route.h $(INSTALL_ROOT)/usr/include/driver/usb_hid_report.h $(INSTALL_ROOT)/usr/include/driver/xhci_hid.h
	@find $(INSTALL_ROOT) -type f ! -name manifest | sed 's|^$(INSTALL_ROOT)/||' | sort > $(INSTALL_ROOT)/manifest

# ── Clean ───────────────────────────────────────────────────
clean:
	rm -rf $(BUILD_DIR)

# ── Auto-dependency tracking ───────────────────────────────
# The lwip objects are built from a separate source list (LWIP_OBJECTS),
# not from ALL_C_SOURCES, but they include kernel headers
# (kernel/include/net/arch/cc.h, .../sys_arch.h, .../net/lwipopts.h) — so
# their .d files must be included too, or a change to those headers leaves
# stale lwip objects in the link.
ALL_DEPS := $(patsubst %.o,%.d,$(C_OBJECTS) $(ASM_OBJECTS) $(LWIP_OBJECTS))
ifeq ($(ARCH):$(AARCH64_EL0_TEST),aarch64:1)
ALL_DEPS += $(BUILD_DIR)/selftest/fixtures/aarch64_el0.d
endif
ifeq ($(ARCH),aarch64)
ifneq ($(strip $(AARCH64_USER_RUNTIME_TEST)),)
ALL_DEPS += $(BUILD_DIR)/selftest/fixtures/aarch64_user_runtime.d
endif
endif
ifeq ($(ARCH),x86_64)
ALL_DEPS += $(BUILD_DIR)/$(ARCHDIR)/trampoline.d
endif
-include $(ALL_DEPS)
