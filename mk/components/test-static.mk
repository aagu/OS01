# ── Static audits & archive checks ──────────────────────────

# test-static = the umbrella: runs every static audit in one shot.
# Delegates the 4 runtime-audit checks + validate-kernel to test-runtime
# (its prerequisite) so the recipe never drifts from the runtime target.
# The remaining audits (layout, canary-contract, user-canary, syscall
# boundary) are distinct in harness/prereqs and stay in this recipe.
.PHONY: test-static test-runtime test-kernel-layout test-kernel-canary-contract test-user-canary

# ── Static-audit evidence adapter (Task 12) ─────────────────────
# Every static audit below runs through qemutests/run_static_audit.py, which
# owns the process boundary (ProcessSession) and archives exactly ONE
# `audit`-unit result per executed audit command under
# build/<profile>/logs/tests/<suite>/<UTC>-<unique-id>/.  Make still prepares
# the inputs and selects the command (capability gates, prerequisites and the
# per-audit suite id live here); the adapter runs no build steps and invents
# no case records.  The audit program owns all artifact and diagnostic
# assertions: a PASS means it actually started and exited 0 (a missing
# executable, a signal, a nonzero exit or a timeout is archived as
# ERROR/FAIL/TIMEOUT).  The `<suite>` id is the audit's own name so every
# report names its real argv.
STATIC_AUDIT_TIMEOUT ?= 120
RUN_STATIC_AUDIT = python3 qemutests/run_static_audit.py --build-dir "$(BUILD_DIR)" --profile "$(PROFILE)" --timeout $(STATIC_AUDIT_TIMEOUT) --suite
# validate-kernel is not a pure-Python audit: it is a build-y sub-make
# (it may rebuild/relink the kernel), so it must NOT inherit the 120 s
# audit default — a legitimate, slow validate would be a spurious
# TIMEOUT/1.  It gets an explicit, larger budget of its own; every other
# audit keeps STATIC_AUDIT_TIMEOUT.
VALIDATE_KERNEL_AUDIT_TIMEOUT ?= 600
RUN_STATIC_AUDIT_VALIDATE = python3 qemutests/run_static_audit.py --build-dir "$(BUILD_DIR)" --profile "$(PROFILE)" --timeout $(VALIDATE_KERNEL_AUDIT_TIMEOUT) --suite

# The seven user-canary checks live in scripts/user_canary_audit.sh
# (verbatim from the pre-Task-12 recipe body; the adapter runs it as one
# audit command so every check still runs exactly as before).
# The focused scheduler compile selector must bypass rootfs-only audits.
ifeq ($(strip $(CASE)),)

# ── test-static: 5 runtime audits via test-runtime + 7 standalone + user-canary ──
STATIC_AUDIT_TARGETS = \
  test-runtime \
  test-syscall-boundary \
  test-kernel-layout \
  test-kernel-canary-contract \
  test-header-object-audit \
  test-stack-frame-audit \
  test-driver-model-boundary \
  test-gui-build-audit \
  test-archive-audit \
  test-intr-dispatch-audit \
  test-arch10-capacity-audit \
  test-assertion-policy \
  test-stack-canary-audit-cli \
  test-boot-boundary \
  test-wm-proto-idl \
  test-user-canary

.PHONY: $(STATIC_AUDIT_TARGETS) test-static test-static-prereqs

# The eight standalone audits without their own retained rules are
# table-driven: one STATIC_AUDIT_ARG_<name>
# command line + one _static_audit_rule eval per audit (capability gate
# and prereqs vary per audit; test-runtime and test-user-canary stay
# explicit below — five audits / the user-canary script respectively).
# The stored rule text keeps the "$(RUN_STATIC_AUDIT) <name> --" shape
# that test_harness_static derives the audit list from.
define _static_audit_rule
.PHONY: test-$(1)
test-$(1): $(3)
	$$(call require_capability_opt,$(2))
	$$(RUN_STATIC_AUDIT) $(1) -- $$(STATIC_AUDIT_ARG_$(1))
endef

