# Raspberry Pi 5 CPU 温度采集与 `monitor` 显示实施计划

**状态**：已批准（v2.0；第 2 轮评审 APPROVE）
**日期**：2026-12-09
**关联设计文档**：[v2.0 已批准设计方案](../specs/2026-12-09-rpi5-monitor-cpu-thermal-design.md)
**适用架构与目标仓库**：AArch64（`AARCH64_PLATFORM=rpi5`，OS01 内核与用户态 `user/monitor`）；温度外观、`/proc/thermal` 协议与 `monitor` 保持双架构兼容，x86_64 承担回归与宿主测试

**Goal** 让 OS01 的 `monitor` 程序在 Raspberry Pi 5（BCM2712）上显示真实的 CPU/SoC 温度（`Temp: SoC XX.X'C`，1 Hz 刷新，支持 3 秒过期判定与故障降级），同时保持非 RPi5 平台（QEMU `virt`、Dragon Q8B ACPI、x86_64）零副作用回归。

**Architecture** 严格沿用 OS01 既有温度分层链路并补齐缺口：
- **架构中立层**：`kernel/include/arch/thermal.h` + `kernel/arch/thermal.c` + `kernel/fs/procfs_fmt.c`（新增 `THERMAL_SOURCE_SOC_SENSOR` / `"soc_sensor"`、`THERMAL_STALE_NS` 3 秒过期判定、`thermal_publish_sample()`、`arch_thermal_start_worker()` 原型与越界 CPU 守卫）。
- **AArch64 平台发现与解码**：`kernel/include/arch/aarch64/thermal_dtb.h` + `kernel/arch/aarch64/platform/dtb_parse_thermal.c` + `kernel/arch/aarch64/platform/dtb.c`（两遍有界 FDT 解析 `brcm,bcm2711-avs-monitor` / `brcm,bcm2711-thermal` / `thermal-zones/*/coefficients`，含 `#thermal-sensor-cells == 0` 校验、depth >= 1 祖先 `ranges` 翻译、超深无关子树跳过与 ACPI 清零）。
- **AArch64 硬件后端与采集线程**：`kernel/arch/aarch64/cpu/thermal_decode.c` + `kernel/arch/aarch64/cpu/thermal.c` + `kernel/arch/aarch64/boot/main.c`（`aarch64_thermal_prepare()` 早期 2 MiB `Device-nGnRnE` MMIO 映射、`AVS_RO_TEMP_STATUS` 纯函数解码、强定义覆盖弱符号、BSP 1 Hz `blocker_wait(..., BLOCKER_NANOSLEEP, false)` 采集线程）。
- **用户态 `monitor`**：`user/monitor/{collect.h,collect.c,render.c}`（识别 `Source: soc_sensor`，渲染为 `Temp: SoC XX.X'C`，修复负温 `INT32_MIN` 绝对值 UB）。

**Tech Stack** freestanding C11、BCM2712 AVS Monitor (`brcm,bcm2711-thermal`)、FDT v17、AArch64 `boot_mmio` / `blocker_wait`、`/proc/thermal` v1、GNU Make、Clang/lld、hosttests、QEMU `x86_64` / `aarch64` 回归、RPi5 实机验收。

---

## Global Constraints

- **零硬件地址与系数硬编码**：`mmio_pa`、`mmio_size`、`slope`、`offset` 全部源自 DTB；缺失或非法配置（`#thermal-sensor-cells != 0`、`thermal-sensors` 长度非 4、`coefficients` 长度非 8 或 `slope == 0`、`mmio_size < 0x204`）一律拒收并降级为 `THERMAL_UNSUPPORTED`。
- **AArch64 `-Wframe-larger-than=512` 栈帧约束**：`dtb_parse_thermal.c` 将 Pass 1 与 Pass 2 拆为独立 `static __attribute__((noinline))` 辅助函数（或复用单份紧凑 `MAX_DEPTH = 12` 帧栈数组），严禁把两份帧栈叠加在同一函数栈帧内。
- **锁与休眠约束**：严格遵守「锁外 MMIO 采集与解码、锁内短持 `spin_lock_irqsave` 整组发布」；BSP worker 使用 `blocker_wait(..., BLOCKER_NANOSLEEP, false)`，禁止 `schedule()` 忙等；`thermal_read()` 3 秒过期判定在释放 `cache[cpu].lock` 后执行，且仅作用于 `THERMAL_OK`。
- **构建与测试目录约束**：新增宿主测试须带完整 `@os01-test` 元信息头（含必填 `layer: host`、`timing: strict`、`tier: pr`、`subsystem`、`scenarios`），按 `config/test-scenarios.json`（`schema_version: 2`）登记并通过 `make regen-test-catalog` 更新生成物，且 `make check-test-catalog` 必须通过；所有构建与临时目录路径不得包含 `=` 字符；日志统一使用 `log_info` / `log_warn` / `log_err`。
- **多平台与自测兼容**：`KERNEL_SELFTEST=1`（`OS01_ENABLE_USERSPACE=0`）、`AARCH64_PLATFORM=qemu-virt|rpi5|dragon-q8b`、`BOOTAA64.EFI`、`test-user-pie` 与 `x86_64-clang` 均须无告警编译通过。

