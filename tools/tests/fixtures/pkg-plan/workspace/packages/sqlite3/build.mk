# SQLite3 recipe build description (invoked by build.py with a private tree).
# Required variables: SDK_ROOT (usr/include + usr/lib), SRC_DIR (upstream
# amalgamation), OUT_DIR, CC, TARGET, ARCH_FLAGS.
PKG_NAME := sqlite3
PKG_OUTPUTS := sqlite3-dev sqlite3
SQLITE3_SOURCE_FILE := $(SRC_DIR)/sqlite3.c
SQLITE3_CONFIG_DIR := $(dir $(abspath $(lastword $(MAKEFILE_LIST))))config
include $(SQLITE3_CONFIG_DIR)/sqlite3-flags.mk

SQLITE3_CFLAGS := \
	--target=$(TARGET) -ffreestanding -fno-builtin --sysroot=$(SDK_ROOT) \
	-std=gnu11 -O2 -fno-asynchronous-unwind-tables -fno-unwind-tables \
	-fstack-protector-strong -ffunction-sections -fdata-sections \
	-isystem $(SDK_ROOT)/usr/include -isystem $(SQLITE3_CONFIG_DIR)/include \
	-include $(SQLITE3_CONFIG_DIR)/include/sqlite3_os01_compat.h \
	$(ARCH_FLAGS) $(SQLITE3_FEATURE_DEFS) \
	-Wno-unused-parameter -Wno-sign-compare -Wno-deprecated-declarations \
	-Wno-unused-function -Wno-unused-variable -Wno-implicit-fallthrough \
	-Wno-cast-qual -Wno-missing-field-initializers

sqlite3-dev: $(OUT_DIR)/libsqlite3.a $(OUT_DIR)/sqlite3.h $(OUT_DIR)/sqlite3ext.h

$(OUT_DIR)/libsqlite3.a: $(OUT_DIR)/sqlite3.o
	$(AR) rcs $@ $^

$(OUT_DIR)/sqlite3.o: $(SQLITE3_SOURCE_FILE)
	$(CC) $(SQLITE3_CFLAGS) -c $< -o $@

$(OUT_DIR)/sqlite3.h: $(SRC_DIR)/sqlite3.h
	cp $< $@
$(OUT_DIR)/sqlite3ext.h: $(SRC_DIR)/sqlite3ext.h
	cp $< $@

sqlite3: sqlite3-dev $(OUT_DIR)/sqlite3.elf

$(OUT_DIR)/sqlite3.elf: $(OUT_DIR)/libsqlite3.a $(OUT_DIR)/shell.o $(OUT_DIR)/os01_shell_compat.o
	$(CC) --target=$(TARGET) -fuse-ld=lld -static-pie -Wl,-pie -Wl,-Bstatic -nostdlib \
	  -L$(OUT_DIR) -L$(SDK_ROOT)/usr/lib $(SDK_ROOT)/usr/lib/crt0.o \
	  -Wl,--no-dynamic-linker -Wl,-z,max-page-size=4096 -Wl,-z,text -Wl,-z,norelro \
	  -Wl,--pack-dyn-relocs=none -Wl,--gc-sections \
	  -Wl,-T,$(SDK_ROOT)/usr/lib/user-pie.ld \
	  $^ -lsqlite3 -lc -lm -o $@

$(OUT_DIR)/shell.o: $(SRC_DIR)/shell.c
	$(CC) $(SQLITE3_CFLAGS) -c $< -o $@
$(OUT_DIR)/os01_shell_compat.o: $(SQLITE3_CONFIG_DIR)/os01_shell_compat.c
	$(CC) $(SQLITE3_CFLAGS) -c $< -o $@
