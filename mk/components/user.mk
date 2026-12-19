# ── Userland component contract ─────────────────────────────────
# Cross-component owner of every user ELF plus the BusyBox adapter
# (spec: user.mk). Consumes the sysroot generation stamp published by
# sysroot.mk, builds the user programs and BusyBox against the leased
# immutable generation, and publishes verified copies under
# $(USER_ARTIFACT_DIR) (= $(BUILD_DIR)/artifacts/user).
#
# Both artifact recipes ALWAYS run (FORCE): in ONE shell line they take the
# publish lock, resolve the $(SYSROOT) symlink to the immutable generation,
# create a generation read lease, release the lock, then consume the fixed
# absolute SYSROOT_GENERATION_DIR; a shell trap removes the lease on exit.
# When the published generation id differs from the one the previous build
# used (recorded in $(USER_BUILD_DIR)/.sysroot-generation), the user sub-make
# is forced with -B so stale objects are rebuilt against the new generation.
# The BusyBox adapter is digest-gated: it rebuilds only when the source
# worktree, config, overlay, toolchain identity or generation id changed.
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
USER_PTLS_FIXTURES := $(if $(and $(filter 1,$(OS01_SYSTEST)),$(filter x86_64-unknown-none,$(RUNTIME_TARGET_user))),$(addprefix $(USER_ARTIFACT_DIR)/,ptls_exec.elf ptls_pie.elf ptls_plain.elf))
USER_INTERP_FIXTURES_COMMON := dyn_exec.elf dyn_link.elf dyn_link_export.elf dyn_link_missing.elf libt2.so dyn_link_baddyn.elf libbad_dyn.so dyn_libc.elf dyn_hole.elf libholes.so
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
USER_INTERP_RUNTIME := $(if $(filter x86_64-unknown-none aarch64-none-elf,$(RUNTIME_TARGET_user)),$(addprefix $(USER_ARTIFACT_DIR)/,ldso.elf libc.so libm.so libgfx.so libwm.so libgui.so))

# One grouped rule (GNU make &:, runs once per invocation): under the
# generation lease the sub-make builds every program into $(USER_BUILD_DIR),
# then each program ELF is copied into the artifact dir and verified. The
# copy/verify lines are separate recipe lines (not part of the + shell), so a
# dry run (-n) never touches the artifacts.
$(USER_ARTIFACTS) $(USER_RUNTIME_PROBE) $(USER_ASLR_B_EXEC_FIXTURE) $(USER_PTLS_FIXTURES) $(USER_INTERP_FIXTURES) $(USER_INTERP_RUNTIME)&: $(SYSROOT_STAMP) $(USER_RUNTIME_PREREQ) $(PKG_STAMP_DIR)/doomgeneric.stamp FORCE
	@mkdir -p $(dir $(firstword $(USER_ARTIFACTS))) $(USER_BUILD_DIR)
	@+$(SHELL) -ec '\
	  if [ -n "$(DRY_RUN)" ]; then \
	    if [ -f "$(SYSROOT)/usr/lib/libc.a" ]; then \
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

# ── BusyBox adapter ───────────────────────────────────────────
# Never writes thirdpart/busybox-1.36.1/. The manifest records the source
# path and expected revision; the input digest covers the ACTUAL worktree
# (so local uncommitted modifications invalidate the adapter even though the
# git revision is unchanged), config/busybox.config.in, the manifest, all
# tracked overlay files, libc/arch/$(BUSYBOX_ARCH_DIR)/crt0.S (the startup
# object comes from the sysroot, so a source-only crt0 change must force a
# relink) + libc/arch/$(BUSYBOX_ARCH_DIR)/user.ld (the link consumes the
# linker script), the toolchain identity and the CURRENT generation id (the
# .config embeds the generation paths). The digest is written to $(BUILD_DIR)/receipts/busybox.input.digest
# and compared with $(BUILD_DIR)/receipts/busybox.stamp.receipt; only a
# difference (or a missing private binary) triggers a re-copy + rebuild. The
# private copy lives in $(BUILD_DIR)/thirdparty/busybox; the tracked overlay
# is applied there (applets/Kbuild.src only — crt0.o comes from the sysroot
# and the sigreturn trampoline is a libc.a member) and .config is generated
# from config/busybox.config.in with the generation paths. The relative
# -I../../libc/include -I../../kernel/include flags in the config template
# are dropped (the generation usr/include is a superset of both, and the
# relative paths would point at nothing at this build depth) and the linker
# script placeholder is made absolute against $(OS01_ROOT). The native
# busybox Make is invoked under the controlled environment (env -i
# with the whitelisted MAKEFLAGS), same as every other sub-make, so ambient
# CFLAGS/LDFLAGS/CPPFLAGS cannot contaminate the third-party build. Depends
# on $(SYSROOT_STAMP), which transitively includes the compat-libs stamp:
# BusyBox never creates libm.a / librt.a itself.

