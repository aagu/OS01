/* @os01-test
 * id: test_percpu_dynamic
 * layer: host
 * subsystem: sched
 * timing: strict
 * tier: pr
 * link: percpu-dynamic
 * scenarios: [sched.percpu.dynamic]
 */
#include "test_framework.h"
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

#include <percpu/percpu.h>
#include <arch/unwind.h>
#include <arch/x86_64/unwind.h>
#include <arch/x86_64/tss.h>

/* ── Production environment doubles ── */
void *boot2_test_percpu_base = NULL;
int boot2_if_flag = 0;

void *arch_this_cpu_ptr(void) { return boot2_test_percpu_base; }
void boot2_test_install_gs(void *ptr) { boot2_test_percpu_base = ptr; }
struct tss_struct TSS64_Table;
struct tss_struct init_tss;
bool x86_unwind_load_next_fp(uintptr_t fp, uintptr_t *out) { (void)fp; (void)out; return false; }
bool x86_unwind_load_ret_pc(uintptr_t fp, uintptr_t *out) { (void)fp; (void)out; return false; }
bool x86_unwind_load_fail(void) { return false; }
bool x86_unwind_load_pair(uintptr_t addr, struct unwind_frame *out) { (void)addr; (void)out; return false; }

void *kzalloc(size_t size)
{
    return size ? calloc(1, size) : NULL;
}

size_t kfree(void *ptr)
{
    free(ptr);
    return 0;
}

/* Unwind symbols */
union task_union init_task_union __attribute__((aligned(4096)));
int sched_current_stack_bounds(uint32_t cpu, uintptr_t *low, uintptr_t *high)
{
    (void)cpu; (void)low; (void)high;
    return -1;
}

static void test_early_bsp_slot_and_migration(void)
{
    boot2_test_percpu_base = NULL;
    percpu_init_bsp_early();

    assert_true(percpu_data != NULL);
    assert_eq(1u, percpu_table_capacity());
    assert_true(this_cpu() == percpu_data);
    assert_true(this_cpu()->self == (uint64_t)(uintptr_t)percpu_data);
    assert_eq(0u, this_cpu()->cpu_id);
    assert_eq(0u, cpu_id());

    /* Early slot bounds: slot 0 accepted, end address (&percpu_data[1]) rejected */
    uintptr_t low = 0, high = 0;
    uintptr_t sp0 = (uintptr_t)&init_task_union + sizeof(task_t) + 64u;
    assert_true(x86_unwind_resolve_stack((uintptr_t)&percpu_data[0], sp0, &low, &high));
    assert_false(x86_unwind_resolve_stack((uintptr_t)&percpu_data[1], sp0, &low, &high));

    /* Write early tlb_ack_gen before dynamic table allocation */
    this_cpu()->tlb_ack_gen = 42u;
    percpu_t *early_ptr = percpu_data;

    /* Invalid count rejected */
    assert_true(percpu_alloc_table(0u) < 0);
    assert_true(percpu_data == early_ptr);

    /* Allocate dynamic table for 4 CPUs */
    assert_eq(0, percpu_alloc_table(4u));
    assert_true(percpu_data != early_ptr);
    assert_eq(4u, percpu_table_capacity());
    assert_true(this_cpu() == &percpu_data[0]);
    assert_eq(42u, percpu_data[0].tlb_ack_gen);

    for (uint32_t i = 0; i < 4u; i++) {
        assert_eq(i, percpu_data[i].cpu_id);
        assert_true(percpu_data[i].self == (uint64_t)(uintptr_t)&percpu_data[i]);
        assert_true(percpu_data[i].run_queue.rb_node == NULL);
        assert_eq(1L, percpu_data[i].rq_lock.lock);
    }

    /* Dynamic table bounds: slot 0 accepted, end address (&percpu_data[4]) rejected */
    assert_true(x86_unwind_resolve_stack((uintptr_t)&percpu_data[0], sp0, &low, &high));
    assert_false(x86_unwind_resolve_stack((uintptr_t)&percpu_data[4], sp0, &low, &high));
}

int main(void)
{
    TEST_SUITE("dynamic percpu_data and early BSP slot");
    test_early_bsp_slot_and_migration();
    TEST_RESULTS();
    return __test_stats.failed > 0 ? 1 : 0;
}