STATIC_AUDIT_ARG_syscall-boundary = python3 qemutests/syscall_boundary_audit.py
STATIC_AUDIT_ARG_header-object-audit = python3 qemutests/header_object_audit.py --include-dir "kernel/include" --sysroot "$(SYSROOT)" --runtime-inc "runtime/include" --llvm-nm "$(LLVM_NM)" --clang "$(CLANG)"
STATIC_AUDIT_ARG_stack-frame-audit = python3 qemutests/stack_frame_audit.py --elf "$(KERNEL_BUILD_DIR)/kernel.elf" --llvm-objdump "$(or $(LLVM_OBJDUMP),$(AARCH64_OBJDUMP),llvm-objdump)" --limit 512
STATIC_AUDIT_ARG_driver-model-boundary = python3 qemutests/driver_model_boundary_audit.py
STATIC_AUDIT_ARG_gui-build-audit = python3 qemutests/gui_build_audit.py --sysroot "$(SYSROOT)" --build-dir "$(BUILD_DIR)" --repo-root "$(OS01_ROOT)" --profile "$(PROFILE)"
STATIC_AUDIT_ARG_intr-dispatch-audit = python3 qemutests/intr_dispatch_audit.py --profile "$(PROFILE)" --elf "$(KERNEL_BUILD_DIR)/kernel.elf" --llvm-nm "$(LLVM_NM)" --llvm-objdump "$(LLVM_OBJDUMP)" --repo-root "$(OS01_ROOT)"
STATIC_AUDIT_ARG_arch10-capacity-audit = python3 qemutests/arch10_capacity_audit.py --repo-root "$(OS01_ROOT)"
STATIC_AUDIT_ARG_assertion-policy = python3 qemutests/assertion_policy_audit.py --repo-root "$(OS01_ROOT)" --exemptions "$(OS01_ROOT)/config/assertion-exemptions.json"
# The adversarial CLI contract of the stack-canary audit: it drives the
# audit with stub readelf/objdump binaries, so it needs no build tree.
STATIC_AUDIT_ARG_stack-canary-audit-cli = python3 qemutests/stack_canary_audit_test.py
STATIC_AUDIT_ARG_boot-boundary = python3 qemutests/boot_boundary_audit.py --repo-root "$(OS01_ROOT)"
STATIC_AUDIT_ARG_wm-proto-idl = python3 scripts/audit_wm_proto_idl.py --repo-root "$(OS01_ROOT)" --libwm-dir "$(LIBWM_BUILD_DIR)/lib" --llvm-nm "$(or $(LLVM_NM),llvm-nm)"
STATIC_AUDIT_ARG_archive-audit = python3 scripts/audit_archive_members.py \
  --ar "$(or $(TARGET_AR),$(LLVM_AR),llvm-ar)" \
  --check "$(LIBC_BUILD_DIR)/lib/libc.a:$(LIBC_BUILD_DIR)/.libc_objlist.stamp" \
  --check "$(STAGING_DIR)/libc/usr/lib/libc.a:$(LIBC_BUILD_DIR)/.libc_objlist.stamp" \
  --check "$(LIBC_BUILD_DIR)/lib/libk.a:$(LIBC_BUILD_DIR)/.libk_objlist.stamp" \
  --check "$(STAGING_DIR)/libc/usr/lib/libk.a:$(LIBC_BUILD_DIR)/.libk_objlist.stamp" \
  --check "$(LIBC_BUILD_DIR)/lib/libm.a:$(LIBC_BUILD_DIR)/.libm_objlist.stamp" \
  --check "$(STAGING_DIR)/libc/usr/lib/libm.a:$(LIBC_BUILD_DIR)/.libm_objlist.stamp" \
  --check "$(LIBGFX_BUILD_DIR)/lib/libgfx.a:$(LIBGFX_BUILD_DIR)/.libgfx_objlist.stamp" \
  --check "$(STAGING_DIR)/libgfx/usr/lib/libgfx.a:$(LIBGFX_BUILD_DIR)/.libgfx_objlist.stamp" \
  --check "$(LIBWM_BUILD_DIR)/lib/libwm.a:$(LIBWM_BUILD_DIR)/.libwm_objlist.stamp" \
  --check "$(STAGING_DIR)/libwm/usr/lib/libwm.a:$(LIBWM_BUILD_DIR)/.libwm_objlist.stamp" \
  --check "$(LIBWM_BUILD_DIR)/lib/libwm_server.a:$(LIBWM_BUILD_DIR)/.libwm_server_objlist.stamp" \
  --check "$(STAGING_DIR)/libwm/usr/lib/libwm_server.a:$(LIBWM_BUILD_DIR)/.libwm_server_objlist.stamp" \
  --check "$(LIBGUI_BUILD_DIR)/lib/libgui.a:$(LIBGUI_BUILD_DIR)/.libgui_objlist.stamp" \
  --check "$(STAGING_DIR)/gui/usr/lib/libgui.a:$(LIBGUI_BUILD_DIR)/.libgui_objlist.stamp" 
