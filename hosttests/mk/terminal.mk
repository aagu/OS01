# Terminal subsystem host tests


# Terminal core test — compiles REAL user/terminal/terminal_core.c (pure logic)
$(TEST_BLD)/terminal_core.o: $(TESTS_DIR)/user/terminal/terminal_core.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(FRAMEWORK_INC) $(LIBC_INC) -I$(TESTS_DIR)/user/terminal -c $< -o $@




# Terminal damage helper — shared by fullscreen and WM renderers
$(TEST_BLD)/terminal_damage.o: $(TESTS_DIR)/user/terminal/terminal_damage.c \
		$(TESTS_DIR)/user/terminal/terminal_damage.h \
		$(TESTS_DIR)/user/terminal/terminal_types.h \
		$(TESTS_DIR)/user/terminal/terminal_core.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(FRAMEWORK_INC) $(LIBC_INC) -I$(TESTS_DIR)/user/terminal -c $< -o $@

# Terminal render test — compiles REAL user/terminal/terminal_render.c + terminal_damage.c + terminal_core.c + libgfx
$(TEST_BLD)/terminal_render.o: $(TESTS_DIR)/user/terminal/terminal_render.c \
		$(TESTS_DIR)/user/terminal/terminal_render.h \
		$(TESTS_DIR)/user/terminal/terminal_damage.h \
		$(TESTS_DIR)/user/terminal/terminal_types.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(FRAMEWORK_INC) $(LIBC_INC) -I$(TESTS_DIR)/user/terminal -I$(TESTS_DIR)/libgfx $(KERNEL_INC) -c $< -o $@



# Terminal display transaction test — REAL user/terminal/terminal_display.c with an
# injected libgfx/FBIOGET_STATE backend; malloc is wrapped for ENOMEM injection.
# -DFB_RESOLUTION_TEST compiles the Task-9 fbtest ENOMEM hook so
# test_terminal_fbtest_enomem_once can drive it; the tests always install a
# stub op, so the real /dev/fbtest path is never taken on the host.
# -DUSER_DEBUG=1 compiles the [term-present] emit path in (the production
# default is USER_DEBUG=0, where the emit path does not exist at all).
$(TEST_BLD)/terminal_display.o: $(TESTS_DIR)/user/terminal/terminal_display.c \
		$(TESTS_DIR)/user/terminal/terminal_display.h \
		$(TESTS_DIR)/user/common/user_log.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(GFX_CLIENT_HOST_CFLAGS) -DFB_RESOLUTION_TEST -DUSER_DEBUG=1 \
		-I$(TEST_INC) -I$(TESTS_DIR)/user/terminal -I$(TESTS_DIR)/user/common -I$(TESTS_DIR)/libgfx -c $< -o $@





# Windowed terminal unit test — compiles REAL terminal_key.c + terminal_wm_render.c + terminal_core.c (zero <gfx.h> deps)
$(TEST_BLD)/terminal_key.o: $(TESTS_DIR)/user/terminal/terminal_key.c \
		$(TESTS_DIR)/user/terminal/terminal_key.h \
		$(TESTS_DIR)/libinput/include/input/ps2.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(FRAMEWORK_INC) $(LIBC_INC) -I$(TESTS_DIR)/user/terminal -I$(TESTS_DIR)/libwm/include -I$(TESTS_DIR)/libinput/include -c $< -o $@

$(TEST_BLD)/terminal_fonts.o: $(TESTS_DIR)/user/terminal/terminal_fonts.c $(TESTS_DIR)/user/terminal/terminal_fonts.h $(TESTS_DIR)/user/terminal/terminal_types.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) -DCONFIG_TERM_EMBED_FALLBACK=0 $(FRAMEWORK_INC) $(LIBC_INC) -I$(TESTS_DIR)/user/terminal -I$(TESTS_DIR)/libgfx -I$(TESTS_DIR)/libwm/include -c $< -o $@

$(TEST_BLD)/terminal_wm_render.o: $(TESTS_DIR)/user/terminal/terminal_wm_render.c $(TESTS_DIR)/user/terminal/terminal_wm_render.h $(TESTS_DIR)/user/terminal/terminal_fonts.h $(TESTS_DIR)/user/terminal/terminal_wm_theme.h $(TESTS_DIR)/user/terminal/terminal_damage.h $(TESTS_DIR)/user/terminal/terminal_types.h $(TESTS_DIR)/libui/include/ui/theme.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(FRAMEWORK_INC) $(LIBC_INC) -I$(TESTS_DIR)/user/terminal -I$(TESTS_DIR)/libwm/include -I$(TESTS_DIR)/libui/include -I$(TESTS_DIR)/libgfx -c $< -o $@

$(TEST_BLD)/terminal_wm_theme.o: $(TESTS_DIR)/user/terminal/terminal_wm_theme.c \
		$(TESTS_DIR)/user/terminal/terminal_wm_theme.h \
		$(TESTS_DIR)/libui/include/ui/theme.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(FRAMEWORK_INC) $(LIBC_INC) -I$(TESTS_DIR)/user/terminal -I$(TESTS_DIR)/libui/include -c $< -o $@


