/* kernel/arch/aarch64/driver/q8b_sdhci_resources.c — Q8B SDCC2 MMIO & cmd-db pre-check/mapping */
#include <arch/aarch64/boot_ext.h>
#include <arch/aarch64/boot_layout.h>
#include <arch/aarch64/boot_mmio.h>
#include <arch/aarch64/page_table.h>
#include <arch/aarch64/q8b_platform_res.h>
#include <arch/aarch64/q8b_sdhci.h>
#include <errno.h>
#include <log/log.h>
#include <memory/pmm.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define Q8B_CMD_DB_MAX_MAP_SIZE  UINT64_C(0x100000)

static const struct q8b_sdhci_profile *s_prepared_profile = NULL;
static bool s_smmu_mapped = false;
static bool s_gcc_mapped = false;
static bool s_rpmh_mapped = false;
static const void *s_cmd_db_virt = NULL;

const struct q8b_sdhci_profile *aarch64_q8b_sdhci_prepared_profile(void)
{
    return s_prepared_profile;
}

bool aarch64_q8b_sdhci_smmu_mapped(void)
{
    return s_smmu_mapped;
}

bool aarch64_q8b_sdhci_gcc_mapped(void)
{
    return s_gcc_mapped;
}

bool aarch64_q8b_sdhci_rpmh_mapped(void)
{
    return s_rpmh_mapped;
}

const void *aarch64_q8b_sdhci_cmd_db_virt(void)
{
    return s_cmd_db_virt;
}

static int q8b_map_cmd_db_ro(const struct aarch64_boot_mmio_ctx *mmio_ctx,
                             uint64_t pa, uint64_t size)
{
    if (!mmio_ctx || !mmio_ctx->ttbr1_root || pa == 0ULL || size == 0ULL)
        return -EINVAL;
    if ((pa & (PAGE_4K_SIZE - 1ULL)) != 0ULL ||
        (size & (PAGE_4K_SIZE - 1ULL)) != 0ULL ||
        size > Q8B_CMD_DB_MAX_MAP_SIZE) {
        return -EINVAL;
    }
    if (pa > UINT64_MAX - size || (pa + size) > AARCH64_PT_PA_LIMIT)
        return -EINVAL;
    if (pa < (uint64_t)AARCH64_BOOT_BLOCK_END &&
        (pa + size) > (uint64_t)AARCH64_BOOT_BLOCK_BASE) {
        return -EFAULT;
    }

#if defined(__aarch64__) && !defined(OS01_HOST_TEST)
    if (s_cmd_db_virt != NULL)
        return 0;

    uint32_t perm = AARCH64_PT_KERNEL_RO | AARCH64_PT_NORMAL_NC;
    uint64_t off = 0ULL;
    while (off < size) {
        int rc = aarch64_pt_map_4k_ext(mmio_ctx->ttbr1_root,
                                       AARCH64_CMD_DB_VIRT_BASE + off,
                                       pa + off, perm, 0ULL);
        if (rc != AARCH64_PT_OK) {
            for (uint64_t u = 0ULL; u < off; u += PAGE_4K_SIZE)
                (void)aarch64_pt_unmap_4k(mmio_ctx->ttbr1_root,
                                          AARCH64_CMD_DB_VIRT_BASE + u,
                                          NULL, NULL);
            return -ENOMEM;
        }
        off += PAGE_4K_SIZE;
    }
    s_cmd_db_virt = (const void *)(uintptr_t)AARCH64_CMD_DB_VIRT_BASE;
    return 0;
#else
    return 0;
#endif
}

