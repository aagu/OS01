# 源码文本钉治理与用例精简 实施计划

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 消除钳制源码文本而非验证功能的用例，把 `config/assertion-exemptions.json` 的 17 条 `pending` 全部裁决完毕，并用表驱动合并同形用例把 unittest 方法数从 1795 降到约 1431。

**Architecture:** 三条轨道。轨道 1 逐个把源码文本钉换成编译期探针 / 运行时行为 / 构建产物检查 / 已裁决的结构不变量；轨道 2 把门禁判定从「文件级 + 路径子串误判」收紧到「排除构建产物与测试源 + 区分文本读与字节读」，并据此收口豁免清单；轨道 3 把同 class 内断言调用序列相同的方法簇合并为带 `subTest` 的表驱动方法。

**Tech Stack:** Python 3.12（unittest / ast）、C（hosttests 链接真实生产对象）、clang / llvm-nm / llvm-objdump / llvm-readelf、GNU make（`mk/components/run.mk`）、`tools/tests/os01-test`。

## Global Constraints

- 交互与文档一律中文；提交信息用英文 `type(scope): summary`，正文可空（沿用仓库现状）。
- `docs/` 下文档只描述当前生效的内容（`docs/archive/`、`docs/roadmap.md`、`docs/changelog.md` 除外）。
- 不改内核功能代码。本计划只动测试、工具、构建脚本与文档。
- 新增任何 `qemutests/test_*.py` 必须带 `@os01-test` manifest，并跑 `make regen-test-catalog` 提交生成物，否则 `scan_tests` fail-closed。
- **本机 `rm` 被 shim 成 `mavis-trash`**，回收 `/tmp` 下**非空目录**会失败。跑 `make test-host` 必须用真 `rm`：
  ```bash
  REALPATH=$(echo "$PATH" | tr ':' '\n' | grep -v 'minimax/shims' | paste -sd:)
  PATH="$REALPATH" make test-host
  ```
- 单模块回归：`python3 -m unittest qemutests.<module>`；Make 入口：`make test-harness HARNESS_MODULE=<dotted.module>`。
- 门禁 fail-closed 语义不变：豁免清单缺失/格式错误、`structural-invariant` 缺 `policy_ref`、未豁免的命中一律 exit 1。

---

## Task 1: 门禁判定精度修复

**Files:**
- Modify: `qemutests/assertion_policy_audit.py`（`PROD_DIRS` 段、`_is_prod_string()`、`_collect_read_helpers()`、新增 `_is_binary_open()`、`scan_python_file()`）
- Test: `qemutests/test_assertion_policy_audit.py`

**Interfaces:**
- Consumes: 无（轨道 2 的前置，也是轨道 1 的判定依据）
- Produces: `assertion_policy_audit.scan_python_file(path: Path, rel: str) -> list[tuple[int, str]]`（语义收窄，签名不变）；模块级新增 `NON_PROD_PATHS: tuple[str, ...]`

**背景**：`scan_python_file()` 现在是**文件级**判定——文件里有生产路径读取、且文件任意位置有文本断言，整文件命中。配合 `PROD_DIRS` 里的裸 `include`，路径子串 `/include/`、`/runtime/` 会误伤构建产物与测试源，产生 3 条**误报豁免**：

| 误报豁免 | 真实读取目标 |
|---|---|
| `qemutests/kernel_runtime_link_test.py` | `build/x86_64-clang/runtime/kernel-link.receipt`（构建产物，路径含 `/runtime/` 被误判） |
| `tools/tests/scan_tests.py` | `hosttests/`、`kernel/selftest/`、`user/systest/` 下的**测试源** |
| `tools/tests/test_kernel_headers.py` | `kernel/include/uapi/fb_test.h` 的**字节比对**（不是文本断言） |

- [ ] **Step 1: 写失败的单测**

在 `qemutests/test_assertion_policy_audit.py` 的 `AssertionPolicyAuditTests` 类里追加四条：

```python
    def test_ignores_build_artifact_reads(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _write_fake_repo(
                root,
                "qemutests/artifact_audit.py",
                (
                    "import re\n"
                    "from pathlib import Path\n"
                    "def check(root: Path) -> None:\n"
                    "    receipt = (root / 'build/x86_64-clang/runtime/kernel-link.receipt').read_text()\n"
                    "    assert 'runtime/kernel' in receipt\n"
                ),
            )
            proc = _run_audit(root)
            self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)

    def test_ignores_test_source_reads(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _write_fake_repo(
                root,
                "qemutests/testsrc_audit.py",
                (
                    "import re\n"
                    "from pathlib import Path\n"
                    "def check(root: Path) -> None:\n"
                    "    src = (root / 'hosttests/cases/test_x.c').read_text()\n"
                    "    assert 'TEST_ENTRY' in src\n"
                    "    src2 = (root / 'kernel/selftest/test_y.c').read_text()\n"
                    "    assert re.search(r'PASS', src2)\n"
                ),
            )
            proc = _run_audit(root)
            self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)

    def test_ignores_byte_identity_comparison_on_prod_header(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _write_fake_repo(
                root,
                "qemutests/staged_header.py",
                (
                    "from pathlib import Path\n"
                    "def check(root: Path) -> None:\n"
                    "    staged = (root / 'build/x/headers/manifest').read_text()\n"
                    "    assert 'usr/include/uapi/fb.h' not in staged\n"
                    "    same = (root / 'kernel/include/uapi/fb_test.h').read_bytes()\n"
                    "    assert same == same\n"
                ),
            )
            proc = _run_audit(root)
            self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)

    def test_flags_prod_read_and_assert_in_same_function(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _write_fake_repo(
                root,
                "qemutests/pin_audit.py",
                (
                    "import re\n"
                    "from pathlib import Path\n"
                    "def check(root: Path) -> None:\n"
                    "    src = (root / 'kernel/mm/pmm.c').read_text()\n"
                    "    assert re.search(r'pmm_alloc', src)\n"
                ),
            )
            proc = _run_audit(root)
            self.assertEqual(proc.returncode, 1, proc.stdout + proc.stderr)
            self.assertIn("qemutests/pin_audit.py:4", proc.stdout + proc.stderr)
```

- [ ] **Step 2: 跑测试确认失败**

```bash
cd /home/aagu/OS01 && python3 -m unittest qemutests.test_assertion_policy_audit -v 2>&1 | tail -30
```

Expected: 前三条 **FAIL**（当前门禁会误报），第四条 PASS。

- [ ] **Step 3: 实现排除规则**

把 `qemutests/assertion_policy_audit.py` 的 `PROD_DIRS` 段改为：

```python
PROD_DIRS = ("kernel", "boot", "user", "libc", "runtime", "include")
# Build output and test sources are NOT production source: reading them
# cannot be a source-text pin (they are artefacts or test code, not the
# product whose behaviour the assertion is supposed to protect).
NON_PROD_PATHS = (
    "build/",
    "hosttests/",
    "kernel/selftest/",
    "user/systest/",
    "runtime/selftest/",
)
```

`_is_prod_string()` 改为：

```python
def _is_prod_string(s: str) -> bool:
    norm = s.replace("\\", "/").lstrip("./")
    for excluded in NON_PROD_PATHS:
        if norm.startswith(excluded) or ("/" + excluded) in norm:
            return False
    for d in PROD_DIRS:
        if norm == d or norm.startswith(d + "/") or ("/" + d + "/") in norm:
            return True
    return False
```

新增二进制模式判定：

```python
def _is_binary_open(call: ast.Call) -> bool:
    mode_node: ast.AST | None = None
    if len(call.args) >= 2:
        mode_node = call.args[1]
    else:
        for kw in call.keywords:
            if kw.arg == "mode":
                mode_node = kw.value
                break
    if isinstance(mode_node, ast.Constant) and isinstance(mode_node.value, str):
        return "b" in mode_node.value
    return False
```

`_collect_read_helpers()` 的返回值从 `{name: param_index}` 改为 `{name: (param_index, is_text)}`：

