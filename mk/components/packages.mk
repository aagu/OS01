# ── Package build helpers (ospkg v2) ────────────────────────────
# Minimal target SDK export for the package recipe repository.  The SDK is
# deliberately built from the kernel-headers + libc staging trees only; no
# GUI/third-party stage is a prerequisite or is consulted.

SDK_ARCH_DIR := $(if $(filter aarch64%,$(TARGET_TRIPLE)),aarch64,x86_64)
SDK_LINKSCRIPT_SRC := $(OS01_ROOT)/libc/arch/$(SDK_ARCH_DIR)/user-pie.ld
SDK_OUT_DIR ?= $(BUILD_DIR)/pkg/sdk
SDK_JSON := $(SDK_OUT_DIR)/sdk.json
SDK_ARCHIVE := $(SDK_OUT_DIR)/sdk.tar

# ── Lock / plan explain (metadata only; never downloads or builds) ───────
# PKG_FIXTURES selects the self-contained test fixture (lock, image-set roots,
# local snapshot objects and cache).  Without it the production lock and
# config/image-sets are used.
PKG_FIXTURES ?=
PKG_LOCK ?= $(if $(strip $(PKG_FIXTURES)),$(PKG_FIXTURES)/config/packages.lock,$(OS01_ROOT)/config/packages.lock)
PKG_IMAGE_SET_DIR ?= $(if $(strip $(PKG_FIXTURES)),$(PKG_FIXTURES)/config/image-sets,$(OS01_ROOT)/config/image-sets)
PKG_CACHE ?= $(if $(strip $(PKG_FIXTURES)),$(PKG_FIXTURES)/cache,)
GOAL ?= image
IMAGE_SET ?= base
EXTRA_PKGS ?=

.PHONY: pkg-explain
pkg-explain:
	@python3 "$(OS01_ROOT)/tools/pkg/plan.py" --explain \
	  --profile "$(PROFILE)" \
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

.PHONY: pkg-sdk
pkg-sdk: $(if $(filter userland,$(PROFILE_CAPABILITIES)),$(SDK_INSTALL_STAMPS) $(SDK_LINKSCRIPT_SRC))
	$(call require_capability,userland)
	python3 "$(OS01_ROOT)/tools/pkg/sdk.py" \
	  --profile "$(PROFILE)" --build-dir "$(BUILD_DIR)" \
	  --staging-dir "$(STAGING_DIR)" --out-dir "$(SDK_OUT_DIR)" \
	  --target "$(RUNTIME_TARGET_user)" --abi "$(RUNTIME_ABI_user)" \
	  --toolchain "$(CLANG_ID)" --linker-script-src "$(SDK_LINKSCRIPT_SRC)"
	@echo "  [pkg-sdk] manifest $(SDK_JSON)"
