# ── libgui Makefile (staging component — spec: single-writer sysroot)
#
# This Makefile is the build driver for the userland native GUI static
# library (libgui.a). Its install target stages the library, the public
# headers (gui.h, gui_platform.h, gui_input.h, gui_theme.h, gui_widget.h,
# gui_event.h, gui_layout.h, gui_focus.h) and license into $(STAGING_DIR)/gui,
# NEVER into the final sysroot.
# mk/components/sysroot.mk is the SINGLE WRITER of the sysroot generation;
# this Makefile only produces a manifest via find and lets sysroot.mk consume it.
LOCAL_MAKEFILE := $(abspath $(lastword $(MAKEFILE_LIST)))

ifeq ($(strip $(OS01_PROFILE_FILE)),)
$(error invoke from the repository root: make PROFILE=x86_64-clang <target>)
endif
ifeq ($(wildcard $(OS01_PROFILE_FILE)),)
$(error OS01_PROFILE_FILE='$(OS01_PROFILE_FILE)' does not exist; invoke from the repository root)
endif
include $(OS01_PROFILE_FILE)

BUILD_DIR := $(LIBGUI_BUILD_DIR)
LIBGUI_DIR := $(abspath $(dir $(LOCAL_MAKEFILE)))
OS01_ROOT := $(abspath $(LIBGUI_DIR)/..)

include $(OS01_ROOT)/thirdpart/lvgl.manifest

LVGL_DIR := $(OS01_ROOT)/$(LVGL_SOURCE)
LVGL_SRC_DIR := $(LVGL_DIR)/src

.PHONY: all clean install check-version

check-version:
	@test -e "$(OS01_ROOT)/$(LVGL_SOURCE)/.git" || { echo "ERROR: $(LVGL_SOURCE) not a git submodule (.git missing)"; exit 1; }
	@test -f "$(OS01_ROOT)/$(LVGL_SOURCE)/lvgl.h" || { echo "ERROR: $(LVGL_SOURCE) missing lvgl.h"; exit 1; }
	@head=$$(git -C "$(OS01_ROOT)/$(LVGL_SOURCE)" rev-parse --verify HEAD 2>/dev/null) || { echo "ERROR: failed to get git commit for $(LVGL_SOURCE)"; exit 1; }; \
	if [ "$$head" != "$(LVGL_REVISION)" ]; then \
	  echo "ERROR: $(LVGL_SOURCE) revision $$head does not match manifest $(LVGL_REVISION)"; exit 1; \
	fi

LIBGUI_ARCH_CFLAGS := $(if $(filter aarch64-none-elf,$(RUNTIME_TARGET_user)),-fPIE,-fPIE -mcmodel=small -mno-red-zone)
CFLAGS := --sysroot=$(STAGING_DIR)/kernel-headers \
          -ffreestanding -fno-builtin -Wall -Wextra -O2 \
          $(LIBGUI_ARCH_CFLAGS) -fstack-protector-strong \
          -I$(STAGING_DIR)/kernel-headers/usr/include \
          -isystem $(STAGING_DIR)/libc/usr/include \
          -I$(STAGING_DIR)/libgfx/usr/include \
          -I$(LIBGUI_DIR)/include \
          -I$(LIBGUI_DIR)/internal \
          -I$(OS01_ROOT)/user/common \
          -I$(LVGL_DIR) \
          -I$(OS01_ROOT)/thirdpart \
          -I$(OS01_ROOT)/config \
          -DLV_CONF_INCLUDE_SIMPLE

# Sorted: `find` returns entries in directory order, which differs between
# filesystems (ext4 hash order in CI vs the dev box's checkout order).  The
# link order fixes every function/relocation address in libgui.so, so an
# unsorted list makes the shipped artifact differ between two builds of the
# same tree — the bug that hid the kernel demand-fault gap behind a
# layout-dependent EFAULT (CI run 47674240473).
# LC_ALL=C pins the collation to byte order: a locale-aware sort orders the
# list differently on another build machine and reintroduces exactly the
# cross-machine drift this sort removes.
include $(LIBGUI_DIR)/lvgl_sources.mk
LVGL_C_SOURCES := $(call lvgl_find_c_sources,$(LVGL_SRC_DIR))
LVGL_OBJS := $(patsubst $(LVGL_SRC_DIR)/%.c,$(BUILD_DIR)/obj/lvgl/%.o,$(LVGL_C_SOURCES))

