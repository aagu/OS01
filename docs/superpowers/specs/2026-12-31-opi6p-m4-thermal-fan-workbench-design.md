# OPI6P-M4: Orange Pi 6 Plus ACPI 温控、ACPI 风扇与 RPi5 齐平验收设计规格

> 日期：2026-12-31  
> 分支：`feat/opi6p-m4-thermal-fan`  
> 关联路线图：`docs/roadmap.md` → `OPI6P-M4`  
> 硬件基线：`docs/superpowers/reports/2026-12-29-orangepi6plus-uefi-hardware-info.md`（CIX P1 CD8160 / Sky1, `BiosV1.4-W20260130-97268c4c`, 纯 ACPI + uACPI 7.0.0 `UACPI_REDUCED_HARDWARE`）

---

## 1. 目标与边界

`OPI6P-M4` 是 Orange Pi 6 Plus（CIX P1 CD8160）四阶段垂直切片的最后一个里程碑，目标是在不破坏 `x86_64` 与其他 AArch64 平台（`qemu-virt`、`rpi5`、`dragon-q8b`）以及 `OS01_HAS_AML=0` / `UACPI_BAREBONES_MODE` 构建配置的前提下，将温控、风扇控制与 Workbench / 关机验收推进至与 Raspberry Pi 5 同等的适配度：

1. **ACPI `ThermalZone._TMP` 温控后端**：
   - 基于已集成的 uACPI 7.0.0 全模式解释器（`kernel/acpi/`），新增 `kernel/acpi/acpi_thermal.c` + `kernel/include/acpi/acpi_thermal.h`，枚举 DSDT/SSDT 中的 `ThermalZone` 节点（Orange Pi 6 Plus DSDT 含 13 个 `ThermalZone`：`TZVU`、`TZGB`、`TZBR`、`TZDB`、`TZDT`、`TZCT`、`TZNU`、`TZB0`、`TZB1`、`TZM0`、`TZM1`、`TZTR`、`TZGT`）。
   - 通过 `arch_thermal_on_acpi_ready()` 晚绑定接入 `kernel/arch/aarch64/cpu/thermal.c`，复用既有的 `/proc/thermal` 快照契约（`THERMAL_SOURCE_SOC_SENSOR`）与 `/bin/monitor`（TUI + GUI）。
   - 明确**不**在 M4 引入额外 SCMI Mailbox 协议栈：DSDT 已原生提供 13 个标准 `ThermalZone._TMP`，优先 uACPI `ThermalZone._TMP` 路径，避免引入重复传输层；单区故障隔离机制可抵御 `BiosV1.4` 固件个别热区异常。
2. **ACPI Fan（`PNP0C0B` / `INTC1044` / `INT3404`）风扇驱动**：
   - 新增 `kernel/acpi/acpi_fan.c` + `kernel/include/acpi/acpi_fan.h`，在 `acpi_aml_init_full()` 后自动探测标准 ACPI 风扇设备（支持 ACPI v4 `_FIF`/`_FPS`/`_FSL`/`_FST` 精细或分档控制，以及 ACPI v1 `_ON`/`_OFF` 二态降级）。
   - 接入通用 `kernel/driver/fan.c`（`/dev/fan0`），采用 **无锁合并 + `ACPI_WQ_NOTIFY` 延迟执行** 桥接，严格满足 `fan_ops::set_raw()` 在持 `dev->lock` + 关中断 / 定时器软中断上下文中绝不睡眠、不直接调用 uACPI AML 的并发契约。
   - 探测成功后注册轻量 UDM `platform_driver` / `platform_device`（`"acpi-fan"` / `"acpi-fan-0"`，`.shutdown = acpi_fan_platform_shutdown`），使 5 阶段优雅关机（`kernel_reboot_or_poweroff()` → `device_shutdown_all()`）自动调用 `acpi_fan_shutdown()`，在断电前恢复故障安全满转并同步等待 `acpi_wq_wait_for_completion()` 排空。
   - 若固件未暴露任何 ACPI Fan（如 `qemu-virt` / `rpi5`）或平台已有专用风扇驱动（如 `dragon-q8b` 的 `q8b-lpg3` 返回 `-EEXIST`），静默跳过且零副作用。