---

## 文件改动总览

| Task | 涉及文件 | 用途 |
|---|---|---|
| 1 | 修改 `kernel/include/arch/thermal.h`、`kernel/arch/thermal.c`、`kernel/init/services.c`、`kernel/fs/procfs_fmt.c`、`hosttests/cases/test_monitor_procfs.c` | 新增 `THERMAL_SOURCE_SOC_SENSOR`、`THERMAL_STALE_NS` 3 秒过期判定、`thermal_publish_sample()`、`arch_thermal_start_worker()` 原型、越界 CPU 守卫、`/proc/thermal` `"soc_sensor"` 格式化及宿主测试 |
| 2 | 新增 `kernel/include/arch/aarch64/thermal_dtb.h`、`kernel/arch/aarch64/platform/dtb_parse_thermal.c`、`hosttests/cases/test_aarch64_thermal_dtb.c`；修改 `kernel/arch/aarch64/platform/dtb.c`、`hosttests/cases/test_aarch64_topology_parse.c`、`hosttests/mk/drivers.mk`、`hosttests/mk/monitor.mk`、`config/test-scenarios.json`（及 `make regen-test-catalog` 生成物） | 实现 BCM2712 AVS Thermal 两遍有界 FDT 解析器、接入 `dtb.c`（含 ACPI 显式 volatile 清零）、补齐 `test_aarch64_topology_parse.c` 类型安全 stub 与 DTB→ACPI 清零断言、`drivers.mk` 头文件依赖及新增完整 DTB 宿主测试 |
| 3 | 新增 `kernel/arch/aarch64/cpu/thermal_decode.c`、`kernel/arch/aarch64/cpu/thermal.c`、`hosttests/cases/test_aarch64_thermal_decode.c`；修改 `kernel/include/arch/aarch64/thermal_dtb.h`、`kernel/arch/aarch64/boot/main.c`、`hosttests/mk/monitor.mk`、`config/test-scenarios.json`（及 `make regen-test-catalog` 生成物） | 在 `thermal_dtb.h` 补充解码/准备原型，实现 BCM2712 `AVS_RO_TEMP_STATUS` 纯函数解码器、AArch64 早期 MMIO 映射与强后端 + 1 Hz BSP `blocker_wait` 采集线程、接入 `arch_boot_controllers()` 及新增解码宿主测试 |
| 4 | 修改 `user/monitor/collect.h`、`user/monitor/collect.c`、`user/monitor/render.c`、`hosttests/cases/test_monitor_collect.c`、`hosttests/cases/test_monitor_render.c` | `monitor` 解析 `Source: soc_sensor`、渲染 `Temp: SoC XX.X'C`、修复负温 `INT32_MIN` 绝对值 UB 及补齐采集/渲染宿主测试 |
| 5 | 无代码改动（验证记录与提交切分） | 双架构/多平台构建、`test-user-pie`、静态栈帧与驱动边界审计、QEMU 回归、RPi5 物理硬件实机验收与原子提交切分 |

---

## Review Focus

