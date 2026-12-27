# OSREF-5 ① 每核事件追踪双架构 QEMU 验收报告

- **日期**：2026-12-27
- **目标**：验证 `KERNEL_EVENT_TRACE=1` 的每核无锁事件环在 `x86_64-clang` 与 `aarch64-clang` 上的真实记录：引导期跨核 TLB shootdown、`/proc/trace` 的只读打开与 seek 契约、futex 等待/唤醒对、WM 合成器提交；每份快照由一次打开取得、经 `scripts/trace_to_perfetto.py` 校验，并由 Perfetto Trace Processor 导入核对。
- **结论**：**OSREF-5 ① 验收通过**。两个 profile 的 `make test-event-trace`、四个启动检查、暖树镜像序列与全部门禁均通过。计划：[`../plans/2026-12-27-osref-5-percpu-events-plan.md`](../plans/2026-12-27-osref-5-percpu-events-plan.md)。

## 入口与构建参数

```bash
make PROFILE=x86_64-clang test-event-trace                      # TRACE_CASE 缺省：--event-trace --cpus 2
make PROFILE=aarch64-clang test-event-trace
make PROFILE=<profile> test-event-trace TRACE_CASE=disabled     # 未追踪内核，--trace-smoke=disabled --cpus 1
make PROFILE=<profile> test-event-trace TRACE_CASE=single       # 追踪内核单核，--trace-smoke=single --cpus 1
```

| 项 | 值 |
|---|---|
| 内核开关 | `OS01_TESTD=1 KERNEL_LOCKDEP=1 KERNEL_EVENT_TRACE=1`（disabled：`KERNEL_EVENT_TRACE=0`） |
| 编译宏 | `CONFIG_KERNEL_EVENT_TRACE=1`、`CONFIG_EVENT_TRACE_TESTD=1`、`CONFIG_KERNEL_LOCKDEP=1` |
| `KERNEL_VARIANT_NAME` | `lockdep-event-trace-testd`（disabled：`lockdep`） |
| 内核目录 | `build/<profile>/kernel/lockdep-event-trace-testd/`（disabled：`kernel/lockdep/`） |
| 镜像 | `build/<profile>/image/sets/test-gui/testd-lockdep-event-trace/disk.img`（disabled：`sets/test-gui/testd-lockdep/disk.img`） |
| 客体工具 | `/bin/test_event_trace`（仅 `OS01_TESTD=1` 构建）：`capture` / `chunk` / `access` / `futex` / `absent` |
| 运行器 | `qemutests/wm_e2e_test.py --event-trace --cpus 2` + `qemutests/event_trace.py`，QEMU 11.2.0，2 vCPU / 512 MiB |
| 宿主 | 24 核 x86_64 宿主，TCG，未并行其他负载 |

组合内核与镜像 sha256：

| profile | 内核产物 | sha256 | 镜像 sha256 |
|---|---|---|---|
| x86_64-clang | `artifacts/kernel/lockdep-event-trace-testd/kernel.bin` | `9a542362a13a23e1abbe14389638802536072eefa7c11d178776eabd789f4d51` | `f67df83053d3be9c2ae00c8370db24a4238f46a8f6b9873ff2ff54f194db6d92` |
| aarch64-clang | `artifacts/kernel/lockdep-event-trace-testd/kernel.elf` | `7a8f84b40f90a0191fba032d113b8c04f41a258f813e8a8da47afa70b9c5d496` | `99d4d22be09d3efded114a694f684864412b589c15755b3a850b3b01002c132b` |

## 门禁结果

| 命令 | 结果 |
|---|---|
| `make check-test-catalog check-scenarios` | PASS（无 catalog/fragment 漂移；595 场景校验通过） |
| `make test-host` | PASS（232 个宿主测试程序 PASS、0 FAIL，含 `test_event_trace` 16 例） |
| `make test-event-trace-export` | PASS（真实 C 快照夹具 259 个元素，校验后逐字节一致） |
| `make test-harness HARNESS_MODULE=qemutests.test_event_trace` | PASS（ALL MODULES PASSED） |
| `make test-static` | PASS（20 项审计全部 PASS） |
| `python3 -m unittest qemutests.test_event_trace` | PASS（15 tests） |

六项退出码均为 0，无失败日志。`make test-host` 输出中的 `ERROR: kernel selftest: case mutex_basic FAIL` 等行来自 `qemutests/test_kernel_selftest_result.py` 的负路径单元测试（合成日志），属预期输出。

## 暖树镜像序列

