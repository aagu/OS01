# ── AArch64 tests & audits ──────────────────────────────────
# M3.1 audit gate (Task 13): the compiled aarch64 kernel must carry NO
# x86-only VMM symbols (vma_*/fork_* and the x86 user-VM families;
# vmm_*/arch_vmm_* are deliberately excluded — aarch64 has its own
# page_table/vmm_gate surface).  2026-11-19: uaccess_*, spawn_user_task,
# files_* and vfs_lookup* were REMOVED from the gate — the aarch64
# product userspace chain (81930db8: OS01_HAS_USERSPACE=1, /bin/init ->
# serial shell) ships those subsystems on aarch64 by design, and the
# gate failed on master for exactly that reason.  Source-scan twin:
# hosttests/cases/test_vmm_caller_audit.c; chain table:
# docs/memory/memory.md ("vmm 变更调用链审计（M3.1 验收）").
# llvm-nm host tool (the aarch64 profile defines no LLVM_NM — that
# belongs to the x86 toolchain discovery).
AARCH64_NM     ?= llvm-nm
# The aarch64 profile defines no x86 toolchain variables (no LLVM_NM /
# LLVM_OBJDUMP): the intr-dispatch wiring audit needs a disassembler for
# the aarch64 ELF, so it gets its own overridable host tool here.  No
# x86 toolchain include is pulled into the aarch64 path.
AARCH64_OBJDUMP ?= llvm-objdump
AARCH64_READELF ?= llvm-readelf
.PHONY: test-aarch64-audit
test-aarch64-audit: $(BUILD_DIR)/artifacts/kernel.elf
	$(call require_aarch64)
	$(call require_capability,uefi)
	@echo "  [audit] aarch64 kernel.elf: entry symbol contract"
	@if ! command -v $(AARCH64_READELF) >/dev/null 2>&1; then \
	    echo "AUDIT GATE FAIL: $(AARCH64_READELF) tool not found" >&2; exit 1; \
	fi
	@syms="$$($(AARCH64_READELF) -Ws $(BUILD_DIR)/artifacts/kernel.elf)" || { \
	    echo "AUDIT GATE FAIL: $(AARCH64_READELF) exited with failure on $(BUILD_DIR)/artifacts/kernel.elf" >&2; exit 1; \
	}; \
	if ! echo "$$syms" | grep -qE 'FUNC[[:space:]]+GLOBAL[[:space:]]+DEFAULT[[:space:]]+[0-9]+[[:space:]]+kernel_main[[:space:]]*$$'; then \
	    echo "AUDIT GATE FAIL: kernel_main must be defined as GLOBAL FUNC symbol" >&2; exit 1; \
	fi; \
	if echo "$$syms" | grep -qE '[[:space:]]+aarch64_main[[:space:]]*$$'; then \
	    echo "AUDIT GATE FAIL: obsolete symbol aarch64_main found in ELF" >&2; exit 1; \
	fi
	@echo "  [audit] aarch64 kernel.elf: no vma_*/fork_* or sched-split x86-subsystem T/t symbols"
	@bad="$$($(AARCH64_NM) $(BUILD_DIR)/artifacts/kernel.elf | awk '$$2 == "T" || $$2 == "t" { print $$3 }' | grep -E '^(vma_|fork_|x86_vma_destroy_node|x86_vmm_map_(2m|4k)|x86_aslr_|x86_elf_pie_|mm_(init_user_heap|set_brk|user_range_protected)|do_(mmap|munmap|mprotect)|vmm_free_user_map|do_fork)')"; \
	  if [ -n "$$bad" ]; then \
	    echo "AUDIT GATE FAIL: forbidden symbols in aarch64 kernel.elf:" $$bad >&2; exit 1; \
	  fi
	@echo "  [audit] OK (vma_*/fork_*/x86 user-VM + vmm_free_user_map/do_fork symbol-exclusion gate)"
	$(RUN_STATIC_AUDIT) intr-dispatch-audit -- \
	  python3 qemutests/intr_dispatch_audit.py \
	    --profile "$(PROFILE)" \
	    --elf "$(BUILD_DIR)/artifacts/kernel.elf" \
	    --llvm-nm "$(AARCH64_NM)" \
	    --llvm-objdump "$(AARCH64_OBJDUMP)" \
	    --repo-root "$(OS01_ROOT)"
	$(RUN_STATIC_AUDIT) stack-frame-audit -- \
	  python3 qemutests/stack_frame_audit.py \
	  --elf "$(BUILD_DIR)/artifacts/kernel.elf" \
	  --llvm-objdump "$(AARCH64_OBJDUMP)" \
	  --limit 512
# Manual negative control (Fix round 1): the same pipeline run against the
# x86 kernel.elf must hit symbols (proves the filter works):
#   make PROFILE=x86_64-clang kernel.bin
#   llvm-nm build/x86_64-clang/kernel/kernel.elf | awk '$2=="T"||$2=="t"{print $3}' \
#     | grep -E '^(vma_|uaccess_|fork_|x86_vma_destroy_node)'  # expect: fork_vma_copy, x86_vma_destroy_node, ...

# The default product run is SINGLE-CORE: the aarch64 user-mm runtime
# gate is single-core v1, and a multi-core boot comes up kernel-only
# by design (init spawn refused with -EOPNOTSUPP, boot-5 falls back).

