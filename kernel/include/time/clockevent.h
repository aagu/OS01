#ifndef _KERNEL_CLOCKEVENT_H
#define _KERNEL_CLOCKEVENT_H

#include <stdbool.h>
#include <stdint.h>

/* Shared scheduler/timer tick frequency (Hz):
 * x86_64 PIT/LAPIC run at 100 Hz; aarch64 CNTP AARCH64_TIMER_HZ is 100. */
#define OS01_TICK_HZ 100ULL

// 静态注册阶段无显式 tick 源启动：PIT 在 phase 4 由 pit_init 照常启动。

// 显式启动（percpu+GS 就绪后调用）：先掩 PIT，arch_tick_start() 成功则 LAPIC
// 接管，失败则回退 PIT。
void tick_start(void);

// 统一 tick 语义（arch IRQ handler 调用，in_user 表示被中断上下文是否为用户态）：
// jiffies++ → poll 扫描（deadline 纳秒比较）→ accounting（x86 BSP）→ need_resched
// → watchdog → TIMER_SIRQ。EOI 由各 arch handler 负责。
void tick_handler(bool in_user);

#endif
