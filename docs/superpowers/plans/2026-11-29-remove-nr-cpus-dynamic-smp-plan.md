# 消除 `NR_CPUS` 宏与动态多核支持实施计划（v7）

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 彻底消除编译期容量宏 `NR_CPUS`，将 OS01 从静态 8 核上限重构为基于固件拓扑的启动期动态定长与 `cpumask_t` 位图架构，支持 x86_64 与 AArch64（GICv3）在 65 核及以上规模下的完整调度、IPI、TLB shootdown、用户态运行与 `/proc/stat` 输出。

**Architecture:** 分五个阶段（P1–P5）推进：P1–P3 在维持 `NR_CPUS=8` 门禁下完成 `cpumask_t` 全链路抽象、拓扑两遍解析、`percpu_data` 动态化、子系统数组收口、AArch64 `vmm_gate` 早期槽迁移及 `/proc/stat` 动态缓冲；P4 解除 x86_64 GDT/TSS 与 AArch64 `secondary_entry.S` / GICv3 控制器硬限制，迁移全部高核数消费者（含用户态选核）与探针后再放开高核数门禁，完成 65 核双架构端到端验收；P5 移除 `NR_CPUS` 定义并反转静态审计。

**Tech Stack:** C11 (freestanding kernel), x86_64 & AArch64 assembly, Clang/LLVM, GNU Make (`hosttests`, `test-harness`, `test-qemu`, `test-aarch64`), Python 3 (`arch10_capacity_audit.py`, QEMU runners).

**Spec:** [2026-11-29-remove-nr-cpus-dynamic-smp-design.md](../specs/2026-11-29-remove-nr-cpus-dynamic-smp-design.md)

## Global Constraints

- P1–P3 及 P4 前半段维持 `NR_CPUS` (8) 启动门禁；只有 Task 12 完成全部引导、GICv3、检查点与高核数消费者/探针后才放开 `num_cpus > 8`。
- `task_struct.allowed_cpus` 采用独立指针模型（`cpumask_t` = `{ uint64_t *bits; }`），不改变 `sizeof(task_t)`；发布后指针与内容保持只读，最终由 wait/reap 或 self-reap 路径释放。
- 禁止业务代码对 CPU 集合直接执行 `1ULL << cpu` 或 `(1ULL << num_cpus) - 1`；所有掩码操作走 `cpumask_*` 接口。
- 修改 `percpu_t` 布局与 `PERCPU_DATA_SIZE` 后必须执行 `make clean` 再全量重编，且保持 `ipi_ready` 与 `tlb_ack_gen` 在 `percpu_t` 尾部最后 8 字节。
- 新增宿主测试须在 `hosttests/cases/test_<name>.c` 编写 `@os01-test` 元数据并运行 `make regen-test-catalog`，禁止手写 `register_host_test` / `TEST_BINS`。
- 内核运行日志使用 `log_err` / `log_warn` / `log_info` / `log_debug` 或 `debug_<channel>()`，不使用 `serial_printk` / `color_printk`。
- `make OS01_SYSTEST=1 test-syscall` 与 `make KERNEL_SELFTEST=1 test-kernel-selftest` 必须分开运行，不得同时设置两个宏。

## Review Focus

- `num_cpus == 64` 与 `num_cpus == 65` 时 `cpumask_set_all()` / `cpumask_next()` / `smp_boot_run()` 是否无移位 UB 且高位（bit 64）准确置位与遍历。
- `tlb_shootdown()` 在动态缓冲初始化前（如 x86 KASAN shadow 早期安装）调用时，是否仅执行本地失效且不解引用未分配的 `tlb_sd_target_mask` / `tlb_sd_target_gen`。
- x86_64 MADT 中 BSP LAPIC ID 不在第一条、或包含仅 `Online Capable` / 重复 APIC ID / `apic_id >= 0xFF` 条目时，是否准确固定 BSP=CPU 0 或 fail-closed 拒绝。
- AArch64 `vmm_gate` 在 DTB 解析前发布 M1 根后，经 `aarch64_pt_registry_init(num_cpus)` 扩容迁移，M1 根是否仍可被 `aarch64_pt_root_is_published()` 查到。
- AArch64 GICv2 下传入 `num_cpus > 8` 时是否在启动 AP 前 fail-closed 拒绝，而在 GICv3 下支持至 65+ 核且拒绝 Aff0 >= 16 的别名拓扑。

---

### Task 1 (P1): `cpumask_t` 位图抽象与宿主单元测试

**Files:**
- Create: `kernel/include/lib/cpumask.h`
- Create: `kernel/lib/cpumask.c`
- Modify: `kernel/Makefile` (将 `lib/cpumask.c` 加入 x86_64 源码收集及 aarch64 架构中立白名单)
- Test: `hosttests/cases/test_cpumask.c` (运行 `make regen-test-catalog`)

**Interfaces:**
- Consumes: `num_cpus` (`<percpu/percpu.h>`), `kmalloc`/`kzalloc`/`kfree`
- Produces:
  - `typedef struct cpumask { uint64_t *bits; } cpumask_t;`
  - `size_t cpumask_word_count_n(uint32_t ncpus);` / `size_t cpumask_word_count(void);`
  - `int cpumask_alloc_n(cpumask_t *m, uint32_t ncpus);` / `int cpumask_alloc(cpumask_t *m);` / `void cpumask_free(cpumask_t *m);`
  - `void cpumask_zero(cpumask_t *m);` / `void cpumask_set_all(cpumask_t *m);` / `void cpumask_copy(cpumask_t *dst, const cpumask_t *src);` / `bool cpumask_equal(const cpumask_t *a, const cpumask_t *b);`
  - `void cpumask_set(uint32_t cpu, cpumask_t *m);` / `void cpumask_clear(uint32_t cpu, cpumask_t *m);` / `bool cpumask_test(uint32_t cpu, const cpumask_t *m);`
  - `uint32_t cpumask_first(const cpumask_t *m);` / `uint32_t cpumask_next(uint32_t cpu, const cpumask_t *m);` / `bool cpumask_empty(const cpumask_t *m);`
  - `for_each_cpu(cpu, mask)`

- [ ] **Step 1: 编写失败的 `cpumask` 宿主测试 `hosttests/cases/test_cpumask.c`**
  - 包含 `@os01-test` 元数据，覆盖：`ncpus = 1, 8, 64, 65, 128` 下的 `cpumask_set_all()`（校验第 63/64/127 位及尾字高位清零）、`cpumask_set/clear/test/equal`、`cpumask_first/next` 遍历、`cpumask_empty` 及乘法溢出/零核边界。
