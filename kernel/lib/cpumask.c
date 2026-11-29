#include <lib/cpumask.h>
#include <memory/slab.h>
#include <errno.h>
#include <string.h>

static inline uint64_t cpumask_tail_mask(uint32_t ncpus)
{
    uint32_t rem = ncpus % 64U;
    return (rem == 0U) ? ~0ULL : ((1ULL << rem) - 1ULL);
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
        }
        return -EINVAL;
    }

    size_t nw = cpumask_word_count_n(ncpus);
    if (nw > SIZE_MAX / sizeof(uint64_t)) {
        m->bits = NULL;
        return -EOVERFLOW;
    }

    m->bits = (uint64_t *)kzalloc(nw * sizeof(uint64_t));
    if (!m->bits) {
        return -ENOMEM;
    }
    return 0;
}

int cpumask_alloc(cpumask_t *m)
{
    return cpumask_alloc_n(m, num_cpus);
}

void cpumask_free(cpumask_t *m)
{
    if (m && m->bits) {
        kfree(m->bits);
        m->bits = NULL;
    }
}

void cpumask_zero(cpumask_t *m)
{
    if (!m || !m->bits || num_cpus == 0U) {
        return;
    }
    memset(m->bits, 0, cpumask_word_count() * sizeof(uint64_t));
}

void cpumask_set_all(cpumask_t *m)
{
    if (!m || !m->bits || num_cpus == 0U) {
        return;
    }
    size_t nw = cpumask_word_count();
    for (size_t i = 0; i + 1 < nw; i++) {
        m->bits[i] = ~0ULL;
    }
    m->bits[nw - 1] = cpumask_tail_mask(num_cpus);
}

void cpumask_copy(cpumask_t *dst, const cpumask_t *src)
{
    if (!dst || !dst->bits || !src || !src->bits || num_cpus == 0U) {
        return;
    }
    memcpy(dst->bits, src->bits, cpumask_word_count() * sizeof(uint64_t));
}

bool cpumask_equal(const cpumask_t *a, const cpumask_t *b)
{
    if (!a || !b || !a->bits || !b->bits) {
        return false;
    }
    if (num_cpus == 0U) {
        return true;
    }
    size_t nw = cpumask_word_count();
    for (size_t i = 0; i + 1 < nw; i++) {
        if (a->bits[i] != b->bits[i]) {
            return false;
        }
    }
    uint64_t tail = cpumask_tail_mask(num_cpus);
    return (a->bits[nw - 1] & tail) == (b->bits[nw - 1] & tail);
}

void cpumask_set(uint32_t cpu, cpumask_t *m)
{
    if (!m || !m->bits || cpu >= num_cpus) {
        return;
    }
    m->bits[cpu / 64U] |= (1ULL << (cpu % 64U));
}

void cpumask_clear(uint32_t cpu, cpumask_t *m)
{
    if (!m || !m->bits || cpu >= num_cpus) {
        return;
    }
    m->bits[cpu / 64U] &= ~(1ULL << (cpu % 64U));
}

bool cpumask_test(uint32_t cpu, const cpumask_t *m)
{
    if (!m || !m->bits || cpu >= num_cpus) {
        return false;
    }
    return (m->bits[cpu / 64U] & (1ULL << (cpu % 64U))) != 0ULL;
}

uint32_t cpumask_first(const cpumask_t *m)
{
    if (!m || !m->bits || num_cpus == 0U) {
        return num_cpus;
    }
    size_t nw = cpumask_word_count();
    for (size_t w = 0; w < nw; w++) {
        uint64_t word = m->bits[w];
        if (w == nw - 1) {
            word &= cpumask_tail_mask(num_cpus);
        }
        if (word != 0ULL) {
            return (uint32_t)(w * 64U + (uint32_t)__builtin_ctzll(word));
        }
    }
    return num_cpus;
}

uint32_t cpumask_next(uint32_t cpu, const cpumask_t *m)
{
    if (!m || !m->bits || num_cpus == 0U || cpu >= num_cpus) {
        return num_cpus;
    }
    uint32_t start = cpu + 1U;
    if (start >= num_cpus) {
        return num_cpus;
    }
    size_t nw = cpumask_word_count();
    size_t w = start / 64U;
    uint64_t word = m->bits[w] & (~0ULL << (start % 64U));
    if (w == nw - 1) {
        word &= cpumask_tail_mask(num_cpus);
    }
    if (word != 0ULL) {
        return (uint32_t)(w * 64U + (uint32_t)__builtin_ctzll(word));
    }
    for (w = w + 1; w < nw; w++) {
        word = m->bits[w];
        if (w == nw - 1) {
            word &= cpumask_tail_mask(num_cpus);
        }
        if (word != 0ULL) {
            return (uint32_t)(w * 64U + (uint32_t)__builtin_ctzll(word));
        }
    }
    return num_cpus;
}

bool cpumask_empty(const cpumask_t *m)
{
    return cpumask_first(m) >= num_cpus;
}