每个 profile 在同一暖树上按 **默认 → 追踪 → 追踪+testd → 追踪+testd+lockdep → 追踪 → 默认** 顺序构建 `image`，每步构建后立即检查：`nm` 核对 ELF 符号；用 `mcopy` 取出镜像 ESP（GPT 第 1 分区，扇区 2048）内的 `kernel.bin`（x86_64）或 `kernel.elf`（aarch64）与当步构建产物比对 sha256。12 步全部一致。

| profile | 步骤 | 开关 | IMAGE_VARIANT | 追踪符号 | 探针符号 | lockdep 符号 | ESP 内核 == 构建产物 | 内核 sha256（前 16 位） |
|---|---|---|---|---|---|---|---|---|
| x86_64-clang | 1 | 默认 | （默认） | 否 | 否 | 否 | 是 | `15b8c9b67326de77` |
| x86_64-clang | 2 | `KERNEL_EVENT_TRACE=1` | `event-trace` | 是 | 否 | 否 | 是 | `b68ef4187fc693cd` |
| x86_64-clang | 3 | 追踪 + `OS01_TESTD=1` | `testd-event-trace` | 是 | **是** | 否 | 是 | `5f1f83e162867fff` |
| x86_64-clang | 4 | 追踪 + testd + `KERNEL_LOCKDEP=1` | `testd-lockdep-event-trace` | 是 | **是** | 是 | 是 | `9a542362a13a23e1` |
| x86_64-clang | 5 | 追踪 | `event-trace` | 是 | 否 | 否 | 是 | `b68ef4187fc693cd`（同步骤 2） |
| x86_64-clang | 6 | 默认 | （默认） | 否 | 否 | 否 | 是 | `15b8c9b67326de77`（同步骤 1） |
| aarch64-clang | 1 | 默认 | （默认） | 否 | 否 | 否 | 是 | `344616667498d2c5` |
| aarch64-clang | 2 | `KERNEL_EVENT_TRACE=1` | `event-trace` | 是 | 否 | 否 | 是 | `1ddf63f9fcc9cdb0` |
| aarch64-clang | 3 | 追踪 + `OS01_TESTD=1` | `testd-event-trace` | 是 | **是** | 否 | 是 | `35def369afc4e373` |
| aarch64-clang | 4 | 追踪 + testd + `KERNEL_LOCKDEP=1` | `testd-lockdep-event-trace` | 是 | **是** | 是 | 是 | `7a8f84b40f90a019` |
| aarch64-clang | 5 | 追踪 | `event-trace` | 是 | 否 | 否 | 是 | `1ddf63f9fcc9cdb0`（同步骤 2） |
| aarch64-clang | 6 | 默认 | （默认） | 否 | 否 | 否 | 是 | `344616667498d2c5`（同步骤 1） |

- 默认内核不含任何 `event_trace_*` / `event_ring_*` / `event_snapshot_*` 符号；追踪内核不含 `event_trace_testd_probe`；**探针符号只出现在追踪 + testd 的组合内核**（步骤 3、4）。
- 往返切换开关后同一组合的内核哈希完全相同，暖树上开关切换不会污染产物。
- 追踪符号集合：`event_trace_init` / `event_trace_emit` / `event_trace_table` / `event_ring_push` / `event_ring_head` / `event_ring_read` / `event_snapshot_create` / `event_snapshot_read` / `event_snapshot_destroy`。

## 启动检查

| profile | TRACE_CASE | 镜像 | 结果 | 证据 |
|---|---|---|---|---|
| x86_64-clang | `disabled` | `testd-lockdep` | PASS | `trace_smoke_disabled`：`/proc/trace` 打开为 `ENOENT`，`/proc` 无 `trace` 项，无 `event_trace_tlb` 消息 |
| aarch64-clang | `disabled` | `testd-lockdep` | PASS | 同上 |
| x86_64-clang | `single` | `testd-lockdep-event-trace` | PASS | `trace_smoke_single`：`access` 契约通过；快照 21493 字节、仅 CPU 0（head 124，overwritten 0，missed 0；irq 64、sched_switch 60）；无 `event_trace_tlb` 消息 |
| aarch64-clang | `single` | `testd-lockdep-event-trace` | PASS | 同上；快照 19941 字节、仅 CPU 0（head 116，overwritten 0，missed 0；irq 81、sched_switch 35） |

- **单核跳过**：两个单核启动都没有 `event_trace_tlb` 消息，探针在 `num_cpus < 2` 时不发 IPI、不报告。
- **/proc 根目录对比**（客体工具输出的非 PID 项，已排序）——两架构一致，追踪内核只多一项 `trace`：
  - 未追踪：`block boot_id devices dmesg meminfo mounts netstat platform self stat thermal usbstat`
  - 追踪：`block boot_id devices dmesg meminfo mounts netstat platform self stat thermal trace usbstat`

