/*
 * test/mock/x86_user_stack/x86_user_stack_runtime.h — Host runtime stub
 * for compiling the REAL kernel/arch/x86_64/memory/user_stack.c and
 * kernel/memory/vm_area.c against the x86 user-stack host harness
 * (test_x86_user_stack.c, User VM 3 Task 2).
 *
 * Mirrors the brk/pranges pattern: both TUs need a complete mm_t, which
 * the production <sched/task.h> only provides behind heavy arch headers.
 * Force-include this header BEFORE any production header is compiled.
 *
 * The page-table TUs (vmm.c, user_resident.c) and the shared writer
 * (kernel/memory/user_stack.c) are compiled WITHOUT this header, so the
 * mm_t layout here only has to agree across the TUs that use it.
 */
#ifndef OS01_X86_USER_STACK_RUNTIME_H
#define OS01_X86_USER_STACK_RUNTIME_H

#include "test_platform.h"

/* ── Skip heavy production headers ─────────────────────────── */
#ifndef KERNEL_TASK_H
#define KERNEL_TASK_H
#endif
#ifndef _ARCH_CPU_H
#define _ARCH_CPU_H
#endif
#ifndef _ARCH_SPINLOCK_H
#define _ARCH_SPINLOCK_H
#endif
#ifndef _ARCH_IRQ_H
#define _ARCH_IRQ_H
#endif
#ifndef _KERNEL_PERCPU_H
#define _KERNEL_PERCPU_H
#endif
#ifndef _KERNEL_H
#define _KERNEL_H
#endif
#ifndef _MEMORY_SLAB_H
#define _MEMORY_SLAB_H
#endif

#include <list.h>

/* ── mm_struct: the fields the installer / writer / VMA list use ── */
typedef struct mm_struct {
    uint64_t *pgdir;
    uint64_t start_code, end_code;
    uint64_t start_data, end_data;
    uint64_t start_rodata, end_rodata;
    uint64_t start_brk, end_brk;
    uint64_t start_stack;
    list_t   vma_list;
    uint64_t mmap_base;
    spinlock_T lock;
    uint64_t resident_bytes;
} mm_t;

/* ── Forward-declare the slab functions the TUs use ─────────── */
#include <stddef.h>
void *kmalloc(size_t size);
size_t kfree(void *ptr);

#endif /* OS01_X86_USER_STACK_RUNTIME_H */
