# UBSan + KASan 后续项 Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 在 x86_64 与 aarch64 QEMU 上分别验证 UBSan 和覆盖堆、栈、全局对象的 KASan。

**Architecture:** 编译清单控制早期路径，架构层提供影子映射。共用运行时在私有影子就绪后注册全局对象，再启用堆毒化和受检栈。

**Tech Stack:** GNU Make、Clang/LLVM 23、C、ELF、Python unittest、QEMU。

**Spec:** [设计与验收边界](../specs/2026-12-18-ubsan-kasan-followup-design.md)

## Global Constraints

- 保留 x86 既有组合规则。aarch64 仅支持 `AARCH64_PLATFORM=qemu-virt` 单开，顶层和子构建都检查。
- 限内核 C。保留全局 guard、boot_context ABI、普通产物、用户态和 UEFI 工具链。
- 每 8 字节一个影子字节。未经检查的早期入口不得写共享影子，运行时不得递归插桩。
- 首次违规经 `log_err` 和 `kpanic` 终止。禁止直接调用报告函数模拟探针。
- 以下任务按序执行。每次只暂存本任务文件，检查 `git diff --cached --check` 后提交。测试只检查产物、命令及运行结果。

## Review Focus

1. 同目录换探针再关闭，旧符号不能残留（4、5）。
2. 同页改权限、别名与窗口复用，影子不能误清或串用（3、7）。
3. 挂起帧恢复后红区仍有效，废弃栈再用无残毒（4）。
4. 普通构造器混入同优先级时拒绝镜像（5）。
5. ARM 默认平台与显式平台一致，直接子构建不能绕过限制（6、7）。

---

## 文件与执行约定

下文 `K/` 代表 `kernel/`，`X/`、`A/` 分别代表 `kernel/arch/x86_64/` 和 `kernel/arch/aarch64/`。每项的 Files 列出生产文件，测试默认修改 `qemutests/test_kernel_sanitizers.py`。Python 断言写入现有 unittest 类，变量由相应步骤指定的实际产物取得。C 断言写入任务 3 创建的宿主测试。每项只开放已通过的模式。

| 责任 | 文件 |
|---|---|
| 选择器、产物隔离 | `mk/project.mk`、`mk/profiles/aarch64-clang.mk`、`mk/components/{kernel,image}.mk` |
| 编译与排除 | `K/Makefile`、新增 `K/sanitizer-exclude.mk` |
| 共用编码、注册和 ABI | `K/kasan/kasan.c`、新增 `K/kasan/globals.c`、`K/include/kasan/kasan.h` |
| 映射及入口 | 新增 `K/include/arch/kasan.h`、`X/memory/kasan_shadow.c`、新增 `A/memory/kasan_shadow.c` |
| 触发与观测 | `K/core/main.c`、`K/selftest/test_kernel_sanitizers.c`、上述 Python 套件 |

## 执行前取证

- [ ] 在干净输出目录保存两个 profile 普通 kernel.bin 和可复现镜像的散列、链接图和启动日志，以及 x86 单开和双开的实际 make 变量、命令、guard 重定位与既有探针结果。固定工具链、时间和输入，收尾同环境重建比较。
- [ ] 从 kernel/Makefile 实际 C 命令派生最小样本（17 字节全局、固定栈、动态栈及外部索引），分别开启 stack/globals 和两者。用 LLVM IR、readelf -SWr、objdump -dr、nm -u 记录偏移计算、粒度、描述符字段、构造器优先级及全部回调。Clang 23.1.7 两个 Linux 目标的小样本均产生 .init_array.1 和 __asan_{un,}register_globals。以完整内核参数复验，ABI 不符先调整适配和测试。

### Task 1: 对象级排除

**Files:** K/Makefile、新增 K/sanitizer-exclude.mk

**Interfaces:** 输入为当前源集及两个开关。输出 SAN_RUNTIME、SAN_LOW_VA、SAN_EARLY_STACK 三组相对 .c 路径和每对象最终选项。

- [ ] **1. 写失败测试**。用临时清单覆盖路径和分组，比较两次真实构建的 .cflags。

