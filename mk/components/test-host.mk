# ── Host tests & harness ────────────────────────────────────
HOST_TEST_JOBS ?= 1

.PHONY: test
test: check-test-catalog check-scenarios test-host test-framework-contract test-assertion-policy

ifeq ($(HOST_TEST_MODE),full)
TEST_HOST_PREREQS := $(if $(filter x86-qemu,$(PROFILE_CAPABILITIES)),$(SYSROOT_STAMP))
else
TEST_HOST_PREREQS := $(HOST_TEST_REQUIRED_PREREQS) $(if $(and $(HOST_TEST_NEEDS_SYSROOT),$(filter userland,$(PROFILE_CAPABILITIES))),$(SYSROOT_STAMP))
endif

.PHONY: test-host test-pmm-boot-reservation test-m1-host test-arch9-host test-resolution-host test-gui-host
test-host: $(TEST_HOST_PREREQS)
	$(call require_capability,x86-qemu)
ifeq ($(HOST_TEST_MODE),full)
	@$(call os01_submake,hosttests,run HOST_TEST_JOBS=$(HOST_TEST_JOBS) $(OS01_SUBMAKE_ARGS))
	python3 qemutests/pmm_boot_reservation_test.py
	python3 qemutests/test_kernel_selftest_result.py
	python3 tools/tests/test_user_build.py
	python3 tools/tests/check_ptls_fixture.py --selftest
	python3 tools/tests/test_kernel_headers.py
	python3 tools/tests/test_cursor_icon.py
else
	@$(call os01_submake,hosttests,run-selected HOST_TEST_BINARIES="$(HOST_TEST_SELECTED_BINS)" HOST_TEST_JOBS=$(HOST_TEST_JOBS) $(OS01_SUBMAKE_ARGS))
endif

# Offline disk font asset integrity check (pure stdlib; verifies assets/fonts/*.ttf
# SFNT magic, size budgets, and SHA-256 manifest without Pillow or fontTools).
.PHONY: check-fonts
check-fonts:
	python3 tools/gen_font_assets.py --check

.PHONY: test-host-case
TEST_HOST_CASE_PREREQS := $(if $(strip $(HOST_TEST_BINARIES)),$(HOST_TEST_REQUIRED_PREREQS) $(if $(and $(HOST_TEST_NEEDS_SYSROOT),$(filter userland,$(PROFILE_CAPABILITIES))),$(SYSROOT_STAMP)),$(if $(filter x86-qemu,$(PROFILE_CAPABILITIES)),$(SYSROOT_STAMP)))
test-host-case: $(TEST_HOST_CASE_PREREQS)
	$(call require_capability,x86-qemu)
	@$(call os01_submake,hosttests,run-selected HOST_TEST_BINARIES="$(HOST_TEST_SELECTED_BINS)" HOST_TEST_JOBS=$(HOST_TEST_JOBS) $(OS01_SUBMAKE_ARGS))

test-pmm-boot-reservation:
	python3 qemutests/pmm_boot_reservation_test.py

.PHONY: test-user-pie
test-user-pie: $(USER_ARTIFACTS) $(USER_RUNTIME_PROBE) $(USER_ARTIFACT_DIR)/busybox.elf $(USER_BUILD_DIR)/font_static_probe.elf
	python3 tools/tests/audit_user_pie.py --selftest
	python3 tools/tests/audit_user_pie.py --allow-dynamic \
	  --machine $(if $(filter aarch64-none-elf,$(RUNTIME_TARGET_user)),aarch64,x86_64) \
	  $(USER_ARTIFACTS) $(USER_RUNTIME_PROBE) $(USER_ARTIFACT_DIR)/busybox.elf \
	  $(USER_BUILD_DIR)/font_static_probe.elf

.PHONY: print-host-test-inventory check-registry-unique
print-host-test-inventory:
	@$(call os01_submake,hosttests,print-inventory $(OS01_SUBMAKE_ARGS))
check-registry-unique:
	@$(call os01_submake,hosttests,check-registry-unique $(OS01_SUBMAKE_ARGS))

