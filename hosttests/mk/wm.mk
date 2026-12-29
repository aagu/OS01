# libwm & compositor host objects & unit tests (GUI-5b / GUI-6B)

WM_HOST_DIR := $(TEST_BLD)/wm
WM_HOST_LZ4_STAGE := $(HOST_PKG_ROOT)/lz4/lz4-host
WM_HOST_CFLAGS := -g -O0 -Wall -Wextra -Wno-unused-parameter -D_GNU_SOURCE -DOS01_HOST_TEST -MMD -MP \
                  -I$(TESTS_DIR)/libwm/include -I$(TESTS_DIR)/libwm/internal \
                  -I$(WM_HOST_LZ4_STAGE)/usr/include

WM_HOST_OBJS := \
    $(WM_HOST_DIR)/wm_proto.o \
    $(WM_HOST_DIR)/wm_proto_common_gen.o \
    $(WM_HOST_DIR)/wm_proto_client_gen.o \
    $(WM_HOST_DIR)/wm_lz4.o \
    $(WM_HOST_DIR)/wm_client.o \
    $(WM_HOST_DIR)/wm_surface.o

$(WM_HOST_DIR)/wm_lz4.o: $(TESTS_DIR)/libwm/src/wm_lz4.c | $(HOST_PKG_STAMP_DIR)/lz4.stamp
	@mkdir -p $(WM_HOST_DIR)
	$(HOST_CC) $(WM_HOST_CFLAGS) -fvisibility=hidden -Wno-unused-function -c $< -o $@

$(WM_HOST_DIR)/%.o: $(TESTS_DIR)/libwm/src/%.c
	@mkdir -p $(WM_HOST_DIR)
	$(HOST_CC) $(WM_HOST_CFLAGS) -c $< -o $@

$(WM_HOST_DIR)/wm_proto_server_gen.o: $(TESTS_DIR)/libwm/server/wm_proto_server_gen.c
	@mkdir -p $(WM_HOST_DIR)
	$(HOST_CC) $(WM_HOST_CFLAGS) -c $< -o $@

WM_COMP_CFLAGS := $(WM_HOST_CFLAGS) -I$(TESTS_DIR)/user/wm -I$(TESTS_DIR)/user/wm_wallpaper -I$(TESTS_DIR)/libgfx -idirafter $(TESTS_DIR)/kernel/include -idirafter $(TESTS_DIR)/shared/include

$(WM_HOST_DIR)/wm_rect.o: $(TESTS_DIR)/user/wm/wm_rect.c
	@mkdir -p $(WM_HOST_DIR)
	$(HOST_CC) $(WM_COMP_CFLAGS) -c $< -o $@

$(WM_HOST_DIR)/wm_scene.o: $(TESTS_DIR)/user/wm/wm_scene.c
	@mkdir -p $(WM_HOST_DIR)
	$(HOST_CC) $(WM_COMP_CFLAGS) -c $< -o $@

$(WM_HOST_DIR)/wm_server.o: $(TESTS_DIR)/user/wm/wm_server.c
	@mkdir -p $(WM_HOST_DIR)
	$(HOST_CC) $(WM_COMP_CFLAGS) -c $< -o $@

$(WM_HOST_DIR)/wm_control.o: $(TESTS_DIR)/user/wm/wm_control.c $(TESTS_DIR)/user/wm/wm_control.h
	@mkdir -p $(WM_HOST_DIR)
	$(HOST_CC) $(WM_COMP_CFLAGS) -idirafter $(TESTS_DIR)/kernel/include -c $< -o $@

$(WM_HOST_DIR)/wm_wallpaper.o: $(TESTS_DIR)/user/wm_wallpaper/wm_wallpaper.c $(TESTS_DIR)/user/wm_wallpaper/wm_wallpaper.h
	@mkdir -p $(WM_HOST_DIR)
	$(HOST_CC) $(WM_COMP_CFLAGS) -c $< -o $@