```python
# test_exclusion_manifest
self.assertNotEqual(bad_path.returncode, 0)
self.assertNotEqual(overlap.returncode, 0)
self.assertIn("-fno-sanitize=kernel-address", low_va_flags)
self.assertNotEqual(stamp_before, stamp_after)
```

- [ ] **2. 确认失败**。运行 `make test-kernel-sanitizers-contract`，应在上述新增契约处失败。
- [ ] **3.** 新建 kernel/sanitizer-exclude.mk，迁移六条规则。按实际源集过滤架构和模式，校验路径存在、分组互斥及必要对象，生成目标专用编译选项。运行时显式关闭 undefined 和 kernel-address 中已开项，低地址仅关 kernel-address，早期普通对象单独选 -asan-stack=0。每对象只发一组选项。清单纳入 FLAGS_STAMP 依赖及内容指纹。用临时错误清单验证拒绝，改组后无 clean 验重编。
- [ ] **4.** 补漏项用例，删除 uaccess.c 必须失败。用 _kernel_dry_run 和 _compile 验证运行时无回调引用，普通受检对象仍有引用。
- [ ] **5. 验证**。重跑 `make test-kernel-sanitizers-contract`，新增断言和原有回归全部通过，退出码为 0。
- [ ] **6. 提交**。`git commit -m "build: derive sanitizer exclusions from checked source lists"`

### Task 2: 架构隔离

**Files:** K/include/kasan/kasan.h、K/kasan/{kasan,kasan_boot}.c、K/include/arch/kasan.h、X/memory/kasan_shadow.c、K/Makefile

**Interfaces:** 保留 void kasan_shadow_install(const struct boot_context *bootctx)。新增 void arch_kasan_dump_shadow(uintptr_t va)，由 kasan_report_access 调用。

- [ ] **1. 写失败测试**。读取 kasan.o 未定义符号和 x86 KASan ELF 反汇编。

```python
# test_runtime_is_arch_neutral
self.assertNotIn("kernel_map", undefined_runtime_symbols)
self.assertIn("arch_kasan_dump_shadow", undefined_runtime_symbols)
self.assertNotIn("%fs:", disassembly)
```

- [ ] **2. 确认失败**。运行 `make test-kernel-sanitizers-contract`，应在上述新增契约处失败。
- [ ] **3.** 从 include/kasan/kasan.h、kasan/kasan.c 抽出 include/arch/kasan.h 契约。将几何、kernel_map 页表打印、页大小和映射同步放到 arch/x86_64/memory/kasan_shadow.c 一侧。限定 kasan/kasan_boot.c 的 GS 路径和 x86 三元组替换。审计通用代码及 UBSan 的架构引用。用原探针验证堆 0xfc、溢出行号及 panic，x86 反汇编无 FS guard。
- [ ] **4.** 保留 x86 偏移 0xdffffc0000000000，并用样本访问核对生成指令。将固定 2 MiB 清理跨度改由架构页定义提供。
- [ ] **5. 验证**。重跑 `make test-kernel-sanitizers-contract`，新增断言和原有回归全部通过，退出码为 0。
- [ ] **6. 提交**。`git commit -m "refactor: isolate architecture shadow diagnostics"`

### Task 3: 映射发布和回收

**Files:** X/memory/{vmm,kasan_shadow}.c、K/include/{arch/x86_64/vmm,kasan/kasan}.h、新增 hosttests/cases/test_kasan_boundaries.c、config/test-scenarios.json 和生成目录清单

**Interfaces:** int kasan_shadow_prepare(uintptr_t va, unsigned long size) 替换 note_mapping。成功为 0，范围错误 -EINVAL，分配失败 -ENOMEM。void kasan_shadow_release(uintptr_t va, unsigned long size) 只清指定范围。

- [ ] **1. 写失败测试**。模拟分配失败，链接实际预备和释放函数。

```c
// test_mapping_lifetime，分别传入 4096 和 2097152
assert(kasan_shadow_prepare(va, size) == -ENOMEM);
assert(*entry == old_entry);
kasan_shadow_release(va, size);
assert(shadow[0] == 0 && shadow[size / 8] == 0xfc);
```

