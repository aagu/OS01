# ── Sysroot generation publisher — the single writer ─────────────
# (spec: mk/components/sysroot.mk). Consumes the component staging trees
# (kernel-headers, libc, mbedtls, compat-libs) and assembles an immutable
# generation under $(SYSROOT_GENERATIONS_DIR)/<id>, then atomically re-points
# the $(SYSROOT) symlink at it. NO other module writes into a generation or
# the sysroot: component installs only ever write $(STAGING_DIR)/<component>.
#
# Only profiles with the userland capability publish a sysroot (the aarch64
# bring-up profile has none); these rules are their exclusive writer.

ifeq ($(filter userland,$(PROFILE_CAPABILITIES)),userland)

STAMPS_DIR   := $(BUILD_DIR)/stamps
RECEIPTS_DIR := $(BUILD_DIR)/receipts

# Minimal target SDK inputs: only the target headers and libc runtime.  The
# pkg-sdk entry point in packages.mk consumes these stamps without building or
# publishing the full sysroot.
SDK_INSTALL_STAMPS := $(STAMPS_DIR)/kernel-headers-install.stamp $(STAMPS_DIR)/libc-install.stamp
.PHONY: sysroot-sdk-stamps
sysroot-sdk-stamps: $(SDK_INSTALL_STAMPS)

# Stage set + libc arch.  Profiles may trim the stage list (the aarch64
# sysroot stages only kernel-headers/libc/compat-libs — no libgfx/libgui/
# mbedTLS yet) and must name the libc cross-arch (libc/Makefile derives
# HOSTARCH from the ARCH command line).
SYSROOT_ARCH   ?= x86_64
SYSROOT_STAGES ?= kernel-headers libc libgfx libwm gui mbedtls zstd lz4 sqlite3 compat-libs
SYSROOT_STAMP_PREREQS := $(foreach s,$(SYSROOT_STAGES),$(STAMPS_DIR)/$(s)-install.stamp)

# ── Content-gated staging stamps (R1) ─────────────────────────────
# Each staging stamp's recipe ALWAYS runs (FORCE prerequisite): it re-runs
# the component install into the private staging tree, then computes a digest
# of that tree (per-file sha256 + the manifest) and touches the stamp only
# when the content changed. Unchanged content leaves the stamp mtime alone,
# so the publish stamp is not re-triggered by a no-op build.

# staging_digest <tree> → one-line sha256 of the tree + its manifest.
define staging_digest
{ find $(1) -type f ! -name manifest -exec sha256sum {} + 2>/dev/null | sort; echo "---manifest---"; cat $(1)/manifest 2>/dev/null; } | sha256sum | cut -d' ' -f1
endef

# stamp_check <tree> — ONE recipe line (single-line expansion): compare the
# tree digest against the receipt beside the stamp, and touch the stamp only
# when the content changed. Each recipe line is expanded separately, so the
# digest line must not share a multi-line expansion with the + sub-make line
# (GNU make runs the tail of a multi-line expansion under -n).
define stamp_check
	@digest=$$($(call staging_digest,$(1))); \
	old=""; \
	if [ -f "$@.receipt" ]; then old=$$(cat "$@.receipt"); fi; \
	if [ "$$digest" != "$$old" ]; then \
	  echo "  [staging] $(1) content changed"; \
	  printf '%s\n' "$$digest" > "$@.receipt"; \
	  touch "$@"; \
	else \
	  echo "  [staging] $(1) content unchanged"; \
	fi
endef

# staging_stamp_tail <stage> <component> <install-target> <extra sub-make
# args> — the mechanical tail shared by the kernel-headers/libc/libgfx/gui
# staging stamps: compare the input key the caller computed into $$in_key,
# skip the staging sub-make when it is unchanged (and a manifest exists),
# otherwise run the install and record the key, then run stamp_check. The
# input-key computation stays at each call site — that is where the stages
# genuinely differ (header set, receipts of upstream stamps, test macros).
define staging_stamp_tail
old_key=""; \
if [ -f "$@.input_key" ]; then old_key=$$(cat "$@.input_key"); fi; \
if [ "$$in_key" = "$$old_key" ] && [ -f "$(STAGING_DIR)/$(1)/manifest" ]; then \
  echo "  [staging] $(1) input unchanged, skipping staging sub-make"; \
else \
  $(call os01_submake_cmd,$(2),$(3) INSTALL_ROOT=$(STAGING_DIR)/$(1) $(4) $(OS01_SUBMAKE_ARGS)); \
  printf '%s\n' "$$in_key" > "$@.input_key"; \
fi
	$(call stamp_check,$(STAGING_DIR)/$(1))
endef

$(STAMPS_DIR)/kernel-headers-install.stamp: FORCE
	@mkdir -p $(dir $@) $(RECEIPTS_DIR)
	@# FB_RESOLUTION_TEST is part of the key because kernel install-headers
	@# publishes uapi/fb_test.h only in the test configuration: without it
	@# a normal -> resolution-test flip in one build dir would skip the
	@# staging sub-make and the sysroot would keep missing the UAPI header.
	@in_key=$$( { find $(OS01_ROOT)/kernel/include $(OS01_ROOT)/shared/include -type f -exec sha256sum {} + 2>/dev/null | sort; printf 'arch: %s\n' "$(SYSROOT_ARCH)"; printf 'fb_resolution_test: %s\n' "$(FB_RESOLUTION_TEST)"; } | sha256sum | cut -d' ' -f1 ); \
	$(call staging_stamp_tail,kernel-headers,kernel,install-headers,ARCH=$(SYSROOT_ARCH))