#
# no-ack mode only consumes an already injected image; switching the
# compiled value needs the profile-clean sequence:
#   make PROFILE=aarch64-clang clean
# no-ack now reuses the single KERNEL_SELFTEST=1 image via fw_cfg
# (opt/os01/test -> KTEST_FAILPOINT("aarch64.smp.no_ack")).
# gic-spi (spec §7.4, Task 2.3b) reuses the SMP suite's firmware/image/DTB
# mechanism and asserts the PL011 "handled count=1" marker.
.PHONY: test-aarch64
# The contract harness expects invalid no-ack injection to fail even under
# `make -n`. Keep this as a parse-time check.
ifneq ($(filter test-aarch64,$(MAKECMDGOALS)),)
ifeq ($(MODE),no-ack)
# (no-ack no longer requires a dedicated compile-time image)
endif
endif
# MODE=sched (spec §10.2, P5 Task 1): parse-time conflict rejection. The
# sched acceptance mode builds its own KERNEL_SELFTEST sched variants
# through the controlled sub-make boundary, so it cannot share an
# invocation with any other compile-affecting test variant. This applies
# even when the outer invocation has no AARCH64_SCHED_TEST selector yet;
# a nonempty selector additionally gets the same rejection inside the
# aarch64 profile (which direct variant sub-makes also parse).
# MODE=sched-ap (P1 spec §7): the AP cooperative-scheduler acceptance
# mode owns its sched-ap variant trees through the controlled sub-make
# boundary and refuses every other compile-affecting selector — the
# outer make rejects, never just the profile's sub-make parse.
# sched-tick/sched-wake/sched-ap share one parse-time conflict gate: the
# mode owns its compile selector(s) and rejects every other
# compile-affecting override (sched has extra NO_ACK=0 leniency and keeps
# its own gate below).  tick owns AARCH64_SCHED_TICK_TEST and rejects
# both sched selectors; wake owns AARCH64_AP_SCHED_TEST=wake; ap owns
# AARCH64_AP_SCHED_TEST — so each rejects the others' selectors.
# (empty / space defined above for _aarch64_mode_gate and reused here)
define _aarch64_mode_gate
$(if $(filter test-aarch64,$(MAKECMDGOALS)),
$(if $(filter $(MODE),$(1)),
$(if $(filter 1,$(KERNEL_TEST_FORCE_NO_RNDRRS) $(KERNEL_CANARY_SELFTEST) $(OS01_SYSTEST)),$(error MODE=$(1) cannot be combined with weak-selftest/canary/OS01_SYSTEST),)
$(if $(strip $(foreach v,$(2),$($(v))) $(KERNEL_SELFTEST)),$(error MODE=$(1) cannot be combined with $(subst $(space),/,$(2))/KERNEL_SELFTEST overrides — it sets its own),)
,),)
endef
$(eval $(call _aarch64_mode_gate,sched-tick,AARCH64_SCHED_TEST AARCH64_AP_SCHED_TEST AARCH64_USER_RUNTIME_TEST))
$(eval $(call _aarch64_mode_gate,user-runtime,AARCH64_EL0_TEST AARCH64_SCHED_TEST AARCH64_AP_SCHED_TEST AARCH64_SCHED_TICK_TEST))
$(eval $(call _aarch64_mode_gate,sched-wake,AARCH64_SCHED_TEST))
$(eval $(call _aarch64_mode_gate,sched-ap,AARCH64_SCHED_TEST))
$(eval $(call _aarch64_mode_gate,lma-layout,AARCH64_SCHED_TEST AARCH64_AP_SCHED_TEST AARCH64_SCHED_TICK_TEST))
$(eval $(call _aarch64_mode_gate,serror,AARCH64_SCHED_TEST AARCH64_AP_SCHED_TEST AARCH64_SCHED_TICK_TEST AARCH64_USER_RUNTIME_TEST AARCH64_EL0_TEST))
ifneq ($(filter test-aarch64,$(MAKECMDGOALS)),)
ifeq ($(MODE),sched)
ifneq ($(filter 1,$(KERNEL_TEST_FORCE_NO_RNDRRS) $(KERNEL_CANARY_SELFTEST) $(OS01_SYSTEST)),)
$(error MODE=sched cannot be combined with weak-selftest/canary/OS01_SYSTEST)
endif
endif
endif
# SCHED_CASE selector (MODE=sched prep/run only): the positive strict
# evidence matrix, one fault variant, or all of them. Default all. The
# resolution must also fire inside the per-case helper sub-makes the
# MODE=sched dispatch invokes (their MAKECMDGOALS are the helper
# targets, not test-aarch64), so the guard covers both spellings.
# AP_SCHED_CASE selector (MODE=sched-ap prep/run only): the AP
# production case set (`positive`, P1 Task 4) or the fatal-owner fault
# boot. Default positive. The resolution must also fire inside the
# helper sub-makes, so the guard covers the helper target spellings.
# $(1)=goal-substr $(2)=valid-var $(3)=case-var $(4)=default $(5)=valid-list
define _aarch64_case_gate
ifneq ($$(filter test-aarch64,$$(MAKECMDGOALS))$$(findstring _test-aarch64-prep-$(1),$$(MAKECMDGOALS))$$(findstring _test-aarch64-run-$(1),$$(MAKECMDGOALS)),)
$(2) := $(5)
ifeq ($$($(3)),)
$(3) := $(4)
endif
ifeq ($$(filter $$($(3)),$$($(2))),)
$$(error invalid $(3)='$$($(3))'; valid: $$($(2)))
endif
endif
endef
$(eval $(call _aarch64_case_gate,sched-ap,AP_SCHED_CASES_VALID,AP_SCHED_CASE,positive,positive fatal-owner))
$(eval $(call _aarch64_case_gate,sched,SCHED_CASES_VALID,SCHED_CASE,all,positive sp-top sp-low pc-low pc-data all))
# MODE=sched-wake: the P2 cross-CPU wakeup acceptance — the wake
# variant owns kernel/image sched-wake trees via the controlled
# sub-make (AARCH64_AP_SCHED_TEST=wake); no per-case selector (the
# phase carries the whole envelope).
# MODE=sched-tick (2026-11-06, Task 4): the per-CPU tick acceptance —
# the tick variant owns kernel/image sched-tick trees via the controlled
# sub-make (AARCH64_SCHED_TICK_TEST=1); the runner drives the frozen
# 1/2/4/8 x 2 matrix.
.PHONY: _test-aarch64-prep-sched-wake _test-aarch64-run-sched-wake
_test-aarch64-run-sched-wake:
	python3 qemutests/aarch64_ap_scheduler.py \
	  --phase wake --case positive \
	  --image "$(call aarch64_variant_disk,sched-wake)" \
	  --firmware "$(AARCH64_UEFI_FIRMWARE)" \
	  --elf "$(call aarch64_variant_kernel,sched-wake)" \
	  $(call _aarch64_run_tail_nm,$(OS01_ROOT)/test-results/aarch64-sched-wake/$$(date -u +%Y%m%dT%H%M%S)-$$$$)
.PHONY: _test-aarch64-prep-sched-tick _test-aarch64-run-sched-tick
_test-aarch64-run-sched-tick:
	python3 qemutests/aarch64_sched_tick.py \
	  --image "$(call aarch64_variant_disk,sched-tick)" \
	  --firmware "$(AARCH64_UEFI_FIRMWARE)" \
	  --elf "$(call aarch64_variant_kernel,sched-tick)" \
	  $(call _aarch64_run_tail_nm,$(OS01_ROOT)/test-results/aarch64-sched-tick/$$(date -u +%Y%m%dT%H%M%S)-$$$$)

$(eval $(call _aarch64_case_gate,user-runtime,USER_RUNTIME_CASES_VALID,USER_RUNTIME_CASE,irq,irq asid smp migration product fp map-shared itimer dynamic-smp-product))
# Cases that boot the PRODUCT kernel/image (no KERNEL_SELFTEST): the
# dynamic-smp-product case is the P4 product-path high-core acceptance.
USER_RUNTIME_PRODUCT_CASES := product fp map-shared itimer dynamic-smp-product
.PHONY: _test-aarch64-prep-user-runtime _test-aarch64-run-user-runtime
_test-aarch64-prep-user-runtime:
ifeq ($(USER_RUNTIME_CASE),$(filter $(USER_RUNTIME_CASE),$(USER_RUNTIME_PRODUCT_CASES)))
	$(MAKE) image
else
	$(MAKE) KERNEL_SELFTEST=1 AARCH64_USER_RUNTIME_TEST=$(USER_RUNTIME_CASE) image
