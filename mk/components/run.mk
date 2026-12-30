# ── Run / Debug / Test / Validation / Clean entry points ─────────
# (spec: mk/components/run.mk — the root Makefile's user-facing aliases).
# Every QEMU, debug, test, validation, clean and compat-copy recipe lives
# here so the root Makefile stays a pure include + default-goal file.
#
# Capability gates use the same pattern as lib/user (root Makefile): the
# artifact prereqs exist only for capable profiles, and the recipe's first
# line expands to $(error ...) on incapable profiles — so both real runs and
# dry runs (-n) fail cleanly at the gate with
#   PROFILE='<p>' lacks capability '<cap>'
# instead of "No rule to make target".

# ── Kernel compat copy ─────────────────────────────────────────
# Project-root kernel.bin is a one-way copy of the profile's kernel artifact
# (mk/components/kernel.mk). Only defined when the profile declares a kernel
# artifact (x86_64-clang); other profiles simply fail on `make kernel.bin`.
ifdef KERNEL_ARTIFACT
kernel.bin: $(KERNEL_ARTIFACT)
	@cmp -s $(KERNEL_ARTIFACT) $@ || cp $(KERNEL_ARTIFACT) $@
endif

.PHONY: kernel
kernel: $(if $(filter kernel,$(PROFILE_CAPABILITIES)),$(IMAGE_KERNEL_ARTIFACT))
	$(call require_capability,kernel)

# ── Run (x86, rootfs capability) ───────────────────────────────
# All x86 QEMU entry points consume the profile's NORMAL_IMAGE and
# OVMF_FIRMWARE directly — never the project-root disk.img compat copy and
# never the source-tree boot/uefi/OVMF.fd.

comma := ,

# Shared QEMU argument groups. Variant flags are inserted between these
# groups so the final argument order matches each original recipe.
RUN_QEMU_BASE = $(QEMU_BIN) -M q35 -smp $(SMP) \
  -drive if=pflash,format=raw,readonly=on,file=$(OVMF_FIRMWARE)
QEMU_IMAGE ?= $(NORMAL_IMAGE)
QEMU_RNG_ARGS = -object rng-random,filename=/dev/urandom,id=rng0 \
  -device virtio-rng-pci,rng=rng0
QEMU_COMMON_ARGS = -m $(MEMORY) -display $(if $(filter gtk,$(DISPLAY)),gtk$(comma)zoom-to-fit=off$(comma)show-cursor=on,$(DISPLAY)) -serial stdio$(if $(filter none,$(DISPLAY)),, -vga virtio)

# Boot storage selection for `run` / `run-kvm` / `run-virtio`:
#   BOOT_METHOD=hdd (default) — AHCI ide-hd + tablet on qemu-xhci
#   BOOT_METHOD=usb — USB-only (usb-storage on qemu-xhci, no AHCI/IDE/virtio,
#                     no `-boot order` — it cannot mix with bootindex).
# DRIFT WARNING: the usb branch + QEMU_RNG_ARGS mirror build_qemu_x86(storage="usb");
# test_usb_and_pci_runners_suite.py::MakeTopologyDriftTests compares the tokens —
# update both sides together.
BOOT_METHOD ?= hdd
ifeq ($(filter $(BOOT_METHOD),hdd usb),)
$(error ERROR: invalid BOOT_METHOD='$(BOOT_METHOD)' (expected 'hdd' or 'usb'))
endif
ifeq ($(BOOT_METHOD),usb)
QEMU_STORAGE_ARGS = -drive file=$(QEMU_IMAGE),format=raw,if=none,id=usbdisk,readonly=on \
  -device qemu-xhci,id=xhci,p2=4,p3=0 \
  -device usb-storage,drive=usbdisk,bus=xhci.0,port=1,bootindex=0
else
QEMU_STORAGE_ARGS = -drive file=$(QEMU_IMAGE),format=raw,if=none,id=disk \
  -device ahci,id=ahci -device ide-hd,drive=disk,bus=ahci.0 \
  -device qemu-xhci,id=xhci \
  -device usb-tablet,bus=xhci.0
endif

# User-mode networking with SSH port forwarding (host 127.0.0.1:2222 -> guest :22)
# enabled by default for `run` / `run-kvm` / `run-virtio` / `debug` / `run-aarch64-uefi`.
QEMU_NETDEV_USER_ARGS = user,id=net0,hostfwd=tcp:127.0.0.1:2222-:22

.PHONY: run run-kvm run-virtio run-usb debug

