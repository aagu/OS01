# ── Architecture ────────────────────────────────────────────
# Cross-compile default: when invoked from a profile component rule
# (e.g. mk/components/image.mk building an aarch64 libk.a), the caller
# passes ARCH=<arch> on the make command line; that overrides the
# HOSTARCH ?= default. x86_64 stays the default so the libc/install
# sysroot path (userland profiles only) keeps working unchanged.
HOSTARCH  ?= x86_64
ifeq ($(origin ARCH),command line)
HOSTARCH := $(ARCH)
endif
ARCHDIR   := arch/$(HOSTARCH)
LOCAL_MAKEFILE := $(abspath $(lastword $(MAKEFILE_LIST)))

# ── Profile-only contract ───────────────────────────────────
# The root Makefile is the only supported entry; component Makefiles
# require OS01_PROFILE_FILE at parse time. Build dir and toolchain come
# from the selected profile (LIBC_BUILD_DIR).
ifeq ($(strip $(OS01_PROFILE_FILE)),)
$(error invoke from the repository root: make PROFILE=x86_64-clang <target>)
endif
ifeq ($(wildcard $(OS01_PROFILE_FILE)),)
$(error OS01_PROFILE_FILE='$(OS01_PROFILE_FILE)' does not exist; invoke from the repository root)
endif
include $(OS01_PROFILE_FILE)
BUILD_DIR := $(LIBC_BUILD_DIR)

# ── Load architecture config ────────────────────────────────
include $(ARCHDIR)/make.config

# ── Compile flags ──────────────────────────────────────────
COMMON_CFLAGS := $(CFLAGS) -ffreestanding -Wall -Wextra -Iinclude -fomit-frame-pointer
CFLAGS        := $(COMMON_CFLAGS) -D__is_libc -fstack-protector-strong $(ARCH_CFLAGS)
LIBK_CFLAGS   := $(COMMON_CFLAGS) -D__is_libk -mno-red-zone -I../kernel/include -fno-stack-protector $(KERNEL_ARCH_CFLAGS)

