# mk/components/sqlite3.mk — SQLite3 CLI (/bin/sqlite3) artifact adapter
# (x86_64 + aarch64). Consumes the materialized locked sqlite3 output from
# tools/pkg/materialize.py. Only the external lock source is accepted; the
# legacy thirdpart amalgamation path is removed.
ifeq ($(PKG_SQLITE3_SOURCE),external)
else
$(error sqlite3 source must be external from $(PKG_LOCK) target $(PKG_LOCK_TARGET) (got '$(PKG_SQLITE3_SOURCE)'))
endif

SQLITE3_BIN := $(USER_ARTIFACT_DIR)/sqlite3.elf

$(SQLITE3_BIN): $(PKG_STAMP_DIR)/sqlite3.stamp $(SYSROOT_STAMP)
	@mkdir -p $(dir $@)
	@src="$(PKG_PKG_ROOT)/sqlite3/sqlite3/bin/sqlite3"; \
	test -f "$$src" || { echo "ERROR: missing materialized sqlite3 CLI $$src" >&2; exit 1; }; \
	cmp -s "$$src" "$@" || cp "$$src" "$@"; \
	chmod 0755 "$@"

.PHONY: sqlite3
sqlite3: $(if $(filter userland,$(PROFILE_CAPABILITIES)),$(SQLITE3_BIN))
	$(call require_capability,userland)
