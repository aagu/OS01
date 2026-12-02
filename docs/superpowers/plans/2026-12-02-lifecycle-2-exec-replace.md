# 生命周期 2 · Exec 与地址空间替换实施计划

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal**　让双架构共用 exec 事务，并使 procfs 在 exec、exit 与 VM 编辑期间安全读取完整的地址空间快照。

**Architecture**　架构后端准备不透明映像。公共 scheduler 在 `task_list_lock` 和 IRQ 屏蔽窗口完成根、返回帧与进程元数据的发布。任务和读者分别持有 `mm` 引用，最后一次归还在进程上下文完成架构析构。

**Tech Stack**　OS01 freestanding C、双架构 UEFI、宿主 C 测试和 QEMU systest/selftest。

**版本**　v3

**Spec**　[生命周期 2 · Exec 与地址空间替换统一设计 v3](../specs/2026-12-02-lifecycle-2-exec-replace-design.md)

## 全局约束

- 保留 PID、`birth_id`、启动时间、累计运行时间和 FD 表。保持路径查找及参数错误语义和架构现有信号、TLS、FP、栈及 ABI 行为。
- 所有已发布用户根只有一个任务所有者。提交锁内不分配、不释放、不执行 VFS I/O。仅在根已切离且最后一个引用归还后析构。
- 使用现有宿主元数据和 `make regen-test-catalog`；仅在硬件逻辑需要时引入架构专属实现。
- 内核自测与 `OS01_SYSTEST=1` 分开运行。每项任务通过下列检查后可独立提交。

## 评审重点

- 解锁恢复到 IRQ 屏蔽的 AArch64 SVC。最后一个引用仍需开 IRQ 析构，并恢复屏蔽状态（Task 1）。
- spawn/fork 产生的第一个映像被替换或退出，仍有读者 pin。验证旧根与最后一次析构（Task 2、Task 4）。
- 私有用户栈 PMD 构建时内存耗尽。验证旧 FS、帧、根与临时资源（Task 2）。
- maps 输出达到 4 KiB 上限，或 FD 在 exec 前后分段读取。长度不能包含未初始化字节，每个 FD 只读一份文本（Task 3、Task 4）。
- AArch64 读者撞上 VM edit，读者重试后才看到完整映射；Linux ABI 调用者必须能进入新的 native ELF（Task 3、Task 4）。

---

### Task 1 · `mm` 引用与最后一次归还的 IRQ 契约

**文件**

- 修改 `kernel/include/sched/task.h`、`kernel/include/memory/mm.h`、`kernel/memory/mm.c`、`hosttests/mock/lifecycle/lifecycle_runtime.h`、`hosttests/mock/fork_user_map/fork_user_map_runtime.h`。
- 新增 `hosttests/cases/test_sched_exec.c`，修改 `hosttests/mk/sched.mk`，再生成测试目录。

**接口**　`mm_t *mm_alloc(void)` 产生一份引用；`void mm_get(mm_t *mm)`、`void mm_put(mm_t *mm)` 供此后各任务使用。阶段内实际生产调用仍沿用现有析构路径。

- [ ] 用 `id: test_sched_exec`、`layer: host`、`subsystem: sched`、`link: sched-exec` 注册。真实编译 `kernel/memory/mm.c`，对本测试的编译提供可记录当前 IRQ 状态的 arch/irq 替身。用两轮入口状态（IRQ 开/关）断言：

  ```c
  assert_eq(1, mm->refcount);
  mm_get(mm);
  mm_put(mm);
  assert_eq(0, release_calls);
  assert_eq(entry_irq_state, mock_irq_state());
  mm_put(mm);
  assert_eq(1, release_calls);
  assert_true(release_saw_enabled_irq);
  assert_eq(entry_irq_state, mock_irq_state());
  ```

  同一夹具覆盖 `mm_put(NULL)` 和空私有 `mm` 的无回调释放。运行 `make regen-test-catalog`、`make test-host`；新增的引用测试应在缺少原语时失败。
