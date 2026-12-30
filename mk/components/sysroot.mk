# ── Sysroot generation publisher — the single writer ─────────────
# (spec: mk/components/sysroot.mk). Consumes the component staging trees
# (kernel-headers, libc, external library stages, compat-libs) and assembles an immutable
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
SYSROOT_STAGES ?= kernel-headers libc libinput libgfx libwm libui gui mbedtls zstd lz4 zlib sqlite3 compat-libs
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
	@# The staged header set no longer depends on any test flavor
	@# (uapi/fb_test.h is staged unconditionally), so the key is pure
	@# content + arch.
	@in_key=$$( { find $(OS01_ROOT)/kernel/include $(OS01_ROOT)/shared/include -type f -exec sha256sum {} + 2>/dev/null | sort; printf 'arch: %s\n' "$(SYSROOT_ARCH)"; } | sha256sum | cut -d' ' -f1 ); \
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

.PHONY: print-debt-libc-sources
print-debt-libc-sources:
	@$(call os01_submake_cmd,libc,-s --no-print-directory print-debt-libc-sources ARCH=$(SYSROOT_ARCH) $(OS01_SUBMAKE_ARGS))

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
                                    $(STAMPS_DIR)/libc-install.stamp \
                                    $(PKG_STAMP_DIR)/freetype.stamp FORCE
	@mkdir -p $(dir $@) $(RECEIPTS_DIR)
	@in_key=$$( { \
	  find $(OS01_ROOT)/libgfx -type f -exec sha256sum {} + 2>/dev/null | sort; \
	  if [ -f "$(PKG_PKG_ROOT)/freetype/materialize.json" ]; then sha256sum "$(PKG_PKG_ROOT)/freetype/materialize.json"; fi; \
	  if [ -d "$(PKG_PKG_ROOT)/freetype/freetype-dev" ]; then find "$(PKG_PKG_ROOT)/freetype/freetype-dev" -type f -exec sha256sum {} + 2>/dev/null | sort; fi; \
	  if [ -f "$(STAMPS_DIR)/libc-install.stamp.receipt" ]; then cat "$(STAMPS_DIR)/libc-install.stamp.receipt"; fi; \
	  if [ -f "$(STAMPS_DIR)/kernel-headers-install.stamp.receipt" ]; then cat "$(STAMPS_DIR)/kernel-headers-install.stamp.receipt"; fi; \
	  printf 'toolchain: %s\n' "$$($(CLANG) --version 2>/dev/null | head -1)"; \
	  printf 'launcher: %s\n' "$(COMPILER_LAUNCHER)"; \
	  printf 'user_cflags: %s\n' "$(RUNTIME_CFLAGS_user)"; \
	} | sha256sum | cut -d' ' -f1 ); \
	$(call staging_stamp_tail,libgfx,libgfx,install,FREETYPE_STAGE="$(PKG_PKG_ROOT)/freetype/freetype-dev" LIBGFX_INPUT_KEY="$$in_key")

# ── libwm staging (GUI-5b) ───────────────────────────────────────
$(STAMPS_DIR)/libwm-install.stamp: $(STAMPS_DIR)/libc-install.stamp $(STAMPS_DIR)/lz4-install.stamp FORCE
	@mkdir -p $(dir $@) $(RECEIPTS_DIR)
	@in_key=$$( { \
	  find $(OS01_ROOT)/libwm -type f -exec sha256sum {} + 2>/dev/null | sort; \
	  if [ -f "$(STAGING_DIR)/lz4/usr/include/lz4/lz4.c" ]; then sha256sum "$(STAGING_DIR)/lz4/usr/include/lz4/lz4.c"; fi; \
	  if [ -f "$(STAMPS_DIR)/libc-install.stamp.receipt" ]; then cat "$(STAMPS_DIR)/libc-install.stamp.receipt"; fi; \
	  printf 'toolchain: %s\n' "$$($(CLANG) --version 2>/dev/null | head -1)"; \
	  printf 'launcher: %s\n' "$(COMPILER_LAUNCHER)"; \
	  printf 'user_cflags: %s\n' "$(RUNTIME_CFLAGS_user)"; \
	} | sha256sum | cut -d' ' -f1 ); \
	$(call staging_stamp_tail,libwm,libwm,install,)

