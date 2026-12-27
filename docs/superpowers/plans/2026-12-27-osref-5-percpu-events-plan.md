# OSREF-5 ① Per-CPU 固定大小无锁二进制事件 Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 在双架构内核记录五类活动，通过 /proc/trace 取得可导入 Perfetto 的完整快照。

**Architecture:** 每核单写者在本地 IRQ 屏蔽下提交固定槽，读者用两次序号检查排除覆盖。procfs 按 open 固化每核 JSON 块。testd 驱动真实工作负载并分段传输一次采集的文件。

**Tech Stack:** OS01 C、Clang、Make、pthread 宿主测试、Python 3、QEMU、Perfetto Trace Processor。

**Spec:** [2026-12-27-osref-5-percpu-events-design.md](../specs/2026-12-27-osref-5-percpu-events-design.md)

## Global Constraints

- x86_64-clang 和 aarch64-clang。KERNEL_EVENT_TRACE 默认 0，开启值 1，兼容 KERNEL_LOCKDEP=1。仅追踪与 OS01_TESTD 同开时编译启动探针。
- 每核 256 槽，32 字节事件，40 字节共享槽。所有共享字用 64 位 seq_cst 原子。head 达 UINT64_MAX 时停止追加。
- 写入路径禁止分配、加锁、等待、重试、日志、格式化、用户访问及跨核写入。无 NMI、FIQ、异常和 panic 埋点。
- 每核文本块至多 128 KiB，事件至多 384 字节，元数据至多 512 字节。testd 回传每段至多 8192 字节。
- 保留原始整数、逐核序号、overwritten 和 missed。禁止输出地址、指针、像素、寄存器和 futex 值。OSREF-5 ② 独立实施。
- 从仓库根目录执行。fresh worktree 先运行 make lib。源码构建显式传 PACKAGES_DIR=/home/aagu/os01-packages。所有新增宿主用例登记场景并运行 make regen-test-catalog。每个任务提交前只暂存该任务文件，核对 git diff --cached --check。

## Review Focus

- 任务 1 验证写者停在 stamp=0 时读者仍能返回，旧记录计入 missed。
- 任务 2 验证 IRQ 入口在 GS/TPIDR 未就绪时不会读取本核状态。
- 任务 3 验证部分分配成功后失败时没有泄漏或半份 JSON。
- 任务 4 验证共享文件偏移在溢出定位后保持原值，其他文件系统的同值 fs_data 不受影响。
- 任务 5 验证异步启动和 testd 分段传输缺失、截断或错代时判失败。

## 文件与依赖

- 任务 1 新建 kernel/include/trace/event.h、kernel/trace/event.c，定义事件和环。新增 hosttests/cases/test_event_trace.c，修改 hosttests/mk/fs.mk、config/test-scenarios.json 和目录生成物。后续任务扩展同一宿主用例。
- 任务 2 修改 mk/project.mk、mk/profiles/{x86_64,aarch64}-clang.mk、mk/components/{kernel,image,test-qemu,test-aarch64}.mk、kernel/Makefile、kernel/core/main.c 和事件源文件，负责构建隔离、初始化和埋点。
- 任务 3 新建 kernel/include/trace/export.h、kernel/trace/export.c、scripts/trace_to_perfetto.py、qemutests/test_event_trace.py，修改 mk/components/test-host.mk、kernel/Makefile 、config/test-scenarios.json、目录生成物和宿主链接。负责快照、校验和转换。
- 任务 4 修改 kernel/include/fs/procfs.h、kernel/fs/{procfs,procfs_snap}.c、kernel/syscall/sys_fs.c 和宿主测试。负责文件访问契约。
- 任务 5 新建 user/test_event_trace.c、qemutests/event_trace.py，修改 user/apps.mk、kernel/core/main.c、qemutests/{wm_e2e_test,test_event_trace}.py 和 mk/components/test-qemu.mk。复用 WM 的 MachineSession、testd 和归档。任务 6 执行验收，记录结果。

## 任务 1　环布局与并发协议

**接口**　event.h 定义 struct event_record、struct event_ring、枚举 EVENT_SCHED_SWITCH=1、EVENT_IRQ=2、EVENT_TLB_IPI=3、EVENT_FUTEX_WAIT=4、EVENT_FUTEX_WAKE=5、EVENT_WM_FRAME=6。单写者调用 bool event_ring_push(struct event_ring *ring, const struct event_record *record)。读者调用 uint64_t event_ring_head(const struct event_ring *ring) 和 bool event_ring_read(const struct event_ring *ring, uint64_t seq, struct event_record *out)。