endif
_test-aarch64-run-user-runtime:
	python3 qemutests/aarch64_user_runtime.py \
	  --case "$(USER_RUNTIME_CASE)" \
	  --gic-version $(AARCH64_GIC_VERSION) \
	  $(if $(filter dynamic-smp-product,$(USER_RUNTIME_CASE)),--smp-matrix $(AARCH64_SMP_MATRIX)) \
	  $(if $(filter 1,$(ITIMER_ACCEPTANCE_TRACE)),--itimer-trace) \
	  --image "$(if $(filter $(USER_RUNTIME_PRODUCT_CASES),$(USER_RUNTIME_CASE)),$(DISK_IMG),$(call aarch64_variant_disk,user-runtime-$(USER_RUNTIME_CASE)))" \
	  --firmware "$(AARCH64_UEFI_FIRMWARE)" \
	  --elf "$(if $(filter $(USER_RUNTIME_PRODUCT_CASES),$(USER_RUNTIME_CASE)),$(BUILD_DIR)/artifacts/kernel.elf,$(call aarch64_variant_kernel,user-runtime-$(USER_RUNTIME_CASE)))" \
	  $(call _aarch64_run_tail_nm,$(OS01_ROOT)/test-results/aarch64-user-runtime-$(USER_RUNTIME_CASE)/$$(date -u +%Y%m%dT%H%M%S)-$$$$)

# Per-MODE lookups. The "extra" DTB flag is a Make variable (NOT a shell
# variable) so it survives across recipe lines — a shell variable set
# in one `@`-prefixed recipe line is empty in the next (each `@` line is
# a fresh /bin/sh invocation, verified).
TEST_AARCH64_EXTRA_smp        := $(if $(filter 0,$(AARCH64_UEFI_SMP_DIAGNOSTIC_DTB)),,--diagnostic-dtb=auto)
TEST_AARCH64_EXTRA_no-ack     := $(if $(filter 0,$(AARCH64_UEFI_SMP_DIAGNOSTIC_DTB)),,--diagnostic-dtb=auto)
TEST_AARCH64_EXTRA_gic-spi    := --diagnostic-dtb=auto
# sync-fault has no DTB-mode knob — it runs the EL1h sync fault probe on
# the existing UEFI/DTB mechanism but with an isolated image/firmware tree.

# Shared aarch64 runner argument tails (the plumbing every python runner
# takes, expanded at recipe time via $(call) — arguments keep the same
# single-expansion semantics as direct recipe text, so $$-containing
# log-dir timestamps pass through unchanged).
#   _aarch64_run_tail    $(1)=image  $(2)=log-dir — the standard order
#   (firmware, image, qemu, build-dir/profile, log-dir) shared by the
#   smp/no-ack/gic-spi/sync-fault/m3-probe runners.
#   _aarch64_run_tail_nm $(1)=log-dir — for runners whose image/ELF paths
#   are passed earlier on the command line (user-runtime, sched,
#   sched-ap): qemu, llvm-nm, build-dir/profile, log-dir.
# test-aarch64-boot-logo keeps its explicit form (no --log-dir by design)
# and the m1/boot-contract generators their eval-escaped forms.
define _aarch64_run_tail
--firmware "$(AARCH64_UEFI_FIRMWARE)" \
--image "$(1)" \
--qemu "$(AARCH64_QEMU)" \
--build-dir "$(BUILD_DIR)" --profile "$(PROFILE)" \
--log-dir "$(2)"
endef
define _aarch64_run_tail_nm
--qemu "$(AARCH64_QEMU)" \
--llvm-nm "$(AARCH64_NM)" \
--build-dir "$(BUILD_DIR)" --profile "$(PROFILE)" \
--log-dir "$(1)"
endef

# prep helpers (one per MODE) put the $(MAKE) sub-invocation on its own
# recipe line so `make -n` honors the dry-run contract.  The uniform
# selftest-variant preps (one sub-make, optional compile selector) are
# generated; no-ack/ordinary/boot-contract/sched-ap keep explicit rules.
define _aarch64_prep
.PHONY: _test-aarch64-prep-$(1)
_test-aarch64-prep-$(1):
	$$(MAKE) KERNEL_SELFTEST=$(2) $(3) image
endef
$(eval $(call _aarch64_prep,smp,1,))
$(eval $(call _aarch64_prep,gic-spi,1,))
$(eval $(call _aarch64_prep,sync-fault,1,))
$(eval $(call _aarch64_prep,serror-el1t,1,))
$(eval $(call _aarch64_prep,serror-el1h,1,))
$(eval $(call _aarch64_prep,serror-el0t,1,))
$(eval $(call _aarch64_prep,exception-trace-read,1,))
$(eval $(call _aarch64_prep,exception-trace-bad-fp,1,))
$(eval $(call _aarch64_prep,exception-trace-task,1,))
EXCEPTION_TRACE_CASE ?= all
EXCEPTION_TRACE_CASES_VALID := all read bad-fp task
ifeq ($(filter $(EXCEPTION_TRACE_CASE),$(EXCEPTION_TRACE_CASES_VALID)),)
$(error invalid EXCEPTION_TRACE_CASE='$(EXCEPTION_TRACE_CASE)'; valid: $(EXCEPTION_TRACE_CASES_VALID))
endif
# The aggregation targets below run their variant builds sequentially
# through recursive make: a top-level `make -j` must parallelize each
# individual image build, not multiple variant images that share the
# profile build root (sysroot/UEFI receipts).
.PHONY: _test-aarch64-prep-exception-trace
_test-aarch64-prep-exception-trace:
	@for c in $(if $(filter all,$(EXCEPTION_TRACE_CASE)),read bad-fp task,$(EXCEPTION_TRACE_CASE)); do \
	  $(MAKE) --no-print-directory _test-aarch64-prep-exception-trace-$$c || exit $$?; \
	done
.PHONY: _test-aarch64-prep-serror
_test-aarch64-prep-serror:
	$(MAKE) --no-print-directory _test-aarch64-prep-serror-el1t
	$(MAKE) --no-print-directory _test-aarch64-prep-serror-el1h
	$(MAKE) --no-print-directory _test-aarch64-prep-serror-el0t
$(eval $(call _aarch64_prep,sched-wake,1,AARCH64_AP_SCHED_TEST=wake))
$(eval $(call _aarch64_prep,sched-tick,1,AARCH64_SCHED_TICK_TEST=1))
$(eval $(call _aarch64_prep,m3-probe,,))

_test-aarch64-prep-no-ack:
	$(MAKE) KERNEL_SELFTEST=1 image
