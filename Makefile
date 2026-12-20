ROOT_MAKEFILE := $(abspath $(lastword $(MAKEFILE_LIST)))
base := $(patsubst %/,%,$(dir $(ROOT_MAKEFILE)))

# Lightweight governance branch: skip product profile/component loading when
# every requested goal is a debt governance entry point.
_DEBT_GOALS := check-debt report-debt
_DEBT_ONLY := $(if $(MAKECMDGOALS),$(if $(filter-out $(_DEBT_GOALS),$(MAKECMDGOALS)),,1))
include $(base)/mk/debt.mk
ifneq ($(_DEBT_ONLY),1)

# D05: Do not export or expand Doom asset variables across recursive makes or early shells
unexport DOOM_IWAD DOOM_IWAD_SHA256 DOOM_IWAD_LICENSE DOOM_IWAD_SOURCE

# ── Profile selection ───────────────────────────────────────
# mk/project.mk selects PROFILE (default x86_64-clang), includes the
# profile (validated toolchain + host/run/link parameters), and defines
# require_capability / os01_submake / OS01_SUBMAKEFLAGS. The old ARCH
# dispatch, root toolchain.mk include and broad exports are gone: component
# Makefiles consume the profile directly (via OS01_PROFILE_FILE), never
# through implicit environment inheritance.
#
# The variant switches MUST be resolved before the profile include:
# project.mk derives IMAGE_VARIANT / USER_VARIANT from OS01_SYSTEST /
# OS01_NETTEST / INITTAB_FILE, and the whole dependency graph (image dirs,
# user build/artifact dirs) is keyed on those slugs.
# The aarch64 product has no framebuffer terminal: its inittab respawns
# the serial shell directly (user/sh.c as /bin/sh).
INITTAB_FILE ?= $(if $(filter aarch64-clang,$(PROFILE)),config/inittab.aarch64,config/inittab)
ifeq ($(OS01_SYSTEST),1)
INITTAB_FILE := config/inittab.systest
endif
ifeq ($(OS01_NETTEST),1)
INITTAB_FILE := config/inittab.nettest
endif
ifeq ($(OS01_USERSPACE_TEST),1)
INITTAB_FILE := config/inittab.testd
endif
ifeq ($(CAPACITY_TEST),1)
INITTAB_FILE := config/inittab.arch10-capacity
endif
# The kernel-selftest harness owns the serial console and parses the
# protocol-v1 trace line by line, so the selftest image must not put a
# login shell on that console: an unterminated shell prompt can swallow a
# "[TEST] ..." record line and make the run fail with "cases declared but
# never started".  The aarch64 selftest keeps its own inittab; the x86
# selftest gets a shell-free one.
ifeq ($(KERNEL_SELFTEST),1)
INITTAB_FILE := $(if $(filter aarch64-clang,$(PROFILE)),config/inittab.aarch64,config/inittab.selftest)
endif

include $(base)/mk/project.mk
# Test selection is resolved from generated metadata before any component or
# test rule is loaded, so unselected dependencies never enter the graph.
include $(OS01_ROOT)/mk/generated/test-scope.mk
include $(OS01_ROOT)/mk/tests/host-selection.mk
# Cross-component dependency graph (spec: mk/components/*.mk is the only
# place that wires components together). sysroot.mk is the single writer of
# the sysroot; runtime.mk owns compiler-runtime provider resolution and
# variant artifacts; kernel.mk owns the kernel artifact; uefi.mk owns the
# UEFI runtime adapter + EFI apps; image.mk owns the rootfs manifest and the
# disk images; run.mk owns the run/debug/test/validate/clean entry points.
include $(base)/mk/components/packages.mk
include $(base)/mk/components/sysroot.mk
include $(base)/mk/components/runtime.mk
include $(base)/mk/components/kernel.mk
include $(base)/mk/components/user.mk
include $(base)/mk/components/dropbear.mk
include $(base)/mk/components/ospkg.mk
include $(base)/mk/components/sqlite3.mk
include $(base)/mk/components/dte.mk
include $(base)/mk/components/uefi.mk
include $(base)/mk/components/image.mk