- [ ] 新建 test_event_trace.c，参照 test_klog_ring.c 设置 @os01-test，id=test_event_trace、layer=host、subsystem=fs、timing=strict、tier=pr、link=event-trace、framework=none、scenarios=[trace.percpu.host]。按现有 schema 登记场景，primary.selector=test_event_trace，subcase=test_wrap，覆盖并发、生命周期和格式。fs.mk 定义 LINK_GROUP_event-trace，编译真实 event.c，单独设置 LINK_CFLAGS_event-trace 和 LINK_LDFLAGS_event-trace，启用 OS01_HOST_TEST、CONFIG_KERNEL_EVENT_TRACE=1、-pthread。用 HOST_CASE(event_trace, test_wrap, NULL, test_wrap, NULL) 等注册各用例，末尾 HOST_CASE_MAIN(HOSTTEST_SUITE_ID)。运行 make regen-test-catalog。
- [ ] 添加测试，使用独立清零环和确定性暂停点，禁止靠 sleep 猜交错。

```c
assert(sizeof(struct event_record) == 32);
assert(sizeof(struct event_slot) == 40);
// test_wrap，依次写入 1..769，字段取自序号
assert(event_ring_head(ring) == 769);
assert(!event_ring_read(ring, 513, &out));
assert(event_ring_read(ring, 514, &out));
assert(out.timestamp == 514 && out.arg1 == ~UINT64_C(514));
// test_saturation，预置 head=UINT64_MAX-1
assert(event_ring_push(ring, &record));
assert(!event_ring_push(ring, &record));
assert(event_ring_head(ring) == UINT64_MAX);
```

- [ ] test_empty_and_full 检查 0、1、256、257 条和 seq=0。test_overwrite_interleaving 在写第 257 条、stamp 清零后暂停，读 seq=1 返回 false，head 仍为 256。另一次在读者复制首字后暂停，写者完成覆盖，读者返回 false，out 保持原值。test_parallel 用四个独立核各写 10000 条，两个并发读者验证每个接受的 timestamp=seq、cpu=核号、event_id=2、arg0=seq、arg1=~seq。join 后逐核核对最后 256 条。
- [ ] 运行 make test-host-case HOST_TEST_BINARIES=test_event_trace，预期缺少 event.h 或 event.c。
- [ ] 实现布局和静态断言。record 偏移 0/8/12/16/24，共享槽 stamp 和 words[4]，第二字为 ((uint64_t)event_id << 32) | cpu。head 与槽分开对齐。写者按 stamp=0、四字、stamp=n、head=n 顺序发布。读者只在两次 stamp 等于非零 seq 后赋值 out。暂停点仅在宿主测试编译，原子无锁用 __atomic_always_lock_free(8,0) 断言。
- [ ] 复跑上述宿主命令和 make check-test-catalog check-scenarios，预期全部通过。提交 `trace: add per-CPU event ring and overwrite tests`，包含生成物。

## 任务 2　启用、生命周期和六个事件 ID

**接口**　沿用任务 1。新增 int event_trace_init(void)、void event_trace_emit(uint32_t id, uint64_t arg0, uint64_t arg1)、int event_trace_table(const struct event_ring **rings, uint32_t *count)。最后一个接口返回只读常驻表及核数，未初始化 -EAGAIN，启动分配失败 -ENOMEM。关闭时 emit 为无操作宏。