# Run helpers (one per MODE) keep the python harness on its own recipe
# line, after the pre-build. The python call therefore is NOT executed
# under `-n` (per the dry-run contract).
.PHONY: _test-aarch64-run-smp _test-aarch64-run-no-ack _test-aarch64-run-gic-spi _test-aarch64-run-sync-fault
_test-aarch64-run-smp:
	python3 qemutests/aarch64_uefi_smp.py \
	  --cpus $(AARCH64_SMP_MATRIX) --repeat $(AARCH64_SMP_REPEAT) \
	  --gic-version $(AARCH64_GIC_VERSION) \
	  --timeout 90 --expect-selftest --expect-gic --expect-clk \
	  --expect-slab-selftest --expect-m3-selftest --expect-m3mc-selftest \
	  --expect-scheduler-selftest \
	  $(TEST_AARCH64_EXTRA_smp) \
	  $(call _aarch64_run_tail,$(call aarch64_variant_disk,selftest),$(OS01_ROOT)/test-results/aarch64-uefi-smp/$$(date -u +%Y%m%dT%H%M%S)-normal-$$$$)
# MODE=lma-layout (LMA Task 5): the paired-boot acceptance. The runner
# manages its OWN private build root (default → relocated → default via
# AARCH64_BUILD_ROOT, fixed KERNEL_SELFTEST=1) and every QEMU boot; the
# outer make builds nothing and must not carry compile-affecting
# overrides (the shared mode gate below rejects them).
.PHONY: _test-aarch64-prep-lma-layout
_test-aarch64-prep-lma-layout:
	@true
.PHONY: _test-aarch64-run-lma-layout
_test-aarch64-run-lma-layout:
	python3 qemutests/aarch64_lma_layout.py \
	  --qemu "$(AARCH64_QEMU)" \
	  --timeout 120
_test-aarch64-run-no-ack:
	python3 qemutests/aarch64_uefi_smp.py \
	  --cpus 2 --repeat 1 --timeout 90 --expect-no-ack 1 \
	  --fw-cfg-test ktest.fault=aarch64.smp.no_ack \
	  $(TEST_AARCH64_EXTRA_no-ack) \
	  $(call _aarch64_run_tail,$(call aarch64_variant_disk,selftest),$(OS01_ROOT)/test-results/aarch64-uefi-smp/$$(date -u +%Y%m%dT%H%M%S)-no-ack-$$$$)
_test-aarch64-run-gic-spi:
	python3 qemutests/aarch64_gic_spi.py \
	  --gic-version $(AARCH64_GIC_VERSION) \
	  --diagnostic-dtb=auto \
	  --expect-scheduler-selftest \
	  $(call _aarch64_run_tail,$(call aarch64_variant_disk,selftest),$(OS01_ROOT)/test-results/aarch64-gic-spi/$$(date -u +%Y%m%dT%H%M%S)-$$$$)
# AAGU-EL1-sync Task 3: drives the dedicated sync-fault QEMU image
# (KERNEL_VARIANT=sync-fault) in 1-CPU mode and asserts the EL1h sync fatal
# diagnostic via qemutests/aarch64_sync_fault.py. The harness parser is the
# only success criterion: timeouts do NOT count, and the run target only
# consumes the dedicated sync-fault paths (never the selftest image).
_test-aarch64-run-sync-fault:
	python3 qemutests/aarch64_sync_fault.py \
	  --timeout 60 \
	  --elf "$(call aarch64_variant_kernel,selftest)" \
	  --nm "$(LLVM_NM)" \
	  $(call _aarch64_run_tail,$(call aarch64_variant_disk,selftest),$(OS01_ROOT)/test-results/aarch64-sync-fault/$$(date -u +%Y%m%dT%H%M%S)-$$$$)

.PHONY: _test-aarch64-run-serror
_test-aarch64-run-serror:
	python3 qemutests/aarch64_serror.py \
	  --timeout 60 \
	  --el1t-image "$(BUILD_DIR)/image/selftest/disk.img" \
	  --el1t-elf "$(BUILD_DIR)/kernel/selftest/kernel.elf" \
	  --el1h-image "$(BUILD_DIR)/image/selftest/disk.img" \
	  --el1h-elf "$(BUILD_DIR)/kernel/selftest/kernel.elf" \
	  --el0t-image "$(BUILD_DIR)/image/selftest/disk.img" \
	  --el0t-elf "$(BUILD_DIR)/kernel/selftest/kernel.elf" \
	  --firmware "$(AARCH64_UEFI_FIRMWARE)" --qemu "$(AARCH64_QEMU)" \
	  --build-dir "$(BUILD_DIR)" --profile "$(PROFILE)" \
	  --log-dir "$(OS01_ROOT)/test-results/aarch64-serror/$$(date -u +%Y%m%dT%H%M%S)-$$$$"

.PHONY: _test-aarch64-run-exception-trace
_test-aarch64-run-exception-trace:
	@for c in $(if $(filter all,$(EXCEPTION_TRACE_CASE)),read bad-fp task,$(EXCEPTION_TRACE_CASE)); do \
	  python3 qemutests/exception_trace.py --profile "$(PROFILE)" --case "$$c" \
	    --timeout 60 \
	    --firmware "$(AARCH64_UEFI_FIRMWARE)" \
	    --image "$(IMAGE_SET_ROOT)/selftest/disk.img" \
	    --elf "$(BUILD_DIR)/kernel/selftest/kernel.elf" \
	    --nm "$(LLVM_NM)" \
	    --qemu "$(AARCH64_QEMU)" \
	    --build-dir "$(BUILD_DIR)" \
	    --log-dir "$(OS01_ROOT)/test-results/aarch64-exception-trace/$$c-$$(date -u +%Y%m%dT%H%M%S)-$$$$" || exit $$?; \
	done

# MODE=sched (spec §10.2, P5 Tasks 1-3): the strict scheduler acceptance
# runner. Prep builds the exact KERNEL_SELFTEST=1 AARCH64_SCHED_TEST=<v>
# variants through SEQUENTIAL controlled recursive makes (each on its own
# recipe line, mirroring prep-smp's dry-run contract); `all` prepares the
# positive plus the four fault images. The run helper then consumes ONLY
# the explicit per-variant paths from mk/targets/aarch64.mk — the python
# runner never rebuilds and never guesses a variant. Every sched boot
# uses the per-CPU diagnostic DTB (the prebuilt edk2 firmware does not
# expose FDT through the EFI configuration table on current QEMU; see
# docs/testing/suites.md "MODE=sched").
AARCH64_SCHED_CASES := positive sp-top sp-low pc-low pc-data
define _aarch64_sched_prep
.PHONY: _test-aarch64-prep-sched-$(1)
_test-aarch64-prep-sched-$(1):
	$$(MAKE) KERNEL_SELFTEST=1 AARCH64_SCHED_TEST=$(1) image
endef
$(foreach c,$(AARCH64_SCHED_CASES),$(eval $(call _aarch64_sched_prep,$(c))))
.PHONY: _test-aarch64-prep-sched _test-aarch64-prep-sched-all
_test-aarch64-prep-sched: _test-aarch64-prep-sched-$(SCHED_CASE)
# The `all` runner also audits the ordinary normal + ordinary selftest
# ELFs (`label=ordinary-*`), so `SCHED_CASE=all` must build them too —
# a clean tree otherwise fails the audit with "ELF not found".
_test-aarch64-prep-sched-all:
	$(MAKE) --no-print-directory _test-aarch64-prep-sched-positive
	$(MAKE) --no-print-directory _test-aarch64-prep-sched-sp-top
	$(MAKE) --no-print-directory _test-aarch64-prep-sched-sp-low
	$(MAKE) --no-print-directory _test-aarch64-prep-sched-pc-low
	$(MAKE) --no-print-directory _test-aarch64-prep-sched-pc-data
	$(MAKE) --no-print-directory _test-aarch64-prep-sched-ordinary
