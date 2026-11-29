# 统一 SMP 启动 deferred minors 闭环设计（2026-11-29）

> 目标：消除 `docs/roadmap.md`「Parked」段中的「统一 SMP 启动评审 deferred minors（2026-11-20）」条目。
> 决策：**方案 B**——失败路径快照补全 + 全树退役路径注释清理，**不改 `[boot-1] FATAL` 日志行格式**；验证深度为**仅宿主测试**。
> 范围决策（全树 39 处失效路径一次清干净；快照实现抽架构中立 helper 到 `arch/smp.h`，两架构共用）。

---

## 1. 现状核实

Parked 条目记录了两项遗留。逐条核对当前代码后，**第二项的实际范围远超条目记录**，第一项的实现在两架构之间也不对称。

### 1.1 失败路径快照为零值

`struct arch_smp_boot_status`（`kernel/include/arch/smp.h:22-29`）有 6 个字段：

| 字段 | 含义 | x86 赋值点 | aarch64 赋值点 |
|---|---|---|---|
| `requested` | 请求的总 CPU 数（含 BSP） | `smp/smp.c:321`（成功路径前置） | `smp/smp.c:267`（成功路径末尾） |
| `online` | 确认上线的 CPU 数（含 BSP） | `smp/smp.c:322,452` | `smp/smp.c:268` |
| `online_mask` | 已上线 CPU 位图 | `smp/smp.c:323,453` | `smp/smp.c:269` |
| `failed_cpu` | 失败的逻辑 CPU ID | `smp/smp.c:118` | `smp/smp.c:47` |
| `failed_stage` | 失败阶段 | `smp/smp.c:119` | `smp/smp.c:48` |
| `arch_rc` | 架构底层错误码 | `smp/smp.c:120` | `smp/smp.c:49` |

- x86 `x86_smp_fail()`（`kernel/arch/x86_64/smp/smp.c:115-122`）只写后三个字段；前三个字段在 `:321-323`（进入 AP 循环前）与 `:452-453`（每个 AP 握手成功后）写入。
- aarch64 `a64_smp_fail()`（`kernel/arch/aarch64/smp/smp.c:45-52`）同样只写后三个字段；前三个字段**只在** `:267-269` 的成功路径末尾赋值。

**后果**：任何失败路径上 `arch_smp_last_status()` 返回的 `requested`/`online`/`online_mask` 均为 BSS 零值。读起来像「一个 CPU 都没请求、零个上线」，与事实（已请求 N 核、已有 M 核完成握手）矛盾。

**读取方分析**：`kernel/core/smp.c` 是唯一读取方。
- `:104-111` 失败分支只读 `failed_cpu` 与 `failed_stage`。
- `:118-122` 成功路径才校验 `requested`/`online`/`online_mask`。

所以失败时前三个字段确实「写了但没人读」——但它们是**公开结构体契约的一部分**（`arch/smp.h:21` 注释：「最近一次 `arch_smp_boot_aps()` 的只读诊断快照」），任何未来的读取方（调试器、post-mortem、未来的日志接线）都会拿到误导性的零值。零值本身就是缺陷，补全后立刻正确。

### 1.2 退役路径陈旧注释（实际 39 处，远超条目记录的 3 处）

Parked 条目只记了 aarch64 `early_print.c` 的 3 处。全树扫描后发现**同类问题共 39 处**，且横跨两架构与公共头。

扫描方法：提取全部 `kernel/arch/<arch>/**` 形式的路径引用，逐个核对目标文件是否存在。

**分类**（`A` = 文件自身路径迁移未跟随；`B` = 引用他处文件路径迁移未跟随；`C` = 引用了从未存在或已删除的文件，需要改述来源而非改名）：

### A 类：文件自身路径（文件搬进子目录后，头注释没跟着改）

| 文件:行 | 现文 | 正确路径 |
|---|---|---|
| `kernel/arch/aarch64/cpu/auxv.c:1` | `kernel/arch/aarch64/auxv.c` | `kernel/arch/aarch64/cpu/auxv.c` |
| `kernel/arch/aarch64/cpu/random.c:1` | `kernel/arch/aarch64/random.c` | `kernel/arch/aarch64/cpu/random.c` |
| `kernel/arch/aarch64/memory/page_table.c:1` | `kernel/arch/aarch64/page_table.c` | `kernel/arch/aarch64/memory/page_table.c` |
| `kernel/arch/aarch64/memory/pmm_arch.c:1` | `kernel/arch/aarch64/pmm_arch.c` | `kernel/arch/aarch64/memory/pmm_arch.c` |
| `kernel/arch/aarch64/memory/ram.c:1` | `kernel/arch/aarch64/ram.c` | `kernel/arch/aarch64/memory/ram.c` |
| `kernel/arch/aarch64/memory/ram_core.c:1` | `kernel/arch/aarch64/ram_core.c` | `kernel/arch/aarch64/memory/ram_core.c` |
| `kernel/arch/aarch64/platform/subsys.c:1` | `kernel/arch/aarch64/subsys.c` | `kernel/arch/aarch64/platform/subsys.c` |
| `kernel/arch/aarch64/runtime/early_print.c:1` | `kernel/arch/aarch64/early_print.c` | `kernel/arch/aarch64/runtime/early_print.c` |
| `kernel/arch/aarch64/runtime/log_impl.c:1` | `kernel/arch/aarch64/log_impl.c` | `kernel/arch/aarch64/runtime/log_impl.c` |
| `kernel/arch/aarch64/runtime/memcpy.c:1` | `kernel/arch/aarch64/memcpy.c` | `kernel/arch/aarch64/runtime/memcpy.c` |
| `kernel/arch/aarch64/runtime/strcmp.c:1` | `kernel/arch/aarch64/strcmp.c` | `kernel/arch/aarch64/runtime/strcmp.c` |
| `kernel/arch/x86_64/cpu/auxv.c:1` | `kernel/arch/x86_64/auxv.c` | `kernel/arch/x86_64/cpu/auxv.c` |
| `kernel/arch/x86_64/cpu/random.c:1` | `kernel/arch/x86_64/random.c` | `kernel/arch/x86_64/cpu/random.c` |
| `kernel/arch/x86_64/cpu/thread_entry.S:1` | `kernel/arch/x86_64/thread_entry.S` | `kernel/arch/x86_64/cpu/thread_entry.S` |
| `kernel/arch/x86_64/intr/irq.c:1` | `kernel/arch/x86_64/irq.c` | `kernel/arch/x86_64/intr/irq.c` |
| `kernel/arch/x86_64/intr/irq_hooks.c:1` | `kernel/arch/x86_64/irq_hooks.c` | `kernel/arch/x86_64/intr/irq_hooks.c` |
| `kernel/arch/x86_64/memory/pmm_arch.c:1` | `kernel/arch/x86_64/pmm_arch.c` | `kernel/arch/x86_64/memory/pmm_arch.c` |
| `kernel/arch/x86_64/platform/early_print.c:1` | `kernel/arch/x86_64/early_print.c` | `kernel/arch/x86_64/platform/early_print.c` |
| `kernel/arch/x86_64/platform/rtc_cmos.c:1` | `kernel/arch/x86_64/rtc_cmos.c` | `kernel/arch/x86_64/platform/rtc_cmos.c` |
| `kernel/arch/x86_64/platform/rtc_pie.c:1` | `kernel/arch/x86_64/rtc_pie.c` | `kernel/arch/x86_64/platform/rtc_pie.c` |
| `kernel/arch/x86_64/platform/subsys.c:1` | `kernel/arch/x86_64/subsys.c` | `kernel/arch/x86_64/platform/subsys.c` |
| `kernel/driver/xhci_hid_desc.c:1` | `kernel/arch/x86_64/driver/xhci_hid_desc.c` | `kernel/driver/xhci_hid_desc.c`（已架构中立化） |
| `kernel/driver/xhci_hub.c:1` | `kernel/arch/x86_64/driver/xhci_hub.c` | `kernel/driver/xhci_hub.c` |
| `kernel/driver/xhci_msc.c:1` | `kernel/arch/x86_64/driver/xhci_msc.c` | `kernel/driver/xhci_msc.c` |

