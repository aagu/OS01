#ifndef ARCH_SMP_H
#define ARCH_SMP_H

#include <stdint.h>
#include <stdbool.h>
#include <lib/cpumask.h>

struct percpu;

/* 统一 AP C 入口签名（双架构汇编入口均按各自 ABI 传入 cpu_id 与 struct percpu *） */
typedef void (*arch_smp_ap_entry_t)(uint32_t cpu_id, struct percpu *cpu)
    __attribute__((noreturn));

/* 统一 SMP 启动失败阶段分类 */
enum smp_boot_stage {
    SMP_STAGE_INVARIANT = 0, /* 前置或后置状态不变量违背 */
    SMP_STAGE_PREPARE,       /* AP 资源准备失败（如 idle 栈/metadata/发布失败） */
    SMP_STAGE_ACTIVATE,      /* 底层唤醒失败（如 PSCI 不可用或 CPU_ON 拒绝） */
    SMP_STAGE_ONLINE,        /* AP 未在有界预算内发布 online / boot ACK */
    SMP_STAGE_SCHEDULER,     /* AP 未在有界预算内发布 scheduler_ok（x86_64） */
};

/* 最近一次 arch_smp_boot_aps() 的只读诊断快照。
 *
 * 成功与失败路径都完整填充：失败瞬间的 requested / online /
 * online_mask 记录的是失败发生当刻的真实状态，而不是零值。
 *
 * 跨架构一致语义：
 * - requested: 本次请求的 CPU 总数（含 BSP）。失败时亦填。
 * - online:    已完成「该架构握手契约」并确认上线的 CPU 数（含 BSP）。
 *              x86_64 = online + ipi_ready + scheduler_ok 全部满足；
 *              aarch64 = boot ACK 被 BSP 观测到。
 * - online_mask: 上述 CPU 的位图（bit i = 逻辑 CPU i 已确认上线）。
 */
struct arch_smp_boot_status {
    uint32_t requested;              /* 请求的总 CPU 数（含 BSP） */
    uint32_t online;                 /* 确认上线的 CPU 数（含 BSP） */
    cpumask_t online_mask;           /* bit i = 1 表示逻辑 CPU i 已确认上线 */
    uint32_t failed_cpu;             /* 失败的逻辑 CPU ID（成功时为 0） */
    enum smp_boot_stage failed_stage;/* 失败阶段 */
    int32_t  arch_rc;                /* 架构底层错误码（如 PSCI rc 或 -ETIMEDOUT） */
};

/*
 * 记录一次失败：失败核、失败阶段与底层错误码。
 *
 * requested / online / online_mask 由调用方在失败瞬间按真实状态
 * 填好后保持不变 —— 本函数绝不触碰这三个进度字段（历史缺陷：
 * 失败路径把它们留成零值，读起来像「一个 CPU 都没请求」）。
 *
 * 两架构共用这一份实现，保证失败路径快照语义一致。
 */
static inline void arch_smp_status_fail(struct arch_smp_boot_status *st,
                                         uint32_t failed_cpu,
                                         enum smp_boot_stage stage,
                                         int32_t arch_rc)
{
    st->failed_cpu = failed_cpu;
    st->failed_stage = stage;
    st->arch_rc = arch_rc;
}

/*
 * 逐位清点 64 位掩码的置位数。
 *
 * 刻意不使用 __builtin_popcountll：x86_64 内核是 freestanding 且
 * 未启用 -mpopcnt，clang 会把 popcount 降级成 __popcountdi2 libcall，
 * 而 compiler-rt 对内核是 opt-in（见 mk/profiles/x86_64-clang.mk），
 * runtime/builtins/ 也不含 popcount —— 那会是链接期事故。逐位清点
 * 虽慢，但只在诊断/自检路径调用，且对两架构都完全 freestanding 安全。
 */
static inline uint32_t arch_smp_popcount64(uint64_t v)
{
    uint32_t n = 0;
    while (v) {
        n += (uint32_t)(v & 1u);
        v >>= 1;
    }
    return n;
}