- [ ] 实现 spec §2.2 的 refcount/release/release_ctx、原子次序和最终回调 IRQ 窗口。只有最后一次归还才能析构。默认释放只适用于无附属资源的私有对象。同步两个 mock 的 `mm_struct`，并让现有真实 `mm.c` 的三组宿主编译使用与各自 fixture 一致的无特权 IRQ 入口及 `kfree` 替身。
- [ ] 重跑 `make test-host`；核对 test_sched_exec 通过并且两种 IRQ 状态均精确恢复。

### Task 2 · 同步迁移已发布映像的所有者及双架构 exec

**文件**

- 新增 `kernel/sched/exec.c`、`kernel/sched/task_mm.c`、`kernel/include/sched/exec.h`、`kernel/include/arch/exec.h`。
- 修改 `kernel/sched/identity.c`、`kernel/include/sched/task.h`、`kernel/syscall/sys_native.c`、`kernel/include/arch/syscall.h`、`kernel/Makefile`。
- x86_64 修改 `kernel/arch/x86_64/{sched/exec.c,sched/fork.c,sched/exit.c,intr/syscall_frame.c,memory/vma.c,memory/vmm.c}` 和 `kernel/include/arch/x86_64/{vma,vmm}.h`。
- aarch64 修改 `kernel/arch/aarch64/{cpu/user_task.c,memory/user_image.c,sched/exec.c}`、`kernel/include/arch/aarch64/exec.h`。
- 更新 `hosttests/cases/{test_sched_exec,test_waitpid,test_x86_aslr_exec,test_process_image_lifecycle}.c`、`hosttests/mk/{sched,fs}.mk`、`hosttests/cases/{test_boot_spawn_failure,test_boot_services_spawn,test_boot_services_vfs,test_page_table_vmm}.c`、`qemutests/{intr_dispatch_audit,test_intr_dispatch_audit}.py`。

**接口**　实现 spec §2.1 的六个入口，`bool task_comm_prepare_exec(const char *path, char out[TASK_COMM_LEN]);` 和 `mm_t *task_mm_get_by_pid(int pid);`。x86 私有根使用 `void x86_user_mm_release(mm_t *mm);`、`void x86_exit_user_mm(task_t *tsk);`（架构内部头供真实路径与宿主夹具共用）和 `int x86_vmm_map_user_stack_2m(uint64_t *pgdir, uintptr_t pa, uintptr_t va);`。ARM 构造器绑定私有 `static void aarch64_image_mm_release(mm_t *mm);`。本任务使用 Task 1 的引用原语。

- [ ] 扩展 `test_sched_exec.c`，链接真实 `sched/exec.c`、`sched/identity.c` 和 `sched/task_mm.c`，用 section GC 隔离本用例不调用的代码。架构替身记录 validate/prepare/commit/finish 及根切换和锁状态。用已注册测试运行 `make test-host`。在公共入口和后端缺失时出现构建失败，接口接入后行为断言应识别以下差异。fixture 定义 `init_task_union`、`host_test_current`、`init_mm` 和 `task_list_lock`；专用 spinlock shim 在 irqsave/restore 中调用 Task 1 的模拟 IRQ 原语，因为默认宿主 x86 spinlock 不会改变 IRQ 状态。

  ```c
  assert_eq(0, sched_exec(frame, "/bin/next", argv, envp));
  assert_eq(COMMIT_LOCKED_AND_IRQ_MASKED, observed_commit_state);
  assert_eq(new_mm, task.mm);
  assert_str_eq("next", task.comm);
  assert_eq(PF_PROCESS | PF_LINUX_ABI, task.flags);
  assert_eq(0, old_release_calls);
  assert_eq(old_mm, reader_ref);
  mm_put(reader_ref);
  assert_eq(1, old_release_calls);
  ```

  对照最后一个读者先退出、无读者、PID 缺失以及 task 对应 NULL / `init_mm`。另在 ASLR fixture 链接 `exit.c` 的真实 `x86_exit_user_mm()`（其余退出函数由 section GC 剔除）。先 pin 已发布的用户 mm，再真实摘除；断言查询返回 NULL、保存和活动 CR3 均为 `init_mm`、析构计数仍为 0；读者归还后计数恰为 1。校验 validate/prepare 错误（`-EFAULT`、`-ENOMEM`）原样返回，commit/finish 为零次，原 mm、comm、flags、sighand、返回帧和根一致。对照 63 字节截断、空 basename 保留原 comm、原身份字段逐一比较。
