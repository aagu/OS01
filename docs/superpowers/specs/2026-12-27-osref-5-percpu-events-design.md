# OSREF-5 ① Per-CPU 固定大小无锁二进制事件

## 范围与取舍

按 [路线图](../../roadmap.md) 的 OSREF-5 ①，在 x86_64 与 aarch64 上记录调度、IRQ、TLB IPI、futex 和 WM 帧提交。通过一次打开 /proc/trace 获取可直接导入 Perfetto 的 Chrome Trace JSON。② 的睡眠契约和负向用例另立任务。保留 core/trace.h 的异常回溯和 /proc/dmesg 语义。

全局环会让各核竞争同一写指针。每核多生产者预留槽位则需要处理嵌套写者跨圈迟到提交。首版选择每核单写者，保存并屏蔽本地 IRQ 后再选核，读者用序号检测覆盖。这样写者无需等待读者，代价是每次事件有一段固定长度的关 IRQ 窗口。调试构建显式开启，避免默认内核暴露全系统活动。

## 生命周期与接口

- KERNEL_EVENT_TRACE=1 在两个 profile 定义 CONFIG_KERNEL_EVENT_TRACE=1，并在已有 KERNEL_VARIANT 后追加 event-trace，兼容 KERNEL_LOCKDEP=1。默认关闭，调用点编译为空，/proc 根目录无 trace。启用时只读，沿用 procfs 0444，所有能读 procfs 的进程都可看到系统范围的 PID 和时序。仅用于可信调试环境。
- mk/project.mk 将 KERNEL_EVENT_TRACE 作为默认 0 的布尔变量校验并加入 OS01_SUBMAKE_ALLOWED，IMAGE_VARIANT 末尾追加 event-trace，保持 USER_VARIANT 原规则。两架构内核和磁盘镜像均隔离。aarch64 的 mk/components/kernel.mk 与 image.mk 在 lockdep 或追踪开启时使用同一个变体 ELF 路径。WM 的两个入口按 testd、可选 lockdep、可选 event-trace 顺序选图。暖树依次构建关闭、开启、组合、关闭，检查实际内核符号、镜像内核与启动节点，禁止复用旧镜像。 两个 profile 在追踪与 OS01_TESTD 同时开启时再给 KERNEL_VARIANT 追加 testd，由 kernel/Makefile 在同一条件定义 CONFIG_EVENT_TRACE_TESTD=1。镜像名称仍为 testd-event-trace 或 testd-lockdep-event-trace。暖树双向切换 OS01_TESTD，核对内核测试钩子符号只在组合构建出现。
- 在 kernel_main 的 arch_boot_runtime() 返回后、arch_post_smp_selftest() 前调用 event_trace_init(void)。此时拓扑已发布，x86 TSC 校准已结束。一次读取 num_cpus，按逻辑 ID 分配独立环表，包含未上线的槽位。表与环常驻至关机，不改 percpu_t 布局。检查乘法及分配上限，全部清零成功后 release 发布表指针，读写侧 acquire 获取。失败回滚并在启动路径告警一次，内核继续启动，开启构建的节点打开返回 -ENOMEM，尚未初始化返回 -EAGAIN。
- kernel/include/trace/event.h 提供 void event_trace_emit(uint32_t id, uint64_t arg0, uint64_t arg1)。仅定义的 ID 有效。早期 IRQ 调用在表发布前直接返回，路径遵守早期入口的无栈保护依赖约束。发布后使用 arch_local_irq_save()，再取 this_cpu()，检查指针、cpu_id 范围与 online 的 acquire 读，缺失或离线则跳过。每条退出路径恢复原 IRQ 状态。禁止在 NMI、FIQ、异常、panic、早期裸汇编和可重入的时钟路径埋点。支持任务、持锁、关抢占及普通 IRQ/IPI 上下文，依赖 OS01 在本地 IRQ 屏蔽期间不发生异步迁移，写入过程无主动调度。
- 时间戳来自 clocksource_read_ns()，单位 ns，保留原值。时钟回退到 jiffies、跨核偏差和相同时间戳均允许。每核序号表示提交顺序，时间戳只用于展示，不推断跨核因果。

## 记录与发布协议

每核 256 槽，容量为 2 的幂。事件 record 为 32 字节，按偏移依次为 timestamp u64 (0)、cpu u32 (8)、event_id u32 (12)、arg0 u64 (16)、arg1 u64 (24)。静态断言尺寸、偏移及 64 位原子始终无锁。共享槽以四个自然对齐的 u64 存储，第二字为 (uint64_t)id << 32 | cpu，另有 u64 stamp。每环单独对齐的 u64 head 表示已提交总数。初始全零，每核 10240 字节槽加控制区。

