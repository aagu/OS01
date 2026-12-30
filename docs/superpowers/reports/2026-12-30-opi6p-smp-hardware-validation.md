# Orange Pi 6 Plus 实机验证报告（diag1–19）

2026-12-30 · OPI6P-M1 多核启动与 OPI6P-M2 USB 引导 · OS01 aarch64

**diag19 单次上电验证通过。** Orange Pi 6 Plus 从 USB 启动，8 个 Cortex-A720 和 4 个 Cortex-A520 全部上线。12 核自旋锁测试通过，11 个 AP 进入调度器空闲路径并开启 IRQ。用户态 init 启动 BusyBox ash，串口出现 `#` 提示符。验收范围截至提示符，尚未验证移除诊断代码后的正式镜像。

## 1. 测试条件

| 项目 | 实测环境 |
|---|---|
| 板卡 | CIX P1 / Sky1，PHECDA Rev A，板卡 ID 8C |
| 固件 | `BiosV1.4-W20260130-97268c4c`，BL31 `v2.7(debug):Beta_2.1.5_release` |
| 启动链 | UEFI / ACPI，BSP 和 11 个 AP 从 EL2 进入 EL1，PSCI 使用 SMC |
| 代码 | `feat/opi6p-m2`，基线 `82b1185e`，另含未提交的诊断改动与两项修复 |
| 构建 | `PROFILE=aarch64-clang AARCH64_PLATFORM=opi6plus`，按轮次替换 ESP 内的 `kernel.elf` |
| 采集 | `/dev/ttyUSB0`，115200 8N1，原始字节记录，diag19 未发送 shell 命令 |
| 外设 | Kingston DataTraveler `0951:1665`，键鼠复合设备 `0513:0318` |

硬件基线见[前一日 UEFI 采集报告](2026-12-29-orangepi6plus-uefi-hardware-info.md)。以下 CPU 编号均为 OS01 逻辑编号。CPU 0 为 BSP，CPU 2–5 为 A520。日志中的 CPU 编号与 MPIDR 的 Aff1 字段不可互换。

## 2. 两个启动阻塞点

### 2.1 PSCI_VERSION 无返回日志

| 镜像 | 对照与结果 |
|---|---|
| diag1–4 | 启动到 pre-SMP。SMC 探测未见返回，屏蔽 DAIF 后仍复现。diag3 的 HVC 对照进入固件 EL2 异常向量。 |
| diag5–11 | 将探针从 GIC 初始化前逐步前移到 RAM 初始化后，仍可复现。EL2、刚落 EL1、开启 MMU 后以及设备窗口初始化后的探测均曾返回 PSCI 1.1。 |
| diag12–13 | 空等 100 ms 后仍能返回。跳过 `arch_early_init()` 中的第一次 ktest 调用后，探针能通过 RAM 初始化，随后停在 `P0_pre_pmm`。此区间还执行了扩展检查、第二处 ktest 调用和 arena 预检。 |
| diag14–15 | 扩展检查前后、ktest 前后及 P0 的五次 `ISR_EL1` 均为零。diag15 加入 PL011 排空检查及返回首指令直写 `!`，既未收到超时信息，也未见 `!`。 |
| diag16 | 仅撤销 M0 首个 2 MiB 块，P0 首次收到 `!` 和 `0x10001`，之后的 SMC 及 `psci_init` 均通过。系统进入 AP 启动阶段，8/12 核上线。 |

[早期页表构造](../../../kernel/arch/aarch64/boot/early_mmu.c)在 OPI6PLUS 上将 `tables[2][0]` 清零。M0 的 TTBR0 和 TTBR1 共用根表，因此低地址与高半区两个别名都不再映射物理区间 `[0, 0x200000)`。按实机窗口生成的两版宿主页表中，3584 个表项仅此一项变化。diag15 与 diag16 的内核主 `.text` 一致。`P0` 的返回标记来自 [P0 诊断代码](../../../kernel/arch/aarch64/boot/main.c)。

**证据边界。** diag16–19 均通过 P0。该对照支持低地址映射与故障相关。尚无总线跟踪能把故障归因于 [boot_ext_next()](../../../shared/include/core/boot_ext.h) 的 NULL 迭代器推测读取，也未证实存在挂起的 SError。diag14、15 读不到 SMC 紧前那次仅在返回后打印的采样。此前首字符丢失在 diag16 的几个对应位置消失，丢字机制仍未确定。

### 2.2 A520 在 EL1 校验本核身份失败