- [ ] **Step 2: 更新测试目录并运行确认失败**
  - Run: `make regen-test-catalog && make test-host`
  - Expected: 编译失败（`<lib/cpumask.h>` 不存在）。
- [ ] **Step 3: 实现 `kernel/include/lib/cpumask.h`、`kernel/lib/cpumask.c` 并注册到 `kernel/Makefile`**
  - 使用 `size_t` 计算字数与字节数并检查乘法溢出；所有单比特操作以 `num_cpus`（或传入的 `ncpus`）为上界防越界。
- [ ] **Step 4: 运行宿主测试验证通过**
  - Run: `make test-host`
  - Expected: `test_cpumask` 及既有宿主测试全部 PASS。
- [ ] **Step 5: Commit**

---

### Task 2 (P1): `task_struct.allowed_cpus` 与 `arch_smp_boot_status.online_mask` 全链路同提交迁移

> **原子提交约束**：`task_struct.allowed_cpus` 与 `arch_smp_boot_status.online_mask` 的类型变更、所有受影响的调度/创建/检查点调用端（含 `sched/boot.c`、`aarch64/cpu/ap_sched.c`、`aarch64/memory/uaccess.c`、`x86_64/sched/exec.c`）、双架构 `smp.c`、`core/smp.c`、BSP 启动挂接点以及 `hosttests/mock/` 必须在本次提交中一并完成，并在 Step 4 验证双架构内核编译通过。

**Files:**
- Modify: `kernel/include/sched/task.h`, `kernel/sched/core.c`, `kernel/sched/boot.c:58`, `kernel/sched/balance.c`, `kernel/sched/kthread.c`, `kernel/include/sched/internal.h`, `kernel/include/arch/sched.h`
- Modify: `kernel/arch/x86_64/sched/exec.c`, `kernel/arch/x86_64/sched/fork.c`, `kernel/arch/x86_64/cpu/sched_notify.c`, `kernel/arch/x86_64/smp/boot.c`, `kernel/arch/x86_64/smp/smp.c`
- Modify: `kernel/sched/fair.c`, `kernel/arch/aarch64/cpu/task_arch.c`, `kernel/arch/aarch64/cpu/user_task.c`、`kernel/arch/aarch64/sched/exec.c` 及 AArch64 用户选核声明/实现， `kernel/arch/aarch64/cpu/sched_notify.c`, `kernel/arch/aarch64/cpu/ap_sched.c:75`, `kernel/arch/aarch64/memory/uaccess.c:109`, `kernel/arch/aarch64/boot/main.c`, `kernel/arch/aarch64/smp/smp.c`
- Modify: `kernel/include/arch/smp.h`, `kernel/core/smp.c`
- Modify: `hosttests/mock/` 相关 SMP/调度运行时 mock 与直接读写 `allowed_cpus` 的 `kernel/selftest/` 用例。需要输出 CPU 集合的 runner 同步消费迁移后的证据。
- Test: `hosttests/cases/test_sched_cpumask.c`，同步迁移 `test_kthread_ctor.c` 及 x86 spawn、AArch64 picker、switch-complete 相关的既有宿主夹具。

**Interfaces:**
- Consumes: Task 1 `<lib/cpumask.h>`
- Produces:
  - `task_struct.allowed_cpus` (`cpumask_t`)
  - `int sched_init_bsp_cpumask(uint32_t ncpus);`
  - `unsigned sched_pick_cpu_mask(const cpumask_t *allowed);`
  - `struct arch_smp_boot_status` (`cpumask_t online_mask`)

- [ ] **Step 1: 编写失败的调度/SMP 掩码宿主测试 `hosttests/cases/test_sched_cpumask.c`**
  - 断言 `sizeof(task_t)` 不受大核数影响；测试 BSP 早期静态单字掩码、`sched_init_bsp_cpumask(65)` 切换、任务创建 `cpumask_alloc` 失败 `-ENOMEM` 回滚、`sched_free_reaped_task()` 释放、`sched_pick_cpu_mask()` 在 CPU 64 上的选核，以及 `core/smp.c` 使用 `cpumask_equal()` 校验 `arch_smp_boot_status.online_mask`。
- [ ] **Step 2: 运行测试确认失败**
  - Run: `make regen-test-catalog && make test-host`
  - Expected: FAIL。
- [ ] **Step 3: 同步迁移 `allowed_cpus`、`sched_pick_cpu_mask`、`arch_smp_boot_status.online_mask` 及全部调用点与启动挂接**
  - BSP idle 使用静态 CPU 0 后备位。两个架构的 per-CPU 启动入口在候选核数获准后、首次发布前调用 `sched_init_bsp_cpumask(ncpus)` 一次，将 CPU 0 写入全宽存储。移除 `sched_boot_publish_idle()` 对 affinity 的重写，AArch64 产品路径重复发布 idle 时保留该只读掩码。夹具验证二次发布的掩码指针及内容均未改变。
  - `kernel/arch/aarch64/cpu/ap_sched.c:75` 使用 `cpumask_alloc` 与 `cpumask_set(cpu, &idle->allowed_cpus)`。本任务仍按现有标量接口读取 accepted 集合，Task 3 同步切换为 `cpumask_test()`。
  - `kernel/arch/aarch64/memory/uaccess.c:109` 改用 `cpumask_test(cpu->cpu_id, &t->allowed_cpus)`；`kernel/arch/x86_64/sched/exec.c:387` 改用 `cpumask_t` 全核掩码传入 `sched_pick_cpu_mask()`。
  - `sched_alloc_and_publish_task()` 接收借用的只读全宽 affinity，拷贝到新任务独占的存储再发布。AArch64 exec、用户任务的 fork/spawn 和内核线程创建及其夹具随接口同提交迁移。将 `aarch64_user_pick_cpu()` 的输出类型一并切换，保留阶段容量检查至 Task 7。明确临时掩码由调用者所有并清理，失败不会发布部分初始化的任务。
  - 普通退出由 `sched_free_reaped_task()` 释放掩码，自回收任务则在 `task_switch_complete()` 调用 `task_finish_switch()` 前捕获位图存储，只有取得 self-reap 责任时才释放。既有 wait/reap 和 self-reap 夹具分别断言只释放一次，且切换完成后无需再次访问旧任务。创建回滚释放已分配的掩码。
  - `kernel/core/smp.c:115-122`、`x86_64/smp/smp.c`、`aarch64/smp/smp.c` 同步使用预分配 `cpumask_t` 与 `cpumask_equal()`。