# Shared x86 QEMU launch helper: keeps the exact argument order across
# `run`, `run-kvm`, `run-virtio`, and `debug`.
# $(1)=target $(2)=image $(3)=pre-net-flags $(4)=nic-device $(5)=post-args
define _x86_run_rule
$(1): $(if $(filter x86-qemu,$(PROFILE_CAPABILITIES)),$(2) $(OVMF_FIRMWARE))
	$$(call require_capability,x86-qemu)
	$$(RUN_QEMU_BASE) $(3)-netdev $$(QEMU_NETDEV_USER_ARGS) -device $(4),netdev=net0 $$(QEMU_STORAGE_ARGS) $$(QEMU_RNG_ARGS) $$(QEMU_COMMON_ARGS)$(5)
endef

# Capability-gated prerequisites reproduce the original
# `$(if $(filter rootfs,...),$(NORMAL_IMAGE) $(OVMF_FIRMWARE))` pattern
# so a clean workspace still gets the disk image + firmware built first.
ifdef AARCH64_PLATFORM
run: run-aarch64-uefi
else
$(eval $(call _x86_run_rule,run,$(NORMAL_IMAGE),,e1000, -no-reboot))
endif
$(eval $(call _x86_run_rule,run-kvm,$(NORMAL_IMAGE),-accel kvm ,e1000, -no-reboot))
$(eval $(call _x86_run_rule,run-virtio,$(NORMAL_IMAGE),,virtio-net-pci$(comma)disable-modern=on,))
# USB-only manual diagnosis (USB boot plan Task 1, design §5.9): alias for `run BOOT_METHOD=usb`.
run-usb:    $(if $(filter x86-qemu,$(PROFILE_CAPABILITIES)),$(NORMAL_IMAGE) $(OVMF_FIRMWARE))
	$(call require_capability,x86-qemu)
	$(MAKE) --no-print-directory run BOOT_METHOD=usb
debug: QEMU_IMAGE = $(DISK_IMG)
$(eval $(call _x86_run_rule,debug,$(DISK_IMG),-S -s ,e1000,))


ifdef AARCH64_PLATFORM
ifneq ($(filter run run-aarch64-uefi test-aarch64 test-aarch64-boot-logo test-aarch64-pcie test-aarch64-pci-msi test-aarch64-usb-boot test-aarch64-network test-aarch64-ssh test-aarch64-wm test-aarch64-terminal-wm test-aarch64-job-control-e2e,$(MAKECMDGOALS)),)
ifneq ($(filter qemu-virt,$(AARCH64_PLATFORM)),qemu-virt)
$(error ERROR: $(filter run run-aarch64-uefi test-aarch64 test-aarch64-boot-logo test-aarch64-pcie test-aarch64-pci-msi test-aarch64-usb-boot test-aarch64-network test-aarch64-ssh test-aarch64-wm test-aarch64-terminal-wm test-aarch64-job-control-e2e,$(MAKECMDGOALS)) is for QEMU virt only; got AARCH64_PLATFORM='$(AARCH64_PLATFORM)')
endif
endif
endif

# Bare `make PROFILE=aarch64-clang run-aarch64-uefi` therefore shows
# the product userspace chain; an explicit SMP=<N> on the command line
# (or environment) still wins for SMP bring-up work.
# origin SMP: 'file' = the top-level SMP ?= 2 default (not requested);
# command line / environment / override = the user asked for N CPUs.
run-aarch64-uefi_SMP = $(if $(filter-out file undefined,$(origin SMP)),$(SMP),1)

# The rootfs disk is attached writable with QEMU -snapshot: guest writes
# (ospkg recover/lock, shell commands) land in a temporary overlay while the
# built disk.img stays byte-for-byte unchanged.
.PHONY: run-aarch64-uefi
AARCH64_QEMU_DISPLAY ?= bochs-display
ifeq ($(filter $(AARCH64_QEMU_DISPLAY),bochs-display virtio-gpu-pci),)
$(error AARCH64_QEMU_DISPLAY must be bochs-display or virtio-gpu-pci, got '$(AARCH64_QEMU_DISPLAY)')
endif

# Modern virtio-mmio NIC + user-mode networking (with SSH port forwarding) for
# aarch64 QEMU runs, enabled by default (`AARCH64_NET=off` disables the NIC).
# force-legacy is a -global, so the blk device also comes up as modern v2.
# AARCH64_NET_SEP keeps the empty (off) expansion from leaving a stray
# space in the emitted recipe.
AARCH64_NET ?= on
AARCH64_NET_SEP := $(subst x,,x x)
ifeq ("$(AARCH64_NET)","on")
AARCH64_NET_ARGS := $(AARCH64_NET_SEP)-global virtio-mmio.force-legacy=off -device virtio-net-device,netdev=net0 -netdev $(QEMU_NETDEV_USER_ARGS)
else ifeq ("$(AARCH64_NET)","off")
AARCH64_NET_ARGS :=
else
$(error AARCH64_NET must be on or off, got '$(AARCH64_NET)')
endif

