# OS01 测试框架 v2 实施计划（TEST-1）

> **日期**：2026-12-18　**状态**：已修订（v2.1，已吸收源码级评审意见并并入运行时故障注入与用例编写约束）
> **对应设计**：[`2026-12-18-test-framework-v2-observability-design.md`](../specs/2026-12-18-test-framework-v2-observability-design.md)
> **目标分支**：`feat/test1-framework-v2-observability`（按 Phase 拆分为独立可审可合入的提交序列）

---

## 0. 实施原则与前置检查

1. **严格分 Phase 交付**：每个 Phase 结束时仓库必须处于双架构可编译、全量 `make test` 通过、ARCH-9 与 PIE 审计通过、双架构 QEMU 回归全绿的可合并状态。
2. **先契约后实现**：先落地 `shared/include/os01/test_proto.h` 与 Python 端 `proto_v2.py` 及其双端互操作单测，再接内核驱动与 QEMU harness。
3. **测试目录与静态清单同步**：
   - 所有新增 C hosttest 必须带 `@os01-test` 元数据块并在 `hosttests/mk/*.mk` 注册编译/链接规则；所有新增 Python harness 单测（`qemutests/test_*.py`）必须带 `TEST_MANIFEST` 块。
   - **每个新增测试文件的 Task 内部立即执行 `make regen-test-catalog`**，确保 `mk/generated/test-harness-modules.mk` 与 `config/test-catalog.json` 实时更新，避免后续 `test-harness` 漏跑或 `make test` 报目录漂移。
4. **实机零副作用与零新增编译期用例宏**：`isa-debugcon` 与 x86 `fw_cfg` 仅在虚拟化环境探测、`virtio-serial` 与 `pvpanic-pci` 严格通过标准总线驱动按需绑定；架构无关内核文件严禁出现架构宏或 `inb`/`outb` / `pci_find_device`；生产构建下 `KTEST_FAILPOINT()` 折叠为 `if (0)`，`user/testd` 仅在 `OS01_TESTD=1` 下打包。

---

## Phase 1：独立结构化测试通道 + `OS01EV v2` + QMP 自动取证

### Task 1.1：`OS01EV v2` 协议契约与双端单测
- **文件**：
  - 新增 `shared/include/os01/test_proto.h`（freestanding 兼容 CRC-16/CCITT-FALSE 使用 `(uint16_t)0x1021U`、`@OS01EV v=2` 帧头常量、`OS01_TEST_MAX_PAYLOAD (960)`、JSON 转义与栈上定长格式化 helper）
  - 新增 `qemutests/harness/proto_v2.py`（增量流/文件 tail 解析器、CRC 校验、`seq` 连续性检查、集合语义校验、`ProtocolResult` 适配）
  - 新增 `hosttests/cases/test_test_proto.c`（带 `@os01-test` 元数据块）并更新 `hosttests/mk/*.mk` 注册构建规则
  - 新增 `qemutests/test_proto_v2.py`（带 `TEST_MANIFEST` 块：覆盖正常流、CRC 损坏判 `transport_corruption`、跳号检测、同数 ID 替换拒绝、跨语言 CRC 一致性）
  - 执行 `make regen-test-catalog` 更新生成清单，并触发 `make PROFILE=x86_64-clang lib` 刷新 sysroot 头文件镜像
- **验证**：
  - 单用例快速迭代：`make PROFILE=x86_64-clang test-host-case CASE=test_test_proto`
  - `python3 -m unittest qemutests/test_proto_v2.py`

