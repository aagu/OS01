# OS01 测试分层与场景治理规范 (Testing Policy)

本文档定义 OS01 的测试分层职责、命名规范、Mock 边界、生命周期、超时与证据要求，以及新增、合并与删除测试的审查准则。

---

## 1. 测试分层与责任矩阵

OS01 实行多层防护策略，每一层有明确的证明目标与局限性，禁止将一层的结果作为另一层充分通过的依据。

| 测试层级 (`layer`) | 负责证明的目标 | 不足以证明（局限性） | 典型位置 / 载体 |
|---|---|---|---|
| **`host`** | 真实生产代码的边界条件、状态机变迁、错误分支、内存安全与可控并发协议 | 真实物理/虚拟硬件启动、MMIO 时序、硬件中断与 SMP 真实总线接线 | `hosttests/cases/*.c` |
| **`static` / `contract`** | ABI 结构体布局、跨边界符号、依赖隔离、头文件闭包、构建系统命令快照与 dry-run 幂等性 | 代码逻辑在运行时的功能正确性、真实 guest 用户空间行为 | `tools/audit/*.py`、`qemutests/test_*contract.py` |
| **`harness`** | 框架执行器、进程组清理、协议解析、超时防护、输出归档与失败传播链路 | fake/mock 输出所描述的底层内核行为正确性 | `qemutests/test_*runner.py`、`test_harness_*.py` |
| **`kernel_selftest`** | 在真实内核态上下文中验证内部数据结构、锁、调度器机制、MSR 安全与异常处理 | 完整用户态系统调用链、VFS 设备树集成与真实 shell 交互 | `kernel/selftest/*.c` |
| **`systest`** | 在真实用户态进程中端到端验证 syscall ABI、fork/exec/wait、信号与文件描述符语义 | 内核内部不变量（无 syscall 边界暴露）与多机/GUI 交互 | `user/systest/*.c` |
| **`qemu_e2e`** | 完整启动引导、UEFI 握手、ACPI/PCI 枚举、设备中断驱动、文件系统与终端交互端到端走通 | 边缘场景和内部异常路径的穷举覆盖（由 host / selftest 分担） | `qemutests/run_test.py`、`qemutests/tests/*.py` |

---

## 2. 命名与场景标识规范

### 2.1 场景标识 (`scenario id`)
场景标识统一采用三段式小写点分结构：`<component>.<behavior>.<condition>`
- `component`：测试对象所属子系统或模块，例如 `memory`、`fs`、`sched`、`intr`、`drivers`、`net`、`gui`、`terminal`、`monitor`、`libc`、`harness`。
- `behavior`：测试的行为或功能点，例如 `alloc`、`cow`、`dispatch`、`parse`、`timeout`。
- `condition`：触发或约束条件，例如 `oom`、`normal`、`e2big`、`wrap`、`interrupted`。

示例：`memory.cow.fault_write`、`sched.balance.cross_domain`、`harness.supervisor.timeout_cleanup`。

### 2.2 宿主测试文件与二进制
- 源码位于 `hosttests/cases/test_<name>.c`。
- 生成的 ELF 文件位于 `$(TEST_BLD)/test_<name>.elf`。
- 子系统 Makefile 模块位于 `hosttests/mk/<subsystem>.mk`，统一通过 `$(eval $(call register_host_test,<name>,<group>,<acceptance>))` 登记。

---

## 3. Mock 边界与生命周期管理

1. **真实生产代码优先**：
   - 宿主测试必须尽可能直接 host-compile 真实的内核或用户态源码（如 `kernel/fs/vfs.c`、`kernel/sched/fair.c`、`user/terminal/terminal_core.c`）。
   - 仅当源码依赖硬件特定汇编、MMIO 寄存器或复杂外部状态时，才在 `hosttests/mock/` 引入最小 mock 桩。
2. **Mock 隔离原则**：
   - 不同子系统、不同测试场景所需的 mock 头和桩代码严禁污染全局 include 路径。
   - 针对不同宏定义（如 `-DUSER_DEBUG=1` vs 默认）编译的同一源文件必须生成相互隔离的 `.o` 对象，严禁对象复用导致宏污染。
3. **Fixture 生命周期**：
   - 测试进入前必须完成环境初始化（内存池重置、时钟初始时间设定）。
   - 测试退出前必须验证内存泄漏（如 `malloc_balance_zero` 或 `slab_balance_zero`），确保无未释放句柄或跨用例状态残留。

---

## 4. 超时与退出准则

1. **超时设置**：
   - 宿主单元测试单用例超时默认 10 秒；宿主测试批次超时默认 120 秒。
   - 框架测试子模块超时默认 120 秒，全量回归超时默认 1200 秒（可通过环境变量 `FRAMEWORK_MODULE_TIMEOUT` 和 `FRAMEWORK_TOTAL_TIMEOUT` 调整）。
   - QEMU 端到端测试根据 suite 独立配置超时，严禁无 deadline 的死循环阻塞。
