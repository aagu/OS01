# ── Image / rootfs contract ───────────────────────────────────
# image.mk only consumes artifacts — it never calls kernel/libc/user builds
# (spec: component boundary). Both x86_64 and aarch64 disk images are built
# into a fresh staging tree ($(ROOTFS_STAGING)) from the version-controlled
# rootfs manifest (config/rootfs.mk) — except the aarch64 selftest variant,
# which uses a minimal marker-only manifest; mkdisk then fills a GPT
# dual-partition image (ESP FAT32 + ext2 rootfs) from the generated manifest.

# ── UEFI firmware acquisition (shared: x86 OVMF + aarch64 QEMU_EFI) ──
# One canned recipe for both per-arch firmware rules (this file's aarch64
# rule below and the x86 OVMF rule in mk/components/run.mk). The contract:
# the *_SOURCE variable accepts ONLY an https:// URL (wget to "$@.tmp", then
# an atomic rename) or an existing absolute local file path (content-guarded
# copy). Every other value — relative path, bad scheme, missing file — is
# rejected with a clear error BEFORE any download/copy. wget's exit status
# is checked via set -e, so a failed download never leaves a half-written
# file (and never reaches the mv). Never calls boot/uefi for firmware.
#   $(1) = NAME of the *_SOURCE variable (indirect, so the error messages
#          spell the variable the user actually set); the target path is $@
# Every newline in the body is backslash-escaped, so the expansion stays one
# logical shell line (same shape as os01_submake_cmd); call sites keep a
# single @-prefixed recipe line. Capability gates stay at the call sites —
# on a profile whose firmware variable is undefined an unguarded rule would
# expand to an empty-target rule with a recipe (a make-version-sensitive
# parse hazard).
define firmware_fetch_cmd
set -e; \
mkdir -p "$(dir $@)"; \
case "$($(1))" in \
https://*) \
  wget -q -O "$@.tmp" "$($(1))"; \
  mv "$@.tmp" "$@";; \