### Task 1.2：内核 `testchan` 子系统与双架构后端（`isa-debugcon` + `virtio-serial` + `/dev/testchan`）
- **文件**：
  - 新增 `kernel/include/driver/testchan.h`
  - 新增 `kernel/driver/testchan.c`（架构无关，通过 `testchan_register_backend()` 回调解耦；16 KiB 静态 BSS 早期缓冲 + 后端注册时持锁原子回放；`spin_lock_irqsave(&testchan_lock)` 全局单调 `seq` 与帧封装；`devfs_register_chrdev("testchan", ...)` 注册 `/dev/testchan`；`testchan_write()` 锁外 `copy_from_user` + 超长返回 `-EMSGSIZE` + 含 `\n`/`\r` 返回 `-EINVAL`；`testchan_emit_panic_json()` 使用 `spin_trylock_irqsave` 防死锁）
  - 新增 `kernel/arch/x86_64/driver/debugcon.c`（先查 `CPUID.1:ECX[31]` 虚拟化标志，再探测 `inb(0xE9) == 0xE9`，注册 `testchan` 写后端）
  - 新增 `kernel/driver/virtio_console.c`（复用 `kernel/driver/virtio_mmio.c`，识别 `VIRTIO_ID_CONSOLE=3`，特性协商显式拒绝 `VIRTIO_CONSOLE_F_MULTIPORT`，仅初始化 port 0 的 TX queue 1，注册 `testchan` 写后端并触发静态缓冲回放）
  - 修改真实启动挂载点与构建清单：
    - `kernel/arch/x86_64/platform/boot.c`（注册 `debugcon` 初始化）
    - `kernel/arch/aarch64/boot/main.c`（Step 3 `aarch64_virtio_mmio_prepare()` 后探测 `virtio_console`）
    - `kernel/core/main.c`（在 `arch_boot_device_nodes()` 注册 `/dev/testchan` 节点；**无需修改 `kernel/fs/devfs.c`**）
    - `kernel/Makefile`（将 `testchan.c`、`virtio_console.c` 加入 `NEUTRAL_KERNEL_C_SOURCES`，将 `debugcon.c` 加入 x86_64 源清单）
  - 新增 `hosttests/cases/test_testchan.c`（覆盖早期静态缓冲回放 `seq` 连续性、超长 `-EMSGSIZE`、含换行 `-EINVAL`、未探测 `-ENODEV`、panic `trylock` 防死锁）并更新 `hosttests/mk/*.mk` + `make regen-test-catalog`
- **验证**：
  - 双架构内核编译通过（`x86_64-clang`、`aarch64-clang`，无 `-Wall -Wextra` 警告）
  - `make PROFILE=x86_64-clang test-host-case CASE=test_testchan`
  - `python3 qemutests/driver_model_boundary_audit.py` 通过（ARCH-9 合规）

### Task 1.3：`pvpanic-pci` 驱动与双架构全覆盖 Panic 通知
- **文件**：
  - 新增 `kernel/include/driver/pvpanic.h`、`kernel/driver/pvpanic.c`（标准 `struct pci_driver` 注册到 `kernel/bus/pci/bus.c`，严禁 `pci_find_device`；通过 `arch_pci_backend()->map_mmio()` 映射 BAR0，映射失败安全 no-op；提供无锁 `pvpanic_notify()`）
  - 更新 `kernel/Makefile`（将 `pvpanic.c` 加入 `NEUTRAL_KERNEL_C_SOURCES`）
  - 接入全部致命退出路径：
    - `kernel/core/panic.c`：`kpanic()` 打印后、halt 前调用 `pvpanic_notify()`
    - `kernel/arch/x86_64/intr/trap.c`：`x86_fatal_exception()` / `x86_fatal_page_fault()` halt 前调用 `pvpanic_notify()`
    - `kernel/arch/aarch64/intr/trap.c`：`aarch64_el1_sync_fatal()` / `aarch64_serror_fatal()` halt 前调用 `pvpanic_notify()`
  - 新增 `hosttests/cases/test_pvpanic.c`（mock `pci_driver` 探测、BAR 映射失败安全降级与 `pvpanic_notify()` 写 `0x01`）并更新 `hosttests/mk/*.mk` + `make regen-test-catalog`
- **验证**：
  - 双架构内核构建 + `test_pvpanic` + `driver_model_boundary_audit.py` 通过

### Task 1.4：QEMU 命令行、QMP 自动取证与 `RunReport` schema v2
- **文件**：
  - 修改 `qemutests/harness/qemu_cmd.py`：
    - `build_qemu_x86()` 与 `build_qemu_aarch64()` 新增 `qmp_socket=None`、`testchan_log=None`（走 `-chardev file` 零竞态）、`pvpanic=False`（默认关闭保向后兼容）、`fw_cfg_test=None`（支持 `-fw_cfg name=opt/os01.test,string=...`）
    - `build_qemu_aarch64()` 新增 `readonly=True` 与 `modern_virtio_mmio=False`（启用 `-global virtio-mmio.force-legacy=false` 及 `-device virtio-serial-device,max_ports=1 -device virtserialport,nr=0,chardev=testchan`）
  - 修改 `qemutests/harness/qmp.py`：新增 `query_status()`、`info_registers()`（执行 `info registers -a`）、`poll_events()`（非阻塞抽取 `GUEST_PANICKED`/`SHUTDOWN`）与 `quit()`
  - 新增 `qemutests/harness/forensics.py`：失败/超时/panic 自动取证（QMP 状态 + 双架构多核寄存器正则解析 + `llvm-addr2line` 符号化 + `try/except` 降级保护的 `screendump`，独立 5 秒超时保护，输出 `forensics.json`）
  - 修改 `qemutests/harness/result.py`：`RunReport` 末尾追加 5 个带默认值的可选字段，兼容 v1（`schema_version=1`）与 v2（`schema_version=2`），保持 `status` 枚举不变
  - 新增 `qemutests/test_forensics.py`（带 `TEST_MANIFEST`），扩展 `qemutests/test_harness_qemu_cmd.py` 与 `qemutests/test_harness_result.py`
  - 执行 `make regen-test-catalog` 更新 `mk/generated/test-harness-modules.mk`