### B 类：引用他处文件（目标文件也搬了家）

| 文件:行 | 现文 | 正确路径 |
|---|---|---|
| `kernel/arch/aarch64/boot/main.c:61` | `kernel/arch/aarch64/boot_log.h` | `kernel/include/arch/aarch64/boot_log.h` |
| `kernel/arch/aarch64/memory/ram_core.c:56` | `kernel/arch/aarch64/ram_core.h` | `kernel/include/arch/aarch64/ram_core.h` |
| `kernel/arch/aarch64/runtime/early_print.c:6` | `kernel/arch/aarch64/pl011.c` | `kernel/arch/aarch64/platform/pl011.c` |
| `kernel/arch/aarch64/runtime/early_print.c:8` | `kernel/arch/aarch64/main.c` | `kernel/arch/aarch64/boot/main.c` |
| `kernel/arch/x86_64/intr/irq.c:11` | `kernel/arch/x86_64/irq_hooks.c` | `kernel/arch/x86_64/intr/irq_hooks.c` |
| `kernel/arch/x86_64/intr/irq_hooks.c:87` | `kernel/arch/x86_64/irq.c` | `kernel/arch/x86_64/intr/irq.c` |
| `kernel/arch/x86_64/intr/pic_8259a.c:35` | `kernel/arch/x86_64/irq_hooks.c` | `kernel/arch/x86_64/intr/irq_hooks.c` |
| `kernel/arch/x86_64/intr/pic_8259a.c:36` | `kernel/arch/x86_64/irq.c` | `kernel/arch/x86_64/intr/irq.c` |
| `kernel/arch/x86_64/memory/uaccess.c:7` | `kernel/arch/x86_64/trap.c` | `kernel/arch/x86_64/intr/trap.c` |
| `kernel/driver/rtc.c:13` | `kernel/arch/x86_64/rtc_cmos.c` | `kernel/arch/x86_64/platform/rtc_cmos.c` |
| `kernel/include/arch/cpu.h:18,21` | `kernel/arch/x86_64/time.c` | `kernel/arch/x86_64/platform/time.c` |
| `kernel/include/arch/irq.h:19` | `kernel/arch/x86_64/irq_hooks.c` | `kernel/arch/x86_64/intr/irq_hooks.c` |
| `kernel/include/arch/rtc.h:11` | `kernel/arch/x86_64/rtc_cmos.c` | `kernel/arch/x86_64/platform/rtc_cmos.c` |
| `kernel/include/arch/aarch64/regs.h:16` | `kernel/arch/aarch64/entry.S` | `kernel/arch/aarch64/intr/entry.S` |
| `kernel/include/arch/x86_64/bootinfo_x86.h:29` | `kernel/arch/x86_64/pmm_arch.c` | `kernel/arch/x86_64/memory/pmm_arch.c` |
| `kernel/include/arch/x86_64/random.h:4` | `kernel/arch/x86_64/random.c` | `kernel/arch/x86_64/cpu/random.c` |
| `kernel/include/arch/x86_64/rtc.h:12` | `kernel/arch/x86_64/time.c` | `kernel/arch/x86_64/platform/time.c` |
| `kernel/include/percpu/percpu.h:41` | `kernel/arch/x86_64/entry.S` | `kernel/arch/x86_64/intr/entry.S` |
| `kernel/sched/arch_kernel_thread_entry.c:5` | `kernel/arch/x86_64/thread_entry.S` | `kernel/arch/x86_64/cpu/thread_entry.S` |
| `kernel/selftest/test_aarch64_rndr_encoding.c:14,34` | `kernel/arch/aarch64/random.c` | `kernel/arch/aarch64/cpu/random.c` |
| `kernel/arch/x86_64/cpu/msr_safe.S:70` | `kernel/arch/x86_64/cpu/msr_safe.c` | `kernel/arch/x86_64/cpu/msr_safe_fixup.c`（该文件即 fixup 实现） |
| `kernel/arch/x86_64/cpu/msr_safe_fixup.c:2` | `kernel/arch/x86_64/cpu/msr_safe.c` | `kernel/arch/x86_64/cpu/msr_safe.S`（该文件即汇编实现） |
| `kernel/include/arch/aarch64/boot/shootdown_probe.h:3` | `kernel/arch/aarch64/boot/shootdown_probe.h` | `kernel/include/arch/aarch64/boot/shootdown_probe.h`（头在 include 侧） |

### C 类：引用了不存在（从未存在或已删除）的文件——需改述来源，不能改名