int q8b_sdhci_prepare_profile(const struct boot_context *boot,
                              const struct q8b_sdhci_profile *profile)
{
    s_prepared_profile = NULL;
    s_smmu_mapped = false;
    s_gcc_mapped = false;
    s_rpmh_mapped = false;
    s_cmd_db_virt = NULL;

    if (!boot || !profile || profile->profile_id == 0U)
        return -EINVAL;
    if (profile->mmio_size < 0x1000ULL)
        return -EINVAL;

    struct aarch64_boot_mmio_ctx mmio_ctx;
    int rc = aarch64_boot_mmio_ctx_init(boot, &mmio_ctx);
    if (rc != 0)
        return rc;

    rc = q8b_precheck_and_map_window(&mmio_ctx,
                                     profile->mmio_base,
                                     profile->mmio_size);
    if (rc != 0)
        return rc;

    if (profile->dma_qualified && profile->smmu_size > 0ULL) {
        int smmu_rc = q8b_precheck_and_map_window(&mmio_ctx,
                                                  profile->smmu_base,
                                                  profile->smmu_size);
        if (smmu_rc == 0) {
            s_smmu_mapped = true;
        } else {
            log_warn("[q8b-sdhci] Apps SMMU map failed (rc=%d), staying in PIO\n",
                     smmu_rc);
            s_smmu_mapped = false;
        }
    }

    if (profile->gcc_sdcc2_size > 0ULL) {
        int gcc_rc = q8b_precheck_and_map_window(&mmio_ctx,
                                                 profile->gcc_sdcc2_base,
                                                 profile->gcc_sdcc2_size);
        if (gcc_rc == 0) {
            s_gcc_mapped = true;
        } else {
            log_warn("[q8b-sdhci] GCC_SDCC2 map failed (rc=%d)\n", gcc_rc);
        }
    }

    if (profile->rpmh_rsc_size > 0ULL) {
        int rpmh_rc = q8b_precheck_and_map_window(&mmio_ctx,
                                                  profile->rpmh_rsc_base,
                                                  profile->rpmh_rsc_size);
        if (rpmh_rc == 0) {
            s_rpmh_mapped = true;
        } else {
            log_warn("[q8b-sdhci] RPMh RSC map failed (rc=%d)\n", rpmh_rc);
        }
    }

    if (profile->cmd_db_size > 0ULL) {
        int cdb_rc = q8b_map_cmd_db_ro(&mmio_ctx,
                                       profile->cmd_db_base,
                                       profile->cmd_db_size);
        if (cdb_rc != 0) {
            log_warn("[q8b-sdhci] cmd-db RO map failed (rc=%d)\n", cdb_rc);
        }
    }

    s_prepared_profile = profile;
    return 0;
}

int aarch64_q8b_sdhci_prepare(const struct boot_context *boot)
{
    s_prepared_profile = NULL;
    s_smmu_mapped = false;
    s_gcc_mapped = false;
    s_rpmh_mapped = false;
    s_cmd_db_virt = NULL;

    const struct boot_q8b_sdhci_info *q8b = NULL;
    if (!boot || !boot_context_valid(boot))
        return -EINVAL;
    if ((boot->flags & BOOT_CONTEXT_HAS_EXT) == 0u)
        return 0;

    const void *ext_base = (const void *)(uintptr_t)boot->ext.phys;
    if (!boot_ext_validate_stream(ext_base, boot->ext.size)) {
        log_err("[q8b-sdhci] corrupt boot_ext stream\n");
        return -EINVAL;
    }

    uint32_t count = boot_ext_count(ext_base, boot->ext.size, BOOT_EXT_A64_Q8B_SDHCI);
    if (count == 0u)
        return 0;

    if (aarch64_q8b_sdhci_handoff_valid(boot, ext_base, &q8b) != BOOT_EXT_OK || !q8b) {
        log_err("[q8b-sdhci] invalid Q8B SDHCI boot_ext record\n");
        return -EINVAL;
    }

    const struct q8b_sdhci_profile *profile = q8b_sdhci_profile_lookup(q8b->profile_id);
    if (!profile) {
        log_warn("[q8b-sdhci] unknown profile_id=%u, skipping\n",
                 (unsigned)q8b->profile_id);
        return -ENODEV;
    }

    int rc = q8b_sdhci_prepare_profile(boot, profile);
    if (rc != 0) {
        log_warn("[q8b-sdhci] resource precheck/map failed (rc=%d)\n", rc);
    }
    return rc;
}
