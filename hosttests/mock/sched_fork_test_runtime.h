#ifndef SCHED_FORK_TEST_RUNTIME_H
#define SCHED_FORK_TEST_RUNTIME_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <errno.h>
#include <sys/types.h>
#include <lib/cpumask.h>

/* Skip heavyweight kernel headers that pull arch-specific asm/percpu. */
#ifndef KERNEL_TASK_H
#define KERNEL_TASK_H
#endif
#ifndef _KERNEL_FILE_H
#define _KERNEL_FILE_H
#endif
#ifndef KERNEL_SCHED_INTERNAL_H
#define KERNEL_SCHED_INTERNAL_H
#endif
#ifndef KERNEL_SCHED_RESOURCE_H
#define KERNEL_SCHED_RESOURCE_H
#endif
#ifndef KERNEL_SCHED_PLEDGE_H
#define KERNEL_SCHED_PLEDGE_H
#endif

#define PF_PROCESS   (1 << 1)
#define PF_LINUX_ABI (1 << 3)

typedef struct files {
    int id;
    int refcount;
} files_t;

struct thread_group;
typedef struct task_struct {
    pid_t pid;
    uint64_t flags;
    files_t *files;
    uint64_t nofile_limit;
    uint64_t pledge_deny_mask;
    struct task_struct *parent;
    int64_t tgid;
    struct thread_group *tg;
    struct { void *prev, *next; } tg_node;
    int *clear_child_tid;
} task_t;

task_t *arch_current_task(void);
#define current arch_current_task()

files_t *files_dup(files_t *fs);
void files_unpin(files_t *fs);
void task_nofile_inherit(task_t *child, task_t *parent);
void task_pledge_inherit(task_t *child, const task_t *parent);

int sched_alloc_and_publish_task(unsigned cpu, const cpumask_t *allowed_cpus,
                                  uint64_t flags, const char *name,
                                  int (*prepare)(task_t *, void *),
                                  void (*commit)(task_t *, void *),
                                  void (*discard)(task_t *, void *),
                                  void *arg,
                                  task_t **out_task, int *out_pid);

#endif /* SCHED_FORK_TEST_RUNTIME_H */