1. **Task 1**：确认 `thermal_read()` 在 `cpu >= cache_capacity || !thermal_ready` 时不再调用强覆盖的 `arch_thermal_read()`；确认 `thermal_read()` 仅对 `THERMAL_OK` 样本执行 `now_ns > sampled_ns && (now_ns - sampled_ns) > THERMAL_STALE_NS` 判定；确认 `test_monitor_procfs.c` 新增用例执行完毕后通过 `thermal_publish(0)` 恢复 `cache[0]`，不污染后续 `test_stat_thermal_meminfo_open_paths`。
2. **Task 2**：确认 `dtb_parse_thermal.c` 满足全部边界契约（FDT 头部与 `FDT_PROP` 无回绕校验、`plen` 约束 `status` 匹配、`MAX_DEPTH = 12` 与超深无关子树 `skip_depth` 跳过、depth >= 1 祖先 `ranges` 翻译在 depth 0 根节点前停止、`#thermal-sensor-cells == 0` 与 4 字节 `thermal-sensors` 严格匹配、`coefficients` 8 字节且 `slope != 0`、`mmio_size >= 0x204` 且 `<= AARCH64_PT_PA_LIMIT`）；确认 Pass 1 / Pass 2 拆分为 `noinline` 辅助函数保证栈帧 `<= 512 B`；确认 `dtb.c::acpi_init_platform()` 显式 volatile 字节清零 `s_bcm2712_thermal_desc` 且 `test_aarch64_topology_parse.c` 断言 DTB → ACPI 切换后 `aarch64_bcm2712_thermal_desc_get() == NULL`；确认 `drivers.mk` 已为 `a64_topo_dtb.o` 增加 `thermal_dtb.h` 依赖。
3. **Task 3**：确认 `aarch64_bcm2712_thermal_decode()` 严格处理 `NULL`/`slope == 0`（`-EINVAL`）、`0xFFFFFFFFU`（`-EIO`）、`VALID_MSK == 0`（`-EAGAIN`）、64 位中间运算与 `INT32_MIN..INT32_MAX` 越界（`-ERANGE`）；确认 `arch_thermal_read()` 使用单次 32 位只读 MMIO + 读后 `dsb ld`；确认 `arch_thermal_start_worker()` 失败时调用 `thermal_publish_sample(0, &err)` 写入 `THERMAL_READ_ERROR / THERMAL_REASON_WORKER_START`；确认 `KERNEL_SELFTEST=1` 下 `thermal.c` 干净链接。
4. **Task 4**：确认 `user/monitor/render.c` 对 `MONITOR_THERMAL_SOURCE_SOC_SENSOR` 输出 `Temp: SoC XX.X'C`（不含 `CPU0` 或 `Core Temp`），而 `CORE_DTS` / `PACKAGE_DTS` / `STALE` / `UNSUPPORTED` 行为完全不变，且 `INT32_MIN` 无有符号溢出 UB。
5. **Task 5**：确认全量 `check-test-catalog`、`test-host`、双架构与三平台（`qemu-virt` / `rpi5` / `dragon-q8b`）产品/自测内核、`BOOTAA64.EFI` + `validate-uefi`、`test-user-pie`、`stack_frame_audit.py --elf ... --limit 512`（及 `test-aarch64-audit`）、QEMU 回归及 RPi5 实机验收均使用仓库真实顶层 Make 目标按序执行。

---

## 任务顺序与构建会话准备

Task 1 与 Task 2 彼此独立，可并行或顺序实施；Task 3 依赖 Task 1 与 Task 2；Task 4 依赖 Task 1 的线上协议字符串 `"soc_sensor"`；Task 5 在 Task 1–4 全部完成后执行。

```bash
# 确保 TMPDIR 指向 /tmp，避免沙盒临时目录权限或路径中出现 '='
export TMPDIR=/tmp
```

---

## Task 1：架构中立温度核心与 `/proc/thermal` 扩展

### 涉及文件
- `kernel/include/arch/thermal.h`
- `kernel/arch/thermal.c`
- `kernel/init/services.c`
- `kernel/fs/procfs_fmt.c`
- `hosttests/cases/test_monitor_procfs.c`

### 实施步骤
1. **更新 `kernel/include/arch/thermal.h`**：
   - 在 `enum thermal_source` 末尾追加 `THERMAL_SOURCE_SOC_SENSOR`（不改变既有枚举值）。
   - 定义 `#define THERMAL_STALE_NS UINT64_C(3000000000)`。
   - 新增原型声明：
     ```c
     int  arch_thermal_start_worker(void);
     void thermal_publish_sample(uint32_t cpu, const struct thermal_sample *sample);
     ```
2. **更新 `kernel/init/services.c`**：
   - 改为 `#include <arch/thermal.h>`，删除第 11 行局部 `extern int arch_thermal_start_worker(void);`。
3. **更新 `kernel/arch/thermal.c`**：
   - 实现 `thermal_publish_sample(uint32_t cpu, const struct thermal_sample *sample)`：
     - 校验 `sample != NULL`、`__atomic_load_n(&thermal_ready, __ATOMIC_ACQUIRE) != 0`、`cpu < cache_capacity`，不满足则直接返回。
     - 锁外构造副本 `struct thermal_sample s = *sample; s.cpu_id = cpu;`，在 `spin_lock_irqsave(&cache[cpu].lock)` 下整组写入 `cache[cpu].sample = s;` 后立即解锁。
   - 修改 `thermal_read(uint32_t cpu, struct thermal_sample *out)`：
     - 当 `cpu >= cache_capacity || !__atomic_load_n(&thermal_ready, __ATOMIC_ACQUIRE)` 时，不再调用 `arch_thermal_read(out)`，直接填充确定性样本：`temp_mc = 0`, `state = THERMAL_UNSUPPORTED`, `reason = THERMAL_REASON_BACKEND_UNAVAILABLE`, `source = THERMAL_SOURCE_NONE`, `cpu_id = cpu`, `sampled_ns = arch_clocksource_read_ns()`。
     - 正常路径解锁后读取 `uint64_t now_ns = arch_clocksource_read_ns();`；若 `out->state == THERMAL_OK && now_ns > out->sampled_ns && (now_ns - out->sampled_ns) > THERMAL_STALE_NS`，置 `out->state = THERMAL_STALE`（不修改缓存内容）。