$(eval $(call _static_audit_rule,syscall-boundary,x86-qemu,))
$(eval $(call _static_audit_rule,header-object-audit,x86-qemu,))
$(eval $(call _static_audit_rule,stack-frame-audit,kernel,))
$(eval $(call _static_audit_rule,driver-model-boundary,x86-qemu,))
$(eval $(call _static_audit_rule,gui-build-audit,x86-qemu,))
$(eval $(call _static_audit_rule,intr-dispatch-audit,x86-qemu,))
$(eval $(call _static_audit_rule,arch10-capacity-audit,x86-qemu,))
$(eval $(call _static_audit_rule,assertion-policy,,))
$(eval $(call _static_audit_rule,stack-canary-audit-cli,,))
$(eval $(call _static_audit_rule,boot-boundary,,))
$(eval $(call _static_audit_rule,wm-proto-idl,userland,$(STAMPS_DIR)/libwm-install.stamp))

.PHONY: check-wm-proto
check-wm-proto:
	python3 scripts/gen_ipc.py --input libwm/proto/wm.ipc --header-dir libwm/include/wm --client-src libwm/src --server-src libwm/server --include-prefix wm/ --source-label libwm/proto/wm.ipc --check
$(eval $(call _static_audit_rule,archive-audit,userland,$(STAMPS_DIR)/libc-install.stamp $(STAMPS_DIR)/libgfx-install.stamp $(STAMPS_DIR)/libwm-install.stamp $(STAMPS_DIR)/gui-install.stamp))
test-static-prereqs:
	$(call require_capability,x86-qemu)
	$(MAKE) --no-print-directory $(if $(filter x86-qemu,$(PROFILE_CAPABILITIES)),$(KERNEL_ARTIFACT)) $(if $(filter userland,$(PROFILE_CAPABILITIES)),$(USER_ARTIFACTS) $(USER_ARTIFACT_DIR)/busybox.elf $(ROOTFS_MANIFEST))

test-static: test-static-prereqs
	+$(MAKE) --no-print-directory $(STATIC_AUDIT_TARGETS)

else

# Catalogued static audits are selectable through CASE=<entrypoint suffix>;
# only the selected audit's declared prerequisites are prepared.
STATIC_SELECTED_TARGET := $(STATIC_CASE_TARGET_$(CASE))
ifneq ($(strip $(STATIC_SELECTED_TARGET)),)
STATIC_SELECTED_PREREQS := $(foreach t,$(STATIC_CASE_REQUIRES_$(CASE)),$(if $(filter sysroot,$(t)),$(if $(filter userland,$(PROFILE_CAPABILITIES)),$(SYSROOT_STAMP)),$(if $(filter path:%,$(t)),$(OS01_ROOT)/$(patsubst path:%,%,$(t)),$(if $(filter thirdpart:%,$(t)),$(OS01_ROOT)/thirdpart/$(patsubst thirdpart:%,%,$(t)),))))
.PHONY: test-static
test-static: $(STATIC_SELECTED_PREREQS)
	@echo "  [test-static] CASE=$(CASE): $(STATIC_SELECTED_TARGET)"
	+$(MAKE) --no-print-directory CASE= $(STATIC_SELECTED_TARGET) $(if $(OS01_SUBMAKE_ARGS),$(OS01_SUBMAKE_ARGS),)
else

# Focused compile-only selectors.  sched-common-compile (frozen command:
# `make PROFILE=aarch64-clang test-static CASE=sched-common-compile`)
# compiles the arch-neutral scheduler TUs with the real aarch64
# compiler, production defines and freestanding include paths into
# $(KERNEL_BUILD_DIR)/sched-compile-check/, stopping at .o — no test
# macro removes production code, and unresolved real arch externs are
# legal in unlinked objects.  The aarch64 product whitelist is unchanged
# until Phase 3.
SCHED_STATIC_CASES := sched-common-compile
MM_HEADER_BOUNDARY_STATIC_CASES := mm-header-boundary
STATIC_CASES_VALID := $(SCHED_STATIC_CASES) $(MM_HEADER_BOUNDARY_STATIC_CASES)

