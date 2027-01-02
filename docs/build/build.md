# 编译、运行与调试指南

在仓库根目录运行 GNU Make。首次使用可从[依赖安装](#安装依赖项)开始。常用入口见[运行与调试](#运行与调试)和[测试入口](#测试入口)。

- [工具链覆盖](toolchain.md)说明 x86_64 的 Clang、LLVM 和链接器选项。
- [测试套件](../testing/suites.md)介绍 QEMU 场景、宿主聚焦测试和插桩。
- [测试别名与独立检查](#测试别名与独立检查)说明 `make help` 中的兼容入口。
- [构建系统](harness.md)说明目标分类、变量和测试目录生成。
- [用户程序](user.md)说明 `app.mk`、动态链接与 SDK。

## Profile 与用户入口

`PROFILE` 选择架构、工具链、固件和 QEMU 参数，默认值为 `x86_64-clang`。两个 profile 都使用 Clang 交叉编译，产物分别放在 `build/<profile>/` 下。

| Profile | 内核 | EFI 程序 | QEMU 默认平台 |
| --- | --- | --- | --- |
| `x86_64-clang` | `kernel.bin` | `BOOTX64.EFI` | q35，2 核 |
| `aarch64-clang` | `kernel.elf` | `BOOTAA64.EFI` | virt，1 核 |

两个平台都使用 GPT 双分区镜像。FAT32 EFI 系统分区挂载在 `/boot`，ext2 根分区挂载在 `/`。

**能力契约**：每个入口 target 都是能力感知的。在缺少对应能力的 profile 上执行会立即失败（解析期报错，不会等到编译）：

```text
make PROFILE=aarch64-clang run-kvm
make: *** PROFILE='aarch64-clang' lacks capability 'x86-qemu'.  Stop.
```

- `disk.img` / `image` 需要 `rootfs`（`x86_64-clang` 和 `aarch64-clang` 均已支持；仅默认 profile 且默认镜像集合会在仓库根目录写入实体 `disk.img`）。
- `kernel` 需要 `kernel`（生成当前 profile 的 `kernel.bin` 或 `kernel.elf`）。
- `run-kvm` / `run-virtio` / `run-usb` / `debug` / `test-*`（x86 E2E）需要 `x86-qemu`。
- `run-aarch64-uefi` 需要 `uefi`（`aarch64-clang` 下 `run` 映射到 `run-aarch64-uefi`）。
- `lib` / `user` 需要 `userland`。
- `validate` / `validate-kernel` / `validate-uefi` / `print-run-paths` 已双架构通用（分别按 `kernel` / `uefi` / `rootfs` 门控）；`validate-profile` 无门控。`make test` 要求 `x86-qemu` 能力，但不构建客体镜像。

**用户入口**（默认 profile 即用，其它 profile 以 `PROFILE=<name>` 前缀使用）。在仓库根目录运行 `make help` 查看完整目标和参数。

```text
make                  默认 profile 的磁盘镜像（= build/<profile>/image/disk.img 的根目录兼容副本）
make kernel.bin       默认 profile 的内核（项目根兼容副本）
make disk.img         默认 profile 的磁盘镜像（项目根兼容副本）
make image            当前 profile 的磁盘镜像（镜像路径，见下文 variant）
make kernel           当前 profile 的内核
make lib              默认 profile 的 sysroot 库（stamp）
make user             默认 profile 的用户 ELF 与 BusyBox
make run              默认 profile 启动 QEMU（-display gtk）
make run-usb          x86_64 从 USB 磁盘启动，等价于 make run BOOT_METHOD=usb
make PROFILE=aarch64-clang run-aarch64-uefi   # 与 AArch64 的 run 等价
make print-run-paths  默认 profile 打印 firmware=/image= 绝对路径（手动 QEMU 用，见下文）
make validate         内核 ELF / EFI 产物验证 + profile 信息打印
make clean            清理指定 profile（默认 profile 还删除项目根兼容文件）
```

## 必要的依赖项

1. **编译工具链**
   * Clang/LLVM (用于编译内核，`x86_64-unknown-none` 目标)
   * GNU Make
   * ld.lld (链接器)

2. **构建依赖**
   * mkfs.vfat (from dosfstools)
   * mmd (from mtools)
   * mke2fs / debugfs (from e2fsprogs)
   * AArch64 的 QEMU virt 启动需要 `dtc`（device-tree-compiler）

3. **运行和调试**
   * QEMU（`qemu-system-x86_64`；aarch64 用 `qemu-system-aarch64`）
   * OVMF.fd（UEFI 固件；x86_64 profile 在首次使用时自动获取 profile 私有副本，见[固件与手动 QEMU](#固件与手动-qemuprint-run-paths)）

### 安装依赖项

#### Ubuntu/Debian 系统

```bash
sudo apt update
sudo apt install build-essential git python3 curl clang llvm lld \
  dosfstools mtools e2fsprogs device-tree-compiler \
  qemu-system-x86 qemu-system-arm qemu-system-gui

# OVMF.fd 无需手动下载：x86_64 profile 首次使用时自动获取
# （OVMF_FIRMWARE_SOURCE，默认 https://retrage.github.io/edk2-nightly/bin/RELEASEX64_OVMF.fd）
# 到 build/<profile>/firmware/OVMF.fd
```

#### Arch Linux 系统

```bash
sudo pacman -S clang llvm lld make dosfstools mtools e2fsprogs qemu-system-x86_64 edk2-ovmf

# 可选：改用发行版固件而不是默认下载
# （OVMF_FIRMWARE_SOURCE 只接受 https:// URL 或已存在的绝对本地文件路径）
make PROFILE=x86_64-clang run OVMF_FIRMWARE_SOURCE=/usr/share/edk2/x64/OVMF.fd
```

## 构建镜像

```sh
git clone https://github.com/aagu/OS01.git
cd OS01
git submodule update --init --recommend-shallow --jobs 4
make image
make PROFILE=aarch64-clang image
```

构建过程发布 sysroot，编译引导器、内核和用户程序，再按镜像集合装盘。组件使用 `.d` 文件追踪头文件依赖。sysroot 以不可变 generation 发布，`build/<profile>/sysroot` 指向当前版本。

### 第三方软件包

构建按 `config/packages.lock` 解析依赖。可用输入包括本地缓存、`build/<profile>/p-candidates/` 中的预构建产物和独立配方仓。需要从源码构建时显式传入配方仓路径。

```sh
git clone https://github.com/aagu/os01-packages.git ../os01-packages
make PACKAGES_DIR=../os01-packages image
```

详见[软件包管理](../ospkg/README.md)。

### 独立工作树

在 `.worktrees/` 下初始化子模块时，使用主仓已有的子模块作为本地引用。以下命令在新工作树根目录执行，先将 `main_repo` 改成主仓绝对路径。

```sh
main_repo=/path/to/OS01
for name in lwip posix-uefi uacpi; do
  git -c protocol.file.allow=always submodule update --init \
    --reference "$main_repo/thirdpart/$name" "thirdpart/$name"
done
```

### 编译单个组件

```bash
make kernel.bin      # 内核（默认 profile）
make lib             # sysroot 库（含 sysroot generation 发布）
make user            # 用户 ELF 与 BusyBox
make image           # 磁盘镜像（产物路径，不是项目根副本）
```

### 固件与手动 QEMU（print-run-paths）

x86_64 profile 的 UEFI 固件是 **profile 私有** 的，位于 `build/<profile>/firmware/OVMF.fd`（不是源码树里的 `boot/uefi/OVMF.fd`）。首次使用时由根 Makefile 的固件规则从 `OVMF_FIRMWARE_SOURCE` 获取——只接受 `https://` URL（下载到临时文件后原子 rename）或已存在的**绝对**本地文件路径（内容保护拷贝），其它值在下载前报错：

```bash
make PROFILE=x86_64-clang run OVMF_FIRMWARE_SOURCE=/abs/path/to/OVMF.fd
```

QEMU 使用当前 profile 的固件和选定集合或测试变体的镜像。

手动启动 QEMU 时先解析路径：

```bash
make PROFILE=x86_64-clang print-run-paths
#   firmware=/home/.../build/x86_64-clang/firmware/OVMF.fd
#   image=/home/.../build/x86_64-clang/image/disk.img
```

再把这两条路径分别填入 `-drive if=pflash,format=raw,readonly=on,file=<firmware>` 与 `-drive file=<image>,format=raw,...`。

### 输出路径（profile 布局）

`x86_64-clang` profile 的全部输出位于 `build/x86_64-clang/`：

| 路径 | 内容 |
| --- | --- |
| `build/<profile>/artifacts/kernel.bin` | 内核 |
| `build/<profile>/artifacts/user/<name>.elf`、`busybox.elf` | 用户程序（variant 时在 `artifacts/user/<variant>/`） |
| `build/<profile>/artifacts/uefi/BOOTX64.EFI` | EFI 应用 |
| `build/<profile>/image/disk.img` | 默认集合（`base`）普通磁盘镜像 |
| `build/<profile>/image/sets/<set>/disk.img` | 非默认集合普通磁盘镜像 |
| `build/<profile>/image/<variant>/disk.img` | 默认集合下的测试 variant 镜像（如 `systest`、`doom-test`） |
| `build/<profile>/image/sets/<set>/<variant>/disk.img` | 非默认集合下的测试 variant 镜像 |
| `build/<profile>/sysroot` | 指向当前 generation 的符号链接 |
| `build/<profile>/sysroot-generations/<id>/` | 不可变 sysroot generation |
| `build/<profile>/kernel`、`user`、`libc`、`uefi`、`uefi-runtime`、`thirdparty/` | 组件专有中间产物 |
| `build/<profile>/staging/<component>/` | 组件安装暂存树 |
| `build/<profile>/host-tools/mkdisk` | 宿主构建工具 |
| `build/<profile>/host-test` | 宿主测试对象与二进制 |
| `build/.locks/<profile>/publish` | 发布锁（在 `build/<profile>/` 之外，`clean` 不删除） |

项目根 `kernel.bin` 与 `disk.img` 是默认 profile、默认镜像集合产物的**单向兼容副本**（内容保护：内容相同则不覆盖）。

### 镜像集合（IMAGE_SET）

普通产品镜像按 `config/image-sets/` 中的声明式集合组合，默认集合为 `base`；交互式 `run` 入口（`run`、`run-kvm`、`run-virtio`、`run-usb`、`run-aarch64-uefi`、`debug`）在未显式指定 `IMAGE_SET` 且未启用测试/变体开关时默认使用完整集合 `compat`。集合根定义为：

- 默认集合：`build/<profile>/image/`（`IMAGE_SET == IMAGE_SET_DEFAULT`）
- 非默认集合：`build/<profile>/image/sets/<set>/`（不同集合的镜像、`rootfs.manifest`、`rootfs.next` staging 树和可写测试盘完全隔离）

可用集合：

| 集合 | 根包 | 用途 |
| --- | --- | --- |
| `base`（默认） | `base-files`, `init`, `libc`, `busybox`, `ospkg`, `fand` | 最小可启动系统、按需安装；不含 SSH、桌面、SDK、游戏或测试程序 |
| `compat`（交互 `run` 默认） | `base` + `dropbear`, `desktop`, `tinycc`, `games`, `apps`, `tests`, `sqlite3`, `dte` | 完整集合；交互 `run` 默认启动它 |
| `desktop` | `base` + `desktop` + `gui-libs` | 图形桌面与终端 |
| `ssh` | `base` + `dropbear` | SSH 维护入口；凭据只在实例盘注入 |
| `dev` | `base` + `tinycc` | C SDK / 编译器 |
| `games` | `base` + `games` | 游戏载荷 |
| `test-gui` / `test-monitor` / `test-driver` / `test-suite` | 对应测试载荷（声明 `allow_test_payload` 或测试根包） | 仅测试场景使用 |

- `IMAGE_SET=<name>` 显式选择集合。未显式设置时，`test-qemu` 套件自动映射：`gfx`/`gui`/`resolution`/`gui-desktop`/`terminal-wm`/`wm` → `test-gui`，`monitor` → `test-monitor`，`driver-model` → `test-driver`，`dynamic-smp-product`（以及 aarch64 `test-aarch64 MODE=user-runtime USER_RUNTIME_CASE=fp|map-shared|dynamic-smp-product`）→ `test-suite`；其余目标使用默认 `base`。显式 `IMAGE_SET` 始终优先于映射。
- 普通镜像不再由制镜器或 `ospkg` 合成 `/etc/inittab`；需要自启动的程序直接通过各自软件包在 `/etc/inittab.d/` 下提供 drop-in 文件（例如 `10-tty1.conf`、`20-fand.conf`、`30-dropbear.conf`、`50-console.conf`），由 `/bin/init` 按字典序加载（同 `id` 后加载者覆盖前者；测试变体仍可通过显式注入 `/etc/inittab` 覆盖）。
- 项目根 `disk.img` 仅默认 profile 且默认集合拥有实体兼容副本；显式构建非默认集合时，`disk.img` 是只构建该集合 `disk.img` 的 phony 别名，不会覆盖默认集合并发产物。
- 清单或包内容变化会使旧 staging 树失效并被拒绝复用；不同集合不共享可写测试盘。
- 预算门禁：`make PROFILE=x86_64-clang IMAGE_SET=base check-image-budget` 读取 `config/image-budget.json`，检查 `base` 的已用块、已用字节、文件数、inode 与最大事务预留量不超过上限且相对 `compat` 有下降，并确认剩余空间足以完成最大包事务；CI 对 x86_64 与 aarch64 均执行此门禁。

## 常见问题和解决方案

### 编译失败

**问题：找不到 clang 或其他编译工具**

解决方案：确保已正确安装所有编译工具和依赖项。工具链可覆盖：`make CLANG=clang-22 kernel.bin`（详见 [`toolchain.md`](toolchain.md)）。

**问题：缺少固件（OVMF.fd）**

解决方案：无需手动下载。x86_64 profile 在首次使用 QEMU 入口时自动从 `OVMF_FIRMWARE_SOURCE` 获取固件到 `build/<profile>/firmware/OVMF.fd`；用 `make PROFILE=x86_64-clang print-run-paths` 查看当前固件/镜像路径。

**问题：`PROFILE='...' lacks capability '...'`**

解决方案：该 target 在当前 profile 下不可用。改用具备对应能力的 profile，或换用与 profile 匹配的 target。

### 运行失败

**问题：QEMU 无法启动**

解决方案：检查 QEMU 是否正确安装；profile 固件会自动获取，可用 `make PROFILE=x86_64-clang print-run-paths` 确认固件/镜像路径（首次 QEMU 运行会创建 `build/<profile>/firmware/OVMF.fd`）。

**问题：系统启动后无输出**

解决方案：检查 QEMU 的串口输出和 `LOG_TARGET` 设置，参见[日志规范](../log/log.md)。

### 清理项目

```bash
make clean
```

此命令持有发布锁并确认没有 generation read lease 后，删除 `build/x86_64-clang/`（不会删除 `build/.locks/` 或其他 profile 的目录），并删除默认 profile 拥有的项目根兼容文件（`disk.img`、`kernel.bin`）。非默认 profile 的 `make PROFILE=<name> clean` 只删除该 profile 的 `build/<profile>/`，不动项目根兼容文件。

## 运行与调试

### x86_64 启动

```bash
make run
```

运行 QEMU（`-M q35 -smp 2`）+ OVMF 固件 + 磁盘镜像，串口输出到 stdio。

```bash
make run-kvm        # KVM 加速
make run-virtio     # virtio-net-pci 代替 e1000
```

### GDB 调试

```bash
make debug
```

启动 QEMU 暂停 + GDB remote server 监听 :1234。另一个终端：

```bash
gdb build/x86_64-clang/kernel/kernel.elf
# target remote localhost:1234
# break kernel_main / continue / ...
```

`.vscode` 下的 VS Code 配置也驱动 `make debug`。

### AArch64 UEFI 启动

```sh
make PROFILE=aarch64-clang run
make PROFILE=aarch64-clang AARCH64_PLATFORM=rpi5 image
make PROFILE=aarch64-clang AARCH64_PLATFORM=dragon-q8b image
```

QEMU virt 使用 `qemu-system-aarch64` 和 `build/aarch64-clang/firmware/QEMU_EFI.fd`。可用 `AARCH64_UEFI_FIRMWARE_SOURCE` 指定本地固件绝对路径或 HTTPS 地址。板卡镜像位于 `build/aarch64-clang/image/<平台>/disk.img`，启动块地址及平台差异见[架构说明](../arch.md#启动块平台配置化加载地址层)。

两种 QEMU 入口默认打开 GTK 窗口，串口输出到标准输出。无图形环境可加 `DISPLAY=none`，或运行相应的[引导测试](../testing/suites.md)。

`DISPLAY` 恰为 `gtk`（默认值）时自动补 `zoom-to-fit=off,show-cursor=on`——`show-cursor=on` 使 GTK 在 grab 或绝对指针模式下仍显示窗口指针（否则置 `GDK_BLANK_CURSOR` 隐藏，显示的是宿主默认箭头，非 guest 自绘光标位图）；其余值原样透传给 `-display`，需自行携带这些子选项。要确认 guest 上传的光标位图本体，用支持 RichCursor 的 VNC 客户端连接 `DISPLAY="vnc=127.0.0.1:0"`。

## 测试入口

首次检出先运行 `make lib`，再执行宿主测试。系统调用测试与内核自测分别运行，避免自测线程干扰进程生命周期用例。x86_64 使用 `test-host` 和 `test-static`，AArch64 的产物审计使用 `make PROFILE=aarch64-clang test-aarch64-audit`。

```sh
make lib
make test-host
make test-static
make test-qemu SUITE=phase-0
make OS01_SYSTEST=1 test-syscall
make KERNEL_SELFTEST=1 test-kernel-selftest
make PROFILE=aarch64-clang test-aarch64 MODE=boot-contract
make test-harness
```

`make test` 运行本地快速检查。用 `make help` 查看目标，按[测试规范](../testing/testing-policy.md)选择测试层级。

| 目标 | 检查内容 |
| --- | --- |
| `test-static` | 19 项静态审计（runtime-audit、stack-canary-audit、stack-canary-audit-cli、validate-kernel、runtime-link-order、kernel-runtime-link、syscall-boundary、kernel-layout、kernel-canary-contract、header-object-audit、stack-frame-audit、driver-model-boundary、intr-dispatch-audit、arch10-capacity-audit、assertion-policy、boot-boundary、wm-proto-idl、user-canary、archive-audit） |

### 测试别名与独立检查

`test-syscall` 是保留的转发别名（alias policy）。按 [AGENTS.md](../../AGENTS.md) 从仓库根目录运行 `make OS01_SYSTEST=1 test-syscall`。它转发到 `test-qemu SUITE=systest`。顶层 Make 要求 `OS01_SYSTEST=1`，并拒绝同时设置 `KERNEL_SELFTEST=1`。

| 目标 | 用途 |
| --- | --- |
| `test-runtime` | 编译器运行时与链接检查 |
| `test-kernel-layout` | x86_64 内核 ELF 布局 |
| `test-kernel-canary-contract` | 内核栈保护编译选项 |
| `test-user-canary` | 用户态栈保护 |
| `test-pmm-boot-reservation` | PMM 启动期内存保留 |
| `test-doctor` | 比较本机工具版本与 CI 配置 |
| `ci-local SUITE=phase-0` | 在本地 CI 容器中运行指定套件 |

AArch64 的 [MODE=sched 与其他验收入口](../testing/suites.md#aarch64-测试)说明调度器夹具和诊断 DTB。

## 锁序检查器调试构建（`KERNEL_LOCKDEP=1`）

- 启用方式：`make PROFILE=x86_64-clang KERNEL_LOCKDEP=1 kernel`（或 `image`），以及 `make PROFILE=aarch64-clang AARCH64_PLATFORM=qemu-virt KERNEL_LOCKDEP=1 kernel`（或 `image`）。
- 隔离产物路径：`KERNEL_LOCKDEP=1` 将编译产物输出至 `build/<profile>/kernel/lockdep/kernel.elf` 与 `build/<profile>/image/lockdep/disk.img`，不覆盖默认 `artifacts/kernel.elf`。
- 非调试零开销：`KERNEL_LOCKDEP=0`（默认）不编译 `kernel/sync/lockdep.c`，所有 `lockdep_*` 与 `CONC_SCHED_POINT()` 宏完全消除，`llvm-nm` 审计无残留符号。

## 每核事件追踪调试构建（`KERNEL_EVENT_TRACE=1`）

- 启用方式：`make PROFILE=x86_64-clang KERNEL_EVENT_TRACE=1 kernel`（或 `image`），以及 `make PROFILE=aarch64-clang AARCH64_PLATFORM=qemu-virt KERNEL_EVENT_TRACE=1 kernel`（或 `image`）。可与 `KERNEL_LOCKDEP=1` 叠加。
- 隔离产物路径：内核输出至 `build/<profile>/kernel/<变体>/kernel.elf`，镜像输出至 `build/<profile>/image/<变体>/disk.img`。变体名按 `testd`、`lockdep`、`event-trace` 的顺序以连字符拼接：`KERNEL_LOCKDEP=1 KERNEL_EVENT_TRACE=1` 为 `lockdep-event-trace`；再叠加 `OS01_TESTD=1` 时镜像为 `testd-lockdep-event-trace`，内核目录为 `lockdep-event-trace-testd`（该内核额外携带仅测试使用的探针钩子）。
- 关闭零开销：`KERNEL_EVENT_TRACE=0`（默认）不编译 `kernel/trace/`，`event_trace_emit()` 展开为不求值的空宏，内核不含任何追踪符号，`/proc` 根目录没有 `trace`。
- 仅用于可信调试环境：启用后 `/proc/trace` 只读，所有能读 procfs 的进程都能看到系统范围的 PID 与时序。

## 过时代码与配置治理

- **PR 门禁入口**：`make check-debt [DEBT_BASE=<ref>]`（不解析产品 Make 配置、不构建产物、不下载依赖）。校验 `config/retirements.json` 与仓库内配置断链（`recipe-source-missing`、`image-root-unknown`）。传 `DEBT_BASE` 时只拦截相对于基点新增的断链。退出状态：`0` 通过、`1` 存在配置断链、`2` 退役记录或输入读取错误。
- **周报入口**：`make report-debt [DEBT_OUTPUT=build/debt] [DEBT_PREVIOUS=<json>]`，输出 `report.md` 和 `report.json`（每周一 04:30 UTC 由 `.github/workflows/debt.yml` 自动运行并上传 90 天产物）。仅当探针采集错误或主动传入的 `DEBT_PREVIOUS` 无法读取时返回 `2`；到期记录、候选数量和覆盖空白均不改变退出状态。
- **退役记录**：登记在 `config/retirements.json`（`schema_version: 1`），每条必填 `id`（唯一）、`target`（`{"path":"..."}` 或带 `"member":["k1","k2"]` 的 JSON 成员）、`owner`、`reason`、`review_by`（严格 `YYYY-MM-DD` UTC）、`exit_condition`、`tracking`。
- **维护节奏**：每周约 30 分钟复审到期项与优先候选，确认退役项通过小型 PR 删除并同步现行文档、目录与退役记录；决定续期时更新 `review_by` 与保留依据；决定长期支持时写入接口文档并移除记录。每月回顾在途、逾期、确认和完成数量、覆盖缺口以及与镜像预算并行的代码净增减。
