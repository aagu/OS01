# OS01 过时代码与配置治理上线与首次清理报告

- **日期（UTC）：** 2026-12-20
- **分支：** `feat/stale-code-config`
- **计划：** `docs/superpowers/plans/2026-12-20-stale-code-config.md`

## 交付提交

| 任务 | 提交 | 说明 |
| --- | --- | --- |
| T1 | `0579e348` | `tools/debt_check.py`、`config/retirements.json`、`mk/debt.mk`、轻量 `Makefile` 分支及单元测试 |
| T2 | `da0649d8` | `tools/debt_probes.py`、`config/debt-probes.json`、Make 只读查询目标、`test_resolution_switcher.py` 模板单一来源 |
| T3 | `d4a48a13` | `tools/debt_report.py` 与原子输出 Markdown/JSON 报告及可比性检查 |
| T4 | `781039d7` | `.github/workflows/ci.yml` PR 门禁、`.github/workflows/debt.yml` 周报工作流、`docs/build/build.md` |
| T5 | `2f4d6d47` | 删除已核实退役的 `config/inittab.pixel` |

## 首次清理闭环证据

- **基线报告：** 提交 `781039d78afd980a3bc6851caffc18c16a4b3b9a`（`dirty=False`），`complete=True`，53 个探针全部通过，0 个确定性发现，0 个到期退役项，6 个疑似闲置候选。
- **目标对象：** `inittab-unused:config/inittab.pixel`。
  - 核实依据：全仓 `git grep -n "inittab\.pixel"`（排除 `docs/archive`、`docs/superpowers`）仅命中 `tools/tests/test_debt_probes.py` 中的 dummy 环境变量测试字面量（已改为 `config/inittab.dummy-override`）；`qemutests/fb_pixel_verify.py` 不引用任何 inittab 文件；无任何 Make、CI 或现行文档引用。
- **清理后报告：** 提交 `2f4d6d47508d378beca2482dd44fdd0e6cad3a0d`（`dirty=False`），与基线报告 `comparison.status == "comparable"`：
  - `new`: `0`
  - `resolved`: `1`（`inittab-unused:config/inittab.pixel`）
  - `repeated`: `5`

## 其余候选裁决（保留在途，未本次删除）

- `inittab-unused:config/inittab.aarch64`：非 v2 AArch64 回退路径默认值，需进一步评估是否随 legacy manifest 路径保留。
- `kernel-source-unused:kernel/bus/pci/msi_selftest.c`：由 `OS01_PCI_MSI_SELFTEST=1` 开关控制，不在首版默认探针矩阵内。
- `kernel-source-unused:kernel/driver/fb_test.c`：由 `FB_RESOLUTION_TEST=1` 开关控制，仅在 resolution 故障测试构建中启用。
- `kernel-source-unused:kernel/selftest/arch10_capacity_fixture.c`：由 `CAPACITY_TEST=1` 开关控制。
- `kernel-source-unused:kernel/selftest/boot_irq_time_fixture.c`：由 boot-irq-time 独立故障测试开关控制。

## 本地验证结果

- `python3 -m unittest discover -s tools/tests -p 'test_debt_*.py' -v`：21/21 通过。
- `make check-debt`：退出 0，0 个存量断链。
- `make check-test-catalog`：OK（无漂移）。
- `make check-scenarios`：499 场景通过校验。
- `make check-ci-schedule`：OK。
- `python3 -m unittest discover -s qemutests -p test_resolution_switcher.py`：75/75 通过。
- `python3 tools/tests/test_pkg_image.py`：21/21 通过。
- 临时浅克隆补齐 `pull_request.base.sha` 测试：OK。
- `.github/workflows/ci.yml` 与 `.github/workflows/debt.yml` YAML 语法校验：OK。

## 已知未运行项

- `actionlint`：本机未安装，未执行。
- 远端 PR 与 `debt-report` 工作流手动触发：需推送分支后在 GitHub Actions 验证。