2. **退出状态与证据契约**：
   - `protocol-or-legacy`：测试二进制输出结构化测试协议或打印 `PASS` / `Total: N | Passed: N | Failed: 0`，正常退出码为 0。
   - `exit-status`：测试无标准输出，通过退出码 0 表示成功，非 0 表示断言失败。
   - `expected-failure`：负向契约测试，必须退出预期非零状态码（例如框架断言自测 `test_framework_contract.elf` 必须且仅允许退出码 1）。

---

## 5. 重叠审查与变更规范

治理测试重叠（Overlap Governance）时，必须明确区分三种场景：

1. **入口重复 (Entrypoint Redundancy)**：
   - 表现：同一套代码或静态审计在 CI 或单个 Make 命令中被多个 target 重复执行。
   - 处置原则：重构依赖图或 Makefile 目标，仅保留一次规范执行，消除多余调度。
2. **同层重复 (Same-Layer Redundancy)**：
   - 表现：在相同层级内，两个用例具有完全相同的输入集、执行路径、断言条件与故障捕获范围。
   - 处置原则：必须先核验两者是否包含独有断言。若其中一个包含更完备断言，必须先将次要用例的断言迁移吸收，然后将次要用例标记为 `merge` 或 `remove`，并在 `overlap_decision` 中指向合法的 `replacement` 场景 ID。禁止静默删除测试。
3. **跨层覆盖 (Cross-Layer Coverage)**：
   - 表现：Host 测试了算法逻辑边界，QEMU E2E 测试了同一特性的硬件与集成可用性。
   - 处置原则：**保留**。跨层覆盖不是冗余，而是防御深度的体现。场景目录中必须登记 `distinct_risk`，明确说明各层分别能防范的独特失效风险。

---

## 6. 场景目录 (`config/test-scenarios.json`) 维护契约

