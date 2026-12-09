# Raspberry Pi 5 CPU 温度采集与 `monitor` 显示设计方案

**状态**：已批准（v2.0；第 2 轮评审 `APPROVE`）
**日期**：2026-12-09
**适用架构与目标仓库**：AArch64（`AARCH64_PLATFORM=rpi5`，OS01 内核与用户态 `user/monitor`）；温度外观、`/proc/thermal` 协议与 `monitor` 保持双架构兼容，x86_64 承担回归与宿主测试
**关联文档**：[monitor 系统设计方案](2026-10-09-monitor-design.md) · [monitor thermal 实施计划](../plans/2026-10-11-monitor-thermal.md) · [RPi5 RP1 网卡设计方案](2026-12-09-rpi5-rp1-macb-nic-design.md) · [subsys 注册规范](../../subsys/subsys.md) · [测试规范](../../testing/testing-policy.md)

## 1. 目标、非目标与设计原则

### 1.1 目标

1. **在 Raspberry Pi 5（BCM2712）物理硬件上采集真实 CPU/SoC 温度并在 `monitor` 中显示**：通过 DTB 发现 BCM2712 AVS Monitor 温度传感器（`brcm,bcm2711-avs-monitor` / `brcm,bcm2711-thermal`）及其热区换算系数（`thermal-zones/*/coefficients`），经早期 `Device-nGnRnE` MMIO 映射与 1 Hz BSP 内核采集线程定期刷新缓存，由 `/proc/thermal` 输出并由 `user/monitor` 渲染为 `Temp: SoC XX.X'C`。
2. **完整复用既有架构中立链路，保持协议向后兼容**：沿用 `kernel/include/arch/thermal.h` → `kernel/arch/thermal.c` → `kernel/fs/procfs_snap.c` / `procfs_fmt.c` → `user/monitor/{collect,model,render}` 架构，保持 `/proc/thermal` `Version: 1` 协议向后兼容；扩展 `enum thermal_source` 新增 `THERMAL_SOURCE_SOC_SENSOR`（线上值 `soc_sensor`），使 `monitor` 准确区分 SoC 级传感器与 x86 核级/封装级 DTS。
3. **补齐既有架构中立温度核心的契约缺口**：
   - 在 `kernel/arch/thermal.c::thermal_read()` 落地 `monitor-design.md §3.3` 规定的 **3 秒过期判定**（`THERMAL_OK` 样本超过 `3_000_000_000 ns` 未刷新时对读取端返回 `THERMAL_STALE`），并修复越界/未就绪分支（`cpu >= cache_capacity || !thermal_ready`）直接返回 `THERMAL_UNSUPPORTED` 而不越过锁直调强覆盖的 `arch_thermal_read()`。
   - 新增 `thermal_publish_sample()`，使后端在 worker 启动失败等场景下能按 `kernel/init/services.c:29` 契约将 `THERMAL_READ_ERROR / THERMAL_REASON_WORKER_START` 整组发布至缓存，并在 `kernel/include/arch/thermal.h` 正式声明 `arch_thermal_start_worker()`。
4. **多平台安全降级与零副作用**：在非 RPi5 平台（QEMU `virt`、Dragon Q8B ACPI 等）或 DTB 缺失/禁用热传感器时静默跳过，`/proc/thermal` 继续返回 `State: unsupported` / `Reason: backend_unavailable` / `Source: none`，不启动冗余内核线程，不阻塞启动，也不影响 x86_64 现有行为。

### 1.2 非目标（本轮明确不做）

- 不实现 PWM 风扇调速（`pwm-fan`）、`cooling-maps` 或过温 trip 点告警/自动关机。
- 不实现 VideoCore Firmware Mailbox（`brcm,bcm2835-mbox` Tag `0x00030006` `GET_TEMPERATURE`）通道：BCM2712 AVS RO 寄存器直读无需额外 DMA/Mailbox 驱动，延迟低且不依赖固件消息队列。
- 不在 QEMU `virt` 或 Dragon Q8B 上模拟/伪造温度，也不改动 x86_64 Intel DTS 后端或 AArch64 `MAIR_EL1` 页表属性。
- 不引入新的系统调用或 `/sys/class/thermal` 接口，不改变 `monitor` 的 CPU/内存/进程列表采集与排版。

### 1.3 设计原则