# ── Run parameters (profile-agnostic; shared by x86 and aarch64) ──
DISPLAY=gtk
MEMORY=512M
SMP ?= 2

# ── Log output target (serial | fb | both) ───────────────
LOG_TARGET ?= both
DEBUG      ?=
KERNEL_SELFTEST ?=
export KERNEL_SELFTEST

include $(base)/mk/components/run.mk
include $(base)/mk/tests/catalog.mk

# ── Default goal ──────────────────────────────────────────
# Bare `make` builds the default profile's disk image (the project-root
# disk.img compat copy of build/<profile>/image/disk.img).
.DEFAULT_GOAL := disk.img

# Non-rootfs profiles (e.g. aarch64-clang) cannot build a disk image — give
# the clean capability error instead of "No rule to make target 'disk.img'".
ifneq ($(filter rootfs,$(PROFILE_CAPABILITIES)),rootfs)
.PHONY: disk.img
disk.img:
	$(call require_capability,rootfs)
endif

# ── Libraries ───────────────────────────────────────────

# `lib` = the profile's sysroot libraries: stages kernel headers, libc/libk,
# mbedTLS and compat-libs, then publishes an immutable sysroot generation
# (the stamp's recipe in mk/components/sysroot.mk does the work). The
# sysroot.stamp prerequisite only exists for userland profiles, so on others
# this is a bare phony whose recipe fires the capability gate.
.PHONY: lib
lib: $(if $(filter userland,$(PROFILE_CAPABILITIES)),$(SYSROOT_STAMP))
	$(call require_capability,userland)

.PHONY: audit-test-overlap
audit-test-overlap:
	python3 qemutests/scenario_catalog.py --root $(base) --overlap-report

# ── Editor support: project-root sysroot for clangd ─────
# .clangd still resolves its include paths through the legacy project-root
# sysroot/ directory. The refactor publishes immutable sysroot generations
# under build/<profile>/sysroot-generations/ and re-points the
# build/<profile>/sysroot symlink; this phony rebuilds that generation (via
# the sysroot stamp) and exposes it at the root path as a symlink, so no
# header is ever installed twice — sysroot.mk remains the single writer.
# `make clean` already removes the root sysroot (mk/components/run.mk).
.PHONY: sysroot
sysroot: $(if $(filter userland,$(PROFILE_CAPABILITIES)),$(SYSROOT_STAMP))
	$(call require_capability,userland)
	@if [ -e "$(base)/sysroot" ] && [ ! -L "$(base)/sysroot" ]; then \
	  echo "ERROR: $(base)/sysroot exists as a real entry; refusing to replace it" >&2; \
	  exit 1; \
	fi
	@ln -sfn build/$(PROFILE)/sysroot $(base)/sysroot
	@echo '  [sysroot] $(base)/sysroot -> build/$(PROFILE)/sysroot'

# ── User programs ───────────────────────────────────────

# user = the profile's user ELFs plus the external package adapter
# artifacts (busybox/dropbear/sqlite3/dte; mk/components/*.mk), all built
# against the leased immutable sysroot generation. Only defined for
# userland-capable profiles; on others the recipe fires the capability gate.
.PHONY: user
user: $(if $(filter userland,$(PROFILE_CAPABILITIES)),$(USER_ARTIFACTS) $(USER_ARTIFACT_DIR)/busybox.elf $(USER_ARTIFACT_DIR)/dropbear.elf $(USER_ARTIFACT_DIR)/sqlite3.elf $(USER_ARTIFACT_DIR)/dte.elf)
	$(call require_capability,userland)

# ── Native host workstation viewer (WB-3) ───────────────
.PHONY: wm-viewer wm-viewer-headless
wm-viewer: $(if $(filter userland,$(PROFILE_CAPABILITIES)),$(PKG_STAMP_DIR)/lz4.stamp)
	@$(MAKE) -C tools/wm-viewer OS01_ROOT=$(base) PROFILE=$(PROFILE)

wm-viewer-headless: $(if $(filter userland,$(PROFILE_CAPABILITIES)),$(PKG_STAMP_DIR)/lz4.stamp)
	@$(MAKE) -C tools/wm-viewer OS01_ROOT=$(base) PROFILE=$(PROFILE) headless
endif