PLATFORM_C_SOURCES := $(LIBGUI_DIR)/src/platform.c $(LIBGUI_DIR)/src/tick.c \
                      $(LIBGUI_DIR)/src/input_ps2.c \
                      $(LIBGUI_DIR)/src/input.c $(LIBGUI_DIR)/src/input_lvgl.c \
                      $(LIBGUI_DIR)/src/input_focus.c \
                      $(LIBGUI_DIR)/src/widget.c \
                      $(LIBGUI_DIR)/src/layout.c \
                      $(LIBGUI_DIR)/src/appearance.c \
                      $(LIBGUI_DIR)/src/event.c \
                      $(LIBGUI_DIR)/src/focus.c \
                      $(LIBGUI_DIR)/src/cursor_icon.c
PLATFORM_OBJS := $(patsubst $(LIBGUI_DIR)/src/%.c,$(BUILD_DIR)/obj/platform/%.o,$(PLATFORM_C_SOURCES))

# GUI-3 设计系统：Material 令牌表（theme.c，纯 C 无 LVGL 依赖）与
# LVGL 主题落地（theme_apply.c）。两者是独立的编译单元，宿主契约测试
# 可以只链接令牌表，不必拖入 LVGL。
THEME_C_SOURCES := $(LIBGUI_DIR)/src/theme.c $(LIBGUI_DIR)/src/theme_apply.c
THEME_OBJS := $(patsubst $(LIBGUI_DIR)/src/%.c,$(BUILD_DIR)/obj/theme/%.o,$(THEME_C_SOURCES))

COMMON_C_SOURCES := $(OS01_ROOT)/user/common/gfx_client_policy.c
COMMON_OBJS := $(BUILD_DIR)/obj/common/gfx_client_policy.o

OBJS := $(LVGL_OBJS) $(PLATFORM_OBJS) $(THEME_OBJS) $(COMMON_OBJS)
PIC_OBJS := $(OBJS:.o=.pic.o)
PIC_CFLAGS := $(subst -fPIE,-fPIC,$(CFLAGS))
ARCHIVE := $(BUILD_DIR)/lib/libgui.a
SHARED  := $(BUILD_DIR)/lib/libgui.so
SONAME  := /lib/libgui.so
LIBGUI_SO_LD_EMUL := $(if $(filter aarch64-none-elf,$(RUNTIME_TARGET_user)),aarch64elf,elf_x86_64)
LIBGUI_SO_LDFLAGS := -m $(LIBGUI_SO_LD_EMUL) -shared -Bsymbolic --hash-style=sysv -z now -z norelro \
                     -z max-page-size=4096 --pack-dyn-relocs=none -z defs
TARGET_AR ?= $(LLVM_AR)

all: $(ARCHIVE) $(SHARED)

# The build audit recomputes the COMPILER's own dependency view to prove
# the incremental contract (the .d files may be stale or doctored).  It
# needs the exact compile command of the production sources and must not
# spawn make itself, so this target prints the command read-only.
.PHONY: print-compile
print-compile:
	@printf '%s\n' "$(EFFECTIVE_CC) $(CFLAGS)"

LIBGUI_COMPILE_KEY := $(BUILD_DIR)/.compile.key

.PHONY: LIBGUI_KEY_FORCE
LIBGUI_KEY_FORCE:

$(LIBGUI_COMPILE_KEY): LIBGUI_KEY_FORCE
	@mkdir -p $(dir $@)
	@printf '%s\n' 'compiler=$(EFFECTIVE_CC) toolchain=$(shell $(EFFECTIVE_CC) --version 2>/dev/null | head -1) cflags=$(strip $(CFLAGS))' > $@.new
	@cmp -s $@.new $@ || mv -f $@.new $@

$(OBJS): | check-version
$(OBJS): $(LIBGUI_COMPILE_KEY)
$(PIC_OBJS): | check-version
$(PIC_OBJS): $(LIBGUI_COMPILE_KEY)

$(BUILD_DIR)/obj/lvgl/%.o: $(LVGL_SRC_DIR)/%.c
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(CFLAGS) -MMD -MP -c $< -o $@

$(BUILD_DIR)/obj/lvgl/%.pic.o: $(LVGL_SRC_DIR)/%.c
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(PIC_CFLAGS) -MMD -MP -c $< -o $@

$(BUILD_DIR)/obj/platform/%.o: $(LIBGUI_DIR)/src/%.c
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(CFLAGS) -MMD -MP -c $< -o $@

$(BUILD_DIR)/obj/platform/%.pic.o: $(LIBGUI_DIR)/src/%.c
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(PIC_CFLAGS) -MMD -MP -c $< -o $@

$(BUILD_DIR)/obj/common/gfx_client_policy.o: $(OS01_ROOT)/user/common/gfx_client_policy.c
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(CFLAGS) -MMD -MP -c $< -o $@

$(BUILD_DIR)/obj/common/gfx_client_policy.pic.o: $(OS01_ROOT)/user/common/gfx_client_policy.c
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(PIC_CFLAGS) -MMD -MP -c $< -o $@

