# ospkg package manager host tests

include $(TESTS_DIR)/config/zstd-sources.mk
include $(TESTS_DIR)/config/lz4-sources.mk

OSPKG_SRC_DIR     := $(TESTS_DIR)/user/ospkg
OSPKG_MBEDTLS_DIR := $(TESTS_DIR)/thirdpart/mbedtls
OSPKG_ZSTD_DIR    := $(TESTS_DIR)/thirdpart/zstd/lib
OSPKG_LZ4_DIR     := $(TESTS_DIR)/thirdpart/lz4/lib
OSPKG_TRUST_JSON  := $(TESTS_DIR)/config/ospkg/trust-test.json
OSPKG_TRUST_HEADER := $(TEST_BLD)/ospkg_trust_data.h

OSPKG_HOST_CFLAGS := -std=gnu11 -Wall -Wextra -O2 -DOS01_HOST_TEST \
	-DOSPKG_FIXTURE_DIR='"$(TESTS_DIR)/tools/tests/fixtures/ospkg-v2"' \
	-I$(OSPKG_SRC_DIR) \
	-I$(TEST_BLD) \
	-I$(OSPKG_MBEDTLS_DIR)/include \
	-I$(OSPKG_MBEDTLS_DIR)/library \
	-I$(OSPKG_ZSTD_DIR) \
	-I$(OSPKG_LZ4_DIR) \
	-DMBEDTLS_CONFIG_FILE='<ospkg_mbedtls_config.h>'

OSPKG_HOST_ZSTD_SRCS := $(ZSTD_COMMON_SOURCES) $(ZSTD_COMPRESS_SOURCES) $(ZSTD_DECOMPRESS_SOURCES)
OSPKG_HOST_ZSTD_OBJS := $(patsubst %.c,$(TEST_BLD)/ospkg_zstd/%.o,$(OSPKG_HOST_ZSTD_SRCS))
OSPKG_HOST_LZ4_OBJS  := $(patsubst %.c,$(TEST_BLD)/ospkg_lz4/%.o,$(LZ4_SOURCES))

OSPKG_HOST_MBEDTLS_SRCS := \
	sha256 platform_util bignum bignum_core bignum_mod bignum_mod_raw \
	ecp ecp_curves ecdsa asn1parse asn1write constant_time oid
OSPKG_HOST_MBEDTLS_OBJS := $(patsubst %,$(TEST_BLD)/ospkg_mbedtls_%.o,$(OSPKG_HOST_MBEDTLS_SRCS))

OSPKG_HOST_OBJS := \
	$(TEST_BLD)/ospkg_util.o \
	$(TEST_BLD)/ospkg_index.o \
	$(TEST_BLD)/ospkg_pkg.o \
	$(TEST_BLD)/ospkg_codec.o \
	$(TEST_BLD)/ospkg_db.o \
	$(TEST_BLD)/ospkg_txn.o \
	$(TEST_BLD)/ospkg_fetch.o \
	$(TEST_BLD)/ospkg_verify.o \
	$(TEST_BLD)/ospkg_repo.o \
	$(TEST_BLD)/ospkg_apply.o \
	$(TEST_BLD)/ospkg_main.o \
	$(OSPKG_HOST_MBEDTLS_OBJS) \
	$(OSPKG_HOST_ZSTD_OBJS) \
	$(OSPKG_HOST_LZ4_OBJS)

$(OSPKG_TRUST_HEADER): $(OSPKG_TRUST_JSON) $(TESTS_DIR)/tools/pkg/trust_header.py $(wildcard $(TESTS_DIR)/tools/pkg/signing.py)
	@mkdir -p $(dir $@)
	python3 $(TESTS_DIR)/tools/pkg/trust_header.py --trust $(OSPKG_TRUST_JSON) --output $@

$(TEST_BLD)/ospkg_util.o: $(OSPKG_SRC_DIR)/ospkg_util.c $(OSPKG_SRC_DIR)/ospkg.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(OSPKG_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/ospkg_index.o: $(OSPKG_SRC_DIR)/ospkg_index.c $(OSPKG_SRC_DIR)/ospkg.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(OSPKG_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/ospkg_pkg.o: $(OSPKG_SRC_DIR)/ospkg_pkg.c $(OSPKG_SRC_DIR)/ospkg.h $(OSPKG_SRC_DIR)/ospkg_codec.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(OSPKG_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/ospkg_codec.o: $(OSPKG_SRC_DIR)/ospkg_codec.c $(OSPKG_SRC_DIR)/ospkg_codec.h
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

$(TEST_BLD)/ospkg_verify.o: $(OSPKG_SRC_DIR)/ospkg_verify.c $(OSPKG_SRC_DIR)/ospkg.h $(OSPKG_TRUST_HEADER)
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(OSPKG_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/ospkg_repo.o: $(OSPKG_SRC_DIR)/ospkg_repo.c $(OSPKG_SRC_DIR)/ospkg.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(OSPKG_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/ospkg_apply.o: $(OSPKG_SRC_DIR)/ospkg_apply.c $(OSPKG_SRC_DIR)/ospkg.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(OSPKG_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/ospkg_main.o: $(OSPKG_SRC_DIR)/main.c $(OSPKG_SRC_DIR)/ospkg.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(OSPKG_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/ospkg_mbedtls_%.o: $(OSPKG_MBEDTLS_DIR)/library/%.c $(OSPKG_SRC_DIR)/ospkg_mbedtls_config.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(OSPKG_HOST_CFLAGS) -Wno-unused-parameter -c $< -o $@

$(TEST_BLD)/ospkg_zstd/%.o: $(OSPKG_ZSTD_DIR)/%.c
	@mkdir -p $(dir $@)
	$(HOST_CC) -std=gnu11 -O2 -w -DZSTD_DISABLE_ASM=1 -DZSTD_LEGACY_SUPPORT=0 \
		-I$(OSPKG_ZSTD_DIR) -I$(OSPKG_ZSTD_DIR)/common -c $< -o $@

$(TEST_BLD)/ospkg_lz4/%.o: $(OSPKG_LZ4_DIR)/%.c
	@mkdir -p $(dir $@)
	$(HOST_CC) -std=gnu11 -O2 -w -DXXH_NAMESPACE=LZ4_ \
		-I$(OSPKG_LZ4_DIR) -c $< -o $@

LINK_CFLAGS_ospkg  := $(OSPKG_HOST_CFLAGS)
LINK_GROUP_ospkg   := $(OSPKG_HOST_OBJS)
LINK_LDFLAGS_ospkg :=