.PHONY: _test-aarch64-prep-sched-ordinary
_test-aarch64-prep-sched-ordinary:
	$(MAKE) AARCH64_SCHED_TEST= KERNEL_SELFTEST= image
	$(MAKE) AARCH64_SCHED_TEST= KERNEL_SELFTEST=1 image

# Per-variant runner args: the runner's --variant schema is fixed —
# variant name + image + firmware + ELF; the positive case uses the
# plain sched variant, every fault case its sched-fault-<case> variant.
# `SCHED_CASE=all` passes --case all + every variant map.
define _aarch64_sched_variant_args
--variant $(1) --image "$(call aarch64_variant_disk,$(2))" \
  --firmware "$(AARCH64_UEFI_FIRMWARE)" \
  --elf "$(call aarch64_variant_kernel,$(2))"
endef
AARCH64_SCHED_VARIANT = $(if $(filter $(1),positive),sched,sched-fault-$(1))
.PHONY: _test-aarch64-run-sched
_test-aarch64-run-sched:
	python3 qemutests/aarch64_scheduler.py \
	  $(if $(filter all,$(SCHED_CASE)),--case all $(foreach c,$(AARCH64_SCHED_CASES),$(call _aarch64_sched_variant_args,$(c),$(call AARCH64_SCHED_VARIANT,$(c)))),--case $(SCHED_CASE) $(call _aarch64_sched_variant_args,$(SCHED_CASE),$(call AARCH64_SCHED_VARIANT,$(SCHED_CASE)))) \
	  $(call _aarch64_run_tail_nm,$(OS01_ROOT)/test-results/aarch64-sched/$$(date -u +%Y%m%dT%H%M%S)-$$$$)

# P1 MODE=sched-ap: the AP cooperative-scheduler acceptance variants.
# prep drives the controlled sub-make with KERNEL_SELFTEST=1 and
# AARCH64_AP_SCHED_TEST=$(AP_SCHED_CASE); run invokes the dedicated
# runner with the explicit per-case artifact paths.
.PHONY: _test-aarch64-prep-sched-ap _test-aarch64-run-sched-ap
# AP_SCHED_CASE (positive|fatal-owner) maps onto the compile selector
# AARCH64_AP_SCHED_TEST (ap|fatal-owner): the positive case set is the
# `ap` variant; the fatal-owner case owns its own fault variant.
AP_SCHED_SELECTOR_positive = ap
AP_SCHED_SELECTOR_fatal-owner = fatal-owner
_test-aarch64-prep-sched-ap:
	$(MAKE) KERNEL_SELFTEST=1 AARCH64_AP_SCHED_TEST=$(AP_SCHED_SELECTOR_$(AP_SCHED_CASE)) image
_test-aarch64-run-sched-ap:
	python3 qemutests/aarch64_ap_scheduler.py \
	  --phase ap --case $(AP_SCHED_CASE) \
	  --image "$(call aarch64_variant_disk,$(if $(filter fatal-owner,$(AP_SCHED_CASE)),sched-ap-fatal-owner,sched-ap))" \
	  --firmware "$(AARCH64_UEFI_FIRMWARE)" \
	  --elf "$(call aarch64_variant_kernel,$(if $(filter fatal-owner,$(AP_SCHED_CASE)),sched-ap-fatal-owner,sched-ap))" \
	  $(if $(filter fatal-owner,$(AP_SCHED_CASE)),--normal-elf "$(call aarch64_variant_kernel,sched-ap)") \
	  $(call _aarch64_run_tail_nm,$(OS01_ROOT)/test-results/aarch64-sched-ap/$$(date -u +%Y%m%dT%H%M%S)-$$$$)

# M3.5 Task 25: production shootdown probe (spec §7.3). Builds the
# PRODUCTION image (no KERNEL_SELFTEST=1) and runs it at -smp 2; the
# harness greps for the exact `SHOOTDOWN-PROBE: START` → `OK`
# sequence and fails on any FAIL / SKIP line or timeout. -smp 1 is
# intentionally NOT covered here: main.c gates the probe call on
# dtb_cpu_count() >= 2 so single-CPU boots skip it (the 0-AP FAIL
# contract is pinned by the hosttest instead).
.PHONY: _test-aarch64-prep-m3-probe _test-aarch64-run-m3-probe
_test-aarch64-run-m3-probe:
	python3 qemutests/aarch64_m3_probe.py \
	  --diagnostic-dtb=auto \
	  --timeout 90 \
	  $(call _aarch64_run_tail,$(DISK_IMG),$(OS01_ROOT)/test-results/aarch64-m3-probe/$$(date -u +%Y%m%dT%H%M%S)-$$$$)

.PHONY: _test-aarch64-prep-boot-contract _test-aarch64-run-boot-contract
_test-aarch64-prep-boot-contract:
	@true

.PHONY: _test-aarch64-prep-systest _test-aarch64-run-systest
_test-aarch64-prep-systest:
	$(MAKE) --no-print-directory OS01_SYSTEST=1 image

# The systest leg runs the WHOLE 149-case suite inside ONE timeout per
# CPU count, so the budget has to cover the whole suite, not one case.
# It comes from the harness default (300 s — see DEFAULT_TIMEOUT_S in
# qemutests/aarch64_systest.py) unless SYSTEST_TIMEOUT is set with a
# command-line / environment origin; the x86 default in test-qemu.mk
# (`SYSTEST_TIMEOUT ?= 120`) is a file-scope assignment and therefore
# does NOT shrink this leg.  CI passes SYSTEST_TIMEOUT=300 explicitly
# and tools/tests/check_ci_schedule.py pins that value.
_test-aarch64-run-systest:
	python3 qemutests/aarch64_systest.py \
	  --gic-version $(AARCH64_GIC_VERSION) \
	  --image "$(call aarch64_variant_disk,systest)" \
	  --firmware "$(AARCH64_UEFI_FIRMWARE)" \
	  --qemu "$(AARCH64_QEMU)" \
	  --build-dir "$(BUILD_DIR)" \
	  --profile "$(PROFILE)" \
	  $(if $(filter-out file undefined,$(origin SYSTEST_TIMEOUT)),--timeout "$(SYSTEST_TIMEOUT)") \
	  $(if $(strip $(QEMU_SMP_MATRIX)),--cpus $(QEMU_SMP_MATRIX),$(if $(filter-out file undefined,$(origin SMP)),--cpus "$(run-aarch64-uefi_SMP)"))