```python
def _collect_read_helpers(tree: ast.AST) -> dict[str, tuple[int, bool]]:
    """Return {func_name: (param_index, is_text)} for helpers that directly read a path param."""
    helpers: dict[str, tuple[int, bool]] = {}
    for node in ast.walk(tree):
        if not isinstance(node, (ast.FunctionDef, ast.AsyncFunctionDef)):
            continue
        params = [a.arg for a in node.args.args]
        if not params:
            continue
        for sub in ast.walk(node):
            if not isinstance(sub, ast.Call):
                continue
            fn = (
                sub.func.id
                if isinstance(sub.func, ast.Name)
                else (sub.func.attr if isinstance(sub.func, ast.Attribute) else "")
            )
            target_expr: ast.AST | None = None
            is_text = False
            if fn == "read_text" and isinstance(sub.func, ast.Attribute):
                target_expr = sub.func.value
                is_text = True
            elif fn == "read_bytes" and isinstance(sub.func, ast.Attribute):
                target_expr = sub.func.value
                is_text = False
            elif fn == "open" and sub.args and not _is_write_open(sub):
                target_expr = sub.args[0]
                is_text = not _is_binary_open(sub)
            if isinstance(target_expr, ast.Name) and target_expr.id in params:
                helpers[node.name] = (params.index(target_expr.id), is_text)
                break
    return helpers
```

在 `scan_python_file()` 里：**删掉 `read_bytes` 分支**（字节比对是构建产物一致性契约，不是源码文本钉），把 helper 分支改成解包：

```python
            if fn == "read_text" and isinstance(node.func, ast.Attribute):
                if _expr_has_prod_path(node.func.value, env):
                    prod_reads.append((node.lineno, "read_text() on production path"))
            elif fn == "open" and node.args and not _is_write_open(node) and not _is_binary_open(node):
                if _expr_has_prod_path(node.args[0], env):
                    prod_reads.append((node.lineno, "open() on production path"))
            elif isinstance(node.func, ast.Name) and node.func.id in read_helpers:
                idx, is_text = read_helpers[node.func.id]
                if is_text and idx < len(node.args) and _expr_has_prod_path(node.args[idx], env):
                    prod_reads.append(
                        (node.lineno, f"{node.func.id}() on production path")
                    )
```

- [ ] **Step 4: 跑测试确认通过**

```bash
cd /home/aagu/OS01 && python3 -m unittest qemutests.test_assertion_policy_audit -v 2>&1 | tail -15
```

Expected: 全部 PASS。

- [ ] **Step 5: 对全仓跑门禁，确认误报消失且真实钉仍被捕获**

```bash
cd /home/aagu/OS01 && python3 - <<'PY'
import sys
sys.path.insert(0, '.')
from qemutests.assertion_policy_audit import iter_python_files, scan_python_file, REPO_ROOT
hits = []
for path, rel in iter_python_files(REPO_ROOT, ('qemutests', 'tools')):
    for lineno, detail in scan_python_file(path, rel):
        hits.append((rel, lineno, detail))
for h in sorted(hits):
    print(f'{h[0]}:{h[1]}: {h[2]}')
print('TOTAL', len(hits))
PY
```

Expected: 恰好 **16** 个文件被报告。必须包含 `arch10_capacity_audit.py`、`gui_build_audit.py`、`syscall_boundary_audit.py`、`aarch64_boot_logo.py`、`aarch64_smp_test.py`、`driver_model_boundary_audit.py`、`intr_dispatch_audit.py`、`test_context_facade.py`、`test_kernel_sanitizers.py`、`test_doom_build_contract.py`、`test_build_incremental.py`、`test_monitor_runner.py`、`test_arch10_capacity_runner.py`、`test_intr_dispatch_audit.py`、`test_x86_intr_fault.py`、`test_brk_source_scan.py`；**不得**包含 `kernel_runtime_link_test.py`、`tools/tests/scan_tests.py`、`tools/tests/test_kernel_headers.py`。

若总数不是 16，**停下核对** `_is_prod_string()` 的排除前缀是否漏了路径；不要用豁免掩盖。

- [ ] **Step 6: 确认门禁本身仍然 fail-closed**

```bash
cd /home/aagu/OS01 && python3 qemutests/assertion_policy_audit.py --repo-root /home/aagu/OS01 --exemptions /home/aagu/OS01/config/assertion-exemptions.json; echo "exit=$?"
```

Expected: `assertion-policy-audit: PASS`，`exit=0`。

- [ ] **Step 7: 提交**

```bash
cd /home/aagu/OS01 && git add qemutests/assertion_policy_audit.py qemutests/test_assertion_policy_audit.py
git commit -m "test(policy): exclude build artifacts and test sources from the pin gate"
```

---
## Task 2: 删除 brk 源码扫描链

**Files:**
- Delete: `qemutests/test_brk_source_scan.py`（3 个用例 + 1 条 catalog 条目）
- Modify: `hosttests/cases/test_brk_pages.c`（删 4 个源码扫描函数 + 对应 `TEST_ENTRY`）
- Create: `hosttests/cases/test_sys_brk_dispatch.c`（新的 host 行为测试）
- Modify: `hosttests/mk/memory.mk`（新测试的链接规则）
- Modify: `config/test-catalog.json`、`mk/generated/test-harness-modules.mk`、`config/test-ci-schedule.json`（`make regen-test-catalog` 生成）

**Interfaces:**
- Consumes: Task 1
- Produces: 新 host 测试 id `test_sys_brk_dispatch`；`hosttests/mk/memory.mk` 新增 `$(TEST_BLD)/test_sys_brk_dispatch.elf` 链接目标

**背景**：`hosttests/cases/test_brk_pages.c` 尾部有 4 个函数用 `slurp_file()` 读 `kernel/syscall/sys_mm.c` 与 `kernel/arch/x86_64/intr/trap.c` 并做字面量匹配；`qemutests/test_brk_source_scan.py` 存在的唯一目的就是测试这 4 个扫描函数自身。**当前没有任何测试执行 x86 的 `SYS_brk` 派发器**（host 侧是桩，`hosttests/cases/test_syscall_dispatch.c:17`），所以派发契约（发布 `mm_set_brk` 写回的值而非请求地址）是真实缺口，必须用行为测试补上。

- [ ] **Step 1: 写新的 host 行为测试**

创建 `hosttests/cases/test_sys_brk_dispatch.c`，头部元数据：

```c
/* @os01-test
 * id: test_sys_brk_dispatch
 * layer: host
 * subsystem: memory
 * timing: strict
 * tier: nightly
 * mock: mm-brk
 * isolation: none
 * scenarios: []
 */
/*
 * test/cases/test_sys_brk_dispatch.c — the x86 SYS_brk dispatcher contract.
 *
 * Replaces the source-text scan that used to grep kernel/syscall/sys_mm.c
 * for 'case SYS_brk: {' and 'syscall_result = result'.  The production
 * dispatcher TU is LINKED here, so the contract is observed by running it:
 * the handler must delegate to mm_set_brk() and must publish the value
 * mm_set_brk() wrote through the caller's result pointer.
 */
```

实现要点（`mm_set_brk` 的 mock 写法照抄 `hosttests/cases/test_brk_pages.c` 里既有的那份）：

1. 先读 `kernel/syscall/sys_mm.c` 拿到 `sys_brk` 的**真实签名**，照抄声明，不要猜。
2. 用例 A（成功路径）：mock 的 `mm_set_brk` 写入 `*result = 0x1234`，断言 `sys_brk` 返回 0 **且** `*result == 0x1234`——即派发器发布的是 `mm_set_brk` 写回的值，不是请求地址。
3. 用例 B（失败路径）：mock 让 `mm_set_brk` 写 `*result = -ENOMEM`，断言 `sys_brk` 返回 `-ENOMEM`。
4. 用例 C（所有权）：断言调用后 `mm->end_brk` 未被派发器改写（该字段只能由 `mm_set_brk` 拥有）。

- [ ] **Step 2: 在 `hosttests/mk/memory.mk` 加链接规则**

照抄 `$(TEST_BLD)/test_brk_pages.elf` 的形状，把 `kernel/syscall/sys_mm.c` 编成 `sys_mm_production.o` 加进链接行，并带上它 `#include` 到的、mock 未覆盖的依赖。逐个确认 `hosttests/mk/memory.mk` 里已有对应 mock。

- [ ] **Step 3: 跑新测试**

```bash
cd /home/aagu/OS01 && REALPATH=$(echo "$PATH" | tr ':' '\n' | grep -v 'minimax/shims' | paste -sd:)
PATH="$REALPATH" make test-host 2>&1 | grep -iE 'sys_brk_dispatch|FAIL|ERROR' | head -20
```

Expected: 新测试 PASS。若链接缺符号，按错误信息补 mock 或补源文件。

- [ ] **Step 4: 删掉 4 个源码扫描函数**

