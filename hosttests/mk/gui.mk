# GUI subsystem host tests



# Tetris logic test — compiles REAL user/tetris/tetris_logic.c (pure C)
$(TEST_BLD)/tetris_logic.o: $(TESTS_DIR)/user/tetris/tetris_logic.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(FRAMEWORK_INC) $(LIBC_INC) -I$(TESTS_DIR)/user/tetris -c $< -o $@


# test_tetris_logic — generated via link: metadata (see mk/generated/test-link-rules.mk)
LINK_CFLAGS_tetris-logic = $(HOST_CFLAGS)  $(LIBC_INC) -I$(TESTS_DIR)/user/tetris
LINK_GROUP_tetris-logic = $(TEST_BLD)/tetris_logic.o





# Gfx file-lifecycle test (Task 1): host-compiles the REAL

# ── GUI platform host tests ─────────────────────────────────────
GUI_HOST_DIR := $(TEST_BLD)/gui
GUI_DETERMINISTIC_DIR := $(GUI_HOST_DIR)/deterministic
GUI_INTEGRATION_DIR := $(GUI_HOST_DIR)/integration
# GUI-4: native libgui core units (pool, A8 fonts, .gfont loader, software renderer, icons).
GUI_THEME_OBJS := $(GUI_INTEGRATION_DIR)/theme.o $(GUI_INTEGRATION_DIR)/theme_apply.o

GUI_NATIVE_CORE_DIR := $(GUI_HOST_DIR)/native_core
GUI_NATIVE_CORE_OBJS := \
    $(GUI_NATIVE_CORE_DIR)/native_pool.o \
    $(GUI_NATIVE_CORE_DIR)/font.o \
    $(GUI_HOST_DIR)/gfx_font.o \
    $(GUI_HOST_DIR)/gfx_ttf_ft.o \
    $(HOST_FREETYPE_LIB) \
    $(GUI_HOST_DIR)/gfx_m3_primitives.o \
    $(GUI_HOST_DIR)/gfx_simd.o \
    $(GUI_HOST_DIR)/gfx_tokens.o \
    $(GUI_NATIVE_CORE_DIR)/icon_builtin.o \
    $(GUI_NATIVE_CORE_DIR)/render_prim.o \
    $(GUI_NATIVE_CORE_DIR)/render.o \
    $(GUI_NATIVE_CORE_DIR)/timing.o \
    $(GUI_NATIVE_CORE_DIR)/resource.o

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

$(GUI_NATIVE_CORE_DIR)/%.o: $(TESTS_DIR)/libgui/src/%.c $(GUI_HOST_UAPI_HEADERS)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(GUI_HOST_CFLAGS) -MMD -MP -c $< -o $@

GUI_HOST_CFLAGS := $(HOST_CFLAGS) -DOS01_HOST_TEST \
    -I$(GUI_HOST_DIR)/include \
    -I$(TESTS_DIR)/libinput/include \
    -I$(TESTS_DIR)/libgui/include \
    -I$(TESTS_DIR)/libgui/internal \
    -I$(TESTS_DIR)/libgfx \
    -I$(TESTS_DIR)/libwm/include \
    -I$(TESTS_DIR)/user/common \
    -I$(TESTS_DIR)/config \
    -iquote $(TEST_INC) \
    -iquote $(TEST_MOCK) \
    -DOS01_BUILD_PROFILE=\"$(PROFILE)\"

$(GUI_DETERMINISTIC_DIR)/platform.o: $(TESTS_DIR)/libgui/src/platform.c $(GUI_HOST_UAPI_HEADERS)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(GUI_HOST_CFLAGS) -MMD -MP -c $< -o $@

$(GUI_DETERMINISTIC_DIR)/tick.o: $(TESTS_DIR)/libgui/src/tick.c $(GUI_HOST_UAPI_HEADERS)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(GUI_HOST_CFLAGS) -MMD -MP -c $< -o $@

$(GUI_DETERMINISTIC_DIR)/gfx_client_policy.o: $(TESTS_DIR)/user/common/gfx_client_policy.c
	@mkdir -p $(dir $@)
	$(HOST_CC) $(GUI_HOST_CFLAGS) -MMD -MP -c $< -o $@

# The libgui input unit (GUI-2 Task 6).  Every GUI host binary links it,
# because the platform TU owns the input lifecycle (step / terminal /
# destroy) and therefore references the input hooks.  The unit itself is
# device-free until an input is created: a binary that never creates an
# input keeps the GUI-1 behaviour exactly.
GUI_INPUT_UNIT_DIR := $(GUI_HOST_DIR)/input_unit
GUI_INPUT_UNIT_OBJS := $(GUI_INPUT_UNIT_DIR)/input.o \
                       $(GUI_INPUT_UNIT_DIR)/input_dispatch.o \
                       $(GUI_INPUT_UNIT_DIR)/input_focus.o \
                       $(GUI_INPUT_UNIT_DIR)/input_ps2.o \
                       $(GUI_HOST_DIR)/libinput_ps2.o \
                       $(GUI_HOST_DIR)/gfx_cursor_icon.o

