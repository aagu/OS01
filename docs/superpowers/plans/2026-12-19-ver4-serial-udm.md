# VER-4：双架构串口接入统一驱动模型（UDM `platform` 总线 + `DEVICE_CLASS_TTY` + `/proc/devices`）实施计划

> **设计规范**：[`docs/superpowers/specs/2026-12-19-ver4-serial-udm-design.md`](../specs/2026-12-19-ver4-serial-udm-design.md)（已审阅通过）  
> **基准**：`591764f`（master） · **分支**：`feat/ver4-serial-udm`

## 任务分解与提交规划

按逻辑边界拆分为 4 个独立、可回滚的原子提交：

1. **Commit 1 — 架构中立 UDM 串口桥接层与边界门禁**
   - 新增 `kernel/include/driver/serial_udm.h`
   - 新增 `kernel/driver/serial_udm.c`
   - 修改 `kernel/Makefile`（将 `driver/serial_udm.c` 加入 `NEUTRAL_KERNEL_C_SOURCES`）
   - 修改 `qemutests/driver_model_boundary_audit.py`（将 `serial_udm.{c,h}` 纳入 `serial_x86_leak` 与 `uart_hw_type_dispatch` 检查）
2. **Commit 2 — 双架构控制台串口 UDM 接线**
   - 修改 `kernel/arch/x86_64/driver/serial.c`（新增 `s_com1_udm_dev` 与 `SUBSYS_PHASE_STORAGE` 的 `serial-udm` 可选初始化）
   - 修改 `kernel/arch/aarch64/platform/pl011.c`（新增静态 PL011 默认元数据 `s_a64_udm_meta`、在 `aarch64_uart_select_from_handoff()` 同步更新 GENI/PL011 字段、新增 `s_a64_console_udm_dev` 与 `SUBSYS_PHASE_STORAGE` 的 `serial-udm` 可选初始化）
3. **Commit 3 — 宿主契约测试与测试目录更新**
   - 新增 `hosttests/cases/test_serial_udm.c`（场景 `drivers.serial.udm`）
   - 修改 `hosttests/mk/drivers.mk`（新增 `serial-udm` 链接组与 `test-serial-udm` 目标）
   - 修改 `config/test-scenarios.json`（登记 `drivers.serial.udm` 场景）
   - 运行 `python3 tools/tests/scan_tests.py --write` 同步更新 `config/test-catalog.json` 与 `mk/generated/test-*.mk`
4. **Commit 4 — 文档与路线图同步**
   - 新增 `docs/superpowers/specs/2026-12-19-ver4-serial-udm-design.md` 与本计划
   - 修改 `docs/driver/driver.md`（补充串口 UDM `platform` 总线与 `DEVICE_CLASS_TTY` 接线说明）
   - 修改 `docs/roadmap.md`（将 `VER-4` 标记闭环并移入近期闭环索引）
   - 修改 `docs/changelog.md`（新增 2026-12-19 VER-4 变更记录）

---

## 详细实现步骤

### Task 1：`kernel/include/driver/serial_udm.h` 与 `kernel/driver/serial_udm.c`

1. **`kernel/include/driver/serial_udm.h`**：
   - 依赖头文件：`<bus/platform/platform.h>`、`<driver/uart.h>`、`<stdbool.h>`、`<stdint.h>`。
   - 定义 `enum serial_udm_res_kind`（`SERIAL_UDM_RES_NONE`, `SERIAL_UDM_RES_PIO`, `SERIAL_UDM_RES_MMIO`）。
   - 定义 `struct serial_udm_config` 与 `struct serial_udm_device`（与规范 §3.1 字段完全一致）。
   - 声明：
     - `int serial_udm_register_drivers(void);`
     - `int serial_udm_register_port(struct serial_udm_device *sdev, const struct serial_udm_config *cfg);`
     - `#ifdef OS01_HOST_TEST` 下声明 `void serial_udm_test_reset(void);`。

