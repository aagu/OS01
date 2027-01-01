# ── Configuration ──────────────────────────────────────────
LOCAL_MAKEFILE := $(abspath $(lastword $(MAKEFILE_LIST)))

# ── Profile-only contract ───────────────────────────────────
# The root Makefile is the only supported entry; component Makefiles
# require OS01_PROFILE_FILE at parse time. Build dir and toolchain come
# from the selected profile (USER_BUILD_DIR).
ifeq ($(strip $(OS01_PROFILE_FILE)),)
$(error invoke from the repository root: make PROFILE=x86_64-clang <target>)
endif
ifeq ($(wildcard $(OS01_PROFILE_FILE)),)
$(error OS01_PROFILE_FILE='$(OS01_PROFILE_FILE)' does not exist; invoke from the repository root)
endif
include $(OS01_PROFILE_FILE)
BUILD_DIR := $(USER_BUILD_DIR)
# Consumes the immutable generation the root artifact rule
# (mk/components/user.mk) leased and passed as SYSROOT_GENERATION_DIR — never
# the $(SYSROOT) symlink.
SYSROOT_DIR   := $(if $(SYSROOT_DIR),$(SYSROOT_DIR),$(if $(SYSROOT_GENERATION_DIR),$(SYSROOT_GENERATION_DIR),$(SYSROOT)))
TARGET_INCDIR := $(SYSROOT_DIR)/usr/include
TARGET_LIBDIR_LOCAL := $(SYSROOT_DIR)/usr/lib
TARGET_LIBC   := $(TARGET_LIBDIR_LOCAL)/libc.a
user_lib_dep   = $(patsubst -l%,$(TARGET_LIBDIR_LOCAL)/lib%.a,$(filter -l%,$(1))) $(filter %.a,$(1))

OBJ_DIR   := $(BUILD_DIR)/obj

CFLAGS   := --sysroot=$(SYSROOT_DIR) \
            -ffreestanding -fstack-protector-strong -fno-asynchronous-unwind-tables \
            -I$(TARGET_INCDIR) \
            -Icommon -Wall -Wextra -O2

# ── Syscall test mode ──────────────────────────────────────
# When OS01_SYSTEST=1, init.c spawns /systest.elf instead of /busybox.elf sh
ifeq ($(OS01_SYSTEST),1)
override CFLAGS += -DOS01_SYSTEST
endif

# ── FB_RESOLUTION_TEST (QEMU resolution switcher Task 9) ────
# Test config only: compiles the terminal_display.c fbtest ENOMEM hook.
# test_resolution.c (the guest fault helper) is discovered below
# only for this variant.
ifeq ($(FB_RESOLUTION_TEST),1)
override CFLAGS += -DFB_RESOLUTION_TEST
endif

# ── USER_DEBUG (user-space debug log) ────────────────────────
# Default OFF: the user-space log_debug() facade (user/common/user_log.h)
# is compiled out, so no user program writes debug records to the serial
# port.  `make USER_DEBUG=1 ...` compiles the debug records in (the
# terminal's per-second [term-present] / [term-probe] lines).
ifeq ($(USER_DEBUG),1)
override CFLAGS += -DUSER_DEBUG=1
endif

# ── CAPACITY_TEST (capacity test variant) ──────────────────────
ifeq ($(CAPACITY_TEST),1)
override CFLAGS += -DOS01_NOFILE_CAPACITY=64 -DCAPACITY_TEST=1
endif

# ── Architecture dispatch (2026-11-18) ───────────────────────
# The profile's RUNTIME_TARGET_user names the user target; the crt0
# object (installed into the sysroot by libc's install-libs), the linker
# script (libc/arch/<arch>/user.ld), the compile flags and link emulation
# follow it.
ifeq ($(RUNTIME_TARGET_user),aarch64-none-elf)
USER_ARCH := aarch64
else
USER_ARCH := x86_64
endif

# Startup object ships with the sysroot; the sigreturn trampoline is a
# libc.a member pulled by sigaction()/signal() (or explicit sa_restorer users).
CRT0_OBJ := $(TARGET_LIBDIR_LOCAL)/crt0.o
ifeq ($(USER_ARCH),aarch64)
LINKER_SCRIPT  := $(OS01_ROOT)/libc/arch/aarch64/user-pie.ld
override CFLAGS += -fPIE
USER_RAW_LDFLAGS := -m aarch64elf -static -pie --no-dynamic-linker \
                    -z max-page-size=4096 -z text -z norelro --pack-dyn-relocs=none \
                    -T $(LINKER_SCRIPT) -L$(TARGET_LIBDIR_LOCAL)
else
LINKER_SCRIPT  := $(OS01_ROOT)/libc/arch/x86_64/user-pie.ld
override CFLAGS += -fPIE -mcmodel=small -mno-red-zone
USER_RAW_LDFLAGS := -m elf_x86_64 -static -pie --no-dynamic-linker \
                    -z max-page-size=4096 -z text -z norelro --pack-dyn-relocs=none \
                    -T $(LINKER_SCRIPT) -L$(TARGET_LIBDIR_LOCAL)
endif

# ── Compile & link keys ──────────────────────────────────────
USER_COMPILE_KEY := $(OBJ_DIR)/.user_compile.key
USER_LINK_KEY    := $(BUILD_DIR)/.user_link.key

.PHONY: USER_COMPILE_KEY_FORCE USER_LINK_KEY_FORCE
USER_COMPILE_KEY_FORCE:
USER_LINK_KEY_FORCE:

$(USER_COMPILE_KEY): USER_COMPILE_KEY_FORCE
	@mkdir -p $(dir $@)
	@printf '%s\n' 'compiler=$(EFFECTIVE_CC) toolchain=$(shell $(EFFECTIVE_CC) --version 2>/dev/null | head -1) cflags=$(strip $(CFLAGS))' > $@.new
	@cmp -s $@.new $@ || mv -f $@.new $@

$(USER_LINK_KEY): USER_LINK_KEY_FORCE
	@mkdir -p $(dir $@)
	@printf '%s\n' 'linker=$(TARGET_LD) ldflags=$(strip $(USER_RAW_LDFLAGS))' > $@.new
	@cmp -s $@.new $@ || mv -f $@.new $@

# ── Program discovery and app manifests ─────────────────────
.DEFAULT_GOAL := all
USER_BUILD_CONTEXT := 1
# D04: Doom engine archive definitions (DOOM_ARCHIVE, DOOM_PRIVATE_DIR, DOOM_SOURCE_STAMP)
# must be available when user/doom/app.mk is evaluated by apps.mk.
include $(OS01_ROOT)/user/doom/engine.mk
include $(OS01_ROOT)/user/apps.mk
# Programs linked against the shared libc instead of libc.a.  A
# program is a program - there is no .dyn suffix and no parallel
# artifact: the flavor only changes the link line (2026-11-28; date
# is the first entry).  Keep init, stack-canary probes, and VM/hardware
# test probes static.
USER_DYNAMIC_PROGRAMS := date halt hello ipaddr lsblk lspci lsusb mkfs_ext2 mkfs_vfat mkpart mount os01_install \
                         mousetest netmodeltest nettest poweroff \
                         reboot sh sigtest smp_stress socktest spin sync_time umount \
                         udptest \
                         wm_shell settings doom files packages ui_gallery monitor pulse setres console terminal tetris wm wm_demo wm_gui_app wm_wallpaper \
                         gui_catalog_probe shell_probe \
                         fb_pixel_test test_display_owner test_fp test_gfx \
                         test_monitor test_terminal_screen tetris_dump
ifeq ($(wildcard $(TARGET_LIBDIR_LOCAL)/libc.so),)
USER_DYNAMIC_PROGRAMS :=
endif

PROGRAMS := $(addprefix $(BUILD_DIR)/,$(addsuffix .elf,$(USER_PROGRAMS)))
COMMON_LINK_DEPS := $(CRT0_OBJ) $(LINKER_SCRIPT) Makefile apps.mk $(USER_LINK_KEY)

# ── User runtime consumer link probe (monitor plan Task 5) ────
# The root user component passes the consumer=user builtins archive as
# USER_RUNTIME_ARCHIVE (build/<profile>/runtime/user/<provider>-<digest>/
# libos01-builtins.a).  The probe is a real user program: it links crt0 +
# the probe object + the archive (in the app-LDLIBS position, after the
# objects, before -lc) and must therefore fail with an undefined __udivti3
# until the user runtime consumer exists.  The archive is an ELF
# prerequisite so an archive-only update still relinks the probe.
RUNTIME_PROBE_NAME := user_udivti3_link_probe
RUNTIME_PROBE_ELF  := $(BUILD_DIR)/$(RUNTIME_PROBE_NAME).elf
RUNTIME_PROBE_OBJ  := $(OBJ_DIR)/$(RUNTIME_PROBE_NAME).o

