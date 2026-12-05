# mk/components/dropbear.mk — Dropbear SSH server adapter (x86_64 + aarch64).
# Builds Dropbear 2026.94 + bundled libtomcrypt/libtommath directly with OS01's
# Clang/lld cross toolchain without modifying thirdpart/dropbear/ or running
# Autoconf.

-include $(OS01_ROOT)/thirdpart/dropbear.manifest
-include $(OS01_ROOT)/config/dropbear/dropbear-sources.mk

DROPBEAR_ARCH_DIR   := $(if $(filter aarch64-none-elf,$(RUNTIME_TARGET_user)),aarch64,x86_64)
DROPBEAR_A64        := $(filter aarch64-none-elf,$(RUNTIME_TARGET_user))
DROPBEAR_LINKSCRIPT := $(OS01_ROOT)/libc/arch/$(DROPBEAR_ARCH_DIR)/user-pie.ld

DROPBEAR_SRC_ROOT   := $(OS01_ROOT)/$(DROPBEAR_SOURCE)
DROPBEAR_CFG_DIR    := $(OS01_ROOT)/config/dropbear
DROPBEAR_BUILD_DIR  := $(BUILD_DIR)/thirdparty/dropbear
DROPBEAR_OBJ_DIR    := $(DROPBEAR_BUILD_DIR)/obj
DROPBEAR_BIN        := $(USER_ARTIFACT_DIR)/dropbear.elf

DROPBEAR_ARCH_CFLAGS := $(if $(DROPBEAR_A64),-fPIE,-fPIE -mcmodel=small -mno-red-zone)

DROPBEAR_COMMON_CFLAGS := \
	--target=$(RUNTIME_TARGET_user) \
	-ffreestanding -fno-builtin \
	--sysroot=$(SYSROOT) \
	-isystem $(SYSROOT)/usr/include \
	-isystem $(DROPBEAR_CFG_DIR)/include \
	-I$(DROPBEAR_CFG_DIR) \
	-I$(DROPBEAR_BUILD_DIR) \
	-I$(DROPBEAR_SRC_ROOT)/src \
	-I$(DROPBEAR_SRC_ROOT)/libtomcrypt/src/headers \
	-I$(DROPBEAR_SRC_ROOT)/libtommath \
	-O2 -fno-asynchronous-unwind-tables -fno-unwind-tables \
	-fstack-protector-strong \
	-ffunction-sections -fdata-sections \
	$(DROPBEAR_ARCH_CFLAGS) \
	-DDROPBEAR_SERVER=1 -DNDEBUG -DLOCALOPTIONS_H_EXISTS \
	-DLTC_NO_ASM -DLTM_NO_ASM -DUSE_LTM -DLTM_DESC \
	-Wno-unused-parameter -Wno-sign-compare -Wno-deprecated-declarations \
	-Wno-unused-function -Wno-unused-variable -Wno-implicit-fallthrough

DROPBEAR_LDFLAGS := \
	--target=$(RUNTIME_TARGET_user) -fuse-ld=lld \
	-static-pie -Wl,-pie -Wl,-Bstatic -nostdlib \
	-L$(SYSROOT)/usr/lib $(SYSROOT)/usr/lib/crt0.o \
	-Wl,--no-dynamic-linker \
	-Wl,-z,max-page-size=4096 -Wl,-z,text -Wl,-z,norelro \
	-Wl,--pack-dyn-relocs=none -Wl,--gc-sections \
	-Wl,-T,$(DROPBEAR_LINKSCRIPT)

DROPBEAR_SVR_OBJS := $(patsubst %.c,$(DROPBEAR_OBJ_DIR)/src/%.o,$(DROPBEAR_SVR_SRCS))
DROPBEAR_LTM_OBJS := $(patsubst %.c,$(DROPBEAR_OBJ_DIR)/ltm/%.o,$(DROPBEAR_LTM_SRCS))
DROPBEAR_LTC_OBJS := $(patsubst %.c,$(DROPBEAR_OBJ_DIR)/ltc/%.o,$(DROPBEAR_LTC_SRCS)) \
                     $(DROPBEAR_OBJ_DIR)/ltc/src/ciphers/aes/aes_enc.o