归档：`build/x86_64-clang/logs/tests/wm/20261227T080500Z-cf078311c9a040f2bca1413067545858/`（disabled）、`…/wm/20261227T080506Z-6b6d901cb2c14b729220305b1f65b332/`（single）；`build/aarch64-clang/logs/tests/aarch64-wm/20261227T080512Z-f532a747929f4f4e80a2d026eb9a0512/`（disabled）、`…/aarch64-wm/20261227T080516Z-5c4564790eab4c73a295bfd14854409b/`（single）。

## 双架构实采证据

每轮 16 个用例全部 PASS：`boot/handshake`、`event_trace_tlb`、`event_trace_syscalls`、12 个常规 WM 用例（`wm_control_lifecycle` … `wm_viewer_remote`），以及紧随 `wm_three_clients_overlap` 的 `event_trace_wm`。每份快照：`scripts/trace_to_perfetto.py` 校验退出码 0；`cmp` 原始快照与 `.perfetto.json` 逐字节一致；Perfetto Trace Processor v60.0 的 `SELECT name, count(*) FROM slice WHERE category='os01' GROUP BY name` 结果与 JSON 逐项计数吻合。`missed` 与 `saturated` 在所有快照中均为 0 / false。

### x86_64-clang

- 归档：`build/x86_64-clang/logs/tests/wm/20261227T080524Z-160650f1f3d54ed8ae1e55839f7f7db8/smp2/`
- 探针消息：`{"ev":"event_trace_tlb","cpu":1,"gen":1,"ok":true}`
- TLB：目标代号 **gen=1**，CPU 1 上 `tlb_ipi`（ID 3）`seq=2 arg0=1 arg1=0`，时间戳 1710982746 ns；此后引导期另有 13 次普通 shootdown（gen 2–14）。irq 记录的架构标识 `arg1=1`（CPU 0：43 条，CPU 1：66 条）。

| 快照 | 字节 / 分块 | CPU 0 head / overwritten / missed | CPU 1 head / overwritten / missed | 各 ID 数量（1 sched_switch · 2 irq · 3 tlb_ipi · 4 futex_wait · 5 futex_wake · 6 wm_frame） |
|---|---|---|---|---|
| `event-trace-tlb.json` | 28577 / 4 | 62 / 0 / 0 | 104 / 0 / 0 | 43 · 109 · 14 · – · – · – |
| `event-trace-futex.json` | 88721 / 11 | 462 / 206 / 0 | 660 / 404 / 0 | 219 · 287 · – · 2 · 4 · – |
| `event-trace-wm.json`（首采） | 91257 / 12 | 9635 / 9379 / 0 | 10227 / 9971 / 0 | 276 · 236 · – · – · – · – |
| `event-trace-wm-retry1.json` | 91544 / 12 | 11948 / 11692 / 0 | 13187 / 12931 / 0 | 282 · 229 · – · – · – · 1 |

- futex：`wait_tid=15`（CPU 0，`futex_wait arg1=1` 带超时），`wake_tid=16`（CPU 0，`futex_wake arg1=1` 唤醒 1 个）。其余 4 条 futex 记录为线程退出路径的唤醒与另一任务（pid 14）的无超时等待，其中一条落在 CPU 1。
- WM：`/tmp/wm.pid` = 103；重采快照中 `wm_frame`（ID 6）`cpu=0 arg0=103 arg1=2`（光标移动的两个矩形），时间戳 37110535132 ns。
- Perfetto：tlb `irq=109 sched_switch=43 tlb_ipi=14`；futex `futex_wait=2 futex_wake=4 irq=287 sched_switch=219`；wm-retry1 `irq=229 sched_switch=282 wm_frame=1`；wm 首采 `irq=236 sched_switch=276`。

### aarch64-clang

- 归档：`build/aarch64-clang/logs/tests/aarch64-wm/20261227T080644Z-cf28aebe3195418d940b9cb54033b904/smp2/`
- 探针消息：`{"ev":"event_trace_tlb","cpu":1,"gen":2,"ok":true}`
- TLB：目标代号 **gen=2**（探针执行前 CPU 1 的 `tlb_ack_gen` 已为 1），CPU 1 上 `tlb_ipi` `seq=2 arg0=2 arg1=0`，时间戳 2080781920 ns。irq 记录的架构标识 `arg1=2`（CPU 0：80 条，CPU 1：59 条）。