2. **`kernel/driver/serial_udm.c`**：
   - 包含 `<driver/serial_udm.h>`、`<driver/uart_ns16550.h>`、`<driver/uart_pl011.h>`、`<driver/uart_geni.h>`、`<device/class.h>`、`<device/resource.h>`、`<fs/devfs.h>`、`<fs/poll.h>`、`<errno.h>`、`<string.h>`。
   - 静态辅助 `serial_udm_copy_str(char *dst, size_t cap, const char *src)` 安全拷贝并确保 NUL 结尾。
   - `s_serial_udm_devfs_ops`（精确匹配 `kernel/include/fs/devfs.h:54-55` 签名）：
     - `static int serial_udm_devfs_read(struct vfs_node *node, uint64_t offset, uint64_t size, void *buffer)`：使用 `devfs_get_private(node)` 获取 `struct uart_port *port`；`!port` 返回 `-ENODEV`；`!buffer || size == 0` 返回 `0`；调用 `serial_core_read_byte(port, true)`，负值直接返回，否则写 `((uint8_t *)buffer)[0]` 返回 `1`。
     - `static int serial_udm_devfs_write(struct vfs_node *node, uint64_t offset, uint64_t size, void *buffer)`：使用 `devfs_get_private(node)` 获取 `port`；`!port` 返回 `-ENODEV`；`!buffer || size == 0` 返回 `0`；调用 `serial_core_write(port, (const char *)buffer, (size_t)size)` 返回 `(int)written`。
     - `static uint32_t serial_udm_devfs_poll(void *priv, uint32_t requested, struct poll_table *pt)`：`(void)pt`；`!priv` 返回 `POLLNVAL`；返回 `(requested & POLLOUT) | (serial_core_rx_available(port) ? (requested & POLLIN) : 0)`。
   - 通用 `serial_udm_probe_common(struct platform_device *pdev, const struct uart_ops *expected_ops)`：
     - 从 `pdev` 通过 `container_of(pdev, struct serial_udm_device, pdev)` 取出 `sdev`。
     - 校验 `sdev->port != NULL && sdev->port->ops == expected_ops`，否则返回 `-ENODEV`。
     - 调用 `int rc = serial_core_register_port(sdev->port); if (rc != 0) return rc;`。
     - 构造 `struct device_class_node cnode`：`memset(&cnode, 0, sizeof(cnode))`；若 `sdev->devfs_name[0] != '\0'`，填 `DEV_NODE_CHRDEV`、`cnode.devfs_path`、`cnode.chr_ops = &s_serial_udm_devfs_ops`、`cnode.priv = sdev->port`；否则 `DEV_NODE_NONE`。
     - 调用 `rc = device_class_bind_node(&pdev->dev, DEVICE_CLASS_TTY, &cnode); if (rc != 0) return rc;`。
     - 设置 `pdev->dev.driver_data = sdev->port; return 0;`。
   - 三个真实 `platform_driver`：
     - `s_uart_ns16550_pdrv`（`uart-ns16550`，匹配 `ns16550a`/`ns16550`/`os01,x86-com1` 与 `PNP0501`，期望 `&uart_ns16550_ops`）
     - `s_uart_pl011_pdrv`（`uart-pl011`，匹配 `arm,pl011`/`arm,primecell` 与 `ARMH0011`，期望 `&uart_pl011_ops`）
     - `s_uart_geni_pdrv`（`uart-geni`，匹配 `qcom,geni-debug-uart`/`qcom,geni-uart` 与 `QCOM0600`，期望 `&uart_geni_ops`）
     - 均配备 `serial_udm_remove`（清空 `pdev->dev.driver_data = NULL`）与 `serial_udm_shutdown`（空操作，不屏蔽串口 TX）。
   - `serial_udm_register_drivers()`：静态 `s_drivers_registered` 保护，逐一注册三个 `platform_driver`（`-EEXIST` 视为成功）。
   - `serial_udm_register_port(sdev, cfg)`：
     - 校验参数非空及至少提供 `compatible` 或 `acpi_hid` 之一。
     - 若 `sdev->registered` 返回 `0`。
     - 调用 `serial_udm_register_drivers()`。
     - 清零 `sdev`，初始化 `device_init(&sdev->pdev.dev, cfg->device_name, NULL)`，拷贝 `compatible`/`acpi_hid`/`devfs_name`，设置 `clock_hz`/`platform_flags`/`port`。
     - 附加 PIO/MMIO 资源与 IRQ 资源，**检查每次 `device_add_resource()` 返回值**，非 0 直接返回。
     - 调用 `platform_device_register(&sdev->pdev)`，成功后置 `sdev->registered = true`，最后调用 `return bus_bind_device(&sdev->pdev.dev);`（绑定失败保留已注册 `DEV_FAILED` 设备供 `/proc/devices` 诊断）。
   - `OS01_HOST_TEST` 下提供 `serial_udm_test_reset(void)` 重置 `s_drivers_registered = false`。

3. **`kernel/Makefile`**：
   - 在 `NEUTRAL_KERNEL_C_SOURCES` 中紧跟 `driver/uart_geni.c` 添加 `driver/serial_udm.c`。

4. **`qemutests/driver_model_boundary_audit.py`**：
   - 将 `kernel/driver/serial_udm.c` 与 `kernel/include/driver/serial_udm.h` 加入 `serial_x86_leak` 与 `uart_hw_type_dispatch` 的扫描文件列表。

---

### Task 2：双架构平台接线