DROPBEAR_ALL_OBJS := $(DROPBEAR_SVR_OBJS) $(DROPBEAR_LTM_OBJS) $(DROPBEAR_LTC_OBJS)

ifneq ($(strip $(RUNTIME_TARGET_user)),)

DROPBEAR_GUARD_H := $(DROPBEAR_BUILD_DIR)/default_options_guard.h

$(DROPBEAR_GUARD_H): $(DROPBEAR_SRC_ROOT)/src/default_options.h $(DROPBEAR_SRC_ROOT)/src/ifndef_wrapper.sh
	@mkdir -p $(dir $@)
	@sh $(DROPBEAR_SRC_ROOT)/src/ifndef_wrapper.sh < $(DROPBEAR_SRC_ROOT)/src/default_options.h > $@.tmp
	@mv $@.tmp $@

$(DROPBEAR_OBJ_DIR)/src/%.o: $(DROPBEAR_SRC_ROOT)/src/%.c $(SYSROOT_STAMP) $(DROPBEAR_CFG_DIR)/config.h $(DROPBEAR_GUARD_H) $(DROPBEAR_CFG_DIR)/localoptions.h
	@mkdir -p $(dir $@)
	@$(TARGET_CC) $(DROPBEAR_COMMON_CFLAGS) -c $< -o $@

$(DROPBEAR_OBJ_DIR)/ltm/%.o: $(DROPBEAR_SRC_ROOT)/libtommath/%.c $(SYSROOT_STAMP) $(DROPBEAR_CFG_DIR)/config.h $(DROPBEAR_GUARD_H)
	@mkdir -p $(dir $@)
	@$(TARGET_CC) $(DROPBEAR_COMMON_CFLAGS) -c $< -o $@

$(DROPBEAR_OBJ_DIR)/ltc/%.o: $(DROPBEAR_SRC_ROOT)/libtomcrypt/%.c $(SYSROOT_STAMP) $(DROPBEAR_CFG_DIR)/config.h $(DROPBEAR_GUARD_H)
	@mkdir -p $(dir $@)
	@$(TARGET_CC) $(DROPBEAR_COMMON_CFLAGS) -DLTC_SOURCE -c $< -o $@

$(DROPBEAR_OBJ_DIR)/ltc/src/ciphers/aes/aes_enc.o: $(DROPBEAR_SRC_ROOT)/libtomcrypt/src/ciphers/aes/aes.c $(SYSROOT_STAMP) $(DROPBEAR_CFG_DIR)/config.h $(DROPBEAR_GUARD_H)
	@mkdir -p $(dir $@)
	@$(TARGET_CC) $(DROPBEAR_COMMON_CFLAGS) -DLTC_SOURCE -DENCRYPT_ONLY -c $< -o $@

$(DROPBEAR_BUILD_DIR)/libtommath.a: $(DROPBEAR_LTM_OBJS)
	@mkdir -p $(dir $@)
	@rm -f $@
	@$(TARGET_AR) rcs $@ $(DROPBEAR_LTM_OBJS)

$(DROPBEAR_BUILD_DIR)/libtomcrypt.a: $(DROPBEAR_LTC_OBJS)
	@mkdir -p $(dir $@)
	@rm -f $@
	@$(TARGET_AR) rcs $@ $(DROPBEAR_LTC_OBJS)

$(DROPBEAR_BIN): $(DROPBEAR_SVR_OBJS) $(DROPBEAR_BUILD_DIR)/libtomcrypt.a $(DROPBEAR_BUILD_DIR)/libtommath.a $(SYSROOT_STAMP) $(DROPBEAR_LINKSCRIPT)
	@mkdir -p $(dir $@)
	@echo "  [dropbear] LD  $(DROPBEAR_ARCH_DIR) -> $@"
	@$(TARGET_CC) $(DROPBEAR_LDFLAGS) \
	  $(DROPBEAR_SVR_OBJS) \
	  $(DROPBEAR_BUILD_DIR)/libtomcrypt.a \
	  $(DROPBEAR_BUILD_DIR)/libtommath.a \
	  -lc -lm -o $@

endif

.PHONY: dropbear
dropbear: $(if $(filter userland,$(PROFILE_CAPABILITIES)),$(DROPBEAR_BIN))
	$(call require_capability,userland)
