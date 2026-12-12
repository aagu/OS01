# fand user-space thermal fan control daemon host tests

FAND_SRC_DIR := $(TESTS_DIR)/user/fand

FAND_HOST_CFLAGS := -std=gnu11 -Wall -Wextra -O2 -DOS01_HOST_TEST \
	-I$(FAND_SRC_DIR) \
	$(FRAMEWORK_INC)

$(TEST_BLD)/fand_curve_host.o: $(FAND_SRC_DIR)/fand_curve.c $(FAND_SRC_DIR)/fand_curve.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(FAND_HOST_CFLAGS) -c $< -o $@

LINK_CFLAGS_fand-curve = $(FAND_HOST_CFLAGS)
LINK_GROUP_fand-curve := $(TEST_BLD)/fand_curve_host.o
