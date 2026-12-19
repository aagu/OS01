# OS01 测试框架 v2：多维观测与防漂移架构设计规范（TEST-1）

> **键名勘误说明（TEST-2）**：本文部分历史段落写作 `opt/os01.test`，代码与后续规范统一以 **`opt/os01/test`** 为唯一 `fw_cfg` 键名。

> **日期**：2026-12-18　**状态**：已修订（v2.1，已吸收源码级评审意见并并入运行时故障注入与用例编写约束）　**基准**：`feat/wb1-kqueue-event-driven-wm` (`b6c2e27`)
> **关联规范**：[`docs/testing/testing-policy.md`](../../testing/testing-policy.md) · [`docs/testing/sched-tick-serial-tear.md`](../../testing/sched-tick-serial-tear.md) · [`docs/superpowers/specs/2026-11-14-test-framework-design.md`](2026-11-14-test-framework-design.md)

---

## 1. 背景与现状量化

OS01 已于 2026-11-14 完成测试框架 v1（生成式 `test-catalog.json`、`ProcessSession`、内核 `[TEST]` v1 协议、`assertion_policy_audit.py` 与 `flake-ledger.json`），当前已有 352 个 hosttests、502 个场景目录条目与双架构 QEMU E2E。但在高频演进中，QEMU 测试层暴露出三类系统性痛点：

1. **观测渠道单一且与自由日志强耦合**
   - 除 GUI 套件使用 QMP `screendump`/`input-send-event` 外，几乎所有 `qemutests/` 都依赖单一的 `-serial stdio` 字节流。
   - 内核 `printk`、SMP AP 上线日志、`ash` 交互回显、以及 `[TEST]` 协议行全部复用到同一条 COM1 / PL011 串口。
   - `docs/testing/sched-tick-serial-tear.md` 已实证：QEMU MTTCG 多 vCPU 并发写 PL011 会撕裂 `[sched-tick] START` 协议行，迫使 CI 以 `timing: tolerant` 重试掩盖传输噪声。
   - 失败或超时时，harness 仅保留被截断的串口文本，缺乏多核寄存器现场、QMP 状态、崩溃分类与离线磁盘一致性证据。

2. **测试用例易漂移且双架构高度分裂**
   - `qemutests/` 已增长至约 **99,000 行 / 150+ 个 Python 文件**，其中存在 24 个独立的 `aarch64_*.py` 脚本与 x86 侧 `run_test.py` / `suites.py` / `wm_e2e_test.py` 并行维护，且仍有 27 个 x86-only suite 未能复用。
   - 多数用户态 E2E 套件通过向串口发送 `ash` 命令行字符串、等待 shell 提示符再用正则抓取输出。任何日志文案微调、启动时序变化或内核异步消息穿插都会导致断言漂移。
   - 现有 `[TEST]` v1 协议（`kernel/selftest/result.c` + `qemutests/harness/result.py`）没有事件序号（`seq`）、没有行级校验和（`crc`）、没有 `METRIC`/`EVENT`/`ARTIFACT` 结构化载体，也未覆盖用户态测试套件。

3. **编译期条件宏侵入与互斥负向用例重建耗时**
   - 当前内核负向测试高度依赖互斥编译期宏（如 `DRIVER_MODEL_FAULT={observe,bad-nic-bar,adapter-fail,ahci-empty,irq-conflict}`、`AARCH64_SYNC_FAULT_TEST`、`KERNEL_TEST_FORCE_NO_RNDRRS`、`KERNEL_CANARY_SELFTEST`、`AARCH64_USER_RUNTIME_TEST`），每验证一种故障或互斥路径都必须重新编译一整套 `kernel.bin` + `disk.img`，造成构建目录爆炸与验证周期拉长。

---

## 2. 设计目标与非目标

### 2.1 目标
1. **日志与测试协议物理分离**：将给人看的 `console.log`（COM1 / PL011）与给机器判定的结构化事件通道（`testchan.log`）解耦。
2. **协议契约化与防篡改**：升级为带单调序号与 CRC-16 校验的 `OS01EV v2` 协议，由 `shared/include/os01/test_proto.h` 与 `qemutests/harness/proto_v2.py` 单一真源定义，精确区分「传输损坏」与「被测逻辑失败」。
3. **非交互式 E2E 驱动**：引入轻量 `user/testd` 与 `/etc/test.plan` 注入机制，替代脆弱的“串口喂 `ash` + 等提示符”模式。
4. **零侵入外部观测与自动取证**：受管 `MachineSession` 默认接入 QMP + `pvpanic-pci`（覆盖 `kpanic()` 与双架构致命异常），超时或崩溃时自动采集多核寄存器、符号化 PC/RIP、QMP 状态与可选 GUI `screendump`；支持退出后宿主机离线 `e2fsck` 与产物提取。
5. **编译期去宏化与单构建多故障矩阵**：引入轻量运行时参数通道（QEMU `-fw_cfg name=opt/os01.test,string=...`）、生产构建零开销的 `KTEST_FAILPOINT(name)` 原语与 `.ktest_cases` 链接器段自注册，使互斥负向用例复用同一份测试镜像单次编译、多次运行。
6. **双架构会话收敛、用例编写约束与防漂移门禁**：在 `qemutests/harness/machine.py` 统一 x86_64/aarch64 `MachineSession`，建立 6 项可落地的用例编写硬约束，并扩展 `assertion_policy_audit.py` 禁止新增测试对自由串口日志做脆弱正则匹配。