$(RUNTIME_PROBE_OBJ): $(OS01_ROOT)/runtime/selftest/$(RUNTIME_PROBE_NAME).c \
                      $(OS01_ROOT)/runtime/selftest/udivti3_vectors.h $(USER_COMPILE_KEY)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(CFLAGS) -I$(OS01_ROOT)/runtime/selftest \
		-MD -MP -c $< -o $@

$(RUNTIME_PROBE_ELF): $(RUNTIME_PROBE_OBJ) $(CRT0_OBJ) $(LINKER_SCRIPT) $(USER_LINK_KEY) \
                      $(USER_RUNTIME_ARCHIVE) $(TARGET_LIBC)
	@mkdir -p $(dir $@)
	$(TARGET_LD) $(USER_RAW_LDFLAGS) -o $@ $(CRT0_OBJ) \
		$(RUNTIME_PROBE_OBJ) $(USER_RUNTIME_ARCHIVE) -lc
	$(OBJ_CPY) --strip-debug $@

-include $(RUNTIME_PROBE_OBJ:.o=.d)

ASLR_B_EXEC_ELF :=
LINUX_SMOKE_ELF :=
ifeq ($(OS01_SYSTEST),1)
ifneq ($(USER_ARCH),aarch64)
ASLR_B_EXEC_ELF := $(BUILD_DIR)/aslr_b_exec.elf
ASLR_B_EXEC_OBJ := $(OBJ_DIR)/systest/fixtures/aslr_b_exec.o
$(ASLR_B_EXEC_OBJ): systest/fixtures/aslr_b_exec.S $(USER_COMPILE_KEY)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) --target=x86_64-unknown-none -ffreestanding -fno-pic -fno-pie -c $< -o $@
$(ASLR_B_EXEC_ELF): $(ASLR_B_EXEC_OBJ) $(OS01_ROOT)/libc/arch/x86_64/user.ld
	@mkdir -p $(dir $@)
	$(TARGET_LD) -m elf_x86_64 -static -T $(OS01_ROOT)/libc/arch/x86_64/user.ld -o $@ $<
	$(OBJ_CPY) --strip-debug $@

LINUX_SMOKE_ELF := $(BUILD_DIR)/linux_smoke.elf
LINUX_SMOKE_S_OBJ := $(OBJ_DIR)/systest/fixtures/linux_smoke_s.o
LINUX_SMOKE_C_OBJ := $(OBJ_DIR)/systest/fixtures/linux_smoke_c.o
$(LINUX_SMOKE_S_OBJ): systest/fixtures/linux_smoke.S $(USER_COMPILE_KEY)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) --target=x86_64-unknown-none -ffreestanding -fno-pic -fno-pie -c $< -o $@
$(LINUX_SMOKE_C_OBJ): systest/fixtures/linux_smoke.c $(USER_COMPILE_KEY)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) --target=x86_64-unknown-none -ffreestanding -fno-builtin -fno-stack-protector -mno-red-zone -fno-pic -fno-pie -O2 -Wall -Wextra -c $< -o $@
$(LINUX_SMOKE_ELF): $(LINUX_SMOKE_S_OBJ) $(LINUX_SMOKE_C_OBJ) systest/fixtures/linux_smoke.ld
	@mkdir -p $(dir $@)
	$(TARGET_LD) -m elf_x86_64 -static -T systest/fixtures/linux_smoke.ld -o $@ $(LINUX_SMOKE_S_OBJ) $(LINUX_SMOKE_C_OBJ)
	$(OBJ_CPY) --strip-debug $@
endif
endif

# ── PT_TLS acceptance fixtures (x86_64 systest only) ──────────
# Freestanding probes: no libc, raw int $0x80.  ptls_exec is a
# TinyGo-shaped pure-.tbss ET_EXEC, ptls_pie exercises .tdata + .tbss
# inside the static-PIE whitelist, ptls_plain has no PT_TLS at all.
PTLS_FIXTURES :=
# ── interpreter runtime artifacts (x86_64; unconditional) ─────
# /lib/ld.so + /lib/libc.so ship in EVERY x86 image:
# dynamic mains need the interpreter and the shared libc, and static
# programs are untouched by their presence (2026-11-28: the runtime
# left its SYSTEST∨DYNLIBC gate - a default image without ld.so could
# not run a dynamic main at all).  OS01_USER_DYNLIBC survives only as
# the dynlibc IMAGE_VARIANT slug (mk/project.mk) that isolates the
# test scenario's image directory.
INTERP_DIR        := systest/fixtures
INTERP_ENTRY_OBJ  := $(OBJ_DIR)/systest/fixtures/interp_entry.o
INTERP_LDSO_OBJ   := $(OBJ_DIR)/ldso/ldso.o
INTERP_LDSO_ELF   := $(BUILD_DIR)/ldso.elf
ifeq ($(USER_ARCH),aarch64)
INTERP_TARGET_FLAG := --target=aarch64-none-elf
INTERP_LD_EMUL     := aarch64elf
INTERP_ENTRY_CFLAGS := $(INTERP_TARGET_FLAG) -ffreestanding -fPIE
INTERP_LDSO_TLSDESC_OBJ := $(OBJ_DIR)/ldso/tlsdesc_aarch64.o
INTERP_LDSO_ARCH_CFLAGS := -mgeneral-regs-only
else
INTERP_TARGET_FLAG := --target=x86_64-unknown-none
INTERP_LD_EMUL     := elf_x86_64
INTERP_ENTRY_CFLAGS := $(INTERP_TARGET_FLAG) -ffreestanding -fno-pic -fno-pie
INTERP_LDSO_TLSDESC_OBJ :=
INTERP_LDSO_ARCH_CFLAGS :=
endif

USER_DYNAMIC_LDFLAGS := -m $(INTERP_LD_EMUL) -pie --dynamic-linker /lib/ld.so \
                        --hash-style=sysv -z now -z norelro -z max-page-size=4096 \
                        --pack-dyn-relocs=none -L$(TARGET_LIBDIR_LOCAL)
INTERP_BASE_CFLAGS := $(INTERP_TARGET_FLAG) -ffreestanding \
                      -fno-stack-protector -fno-asynchronous-unwind-tables \
                      -O2 -Wall -Wextra

$(INTERP_ENTRY_OBJ): $(INTERP_DIR)/interp_entry.S $(USER_COMPILE_KEY)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(INTERP_ENTRY_CFLAGS) -c $< -o $@

# Debug markers ([LDSO-ENTER]/OS01_LDSO/[LDSO-RELOC]) compile in for
# systest/USER_DEBUG builds only; separate words again - concatenation
# would break legal combinations (review round P1 lesson).
LDSO_DEBUG_DEFINE := $(if $(filter 1,$(OS01_SYSTEST) $(USER_DEBUG)),-DLDSO_DEBUG)

$(OBJ_DIR)/ldso/tlsdesc_aarch64.o: $(OS01_ROOT)/user/ldso/arch/aarch64/tlsdesc.S $(USER_COMPILE_KEY)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(INTERP_ENTRY_CFLAGS) -c $< -o $@

$(INTERP_LDSO_OBJ): $(OS01_ROOT)/user/ldso/ldso.c $(OS01_ROOT)/user/ldso/ldso_elf.h \
                    $(OS01_ROOT)/user/ldso/arch/ldso_arch.h \
                    $(OS01_ROOT)/user/ldso/arch/$(USER_ARCH)/ldso_arch.h \
                    $(OS01_ROOT)/libc/include/rtld/ops.h $(OS01_ROOT)/libc/include/pthread/tcb.h $(OS01_ROOT)/libc/include/dlfcn.h $(USER_COMPILE_KEY)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(INTERP_BASE_CFLAGS) $(INTERP_LDSO_ARCH_CFLAGS) -I$(OS01_ROOT)/libc/include $(LDSO_DEBUG_DEFINE) -fno-builtin -fPIE -c $< -o $@

$(INTERP_LDSO_ELF): $(INTERP_ENTRY_OBJ) $(INTERP_LDSO_OBJ) $(INTERP_LDSO_TLSDESC_OBJ) $(USER_LINK_KEY)
	@mkdir -p $(dir $@)
	$(TARGET_LD) -m $(INTERP_LD_EMUL) -static -pie --no-dynamic-linker \
		-z max-page-size=4096 -z text -z norelro --pack-dyn-relocs=none \
		-o $@ $(INTERP_ENTRY_OBJ) $(INTERP_LDSO_OBJ) $(INTERP_LDSO_TLSDESC_OBJ)
	$(OBJ_CPY) --strip-debug $@