# Per-case runner targets (pattern of _test-m1-host-run-*): each owns a
# full recipe line so os01_submake's leading '+' stays a make prefix,
# not a shell token.
.PHONY: _test-static-case-sched-common-compile
_test-static-case-sched-common-compile:
	@echo "  [test-static] CASE=sched-common-compile: aarch64 common scheduler TU compile check"
	$(call os01_submake,kernel,sched-compile-check ARCH=aarch64 $(OS01_SUBMAKE_ARGS))

# mm-header-boundary (mm-architecture-boundaries Task 2): runs on BOTH
# profiles.  The controlled sub-make passes ARCH explicitly (the root
# make does not define ARCH); the x86 profile additionally needs the
# sysroot published (the target libc stdint.h is force-included).
.PHONY: _test-static-case-mm-header-boundary
_test-static-case-mm-header-boundary: $(if $(filter x86_64-clang,$(PROFILE)),$(SYSROOT_STAMP))
	@echo "  [test-static] CASE=mm-header-boundary: public memory header boundary ($(PROFILE))"
	$(call os01_submake,kernel,mm-header-boundary ARCH=$(if $(filter aarch64-clang,$(PROFILE)),aarch64,x86_64) $(OS01_SUBMAKE_ARGS))

test-static: _test-static-case-$(CASE)
	@case "$(CASE)" in \
	  sched-common-compile|mm-header-boundary) echo "  [test-static] CASE=$(CASE) done" ;; \
	  *) echo "ERROR: unknown CASE='$(CASE)'; valid: $(STATIC_CASES_VALID) $(STATIC_CASE_NAMES)" >&2; exit 1 ;; \
	esac

endif # catalogued static case
endif # CASE

# ── test-gui-incremental: the GUI library's incremental contract ──
# The INCREMENTAL audit modes never spawn make: this recipe owns every
# build step; the audit only records/compares snapshots.  Phases:
# noop (rebuild without recompile) / touch (public-header edits rebuild
# dependents) / install (staging orphans cleared) / publish (new
# generation clean, old preserved) / ps2rekey (phase 5 below).
# Deliberately NOT in test-static: publish allocates a new sysroot
# generation and would contend with the publisher's lock.
GUI_INCREMENTAL_AUDIT = python3 qemutests/gui_build_audit.py \
	--build-dir "$(BUILD_DIR)" --repo-root "$(OS01_ROOT)" --profile "$(PROFILE)"

define _touch_check_hdr
	@echo "    [incr-touch] testing $(1) (consumer: $(2))"
	@stat -c %y libgui/include/gui/$(1) > $(BUILD_DIR)/incr-header-time
	$(GUI_INCREMENTAL_AUDIT) --header $(1) --incremental-snapshot "$(BUILD_DIR)/incr-touch.json" --incremental-phase touch --libgui-compile "$(BUILD_DIR)/incr-libgui-compile.txt"
	@touch libgui/include/gui/$(1)
	$(call os01_submake,libgui,all)
	$(MAKE) --no-print-directory test-gui-host CASE=$(2)
	@touch -d "$$(cat $(BUILD_DIR)/incr-header-time)" libgui/include/gui/$(1)
	$(GUI_INCREMENTAL_AUDIT) --header $(1) --incremental-compare "$(BUILD_DIR)/incr-touch.json" --incremental-phase touch --libgui-compile "$(BUILD_DIR)/incr-libgui-compile.txt"
endef