$(GUI_INPUT_UNIT_DIR)/%.o: $(TESTS_DIR)/libgui/src/%.c
	@mkdir -p $(dir $@)
	$(HOST_CC) $(GUI_HOST_CFLAGS) -MMD -MP -c $< -o $@

# The libgui widget unit (GUI-2b Task 1).  Like the input unit, every GUI
# host binary that links the REAL platform.o must also link it: platform.c
# owns the native widget registry lifetime (created with the platform,
# released after the display is gone).
GUI_WIDGET_DIR := $(GUI_HOST_DIR)/widget
GUI_WIDGET_UNIT_OBJS := $(GUI_WIDGET_DIR)/widget.o $(GUI_WIDGET_DIR)/layout.o \
                       $(GUI_WIDGET_DIR)/appearance.o $(GUI_WIDGET_DIR)/event.o \
                       $(GUI_WIDGET_DIR)/focus.o

$(GUI_WIDGET_DIR)/widget.o: $(TESTS_DIR)/libgui/src/widget.c
	@mkdir -p $(dir $@)
	$(HOST_CC) $(GUI_HOST_CFLAGS) -MMD -MP -c $< -o $@

$(GUI_WIDGET_DIR)/layout.o: $(TESTS_DIR)/libgui/src/layout.c
	@mkdir -p $(dir $@)
	$(HOST_CC) $(GUI_HOST_CFLAGS) -MMD -MP -c $< -o $@

$(GUI_WIDGET_DIR)/appearance.o: $(TESTS_DIR)/libgui/src/appearance.c
	@mkdir -p $(dir $@)
	$(HOST_CC) $(GUI_HOST_CFLAGS) -MMD -MP -c $< -o $@

$(GUI_WIDGET_DIR)/event.o: $(TESTS_DIR)/libgui/src/event.c
	@mkdir -p $(dir $@)
	$(HOST_CC) $(GUI_HOST_CFLAGS) -MMD -MP -c $< -o $@

$(GUI_WIDGET_DIR)/focus.o: $(TESTS_DIR)/libgui/src/focus.c
	@mkdir -p $(dir $@)
	$(HOST_CC) $(GUI_HOST_CFLAGS) -MMD -MP -c $< -o $@

$(GUI_DETERMINISTIC_DIR)/gui_test_runtime.o: $(TEST_MOCK)/gui_test_runtime.c $(TEST_MOCK)/gui_test_runtime.h $(GUI_HOST_UAPI_HEADERS)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(GUI_HOST_CFLAGS) -MMD -MP -c $< -o $@

$(GUI_DETERMINISTIC_DIR)/test_gui_platform.o: $(TEST_CASES)/test_gui_platform.c $(TEST_MOCK)/gui_test_runtime.h $(GUI_HOST_UAPI_HEADERS)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(GUI_HOST_CFLAGS) -MMD -MP -c $< -o $@

GUI_PLATFORM_WRAPS := \
    -Wl,--wrap=clock_gettime \
    -Wl,--wrap=calloc \
    -Wl,--wrap=mmap \
    -Wl,--wrap=munmap \
    -Wl,--wrap=open \
    -Wl,--wrap=read \
    -Wl,--wrap=close \
    -Wl,--wrap=gfx_open \
    -Wl,--wrap=gfx_get_info \
    -Wl,--wrap=gfx_acquire \
    -Wl,--wrap=gfx_present \
    -Wl,--wrap=gfx_present_rects \
    -Wl,--wrap=gfx_release \
    -Wl,--wrap=gfx_close \
    -Wl,--wrap=gfx_sprite_blit \
    -Wl,--wrap=gfx_bind_input \
    -Wl,--wrap=gfx_unbind_input \
    -Wl,--wrap=gfx_get_display_state

$(TEST_BLD)/test_gui_platform.elf: \
		$(GUI_DETERMINISTIC_DIR)/test_gui_platform.o \
		$(GUI_DETERMINISTIC_DIR)/gui_test_runtime.o \
		$(GUI_DETERMINISTIC_DIR)/platform.o \
		$(GUI_WIDGET_UNIT_OBJS) \
		$(GUI_THEME_OBJS) \
		$(GUI_DETERMINISTIC_DIR)/tick.o \
		$(GUI_DETERMINISTIC_DIR)/gfx_client_policy.o \
		$(GUI_INPUT_UNIT_OBJS) \
		$(GUI_NATIVE_CORE_OBJS) \
		$(WM_HOST_OBJS)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(GUI_PLATFORM_WRAPS) -o $@ $^ -lpthread -lm -lrt