.PHONY: _test-aarch64-prep-el0-selftest _test-aarch64-run-el0-selftest
_test-aarch64-prep-el0-selftest:
	$(MAKE) --no-print-directory KERNEL_SELFTEST=1 AARCH64_EL0_TEST=1 image

_test-aarch64-run-el0-selftest:
	python3 qemutests/aarch64_el0_selftest.py \
	  --image "$(call aarch64_variant_disk,m4-1)" \
	  --firmware "$(AARCH64_UEFI_FIRMWARE)" \
	  --qemu "$(AARCH64_QEMU)" \
	  --timeout 75
# The aarch64 boot-contract RUN target is generated by boot_matrix_suite
# (see the boot-contract-aarch64 eval after the generator definition — an
# eval placed before the define would expand $(call ...) to nothing).

# test-aarch64: the umbrella. Dispatches to the per-MODE prep + run helpers.
test-aarch64: MODE ?= smp
test-aarch64: MODE := $(MODE)
# No image prerequisites: smp/gic-spi build the selftest variant in their
# prep helper, while no-ack must only consume an already injected image.
# sync-fault is added to the gate in line with the dedicated _test-aarch64-
# prep-sync-fault / _test-aarch64-run-sync-fault pair (Task 3 wires the
# run target and harness parser; this umbrella already accepts the mode).
.PHONY: _test-aarch64-prep-core _test-aarch64-run-core
_test-aarch64-prep-core:
	$(MAKE) --no-print-directory _test-aarch64-prep-gic-spi
	$(MAKE) --no-print-directory _test-aarch64-prep-sync-fault
	$(MAKE) --no-print-directory _test-aarch64-prep-no-ack
	$(MAKE) --no-print-directory _test-aarch64-prep-m3-probe
	$(MAKE) --no-print-directory _test-aarch64-prep-m1-matrix
_test-aarch64-run-core: _test-aarch64-run-gic-spi _test-aarch64-run-sync-fault _test-aarch64-run-no-ack _test-aarch64-run-m3-probe _test-aarch64-run-m1-matrix
	@true

.PHONY: _test-aarch64-prep-sched-aux _test-aarch64-run-sched-aux
_test-aarch64-prep-sched-aux: _test-aarch64-prep-sched-wake
	@true
_test-aarch64-run-sched-aux:
	$(MAKE) --no-print-directory _test-aarch64-prep-sched-ap
	$(MAKE) --no-print-directory test-aarch64 MODE=sched-ap AP_SCHED_CASE=fatal-owner
	$(MAKE) --no-print-directory _test-aarch64-run-sched-wake

.PHONY: _test-aarch64-prep-sched-strict _test-aarch64-run-sched-strict
_test-aarch64-prep-sched-strict:
	$(MAKE) --no-print-directory _test-aarch64-prep-sched
	$(MAKE) --no-print-directory _test-aarch64-prep-sched-aux
_test-aarch64-run-sched-strict: _test-aarch64-run-sched _test-aarch64-run-sched-aux
	@true

.PHONY: _test-aarch64-prep-sched-tolerant _test-aarch64-run-sched-tolerant
_test-aarch64-prep-sched-tolerant:
	$(MAKE) --no-print-directory _test-aarch64-prep-sched-ap
	$(MAKE) --no-print-directory _test-aarch64-prep-sched-tick
	@true
_test-aarch64-run-sched-tolerant:
	@rc=0; \
	  $(MAKE) --no-print-directory _test-aarch64-run-sched-ap || rc=$$?; \
	  $(MAKE) --no-print-directory _test-aarch64-run-sched-tick || rc=$$?; \
	  exit $$rc

test-aarch64:
	$(call require_aarch64)
	$(call require_capability,uefi)
	@case "$(MODE)" in \
	  core|sched-aux|sched-strict|sched-tolerant|smp|no-ack|gic-spi|sync-fault|serror|exception-trace|m3-probe|sched|sched-ap|sched-wake|sched-tick|user-runtime|m1-matrix|m1-ram|m1-sparse|m1-arena-exhaust|m1-table-exhaust|m1-ap-bad-root|boot-contract|lma-layout|systest|el0-selftest) ;; \
	  *) echo "MODE must be core|sched-aux|sched-strict|sched-tolerant|smp|no-ack|gic-spi|sync-fault|serror|exception-trace|m3-probe|sched|sched-ap|sched-wake|sched-tick|user-runtime|m1-matrix|m1-ram|m1-sparse|m1-arena-exhaust|m1-table-exhaust|m1-ap-bad-root|boot-contract|lma-layout|systest|el0-selftest, got '$(MODE)'" >&2; exit 1;; \
	esac
	@echo "  [test-aarch64] MODE=$(MODE) extra=$(TEST_AARCH64_EXTRA_$(MODE))"
	$(MAKE) --no-print-directory _test-aarch64-prep-$(MODE)
	$(MAKE) --no-print-directory _test-aarch64-run-$(MODE)


# ── aarch64 boot logo (framebuffer wordmark) ─────────────────
# Boots the aarch64 image with `-device ramfb` (edk2's RamfbDxe turns it into
# a GOP framebuffer), lets the kernel draw the Craton wordmark and asserts the
# result on a QMP screendump: exact ink/accent pixel counts, the arch caption
# band, and the no-framebuffer negative case.  Headless: `-display none`.
#
# NO --log-dir: the suite archives through RunArchive whenever --build-dir
# is given, so a --log-dir next to it would be inert.  The evidence (the
# screendump, the serial log and result.json) lands in
# $(BUILD_DIR)/logs/tests/aarch64-boot-logo-<check>/<UTC>-<uuid>/.
define _aarch64_standalone_tail
--firmware "$(AARCH64_UEFI_FIRMWARE)" \
--image "$(DISK_IMG)" \
--qemu "$(AARCH64_QEMU)" \
--build-dir "$(BUILD_DIR)" --profile "$(PROFILE)"
endef

define _aarch64_check_all_test
.PHONY: $(1)
$(1):
	$$(call require_aarch64)
	$$(call require_capability,uefi)
	$$(MAKE) --no-print-directory image
	python3 $(2) \
	  --check all \
	  --diagnostic-dtb=auto \
	  --timeout 120 \
	  $$(_aarch64_standalone_tail)
endef

$(eval $(call _aarch64_check_all_test,test-aarch64-boot-logo,qemutests/aarch64_boot_logo.py))

.PHONY: test-aarch64-pcie
test-aarch64-pcie:
	$(call require_aarch64)
	$(call require_capability,uefi)
	$(MAKE) --no-print-directory OS01_TESTD=1 image
	python3 qemutests/aarch64_pcie_test.py \
	  --check all \
	  --diagnostic-dtb=auto \
	  --timeout 120 \
	  --firmware "$(AARCH64_UEFI_FIRMWARE)" \
	  --image "$(IMAGE_SET_ROOT)/testd/disk.img" \
	  --qemu "$(AARCH64_QEMU)" \
	  --build-dir "$(BUILD_DIR)" --profile "$(PROFILE)"