/*) \
  test -f "$($(1))" || { \
    echo "ERROR: $(1) '$($(1))' is not an existing file" >&2; \
    exit 1; }; \
  cmp -s "$($(1))" "$@" || cp "$($(1))" "$@";; \
*) \
  echo "ERROR: $(1) '$($(1))' must be an https:// URL or an existing absolute local file path" >&2; \
  exit 1;; \
esac
endef

# aarch64-only companion: QEMU `virt` machine cfi.pflash01 requires the
# block backend to be exactly 64 MiB (67108864 bytes) — edk2-nightly
# distributes the combined CODE+VARS image either pre-padded or code-only
# (~2-3 MiB), and any source file smaller than 64 MiB causes qemu to abort
# with `requires 67108864 bytes, pflash0 block backend provides N bytes`.
# Normalize the size after every fetch/copy so the QEMU topology in
# mk/components/run.mk works regardless of upstream packaging. The x86 OVMF
# rule does not need this step.
define firmware_size_normalize_64m
sz="$$(stat -c '%s' "$@")"; \
if [ "$$sz" != "67108864" ]; then \
  echo "  [aarch64-uefi] QEMU_EFI.fd is $$sz bytes, truncating/padding to 64 MiB for cfi.pflash01"; \
  truncate -s 64M "$@"; \
fi
endef

# ── Host mkdisk binary (profile-private: build/<profile>/host-tools) ──
HOST_MKDISK := $(BUILD_DIR)/host-tools/mkdisk

$(HOST_MKDISK): tools/mkdisk.c tools/Makefile
	@mkdir -p $(dir $@)
	@$(MAKE) -C tools HOST_TOOLS_DIR=$(BUILD_DIR)/host-tools

ifeq ($(filter rootfs,$(PROFILE_CAPABILITIES)),rootfs)

# ── Variant-scoped image dirs & per-arch packaging parameters ──
# Set-scoped image roots. IMAGE_SET_ROOT comes from mk/project.mk (the
# default set keeps build/<profile>/image; non-default sets live under
# build/<profile>/image/sets/<set>), so different sets never share a
# writable test disk, staging tree or manifest. Recompute the same value
# here as a fallback for direct component includes.
IMAGE_SET_DEFAULT ?= base
ifeq ($(origin IMAGE_SET),undefined)
IMAGE_SET := $(IMAGE_SET_DEFAULT)
endif
IMAGE_SET_ROOT ?= $(BUILD_DIR)/image$(if $(filter $(IMAGE_SET),$(IMAGE_SET_DEFAULT)),,/sets/$(IMAGE_SET))

# NORMAL_IMAGE is the fixed normal-image path of this image set — the
# project-root disk.img compat copy and the test-integrity before/after
# checks always use it.
NORMAL_IMAGE     := $(IMAGE_SET_ROOT)/disk.img
NORMAL_IMAGE_DIR := $(IMAGE_SET_ROOT)

IMAGE_SUBDIR     ?= $(IMAGE_VARIANT)
IMAGE_DIR        := $(IMAGE_SET_ROOT)$(if $(IMAGE_SUBDIR),/$(IMAGE_SUBDIR))
DISK_IMG         := $(IMAGE_DIR)/disk.img

ifdef AARCH64_PLATFORM
IMAGE_UEFI_APP        := $(BUILD_DIR)/artifacts/uefi/BOOTAA64.EFI
IMAGE_KERNEL_ARTIFACT := $(if $(filter 1,$(KERNEL_LOCKDEP)),$(BUILD_DIR)/artifacts/kernel/$(KERNEL_VARIANT)/kernel.elf,$(BUILD_DIR)/artifacts/kernel.elf)
IMAGE_KERNEL_SRC      := $(if $(filter selftest lockdep,$(IMAGE_VARIANT)),$(KERNEL_BUILD_DIR)/kernel.elf,$(IMAGE_KERNEL_ARTIFACT))
IMAGE_MKDISK_EXTRA_ARGS := --esp-kernel kernel.elf --esp-config $(AARCH64_ESP_CONFIG)
IMAGE_EXTRA_DEPS      := $(if $(filter qemu-virt,$(AARCH64_PLATFORM)),$(AARCH64_UEFI_FIRMWARE)) $(AARCH64_ESP_CONFIG)
else
IMAGE_UEFI_APP        := $(UEFI_EFI)
IMAGE_KERNEL_ARTIFACT := $(KERNEL_ARTIFACT)
IMAGE_KERNEL_SRC      := $(KERNEL_ARTIFACT)
IMAGE_MKDISK_EXTRA_ARGS :=
IMAGE_EXTRA_DEPS      :=
endif

ROOTFS_STAGING  := $(IMAGE_DIR)/rootfs.next
ROOTFS_MANIFEST := $(IMAGE_DIR)/rootfs.manifest

# ── Rootfs manifest ───────────────────────────────────────────
# config/rootfs.mk is version-controlled and lists every image input as
# dest=source:mode (files) and dest=target (BusyBox applet symlinks).
include $(OS01_ROOT)/config/rootfs.mk

# ── D05: Doom asset artifact rule ─────────────────────────────
DOOM_ASSET_DIR   := $(BUILD_DIR)/doom-assets
DOOM_ASSET_STAMP := $(DOOM_ASSET_DIR)/.doom_assets.stamp
DOOM_ASSET_KEY   := $(DOOM_ASSET_DIR)/.doom_assets.key

$(DOOM_ASSET_KEY): export OS01_DOOM_ASSET_IWAD = $(value DOOM_IWAD)
$(DOOM_ASSET_KEY): export OS01_DOOM_ASSET_SHA256 = $(value DOOM_IWAD_SHA256)
$(DOOM_ASSET_KEY): export OS01_DOOM_ASSET_LICENSE = $(value DOOM_IWAD_LICENSE)
$(DOOM_ASSET_KEY): export OS01_DOOM_ASSET_SOURCE = $(value DOOM_IWAD_SOURCE)
$(DOOM_ASSET_KEY): FORCE
	@mkdir -p $(dir $@)
	@python3 -c 'import os, sys; [sys.stdout.write(k.lower() + "=" + os.environ.get("OS01_DOOM_ASSET_" + k, "") + "\n") for k in ["IWAD", "SHA256", "LICENSE", "SOURCE"]]' > $@.new
	@cmp -s $@.new $@ && rm -f $@.new || mv $@.new $@

$(DOOM_ASSET_STAMP): export OS01_DOOM_ASSET_IWAD = $(value DOOM_IWAD)
$(DOOM_ASSET_STAMP): export OS01_DOOM_ASSET_SHA256 = $(value DOOM_IWAD_SHA256)
$(DOOM_ASSET_STAMP): export OS01_DOOM_ASSET_LICENSE = $(value DOOM_IWAD_LICENSE)
$(DOOM_ASSET_STAMP): export OS01_DOOM_ASSET_SOURCE = $(value DOOM_IWAD_SOURCE)

DOOM_ASSET_REAL_DEPS := $(if $(filter 4,$(DOOM_ASSET_COUNT)),$(strip $(value DOOM_IWAD)) $(strip $(value DOOM_IWAD_LICENSE)))

$(DOOM_ASSET_STAMP): $(DOOM_ASSET_KEY) $(OS01_ROOT)/scripts/prepare_doom_assets.py $(DOOM_ASSET_REAL_DEPS)
ifeq ($(DOOM_ASSET_COUNT),4)
	@mkdir -p $(dir $@)
	python3 $(OS01_ROOT)/scripts/prepare_doom_assets.py --from-env --output-dir $(DOOM_ASSET_DIR)
else
	@echo "ERROR: doom-assets target requires all four variables (DOOM_IWAD, DOOM_IWAD_SHA256, DOOM_IWAD_LICENSE, DOOM_IWAD_SOURCE)" >&2
	@exit 1
endif

.PHONY: doom-assets
doom-assets: $(DOOM_ASSET_STAMP)

# ── D06: Doom engine notice artifact rule ─────────────────────
# Notice artifacts are generated by the locked external doomgeneric recipe
# and copied from its materialized stage; the legacy thirdpart manifest is
# no longer consulted.
DOOM_NOTICE_DIR := $(BUILD_DIR)/doom-notice
DOOM_NOTICE_STAMP := $(DOOM_NOTICE_DIR)/.doom_notice.stamp
DOOM_PKG_STAGE := $(PKG_PKG_ROOT)/doomgeneric/doomgeneric-dev

$(DOOM_NOTICE_STAMP): $(PKG_STAMP_DIR)/doomgeneric.stamp
	@src="$(DOOM_PKG_STAGE)"; \
	test -f "$$src/usr/share/licenses/doom/LICENSE" || { echo "ERROR: missing doomgeneric LICENSE in $$src" >&2; exit 1; }; \
	test -f "$$src/usr/share/doc/doom/SOURCE.txt" || { echo "ERROR: missing doomgeneric SOURCE.txt in $$src" >&2; exit 1; }; \
	test -f "$$src/usr/share/doc/doom/PATCHES.txt" || { echo "ERROR: missing doomgeneric PATCHES.txt in $$src" >&2; exit 1; }; \
	rm -rf "$(DOOM_NOTICE_DIR)"; \
	mkdir -p "$(DOOM_NOTICE_DIR)"; \
	cp -R "$$src/usr/share/doc/doom/." "$(DOOM_NOTICE_DIR)/"; \
	cp "$$src/usr/share/licenses/doom/LICENSE" "$(DOOM_NOTICE_DIR)/LICENSE"; \
	test -d "$(DOOM_NOTICE_DIR)/patches" || { echo "ERROR: missing doomgeneric patches in $$src" >&2; exit 1; }; \
	touch $@

.PHONY: doom-notice
doom-notice: $(DOOM_NOTICE_STAMP)

# ── Unified v2 package composition (normal x86_64/aarch64 profiles) ──
# Normal product images compose a local v2 snapshot selected by IMAGE_SET.
# Fixture profiles, isolated test variants and the aarch64 selftest keep the
# legacy manifest path below as the explicit rollback path.
PKG_COMPOSE_ACTIVE := $(if $(filter x86_64-clang aarch64-clang,$(PROFILE)),$(if $(strip $(IMAGE_VARIANT)$(USER_VARIANT)),,1))

# The v2 compositor only consumes the leading comment header of the
# template and generates /etc/inittab from the selected packages' startup
# declarations, so each set has its own template under config/. Legacy
# variants keep the existing INITTAB_FILE.
IMAGE_SET_INITTAB_FILE := $(OS01_ROOT)/config/inittab.$(IMAGE_SET)
ifeq ($(wildcard $(IMAGE_SET_INITTAB_FILE)),)
IMAGE_SET_INITTAB_FILE := $(INITTAB_FILE)
endif
IMAGE_COMPOSE_INITTAB_FILE := $(if $(PKG_COMPOSE_ACTIVE),$(IMAGE_SET_INITTAB_FILE),$(INITTAB_FILE))
AARCH64_SELFTEST_INITTAB := $(OS01_ROOT)/config/inittab
DEBT_IMAGE_INITTAB_INPUT := $(if $(filter 1,$(PKG_COMPOSE_ACTIVE)),$(IMAGE_COMPOSE_INITTAB_FILE),$(if $(filter selftest,$(if $(AARCH64_PLATFORM),$(IMAGE_VARIANT))),$(AARCH64_SELFTEST_INITTAB),$(INITTAB_FILE)))

.PHONY: print-debt-image-inputs
print-debt-image-inputs:
	@printf 'inittab\t%s\n' '$(DEBT_IMAGE_INITTAB_INPUT)'

ifeq ($(PKG_COMPOSE_ACTIVE),1)

PKG_IMAGE_META_DIR   := $(IMAGE_DIR)/pkg-image
PKG_IMAGE_REPO_DIR   := $(BUILD_DIR)/pkg/local-v2/$(IMAGE_SET)-$(PKG_TARGET_PLATFORM)
PKG_IMAGE_REPO_STAMP := $(PKG_IMAGE_REPO_DIR)/.repository.stamp
PKG_IMAGE_PREREQ_RAW := $(call pkg_v2_prereqs_shell)
ifneq ($(filter @prereq-error,$(PKG_IMAGE_PREREQ_RAW)),)
$(error package prerequisite resolution failed for IMAGE_SET=$(IMAGE_SET) PROFILE=$(PROFILE))
endif
PKG_IMAGE_DEPS := $(call pkg_map_prereqs,$(PKG_IMAGE_PREREQ_RAW))
PKG_IMAGE_RULE_FILES := $(OS01_ROOT)/scripts/mk_pkg_repo.py $(wildcard $(OS01_ROOT)/tools/pkg/*.py) $(OS01_ROOT)/mk/components/packages.mk $(OS01_ROOT)/mk/components/image.mk

ifdef AARCH64_PLATFORM
PKG_IMAGE_ESP_ARGS := --esp-dir /EFI --esp-dir /EFI/BOOT --esp-file /EFI/BOOT/BOOTAA64.EFI=$(IMAGE_UEFI_APP) --esp-file /kernel.elf=$(IMAGE_KERNEL_SRC) --esp-file /config.txt=$(AARCH64_ESP_CONFIG)
else
PKG_IMAGE_ESP_ARGS := --esp-dir /EFI --esp-dir /EFI/BOOT --esp-file /EFI/BOOT/BOOTX64.EFI=$(IMAGE_UEFI_APP) --esp-file /kernel.bin=$(IMAGE_KERNEL_SRC)
endif

$(PKG_IMAGE_REPO_STAMP): $(PKG_IMAGE_DEPS) $(PKG_V2_CONFIG_FILES) $(PKG_IMAGE_RULE_FILES) $(PKG_LOCK) $(if $(filter zstd lz4,$(PKG_COMPRESSION)),$(OSPKG_HOST_COMPRESS))
	@mkdir -p "$(dir $@)"
	@python3 "$(OS01_ROOT)/scripts/mk_pkg_repo.py" \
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
	  --output "$(PKG_IMAGE_REPO_DIR)"
	@touch $@

PKG_IMAGE_COMPOSE_DEPS := $(PKG_IMAGE_REPO_STAMP) $(PKG_V2_CONFIG_FILES) \
	$(OS01_ROOT)/tools/pkg/compose.py $(OS01_ROOT)/tools/pkg/v2.py $(OS01_ROOT)/tools/pkg/native.py \
	$(OS01_ROOT)/config/rootfs.mk $(abspath $(IMAGE_COMPOSE_INITTAB_FILE)) \
	$(IMAGE_UEFI_APP) $(IMAGE_KERNEL_SRC) $(if $(AARCH64_PLATFORM),$(AARCH64_ESP_CONFIG))

$(ROOTFS_MANIFEST) $(PKG_IMAGE_META_DIR)/esp.manifest &: $(PKG_IMAGE_COMPOSE_DEPS)
	@rm -rf "$(ROOTFS_STAGING)" "$(PKG_IMAGE_META_DIR)"
	@mkdir -p "$(dir $@)" "$(PKG_IMAGE_META_DIR)"
	@python3 "$(OS01_ROOT)/tools/pkg/compose.py" \
	  --repo "$(PKG_IMAGE_REPO_DIR)" \
	  --image-set-dir "$(PKG_PRODUCTION_SET_DIR)" \
	  --set "$(IMAGE_SET)" \
	  --profile "$(PROFILE)" \
	  --arch "$(PKG_ARCH_DIR)" \
	  --platform "$(PKG_TARGET_PLATFORM)" \
	  --abi "$(PKG_TARGET_ABI)" \
	  --staging-dir "$(ROOTFS_STAGING)" \
	  --out-dir "$(PKG_IMAGE_META_DIR)" \
	  --manifest "$(ROOTFS_MANIFEST)" \
	  --inittab-template "$(abspath $(IMAGE_COMPOSE_INITTAB_FILE))" \
	  $(PKG_IMAGE_ESP_ARGS) \
	  $(if $(filter zstd lz4,$(PKG_COMPRESSION)),--compressor "$(OSPKG_HOST_COMPRESS)",)

$(DISK_IMG): $(ROOTFS_MANIFEST) $(PKG_IMAGE_META_DIR)/esp.manifest $(IMAGE_UEFI_APP) $(HOST_MKDISK) $(IMAGE_KERNEL_ARTIFACT) $(IMAGE_EXTRA_DEPS)
	@$(MAKE) -C tools check-deps HOST_TOOLS_DIR=$(BUILD_DIR)/host-tools
	@mkdir -p "$(dir $@)" "$(dir $@)tmp"
	@$(HOST_MKDISK) --output $@ --temp-dir $(dir $@)tmp \
	  --rootfs-manifest $(ROOTFS_MANIFEST) \
	  --esp-manifest $(PKG_IMAGE_META_DIR)/esp.manifest

# Measured storage/transaction budget gate (design §6/§8).  CI calls this
# after building a normal v2 image; the budget file records the compat
# baseline and the accepted base caps per profile.
.PHONY: check-image-budget
check-image-budget: $(DISK_IMG) $(ROOTFS_MANIFEST)
	@python3 "$(OS01_ROOT)/tools/pkg/image_budget.py" \
	  --profile "$(PROFILE)" \
	  --image-set "$(IMAGE_SET)" \
	  --disk-img "$(DISK_IMG)" \
	  --manifest "$(ROOTFS_MANIFEST)" \
	  --meta-dir "$(PKG_IMAGE_META_DIR)" \
	  --budget "$(OS01_ROOT)/config/image-budget.json" \
	  --check
	@echo "  [image-budget] $(PROFILE) IMAGE_SET=$(IMAGE_SET) within budget"

else

ifeq ($(if $(AARCH64_PLATFORM),$(IMAGE_VARIANT)),selftest)

AARCH64_SELFTEST_MARKER := $(IMAGE_DIR)/vfs-selftest.txt

$(AARCH64_SELFTEST_MARKER): FORCE
	@mkdir -p $(dir $@)
	@printf 'OS01-AARCH64-VFS-SELFTEST-MARKER\nline2-second-marker-content\n' > $@.tmp
	@mv $@.tmp $@

$(ROOTFS_MANIFEST): $(AARCH64_SELFTEST_MARKER) $(AARCH64_SELFTEST_INITTAB)
	@mkdir -p $(dir $@)
	@rm -f $@.tmp
	@printf 'file\t/etc/inittab\t$(AARCH64_SELFTEST_INITTAB)\t0644\n' > $@.tmp
	@printf 'file\t/etc/vfs-selftest.txt\t$(AARCH64_SELFTEST_MARKER)\t0644\n' >> $@.tmp
	@mv $@.tmp $@

else

# Dynamic discovery must invalidate staging on removals as well as additions.
# Preserve mtime when the expanded input list is unchanged.
ROOTFS_INPUTS_STAMP := $(IMAGE_DIR)/rootfs.inputs
$(ROOTFS_INPUTS_STAMP): FORCE
	@mkdir -p $(dir $@)
	@printf '%s\n' $(ROOTFS_DIRS) $(ROOTFS_FILES) $(ROOTFS_SYMLINKS) > $@.tmp
	@cmp -s $@.tmp $@ && rm -f $@.tmp || mv $@.tmp $@

# testd images (used by wm / terminal-wm E2E, including term_wm_workbench_dte_tcc)
# take the legacy manifest path because IMAGE_VARIANT=testd disables v2 package
# composition. Stage the locked external tinycc sysroot (/bin/tcc + headers/libs)
# directly from its materialized package output for x86_64/aarch64 testd builds.
TESTD_TINYCC_ACTIVE := $(if $(and $(filter 1,$(OS01_TESTD)),$(filter x86_64-unknown-none aarch64-none-elf,$(RUNTIME_TARGET_user))),1)
TESTD_TINYCC_STAGE  := $(PKG_PKG_ROOT)/tinycc/tinycc

ROOTFS_MANIFEST_DEPS := $(ROOTFS_INPUTS_STAMP) $(OS01_ROOT)/config/rootfs.mk $(OS01_ROOT)/config/profile \
		$(if $(strip $(WM_WALLPAPER_FILE)),$(WM_WALLPAPER_FILE)) \
		$(USER_ARTIFACTS) $(USER_ASLR_B_EXEC_FIXTURE) $(USER_LINUX_SMOKE_FIXTURE) $(USER_PTLS_FIXTURES) $(USER_INTERP_FIXTURES) $(USER_INTERP_RUNTIME) $(USER_ARTIFACT_DIR)/busybox.elf $(USER_ARTIFACT_DIR)/dropbear.elf $(USER_ARTIFACT_DIR)/ospkg.elf $(USER_ARTIFACT_DIR)/sqlite3.elf $(USER_ARTIFACT_DIR)/dte.elf $(if $(filter x86_64-unknown-none aarch64-none-elf,$(RUNTIME_TARGET_user)),$(SYSROOT_STAMP)) \
		$(IMAGE_KERNEL_ARTIFACT) $(INITTAB_FILE) \
		$(if $(filter 4,$(DOOM_ASSET_COUNT)),$(DOOM_ASSET_STAMP)) \
		$(if $(filter doom,$(ROOTFS_USER_PROGRAMS)),$(DOOM_NOTICE_STAMP)) \
		$(if $(TESTD_TINYCC_ACTIVE),$(PKG_STAMP_DIR)/tinycc.stamp)

$(ROOTFS_MANIFEST): $(ROOTFS_MANIFEST_DEPS)
	@rm -rf $(ROOTFS_STAGING)
	@mkdir -p $(ROOTFS_STAGING) $(dir $@)
	@rm -f $@.tmp
	@for dir in $(ROOTFS_DIRS); do printf 'dir\t%s\n' "$$dir" >> $@.tmp; done
	@for item in $(ROOTFS_FILES); do \
	  dest=$${item%%=*}; \
	  rest=$${item#*=}; \
	  src=$${rest%%:*}; \
	  mode=$${rest#*:}; \
	  if [ ! -f "$$src" ]; then \
	    echo "ERROR: rootfs input $$src (for $$dest) does not exist"; \
	    echo "       the manifest and the artifact set disagree - the image would ship a broken $$dest"; \
	    exit 1; \
	  fi; \
	  mkdir -p "$(ROOTFS_STAGING)/$$(dirname "$$dest")"; \
	  cp "$$src" "$(ROOTFS_STAGING)/$$dest"; \
	  chmod "$$mode" "$(ROOTFS_STAGING)/$$dest"; \
	  printf 'file\t%s\t%s\t%s\n' "$$dest" "$(ROOTFS_STAGING)/$$dest" "$$mode" >> $@.tmp; \
	done
ifeq ($(TESTD_TINYCC_ACTIVE),1)
	@set -e; tcc_stage="$(TESTD_TINYCC_STAGE)"; \
	if [ ! -f "$$tcc_stage/bin/tcc" ]; then \
	  echo "ERROR: missing materialized tinycc binary $$tcc_stage/bin/tcc" >&2; \
	  exit 1; \
	fi; \
	find "$$tcc_stage" -type f | LC_ALL=C sort | while IFS= read -r src; do \
	  rel="$${src#$$tcc_stage/}"; \
	  dest="/$$rel"; \
	  if [ "$$rel" = "bin/tcc" ] || [ -x "$$src" ]; then mode="0755"; else mode="0644"; fi; \
	  mkdir -p "$(ROOTFS_STAGING)/$$(dirname "$$dest")"; \
	  cp "$$src" "$(ROOTFS_STAGING)/$$dest"; \
	  chmod "$$mode" "$(ROOTFS_STAGING)/$$dest"; \
	  printf 'file\t%s\t%s\t%s\n' "$$dest" "$(ROOTFS_STAGING)/$$dest" "$$mode" >> $@.tmp; \
	done
endif
	@for item in $(ROOTFS_SYMLINKS); do \
	  dest=$${item%%=*}; \
	  target=$${item#*=}; \
	  printf 'symlink\t%s\t%s\n' "$$dest" "$$target" >> $@.tmp; \
	done
	@test -s $@.tmp
	@mv $@.tmp $@

endif

$(DISK_IMG): $(ROOTFS_MANIFEST) $(IMAGE_UEFI_APP) $(HOST_MKDISK) $(IMAGE_KERNEL_ARTIFACT) $(IMAGE_EXTRA_DEPS)
	@$(MAKE) -C tools check-deps HOST_TOOLS_DIR=$(BUILD_DIR)/host-tools
	@mkdir -p $(dir $@) $(dir $@)tmp
	@$(HOST_MKDISK) --output $@ --efi $(IMAGE_UEFI_APP) \
	  --temp-dir $(dir $@)tmp --rootfs-manifest $(ROOTFS_MANIFEST) \
	  --esp-kernel-src $(IMAGE_KERNEL_SRC) $(IMAGE_MKDISK_EXTRA_ARGS)
endif

# Project-root disk.img is a one-way, content-guarded copy of the NORMAL
# image (legacy entry point) — never the variant image, regardless of
# variant switches. Only the DEFAULT_PROFILE *and* the default IMAGE_SET
# own this real compat copy; for any other profile or non-default set
# `disk.img` is a PHONY alias that merely builds $(NORMAL_IMAGE), so
# explicit set builds never overwrite the default root image.
ifeq ($(PROFILE)$(IMAGE_SET),$(DEFAULT_PROFILE)$(IMAGE_SET_DEFAULT))
disk.img: $(NORMAL_IMAGE)
	@cmp -s $(NORMAL_IMAGE) $@ || cp $(NORMAL_IMAGE) $@
else
.PHONY: disk.img
disk.img: $(NORMAL_IMAGE)
endif

endif

# ── UEFI firmware (profile build dir) ───────────────────────
# Shared acquisition rule for both x86 OVMF.fd and aarch64 QEMU_EFI.fd.
# Capability-gated via UEFI_FIRMWARE so profiles without firmware never
# expand an empty-target rule.
ifdef UEFI_FIRMWARE
$(UEFI_FIRMWARE):
	@$(call firmware_fetch_cmd,$(UEFI_FIRMWARE_SOURCE_VAR))
	$(if $(UEFI_FIRMWARE_POST_CMD),@$(UEFI_FIRMWARE_POST_CMD))

build/$(PROFILE)/firmware/$(notdir $(UEFI_FIRMWARE)): $(UEFI_FIRMWARE)
endif

ifdef AARCH64_PLATFORM
# Backward-compatibility alias for scripts expecting QEMU_EFI.fd under image/
$(BUILD_DIR)/image/QEMU_EFI.fd: $(AARCH64_UEFI_FIRMWARE)
	@mkdir -p "$(dir $@)"
	@ln -sf ../firmware/QEMU_EFI.fd "$@"
endif
