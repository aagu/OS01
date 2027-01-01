# GUI subsystem host tests



# Tetris logic test — compiles REAL user/tetris/tetris_logic.c (pure C)
$(TEST_BLD)/tetris_logic.o: $(TESTS_DIR)/user/tetris/tetris_logic.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(FRAMEWORK_INC) $(LIBC_INC) -I$(TESTS_DIR)/user/tetris -c $< -o $@


# test_tetris_logic — generated via link: metadata (see mk/generated/test-link-rules.mk)
LINK_CFLAGS_tetris-logic = $(HOST_CFLAGS)  $(LIBC_INC) -I$(TESTS_DIR)/user/tetris
LINK_GROUP_tetris-logic = $(TEST_BLD)/tetris_logic.o





# Gfx file-lifecycle test (Task 1): host-compiles the REAL

# ── GUI subsystem host tests shared setup ───────────────────────
GUI_HOST_DIR := $(TEST_BLD)/gui

$(GUI_HOST_DIR)/include/uapi/gfx.h: $(TESTS_DIR)/kernel/include/uapi/gfx.h
	@mkdir -p $(dir $@)
	ln -sf $< $@

$(GUI_HOST_DIR)/include/uapi/fb.h: $(TESTS_DIR)/kernel/include/uapi/fb.h
	@mkdir -p $(dir $@)
	ln -sf $< $@

$(GUI_HOST_DIR)/include/uapi/mouse.h: $(TESTS_DIR)/kernel/include/uapi/mouse.h
	@mkdir -p $(dir $@)
	ln -sf $< $@

GUI_HOST_UAPI_HEADERS := $(GUI_HOST_DIR)/include/uapi/gfx.h $(GUI_HOST_DIR)/include/uapi/fb.h \
                        $(GUI_HOST_DIR)/include/uapi/mouse.h

GUI_HOST_CFLAGS := $(HOST_CFLAGS) -DOS01_HOST_TEST \
    -I$(GUI_HOST_DIR)/include \
    -I$(TESTS_DIR)/libinput/include \
    -I$(TESTS_DIR)/libgfx \
    -I$(TESTS_DIR)/libwm/include \
    -I$(TESTS_DIR)/user/common \
    -I$(TESTS_DIR)/config \
    -iquote $(TEST_INC) \
    -iquote $(TEST_MOCK) \
    -DOS01_BUILD_PROFILE=\"$(PROFILE)\"

# ── GUI-6D wm_shell desktop suite (state + audit + render) ────────
GUI_WM_SHELL_DIR := $(GUI_HOST_DIR)/wm_shell
GUI_GFX_M3_OBJS := \
    $(GUI_HOST_DIR)/gfx_tokens.o \
    $(GUI_HOST_DIR)/gfx_simd.o \
    $(GUI_HOST_DIR)/gfx_m3_primitives.o \
    $(GUI_HOST_DIR)/gfx_m3_shadow.o \
    $(GUI_HOST_DIR)/gfx_icon.o \
    $(GUI_HOST_DIR)/gfx_font.o \
    $(GUI_HOST_DIR)/gfx_ttf_ft.o \
    $(GUI_HOST_DIR)/gfx_cjk_font.o \
    $(HOST_FREETYPE_LIB)

GUI_DESKTOP_OBJS := \
    $(TEST_BLD)/gui_common/app_cli.o \
    $(GUI_WM_SHELL_DIR)/shell_cli.o \
    $(GUI_WM_SHELL_DIR)/shell_apps.o \
    $(GUI_WM_SHELL_DIR)/app_catalog.o \
    $(GUI_WM_SHELL_DIR)/shell_layout.o \
    $(GUI_WM_SHELL_DIR)/shell_state.o \
    $(GUI_WM_SHELL_DIR)/shell_ui_render.o

# test_desktop_suite — generated via link: metadata (see mk/generated/test-link-rules.mk)
$(TEST_BLD)/test_desktop_suite.o: | $(GUI_HOST_UAPI_HEADERS)
LINK_CFLAGS_desktop-suite = $(GUI_HOST_CFLAGS) -I$(TESTS_DIR)/user/wm_shell -I$(TESTS_DIR)/libui/include -I$(TESTS_DIR)/libwm/include -I$(TESTS_DIR)/libwm/internal -DGUI_WM_SHELL_SRC=\"$(TESTS_DIR)/user/wm_shell\"
LINK_GROUP_desktop-suite = $(GUI_DESKTOP_OBJS) $(UI_CORE_HOST_OBJS) $(GUI_GFX_M3_OBJS) $(WM_HOST_OBJS)
LINK_LDFLAGS_desktop-suite = -lpthread -lm -lrt