| 快照 | 字节 / 分块 | CPU 0 head / overwritten / missed | CPU 1 head / overwritten / missed | 各 ID 数量 |
|---|---|---|---|---|
| `event-trace-tlb.json` | 31932 / 4 | 123 / 0 / 0 | 63 / 0 / 0 | 46 · 139 · 1 · – · – · – |
| `event-trace-futex.json` | 88348 / 11 | 790 / 534 / 0 | 461 / 205 / 0 | 180 · 328 · – · 1 · 3 · – |
| `event-trace-wm.json`（首采） | 90802 / 12 | 8269 / 8013 / 0 | 6314 / 6058 / 0 | 259 · 253 · – · – · – · – |
| `event-trace-wm-retry1.json` | 90976 / 12 | 10452 / 10196 / 0 | 8401 / 8145 / 0 | 250 · 261 · – · – · – · 1 |

- futex：`wait_tid=13`（CPU 0，带超时），`wake_tid=14`（CPU 1，唤醒 1 个）——跨核唤醒；其余为线程退出路径的唤醒。
- WM：`/tmp/wm.pid` = 102；重采快照中 `wm_frame` `cpu=1 arg0=102 arg1=2`，时间戳 40675165680 ns。
- Perfetto：tlb `irq=139 sched_switch=46 tlb_ipi=1`；futex `futex_wait=1 futex_wake=3 irq=328 sched_switch=180`；wm-retry1 `irq=261 sched_switch=250 wm_frame=1`；wm 首采 `irq=253 sched_switch=259`。

### 逐项核对

| 检查项 | x86_64-clang | aarch64-clang |
|---|---|---|
| 握手后首先采 TLB，窗口未被覆盖（两核 overwritten=0） | 是 | 是 |
| 探针消息恰好一条、`ok=true`、目标 CPU 1、代号与 ID 3 记录一致 | gen 1 | gen 2 |
| ID 2 的架构标识 | `arg1=1` | `arg1=2` |
| `access`：写/读写/截断打开 `EACCES`，`dup` 共享偏移，分段读一致，`SEEK_SET` 回读，`SEEK_END` 与溢出 `SEEK_CUR` 返回 `EINVAL` 且不动偏移 | 通过 | 通过 |
| futex：`wait_tid` 匹配 ID 4（带超时）、`wake_tid` 匹配 ID 5（唤醒 1 个） | 15 / 16 | 13 / 14 |
| WM 提交者 PID 匹配 ID 6，矩形数 ≥ 1 | 103 / 2 | 102 / 2 |
| 三份快照合计覆盖 ID 1–6，WM 快照覆盖 CPU 0 与 CPU 1 | 是 | 是 |
| 追踪回传步骤的 testd 输出无截断（未出现 `output_truncated`） | 是 | 是 |

## 观察与说明

1. **WM 采集需要先触发一次真实提交。** `/bin/wm` 按需渲染（零空闲唤醒），三个窗口稳定后不再提交；而到该阶段每核的环已被覆盖约一万次，窗口只保留最近约 1 秒。两架构的多次运行里首采都没有 `wm_frame`，指针移动后的重采恰好捕到 1 条。这是计划“其他缺失须重新触发对应工作负载”的代码化（`TRACE_WM_ATTEMPTS=3`），首采仍按计划紧随画面更新之后执行。
2. **宿主负载下的既有抖动。** 实现期间的第一轮 x86_64 运行中，三个追踪用例通过后，常规用例 `wm_wallpaper_lifecycle` 报 “custom PPM wallpaper did not map”；当时宿主正并行 aarch64 构建（`-j12`）与另一台 QEMU。该用例在固定 `sleep 0.5` 后启动 `wm_wallpaper`（`wm_e2e_test.py` 既有代码），WM 套接字未就绪即连接失败。单独重跑以及之后的共 6 轮完整运行（含本报告两轮）均通过，判定为宿主负载时序抖动，与本分支改动无关。
3. **既有的引导噪声。** 串口日志在 init 启动 testd 之后有一行 `sh: write error: Math result not representable`，两架构的通过运行中均出现，与追踪无关。
4. **Perfetto Trace Processor 不在仓库内。** 本机原先没有该工具；按官方启动脚本给出的地址取了预编译二进制（`perfetto-luci-artifacts/v60.0/linux-amd64/trace_processor_shell`，15955800 字节）放在独立临时目录，未做全局安装。
5. **未纳入目录与 CI。** `test-event-trace` 目前只是独立 make 目标（计划范围），未登记为 `qemutests/suites.py` 的 suite，也不在夜间调度中。

## 提交

| 提交 | 内容 |
|---|---|
| `2aae3c23` | `trace: add per-CPU event ring and overwrite tests` |
| `d553f41d` | `trace: enable per-CPU recording and instrument kernel events` |
| `c6d79924` | `trace: export validated Chrome Trace snapshots` |
| `ce682da8` | `procfs: expose immutable per-open event trace files` |
| `7e476de0` | `test: capture live per-CPU traces on both QEMU architectures` |
| （本提交） | `docs: record OSREF-5 event tracing acceptance` |
