# ── libui Makefile (staging component — spec: single-writer sysroot)
#
# Single-directory, multi-artifact UI framework component (modeled after libwm):
#   - libui_theme.a : zero-dependency MD3 Design Token SSOT (GUI-7A), consumed by
#                     wm_shell, terminal, and libui.so without pulling in the
#                     widget runtime.
#   - libui.a       : static archive of the declarative UI core (GUI-7B).
#   - libui.so      : shared declarative UI core (SONAME /lib/libui.so) with
#                     strict DT_NEEDED: /lib/libwm.so, /lib/libgfx.so, /lib/libc.so.
#
# Profile-only contract — the root Makefile is the only supported entry.
LOCAL_MAKEFILE := $(abspath $(lastword $(MAKEFILE_LIST)))

ifeq ($(strip $(OS01_PROFILE_FILE)),)
$(error invoke from the repository root: make PROFILE=x86_64-clang <target>)
endif
ifeq ($(wildcard $(OS01_PROFILE_FILE)),)
$(error OS01_PROFILE_FILE='$(OS01_PROFILE_FILE)' does not exist; invoke from the repository root)
endif
include $(OS01_PROFILE_FILE)

BUILD_DIR := $(LIBUI_BUILD_DIR)
LIBUI_DIR := $(abspath $(dir $(LOCAL_MAKEFILE)))

LIBUI_ARCH_CFLAGS := $(if $(filter aarch64-none-elf,$(RUNTIME_TARGET_user)),-fPIE -mgeneral-regs-only,-fPIE -mcmodel=small -mno-red-zone -mno-sse -mno-sse2 -mno-mmx)
CFLAGS := --sysroot=$(STAGING_DIR)/libc \
          -ffreestanding -fno-builtin -Wall -Wextra -O2 \
          $(LIBUI_ARCH_CFLAGS) \
          -I$(LIBUI_DIR)/include \
          -I$(LIBUI_DIR)/internal \
          -I$(STAGING_DIR)/libgfx/usr/include \
          -I$(STAGING_DIR)/libwm/usr/include \
          -I$(STAGING_DIR)/kernel-headers/usr/include \
          -isystem $(STAGING_DIR)/libc/usr/include

PIC_CFLAGS := $(subst -fPIE,-fPIC,$(CFLAGS))

THEME_SOURCES := $(LIBUI_DIR)/src/ui_theme.c
THEME_OBJS    := $(addprefix $(BUILD_DIR)/, $(notdir $(THEME_SOURCES:.c=.o)))
THEME_ARCHIVE := $(BUILD_DIR)/lib/libui_theme.a

CORE_SOURCES  := $(LIBUI_DIR)/src/ui_theme.c \
                 $(LIBUI_DIR)/src/ui_arena.c \
                 $(LIBUI_DIR)/src/ui_state.c \
                 $(LIBUI_DIR)/src/ui_layout.c \
                 $(LIBUI_DIR)/src/ui_render.c \
                 $(LIBUI_DIR)/src/ui_core.c \
                 $(LIBUI_DIR)/src/ui_wm_bridge.c \
                 $(LIBUI_DIR)/src/ui_widgets_basic.c \
                 $(LIBUI_DIR)/src/ui_widgets_nav.c \
                 $(LIBUI_DIR)/src/ui_widgets_input.c \
                 $(LIBUI_DIR)/src/ui_widgets_overlay.c
CORE_OBJS     := $(addprefix $(BUILD_DIR)/, $(notdir $(CORE_SOURCES:.c=.o)))
CORE_PIC_OBJS := $(addprefix $(BUILD_DIR)/, $(notdir $(CORE_SOURCES:.c=.pic.o)))
CORE_ARCHIVE  := $(BUILD_DIR)/lib/libui.a
CORE_SHARED   := $(BUILD_DIR)/lib/libui.so
SONAME        := /lib/libui.so

PUBLIC_HEADERS := theme.h layout.h state.h canvas.h wm_bridge.h ui.h widgets.h
INTERNAL_HEADERS := $(LIBUI_DIR)/internal/ui_internal.h

LIBUI_SO_LD_EMUL := $(if $(filter aarch64-none-elf,$(RUNTIME_TARGET_user)),aarch64elf,elf_x86_64)
LIBUI_SO_LDFLAGS := -m $(LIBUI_SO_LD_EMUL) -shared -Bsymbolic --hash-style=sysv \
                    -z now -z norelro -z max-page-size=4096 --pack-dyn-relocs=none \
                    -z defs -soname $(SONAME)

LIBUI_SO_DEPS := $(STAGING_DIR)/libwm/usr/lib/libwm.so \
                 $(STAGING_DIR)/libgfx/usr/lib/libgfx.so \
                 $(STAGING_DIR)/libc/usr/lib/libc.so

