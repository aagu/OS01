#ifndef KERNEL_ARCH_PROCESS_H
#define KERNEL_ARCH_PROCESS_H

#include <lib/cpumask.h>
#include <sched/task.h>
#include <stdint.h>

struct arch_fork_child; /* 架构不透明子任务载荷 */
struct arch_exec_image;
struct mm_struct;
struct os01_thread_create_args;

/* --- Fork --- */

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

/* --- Exec --- */

int arch_exec_validate(task_t *tsk, void *arch_frame, const char *path);
int arch_exec_prepare(task_t *tsk, const char *path,
                      const char *const *argv, const char *const *envp,
                      struct arch_exec_image **out);
struct mm_struct *arch_exec_commit(task_t *tsk, void *arch_frame,
                                   struct arch_exec_image *image,
                                   uint64_t *out_abi_flag);
void arch_exec_finish(struct arch_exec_image *image);

/* --- Exit --- */

/* Detach tsk->mm under IRQ-off task_list_lock, switch away from tsk's
 * retired user address space / EL0 binding, return the detached mm owner
 * reference for lock-free release via mm_put(), and stash any arch-private
 * handoff handle in *arch_retired for arch_exit_finish(). */
struct mm_struct *arch_exit_detach_mm(task_t *tsk, void **arch_retired);

/* Complete architecture-specific exit teardown outside locks with IRQs enabled
 * after files_unpin() and mm_put(). */
void arch_exit_finish(task_t *tsk, void *arch_retired, uint64_t status);

/* --- Thread creation --- */
int arch_thread_pick_cpu(task_t *parent, cpumask_t *allowed_out);
int arch_thread_prepare_child(task_t *tsk, task_t *parent, void *arch_frame,
                              const struct os01_thread_create_args *args);
void arch_thread_discard_child(task_t *tsk);

#endif /* KERNEL_ARCH_PROCESS_H */
