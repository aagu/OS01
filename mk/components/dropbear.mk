# mk/components/dropbear.mk — Dropbear SSH server artifact adapter
# (x86_64 + aarch64). Consumes the materialized locked dropbear output from
# tools/pkg/materialize.py; the legacy thirdpart build path is removed.
DROPBEAR_BIN := $(USER_ARTIFACT_DIR)/dropbear.elf

$(DROPBEAR_BIN): $(PKG_STAMP_DIR)/dropbear.stamp $(SYSROOT_STAMP)
	@mkdir -p $(dir $@)
	@src="$(PKG_PKG_ROOT)/dropbear/dropbear/bin/dropbear"; \
	test -f "$$src" || { echo "ERROR: missing materialized dropbear binary $$src" >&2; exit 1; }; \
	cmp -s "$$src" "$@" || cp "$$src" "$@"; \
	chmod 0755 "$@"

.PHONY: dropbear
dropbear: $(if $(filter userland,$(PROFILE_CAPABILITIES)),$(DROPBEAR_BIN))
	$(call require_capability,userland)