TARGET_AR ?= $(AR)

.PHONY: all clean install

all: $(THEME_ARCHIVE) $(CORE_ARCHIVE) $(CORE_SHARED)

LIBUI_THEME_OBJLIST_STAMP := $(BUILD_DIR)/.libui_theme_objlist.stamp
$(LIBUI_THEME_OBJLIST_STAMP): LIBUI_KEY_FORCE
	@mkdir -p $(dir $@)
	@printf '%s\n' $(THEME_OBJS) > $@.new
	@cmp -s $@.new $@ && rm -f $@.new || mv -f $@.new $@

LIBUI_OBJLIST_STAMP := $(BUILD_DIR)/.libui_objlist.stamp
$(LIBUI_OBJLIST_STAMP): LIBUI_KEY_FORCE
	@mkdir -p $(dir $@)
	@printf '%s\n' $(CORE_OBJS) > $@.new
	@cmp -s $@.new $@ && rm -f $@.new || mv -f $@.new $@

$(THEME_ARCHIVE): $(THEME_OBJS) $(LIBUI_THEME_OBJLIST_STAMP)
	@mkdir -p $(dir $@)
	@rm -f $@
	$(TARGET_AR) rcs $@ $(THEME_OBJS)

$(CORE_ARCHIVE): $(CORE_OBJS) $(LIBUI_OBJLIST_STAMP)
	@mkdir -p $(dir $@)
	@rm -f $@
	$(TARGET_AR) rcs $@ $(CORE_OBJS)

$(CORE_SHARED): $(CORE_PIC_OBJS) $(LIBUI_SO_DEPS)
	@mkdir -p $(dir $@)
	$(TARGET_LD) $(LIBUI_SO_LDFLAGS) -o $@ $(CORE_PIC_OBJS) $(LIBUI_SO_DEPS)

LIBUI_COMPILE_KEY := $(BUILD_DIR)/.compile.key

.PHONY: LIBUI_KEY_FORCE
LIBUI_KEY_FORCE:

$(LIBUI_COMPILE_KEY): LIBUI_KEY_FORCE
	@mkdir -p $(dir $@)
	@printf '%s\n' 'compiler=$(EFFECTIVE_CC) toolchain=$(shell $(EFFECTIVE_CC) --version 2>/dev/null | head -1) cflags=$(strip $(CFLAGS))' > $@.new
	@cmp -s $@.new $@ || mv -f $@.new $@

$(BUILD_DIR)/%.o: $(LIBUI_DIR)/src/%.c \
		$(addprefix $(LIBUI_DIR)/include/ui/,$(PUBLIC_HEADERS)) \
		$(INTERNAL_HEADERS) \
		$(LIBUI_COMPILE_KEY)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(CFLAGS) -MMD -MP -c $< -o $@

$(BUILD_DIR)/%.pic.o: $(LIBUI_DIR)/src/%.c \
		$(addprefix $(LIBUI_DIR)/include/ui/,$(PUBLIC_HEADERS)) \
		$(INTERNAL_HEADERS) \
		$(LIBUI_COMPILE_KEY)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(PIC_CFLAGS) -MMD -MP -c $< -o $@

install: $(THEME_ARCHIVE) $(CORE_ARCHIVE) $(CORE_SHARED)
	@test -n "$(INSTALL_ROOT)" || { echo "ERROR: install requires INSTALL_ROOT (staging tree)"; exit 1; }
	rm -rf $(INSTALL_ROOT)
	mkdir -p $(INSTALL_ROOT)/usr/include/ui $(INSTALL_ROOT)/usr/lib
	for h in $(PUBLIC_HEADERS); do \
		cp $(LIBUI_DIR)/include/ui/$$h $(INSTALL_ROOT)/usr/include/ui/$$h; \
	done
	cp $(THEME_ARCHIVE) $(INSTALL_ROOT)/usr/lib/libui_theme.a
	cp $(CORE_ARCHIVE) $(INSTALL_ROOT)/usr/lib/libui.a
	cp $(CORE_SHARED) $(INSTALL_ROOT)/usr/lib/libui.so
	@find $(INSTALL_ROOT) -type f ! -name manifest | sed 's|^$(INSTALL_ROOT)/||' | sort > $(INSTALL_ROOT)/manifest

clean:
	rm -rf $(BUILD_DIR)

ALL_DEPS := $(patsubst %.o,%.d,$(CORE_OBJS)) $(patsubst %.pic.o,%.pic.d,$(CORE_PIC_OBJS))
-include $(ALL_DEPS)