T3_LIBC_SO     := $(SYSROOT_DIR)/usr/lib/libc.so
T3_LIBC_LOCAL  := $(BUILD_DIR)/libc.so
$(BUILD_DIR)/lib%.so: $(SYSROOT_DIR)/usr/lib/lib%.so
	@mkdir -p $(dir $@)
	cmp -s $< $@ || cp $< $@

# Ship the runtime whenever the sysroot carries libc.so - every real
# build does (install-libs publishes it before the user build runs).
# Hand-rolled bare trees (the test_user_build fixture: empty libc.a,
# no libc.so) skip the runtime gracefully instead of failing the date
# link against symbols no stub defines.
ifneq ($(wildcard $(T3_LIBC_SO)),)
INTERP_RUNTIME_ELF := $(INTERP_LDSO_ELF) $(T3_LIBC_LOCAL) \
	$(foreach lib,m gfx wm ui gui,$(if $(wildcard $(SYSROOT_DIR)/usr/lib/lib$(lib).so),$(BUILD_DIR)/lib$(lib).so))
endif

ifeq ($(OS01_SYSTEST),1)
ifneq ($(USER_ARCH),aarch64)
PTLS_DIR       := systest/fixtures
PTLS_ENTRY_OBJ := $(OBJ_DIR)/systest/fixtures/ptls_entry.o
PTLS_EXEC_OBJ  := $(OBJ_DIR)/systest/fixtures/ptls_exec.o
PTLS_PIE_OBJ   := $(OBJ_DIR)/systest/fixtures/ptls_pie.o
PTLS_PLAIN_OBJ := $(OBJ_DIR)/systest/fixtures/ptls_plain.o
PTLS_EXEC_ELF  := $(BUILD_DIR)/ptls_exec.elf
PTLS_PIE_ELF   := $(BUILD_DIR)/ptls_pie.elf
PTLS_PLAIN_ELF := $(BUILD_DIR)/ptls_plain.elf
PTLS_FIXTURES  := $(PTLS_EXEC_ELF) $(PTLS_PIE_ELF) $(PTLS_PLAIN_ELF)

PTLS_BASE_CFLAGS := --target=x86_64-unknown-none -ffreestanding \
                    -fno-stack-protector -fno-asynchronous-unwind-tables \
                    -ftls-model=local-exec -O2 -Wall -Wextra

$(PTLS_ENTRY_OBJ): $(PTLS_DIR)/ptls_entry.S $(USER_COMPILE_KEY)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) --target=x86_64-unknown-none -ffreestanding \
		-fno-pic -fno-pie -c $< -o $@

$(PTLS_EXEC_OBJ): $(PTLS_DIR)/ptls_probe.c $(USER_COMPILE_KEY)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(PTLS_BASE_CFLAGS) -fno-pic -fno-pie -DPTLS_EXEC -c $< -o $@

$(PTLS_PIE_OBJ): $(PTLS_DIR)/ptls_probe.c $(USER_COMPILE_KEY)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(PTLS_BASE_CFLAGS) -fPIE -DPTLS_PIE -c $< -o $@

$(PTLS_PLAIN_OBJ): $(PTLS_DIR)/ptls_probe.c $(USER_COMPILE_KEY)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(PTLS_BASE_CFLAGS) -fno-pic -fno-pie -DPTLS_PLAIN -c $< -o $@

$(PTLS_EXEC_ELF): $(PTLS_ENTRY_OBJ) $(PTLS_EXEC_OBJ) $(PTLS_DIR)/ptls_exec.ld \
                  $(USER_LINK_KEY)
	@mkdir -p $(dir $@)
	$(TARGET_LD) -m elf_x86_64 -static -T $(PTLS_DIR)/ptls_exec.ld \
		-o $@ $(PTLS_ENTRY_OBJ) $(PTLS_EXEC_OBJ)
	$(OBJ_CPY) --strip-debug $@

$(PTLS_PIE_ELF): $(PTLS_ENTRY_OBJ) $(PTLS_PIE_OBJ) $(PTLS_DIR)/ptls_pie.ld \
                 $(USER_LINK_KEY)
	@mkdir -p $(dir $@)
	$(TARGET_LD) -m elf_x86_64 -static -pie --no-dynamic-linker \
		-z max-page-size=4096 -z text -z norelro --pack-dyn-relocs=none \
		-T $(PTLS_DIR)/ptls_pie.ld -o $@ $(PTLS_ENTRY_OBJ) $(PTLS_PIE_OBJ)
	$(OBJ_CPY) --strip-debug $@

$(PTLS_PLAIN_ELF): $(PTLS_ENTRY_OBJ) $(PTLS_PLAIN_OBJ) $(OS01_ROOT)/libc/arch/x86_64/user.ld \
                   $(USER_LINK_KEY)
	@mkdir -p $(dir $@)
	$(TARGET_LD) -m elf_x86_64 -static -T $(OS01_ROOT)/libc/arch/x86_64/user.ld \
		-o $@ $(PTLS_ENTRY_OBJ) $(PTLS_PLAIN_OBJ)
	$(OBJ_CPY) --strip-debug $@

# Structural gate: the ELF shape the probe behaviour relies on.
PTLS_CHECK_STAMP := $(BUILD_DIR)/.ptls-fixtures.checked
$(PTLS_CHECK_STAMP): $(PTLS_FIXTURES) $(OS01_ROOT)/tools/tests/check_ptls_fixture.py
	python3 $(OS01_ROOT)/tools/tests/check_ptls_fixture.py \
		--readelf "$(or $(LLVM_READELF),llvm-readelf)" --objdump "$(LLVM_OBJDUMP)" \
		--exec $(PTLS_EXEC_ELF) --pie $(PTLS_PIE_ELF) --plain $(PTLS_PLAIN_ELF)
	@touch $@
endif # PTLS_FIXTURES (x86_64 only)

# ── PT_INTERP acceptance fixtures (x86_64 & aarch64 systest) ──
# interp_probe in two freestanding flavours.  ldso is the /lib/ld.so
# skeleton the kernel loads as the interpreter (a static-PIE image the
# existing PIE path accepts); dyn_exec is the ET_DYN main that carries
# PT_INTERP and reaches its entry only through the ld.so handoff.
# Runtime artifacts (ldso.elf / libc.so) live in the
# SYSTEST-∨-DYNLIBC section above; this block keeps only the FIXTURE
# mains (systest image only).
INTERP_MAIN_OBJ   := $(OBJ_DIR)/systest/fixtures/interp_probe_main.o
INTERP_MAIN_ELF   := $(BUILD_DIR)/dyn_exec.elf
INTERP_FIXTURES   := $(INTERP_LDSO_ELF) $(INTERP_MAIN_ELF)

$(INTERP_MAIN_OBJ): $(INTERP_DIR)/interp_probe.c $(USER_COMPILE_KEY)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(INTERP_BASE_CFLAGS) -fPIE -DINTERP_MAIN -c $< -o $@

$(INTERP_MAIN_ELF): $(INTERP_ENTRY_OBJ) $(INTERP_MAIN_OBJ) $(USER_LINK_KEY)
	@mkdir -p $(dir $@)
	$(TARGET_LD) -m $(INTERP_LD_EMUL) -static -pie --dynamic-linker /lib/ld.so \
		-z max-page-size=4096 -z text -z norelro --pack-dyn-relocs=none \
		-o $@ $(INTERP_ENTRY_OBJ) $(INTERP_MAIN_OBJ)
	$(OBJ_CPY) --strip-debug $@

# ── T2 dynamic-link fixtures: dyn_link mains + libt2 ─────────
# The SONAME of the lib on the link line IS the DT_NEEDED string the
# consumer records, so the missing-library variant links a stub with
# -soname /lib/libabsent.so that the image never stages.
T2_LIB_SRC     := systest/fixtures/t2_lib.c
T2_MAIN_SRC    := systest/fixtures/t2_main.c
T2_LIB_OBJ     := $(OBJ_DIR)/systest/fixtures/t2_lib.o
T2_MAIN_OBJ    := $(OBJ_DIR)/systest/fixtures/t2_main.o
T2_LIBSO       := $(BUILD_DIR)/libt2.so
T2_ABSENT_SO   := $(BUILD_DIR)/libabsent.so
T2_MAIN_ELF    := $(BUILD_DIR)/dyn_link.elf
T2_MISSING_ELF := $(BUILD_DIR)/dyn_link_missing.elf
T2_FIXTURES    := $(T2_LIBSO) $(T2_MAIN_ELF) $(T2_MISSING_ELF)

$(T2_LIB_OBJ): $(T2_LIB_SRC) $(USER_COMPILE_KEY)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(INTERP_BASE_CFLAGS) -fno-builtin -fPIC -c $< -o $@