- [ ] 先写 test_emit_context 和 test_init_failure。只对 event.c 的宿主对象定义 OS01_CONC_TEST，提供 det_sched_irq_save/restore 和其余 det_sched_irq_* 声明对应的测试替身。用宿主专用 include 路径覆盖 arch/percpu.h 的 arch_this_cpu_ptr()，以线程局部指针模拟当前 CPU。替身记录 IRQ 保存恢复、this_cpu 和时钟访问次数。未发布时断言 this_cpu 调用为 0。无效 ID、空指针、离线、越界均不写。模拟保存 IRQ 时迁移到 CPU 1，断言只写 CPU 1。分别以 IRQ 开、关进入，检查退出状态。注入分配失败和乘法上界，断言无部分发布。运行任务 1 宿主命令，预期缺少新接口。 仅在 OS01_HOST_TEST 提供 void event_trace_reset_for_test(void)，每次用例结束且并发线程 join 后清空表和状态并释放分配，下一例重新初始化。
- [ ] 在 mk/project.mk 设置默认值、_require_bool_var、OS01_SUBMAKE_ALLOWED 和 IMAGE_VARIANT 尾项，沿用当前连字符拼接。两个 profile 在 lockdep 后、KERNEL_BUILD_DIR 前追加 event-trace，组合 testd 再追加 testd。kernel/Makefile 条件编译 trace/event.c，添加 CONFIG_KERNEL_EVENT_TRACE=1 和组合条件下的 CONFIG_EVENT_TRACE_TESTD=1。aarch64 的 kernel.mk、image.mk 均按 lockdep 或追踪启用选择变体 ELF。WM 与 terminal-wm 的测试镜像路径按 testd、lockdep、event-trace 顺序拼接。
- [ ] 在 kernel/core/main.c 的 arch_boot_runtime() 返回后初始化，失败仅 log_warn 一次。event.c 按 num_cpus 分配零表，检查 SIZE_MAX 和 kmalloc 的 1048576 字节上限，失败完整回滚。表通过 release/acquire 发布。写路径先检查状态和 ID，再 arch_local_irq_save、this_cpu、核号及 online、clocksource_read_ns、push、arch_local_irq_restore。早期可达函数无栈保护依赖。检查表分配失败与未就绪可区分。
- [ ] 按 spec 字典接入下表。保留原有锁、EOI、ACK 和返回顺序。关闭路径无参数求值。检查各原有宿主测试在关闭配置下可独立链接。

| 文件 | 插入点 | 调用参数 |
|---|---|---|
| kernel/sched/core.c | 实际 switch_to 前 | EVENT_SCHED_SWITCH, current->pid, next->pid |
| kernel/arch/x86_64/intr/dispatch.c | 合法设备分支和 timer/TLB/resched 分支入口 | EVENT_IRQ, vector, 1 |
| kernel/arch/aarch64/intr/gic_driver.c | gic_dev_dispatch 排除 1020–1023 后 | EVENT_IRQ, intid, 2 |
| kernel/arch/x86_64/intr/apic/ipi.c、kernel/arch/aarch64/intr/trap.c | 原 release fetch_add 后 | EVENT_TLB_IPI, (uint32_t)(old+1u), 0 |
| kernel/sync/futex.c | 入队后、有效 wake 扫描结束解锁前 | EVENT_FUTEX_WAIT, self->pid, has_timeout 和 EVENT_FUTEX_WAKE, self->pid, woken |
| kernel/driver/gfx.c | gfx_ioctl_present_rects 成功尾部 | EVENT_WM_FRAME, current->pid, kreq.count |

- [ ] WM 在 fb_gfx_writer_begin 成功后保存 lease.snapshot.state.compositor_active，只有真值且成功返回才记录。确认 pageflip 合并不改变原请求数。TLB 只取本次原子操作的旧值，禁止二次读取推算代号。
- [ ] 运行任务 1 宿主命令。对两个 PROFILE 分别执行 make PROFILE=<profile> KERNEL_EVENT_TRACE=1 KERNEL_LOCKDEP=1 image 和 make PROFILE=<profile> image，源码包构建附加 PACKAGES_DIR。用 llvm-nm 和 llvm-objdump 检查 kernel/lockdep-event-trace/kernel.elf 中 emit 与 push 的调用链，确认无 __atomic 外部辅助、锁、日志、分配和调度。关闭内核无事件符号。提交 `trace: enable per-CPU recording and instrument kernel events`。

## 任务 3　快照与无损 JSON

**接口**　使用任务 1 的 read/head 和任务 2 的 table。export.h 声明不透明 struct event_snapshot，int event_snapshot_create(struct event_snapshot **out)、int64_t event_snapshot_read(const struct event_snapshot *snap, uint64_t offset, uint64_t size, void *buf)、void event_snapshot_destroy(struct event_snapshot *snap)。scripts/trace_to_perfetto.py 提供 validate(raw: bytes) -> dict 和 CLI 输入、输出两个路径，非法输入返回非零。

