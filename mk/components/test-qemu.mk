# ── Test ────────────────────────────────────────────────────
# Each x86 E2E test builds its image VARIANT in an isolated dir and runs
# qemutests/run_test.py against that exact image.  Variant builds never
# write the normal image: its sha256 is recorded before/after the variant
# build (image/normal.before / normal.after) and compared — skipped, not
# faked, when the normal image does not exist.  Recipe lines containing
# $(MAKE) execute even under -n: the sha256 sandwich and the python run
# stay on their own recipe lines (the dry-run contract).

# Explicit variant image paths (mirror the IMAGE_DIR computation the variant
# sub-make performs, so the suite runs against the exact image just built).
TEST_SYSTEST_IMAGE  := $(IMAGE_SET_ROOT)/systest/disk.img
TEST_NETTEST_IMAGE  := $(IMAGE_SET_ROOT)/nettest/disk.img
TEST_INITTAB_IMAGE  := $(IMAGE_SET_ROOT)/inittab-test/disk.img
TEST_SELFTEST_IMAGE := $(IMAGE_SET_ROOT)/selftest/disk.img
# terminal-present needs the per-second [term-present] serial records
# (USER_DEBUG=1) — it builds its own image variant so the normal image
# keeps the serial port clean.
TEST_TERMINAL_PRESENT_IMAGE := $(IMAGE_SET_ROOT)/user-debug/disk.img
TEST_ARCH10_CAPACITY_IMAGE := $(IMAGE_SET_ROOT)/arch10-capacity/disk.img
TEST_USERSPACE_TEST_IMAGE := $(IMAGE_SET_ROOT)/userspace-test/disk.img
# The fd_refcount selftest asserts actual cross-CPU coverage.  Four vCPUs
# avoid a scheduler-migration false negative seen with the interactive
# default of two, while keeping this test-only setting independently
# overridable.
KERNEL_SELFTEST_SMP ?= 4

DRIVER_MODEL_LOG_DIR := $(OS01_ROOT)/test-results/driver-model
.PHONY: _test-driver-model-prep _test-driver-model-run
# _test-driver-model-prep builds the canonical (non-fault) disk image
# which the matrix harness needs for all the no-fault cases.  Fault
# cases build their own variant images via `make DRIVER_MODEL_FAULT=<fault>`.
_test-driver-model-prep:
	@mkdir -p $(DRIVER_MODEL_LOG_DIR)
	$(MAKE) --no-print-directory disk.img
_test-driver-model-run:
	@mkdir -p $(DRIVER_MODEL_LOG_DIR)
	DRIVER_MODEL_LOG_DIR="$(DRIVER_MODEL_LOG_DIR)" \
	  OS01_BUILD_DIR="$(abspath $(BUILD_DIR))" \
	  IMAGE_SET="$(IMAGE_SET)" \
	  IMAGE_SET_DEFAULT="$(IMAGE_SET_DEFAULT)" \
	  python3 qemutests/driver_matrix_run.py \
	  $(if $(DRIVER_MODEL_DRIVER_CASE),--case $(DRIVER_MODEL_DRIVER_CASE),--case all) \
	  $(if $(DRIVER_MATRIX_DRIVER_SMP),--smp $(DRIVER_MATRIX_DRIVER_SMP),)

# driver-model matrix dispatch target.  `make test-qemu SUITE=driver-model`
# builds the canonical image then runs every matrix case; the
# optional DRIVER_MODEL_DRIVER_CASE narrows to a single case (mirrors
# the per-MODE pattern used by test-aarch64). DRIVER_MATRIX_DRIVER_SMP
# restricts the SMP count(s) passed to the python harness (Task 11
# parked follow-up resolved in Task 12):
#   make test-qemu SUITE=driver-model DRIVER_MATRIX_DRIVER_SMP=1
#   make test-qemu SUITE=driver-model DRIVER_MATRIX_DRIVER_SMP="1 2 4"
test-qemu-driver-model:
	$(MAKE) --no-print-directory _test-driver-model-prep
	$(MAKE) --no-print-directory _test-driver-model-run

# ── x86 boot-* QEMU fault matrices (shared generator) ───────────
# The five SUITE=boot-* matrices share one skeleton: build the normal
# image and hash it (<slug>.normal.before), run the normal CPU matrix,
# build each fault variant through the controlled sub-make and run it
# against its isolated per-case image paths, then re-hash the normal
# image and cmp against the before-hash (each matrix proves it never
# wrote the normal image).  The per-suite python runner is the only
# success criterion — a timeout is never a pass.
#
# $(call boot_matrix_suite,slug,runner.py,timeout-var,variant-flag,
#                           normal-flag,log-root,log-tmpl,extra-flags,cases)
#   slug          catalog/echo id (e.g. boot-lifecycle)
#   timeout-var   per-suite ?= timeout variable (defined next to the call)
#   variant-flag  $(MAKE) <flag>=<case> image for the variant builds
#   normal-flag   extra flags on the normal build (empty, or
#                 "BOOT_*_TEST=none KERNEL_SELFTEST=")
#   log-root/-tmpl --log-dir root + suffix template with @CASE@/@CPUS@
#                 (empty tmpl = runner takes no --log-dir; the runners
#                 create the directory with exist_ok, so reruns of one
#                 matrix reuse the same per-case directory)
#   extra-flags   fixed runner flags (e.g. --build-dir/--profile)
#   cases         "kind:case:cpus" (plus-separated cpus, e.g. 1+2+4); kind:
#                 normal | variant (variant build + run) | plain (reuses
#                 the normal image without a variant build)
#
# Per-suite arch-flavor knobs (BM_<knob>_<slug>, unset = x86 defaults) let
# a non-x86 suite reuse the same generator — the aarch64 boot-contract
# matrix (MODE=boot-contract) does exactly that:
#   BM_RUNNER_PRE_<slug>    args right after the runner (default empty;
#                           --arch <a> is required by boot_contract.py)
#   BM_FIRMWARE_<slug>      --firmware (default $(OVMF_FIRMWARE))
#   BM_QEMU_<slug>          --qemu (default $(QEMU_BIN))
#   BM_NORMAL_IMAGE_<slug>  the normal-case image + hash subject
#                           (default $(NORMAL_IMAGE); hash files land
#                           beside it as <slug>.normal.{before,after})
#   BM_VDIR_<slug>          variant image/kernel dir prefix (default
#                           <slug>; aarch64 must match project.mk's
#                           selector slug boot-contract-<case>)
#   BM_IMAGE_FILE_<slug>    variant image basename (default disk.img)
#   BM_BUILD_TARGET_<slug>  the sub-make build target (default image)
#   BM_UMBRELLA_<slug>      generated umbrella target (default
#                           test-qemu-<slug>)
#
# Generator pitfalls (each was a real bug during the 2026-11-15 slim-down):
#   - GNU make filter patterns support only ONE '%' — case specs are
#     therefore kind-first so "normal:%" etc. work;
#   - a define body stores backslash-newlines verbatim and eval
#     mis-parses them — every RHS/foreach here is ONE line;
#   - a recipe fragment containing real newlines cannot be materialized
#     into an assignment at eval time ("recipe before first target") —
#     the *_LINES values store ESCAPED $(call ...) text (@NL@ markers)
#     and only expand at recipe-execution time.
# (empty / space defined above for _aarch64_mode_gate and reused here)

_boot_matrix_empty :=
space ?= $(_boot_matrix_empty) $(_boot_matrix_empty)

# One newline (the join separator between generated recipe fragments).
define _boot_matrix_nl


endef

# One (case, cpus) run — echo + python in one shell command.  Expanded
# at recipe-execution time, so the per-suite timeout keeps honoring
# command-line overrides.
# $(1)=slug $(2)=case $(3)=cpus $(4)=runner.py $(5)=timeout-var
# $(6)=log-root $(7)=log-tmpl (@CASE@/@CPUS@) $(8)=extra flags
define _boot_matrix_run_line
	@echo "  [test-qemu] SUITE=$(1): case=$(2) cpus=$(3)" && python3 $(4) $(BM_RUNNER_PRE_$(1)) --case $(2) --cpus $(3) --timeout $($(5)) --firmware "$(or $(BM_FIRMWARE_$(1)),$(OVMF_FIRMWARE))" --image "$(TEST_BOOT_$(1)_IMAGE_$(2))" --kernel-elf "$(TEST_BOOT_$(1)_ELF_$(2))" --qemu "$(or $(BM_QEMU_$(1)),$(QEMU_BIN))" $(8) $(if $(7),--log-dir "$(6)/$(subst @CASE@,$(2),$(subst @CPUS@,$(3),$(7)))")
endef

# $(1)=slug $(2)=case $(3)=kind
define _boot_matrix_case_vars
TEST_BOOT_$(1)_IMAGE_$(2) := $(if $(filter variant,$(3)),$(IMAGE_SET_ROOT)/$(or $(BM_VDIR_$(1)),$(1))-$(2)/$(or $(BM_IMAGE_FILE_$(1)),disk.img),$(or $(BM_NORMAL_IMAGE_$(1)),$(NORMAL_IMAGE)))
TEST_BOOT_$(1)_ELF_$(2)   := $(if $(filter variant,$(3)),$(BUILD_DIR)/kernel/$(or $(BM_VDIR_$(1)),$(1))-$(2)/kernel.elf,$(BUILD_DIR)/kernel/kernel.elf)
endef

# Variant case: the deferred run-line list plus the build-then-run rule.
# $(1)=slug $(2)=case $(3)=cpus $(4)=runner.py $(5)=timeout-var
# $(6)=variant-flag $(7)=log-root $(8)=log-tmpl $(9)=extra flags
define _boot_matrix_variant
TEST_$(1)_VARIANT_$(2)_LINES = $$(subst @NL@,$$(_boot_matrix_nl),$$(foreach cpu,$(subst +,$(space),$(3)),@NL@$$(call _boot_matrix_run_line,$(1),$(2),$$(cpu),$(4),$(5),$(7),$(8),$(9))))
.PHONY: _test-$(1)-variant-$(2)
_test-$(1)-variant-$(2):
	@echo "  [test-qemu] SUITE=$(1): building the $(2) variant"
	$$(MAKE) --no-print-directory $(6)=$(2) KERNEL_SELFTEST= $(or $(BM_BUILD_TARGET_$(1)),image)
	$$(TEST_$(1)_VARIANT_$(2)_LINES)