$(STAMPS_DIR)/libc-install.stamp: FORCE
	@mkdir -p $(dir $@) $(RECEIPTS_DIR)
	@in_key=$$( { \
	  find $(OS01_ROOT)/libc -type f -exec sha256sum {} + | sort; \
	  printf 'toolchain: %s\n' "$$($(CLANG) --version 2>/dev/null | head -1)"; \
	  printf 'launcher: %s\n' "$(COMPILER_LAUNCHER)"; \
	  printf 'user_cflags: %s\n' "$(RUNTIME_CFLAGS_user)"; \
	} | sha256sum | cut -d' ' -f1 ); \
	$(call staging_stamp_tail,libc,libc,install,ARCH=$(SYSROOT_ARCH))

# ── libgfx staging (Task 3) ─────────────────────────────────────
# Static userland 2D graphics library.  Ordered AFTER the kernel
# headers stamp and the libc stamp because gfx.h #includes
# <uapi/gfx.h> (kernel headers install path) and the compiler
# resolves its own libc headers before any userland TU compiles.
# The libgfx/Makefile install rule stages ONLY usr/include/gfx.h
# and usr/lib/libgfx.a — the kernel-headers stamp already owns
# usr/include/uapi/gfx.h, so the manifest below MUST NOT duplicate
# that destination (sysroot.mk's generation-copy loop rejects
# duplicate destinations and aborts the publish).
$(STAMPS_DIR)/libgfx-install.stamp: $(STAMPS_DIR)/kernel-headers-install.stamp \
                                    $(STAMPS_DIR)/libc-install.stamp FORCE
	@mkdir -p $(dir $@) $(RECEIPTS_DIR)
	@in_key=$$( { \
	  find $(OS01_ROOT)/libgfx -type f -exec sha256sum {} + 2>/dev/null | sort; \
	  if [ -f "$(STAMPS_DIR)/libc-install.stamp.receipt" ]; then cat "$(STAMPS_DIR)/libc-install.stamp.receipt"; fi; \
	  if [ -f "$(STAMPS_DIR)/kernel-headers-install.stamp.receipt" ]; then cat "$(STAMPS_DIR)/kernel-headers-install.stamp.receipt"; fi; \
	  printf 'toolchain: %s\n' "$$($(CLANG) --version 2>/dev/null | head -1)"; \
	  printf 'launcher: %s\n' "$(COMPILER_LAUNCHER)"; \
	  printf 'user_cflags: %s\n' "$(RUNTIME_CFLAGS_user)"; \
	} | sha256sum | cut -d' ' -f1 ); \
	$(call staging_stamp_tail,libgfx,libgfx,install,)

# ── libwm staging (GUI-5b) ───────────────────────────────────────
$(STAMPS_DIR)/libwm-install.stamp: $(STAMPS_DIR)/libc-install.stamp FORCE
	@mkdir -p $(dir $@) $(RECEIPTS_DIR)
	@in_key=$$( { \
	  find $(OS01_ROOT)/libwm -type f -exec sha256sum {} + 2>/dev/null | sort; \
	  sha256sum $(OS01_ROOT)/thirdpart/lz4/lib/lz4.c 2>/dev/null; \
	  if [ -f "$(STAMPS_DIR)/libc-install.stamp.receipt" ]; then cat "$(STAMPS_DIR)/libc-install.stamp.receipt"; fi; \
	  printf 'toolchain: %s\n' "$$($(CLANG) --version 2>/dev/null | head -1)"; \
	  printf 'launcher: %s\n' "$(COMPILER_LAUNCHER)"; \
	  printf 'user_cflags: %s\n' "$(RUNTIME_CFLAGS_user)"; \
	} | sha256sum | cut -d' ' -f1 ); \
	$(call staging_stamp_tail,libwm,libwm,install,)

# ── libgui staging ───────────────────────────────────────────────
$(STAMPS_DIR)/gui-install.stamp: $(STAMPS_DIR)/kernel-headers-install.stamp \
                                 $(STAMPS_DIR)/libc-install.stamp \
                                 $(STAMPS_DIR)/libgfx-install.stamp \
                                 $(STAMPS_DIR)/libwm-install.stamp FORCE
	@mkdir -p $(dir $@) $(RECEIPTS_DIR)
	@in_key=$$( { \
	  find $(OS01_ROOT)/libgui -type f -exec sha256sum {} + 2>/dev/null | sort; \
	  if [ -f "$(STAMPS_DIR)/libc-install.stamp.receipt" ]; then cat "$(STAMPS_DIR)/libc-install.stamp.receipt"; fi; \
	  if [ -f "$(STAMPS_DIR)/libgfx-install.stamp.receipt" ]; then cat "$(STAMPS_DIR)/libgfx-install.stamp.receipt"; fi; \
	  if [ -f "$(STAMPS_DIR)/libwm-install.stamp.receipt" ]; then cat "$(STAMPS_DIR)/libwm-install.stamp.receipt"; fi; \
	  printf 'toolchain: %s\n' "$$($(CLANG) --version 2>/dev/null | head -1)"; \
	  printf 'launcher: %s\n' "$(COMPILER_LAUNCHER)"; \
	  printf 'user_cflags: %s\n' "$(RUNTIME_CFLAGS_user)"; \
	} | sha256sum | cut -d' ' -f1 ); \
	$(call staging_stamp_tail,gui,libgui,install,)

