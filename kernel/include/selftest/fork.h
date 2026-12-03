#ifndef KERNEL_SELFTEST_FORK_H
#define KERNEL_SELFTEST_FORK_H

/* 跨架构 fork 故障注入与发布观测契约（仅 OS01_SELFTEST 构建启用）。
 *
 * 同一时刻只测试一个父任务，按父 PID 与单次调用记录。
 * 武装与完成状态使用 release/acquire 发布，锁内记录仅做有界原子标量更新，
 * 不分配、不阻塞、不触发跨核等待。
 */

#ifdef OS01_SELFTEST

#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>

enum sched_fork_test_point {
    SCHED_FORK_TEST_NONE = 0,
    SCHED_FORK_TEST_CLONE_A,
    SCHED_FORK_TEST_PUBLISH_B,
    SCHED_FORK_TEST_X86_EXISTING_COW,
    SCHED_FORK_TEST_X86_FIRST_COW,
    SCHED_FORK_TEST_X86_BEFORE_PUBLISH,
};

enum sched_fork_test_event {
    SCHED_FORK_EVENT_PUBLISH_ENTER = 0,
    SCHED_FORK_EVENT_PID_ALLOCATED,
    SCHED_FORK_EVENT_COMMIT,
    SCHED_FORK_EVENT_LIST_INSERT,
    SCHED_FORK_EVENT_RQ_ENQUEUE,
    SCHED_FORK_EVENT_COUNT,
};

enum sched_fork_test_resource {
    SCHED_FORK_RES_TASK_STACK = 0,
    SCHED_FORK_RES_THREAD,
    SCHED_FORK_RES_TASK_MASK,
    SCHED_FORK_RES_TEMP_MASK,
    SCHED_FORK_RES_FILES,
    SCHED_FORK_RES_X86_FPU,
    SCHED_FORK_RES_X86_ROLLBACK_BLOCK,
    SCHED_FORK_RES_X86_CHILD_PT,
    SCHED_FORK_RES_X86_PRIVATE_4K,
    SCHED_FORK_RES_X86_PRIVATE_2M,
    SCHED_FORK_RES_X86_EXISTING_COW,
    SCHED_FORK_RES_X86_FIRST_COW,
    SCHED_FORK_RES_COUNT,
};

struct sched_fork_test_observation {
    pid_t parent_pid;
    pid_t child_pid;
    enum sched_fork_test_point point;
    unsigned nth;
    unsigned hit_count;
    unsigned event_counts[SCHED_FORK_EVENT_COUNT];
    int resource_delta[SCHED_FORK_RES_COUNT];
};

/* 按父 PID 武装一次注入/观测会话；nth 从 1 起，NONE 只记录成功对照。 */
void sched_fork_test_arm(pid_t parent_pid, enum sched_fork_test_point point, unsigned nth);

/* 在注入点检查是否命中当前武装目标；命中第 nth 次时递增命中计数并返回 true。 */
bool sched_fork_test_hit(pid_t parent_pid, enum sched_fork_test_point point);

/* 记录一次 fork 发布事件；在 PID_ALLOCATED 时捕获实际子 PID。 */
void sched_fork_test_record(pid_t parent_pid, enum sched_fork_test_event event, pid_t child_pid);

/* 记录本次 fork 某类资源的获取(+1)/回收(-1)净变化。 */
void sched_fork_test_resource_delta(pid_t parent_pid, enum sched_fork_test_resource kind, int delta);

/* 解除武装并提取本次观测快照（out 可为 NULL）。 */
void sched_fork_test_disarm(struct sched_fork_test_observation *out);

struct sched_fork_x86_shared_slot_obs {
    uint64_t va;
    bool pre_publish_present;
    uint64_t pre_publish_pte;
    bool commit_seen;
    bool commit_written;
    uint64_t commit_pa;
    uint64_t commit_parent_pte;
};

struct sched_fork_x86_shared_obs {
    bool armed;
    pid_t parent_pid;
    bool paused;
    bool released;
    bool timed_out;
    struct sched_fork_x86_shared_slot_obs slots[2];
};

/* 为 x86_64 fork 暂停/共享页观测武装两个受测 VA（仅 OS01_SELFTEST）。 */
void sched_fork_test_x86_arm_shared_watch(pid_t parent_pid, uint64_t va0, uint64_t va1);

/* 控制端等待父核到达 X86_BEFORE_PUBLISH 暂停点（返回 true 表示已暂停）。 */
bool sched_fork_test_x86_wait_paused(uint64_t timeout_iters);

/* 控制端完成截断后释放父核继续 publish。 */
void sched_fork_test_x86_release_pause(void);

/* 读取共享页观测快照并清零观测状态。 */
void sched_fork_test_x86_disarm_shared(struct sched_fork_x86_shared_obs *out);

/* 登记/撤销 vmm_free_user_map 的单次测试回滚子根观测（仅 OS01_SELFTEST）。 */
void x86_fork_test_watch_free_root(uint64_t *pgdir, pid_t parent_pid);

/* Truncate-snapshot pause hooks in arch_shared_backing_invalidate (OS01_SELFTEST). */
void x86_backing_test_arm_trunc_pause(uint64_t first_dead_index);
bool x86_backing_test_wait_trunc_paused(uint64_t timeout_iters);
void x86_backing_test_release_trunc_pause(void);
void x86_backing_test_disarm_trunc_pause(bool *paused_out, bool *timed_out_out);

#endif /* OS01_SELFTEST */

#endif /* KERNEL_SELFTEST_FORK_H */
