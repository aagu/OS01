# ── Userland component contract ─────────────────────────────────
# Cross-component owner of every user ELF plus the external package
# adapter artifacts (spec: user.mk). Consumes the sysroot generation stamp
# published by sysroot.mk, builds the user programs against the leased
# immutable generation, publishes verified copies under
# $(USER_ARTIFACT_DIR) (= $(BUILD_DIR)/artifacts/user), and copies the
# materialized external BusyBox output beside them.
#
# Both artifact recipes ALWAYS run (FORCE): in ONE shell line they take the
# publish lock, resolve the $(SYSROOT) symlink to the immutable generation,
# create a generation read lease, release the lock, then consume the fixed
# absolute SYSROOT_GENERATION_DIR; a shell trap removes the lease on exit.
# When the published generation id differs from the one the previous build
# used (recorded in $(USER_BUILD_DIR)/.sysroot-generation), the user sub-make
# is forced with -B so stale objects are rebuilt against the new generation.
#
# Only profiles with the userland capability own these rules.

ifeq ($(filter userland,$(PROFILE_CAPABILITIES)),userland)

# ── User programs ────────────────────────────────────────────
include $(OS01_ROOT)/user/apps.mk
USER_ARTIFACTS := $(addprefix $(USER_ARTIFACT_DIR)/,$(addsuffix .elf,$(USER_PROGRAMS)))
# User runtime consumer link probe (monitor plan Task 5): built by the user
# sub-make from runtime/selftest/user_udivti3_link_probe.c and published
# beside the other user artifacts.  test-monitor-runtime consumes it.
USER_RUNTIME_PROBE := $(USER_ARTIFACT_DIR)/user_udivti3_link_probe.elf
USER_ASLR_B_EXEC_FIXTURE := $(if $(and $(filter 1,$(OS01_SYSTEST)),$(filter x86_64-unknown-none,$(RUNTIME_TARGET_user))),$(USER_ARTIFACT_DIR)/aslr_b_exec.elf)
USER_LINUX_SMOKE_FIXTURE := $(if $(and $(filter 1,$(OS01_SYSTEST)),$(filter x86_64-unknown-none,$(RUNTIME_TARGET_user))),$(USER_ARTIFACT_DIR)/linux_smoke.elf)
USER_PTLS_FIXTURES := $(if $(and $(filter 1,$(OS01_SYSTEST)),$(filter x86_64-unknown-none,$(RUNTIME_TARGET_user))),$(addprefix $(USER_ARTIFACT_DIR)/,ptls_exec.elf ptls_pie.elf ptls_plain.elf))
USER_INTERP_FIXTURES_COMMON := dyn_exec.elf dyn_link.elf dyn_link_export.elf dyn_link_missing.elf libt2.so dyn_link_baddyn.elf libbad_dyn.so dyn_libc.elf dyn_hole.elf libholes.so dyn_m1.elf libm1_0.so libm1_1.so libm1_2.so libm1_3.so libm1_4.so libm1_5.so libm1_6.so libm1_7.so libm1_8.so libm1_9.so dyn_m2.elf libm2_a.so libm2_b.so libm2_c.so dyn_m3.elf libm3_dep.so libm3_local.so libm3_global.so libm3_wrap.so libm3_bad.so dyn_m4.elf libm4_static.so libm4_dyn.so
USER_INTERP_FIXTURES_X86 := $(if $(filter x86_64-unknown-none,$(RUNTIME_TARGET_user)),dyn_link_gnuabi.elf)
USER_INTERP_FIXTURES := $(if $(and $(filter 1,$(OS01_SYSTEST)),$(filter x86_64-unknown-none aarch64-none-elf,$(RUNTIME_TARGET_user))),$(addprefix $(USER_ARTIFACT_DIR)/,$(USER_INTERP_FIXTURES_COMMON) $(USER_INTERP_FIXTURES_X86)))
# The interpreter RUNTIME ships in EVERY x86 image (2026-11-28: left
# its SYSTEST/DYNLIBC gate - dynamic mains benefit, static programs
# lose nothing).  OS01_USER_DYNLIBC survives only as the dynlibc
# IMAGE_VARIANT slug isolating the test scenario's image directory.
#
# The libc.so probe MUST NOT be a parse-time $(wildcard) here.  The
# sysroot generation is published by $(SYSROOT_STAMP) during the
# RECIPE phase, so a fresh build parses this file while the sysroot
# is still empty: the wildcard then misses and the runtime silently
# drops out of the artifact set, even though config/rootfs.mk still
# lists /lib/ld.so for every x86 image.  The staging copy later dies
# with "cp: cannot stat .../artifacts/user/ldso.elf" and the image
# build fails far from the cause.  The presence check therefore runs
# at recipe time (see the copy loop below): real builds always carry
# libc.so (install-libs publishes it ahead of the user build), and
# hand-rolled bare trees (test_user_build fixture) skip gracefully.
USER_INTERP_RUNTIME := $(if $(filter x86_64-unknown-none aarch64-none-elf,$(RUNTIME_TARGET_user)),$(addprefix $(USER_ARTIFACT_DIR)/,ldso.elf libc.so libm.so libgfx.so libwm.so libui.so libgui.so))

