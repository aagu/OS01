# 测试套件与验收方法

从仓库根目录执行。通用命令见[构建指南](../build/build.md#测试入口)，新增测试见[测试规范](testing-policy.md)。

## 目标与参数

运行 `make help` 查看可用入口。完整套件与场景映射以 `config/test-catalog.json` 和 `config/test-scenarios.json` 为准。

| Bucket | Flag | 取值 | 运行内容 |
| --- | --- | --- | --- |
| `test-qemu` | `SUITE=` | `phase-0`、`systest`、`inittab-phase`、`network`、`gfx`、`resolution`、`driver-model`、`monitor`、`terminal-present`、`gui`、`intr-x86`、`boot-lifecycle`、`boot-irq-time`、`boot-failure`、`boot-contract`、`boot-services`、`arch10-capacity`、`arch6-fsstress`、`doom` | `qemutests/run_test.py <SUITE>` 对匹配的 variant 镜像（`gfx`/`resolution`/`driver-model`/`monitor`/`terminal-present`/`gui` 用普通镜像；`resolution`/`monitor`/`terminal-present`/`gui`/`doom` 各自拉私有 QEMU 进程）；`intr-x86` 走专属目标 `test-qemu-intr-x86` → `qemutests/x86_intr_fault.py`，自建隔离 fault 变体 |
| `test-qemu-usb-boot` | `USB_BOOT_CASE=` | `readonly`（默认）/ `dual` / `ahci` / `persistence` / `superspeed` / `hub` | 运行器经共享构造器 `qemutests/harness/qemu_cmd.py::build_qemu_x86(storage="usb")` 生成 USB-only 拓扑；不经 `run_test.py`（它总会追加 AHCI 根盘）。已登记生成的 suite catalog 与 nightly bucket |
| `test-aarch64` | `MODE=` | `smp`、`no-ack`、`gic-spi`、`sync-fault`、`serror`、`exception-trace`、`m3-probe`、`sched`、`m1-ram`、`m1-sparse`、`m1-arena-exhaust`、`m1-table-exhaust`、`m1-ap-bad-root` | `qemutests/aarch64_*.py` 之一 |
| `test-contract` | `PROFILE=` | `x86_64-clang`、`aarch64-clang` | `qemutests/build_contract.sh <PROFILE> <mode>` 按 profile mode 列表 |
| `test-host` | — | — | `os01_submake hosttests` + `pmm_boot_reservation_test.py` |
| `test-static` | — | — | 20 项静态审计（runtime-audit、stack-canary-audit、stack-canary-audit-cli、validate-kernel、runtime-link-order、kernel-runtime-link、syscall-boundary、kernel-layout、kernel-canary-contract、header-object-audit、stack-frame-audit、driver-model-boundary、gui-build-audit、intr-dispatch-audit、arch10-capacity-audit、assertion-policy、boot-boundary、wm-proto-idl、user-canary、archive-audit） |
| `test-kernel-selftest` | — | — | 启动 selftest 镜像 variant（`KERNEL_SELFTEST=1`）并解析 `[selftest]` 标记 |
| `test-harness` | — | — | Python `unittest` 框架回归（`TEST_HARNESS_MODULES` 列表；不启动 QEMU，含场景与契约校验） |

测试场景与分层职责规范参见 [`docs/testing/testing-policy.md`](testing-policy.md)；场景映射清单位于 `config/test-scenarios.json`（由 `python3 qemutests/scenario_catalog.py --check` 校验）。可通过 `make print-host-test-inventory` 打印宿主测试清单（由 `mk/generated/test-registry.mk` 提供 `HOST_TEST_INVENTORY`、`TEST_BINS` 与 `TEST_EXIT_STATUS_BINS`）；新增宿主测试只需在 `hosttests/cases/test_<name>.c` 头部声明 `@os01-test` 元数据并在对应 `hosttests/mk/<subsys>.mk` 中补充链接规则后运行 `make regen-test-catalog` 并提交生成物（不再手工调用 `register_host_test` 或手写 `TEST_BINS`）。端到端与架构套件清单通过 `make print-test-catalog` 导出 TSV（`TEST_QEMU_SUITE_IDS`、`TEST_QEMU_FLAVOR_*`、`TEST_QEMU_IMG_*` 与 `TEST_SUITE_CATALOG_DATA` 均由 `mk/generated/test-dispatch.mk` 生成，并在 `test-qemu` 解析期校验 `SUITE` 合法性），包含 13 个字段（`id profile capability variant cpus memory_mib timeout_s image_policy resource tier entrypoint prepare_target run_target`），由 `python3 qemutests/test_catalog.py --check` 校验其元数据完整性与 CI 调度归属（`--tier pr|nightly --format json` 导出过滤后的配置）。

**`test-harness`** 验证 runner、归档及框架契约。先跑框架退出码与 CI 日程检查，再由
`run_framework_tests.py` 运行生成的 `TEST_HARNESS_MODULES` 清单，不做目录自动发现。
直接运行的 QEMU 套件不放进该清单；需要真实 sysroot 的 `test_arch9_build_contract`
放在独立的 `test-contract` 里。

**独立的测试目标**（不归入任何 bucket，因为它们使用不同的 harness 或镜像 variant）：

| 独立目标 | 不归入 bucket 的原因 |
| --- | --- |
| `test-syscall-repeat` | 使用 `x86_64_systest_repeat.py`（与 `run_test.py` 不同）和普通镜像 variant |
| `test-curl-dns` | 使用 `qemutests/curl_dns_e2e.py` 与独立隔离以太网夹具，双架构 testd 镜像 |
| `test-curl-tls` | 使用 `qemutests/curl_tls_e2e.py` 与宿主 TLS 1.2/HTTP 夹具，双架构常规 base 镜像 |
| `test-aarch64-ssh` | 使用 `qemutests/aarch64_ssh_e2e.py`、`IMAGE_SET=ssh` 镜像与 QEMU hostfwd `127.0.0.1:2222 -> :22`，需宿主 `ssh`/`ssh-keygen` |
| `test-job-control-e2e` / `test-aarch64-job-control-e2e` | 使用 `qemutests/job_control_e2e.py` 与 PTY 镜像，双架构独立入口（`test-qemu` 的 `SUITE=` 会拒绝）；可加 `KERNEL_LOCKDEP=1`，已接入夜间 CI |
| `test-user-canary` | `test-static` 的子集但可单独调用；前置条件（`USER_ARTIFACTS`、busybox、rootfs 清单）不同 |
| `test-pmm-boot-reservation` | `test-host` 的子步骤；可单独调用以便 PMM-only 调试 |
| `test-event-trace-export` | 由 `test_event_trace` 宿主用例输出真实 C 快照（`kernel/trace/export.c`），交给 `scripts/trace_to_perfetto.py` 校验并逐字节比对；横跨 C 导出器与 Python 校验器 |
| `test-event-trace` | 复用 `qemutests/wm_e2e_test.py --event-trace` 与 `testd` + lockdep + event-trace 镜像，在真实 WM 工作负载周围由客体的 `/bin/test_event_trace` 分块回传 `/proc/trace` 快照；横跨内核追踪、procfs 与 Python 校验器 |

**Focused compatibility checks** 在 alias 窗口期间保留可见于 `make help`，保留其原始的窄行为：

| 目标 | 检查内容 |
| --- | --- |
| `test-kernel-layout` | 仅 x86 kernel ELF 布局 |
| `test-kernel-canary-contract` | 仅 kernel canary 编译旗标契约 |
| `test-aarch64-gic-spi` | 仅 PL011 RX 到 GIC SPI 注入 |
| `test-resolution-host` | 分辨率切换器宿主聚焦测试分发（`RES_CASE=`） |
| `test-intr-irq-x86` | x86 IRQ production-chain host subset；执行 `test_intr_irq_x86`，仍注册于 `test-host`；要求 rootfs 能力 |
| `test-monitor-host` | monitor 宿主聚焦测试分发（`CASE=`，见下） |
| `test-gui-host` | GUI 宿主聚焦测试分发（`CASE=`，见下） |
| `test-libc-host` | libc 补全计划宿主聚焦测试分发（`LIBC_CASE=`，见下） |

## 宿主聚焦测试

### monitor 聚焦 CASE（`test-monitor-host CASE=`）

`make PROFILE=x86_64-clang test-monitor-host CASE=collect` 运行单个聚焦组。
合法 CASE 为 `file accounting pmm procfs collect model render`；省略、空值或
纯空白执行全部七组。只接受一个精确的 CASE 名称；`CASE=all` 不属于此接口，
执行完整组应省略 CASE。未知值、通配符及多个 CASE 均报错并列明合法值。
此入口要求 profile 的 `rootfs` 能力；能力不足或 CASE 非法时，在任何递归
构建前失败，包括 `-n` 和 `-j` 调用。分发回归接入 `make test-harness`。

### GUI 聚焦 CASE（`test-gui-host CASE=`）

GUI-2 plan（2026-10-20）引入 `make PROFILE=x86_64-clang test-gui-host CASE=<name>`。合法取值由 `mk/components/test-host.mk` 中 `test-gui-host` 的 `host_case_group` 生成调用（`test-gui-host` 的 case 列表 + `case:hosttests-target` 映射，二者即单一事实来源）定义：

| CASE | 内容 |
| --- | --- |
| `platform` | GUI 平台后端（显示、tick、flush、生命周期） |
| `lvgl` | LVGL 移植层的宿主断言 |
| `devfs-input` | file-aware devfs read/poll 分派契约（host 编译真实的 `kernel/fs/devfs.c` + `file.c` + `poll.c`） |
| `input-frame` | PS/2 成帧（Set 1 序列、E0 前缀、帧完整性） |
| `input-route` | 内核输入路由与租约裁决 |
| `input-decode` | 扫描码 → 字符解码（修饰键、Caps 锁存） |
| `input-nonce` | 输入 nonce / 会话隔离 |
| `input-platform` | 输入与平台的挂接契约（每平台至多一个 input） |
| `input-lvgl` | LVGL indev 路径（光标、焦点、重复、取消协议） |

`CASE=all`（或不指定 `CASE`）跑全部。**只存在这一个列表**——不维护第二份并行的 CASE 清单。新增宿主二进制必须同时接入 `hosttests/Makefile::TEST_BINS`、`run_hosttests` 协议与本 focused 入口。

所有测试**只**从仓库根的 make 入口运行：`make PROFILE=x86_64-clang test-gui-host CASE=...`。**不要**用 `make -C hosttests`。

### libc 聚焦 CASE（`test-libc-host LIBC_CASE=`）

libc 补全计划（2026-11-08）引入 `make PROFILE=x86_64-clang test-libc-host LIBC_CASE=<name>`。合法取值由 `mk/components/test-host.mk` 的**单一列表** `LIBC_HOST_CASES` 定义（计划固定集合）：

```
api alloc env shutdown stream append io line format integer float scan time path dir regex
```

`LIBC_CASE=all`（或不指定）跑**已交付**的组。已交付集合由 `LIBC_HOST_DELIVERED_CASES`（从 `LIBC_HOST_MAPPING` 自动派生）记录，每个补全任务只需向 `LIBC_HOST_MAPPING` 追加一项映射（规则由 `_host_case_strict_init` 自动生成）：

| CASE | 内容 | 交付任务 |
| --- | --- | --- |
| `api` | 公开头契约：每个公开头自包含、跨 TU 只有一份定义、C++ 消费者拿到 C linkage；同时链接 `os01_` 前缀的生产对象 | T1 |
| `alloc` | 分配器的溢出检查与对齐分配：`calloc`/`reallocarray` 的乘法溢出、`posix_memalign`/`aligned_alloc` 的参数检查 | T2 |
| `env` | 单一环境变量表与逐项归属：`setenv`/`unsetenv`/`putenv`/`clearenv` 的可见性、借用语义与失败原子性 | T3 |
| `shutdown` | `shutdown(2)` 接真实 `SYS_shutdown`：参数转发、errno 映射、非法的 `how` 报 `EINVAL` | T4 |
| `stream` | 流状态机：`feof`/`ferror`/`clearerr`/`ungetc`（含 unlocked 版）与标准流生命周期 | T5 |
| `append` | 内核真实 `O_APPEND` 的原子追加（跨独立 fd 与共享 fd） | T6 |
| `io` | `fopen`/`fdopen`/`fclose`/`fread`/`fwrite` 与真实 `fcntl`、完整项 IO、close 错误 | T7 |
| `line` | 字符与行接口：`fgetc`/`getc`/`putc`/`fileno`/`fgets`/`getdelim`/`getline`（含 unlocked 版） | T8 |
| `format` | `dprintf`/`vdprintf`/`asprintf` 与 `fseek`/`fseeko`/`ftell`/`ftello`/`rewind`/`freopen` | T9 |
| `integer` | 整数转换：`strtol`/`strtoul`/`strtoll`/`strtoimax`/`strtoumax` 的范围、负号、endptr 与进制 | T10 |
| `float` | 浮点转换：`strtod`/`strtof`/`strtold` 按目标精度的舍入、特殊值与范围错误 | T11 |
| `scan` | `sscanf`/`vsscanf`：字段宽度、长度修饰符、`%n` 与扫描集 | T12 |
| `time` | 日历换算与 POSIX TZ：`gmtime`/`localtime` 及 `_r`、`mktime`、`strftime`、`strptime`、`ctime`/`asctime` | T13 |
| `path` | `realpath` 与 `exec` 家族：`execl`/`execlp`/`execle`/`execvp` 的参数、环境与 PATH 搜索 | T14 |
| `dir` | `opendir`/`readdir`/`closedir`/`dirfd`/`fdopendir`/`scandir`/`alphasort`：fd 归属、条目复制与排序 | T15 |
| `regex` | POSIX 正则引擎 | **未交付**（2026-11-09 用户决定本期不实现，命令按"已登记未交付"失败） |

行为约定：

- `test-libc-host` 需要 `rootfs` 能力（与 `test-monitor-host` / `test-gui-host` 相同）；
- 非法 `LIBC_CASE`（不在上面的固定集合内）在任何递归构建之前失败，退出码非零并列出合法取值；
- 已在固定集合内但**本阶段尚未交付**的 case 同样失败（非零），并打印已交付组，避免把“没有这个组”误报成通过；
- `LIBC_HOST_CASES`（合法性）与 `LIBC_HOST_DELIVERED_CASES`（已交付）分工不同：前者由计划固定，后者逐任务增长。

公开接口清单（哪些头、哪些接口、哪个任务负责）保存在 `scripts/audit_libc_api.py`，是唯一真源；宿主测试用的 C 清单由该脚本在构建时生成，测试与审计脚本不会各持一份。审计脚本同时检查：清单与头文件是否漂移、每个头是否被归类、用户 libc 的全量接口是否已导出、libk 是否仍导出既有子集。

归档侧的审计（导出符号、libk 子集未退化）有独立入口：

```
make PROFILE=x86_64-clang test-libc-api-audit   # 用户 libc + libk 归档审计
make PROFILE=aarch64-clang test-libc-api-audit  # 仅 libk（aarch64 不产出 libc.a）
```

libk 基线按 profile 区分（x86_64 与 aarch64 的 `libk.a` 导出集合不同），脚本接受 `--profile`，默认从归档路径推断。

### libm 的归属审计

数学库由独立的 `usr/lib/libm.a` / `libm.so` 承载，来源是 libc stage（`libc/math/*.c`：16 个 vendored musl 1.2.5 基础代数符号 + 3 个自包含 C11 硬件浮点符号 `cos`/`acos`/`pow`）：

- **归属**：`test-libc-api-audit` 断言这 19 个符号（`fabs/fabsf`、`copysign/copysignf`、`floor/floorf`、`ceil/ceilf`、`trunc/truncf`、`round/roundf`、`fmod/fmodf`、`sqrt/sqrtf`、`cos`、`acos`、`pow`）**只**由 `libm.a` 导出，`libc.a` 与 `libk.a` 都不得定义它们——内核因此保持 FP-free。静态调用方需显式链接 `-lm`（如 `user/doom/app.mk` 及所有静态 `-lgfx` 消费者）。
- 历史上针对用户态 `libm.a` 的零浮点反汇编审计（`test-libm-asm`）因双架构 EL0 硬件 FP/SIMD 上下文切换已完善而于 2026-12-27 退役。

所有测试**只**从仓库根的 make 入口运行：`make PROFILE=x86_64-clang test-libc-host LIBC_CASE=...`。**不要**用 `make -C hosttests`。

### GUI 头文件的发布规则（single-writer sysroot）

`libgui` 已于 2027-01-01 退役，当前 GUI 运行时分解为四个职责库，每个组件 Makefile 的 `install` 只把各自的公开头与库/许可证写入私有 staging 树，再由 `mk/components/sysroot.mk` 作为**唯一写入者**原子发布 `build/<profile>/sysroot`：

- `libgfx`：`<gfx.h>` / `<gfx_tokens.h>` / `<gfx_m3.h>` / `<gfx_icon.h>` / `<gfx_cursor_icon.h>` / `<gfx_font.h>` / `<gfx_cjk_font.h>`（`libgfx.a` / `libgfx.so`）；
- `libinput`：`<input/{input,ps2,mouse,device}.h>`（`libinput.a`）；
- `libwm`：`<wm/...>`（`libwm.a` / `libwm_server.a` / `libwm.so`）；
- `libui`：`<ui/{theme,layout,state,canvas,wm_bridge,ui,widgets}.h>`（`libui_theme.a` / `libui.a` / `libui.so`）。

不得发布私有内部头、测试注入接口或 `libgui` 遗留头；`libgui` 源码目录、构建目标与 `gui-install.stamp` 已删除。

`make PROFILE=x86_64-clang sysroot` 之后可以直接核对发布面：

```sh
ls build/x86_64-clang/sysroot/usr/include/{gfx.h,ui,wm,input}
```

## 运行方式

### 日常检查与宿主测试

```bash
make test                            # 本地快速检查（默认 x86_64 profile）
make test-host                       # 仅宿主回归
make test-monitor-host CASE=file      # 只跑指定子系统的用例
```

`make test` 和 `make test-host` 需要 `x86-qemu` 能力。新工作树先执行 `make lib`。快速检查覆盖目录漂移、宿主回归、框架退出码契约和断言规范审计。完整框架回归和静态审计分别用 `make test-harness` 和 `make test-static`。

涉及 syscall、内核内部机制或架构启动的改动，仍需分别运行 `make OS01_SYSTEST=1 test-syscall`、`make KERNEL_SELFTEST=1 test-kernel-selftest` 或相应的 `test-aarch64` 用例；不要把 syscall 和内核自测的构建开关合用。

### QEMU E2E 测试（variant-isolated images）

每个 x86 E2E 目标将其镜像 **variant** 构建到独立目录，并通过 `DISK_IMG` 环境变量对那个精确镜像运行 `qemutests/run_test.py`。Variant 构建**绝不删除或覆盖**所属集合的普通镜像（默认集合为 `build/x86_64-clang/image/disk.img`，显式集合为 `build/x86_64-clang/image/sets/<set>/disk.img`）：variant 构建前后记录普通镜像的 sha256（`image/normal.before` / `image/normal.after`）并比对，因此触碰普通镜像的 variant 构建会大声失败。需要桌面、测试或驱动载荷的套件自动选择对应集合（见“镜像集合（IMAGE_SET）”），普通 `phase-0` 等套件使用默认 `base` 集合。

| 目标 | Variant 镜像 | 套件 |
| --- | --- | --- |
| `make test-qemu SUITE=phase-0` | 普通 `build/<profile>/image/disk.img` | 启动 + shell 提示符 |
| `make test-qemu-usb-boot` | 普通 `build/<profile>/image/disk.img`（只读 USB 拓扑；源镜像前后 sha256 由专用目标比对） | USB boot 门禁的**单组**入口（见下文 `test-qemu-usb-boot` 小节）：证明 profile OVMF 从 USB-only `qemu-xhci` + `usb-storage` 加载 `BOOTX64.EFI` + `kernel.bin`，内核枚举出 MSC 接口、发布 USB 盘并按固件 ESP GUID 挂载 usba 根。`readonly` 即承载完整证据链的 USB-only 基础门禁 |
| `make OS01_SYSTEST=1 test-qemu SUITE=systest` | `build/<profile>/image/systest/disk.img` | syscall E2E（`OS01_SYSTEST=1`） |
| `make INITTAB_FILE=config/inittab.test test-qemu SUITE=inittab-phase` | `build/<profile>/image/inittab-test/disk.img` | inittab 阶段派发（`INITTAB_FILE=config/inittab.test`） |
| `make OS01_NETTEST=1 test-qemu SUITE=network` | `build/<profile>/image/nettest/disk.img` | 网络回归（`OS01_NETTEST=1`） |
| `make SMP=4 test-qemu SUITE=arch6-fsstress` | `build/<profile>/image/userspace-test/disk.img`（`OS01_USERSPACE_TEST=1`，runner 注入 `test.plan` 步骤） | ARCH-6 四核 FS 并发压测（`SMP=4` 为强制 gate；`QEMU_SMP` 若设置必须同为 4） |
| `make test-qemu SUITE=gfx` | `build/<profile>/image/sets/test-gui/disk.img`（套件自动映射 `test-gui`） | ring-3 gfx / terminal |
| `make test-qemu SUITE=gui-desktop` | `build/<profile>/image/sets/test-gui/testd/disk.img`（套件自动映射 `test-gui`；`OS01_TESTD=1`） | wm + Material shell 键盘导航、终端历史与退出 E2E（SMP 1/2） |
| `make test-qemu SUITE=resolution` | `build/<profile>/image/sets/test-gui/disk.img`（每次运行复制为私有副本） | 分辨率切换 surface/session 验收（QMP + `setres`） |
| `make FB_RESOLUTION_TEST=1 test-qemu SUITE=resolution` | `build/<profile>/image/resolution-test/disk.img` | 隔离故障子集（`/dev/fbtest`） |
| `make test-qemu SUITE=driver-model` | `build/<profile>/image/sets/test-driver/disk.img`（套件自动映射 `test-driver`；matrix harness 另建 fault 变体） | 驱动模型矩阵 |
| `make test-qemu SUITE=monitor` | `build/<profile>/image/sets/test-monitor/disk.img`（套件自动映射 `test-monitor`；`-snapshot` 只读启动，1/2/8 核各自拉 QEMU） | 终端 monitor 1/2/8 核矩阵 + 终端生命周期（q/SIGINT/SIGTERM/`--samples`/EOF）|
| `make test-qemu SUITE=terminal-present` | 隔离变体镜像 `build/<profile>/image/terminal-present/disk.img`（套件自带 `TERM_PRESENT_TEST=1` → `USER_DEBUG=1`，普通镜像串口保持干净） | Task 6 聚焦 QEMU 套件：GFX_PRESENT_RECT 像素正确性（QMP 截图）+ terminal 内 monitor ≥30 s 稳态字节/ns/窗口门控，对照 Task-3 baseline manifest；可通过 `TERMINAL_PRESENT_BASELINE_LOG` 覆盖 baseline 路径（默认 `qemutests/baselines/terminal-present/serial.log`，仓库内持久副本；原始 /tmp 证据已丢失）|
| `make test-qemu SUITE=gui` | `build/<profile>/image/sets/test-gui/disk.img`（套件自动映射 `test-gui`；`-snapshot` 只读启动，1/2 核各自拉 QEMU） | GUI-1 LVGL 平台后端与故障注入验收（SMP 1/2 矩阵；boot、smoke、normal_exit、wait_quit、busy_owner、killed_owner、fatal_owner） |
| `make DOOM_TEST=1 test-qemu SUITE=doom` | 隔离变体镜像 `build/<profile>/image/doom-test/disk.img`（`DOOM_TEST=1`） | Doom SMP=1/2 QEMU 集成套件（真实按键注入、截图、生命周期与状态观测） |
| `make test-qemu SUITE=intr-x86` | 隔离故障变体镜像 `build/<profile>/image/intr-x86-fault-{bp,nmi,trace-read,trace-bad-fp}/disk.img`（套件自建，普通镜像不受影响） | x86_64 破坏性中断入口与异常回溯验收：内核 `#BP`（`int3`）、QMP `inject-nmi` 真实硬件 NMI、受保护帧读取修复（`trace-read`）与坏 FP 截断 3 帧回溯（`trace-bad-fp`）。每个用例单核启动、各自编译自己的 kernel/image 变体（选择器 `X86_INTR_FAULT_TEST=bp\|nmi\|trace-read\|trace-bad-fp`），判定只看 guest 串口里的完整原始 fatal 诊断（`do_int3(3)` / `do_nmi(2)` / 3 帧回溯与 `End Kernel Stack Backtrace`）+ ≥1 s 观察窗口；`#BP` 的保存 RIP 必须等于从**变体 ELF** 解析出的续执行标签 `x86_intr_fault_bp_resume`（绝不硬编码）。超时/静默/正常完成都不算通过。运行器：`qemutests/x86_intr_fault.py`（归档在 `build/<profile>/logs/tests/intr-x86/`） |
| `make test-qemu SUITE=boot-lifecycle` | normal 组用普通镜像只读（`-snapshot`），故障组各自隔离 `build/<profile>/image/boot-lifecycle-<case>/disk.img`（套件自建，普通镜像 hash 前后受 cmp 校验） | BOOT-1 CPU 生命周期 8 组矩阵（串行）：normal 1/2/4/8、delay-online 2/4、no-online 2、no-scheduler 2。选择器 `X86_SMP_BOOT_TEST=none\|delay-online\|no-online\|no-scheduler`（经 `KERNEL_EXTRA_CFLAGS` 送达 smp.c 的注入宏；正常构建零注入）。判定只看 guest 串口：`[boot-1] ready/complete`（normal）或唯一 `[boot-1] FATAL cpu=1 stage=<online\|scheduler>`（fatal），≥1 s 观察窗口，runner 自行停止 QEMU，超时/静默/QEMU 自退一律 FAIL。运行器：`qemutests/boot_lifecycle.py`（归档在 `build/<profile>/logs/tests/boot-lifecycle/`）。每 case 90 s 是单次 QEMU 上限，不是矩阵预算 |
| `make test-qemu SUITE=boot-failure` | normal 组用普通镜像只读（`-snapshot`），故障组各自隔离 `build/<profile>/image/boot-failure-<case>/disk.img`（套件自建，普通镜像 hash 前后受 cmp 校验） | BOOT-3 启动失败与降级策略 17 组矩阵（串行）：normal 1/2/4、required-subsys 1/2、optional-subsys 1/2、registration 1、root 1、tty 1、pty 1、stdio 1/2、init 1/2、child-fds 1/2。选择器 `BOOT_FAILURE_TEST=none\|required-subsys\|optional-subsys\|registration\|root\|tty\|pty\|stdio\|init\|child-fds`。判定只看 guest 串口结构化 `[boot-3] FATAL` / `[boot-3] WARN` 与能力哨兵，超时/静默/QEMU 自退一律 FAIL。运行器：`qemutests/boot_failure.py`（归档在 `build/<profile>/logs/tests/boot-failure/`） |
| `make test-qemu SUITE=boot-contract` / `make PROFILE=aarch64-clang test-aarch64 MODE=boot-contract` | normal 组用普通镜像只读（`-snapshot`），变体组各自隔离 `build/<profile>/image/boot-contract-<case>/disk.img`（套件自建，普通镜像 hash 前后受 cmp 校验） | BOOT-4 跨架构阶段契约与依赖拓扑 14 组矩阵（双架构各 7 组：normal 1/2/4、reverse 1/2、missing 1、cycle 1）。选择器 `BOOT_CONTRACT_TEST=none\|reverse\|missing\|cycle`。判定验证三检查点 `[boot-4] checkpoint=<devices\|pre-smp\|runtime> status=ok` 全序、依赖预检与拓扑保序、missing/cycle 真实拒绝。运行器：`qemutests/boot_contract.py`（归档在 `build/<profile>/logs/tests/boot-contract/`） |
| `make test-qemu SUITE=boot-services` | normal 组用普通镜像只读（`-snapshot`），变体组各自隔离 `build/<profile>/image/boot-services-<case>/disk.img`（套件自建，普通镜像 hash 前后受 cmp 校验） | BOOT-5 调度启动与服务解耦 8 组矩阵：normal 1/2/4/8、no-net 1/2、overlap 2/4。选择器 `BOOT_SERVICES_TEST=none\|overlap`。判定验证标桩全序 `[boot-5] vfs-runtime` → `[boot-5] init-created pid=1` → `[boot-5] runtime-ready window=closed`，PID 1 优先分配与并发发布安全。运行器：`qemutests/boot_services.py`（归档在 `build/<profile>/logs/tests/boot-services/`） |
| `make test-qemu SUITE=usb-boot` | 普通镜像与独立 `mkdisk` 生成的 AHCI 镜像各自复制到作业私有副本并注入不同 `/usb-root.txt` 与 `/boot/USBESP.TXT` 标记（`persistence` 还会把测试专用 helper `usb_boot_probe.elf` 仅注入私有副本 `/bin/usb-boot-probe`） | 依次执行 `readonly`、`dual`（USB `bootindex=0` + AHCI `bootindex=1`，验证 AHCI 先注册但内核按固件 ESP GUID 挂载 USB）、`ahci`（AHCI-only 基线）、`persistence`（可写私有副本执行 `/bin/usb-boot-probe` + `sync()` + QEMU trace 校验 `WRITE(10)` `0x2a`→`SYNCHRONIZE CACHE(10)` `0x35`→重启只读回读）、`superspeed`（`p2=0,p3=4` + `speed=4`）、`hub`（USB-only `p2=4,p3=0` + `usb-hub` port 1 + `usb-storage` port 1.2）六组矩阵；单组可用 `make test-qemu-usb-boot USB_BOOT_CASE=<readonly\|dual\|ahci\|persistence\|superspeed\|hub>`。运行器：`qemutests/usb_boot.py` |
| `make test-qemu SUITE=usb-hid` | 普通镜像复制到作业私有副本并仅向该副本注入 `usb_hid_probe.elf`（`/bin/usb-hid-probe`），源镜像前后 sha256 不变 | 依次执行 `direct`/`hub` × `SMP=1`/`2` 四组矩阵（`i8042=off`，QMP `input-send-event` 注入、租约与 PTY 隔离、正常 unbind 后 TTY/shell 恢复、共享 Hub 并发与 detach 后 BOT `WRITE(10)`→`SYNCHRONIZE CACHE(10)`、`device_del` 合成释放）；单组可用 `make test-qemu-usb-hid USB_HID_CASE=<direct\|hub> SMP=<1\|2>`。运行器：`qemutests/usb_hid.py` |
| `make CAPACITY_TEST=1 test-qemu SUITE=arch10-capacity` | `build/<profile>/image/arch10-capacity/disk.img` | 隔离容量验收变体（`CAPACITY_TEST=1`）：12 假块设备 + 40 devfs 节点 + poll32/64 入睡/唤醒 + RLIMIT_NOFILE (64) |

### `test-curl-dns`：CURL-2 双架构同步 IPv4 DNS 验收

```bash
make PROFILE=x86_64-clang test-curl-dns
make PROFILE=aarch64-clang test-curl-dns
```

独立入口先用 `OS01_TESTD=1 IMAGE_SET=base` 构建 testd 镜像
`build/<profile>/image/testd/disk.img`（含 `/bin/testd` 与 `/bin/test_curl_dns`），
再用隔离的 `-netdev socket,id=net0,connect=127.0.0.1:<port>` 以太网连接宿主的
DHCP/ARP/DNS 夹具，在单 CPU、512 MiB 下通过 QEMU socket 帧验证 libc
`getaddrinfo()` 的同步 IPv4 解析。宿主无特权端口、无宿主 DNS、无外网。

四项验收按序为：

1. `literal`：`192.0.2.10` 直接解析成功，不产生 DNS 查询；
2. `a`：`web.os01.test` 经一次受控 IN A 查询解析为 `10.0.2.2`；
3. `missing`：`missing.os01.test` 返回 `EAI_NONAME` 且结果为空（NXDOMAIN）；
4. `silent`：`silent.os01.test` 无应答，返回 `EAI_AGAIN` 且结果为空，耗时在
   4500–7000 ms 窗口内。

运行器 `qemutests/curl_dns_e2e.py` 只依据 `@OS01EV v=2` 的 `dns` 步骤、探针五行
输出与宿主记录判定，串口仅作诊断。每次运行的证据在
`build/<profile>/logs/tests/curl-dns-<arch>/<run-id>/`：`result.json`（schema v2）、
`dns.json`（DHCP ACK 数与逐条查询动作）、`testchan.log`、`serial.log`；
崩溃或超时会在停机前保存 `forensics.json`。该目标拒绝其他 profile 及冲突的
测试变体；`make test-qemu SUITE=curl-dns-x86_64` / `SUITE=curl-dns-aarch64`
会提示改用独立入口。对应夜间 suite 为 `curl-dns-x86_64` 与 `curl-dns-aarch64`。

### `test-aarch64-ssh`：AArch64 SSH 登录验收

```bash
make PROFILE=aarch64-clang test-aarch64-ssh [AARCH64_SSH_PORT=2222]
```

独立入口构建 `IMAGE_SET=ssh` 的 aarch64 镜像（`base` + `dropbear`），离线确认镜像
`/bin/dropbear` 存在且不含任何 `authorized_keys` / Dropbear 主机密钥；把镜像复制为私有
scratch 盘，仅通过 debugfs 注入一次性的 ed25519 公钥（`/root/.ssh/authorized_keys`，0600），
再用 QEMU 用户网络 `hostfwd=tcp:127.0.0.1:<port>-:22`（默认 2222）启动。运行器
`qemutests/aarch64_ssh_e2e.py` 使用宿主 OpenSSH 客户端完成 `root` 公钥登录，验证远程
`/bin/sh`/`uname -a`（aarch64）、`/proc/1/status`（`Name: init` / `Pid: 1`）、运行时
`/etc/dropbear/dropbear_ed25519_host_key` 生成以及 `/etc/inittab` 的 Dropbear 启动项；
证据在 `build/<profile>/logs/tests/aarch64-ssh/<run-id>/`（`result.json`、`ssh.json`、`serial.log`）。
该目标需要宿主 `ssh` 与 `ssh-keygen`，不属于当前 CI 镜像的夜间 schedule；验收记录见
[`../superpowers/reports/2026-12-27-aarch64-ssh-login.md`](../superpowers/reports/2026-12-27-aarch64-ssh-login.md)。

### `test-job-control-e2e` / `test-aarch64-job-control-e2e`：POSIX 作业控制双架构 PTY 验收

```bash
make PROFILE=x86_64-clang test-job-control-e2e
make PROFILE=x86_64-clang KERNEL_LOCKDEP=1 test-job-control-e2e
make PROFILE=aarch64-clang test-aarch64-job-control-e2e
make PROFILE=aarch64-clang KERNEL_LOCKDEP=1 test-aarch64-job-control-e2e
```

独立入口（`test-qemu` 的 `SUITE=` 会拒绝这两个套件名）：运行器 `qemutests/job_control_e2e.py`
驱动物体工具 `/bin/test_job_control_pty` 在真实 PTY 上验证内核 `TASK_STOPPED` 停滞/恢复状态机、
`waitpid(WUNTRACED|WCONTINUED)`、孤儿进程组 `SIGHUP+SIGCONT`、`VSUSP` 与后台
`SIGTTIN`/`SIGTTOU`/`TOSTOP` 拦截，以及 `/bin/os01-sh` 的 `&`/`jobs`/`fg`/`bg` 交互；
两个 suite 登记在 `config/test-ci-schedule.json` 夜间全矩阵中（`x86-job-control-e2e` /
`aarch64-job-control-e2e`）。验收记录见
[2026-12-27-job-control-report.md](../superpowers/reports/2026-12-27-job-control-report.md) 与
[2026-12-27-job-control-review-fix-handoff.md](../superpowers/reports/2026-12-27-job-control-review-fix-handoff.md)。

### `test-curl-tls`：CURL-5/CURL-6 双架构 TLS/HTTPS 验收

```bash
make PROFILE=x86_64-clang test-curl-tls
make PROFILE=aarch64-clang test-curl-tls
```

独立入口构建常规 `IMAGE_SET=base` 镜像（含 v2 包集合的 `/bin/curl` 与默认
`/etc/ssl/certs/ca-certificates.crt`），把 CURL-5 最小 mbedTLS 探针
（`test_curl_tls.elf`，链接目标 `libmbedtls.a`）和两套测试 CA 注入私有 scratch
镜像，通过 QEMU 用户网络连接宿主的 TLS 1.2/HTTP 夹具，并在串口 shell 中依次验证：

1. `curl --version` 显示 `mbedTLS` 后端、`http https` 协议与 `SSL` 特性；
2. HTTP payload / 重定向 / 拒绝连接回归；
3. 默认 CA bundle 与 `--cacert` 两种信任根加载方式成功握手；
4. 未知 CA、主机名不匹配、过期证书均以 curl rc=60 失败且宿主未收到 HTTP 请求；
5. 探针读取 PEM CA 文件并完成 TLS 1.2 证书/主机名校验，输出有效 RTC 与
   `psa=0`；未知 CA（`0x08`）和主机名不匹配（`0x04`）的 verify flags 必须命中。

证据在 `build/<profile>/logs/tests/curl-tls-<arch>/<run-id>/`：`result.json`
（schema v2）、`curl-tls.json`（逐步骤 rc/输出、宿主逐端点请求与镜像摘要）、
`serial.log`。对应夜间 suite 为 `curl-tls-x86_64` 与 `curl-tls-aarch64`；
验收记录见 [`../superpowers/reports/2026-12-27-curl-5-6-tls-qemu.md`](../superpowers/reports/2026-12-27-curl-5-6-tls-qemu.md)。

### `test-event-trace`：OSREF-5 ① 每核事件追踪双架构实采

```bash
make PROFILE=x86_64-clang test-event-trace
make PROFILE=aarch64-clang test-event-trace
make PROFILE=<profile> test-event-trace TRACE_CASE=disabled   # 或 TRACE_CASE=single
```

独立入口先构建 `wm-viewer-headless` 与 `OS01_TESTD=1 KERNEL_LOCKDEP=1
KERNEL_EVENT_TRACE=1 IMAGE_SET=test-gui` 的镜像
`build/<profile>/image/sets/test-gui/testd-lockdep-event-trace/disk.img`
（含 `/bin/testd` 与 `/bin/test_event_trace`），再运行
`qemutests/wm_e2e_test.py --event-trace --cpus 2`：常规 WM 用例照常执行，另加三个
追踪用例。

1. `event_trace_tlb`：testd 内核在引导早期（`event_trace_init` 成功后、其余初始化前）
   向 CPU 1 发起一次真实的跨核 TLB shootdown，并经 testchan 报告
   `event_trace_tlb {cpu,gen,ok}`。握手后的第一个快照必须在 CPU 1 上含有带该代数的
   `tlb_ipi`（ID 3）记录、带架构标识的 `irq`（ID 2，`arg1` 在 x86_64 为 1、aarch64 为 2）
   与 `sched_switch`（ID 1）。每个 CPU 只保留最近 256 条记录，周期时钟会不断覆盖窗口，
   因此这一步先于其他用例执行；记录缺失只能换一台新 VM 重跑。
2. `event_trace_syscalls`：客体工具检查 `/proc/trace` 的只读打开与 seek 契约
   （写、读写与截断打开 `EACCES`；`dup` 共享偏移；分段读一致；`SEEK_SET` 回读；
   `SEEK_END` 与溢出的 `SEEK_CUR` 返回 `EINVAL` 且不动偏移），随后运行一对 futex
   等待/唤醒线程；快照必须含有等待者的 `futex_wait`（ID 4，带超时）与唤醒者的
   `futex_wake`（ID 5，唤醒 1 个）。
3. `event_trace_wm`：三个窗口映射并确认画面更新后读取 `/tmp/wm.pid`；快照必须含有
   该合成器 PID 的 `wm_frame`（ID 6，矩形数 ≥ 1）。WM 按需渲染，未采到提交时会先做一次
   真实的指针移动再采（至多 3 次）。三份快照合起来必须覆盖 ID 1–6，WM 快照覆盖两个 CPU。

每份快照都由**一次** `open("/proc/trace")` 取得（每次打开各自不变），经 testd 通道按
≤ 8192 字节分块回传并逐段核对长度，再交给 `scripts/trace_to_perfetto.py` 校验；校验
通过后才写出 Perfetto 文件并逐字节比对。证据在
`build/<profile>/logs/tests/<suite>/<run-id>/smp2/`：`event-trace-{tlb,futex,wm}.json`
与对应的 `.perfetto.json`，回传失败时保留 `event-trace-<label>.partial`
（suite 为 x86_64 的 `wm` / aarch64 的 `aarch64-wm`）。

`TRACE_CASE=disabled` 构建 `KERNEL_EVENT_TRACE=0` 的 `testd-lockdep` 镜像并以
`--trace-smoke=disabled --cpus 1` 启动：`/proc/trace` 必须是 `ENOENT` 且 `/proc` 中无
`trace` 项。`TRACE_CASE=single` 用追踪镜像以 `--trace-smoke=single --cpus 1` 启动：
检查打开/seek 契约并采一份快照，只覆盖 CPU 0，且没有 `event_trace_tlb` 消息（探针在
单核上跳过）。两种 smoke 在握手后执行完即退出。该目标拒绝其他 profile、冲突的测试或
启动变体开关，以及与所选 `TRACE_CASE` 不一致的 `OS01_TESTD` / `KERNEL_LOCKDEP` /
`KERNEL_EVENT_TRACE`。

### `test-qemu-usb-boot`：USB boot 门禁（单组入口）

`make PROFILE=x86_64-clang test-qemu-usb-boot USB_BOOT_CASE=<case>`
跑 USB 启动计划的**单组**验收；整套六组矩阵走 `make test-qemu SUITE=usb-boot`。
`USB_BOOT_CASE` 取值 `readonly` / `dual` / `ahci` / `persistence` / `superspeed` /
`hub`，默认 `readonly`。

`readonly` 是 USB 启动的**基础门禁**：验收目标是 profile OVMF 能从
**USB-only** 拓扑（单块 `usb-storage` 挂在 `qemu-xhci` 上，`p2=4,p3=0`，
`port=1,bootindex=0`）加载 ESP 上的 `BOOTX64.EFI` 与 `kernel.bin`，内核枚举出
MSC 接口、发布 USB 盘，并按固件 ESP GUID 挂载 usba 根，最终落到 BusyBox ash 提示符。

- **预期证据**（按顺序，缺一不可）：UEFI 报告的 ESP GUID 与注入镜像的 ESP 分区
  GUID 一致 → xHCI 端口 `speed=3`（high speed）→
  `[xhci] slot N: configured with config X (iface class 08:06, ep_count=2)` →
  `usb_msc: usba: N sectors, 512-byte blocks`（MSC 发布，且**先于**选盘行）→
  `fs: boot scan first_disk=usba` → `fs: boot disk selected by GUID (usba),
  root=usba2 boot=usba1 (/boot ok)` → shell 提示符 → 两个分区标记各自独立成行读回
  → 再一个提示符。标记乱序、只用命令回显冒充标记、GUID 不符、缺任一段枚举或
  选盘证据都不算通过。
- **拓扑独立**：`qemutests/run_test.py` 的默认 argv 总会追加 AHCI 根盘，因此 runner
  通过共享构造器 `qemutests/harness/qemu_cmd.py::build_qemu_x86(storage="usb")`
  显式选择 USB 拓扑；唯一非 pflash 盘就是 `usbdisk`，没有 AHCI/virtio/隐式盘，
  也没有 `-boot order`。
- **超时与清理**：使用现有 `ProcessSession`（绝对单调截止时间，SIGTERM →
  SIGKILL 有界清理），QEMU 输出再多也不会延长期限；串口全文、argv 与 metadata
  保存在 `build/<profile>/test-results/usb-boot/<UTC>-<pid>/`。
- **镜像只读**：`test-qemu-usb-boot` 在运行前后对普通镜像做 sha256 比对，
  任何改动都会使目标失败；专用目标不构建镜像变体，因此被排除在通用
  pre/post normal-image guard 之外。
- **已登记自动化 bucket**：`usb-boot` 已在生成的 suite catalog
  （`qemutests/suites.py` → `mk/generated/test-dispatch.mk`）中，并登记为 nightly
  （strict，`config/test-ci-schedule.json:199`）。六组子用例为 `readonly` / `dual` /
  `ahci` / `persistence` / `superspeed` / `hub`（`mk/components/run.mk`），`USB_BOOT_CASE`
  默认即 `readonly`。原 `firmware` 子用例已于 2026-11-22 退役（断言删除、case 表与
  make 白名单同步收敛），不再有遗留的过期断言。手动诊断可用
  `make run-usb`（同样的 USB 拓扑 + 交互式 display/SMP/网络设置，或 OVMF 启动菜单）。
- **xHCI 硬件支持范围（Hub 引导扩展）**：支持根端口直连与外置 USB Hub 级联枚举（深度 0–4、每 Hub 端口 1–15），目标盘为 BOT/SCSI LUN 0、512 字节逻辑扇区的 U 盘。支持 USB 2.0（FS / HS 单 TT，拒收 multi-TT alt0）与经核验的 SuperSpeed Gen1×1 Hub（校验协议段对称 5 Gb/s PSI 与标准 BOS 含 `0x0a` SuperSpeed Capability 且无 `0x0b` SuperSpeedPlus Capability；`0x2a` Hub 描述符后下发 `SET_HUB_DEPTH`；USB 2.0 同伴 Hub 独立枚举）。`HCCPARAMS1.AC64 == 0` 时所有 DMA 分配须位于 4 GiB 以下。关键诊断日志：`[xhci-hub] ready bdf=... root=... route=... slot=... protocol=usb2|usb3 ports=... ttt=...`、`[xhci] device bdf=... root=... route=... slot=... parent=... port=... speed=... speed_id=... iface=...`、`[xhci-msc] probing disk=...` / `[xhci-msc] disk=...` / `[xhci-msc] no-bot-interface` / `[xhci-msc] probe failed`。QEMU `hub` 用例（`usb-hub` 12 Mb/s）与 `superspeed`（直连）不能替代真机 HS TT 与 SS Hub 验收。
- **profile 覆盖**：`PROFILE=<name>` 决定固件与镜像来源；只有具备 `rootfs` 能力的
  x86 profile（默认 `x86_64-clang`）可用。`make PROFILE=aarch64-clang -n run-usb`
  必须解析期失败 `lacks capability 'rootfs'`。固件来源由
  `OVMF_FIRMWARE_SOURCE` 决定（默认 edk2-nightly HTTPS），可用绝对本地路径覆盖；
  本地覆盖仅用于诊断，不能作为默认来源的验收证据。门禁报告需记录实际启动固件的
  来源与 SHA-256（runner 将其写入 `metadata.json`）。

### `arch10-capacity`：隔离容量与工程完整性验收（ARCH-10 / Task 10）

`test-qemu SUITE=arch10-capacity` 运行在完全隔离的容量变体构建下：

- **选择器**：`CAPACITY_TEST=1`（仅支持 x86_64）。给 kernel 和 user 注入 `-DOS01_NOFILE_CAPACITY=64 -DCAPACITY_TEST=1`，使用独立的变体输出目录 `kernel/arch10-capacity/`、`user/arch10-capacity/` 与 `image/arch10-capacity/disk.img`。普通构建绝不包含测试夹具与测试二进制。
- **内核夹具**：`kernel/selftest/arch10_capacity_fixture.c` 仅在变体编译时参与链接，注册 12 个假块设备（`fakeblk0`..`fakeblk11`）与 40 个 devfs 字符节点（`arch10-node-00`..`arch10-node-39`），并挂载握手与入睡/唤醒跟踪钩子。
- **用户态套件**：`/bin/test_arch10_capacity` 由 `config/inittab.arch10-capacity` 启动，验证 32 项与 64 项 poll 真正入睡再被子进程管道写入唤醒、NOFILE 软硬限制约束与越界拒绝、高位描述符保持访问，以及读取全部 12 个块设备与 40 个 devfs 节点的唯一负载数据。

### `intr-x86`：隔离的破坏性中断入口验收（Task 5 / spec §9.3）

`test-qemu SUITE=intr-x86` 不复用普通镜像，也不复用普通 `kernel-selftest` 路径：

- **选择器**：`X86_INTR_FAULT_TEST=bp|nmi|trace-read|trace-bad-fp`（空 = 普通构建，无任何故障探针）。它经 `KERNEL_EXTRA_CFLAGS`（已在 `OS01_SUBMAKE_ALLOWED` 白名单内）把探针选择宏送进受控 sub-make 边界，再由 `kernel/Makefile` 决定是否把 `kernel/arch/x86_64/intr/fault_probe.c`（及 `fault_probe_bad_fp.S`）加进源文件列表——普通构建里既没有该目标文件，ELF 里也没有任何 `x86_intr_fault*` 符号。
- **变体**：每个用例一个自己的 kernel/image 目录（`kernel/intr-x86-fault-<case>/`、`image/intr-x86-fault-<case>/`），两个用例互不共享对象与镜像；与 selftest/systest/nettest/canary/weak/resolution/driver-fault 模式的组合在解析期即被拒绝，aarch64 profile 也直接拒绝该选择器。
- **探针位置**：`x86_64_boot_percpu()` 之后，AP bring-up、FS/TTY 与任务启动之前。此时 BSP per-CPU、IDT、串口和 APIC 已就绪；探针输出 `stage=post-percpu`，运行器要求该标记先于 armed/fatal。LAPIC 按 MADT type 4 的处理器 UID（或 `0xff` 全体）、LINT0/1 与极性/触发标志配置 NMI。此前 NMI 在 APIC 初始化后丢失的原因是内核屏蔽了 LINT1，不是 QEMU 的 early-boot 限制。
- **判定**：见 `qemutests/x86_intr_fault.py` 的 `fault_evidence()`——串口流里恰好一个 `armed`、恰好一个完整 fatal 诊断、armed 在 fatal 之前、fatal 之后 ≥1 s 观察窗口内没有新的完整心跳/继续标记/二次 fatal/panic。QMP 响应的到达时刻**不**参与排序（只有 guest 串口顺序算数）。

### `san-ubsan` / `san-kasan`：内核编译期插桩

两个独立构建开关给 `x86_64-clang` 与 `aarch64-clang`（仅 `AARCH64_PLATFORM=qemu-virt`）内核 C 源码加编译期 sanitizer（影子几何与 clang 23 `kernel-address` 内联常量对齐）：

- **选择器**：`KERNEL_UBSAN=1`（`-fsanitize=undefined`，剔除 object-size 与 alignment——probe 实证 `arch/x86_64/gate.h` 的自由指针整型转型写会触发保守的 `__builtin_object_size` 误报，且 object-size 检查挂在 alignment 组里；Linux 对 x86 同样默认关 UBSAN_ALIGNMENT）与 `KERNEL_KASAN=1`（`-mstack-protector-guard=global -fsanitize=kernel-address -mllvm -asan-globals=1 -mllvm -asan-stack=1`；`aarch64` 额外显式传 `-mllvm -asan-mapping-offset=0xdffffc0000000000`）。`KERNEL_SANITIZER_TEST=ubsan|kasan|kasan-stack|kasan-global` 追加注入探针 fixture（`kernel/selftest/test_kernel_sanitizers.c`，普通构建零符号）。与 selftest/systest/nettest/capacity/doom/fault-probe 等变体的组合、双开 `KERNEL_UBSAN=1 KERNEL_KASAN=1`，以及非 `qemu-virt` 的 aarch64 平台（`rpi5` / `dragon-q8b` / 未知平台）在 `mk/project.mk` 与 profile 解析期均拒绝。
- **产物隔离**：kernel/image 变体目录 `san-ubsan/`、`san-kasan/`（`KERNEL_VARIANT` 与 `IMAGE_VARIANT` 双 slug）；KASan 把 kernel 编译重定向到 `x86_64-unknown-linux-gnu` / `aarch64-unknown-linux-gnu` 三元组（clang 驱动对裸机三元组拒收 `-fsanitize=kernel-address`），该重定向只发生在 `kernel/Makefile` 内部（`EFFECTIVE_CC` 替换），不泄漏进 user/UEFI 三元组。flags 进 `ALL_CFLAGS`，`.cflags` fingerprint stamp 自动失效。
- **对象级去插桩清单**：`kernel/sanitizer-exclude.mk` 将受豁免对象拆分为互斥三组：`SAN_RUNTIME_LIST`（sanitizer 运行时与页表钩子本身）、`SAN_LOW_VA_LIST`（解引用低半区用户/UEFI 恒等地址的 TU）、`SAN_EARLY_STACK_LIST`（实影子安装前运行且共享只读零影子的早期 TU，关闭 `-mllvm -asan-stack=0`）。`kernel/Makefile` 校验分组互斥与源文件存在性后生成逐对象编译规则。
- **KASan 的栈保护 guard 必须显式选 global**：linux-gnu 三元组把 `-fstack-protector-strong` 的默认 guard 切成 **TLS guard**（x86_64 读 `%fs:0x28`），而内核态没有 FS base、且内核只有一个全局 `__stack_chk_guard`（`kernel/core/stack_chk.c`，由 `kernel/core/main.c` 的 `no_stack_protector` 函数重播种）。不显式覆盖时，KASan 内核在函数序言读未映射的 TLS 地址并导致 `#GP → #DF → triple fault`。`-mstack-protector-guard=global` 恢复普通构建的契约：直接的 `__stack_chk_guard` 重定位 + 全局 `__stack_chk_fail` 符号（`qemutests/stack_canary_audit.py` 正是钉这条契约）。验收：KASan `kernel.elf` 中 `%fs:` 出现次数为 0。详见 [`superpowers/reports/2026-11-29-kasan-shadow-wild-pointer-analysis.md`](../superpowers/reports/2026-11-29-kasan-shadow-wild-pointer-analysis.md)。
- **构建卫生**：改动编译 flags 后必须确认受影响的目标真的重建了。`kernel/Makefile` 里 `intr/irq.o` 与 `../%.c` 外部对象均带 `$(FLAGS_STAMP)` 依赖并隔离到变体目录；链接阶段同时校验 `.kasan_init`（`KEEP(*(.init_array.1))`）仅包含 `asan.module_ctor`。
- **KASan 影子几何**：`shadow(VA) = (VA >> 3) + 0xdffffc0000000000`（clang 23 kernel-address 内联常量）。x86_64 使用 PML4 slot 472（直接映射/内核映像）与 slot 476（重映射帧缓冲）；aarch64 使用 TTBR1 `L0[440]`（直接映射/设备窗口）、`L0[472]`（自测 VA）与 `L0[476]`（重映射帧缓冲）。两阶段：阶段 1 静态只读零影子（普通构建逐字节不变）→ `kasan_shadow_install()` 换成真实 2 MiB 影子帧，随后调用 `kasan_register_image_globals()` 与 `kasan_poison_arm()`。运行期映射/解除映射经 `kasan_shadow_prepare` / `kasan_shadow_release` 维护影子页，内核线程/栈退役经 `kasan_stack_release` 清理旧栈影子。
- **堆钩子**：`libc/stdlib/malloc.c` libk 模式 `malloc→kmalloc`、`free→kfree` 直转发，故只钩 `kernel/memory/slab.c` 即全覆盖；kmalloc unpoison `[ptr, ptr+req)` + redzone `[ptr+req, ptr+cache)`，kfree 毒化全对象 `0xfb`，slab 收缩回还 2 MiB 帧时清影子。
- **违规语义**：任何 `__asan_report_*` / `__ubsan_handle_*` = `log_err`（分类 + 源位置 + 影子帧诊断）→ `kpanic`（fatal 回溯随出）。不 recover。
- **验收与故障诊断**：`make test-kernel-sanitizers-contract` 校验编译/链接/几何契约，`make test-kernel-sanitizers` 覆盖双架构 12 次启动矩阵（每架构 UBSan/KASan 无探针各 1 次达用户态 shell + `ubsan`/`kasan`/`kasan-stack`/`kasan-global` 探针各 1 次）。排查早期 Data Abort / `#PF` 时先将故障 VA 反向换算 `(far - 0xdffffc0000000000) << 3`：若落在低半区（UEFI handoff / DTB / memory map）说明对应 TU 需纳入 `SAN_LOW_VA_LIST` 或改用高半区拷贝；若落在 MMIO/设备区说明对应映射入口需接入 `kasan_shadow_prepare`。

systest variant 是 **compile-affecting** 的：`OS01_SYSTEST=1` 给 user CFLAGS 加 `-DOS01_SYSTEST`，所以 variant 的用户程序构建到独立对象/artifact 目录（`build/<profile>/user/systest`，`build/<profile>/artifacts/user/systest`），variant 镜像包含 systest 编译的 `init.elf`，启动 `/bin/systest` 而不是 BusyBox shell。`USER_DEBUG=1` 同样是 compile-affecting 的（`-DUSER_DEBUG=1`），用户程序构建到 `build/<profile>/user/user-debug` 与 `build/<profile>/artifacts/user/user-debug`，因此开启/关闭用户态调试日志不会互相污染对方的对象文件。另两个 variant（nettest、inittab-test）只改 inittab 文件和镜像目录，其用户二进制与普通构建共享。

也可以直接构建 variant 镜像：

```bash
make OS01_SYSTEST=1 image          # → build/x86_64-clang/image/systest/disk.img
make OS01_NETTEST=1 image          # → build/x86_64-clang/image/nettest/disk.img
make INITTAB_FILE=config/inittab.test image   # → .../image/inittab-test/disk.img
make CAPACITY_TEST=1 image  # → .../image/arch10-capacity/disk.img
```

#### 测试框架（runner、归档、退出码与观察窗口）

宿主 C 测试、x86/aarch64 QEMU 套件与静态审计共用 `qemutests/harness/` 中的进程/结果层（`ProcessSession`、`RunArchive`、`parse_v1`）。runner 直接调用时的退出码统一为：

| 退出码 | 含义 |
| --- | --- |
| `0` | PASS — 有效完整结果 |
| `1` | FAIL 或 TIMEOUT — 测试未通过（含超时） |
| `2` | ERROR — 配置/运行环境错误（缺可执行文件、不可用输入、镜像/固件缺失等） |
| `130` | Ctrl-C（SIGINT） |

Make/CI 只保证「零 / 非零」，不要求透传具体数值；`result.json` 记录 runner 与子进程的真实返回码、细分状态与中断原因（spec §6.2）。框架级不变式：`status="ERROR"` ⟺ 退出 2，`status="FAIL"`/`"TIMEOUT"` ⟺ 退出 1，`status="PASS"` ⟺ 退出 0；Ctrl-C 在 130 单独成行。

**运行归档。** 每次运行（成功、失败与超时都保留）归档到：

```text
build/<profile>/logs/tests/<suite>/<UTC-time>-<unique-id>/
  stdout.log      # 宿主命令输出或 guest 串口输出
  stderr.log      # 宿主进程 / QEMU 诊断
  result.json     # 同目录临时文件 + 原子 rename 替换
```

生命周期由用户清理 / `make clean <profile>` 管理，不自动删除。

> **已记录偏差（启动失败归档只含 `result.json`）。** 归档目录在 `ProcessSession.start()` **之前**创建，而 `stdout.log`/`stderr.log` 只有 `Popen` 成功后才打开。因此**启动失败**（可执行文件缺失等）的归档只有 `result.json`，没有 `stdout.log`/`stderr.log`。这是刻意的：启动失败时本来就没有子进程输出可采集，且修正它需要改变 `ProcessSession` 语义（方案明确禁止）。受影响的运行路径包括 `run_static_audit.py` 与 `run_hosttests.py`。

**`result.json`（schema v1）** 至少记录：schema 版本；run ID；git revision 与 dirty 状态；profile 与 suite；请求选择条件与声明/实际 ID 集合（普通 v1 套件）；实际 argv；CPU 数与内存；工具版本；镜像/固件路径与 SHA-256（有输入时，区分运行前/后哈希）；UTC 开始时间与耗时；runner / child 返回码；是否受控停止；最终状态；计数单位；各用例状态/理由；日志路径。

**计数单位（count unit）。** `count_unit` 描述报告**实际包含**的内容。仅当该次运行发布了**逐用例记录**时用 `case`：协议 v1 的内核自测（`declared_ids`/`observed_ids` 与逐用例结果齐备），以及迁移到 v1 的宿主二进制。旧格式/重复聚合套件用 `suite`：包括旧格式宿主二进制、`run_test.py` 的**全部**套件（它只把 v1 当作门控，不发布逐用例记录——`outcomes` 为空、`declared_ids` 为 null，故 `SUITE=systest` 亦为 `suite`）、内核自测的启动失败/中断 ERROR 归档（同样不发布任何逐用例记录）与 `systest-repeat` 之类的重复套件。静态审计用 `audit`。断言数不等于用例数；旧格式适配器**绝不**编造 guest 用例记录。

**`CASE` 选择。** 目前只有 systest 支持按用例选择：`make OS01_SYSTEST=1 test-qemu SUITE=systest CASE=<id>`，`<id>` 必须匹配 `[A-Za-z0-9_.-]+`（`ID` 由 `user/systest.c --list` 提供），Make 写入私有 inittab 行并经现有 `INITTAB_FILE` 传入。宿主 runner 另有 `--binary ID` 选择单个 `TEST_BINS` 二进制。其它套件（`phase-0`、`gfx`、`resolution`、`driver-model`）**不支持** `CASE`。

**1 秒观察窗口与其边界。** 套件收到完整结果后继续观察 **1 秒**（`ProcessSession.observe`，共享 `_panic_in` 检测器），以捕获结果到达后窗口内到达的尾部异常（如 panic），随后由 runner 主动停止 QEMU、排空并回收。窗口只检查「已到达 / 窗口内」的异常，**不保证**检测无限延后的崩溃。

> **已记录偏差（窗口归属）。** 1 秒窗口施加于**自身拥有该延迟**的套件（普通 x86/aarch64 套件与内核自测）。预期 fatal/故障套件不把 1 秒窗口作为验收依据：它们按各自套件拥有的证据规则判定——例如 sync-fault 要求 armed/fatal 顺序唯一、寄存器字段完整，且证据成立后由 runner 停止仍存活的 QEMU；QEMU 自行退出则失败。

**实际生效配置。** 文档区分「Make 输入」与「实际生效值」：

| 套件 | 实际 QEMU CPU 来源 | 记录字段 |
| --- | --- | --- |
| `test-qemu SUITE=...`（x86） | 单次用 `QEMU_SMP`（默认 `1`）；`phase-0` 和 `systest` 可用 `QEMU_SMP_MATRIX` 逐次设置 | 每次启动各有一个 `result.json.cpu_count` |
| `test-kernel-selftest` | `KERNEL_SELFTEST_SMP`（透传为 `--cpu`） | `cpu_count` |
| `test-aarch64 MODE=...` | 各 MODE 自带的 `--cpus` 列表 | 每个 (case, cpu) 一份报告 |
| 交互 `run` / `run-kvm` / `debug` | `SMP`（默认 `2`） | — |

例如，`make test-qemu SUITE=phase-0 QEMU_SMP_MATRIX="1 2"` 和
`make OS01_SYSTEST=1 test-syscall QEMU_SMP_MATRIX="1 2 4 8"` 都只准备一份对应镜像。
每个 CPU 数用各自的可写镜像副本，启动结束后清理副本，失败即停止；
归档仍按每次启动分开。矩阵只接受互不重复的 `1 2 4 8`，不能与 `QEMU_SMP` 同设。

本地、PR 和夜间的运行范围、保留的测试桩及计时样本，见
[测试分层与实测记录](testing-policy.md#88-运行层级与计时记录)。

## AArch64 测试

AArch64 EL1 调度器验收（`MODE=sched`）：`make PROFILE=aarch64-clang test-aarch64 MODE=sched [SCHED_CASE=<v>]`。该 MODE 运行正例与 4 个负例（`sp-top`/`sp-low`/`pc-low`/`pc-data`）；四个负例均已迁至 `KTEST_FAILPOINT("aarch64.sched.*")`，复用 `KERNEL_SELFTEST=1` 镜像并通过 QEMU `-fw_cfg name=opt/os01/test,string=ktest.fault=aarch64.sched.<slug>` 在运行时触发（不再使用编译期宏 `AARCH64_SCHED_FAULT_*` / `AARCH64_SYNC_FAULT_TEST` / `AARCH64_SMP_TEST_NO_ACK_CPU`）。`SCHED_CASE` 省略时为 `all`（正例矩阵 + 全部四个负例）。runner（`qemutests/aarch64_scheduler.py`）只消费 make 传入的显式镜像/固件/ELF 路径，绝不隐式重建；每次 QEMU 有 120 s 绝对期限（tick 不延长），完成后 1 s 排空窗口，崩溃/超时永远 FAIL。普通镜像 BSP idle 冒烟仍是同一 runner 的 `--idle-smoke` 模式（`--cpus 1 2 4 8`）。

AArch64 AP 协作式调度验收 P1（`MODE=sched-ap`）：`make PROFILE=aarch64-clang test-aarch64 MODE=sched-ap [AP_SCHED_CASE=<c>]`。`AP_SCHED_CASE=positive`（默认）构建 `kernel/sched-ap` + `image/sched-ap`（编译选择器 `AARCH64_AP_SCHED_TEST=ap`），在 accepted AP 全部进入协作调度后运行七个冻结生产 case（ready/entry/yield/reap/work/admission/default-mask），每个录用 CPU 一行、BSP 聚合行 cpu=0，包络 `[ap-sched] START phase=ap cpus=N accepted_mask=M`（要求 `M=(1<<N)-1`，缺失 AP 不得降级）与 `[ap-sched] END phase=ap failed=0`；runner（`qemutests/aarch64_ap_scheduler.py`）按冻结字段与数值严格解析，1/2/4/8 核各 2 次 boot。`AP_SCHED_CASE=fatal-owner` 构建 `kernel/sched-ap-fatal-owner` + `image/sched-ap-fatal-owner`（`AARCH64_AP_SCHED_TEST=fatal-owner`），独立 2 核 boot 经真实 `ap_work` 项让双 CPU 同时进入非法 SP 路径，无栈 ldaxr/stxr 仲裁单 owner 后输出恰一行 `[ap-fatal] owner=<0|1> arrivals_mask=3 entrants=1 losers=1`（缺失/重复/值错/成功 END 均失败）；`llvm-nm` 审计要求 fatal 变体含 `aarch64_ap_fatal_owner_enter` 而普通 `sched-ap` ELF 不含任何注入符号。`MODE=sched-ap` 与旧 sched/M1/sync-fault/no-ack/canary/OS01_SYSTEST 的组合在外层 make 解析期拒绝。源码级合同与 runner 负向合同见 `qemutests/test_aarch64_ap_boot_contract.py` 与 `qemutests/test_aarch64_ap_scheduler.py`（注册于 `make test-harness`）。

AArch64 启动块平台配置验收（`MODE=lma-layout`）：`make PROFILE=aarch64-clang test-aarch64 MODE=lma-layout` 由专用 runner（`qemutests/aarch64_lma_layout.py`）在**独立私有构建根**（`AARCH64_BUILD_ROOT`，固定 `KERNEL_SELFTEST=1`）按 默认 → 改址（`0x42000000`）→ 默认 顺序构建并配对启动：每轮用 `mcopy -i` 抽出 FAT 内的 `kernel.elf`/`BOOTAA64.EFI` 与同轮发布产物逐字节比较并断言真实入口，改址与恢复默认两份镜像各通过直接 runner（`aarch64_uefi_smp.py --expect-lma-base <base>`，复用 `--diagnostic-dtb=auto` 诊断 DTB 机制）启动一次，内核侧以实测 `UEFI-A64: layout entry=<hex> context=<hex>`、boot-map selftest、完整 M1/PRUNE/AP 证据和「M1 ZONE 不含启动块」为通过条件；恢复默认的 FAT 副本换入改址内核后必须出现专用 `UEFI-A64: kernel entry mismatch` 与 `UEFI: kernel load failed` 且无内核接管证据（`--expect-lma-mismatch`，短观测窗口 + 超时分类）。全程比对默认构建树前后摘要（不得新建路径），证据归档 `test-results/aarch64-lma-layout/`。与其它编译型变体的组合在外层 make 解析期拒绝。证据 fixture 见 `qemutests/test_aarch64_harness.py::LmaLayoutEvidenceTests`（注册于 `make test-harness`），场景 `boot.lma.uefi`。

AArch64 M4.1–M4.14 使用同一个 kernel-selftest 镜像。单核启动：

```bash
make PROFILE=aarch64-clang KERNEL_SELFTEST=1 AARCH64_EL0_TEST=1 SMP=1 DISPLAY=none run-aarch64-uefi
```

串口看到 `[TEST] PASS aarch64_el0` 、`[TEST] PASS aarch64_el0_irq`、`[TEST] PASS aarch64_el0_switch`、`[TEST] PASS aarch64_el0_preempt`、`[TEST] PASS aarch64_el0_task`、`[TEST] PASS aarch64_user_mm`、`[TEST] PASS aarch64_user_task_lifecycle`、`[TEST] PASS aarch64_user_svc_uaccess`、`[TEST] PASS aarch64_user_vm`、`[TEST] PASS aarch64_user_fork_cow`、`[TEST] PASS aarch64_user_waitpid`、`[TEST] PASS aarch64_user_exec`、`[TEST] PASS aarch64_user_signal`、`[TEST] PASS aarch64_vfs`（2026-11-18 VFS 门新增）和 `[TEST] END suite=kernel-selftest total=28 passed=28 failed=0 skipped=0` 后即可退出 QEMU（**2026-11-18 实测**；M4.13 / M4.14 各新增一个用例，计数由 25 升到 27，2026-11-18 的 VFS 门新增 `aarch64_vfs` 再升到 28）。该选择器产出独立的 `kernel/m4-1` 和 `image/m4-1`，使用 BSP 启动栈的高地址别名，在 GIC、定时器和 AP 启动前验证私有 TTBR0、SVC 往返、权限故障和页回收。M4.2 在同一用例中验证 SVC 跨页读写、坏指针返回 `-EFAULT`，以及两条用户复制指令发生 EL1 data abort 后的恢复。M4.3 将探针编译为嵌入式静态 ELF，验证 ELF 入口、`.data` 初值、`.bss` 清零、坏入口拒绝和 4 KiB 页回收。M4.4 在单核定时器启动后、调度器接管前再次运行该 ELF：私有 TTBR0 保持安装，GIC/串口走 TTBR1 设备映射；自测要求至少两次来自 EL0 的 CNTP IRQ、寄存器和栈完好及 SVC 退出。M4.5 在 AP 启动前让两个私有地址空间通过 SVC 按 A → B → A → B 切换，验证相同虚拟地址的数据隔离、寄存器和栈恢复，以及退出后的页回收。M4.6 在单核定时器启动后复用两个私有地址空间，要求 A → B → A → B 三次切换均由来自 EL0 的 CNTP IRQ 触发，且在 GIC 应答后才替换返回帧；SVC 只查询状态和报告结果。M4.7 在 BSP 调度器启动后，由一个固定到 CPU0 的内核线程运行同一 ELF，验证 SVC 退出码、启动页表恢复、用户页和线程资源回收，以及后续内核线程仍能运行。M4 用户页表验收（`aarch64_user_mm`）在 BSP 调度器就绪后由 CPU0 内核线程创建 mm 私有用户根，全程经 M3 4 KiB 入口映射探针代码（复制后按 `dc cvau` + `ic iallu` 同步，RO/X 安装）、栈与数据页，三轮进入同一张页表：第一轮读写已知值并在 SVC 回调中验证 IRQ 屏蔽下 map/update/unmap 全部 `-EBUSY`；同一 VA 同一 PA 降为 RO/NX 后第二轮验证写入触发 EL0 权限异常且原数据不变；解映射并核对返回 PA 后第三轮验证访问触发翻译异常；每轮核对启动 `TTBR0` 恢复。线程上下文再验证重复映射 `-EEXIST`、内核 VA、裸 `VM_USER_RW`、未分配 PA、换 PA 更新 `-EINVAL`、空槽更新 `-ENOENT`，独立 L2 分支建表后解映射留下空表，仍有叶子时销毁 `-EBUSY`（前后 4 KiB 分配数不变、两侧仍可操作），清理全部叶子与数据页后销毁成功且 4 KiB 计数回到基线。M4.8 正式用户任务验收（`aarch64_user_task_lifecycle`）在 BSP 调度器就绪后由 CPU0 内核线程发布两个真正的 `PF_PROCESS` 用户任务：A 与 B 跑同一张 VA 布局的静态 ELF，只有数据初值不同，各自拥有私有 `mm`（独立用户根）、独立内核栈和独立 EL0 异常帧（帧固定在任务内核栈顶）。两个任务各做 64 次有界协作让出（`svc #0x4d40`），每次让出前内核在 IRQ 屏蔽态把 `CNTP_TVAL_EL0` 重装为 1，使真实 CNTP 在恢复 EL0 后计入 vruntime；自测核对真实切换次数、SVC 往返数、来自 EL0 的 CNTP tick 计数，以及 IRQ 分派前后 PID 与切换计数不变。随后 A 依次尝试三次映像替换：无效目录项必须返回 `-ENOEXEC`、一次性注入的分配失败必须返回 `-ENOMEM`（注入点在一页映射成功之后）、真实替换必须成功且 PID 不变、异常帧被清零重填；B 触碰用户栈下方的 guard 页，必须产生 Data Abort（翻译错误）并以 `-EFAULT` 终止，ESR 与 FAR 被记录。两个任务退出后核对各自原始退出状态、4 KiB 页计数回到基线、发布根只剩内核根，并跑一个内核见证线程确认内核仍可运行。M4.9 正式 SVC 与 uaccess 验收（`aarch64_user_svc_uaccess`）在同一镜像里发布一个 `PF_PROCESS` 用户任务运行新的静态 ELF：`svc #0` 的全 64 位 x8 经共享 syscall 表进入正式入口，`getpid`/`getppid` 结果存入 x19/x20 并由内核在首次 `clock_gettime` 时从保存帧读回、分别与该任务 PID 和常驻 BSP idle PID 比对；16 字节 `timespec` 写入跨两页 RW 段边界，向只读代码页和跨 RW 段末尾未映射页写回均返回 `-EFAULT` 且后者保留前缀哨兵；未知 immediate、未编入的编号和高 32 位污染 x8 均返回 `-ENOSYS`；任务用原生 `exit` 退出，回收观察点核对 `PF_SELF_REAP` 与编码后的 `exit_code`；内核复制自测在首个 `clock_gettime` 中验证跨页 copy-in、零长度、溢出，并分别在未映射读和只读代码页写上到达真实 EL1 修复（各一次 `-EFAULT`、一次回调），随后成功复制证明窗口已清空。M4.10 匿名 VMA 与按需缺页验收（`aarch64_user_vm`）按顺序运行六个独立静态 ELF：正常路径验证 mmap/brk 只提交元数据（返回后目标页仍无叶子）、首次读取补零页、`PROT_NONE` 保留并在恢复后读回旧数据、内层 mprotect 产生 VMA 拆分、brk 收缩清零保留尾页且再次增长不重新分配、munmap 释放已 stash 页；两次 16 字节 `clock_gettime` 从 RW 页末 8 字节越过空洞写回都必须返回 `-EFAULT`，第一次不得实例化首叶，第二次不得改写已驻留页的 8 字节哨兵。只读页写、`PROT_NONE` 读和 munmap 后读各由独立任务触发：只读写走权限异常、后两者走翻译异常，均由旧终止路径以 `-EFAULT` 结束，内核观察点记录 ESR/FAR/原 PC 与是否重试。替换夹具先建立 present + stash 页，由观察点在首个 VM syscall 上武装一次性映像失败，使第一次替换在首叶建立后返回 `-ENOMEM`；旧根、VMA 与数据保持不变，恢复 stash 后读回原数据并重新 stash，第二次替换成功并由新映像退出 `0x33`。munmap、退出与成功替换分别释放一个 stash 页，最终核对 4 KiB 分配基线与发布根计数。M4.11 原生 fork 与写时复制验收（`aarch64_user_fork_cow`）在同一次单核 BSP 自测启动中发布真实父任务并经 `SYS_fork` 建立子任务：子帧复制父 SVC 帧（x0=0）、继承 SP 并从同一后续指令继续，父子根不同；父在子仍持有引用时写共享页触发真实多引用 COW，子仍读到 fork 前的值；两侧独立补齐缺页页；stash 往返、共享堆尾在 brk 收缩前私有化、父子各自的 `clock_gettime` 写回 COW 均成功；父 munmap 后子写升级唯一引用且 PA 不变；父先退出后子在 switch tail 被回收观察，`getppid` 指向 BSP idle，随后以继承目录 exec 清理剩余映射并释放最后一个计数页。同一用例再做一次短 fork（子立即退出，父确认回收并读取共享页）和一次只读页非法写（以 `-EFAULT` 退出），最后按 PID 核对退出状态、用户根撤销与全局 4 KiB 基线。M4.12 原生 waitpid 与 ZOMBIE 回收验收（`aarch64_user_waitpid`）在同一次单核 BSP 自测启动中发布父子任务：子进程退出后保留为 `TASK_ZOMBIE`，父进程经原生 `SYS_waitpid` 收取退出状态；父先退出时子重挂到 BSP idle，无父等待的孤儿僵尸由退出路径无锁回收。共享的 `do_waitpid()` 只在目标确为 `TASK_ZOMBIE` 且已离核时才收割。M4.13 原生 exec 与用户栈参数传递验收（`aarch64_user_exec`）在同一次启动中经 `SYS_exec` 替换映像：argv / envp 深拷贝后按 AAPCS 写初始栈帧（`argc`、指针表、NULL 终止、字符串降序），寄存器 `x0`/`x1`/`x2` 与 `elr_el1` / `sp_el0` / `spsr_el1` 就位；exec 重置全部 sighandler 为 `SIG_DFL`；参数总数超限返回 `-E2BIG`。M4.14 原生信号与 `sigreturn` 验收（`aarch64_user_signal`）在同一次启动中投递信号：`SYS_kill` / `SYS_signal` / `SYS_sigprocmask` 走共享表；handler 入口把 `sigframe` 压到用户栈并跳转，`SYS_sigreturn` 取回帧并恢复寄存器与屏蔽位，伪造帧（`spsr_el1` 不匹配）返回 `-EINVAL`。验收范围为单核自测启动的运行期链路。普通 AArch64 镜像同时编入正式装载器、spawn、fork/COW 与根撤销接口，GIC/PL011 走高地址别名，低 EL 同步（`VBAR+0x400`）与 IRQ（`VBAR+0x480`）向量在普通构建中可达；旧探针入口、测试观察／故障注入符号与嵌入测试 ELF 不进普通产物。EL0 执行期间屏蔽 IRQ；普通镜像继续关闭 AArch64 用户态。

### 用户态运行期

```sh
make PROFILE=aarch64-clang test-aarch64 MODE=user-runtime USER_RUNTIME_CASE=product
```

`USER_RUNTIME_CASE` 默认取 `irq`。可选 `asid`、`smp`、`migration`、`product`、`fp` 和 `map-shared`。运行器为 [aarch64_user_runtime.py](../../qemutests/aarch64_user_runtime.py)。

- `irq`、`asid`、`smp`、`migration` 使用独立的内核自测变体。迁移用例检查跨核切换、地址空间和资源回收。
- `product`、`fp` 和 `map-shared` 使用产品镜像。共享映射测试在临时磁盘副本上执行。

### 启动直映

AArch64 M1：`MODE=m1-matrix` 与 `MODE=m1-ram` 构建 normal/selftest 镜像；其余 4 组 M1 故障（`sparse`、`arena-exhaust`、`table-exhaust`、`ap-bad-root`）已去宏化（原 `AARCH64_M1_TEST` 已退役），全部复用单份 `KERNEL_SELFTEST=1` 镜像，经 QEMU `-fw_cfg name=opt/os01/test,string=ktest.fault=aarch64.m1.<variant>` 与 Stage-1 `boot_ext` 可选 TLV 注入 `KTEST_FAILPOINT("aarch64.m1.*")`。`make PROFILE=x86_64-clang test-m1-host [CASE=m1-layout|m1-reservation|m1-arena|m1-tree|m1-contract-x86|m1-install|m1-publish]` 为原生 focused 测试入口，省略 CASE 跑整组。

### 每核调度 tick 记账

`make PROFILE=aarch64-clang test-aarch64 MODE=sched-tick` 构建独立
`sched-tick` kernel/image/firmware，运行 1/2/4/8 核各两次。选择器
`AARCH64_SCHED_TICK_TEST=1` 要求 `KERNEL_SELFTEST=1`，由 mode 自动设置，
并拒绝与旧 sched/AP sched/M1/no-ack/sync-fault/canary/weak/systest 的组合；
x86_64 profile 直接拒绝该 aarch64 选择器。

镜像内运行产品 selftest：每个已录用 CPU 发布七个冻结 case（tick-ready、
tick-idle、tick-busy、tick-yield、tick-deadline、tick-global、tick-remote）
各一行，整批证据在对应的 `selftest_record_late()` 记录之前发表，
`[sched-tick] END failed=0` 排在 selftest END 之后。idle 窗口在目标自己的
idle 上下文测量，busy/yield/deadline/global 窗口在目标核的 pinned worker
上测量，remote 窗口让每个 CPU 都成为一次真实 SGI4 的目标。

严格 runner（`qemutests/aarch64_sched_tick.py`）按冻结字段与跨字段关系解析
（`idle==samples`、`busy==samples`、`runtime==samples`、`vruntime==samples`、
`local_samples==busy+idle`、AP 的 `global_ticks==0`、BSP 的
`jiffies_delta==global_ticks`），要求每个 case 每 CPU 恰一行、
`accepted_mask==(1<<N)-1`、证据行早于对应 BEGIN、END 恰一次；产物按内容审计
（AArch64 ELF64、专用符号、同一 variant 目录、专用符号不得泄漏进普通产品
ELF）。每次 QEMU 有 120 s 绝对期限（tick 不延长），完成后 1 s 排空窗口。

### 跨核唤醒

`make PROFILE=aarch64-clang test-aarch64 MODE=sched-wake` 构建独立
`sched-wake` kernel/image，运行1/2/4/8核各两次。选择器
`AARCH64_AP_SCHED_TEST=wake`要求KERNEL_SELFTEST=1，由mode自动设置，
并拒绝与旧sched/M1/sync-fault/no-ack/canary/systest组合。

wake包络继承P1全部七项，加remote-wake、wake-switch、idle-race、sgi、
work-sleep、scan-fallback六项。每AP分别给出100轮显式唤醒、100轮切出窗口
唤醒、三种idle时序各100轮、1次真实ready交接及200次work唤醒、100轮scan
fallback。UP只对跨核项给出全零NA行，仍运行本地scan和硬件self-SGI。
严格runner验证phase、每CPU完整字段、恰一次START/END及全在线mask；准备阶段
审计真实ELF的wake hook隔离和`dsb sy; wfi; ret`指令。归档含镜像、固件、
ELF摘要、revision/dirty、命令、日志与退出状态。WFI计数证明经过等待路径，
不表示QEMU物理省电；SGI不抢占不合作的线程。
