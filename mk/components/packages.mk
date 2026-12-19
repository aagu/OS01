# ── Package build helpers (ospkg v2) ────────────────────────────
# Minimal target SDK export for the package recipe repository.  The SDK is
# deliberately built from the kernel-headers + libc staging trees only; no
# GUI/third-party stage is a prerequisite or is consulted.

SDK_ARCH_DIR := $(if $(filter aarch64%,$(TARGET_TRIPLE)),aarch64,x86_64)
SDK_LINKSCRIPT_SRC := $(OS01_ROOT)/libc/arch/$(SDK_ARCH_DIR)/user-pie.ld
SDK_OUT_DIR ?= $(BUILD_DIR)/pkg/sdk
SDK_JSON := $(SDK_OUT_DIR)/sdk.json
SDK_ARCHIVE := $(SDK_OUT_DIR)/sdk.tar

.PHONY: pkg-sdk
pkg-sdk: $(if $(filter userland,$(PROFILE_CAPABILITIES)),$(SDK_INSTALL_STAMPS) $(SDK_LINKSCRIPT_SRC))
	$(call require_capability,userland)
	python3 "$(OS01_ROOT)/tools/pkg/sdk.py" \
	  --profile "$(PROFILE)" --build-dir "$(BUILD_DIR)" \
	  --staging-dir "$(STAGING_DIR)" --out-dir "$(SDK_OUT_DIR)" \
	  --target "$(RUNTIME_TARGET_user)" --abi "$(RUNTIME_ABI_user)" \
	  --toolchain "$(CLANG_ID)" --linker-script-src "$(SDK_LINKSCRIPT_SRC)"
	@echo "  [pkg-sdk] manifest $(SDK_JSON)"
