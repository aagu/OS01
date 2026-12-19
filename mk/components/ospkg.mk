# mk/components/ospkg.mk — ospkg static-PIE package manager (x86_64 + aarch64).
# Built strictly as static-PIE (-Wl,-pie -Wl,-Bstatic) so updating /lib/ld.so
# or /lib/libc.so never breaks ospkg mid-transaction.

include $(OS01_ROOT)/config/zstd-sources.mk
include $(OS01_ROOT)/config/lz4-sources.mk

OSPKG_ARCH_DIR   := $(if $(filter aarch64-none-elf,$(RUNTIME_TARGET_user)),aarch64,x86_64)
OSPKG_A64        := $(filter aarch64-none-elf,$(RUNTIME_TARGET_user))
OSPKG_LINKSCRIPT := $(OS01_ROOT)/libc/arch/$(OSPKG_ARCH_DIR)/user-pie.ld

OSPKG_SRC_DIR    := $(OS01_ROOT)/user/ospkg
OSPKG_MBEDTLS    := $(OS01_ROOT)/thirdpart/mbedtls
OSPKG_BUILD_DIR  := $(BUILD_DIR)/user/ospkg$(if $(filter 1,$(OS01_SYSTEST)),/systest,)
OSPKG_BIN        := $(USER_ARTIFACT_DIR)/ospkg.elf
OSPKG_TRUST_JSON ?= $(OS01_ROOT)/config/ospkg/trust$(if $(filter 1,$(OS01_SYSTEST)),-test,).json
OSPKG_TRUST_HEADER := $(OSPKG_BUILD_DIR)/ospkg_trust_data.h

OSPKG_ARCH_CFLAGS := $(if $(OSPKG_A64),-fPIE,-fPIE -mcmodel=small -mno-red-zone)
OSPKG_SYSTEST_DEF := $(if $(filter 1,$(OS01_SYSTEST)),-DOS01_SYSTEST=1,)

OSPKG_CFLAGS := \
	--target=$(RUNTIME_TARGET_user) \
	-ffreestanding -fno-builtin \
	--sysroot=$(SYSROOT) \
	-isystem $(SYSROOT)/usr/include \
	-I$(OSPKG_SRC_DIR) \
	-I$(OSPKG_BUILD_DIR) \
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
	ospkg_codec.c \
	ospkg_db.c \
	ospkg_txn.c \
	ospkg_fetch.c \
	ospkg_verify.c \
	ospkg_repo.c \
	ospkg_apply.c \
	main.c

OSPKG_MBEDTLS_SRCS := \
	sha256 platform_util bignum bignum_core bignum_mod bignum_mod_raw \
	ecp ecp_curves ecdsa asn1parse asn1write constant_time oid

OSPKG_OBJS := \
	$(patsubst %.c,$(OSPKG_BUILD_DIR)/%.o,$(OSPKG_SRCS)) \
	$(patsubst %,$(OSPKG_BUILD_DIR)/mbedtls_%.o,$(OSPKG_MBEDTLS_SRCS))

ifneq ($(strip $(RUNTIME_TARGET_user)),)

$(OSPKG_TRUST_HEADER): $(OSPKG_TRUST_JSON) $(OS01_ROOT)/tools/pkg/trust_header.py $(wildcard $(OS01_ROOT)/tools/pkg/signing.py)
	@mkdir -p $(dir $@)
	@python3 $(OS01_ROOT)/tools/pkg/trust_header.py --trust $(OSPKG_TRUST_JSON) --output $@

$(OSPKG_BUILD_DIR)/%.o: $(OSPKG_SRC_DIR)/%.c $(OSPKG_SRC_DIR)/ospkg.h $(OSPKG_SRC_DIR)/ospkg_codec.h $(OSPKG_SRC_DIR)/ospkg_mbedtls_config.h $(OSPKG_TRUST_HEADER) $(SYSROOT_STAMP)
	@mkdir -p $(dir $@)
	@$(TARGET_CC) $(OSPKG_CFLAGS) -c $< -o $@

$(OSPKG_BUILD_DIR)/mbedtls_%.o: $(OSPKG_MBEDTLS)/library/%.c $(OSPKG_SRC_DIR)/ospkg_mbedtls_config.h $(SYSROOT_STAMP)
	@mkdir -p $(dir $@)
	@$(TARGET_CC) $(OSPKG_CFLAGS) -Wno-unused-parameter -c $< -o $@