.PHONY: test-gui-incremental
# CI runs this on a fresh workspace BEFORE "Build disk.img", so the sysroot
# (staging headers + libc.a the libgui compile/link consumes) must be built
# here rather than inherited from an earlier step.
test-gui-incremental: $(SYSROOT_STAMP)
	$(call require_capability,x86-qemu)
	@echo "  [test-gui-incremental] phase 1/4: a repeated build must not recompile"
	$(call os01_submake,libgui,all)
	$(GUI_INCREMENTAL_AUDIT) --incremental-snapshot "$(BUILD_DIR)/incr-noop.json" --incremental-phase noop
	$(call os01_submake,libgui,all)
	$(GUI_INCREMENTAL_AUDIT) --incremental-compare "$(BUILD_DIR)/incr-noop.json" --incremental-phase noop
	@echo "  [test-gui-incremental] phase 2/4: touching public headers must rebuild their dependents"
	@$(call os01_submake,libgui,--no-print-directory print-compile) > $(BUILD_DIR)/incr-libgui-compile.txt
	$(call _touch_check_hdr,gui_input.h,input-decode)
	$(call _touch_check_hdr,gui_widget.h,widget)
	$(call _touch_check_hdr,gui_layout.h,widget-layout)
	$(call _touch_check_hdr,gui_event.h,widget-event)
	$(call _touch_check_hdr,gui_focus.h,focus)
	@echo "  [test-gui-incremental] phase 3/4: install must clear orphaned staging files"
	@mkdir -p $(STAGING_DIR)/gui/usr/include/gui
	@printf '/* orphaned staging file */\n' > $(STAGING_DIR)/gui/usr/include/gui/gui_input_private.h
	@printf '/* orphaned staging file */\n' > $(STAGING_DIR)/gui/usr/include/gui/gui_widget_private.h
	$(GUI_INCREMENTAL_AUDIT) --incremental-snapshot "$(BUILD_DIR)/incr-install.json" --incremental-phase install
	$(call os01_submake,libgui,install INSTALL_ROOT=$(STAGING_DIR)/gui)
	$(GUI_INCREMENTAL_AUDIT) --incremental-compare "$(BUILD_DIR)/incr-install.json" --incremental-phase install
	@echo "  [test-gui-incremental] phase 4/4: a new generation must be clean, the old ones preserved"
	$(GUI_INCREMENTAL_AUDIT) --incremental-snapshot "$(BUILD_DIR)/incr-publish.json" --incremental-phase publish
	@rm -f $(BUILD_DIR)/stamps/sysroot.stamp
	$(MAKE) --no-print-directory sysroot
	$(GUI_INCREMENTAL_AUDIT) --incremental-compare "$(BUILD_DIR)/incr-publish.json" --incremental-phase publish
	# Phase 5 edits the PUBLISHED decoder header, republishes and checks
	# that the new generation carries the edit.  Repeatability contract:
	# (1) the probe edit carries a per-run nonce — a constant marker
	# collides with earlier generations' content from the second run on;
	# (2) the EXIT trap restores the source header AND republishes the
	# sysroot, then verifies source/staging/current-sysroot agree — a
	# mismatch fails the phase and prints the republish log (the probe
	# content must never survive in the active build state; historical
	# generations keep it as immutable evidence); (3) SERIAL only — the
	# phase mutates the shared source header via a fixed backup path, and
	# a missing /proc/sys/kernel/random/uuid fails explicitly.
	@echo "  [test-gui-incremental] phase 5/5: modifying the published PS2 header must rekey the generation and rebuild the consumers"
	@+$(SHELL) -ec '\
	  hdr=libgui/include/gui/gui_input_ps2.h; \
	  bak=$(BUILD_DIR)/incr-ps2-header.bak; \
	  cp "$$hdr" "$$bak"; \
	  restore() { main=$$?; st=$$main; \
	    cp "$$bak" "$$hdr" || st=1; \
	    rm -f $(BUILD_DIR)/stamps/sysroot.stamp || st=1; \
	    if $(MAKE) --no-print-directory sysroot >$(BUILD_DIR)/incr-ps2-republish.log 2>&1; then repub=0; else repub=1; st=1; fi; \
	    src=$$(sha256sum "$$hdr" 2>/dev/null | cut -d" " -f1); \
	    stg=$$(sha256sum $(STAGING_DIR)/gui/usr/include/gui/gui_input_ps2.h 2>/dev/null | cut -d" " -f1); \
	    pub=$$(sha256sum $(SYSROOT)/usr/include/gui/gui_input_ps2.h 2>/dev/null | cut -d" " -f1); \
	    if [ -z "$$src" ] || [ "$$src" != "$$stg" ] || [ "$$src" != "$$pub" ]; then st=1; fi; \
	    if [ $$st -ne 0 ]; then \
	      echo "  [test-gui-incremental] ERROR: phase 5 did not complete cleanly (main=$$main republish=$$repub); see $(BUILD_DIR)/incr-ps2-republish.log" >&2; \
	      echo "  [test-gui-incremental] source=$$src staging=$$stg published=$$pub" >&2; \
	    fi; \
	    exit $$st; }; \
	  trap restore EXIT; \
	  $(GUI_INCREMENTAL_AUDIT) --header gui_input_ps2.h --incremental-snapshot "$(BUILD_DIR)/incr-ps2rekey.json" --incremental-phase ps2rekey; \
	  nonce=$$(cat /proc/sys/kernel/random/uuid 2>/dev/null || true); \
	  if [ -z "$$nonce" ]; then \
	    echo "  [test-gui-incremental] ERROR: no unique nonce source (/proc/sys/kernel/random/uuid unavailable)" >&2; \
	    exit 1; \
	  fi; \
	  printf "\n/* D02 incremental probe: temporary marker %s */\n" "$$nonce" >> "$$hdr"; \
	  $(call os01_submake_cmd,libgui,all); \
	  $(MAKE) --no-print-directory test-gui-host CASE=input-decode; \
	  rm -f $(BUILD_DIR)/stamps/sysroot.stamp; \
	  $(MAKE) --no-print-directory sysroot; \
	  $(GUI_INCREMENTAL_AUDIT) --header gui_input_ps2.h --incremental-compare "$(BUILD_DIR)/incr-ps2rekey.json" --incremental-phase ps2rekey'
	@echo "  [test-gui-incremental] all five incremental assertions PASS"

