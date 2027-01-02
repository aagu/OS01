# ospkg package manager host tests
# Host outputs are linked from the materialized external packages; target
# outputs are never accepted here (see lock domain and materialize checks).

OSPKG_SRC_DIR     := $(TESTS_DIR)/user/ospkg
OSPKG_TRUST_JSON  := $(TESTS_DIR)/config/ospkg/trust-test.json
OSPKG_TRUST_HEADER := $(TEST_BLD)/ospkg_trust_data.h

OSPKG_HOST_MBEDTLS := $(HOST_PKG_ROOT)/mbedtls/mbedtls-host
OSPKG_HOST_ZSTD    := $(HOST_PKG_ROOT)/zstd/zstd-host
OSPKG_HOST_LZ4     := $(HOST_PKG_ROOT)/lz4/lz4-host
OSPKG_HOST_MBEDTLS_LIB := $(OSPKG_HOST_MBEDTLS)/usr/lib/libmbedtls.a
OSPKG_HOST_ZSTD_LIB    := $(OSPKG_HOST_ZSTD)/usr/lib/libzstd.a
OSPKG_HOST_LZ4_LIB     := $(OSPKG_HOST_LZ4)/usr/lib/liblz4.a
OSPKG_HOST_PKG_STAMPS := $(HOST_PKG_STAMP_DIR)/mbedtls.stamp $(HOST_PKG_STAMP_DIR)/zstd.stamp $(HOST_PKG_STAMP_DIR)/lz4.stamp

$(OSPKG_HOST_MBEDTLS_LIB) $(OSPKG_HOST_ZSTD_LIB) $(OSPKG_HOST_LZ4_LIB): $(OSPKG_HOST_PKG_STAMPS)
	@test -f $@ || { echo "ERROR: missing materialized host library $@" >&2; exit 1; }

OSPKG_HOST_CFLAGS := -std=gnu11 -Wall -Wextra -O2 -DOS01_HOST_TEST \
	-DOSPKG_FIXTURE_DIR='"$(TESTS_DIR)/tools/tests/fixtures/ospkg-v2"' \
	-I$(OSPKG_SRC_DIR) \
	-I$(TEST_BLD) \
	-I$(OSPKG_HOST_MBEDTLS)/usr/include \
	-I$(OSPKG_HOST_ZSTD)/usr/include \
	-I$(OSPKG_HOST_LZ4)/usr/include \
	-DMBEDTLS_USER_CONFIG_FILE='<mbedtls/os01_mbedtls_config.h>'

OSPKG_HOST_OBJS := \
	$(TEST_BLD)/ospkg_util.o \
	$(TEST_BLD)/ospkg_progress.o \
	$(TEST_BLD)/ospkg_index.o \
	$(TEST_BLD)/ospkg_pkg.o \
	$(TEST_BLD)/ospkg_codec.o \
	$(TEST_BLD)/ospkg_db.o \
	$(TEST_BLD)/ospkg_txn.o \
	$(TEST_BLD)/ospkg_fetch.o \
	$(TEST_BLD)/common_time_sync.o \
	$(TEST_BLD)/ospkg_time.o \
	$(TEST_BLD)/ospkg_verify.o \
	$(TEST_BLD)/ospkg_repo.o \
	$(TEST_BLD)/ospkg_apply.o \
	$(TEST_BLD)/ospkg_main.o

$(OSPKG_TRUST_HEADER): $(OSPKG_TRUST_JSON) $(TESTS_DIR)/tools/pkg/trust_header.py $(wildcard $(TESTS_DIR)/tools/pkg/signing.py)
	@mkdir -p $(dir $@)
	python3 $(TESTS_DIR)/tools/pkg/trust_header.py --trust $(OSPKG_TRUST_JSON) --output $@

