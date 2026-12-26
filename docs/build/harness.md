# 构建系统与测试分发

[构建指南](build.md)列出常用目标，[测试套件](../testing/suites.md)说明具体场景。

## Capability gate（能力门控）

每个入口声明所需的 profile 能力。门控由 `$(call require_capability,<cap>)` 在解析期强制执行，所以错误的目标调用会立即以 `PROFILE='<p>' lacks capability '<cap>'` 失败，而不是在链接时。

默认 `x86_64-clang` profile 声明 `kernel userland rootfs uefi x86-qemu`。
`aarch64-clang` profile 声明 `kernel uefi userland rootfs`。

## 目标分类（target taxonomy）

| Bucket | 规范名 | 能力 | 用途 |
| --- | --- | --- | --- |
| Build artifact | `disk.img`、`kernel.bin`、`lib`、`user`、`image`、`sysroot` | profile-specific | 产生单个命名产物 |
| Run / Debug | `run`、`run-kvm`、`run-virtio`、`run-usb`、`debug` | x86 专用目标需要 `x86-qemu` | `run` 按 profile 选择 QEMU 并准备镜像和固件 |
| Bring-up | `aarch64-uefi`、`aarch64-uefi-kernel`、`run-aarch64-uefi` | `uefi` | AArch64 UEFI 启动链 |
| Validate | `validate`、`validate-kernel`、`validate-uefi`、`validate-profile` | 按目标检查 `kernel` 或 `uefi` | 校验产物或显示 profile 信息 |
| Test | `test-qemu`、`test-qemu-usb-boot`、`test-host`、`test-static`、`test-kernel-selftest`、`test-aarch64`、`test-contract`、`test-harness`（框架回归；不带任何 profile 能力；不启动 QEMU）（8 个 bucket；见测试套件） | varies | 端到端和审计套件 |
| Inspection | `print-run-paths` | `rootfs` | 为外部 QEMU 调用打印解析后的路径 |
| Maintenance | `clean`、`unlock-profile` | always | 生命周期 |

## 添加新 target

1. 决定 bucket（build / run / debug / bring-up / validate / test / inspection / maintenance）。
2. 选择 flag 值（如果有），确认 recipe 不是已有 recipe 的简单变体——如果是，合并到 bucket 并加别名。
3. 添加 gate（`require_capability`），选择已有 Make 变量用于路径和工具，写 recipe。
4. 如果 recipe 含 `$(MAKE)` 调用（variant 构建、sub-make），放独立 recipe 行，使 `make -n` 遵守 dry-run 契约——见 `run.mk` 行 263-266 的现有注释。
5. 在 `mk/components/run.mk` 的 `help` recipe 追加一行，匹配 bucket 的 printf 格式。
6. 如果 bucket 获得新值，更新本文档和 `AGENTS.md`。

## 生成式测试目录与派发表

> 规范 [2026-11-14-test-framework-design.md](../superpowers/specs/2026-11-14-test-framework-design.md)，
> 计划 [2026-11-14-test-framework-redesign.md](../superpowers/plans/2026-11-14-test-framework-redesign.md)。
> 治理细则见 [docs/testing/testing-policy.md](../testing/testing-policy.md) §8。

**测试清单不再手写**。每个测试源在 `hosttests/cases/test_<name>.c` 里带 `@os01-test`
元数据块；`tools/tests/scan_tests.py` 扫描后生成并入库：

| 产物 | 用途 |
|------|------|
| `config/test-catalog.json` | 全量测试条目（`host_test` / `suite` / legacy 桥 / `ignored`） |
| `mk/generated/test-dispatch.mk` | SUITE ID 表 + 每个 SUITE 的 flavor 与镜像映射 |
| `mk/generated/test-harness-modules.mk` | harness 模块清单 |
| `mk/generated/test-link-rules.mk` | 宿主测试链接规则（按元数据驱动） |
| `mk/generated/test-registry.mk` | 宿主测试注册表 |