# ── mbedTLS adapter (R7, Task B1) ──────────────────────────────────
# No shared /tmp, no writes into the submodule, no final-sysroot writes.
# The FORCE-checked recipe computes the input digest (the mbedtls sources, the
# config overlay, staging libc headers, compiler identity and flags), and
# only re-copies / re-compiles when it differs from the receipt beside the stamp.
# The private copy lives in $(BUILD_DIR)/thirdparty/mbedtls, objects only in
# $(BUILD_DIR)/thirdparty/mbedtls-build, and the result stages into
# staging/mbedtls/ with a manifest and receipt.
include $(OS01_ROOT)/config/mbedtls-sources.mk

MBEDTLS_PRIVATE   := $(BUILD_DIR)/thirdparty/mbedtls
MBEDTLS_BUILD_DIR := $(BUILD_DIR)/thirdparty/mbedtls-build
MBEDTLS_STAGING   := $(STAGING_DIR)/mbedtls
MBEDTLS_CC_FLAGS  := --sysroot=$(STAGING_DIR)/libc -isystem $(STAGING_DIR)/libc/usr/include \
                     -g -ffreestanding -fno-stack-protector \
                     $(if $(filter aarch64-none-elf,$(RUNTIME_TARGET_user)),-fPIE,-fPIE -mcmodel=small -mno-red-zone) \
                     -I$(MBEDTLS_PRIVATE)/include -I$(MBEDTLS_PRIVATE)/library \
                     -DMBEDTLS_USER_CONFIG_FILE='<mbedtls/os01_mbedtls_config.h>'

