# ── libui Makefile (staging component — spec: single-writer sysroot)
#
# Single-directory, multi-artifact UI framework component (modeled after libwm):
#   - libui_theme.a : zero-dependency MD3 Design Token SSOT (GUI-7A), consumed by
#                     wm_shell, terminal, and future libui.so without pulling in
#                     the widget runtime.
#   - libui.so      : declarative MD3 UI runtime (scheduled for GUI-7B).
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

LIBUI_ARCH_CFLAGS := $(if $(filter aarch64-none-elf,$(RUNTIME_TARGET_user)),-fPIE $(filter -mgeneral-regs-only,$(RUNTIME_CFLAGS_user)),-fPIE -mcmodel=small -mno-red-zone)
CFLAGS := --sysroot=$(STAGING_DIR)/libc \
          -ffreestanding -fno-builtin -Wall -Wextra -O2 \
          $(LIBUI_ARCH_CFLAGS) \
          -I$(LIBUI_DIR)/include \
          -isystem $(STAGING_DIR)/libc/usr/include

THEME_SOURCES := $(LIBUI_DIR)/src/ui_theme.c
THEME_OBJS    := $(addprefix $(BUILD_DIR)/, $(notdir $(THEME_SOURCES:.c=.o)))
THEME_ARCHIVE := $(BUILD_DIR)/lib/libui_theme.a

TARGET_AR ?= $(AR)

.PHONY: all clean install

all: $(THEME_ARCHIVE)

LIBUI_THEME_OBJLIST_STAMP := $(BUILD_DIR)/.libui_theme_objlist.stamp
$(LIBUI_THEME_OBJLIST_STAMP): LIBUI_KEY_FORCE
	@mkdir -p $(dir $@)
	@printf '%s\n' $(THEME_OBJS) > $@.new
	@cmp -s $@.new $@ && rm -f $@.new || mv -f $@.new $@

$(THEME_ARCHIVE): $(THEME_OBJS) $(LIBUI_THEME_OBJLIST_STAMP)
	@mkdir -p $(dir $@)
	@rm -f $@
	$(TARGET_AR) rcs $@ $(THEME_OBJS)

LIBUI_COMPILE_KEY := $(BUILD_DIR)/.compile.key

.PHONY: LIBUI_KEY_FORCE
LIBUI_KEY_FORCE:

$(LIBUI_COMPILE_KEY): LIBUI_KEY_FORCE
	@mkdir -p $(dir $@)
	@printf '%s\n' 'compiler=$(EFFECTIVE_CC) toolchain=$(shell $(EFFECTIVE_CC) --version 2>/dev/null | head -1) cflags=$(strip $(CFLAGS))' > $@.new
	@cmp -s $@.new $@ || mv -f $@.new $@

$(BUILD_DIR)/%.o: $(LIBUI_DIR)/src/%.c \
		$(LIBUI_DIR)/include/ui/theme.h \
		$(LIBUI_COMPILE_KEY)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(CFLAGS) -MMD -MP -c $< -o $@

install: $(THEME_ARCHIVE)
	@test -n "$(INSTALL_ROOT)" || { echo "ERROR: install requires INSTALL_ROOT (staging tree)"; exit 1; }
	rm -rf $(INSTALL_ROOT)
	mkdir -p $(INSTALL_ROOT)/usr/include/ui $(INSTALL_ROOT)/usr/lib
	cp $(LIBUI_DIR)/include/ui/theme.h $(INSTALL_ROOT)/usr/include/ui/theme.h
	cp $(THEME_ARCHIVE) $(INSTALL_ROOT)/usr/lib/libui_theme.a
	@find $(INSTALL_ROOT) -type f ! -name manifest | sed 's|^$(INSTALL_ROOT)/||' | sort > $(INSTALL_ROOT)/manifest

clean:
	rm -rf $(BUILD_DIR)

ALL_DEPS := $(patsubst %.o,%.d,$(THEME_OBJS))
-include $(ALL_DEPS)