- [ ] test_snapshot_boundaries 生成空核、满核、双核跨块输出，断言单字节、8192 字节以及任意 offset 读结果与整读相同，越界和零长返回 0。test_snapshot_failures 逐次注入分配失败和格式化超限，断言 -ENOMEM 或 -EOVERFLOW、out==NULL、释放计数等于成功分配数。test_snapshot_race 在 head 读取后覆盖窗口，核对 overwritten、missed、seq 空洞和接受数量。test_snapshot_max 以 UINT64_MAX 作为 head、timestamp 和 arg，检查迭代终止及 saturated=true。
- [ ] qemutests/test_event_trace.py 声明 TEST_MANIFEST，id=qemutests.test_event_trace、layer=harness、subsystem=test-framework、tier=pr、scenarios=[trace.percpu.harness]。在 config/test-scenarios.json 登记独立场景，primary.layer=harness、source=qemutests/test_event_trace.py、selector=test_event_trace。运行 make regen-test-catalog。加入 unittest，用 spec 样例和最大整数测试 CLI 输出与输入逐字节相同。分别篡改重复键、非 UTF-8、未知 ID、布尔冒充数字、丢失计数、窗口、排序、时间与原值、截断末尾。每个变体应抛 ValueError，CLI 不留下半份输出。
- [ ] 运行任务 1 宿主命令及 python3 -m unittest qemutests.test_event_trace，预期缺 export 接口和转换模块。
- [ ] 在 trace/export.c 实现按 CPU 顺序生成 128 KiB 链表块。每核先取固定 h，按计数遍历 min(h,256) 个序号。预留元数据空间，先复制并格式化成功记录，汇总 missed 后填入元数据。用块内有效区间跳过预留空隙，首尾和逗号连续输出。核对每次 snprintf、容量及累计 INT64_MAX。仅完成后发布 out，失败统一销毁。内核 Makefile 和宿主链接加入 export.c。
- [ ] 按 spec 的 M 与 i 事件格式编码。ts 使用 ns/1000 与 ns%1000 的三位小数，timestamp、seq、arg0、arg1、head、overwritten、missed 为十进制字符串。脚本以 object_pairs_hook 拒绝重复键，parse_float=Decimal，拒绝 NaN/Infinity。校验严格字段、类型、CPU/tid、版本、ID/name、范围、窗口及损失等式。通过后复制原始字节。
- [ ] 宿主用例增加 test_snapshot_fixture，设置环境变量 OS01_TRACE_FIXTURE 时向其指定文件输出真实 C 快照。在 mk/components/test-host.mk 新增 test-event-trace-export 目标，先递归调用 make test-host-case HOST_TEST_BINARIES=test_event_trace。用临时目录和退出清理，设置 OS01_TRACE_FIXTURE 并执行 $(HOST_TEST_BUILD_DIR)/test_event_trace.elf --case=test_snapshot_fixture，调用 scripts/trace_to_perfetto.py 转换并 cmp。用 Python 检查输出的最大值、同时间戳、多核及缺口。harness 单测只用自建样本，干净工作区独立运行。运行 make test-event-trace-export、 make test-harness HARNESS_MODULE=qemutests.test_event_trace 和 make check-test-catalog check-scenarios，预期全部通过。包含新场景和生成物提交 `trace: export validated Chrome Trace snapshots`。

## 任务 4　procfs 与 syscall

**接口**　沿用任务 3。新增 bool procfs_is_trace_node(const struct vfs_node *node)，仅匹配 procfs_fops 与 PROCFS_TYPE_TRACE。继续使用 procfs_open_file、procfs_read_file、procfs_release_file 和现有 VFS 偏移锁。 在 procfs.h 前置声明 struct vfs_node; 并引入 stdbool.h。声明 int procfs_trace_open_check(const struct vfs_node *node, int flags) 和 int procfs_trace_seek(const struct vfs_node *node, uint64_t old_offset, int64_t delta, int whence, int64_t *result)。前者仅拒绝 trace 的无效标志，其他节点返回 0。后者只对已识别的 trace 节点调用，失败保持 result 原值。