4. **更新 `kernel/fs/procfs_fmt.c`**：
   - `thermal_source_str()` 增加 `case THERMAL_SOURCE_SOC_SENSOR: return "soc_sensor";`。
5. **扩展 `hosttests/cases/test_monitor_procfs.c`**：
   - 在 `test_thermal_weak_defaults_and_reason_table` 或新增用例中覆盖：
     - `procfs_fmt_thermal()` 格式化 `THERMAL_SOURCE_SOC_SENSOR` 输出 `Source:\tsoc_sensor\n`；
     - `thermal_publish_sample(0, &ok_sample)` 发布 `THERMAL_OK` 后，时钟前进 `3_000_000_000 ns` 仍为 `THERMAL_OK`，前进 `3_000_000_001 ns` 返回 `THERMAL_STALE`；
     - `THERMAL_UNSUPPORTED` 样本在时钟前进 `10s` 后仍保持 `THERMAL_UNSUPPORTED`；
     - `thermal_read(num_cpus, &s)` 即使在 `cache[0]` 为 `THERMAL_OK` 时仍返回 `THERMAL_UNSUPPORTED`；
     - 用例结束前调用 `thermal_publish(0)` 将 `cache[0]` 恢复为弱默认状态，避免污染后续 `test_stat_thermal_meminfo_open_paths`。

### 验证命令
```bash
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-monitor-host CASE=procfs
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-boot-services-host CASE=services
```

---

## Task 2：BCM2712 AVS Thermal DTB 解析与 `dtb.c` 接线

### 涉及文件
- 新增 `kernel/include/arch/aarch64/thermal_dtb.h`
- 新增 `kernel/arch/aarch64/platform/dtb_parse_thermal.c`
- 新增 `hosttests/cases/test_aarch64_thermal_dtb.c`
- 修改 `kernel/arch/aarch64/platform/dtb.c`
- 修改 `hosttests/cases/test_aarch64_topology_parse.c`
- 修改 `hosttests/mk/drivers.mk`、`hosttests/mk/monitor.mk`、`config/test-scenarios.json`（并运行 `make regen-test-catalog`）

### 实施步骤
1. **创建 `kernel/include/arch/aarch64/thermal_dtb.h`**：
   - 定义 `BCM2712_AVS_RO_TEMP_STATUS` (`0x200U`)、`BCM2712_AVS_MIN_MMIO_SIZE` (`0x204ULL`)、`struct aarch64_bcm2712_thermal_desc`（含 `valid`、`mmio_pa`、`mmio_size`、`status_offset`、`slope`、`offset`）。
   - 仅声明 Task 2 实现的平台发现接口：`aarch64_dtb_parse_bcm2712_thermal()` 与 `aarch64_bcm2712_thermal_desc_get()`（`aarch64_thermal_prepare()` 与 `aarch64_bcm2712_thermal_decode()` 留至 Task 3 随实现一并追加，避免悬空声明）。
2. **实现 `kernel/arch/aarch64/platform/dtb_parse_thermal.c`**：
   - 头部与属性安全边界：校验 `FDT_MAGIC`、`totalsize`、`off_struct`/`sz_struct`、`off_strings`/`sz_strings`；`FDT_PROP` 解析使用无回绕长度校验（`plen > end - pos` 与 4 字节对齐检查）；`status` 字符串比较受 `plen` 约束且确认 `\0` 在 `plen` 内（无 `status` 或 `"okay"` / `"ok"` 视为启用）。
   - 栈帧控制：定义紧凑祖先帧结构（`MAX_DEPTH = 12`），将 Pass 1（查找启用 `brcm,bcm2711-avs-monitor` + 经 `depth >= 1` 祖先 `aarch64_fdt_translate_reg_step()` 翻译 `reg` 并在 depth 0 前停止 + 查找直接子节点 `brcm,bcm2711-thermal` 且校验 4 字节 `#thermal-sensor-cells == 0` 与非零 `phandle`/`linux,phandle`）与 Pass 2（扫描 `/thermal-zones` 直接子节点，校验 4 字节 `thermal-sensors == thermal_phandle` 与 8 字节 `coefficients` 且 `slope != 0`）拆为独立 `static __attribute__((noinline))` 函数。
   - 超深无关子树保护：当 `depth >= MAX_DEPTH` 时递增 `skip_depth` 安全跳过子树全部 token 直至对应 `FDT_END_NODE`，不中止整棵 DTB 扫描。
   - 物理地址校验：`mmio_size >= 0x204ULL`、`(mmio_pa & 3ULL) == 0`、`mmio_pa <= UINT64_MAX - mmio_size`、`mmio_pa + mmio_size <= AARCH64_PT_PA_LIMIT`。