- **零地址与系数硬编码**：MMIO 基址、窗口长度与线性换算系数 `(slope, offset)` 全部从 UEFI 传入的 DTB 解析并经祖先总线 `ranges` 翻译；缺失或非法配置一律拒收，绝不回退硬编码地址或默认系数。
- **零伪造温度与严格错误分类**：仅当硬件有效位成立且解码无溢出时才发布 `THERMAL_OK`；设备不存在/未映射（`UNSUPPORTED`）、有效位未置位（`INVALID/not_ready`）、总线全 1 读数或 worker 启动失败（`READ_ERROR`）、缓存超 3 秒未更新（`STALE`）语义彼此独立。
- **锁外采集、锁内发布，非忙等休眠**：MMIO 读数与解码在缓存锁外执行，仅在写入 `cache[0].sample` 时短持 `spin_lock_irqsave`；BSP 采集线程使用 `blocker_wait(..., BLOCKER_NANOSLEEP, false)` 按 1 秒间隔休眠，禁止 `schedule()` 忙等循环。
- **严格遵守 AArch64 约束**：遵守 `-Wframe-larger-than=512` 栈帧上限；兼容 `KERNEL_SELFTEST=1`（`OS01_ENABLE_USERSPACE=0`）；日志统一使用 `log_info` / `log_warn` / `log_err`。

## 2. 现状与约束（源码核实）

1. **内核温度核心已接入双架构构建**：
   - `kernel/Makefile:201` 将 `arch/thermal.c` 列入 `NEUTRAL_KERNEL_C_SOURCES`，`x86_64` 与 `aarch64` 均已编入；`thermal_subsys_init()` 通过 `SUBSYS_INITCALL` 注册在 `SUBSYS_PHASE_STORAGE`（依赖 `"clocksource"`，`SUBSYS_FLAG_OPTIONAL`）。
   - `kernel/init/services.c:27` 已在 `boot_services_start()` 中调用 `arch_thermal_start_worker()`（调度器就绪后执行，仅在 `OS01_ENABLE_USERSPACE != 0` 时编入）。
   - `kernel/arch/aarch64/cpu/` 与 `kernel/arch/aarch64/platform/` 由 `ARCH_SOURCE_DIRS` 自动收集，目前无 `thermal.c` 或 `dtb_parse_thermal.c`，故 AArch64 链接的是 `kernel/arch/thermal.c` 的弱默认桩。
2. **既有温度核心缺口**：
   - `kernel/arch/thermal.c::thermal_read()` 当前直接拷贝 `cache[cpu].sample`，未实现 3 秒过期检测；且在 `cpu >= cache_capacity || !thermal_ready` 时回退调用 `arch_thermal_read(out)`，一旦 AArch64 提供强定义，越界 CPU 查询将绕过缓存直接读 MMIO 返回 `THERMAL_OK`。
   - `kernel/arch/thermal.c` 仅提供 `thermal_publish(unsigned cpu)`，缺少直接发布指定样本的 `thermal_publish_sample()`；`arch_thermal_start_worker()` 也未在 `kernel/include/arch/thermal.h` 声明（仅在 `services.c:11` 局部 `extern`）。
3. **DTB 解析与宿主测试耦合点**：
   - `hosttests/mk/drivers.mk:884` 将 `kernel/arch/aarch64/platform/dtb.c` 编译链接进 `test_aarch64_topology_parse.elf`，而 `hosttests/cases/test_aarch64_topology_parse.c:67-86` 为 `dtb.c` 调用的全部外部解析函数手工提供了 stub。在 `dtb.c` 新增解析调用时必须同步更新该宿主测试 stub。
   - `kernel/arch/aarch64/platform/dtb.c:244-245` 在 `acpi_init_platform()` 中对静态拓扑状态执行显式 volatile 字节清零，确保同一宿主测试进程内跨 DTB/ACPI 用例不残留状态。
4. **`/proc/thermal` 与 `user/monitor` 现状**：
   - `kernel/fs/procfs_snap.c:237` 的 `build_thermal()` 固定读取 `thermal_read(0, &t)`，经 `procfs_fmt_thermal()` 写入 512 字节缓冲（`PROCFS_THERMAL_CAP`）；当 `state == THERMAL_OK` 时额外输出 `TempMilliC` 和 `CpuId`。
   - `user/monitor/collect.c::monitor_parse_thermal()` 严格校验 `Version: 1`，且要求 `State: ok` 时必须同时出现 `TempMilliC` 与 `CpuId`。
   - `user/monitor/render.c::tw_temp()` 当前仅对 `CORE_DTS` 与 `PACKAGE_DTS` 有专用标签，且无条件拼接 `"Temp: CPU%u %s %s%u.%u'C"`；第 318 行 `int32_t amc = neg ? -mc : mc;` 在 `mc == INT32_MIN` 时存在有符号溢出 UB。
   - AArch64 用户态构建已包含 `monitor`（`mk/profiles/aarch64-clang.mk:374` 仅排除 `netmodeltest`）。
5. **AArch64 启动与 MMIO 映射顺序**：
   - `arch_boot_memory()` → `arch_boot_controllers(bootctx)`（`dtb_init(bootctx)` → `aarch64_thermal_prepare(bootctx)`）→ `arch_boot_percpu()` → `arch_boot_devices()`（`SUBSYS_PHASE_TIME` → `SUBSYS_PHASE_STORAGE::thermal_subsys_init()`）→ `kernel_start_userspace()`（`sched_boot_start()` → `boot_services_start()` → `arch_thermal_start_worker()`）。