# GUI-6D Phase 4: real socketpair + wm_server + shell_wm_bridge host E2E
$(TEST_BLD)/test_desktop_wm_e2e.o: | $(GUI_HOST_UAPI_HEADERS)
LINK_CFLAGS_desktop-wm-e2e = $(WM_COMP_CFLAGS) -I$(TESTS_DIR)/libui/include -I$(TESTS_DIR)/user/wm_shell -I$(TESTS_DIR)/user/common -idirafter $(TEST_INC)
LINK_GROUP_desktop-wm-e2e = $(GUI_DESKTOP_OBJS) $(GUI_WM_SHELL_DIR)/shell_wm_bridge.o $(GUI_COMMON_DIR)/desktop_config.o $(GUI_COMMON_DIR)/sys_service.o $(UI_CORE_HOST_OBJS) $(WM_HOST_DIR)/wm_rect.o $(WM_HOST_DIR)/wm_scene.o $(WM_HOST_DIR)/wm_server.o $(WM_HOST_DIR)/wm_proto_server_gen.o $(WM_HOST_DIR)/wm_wallpaper.o $(WM_HOST_OBJS) $(WM_GFX_M3_OBJS) $(TEST_BLD)/libgfx_gfx_production.o $(TEST_BLD)/libgfx_line_production.o $(TEST_BLD)/libgfx_sprite_production.o
LINK_LDFLAGS_desktop-wm-e2e = -lrt -lpthread -lm

.PHONY: test-gui-desktop-suite
test-gui-desktop-suite: $(TEST_BLD)/test_desktop_suite.elf
	python3 $(TESTS_DIR)/qemutests/run_hosttests.py \
	    --build-dir $(BUILD_DIR) --profile $(PROFILE) \
	    --timeout $(HOST_TEST_TIMEOUT) \
	    $<

# GUI-2 plan Task 1: file-aware devfs read/poll dispatch.  Host-compiles
# the REAL kernel/fs/devfs.c + kernel/fs/file.c + kernel/fs/poll.c
# GUI-2 plan Task 2: pure PS/2 Set 1 scan-sequence framer.  The framer
# is pure (no locks, no device IO, no TTY, no display), so the test needs
# no device mock at all: it host-compiles the REAL
# kernel/driver/input_ps2.c and drives it byte by byte.  The assertions
# observe the production framer, never a stub's return value.
# Tested production symbols: input_ps2_frame_reset, input_ps2_frame_feed.
.PHONY: test-gui-input-frame
test-gui-input-frame: $(TEST_BLD)/test_input_ps2_frame.elf
	python3 $(TESTS_DIR)/qemutests/run_hosttests.py \
	    --build-dir $(BUILD_DIR) --profile $(PROFILE) \
	    --timeout $(HOST_TEST_TIMEOUT) \
	    $<


# test_input_ps2_frame — generated via link: metadata (see mk/generated/test-link-rules.mk)
LINK_CFLAGS_input-ps2-frame = $(HOST_CFLAGS)  $(LIBC_INC) $(KERNEL_INC)
LINK_GROUP_input-ps2-frame = $(TEST_BLD)/input_ps2_production.o


# GUI-2 plan Task 3: the exclusive physical-input lease.  The route owns
# the physical key state, the lease and the ACTIVE queues, so the fixture
# host-compiles the REAL kernel/driver/input_route.c (plus the REAL
# kernel/driver/input_ps2.c framer) and links them against the recording
# runtime in hosttests/mock/input_route_test_runtime.{c,h}.
#
# The recording runtime is not a convenience: the route's contract is a
# lock ORDER (route → NORMAL queue/poll) and an ATOMIC "authorize +
# dequeue + register waiter" window.  A no-op mock spinlock cannot show
# either, so the runtime records every acquisition with its nesting
# depth and the assertions look at the recorded order.
#
# Tested production symbols: input_route_init, input_route_open,
# input_route_bind, input_route_unbind, input_route_read,
# input_route_poll, input_route_keyboard_byte, input_route_mouse_event,
# input_route_release_file, input_route_set_normal_sinks.
.PHONY: test-gui-input-route
test-gui-input-route: $(TEST_BLD)/test_input_route.elf $(TEST_BLD)/test_gfx_input.elf
	python3 $(TESTS_DIR)/qemutests/run_hosttests.py \
	    --build-dir $(BUILD_DIR) --profile $(PROFILE) \
	    --timeout $(HOST_TEST_TIMEOUT) \
	    $(TEST_BLD)/test_input_route.elf \
	    $(TEST_BLD)/test_gfx_input.elf

