# OS01 过时代码与配置治理实施计划

> 实施时按任务清单逐项交付。可用 superpowers:subagent-driven-development 或 superpowers:executing-plans 执行此计划。

**目标**是在 PR 阶段发现新增的配置断链，每周列出退役到期项与疑似闲置输入，并通过一次真实清理验证闭环。

**架构**采用两条入口。轻量 Python 校验器对同版规则下的 Git 数据快照做比较。周报复用校验器，调用 Make 事实探针和已知的测试入口，再生成 Markdown 与 JSON。

**技术栈**为仓库现有的 Python 3、unittest、GNU Make、Git 和 GitHub Actions。

**设计**见 [过时代码与配置治理设计](../specs/2026-12-20-stale-code-config-design.md)。

## 全局约束

- 采集和校验只读。报告写入调用者指定的产物目录。门禁在干净检出中不进入产品构建、启动 QEMU 或下载包。周报探针也不构建、不下载。可使用仓库现有 CI 镜像中的宿主工具。
- 复用 Make 的实际消费点和原生包配方解析器。能力不适用只能来自明确的支持规则或判定，任意子进程错误都不能归入不适用。
- 陈旧候选表示在所列组合未选用。删改由维护者评审。UTC 到期、候选数量与覆盖空白都不影响 PR 退出状态。
- 代码和配置运行命令仅在实施阶段执行。涉及 syscall E2E 与内核自测时分别采用顶层的 `make OS01_SYSTEST=1 test-syscall` 和 `make KERNEL_SELFTEST=1 test-kernel-selftest`。

## 评审重点

| 输入或失败模式 | 应有行为 | 用例 |
| --- | --- | --- |
| 配方断链扩展到新架构，缺失输入相同 | 新增架构失败 | T1 `test_same_reference_new_arch` |
| 工作树已补文件，基点快照缺失文件 | 两边只读取各自状态，首次上线基点也能分析 | T1 `test_baseline_uses_own_tree_and_head_rules` |
| x86 trampoline、两阶段 kallsyms、AArch64 内嵌 ELF 和特殊 selftest | 查询命中真实消费点 | T2 `test_special_rules` |
| 调用者设置互斥的 Make 变体或目录提示选项 | 查询仍执行明确声明的组合，且 stdout 保持机器协议 | T2 `test_probe_ignores_outer_make_flags` |
| resolution 测试在 Make 之外选用配置 | 正向证据能追溯到真实测试入口 | T2 `test_resolution_runner_template` |
| 报告采集失败或矩阵覆盖缩减 | 产出带原因的 Markdown 和 JSON，保留上期候选状态 | T3 `test_incomplete_report_preserves_comparison_state` |

## 文件与任务

| 任务 | 文件 |
| --- | --- |
| T1 配置和退役门禁 | 新增 `tools/debt_check.py`、`tools/tests/test_debt_check.py`、`config/retirements.json`、`mk/debt.mk`，修改 `Makefile` |
| T2 消费点查询和覆盖矩阵 | 新增 `tools/debt_probes.py`、`tools/tests/test_debt_probes.py`、`config/debt-probes.json`，修改 `mk/components/image.mk`、`mk/components/kernel.mk`、`kernel/Makefile` 和 `qemutests/test_resolution_switcher.py` |
| T3 报告命令 | 新增 `tools/debt_report.py`、`tools/tests/test_debt_report.py`，修改 `mk/debt.mk` |
| T4 CI 和维护入口 | 修改 `.github/workflows/ci.yml` 和 `docs/build/build.md`，新增 `.github/workflows/debt.yml` |
| T5 首次清理 | 根据首份报告修改已核实的目标与对应现行文档，证据记入 `docs/superpowers/reports/YYYY-MM-DD-stale-code-config-rollout.md` |

### T1 配置和退役门禁

**接口**。 `config_findings(root: Path, tracked: set[str]) -> list[Finding]` 和 `read_retirements(root: Path, tracked: set[str]) -> list[Retirement]` 由 `tools/debt_check.py` 提供。 `Finding` 包含 `rule`、`object`、`reference`、`scope`、`location` 五个字符串字段。前四个字段为身份，位置仅用于诊断。 `Retirement` 与记录字段对应，`review_by` 解析为 `date`。

