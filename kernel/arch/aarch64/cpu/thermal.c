/* kernel/arch/aarch64/cpu/thermal.c — AArch64 SoC thermal backends & 1 Hz BSP sampler
 *
 * Supported read-only MMIO backends:
 *   1. Raspberry Pi 5 (BCM2712 AVS RO monitor, discovered via DTB)
 *   2. Radxa Dragon Q8B (Qualcomm SC8280XP TSENS v2 tsens0, discovered via ACPI)
 */
#include <arch/aarch64/thermal_dtb.h>
#include <arch/aarch64/boot_mmio.h>
#include <arch/clocksource.h>
#include <arch/mmu.h>
#include <acpi/acpi_thermal.h>
#include <arch/thermal.h>
#include <errno.h>
#include <log/log.h>
#include <sched/task.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define THERMAL_WORKER_PERIOD_NS UINT64_C(1000000000) /* 1 s (1 Hz) */

enum aarch64_thermal_backend {
    AARCH64_THERMAL_BACKEND_NONE = 0,
    AARCH64_THERMAL_BACKEND_BCM2712,
    AARCH64_THERMAL_BACKEND_QCOM_TSENS_V2,
    AARCH64_THERMAL_BACKEND_ACPI_TZ,
};

static enum aarch64_thermal_backend        s_backend;
static bool                                s_mmio_mapped;
static volatile const uint8_t             *s_mmio_va;
static volatile const uint8_t             *s_srot_va;
static struct aarch64_bcm2712_thermal_desc s_desc;
static struct aarch64_qcom_tsens_desc      s_qcom_desc;
static uint16_t                            s_qcom_active_mask;
static bool                                s_backend_armed;
static int                                 s_worker_started;

static const char *thermal_backend_name(void)
{
    enum aarch64_thermal_backend b = __atomic_load_n(&s_backend, __ATOMIC_ACQUIRE);
    if (b == AARCH64_THERMAL_BACKEND_BCM2712)
        return "bcm2712";
    if (b == AARCH64_THERMAL_BACKEND_QCOM_TSENS_V2)
        return "qcom-tsens";
    if (b == AARCH64_THERMAL_BACKEND_ACPI_TZ)
        return "acpi-tz";
    return "none";
}

int aarch64_thermal_prepare(const struct boot_context *ctx)
{
    s_backend = AARCH64_THERMAL_BACKEND_NONE;
    s_mmio_mapped = false;
    s_mmio_va = NULL;
    s_srot_va = NULL;
    s_qcom_active_mask = 0U;
    s_backend_armed = false;
    memset(&s_desc, 0, sizeof(s_desc));
    memset(&s_qcom_desc, 0, sizeof(s_qcom_desc));

    const struct aarch64_bcm2712_thermal_desc *desc = aarch64_bcm2712_thermal_desc_get();
    if (desc && desc->valid) {
        if (desc->mmio_size < BCM2712_AVS_MIN_MMIO_SIZE ||
            desc->status_offset > desc->mmio_size - 4ULL) {
            log_warn("[thermal] bcm2712 invalid MMIO window size=0x%lx off=0x%x, skipping\n",
                     (unsigned long)desc->mmio_size, (unsigned)desc->status_offset);
            return 0;
        }

        struct aarch64_boot_mmio_ctx mmio_ctx;
        int rc = aarch64_boot_mmio_ctx_init(ctx, &mmio_ctx);
        if (rc != 0) {
            log_warn("[thermal] bcm2712 invalid boot memory map (%d), skipping\n", rc);
            return 0;
        }

        rc = aarch64_boot_mmio_map(&mmio_ctx, desc->mmio_pa, desc->mmio_size);
        if (rc != 0) {
            log_warn("[thermal] bcm2712 failed to map MMIO pa=0x%lx size=0x%lx (%d), skipping\n",
                     (unsigned long)desc->mmio_pa, (unsigned long)desc->mmio_size, rc);
            return 0;
        }

        s_desc = *desc;
        s_mmio_va = (volatile const uint8_t *)(uintptr_t)(ARCH_PAGE_OFFSET + desc->mmio_pa);
        s_backend = AARCH64_THERMAL_BACKEND_BCM2712;
        s_mmio_mapped = true;
        return 0;
    }

    const struct aarch64_qcom_tsens_desc *qdesc = aarch64_qcom_tsens_desc_get();
    if (qdesc && qdesc->valid) {
        if (qdesc->tm_size < QCOM_TSENS_V2_TM_MIN_MMIO_SIZE ||
            qdesc->srot_size < QCOM_TSENS_V2_SROT_MIN_MMIO_SIZE ||
            qdesc->sensor_mask == 0U) {
            log_warn("[thermal] qcom-tsens invalid descriptor tm_sz=0x%lx srot_sz=0x%lx mask=0x%x, skipping\n",
                     (unsigned long)qdesc->tm_size,
                     (unsigned long)qdesc->srot_size,
                     (unsigned)qdesc->sensor_mask);
            return 0;
        }

        struct aarch64_boot_mmio_ctx mmio_ctx;
        int rc = aarch64_boot_mmio_ctx_init(ctx, &mmio_ctx);
        if (rc != 0) {
            log_warn("[thermal] qcom-tsens invalid boot memory map (%d), skipping\n", rc);
            return 0;
        }

        rc = aarch64_boot_mmio_map(&mmio_ctx, qdesc->srot_pa, qdesc->srot_size);
        if (rc != 0) {
            log_warn("[thermal] qcom-tsens failed to map SROT pa=0x%lx size=0x%lx (%d), skipping\n",
                     (unsigned long)qdesc->srot_pa, (unsigned long)qdesc->srot_size, rc);
            return 0;
        }

        rc = aarch64_boot_mmio_map(&mmio_ctx, qdesc->tm_pa, qdesc->tm_size);
        if (rc != 0) {
            log_warn("[thermal] qcom-tsens failed to map TM pa=0x%lx size=0x%lx (%d), skipping\n",
                     (unsigned long)qdesc->tm_pa, (unsigned long)qdesc->tm_size, rc);
            return 0;
        }

        s_qcom_desc = *qdesc;
        s_mmio_va = (volatile const uint8_t *)(uintptr_t)(ARCH_PAGE_OFFSET + qdesc->tm_pa);
        s_srot_va = (volatile const uint8_t *)(uintptr_t)(ARCH_PAGE_OFFSET + qdesc->srot_pa);
        s_backend = AARCH64_THERMAL_BACKEND_QCOM_TSENS_V2;
        s_mmio_mapped = true;
        return 0;
    }

    return 0;
}

