/* @os01-test
 * id: test_boot_devpath
 * layer: host
 * subsystem: boot
 * timing: strict
 * tier: nightly
 * link: boot-devpath
 * scenarios: [boot.uefi.devpath]
 */
#include "test_framework.h"
#include <core/bootinfo.h>
#include <arch/aarch64/q8b_usb_profile.h>
#include <arch/aarch64/q8b_sdhci_profile.h>
#include "../../boot/uefi/boot_device.h"
#include <stdint.h>
#include <string.h>

static void write_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
}

static void write_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static void write_le64(uint8_t *p, uint64_t v)
{
    for (int i = 0; i < 8; i++)
        p[i] = (uint8_t)((v >> (8 * i)) & 0xffu);
}

static void fill_hd_node(uint8_t *p, uint32_t part_num, uint64_t start,
                         uint64_t size, const uint8_t guid[16],
                         uint8_t mbr_type, uint8_t sig_type)
{
    p[0] = 0x04;
    p[1] = 0x01;
    write_le16(p + 2, 42);
    write_le32(p + 4, part_num);
    write_le64(p + 8, start);
    write_le64(p + 16, size);
    memcpy(p + 24, guid, 16);
    p[40] = mbr_type;
    p[41] = sig_type;
}

static void fill_end_entire(uint8_t *p)
{
    p[0] = 0x7f;
    p[1] = 0xff;
    p[2] = 0x04;
    p[3] = 0x00;
}

static const uint8_t k_test_guid[16] = {
    0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88,
    0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff, 0x01
};

static void assert_rejects_untouched(const uint8_t *dp, size_t len)
{
    struct boot_device_info out;
    struct boot_device_info expected;

    memset(&out, 0xa5, sizeof(out));
    memset(&expected, 0xa5, sizeof(expected));

    assert_true(os01_bootdev_from_devpath(dp, len, &out) != 0);
    assert_true(memcmp(&out, &expected, sizeof(out)) == 0);
}

static void test_boot_devpath_wire_unaligned(void)
{
    uint8_t raw[1 + 6 + 42 + 4];
    uint8_t *dp = raw + 1; /* intentionally unaligned */
    struct boot_device_info out;

    /* Preceding dummy Messaging node (type 03, sub 05, len 6) */
    dp[0] = 0x03;
    dp[1] = 0x05;
    dp[2] = 0x06;
    dp[3] = 0x00;
    dp[4] = 0x01;
    dp[5] = 0x00;

    fill_hd_node(dp + 6, 3u, UINT64_C(0x123456789), UINT64_C(0x23456789),
                 k_test_guid, 0x02, 0x02);
    fill_end_entire(dp + 6 + 42);

    memset(&out, 0, sizeof(out));
    assert_eq(0, os01_bootdev_from_devpath(dp, 6 + 42 + 4, &out));
    assert_true(memcmp(out.partition_guid, k_test_guid, 16) == 0);
    assert_eq(3u, out.partition_number);
    assert_eq(UINT64_C(0x123456789), out.partition_start_lba);
    assert_eq(UINT64_C(0x23456789), out.partition_size_lba);
    assert_eq(2u, out.signature_type);
}

static void test_boot_devpath_bare_hd(void)
{
    uint8_t dp[42 + 4];
    struct boot_device_info out;

    fill_hd_node(dp, 1u, 2048u, 131072u, k_test_guid, 0x02, 0x02);
    fill_end_entire(dp + 42);

    memset(&out, 0, sizeof(out));
    assert_eq(0, os01_bootdev_from_devpath(dp, sizeof(dp), &out));
    assert_true(memcmp(out.partition_guid, k_test_guid, 16) == 0);
    assert_eq(1u, out.partition_number);
    assert_eq(2048u, out.partition_start_lba);
    assert_eq(131072u, out.partition_size_lba);
    assert_eq(2u, out.signature_type);
}

