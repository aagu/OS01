#ifndef KERNEL_SCHED_FORK_H
#define KERNEL_SCHED_FORK_H

#include <stdint.h>

/* 公共 fork 事务入口：校验父任务与用户态帧，驱动架构层构造子地址空间，
 * 并通过 sched_alloc_and_publish_task() 原子发布子任务。 */
int64_t sched_fork(void *arch_frame);

#endif
