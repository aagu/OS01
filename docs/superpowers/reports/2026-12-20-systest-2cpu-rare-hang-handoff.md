# 稀有 2-CPU systest 停摆：调试 handoff

- **日期**：2026-12-20
- **状态**：**已定位并修复本地 thread_vm_smp_stress 停摆**。exit_waitpid 的 #GP 尚未归因。下文 §1–8 为接手时的调查记录，最新证据见 §9。
- **与 TEST-2 的关系**：与批次内容无关（见 §2 排除项）；批次把 master CI 修绿后才使该步骤连续可达，从而暴露本缺陷
- **关联 run**：`50597377145`（`19859767`，ci failure）、`50600212796`（`0895d245`，ci failure，x86_64 checks 已 rerun --failed 取样）、PR #69（同内容 CI 通过一次）

## 1. 现象

`make OS01_SYSTEST=1 test-syscall QEMU_SMP_MATRIX="1 2"`（CI push 步 "Syscall E2E (1/2 CPUs)"）的 **2-CPU 腿**间歇性停摆：

- guest 发出 `case_start` 后再无 `case_end`，runner 到期报 `FAIL: systest did not complete`；
- 正常整腿 ~28s（本地 21.6s），停摆时 120s 零进度——**真停摆而非慢**；
- CI 两次挂点都在 `thread_vm_smp_stress`（4 线程并发 mmap/mprotect/munmap + join），**CI 侧串口无任何内核 fault 输出**（静默）;
- 1-CPU 腿永远通过（183/183）。

## 2. 已排除项（按证据强度排序）

1. **TEST-2 批次引入的 guest 代码**：`git diff 2e8bb75c 0895d245 -- kernel/ user/systest/ libc/ shared/` 在 VM/线程/signal 路径零改动（仅 selftest 管线：ktest runner 进 `KERNEL_SELFTEST` 构建、退役旗标清理、`SYSTEST_CASE` 声明宏）。
2. **内核栈溢出**：给 TERMINATE 分支每次 kill 加 headroom 探针（`ksp − (base+2048)`）跑 3 次正常 systest，分布 `min=30304 / max=30384`——kill 点内核 RSP 稳定在**区域顶下 ~416B**（栈极浅）；唯一复现样本的崩溃 RSP 低 16 位 `0x7e60` 与正常 kill 点**逐位一致** → 崩溃瞬间栈是浅的。溢出假说否决。
3. **加速器/显示差异**：CI 与本地同为 TCG（无 KVM）、同 `-display none`。
4. **日志锁纪律**：`kernel/log/log.c` 的 `_log_writev` 全程持 `spin_lock_irqsave(&log_lock)`（含 vsnprintf 共享 `static log_buf` + serial 写），`write_serial_buf` 再取 `serial_lock`（次序 log_lock→serial_lock，无反向路径）。
5. **KASan 插桩**：`project.mk:230` 门禁——`KERNEL_KASAN` 与 `OS01_SYSTEST` 互斥，无法对 systest 内核插桩。

## 3. 唯一本地复现样本（硬证据）

复现配方：`taskset -c 0 make OS01_SYSTEST=1 test-syscall QEMU_SMP_MATRIX="2"`，单核宿主，~1/6 轮命中（总产率 ~1/25–1/30）。归档：`build/x86_64-clang/logs/tests/systest/20261220T082832Z-6b9e28492de04339b09705f28f634ba0/`。

事件序（`exit_waitpid` 用例内，`waitpid` 返回 `-ECHILD` 之后）：

```
[PASS] exit_waitpid (repeat wait after exit returns -ECHILD)
task 58 killed by signal 9 (default)              ← TERMINATE 分支 log_err 成功打印
do_general_protection(13),ERROR_CODE:0x0,RSP:0xffff800002c37e60,RIP:0xffff8000001b3b5f
 CS=0x8 SS=0x10 EFLAGS=0x10246(IF=0) CR2=0x6269ff888（#GP 的陈旧残留值）
Backtrace: arch_do_signal_delivery ← do_system_call(+0x28) ← error_code(+0x45)
```

- 崩溃 RIP `0x1b3b5f` = `arch_do_signal_delivery` 内 **TERMINATE 分支 `callq *%rcx`（调 `_log_err_impl`，rcx 经 objdump 确认为合法文本地址 0xffff800000122800）** 返回地址 `0x1b3b5e` 的 **+1 字节**——控制流跳进指令中间（译码为 `subl $2, 0x02000000(%rcx)` → 非规范/无效访问 → #GP(0)）。
- 即：**有东西在 log_err 执行期间把内核栈上的返回地址写坏了 1 字节**，或等价的栈/控制流破坏；随后 `x86_fatal_exception` 进入 `hlt()` 死循环（本地表现为打印 backtrace 后停摆）。
- 接手前的推测（未证实）：CI 的静默停摆可能是同源破坏的另一表现：致命打印之前就卡死（不排除与「console 死锁时静默」的既有 gotcha 同层）。
- 符号解析必须用 `build/x86_64-clang/kernel/kernel.elf`（systest 变体构建）；`kernel/selftest/kernel.elf` 是另一变体的陈旧产物，符号完全对不上。