diag16 的四个 A520 均收到 `CPU_ON` 成功返回，但没有完成上线确认。最终错误为 `stage=smp component=online rc=-110 cpu=2`。diag17 四核都记录 `ELMP`，即到达 AP 入口、进入 EL1、MIDR 架构字段检查通过，随后进入 `secondary_panic`。此时尚未开启 AP MMU。

diag18 记录了原始加载指令的寄存器值。四核均报 `mpidr-mismatch`。BSP 与 AP 的 `cpu_count=12`、`mpidr_table_pa=0x87000240` 和各自表项完全一致。下表中的 affinity 是 EL1 读取 MPIDR 后保留 Aff3 和 Aff2–0 的结果。

| CPU | EL2 入口 MPIDR | BSP 与 AP 表项 | diag18 EL1 affinity | diag19 EL1 affinity |
|---|---|---|---|---|
| 2 | `0x81000000` | `0x0` | `0xfb00f9ebe6` | `0x0` |
| 3 | `0x81000100` | `0x100` | `0x6f00f3fbbb` | `0x100` |
| 4 | `0x81000200` | `0x200` | `0x4f009f77fe` | `0x200` |
| 5 | `0x81000300` | `0x300` | `0x3f00fbfdb9` | `0x300` |

diag19 在 [BSP 入口](../../../kernel/arch/aarch64/head.S) 和 [AP 入口](../../../kernel/arch/aarch64/boot/secondary_entry.S) 的 EL2 路径设置 `HCR_EL2` 后执行以下四条指令，复用原有的 `isb` 和 `eret`。

```asm
mrs     x0, mpidr_el1
msr     vmpidr_el2, x0
mrs     x0, midr_el1
msr     vpidr_el2, x0
```

