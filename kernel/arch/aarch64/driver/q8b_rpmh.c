/* kernel/arch/aarch64/driver/q8b_rpmh.c — Qualcomm SC8280XP cmd-db & RPMh RSC VRM client */
#include <arch/aarch64/q8b_rpmh.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* ── cmd-db on-memory binary structures (little-endian) ───────────────── */

struct q8b_cmd_db_entry_hdr {
    uint8_t  id[Q8B_CMD_DB_ID_LEN];
    uint32_t priority[2];
    uint32_t addr;
    uint16_t len;
    uint16_t offset;
} __attribute__((packed));

struct q8b_cmd_db_rsc_hdr {
    uint16_t slv_id;
    uint16_t header_offset;
    uint16_t data_offset;
    uint16_t cnt;
    uint16_t version;
    uint16_t reserved[3];
} __attribute__((packed));

struct q8b_cmd_db_header {
    uint32_t version;
    uint8_t  magic[4];
    struct q8b_cmd_db_rsc_hdr header[Q8B_CMD_DB_MAX_SLV_ID];
    uint32_t check_sum;
    uint32_t reserved;
} __attribute__((packed));

_Static_assert(sizeof(struct q8b_cmd_db_entry_hdr) == 24u,
               "cmd-db entry_header must be 24 bytes");
_Static_assert(sizeof(struct q8b_cmd_db_rsc_hdr) == 16u,
               "cmd-db rsc_hdr must be 16 bytes");
_Static_assert(sizeof(struct q8b_cmd_db_header) == 144u,
               "cmd-db header must be 144 bytes");

static const uint8_t k_cmd_db_magic[4] = { 0xdbu, 0x30u, 0x03u, 0x0cu };

/* ── RPMh RSC register definitions (v2.7 & v3.0) ──────────────────────── */

#define Q8B_RSC_DRV_ID              0x00u
#define Q8B_RSC_MAJOR_VER_SHIFT     16u
#define Q8B_RSC_MAJOR_VER_MASK      0xFFu

#define Q8B_RSC_TCS_STRIDE          672u  /* 0x2A0 */
#define Q8B_RSC_IRQ_STATUS_OFF      0x04u
#define Q8B_RSC_IRQ_CLEAR_OFF       0x08u

#define Q8B_TCS_AMC_MODE_ENABLE     (1u << 16)
#define Q8B_TCS_AMC_MODE_TRIGGER    (1u << 24)

#define Q8B_CMD_MSGID_LEN           8u
#define Q8B_CMD_MSGID_RESP_REQ      (1u << 8)
#define Q8B_CMD_MSGID_WRITE         (1u << 16)
#define Q8B_CMD_STATUS_COMPL        (1u << 16)

#define Q8B_RPMH_SYNC_TIMEOUT_MS    20u
#define Q8B_RPMH_TX_TIMEOUT_MS      50u
#define Q8B_RPMH_POLL_STEP_US       10u

struct q8b_rsc_layout {
    uint32_t cmd_stride;
    uint32_t wait_for_cmpl;
    uint32_t control;
    uint32_t status;
    uint32_t cmd_enable;
    uint32_t cmd_msgid;
    uint32_t cmd_addr;
    uint32_t cmd_data;
    uint32_t cmd_status;
};

static const struct q8b_rsc_layout k_rsc_v2_7 = {
    .cmd_stride    = 20u,
    .wait_for_cmpl = 0x10u,
    .control       = 0x14u,
    .status        = 0x18u,
    .cmd_enable    = 0x1Cu,
    .cmd_msgid     = 0x30u,
    .cmd_addr      = 0x34u,
    .cmd_data      = 0x38u,
    .cmd_status    = 0x3Cu,
};

static const struct q8b_rsc_layout k_rsc_v3_0 = {
    .cmd_stride    = 24u,
    .wait_for_cmpl = 0x20u,
    .control       = 0x24u,
    .status        = 0x28u,
    .cmd_enable    = 0x2Cu,
    .cmd_msgid     = 0x34u,
    .cmd_addr      = 0x38u,
    .cmd_data      = 0x3Cu,
    .cmd_status    = 0x40u,
};

