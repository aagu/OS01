# mk/components/tinycc.mk — TinyCC static C compiler adapter (x86_64 + aarch64).
# Builds TinyCC (/bin/tcc) as a static-PIE userland ELF plus its target runtime
# library (libtcc1.a) and minimal crti.o/crtn.o objects directly with OS01's
# Clang/lld cross toolchain without modifying thirdpart/tinycc/.

-include $(OS01_ROOT)/thirdpart/tinycc.manifest
-include $(OS01_ROOT)/config/tinycc/tcc-sources.mk

TINYCC_ARCH_DIR   := $(if $(filter aarch64-none-elf,$(RUNTIME_TARGET_user)),aarch64,x86_64)
TINYCC_A64        := $(filter aarch64-none-elf,$(RUNTIME_TARGET_user))
TINYCC_LINKSCRIPT := $(OS01_ROOT)/libc/arch/$(TINYCC_ARCH_DIR)/user-pie.ld

TINYCC_SRC_ROOT   := $(OS01_ROOT)/$(TINYCC_SOURCE)
TINYCC_PATCH_DIR  := $(OS01_ROOT)/thirdpart/patches/tinycc
TINYCC_CFG_DIR    := $(OS01_ROOT)/config/tinycc
TINYCC_BUILD_DIR  := $(BUILD_DIR)/thirdparty/tinycc
TINYCC_SRC_DIR    := $(TINYCC_BUILD_DIR)/src
TINYCC_OBJ_DIR    := $(TINYCC_BUILD_DIR)/obj
TINYCC_LIB_OBJ_DIR := $(TINYCC_BUILD_DIR)/lib-obj
TINYCC_STAGE_STAMP := $(TINYCC_BUILD_DIR)/src.patched.stamp
TINYCC_HOST_CC    := $(if $(HOST_CC),$(HOST_CC),cc)
TINYCC_C2STR      := $(BUILD_DIR)/host-tools/tcc-c2str
TINYCC_DEFS_H     := $(TINYCC_BUILD_DIR)/tccdefs_.h

TINYCC_BIN        := $(USER_ARTIFACT_DIR)/tcc.elf
TINYCC_LIBTCC1    := $(USER_ARTIFACT_DIR)/libtcc1.a
TINYCC_CRTI_O     := $(USER_ARTIFACT_DIR)/crti.o
TINYCC_CRTN_O     := $(USER_ARTIFACT_DIR)/crtn.o

TINYCC_TARGET_DEF := $(if $(TINYCC_A64),-DTCC_TARGET_ARM64,-DTCC_TARGET_X86_64)
TINYCC_ARCH_SRCS  := $(if $(TINYCC_A64),$(TINYCC_AARCH64_SRCS),$(TINYCC_X86_64_SRCS))
TINYCC_ARCH_CFLAGS := $(if $(TINYCC_A64),-fPIE,-fPIE -mcmodel=small -mno-red-zone)

TINYCC_COMMON_CFLAGS := \
	--target=$(RUNTIME_TARGET_user) \
	-ffreestanding -fno-builtin \
	--sysroot=$(SYSROOT) \
	-isystem $(SYSROOT)/usr/include \
	-I$(TINYCC_CFG_DIR) \
	-I$(TINYCC_BUILD_DIR) \
	-I$(TINYCC_SRC_DIR) \
	-O2 -fno-asynchronous-unwind-tables -fno-unwind-tables \
	-fstack-protector-strong \
	-ffunction-sections -fdata-sections \
	$(TINYCC_ARCH_CFLAGS) \
	-DNDEBUG -DONE_SOURCE=0 \
	$(TINYCC_TARGET_DEF) \
	-Wno-unused-parameter -Wno-sign-compare -Wno-unused-function \
	-Wno-unused-variable -Wno-implicit-fallthrough -Wno-pointer-sign \
	-Wno-missing-field-initializers -Wno-shift-negative-value