endef

# $(1)=slug $(2)=runner.py $(3)=timeout-var $(4)=variant-flag
# $(5)=normal-flag $(6)=log-root $(7)=log-tmpl $(8)=extra flags $(9)=cases
define boot_matrix_suite
$(foreach spec,$(9),$(eval $(call _boot_matrix_case_vars,$(1),$(word 2,$(subst :, ,$(spec))),$(word 1,$(subst :, ,$(spec))))))
TEST_$(1)_NORMAL_LINES = $$(subst @NL@,$$(_boot_matrix_nl),$$(foreach spec,$(filter normal:% plain:%,$(9)),$$(foreach cpu,$$(subst +,$$(space),$$(word 3,$$(subst :, ,$$(spec)))),@NL@$$(call _boot_matrix_run_line,$(1),$$(word 2,$$(subst :, ,$$(spec))),$$(cpu),$(2),$(3),$(6),$(7),$(8)))))
# 2026-11-20: each variant body MUST be eval'd per iteration. The body
# ends in a TAB recipe line and the next body starts with an assignment;
# concatenated raw inside this foreach, the boundary newline is lost and
# the next variant's TEST_..._LINES assignment merges onto the previous
# variant's last run line (make 4.4.1 verified; broke every multi-variant
# boot matrix at runtime).
$(foreach spec,$(filter variant:%,$(9)),$(eval $(call _boot_matrix_variant,$(1),$(word 2,$(subst :, ,$(spec))),$(word 3,$(subst :, ,$(spec))),$(2),$(3),$(4),$(6),$(7),$(8))))
.PHONY: _test-$(1)-normal-image _test-$(1)-normal-cases _test-$(1)-normal-hash-check
_test-$(1)-normal-image:
	@echo "  [test-qemu] SUITE=$(1): building the normal image"
	$$(MAKE) --no-print-directory $(5) $(or $(BM_BUILD_TARGET_$(1)),image)
	sha256sum "$(or $(BM_NORMAL_IMAGE_$(1)),$(NORMAL_IMAGE))" > "$(dir $(or $(BM_NORMAL_IMAGE_$(1)),$(NORMAL_IMAGE)))$(1).normal.before"
_test-$(1)-normal-hash-check:
	sha256sum "$(or $(BM_NORMAL_IMAGE_$(1)),$(NORMAL_IMAGE))" > "$(dir $(or $(BM_NORMAL_IMAGE_$(1)),$(NORMAL_IMAGE)))$(1).normal.after"
	cmp "$(dir $(or $(BM_NORMAL_IMAGE_$(1)),$(NORMAL_IMAGE)))$(1).normal.before" "$(dir $(or $(BM_NORMAL_IMAGE_$(1)),$(NORMAL_IMAGE)))$(1).normal.after"
.PHONY: _test-$(1)-normal-cases
_test-$(1)-normal-cases:
	$$(TEST_$(1)_NORMAL_LINES)
# Order is deliberate: normal image + hash FIRST, then the normal
# matrix, then each fault variant (build + run), the hash re-check last.
# The umbrella drives each step with sequential recursive sub-makes
# instead of sibling prerequisites: GNU make schedules sibling
# prerequisites in parallel under -j, and concurrent variant builds race
# the shared artifacts/rootfs and the normal image (CI 50451201561).
.PHONY: $(or $(BM_UMBRELLA_$(1)),test-qemu-$(1))
$(or $(BM_UMBRELLA_$(1)),test-qemu-$(1)):
	$$(MAKE) --no-print-directory _test-$(1)-normal-image
	$$(MAKE) --no-print-directory _test-$(1)-normal-cases
	$(foreach spec,$(filter variant:%,$(9)),$$(MAKE) --no-print-directory _test-$(1)-variant-$(word 2,$(subst :, ,$(spec))) || exit 1; )
	$$(MAKE) --no-print-directory _test-$(1)-normal-hash-check
endef

BOOT_LIFECYCLE_TIMEOUT ?= 90
$(eval $(call boot_matrix_suite,boot-lifecycle,qemutests/boot_lifecycle.py,BOOT_LIFECYCLE_TIMEOUT,X86_SMP_BOOT_TEST,,$(abspath $(BUILD_DIR))/test-results/boot-lifecycle,@CASE@-@CPUS@,--build-dir "$(abspath $(BUILD_DIR))" --profile "$(PROFILE)",normal:normal:1+2+4+8 variant:delay-online:2+4 variant:no-online:2 variant:no-scheduler:2))

BOOT_IRQ_TIME_TIMEOUT ?= 90
$(eval $(call boot_matrix_suite,boot-irq-time,qemutests/boot_irq_time.py,BOOT_IRQ_TIME_TIMEOUT,X86_BOOT_IRQ_TIME_TEST,,$(abspath $(BUILD_DIR))/test-results/boot-irq-time,@CASE@-@CPUS@,--build-dir "$(abspath $(BUILD_DIR))" --profile "$(PROFILE)",normal:normal:1+2+4+8 variant:force-rtc:2 variant:rtc-timeout:1 variant:bsp-lapic-fail:1+2+4 variant:unsafe-open:1))

BOOT_FAILURE_TIMEOUT ?= 90
$(eval $(call boot_matrix_suite,boot-failure,qemutests/boot_failure.py,BOOT_FAILURE_TIMEOUT,BOOT_FAILURE_TEST,,,,--build-dir "$(abspath $(BUILD_DIR))" --profile "$(PROFILE)",normal:normal:1+2+4 variant:required-subsys:1+2 variant:optional-subsys:1+2 variant:registration:1 variant:root:1 variant:tty:1 variant:pty:1 variant:stdio:1+2 variant:init:1+2 variant:child-fds:1+2))

BOOT_CONTRACT_TIMEOUT ?= 120
# d10cc2d2 made boot_contract.py's --arch required; the x86 suite's run
# lines were never given it (every real run died in argparse before
# booting QEMU). Sourced through the generator's per-slug knob.
BM_RUNNER_PRE_boot-contract := --arch x86_64
$(eval $(call boot_matrix_suite,boot-contract,qemutests/boot_contract.py,BOOT_CONTRACT_TIMEOUT,BOOT_CONTRACT_TEST,BOOT_CONTRACT_TEST=none KERNEL_SELFTEST=,$(abspath $(BUILD_DIR))/test-results/boot-contract,x86_64-@CASE@-@CPUS@cpu,,normal:normal:1+2+4 variant:reverse:1+2 variant:missing:1 variant:cycle:1))

BOOT_SERVICES_TIMEOUT ?= 120
$(eval $(call boot_matrix_suite,boot-services,qemutests/boot_services.py,BOOT_SERVICES_TIMEOUT,BOOT_SERVICES_TEST,BOOT_SERVICES_TEST=none KERNEL_SELFTEST=,$(abspath $(BUILD_DIR))/test-results/boot-services,@CASE@-@CPUS@cpu,--build-dir "$(abspath $(BUILD_DIR))" --profile "$(PROFILE)",normal:normal:1+2+4+8 plain:no-net:1+2 variant:overlap:2+4))

# Umbrella target combining the 5 x86_64 boot matrix suites into SUITE=boot-x86.
# Run sequentially: each suite rebuilds and hashes the shared normal disk.img,
# so sibling prerequisites under -j race on rootfs.next / debugfs.
.PHONY: test-qemu-boot-x86
test-qemu-boot-x86:
	$(MAKE) --no-print-directory test-qemu-boot-lifecycle
	$(MAKE) --no-print-directory test-qemu-boot-irq-time
	$(MAKE) --no-print-directory test-qemu-boot-failure
	$(MAKE) --no-print-directory test-qemu-boot-contract
	$(MAKE) --no-print-directory test-qemu-boot-services

# ── aarch64 boot-contract (MODE=boot-contract) via the same generator ──
# The aarch64 boot-contract matrix reuses the x86 boot_matrix_suite
# generator (same runner, same case set, same sequence) with the aarch64
# image/ELF/QEMU/firmware plumbing through the BM_*_<slug> knobs. The
# generated umbrella IS the MODE run target (test-aarch64 MODE=boot-
# contract -> $(MAKE) _test-aarch64-run-boot-contract), so no extra
# dispatch layer exists. The variant image/kernel dirs follow project.mk's
# selector slug (boot-contract-<case>), NOT the suite slug — hence
# BM_VDIR. The hash files are <suite-slug>.normal.{before,after} beside
# the normal image (boot-contract-aarch64.normal.* — renamed from the
# old aarch64-boot-contract.normal.*; transient build artifacts).
BM_RUNNER_PRE_boot-contract-aarch64   := --arch aarch64
BM_FIRMWARE_boot-contract-aarch64     := $(AARCH64_UEFI_FIRMWARE)
BM_QEMU_boot-contract-aarch64         := $(AARCH64_QEMU)
BM_NORMAL_IMAGE_boot-contract-aarch64 := $(IMAGE_SET_ROOT)/disk.img
BM_VDIR_boot-contract-aarch64         := boot-contract
BM_IMAGE_FILE_boot-contract-aarch64   := disk.img
BM_BUILD_TARGET_boot-contract-aarch64 := image
BM_UMBRELLA_boot-contract-aarch64     := _test-aarch64-run-boot-contract
$(eval $(call boot_matrix_suite,boot-contract-aarch64,qemutests/boot_contract.py,BOOT_CONTRACT_TIMEOUT,BOOT_CONTRACT_TEST,BOOT_CONTRACT_TEST=none KERNEL_SELFTEST=,$(abspath $(BUILD_DIR))/test-results/boot-contract,aarch64-@CASE@-@CPUS@cpu,,normal:normal:1+2+4 variant:reverse:1+2 variant:missing:1 variant:cycle:1))