# P4 Task 12: controller version and SMP acceptance matrix.  The kernel
# still detects the controller from the DTB/ACPI at runtime; these select
# the QEMU machine and the diagnostic DTB that the image boots with.
AARCH64_GIC_VERSION ?= 2
AARCH64_SMP_MATRIX ?= 1 2 4
AARCH64_SMP_REPEAT ?= 3
ifneq ($(filter test-aarch64 test-aarch64-pci-msi run-aarch64-uefi,$(MAKECMDGOALS)),)
ifneq ($(filter-out 2 3,$(AARCH64_GIC_VERSION)),)
$(error AARCH64_GIC_VERSION must be 2 or 3, got '$(AARCH64_GIC_VERSION)')
endif
ifneq ($(strip $(AARCH64_SMP_MATRIX)),)
ifneq ($(shell echo "$(AARCH64_SMP_MATRIX)" | tr ' ' '\n' | grep -cvE '^([1-9][0-9]{0,2})$$'),0)
$(error AARCH64_SMP_MATRIX must contain only positive CPU counts, got '$(AARCH64_SMP_MATRIX)')
endif
endif
endif

define require_aarch64
$(if $(AARCH64_PLATFORM),,$(error ERROR: aarch64 targets require the aarch64-clang profile))
endef

run-aarch64-uefi: image
	$(call require_aarch64)
	$(call require_capability,uefi)
	@set -e; \
	case "$(AARCH64_UEFI_SMP_DIAGNOSTIC_DTB)" in \
	0) extra_dtb= ;; \
	*) \
	  dtb_dir="$(BUILD_DIR)/logs/aarch64-uefi-dtb"; \
	  mkdir -p "$$dtb_dir"; \
	  sparse="$$dtb_dir/qemu-virt.dtb.sparse"; \
	  packed="$$dtb_dir/qemu-virt.dtb"; \
	  $(AARCH64_QEMU) -M virt,gic-version=$(AARCH64_GIC_VERSION) -cpu cortex-a53 -smp $(run-aarch64-uefi_SMP) \
	    -machine "dumpdtb=$$sparse" -display $(DISPLAY) -m $(MEMORY)$(AARCH64_NET_ARGS); \
	  dtc -I dtb -O dtb -o "$$packed" "$$sparse"; \
	  rm -f "$$sparse"; \
	  extra_dtb="-dtb $$packed" ;; \
	esac; \
	$(AARCH64_QEMU) -M virt,gic-version=$(AARCH64_GIC_VERSION)$${extra_dtb:+,acpi=off} -cpu cortex-a53 -smp $(run-aarch64-uefi_SMP) -m $(MEMORY) \
	  -drive if=pflash,format=raw,readonly=on,file=$(AARCH64_UEFI_FIRMWARE) \
	  -drive if=none,file=$(DISK_IMG),format=raw,id=disk \
	  -device virtio-blk-device,drive=disk \
	  -device virtio-rng-device \
	  $(if $(filter none,$(DISPLAY)),,-device $(AARCH64_QEMU_DISPLAY)) \
	  -device qemu-xhci,id=xhci \
	  -device usb-kbd,bus=xhci.0 \
	  -device usb-mouse,bus=xhci.0 \
	  $$extra_dtb \
	  -snapshot -serial stdio -display $(if $(filter gtk,$(DISPLAY)),gtk$(comma)zoom-to-fit=off$(comma)show-cursor=on,$(DISPLAY)) -no-reboot$(AARCH64_NET_ARGS)

# The AArch64 PSCI SMP acceptance suite runs the production firmware/image
# with multiple vCPU counts; the host-only python parser asserts structured
# kernel diagnostics (never a UEFI banner / firmware FAIL text).
#
# DTB constraint: the prebuilt edk2 firmware does not expose the device
# tree through the EFI configuration table, so the suites default to
# --diagnostic-dtb=auto (packed QEMU-generated DTB via `-dtb`, acpi=off);
# AARCH64_UEFI_SMP_DIAGNOSTIC_DTB=0 requires the production firmware path.

# ── Validation ─────────────────────────────────────────────
# Cross-arch kernel ELF + UEFI COFF + profile sanity checks.
VALIDATE_KERNEL_ELF := $(or $(KERNEL_ELF),$(AARCH64_KERNEL_ELF))