TINYCC_LDFLAGS := \
	--target=$(RUNTIME_TARGET_user) -fuse-ld=lld \
	-static-pie -Wl,-pie -Wl,-Bstatic -nostdlib \
	-L$(SYSROOT)/usr/lib $(SYSROOT)/usr/lib/crt0.o \
	-Wl,--no-dynamic-linker \
	-Wl,-z,max-page-size=4096 -Wl,-z,text -Wl,-z,norelro \
	-Wl,--pack-dyn-relocs=none -Wl,--gc-sections \
	-Wl,-T,$(TINYCC_LINKSCRIPT)

TINYCC_LIBTCC1_CFLAGS := \
	--target=$(RUNTIME_TARGET_user) \
	-ffreestanding -fno-builtin -fno-PIC -fno-PIE \
	--sysroot=$(SYSROOT) \
	-isystem $(SYSROOT)/usr/include \
	-I$(TINYCC_CFG_DIR) \
	-I$(TINYCC_SRC_DIR) \
	-I$(TINYCC_SRC_DIR)/include \
	-O2 -fno-asynchronous-unwind-tables -fno-unwind-tables \
	$(if $(TINYCC_A64),,-mcmodel=small -mno-red-zone) \
	-Wno-unused-parameter -Wno-sign-compare -Wno-unused-function \
	-Wno-unused-variable

TINYCC_CORE_OBJS := $(patsubst %.c,$(TINYCC_OBJ_DIR)/%.o,$(TINYCC_CORE_SRCS))
TINYCC_ARCH_OBJS := $(patsubst %.c,$(TINYCC_OBJ_DIR)/%.o,$(TINYCC_ARCH_SRCS))
TINYCC_COMPAT_OBJ := $(TINYCC_OBJ_DIR)/tcc_os01_compat.o
TINYCC_ALL_OBJS  := $(TINYCC_CORE_OBJS) $(TINYCC_ARCH_OBJS) $(TINYCC_COMPAT_OBJ)

TINYCC_LIBTCC1_C_SRCS := $(TINYCC_LIBTCC1_COMMON_C) \
	$(if $(TINYCC_A64),$(TINYCC_LIBTCC1_AARCH64_C),$(TINYCC_LIBTCC1_X86_64_C))
TINYCC_LIBTCC1_OBJS := \
	$(patsubst %.c,$(TINYCC_LIB_OBJ_DIR)/%.o,$(TINYCC_LIBTCC1_C_SRCS)) \
	$(patsubst %.S,$(TINYCC_LIB_OBJ_DIR)/%.o,$(TINYCC_LIBTCC1_COMMON_S))

TINYCC_PATCH_FILES := $(addprefix $(TINYCC_PATCH_DIR)/,$(TINYCC_PATCHES))

ifneq ($(strip $(RUNTIME_TARGET_user)),)

$(TINYCC_STAGE_STAMP): $(OS01_ROOT)/thirdpart/tinycc.manifest $(TINYCC_PATCH_FILES) $(TINYCC_SRC_ROOT)/VERSION
	@rm -rf $(TINYCC_SRC_DIR)
	@mkdir -p $(TINYCC_SRC_DIR)
	@if [ -d "$(TINYCC_SRC_ROOT)/.git" ] || [ -f "$(TINYCC_SRC_ROOT)/.git" ]; then \
	  actual=$$(git -C "$(TINYCC_SRC_ROOT)" rev-parse HEAD 2>/dev/null || true); \
	  if [ -n "$$actual" ] && [ "$$actual" != "$(TINYCC_REVISION)" ]; then \
	    echo "ERROR: thirdpart/tinycc is at $$actual, expected $(TINYCC_REVISION)"; \
	    exit 1; \
	  fi; \
	fi
	@cp -R $(TINYCC_SRC_ROOT)/. $(TINYCC_SRC_DIR)/
	@rm -rf $(TINYCC_SRC_DIR)/.git
	@for p in $(TINYCC_PATCH_FILES); do \
	  echo "  [tinycc] PATCH $$(basename "$$p")"; \
	  patch -d $(TINYCC_SRC_DIR) -p1 --batch --forward < "$$p"; \
	done
	@touch $@

