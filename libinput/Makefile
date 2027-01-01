# ── libinput Makefile (staging component — spec: single-writer sysroot)
#
# Standalone lightweight physical input library (libc + kernel UAPI only):
#   - libinput.a : PS/2 Set 1 decoder SSOT, /dev/mouse pointer integrator,
#                  and raw /dev/keyboard + /dev/mouse non-blocking drain helpers.
#   - Zero libgfx, zero libwm, zero floating-point instructions.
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

BUILD_DIR    := $(LIBINPUT_BUILD_DIR)
LIBINPUT_DIR := $(abspath $(dir $(LOCAL_MAKEFILE)))

LIBINPUT_ARCH_CFLAGS := $(if $(filter aarch64-none-elf,$(RUNTIME_TARGET_user)),-fPIC -mgeneral-regs-only,-fPIC -mcmodel=small -mno-red-zone -mno-sse -mno-sse2 -mno-mmx)
CFLAGS := --sysroot=$(STAGING_DIR)/kernel-headers \
          -ffreestanding -fno-builtin -Wall -Wextra -O2 \
          $(LIBINPUT_ARCH_CFLAGS) \
          -I$(LIBINPUT_DIR)/include \
          -I$(STAGING_DIR)/kernel-headers/usr/include \
          -isystem $(STAGING_DIR)/libc/usr/include

INPUT_SOURCES := $(LIBINPUT_DIR)/src/ps2.c \
                 $(LIBINPUT_DIR)/src/repeat.c \
                 $(LIBINPUT_DIR)/src/mouse.c \
                 $(LIBINPUT_DIR)/src/device.c
INPUT_OBJS    := $(addprefix $(BUILD_DIR)/, $(notdir $(INPUT_SOURCES:.c=.o)))
INPUT_ARCHIVE := $(BUILD_DIR)/lib/libinput.a

PUBLIC_HEADERS := $(LIBINPUT_DIR)/include/input/input.h \
                  $(LIBINPUT_DIR)/include/input/ps2.h \
                  $(LIBINPUT_DIR)/include/input/repeat.h \
                  $(LIBINPUT_DIR)/include/input/mouse.h \
                  $(LIBINPUT_DIR)/include/input/device.h

TARGET_AR ?= $(AR)

.PHONY: all clean install

all: $(INPUT_ARCHIVE)

LIBINPUT_OBJLIST_STAMP := $(BUILD_DIR)/.libinput_objlist.stamp
$(LIBINPUT_OBJLIST_STAMP): LIBINPUT_KEY_FORCE
	@mkdir -p $(dir $@)
	@printf '%s\n' $(INPUT_OBJS) > $@.new
	@cmp -s $@.new $@ && rm -f $@.new || mv -f $@.new $@

$(INPUT_ARCHIVE): $(INPUT_OBJS) $(LIBINPUT_OBJLIST_STAMP)
	@mkdir -p $(dir $@)
	@rm -f $@
	$(TARGET_AR) rcs $@ $(INPUT_OBJS)

LIBINPUT_COMPILE_KEY := $(BUILD_DIR)/.compile.key

.PHONY: LIBINPUT_KEY_FORCE
LIBINPUT_KEY_FORCE:

$(LIBINPUT_COMPILE_KEY): LIBINPUT_KEY_FORCE
	@mkdir -p $(dir $@)
	@printf '%s\n' 'compiler=$(EFFECTIVE_CC) toolchain=$(shell $(EFFECTIVE_CC) --version 2>/dev/null | head -1) cflags=$(strip $(CFLAGS))' > $@.new
	@cmp -s $@.new $@ || mv -f $@.new $@

$(BUILD_DIR)/%.o: $(LIBINPUT_DIR)/src/%.c \
		$(PUBLIC_HEADERS) \
		$(LIBINPUT_DIR)/src/ps2_internal.h \
		$(LIBINPUT_COMPILE_KEY)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(CFLAGS) -MMD -MP -c $< -o $@

install: $(INPUT_ARCHIVE)
	@test -n "$(INSTALL_ROOT)" || { echo "ERROR: install requires INSTALL_ROOT (staging tree)"; exit 1; }
	rm -rf $(INSTALL_ROOT)
	mkdir -p $(INSTALL_ROOT)/usr/include/input $(INSTALL_ROOT)/usr/lib
	cp $(PUBLIC_HEADERS) $(INSTALL_ROOT)/usr/include/input/
	cp $(INPUT_ARCHIVE) $(INSTALL_ROOT)/usr/lib/libinput.a
	@find $(INSTALL_ROOT) -type f ! -name manifest | sed 's|^$(INSTALL_ROOT)/||' | sort > $(INSTALL_ROOT)/manifest

clean:
	rm -rf $(BUILD_DIR)

ALL_DEPS := $(patsubst %.o,%.d,$(INPUT_OBJS))
-include $(ALL_DEPS)