WM_RENDER_CFLAGS := $(GFX_CLIENT_PROD_CFLAGS) -Wall -Wextra -Wno-unused-parameter -D_GNU_SOURCE -DOS01_HOST_TEST -MMD -MP \
                     -I$(TESTS_DIR)/libwm/include -I$(TESTS_DIR)/libwm/internal \
                     -I$(TESTS_DIR)/user/wm -I$(TESTS_DIR)/libgui/include

$(WM_HOST_DIR)/wm_render.o: $(TESTS_DIR)/user/wm/wm_render.c $(TESTS_DIR)/user/wm/wm_render.h
	@mkdir -p $(WM_HOST_DIR)
	$(HOST_CC) $(WM_RENDER_CFLAGS) -c $< -o $@

$(WM_HOST_DIR)/wm_render_fixture.o: $(TEST_CASES)/wm_render_fixture.c
	@mkdir -p $(WM_HOST_DIR)
	$(HOST_CC) $(WM_RENDER_CFLAGS) -idirafter $(TEST_INC) -c $< -o $@

# Self-contained libgfx M3 host objects for WM SSD rendering (keeps wm.mk independent of gui.mk)
WM_GFX_M3_OBJS := \
    $(WM_HOST_DIR)/gfx_tokens.o \
    $(WM_HOST_DIR)/gfx_simd.o \
    $(WM_HOST_DIR)/gfx_m3_primitives.o \
    $(WM_HOST_DIR)/gfx_m3_shadow.o \
    $(WM_HOST_DIR)/gfx_m3_bridge.o \
    $(WM_HOST_DIR)/gfx_icon.o \
    $(WM_HOST_DIR)/gfx_font.o \
    $(WM_HOST_DIR)/gfx_ttf_ft.o \
    $(WM_HOST_DIR)/gfx_cjk_font.o \
    $(HOST_FREETYPE_LIB)

$(WM_HOST_DIR)/gfx_ttf_ft.o: $(TESTS_DIR)/libgfx/gfx_ttf_ft.c $(TESTS_DIR)/libgfx/gfx_ttf_backend.h $(TESTS_DIR)/libgfx/gfx_font.h $(HOST_FREETYPE_STAMP)
	@mkdir -p $(WM_HOST_DIR)
	@test -d "$(HOST_FREETYPE_INC)" || { echo "ERROR: missing FreeType host headers at $(HOST_FREETYPE_INC)" >&2; exit 1; }
	$(HOST_CC) $(GFX_CLIENT_PROD_CFLAGS) -I$(HOST_FREETYPE_INC) -MMD -MP -c $< -o $@

$(WM_HOST_DIR)/gfx_%.o: $(TESTS_DIR)/libgfx/gfx_%.c $(TESTS_DIR)/libgfx/gfx_simd.h
	@mkdir -p $(WM_HOST_DIR)
	$(HOST_CC) $(GFX_CLIENT_PROD_CFLAGS) -DOS01_HOST_FONT_DIR=\"$(TESTS_DIR)/assets/fonts\" -MMD -MP -c $< -o $@

# test_wm_suite — generated via link: metadata (see mk/generated/test-link-rules.mk)
LINK_CFLAGS_wm-suite = $(WM_COMP_CFLAGS) -DOS01_SOURCE_ROOT=\"$(TESTS_DIR)\" -idirafter $(TEST_INC) -idirafter $(TESTS_DIR)/kernel/include
LINK_GROUP_wm-suite = $(WM_HOST_DIR)/wm_rect.o $(WM_HOST_DIR)/wm_scene.o $(WM_HOST_DIR)/wm_server.o $(WM_HOST_DIR)/wm_control.o $(WM_HOST_DIR)/wm_proto_server_gen.o $(WM_HOST_DIR)/wm_render.o $(WM_HOST_DIR)/wm_render_fixture.o $(WM_HOST_DIR)/wm_wallpaper.o $(WM_HOST_OBJS) $(WM_GFX_M3_OBJS) $(TEST_BLD)/libgfx_gfx_production.o $(TEST_BLD)/libgfx_line_production.o $(TEST_BLD)/libgfx_sprite_production.o
LINK_LDFLAGS_wm-suite = -lrt -lpthread -lm -Wl,--wrap=gfx_sprite_blit