int arch_thermal_init(void)
{
    if (!s_mmio_mapped || !s_mmio_va || s_backend == AARCH64_THERMAL_BACKEND_NONE) {
        s_backend_armed = false;
        return 0;
    }

    if (s_backend == AARCH64_THERMAL_BACKEND_BCM2712) {
        if (!s_desc.valid) {
            s_backend_armed = false;
            return 0;
        }
        __atomic_store_n(&s_backend_armed, true, __ATOMIC_RELEASE);
        log_info("[thermal] bcm2712 avs-monitor armed pa=0x%lx size=0x%lx slope=%d offset=%d\n",
                 (unsigned long)s_desc.mmio_pa,
                 (unsigned long)s_desc.mmio_size,
                 (int)s_desc.slope,
                 (int)s_desc.offset);
        return 0;
    }

    if (s_backend == AARCH64_THERMAL_BACKEND_QCOM_TSENS_V2) {
        if (!s_qcom_desc.valid || !s_srot_va) {
            s_backend_armed = false;
            return 0;
        }

        uint32_t hw_ver = *(volatile const uint32_t *)(s_srot_va + QCOM_TSENS_V2_SROT_HW_VER_OFF);
        __asm__ __volatile__("dsb ld" ::: "memory");
        uint32_t ctrl = *(volatile const uint32_t *)(s_srot_va + QCOM_TSENS_V2_SROT_CTRL_OFF);
        __asm__ __volatile__("dsb ld" ::: "memory");

        uint16_t active_mask = 0U;
        int rc = aarch64_qcom_tsens_v2_validate_srot(hw_ver, ctrl,
                                                     s_qcom_desc.sensor_mask,
                                                     &active_mask);
        if (rc != 0) {
            s_backend_armed = false;
            log_warn("[thermal] qcom-tsens SROT validation failed rc=%d ver=0x%x ctrl=0x%x\n",
                     rc, (unsigned)hw_ver, (unsigned)ctrl);
            return 0;
        }

        s_qcom_active_mask = active_mask;
        __atomic_store_n(&s_backend_armed, true, __ATOMIC_RELEASE);
        log_info("[thermal] qcom-tsens v%u.%u.%u armed tm=0x%lx srot=0x%lx mask=0x%x\n",
                 (unsigned)((hw_ver >> 28) & 0xFU),
                 (unsigned)((hw_ver >> 16) & 0xFFFU),
                 (unsigned)(hw_ver & 0xFFFFU),
                 (unsigned long)s_qcom_desc.tm_pa,
                 (unsigned long)s_qcom_desc.srot_pa,
                 (unsigned)s_qcom_active_mask);
        return 0;
    }

    s_backend_armed = false;
    return 0;
}