$(OSPKG_BIN): $(OSPKG_OBJS) $(USER_RUNTIME_ARCHIVE) $(SYSROOT_STAMP) $(OSPKG_LINKSCRIPT)
	@mkdir -p $(dir $@)
	@echo "  [ospkg] LD  $(OSPKG_ARCH_DIR) -> $@"
	@$(TARGET_CC) $(OSPKG_LDFLAGS) $(OSPKG_OBJS) $(USER_RUNTIME_ARCHIVE) -lzstd -llz4 -lc -o $@

endif

# ---- Host ospkg-compress helper (profile-private: build/<profile>/host-tools) ----
OSPKG_HOST_CC          := $(if $(HOST_CC),$(HOST_CC),cc)
OSPKG_HOST_TOOLS_DIR   := $(BUILD_DIR)/host-tools
OSPKG_HOST_COMP_OBJDIR := $(OSPKG_HOST_TOOLS_DIR)/obj-ospkg-compress
OSPKG_HOST_COMPRESS    := $(OSPKG_HOST_TOOLS_DIR)/ospkg-compress

OSPKG_HOST_ZSTD_DIR    := $(OS01_ROOT)/thirdpart/zstd/lib
OSPKG_HOST_LZ4_DIR     := $(OS01_ROOT)/thirdpart/lz4/lib
OSPKG_HOST_ZSTD_SRCS   := $(ZSTD_COMMON_SOURCES) $(ZSTD_COMPRESS_SOURCES) $(ZSTD_DECOMPRESS_SOURCES)
OSPKG_HOST_ZSTD_OBJS   := $(patsubst %.c,$(OSPKG_HOST_COMP_OBJDIR)/zstd/%.o,$(OSPKG_HOST_ZSTD_SRCS))
OSPKG_HOST_LZ4_OBJS    := $(patsubst %.c,$(OSPKG_HOST_COMP_OBJDIR)/lz4/%.o,$(LZ4_SOURCES))
OSPKG_HOST_MAIN_OBJ    := $(OSPKG_HOST_COMP_OBJDIR)/ospkg_compress.o
OSPKG_HOST_CODEC_OBJ   := $(OSPKG_HOST_COMP_OBJDIR)/ospkg_codec.o

$(OSPKG_HOST_COMP_OBJDIR)/zstd/%.o: $(OSPKG_HOST_ZSTD_DIR)/%.c
	@mkdir -p $(dir $@)
	@$(OSPKG_HOST_CC) -std=gnu11 -O2 -w -DZSTD_DISABLE_ASM=1 -DZSTD_LEGACY_SUPPORT=0 \
	  -I$(OSPKG_HOST_ZSTD_DIR) -I$(OSPKG_HOST_ZSTD_DIR)/common -c $< -o $@

$(OSPKG_HOST_COMP_OBJDIR)/lz4/%.o: $(OSPKG_HOST_LZ4_DIR)/%.c
	@mkdir -p $(dir $@)
	@$(OSPKG_HOST_CC) -std=gnu11 -O2 -w -DXXH_NAMESPACE=LZ4_ \
	  -I$(OSPKG_HOST_LZ4_DIR) -c $< -o $@

$(OSPKG_HOST_MAIN_OBJ): $(OS01_ROOT)/tools/ospkg_compress.c $(OS01_ROOT)/user/ospkg/ospkg_codec.h
	@mkdir -p $(dir $@)
	@$(OSPKG_HOST_CC) -std=gnu11 -O2 -Wall -Wextra \
	  -I$(OS01_ROOT)/user/ospkg -I$(OSPKG_HOST_ZSTD_DIR) -I$(OSPKG_HOST_LZ4_DIR) -c $< -o $@

$(OSPKG_HOST_CODEC_OBJ): $(OS01_ROOT)/user/ospkg/ospkg_codec.c $(OS01_ROOT)/user/ospkg/ospkg_codec.h
	@mkdir -p $(dir $@)
	@$(OSPKG_HOST_CC) -std=gnu11 -O2 -Wall -Wextra \
	  -I$(OS01_ROOT)/user/ospkg -I$(OSPKG_HOST_ZSTD_DIR) -I$(OSPKG_HOST_LZ4_DIR) -c $< -o $@

$(OSPKG_HOST_COMPRESS): $(OSPKG_HOST_MAIN_OBJ) $(OSPKG_HOST_CODEC_OBJ) $(OSPKG_HOST_ZSTD_OBJS) $(OSPKG_HOST_LZ4_OBJS)
	@mkdir -p $(dir $@)
	@echo "  [host]  LD  $@"
	@$(OSPKG_HOST_CC) -O2 $^ -o $@

