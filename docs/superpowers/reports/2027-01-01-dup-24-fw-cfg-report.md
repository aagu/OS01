# DUP-24 实施报告：双架构 `fw_cfg` 协议解析收敛

> 分支 `feat/dup-24-fw-cfg`（worktree `.worktrees/dup-24-fw-cfg`），基线 `f86080638`，代码提交 `7bb4ba3ba`。

## 结果

QEMU `fw_cfg` 协议解析从双架构驱动完整去重，只保留一份架构中立实现：

| 文件 | 行数 | 内容 |
|---|---|---|
| `kernel/driver/fw_cfg.c` | 71 | `arch_fw_cfg_read_file()`：`FW_CFG_SIGNATURE` 探测、`FW_CFG_FILE_DIR` 目录遍历、`be32()`/`be16()`、64 字节目录项匹配与截断读取 |
| `kernel/include/arch/fw_cfg.h` | 20 | 架构传输契约：`arch_fw_cfg_select(uint16_t)`、`arch_fw_cfg_read8()` |
| `kernel/include/driver/fw_cfg.h` | 17 | 中立读文件接口 `arch_fw_cfg_read_file()` |
| `kernel/arch/x86_64/driver/fw_cfg.c` | 18 | Port I/O 传输：`outw(0x510)` / `inb(0x511)` |
| `kernel/arch/aarch64/driver/fw_cfg.c` | 29 | MMIO 传输与既有 `aarch64_fw_cfg_set_mmio()`，base 未设置时 `select` 返回 `-1` |

`kernel/Makefile` 将 `driver/fw_cfg.c` 加入 `NEUTRAL_KERNEL_C_SOURCES`；`kernel/include/selftest/ktest.h` 改为包含 `driver/fw_cfg.h`，调用点 `kernel/selftest/ktest_config.c` 无需修改。

## 测试

- `hosttests/cases/test_framework_suite.c` 新增 `test_fw_cfg_parse_file`，以自包含 mock 传输构造 signature + 双项目录 + payload，覆盖 NULL/零长度、完整读取、`max_len` 截断、缺失条目、错误签名、各阶段 `select` 失败与无传输场景；`hosttests/mk/framework.mk` 链接 `fw_cfg_production.o`。已运行 `make regen-test-catalog` 刷新 `config/test-catalog.json`。

## 验证（全绿）

| 门禁 | 命令 | 结果 |
|---|---|---|
| 宿主聚焦用例 | `make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES=test_framework_suite` | PASS（含新用例） |
| x86_64 内核 | `make PROFILE=x86_64-clang kernel` | rc=0；`build/x86_64-clang/kernel/driver/fw_cfg.o` + `arch/x86_64/driver/fw_cfg.o` |
| aarch64 内核 | `make PROFILE=aarch64-clang kernel` | rc=0；`build/aarch64-clang/kernel/driver/fw_cfg.o` + `arch/aarch64/driver/fw_cfg.o` |
| QEMU fw_cfg 读参 | `make PROFILE=x86_64-clang _test-boot-contract-variant-reverse` | rc=0；cpus=1 / cpus=2 均 PASS（`-fw_cfg name=opt/os01/test,string=ktest.fault=boot.contract.reverse` 被解析并触发 variant 标记） |
| 目录/场景 | `make check-scenarios`、`make check-test-catalog` | PASS（621 场景；无目录漂移） |
| 断言策略 | `python3 qemutests/assertion_policy_audit.py` | PASS |

> 本地 fresh worktree 缺 `build/x86_64-clang/firmware/OVMF.fd` 时，直接调用 `_test-boot-contract-variant-reverse` 不满足 `test-qemu` 的固件前置，首次 QEMU 运行报固件缺失；补齐固件后 1/2 CPU 两次均 PASS（非代码缺陷）。