| 文件:行 | 现文 | 处理 |
|---|---|---|
| `kernel/arch/aarch64/runtime/memcpy.c:4` | `kernel/arch/aarch64/memset.c` | aarch64 树内**无** memset 实现；真实来源是 `libc/string/memset.c`。改述为 libc 源 |
| `kernel/arch/aarch64/runtime/strcmp.c:9` | `kernel/arch/aarch64/memset.c` | 同上 |
| `kernel/arch/aarch64/cpu/random.c:12,16` | `kernel/arch/aarch64/memset.c` | 同上；且该注释称 memset 由 aarch64 树提供——事实是 libc 提供。改述来源 |
| `kernel/arch/aarch64/intr/trap.c:28` | `by main.c` | 指向已删除的 `kernel/arch/aarch64/main.c`；实际 VBAR 安装点是 `kernel/arch/aarch64/boot/main.c:473`（`msr vbar_el1`）。改述 |
| `kernel/selftest/test_aarch64_page_table_selftest.c:97` | `kernel/arch/aarch64/runtime/serial_printk.c` | aarch64 树内无 `serial_printk.c`；该 TU 由**架构中立** console 提供。改述为中立来源，不编造路径 |
| `kernel/include/arch/rtc.h:16` | `kernel/arch/aarch64/rtc_pl031.c` | 指向**未来计划**新增的文件（尚不存在），是有意的未来路径引用。保留 |
| `kernel/include/arch/aarch64/atomic_bitops.h:7` | `kernel/arch/aarch64/cpu/atomic.c` | 注释已明说「deleted in this task」——是**有意的历史记录**，非退役名。保留 |
| `kernel/include/arch/x86_64/atomic_bitops.h:7` | `kernel/arch/x86_64/cpu/atomic.c` | 同上。保留 |

**统计**：A 类 23 处、B 类 22 处、C 类 8 处（含一处含 2 个引用点）。

**已核对为真实、不改**：`docs/superpowers/specs/` 下的历史设计文档记录的是当时的路径，属历史档案；`docs/roadmap.md` 本条目本身。

### 1.3 附带核实到的实现约束

以下三点在设计时必须遵守，否则会出链接期或语义事故：

1. **`arch/smp.h` 是装进用户 sysroot 的公共头**。`kernel/Makefile:1481` 的 `install-headers` 规则 `cp -R include/. $(INSTALL_ROOT)/usr/include/.` 把整个 `kernel/include/` 拷进 sysroot。因此该头内不得引入只在内核侧可用的设施。
2. **不能在 `arch/smp.h` 用 `__builtin_popcountll`**。x86_64 内核是 freestanding 且无 `-mpopcnt`，clang 会把 popcount 降级成 `__popcountdi2` libcall，而 compiler-rt 对内核是 **opt-in**（`mk/profiles/x86_64-clang.mk:187` 明确说明），`runtime/builtins/` 只有 `udivti3.c`——这是链接期事故。aarch64 侧虽有先例（`kernel/arch/aarch64/memory/user_asid.c:73`），但公共头必须对两架构同时安全。
3. **aarch64 的 `smp_boot_result.online_mask` 是 `uint32_t`**（`kernel/include/arch/aarch64/smp_boot_core.h:16`），而 `arch_smp_boot_status.online_mask` 是 `uint64_t`。填快照时必须显式转换。

---

## 2. 方案选型

评估过三个方案，用户选定**方案 B**：

| 方案 | 内容 | 取舍 |
|---|---|---|
| A | 快照补全 + 在 `[boot-1] FATAL` 行新增 `requested`/`online` 字段 | 需同步改 `qemutests/boot_lifecycle.py:98`、`qemutests/aarch64_uefi_smp.py:98,110,188`、`qemutests/test_boot_lifecycle.py:389`、`qemutests/test_boot_irq_time.py:143` 五处**行锚定严格正则**（`_FATAL_RE` 为 `^...$` MULTILINE）。把一个 deferred minor 升级成跨套件变更，风险收益比不划算 |
| **B（选定）** | 快照补全 + 全树退役路径注释清理 + 契约文档化；**不动日志格式** | 改动面可控，不触碰任何 QEMU 套件断言；快照语义在 `arch/smp.h` 中明确化 |
| C | 只清注释，快照项留待后续 | 只闭环一半，不算「消除一个 parked 问题」 |

**为何不新增日志字段**：`[boot-1] FATAL` 是 5 个 QEMU 套件共享的行锚定正则契约。把 `requested`/`online` 暴露到日志是独立的产品级决定（需要设计新的日志字段契约与套件期望），不属于「消除 deferred minor」的必要范围。

**为何全树清理注释**：条目只记了 3 处是当时的抽样，不是全貌。同一类缺陷分散在 39 处，若只修 3 处，缺陷类别仍然存在，下一轮评审还会再次拾起。既然已定位全量，一次清干净是更彻底的闭环。

---

## 3. 设计

### 3.1 架构中立的快照 helper（核心）

**决策**：把「记录失败快照」的逻辑抽成 `kernel/include/arch/smp.h` 中的 `static inline` helper，两架构共用同一份实现。

理由：
- 两架构当前的失败记录逻辑是**两份复制**（`x86_smp_fail()` 与 `a64_smp_fail()` 结构完全同构），正是这种复制导致了两边可能漂移。抽公共 helper 后，两架构的快照语义**由构造保证一致**，而不是靠人工同步。
- `arch/smp.h` 已被两架构与宿主测试共同 include（`kernel/arch/x86_64/smp/smp.c:3`、`kernel/arch/aarch64/smp/smp.c:19`、`hosttests/cases/test_smp_boot_unified.c:32`），helper 放在这里后，宿主测试能**直接调用生产代码里的同一份实现**——符合测试规范 §3.1「真实生产代码优先」。
- 该目录已有大量 `static inline` 先例（`arch/atomic.h`、`arch/io.h`、`arch/context.h` 等），风格一致。
- 宿主测试与两架构内核编译的 include 路径一致（`hosttests/mk/common.mk:20` 的 `KERNEL_INC := -I$(TESTS_DIR)/kernel/include`），helper 只需在头里定义一次。

**接口设计**：

```c
/* 记录一次失败：失败核、失败阶段与底层错误码。
 * requested / online / online_mask 保留调用方在失败瞬间已知的
 * 真实状态（见 arch_smp_boot_status 的字段注释），不再被清零。
 *
 * 两架构共用这一份实现，保证失败路径快照语义一致。 */
static inline void arch_smp_status_fail(struct arch_smp_boot_status *st,
                                         uint32_t failed_cpu,
                                         enum smp_boot_stage stage,
                                         int32_t arch_rc)
{
    st->failed_cpu = failed_cpu;
    st->failed_stage = stage;
    st->arch_rc = arch_rc;
}
```

**为什么只需要这一个 helper**：失败路径的三个「进度」字段（`requested`/`online`/`online_mask`）的值**由架构自身在失败前已经知道**，helper 无从替它推导：