### 2.2 非目标
- **不引入 `.ko` 可加载内核模块或 eBPF**：为测试引入内核态 ELF 重定位/符号表/卸载机制或 eBPF verifier/JIT 的复杂度与维护成本远超收益；“单测试内核 + 运行时 `fw_cfg` 故障点表 + 链接器段自注册”即可根治编译宏膨胀与互斥用例重编问题。
- 不引入重型外部依赖（宿主机继续保持 Python 3 标准库 + 现有 `e2fsprogs`/`llvm-*`/`qemu`；Guest 侧保持纯 C 零第三方库）。
- 不一次性重写全部 150 个存量测试文件；采用分阶段平滑演进，完全向后兼容 `parse_v1()`、`build_qemu_x86()`/`build_qemu_aarch64()` 默认签名与既有 `make test` / `test-qemu` / `test-aarch64` 入口。
- 不在本专题中实现完整 GDB 调试器前端。
- 不影响生产/实机镜像的启动性能与安全性：x86_64 仅在检测到虚拟化标志（`CPUID.1:ECX[31]`）后才探测 `0xE9` 与 `fw_cfg`，`virtio-serial` 与 `pvpanic-pci` 均通过标准总线驱动按需绑定，生产构建下 `KTEST_FAILPOINT()` 编译期折叠为 `if (0)`，实机上零 I/O 触碰、零开销；`user/testd` 仅在显式开启 `OS01_TESTD=1` 的测试镜像中打包。

---

## 3. 总体架构

```
                    Host (Python 3 stdlib, qemutests/harness/)
  ┌─────────────────────────────────────────────────────────────────────┐
  │                       MachineSession (Unified)                      │
  │  ┌──────────────┐ ┌──────────────┐ ┌────────────┐ ┌──────────────┐  │
  │  │ ConsoleLog   │ │ TestChan v2  │ │ QmpClient  │ │ DiskInspector│  │
  │  │ (COM1/PL011) │ │ (File Tail)  │ │ + Forensics│ │ (GPT Slice + │  │
  │  │ 仅诊断/TTY测 │ │ OS01EV JSONL │ │ Panic/Regs │ │  e2fsck/cat) │  │
  │  └──────▲───────┘ └──────▲───────┘ └─────▲──────┘ └──────▲───────┘  │
  └─────────┼────────────────┼───────────────┼───────────────┼──────────┘
            │                │               │               │
      -serial stdio    -chardev file    -qmp unix        disk.img (scratch)
            │           (零启动竞态)     (/tmp/os01q_*)   + -fw_cfg opt/os01.test
  ┌─────────┼────────────────┼───────────────┼───────────────┼──────────┐
  │         │     QEMU (x86_64 q35 / aarch64 virt)           │          │
  │   COM1 / PL011    x86: isa-debugcon(0xE9)   pvpanic-pci  │  fw_cfg  │
  │                   a64: virtio-serial-mmio   (pci_driver) │ (runtime │
  │                        (max_ports=1,nr=0)                │  ktest)  │
  │                        ▲                                 │    ▼     │
  │   Kernel:  testchan_emit_json() + /dev/testchan + KTEST_FAILPOINT() │
  │            静态 BSS 早期缓冲 -> 后端就绪后原子回放 + .ktest_cases   │
  │   User:    user/testd 读取 /etc/test.plan -> 写 /dev/testchan       │
  └─────────────────────────────────────────────────────────────────────┘
```

---

## 4. 通道 1：独立测试通道与 `OS01EV v2` 协议

### 4.1 帧格式规范（`OS01EV v2`）

每条协议记录严格为单行 ASCII/UTF-8 文本，以 `\n` 结尾，整帧最大长度 1024 字节（JSON 载荷上限 `OS01_TEST_MAX_PAYLOAD = 960` 字节）：

```text
@OS01EV v=2 seq=<uint64> crc=<4-hex> <json-object>\n
```

- **锚定前缀**：`@OS01EV `（与自由日志及旧版 `[TEST] ` 无冲突）。
- **单调序号 `seq` 与 CRC-16**：由内核 `testchan` 层在 `spin_lock_irqsave(&testchan_lock)` 内统一分配全局单调递增 `uint64_t seq`（从 1 开始）并计算 CRC-16/CCITT-FALSE（多项式 `(uint16_t)0x1021U`，初值 `(uint16_t)0xFFFFU`，覆盖 `<json-object>` 字节序列）。这样用户态多个并发进程（如 `testd` 与 `wm`）写 `/dev/testchan` 无需跨进程同步序号，且每条帧在内核态原子封装与发射。
- **JSON 载荷 schema**（扁平键值，C 侧零 `malloc` 格式化输出）：
  - `{"t":"start","suite":"wm","expected":9,"arch":"x86_64","smp":2}`
  - `{"t":"select","id":"wm_idle_zero_spin","req":1}`
  - `{"t":"begin","id":"wm_idle_zero_spin"}`
  - `{"t":"metric","id":"wm_idle_zero_spin","k":"loop_wakes","v":0,"unit":"count"}`
  - `{"t":"event","id":"wm_idle_zero_spin","name":"wm_ready","pid":42}`
  - `{"t":"artifact","id":"wm_idle_zero_spin","path":"/tmp/wm_stats.txt"}`
  - `{"t":"pass","id":"wm_idle_zero_spin","ms":1240}`
  - `{"t":"fail","id":"wm_idle_zero_spin","reason":"loop_wakes_gt_0","detail":"observed=12"}`
  - `{"t":"skip","id":"...","reason":"..."}`
  - `{"t":"end","suite":"wm","passed":9,"failed":0,"skipped":0}`