# ── intr-x86: isolated destructive #BP / NMI acceptance ─────────
# Task 5 (spec §9.3): the two fatal entries that cannot be exercised
# through the ordinary boot get their OWN kernel/image variant and
# single-CPU boot: bp (kernel #BP; saved RIP must equal the resume label
# resolved from the VARIANT ELF) and nmi (REAL hardware NMI over QMP
# `inject-nmi`).  Built via the controlled sub-make (probe-selection
# macro in KERNEL_EXTRA_CFLAGS); qemutests/x86_intr_fault.py's parser is
# the only success criterion.  Pre-build and run stay on their OWN
# recipe lines ($(MAKE) executes under -n; see test-qemu's note).
INTR_X86_TIMEOUT ?= 120
# $(1)=slug $(2)=variant-flag-val $(3)=runner-script-and-fixed-flags $(4)=case-arg
define _intr_x86_case
.PHONY: _test-intr-x86-$(1)
_test-intr-x86-$(1):
	@echo "  [test-qemu] SUITE=intr-x86: building the selftest image"
	$$(MAKE) --no-print-directory KERNEL_SELFTEST=1 image
	@echo "  [test-qemu] SUITE=intr-x86: running the $(1) case"
	python3 $(3) --case $(4) \
	  --timeout $$(INTR_X86_TIMEOUT) \
	  --firmware "$$(OVMF_FIRMWARE)" \
	  --image "$$(IMAGE_SET_ROOT)/selftest/disk.img" \
	  --elf "$$(BUILD_DIR)/kernel/selftest/kernel.elf" \
	  --nm "$$(LLVM_NM)" \
	  --qemu "$$(QEMU_BIN)" \
	  --build-dir "$$(abspath $$(BUILD_DIR))" --profile "$$(PROFILE)" \
	  --log-dir "$$(abspath $$(BUILD_DIR))/test-results/intr-x86/$(2)-$$$$(date -u +%Y%m%dT%H%M%S)-$$$$$$$$"
endef
$(eval $(call _intr_x86_case,bp,bp,qemutests/x86_intr_fault.py,bp))
$(eval $(call _intr_x86_case,nmi,nmi,qemutests/x86_intr_fault.py,nmi))
$(eval $(call _intr_x86_case,trace-read,trace-read,qemutests/exception_trace.py --profile "$$(PROFILE)",read))
$(eval $(call _intr_x86_case,trace-bad-fp,trace-bad-fp,qemutests/exception_trace.py --profile "$$(PROFILE)",bad-fp))

.PHONY: test-qemu-intr-x86
test-qemu-intr-x86:
	$(MAKE) --no-print-directory _test-intr-x86-bp
	$(MAKE) --no-print-directory _test-intr-x86-nmi
	$(MAKE) --no-print-directory _test-intr-x86-trace-read
	$(MAKE) --no-print-directory _test-intr-x86-trace-bad-fp

# Per-SUITE lookups (TEST_QEMU_SUITE_IDS, TEST_QEMU_FLAVOR_*, TEST_QEMU_IMG_*)
# and TEST_SUITE_CATALOG_DATA are generated into mk/generated/test-dispatch.mk.
TERMINAL_PRESENT_BASELINE_LOG ?= $(OS01_ROOT)/qemutests/baselines/terminal-present/serial.log
TEST_DOOM_IMAGE                = $(IMAGE_SET_ROOT)/doom-test/disk.img
TEST_DISPATCH_GEN := $(OS01_ROOT)/mk/generated/test-dispatch.mk
ifeq ($(wildcard $(TEST_DISPATCH_GEN)),)
$(error test-dispatch.mk missing; run 'make regen-test-catalog')
endif
include $(TEST_DISPATCH_GEN)

# USB boot gate.  `usb-boot` is a catalog suite since M1b (see the
# generated test-dispatch.mk) and is registered nightly; USB_BOOT_CASE
# selects one sub-case.
USB_BOOT_CASE ?= readonly
USB_BOOT_TIMEOUT ?= 120
USB_BOOT_AHCI_IMAGE := $(abspath $(IMAGE_SET_ROOT))/disk-ahci-usb-test.img
# One job-private log directory per invocation.  A Make variable (not a
# shell variable) so the same path is visible to every recipe line; the
# PID of the parse-time shell keeps concurrent jobs from colliding.
USB_BOOT_JOB_DIR := $(abspath $(BUILD_DIR))/test-results/usb-boot/$(shell date -u +%Y%m%dT%H%M%S)-$(shell echo $$$$)
USB_HID_CASE ?= direct
USB_HID_TIMEOUT ?= 180
USB_HID_JOB_DIR := $(abspath $(BUILD_DIR))/test-results/usb-hid/$(USB_HID_CASE)-smp$(SMP)-$(shell date -u +%Y%m%dT%H%M%S)-$(shell echo $$$$)

.PHONY: test-qemu
# Use the per-SUITE Make variables from Step 1. The image path is
# informational — it is NOT used as a prerequisite, because the
# variant image path has no direct build rule (the chain is `image` (phony)
# → `$(DISK_IMG)` (variable) → rule in mk/components/image.mk). Listing
# the raw image path as a prereq fails with "No rule to make target"
# (verified: `make -n test-qemu SUITE=systest` errors with the systest
# variant path). The variant build is triggered by a `$(MAKE) ... image`
# sub-make inside the recipe.
# Reject syscall E2E combined with kernel-selftest at parse time so it
# aborts before any build. This check must run before any prerequisites
# are built.
ifneq ($(filter test-qemu,$(MAKECMDGOALS)),)
ifeq ($(SUITE),systest)
ifeq ($(KERNEL_SELFTEST),1)
$(error ERROR: syscall E2E must not be combined with KERNEL_SELFTEST=1)
endif
endif
ifeq ($(SUITE),arch10-capacity)
ifneq ($(filter 1,$(CAPACITY_TEST)),1)
$(error ERROR: test-qemu SUITE=arch10-capacity requires CAPACITY_TEST=1 on the top-level make invocation)
endif
endif
ifeq ($(SUITE),arch6-fsstress)
ifneq ($(SMP),4)
$(error ERROR: test-qemu SUITE=arch6-fsstress requires SMP=4 on the top-level make invocation)
endif
ifneq ($(QEMU_SMP),)
ifneq ($(QEMU_SMP),4)
$(error ERROR: test-qemu SUITE=arch6-fsstress requires QEMU_SMP=4 (got QEMU_SMP=$(QEMU_SMP)))
endif
endif
endif
endif

SYSTEST_TIMEOUT ?= 120

test-qemu: SUITE ?= phase-0
test-qemu: SUITE := $(SUITE)
test-qemu: export OS01_QEMU_CASE := $(OS01_QEMU_CASE)
ifneq ($(filter test-qemu,$(MAKECMDGOALS)),)
ifneq ($(strip $(OS01_QEMU_CASE)),)
ifneq ($(SUITE),phase-0)
$(error OS01_QEMU_CASE requires SUITE=phase-0)
endif
endif
TEST_QEMU_SUBSUITES := gfx resolution monitor inittab-phase gui-desktop wm terminal-wm usb-boot usb-hid dynamic-smp dynamic-smp-product
TEST_QEMU_FLAVOR_inittab-phase ?= INITTAB_FILE=config/inittab.test
TEST_QEMU_IMG_inittab-phase ?= $(TEST_INITTAB_IMAGE)
TEST_QEMU_FLAVOR_gui-desktop ?= OS01_TESTD=1
TEST_QEMU_IMG_gui-desktop ?= $(IMAGE_SET_ROOT)/testd/disk.img
WM_TESTD_VARIANT := testd$(if $(filter 1,$(KERNEL_LOCKDEP)),-lockdep)$(if $(filter 1,$(KERNEL_EVENT_TRACE)),-event-trace)
TEST_QEMU_FLAVOR_wm ?= OS01_TESTD=1
TEST_QEMU_IMG_wm ?= $(IMAGE_SET_ROOT)/$(WM_TESTD_VARIANT)/disk.img
TEST_QEMU_FLAVOR_terminal-wm ?= OS01_TESTD=1
TEST_QEMU_IMG_terminal-wm ?= $(IMAGE_SET_ROOT)/$(WM_TESTD_VARIANT)/disk.img
TEST_QEMU_IMG_gfx ?= $(NORMAL_IMAGE)
TEST_QEMU_IMG_resolution ?= $(DISK_IMG)
TEST_QEMU_IMG_monitor ?= $(NORMAL_IMAGE)
TEST_QEMU_IMG_usb-boot ?= $(NORMAL_IMAGE)
TEST_QEMU_IMG_usb-hid ?= $(NORMAL_IMAGE)
TEST_QEMU_FLAVOR_dynamic-smp ?= KERNEL_SELFTEST=1
TEST_QEMU_IMG_dynamic-smp ?= $(TEST_SELFTEST_IMAGE)
TEST_QEMU_IMG_dynamic-smp-product ?= $(NORMAL_IMAGE)