- x86：`arch_smp_boot_aps()` 在进入 AP 循环前已写 `requested = cpu_count`、BSP 已上线（`online=1`/`mask=1`）；每个 AP 握手成功即 `online++`/`mask |= 1<<i`。失败发生时，进度字段已经反映了真实状态——**唯一缺的是把它们写进快照的时机**。
- aarch64：`smp_boot_run()` 返回的 `result.online` / `result.online_mask` 就是真实进度（`result.online_mask` 是 `uint32_t`，转成 `uint64_t` 需显式转换）。

因此正确做法是：**helper 只负责写失败三元组，进度字段由各架构在失败点用当刻的真实值填好**。helper 的价值在于把「失败三元组」这一段从两份复制收敛为一份，并让两架构的失败记录调用点形状完全一致。

**为让 helper 真正承载可测语义**，再补一个纯查询 inline，供宿主测试与未来读取方使用：

```c
/* 失败瞬间的进度快照是否自洽：
 *   - online_mask 的置位数必须等于 online；
 *   - online 不得超过 requested；
 *   - online_mask 的置位不得越过 requested 指定的 CPU 范围。
 *
 * 实现刻意不使用 __builtin_popcountll：x86_64 内核是 freestanding
 * 且无 -mpopcnt，clang 会降级成 __popcountdi2 libcall，而
 * compiler-rt 对内核是 opt-in（见 mk/profiles/x86_64-clang.mk）。
 * 逐位清点虽慢，但只在诊断/自检路径调用，且完全 freestanding 安全。
 */
static inline bool arch_smp_status_consistent(const struct arch_smp_boot_status *st)
```

逐位清点实现（避开 popcount）：

```c
static inline uint32_t arch_smp_popcount64(uint64_t v)
{
    uint32_t n = 0;
    while (v) { n += (uint32_t)(v & 1u); v >>= 1; }
    return n;
}
```

`requested` 的上界检查需要小心：`online_mask` 是 `uint64_t`，而 `requested` 是 CPU 数（≤ `NR_CPUS` = 8）。当 `requested >= 64` 时无法用掩码表达上界，此时跳过该项检查（`NR_CPUS` 远小于 64，实际不会发生，但 helper 必须自洽）。

### 3.2 x86_64 实现

`kernel/arch/x86_64/smp/smp.c`：

1. `x86_smp_fail()` 改为调用公共 helper：
   ```c
   static int x86_smp_fail(uint32_t cpu, enum smp_boot_stage stage,
                           int32_t arch_rc, int ret)
   {
       arch_smp_status_fail(&x86_smp_status, cpu, stage, arch_rc);
       return ret;
   }
   ```
2. **关键**：把失败点的进度补全。x86 的失败点有 4 处（`:351` INVARIANT、`:359` PREPARE、`:408` ONLINE、`:444` SCHEDULER、`:450` INVARIANT）。这些失败点发生时：
   - `requested` 已在 `:321` 写入（= `cpu_count`）——但 `:318` 的**参数校验失败**发生在 `:321` **之前**，此时 `requested` 仍是零值。因此要把 `x86_smp_status.requested = cpu_count` 提到 `:318` 之前的参数校验**之前**写入，或在 `x86_smp_fail()` 内统一处理。
   - `online` / `online_mask` 在进入 AP 循环前已反映 BSP（`online=1`/`mask=1`），并在每个 AP 握手成功后递增。但注意：`x86_smp_status.online++` 目前在 `:452`，即**该 AP 完全通过（含 scheduler_ok）之后**才计数。因此在 `:408`（AP 未发布 online 就超时）失败时，该 AP 不计入——这是正确的（它确实没上线）。但在 `:444`（等 scheduler_ok 超时）失败时，该 AP **已发布 online=1**（`:406` 的等待已通过），按 x86 的成功路径语义它**会**被计入 `:452` 的 `online++`；失败路径下不计入，就与成功路径语义不一致了。

   **决策**：x86 的 `online`/`online_mask` 计数点保持在 `:452`（语义 = 「完成整个 AP 握手契约」），失败路径同样沿用该语义——即失败瞬间 `online` = 已完成握手的 AP 数 + BSP。这样成功路径与失败路径的 `online` 含义一致（都是「完成握手契约的 CPU 数」），`kernel/core/smp.c:120` 的成功路径校验 `st->online == num_cpus` 语义不变。

   **因此 x86 的失败路径进度字段本来就基本正确**——唯一真正为空的场景是 `:318` 的参数校验失败（此时连 `requested` 都没写）。修正方式：`x86_smp_status.requested = cpu_count;` 移到参数校验之前无条件写入（`cpu_count` 无效时写入一个无效值比留零更诚实？不——`cpu_count==0` 或 `>NR_CPUS` 时请求本身非法，写入非法 `requested` 会误导）。

   **更清晰的方案**：在 `x86_smp_fail()` 内，参数校验失败这一路径单独处理。具体地：把 `:318` 的参数校验失败改为显式写入 `x86_smp_status.requested = cpu_count;`（即使 cpu_count 非法也记录，因为「请求了 N 核但 N 非法」本身就是有用的诊断信息），然后 `online`/`online_mask` 保持零（BSP 尚未纳入本函数的管理范围——注意 BSP 的 online 计数是在 `:322-323` 才写的，那是**参数校验之后**）。

   等一下，需要重新核对 x86 的顺序：
   ```c
   311  int arch_smp_boot_aps(uint32_t cpu_count, ...) {
   316      if (!entry || per_cpu_data != percpu_data ||
   317          cpu_count == 0u || cpu_count > (uint32_t)NR_CPUS)
   318          return x86_smp_fail(0, SMP_STAGE_INVARIANT, -EINVAL, -EINVAL);
   321      x86_smp_status.requested = cpu_count;
   322      x86_smp_status.online = 1;
   323      x86_smp_status.online_mask = 1ULL;
   ```
   所以 `:318` 失败时，三个进度字段全零。修正：在 `:316` 之前写 `x86_smp_status.requested = cpu_count;`，并把 `:321` 删掉（避免重复）。这样参数校验失败时 `requested=cpu_count`（可能是 0 或超范围，如实记录请求值），`online`/`online_mask` 保持零（BSP 在此函数语义外，`:322` 才纳入）。诚实且一致。

   `online`/`online_mask` 在 `:322-323` 之后的所有失败点都已是真实值，无需额外处理。

3. 综上，x86 的改动很小：`:321` 上移到 `:316` 之前；`x86_smp_fail()` 改调公共 helper。

### 3.3 aarch64 实现

`kernel/arch/aarch64/smp/smp.c`：aarch64 的失败路径**全部**缺进度字段（只在 `:267-269` 成功路径写）。需要逐个失败点补全：

