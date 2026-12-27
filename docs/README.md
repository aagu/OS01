# OS01 文档

第一次运行系统可以从[中文 README](../README.zh-CN.md)或 [English README](../README.md)开始。阅读源码时，先看[项目结构](structure.md)和[架构总览](architecture.md)，再按下表查找具体接口。开发约定见 [AGENTS.md](../AGENTS.md)。

## 构建、运行与排查

| 任务 | 文档 |
| --- | --- |
| 安装依赖、编译内核、选择镜像 | [构建指南](build/build.md) · [镜像集合](build/build.md#镜像集合image_set) · [工具链](build/toolchain.md) |
| 添加构建目标或用户程序 | [构建系统](build/harness.md) · [用户程序与 SDK](build/user.md) |
| 运行测试、定位失败 | [测试入口](build/build.md#测试入口) · [测试套件](testing/suites.md) · [调试指南](debug/debug.md) · [日志规范](log/log.md) |
| 新增用例、维护审计 | [测试规范](testing/testing-policy.md) · [审计处置与豁免](testing/audit-dispositions.md) · [调度 tick 串口判定](testing/sched-tick-serial-tear.md) |

## 内核与用户态

| 主题 | 文档 |
| --- | --- |
| 启动与平台 | [UEFI 引导](boot/boot.md) · [架构接口](arch.md) · [跨边界符号与 ABI](arch/cross-boundary-symbols.md) · [子系统注册](subsys/subsys.md) |
| 内存 | [物理与虚拟内存](memory/memory.md) · [写时复制与 mmap](memory/cow-mmap.md) · [AArch64 跨核地址空间同步](memory/aarch64-ipi-mm-quiesce-spec.md) |
| 任务与时间 | [调度器](sched/scheduler.md) · [调度复杂度](sched/scheduler-complexity.md) · [多核启动与 IPI](smp/smp.md) · [定时器](time/timer.md) |
| 中断与进程 | [中断](interrupt/interrupt.md) · [系统调用](syscall/syscall.md) · [信号](signal/signal.md) |
| 文件与网络 | [文件系统](fs/filesystem.md) · [I/O 多路复用](fs/io-multiplexing.md) · [网络与套接字](net/network.md) |
| 随机数 | [架构熵源接口](arch/entropy-source-facade.md) · [熵质量与随机池](random/entropy-quality.md) |
| 用户程序 | [libc](libc/libc.md) · [ospkg 包管理](ospkg/README.md) · [图形、终端与窗口管理](gui/gui.md) · [GUI-6 Craton 设计总纲](gui6/GUI-6_MASTER_DESIGN.md) · [Doom 移植](games/doom.md) |

### 按调用路径读源码

- [中断与终端输入](interrupt/tty-intr-reading-guide.md)
- [系统调用与陷阱](syscall/trap-reading-guide.md)
- [调度与任务切换](sched/scheduler-reading-guide.md)
- [VFS 与内存管理](memory/vfs-memory-reading-guide.md)

## 驱动与实机验证

从[驱动总览](driver/driver.md)和[硬件接入指南](driver/bringup-guide.md)开始。设备测试按场景查阅。

- [AArch64 USB 引导](driver/aarch64-usb-boot-qualification.md)
- [USB HID 输入](driver/usb-hid-qualification.md)
- [USB 热插拔](driver/usb-hotplug-hw-regression.md)
- [ACPI AML](driver/acpi-aml-hw-regression.md)

## 进度与历史资料

[路线图](roadmap.md)列出待办和进行中的工作，[变更记录](changelog.md)按日期记录已完成的工作。[开发过程文档](superpowers/)保存设计、计划与验证报告。

[历史归档](archive/)按用途收录过时材料。归档保留原文，涉及的代码路径和命令以现行指南为准。

| 资料 | 位置 |
| --- | --- |
| 交接与排障 | [交接记录](archive/handoffs/) · [调试日志](archive/debugging/) · [AArch64 实机与平台验证](archive/aarch64/) |
| 调研与设计 | [评估报告](archive/assessments/) · [设计决策](archive/design/decisions.md) · [实施计划](archive/plans/) · [熵源调研和测试](archive/random/) |
| 旧版文档 | [ospkg v1](archive/ospkg-v1/) · [专题文档旧版](archive/legacy/) · [历史评审](archive/review/) |
