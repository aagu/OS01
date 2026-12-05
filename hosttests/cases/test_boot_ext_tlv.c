/* @os01-test
 * id: test_boot_ext_tlv
 * layer: host
 * subsystem: boot
 * timing: strict
 * tier: pr
 * link: boot-ext-tlv
 * scenarios: [boot.ext.tlv_primitives]
 */
#include "test_framework.h"
#include <core/boot_ext.h>
#include <stdint.h>
#include <string.h>

static void test_empty_and_alignment_rejected(void)
{
    _Alignas(8) uint8_t buf[64];
    memset(buf, 0, sizeof(buf));

    assert_false(boot_ext_validate_stream(NULL, 16u));
    assert_false(boot_ext_validate_stream(buf, 0u));
    assert_false(boot_ext_validate_stream(buf, 8u));
    assert_false(boot_ext_validate_stream(buf, 20u));
    assert_false(boot_ext_validate_stream(buf + 4, 16u));
    assert_false(boot_ext_validate_stream(buf, BOOT_EXT_MAX_SIZE + 8u));
}

static void test_append_iterate_find_and_padding_zero(void)
{
    _Alignas(8) uint8_t buf[256];
    uint32_t size = 0u;
    const uint8_t p1[3] = { 0x11u, 0x22u, 0x33u };
    const uint64_t p2 = UINT64_C(0x1122334455667788);
    const uint8_t p3[5] = { 0xaau, 0xbbu, 0xccu, 0xddu, 0xeeu };
    const uint32_t t_a = BOOT_EXT_TYPE(BOOT_EXT_NS_AARCH64, 1u);
    const uint32_t t_b = BOOT_EXT_TYPE(BOOT_EXT_NS_COMMON, 2u);

    memset(buf, 0xcc, sizeof(buf));

    assert_eq(BOOT_EXT_OK,
              boot_ext_append_raw(buf, sizeof(buf), &size, t_a, 1u, 0u,
                                  p1, sizeof(p1)));
    assert_eq(24u, size);
    for (uint32_t i = 16u + 3u; i < 24u; i++)
        assert_eq(0u, buf[i]);

    assert_eq(BOOT_EXT_OK,
              boot_ext_append_raw(buf, sizeof(buf), &size, t_b, 2u,
                                  BOOT_EXT_FLAG_REQUIRED, &p2, sizeof(p2)));
    assert_eq(48u, size);

    assert_eq(BOOT_EXT_OK,
              boot_ext_append_raw(buf, sizeof(buf), &size, t_a, 3u, 0u,
                                  p3, sizeof(p3)));
    assert_eq(72u, size);
    for (uint32_t i = 48u + 16u + 5u; i < 72u; i++)
        assert_eq(0u, buf[i]);

    assert_true(boot_ext_validate_stream(buf, size));
    assert_eq(2u, boot_ext_count(buf, size, t_a));
    assert_eq(1u, boot_ext_count(buf, size, t_b));
    assert_eq(0u, boot_ext_count(buf, size, BOOT_EXT_TYPE(BOOT_EXT_NS_X86_64, 9u)));

    const struct boot_ext_header *h0 = boot_ext_find(buf, size, t_a, 0u);
    const struct boot_ext_header *h1 = boot_ext_find(buf, size, t_a, 1u);
    const struct boot_ext_header *h2 = boot_ext_find(buf, size, t_a, 2u);
    assert_true(h0 != NULL && h1 != NULL && h2 == NULL);
    assert_eq(1u, h0->rev);
    assert_eq(24u, h0->size);
    assert_eq(3u, h1->rev);
    assert_eq(24u, h1->size);

    const struct boot_ext_header *hb = boot_ext_find(buf, size, t_b, 0u);
    assert_true(hb != NULL);
    assert_eq(BOOT_EXT_FLAG_REQUIRED, hb->flags);
    assert_eq(2u, hb->rev);

    const struct boot_ext_header *cur = boot_ext_next(buf, size, NULL);
    assert_true(cur == h0);
    cur = boot_ext_next(buf, size, cur);
    assert_true(cur == hb);
    cur = boot_ext_next(buf, size, cur);
    assert_true(cur == h1);
    cur = boot_ext_next(buf, size, cur);
    assert_true(cur == NULL);
}

static void test_malformed_stream_and_limits(void)
{
    _Alignas(8) uint8_t buf[2048];
    uint32_t size = 0u;
    const uint32_t t = BOOT_EXT_TYPE(BOOT_EXT_NS_AARCH64, 5u);

    memset(buf, 0, sizeof(buf));

    assert_eq(BOOT_EXT_ERR_INVALID,
              boot_ext_append_raw(buf, sizeof(buf), &size, 0u, 1u, 0u, NULL, 0u));
    assert_eq(BOOT_EXT_ERR_INVALID,
              boot_ext_append_raw(buf, sizeof(buf), &size, t, 1u, 0x2u, NULL, 0u));
    assert_eq(BOOT_EXT_ERR_INVALID,
              boot_ext_append_raw(buf, sizeof(buf), &size, t, 1u, 0u, NULL, 4u));

    assert_eq(BOOT_EXT_ERR_NOSPC,
              boot_ext_append_raw(buf, sizeof(buf), &size, t, 1u, 0u, buf,
                                  UINT32_MAX));
    assert_eq(BOOT_EXT_ERR_NOSPC,
              boot_ext_append_raw(buf, sizeof(buf), &size, t, 1u, 0u, buf,
                                  BOOT_EXT_MAX_SIZE));
    assert_eq(BOOT_EXT_ERR_NOSPC,
              boot_ext_append_raw(buf, 16u, &size, t, 1u, 0u, buf, 8u));

    size = 0u;
    for (uint32_t i = 0u; i < BOOT_EXT_MAX_RECORDS; i++) {
        assert_eq(BOOT_EXT_OK,
                  boot_ext_append_raw(buf, sizeof(buf), &size, t, 1u, 0u,
                                      NULL, 0u));
    }
    assert_true(boot_ext_validate_stream(buf, size));
    assert_eq(BOOT_EXT_ERR_LIMIT,
              boot_ext_append_raw(buf, sizeof(buf), &size, t, 1u, 0u, NULL, 0u));

    struct boot_ext_header *hdr = (struct boot_ext_header *)(void *)buf;
    hdr->reserved = 1u;
    assert_false(boot_ext_validate_stream(buf, size));
    assert_true(boot_ext_find(buf, size, t, 0u) == NULL);
    hdr->reserved = 0u;

    hdr->flags = 0x4u;
    assert_false(boot_ext_validate_stream(buf, size));
    hdr->flags = 0u;

    hdr->size = 8u;
    assert_false(boot_ext_validate_stream(buf, size));
    hdr->size = 20u;
    assert_false(boot_ext_validate_stream(buf, size));
    hdr->size = size + 8u;
    assert_false(boot_ext_validate_stream(buf, size));
    hdr->size = 16u;

    hdr->type = 0u;
    assert_false(boot_ext_validate_stream(buf, size));
    hdr->type = t;

    assert_true(boot_ext_validate_stream(buf, size));
    assert_false(boot_ext_validate_stream(buf, size + 8u));
}

TEST_LIST_BEGIN
    TEST_ENTRY(test_empty_and_alignment_rejected),
    TEST_ENTRY(test_append_iterate_find_and_padding_zero),
    TEST_ENTRY(test_malformed_stream_and_limits),
TEST_LIST_END

int main(void)
{
    RUN_ALL_TESTS();
    return (__test_stats.failed == 0) ? 0 : 1;
}