# Scenario-catalog rule gate.  config/test-scenarios.json is hand-maintained
# (it has no generator), so a new @os01-test that names a scenario, or that
# must own one, leaves the rule set incomplete until the scenario is
# registered.  The only enforcement used to live in the framework
# regression -- ~13 minutes into the CI pipeline -- so the rule was learned
# the slow way, every time.  This target runs the same validator locally,
# and regen-test-catalog runs it right after emitting, so the author learns
# about the missing scenario entry at the command that created it.
SCENARIO_CATALOG_CHECK := python3 qemutests/scenario_catalog.py --root $(OS01_ROOT) --check

.PHONY: regen-test-catalog check-test-catalog check-scenarios check-ci-schedule check-ci-toolchain test-flake-report test-doctor
regen-test-catalog:
	python3 tools/tests/scan_tests.py --root $(OS01_ROOT) --emit $(OS01_ROOT)
	$(SCENARIO_CATALOG_CHECK)
check-test-catalog:
	python3 tools/tests/scan_tests.py --root $(OS01_ROOT) --check-drift
check-scenarios:
	$(SCENARIO_CATALOG_CHECK)
check-ci-schedule:
	python3 tools/tests/check_ci_schedule.py --root $(OS01_ROOT)
# CI toolchain pin contract.  The CI container image is pulled from a
# mutable tag, so the pinned clang/QEMU versions must be ASSERTED by every
# CI job that runs the build system — a drifted image has to fail the run,
# not print a warning nobody reads (see ci/Dockerfile for the pins).
check-ci-toolchain:
	python3 tools/tests/check_ci_toolchain.py --root $(OS01_ROOT)
# Flake ledger report (report mode always exits 0; see qemutests/flake_report.py).
# The ledger baseline is config/flake-ledger.json; derived statistics are
# recomputed from its run history on every read.
#   FROM_CI=N       inspect the last N scheduled CI runs via `gh`
#   LEDGER=<path>   ledger file (default config/flake-ledger.json)
#   MERGE="a b"     merge fragment/ledger JSON files (space separated, repeatable)
#   UPDATE_LEDGER=1 write the merged ledger back to LEDGER
#   EMIT_FRAGMENT=<path> write the newly discovered runs as a fragment JSON
#   FORMAT=json     report format (table|json)
test-flake-report:
	python3 qemutests/flake_report.py --root $(OS01_ROOT) $(if $(FROM_CI),--from-ci $(FROM_CI)) $(if $(LEDGER),--ledger $(LEDGER)) $(if $(MERGE),$(foreach f,$(MERGE),--merge $(f))) $(if $(UPDATE_LEDGER),--update-ledger) $(if $(EMIT_FRAGMENT),--emit-fragment $(EMIT_FRAGMENT)) $(if $(FORMAT),--format $(FORMAT))
# Environment doctor: compare local toolchain versions against ci/Dockerfile pins.
test-doctor:
	python3 tools/tests/test_doctor.py --root $(OS01_ROOT)
# Local CI container parity entry (docker/podman; no auto-pull).
.PHONY: ci-local
ci-local:
	$(if $(SUITE),bash tools/tests/ci_local.sh $(PROFILE) test-qemu SUITE=$(SUITE),$(if $(MAKE_ARGS),bash tools/tests/ci_local.sh $(PROFILE) $(MAKE_ARGS),$(error ERROR: ci-local requires SUITE=<name> or MAKE_ARGS='<targets>' (e.g. make ci-local SUITE=phase-0))))

.PHONY: print-harness-modules print-test-qemu-flavors print-test-qemu-images
print-harness-modules:
	@printf '%s\n' $(TEST_HARNESS_MODULES)
print-test-qemu-flavors:
	@$(foreach v,$(sort $(filter TEST_QEMU_FLAVOR_%,$(.VARIABLES))),printf '%s\t%s\n' '$(patsubst TEST_QEMU_FLAVOR_%,%,$(v))' '$(value $(v))';)
print-test-qemu-images:
	@$(foreach v,$(sort $(filter TEST_QEMU_IMG_%,$(.VARIABLES))),printf '%s\t%s\n' '$(patsubst TEST_QEMU_IMG_%,%,$(v))' '$(value $(v))';)