新增宿主测试按[测试规范](../testing/testing-policy.md#81-元数据扫描是唯一入口)填写 `@os01-test` 元数据和链接配置，并在 `config/test-scenarios.json` 登记场景。随后运行 `make regen-test-catalog`，将生成物随测试一并提交。不要手写 `register_host_test` 或 `TEST_BINS`。

```bash
make regen-test-catalog    # 重新生成并写回
make check-test-catalog    # 漂移门禁：生成物与源不一致即失败
```

CI 的 `harness` job 独立运行 `make check-test-catalog`；日程漂移检查由
`make test-harness` 的 `check-ci-schedule` 先决目标执行。

栈帧框架单测使用固定样本，不读取工作区里已有的内核 ELF。实际栈帧上限由
x86_64 的 `make test-static` 和 AArch64 的
`make PROFILE=aarch64-clang test-aarch64-audit` 构建并审计对应产物。

**六处并行维护已收敛为单一源**：SUITE 白名单原先同时维护在 `run.mk` 的 `case` 语句、
`TEST_QEMU_FLAVOR` 表、`TEST_QEMU_IMG` 表、`catalog.mk` TSV、`ci.yml`、
`run_test.py` 的 if-elif 链（另有一行手工 append 的 `TEST_HARNESS_MODULES`），
现在全部由 `mk/generated/test-dispatch.mk` 供给；`run.mk` 改为对
`TEST_QEMU_SUITE_IDS` 做 **parse-time 校验**，生成片段缺失即硬错误。

**表驱动的目标生成**：聚焦宿主用例分组由 `host_case_group`（含 `CASE=all` 组）与
`_host_case_strict_init`（严格 parse-time 校验组：`test-monitor-host`、`test-libc-host`）生成，
12 个单一 `hosttests` 透传入口由 `HOST_PASSTHROUGH_TARGETS` 生成，五个 x86 `boot-*` QEMU
故障矩阵由 `boot_matrix_suite` 生成，`intr-x86` 隔离故障用例由 `_intr_x86_case` 生成，
`libc` RED 对比管线由 `_libc_red_test` 生成，独立静态审计由 `_static_audit_rule` 表驱动。

## 变量参考

| 变量 | 定义于 | 用于 |
| --- | --- | --- |
| `RUN_QEMU_BASE` | `mk/components/run.mk` | `run`、`run-kvm`、`run-virtio`、`debug` 共享的机器与 OVMF 参数 |
| `QEMU_STORAGE_ARGS` / `BOOT_METHOD` | `mk/components/run.mk` | `run` / `run-kvm` / `run-virtio` / `debug` 的存储拓扑（`hdd` 或 `usb`） |
| `QEMU_RNG_ARGS` / `QEMU_COMMON_ARGS` | `mk/components/run.mk` | 共享 RNG、memory、display 和 serial 参数 |
| `TEST_QEMU_FLAVOR_<suite>` / `TEST_QEMU_IMG_<suite>` | `mk/generated/test-dispatch.mk`（生成物） | `test-qemu` per-SUITE 查找（Make 变量，不是 shell 变量） |
| `TEST_QEMU_DELEGATED_SUITES` / `TEST_QEMU_SKIP_HASH_SUITES` | `mk/components/test-qemu.mk` | `test-qemu` 子目标委托套件集合与跳过 normal-image sha256 守卫的套件集合 |
| `IMAGE_SET` / `IMAGE_SET_DEFAULT` / `IMAGE_SET_RUN_DEFAULT` / `IMAGE_SET_ROOT` | `mk/project.mk`、`mk/components/image.mk` | 镜像集合选择（默认 `base`，交互 `run` 默认 `compat`）、集合默认值与按集合隔离的镜像根目录；`print-image-set` 可打印解析结果 |
| `check-image-budget` | `mk/components/image.mk`、`tools/pkg/image_budget.py` | `config/image-budget.json` 的存储/事务预留预算门禁（CI 双架构执行） |
| `HOST_PASSTHROUGH_TARGETS` | `mk/components/test-host.mk` | 表驱动生成的单一 `hosttests` 转发目标列表 |
| `X86_CONTRACT_MODES` / `AARCH64_CONTRACT_MODES` | `mk/components/run.mk` | `test-contract` |
| `_test-contract-prep-x86` / `_test-contract-prep-aarch64` (private) | `mk/components/run.mk` | per-PROFILE pre-build 步骤（拆开使 `+env` 位于 recipe 行位置） |
| `TEST_AARCH64_EXTRA_<mode>` | `mk/components/test-aarch64.mk` | `test-aarch64` per-MODE DTB 旗标 |
| `_test-aarch64-prep-<mode>` / `_test-aarch64-run-<mode>` (private) | `mk/components/test-aarch64.mk` | per-MODE pre-build + python 调用（拆开使 `$(MAKE)` 和 python 位于独立 recipe 行） |
