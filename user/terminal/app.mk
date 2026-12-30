# user/terminal/app.mk — produces three isolated artifacts from one directory:
#   1. libterm.a     (private build-time static library: VT core + damage + PTY, libc-only)
#   2. terminal.elf  (/bin/terminal: pure GUI windowed terminal, links libwm + libui_theme)
#   3. console.elf   (/bin/console:  TUI fullscreen console, ZERO libwm / libui_theme deps)

# Optional 2 KiB emergency 8x16 PSF2 fallback when /usr/share/fonts/mono.ttf is absent.
# Set CONFIG_TERM_EMBED_FALLBACK=0 for zero embedded font bytes in console.elf / terminal.elf.
CONFIG_TERM_EMBED_FALLBACK ?= 1

# ── Primary program: terminal.elf (pure GUI windowed terminal) ──
APP_SOURCES := terminal_main.c terminal_fonts.c terminal_key.c \
               terminal_wm_theme.c terminal_wm_render.c terminal_wm.c
APP_LDLIBS := -lgfx -lwm -lui_theme -lm
APP_CFLAGS += -DCONFIG_TERM_EMBED_FALLBACK=$(CONFIG_TERM_EMBED_FALLBACK)
APP_SHARED_SOURCES := common/user_log.c

# ── Secondary program: console.elf (TUI fullscreen console, zero WM deps) ──
APP_EXTRA_PROGRAMS := console
APP_console_SOURCES := console.c terminal_fonts.c terminal_render.c terminal_display.c
APP_console_LDLIBS := -lgfx -lm
APP_console_CFLAGS := -DCONFIG_TERM_EMBED_FALLBACK=$(CONFIG_TERM_EMBED_FALLBACK)
APP_console_SHARED_SOURCES := common/user_log.c
APP_console_LDFLAGS :=
APP_console_EXTRA_OBJS :=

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
APP_console_LDLIBS := $(LIBTERM_ARCHIVE) $(APP_console_LDLIBS)

ifeq ($(CONFIG_TERM_EMBED_FALLBACK),1)
ifeq ($(USER_ARCH),aarch64)
TERM_FONT_OBJCOPY_FLAGS := -B aarch64 -I binary -O elf64-littleaarch64
else
TERM_FONT_OBJCOPY_FLAGS := -B i386 -I binary -O elf64-x86-64
endif
APP_EXTRA_OBJS := $(OBJ_DIR)/terminal/terminal_font.o
APP_console_EXTRA_OBJS := $(OBJ_DIR)/terminal/terminal_font.o

$(OBJ_DIR)/terminal/terminal_font.o: terminal/terminal_font.psf terminal/app.mk
	@mkdir -p $(dir $@)
	cd terminal && $(OBJ_CPY) $(TERM_FONT_OBJCOPY_FLAGS) terminal_font.psf $(abspath $@)
endif
endif
