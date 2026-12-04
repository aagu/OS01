# 两个内核 flaky 的定位报告：`x86_fork_truncate` 的 -ETIMEDOUT 与 `exec_replace` 的挂死

本文保留修复前的调查记录。处置结果见 [2026-12-04 变更记录](../../changelog.md#2026-12-04)。

2026-12-04，基线 master `84f4ac93`（PR #38 已合入；`c9cff1e7` 的两个 master 级 flaky 修复
——selftest 专用 inittab 与 `h11_signal_e2e` 信号竞态窗口——已在上游）。

本文件记录两个**仍未修复**的内核 flaky 的症状、证据与定位结论。二者都**未修、未声称已修**；
文末「仍未实施」列出各自的下一步方向。本文只写分析，未改动任何生产代码。

## 摘要

| # | 失败用例 | 套件 | 失败形态 | 定位结论 | 状态 |
|---|---------|------|---------|---------|------|
| 1 | `x86_fork_truncate` | `kernel-selftest` | 用例返回 `-1`（guest 侧 `fork ret=-110`） | **机制已完全定位**：两个各自独立起算的 500 jiffies 预算互不重叠 + 子进程忙等暂停 + CI 超卖 | 未修 |
| 2 | `exec_replace` | `systest` | 整个套件挂死（120 s 无输出） | **挂死点已精确到一对交互**：父进程读 `/proc/<pid>/maps` 与子进程 `mmap`/`munmap` 循环并发；机制推断到 `mm->lock` 的关中断自旋 vs. OS01 `spin_lock` 不关抢占 | 未修（缺一次内核侧确证插桩） |

**两者都不是本轮 dropbear 变更引入的回归**：对应用例本身是 2026-12-02/03 才引入的新用例
（`d37708b3` selftest 用户态 fork 探针、`3d88559a` 共享映射策略、`d699a0ae` `exec_replace`），
自引入起就带 flakiness；本轮（`c9cff1e7`）修复的是**另外**两个问题（串口提示符污染与信号投递
竞态），与本文两个用例无交集。

---

## 一、`kernel-selftest` / `x86_fork_truncate`

### 症状

CI job `x86_64 checks` 的 `make KERNEL_SELFTEST=1 KERNEL_SELFTEST_SMP=8 test-kernel-selftest`
步骤失败：

```
2026-12-04T09:51:12.1223621Z ERROR: kernel selftest: case x86_fork_truncate FAIL: rc_-1
2026-12-04T09:51:12.3134426Z make: *** [.../mk/components/run.mk:2044: test-kernel-selftest] Error 1
```

（run [`47309287018`](https://github.com/aagu/OS01/actions/runs/47309287018) attempt 1，
job `144960199620`。同一 run 里还并发了串口提示符污染的报错，那是 `c9cff1e7` 已经修掉的另一件事，
与本用例无关。）

guest 串口给出的真实失败形态（本地复现同样命中，输出逐字一致）：

```
[selftest] x86_fork_truncate: fork ret=-110 child=0
[selftest] x86_fork_truncate(snapshot_first_present): FAIL (pp=0 tp=0 tto=0 wdone=0 trc=-1 pte=0 seen=1 k_ok=0 u_ok=0 reap=1 b1p=1)
[TEST] BEGIN x86_fork_truncate
[TEST] FAIL x86_fork_truncate reason=rc_-1
[TEST] END suite=kernel-selftest total=48 passed=47 failed=1 skipped=0
```

`fork ret=-110` 即 `-ETIMEDOUT`（`kernel/include/errno.h:76`：`ETIMEDOUT 110`）。

### 根因：两个独立起算的 500 jiffies 预算互不重叠

用例由**协调者**（内核自测任务）与**用户态探针**（`/bin/x86_fork_probe`）通过 `/tmp` 标志文件
握手，配合一个内核侧 fork 暂停钩子完成。关键代码：

| 位置 | 行为 |
|---|---|
| `kernel/selftest/test_x86_fork_lifecycle.c:32` | `#define FORK_WAIT_TICKS 500U /* 5 seconds at 100 Hz */` |
| `test_x86_fork_lifecycle.c:971` | 协调者把 fork 暂停点挂在 `SCHED_FORK_TEST_X86_BEFORE_PUBLISH` |
| `test_x86_fork_lifecycle.c:976` | `x86_backing_test_arm_trunc_pause(1)`：给截断 worker 装上第二个暂停点 |
| `test_x86_fork_lifecycle.c:978` | `write_vfs_flag(PATH_GO)`：**放行探针去 fork** |
| `test_x86_fork_lifecycle.c:988-996` | 协调者的等待预算：`start = jiffies` **在写 GO 之后**才起算，循环体是 `sched_fork_test_x86_wait_paused(100000)` + `schedule()` |
| `test_x86_fork_lifecycle.c:1020` | 协调者还要在**第三个 CPU** 上拉起 trunc worker（`kernel_thread_on_cpu`） |
| `test_x86_fork_lifecycle.c:1025` | 再等 worker 抵达自己的暂停点 `x86_backing_test_wait_trunc_paused(100000)` |
| `test_x86_fork_lifecycle.c:1035` | 最后才 `sched_fork_test_x86_release_pause()` 放行 fork |
| `kernel/arch/x86_64/sched/fork.c:136-156` | 子进程侧暂停：`paused=true` 后**忙等** `while (jiffies - start_j < 500ULL)`，等 `released`；超时则 `timed_out=true` 并 `return -ETIMEDOUT`（`:155`） |
| `kernel/arch/x86_64/sched/fork.c:597` | 暂停钩子的调用点（`arch_fork_clone`）；返回非 0 即回滚 mm 并把 `-ETIMEDOUT` 交给 `fork()` |
| `user/x86_fork_probe/x86_fork_probe.c:308` | 探针 `wait_for_file(PATH_GO, 5000)`：**另一个 5 秒预算**，单位是墙钟毫秒，且从探针开始等待时起算 |
| `user/x86_fork_probe/x86_fork_probe.c:311` | 探针随后 `fork()`——这一刻子进程进入上面的 500 jiffies 忙等 |

于是这条用例里存在**两个互不同步的 5 秒窗口**：

- **协调者窗口** `[T_go, T_go+500]`：`T_go` 是写 GO 的时刻；
- **子进程窗口** `[T_pause, T_pause+500]`：`T_pause` 是探针真正 fork 完、子进程抵达暂停点的时刻，
  必然 `≥ T_go`，而且还要加上探针发现 GO 的调度延迟。

协调者必须在这两个窗口的**交集**里完成四步：观察 `paused` → 在第三个 CPU 拉起 trunc worker →
等 worker 抵达它的暂停点 → 放行 `release_pause()`。只要探针被调度延迟推后
（`T_pause` 明显晚于 `T_go`），交集就被压掉，子进程在自己的 500 jiffies 到点时
`released` 仍是 false → `-ETIMEDOUT`。

失败打印里的 `pp=0`（`parent_paused` 为 false）、`wdone=0` / `trc=-1`（worker 从未启动）、
`u_ok=0`（探针写回的 done 字节为失败）三项互相印证：**协调者在自己的窗口内根本没看到
`paused`**；子进程则确实抵达了暂停点并自己走到超时。

### 为什么 CI 更容易命中

1. **超卖**：CI runner 是 `ubuntu-24.04`（4 vCPU，`.github/workflows/ci.yml:68`），
   而内核自测步骤固定 `-smp 8`（`ci.yml:192`）——8 个 guest vCPU 线程跑在 4 个 host CPU 上。
   同一超卖结论在 [`2026-11-29-tty-short-read-systest-cow.md`](../../debug/2026-11-29-tty-short-read-systest-cow.md)
   里已有先例记录。
2. **忙等**：子进程的暂停循环是 `pause` 指令自旋（`fork.c:148-152`），**不 `schedule()`**，
   在整个 5 秒窗口里占死一个 vCPU；协调者的等待循环每轮是「10 万次自旋 + `schedule()`」，
   轮询粒度比子进程粗。
3. 协调者还要额外拉起第三个 CPU 上的 worker 线程，在超卖下这一步的墙钟代价最高。

### 复现

```bash
export PATH="$(echo "$PATH" | tr ':' '\n' | grep -v 'minimax/shims' | paste -sd:)"
cd /home/aagu/OS01
make -j24 PROFILE=x86_64-clang KERNEL_SELFTEST=1 KERNEL_SELFTEST_SMP=8 image >/dev/null 2>&1
for i in $(seq 1 20); do
  python3 qemutests/run_kernel_selftest.py --firmware build/x86_64-clang/firmware/OVMF.fd \
    --image build/x86_64-clang/image/selftest/disk.img --qemu qemu-system-x86_64 \
    --cpu 8 --memory 512M --timeout 75 --build-dir /home/aagu/OS01/build/x86_64-clang \
    --profile x86_64-clang 2>&1 | tail -3
done
```

本地 24 核机器、`-smp 8`、无额外负载：**20 轮 14 过 / 6 挂，6 挂全部是 `x86_fork_truncate`**，
失败轮 guest 日志即上面那段 `fork ret=-110`。对照基线（同一棵树、旧的带 shell 的
`config/inittab`）：10 轮 4 挂 = 2× `x86_fork_truncate` + 2× 串口提示符污染
（后者已由 `c9cff1e7` 修掉）。

### 仍未实施

1. **让两个预算对齐**（最小改动方向）：协调者的等待起点应与子进程的暂停起点绑定，而不是各自
   从「写 GO」和「抵达暂停点」分别起算；或者让子进程的暂停预算由协调者显式授予
   （协调者观察到 `paused` 后再放行一个「延长」信号），使两个窗口必然重叠。
2. **给子进程的忙等加让出**：`fork.c:148-152` 的自旋循环改为带 `schedule()` 的让出式等待，
   避免在超卖下占死一个 vCPU。
3. **把 `FORK_WAIT_TICKS` 与探针的 `wait_for_file(..., 5000)` 统一成同一个时钟源**（现在一个是
   jiffies、一个是墙钟毫秒），并留出足够的裕量覆盖 CI 超卖下的调度延迟。
4. 上述任一方向都需**先写出 RED 证据**（在 CI 同等超卖条件下稳定复现），再改代码；本轮没有
   动任何内核代码。

---

## 二、`systest` / `exec_replace` 挂死

### 症状

CI job `x86_64 checks` 的 `make OS01_SYSTEST=1 test-syscall` 步骤整个套件挂死：

```
2026-12-04T09:33:35.5277396Z FAIL: systest did not complete
2026-12-04T09:33:35.5779123Z ##[error]Process completed with exit code 2.
```

（run [`47306181143`](https://github.com/aagu/OS01/actions/runs/47306181143)，job `144949683640`。）

guest 串口在挂死前的最后输出（本地复现逐字相同）：

```
--- exec replace ---
[TEST] BEGIN exec_replace
fork: pid=2 returned 50
[PASS] exec_replace_held_fd (old maps FD tail matches pre-exec snapshot)
[PASS] exec_replace_identity (PID/BirthId preserved and Name=spin)
[PASS] exec_replace_maps (fresh maps has 0x44000000 only)
<此后 120 秒零输出>
```

即：挂在 `exec_replace` 的 **vm-edit 阶段**，此前的三段握手（失败 exec 的 ENOENT / ENOEXEC /
E2BIG、exec 替换、PID/BirthId/maps 核对）都已通过。

### 用例结构

`user/systest/test_proc.c:test_exec_replace`（`:1601` 起）用两条继承 pipe 协调父子：

- `p2c`（父 → 子）与 `c2p`（子 → 父），子进程最终 `exec("/bin/spin", …, "--exec-replace", rfd, wfd)`
  （`user/systest/test_proc.c:1693-1696`）。
- vm-edit 阶段的顺序（`test_proc.c:1803` 起）：
  1. 父 `er_send_byte(p2c[1], 'E')`，子 `spin_wait_byte(rfd, 'E')` 收到后回 `'S'`；
  2. 父 `er_wait_byte(c2p[0], &ch)` 等 `'S'`（`:1804`）；
  3. **父读 `/proc/<pid>/maps`**：`er_read_all_eagain(maps_path, edit_maps, …)`（`:1811`）；
  4. 父发 `'Q'`，子停止编辑并回 4 字节计数（`:1814`、`:1820`）。
- 子进程收到 `'S'` 后进入 `mmap`/`munmap` 死循环（`user/spin.c:73-97`，地址 `0x45000000`），
  最多跑 5 秒（`spin.c:75` 的 `deadline`），期间每轮做一次 `poll(rfd, 1, 0)` 看有没有 `'Q'`。

### 挂死点：父进程的 maps 读取 × 子进程的 mmap/munmap 并发

用一次**诊断插桩构建**（仅改用户态：`er_wait_byte` / `spin_wait_byte` 在 poll 前打印、
并把 fd 置 `O_NONBLOCK`；插桩已回滚）把挂死点精确定位：

```
[diag] er_wait_byte fd=8 enter poll          ← 父：等 'S'
[diag] spin_wait_byte rfd=6 poll=1 revents=0x1 ← 子：收到 'E'
[diag] spin_wait_byte rfd=6 read=…            ← 子读到 'E'
[diag] er_wait_byte fd=8 poll=1 revents=0x1   ← 父：poll 返回就绪
[diag] er_wait_byte fd=8 read=…               ← 父读到 'S'（握手完成）
<日志到此为止>
```

即：**`'E'/'S'` 握手是通的**，父进程拿到 `'S'` 之后进入第 3 步——读 `/proc/<pid>/maps`——
就再无输出。诊断构建 4 轮里 2 轮命中 `exec_replace` 挂死，签名与未插桩构建完全一致。

从用例自身的预算可以排除「用户态重试耗尽」这一解释：

- 父进程的 `er_read_all_eagain`（`test_proc.c:1518`）重试上限是 2000 次 × 1 ms ≈ **2 秒**；
- 子进程的编辑循环上限是 **5 秒**（`spin.c:75`）；
- 因此即便父进程一直拿到 `EAGAIN`，它也会在 2 秒后放弃并报
  `FAIL("exec_replace", "vm-edit count read failed")`。**观察到的是无限挂死，不是超时失败**，
  所以阻塞点必然在内核里 `read()` 的内部，而不是用户态的重试循环。

### 机制推断：`mm->lock` 的关中断自旋 vs. OS01 `spin_lock` 不关抢占

x86_64 的 procfs maps 读取路径：

- `kernel/fs/procfs.c:301` `procfs_generate_maps()` → `task_mm_get_by_pid()` 取 mm 引用 →
  `gen_maps_mm()`；
- `kernel/fs/procfs.c:123` `gen_maps_mm()` 用 **`spin_lock_irqsave(&mm->lock)`** 取锁——
  **关中断**地自旋——并**持有整段 VMA 遍历**（`:123` 取锁，`:297` 才放锁，遍历中还在 `:262`
  调 `vfs_resolve_path` 解析文件路径）；
- 同一文件 `:124` 有一道「编辑中返回 `-EAGAIN`」的退让闸门，但
  **`mm->maps_edit_active` 只在 aarch64 上被置位**
  （`kernel/arch/aarch64/memory/user_vm.c:185`、`:212`；x86_64 侧全树无写入点）。
  **x86_64 上这道闸门不存在**，读者只能硬取 `mm->lock`。

而子进程那一侧：

- `kernel/arch/x86_64/memory/mmap.c` 的 mmap/munmap 路径用 `spin_lock(&mm->lock)`
  （`:359`、`:420`、`:740`、`:848`、`:905` 等）包住整段 VMA 编辑与页表操作；
- `kernel/include/arch/x86_64/spinlock.h` 的 `spin_lock()` 是**裸自旋**，
  **不关抢占**（与 Linux 语义不同：Linux 的 `spin_lock()` 隐含关抢占）。

于是形成这样一条可致死的链条：

1. 子进程在 `mmap`/`munmap` 循环里持有 `mm->lock`；
2. 父进程在同一时刻进入 `gen_maps_mm()`，`spin_lock_irqsave` **关中断**后自旋等这把锁；
3. 父进程关着中断自旋 → 调度器无法抢占它 → **持锁的子进程再也拿不到 CPU**（单核 guest
   上是必然，多核上只要子进程与自旋的父进程同核即成立）；
4. 子进程永远不释放 `mm->lock`，父进程永远等不到 → 硬死锁，双方都不可推进。

`exec_replace` 的两个子进程/父进程角色恰好构成这个并发：父进程要读 `/proc/<child>/maps`，
而子进程正在连续 `mmap`/`munmap` 自己的地址空间。子进程的编辑循环越紧，
父进程的读落在持锁窗口内的概率越高——这解释了为什么它在 1 CPU 上也能稳定复现（约 1/4 轮）。

### 已排除的其它解释

| 假设 | 排除依据 |
|---|---|
| poll 超时不生效（`poll` 侧挂死） | 诊断插桩显示父进程的 `poll` 正常返回就绪并读到 `'S'`；且同一次运行里前若干轮握手（`'B'`/`'O'`/`'g'`/`'R'`）全部正常返回 |
| pipe 写阻塞 | `kernel/fs/file.c:1045` `pipe_write_internal()` 只在**缓冲满**时阻塞，缓冲空时直接入环；本例每次只写 1 字节 |
| pipe 读阻塞在无超时 `read()` | `pipe_read_flags()`（`file.c:653`）在管道为空且有写端时确实无超时阻塞，但诊断插桩显示父进程**读到了 `'S'`**（读成功），阻塞发生在其后的 procfs 读，不是 pipe 读 |
| TLB shootdown 跨 CPU 死锁 | x86_64 的 `flush_tlb()` 是 `arch_flush_tlb_all()` = **本地 CR3 重载**（`kernel/include/arch/mmu.h:31`），不发 IPI、不等 ACK |
| `vfs_resolve_path()` 阻塞 | `kernel/fs/vfs.c:2320` 的实现只是沿 `node->parent` 链拼路径，无锁、无 I/O |
| `maps_edit_active` 闸门生效 | 该字段只在 aarch64 置位；x86_64 全树无写入点 |
| poll 超时注册表被破坏 | `poll_table_init()`（`kernel/fs/poll.c:39`）只复位 `nent/triggered/error`，**不碰** `pt->tmo` 节点；注册表结构未被本次路径破坏 |

### 复现

```bash
export PATH="$(echo "$PATH" | tr ':' '\n' | grep -v 'minimax/shims' | paste -sd:)"
cd /home/aagu/OS01
make -j24 PROFILE=x86_64-clang OS01_SYSTEST=1 image >/dev/null 2>&1
SRC=build/x86_64-clang/image/systest/disk.img
for i in $(seq 1 12); do
  cp --reflink=auto --sparse=always -- "$SRC" build/x86_64-clang/image/systest/loop.img
  DISK_IMG=build/x86_64-clang/image/systest/loop.img \
  OVMF_FIRMWARE=build/x86_64-clang/firmware/OVMF.fd \
  OS01_BUILD_DIR=/home/aagu/OS01/build/x86_64-clang OS01_PROFILE=x86_64-clang \
  QEMU_SMP=1 SYSTEST_TIMEOUT=120 python3 qemutests/run_test.py systest >/dev/null 2>&1
  L=$(ls -1dt build/x86_64-clang/logs/tests/systest/*/ | head -1)
  grep -h '^--- ' "$L/stdout.log" | tail -1
done
```

本地 **1 CPU**、12 轮：**9 过 / 3 挂，3 挂全部是 `exec_replace`**，失败轮 guest 日志停在
`[PASS] exec_replace_maps` 之后（与 CI 签名同构）。原始树（`h11_signal_e2e` 修复之前）
1 CPU 10 轮：9 过 / 1 挂（同样挂 `exec replace`）——**说明该挂死与本轮改动无关，是既有问题**。

### 仍未实施

1. **确证机制**（下一步）：在 `gen_maps_mm()` 取锁处加一次内核侧插桩（进入/退出一行
   `serial_printk`，并打印 `mm->lock` 的持有者），复现一次即可证明父进程确实卡在
   `spin_lock_irqsave(&mm->lock)` 上。插桩必须写在 `OS01_SELFTEST` 之下并随本次诊断回滚。
2. **候选修复方向**（择一，均需先补 RED 证据）：
   - **补齐 x86_64 的退让闸门**：在 x86_64 的 VMA 编辑路径上置 `mm->maps_edit_active`，
     读者遇 `-EAGAIN` 直接退出——与 aarch64 现有语义对齐，改动面最小；
   - **读者改用 `spin_trylock`**：抢不到锁就返回 `-EAGAIN`，由用户态已有的有界重试消化；
   - **修正 `spin_lock` 的抢占语义**：按 Linux 语义让 `spin_lock()` 隐含关抢占，
     保证持锁者一定能跑完 —— 影响面最大，但能根除「持锁者被抢占 + 读者关中断自旋」这一类死锁；
   - **缩短持锁区间**：把 `gen_maps_mm()` 的 VMA 遍历（含 `vfs_resolve_path`）移出
     `mm->lock` 临界区，或改用可重入的快照。
3. **用例侧兜底**（不能替代内核修复）：`er_read_all_eagain` 的 `read()` 目前没有超时，
   一旦内核侧卡死，用例只能被宿主超时杀掉；可在用例里给读加界（如先 `poll` 再带
   `O_NONBLOCK` 读），让挂死退化成可诊断的 FAIL——本轮诊断插桩用的正是这一手法。

---

## 三、影响面与登记

- 两个用例都是 `required=1`：失败即致命（systest 见 `user/systest/systest.c:490`；
  kernel-selftest 见 `qemutests/check_kernel_selftest.py` 的用例门禁）。
- `kernel-selftest` 与 `systest` 都在 `config/test-ci-schedule.json` 的 push 门禁内
  （suite 名分别为 `kernel-selftest` 与 `systest`，`:164` 与对应条目），因此这两条 flake
  会直接打红 push CI。
- 已在 `config/flake-ledger.json` 的 `decisions` 段登记两条 `open`
  （`kernel-selftest` / `systest`），等待裁决：修、降级或豁免。
- **顺带排除的一个假阳性**：CI 日志里反复出现的
  `ERROR: kernel selftest: case mutex_basic FAIL: assertion_failure` 与
  `duplicate SELECT id='mutex_basic'` **不是真实内核失败**，而是 host 侧单测
  `qemutests/test_kernel_selftest_result.py:151-171` 的合成 fixture 输出；仓库树与 git 历史中
  都不存在 `mutex_basic` 真实用例（真实用例 id 是 `kernel_mutex`，
  `kernel/selftest/selftest.c:337`、`kernel/selftest/test_mutex.c:30`）。排查本问题时不要被它带偏。

## 四、验证与限制

### 本轮已完成

- 静态定位：两个用例的完整源码路径与全部引用行号（对当前 master `84f4ac93` 核对过）。
- CI 证据取回：run `47309287018` attempt 1（job `144960199620`）的 `x86_fork_truncate` 失败行、
  run `47306181143`（job `144949683640`）的 `systest did not complete` 失败行。
- guest 侧证据：本地复现得到的 `[selftest] x86_fork_truncate: fork ret=-110 …` 与
  `pp=0/wdone=0/trc=-1/u_ok=0` 失败打印。
- 判别性实验（用户态插桩，已回滚）：把 `exec_replace` 的挂死点从「整个套件挂死」收窄到
  「父进程读 `/proc/<pid>/maps`」这一步，并排除 poll 超时、pipe 读写、TLB shootdown、
  `vfs_resolve_path` 等候选。
- 复现率：kernel-selftest `-smp 8` 20 轮 6 挂（30%）；systest 1 CPU 12 轮 3 挂（25%）。

### 限制

- `exec_replace` 的机制目前是**推断**：证据只到「父进程卡在 maps 读」这一步，
  「卡在 `spin_lock_irqsave(&mm->lock)`」需要一次内核侧插桩才能确证。报告不把它写成已证事实。
- `x86_fork_truncate` 的机制链条完整，但「协调者为什么在 500 jiffies 内看不到 `paused`」
  还有两种未区分的子情形：(a) 协调者被超卖饿死（轮询粒度太粗），
  (b) 协调者的 `schedule()` 未被唤醒而卡住。两者都能被同一次插桩区分。
- 复现率数字对应本机条件（24 核 host、1 CPU / `-smp 8` guest、无额外负载），
  不等于 CI 上的实际命中率；CI 是 4 vCPU host 跑 `-smp 8` guest，超卖更严重。
- 诊断构建里出现过一次**挂在另一个用例**（`mmap_exec_protection`）的轮次；该轮次带插桩
  （非阻塞读标志位残留在共享 fd 上 + 后续用例多出串口打印），在**未插桩**的 12 轮里
  从未出现，因此**不作为第三条 flake** 记录。
- 本轮未改任何生产代码；诊断插桩（`user/systest/test_proc.c`、`user/spin.c`）已 `git checkout`
  回滚，提交后工作树干净（抓取 CI 日志用的临时目录已删除；本文件的证据以 run / job 编号
  为准，可从 GitHub 重新取回）。