ifneq ($(filter $(SUITE),curl-dns-x86_64 curl-dns-aarch64),)
$(error ERROR: SUITE=$(SUITE) is a standalone suite; run 'make PROFILE=x86_64-clang test-curl-dns' or 'make PROFILE=aarch64-clang test-curl-dns')
endif
ifneq ($(filter $(SUITE),curl-tls-x86_64 curl-tls-aarch64),)
$(error ERROR: SUITE=$(SUITE) is a standalone suite; run 'make PROFILE=x86_64-clang test-curl-tls' or 'make PROFILE=aarch64-clang test-curl-tls')
endif
ifneq ($(filter $(SUITE),x86-job-control-e2e aarch64-job-control-e2e),)
$(error ERROR: SUITE=$(SUITE) is a standalone suite; run 'make test-job-control-e2e' (x86_64) or 'make PROFILE=aarch64-clang test-aarch64-job-control-e2e')
endif
ifeq ($(filter $(SUITE),$(TEST_QEMU_SUITE_IDS) $(TEST_QEMU_SUBSUITES)),)
$(error ERROR: SUITE must be one of: $(TEST_QEMU_SUITE_IDS), got '$(SUITE)')
endif
ifneq ($(strip $(QEMU_SMP_MATRIX)),)
ifeq ($(filter phase-0 systest dynamic-smp dynamic-smp-product dynamic-smp-all,$(SUITE)),)
$(error ERROR: QEMU_SMP_MATRIX is only supported for SUITE=phase-0, systest, dynamic-smp, dynamic-smp-product or dynamic-smp-all)
endif
ifneq ($(filter-out 1 2 4 8 16 65,$(QEMU_SMP_MATRIX)),)
$(error ERROR: QEMU_SMP_MATRIX must contain only CPU counts 1 2 4 8 16 65)
endif
ifneq ($(words $(QEMU_SMP_MATRIX)),$(words $(sort $(QEMU_SMP_MATRIX))))
$(error ERROR: QEMU_SMP_MATRIX must not repeat CPU counts)
endif
ifneq ($(strip $(QEMU_SMP)),)
$(error ERROR: QEMU_SMP_MATRIX cannot be combined with QEMU_SMP)
endif
endif
endif
TEST_QEMU_DELEGATED_SUITES := intr-x86 boot-x86 boot-lifecycle boot-irq-time boot-failure boot-contract boot-services usb-x86 dynamic-smp-all wm-all display-smoke gui-all x86-runtime-smoke
TEST_QEMU_SKIP_HASH_SUITES := phase-0 gfx resolution driver-model monitor terminal-present terminal-wm gui gui-desktop wm dynamic-smp-product
TEST_QEMU_SKIP_RUN_SUITES  := driver-model $(TEST_QEMU_DELEGATED_SUITES) usb-x86 usb-boot usb-hid

# Shared doom asset gate + build (used by both test-qemu and _test-suite-prepare).
# $(1)=exit-code
define _doom_suite_build
if [ "$(DOOM_ASSET_COUNT)" != "4" ]; then \
  echo "ERROR: SUITE=doom requires all four DOOM_IWAD variables to be provided" >&2; exit $(1); \
fi; \
$(MAKE) MAKEOVERRIDES= DOOM_TEST=1 $(TEST_DOOM_IMAGE) || exit 1
endef

# Firmware remains a prerequisite for every suite. No image-path prereq:
# the variant image is built by the recursive make below.
test-qemu: $(if $(filter x86-qemu,$(PROFILE_CAPABILITIES)),$(OVMF_FIRMWARE))
	$(call require_capability,x86-qemu)
	@echo "  [test-qemu] SUITE=$(SUITE) flavor=$(TEST_QEMU_FLAVOR_$(SUITE)) img=$(TEST_QEMU_IMG_$(SUITE))"
	# Normal-image hash guard.  Skipped for suites that never write the
	# normal image.  intr-x86 is NOT skipped: it builds isolated fault
	# variants and the guard proves it.
	@if [ -z "$(filter $(SUITE),$(TEST_QEMU_SKIP_HASH_SUITES))" ] && [ -f "$(NORMAL_IMAGE)" ]; then \
	  sha256sum "$(NORMAL_IMAGE)" > "$(NORMAL_IMAGE_DIR)/normal.before"; \
	fi
	# Build step. THIS RECIPE LINE CONTAINS ``$(MAKE)`` AND IS DELIBERATELY
	# KEPT ON ITS OWN LOGICAL LINE: GNU make executes such lines even under
	# ``make -n``, while ``python3 qemutests/run_test.py`` (a later line)
	# is only printed — that split is what keeps the dry-run contract of
	# build_contract.sh ``targets`` and MakeFailureDryRunTests intact.
	# Keep the two on SEPARATE recipe lines; see fix/ci-test-qemu-dryrun.
	@if [ "$(SUITE)" = "driver-model" ]; then \
	  DRIVER_MODEL_DRIVER_CASE="$(DRIVER_MODEL_DRIVER_CASE)" \
	  DRIVER_MATRIX_DRIVER_SMP="$(DRIVER_MATRIX_DRIVER_SMP)" \
	  $(MAKE) --no-print-directory test-qemu-driver-model || exit 1; \
	elif [ -n "$(filter $(SUITE),$(TEST_QEMU_DELEGATED_SUITES))" ]; then \
	  $(MAKE) --no-print-directory test-qemu-$(SUITE) || exit 1; \
	elif [ "$(SUITE)" = "usb-boot" ]; then \
	  for c in readonly dual ahci persistence superspeed hub; do \
	    $(MAKE) --no-print-directory test-qemu-usb-boot USB_BOOT_CASE=$$c || exit 1; \
	  done; \
	elif [ "$(SUITE)" = "usb-hid" ]; then \
	  for c in direct hub; do \
	    for s in 1 2; do \
	      $(MAKE) --no-print-directory test-qemu-usb-hid USB_HID_CASE=$$c SMP=$$s || exit 1; \
	    done; \
	  done; \
	elif [ "$(SUITE)" = "doom" ]; then \
	  $(call _doom_suite_build,1); \
	else \
	  if [ "$(SUITE)" = "systest" ] && [ -n "$(CASE)" ]; then \
	    case "$(CASE)" in *[!A-Za-z0-9_.-]*) echo "ERROR: CASE='$(CASE)' must match [A-Za-z0-9_.-]+ (see user/systest.c --list)" >&2; exit 2;; esac; \
	    mkdir -p "$(abspath $(BUILD_DIR))/config" || exit 1; \
	    printf 'tty1:once:/bin/systest --case %s\n' "$(CASE)" > "$(abspath $(BUILD_DIR))/config/inittab.systest.case" || exit 1; \
	    $(MAKE) OS01_SYSTEST=1 INITTAB_FILE="$(abspath $(BUILD_DIR))/config/inittab.systest.case" image || exit 1; \
	  else \
	    if [ "$(SUITE)" = "wm" ]; then \
	      $(MAKE) --no-print-directory wm-viewer-headless || exit 1; \
	    fi; \
	    $(MAKE) $(TEST_QEMU_FLAVOR_$(SUITE)) image || exit 1; \
	  fi; \
	fi
	# Hash guard AFTER the build (own recipe line, no ``$(MAKE)``).
	@if [ -z "$(filter $(SUITE),$(TEST_QEMU_SKIP_HASH_SUITES) usb-boot usb-hid)" ] && [ -f "$(NORMAL_IMAGE_DIR)/normal.before" ]; then \
	  sha256sum "$(NORMAL_IMAGE)" > "$(NORMAL_IMAGE_DIR)/normal.after" || exit 1; \
	  cmp "$(NORMAL_IMAGE_DIR)/normal.before" "$(NORMAL_IMAGE_DIR)/normal.after" || exit 1; \
	fi
	# Run the harness (own recipe line, no ``$(MAKE)`` — therefore NOT
	# executed under ``make -n``). Delegated suites and usb-boot/usb-hid
	# run their own per-case harnesses inside their sub-targets.
	@if [ -z "$(filter $(SUITE),$(TEST_QEMU_SKIP_RUN_SUITES))" ]; then \
	  set -e; \
	  image="$(TEST_QEMU_IMG_$(SUITE))"; \
	  matrix="$(strip $(QEMU_SMP_MATRIX))"; \
	  run_dir=; \
	  if [ -n "$$matrix" ] || [ -n "$$OS01_QEMU_CASE" ]; then \
	    run_dir=$$(mktemp -d "$$(dirname -- "$$image")/.qemu-smp.XXXXXX"); \
	    trap 'rm -f -- "$$run_dir"/smp-*.img; rmdir -- "$$run_dir"' EXIT; \
	    trap 'exit 130' INT; \
	    trap 'exit 143' TERM; \
	  fi; \
	  for cpus in $${matrix:-default}; do \
	    disk="$$image"; \
	    if [ -n "$$run_dir" ]; then \
	      disk="$$run_dir/smp-$$cpus.img"; \
	      cp --reflink=auto --sparse=always -- "$$image" "$$disk"; \
	    fi; \
	    if [ -n "$$matrix" ]; then \
	      export QEMU_SMP="$$cpus"; \
	      echo "  [test-qemu] $(SUITE) @ $$cpus CPU(s)"; \
	    fi; \
	    DISK_IMG="$$disk" \
	    $(if $(filter arch6-fsstress,$(SUITE)),QEMU_SMP="$(SMP)") \
	    OVMF_FIRMWARE="$(OVMF_FIRMWARE)" \
	    NETWORK_NIC="$(NETWORK_NIC)" \
	    FB_RESOLUTION_TEST="$(FB_RESOLUTION_TEST)" \
	    TERMINAL_PRESENT_BASELINE_LOG="$(TERMINAL_PRESENT_BASELINE_LOG)" \
	    OS01_BUILD_DIR="$(abspath $(BUILD_DIR))" \
	    OS01_PROFILE="$(PROFILE)" \
	    IMAGE_SET="$(IMAGE_SET)" \
	    IMAGE_SET_DEFAULT="$(IMAGE_SET_DEFAULT)" \
	    OS01_RESOLUTION_RESULT_DIR="$(abspath $(BUILD_DIR)/test-results/resolution)" \
	    SYSTEST_CASE="$(CASE)" \
	    SYSTEST_TIMEOUT="$(SYSTEST_TIMEOUT)" \
	    python3 qemutests/run_test.py $(SUITE) || exit $$?; \
	    if [ -n "$$run_dir" ]; then rm -f -- "$$disk"; fi; \
	  done; \
	fi