3. **`user/fand` 异步设备就绪容错**：
   - 因为 `acpi_aml_start_async()` 在后台内核线程异步完成命名空间初始化，`/dev/fan0` 的发布可能略晚于 `/sbin/init` 启动 `/bin/fand`。
   - 为 `user/fand/main.c` 新增 `--wait-sec N` 选项并在 `config/inittab.aarch64` 中配置 `fand:once:/bin/fand --wait-sec 5`：在无风扇平台上最多等待 5 秒后静默以退出码 `0` 退出（`once` 非阻塞，不影响启动），在 ACPI 风扇晚发布时可靠接管 `/dev/fan0`；手工运行 `fand` 不带参数时保持原有 `ENOENT` 立即退出的向后兼容行为。
4. **GUI Workbench 与 5 阶段优雅关机真机回归清单**：
   - 交付面向 Orange Pi 6 Plus 实机的 `OPI6P-M4` 真机验收清单（`docs/superpowers/reports/2026-12-31-opi6p-m4-hw-validation-checklist.md`），覆盖 `/proc/thermal`、`/bin/monitor`（TUI + GUI）、`/dev/fan0` + `fand`、Workbench（`wm` + `wm_shell` + `terminal` + `monitor`）与 5 阶段优雅关机 + PSCI SMC 关机重启。

**明确不在 M4 范围内**：SCMI Mailbox 协议栈、平台私有 EC I2C/SPI 逆向协议（无 DSDT `_HID` 支撑时不做猜测性 MMIO 写入）、M.2 NVMe / Wi-Fi / GPU 3D / NPU。

---

## 2. 架构与接口设计

### 2.1 uACPI `ThermalZone._TMP` 后端（`kernel/acpi/acpi_thermal.{h,c}`）

#### 数据结构与常量

```c
#define ACPI_THERMAL_MAX_ZONES        16U
#define ACPI_THERMAL_MIN_DK           2232ULL  /* -50.0 C */
#define ACPI_THERMAL_MAX_DK           4232ULL  /* +150.0 C */
#define ACPI_THERMAL_MAX_ZONE_ERRORS  5U
```

- **构建宏守卫（`OS01_HAS_AML=0` 与 `UACPI_BAREBONES_MODE`）**：
  - `kernel/Makefile` 将 `acpi/acpi_thermal.c` 放入 `ifneq ($(OS01_HAS_AML),0)` 块内（与 `acpi_core.c` / `acpi_crs.c` 一致）。
  - `kernel/include/acpi/acpi_thermal.h` 使用 `#if defined(OS01_HAS_AML) && (OS01_HAS_AML != 0)` 声明外部函数，并在 `#else` 分支提供 `static inline` 空桩（`acpi_thermal_probe()` 返回 `0`，`acpi_thermal_available()` 返回 `false`，`acpi_thermal_zone_count()` 返回 `0`，`acpi_thermal_read_max_mc()` 返回 `-ENODEV`），保证 `OS01_HAS_AML=0` 构建链接无未定义符号。
  - `kernel/acpi/acpi_thermal.c` 使用 `#ifndef UACPI_BAREBONES_MODE` 守卫全部 uACPI 调用并在 `#else` 提供空桩，确保 `OS01_UACPI_BAREBONES=1` 可编译链接。

- **温度单位换算**（纯函数，宿主可测）：
  ```c
  int acpi_thermal_dk_to_mc(uint64_t raw_dk, int32_t *out_temp_mc);
  ```
  - 校验 `out_temp_mc != NULL`（否则 `-EINVAL`）。
  - 校验 `raw_dk >= ACPI_THERMAL_MIN_DK && raw_dk <= ACPI_THERMAL_MAX_DK`（否则 `-ERANGE`，过滤 `0`、`0xFFFFFFFF` 等固件无效读数）。
  - 换算：`*out_temp_mc = (int32_t)(((int64_t)raw_dk - 2732LL) * 100LL)`（与 Linux `DECI_KELVIN_TO_MILLICELSIUS` 一致：`2732 dK = 0 mC`，`3202 dK = 47000 mC = 47.0 °C`）。