ROUTE_HOST_CFLAGS := $(HOST_CFLAGS) -ffunction-sections -fdata-sections \
    -Wno-unused-function -D__SPINLOCK_H__ -D_KERNEL_TIMER_H -D_KERNEL_CLOCKEVENT_H -DOS01_HOST_TEST \
    -include $(TEST_MOCK)/input_route_test_runtime.h \
    -I$(TEST_MOCK) $(KERNEL_INC) $(LIBC_INC) -I$(TEST_INC)


$(TEST_BLD)/input_route_production.o: $(TESTS_DIR)/kernel/driver/input_route.c \
		$(TESTS_DIR)/kernel/include/driver/input_route.h \
		$(TESTS_DIR)/kernel/include/driver/input_ps2.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(ROUTE_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/input_route_runtime.o: $(TEST_MOCK)/input_route_test_runtime.c \
		$(TEST_MOCK)/input_route_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(ROUTE_HOST_CFLAGS) -c $< -o $@

# test_input_route — generated via link: metadata (see mk/generated/test-link-rules.mk)
LINK_CFLAGS_input-route = $(ROUTE_HOST_CFLAGS)
LINK_GROUP_input-route = $(TEST_BLD)/input_route_production.o $(TEST_BLD)/input_route_runtime.o $(TEST_BLD)/input_ps2_production.o
LINK_LDFLAGS_input-route = -Wl,--gc-sections


# GUI-2 plan Task 4: the gfx input-lease UAPI.  The fixture host-
# compiles the REAL kernel/driver/gfx.c (the GFX_BIND_INPUT /
# GFX_UNBIND_INPUT ioctls), the REAL kernel/driver/fb_state.c (the
# owner / lease coordinator) and the REAL kernel/driver/input_route.c
# (the lease itself) and asserts the spec §4.1 contract: the 32-byte
# INOUT struct, EFAULT / EBADF / EINVAL / EACCES / ESTALE / EBUSY, the
# exclusive lease, the copy-out rollback that must not revoke a newer
# generation, and the libgfx wrapper.
#
# The REAL libgfx/gfx.c is linked through the same --wrap harness the
# gfx client test uses, so the userspace wrapper is observed exactly as
# it calls the kernel.
GFX_INPUT_TEST_CFLAGS := $(HOST_CFLAGS) -DOS01_HOST_TEST -I$(TEST_MOCK) \
    -include $(TEST_MOCK)/fb_resolution_runtime.h \
    $(KERNEL_INC) $(LIBC_INC) -I$(TEST_INC) -I$(TESTS_DIR)/libgfx \
    -D'errno=(*__errno_location())' -include $(TEST_INC)/gfx_client_errno.h


# test_gfx_input — generated via link: metadata (see mk/generated/test-link-rules.mk)
LINK_CFLAGS_gfx-input = $(GFX_INPUT_TEST_CFLAGS)
LINK_GROUP_gfx-input = $(TEST_BLD)/gfx_production.o $(TEST_BLD)/fb_state.o $(TEST_BLD)/fb_map.o $(TEST_BLD)/fb_resolution_runtime.o $(TEST_BLD)/fb_mode_fixture.o $(TEST_BLD)/input_route_production.o $(TEST_BLD)/input_route_runtime.o $(TEST_BLD)/input_ps2_production.o $(TEST_BLD)/libgfx_gfx_production.o
LINK_LDFLAGS_gfx-input = -lpthread -Wl,--wrap=open,--wrap=close,--wrap=ioctl,--wrap=malloc,--wrap=calloc,--wrap=free,--wrap=mmap,--wrap=munmap


.PHONY: test-gui-gfx-input
test-gui-gfx-input: $(TEST_BLD)/test_gfx_input.elf
	$(TEST_BLD)/test_gfx_input.elf

# GUI-6A Phase 1: Material Design 3 shared design tokens & 8 palettes
$(GUI_HOST_DIR)/gfx_tokens.o: $(TESTS_DIR)/libgfx/gfx_tokens.c $(TESTS_DIR)/libgfx/gfx_tokens.h
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -I$(TESTS_DIR)/libgfx -MMD -MP -c $< -o $@

$(GUI_HOST_DIR)/test_gui_theme_tokens.o: $(TEST_CASES)/test_gui_theme_tokens.c $(TESTS_DIR)/libgfx/gfx_tokens.h
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) $(FRAMEWORK_INC) -I$(TESTS_DIR)/libgfx -MMD -MP -c $< -o $@