- [ ] 宿主用例增加 test_trace_node、test_trace_handles、test_trace_seek。用真实 procfs.c、procfs_snap.c，参考 hosttests/mk/monitor.mk 的 PROCFS_HOST_CFLAGS 和 hosttests/mock/procfs_test_runtime.h，独立测试对象启用追踪，使用 -ffunction-sections -fdata-sections 和 -Wl,--gc-sections。缺失依赖以测试替身提供，真实目录、快照及访问检查保留。通过 procfs_register_fs() 捕获注册的 fs_type，用其 mount 回调挂接测试根节点，再走根节点 i_ops->lookup 获取真实 f_ops。测试直接调用 procfs_trace_open_check 和 procfs_trace_seek，另用非 procfs 节点模拟同值 fs_data。验证 12 为 trace，13 开始列 PID。两个 open 之间追加记录，旧文件回读不变，新文件能见新记录。验证失败回滚、重复 release、直接节点非零读取返回 -EOPNOTSUPP。运行任务 1 命令，预期缺节点与接口。
- [ ] 在 procfs.h 增加类型 21。procfs.c 仅启用时加 lookup、readdir、直接 read 分支和 procfs_is_trace_node，动态 PID 起点与目录一致。在 procfs.c 实现两个检查函数，使用 __builtin_add_overflow 处理 SEEK_CUR，拒绝超出 INT64_MAX 的原偏移、负结果和 SEEK_END。procfs_snap.c 对 trace 独立调用 create/read/destroy，绝不落入普通快照或 dmesg 处理。检查 O_RDONLY 且无 O_TRUNC。关闭构建保持原有 12 起点和 -ENOENT。
- [ ] sys_fs.c 的 sys_open_at 在 vfs_truncate 前调用 procfs_trace_open_check。SYS_lseek 持有原有 pos_lock 时对 trace 调用 procfs_trace_seek，出错走原有锁释放路径，保持旧偏移。客体在任务 5 通过真实 syscall 验证锁释放及偏移。宿主检查 O_WRONLY、O_RDWR、O_RDONLY|O_TRUNC、O_WRONLY|O_TRUNC 均为 -EACCES，SEEK_CUR 在 INT64_MAX+1 和 0-1 均为 -EINVAL。其他文件系统同值 fs_data 保持原行为。
- [ ] 运行 make test-host-case HOST_TEST_BINARIES="test_event_trace test_procfs_suite" 和 make test-static。两个 profile 编译开关两态。预期旧用例通过且无新审计失败。提交 `procfs: expose immutable per-open event trace files`。

## 任务 5　双架构实采

**接口**　任务 2 的 CONFIG_EVENT_TRACE_TESTD、任务 3 的 validate、任务 4 的 /proc/trace。客体 /bin/test_event_trace 提供 capture PATH、chunk PATH OFFSET LENGTH、futex、access、absent 五个子命令。宿主 qemutests/event_trace.py 提供 capture(session, run_dir, label) -> dict、check_tlb(trace, events)、check_futex(trace, wait_tid, wake_tid)、check_wm(trace, pid)。

