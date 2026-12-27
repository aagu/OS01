# ── Kernel artifact contract ─────────────────────────────────
# Cross-component owner of the kernel artifact (spec: kernel.mk). Consumes
# the sysroot generation stamp published by sysroot.mk plus the profile
# configuration, and produces $(KERNEL_ARTIFACT) (= artifacts/kernel.bin for
# profiles that publish a sysroot).
#
# The artifact recipe ALWAYS runs (FORCE): in ONE shell line it takes the
# publish lock, verifies the $(SYSROOT) symlink is live, creates a
# generation read lease (the publisher waits out leases, so headers cannot
# be swapped mid-build), [test-only OS01_BUILD_HOLD sleeps here], releases
# the lock, then invokes kernel/Makefile under the sanitized env. The
# kernel compiles and links against the STABLE $(SYSROOT) symlink — header
# changes propagate as ordinary timestamp deps (header-level incremental
# rebuild), so no generation-id -B hammer exists anymore. A shell trap
# removes the lease on exit; the recipe then verifies the ELF machine and
# publishes the binary.

# Only profiles that publish a sysroot (userland capability) AND declare a
# kernel artifact path build one.
ifeq ($(filter userland,$(PROFILE_CAPABILITIES)),userland)
ifdef KERNEL_ARTIFACT

$(KERNEL_ARTIFACT): $(SYSROOT_STAMP) $(KERNEL_RUNTIME_PREREQ) FORCE
	@mkdir -p $(dir $@)
	@+$(SHELL) -ec '\
	  if [ -n "$(DRY_RUN)" ]; then \
	    if [ -f "$(KERNEL_RUNTIME_PREREQ)" ] && [ -f "$(BUILD_DIR)/libc/lib/libk.a" ]; then \
	      env -i PATH="$(PATH)" HOME="$(HOME)" TMPDIR="$(TMPDIR)" \
	        MAKEFLAGS="$(OS01_SUBMAKEFLAGS)" $(MAKE) MAKEOVERRIDES= \
	        -C kernel OS01_PROFILE_FILE="$(OS01_PROFILE_FILE)" PROFILE="$(PROFILE)" \
	        ARCH=x86_64 \
	        kernel.bin \
	        OS01_KERNEL_SUBMAKE_DRY=1 \
	        KERNEL_RUNTIME_INPUTS="$(KERNEL_RUNTIME_INPUTS)" \
	        KERNEL_RUNTIME_PREREQ="$(KERNEL_RUNTIME_PREREQ)" \
	        KERNEL_RUNTIME_LINK_RECEIPT="$(KERNEL_RUNTIME_LINK_RECEIPT)" \
	        $(OS01_SUBMAKE_ARGS); \
	    else \
	      echo "  [dry-run] kernel.bin: skipped — bare tree lacks the x86_64 runtime/libc state a real build would provide"; \
	    fi; \
	    exit 0; \
	  fi; \
	  $(call os01_acquire_publish_lock) \
	  gen=$$(readlink "$(SYSROOT)" 2>/dev/null) || gen=""; \
	  if [ -z "$$gen" ]; then echo "ERROR: sysroot symlink is missing ($(SYSROOT)) — cannot resolve an immutable generation"; exit 1; fi; \
	  lease="$(LEASES_DIR)/$$$$.kernel"; \
	  mkdir -p "$(LEASES_DIR)"; \
	  mkdir "$$lease"; \
	  if [ -n "$(OS01_BUILD_HOLD)" ]; then sleep "$(OS01_BUILD_HOLD)"; fi; \
	  rm -f "$(LOCK_DIR)/owner"; \
	  rmdir "$(LOCK_DIR)" 2>/dev/null || true; \
	  trap "rmdir \"$$lease\" 2>/dev/null || true" EXIT; \
	  if [ ! -f "$(KERNEL_RUNTIME_LINK_RECEIPT)" ]; then force="-B"; else force=""; fi; \
	  env -i PATH="$(PATH)" HOME="$(HOME)" TMPDIR="$(TMPDIR)" \
	    MAKEFLAGS="$(OS01_SUBMAKEFLAGS)" $(MAKE) MAKEOVERRIDES= \
	    -C kernel OS01_PROFILE_FILE="$(OS01_PROFILE_FILE)" PROFILE="$(PROFILE)" \
	    ARCH=x86_64 \
	    kernel.bin $$force \
	    KERNEL_RUNTIME_INPUTS="$(KERNEL_RUNTIME_INPUTS)" \
	    KERNEL_RUNTIME_PREREQ="$(KERNEL_RUNTIME_PREREQ)" \
	    KERNEL_RUNTIME_LINK_RECEIPT="$(KERNEL_RUNTIME_LINK_RECEIPT)" \
	    $(OS01_SUBMAKE_ARGS); \
	'
	@$(LLVM_READOBJ) --file-headers $(KERNEL_BUILD_DIR)/kernel.elf | grep -qF 'EM_X86_64'
	@cmp -s $(KERNEL_BUILD_DIR)/kernel.bin $@ || cp $(KERNEL_BUILD_DIR)/kernel.bin $@

endif
endif

ifdef AARCH64_PLATFORM

# ── aarch64 libk.a (AAGU-29) ─────────────────────────────────
# The aarch64 kernel links libk.a (kernel/arch/aarch64/make.config:
# ARCH_LIBS = -nostdlib -lk) directly from libc/ with ARCH=aarch64.
# The wildcard prereq on the libc source tree is the incremental trigger
# so a libc-only edit rebuilds libk.a and (via kernel/Makefile) the kernel.
$(LIBC_BUILD_DIR)/lib/libk.a: $(wildcard libc/stdio/*.c libc/string/*.c libc/ctype/*.c libc/errno/*.c libc/list/*.c libc/rbtree/*.c libc/stdlib/*.c libc/ssp/*.c) libc/include/stdio.h
	@mkdir -p $(dir $@)
	@$(call os01_submake,libc,all ARCH=aarch64 $(OS01_SUBMAKE_ARGS))

# ── aarch64 kernel artifact ─────────────────────────────────
AARCH64_KERNEL_ARTIFACT := $(if $(filter 1,$(KERNEL_LOCKDEP) $(KERNEL_EVENT_TRACE)),$(BUILD_DIR)/artifacts/kernel/$(KERNEL_VARIANT)/kernel.elf,$(BUILD_DIR)/artifacts/kernel.elf)
$(AARCH64_KERNEL_ARTIFACT): $(LIBC_BUILD_DIR)/lib/libk.a FORCE
	@mkdir -p $(dir $@)
	@$(call os01_submake,kernel,all ARCH=aarch64 \
	  $(if $(DRY_RUN),OS01_KERNEL_SUBMAKE_DRY=1) $(OS01_SUBMAKE_ARGS))
	@cmp -s $(KERNEL_BUILD_DIR)/kernel.elf $@ || cp $(KERNEL_BUILD_DIR)/kernel.elf $@

endif

# ── Read-only kernel source query for debt governance ────────
.PHONY: print-debt-kernel-sources
ifdef AARCH64_PLATFORM
print-debt-kernel-sources:
	@$(call os01_submake_cmd,kernel,-s --no-print-directory print-debt-kernel-sources ARCH=aarch64 $(OS01_SUBMAKE_ARGS))
else ifdef KERNEL_ARTIFACT
print-debt-kernel-sources:
	@$(call os01_submake_cmd,kernel,-s --no-print-directory print-debt-kernel-sources ARCH=x86_64 $(OS01_SUBMAKE_ARGS))
endif