# ── test-runtime: the runtime-audit bundle ─────────────────────────
# The four runtime audits keep their exact command lines in the *_CMD
# variables below; the per-audit targets run exactly ONE of them, so the
# os01-test catalog can point at a single audit instead of the whole
# bundle.  test-runtime stays the umbrella the test-static bucket calls
# and runs the same audits in the same order, archiving the same
# evidence (validate-kernel still sits between the canary audit and the
# link-order audits, because it may relink the kernel).
RUNTIME_AUDIT_CMD = python3 qemutests/runtime_audit.py \
  --stage1 "$(KERNEL_BUILD_DIR)/kernel.elf.stage1" \
  --final "$(KERNEL_ELF)" \
  --link-receipt "$(KERNEL_RUNTIME_LINK_RECEIPT)" \
  --runtime-input "$(KERNEL_RUNTIME_INPUTS)" \
  --llvm-nm "$(LLVM_NM)" \
  --llvm-readobj "$(LLVM_READOBJ)"
STACK_CANARY_AUDIT_CMD = python3 qemutests/stack_canary_audit.py \
  --object "$(KERNEL_BUILD_DIR)/sched/core.o" \
  --elf "$(KERNEL_ELF)" \
  --llvm-readelf "$(LLVM_READELF)" \
  --llvm-objdump "$(LLVM_OBJDUMP)"
RUNTIME_LINK_ORDER_CMD = python3 qemutests/runtime_link_order_test.py
KERNEL_RUNTIME_LINK_CMD = python3 qemutests/kernel_runtime_link_test.py \
  --source-receipt "$(KERNEL_RUNTIME_LINK_RECEIPT)" \
  --sysroot "$(SYSROOT)" \
  --profile-file "$(OS01_PROFILE_FILE)" \
  --profile "$(PROFILE)"

.PHONY: test-runtime-audit test-stack-canary-audit test-runtime-link-order test-kernel-runtime-link
test-runtime-audit: $(if $(filter x86-qemu,$(PROFILE_CAPABILITIES)),$(KERNEL_ARTIFACT))
	$(call require_capability,x86-qemu)
	$(RUN_STATIC_AUDIT) runtime-audit -- $(RUNTIME_AUDIT_CMD)

test-stack-canary-audit: $(if $(filter x86-qemu,$(PROFILE_CAPABILITIES)),$(KERNEL_ARTIFACT))
	$(call require_capability,x86-qemu)
	$(RUN_STATIC_AUDIT) stack-canary-audit -- $(STACK_CANARY_AUDIT_CMD)

test-runtime-link-order:
	$(RUN_STATIC_AUDIT) runtime-link-order -- $(RUNTIME_LINK_ORDER_CMD)

