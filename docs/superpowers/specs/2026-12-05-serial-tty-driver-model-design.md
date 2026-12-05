# OS01 串口驱动与 TTY 链路微重构及统一驱动模型（UDM）演进设计

> **基准**：`c27bdbdf`（master，2026-12-05）  
> **日期**：2026-12-05  
> **范围**：串口驱动架构中立化、TTY/Console 链路解耦、ARCH-9 二期统一驱动模型（UDM）长期演进

## 1. 背景与现状诊断

在完成中立目录归位第二轮（`c27bdbdf`）与 Dragon Q8B GENI SE UART 轮询 RX 闭环（`5f828d6d`）后，OS01 的串口与 TTY 链路暴露出五类结构性耦合：

1. **硬件驱动充当伪分发器**：`kernel/arch/aarch64/platform/pl011.c` 存在多处 `s_uart_type == AARCH64_UART_QCOM_GENI` 分支，将 PL011 硬件寄存器实现与 GENI UART 路由混在一起；`kernel/arch/aarch64/platform/console.c` 仍以 `pl011_rx_pending()` / `pl011_dr_read()` / `pl011_rx_rearm()` 的命名驱动 GENI，违背 ARCH-9 禁止按硬件枚举分派的原则。
2. **中立串口层空心化与双架构重复**：
   - `kernel/include/driver/serial.h` 暴露了 x86 I/O 端口宏 `#define SERIAL_COM1 0x3f8`；
   - `kernel/arch/x86_64/driver/serial.c` 自行实现 `serial_rx_ring[256]`、`serial_tty`、`serial_lock`、`serial_poll()`，并在 `serial_handler` 与 `serial_poll` 中重复 RX 排空循环；
   - `kernel/arch/aarch64/platform/serial.c` 仅为薄桩，没有环缓冲与 `serial_poll()`，而 `aarch64/platform/console.c` 另行维护 `console_tty`、`console_rx_poll_needed` 与 `aarch64_console_poll()`；
   - 100 Hz 轮询兜底在 x86 (`pit.c -> serial_poll()`) 与 aarch64 (`time.c -> aarch64_console_poll()`) 各自维护。
3. **TTY 与串口锁强耦合及全局单例绑定**：
   - `kernel/tty/tty.c` 的 `tty_write()` 直接持有全局 `serial_lock`，将所有 TTY 写入与串口锁绑定，并迫使 `console_putchar()` 与 `printk.c` 维护隐式的 `Pos.lock` / `serial_lock` 锁序；
   - `tty_phys_ioctl()` 忽略 `node` 参数、硬编码 `get_dev_tty()`，阻塞多串口 TTY（`/dev/ttyS*`、`/dev/ttyAMA*`、未来 USB-CDC）接入；
   - `kernel/tty/console.c` 仅编入 x86_64，aarch64 通过 5 个空桩绕过，无法复用通用帧缓冲文本控制台。
4. **换行转换层级错位**：`pl011_putc()` 在最底层 UART 驱动里硬编码 `\n -> \r\n`，而 x86 `write_serial_unlocked()` 不做转换；`tty_t` 虽有 `term.c_oflag`（`OPOST | ONLCR`），但输出路径未统一处理。
5. **设备模型停留在 PCI 单总线**：`kernel/device/device.h` 与 `kernel/device/boot.c` 尚未抽象出 `bus_type`、资源表与通用设备类，非 PCI 外设（Platform UART、VirtIO-MMIO、USB 外设、未来 I2C/SPI/GPIO）仍以零散 initcall 接入。

## 2. 设计目标与硬性约束

### 2.1 设计目标

- **纯芯片驱动架构中立**：16550A、PL011、QUPv3 GENI SE UART 各自作为独立中立驱动位于 `kernel/driver/`，实现统一 `struct uart_ops`，不含 TTY、全局锁、环缓冲或硬件类型分派。
- **串口核心与轮询单一真源**：由 `kernel/driver/serial_core.c` 统一管理端口注册、每端口 `tx_lock`、RX 环缓冲、`serial_core_rx_drain()` 与 `serial_core_poll_all()`。
- **TTY / Console 后端解耦**：引入 `struct tty_driver_ops` 与多 sink `console_sink`，解除 `tty_write()` 对 `serial_lock` 的直接耦合，支持多实例串口 TTY。
- **衔接长期统一驱动模型（UDM）**：数据结构与生命周期语义与 `kernel/device/device.h` 保持对齐，使串口/TTY 成为 ARCH-9 二期的首个非 PCI 设备类样板。

### 2.2 必须保留的底层契约