1. **`kernel/arch/x86_64/driver/serial.c`**：
   - 在 `#if !defined(OS01_HOST_TEST) && !defined(OS01_SELFTEST)` 下包含 `<driver/serial_udm.h>` 与 `<device/resource.h>`。
   - 定义静态 `struct serial_udm_device s_com1_udm_dev`。
   - 定义 `static int init_serial_udm(void)`：填充 `struct serial_udm_config`（`uart-com1`, `ns16550a`, `PNP0501`, `ttyS0`, `&s_com1_port`, `SERIAL_UDM_RES_PIO`, `X86_SERIAL_COM1`, `8`, `"com1-pio"`, `has_irq = true`, `irq_num = arch_irq_isa_to_gsi(4)`, `RESOURCE_F_IRQ_LEVEL`, `"com1-irq"`），调用 `serial_udm_register_port(&s_com1_udm_dev, &cfg)`，失败时 `kprintf` 告警并返回错误码（因 `SUBSYS_FLAG_OPTIONAL` 不会阻断启动）。
   - 遵循 `kernel/arch/x86_64/driver/serial.c:86-91` 与 `kernel/arch/aarch64/driver/q8b_fan.c:340-349` 的 `SUBSYS_INITCALL` 规范（不使用 `__attribute__((constructor))`）：
     ```c
     static const char *const s_serial_udm_requires[] = { "device-boot" };

     static int _serial_udm_register(void)
     {
         return register_subsys_deps("serial-udm", init_serial_udm,
                                     SUBSYS_PHASE_STORAGE, SUBSYS_FLAG_OPTIONAL,
                                     s_serial_udm_requires, 1);
     }
     SUBSYS_INITCALL(_serial_udm_register);
     ```

2. **`kernel/arch/aarch64/platform/pl011.c`**：
   - 定义静态元数据结构体 `struct a64_uart_udm_meta` 及静态实例 `s_a64_udm_meta`，**静态初始化为 PL011 默认值**（`uart-pl011-0`, `arm,pl011`, `ARMH0011`, `ttyAMA0`, `0x1000`, `"pl011-mmio"`, `"pl011-irq"`）。
   - 在 `aarch64_uart_select_from_handoff()` 选择 GENI 时同步更新 `s_a64_udm_meta` 为 GENI 描述（`uart-geni-0`, `qcom,geni-debug-uart`, `QCOM0600`, `ttyMSM0`, `0x4000`, `"geni-mmio"`, `NULL`）；PL011 分支保持/设为 PL011 默认值。全程零 `if (aarch64_uart_is_geni())` 分派。
   - 在 `#if !defined(OS01_HOST_TEST) && !defined(OS01_SELFTEST)` 下包含 `<driver/serial_udm.h>`、`<device/resource.h>`、`<subsys/subsys.h>`。
   - 定义静态 `struct serial_udm_device s_a64_console_udm_dev` 与 `static int init_aarch64_serial_udm(void)`：
     - `uint64_t pa = dtb_pl011_base(); if (pa == 0) pa = s_a64_early_pa; if (pa == 0) return 0;`
     - `uint32_t spi = dtb_pl011_spi();`
     - 构造 `struct serial_udm_config` 并调用 `serial_udm_register_port(&s_a64_console_udm_dev, &cfg)`。
   - 使用 `SUBSYS_INITCALL(_a64_serial_udm_register)` 注册 `register_subsys_deps("serial-udm", init_aarch64_serial_udm, SUBSYS_PHASE_STORAGE, SUBSYS_FLAG_OPTIONAL, s_a64_serial_udm_requires, 1)`（遵循 `kernel/arch/aarch64/driver/q8b_fan.c:340-349` 写法）。

---

### Task 3：宿主契约测试与目录同步

