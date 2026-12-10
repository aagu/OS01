# mk/components/ospkg.mk — ospkg static-PIE package manager (x86_64 + aarch64).
# Built strictly as static-PIE (-Wl,-pie -Wl,-Bstatic) so updating /lib/ld.so
# or /lib/libc.so never breaks ospkg mid-transaction.

OSPKG_ARCH_DIR   := $(if $(filter aarch64-none-elf,$(RUNTIME_TARGET_user)),aarch64,x86_64)
OSPKG_A64        := $(filter aarch64-none-elf,$(RUNTIME_TARGET_user))
OSPKG_LINKSCRIPT := $(OS01_ROOT)/libc/arch/$(OSPKG_ARCH_DIR)/user-pie.ld

OSPKG_SRC_DIR    := $(OS01_ROOT)/user/ospkg
OSPKG_MBEDTLS    := $(OS01_ROOT)/thirdpart/mbedtls
OSPKG_BUILD_DIR  := $(BUILD_DIR)/user/ospkg
OSPKG_BIN        := $(USER_ARTIFACT_DIR)/ospkg.elf

OSPKG_ARCH_CFLAGS := $(if $(OSPKG_A64),-fPIE,-fPIE -mcmodel=small -mno-red-zone)
OSPKG_SYSTEST_DEF := $(if $(filter 1,$(OS01_SYSTEST)),-DOS01_SYSTEST=1,)

OSPKG_CFLAGS := \
	--target=$(RUNTIME_TARGET_user) \
	-ffreestanding -fno-builtin \
	--sysroot=$(SYSROOT) \
	-isystem $(SYSROOT)/usr/include \
	-I$(OSPKG_SRC_DIR) \
	-I$(OSPKG_MBEDTLS)/include \
	-I$(OSPKG_MBEDTLS)/library \
	-DMBEDTLS_CONFIG_FILE='<ospkg_mbedtls_config.h>' \
	-std=gnu11 -Wall -Wextra -O2 \
	-fno-asynchronous-unwind-tables -fno-unwind-tables \
	-fstack-protector-strong \
	-ffunction-sections -fdata-sections \
	$(OSPKG_ARCH_CFLAGS) \
	$(OSPKG_SYSTEST_DEF)

OSPKG_LDFLAGS := \
	--target=$(RUNTIME_TARGET_user) -fuse-ld=lld \
	-static-pie -Wl,-pie -Wl,-Bstatic -nostdlib \
	-L$(SYSROOT)/usr/lib $(SYSROOT)/usr/lib/crt0.o \
	-Wl,--no-dynamic-linker \
	-Wl,-z,max-page-size=4096 -Wl,-z,text -Wl,-z,norelro \
	-Wl,--pack-dyn-relocs=none -Wl,--gc-sections \
	-Wl,-T,$(OSPKG_LINKSCRIPT)

OSPKG_SRCS := \
	ospkg_util.c \
	ospkg_index.c \
	ospkg_pkg.c \
	ospkg_db.c \
	ospkg_txn.c \
	ospkg_fetch.c \
	ospkg_apply.c \
	main.c

OSPKG_OBJS := \
	$(patsubst %.c,$(OSPKG_BUILD_DIR)/%.o,$(OSPKG_SRCS)) \
	$(OSPKG_BUILD_DIR)/mbedtls_sha256.o \
	$(OSPKG_BUILD_DIR)/mbedtls_platform_util.o

ifneq ($(strip $(RUNTIME_TARGET_user)),)

$(OSPKG_BUILD_DIR)/%.o: $(OSPKG_SRC_DIR)/%.c $(OSPKG_SRC_DIR)/ospkg.h $(OSPKG_SRC_DIR)/ospkg_mbedtls_config.h $(SYSROOT_STAMP)
	@mkdir -p $(dir $@)
	@$(TARGET_CC) $(OSPKG_CFLAGS) -c $< -o $@

$(OSPKG_BUILD_DIR)/mbedtls_sha256.o: $(OSPKG_MBEDTLS)/library/sha256.c $(OSPKG_SRC_DIR)/ospkg_mbedtls_config.h $(SYSROOT_STAMP)
	@mkdir -p $(dir $@)
	@$(TARGET_CC) $(OSPKG_CFLAGS) -Wno-unused-parameter -c $< -o $@

$(OSPKG_BUILD_DIR)/mbedtls_platform_util.o: $(OSPKG_MBEDTLS)/library/platform_util.c $(OSPKG_SRC_DIR)/ospkg_mbedtls_config.h $(SYSROOT_STAMP)
	@mkdir -p $(dir $@)
	@$(TARGET_CC) $(OSPKG_CFLAGS) -Wno-unused-parameter -c $< -o $@

$(OSPKG_BIN): $(OSPKG_OBJS) $(SYSROOT_STAMP) $(OSPKG_LINKSCRIPT)
	@mkdir -p $(dir $@)
	@echo "  [ospkg] LD  $(OSPKG_ARCH_DIR) -> $@"
	@$(TARGET_CC) $(OSPKG_LDFLAGS) $(OSPKG_OBJS) -lc -o $@

endif

.PHONY: ospkg pkg-repo
ospkg: $(if $(filter userland,$(PROFILE_CAPABILITIES)),$(OSPKG_BIN))
	$(call require_capability,userland)

PKG_REPO_OUT ?= $(OS01_ROOT)/build/pkg-repo
PKG_VERSION  ?= 0.1.0

pkg-repo:
	@python3 $(OS01_ROOT)/scripts/mk_pkg_repo.py \
	  --build-dir "$(BUILD_DIR)" \
	  --arch "$(OSPKG_ARCH_DIR)" \
	  --platform "$(if $(AARCH64_PLATFORM),$(AARCH64_PLATFORM),x86_64-uefi)" \
	  --version "$(PKG_VERSION)" \
	  --output "$(PKG_REPO_OUT)"