## 3. 硬件接口与 DTB 绑定（BCM2712 / Raspberry Pi 5）

### 3.1 DTB 节点拓扑（对齐 Linux `bcm2712.dtsi`）

Raspberry Pi 5（BCM2712）片上温度传感器位于 AVS Monitor 寄存器块中，DTB 典型结构如下：

```dts
/soc@107c000000 { /* 或 /soc，#address-cells = <1>, #size-cells = <1>，ranges 映射 0x7d... -> 0x10_7d... */
    avs_monitor: avs-monitor@7d542000 {
        compatible = "brcm,bcm2711-avs-monitor", "syscon", "simple-mfd";
        reg = <0x7d542000 0xf00>;
        status = "okay";

        thermal: thermal {
            compatible = "brcm,bcm2711-thermal";
            #thermal-sensor-cells = <0>;
            phandle = <...>;
        };
    };
};

/thermal-zones {
    cpu_thermal: cpu-thermal {
        polling-delay-passive = <1000>;
        polling-delay = <1000>;
        coefficients = <(-550) 450000>;
        thermal-sensors = <&thermal>;
    };
};
```

### 3.2 DTB 解析与校验规则（`kernel/arch/aarch64/platform/dtb_parse_thermal.c`）

由独立纯解析函数 `aarch64_dtb_parse_bcm2712_thermal()` 执行两遍有界 FDT v17 遍历，遵守以下严格契约：

1. **FDT 头部与属性边界校验**：
   - 校验 `FDT_MAGIC`、`totalsize <= size`、`totalsize >= 40`、`off_struct`/`sz_struct` 与 `off_strings`/`sz_strings` 无越界与整数回绕。
   - 遍历 `FDT_PROP` 时对属性长度执行无回绕边界检查（`plen > end - pos`，以及 4 字节向上对齐后的长度不越界）。
   - `status` 字符串比较必须受 `plen` 约束且确认 NUL 终止符位于 `plen` 之内；仅当无 `status` 属性，或值为 `"okay"` / `"ok"` 时视为启用，其他值均视为禁用。
2. **深度限制与无关深层子树安全跳过**：
   - 追踪栈上限设为 `MAX_DEPTH = 12`（每帧保持紧凑结构体 `<= 28 B`，整体栈帧远低于 `-Wframe-larger-than=512` 预算）。
   - 真实 `bcm2712-rpi-5-b.dtb` 在 `/axi/pcie@.../rp1/...` 等无关分支下可能出现较深子树：当进入 `depth >= MAX_DEPTH` 的节点时，**不中止整棵 FDT 扫描**，而是通过递增独立计数器 `skip_depth` 跳过该无关子树内的全部 token，直到匹配对应 `FDT_END_NODE` 使 `skip_depth` 归零后恢复正常解析。
3. **Pass 1（定位 AVS Monitor 与 Thermal 传感器节点）**：
   - 维护祖先帧栈，记录每层 `#address-cells`（默认 2）、`#size-cells`（默认 1）、`ranges` 指针/长度/是否存在，以及祖先是否全部启用。
   - 匹配 `compatible` 字符串列表包含 `"brcm,bcm2711-avs-monitor"` 且自身及全部祖先均启用的节点：
     - 解析首个 `reg` 条目 `(addr, size)`。
     - **祖先总线地址翻译终止条件**：从当前节点的直接父帧开始，仅对 `depth >= 1` 的祖先总线帧逐级调用 `shared/include/arch/aarch64/fdt_address.h::aarch64_fdt_translate_reg_step()`，**在 depth 0 根节点 `/` 之前停止**（根节点无 `ranges` 属性，不可对其调用 `translate_reg_step`）。若任一中间祖先总线（`depth >= 1`）翻译失败则拒收该节点。
     - 校验：`mmio_size >= 0x204ULL`（覆盖 `AVS_RO_TEMP_STATUS` 偏移 `0x200` 及 4 字节宽度）、`(mmio_pa & 3ULL) == 0`、`mmio_pa <= UINT64_MAX - mmio_size`、`mmio_pa + mmio_size <= AARCH64_PT_PA_LIMIT`（`0x10000000000ULL`，1 TiB；RPi5 上翻译结果为 `0x107d542000`，大小 `0xf00`）。
   - 在上述合法且启用的 `avs-monitor` 的**直接子节点**中，匹配满足全部以下条件的节点：
     - `compatible` 包含 `"brcm,bcm2711-thermal"` 且自身启用；
     - 存在 `#thermal-sensor-cells` 属性，长度严格为 `4` 字节且大端值等于 `0`（对齐 BCM2711/BCM2712 绑定，防止误绑定多传感器索引格式）；
     - 存在 `phandle`（或回退 `linux,phandle`）属性，长度严格为 `4` 字节且值非 `0`。
   - 若整棵树未找到满足上述条件的 `(avs-monitor, thermal)` 对，返回 `-ENOENT` 并清零 `out`。