/* ── cmd-db lookup ────────────────────────────────────────────────────── */

int q8b_cmd_db_lookup_addr(const void *cmd_db, size_t size,
                           const char *res_id, uint32_t *addr_out)
{
    if (!cmd_db || !res_id || !addr_out || res_id[0] == '\0')
        return -EINVAL;
    if (size < sizeof(struct q8b_cmd_db_header))
        return -EINVAL;

    struct q8b_cmd_db_header hdr;
    memcpy(&hdr, cmd_db, sizeof(hdr));
    if (memcmp(hdr.magic, k_cmd_db_magic, sizeof(k_cmd_db_magic)) != 0)
        return -EINVAL;

    uint8_t key[Q8B_CMD_DB_ID_LEN];
    memset(key, 0, sizeof(key));
    for (size_t i = 0; i < Q8B_CMD_DB_ID_LEN && res_id[i] != '\0'; i++)
        key[i] = (uint8_t)res_id[i];

    const uint8_t *base = (const uint8_t *)cmd_db;
    const size_t data_base = sizeof(struct q8b_cmd_db_header);

    for (size_t s = 0; s < Q8B_CMD_DB_MAX_SLV_ID; s++) {
        uint16_t slv_id = hdr.header[s].slv_id;
        uint16_t cnt = hdr.header[s].cnt;
        uint16_t hdr_off = hdr.header[s].header_offset;
        if (slv_id == 0u || cnt == 0u)
            continue;

        size_t table_off = data_base + (size_t)hdr_off;
        size_t table_bytes = (size_t)cnt * sizeof(struct q8b_cmd_db_entry_hdr);
        if (table_off > size || table_bytes > size - table_off)
            continue;

        for (uint16_t j = 0; j < cnt; j++) {
            struct q8b_cmd_db_entry_hdr ent;
            memcpy(&ent, base + table_off + (size_t)j * sizeof(ent), sizeof(ent));
            if (memcmp(ent.id, key, Q8B_CMD_DB_ID_LEN) == 0) {
                if (ent.addr == 0u)
                    return -ENOENT;
                *addr_out = ent.addr;
                return 0;
            }
        }
    }

    return -ENOENT;
}

int q8b_cmd_db_lookup_vrm(const void *cmd_db, size_t size,
                          const char *primary_id, const char *fallback_id,
                          uint32_t *addr_out)
{
    if (!primary_id || !addr_out)
        return -EINVAL;

    int rc = q8b_cmd_db_lookup_addr(cmd_db, size, primary_id, addr_out);
    if (rc == 0 || !fallback_id || fallback_id[0] == '\0')
        return rc;
    if (rc != -ENOENT)
        return rc;

    return q8b_cmd_db_lookup_addr(cmd_db, size, fallback_id, addr_out);
}

/* ── RPMh RSC Active-Only AMC client ──────────────────────────────────── */

static bool rpmh_timed_out(const struct q8b_rpmh_io *io, uint64_t start_ms,
                           uint32_t timeout_ms, uint32_t *iters)
{
    if (io->now_ms) {
        uint64_t now = io->now_ms(io->ctx);
        if (now >= start_ms && (now - start_ms) >= (uint64_t)timeout_ms)
            return true;
    }
    (*iters)++;
    if (*iters > (timeout_ms * 100u + 1000u))
        return true;
    return false;
}

static int rpmh_write_reg_sync(const struct q8b_rpmh_io *io, uint32_t reg_off,
                               uint32_t val)
{
    io->write32(io->ctx, reg_off, val);
    uint64_t start = io->now_ms ? io->now_ms(io->ctx) : 0ULL;
    uint32_t iters = 0u;
    while (io->read32(io->ctx, reg_off) != val) {
        if (rpmh_timed_out(io, start, Q8B_RPMH_SYNC_TIMEOUT_MS, &iters))
            return -ETIMEDOUT;
        if (io->udelay)
            io->udelay(io->ctx, Q8B_RPMH_POLL_STEP_US);
    }
    return 0;
}