$(TEST_BLD)/test_gui_theme_tokens.elf: $(GUI_HOST_DIR)/test_gui_theme_tokens.o $(GUI_HOST_DIR)/gfx_tokens.o
	@mkdir -p $(dir $@)
	$(HOST_CC) -o $@ $^ -lm

.PHONY: test-gui-theme-tokens
test-gui-theme-tokens: $(TEST_BLD)/test_gui_theme_tokens.elf
	python3 $(TESTS_DIR)/qemutests/run_hosttests.py \
	    --build-dir $(BUILD_DIR) --profile $(PROFILE) \
	    --timeout $(HOST_TEST_TIMEOUT) \
	    $<

$(GUI_HOST_DIR)/gfx_simd.o: $(TESTS_DIR)/libgfx/gfx_simd.c $(TESTS_DIR)/libgfx/gfx_simd.h
	@mkdir -p $(GUI_HOST_DIR)
	$(HOST_CC) $(HOST_CFLAGS) -I$(TESTS_DIR)/libgfx -c $< -o $@

$(GUI_HOST_DIR)/gfx_m3_primitives.o: $(TESTS_DIR)/libgfx/gfx_m3_primitives.c $(TESTS_DIR)/libgfx/gfx_m3.h $(TESTS_DIR)/libgfx/gfx_tokens.h $(TESTS_DIR)/libgfx/gfx_simd.h
	@mkdir -p $(GUI_HOST_DIR)
	$(HOST_CC) $(HOST_CFLAGS) -I$(TESTS_DIR)/libgfx -c $< -o $@

$(GUI_HOST_DIR)/gfx_m3_shadow.o: $(TESTS_DIR)/libgfx/gfx_m3_shadow.c $(TESTS_DIR)/libgfx/gfx_m3.h $(TESTS_DIR)/libgfx/gfx_tokens.h
	@mkdir -p $(GUI_HOST_DIR)
	$(HOST_CC) $(HOST_CFLAGS) -I$(TESTS_DIR)/libgfx -c $< -o $@

$(GUI_HOST_DIR)/gfx_m3_bridge.o: $(TESTS_DIR)/libgfx/gfx_m3_bridge.c $(TESTS_DIR)/libgfx/gfx_m3.h $(TESTS_DIR)/libgfx/gfx.h $(TESTS_DIR)/libgfx/gfx_simd.h
	@mkdir -p $(GUI_HOST_DIR)
	$(HOST_CC) $(HOST_CFLAGS) -I$(TESTS_DIR)/libgfx -I$(TESTS_DIR)/kernel/include -I$(TESTS_DIR)/shared/include -c $< -o $@

$(GUI_HOST_DIR)/test_gfx_m3_primitives.o: $(TEST_CASES)/test_gfx_m3_primitives.c $(TESTS_DIR)/libgfx/gfx_m3.h $(TESTS_DIR)/libgfx/gfx_tokens.h
	@mkdir -p $(GUI_HOST_DIR)
	$(HOST_CC) $(HOST_CFLAGS) -I$(TEST_INC) -include $(TEST_MOCK)/test_platform.h -I$(TESTS_DIR)/libgfx -c $< -o $@

$(TEST_BLD)/test_gfx_m3_primitives.elf: $(GUI_HOST_DIR)/test_gfx_m3_primitives.o $(GUI_HOST_DIR)/gfx_m3_primitives.o $(GUI_HOST_DIR)/gfx_m3_shadow.o $(GUI_HOST_DIR)/gfx_simd.o $(GUI_HOST_DIR)/gfx_tokens.o
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_LDFLAGS) -o $@ $^

.PHONY: test-gfx-m3-primitives
test-gfx-m3-primitives: $(TEST_BLD)/test_gfx_m3_primitives.elf
	$(TEST_BLD)/test_gfx_m3_primitives.elf

$(GUI_HOST_DIR)/test_gfx_simd.o: $(TEST_CASES)/test_gfx_simd.c $(TESTS_DIR)/libgfx/gfx_simd.h $(TESTS_DIR)/libgfx/gfx_m3.h $(TESTS_DIR)/libgfx/gfx.h $(TESTS_DIR)/libgfx/internal.h
	@mkdir -p $(GUI_HOST_DIR)
	$(HOST_CC) $(HOST_CFLAGS) -I$(TEST_INC) -include $(TEST_MOCK)/test_platform.h -I$(TESTS_DIR)/libgfx -I$(TESTS_DIR)/kernel/include -I$(TESTS_DIR)/shared/include -c $< -o $@