1. **零堆分配的 Early Console 路径**：MMU/PMM/Slab 初始化前（`arch_early_init`、`boot/main.c`）及 NMI/异常诊断路径（`x86_64/intr/fault_probe.c`）必须能直接调用静态 `struct uart_port` 的无锁 `putc_polled`，且满足 `-Wframe-larger-than=512` 栈帧审计。
2. **固件配置继承语义**：对 `BOOT_CONTEXT_CONSOLE_FIRMWARE_CONFIGURED`（RPi5 RP1 header、Dragon Q8B SPCR）严格保留既有寄存器白名单，不覆盖固件时钟/引脚/波特率配置。
3. **兼容门面平滑迁移**：Phase 1–2 期间保留 `write_serial()`、`write_serial_unlocked()`、`read_serial()`、`serial_lock` 兼容符号，避免一次性扰动 `printk.c`、`log.c`、`devfs.c` 及全部宿主测试 mock。
4. **双架构编译与宿主测试零回归**：`kernel/driver/*.c` 必须同时在 `x86_64-clang` 与 `aarch64-clang` 下无告警通过，严禁引入 `<arch/io.h>`、`<intr/apic.h>` 等单架构头文件。

## 3. 目标分层架构

### 3.1 Layer 1：架构中立 UART 抽象与串口核心

新增头文件 `kernel/include/driver/uart.h` 与实现 `kernel/driver/serial_core.c`：

```c
struct uart_port;

struct uart_ops {
    void (*init)(struct uart_port *port);
    void (*putc_polled)(struct uart_port *port, char c);
    bool (*rx_pending)(struct uart_port *port);
    int  (*rx_getc)(struct uart_port *port);   /* >=0 byte, <0 none */
    void (*rx_arm)(struct uart_port *port);    /* optional (GENI START_READ) */
    void (*rx_rearm)(struct uart_port *port);  /* optional (GENI drain tail) */
    int  (*irq_rx_enable)(struct uart_port *port, uint32_t flags);
    int  (*irq_rx_mask)(struct uart_port *port);
    void (*irq_clear)(struct uart_port *port);
};
```

关键字段设计（`struct uart_port`）：
- **身份与硬件访问**：`const char *name`、`uint32_t flags`（`UART_F_FW_CONFIGURED`、`UART_F_CRLF_ON_LF`、`UART_F_POLL_NEEDED`、`UART_F_CONSOLE`）、`void *base`（或 `uintptr_t io_base`）、`uint32_t clock_hz`、`uint32_t baud_rate`、`const struct uart_ops *ops`、`void *priv`（芯片私有状态，例如 GENI 的 4 字节打包字缓存）。
- **并发与数据面**：`spinlock_T tx_lock`、`char rx_ring[256]`、`volatile uint32_t rx_head` / `rx_tail`、`struct tty_struct *tty`。
- **寄存器访问注入**：对于 `ns16550` 等同时支持 PIO 与 MMIO 的芯片，由平台在 `struct uart_ns16550_cfg` 中提供 `reg_read(port, reg)` / `reg_write(port, reg, val)` / `io_delay(port)` 回调，彻底消除中立代码对 `arch_inb`/`arch_outb` 的依赖。

核心 API（`serial_core.c`）：
- `serial_core_register_port(struct uart_port *port)`：将静态或动态 `uart_port` 纳入固定上限（`SERIAL_MAX_PORTS = 8`）的端口表，幂等保护。
- `serial_core_set_console_port(struct uart_port *port)` / `serial_core_console_port(void)`：设置/查询当前系统主串口，同时为 `write_serial()` / `write_serial_unlocked()` / `read_serial()` / `serial_received()` 提供统一后端。
- `serial_core_putc_unlocked(struct uart_port *port, char c)` / `serial_core_putc(struct uart_port *port, char c)` / `serial_core_write(struct uart_port *port, const char *buf, size_t len)`：统一处理 `port->tx_lock` 串行化与 `UART_F_CRLF_ON_LF`（仅在未由上层 TTY 转换的 early/printk 路径按需生效）。
- `serial_core_rx_drain(struct uart_port *port)`：唯一 RX 排空实现——循环 `ops->rx_pending` + `ops->rx_getc`，推入 `port->rx_ring`（供 `/dev/serial`）并若 `port->tty` 非空则调用 `tty_push_input(port->tty, c)`，结束后若 `ops->rx_rearm` 非空则调用。
- `serial_core_poll_all(void)`：遍历所有已注册且带 `UART_F_POLL_NEEDED` 标志的端口调用 `serial_core_rx_drain()`。

### 3.2 Layer 2：纯芯片驱动与薄平台胶水