- [ ] 写失败用例，使用带两次提交的临时 Git 仓验证基点快照隔离。基点无审计工具与退役登记，基点和待检查端都缺同一 x86 源路径，断言该项不拦截。将该安装目标扩至 AArch64，断言仅 AArch64 拦截。交换配方文件数组顺序，断言发现身份不变。用无效 SHA、无效 JSON、重复退役 ID、丢失目标、无效日期验证错误路径。加入合法生成输入、外部输出和未知集合包名用例。
- [ ] 运行 `python3 -m unittest discover -s tools/tests -p test_debt_check.py -v`，确认新入口尚缺失。
- [ ] 实现配置规则。使用 `tools/pkg/native.py` 的配方、外部元数据与集合读取函数，以及 `available_packages`、`recipe_files_for_arch` 取得实际架构和目标。规则名为 `recipe-source-missing` 与 `image-root-unknown`。本地源用安装目标定位，作用域用架构名。后者仅在包名不属于任何本地配方和已声明外部输出时产生发现，作用域为 `all`。发现存储相对仓根路径。支持现行产品解析器认可的本地源形态，检测仓内目标缺失、文件类型错误或路径逃逸。只有仓内受管的有效输入构成通过依据。
- [ ] 实现数据快照。当前树采用 Git 索引路径和工作树文件，过滤已删除路径。基点用 `git rev-parse --verify` 确认提交，使用 `git ls-tree -rz` 的类型和路径获得库存，在临时目录物化受管配置数据以及配方 `source/` 指向的必要文件，使用单独暂存目录保存每个 Git 快照。拒绝配置解析中的越界引用，按现有仓内软链接语义验证已跟踪的本地源。比较确定性发现键集合，按键升序输出差集。首次启用的基点只运行配置检查。
- [ ] 实现版本化退役记录。形状为 `{"schema_version":1,"retirements":[]}`。每条包含 `id`、`target`、`owner`、`reason`、`review_by`、`exit_condition`、`tracking`。目标为 `{"path":"…"}` 或追加 `"member":["key", "nested-key"]` 的 JSON 对象，成员须逐层存在。必填文本须非空，ID 不重复，日期须为严格的 YYYY-MM-DD。当前退役记录错误始终失败。记录错误及输入读取失败使用退出码 2，配置断链使用 1，通过为 0。
- [ ] 在 `mk/debt.mk` 提供 `make check-debt [DEBT_BASE=<ref>]`，调用 `python3 tools/debt_check.py --root <repo> [--base <ref>]`。根 Makefile 在目标全是治理入口时走轻量分支，普通构建入口保留原解析路径。用 CLI 集成测试验证退出码和不依赖产品 Make 配置。
- [ ] 重跑测试，再运行 `make check-debt` 检查存量。记录已有发现及裁决，避免以无边界豁免消除告警。执行 `make check-test-catalog` 和 `make check-scenarios` 回归已有入口。提交 T1。

### T2 消费点查询和覆盖矩阵

**接口**。新增根查询 `print-debt-image-inputs` 和 `print-debt-kernel-sources`，仅输出制表符分隔行 `inittab<TAB><仓内相对或绝对路径>` 和 `source<TAB><kernel 目录相对路径>`。内核查询使用受控递归 Make，调用内核同名目标。 `tools/debt_probes.py` 提供 `collect(root: Path) -> list[ProbeResult]`。结果包括 `id`、`kind`、`args`、`status`、`inputs`、`detail`，状态为 `ok`、`not_applicable` 或 `error`。所有输入归一到仓库相对路径。仓库外消费者在诊断中指明，候选比较仅使用仓内路径。

