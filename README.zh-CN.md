# Craton (OS01)

[English](README.md) · 简体中文

Craton 是一个面向 **x86_64 和 AArch64** 的个人操作系统项目。它通过 UEFI 启动，可以在 QEMU 和树莓派 5 等硬件上运行。本仓库包含引导器、内核、C 标准库、动态链接器和原生用户程序。

两种架构共用内核入口 `kernel_main`。base 镜像启动后会进入 BusyBox ash 命令行。你可以通过 `/proc` 查看系统运行状态，用 `ospkg` 管理软件包。

## 在 QEMU 中启动

在 Debian 或 Ubuntu 上，安装构建工具和目标架构所需的 QEMU 模拟器。以下命令同时安装两种架构的模拟器，并初始化 Git 子模块。

```sh
sudo apt install build-essential git python3 curl clang llvm lld \
  dosfstools mtools e2fsprogs device-tree-compiler \
  qemu-system-x86 qemu-system-arm qemu-system-gui
git submodule update --init --recommend-shallow --jobs 4
```

在 OS01 仓库根目录下，根据目标架构任选一条命令运行。

```sh
make run                         # x86_64，QEMU q35，双核
make PROFILE=aarch64-clang run   # AArch64，QEMU virt，单核
```

`run` 目标默认启动完整集合 `compat`，构建过程会生成磁盘镜像 `build/<profile>/image/sets/compat/disk.img`，并在首次运行时获取 UEFI 固件。需要最小集合可显式传入 `IMAGE_SET=base`（单独执行 `make image` 时会构建到 `build/<profile>/image/disk.img`）。QEMU 会打开 GTK 窗口，并在当前终端显示串口输出。在 ash 提示符下运行 `cat /proc/platform`，即可查看当前启动的平台。

如果要从源码构建第三方软件包，请将 [os01-packages](https://github.com/aagu/os01-packages) 克隆到与 OS01 同级的目录，并通过 `PACKAGES_DIR` 将路径传给 Make。

```sh
git clone https://github.com/aagu/os01-packages.git ../os01-packages
make PACKAGES_DIR=../os01-packages run
```

构建时也可以使用缓存的软件包或 `build/<profile>/p-candidates/` 中的预构建产物。如何指定固件、在无图形界面的环境中运行，以及为特定开发板制作镜像，详见[构建指南](docs/build/build.md)。

## 选择镜像

[镜像集合](config/image-sets/)决定磁盘中安装哪些程序和服务。`run` 目标默认使用 `compat`，普通 `image`/`disk.img` 构建和测试默认使用 `base`。例如，运行 `make IMAGE_SET=desktop run` 会直接进入图形终端。

| 镜像集合 | 提供的功能 |
| --- | --- |
| `base`（`image` 默认） | BusyBox ash、libc 和 `ospkg` 包管理器 |
| `compat`（`run` 默认） | 全量包：`base` 加上桌面、TinyCC、Dropbear SSH、游戏、应用、测试程序、sqlite3、dte 和 bugreport |
| `desktop` | 图形终端和窗口管理器 |
| `dev` | TinyCC，可在 Craton 中编译 C 程序 |
| `ssh` | Dropbear SSH 服务器 |
| `games` | 俄罗斯方块和 Doom。游戏数据要求见 [Doom 指南](docs/games/doom.md)。 |

## 了解系统

- [启动与架构](docs/arch.md) — 两种架构的 UEFI 引导器都通过 `boot_context` 向内核传递启动信息。各架构的专用接口负责 CPU 初始化、中断处理和设备发现。
- [调度](docs/sched/scheduler.md) — EEVDF 调度器为每个 CPU 维护独立的运行队列，并在 CPU 之间均衡负载。
- [虚拟内存](docs/memory/cow-mmap.md) — `fork` 后，父子进程共享内存页，直到一方写入时才复制相应的页。用户程序可以用 `mmap` 映射内存，用 `mprotect` 修改访问权限。
- [文件系统](docs/fs/filesystem.md) — GPT 磁盘上的 ext2 根文件系统挂载在 `/`，FAT32 格式的 EFI 系统分区挂载在 `/boot`。VFS 还支持 tmpfs、devfs 和 procfs。
- [网络](docs/net/network.md) — 用户程序通过套接字接口使用 lwIP 协议栈和网络驱动。
- [图形](docs/gui/gui.md) — 终端通过伪终端运行 ash。窗口管理器可以在本地显示应用窗口，也可以将画面传输到宿主机上的查看器。

想从源码入手，可以先读[源码目录指南](docs/structure.md)，也可以按主题浏览[文档索引](docs/README.md)。项目文档以中文为主。

## 测试与调试

```sh
make lib                              # 首次检出后先准备 sysroot
make test-host                        # 宿主测试
make test-static                      # 静态检查
make test-qemu SUITE=phase-0          # x86_64 引导冒烟测试
make PROFILE=aarch64-clang test-aarch64 MODE=boot-contract
make debug                            # 暂停 x86_64 QEMU，等待 GDB 连接到 1234 端口
```

更多测试目标和示例见[测试规范](docs/testing/testing-policy.md)和[调试指南](docs/debug/debug.md)。

## 许可证

Craton 采用 [MIT 许可证](LICENSE)。第三方组件各自遵循其许可证。[Git 子模块](.gitmodules)包括 lwIP、posix-uefi 和 uACPI。[musl 算法清单](thirdpart/musl-libc-algorithms.manifest)记录了引入的 libc 代码来源。

[软件包锁定文件](config/packages.lock)列出了外部软件包。BusyBox 和 DoomGeneric 是采用 GPL 许可证的独立程序，在包含它们的镜像中与内核一同分发。各软件包的许可条款见[软件包配方](https://github.com/aagu/os01-packages/tree/main/packages)。

## 参考资料

- [《一个64位操作系统的设计与实现》](https://www.ituring.com.cn/book/2450)
- [OSDev Wiki](https://wiki.osdev.org/Main_Page)