# Ordered AFTER the libc staging stamp: the mbedTLS compile consumes the libc
# headers (--sysroot=$(STAGING_DIR)/libc), so under -j the libc include tree
# must be complete before any mbedTLS file compiles.
$(STAMPS_DIR)/mbedtls-install.stamp: $(STAMPS_DIR)/libc-install.stamp FORCE
	@mkdir -p $(STAMPS_DIR) $(RECEIPTS_DIR)
	@digest=$$( { cd $(OS01_ROOT) && \
	  for s in $(MBEDTLS_SOURCES); do \
	    sha256sum "thirdpart/mbedtls/library/$$s"; \
	  done; \
	  sha256sum config/mbedtls_config.h; \
	  if [ -f libc/network/entropy.c ]; then sha256sum libc/network/entropy.c; fi; \
	  if [ -d $(STAGING_DIR)/libc/usr/include ]; then \
	    find $(STAGING_DIR)/libc/usr/include -type f -exec sha256sum {} + 2>/dev/null | sort; \
	  fi; \
	  printf 'compiler: %s\n' "$(TARGET_CC)"; \
	  printf 'toolchain: %s\n' "$$($(TARGET_CC) --version 2>/dev/null | head -1)"; \
	  printf 'flags: %s\n' "$(MBEDTLS_CC_FLAGS)"; \
	  printf 'ar: %s\n' "$$($(LLVM_AR) --version 2>/dev/null | head -1)"; \
	} | sha256sum | cut -d' ' -f1 ); \
	old=""; \
	if [ -f "$@.receipt" ]; then old=$$(cat "$@.receipt"); fi; \
	if [ "$$digest" != "$$old" ] || [ ! -d "$(MBEDTLS_STAGING)" ]; then \
	  echo "  [mbedtls] input changed, rebuilding staging"; \
	  printf '%s\n' "$$digest" > "$(RECEIPTS_DIR)/mbedtls.input.digest"; \
	  rm -rf $(MBEDTLS_PRIVATE) $(MBEDTLS_BUILD_DIR) $(MBEDTLS_STAGING).tmp; \
	  mkdir -p $(MBEDTLS_PRIVATE) $(MBEDTLS_BUILD_DIR) $(MBEDTLS_STAGING).tmp/usr/lib $(MBEDTLS_STAGING).tmp/usr/include; \
	  cp -a $(OS01_ROOT)/thirdpart/mbedtls/. $(MBEDTLS_PRIVATE)/; \
	  [ -d "$(MBEDTLS_PRIVATE)/library" ] || { echo "ERROR: private mbedtls copy incomplete"; exit 1; }; \
	  mkdir -p $(MBEDTLS_PRIVATE)/include/mbedtls; \
	  cp $(OS01_ROOT)/config/mbedtls_config.h $(MBEDTLS_PRIVATE)/include/mbedtls/os01_mbedtls_config.h; \
	  set -e; \
	  mbedtls_jobs=$$(nproc 2>/dev/null || echo 1); \
	  pids=""; \
	  running=0; \
	  for src_file in $(MBEDTLS_SOURCES); do \
	    src="$(MBEDTLS_PRIVATE)/library/$$src_file"; \
	    name=$$(basename "$$src_file" .c); \
	    $(TARGET_CC) $(MBEDTLS_CC_FLAGS) -c "$$src" -o "$(MBEDTLS_BUILD_DIR)/$$name.o" & \
	    pids="$$pids $$!"; \
	    running=$$((running + 1)); \
	    if [ "$$running" -ge "$$mbedtls_jobs" ]; then \
	      for pid in $$pids; do \
	        if ! wait "$$pid"; then \
	          echo "  [mbedtls] ERROR: compilation failed" >&2; \
	          rm -rf $(MBEDTLS_STAGING).tmp; \
	          exit 1; \
	        fi; \
	      done; \
	      pids=""; \
	      running=0; \
	    fi; \
	  done; \
	  for pid in $$pids; do \
	    if ! wait "$$pid"; then \
	      echo "  [mbedtls] ERROR: compilation failed" >&2; \
	      rm -rf $(MBEDTLS_STAGING).tmp; \
	      exit 1; \
	    fi; \
	  done; \
	  if [ -f $(OS01_ROOT)/libc/network/entropy.c ]; then \
	    if ! $(TARGET_CC) $(MBEDTLS_CC_FLAGS) -c $(OS01_ROOT)/libc/network/entropy.c \
	        -o $(MBEDTLS_BUILD_DIR)/os01_entropy.o; then \
	      echo "  [mbedtls] ERROR: failed to compile entropy.c" >&2; \
	      rm -rf $(MBEDTLS_STAGING).tmp; \
	      exit 1; \
	    fi; \
	  fi; \
	  $(LLVM_AR) rcs $(MBEDTLS_STAGING).tmp/usr/lib/libmbedtls.a $(MBEDTLS_BUILD_DIR)/*.o; \
	  cp -R --preserve=timestamps $(MBEDTLS_PRIVATE)/include/mbedtls $(MBEDTLS_STAGING).tmp/usr/include/; \
	  find $(MBEDTLS_STAGING).tmp -type f ! -name manifest | sed 's|^$(MBEDTLS_STAGING).tmp/||' | sort > $(MBEDTLS_STAGING).tmp/manifest; \
	  rm -rf $(MBEDTLS_STAGING); \
	  mv $(MBEDTLS_STAGING).tmp $(MBEDTLS_STAGING); \
	  printf '%s\n' "$$digest" > "$@.receipt"; \
	  touch "$@"; \
	else \
	  echo "  [mbedtls] input unchanged"; \
	fi


# ── zstd adapter (v1.5.7) ─────────────────────────────────────────
# Static libzstd.a staged into $(STAGING_DIR)/zstd with content-gated input
# digest. Compiled freestanding with -DZSTD_DISABLE_ASM=1 -DZSTD_LEGACY_SUPPORT=0
# for both x86_64 and aarch64.
include $(OS01_ROOT)/config/zstd-sources.mk

ZSTD_SRC_DIR   := $(OS01_ROOT)/thirdpart/zstd/lib
ZSTD_BUILD_DIR := $(BUILD_DIR)/thirdparty/zstd-build
ZSTD_STAGING   := $(STAGING_DIR)/zstd
ZSTD_ALL_SRCS  := $(ZSTD_COMMON_SOURCES) $(ZSTD_COMPRESS_SOURCES) $(ZSTD_DECOMPRESS_SOURCES)
ZSTD_CC_FLAGS  := --sysroot=$(STAGING_DIR)/libc -isystem $(STAGING_DIR)/libc/usr/include \
                  -std=gnu11 -O2 -w -ffreestanding -fno-stack-protector \
                  -DZSTD_DISABLE_ASM=1 -DZSTD_LEGACY_SUPPORT=0 \
                  $(if $(filter aarch64-none-elf,$(RUNTIME_TARGET_user)),-fPIE,-fPIE -mcmodel=small -mno-red-zone) \
                  -I$(ZSTD_SRC_DIR) -I$(ZSTD_SRC_DIR)/common

$(STAMPS_DIR)/zstd-install.stamp: $(STAMPS_DIR)/libc-install.stamp FORCE
	@mkdir -p $(STAMPS_DIR) $(RECEIPTS_DIR)
	@digest=$$( { cd $(OS01_ROOT) && \
	  for s in $(ZSTD_ALL_SRCS); do \
	    sha256sum "thirdpart/zstd/lib/$$s"; \
	  done; \
	  for h in $(ZSTD_PUBLIC_HEADERS); do \
	    sha256sum "thirdpart/zstd/lib/$$h"; \
	  done; \
	  sha256sum config/zstd-sources.mk; \
	  if [ -d $(STAGING_DIR)/libc/usr/include ]; then \
	    find $(STAGING_DIR)/libc/usr/include -type f -exec sha256sum {} + 2>/dev/null | sort; \
	  fi; \
	  printf 'compiler: %s\n' "$(TARGET_CC)"; \
	  printf 'toolchain: %s\n' "$$($(TARGET_CC) --version 2>/dev/null | head -1)"; \
	  printf 'flags: %s\n' "$(ZSTD_CC_FLAGS)"; \
	  printf 'ar: %s\n' "$$($(LLVM_AR) --version 2>/dev/null | head -1)"; \
	} | sha256sum | cut -d' ' -f1 ); \
	old=""; \
	if [ -f "$@.receipt" ]; then old=$$(cat "$@.receipt"); fi; \
	if [ "$$digest" != "$$old" ] || [ ! -d "$(ZSTD_STAGING)" ]; then \
	  echo "  [zstd] input changed, rebuilding staging"; \
	  printf '%s\n' "$$digest" > "$(RECEIPTS_DIR)/zstd.input.digest"; \
	  rm -rf $(ZSTD_BUILD_DIR) $(ZSTD_STAGING).tmp; \
	  mkdir -p $(ZSTD_BUILD_DIR) $(ZSTD_STAGING).tmp/usr/lib $(ZSTD_STAGING).tmp/usr/include; \
	  set -e; \
	  jobs=$$(nproc 2>/dev/null || echo 1); \
	  pids=""; \
	  running=0; \
	  for src_file in $(ZSTD_ALL_SRCS); do \
	    src="$(ZSTD_SRC_DIR)/$$src_file"; \
	    obj_name=$$(printf '%s' "$$src_file" | tr '/' '_'); \
	    obj="$(ZSTD_BUILD_DIR)/$${obj_name%.c}.o"; \
	    $(TARGET_CC) $(ZSTD_CC_FLAGS) -c "$$src" -o "$$obj" & \
	    pids="$$pids $$!"; \
	    running=$$((running + 1)); \
	    if [ "$$running" -ge "$$jobs" ]; then \
	      for pid in $$pids; do \
	        if ! wait "$$pid"; then \
	          echo "  [zstd] ERROR: compilation failed" >&2; \
	          rm -rf $(ZSTD_STAGING).tmp; \
	          exit 1; \
	        fi; \
	      done; \
	      pids=""; \
	      running=0; \
	    fi; \
	  done; \
	  for pid in $$pids; do \
	    if ! wait "$$pid"; then \
	      echo "  [zstd] ERROR: compilation failed" >&2; \
	      rm -rf $(ZSTD_STAGING).tmp; \
	      exit 1; \
	    fi; \
	  done; \
	  $(LLVM_AR) rcs $(ZSTD_STAGING).tmp/usr/lib/libzstd.a $(ZSTD_BUILD_DIR)/*.o; \
	  for h in $(ZSTD_PUBLIC_HEADERS); do \
	    cp --preserve=timestamps "$(ZSTD_SRC_DIR)/$$h" "$(ZSTD_STAGING).tmp/usr/include/$$h"; \
	  done; \
	  find $(ZSTD_STAGING).tmp -type f ! -name manifest | sed 's|^$(ZSTD_STAGING).tmp/||' | sort > $(ZSTD_STAGING).tmp/manifest; \
	  rm -rf $(ZSTD_STAGING); \
	  mv $(ZSTD_STAGING).tmp $(ZSTD_STAGING); \
	  printf '%s\n' "$$digest" > "$@.receipt"; \
	  touch "$@"; \
	else \
	  echo "  [zstd] input unchanged"; \
	fi

# ── lz4 adapter (v1.10.0) ─────────────────────────────────────────
# Static liblz4.a staged into $(STAGING_DIR)/lz4. Compiled with
# -DXXH_NAMESPACE=LZ4_ so xxHash symbols never collide with libzstd.a.
include $(OS01_ROOT)/config/lz4-sources.mk

LZ4_SRC_DIR   := $(OS01_ROOT)/thirdpart/lz4/lib
LZ4_BUILD_DIR := $(BUILD_DIR)/thirdparty/lz4-build
LZ4_STAGING   := $(STAGING_DIR)/lz4
LZ4_CC_FLAGS  := --sysroot=$(STAGING_DIR)/libc -isystem $(STAGING_DIR)/libc/usr/include \
                 -std=gnu11 -O2 -w -ffreestanding -fno-stack-protector \
                 -DXXH_NAMESPACE=LZ4_ \
                 $(if $(filter aarch64-none-elf,$(RUNTIME_TARGET_user)),-fPIE,-fPIE -mcmodel=small -mno-red-zone) \
                 -I$(LZ4_SRC_DIR)

$(STAMPS_DIR)/lz4-install.stamp: $(STAMPS_DIR)/libc-install.stamp FORCE
	@mkdir -p $(STAMPS_DIR) $(RECEIPTS_DIR)
	@digest=$$( { cd $(OS01_ROOT) && \
	  for s in $(LZ4_SOURCES); do \
	    sha256sum "thirdpart/lz4/lib/$$s"; \
	  done; \
	  for h in $(LZ4_PUBLIC_HEADERS); do \
	    sha256sum "thirdpart/lz4/lib/$$h"; \
	  done; \
	  sha256sum config/lz4-sources.mk; \
	  if [ -d $(STAGING_DIR)/libc/usr/include ]; then \
	    find $(STAGING_DIR)/libc/usr/include -type f -exec sha256sum {} + 2>/dev/null | sort; \
	  fi; \
	  printf 'compiler: %s\n' "$(TARGET_CC)"; \
	  printf 'toolchain: %s\n' "$$($(TARGET_CC) --version 2>/dev/null | head -1)"; \
	  printf 'flags: %s\n' "$(LZ4_CC_FLAGS)"; \
	  printf 'ar: %s\n' "$$($(LLVM_AR) --version 2>/dev/null | head -1)"; \
	} | sha256sum | cut -d' ' -f1 ); \
	old=""; \
	if [ -f "$@.receipt" ]; then old=$$(cat "$@.receipt"); fi; \
	if [ "$$digest" != "$$old" ] || [ ! -d "$(LZ4_STAGING)" ]; then \
	  echo "  [lz4] input changed, rebuilding staging"; \
	  printf '%s\n' "$$digest" > "$(RECEIPTS_DIR)/lz4.input.digest"; \
	  rm -rf $(LZ4_BUILD_DIR) $(LZ4_STAGING).tmp; \
	  mkdir -p $(LZ4_BUILD_DIR) $(LZ4_STAGING).tmp/usr/lib $(LZ4_STAGING).tmp/usr/include; \
	  set -e; \
	  for src_file in $(LZ4_SOURCES); do \
	    src="$(LZ4_SRC_DIR)/$$src_file"; \
	    name=$$(basename "$$src_file" .c); \
	    if ! $(TARGET_CC) $(LZ4_CC_FLAGS) -c "$$src" -o "$(LZ4_BUILD_DIR)/$$name.o"; then \
	      echo "  [lz4] ERROR: compilation failed" >&2; \
	      rm -rf $(LZ4_STAGING).tmp; \
	      exit 1; \
	    fi; \
	  done; \
	  $(LLVM_AR) rcs $(LZ4_STAGING).tmp/usr/lib/liblz4.a $(LZ4_BUILD_DIR)/*.o; \
	  for h in $(LZ4_PUBLIC_HEADERS); do \
	    cp --preserve=timestamps "$(LZ4_SRC_DIR)/$$h" "$(LZ4_STAGING).tmp/usr/include/$$h"; \
	  done; \
	  find $(LZ4_STAGING).tmp -type f ! -name manifest | sed 's|^$(LZ4_STAGING).tmp/||' | sort > $(LZ4_STAGING).tmp/manifest; \
	  rm -rf $(LZ4_STAGING); \
	  mv $(LZ4_STAGING).tmp $(LZ4_STAGING); \
	  printf '%s\n' "$$digest" > "$@.receipt"; \
	  touch "$@"; \
	else \
	  echo "  [lz4] input unchanged"; \
	fi


# ── sqlite3 adapter (v3.55.0): lock-selected legacy or external ──
# External mode imports sqlite3-dev from the lock-selected pilot package
# (tools/pkg/materialize.py); legacy mode keeps the old fetch + compile path.
ifeq ($(filter legacy external,$(PKG_SQLITE3_SOURCE)),)
$(error cannot determine sqlite3 source from $(PKG_LOCK) target $(PKG_LOCK_TARGET) (got '$(PKG_SQLITE3_SOURCE)'))
endif
ifeq ($(PKG_SQLITE3_SOURCE),external)
SQLITE3_STAGING := $(STAGING_DIR)/sqlite3
$(STAMPS_DIR)/sqlite3-install.stamp: $(STAMPS_DIR)/libc-install.stamp $(PKG_STAMP_DIR)/sqlite3.stamp FORCE
	@mkdir -p $(STAMPS_DIR) $(RECEIPTS_DIR)
	@src="$(PKG_PKG_ROOT)/sqlite3/sqlite3-dev"; \
	digest=$$( { sha256sum "$$src/usr/lib/libsqlite3.a" "$$src/usr/include/sqlite3.h" "$$src/usr/include/sqlite3ext.h" "$(PKG_LOCK)"; } | sha256sum | cut -d' ' -f1 ); \
	old=""; \
	if [ -f "$@.receipt" ]; then old=$$(cat "$@.receipt"); fi; \
	if [ "$$digest" != "$$old" ] || [ ! -d "$(SQLITE3_STAGING)" ]; then \
	  echo "  [sqlite3] importing external sqlite3-dev into staging"; \
	  rm -rf "$(SQLITE3_STAGING)".tmp; \
	  mkdir -p "$(SQLITE3_STAGING)".tmp/usr/lib "$(SQLITE3_STAGING)".tmp/usr/include; \
	  set -e; \
	  for f in "$$src/usr/lib/libsqlite3.a" "$$src/usr/include/sqlite3.h" "$$src/usr/include/sqlite3ext.h"; do \
	    test -f "$$f" || { echo "ERROR: missing materialized sqlite3-dev file $$f" >&2; exit 1; }; \
	  done; \
	  cp -p "$$src/usr/lib/libsqlite3.a" "$(SQLITE3_STAGING)".tmp/usr/lib/libsqlite3.a; \
	  cp -p "$$src/usr/include/sqlite3.h" "$(SQLITE3_STAGING)".tmp/usr/include/sqlite3.h; \
	  cp -p "$$src/usr/include/sqlite3ext.h" "$(SQLITE3_STAGING)".tmp/usr/include/sqlite3ext.h; \
	  find "$(SQLITE3_STAGING)".tmp -type f ! -name manifest | sed 's|^$(SQLITE3_STAGING).tmp/||' | sort > "$(SQLITE3_STAGING)".tmp/manifest; \
	  rm -rf "$(SQLITE3_STAGING)"; \
	  mv "$(SQLITE3_STAGING)".tmp "$(SQLITE3_STAGING)"; \
	  printf '%s\n' "$$digest" > "$@.receipt"; \
	  touch "$@"; \
	else \
	  echo "  [sqlite3] external sqlite3-dev staging unchanged"; \
	fi
else
# Static libsqlite3.a + public headers (sqlite3.h, sqlite3ext.h) staged into
# $(STAGING_DIR)/sqlite3 with content-gated input digest. Upstream amalgamation
# is fetched and SHA-256-verified on demand by scripts/fetch_sqlite3.py.
-include $(OS01_ROOT)/thirdpart/sqlite3.manifest
include $(OS01_ROOT)/config/sqlite3/sqlite3-flags.mk

SQLITE3_SRC_DIR   := $(OS01_ROOT)/$(SQLITE3_SOURCE)
SQLITE3_BUILD_DIR := $(BUILD_DIR)/thirdparty/sqlite3-build
SQLITE3_STAGING   := $(STAGING_DIR)/sqlite3
# Shared fetch stamp (rule in sqlite3.mk): the sysroot stage and the CLI
# build both need the amalgamation present before make resolves sources.
SQLITE3_FETCH_STAMP ?= $(STAMPS_DIR)/sqlite3-fetch.stamp
SQLITE3_LIB_CFLAGS := --sysroot=$(STAGING_DIR)/libc -isystem $(STAGING_DIR)/libc/usr/include \
                      -std=gnu11 -O2 -w -ffreestanding -fno-builtin -fno-stack-protector \
                      -fno-asynchronous-unwind-tables -fno-unwind-tables \
                      -ffunction-sections -fdata-sections \
                      $(if $(filter aarch64-none-elf,$(RUNTIME_TARGET_user)),-fPIE,-fPIE -mcmodel=small -mno-red-zone) \
                      $(SQLITE3_FEATURE_DEFS) \
                      -I$(SQLITE3_SRC_DIR)

$(STAMPS_DIR)/sqlite3-install.stamp: $(STAMPS_DIR)/libc-install.stamp $(SQLITE3_FETCH_STAMP) FORCE
	@mkdir -p $(STAMPS_DIR) $(RECEIPTS_DIR)
	@digest=$$( { cd $(OS01_ROOT) && \
	  sha256sum "$(SQLITE3_SOURCE)/sqlite3.c"; \
	  for h in $(SQLITE3_PUBLIC_HEADERS); do \
	    sha256sum "$(SQLITE3_SOURCE)/$$h"; \
	  done; \
	  sha256sum thirdpart/sqlite3.manifest config/sqlite3/sqlite3-flags.mk; \
	  if [ -d $(STAGING_DIR)/libc/usr/include ]; then \
	    find $(STAGING_DIR)/libc/usr/include -type f -exec sha256sum {} + 2>/dev/null | sort; \
	  fi; \
	  printf 'compiler: %s\n' "$(TARGET_CC)"; \
	  printf 'toolchain: %s\n' "$$($(TARGET_CC) --version 2>/dev/null | head -1)"; \
	  printf 'flags: %s\n' "$(SQLITE3_LIB_CFLAGS)"; \
	  printf 'ar: %s\n' "$$($(LLVM_AR) --version 2>/dev/null | head -1)"; \
	} | sha256sum | cut -d' ' -f1 ); \
	old=""; \
	if [ -f "$@.receipt" ]; then old=$$(cat "$@.receipt"); fi; \
	if [ "$$digest" != "$$old" ] || [ ! -d "$(SQLITE3_STAGING)" ]; then \
	  echo "  [sqlite3] input changed, rebuilding libsqlite3.a staging"; \
	  printf '%s\n' "$$digest" > "$(RECEIPTS_DIR)/sqlite3.input.digest"; \
	  rm -rf $(SQLITE3_BUILD_DIR) $(SQLITE3_STAGING).tmp; \
	  mkdir -p $(SQLITE3_BUILD_DIR) $(SQLITE3_STAGING).tmp/usr/lib $(SQLITE3_STAGING).tmp/usr/include; \
	  set -e; \
	  if ! $(TARGET_CC) $(SQLITE3_LIB_CFLAGS) -c "$(SQLITE3_SRC_DIR)/sqlite3.c" -o "$(SQLITE3_BUILD_DIR)/sqlite3.o"; then \
	    echo "  [sqlite3] ERROR: compilation failed" >&2; \
	    rm -rf $(SQLITE3_STAGING).tmp; \
	    exit 1; \
	  fi; \
	  $(LLVM_AR) rcs $(SQLITE3_STAGING).tmp/usr/lib/libsqlite3.a $(SQLITE3_BUILD_DIR)/sqlite3.o; \
	  for h in $(SQLITE3_PUBLIC_HEADERS); do \
	    cp --preserve=timestamps "$(SQLITE3_SRC_DIR)/$$h" "$(SQLITE3_STAGING).tmp/usr/include/$$h"; \
	  done; \
	  find $(SQLITE3_STAGING).tmp -type f ! -name manifest | sed 's|^$(SQLITE3_STAGING).tmp/||' | sort > $(SQLITE3_STAGING).tmp/manifest; \
	  rm -rf $(SQLITE3_STAGING); \
	  mv $(SQLITE3_STAGING).tmp $(SQLITE3_STAGING); \
	  printf '%s\n' "$$digest" > "$@.receipt"; \
	  touch "$@"; \
	else \
	  echo "  [sqlite3] input unchanged"; \
	fi

endif # external vs legacy sqlite3 adapter

# ── compat-libs staging (R8) ─────────────────────────────────────
# librt.a stub for the BusyBox link — staged ONLY here and assembled into
# the generation by the publisher; the BusyBox recipe no longer creates
# it. The stub archive is built from an empty TU inside $(BUILD_DIR)
# (no /tmp).
#
# libm.a is NOT a compat stub any more: the real archive is staged by
# the libc stage (usr/lib/libm.a, built from the vendored musl math
# subset).  A leftover stub here would collide with it in the generation
# assembler ("ERROR: duplicate destination in generation"), so the old
# stub is removed BEFORE the manifest is written.
$(STAMPS_DIR)/compat-libs-install.stamp: FORCE
	@mkdir -p $(STAGING_DIR)/compat-libs/usr/lib
	@rm -f $(STAGING_DIR)/compat-libs/usr/lib/libm.a
	@if [ ! -f $(STAGING_DIR)/compat-libs/usr/lib/librt.a ]; then \
	  printf '' > $(BUILD_DIR)/.compat-libs-stub.c; \
	  $(TARGET_CC) -c -x c $(BUILD_DIR)/.compat-libs-stub.c -o $(BUILD_DIR)/.compat-libs-stub.o 2>/dev/null; \
	  $(LLVM_AR) rcs $(STAGING_DIR)/compat-libs/usr/lib/librt.a $(BUILD_DIR)/.compat-libs-stub.o; \
	  rm -f $(BUILD_DIR)/.compat-libs-stub.c $(BUILD_DIR)/.compat-libs-stub.o; \
	fi
	@find $(STAGING_DIR)/compat-libs -type f ! -name manifest | sed 's|^$(STAGING_DIR)/compat-libs/||' | sort > $(STAGING_DIR)/compat-libs/manifest
	@digest=$$($(call staging_digest,$(STAGING_DIR)/compat-libs)); \
	old=""; \
	if [ -f "$@.receipt" ]; then old=$$(cat "$@.receipt"); fi; \
	if [ "$$digest" != "$$old" ]; then \
	  echo "  [staging] compat-libs content changed"; \
	  printf '%s\n' "$$digest" > "$@.receipt"; \
	  touch "$@"; \
	else \
	  echo "  [staging] compat-libs content unchanged"; \
	fi

# ── Generation assembly + publish (R2/R3/R9) ─────────────────────
# While holding the publish lock: allocate the next generation id (atomic
# temp+rename counter), copy ONLY manifest-listed files from each staging
# tree into an empty generation dir (failing on duplicate destinations),
# verify every manifest path landed, then atomically re-point the $(SYSROOT)
# symlink and touch the stamp. A shell trap releases the lock in every path.
#
# Two contract points the header-level incremental rebuild (roadmap Parked
# refinement) depends on:
# 1. `cp -p` — generation files inherit the staging trees' (source-tree)
#    mtimes. Compiles reference headers through the $(SYSROOT) symlink, so
#    a republish whose content is unchanged must NOT look newer to make,
#    and a changed header must look exactly as new as its source edit.
# 2. Lease wait — the kernel/user artifact recipes compile through the
#    symlink under a generation read lease; while any lease is active the
#    publish waits (bounded, same 60 s budget as the lock) instead of
#    swapping headers mid-build.
$(SYSROOT_STAMP): $(SYSROOT_STAMP_PREREQS)
	@mkdir -p $(dir $@) $(SYSROOT_GENERATIONS_DIR) $(LEASES_DIR)
	@set -e; \
	$(call os01_acquire_publish_lock) \
	j=0; \
	while [ -n "$$(ls -1 "$(LEASES_DIR)" 2>/dev/null | head -1)" ]; do \
	  j=$$((j+1)); \
	  if [ $$j -ge 600 ]; then \
	    echo "ERROR: sysroot generation leases still held after 60s:"; \
	    ls -1 "$(LEASES_DIR)" 2>/dev/null; \
	    exit 1; \
	  fi; \
	  sleep 0.1; \
	done; \
	id=$$(cat "$(SYSROOT_GENERATIONS_DIR)/next-generation" 2>/dev/null || echo 0); \
	next=$$((id+1)); \
	printf '%s\n' "$$next" > "$(SYSROOT_GENERATIONS_DIR)/next-generation.tmp"; \
	mv -f "$(SYSROOT_GENERATIONS_DIR)/next-generation.tmp" "$(SYSROOT_GENERATIONS_DIR)/next-generation"; \
	gen="$(SYSROOT_GENERATIONS_DIR)/$$id"; \
	mkdir -p "$$gen"; \
	for comp in $(SYSROOT_STAGES); do \
	  mf="$(STAGING_DIR)/$$comp/manifest"; \
	  if [ ! -f "$$mf" ]; then echo "ERROR: missing manifest $$mf"; exit 1; fi; \
	  while IFS= read -r rel; do \
	    [ -n "$$rel" ] || continue; \
	    dest="$$gen/$$rel"; \
	    if [ -e "$$dest" ]; then echo "ERROR: duplicate destination in generation: $$rel"; exit 1; fi; \
	    mkdir -p "$$(dirname "$$dest")"; \
	    cp -p "$(STAGING_DIR)/$$comp/$$rel" "$$dest"; \
	  done < "$$mf"; \
	  while IFS= read -r rel; do \
	    [ -n "$$rel" ] || continue; \
	    if [ ! -f "$$gen/$$rel" ]; then echo "ERROR: missing $$rel in generation $$id"; exit 1; fi; \
	  done < "$$mf"; \
	done; \
	rm -f "$(BUILD_DIR)/.sysroot.next"; \
	ln -s "sysroot-generations/$$id" "$(BUILD_DIR)/.sysroot.next"; \
	mv -Tf "$(BUILD_DIR)/.sysroot.next" "$(SYSROOT)"; \
	touch "$@"; \
	echo "  [sysroot] published generation $$id -> $(SYSROOT)"

endif
