# x86 systest `53_cow_kernel_outputs` 夜间红灯：TTY 短读竞态定位

2026-11-29，基于夜间 CI run [`46257776843`](https://github.com/aagu/OS01/actions/runs/46257776843)（`schedule`，SHA `c0f369f8`）的定位调查。
本文件记录定位结论、证据，以及同日实施的两处修复（用例侧循环读满载荷 + 报告器区分
可选 SKIP 与 FAIL）及其 RED/GREEN 证据；内核侧的治本方案仍未实施，见文末「仍未实施」。

## 症状

失败 job 为 `full CPU/RAM/fault matrix`，失败步骤为 `Syscall E2E at 1/2/4/8 CPUs`
（`make OS01_SYSTEST=1 SYSTEST_TIMEOUT=240 test-syscall QEMU_SMP_MATRIX="1 2 4 8"`，
`.github/workflows/ci.yml:366`）。该步骤内：

```
  [test-qemu] systest @ 1 CPU(s)
PASS: all 159 syscall tests passed
  [test-qemu] systest @ 2 CPU(s)
PASS: all 159 syscall tests passed
  [test-qemu] systest @ 4 CPU(s)
FAIL: systest case 53_cow_kernel_outputs: assertion_failures_4
FAIL: systest case sendto_user_boundaries: no_udp_socket
make[1]: *** [.../mk/components/run.mk:1423: test-qemu] Error 1
```

1/2 核通过，**4 核失败**，8 核因前一步失败未执行。同一 SHA 的 push run
[`46242343372`](https://github.com/aagu/OS01/actions/runs/46242343372) 是绿的，但其
`full CPU/RAM/fault matrix` job 被 `schedule` 条件跳过（`.github/workflows/ci.yml:339`），
因此 push 路径根本不会跑到 4/8 核 —— 这一失败只在夜间暴露。

### 两条 `FAIL:` 里只有一条是真的

`sendto_user_boundaries: no_udp_socket` 在 guest 侧是
`[TEST] SKIP sendto_user_boundaries reason=no_udp_socket`，即 `required=0` 的合法跳过
（systest QEMU 不带 NIC，`socket()` 失败；见 `user/systest/test_net.c:7-17`）。

`parse_v1` 把 FAIL 与 SKIP 的 reason 写进同一个 `pr.reasons`
（`qemutests/harness/result.py:363-370`），只有 `pr.failed` 只累加 FAIL；而
`qemutests/run_test.py:650-653`（修复前）在 `pr.failed > 0` 时把 `pr.reasons` **全部**用
`FAIL: systest case ...` 前缀打印。于是这条 required=0 的 SKIP 只在存在真实失败时
才冒出来，1/2 核那两轮同样 SKIP 却整轮 PASS。真实失败只有
`53_cow_kernel_outputs` 一条。

## 证据：字节级记账

证据目录（来自 run 的 `full-matrix-test-logs` artifact）：
`build/x86_64-clang/logs/tests/systest/20261129T113707Z-3300264055774f00b9a99dea0766dda0/`
（4 CPU，FAIL）。guest stdout 片段：

```
--- cow kernel outputs ---
[TEST] BEGIN 53_cow_kernel_outputs
fork: pid=2 returned 118
[COW TTY READY 0]
[COW OUTPUT] region=0 path=2 read=1 errno=22
[FAIL] cow_output_r0_p2_child: kernel output privatized child's untouched COW buffer
[TEST] FAIL 53_cow_kernel_outputs reason=assertion_failures_4
```

- `read=1`：**短读**。`read()` 返回 1 表示成功读到 1 字节，`errno=22` 是调用成功后
  的残留值（用例无条件打印 `errno`，仅在 `n != 4` 时才有意义）。
- regions 1/2/3 **没有** `[COW OUTPUT]` 行 → 它们读到了 4 字节（`n == 4`），但内容
  不等于 `"COW!"` → 子进程走 `_exit(3)`（`user/systest/test_mem.c:1070-1071`，修复前
  行号，见下方「根因」小节的行号说明），
  父进程 `CHECK3` 因 `status != 0` 失败。

逐字节记账（每个 region 一次握手，harness 回 `"COW!"` 四字节）：

| region | 读到的 | 环内残留 |
|---|---|---|
| 0 | 1 字节（`"C"`） | `"OW!"`（3 字节）|
| 1 | 4 字节 `"OW!C"` → memcmp 失败 | `"OW!"`（3 字节）|
| 2 | 4 字节 `"OW!C"` → memcmp 失败 | `"OW!"`（3 字节）|
| 3 | 4 字节 `"OW!C"` → memcmp 失败 | `"OW!"`（3 字节）|

该模型唯一自洽：region0 消费掉的 1 字节必须是**本区 payload 的首字节**。

- 若消费的是陈旧字节，region1 会读到完整的 `"COW!"` 并通过 —— 与日志矛盾；
- 若有字节丢失，region1 同样会读到 `"COW!"` 并通过 —— 与日志矛盾。

即：**没有丢字节、没有陈旧字节，只是短读**，且短读留下的 3 字节把后续 region 的
字节流整体前移。`qemutests/run_test.py:603-607` 的注释早已记录过同构现象
（"region 0 passes, regions 1-3 read `\nCOW` and FAIL the memcmp"），只是当时归因于
harness 多发了一个换行字节。

## 根因

> 本节描述的是**修复前**（`c0f369f8`）的代码，`user/systest/test_mem.c` 的行号按该
> 版本计；内核侧的行号不受本次修复影响，仍然有效。

用例侧（`user/systest/test_mem.c:1020-1096`，修复前）：

- path==2 分支（`:1044-1051`）`open("/dev/tty0", O_RDONLY)` 后 `TCSETS` 设置
  `c_lflag = ISIG`（无 `ICANON`）→ 非规范模式，`VMIN=1`/`VTIME=0`。
- 子进程打印 `[COW TTY READY <region>]` 后执行 `read(fd, buf, 4)`（`:1063`），
  并**要求恰好 4 字节**（`:1065`）。

内核侧：

| # | 位置 | 行为 |
|---|---|---|
| 1 | `kernel/driver/serial.c:53-77` | COM1 IRQ 在 BSP 上 `while (LSR & 1)` **逐字节** `tty_push_input()`（`:75`）；`serial_poll()`（`:125-149`）同构 |
| 2 | `kernel/tty/tty.c:141-185` | `tty_push_input()` 每推入 1 个字符就 `tty_wake_waiters()`（`:182-184`）|
| 3 | `kernel/tty/tty.c:51-81` | `tty_wake_waiters()` → `task_wake(t)` |
| 4 | `kernel/sched/core.c:155-219` | `task_wake()` 把任务入到 `percpu_data[t->cpu]` 的 rq；**若目标 CPU ≠ 当前 CPU** → `sched_notify_remote_cpu()`（`:217-218`）|
| 5 | `kernel/sched/balance.c:93-111` + `kernel/arch/x86_64/cpu/sched_notify.c:17-22` | → `ipi_send(..., IPI_VECTOR_RESCHED)` |
| 6 | `kernel/arch/x86_64/intr/apic/ipi.c:45-54` | resched IPI 在目标 AP 置 `need_resched`（`:49`）→ AP 立刻抢占运行该读者 |

于是：阻塞在 `read()` 的子进程被唤醒后，可能在 **AP 上与 BSP 仍在
`serial_handler` 排空循环里并发执行**，看到的环里只有第 1 个字节 → 短读。

**1 核为何免疫**：所有 IRQ 都用 `set_intr_gate_raw` 装 interrupt gate
（`kernel/arch/x86_64/intr/irq.c:53`），进中断即清 IF → BSP 上的 `serial_handler`
不可被调度器抢占，4 字节全部入环后读者才运行；且 1 核没有 AP，
`sched_notify_remote_cpu` 不会发出 resched IPI。

**语义前提**：非规范模式下 `read()` 有多少返回多少（短读合法）是 POSIX 行为，
`kernel/include/tty/tty.h:67-70` 也把 `tty_read` 的契约写成"读至多 size 字节"。
所以内核行为本身没有违约，**用例"必须恰好读到 4 字节"的假设不成立**；
内核侧的逐字节唤醒只是把这个假设的脆弱点放大了。

## 复现

本地 24 核机器，guest 不超卖时几乎复现不出：

| 配置 | 结果 |
|---|---|
| 4 CPU guest，未加压 | 12/12 通过 |
| 8 CPU guest，未加压 | 3/3 通过 |

CI runner 是 `ubuntu-24.04`（4 vCPU）却要跑 `-smp 8` 的 guest，属于**超卖**；这是
CI 上更容易命中的关键。把 guest 与 3 个 CPU burner 一起 `taskset` 到 4 个 host CPU
模拟该超卖后：

```sh
taskset -c 0-3 make OS01_SYSTEST=1 SYSTEST_TIMEOUT=240 \
    test-qemu SUITE=systest QEMU_SMP_MATRIX="8"
```

**8 轮中第 1 轮即复现**（≈12.5%），失败轮 guest 目录：
`build/x86_64-clang/logs/tests/systest/20261129T124156Z-3377291be9604bc99b20fbef045d1146/`

```
[COW TTY READY 0]
[PASS] cow_output_r0_p2_child
[COW TTY READY 1]
[COW OUTPUT] region=1 path=2 read=1 errno=22
[FAIL] cow_output_r1_p2_child
[COW TTY READY 2]
[COW OUTPUT] region=2 path=2 read=3 errno=22
[FAIL] cow_output_r2_p2_child
[COW TTY READY 3]
[PASS] cow_output_r3_p2_child
```

本次短读长度是 1 和 3（CI 那次是 1+1+1+1），落点不同 → 只挂 2 条断言而非 4 条；
region3 之所以 PASS，是因为 region2 残留的 `"COW!"` 正好被它读到、内容正确 ——
这与上面的字节流位移模型一致。扫描全部 10 轮 guest 日志，**只有失败轮出现短读**
（`read=1` / `read=3`），其余各轮 `shorts: none`。

## 历史与影响面

同一族故障至少三次夜间 CI 出现，跨不同 SHA：

| 日期 | Run | SHA | 核数 | 签名 |
|---|---|---|---|---|
| 2026-10-12 | [`38235268805`](https://github.com/aagu/OS01/actions/runs/38235268805) | `d64a194f` | 8 | `FAIL: systest did not complete`（同握手超时/停滞）|
| 2026-11-26 | [`45814899384`](https://github.com/aagu/OS01/actions/runs/45814899384) | `eb06c2a8` | 2 | `53_cow_kernel_outputs: assertion_failures_4`（与本次**完全相同**）|
| 2026-11-29 | [`46257776843`](https://github.com/aagu/OS01/actions/runs/46257776843) | `c0f369f8` | 4 | `53_cow_kernel_outputs: assertion_failures_4`（与本次**完全相同**）|

2026-11-26 那轮的 1 CPU PASS / 2 CPU FAIL 目录：
`build/x86_64-clang/logs/tests/systest/20261126T115847Z-127397ee78524b92adc7485b19a2029a/`。

仓库自身已有两处记录，但未把它识别为可复现的竞态：

- `docs/testing/testing-policy.md:278`：「首次 `systest` 矩阵在 8 核遇到一次 TTY 短读，
  随后旧入口单跑 8 核和新入口完整复跑都通过。」
- `qemutests/run_test.py:575`：「CI run 38235268805 (scheduled full-matrix job, 8-CPU
  systest flake)」。

影响面：

- `53_cow_kernel_outputs` 是 `required=1`，失败即致命（`user/systest/systest.c:490`）。
- `config/test-ci-schedule.json` 中 `systest` 为 `tier=pr, timing=strict` → 夜间这一步
  无重试、无 `|| true`，一次 flake 即把整个夜间 job 打红（对比 `aarch64-sched-ap` /
  `gui` / `terminal-present` 在 tolerant 白名单内）。
- flake 账本（`make test-flake-report FROM_CI=6`）当前为 `systest 21 runs / 2 fails /
  1 consecutive fail`；`QUARANTINE_STREAK_THRESHOLD = 3`
  （`qemutests/flake_report.py:31`）→ 再连续 2 次夜间失败即触发
  `PENDING-ADJUDICATION`。
- 夜间 strict 的 `systest-repeat` 复用同一个四字节握手
  （`qemutests/x86_64_systest_repeat.py:184-187`），本轮因前一步失败被跳过，尚未暴露。
- 失败时（`c0f369f8`）的 master（`8c236ba6`）相对 `c0f369f8` 只改动 aarch64 与相关
  qemutests，**未触碰** `kernel/tty` / `kernel/driver/serial.c` / `kernel/sched` /
  `user/systest` / `qemutests/run_test.py` → 该次红灯与最近的提交无关。本次修复只动
  `user/systest/test_mem.c` 与 `qemutests/run_test.py`，内核侧一行未改。

## 已实施的修复（2026-11-29）

### 修复 1 —— 用例侧：循环读满载荷（`user/systest/test_mem.c`）

新增 `cow_read_full()`：循环 `read()` 直到读满 `want` 字节（EINTR 重试；EOF 提前退出并
返回已读字节数；错误时保留 errno 供诊断）。子进程的 4 字节读取改走它。

- 每个 region 恰好消费 4 字节 → 残留位移消失，后续 region 不再读到错位字节流；
- 首次写入仍由**第一次** `read()` 触发 → 「内核输出是子进程 COW 缓冲区的第一次写」
  这一被该用例钉住的语义不变；
- 非规范模式下短读是 POSIX 合法行为，所以这是修用例的错误前提，**不是**改内核语义。

同时新增 **path 4**（确定性回归）：父进程 fork 前只往管道写 1 字节；子进程写「准备读」
信号后，父进程再补 3 字节（`poll` 有界等待 + 20 ms 延迟）。载荷因此必然跨多次
`read()` —— 这是 TTY 短读竞态的确定性孪生，且**不依赖时序运气**：即使分片没有发生，
修复后的代码依然通过（只是覆盖面变小），不会引入新的偶发失败。

#### RED 证据（变异验证）

把 `cow_read_full` 变异回单次 `read`（删除累积循环）：

| 轮次 | 结果 |
|---|---|
| 修复后（1 CPU） | `PASS: all 159 syscall tests passed`；path 4 四个 region 全 PASS |
| **变异（1 CPU）** | `FAIL: systest case 53_cow_kernel_outputs: assertion_failures_4`；四个 region 全 `[COW OUTPUT] region=N path=4 read=1 errno=22 reads=1` |
| 还原（1 CPU） | `PASS: all 159 syscall tests passed` |

`reads=1` 说明变异体只发起了一次 `read()` 且只拿到 1 字节 —— 正是原缺陷的形状。
变异在 1 核上稳定复现（与 SMP 竞态无关），因此 path 4 是一个**确定性**回归护栏：
任何把累积循环改回单次读取的改动都会立刻打红它。

### 修复 3 —— 报告器侧：把可选 SKIP 与 FAIL 分开（`qemutests/run_test.py`）

改用 `pr.terminal_status` 区分两种终态：SKIP 以 `SKIP:` 前缀单列，FAIL 仍是 `FAIL:`。
`required=1` 的 SKIP 不会走到这个分支 —— `parse_v1` 已把它记为协议错误并先行返回。

#### RED 证据

新增 `qemutests/test_run_test_harness.py::SystestSuiteTests::test_systest_optional_skip_is_not_reported_as_a_failure`
（并扩展 `_systest_v1_trace` 支持 `skipped=` / `required0=`）。修复前失败信息：

```
AssertionError: 'FAIL: systest case sendto_user_boundaries:' unexpectedly found in
'FAIL: systest case 53_cow_kernel_outputs: assertion_failures_1
FAIL: systest case sendto_user_boundaries: no_udp_socket
'
```

—— 与 CI 那两行形状逐字同构。修复后通过。

### 仍未实施

1. **内核治本** —— `tty_push_input` 逐字节唤醒 → 改为生产者一次排空后**只唤醒一次**
   （需新增 batch API 或拆分 push/wake，`serial_handler` / `serial_poll` 排空完再
   wake），使读者被唤醒时环内已是完整 payload。**不要**把 `tty_read` 改成阻塞等满，
   那会破坏非规范模式的 POSIX 语义与交互式读。当前 `hosttests/` 没有覆盖 TTY
   read/wakeup 语义，配套回归需要新建。
2. **若短期不动内核** —— 给夜间 systest 加 tolerant + 重试，或按 `resolution` 同样
   的"待裁决"方式登记进 flake 账本（`config/flake-ledger.json` 的 `decisions`）。
   修复 1 落地后这两项都不再紧急 —— 夜间红灯的直接成因已被消除。

## 验证与限制

### 定位阶段已完成

CI job/step 结论与日志；`full-matrix-test-logs` 与 `flake-ledger` 两个 artifact 的下载
解析；`parse_v1` / `run_test.py` 报告路径的源码走查；串口 IRQ → `tty_push_input` →
`task_wake` → resched IPI 的源码走查；3 次历史夜间 run 的签名比对；本地 4 CPU × 12 轮、
8 CPU × 3 轮（未加压）与 8 CPU × 8 轮（超卖加压）的复现尝试。

### 修复阶段已完成

- 修复 3 的 RED→GREEN：新增回归测试修复前红（见上），修复后绿；
  `python3 -m unittest qemutests.test_run_test_harness` 全绿。
- 修复 1 的 RED→GREEN：变异（删除累积循环）→ 1 核稳定红、path 4 四个 region 全
  `read=1 reads=1`；还原 → 1 核 `PASS: all 159 syscall tests passed`。
- `make check-test-catalog`、`make test-harness`、`make test-host`、
  `make PROFILE=x86_64-clang test-static`：见本节末「回归结果」。

### 回归结果

| 检查 | 结果 |
|---|---|
| `make check-test-catalog` | PASS（无漂移）|
| `make test-harness` | PASS |
| `make test-host` | PASS |
| `make PROFILE=x86_64-clang test-static` | PASS |
| `make OS01_SYSTEST=1 test-syscall QEMU_SMP_MATRIX="1 2"` | PASS |
| `make test-qemu SUITE=phase-0 QEMU_SMP_MATRIX="1 2"` | PASS |
| `make KERNEL_SELFTEST=1 KERNEL_SELFTEST_SMP=8 test-kernel-selftest` | PASS |
| 超卖加压 8 CPU × 30 轮（修复后） | 0 失败（修复前同条件 1/8 失败）|

### 限制

- 字节级记账是从 guest stdout 推导的，不是对 TTY 环缓冲的直接观测；它同时解释了
  两次 CI 运行与一次本地运行，且本地复现的短读长度（1、3）落在同一模型内，但
  仍属间接证据。
- 本地复现依赖"guest 超卖 + 宿主加压"条件；空闲 24 核机器上 4/8 核均未复现，
  因此复现率数字（≈12.5%）只对应超卖条件，不等于 CI 上的实际命中率。
- 2026-10-12 那轮（`38235268805`）的签名是握手超时（`systest did not complete`），
  与本次的短读不同签名但同属 COW/TTY 握手族；本次调查未复现该变体。
- 修复 1 修的是**用例的错误前提**，不是内核。内核侧逐字节唤醒（`tty_push_input`）
  仍然存在，只是用例不再依赖"载荷一次性到达"。这消除了夜间红灯，但没有改变内核
  在 SMP 下向读者暴露部分载荷的行为 —— 若其他路径也假设"一次 read 拿满"，它们仍会
  暴露在同一竞态下（当前仓库内没有第二处这样的假设）。
- 修复 3 只改 `qemutests/run_test.py` 这一处报告路径。`qemutests/check_kernel_selftest.py`
  与 `qemutests/run_hosttests.py` 本来就按 `terminal_status` 过滤，无需改动；
  `qemutests/aarch64_systest.py` 只报聚合计数，不存在同类误标。
