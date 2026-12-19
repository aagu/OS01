# mk/components/dte.mk — dte text editor (/bin/dte) artifact adapter
# (x86_64 + aarch64). Consumes the materialized locked dte output from
# tools/pkg/materialize.py. Only the external lock source is accepted; the
# legacy thirdpart build path is removed.
ifeq ($(PKG_DTE_SOURCE),external)
else
$(error dte source must be external from $(PKG_LOCK) target $(PKG_LOCK_TARGET) (got '$(PKG_DTE_SOURCE)'))
endif

DTE_BIN := $(USER_ARTIFACT_DIR)/dte.elf

$(DTE_BIN): $(PKG_STAMP_DIR)/dte.stamp $(SYSROOT_STAMP)
	@mkdir -p $(dir $@)
	@src="$(PKG_PKG_ROOT)/dte/dte/bin/dte"; \
	test -f "$$src" || { echo "ERROR: missing materialized dte binary $$src" >&2; exit 1; }; \
	cmp -s "$$src" "$@" || cp "$$src" "$@"; \
	chmod 0755 "$@"

.PHONY: dte
dte: $(if $(filter userland,$(PROFILE_CAPABILITIES)),$(DTE_BIN))
	$(call require_capability,userland)