4. **Pass 2（定位对应热区与换算系数）**：
   - 扫描根节点下直接子节点 `thermal-zones`（启用状态）的直接子节点（热区节点，启用状态）。
   - 匹配 `thermal-sensors` 属性：因已验证 `#thermal-sensor-cells == 0`，属性长度必须**严格等于 `4` 字节**，且该 32 位大端 cell 等于 Pass 1 取得的 `thermal_phandle`。
   - 提取 `coefficients` 属性：长度必须严格等于 `8` 字节（两个 32 位大端有符号整数 `slope` 与 `offset`）；若缺失、长度非法或 `slope == 0`，拒绝该节点（绝不回退默认 `slope=1, offset=0`）。
   - 成功匹配首个合法热区后填充输出结构（`status_offset = 0x200U`、`valid = true`）并返回 `0`；否则返回 `-ENOENT` 并清零 `out`。

### 3.3 寄存器定义与纯函数解码契约

对齐 Linux `drivers/thermal/broadcom/bcm2711_thermal.c`：

| 项目 | 值 / 定义 | 说明 |
|---|---|---|
| `BCM2712_AVS_RO_TEMP_STATUS` | `0x200U` | 相对 `avs-monitor` 基址的 32 位只读状态寄存器 |
| `BCM2712_TEMP_VALID_MSK` | `(1U << 16) \| (1U << 10)` (`0x00010400U`) | 任一有效位置 1 表示 ADC 读数有效 |
| `BCM2712_TEMP_DATA_MSK` | `0x3FFU` (bits `[9:0]`) | 10 位无符号原始 ADC 码（`0..1023`） |
| 总线异常哨兵 | `0xFFFFFFFFU` | MMIO 总线未响应/掉电特征值，直接判错 |

纯函数解码接口（`kernel/arch/aarch64/cpu/thermal_decode.c`）：

```c
int aarch64_bcm2712_thermal_decode(uint32_t reg_val,
                                   int32_t slope,
                                   int32_t offset,
                                   int32_t *temp_mc);
```

解码规则（无 MMIO、无全局状态，可直接在宿主测试调用）：
1. 若 `temp_mc == NULL` 或 `slope == 0`：返回 `-EINVAL`。
2. 若 `reg_val == 0xFFFFFFFFU`：返回 `-EIO`（防止全 1 读数误命中 `VALID_MSK` 产生假低温）。
3. 若 `(reg_val & BCM2712_TEMP_VALID_MSK) == 0U`：返回 `-EAGAIN`（传感器尚未就绪或读数无效）。
4. 计算：
   ```c
   uint32_t raw = reg_val & BCM2712_TEMP_DATA_MSK;
   int64_t mc = (int64_t)slope * (int64_t)raw + (int64_t)offset;
   if (mc < (int64_t)INT32_MIN || mc > (int64_t)INT32_MAX)
       return -ERANGE;
   *temp_mc = (int32_t)mc;
   return 0;
   ```
   典型验证（BCM2712 `slope = -550, offset = 450000`）：
   - `raw = 727` → `temp_mc = 50150`（`50.1°C`）
   - `raw = 818` → `temp_mc = 100`（`0.1°C`）
   - `raw = 819` → `temp_mc = -450`（`-0.4°C`）
   - `raw = 663` → `temp_mc = 85350`（`85.3°C`）

## 4. 内核分层设计与生命周期

### 4.1 架构中立层扩展（`kernel/include/arch/thermal.h`、`kernel/arch/thermal.c`）

1. **新增传感器来源枚举与原型补齐**：
   ```c
   enum thermal_source {
       THERMAL_SOURCE_NONE = 0,
       THERMAL_SOURCE_CORE_DTS,
       THERMAL_SOURCE_PACKAGE_DTS,
       THERMAL_SOURCE_SOC_SENSOR,
   };

   #define THERMAL_STALE_NS UINT64_C(3000000000) /* 3s (monitor-design §3.3) */

   int  arch_thermal_start_worker(void);
   void thermal_publish_sample(uint32_t cpu, const struct thermal_sample *sample);
   ```
   - `kernel/init/services.c` 改为 `#include <arch/thermal.h>`，移除第 11 行局部 `extern int arch_thermal_start_worker(void);`。
2. **`thermal_publish_sample(uint32_t cpu, const struct thermal_sample *sample)`**：
   - 若 `!sample`、`!__atomic_load_n(&thermal_ready, __ATOMIC_ACQUIRE)` 或 `cpu >= cache_capacity`，直接返回（不越界、不碰未初始化锁）。
   - 在锁外拷贝 `struct thermal_sample copy = *sample; copy.cpu_id = cpu;`，在 `spin_lock_irqsave(&cache[cpu].lock)` 下整组写入 `cache[cpu].sample = copy;` 并立即解锁。
   - 既有 `thermal_publish(unsigned cpu)` 保持原有语义（锁外调用 `arch_thermal_read(&s)`，锁内整组写入）。