$(T2_MAIN_OBJ): $(T2_MAIN_SRC) $(USER_COMPILE_KEY)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(INTERP_BASE_CFLAGS) -fno-builtin -fPIE -c $< -o $@

$(T2_LIBSO): $(T2_LIB_OBJ) $(USER_LINK_KEY)
	@mkdir -p $(dir $@)
	$(TARGET_LD) -m $(INTERP_LD_EMUL) -shared -nostdlib --hash-style=sysv \
		-z norelro -z max-page-size=4096 --pack-dyn-relocs=none \
		-soname /lib/libt2.so -o $@ $(T2_LIB_OBJ)
	$(OBJ_CPY) --strip-debug $@
$(T2_ABSENT_SO): $(T2_LIB_OBJ) $(USER_LINK_KEY)
	@mkdir -p $(dir $@)
	$(TARGET_LD) -m $(INTERP_LD_EMUL) -shared -nostdlib --hash-style=sysv \
		-z norelro -z max-page-size=4096 --pack-dyn-relocs=none \
		-soname /lib/libabsent.so -o $@ $(T2_LIB_OBJ)
	$(OBJ_CPY) --strip-debug $@

# ⚠ the entry object provides _start for every T2 main variant: with
# it missing lld warns about the entry symbol and emits e_entry=0,
# which the kernel rejects (entry not inside an executable PT_LOAD).
$(T2_MAIN_ELF): $(INTERP_ENTRY_OBJ) $(T2_MAIN_OBJ) $(T2_LIBSO) $(USER_LINK_KEY)
	@mkdir -p $(dir $@)
	$(TARGET_LD) -m $(INTERP_LD_EMUL) -pie --dynamic-linker /lib/ld.so \
		--hash-style=sysv -z now -z norelro -z max-page-size=4096 \
		--pack-dyn-relocs=none \
		-o $@ $(INTERP_ENTRY_OBJ) $(T2_MAIN_OBJ) $(T2_LIBSO)
	$(OBJ_CPY) --strip-debug $@
$(T2_MISSING_ELF): $(INTERP_ENTRY_OBJ) $(T2_MAIN_OBJ) $(T2_ABSENT_SO) $(USER_LINK_KEY)
	@mkdir -p $(dir $@)
	$(TARGET_LD) -m $(INTERP_LD_EMUL) -pie --dynamic-linker /lib/ld.so \
		--hash-style=sysv -z now -z norelro -z max-page-size=4096 \
		--pack-dyn-relocs=none \
		-o $@ $(INTERP_ENTRY_OBJ) $(T2_MAIN_OBJ) $(T2_ABSENT_SO)
	$(OBJ_CPY) --strip-debug $@

# ── T2 negative fixtures: ABI gate + corrupted dynamic table ──
T2_EXPORT_OBJ  := $(OBJ_DIR)/systest/fixtures/t2_main_export.o
T2_EXPORT_ELF  := $(BUILD_DIR)/dyn_link_export.elf
T2_GNUABI_OBJ  := $(OBJ_DIR)/systest/fixtures/t2_main_gnuabi.o
T2_GNUABI_ELF  := $(BUILD_DIR)/dyn_link_gnuabi.elf
T2_BADRAW_SO   := $(BUILD_DIR)/libbad_dyn_raw.so
T2_BAD_SO      := $(BUILD_DIR)/libbad_dyn.so
T2_BADDYN_ELF  := $(BUILD_DIR)/dyn_link_baddyn.elf
T2_GNUABI_FIXTURE := $(if $(filter aarch64,$(USER_ARCH)),,$(T2_GNUABI_ELF))
T2_NEG_FIXTURES := $(T2_EXPORT_ELF) $(T2_GNUABI_FIXTURE) $(T2_BAD_SO) $(T2_BADDYN_ELF)

$(T2_EXPORT_OBJ): $(T2_MAIN_SRC) $(USER_COMPILE_KEY)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(INTERP_BASE_CFLAGS) -fno-builtin -fPIE -DT2_EXPORT_ONLY -c $< -o $@

$(T2_EXPORT_ELF): $(INTERP_ENTRY_OBJ) $(T2_EXPORT_OBJ) $(T2_LIBSO) $(USER_LINK_KEY)
	@mkdir -p $(dir $@)
	$(TARGET_LD) -m $(INTERP_LD_EMUL) -pie --dynamic-linker /lib/ld.so \
		--hash-style=sysv -z now -z norelro -z max-page-size=4096 \
		--pack-dyn-relocs=none \
		-o $@ $(INTERP_ENTRY_OBJ) $(T2_EXPORT_OBJ) $(T2_LIBSO)
	$(OBJ_CPY) --strip-debug $@

$(T2_GNUABI_OBJ): $(T2_MAIN_SRC) $(USER_COMPILE_KEY)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(INTERP_BASE_CFLAGS) -fno-builtin -fPIE -DT2_GNUABI -c $< -o $@

$(T2_GNUABI_ELF): $(INTERP_ENTRY_OBJ) $(T2_GNUABI_OBJ) $(T2_LIBSO) $(USER_LINK_KEY)
	@mkdir -p $(dir $@)
	$(TARGET_LD) -m $(INTERP_LD_EMUL) -pie --dynamic-linker /lib/ld.so \
		--hash-style=sysv -z now -z norelro -z max-page-size=4096 \
		--pack-dyn-relocs=none \
		-o $@ $(INTERP_ENTRY_OBJ) $(T2_GNUABI_OBJ) $(T2_LIBSO)
	$(OBJ_CPY) --strip-debug $@

# The corrupted-dynamic pair: the raw stub is the link-time input the
# baddyn main records its DT_NEEDED from; the STAGED artifact is the
# patched copy, rebuilt whenever the raw image or the patcher changes.
$(T2_BADRAW_SO): $(T2_LIB_OBJ) $(USER_LINK_KEY)
	@mkdir -p $(dir $@)
	$(TARGET_LD) -m $(INTERP_LD_EMUL) -shared -nostdlib --hash-style=sysv \
		-z norelro -z max-page-size=4096 --pack-dyn-relocs=none \
		-soname /lib/libbad_dyn.so -o $@ $(T2_LIB_OBJ)
	$(OBJ_CPY) --strip-debug $@
$(T2_BAD_SO): $(T2_BADRAW_SO) $(OS01_ROOT)/tools/tests/make_bad_dyn.py
	python3 $(OS01_ROOT)/tools/tests/make_bad_dyn.py --in $< --out $@

$(T2_BADDYN_ELF): $(INTERP_ENTRY_OBJ) $(T2_MAIN_OBJ) $(T2_BADRAW_SO) $(USER_LINK_KEY)
	@mkdir -p $(dir $@)
	$(TARGET_LD) -m $(INTERP_LD_EMUL) -pie --dynamic-linker /lib/ld.so \
		--hash-style=sysv -z now -z norelro -z max-page-size=4096 \
		--pack-dyn-relocs=none \
		-o $@ $(INTERP_ENTRY_OBJ) $(T2_MAIN_OBJ) $(T2_BADRAW_SO)
	$(OBJ_CPY) --strip-debug $@

# ── T3 shared-libc fixture: dyn_libc links /lib/libc.so ────────
# The runtime library enters this build dir from the SAME sysroot
# generation lease the sub-make received (SYSROOT_GENERATION_DIR); the
# top-level publish loop copies it to the artifact dir with the other
# interp fixtures.  Unlike the T2 mains, dyn_libc is compiled with the
# REGULAR user CFLAGS (real libc headers) and linked -pie against the
# shared library, NOT -nostdlib freestanding.
T3_MAIN_SRC    := systest/fixtures/dyn_libc.c
T3_MAIN_OBJ    := $(OBJ_DIR)/systest/fixtures/dyn_libc.o
T3_MAIN_ELF    := $(BUILD_DIR)/dyn_libc.elf

# Real libc startup: crt0.o walks the SysV initial stack into
# __libc_start_main (argv -> environ -> __libc_auxv), so the fixture
# must link crt0.o and NOT the T1 freestanding entry stub (that one
# hands the raw rsp to interp_probe_main and would break the csu walk).
$(T3_MAIN_ELF): $(CRT0_OBJ) $(T3_MAIN_OBJ) $(T3_LIBC_LOCAL) $(USER_LINK_KEY)
	@mkdir -p $(dir $@)
	$(TARGET_LD) -m $(INTERP_LD_EMUL) -pie --dynamic-linker /lib/ld.so \
		--hash-style=sysv -z now -z norelro -z max-page-size=4096 \
		--pack-dyn-relocs=none \
		-o $@ $(CRT0_OBJ) $(T3_MAIN_OBJ) $(T3_LIBC_LOCAL)
	$(OBJ_CPY) --strip-debug $@

T3_FIXTURES := $(T3_LIBC_LOCAL) $(T3_MAIN_ELF)