$(TEST_BLD)/test_gfx_simd.elf: $(GUI_HOST_DIR)/test_gfx_simd.o $(GUI_HOST_DIR)/gfx_simd.o $(GUI_HOST_DIR)/gfx_m3_primitives.o $(GUI_HOST_DIR)/gfx_m3_bridge.o $(GUI_HOST_DIR)/gfx_tokens.o $(TEST_BLD)/libgfx_line_production.o $(TEST_BLD)/libgfx_sprite_production.o
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_LDFLAGS) -o $@ $^ -lrt

.PHONY: test-gfx-simd
test-gfx-simd: $(TEST_BLD)/test_gfx_simd.elf
	$(TEST_BLD)/test_gfx_simd.elf

$(GUI_HOST_DIR)/gfx_icon.o: $(TESTS_DIR)/libgfx/gfx_icon.c $(TESTS_DIR)/libgfx/gfx_icon.h $(TESTS_DIR)/libgfx/gfx_font.h
	@mkdir -p $(GUI_HOST_DIR)
	$(HOST_CC) $(HOST_CFLAGS) -I$(TESTS_DIR)/libgfx -c $< -o $@

$(GUI_HOST_DIR)/gfx_cursor_icon.o: $(TESTS_DIR)/libgfx/gfx_cursor_icon.c $(TESTS_DIR)/libgfx/gfx_cursor_icon.h
	@mkdir -p $(GUI_HOST_DIR)
	$(HOST_CC) $(HOST_CFLAGS) -I$(TESTS_DIR)/libgfx -c $< -o $@

$(GUI_HOST_DIR)/gfx_font.o: $(TESTS_DIR)/libgfx/gfx_font.c $(TESTS_DIR)/libgfx/gfx_font.h $(TESTS_DIR)/libgfx/gfx_ttf_backend.h $(TESTS_DIR)/libgfx/gfx_simd.h
	@mkdir -p $(GUI_HOST_DIR)
	$(HOST_CC) $(HOST_CFLAGS) -DOS01_HOST_FONT_DIR=\"$(TESTS_DIR)/assets/fonts\" -I$(TESTS_DIR)/libgfx -c $< -o $@

$(GUI_HOST_DIR)/gfx_ttf_ft.o: $(TESTS_DIR)/libgfx/gfx_ttf_ft.c $(TESTS_DIR)/libgfx/gfx_ttf_backend.h $(TESTS_DIR)/libgfx/gfx_font.h $(HOST_FREETYPE_STAMP)
	@mkdir -p $(GUI_HOST_DIR)
	@test -d "$(HOST_FREETYPE_INC)" || { echo "ERROR: missing FreeType host headers at $(HOST_FREETYPE_INC)" >&2; exit 1; }
	$(HOST_CC) $(HOST_CFLAGS) -I$(TESTS_DIR)/libgfx -I$(HOST_FREETYPE_INC) -c $< -o $@

$(GUI_HOST_DIR)/gfx_cjk_font.o: $(TESTS_DIR)/libgfx/gfx_cjk_font.c $(TESTS_DIR)/libgfx/gfx_cjk_font.h $(TESTS_DIR)/libgfx/gfx_font.h
	@mkdir -p $(GUI_HOST_DIR)
	$(HOST_CC) $(HOST_CFLAGS) -I$(TESTS_DIR)/libgfx -c $< -o $@

$(GUI_HOST_DIR)/test_gfx_atlas_and_cjk.o: $(TEST_CASES)/test_gfx_atlas_and_cjk.c $(TESTS_DIR)/libgfx/gfx_icon.h $(TESTS_DIR)/libgfx/gfx_cjk_font.h
	@mkdir -p $(GUI_HOST_DIR)
	$(HOST_CC) $(HOST_CFLAGS) -I$(TEST_INC) -include $(TEST_MOCK)/test_platform.h -I$(TESTS_DIR)/libgfx -c $< -o $@

$(TEST_BLD)/test_gfx_atlas_and_cjk.elf: $(GUI_HOST_DIR)/test_gfx_atlas_and_cjk.o $(GUI_HOST_DIR)/gfx_icon.o $(GUI_HOST_DIR)/gfx_font.o $(GUI_HOST_DIR)/gfx_ttf_ft.o $(GUI_HOST_DIR)/gfx_cjk_font.o $(GUI_HOST_DIR)/gfx_m3_primitives.o $(GUI_HOST_DIR)/gfx_simd.o $(GUI_HOST_DIR)/gfx_tokens.o $(HOST_FREETYPE_LIB)
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_LDFLAGS) -o $@ $^ -lm