在 `hosttests/cases/test_brk_pages.c` 中删除：`test_sys_brk_calls_mm_set_brk`、`test_sys_brk_returns_result_on_success`、`test_heap_fault_does_not_demand_map`、`test_heap_fault_resolves_cow_for_committed_range`，以及它们的 4 条 `TEST_ENTRY`。

**同时删除**只为它们存在的辅助代码：`slurp_file()`、`source_contains()`、`source_contains_in_case()`、`find_within()`、`line_is_active_code()`、`kernel_source_path()`（若还有别的函数用 `kernel_source_path()` 则保留它）。

删完后更新文件头注释：`Strategy C (Hybrid) — production-linked mm_set_brk via hosttests/mock/brk/ + source-level inspection of trap.c.` 这句不再成立，要改写。

- [ ] **Step 5: 删掉 `qemutests/test_brk_source_scan.py`**

```bash
cd /home/aagu/OS01 && git rm qemutests/test_brk_source_scan.py
```

- [ ] **Step 6: 重新生成 catalog 并验证**

```bash
cd /home/aagu/OS01 && make regen-test-catalog && make check-test-catalog && tools/tests/os01-test check
```

Expected: catalog 无漂移；`test_brk_source_scan` 条目消失，`test_sys_brk_dispatch` 出现；**确认 `mk/generated/test-dispatch.mk` 的 suite 派发行逐字节未变**（`git diff --stat mk/generated/test-dispatch.mk` 应为空）。

- [ ] **Step 7: 跑 host 测试确认无回归**

```bash
cd /home/aagu/OS01 && REALPATH=$(echo "$PATH" | tr ':' '\n' | grep -v 'minimax/shims' | paste -sd:)
PATH="$REALPATH" make test-host 2>&1 | tail -5
```

Expected: `make` 退出码 0。

- [ ] **Step 8: 提交**

```bash
cd /home/aagu/OS01 && git add -A hosttests/ qemutests/ config/ mk/generated/
git commit -m "test(memory): observe the SYS_brk dispatcher instead of grepping it"
```

---

## Task 3: 删除 C 侧已被行为测试覆盖的源码钉

**Files:**
- Modify: `hosttests/cases/test_fork_user_map.c`（删 2 个函数 + 2 条 `TEST_ENTRY`）
- Modify: `hosttests/cases/test_boot_contract_cpu_prepare.c`（删 1 个函数 + 1 条 `TEST_ENTRY`）
- Modify: `hosttests/cases/test_boot_contract_softirq.c`（删 1 个函数 + 1 条 `TEST_ENTRY`）

**Interfaces:**
- Consumes: 无
- Produces: 无新接口

**裁决依据（逐条）**：

| 待删函数 | 已被谁覆盖 |
|---|---|
| `test_fork_user_map.c::test_fork_mm_copy_source_layout` | `kernel/selftest/test_x86_fork_lifecycle.c` 真实执行 arch fork 符号；`hosttests/cases/test_sched_fork.c:288/326/354/417` 链接真实 `kernel/sched/fork.c` |
| `test_fork_user_map.c::test_do_fork_releases_task_on_oom` | `kernel/selftest/test_x86_fork_lifecycle.c:519-527` 注入 `SCHED_FORK_TEST_CLONE_A`→`-ENOMEM` 与 `SCHED_FORK_TEST_PUBLISH_B`→`-EINVAL`，断言所有 `resource_delta[i] == 0`；`test_sched_fork.c:417` 断言 discard 恰好一次 + `files_unpin` 一次 |
| `test_boot_contract_cpu_prepare.c::test_cpu_prepare_source_contract` | 同文件 L154-410 的执行器测试 + `test_smp_boot_unified.c:396-397`（真实 `kernel/core/smp.c` 链接，断言 `subsys_calls == 1` 且 `hook_seq < subsys_seq`） |
| `test_boot_contract_softirq.c::test_softirq_aarch64_source_contract` | 同文件 L27 的 wipe 复现测试（断言 `softirq_vector[0].action == NULL`）+ `hosttests/cases/test_softirq_claim.c:11`（链接真实 `kernel/intr/softirq.c`）+ `kernel/selftest/test_aarch64_sched_tick.c` |

**注意**：删的是**源码文字匹配**的部分。删除前逐个确认函数体里**没有**夹带行为断言（例如 `test_cpu_prepare_source_contract` 若混有对 `subsys_calls` 的运行时断言，要保留那部分）。

- [ ] **Step 1: 逐个函数读源码，划定删除边界**

```bash
cd /home/aagu/OS01 && grep -n 'test_fork_mm_copy_source_layout\|test_do_fork_releases_task_on_oom' hosttests/cases/test_fork_user_map.c
grep -n 'test_cpu_prepare_source_contract' hosttests/cases/test_boot_contract_cpu_prepare.c
grep -n 'test_softirq_aarch64_source_contract' hosttests/cases/test_boot_contract_softirq.c
```

记录每个函数体内**纯文本匹配**的行与**行为断言**的行，只删前者。

- [ ] **Step 2: 删除源码匹配部分与对应 TEST_ENTRY**

- [ ] **Step 3: 确认覆盖方在跑**

```bash
cd /home/aagu/OS01 && REALPATH=$(echo "$PATH" | tr ':' '\n' | grep -v 'minimax/shims' | paste -sd:)
PATH="$REALPATH" make test-host 2>&1 | tail -5
grep -rn 'test_x86_fork_lifecycle' hosttests/mk/*.mk mk/components/run.mk | head -5
```

若该 selftest 只在 `make KERNEL_SELFTEST=1 test-kernel-selftest` 下跑，则在 changelog 里注明覆盖方是内核自测层。

- [ ] **Step 4: 提交**

```bash
cd /home/aagu/OS01 && git add hosttests/
git commit -m "test(host): drop source-grep pins already covered by behaviour tests"
```

---

## Task 4: 用真实行为测试替换 arch 层缺口

**Files:**
- Create: `hosttests/cases/test_smp_failure_snapshot.c`（SMP 失败快照的零进度填充 + `status < 0` 守卫）
- Create: `hosttests/cases/test_fork_ring0_reject.c`（ring0 fork 拒绝 + CPL0 信号挂起）
- Modify: `hosttests/mk/sched.mk`（新测试链接规则）
- Modify: `hosttests/mock/`（按需补 mock）

**Interfaces:**
- Consumes: Task 3
- Produces: 新 host 测试 id `test_smp_failure_snapshot`、`test_fork_ring0_reject`

**缺口清单（被钉的代码从未被 host 链接，所以无观测）**：

| 缺口 | 被钉的不变量 |
|---|---|
| SMP 失败快照（x86 + aarch64 各一） | 请求失败时 `requested/online=0/online_mask=0` 必须先被填好再进 `x86_smp_fail()`；aarch64 侧 `status < 0` 的守卫必须在 `progress_mask(...)` 之前 |
| ring0 fork 拒绝 | `arch_fork_validate` 对 `cs & 3 != 3`（ring0）与 `!parent->mm` 必须返回 `-EINVAL` |
| CPL0 信号挂起 | `arch_do_signal_delivery` 在 CPL0 时保持信号 pending，不向用户态交付 |

- [ ] **Step 1: 确认被钉代码的可链接性**

```bash
cd /home/aagu/OS01 && grep -n 'arch_fork_validate\|arch_do_signal_delivery' kernel/include/arch/*.h kernel/arch/x86_64/sched/fork.c kernel/arch/x86_64/intr/trap.c | head -20
grep -rn 'x86_smp_fail\|a64_smp_fail\|smp_status_fail' kernel/include/ kernel/arch/ | head -20
```

如果这些符号所在的 TU 依赖大量内核全局（页表、percpu、TSS），**不要试图整体链接**——改为提取可测的最小集合：若 `arch_fork_validate` 只做入参检查，把它链接进来只需极少 mock；若它内联在别处，则在 `hosttests/mock/` 下提供同签名的 mock 并**只链接其依赖的最小集合**。

- [ ] **Step 2: 为「fork ring0 拒绝」写 host 行为测试**

创建 `hosttests/cases/test_fork_ring0_reject.c`（`@os01-test` id `test_fork_ring0_reject`）：

1. 构造 `parent->mm == NULL` 的任务，调用 `arch_fork_validate()`，断言返回 `-EINVAL`。
2. 构造 `cs & 3 != 3`（ring0）的调用者上下文，断言返回 `-EINVAL`。
3. 构造 ring3 + 有效 `parent->mm`，断言返回 0（正向对照，证明断言非恒真）。

- [ ] **Step 3: 为「SMP 失败快照」写 host 行为测试**