.PHONY: validate validate-kernel validate-uefi validate-profile
validate: $(if $(filter kernel,$(PROFILE_CAPABILITIES)),validate-kernel) $(if $(filter uefi,$(PROFILE_CAPABILITIES)),validate-uefi) validate-profile
	$(call require_capability,kernel)
	$(call require_capability,uefi)
validate-kernel: $(if $(filter kernel,$(PROFILE_CAPABILITIES)),$(IMAGE_KERNEL_ARTIFACT))
	$(call require_capability,kernel)
	@echo "  [validate] kernel.elf has no undefined symbols"
	@test -z "$$($(LLVM_NM) --undefined-only $(VALIDATE_KERNEL_ELF))"
	@echo "  [validate] kernel.elf has no INTERP/DYNAMIC program headers"
	@! $(LLVM_READELF) -Wl $(VALIDATE_KERNEL_ELF) | grep -E 'INTERP|DYNAMIC'
	@echo "  [validate] kernel.elf machine is $(RUNTIME_MACHINE_kernel)"
	@$(LLVM_READOBJ) --file-headers $(VALIDATE_KERNEL_ELF) | grep -F '$(RUNTIME_MACHINE_kernel)'
	@echo "  [validate] GLOBAL _start present"
	@$(LLVM_READELF) -Ws $(VALIDATE_KERNEL_ELF) | grep -E 'GLOBAL.*\b_start\b'
	@echo "  [validate] GLOBAL kernel_main present"
	@$(LLVM_READELF) -Ws $(VALIDATE_KERNEL_ELF) | grep -E 'GLOBAL.*\bkernel_main\b'
ifneq ($(filter x86_64%,$(TARGET_TRIPLE)),)
	@echo "  [validate] GLOBAL _text present"
	@$(LLVM_READELF) -Ws $(VALIDATE_KERNEL_ELF) | grep -E 'GLOBAL.*\b_text\b'
endif
validate-uefi: $(if $(filter uefi,$(PROFILE_CAPABILITIES)),$(IMAGE_UEFI_APP))
	$(call require_capability,uefi)
	@echo "  [validate] $(notdir $(IMAGE_UEFI_APP)) coff-exports"
	@$(LLVM_READOBJ) --coff-exports $(IMAGE_UEFI_APP) >/dev/null
validate-profile:
	@printf 'profile=%s triple=%s sysroot=%s capabilities=%s\n' "$(PROFILE)" "$(TARGET_TRIPLE)" "$(SYSROOT)" "$(PROFILE_CAPABILITIES)"

# ── Run paths ────────────────────────────────────────────────
# Prints the current profile's absolute firmware and active image path so a
# manual QEMU invocation can reuse exactly the selected variant.
.PHONY: print-run-paths
print-run-paths:
	$(call require_capability,rootfs)
	@echo firmware=$(if $(filter rpi5 dragon-q8b opi6plus,$(AARCH64_PLATFORM)),,$(abspath $(UEFI_FIRMWARE)))
	@echo image=$(abspath $(DISK_IMG))

# Prints the resolved image-set selection and paths (cheap introspection for
# tests/CI; no build is triggered). Both lines are key=value for easy parsing.
.PHONY: print-image-set
print-image-set:
	@echo image_set=$(IMAGE_SET)
	@echo image_set_default=$(IMAGE_SET_DEFAULT)
	@echo image_set_root=$(abspath $(IMAGE_SET_ROOT))
	@echo normal_image=$(abspath $(NORMAL_IMAGE))
	@echo image_dir=$(abspath $(IMAGE_DIR))
	@echo disk_img=$(abspath $(DISK_IMG))

.PHONY: print-user-paths
print-user-paths:
	@echo user_build_dir=$(abspath $(USER_BUILD_DIR))
	@echo user_artifact_dir=$(abspath $(USER_ARTIFACT_DIR))

# ── Help ─────────────────────────────────────────────────────
# Lists the root Makefile's user-facing targets, grouped by category, with the
# capability each one needs under the active profile. Works for any profile
# (no capability gate): the categories shown are the same, and the per-target
# capability badge is evaluated against the active profile's
# PROFILE_CAPABILITIES, so a user on aarch64-clang sees (uefi) badges
# on aarch64 targets and "n/a (active profile lacks <cap>)" on x86-only ones
# instead of a hard error. AGENTS.md Build and test and the docs are the canonical
# recipes; this is the discoverability surface for `make` itself.
.PHONY: help
# help is table-driven: one HELP_SEC_* variable per section, each entry a
# pre-quoted 'target' 'capability' 'purpose' triple (printf repeats the row
# format per triple). Keep make help in sync with new targets.
HELP_SEC_BUILD := \
	'disk.img' '(rootfs)' 'Build the normal disk image (default goal)' \
	'kernel' '(kernel)' 'Build the profile kernel artifact (kernel.bin / kernel.elf)' \
	'kernel.bin' '(rootfs)' 'Project-root kernel copy (cmp-guarded)' \
	'lib' '(userland)' 'Build the sysroot (libc, imported library stages, etc.)' \
	'user' '(userland)' 'Build userland ELFs and adapter artifacts' \
	'image' '(rootfs)' 'Active profile disk image (variant-resolved)' \
	'sysroot' '(userland)' 'Project-root sysroot/ symlink for clangd (editor)'