3. **未就绪/越界守卫与 3 秒过期判定（`thermal_read()`）**：
   - 当 `cpu >= cache_capacity || !__atomic_load_n(&thermal_ready, __ATOMIC_ACQUIRE)` 时，**不再调用 `arch_thermal_read(out)`**，而是直接构造确定性 `THERMAL_UNSUPPORTED` / `THERMAL_REASON_BACKEND_UNAVAILABLE` / `THERMAL_SOURCE_NONE` / `cpu_id = cpu` / `sampled_ns = arch_clocksource_read_ns()` 返回（防止 AArch64 强后端覆盖后，对越界 CPU 查询误返回 `THERMAL_OK`）。
   - 正常路径在 `cache[cpu].lock` 下完成 `*out = cache[cpu].sample` 并立即解锁，随后在锁外读取 `uint64_t now_ns = arch_clocksource_read_ns()`：
     - 仅当 `out->state == THERMAL_OK && now_ns > out->sampled_ns && (now_ns - out->sampled_ns) > THERMAL_STALE_NS` 时，将返回副本的 `out->state = THERMAL_STALE`（不反写缓存；`UNSUPPORTED` / `INVALID` / `READ_ERROR` 永不被误转为 `STALE`）。

### 4.2 AArch64 平台发现与早期 MMIO 映射

1. **新增文件与接口**：
   - `kernel/include/arch/aarch64/thermal_dtb.h`：
     ```c
     struct aarch64_bcm2712_thermal_desc {
         bool     valid;
         uint64_t mmio_pa;
         uint64_t mmio_size;
         uint32_t status_offset; /* BCM2712_AVS_RO_TEMP_STATUS = 0x200 */
         int32_t  slope;
         int32_t  offset;
     };

     int aarch64_dtb_parse_bcm2712_thermal(
         const void *blob, uint32_t size,
         struct aarch64_bcm2712_thermal_desc *out);
     const struct aarch64_bcm2712_thermal_desc *
         aarch64_bcm2712_thermal_desc_get(void);
     int aarch64_thermal_prepare(const struct boot_context *ctx);
     ```
   - `kernel/arch/aarch64/platform/dtb_parse_thermal.c`：实现 `aarch64_dtb_parse_bcm2712_thermal()`（归属 `kernel/arch/aarch64/platform/`，由 `ARCH_SOURCE_DIRS` 自动编入 AArch64 内核，并在宿主测试独立编译）。
2. **`kernel/arch/aarch64/platform/dtb.c` 接入与状态清零**：
   - 新增静态 `s_bcm2712_thermal_desc`。
   - `acpi_init_platform()` 中对 `s_bcm2712_thermal_desc` 执行显式 volatile 字节清零（与 `s_pcie_topology` 一致），确保 ACPI 路径与宿主测试多轮调用间零残留。
   - `dtb_init()` 在解析 `rp1_eth` 之后调用 `aarch64_dtb_parse_bcm2712_thermal(b, size, &s_bcm2712_thermal_desc)`，返回负值时执行 volatile 字节清零。
   - `aarch64_bcm2712_thermal_desc_get()` 仅在 `s_bcm2712_thermal_desc.valid` 为真时返回 `&s_bcm2712_thermal_desc`，否则返回 `NULL`。
   - **宿主测试同步**：同步更新 `hosttests/cases/test_aarch64_topology_parse.c`（补充 `aarch64_dtb_parse_bcm2712_thermal` stub），确保 `test_aarch64_topology_parse.elf` 干净链接。
3. **早期 MMIO 映射（`aarch64_thermal_prepare()`，位于 `kernel/arch/aarch64/cpu/thermal.c`）**：
   - 在 `kernel/arch/aarch64/boot/main.c::arch_boot_controllers(bootctx)` 中调用 `(void)aarch64_thermal_prepare(bootctx);`（紧邻 `aarch64_rp1_eth_prepare(bootctx)`）。
   - 流程：
     1. 重置模块静态状态（`s_mmio_mapped = false`, `s_mmio_va = NULL`）。
     2. 查询 `desc = aarch64_bcm2712_thermal_desc_get()`；为 `NULL` 则静默返回 `0`。
     3. 调用 `aarch64_boot_mmio_ctx_init(ctx, &mmio_ctx)` 与 `aarch64_boot_mmio_map(&mmio_ctx, desc->mmio_pa, desc->mmio_size)`。
     4. 映射失败仅 `log_warn("[thermal] failed to map bcm2712 avs-monitor @ 0x%lx (%d)\n", ...)` 并保持未映射状态返回 `0`。
     5. 映射成功则保存 `s_desc = *desc`、`s_mmio_va = (volatile uint8_t *)(uintptr_t)(ARCH_PAGE_OFFSET + desc->mmio_pa)`、`s_mmio_mapped = true`。