.PHONY: test-gui-platform
test-gui-platform: $(TEST_BLD)/test_gui_platform.elf
	python3 $(TESTS_DIR)/qemutests/run_hosttests.py \
	    --build-dir $(BUILD_DIR) --profile $(PROFILE) \
	    --timeout $(HOST_TEST_TIMEOUT) \
	    $<

$(GUI_INTEGRATION_DIR)/platform.o: $(TESTS_DIR)/libgui/src/platform.c $(GUI_HOST_UAPI_HEADERS)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(GUI_HOST_CFLAGS) -DGUI_INTEGRATION_TEST -MMD -MP -c $< -o $@

$(GUI_INTEGRATION_DIR)/tick.o: $(TESTS_DIR)/libgui/src/tick.c $(GUI_HOST_UAPI_HEADERS)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(GUI_HOST_CFLAGS) -DGUI_INTEGRATION_TEST -MMD -MP -c $< -o $@

$(GUI_INTEGRATION_DIR)/gfx_client_policy.o: $(TESTS_DIR)/user/common/gfx_client_policy.c
	@mkdir -p $(dir $@)
	$(HOST_CC) $(GUI_HOST_CFLAGS) -DGUI_INTEGRATION_TEST -MMD -MP -c $< -o $@

$(GUI_INTEGRATION_DIR)/gui_test_runtime.o: $(TEST_MOCK)/gui_test_runtime.c $(TEST_MOCK)/gui_test_runtime.h $(GUI_HOST_UAPI_HEADERS)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(GUI_HOST_CFLAGS) -DGUI_INTEGRATION_TEST -MMD -MP -c $< -o $@

GUI_INTEGRATION_WRAPS := \
    -Wl,--wrap=clock_gettime \
    -Wl,--wrap=calloc \
    -Wl,--wrap=mmap \
    -Wl,--wrap=munmap \
    -Wl,--wrap=open \
    -Wl,--wrap=read \
    -Wl,--wrap=close \
    -Wl,--wrap=gfx_open \
    -Wl,--wrap=gfx_get_info \
    -Wl,--wrap=gfx_acquire \
    -Wl,--wrap=gfx_present \
    -Wl,--wrap=gfx_present_rects \
    -Wl,--wrap=gfx_release \
    -Wl,--wrap=gfx_close \
    -Wl,--wrap=gfx_sprite_blit \
    -Wl,--wrap=gfx_bind_input \
    -Wl,--wrap=gfx_unbind_input \
    -Wl,--wrap=gfx_get_display_state

$(GUI_INTEGRATION_DIR)/theme.o: $(TESTS_DIR)/libgui/src/theme.c $(GUI_HOST_UAPI_HEADERS)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(GUI_HOST_CFLAGS) -DGUI_INTEGRATION_TEST -MMD -MP -c $< -o $@

$(GUI_INTEGRATION_DIR)/theme_apply.o: $(TESTS_DIR)/libgui/src/theme_apply.c $(GUI_HOST_UAPI_HEADERS)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(GUI_HOST_CFLAGS) -DGUI_INTEGRATION_TEST -MMD -MP -c $< -o $@

# test_gui_integration_suite — generated via link: metadata (see mk/generated/test-link-rules.mk)
$(TEST_BLD)/test_gui_integration_suite.o: | $(GUI_HOST_UAPI_HEADERS)
LINK_CFLAGS_gui-integration-suite = $(GUI_HOST_CFLAGS) -DGUI_INTEGRATION_TEST
LINK_GROUP_gui-integration-suite = $(GUI_INTEGRATION_DIR)/gui_test_runtime.o $(GUI_INTEGRATION_DIR)/platform.o $(GUI_WIDGET_UNIT_OBJS) $(GUI_THEME_OBJS) $(GUI_INTEGRATION_DIR)/tick.o $(GUI_INTEGRATION_DIR)/gfx_client_policy.o $(GUI_INPUT_UNIT_OBJS) $(GUI_NATIVE_CORE_OBJS) $(WM_HOST_OBJS)
LINK_LDFLAGS_gui-integration-suite = $(GUI_INTEGRATION_WRAPS) -lpthread -lm -lrt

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
    $(GUI_WM_SHELL_DIR)/shell_cli.o \
    $(GUI_WM_SHELL_DIR)/shell_apps.o \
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
LINK_CFLAGS_desktop-wm-e2e = $(WM_COMP_CFLAGS) -I$(TESTS_DIR)/libui/include -I$(TESTS_DIR)/libgui/include -I$(TESTS_DIR)/libgui/internal -I$(TESTS_DIR)/user/wm_shell -I$(TESTS_DIR)/user/common -idirafter $(TEST_INC)
LINK_GROUP_desktop-wm-e2e = $(GUI_DESKTOP_OBJS) $(GUI_WM_SHELL_DIR)/shell_wm_bridge.o $(GUI_COMMON_DIR)/desktop_config.o $(GUI_COMMON_DIR)/sys_service.o $(UI_CORE_HOST_OBJS) $(WM_HOST_DIR)/wm_rect.o $(WM_HOST_DIR)/wm_scene.o $(WM_HOST_DIR)/wm_server.o $(WM_HOST_DIR)/wm_proto_server_gen.o $(WM_HOST_DIR)/wm_wallpaper.o $(WM_HOST_OBJS) $(WM_GFX_M3_OBJS) $(TEST_BLD)/libgfx_gfx_production.o $(TEST_BLD)/libgfx_line_production.o $(TEST_BLD)/libgfx_sprite_production.o
LINK_LDFLAGS_desktop-wm-e2e = -lrt -lpthread -lm

