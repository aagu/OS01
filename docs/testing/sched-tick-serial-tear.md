# aarch64-sched-tick tolerant 依据（2026-12-10）

## 现象

nightly 的 `AArch64 per-CPU tick accounting` 步（MODE=sched-tick，含 8-CPU
矩阵）在 nightly run 48560028736 上超时失败：`[sched-tick] START` 行缺失
（harness 报 "expected exactly one [sched-tick] START, saw 0"），但同一串口
里 late selftest 的全部 case 证据行（`[sched-tick] case=tick-*`）与
`[tick] N` 心跳完整存在，8 个 CPU 全部 online。判定：**START 行在传输层被
撕裂**，不是内核行为变化。

## 证据

- 同一矩阵在上一轮 nightly（48526568736）全绿；
- 本地 QEMU 11.1.4（TCG mttcg，与 CI 同款多线程模型）`MODE=sched-tick`
  8-CPU 连跑 3/3 全绿，START 行完整；
- 内核侧行输出互斥已审计：`serial_printk`（printk.c）、log 层
  （log.c `_log_writev`→`write_serial_buf`）与 tty 路径共享同一把
  `serial_lock`（serial_core.c 唯一定义），aarch64 自旋锁为规范的
  LDAXR/STLXR acquire/release 实现；
- 同族撕裂此前已打中 AP scheduler P1 的 positive-ap 一次（串口行级交织
  样本留存于该 run 日志）。

结论：撕裂来自 QEMU 多 vCPU 线程对 PL011 chardev 的写入聚合（模拟层并发），
2-vCPU GitHub runner 的时序使概率高于本地，属传输噪声而非被测行为。

## 决策

`aarch64-sched-tick` 记为 `timing: tolerant`（ci.yml 中 P1 同款一次性
重试包裹）。若撕裂频率显著上升或开始掩盖真实失败，先在 harness 侧加
协议行校验和（而非放宽判定），再考虑把该套件的串口改为独立管道。
