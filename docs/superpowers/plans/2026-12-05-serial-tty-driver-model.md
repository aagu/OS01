# OS01 串口驱动与 TTY 链路微重构分期实施计划

> **对应设计文档**：[`docs/superpowers/specs/2026-12-05-serial-tty-driver-model-design.md`](../specs/2026-12-05-serial-tty-driver-model-design.md)  
> **基准**：`c27bdbdf`（master，2026-12-05）  
> **分支**：`feat/serial-tty-refactor`

## 分期总览

本重构拆为 4 个独立可验证的微阶段（Phase 1–4），每阶段保证双架构（`x86_64-clang`、`aarch64-clang`）编译通过且宿主测试全绿，不引入大爆炸改动。

### Phase 1：中立 UART 接口、串口核心与纯芯片驱动拆分（本轮执行）

**目标**：建立架构中立的 `uart_ops`/`uart_port` 与 `serial_core.c`，彻底拆开 PL011 与 GENI 的伪分发，抽离纯 16550A 驱动，清除中立头文件 `driver/serial.h` 中的 x86 `SERIAL_COM1` 泄漏。

**具体任务**：
1. 新增 `kernel/include/driver/uart.h`：定义 `struct uart_ops`、`struct uart_port`、端口标志位（`UART_F_FW_CONFIGURED` / `UART_F_CRLF_ON_LF` / `UART_F_POLL_NEEDED` / `UART_F_CONSOLE`）及 `serial_core_*` API。
2. 新增 `kernel/driver/serial_core.c`：
   - 实现静态端口注册表、默认控制台端口绑定；
   - 实现每端口 `tx_lock` 串行化输出（`serial_core_putc_unlocked` / `serial_core_putc` / `serial_core_write`）；
   - 实现统一 RX 环缓冲与 `serial_core_rx_drain()`、`serial_core_poll_all()`、`serial_core_read_byte()`、`serial_core_rx_available()`；
   - 提供 `serial_lock`、`write_serial()`、`write_serial_unlocked()`、`read_serial()`、`serial_received()`、`serial_set_tty()`、`serial_poll()` 兼容门面（委托给主控制台端口）。
3. 新增纯芯片驱动（全部位于中立 `kernel/driver/`，零架构头文件依赖）：
   - `kernel/driver/uart_ns16550.c` + `kernel/include/driver/uart_ns16550.h`：通过 `reg_read/reg_write/io_delay` 回调实现的纯 16550A 驱动；
   - `kernel/driver/uart_pl011.c` + `kernel/include/driver/uart_pl011.h`：纯 ARM PL011 驱动，不含任何 GENI 分支；
   - `kernel/driver/uart_geni.c` + `kernel/include/driver/uart_geni.h`：纯 QUPv3 GENI SE UART 驱动（保留既有 6 寄存器 RX 白名单与 4 字节打包缓存）。
4. 收敛平台胶水与构建接线：
   - `kernel/include/driver/serial.h` 移除 `#define SERIAL_COM1 0x3f8`（迁入 `kernel/arch/x86_64/driver/serial.c`）；
   - `kernel/arch/x86_64/driver/serial.c` 改为薄平台胶水：实例化 COM1 `uart_port` + PIO 回调，注册到 `serial_core`，仅保留 ISA IRQ4 注册与 `SUBSYS_INITCALL`；
   - `kernel/arch/aarch64/platform/pl011.c` 改为薄平台胶水：根据 DTB/ACPI SPCR 绑定 `uart_pl011_ops` 或 `uart_geni_ops` 到静态 `uart_port` 并注册到 `serial_core`（消除全部 `if (s_uart_type == AARCH64_UART_QCOM_GENI)` 分支），保留 `kputs`/`kputu`/`kputx` 与既有 `pl011_*` 过渡包装；
   - 移除 `kernel/arch/aarch64/platform/serial.c` 中的重复 `serial_lock`/`write_serial*`/`read_serial` 定义（由中立 `serial_core.c` 统一提供）；
   - 更新 `kernel/Makefile`（aarch64 显式源列表加入 `driver/serial_core.c`、`driver/uart_pl011.c`、`driver/uart_geni.c`、`driver/uart_ns16550.c`，移除 `arch/aarch64/platform/geni_uart.c` 与 `arch/aarch64/platform/serial.c`）与 `hosttests/mk/intr.mk`。
5. 新增宿主契约测试 `hosttests/cases/test_serial_core.c` 并注册到测试清单，验证多端口注册、RX 排空 + rearm、ring 满溢出边界、轮询调度与 `write_serial` 门面。

**Phase 1 验收标准**：
- `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang lib kernel.bin` 通过
- `for p in qemu-virt rpi5 dragon-q8b; do TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=$p aarch64-uefi-kernel; done` 全通
- `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog test-host HOST_TEST_JOBS=4` 全绿（含 `test_aarch64_geni_console`、`test_aarch64_rp1_console` 与新增 `test_serial_core`）
- `python3 scripts/audit_libc_api.py --audit` 与 `test-driver-model-boundary` 通过

### Phase 2：RX 轮询兜底与中断入口收敛

- 将 `kernel/arch/aarch64/platform/console.c` 的 `pl011_console_drain_rx()` 与 `aarch64_console_poll()` 迁移到 `serial_core_rx_drain()` + `serial_core_poll_all()`；
- `kernel/arch/x86_64/driver/pit.c` 与 `kernel/arch/aarch64/platform/time.c` 统一调用 `serial_core_poll_all()`；
- 清理 `pl011_*` 过渡包装符号（仅保留 `spi_test.c` 等真实 PL011 硬件测试所需接口）。

### Phase 3：TTY 后端解耦与中立 Console Sink

- 为 `tty_t` 引入 `struct tty_driver_ops` 与 `driver_data`，解除 `tty_write()` 对 `serial_lock` 的直接耦合；
- `tty_phys_ioctl()` 改为读取 `node->private_data`（回退 `get_dev_tty()`），支持多串口 TTY 注册；
- `kernel/tty/console.c` 引入 `struct console_sink` 并编入双架构内核，删除 `aarch64/platform/console.c` 底部空桩；
- 统一 `OPOST | ONLCR` 换行语义到 TTY 输出层与 early printk 层。

### Phase 4：边界门禁与文档闭环

- 在 `qemutests/driver_model_boundary_audit.py` 新增 `serial_x86_leak` 与 `uart_hw_type_dispatch` 静态审计规则；
- 更新 `docs/driver/driver.md`、`docs/roadmap.md` 与 `docs/changelog.md`；
- 完成双架构 QEMU 端到端串口交互回归。
