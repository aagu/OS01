APP_SOURCES := terminal.c terminal_fonts.c terminal_render.c terminal_display.c terminal_key.c terminal_wm_theme.c terminal_wm_render.c terminal_wm.c
APP_LDLIBS := -lgfx -lwm -lui_theme -lm

# Optional 2 KiB emergency 8x16 PSF2 fallback when /usr/share/fonts/mono.ttf is absent.
# Set CONFIG_TERM_EMBED_FALLBACK=0 for zero embedded font bytes in terminal.elf.
CONFIG_TERM_EMBED_FALLBACK ?= 1
APP_CFLAGS += -DCONFIG_TERM_EMBED_FALLBACK=$(CONFIG_TERM_EMBED_FALLBACK)

# Shared user-space debug log (user/common/user_log.{c,h}): the log_debug()
# facade the [term-present] / [term-probe] records are emitted through.
# With the default USER_DEBUG=0 the module compiles to nothing.
APP_SHARED_SOURCES := common/user_log.c

# Custom resources and private libterm.a are defined only in the user component,
# not during root program discovery.
ifeq ($(USER_BUILD_CONTEXT),1)

# ── Private build-time static library: libterm.a ──────────────
# Pure VT state machine + damage tracker + PTY lifecycle (libc-only, 0 FP/SIMD).
# Kept private inside user/terminal/; never installed to sysroot.
LIBTERM_SOURCES := terminal/terminal_core.c terminal/terminal_damage.c terminal/terminal_pty.c
LIBTERM_OBJS    := $(addprefix $(OBJ_DIR)/terminal/libterm/,$(notdir $(LIBTERM_SOURCES:.c=.o)))
LIBTERM_ARCHIVE := $(OBJ_DIR)/terminal/libterm.a
LIBTERM_STAMP   := $(OBJ_DIR)/terminal/libterm.objlist.stamp

ifeq ($(USER_ARCH),aarch64)
LIBTERM_ARCH_CFLAGS := -mgeneral-regs-only
else
LIBTERM_ARCH_CFLAGS := -mcmodel=small -mno-red-zone -mno-sse -mno-sse2 -mno-mmx -mno-x87
endif

LIBTERM_CFLAGS := --sysroot=$(SYSROOT_DIR) \
                  -ffreestanding -fstack-protector-strong -fno-asynchronous-unwind-tables \
                  -fPIC $(LIBTERM_ARCH_CFLAGS) \
                  -I$(TARGET_INCDIR) -Iterminal \
                  -Wall -Wextra -O2

$(OBJ_DIR)/terminal/libterm/%.o: terminal/%.c terminal/app.mk $(USER_COMPILE_KEY)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(LIBTERM_CFLAGS) -MD -MP -c $< -o $@

-include $(LIBTERM_OBJS:.o=.d)

$(LIBTERM_STAMP): $(LIBTERM_OBJS)
	@mkdir -p $(dir $@)
	@printf '%s\n' $(sort $(notdir $(LIBTERM_OBJS))) > $@.new
	@cmp -s $@.new $@ || mv -f $@.new $@

$(LIBTERM_ARCHIVE): $(LIBTERM_OBJS) $(LIBTERM_STAMP)
	@mkdir -p $(dir $@)
	rm -f $@
	$(TARGET_AR) rcs $@ $(LIBTERM_OBJS)

APP_LDLIBS := $(LIBTERM_ARCHIVE) $(APP_LDLIBS)

ifeq ($(CONFIG_TERM_EMBED_FALLBACK),1)
ifeq ($(USER_ARCH),aarch64)
TERM_FONT_OBJCOPY_FLAGS := -B aarch64 -I binary -O elf64-littleaarch64
else
TERM_FONT_OBJCOPY_FLAGS := -B i386 -I binary -O elf64-x86-64
endif
APP_EXTRA_OBJS := $(OBJ_DIR)/terminal/terminal_font.o

$(OBJ_DIR)/terminal/terminal_font.o: terminal/terminal_font.psf terminal/app.mk
	@mkdir -p $(dir $@)
	cd terminal && $(OBJ_CPY) $(TERM_FONT_OBJCOPY_FLAGS) terminal_font.psf $(abspath $@)
endif
endif