.PHONY: test-gui-desktop-suite
test-gui-desktop-suite: $(TEST_BLD)/test_desktop_suite.elf
	python3 $(TESTS_DIR)/qemutests/run_hosttests.py \
	    --build-dir $(BUILD_DIR) --profile $(PROFILE) \
	    --timeout $(HOST_TEST_TIMEOUT) \
	    $<

# ── GUI-2b Task 1: the native widget registry ─────────────────────
# The widget fixture itself: the host-private native fixture plus the
# public-contract test case.
$(GUI_WIDGET_DIR)/gui_native_fixture.o: $(TEST_MOCK)/gui_native_fixture.c \
		$(TEST_MOCK)/gui_native_fixture.h \
		$(TESTS_DIR)/libgui/internal/gui_widget_private.h \
		$(TESTS_DIR)/libgui/internal/gui_platform_private.h \
		$(TESTS_DIR)/libgui/internal/gui_input_private.h \
		$(TESTS_DIR)/libgui/include/gui/gui_layout.h \
		$(GUI_HOST_UAPI_HEADERS)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(GUI_HOST_CFLAGS) -MMD -MP -c $< -o $@

$(GUI_WIDGET_DIR)/test_gui_widget_suite.o: $(TEST_CASES)/test_gui_widget_suite.c \
		$(TEST_MOCK)/gui_native_fixture.h \
		$(GUI_HOST_UAPI_HEADERS)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(GUI_HOST_CFLAGS) -MMD -MP -c $< -o $@

$(TEST_BLD)/test_gui_widget_suite.elf: \
		$(GUI_WIDGET_DIR)/test_gui_widget_suite.o \
		$(GUI_WIDGET_DIR)/gui_native_fixture.o \
		$(GUI_WIDGET_UNIT_OBJS) \
		$(GUI_INTEGRATION_DIR)/gui_test_runtime.o \
		$(GUI_INTEGRATION_DIR)/platform.o \
		$(GUI_THEME_OBJS) \
		$(GUI_INTEGRATION_DIR)/tick.o \
		$(GUI_INTEGRATION_DIR)/gfx_client_policy.o \
		$(GUI_INPUT_UNIT_OBJS) \
		$(GUI_NATIVE_CORE_OBJS) \
		$(WM_HOST_OBJS)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(GUI_INTEGRATION_WRAPS) -o $@ $^ -lpthread -lm -lrt

.PHONY: test-gui-integration-suite
test-gui-integration-suite: $(TEST_BLD)/test_gui_integration_suite.elf
	python3 $(TESTS_DIR)/qemutests/run_hosttests.py \
	    --build-dir $(BUILD_DIR) --profile $(PROFILE) \
	    --timeout $(HOST_TEST_TIMEOUT) \
	    $<

.PHONY: test-gui-widget-suite
test-gui-widget-suite: $(TEST_BLD)/test_gui_widget_suite.elf
	python3 $(TESTS_DIR)/qemutests/run_hosttests.py \
	    --build-dir $(BUILD_DIR) --profile $(PROFILE) \
	    --timeout $(HOST_TEST_TIMEOUT) \
	    $<