- [ ] **2.** 在 hosttests/cases/test_kasan_boundaries.c 按元数据链接纯区间计算和模拟影子。登记 config/test-scenarios.json，执行 `make regen-test-catalog` 并纳入生成物。首次构建先执行 `make lib`。
- [ ] **3. 确认失败**。运行 `make test-host`，应在上述新增契约处失败。
- [ ] **4.** 改造 arch/x86_64/memory/vmm.c 的 2 MiB 与 4 KiB 路径。将 kasan_shadow_note_mapping 改成可返回错误的预备操作，普通构建内联成功。对已启用的内核映射先校验跨度和支持窗口，未知窗口拒绝。用免插桩底层建表函数直接补影子，避免递归进入受检映射和重复取锁。串行化并发补页，清零新帧并同步 TLB 后才发布目标叶项。失败向调用者传递，回收未发布资源，保留旧映射。两种粒度分别注入分配失败，核对新建仍缺页、覆盖仍保留原物理地址和权限，重试成功后跨核立即访问。
- [ ] **5.** 4 KiB 路径传播错误。为 void x86_vmm_map_2m 提取同参数 int x86_vmm_try_map_2m，旧入口失败时明确 panic，测试调用可失败入口。
- [ ] **6.** 在实际映射函数中注入失败，验证两种粒度首次和覆盖写入均不发布。临时窗口撤销后跨核失效再 release，换物理页先备齐资源。同页改权保留 0xfc，别名独立，复用为 0，邻区仍为 0xfc。
- [ ] **7. 验证**。重跑 `make test-host`，新增断言和原有回归全部通过，退出码为 0。
- [ ] **8. 提交**。`git commit -m "fix: prepare shadow before publishing mappings"`

### Task 4: 栈红区

**Files:** K/Makefile、K/sanitizer-exclude.mk、mk/project.mk、K/core/main.c、K/selftest/test_kernel_sanitizers.c、K/kasan/kasan.c、X/head.S、X/memory/boot.c、X/cpu/task_arch.c、K/include/kasan/kasan.h、K/sched/{kthread,wait}.c、hosttests/cases/test_kasan_boundaries.c

**Interfaces:** 沿用 void sanitizer_probe_run(void)。在 K/include/kasan/kasan.h 声明下述 release 接口。夹具新增 static void sanitizer_probe_stack(void) 和 void kasan_stack_release(uintptr_t base, unsigned long size)。

- [ ] **1. 写失败测试**。扩展现有 live cases，探针名与 san-kasan 镜像路径分开。

```python
# test_stack_probe
self.assertIn("-asan-stack=1", late_flags)
self.assertIn("-asan-stack=0", early_flags)
self.assertLess(log.index("armed:kasan-stack"), log.index("stack redzone"))
self.assertNotIn("sanitizer_probe_run", symbols_after_none)
```

- [ ] **2. 确认失败**。运行 `make test-host && make test-kernel-sanitizers`，应在上述新增契约处失败。
- [ ] **3.** 从 head.S 到 arch/x86_64/memory/boot.c 的 kasan_shadow_install 返回，按最终反汇编追踪所有分支，列出间接目标、异常入口与跨阶段调用者。对共享零影子阶段可达对象禁栈写，必要时拆分早晚函数。调试页表设零影子只读并验证写保护生效，真实影子切换、刷新后再进入受检路径。
- [ ] **4.** 普通受检对象开启 -asan-stack=1。补齐 kasan/kasan.c 的 f1/f2/f3、ca/cb、部分尾及实际 set_shadow 回调，修正 alloca 右区与尾字节。检查 __asan_handle_no_return、两架构任务退出和栈回收路径，在离开旧栈后、再分配前清理废弃范围。测试挂起恢复红区保持、重复分配无残毒、动态长度 1/8/9、合法尾读写。按栈使用报告与嵌套中断高水位对照各栈容量，超限先缩帧或扩容。
- [ ] **5.** 在 mk/project.mk 扩展选择器校验，kernel/Makefile 和 core/main.c 统一 fixture 入口，按探针分别定义宏。随对应功能提交才开放新值。验非法值、错配、隔离变体互斥及同一目录 none → 探针 → none 的符号、重链与镜像更新。
- [ ] **6.** selftest/test_kernel_sanitizers.c 增加 kasan-stack，使用 noinline、volatile 和运行时索引写固定数组首个右红区字节。检查目标指令与串口，随后验证无探针 SMP 用户态启动。
- [ ] **7.** 在宿主模拟影子上断言 1、8、9 字节尾值分别为 1、0、1，动态右区为 0xcb。QEMU 中挂起再恢复应保留 f3，废弃后重用为 0。验证跨启用时点分配和释放不误报。
- [ ] **8.** 在 kasan-stack 的 armed 标记之前调用 noinline 函数，用 volatile 长度 1、8、9 执行 __builtin_alloca。读写末个合法字节，由免插桩辅助函数保存并核验实际尾值 1、0、1 及左右 0xca/0xcb。返回后在复用该栈前从免插桩调用者检查旧红区已归零，禁止解引用失效指针。仅全部通过才记录 alloca-ok，串口断言 log.index("alloca-ok") < log.index("armed:kasan-stack")。
- [ ] **9. 验证**。重跑 `make test-host && make test-kernel-sanitizers`，新增断言和原有回归全部通过，退出码为 0。
- [ ] **10. 提交**。`git commit -m "feat: enable kernel stack redzones"`

