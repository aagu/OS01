# ── aarch64 link / UEFI / run parameters ─────────────────────────
# These paths follow the profile-private layout (build/<profile>). The EFI
# app artifact and the bring-up image are produced by mk/components/uefi.mk
# and mk/components/image.mk respectively.
# Image paths are variant-aware so variant builds land under their own
# image/<variant>/ directory without clobbering each other.
# Firmware is profile-private and shared across all variants (matching x86 OVMF).
ifeq ($(origin AARCH64_PLATFORM),undefined)
AARCH64_PLATFORM := qemu-virt
else
AARCH64_PLATFORM := $(strip $(AARCH64_PLATFORM))
ifneq ($(words $(AARCH64_PLATFORM)),1)
$(error invalid AARCH64_PLATFORM='$(AARCH64_PLATFORM)': must be a single word (qemu-virt, rpi5, dragon-q8b, or opi6plus))
endif
ifeq ($(filter qemu-virt rpi5 dragon-q8b opi6plus,$(AARCH64_PLATFORM)),)
$(error invalid AARCH64_PLATFORM='$(AARCH64_PLATFORM)': must be qemu-virt, rpi5, dragon-q8b, or opi6plus)
endif
endif

ifneq ($(filter rpi5 dragon-q8b opi6plus,$(AARCH64_PLATFORM)),)
ifneq ($(strip $(KERNEL_VARIANT)$(IMAGE_VARIANT)),)
$(error AARCH64_PLATFORM=$(AARCH64_PLATFORM) only supports the normal image (got KERNEL_VARIANT='$(KERNEL_VARIANT)' IMAGE_VARIANT='$(IMAGE_VARIANT)'))
endif
endif

# Dedicated kernel variants (sched-*, sched-ap*, sched-wake, sched-tick,
# user-runtime-*, m4-1, selftest, ...) own their image tree and the test
# runners look them up by that KERNEL_VARIANT name.  Product testd trees
# (testd, testd-lockdep, testd-event-trace, ...) carry their composite
# identity in IMAGE_VARIANT while KERNEL_VARIANT only holds a modifier
# suffix (lockdep/event-trace) or is empty, so IMAGE_VARIANT must win
# there.  Keep the rpi5/dragon-q8b single platform directory as before.
IMAGE_SUBDIR          := $(if $(filter rpi5 dragon-q8b opi6plus,$(AARCH64_PLATFORM)),$(AARCH64_PLATFORM),$(if $(filter testd%,$(IMAGE_VARIANT)),$(IMAGE_VARIANT),$(if $(KERNEL_VARIANT),$(KERNEL_VARIANT),$(IMAGE_VARIANT))))
AARCH64_ESP_CONFIG    := $(OS01_ROOT)/config/aarch64/uefi-$(AARCH64_PLATFORM).txt
AARCH64_UEFI_FIRMWARE ?= $(BUILD_DIR)/firmware/QEMU_EFI.fd
UEFI_FIRMWARE         ?= $(AARCH64_UEFI_FIRMWARE)
UEFI_FIRMWARE_SOURCE_VAR := AARCH64_UEFI_FIRMWARE_SOURCE
UEFI_FIRMWARE_POST_CMD = $(call firmware_size_normalize_64m)
AARCH64_KERNEL_ELF    := $(KERNEL_BUILD_DIR)/kernel.elf
AARCH64_HEAD_OBJECT   := $(KERNEL_BUILD_DIR)/arch/aarch64/head.o

# Backward-compat alias; image.mk owns $(DISK_IMG).
AARCH64_UEFI_DISK     ?= $(IMAGE_SET_ROOT)$(if $(IMAGE_SUBDIR),/$(IMAGE_SUBDIR))/disk.img

# Helper functions for cross-variant artifact paths consumed by test runners
# in mk/components/run.mk when the outer make has no KERNEL_VARIANT set.
aarch64_variant_disk   = $(IMAGE_SET_ROOT)/$(1)/disk.img
aarch64_variant_kernel = $(BUILD_DIR)/kernel/$(1)/kernel.elf