- [ ] 实现公共提交和任务查找。用独立 `sched/task_mm.c` 在 `task_list_lock` 下扫描任务并 pin，避免给宿主已有的 `sched_resource_production.o` 引入额外链接依赖。`identity.c` 共用 basename/truncation 规则，保留现有宿主 fixture 调用的 `task_comm_apply_exec()`。把 native syscall 调用边改为 `sched_exec()`，保持只在成功时抑制 writeback，同时将两个新 scheduler TU 接入 aarch64 白名单和公共 TU 编译检查。
- [ ] 完成 x86_64 后端与所有者迁移。提取 `x86_user_mm_release()` 到 VMA 析构所在 TU，spawn/fork/exec 在发布前绑定；保留私有失败清理的既有资源责任。用两次 `vmm_get_next_level_checked()` 和现有 PMD 编码及 KASAN hook 构建栈，返回 `-ENOMEM` 时额外释放尚未挂入的栈页。保留 `PT_INTERP` 入口选择和 FS 安装。从 `do_exit()` 抽出原有地址空间退出段为 `x86_exit_user_mm()`，把直接释放替换为根和 `t->mm` 锁内摘除后的 `mm_put()`。更新 ASLR fixture 使用真实 `sched_exec()`、`USER_CS` 与带正确析构的一份旧 mm 引用。在 `hosttests/mk/sched.mk` 的 ASLR 链接组加入真实公共 exec、PID pin 和 identity；去掉 fixture 对 identity 的同名替身，提供 clocksource 替身。保留 ASLR fixture 的 VMM 替身以避免与真实 `vmm.c` 重复定义。以两组测试组成完整验证：`test_page_table_vmm.c` 已链接真实 `memory/vmm.c`，在新增的栈映射用例中使用既有 `--wrap=calloc` 逐级注入，确认失败前未安装栈 PMD，并检查成功 PMD 编码；ASLR fixture 真实运行 exec，并让 checked mapper 替身复现两种失败结果及已构造中间表状态，用 fixture 的锁和 IRQ 记录器覆盖提交窗口。对隔离的 x86 析构函数使用按真实顺序调用 VMA/页表/分配器替身的 fixture 回调；现有三组 `boot3_exec_production.o` 的 retained spawn 路径由 `sched.mk` 中的 test_boot_spawn_failure、test_boot_services_spawn 和 `fs.mk` 中的 test_boot_services_vfs 链接，为三组补 x86 release 替身，保留 spawn 原栈映射入口。注入私有栈第一级和第二级中间表分配失败，逐级断言 `-ENOMEM`、`task.mm` 仍等于原指针、真实输入帧逐字节相同、原活动 CR3 和 FS 未改变、零次根切换/FS 安装及新建根和页的资源余额为零。source 检查分别验证 prepare 中堆和栈的构建、commit 中的根切换、公共锁外退休及其顺序。
- [ ] 完成 aarch64 后端与所有者迁移。普通 image 和 fork shell 构造都绑定 release_ctx。调用 syscall 和索引 SVC 各自的 prepare 前半段，成功共用公共提交；索引 SVC 保留不改名和 fixture 栈。prepare 的 M3 操作在保存并恢复原 IRQ 状态的窗口中完成。exit 锁内恢复内核根并摘除 owner/mm，随后归还任务引用。保持 spec §3.2 的失败观测、提交观测及 finish 旧根记录。
- [ ] 把 `test_waitpid.c` 的替身改为 `sched_exec`。更新 AArch64 产品审计符号和夹具，验证 `sys_native_exec → sched_exec`、公共流程到 prepare/commit，并增加删除新调用边后失败的负例。运行 `python3 -m unittest qemutests.test_intr_dispatch_audit`、`make test-host`、`make PROFILE=x86_64-clang kernel.bin`、`make PROFILE=aarch64-clang test-aarch64-audit`、`make PROFILE=aarch64-clang test-static CASE=sched-common-compile`。要求测试和双架构构建/审计通过。