static void test_boot_devpath_rejections(void)
{
    uint8_t dp[128];
    uint8_t zero_guid[16];
    struct boot_device_info out;

    memset(zero_guid, 0, sizeof(zero_guid));

    /* NULL / zero length */
    memset(&out, 0xa5, sizeof(out));
    assert_true(os01_bootdev_from_devpath(NULL, 46, &out) != 0);
    assert_true(os01_bootdev_from_devpath(dp, 46, NULL) != 0);
    assert_rejects_untouched(dp, 0);
    assert_rejects_untouched(dp, 3);

    /* Type 03 masquerading as HD */
    fill_hd_node(dp, 1u, 2048u, 4096u, k_test_guid, 0x02, 0x02);
    dp[0] = 0x03;
    fill_end_entire(dp + 42);
    assert_rejects_untouched(dp, 46);

    /* MBR type != 0x02 */
    fill_hd_node(dp, 1u, 2048u, 4096u, k_test_guid, 0x01, 0x02);
    fill_end_entire(dp + 42);
    assert_rejects_untouched(dp, 46);

    /* Signature type != 0x02 */
    fill_hd_node(dp, 1u, 2048u, 4096u, k_test_guid, 0x02, 0x01);
    fill_end_entire(dp + 42);
    assert_rejects_untouched(dp, 46);

    /* Zero GUID */
    fill_hd_node(dp, 1u, 2048u, 4096u, zero_guid, 0x02, 0x02);
    fill_end_entire(dp + 42);
    assert_rejects_untouched(dp, 46);

    /* Zero partition number */
    fill_hd_node(dp, 0u, 2048u, 4096u, k_test_guid, 0x02, 0x02);
    fill_end_entire(dp + 42);
    assert_rejects_untouched(dp, 46);

    /* Zero partition size */
    fill_hd_node(dp, 1u, 2048u, 0u, k_test_guid, 0x02, 0x02);
    fill_end_entire(dp + 42);
    assert_rejects_untouched(dp, 46);

    /* Undersized HD node (len = 41) */
    fill_hd_node(dp, 1u, 2048u, 4096u, k_test_guid, 0x02, 0x02);
    write_le16(dp + 2, 41);
    fill_end_entire(dp + 41);
    assert_rejects_untouched(dp, 45);

    /* Oversized HD node (len = 43) */
    fill_hd_node(dp, 1u, 2048u, 4096u, k_test_guid, 0x02, 0x02);
    write_le16(dp + 2, 43);
    dp[42] = 0;
    fill_end_entire(dp + 43);
    assert_rejects_untouched(dp, 47);

    /* Node length < 4 */
    dp[0] = 0x04;
    dp[1] = 0x01;
    write_le16(dp + 2, 3);
    assert_rejects_untouched(dp, 46);

    /* Truncated node (max_len too short) */
    fill_hd_node(dp, 1u, 2048u, 4096u, k_test_guid, 0x02, 0x02);
    fill_end_entire(dp + 42);
    assert_rejects_untouched(dp, 45);
    assert_rejects_untouched(dp, 42); /* missing End Entire */
    assert_rejects_untouched(dp, 20); /* truncated inside HD node */

    /* Trailing bytes after End Entire */
    fill_hd_node(dp, 1u, 2048u, 4096u, k_test_guid, 0x02, 0x02);
    fill_end_entire(dp + 42);
    dp[46] = 0x00;
    assert_rejects_untouched(dp, 47);

    /* Bad End Entire length */
    fill_hd_node(dp, 1u, 2048u, 4096u, k_test_guid, 0x02, 0x02);
    fill_end_entire(dp + 42);
    write_le16(dp + 42 + 2, 5);
    dp[46] = 0x00;
    assert_rejects_untouched(dp, 47);

    /* End Instance instead of End Entire */
    fill_hd_node(dp, 1u, 2048u, 4096u, k_test_guid, 0x02, 0x02);
    dp[42] = 0x7f;
    dp[43] = 0x01;
    dp[44] = 0x04;
    dp[45] = 0x00;
    fill_hd_node(dp + 46, 2u, 8192u, 4096u, k_test_guid, 0x02, 0x02);
    fill_end_entire(dp + 88);
    assert_rejects_untouched(dp, 92);

    /* Duplicate HD node */
    fill_hd_node(dp, 1u, 2048u, 4096u, k_test_guid, 0x02, 0x02);
    fill_hd_node(dp + 42, 2u, 8192u, 4096u, k_test_guid, 0x02, 0x02);
    fill_end_entire(dp + 84);
    assert_rejects_untouched(dp, 88);
}