# test_gfx_font_ttf — generated via link: metadata (FONT-1/FONT-2)
LINK_CFLAGS_gfx-font-ttf = $(HOST_CFLAGS) -I$(TEST_INC) -include $(TEST_MOCK)/test_platform.h -I$(TESTS_DIR)/libgfx
LINK_GROUP_gfx-font-ttf = $(GUI_HOST_DIR)/gfx_font.o $(GUI_HOST_DIR)/gfx_ttf_ft.o $(GUI_HOST_DIR)/gfx_m3_primitives.o $(GUI_HOST_DIR)/gfx_simd.o $(GUI_HOST_DIR)/gfx_tokens.o $(HOST_FREETYPE_LIB)
LINK_LDFLAGS_gfx-font-ttf = -lm

.PHONY: test-gfx-atlas-and-cjk
test-gfx-atlas-and-cjk: $(TEST_BLD)/test_gfx_atlas_and_cjk.elf
	$(TEST_BLD)/test_gfx_atlas_and_cjk.elf

# ── GUI-6D wm_shell host objects & suites ─────────────────────────
$(GUI_WM_SHELL_DIR)/%.o: $(TESTS_DIR)/user/wm_shell/%.c
	@mkdir -p $(dir $@)
	$(HOST_CC) $(GUI_HOST_CFLAGS) -I$(TESTS_DIR)/user/wm_shell -I$(TESTS_DIR)/libui/include -I$(TESTS_DIR)/libwm/include -I$(TESTS_DIR)/libwm/internal -MMD -MP -c $< -o $@

LINK_CFLAGS_shell-core-suite = $(GUI_HOST_CFLAGS) -I$(TESTS_DIR)/user/wm_shell -I$(TESTS_DIR)/libui/include -I$(TESTS_DIR)/libwm/include -I$(TESTS_DIR)/libwm/internal
LINK_GROUP_shell-core-suite = $(GUI_COMMON_DIR)/app_cli.o $(GUI_WM_SHELL_DIR)/shell_cli.o $(GUI_WM_SHELL_DIR)/shell_apps.o $(GUI_WM_SHELL_DIR)/app_catalog.o $(GUI_WM_SHELL_DIR)/shell_layout.o $(GUI_WM_SHELL_DIR)/shell_state.o $(GUI_GFX_M3_OBJS) $(GUI_HOST_DIR)/ui_theme.o $(WM_HOST_DIR)/wm_proto.o $(WM_HOST_DIR)/wm_proto_common_gen.o
LINK_LDFLAGS_shell-core-suite = -Wl,--wrap=malloc,--wrap=calloc,--wrap=realloc

# ── GUI-6F Files host objects & suite ─────────────────────────
GUI_FILES_DIR := $(TEST_BLD)/gui_files
$(GUI_FILES_DIR)/%.o: $(TESTS_DIR)/user/files/%.c
	@mkdir -p $(dir $@)
	$(HOST_CC) $(GUI_HOST_CFLAGS) -I$(TESTS_DIR)/user/files -I$(TESTS_DIR)/libwm/include -I$(TESTS_DIR)/libwm/internal -MMD -MP -c $< -o $@

LINK_CFLAGS_gui6f-files = $(GUI_HOST_CFLAGS) -I$(TESTS_DIR)/user/files -I$(TESTS_DIR)/libwm/include -I$(TESTS_DIR)/libwm/internal
LINK_GROUP_gui6f-files = $(GUI_COMMON_DIR)/app_cli.o $(GUI_FILES_DIR)/files_cli.o $(GUI_FILES_DIR)/files_fs.o $(GUI_FILES_DIR)/files_model.o $(GUI_HOST_DIR)/gfx_tokens.o
LINK_LDFLAGS_gui6f-files =

# ── GUI-6F Packages host objects & suite ──────────────────────
GUI_PACKAGES_DIR := $(TEST_BLD)/gui_packages
$(GUI_PACKAGES_DIR)/%.o: $(TESTS_DIR)/user/packages/%.c
	@mkdir -p $(dir $@)
	$(HOST_CC) $(GUI_HOST_CFLAGS) -I$(TESTS_DIR)/user/packages -I$(TESTS_DIR)/libwm/include -I$(TESTS_DIR)/libwm/internal -MMD -MP -c $< -o $@