- **多热区聚合与故障隔离**（纯逻辑与 uACPI 评估解耦）：
  - `acpi_thermal_probe()` 在 `acpi_aml_init_full()` 尾部调用（线程上下文）：
    1. 使用 `uacpi_namespace_for_each_child(uacpi_namespace_root(), ..., UACPI_OBJECT_THERMAL_ZONE_BIT, UACPI_MAX_DEPTH_ANY, ...)` 收集最多 `ACPI_THERMAL_MAX_ZONES` 个拥有 `_TMP` 子节点的 `ThermalZone`。
    2. 对每个候选热区执行一次 `_TMP` 探测（`uacpi_eval_simple_integer(node, "_TMP", &dk)`）：
       - 即使某区首次读数异常，也先保留（记 `consec_errors = 1`），仅在连续失败达到 `ACPI_THERMAL_MAX_ZONE_ERRORS`（5 次）后将该区标记为 `disabled = true` 并打印一次 `log_warn`，避免单个异常热区刷屏或拖垮整机温控。
    3. 若找到至少 1 个具备 `_TMP` 的热区，将模块标记为 `available = true`，记录日志（热区总数与探测有效数），并调用 `arch_thermal_on_acpi_ready()`。
  - `acpi_thermal_read_max_mc(int32_t *out_temp_mc)`（仅供内核线程上下文调用）：
    - 遍历全部未 `disabled` 热区，调用 `_TMP` 并经 `acpi_thermal_dk_to_mc()` 解码；
    - 成功热区清零 `consec_errors`，取全部有效热区的 **最大值** 写入 `*out_temp_mc`；
    - 若本次至少 1 个热区成功返回 `0`；
    - 若所有热区均已 `disabled` 返回 `-EIO`；
    - 若仍有未 `disabled` 热区但本轮全部失败返回 `-EAGAIN`。

#### 与 `kernel/arch/aarch64/cpu/thermal.c` 的晚绑定集成

1. 在 `enum aarch64_thermal_backend` 中新增 `AARCH64_THERMAL_BACKEND_ACPI_TZ`。
2. `arch_thermal_on_acpi_ready()`：
   - 在 `kernel/driver/thermal.c` 提供弱默认实现（空操作，x86_64 保持原生 Core DTS 不受影响）。
   - 在 `kernel/arch/aarch64/cpu/thermal.c` 提供强实现：
     - 若 `s_backend_armed` 已为 `true`（例如 RPi5 `BCM2712` 或 Q8B `QCOM_TSENS_V2` 已在早期完成初始化），直接返回 `0`（绝不覆盖已有 MMIO 后端）。
     - 若 `!acpi_thermal_available()`，直接返回 `0`。
     - 否则以 `__ATOMIC_RELEASE` 发布 `s_backend = AARCH64_THERMAL_BACKEND_ACPI_TZ`、`s_backend_armed = true`，立即调用 `thermal_publish(0)` 发布首帧样本，再调用 `arch_thermal_start_worker()` 启动 1 Hz BSP 采样线程。
3. 修复 `arch_thermal_read()` 的空指针保护：
   - 将原 `if (!s_backend_armed || !s_mmio_va)` 拆分为：顶层仅检查 `if (!s_backend_armed)`，各 MMIO 后端分支（`BCM2712` / `QCOM_TSENS_V2`）各自检查 `s_mmio_va != NULL`，而 `AARCH64_THERMAL_BACKEND_ACPI_TZ` 调用 `acpi_thermal_read_max_mc()` 并映射到 `THERMAL_OK` / `THERMAL_INVALID (NOT_READY)` / `THERMAL_READ_ERROR (READING)`，`source = THERMAL_SOURCE_SOC_SENSOR`。
4. 并发与上下文安全：
   - `thermal_read()`（由 `/proc/thermal` 与 `/bin/monitor` 调用）仅在自旋锁下拷贝缓存的 `struct thermal_sample`，绝不触发 AML 执行。
   - 仅 `acpi_init` 线程（首帧）与 BSP `aarch64_thermal_worker_fn` 线程（1 Hz）调用 `arch_thermal_read()`，均处于可睡眠线程上下文且无自旋锁持有。
   - `s_backend` 与 `s_backend_armed` 采用 `__atomic_store_n(..., __ATOMIC_RELEASE)` / `__atomic_load_n(..., __ATOMIC_ACQUIRE)` 发布，避免跨核可见性竞态。

---

### 2.2 ACPI Fan 后端（`kernel/acpi/acpi_fan.{h,c}`）

#### 构建宏守卫