define _aarch64_case_standalone_test
.PHONY: $(1)
$(1):
	$$(call require_aarch64)
	$$(call require_capability,uefi)
	$$(MAKE) --no-print-directory image
	python3 $(2) \
	  --case "$$($(3))" \
	  --timeout 120 \
	  $$(_aarch64_standalone_tail)
endef

AARCH64_USB_BOOT_CASE ?= all
$(eval $(call _aarch64_case_standalone_test,test-aarch64-usb-boot,qemutests/aarch64_usb_boot.py,AARCH64_USB_BOOT_CASE))

AARCH64_NET_E2E_CASE ?= up-irq
.PHONY: test-aarch64-network
test-aarch64-network:
	$(call require_aarch64)
	$(call require_capability,uefi)
	$(MAKE) --no-print-directory IMAGE_SET=test-driver image
	python3 qemutests/aarch64_network_e2e.py \
	  --case "$(AARCH64_NET_E2E_CASE)" \
	  --timeout 120 \
	  --firmware "$(AARCH64_UEFI_FIRMWARE)" \
	  --image "$(BUILD_DIR)/image/sets/test-driver/disk.img" \
	  --qemu "$(AARCH64_QEMU)" \
	  --build-dir "$(BUILD_DIR)" --profile "$(PROFILE)"

.PHONY: test-aarch64-ssh
AARCH64_SSH_PORT ?= 2222
test-aarch64-ssh:
	$(call require_aarch64)
	$(call require_capability,uefi)
	$(MAKE) --no-print-directory IMAGE_SET=ssh image
	python3 qemutests/aarch64_ssh_e2e.py \
	  --profile "$(PROFILE)" \
	  --qemu "$(AARCH64_QEMU)" \
	  --firmware "$(AARCH64_UEFI_FIRMWARE)" \
	  --image "$(BUILD_DIR)/image/sets/ssh/disk.img" \
	  --build-dir "$(abspath $(BUILD_DIR))" \
	  --port "$(AARCH64_SSH_PORT)" \
	  --timeout 120

.PHONY: test-aarch64-wm test-aarch64-terminal-wm
AARCH64_WM_TESTD_VARIANT := testd$(if $(filter 1,$(KERNEL_LOCKDEP)),-lockdep)$(if $(filter 1,$(KERNEL_EVENT_TRACE)),-event-trace)
test-aarch64-wm:
	$(call require_aarch64)
	$(call require_capability,uefi)
	$(MAKE) --no-print-directory wm-viewer-headless
	$(MAKE) --no-print-directory OS01_TESTD=1 image
	python3 qemutests/wm_e2e_test.py \
	  --arch aarch64 \
	  --qemu "$(AARCH64_QEMU)" \
	  --firmware "$(AARCH64_UEFI_FIRMWARE)" \
	  --image "$(IMAGE_SET_ROOT)/$(AARCH64_WM_TESTD_VARIANT)/disk.img" \
	  --build-dir "$(abspath $(BUILD_DIR))" \
	  --timeout 180

test-aarch64-terminal-wm:
	$(call require_aarch64)
	$(call require_capability,uefi)
	$(MAKE) --no-print-directory OS01_TESTD=1 image
	python3 qemutests/terminal_wm_e2e.py \
	  --arch aarch64 \
	  --qemu "$(AARCH64_QEMU)" \
	  --firmware "$(AARCH64_UEFI_FIRMWARE)" \
	  --image "$(IMAGE_SET_ROOT)/$(AARCH64_WM_TESTD_VARIANT)/disk.img" \
	  --build-dir "$(abspath $(BUILD_DIR))" \
	  --timeout 240

AARCH64_USB_HID_CASE ?= direct
.PHONY: test-aarch64-usb-hid
test-aarch64-usb-hid:
	$(call require_aarch64)
	$(call require_capability,uefi)
	$(MAKE) --no-print-directory image
	$(MAKE) --no-print-directory $(USER_ARTIFACT_DIR)/usb_hid_probe.elf
	python3 qemutests/usb_hid.py --arch aarch64 --case "$(AARCH64_USB_HID_CASE)" \
	  --qemu "$(AARCH64_QEMU)" --firmware "$(AARCH64_UEFI_FIRMWARE)" \
	  --disk "$(DISK_IMG)" \
	  --probe-elf "$(USER_ARTIFACT_DIR)/usb_hid_probe.elf" \
	  --smp 1 --timeout 180 \
	  --log-dir "$(BUILD_DIR)/logs/aarch64-usb-hid-$(AARCH64_USB_HID_CASE)"


# M1 uses distinct immutable build/image variants; outer flags never choose
# the matrix's normal/selftest artifact implicitly.
.PHONY: _test-aarch64-prep-m1-ram _test-aarch64-run-m1-ram
_test-aarch64-prep-m1-ram:
	$(MAKE) KERNEL_SELFTEST= image
	$(MAKE) KERNEL_SELFTEST=1 image
_test-aarch64-run-m1-ram:
	python3 qemutests/aarch64_m1_ap_tlbi.py --self-test \
	  --llvm-objdump "$(or $(LLVM_OBJDUMP),llvm-objdump)" \
	  --elf "$(BUILD_DIR)/kernel/kernel.elf" --elf "$(BUILD_DIR)/kernel/selftest/kernel.elf"
	python3 qemutests/aarch64_m1_matrix.py \
	  --normal-image "$(IMAGE_SET_ROOT)/disk.img" \
	  --selftest-image "$(call aarch64_variant_disk,selftest)" \
	  --firmware "$(AARCH64_UEFI_FIRMWARE)" --qemu "$(AARCH64_QEMU)" \
	  --build-dir "$(BUILD_DIR)" --profile "$(PROFILE)" \
	  --log-dir "$(OS01_ROOT)/test-results/m1-ram"

# M1 fault cases now reuse the single KERNEL_SELFTEST=1 image via
# runtime fw_cfg (opt/os01/test -> KTEST_FAILPOINT("aarch64.m1.*")).
# Legacy MODE=m1-<variant> targets delegate to the same single image.
#
# The third field is the no-ACK CPU index the image is built with: 0
# leaves the BSP alone, 1 makes the AP withhold its boot ACK — the
# ap-bad-root contract (the AP times out, the BSP survives in DEGRADED
# mode).  A no-ACK index of 0 is not "no fault": CPU 0 is the BSP, so
# the BSP itself never ACKs and the boot dies at the prepare stage.
# The prep drops the variant tree first — the flag set is forced here,
# and a stale object tree would keep the previous value (the same trap
# the no-ack gate documents with its clean/build/clean recipe).
.PHONY: _test-aarch64-prep-m1-matrix _test-aarch64-run-m1-matrix
_test-aarch64-prep-m1-matrix:
	$(MAKE) image
	$(MAKE) KERNEL_SELFTEST=1 image