## 4. 主候选假说（未证实）

1. **exit/reap 生命周期竞态**：waitpid reap 依赖 `__switch_to` → `task_finish_switch`（`kernel/sched/core.c:123`）的 `on_cpu==0` RELEASE 后才 `sched_free_reaped_task`（`kernel/sched/wait.c:183`，kfree `stack_alloc_base` = 释放整个 task_union）。若任何路径在 on_cpu 清零前/清零后仍触碰 prev（或 reap 门有洞），union 被回收复用 → 栈上残留帧被 scribble → 1 字节级返回地址破坏 / 静默 livelock。**仅 2 vCPU 可触发**；`exit_waitpid`（高频 WNOHANG reap + SIGKILL helper）与 `thread_vm_smp_stress`（join/reap 压力）都是高压点。已核对：x86 switch tail 在 NEXT 栈上跑（`cpu/switch.c:248` 注释）、reap 在 task_list_lock 内快照后才 free——协议表面无洞，需动态证据。
2. **日志/console 层共享状态 2-CPU 竞态**：两个 vCPU 同时进入 TERMINATE 分支 log（IF=0、log_lock 竞争），锁内共享 `log_buf` 受保护但 **`printk_fb_write` 在 log_lock 内**（LOG_TARGET=both）——FB 路径若有自身锁序/状态问题可解释静默楔死。

## 5. 在途取证

1. **长程循环**（后台）：最多 40 轮 `taskset -c 0 ... QEMU_SMP_MATRIX="2"`，带两枚探针：
   - `OS01_QEMU_INT_LOG=/tmp/...` → run_test.py 追加 `-d int -D <file>`（QEMU 侧中断 ground truth：`v=13 e=0x0 PC=...`，不经内核符号化）；
   - `x86_fatal_begin` 新增 `CUR:`（task_from_tss，IST 安全）与 `ROFF:`（`regs->rsp − task_union 基址`）——崩溃点区域成员算术。
   命中即停，样本落 `/tmp/os01-test2-logs/int-catch4.log` + 归档 stdout。
2. **CI 样本**：`50600212796` 的 x86_64 checks 已 rerun --failed（同 commit 再跑一次 syscall 步）。
3. 命中后判读：`-d int` 里 #GP 前最后的中断序列（有无 IPI/定时器异常）+ `ROFF` 是否健康（~30K）→ 区分「union 提前回收」vs「其他破坏源」。

## 6. 取证工具链备忘（复盘必读）

- **run_test.py 本地调试补丁（须还原，勿提交）**：`start_qemu` 内 `OS01_QEMU_INT_LOG` env hook 追加 `-d int -D`；TERMINATE 分支的 `[headroom=...]` 探针（两处，`kernel/arch/x86_64/intr/trap.c`）。`x86_fatal_begin` 的 `CUR:/ROFF:` 打印为 keeper 候选（对每次 fatal 都有算术价值）。
- IST 栈上禁止 `get_current_task()`（RSP 掩码推导，返回垃圾）——用 `task_from_tss()`（TSS.rsp0 掩码）。
- QEMU 收尸：`pkill -9 qemu-system-x86`（comm 截断 15 字符，勿 `-f`）。
- systest 归档：`build/<profile>/logs/tests/systest/<UTC-uuid>/{stdout,testchan,result,timings}`；`result.json` 含 `argv/cpu_count/duration_s`。
- 复现产率低：单核 taskset 下 ~1/25；批量循环 `for i in ...; do timeout 400 taskset -c 0 env OS01_QEMU_INT_LOG=... make ... ; done`，失败即拷贝 int 日志并停。

## 7. 下一步

1. 等 §5 两个样本；`-d int` 的 #GP 现场 + `ROFF` 算术二选一定根因层。
2. 若证实 union 提前回收 → 修 exit/reap 时序（候选：TERMINATE 分支的 `do_exit` 前把 `on_cpu` 语义与 reap 门对齐，或延迟 union 回收）；若 ROFF 健康 → 转向日志层共享状态/其他破坏源。
3. 修复后：PR → 观察 CI → 全绿 → ff 合并（本缺陷在 master 上以 ~50% 概率打红 syscall 步，修复前 push 需预期 rerun）。
4. 过渡期缓解（已用一次）：`gh run rerun <run> --failed` 重跑同 commit 的红 job——这是 flake 未定位前的诚实做法，不是修复。

## 8. 时间线（2026-12-20）

- `2e8bb75c` push：ci 绿（syscall 步通过）。
- `19859767`（TEST-2 批次 ff 合并）push：ci 红——syscall 步 2-CPU 挂（首现）+ 两个钉子红（已由 PR #69 修）。
- `0895d245`（PR #69）push：ci 红——syscall 步 2-CPU 再挂（同签名）。
- 本地：单核 taskset 复现 1 次（#GP 硬证据）；随后 30+ 轮未再复现。