# ── T3b page-hole fixture: libholes.so (scripted layout) + dyn_hole ──
# The SONAME on the link line IS dyn_hole's DT_NEEDED string; without
# it lld records the BUILD-DIR path and the guest cannot open the
# library (the T2 stub-soname lesson).  The link script fixes the
# segment layout so a full-page hole exists between :ro/:text and
# :text/:data — no segment covers those pages, and lld's default
# grouping (as well as -z separate-loadable-segments) keeps them
# contiguous.
T3B_LIB_LINKSCRIPT := $(INTERP_DIR)/libholes.ld
T3B_LIB_SRC    := systest/fixtures/holes_lib.c
T3B_LIB_OBJ    := $(OBJ_DIR)/systest/fixtures/holes_lib.o
T3B_LIBSO      := $(BUILD_DIR)/libholes.so
T3B_MAIN_SRC   := systest/fixtures/dyn_hole.c
T3B_MAIN_OBJ   := $(OBJ_DIR)/systest/fixtures/dyn_hole.o
T3B_MAIN_ELF   := $(BUILD_DIR)/dyn_hole.elf

$(T3B_LIB_OBJ): $(T3B_LIB_SRC) $(USER_COMPILE_KEY)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(INTERP_BASE_CFLAGS) -fno-builtin -fPIC -c $< -o $@

$(T3B_LIBSO): $(T3B_LIB_OBJ) $(T3B_LIB_LINKSCRIPT) $(USER_LINK_KEY)
	@mkdir -p $(dir $@)
	$(TARGET_LD) -m $(INTERP_LD_EMUL) -shared -nostdlib --hash-style=sysv \
		-z now -z norelro -z max-page-size=4096 \
		--pack-dyn-relocs=none -soname /lib/libholes.so \
		-T $(T3B_LIB_LINKSCRIPT) -o $@ $(T3B_LIB_OBJ)
	$(OBJ_CPY) --strip-debug $@

$(T3B_MAIN_OBJ): $(T3B_MAIN_SRC) $(USER_COMPILE_KEY)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(INTERP_BASE_CFLAGS) -fno-builtin -fPIE -c $< -o $@

$(T3B_MAIN_ELF): $(INTERP_ENTRY_OBJ) $(T3B_MAIN_OBJ) $(T3B_LIBSO) $(USER_LINK_KEY)
	@mkdir -p $(dir $@)
	$(TARGET_LD) -m $(INTERP_LD_EMUL) -pie --dynamic-linker /lib/ld.so \
		--hash-style=sysv -z now -z norelro -z max-page-size=4096 \
		--pack-dyn-relocs=none \
		-o $@ $(INTERP_ENTRY_OBJ) $(T3B_MAIN_OBJ) $(T3B_LIBSO)
	$(OBJ_CPY) --strip-debug $@

T3B_FIXTURES := $(T3B_LIBSO) $(T3B_MAIN_ELF)

# ── DYNLINK-M1 fixtures: 10 shared libs + relative DT_NEEDED + DT_GNU_HASH + $ORIGIN ──
M1_LIB_SRC      := systest/fixtures/m1_lib_gen.c
M1_MAIN_SRC     := systest/fixtures/dyn_m1.c
M1_MAIN_OBJ     := $(OBJ_DIR)/systest/fixtures/dyn_m1.o
M1_MAIN_ELF     := $(BUILD_DIR)/dyn_m1.elf
M1_LIB_IDS      := 0 1 2 3 4 5 6 7 8 9
M1_LIB_SOS      := $(foreach id,$(M1_LIB_IDS),$(BUILD_DIR)/libm1_$(id).so)
M1_LIB9_ABS_SO  := $(BUILD_DIR)/libm1_9_abs.so

define M1_LIB_OBJ_RULE
$(OBJ_DIR)/systest/fixtures/m1_lib_$(1).o: $(M1_LIB_SRC) $(USER_COMPILE_KEY)
	@mkdir -p $$(dir $$@)
	$(EFFECTIVE_CC) $(INTERP_BASE_CFLAGS) -fno-builtin -fPIC -DM1_LIB_ID=$(1) -c $$< -o $$@
endef
$(foreach id,$(M1_LIB_IDS),$(eval $(call M1_LIB_OBJ_RULE,$(id))))

# Link-time-only stub for libm1_9 with absolute SONAME /lib/libm1_9.so
# (never staged into rootfs); libm1_0 links against it while dyn_m1 links
# against bare-SONAME libm1_9.so so runtime exercises cross-path (dev,ino) dedup.
$(M1_LIB9_ABS_SO): $(OBJ_DIR)/systest/fixtures/m1_lib_9.o $(USER_LINK_KEY)
	@mkdir -p $(dir $@)
	$(TARGET_LD) -m $(INTERP_LD_EMUL) -shared -nostdlib --hash-style=gnu \
		-z now -z norelro -z max-page-size=4096 \
		--pack-dyn-relocs=none -soname /lib/libm1_9.so \
		-o $@ $<

$(BUILD_DIR)/libm1_0.so: $(OBJ_DIR)/systest/fixtures/m1_lib_0.o $(M1_LIB9_ABS_SO) $(USER_LINK_KEY)
	@mkdir -p $(dir $@)
	$(TARGET_LD) -m $(INTERP_LD_EMUL) -shared -nostdlib --hash-style=gnu \
		-z now -z norelro -z max-page-size=4096 \
		--pack-dyn-relocs=none -soname libm1_0.so \
		-o $@ $< $(M1_LIB9_ABS_SO)
	$(OBJ_CPY) --strip-debug $@

define M1_LIB_GNU_RULE
$(BUILD_DIR)/libm1_$(1).so: $(OBJ_DIR)/systest/fixtures/m1_lib_$(1).o $(USER_LINK_KEY)
	@mkdir -p $$(dir $$@)
	$(TARGET_LD) -m $(INTERP_LD_EMUL) -shared -nostdlib --hash-style=gnu \
		-z now -z norelro -z max-page-size=4096 \
		--pack-dyn-relocs=none -soname libm1_$(1).so \
		-o $$@ $$<
	$(OBJ_CPY) --strip-debug $$@
endef
$(foreach id,1 2 3 4 5 9,$(eval $(call M1_LIB_GNU_RULE,$(id))))

define M1_LIB_BOTH_RULE
$(BUILD_DIR)/libm1_$(1).so: $(OBJ_DIR)/systest/fixtures/m1_lib_$(1).o $(USER_LINK_KEY)
	@mkdir -p $$(dir $$@)
	$(TARGET_LD) -m $(INTERP_LD_EMUL) -shared -nostdlib --hash-style=both \
		-z now -z norelro -z max-page-size=4096 \
		--pack-dyn-relocs=none -soname libm1_$(1).so \
		-o $$@ $$<
	$(OBJ_CPY) --strip-debug $$@
endef
$(foreach id,6 7,$(eval $(call M1_LIB_BOTH_RULE,$(id))))

$(BUILD_DIR)/libm1_8.so: $(OBJ_DIR)/systest/fixtures/m1_lib_8.o $(USER_LINK_KEY)
	@mkdir -p $(dir $@)
	$(TARGET_LD) -m $(INTERP_LD_EMUL) -shared -nostdlib --hash-style=sysv \
		-z now -z norelro -z max-page-size=4096 \
		--pack-dyn-relocs=none -soname libm1_8.so \
		-o $@ $<
	$(OBJ_CPY) --strip-debug $@

$(M1_MAIN_OBJ): $(M1_MAIN_SRC) $(USER_COMPILE_KEY)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(INTERP_BASE_CFLAGS) -fno-builtin -fPIE -c $< -o $@

$(M1_MAIN_ELF): $(INTERP_ENTRY_OBJ) $(M1_MAIN_OBJ) $(M1_LIB_SOS) $(USER_LINK_KEY)
	@mkdir -p $(dir $@)
	$(TARGET_LD) -m $(INTERP_LD_EMUL) -pie -nostdlib -e _start \
		--dynamic-linker=/lib/ld.so --hash-style=gnu \
		--enable-new-dtags -rpath '$$ORIGIN/../opt/test/m1lib' \
		-z now -z norelro -z max-page-size=4096 \
		--pack-dyn-relocs=none \
		-o $@ $(INTERP_ENTRY_OBJ) $(M1_MAIN_OBJ) $(M1_LIB_SOS)
	$(OBJ_CPY) --strip-debug $@

M1_FIXTURES := $(M1_LIB_SOS) $(M1_MAIN_ELF)