static void thermal_read_bcm2712(struct thermal_sample *out)
{
    uint32_t reg_val = *(volatile const uint32_t *)(s_mmio_va + s_desc.status_offset);
    __asm__ __volatile__("dsb ld" ::: "memory");

    out->source     = THERMAL_SOURCE_SOC_SENSOR;
    out->sampled_ns = arch_clocksource_read_ns();
    out->cpu_id     = 0;

    int32_t temp_mc = 0;
    int rc = aarch64_bcm2712_thermal_decode(reg_val, s_desc.slope, s_desc.offset, &temp_mc);
    if (rc == 0) {
        out->temp_mc = temp_mc;
        out->state   = THERMAL_OK;
        out->reason  = THERMAL_REASON_NONE;
    } else if (rc == -EAGAIN) {
        out->temp_mc = 0;
        out->state   = THERMAL_INVALID;
        out->reason  = THERMAL_REASON_NOT_READY;
    } else if (rc == -EIO) {
        out->temp_mc = 0;
        out->state   = THERMAL_READ_ERROR;
        out->reason  = THERMAL_REASON_READING;
    } else {
        out->temp_mc = 0;
        out->state   = THERMAL_INVALID;
        out->reason  = THERMAL_REASON_READING;
    }
}

static int thermal_read_qcom_sensor(unsigned hw_id, int32_t *temp_mc)
{
    uint32_t off = QCOM_TSENS_V2_TM_SN_STATUS_OFF + (hw_id * 4U);
    uint32_t samples[QCOM_TSENS_V2_MAX_READ_RETRY];

    for (unsigned i = 0; i < QCOM_TSENS_V2_MAX_READ_RETRY; ++i) {
        uint32_t st = *(volatile const uint32_t *)(s_mmio_va + off);
        __asm__ __volatile__("dsb ld" ::: "memory");
        samples[i] = st;

        int rc = aarch64_qcom_tsens_v2_decode_status(st, temp_mc);
        if (rc == 0 || rc == -EIO)
            return rc;
    }

    return aarch64_qcom_tsens_v2_decode_samples(samples, temp_mc);
}

static void thermal_read_qcom_tsens_v2(struct thermal_sample *out)
{
    bool io_err = false;
    unsigned ok_count = 0U;
    int32_t max_temp_mc = 0;

    for (unsigned hw_id = 0; hw_id < QCOM_TSENS_V2_MAX_SENSORS; ++hw_id) {
        if ((s_qcom_active_mask & (1U << hw_id)) == 0U)
            continue;

        int32_t sensor_mc = 0;
        int rc = thermal_read_qcom_sensor(hw_id, &sensor_mc);
        if (rc == 0) {
            if (ok_count == 0U || sensor_mc > max_temp_mc)
                max_temp_mc = sensor_mc;
            ok_count++;
        } else if (rc == -EIO) {
            io_err = true;
            break;
        }
    }

    out->source     = THERMAL_SOURCE_SOC_SENSOR;
    out->sampled_ns = arch_clocksource_read_ns();
    out->cpu_id     = 0;

    if (io_err) {
        out->temp_mc = 0;
        out->state   = THERMAL_READ_ERROR;
        out->reason  = THERMAL_REASON_READING;
    } else if (ok_count > 0U) {
        out->temp_mc = max_temp_mc;
        out->state   = THERMAL_OK;
        out->reason  = THERMAL_REASON_NONE;
    } else {
        out->temp_mc = 0;
        out->state   = THERMAL_INVALID;
        out->reason  = THERMAL_REASON_NOT_READY;
    }
}

static void thermal_read_acpi_tz(struct thermal_sample *out)
{
    out->source     = THERMAL_SOURCE_SOC_SENSOR;
    out->sampled_ns = arch_clocksource_read_ns();
    out->cpu_id     = 0;

    int32_t temp_mc = 0;
    int rc = acpi_thermal_read_max_mc(&temp_mc);
    if (rc == 0) {
        out->temp_mc = temp_mc;
        out->state   = THERMAL_OK;
        out->reason  = THERMAL_REASON_NONE;
    } else if (rc == -EAGAIN) {
        out->temp_mc = 0;
        out->state   = THERMAL_INVALID;
        out->reason  = THERMAL_REASON_NOT_READY;
    } else {
        out->temp_mc = 0;
        out->state   = THERMAL_READ_ERROR;
        out->reason  = THERMAL_REASON_READING;
    }
}