在该启动配置下，EL1 读取的处理器身份来自 EL2 虚拟身份寄存器。Arm 要求在首次进入 EL1 前初始化这两个寄存器，见 [Armv8-A Virtualization，第 19 页](https://developer.arm.com/-/media/Arm%20Developer%20Community/PDF/Learn%20the%20Architecture/Armv8-A%20virtualization.pdf?revision=a765a7df-1a00-434d-b241-357bfda2dd31#page=19)。

**判定。** 两处初始化使四核的 EL1 affinity 全部恢复，原校验无需放宽。直接对应失败比较的是 `VMPIDR_EL2`，本轮没有单独测试 `VPIDR_EL2`。diag18 与 diag19 的主 `.text`、`.data`、`.boot.data` 逐字节相同，反汇编中 583 条缓存维护及屏障操作的顺序一致。未更换 PPTT、切换 DTB 或修改启动元数据的缓存维护策略。

## 3. diag19 实机验收

下列行号按原始日志的 LF 分隔计数。AP 与 BSP 的逐字符输出偶有交错，核数以 [BSP 汇总](../../../kernel/arch/aarch64/smp/smp.c)及逐核记录交叉核对。

| 验收项 | 实测结果 | 证据 |
|---|---|---|
| PSCI | P0 返回 `0x10001`，收到直写标记 | 第 112 行 |
| 存储 | 10 个 xHCI 控制器均报告 `running` 和 `irq=platform`。按 GUID 选择 `usba`，根分区 `usba2`，启动分区 `usba1` | 控制器日志及第 231 行 |
| AP 校验 | CPU 1–11 均为 `ELMDSVTBAC`、`phase=6`、`fail=none`。表项与 affinity 全部一致 | 第 278–300 行 |
| SMP | `requested=12 online=12 status=PASS`，`discovered=12 ready=12` | 第 314–315 行 |
| 自旋锁 | 12 核各 1024 次，合计 12288，`status=PASS` | 第 329 行 |
| 调度与 IRQ | runtime 检查点通过，11 个 AP 均报告 `scheduler_ok=1 irq=on` | 第 337、356–366 行 |
| 用户态 | PID 1 完成 ospkg recover，启动 BusyBox 1.36.1 ash，出现 `#` | 第 395 行至末尾 |

## 4. 未闭环项与回归要求

- **正式镜像。** 仍保留跳过第一处 ktest 调用、PSCI 探针、PL011 直写及 AP 追踪。移除诊断后恢复正常调用顺序，保留两项修复，重复冷启动和重启，复核 12 核上线、自旋锁、runtime 与 shell。尚未验证持续负载或其他 AArch64 平台。
- **USB。** 键鼠出现一次 `root-port-disconnect`，随后重新枚举并绑定。尚未确认断开原因、实际按键和鼠标事件、xHCI 中断计数、受控热插拔或板载 TF 读卡器。U 盘报告不支持 `SYNCHRONIZE CACHE`，本轮未验证掉电持久性。
- **其他告警。** 固件报告 I2C 无响应，PCI 设备 `0:97:0.0` 和 `0:49:0.0` 共出现五条 BAR 转换失败。PL011 RX 使用 100 Hz 轮询。以上均未阻断本次启动。

## 5. 证据与复核

本地证据根目录为 `build/aarch64-clang/image/opi6plus/`。diag14–19 各自的 `diagN/` 目录保存镜像、内核、`SHA256SUMS` 和 `opi6p-m1-smp-diagN.log`。diag16 沿用 `[diag15]`，diag19 沿用 `[diag18]`。应按目录及镜像哈希识别版本。构建产物未随本报告纳入版本控制。

| diag19 文件 | SHA-256 |
|---|---|
| `disk.img` | `1aad88f66f1addbbbb2a157ed23b666a2ee70f48cf88f7c4f9c33b27a7209d05` |
| `kernel.elf` | `91eb51d80a769a1e671008244791c45e016785cd894a935d3eb9f568da4e01fc` |
| `opi6p-m1-smp-diag19.log`（21040 字节） | `6d868cb9492d2a8cdb3d7bd25fa4118148df840a7bf1ee40ce94a8e3e7e07170` |

从工作树根目录执行以下只读检查，可校验本地镜像与内核、复核串口记录。

```sh
cd build/aarch64-clang/image/opi6plus/diag19
sha256sum -c SHA256SUMS
sha256sum opi6p-m1-smp-diag19.log
grep -anE 'P0_pre_pmm OK|phase=6 fail=none|requested=12|discovered=12|spinlock.*active=|checkpoint=runtime|idle-ready|BusyBox' opi6p-m1-smp-diag19.log
```

## 6. 正式干净镜像复验（去诊断代码后）

已移除全部临时诊断代码（恢复 `main.c`、`smp.c`、`core/main.c`、`include/arch/aarch64/boot.h`、`include/arch/boot.h`、`memory/pmm.c` 至 `82b1185e`，恢复 `ktest_config_init_early()` 正常调用顺序），仅保留以下 3 处正式修复（共 +15 行）：

- `kernel/arch/aarch64/boot/early_mmu.c`：`AARCH64_PLATFORM_ID_OPI6PLUS` 下置 `tables[2][0] = 0`，在共享 M0 根表中同时取消低地址与高半区 PA `[0, 0x200000)` 映射。
- `kernel/arch/aarch64/head.S`、`kernel/arch/aarch64/boot/secondary_entry.S`：EL2→EL1 路径在 `eret` 前初始化 `vmpidr_el2` / `vpidr_el2`。

| 产物 | SHA-256 |
|---|---|
| `build/aarch64-clang/image/opi6plus/disk.img` | `1c421611eef291134cec673565d5e9316365e0dcf92d285aa9628d26d6a4f5c7` |
| `build/aarch64-clang/kernel/kernel.elf` | `748bea2d197db483f8ee278a8f40baccc5d048f00e36109891d1fee67e9a6439` |
| `opi6p-clean-verify.log`（348 行 / 17058 字节） | `73ad694a86b738af46c93ae6ae2de595e9490c262837372817b75d8c8eb820b2` |

- **宿主单测**：`test_aarch64_boot_layout`、`test_aarch64_pt_suite`、`test_smp_boot_sync_suite`、`test_smp_boot_unified` **4/4 PASS**（此前 `OPI6P-M2` 6/6 xHCI 单测已随 `82b1185e` 通过）。
- **真机启动**：10/10 Sky1 xHCI 控制器 `running` + `irq=platform`；`usba` Kingston DataTraveler 2.0 枚举并按 GUID 挂载 `root=usba2` / `boot=usba1`；`0513:0318` 键鼠绑定 `xhci-hid`（进入用户态前后复现一次重枚举并重新绑定成功）；`[smp] requested=12 online=12 status=PASS`；`[boot-1] complete discovered=12 ready=12`；`[spinlock] active=12 iterations=1024 total=12288 status=PASS`；`[boot-4] checkpoint=runtime status=ok`；11/11 AP `scheduler_ok=1 irq=on`；`init` 拉起 `BusyBox v1.36.1 (ash)` 并出现 `# ` 提示符。