_test-aarch64-run-m1-matrix:
	python3 qemutests/aarch64_m1_matrix.py \
	  --normal-image "$(DISK_IMG)" \
	  --selftest-image "$(call aarch64_variant_disk,selftest)" \
	  --firmware "$(AARCH64_UEFI_FIRMWARE)" --qemu "$(AARCH64_QEMU)" \
	  --build-dir "$(BUILD_DIR)" --profile "$(PROFILE)" \
	  --log-dir "$(OS01_ROOT)/test-results/m1-matrix"
	@for v in sparse arena-exhaust table-exhaust ap-bad-root; do \
	  echo "=== [m1-matrix] fault=$$v ==="; \
	  python3 qemutests/aarch64_m1_matrix.py --variant $$v \
	    --image "$(call aarch64_variant_disk,selftest)" \
	    --firmware "$(AARCH64_UEFI_FIRMWARE)" --qemu "$(AARCH64_QEMU)" \
	    --build-dir "$(BUILD_DIR)" --profile "$(PROFILE)" \
	    --log-dir "$(OS01_ROOT)/test-results/m1-matrix" || exit 1; \
	done

AARCH64_M1_FAULT_CASES := m1-sparse:sparse:0 m1-arena-exhaust:arena-exhaust:0 m1-table-exhaust:table-exhaust:0 m1-ap-bad-root:ap-bad-root:1
define _aarch64_m1_pair
.PHONY: _test-aarch64-prep-$(1) _test-aarch64-run-$(1)
_test-aarch64-prep-$(1):
	$$(MAKE) KERNEL_SELFTEST=1 image
_test-aarch64-run-$(1):
	python3 qemutests/aarch64_m1_matrix.py --variant $(2) \
	  --image "$$(call aarch64_variant_disk,selftest)" \
	  --firmware "$$(AARCH64_UEFI_FIRMWARE)" --qemu "$$(AARCH64_QEMU)" \
	  --build-dir "$$(BUILD_DIR)" --profile "$$(PROFILE)" \
	  --log-dir "$$(OS01_ROOT)/test-results/$(1)"
endef
$(foreach p,$(AARCH64_M1_FAULT_CASES),$(eval $(call _aarch64_m1_pair,$(word 1,$(subst :, ,$(p))),$(word 2,$(subst :, ,$(p))),$(word 3,$(subst :, ,$(p))))))


# ── PCI MSI / MSI-X dual-arch E2E (AArch64 QEMU virt GICv2m backend) ──
.PHONY: test-aarch64-pci-msi
TEST_AARCH64_PCI_MSI_DIR := $(IMAGE_SET_ROOT)/pci-msi
TEST_AARCH64_PCI_MSI_IMG := $(TEST_AARCH64_PCI_MSI_DIR)/disk.img
test-aarch64-pci-msi: $(if $(filter qemu-virt,$(AARCH64_PLATFORM)),$(AARCH64_UEFI_FIRMWARE) $(AARCH64_ESP_CONFIG) $(BUILD_DIR)/artifacts/uefi/BOOTAA64.EFI $(HOST_MKDISK))
	$(call require_aarch64)
	$(call require_capability,uefi)
	@rm -f "$(BUILD_DIR)/kernel/bus/pci/bus.o" "$(BUILD_DIR)/kernel/bus/pci/msi_selftest.o"
	$(MAKE) --no-print-directory OS01_PCI_MSI_SELFTEST=1 kernel
	@mkdir -p "$(TEST_AARCH64_PCI_MSI_DIR)/tmp"
	@printf 'OS01-AARCH64-PCI-MSI-SELFTEST\n' > "$(TEST_AARCH64_PCI_MSI_DIR)/selftest.txt"
	@printf 'file\t/etc/inittab\t$(OS01_ROOT)/config/inittab\t0644\nfile\t/etc/pci-msi-selftest.txt\t$(TEST_AARCH64_PCI_MSI_DIR)/selftest.txt\t0644\n' > "$(TEST_AARCH64_PCI_MSI_DIR)/rootfs.manifest"
	@$(HOST_MKDISK) --output "$(TEST_AARCH64_PCI_MSI_IMG)" \
	  --efi "$(BUILD_DIR)/artifacts/uefi/BOOTAA64.EFI" \
	  --temp-dir "$(TEST_AARCH64_PCI_MSI_DIR)/tmp" \
	  --rootfs-manifest "$(TEST_AARCH64_PCI_MSI_DIR)/rootfs.manifest" \
	  --esp-kernel-src "$(BUILD_DIR)/artifacts/kernel.elf" \
	  --esp-kernel kernel.elf --esp-config "$(AARCH64_ESP_CONFIG)"
	python3 qemutests/pci_msi_e2e.py --arch aarch64 \
	  --gic-version $(AARCH64_GIC_VERSION) \
	  --qemu "$(AARCH64_QEMU)" \
	  --firmware "$(AARCH64_UEFI_FIRMWARE)" \
	  --image "$(TEST_AARCH64_PCI_MSI_IMG)" \
	  --smp 2 --memory 512 --timeout 90 \
	  --log-dir "$(BUILD_DIR)/logs/aarch64-pci-msi"

.PHONY: test-aarch64-job-control-e2e
test-aarch64-job-control-e2e:
	$(call require_aarch64)
	$(call require_capability,uefi)
	$(MAKE) --no-print-directory OS01_TESTD=1 image
	python3 qemutests/job_control_e2e.py \
	  --arch aarch64 \
	  --qemu "$(AARCH64_QEMU)" \
	  --firmware "$(AARCH64_UEFI_FIRMWARE)" \
	  --image "$(IMAGE_SET_ROOT)/$(if $(filter 1,$(KERNEL_LOCKDEP)),testd-lockdep,testd)/disk.img" \
	  --cpus 2 \
	  --build-dir "$(abspath $(BUILD_DIR))" \
	  --profile "$(PROFILE)" \
	  --timeout 120

.PHONY: test-aarch64-disk-mkfs
test-aarch64-disk-mkfs:
	$(call require_aarch64)
	$(call require_capability,uefi)
	$(MAKE) --no-print-directory IMAGE_SET=compat image
	python3 qemutests/disk_partition_mkfs_e2e.py \
	  --arch aarch64 \
	  --qemu "$(AARCH64_QEMU)" \
	  --ovmf "$(AARCH64_UEFI_FIRMWARE)" \
	  --image "$(BUILD_DIR)/image/sets/compat/disk.img" \
	  --build-dir "$(abspath $(BUILD_DIR))" \
	  --profile "$(PROFILE)" \
	  --timeout 120

.PHONY: test-aarch64-os01-install
test-aarch64-os01-install:
	$(call require_aarch64)
	$(call require_capability,uefi)
	$(MAKE) --no-print-directory IMAGE_SET=compat image
	python3 qemutests/os01_install_e2e.py \
	  --arch aarch64 \
	  --qemu "$(AARCH64_QEMU)" \
	  --ovmf "$(AARCH64_UEFI_FIRMWARE)" \
	  --image "$(BUILD_DIR)/image/sets/compat/disk.img" \
	  --build-dir "$(abspath $(BUILD_DIR))" \
	  --profile "$(PROFILE)" \
	  --timeout 120