- [ ] 在 qemutests/test_event_trace.py 添加模拟 MachineSession 测试，验证长度 8193 分两段，偏移 0 和 8192。非零退出、truncated、短段、错代号、目标核缺失、交换等待与唤醒 TID、错误 PID 和未命中 ID 均失败。同组不同 TID 的正例必须通过。运行 python3 -m unittest qemutests.test_event_trace，预期缺模块。
- [ ] 仅在 CONFIG_EVENT_TRACE_TESTD 编译 event_trace_testd_probe(void)，在 kernel/core/main.c 初始化成功后、arch_post_smp_selftest 前调用。单核跳过。双核以 arch_cycle_counter、arch_cycle_freq 有界等待 CPU 1 online 和 ipi_ready，频率为零或 1 秒超时发失败事件。执行 tlb_shootdown()，验证 CPU 1 的 tlb_ack_gen 按 u32 增一。用 testchan_emit_event 发 event_trace_tlb，字段 cpu=1、gen=新值、ok=true。失败置 ok=false。禁止注入合成环事件。
- [ ] user/apps.mk 仅在 OS01_TESTD=1 时加入 user/test_event_trace.c。capture 只打开一次 trace，循环读到 EOF，处理短写，完整关闭后输出字节数。chunk 验证范围，定位后原样写 stdout。access 验证只读、拒绝截断、dup 共享偏移、分段读、SEEK_SET 回读、SEEK_END 和溢出错误。futex 使用同一进程两线程，等待者调用 futex_wait_timeout，唤醒者有界重试 FUTEX_WAKE 直到返回 1，两线程各自用 sys/thread.h 的 gettid() 取任务 ID，join 后输出 wait_tid 与 wake_tid。另加 absent 子命令验证关闭时 lookup 为 ENOENT 且目录无 trace。
- [ ] qemutests/event_trace.py 通过 session.exec_cmd 调用工具，每次用独立 step_id，检查 rc 和 session.reader.result.output_truncated。按 8192 字节回传，严格检查每段长度，保存原始文件与失败片段。验证后写 Perfetto 文件并比较字节。拒绝缺失、重复或失败的 event_trace_tlb 消息。检查 CPU 1 上 ID 3 和 gen，ID 2 及架构标识，用 wait_tid 匹配 ID 4、wake_tid 匹配 ID 5、超时标志和唤醒数，以及 WM 提交者 PID 与矩形数。
- [ ] qemutests/wm_e2e_test.py 增加 --event-trace，沿 main、run_matrix、WmCaseRunner 传递，默认 false。另加互斥选项 --trace-smoke=disabled 或 --trace-smoke=single，沿相同调用链传递。两种 smoke 均在 wait_ready 后执行并退出，disabled 调用 absent，single 调用 access 和 capture 并断言仅 CPU 0 且无 event_trace_tlb。开启时使用 --cpus 2，wait_ready 后、wm_control_lifecycle 前立即采 TLB，随后执行 access 与 futex 并采集。复用现有 wm --probe 和真实客户端启动，wm_three_clients_overlap 确认画面更新后读取 /tmp/wm.pid 并采 WM。逐架构合计检查 ID 1–6 和两个 CPU。失败通过 _fail 返回并保留归档。TLB 缺失须重新启动独立 VM，其他缺失须重新触发对应工作负载。
- [ ] 仅在 mk/components/test-qemu.mk 定义 test-event-trace，参照 test-curl-dns 按 profile 选择 QEMU_BIN/OVMF_FIRMWARE 或 AARCH64_QEMU/AARCH64_UEFI_FIRMWARE，挂对应固件依赖，校验能力并拒绝非 qemu-virt 的 AArch64 平台。先构建 OS01_TESTD=1 KERNEL_EVENT_TRACE=1 KERNEL_LOCKDEP=1 的 image 和 wm-viewer-headless，再用正确的 testd-lockdep-event-trace/disk.img 调用 wm_e2e_test.py --event-trace --cpus 2。保持默认 WM 路径。增加 TRACE_CASE=disabled 或 single 分支，均构建 OS01_TESTD=1、KERNEL_LOCKDEP=1、--cpus 1，分别设置 KERNEL_EVENT_TRACE=0 或 1，选取 testd-lockdep 或 testd-lockdep-event-trace 镜像，传入对应 --trace-smoke。运行上述 Python 命令及两个 profile 的 make test-event-trace，预期无截断，真实事件匹配。提交 `test: capture live per-CPU traces on both QEMU architectures`。

## 任务 6　验收与归档

**接口**　使用前五项的入口与输出。记录到 docs/superpowers/reports/2026-12-27-osref-5-percpu-events-report.md。

- [ ] 运行 make check-test-catalog check-scenarios、make test-host、make test-event-trace-export、make test-harness HARNESS_MODULE=qemutests.test_event_trace、make test-static 和 python3 -m unittest qemutests.test_event_trace。保留退出码与失败日志。
- [ ] 两个 profile 各自在同一暖树顺序构建 image，开关组合依次为默认、追踪、追踪+testd、追踪+testd+lockdep、追踪、默认。核对 ELF 符号及镜像 ESP 内 kernel.bin 或 kernel.elf 与构建产物一致。对比普通与追踪镜像的 /proc 根目录。确认仅组合内核存在探针，单核跳过。
- [ ] 先执行以下四个启动检查，预期两种关闭构建均找不到 trace，单核构建可读且探针跳过。

```sh
make PROFILE=x86_64-clang test-event-trace TRACE_CASE=disabled
make PROFILE=aarch64-clang test-event-trace TRACE_CASE=disabled
make PROFILE=x86_64-clang test-event-trace TRACE_CASE=single
make PROFILE=aarch64-clang test-event-trace TRACE_CASE=single
```

- [ ] 分别运行 make PROFILE=x86_64-clang test-event-trace 和 make PROFILE=aarch64-clang test-event-trace。以脚本逐份校验并执行 cmp，使用 Perfetto Trace Processor 对每个输出运行 `SELECT name, count(*) FROM slice WHERE category='os01' GROUP BY name`，核对每种事件数量。缺少工具或采集失败记录为未通过。
- [ ] 报告列出构建参数、测试结果、每核 head/overwritten/missed、目标代号、各 ID 数量和归档路径。确认两个架构全部通过后提交 `docs: record OSREF-5 event tracing acceptance`。
