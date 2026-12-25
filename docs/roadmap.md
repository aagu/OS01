# OS01 优化路线图

> **基准**：`f356b9d`（2026-12-24）　**日期**：2026-12-24

本文件**只列未完成 / 进行中**的规划项，且只保留**状态与指针**——每个缺口的现状、证据、文件行号与剩余范围记在专题文档里。已完成工作见 [`changelog.md`](changelog.md)，近期闭环条目另见本文件末尾的「近期闭环索引」，文档全景见 [`README.md`](README.md)。

**专题底账**（改代码前先读对应文档）：[`arch.md`](arch.md)（aarch64 能力齐平）· [`syscall/syscall.md`](syscall/syscall.md)（P5）· [`gui/gui.md`](gui/gui.md)（P3）· [`driver/driver.md`](driver/driver.md)（P4 + aarch64 USB/显示/网卡）· [`net/network.md`](net/network.md)（lwIP + 网卡驱动）· [`build/build.md`](build/build.md)（P1 插桩）· [`libc/libc.md`](libc/libc.md) · [`signal/signal.md`](signal/signal.md) · [`fs/filesystem.md`](fs/filesystem.md) · [`testing/testing-policy.md`](testing/testing-policy.md)

## 待办总览

| 优先级 | 主题 | 未完成项 | 备注 |
|-------|------|---------|------|
| **P0** | 工程与测试基础设施 | 0 | — |
| **P1** | 安全加固 | 0 | — |
| **P2** | aarch64 适配 | 4 | 能力齐平 3（[网络栈后续](#aarch64-网络栈接入) / PCIe 二期 / E2E 套件）· 真机阻断 1（GICv2 Group 1 交接取证——仅余 RPi5 侧；Q8B 实为 GICv3，不适用本项） |
| **P3** | GUI | 3 | 优化验证 2（libc/可选能力、wm-viewer 窗口装饰圆角/直角不一致）+ aarch64 GUI 栈 1（GUI-4/5/6 与 WB-4 帧时序/surface-layer 生命周期/归档审计均已闭环；余 `lseek` 归位/可选解码库与 E2E 套件 aarch64 化） |
| **P4** | 硬件适配 | 6 | USB 2 · NVMe · HPET · ACPI S3 · ACPI `_PIC(1)` / `_PRT` |
| **P5** | ABI 扩展 / 兼容性 | 9 | syscall 与 libc 缺口，底账见 [`syscall/syscall.md`](syscall/syscall.md#roadmap-p5-abi-扩展--兼容性缺口技术底账) |
| **主线 A（方向三）** | [可验证双架构参考内核](#主线-a可验证双架构参考内核方向三) | 0 | —（`VER-1`–`VER-5`、`DUP-21` 全部闭环） |
| **主线 B（方向四）** | [垂直整合极简图形工作台](#主线-b垂直整合极简图形工作台方向四) | 0 | — |
| **专题（USB 热插拔）** | [USB 热插拔完整支持](#usb-热插拔完整支持里程碑与任务拆解) | 4 | 里程碑 M2–M5 待完成（`USBHP-1` M1 核心引擎与 `/dev/usb` 安全生命周期已实现并过 `hosttests`/`KERNEL_LOCKDEP=1`/四平台内核验证，待本地/CI QMP 实跑闭环） |
| **专题（curl）** | [curl 移植](#curl-移植) | 6 | `CURL-1`–`CURL-6`，双架构 HTTP/HTTPS 客户端 |
| **横跨 P0–P5** | [其他 OS 设计借鉴](#其他-os-设计借鉴) | 7 | `os01_pledge` v1 待完整 QEMU 闭环 + 6 项新增架构借鉴（**下一阶段重点：方向 2 工作台/窗口协议与方向 4 UDM `devres`/宿主机驱动沙箱**；事件队列 P5 已随 `WB-1` 闭环） |

推进顺序：在主线 A（`VER-1`–`VER-5`）与主线 B（`WB-1`–`WB-4`）首轮闭环后，下一阶段重点推进 [其他 OS 设计借鉴](#其他-os-设计借鉴) 中的 **方向 2（工作台与窗口协议演进，`OSREF-2`）** 与 **方向 4（UDM `devres` 与宿主机驱动验证，`OSREF-4`）**，其余 4 个方向按需服务双主线与实机迭代；原有 P1–P5 遗留项继续按需收敛，不盲目扩张通用 Linux 兼容清单。

---

## 长期差异化主线与任务拆解（2026-12-17 确立）

OS01 已具备双架构实机运行、SMP 多线程、动态链接、SSH、`ospkg`、自研合成器 `user/wm`、`tcc` 与 `dte` 等完备基座。为避免个人项目陷入无止境的“低配版 Linux 兼容清单”，后续聚焦**两条可长期维持且互为支撑的差异化主线**：

- **范围守门原则**：① **拒绝非必要大依赖**——不为了移植重型通用桌面/GNU 套件引入庞大兼容层；② **新机制必带自动化门禁**——内核与 IPC 改动同步固化 hosttest 或双架构 QEMU E2E 回归；③ **小步独立交付**——每项任务控制在 1–2 周可合并粒度，保持 `master` 随时可实机启动。

### 主线 A：可验证双架构参考内核（方向三）

目标：打造开源界稀缺的“纯 C 现代代码 + 真双架构实机运行 + 确定性高可测”内核工程范本。

| 编号 | 优先级 | 任务与范围 | 前置 / 关联 | 独立验收标准 |
|------|--------|-----------|------------|--------------|

### 主线 B：垂直整合极简图形工作台（方向四）

目标：不追逐 X11/Wayland/浏览器生态，围绕自研 `user/wm` + `libwm` + `libgui` + `terminal` + `dte` + `tcc` 打造低延迟、架构纯净的极简开发者工作台。

| 编号 | 优先级 | 任务与范围 | 前置 / 关联 | 独立验收标准 |
|------|--------|-----------|------------|--------------|

### 推荐三阶段推进节奏

1. **阶段一（已闭环）**：`VER-1`（AArch64 跨核 IPI quiesce ✅）与 `WB-1`（BSD `kqueue`/`kevent` + 事件驱动 `user/wm` 消除 20ms 轮询 ✅）均已完成。
2. **阶段二（已闭环）**：`VER-2`（`ext2`/`bcache` 崩溃一致性测试框架与写序加固 ✅）→ `VER-3`（mini-lockdep 与确定性并发测试 ✅）→ `VER-4`（双架构串口控制器 UDM 接线与 `DEVICE_CLASS_TTY` 发布 ✅）。
3. **阶段三（已闭环）**：`WB-2`（多窗口开发者工作台 + 双架构 WM E2E ✅）→ `WB-4`（`libgui` 帧时序/资源生命周期/归档审计 ✅）→ `WB-3`（网络透明 `wm_proto` v2 + 主力机原生 SDL2 viewer ✅）→ `VER-5`（双架构实机 Bring-up 手册与驱动接入模板 ✅）。

---

## USB 热插拔完整支持（里程碑与任务拆解）

底账：[`driver/driver.md`](driver/driver.md#udm-4-动态热插拔与设备树电源管理2026-12-06) · 现有基础：UDM-4 `device_hot_unplug()` 与 `s_registry_lock`/`s_class_lock`、USB 总线契约（`kernel/bus/usb/core.c`）、`xhci.c` 底层枚举/Slot 清理原语、`xhci_hid.c` 单向拔出退役逻辑。

目标：按 **5 个垂直切片里程碑（M1–M5，预估 Agent 总工期 1.5–2 周）** 落地完整版 USB 热插拔。**执行原则**：每个里程碑均独立完成「设计方案（Spec/Plan）→ 内核/驱动改造 → 自动化验收（`hosttests` + 双架构 QEMU/实机）」闭环后再合入 `master`，不将设计与测试集中拆为孤立阶段。

| 编号 | 里程碑 / 状态 | 优先级 | 独立方案与改造范围 | 前置 / 关联 | 独立验收标准 |
|------|--------------|--------|-------------------|------------|--------------|
| **USBHP-1** | M1 核心引擎与 `/dev/usb` 安全生命周期<br>✅ 已实现（待本地/CI QMP 实跑） | P0 | **方案**：控制器级事件队列、跨层锁序与 `devfs` 安全注销设计。<br>**改造**：① 从 `xhci_hid.c` 抽离统一热插拔 kthread（无 HID 时也启动）；② `xhci.c` 消费 `XHCI_TRB_TYPE_PORT_STATUS_EVT` 入有界队列（去抖 + 防丢失）并补齐 Slot/EP 回收复用；③ `devfs.c` 新增 `devfs_unregister()` / `devfs_unregister_path()`（已打开句柄安全返回 `-ENODEV`）；④ `usb_devfs.c` 去除一次性发布与裸 `xhci_slot *`，改为引用计数动态增删 `/dev/usb/...` | UDM-4、`VER-3` `mini-lockdep` | `hosttests` 覆盖 PSC 队列去抖/溢出、Slot 回收与持已打开 `/dev/usb/...` fd 拔出零 UAF；`KERNEL_LOCKDEP=1` 全绿；双架构 QEMU QMP `device_add`/`device_del` 最小闭环验证 `lsusb` 与 `/dev/usb` 动态增删 |
| **USBHP-2** | M2 HID 键鼠重连与多级 Hub 级联拓扑<br>✅ 已完成（双架构 QMP E2E 验收通过） | P0 | **方案**：多级 Hub 运行期拓扑树增删、级联断开顺序与 HID 重绑定设计。<br>**改造**：① `xhci_hub.c` 支持运行期端口状态监控与 Hub 拔出时子树自底向上递归销毁；② `xhci_hid.c` 接入 `USBHP-1` 事件流，实现 Root Port 与 Hub 下游 HID 键鼠断连退役后的动态重枚举与重绑定（保留拔出补发按键抬起防粘连） | `USBHP-1` | `hosttests` 覆盖多级 Hub 级联拔出顺序、HID 反复重绑定与按键防粘连、`KERNEL_LOCKDEP=1` 全绿；双架构 QEMU QMP 连续多轮拔插直连与 Hub 下游键鼠，恢复输入且无粘连键 |
| **USBHP-3** | M3 MSC U 盘运行期安全热插拔<br>✅ 已完成（双架构 QMP E2E 验收通过） | P0 | **方案**：块设备运行期注销、孤儿引用计数、在途 I/O 取消与 `bcache` 清理设计。<br>**改造**：① `blockdev.c` 新增运行期 `block_device_unregister()`（级联下线分区子设备、在途读写返回 `-EIO` 不死锁、`bcache_drop_device()` 丢弃脏块防污染）；② `xhci_msc.c` 重构 `s_msc_ctxs[]` 槽位回收与动态 `probe`/`disconnect`，随插拔动态发布/注销 `/dev/sdX` 及分区 | `USBHP-1` | `hosttests` 覆盖插拔与块 I/O 并发竞态、分区级联下线与脏 `bcache` 丢弃、`KERNEL_LOCKDEP=1` 全绿；双架构 QEMU QMP U 盘热插拔 E2E 验证 `/dev/sdX` 动态增删、在途拔盘返回 `-EIO` 不崩溃、重插恢复读写 |
| **USBHP-4** | M4 xHCI 中断驱动化<br>✅ 已完成（双架构 QMP E2E 验收通过） | P1 | **方案**：双架构 xHCI PCI MSI/MSI-X 与平台 GIC/RP1 中断路由及轮询回退设计。<br>**改造**：① xHCI 接入 MSI/MSI-X（`x86_64`/AArch64 PCIe）与平台中断（RPi5/Q8B），事件环中断直接唤醒热插拔 kthread 与传输完成路径，消除空闲常驻轮询；② 保留中断不可用或异常时的轮询自动回退门禁 | `USBHP-1`（可与 `USBHP-2`/`3` 串行或并行） | `hosttests` 覆盖中断/轮询切换与唤醒防丢事件契约；双架构 QEMU E2E 验证 `/proc/devices` 与中断计数增长、空闲零轮询唤醒，且现有 QMP 热插拔用例在中断模式下全绿 |
| **USBHP-5** | M5 动态挂载（`mount`/`umount`）与实机回归<br>✅ 代码与双架构 QMP E2E 已完成；RPi5 实机回归已归档（2026-12-24，`docs/driver/usb-hotplug-hw-regression.md` §3.1：热插拔覆盖 + mount/EROFS 通过；RP1 `irq_mode=poll` 三层缺陷链前两层已修，第三层固件残留待冷启动区分与接管修复） | P2 | **方案**：`mount`/`umount` 系统调用 ABI、VFS 挂载点繁忙引用检查与拔盘强制卸载降级设计。<br>**改造**：① 补齐 `mount`/`umount` 内核入口、libc 封装与 `audit_libc_api` 登记，支持安全卸载与拔盘后 `umount -f` 清理；② 在 RPi5 与 x86_64（Ryzen 7845HX）开展物理插拔、供电波动与多品牌 U 盘/Hub/键鼠实机回归 | `USBHP-3`、`USBHP-4` | `audit_libc_api` 与 `hosttests` 全绿；双架构 QEMU QMP E2E 验证热插 U 盘 → `mount` → 文件读写 → `umount` → 拔盘及未卸载拔盘降级；双平台实机热插拔日志归档至 `docs/driver/` |

**推荐推进顺序**：`USBHP-1` → `USBHP-2` → `USBHP-3` → `USBHP-4` → `USBHP-5`。每个里程碑完成后即具备独立可用增量与自动化回归门禁，支持随时在 `master` 上交付与回滚。

---

## P2 aarch64 适配

底账：[`arch.md`](arch.md#aarch64-能力齐平剩余缺口roadmap-p2-的技术底账) · [`driver/driver.md`](driver/driver.md#aarch64-usb--hid--显示接入2026-11-28)

### 能力齐平：对标 x86_64 的剩余缺口

| 任务 | 剩余范围 | 前置 |
|------|----------|------|
| [aarch64 网络栈后续](#aarch64-网络栈接入) | **剩余**：QEMU 端口转发（默认 `127.0.0.1:2222 -> :22`）下的 aarch64 自动化 SSH 登录验收（实机 Dropbear SSH 已在 RPi5 与 Q8B 验证通过） | 复用现有 VFS、用户态、定时器、GIC 和 virtio-mmio |
| PCIe 总线二期 | **剩余**：带非 1:1 `dma-ranges` 窗口的通用 PCIe 端点硬件真机取证（Q8B 仅 TC956x、RPi5 仅板载 RP1）。底账见 [`arch.md`](arch.md#缺口-1pcie-总线二期与设备生态) | PCIe 一期 ✅ |
| E2E 套件 aarch64 化 | `test-qemu` 的 **27 个 x86-only 套件**仍待按需逐套件解禁；aarch64 侧已有 `test-aarch64 MODE=<...>`（**共 21 种 MODE**）+ `test-aarch64-pcie` + `SUITE=aarch64-*` **19 项**（含 `aarch64-wm`、`aarch64-terminal-wm`）（含 `aarch64-systest`）+ `test-contract`。**剩余**：按需迁移其余 x86-only E2E 套件（如 `terminal-present` 等） | 无硬前置 |

### aarch64 网络栈接入

首期 QEMU `virt` 网络栈与双真机（RPi5 `rp1-eth` MSI-X、Dragon Q8B `tc956x` Poll）IRQ/DMA 取证已完成（闭环记录见 [`changelog.md`](changelog.md#2026-12-05)）。

| 后续项 | 剩余范围与验收 |
|--------|----------------|
| aarch64 SSH 登录验证 | Dropbear 已随两架构镜像装盘（`config/rootfs.mk` 的 `/bin/dropbear`）并由 `config/inittab.aarch64` 的 `sshd:once` 自启，`mk/components/dropbear.mk` 支持 aarch64；实机 Dropbear SSH 已在 RPi5 与 Dragon Q8B 验证通过；**剩余**为 QEMU 端口转发（默认 `127.0.0.1:2222 -> :22`）下的自动化登录验收 |

### 真机阻断：树莓派 5 & Radxa Dragon Q8B

两块真机的早期内核路径与 USB 根盘启动均已打通（RPi5 与 Dragon Q8B 均已引导至 `init` → BusyBox ash；Q8B 另已通过 ACPI `MCFG` → PCIe ECAM 的 `lspci` 验收）。

| 问题 | 类别 | 状态 / 剩余解法 | 底账 |
|------|------|-----------------|------|
| **GICv2 Group 0 / NS Group 1 交接取证** | 条件阻断 | ✅ 软件侧已就绪（PMR 写后读回审计已在代码中）；**仍待** TF-A Group 1 实测 + 实机 IRQ 覆盖（CNTP 每核 / 定向 SGI / **物理 SError 注入**）——**仅余 RPi5 侧**（PL011 RX→TTY 已由 RPi5 取得真机证据，2026-11-28，MSI-X 路径，**不属** TF-A Group 1 交接）；**Q8B 实为 GICv3（`intids=992`）不适用本项**，其 CNTP 每核 / 跨核 shootdown / `dynamic_smp_probe` 已于 2026-12-12 取得真机证据 | [`arch.md`](arch.md#aarch64-serror-与-gicv2-phase-22026-11-21) · [RP1 IRQ](testing/aarch64-rp1-irq.md) |

**平台能力上限（非阻断）**：PA 上限 40-bit / 1 TiB（未实现 `PARange` 动态探测——全树无 `ID_AA64MMFR0` 读取，IPS 为编译期硬编码）；identity map 默认 [0x0, 0x80000000)，启动块 ≥ 0x80000000 时扩到 [0x0, 0xC0000000)。详见 [`arch.md`](arch.md#平台能力上限非阻断选型需知)。

## P3 GUI

底账：[`gui/gui.md`](gui/gui.md#p3-gui-后续规划中)

| 项 | 剩余范围 | 依赖 |
|----|----------|------|
| libc / 可选能力 | ① `lseek` 归位到 `libc/include/unistd.h`（声明仍在 `libc/include/sys/stat.h`）② 图片解码库（FreeType / ThorVG 等）随 LVGL 移除后全树无 vendored 源码，若要支持需重新引入并逐项审计（`pthread` v1 含递归 mutex / cond / TSD 已于单进程多线程专题闭环；帧时序、surface/layer 生命周期与归档审计已随 `WB-4` 闭环） | — |
| aarch64 GUI 栈 | 显示驱动（Bochs Display PCIe + RPi5 VideoCore mailbox，`setres -l` 真机已取证）已就绪；**仍缺**：`gfx`/`gui`/`gui-desktop` E2E 套件仍是 x86-only | 显示驱动 ✅ |
| wm-viewer 窗口外观 | 宿主机 SDL2 `wm-viewer` 窗口顶部标题栏为圆角边、底部为直角边，视觉不统一；待统一窗口圆角/直角装饰策略（或改为客户端自绘窗口装饰） | — |

## P4 硬件适配

底账：[`driver/driver.md`](driver/driver.md#roadmap-p4-硬件适配待办技术底账)

| 项 | 剩余范围 | 借鉴 |
|----|----------|------|
| 真机启动 (USB) | x86_64 侧仍需制作实机可引导 USB 盘，验证 UEFI + bootloader + xHCI 实机自举路径，并采集控制器 BDF、固件版本、外设 `VID:PID`、协商速度、拓扑与热拔插日志。代码路径与 QEMU 验收已闭环（`SUITE=usb-boot` 6/6 + `SUITE=usb-hid`）；**aarch64 侧已先行闭环**（RPi5 真机 USB 根盘） | Tilck |
| USB 大容量存储覆盖 | 现仅 **BOT**（协议 0x50）、**512 字节逻辑块**、**32 位 LBA**；**无 UAS**、**无 4Kn**、**无 >2 TiB**、**热插拔重探测与用户态挂载入口**已通过 [`USBHP-3` / `USBHP-5`](#usb-热插拔完整支持里程碑与任务拆解) 闭环（`xhci_msc` 动态插拔 + `SYS_mount`/`SYS_umount2` + `/bin/mount` & `/bin/umount`） | Linux usb-storage |
| NVMe 驱动 | PCIe NVMe 1.4+ 控制器，Admin/IO 队列对与 Doorbell 机制，替代 AHCI 成为高性能块设备（`kernel/` 下无任何 nvme 代码） | Linux nvme / HelenOS |
| HPET clocksource | 真实硬件跨平台高精度定时器源（全树无 hpet 实现） | — |
| ACPI 电源管理（休眠） | **FADT 仅取 offset 64 的 PM1a 块**、**MADT entry 全量解析**，**DSDT/AML 未解析**；**S5 关机已闭环**。**剩余 S3 睡眠/唤醒**（SLP_TYP 选择、进入与唤醒路径、真机验证） | — |
| ACPI `_PIC(1)` 与 DSDT `_PRT` 中断路由 | 当前无 AML 解释器，x86_64 `x86_pci_route_gsi()` 优先信任固件写入 `0x3C` 的 `int_line`，未分配时回退 Q35 公式（`16 + ((slot + pin - 1) & 3)`），未切换 `\_PIC(1)` APIC 模式且 `arch_irq_register_gsi()` 不支持共享 GSI。**剩余**：接入轻量 AML 解释器（如 uACPI / LAI）→ 切 ACPI 模式并执行 `\_PIC(1)` → 按桥拓扑求值 `_PRT` / `LNKx._CRS` → 同步 IOAPIC 触发极性与共享 GSI 链，以覆盖真机 UEFI 与多级 PCIe 桥 | Linux ACPI PCI IRQ / uACPI |

## P5 ABI 扩展/兼容性

底账：[`syscall/syscall.md`](syscall/syscall.md#roadmap-p5-abi-扩展--兼容性缺口技术底账) · [`libc/libc.md`](libc/libc.md#5-已知限制) · [`signal/signal.md`](signal/signal.md#信号侧缺口汇总roadmap-p5) · [`fs/filesystem.md`](fs/filesystem.md#procfs-缺口roadmap-p5)

依赖链：`ELF loader ✅ → 动态链接器 T1/T2/T3/T4 ✅（双架构）→ Alpine apk/musl`；`futex ✅ → 原生 1:1 线程 + pthread v1 ✅（剩余 Linux SYS_clone 与 rwlock/barrier/atfork）`；`socket ✅ → AF_UNIX 流式 + SCM_RIGHTS + memfd_create ✅`；`mbedTLS ✅（仅入库为 `libmbedtls.a`；`ospkg` 已直接使用其 SHA-256 做包校验，但未接入 BusyBox）→ HTTPS`；`ospkg ✅（原生包管理客户端，2026-12-10）→ 自有包生态`。

| 项 | 剩余范围 |
|----|----------|
| 动态链接器 | **剩余**：① dlopen/dlsym ② GNU hash（库侧严格拒绝）③ `.so` 内 TLS ④ lazy PLT（当前 eager）⑤ 解释器 ABI 裁决——GNU-note 主镜像 + PT_INTERP 维持 exec 两入口 `-ENOEXEC`，打开前须先裁决「解释器任务级 ABI 分流」 |
| rt_sigaction | 现代信号语义（SA_RESTART / si_value / 实时信号）——**载体已有**（`sys_native_signal` 存取 `sa_flags`/`sa_mask`/`sa_restorer`，trap 侧合入 `sa_mask`，libc `sigaction()` 是真实入口），**但三项语义 0/3**：内核仍无原生 `SYS_sigaction`，兼容层只转发到 `SYS_signal`，`SA_RESTART` 全树零消费、无 `si_value`、无实时信号（`NSIG 32`） |
| clone/pthread | **原生多线程 + `pthread` v1 已闭环**（`SYS_thread_create`/`gettid`/`thread_exit`/`sched_yield`/`tgkill` + `pthread_create`/`join`/`detach`/`mutex`[NORMAL/RECURSIVE/ERRORCHECK]/`cond`/`once`/TSD）；**剩余**：Linux 兼容 `SYS_clone`（nr 56 仍映射 `SYS_fork`）、`pthread_rwlock_*` / `pthread_barrier_*` / `pthread_atfork` / POSIX 信号量，以及 AArch64 跨核 IPI `mm` quiesce |
| FIFO 命名管道 | `S_IFIFO` 语义 + mkfifo（当前仅有 pipe 的合成 stat，无 mkfifo） |
| 作业控制（剩余） | **只剩 stop/continue 状态机 + SIGCONT 恢复 + shell 的 bg/fg/jobs**——`TASK_STOPPED` 有定义但内核无任何置位点，TTY 明确丢弃 VSUSP 字符（控制终端与前台进程组语义已具备，无需重做） |
| /proc 完善 | **剩余**：`/proc/<pid>/stat` 不存在；`status` 仍缺 signal mask 与 utime/stime；`cmdline` 完全缺失。**相邻但不属本项**：per-open 的 `/proc/<pid>/maps` 快照、`/proc/platform` 与 `/proc/boot_id`（平台/启动标识而非 per-pid 内容） |
| HTTPS/TLS | aarch64 网络套件的 HTTPS 用例仍待接入。curl 的 TLS 后端、证书校验和镜像验收见 [curl 移植](#curl-移植) 的 `CURL-5`、`CURL-6`。 |
| AF_UNIX/socketpair | **剩余**：抽象地址、数据报（`SOCK_DGRAM`）待后续按需补齐 |
| Alpine apk/musl | musl 二进制包兼容路线——前置裁决见「动态链接器」行的解释器 ABI 裁决。**相邻但不覆盖本项**：OS01 原生包管理路线 `ospkg`（static-PIE 客户端）已闭环，但走自有索引与包格式，**不等价于** apk 仓库兼容 |

## curl 移植

首版以 curl 8.24.0 为基线，为 `x86_64-clang` 和 `aarch64-clang` 交付 static PIE `/bin/curl`，支持 IPv4、HTTP/1.1 和默认校验证书的 HTTPS。配方放在 `os01-packages`，主仓负责锁定产物和镜像集成。可配置 DNS、异步 DNS、HTTP/2、HTTP/3、SFTP 和压缩支持留待后续评估。

| 编号 | 任务 | 前置 | 独立验收标准 |
|------|------|------|--------------|
| **CURL-1** | 补齐 IPv4 非阻塞 TCP 连接语义，提供 `getsockopt(SOL_SOCKET, SO_ERROR)` | 现有 lwIP socket 和 `poll()` | 双架构 syscall E2E 用独立探针覆盖连接成功、拒绝和等待超时。成功后 `SO_ERROR` 返回 0，拒绝连接返回 `ECONNREFUSED`，等待超时在约定时限内结束。 |
| **CURL-2** | 验证首版使用的同步 IPv4 解析路径，复用 libc `getaddrinfo()` | 现有 UDP 和 QEMU 网络 | 双架构 QEMU 用受控 DNS 服务验证 IPv4 字面量、域名 A 记录、域名不存在和无应答超时。探针直接调用 libc。 |
| **CURL-3** | 在 `os01-packages` 新增 curl 配方，用最小 SDK 交叉构建 HTTP/1.1 CLI | 最小 SDK。网络验收依赖 `CURL-1`、`CURL-2` | 双架构产出无 `PT_INTERP` 的 static PIE 候选，QEMU 中 `curl --version` 可运行。通过测试镜像使用候选产物，对本地 HTTP 服务验证 IP 与域名下载、`-L` 重定向、拒绝连接和连接超时。 |
| **CURL-4** | 给配方构建提供同架构、按摘要锁定的目标依赖，并将依赖摘要纳入缓存键 | 现有 SDK 和包缓存 | 用现有 `mbedtls-dev` 双架构产物验证依赖注入。固定输入可重复命中缓存，更新依赖摘要会重建，缺失或架构不匹配时构建失败。 |
| **CURL-5** | 补齐 mbedTLS 客户端配置，接入 PSA Crypto、OS01 系统熵源和文件式 PEM CA 加载 | 现有 mbedTLS 配方、`getrandom()` 和 RTC | 双架构最小 TLS 客户端使用目标归档链接，在 QEMU 读取有效实时时钟和测试 CA 文件，对本地 TLS 1.2 服务完成证书及主机名校验。未知 CA 和主机名不匹配时握手失败。 |
| **CURL-6** | 启用 curl 的 mbedTLS 后端，适配 OS01 单归档链接，锁定产物并将 `/bin/curl` 和默认 CA bundle 纳入镜像 | `CURL-3`、`CURL-4`、`CURL-5` | 双架构从常规镜像运行 `/bin/curl`。`curl --version` 显示 HTTPS 和 mbedTLS，HTTP 回归通过，默认 CA 路径与 `--cacert` 均能加载信任根。受控 HTTPS 用例覆盖可信证书成功以及未知 CA、过期证书、主机名不匹配失败。 |

`CURL-1`、`CURL-2`、`CURL-4`、`CURL-5` 可各自实现和验收。`CURL-3` 可先验证构建产物，待 socket 和 DNS 验收后完成 HTTP 回归。`CURL-6` 在 HTTP、目标依赖和 TLS 三项验收通过后接入镜像。

## 其他 OS 设计借鉴

围绕 OS01「可验证双架构参考内核 + 垂直整合极简图形工作台」的双主线定位，筛选出 6 项**实现体量可控、正交性强、非重型 Linux 兼容负担**的外部 OS 设计纳入后续路线图。**执行原则**：每项均按垂直切片独立完成「设计方案（Spec/Plan）→ 核心实现 → 自动化验收（`hosttests` / `KERNEL_LOCKDEP=1` / 双架构 QEMU E2E）」闭环后再合入 `master`。

**下一阶段重点**：优先推进 **方向 2（`OSREF-2`：工作台与窗口协议演进）** 与 **方向 4（`OSREF-4`：UDM `devres` 与宿主机驱动验证）**；其余 4 个方向（`OSREF-1` / `OSREF-3` / `OSREF-5` / `OSREF-6`）作为后续排期按需承接。

| 编号 | 建议优先级 | 方向与首版垂直切片范围 | 独立验收标准 | 设计来源 |
|------|-----------|----------------------|--------------|----------|
| **OSREF-0** | P1（v1 已实现） | **让用户程序主动收紧系统调用权限（`os01_pledge` v1）**。已落地 `SYS_pledge=100` 与 `OS01_PLEDGE_{STDIO,PATH_OPEN,ALL}` 单向收紧 ABI、进程级 `thread_group_t` 共享与 `fork`/`exec` 继承，以及原生/Linux 兼容入口共用的 `syscall_dispatch()` 策略门禁。 | 8 组宿主测试（含 `test_pledge`）及双架构内核/UEFI/`systest` 构建与 catalog 校验已通过；`user/systest` 已接入双架构 `pledge_path_open` 与 x86_64 `pledge_linux_abi_compat`，待宿主环境完成完整镜像 QEMU E2E 闭环验证。详见 [设计方案](superpowers/specs/2026-12-22-syscall-pledge-design.md)。 | OpenBSD [pledge(2)](https://man.openbsd.org/pledge.2) |
| **OSREF-2** | **P1（下一阶段重点 · 方向 2）** | **窗口系统与工作台协议演进（`wm_proto` 轻量 IDL + `layer-shell` 分层 + 虚拟控制接口）**。① 引入极简声明式 `.ipc` IDL 脚本自动生成 `wm_proto` 编解码与边界校验，统一本地 `AF_UNIX` 与远程 TCP 通道；② 在 `wm_proto` 中新增 `layer`（`BACKGROUND`/`NORMAL`/`TOP`/`OVERLAY`）与 `exclusive_zone` 属性，将内置壁纸 `wm_wallpaper` 拆为独立客户端并支持状态栏/弹窗；③ 暴露工作台虚拟控制节点（如 `/proc/wm/` 或 `/dev/clipboard`），支持从 `ash`/`dte` 直接脚本化控制缩放与剪贴板。 | 轻量 IDL 生成产物纳入构建与一致性检查；`hosttests` 覆盖协议越界/畸形包与分层布局裁剪；双架构 QEMU WM E2E 验证独立壁纸客户端、焦点层叠、远程 `wm-viewer` 兼容及 shell 控制节点读写全绿。 | Wayland `wlr-layer-shell` · Plan 9 `rio` (`/dev/wsys`) · SerenityOS `LibIPC` |
| **OSREF-4** | **P1（v1–Phase 4 全量实现 · 方向 4）** | **UDM 设备托管资源（`devres`）与宿主机驱动沙箱**。v1 已落地 `kernel/device/devres.c` LIFO 托管资源核心（`devm_kmalloc`/`devm_kzalloc`/`devm_kfree`、`devm_add_action`/`devm_add_action_or_reset`、`devm_request_irq`、`devres_release_all`）及 `udm_sandbox` 宿主机沙箱，首批迁移 `serial_udm`/`xhci_pci`/`xhci_platform`/`q8b_xhci`；Phase 2 补齐 ① `DEVRES_FLAG_RETAIN_ON_UNSAFE` / `devres_release_all_ex()` 与 `DEVICE_UNSAFE` 隔离保留语义（`dma_retained` 设备仅释放非保留资源，隔离内存/MMIO 延至 `device_put()` 终结）；② 总线无关 `devm_mmio_map`/`devm_mmio_unmap`（配双架构 `arch_mmio_map`/`arch_mmio_unmap`）与 PCI 托管接口 `devm_pci_iomap`/`devm_pci_iomap_range`/`devm_pci_iounmap`、`devm_pci_request_irq`/`devm_pci_free_irq`（覆盖 MSI-X/MSI/INTx 分配与统一释放），完成 `xhci_pci` 全托管迁移；③ 扩展 `udm_sandbox` MMIO/MSI-X/MSI/INTx 沙箱并补齐宿主与 ASan/UBSan/Lockdep 用例；Phase 3 将其余四个跨架构 PCI 驱动（`pvpanic`、`ahci`、`e1000`、`virtio_pci`+`virtio_net_pci`）全量迁移至 `devm_kzalloc`、`devm_pci_map_bar_mmio`/`devm_pci_iomap_range`、`devm_pci_request_irq`/`devm_request_irq` 与 `devm_quarantine_retain_ptr`，在保留 `DEVICE_UNSAFE` 隔离、ARCH-9 INTx GSI 重定向与既有同步拆解顺序的前提下统一消除手工 `kfree`/IRQ 清理样板；Phase 4 补齐其余全部平台、VirtIO 与 USB UDM 驱动（`virtio_blk`、`xhci_platform`+`rp1_xhci`+`q8b_xhci`、`rp1_eth`、`q8b_sdhci`、`q8b_fan`、`xhci_hid`），通过 `devm_kzalloc`、`devm_add_action`/`devm_add_action_or_reset` 与 `devm_quarantine_retain_*` 实现 DMA/状态隔离与幂等拆解，达成 OS01 UDM 驱动 `devres` 全覆盖。 | 15 组宿主机测试（含 `test_ahci_lifecycle`、`test_e1000_instances`、`test_virtio_pci_net_suite`、`test_devres`、`test_udm_driver_sandbox`、`test_lockdep`、`test_pci_driver_model` 及串口/xHCI/USB 回归）、`HOST_SANITIZE=1`（ASan+UBSan+LSan+Lockdep，其中 `test_virtio_pci_net_suite` 零 ASan/UBSan 报错且现代 PCI 驱动零泄漏）与 catalog/scenarios 校验全绿；双架构内核构建及 QEMU E2E 回归通过（`x86_64-clang`: `test-qemu-usb-boot` + `test-x86-pci-msi` PASS；`aarch64-clang`: `test-aarch64-usb-hid` + `test-aarch64-pci-msi` PASS）。详见 v1 [设计方案](superpowers/specs/2026-12-24-osref4-udm-devres-sandbox-design.md)/[实施计划](superpowers/plans/2026-12-24-osref4-udm-devres-sandbox-plan.md)、Phase 2 [设计方案](superpowers/specs/2026-12-24-osref4-devres-pci-mmio-quarantine-design.md)/[实施计划](superpowers/plans/2026-12-24-osref4-devres-pci-mmio-quarantine-plan.md)、Phase 3 [设计方案](superpowers/specs/2026-12-24-osref4-pci-drivers-devres-design.md)/[实施计划](superpowers/plans/2026-12-24-osref4-pci-drivers-devres-plan.md) 与 Phase 4 [设计方案](superpowers/specs/2026-12-25-osref4-platform-nonpci-devres-design.md)/[实施计划](superpowers/plans/2026-12-25-osref4-platform-nonpci-devres-plan.md)（Phase 4 验证：13 组宿主机测试含 `test_virtio_blk_udm`/`test_xhci_ext_suite`/`test_aarch64_rp1_eth`/`test_sdhci_suite`/`test_fan_suite`/`test_usb_hotplug` 及 `HOST_SANITIZE=1`、catalog/scenarios、双架构内核与 QEMU E2E `test-qemu-usb-boot`/`test-qemu-usb-hid`/`test-aarch64-usb-hid`/`test-aarch64-pci-msi` 全绿）。 | Linux `devres` (`devm_*`) · NetBSD Rump Kernel |
| **OSREF-1** | P2（方向 1） | **目录级路径沙箱（`unveil`）与可选能力模式（Capsicum）**。在 `os01_pledge` v1 基础上新增进程级定长路径白名单前缀表（`r/w/x/c` 掩码），在 VFS `namei` 解析入口强制校验并支持单调锁死；评估基于目录 fd 的相对 `openat` 防 `..` 逃逸模式，首批接入 `dropbear`/`ospkg`/`wm` 缩窄权限边界。 | `hosttests` 与双架构 `systest` 覆盖白名单收紧、符号链接/`..` 逃逸拦截、子进程继承与越权 `-EACCES`/`-ENOENT` 行为；接入首个守护进程并过双架构 QEMU E2E。 | OpenBSD [unveil(2)](https://man.openbsd.org/unveil.2) · FreeBSD Capsicum |
| **OSREF-3** | P2（方向 3） | **面向物理介质与热拔插的 `ext2` 崩溃一致性深化**。在已闭环的 `VER-2`（`crash_disk` + `ext2_write_barrier`）之上，扩展可编程写乱序（reordering）与未卸载热拔盘组合断电注入，并按需补齐极简元数据写序加固（类 Soft Updates 依赖序或轻量独立 redo-log 环），进一步降低物理机直接断电与热拔 U 盘的元数据损坏风险。 | 扩展 `test_ext2_crash_consistency` 覆盖写乱序 + 热拔组合断电切片并通过 `ext2_fsck_checker` 与离线 `e2fsck -fn` 零错误；双架构 QEMU `USBHP-5` 意外拔盘重挂回归全绿。 | CrashMonkey / Alice / FSCQ · BSD Soft Updates |
| **OSREF-5** | P2（方向 5） | **零锁 Per-CPU 二进制事件追踪与显式内核契约**。① 新增 Per-CPU 固定大小无锁二进制事件环（`timestamp`/`cpu`/`event_id`/`arg0`/`arg1`），在调度切换、IRQ、IPI TLB shootdown、`futex` 与 WM 帧提交处埋点，经 `/proc/trace` 导出为 Chrome Trace JSON 以直接拖入 Perfetto UI 分析；② 配合 `KERNEL_LOCKDEP=1` 补齐 `preempt_count`/`irq_depth` 与 `ASSERT_CAN_SLEEP()` 显式运行时契约。 | `hosttests` 覆盖环形覆盖、多核并发写入与导出格式校验；中断/关抢占上下文误睡眠触发 `ASSERT_CAN_SLEEP()` 负向用例通过；双架构 QEMU 实采 `/proc/trace` 可被脚本无损转换为 Perfetto JSON。 | Linux `ftrace` ring buffer · `might_sleep()` · seL4 显式契约 |
| **OSREF-6** | P2（方向 6） | **UEFI A/B 双槽原子更新与启动失败自动回滚**。在 `boot/uefi` 与 ESP 分区引入轻量 `bootstate`（`active_slot`/`pending_slot`/`boot_tries`），`ospkg` 更新内核或系统基础包时写入非活动槽位并置尝试计数；用户态 `init` 启动至健康点后写入 `boot_ok` 提交，若早期崩溃则下次上电自动回滚旧槽位，提升 RPi5 与 x86_64 实机迭代效率。 | `hosttests` 覆盖状态机切换、尝试计数耗尽回滚与坏配置容错；双架构 QEMU 模拟坏内核槽位自动回滚到可用槽位 E2E 通过，并在物理机验证远程更新与回滚闭环。 | Android A/B Boot Slots · OSTree |

**推进与范围约束**：
- **优先级节奏**：下一阶段先并行或交替推进 `OSREF-4`（先落 `devres` 核心再接 Mock 驱动沙箱）与 `OSREF-2`（先落 `.ipc` 轻量 IDL 与 `layer-shell` 拆分，再暴露虚拟控制接口）；随后结合实机调优需求推进 `OSREF-6` / `OSREF-5`，以及安全/存储深化项 `OSREF-1` / `OSREF-3`。
- **明确不引入项**：不照搬 Linux 重型设备/控制面抽象（完整 `kobject/sysfs`、`cgroups`/`namespaces`、`io_uring`）、不盲目扩张完整 POSIX/glibc/Wayland 兼容层、不做将 `bcache`/`ext2`/TCP 全部拆至用户态的极端微内核重构。

---

## Parked（未闭环 follow-on，随时可拾起）

当前仍挂起项（均不阻塞主线）：

- **aarch64 RP1 MSI-X / 控制台 RX 中断评审 deferred minors（2026-11-28）**：
  - RPi5 实机 `rp1_irq_probe` A/B 诊断计数对比（可选）：标准镜像已完成 RPi5 实机冷启动 `PL011 console RX armed via RP1 source=25 intid=160` 与 `ash` 交互验证；如需留存 `irq` vs `poll` 字节计数对比，可再重编诊断镜像执行 `tools/tests/aarch64_rp1_irq_board.py`（详见 `testing/aarch64-rp1-irq.md`）。

- **测试配置 QEMU 中 ash 用户态 SIGSEGV（2026-10-24 偶发）**：
  - 验证 terminal ARM 时观察到一次，后续放慢命令发送后通过。尚未定位，详见 [terminal ARM 调查](debug/2026-10-24-fbtest-terminal-arm-validation.md)。

- **Craton 改名暂缓（2026-11-17 用户决定）**：
  - README + boot logo 已改（`13c379be`）并验收；**GitHub repo 名与其余 OS01 字符串（2026-11-17 实测 5159 处 / 926 文件：docs 317、kernel 207、hosttests 154、qemutests 99、user 42、libc 23）明确暂缓**，含 `OS01_*` 构建标识符族（`OS01_PROFILE_FILE` / `OS01_SYSTEST` / `OS01_SELFTEST` 等）、include 路径 `<os01/compiler_rt.h>`、LICENSE/README/AGENTS.md 标题行。机械但广面的替换，宜与 repo 重命名同批做。


## 近期闭环索引（2026-12-15 ~ 2026-12-19）

完整「做了什么 / 关键结论 / 验证」见 [`changelog.md`](changelog.md)；此处只列条目名。窗口外的更早条目同样可在 changelog 中查到。

| 闭环项 | 日期 | 详情 |
|--------|------|------|
| **主线 A `VER-5`：现代双架构实机 Bring-up 架构手册与驱动接入模板**（新增 [`driver/bringup-guide.md`](driver/bringup-guide.md)，沉淀 `x86_64` / RPi 5 / Dragon Q8B 三平台对照矩阵、`boot_context` v6 + 6 类 `boot_ext` TLV 契约、启动阶段与 `/dev` 延迟发布机制、基于 `VER-4` `serial_udm.c` 的极简 `platform_driver` 模板及标准驱动接入清单，并纳入 `docs/README.md` 索引） | 12-19 | [bringup-guide](driver/bringup-guide.md) |
| **主线 B `WB-4`：`libgui` 统一帧时序、显式引用计数 `surface`/`layer` 生命周期与静态归档成员审计收口**（新增纯 C11 零浮点 128 采样帧时序子系统 `gui_timing` 含 nearest-rank `p50`/`p95`/`p99`、分阶段计时、EAGAIN 剔除与分辨率切换重置；新增显式引用计数 `gui_surface_t`/`gui_layer_t`、`GUI_SURFACE_BUDGET_BYTES`（16 MiB）预算、≤64 KiB 池优先+mmap 回退及平台销毁零 UAF 匿名 `mmap` 迁移；新增 `test_gui_timing` 与 `test_gui_lifecycle` 纳入 `test-gui-host`；修复 `libk.a`/`libm.a`/`libgfx.a`/`libwm.a` 删源码陈旧成员残留，新增 `scripts/audit_archive_members.py` 与双架构离线 `test-archive-audit` 门禁及 `ArchiveMemberContractTests`） | 12-19 | [changelog](changelog.md#2026-12-19) |
| **主线 B `WB-2`：原生开发者工作台闭环（`terminal` + `dte` + `tcc` + `monitor` + 双架构 WM E2E）**（在 `wm_proto` v1 内以 `WM_CAP_CLIPBOARD` 扩展跨窗口 UTF-8 剪贴板 IPC 与断连持久化；`user/terminal` 落地 `Ctrl+Shift+C/V`、鼠标拖拽选区高亮与严格 RFC 4648 OSC 52；`user/monitor` 扩至 64 核 `/proc/stat` 并新增 `libgui` `--windowed` 窗口模式；补齐 `aarch64` `/dev/fb` `mmap` 与 `FBIOSET_MODE` 合成器 `EACCES` 旁路拦截修复；双架构 `wm` / `terminal-wm` / `aarch64-wm` / `aarch64-terminal-wm`（SMP=1 & SMP=2，含 Stage 7a/7b/7c）QEMU E2E 全绿） | 12-19 | [changelog](changelog.md#2026-12-19) |
| **主线 A `VER-4`：双架构串口控制器 UDM 接线与 `DEVICE_CLASS_TTY` 发布**（新增架构中立桥接 `kernel/driver/serial_udm.c` 与 3 个芯片 `platform_driver`：`uart-ns16550` / `uart-pl011` / `uart-geni`；x86_64 COM1 与 AArch64 PL011/GENI 经 `platform` 总线发布 `/dev/ttyS0` / `/dev/ttyAMA0` / `/dev/ttyMSM0` 并入 `/proc/devices` 与 PM 树，保持早期控制台与 `/dev/serial`/`/dev/tty`/`/dev/tty0` 零回归；扩展 `driver_model_boundary_audit.py` 并新增 `test_serial_udm` 宿主契约测试） | 12-19 | [changelog](changelog.md#2026-12-19) |
| **主线 A `VER-2`：`ext2` / `bcache` 掉电崩溃一致性测试框架与写序加固**（新增 `crash_disk` M1/M2/M3 断电模拟与 `-EIO` 注入、`ext2_fsck_checker` 两级结构校验与生产 VFS 重挂遍历；`kernel/fs/ext2.c` 落地 `ext2_write_barrier()`、延迟 `ext2_free_batch_t`、数据/间接表先于 inode 落盘、跨 512B 扇区 dirent 拆分与三步 `EXT2_FT_UNKNOWN` 原子 `rename`、精确 `bg_used_dirs_count` 记账；`test_ext2_crash_consistency` 12 组用例 / 4,081 断电切片 1.3s 全绿，纳入 `fs.ext2.crash_consistency`） | 12-18 | [changelog](changelog.md#2026-12-18) |
| **子系统与跨架构治理 DUP-21：`ospkg` 宿主工具与目标端共用压缩魔数与流式解压核心**（新增 `user/ospkg/ospkg_codec.{h,c}`，统一 zstd/lz4 魔数检测与流式解压状态机、尾随/截断/输出上限错误分类；同步修复 ext2 超级块尾部保留与删除 inode `dtime` 以通过 `ospkg-e2e` 离线 `e2fsck -fn`；双架构 `ospkg-e2e` 全绿） | 12-18 | [changelog](changelog.md#2026-12-18) |
| **测试框架 Schema v2 全量迁移与防漂移门禁收口（TEST-3，已闭环）**：完成 M1–M10 全量迁移：全量 QEMU runner 切至 `MachineSession` 与 `RunReport(schema_version=2)`（M1–M5）；`user/systest`（188 用例 `.systest_cases`）、`kernel/selftest`（`.ktest_cases`）与 `hosttests/cases/test_*.c`（222 文件 `HOST_CASE`）三层自注册收口（M6–M8）；`scan_tests.py` 场景反向派生与 670/670 目录条目全量绑定 581 条 schema-v2 场景（0 空 `scenarios`、0 缺失 `distinct_risk`，M9）；`assertion_policy_audit.py` 与 `scan_tests.py` 启用 fail-closed 防漂移门禁并退役旧注册路径（M10） | 12-25 | [testing-policy](testing/testing-policy.md#93-schema-v2-全量迁移与防漂移门禁test-3已闭环) |
| **测试框架 v2 可观测性与基础设施升级（TEST-1）**：落地双架构独立事件通道 `@OS01EV v=2`（`isa-debugcon` / `virtio-console` + `/dev/testchan` + CRC-16/CCITT-FALSE）、`pvpanic`（PCI MMIO + x86 ISA `0x505`）+ QMP `GUEST_PANICKED` + `forensics.json`、`KTEST_FAILPOINT()` + `fw_cfg` 单构建多故障注入、`user/testd`（`OS01_TESTD=1` 隔离）+ `disk_inspect`（`e2fsck -fn` / `debugfs`）、`MachineSession` 统一会话与 `no-freeform-console-scrape` 静态审计门禁 | 12-18 | [testing-policy](testing/testing-policy.md#9-测试框架-v2-可观测性与编写规范test-1) |
| **测试套件合并与去宏化（TEST-2，进行中）**：完成两阶段 `ktest_config_init_early()` + AArch64 `boot_ext` TLV、`.ktest_cases` 调度器、`OS01_USERSPACE_TEST=1`、`console-scrape-legacy` 豁免清零（0 条）；彻底迁移并删除 37 个编译期故障宏（`ARCH6_FSSTRESS_TEST` 并入 userspace-test 镜像、`TERM_PRESENT_TEST` 退役；`CAPACITY_TEST`/`FB_RESOLUTION_TEST` 为记录理由的显式例外，后者的 sysroot 缓存键耦合已解除）；删除 `config/test-bridge.json` 并迁移 226/226 legacy 条目；落地 `HOST_CASE` 聚合套件（306 宿主二进制）及 `audit-test-overlap`（515 场景 0 缺失 `distinct_risk`）；`TEST_MANIFEST` 47→25；宿主手写规则 `link:` 元数据化 167 条（`hosttests/mk` 10,763→9,719 行，新增 `framework: none` 字段）；尚余 Phase 3 runner `MachineSession` 批量核对与旧 harness 单测退役、Phase 4.5 二进制聚合（306→80–120）与 `.mk` `< 1,500` 行收口、终态全量回归 | 12-19 | [testing-policy](testing/testing-policy.md) |
| **主线 B `WB-1` + P5 事件队列：BSD `kqueue`/`kevent` 持久事件队列与事件驱动 `user/wm` 合成器**（新增 `SYS_kqueue=98` / `SYS_kevent=99`、`EVFILT_{READ,WRITE,SIGNAL,TIMER,USER}`、`FD_KQUEUE` 生命周期钩子与 `kq_sig_interest` 信号路由；`user/wm` 主循环由 20ms `poll()` 切换为 `kevent(..., NULL)` 零空闲唤醒并新增 `loop_wakes` E2E 门禁；配套 `test_kqueue` 宿主单测与 `systest` `kqueue` 用例） | 12-18 | [changelog](changelog.md#2026-12-18) |
| **主线 A `VER-1`：AArch64 跨核 IPI 远程 `mm` / TLB Quiesce**（实现 `aarch64_user_mm_quiesce()` 跨核 IPI 同步并解除 `PF_THREAD` 同核绑定限制） | 12-17 | [changelog](changelog.md#2026-12-18) |
| **`user/terminal` 终端仿真与登录环境升级（SGR 16/256/RGB 色彩、粗体与反显、多参数 CSI/SGR/OSC/UTF-8、alt-screen 光标隔离、`ash -l` + `/etc/profile`）**（`ea6f4c2` / `bb6073c` / `82c09ef` / `5925821`，直写与 WM 双渲染器同步支持，配套 `test_terminal_core` 新增用例） | 12-17 | [changelog](changelog.md#2026-12-17) |
| **`user/dte` 文本编辑器移植（`craigbarnes/dte` v1.11.1 双架构 static-PIE `/bin/dte`）与 `libc` 配套修复**（`cb1ed1b` / `0de84cf` / `0cd20de` / `d4aab97`：新增 `thirdpart/dte` 子模块、`config/dte/` 含内置 POSIX 正则引擎与最小补丁、`mk/components/dte.mk`；`libc/stdio/vsprintf.c` 补齐 C99 `%j`/`%t` 长度修饰符，`libc/include/signal.h` 修正 `sigaction.sa_mask` 类型） | 12-17 | [changelog](changelog.md#2026-12-17) |
| **AArch64 流式 ELF 加载与 `mm/cow` 精确末次释放修复**（`c9b37ba`：用按页流式读取与按段映射替代 `aarch64_exec_read_elf()` 整文件预读，消除 `AARCH64_SPAWN_ELF_MAX_BYTES` 上限；`3a9e24f`：`mm/cow` 精确上报 last-free 状态以消除 aarch64 `user-runtime` SMP TOCTOU） | 12-17 | [changelog](changelog.md#2026-12-17) |
| **子系统与跨架构治理 DUP-20：内核用户线程 prepare/discard 上提中立层 + x86 选核去重**（`d585965`：将双架构重复的参数校验与 `fpu_save`/`mm` 生命周期上提至 `kernel/sched/thread.c`，收敛 x86 选核辅助） | 12-17 | [changelog](changelog.md#2026-12-17) |
| **子系统与跨架构治理 ABS-D11 + DUP-19 + ABS-S17：`libc` 线程与并发层收敛（清退手写原子分派层、收口三处 futex 锁、抽离 `libc_arch/tls.h` 与独立线程入口汇编）**（`09e9891` / `9508c5d`） | 12-17 | [changelog](changelog.md#2026-12-17) |
| **底层稳定性与构建修复集**（`6ebbb25` x86_64 `head.S` 进入 C 前清零 `.bss`、`e78e88b` `kallsyms` 修复未初始化 `symbol_entry`、`35938a4` `tools/mkdisk` 调整 `debugfs -R` 选项顺序兼容非 glibc 宿主、`14327dd` `sqlite3` 按需拉取前置依赖、`eb9f223` `systest` 对齐 aarch64 栈 ASLR 槽粒度） | 12-17 | [changelog](changelog.md#2026-12-17) |
| **`ext2` / `bcache` / `libc` `FILE*` I/O 性能优化**（`4566503` / `0c523bb`：非标准 `FILE*` 惰性 4 KiB 写缓冲、`bcache` 扩容至 8 MiB / 16384 扇区 + 32 KiB 顺序预读 + `bcache_write_sectors()` 批量写、`ext2_free_batch_t` 批量释放块与整块对齐覆写跳过多余读） | 12-16 | [changelog](changelog.md#2026-12-16) |
| **子系统与跨架构治理 DUP-18：`user/wm` 复用 `libgui` 内嵌 16x24 光标资产与完整 ASCII 字形**（移除 `wm_render.c` 私有 `ascii_glyph_8x8()` 与硬编码 12x16 光标数组，从 `<gui/gui_resource.h>` 导出零控件依赖 `gui_cursor_icon_get()` / `gui_builtin_ascii_glyph()`；`test_wm_compositor` / `test_gui_input_lvgl` / `test_desktop_audit` / `test_cursor_icon.py` 与双架构 `make user` 全绿） | 12-15 | [changelog](changelog.md#2026-12-15) |
| **子系统与跨架构治理 DUP-17：`terminal_key.c` 复用 `<gui/gui_input_ps2.h>` 共享 PS/2 Set 1 键码转换与修饰键判定**（删除私有 `sc1_normal`/`sc1_shifted` 与 `is_pure_modifier_scancode()`，零 `libgui` 链接依赖；`test_gui_input_decode` / `test_terminal_wm` / `test_desktop_audit` 与双架构 `make user` 全绿） | 12-15 | [changelog](changelog.md#2026-12-15) |
| **子系统与跨架构治理 ABS-D10：`fb_copy_rgb32()` / `fb_zero_rgb32()` 上提为单一中立实现 `kernel/driver/fb_copy.c`**（撤销双架构 `fb_copy.c` 与 `kernel/include/arch/x86_64/fb_copy.h`；双架构 `validate-kernel` 与 `fb_copy` 宿主回归全绿） | 12-15 | [changelog](changelog.md#2026-12-15) |
| **子系统与跨架构治理 ABS-D9 + ABS-S15 + ABS-S16：内核显示后端解耦（`fb_state` 去 BGA 桥接、翻页入 `fb_backend_ops`、双架构 BGA 探测提交收敛）**（`fb_state.c` 零引用 `bga`，`gfx.c` 零引用 `bga`/`bochs_dispi`，`arch/x86_64/driver/bga.c` 移除非 x86 桩；双架构 `validate-kernel` 与全量 `test-host` 全绿） | 12-15 | [changelog](changelog.md#2026-12-15) |
| **子系统与跨架构治理 DUP-16：终端直写与 WM 渲染器共用 `terminal_damage` 损坏矩形与光标脏区模块**（抽离 `user/terminal/terminal_damage.{c,h}`，消除直写终端 `terminal_render.c` 桥接矩形合并死循环分叉；`test_terminal_render` / `test_terminal_wm` / `test_terminal_display` / `test_terminal_core` 全绿） | 12-15 | [changelog](changelog.md#2026-12-15) |
| **子系统与跨架构治理 DUP-13 + ABS-S11 收尾：aarch64 信号投递入口并入 `arch_do_signal_delivery()` 强契约**（删除 `arch/thread.h` 中 aarch64 内联空桩与 `aarch64_do_signal_delivery()` 专名，aarch64 `NULL`/非 `EL0t` 帧复用 `signal_clear_ignored()` 使 `tty.c` 双架构行为一致；双架构 ELF 强符号审计 + 生产 TU 宿主测试 `test_aarch64_signal_delivery` 全绿） | 12-15 | [changelog](changelog.md#2026-12-15) |

