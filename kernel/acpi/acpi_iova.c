#include <acpi/acpi_iova.h>
#include <string.h>

#ifndef OS01_HOST_TEST
#include <arch/spinlock.h>
#endif

#define ACPI_IOVA_BITMAP_WORDS (ACPI_IOVA_NUM_PAGES / 64u)

static uint64_t s_iova_base;
static uint64_t s_iova_bitmap[ACPI_IOVA_BITMAP_WORDS];
static bool     s_iova_initialized;

#ifndef OS01_HOST_TEST
static spinlock_T s_iova_lock;
#endif

bool acpi_iova_align_range(uint64_t addr, size_t len,
                           uint64_t *aligned_base_out,
                           size_t *offset_out,
                           size_t *num_pages_out)
{
    if (len == 0 || !aligned_base_out || !offset_out || !num_pages_out)
        return false;

    size_t off = (size_t)(addr & (ACPI_IOVA_PAGE_SIZE - 1u));
    if (len > SIZE_MAX - off)
        return false;

    size_t span = len + off;
    if (span > SIZE_MAX - (size_t)(ACPI_IOVA_PAGE_SIZE - 1u))
        return false;

    size_t pages = (span + (size_t)(ACPI_IOVA_PAGE_SIZE - 1u)) /
                   (size_t)ACPI_IOVA_PAGE_SIZE;
    if (pages == 0 || pages > ACPI_IOVA_NUM_PAGES)
        return false;

    *aligned_base_out = addr - (uint64_t)off;
    *offset_out = off;
    *num_pages_out = pages;
    return true;
}

void acpi_iova_init(uint64_t window_base)
{
    s_iova_base = window_base;
    memset(s_iova_bitmap, 0, sizeof(s_iova_bitmap));
#ifndef OS01_HOST_TEST
    spin_init(&s_iova_lock);
#endif
    s_iova_initialized = true;
}

static bool bit_is_set(size_t idx)
{
    return (s_iova_bitmap[idx / 64u] & (UINT64_C(1) << (idx % 64u))) != 0u;
}

static void bit_set(size_t idx)
{
    s_iova_bitmap[idx / 64u] |= (UINT64_C(1) << (idx % 64u));
}

static void bit_clear(size_t idx)
{
    s_iova_bitmap[idx / 64u] &= ~(UINT64_C(1) << (idx % 64u));
}

uint64_t acpi_iova_alloc_pages(size_t num_pages)
{
    if (!s_iova_initialized || num_pages == 0 || num_pages > ACPI_IOVA_NUM_PAGES)
        return 0;

#ifndef OS01_HOST_TEST
    unsigned long flags = spin_lock_irqsave(&s_iova_lock);
#endif
    uint64_t result = 0;
    size_t run = 0;
    size_t start = 0;

    for (size_t i = 0; i < ACPI_IOVA_NUM_PAGES; i++) {
        if (!bit_is_set(i)) {
            if (run == 0)
                start = i;
            run++;
            if (run == num_pages) {
                for (size_t j = start; j < start + num_pages; j++)
                    bit_set(j);
                result = s_iova_base + (uint64_t)start * ACPI_IOVA_PAGE_SIZE;
                break;
            }
        } else {
            run = 0;
        }
    }

#ifndef OS01_HOST_TEST
    spin_unlock_irqrestore(&s_iova_lock, flags);
#endif
    return result;
}

bool acpi_iova_contains(uint64_t va_base, size_t num_pages)
{
    if (!s_iova_initialized || num_pages == 0 || num_pages > ACPI_IOVA_NUM_PAGES)
        return false;
    if ((va_base & (ACPI_IOVA_PAGE_SIZE - 1u)) != 0u)
        return false;
    if (va_base < s_iova_base)
        return false;

    uint64_t delta = va_base - s_iova_base;
    uint64_t start_page = delta / ACPI_IOVA_PAGE_SIZE;
    if (start_page > ACPI_IOVA_NUM_PAGES ||
        (uint64_t)num_pages > ACPI_IOVA_NUM_PAGES - start_page)
        return false;

    return true;
}

bool acpi_iova_free_pages(uint64_t va_base, size_t num_pages)
{
    if (!acpi_iova_contains(va_base, num_pages))
        return false;

    size_t start = (size_t)((va_base - s_iova_base) / ACPI_IOVA_PAGE_SIZE);

#ifndef OS01_HOST_TEST
    unsigned long flags = spin_lock_irqsave(&s_iova_lock);
#endif
    for (size_t j = start; j < start + num_pages; j++)
        bit_clear(j);
#ifndef OS01_HOST_TEST
    spin_unlock_irqrestore(&s_iova_lock, flags);
#endif
    return true;
}