HELP_SEC_RUN := \
	'run' '(x86-qemu)' 'QEMU q35 + e1000 + serial stdio (BOOT_METHOD=hdd|usb, default hdd)' \
	'run-kvm' '(x86-qemu)' 'QEMU with KVM acceleration' \
	'run-virtio' '(x86-qemu)' 'QEMU with virtio-net-pci (instead of e1000)' \
	'run-usb' '(x86-qemu)' 'QEMU USB-only topology (usb-storage on qemu-xhci; alias for run BOOT_METHOD=usb)' \
	'debug' '(x86-qemu)' 'QEMU paused, GDB :1234 (-S -s)'
HELP_SEC_AARCH64 := \
	'run / run-aarch64-uefi' '(uefi)' 'QEMU virt + cortex-a53 + virtio-blk + bochs-display + qemu-xhci + usb-kbd/mouse (default SMP=1 = the single-core product userspace run; explicit SMP=N wins, multi-core boots come up kernel-only; AARCH64_UEFI_SMP_DIAGNOSTIC_DTB=0 to skip auto DTB)'
HELP_SEC_VALIDATE := \
	'validate' '(kernel|uefi)' 'kernel ELF + UEFI COFF + profile info' \
	'validate-kernel' '(kernel)' 'kernel ELF sanity (no undef, machine, exports)' \
	'validate-uefi' '(uefi)' 'EFI app COFF exports parseable' \
	'validate-profile' '(always)' 'Print profile / triple / sysroot / capabilities' \
	'print-run-paths' '(rootfs)' 'Print absolute firmware + active image path'
HELP_SEC_TEST := \
	'test' '(x86-qemu)' 'Quick local checks: host tests, catalog drift, framework contract, and assertion policy (no QEMU or guest image)' \
	'test-qemu' '(x86-qemu)' 'QEMU E2E suite (SUITE=<phase-0|systest|inittab-phase|network|gfx|resolution|driver-model|monitor|terminal-present|gui|gui-desktop|intr-x86|arch10-capacity|arch6-fsstress>, CASE=<id> selects one systest case)' \
	'test-qemu-usb-boot' '(x86-qemu)' 'USB boot gate (USB_BOOT_CASE=<readonly|dual|ahci|persistence|superspeed|hub>)' \
	'test-host' '(x86-qemu)' 'os01_submake hosttests + pmm_boot_reservation_test.py' \
	'test-static' '(x86-qemu)' 'All static audits (runtime, stack-canary, validate-kernel, runtime-link-order, kernel-runtime-link, syscall-boundary, kernel-layout, kernel-canary-contract, header-object, stack-frame, driver-model-boundary, gui-build, intr-dispatch, arch10-capacity, user-canary)' \
	'test-gui-incremental' '(x86-qemu)' 'GUI library incremental contract (no-op rebuild, header-touch rebuild, staging orphan, generation publish)' \
	'test-kernel-selftest' '(x86-qemu)' 'QEMU built-in selftests (isolated selftest image, KERNEL_SELFTEST=1)' \
	'test-aarch64' '(uefi)' 'aarch64 UEFI test (MODE=<smp|no-ack|gic-spi|sync-fault|m3-probe|sched|sched-ap|sched-wake|m1-*>)' \
	'test-contract' '(rootfs|uefi)' 'Full build contract (PROFILE=<x86_64-clang|aarch64-clang>)'
HELP_SEC_FRAMEWORK := \
	'test-harness' '(always)' 'Python unittest framework regression (TEST_HARNESS_MODULES list — append-only across tasks; never discovers QEMU scripts); also runs test-framework-contract as a prereq' \
	'test-framework-contract' '(always)' 'Hostside negative contract: builds test_framework_contract.elf and asserts exit code 1 (assertion exit-code propagation / single-evaluation / TEST_RESULTS snapshot)' \
	'test-flake-report' '(always)' 'Flake ledger report from the in-repo ledger (config/flake-ledger.json) + local build/*/logs/tests/**/result.json (or FROM_CI=N via gh); MERGE=<fragment> merges a CI fragment, UPDATE_LEDGER=1 writes the ledger back; always exits 0' \
	'test-doctor' '(always)' 'Compare local clang/ld.lld/qemu versions against ci/Dockerfile pins (exits 2 only if a tool cannot execute)' \
	'ci-local' '(always)' 'Run test suite inside ghcr.io/aagu/os01-ci:latest via docker/podman (SUITE=<name> or MAKE_ARGS=...)'