- [ ] **Step 4: 验证宿主测试与双架构内核构建通过**
  - Run: `make test-host && make PROFILE=x86_64-clang image && make PROFILE=aarch64-clang aarch64-uefi-kernel`
  - Run: `make PROFILE=x86_64-clang KERNEL_SELFTEST=1 test-kernel-selftest && make PROFILE=aarch64-clang test-aarch64 MODE=smp`。同步构建直接使用本任务改动接口的 AArch64 专项变体。
  - Expected: 宿主测试 PASS，双架构内核编译零报错。
- [ ] **Step 5: Commit**

---

### Task 3 (P1): PSCI 启动结果（含显式拓扑视图与冻结 ACK 集合）、`ipi_broadcast()` 与 `tlb_shootdown()` 贯通

**Files:**
- Modify: `kernel/include/arch/aarch64/smp_boot_core.h`, `kernel/arch/aarch64/smp/smp_boot_core.c`, `kernel/arch/aarch64/smp/smp.c:133,305`, `kernel/arch/aarch64/cpu/ap_sched.c`
- Modify: `kernel/include/arch/aarch64/smp.h`, `kernel/include/arch/aarch64/ipi.h`, `kernel/include/intr/ipi.h`, `kernel/arch/x86_64/intr/apic/ipi.c`, `kernel/arch/aarch64/intr/ipi.c`, `kernel/arch/aarch64/intr/gic_driver.c`
- Modify: `kernel/arch/aarch64/cpu/sched_tick.c`、`sched_notify.c` 及直接调用这两个变更接口的内核自测、宿主头和 mock。同步更新 `qemutests/test_aarch64_ap_boot_contract.py` 的接口与发布顺序断言，以及 `qemutests/aarch64_smp_test.py` 的嵌入式 PSCI 宿主夹具、链接和 no-ACK 构建控制检查。
- Modify: `kernel/include/memory/tlb.h`, `kernel/memory/tlb.c`
- Modify: `kernel/arch/x86_64/smp/boot.c` & `kernel/arch/aarch64/boot/main.c`（在候选核数获准后、首次 `ipi_ready` 发布前调用 `tlb_shootdown_init(ncpus)`）
- Test: `hosttests/cases/test_tlb_shootdown_cpumask.c` & 更新 `hosttests/mock/`

**Interfaces:**
- Consumes: Task 1 `<lib/cpumask.h>`, Task 2 `struct arch_smp_boot_status`
- Produces:
  - `void ipi_broadcast(uint32_t vector, const cpumask_t *target_mask);`
  - `int tlb_shootdown_init(uint32_t ncpus);`
  - `const cpumask_t *aarch64_smp_accepted_mask(void);`（独立冻结快照 + release/acquire 发布，按位复制而非结构体浅拷贝）
  - `struct smp_boot_result`（使用 `cpumask_t online_mask` 及动态 `psci_rc`/`failure` 指针）与接受显式长度拓扑视图的 `smp_boot_run()`

- [ ] **Step 1: 编写失败的宿主测试 `hosttests/cases/test_tlb_shootdown_cpumask.c`**
  - 验证：1) `tlb_shootdown_init()` 调用前执行 `tlb_shootdown()` 仅做本地失效且不访问未分配掩码；2) `ncpus = 65` 时 `smp_boot_run()`（传入 65 核显式长度拓扑视图）设置 CPU 64 ACK 不溢出、冻结 `accepted` 集合通过 `cpumask_copy` 发布且 `aarch64_smp_accepted_mask()` 可 acquire 读出 bit 64；3) `tlb_shootdown()` 选中 CPU 64 并等待同一快照中的 `tlb_ack_gen`。
- [ ] **Step 2: 运行测试确认失败**
  - Run: `make regen-test-catalog && make test-host`
  - Expected: FAIL。
- [ ] **Step 3: 迁移 `smp_boot_core.c`、冻结 ACK 快照（`smp.c` & `ap_sched.c`）、`ipi_broadcast()` 与 `tlb.c`**
  - `smp_boot_core.c` 接受显式长度拓扑视图（8 核门禁留在生产入口 `aarch64/smp/smp.c`）。
  - `aarch64/smp/smp.c` 为 `boot_result`、`arch_smp_boot_status` 与冻结 `accepted` 集合分别预分配独立存储，`cpumask_copy` 复制内容后 release 发布 `accepted` 集合；同步更新 `aarch64_smp_accepted_mask()` 的声明及 AP prepare/release/gate、sched tick 与自测读者。
  - P1–P3 期间 AArch64 `ipi_broadcast()` 仍通过现有至多 8 位的 `gic_send_sgi()` 按 GIC 版本分派。远程唤醒/AP work 用无动态分配的逻辑 CPU 单目标接口，保留写入屏障及 IPI-ready 校验。确保双架构广播调用点和直接调用的自测一起迁移。
  - `tlb.c` 使用预分配的 `tlb_sd_target_mask` 与 `tlb_sd_target_gen[]`。动态缓冲就绪前只执行本地失效并维护本核 ACK 代数。
- [ ] **Step 4: 验证宿主测试与双架构内核构建通过**
  - Run: `make test-host && make PROFILE=x86_64-clang image && make PROFILE=aarch64-clang aarch64-uefi-kernel`
  - Run: `make PROFILE=x86_64-clang KERNEL_SELFTEST=1 test-kernel-selftest && make PROFILE=aarch64-clang test-aarch64 MODE=smp`。同步构建直接使用本任务改动接口的 AArch64 专项变体。
  - Run: `make test-harness` 与 `python3 qemutests/aarch64_smp_test.py --host-only`。迁移嵌入式 C 夹具后保留拒绝、部分 ACK 和超时案例，把废弃的 no-ACK Make alias 换成 `test-aarch64 MODE=no-ack`，继续验证正负参数和只使用已有镜像的行为。
  - Expected: PASS。
- [ ] **Step 5: Commit**

---

### Task 4 (P2): x86_64 MADT 两遍解析、可寻址性与 BSP=CPU 0 固定

**Files:**
- Modify: `kernel/include/intr/apic.h` (移除 `MAX_LAPICS == NR_CPUS` 截断，改为动态指针；独立 `MAX_LAPIC_NMIS` 容量)
- Modify: `kernel/arch/x86_64/intr/apic/acpi.c`
- Modify: `kernel/arch/x86_64/intr/apic/lapic.c` (MMIO 前检查 `IA32_APIC_BASE` x2APIC 模式位)
- Modify: `kernel/arch/x86_64/smp/boot.c` (按 BSP 硬件 LAPIC ID 强制固定为逻辑 CPU 0)
- Test: `hosttests/cases/test_x86_madt_parse.c`