void arch_thermal_read(struct thermal_sample *out)
{
    if (!out)
        return;

    memset(out, 0, sizeof(*out));

    if (!__atomic_load_n(&s_backend_armed, __ATOMIC_ACQUIRE)) {
        out->temp_mc    = 0;
        out->sampled_ns = arch_clocksource_read_ns();
        out->state      = THERMAL_UNSUPPORTED;
        out->reason     = THERMAL_REASON_BACKEND_UNAVAILABLE;
        out->source     = THERMAL_SOURCE_NONE;
        out->cpu_id     = 0;
        return;
    }

    enum aarch64_thermal_backend backend = __atomic_load_n(&s_backend, __ATOMIC_ACQUIRE);

    if (backend == AARCH64_THERMAL_BACKEND_BCM2712) {
        if (!s_mmio_va) {
            out->sampled_ns = arch_clocksource_read_ns();
            out->state      = THERMAL_READ_ERROR;
            out->reason     = THERMAL_REASON_READING;
            out->source     = THERMAL_SOURCE_SOC_SENSOR;
            return;
        }
        thermal_read_bcm2712(out);
        return;
    }

    if (backend == AARCH64_THERMAL_BACKEND_QCOM_TSENS_V2) {
        if (!s_mmio_va) {
            out->sampled_ns = arch_clocksource_read_ns();
            out->state      = THERMAL_READ_ERROR;
            out->reason     = THERMAL_REASON_READING;
            out->source     = THERMAL_SOURCE_SOC_SENSOR;
            return;
        }
        thermal_read_qcom_tsens_v2(out);
        return;
    }

    if (backend == AARCH64_THERMAL_BACKEND_ACPI_TZ) {
        thermal_read_acpi_tz(out);
        return;
    }

    out->temp_mc    = 0;
    out->sampled_ns = arch_clocksource_read_ns();
    out->state      = THERMAL_UNSUPPORTED;
    out->reason     = THERMAL_REASON_BACKEND_UNAVAILABLE;
    out->source     = THERMAL_SOURCE_NONE;
    out->cpu_id     = 0;
}

static bool thermal_wake_check(struct task_struct *waiter)
{
    return arch_clocksource_read_ns() >= waiter->wakeup_ns;
}

static void thermal_sleep_ns(uint64_t duration_ns)
{
    uint64_t target_ns = arch_clocksource_read_ns() + duration_ns;
    current->wakeup_ns = target_ns;
    do {
        blocker_wait(thermal_wake_check, BLOCKER_NANOSLEEP, false);
    } while (arch_clocksource_read_ns() < target_ns);
    current->wakeup_ns = 0;
}

static uint64_t aarch64_thermal_worker_fn(uint64_t arg)
{
    (void)arg;
    for (;;) {
        thermal_sleep_ns(THERMAL_WORKER_PERIOD_NS);
        thermal_publish(0);
    }
}

int arch_thermal_on_acpi_ready(void)
{
    if (__atomic_load_n(&s_backend_armed, __ATOMIC_ACQUIRE))
        return 0;
    if (!acpi_thermal_available())
        return 0;

    __atomic_store_n(&s_backend, AARCH64_THERMAL_BACKEND_ACPI_TZ, __ATOMIC_RELEASE);
    __atomic_store_n(&s_backend_armed, true, __ATOMIC_RELEASE);
    log_info("[thermal] acpi-tz armed (%u ThermalZone(s))\n",
             (unsigned)acpi_thermal_zone_count());

    thermal_publish(0);
    return arch_thermal_start_worker();
}

int arch_thermal_start_worker(void)
{
    if (s_worker_started)
        return 0;
    if (!__atomic_load_n(&s_backend_armed, __ATOMIC_ACQUIRE))
        return 0;

    int pid = kernel_thread_on_cpu(aarch64_thermal_worker_fn, 0, 0);
    if (pid < 0) {
        struct thermal_sample err;
        memset(&err, 0, sizeof(err));
        err.temp_mc    = 0;
        err.sampled_ns = arch_clocksource_read_ns();
        err.state      = THERMAL_READ_ERROR;
        err.reason     = THERMAL_REASON_WORKER_START;
        err.source     = THERMAL_SOURCE_SOC_SENSOR;
        err.cpu_id     = 0;
        thermal_publish_sample(0, &err);
        log_warn("[thermal] %s BSP worker start failed rc=%d\n",
                 thermal_backend_name(), pid);
        return pid;
    }

    s_worker_started = 1;
    log_info("[thermal] %s BSP worker started, pid=%d\n",
             thermal_backend_name(), pid);
    return 0;
}