- **完整性判定规则（`qemutests/harness/proto_v2.py`）**：
  1. 任意以 `@OS01EV ` 开头的行若 CRC 校验失败、载荷非合法 JSON 或缺少必需字段，记录 `transport_errors += 1` 并将 `failure_class` 置为 `"transport_corruption"`（`status="ERROR"`），绝不静默忽略或误判为逻辑失败。
  2. 同一通道内首帧 `seq != 1` 或任意相邻帧 `seq != prev_seq + 1`，记录 `dropped_frames`，立即报错。
  3. 保留与 `parse_v1()` 完全一致的集合语义检查（`selected == started == terminal`，禁止同数替换，强制唯一 `START` 与 `END`）。

### 4.2 共享协议头（Single Source of Truth）

新增 `shared/include/os01/test_proto.h`，供内核 `kernel/selftest/`、`kernel/driver/testchan.c` 与用户态 `user/testd`、`user/systest`、`user/wm` 共用：
- 纯 C11 freestanding 兼容实现：不使用 `UINT16_C` 等在 `posix-uefi` 下缺失的宏，统一使用 `(uint16_t)0x1021U` 显式强转。
- 定义事件类型常量、帧头前缀、`OS01_TEST_MAX_FRAME (1024)` / `OS01_TEST_MAX_PAYLOAD (960)`、CRC-16/CCITT-FALSE 内联实现与安全 JSON 字符串转义辅助（无 `malloc`、栈上定长缓冲区）。
- `kernel/Makefile` 的 sysroot 拷贝（`../shared/include/.`）与 `mk/components/sysroot.mk` 哈希追踪会自动将新目录同步至用户态 sysroot（Task 1.1 中显式触发 `make lib` 刷新 sysroot）。

### 4.3 双架构硬件传输后端与早期缓冲回放

为了消除 `-chardev socket,server=on,wait=off` 下 harness 连接前丢失早期帧的竞态，并规避 Linux Unix socket 107 字节 `sun_path` 长度限制，宿主机侧 `testchan` 通道统一采用 **QEMU `-chardev file,id=testchan,path=<run_dir>/testchan.log`**：写盘零启动竞态、天然归档在 `run_dir/testchan.log`，harness 侧 `TestChanReader` 增量 tail 读取即可。

| 架构 | 阶段 | 硬件后端 | QEMU 参数 | 特性与约束 |
|---|---|---|---|---|
| **x86_64** | 全周期（早/晚内核 + 用户态） | `isa-debugcon` (`0xE9`) | `-chardev file,id=testchan,path=<run_dir>/testchan.log -device isa-debugcon,iobase=0xe9,chardev=testchan` | 1 指令 `outb`，无 IRQ/DMA/slab 依赖；`kernel/arch/x86_64/driver/debugcon.c` 先检查 `CPUID.1:ECX[31]`（hypervisor present，复用 `kernel/arch/x86_64/cpu/features.c`），仅虚拟化环境下探测 `inb(0xE9) == 0xE9`，实机零端口触碰 |
| **aarch64** | 早期引导（`virtio_mmio` 就绪前，如 Step 2.5 `arch_pre_subsys_selftest`） | 静态 BSS 缓冲（16 KiB） | 无额外参数（待 Step 3 后端注册后原子回放至 `testchan.log`） | 零 slab 依赖；每条早期 `@OS01EV v=2` 帧写入静态 BSS 缓冲（并可选镜像到 PL011 便于实时调试），待 `virtio_console` 注册后端时在持锁状态下一次性 flush 回放，保证 `testchan.log` 从 `seq=1` 到 `END` 完全自包含、零断号 |
| **aarch64** | 运行态（Step 3 `aarch64_virtio_mmio_prepare()` 之后 + 全部用户态） | `virtio-serial-device` + `virtserialport`（单端口非 multiport 模式） | `-global virtio-mmio.force-legacy=false -chardev file,id=testchan,path=<run_dir>/testchan.log -device virtio-serial-device,max_ports=1 -device virtserialport,nr=0,chardev=testchan` | 显式锁定 `max_ports=1,nr=0` 与现代 virtio-mmio v2；`kernel/driver/virtio_console.c` 在特性协商中**显式拒绝 `VIRTIO_CONSOLE_F_MULTIPORT`（bit 1）**，仅操作 port 0 的 TX queue（queue 1），复用 `kernel/driver/virtio_mmio.c` 统一队列初始化接口，无需实现 multiport 控制队列（queue 2/3）与 `PORT_OPEN` 握手 |

### 4.4 内核 `/dev/testchan` 并发、边界与 ARCH-9 合规设计

- **架构无关封装（ARCH-9 合规）**：
  - `kernel/driver/testchan.c` 严禁包含 `__x86_64__`/`__aarch64__` 宏或 `inb`/`outb`（满足 `qemutests/driver_model_boundary_audit.py`），通过回调接口 `testchan_register_backend(const struct testchan_backend *be)` 由各架构驱动（`kernel/arch/x86_64/driver/debugcon.c` 与 `kernel/driver/virtio_console.c`）注册写函数。
  - 在 `arch_boot_device_nodes()`（或驱动初始化）调用 `devfs_register_chrdev("testchan", ...)`（`kernel/include/fs/devfs.h:76`）注册 `/dev/testchan`，**无需修改 `kernel/fs/devfs.c`**。
  - 后端未探测到且未处于早期缓冲窗口时，`open("/dev/testchan", ...)` 返回 `-ENODEV`，用户态测试库优雅降级，不影响实机运行。