- **验证**：
  - `make PROFILE=x86_64-clang test-harness` 全绿
  - 负向实验：双架构 QEMU 触发受控 panic，验证毫秒级捕获 `GUEST_PANICKED` 并产出含符号化函数名的 `forensics.json`

### Task 1.5：内核 `selftest/result.c` 接入 `OS01EV v2` 与 Phase 1 门禁回归
- **文件**：
  - 修改 `kernel/selftest/result.c`：保留既有 `[TEST]` v1 输出用于过渡，同时调用 `testchan_emit_json()` 发射 `OS01EV v2` 事件（验证 aarch64 早期 selftest 经静态 BSS 缓冲在 Step 3 回放后 `testchan.log` 从 `seq=1` 到 `END` 零断号）
  - 扩展 `qemutests/test_kernel_selftest_result.py` 覆盖 v2 事件流校验
- **验证**：
  - `make PROFILE=x86_64-clang -j4 test` 全绿（含 `check-test-catalog`、`check-scenarios`、全量 hosttests 与 harness 单测）
  - 触及 `shared/include/` 后验证 UEFI 构建：`make PROFILE=x86_64-clang validate-uefi` 与 `make PROFILE=aarch64-clang build-uefi`
  - `make PROFILE=x86_64-clang -j4 OS01_SYSTEST=1 test-qemu SUITE=systest SMP=2` 全绿
  - `make PROFILE=aarch64-clang -j4 test-aarch64 MODE=systest SMP=2` 全绿

---

## Phase 2：非交互 `testd` + 离线镜像校验 + 核心套件迁移 + 运行时故障注入去宏化

### Task 2.1：轻量非交互执行器 `user/testd` 与 `user/init.c` 集成
- **文件**：
  - 新增 `user/testd/testd.c`、`user/testd/plan_parse.c`（解析 `/etc/test.plan`，`fork` + `setpgid(0, 0)` + `execve`，以 `poll(NULL, 0, 50)` + `clock_gettime(CLOCK_MONOTONIC)` + `waitpid(-1, &st, WNOHANG)` 监控超时并以 `kill(-pid, SIGKILL)` 回收进程组，向 `/dev/testchan` 发射 `start`/`select`/`begin`/`pass`/`fail`/`end`，结束后 `sync()` 退出）
  - 修改 `user/init.c`（检测到 `/etc/test.plan` 时跳过 `inittab` 交互项，直接运行 `/bin/testd` 并在其退出后调用 `do_shutdown(RB_POWER_OFF)`）
  - 修改 `user/Makefile`、`config/rootfs.mk`（按 `OS01_TESTD=1` 条件打包 `/bin/testd`，生产镜像零包含）与 `mk/components/image.mk`（按需支持 AArch64 测试镜像打包）
  - 新增 `hosttests/cases/test_testd_plan.c`（解析器边界测试）并更新 `hosttests/mk/*.mk` + `make regen-test-catalog`
- **验证**：
  - `make PROFILE=x86_64-clang test-host-case CASE=test_testd_plan`
  - 双架构 `make user` 编译通过，并运行 `tools/tests/audit_user_pie.py` 验证 `testd` PIE 合规