# ── USB boot gate (dedicated single-case target) ──────────
# Direct invocation of one sub-case: the runner owns its private USB-only
# QEMU topology and proves OVMF loaded BOOTX64.EFI + kernel.bin from USB,
# that the kernel enumerated the MSC interface, and that it mounted the
# GUID-selected usba root.  The source image is read-only input — the hash
# sandwich is one shell line so the after-hash and cmp run even when the
# runner reports FAIL, and `$status` preserves the runner verdict as the
# exit status.  No $(MAKE) in the recipe — the -n dry-run prints exactly
# one `python3 qemutests/usb_boot.py` invocation.
ifneq ($(filter rootfs,$(PROFILE_CAPABILITIES)),)
$(USB_BOOT_AHCI_IMAGE): $(ROOTFS_MANIFEST) $(UEFI_EFI) $(HOST_MKDISK) $(IMAGE_KERNEL_ARTIFACT)
	@$(MAKE) -C tools check-deps HOST_TOOLS_DIR=$(BUILD_DIR)/host-tools
	@mkdir -p $(dir $@) $(dir $@)tmp-ahci
	@$(HOST_MKDISK) --output $@ --efi $(UEFI_EFI) \
	  --temp-dir $(dir $@)tmp-ahci --rootfs-manifest $(ROOTFS_MANIFEST) \
	  --esp-kernel-src $(IMAGE_KERNEL_SRC)
endif

# Hash-sandwich halves shared by test-qemu-usb-boot / test-qemu-usb-hid:
# record the normal image sha before the run, and after the run compare it
# again — any mismatch means the runner modified the source image and fails.
# The python runner stays between the two expansions with its own
# multi-line command (kept out of the $(call) arguments: case-specific
# $(if) flags would make the argument commas fragile).
#   usb_hash_before $(1)=job dir
#   usb_hash_after  $(1)=job dir  $(2)=target label for the error message
define usb_hash_before
mkdir -p "$(1)"; \
sha256sum "$(NORMAL_IMAGE)" > "$(1)/image.before";
endef
define usb_hash_after
status=$$?; \
sha256sum "$(NORMAL_IMAGE)" > "$(1)/image.after"; \
if ! cmp -s "$(1)/image.before" "$(1)/image.after"; then \
  echo "ERROR: $(2) modified the source image $(NORMAL_IMAGE)" >&2; \
  exit 1; \
fi; \
exit $$status
endef

.PHONY: test-qemu-usb-boot
test-qemu-usb-boot: $(if $(filter x86-qemu,$(PROFILE_CAPABILITIES)),$(NORMAL_IMAGE) $(OVMF_FIRMWARE) $(if $(filter dual ahci,$(USB_BOOT_CASE)),$(USB_BOOT_AHCI_IMAGE)) $(if $(filter persistence,$(USB_BOOT_CASE)),$(USER_ARTIFACT_DIR)/usb_boot_probe.elf))
	$(call require_capability,x86-qemu)
	@case "$(USB_BOOT_CASE)" in \
	  readonly|dual|ahci|persistence|superspeed|hub) ;; \
	  *) echo "USB_BOOT_CASE must be readonly, dual, ahci, persistence, superspeed, or hub, got '$(USB_BOOT_CASE)'" >&2; exit 2;; \
	esac
	@set +e; \
	$(call usb_hash_before,$(USB_BOOT_JOB_DIR)) \
	python3 qemutests/usb_boot.py --case "$(USB_BOOT_CASE)" \
	  --qemu "$(QEMU_BIN)" --firmware "$(OVMF_FIRMWARE)" \
	  --disk "$(NORMAL_IMAGE)" \
	  $(if $(filter dual ahci,$(USB_BOOT_CASE)),--ahci-disk "$(USB_BOOT_AHCI_IMAGE)") \
	  $(if $(filter persistence,$(USB_BOOT_CASE)),--probe-elf "$(USER_ARTIFACT_DIR)/usb_boot_probe.elf") \
	  --smp "$(SMP)" \
	  --timeout "$(USB_BOOT_TIMEOUT)" \
	  --log-dir "$(USB_BOOT_JOB_DIR)"; \
	$(call usb_hash_after,$(USB_BOOT_JOB_DIR),test-qemu-usb-boot)

.PHONY: test-qemu-usb-hid
test-qemu-usb-hid: $(if $(filter x86-qemu,$(PROFILE_CAPABILITIES)),$(NORMAL_IMAGE) $(OVMF_FIRMWARE) $(USER_ARTIFACT_DIR)/usb_hid_probe.elf)
	$(call require_capability,x86-qemu)
	@case "$(USB_HID_CASE)" in \
	  direct|hub) ;; \
	  *) echo "USB_HID_CASE must be direct or hub, got '$(USB_HID_CASE)'" >&2; exit 2;; \
	esac
	@set +e; \
	$(call usb_hash_before,$(USB_HID_JOB_DIR)) \
	python3 qemutests/usb_hid.py --case "$(USB_HID_CASE)" \
	  --qemu "$(QEMU_BIN)" --firmware "$(OVMF_FIRMWARE)" \
	  --disk "$(NORMAL_IMAGE)" \
	  --probe-elf "$(USER_ARTIFACT_DIR)/usb_hid_probe.elf" \
	  --smp "$(SMP)" \
	  --timeout "$(USB_HID_TIMEOUT)" \
	  --log-dir "$(USB_HID_JOB_DIR)"; \
	$(call usb_hash_after,$(USB_HID_JOB_DIR),test-qemu-usb-hid)

# Umbrella target combining x86_64 USB boot + USB HID suites into SUITE=usb-x86
.PHONY: test-qemu-usb-x86
test-qemu-usb-x86:
	$(MAKE) --no-print-directory test-qemu SUITE=usb-boot
	$(MAKE) --no-print-directory test-qemu SUITE=usb-hid

# Umbrella target combining x86_64 dynamic-smp + dynamic-smp-product
.PHONY: test-qemu-dynamic-smp-all
test-qemu-dynamic-smp-all:
	$(MAKE) --no-print-directory test-qemu SUITE=dynamic-smp KERNEL_SELFTEST=1 QEMU_SMP_MATRIX="$(or $(QEMU_SMP_MATRIX),16 65)"
	$(MAKE) --no-print-directory test-qemu SUITE=dynamic-smp-product QEMU_SMP_MATRIX="$(or $(QEMU_SMP_MATRIX),16 65)"

# Umbrella target combining x86_64 wm + terminal-wm (both OS01_TESTD=1)
.PHONY: test-qemu-wm-all
test-qemu-wm-all:
	$(MAKE) --no-print-directory test-qemu SUITE=wm
	$(MAKE) --no-print-directory test-qemu SUITE=terminal-wm

# Umbrella target combining x86_64 gfx + resolution smoke suites
.PHONY: test-qemu-display-smoke
test-qemu-display-smoke:
	$(MAKE) --no-print-directory test-qemu SUITE=gfx
	$(MAKE) --no-print-directory test-qemu SUITE=resolution

# Umbrella target combining x86_64 display-smoke + monitor + inittab-phase
.PHONY: test-qemu-x86-runtime-smoke
test-qemu-x86-runtime-smoke:
	$(MAKE) --no-print-directory test-qemu SUITE=gfx
	$(MAKE) --no-print-directory test-qemu SUITE=resolution
	$(MAKE) --no-print-directory test-qemu SUITE=monitor
	$(MAKE) --no-print-directory test-qemu SUITE=inittab-phase

# Umbrella target combining x86_64 gui-desktop (tolerant)
.PHONY: test-qemu-gui-all
test-qemu-gui-all:
	@rc=0; \
	  $(MAKE) --no-print-directory test-qemu SUITE=gui-desktop || rc=$$?; \
	  exit $$rc

# Exercise repeated exec/exit through the normal terminal and ash path.
.PHONY: test-syscall-repeat
ifneq ($(filter test-syscall-repeat,$(MAKECMDGOALS)),)
ifneq ($(filter 1,$(OS01_SYSTEST) $(KERNEL_SELFTEST)),)
$(error ERROR: test-syscall-repeat requires normal init and KERNEL_SELFTEST=0)
endif
endif
TEST_SYSTEST_REPEAT_IMAGE := $(BUILD_DIR)/image/sets/test-suite/disk.img
test-syscall-repeat: $(if $(filter x86-qemu,$(PROFILE_CAPABILITIES)),$(OVMF_FIRMWARE))
	$(call require_capability,x86-qemu)
	$(MAKE) --no-print-directory IMAGE_SET=test-suite image
	python3 qemutests/x86_64_systest_repeat.py --disk "$(TEST_SYSTEST_REPEAT_IMAGE)" \
	  --firmware "$(OVMF_FIRMWARE)" --qemu "$(QEMU_BIN)" --memory "$(MEMORY)" \
	  --smp "$(SMP)" --timeout 180 \
	  --build-dir "$(abspath $(BUILD_DIR))" --profile "$(PROFILE)"

# test-syscall — retained AGENTS.md-required alias exception.
#
# AGENTS.md (Build and test) requires the literal invocation
#   `make OS01_SYSTEST=1 test-syscall`
# even though the canonical bucket target is `test-qemu SUITE=systest`.
# All other forwarding aliases were removed in the 2026-09-26 cleanup
# (see docs/build/build.md, 测试别名与独立检查); this is the single
# permitted exception. The recipe is a one-liner that delegates to
# the canonical bucket target with the same flag set so the alias
# never drifts from the underlying harness.
#
# Two parse-time gates enforce AGENTS.md's contract:
#  - OS01_SYSTEST must be 1 (systest is the only init mode supported
#    by this alias — running it with the normal inittab would not
#    load /bin/systest as PID 1).
#  - KERNEL_SELFTEST must NOT be 1 (in-kernel selftests spawn kthreads
#    at boot which interfere with systest's fork+exec+waitpid test).
.PHONY: test-syscall
ifneq ($(filter test-syscall,$(MAKECMDGOALS)),)
ifneq ($(OS01_SYSTEST),1)
$(error ERROR: test-syscall requires OS01_SYSTEST=1 on the top-level make invocation (AGENTS.md))
endif
ifeq ($(KERNEL_SELFTEST),1)
$(error ERROR: test-syscall must NOT be combined with KERNEL_SELFTEST=1 (AGENTS.md))
endif
endif
test-syscall:
	$(call require_capability,x86-qemu)
	$(MAKE) OS01_SYSTEST=1 test-qemu SUITE=systest