**Interfaces:**
- Produces: `bool madt_lapic_bootable(uint32_t flags);`, 动态 `apic_info.lapics` 与 `apic_info.nmis`, BSP=CPU 0 重排规则

- [ ] **Step 1: 编写失败的 MADT 解析宿主测试 `hosttests/cases/test_x86_madt_parse.c`**
  - 覆盖：BSP LAPIC ID 在第 3 条而非第 1 条、含仅 `Online Capable` 条目（被跳过）、含重复 APIC ID（fail-closed）、含 `apic_id == 0xFF` 或 x2APIC `>= 0xFF`（fail-closed）、含高位 CPU 专属 NMI 项、以及 `IA32_APIC_BASE` x2APIC 位已置位时报错。
- [ ] **Step 2: 运行测试确认失败**
  - Run: `make regen-test-catalog && make test-host`
  - Expected: FAIL。
- [ ] **Step 3: 实现两遍解析、统一资格谓词、NMI 独立容量与 BSP=CPU 0 绑定**
  - 按完整 ACPI UID 匹配每核 NMI，保留 wildcard 项。BSP 检测已有 x2APIC 模式时，在任何 LAPIC MMIO 前由 `apic_init()` 向启动框架传播负错误。AP 在自身首次 LAPIC MMIO 前也执行模式检查；覆盖 BSP/AP 拒绝与 NMI UID/wildcard 保留。
  - 解析保留完整候选集合。由 x86 `smp/boot.c` 在访问原静态 per-CPU 表前拒绝超过 8 核的候选。测试覆盖 9 核候选拒绝及计数保持完整。
- [ ] **Step 4: 验证宿主测试通过**
  - Run: `make test-host`
  - Expected: PASS。
- [ ] **Step 5: Commit**

---

### Task 5 (P2): AArch64 DTB 两遍解析与 UEFI ACPI 多页拓扑交接

**Files:**
- Modify: `kernel/include/arch/aarch64/dtb.h`, `kernel/arch/aarch64/platform/dtb.c` (及 `dtb_parse.c`)
- Modify: `kernel/arch/aarch64/platform/acpi_parse.c` (共享 ACPI 解析器)
- Modify: `boot/uefi/arch/aarch64/acpi_early.c`、`boot.c`、`loader.h` 及 `kernel/include/arch/aarch64/acpi.h`（多页 RSDP/XSDT/MADT 分配、MMIO 重叠检查、PMM 预留与缓存清理，移除 `AARCH64_ACPI_MAX_CPUS` 与单页上限）
- Test: `hosttests/cases/test_aarch64_topology_parse.c`

**Interfaces:**
- Produces: 动态分配的 `topology->mpidr` 表（BSP 在索引 0，全量 MPIDR 唯一性校验）

- [ ] **Step 1: 编写失败的 AArch64 DTB/ACPI 拓扑宿主测试 `hosttests/cases/test_aarch64_topology_parse.c`**
  - 包含 65 个 GICC 条目的 MADT 夹具，覆盖：UEFI 多页打包、内核重新解析 `cpu_count == 65`、重复 MPIDR 拒绝、BSP 位于索引 0，以及**通过实际无 DTB 的 ACPI 平台入口验证拓扑、PSCI 与 GIC 发现**。
- [ ] **Step 2: 运行测试确认失败**
  - Run: `make regen-test-catalog && make test-host`
  - Expected: FAIL。
- [ ] **Step 3: 实现 DTB 两遍扫描、UEFI 多页 ACPI 打包与共享 `acpi_parse.c` 改造**
  - 完整候选拓扑由解析器交给启动门禁。在阶段上限仍为 8 时，生产入口在分配/索引固定 per-CPU 或引导槽前明确拒绝超容量。65 核解析夹具验证完整候选结果，独立测试小核数真实 ACPI 入口及超限拒绝。
  - 保留 `AARCH64_BOOT_MAX_CPUS` 与现有静态审计规则，供旧 GIC 桥接和探针继续使用。DTB/ACPI 解析器从本任务起使用显式容量。直到 Task 12 的最后一个读者迁移时才删除该别名并同步更新审计。
- [ ] **Step 4: 验证宿主测试、UEFI 镜像构建与审计**
  - Run: `make test-host && make PROFILE=aarch64-clang aarch64-uefi && make test-arch10-capacity-audit`
  - Run: `python3 -m unittest qemutests.test_arch10_capacity_audit`
  - Expected: PASS。
- [ ] **Step 5: Commit**

---

### Task 6 (P2): `percpu_data` 动态化、BSP 早期槽与 AP 基址交接同步迁移（阶段门禁仍为 8 核）

> **同步交接约束**：将 `percpu_data` 从静态数组改为 `percpu_t *percpu_data` 后，必须同步更新 `kernel/kasan/kasan_boot.c:55`（提前安装 `bsp_boot_percpu`）与 `kernel/arch/aarch64/boot/secondary_entry.S:96`（在 MMU 开启后解引用指针变量值而非取指针变量自身地址），并在本 Task 显式运行 KASAN 冒烟。

**Files:**
- Modify: `kernel/include/percpu/percpu.h`, `kernel/percpu/percpu.c`
- Modify: `kernel/kasan/kasan_boot.c:55` (调用 `percpu_init_bsp_early()` 并安装 GS)；双架构 `intr/unwind.c` 在指针切换时同步改用实际分配范围。
- Modify: `kernel/arch/x86_64/smp/boot.c`
- Modify: `kernel/arch/aarch64/head.S`, `kernel/arch/aarch64/boot/main.c`, `kernel/arch/aarch64/boot/secondary_entry.S:96`, `kernel/arch/aarch64/smp/smp.c`
- Test: `hosttests/cases/test_percpu_dynamic.c`

**Interfaces:**
- Produces:
  - `extern percpu_t *percpu_data;`
  - `void percpu_init_bsp_early(void);`
  - `int percpu_alloc_table(uint32_t discovered_cpus);`

- [ ] **Step 1: 编写失败的宿主测试 `hosttests/cases/test_percpu_dynamic.c`**
  - 验证 BSP 早期 `this_cpu()` 指向静态 `bsp_boot_percpu`，`percpu_alloc_table(n)` 后迁移早期 `tlb_ack_gen` 并重建 `self` 与运行队列，切换后 `this_cpu() == &percpu_data[0]`。
