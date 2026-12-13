#ifndef KERNEL_SCHED_PROCESS_H
#define KERNEL_SCHED_PROCESS_H

#include <stdint.h>
#include <sched/task.h>

struct arch_exec_image;

/* 公共 fork 事务入口：校验父任务与用户态帧，驱动架构层构造子地址空间，
 * 并通过 sched_alloc_and_publish_task() 原子发布子任务。 */
int64_t sched_fork(void *arch_frame);

int64_t sched_exec(void *arch_frame, const char *path,
                   const char *const *argv, const char *const *envp);
void sched_exec_commit_prepared(task_t *tsk, void *arch_frame,
                                struct arch_exec_image *image,
                                const char *prepared_comm);

#endif
