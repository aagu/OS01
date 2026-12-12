#include "boot_device.h"

#ifndef UINT32_C
#define UINT32_C(value) value##U
#endif
#ifndef UINT64_C
#define UINT64_C(value) value##ULL
#endif

#include <core/bootinfo.h>
#include <arch/aarch64/q8b_usb_profile.h>
#include <arch/aarch64/q8b_sdhci_profile.h>

#define UEFI_DP_TYPE_MESSAGING  0x03u
#define UEFI_DP_SUBTYPE_USB     0x05u
#define UEFI_DP_USB_NODE_LEN    6u
#define UEFI_DP_SUBTYPE_SD      0x1au
#define UEFI_DP_SD_NODE_LEN     5u

#define UEFI_DP_TYPE_MEDIA      0x04u
#define UEFI_DP_SUBTYPE_HD      0x01u
#define UEFI_DP_HD_NODE_LEN     42u
#define UEFI_DP_HD_MBR_GPT      0x02u
#define UEFI_DP_HD_SIG_GUID     0x02u

#define UEFI_DP_TYPE_END        0x7fu
#define UEFI_DP_SUBTYPE_END_ENT 0xffu
#define UEFI_DP_END_NODE_LEN    4u

static uint16_t read_le16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t read_le32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint64_t read_le64(const uint8_t *p)
{
    uint64_t val = 0;
    for (int i = 0; i < 8; i++)
        val |= (uint64_t)p[i] << (8 * i);
    return val;
}

size_t os01_bounded_devpath_size(const uint8_t *dp, size_t max_bytes)
{
    size_t offset = 0;

    if (!dp)
        return 0;

    while (offset + 4u <= max_bytes) {
        uint8_t type = dp[offset];
        uint8_t subtype = dp[offset + 1u];
        size_t node_len = (size_t)read_le16(dp + offset + 2u);

        if (node_len < 4u || node_len > max_bytes - offset)
            return 0;
        offset += node_len;
        if (type == UEFI_DP_TYPE_END && subtype == UEFI_DP_SUBTYPE_END_ENT)
            return (node_len == UEFI_DP_END_NODE_LEN) ? offset : 0;
    }
    return 0;
}

int os01_bootdev_from_devpath(const uint8_t *dp, size_t max_len,
                              struct boot_device_info *out)
{
    struct boot_device_info tmp;
    size_t offset = 0;
    int found_hd = 0;
    int saw_end_entire = 0;

    if (!dp || !out || max_len < UEFI_DP_END_NODE_LEN)
        return -1;

    while (offset < max_len) {
        size_t rem = max_len - offset;
        const uint8_t *node = dp + offset;
        uint8_t type;
        uint8_t subtype;
        size_t node_len;

        if (rem < 4u)
            return -1;

        type = node[0];
        subtype = node[1];
        node_len = (size_t)read_le16(node + 2);
        if (node_len < 4u || node_len > rem)
            return -1;

        if (type == UEFI_DP_TYPE_END) {
            if (subtype != UEFI_DP_SUBTYPE_END_ENT)
                return -1; /* Reject End Instance or unknown end subtype */
            if (node_len != UEFI_DP_END_NODE_LEN)
                return -1;
            if (offset + node_len != max_len)
                return -1; /* Trailing bytes after End Entire */
            saw_end_entire = 1;
            break;
        }

        if (type == UEFI_DP_TYPE_MEDIA && subtype == UEFI_DP_SUBTYPE_HD) {
            uint8_t mbr_type;
            uint8_t sig_type;
            uint8_t guid_nonzero = 0;

            if (node_len != UEFI_DP_HD_NODE_LEN || found_hd)
                return -1;

            mbr_type = node[40];
            sig_type = node[41];
            if (mbr_type != UEFI_DP_HD_MBR_GPT ||
                sig_type != UEFI_DP_HD_SIG_GUID)
                return -1;

            for (size_t i = 0; i < 16u; i++) {
                tmp.partition_guid[i] = node[24u + i];
                guid_nonzero |= tmp.partition_guid[i];
            }
            if (guid_nonzero == 0)
                return -1;

            tmp.partition_number = read_le32(node + 4);
            tmp.partition_start_lba = read_le64(node + 8);
            tmp.partition_size_lba = read_le64(node + 16);
            tmp.signature_type = (uint32_t)sig_type;

            if (tmp.partition_number == 0 || tmp.partition_size_lba == 0)
                return -1;

            found_hd = 1;
        }

        offset += node_len;
    }

    if (!saw_end_entire || !found_hd)
        return -1;

    *out = tmp;
    return 0;
}

int q8b_usb_match_devpath(const struct q8b_usb_profile *profile,
                          const struct uefi_boot_devpath_view *view,
                          struct boot_device_info *hd_out)
{
    size_t offset;
    uint8_t usb_idx = 0u;
    int saw_end_entire = 0;