- [ ] 写真 Make 集成用例。验证 x86 基础集合模板、AArch64 基础集合模板、无专用模板时的 profile 回退、x86 自测 inittab，以及 AArch64 selftest 实际 manifest 使用 `config/inittab`。验证 x86 trampoline、双架构 kallsyms、x86 专用和仅自测编译单元。验证 `aarch64_user_task.S` 仅出现在 EL0 自测组合，`aarch64_user_runtime.S` 出现在 runtime SMP 组合，migration 的两个汇编源出现在 migration 组合，四个源均不在普通内核。验证生成的 kallsyms 汇编不进入仓内源库存。另用假的 Make 响应验证超时、非零退出、空结果和不合规字段都记为 error。
- [ ] 写 `test_probe_ignores_outer_make_flags`。注入外层 `MAKEFLAGS`、`MAKEOVERRIDES`、`PROFILE`、`KERNEL_SELFTEST=1`、`OS01_SYSTEST=1` 和自定义 `INITTAB_FILE`。断言普通 x86 和 AArch64 selftest 分别与干净环境的事实相同，递归输出每行仍只有约定的 TSV 字段。
- [ ] 写 resolution 回归用例。调用 `prepare_raw_inittab_image` 的默认分支，用临时镜像替身与测试替身捕获写入内容，断言消费事实指向的模板与实际写入来源相同。
- [ ] 运行 `python3 -m unittest discover -s tools/tests -p test_debt_probes.py -v`，确认消费事实接口尚缺失。
- [ ] 在镜像规则用同一个变量绑定 AArch64 特殊自测 manifest 和查询输出。以原有 `PKG_COMPOSE_ACTIVE` 及相同自测分支谓词选择模板。内核从最终 C/汇编编译集合输出普通单元，特殊规则用生产规则和查询共用的源变量。除 trampoline 与 kallsyms 外，在 `kernel/Makefile` 中盘点 `KERNEL_EXTRA_OBJECTS` 选中的内嵌 ELF 源。EL0 开关覆盖 el0、user_task、svc_uaccess、vm、fork_cow、waitpid、exit_retire、exec、signal 汇编，runtime 开关按 migration 与非 migration 分支导出对应源，SMP 共用 runtime 汇编。复用实际对象选择谓词，生成的汇编和 ELFs 留在构建产物范围。查询目标没有构建依赖。resolution 默认模板和报告事实采用共享的单一登记值，在 `config/debt-probes.json` 记录 consumer 路径、组合 ID 与模板，套件通过同一个值定位。
- [ ] 每个 Python 探针通过参数数组运行 `make -s --no-print-directory -C <repo> OFFLINE=1 PROFILE=<profile> <组合变量> <查询目标>`，分别收集 stdout/stderr 并限时。环境只透传 PATH、HOME、TMPDIR、宿主 Python 与仓库已有的编译器和 LLVM 工具路径覆盖，固定 `LC_ALL=C`。剥离外层 Make 控制变量、构建开关、镜像覆盖和包候选目录。递归 Make 通过仓库已有受控入口接收本次求值的 profile 和组合参数，并显式传递 `-s --no-print-directory`。
- [ ] 基于受管 `config/image-sets/*.json` 枚举双架构镜像组合，使用仓库原生包集合/闭包解析判断架构是否支持。明确包只支持另一架构时标注不适用，其余无法解析的组合进入 error。变体表只登记附加开关及来源，首版包括双架构 default、selftest、systest，x86 的 nettest、userspace-test、capacity、resolution、inittab-phase，以及内核的 lockdep 和 sanitizer。AArch64 用户态内核附加组采用三条独立探测，均设 `KERNEL_SELFTEST=1`，分别选择 `AARCH64_EL0_TEST=1`、`AARCH64_USER_RUNTIME_TEST=smp`、`AARCH64_USER_RUNTIME_TEST=migration`。实机、交叉组合及未覆盖的手动选项按实际情况列入报告缺口。每个附加组合应能指回构建指南或现有 Make/CI/套件入口。
- [ ] 用无包候选、无已构建 sysroot、无初始化子模块的干净检出，在已安装仓库宿主工具且网络关闭的环境中运行上述用例并调用全矩阵 `collect`。检查无 build 产出，所有必需组合成功，所有跳过项有真实能力依据。跑 `python3 tools/tests/test_pkg_image.py` 和 `python3 -m unittest discover -s qemutests -p test_resolution_switcher.py` 检查受影响的消费者。提交 T2。

### T3 报告命令

**接口**。 `make report-debt [DEBT_OUTPUT=build/debt] [DEBT_PREVIOUS=<json>]` 调用 `python3 tools/debt_report.py --root <repo> --output <dir> [--previous <json>]`，输出 `report.md` 和 `report.json`。Python 的 `build_report(root: Path, today: date, previous: dict | None) -> dict` 支持可重复测试。JSON 至少含 `schema_version`、`revision`、`date_utc`、`coverage`、`coverage_gaps`、`findings`、`retirements_due` 和 `comparison`。