# ── CURL-2 dual-arch synchronous IPv4 DNS acceptance ──────────
# Standalone entrypoint: builds the testd image and runs the controlled
# DHCP/DNS fixture over an isolated QEMU socket NIC.  The two suite IDs
# are dialect entries in the catalog and are rejected by test-qemu SUITE=.
ifneq ($(filter test-curl-dns,$(MAKECMDGOALS)),)
ifeq ($(filter $(PROFILE),x86_64-clang aarch64-clang),)
$(error ERROR: test-curl-dns requires PROFILE=x86_64-clang or aarch64-clang (got '$(PROFILE)'))
endif
ifneq ($(filter 1,$(OS01_SYSTEST) $(KERNEL_SELFTEST) $(OS01_USERSPACE_TEST) $(OS01_NETTEST) $(DOOM_TEST) $(CAPACITY_TEST) $(FB_RESOLUTION_TEST) $(ITIMER_ACCEPTANCE) $(AARCH64_NET_BOOT_TEST) $(OS01_PCI_MSI_SELFTEST)),)
$(error ERROR: test-curl-dns must not be combined with conflicting test variant flags)
endif
ifneq ($(filter-out none,$(strip $(BOOT_FAILURE_TEST) $(BOOT_CONTRACT_TEST) $(BOOT_SERVICES_TEST))),)
$(error ERROR: test-curl-dns must not be combined with boot variant flags)
endif
ifneq ($(filter-out none,$(strip $(OS01_QEMU_CASE) $(DRIVER_MODEL_FAULT))),)
$(error ERROR: test-curl-dns must not be combined with OS01_QEMU_CASE/DRIVER_MODEL_FAULT)
endif
ifneq ($(filter-out config/inittab config/inittab.testd,$(strip $(INITTAB_FILE))),)
$(error ERROR: test-curl-dns must not be combined with a conflicting INITTAB_FILE)
endif
ifeq ($(PROFILE),aarch64-clang)
ifneq ($(AARCH64_PLATFORM),qemu-virt)
$(error ERROR: test-curl-dns requires AARCH64_PLATFORM=qemu-virt (got '$(AARCH64_PLATFORM)'))
endif
endif
endif

ifeq ($(PROFILE),x86_64-clang)
TEST_CURL_DNS_ARCH := x86_64
TEST_CURL_DNS_CAPABILITY := x86-qemu
TEST_CURL_DNS_QEMU := $(QEMU_BIN)
TEST_CURL_DNS_FIRMWARE := $(OVMF_FIRMWARE)
TEST_CURL_DNS_FIRMWARE_DEP := $(if $(filter x86-qemu,$(PROFILE_CAPABILITIES)),$(OVMF_FIRMWARE))
else ifeq ($(PROFILE),aarch64-clang)
TEST_CURL_DNS_ARCH := aarch64
TEST_CURL_DNS_CAPABILITY := uefi
TEST_CURL_DNS_QEMU := $(AARCH64_QEMU)
TEST_CURL_DNS_FIRMWARE := $(AARCH64_UEFI_FIRMWARE)
TEST_CURL_DNS_FIRMWARE_DEP := $(if $(filter uefi,$(PROFILE_CAPABILITIES)),$(AARCH64_UEFI_FIRMWARE))
endif

.PHONY: test-curl-dns
test-curl-dns: $(TEST_CURL_DNS_FIRMWARE_DEP)
	$(call require_capability,$(TEST_CURL_DNS_CAPABILITY))
	$(MAKE) --no-print-directory OS01_TESTD=1 IMAGE_SET=base image
	python3 qemutests/curl_dns_e2e.py \
	  --profile "$(PROFILE)" \
	  --arch "$(TEST_CURL_DNS_ARCH)" \
	  --qemu "$(TEST_CURL_DNS_QEMU)" \
	  --firmware "$(TEST_CURL_DNS_FIRMWARE)" \
	  --image "$(BUILD_DIR)/image/testd/disk.img" \
	  --build-dir "$(abspath $(BUILD_DIR))" \
	  --timeout 120

# ── OSREF-5 ① per-CPU event trace acceptance ──────────────────
# Standalone entrypoint: builds the testd image with KERNEL_EVENT_TRACE=1
# (and KERNEL_LOCKDEP=1) and runs the WM E2E with --event-trace, which
# captures /proc/trace on a two-CPU guest around real workloads (boot-time
# TLB shootdown, open/seek contract, futex pair, compositor presents; see
# qemutests/event_trace.py).  The variant switches are set here and win
# over inherited ones.  TRACE_CASE=disabled boots a kernel without tracing
# and expects no /proc/trace; TRACE_CASE=single boots the traced kernel on
# one CPU.  The regular WM suite (SUITE=wm) is unchanged.
ifneq ($(filter test-event-trace,$(MAKECMDGOALS)),)
ifeq ($(filter $(PROFILE),x86_64-clang aarch64-clang),)
$(error ERROR: test-event-trace requires PROFILE=x86_64-clang or aarch64-clang (got '$(PROFILE)'))
endif
ifneq ($(strip $(TRACE_CASE)),$(filter $(TRACE_CASE),disabled single))
$(error ERROR: TRACE_CASE must be 'disabled' or 'single' (got '$(TRACE_CASE)'))
endif
ifneq ($(filter 1,$(OS01_SYSTEST) $(KERNEL_SELFTEST) $(OS01_USERSPACE_TEST) $(OS01_NETTEST) $(DOOM_TEST) $(CAPACITY_TEST) $(FB_RESOLUTION_TEST) $(ITIMER_ACCEPTANCE) $(AARCH64_NET_BOOT_TEST) $(OS01_PCI_MSI_SELFTEST)),)
$(error ERROR: test-event-trace must not be combined with conflicting test variant flags)
endif
ifneq ($(filter-out none,$(strip $(BOOT_FAILURE_TEST) $(BOOT_CONTRACT_TEST) $(BOOT_SERVICES_TEST))),)
$(error ERROR: test-event-trace must not be combined with boot variant flags)
endif
ifneq ($(filter-out none,$(strip $(OS01_QEMU_CASE) $(DRIVER_MODEL_FAULT))),)
$(error ERROR: test-event-trace must not be combined with OS01_QEMU_CASE/DRIVER_MODEL_FAULT)
endif
ifneq ($(filter-out config/inittab config/inittab.testd,$(strip $(INITTAB_FILE))),)
$(error ERROR: test-event-trace must not be combined with a conflicting INITTAB_FILE)
endif
ifeq ($(PROFILE),aarch64-clang)
ifneq ($(AARCH64_PLATFORM),qemu-virt)
$(error ERROR: test-event-trace requires AARCH64_PLATFORM=qemu-virt (got '$(AARCH64_PLATFORM)'))
endif
endif
endif

ifeq ($(TRACE_CASE),disabled)
TEST_EVENT_TRACE_LOCKDEP := 1
TEST_EVENT_TRACE_TRACE := 0
else
TEST_EVENT_TRACE_LOCKDEP := 1
TEST_EVENT_TRACE_TRACE := 1
endif
# These origin checks must stay INSIDE the test-event-trace goal gate:
# recursive stamp sub-makes see exported OS01_TESTD/KERNEL_* as
# environment variables, and an ungated guard breaks every other goal's
# fresh-tree parse (caught by the make -n test-host dry-run contract).
ifneq ($(filter test-event-trace,$(MAKECMDGOALS)),)
ifneq ($(filter command line environment,$(origin OS01_TESTD)),)
ifneq ($(OS01_TESTD),1)
$(error ERROR: test-event-trace sets OS01_TESTD=1 itself; TRACE_CASE=$(if $(TRACE_CASE),$(TRACE_CASE),full))
endif
endif
ifneq ($(filter command line environment,$(origin KERNEL_LOCKDEP)),)
ifneq ($(KERNEL_LOCKDEP),$(TEST_EVENT_TRACE_LOCKDEP))
$(error ERROR: test-event-trace sets KERNEL_LOCKDEP=$(TEST_EVENT_TRACE_LOCKDEP) itself; TRACE_CASE=$(if $(TRACE_CASE),$(TRACE_CASE),full))
endif
endif
ifneq ($(filter command line environment,$(origin KERNEL_EVENT_TRACE)),)
ifneq ($(KERNEL_EVENT_TRACE),$(TEST_EVENT_TRACE_TRACE))
$(error ERROR: test-event-trace sets KERNEL_EVENT_TRACE=$(TEST_EVENT_TRACE_TRACE) itself; TRACE_CASE=$(if $(TRACE_CASE),$(TRACE_CASE),full))
endif
endif
endif
TEST_EVENT_TRACE_FLAVOR := OS01_TESTD=1 KERNEL_LOCKDEP=$(TEST_EVENT_TRACE_LOCKDEP) KERNEL_EVENT_TRACE=$(TEST_EVENT_TRACE_TRACE)
TEST_EVENT_TRACE_VARIANT := testd$(if $(filter 1,$(TEST_EVENT_TRACE_LOCKDEP)),-lockdep)$(if $(filter 1,$(TEST_EVENT_TRACE_TRACE)),-event-trace)
ifeq ($(TRACE_CASE),disabled)
TEST_EVENT_TRACE_MODE := --trace-smoke=disabled --cpus 1
else ifeq ($(TRACE_CASE),single)
TEST_EVENT_TRACE_MODE := --trace-smoke=single --cpus 1
else
TEST_EVENT_TRACE_MODE := --event-trace --cpus 2
endif
# testd images take the legacy rootfs manifest (IMAGE_SET only selects the
# directory); test-gui is what the WM suites use.
TEST_EVENT_TRACE_SET := test-gui
TEST_EVENT_TRACE_IMAGE_ROOT := $(BUILD_DIR)/image$(if $(filter $(TEST_EVENT_TRACE_SET),$(IMAGE_SET_DEFAULT)),,/sets/$(TEST_EVENT_TRACE_SET))

