# Orange Pi 6 Plus（CIX P1 CD8160）OPI6P-M4 真机验证清单

- **日期**：2026-12-31
- **适用里程碑**：`OPI6P-M4`（ACPI 温控、ACPI 风扇、GUI Workbench 与 5 阶段优雅关机回归）
- **硬件基线**：Orange Pi 6 Plus（CIX P1 CD8160 12C/12T，16 GB LPDDR5，EDK II UEFI `BiosV1.4-W20260130-97268c4c`，纯 ACPI `HW_REDUCED_ACPI=1`、无 DTB）
- **关联文档**：
  - 硬件信息基线：`docs/superpowers/reports/2026-12-29-orangepi6plus-uefi-hardware-info.md`
  - 设计规格：`docs/superpowers/specs/2026-12-31-opi6p-m4-thermal-fan-workbench-design.md`
  - 实施计划：`docs/superpowers/plans/2026-12-31-opi6p-m4-thermal-fan-workbench-plan.md`

---

## 0. 前置准备

1. 使用最新 `OPI6P-M4` 镜像烧录启动盘（TF 卡或 U 盘），确保构建参数为 `PROFILE=aarch64-clang AARCH64_PLATFORM=opi6plus`。
2. 连接 `0x040D0000` PL011 调试串口（115200 8N1），开启串口日志录制。
3. 连接 HDMI/DP 显示器（UEFI GOP `1920×1080`）、USB 键盘与 USB 鼠标。
4. 确认 BIOS/UEFI 设置中 ACPI 模式启用（默认纯 ACPI）。

---

## 1. uACPI 温控（`ThermalZone._TMP` → `/proc/thermal` → `/bin/monitor`）

### 1.1 启动日志检查

在串口日志中确认 uACPI 初始化完成并触发 `arch_thermal_on_acpi_ready()` 延迟绑定：

- [ ] 出现 uACPI 命名空间初始化成功日志（无同步异常、无 lockdep 告警、无 panic）。
- [ ] 出现 `[acpi-thermal]` 扫描日志，枚举出 DSDT 中的 `ThermalZone`（基线共 13 个：`TZVU`, `TZGB`, `TZBR`, `TZDB`, `TZDT`, `TZCT`, `TZNU`, `TZB0`, `TZB1`, `TZM0`, `TZM1`, `TZTR`, `TZGT`）。
- [ ] 出现 `[thermal] acpi-tz armed (<N> ThermalZone(s))` 日志。

### 1.2 用户态接口与温度读数验证

在串口 Shell 或 `terminal` 中执行：

```sh
cat /proc/thermal
```

检查项：
- [ ] 输出有效温度值（单位 °C / m°C，合理室温/待机范围约 `25°C – 65°C`，非 `0°C`、非 `-273°C`、非 `ENODEV`）。
- [ ] 连续读取 3 次（间隔 2 秒）无崩溃、无卡死，读数稳定或随负载小幅波动。
- [ ] 施加短时 CPU 负载（例如循环计算 10 秒）后再次读取 `/proc/thermal`，温度出现合理上升并在静置后回落。
- [ ] 运行 `/bin/monitor`（TUI 模式）能正常显示 SoC 温度栏且无乱码或退出异常。

---

## 2. ACPI 风扇（`PNP0C0B` / `INTC1044` / `INT3404` → `/dev/fan0` → `user/fand`）

> 说明：若 `BiosV1.4` DSDT 暴露了标准 ACPI Fan 设备，驱动将自动探测并注册 `/dev/fan0`；若当前固件仅由板载 EC 自主温控而未在 DSDT 暴露 ACPI Fan 节点，则 `acpi_fan_probe()` 应安静降级且 `fand --wait-sec 5` 超时后干净退出（不得阻塞启动或刷屏报错）。

### 2.1 探测日志检查

- [ ] 串口日志记录 `acpi_fan_probe()` 结果：
  - **路径 A（DSDT 存在 ACPI Fan）**：日志打印匹配到的 `_HID`（`PNP0C0B` / `INTC1044` / `INT3404`）、模式（ACPI v4 `_FIF`/`_FPS`/`_FSL`/`_FST` 或 v1 `_ON`/`_OFF`）及 `/dev/fan0` 注册成功。
  - **路径 B（DSDT 未暴露 ACPI Fan）**：日志打印未发现 ACPI Fan 设备并安静降级，无 panic / 异常。

### 2.2 `fand --wait-sec 5` 与 `/dev/fan0` 验证

- [ ] 检查 `/etc/inittab` 包含 `fand:once:/bin/fand --wait-sec 5`。
- [ ] **路径 A**：
  - [ ] `ls -l /dev/fan0` 存在字符设备节点。
  - [ ] `ps` 可见 `fand` 正常运行，未因早期设备未就绪而提前退出。
  - [ ] 通过 `fand` / `/dev/fan0` 调整目标转速或施加温升负载时，风扇转速按预期变化，且 AML 评估全程通过 `ACPI_WQ_NOTIFY` 工作队列执行（无中断上下文阻塞或死锁）。