- **用户态 `write()` 原子性与输入校验**：
  - `testchan_write()` 必须在**锁外**通过 `copy_from_user()` 将载荷拷贝至栈上定长缓冲（禁止在持自旋锁期间缺页睡眠）。
  - 校验载荷长度 `0 < len <= OS01_TEST_MAX_PAYLOAD`（超长返回 `-EMSGSIZE`，绝不静默截断产生非法 JSON），且载荷中不含 `\n` 或 `\r`（否则返回 `-EINVAL`，防止帧注入破坏行边界）。
  - 校验通过后获取 `spin_lock_irqsave(&testchan_lock)`，分配 `seq`、计算 CRC-16、拼装完整 `@OS01EV v=2 ...` 帧并整帧写出到当前后端（或早期静态 BSS 缓冲）。
- **锁序与 Panic 防死锁**：
  - 严格锁定 `testchan_lock -> serial_lock` 单向锁序（若启用早期 PL011 镜像，严禁反向嵌套）。
  - Panic 路径发射结构化事件时使用 `spin_trylock_irqsave(&testchan_lock)`；若锁已被崩溃前现场持有则直接跳过 `testchan` 发射，防止自旋死锁阻塞 `pvpanic_notify()`。

### 4.5 硬件级崩溃与异常感知（`pvpanic-pci`）

- QEMU 7.2+ 在 `x86_64` 与 `aarch64` 均支持 `-device pvpanic-pci`（PCI Vendor `0x1B36` / Device `0x0011`，BAR0 1 字节事件寄存器，写 `0x01` 触发 `PVPANIC_PANICKED`）。
- **ARCH-9 PCI 驱动注册**：`kernel/driver/pvpanic.c` 必须实现标准 `struct pci_driver` 并注册到 `kernel/bus/pci/bus.c`（**严禁调用 `pci_find_device`**，遵守 `driver_model_boundary_audit.py`）。探测到设备后通过 `arch_pci_backend()->map_mmio()` 映射 BAR0 并缓存虚拟地址；若平台启用了 PCI allowlist 或 BAR 位于未映射区域导致 `map_mmio()` 返回错误，静默降级为 no-op，绝不影响启动。
- **全覆盖致命出口**：无锁函数 `pvpanic_notify()`（仅执行一次 `*(volatile uint8_t *)pvpanic_bar = 0x01`）必须接入双架构所有致命停止路径，而不仅是 `kpanic()`：
  1. `kernel/core/panic.c`：`kpanic()`（打印 panic 信息后、halt 前）
  2. `kernel/arch/x86_64/intr/trap.c`：`x86_fatal_exception()`、`x86_fatal_page_fault()`（halt 前）
  3. `kernel/arch/aarch64/intr/trap.c`：`aarch64_el1_sync_fatal()`、`aarch64_serror_fatal()`（halt 前）
- 宿主机 QMP 立即收到 `GUEST_PANICKED` 异步事件，毫秒级中止等待并进入自动取证流程。

---

## 5. 通道 2：QMP 运行态观测与失败自动取证

### 5.1 `qemu_cmd.py` 向后兼容扩展

- 修改 `qemutests/harness/qemu_cmd.py`：
  - `build_qemu_x86()` 与 `build_qemu_aarch64()` 新增可选关键字参数，**默认值保持 100% 向后兼容**（不破坏 `test_harness_qemu_cmd.py` 现有精确 `argv` 断言与存量套件 PCI BDF 拓扑）：
    - `qmp_socket: str | None = None`
    - `testchan_log: str | None = None`
    - `pvpanic: bool = False`（默认 `False`；由 `MachineProfile(enable_pvpanic=True)` 显式启用）
    - `fw_cfg_test: str | None = None`（非空时附加 `-fw_cfg name=opt/os01.test,string=<val>`，用于运行时传递内核测试/故障注入参数，与 `-snapshot` 完全正交零拷贝）
  - `build_qemu_aarch64()` 额外新增：
    - `readonly: bool = True`（当 `MachineProfile(snapshot=False)` 挂载可写 scratch 副本时由 `MachineSession` 传 `readonly=False`，修复既有硬编码 `readonly=on` 阻塞写入与离线 `e2fsck` 的问题）
    - `modern_virtio_mmio: bool = False`（启用 `-global virtio-mmio.force-legacy=false`；`MachineProfile` 默认 `True`）
- **QMP 关机退出协议**：保留 `-no-shutdown`（便于区分崩溃重启与正常关机）；当 `MachineSession` 收到 QMP `SHUTDOWN` 事件时，主动发送 QMP `quit` 命令并等待 QEMU 进程干净退出，从而解锁 scratch `disk.img` 供离线校验。
- **短路径 QMP Socket**：QMP Unix socket 统一建在 `tempfile.mkdtemp(prefix="os01q_")` 下的 `/tmp/os01q_<id>/qmp.sock`，彻底规避 107 字节 `sun_path` 限制，并在 `MachineSession.close()` 幂等清理。

### 5.2 失败/超时自动取证器（`qemutests/harness/forensics.py`）

