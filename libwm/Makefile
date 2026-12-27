# ── libwm Makefile (staging component — spec: single-writer sysroot)
#
# Builds the standalone, zero-widget window-manager client library
# (libwm.a and libwm.so) with SONAME /lib/libwm.so, plus the server-only
# static archive (libwm_server.a) containing the generated request dispatcher
# so client binaries never link or export server dispatch symbols.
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

BUILD_DIR := $(LIBWM_BUILD_DIR)
LIBWM_DIR := $(abspath $(dir $(LOCAL_MAKEFILE)))

LIBWM_ARCH_CFLAGS := $(if $(filter aarch64-none-elf,$(RUNTIME_TARGET_user)),-fPIE $(filter -mgeneral-regs-only,$(RUNTIME_CFLAGS_user)),-fPIE -mcmodel=small -mno-red-zone)
CFLAGS := --sysroot=$(STAGING_DIR)/libc \
          -ffreestanding -fno-builtin -Wall -Wextra -O2 \
          $(LIBWM_ARCH_CFLAGS) \
          -I$(LIBWM_DIR)/include \
          -I$(LIBWM_DIR)/internal \
          -I$(STAGING_DIR)/lz4/usr/include \
          -isystem $(STAGING_DIR)/libc/usr/include

C_SOURCES := $(sort $(wildcard $(LIBWM_DIR)/src/*.c))
OBJS      := $(addprefix $(BUILD_DIR)/, $(notdir $(C_SOURCES:.c=.o)))
PIC_OBJS  := $(addprefix $(BUILD_DIR)/, $(notdir $(C_SOURCES:.c=.pic.o)))
PIC_CFLAGS := $(subst -fPIE,-fPIC,$(CFLAGS))
LZ4_EXTRA_CFLAGS := -fvisibility=hidden -Wno-unused-function
LZ4_UPSTREAM_SRC := $(STAGING_DIR)/lz4/usr/include/lz4/lz4.c

SERVER_OBJ     := $(BUILD_DIR)/wm_proto_server_gen.o
ARCHIVE        := $(BUILD_DIR)/lib/libwm.a
SERVER_ARCHIVE := $(BUILD_DIR)/lib/libwm_server.a
SHARED         := $(BUILD_DIR)/lib/libwm.so
SONAME         := /lib/libwm.so
LIBWM_SO_LD_EMUL := $(if $(filter aarch64-none-elf,$(RUNTIME_TARGET_user)),aarch64elf,elf_x86_64)
LIBWM_SO_LDFLAGS := -m $(LIBWM_SO_LD_EMUL) -shared --hash-style=sysv -z now -z norelro \
                    -z max-page-size=4096 --pack-dyn-relocs=none -z defs

TARGET_AR ?= $(AR)

.PHONY: all clean install

all: $(ARCHIVE) $(SERVER_ARCHIVE) $(SHARED)

LIBWM_OBJLIST_STAMP := $(BUILD_DIR)/.libwm_objlist.stamp
$(LIBWM_OBJLIST_STAMP): LIBWM_KEY_FORCE
	@mkdir -p $(dir $@)
	@printf '%s\n' $(OBJS) > $@.new
	@cmp -s $@.new $@ && rm -f $@.new || mv -f $@.new $@

LIBWM_SERVER_OBJLIST_STAMP := $(BUILD_DIR)/.libwm_server_objlist.stamp
$(LIBWM_SERVER_OBJLIST_STAMP): LIBWM_KEY_FORCE
	@mkdir -p $(dir $@)
	@printf '%s\n' $(SERVER_OBJ) > $@.new
	@cmp -s $@.new $@ && rm -f $@.new || mv -f $@.new $@

$(ARCHIVE): $(OBJS) $(LIBWM_OBJLIST_STAMP)
	@mkdir -p $(dir $@)
	@rm -f $@
	$(TARGET_AR) rcs $@ $(OBJS)

$(SERVER_ARCHIVE): $(SERVER_OBJ) $(LIBWM_SERVER_OBJLIST_STAMP)
	@mkdir -p $(dir $@)
	@rm -f $@
	$(TARGET_AR) rcs $@ $(SERVER_OBJ)

$(SHARED): $(PIC_OBJS) $(STAGING_DIR)/libc/usr/lib/libc.so $(LIBWM_COMPILE_KEY) $(LOCAL_MAKEFILE)
	@mkdir -p $(dir $@)
	@rm -f $@
	$(TARGET_LD) $(LIBWM_SO_LDFLAGS) -soname $(SONAME) -o $@ $(PIC_OBJS) $(STAGING_DIR)/libc/usr/lib/libc.so

LIBWM_COMPILE_KEY := $(BUILD_DIR)/.compile.key

.PHONY: LIBWM_KEY_FORCE
LIBWM_KEY_FORCE:

$(LIBWM_COMPILE_KEY): LIBWM_KEY_FORCE
	@mkdir -p $(dir $@)
	@printf '%s\n' 'compiler=$(EFFECTIVE_CC) toolchain=$(shell $(EFFECTIVE_CC) --version 2>/dev/null | head -1) cflags=$(strip $(CFLAGS))' > $@.new
	@cmp -s $@.new $@ || mv -f $@.new $@

$(BUILD_DIR)/wm_lz4.o: $(LIBWM_DIR)/src/wm_lz4.c \
		$(LIBWM_DIR)/include/wm/wm_proto.h \
		$(LIBWM_DIR)/include/wm/wm_proto_wire_gen.h \
		$(LIBWM_DIR)/include/wm/wm_proto_client_gen.h \
		$(LIBWM_DIR)/include/wm/wm.h \
		$(LIBWM_DIR)/include/wm/wm_scale.h \
		$(LIBWM_DIR)/internal/wm_internal.h \
		$(LZ4_UPSTREAM_SRC) \
		$(LIBWM_COMPILE_KEY)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(CFLAGS) $(LZ4_EXTRA_CFLAGS) -MMD -MP -c $< -o $@

$(BUILD_DIR)/wm_lz4.pic.o: $(LIBWM_DIR)/src/wm_lz4.c \
		$(LIBWM_DIR)/include/wm/wm_proto.h \
		$(LIBWM_DIR)/include/wm/wm_proto_wire_gen.h \
		$(LIBWM_DIR)/include/wm/wm_proto_client_gen.h \
		$(LIBWM_DIR)/include/wm/wm.h \
		$(LIBWM_DIR)/include/wm/wm_scale.h \
		$(LIBWM_DIR)/internal/wm_internal.h \
		$(LZ4_UPSTREAM_SRC) \
		$(LIBWM_COMPILE_KEY)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(PIC_CFLAGS) $(LZ4_EXTRA_CFLAGS) -MMD -MP -c $< -o $@

$(BUILD_DIR)/%.o: $(LIBWM_DIR)/src/%.c \
		$(LIBWM_DIR)/include/wm/wm_proto.h \
		$(LIBWM_DIR)/include/wm/wm_proto_wire_gen.h \
		$(LIBWM_DIR)/include/wm/wm_proto_client_gen.h \
		$(LIBWM_DIR)/include/wm/wm.h \
		$(LIBWM_DIR)/include/wm/wm_scale.h \
		$(LIBWM_DIR)/internal/wm_internal.h \
		$(LIBWM_COMPILE_KEY)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(CFLAGS) -MMD -MP -c $< -o $@

$(BUILD_DIR)/%.pic.o: $(LIBWM_DIR)/src/%.c \
		$(LIBWM_DIR)/include/wm/wm_proto.h \
		$(LIBWM_DIR)/include/wm/wm_proto_wire_gen.h \
		$(LIBWM_DIR)/include/wm/wm_proto_client_gen.h \
		$(LIBWM_DIR)/include/wm/wm.h \
		$(LIBWM_DIR)/include/wm/wm_scale.h \
		$(LIBWM_DIR)/internal/wm_internal.h \
		$(LIBWM_COMPILE_KEY)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(PIC_CFLAGS) -MMD -MP -c $< -o $@

$(SERVER_OBJ): $(LIBWM_DIR)/server/wm_proto_server_gen.c \
		$(LIBWM_DIR)/include/wm/wm_proto.h \
		$(LIBWM_DIR)/include/wm/wm_proto_wire_gen.h \
		$(LIBWM_DIR)/include/wm/wm_proto_server_gen.h \
		$(LIBWM_COMPILE_KEY)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(CFLAGS) -MMD -MP -c $< -o $@

install: $(ARCHIVE) $(SERVER_ARCHIVE) $(SHARED)
	@test -n "$(INSTALL_ROOT)" || { echo "ERROR: install requires INSTALL_ROOT (staging tree)"; exit 1; }
	rm -rf $(INSTALL_ROOT)
	mkdir -p $(INSTALL_ROOT)/usr/include/wm $(INSTALL_ROOT)/usr/lib
	cp $(LIBWM_DIR)/include/wm/wm_proto.h $(INSTALL_ROOT)/usr/include/wm/wm_proto.h
	cp $(LIBWM_DIR)/include/wm/wm_proto_wire_gen.h $(INSTALL_ROOT)/usr/include/wm/wm_proto_wire_gen.h
	cp $(LIBWM_DIR)/include/wm/wm_proto_client_gen.h $(INSTALL_ROOT)/usr/include/wm/wm_proto_client_gen.h
	cp $(LIBWM_DIR)/include/wm/wm_proto_server_gen.h $(INSTALL_ROOT)/usr/include/wm/wm_proto_server_gen.h
	cp $(LIBWM_DIR)/include/wm/wm.h $(INSTALL_ROOT)/usr/include/wm/wm.h
	cp $(LIBWM_DIR)/include/wm/wm_scale.h $(INSTALL_ROOT)/usr/include/wm/wm_scale.h
	cp $(ARCHIVE) $(INSTALL_ROOT)/usr/lib/libwm.a
	cp $(SERVER_ARCHIVE) $(INSTALL_ROOT)/usr/lib/libwm_server.a
	cp $(SHARED) $(INSTALL_ROOT)/usr/lib/libwm.so
	@find $(INSTALL_ROOT) -type f ! -name manifest | sed 's|^$(INSTALL_ROOT)/||' | sort > $(INSTALL_ROOT)/manifest

clean:
	rm -rf $(BUILD_DIR)

ALL_DEPS := $(patsubst %.o,%.d,$(OBJS)) $(patsubst %.pic.o,%.pic.d,$(PIC_OBJS)) $(patsubst %.o,%.d,$(SERVER_OBJ))
-include $(ALL_DEPS)