# test_wm_theme_broadcast — GUI-7A theme broadcast & SSD style host test
LINK_CFLAGS_wm-theme-broadcast = $(WM_COMP_CFLAGS) -idirafter $(TEST_INC) -idirafter $(TESTS_DIR)/kernel/include
LINK_GROUP_wm-theme-broadcast = $(WM_HOST_DIR)/wm_rect.o $(WM_HOST_DIR)/wm_scene.o $(WM_HOST_DIR)/wm_server.o $(WM_HOST_DIR)/wm_proto_server_gen.o $(WM_HOST_DIR)/wm_wallpaper.o $(WM_HOST_OBJS)
LINK_LDFLAGS_wm-theme-broadcast = -lrt -lpthread

WM_VIEWER_CFLAGS := $(WM_HOST_CFLAGS) -I$(TESTS_DIR)/tools/wm-viewer

$(WM_HOST_DIR)/wm_viewer_core.o: $(TESTS_DIR)/tools/wm-viewer/wm_viewer_core.c $(TESTS_DIR)/tools/wm-viewer/wm_viewer_core.h
	@mkdir -p $(WM_HOST_DIR)
	$(HOST_CC) $(WM_VIEWER_CFLAGS) -c $< -o $@

$(WM_HOST_DIR)/wm_viewer_chrome.o: $(TESTS_DIR)/tools/wm-viewer/wm_viewer_chrome.c $(TESTS_DIR)/tools/wm-viewer/wm_viewer_chrome.h
	@mkdir -p $(WM_HOST_DIR)
	$(HOST_CC) $(WM_VIEWER_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_wm_tcp.o: $(TEST_CASES)/test_wm_tcp.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(WM_COMP_CFLAGS) -I$(TESTS_DIR)/tools/wm-viewer -idirafter $(TEST_INC) -c $< -o $@

$(TEST_BLD)/test_wm_tcp.elf: $(TEST_BLD)/test_wm_tcp.o $(WM_HOST_DIR)/wm_viewer_core.o $(WM_HOST_DIR)/wm_viewer_chrome.o $(WM_HOST_DIR)/wm_rect.o $(WM_HOST_DIR)/wm_scene.o $(WM_HOST_DIR)/wm_server.o $(WM_HOST_DIR)/wm_proto_server_gen.o $(WM_HOST_DIR)/wm_wallpaper.o $(WM_HOST_OBJS)
	$(HOST_CC) -o $@ $^ -lrt -lpthread

# setscale CLI host unit test (HiDPI scaling)
$(TEST_BLD)/setscale_cli.o: $(TESTS_DIR)/user/setscale/setscale.c \
		$(TESTS_DIR)/libwm/include/wm/wm.h \
		$(TESTS_DIR)/libwm/include/wm/wm_scale.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) -D_GNU_SOURCE -DSETSCALE_NO_MAIN -I$(TESTS_DIR)/libwm/include -c $< -o $@

$(TEST_BLD)/test_setscale.o: $(TEST_CASES)/test_setscale.c \
		$(TESTS_DIR)/libwm/include/wm/wm_scale.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) -D_GNU_SOURCE -I$(TEST_INC) -I$(TESTS_DIR)/libwm/include -c $< -o $@

$(TEST_BLD)/test_setscale.elf: $(TEST_BLD)/test_setscale.o \
		$(TEST_BLD)/setscale_cli.o \
		$(WM_HOST_OBJS)
	$(HOST_CC) -pthread -o $@ $^