static int rpmh_tcs_set_trigger(const struct q8b_rpmh_io *io,
                                uint32_t ctrl_off,
                                bool trigger)
{
    uint32_t ctrl = io->read32(io->ctx, ctrl_off);
    ctrl &= ~Q8B_TCS_AMC_MODE_TRIGGER;
    int rc = rpmh_write_reg_sync(io, ctrl_off, ctrl);
    if (rc != 0)
        return rc;

    ctrl &= ~Q8B_TCS_AMC_MODE_ENABLE;
    rc = rpmh_write_reg_sync(io, ctrl_off, ctrl);
    if (rc != 0)
        return rc;

    if (trigger) {
        ctrl = Q8B_TCS_AMC_MODE_ENABLE;
        rc = rpmh_write_reg_sync(io, ctrl_off, ctrl);
        if (rc != 0)
            return rc;
        io->write32(io->ctx, ctrl_off, ctrl | Q8B_TCS_AMC_MODE_TRIGGER);
    }
    return 0;
}

static bool rpmh_all_cmds_complete(const struct q8b_rpmh_io *io,
                                   const struct q8b_rsc_layout *lay,
                                   uint32_t tcs_base,
                                   size_t num_cmds)
{
    for (size_t i = 0; i < num_cmds; i++) {
        uint32_t off = tcs_base + lay->cmd_status + (uint32_t)i * lay->cmd_stride;
        if ((io->read32(io->ctx, off) & Q8B_CMD_STATUS_COMPL) == 0u)
            return false;
    }
    return true;
}