### 4.3 AArch64 温度后端与 BSP 采集线程（`kernel/arch/aarch64/cpu/thermal.c`、`thermal_decode.c`）

`kernel/arch/aarch64/cpu/thermal.c` 强定义覆盖 `kernel/arch/thermal.c` 中的三个弱符号：

1. **`int arch_thermal_init(void)`**（在 `SUBSYS_PHASE_STORAGE` 的 `thermal_subsys_init()` 中调用）：
   - 若 `!s_mmio_mapped || !s_desc.valid`：`s_backend_armed = false`，返回 `0`。
   - 否则：`s_backend_armed = true`，记录 `log_info("[thermal] bcm2712 avs-monitor armed pa=0x%lx size=0x%lx slope=%d offset=%d\n", ...)`，返回 `0`。
   - 随后 `thermal_subsys_init()` 对每个 CPU 调用 `thermal_publish(i)`，在用户态启动前即完成首次硬件采样。
2. **`void arch_thermal_read(struct thermal_sample *out)`**：
   - 若 `!out` 直接返回；先清零 `*out`。
   - 若 `!s_backend_armed`：填 `THERMAL_UNSUPPORTED` / `THERMAL_REASON_BACKEND_UNAVAILABLE` / `THERMAL_SOURCE_NONE` / `sampled_ns = arch_clocksource_read_ns()` 返回。
   - 在 `Device-nGnRnE` 映射下执行单次 32 位只读 MMIO 读取与读后屏障（与 `kernel/arch/aarch64/driver/rp1_eth.c:80` 一致）：
     ```c
     uint32_t reg_val = *(volatile const uint32_t *)(s_mmio_va + s_desc.status_offset);
     __asm__ __volatile__("dsb ld" ::: "memory");
     ```
   - 记录 `out->source = THERMAL_SOURCE_SOC_SENSOR`、`out->sampled_ns = arch_clocksource_read_ns()`，调用 `aarch64_bcm2712_thermal_decode(reg_val, s_desc.slope, s_desc.offset, &temp_mc)`：
     - `0` → `state = THERMAL_OK`, `reason = THERMAL_REASON_NONE`, `temp_mc = temp_mc`。
     - `-EAGAIN` → `state = THERMAL_INVALID`, `reason = THERMAL_REASON_NOT_READY`, `temp_mc = 0`。
     - `-EIO` → `state = THERMAL_READ_ERROR`, `reason = THERMAL_REASON_READING`, `temp_mc = 0`。
     - 其他（`-ERANGE` / `-EINVAL`）→ `state = THERMAL_INVALID`, `reason = THERMAL_REASON_READING`, `temp_mc = 0`。
3. **`int arch_thermal_start_worker(void)`**（在 `boot_services_start()` 中调用）：
   - 幂等保护 `if (s_worker_started) return 0;`；若 `!s_backend_armed` 返回 `0`（非 RPi5 不创建线程）。
   - 调用 `int pid = kernel_thread_on_cpu(aarch64_thermal_worker_fn, 0, 0);`。
   - 若 `pid < 0`：构造样本 `{ .temp_mc = 0, .state = THERMAL_READ_ERROR, .reason = THERMAL_REASON_WORKER_START, .cpu_id = 0, .source = THERMAL_SOURCE_SOC_SENSOR, .sampled_ns = arch_clocksource_read_ns() }`，调用 `thermal_publish_sample(0, &err)`，打印 `log_warn` 并返回 `pid`。
   - 成功则置 `s_worker_started = 1`，打印 `log_info("[thermal] bcm2712 BSP worker started, pid=%d\n", pid)`，返回 `0`。
4. **采集线程休眠与周期（`aarch64_thermal_worker_fn`）**：
   - 使用与 `kernel/driver/xhci_hid.c:968-981` 相同的 `blocker_wait(thermal_wake_check, BLOCKER_NANOSLEEP, false)` 休眠原语，周期 `1000000000ULL` ns（1 秒）：
     ```c
     for (;;) {
         thermal_publish(0);
         thermal_sleep_ns(1000000000ULL);
     }
     ```
   - 不做漏周期追赶，不占 CPU 忙等；单次采样耗时极短且完全在锁外采样、锁内发布。
5. **`KERNEL_SELFTEST=1` 构建兼容性**：
   - `KERNEL_SELFTEST=1` 时 `OS01_ENABLE_USERSPACE=0`（不编 `init/services.c`），`kernel/arch/aarch64/cpu/thermal.c` 仍由 `ARCH_SOURCE_DIRS` 编译，依赖的 `kernel_thread_on_cpu` 与 `blocker_wait` 均位于常驻编译的 `kernel/sched/` 中，确保自测内核与产品内核均可干净链接。

## 5. `/proc/thermal` 与 `user/monitor` 协议与展示

### 5.1 `/proc/thermal` 文本协议（保持 `Version: 1` 兼容）

