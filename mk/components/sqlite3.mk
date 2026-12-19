# mk/components/sqlite3.mk — SQLite3 CLI (/bin/sqlite3) static-PIE adapter
# (x86_64 + aarch64). Links shell.c + config/sqlite3/os01_shell_compat.c
# against sysroot libsqlite3.a, libc.a, and libm.a without modifying
# thirdpart/sqlite3/.

-include $(OS01_ROOT)/thirdpart/sqlite3.manifest
-include $(OS01_ROOT)/config/sqlite3/sqlite3-flags.mk

SQLITE3_ARCH_DIR   := $(if $(filter aarch64-none-elf,$(RUNTIME_TARGET_user)),aarch64,x86_64)
SQLITE3_A64        := $(filter aarch64-none-elf,$(RUNTIME_TARGET_user))
SQLITE3_LINKSCRIPT := $(OS01_ROOT)/libc/arch/$(SQLITE3_ARCH_DIR)/user-pie.ld

SQLITE3_CLI_SRC_ROOT  := $(OS01_ROOT)/$(SQLITE3_SOURCE)
SQLITE3_CLI_CFG_DIR   := $(OS01_ROOT)/config/sqlite3
SQLITE3_CLI_BUILD_DIR := $(BUILD_DIR)/thirdparty/sqlite3-cli
SQLITE3_BIN           := $(USER_ARTIFACT_DIR)/sqlite3.elf

# Fetch + SHA-256-verify the amalgamation before any consumer needs its
# sources. thirdpart/sqlite3/ is gitignored and absent in a fresh checkout;
# make resolves file prerequisites before running recipes, so without this
# rule the CLI's shell.c dependency fails with "No rule to make target"
# before the sysroot stage can fetch it. The sysroot staging rule and the
# CLI shell.c share this stamp so parallel builds never double-fetch.
SQLITE3_FETCH_STAMP ?= $(STAMPS_DIR)/sqlite3-fetch.stamp

$(SQLITE3_FETCH_STAMP): $(OS01_ROOT)/thirdpart/sqlite3.manifest $(OS01_ROOT)/scripts/fetch_sqlite3.py FORCE
	@if [ "$(OFFLINE)" = "1" ]; then \
	  echo "ERROR: OFFLINE=1: sqlite3 archive is not cached locally" >&2; exit 1; \
	fi
	@mkdir -p $(dir $@)
	@python3 $(OS01_ROOT)/scripts/fetch_sqlite3.py
	@touch $@

$(SQLITE3_CLI_SRC_ROOT)/shell.c: $(SQLITE3_FETCH_STAMP)

SQLITE3_ARCH_CFLAGS := $(if $(SQLITE3_A64),-fPIE,-fPIE -mcmodel=small -mno-red-zone)

SQLITE3_CLI_CFLAGS := \
	--target=$(RUNTIME_TARGET_user) \
	-ffreestanding -fno-builtin \
	--sysroot=$(SYSROOT) \
	-isystem $(SYSROOT)/usr/include \
	-isystem $(SQLITE3_CLI_CFG_DIR)/include \
	-include $(SQLITE3_CLI_CFG_DIR)/include/sqlite3_os01_compat.h \
	-O2 -fno-asynchronous-unwind-tables -fno-unwind-tables \
	-fstack-protector-strong \
	-ffunction-sections -fdata-sections \
	$(SQLITE3_ARCH_CFLAGS) \
	$(SQLITE3_FEATURE_DEFS) \
	-Wno-unused-parameter -Wno-sign-compare -Wno-deprecated-declarations \
	-Wno-unused-function -Wno-unused-variable -Wno-implicit-fallthrough \
	-Wno-cast-qual -Wno-missing-field-initializers

SQLITE3_LDFLAGS := \
	--target=$(RUNTIME_TARGET_user) -fuse-ld=lld \
	-static-pie -Wl,-pie -Wl,-Bstatic -nostdlib \
	-L$(SYSROOT)/usr/lib $(SYSROOT)/usr/lib/crt0.o \
	-Wl,--no-dynamic-linker \
	-Wl,-z,max-page-size=4096 -Wl,-z,text -Wl,-z,norelro \
	-Wl,--pack-dyn-relocs=none -Wl,--gc-sections \
	-Wl,-T,$(SQLITE3_LINKSCRIPT)

ifneq ($(strip $(RUNTIME_TARGET_user)),)

$(SQLITE3_CLI_BUILD_DIR)/shell.o: $(SQLITE3_CLI_SRC_ROOT)/shell.c $(SYSROOT_STAMP) $(SQLITE3_CLI_CFG_DIR)/sqlite3-flags.mk $(SQLITE3_CLI_CFG_DIR)/include/sqlite3_os01_compat.h $(SQLITE3_CLI_CFG_DIR)/include/memory.h $(SQLITE3_CLI_CFG_DIR)/include/utime.h
	@mkdir -p $(dir $@)
	@echo "  [sqlite3] CC  $(SQLITE3_ARCH_DIR) shell.c"
	@$(TARGET_CC) $(SQLITE3_CLI_CFLAGS) -c $< -o $@

$(SQLITE3_CLI_BUILD_DIR)/os01_shell_compat.o: $(SQLITE3_CLI_CFG_DIR)/os01_shell_compat.c $(SYSROOT_STAMP) $(SQLITE3_CLI_CFG_DIR)/include/sqlite3_os01_compat.h
	@mkdir -p $(dir $@)
	@$(TARGET_CC) $(SQLITE3_CLI_CFLAGS) -c $< -o $@

$(SQLITE3_BIN): $(SQLITE3_CLI_BUILD_DIR)/shell.o $(SQLITE3_CLI_BUILD_DIR)/os01_shell_compat.o $(SYSROOT_STAMP) $(SQLITE3_LINKSCRIPT)
	@mkdir -p $(dir $@)
	@echo "  [sqlite3] LD  $(SQLITE3_ARCH_DIR) -> $@"
	@$(TARGET_CC) $(SQLITE3_LDFLAGS) \
	  $(SQLITE3_CLI_BUILD_DIR)/shell.o \
	  $(SQLITE3_CLI_BUILD_DIR)/os01_shell_compat.o \
	  -lsqlite3 -lc -lm -o $@

endif

.PHONY: sqlite3
sqlite3: $(if $(filter userland,$(PROFILE_CAPABILITIES)),$(SQLITE3_BIN))
	$(call require_capability,userland)
