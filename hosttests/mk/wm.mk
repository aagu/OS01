# libwm host objects & unit tests (GUI-5b)

WM_HOST_DIR := $(TEST_BLD)/wm
WM_HOST_CFLAGS := -g -O0 -Wall -Wextra -Wno-unused-parameter -D_GNU_SOURCE -DOS01_HOST_TEST -MMD -MP \
                  -I$(TESTS_DIR)/libwm/include -I$(TESTS_DIR)/libwm/internal

WM_HOST_OBJS := \
    $(WM_HOST_DIR)/wm_proto.o \
    $(WM_HOST_DIR)/wm_client.o \
    $(WM_HOST_DIR)/wm_surface.o

$(WM_HOST_DIR)/%.o: $(TESTS_DIR)/libwm/src/%.c
	@mkdir -p $(WM_HOST_DIR)
	$(HOST_CC) $(WM_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_wm_proto.o: $(TEST_CASES)/test_wm_proto.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(WM_HOST_CFLAGS) -idirafter $(TEST_INC) -c $< -o $@

$(TEST_BLD)/test_wm_proto.elf: $(TEST_BLD)/test_wm_proto.o $(WM_HOST_DIR)/wm_proto.o
	$(HOST_CC) -o $@ $^

$(TEST_BLD)/test_wm_client.o: $(TEST_CASES)/test_wm_client.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(WM_HOST_CFLAGS) -idirafter $(TEST_INC) -c $< -o $@

$(TEST_BLD)/test_wm_client.elf: $(TEST_BLD)/test_wm_client.o $(WM_HOST_OBJS)
	$(HOST_CC) -o $@ $^ -lrt -lpthread