- `kernel/Makefile` 将 `acpi/acpi_fan.c` 放入 `ifneq ($(OS01_HAS_AML),0)` 块内。
- `kernel/include/acpi/acpi_fan.h` 使用 `#if defined(OS01_HAS_AML) && (OS01_HAS_AML != 0)` 声明接口并在 `#else` 提供 `static inline` 空桩。
- `kernel/acpi/acpi_fan.c` 使用 `#ifndef UACPI_BAREBONES_MODE` 守卫并在 `#else` 提供空桩。

#### 探测、初始化与模式选择

- `acpi_fan_probe()` 在 `acpi_aml_init_full()` 尾部调用（线程上下文）：
  1. 按标准 ACPI Fan HID/CID 列表 `{"PNP0C0B", "INTC1044", "INT3404", NULL}` 调用 `uacpi_find_devices_at(uacpi_namespace_root(), ...)`。按 uACPI 契约，`uacpi_find_devices_at()` 已自动按 `_STA` 过滤未就绪设备，回调中只需验证控制方法即可。
  2. 检测控制能力：
     - 若存在 `_FSL`：进入 `ACPI_FAN_MODE_FSL`（ACPI v4）：
       - 可选解析 `_FIF`（Package 严格分界校验：`count >= 2` 时读取 `[1]` 为 `fine_grain_control`；`count >= 3` 时读取 `[2]` 为 `step_size`）；
       - 可选解析 `_FPS`（Package 首元素为修订号，后续每个子 Package 含 ≥ 5 整数，取 `[0]` 作为 `control` 档位 `0..100`，升序去重最多保存 `ACPI_FAN_MAX_FPS_LEVELS = 16` 档）；
       - 可选探测 `_FST`（Package `count >= 2` 整数，取 `[1]` 为当前 `control` 值）用于接管时读取固件初始转速，避免启动瞬间风扇突变。
     - 否则若同时存在 `_ON` 与 `_OFF`：进入 `ACPI_FAN_MODE_ONOFF`（ACPI v1 二态控制，`duty == 0` 调 `_OFF`，`duty > 0` 调 `_ON`）。
     - 否则跳过该设备继续搜索。
  3. 静态 `acpi_work_item_t` 初始化：在调用 `fan_register()` **之前**，必须显式调用 `list_init(&st->work_item.node)` 并清零 `st->work_item.queued = false`，确保链表节点处于合法自环状态。
  4. 调用 `fan_register(&cfg, &s_acpi_fan_dev)`：
     - `driver_name = "acpi-fan"`
     - `pwm_max = 100U`
     - `freq_hz = 0U`
     - `default_inverted = false`
     - `default_watchdog_s = 30U`
     - `failsafe_duty_pct = 100U`
     - 若返回 `-EEXIST`（如 Dragon Q8B 已注册 `q8b-lpg3`），记一条 `log_info` 并清理退出，不报错。
  5. UDM 关机钩子注册（`#ifndef OS01_HOST_TEST`）：
     - `fan_register()` 成功后，注册静态 `platform_driver`（`.driver.name = "acpi-fan"`, `.compat_table = {"os01,acpi-fan", NULL}`, `.probe = acpi_fan_platform_probe`, `.shutdown = acpi_fan_platform_shutdown`）与 `platform_device`（`"acpi-fan-0"`, `compatible = "os01,acpi-fan"`），调用 `platform_device_register()` + `bus_bind_device()`，纳入 `device_shutdown_all()` 托管。

#### 5 阶段优雅关机同步排空（`acpi_fan_shutdown()`）

- `kernel_reboot_or_poweroff()`（`kernel/syscall/sys_misc.c:36-51`）在关中断与 `arch_syscall_reboot()` 之前调用 `device_shutdown_all()`，触发 `acpi_fan_platform_shutdown()` → `acpi_fan_shutdown()`。
- `acpi_fan_shutdown()` 执行两步：
  1. 调用 `fan_shutdown(s_acpi_fan_dev)`：停止 watchdog 定时器并在 `dev->lock` 下写入故障安全满转 `raw = 100`，触发 `acpi_fan_op_set_raw()` 将 `acpi_fan_apply_work` 入队 `ACPI_WQ_NOTIFY`。
  2. 调用 `acpi_wq_wait_for_completion()`：同步等待 `acpi_notify` 工作线程执行完毕 `_FSL(100)` / `_ON` 硬件写入，保证在 `arch_local_irq_disable()` + PSCI SMC 断电/重启前故障安全转速已真正落盘硬件。

