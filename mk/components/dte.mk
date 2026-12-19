# mk/components/dte.mk — dte text editor (/bin/dte) static-PIE adapter
# (x86_64 + aarch64), selected per lock source mode:
#   external — materialized locked dte output from tools/pkg/materialize.py;
#   legacy   — upstream thirdpart/dte v1.11.1 out-of-tree build (until phase 6).

ifeq ($(filter legacy external,$(PKG_DTE_SOURCE)),)
$(error cannot determine dte source from $(PKG_LOCK) target $(PKG_LOCK_TARGET) (got '$(PKG_DTE_SOURCE)'))
endif

DTE_BIN := $(USER_ARTIFACT_DIR)/dte.elf

ifeq ($(PKG_DTE_SOURCE),external)

$(DTE_BIN): $(PKG_STAMP_DIR)/dte.stamp $(SYSROOT_STAMP)
	@mkdir -p $(dir $@)
	@src="$(PKG_PKG_ROOT)/dte/dte/bin/dte"; \
	test -f "$$src" || { echo "ERROR: missing materialized dte binary $$src" >&2; exit 1; }; \
	cmp -s "$$src" "$@" || cp "$$src" "$@"; \
	chmod 0755 "$@"

else

-include $(OS01_ROOT)/thirdpart/dte.manifest
-include $(OS01_ROOT)/config/dte/dte-sources.mk

DTE_ARCH_DIR   := $(if $(filter aarch64-none-elf,$(RUNTIME_TARGET_user)),aarch64,x86_64)
DTE_A64        := $(filter aarch64-none-elf,$(RUNTIME_TARGET_user))
DTE_LINKSCRIPT := $(OS01_ROOT)/libc/arch/$(DTE_ARCH_DIR)/user-pie.ld

DTE_SRC_ROOT    := $(OS01_ROOT)/$(DTE_SOURCE)
DTE_CFG_DIR     := $(OS01_ROOT)/config/dte
DTE_PATCH_DIR   := $(DTE_CFG_DIR)/patches
DTE_WORK        := $(BUILD_DIR)/thirdparty/dte
DTE_OBJ_DIR     := $(DTE_WORK)/obj
DTE_STAGE_STAMP := $(DTE_WORK)/.stage.stamp

DTE_ARCH_CFLAGS := $(if $(DTE_A64),-fPIE,-fPIE -mcmodel=small -mno-red-zone)

DTE_CFLAGS := \
	--target=$(RUNTIME_TARGET_user) \
	-std=gnu11 \
	-ffreestanding -fno-builtin \
	--sysroot=$(SYSROOT) \
	-I$(DTE_CFG_DIR) \
	-I$(DTE_WORK)/src \
	-isystem $(SYSROOT)/usr/include \
	-D__OS01__ \
	-D_GNU_SOURCE \
	-D_FILE_OFFSET_BITS=64 \
	-DDEBUG=0 \
	-DICONV_DISABLE=1 \
	-O2 -fno-asynchronous-unwind-tables -fno-unwind-tables \
	-fstack-protector-strong \
	-ffunction-sections -fdata-sections \
	$(DTE_ARCH_CFLAGS) \
	-Wno-unused-parameter -Wno-sign-compare -Wno-pointer-sign \
	-Wno-deprecated-declarations -Wno-unused-function \
	-Wno-incompatible-pointer-types

DTE_LDFLAGS := \
	--target=$(RUNTIME_TARGET_user) -fuse-ld=lld \
	-static-pie -Wl,-pie -Wl,-Bstatic -nostdlib \
	-L$(SYSROOT)/usr/lib $(SYSROOT)/usr/lib/crt0.o \
	-Wl,--no-dynamic-linker \
	-Wl,-z,max-page-size=4096 -Wl,-z,text -Wl,-z,norelro \
	-Wl,--pack-dyn-relocs=none -Wl,--gc-sections \
	-Wl,-T,$(DTE_LINKSCRIPT)

DTE_OBJS := $(patsubst %.c,$(DTE_OBJ_DIR)/%.o,$(DTE_SRCS)) \
            $(DTE_OBJ_DIR)/os01/dte_regex.o \
            $(DTE_OBJ_DIR)/os01/dte_os01_compat.o

DTE_PATCH_FILES := $(addprefix $(DTE_PATCH_DIR)/,$(DTE_PATCHES))

ifneq ($(strip $(RUNTIME_TARGET_user)),)

$(DTE_STAGE_STAMP): \
		$(OS01_ROOT)/thirdpart/dte.manifest \
		$(DTE_CFG_DIR)/dte-sources.mk \
		$(DTE_CFG_DIR)/feature.h \
		$(DTE_CFG_DIR)/version.h \
		$(DTE_PATCH_FILES)
	@rm -rf $(DTE_WORK)/src $(DTE_WORK)/config $(DTE_WORK)/mk $(DTE_WORK)/build
	@mkdir -p $(DTE_WORK)/build $(DTE_WORK)/mk
	@cp -a $(DTE_SRC_ROOT)/src $(DTE_WORK)/src
	@cp -a $(DTE_SRC_ROOT)/config $(DTE_WORK)/config
	@cp -a $(DTE_SRC_ROOT)/mk/config2c.awk $(DTE_WORK)/mk/config2c.awk
	@for p in $(DTE_PATCH_FILES); do \
		echo "  [dte] PATCH $$(basename $$p)"; \
		patch -d $(DTE_WORK) -p1 -s < "$$p"; \
	done
	@cp $(DTE_CFG_DIR)/feature.h $(DTE_WORK)/build/feature.h
	@cp $(DTE_CFG_DIR)/version.h $(DTE_WORK)/build/version.h
	@echo "  [dte] GEN $(DTE_ARCH_DIR) builtin-config.h"
	@(cd $(DTE_WORK) && awk -f mk/config2c.awk $(DTE_BUILTIN_CONFIGS) > build/builtin-config.h)
	@touch $@

$(DTE_OBJ_DIR)/%.o: $(DTE_STAGE_STAMP) $(SYSROOT_STAMP)
	@mkdir -p $(dir $@)
	@$(TARGET_CC) $(DTE_CFLAGS) -c $(DTE_WORK)/src/$*.c -o $@

$(DTE_OBJ_DIR)/os01/dte_regex.o: $(DTE_CFG_DIR)/dte_regex.c $(DTE_CFG_DIR)/regex.h $(SYSROOT_STAMP)
	@mkdir -p $(dir $@)
	@echo "  [dte] CC  $(DTE_ARCH_DIR) dte_regex.c"
	@$(TARGET_CC) $(DTE_CFLAGS) -c $< -o $@

$(DTE_OBJ_DIR)/os01/dte_os01_compat.o: $(DTE_CFG_DIR)/dte_os01_compat.c $(SYSROOT_STAMP)
	@mkdir -p $(dir $@)
	@echo "  [dte] CC  $(DTE_ARCH_DIR) dte_os01_compat.c"
	@$(TARGET_CC) $(DTE_CFLAGS) -c $< -o $@

$(DTE_BIN): $(DTE_OBJS) $(SYSROOT_STAMP) $(DTE_LINKSCRIPT)
	@mkdir -p $(dir $@)
	@echo "  [dte] LD  $(DTE_ARCH_DIR) -> $@"
	@$(TARGET_CC) $(DTE_LDFLAGS) $(DTE_OBJS) -lc -o $@

endif

endif # external vs legacy dte

.PHONY: dte
dte: $(if $(filter userland,$(PROFILE_CAPABILITIES)),$(DTE_BIN))
	$(call require_capability,userland)