# The publication boundary of the widget API: a PURE type consumer (only
# the published headers) must compile as C11 and as C++17, and the
# NEGATIVE control — a value handle passed where a void* is expected —
# must NOT compile.  A handle that converts to void* could be forged.
.PHONY: gui-widget-public-types
gui-widget-public-types:
	@mkdir -p $(GUI_WIDGET_DIR)
	@echo "  [gui-widget] public type consumer: C11"
	$(HOST_CC) -std=c11 -Wall -Wextra -Werror -fsyntax-only \
	    -I$(TESTS_DIR)/libgui/include -I$(TESTS_DIR)/libgfx \
	    $(TEST_CASES)/gui_widget_public_consumer.c
	@echo "  [gui-widget] public type consumer: C++17"
	$(HOST_CC) -std=c++17 -Wall -Wextra -Werror -fsyntax-only -x c++ \
	    -I$(TESTS_DIR)/libgui/include -I$(TESTS_DIR)/libgfx \
	    $(TEST_CASES)/gui_widget_public_consumer.c
	@echo "  [gui-widget] negative control: the value handle must NOT convert to void*"
	@if $(HOST_CC) -std=c11 -Wall -Wextra \
	    -Werror=incompatible-pointer-types -Werror=int-conversion \
	    -fsyntax-only -I$(TESTS_DIR)/libgui/include -I$(TESTS_DIR)/libgfx \
	    $(TEST_CASES)/gui_widget_public_negative.c \
	    >$(GUI_WIDGET_DIR)/negative_c.log 2>&1; then \
	    echo "ERROR: the value handle was accepted as a void* — the identity is forgeable" >&2; \
	    exit 1; \
	fi
	@grep -q "gui_widget_t" $(GUI_WIDGET_DIR)/negative_c.log || { \
	    echo "ERROR: the negative control failed for the wrong reason" >&2; \
	    cat $(GUI_WIDGET_DIR)/negative_c.log >&2; exit 1; }
	@if $(HOST_CC) -std=c++17 -Wall -Wextra -fsyntax-only -x c++ \
	    -I$(TESTS_DIR)/libgui/include -I$(TESTS_DIR)/libgfx \
	    $(TEST_CASES)/gui_widget_public_negative.c \
	    >$(GUI_WIDGET_DIR)/negative_cpp.log 2>&1; then \
	    echo "ERROR: the value handle was accepted as a void* (C++) — the identity is forgeable" >&2; \
	    exit 1; \
	fi
	@grep -q "gui_widget_t" $(GUI_WIDGET_DIR)/negative_cpp.log || { \
	    echo "ERROR: the negative control failed for the wrong reason (C++)" >&2; \
	    cat $(GUI_WIDGET_DIR)/negative_cpp.log >&2; exit 1; }
	@echo "  [gui-widget] public type consumer: PASS"

.PHONY: test-gui-widget
test-gui-widget: gui-widget-public-types $(TEST_BLD)/test_gui_widget_suite.elf
	python3 $(TESTS_DIR)/qemutests/run_hosttests.py \
	    --build-dir $(BUILD_DIR) --profile $(PROFILE) \
	    --timeout $(HOST_TEST_TIMEOUT) \
	    $(TEST_BLD)/test_gui_widget_suite.elf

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
    -Wno-unused-function -D__SPINLOCK_H__ -DOS01_HOST_TEST \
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

# GUI-2 plan Task 5: the native input API surface (libgui/include/gui/
# gui_input.h) and the PURE userspace PS/2 decoder (libgui/src/
# input_ps2.c).  The decoder has no device access, no locks and no LVGL,
# so the fixture needs no mock at all: it host-compiles the REAL
# production decoder and drives it byte by byte, and asserts the spec
# §5.1 / §6.1 contract (US ASCII, the frozen modifier bit layout, the
# UP identity, the typematic make, the swallowed PrintScreen / Pause
# sequences, the 100 ms truncated-prefix expiry, and the keys that
# report their physical identity only).
#
# The decoder TU and the test TU both set errno, so they use the
# repo's errno ABI shim (the same mechanism as the gfx client test):
# hosttests/include/errno.h declares a non-TLS `extern int errno;`
# while host glibc provides a TLS errno, so `errno` is defined as
# glibc's TLS accessor for this binary only.
GUI_INPUT_HOST_CFLAGS := $(HOST_CFLAGS) \
    -I$(TESTS_DIR)/libinput/include -I$(TESTS_DIR)/libgui/include -I$(TESTS_DIR)/libgui/internal \
    -I$(TEST_INC) $(LIBC_INC) \
    -D'errno=(*__errno_location())' -include $(TEST_INC)/gfx_client_errno.h

# ── GUI-2 input suite (decode + nonce + platform + lvgl) ──────────
# Reuses $(GUI_DETERMINISTIC_DIR)/*.o (identical GUI_HOST_CFLAGS)

GUI_INPUT_WRAPS_COMMON := \
    -Wl,--wrap=clock_gettime \
    -Wl,--wrap=calloc \
    -Wl,--wrap=mmap \
    -Wl,--wrap=munmap \
    -Wl,--wrap=open \
    -Wl,--wrap=read \
    -Wl,--wrap=close \
    -Wl,--wrap=gfx_open \
    -Wl,--wrap=gfx_get_info \
    -Wl,--wrap=gfx_acquire \
    -Wl,--wrap=gfx_present \
    -Wl,--wrap=gfx_present_rects \
    -Wl,--wrap=gfx_release \
    -Wl,--wrap=gfx_close \
    -Wl,--wrap=gfx_sprite_blit \
    -Wl,--wrap=gfx_bind_input \
    -Wl,--wrap=gfx_unbind_input \
    -Wl,--wrap=gfx_get_display_state