static void fill_acpi_hid_node(uint8_t *p, uint32_t hid, uint32_t uid)
{
    p[0] = 0x02;
    p[1] = 0x01;
    write_le16(p + 2, 12);
    write_le32(p + 4, hid);
    write_le32(p + 8, uid);
}

static void fill_usb_node(uint8_t *p, uint8_t port, uint8_t iface)
{
    p[0] = 0x03;
    p[1] = 0x05;
    write_le16(p + 2, 6);
    p[4] = port;
    p[5] = iface;
}

static void test_q8b_devpath_boot_source(void)
{
    static const uint8_t k_prefix[] = {
        0x02, 0x01, 0x0c, 0x00, 0x41, 0xd0, 0x0a, 0x00, 0x00, 0x00, 0x00, 0x00
    };
    static const uint8_t k_other_prefix[] = {
        0x02, 0x01, 0x0c, 0x00, 0x41, 0xd0, 0x0a, 0x00, 0x01, 0x00, 0x00, 0x00
    };
    const struct q8b_usb_profile prof = {
        .profile_id = 100u,
        .uefi_prefix = k_prefix,
        .uefi_prefix_len = sizeof(k_prefix),
        .usb_port_count = 2u,
        .usb_ports = { 1u, 3u },
        .root_port = 2u,
        .depth = 1u,
        .route = 0x3u,
    };

    uint8_t dp[128];
    struct uefi_boot_devpath_view view;
    struct boot_device_info hd;
    int rc;

    /* Exact controller prefix + USB(1,0) + USB(3,0) + GPT HD + EndEntire */
    fill_acpi_hid_node(dp, 0x000ad041u, 0u);
    fill_usb_node(dp + 12, 1u, 0u);
    fill_usb_node(dp + 18, 3u, 0u);
    fill_hd_node(dp + 24, 1u, 2048u, 4096u, k_test_guid, 0x02, 0x02);
    fill_end_entire(dp + 66);
    view.bytes = dp;
    view.size = 70u;

    memset(&hd, 0, sizeof(hd));
    rc = q8b_usb_match_devpath(&prof, &view, &hd);
    assert_eq(0, rc);
    assert_eq(1u, hd.partition_number);

    /* Changed controller prefix -> not eligible (-ENODEV / < 0) */
    memcpy(dp, k_other_prefix, sizeof(k_other_prefix));
    assert_true(q8b_usb_match_devpath(&prof, &view, &hd) != 0);
    memcpy(dp, k_prefix, sizeof(k_prefix));

    /* Changed Hub port -> not eligible */
    fill_usb_node(dp + 18, 4u, 0u);
    assert_true(q8b_usb_match_devpath(&prof, &view, &hd) != 0);
    fill_usb_node(dp + 18, 3u, 0u);

    /* Multi-instance End Instance (0x7f, 0x01) -> rejected */
    dp[67] = 0x01;
    assert_true(q8b_usb_match_devpath(&prof, &view, &hd) != 0);
    dp[67] = 0xff;

    /* Target USB route matched, but GPT HD missing/invalid -> -EINVAL (blocks EBS) */
    fill_end_entire(dp + 24);
    view.size = 28u;
    assert_eq(-22, q8b_usb_match_devpath(&prof, &view, &hd));

    /* Production lookup returns NULL for 0 or unknown ID */
    assert_true(q8b_usb_profile_lookup(0u) == NULL);
    assert_true(q8b_usb_profile_lookup(0xdeadbeefu) == NULL);
}

static void fill_sd_node(uint8_t *p, uint8_t slot)
{
    p[0] = 0x03;
    p[1] = 0x1a;
    write_le16(p + 2, 5);
    p[4] = slot;
}