- [ ] **Step 2: 运行测试确认失败**
  - Run: `make regen-test-catalog && make test-host`
  - Expected: FAIL。
- [ ] **Step 3: 实现 `bsp_boot_percpu`、`percpu_alloc_table()`、`kasan_boot.c` 早期安装与 `secondary_entry.S` 指针解引用交接**
  - 保持 x86 KASAN 的早期初始化调用链无插桩，普通 x86 启动也在进入内存阶段前安装 BSP 基址。AArch64 BSP 同步更新 `head.S` 的基址加载。异常路径以基址及其配套的实际分配范围做边界检查，早期单槽容量为 1。验证早期槽和低核数正式表的末端地址被拒绝。
  - `secondary_entry.S` 在 MMU 开启后从 `percpu_data` 加载指针值（`ldr x7, =percpu_data; ldr x7, [x7]`）并按 `x19 * PERCPU_DATA_SIZE` 计算 `TPIDR_EL1`。
- [ ] **Step 4: 验证宿主、双架构 8 核以下 QEMU 冒烟与 x86 KASAN 早期启动**
  - Run: `make clean && make PROFILE=aarch64-clang clean && make test-host && make PROFILE=x86_64-clang test-qemu SUITE=phase-0 && make PROFILE=aarch64-clang test-aarch64 MODE=smp`
  - Run: `make PROFILE=x86_64-clang KERNEL_KASAN=1 image`，再运行 `make PROFILE=x86_64-clang KERNEL_KASAN=1 test-qemu SUITE=phase-0 "TEST_QEMU_IMG_phase-0=$PWD/build/x86_64-clang/image/san-kasan/disk.img"`。
  - 核对 runner 的镜像路径包含 `san-kasan`，来宾串口出现 `kasan: real shadow installed` 并到达 shell。早期本地失效及未使用远程掩码由 Task 3 的时序夹具验证。
  - Expected: 全部 PASS。
- [ ] **Step 5: Commit**

---

### Task 7 (P3): 通用子系统收口、AArch64 页表根迁移与双架构高位运行期消费者

**Files:**
- Modify: `kernel/include/percpu/percpu.h` (更新 `PERCPU_DATA_SIZE` 与 `_Static_assert`)
- Modify: `kernel/include/sched/task.h`, `kernel/memory/slab.c`, `kernel/sched/accounting.c`, `kernel/sched/balance.c` (每核预分配候选缓冲并防重入), `kernel/arch/thermal.c`, `kernel/net/sys_arch.c`, `kernel/arch/x86_64/intr/unwind.c`, `kernel/arch/aarch64/intr/unwind.c`
- Modify: `kernel/include/arch/aarch64/vmm_gate.h`, `kernel/arch/aarch64/memory/vmm_gate.c`, `kernel/arch/aarch64/boot/main.c`，同时迁移 `ipi_ready_publish_and_count()`、`aarch64_user_mm_runtime_check()` 和 `aarch64_user_pick_cpu()`。
- Modify: `kernel/include/arch/aarch64/ap_work.h` 与 `kernel/arch/aarch64/smp/ap_work.c`，在启动 AP 前按获准核数准备工作槽及 `last_consumed_seq`，验证 BSP/AP 阶段的重复消费和高位目标。
- Modify: AArch64 `cpu/sched_tick.c`、`cpu/sched_notify.c`、`cpu/user_task.c`、`sched/exec.c`、`memory/uaccess.c`、`memory/user_vm.c`，以及 x86_64 `sched/exec.c`。以获准运行时容量检查用户创建和访问、地址空间切换与修改、IPI 目标及就绪发布，保留各条路径当前的在线、IPI-ready 和 scheduler-ready 契约。生产启动门禁仍为 8 核。
- Test: `hosttests/cases/test_vmm_gate_migration.c`，同步迁移 `test_smp_starting_gate.c` 及其 mock 的选核输出缓冲。另覆盖 x86 正常用户创建和 AArch64 高位运行期消费者的宿主夹具。

**Interfaces:**
- Produces: `int aarch64_pt_registry_init(uint32_t ncpus);`

- [ ] **Step 1: 编写失败的 `vmm_gate` 迁移宿主测试 `hosttests/cases/test_vmm_gate_migration.c`**
  - 模拟 `arch_boot_direct_map_init()` 在 `num_cpus` 发布前登记 M1 根，随后调用 `aarch64_pt_registry_init(65)` 扩容至 `138` 槽，断言 M1 根仍可查询。在 65 核夹具验证 CPU 64 的 IPI-ready 发布、用户内存准入、选核和远程通知，以及 x86 正常创建路径对已就绪 CPU 64 的准入。
- [ ] **Step 2: 运行测试确认失败**
  - Run: `make regen-test-catalog && make test-host`
  - Expected: FAIL。
- [ ] **Step 3: 实现早期页表根注册迁移和按核数收口，迁移双架构高位运行期消费者**
- [ ] **Step 4: 验证宿主、syscall E2E 与内核自测**
  - Run: `make clean && make PROFILE=aarch64-clang clean && make test-host && make OS01_SYSTEST=1 test-syscall && make KERNEL_SELFTEST=1 test-kernel-selftest && make PROFILE=aarch64-clang test-aarch64 MODE=smp`
  - Expected: 全部 PASS。
- [ ] **Step 5: Commit**

---

### Task 8 (P3): `/proc/stat` 柔性数组与动态文本输出缓冲

**Files:**
- Modify: `kernel/include/fs/procfs_fmt.h` (`struct procfs_stat_snap` 改柔性数组 `cpu[]`，定义 `PROCFS_STAT_HDR_CAP` / `PROCFS_STAT_LINE_CAP`)
- Modify: `kernel/fs/procfs_snap.c:150`, `kernel/fs/procfs_fmt.c:112`
- Test: `hosttests/cases/test_procfs_stat_dynamic.c`，同提交更新 `hosttests/cases/test_monitor_procfs.c` 的现有快照夹具和容量断言。

**Interfaces:**
- Consumes: `num_cpus`
- Produces: 支持任意 `num_cpus` 的公开快照入口与 `procfs_fmt_stat()`

- [ ] **Step 1: 编写失败的 `/proc/stat` 宿主测试 `hosttests/cases/test_procfs_stat_dynamic.c`**
  - 在本测试文件内自带 65 核账本夹具（不依赖 Task 13 的全局 `mock_set_num_cpus`），通过 `procfs` 公开快照接口构造并读取 `/proc/stat`，同时单独测试 `procfs_fmt_stat()` 缓冲边界（传 `ncpu = 65` 与足够/不足缓冲）。