$(TEST_BLD)/ospkg_util.o: $(OSPKG_SRC_DIR)/ospkg_util.c $(OSPKG_SRC_DIR)/ospkg.h | $(OSPKG_HOST_PKG_STAMPS)
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(OSPKG_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/ospkg_progress.o: $(OSPKG_SRC_DIR)/ospkg_progress.c $(OSPKG_SRC_DIR)/ospkg.h | $(OSPKG_HOST_PKG_STAMPS)
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(OSPKG_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/ospkg_index.o: $(OSPKG_SRC_DIR)/ospkg_index.c $(OSPKG_SRC_DIR)/ospkg.h | $(OSPKG_HOST_PKG_STAMPS)
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(OSPKG_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/ospkg_pkg.o: $(OSPKG_SRC_DIR)/ospkg_pkg.c $(OSPKG_SRC_DIR)/ospkg.h $(OSPKG_SRC_DIR)/ospkg_codec.h | $(OSPKG_HOST_PKG_STAMPS)
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(OSPKG_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/ospkg_codec.o: $(OSPKG_SRC_DIR)/ospkg_codec.c $(OSPKG_SRC_DIR)/ospkg_codec.h | $(OSPKG_HOST_PKG_STAMPS)
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(OSPKG_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/ospkg_db.o: $(OSPKG_SRC_DIR)/ospkg_db.c $(OSPKG_SRC_DIR)/ospkg.h | $(OSPKG_HOST_PKG_STAMPS)
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(OSPKG_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/ospkg_txn.o: $(OSPKG_SRC_DIR)/ospkg_txn.c $(OSPKG_SRC_DIR)/ospkg.h | $(OSPKG_HOST_PKG_STAMPS)
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(OSPKG_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/ospkg_fetch.o: $(OSPKG_SRC_DIR)/ospkg_fetch.c $(OSPKG_SRC_DIR)/ospkg.h | $(OSPKG_HOST_PKG_STAMPS)
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(OSPKG_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/common_time_sync.o: $(TESTS_DIR)/user/common/time_sync.c $(TESTS_DIR)/user/common/time_sync.h | $(OSPKG_HOST_PKG_STAMPS)
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(OSPKG_HOST_CFLAGS) -I$(TESTS_DIR)/user/common -c $< -o $@

$(TEST_BLD)/ospkg_time.o: $(OSPKG_SRC_DIR)/ospkg_time.c $(OSPKG_SRC_DIR)/ospkg.h $(TESTS_DIR)/user/common/time_sync.h | $(OSPKG_HOST_PKG_STAMPS)
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(OSPKG_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/ospkg_verify.o: $(OSPKG_SRC_DIR)/ospkg_verify.c $(OSPKG_SRC_DIR)/ospkg.h $(OSPKG_TRUST_HEADER) | $(OSPKG_HOST_PKG_STAMPS)
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(OSPKG_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/ospkg_repo.o: $(OSPKG_SRC_DIR)/ospkg_repo.c $(OSPKG_SRC_DIR)/ospkg.h | $(OSPKG_HOST_PKG_STAMPS)
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(OSPKG_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/ospkg_apply.o: $(OSPKG_SRC_DIR)/ospkg_apply.c $(OSPKG_SRC_DIR)/ospkg.h | $(OSPKG_HOST_PKG_STAMPS)
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(OSPKG_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/ospkg_main.o: $(OSPKG_SRC_DIR)/main.c $(OSPKG_SRC_DIR)/ospkg.h | $(OSPKG_HOST_PKG_STAMPS)
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(OSPKG_HOST_CFLAGS) -c $< -o $@

LINK_CFLAGS_ospkg  := $(OSPKG_HOST_CFLAGS)
LINK_GROUP_ospkg   := $(OSPKG_HOST_OBJS) $(OSPKG_HOST_MBEDTLS_LIB) $(OSPKG_HOST_ZSTD_LIB) $(OSPKG_HOST_LZ4_LIB)
LINK_LDFLAGS_ospkg := -lpthread