# ── DYNLINK-M2 fixtures: COPY, IRELATIVE, signed ABS64, WEAK/HIDDEN/SYMBOLIC, RELRO, diamond init/fini ──
M2_LIBB_SRC     := systest/fixtures/dyn_m2_b.c
M2_LIBC_SRC     := systest/fixtures/dyn_m2_c.c
M2_LIBA_SRC     := systest/fixtures/dyn_m2_a.c
M2_COPY_SRC     := systest/fixtures/dyn_m2_copy.c
M2_MAIN_SRC     := systest/fixtures/dyn_m2.c

M2_LIBB_OBJ     := $(OBJ_DIR)/systest/fixtures/dyn_m2_b.o
M2_LIBC_OBJ     := $(OBJ_DIR)/systest/fixtures/dyn_m2_c.o
M2_LIBA_OBJ     := $(OBJ_DIR)/systest/fixtures/dyn_m2_a.o
M2_COPY_OBJ     := $(OBJ_DIR)/systest/fixtures/dyn_m2_copy.o
M2_MAIN_OBJ     := $(OBJ_DIR)/systest/fixtures/dyn_m2.o

M2_LIBB_SO      := $(BUILD_DIR)/libm2_b.so
M2_LIBC_SO      := $(BUILD_DIR)/libm2_c.so
M2_LIBA_SO      := $(BUILD_DIR)/libm2_a.so
M2_MAIN_ELF     := $(BUILD_DIR)/dyn_m2.elf

$(M2_LIBB_OBJ): $(M2_LIBB_SRC) $(USER_COMPILE_KEY)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(CFLAGS) -fPIC -c $< -o $@

$(M2_LIBC_OBJ): $(M2_LIBC_SRC) $(USER_COMPILE_KEY)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(CFLAGS) -fPIC -c $< -o $@

M2_IFUNC_TARGET := $(if $(filter aarch64%,$(RUNTIME_TARGET_user)),--target=aarch64-unknown-linux-gnu,--target=x86_64-unknown-linux-gnu)

$(M2_LIBA_OBJ): $(M2_LIBA_SRC) $(USER_COMPILE_KEY)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(CFLAGS) $(M2_IFUNC_TARGET) -fPIC -fno-stack-protector -c $< -o $@

$(M2_COPY_OBJ): $(M2_COPY_SRC) $(USER_COMPILE_KEY)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(CFLAGS) -fPIE -fdirect-access-external-data -c $< -o $@

$(M2_MAIN_OBJ): $(M2_MAIN_SRC) $(USER_COMPILE_KEY)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(CFLAGS) -fPIE -c $< -o $@

$(M2_LIBB_SO): $(M2_LIBB_OBJ) $(T3_LIBC_LOCAL) $(USER_LINK_KEY)
	@mkdir -p $(dir $@)
	$(TARGET_LD) -m $(INTERP_LD_EMUL) -shared -nostdlib --hash-style=gnu \
		-z relro -z now -z max-page-size=4096 \
		--pack-dyn-relocs=none -soname libm2_b.so \
		-o $@ $(M2_LIBB_OBJ) $(T3_LIBC_LOCAL)
	$(OBJ_CPY) --strip-debug $@

$(M2_LIBC_SO): $(M2_LIBC_OBJ) $(M2_LIBB_SO) $(T3_LIBC_LOCAL) $(USER_LINK_KEY)
	@mkdir -p $(dir $@)
	$(TARGET_LD) -m $(INTERP_LD_EMUL) -shared -nostdlib --hash-style=gnu \
		-z relro -z now -z max-page-size=4096 \
		--pack-dyn-relocs=none -soname libm2_c.so \
		-o $@ $(M2_LIBC_OBJ) $(M2_LIBB_SO) $(T3_LIBC_LOCAL)
	$(OBJ_CPY) --strip-debug $@

$(M2_LIBA_SO): $(M2_LIBA_OBJ) $(M2_LIBC_SO) $(M2_LIBB_SO) $(T3_LIBC_LOCAL) $(USER_LINK_KEY)
	@mkdir -p $(dir $@)
	$(TARGET_LD) -m $(INTERP_LD_EMUL) -shared -nostdlib --hash-style=gnu \
		-Bsymbolic -z relro -z now -z max-page-size=4096 \
		--pack-dyn-relocs=none -soname libm2_a.so \
		-o $@ $(M2_LIBA_OBJ) $(M2_LIBC_SO) $(M2_LIBB_SO) $(T3_LIBC_LOCAL)
	$(OBJ_CPY) --strip-debug $@

$(M2_MAIN_ELF): $(CRT0_OBJ) $(M2_MAIN_OBJ) $(M2_COPY_OBJ) $(M2_LIBA_SO) $(M2_LIBB_SO) $(M2_LIBC_SO) $(T3_LIBC_LOCAL) $(USER_LINK_KEY)
	@mkdir -p $(dir $@)
	$(TARGET_LD) -m $(INTERP_LD_EMUL) -pie --export-dynamic \
		--dynamic-linker=/lib/ld.so --hash-style=gnu \
		-z relro -z now -z max-page-size=4096 \
		--pack-dyn-relocs=none \
		-o $@ $(CRT0_OBJ) $(M2_MAIN_OBJ) $(M2_COPY_OBJ) $(M2_LIBA_SO) $(M2_LIBB_SO) $(M2_LIBC_SO) $(T3_LIBC_LOCAL)
	$(OBJ_CPY) --strip-debug $@

M2_FIXTURES := $(M2_LIBB_SO) $(M2_LIBC_SO) $(M2_LIBA_SO) $(M2_MAIN_ELF)

# ── DYNLINK-M3 fixtures: dlopen/dlsym/dlclose/dladdr, LOCAL/GLOBAL/NOLOAD/NEXT/NODELETE, rollback, concurrency ──
M3_DEP_SRC      := systest/fixtures/dyn_m3_dep.c
M3_LOCAL_SRC    := systest/fixtures/dyn_m3_local.c
M3_GLOBAL_SRC   := systest/fixtures/dyn_m3_global.c
M3_WRAP_SRC     := systest/fixtures/dyn_m3_wrap.c
M3_BAD_SRC      := systest/fixtures/dyn_m3_bad.c
M3_MAIN_SRC     := systest/fixtures/dyn_m3.c

M3_DEP_OBJ      := $(OBJ_DIR)/systest/fixtures/dyn_m3_dep.o
M3_LOCAL_OBJ    := $(OBJ_DIR)/systest/fixtures/dyn_m3_local.o
M3_GLOBAL_OBJ   := $(OBJ_DIR)/systest/fixtures/dyn_m3_global.o
M3_WRAP_OBJ     := $(OBJ_DIR)/systest/fixtures/dyn_m3_wrap.o
M3_BAD_OBJ      := $(OBJ_DIR)/systest/fixtures/dyn_m3_bad.o
M3_MAIN_OBJ     := $(OBJ_DIR)/systest/fixtures/dyn_m3.o

M3_DEP_SO       := $(BUILD_DIR)/libm3_dep.so
M3_LOCAL_SO     := $(BUILD_DIR)/libm3_local.so
M3_GLOBAL_SO    := $(BUILD_DIR)/libm3_global.so
M3_WRAP_SO      := $(BUILD_DIR)/libm3_wrap.so
M3_BAD_SO       := $(BUILD_DIR)/libm3_bad.so
M3_MAIN_ELF     := $(BUILD_DIR)/dyn_m3.elf

$(M3_DEP_OBJ): $(M3_DEP_SRC) $(USER_COMPILE_KEY)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(CFLAGS) -fPIC -c $< -o $@

$(M3_LOCAL_OBJ): $(M3_LOCAL_SRC) $(USER_COMPILE_KEY)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(CFLAGS) -fPIC -c $< -o $@

$(M3_GLOBAL_OBJ): $(M3_GLOBAL_SRC) $(USER_COMPILE_KEY)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(CFLAGS) -fPIC -c $< -o $@

$(M3_WRAP_OBJ): $(M3_WRAP_SRC) $(USER_COMPILE_KEY)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(CFLAGS) -fPIC -c $< -o $@

$(M3_BAD_OBJ): $(M3_BAD_SRC) $(USER_COMPILE_KEY)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(CFLAGS) -fPIC -c $< -o $@

$(M3_MAIN_OBJ): $(M3_MAIN_SRC) $(USER_COMPILE_KEY)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(CFLAGS) -fPIE -c $< -o $@

$(M3_DEP_SO): $(M3_DEP_OBJ) $(T3_LIBC_LOCAL) $(USER_LINK_KEY)
	@mkdir -p $(dir $@)
	$(TARGET_LD) -m $(INTERP_LD_EMUL) -shared -nostdlib --hash-style=gnu \
		-z relro -z now -z max-page-size=4096 \
		--pack-dyn-relocs=none -soname libm3_dep.so \
		-o $@ $(M3_DEP_OBJ) $(T3_LIBC_LOCAL)
	$(OBJ_CPY) --strip-debug $@