# ── Test framework regression (no QEMU, always) ──────────────
# The module list is GENERATED (test-harness-modules.mk from @os01-test /
# TEST_MANIFEST, layer: harness) and append-only across tasks (Ruling 3):
# a new qemutests/test_*.py unittest module joins in the same commit, so
# `make test-harness` validates the framework before any QEMU run.  The
# recipe is one unittest call against the explicit list — never
# auto-discovery; fixtures use fakes / host-only probes, no QEMU.
# Deliberately NOT in the list: test_lvgl_runner (executable QEMU driver,
# not a unittest) and test_arch9_build_contract (drives real
# `make -n kernel.bin`, needs a prepared sysroot — owned by the
# test-contract bucket instead, which builds one first).
TEST_HARNESS_MODULES_GEN := $(OS01_ROOT)/mk/generated/test-harness-modules.mk
ifeq ($(wildcard $(TEST_HARNESS_MODULES_GEN)),)
$(error test-harness-modules.mk missing; run 'make regen-test-catalog')
endif
include $(TEST_HARNESS_MODULES_GEN)
.PHONY: test-harness test-framework-contract
# HARNESS_MODULE=<dotted.module> runs exactly ONE harness module — the
# os01-test catalog points at a single module through it.  Unset (the
# default) keeps running the whole generated list.
HARNESS_MODULES_RUN := $(if $(strip $(HARNESS_MODULE)),$(HARNESS_MODULE),$(TEST_HARNESS_MODULES))
test-harness: test-framework-contract check-ci-schedule
	@echo "  [test-harness] running $(words $(HARNESS_MODULES_RUN)) unittest module(s): $(HARNESS_MODULES_RUN)"
	python3 qemutests/run_framework_tests.py $(if $(HARNESS_MODULE_TIMEOUT),--module-timeout $(HARNESS_MODULE_TIMEOUT)) $(if $(HARNESS_TOTAL_TIMEOUT),--total-timeout $(HARNESS_TOTAL_TIMEOUT)) $(if $(HARNESS_JOBS),--jobs $(HARNESS_JOBS)) $(HARNESS_MODULES_RUN)

# Negative-contract hosttest: builds test_framework_contract.elf and
# asserts exit code exactly 1 (assertion exit-code propagation, macro
# single-evaluation, TEST_RESULTS() not resetting stats — see the
# hosttests/cases/test_framework_contract.c header).  Runs standalone
# (no QEMU, single-file compile); wired into `make test-harness`.
test-framework-contract:
	$(call os01_submake,hosttests,test-framework-contract $(OS01_SUBMAKE_ARGS))

# ── Focused host-test dispatch groups (shared generator) ────────
# Every "focused host tests" umbrella shares one skeleton: per-case runner
# rules (echo + controlled hosttests sub-make), an _run-all rule, a
# catch-all that rejects unknown cases with the valid set, and a
# capability-gated umbrella dispatching on the group's case variable.
# They are all generated here — new groups/cases append one eval call.
#
# NOTE: each case's runner rule is a concrete rule, so a case name that is
# a prefix of another (e.g. theme / theme-apply) is fine; explicit rules
# placed AFTER an eval call override the catch-all for special cases
# (resolution hooks, doom build).
#
# $(call host_case_group,target,cases,capability,case-var,all-targets,mapping)
#   target       umbrella target (e.g. test-gui-host); echo prefix too
#   cases        case list — drives _run-all, the catch-all message and
#                (with all-targets empty) the _run-all prerequisites
#   capability   require_capability argument (prereqs are only wired for
#                capable profiles so an incapable profile fails at the gate)
#   case-var     the per-invocation selector (CASE / RES_CASE / DOOM_CASE /
#                LIBC_CASE); empty selector runs _run-all
#   all-targets  _run-all recipe = one os01_submake with these hosttests
#                targets (empty = depend on the per-case runner rules)
#   mapping      "case:hosttests-target ..." — a case missing here needs
#                an explicit rule after the eval call
define _host_case_rule
.PHONY: _$(1)-run-$(2)
_$(1)-run-$(2):
	@echo "  [$(3)] $(2)"
	$$(call os01_submake,hosttests,$(4) $$(OS01_SUBMAKE_ARGS))
endef

define host_case_group
$(foreach kv,$(6),$(eval $(call _host_case_rule,$(1),$(word 1,$(subst :, ,$(kv))),$(1),$(word 2,$(subst :, ,$(kv))))))
.PHONY: $(1) _$(1)-run-all
$(if $(5),_$(1)-run-all:
	@echo "  [$(1)] all"
	$$(call os01_submake,hosttests,$(5) $$(OS01_SUBMAKE_ARGS))
,_$(1)-run-all: $(foreach c,$(2),_$(1)-run-$(c))
	@echo "  [$(1)] full group: $(2)")
