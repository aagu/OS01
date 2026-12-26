# 系统架构总览

OS01 通过 UEFI 启动。x86_64 与 AArch64 共用引导流程、内核入口和用户态接口。平台差异由[架构接口](arch.md)封装。

## 从固件到命令行

```text
UEFI → BOOTX64.EFI / BOOTAA64.EFI
     → kernel.bin / kernel.elf + boot_context
     → 架构入口与早期页表 → kernel_main
     → 设备、根文件系统、控制台、多核调度
     → /bin/init → /etc/inittab → BusyBox ash（base）
```

[引导流程](boot/boot.md)说明固件交接、内存图和 ABI。[镜像集合](build/build.md#镜像集合image_set)决定用户态程序和服务。

## 内核如何处理请求

- **进程与内存**。每个 CPU 有独立的 EEVDF 运行队列。[调度器](sched/scheduler.md)选择可运行任务，[虚拟内存](memory/cow-mmap.md)负责地址空间、缺页和写时复制。
- **中断与系统调用**。架构入口保存寄存器，公共层处理[中断](interrupt/interrupt.md)或分派[系统调用](syscall/syscall.md)。返回用户态前处理调度和[信号](signal/signal.md)。
- **设备与文件**。[子系统注册](subsys/subsys.md)按依赖初始化驱动。[VFS](fs/filesystem.md)将文件操作分派给具体文件系统，块设备层提供磁盘访问。
- **用户态**。[libc](libc/libc.md)提供系统调用封装，动态链接器加载共享库。[网络](net/network.md)和[图形](gui/gui.md)程序分别通过套接字和设备接口访问内核。

## 内核启动顺序

[共享入口](../kernel/core/main.c)校验 `boot_context` 和必需扩展记录后，按以下顺序调用 `arch/boot.h` 声明的钩子。

2. `arch_early_init(bootctx)` — framebuffer Pos, IDT/vectors, serial, EFER NXE.
3. `arch_boot_memory(bootctx)` — PMM, VMM, FB remap, early logo.
4. `arch_pre_subsys_selftest(bootctx)` — 内核早期自测（如开启）。
5. `arch_boot_controllers(bootctx)` — 控制器注册与 Phase 3 (`SUBSYS_PHASE_CONTROLLERS`) 启动。
6. `arch_boot_percpu()` — BSP per-CPU 初始化（x86 MADT / ARM MPIDR），发布 `num_cpus`，激活 `this_cpu()`。
7. `arch_boot_devices(bootctx)` — Phase 4 时间源初始化与校准、打开 runtime window、Phase 5 设备 IRQ、Phase 6 存储与设备发现。
8. **Checkpoint `ARCH_BOOT_CHECK_DEVICES`** — 校验 BSP 本地中断状态、控制器/时间源就绪、设备引导摘要，输出 `[boot-4] checkpoint=devices status=ok`。
9. `random_init(arch_boot_context_virt(bootctx))` — CSPRNG seed (BSP, once)。
10. `fs_boot_prepare()`（含 `devfs_publish_deferred()` 自动刷出 `pci_devfs` / `usb_devfs` / `fan` 延迟发布器） → `pty_init()` → `arch_boot_device_nodes()` → `fs_boot_mounts()` → `tty_boot_init()` → `fs_boot_probe_devfs()` — VFS / devfs / PCI & USB & fan 设备节点 / chrdevs / mounts / console TTY / `/dev/null` smoke probe。根挂载、console TTY 与 PTY 缺失触发 `boot_failure_stop` 停机。
11. `arch_boot_smp_prepare()` — 调度器 accounting 发布，准备多核时钟源。
12. **Checkpoint `ARCH_BOOT_CHECK_PRE_SMP`** — 校验单核 tick 独占递送、调度器 accounting 就绪，输出 `[boot-4] checkpoint=pre-smp status=ok`。
13. `arch_boot_aps()` — 启动 APs，并在 BSP 上为每个发现的 CPU 执行 `subsys_prepare_cpus()`。
14. `arch_boot_runtime()` — 时钟与中断运行期放行，输出 runtime 证据。
15. **Checkpoint `ARCH_BOOT_CHECK_RUNTIME`** — 校验全局就绪能力，输出 `[boot-4] checkpoint=runtime status=ok`。
16. 自测构建执行 `selftest_run_all()` 和 `arch_post_smp_selftest()`。

## 首个用户任务

`kernel_start_userspace()` 在调度器启动前准备空闲任务并关闭 VFS 引导窗口。

- 阶段 1：开启创建窗口 `sched_boot_creation_begin()`，初始化 `futex_init()` 与 `console_init()`。
- 阶段 2：执行架构准备 `arch_sched_boot_prepare()`、`init_mm` 段基址初始化与 `sched_boot_publish_idle()`。
- 阶段 3：构建 idle 任务标准 I/O（`sched_boot_prepare_stdio`）。
- 阶段 4：结束 VFS 引导 `vfs_end_bootstrap()`，输出 `[boot-5] vfs-runtime`。
- 阶段 5：发布用户态首个任务 `spawn_user_task("/bin/init", NULL)`（PID 1，在 `task_list_lock -> rq_lock` 下重检准入并原子入队），输出 `[boot-5] init-created pid=1`。
- 阶段 6：执行自测创建探针并准备启动后台服务 `boot_services_prepare()`（lwIP 网络线程）。
- 阶段 7：置 `current->state = TASK_RUNNING`，启动调度器 `sched_boot_start()`（闭合创建窗口，输出 `[boot-5] runtime-ready window=closed`）。
- 阶段 8：启动运行期后台服务 `boot_services_start()`（thermal worker），执行 late selftests，调用 `arch_sched_boot_idle()` 进入架构 idle 循环。