$(M3_LOCAL_SO): $(M3_LOCAL_OBJ) $(M3_DEP_SO) $(T3_LIBC_LOCAL) $(USER_LINK_KEY)
	@mkdir -p $(dir $@)
	$(TARGET_LD) -m $(INTERP_LD_EMUL) -shared -nostdlib --hash-style=gnu \
		-z relro -z now -z max-page-size=4096 \
		--pack-dyn-relocs=none -soname libm3_local.so \
		-o $@ $(M3_LOCAL_OBJ) $(M3_DEP_SO) $(T3_LIBC_LOCAL)
	$(OBJ_CPY) --strip-debug $@

$(M3_GLOBAL_SO): $(M3_GLOBAL_OBJ) $(T3_LIBC_LOCAL) $(USER_LINK_KEY)
	@mkdir -p $(dir $@)
	$(TARGET_LD) -m $(INTERP_LD_EMUL) -shared -nostdlib --hash-style=gnu \
		-z relro -z now -z max-page-size=4096 \
		--pack-dyn-relocs=none -soname libm3_global.so \
		-o $@ $(M3_GLOBAL_OBJ) $(T3_LIBC_LOCAL)
	$(OBJ_CPY) --strip-debug $@

$(M3_WRAP_SO): $(M3_WRAP_OBJ) $(T3_LIBC_LOCAL) $(USER_LINK_KEY)
	@mkdir -p $(dir $@)
	$(TARGET_LD) -m $(INTERP_LD_EMUL) -shared -nostdlib --hash-style=gnu \
		-z relro -z now -z max-page-size=4096 \
		--pack-dyn-relocs=none -soname libm3_wrap.so \
		-o $@ $(M3_WRAP_OBJ) $(T3_LIBC_LOCAL)
	$(OBJ_CPY) --strip-debug $@

$(M3_BAD_SO): $(M3_BAD_OBJ) $(T3_LIBC_LOCAL) $(USER_LINK_KEY)
	@mkdir -p $(dir $@)
	$(TARGET_LD) -m $(INTERP_LD_EMUL) -shared -nostdlib --hash-style=gnu \
		--allow-shlib-undefined -z relro -z now -z max-page-size=4096 \
		--pack-dyn-relocs=none -soname libm3_bad.so \
		-o $@ $(M3_BAD_OBJ) $(T3_LIBC_LOCAL)
	$(OBJ_CPY) --strip-debug $@

$(M3_MAIN_ELF): $(CRT0_OBJ) $(M3_MAIN_OBJ) $(T3_LIBC_LOCAL) $(USER_LINK_KEY)
	@mkdir -p $(dir $@)
	$(TARGET_LD) -m $(INTERP_LD_EMUL) -pie --export-dynamic \
		--dynamic-linker=/lib/ld.so --hash-style=gnu \
		-z relro -z now -z max-page-size=4096 \
		--pack-dyn-relocs=none -L$(SYSROOT)/usr/lib \
		-o $@ $(CRT0_OBJ) $(M3_MAIN_OBJ) $(T3_LIBC_LOCAL) -ldl
	$(OBJ_CPY) --strip-debug $@

M3_FIXTURES := $(M3_DEP_SO) $(M3_LOCAL_SO) $(M3_GLOBAL_SO) $(M3_WRAP_SO) $(M3_BAD_SO) $(M3_MAIN_ELF)



# ── DYNLINK-M4 fixtures: unified os01_tcb_t, static+dynamic TLS, TLSDESC, DTV, pthread_create/join/detached ──
M4_STATIC_SRC   := systest/fixtures/dyn_m4_static.c
M4_DYN_SRC      := systest/fixtures/dyn_m4_dyn.c
M4_MAIN_SRC     := systest/fixtures/dyn_m4.c

M4_STATIC_OBJ   := $(OBJ_DIR)/systest/fixtures/dyn_m4_static.o
M4_DYN_OBJ      := $(OBJ_DIR)/systest/fixtures/dyn_m4_dyn.o
M4_MAIN_OBJ     := $(OBJ_DIR)/systest/fixtures/dyn_m4.o

M4_STATIC_SO    := $(BUILD_DIR)/libm4_static.so
M4_DYN_SO       := $(BUILD_DIR)/libm4_dyn.so
M4_MAIN_ELF     := $(BUILD_DIR)/dyn_m4.elf

$(M4_STATIC_OBJ): $(M4_STATIC_SRC) $(USER_COMPILE_KEY)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(CFLAGS) -fPIC -c $< -o $@

$(M4_DYN_OBJ): $(M4_DYN_SRC) $(USER_COMPILE_KEY)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(CFLAGS) -fPIC -c $< -o $@

$(M4_MAIN_OBJ): $(M4_MAIN_SRC) $(USER_COMPILE_KEY)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(CFLAGS) -fPIE -c $< -o $@

$(M4_STATIC_SO): $(M4_STATIC_OBJ) $(T3_LIBC_LOCAL) $(USER_LINK_KEY)
	@mkdir -p $(dir $@)
	$(TARGET_LD) -m $(INTERP_LD_EMUL) -shared -nostdlib --hash-style=gnu \
		-z relro -z now -z max-page-size=4096 \
		--pack-dyn-relocs=none -soname libm4_static.so \
		-o $@ $(M4_STATIC_OBJ) $(T3_LIBC_LOCAL)
	$(OBJ_CPY) --strip-debug $@

$(M4_DYN_SO): $(M4_DYN_OBJ) $(T3_LIBC_LOCAL) $(USER_LINK_KEY)
	@mkdir -p $(dir $@)
	$(TARGET_LD) -m $(INTERP_LD_EMUL) -shared -nostdlib --hash-style=gnu \
		-z relro -z now -z max-page-size=4096 \
		--pack-dyn-relocs=none -soname libm4_dyn.so \
		-o $@ $(M4_DYN_OBJ) $(T3_LIBC_LOCAL)
	$(OBJ_CPY) --strip-debug $@

$(M4_MAIN_ELF): $(CRT0_OBJ) $(M4_MAIN_OBJ) $(M4_STATIC_SO) $(T3_LIBC_LOCAL) $(USER_LINK_KEY)
	@mkdir -p $(dir $@)
	$(TARGET_LD) -m $(INTERP_LD_EMUL) -pie --export-dynamic \
		--dynamic-linker=/lib/ld.so --hash-style=gnu \
		-z relro -z now -z max-page-size=4096 \
		--pack-dyn-relocs=none -L$(SYSROOT)/usr/lib \
		-o $@ $(CRT0_OBJ) $(M4_MAIN_OBJ) $(M4_STATIC_SO) $(T3_LIBC_LOCAL) -ldl
	$(OBJ_CPY) --strip-debug $@

M4_FIXTURES := $(M4_STATIC_SO) $(M4_DYN_SO) $(M4_MAIN_ELF)

# Structural gate: the ELF shapes the interpreter contract relies on.
INTERP_CHECK_STAMP := $(BUILD_DIR)/.interp-fixtures.checked
$(INTERP_CHECK_STAMP): $(INTERP_FIXTURES) $(T2_FIXTURES) $(T2_NEG_FIXTURES) $(T3_FIXTURES) $(T3B_FIXTURES) $(M1_FIXTURES) $(M2_FIXTURES) $(M3_FIXTURES) $(M4_FIXTURES) $(OS01_ROOT)/tools/tests/check_interp_fixture.py
	python3 $(OS01_ROOT)/tools/tests/check_interp_fixture.py \
		--readelf "$(LLVM_READELF)" \
		--ldso $(INTERP_LDSO_ELF) --dyn $(INTERP_MAIN_ELF) \
		--dynlink $(T2_MAIN_ELF) --dynmissing $(T2_MISSING_ELF) \
		--libt2 $(T2_LIBSO) \
		--dynexport $(T2_EXPORT_ELF) \
		$(if $(T2_GNUABI_FIXTURE),--dngnuabi $(T2_GNUABI_FIXTURE)) --libbad $(T2_BAD_SO) \
		--dynbaddyn $(T2_BADDYN_ELF) \
		--dynlibc $(T3_MAIN_ELF) --libc $(T3_LIBC_LOCAL) \
		--dynhole $(T3B_MAIN_ELF) --libholes $(T3B_LIBSO) \
		--dynm1 $(M1_MAIN_ELF) --libm1-0 $(BUILD_DIR)/libm1_0.so \
		--libm1-6 $(BUILD_DIR)/libm1_6.so --libm1-8 $(BUILD_DIR)/libm1_8.so \
		--libm1-9 $(BUILD_DIR)/libm1_9.so \
		--dynm2 $(M2_MAIN_ELF) --libm2-a $(M2_LIBA_SO) \
		--libm2-b $(M2_LIBB_SO) --libm2-c $(M2_LIBC_SO)
	@touch $@