# ── Source discovery (wildcard — no manual lists!) ──────────
# Both x86_64 and aarch64 build the full userland libc.a AND the same
# unified freestanding kernel subset libk.a (no user-syscall wrappers, no
# floating-point objects that violate aarch64's -mgeneral-regs-only).
#
# `stdlib/realpath.c` is in the unified libk list for the libk SURFACE only:
# under __is_libk the file compiles to the historical empty shell (it answers
# NULL), so the kernel archive exports the symbol without gaining an object
# that would issue user syscalls.  The user-space implementation is in the
# same file, behind `#ifndef __is_libk`.
LIBK_C_SOURCES := \
    $(wildcard ctype/*.c) \
    $(wildcard errno/*.c) \
    $(wildcard list/*.c) \
    $(wildcard rbtree/*.c) \
    stdlib/calloc.c stdlib/malloc.c stdlib/reallocarray.c \
    stdlib/realpath.c stdlib/strtol.c \
    stdio/vsprintf.c stdio/vsnprintf.c stdio/sprintf.c \
    $(wildcard string/*.c) \
    $(filter-out ssp/ssp.c, $(wildcard ssp/*.c))

LIBC_C_SOURCES := \
    $(wildcard ctype/*.c) \
    $(wildcard errno/*.c) \
    $(wildcard list/*.c) \
    $(wildcard rbtree/*.c) \
    $(wildcard network/*.c) \
    $(wildcard stdio/*.c) \
    $(wildcard stdlib/*.c) \
    $(wildcard string/*.c) \
    $(wildcard time/*.c) \
    $(wildcard sys/stat/*.c) \
    $(wildcard unistd/*.c) \
    $(wildcard termios/*.c) \
    $(wildcard socket/*.c) \
    $(wildcard netdb/*.c) \
    $(wildcard sched/*.c) \
    $(wildcard xattr/*.c) \
    $(wildcard resource/*.c) \
    $(wildcard pwd/*.c) \
    $(wildcard grp/*.c) \
    $(wildcard csu/*.c) \
    $(wildcard dlfcn/*.c) \
    $(wildcard signal/*.c) \
    $(wildcard libgen/*.c) \
    $(wildcard pthread/*.c) \
    $(wildcard random/*.c) \
    $(wildcard ssp/*.c)

# Remove duplicates: free.c conflicts with malloc.c (chown.c conflict gone — uid_stubs.c deleted)
LIBK_C_SOURCES := $(filter-out stdlib/free.c, $(LIBK_C_SOURCES))
LIBC_C_SOURCES := $(filter-out stdlib/free.c, $(LIBC_C_SOURCES))

# ── libm (vendored musl math subset) ──────────────────────────
# The 16 base-algebra symbols live in their OWN archive: the sysroot
# publishes it as usr/lib/libm.a and the linker resolves -lm against it.
# libm is NOT part of libk.a (the kernel stays FP-free) and the math
# sources are NOT part of LIBC_C_SOURCES (that list builds libc.a).
# The sources use integer bit manipulation only; the floating-point unit
# is never asked to do arithmetic.
LIBM_C_SOURCES := $(wildcard math/*.c)
LIBM_OBJS := $(addprefix $(BUILD_DIR)/, $(LIBM_C_SOURCES:.c=.o))
LIBM_PIC_OBJS := $(addprefix $(BUILD_DIR)/, $(LIBM_C_SOURCES:.c=.pic.o))

# Object files (inside BUILD_DIR)
# string/memcmp.c → build/x86_64/libc/string/memcmp.o     (libc)
#                  → build/x86_64/libc/string/memcmp.libk.o (libk)
LIBC_OBJS := $(addprefix $(BUILD_DIR)/, $(LIBC_C_SOURCES:.c=.o))
LIBK_OBJS := $(addprefix $(BUILD_DIR)/, $(LIBK_C_SOURCES:.c=.libk.o))

# Arch-specific objects (if any)
LIBC_ARCH_OBJS := $(addprefix $(BUILD_DIR)/, $(ARCH_FREEOBJS))
LIBK_ARCH_OBJS := $(addprefix $(BUILD_DIR)/, $(ARCH_FREEOBJS:.o=.libk.o))
LIBC_HOSTED_OBJS := $(addprefix $(BUILD_DIR)/, $(ARCH_HOSTEDOBJS))

LIBC_ALL_OBJS := $(LIBC_OBJS) $(LIBC_ARCH_OBJS) $(LIBC_HOSTED_OBJS)
LIBK_ALL_OBJS := $(LIBK_OBJS) $(LIBK_ARCH_OBJS)

# ── Archives ─────────────────────────────────────────────────
# Archives live under the profile build dir (LIBC_BUILD_DIR), never in the
# libc/ source tree.
LIBC_ARCHIVE := $(LIBC_BUILD_DIR)/lib/libc.a
LIBK_ARCHIVE := $(LIBC_BUILD_DIR)/lib/libk.a
LIBM_ARCHIVE := $(LIBC_BUILD_DIR)/lib/libm.a
LIBDL_ARCHIVE := $(LIBC_BUILD_DIR)/lib/libdl.a
# aarch64 cross-compile (2026-11-18): libc.a is now built alongside libk.a
# — the userland capability stages both into the aarch64 sysroot.  The
# historical x86-only blocker (syscall.h inline asm) is resolved at the
# header with an __aarch64__ SVC branch.
# Archive tool: TARGET_AR comes from the profile (spec profile variable);
# a command-line override wins.
TARGET_AR ?= $(AR)

# ── Targets ────────────────────────────────────────────────
.PHONY: all clean install install-headers install-libs
# FORCE-style phonies (see LIBC_KEY_FORCE below) — LIBC_OBJLIST_FORCE
# drives the libc.a object-list stamp: an archive member list that shrank
# (or grew) must relink even when every remaining .o is older than the
# archive (`ar rcs` never removes members).
.PHONY: LIBC_OBJLIST_FORCE

all: $(LIBC_ARCHIVE) $(LIBK_ARCHIVE) $(LIBM_ARCHIVE) $(LIBDL_ARCHIVE)

# libc.a object-list stamp (T3, spec 2026-11-28-dyn-libc-x86 §libc.so 构建
# 2): FORCE-rewritten list of the current objects, compared before being
# moved into place.  It is a NORMAL prerequisite of the archive (an
# order-only prereq would not trigger a rebuild when only the stamp
# changes) and the recipe passes $(LIBC_ALL_OBJS) EXPLICITLY — with `$^`
# the stamp text itself would be archived (llvm-ar packs it, lld then
# rejects the non-ET_REL member).
LIBC_OBJLIST_STAMP := $(LIBC_BUILD_DIR)/.libc_objlist.stamp
$(LIBC_OBJLIST_STAMP): LIBC_OBJLIST_FORCE
	@mkdir -p $(dir $@)
	@printf '%s\n' $(LIBC_ALL_OBJS) > $@.tmp
	@cmp -s $@.tmp $@ || mv -f $@.tmp $@

$(LIBC_ARCHIVE): $(LIBC_ALL_OBJS) $(LIBC_OBJLIST_STAMP)
	@mkdir -p $(dir $@)
	@rm -f $@
	$(TARGET_AR) rcs $@ $(LIBC_ALL_OBJS)

LIBK_OBJLIST_STAMP := $(LIBC_BUILD_DIR)/.libk_objlist.stamp
$(LIBK_OBJLIST_STAMP): LIBC_OBJLIST_FORCE
	@mkdir -p $(dir $@)
	@printf '%s\n' $(LIBK_ALL_OBJS) > $@.tmp
	@cmp -s $@.tmp $@ && rm -f $@.tmp || mv -f $@.tmp $@

$(LIBK_ARCHIVE): $(LIBK_ALL_OBJS) $(LIBK_OBJLIST_STAMP)
	@mkdir -p $(dir $@)
	@rm -f $@
	$(TARGET_AR) rcs $@ $(LIBK_ALL_OBJS)

# The archive is rebuilt from scratch: `ar rcs` only adds and replaces
# members, so a source list that shrank would leave the removed members
# behind in the published libm.a.
LIBM_OBJLIST_STAMP := $(LIBC_BUILD_DIR)/.libm_objlist.stamp
$(LIBM_OBJLIST_STAMP): LIBC_OBJLIST_FORCE
	@mkdir -p $(dir $@)
	@printf '%s\n' $(LIBM_OBJS) > $@.tmp
	@cmp -s $@.tmp $@ && rm -f $@.tmp || mv -f $@.tmp $@

$(LIBM_ARCHIVE): $(LIBM_OBJS) $(LIBM_OBJLIST_STAMP)
	@mkdir -p $(dir $@)
	@rm -f $@
	$(TARGET_AR) rcs $@ $(LIBM_OBJS)

# Empty libdl.a stub: dl* symbols live in libc.so / libc.a; -ldl links cleanly.
$(LIBDL_ARCHIVE):
	@mkdir -p $(dir $@)
	@rm -f $@
	$(TARGET_AR) rcs $@

# ── libc.so (T3 shared libc, x86_64 only) ──────────────────
# A dedicated -fPIC pass builds the SAME sources as libc.a into PIC
# objects; lld links them into a shared object with the pinned dynamic
# flags (spec 2026-11-28-dyn-libc-x86 §libc.so 构建).  The hosted arch
# objects (setjmp/sigreturn_trampoline) join unchanged — they are already
# position-independent asm, and libc.so MUST export them: eager -z now
# binding resolves every strong undefined at load, so a missing
# sigreturn_trampoline would kill every dynamic exec that links
# sigaction (host-verified).  crt0.o stays a separately published
# startup object and is NOT part of the shared object.
ifneq ($(filter x86_64 aarch64,$(HOSTARCH)),)

LIBC_PIC_CFLAGS := $(COMMON_CFLAGS) -D__is_libc -fstack-protector-strong $(subst -fPIE,-fPIC,$(ARCH_CFLAGS))

LIBC_PIC_OBJS := $(addprefix $(BUILD_DIR)/, $(LIBC_C_SOURCES:.c=.pic.o)) $(LIBC_HOSTED_OBJS)

LIBC_PIC_COMPILE_KEY := $(BUILD_DIR)/.libc_pic_compile.key
$(LIBC_PIC_COMPILE_KEY): LIBC_KEY_FORCE
	@mkdir -p $(dir $@)
	@printf '%s\n' 'compiler=$(EFFECTIVE_CC) toolchain=$(shell $(EFFECTIVE_CC) --version 2>/dev/null | head -1) cflags=$(strip $(LIBC_PIC_CFLAGS))' > $@.new
	@cmp -s $@.new $@ || mv -f $@.new $@

$(BUILD_DIR)/%.pic.o: %.c $(LIBC_PIC_COMPILE_KEY)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(LIBC_PIC_CFLAGS) -MMD -MP -c $< -o $@

LIBC_SO_LD_EMUL := $(if $(filter aarch64,$(HOSTARCH)),aarch64elf,elf_x86_64)
LIBC_SO_LDFLAGS := -m $(LIBC_SO_LD_EMUL) -shared --hash-style=sysv -z now -z norelro \
  -z max-page-size=4096 --pack-dyn-relocs=none -z defs
LIBC_SO := $(LIBC_BUILD_DIR)/lib/libc.so
SONAME_LIBC := /lib/libc.so

# Link key (normal prerequisite, USER_LINK_KEY pattern): deleting a
# source shortens the object list and changing SONAME/flags leaves every
# object timestamp untouched — without the key make would skip the link
# and re-publish a stale .so into the sysroot.
LIBC_SO_LINK_KEY := $(LIBC_BUILD_DIR)/.libc_so_link.key
$(LIBC_SO_LINK_KEY): LIBC_KEY_FORCE
	@mkdir -p $(dir $@)
	@printf '%s\n' 'linker=$(TARGET_LD) objects=$(strip $(LIBC_PIC_OBJS)) ldflags=$(strip $(LIBC_SO_LDFLAGS)) soname=$(SONAME_LIBC)' > $@.new
	@cmp -s $@.new $@ || mv -f $@.new $@

$(LIBC_SO): $(LIBC_PIC_OBJS) $(LIBC_SO_LINK_KEY)
	@mkdir -p $(dir $@)
	@rm -f $@
	$(TARGET_LD) $(LIBC_SO_LDFLAGS) -soname $(SONAME_LIBC) -o $@ $(LIBC_PIC_OBJS)

LIBM_SO := $(LIBC_BUILD_DIR)/lib/libm.so
SONAME_LIBM := /lib/libm.so
LIBM_SO_LINK_KEY := $(LIBC_BUILD_DIR)/.libm_so_link.key
$(LIBM_SO_LINK_KEY): LIBC_KEY_FORCE
	@mkdir -p $(dir $@)
	@printf '%s\n' 'linker=$(TARGET_LD) objects=$(strip $(LIBM_PIC_OBJS)) ldflags=$(strip $(LIBC_SO_LDFLAGS)) soname=$(SONAME_LIBM)' > $@.new
	@cmp -s $@.new $@ || mv -f $@.new $@

$(LIBM_SO): $(LIBM_PIC_OBJS) $(LIBC_SO) $(LIBM_SO_LINK_KEY)
	@mkdir -p $(dir $@)
	@rm -f $@
	$(TARGET_LD) $(LIBC_SO_LDFLAGS) -soname $(SONAME_LIBM) -o $@ $(LIBM_PIC_OBJS) $(LIBC_SO)

endif # HOSTARCH in x86_64 aarch64

# ── Compile keys ───────────────────────────────────────────
LIBC_COMPILE_KEY := $(BUILD_DIR)/.libc_compile.key
LIBK_COMPILE_KEY := $(BUILD_DIR)/.libk_compile.key

.PHONY: LIBC_KEY_FORCE LIBK_KEY_FORCE
LIBC_KEY_FORCE:
LIBK_KEY_FORCE:

$(LIBC_COMPILE_KEY): LIBC_KEY_FORCE
	@mkdir -p $(dir $@)
	@printf '%s\n' 'compiler=$(EFFECTIVE_CC) toolchain=$(shell $(EFFECTIVE_CC) --version 2>/dev/null | head -1) cflags=$(strip $(CFLAGS))' > $@.new
	@cmp -s $@.new $@ || mv -f $@.new $@

$(LIBK_COMPILE_KEY): LIBK_KEY_FORCE
	@mkdir -p $(dir $@)
	@printf '%s\n' 'compiler=$(EFFECTIVE_CC) toolchain=$(shell $(EFFECTIVE_CC) --version 2>/dev/null | head -1) cflags=$(strip $(LIBK_CFLAGS))' > $@.new
	@cmp -s $@.new $@ || mv -f $@.new $@

# ── Compile rules ──────────────────────────────────────────
$(BUILD_DIR)/%.o: %.c $(LIBC_COMPILE_KEY)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(CFLAGS) -MMD -MP -c $< -o $@

$(BUILD_DIR)/%.o: %.S $(LIBC_COMPILE_KEY)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(CFLAGS) -MMD -MP -c $< -o $@

$(BUILD_DIR)/%.libk.o: %.c $(LIBK_COMPILE_KEY)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(LIBK_CFLAGS) -MMD -MP -c $< -o $@

$(BUILD_DIR)/%.libk.o: %.S $(LIBK_COMPILE_KEY)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(LIBK_CFLAGS) -MMD -MP -c $< -o $@

# ── Installation (staging tree) ─────────────────────────────
# REBUILDS the staging tree from source (rm -rf then re-install) so
# headers/archives removed from libc/ do not linger in staging (spec:
# deleted/renamed paths must vanish from the next generation). The two
# sub-installs run through an inner make AFTER the cleanup, so they never
# race with the rm -rf under -j.
install:
	@test -n "$(INSTALL_ROOT)" || { echo "ERROR: install (profile mode) requires INSTALL_ROOT (staging tree)"; exit 1; }
	rm -rf $(INSTALL_ROOT)
	@# ARCH is forwarded explicitly: the controlled sub-make boundary runs
	@# with MAKEOVERRIDES= (mk/project.mk), so the inner make would lose
	@# the command-line ARCH and default HOSTARCH to x86_64.
	$(MAKE) install-headers install-libs ARCH=$(HOSTARCH)
	@find $(INSTALL_ROOT) -type f ! -name manifest | sed 's|^$(INSTALL_ROOT)/||' | sort > $(INSTALL_ROOT)/manifest

install-headers:
	@test -n "$(INSTALL_ROOT)" || { echo "ERROR: install (profile mode) requires INSTALL_ROOT (staging tree)"; exit 1; }
	mkdir -p $(INSTALL_ROOT)/usr/include
	cp -R --preserve=timestamps include/. $(INSTALL_ROOT)/usr/include/.

# C runtime startup object (libc/arch/$(HOSTARCH)/crt0.S): installed into
# the sysroot as a STANDALONE object, never an archive member — nothing
# references _start, so an archive member would never be pulled; consumers
# (user/Makefile, the busybox adapter) link $(SYSROOT)/usr/lib/crt0.o
# explicitly, like glibc/musl ship crt1.o.
CRT0_OBJECT := $(BUILD_DIR)/arch/$(HOSTARCH)/crt0.o

# libc.so rides the standard install path (T3): the top-level `make lib`
# goes through sysroot staging -> `install` -> `install-headers
# install-libs`, so `all` alone would never build or install it.  Empty
# on aarch64 (HOSTARCH != x86_64 never defines LIBC_SO).  Recursively
# expanded (=): an immediate := would evaluate $(LIBC_SO) at THIS parse
# point — before its definition later in the file — and collapse to
# empty, silently dropping libc.so from install-libs.
LIBC_SO_PUBLISH = $(if $(filter x86_64 aarch64,$(HOSTARCH)),$(LIBC_SO))
LIBM_SO_PUBLISH = $(if $(filter x86_64 aarch64,$(HOSTARCH)),$(LIBM_SO))

install-libs: $(LIBC_ARCHIVE) $(LIBK_ARCHIVE) $(LIBM_ARCHIVE) $(LIBDL_ARCHIVE) $(CRT0_OBJECT) $(LIBC_SO_PUBLISH) $(LIBM_SO_PUBLISH)
	@test -n "$(INSTALL_ROOT)" || { echo "ERROR: install (profile mode) requires INSTALL_ROOT (staging tree)"; exit 1; }
	mkdir -p $(INSTALL_ROOT)/usr/lib
	cp $(LIBC_ARCHIVE) $(INSTALL_ROOT)/usr/lib/libc.a
	cp $(LIBK_ARCHIVE) $(INSTALL_ROOT)/usr/lib/libk.a
	cp $(LIBM_ARCHIVE) $(INSTALL_ROOT)/usr/lib/libm.a
	cp $(LIBDL_ARCHIVE) $(INSTALL_ROOT)/usr/lib/libdl.a
	cp $(CRT0_OBJECT) $(INSTALL_ROOT)/usr/lib/crt0.o
ifneq ($(strip $(LIBC_SO_PUBLISH)),)
	cp $(LIBC_SO) $(INSTALL_ROOT)/usr/lib/libc.so
	cp $(LIBM_SO) $(INSTALL_ROOT)/usr/lib/libm.so
endif

# ── Clean ──────────────────────────────────────────────────
clean:
	rm -rf $(BUILD_DIR)

# ── Debt probe query (read-only) ───────────────────────────
LIBC_DEBT_ARCH_SOURCES := $(foreach o,$(ARCH_FREEOBJS) $(ARCH_HOSTEDOBJS),$(firstword $(wildcard $(o:.o=.c) $(o:.o=.S))))
LIBC_DEBT_CRT0_SOURCE := $(firstword $(wildcard arch/$(HOSTARCH)/crt0.S arch/$(HOSTARCH)/crt0.c))

.PHONY: print-debt-libc-sources
print-debt-libc-sources:
	@for s in $(sort $(LIBC_C_SOURCES) $(LIBK_C_SOURCES) $(LIBM_C_SOURCES) $(LIBC_DEBT_ARCH_SOURCES) $(LIBC_DEBT_CRT0_SOURCE)); do printf 'source\t%s\n' "$$s"; done

# ── Dependency tracking ────────────────────────────────────
# Deferred (=): LIBC_PIC_OBJS is defined near the end of this file; an
# immediate := here would silently include nothing for the PIC pass.
ALL_DEPS = $(patsubst %.o,%.d,$(LIBC_ALL_OBJS)) $(patsubst %.o,%.d,$(LIBK_ALL_OBJS)) $(patsubst %.o,%.d,$(LIBM_OBJS)) $(patsubst %.o,%.d,$(LIBC_PIC_OBJS))
-include $(ALL_DEPS)

