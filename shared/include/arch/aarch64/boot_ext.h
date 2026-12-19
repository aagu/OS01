#ifndef _OS01_AARCH64_BOOT_EXT_H
#define _OS01_AARCH64_BOOT_EXT_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <core/bootinfo.h>

/* AArch64-specific TLV boot extension tags and payloads.
 *
 * Shared between the AArch64 UEFI bootloader, AArch64 kernel consumers,
 * and host tests. Zero kernel/ or libc/errno dependencies.
 */

#define BOOT_EXT_A64_RP1_PCI       BOOT_EXT_TYPE(BOOT_EXT_NS_AARCH64, 1u)
#define BOOT_EXT_A64_Q8B_USB       BOOT_EXT_TYPE(BOOT_EXT_NS_AARCH64, 2u)
#define BOOT_EXT_A64_PCI_ALLOWLIST BOOT_EXT_TYPE(BOOT_EXT_NS_AARCH64, 3u)
#define BOOT_EXT_A64_PCI_BARS      BOOT_EXT_TYPE(BOOT_EXT_NS_AARCH64, 4u)
#define BOOT_EXT_A64_BOOT_TIME     BOOT_EXT_TYPE(BOOT_EXT_NS_AARCH64, 5u)
#define BOOT_EXT_A64_Q8B_SDHCI     BOOT_EXT_TYPE(BOOT_EXT_NS_AARCH64, 6u)
#define BOOT_EXT_A64_KTEST_CONFIG  BOOT_EXT_TYPE(BOOT_EXT_NS_AARCH64, 7u)

#define BOOT_KTEST_CONFIG_MAX      256u

#define BOOT_Q8B_SDHCI_SOURCE_BASE 0x100u

#define BOOT_TIME_FLAG_HAS_CNTPCT  ((uint8_t)(1u << 0))

#define BOOT_PCI_ALLOWLIST_MAX 64u
#define BOOT_PCI_BARS_MAX      64u

#define BOOT_PCI_BAR_SPACE_MMIO32  1u
#define BOOT_PCI_BAR_SPACE_MMIO64  2u
#define BOOT_PCI_BAR_FLAG_PREFETCH 1u

struct boot_rp1_pci_info {
    uint64_t bar0_pci;
    uint64_t bar0_cpu;
    uint64_t bar0_size;
    uint32_t table_offset;
    uint32_t pba_offset;
    uint16_t segment;
    uint16_t entries;
    uint8_t bus;
    uint8_t device;
    uint8_t function;
    uint8_t msix_cap;
};

struct boot_q8b_usb_info {
    uint32_t profile_id;
    uint32_t reserved;
};

struct boot_q8b_sdhci_info {
    uint32_t profile_id;
    uint32_t reserved;
};

struct boot_pci_bdf {
    uint16_t domain;
    uint8_t  bus;
    uint8_t  slot;
    uint8_t  fn;
    uint8_t  reserved[3];
};

struct boot_pci_allowlist_info {
    uint32_t count;
    uint32_t reserved;
    struct boot_pci_bdf entries[BOOT_PCI_ALLOWLIST_MAX];
};

struct boot_pci_bar_entry {
    uint64_t pci_addr;
    uint64_t cpu_addr;
    uint64_t size;
    uint16_t domain;
    uint8_t  bus;
    uint8_t  slot;
    uint8_t  fn;
    uint8_t  bar_idx;  /* 0..5 */
    uint8_t  space;    /* BOOT_PCI_BAR_SPACE_MMIO32 / MMIO64 */
    uint8_t  flags;    /* bit 0: BOOT_PCI_BAR_FLAG_PREFETCH */
};

struct boot_pci_bars_info {
    uint32_t count;
    uint32_t reserved;
    struct boot_pci_bar_entry entries[BOOT_PCI_BARS_MAX];
};

struct boot_ext_rp1_pci {
    struct boot_ext_header hdr;
    struct boot_rp1_pci_info info;
};