3. **接入 `kernel/arch/aarch64/platform/dtb.c`**：
   - `#include <arch/aarch64/thermal_dtb.h>`，新增 `static struct aarch64_bcm2712_thermal_desc s_bcm2712_thermal_desc;`。
   - `aarch64_bcm2712_thermal_desc_get()` 在 `s_bcm2712_thermal_desc.valid` 为真时返回 `&s_bcm2712_thermal_desc`，否则返回 `NULL`。
   - `acpi_init_platform()` 中对 `s_bcm2712_thermal_desc` 执行显式 volatile 字节清零。
   - `dtb_init()` 在 `aarch64_dtb_parse_rp1_eth()` 之后调用 `aarch64_dtb_parse_bcm2712_thermal(b, size, &s_bcm2712_thermal_desc)`，失败时显式 volatile 字节清零。
4. **更新 `hosttests/cases/test_aarch64_topology_parse.c` 与 `hosttests/mk/drivers.mk`**：
   - 在 `hosttests/mk/drivers.mk` 第 884 行的 `$(TEST_BLD)/a64_topo_dtb.o` 依赖列表中追加 `$(TESTS_DIR)/kernel/include/arch/aarch64/thermal_dtb.h`。
   - 在 `hosttests/cases/test_aarch64_topology_parse.c` 中 `#include <arch/aarch64/thermal_dtb.h>`，提供类型完全匹配的 stub：
     ```c
     static int s_fake_thermal_dtb_valid = 0;
     int aarch64_dtb_parse_bcm2712_thermal(const void *b, uint32_t s,
                                           struct aarch64_bcm2712_thermal_desc *out) {
         (void)b; (void)s;
         if (!out) return -1;
         memset(out, 0, sizeof(*out));
         if (!s_fake_thermal_dtb_valid) return -1;
         out->valid = true;
         out->mmio_pa = 0x107d542000ULL;
         out->mmio_size = 0xf00ULL;
         out->status_offset = BCM2712_AVS_RO_TEMP_STATUS;
         out->slope = -550;
         out->offset = 450000;
         return 0;
     }
     ```
   - 在 `test_aarch64_topology_parse.c` 的 DTB → ACPI 切换测试中（对照 `s_pcie_topology` 清零检查，第 783–788 行），先开启 `s_fake_thermal_dtb_valid = 1` 验证 `dtb_init()` 后 `aarch64_bcm2712_thermal_desc_get() != NULL`，再调用 `acpi_init_platform()` 并断言 `aarch64_bcm2712_thermal_desc_get() == NULL`（满足 Spec §7.2 回归要求）。
5. **新增 `hosttests/cases/test_aarch64_thermal_dtb.c` 并登记测试目录**：
   - 顶部携带完整 `@os01-test` 元信息头（不写 `link:`，沿用 `test_thermal_decode` 的手工规则模式，避免与 `mk/generated/test-link-rules.mk` 冲突）：
     ```c
     /* @os01-test
      * id: test_aarch64_thermal_dtb
      * layer: host
      * subsystem: monitor
      * timing: strict
      * tier: pr
      * scenarios: [monitor.thermal.aarch64_dtb]
      */
     ```
   - 用内存构造的 FDT v17 blob 覆盖：
     1. 合法 RPi5 DTB（`/soc` `ranges` 40-bit 翻译至 `0x107d542000`、`size = 0xf00`、`#thermal-sensor-cells = <0>`、`coefficients = <-550, 450000>`）；
     2. 含 > 12 层深层无关子树（如 `/axi/pcie/...` 嵌套 15 层）后仍成功解析出 `avs-monitor` 与 `thermal-zones`；
     3. `linux,phandle` 回退匹配；
     4. `soc` / `avs-monitor` / `thermal` / `thermal-zones` / `cpu-thermal` 任一层 `status = "disabled"` 均拒收；
     5. `#thermal-sensor-cells` 缺失或为 `<1>`、`thermal-sensors` 长度为 8 字节均拒收；
     6. `coefficients` 缺失、长度为 4/12 字节或 `slope == 0` 均拒收；
     7. `reg` 尺寸 `< 0x204`、基址非 4 字节对齐、超 `AARCH64_PT_PA_LIMIT` 均拒收；
     8. 截断/畸形 FDT 与 QEMU `virt` 风格 DTB（无 AVS 节点）安全返回错误且 `out->valid == false`。
   - 在 `hosttests/mk/monitor.mk` 手工添加 `dtb_parse_thermal_production.o`、`test_aarch64_thermal_dtb.o` 与 `test_aarch64_thermal_dtb.elf` 规则（不设置 `LINK_GROUP_*`）。
   - 在 `config/test-scenarios.json`（`schema_version: 2`）新增 `monitor.thermal.aarch64_dtb` 条目，完整填写 `id`、`owner: "host"`、`component: "monitor"`、`behavior: "thermal_aarch64_dtb"`、`trigger`、`assertions`、`failure_modes`、`primary`（`layer: "host"`、`source: "hosttests/cases/test_aarch64_thermal_dtb.c"`、`selector: "test_aarch64_thermal_dtb"`、`evidence: "ALL_TESTS_PASSED_OR_EXIT_0"`）、`supporting: []`、`overlap_decision`（`action: "unique"`、`reason`），随后运行 `make regen-test-catalog`。