HELP_SEC_STANDALONE := \
	'test-syscall' '(x86-qemu)' 'RETAINED ALIAS — see docs/build/build.md (测试别名与独立检查) (AGENTS.md exact-target requirement; use OS01_SYSTEST=1 test-qemu SUITE=systest in new code)' \
	'test-syscall-repeat' '(x86-qemu)' 'QEMU exec/exit stability through normal terminal (x86_64_systest_repeat.py)' \
	'test-ospkg-v2' '(userland)' 'ospkg v2 dual-arch QEMU recovery/startup E2E (OS01_SYSTEST=1)' \
	'test-user-canary' '(x86-qemu)' '6-step SSP / user-stack canary audit (spec 2026-09-17)' \
	'test-pmm-boot-reservation' '(x86-qemu)' 'PMM boot-time memory reservation guard (host-only)'
HELP_SEC_FOCUSED := \
	'test-kernel-layout' '(x86-qemu)' 'x86_64 kernel.elf layout audit (post-_end reserved)' \
	'test-kernel-canary-contract' '(x86-qemu)' 'Kernel canary compile-flag contract' \
	'test-resolution-host' '(x86-qemu)' 'Resolution switcher host tests (RES_CASE=<uapi|...|all>)'
HELP_SEC_MAINT := \
	'clean' '(always)' 'Remove build/<profile> + root compat copies (lock-checked)' \
	'unlock-profile' '(always)' 'Diagnose stale publish lock (FORCE_UNLOCK=1 to remove)'

help:
	@echo 'OS01 build — profile=$(PROFILE) capabilities=$(PROFILE_CAPABILITIES)'
	@printf '  %-22s %-13s %s\n' 'TARGET' 'CAPABILITY' 'PURPOSE'
	@echo '  --------------------- ------------- ------------------------------'
	@echo ''
	@echo 'Build / aliases:'
	@printf '  %-22s %-13s %s\n' $(HELP_SEC_BUILD)
	@echo ''
	@echo 'Run / Debug (x86, rootfs):'
	@printf '  %-22s %-13s %s\n' $(HELP_SEC_RUN)
	@echo ''
	@echo 'aarch64 UEFI bring-up (uefi):'
	@printf '  %-22s %-13s %s\n' $(HELP_SEC_AARCH64)
	@echo ''
	@echo 'Validation (x86 rootfs):'
	@printf '  %-22s %-13s %s\n' $(HELP_SEC_VALIDATE)
	@echo ''
	@echo 'Test (6 canonical buckets; varied capability):'
	@printf '  %-22s %-13s %s\n' $(HELP_SEC_TEST)
	@echo '  Phase-0 and syscall E2E can reuse one prepared image with QEMU_SMP_MATRIX="1 2".'
	@echo ''
	@echo 'Framework regression (no QEMU; always):'
	@printf '  %-22s %-13s %s\n' $(HELP_SEC_FRAMEWORK)
	@echo ''
	@echo 'Standalone test targets (distinct harness / image variant):'
	@printf '  %-22s %-13s %s\n' $(HELP_SEC_STANDALONE)
	@echo ''
	@echo 'Focused compatibility checks (retained; see docs/build/build.md (测试别名与独立检查)):'
	@printf '  %-22s %-13s %s\n' $(HELP_SEC_FOCUSED)
	@echo ''
	@echo 'Maintenance:'
	@printf '  %-22s %-13s %s\n' $(HELP_SEC_MAINT)
	@echo ''
	@echo 'Common flags: PROFILE=<name>, DEBUG_CHANNELS=<a,b>, OS01_SYSTEST=1,'
	@echo '              OS01_NETTEST=1, INITTAB_FILE=<path>, KERNEL_SELFTEST=1,'
	@echo '              NDEBUG=1, LOG_TARGET=serial|both.'
	@echo 'See AGENTS.md Build and test and docs/build/build.md for recipes.'
	@echo 'See docs/build/build.md (测试别名与独立检查) for the retained focused checks (test-runtime, test-kernel-layout, test-kernel-canary-contract, test-user-canary, test-pmm-boot-reservation).'