_$(1)-run-%:
	@echo "ERROR: unknown $(4)='$$*'; valid: $(2), all" >&2
	@exit 1
$(1): $(if $(filter $(3),$(PROFILE_CAPABILITIES)),$(if $($(4)),_$(1)-run-$($(4)),_$(1)-run-all))
	$$(call require_capability,$(3))
	@echo "  [$(1)] $$(if $$($(4)),$(4)=$$($(4)),full group: $(2))"
endef

define _host_case_strict_init
$(foreach kv,$(2),$(eval $(call _host_case_rule,$(1),$(word 1,$(subst :, ,$(kv))),$(1),$(word 2,$(subst :, ,$(kv))))))
.PHONY: $(1) _$(1)-run-%
$(1)_RAW := $$(strip $$($(4)))
$(1)_EFF := $$(if $$($(1)_RAW),$$($(1)_RAW),$(5))
$(1)_VALID := $$(if $$(if $(5),1,$$($(1)_EFF)),$$(if $$(filter 1,$$(words $$($(1)_EFF))),$$(filter $(3) $(if $(5),all),$$($(1)_EFF))),yes)
$(1): $$(if $$(and $$(filter x86-qemu,$$(PROFILE_CAPABILITIES)),$$($(1)_VALID)),$$(if $(5),_$(1)-run-$$($(1)_EFF),$$(foreach c,$$(if $$($(1)_EFF),$$($(1)_EFF),$(3)),_$(1)-run-$$(c))))
	$$(call require_capability,x86-qemu)
	$$(if $$($(1)_VALID),,$$(error unknown $(4)='$$($(1)_RAW)'; valid: $(3)$(if $(5),$(comma) all)))
	@echo "  [$(1)] $$(if $$($(1)_EFF),$(4)=$$($(1)_EFF),full group: $(3))"
endef

$(eval $(call host_case_group,test-boot-failure-host,subsys log mounts terminal stdio spawn task-init,rootfs,CASE,test_boot_subsys_contract_suite test_boot_failure_log test_boot_failure_mounts test_boot_failure_terminal test_boot_stdio test_boot_spawn_failure test_boot_task_init,subsys:test_boot_failure_subsys log:test_boot_failure_log mounts:test_boot_failure_mounts terminal:test_boot_failure_terminal stdio:test_boot_stdio spawn:test_boot_spawn_failure task-init:test_boot_task_init))

$(eval $(call host_case_group,test-boot-contract-host,subsys cpu-prepare softirq sequence checks,rootfs,CASE,test_boot_subsys_contract_suite test_boot_contract_softirq test_boot_contract_sequence test_boot_contract_checks,subsys:test_boot_contract_subsys cpu-prepare:test_boot_contract_cpu_prepare softirq:test_boot_contract_softirq sequence:test_boot_contract_sequence checks:test_boot_contract_checks))

$(eval $(call host_case_group,test-boot-services-host,vfs spawn suite sequence services late mechanisms,rootfs,CASE,test_boot_services_vfs test_boot_services_spawn test_boot_services_suite,vfs:test_boot_services_vfs spawn:test_boot_services_spawn suite:test_boot_services_suite sequence:test_boot_services_suite services:test_boot_services_suite late:test_boot_services_suite mechanisms:test_boot_services_suite))

$(eval $(call host_case_group,test-boot-irq-time-host,registration context rtc handoff,rootfs,CASE,test_boot_irq_time_registration test_boot_irq_time_context test_boot_irq_time_rtc test_boot_irq_time_handoff,registration:test_boot_irq_time_registration context:test_boot_irq_time_context rtc:test_boot_irq_time_rtc handoff:test_boot_irq_time_handoff))

$(eval $(call host_case_group,test-boot-lifecycle-host,construction wait,rootfs,CASE,test_boot_lifecycle_all,construction:test_boot_lifecycle_construction wait:test_boot_lifecycle_wait))

# Focused aarch64 per-CPU tick accounting hosttest (Task 1).  The
# binary is the REAL kernel/arch/aarch64/platform/time.c host-compiled
# against the machine-boundary mock: the frozen CNTP configuration and
# the local timer start are the production algorithm.  No QEMU, no
# kernel build — the root target forwards to the SAME-named hosttests
# target through the controlled sub-make boundary.
.PHONY: test-aarch64-sched-tick-host
test-aarch64-sched-tick-host:
	$(call os01_submake,hosttests,test-aarch64-sched-tick-host $(OS01_SUBMAKE_ARGS))

