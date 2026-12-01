#ifndef KERNEL_ARCH_FORK_H
#define KERNEL_ARCH_FORK_H

#include <lib/cpumask.h>
#include <sched/task.h>

struct arch_fork_child; /* 架构不透明子任务载荷 */

/* 公共发布回调：架构在构造完子地址空间（并处于必要的 VM 事务窗口内）后调用 */
typedef int (*sched_fork_publish_fn)(void *ctx, struct arch_fork_child *child);

/* 1. 校验调用者是否为合法用户态 fork 上下文（帧有效、用户态、有效 mm） */
int arch_fork_validate(task_t *parent, void *arch_frame);

/* 2. 为子进程选核并填充已清零的 allowed_out。
 *    调用方在所有返回路径释放掩码。返回合法 CPU 编号或负错误码。 */
int arch_fork_pick_cpu(cpumask_t *allowed_out);

/* 3. 构造子地址空间并在资源齐备后调用 publish(ctx, child)；
 *    若构造或 publish 失败，负责在返回前完整回滚子地址空间与父映射降级 */
int arch_fork_clone(task_t *parent, void *arch_frame,
                    sched_fork_publish_fn publish, void *ctx);

/* 4. 在 sched_alloc_and_publish_task 的 prepare 阶段挂载架构资源：
 *    设置 mm/cr3、初始化内核栈与用户返回帧（返回值置 0）、保存 FPU 与 FS/TLS */
int arch_fork_prepare_child(task_t *tsk, task_t *parent,
                            void *arch_frame, struct arch_fork_child *child);

/* 5. CPU 复核成功后、首次发布前，在 task_list_lock 和目标 rq_lock 下提交。
 *    此步不可失败、分配、阻塞或触发跨核等待。 */
void arch_fork_commit_child(task_t *tsk, struct arch_fork_child *child);

/* 6. 在锁内校验拒绝发布后，撤销 prepare 挂载的架构侧状态。 */
void arch_fork_discard_child(task_t *tsk, struct arch_fork_child *child);

#endif
