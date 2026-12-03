# 用户 VM 3 · x86_64 用户栈迁移设计

2026-12-03 · 基线 `1a39f4b2` · [路线图](../../roadmap.md#p2-进程生命周期与用户-vm-统一) · [用户 VM 1](2026-12-02-user-vm-resident-ownership-design.md) · [生命周期 2](2026-12-02-lifecycle-2-exec-replace-design.md)

## 范围与设计选择

x86_64 的初始 spawn 和 exec 当前将用户栈装成独占的 2 MiB PMD，fork 按整块复制。将栈改为一个受保护的私有 VMA 与 512 个立即提交的 4 KiB 叶子，接入现有 VMA/PTE fork 和 VM 1 驻留释放路径。aarch64 产品栈同步提高到 512 个 4 KiB 页，沿用现有独立驻留记录及 VM 1 释放路径。两边共用产品栈容量、VMA 类型和有界分段写入协议。exec 继续沿用新根准备、切换、退休和引用生命周期。x86_64 VMM 保留其他用途的大页能力。RSS、动态栈增长和 ASLR 策略调整留待各自条目。

采用 eager 全范围提交和分段启动写入。只提交初始参数附近的 demand 方案会把地址空间构造失败转移到首次触页，并改变内核写栈语义。连续暂存整个虚拟栈再分发会在构造时额外占用大块内存。分段写入直接访问未发布根的已拥有叶子，维持原先可访问范围、启动布局和资源交接。

aarch64 产品栈原为 32 KiB，扩容到 2 MiB 后每个新 mm 多提交 504 页，即 2016 KiB 数据页，另有驻留记录及中间表开销。2 MiB 保留 x86_64 现有容量，也容纳其已有的 64 KiB `argv/envp` 字符串约束和运行空间。AArch64 EL0 catalog 等显式传入小栈页数的测试路径维持原页数。日后可以独立调整提交策略。

## 虚拟区间与可见 ABI

- 双架构的产品栈 VMA 都为 `[mm->start_stack, mm->start_stack + 2 MiB)`，测试小栈 VMA 使用实际页数。x86_64 保留原 2 MiB ASLR 步长和窗，aarch64 保留原 4 KiB 步长和窗，并验证最高基址加产品容量仍低于 mmap 窗。两边保留栈下一个 4 KiB 未映射 guard、heap 固定边界及现有 mmap 起点。x86_64 保留 PT_INTERP/TLS 计算，栈上界紧邻的位置可以按既有 TLS 规则合法映射。fork 继承父栈地址，exec 沿各自现行规则重新选址。
- 引入内核 `VMA_STACK`，权限为私有匿名 RW/NX。区间标志必须让普通 fault 提交模式明确为 eager。缺失栈叶子或 guard 访问按现有用户缺页错误处理。现有 `mmap(MAP_FIXED)`、`mprotect`、`munmap` 对栈和 guard 的整体、局部与跨界保护保持原规则。从栈底至最后一字节仍可读写。用户取指仍因 NX 失败。
- `/proc/<pid>/maps` 从显式栈 VMA 输出一行 `rw-p … [stack]`，报告实际区间、零偏移和原地址排序。已有显式栈 VMA 时省去合成行。没有该标志的旧夹具或其他 mm 保留合成栈行。仍在同一个 mm 快照和锁窗口内生成。
- 初始 RSP 对齐、顶部保留 16 B、字符串顺序、`argc`、`argv[]`、`envp[]`、两个 NULL 终止和紧接 envp 的 auxv 保持逐字节兼容。保留 ET_EXEC、静态 PIE 和 PT_INTERP 的 auxv 项和值，包括 `AT_ENTRY`、`AT_BASE`、`AT_PHDR`、`AT_PAGESZ=4096`。保持原寄存器入参、TLS 初始化与 `AT_RANDOM` 的 STRONG-only 及失败结果。保留每串含 NUL 最多 4096 B、合计 64 KiB、最多 128 个字符串及当前容量校验。
- aarch64 继续使用现有 SP_EL0 对齐、512 B 运行余量、argc/argv/envp、auxv 内容、字符串顺序和随机数来源。产品栈使用每串含 NUL 最多 4096 B、字符串合计 64 KiB、最多 128 个的通用参数上限。显式小栈继续取其栈容量给出的更小限制。可接受更长的合法参数/环境是 aarch64 扩容的预期效果。

## 构造、写入与回滚

x86_64 spawn 和 exec 共用栈安装 helper。调用时新 mm/root 独占且从未装入用户 CR3，栈基址已由 ASLR 选定，ELF 和 heap 已构造。第一次栈分配前检查 `[base - 4096, base + 2 MiB)` 内的 VMA、guard 和栈槽。已存在 VMA、有效叶子、stash 或合法大页覆盖返回 `-EEXIST`。不合法范围、损坏上级描述符或已有 supervisor/只读祖先路径返回 `-EINVAL`。checked walker 必须在解引用前处理上层大页和非法表项。准备单一 VMA 节点，然后逐页分配、全页清零并安装用户 RW/NX 叶子。物理页可分散。每次安装成功即把该 PA 移交给暂存栈范围。全部成功后才发布栈 VMA。无额外持久 PA 数组或每页元数据。

spawn 与 exec 将栈 VMA、逐页 PA 和建表 OOM 都报告为 `-ENOMEM`。这是对旧 spawn 整块 PA 分配失败返回 `-1` 的统一，启动业务仍按负值判定失败。冲突保留原有叶子和 VMA。安装失败归还当次未安装 PA。已安装前缀由 helper 按自身范围清槽，再用 VM 1 归还；从未安装的 root 无需活动根刷新。空中间表交外层 root 清理。栈 VMA 提交后，启动帧构造、随机数或发布失败仍由现有未发布 mm 清理撤销栈及其余映像。启动 builder 的 `str_offset` 分配或 STRONG 熵失败继续返回 `-EAGAIN`，新增 writer 发现越界或错误叶子时返回 `-EFAULT`。exec 失败保留原 mm、保存的 CR3、用户寄存器、文件表及旧栈。成功替换和退出按已有摘除、同步和最终 mm 引用顺序清栈。

aarch64 使用原有未发布的 detached root，由现有 checked 4 KiB 安装及驻留记录逐页接管。构造器显式传入 ELF 或 STACK 来源，STACK 仅对应真实构造的页。构造者预检 guard 和栈范围与 ELF/heap 的冲突，准备唯一栈 VMA，在最后一页成功后发布。普通 mmap/fault 策略显式排除 `VMA_STACK`，即使该 VMA 带有 `VMA_ANON`。未映射 PA 仍由调用者归还，已接管记录沿用整幅 image 销毁。产品 spawn 与 exec 都取公共容量。显式小栈沿用参数页数与错误传播，仅调用 load 的 raw catalog 仍使用实际栈顶及原本空的 x0/x1/x2，原有 setup 调用者才构造入口帧。

aarch64 栈页按升序安装。驻留查询可在 VA 高于当前链尾时确定缺失，升序插入及 fork 已排序 child 记录走链尾追加。中间插入保留现有有序查找。以生产链的访问计数验证这两个升序阶段随页数线性增长，并覆盖中间插入、删除最后一项以及 fork 失败回滚后链首尾正确。

两架构各保留已有入口帧布局算法，写入统一经有界栈 writer。公共循环校验 `[base, end)`，按页查询物理地址，使用对应 direct-map alias 写入当前页余量。x86_64 对每个写入页检查栈 VMA、独占有效 4 KiB 叶子和祖先的有效用户 RW/NX；aarch64 通过受管 root 的 checked query 校验同一私有栈 VMA 下的 RW/NX 叶子，其新 mm 独占且从未参与 fork。字符串、参数表和 auxv 都走分段写入。预清零保留对齐空隙；已有显式填充照旧。取消 aarch64 额外的全窗 scratch 和 PA 数组，直接从新页表查询，启动 SP/argv/envp 仅在构造成功后发布。超界或叶子不符返回 `-EFAULT` 并销毁未发布映像。x86_64 的 auxv 内核探针可用线性测试缓冲适配同一布局算法。

## fork、内核写栈与回收

栈随普通 VMA 元数据复制。有效私有 RW 4 KiB 叶子走现有首次 COW 0→2 和父页降权。已有 COW 叶子只给 child 加一份引用。任一阶段或发布失败按现有日志恢复父 PTE、内容和引用，撤回子根。即使栈页曾含启动参数或该页从未被用户访问，也遵守一样的 eager 所有权与 COW 规则。

用户写 fault 使用现有 COW 私有化。内核向栈写结果或交付信号走现有 uaccess 的写授权、跨页和 COW 预备流程。栈 VMA 为逻辑可写，fork 后硬件只读仍可被合法准备。x86_64 信号继续先写 restorer 再写 frame。第二次 copy 失败时待处理信号及用户寄存器仍待原路径重试，已成功写入的 restorer 只留在当前 mm，peer 的页和字节保持原值。aarch64 沿用单次 frame 写入与 x30 restorer。根撤销同步之后按 VM 1 归还独占页或 COW 引用，原 PA 只由最后持有者释放。退出、exec 和失败回滚均使用相同 VMA 与 root 清理。保留真正大页兼容用例，以区分物理分配粒度与 PMM 可能进行的 2 MiB subpage pool 补充。

## 验收

- 宿主生产链接或内核自测核对完整 512 个 present、4 KiB、user RW/NX 的叶子、一个栈 VMA、缺失 guard 和只显示一条 `[stack]`。抽样独占 PA 分散，向页边界两侧写入，验证真实目标字节、用户 VA 指针、上下界、对齐和未写区零值。包括接近字符串总容量上限的参数、环境、PIE 与解释器 auxv。
- 注入 VMA、第一/中间/最后一个数据页、中间页表及栈就绪后的启动帧失败。每次核对未安装 PA 与已安装前缀各归还一次，新根及原有映像叶子由正确的持有者清理。另用 guard 已映射、坏上级和 supervisor/只读祖先夹具验证失败无改写。真实 spawn/exec 入口证明无半发布进程，失败 exec 的旧栈仍可用。
- fork 夹具和 QEMU 在 child 可调度前观察栈首尾为 4 KiB COW、父子起点相同且初始共享 PA，随后观察用户写和首次由内核写出的隔离。覆盖尚未提交 child 的 fork 资源失败、已降权后的发布失败和多页 COW 写准备 OOM。用旧根/叶子和 PA 的局部观察证明确认 exec 旧根退休、exit/reap 后引用净回归。生产栈 fork 观察要求专用 2 MiB 数据副本数为零，真实大页兼容夹具继续覆盖借用和整块复制。
- 双架构产品 syscall E2E 验证 2 MiB 实际栈范围、guard、端点、`argv/envp/auxv`、fork 私有写、exec 和退出。以接近 64 KiB 的合法字符串验证 aarch64 产品扩容并核对逐页内容。验证 aarch64 catalog 小栈实际边界、中段安装失败回滚，以及构造无按栈大小申请的 scratch。x86_64 另验 ASLR、NX、保护 syscall、跨两张 fork 后 COW 栈页的真实信号 frame 与 sigreturn，核对 peer 隔离。保留现有 PT_INTERP 和栈金丝雀用例。宿主套件和内核自测独立运行。

### 夹具证据

aarch64 产品栈由 32 KiB（8 个 4 KiB 页）提到 2 MiB（512 页），每个新 mm 多提交 504 个数据页，即 2016 KiB；驻留记录与中间页表开销另计。`hosttests/cases/test_aarch64_user_image_stack.c` 把两端都钉住：`test_raw_single_page_stack_load` 走显式小栈，`test_product_stack_capacity_at_window_end` 断言 `count_source(mm, USER_VM_PAGE_STACK) == PRODUCT_PAGES`（512）、512 个 present 的私有 RW/NX 叶子、`base - PAGE_BYTES` 仍未映射、唯一 `VMA_STACK` 覆盖 `[base, base + 2 MiB)`，并让最高 ASLR 基址跨 L2 表边界。

构造不再申请整栈 scratch 的证据在同一文件的 `test_product_stack_entry_frame_payload`：它先记下 `aarch64_user_image_setup_stack` 之前的 `user_vm_test_kmallocs()`，调用后断言计数不变，并断言整轮最大的 kmalloc 请求小于 1024 B。启动帧的字符串、参数表、AT_RANDOM 与 auxv 全部经有界逐页 writer 直接写入已安装叶子，因此不存在按栈大小申请的缓冲或 PA 数组。
