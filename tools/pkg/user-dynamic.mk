# Include from an OS01 target recipe with SDK_ROOT set. Use these flags
# on the final Clang driver link only, followed by objects and -lc [-lm].
# The aarch64-none-elf driver starts the linker in -Bstatic mode.
OS01_DYNAMIC_LDFLAGS := -nostdlib -Wl,-Bdynamic,-pie,--dynamic-linker,/lib/ld.so \
	-Wl,--hash-style=sysv,-z,now,-z,norelro,-z,text,-z,max-page-size=4096 \
	-Wl,--pack-dyn-relocs=none,--gc-sections,--as-needed \
	-L$(SDK_ROOT)/usr/lib $(SDK_ROOT)/usr/lib/crt0.o
