# ── Doom engine archive (external doomgeneric package) ───────────
#
# The engine sources, patched headers, normal and diagnostic archives, and
# provenance notice are built by the locked external doomgeneric recipe in
# the package repository and materialized under
#   <profile-build>/pkg/packages/doomgeneric/doomgeneric-dev/
# The user build consumes those files directly; it never copies or patches
# the legacy thirdpart tree and never compiles an engine archive locally.
#
# The root build materializes $(DOOM_SOURCE_STAMP) before entering the user
# sub-make.  A missing stage is a HARD error (no implicit fallback).

ifeq ($(filter userland,$(PROFILE_CAPABILITIES)),userland)

# user/Makefile overrides BUILD_DIR to USER_BUILD_DIR, so derive the profile
# build root from the profile selectors instead of $(BUILD_DIR).
DOOM_PROFILE_BUILD_DIR ?= $(if $(AARCH64_BUILD_ROOT),$(AARCH64_BUILD_ROOT),$(OS01_ROOT)/build/$(PROFILE))
DOOM_PKG_ROOT ?= $(DOOM_PROFILE_BUILD_DIR)/pkg/packages/doomgeneric/doomgeneric-dev
DOOM_SOURCE_STAMP ?= $(DOOM_PROFILE_BUILD_DIR)/pkg/stamps/doomgeneric.stamp

# The patched upstream tree shipped in the package stage (contains the
# doomgeneric/ subdirectory the adapters include from).
DOOM_PRIVATE_DIR ?= $(DOOM_PKG_ROOT)/usr/src

DOOM_DIAG := $(if $(filter 1,$(DOOM_TEST))$(filter doom-diag,$(USER_VARIANT)),1,)
DOOM_ARCHIVE ?= $(DOOM_PKG_ROOT)/usr/lib/$(if $(DOOM_DIAG),libdoom-engine-diag.a,libdoom-engine.a)

DOOM_ENGINE_DIR := $(USER_BUILD_DIR)/obj/doom-engine
DOOM_OBJ_DIR := $(DOOM_ENGINE_DIR)/obj

$(DOOM_SOURCE_STAMP):
	@test -f "$@" || { \
	  echo "ERROR: external doomgeneric is not materialized ($@)" >&2; \
	  echo "       Run the root build with the locked package cache or PACKAGES_DIR" >&2; \
	  exit 1; }

$(DOOM_ARCHIVE): | $(DOOM_SOURCE_STAMP)
	@test -f "$@" || { \
	  echo "ERROR: missing doom engine archive $@ (run the root build to materialize the locked doomgeneric package)" >&2; \
	  exit 1; }
	@test -f "$(DOOM_PRIVATE_DIR)/doomgeneric/doomgeneric.h" || { \
	  echo "ERROR: missing doomgeneric sources in $(DOOM_PRIVATE_DIR)" >&2; \
	  exit 1; }

.PHONY: doom-engine-archive
doom-engine-archive: $(DOOM_ARCHIVE)
	@test -f "$(DOOM_SOURCE_STAMP)" || { \
	  echo "ERROR: external doomgeneric is not materialized ($(DOOM_SOURCE_STAMP))" >&2; \
	  exit 1; }

endif