# ── Image alias ─────────────────────────────────────────────
# `make image` builds the current profile's disk image — variant-resolved
# (OS01_SYSTEST=1 / OS01_NETTEST=1 / INITTAB_FILE=config/inittab.test select
# the isolated variant image; otherwise the normal image).
.PHONY: image
image: $(if $(filter rootfs,$(PROFILE_CAPABILITIES)),$(DISK_IMG))
	$(call require_capability,rootfs)

# ── Build contract checks ───────────────────────────────────
.PHONY: test-contract
# CI's contract job runs against a clean workspace; the bucket must still
# pre-build the artifacts it inspects. x86 contract needs disk.img;
# aarch64 contract needs aarch64-uefi. (Both were dropped in the v1
# plan; this restored version matches the original line 610 / 631.)
X86_CONTRACT_MODES := legacy-components legacy x86 sysroot firmware targets sysroot-headers host-test
AARCH64_CONTRACT_MODES := aarch64 targets

# Pre-build helpers are split per PROFILE so the `+env` recipe prefix
# sits at Make's recipe-line position (not inside a shell `case` branch
# where `+env` would become a command name and fail with "+env: not
# found"). The cross-profile sub-make also gets `$(MAKE)` on its own
# recipe line so `-n` honors the standard recursive-make contract.
.PHONY: _test-contract-prep-x86 _test-contract-prep-aarch64
_test-contract-prep-x86:
	@echo "  [test-contract] x86: build hosttests via sub-make"
	$(call os01_submake,hosttests,all)
_test-contract-prep-aarch64:
	@true

# test-contract: the umbrella. Each PROFILE gets its own prereq and
# capability gate. The pre-build dispatch and the per-mode shell loop
# are on separate recipe lines.
test-contract: PROFILE ?= $(DEFAULT_PROFILE)
test-contract: PROFILE := $(PROFILE)
test-contract: OS01_CONTRACT_FULL ?= 0
test-contract: disk.img
	$(call require_capability,rootfs)
	$(MAKE) --no-print-directory _test-contract-prep-$(if $(filter x86_64-clang,$(PROFILE)),x86,aarch64)
	# arch9-build-contract runs FIRST: it dry-runs ``make -n
	# DRIVER_MODEL_FAULT=<fault> kernel.bin``, whose ``$(KERNEL_ARTIFACT)``
	# recipe carries an ``@+$(SHELL) -ec '...'`` line that forces
	# execution under ``-n`` (so it sees the real publish-lock /
	# sysroot-symlink state). The ``host-test`` mode at the END of
	# ``X86_CONTRACT_MODES`` does ``make clean`` (deletes the sysroot
	# symlink); running arch9 BEFORE the modes loop sees a still-
	# intact build tree. (Earlier ordering masked this: the
	# ``targets`` mode used to fail first with ``OVMF_FIRMWARE must
	# name a readable firmware file`` and short-circuited the loop
	# before ``host-test`` could run.)
	set -e; \
	if [ "$(PROFILE)" = "x86_64-clang" ]; then \
	  echo "  [test-contract] $(PROFILE)/arch9-build-contract"; \
	  PROFILE=$(PROFILE) python3 -m unittest qemutests.test_arch9_build_contract; \
	  echo "  [test-contract] $(PROFILE)/build-incremental"; \
	  OS01_CONTRACT_FULL=$(OS01_CONTRACT_FULL) PROFILE=$(PROFILE) python3 -m unittest qemutests.test_build_incremental; \
	  echo "  [test-contract] $(PROFILE)/dry-run-contract"; \
	  PROFILE=$(PROFILE) python3 -m unittest qemutests.test_dry_run_contract; \
	fi; \
	case "$(PROFILE)" in \
	  x86_64-clang)    modes="$(X86_CONTRACT_MODES)";; \
	  aarch64-clang)   modes="$(AARCH64_CONTRACT_MODES)";; \
	  *) echo "PROFILE must be x86_64-clang or aarch64-clang, got '$(PROFILE)'" >&2; exit 1;; \
	esac; \
	for m in $$modes; do \
	  echo "  [test-contract] $(PROFILE)/$$m"; \
	  sh qemutests/build_contract.sh $(PROFILE) $$m; \
	done

# ── Clean ───────────────────────────────────────────────────
# Only the default profile owns the project-root kernel.bin / disk.img compat
# copies; other profiles remove just build/<profile>. The obsolete source-tree
# boot/uefi/OVMF.fd is removed at ROOT level (never by recursing into a
# component) and only when it passes both guards: git-ignored AND untracked.
# A tracked or user-owned file is preserved with an error.
CLEAN_COMPAT := $(if $(filter $(DEFAULT_PROFILE),$(PROFILE)),rm -f disk.img kernel.bin;)