struct boot_ext_q8b_usb {
    struct boot_ext_header hdr;
    struct boot_q8b_usb_info info;
};

struct boot_ext_q8b_sdhci {
    struct boot_ext_header hdr;
    struct boot_q8b_sdhci_info info;
};

struct boot_ext_pci_allowlist {
    struct boot_ext_header hdr;
    struct boot_pci_allowlist_info info;
};

struct boot_time_info {
    uint64_t cntpct;
    uint16_t year;
    uint8_t  month;
    uint8_t  day;
    uint8_t  hour;
    uint8_t  minute;
    uint8_t  second;
    uint8_t  flags;
    uint32_t nanosecond;
    uint32_t reserved;
};

struct boot_ext_pci_bars {
    struct boot_ext_header hdr;
    struct boot_pci_bars_info info;
};

struct boot_ext_boot_time {
    struct boot_ext_header hdr;
    struct boot_time_info  info;
};

struct boot_ktest_config_info {
    uint32_t len;
    uint32_t reserved;
    char     data[BOOT_KTEST_CONFIG_MAX];
};

struct boot_ext_ktest_config {
    struct boot_ext_header        hdr;
    struct boot_ktest_config_info info;
};

_Static_assert(sizeof(struct boot_rp1_pci_info) == 40u, "boot_rp1_pci_info size");
_Static_assert(sizeof(struct boot_q8b_usb_info) == 8u, "boot_q8b_usb_info size");
_Static_assert(sizeof(struct boot_pci_bdf) == 8u, "boot_pci_bdf size");
_Static_assert(sizeof(struct boot_pci_allowlist_info) == 520u, "boot_pci_allowlist_info size");
_Static_assert(sizeof(struct boot_pci_bar_entry) == 32u, "boot_pci_bar_entry size");
_Static_assert(sizeof(struct boot_pci_bars_info) == 2056u, "boot_pci_bars_info size");
_Static_assert(sizeof(struct boot_ext_rp1_pci) == 56u, "boot_ext_rp1_pci size");
_Static_assert(sizeof(struct boot_ext_q8b_usb) == 24u, "boot_ext_q8b_usb size");
_Static_assert(sizeof(struct boot_q8b_sdhci_info) == 8u, "boot_q8b_sdhci_info size");
_Static_assert(sizeof(struct boot_ext_q8b_sdhci) == 24u, "boot_ext_q8b_sdhci size");
_Static_assert(sizeof(struct boot_ext_pci_allowlist) == 536u, "boot_ext_pci_allowlist size");
_Static_assert(sizeof(struct boot_ext_pci_bars) == 2072u, "boot_ext_pci_bars size");
_Static_assert(sizeof(struct boot_time_info) == 24u, "boot_time_info size");
_Static_assert(sizeof(struct boot_ext_boot_time) == 40u, "boot_ext_boot_time size");
_Static_assert(sizeof(struct boot_ktest_config_info) == 264u, "boot_ktest_config_info size");
_Static_assert(sizeof(struct boot_ext_ktest_config) == 280u, "boot_ext_ktest_config size");

static inline int aarch64_rp1_pci_handoff_get(
    const struct boot_context *ctx,
    const void *ext_base,
    const struct boot_rp1_pci_info **out)
{
    uint32_t count;
    const struct boot_ext_header *hdr;

    if (!out)
        return BOOT_EXT_ERR_INVALID;
    *out = (const struct boot_rp1_pci_info *)0;

    if (!ctx || !boot_context_valid(ctx))
        return BOOT_EXT_ERR_INVALID;
    if ((ctx->flags & BOOT_CONTEXT_HAS_EXT) == 0u)
        return BOOT_EXT_OK;
    if (!boot_ext_validate_stream(ext_base, ctx->ext.size))
        return BOOT_EXT_ERR_INVALID;

    count = boot_ext_count(ext_base, ctx->ext.size, BOOT_EXT_A64_RP1_PCI);
    if (count == 0u)
        return BOOT_EXT_OK;
    if (count > 1u)
        return BOOT_EXT_ERR_INVALID;

    hdr = boot_ext_find(ext_base, ctx->ext.size, BOOT_EXT_A64_RP1_PCI, 0u);
    if (!hdr || hdr->rev != 1u ||
        hdr->size != (uint32_t)sizeof(struct boot_ext_rp1_pci))
        return BOOT_EXT_ERR_INVALID;

    *out = &((const struct boot_ext_rp1_pci *)(const void *)hdr)->info;
    return BOOT_EXT_OK;
}