创建 `hosttests/cases/test_smp_failure_snapshot.c`（id `test_smp_failure_snapshot`）：

1. 调用失败上报入口（x86 与 aarch64 各一条），断言快照里 `requested == cpu_count`、`online == 0`、`online_mask == 0`。
2. 断言 `status < 0` 时进度掩码**不**被更新为 `result.online`（即守卫生效）。

- [ ] **Step 4: 链接规则与 mock**

在 `hosttests/mk/sched.mk` 加 `$(TEST_BLD)/test_fork_ring0_reject.elf` 与 `$(TEST_BLD)/test_smp_failure_snapshot.elf` 两条规则，形状照抄同文件里已有的 `$(TEST_BLD)/test_sched_fork.elf`。

- [ ] **Step 5: 跑测试**

```bash
cd /home/aagu/OS01 && REALPATH=$(echo "$PATH" | tr ':' '\n' | grep -v 'minimax/shims' | paste -sd:)
PATH="$REALPATH" make test-host 2>&1 | tail -6
```

Expected: 新增两个 host 二进制全绿，`make` 退出码 0。

- [ ] **Step 6: 重新生成 catalog 并提交**

```bash
cd /home/aagu/OS01 && make regen-test-catalog && make check-test-catalog
git add -A hosttests/ config/ mk/generated/
git commit -m "test(host): cover arch SMP snapshot and fork validation by behaviour"
```

---
## Task 5: 消除 Python 侧源码钉（批量 A）

**Files:**
- Modify: `qemutests/test_kernel_sanitizers.py`（10 → 2 个用例）
- Modify: `qemutests/test_doom_build_contract.py`（删 3 个用例）
- Modify: `qemutests/test_build_incremental.py`（删 1 个用例）
- Modify: `qemutests/test_monitor_runner.py`（删 1 个用例）
- Modify: `qemutests/test_arch10_capacity_runner.py`（删 1 个用例）
- Create: `qemutests/harness/build_probe.py`

**Interfaces:**
- Consumes: Task 1
- Produces: `qemutests/harness/build_probe.py` 提供 `make_var(repo_root: Path, makefile: str, var: str, *extra: str) -> str` 与 `make_dry_run(repo_root: Path, *targets: str, extra: list[str] | None = None) -> str` |

**关键约束——门禁是文件级判定**：只要文件里**任何一处**读取生产源码，整个文件就被报告。所以本任务必须把每个文件里的**全部**生产读取清空，而不是只删掉被钉的那几条断言。各文件当前的生产读取清单：

| 文件 | 生产读取点 | 处置 |
|---|---|---|
| `test_kernel_sanitizers.py` | L94/L107/L114/L120/L128/L132/L138/L141/L148/L151/L156/L161（全部经 `read()` helper 读 `kernel/Makefile`、`kernel/arch/x86_64/head.S`、`kernel/kasan/*`、`kernel/memory/slab.c`、`kernel/percpu/percpu.c`、`kernel/core/main.c`、`kernel/include/kasan/kasan.h`） | 13 处全部替换 |
| `test_doom_build_contract.py` | L239（`ENGINE_MK`）、L377/L385/L386（`APP_MK`/`ENGINE_MK`） | 4 处全部替换。**注意** `manifest_revision()` 读的 `MANIFEST` 与 `unit_list()` 读的 `SOURCES_MK` 指向 `thirdpart/`，不是生产路径，可保留 |
| `test_build_incremental.py` | L862（`kernel/Makefile`） | 只有这 1 处是生产路径；其余 15 处读的是 `build/x86_64-clang/**` 构建产物，已被门禁排除 |
| `test_monitor_runner.py` | L148/L149（`user/terminal/terminal_display.c`、`terminal.c`） | 2 处，随该用例一起删 |
| `test_arch10_capacity_runner.py` | L206（`kernel/Makefile`） | 1 处，随该用例一起删 |

### 5.1 `test_kernel_sanitizers.py`：9 个静态钉 → 1 个产物检查

**替换手段**：读**构建产物**（允许钉），不读源码。

新用例 `test_sanitizer_build_artifacts_match_contract`：

1. 用 `make -n KERNEL_UBSAN=1`（或读 `build/<profile>/` 下的 flags stamp / 编译命令日志），从**评估后的 make 变量**取到 `-fsanitize=undefined`、`-fno-sanitize=object-size`、`-fno-sanitize=alignment`、`-DOS01_UBSAN=1`；KASAN 侧取 `-fsanitize=kernel-address`、`-mllvm -asan-globals=0`、`-mllvm -asan-stack=0`、`-DOS01_KASAN=1`。
2. 断言 variant slug 为 `san-ubsan` / `san-kasan`（从 `make -n` 的输出目录或 `KERNEL_VARIANT` 变量取）。
3. 断言 `head.S` 的影子表与 `kasan/kasan.h` 的几何常量一致——**改用编译期探针**：写一个临时 TU，`#include <kasan/kasan.h>`，`_Static_assert(KASAN_SHADOW_OFFSET == 0xdffffc0000000000UL, ...)`，`_Static_assert(KASAN_ZERO_FRAME_PA == 0x200000UL, ...)`，用 `clang -fsyntax-only -I kernel/include` 编译。
4. 断言 `percpu_init_bsp_early()` 与 `arch_set_percpu_base(&bsp_boot_percpu)` 的调用关系——**改用 ELF**：用 `llvm-nm` 看 `kernel.elf` 里 `arch_set_percpu_base` 与 `percpu_init_bsp_early` 是否都被引用。

**保留**：`test_knobs_validated_and_whitelisted`、`test_variant_slugs_rekey_artifacts`、`test_aarch64_profile_rejects_sanitizers` 这 3 个**也是源码钉**（读 `mk/project.mk` 与 profile `.mk`）——按同样思路改成「评估后的 make 变量」断言。
**保留** `SanitizerLiveProbe.test_probe_reports_and_panics`（真实 QEMU 行为，opt-in）。

最终文件应为 **2 个用例**：`test_sanitizer_build_artifacts_match_contract`（合并全部静态契约）+ live probe。

### 5.2 `test_doom_build_contract.py`：删 3 个源码钉用例

| 待删用例 | 钉住的内容 | 替代 |
|---|---|---|
| `test_engine_profile_gate` | `user/doom/engine.mk` 的 `$(filter userland,$(PROFILE_CAPABILITIES))` 字面量 + profile 的 capability 列表 | **保留 `make -n PROFILE=aarch64-clang user` 的行为断言**（该用例已有），删掉两处文本断言 |
| `test_parallel_adapter_headers_ready` | `user/doom/app.mk` 里的 `$(DOOM_SOURCE_STAMP)` 字面量 | 改用 `make -n` 的**依赖图**：输出里 adapter 对象必须依赖 source stamp 文件 |
| `test_adapter_engine_dimensions_match` | `app.mk` / `engine.mk` 里的 `DOOMGENERIC_RESX=320` / `DOOMGENERIC_RESY=200` 字面量 | 改用 `make -n` 的**编译命令行**：必须含 `-DDOOMGENERIC_RESX=320` 与 `-DDOOMGENERIC_RESY=200` |

前两个用例可**合并进已有用例**（`test_engine_source_inventory` 与 `test_final_elf_link`），不新增用例数。

### 5.3 `test_build_incremental.py`：删 `test_production_kernel_makefile_tracks_assembly_and_trampoline_deps`

**替换为行为**：touch `kernel/arch/x86_64/trampoline.S`（或 `kernel/arch/x86_64/head.S`）后跑 `make`，断言 `kernel.bin` 被重新链接。该文件已有 `test_consumed_header_rebuilds_dependents` 与 `test_same_mtime_changed_content_invalidates` 等行为测试，照抄其构建夹具。

### 5.4 `test_monitor_runner.py`：删 `test_strip_matches_the_terminal_record_emitters`

该用例钉的是 `user/terminal/terminal_display.c` 的 `"[term-present] version=1 "` 与 `user/terminal/terminal.c` 的 `"[term-probe] wakes/s="` 字面量。

**先查证再决定**：

```bash
cd /home/aagu/OS01 && ls user/terminal/ && grep -rn 'term-present\|term-probe' user/terminal/*.h 2>/dev/null | head
ls docs/terminal* docs/terminal/ 2>/dev/null
```

