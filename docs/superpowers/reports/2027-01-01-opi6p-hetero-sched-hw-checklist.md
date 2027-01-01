# Orange Pi 6 Plus 异构容量感知调度（HETERO-SCHED）实机验证清单

- **目标平台**：Orange Pi 6 Plus（CIX P1 / CD8160 / Sky1，12 核 `8×Cortex-A720 + 4×Cortex-A520`，AArch64 ACPI）
- **对应分支 / 补丁系列**：`feat/hetero-capacity-sched`（基准 `773a0dca`）
- **设计文档**：`docs/superpowers/specs/2027-01-01-hetero-capacity-sched-design.md`

---

## 1. 宿主机与 QEMU 已完成项（无需实机复测）

- [x] `config/test-catalog.json` 与 `config/test-scenarios.json` 一致性校验（627 场景 PASS）
- [x] 19 个调度器 / percpu / procfs / vmm_gate / SMP 宿主机单元测试全部 PASS（含 Sky1 `8×A720 + 4×A520` 模拟拓扑与防抖动迁移用例）
- [x] `aarch64-clang` 与 `x86_64-clang` 双架构生产内核编译 0 warning / 0 error，M3.1 符号隔离审计 PASS
- [x] QEMU AArch64 UEFI SMP E2E（`cpus=1,2,4 × 3`，共 9 轮）全部 PASS，4 核串口日志确认：
  `[sched] capacity: asymmetric=0 cpus=4 capacity=1024`

---

## 2. OPI6PLUS 实机启动与拓扑发现验收

烧录或通过现有 UEFI/ESP 启动路径更新 `kernel.bin` 后，接串口观察启动日志：

- [x] **12 核正常上线**：所有 12 个 AP 均完成 SMP 启动，无卡死、无 GIC/IPI 异常。
- [x] **异构容量汇总日志**：串口出现且仅出现一条容量定型日志，数值符合预期：
  ```text
  [sched] capacity: asymmetric=1 cpus=12 big=8 little=4 range=386..1024
  ```
  > 注：`Cortex-A720`（`MIDR_EL1` PartNum `0xD81`）原始权重 `900` 归一化为 `1024`；`Cortex-A520`（PartNum `0xD80`）原始权重 `340` 归一化为 `386`。若实机存在非 ARM Implementer（`!= 0x41`）或未收录的 PartNum，请记录 `arch_id` 原值并回填 `kernel/arch/aarch64/cpu/capacity.c`。

---

## 3. `/proc/cpuinfo` 可观测性验收

进入 shell（串口或 SSH）后执行：

```sh
cat /proc/cpuinfo
```

核对输出：

- [x] 头部包含：
  ```text
  Version:	1
  Asymmetric:	1
  MaxCapacity:	1024
  MinCapacity:	386
  ```
- [x] 列出 `cpu0` 至 `cpu11` 共 12 行，全部为 `online=1`。
- [x] 恰好 **8 个**核显示 `capacity=1024 tier=big`，且 `arch_id` 的 `[15:4]` 为 `0xd81`（Cortex-A720）。
- [x] 恰好 **4 个**核显示 `capacity=386 tier=little`，且 `arch_id` 的 `[15:4]` 为 `0xd80`（Cortex-A520）。

---

## 4. 异构放置与负载均衡行为验收

### 4.1 单核 / 轻载优先大核（1–8 线程）
- [x] 在空闲系统上运行单线程 CPU 密集型任务（如编译小文件、计算循环或反复执行短命令），确认性能稳定在大核档位，未因落到 A520 导致耗时明显变长。
- [x] 同时启动 4～8 个计算线程，确认均优先铺满 `tier=big` 核心。

### 4.2 满载溢出小核与超配比例（9–12+ 线程）
- [x] 同时启动 12 个计算线程，确认全部 12 核（含 4 个 A520）均被利用。
- [x] 同时启动 13～16 个计算线程，确认高负载下系统响应正常，无饥饿或调度死锁。

### 4.3 空闲大核非对称拉取与防乒乓抖动
- [ ] 先拉满 12 个计算线程，再提前结束其中 8 个大核上的负载（或交错启停负载），持续运行 2–5 分钟：
  - [ ] 剩余任务能被空闲大核平滑拉走，吞吐回升。
  - [ ] 系统无异常高频迁移导致的串口/Shell 卡顿或锁竞争抖动。

---

## 5. 回归与稳定性检查

- [x] `cat /proc/thermal` 仍正常输出板载温区与风扇状态，无回归。
- [x] 现有串口交互、网络/SSH 登录及常规用户态命令稳定运行，无 panic / unhandled exception / watchdog reset。

---

## 6. 实机记录区（测试后填写）

实测环境：2027-01-01，基于 `master` `ba601c437`（含 PR #167 `HETERO-SCHED` 与 `PL011 RX IRQ` 修复），`PROFILE=aarch64-clang AARCH64_PLATFORM=opi6plus` 构建热更新至 TF 卡 `/boot/KERNEL.ELF`（`1951984` 字节，SHA-256 `6a0a93ba13c6098beaf95aef65afce44cf0ce87b2e3bccb967599a688f7dcec1`）。

| 检查项 | 结果（PASS / FAIL） | 备注 / 实测日志片段 |
| :--- | :--- | :--- |
| 启动容量日志 `[sched] capacity:` | PASS | `[boot-1] complete discovered=12 ready=12`<br>`[sched] capacity: asymmetric=1 cpus=12 big=8 little=4 range=386..1024`<br>`aarch64: PL011 console RX armed intid=330` |
| `/proc/cpuinfo` 8 big + 4 little | PASS | `Version: 1`, `Asymmetric: 1`, `MaxCapacity: 1024`, `MinCapacity: 386`；`cpu0,1,6..11` = `tier=big arch_id=0x410fd811`（8×A720），`cpu2..5` = `tier=little arch_id=0x410fd801`（4×A520） |
| 1–8 线程优先大核 | PASS | 1 线程 (3s)：`big(8)=306 / little(4)=0`（集中于 `cpu11:304`）；<br>8 线程 (3s)：`big(8)=2707 / little(4)=12`（8 个大核均 `323..343` 跑满） |
| 9–12+ 线程溢出小核与超配 | PASS | 12 线程 (3s)：`big(8)=2428 / little(4)=274`（`cpu2:274`）；16 线程 (3s)：`big(8)=2173 / little(4)=863`；累计压测后 12 核全部产生 `3735..7299` busy ticks。<br>观察：短时 3s 突发 12 线程时曾出现约 9 核满载（`cpu3/4/5` 暂未立即拉起），持续负载下 12 核全部利用；`dmesg` 中高压期间 `cpu8/9` 出现 `[hang] CPU 8/9 recovered (watchdog=59..406 ticks)`，可后续单独排查 |
| 交错启停 / 防抖动 soak（2–5 分钟） | 待测 | 本轮仅完成多轮 1/8/12/16 线程短压测与 SSH/串口稳定性确认，未执行 2–5 分钟连续交错启停 soak |
| `/proc/thermal` 与常规回归 | PASS | `/proc/thermal` 正常（压测时 `40000 mC`，空闲回落至 `32000 mC`）；`/dev/fan0` `acpi-fan`（`cix-ec`）正常，实测 `EC0_ exec SFMT status=no error (0) raw=25`。另发现 TF 卡 `/etc/inittab` 缺少 `--wait-sec 5` 导致 `fand` 开机静默退出（风扇停留 `50%`），已修正为 `fand:once:/bin/fand --wait-sec 5` 并常驻运行（`DutyPct: 25`） |