- [ ] **Step 2: 运行测试确认失败**
  - Run: `make regen-test-catalog && make test-host`
  - Expected: 公开快照路径缺失 `cpu64:` 记录（仅采集 8 槽），且 `procfs_fmt_stat(ncpu=65)` 返回 `-EINVAL`（`> NR_CPUS`）或 `-EOVERFLOW`。
- [ ] **Step 3: 改造 `procfs_stat_snap` 为柔性数组，按核数分配采样槽与文本缓冲**
  - 检查 `PROCFS_STAT_HDR_CAP + num_cpus * PROCFS_STAT_LINE_CAP` 尺寸，移除 formatter 的旧核数上界。现有 monitor 测试改用带实存尾部槽的 fixture，将旧的超 8 核拒绝断言换成容量及缓冲边界断言。
- [ ] **Step 4: 验证宿主测试通过**
  - Run: `make test-host`
  - Expected: 65 核快照完整输出 `cpu0:` .. `cpu64:`，无 `-EOVERFLOW`，PASS。
- [ ] **Step 5: Commit**

---

### Task 9 (P4): x86_64 AP 独立 Per-CPU GDT + 动态 TSS + 独立 IST 栈（门禁仍保持）

**Files:**
- Modify: `kernel/include/arch/x86_64/tss.h`, `kernel/arch/x86_64/head.S`
- Modify: `kernel/arch/x86_64/smp/boot.c`、`smp/smp.c`、`cpu/task_arch.c`（同步迁移 `init_tss` 定义和 BSP 初始化）与 `intr/unwind.c`（BSP/AP TSS 身份验证）。
- Test: `hosttests/cases/test_x86_ap_gdt_tss.c`

**Interfaces:**
- Produces: 每 AP 独立 GDT、动态 `init_tss` 与独立 IST 栈（BSP 保留 `GDT_Table` 与 `TSS64_Table`）

- [ ] **Step 1: 编写失败的宿主测试 `hosttests/cases/test_x86_ap_gdt_tss.c`**
  - 模拟为第 64 号 AP 构建 GDT 与 TSS 描述符，校验 TSS base 与 IST1..7 栈顶均独立且不与 BSP 静态栈重合。
- [ ] **Step 2: 运行测试确认失败**
  - Run: `make regen-test-catalog && make test-host`
  - Expected: FAIL。
- [ ] **Step 3: 实现 AP 动态 GDT/TSS/IST 栈分配及长模式 `lgdt` + `ltr` 装载**
- [ ] **Step 4: 验证宿主与真实 x86_64 SMP 启动**
  - Run: `make test-host && make PROFILE=x86_64-clang test-qemu SUITE=phase-0 QEMU_SMP_MATRIX="1 2 8"`
  - Expected: PASS。
- [ ] **Step 5: Commit**

---

### Task 10 (P4): AArch64 独立 BSP 栈 + `secondary_entry.S` 低地址契约与 AP 调度迁移（门禁仍保持）

**Files:**
- Modify: `kernel/include/arch/aarch64/boot_offsets.h`, `kernel/include/arch/aarch_percpu.h`
- Modify: `kernel/arch/aarch64/head.S`, `kernel/arch/aarch64/boot/secondary_entry.S`, `kernel/arch/aarch64/boot/boot_symbols.S`, `kernel/arch/aarch64/boot/boot_percpu.c`, `kernel/arch/aarch64/smp/smp.c`
- Modify: `kernel/arch/aarch64/cpu/ap_sched.c`、`cpu/sched_boot.c`、`boot/main.c` 及 AP 调度声明，分离 PSCI 前的 idle 存储预分配和 ACK 后获准 CPU 的 idle 构造。
- Modify: `qemutests/arch10_capacity_audit.py` 与 `qemutests/test_arch10_capacity_audit.py`，随 `AARCH64_BOOT_CAPACITY` 退役同步更新。
- Test: `hosttests/cases/test_aarch64_boot_desc.c`，同提交更新 `qemutests/aarch64_smp_test.py` 的 ELF 布局检查，验证单 BSP 栈和低地址描述符，动态 AP 存储由宿主夹具与 SMP 启动证据覆盖。

**Interfaces:**
- Produces: `.boot.data` 中的 `aarch64_ap_boot_desc`，独立 `aarch64_bsp_boot_stack`及动态 AP idle 存储

- [ ] **Step 1: 编写失败的宿主测试 `hosttests/cases/test_aarch64_boot_desc.c`**
  - 校验 `aarch64_ap_boot_desc` 字段偏移、BSP 访问器和 AP 读取使用同一描述符、AP 槽地址与恒等映射范围。在 65 核夹具检查 CPU 64 的 idle 栈对齐、独立归属和调度释放，并断言分配失败时 CPU_ON 调用次数为零。
- [ ] **Step 2: 运行测试确认失败**
  - Run: `make regen-test-catalog && make test-host`
  - Expected: FAIL。
- [ ] **Step 3: 改造 BSP、AP 和低地址访问器，迁移 AP 调度及用户态高核数消费者**
  - BSP 的 `boot_symbols.S` 访问器及 C 调用方与 AP 入口共享描述符和边界契约，清理启动表及数据到 PoC 并执行 `dsb sy` 后才发出 PSCI CPU_ON。独立 AP 栈在开启 MMU 前后保持可寻址，进入调度后使用独立高半区 idle 栈。首个 CPU_ON 前须为所有获准 AP 预分配对齐的 idle 栈、上下文、affinity 与状态，失败时停止启动。ACK 完成后，为冻结 accepted 集合内的 CPU 构造上下文。产品路径继续在 `arch_sched_boot_prepare()` 构造并在 `arch_sched_boot_idle()` 释放。非用户态自测路径继续从 `arch_start_kernel_idle()` 构造并在 BSP handoff 完成后释放。两条路径均在上下文就绪后才开放 scheduler release gate。
- [ ] **Step 4: 验证宿主、审计和真实 AArch64 多核启动**
  - Run: `make PROFILE=aarch64-clang clean && make test-host && make PROFILE=aarch64-clang test-aarch64 MODE=smp && make PROFILE=aarch64-clang test-aarch64 MODE=user-runtime USER_RUNTIME_CASE=product && make test-arch10-capacity-audit`
  - Run: `python3 -m unittest qemutests.test_arch10_capacity_audit`。先以 `make PROFILE=aarch64-clang aarch64-uefi-kernel` 建立默认布局基线，再运行 `python3 qemutests/aarch64_smp_test.py --layout-only --build-root "$(mktemp -d /tmp/os01-aarch64-layout.XXXXXX)"`。
  - Expected: PASS。
