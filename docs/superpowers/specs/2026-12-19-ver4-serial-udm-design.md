# VER-4：双架构串口接入统一驱动模型（UDM `platform` 总线 + `DEVICE_CLASS_TTY` + `/proc/devices`）设计规范

> **基准**：`591764f`（master，2026-12-19）  
> **日期**：2026-12-19  
> **分支**：`feat/ver4-serial-udm`  
> **关联**：[`docs/roadmap.md`](../../../docs/roadmap.md#主线-a可验证双架构参考内核方向三)（`VER-4`）· [`2026-12-05-serial-tty-driver-model-design.md`](2026-12-05-serial-tty-driver-model-design.md) · [`2026-12-06-udm-production-wiring-design.md`](2026-12-06-udm-production-wiring-design.md)

## 1. 背景与范围重定义

经审计 `master`（`591764f`），原 2026-12-05 规划的串口与 TTY 链路微重构（Phase 1–4：`uart_ops`/`serial_core`、纯芯片驱动 `uart_{ns16550,pl011,geni}.c`、双架构 `serial_core_poll_all()`、`tty_driver_ops`、双架构 `console_sink` 与静态边界审计）已于 2026-12-05 全部合入生产路径。

当前真实未闭环的缺口在于 **UDM 生产接线**：

1. `kernel/device/class.c` 已定义并注册 `DEVICE_CLASS_TTY`（`"tty"`），但全内核**没有任何真实串口或 TTY 设备注册到 UDM**。
2. 双架构控制台串口（`x86_64` COM1 16550A、`aarch64` PL011 与 Dragon Q8B QUPv3 GENI SE UART）仅存在于 `serial_core` 静态表，不在 `platform` 总线与 `/proc/devices` 诊断快照中可见，其 PIO/MMIO 与 IRQ 资源亦未纳入 UDM 资源模型。
3. `/dev/serial` 仍是 `devfs_init()` 硬编码注册的全局控制台单例，尚无按端口隔离的 UDM `DEVICE_CLASS_TTY` 字符设备节点（`/dev/ttyS0`、`/dev/ttyAMA0`、`/dev/ttyMSM0`）。

本规范将 `VER-4` 明确收敛为：**在不破坏零堆分配早期控制台（pre-MMU / pre-slab / panic）和既有 `/dev/serial`、`/dev/tty`、`/dev/tty0` ABI 的前提下，将双架构串口控制器接入 UDM `platform` 总线与 `DEVICE_CLASS_TTY`，纳入 `/proc/devices` 诊断快照并通过类核心自动发布按端口字符节点。**

## 2. 硬性约束与不变量

1. **早期控制台路径零退化**：`x86_64` `init_serial()` 与 `aarch64` `aarch64_uart_select_from_handoff()` / `pl011_init()` 在 MMU/PMM/Slab/`device-boot` 之前运行的零堆分配路径保持原样；`boot_failure_stop()` 与 `kpanic()` 在 UDM 尚未初始化或部分失败时仍可正常串口输出。
2. **零堆分配与容量预算**：串口 UDM 对象静态分配（无 `kmalloc`）；双架构各自仅占用 1 个非 PCI 预留 UDM 槽位（总容量 `DEVICE_MAX_DEVICES = 128`，PCI 上限 `112`，预留 16 槽位充裕）。
3. **非阻断可选接入**：串口 UDM 接线以 `SUBSYS_PHASE_STORAGE`（`SUBSYS_PHASE_6`）+ `requires = { "device-boot" }` + `SUBSYS_FLAG_OPTIONAL` 注册，UDM 注册失败仅记录告警，不中断既有串口输出或系统启动。
4. **保持既有 `/dev` ABI 兼容**：`/dev/serial` 继续由 `devfs_init()` 注册以兼容现有用户态工具（`user/terminal`、`user/doom`、`user/common/user_log`、`user/test_gfx`）；`/dev/tty` 与 `/dev/tty0` 继续由 `tty_boot_init()` 注册。UDM `DEVICE_CLASS_TTY` 新增按端口节点（`ttyS0` / `ttyAMA0` / `ttyMSM0`），不与既有节点冲突。
5. **最小宿主测试与 selftest 零破坏**：`kernel/driver/serial_core.c` 保持零 UDM / 零 `devfs` 依赖，所有 UDM 胶水收敛在独立中立模块 `kernel/driver/serial_udm.c`；平台侧 `SUBSYS_INITCALL` 以 `#if !defined(OS01_HOST_TEST) && !defined(OS01_SELFTEST)` 保护，确保 `test_serial_core`、`test_aarch64_geni_console`、`test_aarch64_rp1_console` 及 selftest 内核链接不受影响。
6. **边界审计合规**：`kernel/driver/serial_udm.c` 与 `kernel/include/driver/serial_udm.h` 严格架构中立，零 `__x86_64__`/`__aarch64__` 宏分支、零 x86 端口 I/O 泄漏、零 `s_uart_type` / `aarch64_uart_is_geni()` 硬件枚举分派，并纳入 `qemutests/driver_model_boundary_audit.py` 门禁。

## 3. 架构设计

### 3.1 架构中立 UDM 串口桥接层（`kernel/include/driver/serial_udm.h` & `kernel/driver/serial_udm.c`）

新增独立中立模块，加入 `kernel/Makefile` 的 `NEUTRAL_KERNEL_C_SOURCES`（双架构共享编译）：

#### 数据结构

```c
enum serial_udm_res_kind {
    SERIAL_UDM_RES_NONE = 0,
    SERIAL_UDM_RES_PIO,
    SERIAL_UDM_RES_MMIO,
};

struct serial_udm_config {
    const char              *device_name;   /* UDM device name, e.g. "uart-com1", "uart-pl011-0" */
    const char              *compatible;    /* DTB compatible, e.g. "ns16550a", "arm,pl011" */
    const char              *acpi_hid;      /* ACPI _HID, e.g. "PNP0501", "ARMH0011", "QCOM0600" */
    const char              *devfs_name;    /* Relative /dev name, e.g. "ttyS0", "ttyAMA0", "ttyMSM0" */
    struct uart_port        *port;          /* Backing serial_core uart_port (static lifetime) */
    enum serial_udm_res_kind io_kind;       /* PIO or MMIO register window */
    uint64_t                 io_base;       /* Physical MMIO base or PIO port base */
    uint64_t                 io_size;       /* Register window size in bytes */
    const char              *io_res_name;   /* Resource label, e.g. "com1-pio", "pl011-mmio" */
    bool                     has_irq;       /* True when a concrete IRQ/INTID is known */
    uint64_t                 irq_num;       /* GSI or GIC INTID */
    uint32_t                 irq_flags;     /* RESOURCE_F_IRQ_LEVEL / EDGE / SHARED */
    const char              *irq_res_name;  /* Resource label, e.g. "com1-irq", "pl011-irq" */
    uint32_t                 clock_hz;      /* Optional UART clock in Hz */
    uint32_t                 platform_flags;/* e.g. PLATFORM_DEV_F_FW_CONFIGURED */
};

struct serial_udm_device {
    struct platform_device pdev;
    struct uart_port      *port;
    char                   devfs_name[32];
    bool                   registered;
};
```

#### 三款芯片 `platform_driver`

`serial_udm.c` 注册三个真实的芯片级 `struct platform_driver`，避免伪分发或盲目镜像：

| 驱动名 | `compat_table` | `acpi_hid_table` | 期望 `port->ops` |
|---|---|---|---|
| `uart-ns16550` | `"ns16550a"`, `"ns16550"`, `"os01,x86-com1"` | `"PNP0501"` | `&uart_ns16550_ops` |
| `uart-pl011` | `"arm,pl011"`, `"arm,primecell"` | `"ARMH0011"` | `&uart_pl011_ops` |
| `uart-geni` | `"qcom,geni-debug-uart"`, `"qcom,geni-uart"` | `"QCOM0600"` | `&uart_geni_ops` |

#### `probe` / `remove` / `shutdown` 语义

- **`probe(pdev)`**：
  1. 通过 `container_of` 取出 `struct serial_udm_device *sdev`；校验 `sdev->port != NULL && sdev->port->ops == expected_ops`，不匹配返回 `-ENODEV`（确保 UDM 匹配与底层 `uart_ops` 严格一致）。
  2. 调用 `serial_core_register_port(sdev->port)`（幂等：若早期启动已注册直接返回 0；未来次级非控制台串口也可直接复用此路径入表）。
  3. 构造 `struct device_class_node`：若 `sdev->devfs_name[0] != '\0'`，设置为 `DEV_NODE_CHRDEV`、`devfs_path = sdev->devfs_name`、`chr_ops = &s_serial_udm_devfs_ops`、`priv = sdev->port`；否则为 `DEV_NODE_NONE`。调用 `device_class_bind_node(&pdev->dev, DEVICE_CLASS_TTY, &cnode)`。
  4. 设置 `pdev->dev.driver_data = sdev->port`。
- **`shutdown(pdev)`**：保持空操作（不关闭串口硬件或屏蔽 TX，确保 `device_shutdown_all()` 之后的关机/重启日志和 panic 输出仍可经串口送达）。
- **`remove(pdev)`**：清空 `pdev->dev.driver_data = NULL`，不释放静态 `uart_port`（不破坏潜在 panic 输出）。注：`device_unbind_driver()` 本身不触发 `cls->dev_remove`，仅 `device_unregister()` 会回收 `class_node_slot`；静态控制台串口运行期不注销设备，测试中若需验证类节点清理，通过 `platform_device_unregister()` / `device_unregister()` 完成。

#### 按端口 `devfs_ops`（`s_serial_udm_devfs_ops`）

- **`read(node, offset, size, buffer)`**：通过 `devfs_get_private(node)`（`kernel/include/fs/devfs.h`）取出 `struct uart_port *port`（`struct vfs_node` 无 `private_data` 字段，需与 `dev_tty_read()` 保持一致）；若 `!port` 返回 `-ENODEV`；若 `!buffer || size == 0` 返回 `0`；调用 `serial_core_read_byte(port, true)` 读取单字节写入 `buffer[0]` 并返回 `1`（若返回负值则返回该错误码，与 `/dev/serial` 语义一致）。
- **`write(node, offset, size, buffer)`**：通过 `devfs_get_private(node)` 取出 `port`；若 `!port` 返回 `-ENODEV`；若 `!buffer || size == 0` 返回 `0`；调用 `serial_core_write(port, (const char *)buffer, (size_t)size)`，持端口 TX 锁整块连续输出（不拆包、不交错），返回 `(int)written`。
  - **CRLF 行为说明**：使用 `serial_core_write()` 刻意与既有 `/dev/serial`（`write_serial_unlocked()`）保持完全一致的端口级语义——`x86_64` COM1 未设置 `UART_F_CRLF_ON_LF`（原始字节输出），`aarch64` 控制台端口设置了 `UART_F_CRLF_ON_LF`（将 `\n` 展开为 `\n\r`）。
- **`poll(priv, requested, pt)`**：`(void)pt`；`devfs_poll()` 直接传入 `dev->private_data` 作为 `priv`，取出 `struct uart_port *port = (struct uart_port *)priv`；若 `!port` 返回 `POLLNVAL`；返回 `(requested & POLLOUT) | (serial_core_rx_available(port) ? (requested & POLLIN) : 0)`。

#### 公开注册 API

- `int serial_udm_register_drivers(void)`：幂等注册上述三个 `platform_driver`（`-EEXIST` 视为成功）。
- `int serial_udm_register_port(struct serial_udm_device *sdev, const struct serial_udm_config *cfg)`：
  1. 参数校验（`sdev`、`cfg`、`cfg->device_name`、`cfg->port` 非空且至少提供 `compatible` 或 `acpi_hid` 之一）。
  2. 幂等保护：若 `sdev->registered` 已为 `true`，直接返回 `0`。
  3. 先调用 `serial_udm_register_drivers()`。
  4. 初始化 `sdev->pdev`：`device_init(&sdev->pdev.dev, cfg->device_name, NULL)`，拷贝 `compatible`、`acpi_hid`、`devfs_name`，设置 `clock_hz`、`platform_flags` 与 `sdev->port = cfg->port`。
  5. 附加资源并**检查每次 `device_add_resource()` 返回值**（非 0 则直接返回错误，不进入注册）：
     - 若 `cfg->io_kind == SERIAL_UDM_RES_PIO && cfg->io_size > 0`，调用 `device_add_resource(&sdev->pdev.dev, resource_pio(cfg->io_base, cfg->io_size, 0, cfg->io_res_name))`；
     - 若 `cfg->io_kind == SERIAL_UDM_RES_MMIO && cfg->io_size > 0`，调用 `device_add_resource(&sdev->pdev.dev, resource_mmio(cfg->io_base, cfg->io_size, 0, cfg->io_res_name))`；
     - 若 `cfg->has_irq`，调用 `device_add_resource(&sdev->pdev.dev, resource_irq(cfg->irq_num, cfg->irq_flags, cfg->irq_res_name))`。
  6. 调用 `platform_device_register(&sdev->pdev)`，成功后置 `sdev->registered = true`，再调用 `bus_bind_device(&sdev->pdev.dev)` 并返回结果。
     - **绑定失败留存策略**：若 `bus_bind_device()` 返回错误（例如 `ops` 不匹配返回 `-ENODEV`），`sdev->pdev` **刻意保留已注册状态**（`state = DEV_FAILED`, `last_error = -ENODEV`），以便在 `/proc/devices` 诊断快照中清晰暴露失败原因而非静默消失；调用方若需清理，可显式调用 `platform_device_unregister(&sdev->pdev)`。
- `#ifdef OS01_HOST_TEST` 提供 `void serial_udm_test_reset(void)` 重置驱动注册标志，供宿主单测隔离运行。

### 3.2 双架构平台接线

#### x86_64（`kernel/arch/x86_64/driver/serial.c`）

- 保留既有 `init_serial()` 与 `SUBSYS_PHASE_5` 的 `init_serial_irq()`（IRQ4 注册与 IER 使能）。
- 在 `#if !defined(OS01_HOST_TEST) && !defined(OS01_SELFTEST)` 下新增静态 `struct serial_udm_device s_com1_udm_dev` 与 `SUBSYS_INITCALL`（名 `"serial-udm"`，阶段 `SUBSYS_PHASE_STORAGE`，标志 `SUBSYS_FLAG_OPTIONAL`，依赖 `requires = { "device-boot" }`）：
  - `device_name = "uart-com1"`
  - `compatible = "ns16550a"`，`acpi_hid = "PNP0501"`
  - `devfs_name = "ttyS0"`
  - `port = &s_com1_port`
  - `io_kind = SERIAL_UDM_RES_PIO`，`io_base = X86_SERIAL_COM1` (`0x3f8`)，`io_size = 8`，`io_res_name = "com1-pio"`
  - `has_irq = true`，`irq_num = arch_irq_isa_to_gsi(4)`，`irq_flags = RESOURCE_F_IRQ_LEVEL`，`irq_res_name = "com1-irq"`

#### aarch64（`kernel/arch/aarch64/platform/pl011.c`）

- 在静态元数据结构体 `s_a64_udm_meta` 中记录与 `s_a64_console_port` 绑定的平台描述符，**静态初始化为 PL011 默认值**（确保未调用 `aarch64_uart_select_from_handoff()` 的路径或测试也不会出现零值），并在 `aarch64_uart_select_from_handoff()` 选择 `ops` 时同步更新（**避免**任何 `if (aarch64_uart_is_geni())` 分派）：
  - **PL011 默认路径（QEMU virt / RPi5）**：`device_name = "uart-pl011-0"`，`compatible = "arm,pl011"`，`acpi_hid = "ARMH0011"`，`devfs_name = "ttyAMA0"`，`io_size = 0x1000`，`io_res_name = "pl011-mmio"`，`irq_res_name = "pl011-irq"`。
  - **QCOM GENI 路径（Dragon Q8B ACPI SPCR）**：`device_name = "uart-geni-0"`，`compatible = "qcom,geni-debug-uart"`，`acpi_hid = "QCOM0600"`，`devfs_name = "ttyMSM0"`，`io_size = 0x4000`，`io_res_name = "geni-mmio"`，`irq_res_name = NULL`（轮询模式无 GIC SPI）。
- 在 `#if !defined(OS01_HOST_TEST) && !defined(OS01_SELFTEST)` 下新增静态 `struct serial_udm_device s_a64_console_udm_dev` 与 `SUBSYS_INITCALL`（名 `"serial-udm"`，阶段 `SUBSYS_PHASE_STORAGE`，标志 `SUBSYS_FLAG_OPTIONAL`，依赖 `requires = { "device-boot" }`）：
  - 物理基址取 `dtb_pl011_base()`（若为 0 则回退高半 `.bss` 已缓存的 `s_a64_early_pa`，绝不访问低地址 `.boot.data`）。若物理基址为 0，直接跳过注册并返回 0。
  - IRQ 取 `dtb_pl011_spi()`（仅当 `spi != 0` 且 `irq_res_name != NULL` 时附加 `RESOURCE_IRQ` + `RESOURCE_F_IRQ_LEVEL`）。
  - `clock_hz = s_a64_console_port.clock_hz`；若 `(s_a64_console_port.flags & UART_F_FW_CONFIGURED) != 0` 则附带 `PLATFORM_DEV_F_FW_CONFIGURED`。

### 3.3 启动时序与锁序验证

1. `init_serial()` / `pl011_init()`（早期启动）：注册 `uart_port` 到 `serial_core`，零堆分配、零 UDM 依赖。
2. `SUBSYS_PHASE_5`（x86_64）：`init_serial_irq()` 注册 IRQ4。
3. `SUBSYS_PHASE_6` (`SUBSYS_PHASE_STORAGE`)：
   - `device-boot` 初始化 `device_core`、`device_classes` 与 `platform` 总线；
   - `serial-udm`（依赖 `device-boot`）注册芯片 `platform_driver` 与控制台 `platform_device`，执行 `bus_bind_device()`，由 `probe()` 绑定 `DEVICE_CLASS_TTY` 与待发布节点 `"ttyS0"` / `"ttyAMA0"` / `"ttyMSM0"`。
4. `fs_boot_prepare()` → `devfs_init()` 注册 `/dev/serial` → `device_class_set_devfs_ready(true)` → `register_block_devices()` 调用 `device_class_publish_all()` 自动发布 `/dev/ttyS0` 或 `/dev/ttyAMA0` 或 `/dev/ttyMSM0`。
5. `tty_boot_init()` 注册 `/dev/tty` 与 `/dev/tty0`，`arch_console_input_attach()` 绑定输入中断/轮询。
6. **锁序**：`serial_udm_register_port()` 仅在启动阶段调用 UDM 锁（`device_core` → `s_class_lock`），不持 `serial_lock` 或 `port->tx_lock`；运行时 `/dev/ttyS0` 等节点的 `read`/`write` 仅经 `serial_core_read_byte()` / `serial_core_write()` 持端口 `rx_lock`/`tx_lock`，与 UDM 锁零嵌套。

### 3.4 静态边界门禁与文档更新

- `qemutests/driver_model_boundary_audit.py`：将 `kernel/driver/serial_udm.c` 与 `kernel/include/driver/serial_udm.h` 纳入 `serial_x86_leak` 与 `uart_hw_type_dispatch` 检查路径。
- 完成后同步更新 `docs/driver/driver.md`、`docs/roadmap.md`（核销 `VER-4` 并写入近期闭环索引）与 `docs/changelog.md`。

## 4. 验收标准

1. **新增宿主契约测试 `hosttests/cases/test_serial_udm.c`**（登记为 `drivers.serial.udm` 场景）：
   - 覆盖 `uart-ns16550`、`uart-pl011`、`uart-geni` 三款芯片通过 `compatible` 与 `acpi_hid` 匹配绑定；
   - 覆盖 `ops` 不匹配拒绝：经 `serial_udm_register_port()` / `bus_bind_device()` 返回 `-ENODEV`、状态 `DEV_FAILED` 且 `last_error == -ENODEV`（符合 `kernel/device/core.c` `bus_bind_device()` 契约）；
   - 覆盖 PIO/MMIO/IRQ 资源挂载、`DEVICE_CLASS_TTY` 延迟与即时发布、幂等重复注册、`shutdown`/`remove` 钩子；
   - 覆盖 `device_inspect_format()` 输出包含 `bus=platform class=tty driver=uart-... state=bound ... devfs=/dev/ttyS0`（及 `ttyAMA0`/`ttyMSM0`）与对应资源行（含 `res irq <N> flags=0x8 name=...`）；
   - 覆盖 `devfs_ops` 的 `read` / `write` / `poll`（含 `devfs_get_private(node) == NULL` 返回 `-ENODEV` / `POLLNVAL`）。
2. **双架构编译与宿主门禁**：
   - `python3 scripts/audit_libc_api.py --audit`
   - `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog test-driver-model-boundary test-host HOST_TEST_JOBS=4`
   - `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang lib kernel.bin`
   - `for p in qemu-virt rpi5 dragon-q8b; do TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=$p aarch64-uefi-kernel; done`
3. **双架构无头 QEMU 端到端验收**：
   - x86_64 QEMU：验证 `/proc/devices` 含 `name=uart-com1 bus=platform class=tty driver=uart-ns16550 state=bound ... devfs=/dev/ttyS0` 及 `res pio 0x3f8..0x3ff size=0x8`、`res irq 4 flags=0x8 name=com1-irq`，并验证向 `/dev/ttyS0` 写入能直接输出到串口且原有 `/dev/serial` 正常；
   - aarch64 QEMU：验证 `/proc/devices` 含 `name=uart-pl011-0 bus=platform class=tty driver=uart-pl011 state=bound ... devfs=/dev/ttyAMA0` 及 `res mmio 0x9000000..0x9000fff size=0x1000`、`res irq 33 flags=0x8 name=pl011-irq`，并验证向 `/dev/ttyAMA0` 写入能直接输出到串口且 `aarch64-pcie` / `aarch64-systest` 无回归。
