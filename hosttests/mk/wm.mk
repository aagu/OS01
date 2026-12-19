# libwm host objects & unit tests (GUI-5b)

WM_HOST_DIR := $(TEST_BLD)/wm
WM_HOST_LZ4_STAGE := $(HOST_PKG_ROOT)/lz4/lz4-host
WM_HOST_CFLAGS := -g -O0 -Wall -Wextra -Wno-unused-parameter -D_GNU_SOURCE -DOS01_HOST_TEST -MMD -MP \
                  -I$(TESTS_DIR)/libwm/include -I$(TESTS_DIR)/libwm/internal \
                  -I$(WM_HOST_LZ4_STAGE)/usr/include

WM_HOST_OBJS := \
    $(WM_HOST_DIR)/wm_proto.o \
    $(WM_HOST_DIR)/wm_lz4.o \
    $(WM_HOST_DIR)/wm_client.o \
    $(WM_HOST_DIR)/wm_surface.o

$(WM_HOST_DIR)/wm_lz4.o: $(TESTS_DIR)/libwm/src/wm_lz4.c $(WM_HOST_LZ4_STAGE)/usr/include/lz4/lz4.c | $(HOST_PKG_STAMP_DIR)/lz4.stamp
	@mkdir -p $(WM_HOST_DIR)
	$(HOST_CC) $(WM_HOST_CFLAGS) -fvisibility=hidden -Wno-unused-function -c $< -o $@

$(WM_HOST_DIR)/%.o: $(TESTS_DIR)/libwm/src/%.c
	@mkdir -p $(WM_HOST_DIR)
	$(HOST_CC) $(WM_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_wm_proto.o: $(TEST_CASES)/test_wm_proto.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(WM_HOST_CFLAGS) -idirafter $(TEST_INC) -c $< -o $@

$(TEST_BLD)/test_wm_proto.elf: $(TEST_BLD)/test_wm_proto.o $(WM_HOST_DIR)/wm_proto.o $(WM_HOST_DIR)/wm_lz4.o
	$(HOST_CC) -o $@ $^

$(TEST_BLD)/test_wm_client.o: $(TEST_CASES)/test_wm_client.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(WM_HOST_CFLAGS) -idirafter $(TEST_INC) -c $< -o $@

$(TEST_BLD)/test_wm_client.elf: $(TEST_BLD)/test_wm_client.o $(WM_HOST_OBJS)
	$(HOST_CC) -o $@ $^ -lrt -lpthread

WM_COMP_CFLAGS := $(WM_HOST_CFLAGS) -I$(TESTS_DIR)/user/wm

$(WM_HOST_DIR)/wm_rect.o: $(TESTS_DIR)/user/wm/wm_rect.c
	@mkdir -p $(WM_HOST_DIR)
	$(HOST_CC) $(WM_COMP_CFLAGS) -c $< -o $@

$(WM_HOST_DIR)/wm_scene.o: $(TESTS_DIR)/user/wm/wm_scene.c
	@mkdir -p $(WM_HOST_DIR)
	$(HOST_CC) $(WM_COMP_CFLAGS) -c $< -o $@

$(WM_HOST_DIR)/wm_server.o: $(TESTS_DIR)/user/wm/wm_server.c
	@mkdir -p $(WM_HOST_DIR)
	$(HOST_CC) $(WM_COMP_CFLAGS) -c $< -o $@

$(WM_HOST_DIR)/wm_wallpaper.o: $(TESTS_DIR)/user/wm/wm_wallpaper.c $(TESTS_DIR)/user/wm/wm_wallpaper.h
	@mkdir -p $(WM_HOST_DIR)
	$(HOST_CC) $(WM_COMP_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_wm_compositor.o: $(TEST_CASES)/test_wm_compositor.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(WM_COMP_CFLAGS) -DOS01_SOURCE_ROOT=\"$(TESTS_DIR)\" -idirafter $(TEST_INC) -c $< -o $@

$(TEST_BLD)/test_wm_compositor.elf: $(TEST_BLD)/test_wm_compositor.o $(WM_HOST_DIR)/wm_rect.o $(WM_HOST_DIR)/wm_scene.o $(WM_HOST_DIR)/wm_server.o $(WM_HOST_DIR)/wm_wallpaper.o $(WM_HOST_OBJS)
	$(HOST_CC) -o $@ $^ -lrt -lpthread

WM_VIEWER_CFLAGS := $(WM_HOST_CFLAGS) -I$(TESTS_DIR)/tools/wm-viewer

$(WM_HOST_DIR)/wm_viewer_core.o: $(TESTS_DIR)/tools/wm-viewer/wm_viewer_core.c $(TESTS_DIR)/tools/wm-viewer/wm_viewer_core.h
	@mkdir -p $(WM_HOST_DIR)
	$(HOST_CC) $(WM_VIEWER_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_wm_tcp.o: $(TEST_CASES)/test_wm_tcp.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(WM_COMP_CFLAGS) -I$(TESTS_DIR)/tools/wm-viewer -idirafter $(TEST_INC) -c $< -o $@

$(TEST_BLD)/test_wm_tcp.elf: $(TEST_BLD)/test_wm_tcp.o $(WM_HOST_DIR)/wm_viewer_core.o $(WM_HOST_DIR)/wm_rect.o $(WM_HOST_DIR)/wm_scene.o $(WM_HOST_DIR)/wm_server.o $(WM_HOST_DIR)/wm_wallpaper.o $(WM_HOST_OBJS)
	$(HOST_CC) -o $@ $^ -lrt -lpthread
