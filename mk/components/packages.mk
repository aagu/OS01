# ── Package build helpers (ospkg v2) ────────────────────────────
# Minimal target SDK export for the package recipe repository.  The SDK is
# deliberately built from the kernel-headers + libc staging trees only; no
# GUI/third-party stage is a prerequisite or is consulted.

SDK_ARCH_DIR := $(if $(filter aarch64%,$(TARGET_TRIPLE)),aarch64,x86_64)
SDK_LINKSCRIPT_SRC := $(OS01_ROOT)/libc/arch/$(SDK_ARCH_DIR)/user-pie.ld
SDK_OUT_DIR ?= $(BUILD_DIR)/pkg/sdk
SDK_JSON := $(SDK_OUT_DIR)/sdk.json
SDK_ARCHIVE := $(SDK_OUT_DIR)/sdk.tar
SDK_INSTALL_STAMPS ?= $(BUILD_DIR)/stamps/kernel-headers-install.stamp $(BUILD_DIR)/stamps/libc-install.stamp

# ── Lock / plan explain (metadata only; never downloads or builds) ───────
# PKG_FIXTURES selects the self-contained test fixture (lock, image-set roots,
# local snapshot objects and cache).  Without it the production lock and
# config/image-sets are used.
PKG_FIXTURES ?=
PKG_LOCK ?= $(if $(strip $(PKG_FIXTURES)),$(PKG_FIXTURES)/config/packages.lock,$(OS01_ROOT)/config/packages.lock)
PKG_IMAGE_SET_DIR ?= $(if $(strip $(PKG_FIXTURES)),$(PKG_FIXTURES)/config/image-sets,$(OS01_ROOT)/config/image-sets)
PKG_CACHE ?= $(if $(strip $(PKG_FIXTURES)),$(PKG_FIXTURES)/cache,)
GOAL ?= image
# IMAGE_SET is resolved in mk/project.mk before the profile include so the
# image layout, inittab template and suite -> set mapping agree everywhere.
# Keep a standalone fallback for component makefiles that skip project.mk.
ifeq ($(origin IMAGE_SET),undefined)
ifeq ($(origin IMAGE_SET_DEFAULT),undefined)
IMAGE_SET_DEFAULT := base
endif
IMAGE_SET := $(IMAGE_SET_DEFAULT)
endif
EXTRA_PKGS ?=
PKG_SOURCES_DIR ?= $(OS01_PKG_SOURCES)
PKG_SOURCE_DIR ?= $(OS01_PKG_SOURCE_DIR)
PKG_ARCH_DIR := $(SDK_ARCH_DIR)
PKG_TARGET_PLATFORM := $(if $(filter aarch64%,$(TARGET_TRIPLE)),$(if $(AARCH64_PLATFORM),$(AARCH64_PLATFORM),qemu-virt),x86_64-uefi)
PKG_TARGET_ABI := $(RUNTIME_ABI_user)
PKG_NATIVE_RECIPES_DIR ?= $(OS01_ROOT)/config/packages
PKG_EXTERNAL_CONFIG ?= $(OS01_ROOT)/config/packages/external.json
PKG_PRODUCTION_SET_DIR ?= $(OS01_ROOT)/config/image-sets
# Native recipes read these version-controlled config files through
# source/config/... tokens; they are package content, so a change must
# rebuild the local v2 repo stamp and recompose the image.
PKG_NATIVE_SOURCE_FILES := $(OS01_ROOT)/config/passwd $(OS01_ROOT)/config/profile $(OS01_ROOT)/config/ospkg/repo.conf $(OS01_ROOT)/config/bugreport.conf
PKG_V2_CONFIG_FILES := $(wildcard $(PKG_NATIVE_RECIPES_DIR)/*/recipe.json) $(PKG_EXTERNAL_CONFIG) $(wildcard $(PKG_PRODUCTION_SET_DIR)/*.json) $(PKG_NATIVE_SOURCE_FILES)

# Convert tools/pkg/native.py prereqs tokens into concrete Make prerequisites.
pkg_map_prereq = $(if $(filter @prereq-error,$(1)),__pkg_prereq_error__,$(if $(filter @stamp:sysroot,$(1)),$(SYSROOT_STAMP),$(if $(filter @stamp:doom-notice,$(1)),$(BUILD_DIR)/doom-notice/.doom_notice.stamp,$(if $(filter @stamp:doom-assets,$(1)),$(BUILD_DIR)/doom-assets/.doom_assets.stamp,$(if $(filter @stamp:%,$(1)),$(PKG_STAMP_DIR)/$(patsubst @stamp:%,%,$(1)).stamp,$(1))))))
pkg_map_prereqs = $(foreach t,$(1),$(call pkg_map_prereq,$(t)))
define pkg_v2_prereqs_shell
$(shell $(HOST_PYTHON3) "$(OS01_ROOT)/tools/pkg/native.py" prereqs --recipes-dir "$(PKG_NATIVE_RECIPES_DIR)" --external-config "$(PKG_EXTERNAL_CONFIG)" --set-dir "$(PKG_PRODUCTION_SET_DIR)" --set "$(IMAGE_SET)" --arch "$(PKG_ARCH_DIR)" --artifact-dir "$(USER_ARTIFACT_DIR)" --sysroot "$(SYSROOT)" --source-root "$(OS01_ROOT)" --build-dir "$(BUILD_DIR)")
endef

# The build-contract fixture profile aliases x86_64-clang's lock target.
PKG_LOCK_TARGET := $(if $(filter x86_64-clang-fixture,$(PROFILE)),x86_64-clang,$(PROFILE))

# Per-package source mode from config/packages.lock.  An unreadable or
# malformed lock leaves these empty and userland components raise an explicit
# error rather than falling back to legacy inputs.
PKG_SQLITE3_SOURCE := $(shell $(HOST_PYTHON3) "$(OS01_ROOT)/tools/pkg/lock_query.py" --lock "$(PKG_LOCK)" --target "$(PKG_LOCK_TARGET)" --package sqlite3 --field source 2>/dev/null)
PKG_DTE_SOURCE := $(shell $(HOST_PYTHON3) "$(OS01_ROOT)/tools/pkg/lock_query.py" --lock "$(PKG_LOCK)" --target "$(PKG_LOCK_TARGET)" --package dte --field source 2>/dev/null)

.PHONY: pkg-explain
pkg-explain:
	@python3 "$(OS01_ROOT)/tools/pkg/plan.py" --explain \
	  --profile "$(PKG_LOCK_TARGET)" \
	  --lock "$(PKG_LOCK)" \
	  --set-dir "$(PKG_IMAGE_SET_DIR)" \
	  --set "$(IMAGE_SET)" \
	  --goal "$(GOAL)" \
	  $(if $(strip $(EXTRA_PKGS)),--extra-pkgs "$(EXTRA_PKGS)",) \
	  $(if $(strip $(PKG_FIXTURES)),--snapshot-store "$(PKG_FIXTURES)",) \
	  $(if $(strip $(PKG_CACHE)),--cache "$(PKG_CACHE)",) \
	  $(if $(strip $(PACKAGES_DIR)),--packages-dir "$(PACKAGES_DIR)",) \
	  $(if $(filter 1,$(OFFLINE)),--offline,) \
	  $(if $(strip $(PKG_VARIANT)),--variant "$(PKG_VARIANT)",) \
	  $(if $(strip $(PKG_MODE)),--mode "$(PKG_MODE)",) \
	  $(if $(strip $(PKG_SDK_SHA256)),--sdk-sha256 "$(PKG_SDK_SHA256)",)

# ── Minimal target SDK (file target; pkg-sdk is the user-facing alias) ───
$(SDK_JSON): $(if $(filter userland,$(PROFILE_CAPABILITIES)),$(SDK_INSTALL_STAMPS) $(SDK_LINKSCRIPT_SRC)) $(OS01_ROOT)/tools/pkg/sdk.py $(OS01_ROOT)/tools/pkg/user-dynamic.mk $(OS01_ROOT)/mk/components/packages.mk
	$(call require_capability,userland)
	@mkdir -p "$(SDK_OUT_DIR)"
	@python3 "$(OS01_ROOT)/tools/pkg/sdk.py" \
	  --profile "$(PROFILE)" --build-dir "$(BUILD_DIR)" \
	  --staging-dir "$(STAGING_DIR)" --out-dir "$(SDK_OUT_DIR)" \
	  --target "$(RUNTIME_TARGET_user)" --abi "$(RUNTIME_ABI_user)" \
	  --toolchain "$(CLANG_ID)" --linker-script-src "$(SDK_LINKSCRIPT_SRC)"

.PHONY: pkg-sdk
pkg-sdk: $(if $(filter userland,$(PROFILE_CAPABILITIES)),$(SDK_JSON))
	$(call require_capability,userland)
	@echo "  [pkg-sdk] manifest $(SDK_JSON)"

# ── External package materialization (lock-driven cache + stage tree) ────
PKG_PKG_ROOT := $(BUILD_DIR)/pkg/packages
PKG_STAMP_DIR := $(BUILD_DIR)/pkg/stamps

ifeq ($(filter userland,$(PROFILE_CAPABILITIES)),userland)
# Generic lock-driven materialization stamp for any external package/output.
# A prebuilt candidate tree downloaded by the trusted release workflow
# (build/<profile>/p-candidates) is consumed without a P checkout; source
# builds require an explicit PACKAGES_DIR.
# Only depend on $(SDK_JSON) when building external packages from local source
# (PACKAGES_DIR set).  Consuming prebuilt objects from local cache or GCS
# pkg-cache verifies each output's locked SHA-256 directly and stays immune to
# non-ABI-breaking libc/header edits in the working tree.
PKG_STAMP_SDK_DEP := $(if $(strip $(PACKAGES_DIR)),$(SDK_JSON),)

.PHONY: pkg-freetype
pkg-freetype: $(if $(filter userland,$(PROFILE_CAPABILITIES)),$(PKG_STAMP_DIR)/freetype.stamp)

$(PKG_STAMP_DIR)/%.stamp: $(PKG_LOCK) $(OS01_ROOT)/tools/pkg/materialize.py $(OS01_ROOT)/tools/pkg/plan.py $(OS01_ROOT)/tools/pkg/cache.py $(PKG_STAMP_SDK_DEP)
	@mkdir -p "$(PKG_STAMP_DIR)"
	$(if $(strip $(PACKAGES_DIR)),@echo "  [pkg] PACKAGES_DIR=$(PACKAGES_DIR) active (local source override; forbidden in CI releases)",)
	@python3 "$(OS01_ROOT)/tools/pkg/materialize.py" \
	  --profile "$(PKG_LOCK_TARGET)" --lock "$(PKG_LOCK)" \
	  --package "$*" --stage-dir "$(PKG_PKG_ROOT)/$*" \
	  $(if $(strip $(PACKAGES_DIR)),--sdk-json "$(SDK_JSON)",) \
	  $(if $(wildcard $(BUILD_DIR)/p-candidates),--candidate-dir "$(BUILD_DIR)/p-candidates",) \
	  $(if $(strip $(PKG_CACHE)),--cache "$(PKG_CACHE)",) \
	  $(if $(strip $(PACKAGES_DIR)),--packages-dir "$(PACKAGES_DIR)",) \
	  $(if $(strip $(PKG_SOURCES_DIR)),--sources-dir "$(PKG_SOURCES_DIR)",) \
	  $(if $(strip $(PKG_SOURCE_DIR)),--source-dir "$(PKG_SOURCE_DIR)",) \
	  $(if $(filter 1,$(OFFLINE)),--offline,)
	@touch $@

# Re-run materialization if a local candidate manifest changes.
$(PKG_STAMP_DIR)/freetype.stamp: $(wildcard $(BUILD_DIR)/p-candidates/freetype/candidate.json)
endif

.PHONY: pkg-lock-sync
pkg-lock-sync:
	@python3 "$(OS01_ROOT)/tools/pkg/lock_sync.py" \
	  --lock "$(PKG_LOCK)" \
	  --policy "$(OS01_ROOT)/config/ospkg/release-policy.json" \
	  $(if $(strip $(PKGS)),--packages "$(PKGS)",) \
	  $(if $(filter 1,$(SYNC_SDK)),--sync-sdk,) \
	  $(if $(filter 1,$(DRY_RUN)),--dry-run,)

PKG_PREFLIGHT_PROFILES ?= x86_64-clang,aarch64-clang
RESOLVED_LOCK ?=

.PHONY: pkg-preflight
pkg-preflight:
	@python3 "$(OS01_ROOT)/tools/pkg/auto_bump_revision.py" preflight \
	  --lock "$(PKG_LOCK)" \
	  --external-config "$(PKG_EXTERNAL_CONFIG)" \
	  --recipes-dir "$(PKG_NATIVE_RECIPES_DIR)" \
	  --set-dir "$(PKG_PRODUCTION_SET_DIR)" \
	  --profiles "$(PKG_PREFLIGHT_PROFILES)" \
	  --policy "$(OS01_ROOT)/config/ospkg/release-policy.json" \
	  $(if $(strip $(RESOLVED_LOCK)),--resolved-lock "$(RESOLVED_LOCK)",) \
	  $(if $(filter 1,$(STRICT_CI)),--strict-ci,) \
	  $(if $(filter 1,$(OFFLINE)),--offline,)