- [ ] **路径 B**：
  - [ ] `fand --wait-sec 5` 在 5 秒后干净退出，串口/控制台无无限重试刷屏，启动流程不受阻塞。

---

## 3. GUI Workbench 真机回归（UEFI GOP + USB HID）

在 UEFI GOP（`0x84800000`, `1920×1080`）帧缓冲上启动完整图形工作台：

- [ ] `wm` 合成器启动成功，桌面背景与鼠标指针正常渲染，无花屏或色彩通道错位。
- [ ] `wm_shell` 任务栏/顶栏与启动器正常显示，点击交互响应流畅。
- [ ] USB 键盘与鼠标（经 `sky1_xhci` + `usb-hid`）输入正常：光标移动、左/右键点击、键盘打字均无丢事件或卡死。
- [ ] 启动 `terminal` 窗口：可执行 Shell 命令（`uname -a`、`cat /proc/thermal`、`ls /dev`），窗口拖动/缩放/焦点切换正常。
- [ ] 启动 GUI `monitor` 窗口：CPU 12 核负载、内存占用与 **ACPI 实时温度**（以及路径 A 下的风扇状态）正常刷新，连续运行 5 分钟无内存泄漏或卡顿。

---

## 4. 5 阶段优雅关机与 PSCI SMC 电源控制回归

分别测试 `poweroff` 与 `reboot`，核对串口日志中的 5 阶段优雅关机序列：

### 4.1 `poweroff` 验证

在终端或串口执行 `poweroff`：
- [ ] **阶段 1–2**：向用户态进程发送 `SIGTERM` 并等待收敛，超时进程以 `SIGKILL` 清理（`wm`、`wm_shell`、`terminal`、`monitor`、`fand` 均干净退出）。
- [ ] **阶段 3（UDM `platform_driver.shutdown`）**：若路径 A 命中，日志确认 `acpi_fan_shutdown()` 执行并将风扇切至 failsafe 满速（100% duty），且 AML 写操作安全完成无死锁。
- [ ] **阶段 4**：文件系统 `sync` 与根分区卸载完成，无脏页丢失告警。
- [ ] **阶段 5**：通过 PSCI SMC `SYSTEM_OFF` 断电，主板干净关机，无卡死或看门狗重启。

### 4.2 `reboot` 验证

重新上电进入系统后执行 `reboot`：
- [ ] 完整走完上述 5 阶段优雅关机序列（含 UDM shutdown 钩子与文件系统同步）。
- [ ] 通过 PSCI SMC `SYSTEM_RESET` 复位，主板成功重新进入 UEFI 并再次引导 OS01（无 `SOC Watchdog` 异常复位或冷启失败）。

---

## 5. 真机取证记录表（实测后填写）

| 检查项 | 结果（PASS / FAIL / N/A） | 实测日志摘录 / 备注 |
|--------|---------------------------|---------------------|
| uACPI 初始化 & `acpi-tz armed` | **PASS** | uACPI 7.0.0 加载 3 个 AML blob（12730 ops / 68 ms，265 devices，13 thermal zones）；`acpi-tz armed (13 ThermalZone(s))` |
| `/proc/thermal` 待机/负载温度 | **PASS** | `State: ok`、`Source: soc_sensor`、`TempMilliC: 34000`、`SampleNs` 持续递增（`738925726630 → 741205806810`） |
| ACPI Fan 探测（`CIXHA015` `EC0_`） | **PASS** | `acpi: fan EC0_ bound /dev/fan0 (mode=cix-ec, init=50)`；`SFMT`/`SFPF`/`SFAT`/`SFMT` 全部返回 `status=no error (0)` 且物理风扇转速明显变化 |
| `fand --wait-sec 5` 与 `/dev/fan0` | **PASS** | `/dev/fan0` 上线并由 `fand` 自动接管（待机 `25%`/`SFMT` 静音停转）；停 `fand` 30s 后触发 `WatchdogTripped: 1` → `100%`/`SFPF`，重启 `fand` 后恢复 `WatchdogTripped: 0` → `25%`/`SFMT` |
| GUI Workbench（`wm`/`wm_shell`/`terminal`/`monitor`） | **PASS** | `1920×1080` UEFI GOP，`wm`/`wm_shell`/`terminal`/`files`/`settings`/`monitor` 正常渲染与 HID 交互；`monitor` 正常显示 12 核 CPU 负载、内存与 ACPI 实时温度（附注：`200%` 缩放下 `Terminal` 标题栏/字号未跟随缩放，`settings`/`files` 偏大且明暗主题未同步） |
| 5 阶段优雅 `poweroff`（PSCI `SYSTEM_OFF`） | **PASS** | 真断电持久性验证前执行 `poweroff` 正常关机 |
| 5 阶段优雅 `reboot`（PSCI `SYSTEM_RESET`） | **PASS** | `SIGTERM` 全部进程 → `syncing filesystems and block devices` → `draining network stack` → `shutting down devices` → `PSCI SYSTEM_RESET` 重引进入 shell |