- 若 `user/terminal/` 已有共享的记录格式头 → **编译期探针**：临时 TU `#include` 该头，用 `sizeof` / `_Static_assert` 证明记录前缀长度与 monitor 侧常量一致；monitor 侧的正则则改成从**同一头文件派生的常量**比对。
- 若没有共享头 → **改判结构不变量**：`policy_ref` 指向 `docs/terminal/` 下的终端协议文档（先确认该文档写明了这两条记录格式）。

### 5.5 `test_arch10_capacity_runner.py`：删 `test_normal_build_excludes_fixture`

**替换为构建图检查**：`make -n`（或读 `build/<profile>/kernel/` 的实际 .o 列表），断言普通构建的产物里**没有** `arch10_capacity_fixture.o`。

- [ ] **Step 1: 新建 `qemutests/harness/build_probe.py`**

```python
"""Helpers to read BUILD OUTPUT instead of build-script source text.

Every helper returns evaluated make values or artefact listings, never the
text of a Makefile: asserting on a Makefile's literal spelling is a
source-text pin (docs/testing/testing-policy.md §7).
"""
from __future__ import annotations

import subprocess
import tempfile
from pathlib import Path


def make_var(repo_root: Path, makefile: str, var: str, *extra: str) -> str:
    """Return the evaluated value of a make variable (empty string if unset)."""
    with tempfile.TemporaryDirectory(prefix="make-var-") as tmp:
        probe = Path(tmp) / "probe.mk"
        probe.write_text(
            "include " + str(Path(makefile).resolve()) + "\n"
            "print-%: ; @echo $($*)\n",
        )
        proc = subprocess.run(
            ["make", "--no-print-directory", "-f", str(probe), f"print-{var}", *extra],
            cwd=repo_root, capture_output=True, text=True, check=False,
        )
        return proc.stdout.strip()


def make_dry_run(repo_root: Path, *targets: str, extra: list[str] | None = None) -> str:
    """Return the `make -n` output for the given targets."""
    proc = subprocess.run(
        ["make", "--no-print-directory", "-n", *targets, *(extra or [])],
        cwd=repo_root, capture_output=True, text=True, check=False,
    )
    return proc.stdout + proc.stderr
```

先确认仓库是否已有 `print-%` 约定（若有则优先用现成的）：

```bash
cd /home/aagu/OS01 && grep -rn 'print-%' mk/ Makefile kernel/Makefile user/Makefile 2>/dev/null | head
```

- [ ] **Step 2: 改 `test_kernel_sanitizers.py`**

按 5.1 合并为 1 个产物/编译探针用例 + live probe。

```bash
cd /home/aagu/OS01 && python3 -m unittest qemutests.test_kernel_sanitizers -v 2>&1 | tail -20
```

Expected: `Ran 2 tests ... OK`（live probe 被 skip）。

- [ ] **Step 3: 改 `test_doom_build_contract.py`**

```bash
cd /home/aagu/OS01 && python3 -m unittest qemutests.test_doom_build_contract -v 2>&1 | tail -20
```

Expected: `Ran 15 tests ... OK`（18 - 3）。

- [ ] **Step 4: 改 `test_build_incremental.py`**

```bash
cd /home/aagu/OS01 && python3 -m unittest qemutests.test_build_incremental -v 2>&1 | tail -15
```

Expected: `Ran 18 tests ... OK`（19 - 1）。

- [ ] **Step 5: 改 `test_monitor_runner.py`**

```bash
cd /home/aagu/OS01 && python3 -m unittest qemutests.test_monitor_runner -v 2>&1 | tail -15
```

Expected: `Ran 22 tests ... OK`（23 - 1）。

- [ ] **Step 6: 改 `test_arch10_capacity_runner.py`**

```bash
cd /home/aagu/OS01 && python3 -m unittest qemutests.test_arch10_capacity_runner -v 2>&1 | tail -15
```

Expected: `Ran 11 tests ... OK`（12 - 1）。

- [ ] **Step 7: 确认这 5 个文件不再被门禁报告**

重跑 Task 1 Step 5 的脚本，Expected: 这 5 个路径从报告列表里消失。

- [ ] **Step 8: 提交**

```bash
cd /home/aagu/OS01 && git add qemutests/
git commit -m "test(tooling): assert on build outputs instead of build-script text"
```

---

## Task 6: 消除 Python 侧源码钉（批量 B）

**Files:**
- Modify: `qemutests/test_intr_dispatch_audit.py`（`test_gate_dpl_ist_and_type` 改用合成夹具）
- Modify: `qemutests/test_x86_intr_fault.py`（`test_ap_unmasks_nmi_only_after_descriptor_and_ist_setup` 改用 ELF 判序）

**Interfaces:**
- Consumes: Task 1
- Produces: `qemutests/test_x86_intr_fault.py` 新增 `_ap_init_sequence_from_elf(elf: Path) -> list[str]` |

### 6.1 `test_intr_dispatch_audit.py`：用合成夹具替代生产 `trap.c`

该用例读 `kernel/arch/x86_64/intr/trap.c` 来验证审计工具的 DPL/IST 检查。改法：在 `tempfile.TemporaryDirectory()` 里写一份**合成**的 trap.c（含期望的 DPL/IST 形状 + 一个故意违规的变体），跑审计工具，断言它对合成世界报/不报。

合成夹具**不得复制生产源码的内容**——只写触发条件所需的最小形状（例如一段 `set_intr_gate_raw` 调用 + 一个 DPL 值）。

### 6.2 `test_x86_intr_fault.py`：ELF 反汇编判序

被钉的不变量：AP 启动路径里 `ap_init_lapic()` → `lgdt` → `lidt` → `x86_ap_tss_install` → `load_TR` → `lapic_configure_nmi()` 的先后顺序，以及 trampoline 里 `$IA32_GS_BASE` / `wrmsr` / `call` / `hlt` 的先后。

**改法**：

1. 用 `llvm-objdump -d --no-show-raw-insn build/x86_64-clang/kernel/kernel.elf` 取出 `arch_smp_ap_cpu_init` 的反汇编。
2. 在指令序列里定位并断言相对顺序：`lgdt` < `lidt` < `lapic_configure_nmi` 调用。
3. **退化判据**：若 `arch_smp_ap_cpu_init` 被优化内联（`llvm-nm` 查不到独立符号），则改判 `structural-invariant`，`policy_ref` 写 `AGENTS.md#Critical gotchas (x86_64 的 set_intr_gate_raw 只能接汇编桩 / AP 上下文切换通过 cpu->tsh_hw 更新)`，并在 `config/assertion-exemptions.json` 保留该条目。

**先查证再决定**：

```bash
cd /home/aagu/OS01 && make kernel >/dev/null 2>&1; llvm-nm build/x86_64-clang/kernel/kernel.elf | grep -E 'arch_smp_ap_cpu_init|smp_ap_common_entry' | head
llvm-objdump -d --no-show-raw-insn build/x86_64-clang/kernel/kernel.elf | grep -c 'lgdt'
```

- [ ] **Step 1: 查证 ELF 里符号是否存在**

- [ ] **Step 2: 实现 `test_x86_intr_fault.py` 的 ELF 判序**

- [ ] **Step 3: 实现 `test_intr_dispatch_audit.py` 的合成夹具**

- [ ] **Step 4: 跑两个模块**

```bash
cd /home/aagu/OS01 && python3 -m unittest qemutests.test_x86_intr_fault qemutests.test_intr_dispatch_audit -v 2>&1 | tail -15
```

Expected: `Ran 203 tests ... OK`（57 + 147 - 1 = 203，两个模块各减 1）。

- [ ] **Step 5: 提交**

```bash
cd /home/aagu/OS01 && git add qemutests/
git commit -m "test(intr): judge AP ordering from the ELF instead of the source text"
```

---
## Task 7: 审计脚本内部替换（syscall / arch10）

**Files:**
- Modify: `qemutests/syscall_boundary_audit.py`
- Modify: `qemutests/arch10_capacity_audit.py`

**Interfaces:**
- Consumes: Task 5 的 `qemutests/harness/build_probe.py`
- Produces: `qemutests/syscall_boundary_audit.py` 新增 `probe_handler_arch_neutrality(repo_root: Path) -> list[str]`；`qemutests/arch10_capacity_audit.py` 新增 `probe_capacity_limits(repo_root: Path) -> list[str]` |

### 7.1 `syscall_boundary_audit.py`

