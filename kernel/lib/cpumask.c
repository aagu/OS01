#include <lib/cpumask.h>
#include <memory/slab.h>
#include <errno.h>
#include <string.h>

static inline uint64_t cpumask_tail_mask(uint32_t ncpus)
{
    uint32_t rem = ncpus % 64U;
    return (rem == 0U) ? ~0ULL : ((1ULL << rem) - 1ULL);
}

static inline uint32_t cpumask_sentinel(uint32_t cap)
{
    /* Return a sentinel >= both cap and num_cpus so both
     * `for_each_cpu()` (bounded by cpumask_capacity) and legacy callers
     * checking `< num_cpus` terminate cleanly. */
    return (cap > num_cpus) ? cap : num_cpus;
}

size_t cpumask_word_count_n(uint32_t ncpus)
{
    if (ncpus == 0U) {
        return 0;
    }
    return ((size_t)ncpus + 63U) / 64U;
}

size_t cpumask_word_count(void)
{
    return cpumask_word_count_n(num_cpus);
}

int cpumask_alloc_n(cpumask_t *m, uint32_t ncpus)
{
    if (!m || ncpus == 0U) {
        if (m) {
            m->bits = NULL;
            m->capacity = 0U;
        }
        return -EINVAL;
    }

    size_t nw = cpumask_word_count_n(ncpus);
    if (nw > SIZE_MAX / sizeof(uint64_t)) {
        m->bits = NULL;
        m->capacity = 0U;
        return -EOVERFLOW;
    }

    m->bits = (uint64_t *)kzalloc(nw * sizeof(uint64_t));
    if (!m->bits) {
        m->capacity = 0U;
        return -ENOMEM;
    }
    m->capacity = ncpus;
    return 0;
}

int cpumask_alloc(cpumask_t *m)
{
    return cpumask_alloc_n(m, num_cpus);
}

void cpumask_free(cpumask_t *m)
{
    if (m) {
        if (m->bits) {
            kfree(m->bits);
            m->bits = NULL;
        }
        m->capacity = 0U;
    }
}

void cpumask_zero(cpumask_t *m)
{
    if (!m || !m->bits) {
        return;
    }
    uint32_t cap = cpumask_capacity(m);
    if (cap == 0U) {
        return;
    }
    memset(m->bits, 0, cpumask_word_count_n(cap) * sizeof(uint64_t));
}

void cpumask_set_all(cpumask_t *m)
{
    if (!m || !m->bits) {
        return;
    }
    uint32_t cap = cpumask_capacity(m);
    if (cap == 0U) {
        return;
    }
    size_t nw = cpumask_word_count_n(cap);
    for (size_t i = 0; i + 1 < nw; i++) {
        m->bits[i] = ~0ULL;
    }
    m->bits[nw - 1] = cpumask_tail_mask(cap);
}

void cpumask_copy(cpumask_t *dst, const cpumask_t *src)
{
    if (!dst || !dst->bits || !src || !src->bits) {
        return;
    }
    uint32_t dst_cap = cpumask_capacity(dst);
    uint32_t src_cap = cpumask_capacity(src);
    if (dst_cap == 0U) {
        return;
    }
    size_t dst_nw = cpumask_word_count_n(dst_cap);
    if (src_cap == 0U) {
        memset(dst->bits, 0, dst_nw * sizeof(uint64_t));
        return;
    }
    uint32_t copy_cpus = (dst_cap < src_cap) ? dst_cap : src_cap;
    size_t copy_nw = cpumask_word_count_n(copy_cpus);
    memcpy(dst->bits, src->bits, copy_nw * sizeof(uint64_t));
    dst->bits[copy_nw - 1] &= cpumask_tail_mask(copy_cpus);
    if (dst_nw > copy_nw) {
        memset(&dst->bits[copy_nw], 0, (dst_nw - copy_nw) * sizeof(uint64_t));
    }
}

