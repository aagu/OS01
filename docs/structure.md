# 项目结构

从[架构总览](architecture.md)了解启动和运行流程。修改代码前先读[开发约定](../AGENTS.md)。

## 源码入口

| 目录 | 职责 |
| --- | --- |
| [boot/uefi](../boot/uefi/) | UEFI 共用入口、架构钩子和内核加载器 |
| [shared](../shared/) | 引导器与内核共用的头文件和实现，包括 `boot_context` 与 ACPI 解析 |
| [kernel](../kernel/) | 内核子系统、驱动和内核自测 |
| [libc](../libc/) | 用户态 C 库、启动代码及内核使用的 `libk` |
| [libgfx](../libgfx/)、[libinput](../libinput/)、[libgui](../libgui/)、[libui](../libui/)、[libwm](../libwm/) | 2D 光栅化、物理输入解码、遗留 GUI 组件、声明式 UI/主题与窗口管理客户端库 |
| [user](../user/) | 原生程序，包括 `init`、动态链接器、终端、窗口管理器和 `ospkg` |
| [runtime](../runtime/) | 编译器运行时与自测 |
| [thirdpart](../thirdpart/) | posix-uefi、lwIP、uACPI 子模块和 musl 算法源码 |

## 内核分层

公共头文件位于 `kernel/include/<子系统>/`，对应实现位于 `kernel/<子系统>/`。体系结构相关接口放在 `kernel/include/arch/`，专用头文件和实现分别位于 `kernel/include/arch/<架构>/` 与 `kernel/arch/<架构>/`。用户态 ABI 见 [kernel/include/uapi](../kernel/include/uapi/)。

| 任务 | 从哪里读起 |
| --- | --- |
| 跟踪启动 | [kernel/core/main.c](../kernel/core/main.c) 编排初始化，[kernel/init](../kernel/init/) 启动用户态服务 |
| 接入设备 | [subsys](../kernel/subsys/) 注册子系统，[bus](../kernel/bus/) 和 [device](../kernel/device/) 组织设备，[driver](../kernel/driver/) 实现驱动 |
| 跟踪一次系统调用 | 从 `kernel/arch/<架构>/intr/` 进入 [syscall/dispatch.c](../kernel/syscall/dispatch.c)，按功能查找处理函数 |
| 排查调度与锁 | [sched](../kernel/sched/)、[sync](../kernel/sync/)、[percpu](../kernel/percpu/) |
| 处理缺页和映射 | [memory](../kernel/memory/) 与各架构的 `memory/` |
| 跟踪文件读写 | [fs](../kernel/fs/) 的 VFS 和具体文件系统，[block](../kernel/block/) 的块设备与缓存 |
| 排查终端输入 | [tty](../kernel/tty/) 的 TTY、PTY 和 [user/terminal](../user/terminal/) 的终端程序 |

## 构建、配置与测试

- 顶层 [Makefile](../Makefile) 选择 [profile](../mk/profiles/)，由 [mk/components](../mk/components/) 组织构建。产物和 sysroot 在 `build/<profile>/` 下。
- [config/packages](../config/packages/) 定义原生包，[config/image-sets](../config/image-sets/) 选择镜像内容。[tools/pkg](../tools/pkg/) 负责包解析、缓存和制镜。第三方用户程序由独立的 [os01-packages](https://github.com/aagu/os01-packages) 仓库提供配方。
- 宿主测试在 [hosttests](../hosttests/)，QEMU 集成测试在 [qemutests](../qemutests/)，内核和运行时自测分别在 [kernel/selftest](../kernel/selftest/) 和 [runtime/selftest](../runtime/selftest/)。