static inline int aarch64_q8b_usb_handoff_valid(
    const struct boot_context *ctx,
    const void *ext_base,
    const struct boot_q8b_usb_info **out)
{
    uint32_t count;
    const struct boot_ext_header *hdr;
    const struct boot_ext_q8b_usb *rec;
    uint8_t guid_or = 0u;
    uint32_t i;

    if (out)
        *out = (const struct boot_q8b_usb_info *)0;

    if (!ctx || !boot_context_valid(ctx))
        return BOOT_EXT_ERR_INVALID;
    if ((ctx->flags & BOOT_CONTEXT_HAS_EXT) == 0u)
        return BOOT_EXT_ERR_INVALID;
    if (!boot_ext_validate_stream(ext_base, ctx->ext.size))
        return BOOT_EXT_ERR_INVALID;

    count = boot_ext_count(ext_base, ctx->ext.size, BOOT_EXT_A64_Q8B_USB);
    if (count != 1u)
        return BOOT_EXT_ERR_INVALID;

    hdr = boot_ext_find(ext_base, ctx->ext.size, BOOT_EXT_A64_Q8B_USB, 0u);
    if (!hdr ||
        (hdr->flags & BOOT_EXT_FLAG_REQUIRED) == 0u ||
        hdr->rev != 1u ||
        hdr->size != (uint32_t)sizeof(struct boot_ext_q8b_usb))
        return BOOT_EXT_ERR_INVALID;

    rec = (const struct boot_ext_q8b_usb *)(const void *)hdr;
    if (rec->info.profile_id == 0u || rec->info.reserved != 0u)
        return BOOT_EXT_ERR_INVALID;

    if ((ctx->flags & BOOT_CONTEXT_HAS_ACPI) == 0u ||
        (ctx->flags & BOOT_CONTEXT_HAS_BOOT_DEVICE) == 0u)
        return BOOT_EXT_ERR_INVALID;
    if (ctx->boot_device.signature_type != 2u ||
        ctx->boot_device.partition_number == 0u ||
        ctx->boot_device.partition_size_lba == 0u)
        return BOOT_EXT_ERR_INVALID;
    for (i = 0u; i < 16u; i++)
        guid_or |= ctx->boot_device.partition_guid[i];
    if (guid_or == 0u)
        return BOOT_EXT_ERR_INVALID;

    if (out)
        *out = &rec->info;
    return BOOT_EXT_OK;
}

