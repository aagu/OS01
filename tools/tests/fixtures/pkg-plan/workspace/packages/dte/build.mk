# dte recipe build description (invoked by build.py with a private tree).
# Required variables: SDK_ROOT, SRC_DIR (patched upstream work tree), OUT_DIR,
# CC, TARGET, ARCH_FLAGS.
PKG_NAME := dte
PKG_OUTPUTS := dte
DTE_CONFIG_DIR := $(dir $(abspath $(lastword $(MAKEFILE_LIST))))config
include $(DTE_CONFIG_DIR)/dte-sources.mk

DTE_CFLAGS := \
	--target=$(TARGET) -std=gnu11 -ffreestanding -fno-builtin \
	--sysroot=$(SDK_ROOT) -I$(DTE_CONFIG_DIR) -I$(SRC_DIR) \
	-isystem $(SDK_ROOT)/usr/include -D__OS01__ -D_GNU_SOURCE \
	-D_FILE_OFFSET_BITS=64 -DDEBUG=0 -DICONV_DISABLE=1 \
	-O2 -fno-asynchronous-unwind-tables -fno-unwind-tables \
	-fstack-protector-strong -ffunction-sections -fdata-sections $(ARCH_FLAGS) \
	-Wno-unused-parameter -Wno-sign-compare -Wno-pointer-sign \
	-Wno-deprecated-declarations -Wno-unused-function -Wno-incompatible-pointer-types

DTE_OBJS := $(patsubst %.c,$(OUT_DIR)/obj/%.o,$(DTE_SRCS)) \
	$(OUT_DIR)/obj/os01/dte_regex.o $(OUT_DIR)/obj/os01/dte_os01_compat.o

dte: $(OUT_DIR)/dte.elf

$(OUT_DIR)/obj/%.o: $(SRC_DIR)/%.c
	mkdir -p $(dir $@)
	$(CC) $(DTE_CFLAGS) -c $< -o $@
$(OUT_DIR)/obj/os01/dte_regex.o: $(DTE_CONFIG_DIR)/dte_regex.c
	mkdir -p $(dir $@)
	$(CC) $(DTE_CFLAGS) -c $< -o $@
$(OUT_DIR)/obj/os01/dte_os01_compat.o: $(DTE_CONFIG_DIR)/dte_os01_compat.c
	mkdir -p $(dir $@)
	$(CC) $(DTE_CFLAGS) -c $< -o $@

$(OUT_DIR)/dte.elf: $(DTE_OBJS)
	$(CC) --target=$(TARGET) -fuse-ld=lld -static-pie -Wl,-pie -Wl,-Bstatic -nostdlib \
	  -L$(SDK_ROOT)/usr/lib $(SDK_ROOT)/usr/lib/crt0.o \
	  -Wl,--no-dynamic-linker -Wl,-z,max-page-size=4096 -Wl,-z,text -Wl,-z,norelro \
	  -Wl,--pack-dyn-relocs=none -Wl,--gc-sections \
	  -Wl,-T,$(SDK_ROOT)/usr/lib/user-pie.ld $(DTE_OBJS) -lc -o $@