所有并发访问的 head、stamp 和四个数据字都用 __atomic 的 seq_cst 读写。禁止普通结构体并发拷贝。写者在本地 IRQ 屏蔽下执行以下固定步骤。

1. n = head + 1，槽下标 (n - 1) & 255。head 达 UINT64_MAX 时停止追加，导出 saturated=true，禁止序号回绕。
2. 先写 stamp=0，再写四个数据字，最后写 stamp=n，随后写 head=n。恢复 IRQ。禁止分配、加锁、等待、重试、日志、格式化、用户访问及跨核写入。
3. 读者对每核只读一次 head=h，取 max(0,h-256)+1 到 h，按计数迭代避免最大值溢出。对每个 n 先读 stamp，等于 n 才复制四字到私有变量，再读 stamp，仍等于 n 才接受。任一次不符即记 missed 并继续。顺序一致的总序保证两个相同非零 stamp 之间没有覆盖写，唯一序号排除 ABA。读者从不修改共享状态或等待写者。

各核独立取样。空核仍有元数据。overwritten=max(0,h-256) 是窗口以前的提交数，missed 是窗口内复制失败数。成功条数 + missed = min(h,256)。读取不消费事件，连续打开允许重叠。

## 事件字典

每项只在所述边界记录一次。PID 转为 uint64_t，空闲任务沿用实际 PID。禁止记录用户地址、内核指针、像素、寄存器和 futex 值。

| ID | name | 位置与触发条件 | arg0 | arg1 |
|---|---|---|---|---|
| 1 | sched_switch | kernel/sched/core.c 的 schedule() 实际 switch_to(current,next) 前 | outgoing PID | incoming PID |
| 2 | irq | x86_64 intr/dispatch.c 的 arch_intr_handle_irq 通过校验后进入设备、定时器或已注册 IPI 分支，排除 spurious 与非法向量。aarch64 intr/gic_driver.c 的 gic_dev_dispatch 取得 INTID 并排除 1020–1023 后 | vector 或 INTID | x86_64 为 1，aarch64 为 2 |
| 3 | tlb_ipi | x86_64 intr/apic/ipi.c 的 ipi_tlb_handler 和 aarch64 intr/trap.c 的 aarch64_tlb_sgi_handler 完成本地刷新后，紧接原 tlb_ack_gen 原子递增 | 该次 fetch_add 返回值加一，按 u32 回绕 | 0 |
| 4 | futex_wait | kernel/sync/futex.c 的 futex_wait_internal 成功入队后，含超时等待 | 当前 PID | has_timeout 为 0 或 1 |
| 5 | futex_wake | do_futex_wake 完成有效请求的扫描，释放 bucket 锁前，含零匹配 | 当前 PID | 实际 woken |
| 6 | wm_frame | kernel/driver/gfx.c 的 gfx_ioctl_present_rects 成功返回前，且本次 writer lease 的 snapshot.state.compositor_active 为真 | 提交者 PID | 原始 kreq.count |

IRQ 记录分派入口，TLB IPI 同时有 IRQ 事件和完成事件。futex_wait 表示入队，提前失败不记。WM 以 user/wm/wm_render.c 的 gfx_present_rects 批量呈现为边界，涵盖使用合成器租约的提交者。普通视图、失败、客户端 WM_REQ_COMMIT 和硬件扫描输出不计作帧。保留现有调用返回值及同步顺序。

## /proc/trace

在 procfs 根目录追加类型 21，启用时放在 usbstat 后，动态任务起点从 12 调为 13。lookup 与 readdir 同步，原有条目顺序不变。只接受 O_RDONLY 访问模式，写方式或任意 O_TRUNC 返回 -EACCES。sys_open_at 在查找成功后、vfs_truncate 前检查，procfs_open_file 再校验。通过 procfs 自有 f_ops 身份和节点类型共同识别，避免误判其他文件系统的 fs_data。node size 为 0，允许 SEEK_SET 和 SEEK_CUR，SEEK_END 返回 -EINVAL，避免使用共享节点大小。SEEK_CUR 用检查加法，负结果或溢出返回 -EINVAL 且偏移不变。直接非零长度 node read 返回 -EOPNOTSUPP。通过 procfs_open_file、procfs_read_file、procfs_release_file 管理每次打开的私有快照，dup/fork 共享同一 file 与偏移。