# test_terminal_suite — generated via link: metadata (see mk/generated/test-link-rules.mk)
LINK_CFLAGS_terminal-suite = $(GFX_CLIENT_HOST_CFLAGS) -I$(TEST_INC) -I$(TESTS_DIR)/user/terminal -I$(TESTS_DIR)/libwm/include -I$(TESTS_DIR)/libui/include -I$(TESTS_DIR)/libinput/include -DREPO_ROOT=\"$(TESTS_DIR)\"
LINK_GROUP_terminal-suite = $(TEST_BLD)/terminal_display.o $(TEST_BLD)/user_log.o $(TEST_BLD)/terminal_fonts.o $(TEST_BLD)/terminal_render.o $(TEST_BLD)/terminal_damage.o $(TEST_BLD)/terminal_core.o $(TEST_BLD)/terminal_key.o $(TEST_BLD)/terminal_wm_render.o $(GUI_HOST_DIR)/ui_theme.o $(TEST_BLD)/gui/gfx_font.o $(TEST_BLD)/gui/gfx_ttf_ft.o $(TEST_BLD)/gui/gfx_m3_primitives.o $(TEST_BLD)/gui/gfx_simd.o $(TEST_BLD)/gui/gfx_tokens.o $(TEST_BLD)/libgfx_gfx_production.o $(TEST_BLD)/libgfx_line_production.o $(TEST_BLD)/libgfx_sprite_production.o $(HOST_FREETYPE_LIB)
LINK_LDFLAGS_terminal-suite = -Wl,--wrap=malloc -lm

test-terminal-suite: $(TEST_BLD)/test_terminal_suite.elf
	$<

# GUI-6E: M3 theme + multi-instance unit coverage over the REAL terminal and
# monitor production sources (@os01-test metadata in test_gui6e_terminal_monitor.c;
# monitor_wm_theme.o is built in monitor.mk).
LINK_CFLAGS_gui6e-terminal-monitor = $(HOST_CFLAGS) $(FRAMEWORK_INC) $(LIBC_INC) -I$(TESTS_DIR)/user/terminal -I$(TESTS_DIR)/user/monitor -I$(TESTS_DIR)/libui/include -I$(TESTS_DIR)/libgfx -I$(TESTS_DIR)/libwm/include
LINK_GROUP_gui6e-terminal-monitor = $(TEST_BLD)/terminal_core.o $(TEST_BLD)/terminal_damage.o $(TEST_BLD)/terminal_fonts.o $(TEST_BLD)/terminal_wm_render.o $(TEST_BLD)/terminal_wm_theme.o $(TEST_BLD)/monitor_wm_theme.o $(GUI_HOST_DIR)/ui_theme.o $(GUI_HOST_DIR)/gfx_font.o $(GUI_HOST_DIR)/gfx_ttf_ft.o $(GUI_HOST_DIR)/gfx_m3_primitives.o $(GUI_HOST_DIR)/gfx_simd.o $(GUI_HOST_DIR)/gfx_tokens.o $(HOST_FREETYPE_LIB)
LINK_LDFLAGS_gui6e-terminal-monitor = -lm

.PHONY: test-gui6e-terminal-monitor
test-gui6e-terminal-monitor: $(TEST_BLD)/test_gui6e_terminal_monitor.elf
	$<

# ── User-space debug log facade (user/common/user_log.c) ────────────
# The log_debug() facade the terminal's [term-present] / [term-probe]
# records are emitted through.  Two builds of the same case:
#   * USER_DEBUG=1  — the sink routing / exact-text / error-propagation
#                     contract of the enabled path.
#   * USER_DEBUG=0  — the production default: the macro must be compiled
#                     out, so neither the format string nor its arguments
#                     are ever evaluated.
# NOTE: this TU deliberately does NOT get $(TEST_INC):
# hosttests/include/errno.h declares a non-TLS `extern int errno;` while
# host glibc provides a TLS errno, and linking the module against libc.so
# with a non-TLS reference fails with the "TLS definition ... mismatches
# non-TLS reference" link error.  Without $(TEST_INC) the module picks up
# glibc's <errno.h> and the two agree on the TLS accessor.
$(TEST_BLD)/user_log.o: $(TESTS_DIR)/user/common/user_log.c \
		$(TESTS_DIR)/user/common/user_log.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) -DUSER_DEBUG=1 -I$(TESTS_DIR)/user/common -c $< -o $@


# test_user_log — generated via link: metadata (see mk/generated/test-link-rules.mk)
LINK_CFLAGS_user-log = $(HOST_CFLAGS)  -DUSER_DEBUG=1 -I$(TESTS_DIR)/user/common
LINK_GROUP_user-log = $(TEST_BLD)/user_log.o


$(TEST_BLD)/test_user_log_off.o: $(TEST_CASES)/test_user_log.c \
		$(TESTS_DIR)/user/common/user_log.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(FRAMEWORK_INC) -I$(TESTS_DIR)/user/common -c $< -o $@

$(TEST_BLD)/test_user_log_off.elf: $(TEST_BLD)/test_user_log_off.o
	$(HOST_CC) -o $@ $^

test-user-log: $(TEST_BLD)/test_user_log.elf $(TEST_BLD)/test_user_log_off.elf
	$(TEST_BLD)/test_user_log.elf
	$(TEST_BLD)/test_user_log_off.elf

# Terminal PTY + scale host test — compiles REAL user/terminal/terminal_pty.c
# Uses host glibc headers directly (omits $(TEST_INC) / $(LIBC_INC) to avoid
# non-TLS errno mismatch, matching user_log.o above).
$(TEST_BLD)/terminal_pty.o: $(TESTS_DIR)/user/terminal/terminal_pty.c \
		$(TESTS_DIR)/user/terminal/terminal_pty.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) -I$(TESTS_DIR)/user/terminal -c $< -o $@

LINK_CFLAGS_terminal-pty = $(HOST_CFLAGS) -I$(TESTS_DIR)/user/terminal
LINK_GROUP_terminal-pty = $(TEST_BLD)/terminal_pty.o