#### 纯函数档位映射（宿主可测）

```c
uint32_t acpi_fan_map_duty_to_control(uint32_t duty_pct,
                                      bool fine_grain,
                                      uint32_t step_size,
                                      const uint32_t *fps_controls,
                                      size_t fps_count);
```

- 将 `duty_pct` 裁剪到 `[0, 100]`。
- 若 `fine_grain == true`：
  - `step_size == 0 || step_size == 1` → 直接返回 `duty_pct`；
  - 否则向上对齐至 `step_size` 的整数倍（偏安全散热），上限 `100`。
- 若 `fps_count > 0`（已升序排序）：
  - 若 `duty_pct == 0` 且 `fps_controls[0] == 0`，返回 `0`；
  - 否则返回首个满足 `fps_controls[i] >= duty_pct` 的档位；若无则返回 `fps_controls[fps_count - 1]`。
- 若既非 `fine_grain` 又无 `_FPS`：直接返回 `duty_pct`。

#### IRQ-Safe 延迟执行桥接（核心并发安全点）

`kernel/driver/fan.c` 的 `fan_write_impl()` 与 `fan_watchdog_cb()`（定时器软中断）均在持有 `spin_lock_irqsave(&dev->lock)` 下调用 `dev->ops->set_raw()`。因此：

- `acpi_fan_op_set_raw(dev, raw)` **绝不直接调用 uACPI**：
  ```c
  __atomic_store_n(&st->target_raw, raw, __ATOMIC_RELEASE);
  __atomic_fetch_add(&st->target_seq, 1U, __ATOMIC_ACQ_REL);
  if (!__atomic_exchange_n(&st->work_scheduled, true, __ATOMIC_ACQ_REL)) {
      acpi_wq_schedule(ACPI_WQ_NOTIFY, &st->work_item, acpi_fan_apply_work, st);
  }
  return 0;
  ```
- `acpi_fan_apply_work(void *ctx)` 在 `acpi_notify` 内核线程执行：
  ```c
  for (;;) {
      uint32_t seq = __atomic_load_n(&st->target_seq, __ATOMIC_ACQUIRE);
      uint32_t raw = __atomic_load_n(&st->target_raw, __ATOMIC_ACQUIRE);
      (void)acpi_fan_apply_hw(st, raw);
      __atomic_store_n(&st->work_scheduled, false, __ATOMIC_RELEASE);
      if (__atomic_load_n(&st->target_seq, __ATOMIC_ACQUIRE) == seq)
          break;
      if (__atomic_exchange_n(&st->work_scheduled, true, __ATOMIC_ACQ_REL))
          break;
  }
  ```
- 特性：
  - 多次快速写入自动合并，最终状态严格收敛到最后一次 `target_raw`；
  - `work_item` 永不重复入队（`acpi_wq_pop_and_run` 在调用回调前已完成 `list_del_init`）；
  - 关中断上下文（包括 watchdog 超时拉满 100%）零睡眠、零死锁、零动态分配。

---

### 2.3 `user/fand` 晚就绪等待与 `config/inittab.aarch64`

- `user/fand/main.c` 新增 `--wait-sec N`（范围 `0..60`，默认 `0`）：
  - **信号处理器注册顺序**：必须将 `sigaction(SIGTERM, ...)` 与 `sigaction(SIGINT, ...)` 的安装移动到 `open(fan_dev_path, O_RDWR)` 与 `--wait-sec` 等待循环**之前**，确保在等待 `/dev/fan0` 期间收到 `SIGTERM`/`SIGINT` 时能正确置位 `g_stop = 1` 并干净退出（退出码 `0`），而不被默认信号动作直接杀死。
  - 当 `open(fan_dev_path, O_RDWR)` 返回 `ENOENT` 且 `wait_sec > 0` 且 `!oneshot` 且 `!g_stop` 时，每 `250ms` 重试一次直到超过 `wait_sec` 秒或收到停止信号；
  - 超时后仍为 `ENOENT` 则静默返回 `0`（与现有行为一致）。
- `config/inittab.aarch64` 更新为：
  ```text
  fand:once:/bin/fand --wait-sec 5
  ```