# The BusyBox adapter covers every userland-capable profile (2026-11-21,
# aarch64 enablement): the linker plumbing (crt0.o from the profile sysroot,
# the sigreturn trampoline as a libc.a member) and the applet set follow
# $(RUNTIME_TARGET_user). The per-arch startup source and linker script live
# in libc/arch/<arch>/ (installed by libc install-libs); the overlay's
# Kbuild.src is arch-neutral.
#
# aarch64 quirks (2026-11-21):
# - busybox's native Makefile invokes $(LD) directly for the intermediate
#   `ld -r` links and drives the final link through $(CC) (scripts/trylink).
#   With clang targeting aarch64 both roles would fall back to the HOST GNU
#   ld, which has no aarch64 emulation (the x86_64 build only works because
#   the host ld accepts elf_x86_64) — pin the LLVM linker through the
#   clang driver.
# - the clang driver's default compiler-rt builtins path for
#   aarch64-none-elf does not exist on the host; -nostdlib suppresses the
#   implicit runtime injection (crt0.o and -lc stay explicit in the config
#   template).
# - busybox's libbb.h fixes the pagesize only for x86/32-bit-ARM and would
#   otherwise call getpagesize(), which the OS01 libc does not provide;
#   OS01 EL0 uses a fixed 4K granule, so pin BB_ARCH_FIXED_PAGESIZE=4096.
BUSYBOX_ARCH_DIR := $(if $(filter aarch64-none-elf,$(RUNTIME_TARGET_user)),aarch64,x86_64)
BUSYBOX_A64      := $(filter aarch64-none-elf,$(RUNTIME_TARGET_user))
BUSYBOX_LINK     := $(TARGET_CCLD) -fuse-ld=lld
BUSYBOX_LINKSCRIPT := $(OS01_ROOT)/libc/arch/$(BUSYBOX_ARCH_DIR)/user-pie.ld
BUSYBOX_SED_A64  := $(if $(BUSYBOX_A64),-e "s|-fstack-protector-strong|-fstack-protector-strong -fPIE -DBB_ARCH_FIXED_PAGESIZE=4096|" -e "s|CONFIG_EXTRA_LDFLAGS=.*|CONFIG_EXTRA_LDFLAGS=\"\"|" -e "s|CONFIG_EXTRA_LDLIBS=.*|CONFIG_EXTRA_LDLIBS=\"c\"|")
BUSYBOX_SED_X86  := $(if $(BUSYBOX_A64),,-e "s|-fstack-protector-strong|-fstack-protector-strong -fPIE -mcmodel=small|" -e "s|CONFIG_EXTRA_LDFLAGS=.*|CONFIG_EXTRA_LDFLAGS=\"\"|" -e "s|CONFIG_EXTRA_LDLIBS=.*|CONFIG_EXTRA_LDLIBS=\"c\"|")
BUSYBOX_MAKE_EXTRA := CFLAGS_busybox="-static-pie -Wl,-pie -Wl,-Bstatic -nostdlib -L$$genabs/usr/lib $$genabs/usr/lib/crt0.o -Wl,--no-dynamic-linker -Wl,-z,max-page-size=4096 -Wl,-z,text -Wl,-z,norelro -Wl,--pack-dyn-relocs=none -Wl,--gc-sections -Wl,-T,$(BUSYBOX_LINKSCRIPT)"
ifneq ($(strip $(RUNTIME_TARGET_user)),)