### Task 5: 全局红区

**Files:** X/linker.ld、A/linker.ld、K/Makefile、K/sanitizer-exclude.mk、K/include/kasan/kasan.h、新增 K/kasan/globals.c、X/memory/kasan_shadow.c、mk/project.mk、K/core/main.c、K/selftest/test_kernel_sanitizers.c、hosttests/cases/test_kasan_boundaries.c

**Interfaces:** void kasan_register_image_globals(void) 遍历 [__kasan_init_start, __kasan_init_end)。void __asan_register_globals(void *table, unsigned long count) 和同签名 __asan_unregister_globals。

- [ ] **1. 写失败测试**。链接普通 .init_array.1 负样本，运行新探针后换回 none。

```python
# test_global_registration
self.assertNotEqual(mixed_ctor.returncode, 0)
self.assertIn("armed:kasan-global", log)
self.assertIn("global redzone", log)
self.assertNotIn("sanitizer_probe_run", symbols_after_none)
```

- [ ] **2. 确认失败**。运行 `make test-host && make test-kernel-sanitizers`，应在上述新增契约处失败。
- [ ] **3.** 在两个 arch/*/linker.ld 的通配捕获前为 KASan 提供独立边界和 KEEP。按实际链接脚本生成方式隔离普通链接。对输入重定位和最终表项逐个核验 asan.module_ctor，混入普通构造器的负样本必须拒绝。检查链接集合、特殊段、汇编引用布局，必要时对单对象禁全局插桩。
- [ ] **4.** 新建 kasan/globals.c 并纳入运行时免插桩清单。实现注册、无卸载环境的注销符号与一次性迭代。先验证描述符表在映像内、计数乘法与区间加法无溢出、对象及含红区长度合法，再按设计编码。宿主覆盖 8/9 字节、重复、截断、溢出及未映射拒绝。将原 install 内的 poison_arm 延后至注册成功后，审计此前 slab 对象释放。
- [ ] **5.** 以 9 字节对象验证影子前缀 [0,1,0xf9]，二次注册保持不变。将计数溢出、错位、截断及无影子逐一送入校验器，断言失败且无写入。宿主子进程链接真实 __asan_register_globals 与 kpanic 桩，向注册入口传入损坏表。仅 panic 桩以 77 退出，父进程断言 WIFEXITED(status) && WEXITSTATUS(status) == 77，正常返回或段错误均失败。
- [ ] **6.** 开启 -asan-globals=1，增加 kasan-global 静态可写数组探针。检查有效末字节通过、右侧 0xf9 报告。重跑 x86 栈、堆与无探针，确认注册后无影子重置。
- [ ] **7. 验证**。重跑 `make test-host && make test-kernel-sanitizers`，新增断言和原有回归全部通过，退出码为 0。
- [ ] **8. 提交**。`git commit -m "feat: register checked kernel global redzones"`

### Task 6: ARM UBSan 与平台校验

**Files:** mk/project.mk、mk/profiles/aarch64-clang.mk、mk/targets/aarch64.mk、mk/components/{kernel,image}.mk、K/Makefile

**Interfaces:** 输入 PROFILE=aarch64-clang 和 KERNEL_UBSAN=1。两个变体均为 san-ubsan。复用 sanitizer_probe_run。

- [ ] **1. 写失败测试**。用 make 解析输出替换旧的 ARM 全拒绝断言。两层均覆盖 rpi5、dragon-q8b、unknown 和双开。

```python
# test_arm_ubsan_profile
self.assertEqual(default_paths, virt_paths)
self.assertIn("san-ubsan", kernel_path)
self.assertIn("san-ubsan", image_path)
for result in rejected:
    self.assertNotEqual(result.returncode, 0)
    self.assertTrue(result.stderr.strip())
```

- [ ] **2. 确认失败**。运行 `make test-kernel-sanitizers`，应在上述新增契约处失败。
- [ ] **3.** 先放行 UBSan。修改 mk/project.mk 和 mk/profiles/aarch64-clang.mk，平台默认值在 mk/targets/aarch64.mk 解析，平台校验置于解析之后或抽出共享解析。同步 KERNEL_VARIANT、IMAGE_VARIANT、mk/components/{kernel,image}.mk 的产物依赖，防止覆盖已有 ARM 测试变体。对顶层和带 OS01_PROFILE_FILE 的 kernel 子 make 分测默认及显式 qemu-virt、两种真机、未知平台、双开和冲突。检查普通平台无变化。验证 ARM 溢出探针及无探针启动。
- [ ] **4.** 将 _kernel_dry_run 和 live runner 的 profile 参数化，使用 ARM 启动命令和串口。保留 ARM KASan 拒绝直至任务 7。
- [ ] **5. 验证**。重跑 `make test-kernel-sanitizers`，新增断言和原有回归全部通过，退出码为 0。
- [ ] **6. 提交**。`git commit -m "feat: support UBSan on aarch64 QEMU virt"`

### Task 7: ARM KASan 与根表切换

**Files:** 任务 6 构建文件、K/include/arch/kasan.h、K/sanitizer-exclude.mk、A/boot/{early_mmu,main}.c、A/memory/{runtime_tree,device_window,boot_direct_map,vmm_backend}.c、A/cpu/task_arch.c、A/sched/{exit,exec}.c、K/sched/{kthread,wait}.c、新增 A/memory/kasan_shadow.c、hosttests/cases/test_kasan_boundaries.c

**Interfaces:** 实现任务 2、3 同签名架构接口。ARM 单开 KERNEL_KASAN=1 输出 san-kasan，调用任务 5 注册入口。

- [ ] **1. 写失败测试**。以 ARM 反汇编和页表遍历结果核对每个映射区间的首尾。复跑任务 6 的拒绝矩阵。

```python
# test_arm_shadow_geometry
for va, actual in endpoints:
    self.assertEqual(actual, ((va >> 3) + offset) & ((1 << 64) - 1))
self.assertFalse(collisions)
self.assertEqual(published_on_failure, 0)
```

- [ ] **2. 确认失败**。运行 `make test-host && make test-kernel-sanitizers`，应在上述新增契约处失败。
- [ ] **3.** 为 KASan 单独验证目标三元组、全局 guard、通用寄存器限制及回调闭合。按 boot/early_mmu.c、memory/{boot_direct_map,runtime_tree,device_window}.c 输出 VA 区间表，选定编译器与运行时同一偏移。宿主校验首尾、空洞、回绕与窗口不重叠，反汇编核算实际地址。无法容纳时停止开放。
- [ ] **4.** 实现 arch/aarch64/memory/kasan_shadow.c，在 boot/main.c 的 arch_boot_memory 接入。早期无检查路径先建立共享只读零映射，隔离低地址、uaccess 和建表递归。运行根表保留影子，私有页清零并完成屏障、TLB 同步后注册和启用。设备及帧缓冲映射发布前补页，注入分配失败验证未发布。验证 secondary_entry.S 后次核与用户根切换可见性。复用任务 3、4 审计，随实现放行单开 KASan。
- [ ] **5.** 复跑任务 3 地址复用和任务 4 弃栈测试。验证内核映像、RAM、AP 栈、帧缓冲和设备窗口在运行根切换后仍可访问，空洞、回绕和未支持窗口必须失败。
- [ ] **6.** 在 A/cpu/task_arch.c 和 A/sched/{exit,exec}.c 标识弃栈与非局部退出边界。完整退役栈由 K/sched/{kthread,wait}.c 在离开旧栈后、释放前调用 kasan_stack_release，部分退栈仅清失效帧。重复任务 4 的真实动态栈检查，必须先记录 alloca-ok 再触发固定帧探针。
- [ ] **7.** 在 A/memory/{device_window,vmm_backend,runtime_tree}.c 接入 prepare/release。改权限断言旧毒值不变，替换物理页先备齐资源，再撤销、同步跨核 TLB、清理旧范围并发布。成功卸载后复用窗口须读到零影子，邻区和主映射不变。
- [ ] **8. 验证**。重跑 `make test-host && make test-kernel-sanitizers`，新增断言和原有回归全部通过，退出码为 0。
- [ ] **9. 提交**。`git commit -m "feat: install arm64 KASan shadow on QEMU virt"`

### Task 8: 双架构证据与路线图关闭

**Files:** qemutests/test_kernel_sanitizers.py、docs/build/build.md、docs/roadmap.md

**Interfaces:** 在现有 live 类新增 _run_case(self, profile: str, knob: str, probe: str) -> str，返回单次启动日志。

- [ ] **1. 写失败测试**。按下表组成 (profile, knob, probe) 键。向 shell 发送可拼接输出标记的命令，避免把输入回显当成功。

```python
# test_complete_boot_matrix
self.assertEqual(len(logs), 12)
for log, armed, report in injections:
    self.assertLess(log.index(armed), log.index(report))
    self.assertLess(log.index(report), log.index("[kernel panic]"))
for log in clean_boots:
    self.assertIn("SAN_USER_OK", log)
    self.assertNotIn("[kernel panic]", log)
```

- [ ] **2. 确认失败**。运行 `make test-kernel-sanitizers`，应在上述新增契约处失败。
- [ ] **3.** 扩展现有 live runner，按 profile 和实际 IMAGE_VARIANT 取镜像（栈与全局均用 san-kasan），每例重建并独立启动，超时回收进程组。执行 `make test-kernel-sanitizers` 覆盖下表全部 12 次启动。按串口位置验证顺序，缺标记、提前异常、错误分类均失败。
- [ ] **4.** 无探针日志另拒绝任何违规、异常和重启。串口记录中检查实际 AP 数、设备映射及栈复用证据。注入日志排除先前异常和探针返回，核对越界写宽度及来源。
- [ ] **5.** 运行 `make check-scenarios`、`make test-host`、`make test-static`、`make test-qemu SUITE=phase-0` 和 `make PROFILE=aarch64-clang test-aarch64`。比较普通产物并归档构建日志、ELF 审计和串口到测试输出目录。任何差异先定位再验收。
- [ ] **6.** 全部通过后更新 docs/build/build.md 的选择器、限制及故障诊断，清理 docs/roadmap.md 的 P1 表项、计数和失效锚点。保留只读归档。
- [ ] **7. 验证**。重跑 `make test-kernel-sanitizers`，新增断言和原有回归全部通过，退出码为 0。
- [ ] **8. 提交**。`git commit -m "test: verify sanitizer matrix and close roadmap P1"`

## 验收矩阵

| 每架构 | 次数 | 必须保存的证据 |
|---|---:|---|
| UBSan、KASan 各无探针 | 2 | AP 上线、设备访问、任务反复创建退出、用户态命令回显，无异常，x86 保留 DHCP |
| ubsan | 1 | armed → signed integer add overflow 与 fixture 行号 → panic |
| kasan、kasan-stack、kasan-global | 3 | 各自 armed → WRITE of 1 byte 与对应堆、栈、全局红区 → KASan panic |