### Task 2.2：宿主机离线镜像校验器 `disk_inspect.py`
- **文件**：
  - 新增 `qemutests/harness/disk_inspect.py`：
    - `find_e2fsprogs_tool(name)`（自动兜底 `/usr/sbin:/sbin`）
    - `extract_ext2_partition(img)` / `splice_ext2_partition(img, slice_path, offset)`（解析 GPT 分区表定位 ext2 偏移，零 root）
    - `prepare_scratch_image(base_img, run_dir, plan_text=None)`（`cp --reflink=auto` 拷贝 + GPT 切片 + `debugfs -w` 注入 `/etc/test.plan` + 原位写回）
    - `check_ext2_fsck(scratch_img)`（切片后 `e2fsck -fn` 校验）
    - `extract_file(scratch_img, guest_path, dst)`（切片后 `debugfs -R "cat ..."` 提取产物）
  - 新增 `qemutests/test_disk_inspect.py`（带 `TEST_MANIFEST`：构造微型 GPT+ext2 测试镜像验证注入、写回、提取、正常 fsck 通过与损坏超级块/位图时拦截）
  - 执行 `make regen-test-catalog`
- **验证**：
  - `python3 -m unittest qemutests/test_disk_inspect.py`
  - `make PROFILE=x86_64-clang test-harness`

### Task 2.3：统一 `MachineSession` 与三大核心套件迁移
- **文件**：
  - 新增 `qemutests/harness/machine.py`（`MachineProfile` + `MachineSession`，集成 `ProcessSession`、`QmpClient`、`TestChanReader`（增量 tail `testchan.log`）、`ktest_args`（`-fw_cfg`）、QMP `SHUTDOWN -> quit` 退出协议、`ForensicsCollector`、`DiskInspector`）
  - 新增 `qemutests/test_machine_session.py`（带 `TEST_MANIFEST`：mock 子进程/QMP/文件流验证完整生命周期、panic 早退取证与幂等清理）并执行 `make regen-test-catalog`
  - 迁移核心用户态套件接入 `OS01EV v2` 与 `MachineSession`：
    1. `user/wm/wm_main.c` + `qemutests/wm_e2e_test.py`（保留 QMP `input-send-event`/`screendump` 驱动，将 `wm_idle_zero_spin` 的 `loop_wakes` 探针改走 `/dev/testchan` `METRIC` 帧，退出后附加 `e2fsck` 检查）
    2. `qemutests/terminal_wm_e2e.py`
    3. `user/systest/systest.c`（向 `/dev/testchan` 同步发射 `OS01EV v2`）
- **验证**：
  - `make PROFILE=x86_64-clang -j4 test-qemu SUITE=wm`（SMP=1/2）全绿
  - `make PROFILE=x86_64-clang -j4 test-qemu SUITE=terminal-wm`（SMP=1/2）全绿
  - `make PROFILE=x86_64-clang -j4 OS01_SYSTEST=1 test-qemu SUITE=systest SMP=2` 全绿
  - `make PROFILE=aarch64-clang -j4 test-aarch64 MODE=systest SMP=2` 全绿

### Task 2.4：运行时 `ktest_config`（`fw_cfg`）+ `KTEST_FAILPOINT()` + `.ktest_cases` 自注册与 `DRIVER_MODEL_FAULT` 去宏化
- **文件**：
  - 新增 `kernel/include/selftest/ktest.h`（`KTEST_FAILPOINT(name)` 生产折叠为 `(0)`、`KTEST_CASE(name, phase, destructive, fn)` 链接器段声明、`ktest_config` 查询 API）
  - 新增 `kernel/selftest/ktest_config.c`（架构无关 `fault=` / `case=` / `destructive=` 静态 BSS 解析器与 `.ktest_cases` 遍历过滤调度）
  - 新增双架构只读 `fw_cfg` 驱动（各 <100 行，ARCH-9 合规）：
    - `kernel/arch/x86_64/driver/fw_cfg.c`（查 `CPUID.1:ECX[31]` 后经 I/O 端口 `0x510`/`0x511` 读取 `opt/os01.test`）
    - `kernel/arch/aarch64/driver/fw_cfg.c`（解析 DTB `qemu,fw-cfg-mmio` 节点读取 `opt/os01.test`）
  - 修改 `kernel/arch/x86_64/linker.ld` 与 `kernel/arch/aarch64/linker.ld`：在 `.rodata` 新增 `KEEP(*(.ktest_cases))`（`__ktest_cases_start` / `__ktest_cases_end`）
  - 更新 `kernel/Makefile`：将 `ktest_config.c` 加入 `NEUTRAL_KERNEL_C_SOURCES`，将双架构 `fw_cfg.c` 加入对应架构清单
  - 首批去宏化改造 `kernel/device/test_fault.c`：`s_active_fault` 优先读取 `ktest_config` 中的 `fault=` 参数（保留对既有 `DRIVER_MODEL_FAULT_NAME` 编译宏的向后兼容），使同一份 `KERNEL_SELFTEST=1` 内核可通过 `-fw_cfg` 连续运行多个互斥故障用例
  - 新增 `hosttests/cases/test_ktest_config.c`（测试参数解析、多故障列表、破坏性用例默认隔离、生产宏折叠）并更新 `hosttests/mk/*.mk` + `make regen-test-catalog`