BUSYBOX_MANIFEST  := $(OS01_ROOT)/thirdpart/busybox.manifest
BUSYBOX_PRIVATE   := $(BUILD_DIR)/thirdparty/busybox
BUSYBOX_RECEIPT   := $(BUILD_DIR)/receipts/busybox.stamp.receipt
BUSYBOX_INPUT_DG  := $(BUILD_DIR)/receipts/busybox.input.digest
BUSYBOX_OVERLAY   := $(OS01_ROOT)/config/busybox.overlay

$(USER_ARTIFACT_DIR)/busybox.elf: $(SYSROOT_STAMP) FORCE
	@mkdir -p $(dir $@) $(BUILD_DIR)/receipts $(BUILD_DIR)/thirdparty
	@+$(SHELL) -ec '\
	  if [ -n "$(DRY_RUN)" ]; then \
	    echo "  [busybox] dry-run: not rebuilding"; \
	    exit 0; \
	  fi; \
	  $(call os01_acquire_publish_lock) \
	  gen=$$(readlink "$(SYSROOT)" 2>/dev/null) || gen=""; \
	  if [ -z "$$gen" ]; then echo "ERROR: sysroot symlink is missing ($(SYSROOT)) — cannot resolve an immutable generation"; exit 1; fi; \
	  genid=$${gen#sysroot-generations/}; \
	  genabs="$(BUILD_DIR)/$$gen"; \
	  lease="$(LEASES_DIR)/$${genid}.$$$$.busybox"; \
	  mkdir -p "$(LEASES_DIR)"; \
	  mkdir "$$lease"; \
	  rm -f "$(LOCK_DIR)/owner"; \
	  rmdir "$(LOCK_DIR)" 2>/dev/null || true; \
	  trap "rmdir \"$$lease\" 2>/dev/null || true" EXIT; \
	  test -f "$(OS01_ROOT)/thirdpart/busybox-1.36.1/Makefile" || { \
	    echo "ERROR: busybox submodule not initialized"; \
	    echo "Run: git submodule update --init"; exit 1; }; \
	  if [ -n "$(DRY_RUN)" ]; then \
	    echo "  [busybox] dry-run: not rebuilding"; \
	  else \
	    digest=$$( { cd "$(OS01_ROOT)" && \
	      find thirdpart/busybox-1.36.1 -type f -exec sha256sum {} + 2>/dev/null | sort; \
	      sha256sum config/busybox.config.in thirdpart/busybox.manifest; \
	      find config/busybox.overlay -type f -exec sha256sum {} + 2>/dev/null | sort; \
	      sha256sum libc/arch/$(BUSYBOX_ARCH_DIR)/crt0.S $(patsubst $(OS01_ROOT)/%,%,$(BUSYBOX_LINKSCRIPT)) mk/components/user.mk; \
	      printf "toolchain: %s\n" "$$($(CLANG) --version 2>/dev/null | head -1)"; \
	      printf "pie_adapter: %s | %s\n" "$(BUSYBOX_ARCH_DIR)" "$(BUSYBOX_LINKSCRIPT)"; \
	      printf "sysroot generation: %s\n" "$$gen"; \
	    } | sha256sum | cut -d" " -f1 ); \
	    old=""; \
	    if [ -f "$(BUSYBOX_RECEIPT)" ]; then old=$$(cat "$(BUSYBOX_RECEIPT)"); fi; \
	    if [ "$$digest" = "$$old" ] && [ -f "$(BUSYBOX_PRIVATE)/busybox" ]; then \
	      echo "  [busybox] config unchanged, checking incremental build"; \
	      if [ -f "$$genabs/usr/lib/libc.a" ] && [ "$$genabs/usr/lib/libc.a" -nt "$(BUSYBOX_PRIVATE)/busybox" ]; then \
	        rm -f "$(BUSYBOX_PRIVATE)/busybox_unstripped" "$(BUSYBOX_PRIVATE)/busybox"; \
	      fi; \
	      env -i PATH="$(PATH)" HOME="$(HOME)" TMPDIR="$(TMPDIR)" \
	        MAKEFLAGS="$(OS01_SUBMAKEFLAGS)" SKIP_STRIP=y $(MAKE) MAKEOVERRIDES= \
	        -C "$(BUSYBOX_PRIVATE)" CC="$(BUSYBOX_LINK)" LD="$(BUSYBOX_LINK)" $(BUSYBOX_MAKE_EXTRA); \
	    else \
	      echo "  [busybox] config changed or unbuilt, rebuilding in $(BUSYBOX_PRIVATE)"; \
	      printf "%s\n" "$$digest" > "$(BUSYBOX_INPUT_DG)"; \
	      rm -rf "$(BUSYBOX_PRIVATE)"; \
	      cp -a "$(OS01_ROOT)/thirdpart/busybox-1.36.1" "$(BUSYBOX_PRIVATE)"; \
	      [ -f "$(BUSYBOX_PRIVATE)/Makefile" ] || { echo "ERROR: private busybox copy incomplete"; exit 1; }; \
	      cp "$(BUSYBOX_OVERLAY)/applets/Kbuild.src" "$(BUSYBOX_PRIVATE)/applets/Kbuild.src"; \
	      sed -e "s|@TARGET_INCLUDEDIR@|$$genabs/usr/include|g" \
	          -e "s|@TARGET_LIBDIR@|$$genabs/usr/lib|g" \
	          -e "s|@TARGET_LINKERSCRIPT@|$(BUSYBOX_LINKSCRIPT)|g" \
	          -e "s|@CLANG_RESOURCE_DIR@|$(CLANG_RESOURCE_DIR)|g" \
	          -e "s|-I../../libc/include -I../../kernel/include ||" \
	          $(BUSYBOX_SED_A64) $(BUSYBOX_SED_X86) \
	          "$(OS01_ROOT)/config/busybox.config.in" > "$(BUSYBOX_PRIVATE)/.config"; \
	      env -i PATH="$(PATH)" HOME="$(HOME)" TMPDIR="$(TMPDIR)" \
	        MAKEFLAGS="$(OS01_SUBMAKEFLAGS)" SKIP_STRIP=y $(MAKE) MAKEOVERRIDES= \
	        -C "$(BUSYBOX_PRIVATE)" silentoldconfig CC="$(BUSYBOX_LINK)" LD="$(BUSYBOX_LINK)" 2>/dev/null || \
	      yes "" | env -i PATH="$(PATH)" HOME="$(HOME)" TMPDIR="$(TMPDIR)" \
	        MAKEFLAGS="$(OS01_SUBMAKEFLAGS)" SKIP_STRIP=y $(MAKE) MAKEOVERRIDES= \
	        -C "$(BUSYBOX_PRIVATE)" oldconfig CC="$(BUSYBOX_LINK)" LD="$(BUSYBOX_LINK)"; \
	      env -i PATH="$(PATH)" HOME="$(HOME)" TMPDIR="$(TMPDIR)" \
	        MAKEFLAGS="$(OS01_SUBMAKEFLAGS)" SKIP_STRIP=y $(MAKE) MAKEOVERRIDES= \
	        -C "$(BUSYBOX_PRIVATE)" CC="$(BUSYBOX_LINK)" LD="$(BUSYBOX_LINK)" $(BUSYBOX_MAKE_EXTRA); \
	      [ -f "$(BUSYBOX_PRIVATE)/busybox" ] || { echo "ERROR: busybox build produced no binary"; exit 1; }; \
	      printf "%s\n" "$$digest" > "$(BUSYBOX_RECEIPT)"; \
	    fi; \
	    cmp -s "$(BUSYBOX_PRIVATE)/busybox" "$(USER_ARTIFACT_DIR)/busybox.elf" || cp "$(BUSYBOX_PRIVATE)/busybox" "$(USER_ARTIFACT_DIR)/busybox.elf"; \
	    test -f "$(USER_ARTIFACT_DIR)/busybox.elf"; \
	  fi; \
'

endif # RUNTIME_TARGET_user set (BusyBox adapter covers every userland profile)

endif
