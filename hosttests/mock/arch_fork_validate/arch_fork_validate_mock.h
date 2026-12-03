#ifndef OS01_ARCH_FORK_VALIDATE_MOCK_H
#define OS01_ARCH_FORK_VALIDATE_MOCK_H

#include <selftest/fork.h>
#include <stdbool.h>
#include <stdint.h>

#define AFV_MAX_TRACKED_PAGES 32

struct afv_cow_slot {
    uint64_t pa;
    int refs;
    int acquire_calls;
    int release_calls;
};

struct afv_mock_state {
    int fail_fork_vma_copy;
    int fail_alloc_4k;
    int fail_alloc_2m;
    int fail_cow_acquire;
    int fail_test_point; /* enum sched_fork_test_point, or -1 for none */

    int seq;
    int vma_free_all_seq;
    int vmm_free_user_map_seq;
    int fork_vma_copy_calls;
    int alloc_4k_calls;
    int free_4k_calls;
    int alloc_2m_calls;
    int cow_acquire_calls;
    int cow_release_calls;
    int vma_free_all_calls;
    int vmm_free_user_map_calls;

    struct afv_cow_slot cow[AFV_MAX_TRACKED_PAGES];
};

extern struct afv_mock_state g_afv;

void afv_mock_reset(void);
void afv_cow_seed(uint64_t pa, int refs);
int afv_cow_refs(uint64_t pa);
/* How many SUCCESSFUL pmm_cow_acquire() calls this PA saw. */
int afv_cow_acquires(uint64_t pa);

#endif /* OS01_ARCH_FORK_VALIDATE_MOCK_H */