# test_gui_input_suite — generated via link: metadata (see mk/generated/test-link-rules.mk)
$(TEST_BLD)/test_gui_input_suite.o: | $(GUI_HOST_UAPI_HEADERS)
LINK_CFLAGS_gui-input-suite = $(GUI_HOST_CFLAGS) -I$(TESTS_DIR)/user/test_gui_input
LINK_GROUP_gui-input-suite = $(GUI_DETERMINISTIC_DIR)/gui_test_runtime.o $(GUI_DETERMINISTIC_DIR)/platform.o $(GUI_WIDGET_UNIT_OBJS) $(GUI_THEME_OBJS) $(GUI_DETERMINISTIC_DIR)/tick.o $(GUI_DETERMINISTIC_DIR)/gfx_client_policy.o $(GUI_INPUT_UNIT_OBJS) $(GUI_NATIVE_CORE_OBJS) $(WM_HOST_OBJS)
LINK_LDFLAGS_gui-input-suite = $(GUI_INPUT_WRAPS_COMMON) -lpthread -lm -lrt

.PHONY: test-gui-input-suite
test-gui-input-suite: $(TEST_BLD)/test_gui_input_suite.elf
	python3 $(TESTS_DIR)/qemutests/run_hosttests.py \
	    --build-dir $(BUILD_DIR) --profile $(PROFILE) \
	    --timeout $(HOST_TEST_TIMEOUT) \
	    $<

# GUI-5b: libgui GUI_MODE_WINDOWED + GUI_INPUT_WINDOWED over real libwm + mock WM server.
MOCK_WM_MULTI_OBJ := $(GUI_HOST_DIR)/mock/mock_wm_multi.o
$(MOCK_WM_MULTI_OBJ): $(TEST_MOCK)/mock_wm_multi.c $(TEST_MOCK)/mock_wm_multi.h $(GUI_HOST_UAPI_HEADERS)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(GUI_HOST_CFLAGS) -D_GNU_SOURCE -MMD -MP -c $< -o $@

$(GUI_HOST_DIR)/test_gui_windowed.o: $(TEST_CASES)/test_gui_windowed.c $(TEST_MOCK)/mock_wm_multi.h $(GUI_HOST_UAPI_HEADERS)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(GUI_HOST_CFLAGS) -D_GNU_SOURCE -MMD -MP -c $< -o $@

$(TEST_BLD)/test_gui_windowed.elf: \
		$(GUI_HOST_DIR)/test_gui_windowed.o \
		$(MOCK_WM_MULTI_OBJ) \
		$(GUI_DETERMINISTIC_DIR)/platform.o \
		$(GUI_WIDGET_UNIT_OBJS) \
		$(GUI_THEME_OBJS) \
		$(GUI_DETERMINISTIC_DIR)/tick.o \
		$(GUI_DETERMINISTIC_DIR)/gfx_client_policy.o \
		$(GUI_INPUT_UNIT_OBJS) \
		$(GUI_NATIVE_CORE_OBJS) \
		$(WM_HOST_OBJS)
	@mkdir -p $(dir $@)
	$(HOST_CC) -Wl,--wrap=clock_gettime -o $@ $^ -lpthread -lm -lrt

.PHONY: test-gui-windowed
test-gui-windowed: $(TEST_BLD)/test_gui_windowed.elf
	python3 $(TESTS_DIR)/qemutests/run_hosttests.py \
	    --build-dir $(BUILD_DIR) --profile $(PROFILE) \
	    --timeout $(HOST_TEST_TIMEOUT) \
	    $<

# WB-4: frame timing cases folded into test_gui_lifecycle.c.
.PHONY: test-gui-timing
test-gui-timing: test-gui-lifecycle

# WB-4: surface/layer explicit refcount, repeated create/destroy, low-memory fault injection, pool exhaustion.
$(GUI_WIDGET_DIR)/test_gui_lifecycle.o: $(TEST_CASES)/test_gui_lifecycle.c \
		$(TEST_MOCK)/gui_test_runtime.h \
		$(GUI_HOST_UAPI_HEADERS)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(GUI_HOST_CFLAGS) -MMD -MP -c $< -o $@