static void test_q8b_sdhci_devpath_boot_source(void)
{
    static const uint8_t k_prefix[] = {
        0x02, 0x01, 0x0c, 0x00, 0x41, 0xd0, 0x0a, 0x00, 0x02, 0x00, 0x00, 0x00
    };
    struct q8b_sdhci_profile prof = {
        .profile_id = 1u,
        .uefi_prefix = k_prefix,
        .uefi_prefix_len = sizeof(k_prefix),
        .sd_slot = 0u,
        .qualified = true,
    };
    uint8_t dp[128];
    struct uefi_boot_devpath_view view;
    struct boot_device_info hd;

    /* Valid prefix + MSG_SD_DP(slot=0) + GPT HD + EndEntire */
    memcpy(dp, k_prefix, sizeof(k_prefix));
    fill_sd_node(dp + 12, 0u);
    fill_hd_node(dp + 17, 1u, 2048u, 4096u, k_test_guid, 0x02, 0x02);
    fill_end_entire(dp + 59);
    view.bytes = dp;
    view.size = 63u;

    assert_eq(63u, (uint32_t)os01_bounded_devpath_size(dp, sizeof(dp)));
    memset(&hd, 0, sizeof(hd));
    assert_eq(0, q8b_sdhci_match_devpath(&prof, &view, &hd));
    assert_eq(1u, hd.partition_number);

    /* Unqualified profile -> -19 (-ENODEV) */
    prof.qualified = false;
    assert_eq(-19, q8b_sdhci_match_devpath(&prof, &view, &hd));
    prof.qualified = true;

    /* Wrong slot number -> -19 */
    fill_sd_node(dp + 12, 1u);
    assert_eq(-19, q8b_sdhci_match_devpath(&prof, &view, &hd));
    fill_sd_node(dp + 12, 0u);

    /* Matched SDHCI route without GPT HD -> -22 (-EINVAL) */
    fill_end_entire(dp + 17);
    view.size = 21u;
    assert_eq(-22, q8b_sdhci_match_devpath(&prof, &view, &hd));

    /* Production lookup returns NULL for 0 or unknown ID */
    assert_true(q8b_sdhci_profile_lookup(0u) == NULL);
    assert_true(q8b_sdhci_profile_lookup(99u) == NULL);
    assert_true(q8b_sdhci_profile_lookup(1u) != NULL);

    /* Production Dragon Q8B VenHw prefix (no MSG_SD_DP) + GPT HD + EndEntire */
    const struct q8b_sdhci_profile *prod = q8b_sdhci_profile_lookup(1u);
    assert_true(prod != NULL && prod->qualified && prod->uefi_prefix != NULL);
    assert_eq(20u, (uint32_t)prod->uefi_prefix_len);
    memcpy(dp, prod->uefi_prefix, prod->uefi_prefix_len);
    fill_hd_node(dp + 20, 1u, 2048u, 4096u, k_test_guid, 0x02, 0x02);
    fill_end_entire(dp + 62);
    view.bytes = dp;
    view.size = 66u;
    memset(&hd, 0, sizeof(hd));
    assert_eq(0, q8b_sdhci_match_devpath(prod, &view, &hd));
    assert_eq(1u, hd.partition_number);

    /* Production VenHw route without GPT HD -> -22 (-EINVAL) */
    fill_end_entire(dp + 20);
    view.size = 24u;
    assert_eq(-22, q8b_sdhci_match_devpath(prod, &view, &hd));
}

TEST_LIST_BEGIN
    TEST_ENTRY(test_boot_devpath_wire_unaligned),
    TEST_ENTRY(test_boot_devpath_bare_hd),
    TEST_ENTRY(test_boot_devpath_rejections),
    TEST_ENTRY(test_q8b_devpath_boot_source),
    TEST_ENTRY(test_q8b_sdhci_devpath_boot_source),
TEST_LIST_END

int main(void)
{
    TEST_SUITE("Boot Device Path Parser");
    RUN_ALL_TESTS();
    return __test_stats.failed ? 1 : 0;
}
