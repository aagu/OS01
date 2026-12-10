/*
 * kernel/arch/aarch64/driver/bcm2835_mbox.c
 *
 * BCM2835 / BCM2712 VideoCore Property Mailbox transport for AArch64 (RPi 5).
 * Maps MMIO during arch_boot_controllers() (before SMP/VMM Gate), allocates a
 * single exclusive low-1GiB 4 KiB DMA page, performs CTR_EL0.DminLine-aligned
 * D-cache maintenance, and executes Channel 8 property calls with a 500 ms
 * timeout.
 */

#include <arch/aarch64/bcm2835_mbox.h>
#include <arch/aarch64/boot_mmio.h>
#include <arch/aarch64/dtb.h>
#include <arch/clocksource.h>
#include <arch/cpu.h>
#include <arch/aarch64/task_arch.h>
#include <errno.h>
#include <log/log.h>
#include <memory/memory.h>
#include <memory/pmm.h>
#include <sync/mutex.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define BCM2835_MBOX0_READ      0x00U
#define BCM2835_MBOX0_STATUS    0x18U
#define BCM2835_MBOX1_WRITE     0x20U
#define BCM2835_MBOX1_STATUS    0x38U

#define BCM2835_MBOX_FULL       0x80000000U
#define BCM2835_MBOX_EMPTY      0x40000000U

#define BCM2835_MBOX_CH_PROP    8U
#define BCM2835_MBOX_RESP_OK    0x80000000U

#define BCM2835_MBOX_DMA_MIN_PA     UINT64_C(0x00100000)
#define BCM2835_MBOX_DMA_LIMIT_PA   UINT64_C(0x3F000000)
#define BCM2835_MBOX_DMA_MAX_PA     UINT64_C(0x40000000)
#define BCM2835_MBOX_BUS_ALIAS      UINT64_C(0xC0000000)

#define BCM2835_MBOX_MIN_WORDS      4U
#define BCM2835_MBOX_MAX_WORDS      40U
#define BCM2835_MBOX_DRAIN_LIMIT    64U
#define BCM2835_MBOX_TIMEOUT_NS     UINT64_C(500000000) /* 500 ms */

static volatile uint8_t *s_mbox_va = NULL;
static uint64_t          s_dma_pa = 0ULL;
static uint32_t         *s_dma_va = NULL;
static mutex_t           s_mbox_lock;
static bool              s_mbox_ready = false;

static inline uint32_t mbox_read32(uint32_t off)
{
    uint32_t val = *(const volatile uint32_t *)(s_mbox_va + off);
    __asm__ __volatile__("dsb ld" ::: "memory");
    return val;
}

static inline void mbox_write32(uint32_t off, uint32_t val)
{
    __asm__ __volatile__("dsb st" ::: "memory");
    *(volatile uint32_t *)(s_mbox_va + off) = val;
    __asm__ __volatile__("dsb st" ::: "memory");
}

static inline size_t mbox_dcache_line_size(void)
{
    uint64_t ctr = 0ULL;
    __asm__ __volatile__("mrs %0, ctr_el0" : "=r"(ctr));
    uint32_t log2_words = (uint32_t)((ctr >> 16) & 0xFU);
    return (size_t)4U << log2_words;
}

static void mbox_dcache_clean_invalidate(void *buf, size_t bytes)
{
    size_t line = mbox_dcache_line_size();
    uintptr_t start = (uintptr_t)buf & ~(uintptr_t)(line - 1U);
    uintptr_t end   = ((uintptr_t)buf + bytes + line - 1U) & ~(uintptr_t)(line - 1U);
    for (uintptr_t addr = start; addr < end; addr += line) {
        __asm__ __volatile__("dc civac, %0" :: "r"(addr) : "memory");
    }
    __asm__ __volatile__("dsb sy" ::: "memory");
}

static void mbox_dcache_invalidate(void *buf, size_t bytes)
{
    size_t line = mbox_dcache_line_size();
    uintptr_t start = (uintptr_t)buf & ~(uintptr_t)(line - 1U);
    uintptr_t end   = ((uintptr_t)buf + bytes + line - 1U) & ~(uintptr_t)(line - 1U);
    for (uintptr_t addr = start; addr < end; addr += line) {
        __asm__ __volatile__("dc ivac, %0" :: "r"(addr) : "memory");
    }
    __asm__ __volatile__("dsb sy" ::: "memory");
}

