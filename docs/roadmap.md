# OS01 优化路线图

> **基准**：`d37da7f8`（master，2026-12-25）　**日期**：2026-12-25

本文件**只列未完成 / 进行中**的规划项，且只保留**状态与指针**——每个缺口的现状、证据、文件行号与剩余范围记在专题文档里。已完成工作见 [`changelog.md`](changelog.md)，近期闭环条目另见本文件末尾的「近期闭环索引」，文档全景见 [`README.md`](README.md)。

**专题底账**（改代码前先读对应文档）：[`arch.md`](arch.md)（aarch64 能力齐平）· [`syscall/syscall.md`](syscall/syscall.md)（P5）· [`gui/gui.md`](gui/gui.md)（P3）· [`driver/driver.md`](driver/driver.md)（P4 + aarch64 USB/显示/网卡）· [`net/network.md`](net/network.md)（lwIP + 网卡驱动）· [`build/build.md`](build/build.md)（P1 插桩）· [`libc/libc.md`](libc/libc.md) · [`signal/signal.md`](signal/signal.md) · [`fs/filesystem.md`](fs/filesystem.md) · [`testing/testing-policy.md`](testing/testing-policy.md)

## 待办总览

| 优先级 | 主题 | 未完成项 | 备注 |
|-------|------|---------|------|
| **P0** | 工程与测试基础设施 | 0 | — |
| **P1** | 安全加固 | 0 | — |
| **P2** | aarch64 适配 | 4 | 能力齐平 3（[网络栈后续](#aarch64-网络栈接入) / PCIe 二期 / E2E 套件）· 真机阻断 1（GICv2 Group 1 交接取证——仅余 RPi5 侧；Q8B 实为 GICv3，不适用本项） |
| **P3** | GUI | 3 | 优化验证 2（可选能力、wm-viewer 窗口装饰圆角/直角不一致）+ aarch64 GUI 栈 1（GUI-4/5/6 与 WB-4 帧时序/surface-layer 生命周期/归档审计均已闭环；余可选解码库与 E2E 套件 aarch64 化） |
| **P4** | 硬件适配 | 5 | USB 2 · NVMe · HPET · ACPI S3 |
| **P5** | ABI 扩展 / 兼容性 | 7 | syscall 与 libc 缺口，底账见 [`syscall/syscall.md`](syscall/syscall.md#roadmap-p5-abi-扩展--兼容性缺口技术底账) |
| **专题（curl）** | [curl 移植](#curl-移植) | 5 | `CURL-2`–`CURL-6`（`CURL-1` 已闭环），双架构 HTTP/HTTPS 客户端 |
| **专题（动态链接）** | [动态链接器演进](#动态链接器演进dynlink-m1--m4) | 4 | `DYNLINK-M1`–`M4`，双架构现代动态链接能力（搜索路径/`DT_GNU_HASH`/构造析构/`dlopen`/共享库 TLS） |
| **横跨 P0–P5** | [其他 OS 设计借鉴](#其他-os-设计借鉴) | 6 | `os01_pledge` v1 待完整 QEMU 闭环 + 5 项新增架构借鉴（**下一阶段重点：方向 2 工作台/窗口协议**；方向 4 UDM `devres`/宿主机驱动沙箱已闭环；事件队列 P5 已随 `WB-1` 闭环） |

推进顺序：主线 A/B 首轮闭环后，下一阶段重点推进 [其他 OS 设计借鉴](#其他-os-设计借鉴) 中的 **方向 2（工作台与窗口协议演进，`OSREF-2`）**；其余方向按需承接，原有 P2–P5 遗留项继续按需收敛，不盲目扩张通用 Linux 兼容清单。

---

## P2 aarch64 适配

底账：[`arch.md`](arch.md#aarch64-能力齐平剩余缺口roadmap-p2-的技术底账) · [`driver/driver.md`](driver/driver.md#aarch64-usb--hid--显示接入2026-11-28)

### 能力齐平：对标 x86_64 的剩余缺口

| 任务 | 剩余范围 | 前置 |
|------|----------|------|
| [aarch64 网络栈后续](#aarch64-网络栈接入) | **剩余**：QEMU 端口转发（默认 `127.0.0.1:2222 -> :22`）下的 aarch64 自动化 SSH 登录验收（实机 Dropbear SSH 已在 RPi5 与 Q8B 验证通过） | 复用现有 VFS、用户态、定时器、GIC 和 virtio-mmio |
| PCIe 总线二期 | **剩余**：带非 1:1 `dma-ranges` 窗口的通用 PCIe 端点硬件真机取证（Q8B 仅 TC956x、RPi5 仅板载 RP1）。底账见 [`arch.md`](arch.md#缺口-1pcie-总线二期与设备生态) | PCIe 一期 ✅ |
| E2E 套件 aarch64 化 | `test-qemu` 的 **19 个 x86-only 套件**仍待按需逐套件解禁；aarch64 侧已有 `test-aarch64 MODE=<...>` + `test-aarch64-pcie` + `SUITE=aarch64-*` **9 项**（含 `aarch64-wm`、`aarch64-terminal-wm`、`aarch64-systest`）+ `test-contract`。**剩余**：按需迁移其余 x86-only E2E 套件（如 `terminal-present` 等） | 无硬前置 |

### aarch64 网络栈接入

首期 QEMU `virt` 网络栈与双真机（RPi5 `rp1-eth` MSI-X、Dragon Q8B `tc956x` Poll）IRQ/DMA 取证已完成（闭环记录见 [`changelog.md`](changelog.md#2026-12-05)）。

| 后续项 | 剩余范围与验收 |
|--------|----------------|
| aarch64 SSH 登录验证 | Dropbear 已随两架构镜像装盘（`config/rootfs.mk` 的 `/bin/dropbear`）并由 `config/inittab.aarch64` 的 `sshd:once` 自启，`mk/components/dropbear.mk` 支持 aarch64；实机 Dropbear SSH 已在 RPi5 与 Dragon Q8B 验证通过；**剩余**为 QEMU 端口转发（默认 `127.0.0.1:2222 -> :22`）下的自动化登录验收 |

### 真机阻断：树莓派 5 & Radxa Dragon Q8B

两块真机的早期内核路径与 USB 根盘启动均已打通（RPi5 与 Dragon Q8B 均已引导至 `init` → BusyBox ash；Q8B 另已通过 ACPI `MCFG` → PCIe ECAM 的 `lspci` 验收）。

| 问题 | 类别 | 状态 / 剩余解法 | 底账 |
|------|------|-----------------|------|
| **GICv2 Group 0 / NS Group 1 交接取证** | 条件阻断 | ✅ 软件侧已就绪（PMR 写后读回审计已在代码中）；**仍待** TF-A Group 1 实测 + 实机 IRQ 覆盖（CNTP 每核 / 定向 SGI / **物理 SError 注入**）——**仅余 RPi5 侧**（PL011 RX→TTY 已由 RPi5 取得真机证据，2026-11-28，MSI-X 路径，**不属** TF-A Group 1 交接）；**Q8B 实为 GICv3（`intids=992`）不适用本项**，其 CNTP 每核 / 跨核 shootdown / `dynamic_smp_probe` 已于 2026-12-12 取得真机证据 | [`arch.md`](arch.md#aarch64-serror-与-gicv2-phase-22026-11-21) · [RP1 IRQ](testing/aarch64-rp1-irq.md) |

**平台能力上限（非阻断）**：PA 上限 40-bit / 1 TiB（未实现 `PARange` 动态探测——全树无 `ID_AA64MMFR0` 读取，IPS 为编译期硬编码）；identity map 默认 [0x0, 0x80000000)，启动块 ≥ 0x80000000 时扩到 [0x0, 0xC0000000)。详见 [`arch.md`](arch.md#平台能力上限非阻断选型需知)。

## P3 GUI

底账：[`gui/gui.md`](gui/gui.md#p3-gui-后续规划中)

| 项 | 剩余范围 | 依赖 |
|----|----------|------|
| 可选能力（图片解码库） | 图片解码库（FreeType / ThorVG 等）随 LVGL 移除后全树无 vendored 源码，若要支持需重新引入并逐项审计（`lseek` 声明归位、`pthread` v1、帧时序、surface/layer 生命周期与归档审计均已闭环） | — |
| aarch64 GUI 栈 | 显示驱动（Bochs Display PCIe + RPi5 VideoCore mailbox，`setres -l` 真机已取证）已就绪；`aarch64-wm` / `aarch64-terminal-wm` E2E 已闭环；**仍缺**：`gfx`/`gui`/`gui-desktop` E2E 套件仍是 x86-only | 显示驱动 ✅ |
| wm-viewer 窗口外观 | 宿主机 SDL2 `wm-viewer` 窗口顶部标题栏为圆角边、底部为直角边，视觉不统一；待统一窗口圆角/直角装饰策略（或改为客户端自绘窗口装饰） | — |

## P4 硬件适配

底账：[`driver/driver.md`](driver/driver.md#roadmap-p4-硬件适配待办技术底账)

| 项 | 剩余范围 | 借鉴 |
|----|----------|------|
| 真机启动 (USB) | x86_64 侧仍需制作实机可引导 USB 盘，验证 UEFI + bootloader + xHCI 实机自举路径，并采集控制器 BDF、固件版本、外设 `VID:PID`、协商速度、拓扑与热拔插日志。代码路径与 QEMU 验收已闭环（`SUITE=usb-boot` 6/6 + `SUITE=usb-hid`）；**aarch64 侧已先行闭环**（RPi5 真机 USB 根盘） | Tilck |
| USB 大容量存储覆盖 | 现仅 **BOT**（协议 0x50）、**512 字节逻辑块**、**32 位 LBA**；**无 UAS**、**无 4Kn**、**无 >2 TiB**（热插拔重探测与用户态挂载入口已闭环：`xhci_msc` 动态插拔 + `SYS_mount`/`SYS_umount2` + `/bin/mount` & `/bin/umount`） | Linux usb-storage |
| NVMe 驱动 | PCIe NVMe 1.4+ 控制器，Admin/IO 队列对与 Doorbell 机制，替代 AHCI 成为高性能块设备（`kernel/` 下无任何 nvme 代码） | Linux nvme / HelenOS |
| HPET clocksource | 真实硬件跨平台高精度定时器源（全树无 hpet 实现） | — |
| ACPI 电源管理（休眠） | uACPI 7.0.0 AML 集成已落地（`_PRT`/`_CRS`、`_S5` 关机、FADT 重启、共享 SCI/电源键事件与 GPE）；**剩余 S3 睡眠/唤醒**（SLP_TYP 选择、进入与唤醒路径、真机验证；实机回归清单见 [`driver/acpi-aml-hw-regression.md`](driver/acpi-aml-hw-regression.md)） | — |

## P5 ABI 扩展/兼容性

底账：[`syscall/syscall.md`](syscall/syscall.md#roadmap-p5-abi-扩展--兼容性缺口技术底账) · [`libc/libc.md`](libc/libc.md#5-已知限制) · [`signal/signal.md`](signal/signal.md#信号侧缺口汇总roadmap-p5) · [`fs/filesystem.md`](fs/filesystem.md#procfs-缺口roadmap-p5)

依赖链：`ELF loader ✅ → 动态链接器 T1/T2/T3/T4 ✅（双架构）→ Alpine apk/musl`；`futex ✅ → 原生 1:1 线程 + pthread + Linux SYS_clone(CLONE_THREAD) + sem_* ✅`；`socket ✅ → AF_UNIX 流式 + SCM_RIGHTS + memfd_create ✅`；`mbedTLS ✅（仅入库为 `libmbedtls.a`；`ospkg` 已直接使用其 SHA-256 做包校验，但未接入 BusyBox）→ HTTPS`；`ospkg ✅（原生包管理客户端，2026-12-10）→ 自有包生态`。

| 项 | 剩余范围 |
|----|----------|
| [动态链接器](#动态链接器演进dynlink-m1--m4) | **4 Milestone 规划已定（`DYNLINK-M1`–`M4`）**：覆盖相对 `DT_NEEDED`/搜索路径/`DT_GNU_HASH`/解除 8 库上限（M1）、重定位扩展/`PT_GNU_RELRO`/`DT_INIT_ARRAY`/`DT_FINI_ARRAY`（M2）、`dlopen`/`dlsym`/`dlclose`（M3）、双架构共享库 TLS 与 `os01_tcb_t` 统一（M4）。另余解释器 ABI 裁决（GNU-note 主镜像 + `PT_INTERP` 维持 `-ENOEXEC`） |
| rt_sigaction | 现代信号语义（SA_RESTART / si_value / 实时信号）——**载体已有**（`sys_native_signal` 存取 `sa_flags`/`sa_mask`/`sa_restorer`，trap 侧合入 `sa_mask`，libc `sigaction()` 是真实入口），**但三项语义 0/3**：内核仍无原生 `SYS_sigaction`，兼容层只转发到 `SYS_signal`，`SA_RESTART` 全树零消费、无 `si_value`、无实时信号（`NSIG 32`） |
| FIFO 命名管道 | `S_IFIFO` 语义 + mkfifo（当前仅有 pipe 的合成 stat，无 mkfifo） |
| 作业控制（剩余） | **只剩 stop/continue 状态机 + SIGCONT 恢复 + shell 的 bg/fg/jobs**——`TASK_STOPPED` 有定义但内核无任何置位点，TTY 明确丢弃 VSUSP 字符（控制终端与前台进程组语义已具备，无需重做） |
| HTTPS/TLS | aarch64 网络套件的 HTTPS 用例仍待接入。curl 的 TLS 后端、证书校验和镜像验收见 [curl 移植](#curl-移植) 的 `CURL-5`、`CURL-6`。 |
| AF_UNIX/socketpair | **剩余**：抽象地址、数据报（`SOCK_DGRAM`）待后续按需补齐 |
| Alpine apk/musl | musl 二进制包兼容路线——前置裁决见「动态链接器」行的解释器 ABI 裁决。**相邻但不覆盖本项**：OS01 原生包管理路线 `ospkg`（static-PIE 客户端）已闭环，但走自有索引与包格式，**不等价于** apk 仓库兼容 |

## 动态链接器演进（DYNLINK-M1 ~ M4）

在已完成双架构基础动态链接（T1–T4：`PT_INTERP`、`/lib/ld.so`、`/lib/libc.so`、`MAP_PRIVATE` file-backed 装库）之上，按 4 个垂直 Milestone 补齐现代 ELF 动态链接能力。每阶段均独立完成「Spec/Plan 评审 → 双架构实现（`x86_64-clang` + `aarch64-clang`）→ `hosttests` + 双架构 QEMU `systest` 闭环」。

**已拍板的跨阶段架构决策（跨会话保持一致）**：
- **常驻运行时契约**：`ld.so` 通过内部回调表 `os01_rtld_ops` 在启动期注册给 `libc.so`（静态 PIE 进程下为 `NULL`、零额外开销），同时 `ld.so` 自身作为受保护只读符号源导出 `__tls_get_addr` 等运行期符号；并发保护由 `ld.so` 内轻量原子 + `SYS_futex` 递归锁承担。
- **兼容性与路径策略**：仓内既有 `/lib/*.so` 的绝对路径 `SONAME` / `DT_NEEDED` 保持兼容不变；相对 `DT_NEEDED` 按 `DT_RPATH`（无 `DT_RUNPATH` 时）→ `LD_LIBRARY_PATH`（`AT_SECURE != 0` 时忽略）→ `DT_RUNPATH` → `/lib:/usr/lib` 搜索，支持 `$ORIGIN` 展开，并通过 `(st_dev, st_ino)` + `DT_SONAME` 双重去重。
- **哈希与容量**：完整支持 `DT_GNU_HASH`（含 P1 有界校验与禁写区推导）与 SYSV `DT_HASH`；DSO 表改用按页 `mmap` 动态扩容，安全封顶 **256 个 DSO**、单镜像 `DT_NEEDED` 上限 **64**（内核 `ELF_PIE_MAX_NEEDED` 同步调整）。
- **重定位、RELRO 与析构**：M2 顺手支持 `PT_GNU_RELRO`（解除强制 `-z norelro`）并宽容忽略版本表标签（`DT_VERSYM`/`DT_VERNEED`/`DT_VERNEEDNUM`），同步在 `libc` 补齐 `__cxa_atexit` / `__cxa_finalize` 以衔接 M3 `dlclose`。
- **`dlopen` 策略**：`RTLD_LAZY` 采纳 **Eager 策略**（接受标志并按 `RTLD_NOW` 立即绑定，同 musl / OpenBSD，免双架构懒绑定 PLT 汇编且兼容 Full RELRO）；`dl*` 符号直接合入 `libc.so`，sysroot 提供空 `libdl.a` 桩兼容 `-ldl`。
- **TLS 归属与架构 ABI**：带 `PT_INTERP` 的动态程序统一由 `ld.so` 负责全部 `PT_TLS`（含主镜像）并与 `os01_tcb_t` 合并布局（x86_64 Variant II / AArch64 Variant I），内核仅保留无 `PT_INTERP` static-PIE 的静态 TLS 路径；AArch64 一并支持 Clang 默认生成的 `R_AARCH64_TLSDESC`。

| 编号 | 垂直切片范围 | 前置 | 独立验收标准 |
|------|--------------|------|--------------|
| **DYNLINK-M1** | 相对 `DT_NEEDED` 搜索路径（`RPATH`/`LD_LIBRARY_PATH`/`RUNPATH`/`/lib:/usr/lib` + `$ORIGIN`）、`(dev, ino)` + `SONAME` 去重、完整 `DT_GNU_HASH`（含 P1 有界校验与内核 `elf_pie.c` 对齐）、按页 `mmap` 动态表解除 8 库上限（封顶 256 DSO / 64 `DT_NEEDED`） | T1–T4 ✅ | `test_ldso_units` 与 `test_elf_load_4k` 覆盖 `DT_GNU_HASH` 正常/畸形边界、搜索优先级、`$ORIGIN`、`AT_SECURE` 与超 8 库容量；双架构 QEMU `systest` 跑通加载 >8 个共享库（含 GNU-hash-only、`both`、相对 `soname`、`RUNPATH`/`LD_LIBRARY_PATH` 与去重）且既有 T1–T3 回归全绿 |
| **DYNLINK-M2** | 重定位补齐（共享库 `ABS64` 含非零 addend、`COPY`、弱未定义符号、`IRELATIVE`、`PT_GNU_RELRO`）、动态标签白名单扩展（含 `DT_INIT`/`DT_FINI`/`DT_INIT_ARRAY`/`DT_FINI_ARRAY`/`DT_PREINIT_ARRAY` 与版本标签宽容）、`os01_rtld_ops` 常驻契约、`__cxa_atexit`/`__cxa_finalize` 与拓扑序构造/逆序析构 | `DYNLINK-M1` | `hosttests` 与双架构 QEMU `systest` 验证多层依赖库构造/析构严格顺序、弱未定义符号解析为 0、`COPY`/非零 addend `ABS64`/`IRELATIVE`、RELRO 只读保护与 `exit()`/`_exit()` 行为差异全绿 |
| **DYNLINK-M3** | `<dlfcn.h>`（合入 `libc.so` + 空 `libdl.a` 桩）、`dlopen`/`dlsym`/`dlclose`/`dlerror`、`RTLD_LAZY`（Eager）/`RTLD_NOW`/`RTLD_LOCAL`/`RTLD_GLOBAL`/`RTLD_DEFAULT`/`RTLD_NEXT`、非致命失败回滚、引用计数卸载与 `ld.so` futex 递归锁 | `DYNLINK-M2` | `audit_libc_api`、`hosttests` 与双架构 QEMU `systest` 覆盖插件加载/符号隔离（`LOCAL` vs `GLOBAL`）、`RTLD_NEXT`、缺库/缺符号失败回滚与 `dlerror`、卸载跑析构并支持重加载、多线程并发 `dlopen`/`dlsym` 全绿 |
| **DYNLINK-M4** | 统一 `os01_tcb_t` 与双架构 TLS ABI（x86_64 Variant II / AArch64 Variant I）、动态程序 `PT_TLS` 交接给 `ld.so`、静态 TLS + surplus 与每线程 DTV、TLS 重定位（`DTPMOD`/`DTPOFF`/`TPOFF` + AArch64 `R_AARCH64_TLSDESC`）、`__tls_get_addr` 与 `pthread_create`/退出回收联调 | `DYNLINK-M3` | `hosttests` 与双架构 QEMU `systest` 验证主程序 + 启动期 `.so` + `dlopen` `.so` 在多线程并发读写 `__thread` 变量（含 `.tdata`/`.tbss` 与对齐要求）及线程退出 DTV 回收全绿 |

## curl 移植

首版以 curl 8.24.0 为基线，为 `x86_64-clang` 和 `aarch64-clang` 交付 static PIE `/bin/curl`，支持 IPv4、HTTP/1.1 和默认校验证书的 HTTPS。配方放在 `os01-packages`，主仓负责锁定产物和镜像集成。可配置 DNS、异步 DNS、HTTP/2、HTTP/3、SFTP 和压缩支持留待后续评估。

| 编号 | 任务 | 前置 | 独立验收标准 |
|------|------|------|--------------|
| **CURL-2** | 验证首版使用的同步 IPv4 解析路径，复用 libc `getaddrinfo()` | 现有 UDP 和 QEMU 网络 | 双架构 QEMU 用受控 DNS 服务验证 IPv4 字面量、域名 A 记录、域名不存在和无应答超时。探针直接调用 libc。 |
| **CURL-3** | 在 `os01-packages` 新增 curl 配方，用最小 SDK 交叉构建 HTTP/1.1 CLI | 最小 SDK。网络验收依赖 `CURL-2`（`CURL-1` 已闭环） | 双架构产出无 `PT_INTERP` 的 static PIE 候选，QEMU 中 `curl --version` 可运行。通过测试镜像使用候选产物，对本地 HTTP 服务验证 IP 与域名下载、`-L` 重定向、拒绝连接和连接超时。 |
| **CURL-4** | 给配方构建提供同架构、按摘要锁定的目标依赖，并将依赖摘要纳入缓存键 | 现有 SDK 和包缓存 | 用现有 `mbedtls-dev` 双架构产物验证依赖注入。固定输入可重复命中缓存，更新依赖摘要会重建，缺失或架构不匹配时构建失败。 |
| **CURL-5** | 补齐 mbedTLS 客户端配置，接入 PSA Crypto、OS01 系统熵源和文件式 PEM CA 加载 | 现有 mbedTLS 配方、`getrandom()` 和 RTC | 双架构最小 TLS 客户端使用目标归档链接，在 QEMU 读取有效实时时钟和测试 CA 文件，对本地 TLS 1.2 服务完成证书及主机名校验。未知 CA 和主机名不匹配时握手失败。 |
| **CURL-6** | 启用 curl 的 mbedTLS 后端，适配 OS01 单归档链接，锁定产物并将 `/bin/curl` 和默认 CA bundle 纳入镜像 | `CURL-3`、`CURL-4`、`CURL-5` | 双架构从常规镜像运行 `/bin/curl`。`curl --version` 显示 HTTPS 和 mbedTLS，HTTP 回归通过，默认 CA 路径与 `--cacert` 均能加载信任根。受控 HTTPS 用例覆盖可信证书成功以及未知 CA、过期证书、主机名不匹配失败。 |

`CURL-2`、`CURL-4`、`CURL-5` 可各自实现和验收。`CURL-3` 可先验证构建产物，待 DNS 验收后完成 HTTP 回归。`CURL-6` 在 HTTP、目标依赖和 TLS 三项验收通过后接入镜像。`CURL-1`（IPv4 非阻塞 TCP connect + `getsockopt(SOL_SOCKET, SO_ERROR)`）已闭环。

## 其他 OS 设计借鉴

围绕 OS01「可验证双架构参考内核 + 垂直整合极简图形工作台」的双主线定位，筛选出 6 项**实现体量可控、正交性强、非重型 Linux 兼容负担**的外部 OS 设计纳入后续路线图。**执行原则**：每项均按垂直切片独立完成「设计方案（Spec/Plan）→ 核心实现 → 自动化验收（`hosttests` / `KERNEL_LOCKDEP=1` / 双架构 QEMU E2E）」闭环后再合入 `master`。

**下一阶段重点**：优先推进 **方向 2（`OSREF-2`：工作台与窗口协议演进）**；其余方向（`OSREF-0` 完整镜像 QEMU 闭环、`OSREF-1` / `OSREF-3` / `OSREF-5` / `OSREF-6`）作为后续排期按需承接。

| 编号 | 建议优先级 | 方向与首版垂直切片范围 | 独立验收标准 | 设计来源 |
|------|-----------|----------------------|--------------|----------|
| **OSREF-0** | P1（v1 已实现） | **让用户程序主动收紧系统调用权限（`os01_pledge` v1）**。已落地 `SYS_pledge=100` 与 `OS01_PLEDGE_{STDIO,PATH_OPEN,ALL}` 单向收紧 ABI、进程级 `thread_group_t` 共享与 `fork`/`exec` 继承，以及原生/Linux 兼容入口共用的 `syscall_dispatch()` 策略门禁。 | 8 组宿主测试（含 `test_pledge`）及双架构内核/UEFI/`systest` 构建与 catalog 校验已通过；`user/systest` 已接入双架构 `pledge_path_open` 与 x86_64 `pledge_linux_abi_compat`，待宿主环境完成完整镜像 QEMU E2E 闭环验证。详见 [设计方案](superpowers/specs/2026-12-22-syscall-pledge-design.md)。 | OpenBSD [pledge(2)](https://man.openbsd.org/pledge.2) |
| **OSREF-2** | **P1（② 已完成；①/③ 待实施）** | **窗口系统与工作台协议演进（`wm_proto` 轻量 IDL + `layer-shell` 分层 + 虚拟控制接口）**。① 引入极简声明式 `.ipc` IDL 脚本自动生成 `wm_proto` 编解码与边界校验，统一本地 `AF_UNIX` 与远程 TCP 通道（待实施）；② 在 `wm_proto` 中新增 `layer`（`BACKGROUND`/`NORMAL`/`TOP`/`OVERLAY`）与 `exclusive_zone` 属性，将内置壁纸 `wm_wallpaper` 拆为独立客户端并支持状态栏/弹窗（**已完成**）；③ 暴露工作台虚拟控制节点（如 `/proc/wm/` 或 `/dev/clipboard`），支持从 `ash`/`dte` 直接脚本化控制缩放与剪贴板（待实施）。 | 轻量 IDL 生成产物纳入构建与一致性检查；`hosttests` 覆盖协议越界/畸形包与分层布局裁剪；双架构 QEMU WM E2E 验证独立壁纸客户端、焦点层叠、远程 `wm-viewer` 兼容及 shell 控制节点读写全绿。 | Wayland `wlr-layer-shell` · Plan 9 `rio` (`/dev/wsys`) · SerenityOS `LibIPC` |
| **OSREF-1** | P2（方向 1） | **目录级路径沙箱（`unveil`）与可选能力模式（Capsicum）**。在 `os01_pledge` v1 基础上新增进程级定长路径白名单前缀表（`r/w/x/c` 掩码），在 VFS `namei` 解析入口强制校验并支持单调锁死；评估基于目录 fd 的相对 `openat` 防 `..` 逃逸模式，首批接入 `dropbear`/`ospkg`/`wm` 缩窄权限边界。 | `hosttests` 与双架构 `systest` 覆盖白名单收紧、符号链接/`..` 逃逸拦截、子进程继承与越权 `-EACCES`/`-ENOENT` 行为；接入首个守护进程并过双架构 QEMU E2E。 | OpenBSD [unveil(2)](https://man.openbsd.org/unveil.2) · FreeBSD Capsicum |
| **OSREF-3** | P2（方向 3） | **面向物理介质与热拔插的 `ext2` 崩溃一致性深化**。在已闭环的 `VER-2`（`crash_disk` + `ext2_write_barrier`）之上，扩展可编程写乱序（reordering）与未卸载热拔盘组合断电注入，并按需补齐极简元数据写序加固（类 Soft Updates 依赖序或轻量独立 redo-log 环），进一步降低物理机直接断电与热拔 U 盘的元数据损坏风险。 | 扩展 `test_ext2_crash_consistency` 覆盖写乱序 + 热拔组合断电切片并通过 `ext2_fsck_checker` 与离线 `e2fsck -fn` 零错误；双架构 QEMU `USBHP-5` 意外拔盘重挂回归全绿。 | CrashMonkey / Alice / FSCQ · BSD Soft Updates |
| **OSREF-5** | P2（方向 5） | **零锁 Per-CPU 二进制事件追踪与显式内核契约**。① 新增 Per-CPU 固定大小无锁二进制事件环（`timestamp`/`cpu`/`event_id`/`arg0`/`arg1`），在调度切换、IRQ、IPI TLB shootdown、`futex` 与 WM 帧提交处埋点，经 `/proc/trace` 导出为 Chrome Trace JSON 以直接拖入 Perfetto UI 分析；② 配合 `KERNEL_LOCKDEP=1` 补齐 `preempt_count`/`irq_depth` 与 `ASSERT_CAN_SLEEP()` 显式运行时契约。 | `hosttests` 覆盖环形覆盖、多核并发写入与导出格式校验；中断/关抢占上下文误睡眠触发 `ASSERT_CAN_SLEEP()` 负向用例通过；双架构 QEMU 实采 `/proc/trace` 可被脚本无损转换为 Perfetto JSON。 | Linux `ftrace` ring buffer · `might_sleep()` · seL4 显式契约 |
| **OSREF-6** | P2（方向 6） | **UEFI A/B 双槽原子更新与启动失败自动回滚**。在 `boot/uefi` 与 ESP 分区引入轻量 `bootstate`（`active_slot`/`pending_slot`/`boot_tries`），`ospkg` 更新内核或系统基础包时写入非活动槽位并置尝试计数；用户态 `init` 启动至健康点后写入 `boot_ok` 提交，若早期崩溃则下次上电自动回滚旧槽位，提升 RPi5 与 x86_64 实机迭代效率。 | `hosttests` 覆盖状态机切换、尝试计数耗尽回滚与坏配置容错；双架构 QEMU 模拟坏内核槽位自动回滚到可用槽位 E2E 通过，并在物理机验证远程更新与回滚闭环。 | Android A/B Boot Slots · OSTree |

**推进与范围约束**：
- **优先级节奏**：下一阶段重点推进 `OSREF-2`（先落 `.ipc` 轻量 IDL 与 `layer-shell` 拆分，再暴露虚拟控制接口）；随后结合实机调优需求推进 `OSREF-6` / `OSREF-5`，以及安全/存储深化项 `OSREF-1` / `OSREF-3` 与 `OSREF-0` 完整镜像 QEMU 闭环。
- **明确不引入项**：不照搬 Linux 重型设备/控制面抽象（完整 `kobject/sysfs`、`cgroups`/`namespaces`、`io_uring`）、不盲目扩张完整 POSIX/glibc/Wayland 兼容层、不做将 `bcache`/`ext2`/TCP 全部拆至用户态的极端微内核重构。

---

## Parked（未闭环 follow-on，随时可拾起）

当前仍挂起项（均不阻塞主线）：

- **aarch64 RP1 MSI-X / 控制台 RX 中断评审 deferred minors（2026-11-28）**：
  - RPi5 实机 `rp1_irq_probe` A/B 诊断计数对比（可选）：标准镜像已完成 RPi5 实机冷启动 `PL011 console RX armed via RP1 source=25 intid=160` 与 `ash` 交互验证；如需留存 `irq` vs `poll` 字节计数对比，可再重编诊断镜像执行 `tools/tests/aarch64_rp1_irq_board.py`（详见 `testing/aarch64-rp1-irq.md`）。

- **测试配置 QEMU 中 ash 用户态 SIGSEGV（2026-10-24 偶发）**：
  - 验证 terminal ARM 时观察到一次，后续放慢命令发送后通过。尚未定位，详见 [terminal ARM 调查](debug/2026-10-24-fbtest-terminal-arm-validation.md)。

- **USB 热插拔实机回归余项（2026-12-24 归档）**：
  - x86_64（Ryzen 7845HX）实机回归清单尚未执行；RPi5 实机 `irq_mode=poll`（`rp1_irq_prepare(src=31/36)` 返回 `-EBUSY`，疑为 EDK2 固件残留 RP1 APB/PBA 中断使能）待冷启动区分与接管修复。详见 [`driver/usb-hotplug-hw-regression.md`](driver/usb-hotplug-hw-regression.md)。
- **ACPI 实机回归（Ryzen 7845HX）待执行**：uACPI 7.0.0 AML 栈已完成宿主与 QEMU 验收；实机回归清单见 [`driver/acpi-aml-hw-regression.md`](driver/acpi-aml-hw-regression.md)。

- **Craton 改名暂缓（2026-11-17 用户决定）**：
  - README + boot logo 已改（`13c379be`）并验收；**GitHub repo 名与其余 OS01 字符串（2026-11-17 实测 5159 处 / 926 文件：docs 317、kernel 207、hosttests 154、qemutests 99、user 42、libc 23）明确暂缓**，含 `OS01_*` 构建标识符族（`OS01_PROFILE_FILE` / `OS01_SYSTEST` / `OS01_SELFTEST` 等）、include 路径 `<os01/compiler_rt.h>`、LICENSE/README/AGENTS.md 标题行。机械但广面的替换，宜与 repo 重命名同批做。


## 近期闭环索引（2026-12-22 ~ 2026-12-25）

完整「做了什么 / 关键结论 / 验证」见 [`changelog.md`](changelog.md)；此处只列条目名。窗口外的更早条目同样可在 changelog 中查到。

| 闭环项 | 日期 | 详情 |
|--------|------|------|
| **`/proc` 完善闭环**（新增 `/proc/<pid>/stat` 与 `/proc/<pid>/cmdline`——`exec` 时序列化 `argv`、fork 继承；`/proc/<pid>/status` 补齐 `UTimeTicks`/`STimeTicks` 与 `SigPnd`/`SigBlk`/`SigIgn`/`SigCgt`；`cmdline` 置于 `task_t` 尾部以保持 x86 `#PF` 汇编偏移不变；宿主 `test_procfs_suite` 与双架构 QEMU `systest` 全绿） | 12-25 | [syscall](syscall/syscall.md#文件系统接口缺口) |
| **`clone/pthread` 剩余项闭环**（Linux 兼容 `SYS_clone` nr 56 支持 `CLONE_VM\|CLONE_FILES\|CLONE_SIGHAND\|CLONE_THREAD` 与 `CLONE_SETTLS`/`CLONE_PARENT_SETTID`/`CLONE_CHILD_SETTID`/`CLONE_CHILD_CLEARTID`，复用 `sched_clone_thread` 路径并保留 fork 等价分支；libc 补齐 `pthread_rwlock_*`、`pthread_barrier_*`、`pthread_atfork`、`libc/unistd/fork.c` 与 `<semaphore.h>` 无名 POSIX 信号量 `sem_*`；`test_compat_linux`、双架构 `audit_libc_api` 与 QEMU `systest` 全绿） | 12-25 | [syscall](syscall/syscall.md#进程与线程模型缺口) · [libc](libc/libc.md#5-已知限制) |
| **`OSREF-4`：UDM 设备托管资源（`devres`）与宿主机驱动沙箱 Phase 1–4 全量闭环**（`kernel/device/devres.c` LIFO 托管资源核心与 `udm_sandbox` 宿主沙箱；Phase 2 `devm_quarantine_retain_*` 隔离保留、`devm_mmio_map` 与 PCI 托管 IRQ/MMIO 接口；Phase 3 `pvpanic`/`ahci`/`e1000`/`virtio_pci`+`virtio_net_pci` 全量迁移；Phase 4 `virtio_blk`/`xhci_platform`/`rp1_xhci`/`q8b_xhci`/`rp1_eth`/`q8b_sdhci`/`q8b_fan`/`xhci_hid` 迁移，达成 UDM 驱动 `devres` 全覆盖；15 组宿主测试、`HOST_SANITIZE=1` 与双架构 QEMU E2E 全绿） | 12-24 ~ 12-25 | [changelog](changelog.md#2026-12-25) |
| **ACPI uACPI 7.0.0 AML-1–4 集成闭环**（引入 `thirdpart/uacpi` 子模块；双架构 OSL、`ksem_t`/`ksleep_ms`、CPU0 绑定 `acpi_wq`、独立 VA 映射与 PCI 8/16-bit RMW；AArch64 UEFI 透传 `FACP`/`DSDT`/`SSDT` 并启用 `HW_REDUCED_ACPI`；x86_64 `_PRT` 路由、`_S5` 关机与 FADT 重启、`MAX_GSI=64` + `IRQF_SHARED` 共享 SCI、电源键固定事件与 GPE 终态；宿主/QEMU 双架构 E2E 与 Ryzen 7845HX 实机回归清单落地） | 12-24 ~ 12-25 | [changelog](changelog.md#2026-12-25) · [acpi-aml-hw-regression](driver/acpi-aml-hw-regression.md) |
| **USB 热插拔完整支持（`USBHP-1`–`USBHP-5`）闭环**（控制器级事件队列与 `/dev/usb` 安全生命周期；HID 键鼠重连与多级 Hub 拓扑；MSC U 盘运行期安全热插拔；xHCI 中断驱动化与轮询回退；`SYS_mount`/`SYS_umount2` 动态挂载与 RPi5 实机回归归档） | 12-23 ~ 12-24 | [changelog](changelog.md#2026-12-23) · [usb-hotplug-hw-regression](driver/usb-hotplug-hw-regression.md) |
| **`OSREF-0`：`os01_pledge` v1 实现**（`SYS_pledge=100` 与 `OS01_PLEDGE_{STDIO,PATH_OPEN,ALL}` 单向收紧 ABI、进程级共享与 fork/exec 继承、原生与 Linux 兼容入口共用策略门禁；8 组宿主测试与双架构 `systest` 已通过，待完整镜像 QEMU E2E 闭环） | 12-23 | [changelog](changelog.md#2026-12-23) · [pledge spec](superpowers/specs/2026-12-22-syscall-pledge-design.md) |
| **测试框架 Schema v2 全量迁移与防漂移门禁收口（TEST-3，已闭环）**：完成 M1–M10 全量迁移：全量 QEMU runner 切至 `MachineSession` 与 `RunReport(schema_version=2)`（M1–M5）；`user/systest`（188 用例 `.systest_cases`）、`kernel/selftest`（`.ktest_cases`）与 `hosttests/cases/test_*.c`（222 文件 `HOST_CASE`）三层自注册收口（M6–M8）；`scan_tests.py` 场景反向派生与 670/670 目录条目全量绑定 581 条 schema-v2 场景（0 空 `scenarios`、0 缺失 `distinct_risk`，M9）；`assertion_policy_audit.py` 与 `scan_tests.py` 启用 fail-closed 防漂移门禁并退役旧注册路径（M10） | 12-25 | [testing-policy](testing/testing-policy.md#93-schema-v2-全量迁移与防漂移门禁test-3已闭环) |
| **测试套件合并与去宏化（TEST-2，进行中）**：完成两阶段 `ktest_config_init_early()` + AArch64 `boot_ext` TLV、`.ktest_cases` 调度器、`OS01_USERSPACE_TEST=1`、`console-scrape-legacy` 豁免清零（0 条）；彻底迁移并删除 37 个编译期故障宏（`ARCH6_FSSTRESS_TEST` 并入 userspace-test 镜像、`TERM_PRESENT_TEST` 退役；`CAPACITY_TEST`/`FB_RESOLUTION_TEST` 为记录理由的显式例外）；删除 `config/test-bridge.json` 并迁移 226/226 legacy 条目；落地 `HOST_CASE` 聚合套件、`audit-test-overlap`（581 场景 0 缺失 `distinct_risk`）与 670/670 目录条目场景绑定；`TEST_MANIFEST` 47→25；宿主手写规则 `link:` 元数据化 167 条（`framework: none` 字段）；尚余 Phase 4.5 二进制聚合（306→80–120）与 `.mk` `< 1,500` 行收口（当前 `hosttests/mk` 9,267 行）、终态全量回归 | 12-25 | [testing-policy](testing/testing-policy.md) |
| **`CURL-1`：IPv4 非阻塞 TCP connect 与 `getsockopt(SOL_SOCKET, SO_ERROR)`**（`a719eb35`：`socket_t.so_error` + `NETCONN_EVT_ERROR` 映射 `ECONNREFUSED`、重复 connect 守卫、一次性 `SO_ERROR`；`user/nettest.c` `tcp_nonblock` 探针覆盖成功/拒绝/超时，双架构网络 E2E 门禁） | 12-23 | [changelog](changelog.md#2026-12-23) |
| **`lseek` 声明归位到 `libc/include/unistd.h`**（`3b599987` 将声明从 `sys/stat.h` 迁出，`b8ca11fd` 清理 hosttest 重复 extern；配套 SDK/包锁同步） | 12-22 | [changelog](changelog.md#2026-12-22) |
| **路线图清理**：移除已完成主线 A/B、USB 热插拔、`OSREF-4`、ACPI `_PIC(1)`/`_PRT`、`CURL-1` 与 `lseek` 归位条目；同步更新配套底账与实机回归清单索引 | 12-25 | [changelog](changelog.md#2026-12-25) |