1. **`hosttests/cases/test_serial_udm.c`**：
   - 标注 `@os01-test` 元数据：`id: test_serial_udm`, `layer: host`, `subsystem: drivers`, `timing: strict`, `tier: pr`, `link: serial-udm`, `scenarios: [drivers.serial.udm]`。
   - 提供必需的 `OS01_HOST_TEST` 桩函数：
     - `pl011_host_r32` / `pl011_host_w32`（`uart_pl011.c` 链接需要）
     - `geni_host_r32` / `geni_host_w32`（`uart_geni.c` 链接需要）
     - `tty_receive_char`（`serial_core.c` 链接需要）
     - `devfs_get_private(vfs_node_t *node)`（返回 `node ? node->fs_data : NULL`，供 `s_serial_udm_devfs_ops` 的 `read`/`write` 端到端测试）
   - 复用 `device_class_set_devfs_hooks_for_test()` 捕获 `chrdev` 注册的 `(path, priv, ops)`。
   - 测试用例覆盖：
     1. `test_ns16550_pl011_geni_compat_and_acpi_match`：三款芯片通过 `compatible` 和 `acpi_hid` 绑定、端口自动注册到 `serial_core`、`driver_data` 指向 `port`。
     2. `test_ops_mismatch_rejected`：`compatible="arm,pl011"` 搭配 `&uart_ns16550_ops` 经 `serial_udm_register_port()` 返回 `-ENODEV`，状态 `DEV_FAILED` 且 `last_error == -ENODEV`；验证 `device_inspect_format()` 含 `state=failed err=-19`。
     3. `test_resources_inspect_and_deferred_publish`：验证延迟发布（`device_class_set_devfs_ready(false)` → `device_class_publish_all()`）、即时发布、幂等重复注册、PIO/MMIO/IRQ 资源在 `device_inspect_format()` 中的精确输出（`res pio 0x3f8..0x3ff size=0x8`、`res irq 4 flags=0x8 name=com1-irq`、`res mmio 0x9000000..0x9000fff size=0x1000`、`res irq 33 flags=0x8 name=pl011-irq`）。
     4. `test_devfs_ops_read_write_poll`：用内存环回 `uart_ns16550_priv`（自定义 `reg_read`/`reg_write` 回调）驱动真实 `uart_ns16550_ops` + `serial_core` + `s_serial_udm_devfs_ops`，验证 `write`、`read`、`poll`（`POLLOUT`、`POLLIN`、`POLLNVAL`）以及 `devfs_get_private(node) == NULL` 返回 `-ENODEV`。
     5. `test_shutdown_and_remove`：验证 `shutdown` 不破坏端口、`remove` 清空 `driver_data`、`platform_device_unregister()` 释放设备槽位。
2. **`hosttests/mk/drivers.mk`**：
   - 定义 `SERIAL_UDM_HOST_CFLAGS := $(BOOT_HOST_CFLAGS) -D__KERNEL_ARCH_CPU_H__`（与 `device_core_production.o` / `device_class_production.o` / `device_inspect_production.o` / `platform_bus_production.o` 保持一致的 `spinlock_T` 布局，并避免 `arch/x86_64/cpu.h` 的 `rdtsc` 重定义冲突），编译：
     - `serial_udm_production.o`（`kernel/driver/serial_udm.c`）
     - `serial_udm_core_production.o`（`kernel/driver/serial_core.c`）
     - `serial_udm_ns16550_production.o`（`kernel/driver/uart_ns16550.c`）
     - `serial_udm_pl011_production.o`（`kernel/driver/uart_pl011.c`）
     - `serial_udm_geni_production.o`（`kernel/driver/uart_geni.c`）
   - 定义 `LINK_CFLAGS_serial-udm = $(SERIAL_UDM_HOST_CFLAGS)`、`LINK_GROUP_serial-udm`（链接上述 5 个对象 + `device_core_production.o` + `device_class_production.o` + `device_inspect_production.o` + `platform_bus_production.o` + `$(LIBC_OBJS)`）与 `.PHONY: test-serial-udm`。
3. **`config/test-scenarios.json` & `tools/tests/scan_tests.py --write`**：
   - 在 `drivers.serial.core` 后按 schema v2 新增 `drivers.serial.udm` 场景条目，运行 `python3 tools/tests/scan_tests.py --write` 生成 `config/test-catalog.json` 与 `mk/generated/test-*.mk`，随后跑 `check-test-catalog` 验证。

---

### Task 4：全量验证、文档更新与补丁导出

1. **静态审计与宿主测试**：
   - `python3 scripts/audit_libc_api.py --audit`
   - `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog test-driver-model-boundary test-host HOST_TEST_JOBS=4`
2. **双架构编译**：
   - `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang lib kernel.bin`
   - `for p in qemu-virt rpi5 dragon-q8b; do TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=$p aarch64-uefi-kernel; done`
3. **无头 QEMU 端到端验证**：
   - 启动 x86_64 / aarch64 QEMU（复用仓库既有 `qemutests` 脚本或内核启动镜像），实测 `/proc/devices` 中出现 `uart-com1`（`devfs=/dev/ttyS0`、`res pio 0x3f8..0x3ff size=0x8`、`res irq 4 flags=0x8 name=com1-irq`）与 `uart-pl011-0`（`devfs=/dev/ttyAMA0`、`res mmio 0x9000000..0x9000fff size=0x1000`、`res irq 33 flags=0x8 name=pl011-irq`），并验证 `/dev/ttyS0` / `/dev/ttyAMA0` 写入直接输出到串口且 `/dev/serial` 正常。
4. **文档更新**：
   - 更新 `docs/driver/driver.md`、`docs/roadmap.md`、`docs/changelog.md`。
5. **提交与补丁包导出**：
   - 使用 `aagu <aaguisme@gmail.com>` 按上述 4 个逻辑提交落盘，导出 `git format-patch` 与 `APPLY.md` 至 `/working_dir/c_82766ccc3f95d308/artifacts/file_generation/ttl=63d/output/ver4-serial-udm-patches.tar.gz`，通过 `google:show_file` 交付。