    if (!profile || !profile->uefi_prefix || profile->uefi_prefix_len == 0u ||
        profile->usb_port_count == 0u ||
        profile->usb_port_count > Q8B_USB_MAX_HUB_PORTS ||
        !view || !view->bytes || view->size < profile->uefi_prefix_len ||
        !hd_out)
        return -19;

    for (size_t i = 0; i < profile->uefi_prefix_len; i++) {
        if (view->bytes[i] != profile->uefi_prefix[i])
            return -19;
    }

    offset = profile->uefi_prefix_len;
    while (offset < view->size) {
        size_t rem = view->size - offset;
        const uint8_t *node = view->bytes + offset;
        uint8_t type;
        uint8_t subtype;
        size_t node_len;

        if (rem < 4u)
            return -19;
        type = node[0];
        subtype = node[1];
        node_len = (size_t)read_le16(node + 2);
        if (node_len < 4u || node_len > rem)
            return -19;

        if (type == UEFI_DP_TYPE_END) {
            if (subtype != UEFI_DP_SUBTYPE_END_ENT ||
                node_len != UEFI_DP_END_NODE_LEN ||
                offset + node_len != view->size)
                return -19;
            saw_end_entire = 1;
            break;
        }

        if (type == UEFI_DP_TYPE_MESSAGING && subtype == UEFI_DP_SUBTYPE_USB) {
            if (node_len != UEFI_DP_USB_NODE_LEN ||
                usb_idx >= profile->usb_port_count ||
                node[4] != profile->usb_ports[usb_idx])
                return -19;
            usb_idx++;
        } else if (usb_idx < profile->usb_port_count) {
            /* USB nodes must immediately follow the controller prefix in order */
            return -19;
        }

        offset += node_len;
    }

    if (!saw_end_entire || usb_idx != profile->usb_port_count)
        return -19;

    /* Target USB route matched; now require a valid GPT HD node before EBS. */
    if (os01_bootdev_from_devpath(view->bytes, view->size, hd_out) != 0)
        return -22;

    return 0;
}

int q8b_sdhci_match_devpath(const struct q8b_sdhci_profile *profile,
                            const struct uefi_boot_devpath_view *view,
                            struct boot_device_info *hd_out)
{
    size_t offset;
    int prefix_is_devpath;
    size_t min_size;
    int saw_sd;
    int saw_end_entire = 0;

    if (!profile || !profile->qualified || !profile->uefi_prefix ||
        profile->uefi_prefix_len == 0u || !view || !view->bytes || !hd_out)
        return -19;

    prefix_is_devpath = (profile->flags & Q8B_SDHCI_PROFILE_FLAG_PREFIX_IS_DEVPATH) != 0u;
    min_size = profile->uefi_prefix_len + UEFI_DP_END_NODE_LEN +
               (prefix_is_devpath ? 0u : UEFI_DP_SD_NODE_LEN);
    if (view->size < min_size)
        return -19;

    saw_sd = prefix_is_devpath ? 1 : 0;

    for (size_t i = 0; i < profile->uefi_prefix_len; i++) {
        if (view->bytes[i] != profile->uefi_prefix[i])
            return -19;
    }

    offset = profile->uefi_prefix_len;
    while (offset < view->size) {
        size_t rem = view->size - offset;
        const uint8_t *node = view->bytes + offset;
        uint8_t type;
        uint8_t subtype;
        size_t node_len;

        if (rem < 4u)
            return -19;
        type = node[0];
        subtype = node[1];
        node_len = (size_t)read_le16(node + 2);
        if (node_len < 4u || node_len > rem)
            return -19;

        if (type == UEFI_DP_TYPE_END) {
            if (subtype != UEFI_DP_SUBTYPE_END_ENT ||
                node_len != UEFI_DP_END_NODE_LEN ||
                offset + node_len != view->size)
                return -19;
            saw_end_entire = 1;
            break;
        }

        if (!saw_sd) {
            /* MSG_SD_DP (0x03/0x1A, len 5, SlotNumber) must immediately follow prefix */
            if (type != UEFI_DP_TYPE_MESSAGING ||
                subtype != UEFI_DP_SUBTYPE_SD ||
                node_len != UEFI_DP_SD_NODE_LEN ||
                node[4] != profile->sd_slot)
                return -19;
            saw_sd = 1;
        } else if (type == UEFI_DP_TYPE_MESSAGING && subtype == UEFI_DP_SUBTYPE_SD) {
            /* Reject duplicate SD nodes on the same path */
            return -19;
        }

        offset += node_len;
    }

    if (!saw_end_entire || !saw_sd)
        return -19;

    /* Target SDHCI route matched; now require a valid GPT HD node before EBS. */
    if (os01_bootdev_from_devpath(view->bytes, view->size, hd_out) != 0)
        return -22;

    return 0;
}