当测试出现 **断言失败**、**协议/传输错误**、**超时** 或 **收到 `GUEST_PANICKED`** 时，在终止 QEMU 之前自动执行（受独立 5 秒取证超时保护，绝不阻塞清理）：
1. **QMP 状态查询**：`query-status`（`running` / `internal-error` / `guest-panicked` / `shutdown`）。
2. **多核寄存器快照**：`human-monitor-command` 执行 `info registers -a`（覆盖 SMP 所有 vCPU，而非仅 CPU0），正则同时解析 x86_64（`RIP=`/`RSP=`/`CR2=`）与 aarch64（`PC=`/`SP=`/`ESR`/`ELR`）。
3. **自动符号化**：若传入 `kernel.elf` 路径，调用 `llvm-addr2line` / `llvm-nm` 将抓到的内核态 PC/RIP 映射为函数名与源码行号，写入 `forensics.json`。
4. **安全降级的 GUI 失败截图**：根据 `MachineProfile.has_display` 决定是否尝试 `qmp.screendump(run_dir / "failure_screen.ppm")`（注意：x86_64 q35 即使传 `-display none` 仍有默认 VGA/BGA 设备可截图，而 aarch64 `-M virt -display none` 默认无显示设备）；调用统一包裹 `try/except RuntimeError`，失败时记录 `"screendump_error"` 字段而不中断取证。
5. **归档升级（`RunReport` schema v2，严格兼容 v1）**：
   - 在 `qemutests/harness/result.py` 的 `RunReport` dataclass 末尾追加 5 个带默认值的可选字段：`protocol_version: int = 1`、`testchan_log: str | None = None`、`forensics_path: str | None = None`、`transport_errors: int = 0`、`failure_class: str | None = None`。
   - 既有 v1 调用方继续产出 `schema_version=1`（`test_harness_result.py` 零回归）；v2 调用方产出 `schema_version=2`。
   - `status` 字段严格保持既有 `"PASS"` / `"FAIL"` / `"ERROR"` 枚举（兼容 `flake_report.py` 与 `summarize_results.py`），细粒度原因（`pass` / `assertion_fail` / `guest_panic` / `timeout` / `transport_corruption` / `infra_error`）仅记录在 `failure_class`。

---

## 6. 通道 3：非交互式测试驱动与宿主机离线镜像校验

### 6.1 轻量测试计划协议（`/etc/test.plan`）与 `user/testd`

为摆脱“宿主机往串口喂 `ash` 命令 + 猜提示符”的脆弱模式，设计极简非交互驱动：

- **计划文件格式 `/etc/test.plan`**（纯文本行格式，避免在轻量用户态进程中引入 JSON 解析器）：
  ```text
  # OS01 test plan v1
  SUITE=systest
  POWEROFF=1
  CASE=systest_all CMD=/bin/systest TIMEOUT=60
  ```
- **GPT 分区切片注入（零 root、双架构一致）**：
  - `tools/mkdisk.c` 生成的 `disk.img` 是 192 MiB raw GPT 双分区镜像（LBA 2048 起 64 MiB FAT32 ESP，LBA 133120 即字节偏移 `68,157,440` 起 128 MiB ext2 rootfs），`debugfs` 不能直接打开 GPT 整盘。
  - `disk_inspect.py` 统一封装 `extract_ext2_partition(img) -> (slice_path, offset, length)` 与 `splice_ext2_partition(img, slice_path, offset)`：准备 scratch 镜像时先 `cp --reflink=auto` 拷贝基础 `disk.img` -> 解析 GPT 切出 ext2 分区 -> 对切片执行 `debugfs -w -R "write <host_plan> /etc/test.plan"` -> 原位写回 scratch 镜像的 ext2 偏移处（基础镜像 100% 不可变）。
- **Guest 侧执行器 `user/testd/` 与 `user/init.c` 集成**：
  - 构建隔离：`config/rootfs.mk` 中仅在 `OS01_TESTD=1`（测试镜像）时打包 `/bin/testd`，生产镜像零包含；同时确保 `mk/components/image.mk` 中的 AArch64 测试镜像 manifest 可按需包含。
  - `user/init.c` 启动时检测 `/etc/test.plan` 是否存在；若存在，直接进入非交互测试分支（跳过 `inittab` 中的 `ONCE`/`RESPAWN` 交互 shell），拉起并等待 `/bin/testd` 结束，随后直接调用 `do_shutdown(RB_POWER_OFF)` 触发干净关机（QEMU 发出 QMP `SHUTDOWN` 事件，由 `MachineSession` 发 `quit` 退出）。
  - `user/testd` 执行细节：解析 `/etc/test.plan` 后通过 `/dev/testchan` 发射 `start` 与所有 `select`；对每条 `CASE` 执行 `fork` + `setpgid(0, 0)` + `execve`；超时监控遵循 `user/init.c:592-599` 既有约束，使用 `poll(NULL, 0, 50)` + `clock_gettime(CLOCK_MONOTONIC)` + `waitpid(-1, &st, WNOHANG)`（不使用在 fork 子进程中可能卡死的 `nanosleep()`），超时时以 `kill(-pid, SIGKILL)` 回收整个子进程组防僵尸/孤儿泄漏；全部完成后发射 `end` 并 `sync()` 退出。
  - 子进程（如 `user/wm` 或 `user/systest`）直接向 `/dev/testchan` 写入 `metric`/`event`/`artifact` 帧，由内核统一编排 `seq` 汇聚到同一条有序通道。
  - **GUI 套件（`wm` / `terminal-wm`）协同方式**：保留宿主机 QMP `input-send-event` 与 `screendump` 驱动，仅将 `user/wm/wm_main.c` 中的探针指标（如 `loop_wakes`）改写为 `/dev/testchan` `METRIC` 帧，彻底消除对串口输出或临时文本探针的脆弱解析。