$(TEST_BLD)/test_gui_lifecycle.elf: \
		$(GUI_WIDGET_DIR)/test_gui_lifecycle.o \
		$(GUI_WIDGET_UNIT_OBJS) \
		$(GUI_INTEGRATION_DIR)/gui_test_runtime.o \
		$(GUI_INTEGRATION_DIR)/platform.o \
		$(GUI_THEME_OBJS) \
		$(GUI_INTEGRATION_DIR)/tick.o \
		$(GUI_INTEGRATION_DIR)/gfx_client_policy.o \
		$(GUI_INPUT_UNIT_OBJS) \
		$(GUI_NATIVE_CORE_OBJS) \
		$(WM_HOST_OBJS)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(GUI_INTEGRATION_WRAPS) -o $@ $^ -lpthread -lm -lrt

.PHONY: test-gui-lifecycle
test-gui-lifecycle: $(TEST_BLD)/test_gui_lifecycle.elf
	python3 $(TESTS_DIR)/qemutests/run_hosttests.py \
	    --build-dir $(BUILD_DIR) --profile $(PROFILE) \
	    --timeout $(HOST_TEST_TIMEOUT) \
	    $<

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

# GUI-6A Phase 4: Material Design 3 13 core widgets & 16 MiB overlay pool
GUI_M3_WIDGET_OBJS := \
    $(GUI_HOST_DIR)/gui_m3_buttons.o \
    $(GUI_HOST_DIR)/gui_m3_nav.o \
    $(GUI_HOST_DIR)/gui_m3_inputs.o \
    $(GUI_HOST_DIR)/gui_m3_overlays.o

$(GUI_HOST_DIR)/gui_m3_%.o: $(TESTS_DIR)/libgui/src/gui_m3_%.c $(TESTS_DIR)/libgui/include/gui/gui_m3_widgets.h
	@mkdir -p $(GUI_HOST_DIR)
	$(HOST_CC) $(HOST_CFLAGS) -I$(TESTS_DIR)/libgui/include -I$(TESTS_DIR)/libgfx -c $< -o $@

$(GUI_HOST_DIR)/test_gui_m3_widgets.o: $(TEST_CASES)/test_gui_m3_widgets.c $(TESTS_DIR)/libgui/include/gui/gui_m3_widgets.h
	@mkdir -p $(GUI_HOST_DIR)
	$(HOST_CC) $(HOST_CFLAGS) -I$(TEST_INC) -include $(TEST_MOCK)/test_platform.h -I$(TESTS_DIR)/libgui/include -I$(TESTS_DIR)/libgfx -c $< -o $@

$(TEST_BLD)/test_gui_m3_widgets.elf: \
    $(GUI_HOST_DIR)/test_gui_m3_widgets.o \
    $(GUI_M3_WIDGET_OBJS) \
    $(GUI_HOST_DIR)/gfx_icon.o \
    $(GUI_HOST_DIR)/gfx_font.o \
    $(GUI_HOST_DIR)/gfx_ttf_ft.o \
    $(GUI_HOST_DIR)/gfx_cjk_font.o \
    $(HOST_FREETYPE_LIB) \
    $(GUI_HOST_DIR)/gfx_m3_primitives.o \
    $(GUI_HOST_DIR)/gfx_m3_shadow.o \
    $(GUI_HOST_DIR)/gfx_simd.o \
    $(GUI_HOST_DIR)/gfx_tokens.o
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_LDFLAGS) -o $@ $^ -lm

.PHONY: test-gui-m3-widgets
test-gui-m3-widgets: $(TEST_BLD)/test_gui_m3_widgets.elf
	$(TEST_BLD)/test_gui_m3_widgets.elf

# ── GUI-6D wm_shell host objects & suites ─────────────────────────
$(GUI_WM_SHELL_DIR)/%.o: $(TESTS_DIR)/user/wm_shell/%.c
	@mkdir -p $(dir $@)
	$(HOST_CC) $(GUI_HOST_CFLAGS) -I$(TESTS_DIR)/user/wm_shell -I$(TESTS_DIR)/libui/include -I$(TESTS_DIR)/libwm/include -I$(TESTS_DIR)/libwm/internal -MMD -MP -c $< -o $@

LINK_CFLAGS_shell-core-suite = $(GUI_HOST_CFLAGS) -I$(TESTS_DIR)/user/wm_shell -I$(TESTS_DIR)/libui/include -I$(TESTS_DIR)/libwm/include -I$(TESTS_DIR)/libwm/internal
LINK_GROUP_shell-core-suite = $(GUI_WM_SHELL_DIR)/shell_cli.o $(GUI_WM_SHELL_DIR)/shell_apps.o $(GUI_WM_SHELL_DIR)/shell_layout.o $(GUI_HOST_DIR)/gfx_tokens.o $(GUI_HOST_DIR)/ui_theme.o $(WM_HOST_DIR)/wm_proto.o $(WM_HOST_DIR)/wm_proto_common_gen.o
LINK_LDFLAGS_shell-core-suite =