# ── libinput staging ─────────────────────────────────────────────
$(STAMPS_DIR)/libinput-install.stamp: $(STAMPS_DIR)/kernel-headers-install.stamp $(STAMPS_DIR)/libc-install.stamp FORCE
	@mkdir -p $(STAMPS_DIR)
	@in_key=$$({ \
	  find $(OS01_ROOT)/libinput -type f -exec sha256sum {} + 2>/dev/null | sort; \
	  if [ -f "$(STAMPS_DIR)/kernel-headers-install.stamp.receipt" ]; then cat "$(STAMPS_DIR)/kernel-headers-install.stamp.receipt"; fi; \
	  if [ -f "$(STAMPS_DIR)/libc-install.stamp.receipt" ]; then cat "$(STAMPS_DIR)/libc-install.stamp.receipt"; fi; \
	  printf 'profile=%s\n' "$(PROFILE_NAME)"; \
	  printf 'cc=%s\n' "$$($(EFFECTIVE_CC) --version 2>/dev/null | head -1)"; \
	} | sha256sum | awk '{print $$1}'); \
	$(call staging_stamp_tail,libinput,libinput,install,)

# ── libui staging (GUI-7A/7B) ────────────────────────────────────
$(STAMPS_DIR)/libui-install.stamp: $(STAMPS_DIR)/kernel-headers-install.stamp \
                                   $(STAMPS_DIR)/libc-install.stamp \
                                   $(STAMPS_DIR)/libgfx-install.stamp \
                                   $(STAMPS_DIR)/libwm-install.stamp FORCE
	@mkdir -p $(STAMPS_DIR)
	@in_key=$$({ \
	  find $(OS01_ROOT)/libui -type f -exec sha256sum {} + 2>/dev/null | sort; \
	  if [ -f "$(STAMPS_DIR)/libc-install.stamp.receipt" ]; then cat "$(STAMPS_DIR)/libc-install.stamp.receipt"; fi; \
	  if [ -f "$(STAMPS_DIR)/libgfx-install.stamp.receipt" ]; then cat "$(STAMPS_DIR)/libgfx-install.stamp.receipt"; fi; \
	  if [ -f "$(STAMPS_DIR)/libwm-install.stamp.receipt" ]; then cat "$(STAMPS_DIR)/libwm-install.stamp.receipt"; fi; \
	  printf 'profile=%s\n' "$(PROFILE_NAME)"; \
	  printf 'cc=%s\n' "$$($(EFFECTIVE_CC) --version 2>/dev/null | head -1)"; \
	  printf 'launcher=%s\n' "$(COMPILER_LAUNCHER)"; \
	  printf 'flags=%s\n' "$(RUNTIME_CFLAGS_user)"; \
	} | sha256sum | awk '{print $$1}'); \
	$(call staging_stamp_tail,libui,libui,install,)

# ── libgui staging ───────────────────────────────────────────────
$(STAMPS_DIR)/gui-install.stamp: $(STAMPS_DIR)/kernel-headers-install.stamp \
                                 $(STAMPS_DIR)/libc-install.stamp \
                                 $(STAMPS_DIR)/libinput-install.stamp \
                                 $(STAMPS_DIR)/libgfx-install.stamp \
                                 $(STAMPS_DIR)/libwm-install.stamp FORCE
	@mkdir -p $(dir $@) $(RECEIPTS_DIR)
	@in_key=$$( { \
	  find $(OS01_ROOT)/libgui -type f -exec sha256sum {} + 2>/dev/null | sort; \
	  if [ -f "$(STAMPS_DIR)/libc-install.stamp.receipt" ]; then cat "$(STAMPS_DIR)/libc-install.stamp.receipt"; fi; \
	  if [ -f "$(STAMPS_DIR)/libinput-install.stamp.receipt" ]; then cat "$(STAMPS_DIR)/libinput-install.stamp.receipt"; fi; \
	  if [ -f "$(STAMPS_DIR)/libgfx-install.stamp.receipt" ]; then cat "$(STAMPS_DIR)/libgfx-install.stamp.receipt"; fi; \
	  if [ -f "$(STAMPS_DIR)/libwm-install.stamp.receipt" ]; then cat "$(STAMPS_DIR)/libwm-install.stamp.receipt"; fi; \
	  printf 'toolchain: %s\n' "$$($(CLANG) --version 2>/dev/null | head -1)"; \
	  printf 'launcher: %s\n' "$(COMPILER_LAUNCHER)"; \
	  printf 'user_cflags: %s\n' "$(RUNTIME_CFLAGS_user)"; \
	} | sha256sum | cut -d' ' -f1 ); \
	$(call staging_stamp_tail,gui,libgui,install,)