$(BUILD_DIR)/obj/theme/%.o: $(LIBGUI_DIR)/src/%.c
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(CFLAGS) -MMD -MP -c $< -o $@

$(BUILD_DIR)/obj/theme/%.pic.o: $(LIBGUI_DIR)/src/%.c
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(PIC_CFLAGS) -MMD -MP -c $< -o $@

# The archive member list is part of the build contract (the same
# mechanism as the LIBC_OBJLIST_STAMP pattern): `ar rcs` only ADDS and
# replaces members, it never removes one, so a source list that shrank
# would leave the removed member behind in the published libgui.a.  The
# stamp is a NORMAL prerequisite — an order-only prereq would not trigger
# the rebuild when only the stamp changes — and the recipe passes $(OBJS)
# EXPLICITLY, because with `$^` the stamp text itself would be archived.
LIBGUI_OBJLIST_STAMP := $(BUILD_DIR)/.libgui_objlist.stamp
$(LIBGUI_OBJLIST_STAMP): LIBGUI_KEY_FORCE
	@mkdir -p $(dir $@)
	@printf '%s\n' $(OBJS) > $@.new
	@cmp -s $@.new $@ || mv -f $@.new $@

$(ARCHIVE): $(OBJS) $(LIBGUI_OBJLIST_STAMP)
	@mkdir -p $(dir $@)
	@rm -f $@
	$(TARGET_AR) rcs $@ $(OBJS)

# Link key (the libc.so LIBC_SO_LINK_KEY pattern): deleting a source
# shortens the PIC object list and leaves every remaining .o timestamp
# untouched — without the key make would skip the link and keep a stale
# libgui.so that still contains the removed object.
LIBGUI_SO_LINK_KEY := $(BUILD_DIR)/.libgui_so_link.key
$(LIBGUI_SO_LINK_KEY): LIBGUI_KEY_FORCE
	@mkdir -p $(dir $@)
	@printf '%s\n' 'objects=$(strip $(PIC_OBJS))' > $@.new
	@cmp -s $@.new $@ || mv -f $@.new $@

$(SHARED): $(PIC_OBJS) $(STAGING_DIR)/libgfx/usr/lib/libgfx.so $(STAGING_DIR)/libc/usr/lib/libc.so $(LIBGUI_COMPILE_KEY) $(LIBGUI_SO_LINK_KEY) $(LOCAL_MAKEFILE)
	@mkdir -p $(dir $@)
	@rm -f $@
	$(TARGET_LD) $(LIBGUI_SO_LDFLAGS) -soname $(SONAME) -o $@ $(PIC_OBJS) $(STAGING_DIR)/libgfx/usr/lib/libgfx.so $(STAGING_DIR)/libc/usr/lib/libc.so

install: $(ARCHIVE) $(SHARED)
	@test -n "$(INSTALL_ROOT)" || { echo "ERROR: install requires INSTALL_ROOT (staging tree)"; exit 1; }
	@echo "$(INSTALL_ROOT)" | grep -q '/staging/gui$$' || { echo "ERROR: INSTALL_ROOT must point to staging/gui"; exit 1; }
	rm -rf $(INSTALL_ROOT)
	mkdir -p $(INSTALL_ROOT)/usr/include/gui $(INSTALL_ROOT)/usr/lib $(INSTALL_ROOT)/usr/share/licenses/libgui
	cp $(ARCHIVE) $(INSTALL_ROOT)/usr/lib/libgui.a
	cp $(SHARED) $(INSTALL_ROOT)/usr/lib/libgui.so
	cp $(LIBGUI_DIR)/include/gui/gui.h $(LIBGUI_DIR)/include/gui/gui_platform.h \
	   $(LIBGUI_DIR)/include/gui/gui_input.h $(LIBGUI_DIR)/include/gui/gui_theme.h \
	   $(LIBGUI_DIR)/include/gui/gui_widget.h $(LIBGUI_DIR)/include/gui/gui_event.h \
	   $(LIBGUI_DIR)/include/gui/gui_layout.h $(LIBGUI_DIR)/include/gui/gui_focus.h \
	   $(LIBGUI_DIR)/include/gui/gui_input_ps2.h \
	   $(INSTALL_ROOT)/usr/include/gui/
	cp $(LVGL_DIR)/LICENCE.txt $(INSTALL_ROOT)/usr/share/licenses/libgui/LVGL-LICENCE.txt
	@find $(INSTALL_ROOT) -type f ! -name manifest | sed 's|^$(INSTALL_ROOT)/||' | LC_ALL=C sort > $(INSTALL_ROOT)/manifest

clean:
	rm -rf $(BUILD_DIR)

ALL_DEPS := $(patsubst %.o,%.d,$(OBJS)) $(patsubst %.pic.o,%.pic.d,$(PIC_OBJS))
-include $(ALL_DEPS)