### Task 3 · Maps 生成、AArch64 写入同步与 per-open 快照

**文件**

- 修改 `kernel/fs/{procfs,procfs_snap}.c`、`kernel/include/fs/procfs.h`、`kernel/include/sched/task.h`、`kernel/arch/aarch64/memory/user_vm.c`。
- 更新 `hosttests/cases/{test_monitor_procfs,test_procfs_stat_dynamic}.c`、`hosttests/mk/monitor.mk`、`hosttests/mock/user_vm_runtime.h`、`hosttests/cases/test_user_vm.c` 及 procfs 宿主运行时替身。

**接口**　`int procfs_generate_maps(int pid, char *buf, int bufsz);` 供 open 和 raw node-read 使用，返回实际生成长度或 `-EAGAIN`。内部 `static int gen_maps_mm(mm_t *mm, char *buf, int bufsz);` 只读取带引用的 mm。使用 Task 2 的 PID pin，继续使用现有 VFS open/read/release 钩子。

- [ ] 在 monitor fixture 保留真实 `procfs_snap.c`、fmt 与 identity，替身 maps producer 生成可切换的两份文本。验证一次 open 只采样一次、分两次 read 拼出的字节和 EOF 与旧文本完全一致、第二次 open 读取新文本；producer 返回 `-EAGAIN` 不附加 `fs_private`。在同一 link group 中为 stat-dynamic 夹具满足新增 producer 引用。用 `make test-monitor-host CASE=procfs` 检查旧实现缺少 maps 快照的失败。
- [ ] 在 procfs producer 中先 pin 再解任务锁，使用 `spin_lock_irqsave(&mm->lock)` 保护 VMA 与 brk 读取。AArch64 被标记 active 则解 VM 锁、归还引用后返回 `-EAGAIN`。其他路径有界格式化，任何 `snprintf` 截断都只返回已初始化字节数，最大 `bufsz - 1`。所有出口在 VM 锁外归还引用，raw node-read 按已有偏移切片并传播负错误。映射上的路径使用现有非阻塞解析。
- [ ] 同步 `hosttests/mock/user_vm_runtime.h` 的 `mm_struct` 和锁替身，让真实 AArch64 `user_vm.c` 可在宿主编译。在 `aarch64_vm_edit_begin()` 授权通过后、首次修改前，用 `mm->lock` 设置 `bool maps_edit_active`，立刻解锁再执行原事务。在可恢复的 begin 回滚和成功 end 安装根后，用同锁清除。fork、native VM、copy、fault 继续经过既有 edit 门。写入者保持原有 IRQ 和 M3 规则。扩展 `test_user_vm.c` 的直接 begin/end 断言，成功 begin 后 active 为 true，end 后为 false；`edit_quiesce_error_restores_context` 中可恢复 quiesce 拒绝后的 active 为 false，并可再入。
- [ ] 在 `procfs_open_file()` 加 `PROCFS_TYPE_MAPS`，分配 4096 字节文本容量并在发布 fd 前生成快照。无 mm 成功生成空快照，失败释放分配，成功复用 `procfs_read_file()` 和 `procfs_release_file()`。用 `make test-monitor-host CASE=procfs` 和 `make test-host` 检查分段读取及现有 procfs 夹具。

### Task 4 · 双架构生命周期与 QEMU 证据

**文件**

- 修改 `user/systest/{test_proc.c,test_libc.c,systest.c,systest.h}`、`user/spin.c`。
- 修改 `kernel/selftest/{selftest.c,test_aarch64_user_exec.c}`，新增 `kernel/selftest/test_exec_retire.c` 与 `kernel/include/selftest/exec.h`；在 `kernel/Makefile`、x86_64 的 `kernel/selftest/boot_late.c` 与 aarch64 的 `kernel/selftest/test_aarch64_scheduler.c` 接入，观测点位于 Task 2 提交、exit 及最后析构边界。
- 修改 `mk/components/run.mk`、`qemutests/aarch64_systest.py`；新增 `qemutests/{aarch64_el0_selftest,test_aarch64_el0_selftest}.py`；runner 复用诊断 DTB、QEMU argv、ProcessSession 与 kernel-selftest v1 检查器。