- `user/fand` 保持不主动覆盖 `invert`（除非 `/etc/fand.conf` 显式配置），因此 `q8b-lpg3`（`inv=1`）与 `acpi-fan`（`inv=0`）均自动继承各自驱动默认值。

---

## 3. 文件变更清单

| 文件 | 变更类型 | 说明 |
| --- | --- | --- |
| `kernel/include/acpi/acpi_thermal.h` | 新增 | ACPI ThermalZone 探测/读取/换算接口（含 `OS01_HAS_AML=0` 静态内联空桩） |
| `kernel/acpi/acpi_thermal.c` | 新增 | uACPI `ThermalZone._TMP` 枚举、多区最大值聚合与故障隔离（含 `UACPI_BAREBONES_MODE` 守卫） |
| `kernel/include/acpi/acpi_fan.h` | 新增 | ACPI Fan 探测/档位映射/关机接口（含 `OS01_HAS_AML=0` 静态内联空桩） |
| `kernel/acpi/acpi_fan.c` | 新增 | uACPI `PNP0C0B`/`INTC1044`/`INT3404` 驱动 + `acpi_wq` 合并桥接 + `fan_register` + UDM `platform_driver` 关机同步排空（含 `UACPI_BAREBONES_MODE` 守卫） |
| `kernel/acpi/acpi_core.c` | 修改 | `acpi_aml_init_full()` 尾部挂载 `acpi_thermal_probe()` 与 `acpi_fan_probe()` |
| `kernel/include/arch/thermal.h` | 修改 | 声明弱钩子 `int arch_thermal_on_acpi_ready(void)` |
| `kernel/driver/thermal.c` | 修改 | 提供 `arch_thermal_on_acpi_ready()` 弱默认实现 |
| `kernel/arch/aarch64/cpu/thermal.c` | 修改 | 新增 `AARCH64_THERMAL_BACKEND_ACPI_TZ` 与晚绑定启动 1 Hz BSP 采样线程 |
| `kernel/Makefile` | 修改 | 在 `ifneq ($(OS01_HAS_AML),0)` 块内加入 `acpi/acpi_thermal.c`、`acpi/acpi_fan.c` |
| `user/fand/main.c` | 修改 | 将 `SIGTERM`/`SIGINT` 信号注册提前至设备打开前，新增 `--wait-sec N` 等待异步 `/dev/fan0` 发布 |
| `config/inittab.aarch64` | 修改 | `fand:once:/bin/fand --wait-sec 5` |
| `hosttests/cases/test_acpi_thermal_fan.c` | 新增 | 完整 uACPI 合成 DSDT AML 宿主单测（多 ThermalZone、故障隔离、ACPI v4 `_FIF`/`_FPS`/`_FSL`/`_FST`、v1 `_ON`/`_OFF`、无锁合并调度与关机排空） |
| `hosttests/mk/drivers.mk` + `config/test-catalog.json` + `config/test-scenarios.json` | 修改 | 注册 `test_acpi_thermal_fan` 与测试场景 |
| `docs/superpowers/reports/2026-12-31-opi6p-m4-hw-validation-checklist.md` | 新增 | Orange Pi 6 Plus M4 真机验收清单（温控/风扇/Workbench/5 阶段关机） |
| `docs/roadmap.md` | 修改 | 更新 `OPI6P-M4` 状态为代码与宿主机/QEMU 门禁闭环（待真机验收） |

---

## 4. 验收门禁

1. `python3 scripts/audit_libc_api.py --audit` → `[audit] OK`
2. `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog` → 通过（0 漂移）
3. 宿主机单元测试：`test_acpi_thermal_fan` + `test_aarch64_thermal_suite` + `test_fan_suite` + `test_thermal_suite` + `test_uacpi_aml_eval` → 全部 PASS
4. `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang kernel.bin` → 编译链接通过
5. `aarch64-clang` 全 4 平台（`qemu-virt` / `rpi5` / `dragon-q8b` / `opi6plus`）`aarch64-uefi-kernel` + `BOOTAA64.EFI` → 全部通过
6. 无头 QEMU `aarch64` UEFI+ACPI 启动冒烟（`-M virt,gic-version=3,acpi=on`）→ 零回归
7. `user/fand` 双架构编译通过且 PIE 审计通过