static inline int aarch64_q8b_sdhci_handoff_valid(
    const struct boot_context *ctx,
    const void *ext_base,
    const struct boot_q8b_sdhci_info **out)
{
    uint32_t count;
    const struct boot_ext_header *hdr;
    const struct boot_ext_q8b_sdhci *rec;
    uint8_t guid_or = 0u;
    uint32_t i;

    if (out)
        *out = (const struct boot_q8b_sdhci_info *)0;

    if (!ctx || !boot_context_valid(ctx))
        return BOOT_EXT_ERR_INVALID;
    if ((ctx->flags & BOOT_CONTEXT_HAS_EXT) == 0u)
        return BOOT_EXT_ERR_INVALID;
    if (!boot_ext_validate_stream(ext_base, ctx->ext.size))
        return BOOT_EXT_ERR_INVALID;

    count = boot_ext_count(ext_base, ctx->ext.size, BOOT_EXT_A64_Q8B_SDHCI);
    if (count != 1u)
        return BOOT_EXT_ERR_INVALID;

    hdr = boot_ext_find(ext_base, ctx->ext.size, BOOT_EXT_A64_Q8B_SDHCI, 0u);
    if (!hdr ||
        (hdr->flags & BOOT_EXT_FLAG_REQUIRED) == 0u ||
        hdr->rev != 1u ||
        hdr->size != (uint32_t)sizeof(struct boot_ext_q8b_sdhci))
        return BOOT_EXT_ERR_INVALID;

    rec = (const struct boot_ext_q8b_sdhci *)(const void *)hdr;
    if (rec->info.profile_id == 0u || rec->info.profile_id > 255u ||
        rec->info.reserved != 0u)
        return BOOT_EXT_ERR_INVALID;

    if ((ctx->flags & BOOT_CONTEXT_HAS_ACPI) == 0u ||
        (ctx->flags & BOOT_CONTEXT_HAS_BOOT_DEVICE) == 0u)
        return BOOT_EXT_ERR_INVALID;
    if (ctx->boot_device.signature_type != 2u ||
        ctx->boot_device.partition_number == 0u ||
        ctx->boot_device.partition_size_lba == 0u)
        return BOOT_EXT_ERR_INVALID;
    for (i = 0u; i < 16u; i++)
        guid_or |= ctx->boot_device.partition_guid[i];
    if (guid_or == 0u)
        return BOOT_EXT_ERR_INVALID;

    if (out)
        *out = &rec->info;
    return BOOT_EXT_OK;
}

static inline int aarch64_boot_disk_profile_id_from_ctx(
    const struct boot_context *ctx,
    const void *ext_base,
    uint32_t *profile_id_out)
{
    uint32_t sdhci_count;
    uint32_t usb_count;
    const struct boot_q8b_sdhci_info *sdhci_info = (const struct boot_q8b_sdhci_info *)0;
    const struct boot_q8b_usb_info *usb_info = (const struct boot_q8b_usb_info *)0;

    if (!profile_id_out)
        return BOOT_EXT_ERR_INVALID;
    *profile_id_out = 0u;

    if (!ctx)
        return BOOT_EXT_OK;
    if (!boot_context_valid(ctx))
        return BOOT_EXT_ERR_INVALID;
    if ((ctx->flags & BOOT_CONTEXT_HAS_EXT) == 0u)
        return BOOT_EXT_OK;
    if (!boot_ext_validate_stream(ext_base, ctx->ext.size))
        return BOOT_EXT_ERR_INVALID;

    sdhci_count = boot_ext_count(ext_base, ctx->ext.size, BOOT_EXT_A64_Q8B_SDHCI);
    if (sdhci_count != 0u) {
        if (aarch64_q8b_sdhci_handoff_valid(ctx, ext_base, &sdhci_info) != BOOT_EXT_OK || !sdhci_info)
            return BOOT_EXT_ERR_INVALID;
        *profile_id_out = BOOT_Q8B_SDHCI_SOURCE_BASE + sdhci_info->profile_id;
        return BOOT_EXT_OK;
    }

    usb_count = boot_ext_count(ext_base, ctx->ext.size, BOOT_EXT_A64_Q8B_USB);
    if (usb_count == 0u)
        return BOOT_EXT_OK;

    if (aarch64_q8b_usb_handoff_valid(ctx, ext_base, &usb_info) != BOOT_EXT_OK || !usb_info)
        return BOOT_EXT_ERR_INVALID;

    *profile_id_out = usb_info->profile_id;
    return BOOT_EXT_OK;
}