`kernel/fs/procfs_fmt.c::thermal_source_str()` 新增：
```c
case THERMAL_SOURCE_SOC_SENSOR:  return "soc_sensor";
```

RPi5 正常运行时的 `/proc/thermal` 输出示例：
```text
Version:	1
State:	ok
Reason:	none
Source:	soc_sensor
SampleNs:	18450000000
TempMilliC:	48250
CpuId:	0
```

说明：
- 保持 `Version: 1` 及全部字段名不变；`State: ok` 时继续输出 `CpuId: 0`，确保旧版及当前 `monitor_parse_thermal()` 的必填字段校验全部通过。
- 非 `ok` 状态（`unsupported` / `invalid` / `read_error` / `stale`）沿用既有规则，不输出 `TempMilliC` 与 `CpuId`。
- 文本长度约 105 字节，远小于 `PROCFS_THERMAL_CAP`（512 字节）。

### 5.2 `user/monitor` 采集与渲染更新

1. **`user/monitor/collect.h` & `user/monitor/collect.c`**：
   - `enum monitor_thermal_source` 新增 `MONITOR_THERMAL_SOURCE_SOC_SENSOR`。
   - `monitor_parse_thermal()` 在解析 `Source:` 时新增 `"soc_sensor"` → `MONITOR_THERMAL_SOURCE_SOC_SENSOR`。
2. **`user/monitor/render.c::tw_temp()`**：
   - 保持 `STALE`（黄色 `Temp: expired`）、`UNSUPPORTED`（`Temp: unsupported`）、其他非 `OK`（`Temp: --`）与 `!m->thermal_valid`（`Temp: --`）不变。
   - 负温度绝对值改为无符号安全计算，消除 `INT32_MIN` 有符号溢出 UB：
     ```c
     int32_t mc = t->temp_mc;
     int neg = mc < 0;
     uint32_t amc = neg ? (uint32_t)(-(int64_t)mc) : (uint32_t)mc;
     unsigned whole = (unsigned)(amc / 1000U);
     unsigned frac  = (unsigned)((amc % 1000U) / 100U);
     ```
   - 按 `t->source` 区分显示格式：
     - `MONITOR_THERMAL_SOURCE_SOC_SENSOR` → `Temp: SoC 48.2'C`（明确表示 SoC 级传感器，不误导性地加 `CPU0` 前缀）。
     - `MONITOR_THERMAL_SOURCE_CORE_DTS` → `Temp: CPU0 Core Temp 45.0'C`（保持不变）。
     - `MONITOR_THERMAL_SOURCE_PACKAGE_DTS` → `Temp: CPU0 Package Temp 45.0'C`（保持不变）。
     - 其他 → `Temp: CPU0 Temp 45.0'C`（保持不变）。

## 6. 边界条件与失败降级矩阵

| 场景 | 内核行为 | `/proc/thermal` 输出 | `monitor` 显示 |
|---|---|---|---|
| RPi5 正常读数 | DTB 解析 + MMIO 映射 + 1 Hz BSP worker 刷新 | `State: ok`, `Reason: none`, `Source: soc_sensor`, `TempMilliC: <mC>`, `CpuId: 0` | `Temp: SoC XX.X'C` |
| RPi5 传感器尚未就绪（`VALID_MSK == 0`） | 解码返回 `-EAGAIN`，不伪造数值 | `State: invalid`, `Reason: not_ready`, `Source: soc_sensor` | `Temp: --` |
| RPi5 MMIO 读回 `0xFFFFFFFF` | 解码返回 `-EIO` | `State: read_error`, `Reason: reading`, `Source: soc_sensor` | `Temp: --` |
| worker 停滞超过 3 秒 | `thermal_read()` 检测 `now - sampled_ns > 3s` | `State: stale`, `Source: soc_sensor` | `Temp: expired`（黄色） |
| worker 启动失败（`kernel_thread_on_cpu < 0`） | `thermal_publish_sample(0, READ_ERROR/WORKER_START)` + `log_warn` | `State: read_error`, `Reason: worker_start`, `Source: soc_sensor` | `Temp: --` |
| DTB 无 `avs-monitor`/`thermal`、任一节点 `disabled`、`#thermal-sensor-cells != 0`、`thermal-sensors` 长度非 4、缺 `coefficients` 或 `slope == 0` | `desc->valid = false`，跳过 MMIO 映射，不启 worker | `State: unsupported`, `Reason: backend_unavailable`, `Source: none` | `Temp: unsupported` |
| `aarch64_boot_mmio_map()` 失败（如与 RAM 重叠） | `log_warn`，`s_mmio_mapped = false`，不启 worker，不阻断启动 | `State: unsupported`, `Reason: backend_unavailable`, `Source: none` | `Temp: unsupported` |
| QEMU `virt` / Dragon Q8B（ACPI） | `desc == NULL`（ACPI 显式清零），跳过映射，不启 worker | `State: unsupported`, `Reason: backend_unavailable`, `Source: none` | `Temp: unsupported` |