- **验证**：
  - `make PROFILE=x86_64-clang test-host-case CASE=test_ktest_config`
  - `python3 qemutests/driver_model_boundary_audit.py` 通过
  - 双架构 QEMU 实测：单份 `KERNEL_SELFTEST=1` 镜像依次传入不同 `ktest_args`（如 `fault=observe` 与 `fault=bad-nic-bar`），验证无需重编即可触发对应故障路径与预期观测

---

## Phase 3：双架构收敛、用例编写规范落地与防漂移静态门禁

### Task 3.1：防漂移静态门禁 `no-freeform-console-scrape`
- **文件**：
  - 修改 `qemutests/assertion_policy_audit.py`：
    - `VALID_REASON_CLASSES` 新增 `"console-legacy"` 与 `"tty-interactive"`
    - 新增 `no-freeform-console-scrape` AST 审计规则（作用域限定 `qemutests/*.py`，排除 `harness/` 与 `test_*.py`，覆盖 `session.text`/`console.log` 裸匹配及 `ProcessSession.wait_for()` 串口字符串谓词）
  - 更新 `config/assertion-exemptions.json`：登记存量豁免基线（只减不增）
  - 更新 `qemutests/test_assertion_policy_audit.py`：新增正/负向单测验证新脚本裸刮串口日志被 100% 拦截
- **验证**：
  - `make PROFILE=x86_64-clang test-assertion-policy` 全绿

### Task 3.2：首批 `aarch64_*.py` 收敛与文档同步
- **文件**：
  - 将 `qemutests/aarch64_systest.py` 迁至 `MachineSession`（验证双架构共用同一 `systest` 协议解析、QMP 关机与取证逻辑，移除重复的 QEMU 命令行拼接）
  - 更新 `docs/testing/testing-policy.md`（补充 `OS01EV v2`、`/dev/testchan`、QMP 自动取证、`disk_inspect`、`KTEST_FAILPOINT()` + `fw_cfg`、6 项测试用例编写硬约束与 `no-freeform-console-scrape` 门禁规范）
  - 更新 `docs/roadmap.md`（登记 `TEST-1` 进度并与 `VER-2`/`WB-2` 关联）
  - 执行 `make regen-test-catalog` 与 `make check-scenarios`
- **验证**：
  - `make PROFILE=x86_64-clang -j4 test` 全绿（含 `check-test-catalog`、`check-scenarios`、`test-assertion-policy`、`test-harness` 与全量 hosttests）
  - 双架构 QEMU 端到端全绿

---

## 交付检查清单

- [ ] 所有新增 C 文件无编译警告（`-Wall -Wextra`），`x86_64-clang` 与 `aarch64-clang` 均编译通过
- [ ] `python3 qemutests/driver_model_boundary_audit.py`（ARCH-9 边界审计）通过
- [ ] `tools/tests/audit_user_pie.py`（双架构 `user/testd` PIE 审计）通过
- [ ] UEFI 构建校验通过（`validate-uefi` / `BOOTAA64.EFI`，确保 `shared/include/` 变更无回归）
- [ ] `make PROFILE=x86_64-clang -j4 test`（352+ hosttests + 全部静态审计 + 目录漂移检查）退出码 0
- [ ] `x86_64` QEMU `systest` (SMP=1/2)、`wm` (SMP=1/2)、`terminal-wm` (SMP=1/2) 全绿，离线 `e2fsck -fn` 通过
- [ ] `aarch64` QEMU `systest` (SMP=2) 全绿（早期静态缓冲回放 + `virtio-serial` 零断号）
- [ ] 单构建多故障验证：同一份 `KERNEL_SELFTEST=1` 镜像通过 `-fw_cfg` 连续跑通多个互斥 `DRIVER_MODEL_FAULT` 用例，无需重新编译
- [ ] 负向取证验证：双架构受控 panic / fatal trap 触发 `GUEST_PANICKED` 并生成符号化 `forensics.json`
- [ ] 负向传输验证：注入损坏 CRC / 跳号帧被 `proto_v2.py` 准确识别为 `failure_class="transport_corruption"`