static inline int aarch64_pci_allowlist_get(
    const struct boot_context *ctx,
    const void *ext_base,
    const struct boot_pci_allowlist_info **out)
{
    uint32_t count;
    const struct boot_ext_header *hdr;
    const struct boot_ext_pci_allowlist *rec;

    if (out)
        *out = (const struct boot_pci_allowlist_info *)0;

    if (!ctx || !boot_context_valid(ctx))
        return BOOT_EXT_ERR_INVALID;
    if ((ctx->flags & BOOT_CONTEXT_HAS_EXT) == 0u)
        return BOOT_EXT_OK;
    if (!boot_ext_validate_stream(ext_base, ctx->ext.size))
        return BOOT_EXT_ERR_INVALID;

    count = boot_ext_count(ext_base, ctx->ext.size, BOOT_EXT_A64_PCI_ALLOWLIST);
    if (count == 0u)
        return BOOT_EXT_OK;
    if (count > 1u)
        return BOOT_EXT_ERR_INVALID;

    hdr = boot_ext_find(ext_base, ctx->ext.size, BOOT_EXT_A64_PCI_ALLOWLIST, 0u);
    if (!hdr || hdr->rev != 1u ||
        hdr->size != (uint32_t)sizeof(struct boot_ext_pci_allowlist))
        return BOOT_EXT_ERR_INVALID;

    rec = (const struct boot_ext_pci_allowlist *)(const void *)hdr;
    if (rec->info.count > BOOT_PCI_ALLOWLIST_MAX)
        return BOOT_EXT_ERR_INVALID;

    if (out)
        *out = &rec->info;
    return BOOT_EXT_OK;
}

static inline int aarch64_pci_bars_get(
    const struct boot_context *ctx,
    const void *ext_base,
    const struct boot_pci_bars_info **out)
{
    uint32_t count;
    uint32_t i;
    const struct boot_ext_header *hdr;
    const struct boot_ext_pci_bars *rec;

    if (out)
        *out = (const struct boot_pci_bars_info *)0;

    if (!ctx || !boot_context_valid(ctx))
        return BOOT_EXT_ERR_INVALID;
    if ((ctx->flags & BOOT_CONTEXT_HAS_EXT) == 0u)
        return BOOT_EXT_OK;
    if (!boot_ext_validate_stream(ext_base, ctx->ext.size))
        return BOOT_EXT_ERR_INVALID;

    count = boot_ext_count(ext_base, ctx->ext.size, BOOT_EXT_A64_PCI_BARS);
    if (count == 0u)
        return BOOT_EXT_OK;
    if (count > 1u)
        return BOOT_EXT_ERR_INVALID;

    hdr = boot_ext_find(ext_base, ctx->ext.size, BOOT_EXT_A64_PCI_BARS, 0u);
    if (!hdr || hdr->rev != 1u ||
        hdr->size != (uint32_t)sizeof(struct boot_ext_pci_bars))
        return BOOT_EXT_ERR_INVALID;

    rec = (const struct boot_ext_pci_bars *)(const void *)hdr;
    if (rec->info.count > BOOT_PCI_BARS_MAX)
        return BOOT_EXT_ERR_INVALID;

    for (i = 0u; i < rec->info.count; i++) {
        const struct boot_pci_bar_entry *e = &rec->info.entries[i];
        if (e->slot >= 32u || e->fn >= 8u || e->bar_idx >= 6u)
            return BOOT_EXT_ERR_INVALID;
        if (e->space != BOOT_PCI_BAR_SPACE_MMIO32 &&
            e->space != BOOT_PCI_BAR_SPACE_MMIO64)
            return BOOT_EXT_ERR_INVALID;
        if (e->size == UINT64_C(0))
            return BOOT_EXT_ERR_INVALID;
        if (e->pci_addr > (~UINT64_C(0)) - e->size ||
            e->cpu_addr > (~UINT64_C(0)) - e->size)
            return BOOT_EXT_ERR_INVALID;
    }

    if (out)
        *out = &rec->info;
    return BOOT_EXT_OK;
}