### 6.2 宿主机离线镜像校验器（`qemutests/harness/disk_inspect.py`）

QEMU 收到 QMP `SHUTDOWN` 并由 `MachineSession` 执行 `quit` 干净退出后（`snapshot=False` 私有 scratch 副本），宿主机执行非 root 离线盘检：
- **工具路径兜底**：查找 `e2fsck` 与 `debugfs` 时在 `PATH` 基础上显式补充 `/usr/sbin:/sbin`（适配 Debian 非 root 环境）。
- **`check_ext2_fsck(scratch_img)`**：解析 GPT 提取 ext2 分区切片，运行 `e2fsck -fn <slice>` 检查目录树、inode/块位图与引用计数，发现任何损坏即判失败并留存 fsck 报告。
- **`extract_file(scratch_img, guest_path, host_dst)`**：对提取出的 ext2 分区切片执行 `debugfs -R "cat <guest_path>"`，提取 Guest 写入的诊断文件或 `ARTIFACT` 声明产物。
- **与 `VER-2` 协同**：`disk_inspect.py` 的 GPT 切片 + ext2 离线校验原语可直接复用于 `VER-2`（掉电崩溃一致性测试）。

---

## 7. 防漂移架构、编译期去宏化与用例编写约束

### 7.1 双架构统一会话抽象（`qemutests/harness/machine.py`）

将分散在 `run_test.py`、`wm_e2e_test.py` 与 24 个 `aarch64_*.py` 中的启动、监控、收尾胶水统一到 `MachineProfile` + `MachineSession`：

```python
@dataclass(frozen=True)
class MachineProfile:
    arch: Literal["x86_64", "aarch64"]
    firmware: Path
    image: Path
    smp: int = 1
    memory_mib: int = 512
    storage: str = "default"       # x86: ahci / aarch64: virtio
    has_display: bool = False      # x86 GUI 套件设为 True；aarch64 -display none 默认 False
    enable_qmp: bool = True
    enable_testchan: bool = True
    enable_pvpanic: bool = True
    modern_virtio_mmio: bool = True
    snapshot: bool = True          # 注入 test.plan 或需离线盘检时设为 False（自动用 scratch 副本 + readonly=False）
    ktest_args: str | None = None  # 经 -fw_cfg name=opt/os01.test,string=... 传入内核 ktest_config
    kernel_elf: Path | None = None
```

`MachineSession` 提供统一生命周期接口：
- `start(plan_text=None)`：必要时调用 `disk_inspect.prepare_scratch_image()` 生成私有副本并注入 `/etc/test.plan`、在 `/tmp/os01q_<id>/` 创建 `qmp.sock`、以 `-chardev file` 指向 `run_dir/testchan.log` 并附加 `ktest_args`（`-fw_cfg`）拉起 `ProcessSession`、建立 QMP 连接与事件监听。
- `wait_event(predicate, timeout)` / `wait_protocol_end(timeout)`：基于 `TestChanReader` 增量 tail 读取 `testchan.log`（`OS01EV v2`），同时轮询 QMP 事件（捕获 `GUEST_PANICKED` 立即中止并取证；捕获 `SHUTDOWN` 发 QMP `quit`），不再扫描 `console.log`。
- `qmp`：暴露统一 `QmpClient`（输入注入、截图、状态查询）。
- `collect_forensics(reason)`：失败/超时/panic 时自动采集现场并生成 `forensics.json`。
- `inspect_disk()`：退出后返回 `DiskInspector` 句柄（支持 `check_ext2_fsck()` 与 `extract_file()`）。
- `close()`：幂等清理进程组、QMP socket 临时目录与 scratch 副本（失败时按归档策略保留），永不抛异常。

### 7.2 静态防漂移门禁（扩展 `qemutests/assertion_policy_audit.py`）

沿用 OS01 已验证有效的「规则 + 豁免清单（只减不增）」模式（`docs/testing/testing-policy.md §7`）：
- 更新 `qemutests/assertion_policy_audit.py` 的 `VALID_REASON_CLASSES`，新增 `"console-legacy"` 与 `"tty-interactive"`（同步更新 `qemutests/test_assertion_policy_audit.py`）。
- 新增审计规则 **`no-freeform-console-scrape`**（Phase 3 启用）：
  - **作用域**：严格限定于 `qemutests/*.py` 测试脚本（排除 `qemutests/harness/` 内部模块与 `qemutests/test_*.py` 宿主单测，避免误报）。
  - **检测模式**：捕获对 `session.text` / `stdout.log` / `console.log` 的裸正则或子串断言，以及 `ProcessSession.wait_for()` 中基于自由串口字符串的谓词断言（而非通过 `proto_v2` / `parse_v1` / `qmp` / `disk_inspect`）。
  - 存量脚本首批以 `"console-legacy"`（待迁移）或 `"tty-interactive"`（确属 TTY/shell 交互专项）登记在 `config/assertion-exemptions.json`，随迁移逐批清零；新写 QEMU 套件默认强制走结构化通道。

### 7.3 编译期去宏化与运行时故障注入（`ktest_config` + `KTEST_FAILPOINT` + `.ktest_cases`）

为彻底消除“每加一个互斥负向用例就要新增顶层编译宏并重编整套内核/镜像”的瓶颈（典型如 `DRIVER_MODEL_FAULT={observe,bad-nic-bar,adapter-fail,ahci-empty,irq-conflict}`），在 `KERNEL_SELFTEST=1` 测试内核内建立统一的运行时选路与去侵入故障注入机制：