# ── mbedTLS / zstd / lz4 / zlib adapters: locked external target outputs ──
# Target libraries and headers are imported from the materialized external
# package stages.  Host outputs are never used here: the lock records the
# target/host domain and P rejects swapped outputs.
define import_locked_stage
	@mkdir -p $(STAMPS_DIR) $(RECEIPTS_DIR)
	@src="$(PKG_PKG_ROOT)/$(1)/$(2)/usr"; \
	test -d "$$src" || { echo "ERROR: missing materialized $(1):$(2) at $$src" >&2; exit 1; }; \
	test -f "$$src/lib/$(3)" || { echo "ERROR: missing materialized target library $(1):$(2)/usr/lib/$(3)" >&2; exit 1; }; \
	digest=$$( find "$$src" -type f -exec sha256sum {} + | sort | sha256sum | cut -d' ' -f1 ); \
	old=""; if [ -f "$@.receipt" ]; then old=$$(cat "$@.receipt"); fi; \
	if [ "$$digest" != "$$old" ] || [ ! -d "$(STAGING_DIR)/$(1)" ]; then \
	  echo "  [$(1)] importing external $(2) into staging"; \
	  rm -rf "$(STAGING_DIR)/$(1)".tmp; mkdir -p "$(STAGING_DIR)/$(1)".tmp; \
	  cp -R "$$src" "$(STAGING_DIR)/$(1)".tmp/; \
	  find "$(STAGING_DIR)/$(1)".tmp -type f ! -name manifest | sed 's|^$(STAGING_DIR)/$(1).tmp/||' | sort > "$(STAGING_DIR)/$(1)".tmp/manifest; \
	  rm -rf "$(STAGING_DIR)/$(1)"; \
	  mv "$(STAGING_DIR)/$(1)".tmp "$(STAGING_DIR)/$(1)"; \
	  printf '%s\n' "$$digest" > "$@.receipt"; \
	  touch "$@"; \
	else \
	  echo "  [$(1)] external $(2) staging unchanged"; \
	fi
endef

$(STAMPS_DIR)/mbedtls-install.stamp: $(STAMPS_DIR)/libc-install.stamp $(PKG_STAMP_DIR)/mbedtls.stamp FORCE
	$(call import_locked_stage,mbedtls,mbedtls-dev,libmbedtls.a)

$(STAMPS_DIR)/zstd-install.stamp: $(STAMPS_DIR)/libc-install.stamp $(PKG_STAMP_DIR)/zstd.stamp FORCE
	$(call import_locked_stage,zstd,zstd-dev,libzstd.a)

$(STAMPS_DIR)/lz4-install.stamp: $(STAMPS_DIR)/libc-install.stamp $(PKG_STAMP_DIR)/lz4.stamp FORCE
	$(call import_locked_stage,lz4,lz4-dev,liblz4.a)

$(STAMPS_DIR)/zlib-install.stamp: $(STAMPS_DIR)/libc-install.stamp $(PKG_STAMP_DIR)/zlib.stamp FORCE
	$(call import_locked_stage,zlib,zlib-dev,libz.a)


# ── sqlite3 adapter (v3.55.0): locked external package ─────────
# Imports sqlite3-dev from the lock-selected external package
# (tools/pkg/materialize.py). Only the external lock source is accepted.
ifeq ($(PKG_SQLITE3_SOURCE),external)
else
$(error sqlite3 source must be external from $(PKG_LOCK) target $(PKG_LOCK_TARGET) (got '$(PKG_SQLITE3_SOURCE)'))
endif

SQLITE3_STAGING := $(STAGING_DIR)/sqlite3
$(STAMPS_DIR)/sqlite3-install.stamp: $(STAMPS_DIR)/libc-install.stamp $(PKG_STAMP_DIR)/sqlite3.stamp FORCE
	@mkdir -p $(STAMPS_DIR) $(RECEIPTS_DIR)
	@src="$(PKG_PKG_ROOT)/sqlite3/sqlite3-dev"; \
	digest=$$( { sha256sum "$$src/usr/lib/libsqlite3.a" "$$src/usr/include/sqlite3.h" "$$src/usr/include/sqlite3ext.h"; } | sha256sum | cut -d' ' -f1 ); \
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