| 检查 | 现在的做法 | 替换 |
|---|---|---|
| `do_system_call` 里没有业务 switch / `case SYS_` | 读 `trap.c` 文本 | **重定位探针**：`llvm-objdump -r` 读 `kernel/arch/x86_64/intr/trap.o` 的 `do_system_call` 段，其重定位**不得**出现任何 `do_*` handler 符号（只能引用共享派发表）——一旦有人在入口里加 `case SYS_foo: return do_foo(...)`，重定位里就会多出 `do_foo`。**链接期探针**：临时 TU 引用 `kernel/syscall/dispatch.c` 的派发表并断言每个 `SYS_*` 都有非空 handler（`SYS_getpeername` 除外） |
| handler 文件不得含 per-arch 头 / 不得依赖 `pt_regs_t` / 不得访问寄存器字段 | 读 `kernel/syscall/*.c` 文本 | **两架构编译探针**：把每个 handler TU 分别用 x86_64 与 aarch64 的 include 路径编译一次（`-fsyntax-only`），任一架构编译失败即违反——比 grep include 更强 |
| UAPI 定义是完整 `0..87` | 读 `uapi/syscall.h` 文本 | **编译期探针**：临时 TU `#include <uapi/syscall.h>`，用 `_Static_assert(SYS_x == N)` 覆盖每个定义；数量完整性与唯一性由链接期探针覆盖 |
| 派发表键与 UAPI 一致 / trace 名一致 | 读 `dispatch.c` 文本 | **链接期探针**：临时 TU 对每个 `SYS_*` 引用其 handler 符号，链接期未定义即缺表项 |
| 文档表与 UAPI 一致 | 读 `docs/syscall/syscall.md` | **保留**——文档是规范依据，不是生产源码 |

**注意**：`docs/syscall/syscall.md` 的比对不是源码文本钉（`docs/` 不在 `PROD_DIRS` 内）。替换生产源码那几处后，该文件整体就不再被门禁报告。

### 7.2 `arch10_capacity_audit.py`

| 检查 | 替换 |
|---|---|
| `limits.h` 必须定义 `OS01_NOFILE_CAPACITY 16`、不得定义 `NR_CPUS`、必须是纯整数头 | **编译期探针**：临时 TU `#include <config/limits.h>`，`_Static_assert(OS01_NOFILE_CAPACITY == 16, ...)`，`#ifdef NR_CPUS` → `#error`；纯整数性由「该头能在只用整数的 TU 里通过 `-Wall -Wextra -Werror` 编译」证明 |
| 生产与 mock 不得再出现 `#define NR_CPUS` | **保留为结构不变量**（否定式全局约束，单次编译无法证明全树不存在）——见 Task 9 |
| `.gitignore` 不得 blanket 忽略 `*.S` | **保留**——`.gitignore` 不是生产源码，门禁本来就不命中；此检查用 `git check-ignore --no-index`，属构建元数据契约 |
| 源码树无游离 `.o/.bin/.elf/.d` | **保留**——文件系统检查，不读文本 |
| `kernel/Makefile` 的 `ALL_DEPS` 必须消费 `ASM_OBJECTS` 与 trampoline depfile | **行为检查**：touch `kernel/arch/x86_64/trampoline.S` 后跑 `make`，断言 `kernel.bin` 重新链接 |

- [ ] **Step 1: 写 `probe_handler_arch_neutrality()`**

```python
def probe_handler_arch_neutrality(repo_root: Path) -> List[str]:
    """Compile every shared syscall handler for BOTH architectures.

    A handler that includes a per-arch header or touches a register frame
    compiles for one architecture only — so two successful compilations
    prove architectural neutrality without reading any source text.
    """
    errors: List[str] = []
    handlers = sorted((repo_root / "kernel" / "syscall").glob("*.c"))
    with tempfile.TemporaryDirectory(prefix="syscall-boundary-") as tmp:
        for arch in ("x86_64", "aarch64"):
            for handler in handlers:
                cmd = [
                    "clang", "-fsyntax-only", "-Wall", "-Wextra", "-Werror",
                    "-nostdinc", "-I", str(repo_root / "kernel/include"),
                    "-I", str(repo_root / "libc/include"),
                    "-D__x86_64__" if arch == "x86_64" else "-D__aarch64__",
                    str(handler),
                ]
                proc = subprocess.run(cmd, capture_output=True, text=True)
                if proc.returncode != 0:
                    errors.append(
                        f"{handler.relative_to(repo_root)} does not compile for {arch}"
                    )
    return errors
```

**实现注意**：arch 宏与 include 路径要跟 `mk/profiles/<arch>-clang.mk` 里内核真实编译用的保持一致。先取真实编译参数再写探针：

```bash
cd /home/aagu/OS01 && grep -n 'ARCH_CFLAGS\|-D__' mk/profiles/x86_64-clang.mk mk/profiles/aarch64-clang.mk | head -20
```

- [ ] **Step 2: 跑审计确认通过**

```bash
cd /home/aagu/OS01 && python3 qemutests/syscall_boundary_audit.py; echo "exit=$?"
```

Expected: `syscall boundary audit: PASS ...`，`exit=0`。**若探针编不过，先查是探针的编译参数不对还是真的架构泄漏**——不要放宽断言。

- [ ] **Step 3: 写 `probe_capacity_limits()` 并替换 `check_config_limits()`**

- [ ] **Step 4: 把 `check_kernel_makefile_deps()` 换成行为检查**

- [ ] **Step 5: 跑审计确认通过**

```bash
cd /home/aagu/OS01 && python3 qemutests/arch10_capacity_audit.py; echo "exit=$?"
```

Expected: `ARCH-10 capacity audit: PASS`，`exit=0`。

- [ ] **Step 6: 确认门禁不再报告这两个文件**

重跑 Task 1 Step 5 的脚本，Expected: `qemutests/syscall_boundary_audit.py` 消失；`qemutests/arch10_capacity_audit.py` **仍在**（NR_CPUS 退役检查保留为结构不变量，见 Task 9）。

- [ ] **Step 7: 提交**

```bash
cd /home/aagu/OS01 && git add qemutests/
git commit -m "test(audit): prove syscall neutrality and capacity limits by compilation"
```

---

## Task 8: 审计脚本内部替换（gui / logo / aarch64 smp）

**Files:**
- Modify: `qemutests/gui_build_audit.py`
- Modify: `qemutests/aarch64_boot_logo.py`
- Modify: `qemutests/aarch64_smp_test.py`

**Interfaces:**
- Consumes: Task 5 的 `qemutests/harness/build_probe.py`
- Produces: `qemutests/aarch64_boot_logo.py` 新增 `logo_glyph_bits_from_object(obj: Path) -> tuple[int, ...]` |

### 8.1 `gui_build_audit.py`：2 个生产源码钉

| 钉点 | 替换 |
|---|---|
| `user/test_gui_input/app.mk` 的 8 个字面量（`APP_SOURCES :=`、三个 `-I`、`-DLV_CONF_INCLUDE_SIMPLE`、`APP_LDLIBS := -lgui -lgfx`） | **评估后的 make 变量 + 真实编译/链接**：用 `make -f` 求值 `APP_SOURCES` / `APP_CFLAGS` / `APP_LDLIBS`，再用这些值真实编译并链接 `user/test_gui_input/test_gui_input.c`；编译通过即证明这些路径存在且自洽 |
| `user/test_gui_input/gui_input_nonce.h` 的 3 个符号（`gui_input_nonce_is_valid`、`gui_input_nonce_ctl_path`、`GUI_INPUT_NONCE_MAX_CHARS`） | **编译期探针**：临时 TU `#include <gui_input_nonce.h>`，用 `sizeof(&gui_input_nonce_is_valid)` / `sizeof(&gui_input_nonce_ctl_path)` 证明符号公开，`_Static_assert(GUI_INPUT_NONCE_MAX_CHARS > 0, ...)` 证明宏存在。`hosttests/cases/test_gui_input_nonce.c` 已有行为覆盖 |

### 8.2 `aarch64_boot_logo.py`：从编译产物取 glyph 表

当前 `logo_glyph_bits()` 解析 `kernel/driver/logo.c` 的 `glyphs[][]` 表与 `LOGO_GLYPHS` / `GLYPH_ROWS` / `GLYPH_COLS` 宏。

**改法**：从编译产物 `build/aarch64-clang/kernel/kernel/driver/logo.o`（或 `kernel.elf`）读取 `glyphs` 符号的字节：

```python
def logo_glyph_bits() -> tuple[int, ...]:
    """The set-bit count of every wordmark glyph, read from the COMPILED
    driver object (not the source text).

    The wordmark is drawn from the driver's own 5x7 bitmaps, so the
    expected ink/accent pixel counts are derived from the build artefact
    instead of being hard-coded in this suite — and the artefact is an
    allowed pin (docs/testing/testing-policy.md §7).
    """
    ...  # llvm-nm / llvm-objcopy 取出 glyphs 符号的字节
```

