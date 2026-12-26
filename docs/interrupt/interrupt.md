# 中断处理系统

x86_64 通过 IDT 和 APIC 或 PIC 处理外部中断。AArch64 使用异常向量表和 GIC。两者都将事件交给公共分派层，入口差异见[架构接口](../arch.md)。

## 中断系统架构

### 中断类型

1. **处理器异常（陷阱）**：由处理器内部事件触发，如除零错误、页错误等
2. **外部设备中断**：由外部硬件设备触发，如键盘、定时器等
3. **软中断**：由软件触发的中断

### 中断处理流程

架构入口保存现场、解码事件，再调用 `arch_intr_dispatch()`。控制器和设备处理程序负责确认中断。返回用户态前，内核按需执行延迟工作、调度和信号投递。

- x86_64 外部中断入口见 [irq_entry.c](../../kernel/arch/x86_64/intr/irq_entry.c)，向量分派见 [vector_dispatch.c](../../kernel/arch/x86_64/intr/vector_dispatch.c)。
- AArch64 异常入口见 [entry.S](../../kernel/arch/aarch64/intr/entry.S)，中断控制器见 [gic.c](../../kernel/arch/aarch64/intr/gic.c)。

## x86_64 中断入口

### 中断描述符表（IDT）

系统使用中断描述符表（IDT）来管理中断处理函数。IDT 是一个包含中断门、陷阱门和系统门的表，每个表项指向一个中断处理函数。

### 中断处理函数

#### 处理器异常处理

位于 `kernel/arch/x86_64/intr/trap.c` 中，处理各种处理器异常：

* `do_divide_error` - 除零错误
* `do_debug` - 调试异常
* `do_nmi` - 非屏蔽中断
* `do_int3` - 断点中断
* `do_overflow` - 溢出异常
* `do_bounds` - 边界检查异常
* `do_undefined_opcode` - 未定义指令
* `do_dev_not_available` - 设备不可用
* `do_double_fault` - 双重故障
* `do_coprocessor_segment_overrun` - 协处理器段溢出
* `do_invalid_TSS` - 无效 TSS
* `do_segment_not_present` - 段不存在
* `do_stack_segment_fault` - 栈段故障
* `do_general_protection` - 通用保护故障
* `do_page_fault` - 页错误
* `do_x87_FPU_error` - x87 FPU 错误
* `do_alignment_check` - 对齐检查
* `do_machine_check` - 机器检查
* `do_SIMD_exception` - SIMD 异常
* `do_virtualization_exception` - 虚拟化异常

#### 软中断处理

位于 `kernel/intr/softirq.c` 中，处理软中断。

## x86_64 中断门注册

当前推荐使用 `kernel/include/arch/x86_64/gate.h` 中的两步骤模式：
- `DEFINE_INTR_STUB(name, vector)` — 文件作用域宏，生成汇编跳板
- `REGISTER_INTR_HANDLER(name, vector, handler_fn)` — 运行时宏，存储 C 处理函数并安装 IDT 门
- `set_intr_gate_raw()` — 底层 API，**只接受汇编跳板**（不接受裸 C 函数）
- 通过 `generic_intr_dispatch(pt_regs*, vector)` 分发

异常门（`set_trap_gate`/`set_system_gate`）直接传递 `entry.S` 标签（以 `iretq` 结尾）— 安全可用。

## 设备中断注册

跨架构驱动使用 [arch/irq.h](../../kernel/include/arch/irq.h) 中的 `arch_irq_register_gsi()` 和 `arch_irq_unregister_gsi()`。x86_64 的注册和分派由 [irq.c](../../kernel/intr/irq.c) 管理。

```c
int32_t register_irq(uint32_t gsi, void *arg, irq_handler_fn handler,
                     uint64_t parameter, uint32_t flags, const char *irq_name);
```

- `gsi` 是全局系统中断号。控制器和向量由架构层选择。
- `IRQF_NO_AUTOEN` 只安装路由和处理函数。设备就绪后由调用方显式解除屏蔽。
- 共享中断使用 `register_irq_action()`，注销时将返回的句柄传给 `unregister_irq_action()`。
- PIC 从片的输入启用时同时打开主片 IRQ2 级联。最后一个从片输入关闭后才屏蔽级联。

启动顺序见[内核启动流程](../architecture.md#内核启动顺序)，TTY 输入路径见[中断与终端导读](tty-intr-reading-guide.md)。

## 注意事项

1. **中断处理函数应尽量简短**：中断处理函数执行时间过长会影响系统响应速度
2. **避免在中断处理函数中使用阻塞操作**：中断处理函数中不应调用可能阻塞的函数
3. **正确处理中断嵌套**：确保中断控制器正确处理嵌套中断
4. **及时发送 EOI 信号**：处理完中断后应及时发送 EOI 信号，否则会阻止后续中断

## 代码结构

* `kernel/intr/irq.c` - 外部中断注册与控制器管理
* `kernel/intr/arch_irq_hooks.c` - 架构中立 IRQ 转换/路由准备弱默认（`arch_irq_select_controller` 与 `arch_irq_dispatch` 为强制链接期契约，无 weak 桩）
* `kernel/intr/dispatch.c` - 跨架构无状态中断/异常分发入口
* `kernel/intr/softirq.c` - 软中断处理
* `kernel/arch/x86_64/intr/vector_dispatch.c` - x86_64 256 向量注册表与 `x86_handle_registered_irq` 直接分发
* `kernel/arch/x86_64/intr/trap.c` - 处理器异常处理
* `kernel/include/intr/interrupt.h` - 中断相关头文件
* `kernel/include/arch/x86_64/trap.h` - x86_64 架构陷阱相关头文件
