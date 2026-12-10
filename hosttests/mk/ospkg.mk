# ospkg package manager host tests

OSPKG_SRC_DIR := $(TESTS_DIR)/user/ospkg
OSPKG_MBEDTLS_DIR := $(TESTS_DIR)/thirdpart/mbedtls

OSPKG_HOST_CFLAGS := -std=gnu11 -Wall -Wextra -O2 -DOS01_HOST_TEST \
	-I$(OSPKG_SRC_DIR) \
	-I$(OSPKG_MBEDTLS_DIR)/include \
	-I$(OSPKG_MBEDTLS_DIR)/library \
	-DMBEDTLS_CONFIG_FILE='<ospkg_mbedtls_config.h>'

OSPKG_HOST_OBJS := \
	$(TEST_BLD)/ospkg_util.o \
	$(TEST_BLD)/ospkg_index.o \
	$(TEST_BLD)/ospkg_pkg.o \
	$(TEST_BLD)/ospkg_db.o \
	$(TEST_BLD)/ospkg_txn.o \
	$(TEST_BLD)/ospkg_fetch.o \
	$(TEST_BLD)/ospkg_apply.o \
	$(TEST_BLD)/ospkg_main.o \
	$(TEST_BLD)/ospkg_mbedtls_sha256.o \
	$(TEST_BLD)/ospkg_mbedtls_platform_util.o

$(TEST_BLD)/ospkg_util.o: $(OSPKG_SRC_DIR)/ospkg_util.c $(OSPKG_SRC_DIR)/ospkg.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(OSPKG_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/ospkg_index.o: $(OSPKG_SRC_DIR)/ospkg_index.c $(OSPKG_SRC_DIR)/ospkg.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(OSPKG_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/ospkg_pkg.o: $(OSPKG_SRC_DIR)/ospkg_pkg.c $(OSPKG_SRC_DIR)/ospkg.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(OSPKG_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/ospkg_db.o: $(OSPKG_SRC_DIR)/ospkg_db.c $(OSPKG_SRC_DIR)/ospkg.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(OSPKG_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/ospkg_txn.o: $(OSPKG_SRC_DIR)/ospkg_txn.c $(OSPKG_SRC_DIR)/ospkg.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(OSPKG_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/ospkg_fetch.o: $(OSPKG_SRC_DIR)/ospkg_fetch.c $(OSPKG_SRC_DIR)/ospkg.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(OSPKG_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/ospkg_apply.o: $(OSPKG_SRC_DIR)/ospkg_apply.c $(OSPKG_SRC_DIR)/ospkg.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(OSPKG_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/ospkg_main.o: $(OSPKG_SRC_DIR)/main.c $(OSPKG_SRC_DIR)/ospkg.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(OSPKG_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/ospkg_mbedtls_sha256.o: $(OSPKG_MBEDTLS_DIR)/library/sha256.c $(OSPKG_SRC_DIR)/ospkg_mbedtls_config.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(OSPKG_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/ospkg_mbedtls_platform_util.o: $(OSPKG_MBEDTLS_DIR)/library/platform_util.c $(OSPKG_SRC_DIR)/ospkg_mbedtls_config.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(OSPKG_HOST_CFLAGS) -c $< -o $@

LINK_CFLAGS_ospkg  := $(OSPKG_HOST_CFLAGS)
LINK_GROUP_ospkg   := $(OSPKG_HOST_OBJS)
LINK_LDFLAGS_ospkg :=