实现细节：用 `llvm-nm` 拿到 `glyphs` 符号的地址与大小，用 `llvm-objcopy --dump-section .rodata=<file>` 或 `llvm-objdump -s` 取出 `.rodata` 字节，再按 `GLYPH_ROWS` / `GLYPH_COLS` 切分。**行数与列数也从同一产物取**；若宏被优化掉取不到，则用 `glyphs` 符号的总字节数除以 `LOGO_GLYPHS` 反推行数做校验。

**若产物里取不到**，退化方案：改判 `structural-invariant`，`policy_ref` 指向 `docs/gui/` 下的 logo 规格文档（先确认该文档写明了字形尺寸）。

**注意**：`load_font()` 读的 `kernel/driver/font.psf` 是**二进制字库**，走 `read_bytes()`，按门禁的新口径（字节读不是文本断言）不构成生产源码文本钉，保留即可。

### 8.3 `aarch64_smp_test.py`：ELF 指令序列判 `sync_entry` 顺序

当前 `check_sync_entry_source_order(entry_path)` 读 `kernel/arch/aarch64/intr/entry.S` 文本，检查「保存 `PT_REGS_X0..X30` 的 store 出现在第一次复用 x0-x2 之前」。

**改法**：复用该文件已有的 ELF 读取与 `_decode_aarch64_b32()` 反汇编基础设施——从 `build/aarch64-clang/kernel/kernel.elf` 取出 `el1_sync_entry` 的指令序列，断言：

1. 写入 pt_regs 帧的 `str` 指令全部出现在任何读 `esr_el1` / `far_el1` / `sp_el0` / `elr_el1` / `spsr_el1` 的 `mrs` 指令之前；
2. 任何 `bl <C 符号>`（AAPCS64 参数传递会消费 x0-x2）出现在第 1 条之后。

- [ ] **Step 1: 实现 gui 的 2 个替换**

```bash
cd /home/aagu/OS01 && python3 qemutests/gui_build_audit.py --help 2>&1 | head -20
```

（先看该审计的 CLI 形状，再按同样的 `--root` 风格加探针。）

- [ ] **Step 2: 跑 gui 审计确认通过**

- [ ] **Step 3: 实现 `logo_glyph_bits_from_object()`**

```bash
cd /home/aagu/OS01 && ls build/aarch64-clang/kernel/kernel/driver/logo.o 2>/dev/null || make PROFILE=aarch64-clang kernel 2>&1 | tail -3
llvm-nm build/aarch64-clang/kernel/kernel/driver/logo.o 2>/dev/null | grep -i glyph
```

- [ ] **Step 4: 实现 aarch64 ELF 判序**

```bash
cd /home/aagu/OS01 && llvm-nm build/aarch64-clang/kernel/kernel.elf 2>/dev/null | grep el1_sync_entry
```

- [ ] **Step 5: 跑三个审计确认通过**

- [ ] **Step 6: 确认门禁不再报告这 3 个文件**

重跑 Task 1 Step 5 的脚本，Expected: `qemutests/gui_build_audit.py`、`qemutests/aarch64_boot_logo.py`、`qemutests/aarch64_smp_test.py` 全部消失。

- [ ] **Step 7: 提交**

```bash
cd /home/aagu/OS01 && git add qemutests/
git commit -m "test(gui): derive the wordmark and entry order from build artefacts"
```

---

## Task 9: 豁免清单收口

**Files:**
- Modify: `config/assertion-exemptions.json`

**Interfaces:**
- Consumes: Task 2、5、6、7、8 的全部改动
- Produces: 最终豁免清单 |

**裁决结果（19 → 3~4 条）**：

| 路径 | 裁决 | 依据 |
|---|---|---|
| `qemutests/intr_dispatch_audit.py` | 保留 `structural-invariant` | `AGENTS.md#Critical gotchas (set_intr_gate_raw / DEFINE_INTR_STUB + REGISTER_INTR_HANDLER)` |
| `qemutests/test_context_facade.py` | 保留 `structural-invariant` | `docs/superpowers/plans/2026-11-20-user-context-facade.md` |
| `qemutests/driver_model_boundary_audit.py` | **改判** `structural-invariant` | `docs/driver/driver.md#审计 (ARCH-9 驱动模型)`——该文档 69-83 行逐条列出同样 5 条禁止模式 |
| `qemutests/arch10_capacity_audit.py` | **改判** `structural-invariant` | `docs/smp/smp.md`（第 3 行：boot-time dynamic CPU count, no compile-time CPU cap）——NR_CPUS 退役是否定式全局约束 |
| `qemutests/test_x86_intr_fault.py` | **条件性**：`structural-invariant`（仅当 Task 6 的 ELF 判序不可行时） | `AGENTS.md#Critical gotchas (x86_64 的 set_intr_gate_raw 只能接汇编桩 / AP 上下文切换通过 cpu->tsh_hw 更新)` |
| 其余条目 | **删除** | 钉已被编译探针 / 行为测试 / 构建产物检查替换 |

**注意**：某路径若在 Task 1 之后不再被门禁报告，其豁免条目就是多余的，删掉。**以 Task 1 Step 5 的实际报告列表 `R` 为准**：`R` 里的每个路径都必须在清单里，`R` 之外的路径一律不在清单里。

- [ ] **Step 1: 取当前门禁报告列表 `R`**

重跑 Task 1 Step 5 的脚本。

- [ ] **Step 2: 写最终豁免清单**

`reason_class` 只允许 `structural-invariant`（必须带非空 `policy_ref`）与 `pending`。**本阶段结束时不应再有 `pending`**——若还有，说明对应替换没做完，回到对应 Task 补齐。

- [ ] **Step 3: 验证门禁 fail-closed 且通过**

```bash
cd /home/aagu/OS01 && python3 qemutests/assertion_policy_audit.py --repo-root /home/aagu/OS01 --exemptions /home/aagu/OS01/config/assertion-exemptions.json; echo "exit=$?"
```

Expected: `assertion-policy-audit: PASS`，`exit=0`。

- [ ] **Step 4: 验证「删掉一条豁免就会红」**

```bash
cd /home/aagu/OS01 && python3 - <<'PY'
import json, pathlib, subprocess, sys
p = pathlib.Path('config/assertion-exemptions.json')
orig = p.read_text()
data = json.loads(orig)
data['exemptions'] = data['exemptions'][:-1]
p.write_text(json.dumps(data, indent=2) + '\n')
r = subprocess.run([sys.executable, 'qemutests/assertion_policy_audit.py'],
                 capture_output=True, text=True)
p.write_text(orig)
print('exit=', r.returncode)
print((r.stdout + r.stderr).strip()[:300])
PY
```

Expected: `exit=1` 且输出里出现被删条目的 `file:line`。**这一步证明门禁不是空转**。

- [ ] **Step 5: 提交**

```bash
cd /home/aagu/OS01 && git add config/assertion-exemptions.json
git commit -m "test(policy): adjudicate every pending assertion exemption"
```

---
## Task 10: 表驱动合并（批次 1）

**Files:**
- Modify: `qemutests/test_intr_dispatch_audit.py`（-60）
- Modify: `qemutests/test_gui_runner.py`（-47）
- Modify: `qemutests/test_aarch64_harness.py`（-35）
- Modify: `qemutests/test_run_test_harness.py`（-33）
- Modify: `qemutests/test_x86_intr_fault.py`（-18）

**Interfaces:**
- Consumes: Task 1-9
- Produces: 无新对外接口；方法数下降 |

**规则**：

1. 只合并**同一 class 内、断言调用序列相同**的方法簇（用 AST 骨架法定位）。
2. 差异用参数表承载，用 `subTest(case=...)` 标注。
3. **断言一条不减**：合并前后的断言总数必须相同。
4. 失败粒度从「方法名」变为「方法名[case 名]」——代价写入 changelog。

**模板**：