ifeq ($(PROFILE),x86_64-clang)
TEST_EVENT_TRACE_ARCH := x86_64
TEST_EVENT_TRACE_CAPABILITY := x86-qemu
TEST_EVENT_TRACE_QEMU := $(QEMU_BIN)
TEST_EVENT_TRACE_FIRMWARE := $(OVMF_FIRMWARE)
TEST_EVENT_TRACE_FIRMWARE_DEP := $(if $(filter x86-qemu,$(PROFILE_CAPABILITIES)),$(OVMF_FIRMWARE))
else ifeq ($(PROFILE),aarch64-clang)
TEST_EVENT_TRACE_ARCH := aarch64
TEST_EVENT_TRACE_CAPABILITY := uefi
TEST_EVENT_TRACE_QEMU := $(AARCH64_QEMU)
TEST_EVENT_TRACE_FIRMWARE := $(AARCH64_UEFI_FIRMWARE)
TEST_EVENT_TRACE_FIRMWARE_DEP := $(if $(filter uefi,$(PROFILE_CAPABILITIES)),$(AARCH64_UEFI_FIRMWARE))
endif

.PHONY: test-event-trace
test-event-trace: $(TEST_EVENT_TRACE_FIRMWARE_DEP)
	$(call require_capability,$(TEST_EVENT_TRACE_CAPABILITY))
	$(MAKE) --no-print-directory wm-viewer-headless
	$(MAKE) --no-print-directory $(TEST_EVENT_TRACE_FLAVOR) IMAGE_SET=$(TEST_EVENT_TRACE_SET) image
	python3 qemutests/wm_e2e_test.py \
	  --arch "$(TEST_EVENT_TRACE_ARCH)" \
	  --qemu "$(TEST_EVENT_TRACE_QEMU)" \
	  --firmware "$(TEST_EVENT_TRACE_FIRMWARE)" \
	  --image "$(TEST_EVENT_TRACE_IMAGE_ROOT)/$(TEST_EVENT_TRACE_VARIANT)/disk.img" \
	  --build-dir "$(abspath $(BUILD_DIR))" \
	  --timeout 240 \
	  $(TEST_EVENT_TRACE_MODE)

# ── CURL-5/CURL-6 dual-arch TLS/HTTPS acceptance ──────────────
# Standalone entrypoint: builds the regular base image (with /bin/curl,
# default CA bundle, and the CURL-5 mbedTLS probe artifact), then drives
# curl and the probe over the serial shell against the host TLS 1.2/HTTP
# fixture via QEMU user networking.
ifneq ($(filter test-curl-tls,$(MAKECMDGOALS)),)
ifeq ($(filter $(PROFILE),x86_64-clang aarch64-clang),)
$(error ERROR: test-curl-tls requires PROFILE=x86_64-clang or aarch64-clang (got '$(PROFILE)'))
endif
ifneq ($(filter 1,$(OS01_SYSTEST) $(KERNEL_SELFTEST) $(OS01_USERSPACE_TEST) $(OS01_NETTEST) $(DOOM_TEST) $(CAPACITY_TEST) $(FB_RESOLUTION_TEST) $(ITIMER_ACCEPTANCE) $(AARCH64_NET_BOOT_TEST) $(OS01_PCI_MSI_SELFTEST)),)
$(error ERROR: test-curl-tls must not be combined with conflicting test variant flags)
endif
ifneq ($(filter-out none,$(strip $(BOOT_FAILURE_TEST) $(BOOT_CONTRACT_TEST) $(BOOT_SERVICES_TEST))),)
$(error ERROR: test-curl-tls must not be combined with boot variant flags)
endif
ifneq ($(filter-out none,$(strip $(OS01_QEMU_CASE) $(DRIVER_MODEL_FAULT))),)
$(error ERROR: test-curl-tls must not be combined with OS01_QEMU_CASE/DRIVER_MODEL_FAULT)
endif
ifneq ($(filter-out config/inittab,$(strip $(INITTAB_FILE))),)
$(error ERROR: test-curl-tls must not be combined with a conflicting INITTAB_FILE)
endif
ifeq ($(PROFILE),aarch64-clang)
ifneq ($(AARCH64_PLATFORM),qemu-virt)
$(error ERROR: test-curl-tls requires AARCH64_PLATFORM=qemu-virt (got '$(AARCH64_PLATFORM)'))
endif
endif
endif

ifeq ($(PROFILE),x86_64-clang)
TEST_CURL_TLS_ARCH := x86_64
TEST_CURL_TLS_CAPABILITY := x86-qemu
TEST_CURL_TLS_QEMU := $(QEMU_BIN)
TEST_CURL_TLS_FIRMWARE := $(OVMF_FIRMWARE)
TEST_CURL_TLS_FIRMWARE_DEP := $(if $(filter x86-qemu,$(PROFILE_CAPABILITIES)),$(OVMF_FIRMWARE))
else ifeq ($(PROFILE),aarch64-clang)
TEST_CURL_TLS_ARCH := aarch64
TEST_CURL_TLS_CAPABILITY := uefi
TEST_CURL_TLS_QEMU := $(AARCH64_QEMU)
TEST_CURL_TLS_FIRMWARE := $(AARCH64_UEFI_FIRMWARE)
TEST_CURL_TLS_FIRMWARE_DEP := $(if $(filter uefi,$(PROFILE_CAPABILITIES)),$(AARCH64_UEFI_FIRMWARE))
endif

.PHONY: test-curl-tls
test-curl-tls: $(TEST_CURL_TLS_FIRMWARE_DEP)
	$(call require_capability,$(TEST_CURL_TLS_CAPABILITY))
	$(MAKE) --no-print-directory IMAGE_SET=base image
	python3 qemutests/curl_tls_e2e.py \
	  --profile "$(PROFILE)" \
	  --arch "$(TEST_CURL_TLS_ARCH)" \
	  --qemu "$(TEST_CURL_TLS_QEMU)" \
	  --firmware "$(TEST_CURL_TLS_FIRMWARE)" \
	  --image "$(BUILD_DIR)/image/disk.img" \
	  --build-dir "$(abspath $(BUILD_DIR))" \
	  --timeout 180

# ── Matrix Parallel Preparation & Isolated Execution (Task C5) ────────
.PHONY: _test-suite-prepare _test-suite-run

_test-suite-prepare:
	$(call require_capability,x86-qemu)
	@if [ -z "$(SUITE_ID)" ] || [ -z "$(PREPARED_MANIFEST)" ]; then \
	  echo "ERROR: _test-suite-prepare requires SUITE_ID=<id> and PREPARED_MANIFEST=<path>" >&2; exit 2; \
	fi
	@if [ "$(SUITE_ID)" = "doom" ]; then \
	  $(call _doom_suite_build,2); \
	else \
	  $(MAKE) $(TEST_QEMU_FLAVOR_$(SUITE_ID)) image || exit 1; \
	fi
	python3 qemutests/run_suite_matrix.py prepare \
	  --suite-id "$(SUITE_ID)" \
	  --manifest "$(PREPARED_MANIFEST)" \
	  --build-dir "$(abspath $(BUILD_DIR))" \
	  --profile "$(PROFILE)" \
	  --image "$(TEST_QEMU_IMG_$(SUITE_ID))" \
	  --firmware "$(OVMF_FIRMWARE)" \
	  --variant "$(if $(filter doom,$(SUITE_ID)),doom-test,$(if $(TEST_QEMU_FLAVOR_$(SUITE_ID)),$(SUITE_ID),none))"

# _test-suite-run has NO build prerequisites (no compiler, no image, no sysroot)
_test-suite-run:
	@if [ -z "$(PREPARED_MANIFEST)" ] || [ -z "$(RUN_CONFIG)" ]; then \
	  echo "ERROR: _test-suite-run requires PREPARED_MANIFEST=<path> and RUN_CONFIG=<id>" >&2; exit 2; \
	fi
	python3 qemutests/run_suite_matrix.py run \
	  --manifest "$(PREPARED_MANIFEST)" \
	  --config "$(RUN_CONFIG)" \
	  --build-dir "$(abspath $(BUILD_DIR))" \
	  --profile "$(PROFILE)"

# stops QEMU controlled once the boot summary and scheduled task markers are
# complete, so the historical external `timeout 75` wrapper is gone.
.PHONY: test-kernel-selftest
test-kernel-selftest: $(if $(filter x86-qemu,$(PROFILE_CAPABILITIES)),$(OVMF_FIRMWARE))
	$(call require_capability,x86-qemu)
	@if [ "$(OS01_SYSTEST)" = "1" ]; then \
	  echo "ERROR: test-kernel-selftest must not be combined with OS01_SYSTEST=1; run make OS01_SYSTEST=1 test-qemu SUITE=systest separately" >&2; \
	  exit 1; \
	fi
	$(MAKE) KERNEL_SELFTEST=1 image
	python3 qemutests/run_kernel_selftest.py \
	  --firmware "$(OVMF_FIRMWARE)" \
	  --image "$(TEST_SELFTEST_IMAGE)" \
	  --qemu "$(QEMU_BIN)" \
	  --cpu "$(KERNEL_SELFTEST_SMP)" \
	  --memory "$(MEMORY)" \
	  --timeout 75 \
	  --build-dir "$(abspath $(BUILD_DIR))" \
	  --profile "$(PROFILE)"