- [ ] **Step 5: Commit**

---

### Task 11 (P4): AArch64 GICv3 发现、全量 Redistributor、MPIDR IPI、SPI 路由与 GIC 初始化接线（门禁仍保持）

> **初始化时序约束**：`gic_init()` 在 `num_cpus` 发布前运行，AP 的 `gic_cpu_init_for(cpu_id)` 在 `percpu_init()` 前运行。本 Task 打通“候选核数 → 表准备 → 显式 `cpu_id` 传递”全链路，但仍维持 `NR_CPUS=8` 门禁至 Task 12。

**Files:**
- Modify: `kernel/arch/aarch64/intr/gic_driver.c`, `kernel/arch/aarch64/intr/gic.c:73`, `kernel/arch/aarch64/intr/ipi.c`, `kernel/include/arch/aarch64/ipi.h`
- Modify: `kernel/arch/aarch64/boot/main.c`, `kernel/arch/aarch64/smp/smp.c:347`
- Modify: `kernel/arch/aarch64/platform/dtb.c`, `kernel/arch/aarch64/platform/acpi_parse.c`, `boot/uefi/arch/aarch64/fdt_early.c`、`acpi_early.c`、`boot.c` 及共享 Device 窗口校验（完整 GICD/GICR 映射范围）
- Modify: `kernel/arch/aarch64/platform/pl011.c`、`platform/console.c` 及 SPI probe / 通用 SPI 注册路径，使用逻辑 CPU 目标和 `GICD_IROUTER`。同时迁移 `GIC_TRACE_CPUS` 对每核 IAR 证据的固定容量限制。
- Test: `hosttests/cases/test_gicv3_mpidr_ipi.c`

**Interfaces:**
- Produces:
  - `int gic_prepare_targets(uint32_t candidate_cpus);`（在 `main.c` 拓扑/控制器获准后、`gic_init()` 前调用）
  - `void gic_cpu_init_for(uint32_t cpu_id);`（BSP `gic_init()` 显式传 `0`；AP `smp.c:347` 在 `percpu_init()` 前显式传入口已校验的 `cpu_id`）
  - `void gic_send_sgi_mask(struct gic_dev *dev, uint32_t sgi, const cpumask_t *targets, uint8_t filter);`

- [ ] **Step 1: 编写失败的 GICv3 宿主测试 `hosttests/cases/test_gicv3_mpidr_ipi.c`**
  - 覆盖：第 9、33、65 个目标 MPIDR 生成 `ICC_SGI1R_EL1`、Aff0 >= 16 拓扑拒绝、重复/缺失 redistributor 拒绝、GICv2 `num_cpus > 8` 拒绝、`GICD_IROUTER` 路由配置，以及 `gic_prepare_targets()` 后 BSP(0) 与 AP(64) 在 `percpu_init()` 前显式传入 `cpu_id` 完成注册与启用。
- [ ] **Step 2: 运行测试确认失败**
  - Run: `make regen-test-catalog && make test-host`
  - Expected: FAIL。
- [ ] **Step 3: 实现 GICv3 发现、全量 redistributor 枚举、`gic_prepare_targets()`、`gic_cpu_init_for(cpu_id)`、`gic_send_sgi_mask()` 与 `GICD_IROUTER` 路由**
- [ ] **Step 4: 验证宿主与现有 AArch64 1/2/4 核 QEMU SMP 冒烟**
  - Run: `make test-host && make PROFILE=aarch64-clang test-aarch64 MODE=smp`
  - Expected: PASS（不依赖 Task 12 的新矩阵参数）。
- [ ] **Step 5: Commit**

---

### Task 12 (P4): 高核数自测/探针迁移、统一解除 `NR_CPUS` 门禁与双架构 65 核端到端验收

> **解锁与验收同提交**：先完成所有剩余自测/探针（`boot spinlock` 1024*N、`ipi_test.c`、`irq_probe.c`、`shootdown_probe.c`、`dynamic-smp`）与 QEMU runner/Make 矩阵接线，再统一移除 `core/smp.c`、`x86_64/platform/boot_contract.c:83`、`aarch64/platform/boot_contract.c:77` 及架构 SMP 后端的 `NR_CPUS` 门禁，并以双架构 16/65 核 QEMU 全绿作为本 Task 的完成条件。

**Files:**
- Modify: `kernel/core/smp.c`, `kernel/arch/x86_64/platform/boot_contract.c:83`, `kernel/arch/aarch64/platform/boot_contract.c:77`, `kernel/arch/x86_64/smp/smp.c`, `kernel/arch/aarch64/smp/smp.c` (解除 `NR_CPUS` 门禁，接入实际控制器/拓扑容量校验)
- Modify: `kernel/arch/x86_64/smp/boot.c`、`kernel/arch/aarch64/boot/main.c` 和 GIC 拓扑准入点，解除生产者侧的 8 核阶段门禁。
- Modify: `kernel/arch/aarch64/intr/irq_probe.c:77` (按控制器版本分派：GICv2 保留 `GICD_SGIR` 探针，GICv3 使用等价的 `ICC_SGI1R_EL1` 自发保存/恢复探针)
- Modify: `kernel/selftest/` (新增/更新 `dynamic-smp` 65 核自测、boot spinlock 1024*N 预算、`ipi_test.c`、`shootdown_probe.c`、`benchmark_done`、正常用户任务创建验证 CPU 64 用户态访问与地址空间修改)
- Modify: `mk/components/run.mk`, `qemutests/aarch64_uefi_smp.py` & x86_64 QEMU runner（新增 `AARCH64_GIC_VERSION=2/3`、`QEMU_SMP_MATRIX`、`AARCH64_SMP_MATRIX`、`dynamic-smp` 判据与 GICv3 诊断 DTB 生成），以及 `qemutests/aarch64_user_runtime.py`、AArch64 用户程序和测试镜像组装入口（新增 `USER_RUNTIME_CASE=dynamic-smp-product`）。

