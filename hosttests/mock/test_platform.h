/* test/mock/test_platform.h — Minimal host platform stub */
#ifndef TEST_PLATFORM_H
#define TEST_PLATFORM_H

#ifndef __is_kernel
#  define __is_kernel 1
#endif
#ifndef __is_libk
#  define __is_libk 1
#endif

#include <stddef.h>
#include <stdint.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* strstr from host libc (not in our custom string.h) */
extern char *strstr(const char *haystack, const char *needle);

#ifndef do_div
#define do_div(n,base) ({ unsigned long __rem__ = (n) % (base); (n) /= (base); __rem__; })
#endif
#ifndef is_digit
#define is_digit(c) ((c) >= '0' && (c) <= '9')
#endif
#define ZEROPAD 1
#define SIGN 2
#define PLUS 4
#define SPACE 8
#define LEFT 16
#define SPECIAL 32
#define SMALL 64

#define cli()
#define sti()

#ifndef container_of
#define container_of(ptr, type, member) ((type *)((char *)(ptr) - __builtin_offsetof(type, member)))
#endif

#define Phy_To_Virt(x) ((void*)(uintptr_t)(x))
#define Virt_To_Phy(x) ((uintptr_t)(x))

#define PAGE_2M_SHIFT 21
#define PAGE_4K_SHIFT 12
#define PAGE_2M_SIZE (1UL << 21)
#define PAGE_4K_SIZE (1UL << 12)
#define PAGE_4K_MASK (~(PAGE_4K_SIZE - 1))
#define PAGE_2M_MASK (~(PAGE_2M_SIZE - 1))
#define PAGE_PGD_SHIFT 39
#define PAGE_1G_SHIFT 30

#if __has_include(<config/limits.h>)
#include <config/limits.h>
#else
#include "../../kernel/include/config/limits.h"
#endif

/* percpu stub — compile surface only.  This is NOT the production
 * layout: kernel/include/percpu/percpu.h is authoritative (its size is
 * pinned by PERCPU_DATA_SIZE + _Static_assert there and at runtime by
 * hosttests/cases/test_percpu_layout.c).  The legacy tlb_wanted/tlb_ack
 * pair was removed in M3 Task 12 and must not reappear here.  Only
 * tsc_offset is actually read through this stub.
 *
 * Guarded the same way as the spinlock stub below: a test that needs
 * the REAL production layout (e.g. test_smp_boot_unified, which links
 * kernel/core/smp.c) predefines OS01_HOST_PERCPU_T_PROVIDED and
 * includes <percpu/percpu.h> itself. */
#ifndef OS01_HOST_PERCPU_T_PROVIDED
#ifndef OS01_MOCK_SCHED_BALANCE_CAND
#define OS01_MOCK_SCHED_BALANCE_CAND
/* P3 (remove-nr-cpus): mirrors kernel/include/percpu/percpu.h. */
struct sched_balance_cand { uint32_t cpu; uint32_t nr; };
#endif
typedef struct {
    uint64_t self, need_resched;
    uint32_t cpu_id, arch_processor_id, online, scheduler_ok;
    void *tss;
    void *run_queue, *idle;
    uint64_t schedule_count, tsc_boot;
    int64_t  tsc_offset;        /* bsp_tsc - ap_tsc (BSP=0), used by clocksource_read_ns */
} percpu_t;
static inline percpu_t *this_cpu(void) { return NULL; }
static inline uint32_t cpu_id(void) { return 0; }
extern uint32_t num_cpus;
#endif /* OS01_HOST_PERCPU_T_PROVIDED */

/* Spinlock stub.  Guarded so other test shims (e.g.
 * hosttests/mock/page_table_aarch64_include/arch/spinlock.h, which provides the
 * same surface for the aarch64 page_table host harness — see Task 17)
 * can `#include <arch/spinlock.h>` without colliding with this
 * force-included surface.  The shape is the canonical host-test
 * spinlock_T — production code uses the same struct (with
 * `__volatile__`), but here we don't need the volatile qualifier
 * because the host test runner is single-threaded. */
#ifndef OS01_HOST_SPINLOCK_T_PROVIDED
#define OS01_HOST_SPINLOCK_T_PROVIDED
#ifndef _ARCH_SPINLOCK_H
#define _ARCH_SPINLOCK_H 1
#endif
typedef struct { unsigned long lock; } spinlock_T;
#ifndef SPINLOCK_INIT
#define SPINLOCK_INIT { .lock = 1UL }
#endif
static inline void raw_spin_init(spinlock_T *l) { l->lock = 1UL; }
static inline _Bool raw_spin_is_locked(const spinlock_T *l) { return __atomic_load_n(&l->lock, __ATOMIC_ACQUIRE) != 1UL; }
static inline _Bool spin_is_locked(const spinlock_T *l) { return raw_spin_is_locked(l); }
/* Optional host-test observation point for fd-lock lifetime tests. */
void poll_test_spinlock_acquire(spinlock_T *lock) __attribute__((weak));
void poll_test_spinlock_release(spinlock_T *lock) __attribute__((weak));
static inline void spin_init(spinlock_T *l) { l->lock = 1; }
static inline void spin_lock(spinlock_T *l) { (void)l; }
static inline void spin_lock_nested(spinlock_T *l, unsigned int subclass) { (void)subclass; spin_lock(l); }
static inline void spin_unlock(spinlock_T *l) { (void)l; }
static inline uint64_t spin_lock_irqsave(spinlock_T *l)
{
    if (poll_test_spinlock_acquire) poll_test_spinlock_acquire(l);
    return 0;
}
static inline void spin_unlock_irqrestore(spinlock_T *l, uint64_t f)
{
    (void)f;
    if (poll_test_spinlock_release) poll_test_spinlock_release(l);
}
#endif /* OS01_HOST_SPINLOCK_T_PROVIDED */

/* I/O port stubs */
static inline uint8_t inb(uint16_t p) { (void)p; return 0; }
static inline void outb(uint16_t p, uint8_t d) { (void)p; (void)d; }

/* MSR stubs */
static inline uint64_t rdmsr(uint32_t m) { (void)m; return 0; }
static inline void wrmsr(uint32_t m, uint64_t v) { (void)m; (void)v; }

/* TSC stub */
static inline uint64_t rdtsc(void) { return 0; }
static inline uint64_t *get_cr3(void) { return NULL; }

/* Arch linkage */
#define asmlinkage
#define L1_CACHE_BYTES 32

#endif /* TEST_PLATFORM_H */