# ── PCI MSI / MSI-X dual-arch E2E (x86_64 LAPIC backend) ──────
.PHONY: test-x86-pci-msi
TEST_X86_PCI_MSI_DIR := $(IMAGE_SET_ROOT)/pci-msi
TEST_X86_PCI_MSI_IMG := $(TEST_X86_PCI_MSI_DIR)/disk.img
test-x86-pci-msi: $(if $(filter x86-qemu,$(PROFILE_CAPABILITIES)),$(OVMF_FIRMWARE) $(UEFI_EFI) $(HOST_MKDISK))
	$(call require_capability,x86-qemu)
	@rm -f "$(BUILD_DIR)/kernel/bus/pci/bus.o" "$(BUILD_DIR)/kernel/bus/pci/msi_selftest.o"
	$(MAKE) --no-print-directory OS01_PCI_MSI_SELFTEST=1 kernel
	@mkdir -p "$(TEST_X86_PCI_MSI_DIR)/tmp"
	@printf 'OS01-X86-PCI-MSI-SELFTEST\n' > "$(TEST_X86_PCI_MSI_DIR)/selftest.txt"
	@printf 'file\t/etc/inittab\t$(OS01_ROOT)/config/inittab\t0644\nfile\t/etc/pci-msi-selftest.txt\t$(TEST_X86_PCI_MSI_DIR)/selftest.txt\t0644\n' > "$(TEST_X86_PCI_MSI_DIR)/rootfs.manifest"
	@$(HOST_MKDISK) --output "$(TEST_X86_PCI_MSI_IMG)" --efi "$(UEFI_EFI)" \
	  --temp-dir "$(TEST_X86_PCI_MSI_DIR)/tmp" \
	  --rootfs-manifest "$(TEST_X86_PCI_MSI_DIR)/rootfs.manifest" \
	  --esp-kernel-src "$(KERNEL_ARTIFACT)"
	python3 qemutests/pci_msi_e2e.py --arch x86_64 \
	  --qemu "$(QEMU_BIN)" \
	  --firmware "$(OVMF_FIRMWARE)" \
	  --image "$(TEST_X86_PCI_MSI_IMG)" \
	  --smp 2 --memory 512 --timeout 90 \
	  --log-dir "$(BUILD_DIR)/logs/x86-pci-msi"


# ── ospkg v2 dual-arch recovery/startup E2E ───────────────────
# Prepares two writable v2 disk images (preinstalled SQLite3 + uninstalled)
# from the task-5 pipeline in a dedicated build-tree directory, then runs
# qemutests/ospkg_e2e.py --mode v2 against them.  Requires OS01_SYSTEST=1
# (test-only --local-repo + sentinel payload) and must not be combined with
# KERNEL_SELFTEST=1.
ifneq ($(filter test-ospkg-v2,$(MAKECMDGOALS)),)
ifneq ($(OS01_SYSTEST),1)
$(error ERROR: test-ospkg-v2 requires OS01_SYSTEST=1 on the top-level make invocation)
endif
ifeq ($(KERNEL_SELFTEST),1)
$(error ERROR: test-ospkg-v2 must NOT be combined with KERNEL_SELFTEST=1)
endif
ifneq ($(PROFILE),x86_64-clang)
ifneq ($(PROFILE),aarch64-clang)
$(error ERROR: test-ospkg-v2 requires PROFILE=x86_64-clang or PROFILE=aarch64-clang (got '$(PROFILE)'))
endif
endif
endif

OSPKG_V2_E2E_DIR := $(BUILD_DIR)/ospkg-v2-e2e
OSPKG_V2_E2E_STAMP := $(OSPKG_V2_E2E_DIR)/.prepared.stamp
OSPKG_V2_PREINSTALLED_IMAGE := $(OSPKG_V2_E2E_DIR)/preinstalled/disk.img
OSPKG_V2_UNINSTALLED_IMAGE := $(OSPKG_V2_E2E_DIR)/uninstalled/disk.img
OSPKG_V2_QEMU := $(if $(AARCH64_PLATFORM),$(AARCH64_QEMU),$(QEMU_BIN))
OSPKG_V2_PREP_DEPS := \
	$(OS01_ROOT)/scripts/prepare_ospkg_v2_e2e.py \
	$(OS01_ROOT)/scripts/mk_pkg_repo.py \
	$(wildcard $(OS01_ROOT)/tools/pkg/*.py) \
	$(PKG_V2_CONFIG_FILES) \
	$(wildcard $(OS01_ROOT)/config/ospkg/*) \
	$(OS01_ROOT)/config/packages.lock \
	$(OS01_ROOT)/config/inittab \
	$(OS01_ROOT)/config/rootfs.mk \
	$(OS01_ROOT)/config/passwd \
	$(OS01_ROOT)/config/profile \
	$(OS01_ROOT)/tools/tests/fixtures/ospkg-v2/sentinel.sh \
	$(OS01_ROOT)/user/gui_catalog_probe/sample.app \
	$(OS01_ROOT)/user/gui_catalog_probe/sample.argb \
	$(USER_ARTIFACTS) \
	$(OSPKG_BIN) \
	$(USER_INTERP_RUNTIME) \
	$(PKG_STAMP_DIR)/busybox.stamp \
	$(SYSROOT_STAMP) \
	$(PKG_STAMP_DIR)/sqlite3.stamp \
	$(IMAGE_UEFI_APP) \
	$(IMAGE_KERNEL_SRC) \
	$(HOST_MKDISK) \
	$(OSPKG_HOST_COMPRESS) \
	$(if $(AARCH64_PLATFORM),$(AARCH64_ESP_CONFIG))

$(OSPKG_V2_E2E_STAMP): $(OSPKG_V2_PREP_DEPS)
	@mkdir -p "$(OSPKG_V2_E2E_DIR)"
	$(HOST_PYTHON3) "$(OS01_ROOT)/scripts/prepare_ospkg_v2_e2e.py" \
	  --os01-root "$(OS01_ROOT)" \
	  --build-dir "$(BUILD_DIR)" \
	  --artifact-dir "$(USER_ARTIFACT_DIR)" \
	  --sysroot "$(SYSROOT)" \
	  --profile "$(PROFILE)" \
	  --arch "$(PKG_ARCH_DIR)" \
	  --platform "$(PKG_TARGET_PLATFORM)" \
	  --abi "$(PKG_TARGET_ABI)" \
	  --lock "$(PKG_LOCK)" \
	  --compressor "$(OSPKG_HOST_COMPRESS)" \
	  --mkdisk "$(HOST_MKDISK)" \
	  --uefi-efi "$(IMAGE_UEFI_APP)" \
	  --kernel-src "$(IMAGE_KERNEL_SRC)" \
	  $(if $(AARCH64_PLATFORM),--esp-config "$(AARCH64_ESP_CONFIG)") \
	  --inittab-template "$(OS01_ROOT)/config/inittab" \
	  --out-dir "$(OSPKG_V2_E2E_DIR)"
	@touch "$@"

.PHONY: test-ospkg-v2
test-ospkg-v2: $(if $(filter userland,$(PROFILE_CAPABILITIES)),$(OSPKG_V2_E2E_STAMP) $(UEFI_FIRMWARE))
	$(call require_capability,userland)
	$(HOST_PYTHON3) "$(OS01_ROOT)/qemutests/ospkg_e2e.py" --mode v2 \
	  --arch "$(PKG_ARCH_DIR)" \
	  --preinstalled-image "$(OSPKG_V2_PREINSTALLED_IMAGE)" \
	  --uninstalled-image "$(OSPKG_V2_UNINSTALLED_IMAGE)" \
	  --work-dir "$(OSPKG_V2_E2E_DIR)/runs" \
	  --qemu "$(OSPKG_V2_QEMU)" \
	  --firmware "$(UEFI_FIRMWARE)" \
	  --timeout 180

.PHONY: test-job-control-e2e
test-job-control-e2e: $(if $(filter x86-qemu,$(PROFILE_CAPABILITIES)),$(OVMF_FIRMWARE))
	$(call require_capability,x86-qemu)
	$(MAKE) --no-print-directory OS01_TESTD=1 image
	python3 qemutests/job_control_e2e.py \
	  --arch x86_64 \
	  --qemu "$(QEMU_BIN)" \
	  --firmware "$(OVMF_FIRMWARE)" \
	  --image "$(IMAGE_SET_ROOT)/$(if $(filter 1,$(KERNEL_LOCKDEP)),testd-lockdep,testd)/disk.img" \
	  --cpus 2 \
	  --build-dir "$(abspath $(BUILD_DIR))" \
	  --profile "$(PROFILE)" \
	  --timeout 120

.PHONY: test-qemu-disk-mkfs
test-qemu-disk-mkfs: $(if $(filter x86-qemu,$(PROFILE_CAPABILITIES)),$(OVMF_FIRMWARE))
	$(call require_capability,x86-qemu)
	$(MAKE) --no-print-directory IMAGE_SET=compat image
	python3 qemutests/disk_partition_mkfs_e2e.py \
	  --arch x86_64 \
	  --qemu "$(QEMU_BIN)" \
	  --ovmf "$(OVMF_FIRMWARE)" \
	  --image "$(BUILD_DIR)/image/sets/compat/disk.img" \
	  --build-dir "$(abspath $(BUILD_DIR))" \
	  --profile "$(PROFILE)" \
	  --timeout 120

.PHONY: test-qemu-os01-install
test-qemu-os01-install: $(if $(filter x86-qemu,$(PROFILE_CAPABILITIES)),$(OVMF_FIRMWARE))
	$(call require_capability,x86-qemu)
	$(MAKE) --no-print-directory IMAGE_SET=compat image
	python3 qemutests/os01_install_e2e.py \
	  --arch x86_64 \
	  --qemu "$(QEMU_BIN)" \
	  --ovmf "$(OVMF_FIRMWARE)" \
	  --image "$(BUILD_DIR)/image/sets/compat/disk.img" \
	  --build-dir "$(abspath $(BUILD_DIR))" \
	  --profile "$(PROFILE)" \
	  --timeout 120