int q8b_rpmh_send_active(const struct q8b_rpmh_io *io,
                         const struct q8b_rpmh_cmd *cmds,
                         size_t num_cmds)
{
    if (!io || !io->read32 || !io->write32 || !cmds ||
        num_cmds == 0u || num_cmds > Q8B_RPMH_MAX_CMDS) {
        return -EINVAL;
    }

    uint32_t rsc_id = io->read32(io->ctx, Q8B_RSC_DRV_ID);
    uint32_t major = (rsc_id >> Q8B_RSC_MAJOR_VER_SHIFT) & Q8B_RSC_MAJOR_VER_MASK;
    const struct q8b_rsc_layout *lay = (major >= 3u) ? &k_rsc_v3_0 : &k_rsc_v2_7;

    uint32_t tcs_off = io->tcs_offset ? io->tcs_offset : Q8B_RPMH_SC8280XP_TCS_OFF;
    /* Use ACTIVE_TCS 0 (first active TCS on apps_rsc DRV2) */
    uint32_t tcs_base = tcs_off;
    uint32_t ctrl_off = tcs_base + lay->control;
    uint32_t stat_off = tcs_base + lay->status;
    uint32_t en_off   = tcs_base + lay->cmd_enable;

    /* 1. Wait until TCS 0 is idle (RSC_DRV_STATUS != 0) */
    uint64_t start = io->now_ms ? io->now_ms(io->ctx) : 0ULL;
    uint32_t iters = 0u;
    while (io->read32(io->ctx, stat_off) == 0u) {
        if (rpmh_timed_out(io, start, Q8B_RPMH_TX_TIMEOUT_MS, &iters))
            return -EBUSY;
        if (io->udelay)
            io->udelay(io->ctx, Q8B_RPMH_POLL_STEP_US);
    }

    /* 2. Clear any stale TCS 0 completion status and command enable mask */
    io->write32(io->ctx, tcs_off + Q8B_RSC_IRQ_CLEAR_OFF, 1u);
    int rc = rpmh_write_reg_sync(io, en_off, 0u);
    if (rc != 0)
        return rc;

    /* 3. Program commands and wait-for-completion mask */
    uint32_t mask = (1u << num_cmds) - 1u;
    uint32_t msgid = Q8B_CMD_MSGID_LEN | Q8B_CMD_MSGID_WRITE | Q8B_CMD_MSGID_RESP_REQ;

    io->write32(io->ctx, tcs_base + lay->wait_for_cmpl, mask);
    for (size_t i = 0; i < num_cmds; i++) {
        uint32_t stride = (uint32_t)i * lay->cmd_stride;
        io->write32(io->ctx, tcs_base + lay->cmd_msgid + stride, msgid);
        io->write32(io->ctx, tcs_base + lay->cmd_addr + stride, cmds[i].addr);
        io->write32(io->ctx, tcs_base + lay->cmd_data + stride, cmds[i].data);
    }
    io->write32(io->ctx, en_off, mask);

    /* 4. Trigger AMC mode transfer */
    rc = rpmh_tcs_set_trigger(io, ctrl_off, true);
    if (rc != 0)
        return rc;

    /* 5. Poll for completion (IRQ_STATUS bit 0 or STATUS idle + CMD_STATUS_COMPL) */
    start = io->now_ms ? io->now_ms(io->ctx) : 0ULL;
    iters = 0u;
    for (;;) {
        uint32_t irq_st = io->read32(io->ctx, tcs_off + Q8B_RSC_IRQ_STATUS_OFF);
        if ((irq_st & 1u) != 0u)
            break;
        uint32_t tcs_st = io->read32(io->ctx, stat_off);
        if (tcs_st != 0u && rpmh_all_cmds_complete(io, lay, tcs_base, num_cmds))
            break;
        if (rpmh_timed_out(io, start, Q8B_RPMH_TX_TIMEOUT_MS, &iters)) {
            (void)rpmh_tcs_set_trigger(io, ctrl_off, false);
            io->write32(io->ctx, en_off, 0u);
            io->write32(io->ctx, tcs_off + Q8B_RSC_IRQ_CLEAR_OFF, 1u);
            return -ETIMEDOUT;
        }
        if (io->udelay)
            io->udelay(io->ctx, Q8B_RPMH_POLL_STEP_US);
    }

    /* 6. Disarm AMC trigger/enable and reclaim TCS 0 */
    (void)rpmh_tcs_set_trigger(io, ctrl_off, false);
    io->write32(io->ctx, en_off, 0u);
    io->write32(io->ctx, tcs_off + Q8B_RSC_IRQ_CLEAR_OFF, 1u);
    return 0;
}

int q8b_rpmh_vreg_set(const struct q8b_rpmh_io *io,
                      uint32_t vrm_addr,
                      bool enable,
                      uint32_t voltage_mv,
                      uint32_t mode)
{
    if (!io || vrm_addr == 0u)
        return -EINVAL;

    if (!enable) {
        struct q8b_rpmh_cmd cmd = {
            .addr = vrm_addr + Q8B_RPMH_VRM_REG_ENABLE,
            .data = 0u,
        };
        return q8b_rpmh_send_active(io, &cmd, 1u);
    }

    if (voltage_mv == 0u || voltage_mv > Q8B_RPMH_VRM_VOLTAGE_MASK)
        return -EINVAL;

    struct q8b_rpmh_cmd cmds[3] = {
        {
            .addr = vrm_addr + Q8B_RPMH_VRM_REG_VOLTAGE,
            .data = voltage_mv & Q8B_RPMH_VRM_VOLTAGE_MASK,
        },
        {
            .addr = vrm_addr + Q8B_RPMH_VRM_REG_MODE,
            .data = mode & Q8B_RPMH_VRM_MODE_MASK,
        },
        {
            .addr = vrm_addr + Q8B_RPMH_VRM_REG_ENABLE,
            .data = 1u,
        },
    };
    return q8b_rpmh_send_active(io, cmds, 3u);
}