**接口**　新增 systest 用例 `void test_exec_replace(void);`（ID `exec_replace`）和内核用例 `int test_exec_retire(void);`（ID `exec_retire`）。仅在自测构建中通过 `void exec_retire_test_record(task_t *tsk, enum exec_retire_event event, uintptr_t old_root, uintptr_t active_root);` 记录目标 PID、CPU、旧根和活动根，事件为 `EXEC_SWITCH`、`EXIT_SWITCH`、`OWNER_PUT`、`FINAL_RELEASE`。`FINAL_RELEASE` 以已捕获根地址匹配，允许传 NULL 作为任务且禁止解引用旧 task。产品 systest runner 明确检查 `exec_replace` 的 PASS。

- [ ] 添加用户用例。父子用两条继承 pipe 协调 `before → failed → replaced → exit`。fork 子进程用 `MAP_FIXED|MAP_PRIVATE|MAP_ANONYMOUS` 在 `0x42000000` 建立一页 RW 旧标记。依次 exec `/bin/__os01_exec_replace_missing__`（`ENOENT`）、用 `open(O_CREAT | O_TRUNC | O_WRONLY)` 创建并写入纯文本的 `/tmp/os01-exec-replace-not-elf`（`ENOEXEC`）、以及向 `/bin/spin` 传入超出单字符串上限的参数（`E2BIG`）。每次失败后由子进程等待父应答，父重新打开 status/maps 核对旧 `Name`、`BirthId` 与映射，并令子进程验证标记页仍可读写；完成确认后再进入下一阶段。父进程读取 `Name`、`BirthId` 及旧 maps，持有已短读的 maps FD 跨越替换。子进程 exec `/bin/spin --exec-replace <readfd> <writefd>`，新映像在 `0x44000000` 建立同类型 VMA，报告就绪后等待父进程释放。验证旧 FD 尾部和原文本一致、新 open 只含新标记、PID/BirthId 相同且 Name 为 spin。普通 `/bin/spin` 仍立即返回 42。父进程读到子进程开始编辑的通知后打开 maps，直到读到完整快照才发停止命令；子进程在两条通知间交替 mmap/munmap，回报已完成的编辑次数，要求大于零。遇 `EAGAIN` 有界重试。把截断作为独立阶段：从 `0x46000000` 开始每 8 KiB 布置一页，共 128 个匿名映射。要求文本达到 4095 字节后 EOF；完整行检查专用于前一个未达上限的阶段。每次 pipe 等待用 5 秒 poll 截止，失败清理时关闭端点并有界等候子进程，必要时 SIGKILL 后回收。
- [ ] 扩展 `54_linux_abi_compat` 的 GNU note ELF probe。先用 Linux 59 对确定不存在路径检查 `-ENOENT` 并继续运行，再调用 Linux 59 exec 原生 `/bin/spin`；旧入口此时不可继续，父进程须得到 42。保留原 probe 的 Linux fork/wait4 和 FS 断言。
- [ ] 添加内核观测和有界用例。x86_64 通过 `spawn_user_task("/bin/spin", argv)` 启动 `--exec-retire-probe <exec|exit>` 测试分支，分支写 `/tmp/os01-exec-retire-ready` 并有界等待 `/tmp/os01-exec-retire-go`。内核等 ready、锁内采样并 pin，写 go 放行；exec 分支替换为已纳入自测根文件系统的 `/bin/x86_fork_probe`（传无效模式以快速退出），exit 分支直接退出。沿用 `test_x86_fork_lifecycle.c` 的 VFS rendezvous 和 waitpid 回收做法。
- [ ] 在 aarch64 为现有 catalog fixture 加单独的测试运行，从 CPU0 在 CPU1 启动目录测试进程，在 spawn 前以唯一目录任务名武装观测。路径钩子只匹配真正的 fork 子进程：在 `task_list_lock` 下核对当前及其直接父进程的 `comm` 都等于该唯一名字，且路径为 `/bin/exec_child`，然后保存子 PID 并解锁。这样父进程在 fork 前为验证 `-E2BIG` 发起的同路径请求不会暂停。子进程在 prepare 前让观察者 pin 原 mm；成功仍使用目录路径改名为 exec_child。exit 阶段按已捕获 PID 在进入退出锁前暂停，观察者 pin 新 mm。fork 可能把子进程放到任一 CPU，这两处暂停都在旧根仍安装、未持锁时启用 IRQ 并用现有调度入口让出 CPU，以 release/acquire 状态和 500 tick 截止等待，不依赖两端同时占用不同 CPU。结束恢复原 IRQ 状态。保留即时索引 SVC 的现有回归。核对阻塞前后锁内的 `(comm, mm->pgdir)` 与目标旧/new 元组。exec/exit 在 owner CPU 切换根后记录硬件 CR3/TTBR0（x86 同时验证 saved CR3），锁外记录 owner put 结束；observer pin 存续期间不得析构，最终归还后析构计数为 1。x86 也使用该观测检查真实 owner CPU 的根切换。
- [ ] 在 EL0 自测中用独立一次 catalog 运行验证 active 分支。目标 CPU1 进入首次 mmap edit，在 active 置位且已开 IRQ、尚未修改策略前通过同样有界的只读自测观测点等待 CPU0。CPU0 对目标 PID 运行真实 `procfs_generate_maps()`，须得到 `-EAGAIN`；放行后在 edit 结束且 root 已恢复、active 已清除处设置第二个有界暂停。CPU0 等该暂停就绪，再用同一个 PID 执行真实 maps 生成，断言得到该次已提交 mmap 的 VMA，释放暂停后 fixture 才能继续或退出。该用例纳入 `exec_retire` 结果，同时保留产品态 SMP 并行采样。
- [ ] 在 `MODE=systest` 使用 `--cpus $(run-aarch64-uefi_SMP)`，runner 除总结果外要求 `exec_replace` 明确 PASS。更新 `test-aarch64` 的 MODE validator（含错误提示），新增 `_test-aarch64-prep-el0-selftest`、`_test-aarch64-run-el0-selftest`。prep 用子 make 构建 `KERNEL_SELFTEST=1 AARCH64_EL0_TEST=1 aarch64-uefi`，run 传 `$(call aarch64_variant_disk,m4-1)` 和 `$(AARCH64_UEFI_FIRMWARE)`，QEMU 固定两核。runner 等待 kernel-selftest v1 END（75 秒上限），要求 `aarch64_user_exec`、`aarch64_user_vm` 与 `exec_retire` 均 PASS，使用 harness 终止 QEMU。用 `python3 -m unittest qemutests.test_aarch64_el0_selftest` 运行缺用例、FAIL、超时与完整 PASS 的 ProcessSession 替身用例。
- [ ] 分别执行下列门禁。除 suite 成功外，核对指定测试的独立 PASS。x86_64 `test-syscall` 须覆盖 `exec_replace`、`54_linux_abi_compat` 和现有 `exec_dyn_link*`；两架构内核自测须包含 `exec_retire`。

  ```sh
  make test-host
  make PROFILE=x86_64-clang test-static
  make PROFILE=aarch64-clang test-aarch64-audit
  make PROFILE=aarch64-clang test-static CASE=sched-common-compile
  make OS01_SYSTEST=1 test-syscall QEMU_SMP=2
  make KERNEL_SELFTEST=1 test-kernel-selftest
  make PROFILE=aarch64-clang test-aarch64 MODE=systest SMP=2
  make PROFILE=aarch64-clang test-aarch64 MODE=el0-selftest
  make PROFILE=aarch64-clang test-aarch64 MODE=user-runtime USER_RUNTIME_CASE=migration
  ```