- `:180` INVARIANT（参数/拓扑校验失败）：此时尚未调用 `smp_boot_run()`，**该请求一个 CPU 都没拉起**。填 `requested = cpu_count`、`online = 0`、`online_mask = 0`。
- `:189` PREPARE（`aarch64_smp_publish_boot` 失败）：校验已过、BSP 在线。填 `requested = cpu_count`、`online = 1`、`online_mask = 1ULL`。
- `:211` ACTIVATE（PSCI 不可用）：同 `:189`，BSP 在线。填同值。
- `:227` INVARIANT（`smp_boot_run` 返回 <0，即非法输入）：`smp_boot_run` 在非法输入时**直接返回 -1 且不填 result**（`kernel/arch/aarch64/smp/smp_boot_core.c:13`），因此此时拿不到 `result`。但 BSP 仍在线。填 `requested = cpu_count`、`online = 1`、`online_mask = 1ULL`。
- `:257` ACTIVATE（CPU_ON 被拒）/ `:260` ONLINE（ACK 超时）/ `:263` INVARIANT（兜底）：这些发生在 `smp_boot_run()` **之后**，`result` 已填（`smp_boot_core.c:31-32` 设置 `result->online = 1`、`result->online_mask = 1`，并在每个 ACK 成功时递增/置位）。**但**注意 `smp_boot_run` 在 `degraded` 时返回 1 而非负值，且 `:254` 的分支处理 `status != 0`——此时 `result` 有效。填 `result.online` / `(uint64_t)result.online_mask`。

  还有一个细节：`smp_boot_run()` 在 degraded 时**会**给所有 AP 发布 idle（`smp_boot_core.c:60-62`），且 `result.online` 保持「已 ACK 的数量」。失败发生在某个 AP 上时，此前已 ACK 的 AP 确实已上线——所以用 `result.online` 是真实的。

**为避免在 aarch64 的 7 个失败点重复写 4 行赋值**，抽一个 aarch64 本地的小 helper：

```c
/* 用当前真实进度填充快照（requested / online / online_mask），
 * 失败三元组由 arch_smp_status_fail() 写。 */
static void a64_smp_status_progress(uint32_t requested,
                                    uint32_t online, uint64_t online_mask)
{
    a64_smp_status.requested = requested;
    a64_smp_status.online = online;
    a64_smp_status.online_mask = online_mask;
}
```

调用点：
- 早期失败（`:189/:211/:227`）：`a64_smp_status_progress(cpu_count, 1, 1ULL);`
- 前置校验被拒（`:180`）：`a64_smp_status_progress(cpu_count, 0, 0ULL);`——该请求一个 CPU 都没拉起，与 x86_64 的入口复位语义一致。
- 后期失败（`:257/:260/:263`）：`a64_smp_status_progress(cpu_count, result.online, (uint64_t)result.online_mask);`

注意 aarch64 成功路径 `:267-269` 已是 `a64_smp_status.requested = cpu_count; online = result.online; online_mask = result.online_mask;`——可直接复用同一 helper，把成功路径也改成 `a64_smp_status_progress(cpu_count, result.online, (uint64_t)result.online_mask);`，消除重复。

**显式转换**：`(uint64_t)result.online_mask`——`result.online_mask` 是 `uint32_t`，不加显式转换在 `-Wconversion` 下会告警，且语义上必须确认是零扩展。

### 3.4 契约文档化

`kernel/include/arch/smp.h`：

- 更新 `struct arch_smp_boot_status` 的字段注释，写明**失败路径同样填充**前三个字段及其语义：
  - `requested` = 本次请求的 CPU 总数（含 BSP）。失败时亦填。
  - `online` = 已完成该架构握手契约并确认上线的 CPU 数（含 BSP）。失败时填失败瞬间的实际值。
  - `online_mask` = 上述 CPU 的位图。失败时填失败瞬间的实际值。
- 在 `arch_smp_last_status()` 原型注释中补充：「返回的是最近一次 `arch_smp_boot_aps()` 调用结束时的快照，成功与失败路径均完整填充」。
- 记录 `online` 的跨架构一致语义：**「完成该架构握手契约」**（x86 = online + ipi_ready + scheduler_ok 全部满足；aarch64 = boot ACK 被 BSP 观测到）。这是两架构能共用同一份 `arch_smp_status_consistent()` 判据的前提。

### 3.5 不做的事（显式排除）

- **不改** `[boot-1] FATAL` 行格式（5 处套件正则锚定）。
- **不改** `kernel/core/smp.c` 的失败分支读取逻辑（仍只读 `failed_cpu`/`failed_stage`）——快照字段的暴露是独立任务。
- **不改** `docs/superpowers/specs/` 下的历史设计文档（历史档案，记录当时的路径）。
- **不改** C 类中「有意引用未来文件」与「有意记录已删除文件」的 3 处（`arch/rtc.h:16`、`atomic_bitops.h` ×2）。
- **不改** `kernel/include/arch/aarch64/boot/shootdown_probe.h` 之外的 include 路径写法风格（不改 include，只改注释）。

---

## 4. 验证

按用户决策，验证深度为**仅宿主测试**。

### 4.1 新增宿主用例

`hosttests/cases/test_smp_boot_unified.c` 现有 7 组用例覆盖编排器的 Fail-Closed 策略。本次新增用例覆盖**快照语义**。

关键事实：`arch/smp.h` 的 helper 是 `static inline`，宿主测试 TU 已 `#include <arch/smp.h>`（`:32`），因此测试**直接调用生产代码里的同一份实现**——测的是真实生产逻辑，不是复刻。

新增用例设计（**实际落地的函数名以文件既有 `test_` 前缀为准**，`suite_` 是本节的占位命名）：

- `test_failure_snapshot_records_progress`：构造一份快照，先写 `requested=4`、`online=2`、`online_mask=0x3`，再调 `arch_smp_status_fail(&st, 2, SMP_STAGE_ONLINE, -ETIMEDOUT)`，断言失败三元组被正确写入，且**三个进度字段未被清零**（这正是原缺陷）。
- `test_failure_snapshot_consistency`：`arch_smp_status_consistent()` 的正反例——
  - 正例：`requested=4, online=2, online_mask=0x3` → 一致。
  - 反例 1：`online=2` 但 `online_mask=0x1`（置位数 1 ≠ online 2）→ 不一致。
  - 反例 2：`online=5 > requested=4` → 不一致。
  - 反例 3：`online_mask=0x10`（bit 4 越过 requested=4）→ 不一致。落地时取 `online=1` 以**隔离**上界检查（否则置位数检查会先命中）。
  - 反例 4（边界正例）：`requested=4, online=2, online_mask=0x5`（置位 0 和 2 → 一致）——确认判据不是简单比较 `mask == (1<<online)-1`。
  - 另含 `NULL` → 不一致、`requested=0` 空快照 → 一致、`requested>=64` 时跳过上界检查三条边界。