# Focused M1 host tests (aarch64 M1 plan).  The M1 host tests are
# arch-neutral C; both profiles route through hosttests.  Each case is a
# focused TEST_BINS entry, so `make test-m1-host CASE=...` is cheap when
# iterating on a single calculator; CASE omitted runs the full group.
$(eval $(call host_case_group,test-m1-host,m1-layout m1-reservation m1-arena m1-tree m1-contract-x86 m1-install m1-publish,rootfs,CASE,,m1-layout:test-m1-layout m1-reservation:test-m1-reservation m1-arena:test-m1-arena m1-tree:test-m1-tree m1-contract-x86:test-m1-contract-x86 m1-install:test-m1-install m1-publish:test-m1-publish))

# ARCH-9 driver model host tests.
$(eval $(call host_case_group,test-arch9-host,block pci pci-extended backend ahci device-boot net lwip e1000 virtio socket cadence-gem,rootfs,CASE,,block:test-block pci:test-pci pci-extended:test-pci-extended-config backend:test-backend ahci:test-ahci device-boot:test-device-boot net:test-lwip lwip:test-lwip e1000:test-e1000 virtio:test-virtio socket:test-socket cadence-gem:test-cadence-gem))

# AArch64 PCIe Phase-1 host tests (DTB parser & ECAM MMIO).
$(eval $(call host_case_group,test-aarch64-pcie-host,dtb-pcie ecam,rootfs,CASE,,dtb-pcie:test-aarch64-dtb-pcie ecam:test-aarch64-pcie-ecam))

# AArch64 RP1 IRQ host tests (Task 1..5 focused link groups).
$(eval $(call host_case_group,test-aarch64-rp1-irq-host,handoff topology mip irq console,rootfs,CASE,,irq:test-aarch64-rp1-irq console:test-aarch64-rp1-console))

.PHONY: _test-aarch64-rp1-irq-host-run-handoff
_test-aarch64-rp1-irq-host-run-handoff:
	@echo "  [test-aarch64-rp1-irq-host] handoff"
	$(call os01_submake,hosttests,test-aarch64-uefi-rp1-pci $(OS01_SUBMAKE_ARGS))
	$(call os01_submake,hosttests,test-bootinfo-abi $(OS01_SUBMAKE_ARGS))
	$(call os01_submake,hosttests,test-aarch64-boot-layout $(OS01_SUBMAKE_ARGS))

.PHONY: _test-aarch64-rp1-irq-host-run-topology
_test-aarch64-rp1-irq-host-run-topology:
	@echo "  [test-aarch64-rp1-irq-host] topology"
	$(call os01_submake,hosttests,test-xhci-ext-suite $(OS01_SUBMAKE_ARGS))

.PHONY: _test-aarch64-rp1-irq-host-run-mip
_test-aarch64-rp1-irq-host-run-mip:
	@echo "  [test-aarch64-rp1-irq-host] mip"
	$(call os01_submake,hosttests,test-aarch64-bcm2712-mip $(OS01_SUBMAKE_ARGS))
	$(call os01_submake,hosttests,test_gic_driver $(OS01_SUBMAKE_ARGS))

# ── Resolution Switcher host tests ───────────────────────────
# RES_CASE accepts uapi, state, writers, bga, ioctl, pty, terminal,
# clients, hooks, or all (default).  Unregistered/unknown cases abort
# non-zero via the generated catch-all.  hooks is an explicit rule: it
# also runs the python resolution-profile harness.
$(eval $(call host_case_group,test-resolution-host,uapi state remap vcmbox writers bga ioctl pty terminal clients hooks,rootfs,RES_CASE,,uapi:test-fb-uapi state:test-fb-state remap:test-fb-backend-remap vcmbox:test-vc-mbox-fb writers:test-fb-writers bga:test-bga ioctl:test-fb-ioctl pty:test-pty-winsize terminal:test-terminal-suite clients:test-clients))

.PHONY: _test-resolution-host-run-hooks
_test-resolution-host-run-hooks:
	@echo "  [test-resolution-host] hooks"
	$(call os01_submake,hosttests,test-fb-hooks $(OS01_SUBMAKE_ARGS))
	python3 qemutests/fb_resolution_profile_test.py

