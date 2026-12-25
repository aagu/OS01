# 项目结构

本系统参考 osdev Wiki 中 [Meaty Skeleton](https://wiki.osdev.org/Meaty_Skeleton) 的项目结构来组织文件。

* `boot` — 系统启动相关代码（UEFI 引导程序）
* `shared` — 引导器与内核共用的 ABI 头与跨边界 freestanding 源（`shared/include/core/{bootinfo,boot_ext}.h`、`shared/include/arch/<arch>/`、`shared/src/acpi_parse.c`）；`boot/` 只能引用 `shared/`，不得引用 `kernel/`（`make test-static` 的 `test-boot-boundary` 门禁）
* `kernel` — 系统内核相关代码
* `libc` — 系统库函数（同时编译为 `libk` 供内核使用和 `libc` 供应用程序使用）
* `user` — 用户空间程序（init, spin, sigtest, poweroff, systest 等）
* `sysroot` — 系统根目录，用于安装头文件和库
* `config` — 配置文件（busybox.config.in、rootfs.mk 磁盘镜像清单、inittab*、busybox.overlay/）
* `hosttests` — 宿主测试代码和 mock
* `qemutests` — 测试脚本（run_test.py）
* `tools` — 构建工具（mkdisk — GPT 双分区磁盘镜像创建工具）
* `thirdpart` — 第三方依赖库（posix-uefi, busybox-1.36.1）
* `docs` — 文档

`libc` 内代码依据不同的编译指令，会编译为 `libk` 和 `libc` 两个库，共享部分代码。`libk` 由内核使用，`libc` 供应用程序使用。当前两者均已实现。

在 `kernel` 目录内，根据各文件的职责范围，大致分为以下几个子目录：

* `kernel/` — 内核主文件（main.c, printk.c, panic.c, log.c, trace.c, kallsyms.c）
* `intr/` — 中断处理相关（irq.c, softirq.c, dispatch.c, arch_irq_hooks.c, bad_event.c；x86 256 向量表位于 `arch/x86_64/intr/vector_dispatch.c`）
* `sync/` — 同步原语（mutex.c, completion.c, futex.c, wait.c）
* `arch/x86_64/` — 处理器体系架构相关（head.S, trap.c, entry.S, smp.c, subsys.c, subsys_percpu.c）
* `driver/` — 硬件驱动（keyboard, rtc, fb, gfx, logo, mouse, usb_devfs, usb_msc, usb_msc_bot, usb_hid_report, input_route, ahci, xhci, bga, serial_core, virtio_mmio）；x86-only 的 serial / pit / virtio-net / e1000 位于 `arch/x86_64/driver/`
* `include/` — 头文件，会和 lib 一起安装到 sysroot 中
* `memory/` — 架构中立内存管理（pmm.c, pmm_boot.c, slab.c, tlb.c, vm_area.c, mm.c, dump.c, aslr.c, user_stack_build.c）；x86 实现位于 `arch/x86_64/memory/`（vmm.c, brk.c, mmap.c, vma.c, uaccess.c, pmm_arch.c, pmm_reserve.c, fb_map.c, fb_mtrr.c）；aarch64 实现在 `arch/aarch64/memory/`。公共面只保留 TLB 广播协议与逻辑 VMA 位，详见 `docs/memory/memory.md`
* `time/` — 时间子系统（clocksource.c, tick.c, timer.c：时钟源/节拍/软件定时器）
* `arch/x86_64/intr/apic/` — APIC 子系统（acpi.c, lapic.c, ioapic.c, ipi.c, lapic_timer.c）
* `arch/x86_64/intr/pic_8259a.c` — 8259A PIC 控制器（APIC 已完全实现，位于 arch/x86_64/intr/apic/）
* `block/` — 块设备层（blockdev.c）
* `fs/` — 文件系统（vfs.c, fat.c, ext2.c, procfs.c, tmpfs.c, file.c, gpt.c, dcache.c, devfs.c, elf_layout.c, elf_load.c, elf_pie.c, poll.c, select.c）；x86-only 的 elf.c 位于 `arch/x86_64/fs/`，aarch64 侧 ELF 解析器位于 `arch/aarch64/fs/user_elf.c`
* `syscall/` — syscall 分派与 handler（dispatch.c 单张共享表；sys_native.c / sys_mm.c / sys_fs.c / sys_net.c / sys_proc.c / sys_resource.c / sys_time.c / sys_misc.c；`compat/` 为 Linux x86_64 ABI 兼容层）
* `sched/` — 调度器共享核心（core.c, signal.c, fair.c, balance.c, wait.c, kthread.c, accounting.c, resource.c, identity.c, diag.c, boot.c, boot_stdio.c）；x86-only 的 fork/exec/exit 生命周期位于 `arch/x86_64/sched/`
* `subsys/` — 子系统注册框架（subsys.c）
* `tty/` — 终端/TTY 子系统（tty.c, console.c, canon.c 行规程, pty.c PTY 主/从）
* `net/` — 网络子系统（net.c, socket.c, sys_arch.c — lwIP 适配）
* `acpi/` — ACPI/uACPI 核心（acpi_core.c, acpi_prt.c, acpi_crs.c, acpi_power.c, acpi_events.c, acpi_wq.c, acpi_iova.c, uacpi_osal.c）
* `device/` — UDM 驱动模型核心（core.c, class.c, boot.c, inspect.c, pm.c, devres.c, test_fault.c）
* `log/`、`random/` — 独立子系统（log.c；random.c CS.PRNG）
* `percpu/` — 每 CPU 数据结构（percpu.c）
* `selftest/` — 内核内自测试（KERNEL_SELFTEST=1：selftest.c, test_mutex.c …）

## 详细文件说明

### boot 目录
包含UEFI引导程序相关代码，使用posix-uefi编写，负责系统的启动和初始化工作。

### kernel 目录

#### kernel 子目录
* `main.c` - 内核主函数，系统启动的入口点
* `log.c` - 日志系统实现（log_set_level, _log_write）
* `kallsyms.c` - 内核符号表相关
* `panic.c` - 内核 panic 处理
* `printk.c` - 内核打印函数（color_printk, serial_printk）
* `trace.c` - 内核跟踪功能
* `hang.c` - 系统挂起函数

#### intr 子目录
* `irq.c` - 中断请求处理（register_irq）
* `softirq.c` - 软中断处理
* `dispatch.c` - 中断分发
* `wait.c` - 等待队列

#### arch/x86_64 子目录
* `head.S` - 内核入口，页表，GDT，IDT，TSS
* `entry.S` - 异常/中断/系统调用入口/退出
* `trap.c` - 异常处理 + do_system_call + do_signal_delivery
* `trampoline.S` - AP 启动（16→32→64 位）
* `smp.c` - SMP AP 引导（ap_entry, smp_boot_aps, INIT-SIPI-SIPI）
* `subsys.c` - 子系统注册（BSP 一次性 init）
* `subsys_percpu.c` - 每 CPU 子系统 init

#### driver 子目录
* `keyboard.c` - 键盘驱动（架构中立消费端；x86 `i8042.c` / `ps2_kbd.c` / `ps2_mouse.c` 位于 `arch/x86_64/driver/`）
* `input_route.c` / `input_ps2.c` - 输入路由与独占租约（PS/2 与 USB HID 共用）
* `mouse.c` / `mouse_proto.c` - PS/2 鼠标驱动与包解析
* `rtc.c` - 实时时钟驱动
* `thermal.c` - 架构中立 thermal 缓存与弱默认 hook（硬件采样后端位于 `arch/<arch>/cpu/thermal.c`）
* x86 专属硬件驱动（`serial.c`、`pit.c`、`virtio-net.c`、`e1000.c`、`i8042.c`、`ps2_kbd.c`、`ps2_mouse.c`）位于 `arch/x86_64/driver/`
* `fb.c` / `fb_state.c` / `fb_test.c` / `bga.c` - 帧缓冲、显示所有权协调器（含统一写入视图 `fb_write_begin/end`）与 Bochs DISPI 模式状态机（中立模式引擎在 `bga.c`，x86 I/O 端口后端在 `arch/x86_64/driver/bga.c`；`fb_copy_rgb32()` 的强实现按架构位于 `arch/<arch>/driver/fb_copy.c`）
* `gfx0` — 见 `driver/gfx.c`（架构中立）
* `usb_devfs.c` - USB devfs 属性发布
* `usb_msc.c` / `usb_msc_bot.c` - USB 大容量存储（SCSI 命令集 + BOT 分帧）
* `usb_hid_report.c` - USB HID Boot Protocol 报告解码（架构无关）
* `pci.c` - PCI 配置空间访问（位于 `arch/x86_64/bus/`）

#### memory 子目录
* `dump.c` - 内存转储功能
* `pmm.c` / `pmm_boot.c` - 物理内存管理（alloc_pages, free_pages；启动期保留）
* `slab.c` - 内存 slab 分配器（kmalloc, kfree）
* `vm_area.c` - 共享 VMA 列表原语（查找/有序插入/堆查找）
* `mm.c` - 共享 `mm` 与 `mmap_base`
* `tlb.c` - TLB 刷新与 shootdown 广播

> 架构私有的 VMM / VMA / mmap / brk / uaccess 位于 `arch/<arch>/memory/`，
> 公共面只导出 `tlb_shootdown()`；边界门禁见 `make mm-header-boundary`。

#### pic 子目录（`arch/x86_64/intr/`）
* `pic_8259a.c` - 8259A PIC 控制器驱动（为 PIT/键盘提供回退中断路由）

#### timer 子目录
* `timer.c` - 软件定时器实现（timer_init, add_timer, del_timer, do_timer）

#### apic 子目录（`arch/x86_64/intr/apic/`）
* `acpi.c` - ACPI 表解析（RSDP, MADT）
* `lapic.c` - LAPIC 初始化（per-CPU）
* `ioapic.c` - IOAPIC 初始化（外设中断路由）
* `ipi.c` - 核间中断（TLB shootdown 0x40, resched 0x41）
* `lapic_timer.c` - LAPIC 定时器（校准 + 每 CPU 100Hz 调度时钟）

#### block 子目录
* `blockdev.c` - 块设备层（block_device_register, block_device_read/write）

#### fs 子目录
* `vfs.c` - 虚拟文件系统
* `fat.c` - FAT32 文件系统驱动
* `ext2.c` - ext2 文件系统驱动
* `devfs.c` - 设备文件系统（arch-neutral，2026-11-18 随 VFS 门下沉到 `kernel/fs/`）
* `procfs.c` - 进程文件系统（/proc/<pid>/maps, /proc/<pid>/status, /proc/meminfo）
* `tmpfs.c` - 临时文件系统
* `elf_layout.c` - ELF 布局解析（arch-neutral）
* `elf_load.c` - `PT_LOAD` 逐页装载循环（arch-neutral；双架构复用页切片与文件字节读取）
* `elf_pie.c` - ET_DYN（PIE）校验：`PT_LOAD` 几何、`PT_DYNAMIC` 标签白名单、重定位记录与 SYMTAB/HASH 位置规则（arch-neutral；x86_64 经 VFS 读取、aarch64 经内存映像读取，各自只提供 `elf_pie_policy`）
* `elf.c` - ELF 加载器（x86-only，位于 `arch/x86_64/fs/`）
* `user_elf.c` - aarch64 ELF 解析器（位于 `arch/aarch64/fs/`）
* `file.c` - 文件描述符操作
* `gpt.c` - GPT 分区表解析
* `poll.c` - poll/ppoll 系统调用核心（do_poll_core）
* `select.c` - select/pselect6 系统调用（do_select_common 适配层）

#### sched 子目录
* `core.c` - 任务/线程管理 + EEVDF 调度器（O(log n) rbtree 可运行队列 + vruntime/deadline + SMP 负载均衡）
* `fair.c` - vruntime / deadline 计算
* `balance.c` - SMP 负载均衡
* `signal.c` - 信号投递与 handler
* `wait.c` - `do_waitpid` 与父子回收（双架构共享）
* `kthread.c` - 内核线程构造器
* `accounting.c` / `resource.c` / `identity.c` / `diag.c` - 记账、资源、身份与诊断

> x86-only 的 fork / exec / exit 生命周期位于 `arch/x86_64/sched/`。

#### subsys 子目录
* `subsys.c` - 子系统注册框架（register_subsys, subsys_init_all）

#### syscall 子目录
* `dispatch.c` - 单张共享 `syscall_table`（aarch64 用 `OS01_SYSCALL_A64_SUBSET` 隐藏未编入表项）
* `sys_native.c` / `sys_mm.c` / `sys_fs.c` / `sys_net.c` / `sys_proc.c` / `sys_resource.c` / `sys_time.c` / `sys_misc.c` - 按组分的 syscall handler
* `compat/` - Linux x86_64 ABI 兼容层（`table_x86_64.c` 编号映射 + `proc.c` 等 shim）

#### tty 子目录
* `tty.c` — TTY 子系统（tty_alloc, tty_read, tty_write, tty_push_input, tty_ioctl, get_dev_tty）
* `console.c` — VT100 CSI 终端模拟器（console_putchar, console_init, console_blink_tick）

### include 目录
包含系统头文件，P4 头文件拆分后**按子系统分类**，与 `kernel/<subsys>/` 源目录一一对称（统一在 `kernel/include/` 单一根解析，`#include <subsys/foo.h>`）：

* `core/` - 内核核心（bootinfo.h, panic.h, printk.h, debug.h, trace.h, smp.h, selftest.h, assert.h）
* `arch/` - arch-neutral facade（regs.h, user_layout.h 等）+ `arch/x86_64/`、`arch/aarch64/` 架构特定头文件（cpu.h, spinlock.h, bootinfo_x86.h, rtc.h …）；x86 专属的 `cpuid.h` / `msr.h` / `segment.h` / `apic.h` / `pic.h` / `gate.h` 与端口 I/O 的 `port_io.h` 位于 `arch/x86_64/`，aarch64 的用户布局头为 `arch/aarch64/user_layout.h`
* `driver/` - 驱动头文件（keyboard.h, serial.h, pit.h, rtc.h, ahci.h, pci.h, fb.h, bga.h, e1000.h, virtio-net.h, font.h, logo.h）
* `intr/` - 中断相关（interrupt.h, ipi.h, softirq.h, dispatch.h）；apic.h / pic.h 与 x86 256 向量分发已下沉到 `arch/x86_64/`
* `memory/`、`sched/`、`fs/`、`net/`、`tty/`、`sync/`、`time/`、`block/`、`log/`、`random/`、`percpu/`、`subsys/`、`selftest/` - 各子系统公开头（如 `memory/uaccess.h`、`memory/user_stack_build.h`、`fs/elf_load.h`、`selftest/sched_selftest_hooks.h`）
* `uapi/` - 用户态 ABI（syscall.h 等跨边界结构，变动需评估 ABI）
* `kernel.h`、`errno.h` - 顶层公共头

### sysroot 目录
系统根目录，用于安装编译好的头文件和库文件（libk.a, libc.a），模拟完整的系统环境。

### thirdpart 目录
包含第三方依赖（均通过 `.gitmodules` 浅克隆子模块或 `thirdpart/*.manifest` 固定版本）：
* `posix-uefi/` - UEFI 引导程序框架
* `busybox-1.36.1/` - BusyBox 用户空间工具
* `lwip/`、`mbedtls/` - 内核 TCP/IP 协议栈与加密/摘要库
* `dropbear/`、`dte/`、`doomgeneric/`、`tinycc/`、`sqlite3/` - SSH 服务、终端文本编辑器、Doom、自举 C 编译器与嵌入式数据库
* `zstd/`、`lz4/` - `ospkg` 压缩库
* `uacpi/` - uACPI 7.0.0 AML 解释器（`thirdpart/uacpi.manifest` 锁定 `f685f42`，由 `mk/components/uacpi.mk` 接入）

### user 目录
用户空间程序：
* `init.c` - PID 1 init 进程（解析 /etc/inittab → 4 阶段引导：SYSINIT→WAIT→ONCE→RESPAWN/ASKFIRST，fallback 硬编码默认）
* `spin.c` - 纯循环（测试退出码 42）
* `sigtest.c` - 信号测试
* `poweroff.c` - 关机程序（发送信号至 PID 1）
* `halt.c` - 停机程序
* `reboot.c` - 重启程序
* `systest.c` - 系统调用 E2E 测试
* `test_mmap.c`, `test_fork_mmap.c`, `test_cow.c` - 内存映射测试
* `smp_stress.c` - SMP 多核负载均衡压力测试
* `terminal.c` + `terminal_core.c/h` - 交互终端（PTY + framebuffer + busybox ash）
* `sh.c` - 简单 shell；`tetris.c` + `tetris_logic.c/h` - 俄罗斯方块（自托管演示，Task 6 迁移到 libgfx）
* `test_gfx.c` - libgfx 2D API ring-3 QEMU E2E 测试；`tetris_dump.c` - 调试用 fb 像素采样
* 网络测试：`nettest.c`、`socktest.c`、`udptest.c`、`ipaddr.c`（lwIP E2E）
* `crt0.S`、`linker.ld`、`sigreturn_trampoline.S` - 用户态启动/链接/信号 trampoline

### libgfx 目录（2026-09-30）
* `libgfx/gfx.h` - 公有 ABI（gfx_open / gfx_close / gfx_present + pixel/hline/vline/rect/fill_rect/line/sprite_blit/...）
* `libgfx/gfx.c` - 客户端生命周期：open/close/get_info/set_clip/present（ioctl 调用 + heap 上的私有像素缓冲）
* `libgfx/line.c` - clipped 2D primitives（pixel/hline/vline/rect/fill_rect + 整数 Bresenham line）
* `libgfx/sprite.c` - RGB32 sprite blit + 1-bpp mask blit
* `libgfx/internal.h` - 库私有 header（struct gfx_handle 布局 + clip state）— 不发布到 sysroot
* `libgfx/Makefile` - 静态库构建（profile TARGET_CC；install 到 `STAGING_DIR/libgfx/usr/{include,lib}`）
* 内核对应：`kernel/include/uapi/gfx.h`（UABI，唯一源）+ `kernel/driver/gfx.c`（`/dev/gfx0` 实现）
* 构建入口：`make lib`（仅 libgfx.a）/ `make user`（链 `-lgfx -lc` 的 tetris、test_gfx）
* 测试入口：`make test-qemu SUITE=gfx`（ring-3 全屏 256×256 视图 E2E）

### tools 目录
* `mkdisk.c` - GPT 双分区磁盘镜像创建工具（FAT32 ESP + ext2 rootfs）

### config 目录
* `busybox.config.in` / `busybox.overlay/` - BusyBox 构建配置模板与受控 overlay
* `dte/` / `dropbear/` / `tinycc/` / `sqlite3/` - 第三方用户态组件的静态配置、兼容层与最小补丁
* `profile` - 默认 `/etc/profile` 登录 shell 环境配置
* `rootfs.mk` - 磁盘镜像输入清单（dest=source:mode / busybox applet 项，image.mk 解析）

### hosttests / qemutests 目录
* `hosttests/` - 单元测试代码和 mock
* `qemutests/run_test.py` - 集成测试脚本

### docs 目录
项目文档。