## 9. 接手复现与修复

将 `vm_stress_worker` 临时放大到每线程 480000 轮。修复前的双核样本
`20261220T091316Z-d9a59c9f0c544805a902120c6eabdc81` 停在
`thread_vm_smp_stress`。QEMU GDB 多次暂停取样得到以下证据。

- CPU 0 在 `do_page_fault → x86_handle_page_fault → x86_map_private_demand` 自旋，IF=0。
- CPU 1 在 `do_mprotect` 或 `do_mmap` 自旋，IF=1。两个 CPU 等待的都是
  `mm=0xffff800000c01c00` 偏移 0x68 的锁，锁字为 -3。
- 另一线程的内核栈（基址 `0xffff800002c60000`）保存了
  `do_mprotect → user_vm_edit_commit → ret_from_intr → context_run_return_work → arch_context_reschedule_return → schedule`。
  中断发生在持锁区间。x86 普通自旋锁不能阻止中断返回调度，持锁线程被切出后，
  同 CPU 的缺页线程关中断等锁，持锁线程失去继续执行并解锁的机会。

`kernel/arch/x86_64/memory/mmap.c` 的全部六处取锁及对应成功、失败分支改用
`spin_lock_irqsave` / `spin_unlock_irqrestore`。释放退役 VMA、文件引用和写回仍在锁外。
常规回归改为每线程 4096 轮。放大版使用独立镜像和相同的 kernel.bin，
以 `make OS01_SYSTEST=1 test-syscall QEMU_SMP_MATRIX=2 CASE=thread_vm_smp_stress`
指定该镜像运行，样本 `20261220T114620Z-5670642e0803442bb43ad675f8fbf7a4` 通过（47.3 秒）。

CI 旧样本没有 CPU 栈，只能确认挂点一致。§3 的 #GP 需要独立证据，不能据此推断栈写坏或提前回收。

## 10. 通用抢占保护与 lockdep 持锁调度检测（接续）

§9 的 6 处 `mmap.c` 关中断改动已撤回，由通用机制替代：

- 新增每 CPU `preempt_count` 与 `preempt_disable()` / `preempt_enable()` /
  `preempt_count()`（`kernel/include/sched/preempt.h`、`kernel/percpu/percpu.c`，
  `percpu_t` 字段加在 `nr_running` 之后）。`percpu_init_bsp_early()` 发布
  base-ready 后才计数，覆盖 aarch64 在 `arch_boot_percpu()` 之前跑 selftest 的早期路径。
- `spin_lock*` / `spin_trylock*` / `spin_unlock*` 的 lockdep 与普通路径均配对
  调整抢占计数；`raw_spin_*` 不受影响。
- `schedule()` 在 `preempt_count != 0` 时不清空 `need_resched` 直接返回；
  `context_run_return_work()` 在持锁中断返回时跳过软中断与调度请求，
  `need_resched` 保留到下一次安全返回；x86 `arch_context_reschedule_return()`
  不再自行清除 `need_resched`，只由 `schedule()` 消费。
- lockdep 新增 `LOCKDEP_ERR_SCHEDULE_IN_ATOMIC`、`lockdep_check_schedule()`，
  由 `schedule()` 调用；`check_atomic_context()` 统一报告最近持有的自旋锁。
  hosttest `test_schedule_in_atomic` 覆盖嵌套持锁报错与解锁后恢复。

验证（2026-12-20）：

- `make test-host`：213 个宿主二进制通过。
- x86_64 `KERNEL_SELFTEST=1 KERNEL_LOCKDEP=1`（`IMAGE_SUBDIR=selftest-lockdep`，
  `TEST_SELFTEST_IMAGE=.../selftest-lockdep/disk.img`）：PASS，0 violation。
- x86_64 `OS01_SYSTEST=1 test-syscall QEMU_SMP_MATRIX="1 2"`：两组各 183 项通过。
- x86_64 2 CPU `CASE=thread_vm_smp_stress`（每线程 4096 轮）：PASS。
- aarch64 `PROFILE=aarch64-clang KERNEL_LOCKDEP=1 kernel`：构建通过。
- aarch64 `MODE=sched-ap AP_SCHED_CASE=positive`：1/2/4/8 CPU 全部 PASS
  （修复了早期 selftest 中 `preempt_count` 因 `num_cpus==0` 不计数的问题）。
- 已知与本改动无关的既有失败：aarch64 `MODE=sched` 在 `7701e4c1` 改用运行时
  `KTEST_FAILPOINT` 后，positive ELF 仍带 `aarch64_sched_fault_inject`，而
  `qemutests/aarch64_scheduler.py` 的符号审计仍要求 positive 不含该符号，启动 QEMU 前即失败。