- 场景目录记录全系统测试场景的设计映射（`schema_version=2`）。
- 每条场景必须声明 `owner` 字段（合法层级之一，默认等于 `primary.layer`），确立该场景的唯一主责层。
- **跨层引用与 `supporting` 规则**：若测试目录 (`config/test-catalog.json`) 中某测试声明 `scenarios: [S]` 且该测试的 `layer != S.owner`，则场景 `S` 的 `supporting` 列表中必须包含对应 `layer` 且附带非空 `distinct_risk` 的条目，说明该层防范的独特失效风险；否则 `scenario_catalog.py --check` 失败。引用不存在的场景 ID 同样失败。
- 所有宿主测试、静态审计工具、框架测试模块以及 guest suite 必须在目录中有对应的映射记录。
- **宿主映射规则**：每个 `host` 层测试目录条目都必须被某条 `host` 层场景认领（该场景的 `primary.selector` 等于该测试 ID），否则视为未登记；规则由 `validate_host_mapping()` 执行，与 CI 的 `test_all_host_tests_mapped` 同源。
- 目录由 `python3 qemutests/scenario_catalog.py --check`（即 `make check-scenarios`）进行持续校验，作为 CI 与构建合规性门禁；`make regen-test-catalog` 在生成后自动执行该校验，漏登记场景在本地当场失败（见 [§8.10](#810-场景目录规则门禁)）。

---

## 7. 断言分层与源码断言治理 (Assertion Policy)

### 7.1 三类断言边界

1. **允许钉 (Allowed Pins)**：
   - 对编译产物、ELF 符号表与节区布局（`llvm-nm`、`llvm-readelf`、`llvm-objdump`）、链接回执（link receipt）的断言。
   - 对独立编译探针（如 `#ifdef` 禁止宏、`sizeof` 未声明符号 compile-fail 探针）的断言。
   - 对运行时真实输出协议（QEMU serial、QMP、hosttest/systest 标准输出与退出码）及配置/目录元数据（`config/*.json`、`Makefile` 构建规则）的断言。
2. **禁止钉 (Forbidden Pins)**：
   - Python 测试或审计脚本通过 `open()` / `read_text()` / `read_bytes()` 读取**生产源码路径**（`kernel/**`、`boot/**`、`user/**`、`libc/**`、`runtime/**`、`include/**`）并对源码文本执行 `re.search`、`re.match`、`re.findall`、`in`、`assertIn` 或 `assertRegex` 等文本匹配断言。
   - 禁止通过源码字符串匹配来验证函数内部实现细节、变量命名、注释或特定语句写法。
3. **结构不变量 (Structural Invariants)**：
   - 仅当某个全局架构约束（例如跨子系统头文件包含边界、特定节区/宏放置规范、编译期无法直接表达的汇编/引导序列顺序）确实无法通过单次编译、链接或运行时测试等价证明时，方可作为结构不变量保留源码扫描。
   - 每一项结构不变量必须指向明确的规范依据（`AGENTS.md` 章节或 `docs/` 设计文档）。

### 7.2 「最弱充分断言」原则

选择断言方式时遵循**最弱充分断言 (Weakest Sufficient Assertion)** 原则：只要更接近真实语义的验证载体足以证明目标不变量，就禁止退化为更脆弱的源码文本匹配：
1. **运行时行为验证**（`host` / `kernel_selftest` / `systest` / `qemu_e2e`）优先于静态产物检查；
2. **编译期与链接期符号/类型检查**（`clang -c`、`llvm-nm`、`llvm-readelf`）优先于构建脚本或源码检查；
3. **构建元数据与依赖图契约**优先于源码文本扫描。

### 7.3 豁免清单格式与门禁 (`config/assertion-exemptions.json`)

由 `qemutests/assertion_policy_audit.py`（挂载为 `make test-assertion-policy` 并纳入 `make test-static`）强制执行 fail-closed 检查：
- 任何命中「读取生产源码 + 文本正则/`in` 断言」模式的 Python 文件若未在 `config/assertion-exemptions.json` 中登记有效豁免，审计立即退出 `1` 并输出 `file:line`。
- 豁免条目 schema：
  ```json
  {
    "schema_version": 1,
    "exemptions": [
      {
        "path": "qemutests/example_audit.py",
        "reason_class": "structural-invariant",
        "policy_ref": "AGENTS.md#... 或 docs/...#...",
        "owner": "subsystem-owner",
        "notes": "可选说明"
      }
    ]
  }
  ```
- 字段约束：
  - `path`：相对于仓库根目录的 POSIX 路径。
  - `reason_class`：仅允许 `"structural-invariant"` 或 `"pending"`。
  - `policy_ref`：当 `reason_class == "structural-invariant"` 时**必须提供且非空**；缺失或为空时审计必须退出 `1`（fail-closed）。
  - `"pending"` 仅用于存量历史条目的过渡登记，需配合 `docs/testing/audit-dispositions.md` 逐步完成替换、豁免裁决或降级清理。
- **当前状态**：清单共 4 条 `structural-invariant` 豁免（逐项依据见 [`audit-dispositions.md`](audit-dispositions.md)）；`no-freeform-console-scrape` 门禁已接入主流程并达到 **0 条 `console-scrape-legacy` 豁免**。
- **元数据与重叠治理（TEST-2 / TEST-3）**：`config/test-bridge.json` 已全部迁移至 `@os01-test` 并彻底退役；`make regen-test-catalog` / `make check-test-catalog` 直接由 `tools/tests/scan_tests.py` 扫描源码生成；`make audit-test-overlap` 校验所有跨层 `supporting[]` 条目的 `distinct_risk` 完整性（当前 634 条场景，缺失数 `0`，645/645 目录条目已绑定场景）；TEST-3 已闭环（全量 schema v2 迁移与防漂移门禁，见 §9.3）。
- **门禁判定的两处补强（2026-12-03）**：
  - **中转读的识别**：`_collect_read_helpers()` 原先只认「读的目标**就是**参数」的 helper（`def _read(rel): return Path(rel).read_text()`），不认「读的目标**由参数除法拼成**」的 helper（`def _read(rel): return (ROOT / rel).read_text()`）——后者的具体路径只在**调用点**才知道，helper 层认不出就等于整条调用点永远不被判定。现已补齐这类 helper 的识别（路径仍在调用点裁决，不在 helper 层猜）。
  - **构建接线不算生产源码**：`kernel/Makefile` 与 `*.mk` 描述的是**构建规则**，按 §7.1 的 allowed 列表（「`Makefile` 构建规则」）可以钉，故不再计入生产源码路径。

---

## 8. 生成式测试目录与派发表（2026-11-14 闭环）

### 本地编写与执行

从仓库内运行 `tools/tests/os01-test`。CLI 只依赖 Python 3 标准库。

```sh
tools/tests/os01-test list --layer host --subsystem fs
tools/tests/os01-test show drivers.usb.boot.readonly
tools/tests/os01-test new host ext2_sparse_read --like test_ext2_bmap
tools/tests/os01-test new qemu init_banner --suite phase-0
make regen-test-catalog
make check-scenarios
tools/tests/os01-test check
tools/tests/os01-test run test_ext2_bmap
tools/tests/os01-test run phase-0.init-pid1
```

宿主骨架从 `--like` 继承子系统、链接组和可用的 mock / 隔离设置。接着填写断言和测试专用 fixture。QEMU 串口骨架支持 `phase-0`，在 `COMPLETION` 中填写完成标记，在 `check_evidence(text)` 中返回失败原因列表，空列表表示证据成立。共享 runner 负责截止时间、进程清理、panic 检查和归档。串口子用例通过自己的 ID 单独执行，复用父 suite 的构建配置和每次运行的私有镜像。两个骨架的占位断言默认失败。

`run` 按目录 ID 执行。使用场景 ID 时，`show` 会列出对应的入口和执行粒度。宿主单测只构建选中二进制及其依赖。QEMU suite 沿用其顶层 Make 入口。`--dry-run` 只打印计划执行的命令。`list`、`show` 和 `run` 支持 `--json`，实际执行的命令、退出码和输出记录在 `test-results/os01-test/` 下的当次目录。

> 规范 [2026-11-14-test-framework-design.md](../superpowers/specs/2026-11-14-test-framework-design.md)，
> 计划 [2026-11-14-test-framework-redesign.md](../superpowers/plans/2026-11-14-test-framework-redesign.md)。
> 闭环记录见 `docs/changelog.md` 2026-11-14 条目。

### 8.1 元数据扫描是唯一入口

每个测试源文件在 `hosttests/cases/test_<name>.c` 里携带 `@os01-test` 元数据块。
`tools/tests/scan_tests.py` 扫描这些块，生成并入库：

| 产物 | 内容 |
|------|------|
| `config/test-catalog.json` | `schema_version=2`，合并源码元数据、legacy 桥条目及忽略清单 |
| `mk/generated/test-dispatch.mk` | SUITE ID 表 + 每个 SUITE 的 flavor 与镜像映射 |
| `mk/generated/test-harness-modules.mk` | harness 模块清单（点分模块路径） |
| `mk/generated/test-link-rules.mk` | 宿主测试的链接规则（按元数据驱动，`ext2_bmap` 作为模板） |
| `mk/generated/test-registry.mk` | 宿主测试注册表 |

生成物首行均带 `# Auto-generated by tools/tests/scan_tests.py — DO NOT EDIT.`。
新增宿主测试时，填写元数据块、配置链接规则，并在 `config/test-scenarios.json` 登记场景。运行 `make regen-test-catalog` 会自动校验场景映射。将生成物随测试一并提交，避免手写 `register_host_test` 或 `TEST_BINS`。

### 8.2 漂移门禁

`make check-test-catalog` 用 `--check-drift` 比对生成物与源，漂移即失败；
`make regen-test-catalog` 重新生成。门禁逻辑本身有单测覆盖
（`qemutests/test_catalog_gen.py`：删除 harness 模块应收缩清单并触发漂移、
改动目录应使漂移检查失败）。

> **已闭环（2026-11-17）**：`check-test-catalog` 已挂进 `.github/workflows/ci.yml` 的
> `harness` job，目录漂移在 PR 阶段即暴露，不再依赖本地
> `make regen-test-catalog` 自觉。接线由 `tools/tests/check_ci_schedule.py` 规则 2b 反向守护：
> harness job 缺 `make check-test-catalog` 即判定漂移。
>
> **为什么这条门禁不可省**：该门禁是生成物的**字节级**比对，而 `make test-harness` 内的
> `test_catalog_gen` / `test_dispatch_generated` / `test_link_rules` 只做**语义级**比对
> （提取字段后 set 比较）。受控扰动实验证实：语义篡改被 harness 捕获，空白/格式级
> 字节漂移只被 `check-test-catalog` 捕获。

### 8.3 六处并行维护收敛为单一源

重构前 SUITE 白名单同时维护在六处：`run.mk` 的 `case` 语句、`TEST_QEMU_FLAVOR` 表、
`TEST_QEMU_IMG` 表、`catalog.mk` TSV、`ci.yml`、`run_test.py` 的 if-elif 链；
`TEST_HARNESS_MODULES` 另有一行手工 append。现在这六处全部由
`mk/generated/test-dispatch.mk` 供给，`run.mk` 改为对 `TEST_QEMU_SUITE_IDS` 做
parse-time 校验，缺失生成片段即硬错误。

### 8.4 legacy 桥只减不增

原 `config/test-bridge.json` 已完成全部 226 条宿主条目迁移并彻底退役——QEMU suite 与
`qemutests/` 下的模块都已迁到 `@os01-test` 源码元数据，桥里不再有任何 suite 行。
**桥只减不增**——新测试必须直接进 `@os01-test` 元数据，不得再往桥里加。

### 8.5 共享测试设施

- `hosttests/mk/framework.mk` 构建共享 `libmock-core.a`，提供注入 / 捕获开关；
  运行时桩迁移到共享 mock profile（`hosttests/mock/profiles.mk`）。
- **fixture v2**：`hosttests/include/test_framework.h` 支持 `TEST_ISOLATION_FORK`
  （可选 fork 隔离）与 `%`-safe 断言输出，链接规则由生成器按元数据注入
  `-DTEST_ISOLATION_FORK=1`。
- **harness 单份化**：`qemutests/harness/` 下的 qemu 命令构造、QMP、PPM、观察、
  进程、结果与计时助手去重为单一实现。

### 8.6 flake 账本

账本文件是 **`config/flake-ledger.json`**（已入库、随仓库提交）。它有两段，各有一个主人：

| 段 | 主人 | 内容 |
|---|---|---|
| `runs` | 机器 | 逐次运行历史，去重键 `(suite, run_id)`；`source` 为 `local` / `ci` / `merged` |
| `decisions` | 人 | 每个 suite 的裁决：`open`（待裁决）/ `fix` / `downgrade` / `waive`，附备注与日期 |

`runs` / `fails` / `consec_fails` / `quarantine_candidate` **不落盘**，每次读取时从 `runs` 重算，
账本因此不可能与自身内容漂移。连续失败 ≥3 轮（`QUARANTINE_STREAK_THRESHOLD`）即 quarantine 候选；
`decision` 仍为 `open` 的候选就是**待裁决项**，报告表尾的 `PENDING-ADJUDICATION` 段列出它们，
闭合 D8「连续 3 次夜间 flake 必须裁决：修复/降级/豁免」。

`make test-flake-report`（`qemutests/flake_report.py`）汇总各 suite 的运行 / 失败 / 连续失败轮次：

```
make test-flake-report                        # 账本基线 + 本地 build/*/logs/tests/**/result.json
make test-flake-report FROM_CI=5              # 用 gh 查最近 5 次 schedule run 的 artifacts
make test-flake-report MERGE="frag.json"      # 合并 CI 产出的 fragment（可多份，空格分隔）
make test-flake-report UPDATE_LEDGER=1        # 把合并结果写回账本
make test-flake-report EMIT_FRAGMENT=out.json # 只导出本轮新发现的增量
make test-flake-report LEDGER=path FORMAT=json
```

**报告器恒退出 0**，不作为门禁；只有 `--update-ledger` 在账本损坏时拒绝覆盖并非零退出。

**CI 流程**：夜间 `full-matrix` job 跑完套件后调用报告器，产出增量 fragment 与全量 TSV，
以 artifact `flake-ledger` 发布（CI 不写仓库、不新增权限）。维护者下载 artifact 后本地合并并提交：

```
make test-flake-report MERGE=<downloaded fragment> UPDATE_LEDGER=1
```

`tools/tests/check_ci_schedule.py` 对此有 fail-closed 契约：夜间 job 必须调用 `flake_report.py`、
必须带 `--emit-fragment`、必须上传 `flake-ledger` artifact——防止回退到「CI 从不调用报告器」。

**种子账本不含历史运行记录**（`runs: []`）——本地没有 CI 历史 artifacts，补写即假证据。
连续失败计数从第一次合并 fragment 起累积；已知开放 flake 家族（`terminal-present` / `gui` /
`gui-desktop` / `aarch64-sched-ap`）以 `decision: "open"` 预置在 `decisions` 里。

### 8.7 CI 纪律

- 严格 suite 失败即快速失败；宽容集合被精确圈定并指向 flake 账本
  （CI 以 `::warning::` 提示记录到 `make test-flake-report MERGE=<downloaded fragment>`）。
- 计时分类默认严格，宽容白名单是**封闭**的。
- `make test-harness` 通过先决目标 `check-ci-schedule` 验证 `ci.yml`；CI 不再单独重复执行。

### 8.8 运行层级与计时记录

| 何时运行 | 入口和范围 |
|---|---|
| 本地日常 | `make test`：完整宿主回归、目录漂移、框架退出码及断言规范检查。调试单个子系统优先用定点目标；涉及客体行为时另跑对应套件。 |
| PR / 推送 | 框架回归及独立目录漂移检查；x86 宿主和静态审计、`phase-0` / `systest` 各跑 1/2 核、内核自测跑 8 核；AArch64 SMP 冒烟与单核 `systest`。会执行清理的构建契约留在独立 job。 |
| 夜间 / 手动 | 加跑 `full-matrix`：x86 `phase-0` / `systest` 各跑 1/2/4/8 核，并保留 RAM、设备和故障套件。AArch64 `systest` 跑 1/2/4 核，每档超时 300 秒。x86 夜间 syscall 基础超时仍为 240 秒；重试仅限日程的宽容白名单。 |

### 8.9 suite 表与执行入口

**suite 表是一等元数据。** `qemutests/suites.py` 用 `TEST_MANIFEST = [...]` 承载全部
QEMU suite 的派发元数据（profile / capability / cpu 矩阵 / 镜像策略 / Make 入口），
由 `tools/tests/scan_tests.py` 扫描后生成 `mk/generated/test-dispatch.mk` 与
`config/test-ci-schedule.json`。一个文件可以声明多条 manifest（列表形式），一个
runner 派发多个 suite 时不必拆散元数据。

**manifest 的执行字段。** 除 `host` 层外，每条记录可用下列字段说明「怎么跑」：

| 字段 | 含义 |
|---|---|
| `kind: suite` | 该记录是一条派发根，拥有自己的 Make 入口；同时必须给出下表的 suite 字段 |
| `entrypoint` | 运行该用例的 Make 目标（可带参数），CLI 拼成 `make PROFILE=<p> <entrypoint>` |
| `profile` | 该用例要求的构建 profile；与 `--profile` 冲突时直接报错 |

`kind: suite` 额外要求 `capability` / `variant` / `cpus` / `memory_mib` / `timeout_s` /
`image_policy` / `resource` / `prepare_target` / `run_target`，可选
`flavor` / `image_var` / `runner_module`。缺一半的 suite 会被 fail-closed 拒绝。

**harness 层自带执行入口。** `layer: harness` 的记录是框架回归里的 unittest 模块，
CLI 直接按 `source` 推出单模块入口（`make test-harness HARNESS_MODULE=<模块>`），
不需要在 manifest 里重复写 `entrypoint`。

**保留的测试桩。** 宿主侧优先替换硬件边界或用链接包装注入，不给普通内核新增可切换的测试状态。
`dcache_test_set_gen()` 保留用于正常测试不可达的计数器溢出；宿主平台兼容分支也有独立用途。
内核自测、设备故障和 `FB_RESOLUTION_TEST` 保留在各自的测试构建中；独立的
`OS01_TEST_GFX_PRESENT_AB` 仍是可选诊断，不进入普通镜像或日常门禁。

**单故障宏退役的两个显式例外（TEST-2 Phase 2.3 裁决）。** 绝大多数单故障编译期宏已迁入
`KTEST_FAILPOINT()` 并登记于 `qemutests/test_retired_build_flags.py`（denylist）；
以下两个构建开关经裁决保留，理由记录如下：

- **`FB_RESOLUTION_TEST`**：`/dev/fbtest` 是测试专用的 UAPI 控制设备，其故障注入是
  **运行期、按 PID、一次性** 的（`user/test_resolution.c` 经 ioctl 布防，`terminal.elf`
  在 prepare 路径消费一次 ENOMEM）——无法用启动期一次性布防的内核 `KTEST_FAILPOINT`
  表达。这与保留的 `DRIVER_MODEL_FAULT` 变体开关同构：测试专用夹具设备只在测试变体
  内核中链接。交叉层耦合已消除：`uapi/fb_test.h` 现无条件进 sysroot
  （生产用户态 open `/dev/fbtest` 仅失败，不注册节点），`mk/components/sysroot.mk`
  的内核头缓存键不再含任何测试 flavor。
- **`CAPACITY_TEST`**：这是**容量/压力夹具**而非单故障宏——`-DOS01_NOFILE_CAPACITY=64`
  静态决定 `files_struct` 内嵌数组的尺寸（`fd[]`/`fd_reserved[]`/`fd_flags[]`，
  `kernel/include/fs/file.h`），运行期可调上限需要动态 fd 表重构（超出 TEST-2 范围）；
  `poll64`/`block12`/`devfs40` 容量用例依赖编译期 64-fd 尺寸；把产品默认容量从 16 改为
  64 是 UAPI 可见的 `RLIMIT_NOFILE` 行为变更，不属于测试体系收敛的授权范围。

**CI 历史基线（2026-11-20 读取 GitHub Actions）。** 最近三次成功 PR：
[11-20](https://github.com/aagu/OS01/actions/runs/44745773920)、
[11-13](https://github.com/aagu/OS01/actions/runs/43348677936)、
[11-12](https://github.com/aagu/OS01/actions/runs/43259862016)：
整轮中位数 11 分 54 秒，框架回归步骤 8 分 46 秒至 9 分 7 秒。
最近一轮成功的[夜间样本](https://github.com/aagu/OS01/actions/runs/43003197516)
中，`full-matrix` 为 47 分 28 秒，x86 夜间 guest 套件步骤占 34 分 5 秒。
[最近失败的夜间样本](https://github.com/aagu/OS01/actions/runs/44723407574) 中该 job
在 6 分 20 秒中止，不能拿失败短跑当完整矩阵的加速结果。这些是改动前的数据，不是更新后的 CI 实测。

**本地矩阵验证（2026-11-21，热缓存、`make -j8`）。** 1/2 核 `phase-0` 从
两次镜像准备、13.0 秒降为一次、10.6 秒。新 1/2/4/8 核矩阵各准备一次，
`phase-0` 用时 18.3 秒、`systest` 成功复跑用时 50.2 秒。
首次 `systest` 矩阵在 8 核遇到一次 TTY 短读，随后旧入口单跑 8 核和新入口完整复跑都通过。
旧入口的四档计时对照在 4 核超时，缺少可比较的完整基线。
每次启动的副本都从相同基底生成，基底哈希不变，副本用后清理。
CI 整轮耗时有待改动后的远端运行验证。

### 8.10 场景目录规则门禁

`config/test-scenarios.json` 是全仓库唯一纯手写、无生成器的规则文件。宿主测试一旦新增，
规则集就可能不完整，两种破法各自会炸：

1. 元数据里的 `scenarios: [...]` 指向尚未登记的场景 ID（悬空引用）；
2. 新增的宿主测试没有被任何 `host` 层场景的 `primary.selector` 认领（无主测试）。

两者过去唯一的执行点都在 CI 的 `framework regression` job（`test_scenario_owner` /
`test_scenario_catalog` 两个模块），提交后要等约 13 分钟才红，且失败信息指向框架回归
而不是"少写了一条 JSON 规则"。为此新增：

- `qemutests/scenario_catalog.py` 的 `validate_host_mapping()`：把"每个 `host` 层测试目录
  条目必须被一条 `host` 层场景认领"提炼成共享校验函数，CI 模块改为复用同一实现。
- `make check-scenarios`（`mk/components/run.mk`）：本地规则门禁，覆盖悬空引用与无主测试。
- `make regen-test-catalog` 生成后自动执行该校验：新增用例在**写它的命令上**当场失败。
- `make test` 快速通道加入该校验。
- `.github/workflows/ci.yml` 的 `harness` job 新增独立的 `make check-scenarios` 步骤：
  秒级失败并直接点名缺失的场景，而不是等框架回归。
- `tools/tests/check_ci_schedule.py` 规则 2c 反向守护：harness job 缺 `make check-scenarios`
  即判定失败，避免这道门禁被静默删掉。

---

## 9. 测试框架 v2 可观测性与编写规范（TEST-1）

为消除串口文本混流、编译期多副本故障注入与弱断言问题，TEST-1 建立双通道结构化测试框架（设计底账见 `docs/superpowers/plans/2026-12-18-test-framework-v2-observability-plan.md`）：

### 9.1 架构与核心原语

- **独立事件通道 (`@OS01EV v=2`)**：
  - 帧格式：`@OS01EV v=2 seq=<uint64> crc=<4hex> <compact_json>\n`（CRC-16/CCITT-FALSE 覆盖 payload，全局单调 `seq`，内核 16 KiB 早期缓冲并在首个后端注册时原子重放）。
  - 传输后端：x86_64 优先走 `isa-debugcon` (`0xe9`) 与 `virtio-console`；AArch64 走 `virtio-mmio` (v1/v2) `virtio-console`；用户态通过 `/dev/testchan` 字符设备写入（`systest`、`user/testd`、`user/wm` 均采用「存在即上报、缺省静默无副作用」原则）。
- **运行时故障注入 (`KTEST_FAILPOINT` + `fw_cfg`)**：
  - 生产构建下 `KTEST_FAILPOINT(name)` 常量折叠为 `(0)`，零代码体积与运行时开销。
  - 测试构建下通过 QEMU `-fw_cfg name=opt/os01/test,string="ktest.fault=<slug>"` 运行时注入（x86_64 I/O `0x510/0x511`，AArch64 MMIO），实现「单次构建、多次启动覆盖全故障矩阵」。
- **硬件级崩溃检测与取证 (`pvpanic` + `forensics.json`)**：
  - 内核 `kpanic()` 与双架构致命 trap 路径在停机前调用 `pvpanic_notify(PVPANIC_PANICKED)`（支持 PCI MMIO 与 x86 ISA `0x505`），触发 QEMU QMP `GUEST_PANICKED` 事件。
  - `MachineSession.capture_failure()` 自动通过 QMP 采集寄存器、状态、截屏与事件流，并输出 `forensics.json`。
- **用户态执行代理 (`user/testd`)、stdout 结构化回传与双向交互 RPC**：
  - `OS01_TESTD=1` 时编译并装盘 `/bin/testd`，由 `init.c` 自动拉起，读取 `/etc/test.plan`、设置单步超时并通过 `/dev/testchan` 上报结构化结果；生产构建默认 `OS01_TESTD=0` 零残留。
  - **stdout 结构化回传**：`testd` 通过管道捕获每一步的标准输出（上限 16 KiB，超限时标记 `truncated:true`），在 `pass`/`fail` 之前按分片（每片 200 字节）发出 `{"ev":"output","id":"<step>","stream":"stdout","chunk":<k>,"data":"..."}` 帧；宿主机通过 `TestChanResult.outputs[step_id]` / `MachineSession.get_step_output(step_id)` 直接获取原文并解析（如 `lspci` 的 BAR/IRQ 字段），无需抓取串口。
  - **运行时双向交互 (`mode=interactive`)**：`/dev/testchan` 支持宿主机到 guest 的反向输入（x86_64 经独立 COM2 `0x2F8` 串口 + Unix socket；AArch64 复用 `virtio-console` RX virtqueue + 双向 socket `logfile`）。在计划中声明 `mode=interactive`（或 `MachineProfile(interactive=True)`）后，`testd` 发出 `{"ev":"ready","mode":"interactive"}` 并按行接收 `exec <id> <timeout_s> <cmd>`、`spawn <id> <cmd>`、`kill <id> [sig]`、`quit` 指令，支持在后台进程运行期间由宿主机穿插 QMP 键鼠注入、截屏与后续 guest 探针命令。
  - `disk_inspect.py` 提供 GPT/ext2 分区定位、`prepare_scratch_image()` 注入、`extract_file()` 提取与 `e2fsck -fn` 离线文件系统一致性校验。

### 9.2 六条测试编写准则

1. **禁止串口自由文本抓取断言**：新增 QEMU 端到端测试必须断言 `@OS01EV v=2` 事件流、进程退出码或离线磁盘检查，禁止通过 `re.search` / 子串匹配抓取串口自由日志（由 `assertion_policy_audit.py` 的 `no-freeform-console-scrape` 规则强制门禁）。
2. **单次构建多故障注入**：故障注入用例必须优先使用 `KTEST_FAILPOINT()` + `fw_cfg`，禁止为单个故障点新增独立的内核重编矩阵。
3. **统一会话生命周期**：新 QEMU 测试统一基于 `qemutests/harness/machine.py` 的 `MachineProfile` / `MachineSession` 与 `qemu_cmd.py` 构建器，自动启用 QMP、`testchan` 与失败取证。
4. **生产构建零污染**：所有测试代理（`OS01_TESTD=0`）、故障钩子（`DRIVER_MODEL_FAULT=none`、`KERNEL_SELFTEST=0`）与观测通道在生产构建中必须无行为侵入或编译期折叠。
5. **崩溃即取证**：预期外 `GUEST_PANICKED` 或超时必须落盘 `forensics.json` 与原始 `serial.log` / `testchan.log`，不得静默吞掉异常。
6. **场景目录同步登记**：任何新增测试模块或套件必须同步更新 `config/test-catalog.json` 与 `config/test-scenarios.json`，并通过 `make regen-test-catalog` 与 `make check-scenarios`。

### 9.3 Schema v2 全量迁移与防漂移门禁（TEST-3，已闭环）

依据 [`docs/superpowers/plans/2026-12-25-test-schema-v2-full-migration-plan.md`](../superpowers/plans/2026-12-25-test-schema-v2-full-migration-plan.md)，TEST-3 已完成 M1–M10 全量收口：

- **统一会话与报告 schema v2（M1–M5）**：全部 QEMU runner（含 `run_test.py`、AArch64/SMP/USB/GUI/网络/调度等独立脚本及 `aarch64_scheduler.py`）均已迁移至 `MachineProfile` + `MachineSession`，报告落盘统一输出 `RunReport(schema_version=2)`。
- **三层自注册框架收口（M6–M8）**：
  - `user/systest` 188 个用例全部迁入 `.systest_cases` 链接段（`SYSTEST_CASE` / `SYSTEST_CASE_EX`），兼容双架构 static-PIE 只读代码段不变式；
  - `kernel/selftest` 全部用例迁入 `.ktest_cases` 链接段（`KTEST_CASE` / `KTEST_CASE_EX` / `KTEST_CASE_NAMED`），`selftest.c` 手工注册路径退役；
  - `hosttests/cases/test_*.c` 222 个文件全部统一为 `HOST_CASE(...)` + `HOST_CASE_MAIN(...)` 入口。
- **全量场景绑定（M9）**：`tools/tests/scan_tests.py` 支持由 `config/test-scenarios.json` 与源码 `@os01-scenario:` 注释反向派生 `scenarios`，`config/test-catalog.json` 全部条目均已绑定经校验的场景（闭环时为 670/670 条目、581 条场景；当前计数为 645 条目 / 634 条场景，0 条空 `scenarios`，0 条缺失 `distinct_risk`）。
- **fail-closed 防漂移门禁（M10）**：
  - `qemutests/assertion_policy_audit.py` 新增 `find_legacy_runner_hits()` AST 门禁，禁止顶层 `qemutests/*.py`（排除 `harness/` 与 `test_*.py`）引入 `ProcessSession` 启动 QEMU、裸 `subprocess.Popen` 启动 `qemu-system-*` 或写出 `schema_version=1` 的 `RunReport` / `write_suite_report`。
  - `tools/tests/scan_tests.py` 启用 fail-closed 强校验：要求 `hosttests/cases/test_*.c` 至少注册一个 `HOST_CASE(...)`；遇 `user/systest/systest.c` 旧 `tests[]` 行或 `kernel/selftest/selftest.c` 旧 `selftest_register()` 调用立即报错；存在 `config/test-scenarios.json` 时拒绝任何 `scenarios` 为空的目录条目（零豁免白名单）。

### 并发确定性与锁序回归套件（VER-3）

- **锁序检查器单测**：`test_lockdep` 验证 `mini-lockdep` 的 5 类违约检测（AB-BA、自死锁/非法 subclass、sleep-in-atomic、解锁失配、IRQ-safety 反转）、`spin_lock_nested` 合法嵌套与 Knuth Algorithm R 侧表回收。
- **生产 TU 确定性并发回归**：`test_conc_suite`（`mutex_futex` / `bcache` / `sched` 三组 `HOST_CASE`，将 `test_conc_mutex_futex`、`test_conc_bcache`、`test_conc_sched` 聚合）与 `test_conc_unix_socket` 将生产内核源码编译接入 `det_sched` 协作式调度器，通过有界切换 DFS 与 seeded PRNG 覆盖并发交错并包含负向丢唤醒/锁序反转探针。
- **运行命令**：`make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES="test_lockdep test_conc_suite test_conc_unix_socket"`。