bool cpumask_equal(const cpumask_t *a, const cpumask_t *b)
{
    if (!a || !b || !a->bits || !b->bits) {
        return false;
    }
    uint32_t a_cap = cpumask_capacity(a);
    uint32_t b_cap = cpumask_capacity(b);
    uint32_t common = (a_cap < b_cap) ? a_cap : b_cap;
    if (common > 0U) {
        size_t cw = cpumask_word_count_n(common);
        for (size_t i = 0; i + 1 < cw; i++) {
            if (a->bits[i] != b->bits[i]) {
                return false;
            }
        }
        uint64_t tail = cpumask_tail_mask(common);
        if ((a->bits[cw - 1] & tail) != (b->bits[cw - 1] & tail)) {
            return false;
        }
    }
    const cpumask_t *wide = (a_cap > b_cap) ? a : b;
    uint32_t wide_cap = (a_cap > b_cap) ? a_cap : b_cap;
    if (wide_cap > common) {
        size_t wn = cpumask_word_count_n(wide_cap);
        size_t w = common / 64U;
        uint32_t rem = common % 64U;
        if (rem != 0U) {
            uint64_t word = wide->bits[w] & (~0ULL << rem);
            if (w == wn - 1) {
                word &= cpumask_tail_mask(wide_cap);
            }
            if (word != 0ULL) {
                return false;
            }
            w++;
        }
        for (; w < wn; w++) {
            uint64_t word = wide->bits[w];
            if (w == wn - 1) {
                word &= cpumask_tail_mask(wide_cap);
            }
            if (word != 0ULL) {
                return false;
            }
        }
    }
    return true;
}

void cpumask_set(uint32_t cpu, cpumask_t *m)
{
    if (!m || !m->bits || cpu >= cpumask_capacity(m)) {
        return;
    }
    m->bits[cpu / 64U] |= (1ULL << (cpu % 64U));
}

void cpumask_clear(uint32_t cpu, cpumask_t *m)
{
    if (!m || !m->bits || cpu >= cpumask_capacity(m)) {
        return;
    }
    m->bits[cpu / 64U] &= ~(1ULL << (cpu % 64U));
}

bool cpumask_test(uint32_t cpu, const cpumask_t *m)
{
    if (!m || !m->bits || cpu >= cpumask_capacity(m)) {
        return false;
    }
    return (m->bits[cpu / 64U] & (1ULL << (cpu % 64U))) != 0ULL;
}

uint32_t cpumask_first(const cpumask_t *m)
{
    uint32_t cap = cpumask_capacity(m);
    if (!m || !m->bits || cap == 0U) {
        return cpumask_sentinel(cap);
    }
    size_t nw = cpumask_word_count_n(cap);
    for (size_t w = 0; w < nw; w++) {
        uint64_t word = m->bits[w];
        if (w == nw - 1) {
            word &= cpumask_tail_mask(cap);
        }
        if (word != 0ULL) {
            return (uint32_t)(w * 64U + (uint32_t)__builtin_ctzll(word));
        }
    }
    return cpumask_sentinel(cap);
}

uint32_t cpumask_next(uint32_t cpu, const cpumask_t *m)
{
    uint32_t cap = cpumask_capacity(m);
    uint32_t end = cpumask_sentinel(cap);
    if (!m || !m->bits || cap == 0U || cpu >= cap) {
        return end;
    }
    uint32_t start = cpu + 1U;
    if (start >= cap) {
        return end;
    }
    size_t nw = cpumask_word_count_n(cap);
    size_t w = start / 64U;
    uint64_t word = m->bits[w] & (~0ULL << (start % 64U));
    if (w == nw - 1) {
        word &= cpumask_tail_mask(cap);
    }
    if (word != 0ULL) {
        return (uint32_t)(w * 64U + (uint32_t)__builtin_ctzll(word));
    }
    for (w = w + 1; w < nw; w++) {
        word = m->bits[w];
        if (w == nw - 1) {
            word &= cpumask_tail_mask(cap);
        }
        if (word != 0ULL) {
            return (uint32_t)(w * 64U + (uint32_t)__builtin_ctzll(word));
        }
    }
    return end;
}

bool cpumask_empty(const cpumask_t *m)
{
    uint32_t cap = cpumask_capacity(m);
    return cpumask_first(m) >= cap;
}
