# Host-test access to materialized external package outputs (target SDK/host
# archives are built by tools/pkg/materialize.py under the selected profile).
HOST_PKG_ROOT := $(BUILD_DIR)/pkg/packages
HOST_PKG_STAMP_DIR := $(BUILD_DIR)/pkg/stamps
HOST_PKG_LOCK ?= $(OS01_ROOT)/config/packages.lock

$(HOST_PKG_STAMP_DIR)/%.stamp: $(HOST_PKG_LOCK)
	@mkdir -p "$(HOST_PKG_STAMP_DIR)"
	@$(MAKE) --no-print-directory -C "$(OS01_ROOT)" PROFILE="$(PROFILE)" "$(abspath $@)"
