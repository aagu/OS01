ifndef _OS01_PKG_STAGES_MK_INCLUDED
_OS01_PKG_STAGES_MK_INCLUDED := 1

# Host-test access to materialized external package outputs (target SDK/host
# archives are built by tools/pkg/materialize.py under the selected profile).
HOST_PKG_ROOT := $(BUILD_DIR)/pkg/packages
HOST_PKG_STAMP_DIR := $(BUILD_DIR)/pkg/stamps
HOST_PKG_LOCK ?= $(OS01_ROOT)/config/packages.lock

$(HOST_PKG_STAMP_DIR)/%.stamp: $(HOST_PKG_LOCK)
	@mkdir -p "$(HOST_PKG_STAMP_DIR)"
	@$(MAKE) --no-print-directory -C "$(OS01_ROOT)" PROFILE="$(PROFILE)" "$(abspath $@)"

HOST_FREETYPE_DIR := $(HOST_PKG_ROOT)/freetype/freetype-host
HOST_FREETYPE_INC := $(HOST_FREETYPE_DIR)/usr/include/freetype2
HOST_FREETYPE_LIB := $(HOST_FREETYPE_DIR)/usr/lib/libfreetype.a
HOST_FREETYPE_STAMP := $(HOST_PKG_STAMP_DIR)/freetype.stamp

$(HOST_FREETYPE_LIB): $(HOST_FREETYPE_STAMP)
	@test -f $@ || { echo "ERROR: missing materialized host library $@" >&2; exit 1; }

endif
