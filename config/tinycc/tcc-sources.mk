# config/tinycc/tcc-sources.mk — TinyCC source lists for OS01 (x86_64 + aarch64).

TINYCC_CORE_SRCS := \
	tcc.c \
	libtcc.c \
	tccpp.c \
	tccgen.c \
	tccdbg.c \
	tccelf.c \
	tccasm.c \
	tccrun.c

TINYCC_X86_64_SRCS := \
	x86_64-gen.c \
	x86_64-link.c \
	i386-asm.c

TINYCC_AARCH64_SRCS := \
	arm64-gen.c \
	arm64-link.c \
	arm64-asm.c \
	lib/lib-arm64.c

TINYCC_LIBTCC1_COMMON_C := \
	stdatomic.c \
	builtin.c \
	dsohandle.c

TINYCC_LIBTCC1_COMMON_S := \
	atomic.S \
	alloca.S \
	alloca-bt.S

TINYCC_LIBTCC1_X86_64_C := \
	libtcc1.c \
	va_list.c

TINYCC_LIBTCC1_AARCH64_C := \
	lib-arm64.c \