# ── GUI host tests ───────────────────────────────────────────
# Focused host tests for the GUI plans (GUI-1 LVGL platform backend,
# GUI-2 input chain, GUI-2b widget system, GUI-3 Material design).
# CASE accepts any registered case or all (default); unknown cases abort
# non-zero before invoking submake.  The per-case spec contracts live in
# the matching hosttests/cases/test_gui_* sources and plan docs, not here.
$(eval $(call host_case_group,test-gui-host,platform lvgl devfs-input input-frame input-route input-decode input-nonce input-platform input-lvgl theme theme-apply desktop-state desktop-shell desktop-audit widget widget-layout widget-appearance widget-event focus font widgets-ext windowed timing lifecycle,rootfs,CASE,,platform:test-gui-platform lvgl:test-gui-integration-suite devfs-input:test-gui-devfs-input input-frame:test-gui-input-frame input-route:test-gui-input-route input-decode:test-gui-input-suite input-nonce:test-gui-input-suite input-platform:test-gui-input-suite input-lvgl:test-gui-input-suite theme:test-gui-integration-suite theme-apply:test-gui-integration-suite desktop-state:test-gui-desktop-suite desktop-shell:test-gui-desktop-suite desktop-audit:test-gui-desktop-suite widget:test-gui-widget widget-layout:test-gui-widget-suite widget-appearance:test-gui-widget-suite widget-event:test-gui-widget-suite focus:test-gui-widget-suite font:test-gui-integration-suite widgets-ext:test-gui-integration-suite windowed:test-gui-windowed timing:test-gui-timing lifecycle:test-gui-lifecycle))

# ── D03: the Doom engine work package ───────────────────────────
# make test-doom-host DOOM_CASE=build|config|video|input|runtime|diag|all.
# build is an explicit rule (it drives the python build-contract unittest
# AND the engine-exit hosttest binary); unknown cases abort non-zero.
$(eval $(call host_case_group,test-doom-host,build config video input runtime diag,rootfs,DOOM_CASE,,config:test-doom-config video:test-doom-video input:test-doom-input runtime:test-doom-runtime diag:test-doom-diag))

.PHONY: _test-doom-host-run-build
_test-doom-host-run-build:
	@echo "  [test-doom-host] build"
	@cd $(OS01_ROOT) && PROFILE=$(PROFILE) python3 -m unittest qemutests.test_doom_build_contract -v
	$(call os01_submake,hosttests,test-doom-engine-exit $(OS01_SUBMAKE_ARGS))

# D05: Doom asset validation and packaging contract
.PHONY: test-doom-assets
test-doom-assets:
	$(call require_capability,rootfs)
	@cd $(OS01_ROOT) && PROFILE=$(PROFILE) python3 -m unittest qemutests.test_doom_assets -v

# Runtime-provider contract test (compiler-rt provider parsing and the
# eligibility manifest).  It drives the real runtime.mk recipe, so it
# needs the build tree — it is a standalone entry point, deliberately
# NOT part of the always-on test-static bucket.
.PHONY: test-runtime-provider
test-runtime-provider:
	$(call require_capability,x86-qemu)
	@cd $(OS01_ROOT) && python3 qemutests/runtime_provider_test.py

# ── Single-case entry points ────────────────────────────────────────
# Each target below owns exactly ONE case, so the os01-test catalog can
# point at a single entry instead of an umbrella bucket.  The umbrella
# buckets (test-static / test-contract / test-harness) keep their shape.
.PHONY: test-catalog-check test-doom-build-contract test-event-trace-export test-display-owner-e2e test-dynlibc-product
# Validates the generated suite catalog TSV (the table qemutests/suites.py
# produces) against its own schema and CI tier assignment.
test-catalog-check:
	@cd $(OS01_ROOT) && python3 qemutests/test_catalog.py --check

test-doom-build-contract:
	$(call require_capability,rootfs)
	@cd $(OS01_ROOT) && PROFILE=$(PROFILE) python3 -m unittest qemutests.test_doom_build_contract -v