int aarch64_bcm2835_mbox_prepare(const struct boot_context *ctx)
{
    uint64_t base = dtb_mbox_base();
    uint64_t size = dtb_mbox_size();

    if (base == 0ULL || size < 0x40ULL) {
        return 0;
    }

    if (!ctx) {
        return -EINVAL;
    }

    struct aarch64_boot_mmio_ctx mmio;
    int rc = aarch64_boot_mmio_ctx_init(ctx, &mmio);
    if (rc != 0) {
        log_warn("[bcm2835-mbox] boot mmio ctx init failed (rc=%d)\n", rc);
        return rc;
    }

    rc = aarch64_boot_mmio_map(&mmio, base, size);
    if (rc != 0) {
        log_warn("[bcm2835-mbox] boot mmio map 0x%llx+0x%llx failed (rc=%d)\n",
                 (unsigned long long)base, (unsigned long long)size, rc);
        return rc;
    }

    uint64_t pa = alloc_4k_page_in_range(BCM2835_MBOX_DMA_MIN_PA,
                                         BCM2835_MBOX_DMA_LIMIT_PA);
    if (pa == 0ULL || (pa & 0xFULL) != 0ULL ||
        pa + 4096ULL > BCM2835_MBOX_DMA_MAX_PA) {
        if (pa != 0ULL) {
            free_4k_page(pa);
        }
        log_warn("[bcm2835-mbox] failed to allocate low-1GiB DMA page\n");
        return -ENOMEM;
    }

    s_mbox_va = (volatile uint8_t *)(uintptr_t)(ARCH_PAGE_OFFSET + base);
    s_dma_pa  = pa;
    s_dma_va  = (uint32_t *)(uintptr_t)Phy_To_Virt(pa);
    memset(s_dma_va, 0, 4096U);

    mutex_init(&s_mbox_lock);
    s_mbox_ready = true;

    log_info("[bcm2835-mbox] ready mmio=0x%llx+0x%llx dma_pa=0x%llx\n",
             (unsigned long long)base, (unsigned long long)size,
             (unsigned long long)s_dma_pa);
    return 0;
}

bool aarch64_bcm2835_mbox_is_ready(void)
{
    return s_mbox_ready;
}

int aarch64_bcm2835_mbox_property_call(uint32_t *words, uint32_t word_count)
{
    if (!s_mbox_ready || !s_mbox_va || !s_dma_va) {
        return -ENODEV;
    }
    if (!words || word_count < BCM2835_MBOX_MIN_WORDS ||
        word_count > BCM2835_MBOX_MAX_WORDS) {
        return -EINVAL;
    }

    bool locked = (arch_current_task() != NULL);
    if (locked) {
        mutex_lock(&s_mbox_lock);
    }

    size_t bytes = (size_t)word_count * sizeof(uint32_t);
    memcpy(s_dma_va, words, bytes);
    s_dma_va[0] = (uint32_t)bytes;
    s_dma_va[1] = 0U;

    if (s_dma_va[word_count - 1U] != 0U) {
        if (locked) {
            mutex_unlock(&s_mbox_lock);
        }
        return -EINVAL;
    }

    mbox_dcache_clean_invalidate(s_dma_va, bytes);

    /* Drain any stale responses left in the read FIFO */
    for (uint32_t i = 0; i < BCM2835_MBOX_DRAIN_LIMIT; i++) {
        if (mbox_read32(BCM2835_MBOX0_STATUS) & BCM2835_MBOX_EMPTY) {
            break;
        }
        (void)mbox_read32(BCM2835_MBOX0_READ);
    }

    /* Wait for write FIFO space */
    uint64_t deadline = arch_clocksource_read_ns() + BCM2835_MBOX_TIMEOUT_NS;
    while (mbox_read32(BCM2835_MBOX1_STATUS) & BCM2835_MBOX_FULL) {
        if (arch_clocksource_read_ns() >= deadline) {
            if (locked) {
                mutex_unlock(&s_mbox_lock);
            }
            log_warn("[bcm2835-mbox] timeout waiting for TX FIFO\n");
            return -ETIMEDOUT;
        }
        __asm__ __volatile__("yield" ::: "memory");
    }

    uint32_t req_val = ((uint32_t)((s_dma_pa | BCM2835_MBOX_BUS_ALIAS) & ~0xFULL)) |
                       BCM2835_MBOX_CH_PROP;
    uint32_t expected_pa = (uint32_t)(s_dma_pa & 0x3FFFFFF0ULL);
    mbox_write32(BCM2835_MBOX1_WRITE, req_val);

    /* Wait for matching Channel 8 response */
    deadline = arch_clocksource_read_ns() + BCM2835_MBOX_TIMEOUT_NS;
    int rc = -ETIMEDOUT;
    for (;;) {
        if (!(mbox_read32(BCM2835_MBOX0_STATUS) & BCM2835_MBOX_EMPTY)) {
            uint32_t resp = mbox_read32(BCM2835_MBOX0_READ);
            if ((resp & 0xFU) == BCM2835_MBOX_CH_PROP &&
                (resp & 0x3FFFFFF0U) == expected_pa) {
                rc = 0;
                break;
            }
            continue;
        }
        if (arch_clocksource_read_ns() >= deadline) {
            log_warn("[bcm2835-mbox] timeout waiting for RX response\n");
            rc = -ETIMEDOUT;
            break;
        }
        __asm__ __volatile__("yield" ::: "memory");
    }

    if (rc == 0) {
        mbox_dcache_invalidate(s_dma_va, bytes);
        memcpy(words, s_dma_va, bytes);
        if (words[1] != BCM2835_MBOX_RESP_OK) {
            rc = -EIO;
        }
    }

    if (locked) {
        mutex_unlock(&s_mbox_lock);
    }
    return rc;
}