/*
 * 快照自洽性检查：
 *   - online_mask 的置位数必须等于 online；
 *   - online 不得超过 requested；
 *   - online_mask 的置位不得越过 requested 指定的 CPU 范围。
 *
 * requested >= 64 时无法用位掩码表达 CPU 上界（online_mask 只有 64
 * 位），此时跳过第三项检查（高位尾字按 requested 掩码单独校验）。
 */
static inline bool arch_smp_status_consistent(const struct arch_smp_boot_status *st)
{
    if (!st)
        return false;
    if (st->online > st->requested)
        return false;
    if (!st->online_mask.bits)
        return st->online == 0u;
    if (st->requested == 0u)
        return st->online == 0u;
    uint32_t nw = (st->requested + 63u) / 64u;
    uint32_t count = 0;
    for (uint32_t w = 0; w + 1u < nw; w++) {
        count += arch_smp_popcount64(st->online_mask.bits[w]);
    }
    uint32_t rem = st->requested % 64u;
    uint64_t tail_mask = (rem == 0u) ? ~0ULL : ((1ULL << rem) - 1ULL);
    uint64_t tail_word = st->online_mask.bits[nw - 1u];
    if (tail_word & ~tail_mask)
        return false;
    count += arch_smp_popcount64(tail_word & tail_mask);
    return count == st->online;
}

/*
 * 单入口 SMP AP 启动（强覆盖，双架构各自实现）：
 * - cpu_count:    逻辑 CPU 总数（含 BSP，必须满足 1 <= cpu_count <= percpu 表容量）
 * - entry:        非空统一 AP C 入口（由公共层传入 smp_ap_common_entry）
 * - per_cpu_data: 指向全局 percpu_data[0..cpu_count-1]
 *
 * 返回值：
 * - 0：所有 AP（1..cpu_count-1）均成功完成本架构阶段 8 握手；
 * - 负 errno（-EINVAL / -ENOMEM / -ENODEV / -EIO / -ETIMEDOUT）：
 *   任一 AP 失败，且 arch_smp_last_status() 已记录失败核、阶段与底层错误码。
 */
int arch_smp_boot_aps(uint32_t cpu_count,
                      arch_smp_ap_entry_t entry,
                      struct percpu *per_cpu_data);

/* 只读查询最近一次 arch_smp_boot_aps() 的状态快照（强覆盖）。
 *
 * 返回的是该次调用结束时的快照：成功与失败路径均完整填充
 * requested / online / online_mask（失败时为失败瞬间的真实状态），
 * 失败路径另填 failed_cpu / failed_stage / arch_rc。 */
const struct arch_smp_boot_status *arch_smp_last_status(void);

/* 公共 AP C 入口状态机（由 kernel/core/smp.c 实现，暴露原型以供宿主单测直接驱动） */
void smp_ap_common_entry(uint32_t cpu_id, struct percpu *cpu)
    __attribute__((noreturn));

/*
 * AP 生命周期底层钩子（强覆盖，仅由 kernel/core/smp.c::smp_ap_common_entry 调用）：
 * 1. arch_smp_ap_cpu_init:          本核硬件初始化，必须在 online=1 发布前完成
 * 2. arch_smp_ap_post_online:       online=1 发布后、开中断前的架构握手
 * 3. arch_smp_ap_publish_ipi_ready: 开中断并执行屏障后发布 ipi_ready=1
 * 4. arch_smp_ap_enter_idle:        进入 idle / 调度交接循环（永不返回）
 */
void arch_smp_ap_cpu_init(uint32_t cpu_id, struct percpu *cpu);
void arch_smp_ap_post_online(uint32_t cpu_id, struct percpu *cpu);
void arch_smp_ap_publish_ipi_ready(uint32_t cpu_id, struct percpu *cpu);
void arch_smp_ap_enter_idle(uint32_t cpu_id, struct percpu *cpu)
    __attribute__((noreturn));

/*
 * 可选的 BSP 启动后钩子（kernel/core/smp.c 提供弱默认 no-op）：
 * 仅在所有 AP 启动成功后、subsys_prepare_cpus() 之前执行。
 * aarch64 强覆盖用于执行 test_spinlock_smp(online_cpus)。
 */
void arch_smp_post_boot_hook(uint32_t online_cpus);

#endif /* ARCH_SMP_H */