endif

.PHONY: all clean
all: $(PROGRAMS) $(RUNTIME_PROBE_ELF) $(ASLR_B_EXEC_ELF) $(LINUX_SMOKE_ELF) $(PTLS_FIXTURES) \
     $(PTLS_CHECK_STAMP) $(INTERP_FIXTURES) $(T2_FIXTURES) $(T2_NEG_FIXTURES) \
     $(T3_FIXTURES) $(T3B_FIXTURES) $(M1_FIXTURES) $(M2_FIXTURES) $(M3_FIXTURES) $(M4_FIXTURES) $(INTERP_RUNTIME_ELF) \
     $(INTERP_CHECK_STAMP) $(DOOM_ARCHIVE)

$(OBJ_DIR)/%.o: %.c $(USER_COMPILE_KEY)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(CFLAGS) -MD -MP -c $< -o $@

$(OBJ_DIR)/%.o: %.S $(USER_COMPILE_KEY)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(CFLAGS) -MD -MP -c $< -o $@

# Compile shared sources once with global flags. App flags affect local sources.
user_objects = $(addprefix $(OBJ_DIR)/,$(addsuffix .o,$(basename $(1))))
USER_OBJECTS := $(call user_objects,$(USER_FLAT_SOURCES))

USER_SHARED_LIBS := m gfx wm ui
user_dyn_lib_dep = $(foreach tok,$(filter -l%,$(1)),$(if $(filter $(patsubst -l%,%,$(tok)),$(USER_SHARED_LIBS)),$(TARGET_LIBDIR_LOCAL)/lib$(patsubst -l%,%,$(tok)).so,$(TARGET_LIBDIR_LOCAL)/lib$(patsubst -l%,%,$(tok)).a)) $(filter %.a,$(1))
user_dyn_ldlibs  = $(foreach tok,$(1),$(if $(filter $(patsubst -l%,%,$(tok)),$(USER_SHARED_LIBS)),$(TARGET_LIBDIR_LOCAL)/lib$(patsubst -l%,%,$(tok)).so,$(tok)))

define flat_program
ifeq ($$(filter $(1),$(USER_DYNAMIC_PROGRAMS)),)
$(BUILD_DIR)/$(1).elf: $(OBJ_DIR)/$(1).o $(COMMON_LINK_DEPS) $(TARGET_LIBC)
	@mkdir -p $$(dir $$@)
	$$(TARGET_LD) $$(USER_RAW_LDFLAGS) -o $$@ $$(CRT0_OBJ) $(OBJ_DIR)/$(1).o -lc
	$$(OBJ_CPY) --strip-debug $$@
else
$(BUILD_DIR)/$(1).elf: $(OBJ_DIR)/$(1).o $(COMMON_LINK_DEPS) $(TARGET_LIBDIR_LOCAL)/libc.so
	@mkdir -p $$(dir $$@)
	$$(TARGET_LD) $$(USER_DYNAMIC_LDFLAGS) \
		-o $$@ $$(CRT0_OBJ) $(OBJ_DIR)/$(1).o $(TARGET_LIBDIR_LOCAL)/libc.so
	$$(OBJ_CPY) --strip-debug $$@
endif
endef
$(foreach app,$(USER_FLAT_PROGRAMS),$(eval $(call flat_program,$(app))))

define directory_program
USER_APP_$(1)_OBJECTS := $(call user_objects,$(USER_APP_$(1)_SOURCES)) $(USER_APP_$(1)_EXTRA_OBJS)
USER_OBJECTS += $$(filter %.o,$$(USER_APP_$(1)_OBJECTS))
$$(OBJ_DIR)/$(1)/.app_key: USER_COMPILE_KEY_FORCE
	@mkdir -p $$(dir $$@)
	@printf '%s\n' 'cflags=$(strip $$(USER_APP_$(1)_CFLAGS)) ldflags=$(strip $$(USER_APP_$(1)_LDFLAGS))' > $$@.new
	@cmp -s $$@.new $$@ || mv -f $$@.new $$@
$(call user_objects,$(filter $(USER_APP_$(1)_DIR)/%,$(USER_APP_$(1)_SOURCES))): override CFLAGS += $(USER_APP_$(1)_CFLAGS)
$(call user_objects,$(USER_APP_$(1)_SOURCES)): $(USER_APP_$(1)_DIR)/app.mk $$(OBJ_DIR)/$(1)/.app_key
ifeq ($$(filter $(1),$(USER_DYNAMIC_PROGRAMS)),)
$(BUILD_DIR)/$(1).elf: $$(USER_APP_$(1)_OBJECTS) $(COMMON_LINK_DEPS) $(USER_APP_$(1)_DIR)/app.mk $$(call user_lib_dep,$$(USER_APP_$(1)_LDLIBS)) $$(OBJ_DIR)/$(1)/.app_key $(TARGET_LIBC)
	@mkdir -p $$(dir $$@)
	$$(TARGET_LD) $$(USER_RAW_LDFLAGS) $(USER_APP_$(1)_LDFLAGS) -o $$@ $$(CRT0_OBJ) $$(USER_APP_$(1)_OBJECTS) $(USER_APP_$(1)_LDLIBS) -lc
	$$(OBJ_CPY) --strip-debug $$@
else
$(BUILD_DIR)/$(1).elf: $$(USER_APP_$(1)_OBJECTS) $(COMMON_LINK_DEPS) $(USER_APP_$(1)_DIR)/app.mk $$(call user_dyn_lib_dep,$$(USER_APP_$(1)_LDLIBS)) $$(OBJ_DIR)/$(1)/.app_key $(TARGET_LIBDIR_LOCAL)/libc.so
	@mkdir -p $$(dir $$@)
	$$(TARGET_LD) $$(USER_DYNAMIC_LDFLAGS) $(USER_APP_$(1)_LDFLAGS) -o $$@ $$(CRT0_OBJ) $$(USER_APP_$(1)_OBJECTS) $$(call user_dyn_ldlibs,$$(USER_APP_$(1)_LDLIBS)) $(TARGET_LIBDIR_LOCAL)/libc.so
	$$(OBJ_CPY) --strip-debug $$@
endif
endef
$(foreach app,$(USER_DIRECTORY_PROGRAMS),$(eval $(call directory_program,$(app))))

.SECONDARY: $(USER_OBJECTS)
-include $(filter %.d,$(USER_OBJECTS:.o=.d))

USER_DEBT_FIXTURE_SOURCES := \
    systest/fixtures/aslr_b_exec.S \
    systest/fixtures/linux_smoke.S systest/fixtures/linux_smoke.c \
    $(INTERP_DIR)/interp_entry.S ldso/ldso.c \
    $(if $(filter aarch64,$(USER_ARCH)),ldso/arch/aarch64/tlsdesc.S) \
    systest/fixtures/ptls_entry.S systest/fixtures/ptls_probe.c \
    systest/fixtures/interp_probe.c \
    $(T2_LIB_SRC) $(T2_MAIN_SRC) $(T3_MAIN_SRC) \
    $(T3B_LIB_SRC) $(T3B_MAIN_SRC) $(M1_LIB_SRC) $(M1_MAIN_SRC) \
    $(M2_LIBB_SRC) $(M2_LIBC_SRC) $(M2_LIBA_SRC) $(M2_COPY_SRC) $(M2_MAIN_SRC) \
    $(M3_DEP_SRC) $(M3_LOCAL_SRC) $(M3_GLOBAL_SRC) $(M3_WRAP_SRC) $(M3_BAD_SRC) $(M3_MAIN_SRC) \
    $(M4_STATIC_SRC) $(M4_DYN_SRC) $(M4_MAIN_SRC)

.PHONY: print-debt-user-sources
print-debt-user-sources:
	@for s in $(sort $(USER_FLAT_SOURCES) $(foreach app,$(USER_DIRECTORY_PROGRAMS),$(USER_APP_$(app)_SOURCES)) $(USER_DEBT_FIXTURE_SOURCES)); do printf 'source\t%s\n' "$$s"; done

ifneq ($(filter test_gfx,$(USER_PROGRAMS)),)
all: $(BUILD_DIR)/font_static_probe.elf
$(BUILD_DIR)/font_static_probe.elf: $(USER_APP_test_gfx_OBJECTS) $(COMMON_LINK_DEPS) \
        $(call user_lib_dep,-lgfx -lm) $(TARGET_LIBC)
	$(TARGET_LD) $(USER_RAW_LDFLAGS) -o $@ $(CRT0_OBJ) $(USER_APP_test_gfx_OBJECTS) -lgfx -lm -lc
	$(OBJ_CPY) --strip-debug $@
endif

clean:
	rm -rf $(BUILD_DIR)
