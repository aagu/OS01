# 生命周期 2 · `exec` 与地址空间替换统一设计

> **版本** v3 · **路线图** [P2 进程生命周期与用户 VM 统一](../../roadmap.md#p2-进程生命周期与用户-vm-统一) · **日期** 2026-12-02

## 1. 目标与范围

两架构共用 `sched_exec()` 的准备、提交和退休顺序。x86_64 保留 `PT_INTERP`、Linux ABI、ASLR、TLS 与现有初始栈。aarch64 保留产品态 VFS 与 EL0 测试目录两种映像源、M4 用户映像及其测试观测。成功替换保留 PID、`birth_id`、启动时间、累计运行时间和 FD 表；失败保留现有地址空间、用户上下文、进程名和信号配置，系统调用仍按既有规则返回错误。

`task_list_lock` 序列化地址空间、`comm` 和 ABI 的发布。标量读者在锁下复制，地址空间读者在锁下取得引用。任何已发布用户地址空间在硬件根不可再次安装且最后一个引用归还之后才释放。因此本期同时迁移 spawn、fork 的所有权初始化以及 exit 的地址空间摘除。僵尸发布、孤儿接管、waitpid、RSS 记账和用户栈页粒度仍由路线图对应阶段负责。

## 2. 接口与所有权

### 2.1 公共编排与架构入口

`kernel/include/sched/exec.h` 声明以下接口；`kernel/include/arch/exec.h` 声明架构接口。

```c
struct arch_exec_image;

int64_t sched_exec(void *arch_frame, const char *path,
                   const char *const *argv, const char *const *envp);
void sched_exec_commit_prepared(task_t *tsk, void *arch_frame,
                                struct arch_exec_image *image,
                                const char *prepared_comm);

int arch_exec_validate(task_t *tsk, void *arch_frame, const char *path);
int arch_exec_prepare(task_t *tsk, const char *path,
                      const char *const *argv, const char *const *envp,
                      struct arch_exec_image **out);
mm_t *arch_exec_commit(task_t *tsk, void *arch_frame,
                       struct arch_exec_image *image, uint64_t *out_abi_flag);
void arch_exec_finish(struct arch_exec_image *image);
```

- `sched_exec()` 仅处理当前任务与内核拥有的 NUL 终止路径和参数向量。原生入口在完成有界深拷贝后调用它，成功才设置 `suppress_writeback`。x86_64 Linux ABI 继续经同一原生入口。
- `arch_exec_validate()` 验证当前用户任务和返回帧；`arch_exec_prepare()` 完成全部可失败步骤。其失败分支清理未发布资源、令 `*out == NULL`，保留当前任务映像及入口 IRQ 状态。
- 准备成功的载荷持有一次新 `mm` 所有者引用。成功后必定调用 `sched_exec_commit_prepared()`。该入口也服务 aarch64 专用的 EL0 索引测试 SVC，允许传 `prepared_comm == NULL` 保留现有进程名。
- `arch_exec_commit()` 在 `task_list_lock` 和 IRQ 屏蔽下运行，完整接管新 `mm`、切换硬件根、更新架构状态和返回帧，并将旧所有者引用移交给调用者。该步骤不分配、不释放、不执行 VFS I/O，也不存在可返回的错误。
- `arch_exec_finish()` 在锁外、公共编排归还旧所有者引用后释放准备载荷的外壳。载荷可保存观测用的旧根地址数值。finish 不访问已退休的 `mm` 或旧映像指针。

### 2.2 `mm_t` 引用和任务发布

在 `kernel/include/sched/task.h` 增加 `uint32_t refcount`、`void (*release)(struct mm_struct *)` 和 `void *release_ctx`。引用原语在 `kernel/include/memory/mm.h` 与 `kernel/memory/mm.c` 提供。

- `mm_alloc()` 创建 refcount 为 1、release 和 release_ctx 为空的私有对象。将用户 `mm` 交给任务前，构造者必须绑定完整页表和映像析构回调。任务持有一份所有者引用，且当前实现每个用户根只有一个任务所有者。
- `void mm_get(mm_t *mm)` 使用 `__ATOMIC_RELAXED` 增加引用。调用者已持有引用，或持有 `task_list_lock` 且正从任务的所有者引用取得新引用。该操作不适用于静态 `init_mm`。
- `void mm_put(mm_t *mm)` 接受 NULL，使用 `__ATOMIC_ACQ_REL` 归还引用，归零时调用唯一析构回调。无回调的归零路径仅适用于没有附属资源的私有对象。发布的用户 `mm` 必须有回调。
- `mm_put()` 只在可开 IRQ 的进程上下文且未持有 task-list、调度队列、VM 或 VFS 锁时调用。最终回调统一在 IRQ 开启窗口运行，由 `mm_put()` 保存入口状态、开启 IRQ、调用回调并精确恢复入口状态。普通减引用不改变 IRQ 状态；EL1 SVC 的入口屏蔽状态因此可保留，并且最后一个读者也能完成销毁。
- `mm_t *task_mm_get_by_pid(int pid)` 声明于 `sched/task.h`，实现在 scheduler 的 PID 资源查找路径。在持有 `task_list_lock` 时查找并 pin；无任务、无用户 `mm` 或 `init_mm` 返回 NULL。解锁后只返回带引用的 `mm`。
- x86_64 在 spawn、fork 及 exec 的成功路径绑定同一个私有用户根析构回调。该回调先用 `vma_free_all()` 处理 VMA、页与 backing，再释放剩余页表和 `mm`。aarch64 在普通 ELF 构造和 fork image shell 两处绑定回调，`release_ctx` 是独立于 task/owner 生命周期的 `aarch64_user_image`，析构复用 `aarch64_user_image_destroy()`。
- spawn/fork 尚未发布的部分构造可以沿用现有专用回滚。发布后，所有替换或退出沿同一协议切离根，在 `task_list_lock` 下摘除 `t->mm` 和架构所有者状态，解锁后 `mm_put()`。x86_64 exit 在窗口内同步保存的 CR3 与硬件 CR3 到 `init_mm`。aarch64 exit 在窗口内恢复内核根、清除 `owner->image` 与 `t->mm`，并保留退出后续流程。析构回调不可依赖 task、thread、owner 或执行它的 CPU。
- x86_64 依赖单任务根、非全局用户映射和现有无 PCID 切换约束。aarch64 提交用 `aarch64_user_install_mm()` 切换 TTBR0 并撤销本地旧根发布；最终析构中的 `aarch64_user_mm_quiesce()` 检查无 CPU 持有旧根并完成 ASID 失效，随后才释放页。这两个步骤分别满足不可再安装和安全回收。

## 3. 提交顺序与兼容性

1. 验证调用上下文。用 `task_basename()` 在栈上预拷贝至 `TASK_COMM_LEN` 字节缓冲，最多 63 字节并保证 NUL 终止。空 basename 沿用现有 `task_comm_apply_exec()` 的不改名行为，路径错误由原查找路径返回。预拷贝可用 `bool task_comm_prepare_exec(const char *path, char out[TASK_COMM_LEN])`，复用 `identity.c` 的已有名字规则。
2. 调用架构 prepare，错误原样返回。旧根、任务所有者引用及元数据在整个准备阶段保留。
3. 用 `spin_lock_irqsave(&task_list_lock)` 进入提交。架构回调切换根、发布 `tsk->mm` 并复写返回帧、更新架构线程状态及信号配置，同步返回 ABI 标志。公共编排掩码更新 `PF_LINUX_ABI` 并在有预备名字时调用锁内 `task_comm_set()`。
4. 解锁并恢复入口 IRQ 状态，调用 `mm_put(old_mm)`，随后 `arch_exec_finish()`。在第 3 步以前取得引用的读者可以继续完成旧映像快照；后来的读者看到新映像。锁内标量快照与每次 maps 生成分别拥有自己的采样时点。

### 3.1 x86_64 后端

- 从 `kernel/arch/x86_64/sched/exec.c` 的 `sys_exec()` 拆出后端；用户 CS 检查以及 NULL 参数验证针对正常 syscall 帧。保留 `vfs_lookup_at(AT_FDCWD, path, LOOKUP_FOLLOW, &node)` 的相对路径、符号链接与错误码，保留参数上限、ELF 验证、`elf_detect_abi()`、`x86_exec_interp_abi_ok()`、两处 ASLR 初始化和 `mm_init_user_heap()`。
- 在新根构造 2 MiB 用户栈及原 auxv。复用现有 checked 页表层分配原语构建私有栈 PMD，使中间表 OOM 以 `-ENOMEM` 回滚；栈物理页在成功挂入根前由构造者负责，挂入后由私有根负责。保留 `setup_user_stack()` 失败的 `-EAGAIN` 和强随机要求。
- 载荷包含 `new_mm`、`x86_elf_image_t`、用户 RSP、argv/envp 地址、argc 和 ABI。提交更新已保存的 CR3 和硬件根，安装 FS，继续使用解释器入口优先的规则以及现有 CS/SS/DS/ES、RSP/RIP/RFLAGS、RAX 和 RDI/RSI/RDX 赋值。保留现有 x86 浮点状态语义和 `sighand[1..NSIG-1].sa_handler = SIG_DFL` 规则。

### 3.2 aarch64 后端

- 在 `kernel/arch/aarch64/cpu/user_task.c` 保留 `aarch64_user_frame_is_valid()`、用户任务及 owner 验证，保留空路径的 `-ENOENT`。产品态沿用 `vfs_lookup()` 与 `aarch64_exec_read_elf()`、产品栈页数和节点引用规则。EL0 测试用目录路径和测试栈页数。保留栈参数预检。
- `aarch64_user_image_load()`、`aarch64_user_image_setup_stack()` 和构造失败后的映像销毁在显式保存、开启、恢复 IRQ 的窗口内运行；对 M3 页表写入口维持现有前提。载荷保存 image、catalog index，以及测试观测用旧根值。
- 提交后 owner 的 image/index 对应新 `mm`，清零 owner TLS 和 VM 授权缓存、硬件 TLS、对齐的 FPU 保存区和硬件 FP 状态；沿用 `aarch64_user_image_init_regs()` 与整个 `sighand` 清零规则，ABI 标志为 0。
- `aarch64_user_task_exec()` 的测试索引 SVC 沿用索引检查、原始 fixture 栈和错误语义，准备后经同一 `sched_exec_commit_prepared()` 及所有者引用退休。保留两种 EL0 exec 的 `g_stats` 计数、结果和索引以及原失败观测。成功时在提交内记录统计及 migration 的 `aarch64_user_mig_note_exec_commit()`，在 finish 使用旧根数值调用 `aarch64_user_vm_test_exec()`。实际销毁时点单独由测试观测。

## 4. 进程状态读者

- `fs/procfs_snap.c` 的 `build_status()` 保留锁内身份快照。今后若加入仅由任务发布锁保护的 `mm` 标量，同一次采样中读取并复制值；由 VM 写入路径独立修改的值还需要自己的同步协议。解锁后格式化时只访问副本。
- `fs/procfs.c` 的 maps 分支从 PID pin 用户 `mm`，解锁后调用 `gen_maps_mm(mm_t *mm, char *buf, int bufsz)`，在退出所有 VM 临界区后统一 `mm_put()`。无 `mm` 保留空结果；每次生成最多读取一份地址空间。保留 maps 的文本格式和直接 node-read 入口。用户 FD 通过 `procfs_open_file()` 在 fd 发布前生成 maps 快照，随后各次偏移读取复用 `fs_private` 中的文本。这样 `file_t.pos_lock` 下的读取只复制字节，pin 和最终 drop 在 open 阶段完成。直接 node-read 在可开 IRQ 的进程上下文独立生成单次快照，并遵循同一锁顺序。
- `mm->lock` 保护整个 maps 数据遍历，包含 heap 标量、VMA 内容和 VMA 持有的文件节点引用。锁内仅使用有界缓冲、纯格式化和现有只读 `vfs_resolve_path()`，不得查找节点、分配、执行 VFS I/O 或析构。x86_64 复用已由该锁序列化的 brk/mmap/munmap/mprotect 写路径。
- aarch64 的 M3 VM edit 需要开 IRQ 走页表和 VFS 路径。以 `mm->lock` 保护一个 VM edit active 标记，在 `aarch64_vm_edit_begin()` 完成授权检查、首次修改前置位，在所有回滚和 `aarch64_vm_edit_end()` 安装根后清位；写事务不持有 spinlock 执行策略。maps 取到同一把锁后检查标记，为 active 时返回可重试的 `-EAGAIN`，为 inactive 时持锁遍历。这样写事务不会与读者同时接触 VMA 节点或 (brk) 字段，也无需等待一个被当前任务阻塞的 writer。未发布构造与最后引用回收不存在读者。
- maps 生成的长度须是实际初始化的字节数，最大 `bufsz - 1`。格式化截断及短读只能复制已初始化数据。分别打开 status 与 maps 可能跨越一次提交。

## 5. 构建、审计与验收

- 将 `sched/exec.c` 加入 aarch64 公共源码白名单及 `SCHED_COMMON_COMPILE_TUS`；x86_64 scheduler 源码继续自动扫描。删掉 `arch_syscall_exec()` 的声明和实现、旧 `sys_exec()` 的声明。更新 `qemutests/intr_dispatch_audit.py` 及 `test_intr_dispatch_audit.py` 夹具，保留产品符号隔离和调用边检查，覆盖新入口到 prepare/commit 的调用链。
- 用 `@os01-test` 注册 `hosttests/cases/test_sched_exec.c` 并运行 `make regen-test-catalog`。利用真实公共编排、引用原语和 PID 查询配合架构替身，覆盖成功顺序和锁状态、验证和准备错误回滚、两种 IRQ 入口状态、首次替换、空/PID 未找到/`init_mm`、读者先后归还顺序，以及 exit 与读者并存时最后一次析构。更新 `test_waitpid.c` 的 syscall mock、`test_x86_aslr_exec.c` 的真实入口与用户帧、`test_process_image_lifecycle.c` 的函数结构断言以及 `test_monitor_procfs.c`、`test_procfs_stat_dynamic.c` 的 maps 生成器替身或链接配置。x86_64 宿主逐级注入私有栈中间页表分配失败，核对原 `mm`、FS、用户帧和临时资源计数。
- 在双架构 QEMU 使用两个有可区分映射标记的映像。失败覆盖缺失、非 ELF、超限参数；核对当前映像、映射和进程名。成功核对相同 PID/`birth_id`、新名字和映射。测试通过同一 `task_list_lock` 采样 `(comm, mm 标记)` 验证只出现完整旧/新元组，独立调用实际 status 的 `Name`/`BirthId` 字段和 maps 验证返回内容，并在 exec 两侧短读同一个 maps FD 验证快照不拼接。并发用例预先 pin 旧 `mm`，由测试握手确认 exec 或 exit 已切根，再由读者归还并观察单次析构；释放检查点验证硬件根切离和最后的引用。使用 SMP=2 产品用例覆盖 maps 与 VM 编辑交错，允许 maps open 返回 `-EAGAIN` 并检查重试后的完整数据。
- 宿主与静态门禁为 `make test-host`、`make PROFILE=x86_64-clang test-static`、`make PROFILE=aarch64-clang test-aarch64-audit` 和 `make PROFILE=aarch64-clang test-static CASE=sched-common-compile`。
- x86_64 分别运行 `make OS01_SYSTEST=1 test-syscall` 和 `make KERNEL_SELFTEST=1 test-kernel-selftest`。保留现有原生和 `PT_INTERP` 回归，并扩展 GNU note 静态夹具，从 Linux ABI 调用 `execve`（59），验证失败可返回、成功跳转到新入口并按新 ELF 设置 ABI。
- aarch64 产品态运行 `make PROFILE=aarch64-clang test-aarch64 MODE=systest SMP=2`。将显式 SMP 透传为 runner 的 `--cpus`，未指定时保持单核默认；以标准 systest 日志中的新增用例 PASS 和套件结果判定产品 VFS 与 procfs 验收。EL0 catalog 回归使用 `KERNEL_SELFTEST=1 AARCH64_EL0_TEST=1` 构建，复用有超时和语义判定的 QEMU harness 启动，检查 `aarch64_user_exec`、`aarch64_user_vm` 用例与自测总结果，结束后停止 QEMU。迁移观测另用 `make PROFILE=aarch64-clang test-aarch64 MODE=user-runtime USER_RUNTIME_CASE=migration` 验证。