$(TINYCC_C2STR): $(TINYCC_STAGE_STAMP)
	@mkdir -p $(dir $@)
	@$(TINYCC_HOST_CC) -DC2STR $(TINYCC_SRC_DIR)/conftest.c -o $@

$(TINYCC_DEFS_H): $(TINYCC_STAGE_STAMP) $(TINYCC_C2STR)
	@mkdir -p $(dir $@)
	@$(TINYCC_C2STR) $(TINYCC_SRC_DIR)/include/tccdefs.h $@

$(TINYCC_OBJ_DIR)/%.o: $(TINYCC_STAGE_STAMP) $(SYSROOT_STAMP) $(TINYCC_CFG_DIR)/config.h $(TINYCC_DEFS_H)
	@mkdir -p $(dir $@)
	@$(TARGET_CC) $(TINYCC_COMMON_CFLAGS) -c $(TINYCC_SRC_DIR)/$*.c -o $@

$(TINYCC_COMPAT_OBJ): $(TINYCC_CFG_DIR)/tcc_os01_compat.c $(SYSROOT_STAMP) $(TINYCC_CFG_DIR)/config.h
	@mkdir -p $(dir $@)
	@$(TARGET_CC) $(TINYCC_COMMON_CFLAGS) -c $< -o $@

$(TINYCC_BIN): $(TINYCC_ALL_OBJS) $(SYSROOT_STAMP) $(TINYCC_LINKSCRIPT)
	@mkdir -p $(dir $@)
	@echo "  [tinycc] LD  $(TINYCC_ARCH_DIR) -> $@"
	@$(TARGET_CC) $(TINYCC_LDFLAGS) $(TINYCC_ALL_OBJS) -lc -lm -o $@

$(TINYCC_LIB_OBJ_DIR)/%.o: $(TINYCC_STAGE_STAMP) $(SYSROOT_STAMP) $(TINYCC_CFG_DIR)/config.h
	@mkdir -p $(dir $@)
	@if [ -f "$(TINYCC_SRC_DIR)/lib/$*.c" ]; then \
	  $(TARGET_CC) $(TINYCC_LIBTCC1_CFLAGS) -c $(TINYCC_SRC_DIR)/lib/$*.c -o $@; \
	else \
	  $(TARGET_CC) $(TINYCC_LIBTCC1_CFLAGS) -c $(TINYCC_SRC_DIR)/lib/$*.S -o $@; \
	fi

$(TINYCC_LIBTCC1): $(TINYCC_LIBTCC1_OBJS)
	@mkdir -p $(dir $@)
	@rm -f $@
	@echo "  [tinycc] AR  $(TINYCC_ARCH_DIR) -> $@"
	@$(TARGET_AR) rcs $@ $(TINYCC_LIBTCC1_OBJS)

$(TINYCC_CRTI_O): $(TINYCC_CFG_DIR)/crti.S $(SYSROOT_STAMP)
	@mkdir -p $(dir $@)
	@$(TARGET_CC) --target=$(RUNTIME_TARGET_user) -fno-PIC -fno-PIE -c $< -o $@

$(TINYCC_CRTN_O): $(TINYCC_CFG_DIR)/crtn.S $(SYSROOT_STAMP)
	@mkdir -p $(dir $@)
	@$(TARGET_CC) --target=$(RUNTIME_TARGET_user) -fno-PIC -fno-PIE -c $< -o $@

endif

.PHONY: tinycc
tinycc: $(if $(filter userland,$(PROFILE_CAPABILITIES)),$(TINYCC_BIN) $(TINYCC_LIBTCC1) $(TINYCC_CRTI_O) $(TINYCC_CRTN_O))
	$(call require_capability,userland)