- [ ] 写测试，断言不同采集顺序输出同样的身份和排序。运行中显式选中的临时架构单元和直接消费者模板要排除出候选。UTC 当天的退役进入到期项且 CLI 通过。选中的模板缺失成为确定性发现。某类适用组合采集失败时，该类未选用证据变为不足，而其他类别的有效证据仍可交付。测试历史报告无版本兼容时标为不可比较。
- [ ] 运行 `python3 -m unittest discover -s tools/tests -p test_debt_report.py -v`，确认报告接口尚缺失。
- [ ] 合并 T1/T2 数据。用规则与受管路径为未选用候选生成稳定 ID。将同类适用组合与直接消费者选中的输入合并，从该类受管文件库存中减去这些输入，生成候选。适用组合缺失时记录证据不足。周报还列出 T1 的全部确定性发现。使用 HEAD 的完整 SHA 加 `dirty` 标志标识工作树，追踪与暂存差异均设置该标志。覆盖签名比较规则版本、探测 ID、类型、参数及成功或不适用状态。只有同一覆盖的完整、干净检出结果可报告新增、消失和重复候选。采集失败或覆盖变化写入报告并保留上期候选状态。主动传入但无法读取或解析的上期报告给出路径和错误，正常输出本期产物并返回 2，合法但版本不兼容的上期报告标明不可比较。
- [ ] 同一运行的 Markdown 与 JSON 使用同一份数据，分别用临时文件替换产物。存在采集错误时先保存报告再返回 2。只有当前发现或到期项时返回 0。重复运行后应有相同的 ID 和顺序。
- [ ] 重跑该任务用例和 T1/T2 用例。运行 `make report-debt`，复核配方断链、日期、矩阵覆盖和缺口均可从摘要追到原始证据。提交 T3。

### T4 CI 与维护入口

- [ ] 在 `.github/workflows/ci.yml` 的 `harness` 目录和场景校验之后接入 PR 门禁。PR 以 checkout 实际合并结果为当前树，且确认它与事件 SHA 一致。将事件 `pull_request.base.sha` 作为环境变量传入。先确认对象存在，浅克隆缺失时从 origin 定点 fetch 该 SHA 再验证。使用 `make check-debt DEBT_BASE="$DEBT_BASE"`，不进行全量历史下载。在同一作业、包候选下载之前加入独立测试步骤 `python3 -m unittest discover -s tools/tests -p 'test_debt_*.py' -v`。
- [ ] 新增独立工作流，使用 `schedule` 每周一 04:30 UTC 以及 `workflow_dispatch`。参考现有 CI 镜像和 safe-directory 步骤，权限为 `contents: read`。检出事件版本，无需初始化子模块。执行 `make report-debt`，有报告时即使采集失败也追加 Step Summary 并上传 Markdown/JSON，保留 90 天。同覆盖报告可通过 `DEBT_PREVIOUS` 在本地复核。
- [ ] 更新构建指南，记录两个入口及退出状态、退役 JSON 的必填字段、每周约 30 分钟的复审、续期和清理 PR 流程。每月回顾在途、逾期、确认和完成的数量及覆盖缺口，代码净增减与原有镜像预算一并观察。
- [ ] 用仓库现有 CI 校验 `make check-ci-schedule` 检查原 nightly 契约。用临时浅克隆复现目标 SHA 缺失及补齐。用 `actionlint` 检查两个流程。首次远端 PR 与手动触发的结果在 rollout report 归档，采集失败时同时核验失败状态和产物可见性。提交 T4。

### T5 完成首次真实清理

- [ ] 在启用周报的提交生成一份完整报告并保留 JSON。首先调查一个规模小且可核实的配置候选。若 `config/inittab.pixel` 等条目出现，检查显式覆盖、测试 runner、现行部署文档和关联 ABI 后裁决。选择确已退役的对象，记录对象 ID 和证据。
- [ ] 通过小型 PR 删除确认退役的对象，更新仍受影响的文档、目录或登记。执行对应 Make 探针、现有消费路径测试及适用的构建或 QEMU 场景。按仓库规则选择架构和变体，复查公开入口和实机路径。提交 T5。
- [ ] 以原报告为基准运行新报告，核实在可比的完整覆盖下该 ID 已消失，并记录两份报告对应的提交、清理 PR 和实际测试结果。若候选仍有消费者或证据不足，先调查其余候选。有待核实的项保留为在途，直至一项真实清理闭环。