# Real C snapshot -> validator.  The event-trace host case dumps one
# snapshot produced by kernel/trace/export.c (OS01_TRACE_FIXTURE);
# scripts/trace_to_perfetto.py must accept it and copy it byte for byte,
# and it has to exercise the maximum values, two CPUs, equal timestamps
# and a gap (qemutests.test_event_trace --fixture).
test-event-trace-export:
	$(call require_capability,x86-qemu)
	$(MAKE) --no-print-directory test-host-case HOST_TEST_BINARIES=test_event_trace
	@set -e; \
	tmp=`mktemp -d`; \
	trap 'rm -rf "$$tmp"' EXIT INT TERM; \
	OS01_TRACE_FIXTURE="$$tmp/trace.json" $(HOST_TEST_BUILD_DIR)/test_event_trace.elf --case=test_snapshot_fixture && \
	python3 scripts/trace_to_perfetto.py "$$tmp/trace.json" "$$tmp/perfetto.json" && \
	cmp "$$tmp/trace.json" "$$tmp/perfetto.json" && \
	python3 -m qemutests.test_event_trace --fixture "$$tmp/trace.json" && \
	echo "  [test-event-trace-export] PASS"

# QEMU display-ownership end-to-end runner (handover, PTY drain and
# fallback recovery across close / release / fault / SIGKILL).
test-display-owner-e2e: $(if $(filter x86-qemu,$(PROFILE_CAPABILITIES)),$(NORMAL_IMAGE))
	$(call require_capability,x86-qemu)
	@cd $(OS01_ROOT) && PROFILE=$(PROFILE) python3 qemutests/test_display_owner.py

# Knob-only dynamic-libc product image acceptance: builds the OS01_USER_DYNLIBC=1
# product image and proves /bin/date really execs through the interpreter.
test-dynlibc-product:
	$(call require_capability,x86-qemu)
	@cd $(OS01_ROOT) && PROFILE=$(PROFILE) python3 qemutests/test_dynlibc_product.py --profile $(PROFILE)

# Sanitizer instrumentation contract + live probe (roadmap P1 UBSan+KASan).
# Static contract always runs; the live QEMU probe builds both instrumented
# images and boots each probe — opt-in work guarded by OS01_SANITIZER_LIVE
# inside the module itself.
RUN_KERNEL_SANITIZERS_TEST = @cd $(OS01_ROOT) && $(1) PROFILE=$(PROFILE) python3 -m unittest qemutests.test_kernel_sanitizers -v

.PHONY: test-kernel-sanitizers test-kernel-sanitizers-contract
test-kernel-sanitizers:
	$(call RUN_KERNEL_SANITIZERS_TEST,OS01_SANITIZER_LIVE=1)

test-kernel-sanitizers-contract:
	$(call RUN_KERNEL_SANITIZERS_TEST,)

# Focused single-target hosttests passthroughs (all gated on rootfs).
HOST_PASSTHROUGH_TARGETS := \
  test-gfx-file-lifecycle test-gfx-device test-gfx-fault-bridge \
  test-gfx-client test-gfx-primitives test-display-owner \
  test-intr-irq-x86 test-irq-capacity test-usb-hid-report \
  test-xhci-ext-suite
define _host_passthrough_rule
.PHONY: $(1)
$(1):
	$$(call require_capability,x86-qemu)
	@$$(call os01_submake,hosttests,$(1) $$(OS01_SUBMAKE_ARGS))
endef
$(foreach t,$(HOST_PASSTHROUGH_TARGETS),$(eval $(call _host_passthrough_rule,$(t))))

# ── Terminal monitor host tests (2026-10-11 monitor plan) ────
# Focused host tests, one per monitor-plan task.  Strict dispatch: an
# unknown / multi-word / "all" CASE is rejected at parse time (fails even
# under -n/-j) BEFORE any submake; CASE omitted runs the whole group.
# Prerequisites run before recipes, even before require_capability, so
# the graph is only populated for a capable profile + one valid CASE.
MONITOR_CASES := file accounting pmm procfs collect model render
MONITOR_MAPPING := file:test-monitor-file accounting:test-monitor-accounting pmm:test-monitor-pmm procfs:test-monitor-procfs collect:test-monitor-collect model:test-monitor-model render:test-monitor-render
$(eval $(call _host_case_strict_init,test-monitor-host,$(MONITOR_MAPPING),$(MONITOR_CASES),CASE,))
_test-monitor-host-run-%:
	@echo "ERROR: unknown CASE='$*'; valid: $(MONITOR_CASES)" >&2
	@exit 1

