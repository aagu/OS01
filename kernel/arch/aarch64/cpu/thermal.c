/* kernel/arch/aarch64/cpu/thermal.c — BCM2712 AVS RO thermal backend & 1 Hz BSP sampler */
#include <arch/aarch64/thermal_dtb.h>
#include <arch/aarch64/boot_mmio.h>
#include <arch/clocksource.h>
#include <arch/mmu.h>
#include <arch/thermal.h>
#include <errno.h>
#include <log/log.h>
#include <sched/task.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define THERMAL_WORKER_PERIOD_NS UINT64_C(1000000000) /* 1 s (1 Hz) */

static bool                                s_mmio_mapped;
static volatile const uint8_t             *s_mmio_va;
static struct aarch64_bcm2712_thermal_desc s_desc;
static bool                                s_backend_armed;
static int                                 s_worker_started;

int aarch64_thermal_prepare(const struct boot_context *ctx)
{
    s_mmio_mapped = false;
    s_mmio_va = NULL;
    memset(&s_desc, 0, sizeof(s_desc));

    const struct aarch64_bcm2712_thermal_desc *desc = aarch64_bcm2712_thermal_desc_get();
    if (!desc || !desc->valid)
        return 0;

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
    s_mmio_mapped = true;
    return 0;
}

int arch_thermal_init(void)
{
    if (!s_mmio_mapped || !s_desc.valid || !s_mmio_va) {
        s_backend_armed = false;
        return 0;
    }

    s_backend_armed = true;
    log_info("[thermal] bcm2712 avs-monitor armed pa=0x%lx size=0x%lx slope=%d offset=%d\n",
             (unsigned long)s_desc.mmio_pa,
             (unsigned long)s_desc.mmio_size,
             (int)s_desc.slope,
             (int)s_desc.offset);
    return 0;
}

void arch_thermal_read(struct thermal_sample *out)
{
    if (!out)
        return;

    memset(out, 0, sizeof(*out));

    if (!s_backend_armed || !s_mmio_va) {
        out->temp_mc    = 0;
        out->sampled_ns = arch_clocksource_read_ns();
        out->state      = THERMAL_UNSUPPORTED;
        out->reason     = THERMAL_REASON_BACKEND_UNAVAILABLE;
        out->source     = THERMAL_SOURCE_NONE;
        out->cpu_id     = 0;
        return;
    }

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

int arch_thermal_start_worker(void)
{
    if (s_worker_started)
        return 0;
    if (!s_backend_armed)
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
        log_warn("[thermal] bcm2712 BSP worker start failed rc=%d\n", pid);
        return pid;
    }

    s_worker_started = 1;
    log_info("[thermal] bcm2712 BSP worker started, pid=%d\n", pid);
    return 0;
}