- [ ] **Step 1: 迁移 `irq_probe.c`、剩余自测/探针与 Make/QEMU runner/诊断 DTB 生成器**
  - 同步删除 `AARCH64_BOOT_MAX_CPUS` 的最后读者与定义，更新容量审计和对应单测。将 `dynamic-smp` suite 登记到 `config/test-bridge.json` 的 suite 源记录或该 runner 的 `TEST_MANIFEST`，同步更新 Make dispatch、variant 镜像及生成的目录，运行 `make test-harness` 与 `make test-arch10-capacity-audit`。
  - AArch64 `MODE=smp` 自测镜像负责高位握手、resched、TLB 和 SPI 证据。用户态证据由独立 `MODE=user-runtime USER_RUNTIME_CASE=dynamic-smp-product` 提供，使用 `KERNEL_SELFTEST=` 的产品启动路径和私有盘，包含正常 `/bin/init`、VFS 和可执行的 ELF 测试程序。产品 runner 与诊断 DTB 同样消费 GIC 版本和 SMP 矩阵。
  - 产品测试通过正常 fork/exec 创建有界批次的用户任务，利用现有选核轮转覆盖末核。门禁开放后通过任务的 `/proc/self/status` CPU 字段与实际完成的内存读写、地址空间操作绑定证据，另从文件接口完整读 `/proc/stat`。runner 等待落在目标核上的真实成功记录，拒绝只有启动或 shell 提示的输出。
- [ ] **Step 2: 同步替换拓扑生产者、双架构 boot checkpoint、`core/smp.c` 和架构 SMP 后端的阶段门禁**
  - x86 `smp/boot.c` 与 AArch64 控制器/per-CPU 阶段先按控制器能力接纳完整候选拓扑，避免在发现阶段截断。所有消费者检查实际分配容量和获准核数，继续拒绝不受支持的拓扑。
- [ ] **Step 3: 运行 x86_64 高核数端到端验收**
  - Run: `make test-qemu SUITE=phase-0 QEMU_SMP_MATRIX="1 2 16 65"`
  - Run: `make test-qemu SUITE=dynamic-smp QEMU_SMP_MATRIX="16 65"`
  - Expected: 16/65 核均确认 CPU 0 到末核上线，并分别在 CPU 15/64 验证 resched IPI、TLB 确认、末核的 `/proc/stat` 记录及正常用户任务的内存访问和地址空间修改。65 核场景明确要求 bit 64 和 `cpu64:`。
- [ ] **Step 4: 运行 AArch64 GICv2 与 GICv3 高核数端到端验收**
  - Run: `make PROFILE=aarch64-clang test-aarch64 MODE=smp AARCH64_GIC_VERSION=2 AARCH64_SMP_MATRIX="1 2 4 8"`
  - Run: `make PROFILE=aarch64-clang test-aarch64 MODE=smp AARCH64_GIC_VERSION=3 AARCH64_SMP_MATRIX="16 65"`
  - Run: `make PROFILE=aarch64-clang test-aarch64 MODE=user-runtime USER_RUNTIME_CASE=dynamic-smp-product AARCH64_GIC_VERSION=3 AARCH64_SMP_MATRIX="16 65"`
  - Expected: 16 与 65 核分别验证末核 15 与 64。GICv3 自测镜像提供 IPI/TLB 与实际 PL011 或存储 SPI 证据，GICv3 产品镜像提供正常用户态启动、末核用户内存及地址空间操作和完整 procfs 证据。GICv2 保留既有证据检查。
- [ ] **Step 5: Commit**

---

### Task 13 (P5): 删除 `NR_CPUS` 宏、反转静态审计与全量回归验收

**Files:**
- Modify: `kernel/include/config/limits.h` (删除 `NR_CPUS`)
- Modify: `qemutests/arch10_capacity_audit.py` (改为禁止 `kernel/`、`boot/` 出现 `#define NR_CPUS`)
- Modify: `hosttests/mock/` 与 `kernel/selftest/` 剩余 `NR_CPUS` 引用（引入 `mock_set_num_cpus()` 与 `num_cpus` / `UINT32_MAX` 哨兵）

- [ ] **Step 1: 更新 `arch10_capacity_audit.py` 的反转检查测试，确认在 `NR_CPUS` 未删前会报错**
- [ ] **Step 2: 删除 `limits.h` 中的 `NR_CPUS`，清理全树测试与 mock 中的残留引用，完成审计脚本更新**
- [ ] **Step 3: 运行全量静态审计、Python runner 单测、宿主测试与内核/系统调用自测**
  - Run: `make test-static`
  - Run: `make test-harness`
  - Run: `make test-host`
  - Run: `make OS01_SYSTEST=1 test-syscall`
  - Run: `make KERNEL_SELFTEST=1 test-kernel-selftest`
  - Expected: 全部 PASS。
- [ ] **Step 4: 运行双架构全量回归（含高核数、KASAN 早期本地 TLB、PSCI no-ACK 与低核数 GICv2）**
  - Run: 重跑 Task 6 的 KASAN 镜像构建、显式 runner 镜像选择和来宾证据检查。
  - Run: 在同一 shell 中用独立的绝对构建根准备并运行故障注入镜像。
    ```sh
    no_ack_build_root=$(mktemp -d /tmp/os01-aarch64-no-ack.XXXXXX)
    make PROFILE=aarch64-clang AARCH64_BUILD_ROOT="$no_ack_build_root" AARCH64_SMP_TEST_NO_ACK_CPU=1 aarch64-uefi &&
      make PROFILE=aarch64-clang AARCH64_BUILD_ROOT="$no_ack_build_root" AARCH64_SMP_TEST_NO_ACK_CPU=1 test-aarch64 MODE=no-ack
    ```
    Expected: CPU 1 的 ACK 超时并按既有 fail-closed 证据退出，正常构建根保持可用于后续矩阵。
  - Run: `make test-qemu SUITE=phase-0 QEMU_SMP_MATRIX="1 2 16 65"`
  - Run: `make test-qemu SUITE=dynamic-smp QEMU_SMP_MATRIX="16 65"`
  - Run: `make PROFILE=aarch64-clang test-aarch64 MODE=smp AARCH64_GIC_VERSION=2 AARCH64_SMP_MATRIX="1 2 4 8"`
  - Run: `make PROFILE=aarch64-clang test-aarch64 MODE=smp AARCH64_GIC_VERSION=3 AARCH64_SMP_MATRIX="16 65"`
  - Run: `make PROFILE=aarch64-clang test-aarch64 MODE=user-runtime USER_RUNTIME_CASE=dynamic-smp-product AARCH64_GIC_VERSION=3 AARCH64_SMP_MATRIX="16 65"`
  - Expected: 全部 PASS。
- [ ] **Step 5: Commit**