## 7. 涉及文件与验证策略

### 7.1 涉及文件清单

- **新增**：
  - `kernel/include/arch/aarch64/thermal_dtb.h`
  - `kernel/arch/aarch64/platform/dtb_parse_thermal.c`
  - `kernel/arch/aarch64/cpu/thermal_decode.c`
  - `kernel/arch/aarch64/cpu/thermal.c`
  - `hosttests/cases/test_aarch64_thermal_dtb.c`
  - `hosttests/cases/test_aarch64_thermal_decode.c`
- **修改**：
  - `kernel/include/arch/thermal.h`、`kernel/arch/thermal.c`、`kernel/init/services.c`
  - `kernel/fs/procfs_fmt.c`
  - `kernel/arch/aarch64/platform/dtb.c`、`kernel/arch/aarch64/boot/main.c`
  - `user/monitor/collect.h`、`user/monitor/collect.c`、`user/monitor/render.c`
  - `hosttests/cases/test_aarch64_topology_parse.c`（补充 `aarch64_dtb_parse_bcm2712_thermal` stub）
  - `hosttests/cases/test_monitor_procfs.c`、`hosttests/cases/test_monitor_collect.c`、`hosttests/cases/test_monitor_render.c`
  - `hosttests/mk/monitor.mk`（新增两个宿主测试目标）、`config/test-scenarios.json`（及 `make regen-test-catalog` 生成物）

### 7.2 验证与验收策略

1. **宿主单元测试（`hosttests/`）**：
   - **`test_aarch64_thermal_dtb`**：合法 RPi5 DTB（`/soc` `ranges` 40-bit 翻译至 `0x107d542000`、`#thermal-sensor-cells = <0>`、`coefficients = <-550, 450000>`）、含深层无关子树（> 12 层）仍成功解析、各层节点 `status="disabled"`、缺失/非零 `#thermal-sensor-cells`、`thermal-sensors` 长度非 4、`phandle` / `linux,phandle` 匹配、热区不匹配、`coefficients` 缺失/长度错误/`slope == 0`、`reg` 长度 `< 0x204`、截断/畸形 FDT、QEMU `virt` 风格 DTB。
   - **`test_aarch64_thermal_decode`**：典型正/零/负温度、bit 10 与 bit 16 各自置位及均清零、`0xFFFFFFFF` 哨兵、`int32_t` 溢出防护、`slope == 0` 与 `NULL` 指针。
   - **`test_monitor_procfs` 扩展**：覆盖 `THERMAL_SOURCE_SOC_SENSOR` 格式化、`thermal_publish_sample()`、`thermal_read()` 3 秒过期边界（`<= 3s` 保持 `OK`，`> 3s` 变为 `STALE`，`UNSUPPORTED` 不受过期影响）及越界 CPU 返回 `UNSUPPORTED`；因 `thermal_subsys_init()` 具幂等单次初始化特性，新增用例结束后通过 `thermal_publish(0)` 恢复 `cache[0]` 默认状态（或排在依赖默认弱符号状态的用例之后）。
   - **`test_monitor_collect` & `test_monitor_render` 扩展**：覆盖 `Source: soc_sensor` 解析、`"Temp: SoC XX.X'C"` 渲染（不含 `"CPU0"` / `"Core Temp"`）以及 `INT32_MIN` 安全格式化。
   - **`test_aarch64_topology_parse`**：验证补齐 stub 后干净编译通过，且 DTB → ACPI 切换时 `s_bcm2712_thermal_desc` 被清零。
2. **双架构与多平台构建 + 静态审计**：
   - `x86_64-clang`：`check-test-catalog`、全量 `test-host`、`kernel.bin`、`user`、`test-qemu SUITE=monitor` 回归。
   - `aarch64-clang`：`qemu-virt` / `rpi5` / `dragon-q8b` 产品内核 + `KERNEL_SELFTEST=1` 内核 + `BOOTAA64.EFI` + `lib` + `user` + `audit_user_pie.py`；验证 `-Wframe-larger-than=512` 零告警。
3. **QEMU `aarch64` 回归**：在 `qemu-virt` 启动镜像中运行 `cat /proc/thermal` 与 `monitor --samples 1`，确认无传感器时稳定显示 `unsupported` 且无异常。
4. **Raspberry Pi 5 物理硬件实机验收**：
   - 串口日志出现 `[thermal] bcm2712 avs-monitor armed pa=0x107d542000 ...` 与 `[thermal] bcm2712 BSP worker started`。
   - `cat /proc/thermal` 输出 `State: ok`、`Reason: none`、`Source: soc_sensor`、`TempMilliC` 处于合理工作温度范围（如 `30000..85000`），且间隔 2 秒两次读取 `SampleNs` 单调递增。
   - 运行 `monitor --samples 2` 及交互式 `monitor`，界面顶部稳定显示 `Temp: SoC XX.X'C`。