### 验证命令
```bash
TMPDIR=/tmp make regen-test-catalog
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case \
  HOST_TEST_BINARIES="test_aarch64_thermal_dtb test_aarch64_topology_parse"
```

---

## Task 3：BCM2712 纯函数解码器与 AArch64 温度后端 / 1 Hz BSP 采集线程

### 涉及文件
- 修改 `kernel/include/arch/aarch64/thermal_dtb.h`
- 新增 `kernel/arch/aarch64/cpu/thermal_decode.c`
- 新增 `kernel/arch/aarch64/cpu/thermal.c`
- 新增 `hosttests/cases/test_aarch64_thermal_decode.c`
- 修改 `kernel/arch/aarch64/boot/main.c`
- 修改 `hosttests/mk/monitor.mk`、`config/test-scenarios.json`（并运行 `make regen-test-catalog`）

### 实施步骤
1. **更新 `kernel/include/arch/aarch64/thermal_dtb.h`**：
   - 追加 `struct boot_context;` 前置声明与 `aarch64_thermal_prepare(const struct boot_context *ctx)`、`aarch64_bcm2712_thermal_decode(uint32_t reg_val, int32_t slope, int32_t offset, int32_t *temp_mc)` 原型声明。
2. **实现 `kernel/arch/aarch64/cpu/thermal_decode.c`**：
   - 实现 `aarch64_bcm2712_thermal_decode(uint32_t reg_val, int32_t slope, int32_t offset, int32_t *temp_mc)`：
     - `temp_mc == NULL || slope == 0` → `-EINVAL`；
     - `reg_val == 0xFFFFFFFFU` → `-EIO`；
     - `(reg_val & ((1U << 16) | (1U << 10))) == 0U` → `-EAGAIN`；
     - `int64_t mc = (int64_t)slope * (int64_t)(reg_val & 0x3FFU) + (int64_t)offset;`
     - 若 `mc < INT32_MIN || mc > INT32_MAX` → `-ERANGE`；
     - 否则 `*temp_mc = (int32_t)mc; return 0;`。
3. **实现 `kernel/arch/aarch64/cpu/thermal.c`**：
   - **早期映射 `aarch64_thermal_prepare(const struct boot_context *ctx)`**：
     - 重置 `s_mmio_mapped = false`, `s_mmio_va = NULL`, `s_desc = {0}`。
     - 读取 `desc = aarch64_bcm2712_thermal_desc_get()`；为 `NULL` 静默返回 `0`。
     - 调用 `aarch64_boot_mmio_ctx_init(ctx, &mmio_ctx)` + `aarch64_boot_mmio_map(&mmio_ctx, desc->mmio_pa, desc->mmio_size)`；失败仅 `log_warn` 返回 `0`。
     - 成功保存 `s_desc = *desc`、`s_mmio_va = (volatile const uint8_t *)(uintptr_t)(ARCH_PAGE_OFFSET + desc->mmio_pa)`、`s_mmio_mapped = true`。
   - **强定义 `arch_thermal_init()`**：
     - 若 `!s_mmio_mapped || !s_desc.valid`：`s_backend_armed = false; return 0;`。
     - 否则 `s_backend_armed = true; log_info("[thermal] bcm2712 avs-monitor armed pa=0x%lx size=0x%lx slope=%d offset=%d\n", ...); return 0;`。
   - **强定义 `arch_thermal_read(struct thermal_sample *out)`**：
     - `!out` 直接返回；`memset(out, 0, sizeof(*out))`。
     - `!s_backend_armed` 时返回 `THERMAL_UNSUPPORTED` / `THERMAL_REASON_BACKEND_UNAVAILABLE` / `THERMAL_SOURCE_NONE` + `sampled_ns = arch_clocksource_read_ns()`。
     - 读取 `*(volatile const uint32_t *)(s_mmio_va + s_desc.status_offset)` + `__asm__ __volatile__("dsb ld" ::: "memory")`。
     - 置 `out->source = THERMAL_SOURCE_SOC_SENSOR`、`out->sampled_ns = arch_clocksource_read_ns()`，按 `aarch64_bcm2712_thermal_decode()` 返回值映射为 `THERMAL_OK / NONE`、`THERMAL_INVALID / NOT_READY`、`THERMAL_READ_ERROR / READING` 或 `THERMAL_INVALID / READING`。
   - **强定义 `arch_thermal_start_worker()` 与 BSP 采集线程**：
     - 幂等守卫 `s_worker_started`；`!s_backend_armed` 直接返回 `0`。
     - `int pid = kernel_thread_on_cpu(aarch64_thermal_worker_fn, 0, 0);`
     - 若 `pid < 0`：构造 `THERMAL_READ_ERROR / THERMAL_REASON_WORKER_START / THERMAL_SOURCE_SOC_SENSOR` 样本调用 `thermal_publish_sample(0, &err)`，打印 `log_warn` 并返回 `pid`。
     - 成功置 `s_worker_started = 1` 并 `log_info("[thermal] bcm2712 BSP worker started, pid=%d\n", pid)`。
     - `aarch64_thermal_worker_fn` 复用 `xhci_hid.c` 的 `blocker_wait(thermal_wake_check, BLOCKER_NANOSLEEP, false)` 休眠 1 秒周期刷新 `thermal_publish(0)`。