- `test_status_fail_preserves_progress_fields`：确认 `arch_smp_status_fail()` 不修改 `requested`/`online`/`online_mask`。
- `test_popcount64_counts_set_bits`：`arch_smp_popcount64()` 的边界值（0 / 1 / bit63 / 0x3 / 0xf / 32 位全 1 / 全 1）。

**审查轮追加的 2 组架构侧源码契约用例**（见 §7.5 finding 4）：架构侧填充点无法在宿主里直接执行（真实两架构 TU 依赖 APIC / MSR / trampoline / 调度器），因此用仓库既有的 source-contract 惯用法读源码断言顺序：

- `test_x86_arch_progress_fill_source_contract`：x86_64 的入口复位（`requested` / `online = 0` / `online_mask = 0ULL`）**先于**前置校验分支；BSP anchor（`online = 1` / `online_mask = 1ULL`）**后于**它；AP 递增（`online++` / `online_mask |=`）**后于** BSP anchor；且失败三元组不走直接赋值（`x86_smp_status.failed_* =` 必须不存在）。
- `test_aarch64_arch_progress_fill_source_contract`：aarch64 的零进度填充（`a64_smp_status_progress(cpu_count, 0, 0ULL)`）**先于**前置校验分支；BSP anchor（`a64_smp_status_progress(cpu_count, 1, 1ULL)`）**后于**它；`result` 派生填充（`a64_smp_status_progress(cpu_count, result.online, ...)`）**后于** `if (status < 0)` 守卫，且该守卫到派生填充之间**必须**含 `return a64_smp_fail(`（即 -1 分支绝不读 `@result`）；失败三元组同样不走直接赋值。

### 4.2 用例登记

新增用例加入既有的 `hosttests/cases/test_smp_boot_unified.c`，其 `@os01-test` 头部已有 `id: test_smp_boot_unified` / `scenarios: [boot.smp.unified]`，场景目录无需新增条目，**不需要** `make regen-test-catalog`（无新增测试二进制、无场景 ID 变更）。实施时以 `make regen-test-catalog` 的实际输出为准确认这一点。

### 4.3 验证命令

```
make PROFILE=x86_64-clang test-host     # 宿主测试全量
make PROFILE=x86_64-clang test-static   # 静态审计
make PROFILE=x86_64-clang /home/aagu/OS01/build/x86_64-clang/artifacts/kernel.bin
make PROFILE=aarch64-clang aarch64-uefi-kernel
```

**注意**：顶层没有 `kernel` 目标（`make PROFILE=x86_64-clang kernel` 会报「没有规则可制作目标」）；x86_64 必须用**绝对路径**产物目标，相对路径形式会被 make 判为「无需做任何事」。aarch64 的入口是 `aarch64-uefi-kernel`。

编译两架构是**必须**的：`x86_smp_fail()` / `a64_smp_fail()` 的调用点变更与 aarch64 的显式 `uint32_t → uint64_t` 转换都由编译器兜底。

### 4.4 完成判据

1. `hosttests/cases/test_smp_boot_unified.c` 新增用例通过；`make test-host` 全绿。
2. x86_64 与 aarch64 内核均编译通过。
3. `make test-static` 全绿。
4. 全树失效路径扫描归零（A/B 两类清零；C 类中「有意引用未来文件」「有意记录已删除文件」保留并有据可查）。
5. `docs/roadmap.md` 的 Parked 段删除该条目；`docs/changelog.md` 新增 2026-11-29 条目；`docs/arch.md` 的 `arch/smp.h` facade 行补充快照语义。
6. 不引入任何新的 QEMU 套件断言变更。

---

## 5. 改动文件清单

| 文件 | 改动 |
|---|---|
| `kernel/include/arch/smp.h` | 字段注释补失败路径语义；新增 `arch_smp_status_fail()` / `arch_smp_status_consistent()` / `arch_smp_popcount64()` 三个 inline；更新 `arch_smp_last_status()` 注释 |
| `kernel/arch/x86_64/smp/smp.c` | `x86_smp_fail()` 改调公共 helper；`requested` 赋值上移到参数校验之前 |
| `kernel/arch/aarch64/smp/smp.c` | `a64_smp_fail()` 改调公共 helper；新增本地 `a64_smp_status_progress()`；7 个失败点补全进度字段；成功路径复用同一 helper；显式 `uint64_t` 转换 |
| A/B/C 三类失效路径注释 | **83 个文件、110 处**（A 类文件自身路径 / B 类引用他处文件 / C 类语义需改述）；含两架构、公共头、`libc/`、`hosttests/` 与 `hosttests/mk/*.mk` |
| `hosttests/cases/test_smp_boot_unified.c` | 新增快照语义用例（4 组） |
| `docs/roadmap.md` | 删除 Parked 条目；新增闭环索引行；基准与日期更新到 `03a71ae8` / 2026-11-29 |
| `docs/changelog.md` | 新增 2026-11-29 条目 |
| `docs/arch.md` | facade 表 SMP 行补快照语义 |
| `docs/smp/smp.md` | 新增「统一 SMP 启动状态快照契约」小节；修正「Architecture overview」里的 3 处退役路径 |

---

## 6. 风险

| 风险 | 评估 | 处置 |
|---|---|---|
| `arch/smp.h` 会装进用户 sysroot，helper 引入内核侧依赖 | helper 只用 `uint64_t`/`uint32_t`/`bool` 与纯位运算，无内核设施 | `arch/smp.h` 已含 `<stdint.h>`；`bool` 需新增 `#include <stdbool.h>`（该头在 `arch/` 下已有先例，如 `arch/aarch64/smp.h:4`）。`make test-static` 含头文件闭包审计 |
| `__builtin_popcountll` 在 x86_64 freestanding 内核落成 libcall | 确认为真实风险（compiler-rt opt-in，`runtime/builtins/` 无 popcount） | 一律不用 popcount；改用逐位清点的 inline |
| `arch_smp_status_consistent()` 的 `requested >= 64` 分支 | `NR_CPUS` = 8，实际不触发；但 helper 必须自洽 | 该分支跳过掩码上界检查，只保留置位数与 `online <= requested` 两项 |
| x86 把 `requested` 上移后，`cpu_count` 非法时写入非法值 | 参数校验失败时 `requested` 记录的是「请求了 N 核」这一事实，非法值本身即诊断信息 | 成功路径不受影响（`:321` 语义完全等价） |
| 宿主测试无法直接驱动 arch 侧填充逻辑 | 已知局限 | helper 放在公共头 → 宿主测试调用的是**生产代码的同一份实现**；arch 侧「在哪个失败点填什么值」由两架构编译 + 既有 QEMU 套件回归保证 |
| 39 处注释清理触及公共头，可能引入笔误 | 纯注释改动，零行为影响 | 逐条按 §1.2 表格的「正确路径」列机械替换，改完重新跑扫描脚本确认归零 |
| aarch64 `result.online_mask`（`uint32_t`）赋给 `uint64_t` 字段 | 宽度收窄方向安全（零扩展），但需显式 | 显式 `(uint64_t)` 转换 |