# ── GUI-6F Files host objects & suite ─────────────────────────
GUI_FILES_DIR := $(TEST_BLD)/gui_files
$(GUI_FILES_DIR)/%.o: $(TESTS_DIR)/user/files/%.c
	@mkdir -p $(dir $@)
	$(HOST_CC) $(GUI_HOST_CFLAGS) -I$(TESTS_DIR)/user/files -I$(TESTS_DIR)/libwm/include -I$(TESTS_DIR)/libwm/internal -MMD -MP -c $< -o $@

LINK_CFLAGS_gui6f-files = $(GUI_HOST_CFLAGS) -I$(TESTS_DIR)/user/files -I$(TESTS_DIR)/libwm/include -I$(TESTS_DIR)/libwm/internal
LINK_GROUP_gui6f-files = $(GUI_FILES_DIR)/files_cli.o $(GUI_FILES_DIR)/files_fs.o $(GUI_FILES_DIR)/files_model.o $(GUI_HOST_DIR)/gfx_tokens.o
LINK_LDFLAGS_gui6f-files =

# ── GUI-6F Packages host objects & suite ──────────────────────
GUI_PACKAGES_DIR := $(TEST_BLD)/gui_packages
$(GUI_PACKAGES_DIR)/%.o: $(TESTS_DIR)/user/packages/%.c
	@mkdir -p $(dir $@)
	$(HOST_CC) $(GUI_HOST_CFLAGS) -I$(TESTS_DIR)/user/packages -I$(TESTS_DIR)/libwm/include -I$(TESTS_DIR)/libwm/internal -MMD -MP -c $< -o $@

LINK_CFLAGS_gui6f-packages = $(GUI_HOST_CFLAGS) -I$(TESTS_DIR)/user/packages -I$(TESTS_DIR)/libwm/include -I$(TESTS_DIR)/libwm/internal
LINK_GROUP_gui6f-packages = $(GUI_PACKAGES_DIR)/pkg_cli.o $(GUI_PACKAGES_DIR)/pkg_parse.o $(GUI_PACKAGES_DIR)/pkg_proc.o $(GUI_PACKAGES_DIR)/pkg_model.o $(GUI_HOST_DIR)/gfx_tokens.o
LINK_LDFLAGS_gui6f-packages =

# ── GUI-6G desktop_config & sys_service shared host objects ───────
GUI_COMMON_DIR := $(TEST_BLD)/gui_common

$(GUI_COMMON_DIR)/%.o: $(TESTS_DIR)/user/common/%.c
	@mkdir -p $(dir $@)
	$(HOST_CC) $(GUI_HOST_CFLAGS) -I$(TESTS_DIR)/user/common -MMD -MP -c $< -o $@

LINK_CFLAGS_gui6g-sys-service = $(GUI_HOST_CFLAGS) -I$(TESTS_DIR)/user/common
LINK_GROUP_gui6g-sys-service = $(GUI_COMMON_DIR)/desktop_config.o $(GUI_COMMON_DIR)/sys_service.o
LINK_LDFLAGS_gui6g-sys-service =

# ── GUI-6G Settings model & layout host tests ─────────────────────
GUI_SETTINGS_DIR := $(TEST_BLD)/gui_settings
$(GUI_SETTINGS_DIR)/%.o: $(TESTS_DIR)/user/settings/%.c
	@mkdir -p $(dir $@)
	$(HOST_CC) $(GUI_HOST_CFLAGS) -I$(TESTS_DIR)/user/settings -I$(TESTS_DIR)/user/common -MMD -MP -c $< -o $@

LINK_CFLAGS_gui6g-settings = $(GUI_HOST_CFLAGS) -I$(TESTS_DIR)/user/settings -I$(TESTS_DIR)/user/common
LINK_GROUP_gui6g-settings = $(GUI_SETTINGS_DIR)/settings_cli.o $(GUI_SETTINGS_DIR)/settings_model.o $(GUI_COMMON_DIR)/desktop_config.o $(GUI_COMMON_DIR)/sys_service.o $(GUI_HOST_DIR)/gfx_tokens.o
LINK_LDFLAGS_gui6g-settings = -lm

# ── libinput host objects & unit suite ───────────────────────────
$(GUI_HOST_DIR)/libinput_ps2.o: $(TESTS_DIR)/libinput/src/ps2.c $(TESTS_DIR)/libinput/include/input/ps2.h $(TESTS_DIR)/libinput/include/input/input.h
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
LINK_GROUP_libinput = $(GUI_HOST_DIR)/libinput_ps2.o $(GUI_HOST_DIR)/libinput_mouse.o $(GUI_HOST_DIR)/libinput_device.o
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