static inline int aarch64_boot_time_get(
    const struct boot_context *ctx,
    const void *ext_base,
    const struct boot_time_info **out)
{
    uint32_t count;
    const struct boot_ext_header *hdr;
    const struct boot_ext_boot_time *rec;

    if (out)
        *out = (const struct boot_time_info *)0;

    if (!ctx || !boot_context_valid(ctx))
        return BOOT_EXT_ERR_INVALID;
    if ((ctx->flags & BOOT_CONTEXT_HAS_EXT) == 0u)
        return BOOT_EXT_OK;
    if (!boot_ext_validate_stream(ext_base, ctx->ext.size))
        return BOOT_EXT_ERR_INVALID;

    count = boot_ext_count(ext_base, ctx->ext.size, BOOT_EXT_A64_BOOT_TIME);
    if (count == 0u)
        return BOOT_EXT_OK;
    if (count > 1u)
        return BOOT_EXT_ERR_INVALID;

    hdr = boot_ext_find(ext_base, ctx->ext.size, BOOT_EXT_A64_BOOT_TIME, 0u);
    if (!hdr || hdr->rev != 1u ||
        hdr->size != (uint32_t)sizeof(struct boot_ext_boot_time))
        return BOOT_EXT_ERR_INVALID;

    rec = (const struct boot_ext_boot_time *)(const void *)hdr;
    if (rec->info.year < 1970u || rec->info.year > 9999u ||
        rec->info.month < 1u || rec->info.month > 12u ||
        rec->info.day < 1u || rec->info.day > 31u ||
        rec->info.hour > 23u || rec->info.minute > 59u ||
        rec->info.second > 59u ||
        rec->info.nanosecond >= UINT32_C(1000000000) ||
        (rec->info.flags & (uint8_t)~BOOT_TIME_FLAG_HAS_CNTPCT) != 0u ||
        rec->info.reserved != 0u)
        return BOOT_EXT_ERR_INVALID;

    if (out)
        *out = &rec->info;
    return BOOT_EXT_OK;
}

static inline int aarch64_ktest_config_get(
    const struct boot_context *ctx,
    const void *ext_base,
    const struct boot_ktest_config_info **out)
{
    uint32_t count;
    const struct boot_ext_header *hdr;
    const struct boot_ext_ktest_config *rec;

    if (out)
        *out = (const struct boot_ktest_config_info *)0;

    if (!ctx || !boot_context_valid(ctx))
        return BOOT_EXT_ERR_INVALID;
    if ((ctx->flags & BOOT_CONTEXT_HAS_EXT) == 0u)
        return BOOT_EXT_ERR_NOT_FOUND;
    if (!boot_ext_validate_stream(ext_base, ctx->ext.size))
        return BOOT_EXT_ERR_INVALID;

    count = boot_ext_count(ext_base, ctx->ext.size, BOOT_EXT_A64_KTEST_CONFIG);
    if (count == 0u)
        return BOOT_EXT_ERR_NOT_FOUND;
    if (count > 1u)
        return BOOT_EXT_ERR_INVALID;

    hdr = boot_ext_find(ext_base, ctx->ext.size, BOOT_EXT_A64_KTEST_CONFIG);
    if (!hdr || hdr->rev != 1u ||
        hdr->size != (uint32_t)sizeof(struct boot_ext_ktest_config))
        return BOOT_EXT_ERR_INVALID;

    rec = (const struct boot_ext_ktest_config *)(const void *)hdr;
    if (rec->info.reserved != 0u || rec->info.len >= BOOT_KTEST_CONFIG_MAX ||
        rec->info.data[rec->info.len] != '\0')
        return BOOT_EXT_ERR_INVALID;

    if (out)
        *out = &rec->info;
    return BOOT_EXT_OK;
}