# clean takes the publish lock (60 s retry), fails without deleting anything
# if a generation read lease exists, then removes build/<profile> (NOT the
# whole build/ tree — build/.locks/ and other profiles survive) plus, for the
# default profile, the project-root compat artifacts. Component Makefiles are
# never recursed into: they are profile-only now, and clean already removes
# every component's profile output wholesale. All of it runs in ONE shell line
# so the trap releases the lock in every path (success or failure), and the
# lock is held for the whole clean.
.PHONY: clean unlock-profile
clean:
	@if [ -n "$(DRY_RUN)" ]; then \
	  echo "  [clean] dry-run: not deleting the $(PROFILE) build"; \
	  exit 0; \
	fi; \
	set -e; \
	$(call os01_acquire_publish_lock) \
	if [ -d "$(LEASES_DIR)" ] && [ -n "$$(ls -A "$(LEASES_DIR)" 2>/dev/null)" ]; then \
	  echo "ERROR: cannot clean while sysroot generations are leased:"; \
	  ls -A "$(LEASES_DIR)"; \
	  echo "lock owner: $$(cat "$(LOCK_DIR)/owner")"; \
	  exit 1; \
	fi; \
	rm -rf build/$(PROFILE); \
	$(CLEAN_COMPAT) \
	if [ -f boot/uefi/OVMF.fd ]; then \
	  if git check-ignore -q boot/uefi/OVMF.fd && ! git ls-files --error-unmatch boot/uefi/OVMF.fd >/dev/null 2>&1; then \
	    rm -f boot/uefi/OVMF.fd; \
	  else \
	    echo "ERROR: refusing to remove boot/uefi/OVMF.fd (not a gitignored, untracked generated artifact); preserving it" >&2; \
	  fi; \
	fi; \
	rm -rf sysroot

# Diagnose and remove a stale publish lock. Prints the owner data and only
# removes the lock when FORCE_UNLOCK=1 is set.
unlock-profile:
	@if [ -d "$(LOCK_DIR)" ]; then \
	  echo "publish lock $(LOCK_DIR):"; \
	  cat "$(LOCK_DIR)/owner" 2>/dev/null || true; \
	  if [ "$$FORCE_UNLOCK" = "1" ]; then \
	    rm -rf "$(LOCK_DIR)"; \
	    echo "lock removed"; \
	  else \
	    echo "set FORCE_UNLOCK=1 to remove the stale lock"; \
	    exit 1; \
	  fi; \
	else \
	  echo "no lock held at $(LOCK_DIR)"; \
	fi

# Driver model matrix fault-fixture cleanup.
# Removes ONLY the derived kernel/image artifacts for the given fault
# (kernel/driver-model-<fault>/ + artifacts/kernel/driver-model-<fault>/
# + image/driver-model-<fault>/); never touches libc, user, firmware,
# or normal artifacts.  Used between fault runs so the matrix harness
# can switch faults without `make clean` of the whole profile.
.PHONY: clean-driver-model-fixture
# Parse-time validation: DRIVER_MODEL_FAULT must be a known non-none slug.
# project.mk's enum gate covers all values; this target refuses empty,
# "none", or any non-driver-model variant (defence in depth).
ifneq ($(filter $(DRIVER_MODEL_FAULT),none),)
clean-driver-model-fixture:
	@echo "ERROR: clean-driver-model-fixture requires DRIVER_MODEL_FAULT=<non-none slug>" >&2; \
	exit 1
else ifeq ($(filter $(DRIVER_MODEL_FAULT),observe bad-nic-bar adapter-fail ahci-empty irq-conflict),)
clean-driver-model-fixture:
	@echo "ERROR: DRIVER_MODEL_FAULT='$(DRIVER_MODEL_FAULT)' is not a known driver-model fault slug" >&2; \
	exit 1
else
clean-driver-model-fixture:
	@echo "  [clean-driver-model-fixture] DRIVER_MODEL_FAULT=$(DRIVER_MODEL_FAULT)"
	rm -rf "$(BUILD_DIR)/kernel/driver-model-$(DRIVER_MODEL_FAULT)"
	rm -rf "$(BUILD_DIR)/artifacts/kernel/driver-model-$(DRIVER_MODEL_FAULT)"
	rm -rf "$(IMAGE_SET_ROOT)/driver-model-$(DRIVER_MODEL_FAULT)"
endif


# ── Test component includes ─────────────────────────────────
include $(OS01_ROOT)/mk/components/test-host.mk
include $(OS01_ROOT)/mk/components/test-static.mk
include $(OS01_ROOT)/mk/components/test-qemu.mk
include $(OS01_ROOT)/mk/components/test-aarch64.mk