# One grouped rule (GNU make &:, runs once per invocation): under the
# generation lease the sub-make builds every program into $(USER_BUILD_DIR),
# then each program ELF is copied into the artifact dir and verified. The
# copy/verify lines are separate recipe lines (not part of the + shell), so a
# dry run (-n) never touches the artifacts.
$(USER_ARTIFACTS) $(USER_RUNTIME_PROBE) $(USER_ASLR_B_EXEC_FIXTURE) $(USER_LINUX_SMOKE_FIXTURE) $(USER_PTLS_FIXTURES) $(USER_INTERP_FIXTURES) $(USER_INTERP_RUNTIME)&: $(SYSROOT_STAMP) $(USER_RUNTIME_PREREQ) $(PKG_STAMP_DIR)/doomgeneric.stamp FORCE
	@mkdir -p $(dir $(firstword $(USER_ARTIFACTS))) $(USER_BUILD_DIR)
	@+$(SHELL) -ec '\
	  if [ -n "$(DRY_RUN)" ]; then \
	    if [ -f "$(SYSROOT)/usr/lib/libc.a" ] && [ -f "$(USER_RUNTIME_ARCHIVE)" ]; then \
	      $(call os01_submake_cmd,user,USER_RUNTIME_ARCHIVE="$(USER_RUNTIME_ARCHIVE)" DOOM_PKG_ROOT="$(PKG_PKG_ROOT)/doomgeneric/doomgeneric-dev" DOOM_SOURCE_STAMP="$(PKG_STAMP_DIR)/doomgeneric.stamp" all SYSROOT_GENERATION_DIR="$(SYSROOT)" $(OS01_SUBMAKE_ARGS)); \
	    else \
	      echo "  [dry-run] user programs: skipped — bare tree lacks the sysroot a real build would provide"; \
	    fi; \
	    exit 0; \
	  fi; \
	  $(call os01_acquire_publish_lock) \
	  gen=$$(readlink "$(SYSROOT)" 2>/dev/null) || gen=""; \
	  if [ -z "$$gen" ]; then echo "ERROR: sysroot symlink is missing ($(SYSROOT)) — cannot resolve an immutable generation"; exit 1; fi; \
	  genid=$${gen#sysroot-generations/}; \
	  lease="$(LEASES_DIR)/$${genid}.$$$$.user"; \
	  mkdir -p "$(LEASES_DIR)"; \
	  mkdir "$$lease"; \
	  rm -f "$(LOCK_DIR)/owner"; \
	  rmdir "$(LOCK_DIR)" 2>/dev/null || true; \
	  trap "rmdir \"$$lease\" 2>/dev/null || true" EXIT; \
	  $(call os01_submake_cmd,user,USER_RUNTIME_ARCHIVE="$(USER_RUNTIME_ARCHIVE)" DOOM_PKG_ROOT="$(PKG_PKG_ROOT)/doomgeneric/doomgeneric-dev" DOOM_SOURCE_STAMP="$(PKG_STAMP_DIR)/doomgeneric.stamp" all SYSROOT_GENERATION_DIR="$(SYSROOT)" $(OS01_SUBMAKE_ARGS)); \
	  for p in $(USER_PROGRAMS); do \
	    cmp -s "$(USER_BUILD_DIR)/$$p.elf" "$(USER_ARTIFACT_DIR)/$$p.elf" || cp "$(USER_BUILD_DIR)/$$p.elf" "$(USER_ARTIFACT_DIR)/$$p.elf"; \
	    test -f "$(USER_ARTIFACT_DIR)/$$p.elf" || { echo "ERROR: missing user artifact $$p.elf"; exit 1; }; \
	  done; \
	  cmp -s "$(USER_BUILD_DIR)/user_udivti3_link_probe.elf" "$(USER_RUNTIME_PROBE)" || cp "$(USER_BUILD_DIR)/user_udivti3_link_probe.elf" "$(USER_RUNTIME_PROBE)"; \
	  test -f "$(USER_RUNTIME_PROBE)" || { echo "ERROR: missing user runtime probe artifact $(USER_RUNTIME_PROBE)"; exit 1; }; \
	  if [ -n "$(USER_ASLR_B_EXEC_FIXTURE)" ]; then \
	    cmp -s "$(USER_BUILD_DIR)/aslr_b_exec.elf" "$(USER_ASLR_B_EXEC_FIXTURE)" || cp "$(USER_BUILD_DIR)/aslr_b_exec.elf" "$(USER_ASLR_B_EXEC_FIXTURE)"; \
	    test -f "$(USER_ASLR_B_EXEC_FIXTURE)" || { echo "ERROR: missing aslr_b_exec fixture $(USER_ASLR_B_EXEC_FIXTURE)"; exit 1; }; \
	  fi; \
	  if [ -n "$(USER_LINUX_SMOKE_FIXTURE)" ]; then \
	    cmp -s "$(USER_BUILD_DIR)/linux_smoke.elf" "$(USER_LINUX_SMOKE_FIXTURE)" || cp "$(USER_BUILD_DIR)/linux_smoke.elf" "$(USER_LINUX_SMOKE_FIXTURE)"; \
	    test -f "$(USER_LINUX_SMOKE_FIXTURE)" || { echo "ERROR: missing linux_smoke fixture $(USER_LINUX_SMOKE_FIXTURE)"; exit 1; }; \
	  fi; \
	  for f in $(USER_PTLS_FIXTURES); do \
	    cmp -s "$(USER_BUILD_DIR)/$$(basename $$f)" "$$f" || cp "$(USER_BUILD_DIR)/$$(basename $$f)" "$$f"; \
	    test -f "$$f" || { echo "ERROR: missing PT_TLS fixture $$f"; exit 1; }; \
	  done; \
	  for f in $(USER_INTERP_FIXTURES); do \
	    cmp -s "$(USER_BUILD_DIR)/$$(basename $$f)" "$$f" || cp "$(USER_BUILD_DIR)/$$(basename $$f)" "$$f"; \
	    test -f "$$f" || { echo "ERROR: missing PT_INTERP fixture $$f"; exit 1; }; \
	  done; \
	  if [ -f "$(SYSROOT)/usr/lib/libc.so" ]; then \
	    for f in $(USER_INTERP_RUNTIME); do \
	      cmp -s "$(USER_BUILD_DIR)/$$(basename $$f)" "$$f" || cp "$(USER_BUILD_DIR)/$$(basename $$f)" "$$f"; \
	      test -f "$$f" || { echo "ERROR: missing PT_INTERP runtime $$f"; exit 1; }; \
	    done; \
	  else \
	    echo "  [user] sysroot carries no libc.so - the interpreter runtime is skipped"; \
	  fi; \
	  test -f "$(PKG_PKG_ROOT)/doomgeneric/doomgeneric-dev/usr/lib/libdoom-engine.a" || { \
	    echo "ERROR: missing the materialized doom engine archive"; \
	    echo "       Expected: $(PKG_PKG_ROOT)/doomgeneric/doomgeneric-dev/usr/lib/libdoom-engine.a"; \
	    exit 1; }; \
	'

# ── External BusyBox artifact ────────────────────────────────
# BusyBox is built by the locked external recipe in os01-packages and
# materialized under $(PKG_PKG_ROOT)/busybox/busybox. There is no local
# thirdpart build path: a missing materialized binary is a hard error.
$(USER_ARTIFACT_DIR)/busybox.elf: $(PKG_STAMP_DIR)/busybox.stamp $(SYSROOT_STAMP)
	@mkdir -p $(dir $@)
	@src="$(PKG_PKG_ROOT)/busybox/busybox/bin/busybox"; \
	test -f "$$src" || { echo "ERROR: missing materialized busybox binary $$src" >&2; exit 1; }; \
	cmp -s "$$src" "$@" || cp "$$src" "$@"; \
	chmod 0755 "$@"

.PHONY: print-debt-user-sources
print-debt-user-sources:
	@$(call os01_submake_cmd,user,-s --no-print-directory print-debt-user-sources $(OS01_SUBMAKE_ARGS))
	@for s in $(sort $(addprefix ospkg/,$(OSPKG_SRCS))); do printf 'source\t%s\n' "$$s"; done

endif