test-kernel-runtime-link: $(if $(filter x86-qemu,$(PROFILE_CAPABILITIES)),$(KERNEL_ARTIFACT))
	$(call require_capability,x86-qemu)
	$(RUN_STATIC_AUDIT) kernel-runtime-link -- $(KERNEL_RUNTIME_LINK_CMD)

test-runtime: $(if $(filter x86-qemu,$(PROFILE_CAPABILITIES)),$(KERNEL_ARTIFACT))
	$(call require_capability,x86-qemu)
	+$(MAKE) --no-print-directory test-runtime-audit test-stack-canary-audit
	$(RUN_STATIC_AUDIT_VALIDATE) validate-kernel -- \
	  $(MAKE) --no-print-directory validate-kernel
	+$(MAKE) --no-print-directory test-runtime-link-order test-kernel-runtime-link

# ── test-kernel-layout: original recipe (line 485-488) ──────
test-kernel-layout: kernel.bin
	$(RUN_STATIC_AUDIT) kernel-layout -- \
	  python3 qemutests/x86_64_kernel_layout_test.py "$(KERNEL_BUILD_DIR)/kernel.elf" \
	  --llvm-nm "$(LLVM_NM)" --llvm-readelf "$(LLVM_READELF)"

# ── test-kernel-canary-contract: original recipe (line 490-492) ─
test-kernel-canary-contract:
	$(RUN_STATIC_AUDIT) kernel-canary-contract -- \
	  python3 qemutests/kernel_canary_contract_test.py

# ── test-user-canary: original recipe (lines 393-431) ───────
test-user-canary: $(if $(filter userland,$(PROFILE_CAPABILITIES)),$(USER_ARTIFACTS) $(USER_ARTIFACT_DIR)/busybox.elf $(ROOTFS_MANIFEST))
	$(call require_capability,x86-qemu)
	@$(RUN_STATIC_AUDIT) user-canary -- \
	  env LLVM_NM="$(LLVM_NM)" SYSROOT="$(SYSROOT)" \
	      USER_ARTIFACT_DIR="$(USER_ARTIFACT_DIR)" \
	      ROOTFS_MANIFEST="$(if $(wildcard $(BUILD_DIR)/image/sets/compat/rootfs.manifest),$(BUILD_DIR)/image/sets/compat/rootfs.manifest,$(ROOTFS_MANIFEST))" \
	    bash $(OS01_ROOT)/scripts/user_canary_audit.sh

# This target builds and boots only the selftest-scoped image.  In particular
# it never uses the ordinary image, and it refuses a combined syscall/selftest
# request because those suites are intentionally run independently.
#
# The QEMU process boundary, the semantic gate (check_kernel_selftest.failures)
# and the run evidence now live in qemutests/run_kernel_selftest.py (Task 6).
# The runner receives explicit values — it does NOT infer profile paths — and

# RED builds of the libc completion groups (T14/T15 evidence): expected
# to fail — that failure is the transcript.  RED-1 compiles the group
# against the pre-task source; RED-2 reproduces the pre-task link hole
# through the shared scripts/libc_red_link.sh pipeline.
# $(1)=target $(2)=red1-banner $(3)=red2-banner $(4)=commit $(5)=dir
# $(6)=file $(7)=objs $(8)=sym-regex $(9)=include $(10)=body
define _libc_red_test
.PHONY: $(1)
$(1):
	@echo "=== RED-1 (behaviour): $(2) ==="
	@$$(call os01_submake_cmd,hosttests,$(1) $$(OS01_SUBMAKE_ARGS)); rc_run=$$$$?; \
	  echo "RED-1 exit code: $$$$rc_run"; \
	  echo "=== RED-2 (link): $(3) ==="; \
	  env SYSROOT="$$(SYSROOT)" OS01_ROOT="$$(OS01_ROOT)" \
	      LLVM_AR="$$(LLVM_AR)" LLVM_NM="$$(LLVM_NM)" \
	      EFFECTIVE_CC="$$(EFFECTIVE_CC)" TARGET_LD="$$(TARGET_LD)" \
	      USER_BUILD_DIR="$$(USER_BUILD_DIR)" \
	    bash $$(OS01_ROOT)/scripts/libc_red_link.sh \
	      "$$$$rc_run" $(4) $(5) $(6) \
	      "$(7)" '$(8)' \
	      '$(9)' \
	      '$(10)'