static inline int aarch64_boot_ext_check_required_at(
    const struct boot_context *ctx,
    const void *ext_base)
{
    const struct boot_ext_header *cur = (const struct boot_ext_header *)0;
    uint32_t rp1_count = 0u;
    uint32_t q8b_count = 0u;
    uint32_t q8b_sdhci_count = 0u;
    uint32_t pci_al_count = 0u;
    uint32_t pci_bars_count = 0u;
    uint32_t boot_time_count = 0u;
    uint32_t ktest_cfg_count = 0u;

    if (!ctx || !boot_context_valid(ctx))
        return BOOT_EXT_ERR_INVALID;
    if ((ctx->flags & BOOT_CONTEXT_HAS_EXT) == 0u)
        return BOOT_EXT_OK;
    if (!boot_ext_validate_stream(ext_base, ctx->ext.size))
        return BOOT_EXT_ERR_INVALID;

    while ((cur = boot_ext_next(ext_base, ctx->ext.size, cur)) !=
           (const struct boot_ext_header *)0) {
        if (cur->type == BOOT_EXT_A64_Q8B_USB) {
            q8b_count++;
            if (q8b_count > 1u)
                return BOOT_EXT_ERR_INVALID;
            if (aarch64_q8b_usb_handoff_valid(ctx, ext_base,
                                              (const struct boot_q8b_usb_info **)0) != BOOT_EXT_OK)
                return BOOT_EXT_ERR_INVALID;
        } else if (cur->type == BOOT_EXT_A64_Q8B_SDHCI) {
            q8b_sdhci_count++;
            if (q8b_sdhci_count > 1u)
                return BOOT_EXT_ERR_INVALID;
            if (aarch64_q8b_sdhci_handoff_valid(ctx, ext_base,
                                                (const struct boot_q8b_sdhci_info **)0) != BOOT_EXT_OK)
                return BOOT_EXT_ERR_INVALID;
        } else if (cur->type == BOOT_EXT_A64_RP1_PCI) {
            rp1_count++;
            if (rp1_count > 1u || cur->rev != 1u ||
                cur->size != (uint32_t)sizeof(struct boot_ext_rp1_pci))
                return BOOT_EXT_ERR_INVALID;
        } else if (cur->type == BOOT_EXT_A64_PCI_ALLOWLIST) {
            pci_al_count++;
            if (pci_al_count > 1u ||
                aarch64_pci_allowlist_get(ctx, ext_base,
                                          (const struct boot_pci_allowlist_info **)0) != BOOT_EXT_OK)
                return BOOT_EXT_ERR_INVALID;
        } else if (cur->type == BOOT_EXT_A64_PCI_BARS) {
            pci_bars_count++;
            if (pci_bars_count > 1u ||
                aarch64_pci_bars_get(ctx, ext_base,
                                     (const struct boot_pci_bars_info **)0) != BOOT_EXT_OK)
                return BOOT_EXT_ERR_INVALID;
        } else if (cur->type == BOOT_EXT_A64_BOOT_TIME) {
            boot_time_count++;
            if (boot_time_count > 1u ||
                aarch64_boot_time_get(ctx, ext_base,
                                      (const struct boot_time_info **)0) != BOOT_EXT_OK)
                return BOOT_EXT_ERR_INVALID;
        } else if (cur->type == BOOT_EXT_A64_KTEST_CONFIG) {
            ktest_cfg_count++;
            if (ktest_cfg_count > 1u ||
                aarch64_ktest_config_get(ctx, ext_base,
                                         (const struct boot_ktest_config_info **)0) != BOOT_EXT_OK)
                return BOOT_EXT_ERR_INVALID;
        } else if ((cur->flags & BOOT_EXT_FLAG_REQUIRED) != 0u) {
            return BOOT_EXT_ERR_UNSUPPORTED;
        }
    }
    return BOOT_EXT_OK;
}

#endif /* _OS01_AARCH64_BOOT_EXT_H */
