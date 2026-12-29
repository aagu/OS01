# ── libgui Makefile (staging component — spec: single-writer sysroot)
#
# This Makefile is the build driver for the userland native GUI library
# (libgui.a / libgui.so). Its install target stages the libraries, the public
# headers (gui.h, gui_platform.h, gui_input.h, gui_theme.h, gui_widget.h,
# gui_event.h, gui_layout.h, gui_focus.h, gui_input_ps2.h, gui_resource.h)
# and license into $(STAGING_DIR)/gui, NEVER into the final sysroot.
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

.PHONY: all clean install

LIBGUI_ARCH_CFLAGS := $(if $(filter aarch64-none-elf,$(RUNTIME_TARGET_user)),-fPIE,-fPIE -mcmodel=small -mno-red-zone)
CFLAGS := --sysroot=$(STAGING_DIR)/kernel-headers \
          -ffreestanding -fno-builtin -Wall -Wextra -O2 \
          $(LIBGUI_ARCH_CFLAGS) -fstack-protector-strong \
          -I$(STAGING_DIR)/kernel-headers/usr/include \
          -isystem $(STAGING_DIR)/libc/usr/include \
          -I$(STAGING_DIR)/libgfx/usr/include \
          -I$(STAGING_DIR)/libinput/usr/include \
          -I$(STAGING_DIR)/libwm/usr/include \
          -I$(LIBGUI_DIR)/include \
          -I$(LIBGUI_DIR)/internal \
          -I$(OS01_ROOT)/user/common

PLATFORM_C_SOURCES := $(LIBGUI_DIR)/src/platform.c \
                      $(LIBGUI_DIR)/src/tick.c \
                      $(LIBGUI_DIR)/src/timing.c \
                      $(LIBGUI_DIR)/src/resource.c \
                      $(LIBGUI_DIR)/src/native_pool.c \
                      $(LIBGUI_DIR)/src/render_prim.c \
                      $(LIBGUI_DIR)/src/render.c \
                      $(LIBGUI_DIR)/src/font.c \
                      $(LIBGUI_DIR)/src/icon_builtin.c \
                      $(LIBGUI_DIR)/src/input_ps2.c \
                      $(LIBGUI_DIR)/src/input.c \
                      $(LIBGUI_DIR)/src/input_dispatch.c \
                      $(LIBGUI_DIR)/src/input_focus.c \
                      $(LIBGUI_DIR)/src/widget.c \
                      $(LIBGUI_DIR)/src/layout.c \
                      $(LIBGUI_DIR)/src/appearance.c \
                      $(LIBGUI_DIR)/src/event.c \
                      $(LIBGUI_DIR)/src/focus.c \
                      $(LIBGUI_DIR)/src/cursor_icon.c \
                      $(LIBGUI_DIR)/src/gui_m3_buttons.c \
                      $(LIBGUI_DIR)/src/gui_m3_nav.c \
                      $(LIBGUI_DIR)/src/gui_m3_inputs.c \
                      $(LIBGUI_DIR)/src/gui_m3_overlays.c
PLATFORM_OBJS := $(patsubst $(LIBGUI_DIR)/src/%.c,$(BUILD_DIR)/obj/platform/%.o,$(PLATFORM_C_SOURCES))

THEME_C_SOURCES := $(LIBGUI_DIR)/src/theme.c $(LIBGUI_DIR)/src/theme_apply.c
THEME_OBJS := $(patsubst $(LIBGUI_DIR)/src/%.c,$(BUILD_DIR)/obj/theme/%.o,$(THEME_C_SOURCES))

COMMON_C_SOURCES := $(OS01_ROOT)/user/common/gfx_client_policy.c
COMMON_OBJS := $(BUILD_DIR)/obj/common/gfx_client_policy.o

OBJS := $(PLATFORM_OBJS) $(THEME_OBJS) $(COMMON_OBJS)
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

$(OBJS): $(LIBGUI_COMPILE_KEY)
$(PIC_OBJS): $(LIBGUI_COMPILE_KEY)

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

LIBGUI_OBJLIST_STAMP := $(BUILD_DIR)/.libgui_objlist.stamp
$(LIBGUI_OBJLIST_STAMP): LIBGUI_KEY_FORCE
	@mkdir -p $(dir $@)
	@printf '%s\n' $(OBJS) > $@.new
	@cmp -s $@.new $@ || mv -f $@.new $@

$(ARCHIVE): $(OBJS) $(LIBGUI_OBJLIST_STAMP)
	@mkdir -p $(dir $@)
	@rm -f $@
	$(TARGET_AR) rcs $@ $(OBJS)

LIBGUI_SO_LINK_KEY := $(BUILD_DIR)/.libgui_so_link.key
$(LIBGUI_SO_LINK_KEY): LIBGUI_KEY_FORCE
	@mkdir -p $(dir $@)
	@printf '%s\n' 'objects=$(strip $(PIC_OBJS))' > $@.new
	@cmp -s $@.new $@ || mv -f $@.new $@

$(SHARED): $(PIC_OBJS) $(STAGING_DIR)/libinput/usr/lib/libinput.a $(STAGING_DIR)/libwm/usr/lib/libwm.so $(STAGING_DIR)/libgfx/usr/lib/libgfx.so $(STAGING_DIR)/libc/usr/lib/libc.so $(LIBGUI_COMPILE_KEY) $(LIBGUI_SO_LINK_KEY) $(LOCAL_MAKEFILE)
	@mkdir -p $(dir $@)
	@rm -f $@
	$(TARGET_LD) $(LIBGUI_SO_LDFLAGS) -soname $(SONAME) -o $@ $(PIC_OBJS) $(STAGING_DIR)/libinput/usr/lib/libinput.a $(STAGING_DIR)/libwm/usr/lib/libwm.so $(STAGING_DIR)/libgfx/usr/lib/libgfx.so $(STAGING_DIR)/libc/usr/lib/libc.so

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
	   $(LIBGUI_DIR)/include/gui/gui_input_ps2.h $(LIBGUI_DIR)/include/gui/gui_resource.h \
	   $(LIBGUI_DIR)/include/gui/gui_timing.h \
	   $(LIBGUI_DIR)/include/gui/gui_m3_widgets.h \
	   $(INSTALL_ROOT)/usr/include/gui/
	cp $(OS01_ROOT)/LICENSE $(INSTALL_ROOT)/usr/share/licenses/libgui/LICENSE
	@find $(INSTALL_ROOT) -type f ! -name manifest | sed 's|^$(INSTALL_ROOT)/||' | LC_ALL=C sort > $(INSTALL_ROOT)/manifest

clean:
	rm -rf $(BUILD_DIR)

ALL_DEPS := $(patsubst %.o,%.d,$(OBJS)) $(patsubst %.pic.o,%.pic.d,$(PIC_OBJS))
-include $(ALL_DEPS)