4. **接入 `kernel/arch/aarch64/boot/main.c`**：
   - `#include <arch/aarch64/thermal_dtb.h>`，在 `arch_boot_controllers(bootctx)` 中紧邻 `aarch64_rp1_eth_prepare(bootctx)` 调用 `(void)aarch64_thermal_prepare(bootctx);`。
5. **新增 `hosttests/cases/test_aarch64_thermal_decode.c` 并登记测试目录**：
   - 顶部携带完整 `@os01-test` 元信息头（同样不写 `link:`，由 `hosttests/mk/monitor.mk` 手工定义 `.o`/`.elf` 规则）：
     ```c
     /* @os01-test
      * id: test_aarch64_thermal_decode
      * layer: host
      * subsystem: monitor
      * timing: strict
      * tier: pr
      * scenarios: [monitor.thermal.aarch64_decode]
      */
     ```
   - 覆盖：`slope=-550, offset=450000` 下 `raw=727` (`50150 mC`)、`raw=818` (`100 mC`)、`raw=819` (`-450 mC`)、`raw=663` (`85350 mC`)、`raw=0`、`raw=1023`；bit 10 单独置位、bit 16 单独置位、两者同时置位、两者均清零（`-EAGAIN`）；`0xFFFFFFFFU`（`-EIO`）；`int32_t` 上下溢出（`-ERANGE`）；`slope == 0` 与 `temp_mc == NULL`（`-EINVAL`）。
   - 在 `hosttests/mk/monitor.mk` 手工添加 `aarch64_thermal_decode_production.o`、`test_aarch64_thermal_decode.o` 与 `test_aarch64_thermal_decode.elf` 规则。
   - 在 `config/test-scenarios.json`（`schema_version: 2`）按相同 schema 登记 `monitor.thermal.aarch64_decode`（`owner: "host"`, `component: "monitor"`, `primary.source: "hosttests/cases/test_aarch64_thermal_decode.c"`, `primary.selector: "test_aarch64_thermal_decode"`, `overlap_decision.action: "unique"`），随后运行 `make regen-test-catalog`。

### 验证命令
```bash
TMPDIR=/tmp make regen-test-catalog
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case \
  HOST_TEST_BINARIES="test_aarch64_thermal_decode"
for p in qemu-virt rpi5 dragon-q8b; do
  TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=$p kernel
done
TMPDIR=/tmp make -j4 PROFILE=aarch64-clang KERNEL_SELFTEST=1 kernel
```

---

## Task 4：`user/monitor` SoC 温度采集与渲染适配

### 涉及文件
- `user/monitor/collect.h`
- `user/monitor/collect.c`
- `user/monitor/render.c`
- `hosttests/cases/test_monitor_collect.c`
- `hosttests/cases/test_monitor_render.c`

### 实施步骤
1. **更新 `user/monitor/collect.h` 与 `user/monitor/collect.c`**：
   - `enum monitor_thermal_source` 在 `MONITOR_THERMAL_SOURCE_PACKAGE_DTS` 之后新增 `MONITOR_THERMAL_SOURCE_SOC_SENSOR`（保留 `MONITOR_THERMAL_SOURCE_UNKNOWN` 在末尾）。
   - `monitor_parse_thermal()` 的 `Source:` 分支新增 `else if (span_is(vs, le, "soc_sensor")) out->source = MONITOR_THERMAL_SOURCE_SOC_SENSOR;`。
2. **更新 `user/monitor/render.c`**：
   - 在 `tw_temp()` 中将负温度绝对值计算改为 `uint32_t amc = neg ? (uint32_t)(-(int64_t)mc) : (uint32_t)mc;`。
   - 当 `t->source == MONITOR_THERMAL_SOURCE_SOC_SENSOR` 时格式化为：
     ```c
     snprintf(b, sizeof b, "Temp: SoC %s%u.%u'C",
              neg ? "-" : "", whole, frac);
     ```
   - 保持 `CORE_DTS`（`Temp: CPU%u Core Temp ...`）、`PACKAGE_DTS`（`Temp: CPU%u Package Temp ...`）、其他未知 source（`Temp: CPU%u Temp ...`）及 `STALE`/`UNSUPPORTED`/`--` 渲染输出完全不变。