LINK_CFLAGS_gui6f-packages = $(GUI_HOST_CFLAGS) -I$(TESTS_DIR)/user/packages -I$(TESTS_DIR)/libwm/include -I$(TESTS_DIR)/libwm/internal
LINK_GROUP_gui6f-packages = $(GUI_COMMON_DIR)/app_cli.o $(GUI_PACKAGES_DIR)/pkg_cli.o $(GUI_PACKAGES_DIR)/pkg_parse.o $(GUI_PACKAGES_DIR)/pkg_proc.o $(GUI_PACKAGES_DIR)/pkg_model.o $(GUI_HOST_DIR)/gfx_tokens.o
LINK_LDFLAGS_gui6f-packages =

# ── GUI-6G desktop_config & sys_service shared host objects ───────
GUI_COMMON_DIR := $(TEST_BLD)/gui_common

$(GUI_COMMON_DIR)/%.o: $(TESTS_DIR)/user/common/%.c
	@mkdir -p $(dir $@)
	$(HOST_CC) $(GUI_HOST_CFLAGS) -I$(TESTS_DIR)/user/common -MMD -MP -c $< -o $@

LINK_CFLAGS_gui6g-sys-service = $(GUI_HOST_CFLAGS) -I$(TESTS_DIR)/user/common
LINK_GROUP_gui6g-sys-service = $(GUI_COMMON_DIR)/app_cli.o $(GUI_COMMON_DIR)/desktop_config.o $(GUI_COMMON_DIR)/sys_service.o
LINK_LDFLAGS_gui6g-sys-service =

# ── GUI-6G Settings model & layout host tests ─────────────────────
GUI_SETTINGS_DIR := $(TEST_BLD)/gui_settings
$(GUI_SETTINGS_DIR)/%.o: $(TESTS_DIR)/user/settings/%.c
	@mkdir -p $(dir $@)
	$(HOST_CC) $(GUI_HOST_CFLAGS) -I$(TESTS_DIR)/user/settings -I$(TESTS_DIR)/user/common -MMD -MP -c $< -o $@

LINK_CFLAGS_gui6g-settings = $(GUI_HOST_CFLAGS) -I$(TESTS_DIR)/user/settings -I$(TESTS_DIR)/user/common
LINK_GROUP_gui6g-settings = $(GUI_COMMON_DIR)/app_cli.o $(GUI_SETTINGS_DIR)/settings_cli.o $(GUI_SETTINGS_DIR)/settings_model.o $(GUI_COMMON_DIR)/desktop_config.o $(GUI_COMMON_DIR)/sys_service.o $(GUI_HOST_DIR)/gfx_tokens.o
LINK_LDFLAGS_gui6g-settings = -lm

# ── libinput host objects & unit suite ───────────────────────────
$(GUI_HOST_DIR)/libinput_ps2.o: $(TESTS_DIR)/libinput/src/ps2.c $(TESTS_DIR)/libinput/src/ps2_internal.h $(TESTS_DIR)/libinput/include/input/ps2.h $(TESTS_DIR)/libinput/include/input/input.h
	@mkdir -p $(GUI_HOST_DIR)
	$(HOST_CC) $(HOST_CFLAGS) -I$(TESTS_DIR)/libinput/include -MMD -MP -c $< -o $@

$(GUI_HOST_DIR)/libinput_repeat.o: $(TESTS_DIR)/libinput/src/repeat.c $(TESTS_DIR)/libinput/src/ps2_internal.h $(TESTS_DIR)/libinput/include/input/repeat.h $(TESTS_DIR)/libinput/include/input/ps2.h $(TESTS_DIR)/libinput/include/input/input.h
	@mkdir -p $(GUI_HOST_DIR)
	$(HOST_CC) $(HOST_CFLAGS) -I$(TESTS_DIR)/libinput/include -MMD -MP -c $< -o $@

$(GUI_HOST_DIR)/libinput_mouse.o: $(TESTS_DIR)/libinput/src/mouse.c $(TESTS_DIR)/libinput/include/input/mouse.h $(TESTS_DIR)/libinput/include/input/input.h | $(GUI_HOST_UAPI_HEADERS)
	@mkdir -p $(GUI_HOST_DIR)
	$(HOST_CC) $(HOST_CFLAGS) -I$(TESTS_DIR)/libinput/include -I$(GUI_HOST_DIR)/include -MMD -MP -c $< -o $@