1. **运行时配置通道（QEMU `fw_cfg` + 传输无关解析器）**：
   - 宿主机通过 `MachineProfile.ktest_args` 传入 `-fw_cfg name=opt/os01.test,string=fault=bad-nic-bar;case=driver_model`（与 `-snapshot` 完全兼容，无需改写 `disk.img` 或修改 UEFI 引导程序）。
   - 双架构极简只读 `fw_cfg` 驱动（各 <100 行纯 C，零 slab 依赖）：
     - `kernel/arch/x86_64/driver/fw_cfg.c`：先查 `CPUID.1:ECX[31]`，仅虚拟化环境下通过 I/O 端口 `0x510`/`0x511` 校验 `"QEMU"` 签名并读取 `opt/os01.test` 文件项。
     - `kernel/arch/aarch64/driver/fw_cfg.c`：从 DTB `qemu,fw-cfg-mmio` 节点（QEMU `virt` 默认 `0x09020000`）读取 MMIO 控制/数据寄存器，未在 DTB 发现节点时静默返回未找到。
   - 架构无关解析器 `kernel/selftest/ktest_config.c` 在早期启动阶段将字符串解析入静态 BSS 结构体 `struct ktest_config`（支持 `fault=<slug1,slug2>`、`case=<filter>`、`destructive=1`）。解析器完全与传输解耦，未来若需在实机上运行也可无缝接入 `shared/include/core/boot_ext.h` TLV 扩展记录。

2. **零生产开销故障点原语 `KTEST_FAILPOINT(name)`**：
   - 定义在 `kernel/include/selftest/ktest.h`：
     ```c
     #ifdef KERNEL_SELFTEST
     bool ktest_failpoint_active(const char *name);
     #define KTEST_FAILPOINT(name) __builtin_expect(ktest_failpoint_active(name), 0)
     #else
     #define KTEST_FAILPOINT(name) (0)
     #endif
     ```
   - 生产构建（未定义 `KERNEL_SELFTEST`）下，`if (KTEST_FAILPOINT("pci.bad_nic_bar")) { ... }` 被 Clang 死代码消除，**零代码体积增长、零运行时分支开销**。
   - 首批迁入 `kernel/device/test_fault.c`：`s_active_fault` 优先从 `ktest_config` 的 `fault=` 参数动态解析（保留对既有 `DRIVER_MODEL_FAULT_NAME` 编译宏的向后兼容过渡），使 5 个驱动模型故障用例可复用同一份 `KERNEL_SELFTEST=1` 内核镜像连续运行，编译次数从 5 次降为 1 次。

3. **链接器段自注册 `.ktest_cases`**：
   - 沿用 OS01 既有 `KEEP(*(.pci_drivers))` 与 `KEEP(*(.subsys_init))` 模式，在 `kernel/arch/x86_64/linker.ld` 与 `kernel/arch/aarch64/linker.ld` 的 `.rodata` 段中新增 `KEEP(*(.ktest_cases))`（起止符号 `__ktest_cases_start` / `__ktest_cases_end`）。
   - 内核用例通过 `KTEST_CASE(name, phase, destructive, fn)` 宏就地自注册；`destructive=true` 的用例默认不随常规批次执行，仅当 `ktest_config` 显式指定 `case=<name>` 且 `destructive=1` 时触发，由 `MachineSession` 独占一次 QEMU 启动（搭配 `pvpanic-pci` 秒级收尾）。

### 7.4 测试用例编写六项硬约束（纳入 `docs/testing/testing-policy.md`）

1. **分层最小化**：纯算法、解析器、协议状态机与数据结构必须落在 `hosttests/`（毫秒级、零 QEMU）；硬件/中断/页表/驱动故障落在 `kernel/selftest/`；多进程/IPC/GUI/文件系统持久化落在 `user` + `testd` E2E。
2. **零新增编译期用例宏**：禁止新增单用例或单故障专属的 `OS01_*TEST*` / `*_FAULT_TEST` 顶层 Make 宏；内核故障注入统一使用 `KTEST_FAILPOINT()` + 运行时 `ktest_args`，测试内核只保留 `KERNEL_SELFTEST=1` 唯一总开关。
3. **破坏性/互斥用例显式隔离**：会触发 panic、破坏内存或污染全局状态的负向用例必须标记 `destructive=true`（或 `isolation="fresh_vm"`），由 `MachineSession` 独占一次 QEMU 启动，绝不与正向批次混跑，也绝不触发重新编译。
4. **严禁裸刮串口日志**：禁止对 `console.log` / `stdout.log` / `session.text` 做自由文本正则或子串断言（`no-freeform-console-scrape` 静态门禁拦截）；所有状态、指标与产物路径统一经 `OS01EV v2`、QMP 或 `disk_inspect` 判定。
5. **禁止裸 `sleep()` 赌时序**：等待服务就绪或状态迁移必须通过 `MachineSession.wait_event()` 等待 `OS01EV v2` `EVENT` 帧或 QMP 状态跃迁，禁止盲等固定秒数。
6. **镜像幂等与元数据完备**：所有新增用例必须附带 `@os01-test` 或 `TEST_MANIFEST` 并同步 `make regen-test-catalog`；E2E 只能写入 per-run scratch 副本或 `-snapshot`，严禁修改或污染只读基础 `disk.img`。

---

## 8. 风险、安全边界与缓解措施