---

## 7. 实施记录（2026-11-29）

### 7.1 已落地

- **公共 helper**：`kernel/include/arch/smp.h` 新增 `#include <stdbool.h>` 与三个 `static inline`（`arch_smp_status_fail()` / `arch_smp_popcount64()` / `arch_smp_status_consistent()`），并重写 `struct arch_smp_boot_status` 与 `arch_smp_last_status()` 的注释。helper 只用 `uint64_t`/`uint32_t`/`bool` 与纯位运算，不引入任何内核侧设施——`kernel/Makefile:1481` 的 `install-headers` 会把整个 `kernel/include/` 装进用户 sysroot。
- **x86_64**：`x86_smp_fail()` 改调公共 helper；`x86_smp_status.requested = cpu_count` 从 `:321` 上移到参数校验之前（原来校验失败时该字段仍是零值，等于在失败路径上又制造了一次同样的误导）。**审查后追加**：入口处把三元组**整体复位**为 `(cpu_count, 0, 0)`——只上移 `requested` 会让第二次调用继承上一次尝试的 `online` / `online_mask`，与 aarch64 的 `(cpu_count, 0, 0)` 语义不对称（详见 §7.5 finding 1）。
- **aarch64**：新增本地 `a64_smp_status_progress(requested, online, online_mask)`；前置校验失败填 `(cpu_count, 0, 0)`，校验通过后填 BSP-anchored `(cpu_count, 1, 1ULL)`，`smp_boot_run()` 返回后填 `result.online` / `(uint64_t)result.online_mask`；成功路径原有的三行重复赋值已删除并改用同一 helper。**注意**：`smp_boot_run()` 返回负值时**不填充** `result`（`kernel/arch/aarch64/smp/smp_boot_core.c:13` 提前返回），该分支不得读 `result`。
- **宿主用例**：`hosttests/cases/test_smp_boot_unified.c` 新增 6 组用例——4 组覆盖公共 helper 语义（`test_failure_snapshot_records_progress` / `test_status_fail_preserves_progress_fields` / `test_failure_snapshot_consistency` / `test_popcount64_counts_set_bits`），2 组是**架构侧填充点的源码契约**（`test_x86_arch_progress_fill_source_contract` / `test_aarch64_arch_progress_fill_source_contract`，见 §7.5 finding 4）。该文件**206 断言全通**。源码契约用例沿用仓库既有的 source-contract 惯用法（`OS01_KERNEL_SRC` + `slurp_file` + 顺序断言，参照 `hosttests/cases/test_boot_contract_softirq.c`），为此在 `hosttests/mk/sched.mk` 的 `LINK_CFLAGS_smp-boot-unified` 增加 `-DOS01_KERNEL_SRC="$(TESTS_DIR)"`。
- **失效路径注释**：按 §1.2 的 A/B/C 三类逐条改写，每条新路径均已核实存在。清理规模比原始枚举（39 处）大——实施期用脚本对**全树**（`kernel/` `libc/` `hosttests/`）复扫，HEAD 有 **141 处**失效路径引用，现存 **31 处**（全部属于 §3.5 显式排除或「有意保留」类别，见 §7.3），实际清理 **110 处 / 83 个文件**。
- **文档**：本 spec §4.1 / §4.3 / §5 按实际实施修订；`docs/roadmap.md`（删除 Parked 条目 + 闭环索引行）、`docs/changelog.md`（2026-11-29 条目）、`docs/arch.md`（facade 行）、`docs/smp/smp.md`（新增「统一 SMP 启动状态快照契约」小节）同步更新。

### 7.2 验证结果

| 项 | 命令 | 结果 |
|---|---|---|
| 宿主测试（全量） | `make PROFILE=x86_64-clang test-host` | ✅ exit 0；**275 个宿主测试二进制全 PASS，0 FAIL**（`test_smp_boot_unified` 单独跑：**206 断言全通**） |
| 变异测试 | 对公共 helper 与架构侧源码契约各做定点变异 | ✅ 公共 helper 3 个变异（helper 清零进度字段 / `consistent()` 恒真 / `popcount64` 破坏）全部被捕获；源码契约 4 个变异（x86 `requested` 下移 / aarch64 前置校验填 1-1 / 删掉 result 派生填充 / 把 result 填充挪到 `status<0` 守卫之前）全部被捕获 |
| 静态审计 | `make PROFILE=x86_64-clang test-static` | ✅ exit 0；全部审计 PASS |
| 测试目录 | `make regen-test-catalog` | ✅ 399 条目，**无 catalog 漂移**（无新增二进制 / 无场景 ID 变更） |
| x86_64 内核 | `make PROFILE=x86_64-clang /home/aagu/OS01/build/x86_64-clang/artifacts/kernel.bin` | ✅ 编译链接通过 |
| aarch64 内核 | `make PROFILE=aarch64-clang aarch64-uefi-kernel` | ✅ 编译链接通过 |

两架构的告警**全部为 HEAD 既有**：用 `git show HEAD:<file>` 把工作树版本与基线版本分别单独编译对比，告警站点与内容逐一相同（例如 `kernel/arch/x86_64/memory/pmm_arch.c` 的 536 B 栈帧、`kernel/arch/aarch64/smp/smp.c` 的 `-Wasm-operand-widths`）。**本次改动未引入任何新告警。**

### 7.3 有意保留的失效路径引用（31 处）