在 open 时逐核复制并格式化，使用每核一个最多 128 KiB 的文本块，按链表连接。每条事件最多 384 字节，元数据最多 512 字节，首尾与分隔符合计每核预留 256 字节。每次追加检查容量和 snprintf 返回值，累计长度检查 INT64_MAX。分配失败返回 -ENOMEM，长度超限返回 -EOVERFLOW，回收全部临时块，成功后才挂到 fs_private。read 按 offset 跨块复制，零长、越界和 EOF 返回 0。最后一次 file put 释放全部块。读取期间不再访问环。并发打开各自承担至多 128 KiB × num_cpus 加固定控制开销，内存不足时整次打开失败。

输出为 UTF-8 JSON，顶层只有 traceEvents 数组，按 CPU 升序、核内 seq 升序，最后一个事件后无逗号。每核先输出 M 元数据，再输出该核事件。pid 固定 1 表示追踪进程，tid=cpu+1 表示 CPU 轨道，避免与被调度的 PID 混淆。所有 u64 原值均用无符号十进制字符串保存，ts 用整数除法和三位余数生成微秒 JSON 数字。原始 ns 字符串是无损依据，浮点展示允许舍入。例子为 CPU 0 的一次切换。

```json
{"traceEvents":[
  {"name":"thread_name","ph":"M","pid":1,"tid":1,"args":{"name":"CPU 0","version":1,"cpu":0,"head":"1","overwritten":"0","missed":"0","saturated":false}},
  {"name":"sched_switch","cat":"os01","ph":"i","s":"t","pid":1,"tid":1,"ts":123.456,"args":{"timestamp":"123456","cpu":0,"event_id":1,"seq":"1","arg0":"0","arg1":"42"}}
]}
```

脚本对原始文件做严格 UTF-8、JSON 和字段校验，拒绝重复键、未知 ID、错配、非法数字、乱序、重复序号、超窗口记录、错误的损失统计或截断文件。用十进制精确核对 ts 和 timestamp。校验通过后原样输出 Perfetto JSON，逐字节比对，保留所有事件与缺口。损失统计描述采集现场，无损指已导出内容的转换。

## 验收

- hosttests 覆盖布局、空环、满环、多次回卷、序号饱和、读写交错、不同核并行写与并发读。用确定性暂停点覆盖写入中和复制中被覆盖的分支，验证没有撕裂、跨核串槽或无限重试。检查 IRQ 状态恢复、未就绪、离线和错误 ID。
- 通过 procfs/VFS 验证节点可见性、只读、分段读取、跨块、回读、独立打开、共享偏移、释放、部分分配失败及格式化失败。验证最大整数、相同时间戳、零事件和损失元数据。关闭构建与开启构建分别检查目录枚举。
- 双架构 QEMU 各用至少两核，开启 KERNEL_EVENT_TRACE=1 与 KERNEL_LOCKDEP=1，运行真实调度、IRQ、跨核 TLB、futex 等待与唤醒及 WM 批量提交。通过用户态打开 /proc/trace 并读取到 EOF，宿主逐字节校验、转换并用 Perfetto Trace Processor 确认 instant 事件可查询。允许分场景采集，逐架构合计覆盖全部 ID、至少两个 CPU 及远端 TLB 确认。拒绝仅依靠串口成功标记或合成 JSON 的验收。
- 受控 TLB 场景只在 OS01_TESTD=1 与追踪同时开启的测试内核运行。仅 CONFIG_EVENT_TRACE_TESTD 编译探针。单核跳过。BSP 在追踪发布后、arch_post_smp_selftest() 前先检查 num_cpus >= 2，再以 acquire 读有界等待 CPU 1 online 且 ipi_ready，最多 1 秒（arch_cycle_counter 与 arch_cycle_freq，频率不可用即失败）。超时报告失败并跳过调用。就绪后记录其 ack 旧值并执行真实 tlb_shootdown()，核对新值为旧值加一（u32）。通过 testchan 发出目标 CPU 和新值，宿主必须在用户态采集的 ID 3 中匹配两者。先采 TLB，再跑 futex 和 WM。缺少目标记录、采集截断或覆盖导致缺失均判失败，重采须重新触发对应工作负载，保留失败样本。TLB 重采必须新启动独立 VM，使用本次启动的唯一 testchan 目标代号。
- testd stdout 限 16384 字节。每次采集由用户态工具一次打开、读至 EOF 并写入独立临时文件，随后按不超过 8192 字节分段回传，核对长度、偏移、命令状态及截断标志。禁止跨多次打开拼接。
- 运行 make test-host、make test-static 和双架构构建，检查写路径没有外部原子辅助、锁或分配。记录测试命令、输出、采集文件和实际覆盖，失败不得以跳过代替。