3. **扩展 `hosttests/cases/test_monitor_collect.c` 与 `hosttests/cases/test_monitor_render.c`**：
   - `test_monitor_collect.c`：增加 `Source:\tsoc_sensor\n` 解析测试，断言 `t.source == MONITOR_THERMAL_SOURCE_SOC_SENSOR`、`t.state == MONITOR_THERMAL_STATE_OK`、`t.temp_mc == 48250`。
   - `test_monitor_render.c`：在 `test_thermal_source_labels` 增加 `MONITOR_THERMAL_SOURCE_SOC_SENSOR` 用例，断言包含 `"Temp: SoC 48.2'C"` 且不含 `"CPU0"` / `"Core Temp"` / `"Package Temp"`；增加负温与 `INT32_MIN` 边界用例，确保无 UB 且正常输出。

### 验证命令
```bash
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case \
  HOST_TEST_BINARIES="test_monitor_collect test_monitor_render"
```

---

## Task 5：全量回归、双架构构建与 RPi5 实机验收

### 5.1 自动化构建与回归门禁
```bash
# 1. 目录检查与全量宿主测试
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog test-host HOST_TEST_JOBS=4

# 2. x86_64 完整构建与 monitor QEMU 回归
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang lib kernel.bin user
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-qemu SUITE=monitor

# 3. AArch64 多平台内核、自测内核、UEFI、用户态与 PIE 审计
for p in qemu-virt rpi5 dragon-q8b; do
  TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=$p kernel
  TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=$p \
    build/aarch64-clang/artifacts/uefi/BOOTAA64.EFI validate-uefi
done
TMPDIR=/tmp make -j4 PROFILE=aarch64-clang KERNEL_SELFTEST=1 kernel
TMPDIR=/tmp make -j4 PROFILE=aarch64-clang lib user test-user-pie

# 4. 静态审计（栈帧审计 / 驱动边界审计）
TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=rpi5 test-aarch64-audit
python3 qemutests/stack_frame_audit.py \
  --elf build/aarch64-clang/artifacts/kernel.elf --llvm-objdump llvm-objdump --limit 512
python3 qemutests/stack_frame_audit.py \
  --elf build/x86_64-clang/kernel/kernel.elf --llvm-objdump llvm-objdump --limit 512
python3 qemutests/driver_model_boundary_audit.py
```

### 5.2 QEMU AArch64 `virt` 非回归检查
- 先构建 QEMU `virt` 镜像：
  ```bash
  TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=qemu-virt image
  ```
- 使用生成的 `build/aarch64-clang/image/disk.img` 启动 QEMU `virt`，在串口 shell 执行：
  - `cat /proc/thermal` → 确认 `State: unsupported`、`Reason: backend_unavailable`、`Source: none`；
  - `monitor --samples 1` → 确认输出 `Temp: unsupported` 且正常退出。

### 5.3 Raspberry Pi 5 物理硬件实机验收清单
1. 串口启动日志包含：
   - `[thermal] bcm2712 avs-monitor armed pa=0x107d542000 size=0xf00 slope=-550 offset=450000`
   - `[thermal] bcm2712 BSP worker started, pid=...`
2. 串口 shell 执行 `cat /proc/thermal` 间隔 2 秒两次：
   - `Version: 1`、`State: ok`、`Reason: none`、`Source: soc_sensor`、`CpuId: 0`；
   - `TempMilliC` 处于合理室温/工作范围（例如 `30000..85000`）；
   - 第二次 `SampleNs` 严格大于第一次（差值约为 `1e9..3e9` ns）。
3. 执行 `monitor --samples 2` 与交互式 `monitor`：
   - 顶部状态行显示 `Temp: SoC XX.X'C`，与 `/proc/thermal` 数值一致（截断至 0.1°C）；
   - 连续运行 10 秒以上，不出现误报 `Temp: expired`，按 `q` / `Ctrl-C` 干净恢复终端退出。

### 5.4 推荐原子提交切分
1. `docs(thermal): add RPi5 CPU thermal & monitor display spec and plan`
2. `kernel(thermal): add soc_sensor source, 3s staleness check, and thermal_publish_sample`
3. `arch/aarch64(dtb): parse BCM2712 AVS thermal sensor and thermal-zone coefficients`（同步包含 `monitor.thermal.aarch64_dtb` 在 `config/test-scenarios.json` 的登记及 `make regen-test-catalog` 生成物，确保该中间提交独立通过 `make check-test-catalog`）
4. `arch/aarch64(thermal): add BCM2712 AVS RO backend and 1 Hz BSP sampler`（同步包含 `monitor.thermal.aarch64_decode` 在 `config/test-scenarios.json` 的登记及 `make regen-test-catalog` 生成物，确保该中间提交独立通过 `make check-test-catalog`）
5. `user/monitor: parse and render soc_sensor temperature`