$(GUI_HOST_DIR)/libinput_device.o: $(TESTS_DIR)/libinput/src/device.c $(TESTS_DIR)/libinput/include/input/device.h $(TESTS_DIR)/libinput/include/input/ps2.h $(TESTS_DIR)/libinput/include/input/mouse.h $(TESTS_DIR)/libinput/include/input/input.h | $(GUI_HOST_UAPI_HEADERS)
	@mkdir -p $(GUI_HOST_DIR)
	$(HOST_CC) $(HOST_CFLAGS) -I$(TESTS_DIR)/libinput/include -I$(GUI_HOST_DIR)/include -MMD -MP -c $< -o $@

$(TEST_BLD)/test_libinput.o: | $(GUI_HOST_UAPI_HEADERS)
LINK_CFLAGS_libinput = $(HOST_CFLAGS) $(FRAMEWORK_INC) -I$(TESTS_DIR)/libinput/include -I$(GUI_HOST_DIR)/include -D'errno=(*__errno_location())' -include $(TEST_INC)/gfx_client_errno.h
LINK_GROUP_libinput = $(GUI_HOST_DIR)/libinput_ps2.o $(GUI_HOST_DIR)/libinput_repeat.o $(GUI_HOST_DIR)/libinput_mouse.o $(GUI_HOST_DIR)/libinput_device.o
LINK_LDFLAGS_libinput =

# ── GUI-7A libui_theme host object & unit suite ───────────────────
$(GUI_HOST_DIR)/ui_theme.o: $(TESTS_DIR)/libui/src/ui_theme.c $(TESTS_DIR)/libui/include/ui/theme.h
	@mkdir -p $(GUI_HOST_DIR)
	$(HOST_CC) $(HOST_CFLAGS) -I$(TESTS_DIR)/libui/include -MMD -MP -c $< -o $@

LINK_CFLAGS_ui-theme = $(HOST_CFLAGS) $(FRAMEWORK_INC) -I$(TESTS_DIR)/libui/include -I$(TESTS_DIR)/libgfx
LINK_GROUP_ui-theme = $(GUI_HOST_DIR)/ui_theme.o $(GUI_HOST_DIR)/gfx_tokens.o
LINK_LDFLAGS_ui-theme =

# ── GUI-7B libui declarative core host objects & unit suite ──────
UI_CORE_HOST_CFLAGS := $(HOST_CFLAGS) -DOS01_HOST_TEST \
    -I$(TESTS_DIR)/libui/include \
    -I$(TESTS_DIR)/libui/internal \
    -I$(TESTS_DIR)/libgfx \
    -I$(TESTS_DIR)/libwm/include

UI_CORE_HOST_OBJS := \
    $(GUI_HOST_DIR)/ui_theme.o \
    $(GUI_HOST_DIR)/ui_arena.o \
    $(GUI_HOST_DIR)/ui_state.o \
    $(GUI_HOST_DIR)/ui_layout.o \
    $(GUI_HOST_DIR)/ui_render.o \
    $(GUI_HOST_DIR)/ui_core.o \
    $(GUI_HOST_DIR)/ui_wm_bridge.o \
    $(GUI_HOST_DIR)/ui_widgets_basic.o \
    $(GUI_HOST_DIR)/ui_widgets_nav.o \
    $(GUI_HOST_DIR)/ui_widgets_input.o \
    $(GUI_HOST_DIR)/ui_widgets_overlay.o

$(GUI_HOST_DIR)/ui_%.o: $(TESTS_DIR)/libui/src/ui_%.c \
		$(TESTS_DIR)/libui/include/ui/ui.h \
		$(TESTS_DIR)/libui/include/ui/layout.h \
		$(TESTS_DIR)/libui/include/ui/state.h \
		$(TESTS_DIR)/libui/include/ui/canvas.h \
		$(TESTS_DIR)/libui/include/ui/wm_bridge.h \
		$(TESTS_DIR)/libui/include/ui/theme.h \
		$(TESTS_DIR)/libui/include/ui/widgets.h \
		$(TESTS_DIR)/libui/internal/ui_internal.h
	@mkdir -p $(GUI_HOST_DIR)
	$(HOST_CC) $(UI_CORE_HOST_CFLAGS) -MMD -MP -c $< -o $@

LINK_CFLAGS_ui-core = $(HOST_CFLAGS) $(FRAMEWORK_INC) -DOS01_HOST_TEST -I$(TESTS_DIR)/libui/include -I$(TESTS_DIR)/libgfx -I$(TESTS_DIR)/libwm/include
LINK_GROUP_ui-core = $(UI_CORE_HOST_OBJS) $(GUI_GFX_M3_OBJS) $(WM_HOST_OBJS)
LINK_LDFLAGS_ui-core = -lpthread -lm -lrt