```python
    def test_network_rejects_bad_transcripts(self) -> None:
        """Every malformed network transcript must be rejected.

        One subTest per transcript shape: the runner must return False for
        each of them (a stale PASS replay, a missing marker, a late panic).
        """
        cases = [
            ("negative-marker", self.CHUNKS_NEGATIVE, {}),
            ("old-pass-replay", self.CHUNKS_OLD_PASS_REPLAY, {}),
            ("missing-shutdown", self.CHUNKS_MISSING_SHUTDOWN, {}),
            ("stale-shutdown", self.CHUNKS_STALE_SHUTDOWN, {}),
            ("failed-summary", self.CHUNKS_FAILED_SUMMARY, {}),
            ("late-panic", self.CHUNKS_LATE_PANIC, {}),
        ]
        for name, chunks, stub_kwargs in cases:
            with self.subTest(case=name):
                tester = self._runner_with(chunks)
                try:
                    self.rt.NetworkServices = lambda: _NetworkStub(**stub_kwargs)
                    self.assertFalse(self.rt.test_network(tester))
                finally:
                    tester.cleanup()
```

- [ ] **Step 1: 写一个辅助脚本定位候选簇**

```bash
cd /home/aagu/OS01 && python3 - <<'PY'
import ast, pathlib, collections

def skeleton(fn):
    seq = []
    for n in ast.walk(fn):
        if isinstance(n, ast.Call):
            f = n.func.id if isinstance(n.func, ast.Name) else (n.func.attr if isinstance(n.func, ast.Attribute) else '')
            seq.append(f)
        elif isinstance(n, (ast.With, ast.Try, ast.For)):
            seq.append(type(n).__name__)
    return tuple(seq)

for rel in ['qemutests/test_intr_dispatch_audit.py', 'qemutests/test_gui_runner.py',
            'qemutests/test_aarch64_harness.py', 'qemutests/test_run_test_harness.py',
            'qemutests/test_x86_intr_fault.py']:
    tree = ast.parse(pathlib.Path(rel).read_text())
    print('===', rel)
    for cls in [x for x in ast.walk(tree) if isinstance(x, ast.ClassDef)]:
        groups = collections.defaultdict(list)
        for fn in [x for x in cls.body if isinstance(x, ast.FunctionDef) and x.name.startswith('test')]:
            groups[skeleton(fn)].append(fn.name)
        for sk, names in sorted(groups.items(), key=lambda kv: -len(kv[1])):
            if len(names) >= 3:
                print(f'  {cls.name}: {len(names)} methods -> {names}')
PY
```

- [ ] **Step 2: 记录合并前的断言总数（基线）**

```bash
cd /home/aagu/OS01 && python3 - <<'PY'
import ast, pathlib
total = 0
for p in sorted(pathlib.Path('qemutests').rglob('test_*.py')):
    tree = ast.parse(p.read_text())
    for x in ast.walk(tree):
        if isinstance(x, ast.Call) and isinstance(x.func, ast.Attribute) and x.func.attr.startswith('assert'):
            total += 1
print('total assertions:', total)
PY
```

把数字记下来（合并后必须**完全相同**）。

- [ ] **Step 3: 逐类合并（每次一个 class）**

每个 class 合并后立刻跑该模块：

```bash
cd /home/aagu/OS01 && python3 -m unittest qemutests.test_intr_dispatch_audit 2>&1 | tail -3
```

Expected: `OK`，且 `Ran N tests` 的 N 按预期下降。

- [ ] **Step 4: 复查断言总数未变（全仓）**

重跑 Step 2 的脚本，Expected: 与基线**完全相同**。

- [ ] **Step 5: 提交**

```bash
cd /home/aagu/OS01 && git add qemutests/
git commit -m "test(harness): merge same-shaped assertions into table-driven cases"
```

---

## Task 11: 表驱动合并（批次 2）

**Files:**: 其余 33 个有候选簇的文件（见设计文档 §5.1 表格）

**Interfaces:**
- Consumes: Task 10
- Produces: 无新对外接口 |

**执行方式与 Task 10 相同**，按文件分组分批做，每组一个提交。

- [ ] **Step 1: 列出批次 2 的文件与候选簇**

重跑 Task 10 Step 1 的脚本（去掉 5 个已做的文件），按可合并数降序排列。

- [ ] **Step 2: 逐文件合并，每组跑一次全量 harness 回归**

```bash
cd /home/aagu/OS01 && REALPATH=$(echo "$PATH" | tr ':' '\n' | grep -v 'minimax/shims' | paste -sd:)
PATH="$REALPATH" make test-harness 2>&1 | tail -8
```

Expected: 全绿。

- [ ] **Step 3: 复查全仓断言总数未变**

重跑 Task 10 Step 2 的脚本，Expected: 与基线相同。

- [ ] **Step 4: 提交**

```bash
cd /home/aagu/OS01 && git add qemutests/
git commit -m "test(harness): extend table-driven cases to the remaining suites"
```

---

## Task 12: 文档同步与全量验证

**Files:**
- Modify: `docs/testing/audit-dispositions.md`
- Modify: `docs/testing/testing-policy.md`
- Modify: `docs/roadmap.md`
- Modify: `docs/changelog.md`
- Modify: `docs/build/build.md`（若静态审计计数变化）
- Modify: `docs/superpowers/specs/2026-12-02-source-pin-elimination-design.md`（补记门禁判定口径的精化）

**Interfaces:**
- Consumes: Task 1-11
- Produces: 文档与代码一致 |

- [ ] **Step 1: 更新 `docs/testing/audit-dispositions.md`**

14 项处置总表的「处置分类」列全部改为已裁决，并补一节记录本阶段的裁决与最终豁免条数。

- [ ] **Step 2: 更新 `docs/testing/testing-policy.md`**

§7 补两点：① 门禁判定口径——构建产物与测试源目录不算生产源码，字节比对不算文本断言；② C 侧的源码扫描同样受 §7 约束（hosttests / user/systest / kernel/selftest 里的源码文本扫描也属禁止钉）。

- [ ] **Step 3: 在 `docs/roadmap.md` 挂未实施项**

「C 侧源码钉 always-on 门禁」——本阶段按用户裁决不做，登记为待办。

- [ ] **Step 4: 写 `docs/changelog.md` 的 2026-12-02 第二阶段条目**

必须包含：净减用例数、豁免从 19 → N 条、表驱动后方法数、失败粒度变粗的代价、C 侧门禁缺位的风险、以及 `rm` shim 的既有环境问题提醒。

- [ ] **Step 5: 全量验证**

```bash
cd /home/aagu/OS01 && make check-test-catalog
tools/tests/os01-test check
python3 qemutests/scenario_catalog.py --check
python3 qemutests/assertion_policy_audit.py --repo-root /home/aagu/OS01 --exemptions /home/aagu/OS01/config/assertion-exemptions.json
REALPATH=$(echo "$PATH" | tr ':' '\n' | grep -v 'minimax/shims' | paste -sd:)
PATH="$REALPATH" make test-host
PATH="$REALPATH" make test-harness
PATH="$REALPATH" make test-static
```

Expected: 全部通过。`make test-harness` 的模块数与方法数会变（方法数下降），**逐条确认没有 FAIL**。

- [ ] **Step 6: 统计最终数字**

```bash
cd /home/aagu/OS01 && python3 - <<'PY'
import json, pathlib, re
cat = json.load(open('config/test-catalog.json'))
print('catalog entries:', len(cat['entries']))
tot = 0
for p in sorted(pathlib.Path('qemutests').rglob('test_*.py')):
    tot += len(re.findall(r'\n\s+def (test_[A-Za-z0-9_]+)', p.read_text()))
print('unittest methods:', tot)
ex = json.load(open('config/assertion-exemptions.json'))['exemptions']
print('exemptions:', len(ex), 'pending:', sum(1 for e in ex if e['reason_class'] == 'pending'))
PY
```

把数字写进 changelog。

- [ ] **Step 7: 提交**

```bash
cd /home/aagu/OS01 && git add -A docs/
git commit -m "docs(test): record the source-pin elimination and case slimming"
```

---

## 完成判据

- [ ] `config/assertion-exemptions.json` 里 **`pending` 条数为 0**，且每条 `structural-invariant` 都有非空 `policy_ref`。
- [ ] 门禁在「删掉任意一条豁免」时必然变红（Task 9 Step 4 已验证）。
- [ ] `hosttests/`、`user/systest/`、`kernel/selftest/` 里不再有源码文本扫描用例。
- [ ] unittest 方法数从 1795 降到约 1431，**全仓断言总数不变**。
- [ ] catalog 条目数 = 452 - 1（`test_brk_source_scan` 删除）+ 新增 host 用例数。
- [ ] `make check-test-catalog` / `os01-test check` / `scenario_catalog --check` / `assertion_policy_audit` / `test-host` / `test-harness` / `test-static` 全绿。