endef

$(eval $(call _libc_red_test,test-libc-path-red,realpath was a stub that answered NULL,execl/execlp/execle had NO definition before T14,b7c33ba6,libc/unistd,execl.c,execl.o,execl|execlp|execle,#include <unistd.h>,int main(void) { execl("/bin/sh", "sh", (char *)0); return 0; }))

$(eval $(call _libc_red_test,test-libc-dir-red,the pre-T15 dirent.c has no type check$(comma) no errno and no d_off,dirfd/fdopendir/scandir/alphasort had NO definition before T15,7aeb732a,libc/stdlib,scandir.c,scandir.o dirent.o,dirfd|fdopendir|scandir|alphasort,#include <dirent.h>,int main(void) { DIR *d = 0; struct dirent **l = 0; (void)dirfd(d); (void)fdopendir(0); (void)scandir("/", &l, 0, alphasort); return 0; }))

# ── libc completion archive audit (T1) ────────────────────────────
# make PROFILE=x86_64-clang test-libc-api-audit
#
# The header contract is checked by the api host group; this target checks
# the OTHER half of the same manifest — what the shipped archives actually
# export.  The manifest in scripts/audit_libc_api.py is the single source of
# truth for both: it names the headers, the interfaces and the task that
# owns each group, so a manifest that drifts away from the headers is an
# audit failure rather than a silent staleness.
#
# The libk baseline is per profile (an x86_64 libk.a and an aarch64 libk.a
# export different subsets), so the profile is passed explicitly instead of
# being guessed from the archive path.
#
# LIBC_GROUPS narrows the audit to a comma separated subset of the enabled
# groups (default: all enabled groups).  It is for debugging a single group;
# the gate always covers every enabled group when it is unset.
#
# Profiles with the `userland` capability (both x86_64-clang and aarch64-clang)
# build libc.a alongside libk.a; kernel-only profiles build only libk.a, so
# the user-libc archive is audited whenever libc.a exists.  The libk.a itself
# comes from `lib` on a userland profile and from the kernel build on a
# kernel-only profile.
LIBC_API_AUDIT_PREREQ := $(if $(filter userland,$(PROFILE_CAPABILITIES)),lib,$(BUILD_DIR)/artifacts/kernel.elf)

.PHONY: test-libc-api-audit
test-libc-api-audit: $(LIBC_API_AUDIT_PREREQ)
	@echo "  [test-libc-api-audit] profile=$(PROFILE)"
	python3 $(OS01_ROOT)/scripts/audit_libc_api.py --audit \
	    --profile "$(PROFILE)" \
	    $(if $(strip $(LIBC_GROUPS)),--groups $(LIBC_GROUPS)) \
	    --include-dir $(OS01_ROOT)/libc/include \
	    $(if $(wildcard $(LIBC_BUILD_DIR)/lib/libc.a),--libc-archive $(LIBC_BUILD_DIR)/lib/libc.a) \
	    $(if $(wildcard $(LIBC_BUILD_DIR)/lib/libm.a),--libm-archive $(LIBC_BUILD_DIR)/lib/libm.a) \
	    --libk-archive $(LIBC_BUILD_DIR)/lib/libk.a

# ── libm instruction audit ──────────────────────────────────────────────
# The base-algebra math set must compute with integer bit operations
# only: no floating-point arithmetic, no FMA, no floating-point
# rounding, and no soft-float helper.  The host test proves the
# RESULTS against the host glibc and the guest case proves them inside
# the running system; this audit proves the METHOD, by reading the
# disassembly of the PUBLISHED archive.
#
# The profile decides the architecture: an archive of another
# architecture is a failure, not a warning.  The audit also refuses a
# missing symbol, an unparseable instruction and any forbidden
# floating-point instruction.
.PHONY: test-libm-asm
test-libm-asm: lib
	@echo "  [test-libm-asm] profile=$(PROFILE)"
	python3 $(OS01_ROOT)/scripts/audit_libm_asm.py \
	    --archive $(SYSROOT)/usr/lib/libm.a \
	    --profile "$(PROFILE)" \
	    --objdump "$(LLVM_OBJDUMP)"