| 类别 | 位置 | 保留理由 |
|---|---|---|
| 明确叙述历史迁移 | `kernel/memory/vm_area.c:3`、`kernel/memory/mm.c:2`（`Extracted from`）、`kernel/include/arch/aarch64/user_vm_policy.h:8`（`formerly`）、`libc/include/stdio/internal.h:8`（`used to live at`）、`kernel/core/stack_chk.c:2`（`moved from … which no longer`） | 迁移发生时的路径就是这些，注释是**当时事实**的记录，不是当前位置的断言 |
| 非文件的概念名 | `kernel/monitor`（×4）、`kernel/image`（×2）、`kernel/user`（×4）、`kernel/handoff`（×3）、`kernel/idle/paused-edit` | 是子系统 / 标志 / 状态类名，不是文件路径 |
| 省略写法的文档路径 | `docs/.../`（×4）、跨行折断的 `docs/superpowers/specs/2026-11-19-gfx-damage-`（×1）、`docs/superpowers/specs/2026-08-23-`（×1） | 对应文档真实存在（折断处续行） |
| 通配符 | `kernel/include/arch/features.h:69`（`kernel/driver/xhci*.c`） | 目标文件均存在 |
| 未来计划新增的文件 | `kernel/include/arch/rtc.h:16`（`kernel/arch/aarch64/rtc_pl031.c`） | §3.5 已显式排除 |
| 有意的删除记录 | `kernel/include/arch/{x86_64,aarch64}/atomic_bitops.h:7`（`deleted in this task`） | §3.5 已显式排除 |
| 大括号展开（正则截断） | `hosttests/mk/gui.mk`（`hosttests/mock/{gui,input_route}_test_runtime.{c,h}`） | 目标文件均存在 |

### 7.4 实施期发现并一并修正的事实性错误注释

除路径失真外，清理中另发现三处**注释所述事实已不成立**：

1. `kernel/include/memory/vm_area.h` 称 `vma_find` / `vma_insert` / `vma_remove` 是「kernel/memory/vma.c 的薄封装」——这三个符号**全树已无定义**，x86_64 的文件引用释放与节点释放在 `x86_vma_destroy_node()` 里直接基于 `vm_area_unlink()` 完成。
2. `kernel/arch/x86_64/memory/pmm_arch.c` 两处称存在 weak 默认 `kernel/memory/pmm_arch.c`——该文件不存在，`kernel/include/memory/pmm_arch.h` 明确「no weak defaults」，两架构各自强定义。
3. `kernel/selftest/test_aarch64_page_table_selftest.c` 称 aarch64 `serial_printk` 「verbatim（无格式替换）」——`serial_printk` 实现在 `kernel/core/printk.c` 且走 `vsprintf`；同族错误引用 `libc/printk/printk.c`（该路径在 git 历史中从未存在）已一并修正。

### 7.5 审查轮（2026-11-29，提交前）

改动在提交前经过一轮独立审查。审查方逐项核对了公共 helper 的语义、两架构全部失败点的上报内容、`result` 的使用时机、`[boot-1] FATAL` 格式与 `kernel/core/smp.c` 的不变性，并用变异测试确认新用例非平凡。结论：**设计契约全部满足**，提出 1 个真实代码缺陷与 4 个文档/证据链问题。处置如下：

| # | 级别 | 问题 | 处置 |
|---|---|---|---|
| 1 | MEDIUM/LOW（潜伏） | x86_64 前置校验失败路径只上移了 `requested`，**没有复位** `online` / `online_mask`——第二次调用会继承上一次尝试的进度，与 aarch64 的 `(cpu_count, 0, 0)` 语义不对称，快照会自相矛盾 | **已修**：x86_64 入口处把三元组整体复位为 `(cpu_count, 0, 0)`，与 aarch64 完全对称。当前 `arch_boot_aps()` 只被调用一次，故属潜伏问题，不影响现有行为 |
| 2 | LOW | `docs/smp/smp.md` 的字段表把失败路径的 `online` / `online_mask` 一律写成「不是 0」，但前置校验被拒时合法取值就是 0 | **已修**：表格改为「失败瞬间真实上线数；**前置校验被拒时为 0**（该请求一个 CPU 都没拉起）」，并新增「每次尝试都从零重置」小节说明两架构的入口复位语义 |
| 3 | LOW | 本 spec §3.3（规范段）写 aarch64 前置校验被拒时填 `(cpu_count, 1, 1ULL)`，而实现与 §7.1 用的是 `(cpu_count, 0, 0)` | **已修**：§3.3 的条目与调用点清单已改为与落地实现一致，并写明理由（该请求一个 CPU 都没拉起，与 x86_64 入口复位语义一致） |
| 4 | LOW | 架构侧填充点**没有任何可执行的验证**：宿主测试里 `arch_smp_boot_aps()` 是 mock，真实 x86_64 / aarch64 TU 依赖 APIC、MSR、trampoline 与调度器，无法链进宿主二进制；原 spec 声称的缓解手段（「两架构编译 + 既有 QEMU 套件回归」）也覆盖不到——QEMU 套件只断言未改动的 `[boot-1] FATAL` 行，而本任务按用户决策未跑该套件 | **已修**：新增 2 组**源码契约**宿主用例（沿用仓库既有的 source-contract 惯用法），钉住两架构的填充点顺序：x86_64 的入口复位 / BSP anchor / AP 递增相对前置校验分支的位置，aarch64 的零进度填充 / BSP anchor / `result` 派生填充相对前置校验与 `status < 0` 守卫的位置，并断言两架构的失败三元组都走公共 helper。4 个定点变异全部被捕获 |
| 5 | LOW（既有缺陷） | `qemutests/header_object_audit.py` 不检查编译返回码——单独编译失败的头文件不会产生 `.o`，审计会静默通过，因此 §6 引它作为 sysroot 风险证据是**弱证据** | **未改**（属既有审计缺陷，不在本次范围内）。改为在本 spec 记录**已独立验证**的证据：`arch/smp.h` 只依赖 `<stdint.h>` + `<stdbool.h>`，两者在用户 sysroot 与 aarch64 的 `libc/include` 下均可解析；该头不定义任何全局符号（`static inline`），`struct arch_smp_boot_status` 布局未变，故 ABI 与 `header-object-audit` 均不受影响 |

**审查方另行确认的正面结论**（未发现问题）：`arch_smp_status_fail()` 经变异测试确认绝不触碰进度字段；`arch_smp_popcount64()` 不产生 `__popcountdi2` libcall（`nm -u` 已核）；`arch_smp_status_consistent()` 在 12 个边界用例上均正确（含 `requested >= 64` 的上界跳过分支）；两架构成功路径的快照都精确满足 `kernel/core/smp.c:115-122` 的校验；`kernel/core/smp.c` 与 `qemutests/` 相对 HEAD **逐字节未变**。