| 风险 | 影响 | 缓解策略 |
|---|---|---|
| **aarch64 早期 selftest 在 `virtio_mmio` 初始化前运行** | 早期阶段尚无 `virtio-serial` 后端 | `testchan.c` 维护 16 KiB 静态 BSS 缓冲（零 slab 依赖），在 Step 3 `virtio_console` 注册后端时持锁一次性回放，`testchan.log` 从 `seq=1` 到 `END` 完全自包含 |
| **QEMU 7.2 `virtio-serial` 默认 multiport 与 legacy v1** | 未实现控制队列时端口不通、宿主机收不到字节 | 显式传 `-global virtio-mmio.force-legacy=false -device virtio-serial-device,max_ports=1 -device virtserialport,nr=0,chardev=testchan`，驱动拒绝 `VIRTIO_CONSOLE_F_MULTIPORT` 仅走 port 0 TX queue 1 |
| **QMP Unix socket 超过 107 字节 `sun_path` 限制** | `run_dir` 较深时 bind 失败 | QMP socket 统一建在 `/tmp/os01q_<id>/qmp.sock`；`testchan` 改用 `-chardev file` 直接落盘，同时消除启动连接竞态 |
| **`pvpanic-pci` 触碰 ARCH-9 审计或 aarch64 BAR 映射受限** | CI 审计失败或特殊平台无法映射 BAR0 | 严格使用 `struct pci_driver` 注册（禁 `pci_find_device`），通过 `arch_pci_backend()->map_mmio()` 映射并在失败时安全 no-op；同时接入 `kpanic()` 与双架构 fatal trap |
| **`fw_cfg` I/O 端口探测影响实机 x86 主板** | 物理机上触发未知端口读 | 与 `isa-debugcon` 一致，先查 `CPUID.1:ECX[31]`（hypervisor present），实机零端口访问；aarch64 仅按 DTB `qemu,fw-cfg-mmio` 节点映射 |
| **非 root 环境下对 GPT 整盘 `disk.img` 跑 `debugfs`/`e2fsck`** | 直接打开整盘报 `Bad magic number` 或找不到 `/usr/sbin` | `disk_inspect.py` 解析 GPT 切片提取/写回 ext2 分区，且显式补充 `/usr/sbin:/sbin` 路径，零 `sudo`/`losetup` 依赖 |
| **破坏既有 352 个 hosttests、单测断言或生产镜像** | 回归风险 | `build_qemu_*` 默认参数不变、`RunReport` v1 字段与 `status` 枚举 100% 兼容、生产构建 `KTEST_FAILPOINT()` 零字节折叠、`testd` 仅 `OS01_TESTD=1` 打包 |

---

## 9. 分阶段路线图与验收标准

- **Phase 1 — 独立结构化测试通道 + `OS01EV v2` + QMP 自动取证**
  - 交付：`shared/include/os01/test_proto.h`、`kernel/driver/testchan.c`（含静态 BSS 早期缓冲回放 + `/dev/testchan`）、`kernel/arch/x86_64/driver/debugcon.c`、`kernel/driver/virtio_console.c`、`kernel/driver/pvpanic.c`（+ 双架构 fatal trap 接入）、`qemutests/harness/proto_v2.py`、`qemutests/harness/forensics.py`、兼容扩展 `qemu_cmd.py`/`qmp.py`/`result.py`（schema v2）、`kernel/selftest/result.c` 接入。
  - 验收：新增 hosttests（含 `hosttests/mk/*.mk` 与 `regen-test-catalog`）+ harness 单测 + ARCH-9 审计 + UEFI 构建校验全绿；双架构 QEMU 实测验证 `testchan.log` 零撕裂自包含收帧与受控 panic 触发 `GUEST_PANICKED` 产出符号化 `forensics.json`。
- **Phase 2 — 非交互 `testd` + 离线镜像校验 + 核心套件迁移 + 运行时故障注入去宏化**
  - 交付：`user/testd/`（`OS01_TESTD=1` 条件打包）+ `user/init.c` 非交互分支、`qemutests/harness/disk_inspect.py`（GPT 切片注入与 `e2fsck -fn`）、`qemutests/harness/machine.py`；迁移 `systest`、`wm`（`wm_main.c` `loop_wakes` 改发 `METRIC` 帧）、`terminal-wm`；落地双架构 `fw_cfg` + `ktest_config` + `KTEST_FAILPOINT()` + `.ktest_cases` 链接器段，并打通 `kernel/device/test_fault.c` 单构建多故障矩阵运行。
  - 验收：x86_64 `systest`/`wm`/`terminal-wm` 与 aarch64 `systest` 全绿，退出后离线 `e2fsck -fn` 通过，`user/testd` 通过双架构 PIE 审计；单份 `KERNEL_SELFTEST=1` 镜像通过 `-fw_cfg` 连续跑通 `DRIVER_MODEL_FAULT` 多故障用例无需重编。
- **Phase 3 — 双架构收敛、用例编写规范落地与防漂移静态门禁**
  - 交付：在 `assertion_policy_audit.py` 启用 `no-freeform-console-scrape` 规则与存量豁免基线；将 `qemutests/aarch64_systest.py` 迁至 `MachineSession`；将 6 项用例编写硬约束同步写入 `docs/testing/testing-policy.md` 并更新 `docs/roadmap.md`（登记 `TEST-1`）。
  - 验收：`make test`（含新静态门禁、`check-test-catalog`、`check-scenarios`）与双架构 QEMU 回归全绿。