- `kernel/driver/uart_ns16550.c`：纯 16550A 实现（8N1、FIFO、DLAB、LSR、IER/IIR/MCR），通过 `uart_ns16550_io_ops` 访问寄存器。x86_64 平台提供 `COM1 (0x3f8)` 的 PIO 回调与 IRQ4 注册；未来 MMIO 16550 平台只需提供 MMIO 回调。
- `kernel/driver/uart_pl011.c`：纯 ARM PL011 实现（`DR`/`FR`/`IBRD`/`FBRD`/`LCR_H`/`CR`/`IMSC`/`ICR`），**零 GENI 引用**。
- `kernel/driver/uart_geni.c`：纯 Qualcomm QUPv3 GENI SE UART 实现（保持现有 6 寄存器 RX 白名单、4 字节打包字缓存、`UART_START_READ` 装填与重装语义），直接暴露 `uart_geni_ops`。
- 平台层（`kernel/arch/x86_64/driver/serial.c`、`kernel/arch/aarch64/platform/pl011.c`、`kernel/arch/aarch64/platform/console.c`）仅保留：
  1. 早期基址/固件配置探测（DTB / ACPI SPCR / x86 COM1）；
  2. 绑定芯片 `uart_ops` 到静态 `uart_port` 并注册到 `serial_core`；
  3. 中断控制器路由（x86 IOAPIC IRQ4、aarch64 GIC SPI、RPi5 RP1 MSI-X）及回退置位 `UART_F_POLL_NEEDED`。

### 3.3 Layer 3：TTY 后端抽象与 Console Sink 解耦（Phase 3）

- 在 `kernel/include/tty/tty.h` 引入 `struct tty_driver_ops`（`write`、`set_termios`、`get_winsize`）和 `void *driver_data` 挂到 `tty_t`。
- `tty_write()` 移除直接 `spin_lock_irqsave(&serial_lock)`，改为在输出管线执行 `OPOST | ONLCR` 后分发至 `tty->ops->write()`；并发锁由后端各自持有。
- `tty_phys_ioctl(node, cmd, arg)` 优先从 `node->private_data` 获取 `tty_t *`，实现多串口 TTY（`/dev/ttyS0` 等）与 `/dev/tty0` 并存。
- `kernel/tty/console.c` 抽象 `struct console_sink` 链表（串口 sink + 帧缓冲文本 sink），双架构共用同一份实现，移除 `aarch64/platform/console.c` 的 5 个空桩和 `kernel/Makefile` 的单架构排除特例。

### 3.4 Layer 4：静态边界门禁（Phase 4）

扩展 `qemutests/driver_model_boundary_audit.py`：
- `serial_x86_leak`：禁止 `kernel/include/driver/serial.h`、`kernel/include/driver/uart.h` 与 `kernel/driver/serial_core.c`、`kernel/driver/uart_*.c` 出现 `SERIAL_COM1`、`0x3f8`、`arch_inb`/`arch_outb`、`<arch/io.h>`。
- `uart_hw_type_dispatch`：禁止 `kernel/driver/uart_*.c` 与 `kernel/tty/` 出现 `s_uart_type`、`aarch64_uart_is_geni` 等硬件类型分派模式。

## 4. 长期演进：统一驱动模型（ARCH-9 二期 / UDM）

本次串口与 TTY 微重构作为 OS01 统一驱动模型（Unified Driver Model, UDM）的首个非 PCI 示范，长期按四阶段演进（同步录入 `docs/roadmap.md`）：

| 阶段 | 核心能力 | 覆盖外设与收益 |
|---|---|---|
| **UDM-1 核心对象与资源模型** | 扩展 `struct device`（`bus`/`driver`/`class`/`parent`/`children`/引用计数/`struct resource[]`）；抽象 `struct bus_type` 与通用 `device_boot_init()` 协调器 | 消除 `kernel/device/boot.c` 对 PCI 的硬编码，统一 MMIO/PIO/IRQ/DMA 资源表达 |
| **UDM-2 多总线并网** | 将现有 PCIe 适配为 `bus_type`；新增 Platform 总线（消费 DTB `compatible` + ACPI `HID`/SPCR/MCFG）、USB 总线（`usb_driver` 按 Class/SubClass/Protocol 匹配）、VirtIO 总线（统一 MMIO 与 PCI 传输层） | PL011/GENI/GIC/RP1、USB HID/MSC/CDC/Net/Audio、VirtIO-blk/net/console/gpu/input 跨架构一套驱动复用 |
| **UDM-3 设备类与自动发布** | 规范五大设备类：`tty/serial`、`block`、`net`、`input`、`display/gfx`；由类核心统一注册 `devfs` 节点并暴露设备树只读快照 | 消除驱动散落注册 `devfs` 的耦合，直接支撑路线图“根设备诊断快照（Inspect 风格）” |
| **UDM-4 热插拔与电源管理** | 基于现有 `device_quarantine` 演进为引用计数 + `remove()` 安全拔出；沿设备树调度 `suspend()`/`resume()` | 解决 USB 热拔插已打开 fd 悬空问题，支撑路线图 P4 的 ACPI S3 休眠与唤醒 |