.PHONY: ospkg ospkg-compress pkg-repo
ospkg: $(if $(filter userland,$(PROFILE_CAPABILITIES)),$(OSPKG_BIN))
	$(call require_capability,userland)

ospkg-compress: $(OSPKG_HOST_COMPRESS)

PKG_FORMAT      ?= 1
REPO_OUT        ?=
PKG_REPO_OUT    ?= $(if $(strip $(REPO_OUT)),$(REPO_OUT),$(OS01_ROOT)/build/pkg-repo)
PKG_VERSION     ?= 0.1.0
PKG_COMPRESSION ?= zstd

ifeq ($(PKG_FORMAT),2)
PKG_FMT2_PREREQ_RAW := $(call pkg_v2_prereqs_shell)
ifneq ($(filter @prereq-error,$(PKG_FMT2_PREREQ_RAW)),)
$(error package selection failed for PKG_FORMAT=2 IMAGE_SET=$(IMAGE_SET))
endif
PKG_FMT2_DEPS := $(call pkg_map_prereqs,$(PKG_FMT2_PREREQ_RAW)) $(PKG_V2_CONFIG_FILES) $(PKG_LOCK) \
	  $(OS01_ROOT)/scripts/mk_pkg_repo.py $(wildcard $(OS01_ROOT)/tools/pkg/*.py)
pkg-repo: $(PKG_FMT2_DEPS) $(if $(filter zstd lz4,$(PKG_COMPRESSION)),$(OSPKG_HOST_COMPRESS))
	@python3 $(OS01_ROOT)/scripts/mk_pkg_repo.py \
	  --format 2 \
	  --build-dir "$(BUILD_DIR)" \
	  --arch "$(PKG_ARCH_DIR)" \
	  --platform "$(PKG_TARGET_PLATFORM)" \
	  --abi "$(PKG_TARGET_ABI)" \
	  --profile "$(PROFILE)" \
	  --artifact-dir "$(USER_ARTIFACT_DIR)" \
	  --sysroot "$(SYSROOT)" \
	  --source-root "$(OS01_ROOT)" \
	  --recipes-dir "$(PKG_NATIVE_RECIPES_DIR)" \
	  --external-config "$(PKG_EXTERNAL_CONFIG)" \
	  --set-dir "$(PKG_PRODUCTION_SET_DIR)" \
	  --set "$(IMAGE_SET)" \
	  --lock "$(PKG_LOCK)" \
	  --compression "$(PKG_COMPRESSION)" \
	  --compressor "$(OSPKG_HOST_COMPRESS)" \
	  --output "$(PKG_REPO_OUT)"
else
pkg-repo: $(if $(filter zstd lz4,$(PKG_COMPRESSION)),$(OSPKG_HOST_COMPRESS))
	@python3 $(OS01_ROOT)/scripts/mk_pkg_repo.py \
	  --build-dir "$(BUILD_DIR)" \
	  --arch "$(OSPKG_ARCH_DIR)" \
	  --platform "$(if $(AARCH64_PLATFORM),$(AARCH64_PLATFORM),x86_64-uefi)" \
	  --version "$(PKG_VERSION)" \
	  --compression "$(PKG_COMPRESSION)" \
	  --compressor "$(OSPKG_HOST_COMPRESS)" \
	  --output "$(PKG_REPO_OUT)"
endif

# ---- Explicit lock update entry (never runs implicitly) ----
PKG_RELEASE_STORE ?= $(OS01_ROOT)/build/ospkg-store
PKG_RELEASE_POLICY ?= $(OS01_ROOT)/config/ospkg/release-policy.json
PKG_RELEASE_TRUST ?= $(OS01_ROOT)/config/ospkg/trust.json
PKG_LOCK_CHANNEL ?= stable
PKG_LOCK_TARGETS ?=
SNAPSHOT ?=

.PHONY: pkg-lock
pkg-lock:
	@if [ -z "$(strip $(SNAPSHOT))" ]; then \
	  echo "pkg-lock: SNAPSHOT=<id> is required" >&2; exit 2; \
	fi
	@python3 "$(OS01_ROOT)/tools/pkg/release.py" update-lock \
	  --store "$(PKG_RELEASE_STORE)" \
	  --lock "$(PKG_LOCK)" \
	  --snapshot "$(SNAPSHOT)" \
	  --channel "$(PKG_LOCK_CHANNEL)" \
	  --policy "$(PKG_RELEASE_POLICY)" \
	  --trust "$(PKG_RELEASE_TRUST)" \
	  $(foreach t,$(PKG_LOCK_TARGETS),--target "$(t)")
