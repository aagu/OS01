#ifndef ARCH_AARCH64_Q8B_RPMH_H
#define ARCH_AARCH64_Q8B_RPMH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Qualcomm Command DB (cmd-db) constants */
#define Q8B_CMD_DB_MAX_SLV_ID       8u
#define Q8B_CMD_DB_ID_LEN           8u

/* Qualcomm RPMh VRM regulator register offsets (added to cmd-db VRM base addr) */
#define Q8B_RPMH_VRM_REG_VOLTAGE    0x0u
#define Q8B_RPMH_VRM_REG_ENABLE     0x4u
#define Q8B_RPMH_VRM_REG_MODE       0x8u

#define Q8B_RPMH_VRM_VOLTAGE_MASK   0x1FFFu
#define Q8B_RPMH_VRM_ENABLE_MASK    0x1u
#define Q8B_RPMH_VRM_MODE_MASK      0x7u

/* PMIC4 / PMIC5 LDO High-Power Mode encoding */
#define Q8B_RPMH_LDO_MODE_HPM       7u

/* Default SC8280XP apps_rsc DRV2 TCS offset */
#define Q8B_RPMH_SC8280XP_TCS_OFF   0x0D00u

/* Maximum commands submitted in one synchronous Active-Only AMC TCS batch */
#define Q8B_RPMH_MAX_CMDS           4u

struct q8b_rpmh_cmd {
    uint32_t addr;
    uint32_t data;
};

struct q8b_rpmh_io {
    void *ctx;
    uint32_t (*read32)(void *ctx, uint32_t off);
    void (*write32)(void *ctx, uint32_t off, uint32_t val);
    void (*udelay)(void *ctx, uint32_t us);
    uint64_t (*now_ms)(void *ctx);
    uint32_t tcs_offset;
};

/*
 * Parse the Qualcomm cmd-db shared memory image and resolve a resource ID
 * (up to 8 ASCII chars, NUL-padded, e.g. "ldoc9", "ldoc6") to its 20-bit
 * RPMh accelerator address.
 * Returns 0 on success, -ENOENT if absent, -EINVAL on invalid/corrupt header.
 */
int q8b_cmd_db_lookup_addr(const void *cmd_db, size_t size,
                           const char *res_id, uint32_t *addr_out);

/*
 * Lookup a VRM regulator address trying primary_id (e.g. "ldoc9") first and
 * optional fallback_id (e.g. "L9c") if primary_id is not found.
 */
int q8b_cmd_db_lookup_vrm(const void *cmd_db, size_t size,
                          const char *primary_id, const char *fallback_id,
                          uint32_t *addr_out);

/*
 * Synchronously submit 1..Q8B_RPMH_MAX_CMDS Active-Only write commands on
 * apps_rsc ACTIVE_TCS 0 (AMC mode) and poll until completion.
 * Automatically detects RSC v2.7 vs v3.0 register layout via RSC_DRV_ID.
 */
int q8b_rpmh_send_active(const struct q8b_rpmh_io *io,
                         const struct q8b_rpmh_cmd *cmds,
                         size_t num_cmds);

/*
 * Program an RPMh VRM regulator (enable/disable, voltage in mV, LDO mode).
 * When enable == true, votes voltage, mode, and enable=1 in one AMC batch.
 * When enable == false, votes enable=0.
 */
int q8b_rpmh_vreg_set(const struct q8b_rpmh_io *io,
                      uint32_t vrm_addr,
                      bool enable,
                      uint32_t voltage_mv,
                      uint32_t mode);

#endif /* ARCH_AARCH64_Q8B_RPMH_H */