# ── User runtime consumer gate (monitor plan Task 5) ─────────
# Target-artifact contract (NOT a host fixture; separate from
# test-monitor-host on purpose): runs monitor_runtime_test.py against
# the REAL consumer=user archive/receipt + link probe — no unresolved
# runtime symbols, kernel/user variant paths differ, unsupported
# providers rejected.
# ── monitor thermal plan, Task 1 umbrellas ──
# Each test-thermal-host case corresponds to a per-fixture runner in
# hosttests/Makefile.
$(eval $(call host_case_group,test-thermal-host,fixup affinity decode,rootfs,CASE,,fixup:test-thermal-fixup affinity:test-thermal-affinity decode:test-thermal-decode))

.PHONY: test-monitor-runtime
# $(KERNEL_RUNTIME_PREREQ) guarantees the kernel variant receipt exists even
# on a clean tree, so the kernel/user path-separation assertion always has
# its counterpart; the user side builds the consumer=user archive + probe.
test-monitor-runtime: $(KERNEL_RUNTIME_PREREQ) $(USER_ARTIFACTS) $(USER_RUNTIME_PROBE)
	$(call require_capability,x86-qemu)
	python3 qemutests/monitor_runtime_test.py \
	  --probe "$(USER_RUNTIME_PROBE)" \
	  --user-receipt "$(USER_RUNTIME_RECEIPT)" \
	  --kernel-receipt "$(KERNEL_RUNTIME_RECEIPT)" \
	  --llvm-nm "$(LLVM_NM)" \
	  --llvm-readobj "$(LLVM_READOBJ)" \
	  --profile "$(PROFILE)" \
	  --repo-root "$(OS01_ROOT)"

# driver-model matrix support — see Task 11.  The python harness
# (qemutests/driver_matrix_run.py) drives each (case, SMP) pair; the
# build contract test (qemutests/test_arch9_build_contract.py) only
# needs the Makefile as the build contract.  Both run from the repository
# root via subprocess; the recipes below are entry points.
TEST_DRIVER_MATRIX_CASES := all e1000 virtio mixed two-e1000 two-virtio no-nic no-ahci empty-ahci poll-busy bad-nic adapter-fail unsupported modern-only net-block-smp
DRIVER_MATRIX_DRIVER_CASE ?=
DRIVER_MATRIX_DRIVER_SMP ?=

# ── libc completion focused host tests (T1) ──────────────────────
# make PROFILE=x86_64-clang test-libc-host LIBC_CASE=<case>
#
# LIBC_HOST_MAPPING is the delivered case set; LIBC_HOST_CASES is the full
# registered set (a value outside it is invalid and fails non-zero at
# parse time, before any submake).  A registered-but-undelivered case
# falls to the catch-all — it must never be reported as a pass.  Each
# completion task appends its mapping entry; `all` (default) runs the
# delivered groups.
LIBC_HOST_MAPPING := api:test-libc-api alloc:test-libc-alloc env:test-libc-environ shutdown:test-libc-shutdown stream:test-libc-stream-state append:test-vfs-append io:test-libc-stream-suite line:test-libc-stream-suite format:test-libc-stream-suite integer:test-libc-parse-suite float:test-libc-parse-suite scan:test-libc-parse-suite time:test-libc-time dir:test-libc-dir path:test-libc-path
LIBC_HOST_DELIVERED_CASES := $(foreach kv,$(LIBC_HOST_MAPPING),$(word 1,$(subst :, ,$(kv))))
LIBC_HOST_CASES := $(LIBC_HOST_DELIVERED_CASES) regex

$(eval $(call _host_case_strict_init,test-libc-host,$(LIBC_HOST_MAPPING),$(LIBC_HOST_CASES),LIBC_CASE,all))
.PHONY: _test-libc-host-run-all
_test-libc-host-run-all: $(foreach c,$(LIBC_HOST_DELIVERED_CASES),_test-libc-host-run-$(c))
	@echo "  [test-libc-host] all delivered groups: $(LIBC_HOST_DELIVERED_CASES)"
_test-libc-host-run-%:
	@echo "ERROR: LIBC_CASE='$*' is registered but not delivered in this stage." >&2
	@echo "       Delivered groups: $(LIBC_HOST_DELIVERED_CASES)" >&2
	@exit 1

