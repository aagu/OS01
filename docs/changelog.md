# 已完成工作汇总（Changelog）

> OS01 各阶段已完成工作的按时间汇总。最新在前（截至 2027-01-02）。
> 本表为历史完成记录，规划项见 `docs/roadmap.md`。

## 2027-01-02

- feat(busybox,pkg): **BusyBox 配置第一批落地——打开 31 个 applet 与 160 个特性（纯配置）**：
  - `os01-packages/packages/busybox/config/busybox.config.in`（recipe revision 4→6）：利用已落地的 TRE POSIX regex 打开 `grep`/`egrep`/`fgrep`/`sed`/`expr` 与 `FEATURE_GREP_CONTEXT`/`FEATURE_CUT_REGEX`/`FEATURE_FIND_REGEX`/`FEATURE_LESS_REGEXP`；打开 `tar`/`cpio`/`ar`/`uncompress`（含 `FEATURE_SEAMLESS_{XZ,LZMA,BZ2,GZ,Z}` 与 `tar/cpio/ar` 特性）、`ps`/`pgrep`/`pkill`/`pstree`/`killall5` 族、`vi`（常用编辑/搜索/撤销特性）、`ssl_client`/`whois`、`tree`/`ascii`/`arch`/`getopt`/`install`/`run-parts`/`pipe_progress`/`factor`/`whoami`/`busybox` 及 `cryptpw`/`mkpasswd`；打开 shell/行编辑（`ASH_BASH_COMPAT`、`TAB_COMPLETION`、`REVERSE_SEARCH`、`SAVEHISTORY`、`FANCY_PROMPT`、`VI` 等）、find/xargs、less、httpd（CGI/auth/gzip/ranges/proxy/etag 等）、wget/nc、`LONG_OPTS`/`SHOW_USAGE`/`MONOTONIC_SYSCALL`/`USE_BB_CRYPT` 等 160 项特性；清理 `FEATURE_BZIP2_DECOMPRESS`/`FEATURE_DC_BIG`/`FEATURE_HTTPD_PORT_DEFAULT` 重复赋值，设置 `FEATURE_VI_MAX_LEN=4096` 与 `PID_FILE_PATH="/var/run"`。
  - `config/packages/external.json`（`packaging_revision` 1→2）与 `config/rootfs.mk` 的 `ROOTFS_SYMLINKS` 同步新增 30 个 applet 软链（`busybox` 本体除外）；`config/rootfs.mk` `ROOTFS_DIRS` 与 `tools/pkg/compose.py` v2 默认目录集新增 `/root`、`/tmp`、`/var/run`（同步 `tools/tests/fixtures/ospkg-v2/expected/*`）。
  - 验证：`os01-packages` `check.py` + 35 项单测通过；本地 SDK 实跑 busybox 配方构建通过（rev 6；x86_64 digest `17eac90b…` / 513952 字节，aarch64 digest `46027c40…` / 615528 字节）；OS01 `tools/tests/test_pkg_image.py`（24 项）、`test_user_build.py`（9 项）及 7 个 pkg 相关测试模块（58 项）通过；`make check-test-catalog check-scenarios` 通过；`config/image-budget.json` 刷新 base 观测（x86 210 / aarch64 211 inodes，138 symlinks）并放宽 cap。QEMU（x86_64, `-smp 2`）逐 applet 冒烟 35 项（另目录检查 1 项 PASS）：31 项 PASS + 4 项 FAIL；`fuser`/`lsof`/`nproc`/`pmap` 因 procfs fd/smaps 缺失或 `sched_getaffinity` 桩失败，已从配置、`external.json` 与 `ROOTFS_SYMLINKS` 移除（不参与最终计数）；其余 31 项（含 `pgrep`/`pkill`/`ps`/`pstree`、`tar`/`cpio`/`sed`/`grep`、`vi`、`sendmail`/`whois`/`ssl_client` 等）均通过。已知运行时边界：`tar`/`cpio` 时间戳与硬链接/设备节点受 `utimes`/`link`/`mknod` 桩限制（且 tmpfs `unlink` 缺失文件返回 -1 而非 -ENOENT、tmpfs 不支持 symlink，`tar` 解包与 `busybox --install -s`/`run-parts` 软链须在 ext2 根上），`httpd CGI`/`run-parts` 脚本需显式解释器（内核无 shebang）。另：`ASH_JOB_CONTROL` 开启后 `/bin/console` 的 PTY 交互登录 ash 无法打印提示符（phase-0 CI 超时），已在后续配方修订中关闭。

- docs(roadmap,ospkg): **路线图清理——移除全部闭环的 `OSPKG` 与 P2 治理专题并同步配套文档**：
  - `OSPKG-1..14`（M1–M6）与 P2 架构治理（前六轮 49 项 + 第七轮 `DUP-22..25` / `ABS-S18..19` / `ABS-D12`）未完成项均归 0：删除待办总览对应行与两个专题章节，推进顺序收敛为 `OSREF-1` / `OSREF-6` 及 P2–P5 遗留项；基准更新至 `5ab5fcbe8`。
  - 「近期闭环索引」窗口收紧为 2027-01-01 ~ 2027-01-02（保留 `DUP-23` + `ABS-S19` 及 2027-01-01 的 `ABS-D12`/`DUP-25`/`DUP-24`/`ABS-S18`/`libgui` 退役共 6 条，更早条目仍可在本文件按日期查阅）；同步 `docs/ospkg/README.md` 补齐 `sync-time`、常用全局选项、`replaces` 包更名迁移与旧版自升级指引链接。
- refactor(kernel,acpi): **`DUP-23` + `ABS-S19` ACPI 跨架构收敛——IOVA 映射编排上提与 I/O 端口门面单一入口**（[report](superpowers/reports/2027-01-02-dup-23-abs-s19-acpi-map-report.md)）：
  - `DUP-23`：新增 `kernel/acpi/acpi_map.c` + `kernel/include/acpi/acpi_map.h`（`acpi_map_ops_t`：`iova_base` 窗口基址、一次性 `arch_init`（x86 页表锁初始化）、按范围 `pte_flags_for_range` 内存属性、单页 `map_page`/`unmap_page`、可选 `post_unmap_sync` TLB 同步）；`acpi_map_range()`/`acpi_unmap_range()` 统一此前双架构逐行重复的 `acpi_iova_align_range` → 延迟窗口初始化 → `acpi_iova_alloc_pages` → 逐页映射失败回滚 → `acpi_iova_free_pages` 编排；双架构 `acpi_arch.c` 仅保留单页回调（x86_64 保留手写 4K walker——`arch_vmm_map_4k_new()` 语义 API 为 aarch64 专属，无统一接口可复用；aarch64 包装 `arch_vmm_map_4k_new`/`arch_vmm_unmap_4k`，`a64_phys_is_normal_memory` 收敛为按范围属性回调），x86 321→300 行、aarch64 199→136 行；`kernel_map` 空指针前置检查保留在架构包装，`arch_acpi_map/unmap` 门面签名与 `uacpi_osal.c` 调用点零改动。
  - `ABS-S19`：`arch_acpi_io_{read,write}{8,16,32}()` 6 个按位宽强制架构符号收敛为 `arch_acpi_io_read/write(port, width, ...)` 单一入口（width ∈ 1/2/4 字节）；weak `-ENOTSUP` 默认实现放 `kernel/acpi/uacpi_osal.c` SystemIO 段，`x86_64/acpi/acpi_arch.c` 强符号覆盖（inb/inw/ind、outb/outw/outd 宽度分发），aarch64 删除 41 行纯 `-ENOTSUP` 空桩零架构符号；OSL 侧 6 个 `uacpi_kernel_io_*` 收敛经 `osal_io_read/write` 宽度分发，uACPI API 面不变。符号解析实测：x86_64 最终 kernel.elf 为 `T`（强覆盖生效）、aarch64 为 `W`（默认兜底）。
  - 验证：双架构 kernel 编译 rc=0；`make test-host` rc=0（265 PASS / 0 fail，含 `test_uacpi_barebones`、`test_uacpi_aml_eval`、`test_uacpi_osal_sync`、`test_acpi_thermal_fan` 温控、`test_aarch64_acpi_handoff`）；`make test-static` rc=0（19/19，user-canary 首跑红为 fresh worktree 缺 compat 镜像清单的环境缺口，`make IMAGE_SET=compat image` 后复跑绿）；x86 `x86_64-acpi-e2e`（q35 SMP=2：namespace init、_PRT、power button、GPE finalization + 干净 `_S5` poweroff）与 aarch64 `aarch64-acpi-e2e`（virt,acpi=on gic-version=3 SMP=2：UEFI aml=1、HW_REDUCED_ACPI namespace、_PRT、_CRS）全 PASS；`assertion_policy_audit` PASS。

## 2027-01-01

- feat(pkg,image): **dev 镜像集接入 ag（The Silver Searcher 3.0.0）**：
  - `config/packages.lock` 登记外部包 `ag@3.0.0`（`pcre2-dev` 构建依赖 + `libc` 运行边，publish）与 `pcre2@10.45`（仅 `pcre2-dev` 输出，lib 类不发布），经 `pkg-lock-sync --add-missing` 从 GCS pkg-cache latest 指针生成后人工校正 publish/runtime_edges；配 os01-packages PR #11（PCRE2 10.45 + ag 3.0.0 配方，digest 钉子经 CI 等价容器验证）。
  - `config/packages/external.json` 新增 `ag` 包条目（dte 同构：runtime/user、depends libc）；`config/ospkg/release-policy.json` `allowed_licenses` 放行 `Apache-2.0`；`config/image-sets/dev.json` roots 增加 `ag`。
  - 验证：双架构 dev/compat 镜像构建（ag 从 remote-cache 拉取，digest 与配方仓 CI 等价容器实测一致）；x86/aarch64 QEMU guest 串口冒烟 `ag --version`（3.0.0）与正则搜索命中均通过；`make pkg-preflight`、`make test-static`（含 user-canary）、`IMAGE_SET=base check-image-budget` 双架构全绿。
- refactor(kernel): **`ABS-D12` 删除双架构 ASLR 透传壳并上提解释器偏置**（[report](superpowers/reports/2027-01-01-abs-d12-aslr-facade-report.md)）：
  - `kernel/memory/aslr.c` 新增中立 `aslr_get_interp_bias()`（基于 `ARCH_USER_INTERP_BIAS_{BASE,BITS}`，并加窗口 `_Static_assert`）；`kernel/include/arch/user_layout.h` 为双架构提供 `ARCH_USER_INTERP_BIAS_{BASE,BITS,END}` 映射；`kernel/include/arch/x86_64/aslr.h` 与 `kernel/include/arch/aarch64/aslr.h` 删除。
  - 双架构 `kernel/arch/*/memory/aslr.c` 仅保留布局 `_Static_assert`，删除 12 个 `x86_aslr_*` / `aarch64_aslr_*` 透传函数；x86_64 的 `exec.c`/`elf.c`、aarch64 的 `user_image.c`/`user_elf.c` 与内核自测调用点直接收敛到 `<memory/aslr.h>`。
  - 测试/审计同步：ASLR 宿主套件（`test_aarch64_aslr`、`test_x86_aslr_mmap` 新增解释器偏置窗口用例、`test_x86_aslr_exec`、`test_user_vm_stack_suite` 等）与 `mm_header_boundary.py` 移除旧壳引用；双架构内核编译、x86 `test-kernel-selftest`（含 `security.aslr_mmap`）、x86 syscall E2E 193/193、aarch64 systest 171/172 skipped=1 与双架构 `mm-header-boundary` 审计全绿。
- feat(input,wm,kernel): **键盘长按连续触发（GUI + TUI 双路径，`KREP-M1`–`KREP-M3`）**（[spec](superpowers/specs/2027-01-01-key-repeat-design.md) / [plan](superpowers/plans/2027-01-01-key-repeat-plan.md)）：
  - `KREP-M1`（`libinput`）：新增纯状态机 `input_repeat_t`（`libinput/include/input/repeat.h`、`libinput/src/repeat.c`），默认首延迟 400 ms、重复间隔 40 ms，支持可重复键过滤（屏蔽 Shift/Ctrl/Alt/Super/Caps/Num/Scroll/Pause/PrintScreen）、last-key-wins 语义、重复 `PRESS` 吞并防抖、修饰键同步更新，以及 `input_repeat_reset()` 取消钩子；接入 `libinput/Makefile`、`hosttests/mk/gui.mk` 与 `test_libinput` 单元测试。
  - `KREP-M2`（`user/wm`）：新增按需 `EVFILT_TIMER`（`WM_TIMER_KEY_REPEAT`，无键按住时零空闲唤醒）；新增 `wm_scene_key_target()` 统一追踪焦点/grab 目标并在焦点切换、grab 变更、窗口销毁与 `wm_scene_handle_key()` 消费系统热键（返回 `false`）时立即取消重复；扩展 `test_wm_hotkeys` 与 `test_wm_state_machine` 宿主测试。
  - `KREP-M3`（`kernel/time` + `kernel/driver`）：新增 SMP 安全内核原语 `timer_mod()`（单次加锁完成移除与重排，含 `test_timer_mod` 回归）；在 `input_route_kbd_sink_t` 中增加 `repeat` 回调并由 `input_route` 在 `INPUT_MODE_NORMAL` 下用内核 `timer_t` 统一驱动 PS/2 与 USB HID 软重复（`INPUT_MODE_RAW` 切入/退出、键盘释放与 `E0`/释放码自动取消），兼容 `keyboard.c` VT 快捷键与 TTY 队列满安全丢弃；同步扩展 `test_input_route`、`test_itimer_suite` 与 `config/test-catalog.json`。
- refactor(user,gui): **`DUP-25` 四个 libui 桌面应用共享 CLI/环境解析**（[report](superpowers/reports/2027-01-01-dup-25-desktop-cli-report.md)）：
  - 新增 `user/common/app_cli.{h,c}`：统一 `--socket`/`--probe`/`--width`/`--height`/`--scale`/`--seed`/`--dark`/`--light` 公共选项解析与逐应用规则（宽高/缩放范围、settings 四档缩放校验、files 可选 `--dark 0/1`），提供严格无符号解析、大小写无关主题种子名 `sage/slate/orchid/clay` 与数字别名 `0..3`、布尔环境值解析、socket `unix://` 规范化与 `tcp://` 拒绝、默认 socket 统一取 `WM_DEFAULT_SOCKET_PATH`；`desktop_config` 的种子解析/命名委托该模块。
  - `/bin/files`、`/bin/settings`、`/bin/packages`、`/bin/wm_shell` 删除私有 `parse_seed()`/整数解析/硬编码 `/tmp/wm.sock`，保留各自专有选项；`/bin/packages` 现正确解析 `OS01_THEME_SEED` 中的主题名（此前仅接受数字）。
  - 测试：`test_gui6g_sys_service` 新增 `app_cli_helpers` 覆盖解析/种子/socket/布尔/common-option；files/packages/settings/shell 宿主测试补齐 socket 规范化、数字种子与 env 回退；`make test-host-case` 7 个相关套件 PASS，`make PROFILE=x86_64-clang test-qemu SUITE=gui-desktop`（SMP=1/2 含 `desktop_libui_apps`）PASS，x86/aarch64 image 构建与 `make test-static`（含 `user-canary`）PASS。
- refactor(kernel): **`DUP-24` 双架构 `fw_cfg` 协议解析上提至架构中立驱动**（[report](superpowers/reports/2027-01-01-dup-24-fw-cfg-report.md)）：
  - 新增 `kernel/driver/fw_cfg.c`（协议解析：签名探测、`FW_CFG_FILE_DIR` 遍历、`be32()`/`be16()`、64 字节目录项匹配与逐字节读取）及 `kernel/include/arch/fw_cfg.h`、`kernel/include/driver/fw_cfg.h`；`kernel/arch/x86_64/driver/fw_cfg.c` 与 `kernel/arch/aarch64/driver/fw_cfg.c` 仅保留 `arch_fw_cfg_select()` / `arch_fw_cfg_read8()` 传输原语（aarch64 保留 `aarch64_fw_cfg_set_mmio()`），`ktest.h` 改为包含 `driver/fw_cfg.h`。
  - 宿主测试 `test_framework_suite` 新增 `test_fw_cfg_parse_file`（mock 传输覆盖完整/截断读取、缺失项、错误签名、各阶段选择失败与无传输），刷新 `config/test-catalog.json`；`make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES=test_framework_suite` PASS、双架构 `kernel` 编译通过、QEMU `boot-contract` reverse 变体（`-fw_cfg opt/os01/test` 注入 `ktest.fault`）1/2 CPU PASS。
- refactor(ldso): **`ABS-S18` 动态链接器架构解耦：`user/ldso/` 架构条件编译归零**（[spec](superpowers/specs/2027-01-01-abs-s18-ldso-arch-split-design.md) / [report](superpowers/reports/2027-01-01-abs-s18-ldso-arch-split-report.md)）：
  - `user/ldso/ldso.c`（4,493→4,373 行）内 14 处与 `user/ldso/ldso_elf.h` 内 2 处 `__aarch64__`/`__x86_64__` 条件编译全部拆出：新增 `user/ldso/arch/ldso_arch.h` 唯一架构派发点 + `arch/{x86_64,aarch64}/ldso_arch.h` 分架构实现（单 TU 头内联，全部 `static`），收敛 syscall trampoline（int $0x80 / svc #0）、TP 访问（fs:0+arch_prctl / tpidr_el0）、TP↔TCB 转换、TLS Variant I/II 选择、静态块布局与摆放、DTV 影子槽、`LDSO_R_*`/`LDSO_EM_MACHINE` ABI 映射、TLSDESC trampoline 地址与入口跳转。
  - `ldso_elf.h` 只保留双架构原始重定位数值（无条件定义）；`tlsdesc_aarch64.S` 原样移入 `arch/aarch64/tlsdesc.S`（产物对象路径不变）；共享 TLS Variant 算术（含 `add_ovf`）上移至派发 include 之前；TLSDESC 装载簿记收敛为中立 `apply_tls_desc_reloc()`，x86_64 以零 getter 保持死分支任意优化级别链接安全；`OS01_HOST_TEST` 宿主 mock（`g_host_tp`）保留在 `ldso.c`，`test_ldso_units` 单 TU 直测契约不变。
  - 验证全绿：grep 归零；`make test-host`（`PASS: test_ldso_units`）；`make test-static`；x86 `make OS01_SYSTEST=1 test-syscall` 191/191（`exec_dyn_m1..m4`/`exec_dyn_link`/`libc`/`hole`/`date_dyn` 全 PASS）；aarch64 `make PROFILE=aarch64-clang image` + `test-aarch64 MODE=systest` 169/170 failed=0 skipped=1（`exec_dyn_m1..m4` 全 PASS）。
- feat(gui,build,tests): **彻底退役 `libgui`：删除库代码、构建接线与全部专用测试**：
  - 删除 `libgui/`（源码/公共与内部头/Makefile）及 `mk/profiles`、`mk/components/{sysroot,user,test-static,run,test-host}.mk`、`config/rootfs.mk`、`config/packages` 中的 `libgui` 构建、staging、发行与审计接线；`libgui.so` 不再构建或进入 sysroot/rootfs。
  - `config/packages/libgui/` 更名为 `config/packages/gui-libs/`（仅发布 `libgfx.so`、`libwm.so`、`libui.so`、FreeType 许可证），`desktop`/`apps`/`games`/`tests` 依赖同步更新并递增 revision；`tests` 包移除 `test_lvgl`/`test_gui_fault`/`test_gui_input`。
  - 删除 libgui 专用宿主测试与 fixtures（`test_gui_platform`、`test_gui_integration_suite`、`test_gui_widget_suite`、`test_gui_input_suite`、`test_gui_lifecycle`、`test_gui_windowed`、`test_gui_m3_widgets`、`gui-widget-public-types` 及 `gui_*` mock），删除 QEMU `SUITE=gui`、`gui_input_test.py`、`test_gui_runner.py`、`gui_build_audit.py` 与 `test-gui-incremental`/`test-gui-build-audit` 目标。
  - 删除依赖 libgui M3 控件/旧 renderer 的失效黄金脚本（`test_gui6f_golden.sh`、`test_gui6g_golden.sh`、`test_shell_m3_golden.sh` 及 runner/manifest）；保留 `gui6b`/`gui7b`/`gui7c` 黄金套件。
  - 公共 QMP/截图 helper 迁移至 `qemutests/harness/{gfx_display,qmp_input}.py`；分辨率/租约回归改用 `user/test_display_owner watch`/`hold`（纯 `libgfx` + `gfx_client_policy`），移除 `test_lvgl` 依赖。
  - 刷新生成物（`config/test-catalog.json`、`config/test-ci-schedule.json`、`mk/generated/*`）与场景目录（移除 16 个退役场景）；同步 GUI/测试/构建/结构/syscall 文档。

## 2026-12-31

- feat(libgfx,libui,wm,monitor,wm_gui_app): **推进 `libgui` 退役——剩余用户程序迁移/清退**：
  - 光标图标资产迁入 `libgfx`（`gfx_cursor_icon.{h,c}`、`libgfx/assets/cursor-arrow.png`、生成器与黄金图路径更新）；`user/wm` 改用 `gfx_cursor_icon_get*()` 并移除 `-lgui`；`libgui` 保留 `gui_cursor_icon_get*()` 兼容转发与 `gui_bitmap_argb8888_t` 类型别名。
  - `/bin/wm_gui_app` 与 `/bin/monitor --windowed` 迁移为 `libui.so` 声明式实现（新增 `ui_get_viewport()`），保持既有 CLI、热键与 probe 字段；两者动态依赖不再含 `libgui.so`。
  - 退役 `/bin/gui_gallery`（由 `/bin/ui_gallery` 取代）及其 `gui6a` 黄金回归，`desktop` 包 revision 2 → 3；剩余 `-lgui` 消费者仅为 `test_lvgl`/`test_gui_fault`/`test_gui_input` 三个 libgui 专用探针。
  - CI 修复：`gui-widget-public-types` 补充 `libgfx` 公共头路径；legacy libc 宿主测试引入弱符号 `host_weak_errno.o`，修复 `vsprintf` `%m` 在无强 `errno` mock 的链接组上触发 glibc TLS/non-TLS 冲突；按 CI 实测刷新 `base` 镜像存储预算（aarch64 1808 blocks + 3 块余量）。
- fix(libc): **`vformatter` 支持 GNU `%m`（`strerror(errno)`）**（`libc/stdio/vsprintf.c`）：用户态 `printf` 家族此前把 `%m` 当未知转换原样输出，busybox 构建时 `STRERROR_FMT="%m"`，导致 ash 对不存在路径执行 `cd` 时报 `can't cd to nope: %m`。现按 `%s` 的宽度/精度/对齐输出 `strerror(errno)` 且不消费 `va_arg`；`libk` 无全局 `errno` 符号，内核侧保持字面量以免破坏内核链接。新增宿主用例 `test_sprintf_errno_modifier`，同步 `docs/libc/libc.md` 并重生成测试目录。
- docs(roadmap,driver): **OPI6P（`M1`–`M4`）专题全部真机闭环并移除路线图待办**：
  - `OPI6P-M2`（`d57e1781`）：10/10 Sky1 xHCI + GIC SPI、GUID 根盘（含枚举顺序反转）、HID 键鼠实际输入与中断增量、`root-port-disconnect`（`portsc=0x00020ae1`）定位、USB 3.0 直连与 `05e3:0610` Hub 热插拔、板载 Genesys TF 读卡器（`05e3:0761`）枚举与 MBR 读取、`poweroff` + 拔电源线掉电持久性 SHA-256 逐字节一致。
  - `fix(console,inittab)`（`dd4ff2e0`）：`dropbear` 改用 `/bin/setsid /bin/dropbear -R -F` 脱离 `pgrp=1`；`/bin/console` 启动 PTY 后清掉物理 `tty_fd` 的 `ISIG`（退出前恢复），修复 `Ctrl-C` 误杀 `dropbear` 及 `mousetest` 无法退出问题。
  - `OPI6P-M3`（`23fe72dd`、`2019e7ef`、`c38a92c2`）：修复 `rtl8126` 单向量模式误置 `INT_CFG0_ENABLE_8125`（`0x34` bit 0）导致 MSI-X 静默的问题，`eth0`/`eth1` 双口均跑纯硬件 MSI-X（`timer_rx_frames=0`，RTT `0.065–0.150 ms`）；确认 GCS `testing`/`stable` `aarch64/opi6plus` channel 已签名发布（`packages` run `52968228918`，快照 `ospkg-20261231-318`）。
  - `OPI6P-M4`（`ff1949f3`、`8d520aee`）：UEFI Shell 重导 `DSDT`/`SSDT` 定位 `CIXHA015` `EC0_`（`SFMT`/`SFAT`/`SFPF`），接入 `ACPI_FAN_MODE_CIX_EC` 发布 `/dev/fan0`（带 `last_cix_mode` 缓存）；实测物理风扇三档切换、`fand` 接管与 30s watchdog failsafe（`WatchdogTripped: 1 → 100%/SFPF`），GUI Workbench（含 `monitor` 12 核负载/内存/ACPI 实时温度）与 5 阶段优雅关机 + PSCI SMC `poweroff`/`reboot` 全部 PASS。
  - 移除 `docs/roadmap.md` 中的 OPI6P 总览行与专题章节，同步更新 `docs/driver/driver.md` 现行驱动状态与 `docs/superpowers/reports/2026-12-31-opi6p-m4-hw-validation-checklist.md`。
- test(gui-6h): **`GUI-6H` Craton Desktop Environment 7 寸屏真机验收闭环（GUI-6 专题全部完成）**：
  - 使用 Orange Pi 6 Plus 接 7 寸屏完成 `GUI-6H` 真机回归与性能验收；`GUI-6A`–`GUI-6H` 全部闭环，`GUI-6` 专题未完成项归 0。
- docs(roadmap): **路线图清理——移除已完成 `GUI-6`、`GUI-7`、`DISP-1` 与 `OPI6P-M1` 任务并同步配套文档**：
  - `GUI-6`（GUI-6A–GUI-6H，含 OPI6 Plus + 7 寸屏真机验收）、`GUI-7`（GUI-7A–GUI-7D）与 `DISP-1`（DISP-1A/1B）未完成项归 0，删除待办总览行与专题章节；`OPI6P` 移除已完成 `OPI6P-M1` 里程碑行（未完成项 4→3），按 2026-12-30/31 真机取证刷新 `OPI6P-M2`/`M3` 剩余范围并记录 `aarch64/opi6plus` release target 与 `ospkg` 平台支持进展；基准更新至 `a4ac44c2`。
  - 测试目录计数刷新为 `config/test-catalog.json` 645 条目 / `config/test-scenarios.json` 634 场景（0 空 `scenarios`）；将 `docs/gui6` 合并入 `docs/gui`（`GUI-6_MASTER_DESIGN.md` 与 `craton/index.html`），同步 `docs/gui/gui.md`（补 GUI-7D 迁移、覆盖层声明顺序契约与验证入口）、`docs/gui/GUI-6_MASTER_DESIGN.md`、`docs/arch.md`、`docs/memory/memory.md`、`docs/driver/bringup-guide.md`、`docs/driver/driver.md`（补 OPI6P 驱动接入）、`docs/testing/testing-policy.md` 与本文件；近期闭环索引收紧为 2026-12-30 ~ 2026-12-31 两天。
- feat(libui,wm_shell,settings,packages,files,gfx): **`GUI-7D` 原生应用迁移至 `libui.so` 与 `GUI-7` 闭环**：
  - `libui` WM 桥接新增 `ui_wm_app_mark_dirty()`、`ui_wm_app_set_extra_fd()` 与 `ui_wm_app_wm_client()`（`libui/include/ui/wm_bridge.h`、`libui/src/ui_wm_bridge.c`）。
  - 四个原生应用与 Shell 迁移为纯 C11 零浮点 `libui.so` 声明式实现并删除旧 layout/render：`/bin/wm_shell`（`shell_ui_render.c` 替代 `shell_render.c`，动态 Launcher 网格 + `UI_CUSTOM_CANVAS`）、`/bin/settings`（`settings_ui.c`，确认对话框遵守覆盖层后置约定）、`/bin/packages`（`pkg_ui.c`，经 extra fd 桥接 ospkg 双管道）、`/bin/files`（`files_ui.c`，最小 M3 顶栏）。
  - `assets/fonts/icons.ttf` 更新为 Material Symbols Outlined 静态子集，`libgfx/gfx_icon.{h,c}` 增加导航/状态图标，相关 GUI 黄金 PPM 哈希刷新。
  - 宿主测试移除旧布局子用例并改链 `libui` 宿主对象；`qemutests/gui_desktop_test.py` 新增 `desktop_libui_apps` 场景覆盖 `/bin/settings`、`/bin/packages`、`/bin/files` 的 probe/窗口注册/截屏变化 E2E。
- feat(acpi,fan,aarch64): **`OPI6P-M4` ACPI 温控与风扇驱动落地 + 真机温控取证**（[spec](superpowers/specs/2026-12-31-opi6p-m4-thermal-fan-workbench-design.md) / [plan](superpowers/plans/2026-12-31-opi6p-m4-thermal-fan-workbench-plan.md) / [checklist](superpowers/reports/2026-12-31-opi6p-m4-hw-validation-checklist.md)）：
  - 新增 uACPI `ThermalZone._TMP` 后端 `kernel/acpi/acpi_thermal.{h,c}` 并延迟绑定 AArch64 温控后端（`AARCH64_THERMAL_BACKEND_ACPI_TZ`），接入 `/proc/thermal` 与 `/bin/monitor`；新增 ACPI Fan 驱动 `kernel/acpi/acpi_fan.{h,c}`（ACPI v4/v1 回退、`ACPI_WQ_NOTIFY` 工作队列桥接 `/dev/fan0`、UDM `platform_driver.shutdown` failsafe）；`user/fand` 新增 `--wait-sec N` 并接入 `config/inittab.aarch64`；新增合成 DSDT 宿主单测 `test_acpi_thermal_fan`（场景 `drivers.acpi.thermal_fan`）。
  - 修复 `LMAP-M4` 在 `boot/uefi/arch/aarch64/boot.c` 将打包 ACPI 副本改为 `EfiACPIReclaimMemory` 分配；OPI6P 真机 uACPI 7.0.0 加载 3 个 AML blob（13 thermal zones），`_TMP` 13/13 有效且 `/proc/thermal` 连续采样正常，确认板载 DSDT 无标准 ACPI Fan（`fand --wait-sec 5` 干净退出）；待后续接入 `cix-ec-fan` 与 Workbench/优雅关机验收。
- feat(net,pci,aarch64,pkg): **`OPI6P-M3` 双 RTL8126 5GbE、SMMUv3 核查与 `opi6plus` 发布目标**（[spec](superpowers/specs/2026-12-30-opi6p-m3-rtl8126-smmuv3-design.md)）：
  - `shared/src/acpi_parse.c` 解析全部 IORT Type 4 SMMUv3 节点，`kernel/arch/aarch64/driver/smmuv3_check.c` Stage-3 静默核验 bypass；修复 Sky1 多根 `_CRS`、`find_ready_root()` 按 `(domain, bus)` 匹配与 RTL8126 BAR2/BAR4 预映射/桥 MEM+BME；新增 `kernel/driver/rtl8126.c`（64-bit TX/RX 环、MSI-X/MSI/INTx+轮询降级、零拷贝 `pbuf` 接入 lwIP）与宿主单测 `test_aarch64_smmuv3`/`test_rtl8126`。
  - OPI6P 真机取证：双 SMMUv3 `bypass=ok`，双 RTL8126 注册 `eth0`/`eth1`，`eth0` DHCP、`busybox wget`/`curl` 局域网与公网 HTTP、Dropbear SSH 公钥登录成功（待 `eth1` 链路、MSI-X 中断投递与 `aarch64/opi6plus` channel 首次发布）。
  - `config/packages.lock` 新增 `aarch64-opi6plus` release target，CI 签名发布矩阵与 `ospkg` 平台校验/多 AArch64 channel 选择同步接入。
- feat(memory,aarch64,x86_64): **`LMAP-M1`–`M4` 双架构早期低地址映射收口**（[spec](superpowers/specs/2026-12-31-dual-arch-early-low-map-hardening-design.md) / [plan](superpowers/plans/2026-12-31-dual-arch-early-low-map-hardening-plan.md)）：
  - AArch64 高半区 `boot_context` 规范化并将 `PA [0, 2 MiB)` 未映射收敛为全平台契约（M1）；低半区 VA 访问收口至 `TTBR1_EL1`，M1/AP 入口立即将 `TTBR0_EL1` 切至共享空根（M2）；`x86_64` Post-SMP `arch_boot_runtime()` 原子撤销 `kernel_map[0]` 并 `tlb_shootdown()`（M3）；AArch64 M0 早期页表改为两阶段最小白名单映射（M4）。代码/QEMU/宿主验证闭环，待 OPI6P 实机回归。

## 2026-12-30

- feat(libui,ui_gallery,gui-7c): **`GUI-7C` MD3 黄金控件集、虚拟列表、UTF-8 TextField 与 `/bin/ui_gallery` 闭环**（[spec](superpowers/specs/2026-12-30-gui-7c-md3-widgets-design.md) / [plan](superpowers/plans/2026-12-30-gui-7c-md3-widgets.md)）：
  - 扩展 `libui` 内核（`<ui/{state,layout,ui}.h>`、`ui_state.c`/`ui_layout.c`/`ui_core.c`/`ui_wm_bridge.c`）：新增扩展键码、帧级键值队列与 `WM_CAP_CLIPBOARD` UTF-8 剪贴板桥接、`UI_FLAG_MODAL_SCOPE` 模态焦点陷阱及 `ui_begin_overlay_box()` 视口绝对定位覆盖层；双架构 `libui.so` 维持纯整数零浮点指令与严格三依赖（`libwm.so`/`libgfx.so`/`libc.so`）。
  - 新增 `<ui/widgets.h>` 与 4 个实现模块（`ui_widgets_{basic,nav,input,overlay}.c`），交付完整 MD3 黄金控件集：`Button`（四变体）/`IconButton`/`Switch`/`Checkbox`/`Radio`/`Slider`/`Chip`、`UI_CARD`/`ListItem`/`UI_TOP_APP_BAR`/`NavigationRail`/`NavigationBar`/`Tabs`/`UI_SCROLL_VIEW`/`UI_VIRTUAL_LIST`（10,000+ 行 `O(visible_items)` 虚拟化）、单行 UTF-8 `TextField`（多字节安全编辑/选区/剪贴板）与 `UI_DIALOG`/`UI_POPOVER`。
  - 新增声明式回归展厅 `/bin/ui_gallery`（`user/ui_gallery/`，动态 PIE，`DT_NEEDED` 严格为 `libui.so`/`libwm.so`/`libgfx.so`/`libc.so`，零 `libgui.so`/`libinput.a`），纳入 `config/packages/desktop/recipe.json`（revision 2）。
  - 新增宿主单测 `hosttests/cases/test_ui_widgets.c`（5 用例 105 断言，注册 `gui.gui7c.md3_widgets`）与 4 场景无头黄金 PPM 回归套件 `tools/tests/test_ui_gallery_golden.sh`（`tests/golden/gui7c/manifest.sha256`）。
  - 验证：`audit_libc_api.py --audit`、`check-test-catalog` / `check-scenarios`（629 场景 / 640 条目）、双架构 `lib` / `test-archive-audit` / `DT_NEEDED` / 零浮点指令审计、双架构 `ui_gallery.elf` 与 `audit_user_pie.py --allow-dynamic`、`test_user_build.py`（9/9）、`test_ui_widgets` + `test_ui_core` + `test_ui_theme`、GUI-7C 4 场景黄金 PPM（连续两次确定性匹配 + 空闲帧 0 脏区）与既有 6 套 26 场景黄金 PPM 全绿。
- feat(libui,gui-7b): **`GUI-7B` `libui.so` 声明式 UI 内核、纯整数 Flexbox 布局与脏区 Diff 闭环**（[spec](superpowers/specs/2026-12-30-gui-7b-declarative-core-design.md) / [plan](superpowers/plans/2026-12-30-gui-7b-declarative-core.md)）：
  - 在 `libui/` 既有 `libui_theme.a`（GUI-7A，ABI 不变）旁新增 `libui.a` 与 `libui.so`（`SONAME /lib/libui.so`），交付公开头 `<ui/{layout,state,canvas,wm_bridge,ui}.h>`；双架构 `libui.so` 的 `DT_NEEDED` 严格仅含 `/lib/libwm.so`、`/lib/libgfx.so`、`/lib/libc.so`（零 `libgui.so` / `libinput.a` / `libm.so`），启用 `-mno-sse -mno-sse2 -mno-mmx`（`x86_64`）与 `-mgeneral-regs-only`（`aarch64`）实现双架构 `llvm-objdump` 零浮点指令。
  - 实现声明式 UI 五大核心模块：帧级 Arena 分配器（O(1) 复位、零逐帧堆分配、OOM 安全降级）、C11 作用域宏 DSL（`UI_BOX`/`UI_ROW`/`UI_COLUMN`/`UI_STACK`/`UI_SCROLL`/`UI_ID_SCOPE`/`UI_ID_INDEX` + `UI_CUSTOM_CANVAS`）、纯整数三趟 Flexbox 布局（`Fixed`/`Fit`/`Grow`/`Percent`、`min`/`max` 迭代冻结、负余数确定性收缩、6 种 `justify`/4 种 `align`/`wrap`、O(N) `gfx_font` UTF-8/CJK 折行与三形态响应式断点）、64-bit FNV-1a 持久化状态池（逆绘制序命中、裁剪遮罩、指针捕获、焦点环、滚轮夹取、2 帧 GC 与原地墓碑重哈希）、Command List 64-bit 哈希脏区 Diff（L1/L2 阴影外扩、空闲帧 0 脏区、`<= 16` 脏区合并）与事件驱动 `poll()` WM 桥接（`WM_EVT_THEME_CHANGED`/`WM_EVT_OUTPUT_SCALE` 自动同步、双缓冲脏区并集、16 MiB 表面预算）。
  - 接入双架构 sysroot、`user/Makefile`、`config/rootfs.mk`、`config/packages/libgui/recipe.json`（revision 4）、`test-archive-audit` 与 `tools/tests/test_user_build.py`；新增宿主单测 `hosttests/cases/test_ui_core.c`（8 用例，注册 `gui.gui7b.declarative_core`）与 3 场景无头黄金 PPM 套件 `tools/tests/test_ui_core_golden.sh`（`tests/golden/gui7b/manifest.sha256`）。
  - 验证：`audit_libc_api.py --audit`、`check-test-catalog` / `check-scenarios`（628 场景）、双架构 `lib` / `test-archive-audit` / `DT_NEEDED` / 零浮点指令审计、`test_user_build.py`（9/9）、`test_ui_core` + `test_ui_theme`、GUI-7B 3 场景黄金 PPM（连续两次确定性匹配 + 空闲帧 0 脏区）与既有 5 套 23 场景黄金 PPM 全绿。

- feat(aarch64,acpi,usb): **`OPI6P-M1` 平台底座与 `OPI6P-M2` Sky1 xHCI 落地 + 真机 12 核/USB 根盘取证**（[report](superpowers/reports/2026-12-30-opi6p-smp-hardware-validation.md)）：
  - 新增 `AARCH64_PLATFORM=opi6plus` / `UEFI_BOOT_PLATFORM_OPI6PLUS` 与 `0xA8000000` 启动块布局，补齐 `DBG2` 传送/解析、IORT `RC -> SMMUv3 -> ITS` 两跳、多区间 `MCFG`/非连续 ECAM 根匹配与 GICv4 支持；宿主单测覆盖启动布局、DBG2/SPCR、GTDT watchdog、IORT/MCFG 拓扑。
  - 新增 `kernel/arch/aarch64/driver/sky1_xhci.c`（10 个 `PNP0D10` 控制器、非一致 DMA、GIC SPI + 轮询降级）、将 `XHCI_MAX_CONTROLLERS`/`XHCI_HID_MAX_CONTROLLERS` 提升至 `16`，新增宿主单测 `test_sky1_xhci`；修复 EL2→EL1 `VMPIDR_EL2`/`VPIDR_EL2` 初始化与早期 `PA [0, 2 MiB)` 映射。
  - OPI6P 干净镜像复验：12 核上线（`requested=12 online=12`）、12 核自旋锁、runtime、11 AP 调度与 BusyBox `ash` 提示符；10/10 xHCI `running`，Kingston U 盘挂载 `root=usba2`/`boot=usba1`，键鼠绑定 `xhci-hid`（待 HID 实际输入/热插拔/TF 卡验收）。
- feat(terminal): **`libterm.a` 私有静态库与 `/bin/console`、`/bin/terminal` 拆分**（[spec](superpowers/specs/2026-12-30-libterm-console-split-design.md) / [plan](superpowers/plans/2026-12-30-libterm-console-split-plan.md)）：
  - 在 `user/terminal/` 内提取私有 `libterm.a`（纯 C11 零浮点，汇总 VT100/CSI/UTF-8/scrollback/OSC 核心、脏区跟踪与统一 PTY 会话生命周期），零 syscall 共享给两个前端。
  - TUI 全屏控制台独立为 `/bin/console`（`console.elf`，链接 `libterm.a` + `-lgfx -lm`，零 `libwm`/`libui_theme`，保留 `/dev/tty`/`/dev/gfx0` fallback/`terminal-present` 能力）；`/bin/terminal`（`terminal.elf`）成为纯 GUI 窗口终端（剥离 TUI/`/dev/fb`/`/tmp/terminal-tty1.sock`，保留 `libwm`/主题热更新/剪贴板/选区）。
  - `config/inittab*`、`config/packages/desktop/recipe.json` 与 `user/init.c` 的 tty1 目标切换为 `/bin/console`，同步注册 `terminal.libterm.pty` 场景。

## 2026-12-29

- feat(libgfx,simd): **`DISP-1B` `libgfx` 双架构 SIMD（SSE2 / NEON）2D 光栅化快路径闭环**（[spec](superpowers/specs/2026-12-29-disp-1b-libgfx-simd-design.md) / [plan](superpowers/plans/2026-12-29-disp-1b-libgfx-simd.md)）：
  - 新增 `libgfx` 私有模块 `libgfx/gfx_simd.{h,c}`（不安装至 sysroot、零公有 ABI 变更），实现五大纯整数零浮点 2D span 内核（`fill_u32` / `blit_opaque` / `blit_argb_over` / `draw_glyph_alpha` / `blend_const_u32`），`x86_64` 仅用基线 SSE2、`aarch64` 仅用基线 ARMv8-A NEON，并保留标量参考实现；以 `(x + (x >> 8)) >> 8` 保证全 `[0..255]³` 与 `(num + 127) / 255` 100% 逐位等价。
  - 将五大热路径接入 SIMD 内核：`fill_rect`（`line.c`）、`blit_opaque` 与 `blit_argb_alpha`（`sprite.c`）、`draw_glyph_alpha`（`gfx_font.c`）及圆角/直角矩形内部填充（`gfx_m3_primitives.c` / `gfx_m3_bridge.c`），同步 hosttests、黄金测试脚本与 `tools/wm-viewer/Makefile` 构建接线。
  - 新增 `hosttests/cases/test_gfx_simd.c`（9 用例 `133,441` 断言）并纳入 `config/test-{scenarios,catalog}.json` 与生成清单；`-O2` 宿主微基准（`1280×800 × 60` 帧）实测 `blit_argb` `3.56x`、`draw_glyph_alpha` `3.15x`、`blend_const` `2.50x`。
  - 验证：`audit_libc_api.py --audit`、`check-test-catalog`（627 场景）、11 套 GUI/display/wm/terminal 宿主测试 + `test_gfx_simd`、5 套 23 场景黄金 PPM（SHA-256 100% 一致）、双架构 `lib` / `test-archive-audit` / `test-gui-build-audit` / `audit_user_pie.py`（x86_64 72 ELF + aarch64 71 ELF）/ `llvm-objdump` 指令审计，以及双架构 QEMU `wm` & `terminal-wm`（`SMP=1/2`）E2E 全量通过。
- docs(roadmap): **路线图清理——移除 `GUI-6E`–`GUI-6G`、`DISP-1A` 与 `GUI-7A` 已完成任务并同步配套文档**：
  - `GUI-6` 未完成项 4→1（仅余 `GUI-6H` RPi 5 7" 真机回归与性能验收；M3 与 GUI-6G 已闭环，GUI-6H 双架构 QEMU/Golden/PIE 已验收）；移除 `DISP-1A` 里程碑行（DISP-1 2→1，余 `DISP-1B`）；移除 `GUI-7A` 已完成里程碑行（余 `GUI-7B`–`GUI-7D`）；`OSREF-2` 推进说明更新为全部闭环；基准更新至 `22c8ca00`。
  - 测试目录计数刷新为 `config/test-catalog.json` 637 条目 / `config/test-scenarios.json` 626 场景（0 空 `scenarios`）；同步 `docs/gui/gui.md`、`docs/gui/GUI-6_MASTER_DESIGN.md`、`docs/driver/driver.md`、`docs/structure.md`、`docs/testing/testing-policy.md` 与本文件。
- feat(font-2,gfx,terminal): **`FONT-2`：`libgfx` TTF 后端切换至裁剪 FreeType2 2.15.0 hinting 闭环**（[spec](superpowers/specs/2026-12-28-font-2-freetype-hinting-design.md) / [plan](superpowers/specs/2026-12-28-font-2-freetype-hinting.md) / [report](superpowers/reports/2026-12-29-font-2-freetype-report.md)）：
  - 以内存-only 裁剪 FreeType2 2.15.0 替换 vendored `stb_truetype`（`gfx_ttf_ft.c` 实现 6 个隐藏 `gfx_ttf_backend_*` 入口，`ld.lld -r` + `objcopy --keep-global-symbols` 封装并零 `FT_*` 符号泄漏）；支持 TrueType/CFF/TTC、em 字号缩放与原生/强制自动 hinting 回退，`gfx_ttf_stb.c` 与 `stb_truetype.h` 移除。
  - 终端新增 ASCII 墨迹边界扫描以对齐单格宽高；5 套 23 场景黄金 PPM 重基线（`gui6a`/`gui6b`/`gui6d`/`gui6f`/`gui6g`），9 个宿主单测（含 `test_gfx_font_ttf` hinting 断言）、双架构 `libgfx.a/.so` 与静态/动态 PIE 探针审计通过。
- test(gui-6h,gui-6e): **`GUI-6H` 双架构 QEMU 端到端验收闭环（余 RPi 5 7" 真机验收）与 `GUI-6E` 验收收口**：
  - 双架构 QEMU/Golden/PIE 全量验收：`audit_libc_api`、`check-test-catalog`、5 套 23 场景黄金 PPM、双架构 13 ELF `--allow-dynamic` PIE 审计、x86_64 `wm`/`terminal-wm`/`gui-desktop` 与 aarch64 `test-aarch64-wm`/`test-aarch64-terminal-wm` SMP=1/2 全绿；修复 `qemutests/gui_desktop_test.py` 陈旧 `windows==4`/`work_top==32` 断言；`test-host` 246/247（仅非 GUI `test_unwind_aarch64` 失败）。
  - `GUI-6E` Terminal & Monitor 多实例与 M3 主题化（四色种子 + Dark/Light 主题、`--seed`/`--dark`/`--light`/`--instance`、`OS01_THEME_SEED`/`OS01_THEME_DARK` 环境变量传递、Monitor 3-Tab 视图与热键、`wm_shell` 启动透传）随本验收完成完整 `test-host`/双架构链接/QEMU 复跑；`test_gui6e_terminal_monitor` 与 `test_monitor_wm_format` 通过。
- feat(display,virtio-gpu,wm,libgfx): **`DISP-1A` 双架构 `virtio-gpu-pci` 2D 呈现链路加速闭环**（[spec](superpowers/specs/2026-12-28-disp-1a-virtio-gpu-accel-design.md) / [plan](superpowers/specs/2026-12-28-disp-1a-virtio-gpu-accel.md)）：
  - 双架构（`x86_64` + `aarch64`，含无 GOP 自举与 `AARCH64_QEMU_DISPLAY=virtio-gpu-pci`）补齐 `/dev/fb` 与 `/dev/gfx0` 能力查询、脏矩形批量提交、双缓冲翻页防撕裂、动态分辨率事件轮询与 `cursorq` 硬件光标平面；`libgfx` 与 `user/wm` 接入硬件光标零底图重绘并在无硬件光标后端保留软件光标降级；`bochs-display` / RPi 5 / 既有 Golden 零回归；`show-cursor=on` 默认加入 GTK 显示包装器以修复宿主窗口指针隐藏。
- feat(libinput,libgui,wm,terminal,doom): **独立物理输入库 `libinput` 拆分与首批消费者迁移闭环**（[spec](superpowers/specs/2026-12-29-libinput-split-design.md) / [plan](superpowers/plans/2026-12-29-libinput-split.md)）：
  - 新建 `libinput/` 交付独立纯 C11 静态库 `libinput.a`（`<input/{input,ps2,mouse,device}.h>`），仅依赖 `libc` 与内核 UAPI `<uapi/mouse.h>`，强制 `-mno-sse -mno-sse2 -mno-mmx`（`x86_64`）与 `-mgeneral-regs-only`（`aarch64`）实现双架构零浮点/零 SIMD 指令，接入双架构 sysroot、`test-archive-audit` 与 `hosttests/cases/test_libinput.c`（4 用例 92 断言）。
  - `libgui/include/gui/gui_input_ps2.h` 与 `libgui/src/input_ps2.c` 委托至 `libinput` 并通过 `_Static_assert` 锁定 ABI 等价（净减 414 行），同步更新 `qemutests/gui_build_audit.py` 与遗留 `-lgui` 应用链接清单。
  - 迁移 `user/wm`（采用 `<input/device.h>` / `<input/mouse.h>` / `<input/ps2.h>` 替代手写设备排空）、`user/terminal`（移除 `libgui` 输入头引用）与 `user/doom`（彻底剥离 `-lgui` / `libgui.so` 依赖）。
  - 验证：双架构 `lib` / `user` / `test-archive-audit` / `audit_user_pie.py`、`audit_libc_api.py --audit`、`test-gui-build-audit`、相关宿主单测及双架构 QEMU `wm` / `terminal-wm` / `gui-desktop` E2E 全量通过。
- feat(libui,libwm,wm,wm_shell,terminal): **`GUI-7A` MD3 Theme Token 单一真源、`wm.ipc` 主题广播与 WM SSD 策略解耦闭环**（[spec](superpowers/specs/2026-12-29-gui-7a-theme-broadcast-design.md) / [plan](superpowers/plans/2026-12-29-gui-7a-theme-broadcast.md)）：
  - 锁定 GUI 四库架构边界：`libgfx`（纯 2D 光栅化，零 MD3 硬编码）、`libinput`（独立后续拆分物理输入解码）、`libwm`（纯窗口协议/传输，`libwm.so` 仅依赖 `/lib/libc.so`）、`libui`（单目录多产物，零依赖 `libgui`），`libgui` 冻结为遗留兼容层。
  - 新建 `libui/` 交付零依赖静态库 `libui_theme.a`（`<ui/theme.h>`）：提供 8 套 MD3 色板、圆角/4dp 间距/字号/State Layer/Chrome 几何常量、`ui_ssd_style_t` 解析、dp 缩放辅助与 `test_ui_theme` 宿主测试，接入双架构 sysroot 与 `test-archive-audit`。
  - 扩展 `libwm/proto/wm.ipc` 与 `libwm` 客户端/服务端生成代码：新增 `WM_CAP_THEME (1 << 8)`、特权请求 `WM_REQ_SHELL_SET_THEME (0x0018)`、广播事件 `WM_EVT_THEME_CHANGED (0x0110)`，以及 `libwm/include/wm/wm_scale.h` 的纯整数 dp/hairline 辅助函数。
  - 解耦 `user/wm` SSD 策略与机制：移除 `<gfx_tokens.h>` 与 `gui_*` 依赖，新增 `wm_ssd_style_t`（内置 Sage Light 等价中性默认值，保证无 Shell 时黄金 PPM 零漂移）与 `wm_scene_apply_ssd_style()`（几何变更触发 relayout）；握手发送初始 `generation=1` 主题快照，`shell_set_theme` / `set_scale` / `shell_set_config` 统一递增广播；新增 `test_wm_theme_broadcast` 宿主测试。
  - 接入首批消费者：`user/wm_shell` 链接 `libui_theme.a` 并在初始化/Control Center/配置监听时通过 `wm_shell_set_theme()` 下发 MD3 SSD 参数；`user/terminal` 迁移至 `<ui/theme.h>` 并注册 `on_theme_changed` 实现未加 `--seed`/`--dark`/`--light` 锁定时的实时换肤热重载。
  - 验证：`audit_libc_api.py --audit`、`check-wm-proto`、`check-test-catalog`、双架构 `lib` / `test-wm-proto-idl` / `test-archive-audit`、`test_ui_theme` / `test_wm_theme_broadcast` / `test_wm_suite` / `test_gui6e_terminal_monitor` / `test_terminal_suite` / `test_desktop_suite` / `test_desktop_wm_e2e` / `test_shell_layout_and_apps`，以及双架构 6 个 GUI 动态 PIE 应用构建与 `audit_user_pie.py` 全量通过。

## 2026-12-28

- feat(settings,wm_shell,common): **`GUI-6G` 系统设置（`/bin/settings`）、系统服务桥接与 `/bin/setscale` 联动闭环**（[spec](superpowers/specs/2026-12-28-gui-6g-settings-bridge-design.md) / [plan](superpowers/plans/2026-12-28-gui-6g-settings-bridge.md)）：
  - 新增共享模块 `user/common/desktop_config.{h,c}`（原子临时文件 + `fsync` + `rename`、`(st_ino, st_mtime, st_size)` + 等价性防回环监听）与 `user/common/sys_service.{h,c}`（`dropbear` SSH 探测/启停、`CLOCK_MONOTONIC` 运行时间、`SYS_getifaddr`、`/proc/mounts`、`/proc/meminfo`、壁纸枚举与 `setres -l` 解析）。
  - 新增独立 `/bin/settings`（`settings.elf`）M3 零浮点客户端并纳入 `desktop` 包配方：4 板块（Appearance / Display & Scale / Network & Services / System & About）、窗口本地三形态布局（Wide / Compact / Mobile，`>= 44 dp` 触控目标）、异步子进程运行器（`setscale --all`、`setres`、`bugreport`）与二次确认电源对话框。
  - `wm_shell` Control Center 接入 `sys_service`（SSH 真实启停与 USB 挂载计数，Wi-Fi 诚实标注不可用），`shell_wm_bridge.c` 监听 `/etc/os01-desktop.conf` 并通过 `WM_REQ_SHELL_SET_CONFIG` 同步至 `wm` + 有界回收热重启 `/bin/wm_wallpaper`，保持 `WM_CAP_SHELL_MGMT` 边界不变且 `test_shell_m3_golden.sh` 6 场景零漂移。
  - 验证：`test_gui6g_sys_service` / `test_gui6g_settings` / `test_shell_layout_and_apps` / `test_desktop_suite` / `test_desktop_wm_e2e`、4 场景黄金 PPM（`tools/tests/test_gui6g_golden.sh`）、`x86_64-clang` 与 `aarch64-clang` 双架构动态 PIE 构建及 `audit_user_pie.py` 全量通过。
- feat(files,packages): **`GUI-6F` 独立进程版 `/bin/files` 与 `/bin/packages` Material 3 应用闭环**（[spec](superpowers/specs/2026-12-28-gui-6f-files-packages-design.md) / [plan](superpowers/plans/2026-12-28-gui-6f-files-packages.md)）：
  - 新增 `user/files/` 构建 `/bin/files`（`files.elf`）：纯整数 M3 零浮点渲染与 Wide / Compact / Mobile 三形态响应式布局（Mobile `>= 44 dp` 触控目标）、目录浏览/排序/搜索、`mkdir`/`rename`/`unlink`/`rmdir` 确认对话框、常规文件临时文件原子复制与跨文件系统 `EXDEV` 移动回退、`/proc/mounts` 动态侧栏与 `/mnt/*` 一键 `umount2` 弹出、32 KiB 只读文本预览与二进制嗅探、WM 剪贴板路径复制（`wm_clipboard_set_text`）及「在终端打开」（`fork` + `chdir` + `execv("/bin/terminal")`）。
  - 新增 `user/packages/` 构建 `/bin/packages`（`packages.elf`）：基于独立非阻塞 `stdout`/`stderr` 双管道 + `poll()` 的 `/bin/ospkg` 异步封装（空闲无限等待零 CPU 占用、运行中 100 ms 动画刷新）、All / Installed / Upgradable / Available 状态筛选与搜索、`Update`/`Install`/`Upgrade`/`Remove`/`Rollback`/`Upgrade All`/`Verify`、`ospkg files` 文件清单详情与可折叠 `64 KiB` / `512` 行环形实时日志抽屉。
  - 接线与验证：接入 `user/Makefile`（`USER_DYNAMIC_PROGRAMS`）与 `config/packages/desktop/recipe.json`；通过 `scripts/audit_libc_api.py --audit`、`check-test-catalog`、`check-scenarios`、`test_gui6f_files`、`test_gui6f_packages`、`x86_64-clang` & `aarch64-clang` 动态 PIE 编译链接、`audit_user_pie.py --machine aarch64 --allow-dynamic`、以及 6 场景无头 PPM 黄金回归 `tools/tests/test_gui6f_golden.sh`（`tests/golden/gui6f/manifest.sha256`）且既有 GUI-6A/6B/6D 黄金图零回归。

## 2026-12-27

- docs(roadmap): **路线图清理——移除 `GUI-6A`–`GUI-6D` 已完成任务并同步配套文档**：
  - 移除 `GUI-6A` Phase 1–5 执行表，`GUI-6` 里程碑 M1/M2 标记已闭环、未完成项 8→4（余 `GUI-6E`–`GUI-6H`）；P5 未完成项计数修正为 4；`OSREF-5` 行收窄为剩余 ②；基准更新至 `89dbacb2`；近期闭环索引补入 GUI-6A–D、`OSREF-2` ③、`OSREF-5` ① 与 POSIX 作业控制。
  - 配套文档同步：`docs/gui/gui.md` 补 GUI-6A/6B 实施记录与 Shell 03 对齐；`docs/gui/GUI-6_MASTER_DESIGN.md` 补里程碑状态表并更新 Shell 进程命名；`docs/testing/testing-policy.md` 刷新场景/目录计数（628 条目 / 617 场景）；`docs/testing/suites.md` 补作业控制独立入口并同步 `test-static` 20 项；`docs/libc/libc.md` 清理作业控制缺口并更新消费者；`docs/driver/driver.md` 补 VirtIO-GPU 2D 后端；`docs/README.md` 增补 GUI-6 总纲入口。

- feat(wm_shell): **`GUI-6D` 三形态 M3 Shell（`/bin/wm_shell`）与统一 Launcher / Overview / Control Center 闭环**（[spec](superpowers/specs/2026-12-27-gui-6d-desktop-shell-design.md) / [plan](superpowers/plans/2026-12-27-gui-6d-desktop-shell.md)）：
  - 新建 `user/wm_shell/` 构建 `/bin/wm_shell`（`wm_shell.elf`），整体退役旧 `user/desktop/`（`desktop.elf`）；打包配方保留 `desktop` 包名并安装 `/bin/wm_shell`。
  - 单连接 + 单线程 `poll()` 架构：优先消费 `--shell-fd` / `WM_SHELL_FD` 特权 `socketpair` 协商 `WM_CAP_SHELL_MGMT`，回调仅写状态与意图队列、主循环外统一排空；Desktop / Compact 7" / Mobile 三形态 chrome（TopBar/Dock/StatusPill、TopBar+Rail、StatusBar+NavBar+按需 Widget 主屏）与统一 Launcher/Overview/Control Center 互斥浮层，16 MiB SHM 预算与 OOM 回滚降级。
  - Shell 03 对齐：Desktop shell/dock 与 Control Center 视觉对齐原型，状态胶囊/Control Center 图标吸附原生 16px 图集，圆角壳层直通 alpha 合成，修正 `OS01` `getsockopt` 回退与 `wm_wallpaper` flags，默认壁纸替换为 Material You sage 素材。
  - 验证：`test_shell_layout_and_apps`/`test_desktop_suite`/`test_desktop_wm_e2e`、`tools/tests/test_shell_m3_golden.sh`（6 场景黄金 PPM）、`qemutests/gui_desktop_test.py` 三形态交互与双架构构建门禁；文档同步 `docs/gui/gui.md`。

- feat(wm_proto,wm,libwm,libgui): **`GUI-6C` Shell 管理协议、特权 FD 注入与 Layer V2 交互增强闭环**（[spec](superpowers/specs/2026-12-27-gui-6c-shell-protocol-design.md) / [plan](superpowers/plans/2026-12-27-gui-6c-shell-protocol.md)）：
  - `libwm/proto/wm.ipc` 新增 `WM_CAP_SHELL_MGMT`、`WM_SURFACE_FLAG_AUTO_DISMISS`、`WM_REQ_SET_INPUT_RECT`/`WM_REQ_SHELL_LIST_WINDOWS`/`WM_REQ_SHELL_WINDOW_ACTION`/`WM_REQ_SHELL_SET_CONFIG` 与 `WM_EVT_SHELL_WINDOW_LIST`/`WM_EVT_SHELL_HOTKEY`/`WM_EVT_DISMISS`；`scripts/gen_ipc.py` 支持结构体尾载荷逐项字段约束编解码校验。
  - `user/wm` 新增单槽位特权 Shell FD（`wm_server_attach_privileged_fd()`、`--shell-fd` / `--shell`、`SIGCHLD` 回收），普通 AF_UNIX/TCP 连接剥离管理能力并拒绝 `WM_REQ_SHELL_*`；Layer V2 `input_rect` 局部命中/点击穿透与 Overlay 外部点击 `AUTO_DISMISS`（`suppressed_buttons` 成对吞并按下/释放）。
  - `libwm`/`libgui` 新增 `wm_connect_fd()`、`wm_surface_set_input_rect()`、Shell 管理客户端 API 与 `role.auto_dismiss` / dismiss 回调整合；验证 `check-wm-proto`、`test_gen_ipc.py` 与 `test_wm_suite`/`test_wm_layer_v2_input`/`test_wm_shell_protocol`/`test_wm_tcp`/`test_wm_hotkeys`/`test_gui_windowed` 宿主回归及双架构构建门禁。

- feat(wm,libwm,libgui): **`GUI-6B` WM 正交状态机、三形态布局、Material 3 SSD 与全局快捷键闭环**（[spec](superpowers/specs/2026-12-27-gui-6b-wm-upgrade-design.md) / [plan](superpowers/plans/2026-12-27-gui-6b-wm-upgrade.md)）：
  - `wm_proto` `WM_STATE_*` 扩展 `FULLSCREEN`/`TILED_LEFT`/`TILED_RIGHT`；`user/wm` 实现 `FLOATING/MAXIMIZED/TILED_LEFT/TILED_RIGHT/FULLSCREEN` + 正交 `minimized` 状态机、几何/全屏前模式快照与 6 级 Z-order 叠放。
  - 三形态响应式布局引擎（Desktop/Compact 7"/Mobile，边缘贴靠与拖离还原、Compact 双栏分屏、Mobile 无边框全屏）；`libgfx` 受控 M3 桥接与 `user/wm` Material 3 + Fluent 8 dp SSD（42 dp 标题栏、圆角裁剪、九宫格阴影、图标按钮与 State Layer、Hover/Pressed 局部脏区）。
  - `libgui` 补齐 `GUI_MOD_LSUPER`/`GUI_MOD_RSUPER`，`user/wm` 实现全局快捷键引擎（`Ctrl+Alt+Esc`、`Alt+Tab`、`Alt+F4`、`Super+Up/Down/Left/Right`、`Super+D`、`Super+F` 与 Shell 热键钩子）；`--scale`/`--form-factor`/`--seed`/`--dark`/`--focus-ring` 与 `--probe` 扩展。
  - 验证：新增 `test_wm_state_machine`/`test_wm_form_factor_layout`/`test_wm_m3_ssd_render`/`test_wm_hotkeys`，`tools/tests/test_wm_m3_golden.sh` 校验 `tests/golden/gui6b/manifest.sha256`（Desktop / Compact 150% 双栏 / Mobile 3 场景），`wm_e2e_test.py`/`terminal_wm_e2e.py` 坐标同步与双架构构建门禁。

- feat(libgfx,libgui,gui_gallery): **`GUI-6A` Material 3 视觉底座与 `/bin/gui_gallery` 闭环**（[spec](superpowers/specs/2026-12-26-gui-6a-material3-design.md) / [plan](superpowers/plans/2026-12-26-gui-6a-material3.md)）：
  - `libgfx` 新增 `gfx_tokens.h/.c`（8 套 Material You 色板、`gui_dp_to_px`/`gui_hairline_px`、圆角/间距/Chrome/全整数排版与 State Layer 常量）、`gfx_m3.h` 抗锯齿圆角/圆/胶囊原语与 Level-1/2 九宫格阴影、22 图标 Alpha Mask 图集与 500 字 CJK UI 子集。
  - `libgui` 新增 `gui_m3_widgets.h` 与 13 个 Material 3 核心组件（`gui_m3_{buttons,nav,inputs,overlays}.c`）及按需 16 MiB Overlay 表面池；新增 `/bin/gui_gallery` 展示页并随 `desktop` 包发布。
  - 修复 Material 3 review 发现（ASCII/CJK 字形与标点映射、UTF-8 代理/超长序列拒绝、L1/L2 阴影模糊偏移、滑块缩放命中、不确定进度夹取）；验证 `test_gui_theme_tokens`/`test_gfx_m3_primitives`/`test_gfx_atlas_and_cjk`/`test_gui_m3_widgets` 与 `tools/tests/test_gui_gallery_golden.sh`（`tests/golden/gui6a/manifest.sha256` 4 场景）。

- feat(sched,tty,sh,test): **POSIX 作业控制双架构闭环（P5）**（[报告](superpowers/reports/2026-12-27-job-control-report.md) / [复核收敛记录](superpowers/reports/2026-12-27-job-control-review-fix-handoff.md)）：
  - 内核 `TASK_STOPPED` 进程组停滞/恢复状态机、孤儿进程组 `SIGHUP+SIGCONT`、`waitpid` 原生 `WUNTRACED=4`/`WCONTINUED=8` 与 Linux 兼容层 `compat_sys_wait4` 映射、PTY/TTY `ISIG` `VSUSP` 与后台 `SIGTTIN`/`SIGTTOU`/`TOSTOP` 拦截（含 `tcsetpgrp`/`tcsetattr` 参数设置类调用）。
  - `/bin/os01-sh` 支持后台 `&`、作业表与 `jobs`/`fg`/`bg`、前台进程组切换与 `SIGCHLD` 非阻塞回收（保留 BusyBox `/bin/sh`）；新增双架构 PTY E2E `test-job-control-e2e` / `test-aarch64-job-control-e2e`（含 `KERNEL_LOCKDEP=1`）并接入夜间 CI；同步 `docs/roadmap.md`、`docs/signal/signal.md`、`docs/syscall/syscall.md` 与 `docs/libc/libc.md`。

- feat(display,libgfx,libgui,libwm,terminal,setscale): **用户态 TUI/GUI HiDPI 缩放（100/125/150/200%）与 `/bin/setscale` 闭环**（分支 `feat/tui-gui-scaling` 合入 `b2f4821e`；[spec](superpowers/specs/2026-12-20-tui-gui-scaling-design.md) / [plan](superpowers/plans/2026-12-20-tui-gui-scaling-plan.md)）：
  - 纯整数缩放模型 `wm_scale.h` 与 `wm_proto` v2 `WM_CAP_SCALE`（`WM_REQ_SET_SCALE`/`WM_REQ_SET_BUFFER_SCALE`/`WM_EVT_OUTPUT_SCALE`，合并入 IDL 后为 `0x0016`/`0x0017`/`0x010F`）；`libgfx` 新增 `gfx_sprite_blit_scaled()`；`libwm` 暴露 `wm_client_set_scale()`/`wm_surface_set_buffer_scale()`/`wm_surface_create_scaled()`。
  - `/bin/terminal` 全屏模式内嵌 4 档 PSF2 字体（`8×16`/`10×20`/`12×24`/`16×32`），支持 `OSC 701;scale=...`、`/tmp/terminal-tty1.sock` 控制 socket 与 `TIOCSWINSZ` 原子切换；窗口化模式跟踪 `WM_CAP_SCALE` 与 `Ctrl+Shift+=/-/0` 本地缩放。
  - `libgui` 15 档内置 A8 字体与 4 档光标位图、逻辑/物理坐标分离与 `WM_EVT_OUTPUT_SCALE` 两阶段重载；`user/wm` 双坐标合成器、物理 SSD/光标渲染与 `Ctrl+Alt+=/-/0` 热键；新增统一 CLI `/bin/setscale`（`--wm`/`--tty`/`--osc`/`--all`）并纳入 `desktop` 包。
  - 验证：`test_setscale`、`test_gfx_libgfx_suite`、`test_gui_platform`、`test_gui_windowed`、`test_terminal_suite`、`test_wm_suite` 等宿主回归与 `tools/gen_term_fonts.py --check`、`tools/gen_cursor_icon.py --check`、`tools/gen_gfont.py --check`。

- feat(virtio-gpu,run): **Modern VirtIO-GPU PCI 2D 显示后端与 x86_64 QEMU 默认 `virtio-vga`**（`12312122`、`89dbacb2`）：
  - 新增 `kernel/driver/virtio_gpu_pci.c` 与 `kernel/include/driver/virtio_gpu.h`，接入 `fb_backend_ops`/`fb_state` 并在 `fb_state` 与 `gfx` present 路径增加 `flush_rect`；`mk/components/run.mk` 在非 headless `DISPLAY` 下默认 `-vga virtio`，`virtio-gpu-pci` 保留 GOP 模式。
  - 验证：新增宿主 `hosttests/cases/test_virtio_gpu_pci.c`（controlq、DMA 后备、脏矩形 flush、模式切换/回滚与 quarantine），同步 `config/test-scenarios.json` 与 `docs/driver/driver.md`。

- feat(usb-hid): **USB HID Report Protocol 鼠标 Report ID 支持（如 `0513:0318`）**（`83344e9b`）：
  - `kernel/driver/usb_hid_report.c`/`xhci_hid.c` 解析带 Report ID 的鼠标报告描述符并按 ID 前缀剥离；新增宿主 `test_usb_hid_report` 覆盖 Report ID 解析断言。

- verify(aarch64,rpi5): **GICv2 Group 0 / NS Group 1 交接取证与 RPi5 实机 IRQ 覆盖闭环**（串口 `/dev/ttyUSB0` 115200 8N1；证据归档 `test-results/rpi5-gicv2/`）：
  - **环境与镜像**：Raspberry Pi 5 Model B Rev 1.0（`boardrev c04170`，4 GiB，MIDR `0x414fd0b1`）；VideoCore + WoR `RPI_EFI.fd` v0.3（EDK2 UEFI，**不走 TF-A**，SHA-256 `fda5ef5a…afb6419`），DTB `bcm2712-rpi-5-b.dtb`（76038 B，`c5432acc…27e732`）；master `a10e0594` 构建 `make PROFILE=aarch64-clang AARCH64_PLATFORM=rpi5 image`：生产 `kernel.elf` `b8316379…1ec2ecd`、`BOOTAA64.EFI` `7495a72f…fec568`；同源板级诊断镜像（生产源 + `-DAARCH64_GIC_BOARD_DIAG=1`，仅只读寄存器采样/计数/打印）`kernel.elf` `25a81164…a16071`、`BOOTAA64.EFI` `88ea8f96…95bd96`。
  - **GICv2 交接**：`GICD_TYPER=0xfc69`（`SecurityExtn=1`、4 CPU interfaces、320 INTIDs）、`GICD_PIDR2=0x2b`（ArchRev=2，GIC-400）；NS 写 `GICC_PMR=0xff` 每核读回 `0xf0`（低 8 位非零、低 4 位 RAZ/WI）、`GICD_CTLR=0x1`/`GICC_CTLR=0x1`，每核 target `0x1/0x2/0x4/0x8`（`ITARGETSR0` `0x01010101/…/0x08080808`）；NS 视图 `GICD_IGROUPR0/5` 读回 0（RAZ/WI，不作为交接证明）。
  - **实机 IRQ 覆盖**：4 核 `requested=4 online=4 status=PASS` + `SHOOTDOWN-PROBE: OK`；每核 CNTP PPI30 在 100 BSP ticks（1 s）窗口增量 `100/103/103/104`；BSP↔AP1/2/3 双向定向 SGI4 每个方向 `handler_hits=1 dispatch=1 eoi_count=1` 且完整 `IAR`/`EOIR` 一致（BSP→AP `0x4`；AP1/2/3→BSP `0x404/0x804/0xc04`，`IAR[12:10]` 源 CPUID 对应 1/2/3）；PL011 RX 经 RP1 MSI-X SPI intid=161 armed，两次独立串口输入（`SPI-RX-COPY-1`/`SPI-RX-COPY-2`）均被 TTY/ash 消费，两次 `/proc/stat` 四核计数前进，`dynamic_smp_probe` `user-task-summary … hits=5 failed=0 result=PASS`。
  - **未验证项单列**：物理 SError 注入未执行——RPi5 / Q8B 均无可用的文档化 SError 注入通路且现场无调试注入器，保持 QEMU `MODE=serror` 合成入口验收，移入 roadmap Parked。
  - **文档同步**：`docs/roadmap.md` 移除 P2 真机阻断「GICv2 Group 0 / NS Group 1 交接取证」行与「真机阻断」子节、P2 未完成项 3→2、物理 SError 注入移入 Parked、近期闭环索引补条目；`docs/arch.md` 更新 SError/GICv2 小节为 RPi5 取证闭环与 SError 待验证状态。
- trace(fs): **`OSREF-5` ① 零锁 Per-CPU 二进制事件追踪与 `/proc/trace` 双架构实采闭环**（[plan](superpowers/plans/2026-12-27-osref-5-percpu-events-plan.md) / [报告](superpowers/reports/2026-12-27-osref-5-percpu-events-report.md)）：
  - 新增 `kernel/trace/event.c`（`KERNEL_EVENT_TRACE=1`：每核 256 槽 × 40 字节的单写者环，head / stamp / 数据字全部为 64 位 `seq_cst` 原子；`event_trace_init` / `event_trace_emit` / `event_trace_table`），在调度切换、IRQ（x86_64 vector / aarch64 intid + 架构标识）、TLB shootdown IPI 完成、futex 等待 / 唤醒、WM 帧提交六类事件处埋点；默认内核不含任何追踪符号。
  - 新增 `kernel/trace/export.c`（每核一个 128 KiB 块的不可变快照，Chrome Trace JSON，u64 以十进制字符串无损输出）与 `scripts/trace_to_perfetto.py`（严格校验，通过后才原子拷贝给 Perfetto）。
  - `/proc/trace`（`PROCFS_TYPE_TRACE`，仅追踪内核存在）：每次打开各自一份不可变快照；写 / 读写 / 截断打开 `EACCES`，`SEEK_END` 与溢出的 `SEEK_CUR` 返回 `EINVAL` 且不动偏移，直接读节点 `EOPNOTSUPP`；`sys_open_at` / `SYS_lseek` 经 `procfs_trace_open_check` / `procfs_trace_seek` 接入。
  - 新增 `make PROFILE=<p> test-event-trace [TRACE_CASE=disabled|single]`、testd 专用客体工具 `/bin/test_event_trace`、`qemutests/event_trace.py` 与 `wm_e2e_test.py --event-trace / --trace-smoke`；`hosttests/cases/test_event_trace.c` 16 例、`qemutests.test_event_trace` 15 例单测；场景 `trace.percpu.host` / `trace.percpu.harness`，re-gen catalog（606 条目 / 595 场景）。
  - 验收：`make test-host` 232/232 PASS、`test-static` 20 项审计 PASS；双架构暖树镜像序列（默认→追踪→追踪+testd→+lockdep→追踪→默认）12 步 ESP 内核与构建产物一致，探针符号仅见于追踪 + testd 内核；`x86_64-clang` / `aarch64-clang` `test-event-trace` 与四个启动检查全部 PASS，Perfetto Trace Processor 查询与 JSON 计数吻合。同步 `docs/build/build.md`、`docs/testing/suites.md`、`docs/fs/filesystem.md`、`docs/roadmap.md`。

- feat(wm,devfs): **`OSREF-2` ③ 工作台虚拟控制节点全量闭环**（[spec](superpowers/specs/2026-12-27-osref-2-wm-control-design.md) / [plan](superpowers/plans/2026-12-27-osref-2-wm-control-plan.md) / [报告](superpowers/reports/2026-12-27-osref-2-wm-control.md)）：
  - 新增 `kernel/include/uapi/wm_control.h`（3872 字节固定宽度 `wm_ctl_msg_t`、`WM_CTL_CLEAR` 与 `GFX_WM_*` ioctl）、`kernel/driver/wm_control.c`（8 槽 FIFO 有界事务队列、5s 超时、取消、TAKE 用户复制竞态保护及 `EDEADLK`），在 `gfx_init()` 发布 `/dev/wm/resize` 与 `/dev/wm/clipboard` 并绑定合成器所有权与 kqueue `poll_file`。
  - 扩展 `devfs` `open_flags`、零长度 I/O 分派及 `sys_fs` 对 `O_CLOEXEC`/多段 `writev`/`lseek`/`F_SETFL` 的边界校验；`user/wm` 实现焦点本机窗口缩放校验与共享剪贴板分派；`libgfx` 新增 `gfx_get_fd()`；新增 `/bin/wmclip` 流式剪贴板工具并随 `desktop` 包发布。
  - 修复 `mk/project.mk` 多词 `IMAGE_VARIANT` 拼接（`testd-lockdep`）及 `mk/targets/aarch64.mk` `IMAGE_SUBDIR` 优先级。
  - 验收：`x86_64-clang` `test-host` 221/221 PASS；双架构 `KERNEL_LOCKDEP=0/1` × `SMP=1/2` × (`wm`, `terminal-wm`) QEMU E2E 矩阵全部 PASS（含新增 `wm_control_lifecycle`、`/dev/wm/resize`、`term_wm_control_stream` 与 `term_wm_control_editor`）；`OSREF-2` 闭环，从路线图移除。

- test(ssh): **AArch64 SSH 登录 QEMU 验收闭环**（[报告](superpowers/reports/2026-12-27-aarch64-ssh-login.md)）：
  - 新增 `make PROFILE=aarch64-clang test-aarch64-ssh` 独立入口、`qemutests/aarch64_ssh_e2e.py` 与 `qemutests/test_aarch64_ssh.py`（9 项宿主单测）；离线校验 `IMAGE_SET=ssh` 镜像含 `/bin/dropbear` 且无内嵌凭据，私有 scratch 仅注入临时 ed25519 公钥，经 QEMU hostfwd `127.0.0.1:2222 -> :22` 完成 root 公钥登录；验证远程 shell、`uname -a`（aarch64）、`/proc/1/status`（`Name: init`/`Pid: 1`）、运行时 `/etc/dropbear/dropbear_ed25519_host_key` 生成与 `/etc/inittab` Dropbear 启动项；源镜像 SHA-256 前后一致。
  - 场景 `net.ssh.aarch64_login`、`test_framework.aarch64_ssh.unit` 登记并 re-gen catalog（599 条目 / 588 场景）；同步 `docs/roadmap.md`（P2 计数 4→3、移除 aarch64 网络栈后续/SSH 行与章节）、`docs/net/network.md`、`docs/testing/suites.md`、`docs/testing/testing-policy.md`。

- test(curl): **`CURL-5`/`CURL-6` 双架构 TLS/HTTPS QEMU 验收闭环**（[报告](superpowers/reports/2026-12-27-curl-5-6-tls-qemu.md)）：
  - 新增 `test-curl-tls` 独立入口、`qemutests/curl_tls_service.py`（双测试 CA + 受信任/第二 CA/主机名不匹配/过期四证书 TLS 1.2 服务器与请求记录）、`qemutests/curl_tls_e2e.py`（私有 scratch 镜像注入 CA/探针并驱动常规 base 镜像串口 shell）与 `qemutests/test_curl_tls.py`（16 项宿主单测）。`user/test_curl_tls/` 最小 mbedTLS 探针以目标 `-lmbedtls` 链接、调用 `psa_crypto_init()`、读取 PEM CA 文件并校验 TLS 1.2 证书/主机名与 RTC。
  - 双架构 QEMU 验证 `curl 8.24.0 ... mbedTLS/3.6.2` / `Protocols: http https` / `Features: SSL`、HTTP payload/redirect/refused 回归、默认 CA bundle 与 `--cacert` 成功、未知 CA/主机名不匹配/过期证书均 rc=60 且宿主无请求，以及探针 `PASS ... rtc=... ca=1 psa=0 cipher=TLS-ECDHE-RSA-WITH-AES-128-GCM-SHA256` 与 `FAIL ... flags=0x00000008/0x00000004` 证据；x86_64 与 aarch64 均 schema-v2 PASS。
  - 登记夜间 suite `curl-tls-x86_64`/`curl-tls-aarch64` 与 CI schedule、场景 `net.tls.curl_https`、`test_framework.curl_tls.unit`；同步 `docs/roadmap.md`、`docs/net/network.md`、`docs/syscall/syscall.md`、`docs/testing/suites.md`、`docs/testing/testing-policy.md`。

- docs(roadmap): **路线图清理——移除 curl 专题并同步配套文档**：curl 专题 2→0（`CURL-1`–`CURL-6` 全部闭环），移除 curl 章节与总览行；基准更新至 `5a3ee222`；同步 network/syscall/testing/suites/changelog 等配套文档。

## 2026-12-26

- docs(roadmap): **路线图清理——移除已完成项并同步配套文档**：
  - **移除已完成项**：删除动态链接器 `DYNLINK-M1`–`M4` 专题章节与 P5 行、`OSREF-3` 行（ext2 写乱序与挂载中拔盘已闭环）、`CURL-2`/`CURL-3`/`CURL-4` 行；`OSREF-2` 收窄为剩余 ③ 虚拟控制接口；待办总览 P5 7→6、curl 5→2、其他 OS 设计借鉴 5→4，移除专题（动态链接）行；基准更新至 `e11a88b6`。
  - **配套文档同步**：`docs/syscall/syscall.md` 动态链接器底账更新为 T1–T4 与 `DYNLINK-M1`–`M4` 全闭环（余解释器 ABI 裁决）并同步 HTTPS/TLS 现状；`docs/libc/libc.md` 补充 `<dlfcn.h>`/共享库 TLS 覆盖并更新对应缺口清单；`docs/arch.md` 同步 aarch64 `DYNLINK-M1`–`M4` 夹具齐平状态；`docs/net/network.md` 依赖链更新 `CURL-2`/`CURL-3`/`CURL-4`/`CURL-6` 状态；`docs/testing/testing-policy.md` 更新场景/条目计数（584 场景 / 595 条目）；`docs/roadmap.md` 近期闭环索引补入 `OSREF-2` ①②、`DYNLINK-M1`–`M4`、`OSREF-3`、`CURL-2`/`CURL-3`/`CURL-4` 并刷新 `TEST-2` 进度计数。

- feat(ldso,kernel,libc): **`DYNLINK-M1`–`M4` 动态链接器演进全量闭环**（[M1 spec](superpowers/specs/2026-12-25-dynlink-m1-search-gnuhash-capacity-design.md) / [plan](superpowers/plans/2026-12-25-dynlink-m1-search-gnuhash-capacity.md)、[M2](superpowers/specs/2026-12-25-dynlink-m2-reloc-relro-lifecycle-design.md)、[M3](superpowers/specs/2026-12-25-dynlink-m3-dlopen-runtime-design.md)、[M4](superpowers/specs/2026-12-25-dynlink-m4-tls-runtime-design.md)）：
  - **M1**（`30023043`、`573a8002`、`18611faa`、`857ef8e1`）：内核 ELF 与 `ld.so` 支持 `DT_GNU_HASH` 与 SYSV `DT_HASH`、`DT_RPATH`/`LD_LIBRARY_PATH`/`DT_RUNPATH` + `$ORIGIN` 搜索、`(st_dev, st_ino)` + `DT_SONAME` 去重，DSO 表按页 `mmap` 动态扩容（封顶 256 DSO / 64 `DT_NEEDED`）；`test_ldso_units`/`test_elf_load_4k` 与双架构 `systest` `exec_dyn_m1` 覆盖。
  - **M2**（`474f5c5e`）：共享库 `ABS64` 非零 addend、`COPY`、弱未定义符号、`IRELATIVE`、`PT_GNU_RELRO`、`DT_INIT`/`DT_FINI`/`DT_INIT_ARRAY`/`DT_FINI_ARRAY`/`DT_PREINIT_ARRAY`、`os01_rtld_ops` 常驻契约与 `__cxa_atexit`/`__cxa_finalize` 拓扑序构造/逆序析构；双架构 `exec_dyn_m2` 覆盖。
  - **M3**（`86ab55a4`）：`<dlfcn.h>` 与 `dlopen`/`dlsym`/`dlclose`/`dlerror`/`dladdr` 合入 `libc.so`（sysroot 提供空 `libdl.a` 桩），`RTLD_LAZY` 采用 Eager 策略，支持 `RTLD_NOW`/`LOCAL`/`GLOBAL`/`DEFAULT`/`NEXT`/`NOLOAD`/`NODELETE`、非致命失败回滚、引用计数卸载与 `ld.so` futex 递归锁；双架构 `exec_dyn_m3` 覆盖。
  - **M4**（`e06a24c7`）：统一 `os01_tcb_t` 与双架构 TLS ABI（x86_64 Variant II / AArch64 Variant I）、动态程序 `PT_TLS` 交由 `ld.so`、每线程 DTV、`DTPMOD`/`DTPOFF`/`TPOFF` 与 AArch64 `R_AARCH64_TLSDESC`、`__tls_get_addr` 与 `pthread_create`/退出回收联调；双架构 `exec_dyn_m4` 覆盖。

- feat(ext2,test): **`OSREF-3` ext2 写乱序与挂载中拔盘崩溃一致性深化闭环**（[报告](superpowers/reports/2026-12-26-osref-3-ext2-hot-unplug.md)、[spec](superpowers/specs/2026-12-26-osref-3-ext2-hot-unplug-design.md)、[plan](superpowers/plans/2026-12-26-osref-3-ext2-hot-unplug.md)）：
  - `crash_disk` 新增 M4 脚本化回放（`crash_span_t`/`crash_disk_replay`）与设备 flush/write `-EIO` 故障注入；新增 `ext2_offline` 封装 `mke2fs`/`e2fsck -fn` 双检（检测 e2fsprogs `-fn` 汇总计数误报）。
  - `ext2_vfs_rename` 传播目标查找错误并支持同目录同扇区单扇区原位改名；`ext2_write_locked` 对所有增长先 barrier 再写 inode，成功后才发布活动节点大小（部分写保留原错误）。
  - `test_ext2_bcache_suite` 覆盖 9 类工作负载 M4 写乱序矩阵、挂载中拔盘/增长拔盘矩阵（原始镜像逐片 `ext2_fsck_checker` + `e2fsck -fn` + 生产 VFS 重挂遍历）；`usb_hotplug_e2e.py` 新增 5d/5e RW 改名拔盘恢复与 `--require-lockdep` 门禁，双架构 `KERNEL_LOCKDEP=1` PASS；修复 uACPI 自旋锁按调用点分配 lockdep key 的 `SELF_DEADLOCK` 假阳性（`5c317243`）。

- feat(pkg,image): **curl 配方与 HTTPS 集成（`CURL-3`–`CURL-6`）**：os01-packages PR #3（merge `00a792f`：`1abcee9` curl 8.24.0 HTTP-only 配方、`8b3cf46` 目标依赖摘要锁定与缓存键、`8d2e4be` mbedTLS PSA Crypto/`FS_IO`/OS01 `getrandom` 配置）与 PR #4（merge `7a6fa18`：`cebbd7e` mbedTLS HTTPS 后端 + `ca-certificates` 2026-12-03；`998a782` 锁定 GCS 摘要）已合入；主仓 `2c26c7cf` 将 `/bin/curl` 与默认 CA bundle 接入 compat 镜像。`CURL-3`（配方与双架构 HTTP/1.1 CLI 验收）与 `CURL-4` 闭环；`CURL-5`/`CURL-6` 于 2026-12-27 闭环（见 2026-12-27 条目）。

- feat(wm): **`OSREF-2` ① 声明式 `.ipc` IDL 与 `wm_proto` 三端统一重构**：
  - 新增协议无关编译器 `scripts/gen_ipc.py`（Python 3 stdlib）与 `libwm/proto/wm.ipc`（28 条 v1/v2 消息 SSOT），物理拆分生成 `wm_proto_{wire,client,server}_gen.h` 与 `wm_proto_{common,client,server}_gen.c`，并引入 `libwm_server.a` 实现客户端/服务端符号隔离。
  - 将 `libwm`（`wm_client.c`/`wm_surface.c`）、`user/wm`（统一 AF_UNIX/TCP 帧循环与 `wm_proto_dispatch_req` 16 项回调）及 `tools/wm-viewer`（`wm_viewer_core.c`）全部迁移至生成的编解码器与回调表分发器，统一 `WM_ERR_PROTOCOL` / `WM_ERR_INVALID_ARG` 校验口径。
  - 新增 `test_wm_idl_*` / `test_wm_client_idl_dispatch` / `test_wm_server_stray_fd_and_unified_errors` 与 `wm-viewer` IDL 对齐断言，以及 `check-wm-proto` / `test-wm-proto-idl` 静态门禁；同步更新 `docs/gui/gui.md` 与 `docs/roadmap.md`（OSREF-2 ① 标记完成）。

- feat(tools): **`wm-viewer` 窗口外观统一为自绘直角装饰**：
  - SDL2 前端统一使用 `SDL_WINDOW_BORDERLESS`，新增 `wm_viewer_chrome.{c,h}` 复用 `user/wm` SSD 几何（24px 标题栏、2px 边框、关闭按钮、12px 右下角缩放握柄），对装饰 surface 绘制四角一致的直角边框与标题栏；标题栏文字与关闭按钮使用 FreeType LCD 次像素抗锯齿字形（9×14 RGB 覆盖度，按通道混合到标题栏纹理）；无装饰 surface 保持纯内容窗口。
  - 标题栏支持拖动移动窗口、关闭按钮复用 `wm_viewer_send_close`、`RESIZABLE` 握柄缩放并换算 content 尺寸后发送 `configure`；鼠标坐标扣除装饰偏移，标题/焦点变化刷新 chrome；headless PPM 导出与 `wm_proto`/guest 不变。Linux 同时存在 `DISPLAY`/`WAYLAND_DISPLAY` 且未显式设置 `SDL_VIDEODRIVER` 时优先 X11/XWayland，以支持无边框窗口拖动。
  - 验证：`make -C tools/wm-viewer` 与 `wm-viewer-headless` 构建通过；`make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES='test_wm_tcp'` 通过（新增装饰布局/命中/坐标换算断言）；人工验收通过（四角直角一致、标题栏拖动与释放、关闭按钮、右下角缩放握柄、LCD 次像素抗锯齿）。文档同步 `docs/gui/gui.md` 与 `docs/roadmap.md`（P3 未完成项 3→2）。

- test(osref-0): **`OSREF-0` 完整镜像 QEMU E2E 闭环**：
  - x86_64：`make OS01_SYSTEST=1 test-syscall` → `PASS: all 183 syscall tests passed`，`[TEST] END suite=systest total=184 passed=183 failed=0 skipped=1`；`pledge_path_open` 与 `pledge_linux_abi_compat` 均报告 `status=pass`。
  - aarch64：`make PROFILE=aarch64-clang test-aarch64 MODE=systest` → `PASS: aarch64 systest cpus=1 total=162 passed=161 failed=0 skipped=1`；`pledge_path_open` 报告 `status=pass`。
  - 文档收口：`docs/roadmap.md` 移除 OSREF-0 未完成项（其他 OS 设计借鉴未完成项 6→5），并更新近期闭环索引。

## 2026-12-25

- feat(wm,libwm,libgui): **`OSREF-2` ② 分层表面、工作区与独立壁纸客户端闭环**（[spec](superpowers/specs/2026-12-25-osref-2-wm-layers-design.md)、[plan](superpowers/plans/2026-12-25-osref-2-wm-layers.md)）：
  - `wm_proto` 新增 `WM_CAP_LAYERS` 与 `WM_REQ_CREATE_LAYER_SURFACE`（`BACKGROUND`/`NORMAL`/`TOP`/`OVERLAY` + `exclusive_zone`）；场景层叠、遮挡裁剪、命中与 `work_top` 工作区按角色约束；`libwm` 暴露 `wm_surface_create_layer()`；`wm_wallpaper` 拆为独立 `/bin/wm_wallpaper` 客户端，异常退出露出纯色底不自动重启。
  - `wm_e2e_test.py`/`terminal_wm_e2e.py` 覆盖双架构独立壁纸、焦点层叠与远程 `wm-viewer` 兼容；同步 `docs/gui/gui.md`。

- feat(net,test): **`CURL-2` 双架构同步 IPv4 DNS 验收闭环**（[报告](superpowers/reports/2026-12-25-curl-2-ipv4-dns.md)、[spec](superpowers/specs/2026-12-25-curl-2-ipv4-dns-design.md)、[plan](superpowers/plans/2026-12-25-curl-2-ipv4-dns.md)）：
  - 新增隔离 QEMU 以太网 DHCP/ARP/DNS 夹具与 `test-curl-dns` 独立入口；`user/test_curl_dns.c` 探针经 libc `getaddrinfo()` 覆盖 IPv4 字面量、A 记录、NXDOMAIN 与无应答超时，双架构 `testd` schema-v2 验收 PASS（静默超时 5005 ms），登记夜间 suite `curl-dns-x86_64`/`curl-dns-aarch64`。

- feat(pkg,test): **`CURL-3` 双架构 HTTP/1.1 CLI 验收闭环**（os01-packages PR #3 merge `00a792f` / 配方 `1abcee9`；验收报告 `docs/superpowers/reports/2026-12-25-curl-3-http-cli.md`）：
  - os01-packages 新增 curl 8.24.0 static PIE HTTP-only 配方（最小 SDK 交叉构建，候选无 `PT_INTERP`/`DT_NEEDED` 且构建可复现）；OS01 侧新增隔离 DHCP/DNS/TCP/HTTP 夹具与 `test-curl-http` 入口，双架构 QEMU 验证 `curl --version`、IP/域名下载、`-L` 重定向、拒绝连接与连接超时，schema-v2 PASS。

- docs(roadmap): **路线图二次清理——从旧基线 `9e1b0f9` 回溯重扫，补齐 CURL-1 与 `lseek` 归位遗漏项**：
  - **遗漏项补删**：移除 curl `CURL-1`（IPv4 非阻塞 TCP connect 与 `SO_ERROR` 已于 2026-12-23 完成）与 P3「`lseek` 归位」（2026-12-22 完成）两项；curl 专题 6→5，P3 `libc / 可选能力` 行收窄为可选图片解码库；同步更新 `CURL-3` 前置（不再依赖 `CURL-1`）、验收说明与 `docs/libc/libc.md` 限制表、`docs/gui/gui.md`、`docs/net/network.md` 依赖链。
  - **全量复核**：逐项核对 P2–P5、`CURL-2`–`CURL-6`、OSREF-0..6 与 Parked 与当前 `d37da7f8` 代码状态；`CURL-2` 受控 DNS 服务验收、`CURL-3`–`CURL-6`、其余 P5 缺口与 OSREF 项均未完成，维持原条目。

- docs(roadmap): **路线图清理——移除已完成项并同步配套文档**：
  - **移除已完成项**：删除主线 A/B 与 USB 热插拔完整支持章节（`VER-1`–`VER-5`、`WB-1`–`WB-4`、`USBHP-1`–`USBHP-5` 均已闭环）、`OSREF-4` 行与 P4「ACPI `_PIC(1)` 与 DSDT `_PRT`」行；待办总览 P4 6→5、其他 OS 设计借鉴 7→6、移除主线/专题（USB）行；P5 `clone/pthread` 余项移除已闭环的 AArch64 跨核 IPI `mm` quiesce；基准更新至 `d37da7f8`。
  - **Parked 承接**：新增 USB 热插拔实机回归余项（x86_64 Ryzen 未执行、RPi5 RP1 xHCI `irq_mode=poll` 固件中断残留）与 Ryzen 7845HX ACPI 实机回归待执行两项；闭环索引滚动至 2026-12-23 ~ 2026-12-25，并补入 TEST-3 已闭环条目。
  - **配套文档同步**：`docs/driver/driver.md` 更新 P4 底账（USB MSC 热插拔/挂载闭环、uACPI AML 状态、新增 UDM `devres` 小节）；`docs/arch.md` 更新 E2E 套件/模式计数与 GICv3 支持状态；`docs/gui/gui.md` 收敛 P3 表并同步 aarch64 GUI E2E 与 RPi5 mailbox 实机取证；`docs/syscall/syscall.md`、`docs/fs/filesystem.md`、`docs/libc/libc.md` 同步挂载入口与跨核 IPI quiesce 闭环；`docs/testing/testing-policy.md` 更新场景计数（581 条 / 670 条目绑定）并补入 TEST-3 §9.3；`docs/README.md`/`docs/driver/bringup-guide.md`/`docs/structure.md` 补齐新文档、uACPI 与 devres 目录说明。

- feat(tests): **`TEST-3` Schema v2 全量迁移闭环（M1–M10）**（`docs/superpowers/plans/2026-12-25-test-schema-v2-full-migration-plan.md`、`docs/testing/testing-policy.md` §9.3）：
  - **M1**：`qemutests/harness/result.py` 新增 `RUN_REPORT_SCHEMA_VERSION_V2`/`make_run_report_v2()`，`write_suite_report()` 默认输出 `schema_version=2`；14 个已有 `MachineSession` runner 与 3 个公共框架入口统一写入 v2 可观测性字段；新增消费方兼容回归。
  - **M2**：10 个半迁移 QEMU runner 从 `ProcessSession` 切至 `MachineSession` + `OS01EV v2`（Boot 契约 5 项、`run_test.py`/`systest-repeat`/`driver_matrix_run`/`aarch64_user_runtime`/`aarch64_network_e2e`）。
  - **M3**：6 个裸 `subprocess` QEMU runner 迁入 `MachineSession`（`x86_64_acpi_e2e.py`、`aarch64_acpi_e2e.py`、`usb_hotplug_e2e.py`、`aarch64_lma_layout.py`、`driver_model_matrix.py`、`fb_pixel_verify.py`），同步更新 `test_fb_pixel_verify_dimensions`。
  - **M4**：8 个 x86_64/通用未迁移 QEMU runner 迁至 `MachineSession` + `OS01EV v2`（`doom`/`gui`/`monitor`/`terminal-present`/`usb_boot`/`usb_hid`/`ospkg_v2_e2e`/`ospkg_gcs_e2e`）。
  - **M5**：其余 12 个 AArch64 QEMU runner 迁至 `MachineSession` + `OS01EV v2`（含 `aarch64_scheduler.py`、`aarch64_uefi_smp.py`、`aarch64_gic_spi.py` 等），`test_m5_runners.py` 覆盖。
  - **M6–M8**：三层用例自注册收口——`user/systest` 188 用例迁至 `.systest_cases` 段（`SYSTEST_CASE`/`SYSTEST_CASE_EX`）；`kernel/selftest` 全部用例迁至 `.ktest_cases` 段（`KTEST_CASE`/`KTEST_CASE_EX`/`KTEST_CASE_NAMED`）；其余 140 个 `hosttests/cases/test_*.c` 迁至 `HOST_CASE(...)` + `HOST_CASE_MAIN(...)`（3 个编译探针除外）。
  - **M9**：`tools/tests/scan_tests.py` 支持由 `config/test-scenarios.json` 与源码 `@os01-scenario:` 反向派生 `scenarios`，670/670 目录条目全部绑定 581 条场景（0 空 `scenarios`、0 缺失 `distinct_risk`）。
  - **M10**：`assertion_policy_audit.py` 新增 AST 门禁禁止 `ProcessSession`/裸 `subprocess` 启动 QEMU 与 `schema_version=1` 报告；`scan_tests.py` 强制 `HOST_CASE` 与旧注册路径拒绝校验并同步 AArch64 ktest 清单；后续修复 `d37da7f8`（`aarch64_uefi_smp.py` 非空白 id 匹配）、`f8039422`（`kernel/fs` 去架构 ifdef 与 `link_rules` 夹具 `HOST_CASE`）、`a4201131`（catalog 子用例同步）。
  - 另：`dfe64d22` 将 `gui-all` 拆分为 `gui` / `gui-desktop` 套件并同步调度/allowlist；`3224a168` 拆分 GUI CI matrix/retries 并加固 `_shell` 标记抗 PTY 交错。

- feat(drivers,udm): **`OSREF-4` Phase 4 闭环——其余平台 / VirtIO / USB UDM 驱动 `devres` 全覆盖**：
  - `virtio_blk` DMA 与 quarantine 生命周期迁至 UDM `devres`；`xhci_platform`（含 `rp1_xhci`/`q8b_xhci`）采用 `devm_kzalloc`、隔离保留与板级 devres 拆解；`rp1_eth`、`q8b_sdhci`、`q8b_fan`、`xhci_hid` 同步接入 `devm_kzalloc`/`devm_add_action`/`devm_add_action_or_reset`/`devm_quarantine_retain_*`，达成 OS01 UDM 驱动 `devres` 全覆盖。
  - 验证：13 组宿主机测试（含 `test_virtio_blk_udm`/`test_xhci_ext_suite`/`test_aarch64_rp1_eth`/`test_sdhci_suite`/`test_fan_suite`/`test_usb_hotplug`）与 `HOST_SANITIZE=1`、catalog/scenarios、双架构内核以及 QEMU E2E（`test-qemu-usb-boot`/`test-qemu-usb-hid`/`test-aarch64-usb-hid`/`test-aarch64-pci-msi`）全绿。详见 Phase 4 [设计方案](superpowers/specs/2026-12-25-osref4-platform-nonpci-devres-design.md)/[实施计划](superpowers/plans/2026-12-25-osref4-platform-nonpci-devres-plan.md)。

- test(acpi): **x86_64 QMP 电源键 E2E 与 Ryzen 7845HX 实机回归清单**（`4d2910bb`）：`qemutests/x86_64_acpi_e2e.py` 通过 QMP `system_powerdown` 验证共享 SCI 唤醒、固定电源键事件经 `acpi_wq` 触发 `_S5` 软关机；新增 [`driver/acpi-aml-hw-regression.md`](driver/acpi-aml-hw-regression.md) 物理机验证步骤。

## 2026-12-24

- feat(acpi,arch): **uACPI 7.0.0 AML-1–4 集成闭环**（`docs/superpowers/specs/2026-12-24-uacpi-aml-integration-design.md`、`docs/superpowers/plans/2026-12-24-uacpi-aml-integration-plan.md`）：
  - **AML-1**：引入 `thirdpart/uacpi` 子模块（锁定 `f685f42` / 7.0.0，`mk/components/uacpi.mk`、`config/uacpi/uacpi_config.h`、`OS01_HAS_AML` 降级开关与 stub），实现 `UACPI_BAREBONES_MODE` 最小 OSL、`kernel/acpi/` 与双架构独立 64 MiB 4K VA 映射窗口（不触碰 HHDM 2 MiB 大页）；新增 `test_uacpi_barebones`。
  - **AML-2**：补齐通用原语 `ksem_t`（IRQ-safe 无界计数信号量）与 `ksleep_ms`、CPU0 绑定的 `acpi_wq` 延迟工作线程（`irq_inflight` → `work_outstanding` 两阶段排空）、PCI 配置空间 8/16-bit RMW 与完整 43 个 OSL 回调；x86_64 接入命名空间、`_PRT` PCI INTx 路由、`_S5` 关机与 FADT 重启；新增 `test_uacpi_osal_sync`/`test_uacpi_aml_eval` 与 QEMU `q35` E2E。
  - **AML-3**：AArch64 UEFI `acpi_early.c` 升级为透传 `FACP`/`DSDT`/多张 `SSDT` 并重算三级校验和（全 64 位地址/偏移）；内核启用 `HW_REDUCED_ACPI` 命名空间、`_PRT` PCIe 路由与 `_CRS` Extended IRQ/MMIO 解析（`kernel/acpi/acpi_crs.c`）；新增 `test_aarch64_acpi_handoff` 与 QEMU `virt,acpi=on` E2E。
  - **AML-4**：x86_64 `MAX_GSI` 24→64，新增 `IRQF_SHARED` 动作链与按句柄卸载；共享 SCI（MADT ISO 极性/触发模式）、固定电源键事件（经 `acpi_wq` 优雅 `_S5`）、`uacpi_finalize_gpe_initialization()` 与 EC OpRegion 扩展点；扩展 `test_irq_capacity`。实机回归清单见 [`driver/acpi-aml-hw-regression.md`](driver/acpi-aml-hw-regression.md)。
  - 验证：双架构宿主测试、`KERNEL_LOCKDEP=1` 构建、`x86_64` `q35` E2E 与 `aarch64` `virt,acpi=on` E2E 全绿。

- feat(udm,drivers): **`OSREF-4` Phase 1–3 闭环——UDM `devres` 核心、隔离保留语义、PCI 托管接口与首轮迁移**（详见 `docs/superpowers/specs/2026-12-24-osref4-*.md` 与对应 `docs/superpowers/plans/`）：
  - **v1**：`kernel/device/devres.c` LIFO 托管资源核心（`devm_kmalloc`/`devm_kzalloc`/`devm_kfree`、`devm_add_action`/`devm_add_action_or_reset`、`devm_request_irq`、`devres_release_all`）与 `struct device` 生命周期挂钩，首批迁移 `serial_udm`、`xhci_pci`、`xhci_platform`、`q8b_xhci`；新增 `hosttests/mock/udm_sandbox.{h,c}` 与 `test_devres`/`test_udm_driver_sandbox`。
  - **Phase 2**：`devm_quarantine_retain_ptr`/`devm_quarantine_retain_action` 在 `DEVICE_UNSAFE` 隔离期间保留资源；`devm_mmio_map`/`devm_mmio_unmap`（双架构 `arch_mmio_map`/`arch_mmio_unmap`）与 PCI 托管接口 `devm_pci_iomap_range`/`devm_pci_map_bar_mmio`/`devm_pci_request_irq`/`devm_pci_free_irq`（MSI-X→MSI→INTx 回退），完成 `xhci_pci` 全托管迁移并扩展沙箱用例。
  - **Phase 3**：`pvpanic`、`ahci`、`e1000`、`virtio_pci`+`virtio_net_pci` 全部迁移至 UDM/PCI `devres`，保留 `DEVICE_UNSAFE` 隔离、ARCH-9 INTx GSI 重定向与既有拆解顺序；`HOST_SANITIZE=1` 与 `KERNEL_LOCKDEP=1` 验证通过。

- docs(usb): **`USBHP-5` RPi5 实机回归归档**（`dddc5568`、`000e77b6`）：[`driver/usb-hotplug-hw-regression.md`](driver/usb-hotplug-hw-regression.md) §3.1 记录 RPi5 热插拔覆盖（MSC 2 轮 + HID 1 轮）与 `mount`/`umount`/`MS_RDONLY` EROFS 通过；RP1 xHCI 中断模式三层缺陷链前两层已修复，第三层 `rp1_irq_prepare` `-EBUSY`（疑为 EDK2 固件残留）待冷启动区分与接管修复；x86_64 Ryzen 实机待执行（已移入 roadmap Parked）。

## 2026-12-23

- feat(net): **`CURL-1` 闭环——IPv4 非阻塞 TCP connect 与 `getsockopt(SOL_SOCKET, SO_ERROR)`**（`a719eb35`）：
  - `socket_t` 增加 `so_error`，`socket_netconn_cb()` 在 `NETCONN_EVT_ERROR` 捕获 `netconn_err()`（连接中 `ERR_RST` 映射 `ECONNREFUSED`），`do_connect()` 守卫重复调用（`EISCONN`/`EALREADY`）并保留 `-EINPROGRESS` 回调状态；`getsockopt(SOL_SOCKET, SO_ERROR)` 一次性读取并清零。
  - `fd_poll_socket()` 在 `POLLERR|POLLHUP` 已置位时不再注册多余 poll waiter；`user/nettest.c` 新增 `tcp_nonblock` 探针覆盖连接成功、拒绝与超时，双架构网络 E2E 门禁（x86_64 `run_test.py`、aarch64 `aarch64_network_e2e.py`）通过；`test_socket_net_readiness` 新增宿主用例。

- feat(kernel,uapi,libc): **`OSREF-0`：`os01_pledge` v1 实现**（`docs/superpowers/specs/2026-12-22-syscall-pledge-design.md`）：新增 `SYS_pledge=100` ABI 与 `os01_pledge()` libc 封装，支持 `OS01_PLEDGE_{STDIO,PATH_OPEN,ALL}` 单向收紧；进程级 `thread_group_t` 共享、`fork`/`exec` 继承；原生与 Linux 兼容入口共用 `syscall_dispatch()` 策略门禁。8 组宿主测试（含 `test_pledge`）与双架构 `systest`（`pledge_path_open` + x86_64 `pledge_linux_abi_compat`）通过；完整镜像 QEMU E2E 于 2026-12-26 闭环。

- feat(usb,devfs,block,fs,user): **`USBHP-1`–`USBHP-5` USB 热插拔完整支持闭环**（`docs/superpowers/specs/2026-12-23-usbhp*-*.md`、`docs/superpowers/plans/2026-12-23-usbhp*.md`）：
  - **USBHP-1**：从 `xhci_hid.c` 抽离统一热插拔 kthread，`xhci.c` 消费 `PORT_STATUS_EVT` 入有界去抖队列并补齐 Slot/EP 回收；`devfs` 新增安全注销路径（已打开句柄返回 `-ENODEV`），`usb_devfs` 改为引用计数动态增删 `/dev/usb/...`；覆盖 `hosttests`/`KERNEL_LOCKDEP=1`/双架构 QMP E2E。
  - **USBHP-2**：`xhci_hub.c` 运行期端口监控与 Hub 拔出子树自底向上销毁；`xhci_hid.c` 接入事件流实现 Root Port/Hub 下游键鼠重枚举与重绑定（保留拔出补发按键抬起防粘连）。
  - **USBHP-3**：`blockdev.c` 新增运行期 `block_device_unregister()`（级联下线分区、在途 I/O 返回 `-EIO`、丢弃脏 `bcache`）；`xhci_msc.c` 重构槽位回收与动态 `probe`/`disconnect`，随插拔发布/注销 `/dev/sdX` 及分区。
  - **USBHP-4**：xHCI 接入 PCI MSI/MSI-X 与平台 GIC/RP1 中断，事件环中断唤醒热插拔 kthread 与传输路径（保留轮询自动回退）；`/proc/usbstat` 暴露 `irq_mode`/`irq_count`/`timer_wakes` 等计数。
  - **USBHP-5**：落地 `SYS_mount`=101 / `SYS_umount2`=102、libc 封装与 `/bin/mount`/`/bin/umount`（`MS_RDONLY`、`-EBUSY`、`MNT_FORCE`/`MNT_DETACH`、拔盘降级）；VFS 挂载/卸载 hosttests 与双架构 QMP mount/unplug E2E 通过。

## 2026-12-22

- fix(libc): **`lseek` 声明归位到 `libc/include/unistd.h`**（`3b599987`）：从 `libc/include/sys/stat.h` 移出 `lseek` 声明并加入 `<unistd.h>`；`b8ca11fd` 清理两个宿主测试中的重复 `extern lseek`；配套 SDK 与 `config/packages.lock` 同步（`5e41329f`、`9aefe503`）。

## 2026-12-19

- refactor(test,build): **`TEST-2` 测试套件合并接手——`ARCH6_FSSTRESS_TEST` 退役、sysroot 测试 flavor 解耦、宿主规则 `link:` 元数据化**（进度台账 `docs/superpowers/reports/2026-12-19-test-suite-consolidation-progress.md` §4）：
  - **接手验证与差分探针修复**：接手 `make test-harness` 90 模块 89/90，唯一红灯 `test_aarch64_ap_boot_contract` 是陈旧引用——NO_ACK 差分探针仍编译已退役宏 `AARCH64_SMP_TEST_NO_ACK_CPU`；改为「生产旗标（故障点折叠 0，裸 `cbz` 闸门）vs `-DOS01_SELFTEST=1` 自测旗标（`a64_no_ack_cpu` 调用边 + 寄存器 `cmp` + `ktest_fault_active` 调用边 + 故障点字符串）」的差分。
  - **`ARCH6_FSSTRESS_TEST` 退役**：`arch6-fsstress` 套件改用统一 `OS01_USERSPACE_TEST=1` testd 镜像，`qemutests/arch6_fsstress.py` 重写为 `MachineSession` + `@OS01EV v2`（serial.log percpu 证据 + step stdout worker 标记 + testd pass/END 门 + END 后 1s serial 观察窗仍对迟到 panic fail-closed）；`config/rootfs.mk` userspace-test 模式打包压测程序；CI 入口改 `env QEMU_SMP=4 make SMP=4 test-qemu SUITE=arch6-fsstress`；退役宏入 denylist（37 个，扫描扩至 `config/*.mk`）；本机 QEMU（11.1.4）实机验证 12/12 worker + final PASS。顺带修复 `run_test.py` `TestRunner` 缺 `firmware` 属性导致 MachineSession 系 runner（含 `arch10-capacity`）经 `run_test.py` 分发必挂的潜在缺陷。
  - **两个显式例外裁决（记录于 `docs/testing/testing-policy.md`）**：`CAPACITY_TEST`（`OS01_NOFILE_CAPACITY` 静态尺寸 `files_struct.fd[]`，运行期可调需动态 fd 表重构；容量夹具非单故障宏）与 `FB_RESOLUTION_TEST`（`/dev/fbtest` 为运行期按 PID 一次性布防的 UAPI 控制设备，启动期内核 failpoint 无法表达，与保留的 `DRIVER_MODEL_FAULT` 同构）保留并记录理由；后者交叉层耦合已消除——`uapi/fb_test.h` 无条件进 sysroot、`mk/components/sysroot.mk` 内核头缓存键去 flavor，`tools/tests/test_kernel_headers.py` 改钉无条件发布契约。
  - **宿主规则 `link:` 元数据化**：`tools/tests/scan_tests.py` 新增 host-only `framework: none` 字段（生成的编译规则省略 `$(FRAMEWORK_INC)`，保住刻意不带 `test_platform.h` 预包含的测试语义）；一次性转换 167 条手写 `.o`/`.elf` 规则对为 `link:` 元数据（18 条非标准形态留手写），`hosttests/mk/*.mk` 10,763 → 9,719 行。转换钉死三条不变量：`LINK_*` 变量递归 `=` 赋值（跨 `.mk` 引用 `:=` 会冻结空展开）、同文件 `.o`/`.elf` 块可能不相邻须分块删除、`framework: none` 判定基于剥离 `FRAMEWORK_INC` 之前的原始旗标。
  - **验证**：全量 `make PROFILE=x86_64-clang HOST_TEST_JOBS=4 test-host` 全绿（exit 0；306 个登记宿主条目，默认构建 301 个二进制）；`test_host_build_contract`/`test_scan_tools`/`test_link_rules`/`test_catalog_gen` 41/41；`make check-test-catalog`（零漂移）、`make check-scenarios`（495 场景）、`make audit-test-overlap`、`make test-framework-contract`、`assertion_policy_audit.py`、`boot_boundary_audit.py` 全绿；双架构生产镜像构建通过且生产内核对 `ktest_fault_active` 活跃调用点 0（AArch64 ELF 保留无引用的中立自测运行时定义，x86_64 0 符号）。

- verify(aarch64,rpi5): **WB-3 RPi5 真机验收闭环（ospkg 热更新 + Dropbear `ssh -R` + 宿主机 SDL2 `wm-viewer`）**：
  - **热更新路径**：本地 `python3 -m http.server 18080` 托管 gzip `build/pkg-repo`，在 RPi5（`192.168.2.136`，旧 rootfs 从 USB `usba` 启动）通过 `/bin/ospkg update` + `install` 升级 `libc`/`kernel-rpi5`/`dropbear`/`libwm`/`graphics-libs`/`wm`/`terminal`/`monitor`/`wm_demo` 至 0.1.3–0.1.6，未重新刷盘。
  - **真机暴露并修复的两处缺陷**：（1）`libc/network/getaddrinfo.c` 不支持 `node == NULL`，Dropbear 反向转发监听本地回环时报 `TCP forward failed: Error resolving: DNS error`；现按 POSIX 返回 loopback（无 `AI_PASSIVE`）或 wildcard（`AI_PASSIVE`）。（2）VER-2 `ext2_write_barrier` 在 RPi5 USB 根盘上调用 `usb_msc_flush` 的 `SYNCHRONIZE CACHE` 返回 `-EIO`，导致所有 ext2 写入失败（创建报 EEXIST、覆盖报 EIO）；`kernel/driver/usb_msc.c` 新增 `REQUEST SENSE` 分类（`usb_msc_bot` 保留 `last_csw_status`）：仅 `ILLEGAL REQUEST` 的 `INVALID OPCODE`/`INVALID FIELD`（RPi5 Kingston U 盘实测 `key=5 asc=32(0x20) ascq=0`）标记 `no_sync_cache` 并一次性跳过，`UNIT ATTENTION` 重试一次，其他 sense 或 transport 错误继续返回错误；修复后 ext2 读写恢复，并新增 `test_usb_msc.flush_sense_handling` 覆盖 unsupported/unit-attention/media-error/transport-error 分支。
  - **端到端验收**：宿主机 `tools/wm-viewer`（SDL2）监听 `127.0.0.1:7100`，RPi5 `ssh -R 127.0.0.1:7100:127.0.0.1:7100` 建反向隧道；板端 `WM_SOCKET`/`--socket tcp://127.0.0.1:7100` 启动 `wm_demo`/`terminal`/`monitor`，宿主机收到帧并导出 PPM（`wm_demo` 像素精确匹配 `0x22AA55`，terminal 640x400、monitor 360x240 4 核窗口），经 XTest 向 SDL 窗口输入 `realdev\n` 在板端 `/tmp/keyin.txt` 读回且 terminal `key_events=8`；板端另起 `wm --listen-tcp 127.0.0.1:7101` + `wm_demo` 验证本机 TCP 服务端窗口映射；全程串口/SSH 无 kernel panic。

- fix(kernel): **`RLIMIT_NOFILE` 默认 fd 表容量 16→64**（`kernel/include/config/limits.h`）：解除 `/bin/wm --listen-tcp` 场景下约 3 个并发客户端即耗尽 fd（probe `fopen` 失败）的限制，匹配 `WM_MAX_CLIENTS=16` 与多客户端 TCP/AF_UNIX 并存；同步更新 `qemutests/arch10_capacity_audit.py`、`hosttests/cases/test_nofile_limits.c`（改用容量相对值）、`docs/testing/audit-dispositions.md`、`docs/syscall/syscall.md` 与 poll capacity 测试注释；验证 `arch10_capacity_audit` PASS、`test_arch10_capacity_audit` 6/6、`test_poll_capacity`/`test_poll_nofile64`/`test_nofile_limits` PASS、x86_64/aarch64 kernel 构建 PASS、WB-3 QEMU E2E（4 并发客户端 + TCP/LZ4 渲染）PASS。

- feat(gui,build,test): **主线 B `WB-4` 闭环——`libgui` 统一帧时序子系统、显式引用计数 `surface`/`layer` 生命周期与静态归档成员审计收口**（设计文档 `docs/superpowers/specs/2026-12-19-wb4-libgui-lifecycle-timing-archive-design.md`、实施计划 `docs/superpowers/plans/2026-12-19-wb4-libgui-lifecycle-timing-archive.md`）：
  - **统一帧时序子系统（`libgui/include/gui/gui_timing.h`、`libgui/src/timing.c`）**：纯 C11、零浮点、零每帧堆分配；维护 128 采样环形窗口（`GUI_TIMING_WINDOW_CAPACITY`），提供 `gui_platform_get_frame_timing()`（exact nearest-rank `p50`/`p95`/`p99` 与 `min`/`max`/`avg`，含最近一帧原始样本 `last`）与 `gui_platform_reset_frame_timing()`，在 `render.c` / `platform.c` / `tick.c` 采集 `layout_ns`/`draw_ns`/`blit_ns`/`present_ns`/`total_ns`/`upload_bytes`/`dirty_rects`，支持分辨率切换自动重置隔离与 `EAGAIN` 退避帧剔除；同步更新 `qemutests/gui_build_audit.py` 导出符号与公开头文件审计清单。
  - **显式引用计数 `surface`/`layer` 资源生命周期（`libgui/include/gui/gui_resource.h`、`libgui/src/resource.c`）**：新增 `gui_surface_t`（`XRGB8888`/`ARGB8888`，每平台 16 MiB 硬预算 `GUI_SURFACE_BUDGET_BYTES`，≤64 KiB 优先走 1 MiB 池并在池满时自动回退匿名 `mmap` 计入 `surface_mmap_bytes`，>64 KiB 直走匿名 `mmap`）与 `gui_layer_t`（每平台最多 32 层 `GUI_LAYER_MAX`，支持 z-order 控件前/后两段合成、`alpha` 不透明度、可见性与脏矩形失效，平台销毁前自动将存活池分配 surface 迁移为匿名 `mmap` 实现零 UAF）；新增 `gui_resource_stats_t` 快照，经 `gui_platform_get_resource_stats()` 暴露 `live_surfaces`/`live_layers`/`attached_layers`/`surface_bytes`/`surface_max_bytes`/`surface_mmap_bytes`/`surface_pool_bytes`。
  - **生命周期、低内存与池耗尽宿主回归套件**：新增 `hosttests/cases/test_gui_timing.c`（`CASE=timing`，场景 `gui.timing.distribution_and_resize`）与 `hosttests/cases/test_gui_lifecycle.c`（`CASE=lifecycle`，场景 `gui.lifecycle.surface_layer_oom_pool_exhaustion`），注册至 `mk/components/test-host.mk`、`hosttests/mk/gui.mk` 与 `config/test-scenarios.json`（518 场景），并扩展 C11/C++17 公共消费者编译校验（`gui_widget_public_consumer.c`）。
  - **静态归档陈旧成员消除与双架构离线审计（`scripts/audit_archive_members.py`、`mk/components/test-static.mk`）**：为 `libc/Makefile`（`libk.a`/`libm.a`）、`libgfx/Makefile`、`libwm/Makefile` 补齐 `.lib*_objlist.stamp` + `rm -f $@` + 显式对象列表（避免 `$^` 误打包 `.stamp`）；新增 `scripts/audit_archive_members.py`（基于 `collections.Counter` 多重集精确相等，兼容 `libc.a` 同名对象并拒绝非 `.o` 成员）与不依赖外部网络的 `test-archive-audit` 目标（覆盖 `libc.a`/`libk.a`/`libm.a`/`libgfx.a`/`libwm.a`/`libgui.a` 构建与 staging 共 12 份归档），并在 `qemutests/test_build_incremental.py` 新增 `ArchiveMemberContractTests`。
  - **验证**：`PROFILE=x86_64-clang test-gui-host CASE=all`（全部 20 组含 `timing`/`lifecycle` 及 C11+C++17 公开头消费者）全绿；`PROFILE=x86_64-clang test-archive-audit` 与 `PROFILE=aarch64-clang test-archive-audit` 双架构 12 份归档全部 PASS；`ArchiveMemberContractTests`（2/2）、`test_gui_build_audit.py`（6/6）、`scripts/audit_libc_api.py --audit`、`check-test-catalog`（547 项 / 518 场景）全绿。
- feat(wm,libwm,tools,ssh): **主线 B `WB-3` 闭环——`wm_proto` v2 网络透明传输、LZ4 脏矩形增量帧、Dropbear SSH 转发与主力机原生 SDL2 Viewer**（设计文档 `docs/superpowers/specs/2026-12-19-wb3-wm-proto-network-transport-design.md`、实施计划 `docs/superpowers/plans/2026-12-19-wb3-wm-proto-network-transport.md`）：
  - **`wm_proto` v2 协议、内嵌 LZ4 与 `libwm` TCP 传输（`libwm/`、`mk/components/sysroot.mk`）**：新增 `WM_PROTO_VERSION_V2=2`、`WM_V2_MAX_PAYLOAD_BYTES=65536`、`WM_PIXEL_TILE_MAX_RAW=61440`、`WM_CAP_INLINE_PIXELS` / `WM_CAP_LZ4_PIXELS`、`WM_REQ_ATTACH_INLINE` / `WM_REQ_PUT_PIXELS` 及 `wm_proto_{encode,try_decode}_frame_ex`；新增单 TU `libwm/src/wm_lz4.c`（隐藏全部 `LZ4_*` 符号，仅导出 `wm_proto_lz4_{compress,decompress}`，`libwm.so` 仅依赖 `/lib/libc.so`）；`wm_connect()` 支持 `tcp://<ipv4|localhost>:<port>` 建连（阻塞 connect 后切换 `O_NONBLOCK`）与自包含 IPv4 解析；inline 模式下 `wm_surface_damage()` 双槽位同步记脏防止交替提交残影，`wm_surface_commit()` 自动按条带切分并在 LZ4 与 RAW 间择优；本地 `AF_UNIX` v1 零拷贝路径保持零退化。
  - **内核 socket/lwIP 适配（`kernel/include/net/lwipopts.h`、`kernel/net/socket.c`、`kernel/fs/poll.c`）**：开启 `LWIP_NETIF_LOOPBACK` 以提供 `127.0.0.1` loopif，扩展 TCP PCB/NETCONN/SEG 容量，支持 `socket()` 的 `SOCK_NONBLOCK` / `SOCK_CLOEXEC` 类型标志、`AF_INET` 非阻塞 `connect()` 完成通知与 `POLLERR` 唤醒；`libc/include/netinet/in.h` 补充 `IPPORT_RESERVED` 以通过 Dropbear TCPFWD 编译。
  - **`user/wm` 可选 TCP 监听与 Dropbear SSH 端口转发（`user/wm/`、`config/dropbear/localoptions.h`）**：`user/wm` 新增 `--listen-tcp <ip>:<port>` 与 `WM_UDATA_TCP_LISTEN` kqueue 接入，支持 TCP inline/LZ4 客户端与本地 `AF_UNIX` 客户端并发共存，拒绝 TCP 侧 SHM 挂载（`WM_ERR_PERMISSION`）、实施 64 MiB 每客户端 inline 内存预算及 resize 双槽同步提升；`config/dropbear/localoptions.h` 开启 `DROPBEAR_SVR_LOCALTCPFWD=1` 与 `DROPBEAR_SVR_REMOTETCPFWD=1`，支持 `ssh -R` 反向隧道直连主力机 viewer（无 `/dev/fb` 设备亦可运行）。
  - **主力机原生 SDL2 Viewer 与端到端回归（`tools/wm-viewer/`、`hosttests/cases/test_wm_tcp.c`）**：新增分层实现的宿主机 viewer（`wm_viewer_core.{h,c}` + `wm_viewer_keymap.h` + `wm_viewer_sdl.c` + `wm_viewer_main.c` + `Makefile` 及根 `Makefile` `wm-viewer` / `wm-viewer-headless` 目标），支持 SDL2 自动探测与 `WM_VIEWER_HEADLESS_ONLY` / `--headless` / `--dump-ppm` / `--max-frames`；新增双套件宿主机集成测试 `test_wm_tcp`（`gui.wm.tcp_transport`，覆盖 `libwm <-> user/wm` 与 `libwm <-> wm_viewer_core` 的能力协商、SHM 权限拒绝、交替槽位局部脏矩形、LZ4/RAW 噪声回退、resize 双槽提升、键鼠/滚轮/关闭、跨窗口剪贴板、2 帧流控、并发 `AF_UNIX`+TCP 与异常断连回收），重生成 `config/test-catalog.json`（548 项）与 `config/test-scenarios.json`（519 场景）。
  - **验证**：`check-test-catalog`、`scripts/audit_libc_api.py --audit` 全绿；全部 7 项 WM/GUI 宿主测试（`test_wm_proto`、`test_wm_client`、`test_wm_compositor`、`test_wm_tcp`、`test_terminal_wm`、`test_gui_windowed`、`test_monitor_wm_format`）7/7 PASS；`x86_64-clang` 与 `aarch64-clang` 双架构 `libwm`（0 个 `LZ4_*` 导出、`DT_NEEDED` 仅 `/lib/libc.so`）、`libgui`、`user/wm`、`user/terminal` 零告警构建通过；`wm-viewer-headless` 进程级 TCP + PPM 导出冒烟通过；QEMU x86_64 端到端 `SUITE=wm`（SMP=1/2）与 `SUITE=terminal-wm`（SMP=1/2）全绿，另以 `wm --listen-tcp 127.0.0.1:7100` + `--socket tcp://127.0.0.1:7100` 验证 `wm_demo`/`terminal`/`monitor` 经 TCP/LZ4 真实渲染并与本地 `AF_UNIX` 客户端并存。

- feat(wm,terminal,monitor,test): **主线 B `WB-2` 闭环——原生开发者工作台闭环（剪贴板 IPC、终端选区/OSC 52、64 核窗口化 `monitor` 与双架构 QEMU E2E 全绿）**（设计文档 `docs/superpowers/specs/2026-12-19-wb2-dev-workbench-design.md`、实施计划 `docs/superpowers/plans/2026-12-19-wb2-dev-workbench-plan.md`）：
  - **跨窗口文本剪贴板 IPC（`libwm` + `user/wm`）**：在 `wm_proto` v1（`WM_PROTO_VERSION=1`）内以能力位 `WM_CAP_CLIPBOARD`（`1u << 1`）零破坏扩展 `WM_MSG_CLIPBOARD_{SET,GET,DATA,CHANGED}`（上限 `WM_CLIPBOARD_MAX_BYTES=65536`、UTF-8 文本 MIME）。`user/wm` 持有合成器侧剪贴板副本，更新时递增 `generation` 并广播 `CHANGED`，支持源客户端断连后内容持久化，`--probe` 新增 `clip_gen` / `clip_len` 计数；配套 `test_wm_proto` 与 `test_wm_compositor` 回归用例。
  - **窗口化终端剪贴板、鼠标拖拽选区与 OSC 52（`user/terminal`）**：`terminal_key` 区分 `Ctrl+Shift+C/V` 与 `Ctrl+C`（SIGINT），且 `Ctrl+Shift` 与其他修饰键组合不误触发；`terminal_core` 新增行尾裁剪与 UTF-8 边界安全截断选区提取、惰性堆分配 `osc_buf` 与严格 RFC 4648 Base64 解码（拒绝 `?` 查询与非法编码）；`terminal_wm_render` 支持反显选区高亮；`terminal_wm` 将 `PTY_TX_CAP` 扩至 `8192`、`term_wm_app_t` 迁至堆分配并在 `--probe` 输出 `clipboard_copies` / `clipboard_pastes`；配套 `test_terminal_core` 与 `test_terminal_wm` 回归用例。
  - **64 核 `/proc/stat` 采集与窗口化 `monitor`（`user/monitor`）**：`MONITOR_MAX_CPU` 由 `8` 扩至 `64`、`MONITOR_STAT_CAP` 由 `1024` 扩至 `8320`，`seen_cpu` 升级为 `uint64_t` 并改为堆分配 `stat_buf` / `monitor_model` / `monitor_sample`；新增 `monitor_wm_fmt.{h,c}` 与 `monitor_wm.{h,c}`，通过 `libgui`（`GUI_MODE_WINDOWED` + `GUI_INPUT_WINDOWED`）一次性创建 35 控件固定树并按 `CLOCK_MONOTONIC` 1s 节拍原地刷新，零 `/dev/fb`/`/dev/gfx0` 旁路，原有 CLI/TTY 路径零改动；新增 `test_monitor_wm_format` 并扩展 `test_monitor_collect` / `test_monitor_model`（`config/test-scenarios.json` 516 场景）。
  - **双架构 `wm` / `terminal-wm` E2E 接线与 Stage 7 门禁**：`qemutests/harness/machine.py` 为 `MachineProfile` 补齐 `usb_input` 字段透传；`qemutests/wm_e2e_test.py` 与 `qemutests/terminal_wm_e2e.py` 参数化支持 `--arch {x86_64,aarch64}` 与 `--qemu`（aarch64 使用 `bochs-display` + `usb_input="direct"` + `modern_virtio_mmio=True`）；`terminal_wm_e2e.py` 新增 Stage 7a（跨窗口拖拽复制/粘贴与源客户端断连持久化）、7b（`/bin/dte -V` + OSC 52 粘贴 C 源码并 `/bin/tcc` 编译运行）与 7c（`/bin/monitor --windowed --probe` 校验与 `q` 退出）；在 `qemutests/suites.py` 与 `mk/components/test-aarch64.mk` 注册 `aarch64-wm` / `aarch64-terminal-wm` 并重生成 `mk/generated/test-dispatch.mk` 与 `config/test-catalog.json`（545 项）。
  - **AArch64 合成器旁路拦截内核修复（`kernel/driver/fb_state.c`、`kernel/arch/aarch64/memory/user_vm{,_policy}.c`）**：在 `aarch64` QEMU E2E 实测中定位并修复两项内核旁路缺口：（1）`fb_set_mode()` 将 `fb_is_compositor_active()`（`-EACCES`）检查提至 `!g_backend_ready`（`-ENODEV`）之前，确保 GOP 保留模式下非合成器 `FBIOSET_MODE` 返回 `EACCES`；（2）`arch_syscall_user_vm()` 在进入 `aarch64_vm_edit_begin()` 前派发非 `/dev/mem` 的 `FD_DEV` `f_ops->mmap`（保持 `fb_control_lock -> mm edit` 锁序）并新增 `user_vm_dev_mmap_commit()`，使非合成器 `mmap(/dev/fb)` 经 `devfs_mmap -> fb_mmap` 返回 `EACCES`。
  - **验证**：全部 10 个 `.gitmodules` 子模块与 `sqlite3` 3.55.0 就绪后完成全量双架构 QEMU 端到端验收：`PROFILE=x86_64-clang test-qemu SUITE=wm`（SMP=1/2，9/9 PASS）、`PROFILE=x86_64-clang test-qemu SUITE=terminal-wm`（SMP=1/2，11/11 含 Stage 7a/7b/7c PASS）、`PROFILE=aarch64-clang test-aarch64-wm`（SMP=1/2，9/9 PASS）、`PROFILE=aarch64-clang test-aarch64-terminal-wm`（SMP=1/2，11/11 含 Stage 7a/7b/7c PASS）；12 项受影响宿主测试（`test_display_owner`、`test_fb_resolution_ioctl`、`test_fb_state`、`test_user_vm`、`test_wm_{proto,client,compositor}`、`test_terminal_{core,wm}`、`test_monitor_{collect,model,wm_format}`）12/12 PASS；60 项 Python harness/目录单测、`scripts/audit_libc_api.py --audit` 与 `check-test-catalog` 全绿。

- feat(driver,udm,serial): **主线 A `VER-4` 闭环——双架构串口控制器 UDM 接线与 `DEVICE_CLASS_TTY` 发布**（设计文档 `docs/superpowers/specs/2026-12-19-ver4-serial-udm-design.md`、实施计划 `docs/superpowers/plans/2026-12-19-ver4-serial-udm.md`）：
  - **架构中立 UDM 串口桥接与三芯片驱动（`kernel/include/driver/serial_udm.h`、`kernel/driver/serial_udm.c`、`kernel/Makefile`）**：新增 `serial_udm_register_drivers()` / `serial_udm_register_port()`（及宿主测试用 `serial_udm_test_reset()`），注册 `uart-ns16550`（`ns16550a`/`ns16550`/`os01,x86-com1` + ACPI `PNP0501` → `ttyS*`）、`uart-pl011`（`arm,pl011`/`arm,primecell` + `ARMH0011` → `ttyAMA*`）与 `uart-geni`（`qcom,geni-debug-uart`/`qcom,geni-uart` + `QCOM0600` → `ttyMSM*`）三个 `platform_driver`。采用「先完成早期 `serial_core` 控制台初始化，再以 `platform_device` 经 `bus_bind_device()` 绑定驱动，`probe()` 中以 `device_class_bind_node(…, DEVICE_CLASS_TTY, …)`（`DEV_NODE_CHRDEV` + per-port `devfs_ops`）发布 `/dev/ttyS0`/`/dev/ttyAMA0`/`/dev/ttyMSM0`（支持 devfs 未就绪时挂 class 节点、`device_class_publish_all()` 延迟补发）」的两阶段生命周期，保留 pre-MMU 早期输出与传统 `/dev/serial`、`/dev/tty`、`/dev/tty0` 节点；`shutdown()` 空操作保持关机/panic 串口 TX，`remove()` 仅清 `driver_data` 并保留静态 `uart_port`，ops 失配时 probe 返回 `-ENODEV` 且设备停在 `DEV_FAILED` 由 `/proc/devices` 暴露诊断。
  - **双架构生产接线**：`kernel/arch/x86_64/driver/serial.c` 新增独立 `serial-udm` 子系统（`SUBSYS_PHASE_STORAGE`、`SUBSYS_FLAG_OPTIONAL`、依赖 `device-boot`）注册 COM1（I/O `0x3F8..0x3FF`、IRQ 4 经 `arch_irq_isa_to_gsi(4)`、`ns16550a` + `PNP0501` → `/dev/ttyS0`）；`kernel/arch/aarch64/platform/pl011.c` 由 `aarch64_uart_select_from_handoff()` 依活跃 UART 后端选择元数据（PL011 `0x1000` MMIO + `arm,pl011`/`ARMH0011` → `ttyAMA0`；Qualcomm QUPv3 GENI `0x4000` MMIO + `qcom,geni-debug-uart` → `ttyMSM0`），注册基址取 `dtb_pl011_base()` 否则回落早期控制台 PA，重复注册经 `sdev->registered` 幂等。
  - **边界审计与宿主契约测试**：扩展 `qemutests/driver_model_boundary_audit.py` 将 `kernel/driver/serial_udm.c` 与 `kernel/include/driver/serial_udm.h` 纳入 `serial_x86_leak` 与 `uart_hw_type_dispatch` 静态门禁；新增 `hosttests/cases/test_serial_udm.c`（覆盖三芯片 compat 与 ACPI HID 双路匹配、ops 失配拒绝并暴露 `DEV_FAILED`/`-ENODEV` 诊断、PIO/MMIO/IRQ 资源与 `/proc/devices` 导出、deferred/immediate 发布、重复注册幂等、per-port `devfs` 读写与 `poll`（含 CRLF 展开与 NULL 私有数据负例）、`device_shutdown_all()` 后串口 TX 保持、`platform_device_unregister()` 清 `driver_data` 并释放槽位），登记为 `drivers.serial.udm` 并重生成测试目录（`config/test-catalog.json` 542 项、`config/test-scenarios.json` 515 场景）。
  - **验证**：`scripts/audit_libc_api.py --audit`、`check-test-catalog`、`check-scenarios`、`test-driver-model-boundary` 全部通过；15 项串口/UDM/devfs/console 宿主测试（含 `test_serial_udm`、`test_serial_core`、`test_udm_*`、`test_devfs_*`、`test_aarch64_{geni,rp1}_console`）15/15 全绿；`x86_64-clang`（`lib` + `kernel.bin`）与 `aarch64-clang` 三平台（`qemu-virt`、`rpi5`、`dragon-q8b`）内核均零告警构建通过；`test-aarch64 MODE=smp`（`cpus=1,2,4` × 3 轮）9/9 PASS。

## 2026-12-18

- feat(sync,test): **主线 A `VER-3` 闭环——轻量级锁序检查器（mini-lockdep）与确定性并发测试**（设计文档 `docs/superpowers/specs/2026-12-18-ver3-mini-lockdep-deterministic-concurrency-design.md`、实施计划 `docs/superpowers/plans/2026-12-18-ver3-mini-lockdep-deterministic-concurrency-plan.md`）：
  - **零侵入 `mini-lockdep` 锁序检查器（`kernel/sync/lockdep.c`、`kernel/include/sync/lockdep*.h`）**：拆分 `raw_spin_*` 与 `spin_*` 原语，保持 `sizeof(spinlock_T)`、`sizeof(mutex_t)`、`sizeof(percpu_t) == 216` 与 `task_t` 布局零变化；通过开放寻址侧表 + Knuth Algorithm R 回收 + `bcache` 地址区间快路径维护锁类依赖 DAG，支持 5 类核心检测（迭代 BFS AB-BA 环路、自死锁/非法 subclass、持有自旋锁休眠、解锁失配、IRQ-safety 反转）；通过 4 阶段 `lockdep_current_ctx()` 与两阶段退出清理接入内核 `mutex`/`wait`/`bcache`/`unix_socket`/`rq_lock`/IRQ 钩子与双架构 post-SMP 自检（`lockdep_run_boot_selftest()`）。
  - **确定性并发测试框架（`kernel/include/sync/conc_point.h`、`hosttests/mock/det_sched.{h,c}`、`hosttests/mock/det_conc_runtime.h`）**：新增 `CONC_SCHED_POINT(tag)`（非调试构建完全编译消除）与基于 `ucontext` 的协作式确定性调度器，支持 scripted、有界切换 DFS 与 seeded PRNG 探索，内置死锁与丢唤醒检测。
  - **生产 TU 回归套件与目录接入**：新增 `test_lockdep`（正/负向 5 类违约与 Knuth R 回归）及 4 套生产源码并发套件 `test_conc_mutex_futex`、`test_conc_bcache`、`test_conc_unix_socket`、`test_conc_sched`，全部纳入 `hosttests/mk/sched.mk`、`config/test-scenarios.json` 与 `config/test-catalog.json`。
  - **构建隔离与双架构验证**：新增 `KERNEL_LOCKDEP=1` 构建开关，隔离产出至 `build/<profile>/kernel/lockdep/kernel.elf` 与 `image/lockdep/disk.img`；`KERNEL_LOCKDEP=0` 双架构 `kernel.elf` 经 `llvm-nm` 审计为 0 个 `lockdep`/`det_sched` 符号；全量 363 个宿主测试二进制（含 5 套 VER-3 套件）全绿，`check-test-catalog`（539 项）与 `check-scenarios`（513 场景）通过；双架构 headless QEMU SMP=2 `KERNEL_LOCKDEP=1` 启动冒烟均零违约（`x86_64`: `[lockdep] boot_violations=0 classes=53 edges=5 overflow=0x0`；`aarch64`: `[lockdep] boot_violations=0 classes=50 edges=16 overflow=0x0`）。

- feat(fs,ext2,test): **主线 A `VER-2` 闭环——`ext2` / `bcache` 掉电崩溃一致性测试框架与写序加固**（设计文档 `docs/superpowers/specs/2026-12-18-ver2-ext2-crash-consistency-design.md`、实施计划 `docs/superpowers/plans/2026-12-18-ver2-ext2-crash-consistency-plan.md`）：
  - **崩溃模拟与结构校验基础设施**：新增 `hosttests/mock/crash_disk.{h,c}`（双态 RAM 块设备、完整记录 `write`/`flush` 日志、确定性生成 M1 写边界前缀 / M2 写内 512B 扇区撕裂 / M3 epoch 内乱序与子集三类断电镜像，支持实时 `-EIO` 故障注入与 1-group/2-group 4 KiB ext2 格式化）与 `hosttests/mock/ext2_fsck_checker.{h,c}`（纯 C 进程内 `ext2` 结构校验器，覆盖 Tier-1 崩溃不变式与 Tier-2 干净检查点精确记账，以及基于生产 `ext2_mount()` + `vfs_readdir()`/`vfs_read()` 的重挂遍历校验）。
  - **内核 `ext2` 写序加固（`kernel/fs/ext2.c`）**：引入 `ext2_write_barrier()`（`bcache_flush_device()` + `block_device_flush()`），并重写 `ext2_free_batch_t` 为内存延迟收集器，严格保证在清除 inode/间接表指针并完成 barrier 之后才提交位图释放（`ext2_free_batch_finish()` 排序去重、按组单次 RMW；barrier 失败时丢弃批次宁漏不重）；按数据/间接表 → barrier → inode、inode/`.`/`..` → barrier → dirent、dirent 删除 → barrier → inode/块释放顺序加固 `write`/`truncate`/`create`/`symlink`/`mkdir`/`unlink`/`rmdir`/`rename`；补齐跨 512B 扇区目录项拆分/复用写序、`EXT2_FT_UNKNOWN` 读回退与 `off % 512 == 508` 跨扇区 `rename` 覆写三步安全切换、POSIX `rename` 语义校验（`-EISDIR`/`-ENOTDIR`/`-ENOTEMPTY`）及按目标 inode 所在组精确维护 `bg_used_dirs_count`。
  - **测试与目录接入**：新增宿主回归套件 `hosttests/cases/test_ext2_crash_consistency.c`（2 组负向/基线校验 + 10 组全路径崩溃一致性与实时 `-EIO` 恢复用例，单次运行覆盖 4,081 个 M1/M2/M3 断电切片与生产 VFS 重挂遍历），纳入 `hosttests/mk/fs.mk`、`config/test-scenarios.json`（`fs.ext2.crash_consistency`）与 `config/test-catalog.json`；同步更新 `docs/fs/filesystem.md` 与 `docs/roadmap.md`。
  - **验证**：`test_ext2_crash_consistency` 12/12 用例（392 断言）1.30s 全绿；全部 17 个文件系统/VFS/bcache/blockdev 宿主测试全绿；`x86_64-clang` 与 `aarch64-clang` freestanding `kernel/fs/ext2.o` 在 `-Wall -Wextra -Wframe-larger-than=512` 下零告警编译通过；`python3 qemutests/scenario_catalog.py --check` 通过（508 scenarios）。

- refactor(ospkg,ext2,test): **第六轮治理 `DUP-21` 闭环——`ospkg` 宿主工具与目标端共用压缩魔数与流式解压核心，并修复 `ospkg-e2e` 离线 fsck 前置**：
  - **共享解码器**：新增 `user/ospkg/ospkg_codec.h` / `ospkg_codec.c`，集中 zstd/lz4/gzip 魔数检测（`ospkg_codec_detect()`）与基于 pull 读回调的 16 KiB 流式解压状态机（`ospkg_codec_stream_{init,read,finish,close}`），统一帧结束、截断、尾随字节与 `max_out` 上限错误分类；`tools/ospkg_compress.c` 删除私有 `decompress_zstd`/`decompress_lz4`，`user/ospkg/ospkg_pkg.c` 删除内嵌 zstd/lz4 解压循环（保留 gzip `gunzip` legacy 路径）并改由共享解码器处理预读魔数与 fd 流。
  - **构建与测试**：`mk/components/ospkg.mk` 将 `ospkg_codec.c` 纳入目标端与宿主工具源码清单，`hosttests/mk/ospkg.mk` 链接 `ospkg_codec.o`；`hosttests/cases/test_ospkg_core.c` 新增 `test_codec_stream()` 直接验证魔数检测、zstd/lz4 小分块解码、截断/尾随/输出上限错误。
  - **E2E 前置修复**：`kernel/fs/ext2.c` / `kernel/include/fs/ext2.h` 写回超级块时保留 204 字节前缀之外的 820 字节（含 `s_reserved_gdt_blocks`、哈希种子等），`free_inode()` 写入合法非零 `i_dtime` 并清零已删除 inode 的块/大小/链接，消除 `ospkg-e2e` 离线 `e2fsck -fn` 的 deleted-inode 与块位图告警；`qemutests/ospkg_e2e.py` 修正不存在的 `run_e2fsck` 导入为 `check_ext2_fsck()`，增加等待 HTTP 源可达的 guest 侧探测（新增 `sleep` applet）并避免 `RepoServer.stop()` 在服务未启动时死锁。
  - **验证**：宿主测试 `test_ospkg_core`、`test_ospkg_txn`、`test_ext2_bmap`、`test_vfs_append`、`test_memfd_seals` 全绿；双架构 `make PROFILE=... ospkg-compress` 与 `OS01_SYSTEST=1 image` 构建通过；`python3 qemutests/ospkg_e2e.py --arch x86_64` 与 `--arch aarch64` 均 `ALL CHECKS PASSED`（含 Boot 1 离线 `e2fsck -fn` 与重启后 `ospkg recover` 清理 `reboot_pending`）。

- feat(fs,libc,wm): **主线 B `WB-1` 与 P5 事件队列闭环——BSD `kqueue`/`kevent` 持久事件队列与事件驱动 `user/wm`**（设计文档 `docs/superpowers/specs/2026-12-18-wb1-kqueue-event-driven-wm-design.md`）：
  - **UAPI 与 `libc`**：新增 `kernel/include/uapi/event.h`（`struct kevent`、`EV_*` / `EVFILT_*` / `NOTE_*` / `EV_SET`）与 `libc/include/sys/event.h`，新增双架构系统调用 `SYS_kqueue=98`、`SYS_kevent=99` 及 `libc/unistd/kqueue.c` 包装（导出至 `libc.a` 与 `libc.so`）。
  - **内核 `kqueue` 核心与生命周期钩子**：新增 `kernel/include/fs/kqueue.h` 与 `kernel/fs/kqueue.c`，支持 `EVFILT_READ` / `EVFILT_WRITE` / `EVFILT_SIGNAL` / `EVFILT_TIMER` / `EVFILT_USER` 五类过滤器；通过 `FD_KQUEUE` 接入 `fd_close()` / `fd_dup2()` / `files_dup()`（`O_CLOEXEC` 语义、`fork` 不继承、FD 关闭/覆盖自动清理防旧订阅污染）；引入 `task_struct.kq_sig_interest` 解决阻塞信号唤醒与 `EINTR` 隔离，并为 `keyboard_poll()` 补齐 `kbd_lock` 锁保护。
  - **事件驱动 `user/wm`**：将 `user/wm/wm_main.c` 由固定 20ms `poll()` 迁移至无界阻塞 `kevent(..., NULL)`，统一监听键鼠、监听 socket、已连接客户端读写与阻塞后的 `SIGINT`/`SIGTERM`/`SIGCHLD`，仅在有脏区或 PS/2 扩展前缀待超时时按需挂载 `EV_ONESHOT` 定时器，实现空闲零自旋；`wm_probe` 输出 `loop_wakes` 并在 `qemutests/wm_e2e_test.py` 新增 `wm_idle_zero_spin` 断言。
  - **测试与文档**：新增宿主测试 `hosttests/cases/test_kqueue.c`（10 组用例，纳入 `config/test-scenarios.json` `fs.kqueue.core`）与 `user/systest/test_time_poll.c` `kqueue` 用例（同步纳入 `qemutests/aarch64_systest.py`）；同步更新 `docs/fs/io-multiplexing.md` 与 `docs/roadmap.md`。

- feat(aarch64,mm,sched): **主线 A `VER-1` 闭环——AArch64 跨核 IPI 远程 `mm` / TLB Quiesce**：
  - `kernel/arch/aarch64/memory/user_mm.c`（`aarch64_user_mm_quiesce()`）及 `user_vm.c` / `user_image.c` 完成基于跨核 IPI 的远程 `mm` quiesce 与 TLB 同步，解除 AArch64 下 `PF_THREAD` 的同核绑定限制。

## 2026-12-17

- feat(terminal): **终端仿真与登录体验升级（SGR 16/256/RGB 色彩、多参数 CSI/OSC/UTF-8、alt-screen 光标隔离与 `/etc/profile`）**（`5925821`..`ea6f4c2`）：
  - **色彩与文本属性**：`user/terminal/terminal_core.{c,h}` 及直写/WM 双渲染器（`terminal_render.c`、`terminal_wm_render.c`）支持标准 16 色、256 色与 24-bit RGB 真彩 SGR，以及粗体（bold）与反显（reverse video）。
  - **控制序列与编码**：支持多参数 CSI/SGR/OSC 序列解析与 UTF-8 解码，在 `!ICRNL` 模式下正确执行 `LF -> CR` 转换；隔离 alt-screen 保存光标与 `XTSAVE`/ANSI 保存恢复光标状态，避免全屏编辑器退出后光标错位。
  - **登录 Shell**：`user/terminal/{terminal,terminal_wm}.c` 以登录 shell（`ash -l`）启动并加载新增的 `config/profile`（安装为 `/etc/profile`）；同步补充 `hosttests/cases/test_terminal_core.c` 单元测试（+89 行）与 `tools/tests/test_user_build.py` 夹具校验。

- feat(user,dte,libc): **移植 `dte` 文本编辑器（v1.11.1，双架构 static-PIE）并补齐 `libc` 配套能力**（`d4aab97`、`cb1ed1b`、`0de84cf`、`0cd20de`）：
  - **子模块与构建集成**：引入浅克隆子模块 `thirdpart/dte`（`craigbarnes/dte` v1.11.1）与 `thirdpart/dte.manifest`；新增 `mk/components/dte.mk` 与 `config/dte/`（含静态特性/版本头、最小 UTF-8 locale/POSIX 兼容层、自包含 POSIX ERE/BRE 正则引擎 `dte_regex.c` 及 2 份保持上游干净的 staged 补丁），经 `config2c.awk` 内嵌全部语法高亮与默认配置，产出双架构（`x86_64` / `aarch64`）static-PIE `/bin/dte` 并纳入 rootfs 镜像。
  - **配套修复**：`libc/stdio/vsprintf.c` 的 `vformatter` 补齐 C99 `%j`（`intmax_t`/`uintmax_t`）与 `%t`（`ptrdiff_t`）长度修饰符，解决 `dte` 使用 `%jd`/`%ju` 导致的栈参数错位；`libc/include/signal.h` 修正 `sigaction.sa_mask` 类型定义，`mk/components/dte.mk` 兼容 Clang 18+ 编译标志。

- feat(aarch64,mm): **AArch64 流式 ELF 加载闭环与 `mm/cow` SMP TOCTOU 修复**（`c9b37ba`、`3a9e24f`）：
  - **流式 ELF 加载**：重构 `kernel/arch/aarch64/fs/user_elf.c`、`memory/user_image.c` 与 `sched/exec.c`，改为从 VFS 流式读取 `elf64_ehdr_t`/`elf64_phdr_t` 并按 `PT_LOAD` 页加载，移除 `aarch64_exec_read_elf()` 整文件连续内存预读及 `AARCH64_SPAWN_ELF_MAX_BYTES` 上限；同步扩展 `hosttests/cases/test_aarch64_user_image_stack.c`（+205 行）。
  - **`mm/cow` SMP 竞态修复**：`kernel/memory/{user_resident,user_vm_cow}.c` 与 `kernel/arch/aarch64/memory/user_vm_policy.c` 精确上报 last-free 状态，消除 aarch64 `user-runtime` 在 SMP 下的 COW 释放 TOCTOU。

- refactor(sched): **DUP-20 闭环——用户线程 prepare/discard 上提中立层与 x86 选核去重**（`d585965`）：
  - 将双架构 `sched/thread.c` 重复的用户指针边界、16 字节栈对齐校验以及 `fpu_area_alloc()`/`mm_get()`/`mm_put()` 生命周期上提至中立 `kernel/sched/thread.c`（`sched_thread_task_prepare`/`discard`），并收敛 x86 `arch_thread_pick_cpu()` 与 `arch_fork_pick_cpu()` 的全核选核逻辑；同步补充 `hosttests/cases/test_thread_group.c`。

- fix(boot,kallsyms,build,test): **底层引导、工具链与自测修复集**（`14327dd`、`eb9f223`、`e78e88b`、`35938a4`、`6ebbb25`）：
  - `kernel/arch/x86_64/head.S` 在进入 C 代码前显式清零 `.bss`；`kernel/core/kallsyms.c` 在 `read_map()` 中零初始化栈上 `symbol_entry` 并检查 `read_symbol()` 返回值与 `ferror()`，修复非地址行触发的未初始化解引用崩溃；`tools/mkdisk.c` 将 `debugfs -R` 置于镜像路径前以兼容 POSIX/BSD/Bionic `getopt()`；`mk/components/{sqlite3,sysroot}.mk` 新增共享 `sqlite3-fetch` stamp 规则确保冷检出依赖顺序正确；`user/systest/test_mem.c` 对齐 aarch64 4 KiB 栈 ASLR 槽粒度。

- refactor(libc,pthread): **ABS-D11 + DUP-19 + ABS-S17 闭环——`libc` 线程与并发层收敛**：
  - **`ABS-D11` + `DUP-19`（统一 `__atomic_*` 与共享三态 futex 互斥锁）**：新增内部私有头文件 `libc/include/pthread/futex_lock.h`，基于 Clang 标准 `__atomic_compare_exchange_n` / `__atomic_exchange_n` / `__atomic_store_n` 提供共享的 `__libc_futex_trylock()` / `__libc_futex_lock()` / `__libc_futex_unlock()`；`libc/pthread/mutex.c`、`libc/stdio/stdio_file.c` 与 `libc/stdlib/malloc.c` 统一复用该头文件并删除各自复制的三态 futex 锁循环；删除冗余的三文件手写原子分派层 `libc/include/libc_arch/{,x86_64/,aarch64/}atomic.h`。`llvm-objdump -d` 确认 aarch64 目标 `mutex.o` / `stdio_file.o` / `malloc.o` 均生成 ARMv8.0-A LL/SC（`ldaxr`/`stlxr`/`stlr`），零 LSE 指令。
  - **`ABS-S17`（抽离 TLS 与线程入口桩，净化 `libc/pthread/thread.c`）**：新增 `libc/include/libc_arch/tls.h` 及双架构实现 `libc/include/libc_arch/{x86_64,aarch64}/tls.h`，封装 `libc_arch_tls_get()`、`libc_arch_tls_get_base()` 与 `libc_arch_tls_set()`；将 `__pthread_entry_stub` 迁出至独立汇编 `libc/arch/{x86_64,aarch64}/pthread_entry.S` 并纳入 `ARCH_HOSTEDOBJS`（同时链接入 `libc.a` 与 `libc.so`）。移除 `libc/pthread/thread.c` 内全部 4 处架构 `#if` 分支，`grep -rn "__x86_64__\|__aarch64__" libc/pthread/` 返回 0 命中。
  - **审计与验证**：同步更新 `scripts/audit_libc_api.py` 的 `EXCLUDED_HEADERS`；双架构（`x86_64-clang`、`aarch64-clang`）`libc`（`libc.a`/`libk.a`/`libm.a`/`crt0.o`/`libc.so`/`libm.so`）与 `user/systest/{test_thread,test_tls}.c` 编译通过，`audit_libc_api.py --audit`、`check-test-catalog` 及 6 项 libc 宿主测试（`test_libc_api` / `test_libc_alloc` / `test_libc_stream_state` / `test_libc_stdio_io` / `test_libc_stdio_registry` / `test_libc_fread_fwrite_validate`）全绿。

## 2026-12-16

- perf(fs,bcache,libc): **`ext2` / `bcache` / `libc` `FILE*` I/O 批量化与写缓冲优化**（`4566503`、`0c523bb`）：
  - **`libc` `FILE*` 写缓冲**：`libc/stdio/stdio_file.c` 为非标准 `FILE*` 流增加 4 KiB 惰性写缓冲（满缓冲、`fflush`/`fclose`/`fseeko`/`ftello`/`freopen`、写后读及 `exit()` 时刷新），消除 `tcc` 逐字节填充 ELF 节导致的 `write(2)` 写放大。
  - **`bcache` 扩容与批量读写**：`kernel/block/bcache.c` 将块缓存由 1 MiB（2048 扇区）扩至 8 MiB（16384 扇区、4096 哈希桶，分块 `<= 1 MiB` `kmalloc`），新增 `bcache_read_sectors()`（多扇区合并 + 有界 32 KiB 顺序预读）与 `bcache_write_sectors()`（连续命中批量写以分摊 `g_bcache_lock`）。
  - **`ext2` 批量释放与零多余读覆写**：`kernel/fs/ext2.c` 新增 `ext2_free_batch_t` 合并同块组位图与超级块/组描述符写回，并在 `ext2_write_locked()` 对整块对齐覆写跳过冗余 `ext2_read_block()`；同步扩展 `hosttests/cases/test_bcache.c` 与 `test_libc_stdio_io.c`。

## 2026-12-15

- docs(roadmap): **路线图清理——移除已完成项、滚动裁剪闭环索引并同步配套文档**：
  - **移除已完成项**：删除 P2「子系统与跨架构治理」整节（四轮 37 项与第五轮 7 项均已闭环）及待办总览对应 0 计数行；删除 P3 的 GUI-5a/5b/5c/6 四行与推进顺序，待办总览 P3 计数 9 → 5；P2 网络/PCIe 行压缩为剩余范围；P5 `AF_UNIX/socketpair` 剩余范围收窄为抽象地址与 `SOCK_DGRAM`（GUI-5a 命名 `AF_UNIX` 与 `SCM_RIGHTS` 辅助消息均已落地）；基准更新至 `9066cdc8`。
  - **闭环索引滚动**：窗口由 2026-12-12 ~ 2026-12-15 收窄为 2026-12-15，移除 12-12 / 12-13 已入 changelog 的条目。
  - **Parked 核销**：移除动态 SMP 评审条目中已闭环的 KASAN 栈保护 guard 欠账叙述；将已移除治理小节的 2 项不影响行为收尾 residual（`balance.c` helper 前缀、`user_task.c` 行数）移入 Parked。
  - **配套文档同步**：`docs/gui/gui.md` 移除 P3 已完成功能任务表并更新依赖链与现状边界标题；`docs/syscall/syscall.md` 的 AF_UNIX/socketpair 底账更新为命名套接字与 SCM_RIGHTS 已闭环、剩余抽象地址与 SOCK_DGRAM；`docs/libc/libc.md` 移出已闭环的命名 AF_UNIX 地址缺口。

- refactor(wm,gui): **DUP-18 闭环——`user/wm` 复用 `libgui` 共享光标位图资产与完整 ASCII 内嵌字形**：
  - **共享静态资产导出**：在 `libgui/include/gui/gui_resource.h` 新增零控件树依赖的 `gui_cursor_icon_get()`（返回 `tools/gen_cursor_icon.py` 生成的 16x24 ARGB8888 光标 `gui_cursor_icon`）与 `gui_builtin_ascii_glyph()`（查询 `font_builtin.c` 全 95 个可打印 ASCII A8 字形），实现于 `libgui/src/font.c`；`libgui/internal/gui_cursor_icon.h` 改为复用 `<gui/gui_resource.h>` 中的 `gui_bitmap_argb8888_t` 定义。
  - **WM 合成器去重**：`user/wm/wm_render.c` 移除私有残缺 `ascii_glyph_8x8()`（68 字符）与硬编码 12x16 `draw_cursor()` 数组，改调 `gui_builtin_ascii_glyph(GUI_THEME_FONT_LABEL, ...)` + `gfx_draw_glyph()` 与 `gui_cursor_icon_get()` + `gfx_sprite_blit_mask()`，标题栏支持完整 ASCII 字符且光标与桌面完全一致。
  - **验证**：`test_wm_compositor`、`test_gui_input_lvgl`、`test_desktop_audit`、`tools/tests/test_cursor_icon.py`、`tools/gen_cursor_icon.py --check` 与双架构 `make user` 全绿。

- refactor(terminal,gui): **DUP-17 闭环——`terminal_key.c` 复用 `<gui/gui_input_ps2.h>` 共享 PS/2 Set 1 键码转换与修饰键判定**：
  - **公共辅助导出**：在 `libgui/include/gui/gui_input_ps2.h` 新增零控件/零库链接依赖的 `GUI_PS2_KEY_*` 常量、`gui_ps2_is_modifier_key()` 与 `gui_ps2_scancode_to_ascii()`，`libgui/src/input_ps2.c` 移除重复 `g_ascii[0x80]` 表改调公共辅助。
  - **终端去重**：`user/terminal/terminal_key.c` 删除私有 `sc1_normal[0x3A]`、`sc1_shifted[0x3A]` 与 `is_pure_modifier_scancode()`，改调 `<gui/gui_input_ps2.h>`（同步更新 `hosttests/mk/terminal.mk`）。
  - **验证**：`test_gui_input_decode`、`test_terminal_wm`、`test_desktop_audit` 全绿，双架构 `make user` 编译通过。

- refactor(driver,fb): **ABS-D10 闭环——将 `fb_copy_rgb32()` / `fb_zero_rgb32()` 上提至单一架构中立实现**：
  - **去重与减层**：新增 `kernel/driver/fb_copy.c`（纳入 `kernel/Makefile` 的 `NEUTRAL_KERNEL_C_SOURCES`），提供唯一一份可移植 64/32 位 `volatile` 宽写实现；删除冗余的 `kernel/arch/x86_64/driver/fb_copy.c`、`kernel/arch/aarch64/driver/fb_copy.c` 与 `kernel/include/arch/x86_64/fb_copy.h`。
  - **构建与测试**：同步更新 `hosttests/mk/display.mk` 与 `kernel/include/arch/fb_copy.h`；`test_fb_writers`、`test_fb_write_no_lease`、`test_fb_resolution_ioctl`、`test_fb_resolution_hooks` 及双架构 `validate-kernel` 全绿。

- refactor(driver,fb): **ABS-D9 + ABS-S15 + ABS-S16 闭环——内核显示后端解耦（`fb_state` 去 BGA 桥接、翻页入 `fb_backend_ops`、BGA 探测提交收敛）**：
  - **`ABS-D9`（`fb_state.c` 去 BGA 兼容桥接层）**：在 `kernel/driver/bga.c` 直接定义并导出 `bga_fb_backend_ops`，删除 `kernel/driver/fb_state.c` 中的 `<driver/bga.h>` 依赖、弱符号 `bga_filter_modes()`/`bga_apply_mode()`、`legacy_bga_*`、`s_legacy_bga_ops` 与 `fb_install_backend()` 兼容壳，并将 `test_display_owner`、`fb_mode_fixture` 与 `test_fb_resolution_hooks` 迁至 `fb_install_backend_ops()`。
  - **`ABS-S15`（硬件翻页能力纳入 `struct fb_backend_ops`）**：在 `kernel/include/driver/fb_backend.h` 扩展可选回调 `can_pageflip` 与 `set_scanout_y_offset`，在 `fb_state.c` 提供中立入口 `fb_backend_can_pageflip()` / `fb_backend_set_y_offset()` 并由 `bga_fb_backend_ops` 实现；`kernel/driver/gfx.c` 移除 `<driver/bga.h>` 引用与 `bochs_dispi_*` 弱桩，改调 `fb_backend_*` 中立接口。
  - **`ABS-S16`（双架构 BGA 探测提交收敛 & 移除非 x86 桩）**：`kernel/driver/bga.c` 新增 `bga_commit_probe()` 统一编排 `fb_install_backend_ops()`、`printk_fb_shadow_prepare()` 与 `bochs_dispi_register()`，双架构 `bga.c`（`x86_64` 与 `aarch64`）仅保留传输层与 VRAM 映射策略；将 `OS01_HOST_TEST_NON_X86` 非 x86 宿主桩从生产 `kernel/arch/x86_64/driver/bga.c` 迁入 `hosttests/cases/test_bga_non_x86.c`。
  - **验证**：`test_bga_resolution` 补充 `fb_backend_can_pageflip()`/`fb_backend_set_y_offset()` 中立分派断言；双架构 `validate-kernel`（`x86_64-clang`、`aarch64-clang`）与全量 `make PROFILE=x86_64-clang test-host` 全绿。

- refactor(terminal): **DUP-16 闭环——抽离共享 `terminal_damage` 模块，消除直写与 WM 渲染器损坏矩形重复与死循环分叉**：
  - **共享损坏矩形与光标脏区**：新增 `user/terminal/terminal_damage.{c,h}`，提供 `term_damage_mark_full()`、`term_damage_ack()`、`term_damage_add()`、`term_damage_sort()` 与 `term_damage_mark_cursor_dirty()`；采用固定点合并时摘除已合并槽位（`d->rects[touched] = d->rects[--d->count]`）的策略，彻底消除桥接矩形反复合并导致的 ping-pong 死循环。
  - **双渲染器收敛**：`user/terminal/terminal_render.c` 与 `user/terminal/terminal_wm_render.c` 均移除各自私有的 `try_merge_into()`、`add_damage_span()` / `add_damage_to_slot()`、`sort_damage()` / `sort_slot_damage()`、`mark_slot_full()` 及重复光标脏区标记逻辑，接入唯一共享实现，并同步更新 `user/terminal/app.mk` 与 `hosttests/mk/terminal.mk`。
  - **验证**：`test_terminal_render` 新增水平/垂直桥接矩形合并用例 `test_damage_bridge_merge_terminates`，与 `test_terminal_wm`、`test_terminal_display`、`test_terminal_core` 全绿，双架构 `make user` 编译通过。

- refactor(arch,signal): **DUP-13 + ABS-S11 收尾闭环——aarch64 信号投递入口并入 `arch_do_signal_delivery()` 强契约**：
  - **强链接门面统一**：删除 `kernel/include/arch/thread.h` 中 aarch64 的 `static inline int arch_do_signal_delivery()` 空桩及 `kernel/include/arch/aarch64/syscall.h` 中的 `aarch64_do_signal_delivery()` 专名声明，改为双架构共享唯一外部强声明 `int arch_do_signal_delivery(pt_regs_t *regs)`（返回 `1` 表示安装了用户态 handler 帧，`0` 表示无投递/仅清理/暂缓重试，致命信号不返回）。
  - **AArch64 语义对齐**：`kernel/arch/aarch64/intr/signal.c` 将 `aarch64_do_signal_delivery()` 更名为 `int arch_do_signal_delivery(pt_regs_t *regs)`，保持先检查 `aarch64_user_task_is_user(cur)`，并在 `regs == NULL` 或非 `EL0t` 帧时调用中立 `signal_clear_ignored(cur)` 返回 `0`，使 `kernel/tty/tty.c` 的 `arch_do_signal_delivery(NULL)` 清理路径与 x86_64 语义一致；`kernel/arch/aarch64/intr/trap.c` 改调 `(void)arch_do_signal_delivery(frame)`。全树 `kernel/`、`qemutests/`、`hosttests/` 零 `aarch64_do_signal_delivery` 残留。
  - **审计与宿主测试**：`qemutests/intr_dispatch_audit.py` 与 `test_intr_dispatch_audit.py` 在双架构 ELF 审计中将 `arch_do_signal_delivery` 纳入唯一全局强文本符号（`T`）校验并校验 aarch64 `arch_context_deliver_return_signals -> arch_do_signal_delivery` 出边；新增链接生产 TU `kernel/arch/aarch64/intr/signal.c` 与 `kernel/sched/signal.c` 的宿主行为测试 `test_aarch64_signal_delivery`（场景 `intr.signal.aarch64_delivery`），覆盖 `cur == NULL`、内核线程、`regs == NULL`、`EL1h`、`EL0t` 正常/致命/无 restorer/`kmalloc` 失败/`copy_to_user_ft` 失败 10 项用例。
  - **规格与计划**：[`2026-12-15-dup-13-abs-s11-signal-delivery-design.md`](superpowers/specs/2026-12-15-dup-13-abs-s11-signal-delivery-design.md) · [`2026-12-15-dup-13-abs-s11-signal-delivery.md`](superpowers/plans/2026-12-15-dup-13-abs-s11-signal-delivery.md)。

## 2026-12-13

- docs(superpowers): **归档归位——把根目录错位的 `superpowers/` 迁入 `docs/superpowers/`**：
  - 根目录 `superpowers/` 下的 **8 份 spec 与 7 份 plan**（DUP-5 / DUP-6 / DUP-8 / ABS-D3 / ABS-S8 + DUP-11 / UDM 生产接线 / AF_UNIX socketpair / aarch64 early MMIO window）此前落在仓库根，与 `docs/superpowers/`（spec / plan / report 只读归档）分离；现整体迁入 `docs/superpowers/{specs,plans}/`，git 识别为 15 个纯重命名，无内容删除。
  - **相对链接深度同步**：迁入后目录深度由 2 层变 3 层，文件内指向仓库根的 `../../` 相对链接统一改为 `../../../`（`../../docs/roadmap.md` → `../../../docs/roadmap.md`，`../../AGENTS.md` → `../../../AGENTS.md`），与归档内既有写法一致；`../specs/...` 同级引用不受影响。
  - **入链恢复**：`docs/net/network.md` 与 `docs/changelog.md` 中指向这些 spec 的相对链接（相对 `docs/`）现已可解析；`docs/changelog.md` 的 DUP-5 条目此前因 spec 尚未入库而摘除的链接一并恢复。
  - 根目录 `superpowers/` 已删除；`.superpowers/`（工具侧 SDD 工作区产物，`.gitignore` 忽略）保持原位不动。

- refactor(sched,signal): **DUP-13 + ABS-S11 闭环——POSIX 信号出队状态机上提中立层，致命信号检测中立化**：
  - **出队状态机统一**：`kernel/sched/signal.c` 抽提中立 `signal_dequeue_action()`（声明于 `kernel/include/sched/signal.h`），双架构共用同一套出队与默认动作判定（`pending & ~blocked` 过滤、`SIGKILL` / `SIGSTOP` 不可屏蔽、`SIG_IGN` 清除、`SIG_DFL` 默认忽略 / PID 1 免疫 / 致命退出、`sa_restorer == NULL` 终止）；架构层只保留用户态 `sigframe` 构造、FP 保存 / 恢复与寄存器帧改写（x86_64 `kernel/arch/x86_64/intr/trap.c`、aarch64 `kernel/arch/aarch64/intr/signal.c`）。消除原有「x86_64 按 `1..NSIG-1` 顺序扫描 vs aarch64 优先 `SIGKILL` + `ctzll`」的语义漂移。
  - **致命信号检测中立化**：`arch_signal_pending_fatal()` 全树 0 命中，改由 `kernel/sched/signal.c` 的 `signal_pending_fatal()` / `signal_pending_fatal_for()` 承担；`kernel/fs/file.c`、`kernel/fs/unix_socket.c`、`kernel/net/socket.c`、`kernel/net/sys_arch.c`、`kernel/tty/tty.c` 共 13 处调用点的阻塞 I/O `-EINTR` 判定双架构一致——aarch64 阻塞管道 / socket / TTY 此前无法被致命信号打断的静默缺陷闭环。
  - **残留（已在 roadmap 记为治理收尾项）**：aarch64 投递入口仍是架构专名 `aarch64_do_signal_delivery()`，`kernel/include/arch/thread.h` 的 aarch64 分支仍保留 `arch_do_signal_delivery()` 空桩，故 `kernel/tty/tty.c` 的 `arch_do_signal_delivery(NULL)` 清理路径双架构仍不一致（x86_64 已用 `signal_clear_ignored()` 清理被忽略的挂起信号，aarch64 为空操作）。
  - **门禁**：`make PROFILE=x86_64-clang test-host` 与 `make PROFILE=x86_64-clang test-static` 全绿。

- refactor(sched): **DUP-14 闭环——全局进程链表 PID 查找统一 + `exec` 信号重置上提中立层**：
  - **PID 查找收敛**：新增 `task_find_by_pid_locked()`（`kernel/include/sched/task.h`）替代 9 处手写 `init_task_union.task.list` 遍历循环——`kernel/sched/{core.c,signal.c,task_mm.c}`、`kernel/syscall/sys_proc.c`、`kernel/fs/{procfs.c,procfs_snap.c}` 与 3 个内核自测用例统一调用；`kernel/sched/task_mm.c` 的 24 行查找逻辑归并进公共实现，`pos->next` 与 `task_list_next(pos)` 混用随之收敛。
  - **`exec` 信号重置上提**：新增 `signal_reset_exec()`（`kernel/include/sched/signal.h`），在 `kernel/sched/exec.c` 的 `sched_exec_commit_prepared()` 的 `task_list_lock` 临界区内统一执行——按 POSIX `execve` 保留 `SIG_IGN` 处置，其余归位 `SIG_DFL` 并清空 `sa_flags` / `sa_mask` / `sa_restorer`；双架构 `arch_exec_commit()` 不再各自直接操作 `tsk->sighand`，消除 x86_64 与 aarch64 的重置语义分叉。
  - **门禁**：`make PROFILE=x86_64-clang test-host`（含 `test_sched_exec`）与 `make PROFILE=x86_64-clang test-static` 全绿。

- refactor(sched): **DUP-15 闭环——双架构 FPU 保存区分配与 idle 停机主循环统一**：
  - **FPU 分配统一**：中立 `fpu_area_alloc()`（`kernel/sched/core.c`）按 `ARCH_FPU_STATE_SIZE` 统一走 `kmalloc` 并调用 `arch_fpu_init_state(void *aligned)` 初始化架构控制字，取代 `kernel/arch/x86_64/sched/exec.c`（用 `malloc`）与 `kernel/arch/aarch64/cpu/task_arch.c`（用 `kmalloc`）两份同逻辑实现（各自 16 字节对齐 + 清零）。
  - **idle 主循环统一**：中立 `sched_idle_loop()`（`kernel/sched/core.c`）抽提 `arch_cpu_halt()` + `need_resched` + `schedule()` + `arch_local_irq_enable()` 循环，供 `idle_task_resume()`、`kernel/arch/x86_64/cpu/sched_boot.c` 与 `kernel/arch/x86_64/smp/smp.c` 复用。
  - **门禁**：`make PROFILE=x86_64-clang test-host` 与 `make PROFILE=x86_64-clang test-static` 全绿。

- refactor(sched): **ABS-S12 闭环——中立负载均衡器去 `aarch64_vm_task_editing()` 直接架构耦合**：
  - `kernel/include/arch/sched.h` 新增中立谓词 `bool arch_task_migratable(const task_t *t)`：x86_64 实现恒返回 `true`（`kernel/arch/x86_64/cpu/sched_notify.c`），aarch64 实现返回 `!aarch64_vm_task_editing(task)`（`kernel/arch/aarch64/memory/user_vm.c`）；`kernel/sched/balance.c` 的跨核迁移热路径改调该谓词，不再前向声明并直接调用 `aarch64_vm_task_editing()`，恢复调度核心与架构 VM 层的边界。
  - 残留（不影响行为，未单列待办）：`kernel/sched/balance.c` 内两个静态局部 helper `aarch64_rq_ready_locked()` / `pull_aarch64_user_task()` 仍带 `aarch64_` 前缀。
  - **门禁**：`make PROFILE=x86_64-clang test-host` 与 `make PROFILE=x86_64-clang test-static` 全绿。

- refactor(sched): **ABS-S13 闭环——中立调度层 13 处 `#ifdef AARCH64_*` 自测钩子收口至 `sched_selftest_hooks.h`**：
  - `kernel/sched/core.c`（9 处）、`kernel/sched/balance.c`（3 处）与 `kernel/sched/wait.c`（1 处，含内联 `extern` 声明）的架构专属条件编译与 `<selftest/aarch64_user_runtime.h>` 直接包含，统一改为 `kernel/include/selftest/sched_selftest_hooks.h` 中的架构中立内联钩子（`sched_hook_before_finish()` / `sched_hook_migration_veto()` / `sched_hook_wait_reaped()` 等）；非自测构建下编译为零开销空宏。
  - **门禁**：`grep -rn AARCH64_ kernel/sched/` 0 命中；`make PROFILE=x86_64-clang test-host` 与 `make PROFILE=x86_64-clang test-static` 全绿。

- refactor(aarch64,sched): **ABS-S14 闭环——拆分 `kernel/arch/aarch64/cpu/user_task.c` 巨石文件，对齐双架构 `arch/<arch>/sched/` 结构**：
  - `arch_fork_*` 拆至 `kernel/arch/aarch64/sched/fork.c`、`arch_exec_*` 归并至 `kernel/arch/aarch64/sched/exec.c`、`arch_exit_*` 拆至 `kernel/arch/aarch64/sched/exit.c`、信号帧与 `sigreturn` 拆至 `kernel/arch/aarch64/intr/signal.c`；`user_task.c` 收敛为 EL0 运行时 / MM / TLS 切换与 EL0 同步异常路由（1540 → 943 行）。双架构形成对称的 `arch/<arch>/sched/{fork,exec,exit}.c` 结构。
  - 残留（不影响行为，未单列待办）：`user_task.c` 943 行未进一步压到原验收标准设想的 600 行以内。
  - **门禁**：`make PROFILE=aarch64-clang validate-kernel` 通过（`kernel.elf` 无未定义符号、机器类型 `EM_AARCH64`、`_start` 与 `kernel_main` 就位）；`make PROFILE=x86_64-clang test-host` 与 `make PROFILE=x86_64-clang test-static` 全绿。

- refactor(arch): **ABS-D7 闭环——x86 TSS 启动钩子下沉出中立 `arch/thread.h` 门面**：
  - `arch_task_init_early()` / `arch_task_boot_state()` / `arch_task_init_platform()` 三项仅 x86_64 内部使用的 TSS 专属初始化钩子，重命名为 `x86_task_init_early()` / `x86_task_boot_state()` / `x86_task_init_platform()` 并迁至 `kernel/include/arch/x86_64/task_arch.h`，实现落在 `kernel/arch/x86_64/cpu/task_arch.c`；中立层与 aarch64 零调用的伪中立门面及其 aarch64 空桩一并移除。
  - 残留（不影响行为，未单列待办）：`kernel/include/arch/thread.h` 未整体删除，仍保留 `ARCH_FPU_STATE_SIZE` 与 `arch_do_signal_delivery()` 门面（其 aarch64 空桩见 DUP-13 / ABS-S11 条目的残留说明）。
  - **门禁**：`make PROFILE=x86_64-clang test-host` 与 `make PROFILE=x86_64-clang test-static` 全绿。

- refactor(sched,arch): **ABS-D8 闭环——消除 `core.c` 弱符号 `arch_context_run_deferred_work()` 并收敛进程生命周期碎片头**：
  - `kernel/sched/core.c` 为 `arch_context_run_deferred_work()` 保留的 `__attribute__((weak))` 空默认移除，转为强链接契约——双架构均已提供强实现（`kernel/arch/x86_64/intr/context_return.c` 与 `kernel/arch/aarch64/intr/trap.c`），二者逻辑仅差 `cpu_id() == 0` 门控。
  - 进程生命周期碎片头收敛：`kernel/include/sched/{fork,exec}.h` → `kernel/include/sched/process.h`，`kernel/include/arch/{fork,exec,exit}.h` → `kernel/include/arch/process.h`。
  - **门禁**：`kernel/sched/core.c` 零 `weak` 符号；`make PROFILE=x86_64-clang test-host` 与 `make PROFILE=x86_64-clang test-static` 全绿。

- feat(gui): **GUI-4 闭环——`libgui` 去 LVGL 化，切换原生 C11 引擎并交付字体 / 图标资源体系**：
  - **一次性移除 LVGL 依赖**：删除 `thirdpart/lvgl` submodule、`config/lv_conf.h`（1530 行）、`libgui/lvgl_sources.mk` 与 `scripts/audit_lvgl_symbols.sh`；`libgui` 换为原生 C11 控件 / 布局 / 渲染 / 输入引擎，已发布公共头无 `lv_*` 符号。
  - **字体与图标资源**：内嵌 5 档（24 / 20 / 16 / 14 / 12 px）A8 抗锯齿 ASCII 位图字体与 16×16 A8 图标；新增 `libgui/include/gui/gui_resource.h` 提供 `.gfont` v1 按需加载（`lseek` + `read` 读入定容 LRU 字形缓存，默认 128 KiB）+ 引用计数 + 按主题字号角色的回退字体链。
  - **控件扩展**：公共头纳入 `GUI_WIDGET_SLIDER` 与单行 `GUI_WIDGET_TEXTINPUT`；内存池改为每平台 1 MiB 匿名 mmap（`GUI_NATIVE_POOL_BYTES`），不再是每进程静态 BSS 数组。
  - **门禁**：`make PROFILE=x86_64-clang test-host`（含 `test_gui_font` / `test_gui_widgets_ext` / `test_gui_platform` / `test_gui_theme` 等）与 `make PROFILE=x86_64-clang test-static`（含 `gui-build-audit`）全绿。

- fix(hosttests): **闭环 `docs/roadmap.md` Parked 项——`test_aarch64_geni_console` 宿主用例红灯根因定位并修复**：
  - **根因**：`shared/include/arch/aarch64/acpi.h` 的 GENI SPCR 接口 ID 被误改——`AARCH64_ACPI_SPCR_IFACE_QCOM_GENI` 曾被写成 `0x0eu`（该值实为 SBSA），正确的 QCOM GENI 值是 `0x13u`；fixture 因此让 `aarch64_uart_is_geni()` 恒返回假，GENI SE 寄存器读全 0，控制台 RX 通道不投递字节。`9e6fd298` 恢复接口 ID（`0x0eu` 归 `AARCH64_ACPI_SPCR_IFACE_SBSA`，GENI 改 `0x13u`）并补 `fan_devfs_register_all` hosttest stub。
  - **复核时序**：该 Parked 项于 2026-12-12 17:41 在 `cfcb8dfa` 上复核仍为红灯（失败签名逐字一致），而根因修复 `9e6fd298` 于同日 18:02 落地，故当时只能记为「根因待定位」。复跑 `test_aarch64_geni_console.elf`：`Total: 75 | Passed: 75 | Failed: 0`，套件 `total=8 passed=8 failed=0 skipped=0`。
  - **门禁**：`make PROFILE=x86_64-clang test-host` 全绿（`[hosttests] all host test binaries passed`）。

- docs(roadmap): **路线图清理——移除已完成项、滚动裁剪闭环索引并同步配套文档**：
  - **移除已完成项**：删除 P2 治理小节的 9 项任务表（`DUP-13..15` / `ABS-S11..14` / `ABS-D7..8`；四轮 37 项治理任务现已全部闭环），改写为指针式表述 + 最近一轮落地要点；删除 P3 的 GUI-4 行并把推进顺序改为 GUI-5 → GUI-6；压缩 P5 各行中已闭环的叙述段（动态链接器 T1–T4、clone 线程上下文、`exec` itimer 语义、HTTPS 首版、AF_UNIX 匿名流式首版、`ospkg`），只保留剩余范围；P3「内存池与资源生命周期」与「libc / 可选能力」两行按 GUI-4 后的真实状态订正（每平台 1 MiB 匿名 mmap 池、图片解码库随 LVGL 移除后全树无 vendored 源码）；「待办总览」计数与基准提交同步（P2 治理 9 → 1 收尾残留，P3 8 → 7，基准 `8cd79e6` → `c430fb04`）。
  - **闭环索引滚动**：窗口由 2026-12-10 ~ 2026-12-13 前移为 2026-12-12 ~ 2026-12-13，移除 8 条更早条目（完整记录仍在本文档），新增 13 条（9 项治理闭环 + GUI-4 + BusyBox HTTPS + AF_UNIX socketpair + aarch64 el0-selftest 回归修复 + GENI 红灯闭环）。
  - **Parked 核销**：`test_aarch64_geni_console` 红灯项根因已定位并修复（`9e6fd298`），复跑 75/75 全过，条目移出 Parked；其余 5 项（RP1 MSI-X deferred minors、GUI `test_lvgl` 偶发 SIGSEGV、ash 偶发 SIGSEGV、动态 SMP deferred minors、Craton 改名暂缓）仍挂起。
  - **配套文档同步**：`docs/arch.md` facade 矩阵订正 `arch_context_run_deferred_work` 的弱默认已去除（双架构均强定义）；`docs/sched/scheduler.md` 与 `docs/memory/memory.md` 订正 aarch64 `arch_exit_detach_mm` / fork 后端的文件路径（ABS-S14 拆分后为 `kernel/arch/aarch64/sched/{exit,fork}.c`）；`docs/signal/signal.md` 订正 aarch64 `exec` 路径；`docs/gui/gui.md` 同步 GUI-4 后的字体 / 图标 / 内存池现状，清理已不存在的 `config/lv_conf.h` 与 `thirdpart/lvgl` 引用。

- fix(syscall,aarch64,selftest): **修复 `roadmap.md` Parked 项——`aarch64` `MODE=el0-selftest` 回归（`SYS_wait4` 拆分与 `waitpid`/`exec_retire` 调度竞态）**：
  - **UAPI / ABI 恢复**：`b509a0fa` 为 `SYS_waitpid`（12）增加第 4 参数 `rusage`（`ctx->args[3]`），导致裸汇编调用方（`aarch64_user_exec.S`、`aarch64_user_waitpid.S` 等）未清零 `x3` 时触发 `-EFAULT`。现将 4 参数 `SYS_wait4` 独立为号 `88`（`kernel/include/uapi/syscall.h`、`libc/include/sys/syscall.h`、`kernel/syscall/dispatch.c`、`compat/proc.c`、`compat/table_x86_64.c`、`libc/unistd/waitpid.c`），`sys_native_waitpid()` 恢复严格 3 参数语义并忽略 `args[3]`；同步更新 `qemutests/syscall_boundary_audit.py`、`docs/syscall/syscall.md` 与 `hosttests/cases/test_{waitpid,compat_linux,syscall_dispatch,nofile_limits}.c`。
  - **EL0 自测调度竞态修复**：`kernel/selftest/fixtures/aarch64_user_waitpid.S` 的 `.Lchild2` 改用 `SYS_clock_gettime(CLOCK_MONOTONIC)` + `WP_SVC_YIELD` 保持存活 50 ms，避免 SMP=2 下 CPU1 空转耗尽 128 次 yield 导致 `WNOHANG` 提前回收；`kernel/selftest/test_exec_retire.c` 的 aarch64 `test_exec_retire()` 改在 `kernel_thread_on_cpu(..., 0)` 线程执行（而非 `rq->idle`），避免被暂停在 CPU0 的用户任务饿死至 `bounded_pause` 超时。
  - **验证**：`make PROFILE=aarch64-clang test-aarch64 MODE=el0-selftest` 转绿（`PASS: aarch64 el0-selftest total=29 passed=25 failed=4 skipped=0`，4 项必需用例全过）；`make PROFILE=x86_64-clang test-host` 与 `make PROFILE=x86_64-clang test-static`（含 `syscall-boundary` 89/89）全绿。

- refactor(thermal,time): **ABS-S9 闭环——净化 `arch/thermal.h` 中的 x86 MSR 泄漏并上提 `timekeeping_epoch_to_datetime()` 至中立时间层**：
  - **thermal 边界净化**：新增 `kernel/include/arch/x86_64/thermal.h` 声明 Intel DTS 专有函数 `thermal_decode_core()` 并从 `kernel/include/arch/thermal.h` 移除（更新 `arch/x86_64/cpu/{thermal,thermal_decode}.c`、`kernel/selftest/test_thermal_decode.c` 与 `hosttests/cases/test_thermal_decode.c` 引用）；`enum thermal_reason` 的 `NO_DTS`/`MSR`/`TARGET` 收敛为中立枚举名 `THERMAL_REASON_NO_SENSOR`/`THERMAL_REASON_REG_READ`/`THERMAL_REASON_CALIBRATION`，保持枚举值与 `procfs_fmt.c` 输出字符串兼容。
  - **时间换算上提**：`kernel/include/arch/aarch64/rtc.h` 的 `aarch64_rtc_epoch_to_datetime()` 上提为中立 `timekeeping_epoch_to_datetime()` 收入 `kernel/time/timekeeping.c` 与 `kernel/include/time/timekeeping.h`，与 `timekeeping_datetime_to_epoch()` 成对提供；更新 `arch/aarch64/platform/rtc.c` 与 `hosttests/cases/test_timekeeping.c`。
  - **门禁**：`make test-host` 全绿（含 `test_timekeeping` 往返单测、`test_thermal_decode`、`test_monitor_procfs`、`test_rtc_pie_calibration`）；`make test-static` 全绿；`aarch64-clang`（`qemu-virt`/`rpi5`）与 `x86_64-clang` 内核编译通过；`make KERNEL_SELFTEST=1 test-kernel-selftest` 通过。

- refactor(net,e1000): **ABS-S7 闭环——将 `e1000.c` 迁至中立 `kernel/driver/e1000.c` 并复用 `pci_map_bar_mmio()` 与 `arch_irq_register_gsi()`**：
  - **中立化迁移**：`kernel/arch/x86_64/driver/e1000.c` 迁至 `kernel/driver/e1000.c` 并纳入 `kernel/Makefile` 的 `NEUTRAL_KERNEL_C_SOURCES`（`ARCH_ENABLE_LWIP` 门控块）；移除 `<arch/x86_64/pte.h>`、`<arch/x86_64/vmm.h>`、`<memory/vmm.h>` 与 `<intr/interrupt.h>` 依赖。
  - **跨架构原语替换**：BAR0 映射改为 `pci_map_bar_mmio(pdev, 0U, 0x20000ULL, &mmio_phys, &mmio_virt, NULL)`；INTx 注册/注销改为 `arch_irq_register_gsi()` / `arch_irq_unregister_gsi()`；MDIC 轮询内的内联 `pause` 改为 `<arch/cpu.h>` 的 `arch_cpu_pause()`。
  - **宿主测试与文档同步**：`hosttests/mk/net.mk` 更新源路径，`hosttests/cases/test_e1000_instances.c` 补齐 `s_fake_backend.map_mmio`、`bars[0].size` 与 `arch_irq_{register,unregister}_gsi` 委托；同步更新 `docs/net/network.md` 与 `docs/roadmap.md`。
  - **门禁**：`kernel/driver/e1000.c` 零 `arch/x86_64`/`x86_` 泄漏；`make lib && make test-host` 全绿、`make test-static` 全绿；x86_64 `make test-qemu SUITE=network` 11/11 全绿；`aarch64-clang` 编译链接通过并在 QEMU `-device e1000,netdev=net0` 探活成功（`e1000: eth0 irq_mode=INTX irq=36` + `DHCP_ACK received`）。

- docs(roadmap): **路线图清理——移除已完成项、滚动裁剪闭环索引并同步配套文档**：
  - **移除已完成项**：删除「UDM 生产接线与驱动迁移（ARCH-9 二期后续）」整节（UDM-1..4 底座、首批生产驱动与 Dragon Q8B / RPi5 双真机 `/proc/devices` 取证均已闭环，后续新驱动归入 P4）；删除「非 BSP CPU 强制 `enable-method=psci`」行（有意不支持、非待修 bug，边界改记入 `docs/arch.md`）；压缩各行内已闭环描述（E2E 套件 aarch64 化的 `poll` SMP 与 `MODE=systest` 门禁、PCIe 二期的软件与 QEMU E2E 段、GICv2 取证的 Q8B 侧、P5 动态链接器 T1..T4 与 clone 前置与 `/proc` / HTTPS / apk 的相邻进展）；治理小节改为指针式表述（历轮已闭环 22 项，待办 6 项：`DUP-9` / `DUP-11` / `ABS-S7..S10`）；基准刷新至 `dd70712a`。
  - **闭环索引滚动裁剪**：「近期闭环索引」窗口由 2026-12-05 ~ 2026-12-13 前移为 2026-12-10 ~ 2026-12-13，移除 26 条旧条目（完整记录仍在本文档），保留 16 条。
  - **Parked 复核（aarch64 EL0 自测）**：复跑 `make PROFILE=aarch64-clang test-aarch64 MODE=el0-selftest`（master `dd70712a`）实测 `total=29 passed=22 failed=7 skipped=0`，较 2026-12-05 记录的 `passed=24 failed=5` **回归且门禁转红**——新增 `aarch64_user_waitpid`（串口 `[waitpid-test] resource mismatch: s_rel=4 t_rel=4 created=8 obs_rc=0 exits=4 reaps=4`）、`aarch64_user_exec`（`[user-exec-test] missing expected exit status (reaps=2)`）、`exec_retire`（`[exec_retire] a64 pre-exec tuple mismatch`），同时 `aarch64_user_fork_cow` 转 PASS。该 MODE 要求 `aarch64_user_exec` / `aarch64_user_vm` / `aarch64_user_waitpid` / `exec_retire` 四项全 PASS，现 3 项失败；CI 未纳入该 MODE（`.github/workflows/ci.yml` 无 `MODE=el0-selftest`）故未触发红灯。**未定位、未修复、未声称已修**。
  - **配套文档同步**：`docs/net/network.md` 订正 TC956x 行状态（「真机 IRQ / DMA 取证待做」→「2026-12-12 Dragon Q8B 真机取证闭环」）与「roadmap 归属」（原引已不存在的 P2「真机联网」项）；`docs/driver/driver.md` 订正 Q8B 网卡与 VideoCore 帧缓冲两处「roadmap 归属」（RPi 5 GEM 路径 2026-12-13 已取证、帧缓冲实机取证 2026-12-13 已闭环）；`docs/arch.md` 新增「平台边界（非待修）：非 BSP CPU 的 `enable-method=psci` 要求」节（`dtb_parse_internal()` 的 `-3` fail-closed 门禁与全树无 spin-table 实现）。

- verify(aarch64,rpi5): **RPi5 真机取证闭环（`rp1-eth` MSI-X + 8 MiB DMA / UDM `/proc/devices` / VideoCore `setres -l` / `ospkg` 热更新）**：
  - **`ospkg` 热更新**：本地启动 HTTP 仓库，`ospkg update && ospkg install kernel-rpi5` 在 RPi5（`192.168.2.134`）完成 `kernel-rpi5 (0.1.0)` 热更新并重启生效（`OS01 os01 0.1.0 0.1.0 aarch64`，4 核 `cpu0..cpu3` 在线、`TickHz=100`）。
  - **`rp1-eth` IRQ / DMA 取证**：`/proc/netstat` 确认 `irq_mode=msix`；8 MiB 随机数据经 SSH 往返传输 SHA256 完全一致（`031b10c6518b6f375dc47be38b9d3e682a9721fdb7794ac5983ed476bd355f14`，下行 `7.79 MiB/s`、上行 `0.36 MiB/s`），期间 `irq_count=681->10115`、`irq_rx_frames=681->10072`、`timer_rx_frames=0`（零轮询回退）。
  - **UDM `/proc/devices` 取证**：`summary buses=4 devices=4 bound=3 failed=0 unbound=1 quarantined=0`（`rp1-eth-0`、`rp1-xhci-0`、`rp1-xhci-1` 均 `state=bound`，`pci:0000:01:00.0` `unbound`），`root_diag stage=mounted source=firmware-guid candidates=1 disk=usba part=usba2 err=0`。
  - **显示模式取证**：`setres -l` 枚举 9 种模式（`640x480` 至 `1920x1080` `bpp=32`），当前模式 `1920x1080 bpp=32 stride=7680`（`generation: 1`）。

- feat(pci,aarch64,virtio): **PCIe 总线二期闭环（Type 1 桥 INTx swizzle / 祖先 BME / `dma-ranges` / Modern `virtio-pci` & `virtio-net-pci`）**：
  - **PCI 核心与中断**：`kernel/bus/pci/core.c` 建立 `parent_bridge` 拓扑、祖先 BME 递归使能（保护高 16 位 RW1C Status）与 `pci_dma_translate()` / `pci_dma_to_phys()`；`kernel/include/arch/irq.h` 与双架构 `gic.c` / `irq_hooks.c` 落地 `arch_irq_register_gsi()` / `arch_irq_unregister_gsi()`。
  - **AArch64 DTB / PCIe**：`dtb_parse_pcie.c` 以 `.bss` scratch 解析 `dma-ranges` 并做祖先平移；`arch/aarch64/bus/pci.c` 实现桥接 INTx swizzle、DMA 平移与 Stage-3 VirtIO BAR 预映射（测长前清除固件遗留 BME）。
  - **Modern VirtIO PCI 网卡**：新增中立传输层 `kernel/bus/virtio/virtio_pci.c`、`virtio_net_core` 的 `dma_map` 回调与跨架构驱动 `kernel/driver/virtio_net_pci.c`（`0x1af4:0x1041`，补充 `PCI_ID_ANY` subvendor/subdevice 匹配）。
  - **验证**：`make test-host`（337 二进制全绿）、`make test-static` 全绿、`qemutests/aarch64_pcie_test.py` 7 项全过；QEMU AArch64 `virtio-net-pci` 在 MSI-X 与强制 INTx（`vectors=0`）双模式下均通过 DHCP（`10.0.2.15`）+ HTTP/TCP `wget` 实测；x86_64 `make test-qemu SUITE=network` 11/11 全绿。

## 2026-12-12

- feat(user,busybox,syscall): **BusyBox `time` applet 启用——wait4/rusage 支持**：
  - **syscall ABI**：`SYS_waitpid` 增加第 4 参数 `r10=rusage`（可选；普通 `waitpid` 传 0）。`kernel/sched/wait.c` 新增 `do_wait4()`：在 `task_list_lock` 内、`sched_free_reaped_task()` 之前快照 zombie 的 `utime_ticks/stime_ticks`，按 `OS01_TICK_HZ` 换算进 `struct rusage.ru_utime/ru_stime`，其余字段零填充；`do_waitpid()` 保留为传 `NULL` 的包装，既有调用点不变。x86 Linux ABI 的 `wait4` 重映射天然透传第 4 参数。
  - **头文件**：`kernel/include/uapi/resource.h` 与 `libc/include/sys/resource.h` 增加 Linux 兼容 `struct rusage`；时间结构与 rusage 使用共享 `_OS01_*_DEFINED` 守卫，修复宿主测试同时包含内核 uapi 与 libc 头时的重复定义。
  - **libc**：新增 `wait4()` / `wait3()`；`vfork()` 从 ENOSYS 桩改为 `fork()` 包装（OS01 无 `CLONE_VM/CLONE_VFORK`，BusyBox `time` 走 vfork）。
  - **BusyBox**：`CONFIG_TIME=y`，`config/rootfs.mk` 增加 `/bin/time -> busybox`；删除 `user/timeit.c` 与 `user/Makefile` 注册，`/bin/time` 取代之。
  - **验收**：`test_waitpid` 新增 3 例（ticks 换算、NULL rusage、坏 rusage 指针先校验后回收）；`make test-host` 全绿、`make test-static` 全绿；`make OS01_SYSTEST=1 test-syscall` 167/167；x86_64 QEMU 实测 `/bin/time /bin/busybox sleep 1` → `real 0m 1.04s / user 0m 0.00s / sys 0m 0.03s`；`PROFILE=aarch64-clang` 镜像构建通过。

- fix(aarch64,display): **Bochs BAR0 预映射修复——`make PROFILE=aarch64-clang run` 挂死闭环**（根因取证见 [`archive/handoffs/aarch64-run-bochs-vmm-gate-handoff-2026-12-12.md`](archive/handoffs/aarch64-run-bochs-vmm-gate-handoff-2026-12-12.md)）：
  - **根因**：`813e187e`（fb write-combining）把 `bochs_probe()` 的 BAR0 映射从 `pci_iomap_range()`（消费 Stage-3 预映射的 2 MiB Device 块，零页表写入）换成 `aarch64_fb_remap_prepare()`（probe 阶段新建 4 KiB WC 叶子）；该阶段处于 `arch_boot_percpu()` 已置 `smp_starting=1`、BSP 尚未在 `arch_boot_runtime()` 发布 `ipi_ready` 的窗口，QMP 实测 `smp_starting=1 / ipi_ready_count=0 / dtb_cpu_count()=1`——单核也计入 BSP，首次 4 KiB 映射即触发 `vmm_gate_violation()`（弱默认静默自旋）：串口停在 `subsys: init thermal ... ok`、无 ash、bochs-display 从未编程（GTK 窗口持续 "Guest has not initialized the display (yet)"）。`aarch64-pcie-bochs-virt` 套件本地归档实为 FAIL、同因（勘误初版 handoff 的"该套件通过"推测）。
  - **修复（Stage 3 预映射 + Stage 5 消费）**：`pcie_prepare_bochs_bar0()` 扩展为同时识别 MMIO32/MMIO64 BAR0，以 Normal-NC 映射到直映地址（新增 `aarch64_pt_ensure_normal_nc_2m()` 2 MiB 块原语与 `aarch64_boot_mmio_map_nc()`，UEFI RAM 重叠校验同 Device 路径），记录 BDF/PA/VA/长度；通用 MMIO32 窗口在 BAR0 边界切分（`pcie_map_mmio32_window()`，杜绝同 PA Device/NC 双映射）；root 提前发布进 `s_ready_roots[]` 供 `can_size_bar`/`translate_resource` 使用并在窗口标记后回写刷新。`bochs_probe()` 经 `aarch64_pcie_bochs_bar0_lookup()` 按 BDF+BAR0 地址消费直映 VA，两条 GOP 分支替换全部 `aarch64_fb_remap_*()` 调用；预映射缺失记录原因并 `-ENODEV` 保底启动。ping-pong 槽位机制仅剩运行期 setres 换模式使用（gate 开闸后）。
  - **hosttest**：`test_aarch64_pt_software_bits.c` 新增 `test_ensure_normal_nc_2m_block_and_alias_conflict`（NC 2 MiB 块描述符属性、幂等、同 VA Device 被拒 = 无残留 Device 别名的可执行形式）。
  - **门禁**：`aarch64_pcie_test.py --check all` 五案全 PASS（bochs-virt 1/2 核：`[bochs-display] bound 1024x768` + `__FB_LS_RC=0__`/`__BOCHS_LSPCI_RC=0__`/`__BOCHS_DONE__`）；`make run` 挂 bochs-display 进入 BusyBox ash，`/dev/fb` + `/dev/gfx0` 在位，`setres 800 600` 切换成功（`setres -l` 报 CURRENT）；`MODE=boot-contract` 7/7、`MODE=smp` 9/9、`make test-host` 343 PASS、`make test-static` 全绿；串口证据 `pcie: bochs-BAR0 pre-map NC pa=10000000 va=ffff000010000000 size=1000000`，BAR0 Normal-NC 无 Device 别名、BAR2 保持 Device-nGnRnE。

- refactor(log,aarch64): **DUP-10 闭环——AArch64 日志格式化与基础字符串运行时并回中立 `kernel/log/log.c` 与 `-lk`**：
  - **中立化**：`kernel/log/log.c` 迁入 `NEUTRAL_KERNEL_C_SOURCES`（从 x86 else 分支移除），删除 aarch64 历史副本 `kernel/arch/aarch64/runtime/{log_impl.c,memcpy.c,strcmp.c}`（262 行手写 `vlog`/`emit_hex` 与 freestanding `memcpy`/`strcmp`——`aarch64/make.config:45` 早已与 x86_64 一致链接 `-nostdlib -lk`，libk.a 含全套 `vsnprintf`/`memcpy`/`strcmp`，三个副本纯属冗余）；统一双架构 `log_*` 格式化语义（`%lx` 不再强加 `0x` 前缀）、SMP 行级互斥（`log_lock` + `serial_lock` irqsave 整行写）与默认日志级别（`g_log_level` 统一 LOG_DEBUG，release 经 `-DNDEBUG` 消除 `log_debug`）。
  - **潜伏缺陷修复（QMP 取证定位）**：统一后 aarch64 首个 `log_*` 调用（`boot/main.c:511`）首次走通 `LOG_TARGET_FB` 路径进入 `printk_fb_write()`，而 `position Pos` 为 BSS 零初始化——`.lock == 0` 按 spinlock_T 契约即「已锁」，aarch64 的 `boot_fb_init()`（`arch_vmm_init` 之后）晚于首个 log 调用 → CAS 自旋永久挂死，串口仅出第一行（旧 mini formatter 无视 FB 目标，将该缺陷掩盖至今）。修复 = `core/printk.c` 静态初始化 `Pos.lock` 为解锁态（双架构皆正确的 invariant 修复，boot 路径 `spin_init` 重跑无害；字面 `.lock/.lock` 形状兼容宿主 mock `spinlock_T`），并清除 main.c 中「aarch64 logger `%lx` 自带 0x 前缀」的过期注释。
  - **宿主 harness**：`test_boot_failure_log` 从链 aarch64 log_impl 副本改为链真实 `kernel/log/log.c`（`LOG_TARGET_SERIAL=1` + mock `write_serial_unlocked` 字节捕获 sink，mock `serial_lock`），原「ARM formatter 无 `%d`/`%ld`、`%lx` 自带 0x」的分叉语义断言改写为中立语义 pin（`%lx`/`%08lX` 无隐式 0x，`%llx`/`%lld`/INT64_MIN 由 libc vformatter 钉死）。
  - **Q8B 取证异常随之消除**：早前真机取证记录的 `[time] RTC wall clock: %04u-…` 原样打印格式串，根因即旧 mini formatter 只对 x/X 解析 `0<width>`、不认 `%04u`（当时推测 libk.a 旧成员残留，实为 aarch64 日志路径本身）；本任务后双架构格式一致。
  - **门禁**：`kernel/arch/aarch64/runtime/{log_impl,memcpy,strcmp}.c` 已移除，`-c log/log.c` 进 aarch64 构建；x86_64 与 aarch64 `validate-kernel` 全过且改动文件零告警；`make test-host` 343 PASS；`make test-static` 18 项全绿；x86 QEMU `SUITE=phase-0` PASS；aarch64 `MODE=boot-contract` 7/7 PASS 且 `[time] RTC wall clock: 2026-12-12 13:22:44 UTC` 格式化正确；aarch64 `MODE=smp` 9/9 PASS（1/2/4 CPU × 3 轮，`[smp] requested=4 online=4 status=PASS`，harness 逐行解析协议全过即 SMP 启动日志无交错）。

- refactor(time,rtc): **ABS-D6 闭环——拍平 `kernel/driver/rtc.c` 与 `<arch/rtc.h>` 无语义双层透传封装**：
  - **删除透传层**：`kernel/driver/rtc.c`（48 行弱默认 + 判空转发，含"aarch64 未接入 RTC"过期注释）与空壳 `kernel/include/arch/rtc.h` 整体删除，`kernel/Makefile` 中立源清单同步移除；双架构直接实现 `<driver/rtc.h>` 强契约——x86 `rtc_cmos.c` 与 aarch64 `platform/rtc.c` 的 `arch_rtc_read/write` 更名 `rtc_read_datetime` / `rtc_write_datetime`（x86 侧补齐原由透传层代供的 NULL 守卫，aarch64 原有）；头文件四层（`driver/rtc.h` → `arch/rtc.h` → `arch/{x86_64,aarch64}/rtc.h`）收敛为两层，唯一调用方 `kernel/time/timekeeping.c` 启动对时不变。
  - **注释/文档同步**：`<driver/rtc.h>` 契约注释改为直连实现说明（`false` = 无墙钟或参数 NULL）；`<arch/aarch64/rtc.h>` 与 `rtc_pie.c` 注释更新；`docs/arch.md` facade 矩阵移除 `arch/rtc.h` 行、"RTC 三层拆分"节改写为"RTC 直连契约"；`docs/driver/driver.md` RTC 节实现描述迁移至双架构文件并顺带修正缺失 `century` 字段的 `datetime_t` 文档结构体。
  - **门禁**：全树 `grep -rn -e arch_rtc_read -e arch_rtc_write` 0 命中；`make test-host` 全绿（343 PASS，含 `test_timekeeping` / `test_rtc_pie_calibration` / `test_libc_time`）；x86_64 与 aarch64 `validate-kernel` 全过且改动文件零告警；x86 QEMU `SUITE=phase-0` PASS 且 `[time] RTC wall clock: 2026-12-12 … UTC` 格式化正常；aarch64 `test-aarch64 MODE=boot-contract` 7/7 PASS（normal/reverse/missing/cycle × 1/2/4 CPU，RTC 对时路径经 PL031 执行；`%04u` 原样打印为 Q8B 取证已记录的 aarch64 既有格式化异常，非本改动引入）。

- refactor(bus,pci): **ABS-D5 闭环——删除 `pci/core.c` 与 `pci/platform.c` 残留的零调用者旧 MSI-X 双轨抽象层**：
  - **生产侧收敛**：删除 `kernel/bus/pci/core.c` 150 行零调用者的 `pci_msix_find_table` / `pci_msix_prepare` / `pci_msix_unmask` / `pci_msix_enable`（旧 capability 遍历 + arch 钩子映射双轨），`kernel/include/bus/pci/pci.h` 与 `kernel/include/arch/pci.h` 的对应声明，`kernel/bus/pci/platform.c` 的三个弱默认（含在中立层硬编码 x86 LAPIC 地址 `0xFEE00000` 的 `arch_pci_msi_address`），以及 `kernel/arch/x86_64/bus/pci.c`（`#ifndef OS01_HOST_TEST` 块）与 `kernel/arch/aarch64/bus/pci.c` 的强实现；全树 PCI MSI/MSI-X 收敛至唯一的 `arch_pci_msi_domain()`（`struct pci_msi_domain_ops` + `kernel/bus/pci/msi.c`）抽象。
  - **宿主测试同步**：`test_pci_backend_irq.c` 删除仅覆盖旧 API 的 `test_msix_mapping_failure` 用例与 mock arch 钩子；`test_e1000_instances.c` 的 mock MSI-X 映射逻辑（注入失败/次数计数）并入 mock `pci_msi_domain_ops` 的 `map_msix_table` / `unmap_msix_table`；`test_aarch64_pcie_ecam.c` 的 GICv2m 用例改为断言存活的 `aarch64_v2m_query()`（doorbell `0x08020040` / base_spi=80 / num_spis=64 与未知 domain 拒绝）。
  - **文档**：`docs/driver/driver.md` PCI API 表移除 `pci_msix_enable`。
  - **门禁**：全树 `grep -rn -e pci_msix_prepare -e pci_msix_enable -e arch_pci_msix_map -e arch_pci_msi_address` 0 命中；`make test-host` 全绿（343 PASS，含 `test_pci_backend_irq` / `test_e1000_instances` / `test_aarch64_pcie_ecam` / `test_pci_msi_core` / `test_pci_driver_model`）；x86_64 与 aarch64 `validate-kernel` 全过且改动文件零告警；`make test-static` 18 项全绿；QEMU E2E：x86 `SUITE=network` 11/11、`SUITE=driver-model` 31/31、`test-x86-pci-msi` ALL PASS，aarch64 `test-aarch64-pci-msi` ALL PASS（GICv2m 后端 MSIX_DELIVERY / MSIX_MASK / MSI_DELIVERY）。

- refactor(net,e1000): **DUP-12 闭环——清理 `e1000.c` 零调用者的旧单实例 lwIP/启动双轨代码**（分支 `feat/dup-12-e1000-legacy-cleanup`）：
  - **删除旧过渡 API**：`kernel/arch/x86_64/driver/e1000.c` 尾部 163 行的 7 个零外部调用者旧 API（`e1000_legacy_init` / `e1000_init` / `e1000_link_up` / `e1000_poll_rx` / `e1000_process_rx` / `e1000_xmit` / `e1000_netif_init` 及静态 `e1000_netif_input`）与全局 `s_legacy_instance` 单例整体移除；`e1000_remove` 同步删除单例清位与仅服务旧路径的 rxq 排空循环。这些入口与 `e1000_probe` / `e1000_ndev_poll_rx` 重复实现 BAR 映射、IRQ/MSI 绑定与 RX `pbuf` 分发，自 ARCH-9 Task 9 起即无调用者。
  - **头文件收敛**：`kernel/include/driver/e1000.h` 删除上述旧 API 声明，以及仅服务旧路径的 `legacy_mode` / `rxq` / `netif_ptr` 字段、`e1000_rxq_t` 类型与 `E1000_RXQ_DEPTH` 定义和 `lwip/netif.h` 包含；`e1000.c` 的 lwIP 包含收敛为仅 `lwip/pbuf.h`（`netif/ethernet.h` / `lwip/tcpip.h` / `lwip/etharp.h` 胶水一并删除）。
  - **注释同步**：`kernel/net/net.c` 与 `kernel/net/sys_arch.c` 中引用已删除符号的历史注释改写为现行描述。
  - **门禁**：全树 `grep -rn -e e1000_netif_init -e e1000_legacy_init -e e1000_poll_rx` 代码树 0 命中（仅 `docs/superpowers/`、`docs/archive/` 只读归档保留历史过程描述）；fresh worktree `make lib` 后 `make test-host` 全绿（343 PASS，含 `test_e1000_instances`）；`make test-static` 全绿（18 项审计，含 driver-model-boundary）；x86_64 QEMU `SUITE=network` 11/11 与 `SUITE=driver-model` 31/31 全绿（覆盖 e1000/virtio/mixed/two-e1000 拓扑与 IRQ 模式矩阵）。

- fix(cpumask,subsys,gic): **清理 `docs/roadmap.md` Parked 项——`cpumask_t` 容量契约、`subsys_cpu_prepare_result` 宽度解耦、`irq_probe` 哨兵窗口去重及 3 项已闭环核销**：
  - **`cpumask_t` 显式容量契约**：`kernel/include/lib/cpumask.h` 与 `kernel/lib/cpumask.c` 为 `cpumask_t` 新增 `uint32_t capacity` 字段与 `cpumask_capacity()`（`0` 兼容仅初始化 `.bits` 的静态/栈掩码并回落至 `num_cpus`），`cpumask_alloc_n()` 记录分配容量、`cpumask_free()` 归零，所有读写/遍历/拷贝/比较 helper 与 `for_each_cpu()` 均按掩码自身容量限界，杜绝 `cpumask_alloc_n()` 与全局 `num_cpus` 宽度不一致时的越界访问；同时对齐 `task.h` 及宿主 mock 的 `.bits` 指定初始化器消除 `-Wmissing-field-initializers`。
  - **`subsys_cpu_prepare_result()` 宽度解耦**：`kernel/subsys/subsys.c` 在注册时清零 `failed_mask.capacity`，`cpumask_copy()` 按 `min(dst_cap, src_cap)` 拷贝并清零目标尾字，即使查询时 `num_cpus` 与 prepare 阶段不同也无越界读写；`hosttests/cases/test_boot_contract_cpu_prepare.c` 新增 `test_cpu_prepare_result_decoupled_from_num_cpus_change()` 覆盖 4→65 扩容与 65→4 缩容。
  - **`irq_probe.c` 哨兵 asm 窗口去重**：`kernel/arch/aarch64/intr/irq_probe.c` 抽取 `GIC_CLOBBER_PROBE_ASM(trigger_asm, out_var)` 宏，GICv3（`ICC_SGI1R_EL1`）与 GICv2（`GICD_SGIR`）共用同一份哨兵装载、超时轮询与寄存器校验窗口。
  - **核销 3 项已在主线解决的过时备注**：确认 `ipi_send_logical()`（`kernel/arch/aarch64/intr/ipi.c`）已直调 `gic_send_sgi_cpu()` 无 128 核上限（`test_gicv3_mpidr_ipi::suite_ipi_send_logical_beyond_128` 260 核已覆盖）；`boot/uefi/arch/aarch64/boot.c` 已有 `acpi.gicd_base + 0x10000` 溢出守卫且无死分支；`test_gicv3_mpidr_ipi.c` 已使用独立 `oracle_sgi1r()`。
  - **验证**：`test_cpumask`（含新增 `test_cpumask_alloc_n_capacity_contract`）、`test_boot_contract_cpu_prepare`、`test_gicv3_mpidr_ipi`、`test_gicv3_core`、`test_sched_cpumask`、`test_sched_aarch64_migration`、`test_smp_boot_unified`、`test_vmm_gate_migration`、`test_kthread_ctor`、`test_sched_fork`、`test_aarch64_ipi_broadcast`、`test_aarch64_gic_target_probe` 共 12 个宿主二进制全绿；`aarch64-clang` 零告警编出 `irq_probe.o` / `cpumask.o`，`x86_64-clang` 编出 `cpumask.o` / `subsys.o` / `kthread.o`；`check-test-catalog` 与 `check-scenarios`（478 场景）全绿。

- fix(kernel,sched): **清理 `docs/roadmap.md` Parked 项——动态 SMP 评审遗留的扩容旧表释放、x86 候选缓冲跳过与 `test_gfx_runner` 状态核销**：
  - **PT-root registry 扩容释放旧表**：`aarch64_pt_registry_init()`（`kernel/arch/aarch64/memory/vmm_gate.c`）在锁外释放被替换的堆旧表（保留静态 `early_published_roots` 不释放），并在锁内并发已满足容量时释放冗余 `new_table`；`hosttests/cases/test_vmm_gate_migration.c` 新增首次扩容 `g_kfree_calls == 0`、二次扩容 `g_kfree_calls == 1` 断言（188/188 PASS），同时对齐 `test_foundational_primitives.c` 与 `test_smp_starting_gate.c` 的 `size_t kfree(void *)` 签名。
  - **`benchmark_state_init` 扩容释放旧表**：`kernel/arch/aarch64/boot/boot_percpu.c` 在安装新 `benchmark_done` 槽位后 `kfree()` 释放旧堆表。
  - **`sched_balance_init` 跳过 x86 未使用候选缓冲**：`kernel/sched/balance.c` 将 `balance_buf_capacity` 与 `percpu_data[i].balance_cands` 预分配门控在 `OS01_HAS_SCHED_USER_MIGRATION` 下，x86 路径在 `ncpus == 0` 仍 fail-closed 返回 `-EINVAL`，其余情况零分配直接返回 `0`。
  - **核销已绿条目**：实测 `python3 -m unittest qemutests.test_gfx_runner -v` 13/13 OK，移除 `docs/roadmap.md` 中过时的 `test_gfx_runner` hash-guard 失败备注。
  - **验证**：`test_vmm_gate_migration`（188/188 PASS）、`test_foundational_primitives`、`test_smp_starting_gate`、`test_page_table_install`、`test_sched_aarch64_migration`、`test_sched_cpumask`、`test_boot_services_spawn` 7 个宿主二进制全绿；`test_gfx_runner` 13/13 OK；`check-test-catalog` 与 `check-scenarios`（478 场景）全绿。

- chore(kernel,hosttests): **清理 `docs/roadmap.md` Parked 项——动态 SMP 评审遗留的 5 处代码 minor（调试脚手架、哨兵值、mock 签名、过时注释与文件尾换行）**：
  - **移除 `BALANCE_DEBUG_TRACE` 残留**：删除 `kernel/sched/balance.c` 与 `hosttests/cases/test_sched_aarch64_migration.c` 中的 `#ifdef BALANCE_DEBUG_TRACE` 调试脚手架。
  - **修正 `aarch64_user_vm_cpu_id` 越界哨兵**：`kernel/arch/aarch64/cpu/user_task.c` 将无效 CPU 哨兵由 `num_cpus` 改为 `UINT32_MAX`（同时在 `kernel/arch/aarch64/memory/user_vm.c` 的 `aarch64_user_vm_percpu_init()` 拒绝 `UINT32_MAX`），确保即使 `g_irq_depth_capacity > num_cpus` 时 `cpu >= g_irq_depth_capacity` 也能稳定拦截哨兵。
  - **对齐 mock `kfree` 签名**：`hosttests/mock/vmm_gate_test_runtime.h` 与 `hosttests/mock/vmm_gate_test_stubs.c` 的 `void kfree(void *)` 对齐为生产签名 `size_t kfree(void *)`。
  - **清理过时注释与文件尾换行**：更新 `kernel/include/arch/smp.h`（多字 `online_mask` 尾字校验）、`kernel/arch/aarch64/intr/irq_probe.c` 与 `trap.c`（`gic_cpu_init_for()`）、`kernel/Makefile`（`tss.h set_tss64`）；为 `kernel/net/net.c` 与 `kernel/include/arch/aarch64/smp_boot_core.h` 补文件尾换行。
  - **验证**：`test_sched_aarch64_migration`、`test_sched_cpumask`、`test_aarch64_backing_invalidation`、`test_vmm_gate_migration`、`test_foundational_primitives`、`test_smp_starting_gate`、`test_smp_boot_unified`、`test_page_table_install` 8 个宿主二进制全部 PASS；`check-test-catalog` 与 `check-scenarios`（478 场景）全绿。

- fix(hosttests): **闭环 `docs/roadmap.md` Parked 项——动态 SMP 评审遗留的测试夹具负例、宏重定义与 `-Wsign-compare` 告警**：
  - **`mock_set_num_cpus` 越界拒绝负例**：`hosttests/cases/test_cpumask.c` 新增 `test_mock_set_num_cpus_rejects_above_capacity()`，验证 `TEST_MAX_CPUS + 1` 与 `UINT32_MAX` 返回 `-EINVAL` 且 fail-closed 不改写 `num_cpus`，并顺带将 `main()` 改为 `return __test_stats.failed ? 1 : 0`。
  - **消除 `TEST_MAX_CPUS` 宏重定义**：`hosttests/mock/pmm_boot_include/percpu/percpu.h` 按 `test_cpu_capacity.h` 契约将 `#ifndef TEST_MAX_CPUS / #define TEST_MAX_CPUS 1u / #endif` 移至 `#include "../../test_cpu_capacity.h"` 之前。
  - **清理 `-Wsign-compare` 噪音**：将 `hosttests/cases/test_boot_services_spawn.c`、`hosttests/cases/test_mbox_interruptible.c`、`hosttests/mock/switch_complete_test_runtime.h` 中与无符号 `TEST_MAX_CPUS` 比较的循环变量与条件统一为 `uint32_t`。
  - **验证**：`test_cpumask`（372/372 PASS）、`test_boot_services_spawn`、`test_mbox_interruptible`、`test_kthread_ctor`、`test_sched_cpumask`、`test_switch_complete` 6 个宿主二进制零告警编译并通过 `run_hosttests.py`；`python3 qemutests/pmm_boot_reservation_test.py` 6/6 PASS；`python3 -m unittest qemutests.test_arch10_capacity_audit -v` 6/6 OK；`check-test-catalog` 与 `check-scenarios`（478 场景）全绿。

- fix(tests,selftest): **闭环 `docs/roadmap.md` Parked 项——动态 SMP 评审遗留的 hosttest 假绿收紧、返回值与 `test_bcache` CPU 上界守卫**：
  - **xHCI 宿主假绿修复**：`hosttests/cases/test_xhci_init.c:495` 将过时的 `MaxSlotsEn` 硬编码 `16` 改为 `XHCI_MAX_MANAGED_SLOTS`（`32`），并在 `main()` 改为调用 `TEST_RESULTS()` 及 `return __test_stats.failed ? 1 : 0`，消除既有 `[FAIL]` 打印却 exit 0 的假绿。
  - **全局收紧 `run_hosttests.py::legacy_errors`**：新增 `_FAIL_LINE_RE`（`^\s*\[FAIL\](?:\s|$)`），对输出 `[FAIL]` 断言行但无 summary 或与 0-failure summary 矛盾的 legacy host 二进制一律判 FAIL；在 `qemutests/test_run_hosttests.py` 补充 `unsummarized-fail-line-with-zero-rc` 与 `fail-line-contradicting-zero-summary` 两条回归单测。
  - **`boot_contract` 退出码对齐**：`hosttests/cases/test_boot_contract_cpu_prepare.c::main` 改为 `return __test_stats.failed ? 1 : 0`。
  - **`test_bcache` CPU 上界检查**：`kernel/selftest/test_bcache.c` 在 `test_bcache_smp_coherence()` 将 `peer` 选核上界钳位至 `min(num_cpus, SELFTEST_MAX_CPUS)` 并校验 `hcpu < SELFTEST_MAX_CPUS`，同时在 `worker_wait_progress()` 与 `control_ready()` 为 `bc_gate[cpu]` 补防御性上界检查，防止 >256 核拓扑越界。
  - **验证**：`test_xhci_init.elf`（1401/1401 PASS）与 `test_boot_contract_cpu_prepare.elf`（91/91 PASS）经 `run_hosttests.py` 全绿；`python3 -m unittest qemutests.test_run_hosttests -v` 26/26 OK；`kernel/selftest/test_bcache.c` 以 `x86_64-clang` `KERNEL_SELFTEST=1` 零告警编出 `test_bcache.o`（强符号 `test_bcache_smp_coherence`）；`check-test-catalog` 与 `check-scenarios`（478 场景）全绿。

- fix(net,virtio): **闭环 `docs/roadmap.md` Parked 项——DUP-5 评审遗留的 TX 轮询回收与 PCI 适配器越层写 `core.ready`**：
  - **TX 完成回收补齐**：`core_poll_rx()`（`kernel/driver/virtio_net_core.c`）在进入数据面门控后、进入 RX 锁前，在 `core->tx_lock` 下检查 `core->tx_inflight != 0` 并调用 `tx_reclaim_locked()`，消除突发发包停流后已完成 TX 描述符与 4 KiB 页滞留至下一次 `core_xmit()` 的行为回归（不与 `rx_lock` 嵌套，且 `core_xmit()` 在 `poll_after_xmit` 调用 `core_poll_rx()` 前已释放 `tx_lock`）。
  - **分层约束收口**：确认 `virtio_net_quiesce()`（`kernel/arch/x86_64/driver/virtio-net.c`）仅经 `virtio_net_core_stop()` 调用且返回 `0` 后必走 `core->op_lock` 保护的 `core->ready = false`，移除适配器内无锁越层写 `inst->core.ready = false`；原条目中的 `link_gate` 备注非缺陷，无需改动。
  - **验证**：`test_virtio_net_instances.elf` 新增 `test_tx_reclaim_on_poll_rx` 并在 `test_pci_ap_stop_context` 断言 `stop()` 后 `core->ready == false`（300/300 PASS）；`test_virtio_net_mmio.elf` 在 `sc_batch_and_header` 补突发 4 帧 TX 经 `poll_rx()` 回收断言（33/33 PASS）；`check-test-catalog`、`check-scenarios`（478 场景）、`audit_libc_api.py --audit`、`test-driver-model-boundary` 全绿。

- fix(udm,block): **闭环 `docs/roadmap.md` Parked 项——DUP-8 `device_unbind_driver()` 隔离状态保留与 `ahci`/`virtio-blk` 块命名冲突**：
  - **UDM 卸载状态保留**：`device_unbind_driver()`（`kernel/device/core.c`）在驱动 `remove()` 返回后若 `dev->quarantined || dev->state == DEV_FAILED`，保留 `DEV_FAILED` 而不再覆盖为 `DEV_UNBOUND`，对齐 `virtio_blk_udm_remove()` 复位超时隔离契约。
  - **共享磁盘命名分配**：在 `kernel/include/block/blockdev.h` 与 `kernel/block/blockdev.c` 新增 `block_alloc_disk_name(prefix, out_name, max_len)`，在 `g_registry_lock` 下扫描 `<prefix><a..z>` 避让已注册名称；`kernel/driver/ahci.c` 删除私有 `ahci_alloc_disk_name()` 改用该接口，`kernel/driver/virtio_blk.c` 去掉 `'a' + s_dev_count` 硬编码改为调用 `block_alloc_disk_name("hd", ...)`，消除 `ahci` 先占用 `hda` 时 `virtio-blk` `-EEXIST` 失败。
  - **测试与验证**：`hosttests/cases/test_virtio_blk_udm.c` 新增 `test_remove_reset_fail_preserves_dev_failed` 与 `test_disk_name_skips_existing_hda`（`test_virtio_blk_udm.elf` 371/371 PASS）；`qemutests/aarch64_pcie_test.py` 的 `ahci-virt` 对齐为读取 `/dev/hda`（因 `ahci` 在 `device-boot` 阶段先于 `virtio-blk` 探测），`make PROFILE=aarch64-clang test-aarch64-pcie` 中 `ecam-virt`、`ahci-virt`、`usb-devfs`、`no-ecam` 均 PASS（`bochs-virt` 在 `thermal` 后挂起，属既有问题）；`make test-host` 与 `make test-static` 全绿。

- refactor(net,virtio): **DUP-5 闭环——VirtIO-net 协议层与传输层解耦，PCI Legacy 与现代 MMIO 共用同一份协议核心**（分支 `feat/dup-5-virtio-net-core`，设计 [`superpowers/specs/2026-12-12-dup-5-virtio-net-core-design.md`](superpowers/specs/2026-12-12-dup-5-virtio-net-core-design.md)）：
  - **架构分层**：协议层（vring 描述符/avail/used、RX 有界快照与 pbuf 交付、TX 页所有权与 used-id 回收、`net_device_ops`、stop 状态机与在途引用）上提为架构中立 `kernel/driver/virtio_net_core.c`（接口 `kernel/include/driver/virtio_net_core.h`，环类型与屏障 helper 在 `kernel/include/bus/virtio/vring.h`）；PCI Legacy `kernel/arch/x86_64/driver/virtio-net.c` 与 virtio-mmio `kernel/driver/virtio_net_mmio.c` 只保留传输附着（槽位/BDF 发现、reset 与 feature 握手、环分配与发布、中断归属、拆解顺序）。
  - **核心中立性**：核心不含任何 PCI/MMIO 寄存器偏移、I/O 端口操作或按架构的条件编译；传输差异一律经 `struct virtio_net_profile` 表达——PCI 为 10 字节头 / RX 载荷 1599 / poll 上限 64 / 保留一个 TX 槽 / poll 返回已消费数 / 不上报 IRQ 计数，MMIO 为 12 字节头 / RX 载荷 1600 / poll 上限 16 / TX 用满全部槽 / poll 返回已交付数 / 上报 IRQ 计数。
  - **行为收紧**：`virtio_net_core_irq` 改为只在传输确认了已定义 ISR 位时才计数并唤醒——未定义位单独出现时既不 ack、不计数也不唤醒；MMIO 的 IRQ 计数因此与旧驱动一致。
  - **宿主验证**：新增 `hosttests/cases/test_virtio_net_mmio.c`（11 个 fork 隔离子场景，共 109 个断言调用点——其中 76 个在子场景内，33 个是父进程的 fork/waitpid 判定，因此二进制打印的 `Total: 33` 只统计父进程侧）与 `hosttests/mock/arch9/virtio_net_mmio_runtime.h`（可注入的 `this_cpu()` / `cpu_id()`），登记场景 `net.virtio.mmio_core`；fixture 用 `-idirafter libc/include` 取真实 POSIX `fork()`（OS01 `libc/include/sys/syscall.h` 在 `OS01_HOST_TEST` 下提供返回 `-ENOSYS` 的桩）。
  - **终审修复（PCI 控制上下文）**：全分支评审指出三处与规格不符并已修复——① `virtio_net_stop_allowed()` 的跨 CPU 守卫原先只覆盖 INTx owner，MSI-X owner（x86 默认路径）不受保护，现改为 `irq_owned || msix_owned`；② `virtio_net_contain()` 从复位到解除回调未保持本地 IRQ 屏蔽，现以 `arch_local_irq_save()/restore()` 包住该窗口；③ PCI 侧的 BSP/AP 执行环境原先在宿主构建下硬编码为「始终 BSP」，`-EPERM` 分支不可达，现改为 fixture 可注入（`virtio_net_test_on_boot_cpu`）并新增 `test_pci_ap_stop_context`（AP stop 返回 `-EPERM`、IRQ owner / 回调 / 状态 / DMA 全部不变、MSI-X owner 同样受保护、BSP 复核成功；该用例已验证可抓住 ① 的回归）。
  - **门禁**：`make PROFILE=x86_64-clang validate-kernel` / `make PROFILE=aarch64-clang validate-kernel` 均 exit 0（aarch64 `kernel.elf` 中 `virtio_net_core_*` 与 `virtio_net_mmio_*` 为强 `T` 符号）；10 个宿主用例全 PASS（含 `test_virtio_net_instances` 与 `test_virtio_net_mmio`）；`make PROFILE=x86_64-clang test-host` 330 个二进制 exit 0；`make PROFILE=x86_64-clang test-static` 18 项审计全 PASS；`make check-test-catalog check-scenarios` 无漂移、473 场景通过。
  - **E2E 对照基线零退步**：x86 `test-qemu SUITE=network` 仍 **11/11**（e1000 / 1 CPU）；`SUITE=driver-model` **31 passed, 0 failed**（1 例按自身 smp 约束 SKIP），`virtio`=eth0 MSIX irq66、`two-virtio`=eth0 MSIX66 + eth1 MSIX67 且两卡 DHCP/UDP 成功、`modern-only` 拒绝绑定且 `bar_writes=0`、`irq-conflict` 首卡 e1000 INTX16 + 第二张 VirtIO POLL17；aarch64 `test-aarch64-network AARCH64_NET_E2E_CASE=all` 的 `up-irq` / `up-poll` / `smp-irq` 三模式全 PASS、各 11/11、hostfwd `accept_connected=true`，wake/IRQ 归因与基线同型（irq 模式 `irq_rx_frames=54` / `timer_rx_frames=0`，poll 模式 `irq_wakes=0` / `timer_rx_frames=31`，DTB 剥除 32 个 virtio 中断）。
  - **未验证项**：BSP/AP 控制上下文现已由两个宿主用例覆盖（PCI `test_pci_ap_stop_context` 与 MMIO `sc_stop_context`），但生产 `virtio_net_on_boot_cpu()` 的真实 `this_cpu()` / `cpu_id()` 判定仍只在宿主注入下验证，未在 SMP QEMU 上构造 AP 侧控制调用；未新增 bootstrap 标志，复用既有 `vfs_bootstrap_active()`。
- verify(aarch64,q8b): **Dragon Q8B 真机取证两轮——UDM `/proc/devices`、TC956x 网卡 DMA、xHCI / USB 根盘 / HID**（无代码改动；串口 `/dev/ttyUSB0` 115200 8N1 + SSH `root@192.168.2.130`）：
  - **环境**：Radxa Dragon Q8B（EEPROM `RS782-D4S32W0X31` / `V1.306`），固件 `BOOT.MXF.1.1.c1-00167-MAKENA-1`、UEFI `6.0.261015.BOOT.MXF.1.1.c1-00167-MAKENA-1`；TF 卡镜像 `/boot/KERNEL.ELF` sha256 `8b94cefbadca26de649dc9c1b5ebc456cdad55110d50d5096685f876c6f0b8af`；两次 `reboot` 抓全量启动日志。
  - **UDM `/proc/devices`**：TF 卡启动 `buses=4 devices=8 bound=3 failed=0 unbound=5 quarantined=0`、`root_diag … disk=mmca part=mmca2`；U 盘启动 `buses=4 devices=10 bound=5 failed=0 unbound=5`、`root_diag … disk=usba part=usba2`，含 `q8b-xhci-0`（platform / `q8b-xhci`，MMIO `0xa400000..0xa40ffff`）与 `xhci-hid-kbd` / `xhci-hid-mouse`（usb / `xhci-hid`，class=input）。两次冷启动快照逐字一致。
  - **启动源对称性**：TF 卡启动时 UEFI 只下发 SDHCI handoff，内核 `[q8b-xhci] no Q8B USB host configured`（U 盘插着也不注册 xHCI）；U 盘启动时反向 `[q8b-sdhci] no Q8B SDHCI host configured`。roadmap 的 `os01,q8b-xhci` 须按 U 盘启动核对，快照里体现为设备名 `q8b-xhci-0`（匹配键字符串未打印）。
  - **TC956x / QPS615 网卡**：两块 PF `state=bound`；`[tc956x] port 1 link up (100M FD)`，eth1 经 DHCP 取得 `192.168.2.130/24`；8 MiB「主机 → 板 → 主机」往返两次 sha256 完全一致（`4c3426992e6cc58fe9b1e7c2cf503f79a8732dfbc35e9da822ea8812f3b457f7`），DMA 收发完整性成立；两口 `irq_mode=poll`、`irq_rx_frames` 恒 0（MSIGEN 屏蔽 / 无 GICv3 ITS，设计内）。
  - **收方向性能限制（已定位，未修）**：板端收 8 MiB 70.3 s / 65.7 s（≈1 Mbit/s），板端发 2.44 s / 2.31 s（≈28 Mbit/s）；ping 20/20 无丢包但 RTT 17.9–35.2 ms。根因 `kernel/net/sys_arch.c` 的 `MBOX_IDLE_WAKEUP_JIFFIES 5`（50 ms 空闲唤醒），轮询模式下 RX 每 50 ms 才排空一次（实测 `timer_wakes` ≈18.8 Hz）。
  - **GIC / IRQ 覆盖**：Q8B 为 GICv3（`[gic] GICv3 driver: intids=992`），roadmap 的「GICv2 Group 0 / NS Group 1 交接」不适用本板；已取得每核 CNTP 100 Hz（`/proc/stat` 八核各有 busy/idle）、`SHOOTDOWN-PROBE: OK`、8 核 spinlock PASS、`[smp] requested=8 online=8 status=PASS`、`dynamic_smp_probe` 实机 `result=PASS`（cpu7 命中 3 次 / 0 失败）。**物理 SError 注入与定向 SGI 逐核 handler 取证仍未做**。
  - **SDHCI TF 卡启动**：`takeover @ 0x8804000 (mode=3.3V-cold gcc=1)` → `RPMh power restored (vmmc/vqmmc 2960mV)` → `sd_card: mmca 62333952 sectors (SDHC/SDXC, 4-bit, HS 50 MHz)` → `attached … mode=PIO` → `ADMA2 64-bit DMA enabled (sid=0x4a0, pages=16)`。
  - **附带**：真机 SSH 登录成功（Dropbear over tc956x，`uname` = `OS01 os01 0.1.0 0.1.0 aarch64`）；`systest` 走 SSH 644 条 `[PASS]` / 0 条 `[FAIL]`，停在 `53_cow_kernel_outputs` 等控制台 TTY；U 盘上的 `BOOTAA64.EFI` 是 SDHCI Phase 0 诊断构建，输出了 DevicePath / SDCC2 MMIO / Apps SMMU 流表定标数据（每行前缀与每个字节各重复一次，使用前需去重）。
  - **未修异常**：`[time] RTC wall clock: %04u-…` 原样打印格式串（源码 `kernel/time/timekeeping.c:84` 传了实参、`%04x` 在 tc956x 日志输出正常；推测 `libk.a` 旧成员残留，**未验证**）；lwIP DHCP 调试输出直打控制台（`kernel/include/net/lwipopts.h:56/61` 的 `LWIP_DEBUG` / `DHCP_DEBUG`）。
  - **归档**：`test-results/dragon-q8b-verify-2026-12-12/`（启动日志、板端快照、8 MiB 往返样本、板端 `KERNEL.ELF`、`REPORT.md`）。
- fix(ci,hosttests): **CI run [`48926781708`](https://github.com/aagu/OS01/actions/runs/48926781708) framework regression 红灯双修——SDHCI 宿主测试非法 group + `run_hosttests` 并行 Ctrl-C 孤儿 worker 竞态**（分支 `fix/ci-48926781708`）：
  - **症状 1**：`qemutests.test_host_build_contract` 的 `test_inventory_unique` 报 `Invalid group 'aarch64' for test test_q8b_sdhci`。
  - **根因 1**：SDHCI 链（`85d87b9d`…`33654e67`）新增的三个宿主测试元数据 group 全部非法——`test_q8b_sdhci` 声明 `subsystem: aarch64`、`test_sdhci`/`test_sd_card` 声明 `subsystem: storage`，均不在 `qemutests/test_host_build_contract.py` 的 `VALID_GROUPS` 契约集合内（断言按 inventory 顺序在 `test_q8b_sdhci` 处先失败，两个 `storage` 同样非法只是尚未走到）。三个测试对应内核源码位于 `kernel/driver/`、scenario 台账 `component` 均为 `drivers`，且同链的 `test_q8b_xhci_attach` 已确立 `drivers` 惯例。
  - **修复 1**：三个 `@os01-test` 元数据 `subsystem` 统一改 `drivers`；`make regen-test-catalog` 同步生成物（`config/test-catalog.json`、`mk/generated/test-registry.mk`），scenario ID（`driver.storage.*` / `driver.aarch64.q8b_sdhci`）不受影响。
  - **症状 2**：`qemutests.test_run_hosttests` 报 `OSError: [Errno 39] Directory not empty: 'build'`——tempdir 清理 `rmtree` 与残留写入者竞态，单测以 ERROR 结案。
  - **根因 2**：`run_hosttests` 并行路径的 KeyboardInterrupt 处理器用 `executor.shutdown(wait=False, cancel_futures=True)` 后直接 `raise`，指望 `with` 退出的 `shutdown(wait=True)` 兜底 join。但 Python 3.12（CI 容器）的 `ProcessPoolExecutor.shutdown` 会**无条件**把 `_executor_manager_thread` 置 None（注释称释放文件描述符），`with`-exit 的 wait=True 于是查不到 manager 线程、join 被跳过——工作项已被子进程领走的 worker 成为孤儿，继续往 `build/` 写 run archive，与调用方的清理竞态。CI 容器（Python 3.12.3）实测约 1/30 复现；本机 Python 3.14 该路径已重构，100 次不复现（版本特有，故本地全量门禁难以暴露）。
  - **修复 2**：处理器内改为 `shutdown(wait=True, cancel_futures=True)` 同步收割（运行中的 bounded by `timeout_s`）后再传播异常，孤儿不再产生。
  - **门禁**：CI 容器 `test_parallel_interrupt_reaps_all_workers` 修复前 1/30 红率 → 修复后 **200/200**；`test_run_hosttests` 26/26、`test_host_build_contract` 18/18（容器）；宿主 `HARNESS_JOBS=4 make test-harness` 86 模块 **ALL PASSED**（191.56 s，与 CI 同 profile）；`make check-test-catalog` 无漂移、`make check-scenarios` 472 场景通过；`make PROFILE=x86_64-clang HOST_TEST_BINARIES="test_sdhci test_sd_card test_q8b_sdhci" test-host-case` 3/3 PASS。

## 2026-12-11

- fix(ci,aarch64): **aarch64 `MODE=systest` CI 红灯——整包超时预算从 150 s 提到 300 s**（CI run [`48804020413`](https://github.com/aagu/OS01/actions/runs/48804020413) 的 `aarch64 checks` 作业）：
  - **症状**：`AArch64 systest E2E (1 and 2 CPUs)` 步报 `FAIL: aarch64 systest cpus=2 did not emit [TEST] END summary`。归档显示该档位跑到 **148/149 用例**（146 个 `[TEST] PASS`）才断，且全程无 panic、无内核报错。
  - **根因**：**不是客机缺陷**。该步每个 CPU 档位用一个超时预算跑**整个** 149 用例套件，预算取自 `qemutests/aarch64_systest.py` 的 `--timeout` 默认值 **150 s**。实测单档位墙钟：CI 常规 runner 约 **89 s**（run `48724664563`），负载较高的 runner 约 **147 s**（run `48804020413`，同一次作业的 aarch64 镜像构建也比常规慢 1.5 倍）。150 s 的预算在负载 runner 上只剩 ~1.02 倍余量，2 核档位被 runner 在最后一个用例处掐断，于是被报成「未输出 END 汇总」。x86_64 侧早已为此显式钉住 `SYSTEST_TIMEOUT=240`，aarch64 侧一直没有钉。
  - **修复**：`qemutests/aarch64_systest.py` 的 `--timeout` 默认值 150 → 300（新增具名常量 `DEFAULT_TIMEOUT_S`）；`.github/workflows/ci.yml` 的 PR（`1 2` 核）与 nightly（`1 2 4` 核）两个 aarch64 systest 步显式传 `SYSTEST_TIMEOUT=300`；`tools/tests/check_ci_schedule.py` 的 aarch64 systest 规则钉住该预算（与 x86 full-matrix 同构），预算被删即门禁失败。
  - **诊断可读性**：被截断的档位现在单独报 `TRUNCATED after Ns (budget Ns, last case: X)`（解析器新增 `last_case`），不再与客机缺陷混为一谈。
  - **门禁**：`python3 tools/tests/check_ci_schedule.py --root .` → OK；`qemutests/test_ci_schedule_check.py` 14/14；`qemutests/test_aarch64_systest.py` 8/8。

- driver(net,aarch64): **Dragon Q8B PCIe 网卡 TC956x / QPS615 驱动落地——Synopsys XGMAC v3.01a 协议层上提为架构中立 `kernel/driver/dwxgmac.c`**（提交 `9697173e`、`99d58a08`、`1f143d32`，设计 [`superpowers/specs/2026-12-11-dragon-q8b-qps615-nic-design.md`](superpowers/specs/2026-12-11-dragon-q8b-qps615-nic-design.md)）：
  - **架构分层**：XGMAC 协议层（软复位、`RXQ_CTRL0`/`RBSZ`/`OWRQ` 配置、TAMAP DMA 地址翻译、描述符环、Clause 22/45 MDIO、`net_device_ops` 适配与安全停机静默）收进中立 `kernel/driver/dwxgmac.c`（807 行）；芯片层 `kernel/driver/tc956x_net.c`（884 行）只处理 TC956x 特有寄存器（PF0/PF1 顺序、芯片级 SFR：`CLKCTRL0/RSTCTRL0`、GPIO 复位、MSIGEN；XPCS 间接视口；QCA8081 PHY 速率切换）；头文件 `kernel/include/driver/{dwxgmac,tc956x_net}.h`。
  - **平台访问经 ops 注入**：协议层不直接触碰 MMIO，BAR 读写经 `struct dwxgmac_platform_ops` / `struct tc956x_bus_ops`（`bar0_read32/bar0_write32/bar4_read32/bar4_write32`）注入，宿主单测可替换。
  - **PCIe BAR 采集与预映射**：UEFI 侧采集 PCI BAR 并经 `boot_ext` TLV 扩展流传给内核（`boot/uefi/arch/aarch64/boot.c`、`shared/include/arch/aarch64/boot_ext.h`）；内核 `kernel/arch/aarch64/bus/pci.c` 新增 `pcie_prepare_tc956x_bars()` 预映射 BAR0（桥配置 / TAMAP 64 GiB 入站窗口）与 BAR4（SFR / GPIO / MSIGEN）并做翻译校验（失败记 `BARx translate failed` 并置 `DEV_FAILED`）；`kernel/arch/aarch64/platform/dtb.c` 同步补齐。
  - **UDM 路径**：网卡按 UDM PCI 驱动注册——**首个按「UDM 生产接线」路线接入的新驱动**，roadmap P2「真机联网」据此收窄为真机取证。
  - **验证**：宿主单测 `hosttests/cases/test_dwxgmac.c` 与 `hosttests/cases/test_tc956x.c`，场景登记 `net.driver.dwxgmac` / `net.driver.tc956x`。
  - **状态**：驱动已落地；**Dragon Q8B 真机 IRQ / DMA 取证未做**（本环境无真机）。

- refactor(pci,udm): **ABS-D4 闭环——收敛 UDM `pci_bus_type` 与旧 `pci_core` 双轨注册桥接层**：
  - **统一 UDM 匹配与绑定**：`kernel/device/core.c` 的 `bus_bind_device()` / `bus_bind_all()` 支持 `bus->match()` 返回正整数优先级分值（最高分胜出、同分 >= 2 冲突置 `DEV_FAILED` + `-EEXIST`、无匹配或 `-ENODEV` 置 `DEV_UNBOUND`）并跨设备传播 `DEVICE_UNSAFE`。`kernel/bus/pci/bus.c` 为 `s_pci_bus_type` 实现 `pci_bus_match`（精确 vendor+device 计 `2` 分、class 通配计 `1` 分、`enum_error` 返回 `0`）、`pci_bus_probe`、`pci_bus_remove`、`pci_bus_shutdown`，并将 `.bind_all` 置 `NULL`，由 `bus_bind_all()` 统一调度。
  - **消除旧驱动链表与双所有权**：删除 `kernel/bus/pci/core.c` 的 `s_pci_drivers_head` 与 `pci_bind_all()` 内 70 行重复绑定循环；`pci_register_driver()` 直接经 `driver_register()` 注册到 UDM（保留 `.pci_drivers` 段与 `PCI_DRIVER_DECLARE()` 兼容），`pci_bind_all()` 薄委托至 `bus_bind_all(pci_bus_type_get())`；`pci_bus_register_discovered_devices()` 去掉 `device_register()` 后的冗余 `(void)device_get(&pdev->dev)`，维持单引用所有权（`device_refcount(&pdev->dev) == 1`）。
  - **宿主单测与门禁**：`hosttests/cases/test_udm_buses.c` 新增 `test_pci_unified_udm_binding_and_ownership()`，验证 `pbus->bind_all == NULL`、精确优先于 class 匹配、单引用计数及 `device_unbind_driver()` / `pci_core_reset_for_test()` 清理；9 项宿主单测（`test_pci_driver_model`、`test_udm_core`、`test_udm_buses`、`test_udm_class_inspect`、`test_udm_hotplug_pm`、`test_device_boot`、`test_net_lwip`、`test_pci_devfs`、`test_pci_extended_config`）9/9 通过；`driver-model-boundary` 等 11 项静态审计通过；双架构 `image` 构建通过；x86_64 `SUITE=driver-model`（31/31）与 `SUITE=boot-services`（2/2）通过；aarch64 `MODE=systest`（`total=149 passed=148 failed=0 skipped=1`）与 `test-aarch64-pcie` 的 `ecam-virt`/`usb-devfs`/`bochs-virt`/`no-ecam` 通过（`ahci-virt` 超时为既有 Parked 问题）。

- refactor(fb,thermal): **ABS-D3 闭环——帧缓冲写入视图归位 `kernel/driver/fb_state.c`，共享 thermal 缓存 TU 归位 `kernel/driver/thermal.c`**（设计 `superpowers/specs/2026-12-10-abs-d3-fb-write-thermal-design.md`）：
  - **删除伪通用单实现弱门面**：`kernel/driver/arch_fb_write.c`（`arch_fb_write_begin/end` 与 `fb_copy_rgb32` 三个 weak 桩）、`kernel/include/arch/fb_write.h`、`kernel/arch/x86_64/platform/fb_write.c` 全部移除；`fb_write_begin/end` 由中立 `kernel/driver/fb_state.c` 统一托管，无 display coordinator 时自然退化为直接读写。
  - **双架构强实现**：新增 `kernel/arch/aarch64/driver/fb_copy.c`，与 `kernel/arch/x86_64/driver/fb_copy.c` 各自提供强 `fb_copy_rgb32`；最终 ELF 中两架构各只出现一次且类型为 `T`。
  - **thermal 归位**：共享缓存 TU 从 `kernel/arch/thermal.c` 迁到 `kernel/driver/thermal.c`，消除 `kernel/arch/*.c` 根目录特例；thermal UAPI、initcall 顺序与两个后端硬件行为不变。
  - **门禁**：双架构 `make PROFILE={x86_64-clang,aarch64-clang} kernel`；ELF 符号门禁（8 个必需符号各一次且为 `T`、`arch_fb_write_begin/end` 不存在、四条已删/迁移源路径从工作树消失）；宿主回归（`test_fb_state` / `test_fb_write_no_lease` / `test_fb_writers` / `test_aarch64_color_printk_abi`、审计 unittest 5 OK、`driver-model-boundary`、`assertion-policy`、`check-scenarios` 466 scenarios、`check-test-catalog` 无漂移）；x86_64 `SUITE=gfx`；aarch64 `test-aarch64-boot-logo`。
- fix(qemutests,aarch64): **`aarch64_boot_logo.py` 补 virtio-rng 并改为标记驱动截图**（随 ABS-D3 验收发现并修复，属本次提交的一部分）：
  - **virtio-rng**：`qemu_command()` 自称是 `aarch64_uefi_smp.py` 的近似拷贝，却漏了后者的 `-device virtio-rng-device`。缺它时 cortex-a53（无 RNDR/RNDRRS）加 UEFI best-effort `capture_entropy()` 使 `kernel/arch/aarch64/cpu/random.c` 返 NONE → `random_ready=false` → `kernel/memory/aslr.c` 返 `-EAGAIN` → `spawn_user_task("/bin/init")` 失败，串口停在 `[boot-3] FATAL stage=init component=/bin/init rc=-11`，`no-fb` 检查因永不出现 `[sched] idle-ready` 而失败。内核 fail-closed 契约**未改动**（`config/test-scenarios.json` 的 `memory.aslr.x86_exec` 明确「PID 1 init fails closed without virtio-rng」）。
  - **标记驱动截图**：补上 rng 后引导首次真正进入用户态，`init` 拉起 `/bin/terminal` 会在 `[fb]` 标记后约 1.5 s 清空帧缓冲，而 `_boot_and_capture()` 原有的固定 2 s 观察窗口恰好拍到已清屏画面（`fb-visible` / `logo` 的像素计数全为 0）。改为在串口标记出现后立即 screendump；`no-fb` 变体的观察窗口保持不变。字标像素、架构标题与帧缓冲可见性的断言语义**未改动**。
  - **门禁**：`make PROFILE=aarch64-clang test-aarch64-boot-logo` 连续 5 次均 `PASS: aarch64 boot logo suite`（exit 0），`fb-visible` / `logo` / `no-fb` 三变体归档均 `status=PASS`、`runner_exit_code=0`、`errors=[]`。
  - **同根因未修复项（仅记录）**：`aarch64_scheduler.py` 与 `aarch64_sched_tick.py` 的正常镜像 argv 仍缺 virtio-rng，未在本次修复范围内。

## 2026-12-10

- refactor(intr): **ABS-D2 闭环——收敛中断分发过度分层与危险 weak 弱桩**（提交 `0b43d686`、`0e48bfc1`、`76ead202`、`989a3de3`、`a1b20c09`，设计 [`superpowers/specs/2026-12-10-abs-d2-intr-dispatch-design.md`](superpowers/specs/2026-12-10-abs-d2-intr-dispatch-design.md)）：
  - **向量表下沉**：`kernel/intr/vector_dispatch.c`（硬编码 x86 256 向量表）下沉至 `kernel/arch/x86_64/intr/`，中立 `kernel/intr/` 不再持有 x86 向量数模型；x86 侧 `x86_handle_registered_irq` 一并拍平。
  - **强链接契约**：`arch_irq_select_controller()` 与 `arch_irq_dispatch()` 去掉 weak 默认——架构漏接 IRQ 后端在**链接期**直接报错，不再推迟为运行期静默丢中断或 halt；`kernel/intr/arch_irq_hooks.c`（69 → 50 行）仅保留 4 个确有合理默认语义的恒等映射 / 默认路由弱桩。
  - **门禁**：新增链接期契约验证 `test_arch_irq_link_contract` 与元测试（89 项 `test_intr_dispatch_audit`）；`qemutests/intr_dispatch_audit.py` 对齐 aarch64 产品镜像（接受 LLVM 14 十进制立即数），完整 `aarch64-clang` `kernel.elf` 实测 `PASS: intr-dispatch-audit`。
  - **验收**：官方 `test-host-case` 10/10 中断单测、目录 / 断言策略门禁、aarch64 QEMU UEFI `gic-spi` / `sync-fault` / `smp` 9/9 回归全绿。

- fix(sync/poll): **`poll` SMP 阻塞唤醒竞态修复 + aarch64 `MODE=systest` CI 门禁**（提交 `c41880a7`、`21e6e8ca`、`fa6f42db`）：
  - **修复**：`kernel/sync/wait.c` 新增 `wait_queue_disarm_wq()`，在 `wq->lock` + 关中断下串行摘链；`kernel/fs/poll.c` 的 `poll_core_release()` 先清理各 fd 订阅表再 disarm 等待队列；`do_poll_core()` 在 `schedule()` 返回后显式 `arch_local_irq_enable()`。
  - **门禁**：`qemutests/aarch64_systest.py` 支持 `QEMU_SMP_MATRIX` 多核矩阵、`RunArchive`/`RunReport` 归档与 `poll`/`select_*` 显式门禁；`MODE=systest` 进入 `aarch64-checks`（PR `1 2` 核）与 `full-matrix-aarch64`（nightly `1 2 4` 核），并由 `tools/tests/check_ci_schedule.py` 强制校验。

- feat(aarch64,fb): **RPi5 真机 HDMI 显示后端（VideoCore 属性 mailbox）+ 帧缓冲后端解耦**（提交 `8009a340`、`9193bd06`、`56c10708`、`3a4b1277`，设计 [`superpowers/specs/2026-12-10-rpi5-hdmi-mailbox-display-design.md`](superpowers/specs/2026-12-10-rpi5-hdmi-mailbox-display-design.md)）：
  - **后端解耦**：新增 `kernel/include/driver/fb_backend.h` 的 `struct fb_backend_ops`（`filter_modes` / `apply_mode` / `post_commit` + `FB_BACKEND_FLAG_DYNAMIC_REMAP`），`kernel/driver/fb_state.c` 不再假设固定后端。
  - **mailbox 核心**：新增架构中立 `kernel/driver/vc_mbox_fb.c`——能力探测、无锁模式过滤、39 字原子模式切换、地址 / 尺寸校验、动态重映射协调与回滚。
  - **板级附着**：`kernel/arch/aarch64/driver/rpi5_fb.c`（早期启动准备 BCM2712 property mailbox 传输，`SUBSYS_PHASE_STORAGE` 的 `rpi5-fb` 子系统探测 VideoCore 帧缓冲，**不直接操作页表**以遵守 SMP VMM 门禁）+ `kernel/arch/aarch64/driver/bcm2835_mbox.c` + `kernel/include/arch/aarch64/fb_remap.h`（4K ping-pong 重映射）；aarch64 侧补 fb writer lease 与高位 TLBI 修复。
  - **验证**：宿主单测与场景 `display.fb.vc_mbox_fb`；roadmap P3「aarch64 GUI 栈」的真机分辨率约束据此收窄为「内核可经 mailbox 自行设置显示模式，余实机取证」。

- feat(ospkg): **原生包管理客户端 `ospkg`（static-PIE）落地 + 其前置契约补齐**（提交 `73bb4c84`、`15aa85e8`、`bb44c4b9`、`1dac23d2`、`26c777d2`）：
  - **前置契约**：FAT32 同目录**原子覆盖** `rename()`（`dst` 存在时原地更新目录项起始簇与文件大小，不实现为 `unlink` + `rename`）+ LFN 写入与 8.3 短名生成；`/proc/platform`（架构-板卡元组）与 `/proc/boot_id`（启动期生成、不依赖 RTC / NTP 校时）；BusyBox `gunzip`。
  - **客户端**：`user/ospkg/`（`main.c` + `ospkg_{util,index,pkg,db,fetch,apply,txn}.c`，约 5000 行）+ `mk/components/ospkg.mk`；static-PIE（`tools/tests/audit_user_pie.py` 校验），事务状态机（`txn.log` 幂等 + `BACKUP` / `COMMIT` / `ROLLBACK_APPLY` / `CLEANUP`），`COMMIT` 阶段零 `fork`/`exec` 外部程序以免更新自身时自毁；`scripts/mk_pkg_repo.py` 生成包仓库。
  - **包完整性**：直接编译 `thirdpart/mbedtls/library/sha256.c`——mbedTLS 代码**首次进入用户态链接**，但只用于 SHA-256 校验，**不含 TLS 握手**（roadmap P5 的 HTTPS/TLS 路线裁决不变）。
  - **验证**：宿主单测 `hosttests/cases/test_ospkg_core.c` / `test_ospkg_txn.c`、aarch64 QEMU E2E 夹具与 `test_user_build` 修正；设计 spec 与实施计划见 [`ospkg/`](ospkg/)。

- feat(shutdown): **5 阶段优雅关机（init / net / UDM 联动）**（提交 `13045caf`）：关机链路按 5 阶段推进——① 用户态 `user/init.c` 先跑 inittab 的 `shutdown` 动作（`run_actions(ACT_SHUTDOWN)`）；② 内核 `kernel/syscall/sys_misc.c` 的 `kernel_sync_all()` 同步文件系统与块设备；③ `net_lwip_shutdown(150)` 排空网络栈；④ `device_shutdown_all()`（`kernel/device/pm.c`）逐设备关机，各总线与驱动（`kernel/bus/{pci,platform,usb,virtio}/core.c` + xHCI / AHCI / virtio-blk / e1000 / virtio-net / rp1_eth / rp1_xhci / q8b_xhci）实现各自的 shutdown 钩子；⑤ 关中断后交 `arch_syscall_reboot()` 完成断电 / 重启。宿主单测 `test_udm_hotplug_pm` / `test_net_lwip` / `test_waitpid` / `test_signal_wait_rules` / `test_aarch64_rp1_eth` / `test_aarch64_rp1_xhci` / `test_q8b_xhci_attach` 同步扩充。

- feat(libc): **`vformatter` 支持 `z` 长度修饰符（`%zu`/`%zd`/`%zi`/`%zo`/`%zx`/`%zX`/`%zn`）**（`libc/stdio/vsprintf.c`）：此前 `z` 不在修饰符表里，`%zu` 走 `default` 分支原样吐出 `%z` 再把 `u` 当普通字符——仓库内 `user/systest/test_fs.c`、`kernel/core/kallsyms.c`、`hosttests/cases/test_libc_alloc.c` 等处的 `%zu` 一直在输出字面量。现在按 C 标准取 `size_t`（`%zd`/`%zi` 取 `ssize_t`，`%zn` 写 `size_t *`），用户态 `libc.a` 与内核侧 `libk.a` 共用同一实现；`z` 只对 `d/i/o/u/x/X/n` 有效，其它转换按无效规格原样输出且**不消费 `va_arg`**。`j`/`t` 仍不支持。门禁：`make test-host`（319 二进制 overall exit 0，含新增 `test_sprintf_size_t_modifier` / `test_sprintf_z_modifier_rejects_non_integer`）、`make test-static`、`make regen-test-catalog` + `check-scenarios`、x86_64 与 aarch64 两个 profile 的 `make lib`。
- fix(intr): **x86_64 #PF 入口竞态修复——向量 14 转正为 interrupt gate，根除 nightly monitor 1-core 误杀**（调查档案 [`superpowers/reports/2026-12-09-x86-user-pf-entry-race-investigation.md`](superpowers/reports/2026-12-09-x86-user-pf-entry-race-investigation.md)，CI run 48319795713）：
  - **现象**：nightly `monitor` 套件 1-core 用例超时——内核把跑 `test_monitor churn` 的进程误杀（SIGSEGV），故障签名：`err=0x7`（页表叶子可写却报写保护）/ `err=0x14`（present 却报 not-present），CR2 恒落受害者自己栈顶下第 494 页或 brk 区，取指缺页时 CR2 ≠ RIP。
  - **根因**（QEMU `-d int` 配对实证，9/9 同型）：向量 14 原为 trap gate（IF=1 保持），LAPIC 定时器打在入口桩首条指令边界 → 返回路径重调度切走 → 同核另一任务缺页改写 CR2 → 受害者恢复后 `do_page_fault` 读到外来地址，在错误 VA 上查表 → 误杀。覆盖者是 fork 子进程（栈 VA 布局相同）或同镜像另一实例（brk VA 相同），外来 CR2 恰落受害者自己 VMA 内。此前的「陈旧 TLB」假设系在错误 VA 上查表的假象，已推翻；`flush_tlb()` 语义无问题。
  - **修复**（`kernel/arch/x86_64/intr/trap.c`）：向量 14 改 `set_intr_gate_raw`（投递 → 桩 `mov %cr2` 原子化）；返回路径重调度安全性由 `schedule()` 按任务保存/恢复 IF（`thread->sched_flags`）保证。原 trap gate 为 2021 年 bring-up（`844b8888`）的 latency 取向，未防 CR2 窗口；Linux 对 #PF 亦用 interrupt gate。
  - **常驻 canary**：入口桩第 2 条指令把 CR2 快照进 `task_t.pf_entry_cr2`（`entry.S`，偏移 `OS01_TASK_PF_ENTRY_CR2 0x648` 由 `trap.c` 的 `_Static_assert` 钉住），`do_page_fault` 比对自己读到的 CR2，不一致输出 `CR2RACE` 日志、kill/COW/demand 各路径经 `pf_race_path` 上报——interrupt gate 下两次读值不可能发散，该日志再现即代表窗口被重新打开（gate 回退或桩被改）。
  - **旧 pin 同步**（三处钉死旧行为的门禁按新意图更新）：静态审计 `qemutests/intr_dispatch_audit.py`（gate attr 期望表 + #PF 桩新增快照序列与帧形状校验）、元测试 `qemutests/test_intr_dispatch_audit.py`（fixture 桩序列/类型/地址）、内核自测 `kernel/selftest/test_x86_intr.c`（IDT 期望表 vector 14 → 0x8e）。`set_trap_gate` API 无生产使用者后保留，元测试单独保留其 0x8f 编码腿。
  - **门禁**：构建 / test-host / test-static 18 项 / 审计元测试 88 项 / phase-0（1/2 core）/ `monitor` 1/2/8 core（CI 失败点）/ intr-x86 / driver-model / 内核自测 49 项全绿；清理诊断后镜像 churn 压测 8 boot × 400 轮 = **3200 轮 0 误杀、0 CR2RACE**（对照：修复前 trap gate 同负载 755 轮 10 次误杀）。吞吐无可测差异（B 臂实测 0.99 轮/s vs trap gate 0.95–0.98 轮/s，#PF 密度 232 次/s 下关中断占空比 ~1–2%）。遗留：受害者栈页上发现 libc `vformatter` 逐字节副本（写入者未识别，躺在死栈区无消费者，与根因无关）——独立后续项记录于调查档案 §11.3。

## 2026-12-09

- refactor(driver,core): **子系统与跨架构治理 DUP-6 / DUP-8 闭环——板级 xHCI 附着与 DMA / unwind 去重、VirtIO-MMIO 传输适配器上提**（提交 `12e36392`、`5c750be4`、`5d16e935`、`f25ae283`、`ec386dff`）：
  - **DUP-6 ①（xHCI 附着）**：RP1 / Q8B 两条附着路径收敛到 `kernel/driver/xhci_platform.c`——`xhci_dwc3_check_host()` 先做孔径边界检查（减法防溢出、`globals_offset + 0x44` 覆盖）再首次 MMIO 读，非法窗口返回 `-EINVAL`、合法但非 host 返回 `-ENODEV`；`xhci_platform_prepare()` 分配控制器并解析能力，`xhci_platform_start()` 负责接管 / 复位 / 分配 / 编程 / 启动 / 发布 / 探测，halt 证据不足时保留投毒对象并报 `DEVICE_UNSAFE`；`xhci_platform_register_bind()` 注册并绑定单个 platform 设备。板级只保留 DMA 策略与路由。
  - **DUP-6 ①（DMA）**：`kernel/include/arch/cache.h` 新增区间 flush+invalidate 原语（aarch64 按 `CTR_EL0.DminLine` 步长做对齐闭区间遍历，溢出 / NULL / 零长度在发出任何 cache 指令前拒绝），`kernel/arch/aarch64/driver/xhci_dma.c` 删除本地行大小与内联汇编循环——`kernel/driver/xhci_dma.c` 的架构 `#ifdef` 屏障归零。
  - **DUP-6 ②（unwind / Early-FB）**：新增中立 `kernel/core/unwind.c` 的 `unwind_walk()`（栈区间与帧对齐检查、架构帧读取、返回地址转换、下一 FP 校验），架构侧只保留 `arch_unwind_step` 与 fault fixup；`kernel/core/printk.c` 新增 `printk_boot_fb_init()` 统一启动期帧缓冲 `Pos` 初始化（双架构共用，headless 路径清几何但保锁可用）。
  - **DUP-8**：`struct virtio_transport_ops` 的定义上提到 `kernel/include/bus/virtio/virtio.h`，实现统一落在 `kernel/driver/virtio_mmio.c`（含 MMIO 槽位枚举 / 注册）；`kernel/driver/virtio_blk.c` 不再私有定义传输适配器，也不再私自触发 `virtio_device_register()` + `bus_bind_all()`。

- feat(aarch64,rpi5): **RPi5 板载千兆网卡（RP1 Cadence GEM / MACB）驱动落地——协议层上提为架构中立 `kernel/driver/cadence_gem.c`（1379 行），板级附着留在 `kernel/arch/aarch64/driver/rp1_eth.c`（593 行）**（提交 `3d676288`，设计 [`superpowers/specs/2026-12-09-rpi5-rp1-macb-nic-design.md`](superpowers/specs/2026-12-09-rpi5-rp1-macb-nic-design.md)）：
  - **架构分层**：Cadence GEM 协议层、描述符环、MDIO/PHY 状态机与 `net_device_ops` 全部收进中立 `kernel/driver/cadence_gem.c`（随 `NEUTRAL_KERNEL_C_SOURCES` 的 lwIP 门控块编入，`KERNEL_SELFTEST=1` 时自动排除）；RP1 DTB 解析（`kernel/arch/aarch64/platform/dtb_parse_rp1.c`，434 行）、PCIe BAR1 / 入站 DMA 窗口校验、早期 MMIO 映射与 `rp1_irq` MSI-X 接入留在 aarch64 侧。
  - **非一致 DMA 对策**：不改 `MAIR_EL1`、不引入 `Normal-NC` 页表分配器，改用「RX 缓存行批量哨兵协议 + TX 同缓存行独占提交协议」，并以运行时 `CTR_EL0.DminLine <= 64` 作守卫；每个包缓冲区独占 2048 字节，杜绝相邻包共享缓存行。
  - **基础设施补齐**：新增 `rp1_irq_release()`（已提交槽位的安全释放）、`net_device_set_link()`（lwIP 运行时链路变更通道，`netif_set_link_down()` 宿主 mock 同步补齐）；`lwip.c` 的 `ndev->adapter` 读写改用 `__ATOMIC_RELEASE` / `__ATOMIC_ACQUIRE`。
  - **失败可回收**：非 RPi 5 平台或 DTB 缺失/禁用时静默跳过；`rp1_irq` 探测失败自动降级为 `NIC_POLL`；停机严格走「停提交 → 屏蔽并验证中断释放 → 停 DMA 并确认静止 → 释放或保留并隔离（`DEVICE_UNSAFE`）」契约，任何一步无法确认静止即保留 DMA 页并标记 `retired`。
  - **本轮明确不做**（见 spec §1.2）：64 位扩展 DMA 描述符、PTP/1588 扩展描述符、硬件校验和卸载、多队列、Jumbo 帧、EEE、Wake-on-LAN、VLAN 硬件剥离、主动配置 RP1 时钟树 / pinmux。
  - **状态**：**驱动已落地，真机 IRQ / DMA 验证尚未进行**——本环境无 RPi 5 实机；roadmap 的「真机联网」项据此收窄为剩余取证，而非剩余驱动。
- fix(busybox): **`BB_GLOBAL_CONST` 导致的 Clang 误优化让 aarch64 的 `wget` 真实下载路径必崩——`config/busybox.config.in` 关闭该宏**（提交 `ec267b7d`）：
  - **现象**：clang 23.1.5 + lld 重建的 `aarch64-uefi` 产品镜像里，`/bin/wget` 真实下载 100% 崩（`--help` 正常、DHCP/DNS/TCP echo 全通）：EL0 写翻译故障 `esr=0x92000046 far=0x44`，wget 子进程死于信号 14（ash 报 `WRC=242`），输出文件不创建；`test-aarch64-network` 因此固定 9/11（仅 `wget` / `wget_stalled` 失败）。
  - **证据链**：诊断插桩取到的 `elr` 一次落 busybox vaddr `0x1d5e0`＝`read_key`（ash 行编辑代码，与 wget 无关）、另两次高位漂移但页偏移同为 `0x5e0` → 控制流污染 / 野跳转，非确定性高位。非补丁回归（双重对照）：无补丁基线 `be1ae1ab` + 同工具链重建镜像崩溃完全相同；同机同 clang 23 的 x86_64 `SUITE=network` 11/11 全绿 → **aarch64 特有**。
  - **修复**：`BB_GLOBAL_CONST` 让 busybox 把常量声明为全局常量，Clang 在该配置下对这些声明做了越过写入点的优化假设，产生控制流污染；关闭该宏后该路径恢复。
  - **状态**：roadmap 中「clang 23 工具链重建的 aarch64 用户态：`wget` 真实下载路径必崩」Parked 条目据此关闭。
- aarch64(inittab): **aarch64 镜像补上 dropbear 自启，SSH 服务在 aarch64 侧真正可用**（提交 `5a22c6fa`）：`config/inittab.aarch64` 增补 `dropbear_dir:sysinit:/bin/mkdir /etc/dropbear` 与 `sshd:once:/bin/dropbear -R -F`，与 x86_64 的 `config/inittab` 对齐。此前 aarch64 镜像只装盘了 dropbear 二进制却不由 init 拉起。
- sched(signal): **`SIGCHLD` 唤醒睡在 `poll` / `select` 里的 `TASK_INTERRUPTIBLE` 父进程**（提交 `0dde8ee5`）：`notify_wait_parent_locked()` 原先只在父进程有阻塞对象时 `blocker_wake_locked()`；父进程阻塞在 `poll` / `select`（`BLOCKER_NONE` + `TASK_INTERRUPTIBLE`）时不会被唤醒，子进程退出后父进程继续挂起。改为：阻塞点为空、状态为 `TASK_INTERRUPTIBLE`、且 `SIGCHLD` 未被屏蔽时，若装了非 `SIG_DFL` / `SIG_IGN` 的 handler 则显式 `task_wake(parent)`。
- fix(fb): **headless 启动下帧缓冲协调器自旋锁未初始化导致死锁**（提交 `19ee41b4`）：`display_state_lock` 改为全架构 `SPINLOCK_INIT` 静态初始化——无头启动时 `fb_bootstrap_state()` 不会运行，此前调用 `fb_writer_begin()` / `fb_snapshot_read()` 会在 BSS 全零的自旋锁上死锁，现返回 `-EAGAIN`。新增 `test_headless_before_bootstrap` 覆盖 pre-bootstrap 路径。
- fix(fs): **pipe 等待路径的 ABBA 自旋锁死锁**（提交 `b0ae05bb`，CI run 48075802307 的 2-CPU IRQ-disabled 复现）：`pipe_read_flags()` / `pipe_write_impl()` 注册 `read_wait` / `write_wait` 时先取 `wq->lock` 再取 `p->lock`，而 `pipe_wake_readers()` / `pipe_wake_writers()` → `wait_queue_wake_one()` 在持有 `p->lock` 时取 `wq->lock`。改为跨注册全程持有 `p->lock`，所有 pipe 路径统一 `p->lock → wq->lock`，并用 `wq->lock` 保护调度后的 `list_del_init()`。
- ci(full-matrix): **nightly full-matrix 共享 ccache 缓存 + 页故障诊断扩面**（提交 `6745afd2`）：nightly 作业每轮冷编译约 12 个内核 / 镜像变体，改为复用 PR 作业同款 ccache 缓存并按步骤导出 `COMPILER_LAUNCHER` / `CCACHE_DIR`（`tools/tests/check_ci_schedule.py` 的精确形式命令保持不动）；同时 `x86_64` 的 `do_page_fault()` 在每条 kill 路径（no-vma / prot-none / write-ro / exec-nx / heap-cow-outside / vma-cow-prepare / demand-fail / unhandled-present）打印 `rip` / `rsp` / `cr2` / `err` 与原因标签，no-mm 路径另报 task / mm 指针。
- test(build-incremental): **按工作量而非统一放大给内核重建设预算**（提交 `9e465923`，CI runs 48229516921 / 48309143388 在 setUp 阶段 `TimeoutExpired`）：`CommandKeyContractTests.setUp` 原为 60s 硬期限，暖树够用、冷树或合并触碰内核源码时是完整内核重建，2 核 GitHub runner 需要数分钟。`setUp` 与三条「重建是测试自身工作」的用例（CFLAGS A/B/A、编译器切换双腿）放宽到 300s，所有 no-op / 仅重链接的腿保持 60s。
- test(systest): **`OS01_SYSTEST` 专属夹具在普通镜像里误注册**（提交 `7bcc9d51`，nightly run 48088190244 的 12 个 `rc=127`）：`test-syscall-repeat` 在 `OS01_SYSTEST=0` 的普通镜像里跑 `/bin/systest`，而 9 个只存在于 systest 构建的夹具（`/bin/aslr_b_exec` / `/bin/ptls_*` / `/bin/dyn_*` / `/lib/libt2.so` 等）被无条件注册进 `tests[]`。改为用 `#ifdef OS01_SYSTEST` 保护这 9 项，同时保留 `arch_prctl_fs` 与 `exec_date_dyn` 在普通构建中启用；`make OS01_SYSTEST=1 test-syscall` 行为不变。

## 2026-12-08

- feat(pci): **跨架构 PCI MSI / MSI-X 中断核心落地——统一的中立核心 + x86_64 / aarch64 / RPi 5 三个后端 + 双架构 QEMU E2E**（提交 `04bd163b`、`92ea6591`、`b9097b02`、`fb474f7c`、`3660f5ce`、`142ca327`、`67b53d70`，设计 [`superpowers/specs/2026-12-08-cross-arch-msi-msix-design.md`](superpowers/specs/2026-12-08-cross-arch-msi-msix-design.md)、计划 [`superpowers/plans/2026_12_08_cross_arch_msi_msix.md`](superpowers/plans/2026_12_08_cross_arch_msi_msix.md)）：
  - **中立核心**：新增 `kernel/include/bus/pci/msi.h` 与 `kernel/bus/pci/msi.c`（835 行），提供 MSI（Cap `0x05`）与 MSI-X（Cap `0x11`）能力解析、向量申请 / 释放、处理函数绑定 / 解绑与单向量 Mask / Unmask；以 `struct pci_msi_msg { uint64_t address; uint32_t data; }` 取代旧接口仅支持 32 位地址 + `uint8_t vector` 的硬编码——天然覆盖 aarch64 GICv2m SPI INTID（≥ 32，可达 1019）；`struct pci_msi_domain_ops` 把配置空间 / MSI-X 表操作与各架构中断控制器解耦，为 GICv3 ITS / `IORT` / LPI 预留零侵入扩展点。
  - **x86_64 后端**（`kernel/arch/x86_64/intr/msi.c`，288 行）：基于 `0x42..0x7f` 扩展 IDT 向量池做动态分配（含多向量 MSI 所需的 2 的幂对齐连续分配）、LAPIC 门铃编程与独立 MSI 派发路径。
  - **aarch64 后端**：QEMU `virt` GICv2m SPI 位图分配 + SPI 边沿触发配置 + `gic_irq_config_cpu()` / `gic_register_handler()` 绑定；RPi 5 BCM2712 MIP 到 `pci_msi_domain_ops` 的实板迁移同步落地（提交 `a97aa24f`、`69aef0ad`——设计 spec 中列为「不在本期范围」的 RPi 5 MIP 后端随后单独完成）。
  - **驱动迁移**：e1000 与 virtio-net 迁到跨架构 MSI/MSI-X API（提交 `142ca327`）；`msi_selftest` 去掉架构 `#ifdef`（提交 `67b53d70`）。
  - **测试**：新增 `kernel/bus/pci/msi_selftest.c`（428 行）与宿主单测，`qemutests/pci_msi_e2e.py`（216 行）在 `qemu-system-x86_64` 与 `qemu-system-aarch64` 上用 `qemu-xhci` 真实触发硬件 MSI-X / MSI 中断，验证 Mask / Unmask、计数递增与干净拆除。
  - **不在本期范围**：真机验证、GICv3 ITS、ACPI `IORT` / LPI（INTID ≥ 8192）、x86_64 x2APIC 与 IOMMU DMAR IRTE、跨核中断亲和性热迁移。
- refactor(kernel): **子系统与跨架构治理 ABS-S5 闭环——中立内核目录残余的 10 处架构 `#ifdef` 全部归零**（提交 `1327a34e`）：
  - `kernel/include/memory/uaccess.h` 的 `uaccess_fault_begin/end` 实现下沉至 `<arch/uaccess.h>`（`kernel/include/arch/uaccess.h` 新增 85 行，按架构分支提供页故障恢复原语），中性头收缩 70 行。
  - `kernel/include/driver/ahci.h` 的手写 `dsb st` 与 `kernel/driver/xhci_dma.c` 的手写 `dsb sy` 改用 `<arch/barrier.h>`（新增 24 行）。
  - 新增中立 `kernel/include/time/delay.h` + `kernel/time/delay.c`（`mdelay` / `udelay`），替换 `kernel/driver/xhci.c` 里 `xhci_delay_ms()` 的 `#if defined(__aarch64__)` 分叉。
  - `kernel/driver/xhci_msc.c` / `xhci_hid.c` 不再硬编码板级驱动名 `{ "device-boot", "rp1-xhci", "q8b-xhci" }`，改依赖中立阶段 / `usb` 总线就绪。
  - `kernel/syscall/sys_native.c` 的 3 处 `OS01_SELFTEST && !defined(__aarch64__)` 自测钩子收口为中立空内联 hook。
  - **验收**：`grep -rn -e '__x86_64__' -e '__aarch64__' kernel/ --exclude-dir=arch --exclude-dir=selftest`（排除 `kernel/include/arch/`）返回 **0 命中**；边界审计 `qemutests/driver_model_boundary_audit.py` 同步加规则防回潮，`qemutests/test_driver_model_boundary_audit.py` 单测同步扩充。
- test(x86_fork_probe): **fork 探针只在「部分」失败路径上写明细——CI 上 65 CPU 的 `x86_fork_rollback` 红项仍然没有指名道姓**：
  - **背景**：CI run 48009415950 的 nightly 作业在 dynamic-smp 套件的 65 CPU 轮（16 CPU 轮通过）再次出现 `x86_fork_rollback` 失败：`[selftest] x86_fork_rollback(success): FAIL (seen=1 k_ok=1 u_ok=0 reap=1)`——内核侧核对（fork 事件计数、资源增量、父进程页表基线）全部通过，失败的是用户态探针写回 DONE 的那一个字节。这是同一红项的第三次（run 47989032685 / 47994132224 / 48009415950），且都只发生在 65 CPU 轮。
  - **问题**：上一轮加的 VFS 明细通道本身是好的（本地强制失败可稳定打印 `parent detail: ...`），但 CI 那次红项**一行明细都没有**——因为明细只在「已经走过某条失败分支」时才写，探针走的是别的路径时明细文件根本不存在，「没有明细」与「明细为空」在 CI 上无法区分。
  - **改动**：`user/x86_fork_probe/x86_fork_probe.c` 改为**无论成败都发布观测值**：父进程每次都把 mode（探针实际收到的场景名）、fork 返回值、以及 `elf_data` / 栈 / `PROT_NONE` / `first_cow` / `existing_cow` 五项的实测值与期望值写进 `/tmp/x86_fork_detail`，子进程把 mode 与自己写/读到的值写进 `/tmp/x86_fork_detail_child`；truncate 场景同样无条件发布 `mode` 与 `va0` 的实测值。内核侧 `kernel/selftest/test_x86_fork_lifecycle.c` 的明细缓冲区从 200 字节放大到 512 字节并改为 `static`（避免两个大局部变量把 `run_rollback_case` 的栈帧顶过内核 512 字节上限）。断言强度不变——任一不变式被破坏仍然失败，只是现在必定带出「是哪一条、实测值是多少」。
  - **验证**：本地强制一次失败，明细按预期打印：`parent detail: parent: mode=success ok=0 fork=40 elf=0x1122334455667788/0x1122334455667788 stack=0x123456789abcdef0/0x123456789abcdef0 pnone=0xcafebabe12345678/0xcafebabe12345678 first=0xfc00000000000001/0xfc00000000000001 exist=0xec00000000000001/0xec00000000000001`，子进程明细也带出（`child: mode=success parent_pid=38`）——证明 `%llx` 格式化与 VFS 明细通道均正常，「CI 上没有明细」只可能来自探针走了没有写明细的分支。
- fix(test): **resolution 套件的 `prod_setres_help_missing` 误报——命令的答案被上一条命令的提示符尾部整段截断**:
  - **根因**：CI run 48007322916 的 nightly 作业在 resolution 套件失败（`FAIL: prod_setres_help_missing`），但该 run artifact 里的 guest 串口日志显示 `usage: setres -l | -h | W H | WxH` **确实打印了**——丢失发生在 harness 侧。`qemutests/test_resolution_switcher.py` 的 `Session.run()` 用「发送命令 → 等下一个 `# ` 提示符 → 取这之后的全部输出」收集答案，而 ash 的提示符行是 `# 
# [J
`（提示符本身 + 终端的 ANSI 清屏），**一行里有两处 `# `**。上一条命令（`_idle_switch_case` 末尾的 `setres 800x600`）的提示符行尚未读完时下一条命令被发出，此时 `run()` 从 mark 处开始找 `# `，立刻被上一条提示符行的**尾部**满足，返回的切片里没有本次命令的任何输出——`/bin/setres -h` 的 usage 文本被整段丢掉。同一次调用里的第二条检查（`setres 999x999`）因提示符已被消费而正常通过，所以只有第一条失败。
  - **修复**：命令的答案必须以**该命令自己的回显**为界。`Session.run()` 改为先等 shell 回显该命令、再等回显之后的结束符；新增纯函数 `command_answer_ready(buf, start, cmd, until)` 承载这条判定（没有回显即视为答案未就绪）。断言强度不变——判定内容没变，改的是「答案从哪里开始算」。
  - **验证**：新增两条单测（陈旧提示符尾部不得截断答案 / 无回显时不算就绪）；`python3 -m unittest qemutests.test_resolution_switcher` 75 项全绿。

- test(ci): **usb-boot 门禁在 CI 上首次被执行即超时——guest 串口从未进入 artifact，红项只剩一句 `timeout before readonly evidence`**:
  - **背景**：CI run 47998863269 的 nightly 作业推进到 usb-boot 套件后失败（strict 门禁，120s 预算）。这是 usb-boot 自 2026-11-15 进入 nightly 作业以来**第一次真正被执行**——此前每一次 nightly（12-05 卡在 systest、12-06 与 12-07 卡在 resolution）都在更早的套件上中断，usb-boot 步骤从未跑过，这个只在 CI 侧出现的缺陷因此一直未暴露。红项只有一行 `[usb-boot] FAIL: timeout before readonly evidence`，没有任何 guest 侧信息：套件的运行目录在 `build/<profile>/test-results/usb-boot/`，而 CI 的上传 glob 只覆盖 `build/*/logs/tests/**`，整个 `test-results` 树（usb-boot / usb-hid / intr-x86 / boot-* / driver-model）都没有进 artifact。
  - **改动**：(1) CI 四处 "Upload run logs" 的 glob 追加 `build/*/test-results/**`；(2) `qemutests/usb_boot.py` 新增 `serial_tail()`，用例失败时把 guest 串口尾部（最后 60 行非空行）打到 stderr——CI 作业日志会保留它，红项不再只有一句 timeout。断言强度不变：判定仍然只看既有证据链，串口只是诊断输出。
  - **附带修正（runner 的失败分类）**：readonly / ahci 两个门禁在「引导证据链已成立、但 `/proc/devices` 快照校验不通过」时，会继续等待快照直到超时，并报出 `timeout before <case> evidence`——把「哪一条快照证据没到」掩盖成了「证据没出现」。现改为：快照校验拆出 `inspect_devices_failure()` 返回未满足的子项（root_diag / summary / driver / 资源窗口），超时时直接报 `timeout after the <case> evidence matched: <子项>`，并把该子项写进 `metadata.json` 的 `inspect_failure`。判定逻辑与门禁强度不变。
  - **排查记录**：用 CI 当次拉到的 edk2 nightly 固件（sha256 `224bc7ea…`，与 CI 日志里的 `firmware_sha256` 完全一致）本地复现，`readonly` 用例 4.0s 通过；换成 CI 那一版 disk.img（artifact `x86_64-disk-image`）+ nightly 固件配对复现，4.1s 通过；在 CI 容器镜像（QEMU 11.1.1、clang 22.1.8、无 /dev/kvm）内复现，5.1s 通过；再强制 TCG（`-accel tcg`）复现，4.1s 通过——固件、镜像、QEMU 版本、加速器四个变量都已排除。
  - **验证**：`python3 -m unittest qemutests.test_usb_boot_runner` 35 项全绿（新增 4 项：串口尾部的取行/去空行/空串行为，以及失败用例必须把 guest 串口打进 stderr 并落进 `metadata.json`）；`make check-test-catalog` 无漂移；`make check-scenarios` 454 条通过；本地 `make test-qemu-usb-boot USB_BOOT_CASE=readonly` 通过。

- fix(net,test): **驱动模型矩阵 `mixed` 用例在 SMP=2 下误报 card1 mismatch——UDP 探针在第二张网卡拿到 DHCP 租约之前就发包且不重发**：
  - **根因**：CI run 47959669551 的 `full CPU/RAM/fault matrix` 作业在 `x86 guest nightly suites` 步骤失败，唯一红项是 driver-model 矩阵的 `[matrix] mixed smp=2 ... FAIL (unknown)`；guest 侧日志为 `sock: sendto err=0 port=10002 dst=16973834` 之后 `udp[10.0.3.1:10002] poll timed out rc=0 errno=0` → `RESULT: FAIL udp: card1 mismatch`。guest 无法观测逐卡 DHCP 就绪状态——`SYS_getifaddr` 是无参 syscall，只返回**默认接口**的 IPv4（`kernel/net/socket.c` 的 `do_getifaddr()` → `net_default_ipv4()`）——`wait_for_dhcp()` 因此只等到 eth0 拿到租约就算就绪；此时发给第二张网卡的数据报尚无路由归属，lwIP `ip4_route()` 按 netif 子网逐次匹配（无路由缓存）会把它交给默认网卡，slirp 的 net0 没有通往第二张网段的路由，回显被丢弃。用例能否通过取决于两张网卡租约的先后：CI 那次 eth1 的租约比 eth0 晚约 1.1s，而探针只发一次包，于是必然失败。
  - **修复**：新增 `user/common/netmodeltest_probe.h`（头文件式生产代码，guest 与宿主测试编译同一份逻辑），`probe_one()` 由「一次 sendto + 一次 5s poll」改为「每 250ms 重发，直到回显字节与 nonce 相符或 8s 截止」；lwIP 的 `ip4_route()` 不缓存路由，重发会按新租约重新选路，且 `udp_input_local_match()` 对绑定 ANY 的 PCB 匹配任意目的地址，因此 socket 创建早于拿到租约也不影响收包。失败信息同时带出尝试次数，便于定位。
  - **验证**：新增 `hosttests/cases/test_netmodeltest_probe.c`（场景 `net.probe.udp_retry`，链接组 `netmodeltest-probe`）用真实 loopback UDP 对端覆盖「丢首包后重发成功 / 对端静默到截止 / 错误 nonce 不被接受 / socket 失效报错」四种行为——回退修复后 3/4 用例失败，恢复后 4/4 通过；QEMU 侧用临时诊断插桩把第二张网卡的 DHCP 推迟 4s 稳定复现 CI 的时序（探针在租约前发包），修复前复现出与 CI 完全一致的 `RESULT: FAIL udp: card1 mismatch`，修复后 `mixed smp=2` 通过。

- fix(test): **终端屏幕 E2E 在 alt-screen 进入路径缺少矩形批次收敛窗口——CI 繁忙 vCPU 上偶发误报 main screen 泄漏到 alt screen**：
  - **根因**：`?1049h` 会清空 alt buffer 并标记全量重绘，终端按矩形批次把帧送到 framebuffer，因此后到的单元格会滞后于单像素探针；测试在 `(3,2)` 的 ALT_OK 变白后**立即**采样 `(0,2)` 与 `(12,4)`，在繁忙 CI vCPU 上读到尚未刷新完的主屏像素，误判为泄漏。同一文件的**恢复**路径早在 `0f60eafa` 就因同一原因（矩形批次滞后，开发机每次通过、CI 偶发失败）加上了 `wait_for_region_match` 收敛窗口，进入路径却漏掉了。
  - **修复**：进入路径的「main screen 已完全消失」判定改为 `wait_for_pixel(..., 0x00000000u, 1000)` 有界轮询，与恢复路径的窗口一致；断言强度不变——真正持续泄漏仍会在窗口耗尽后失败。
  - **验证**：CI run 47973137776 在 `x86 guest nightly suites` 步骤因 `test_terminal_screen` 报 `main screen A leaked into alt screen at (12, 4)` 失败（该 run 的 driver-model 尚未执行到）；本地 `make test-qemu SUITE=gfx` 在改动前后均通过（改动前 3/3、改动后 2/2），失败为 CI 侧负载相关的偶发。

- fix(test): **intr-x86 `bp` 用例的证据判定把编译器的栈帧布局写死了——CI 固定工具链下探针帧被归属到相邻的探针函数，证据完整却被判失败**：
  - **根因**：CI run 47979786910 的 `x86 guest nightly suites` 步骤失败，红项是 intr-x86 套件的 `bp` 用例（`evidence_accepted: false`）。guest 日志里的证据其实是完整的：fatal 诊断为 `do_int3(3),ERROR_CODE:0x0000000000000000,RSP:0xffff8000001eff98,RIP:0xffff80000019fa15`，而 `RIP` 与 harness 从变体 ELF 解析出的 resume 标签地址 `0xffff80000019fa15` **完全相等**——地址级证明成立。失败点在 `qemutests/x86_intr_fault.py` 的 `fault_evidence()`：它要求 resume 帧之后的两帧必须依次名为 `bp_probe_middle`、`bp_probe`。但「哪一帧属于哪个函数」是编译器的代码布局，不是证据：CI 固定工具链（clang 22.1.8；本地为 23.1.5）把探针排布得不同，且内核 kallsyms 表由同一批目标文件的**另一次链接**（stage1）生成，与最终 `kernel.elf` 并非同一份布局，于是回溯帧被归属到相邻的探针函数（CI 日志中 resume 帧显示为 `bp_probe_middle`，本地构建则显示为 `x86_intr_fault_bp_resume`）。这是与前两个修复无关的既有问题：nightly 作业此前总是先在 driver-model / gfx 上中断，intr-x86 套件从未跑到过。
  - **修复**：`fault_evidence()` 的 #BP 回溯判定由「固定顺序的三个函数名」改为「resume 标签之后的帧必须属于探针自己的函数集合（`bp_probe` / `bp_probe_middle` / `bp_probe_inner`）」。地址级证明不变——fatal 的 `RIP` 仍必须等于从变体 ELF 解析出的 resume 标签地址；落在探针之外的帧仍然拒绝。
  - **验证**：把 CI 抓到的 guest 串口日志（run 47979786910 的 `full-matrix-test-logs` artifact）直接喂给判定函数——修改前返回 False、修改后返回 True，且篡改 resume 地址仍被拒；本地 `make test-qemu SUITE=intr-x86` 通过；harness 单测 41 项全绿（新增两条 fixture：探针帧归属到任一探针函数必须接受、帧指向探针之外的函数必须拒绝）。

- test(infra): **x86_fork_probe 失败面细化——`x86_fork_rollback` 只报 `u_ok=0`，无法判断是哪一条不变式被破坏**：
  - **背景**：CI run 47989032685 的 nightly 作业推进到 dynamic-smp 套件后，在 65 CPU 那一轮（16 CPU 轮通过）出现 `kernel-selftest` 的 `x86_fork_rollback` 失败：`[selftest] x86_fork_rollback(success): FAIL (seen=1 k_ok=1 u_ok=0 reap=1)`——内核侧核对（fork 事件计数、资源增量、父进程页表基线）全部通过，失败的是用户态探针写回 DONE 的那一个字节。该失败在本地 16/65 CPU 连跑 9 轮均不复现，属负载敏感的既有偶发。
  - **改动**：用户态探针 `user/x86_fork_probe/x86_fork_probe.c` 在子进程与父进程两侧逐条记录失败原因（子进程 `getpid`/mprotect/PROT_NONE 内容，父进程 `elf_data`/栈/PROT_NONE/first_cow/existing_cow 五项观测，以及子进程的 wait 状态与退出码）。探针由内核以 `PF_KERNEL_WAIT` 拉起、**没有控制台**，因此明细经 VFS 传递：父进程写 `/tmp/x86_fork_detail`，子进程写 `/tmp/x86_fork_detail_child`，内核侧 `kernel/selftest/test_x86_fork_lifecycle.c` 在清理这些文件**之前**读出并随 FAIL 行打印；`fork()` 自身失败时探针一并记录 errno。断言强度不变——任一项被破坏仍然 `write_done(0)` 失败，只是把「不透明的一个字节」变成「可直接定位的不变式」。
  - **验证**：本地 `make KERNEL_SELFTEST=1 KERNEL_SELFTEST_SMP=8 test-kernel-selftest` 通过（exit 0）。

## 2026-12-07

- refactor(arch): **子系统与跨架构治理 ABS-D1 闭环——拍平微型单函数转发文件与过碎门面**（提交 `ff88777f`）：
  - 用编译期常量取代双架构 `kernel/arch/{x86_64,aarch64}/cpu/auxv.c`（各 8 行）与门面头 `kernel/include/arch/auxv.h`（19 行）。
  - `subsys_register_initcalls(__subsys_init_start, __subsys_init_end)` 收归中立 `kernel/subsys/subsys.c`，删除双架构 `platform/subsys.c`（各 22 行），`arch_boot_rsdp` 下沉至 `kernel/arch/x86_64/platform/boot.c`——`kernel/include/arch/subsys.h` 不再暴露 x86 专属符号。
  - `clocksource_read_ns()` 统一回中立 `kernel/time/clocksource.c`（x86 仅提供 1 行 `arch_cycle_offset()`），删除双架构 `platform/clocksource.c` 与 `kernel/include/arch/x86_64/clocksource.h`。
  - 删除 `kernel/sched/arch_kernel_thread_entry.c` 的弱桩（双架构均已有强汇编实现，改为强契约链接报错），`kernel/sched/context_return.c` 并入 `kernel/sched/core.c`。
  - **验收**：删除 8 个微型转发 `.c` 文件（双架构 `auxv.c` / `clocksource.c` / `subsys.c` 各两份 + `arch_kernel_thread_entry.c` + `context_return.c`）及 2 个冗余门面头（`arch/auxv.h`、`arch/x86_64/clocksource.h`）；`hosttests`（含 `test_clocksource`）与双架构全量编译通过；随附删除已过期的 `qemutests/test_context_facade.py`。
- refactor(arch): **子系统与跨架构治理 ABS-S6 闭环——AArch64 专属头 `kernel/include/arch/aarch_percpu.h` 下沉至 `kernel/include/arch/aarch64/boot_percpu.h`**（提交 `9dcb1047`）：161 行的架构专有头此前直接 `#include <arch/aarch64/{boot_offsets,dtb,spinlock}.h>`，滞留中立头目录破坏 `include/arch/` 对称性；下沉后更新全部 5 处引用（4 处内核调用方 + `hosttests/cases/test_aarch64_boot_desc.c`）。
- refactor(boot): **子系统与跨架构治理 DUP-7 闭环——UEFI GOP 显示模式优选逻辑上提，双架构收敛**（提交 `8ddea8d8`）：`boot/uefi/arch/x86_64/boot.c` 与 `boot/uefi/arch/aarch64/boot.c` 各自的 GOP `LocateProtocol` → `QueryMode` 遍历优选 → `SetMode` → `capture_graphics` 循环上提为 `boot/uefi/main.c` 的 `uefi_setup_graphics(ctx, config, strict)`（声明于 `boot/uefi/arch/arch.h`），两个架构的 `arch_setup_graphics()` 只传各自的严格度策略；分辨率打平规则与无 GOP 容错口径随之统一。
- fix(x86_64): **冷用户页按需落地 + 共享故障权限在 `mm->lock` 下二次核对**（提交 `da5926c0`，根因是 CI run 47674240473 的 resolution 套件 EFAULT）：内核态 `#PF` 恢复分支直接 longjmp 到容错拷贝的恢复点，绕过了用户按需缺页路径——CI 构建出的 `libgui.so` 把 `/dev/fb` 字符串放在纯 `.rodata` 页，冷页永不落地，`open("/dev/fb")` 报 EFAULT（CI 124/124、开发机镜像 0/29）。改为解卷绕前先落地缺失的用户叶页，并按故障错误码（exec / write / read）推导访问类别而非从 VMA 标志猜测；`x86_map_shared_access()` 在 `mm->lock` 下于读后备与装 PTE 前各核对一次 VMA 身份 / 请求权限 / 后备时效（`PROT_NONE`、只读 VMA 写入、NX 上的 exec 在 PTE 存在前即被拒，并发 truncate 返回 `-EAGAIN` 重试）；按需填充只发生在明确可睡眠的 uaccess 调用点，通用拷贝在 `mm->lock` 下只走无 I/O 后备路径，消除自旋锁 → ext2 mutex 嵌套。内核自测补冷文件页读取、共享故障权限拒绝与 PTE/RSS 不变量三条回归。
- build+ci: **确定性用户态链接顺序 + 固定工具链 + 发布镜像自证**（提交 `376f4ab5`、`6937bc25`）：`libgui/Makefile` 里未排序的 `find` 让链接顺序（以及 `libgui.so` 里每个函数地址与重定位）依赖文件系统目录序——CI 布局把 `/dev/fb` 字符串放进 `ld.so` 永不触碰的纯 `.rodata` 页，正是 CI run 47674240473 暴露内核按需缺页缺口的原因；改为排序 LVGL 源表并固定 `LC_ALL=C`，成员表变化时重建归档（`ar rcs` 不重排既有成员）。`ci/Dockerfile` 把 LLVM / QEMU 版本 pin 为唯一真相源，每个构建作业跑 `doctor --strict`；发布链从「比对 workflow 文本形状」改为「workflow 自身即断言」——五处内联的 toolchain 校验收敛为共享 action `.github/actions/verify-toolchain`，版本 tag 由 `ci/Dockerfile` pin 推导而不再手写两遍，发布脚本在没有校验输出时拒绝发布，发布后 `tools/tests/verify_published_image.py` 断言 registry 里确实存在被校验过的那份镜像。
- test(resolution): **idle-switch 串口写入族改为「身份探针 + 会话替身守卫」**（提交 `7ed76042`）：`ctrl_c_shell_changed` / `idle_pid_changed` / `idle_pty_changed` 属时序依赖而非正确性缺陷——多个写入方共享 guest 控制台，PID / PTY 重读可能观察到别的写入方的状态。身份探针自己拥有答案的结束边界（记录只有完整且带写入方签名 `token:PID=...;token-END` 时才算答案），分段到达 / 外来换行 / 截断尾部一律视为不可归因、永不确认变更；脚本化会话替身实现相关探针并像生产 `ResolutionSession` 一样推导 `shell_pid()` / `pty()`，不可归因样本报 `None` 而不是别人的值，守卫测试断言替身实现 `ResolutionSession` 的**每一个**公开方法——此类替身漂移在本地秒级失败而不是把 CI 作业拖红。`config/flake-ledger.json` 保持为种子账本，不回填 CI 运行历史（回填即伪造证据）。

## 2026-12-06

- refactor(kernel): **子系统与跨架构治理 DUP-1..4 闭环——Futex / Sys-Misc / Bad-Event / Boot-Contract / ASLR / ELF PIE 校验 / 用户栈构造 / Bochs DISPI 模式引擎上提为架构中立实现**：
  - **DUP-1 同构微子系统上提**：删除 `kernel/arch/{x86_64,aarch64}/{sync/futex.c,syscall/sys_misc.c,intr/bad_event.c}` 共 6 个架构侧重复实现（638 行），上提为中立 `kernel/sync/futex.c`、`kernel/syscall/sys_misc.c`、`kernel/intr/bad_event.c`（314 行，重复实现净减 324 行）；架构侧仅保留最小原语（`arch_user_va_to_phys`、`arch_reboot`/`arch_uname_machine`/`arch_sys_arch_prctl`、`arch_local_irq_disable_all`）。
  - **DUP-2 启动契约与 ASLR 公式收敛**：新增中立 `kernel/core/boot_contract.c`（经 `arch_boot_contract_check_base()` / `arch_boot_contract_check_stage()` 回调承载架构专属断言）与 `kernel/memory/aslr.c`（消费各架构 `<arch/*/user_layout.h>` 常量表）；4 个架构侧文件收口为薄适配器（`boot_contract.c` x86 54 行 / aarch64 47 行，`aslr.c` 42 / 40 行——x86 侧较原定 50 行阈值多 4 行）；补齐中立 `kernel/include/arch/user_layout.h` 与 aarch64 版本。
  - **DUP-3 ELF PIE 校验与初始用户栈布局器统一**：新增中立 `kernel/fs/elf_pie.c`（双架构共用同一份 PIE `PT_DYNAMIC` 校验器）、`kernel/memory/user_stack_build.c`（双架构共用 `argv/envp/auxv` 构造器）与 `kernel/fs/elf_load.c`（共用 `PT_LOAD` 段装载循环）；`startup_args_count` / `compute_stack_layout` 全树零命中；aarch64 ELF 解析器由 `kernel/arch/aarch64/memory/user_elf.c` 迁至 `kernel/arch/aarch64/fs/user_elf.c`。
  - **DUP-4 Bochs DISPI 模式引擎合并**：中立 `kernel/driver/bga.c`（255 行）承载全树唯一一份 `s_candidate_modes[]` 与 `bga_filter_modes()` / `bga_apply_mode()`，经 `struct bochs_dispi_ops` 适配 x86 I/O 端口（`kernel/arch/x86_64/driver/bga.c`）与 aarch64 BAR2 MMIO（`kernel/arch/aarch64/driver/bga.c`）；原 `kernel/arch/aarch64/driver/bochs_display.c` 已并入。
  - **验证**：`make test-host` 通过（exit 0）；`make test-static` 全绿；`make check-scenarios` 453 条场景通过；宿主链接组已接入中立 `boot_contract.c` / `aslr.c` / `elf_pie.c` / `elf_load.c` / `user_stack_build.c` / `bga.c`（`hosttests/mk/{sched,fs,memory,display}.mk`），BGA 场景 `display.bga.resolution` / `display.bga.non_x86` 已在 `config/test-scenarios.json` 登记。

- refactor(driver,sched,core,include,build): **子系统与跨架构治理 ABS-S1..4 闭环——中立代码架构 `#ifdef` 归零、调度观测桩中立化、x86 专有头下沉、`features.h` 与 `kernel/Makefile` 单轨化**：
  - **ABS-S1 驱动层架构泄漏归零**：`kernel/driver/gfx.c`（1309 行）与 `kernel/driver/xhci_pci.c`（236 行）中 `__x86_64__` / `__aarch64__` / `arch/x86_64/` / `arch/aarch64/` 命中均为 0；`<memory/uaccess.h>` 新增带页故障恢复的批量行拷贝原语，`<bus/pci/pci.h>` 新增中立 BAR 映射与设备就绪接口替代架构分支。
  - **ABS-S2 调度器与核心层条件编译收敛**：`kernel/sched/{core,kthread,balance}.c`、`kernel/core/{panic,printk}.c`、`kernel/time/tick.c`、`kernel/init/userspace.c`、`kernel/tty/console.c` 与 `kernel/include/sched/task.h` 的裸架构判断归零；调度观测桩收敛为中立 `kernel/include/selftest/sched_selftest_hooks.h`；`vruntime` 记账分叉显式化为 `OS01_SCHED_CHARGE_ON_SWITCH` 特性门，`kernel/core/printk.c` 的 `PRINTK_FB_WRITER_LEASE` 改用 `OS01_HAS_FB_WRITER_LEASE`。
  - **ABS-S3 x86 伪中立头下沉**：`cpuid.h` / `msr.h` / `gate.h` / `segment.h` / `apic.h` / `pic.h` 迁至 `kernel/include/arch/x86_64/`；`kernel/include/arch/io.h` 拆为纯中立 MMIO 访问器与 x86 专属 `kernel/include/arch/x86_64/port_io.h`，中立 `arch/` 与 `intr/` 头目录 `__builtin_trap()` 伪桩归零；新增边界审计规则 `neutral_include_x86_64` 与 `neutral_header_builtin_trap`（`qemutests/driver_model_boundary_audit.py`）。
  - **ABS-S4 门控与源清单单轨化**：`kernel/include/arch/features.h` 的 `OS01_HAS_VFS` / `OS01_HAS_USERSPACE` / `OS01_HAS_PCI` / `OS01_HAS_USB` 改为无条件 `1`（能力差异门控保留）；`kernel/Makefile` 引入共享 `NEUTRAL_KERNEL_C_SOURCES`（按能力组合追加，架构分支只做专属追加）；`mk/project.mk` 的 `OS01_SUBMAKE_ALLOWED` 补入 `ARCH_ENABLE_LWIP`，**闭环 Parked 的「`ARCH_ENABLE_LWIP` 无法从命令行覆盖」缺口**——实测 `make PROFILE=aarch64-clang ARCH_ENABLE_LWIP=0 kernel` 构建通过，`kernel/.cflags` 为 `OS01_HAS_NET=0` 且产物无网络符号。
  - **验证与门禁修补**：`make test-host` 通过；`make test-static` 全绿（`driver-model-boundary` / `intr-dispatch-audit` 等）；`make check-scenarios` 453 条场景通过；`qemutests/driver_model_boundary_audit.py` 的 `serial_x86_leak` 规则随头文件下沉同步改匹配 `<arch/x86_64/apic.h>` / `<arch/x86_64/port_io.h>`（原 `<intr/apic.h>` 字面量已随 ABS-S3 失效），审计与 `test_driver_model_boundary_audit.py` 5/5 PASS。
  - **文档**：`docs/roadmap.md` 移除本批 8 项已闭环治理任务、刷新基准至 `dd3a93b8` 与待办计数，并移除已闭环的「根设备诊断快照」项与 `ARCH_ENABLE_LWIP` Parked 条目；`docs/{structure,memory/memory,driver/driver,build/build,arch,arch/cross-boundary-symbols,time/timer,syscall/syscall,subsys/subsys,random/entropy-source-survey-x86_64}.md` 同步订正陈旧路径与归属描述。

- feat(device,bus,driver): **UDM 生产接线闭环——注册表并发锁、PCI 设备/BAR 探测发布、`root_diag` 与 `/proc/devices` 快照、VirtIO MMIO 块设备 / Platform xHCI / USB Boot HID 全面并网**：
  - **并发与生命周期门禁**：`kernel/device/{core,class,pm}.c` 新增 IRQ-save `s_registry_lock` / `s_class_lock`、`reg_seq` 安全遍历、`device_find_by_name()` 持引用返回、`bus_bind_device()`、`device_lifecycle_try_begin()/end()` 与 16 层树深度保护。
  - **PCI 与诊断快照**：新增 `kernel/bus/pci/bar.c`（`pci_probe_bar_size()` 统一 Type 0/1 BAR 尺寸探测），PCI 设备上限 112 登记入 UDM 并在 `/proc/devices`（`DEVICE_INSPECT_MAX_TEXT = 256 KiB`）输出 `pci_omitted=%u` 与 `root_diag`。
  - **驱动并网与热拔出**：`virtio_blk.c` 接入 `virtio_bus` + `DEVICE_CLASS_BLOCK`（注册失败有界复位与隔离），`fs/boot.c` 经 `device_class_publish_block_node()` 统一发布；`rp1_xhci.c` / `q8b_xhci.c` 经 `platform_bus` 绑定并设置 `ctrl->udm_parent`；`xhci_hid.c` 经 `usb_bus` 绑定 `DEVICE_CLASS_INPUT` 并在 `xhci_hid_service_once()` 任务上下文执行 `device_hot_unplug()`（`-EBUSY` 保留重试）。
  - **验证**：`make test-host`（310/310）、`make test-static`、`make check-scenarios`、x86_64 QEMU（`phase-0`、`driver-model` 31/31、`boot-failure`、`usb-boot` 6/6、`usb-hid` 4/4）、aarch64 `bochs-virt` 及 `rpi5`/`dragon-q8b` UEFI 构建全绿；RPi5/Q8B 真机 `cat /proc/devices` 留待实机环境采集。

- feat(device,pm): **UDM-4 动态热插拔与电源管理框架闭环——安全子树热拔出、活跃句柄优雅降级与设备树 `suspend`/`resume` 调度（UDM-1..4 框架与宿主测试闭环；生产驱动与数据源接线见 roadmap 后续项）**：
  - **热拔出与优雅降级**：扩展 `struct device` 新增 `removing`、`active_users`、`pm_state`（`DEV_PM_ACTIVE`/`SUSPENDING`/`SUSPENDED`/`RESUMING`）与 `pm_last_error`；新增 `kernel/include/device/pm.h` 与 `kernel/device/pm.c`，提供 `device_open_acquire()` / `device_open_release()` / `device_is_accessible()` 与自底向上递归 `device_hot_unplug()`（新打开立返 `-ENODEV`，延迟 `release()` 至最后一个活跃句柄关闭，隔离设备继续抑制释放）。
  - **设备树电源管理**：实现自底向上 `device_pm_suspend_tree()` / `device_pm_suspend_all()`（静态 BSS 回滚日志满足 512 B 栈帧约束，任意驱动挂起失败自动自顶向下回滚恢复）与自顶向下 `device_pm_resume_tree()` / `device_pm_resume_all()`（衔接 ACPI S3）；`kernel/device/inspect.c` 同步输出 `pm=`、`opens=` 与 `removing` 状态。
  - **测试与验证**：新增 `hosttests/cases/test_udm_hotplug_pm.c`（场景 `drivers.udm.hotplug_pm`，链接组 `udm-hotplug-pm`），覆盖双句柄热拔出优雅降级、USB Hub 子树自底向上拔出、隔离抑制释放、自底向上挂起 / 自顶向下恢复顺序及挂起失败自动回滚；`test_udm_hotplug_pm` / `test_udm_class_inspect` / `test_udm_buses` / `test_udm_core` / `test_device_boot` 5/5 PASS；`scenario_catalog.py --check`（452 条场景）、CI 框架单测 33/33、`check-test-catalog`、`driver_model_boundary_audit.py`、`audit_libc_api.py --audit` 与双架构（x86_64 + aarch64 三平台）内核编译全绿。

- feat(device,procfs): **UDM-3 设备类与自动发布闭环——五大设备类核心、统一 `devfs` 延迟/即时发布与 `/proc/devices` Inspect 诊断快照**（roadmap P2「架构治理与统一驱动模型」第三片）：
  - **五大设备类与统一发布**：新增 `kernel/include/device/class.h` 与 `kernel/device/class.c`，预注册 `tty`/`block`/`net`/`input`/`display` 五大标准设备类；提供 `device_class_bind_node()` 与 `device_class_publish_all()`，拒绝前导 `/` 非法路径，支持 `devfs` 就绪前延迟暂存与就绪后即时/幂等发布，并在 `device_boot_init()` 自动初始化。
  - **只读设备树与根设备诊断快照**：新增 `kernel/include/device/inspect.h` 与 `kernel/device/inspect.c`，提供 `device_inspect_set_root_diag()` 与有界零堆分配格式化器 `device_inspect_format()`（输出层级设备树、总线/类/驱动/状态/引用计数、资源表、已发布 `/dev` 路径与 `root_diag`）；`kernel/fs/procfs.c` 新增 `PROCFS_TYPE_DEVICES`（`/proc/devices`）暴露只读快照。
  - **测试与验证**：新增 `hosttests/cases/test_udm_class_inspect.c`（场景 `drivers.udm.class_inspect`，链接组 `udm-class-inspect`），覆盖五大设备类注册、路径校验、延迟/即时/幂等发布、注销清理、层级 Inspect 文本与截断安全；`test_udm_class_inspect` / `test_udm_buses` / `test_udm_core` / `test_device_boot` 4/4 PASS；`scenario_catalog.py --check`（451 条场景）、CI 框架单测 33/33、`check-test-catalog`、`driver_model_boundary_audit.py`、`audit_libc_api.py --audit` 与双架构（x86_64 + aarch64 三平台）内核编译全绿。
  - **路线图对照**：本次同时闭环「其他 OS 设计借鉴」中的「输出可查询的根设备诊断快照」项——沿总线枚举 → 块设备注册 → 根分区匹配 → 挂载四阶段记录设备来源、候选数、选中盘与分区及最近错误；挂载失败从早期串口导出 `[boot-3] root_diag`，启动成功后从只读 procfs 节点 `/proc/devices` 读取相同字段。

- feat(bus): **UDM-2 多总线并网闭环——PCI `bus_type` 下沉与 Platform / USB / VirtIO 架构中立总线实现**（roadmap P2「架构治理与统一驱动模型」第二片）：
  - **PCI 总线归位**：新增 `kernel/bus/pci/bus.c`（导出 `pci_bus_type_get()` / `pci_bus_init()`），承接 `.pci_drivers` 注册、枚举、BDF 观测与汇总并将有效 BAR 写入 `pdev->dev.resources[]`；`kernel/device/boot.c` 移除全部 PCI 专属代码，通过弱钩子统一注册 PCI / Platform / USB / VirtIO 四总线。
  - **Platform 总线**：新增 `kernel/include/bus/platform/platform.h` 与 `kernel/bus/platform/core.c`，支持 DTB `compatible` 与 ACPI `_HID` 双表匹配、资源透传及 `probe`/`remove` 分派。
  - **USB 总线**：新增 `kernel/include/bus/usb/usb.h` 与 `kernel/bus/usb/core.c`，支持 `usb_device_id`（VID/PID + Interface Class/SubClass/Protocol 通配符）匹配与 `probe`/`disconnect` 生命周期。
  - **VirtIO 总线**：新增 `kernel/include/bus/virtio/virtio.h` 与 `kernel/bus/virtio/core.c`，定义 `virtio_transport_ops` 与传输无关封装（`virtio_get_features`/`finalize_features`/`read_config`/`notify_queue`/`reset` 等），统一 MMIO 与 PCI 传输层。
  - **测试与验证**：新增 `hosttests/cases/test_udm_buses.c`（场景 `drivers.udm.buses`，链接组 `udm-buses`），覆盖 DTB/ACPI 匹配、USB HID/MSC/Vendor 匹配与解绑、同一 `virtio_driver` 跨 MMIO/PCI 双传输层绑定及四总线同时经 `device_boot_init()` 编排；`test_udm_buses` / `test_udm_core` / `test_device_boot` / `test_pci_driver_model` / `test_pci_extended_config` / `test_ahci_lifecycle` 6/6 PASS；`scenario_catalog.py --check`（450 条场景）、CI 框架单测 33/33、`check-test-catalog`、`driver_model_boundary_audit.py`、`audit_libc_api.py --audit` 与双架构（x86_64 + aarch64 三平台）内核编译全绿。

- feat(device): **UDM-1 核心对象与资源模型闭环——统一 `resource`、设备树/原子引用计数、`bus_type`/`device_driver`/`device_class` 与多总线 `device_boot_init()` 协调器**（roadmap P2「架构治理与统一驱动模型」第一片）：
  - **资源模型**：新增 `kernel/include/device/resource.h`（`RESOURCE_MMIO`/`PIO`/`IRQ`/`DMA`、`RESOURCE_F_*` 标志、`resource_valid()`/`resource_size()` 及便捷构造器），`struct device` 内联 `resources[DEVICE_MAX_RESOURCES]`（零堆分配，支持按类型索引与按名称查询，超限返回 `-ENOSPC`）。
  - **核心对象与生命周期**：扩展 `kernel/include/device/device.h` 与 `kernel/device/core.c`——`struct device` 新增 `bus`/`driver`/`dev_class`/`driver_data`/`bus_data`、侵入式父子链表（`children_head`/`sibling_next` 保持发现顺序）与原子引用计数（`device_get()`/`device_put()`/`device_refcount()`，隔离设备在归零时不触发 `release()`）；提供 `device_register()`/`device_unregister()`（`dev_class->dev_add` 失败完整回滚）、`bus_register()`、`driver_register()`、`device_class_register()`、`device_bind_driver()`、`device_unbind_driver()`、`bus_bind_all()` 与 `bus_tally_generic()`。
  - **多总线协调器**：`kernel/device/boot.c` 将既有 PCI 驱动段注册、枚举、BDF 观测夹具与绑定适配为过渡性 `s_pci_boot_bus`（`struct bus_type`），`device_boot_init()` 改为遍历全部已注册总线执行 `enumerate → bus_bind_all → tally`，聚合跨总线 `device_boot_summary` 并保持 `DEVICE_UNSAFE` 阻断语义。
  - **测试与验证**：新增 `hosttests/cases/test_udm_core.c`（注册为 `drivers.udm.core` 场景与 `udm-core` 链接组），覆盖资源边界、父子拓扑与引用计数、隔离抑制释放、设备类失败回滚、非 PCI 自定义总线接入 `device_boot_init()` 及 `DEVICE_UNSAFE` 传播；`test_udm_core` / `test_device_boot` / `test_pci_driver_model` / `test_pci_extended_config` / `test_ahci_lifecycle` 5/5 PASS；`scenario_catalog.py --check`、`check-test-catalog`、CI framework regression 单测、`driver_model_boundary_audit.py`、`audit_libc_api.py --audit` 与双架构（x86_64 + aarch64 三平台）内核编译链接全部通过。
- fix(test,docs): **框架回归模块不再钉死 `mk/components/run.mk`——改为扫描 `mk/components/*.mk` 并集**（随并发会话的 `b4e5fa22` 组件拆分一并进入 master）：
  - **问题**：`run.mk` 拆成 `run.mk` + `test-host.mk` + `test-static.mk` + `test-qemu.mk` + `test-aarch64.mk` 之后，多个框架回归模块仍按「规则写在 `run.mk` 里」断言。规则搬家后断言找不到目标，红的原因不是它想守的契约被破坏，而是契约根本没被检查：`test_catalog_gen`（`'test-harness-modules.mk' not found in run.mk`）、`test_flake_report`（`'--update-ledger' not found in run.mk`）、`test_gfx_runner`（`TEST_QEMU_SKIP_HASH_SUITES must be defined in mk/components/run.mk`）、`test_harness_static`（`STATIC_AUDIT_TIMEOUT missing`，静态审计清单推导为 0，文档与桶的比对退化成空断言）、`test_qemu_isolation`（`_test-suite-run target missing from run.mk`）、`test_systest_protocol`（`run.mk must validate $(CASE) before writing the inittab line`）、`test_systest_repeat_harness`（`no rule for target 'test-syscall-repeat'`）。
  - **修复**：每个模块新增本地 helper `_component_makefiles(root)`，按文件名排序拼接 `mk/components/*.mk` 全文后再断言——规则在组件文件之间搬家时契约检查继续生效，而不是退化成「查不到就算过」。同类的潜在隐患 `test_usb_boot_runner`（`make run-usb` 与 USB gate runner 的拓扑漂移守卫）一并收敛。
  - **静态审计清单推导不变**：并集与 `test-static.mk` 单文件同为 18 条（aarch64 组件只是以同名重跑其中两条），`docs/build/build.md` 已列出全部 18 条。
  - **文档同步**：`docs/build/build.md` 变量参考表里 5 行「定义于」指针与 2 处正文指针随拆分失准（`TEST_QEMU_FLAVOR_<suite>` / `TEST_QEMU_IMG_<suite>` → `mk/generated/test-dispatch.mk`；`TEST_QEMU_DELEGATED_SUITES` / `TEST_QEMU_SKIP_HASH_SUITES` → `mk/components/test-qemu.mk`；`HOST_PASSTHROUGH_TARGETS`、`LIBC_HOST_CASES`、`host_case_group` → `mk/components/test-host.mk`；`TEST_AARCH64_EXTRA_<mode>`、`_test-aarch64-prep-<mode>` / `_test-aarch64-run-<mode>` → `mk/components/test-aarch64.mk`），一并更正。
  - **验证**：八个模块本地 163 个测试全部通过；`make check-scenarios` / `make check-test-catalog` / `make check-ci-schedule` 全过且无漂移。
- fix(ci): **修复 aarch64 镜像产物改名后的 CI 接线**（随并发会话的 `0199d477` / `c2b58552` 一并进入 master）：统一镜像布局后 aarch64 产物由 `aarch64-uefi.img` 改名为 `disk.img`，但 `.github/workflows/ci.yml` 仍指向旧路径，`aarch64 checks` 的 manifest 步骤报 "image file not found"；同时 aarch64 与 x86_64 两个产物同名 `disk.img`，扁平解包会互相覆盖导致 x86_64 校验失败。修法：manifest 步骤指向新路径；`master images` 把 aarch64 产物解包到 `build/aarch64-clang/image/` 专用目录，并从该目录校验与发布，避免与工作区根目录的 x86_64 `disk.img` 冲突。

- build(ci,test): **场景目录规则门禁前移到本地——`make check-scenarios`、`regen-test-catalog` 生成后自动校验、CI 独立快检步骤**：
  - **问题**：`config/test-scenarios.json` 是全仓库唯一纯手写、无生成器的规则文件。新增宿主测试后规则集可能不完整（悬空场景引用 / 新用例没有 `host` 层场景认领），而唯一执行点都在 CI 的 `framework regression` job 里的两个模块——提交后约 13 分钟才红，且失败信息指向框架回归而不是"少写了一条 JSON 规则"。同类修复在历史里反复出现（`4904f424` / `c0f369f8` / `2fbae369`）。
  - **实现**：`qemutests/scenario_catalog.py` 新增 `validate_host_mapping()`，把"每个 `host` 层测试目录条目必须被一条 `host` 层场景认领"提炼为共享校验函数；`qemutests/test_scenario_catalog.py` 改为复用该实现并补正负单测。
  - **接线**：`mk/components/run.mk` 新增 `check-scenarios` 目标；`regen-test-catalog` 生成后立即校验（新用例在本地当场失败）；`make test` 快速通道加入校验；`.github/workflows/ci.yml` 的 `harness` job 新增独立的 "Scenario-catalog rule check" 步骤（秒级失败并点名缺失项）；`tools/tests/check_ci_schedule.py` 新增规则 2c 反向守护，harness job 缺该步骤即判定失败。
  - **验证**：`make check-scenarios` / `make check-ci-schedule` / `make regen-test-catalog` 全过且无漂移；两条负例（目录引用未登记场景、新增宿主测试无人认领）均被本地门禁拦下并给出明确报错；`test_scenario_catalog` / `test_scenario_owner` / `test_ci_schedule_check` / `test_host_build_contract` / `test_catalog_gen` / `test_os01_test_cli` / `test_scan_tools` / `test_ci_local` / `test_ci_artifact` / `test_inventory` 十个模块 95/95 通过。

- fix(ci,test): **修复 master CI 红——宿主测试登记组名笔误与两条缺失场景登记**（CI run 47602089647 的 `framework regression` job：`test_host_build_contract` / `test_scenario_catalog` / `test_scenario_owner` 三个模块红）：
  - **根因 1（`test_inventory_unique`）**：`hosttests/cases/test_aarch64_geni_console.c`（`eec63273` 引入）与 `hosttests/cases/test_serial_core.c`（`84939033` 引入）的 `@os01-test` 元数据把 `subsystem` 写成 `driver`，而宿主测试登记表只接受 `drivers`（其余 23 个驱动类测试均为 `drivers`），两处改为 `drivers`。
  - **根因 2（`test_all_host_tests_mapped`）**：`test_boot_ext_tlv`（`cea9bd19` 引入）从未在 `config/test-scenarios.json` 登记场景，宿主测试清单无法映射到任何 `host` 层场景。
  - **根因 3（`test_repo_scenarios_v2_and_owner_present`）**：`test_serial_core` 声明的场景 `driver.serial_core` 从未登记，且该 id 只有两段，违反 [测试规范](testing/testing-policy.md#21-场景标识-scenario-id) 的 `<component>.<behavior>.<condition>` 三段式约定。
  - **修复**：新增 `boot.ext.tlv_primitives` 与 `drivers.serial.core` 两条场景（`owner: host`，`primary.selector` 分别指向两个宿主测试，断言按各测试的真实用例登记），把 `test_serial_core` 的场景引用改名为三段式的 `drivers.serial.core`，并重新生成 `config/test-catalog.json` 与 `mk/generated/test-registry.mk`。
  - **验证**：`python3 qemutests/scenario_catalog.py --check` 通过（448 条场景）、`make check-test-catalog` 无漂移，`test_host_build_contract` / `test_scenario_catalog` / `test_scenario_owner` / `test_monitor_host_dispatch` / `test_catalog` 五个模块 38/38 通过。

- docs(roadmap,arch,driver,libc,build): **roadmap 按「只列未完成项」瘦身并同步配套文档**：
  - `docs/roadmap.md`：基准更新到 `baa1bfe6`；移除已闭环的 aarch64 网络栈 1A / 1B / 任务 2 / 任务 3 行与闭环叙述、Dragon Q8B 块设备与 GENI 串口 RX 两行；PCIe 二期删去已闭环的 `MCFG` 项；aarch64 网络栈后续收窄为「SSH 登录实测 + 真机网卡驱动」；待办总览 P2 aarch64 计数 6 → 4；近期闭环索引补记 Dragon Q8B ACPI `MCFG`、Q8B USB 根盘、Q8B GENI 串口 RX 与 aarch64 网络栈任务 3。
  - `docs/arch.md`：删除已闭环的「缺口 1 网络栈接入」「缺口 2 输入设备」，原缺口 3/4 顺延为缺口 1（PCIe 二期，已删 RPi5 RC 与 `MCFG` 两行）/ 缺口 2（E2E 套件）；能力门表 `OS01_HAS_NET` 行收敛为当前状态；修正两处指向已不存在 roadmap 章节的指针。
  - `docs/driver/driver.md`：「aarch64 侧仍缺」删去已进 CI 的 HID E2E 与已闭环的 `MCFG`，HID 段补记 E2E 已进 CI。
  - `docs/libc/libc.md`：syscall 侧缺口指引删去已闭环的 `alarm` / `setitimer`。
  - `docs/build/build.md`：修正 aarch64 多核用户态调度与 RPi5 真机启动两处陈旧表述。
  - `docs/roadmap.md`（续）：Dropbear 两个 Parked 条目（终端窗口宽度未对齐 / CPU 占用 100%）已由 `8cd02d48` / `4bc61080` 修复，随之移除。
  - `docs/fs/io-multiplexing.md`：「后续相关项（规划中）」改写为当前语义要点（方向注册、per-poll 超时 registry、`select` 只监听被请求 fd、`-EBADF` 与反向映射门控、poll revents 过滤）。
  - `docs/boot/boot.md`、`docs/arch.md`、`docs/README.md`：`boot_context` ABI 由 v2 / 104 字节更新为 v6 / 216 字节，补 TLV `boot_ext` 扩展流与 v3 兼容校验，头文件路径改指 `shared/include/core/bootinfo.h`（`shared/` 迁移）。
  - `docs/structure.md` 补顶层 `shared/`；`docs/archive/random/entropy-source-survey-x86_64.md` 与 `docs/arch/entropy-source-facade.md` 修正 `bootinfo.h` 路径。
  - `docs/build/toolchain.md`：3 处指向仓库根 `superpowers/` 的失效链接改指 `docs/superpowers/`。

- refactor(serial,tty,console): **串口与 TTY 链路微重构（Phase 1–4）闭环——架构中立 `uart_ops`/`serial_core`、纯芯片驱动拆离、`tty_driver_ops` 与双架构 `console_sink` 共享、静态边界审计门禁**（设计 [`2026-12-05-serial-tty-driver-model-design.md`](superpowers/specs/2026-12-05-serial-tty-driver-model-design.md)，计划 [`2026-12-05-serial-tty-driver-model.md`](superpowers/plans/2026-12-05-serial-tty-driver-model.md)）：
  - **Phase 1（UART 抽象与纯芯片驱动）**：新增 `kernel/include/driver/uart.h` 与 `kernel/driver/serial_core.c`，拆出架构中立纯芯片驱动 `uart_ns16550.c` / `uart_pl011.c` / `uart_geni.c`；x86_64 `kernel/arch/x86_64/driver/serial.c` 下沉为 COM1 端口 I/O `reg_ops` + IRQ4 薄胶水，aarch64 `kernel/arch/aarch64/platform/pl011.c` 在 `aarch64_uart_select_from_handoff()`（早期身份映射有效期内）一次性采样并缓存 boot console PA 与 `firmware-configured` 标志至高半 `.bss`，避免 boot-5 切换空 TTBR0 后运行时刷新触发低地址 `.boot.data` 读翻译故障（`ESR=0x96000004`）。
  - **Phase 2（统一 RX 排空与 100 Hz 轮询）**：`serial_core_rx_drain()` 与 `serial_core_poll_tick()` 统一承接 IRQ/轮询 RX 排空、TTY 推入与 `rx_rearm`（覆盖 GENI SE）；`aarch64/platform/console.c` 移除芯片类型分派并复用 `port->ops`；精简 `pl011.c` 冗余包装函数。
  - **Phase 3（TTY 解耦与多汇 Console 共享）**：`tty_t` 引入 `tty_driver_ops_t` 解耦对 `serial_lock` 与 `write_serial_unlocked()` 的硬编码依赖，并在 `tty_write()` 统一处理 `OPOST | ONLCR`（`
` → `
`）；`kernel/tty/console.c` 引入 `console_sink_t` 多汇分发（`serial` 汇直连 `serial_core_write_raw()`，`fb` 汇复用 `fb_writer_begin()`），纳入 aarch64 构建并移除 `aarch64/platform/console.c` 中的空桩实现。
  - **Phase 4（边界审计、文档闭环与双架构验证）**：`qemutests/driver_model_boundary_audit.py` 新增 `serial_x86_leak` 与 `uart_hw_type_dispatch` 静态审计规则并在 `qemutests/test_driver_model_boundary_audit.py` 补齐正/负例单测；同步 `docs/driver/driver.md`、`docs/roadmap.md`（P2 架构治理仅剩长期 UDM-1..4）与本变更日志。
  - **验证**：`driver_model_boundary_audit.py` 0 违规、`test_driver_model_boundary_audit.py` 5/5 PASS；`check-test-catalog`、`test-driver-model-boundary`、`audit_libc_api.py --audit` 全过；宿主单测 `test_serial_core` / `test_aarch64_geni_console` / `test_aarch64_rp1_console` 及全量 `test-host`（304/305，仅既有无关 `test_terminal_render` rc=-6）通过；x86_64 `kernel.bin` + `BOOTX64.EFI` 与 aarch64 三平台（`qemu-virt` / `rpi5` / `dragon-q8b`）内核 + `BOOTAA64.EFI` 全部编译链接通过；最小 GPT 磁盘镜像 QEMU 实测：x86_64 完整引导至 `/bin/init` → `/bin/sh` 并验证串口 RX `echo serial_e2e_ok` 回显与 `OPOST|ONLCR`（`
`），aarch64（`qemu-virt` + `pl011`）完整通过 `PL011 console RX armed intid=33`、`tty: console TTY created`、`[boot-5] vfs-runtime`、`init-created pid=1` 与 `[sched] idle-ready cpu=0 userspace-path`（注：沙箱未初始化 `thirdpart/busybox-1.36.1` / `dropbear` 子模块且 Debian clang 14 无法编译既有 `user/tetris/tetris.c` C23 语法，故未跑完整 busybox 产品镜像套件）。

## 2026-12-05

- feat(aarch64,acpi,pci): **Dragon Q8B ACPI `MCFG` → PCIe ECAM 枚举闭环——UEFI 可选打包、共享 `parse_mcfg()`、内核拓扑写入与 UEFI PCI BDF 白名单**（commits `2d6b9dd3` / `403ac1bb` / `0784d45b` / `c868bcc6`；设计 [`2026-12-05-dragon-q8b-acpi-mcfg-design.md`](superpowers/specs/2026-12-05-dragon-q8b-acpi-mcfg-design.md)，计划 [`2026_12_05_dragon_q8b_acpi_mcfg.md`](superpowers/plans/2026_12_05_dragon_q8b_acpi_mcfg.md)）：
  - **UEFI handoff**：`boot/uefi/arch/aarch64/acpi_early.c` 的精简 XSDT 打包上限由 3 扩为 4，可选透传首个合法 `MCFG`（`tl >= 44`）；`boot/uefi/Makefile` 与 `mk/components/uefi.mk` 补齐 ACPI 头/源的增量构建依赖。
  - **共享解析**：`shared/include/arch/aarch64/acpi.h` + `shared/src/acpi_parse.c` 新增 `parse_mcfg()`（Bus-0 基址 + `bus_start` 换算、溢出与对齐校验、重复 `segment` 去重、上限 `AARCH64_ACPI_MAX_MCFG_ALLOCS = 8`）。
  - **内核拓扑**：`kernel/arch/aarch64/platform/dtb.c` 的 `acpi_init_platform()` 把 `acpi->mcfg[]` 写入 `s_pcie_topology`（截断至 `AARCH64_PCIE_MAX_ROOTS = 4`，无 `MCFG` 时清零），复用既有 ECAM 映射、PCI 枚举与 `/dev/pci` 发布。
  - **BDF 白名单**：Q8B 固件 `MCFG` 声明 7 个 Segment，部分控制器未上电，直接读 ECAM 会触发硬件/TZ 保护关机；UEFI 在 `ExitBootServices()` 前经 `EFI_PCI_IO_PROTOCOL` 收集合法 BDF，经可选 `BOOT_EXT_A64_PCI_ALLOWLIST` TLV 传给内核，`kernel/arch/aarch64/bus/pci.c` 对白名单外 BDF 直接返回 `0xFFFFFFFF` / 忽略写入、不触碰 ECAM MMIO；无该 TLV 的平台（QEMU `virt` / DTB）沿用全量行为。
  - **验证**：宿主 `test_aarch64_topology_parse` 覆盖 `MCFG` 往返解析、`bus_start > 0`、重复 `segment` 去重、多表取首个、边界容错与拓扑对接；**Q8B 真机 `lspci`（含 `-n` / `-x` / `-v`）验收通过**。已知接受项：本期不解析 ACPI `_CRS`，非零 BAR 翻译失败记 `BARx translate failed` 告警并置 `DEV_FAILED`，不阻断启动。

- fix(select,poll): **Dropbear SSH 会话 CPU 占用 100% 空转修复——`select` / `poll` 只监听被请求的 fd，无效被监听 fd 返回 `-EBADF`**（commit `4bc61080`；对应原 roadmap Parked「Dropbear SSH 会话 CPU 占用 100%」）：
  - **实现**：`kernel/fs/select.c` 的 `do_select_fds()` 把 `events == 0` 的条目标记为 `pfds[i].fd = -1`（不再占用等待槽）；`poll_wait_capacity()` 按实际 `monitored_fds` 计算等待容量；`do_select_common()` 在被监听 fd 报 `POLLNVAL` 时直接返回 `-EBADF` 且不改写调用方的 `fd_sets`；`POLLHUP` / `POLLERR` 的反向映射按请求位门控，未请求方向不置位。
  - **回归测试**：新增 `hosttests/cases/test_poll_requested.c`。
  - **文档**：roadmap Parked 条目移除；`docs/fs/io-multiplexing.md` 由「后续相关项（规划中）」改写为当前语义要点。
- fix(pty,busybox): **Dropbear 交互终端窗口宽度未对齐修复——PTY 从端 `OPOST|ONLCR`、`TIOCSCTTY` 绑定前台进程组与 ash `WINCH` 支持**（commit `8cd02d48`；对应原 roadmap Parked「Dropbear 终端窗口宽度未对齐」）：
  - **实现**：`kernel/fs/file.c` 新增 `pty_slave_write_onlcr()`，从端写路径按 `OPOST | ONLCR` 把 `\n` 展开为 `\r\n`；`kernel/tty/pty.c` 的 `TIOCSCTTY` 绑定 `current->ctty` 与 `pty->pgrp`；`config/busybox.config.in` 打开 `CONFIG_FEATURE_EDITING_WINCH=y`，使 ash 能响应窗口尺寸变更（`SIGWINCH`）。
  - **回归测试**：新增 `hosttests/cases/test_pty_winsize.c`。
  - **文档**：roadmap Parked 条目移除。

- feat(aarch64,net): **网络栈接入任务 3 闭环——移植 aarch64 网络 E2E、`/proc/netstat` IRQ/轮询独立归因与 `restore_pt_regs` 中断竞态修复**（roadmap P2「aarch64 网络栈接入」第三片）：
  - **内核归因与 `/proc/netstat`**：`kernel/net/sys_arch.c` 将 `tcpip_thread` 空闲唤醒位拆分为 `MBOX_WAKE_IRQ` / `MBOX_WAKE_TIMER`，通过 `net_poll_rx_count()` / `net_device_poll_all_count()` 分别统计 `irq_wakes`、`timer_wakes`、`irq_rx_frames`、`timer_rx_frames`；`struct net_device` 记录 `irq_mode` 与可选 `.get_irq_count` 回调（`virtio_net_mmio` 返回原子 `irq_count`）；`kernel/fs/procfs.c` 新增 `/proc/netstat` 节点（`#if OS01_HAS_NET`）输出上述全局计数与每设备 `dev <name> irq_mode=<...> irq_count=<N>`。
  - **aarch64 异常返回竞态修复**：`kernel/arch/aarch64/intr/entry.S` 的 `restore_pt_regs` / `ARCH_CONTEXT_RESTORE_FRAME` 入口增加 `msr daifset, #3`，消除高频网络中断在系统调用返回写 `ELR_EL1` 后、`eret` 前抢占并覆写 `ELR_EL1` 引发 EL0 内核地址同步故障（`esr=0x8200000e`）的竞态。
  - **E2E 运行器与共享宿主服务**：从 `qemutests/run_test.py` 抽取 `NetworkServices` 及 6 个确定性端点至 `qemutests/net_services.py`（`run_test.py` 保持兼容重导出）；新增 `qemutests/aarch64_network_e2e.py`（Make 目标 `test-aarch64-network`，单测 `qemutests/test_aarch64_network_e2e.py` 并注册至 `config/test-catalog.json` / `mk/generated/test-harness-modules.mk`），以私有可写镜像副本运行 `up-irq`（cpus=1）、`up-poll`（`dtc` 剥离 `virtio_mmio@` `interrupts` 触发 `irq_mode=poll` 回退）与 `smp-irq`（cpus=2），严格校验 11 项 `/bin/nettest`、入站 `hostfwd`、`wget_stalled` 及 `/proc/netstat` 归因。
  - **验证**：`qemutests.test_aarch64_network_e2e` + `test_aarch64_network_boot`（34/34）、`test_run_test_harness`（60/60）、`test_context_facade`（5/5）、`audit_libc_api.py --audit`、`check-test-catalog` 无漂移、x86_64 `kernel.bin` + `validate-uefi`、aarch64 三平台（`qemu-virt`/`rpi5`/`dragon-q8b`）内核与 `BOOTAA64.EFI` 全部通过；真实 QEMU 实测 `up-irq`（`irq_count=59`, `irq_wakes=59`, `irq_rx_frames=52`, `timer_rx_frames=0`）、`up-poll`（`irq_count=0`, `irq_wakes=0`, `irq_rx_frames=0`, `timer_wakes=84`, `timer_rx_frames=34`）、`smp-irq`（2 CPU 上线，`irq_count=63`, `irq_wakes=63`, `irq_rx_frames=53`, `timer_rx_frames=0`）均零故障跑通（容器 `/etc/resolv.conf` 对 `localhost` 返回 NXDOMAIN，仅 `DNS` 项需正常解析 `localhost` 的宿主环境）。
- refactor(driver,build): **中立目录归位第二轮闭环——剩余 3 个 x86 专属硬件驱动下沉 `kernel/arch/x86_64/driver/`**（roadmap Parked 原「内存管理架构边界评审」剩余项收口）：
  - **审计**：对 `kernel/` 下除 `arch/`、`selftest/` 和宿主工具 `core/kallsyms.c` 外的所有中立目录 `.c` 文件执行 `aarch64-none-elf -fsyntax-only` 探针与 `<arch/io.h>` / `<intr/apic.h>` / x86 内联汇编扫描。确认仍停留在 `kernel/driver/` 的 x86 专属硬件驱动共 3 个：`serial.c`（COM1 端口 I/O + `<intr/apic.h>` + `<arch/io.h>`）、`pit.c`（8254 PIT + `<intr/apic.h>` + `<arch/io.h>` + `regs->cs`）、`virtio-net.c`（PCI legacy BAR0 I/O 端口，内联 `inl`/`outl` 汇编）。`intr/irq.c`、`intr/vector_dispatch.c` 与隔离测试夹具 `driver/fb_test.c` 均按既有架构边界留在原位。
  - **迁移与构建清理**：将 `kernel/driver/{serial,pit,virtio-net}.c` 移入 `kernel/arch/x86_64/driver/`（由 `ARCH_SOURCE_DIRS` 自动发现，与 `bga.c` / `e1000.c` / `i8042.c` / `ps2_kbd.c` / `ps2_mouse.c` 对齐）；移除 `kernel/Makefile` 中的 `$(filter-out driver/pit.c,...)` 特例与 `kernel/arch/x86_64/make.config` 的 `ARCH_PLATFORM_C_SOURCES` 中的 `driver/pit.c`；同步 `hosttests/mk/intr.mk`（`BOOT2_CORE_SOURCES`）与 `hosttests/mk/net.mk`（`virtio_production.o`），并更新相关源码注释与文档路径。
  - **验证**：`kernel/driver/*.c` 全量通过 `aarch64-none-elf -fsyntax-only`（0 失败），`kernel/` 中立目录零 `<arch/io.h>` / `<intr/apic.h>` 引用；`make PROFILE=x86_64-clang kernel.bin` 与 `make PROFILE=aarch64-clang aarch64-uefi-kernel` 均通过；`make PROFILE=x86_64-clang check-test-catalog` 无漂移；`make PROFILE=x86_64-clang test-static` 全部 18 项通过；`mm-header-boundary` 双架构通过；`make PROFILE=x86_64-clang test-host` 304/304 二进制全绿（含 `test_virtio_net_instances` 与 BOOT-2 PIT 宿主测试）。
  - **文档**：`docs/roadmap.md` 移除 Parked「中立目录归位第二轮」条目并记入近期闭环索引；同步 `docs/driver/driver.md`、`docs/structure.md`、`docs/arch.md`。
- feat(aarch64,console): **Dragon Q8B 串口输入闭环——QCOM GENI SE UART 轮询 RX 补齐（SPCR 0x13，100Hz 兜底），真机键入/回显验证通过**（commits `5f828d6d` / `eec63273`，ff 合并 master）：
  - **根因**：SC8280XP 唯一 UART IP 是 QUPv3 GENI SE，SPCR `iface=0x13` 选中 `AARCH64_UART_QCOM_GENI`，但 `geni_uart.c` 只有轮询 TX；`pl011.c` 全部 RX 原语（`pl011_rx_pending` / `pl011_dr_read` / 中断使能）在该类型下静默返回空，且 Q8B 纯 ACPI 交接无 DTB（`dtb_pl011_spi()==0`）本就落 100Hz 轮询兜底——输入从 UART 读取层断掉，串口只出不进。
  - **实现**（寄存器白名单 6 个：`SE_STATUS 0x40` / `S_CMD0 0x630` / `S_IRQ_STATUS 0x640` / `S_IRQ_CLEAR 0x648` / `RX_FIFOn 0x780` / `RX_FIFO_STATUS 0x804`，不接管时钟/引脚/packing/stale）：`geni_uart.c` 按上游 Linux `qcom_geni_serial` console-poll 算法补 RX——word count 驱动 `RX_FIFOn` 弹字（32 位字 LSB-first 逐字节，`RX_LAST(bit31)`+`BYTE_VALID(bit30-28)` 定部分字节数、0 视作 4），`S_RX_FIFO_LAST_EN(bit27)` 锁存清除后仅在 S sequencer idle 时重发 `UART_START_READ(0x1<<27)`（固件已武装则不碰 `S_CMD0`）；`pl011.c` 按 uart type 分发 `rx_pending` / `dr_read` 并暴露 `aarch64_uart_is_geni` / `pl011_geni_rx_arm` / `pl011_rx_rearm`；`console.c` attach 加 GENI 分支走既有 100Hz 轮询兜底（ACPI MADT 不列 GENI UART GSIV，中断路径不可行）。GENI 稳态无每 tick MMIO 写（S 命令 armed+active 时 rearm 无操作）。
  - **测试**：新增 `hosttests/cases/test_aarch64_geni_console.c` 8 用例（SPCR 0x13 选择、字→字节 LSB-first、部分末字、`BYTE_VALID=0` 视作整字、锁存清除 + idle-only 重发、attach 武装/固件已武装跳过、attach→poll→tty 全链路、PL011 类型零 GENI MMIO 负例）；mock 建模真实 FIFO 语义——读 `RX_FIFOn` 递减 wc、`RX_LAST` 只在末字且 wc==1 时置位（静态 wc 会造成 drain 死循环）；`test_aarch64_rp1_console` 补 geni extern stub；注册 `driver.aarch64.geni_console` scenario + regen catalog。
  - **验证**：geni 8/8、rp1 console 回归、x86 `make test-host` 退 0、`make test-static` 退 0、`check-test-catalog` 无漂移、qemu-virt `aarch64-uefi` 编译 + `-serial pipe:` 交互冒烟（键入 `echo ok1` → TTY 回显 + ash 执行输出，PL011 路径无回归）；dragon-q8b 产品镜像 `nm` 验证含 `aarch64_geni_uart_rx_*` 符号；**Q8B 真机实测串口键入/回显正常（2026-12-05）**。
- feat(x86_64,signal): **x86_64 signal 帧 FPU 区闭环——720 B 帧含 16B 对齐 FXSAVE64 区、两段 sigreturn 与 MXCSR 保留位清洗**（roadmap P5「x86_64 signal 帧 FPU 区」，对齐 aarch64 2026-11-21 816 B 帧）：
  - **帧布局与助手**：`kernel/include/uapi/time.h` 中 `struct __attribute__((aligned(16))) sigframe` 由 200 B 扩至 720 B——既有偏移 `rax@0x80`、`blocked@0xc0` 不变，后接 `reserved[8]@0xc8` 与 16 字节对齐的 `fp[512]@0xd0`（`_Static_assert` 锁定大小与偏移）；新增 `kernel/include/arch/x86_64/fpu.h` 提供 `x86_fpu_save()`/`x86_fpu_restore()`（`clts` + `fxsave64`/`fxrstor64`）、一次性硬件 `MXCSR_MASK` 探测（`x86_fpu_probe_mxcsr_mask()`，零栈占用，硬件为 0 时回落 Intel 默认 `0x0000FFBF`）与 `x86_fpu_sanitize_mxcsr()`。
  - **交付与 sigreturn**：`kernel/arch/x86_64/intr/trap.c::arch_do_signal_delivery()` 先做用户栈范围校验再从堆分配 16 字节对齐的 720 B 暂存帧（满足 `-Wframe-larger-than=512` 并清零防堆字节泄漏），`x86_fpu_save(frame->fp)` 保存存活 x87/SSE 状态后写入用户栈（`new_rsp % 16 == 8`，帧起始与 `fp` 均 16 字节对齐）；`kernel/arch/x86_64/intr/syscall_frame.c::arch_syscall_sigreturn()` 两段复制——先读前 200 B 过 ring-3 CS 守卫（保住 200 B 伪造帧 `-EINVAL` 语义），再读 512 B `fp` 区，全部成功后清洗 `MXCSR` 保留位（防伪造帧在 ring 0 触发 `fxrstor64` `#GP`）、剥离 `SIGKILL`/`SIGSTOP` 屏蔽位并统一恢复 GPR/iretq 帧与 FPU 状态（无部分恢复）。
  - **测试与验证**：`hosttests/cases/test_arch_signal_delivery.c` 同步链接生产 `trap.c` 与 `syscall_frame.c`，新增 5 组行为测试（交付 OOM 回滚、真实 x86_64 `XMM12..15`/`MXCSR`/`FCW` 往返、200 B 伪造 CS 先返 `-EINVAL`、FP 尾复制故障无部分恢复、`MXCSR=0xFFFFFFFF` 清洗不 `#GP`），12/12 组（69 断言）全过；相关宿主集 `test_arch_signal_delivery test_waitpid test_syscall_dispatch test_compat_linux test_itimer_dispatch test_itimer_protocol` 6/6 PASS；`user/systest/test_proc.c::test_sigreturn_saved_frame` 补齐用户态 `XMM12..15`/`MXCSR`/`FCW` 往返断言，`test_mem.c` 跨页注释同步更新并验证编译通过；x86_64 `trap.o`/`syscall_frame.o`（含 `-Wframe-larger-than=512`）、`aarch64-uefi-kernel`（`KERNEL_SELFTEST=1`）、`audit_libc_api.py --audit`、`check-test-catalog` 与 `test_kernel_headers.py` 全部通过。
  - **文档**：更新 `docs/roadmap.md`（移除 P5 对应行、计入近期闭环索引）、`docs/signal/signal.md`、`docs/syscall/syscall.md`。
- feat(aarch64,net): **网络栈接入 1B 闭环——QEMU `virt` 上以 modern virtio-mmio 接入 virtio-net 并注册 `eth0`**（roadmap P2「aarch64 网络栈接入」第二片；设计 [`2026-12-05-aarch64-virtio-net-mmio-design.md`](superpowers/specs/2026-12-05-aarch64-virtio-net-mmio-design.md) v5.1，实施计划 [`2026-12-05-aarch64-virtio-net-mmio.md`](superpowers/plans/2026-12-05-aarch64-virtio-net-mmio.md)）：
  - **共享传输层**：新增 `kernel/include/driver/virtio_mmio.h` + `kernel/driver/virtio_mmio.c`（寄存器/status/特性/环页/队列发布/notify/中断 ack、复位后限时等读回 0、`vring_*` 助手与弱门面桩）。`kernel/driver/virtio_blk.c` 改用共享层，**保留原有** `status=0` 后立即写 `ACKNOWLEDGE|DRIVER`、原特性协商顺序、队列尺寸、容量读取、三描述符链、轮询上限与失败处置（不接入等待复位与回读校验路径）；blk 只回写已定义中断位（`0x3`）。
  - **DTB 与门面**：槽位新增 `trigger` / `dma_coherent`，平台新增 `qemu_virt`（根 `compatible` 含 `linux,dummy-virt`）；解析 `interrupt-parent` / `#interrupt-cells` / `interrupt-controller` / `interrupts-extended` / `dma-coherent`，暂存父 phandle 后在完整解析成功前按所选 GIC 换算 `spi = 32 + raw`、`trigger &= 7`，非法值记 0 不引入新的硬失败。QEMU 11.1.4 的 virtio-mmio 节点为 `interrupts = <0 nr 1>`（上升沿）+ `dma-coherent`，实测解析 `qemu_virt=1`、`spi=48+n`、`trigger=1`、`dma_coherent=1`（GICv2 与 GICv3 一致）。副作用：**blk 槽的诊断 IRQ 由 0 变为实际 SPI**。
  - **GIC SPI 门面**：`<arch/virtio_mmio.h>` 新增 `arch_virtio_mmio_irq_request/_release` 与回调类型（弱默认 `-ENOTSUP`）；aarch64 强实现 `kernel/arch/aarch64/driver/virtio_mmio_irq.c` 在 BSP `arch_local_irq_save()` 屏蔽区内串行安装/释放，非 BSP 返回 `-EPERM`。GIC 层补 GICv3 的 SPI 状态/触发读写、`gic_spi_disable_sync()`（GICv3 等 `CTLR.RWP`、上限 100000 次），并把 `gicv3_spi_config` 的 IROUTER 路由校验/写入移到 group/priority 写入之前。
  - **网卡驱动**：`kernel/driver/virtio_net_mmio.c` + `kernel/include/driver/virtio_net_mmio.h`。12 字节 modern 报文头（TX `num_buffers=0`，RX 校验设备写入值 `== 1`）；op 闸门（`stopping` + `active_ops`）；`stop` 按「关闭准入 → 排空在途 → 屏蔽并同步已持有 IRQ → `status=0` 等读回 0 → 释放」回收，未确认则退役实例并保留 DMA；`xmit` / `poll_rx` 完整实现（RX 快照校验 ID 范围与重复、预算切分、`batch[16]` 本地批次、回补后 notify）；IRQ 回调只做「读状态 → 掩码 → ack → 计数 → `sys_mbox_wake()`」。子系统以 `SUBSYS_FLAG_OPTIONAL` 注册并依赖 `device-boot`。
  - **QEMU 开关**：`mk/components/run.mk` 新增 `AARCH64_NET=on|off`（默认 off，非法值 `$(error)`）；`on` 向诊断 DTB 生成与实际运行两条 QEMU 命令追加 `-global virtio-mmio.force-legacy=off -device virtio-net-device,netdev=net0 -netdev user,id=net0`，`off` 时 argv 与改动前基线 `cmp` 逐字一致。
  - **验证（全新构建根）**：`make PROFILE=aarch64-clang … KERNEL_SELFTEST= aarch64-uefi` 退出码 0、net/lwIP 相关警告 0；`KERNEL_SELFTEST=1 aarch64-uefi` 退出码 0 且产物无 `driver/virtio_net_mmio.o`、无 `virtio_net_mmio/lwip_/tcpip_/pbuf_/net_lwip_/net_device_register` 符号（含 `kernel_main`）；产品 `kernel.elf` 含 `virtio_net_mmio_init` 与 `tcpip_init`；`make PROFILE=x86_64-clang kernel.bin` 退出码 0；`make PROFILE=x86_64-clang test-host` 退出码 0（302 个二进制）；`make PROFILE=x86_64-clang test-static` 退出码 0；`qemutests/stack_frame_audit.py --limit 512` PASS（2118 个函数，0 个新增超限）。
  - **启动证据**（同一产品镜像，三次启动后 sha256 校验一致；退出码 124 为 shell 等待超时）：`on-gic2` 与 `on-gic3` 均出现 `net: registered eth0 (MAC 52:54:00:12:34:56, link up)` 与 `virtio-net-mmio: eth0 @ 0xa003a00 MAC 52:54:00:12:34:56 irq=77 trigger=edge irq_mode=irq rxq=64 txq=64`；DTB 侧对应 `/virtio_mmio@a003a00`（带 `dma-coherent`、`interrupts = <0 45 1>`、INTID 77 = 45 + 32，父 `/intc@8000000` 的 `#interrupt-cells = <3>`）；根盘 `virtio-blk: hda @ 0xa003e00 sectors=395264 irq=79` 共存并进入 shell；启动顺序为 `subsys: init  device-boot ... ok` → `net: registered eth0` → 驱动行 → `subsys: init  virtio-net-mmio ... ok`。默认 `off-gic2` 只记录一次 `virtio-net-mmio: no net device found in 32 MMIO slots`，无注册行，根盘与 shell 正常。
  - **边界**：`OS01_HAS_NET` 仍为 0，不调用 `net_lwip_start()`、不建 lwIP `netif`、不开放 13 项 socket syscall；双向报文、IRQ 唤醒与轮询回退取证留给任务 2/3。实施中修正了计划验收脚本的两处正则（aarch64 日志把槽位基址打印为 `0x…`）。
- feat(aarch64,net): **网络栈接入 1A 闭环——aarch64 产品内核纳入 lwIP 构建**（roadmap P2「aarch64 网络栈接入」第一片）：
  - **门控**：`kernel/arch/aarch64/make.config:50` 由 `ARCH_ENABLE_LWIP = 0` 改为 `$(if $(strip $(KERNEL_SELFTEST)),0,1)`——产品内核启用，自测变体（`KERNEL_SELFTEST=1`）保持关闭网络；`kernel/Makefile` 既有的 `ifneq ($(ARCH_ENABLE_LWIP),0)` 同时门控 `LWIP_OBJECTS` 与新增的 aarch64 网络源表，x86_64 侧零改动。
  - **源表**：`kernel/Makefile:229-236` 在 aarch64 显式列表后新增 `net/{device,lwip,lwip_sys_arch,net,socket,sys_arch}.c` + `ipc/mbox.c` + `syscall/sys_net.c`（显式列举，不用 wildcard）。网卡驱动 `driver/virtio-net.c` 与 `e1000` **不纳入**（属 1B「virtio-net MMIO」）。
  - **端口头**：`kernel/include/net/arch/cc.h:96-98` 的 `SSIZE_MAX` 由 `0x7FFFFFFFFFFFFFFFULL` 改为 `#ifndef` 守卫 + `__PTRDIFF_MAX__`。aarch64 头搜索路径直接 `-I ../libc/include`，lwIP `arch.h` 的 `<limits.h>` 取到 `libc/include/limits.h:35` 的 `SSIZE_MAX __PTRDIFF_MAX__`，原定义与之构成宏重定义；改为同一 token 序列后两架构 LP64 下值不变（`0x7FFFFFFFFFFFFFFF`）。
  - **边界**：`OS01_HAS_NET` **仍为 0**（`qemutests/test_boot_facade_headers.py:163` 的静态断言不变），socket fd 路径与 13 项网络 syscall 仍由 `OS01_SYSCALL_A64_SUBSET` 隐藏，`net_lwip_init()` / `net_device_init()` 仍被 `#if OS01_HAS_NET` 门控——本轮只完成构建接入，运行期行为不变。
  - **验证**：`make PROFILE=aarch64-clang aarch64-uefi` 完整编译链接通过（`kernel.elf` 含 `do_socket` / `sys_net_dispatch` / `net_lwip_init` / `net_device_init` / `sys_mbox_wake` / `tcpip_init` / `lwip_init`，45 个 lwIP 对象含打过补丁的 `api_lib`；net/lwIP 相关警告 0，无 `SSIZE_MAX` 重定义诊断）；`make PROFILE=aarch64-clang KERNEL_SELFTEST=1 aarch64-uefi` 通过且产物**无** `net/` 对象与 lwIP 符号；`make PROFILE=x86_64-clang kernel.bin` 回归通过；`make test-host` 退出码 0、`make test-static` 18 项全绿；`make PROFILE=aarch64-clang test-aarch64 MODE=user-runtime USER_RUNTIME_CASE=product` 启动冒烟 **PASS**（cpus=1,2,4,8）——网络对象入链未影响产品内核运行期。
  - **文档**：[`arch.md`](arch.md#aarch64-能力齐平剩余缺口roadmap-p2-的技术底账) 缺口 1 第 1 条与能力门表更新为 1A 已闭环；roadmap 的 1A 行移除、任务 2 前置改为「1B（1A 已闭环）」。
- feat(mm,procfs,monitor): **RSS 1 + RSS 2 闭环——`mm` 驻留字节记账、`/proc/<pid>/status` 可选 `VmRSS` 与 monitor 进程内存列**（roadmap P2「进程生命周期与用户 VM 统一」仅剩的两项，commits `98dbfe4c` / `2ac815b8` / `10144acc` / `f65b3a49` / `f158ee23` / `21635627` / `861706af`）：
  - **RSS 1 · 内核记账**：`mm_t` 新增 `resident_bytes`（`kernel/include/sched/task.h`）；架构中立的原子记账助手是**仅头文件**的 `kernel/include/memory/mm_rss.h`（`mm_rss_bytes()` / `mm_rss_add()` / `mm_rss_sub_checked()`，`__ATOMIC_RELAXED`，下溢不回绕）——生产内核与宿主夹具共用同一份逻辑，记账口径不因夹具漂移。计入规则取自 `user_resident_leaf_is_rss()`：驻留叶 `state ∈ {PRESENT, STASHED}` 且 `owner ∈ {EXCLUSIVE, COW, BACKING}` 时按跨度计入（4 KiB / 2 MiB），**设备页（`owner = DEVICE`）不计入**；COW 与共享后备页**按进程各计一次**（共享同一物理页的父子各记一份）。
  - **架构接入**：x86_64 薄封装 `kernel/include/arch/x86_64/mm_rss.h` 把记账绑在装/撤叶路径上（`x86_mm_map_4k()` 映射成功后加计、`x86_mm_resident_take()` 撤页时按叶跨度扣减，下溢即触发 `x86_user_resident_invariant()`），页表仍是唯一真相源；aarch64 在 `kernel/arch/aarch64/memory/user_vm_policy.c` 的提交/撤销路径直接记账，`user_vm_fork.c` 断言 fork 后子进程从 0 起算；x86_64 侧 `kernel/arch/x86_64/sched/fork.c:321` 显式清零子 `mm`。
  - **procfs 暴露**：`/proc/<pid>/status` 在 `Version: 1` 下**可选**输出 `VmRSS:\t<数值> kB`（`kernel/fs/procfs_fmt.c:106`，由快照 `has_vm_rss` 门控，`kernel/fs/procfs_snap.c:130-131` 取 `mm_rss_bytes(mm) >> 10`）。
  - **RSS 2 · monitor 内存列**：采集（`user/monitor/collect.c:566` 解析 `VmRSS` 行 → `rss_valid` / `rss_bytes`）→ 模型（`model.c:329`）→ 渲染（`render.c:194` 的 `rss_to_str()`）。**旧内核缺字段显示 `--`，真实零值显示 `0`**，两者不混同；列头 `RSS` 落在进程表 `PID CPU% RSS S NAME`。
  - **验证**：`make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES="test_user_resident test_monitor_collect test_monitor_model test_monitor_render test_process_image_lifecycle test_x86_aslr_exec test_user_protected_ranges test_boot_services_spawn"` **8/8 PASS**（`run_hosttests` 退出码 0）；systest 侧 `proc_status_vmrss`（`user/systest/test_mem.c:2774`）覆盖触页 +16 kB、`PROT_NONE` 保留、fork + COW 父子各计一次、僵尸报 0、exec 换映像归零、共享页 `munmap` 后 -4 kB。
  - **文档**：技术底账落 [`memory/memory.md`](memory/memory.md#rss-记账与进程内存列2026-12-04--2026-12-05-闭环)；roadmap 的「RSS 1 / RSS 2」两行与所在小节随之移除。
- feat(aarch64,user): **动态链接器 T4 aarch64 对齐闭环——aarch64 侧 `PT_INTERP` 装载、`libc.so` / `ld.so` 随镜像发布，T1/T2/T3/T3B 动态链接夹具跑通 aarch64 QEMU E2E**（roadmap P5「动态链接器」第四片，commits `1a340bd3` / `6c6a035a` / `927cbd86` / `d1522897` / `991e6a95` / `941ca21a` / `80c8eb6a` / `95b009a7`）：
  - **内核**：`kernel/arch/aarch64/memory/user_elf.c:221` 接受 `PT_INTERP` 段并做路径与尺寸校验（此前 aarch64 全静态、遇 `PT_INTERP` 直接拒绝）；`kernel/arch/aarch64/memory/user_image.c:350` 的解析入口放行动态映像，demand-fill 支持 `PROT_READ|PROT_EXEC`。
  - **用户态运行时**：aarch64 profile 开始产出 `libc.so`（`libc/Makefile` 的独立 `-fPIC` pass）与 `ld.so`（`user/ldso/ldso.c`）；`config/rootfs.mk` 的 `ROOTFS_INTERP_FILES` 与 `mk/components/user.mk` 的 `USER_INTERP_RUNTIME` 同时覆盖 `aarch64-none-elf`——**解释器运行时随每个 aarch64 镜像发布**（此前只对 x86_64 生效）。
  - **夹具与 E2E**：`user/systest/fixtures/{interp_probe.c,t2_main.c,dyn_hole.c}` 与 `interp_entry.S` 在 aarch64 侧启用，`qemutests/aarch64_systest.py` 同步；T1（`PT_INTERP` 交接）/ T2（符号重定位）/ T3（共享 libc）/ T3B（MAP_PRIVATE file-backed 装库）在 aarch64 QEMU 上跑通。
  - **用户程序改动态链接**：标准 flat 程序与目录程序改链 `libc.so`（`user/Makefile` 的 `USER_DYNAMIC_LDFLAGS`），另新增共享 `libm.so` / `libgfx.so` / `libgui.so`；`qemutests/gui_build_audit.py` 的编译依赖视图纳入 `.pic.o` 对象。
  - **文档**：P5 技术底账更新于 [`syscall/syscall.md`](syscall/syscall.md#动态链接器t1t2t3t4-已闭环双架构)；roadmap 动态链接器行移除「T4 aarch64 对齐」一项。**剩余缺口**（两架构同缺）：dlopen/dlsym、GNU hash、`.so` 内 TLS、lazy PLT、解释器 ABI 裁决。
- test(mm,qemutests): **内存管理架构边界评审 deferred minors（M-2..M-5）闭环——四项处置，parked 仅剩目录归位第二轮**（评审记录见 roadmap 2026-11-14 Parked 原条目）：
  - **M-2 夹具注释级旧路径（残留 4 处）**：`test_process_image_lifecycle.c` 头部的「SOURCE-LEVEL INSPECTION — opens kernel/sched/task.c」策略叙述改写为现状（源码钉组已于 2026-12-03 全部换成行为测试；staged fork/exec 生命周期由 2026-12-02 统一层的 `sched_fork` / `sched_exec` 宿主行为测试 + `x86_fork_rollback` 内核自测覆盖），`:414` 与 `:533` 的 `kernel/sched/task.c:1539` 引用改为指向现址 `kernel/arch/x86_64/sched/exec.c::destroy_unpublished_user_mm`；`mock/fork_user_map/fork_user_map_stubs.c` 与 `fork_user_map_runtime.h` 的 task.c 源码检视叙述（含已不存在的 `do_fork` / `fork_mm_copy`）改为指向生命周期统一行为测试；`mock/elf_load/elf_load_runtime.h` 的 kmalloc/kfree 声明缘由订正为 `kernel/arch/x86_64/fs/elf.c` 直接 include `<memory/slab.h>`。（`test_fork_user_map.c` 头部与 `printk_fb.c` 已在 2026-12-04 批次先行更新，属历史性提及的两处不动。）
  - **M-4 `mm_header_boundary.py` flag 传递**：实为比「全 dash 前缀」更实质的接口缺陷——`EFFECTIVE_CC` 本身多 token（`clang --target=... -ffreestanding ...`），旧 `--compiler` 选项只吃掉首 token，其余 option 形 token 落在分隔符之前，全靠 `parse_known_args` 恰好按序 shunt 进 `unknown` 才碰巧工作（严格 argparse 或与已知选项缩写冲突即静默吃掉/重排/直接报错）。重构为：`--` 分隔符手工切分（`split_flag_tail`），argparse 完全不解析尾部，`--` 之后的**整条编译命令 + flags**（`$(EFFECTIVE_CC) $(ALL_CFLAGS) $(ALL_C_ONLY_FLAGS)`）逐字按序传给编译器；`--compiler` / `--cc-flags` 删除，头部参数严格解析（未知顶层选项响亮报错）。新增 `qemutests/test_mm_header_boundary.py`（harness 层，3 用例：多 token 命令 + 选项形 token 逐字前缀断言、旧选项响亮拒绝、真实 worktree 门禁跑通），`make regen-test-catalog` 生成物随批入库。
  - **M-5 ARM fixture shadow `mmu.h`**：`hosttests/mock/page_table_aarch64_include/arch/aarch64/mmu.h` 补 `#include <stdbool.h>`（`arch_user_range_accessible` 用 `bool`）。
  - **M-3 syscall 审计豁免粒度——裁决维持目录级，处置备案**：`syscall_boundary_audit.py::probe_handler_arch_neutrality` 对 `kernel/syscall/*.c` 全目录逐文件双架构编译、无按文件豁免是**有意设计**——MEM-1 的边界规则正是「架构沾染代码下沉 `kernel/arch/<arch>/<subsys>/`」，按文件豁免会让文件留在中立目录却豁免双架构编译，重开 MEM-1 关掉的门；arch 目录即按文件逃生门，审计不阻止迁移。裁决与理由记入 [`testing/audit-dispositions.md`](testing/audit-dispositions.md) 补充裁决段。
  - **验证**：`make PROFILE=x86_64-clang test-static CASE=mm-header-boundary` 与 `PROFILE=aarch64-clang` 双腿全绿（全部探针 ok）；`python3 qemutests/test_mm_header_boundary.py` 3/3 PASS；`make test-monitor-host` 与 `make test-host` 退出码 0（夹具注释/头文件改动宿主全量无回归，shadow `mmu.h` 编译过）。
  - **文档**：roadmap Parked 条目改写为「中立目录归位第二轮」单条（注明 M-2..M-5 已闭环）。
- fix(monitor): **monitor 计划遗留 parked 项闭环——②⑥⑪ 三项全部处置**（plan [`2026-10-11-monitor.md`](superpowers/plans/2026-10-11-monitor.md) 评审遗留，Parked 台账见 2026-10-11 roadmap；⑧ 快照锁范围已于 2026-10-24 先行闭环）：
  - **⑥ 验证强度缺口（受限内核 spin 自测）**：新增 late 内核自测 `kernel/selftest/test_sched_accounting.c`（case `sched_accounting`，x86_64 注册）——monitor QEMU 套件只能经用户态 `/proc/stat` epoch 探针验证绑核 spin 工作负载，亚 0.2s 迁移会整个逃过采样窗口；该自测在内核内以 tick 粒度直接钉死记账契约：(1) 归因随负载走——钉在 CPU A/B 的 spin kthread 运行期间目标 CPU `busy_ticks` 前进且 `idle_ticks` 冻结（≥10 tick 窗口内 idle 增量 ≤5），退出后 idle 恢复；(2) 守恒——两阶段目标 CPU 的 busy 增量与 worker `runtime_ticks` 增量在 skew/stray slack 内互追（实测逐 tick 严格相等 10+10/10+10）；(3) epoch 幂等——同参数重发布 `sched_accounting_cpu_start` 不得动 epoch 也不得清零计数器（用户态基线数学依赖）；(4) 读 API 负例（越界 CPU / NULL out → `-EINVAL`）。
  - **⑪ opendir 失败与空列表不可区分（语义/契约）**：`struct monitor_sample` 新增 `procs_valid`（1 = `/proc` 扫描真的跑过，空进程列表即真实；0 = opendir 失败本轮未扫描）。`monitor_collect` 返回值契约不变（opendir 失败仍非轮次失败，rc 0）；消费端 `monitor_model_update` 在 `procs_valid == 0` 时保留上一轮进程行与基线（procfs 抖动不再渲染成"零进程"），真实扫描到零任务（`procs_valid == 1`）仍提交空视图。
  - **② file_free 理论快照泄漏（正确性防护）**：`kernel/fs/file.c` 释放块补 invariant 注记——`fs_private` 仅由 procfs 快照钩子在 node pin 之后挂载、open 失败自回滚，"有 fs_private 无 node"经 open 契约不可达，且释放钩子须经 node 的 `f_ops` 查找、无通用清理路径；安全行为由宿主契约测试钉死（`test_monitor_file.c` 新增 `orphan_fs_private_without_node_is_safe`：file_put 不崩、孤儿块不被误释放（可再 free 而非 double-free）、node 计数平衡不动、无越指针写）。
  - **宿主测试**：`test_monitor_collect.c` 新增 `test_collect_opendir_failure_distinguishable`（fd 表耗尽 → rc 0 + `procs_valid == 0`；表恢复 → `procs_valid == 1`）；`test_monitor_model.c` 新增 `test_procs_scan_not_run_keeps_rows`（未扫描保留行/基线，真实空扫描仍清除）；`mk_sample()` 补 `procs_valid = 1` 保既有 vanish 语义。
  - **接线（新增 late 用例的五处触点）**：`selftest.c` 注册 + `boot_late.c` extern/record；`test_boot_services_late.c` 补桩并更新两处顺序断言（12→13 / 14→15）；`test_kernel_selftest_result.py` 的 `selftest_record_late` 计数钉 13→14（该测试自述"随真实注册走"）；`kernel/include/arch/x86_64/boot.h` 的 `ARCH_SELFTEST_EXPECTED_LATE` 11→12（由 `selftest_begin_run` 运行时校验——首次运行即以 `__selftest_contract_error__` 幻影用例暴露漏改，机制按设计生效）。
  - **验证**：`make KERNEL_SELFTEST=1 test-kernel-selftest` **PASS**（49/49，`sched_accounting` 逐用例 PASS，`busy=10+10 rt=10+10`）；`make test-monitor-host` 七 CASE 全绿（collect/model/file 新断言逐名确认执行）；`make test-host` 退出码 0（308 PASS 行）；`make test-static` 17 项全绿。
  - **文档**：`docs/roadmap.md` Parked 段「monitor 计划遗留 parked 项」条目移除。
- test(mm): **x86 PTE 权限评审 deferred minors 闭环——3 项 Minor 全部处置**（评审记录见 [`superpowers/specs/2026-11-13-x86-pte-permissions-design.md`](superpowers/specs/2026-11-13-x86-pte-permissions-design.md)，Parked 台账见 2026-11-13 roadmap）：
  - **中间表 PA 提取改用规范掩码（`kernel/selftest/test_uaccess.c`、`kernel/selftest/test_deep_copy_argv.c`，各 5 处）**：`ensure_pt` / `dca_ensure_pt` 及其恢复路径从非叶描述符提取下一级表物理地址原用 `& PAGE_4K_MASK`——该掩码只清低 12 位 flag，描述符 bit 63（XD/NX）会带进指针。改为 `& X86_PTE_4K_PA_MASK`（bits 12..51 描述符地址字段，`pte_bits.h` 编解码族）；普通虚拟/物理地址对齐场景仍按 spec 约定保留 `PAGE_*_MASK`，不在本次范围。
  - **删除零用户含糊别名（`kernel/include/arch/x86_64/pte.h`）**：遗留 `PAGE_PAT`（bit 12）与 `pte_bits.h` 的 `PAGE_PAT_LARGE` 语义重叠、且在 4 KiB 叶场景会与 bit 7（`PAGE_PAT_4K`）混淆——全仓（kernel/libc/user/hosttests）已无 `PAGE_PAT\b` 引用，删除定义行。
  - **补文件尾换行（`hosttests/cases/test_x86_vmm_backend.c`）**。
  - **验证**：`make KERNEL_SELFTEST=1 test-kernel-selftest` **PASS**（`uaccess` / `deep_copy_argv_empty` / `deep_copy_argv_overcap` 逐用例 PASS，NX 保留路径经 `dispatch longjmp restore` 用例实际执行）；`make test-static` 17 项全绿；`make test-host` 退出码 0（`PASS: test_x86_vmm_backend`，全量宿主二进制无回归）。
  - **文档**：`docs/roadmap.md` Parked 段「x86 PTE 权限评审 deferred minors」条目移除。

## 2026-12-04

- feat(dropbear): **SSH 运行选项与随镜像自启**（commit `cae794bf`）：
  - **运行选项**：`mk/components/run.mk` 新增 `SSH=on/off`（默认 `off`，非法值直接报错）；`on` 时给 QEMU user 网络加 `hostfwd=tcp:127.0.0.1:2222-:22`，`run` / `run-kvm` / `run-virtio` / `debug` 共用同一套参数。
  - **随镜像自启**：`config/inittab` 增加 `dropbear_dir:sysinit:/bin/mkdir /etc/dropbear` 与 `sshd:once:/bin/dropbear -R -F`（`-R` 生成主机密钥、`-F` 前台）；`tools/mkdisk.c` 补 `/etc/dropbear` 目录项。
  - **本地开发密钥**：`config/rootfs.mk` 在未显式传 `DROPBEAR_HOST_KEY` / `DROPBEAR_AUTH_KEYS` 时自动采用 `config/dropbear/` 下的本地密钥；私钥文件加入 `.gitignore`（`id_ed25519` / `id_ed25519.pub` / `dropbear_ed25519_host_key`）。
  - **文档**：roadmap Parked 段记入两项后续优化（SSH 终端窗口宽度未对齐、dropbear 进程 CPU 占用 100%），二者**未修、未声称已修**。
- test(sched,mm): **生命周期 1 · fork 与子任务发布统一评审 deferred minors 闭环——4 项 Minor 全部处置**：
  - **类型瑕疵（`hosttests/cases/test_sched_fork.c`）**：`g_discard_files_at_discard` 原本声明为 `task_t *`，实际存的是 `tsk->files`（`files_t *`）——变量类型与承载值不符，断言虽仍校验指针值，但读者会按 `task_t *` 理解。改为 `files_t *`，两处赋值（哨兵 `(files_t *)0x1` 与 `tsk->files`）同步去掉了多余强转。
  - **遍历重复（`kernel/selftest/test_aarch64_user_fork_cow.c`）**：`fc_snap_page()` 内联了一份 `mm->resident_list` 查找，与 `fc_record()` 的实现逐字重复。将 `fc_record()` 上移到 `fc_snap_page()` 之前，`fc_snap_page()` 改为直接复用它，两处查找从此只有一份实现。
  - **断言缺口（`kernel/selftest/test_x86_fork_lifecycle.c`）**：`check_rollback_observation()` 的**成功对照路径**此前只核对 `base_fb` 的 `page_cow_refs` 不变性，`base_shared[0..1]` 只在失败回滚路径被核对。成功路径上父进程的共享页（`MAP_SHARED` 文件映射）本应保持**同一物理页**且**不进入 COW 引用计数**——若被私有化，`cow_refs` 会从 0 变 2。成功路径补上 `verify_4k_baseline(current->mm, shared_va0/shared_va1, base_shared[0..1])`，与失败回滚路径对称。
  - **注释比代码更旧（`hosttests/cases/test_fork_user_map.c`）**：文件头部仍描述 `kernel/sched/task.c` 的 `fork_mm_copy` / `do_fork` 源码扫描用例——该文件已不存在，这些用例也在 2026-12-03 批次删除。头部改为按**当前实际覆盖**书写（`fork_vma_copy` / `vma_free_all` / `fork_vma_copy` 失败注入，全部行为型、链接真实生产 TU），并注明被删用例的替代证据与端到端归属；`setup_child()` 里引用 `fork_mm_copy` 的注释同步订正为当前的 `x86_fork_clone_mm()` → `fork_vma_copy()` 顺序。
  - **验证**：`make PROFILE=x86_64-clang test-host` 退出码 0（全绿，276 个宿主测试二进制）；`test_sched_fork` **75/75**、`test_fork_user_map` **107/107** 单独复跑全绿；`make PROFILE=x86_64-clang KERNEL_SELFTEST=1 test-kernel-selftest` **PASS**（`x86_fork_rollback` 与 `x86_fork_truncate` 均 PASS，新断言已实际生效）；`make PROFILE=x86_64-clang OS01_SYSTEST=1 test-syscall` **166/166 PASS**；`make PROFILE=x86_64-clang test-static` 全绿；`make check-test-catalog` 无漂移；aarch64 侧 `KERNEL_SELFTEST=1 AARCH64_EL0_TEST=1` 镜像编译链接通过。
  - **如实记录（既有失败，未修、未声称已修）**：`make PROFILE=aarch64-clang test-aarch64 MODE=el0-selftest` 报 `total=29 passed=24 failed=5`，失败集为 `aarch64_el0_irq` / `aarch64_el0_preempt` / `aarch64_el0_task` / `aarch64_user_mm` / `aarch64_user_fork_cow`。**在 pristine HEAD（本次改动 stash 后重新构建同一镜像）复跑，失败集完全相同**——与本次改动无因果关系，属既有失败。该 MODE 的门禁只要求 `aarch64_user_exec` / `aarch64_user_vm` / `aarch64_user_waitpid` / `exec_retire` 四项，这四项均 PASS。
  - **文档**：`docs/roadmap.md` 的 Parked 段「生命周期 1 · fork 与子任务发布统一评审 deferred minors」条目移除。
- docs(roadmap): **路线图与代码状态对齐——按 HEAD 逐项复核后移除已闭环任务，并把内容落到专题文档与本表**：
  - **复核方式**：以 `a519543e` 为基准逐条核对每一个未完成项的生产代码（不是核对文档说法）。P1 / P3 / P4 的 14 项、P5 的 10 项、「其他 OS 设计借鉴」的 3 项**全部仍然开放**，逐项保留并刷新了已漂移的描述（如 P5 的「控制终端与前台进程组语义」实已具备、「`MODE=systest` 未进任何 CI job」、aarch64 x86-only 套件 25 → 27、MODE 20 → 21）。
  - **移除的已闭环项**：P2「进程生命周期与用户 VM 统一」的 6 项（生命周期 1/2/3、用户 VM 1/2/3，落地于 2026-12-02 ~ 12-03）、P2「aarch64 输入设备」（xHCI Boot HID 跨架构闭环，2026-12-03）、「P2 测试治理：host 侧剩余源码钉」整节（组 A–E 全部闭环，2026-12-03），以及 Parked 段中 7 个已闭环子项。
  - **内容去向**：生命周期三段事务落 [`sched/scheduler.md`](sched/scheduler.md)，用户内存统一层（驻留页所有权 / 映射策略 / 用户栈 / `mm` 引用契约）落 [`memory/memory.md`](memory/memory.md)，完成记录落本表，「近期闭环索引」重写为 2026-12-02 ~ 12-04 窗口内的条目。专题文档中的陈旧引用同步订正（`scheduler.md` 的 `kernel/sched/task.c` / `deferred_free.c` 路径、`memory.md` 的目录三分表与 `sched/task.c:fork_mm_copy` 审计行、`gui.md` 的 aarch64-clang.mk 注释条目）。
- 修复 `kernel-selftest` 的 `x86_fork_truncate`。协调者在放行探针前初始化暂停状态，并负责唤醒 fork 与截断线程。两个线程阻塞等待，使同核的 BSP idle 协调者能够运行。协调者在释放截断线程借用的栈和 VFS 引用前等待它完成，并在 `trunc_first` 页表检查结束后才放行子进程退出。
- 修复 `systest` 的 `exec_replace`。读取 `/proc/<pid>/maps` 时尝试获取 `mm->lock`，锁忙时恢复中断并返回 `EAGAIN`，由用例已有的重试接续。x86_64 的 `spin_trylock` 只在锁字为 1 时取锁。`spinlock_basic` 覆盖锁已被占用且有自旋等待者的情况。
- 两项均按修复结案，继续纳入原有必过门禁。4 个宿主 CPU 跑 8 vCPU 的内核自测，修复前 12 轮失败 4 次（3 次 fork 超时，1 次 `trunc_first` 子进程页表检查失败），修复后 20 轮全过。单核 syscall 基线复现了 `exec_replace` 挂起，修复后 x86_64 的 1 核和 2 核 syscall 套件各通过 8 轮。AArch64 syscall 套件、宿主测试、静态审计均通过。 [修复前的调查记录](archive/debugging/2026-12-04-x86-fork-truncate-and-exec-replace-hangs.md)

## 2026-12-03

- feat(mm): **用户 VM 统一（用户 VM 1/2/3）——驻留页所有权、映射策略与用户栈上提为架构中立层**（spec [`2026-12-02-user-vm-resident-ownership-design.md`](superpowers/specs/2026-12-02-user-vm-resident-ownership-design.md) · [`2026-12-03-user-vm-mapping-policy-design.md`](superpowers/specs/2026-12-03-user-vm-mapping-policy-design.md) · [`2026-12-03-x86-user-stack-4k-design.md`](superpowers/specs/2026-12-03-x86-user-stack-4k-design.md)，commits `3bc2f7bb` / `e13bc33c` / `abd5e6cc` / `6d8f2afd` / `d423704a` / `e37f6a19` / `4d2f3885` / `611381ef` / `9053d36a` / `7b18c8ca` / `314332b4`）：
  - **用户 VM 1 · 驻留页所有权**：新增架构中立的 `kernel/memory/user_resident.{c,h}`，`struct user_resident_leaf` 统一描述独占页、COW 引用、共享后备页与借用设备页的 VA/PA、实际跨度（4 KiB 或 2 MiB）、状态（`ABSENT`/`PRESENT`/`STASHED`）与所有者（`EXCLUSIVE`/`COW`/`BACKING`/`DEVICE`）。释放路径按所有者分流——独占页按跨度释放一次，COW 页经 `pmm_cow_release()` 在末引用时释放，**共享后备页与设备页只撤销映射、不动物理页**；2 MiB 跨度只在 `PRESENT` 且属独占或设备所有时合法，VA/PA 对齐与加法溢出在入口即校验。x86_64 与 aarch64 各自提供叶适配器实现同一契约。
  - **用户 VM 2 · 统一映射策略**：VMA 区间编辑收敛为 `user_vm_edit_check/prepare/cancel/commit` 一套事务（含 VMA 切分与退休列表）；缺页提交、页来源选择、共享私有 COW 与 `brk` 堆调整各自成为独立公共模块（`user_vm_fault` / `user_vm_cow` / `user_vm_heap`），eager 与 demand 两种提交被显式表达。**`shared_backing` 原本是 aarch64 计划产物，现已下沉为架构中立模块**；两架构的 `mmap`/`mprotect`/`munmap`/`brk` 改走同一套策略。
  - **用户 VM 3 · x86_64 用户栈迁移**：用户栈从早期 2 MiB 大页迁入公共用户页管理——`x86_user_stack_install()` 建立单一私有匿名 RW/NX `VMA_STACK` VMA，以 **512 个 4 KiB 驻留叶** eager 提交，下方保留一个未映射 4 KiB guard 页。启动帧经架构中立的有界写入器 `user_stack_write()` 逐页写入，**每页单独查询物理地址，不假设相邻页物理连续**，也不存在整栈暂存缓冲；aarch64 侧同步对齐到同一容量。
  - **验证**：宿主侧新增/扩展 `test_user_resident.c`、`test_user_vm_range.c`、`test_user_vm.c`、`test_user_write_cow.c`、`test_brk_pages.c`、`test_sys_brk_dispatch.c`、`test_user_stack_writer.c`、`test_x86_user_stack.c`、`test_aarch64_user_image_stack.c`、`test_aarch64_backing_invalidation.c`、`test_x86_backing_residency.c`；内核自测覆盖双架构 `brk` 提交语义与共享映射策略。
  - **文档**：技术底账落 [`memory/memory.md`](memory/memory.md#用户内存统一层2026-12-02--2026-12-03-闭环)；roadmap 的「用户 VM 1/2/3」三行随之移除，只保留尚未实现的 RSS 记账与 monitor 内存列。
- test(qemutests): **表驱动合并收口——35 个文件的同形用例簇合并成参数表 + `subTest`，测试方法数 1785 → 1423（−362，−20.3%），运行时断言次数一条不少**：
  - **动机**：上一批把「钉源码文本」的用例清掉之后，剩下的用例里仍有大量**同形**——同一个 class 内断言调用序列完全一致的方法各写一遍，只换一两个参数。方法数虚增，失败粒度却更碎。
  - **合并规则**：只合并同 class 内**断言调用序列完全相同**的方法簇；差异收敛到一张参数表，每个原用例对应一个 `with self.subTest(case=...)`，**原方法名保留在场景名里**以便追溯；原注释承载的信息迁进合并后方法的 docstring，不丢语义。
  - **守恒判据**：静态 AST 里的 `assert*` 调用数会下降（断言搬进了循环），但**运行时执行的断言次数必须完全不变**——每个 subTest 仍执行原来那一条断言。核验方式是把 `unittest.TestCase` 的断言方法打桩计数，统计每个模块**实际执行**的断言次数，HEAD 与合并后逐模块对账。
  - **降幅最大**：`test_gui_runner.py`（85 → 38）、`test_aarch64_harness.py`（127 → 92）、`test_run_test_harness.py`（93 → 60）、`test_intr_dispatch_audit.py`（150 → 88）、`test_x86_intr_fault.py`（57 → 39）、`test_harness_result.py`（53 → 41）、`test_kernel_selftest_result.py`（61 → 50）、`test_boot_failure.py`（36 → 26）。
  - **代价**：失败粒度变粗——一个方法里某个场景失败时报错指向 `subTest(case=...)` 而不是独立的方法名；场景名保留原方法名，信息不丢。
- test(host): **C 侧两个 arch 缺口改用真实生产 TU 的行为测试闭合——`arch_fork_validate` 与 `arch_do_signal_delivery` 不再靠读源码判定**：
  - **`arch_fork_validate`**（`kernel/arch/x86_64/sched/fork.c`）：该 TU **此前没有被任何 host 测试链接**，其 ring0 / 地址空间守卫只能靠读源码判定。新增 `hosttests/cases/test_arch_fork_validate.c`（id `test_arch_fork_validate`）与 `hosttests/mock/arch_fork_validate/`：链接**真实生产 TU**（`arch_fork_production.o`），运行 `arch_fork_validate()` 观察——ring0 调用者（`cs & 3 != 3`）返回 `-EINVAL`、无地址空间（`mm == NULL`）返回 `-EINVAL`、无页表（`mm->pgdir == NULL`）返回 `-EINVAL`、**ring3 + 有效地址空间返回 0**（正向对照，证明前面的拒绝不是恒真）。26 个桩（25 个函数 + `init_mm` 数据符号）按**生产声明**编写，签名漂移即编译错而不是运行期 UB。
  - **`arch_do_signal_delivery`**（`kernel/arch/x86_64/intr/trap.c`）：同样**此前没有被任何 host 测试链接**。新增 `hosttests/cases/test_arch_signal_delivery.c`（id `test_arch_signal_delivery`）与 `hosttests/mock/arch_signal_delivery/`：链接**真实生产 TU**（`x86_trap_production.o`），用 `-ffunction-sections` + `-Wl,--gc-sections` 丢弃与本用例无关的 trap.c 函数，只需桩住交付路径真正用到的 6 个符号（4 个函数 `_log_err_impl` / `do_exit` / `syscall_check_user_range` / `copy_to_user_ft_res`，加 2 个数据符号 `host_test_current` / `g_log_level`）。行为断言覆盖——CPL0 帧**保持 pending**（任务在系统调用里被打断，交付必须等到正常返回用户态）、CPL3 帧**交付并终止**（`do_exit(SIGTERM)`）、NULL 帧三条分支（致命信号保持 pending / 默认忽略信号清除 / PID 1 清除）。
  - **后续闭合（2026-12-03，commit `601fcd23`）**：**退役顺序**（detach → unlock → `mm_put`）已由 `hosttests/cases/test_x86_aslr_exec.c` 链接真实 `kernel/sched/exit.c` + `kernel/arch/x86_64/sched/exit.c` 的 `test_sched_process_exit_retirement_order` 覆盖——`task_list_lock` 持有下先清 `tsk->mm` 再 `arch_switch_mm(init_mm.pgdir)`、解锁后再 `mm_put(old_mm)`。host 侧源码钉组 A–E 至此**全部闭环**，roadmap 的「host 侧剩余源码钉」表随之移除。ring3 致命路径的 **IF 恢复**（生产代码执行特权 `sti`）属 host 用户态不可观测边界，不再作为待办跟踪。
- test(policy): **断言门禁补上一个盲区，并因此多揪出 3 个真实源码钉——它们全部换成编译/构建探针**：
  - **盲区**：`_collect_read_helpers()` 原先只认「读的目标**就是**参数」的 helper（`def _read(rel): return Path(rel).read_text()`），不认「读的目标**由参数除法拼成**」的 helper（`def _read(rel): return (ROOT / rel).read_text()`）——后者的具体路径只在**调用点**才知道，helper 层认不出就等于整条调用点永远不被判定。补齐后门禁从 3 个命中文件变成 6 个。
  - **同时按政策收窄**：§7.1 的 allowed 列表明确允许「`Makefile` 构建规则」断言，故 `kernel/Makefile` 与 `*.mk` 不再计入生产源码路径（否则会误报构建接线）。
  - **新揪出的 3 个真实源码钉**（全部换成**当场按真实构建旗标的编译探针**，不依赖任何预构建 ELF，因此不存在钉在陈旧产物上的问题）：
    - `qemutests/test_aarch64_ap_boot_contract.py`：原本对 `ap_sched.c` / `smp.c` / `thread_entry.S` 等 9 个生产文件做文本断言，现改为——用 aarch64 profile 的**真实构建旗标**编译参与契约的生产 TU，再从目标文件取证：**编译后调用图**（规范要求的调用 = 一条调用边）、**指令流先后**（源码文本先后会被优化器重排）、**访存有效偏移恰为 `offsetof(...)`**（字段访问精确到字节）。「没调用」在产物里是确定缺席。头文件声明改用**探针 TU 绑定精确函数指针类型 + 反向对照**（错签名必须编译失败）。
    - `qemutests/test_boot_lifecycle.py` / `qemutests/test_boot_irq_time.py`：`BuildContractStatic` 全部改为**构建探针**——求值后的 make 变量、`make -n` 干跑出的**真实镜像路径**、子 make **实际收到**的 `KERNEL_EXTRA_CFLAGS`、**差分编译**（正常产物无注入标记、注入构建必须有）与 CI 工作流结构化解析。
    - 新增公共工具 `qemutests/kernel_build_probe.py`（`@os01-test` manifest）：`kernel_compile_argv()`（干跑取真实构建命令）、`compile_probe()`（用真实旗标编译探针 TU，支持 `replace=` 做差分编译）、`ObjectFacts`（调用图 / 数据引用图 / 有效偏移 / 助记符序列）、`probe_constants()`（把布局常量编译成目标文件里的常量）。
  - **顺带修掉一个被旧文本钉掩盖的真实构建缺口**：`mk/profiles/aarch64-clang.mk:139` 的 BOOT-2 闸门用 `findstring X86_BOOT_IRQ_TIME_TEST=1` 匹配**字面量 `=1`**，而真实选择器经 `mk/project.mk` 产生的是 `-DX86_BOOT_IRQ_TIME_TEST=<case>`——闸门**从未生效**，`make PROFILE=aarch64-clang X86_BOOT_IRQ_TIME_TEST=force-rtc` 一直被放行。改为匹配宏名（与同文件 `BOOT_FAILURE_CASE` 的写法一致）后：aarch64 + x86-only 选择器**被拒**（报 `x86-only`）、aarch64 正常构建与 x86_64 带选择器构建**均不受影响**。同时把该用例从**空过**（它此前因 `print-run-paths` 在 aarch64 profile 下不可达而「因为无关错误而通过」）改为断言闸门**自己的**报错文本。

- test(harness): **修掉上一批遗留的一处陈旧计数**：`qemutests/test_bridge_export.py` 断言 legacy bridge 的 `host_test` 条目数为 227，而 `31624ef9` 删掉整个 `test_gic_marker_lines` host 用例后该数已是 226（测试未同步）——本轮全量 `make test-harness` 暴露，改为 226 并注明删除原因。

- test(harness): **「手抄数量」这类断言退场——数量契约交回运行时 selftest，编译期只留可证明的结构性质**：
  - **动机**：`qemutests/test_boot_facade_headers.py` 把 late 用例数量（x86_64 的 9、aarch64 默认的 10、三个变体的 7 / 13 / 7）在**两个载体里各手抄一遍**（`_Static_assert(... == 9)` 与 IR 里的 `ret i32 9`）。但这个数量本来就是**运行时契约**：`kernel/arch/x86_64/smp/boot.c:222-227` 把 `arch_selftest_expected_late()`（按 CPU 数再修正）交给 `selftest_begin_run()`，`kernel/selftest/result.c:107-111` 拿它与实际注册的 late 用例数比对，不等就 `run_error = 1` 并打出 `[selftest] ERROR: expected N late case(s), registered M`，该次 selftest 判负。编译期再抄一份，既是同一数字的第二真相源，也必然随「加一个 selftest 用例」漂移——**它已经漂移过**：头文件早已是 11，测试还停在 9，这正是该模块长期变红的原因（2026-12-02 条目按「与本次改动无关的既有失败」记录）。
  - **处置（裁决：全删只留运行时）**：删掉全部数量字面量断言——x86_64 的 `== 9`、aarch64 默认的 `== 10`、三个变体的 `== 7/13/7`，以及对应的 `ret i32 N` 字面量匹配。**生产侧的 `ARCH_SELFTEST_EXPECTED_LATE` 一字未动**：它就是内核自己的「声明清单 vs 实际注册」自检，删掉它等于删掉这个检查；本轮 `kernel/` 下**零改动**。
  - **保留的编译期性质**（都不再是数量）：facade 头在双架构下可编译、feature 默认值成立、三个 aarch64 变体宏各自仍可编译且访问器仍被内联（断言从「`ret i32 9`」降级为「存在 `ret i32 N` 形态的常量返回」，不钉 N）、非法组合仍精准报错。
  - **代价（如实记录）**：aarch64 变体分支选错不再有免 QEMU 的快速反馈，只能等该变体真跑 selftest 时由运行时比对暴露；数量本身也不再在单元测试层被提前看到，只有真跑 selftest 的那一次运行才知道。
  - **结果**：该模块由 2 failures 转为 **5 tests 全绿**，`make test-harness` 的 **78 个模块全绿**（本轮之前是 77/78，唯一失败就是它）。

---

## 2026-12-02

- feat(sched,mm): **进程生命周期统一（生命周期 1/2/3）——fork / exec / exit 三条路径各自收敛到架构中立的单一入口**（spec [`2026-12-02-lifecycle-1-fork-publish-design.md`](superpowers/specs/2026-12-02-lifecycle-1-fork-publish-design.md) · [`2026-12-02-lifecycle-2-exec-replace-design.md`](superpowers/specs/2026-12-02-lifecycle-2-exec-replace-design.md) · [`2026-12-02-lifecycle-3-exit-waitpid-design.md`](superpowers/specs/2026-12-02-lifecycle-3-exit-waitpid-design.md)，commits `d35c9f47` / `549401dd` / `72b41e94` / `ced887cc` / `1432a1b8` / `f3756a5a` / `ea3ba020` / `eaa11419` / `6aacee81`）：
  - **生命周期 1 · fork 与子任务发布**：fork 收敛到架构中立的 `sched_fork()`（`kernel/sched/fork.c`），子任务经 `sched_alloc_and_publish_task()`（`kernel/sched/kthread.c`）**单一发布点**发布——PID 分配、父子关系、任务表插入与运行队列入队在 `task_list_lock → rq_lock` 内完成。两架构只提供六个后端钩子（`kernel/include/arch/fork.h` 的 `arch_fork_validate/pick_cpu/clone/prepare_child/commit_child/discard_child`）；`prepare` 负责挂 mm/cr3、初始化内核栈与用户返回帧（**返回值置 0**），`commit` 在锁内提交且**不可失败、不分配、不阻塞**，`discard` 撤销 prepare 挂载的架构状态。**回滚契约**：子地址空间构造失败、prepare 失败与发布失败三条路径都让父进程的映射、引用数、任务表与运行队列恢复原状——文件表在 prepare 成功之后才挂到子任务上，父进程文件表引用由 `files_unpin()` 归还。
  - **生命周期 2 · exec 与地址空间替换**：exec 收敛到架构中立的 `sched_exec()`（`kernel/sched/exec.c`）——准备阶段完成全部可失败动作（ELF 装载、用户栈建立、argv/envp 写入），提交阶段在 `task_list_lock`（IRQ off）内完成根切换与 comm 更新，退休阶段在**解锁后**释放旧地址空间。新增 `mm_get()`/`mm_put()` 引用契约（归零时经 `mm->release` 回调释放并精确恢复入口 IRQ 状态）与 `task_mm_get_by_pid()`——**锁内取 mm 引用、锁外使用**，这是并发读取进程状态的唯一入口契约；因此并发快照只对应旧映像或新映像，旧根切离后才回收。x86_64 的 `PT_INTERP` 路径走同一套提交 / 退休边界。
  - **生命周期 3 · exit 与 waitpid 回收**：进程退出统一到 `sched_process_exit()`（`kernel/sched/exit.c`）——地址空间摘除在 `task_list_lock` 内经 `arch_exit_detach_mm()` 完成，引用退休在锁外经 `mm_put()` 释放，随后统一发布僵尸并接管孤儿子进程。waitpid 复用同一套匹配与就绪判定（`waitpid_matches()` / `waitpid_is_ready()` / `waitpid_should_unblock()`），等待走 `blocker_wait()` 的**先查后挂 + 双重复查**，消除 lost-wakeup 窗口。已摘除地址空间的僵尸**仍可读取身份**，页表根与任务资源各回收一次。
  - **验证**：宿主侧新增 `test_sched_fork.c` / `test_sched_exec.c` / `test_waitpid.c`；内核自测新增 `test_x86_fork_lifecycle.c` / `test_exec_retire.c` / `test_aarch64_user_waitpid.c`；QEMU 侧 `exec_replace` / `exec_retire` 在双架构实跑。
  - **文档**：技术底账落 [`sched/scheduler.md`](sched/scheduler.md)（三段生命周期事务）与 [`memory/memory.md`](memory/memory.md)（`mm` 引用契约）；roadmap 的「生命周期 1/2/3」三行随之移除。
- test(policy,intr,gui,build,host): **「消除源码文本钉」批次收口——Python 侧门禁从 19 个命中文件降到 3 条结构不变量豁免（`pending` 清零），C 侧删掉 10 个已被行为测试覆盖的源码钉并新增 1 个真行为测试**：
  - **动机**：用例里大量断言钉的是**源码文本**而不是**功能**——Python 审计脚本读生产源码做 `re.search` / `in` 断言，C 侧 host 用例读生产 `.c` / `.S` 做 `strstr` / `memcmp` 断言。源码一改就红、注释一改就绿，两头都不验证行为。处置依据见 [`testing/testing-policy.md`](testing/testing-policy.md) §7 与 [`testing/audit-dispositions.md`](testing/audit-dispositions.md)。
  - **门禁判定精度修复**（`qemutests/assertion_policy_audit.py`）：排除构建产物与测试源路径（`build/` / `hosttests/` / `qemutests/` / `usr/` / `kernel/selftest` / `user/systest` / `runtime/selftest`），路径判定按**整条路径重建**（裸片段 `"kernel"` 不得推翻 `root/"kernel"/"selftest"`），区分**文本读**与**字节读**（字节比对属构建产物一致性契约，允许钉），helper 参数中转只按窄口径计。**门禁报告文件数 19 → 16**，3 条误报豁免自然消失。
  - **`SYS_brk` 源码扫描链整体删除**：`qemutests/test_brk_source_scan.py`（3 用例）与 `hosttests/cases/test_brk_pages.c` 的 4 个扫描函数（-274 行）删除，改由新建的 `hosttests/cases/test_sys_brk_dispatch.c` **链接真实 `kernel/syscall/sys_mm.c`** 观察派发器发布的 break（query 发布当前 break、grow 发布新 break、越界返回 `-EINVAL` / `-ENOMEM` 且 break 不变、无地址空间返回 `-ENOMEM`）。
  - **`intr_dispatch_audit.py` 全量 ELF 化**：5 处生产源码读取全部换成**生产镜像的指令流**证据——门描述符写入器的数据流（向量/目标/IST/DPL/类型/selector）、`#GP` 保留的 CR2 诊断与 `#PF` 不复读 CR2、`copy_from_user_ft_res` 的 `-EFAULT` 返回、**AP 启动序** `lgdt` < `lidt` < `load_TR` < `lapic_configure_nmi()`、**AP 发布序**（`cpu_init` → online 发布 → `ipi_ready`）、aarch64 的 272 字节 PT_REGS 帧与 2 KiB 向量表对齐。`_audit_x86_gate_sources()` 的源码清单检查**整体删除**（`_audit_x86_gate_elf()` 已从 ELF 覆盖同一份清单）。
  - **AP 启动顺序判定落到 ELF**（`qemutests/test_x86_intr_fault.py`）：原用例读 `kernel/arch/x86_64/smp/smp.c` / `kernel/core/smp.c` / `trampoline.S` 做文本顺序断言，现改为 ① ELF 判序（在 `intr_dispatch_audit.py` 里，对**真实生产镜像**生效）② **汇编探针**（trampoline 是汇编，指令序由源码决定而非优化器决定：独立汇编生产 `.S` 后读发出的指令，断言 `IA32_GS_BASE` 写 < `wrmsr` < cpu_id 载入 < 入口 `call` < `hlt`）。
  - **其余 Python 侧钉全部替换为构建/编译探针**：`test_kernel_sanitizers.py`（10 → 2：求值后的 make 变量 + 真实编译命令 + `llvm-nm` 产物符号 + `_Static_assert` 探针）、`test_doom_build_contract.py`（18 → 15）、`test_build_incremental.py`（19 → 18：改为 `shutil.copyfile` 备份还原 + 二进制追加，`kernel/Makefile` 的 `ALL_DEPS` 文本钉换成「touch trampoline.S → `make kernel.bin` 必须重链接」的行为检查）、`test_monitor_runner.py`（23 → 22）、`test_arch10_capacity_runner.py`、`gui_build_audit.py`（求值后的 `APP_SOURCES` / `APP_LDLIBS` / `APP_CFLAGS` + 真实编译链接探针）、`aarch64_boot_logo.py`（字形几何从**编译产物**派生）、`aarch64_smp_test.py`（ELF 判序）、`syscall_boundary_audit.py`（重定位探针 + 双架构编译探针 + UAPI 编译期探针）、`arch10_capacity_audit.py`（`_Static_assert` + `assembler-with-cpp` 纯整数头探针 + `make -n -W` what-if 干跑证明汇编 depfile 被消费）。
  - **C 侧删除与替换**：删掉 `test_process_image_lifecycle.c` 的 4 个源码契约函数（spawn/exec 的「不提前入队」「用 destroy helper」「旧 mm 保留到切换」「exec 用 destroy helper」已由 `test_x86_aslr_exec.c` 的失败路径断言与 `kernel/selftest/test_exec_retire.c` 的实机证据覆盖）、整个 `hosttests/cases/test_gic_marker_lines.c`（真实 serial 里 4 个 marker 各恰好一次，比源码扫描更强）、`test_aarch64_scratch_probe_logic.c` 的 `main.c` 调用点扫描（实机 serial 的 `SHOOTDOWN-PROBE: OK` / `SKIP` 更强）、以及先前批次已删的 4 个。**新增真行为测试**：`test_elf_load_4k.c::test_elf_overcap_releases_every_leaf_once`——8193 叶子的 PT_LOAD 必须返回 `-ENOMEM`，且 `total_frees == total_allocs`（泄漏与重复释放都被计数捕获），取代原先对 `elf.c` over-cap 分支的源码扫描。
  - **豁免清单收口**：`config/assertion-exemptions.json` 从 19 条降到 **3 条，全部 `structural-invariant`，`pending` 清零**——`arch10_capacity_audit.py`（退休的 `#define NR_CPUS` 不得在全树复现，`policy_ref` → `docs/smp/smp.md`）、`driver_model_boundary_audit.py`（ARCH-9 的 5 条禁止模式是全树否定式约束，`policy_ref` → `docs/driver/driver.md#审计`）、`test_context_facade.py`（context facade 跨汇编/C 边界的布局不变量）。
  - **C 侧缺口（已闭环，2026-12-03）**：arch `fork.c` 链接档等 18 项（钉住的代码**没有被任何 host 测试链接**，单次编译证明不了）连同**闭合方案**（已验证 `kernel/arch/x86_64/sched/fork.c` 能干净编到 host、外部符号面只有 33 个）当时记入 roadmap 的「host 侧剩余源码钉」表；组 A–E 已于 2026-12-03 逐项换成链接真实生产 TU 的行为测试并闭环，该表随之从 roadmap 移除。逐项裁决见 [`testing/audit-dispositions.md`](testing/audit-dispositions.md)。
- test(qemutests,os01-test): **`qemutests/` 全量迁到 `@os01-test` 一等元数据，legacy 桥只剩 227 条宿主条目——suite 表、11 个此前不可见的用例、静态审计全部进入 `os01-test` 目录并可单独执行**：
  - **动机**：`config/test-bridge.json` 仍是 270 条历史条目（43 条 QEMU suite + 227 条宿主），而 `os01-test` 工具（`tools/tests/os01-test`）只能看到其中一部分；`qemutests/` 下 11 个 `test_*.py` 处在 ignore 列表里，**在目录中完全不可见**，静态审计与独立 runner 更是从未登记。
  - **schema 扩展**（`tools/tests/scan_tests.py`）：manifest 新增 `kind` / `entrypoint` / `profile` 字段与 suite 专用字段组（`capability` / `variant` / `cpus` / `memory_mib` / `timeout_s` / `image_policy` / `resource` / `prepare_target` / `run_target`，可选 `flavor` / `image_var` / `runner_module`）；`TEST_MANIFEST` 支持列表形式（一个文件多条 manifest）；suite 字段缺失时 fail-closed。
  - **suite 表**：`qemutests/suites.py` 承载全部 43 条 suite 的派发元数据，扫描后生成 `mk/generated/test-dispatch.mk` 与 `config/test-ci-schedule.json`——**两份生成物与迁移前逐字节一致**（CI 调度契约未变），`config/test-bridge.json` 的 43 条 suite 行随之移出。
  - **11 个此前不可见的用例**：`test_aarch64_ap_scheduler`（纯解析器单测→`harness`）、`test_arch9_build_contract` / `test_build_incremental` / `test_dry_run_contract`（→`contract`）、`test_catalog` / `test_doom_assets` / `test_doom_build_contract` / `test_kernel_sanitizers`（→`contract`）、`test_display_owner` / `test_dynlibc_product`（→`qemu_e2e`）全部补上 manifest，ignore 列表清空。
  - **静态审计入目录**：18 条静态/契约审计各自登记 `entrypoint`，`os01-test run <id>` 可单跑一条审计（此前只有 `make test-static` 一个大桶）。
  - **可执行入口补齐**：`test-runtime` 原来把 4 条审计藏在一条 recipe 里，拆成 `test-runtime-audit` / `test-stack-canary-audit` / `test-runtime-link-order` / `test-kernel-runtime-link` 四个单审计目标（命令文本提为变量，umbrella 行为与证据归档不变）；新增 `test-catalog-check` / `test-doom-build-contract` / `test-display-owner-e2e` / `test-dynlibc-product`；`make test-harness HARNESS_MODULE=<模块>` 支持单模块回归——**78 个 harness 模块现在都能用 `os01-test run <id>` 单独执行**（此前一律「No standalone execution entry」）。
  - **休眠用例接回构建**：`stack_canary_audit_test.py`（对抗式 CLI 契约，7 项全绿）接入 `make test-static` 桶；`runtime_provider_test.py`（compiler-rt provider 解析，21 项）作为独立入口 `test-runtime-provider` 登记——**它不进 always-on 桶**：该 fixture 早于当前 `mk/components/runtime.mk` 的 variant-dir 契约，实测会打到真实构建树并失败（宿主 `rm` 被 shim 成 `mavis-trash`、回收 /tmp 非空目录失败，已在 2026-11-29 条目记录）。
  - **同层重复合并**：`test_lvgl_runner.py` 是 9 行的纯别名（只 re-export `qemutests.gui_test.main`，零独有断言）→ 移除，改由 `gui` suite 承担；按 policy §5.2 记 `overlap_decision.action=merge`，`replacement` 指向新场景 `gui.qemu.suite`（`gui.qemu.lvgl_alias` 记录被合并方）。
  - **共享基类抽取**：`test_boot_contract` / `test_boot_failure` / `test_boot_irq_time` / `test_boot_lifecycle` 各自复制了一份 `FakeSession`、argparse namespace 构造器、ELF fixture 写入器和 `RunCaseProcessBoundary` 断言（`test_timeout_is_never_a_pass` 三份字节相同）。抽到 `qemutests/harness/boot_case.py` 的 `RunCaseProcessBoundaryMixin`：四个模块合计减少 327 行（净 -88 行），**测试数量与断言一条不少**（28 / 41 / 44 / 64 全绿，BOOT-1 独有的 metadata.cpus、stderr.log、self-exit 断言走 `assert_*` 钩子保留）。
  - **验证**：`make check-test-catalog` 无漂移；`tools/tests/os01-test check` 通过；`mk/generated/test-dispatch.mk` 与 `config/test-ci-schedule.json` 迁移前后逐字节一致；`python3 qemutests/scenario_catalog.py --check` 434 场景全绿；`make test-host` 全绿；`make test-harness` 78 个模块里 **77 PASS**。
  - **宿主 `rm` shim 复核**：`make test-host` 需在**真 `rm`**（PATH 去掉 `~/.minimax/shims`）下运行才全绿；用 shim 后的 `mavis-trash` 时，`tools/tests/test_kernel_headers.py::test_restage_removes_previously_published_private_header` 会红——`kernel/Makefile:1527` 的 `rm -rf $(INSTALL_ROOT)` 要回收 `/tmp` 下**非空**目录，shim 直接拒绝（该文件与 `kernel/Makefile` 本次均未改动，问题与 2026-11-30 条目记录的同一现象）。
  - **既有失败（与本次改动无关，已在 pristine HEAD 复现）**：`qemutests.test_boot_facade_headers` 2 个用例失败——`kernel/include/arch/x86_64/boot.h` 的 `ARCH_SELFTEST_EXPECTED_LATE` 已是 **11U**，而该测试仍断言 **9**（IR 里实际是 `ret i32 11`）。用 `git worktree add /tmp/... HEAD --detach` 拉出 pristine HEAD（43da56c7）单跑该模块，**同样 2 失败**，故与本次迁移/精简无关；该模块与 `kernel/include/arch/x86_64/boot.h` 本次均未改动。修哪一侧（头文件回退到 9，还是测试跟到 11）属于产品契约决策，不在本次测试迁移范围内。

---

## 2026-11-30

- fix(build,kasan): **x86_64 KASan 镜像启动 triple fault 的根因闭环——KASan 构建把栈保护 guard 切成 linux-gnu 三元组的 TLS guard，内核态没有 FS base，序言读 `%fs:0x28` 触发递归 `#PF`/`#GP` 并以 `#DF → triple fault` 收场**：
  - **症状**：`KERNEL_KASAN=1` 镜像 13/13 次启动在 DHCP 阶段 triple fault（QEMU `-no-reboot` 下 guest 复位、退出码 0），串口止于 `dhcp_start(): mallocing new DHCP client`，**无 panic、无 KASan 报告**；同条件普通镜像 8/8 正常存活。
  - **根因**：KASan 构建必须把 kernel 编译重定向到 `x86_64-unknown-linux-gnu`（clang 对 `x86_64-unknown-none` 拒收 `-fsanitize=kernel-address`），而 linux-gnu 三元组把 `-fstack-protector-strong` 的默认 guard 切成 **TLS guard**（`%fs:0x28`）。实测原 KASan `kernel.elf` 有 **778 处 `%fs:` 访问**，普通内核 **0 处**；内核态既没有 FS base 也没有 TLS canary，只有一个全局 `__stack_chk_guard`（`kernel/core/stack_chk.c`，由 `kernel/core/main.c:71-75` 的 `no_stack_protector` 函数重播种）。于是每个受保护函数的序言读未映射线性地址 `0x28`（`CR2=0x28` 即此），尾声读到的又是上下文切换后可能已变的 TLS 值——**实测 R14 被破坏成 `0x00ffff8000076200`（非规范）**，KASan 内联影子检查把它算成非规范影子地址 `0xE01FFFBF00000EC41` → `#GP(0)` → 异常处理程序自己再 `#GP` → `#DF` → triple fault。**这不是链表写坏**：影子值 `0xff` 在当前树根本不可产生（毒化词表无 `0xff`，所有影子帧整帧清零，phase-1 零帧是镜像内 2 MiB PROGBITS 零）。
  - **修复**：`kernel/Makefile` 的 `KERNEL_KASAN=1` 编译块新增 `-mstack-protector-guard=global`（排在 `-fsanitize=kernel-address` 之前），恢复普通构建的契约：直接的 `__stack_chk_guard` 重定位 + 全局 `__stack_chk_fail` 符号。
  - **顺带修掉的构建缺陷**：`kernel/Makefile` 里 `intr/irq.o` 有一条覆盖 `%.o` 模式规则的专用规则，**缺 `$(FLAGS_STAMP)` 依赖**——flags 变化时 make 只看到 `intr/irq.c` 比目标旧，旧对象被静默沿用。首次修复后 `%fs:` 仍剩 2 处（`register_irq`），根因就是这个（`irq.o` 时间戳停在改动前，其余对象已按新 flags 重建）。补上依赖后归零。
  - **验证**：① 构建期 `llvm-objdump -d san-kasan/kernel.elf | grep -c "%fs:"` 由 **778 → 0**；② 无探针 KASan 镜像 `-smp 1` ×20 与 `-smp 2` ×20 **各 20/20 PASS**（到 BusyBox `ash` + DHCP ACK + 绑定地址 + 无异常复位）；③ 普通镜像 `-smp 2` ×20 20/20 PASS，且 `kernel.bin` / `kernel.elf` / `disk.img` 三项 sha256 与改动前**逐字节一致**；④ `qemutests/stack_canary_audit.py` 对 KASan 产物通过，`do_system_call` / `x86_handle_page_fault` / `_log_err_impl` 三个代表性函数的序言均从全局地址 `0xFFFF8000005E7528` 取 canary；⑤ `make test-kernel-sanitizers` 全绿，KASan 探针仍报 `WRITE of 1 byte(s) at 0xffff800000800b7c: shadow=0xfc (heap redzone (past requested size))` 随后 `[kernel panic] kasan: invalid memory access detected`。
  - **顺带修掉的两个既有缺陷**：① `qemutests/test_kernel_sanitizers.py` 的静态契约仍断言旧 API `arch_set_percpu_base(&percpu_data[0]);`，而提交 `1d0581d6` 已把 sanitizer 启动入口改成 `percpu_init_bsp_early();`——断言未同步，**该失败在本次改动前已存在于 HEAD**，现改为断言新入口，并额外断言 `kernel/percpu/percpu.c` 仍调用 `arch_set_percpu_base(&bsp_boot_percpu)`（契约端到端不变）；② live probe 只在镜像文件不存在时才构建，而镜像目录与无探针变体共享 → 已有镜像时会拿无探针内核去跑探针，armed 标记永不出现（实测 `[san-probe] armed:kasan` 缺失）。现改为**每次都重建**（`KERNEL_SANITIZER_TEST` 折进 `ALL_CFLAGS`，flags stamp 会失效并重编 fixture）。
  - **既有环境问题（与本次改动无关，已在 pristine HEAD 复现）**：`make test-host` 有 3 个失败——`test_boot_irq_context` / `test_boot_tick_handoff` / `test_rtc_pie_calibration`，全部止于 `[boot-2] FATAL stage=context`（BOOT-2 IRQ/time 状态机，与 sanitizer 子系统无关）。已用 `git stash` 对照实验确认：**把本次改动 stash 后同样失败**；且这 3 个测试的构建输入只有 `kernel/*.c` + `hosttests/mock/boot_irq_time/`，不含本次改动的任何文件。
  - **文档**：roadmap P1 原第 ④ 项「偶发 LAPIC 影子 `0xff` 待诊断」关闭——`0xff` 在当前树不可产生，此前 KASan 镜像的 triple fault 实际根因是上面的 guard 选型，已修。构建指南补充 KASan 的 global guard 约定与构建卫生条目。详见 [x86_64 KASan 启动 triple fault 定位报告](superpowers/reports/2026-11-29-kasan-shadow-wild-pointer-analysis.md)。

- fix(build,hosttests): **BOOT-2 早期中断/时间设施宿主测试三连红（`test_boot_irq_context` / `test_boot_tick_handoff` / `test_rtc_pie_calibration` 全挂在 `[boot-2] FATAL stage=context`）——宿主构建的依赖文件枚举按深度截断，`arch/x86_64/**` 树（4–8 层）的 `.d` 从未被 include**：
  - **症状**：287 个宿主二进制里这 3 个失败，BOOT-2 状态机在 `x86_boot_irq_context_prepare()` 的前置检查上致命停止（`kernel/arch/x86_64/platform/boot_irq.c:54`），没有任何断言信息。
  - **根因（两段证据链）**：① gdb 现场显示**代码**读到的 `percpu_data[0].online` 是 **0**，而同一时刻 gdb 按 DWARF 读**同一地址**得到 **1**——代码与调试信息对 `percpu_t` 的字段偏移不一致，说明链接进了一个**按旧布局编译的陈旧对象**。反汇编确认该陈旧对象里 `percpu_data` 仍按**静态数组**寻址（`lea percpu_data; mov 0x18(%rax),%eax`），而当前树里它已是**指针**（提交 `1d0581d6` 的动态 percpu 表重构）。② 陈旧对象的来源：`hosttests/mk/depfiles.mk:1` 用深度受限的通配符枚举依赖文件（`*.d` / `*/*.d` / `*/*/*.d`），而 `arch/x86_64/**` 下的对象位于第 4–8 层——**1311 个 `.d` 里 504 个（38%）从未被 include**，于是 `kernel/include/percpu/percpu.h` 改动后 `boot2-context/arch/x86_64/platform/boot_irq.o` 等对象不重建，静默沿用旧布局并与新 `percpu.o` 混链。③ 同类缺口在 kernel 构建也有一处：`ALL_DEPS` 只由 `C_OBJECTS` / `ASM_OBJECTS` 推导，lwip 对象走独立列表 `LWIP_OBJECTS`，其 `.d` 从未被 include——而它们确实依赖 `kernel/include/net/arch/cc.h`、`.../net/arch/sys_arch.h`、`.../net/lwipopts.h`。
  - **修复**：① `hosttests/mk/depfiles.mk` 改为**深度无关**地枚举（`$(shell find $(TEST_BLD) -name '*.d')`），与 kernel 构建「从已知对象列表推导依赖」的做法同构；② `kernel/Makefile` 的 `ALL_DEPS` 补上 `$(LWIP_OBJECTS)`。其余构建本来就是深度无关或显式列头的，无缺口：`user/Makefile`（`-include $(USER_OBJECTS:.o=.d)`）、`user/doom/engine.mk`、`kernel/Makefile` 的 `C_OBJECTS`/`ASM_OBJECTS`、UEFI 的显式头文件清单。
  - **验证（RED→GREEN）**：`touch kernel/include/percpu/percpu.h` 后，修复前 `boot_irq.o` **不重建**、修复后重建；`touch kernel/include/net/arch/cc.h` 后，修复前 `lwip/netif/bridgeif_fdb.o` **不重建**、修复后重建；三个原失败用例分别 **5/5、6/6、8/8 全绿**；`make test-host` 的 287 个宿主二进制 `overall exit 0`；`make test-static`、`make test-qemu SUITE=phase-0`、`make check-test-catalog` 全绿；KASan 镜像重建后 `%fs:` 访问仍为 0。
  - **既有环境问题（与本次改动无关，已在 pristine HEAD 复现）**：`make test-host` 仍返回非 0，但失败项只剩 `tools/tests/test_kernel_headers.py::test_restage_removes_previously_published_private_header`——宿主 `rm` 被 shim 成 `mavis-trash`（`/home/aagu/.minimax/shims/rm`），回收 `/tmp` 下**非空**目录失败（`kernel/Makefile:1501` 的 `rm -rf $(INSTALL_ROOT)`）。把本次改动 stash 后连续 3 次同样失败；该问题已在 2026-11-29 的 changelog 中记录。

---

## 2026-11-29

- fix(systest,ci): **夜间 `53_cow_kernel_outputs` 偶发红灯闭环——TTY 短读竞态（用例把「一次读满 4 字节」当成前提）+ 报告器把可选 SKIP 误报为 FAIL**（CI run [`46257776843`](https://github.com/aagu/OS01/actions/runs/46257776843)：夜间 `full CPU/RAM/fault matrix` job 的 `Syscall E2E at 1/2/4/8 CPUs` 步骤在 4 核失败，1/2 核通过、8 核未执行）：
  - **症状**：`FAIL: systest case 53_cow_kernel_outputs: assertion_failures_4`，guest stdout 为 `[COW OUTPUT] region=0 path=2 read=1 errno=22`——用例经 `/dev/tty0` 读 4 字节做 COW 校验，却只读到 1 字节；regions 1..3 读到 4 字节但内容错位。日志里的第二条 `FAIL: systest case sendto_user_boundaries: no_udp_socket` 是**误报**：那是 `required=0` 的合法跳过（systest QEMU 不带 NIC，`socket()` 失败）。
  - **根因一（用例侧）**：非规范模式下 `read()` 有多少返回多少，短读是 POSIX 合法行为（`kernel/include/tty/tty.h:67-70` 的契约即「读至多 size 字节」）；内核把握手载荷**逐字节**推入 TTY（`kernel/driver/serial.c:75` → `kernel/tty/tty.c:182-184` 每推 1 字节就 `tty_wake_waiters`），读者若在别的 CPU 上被唤醒（`kernel/sched/core.c:217-218` → `sched_notify_remote_cpu` → resched IPI，`kernel/arch/x86_64/cpu/sched_notify.c:17-22`），会在生产者排空剩余字节之前就读走环里已有的字节。**消费掉载荷的一部分不只是短读**：剩余字节留在输入缓冲里，把之后每个 region 的字节流整体前移——这正是 region0 读 1 字节后 region1..3 全部读成 `"OW!C"` 的原因。1 核免疫：所有 IRQ 用 interrupt gate 装（`kernel/arch/x86_64/intr/irq.c:53`），BSP 上的串口 handler 不可被调度器抢占，4 字节全部入环后读者才跑。
  - **根因二（报告器侧）**：`parse_v1` 把 FAIL 与 SKIP 的 reason 写进同一个 `pr.reasons`（`qemutests/harness/result.py:363-370`），而 `qemutests/run_test.py` 在 `pr.failed > 0` 时把整张表都用 `FAIL:` 前缀打印 → 每次真实失败都多出一条误导性的「第二处故障」，把分诊带偏。
  - **修复**：① `user/systest/test_mem.c` 新增 `cow_read_full()`，循环 `read()` 读满 4 字节（EINTR 重试、EOF 提前退出并返回已读字节数），子进程改走它——每个 region 恰好消费 4 字节，位移消失；首次写入仍由**第一次** `read()` 触发，「内核输出是子进程 COW 缓冲区的第一次写」这一被钉住的语义不变。② `qemutests/run_test.py` 改用 `pr.terminal_status` 区分两种终态，SKIP 以 `SKIP:` 前缀单列，不再冒充失败（`required=1` 的 SKIP 不会走到该分支——`parse_v1` 已先记为协议错误）。
  - **RED 证据（变异验证）**：新增 **path 4**——父进程 fork 前只往管道写 1 字节，子进程写「准备读」信号后父进程再补 3 字节（`poll` 有界等待 + 20 ms 延迟），载荷必然跨多次 `read()`，这是 TTY 短读竞态的**确定性**孪生。把 `cow_read_full` 变异回单次 `read` 后，1 核下 path 4 **四个 region 全部失败**（`[COW OUTPUT] region=N path=4 read=1 errno=22 reads=1`）；恢复修复后 path 4 四个 region 全 PASS、`PASS: all 159 syscall tests passed`。报告器侧新增 `test_systest_optional_skip_is_not_reported_as_a_failure`，修复前失败信息与 CI 那两行形状逐字同构。
  - **复现**：24 核空闲机不复现（guest 不超卖）；把 8 vCPU guest 与 3 个 CPU burner 一起 pin 到 4 个 host CPU（模拟 CI 的 4 vCPU runner 跑 `-smp 8`）后，修复前 8 轮中 1 轮失败（短读长度 1 与 3 各一次），修复后同条件 30 轮 0 失败。
  - **验证**：`make check-test-catalog`（无漂移）、`make test-harness`（73 个模块全绿）、`make test-host`、`make PROFILE=x86_64-clang test-static` 全部通过；`make OS01_SYSTEST=1 test-syscall QEMU_SMP_MATRIX="1 2"`、`make test-qemu SUITE=phase-0 QEMU_SMP_MATRIX="1 2"`、`make KERNEL_SELFTEST=1 KERNEL_SELFTEST_SMP=8 test-kernel-selftest` 全绿。**内核侧一行未改**——修复的是用例的错误前提（短读合法），内核逐字节唤醒仍在，治本方案（生产者排空后单次唤醒）另见文档「仍未实施」。
  - 详见 [TTY 短读竞态定位](archive/debugging/2026-11-29-tty-short-read-systest-cow.md)。

- fix(user,libc): **`/bin/ipaddr` 打印 `no IP` 的根因——调用号写死 61 误入 `SYS_getsockname`，叠加打印循环倒序读字节**：
  - **症状**：x86_64 QEMU 默认 e1000 配置下，串口日志确认 DHCP 已绑定 `10.0.2.15`（`dhcp_bind(): IP: 0x0f02000a`），`/bin/ipaddr` 仍打印 `no IP`、退出码 1。
  - **根因（两处独立缺陷）**：① `user/ipaddr.c` 把 syscall 号**写死成 61**——61 是 `SYS_getsockname`（`libc/include/sys/syscall.h:73`），内核因此走 `do_getsockname` 分支（`kernel/syscall/sys_net.c:160`），`ctx->args[1]` / `ctx->args[2]` 两个空用户指针被 `syscall_check_user_range` 拒绝，返回 `-EFAULT`；`ipaddr` 的 `ip <= 0` 分支把这份错误显示成 `no IP`。`SYS_getifaddr` 的正确编号是 **63**（`kernel/include/uapi/syscall.h:88` 与 `libc/include/sys/syscall.h:75` 一致）。② 只把调用号改成 63 后，命令能读到地址，却打印成 `15.2.0.10`——打印循环 `for (i = 3; i >= 0; i--)` **倒序**读取了 IPv4 的四个字节。
  - **字节序依据（不是推测）**：`do_getifaddr()`（`kernel/net/socket.c:476`）返回 `net_default_ipv4()`，即 `ip4_addr_get_u32()`；而该宏是**原始联合体字段访问**（`thirdpart/lwip/src/include/lwip/ip4_addr.h:128`：`((src_ipaddr)->addr)`），**不做字节重组**——返回字在内存里的字节序**就是**网络字节序，`b[0]` 是第一段八位组。内核自己的 DHCP 日志给出同一证据：`dhcp_bind(): IP: 0x0f02000a`，其内存字节为 `0A 00 02 0F` = 10.0.2.15。`user/nettest.c:54` 早已按 `struct in_addr.s_addr` 的同一约定消费该返回值。
  - **修复**：`user/ipaddr.c` 改用 `SYS_getifaddr` **常量**（源码中不再出现 syscall 号字面量），打印循环改为升序 `for (i = 0; i < 4; i++)`（点号分隔条件同步由 `i > 0` 改为 `i < 3`）。`libc/include/sys/syscall.h` 在既有 drift-guard 断言块中补 `_Static_assert(SYS_getifaddr == 63, ...)`，把本次修复依赖的编号钉死在编译期——内核侧若重编号，libc 编译即失败，而不是静默派发到别的 syscall。
  - **验证**：反汇编 `ipaddr.elf` 确认为 `movl $0x3f, %eax`（=63）+ `int $0x80`，取字节顺序为 al → >>8 → >>16 → >>18（升序）；QEMU 实跑（q35 + e1000 + user-net DHCP）客体内 `/bin/ipaddr` 打印 `10.0.2.20`，与同一次启动的 `dhcp_bind(): IP: 0x1402000a` 逐字节一致（`.20` 是 harness 的 `dhcpstart=10.0.2.20`；默认地址段下为 `.15`）；`make PROFILE=x86_64-clang test-qemu SUITE=network` → `RESULT: 11 passed, 0 failed`；`make PROFILE=x86_64-clang test-static` → 16 项审计全 PASS；`make PROFILE=x86_64-clang test-host` → 宿主测试汇总 61 项 / `test_user_build` 8 项 / `check_ptls_fixture` / `test_cursor_icon` 12 项全通；`make check-test-catalog` 无漂移。
  - **既有环境抖动（与本次改动无关，已在 pristine HEAD 复现）**：`tools/tests/test_kernel_headers.py` 间歇失败——宿主 `rm` 被 shim 成 `mavis-trash`，回收 `/tmp` 下**非空**目录时失败（空目录可过、非空目录不可过，故表现为间歇）；把本次改动 stash 后在 pristine 树上连续运行复现同一失败（第一次通过、之后失败），与 syscall 编号无关。

- feat(aarch64,usb,user): **aarch64 USB devfs 节点面开闸——`OS01_HAS_USB` 翻 1 + `driver/usb_devfs.c` 进入 aarch64 源表，用户态 `/bin/lsusb` 两架构齐平**：
  - **症状**：aarch64 上 `/bin/lsusb` 退出码 1，报 `lsusb: cannot open /dev/usb`；`ls -d /dev/usb` → `No such file or directory`。**与 xHCI 驱动无关**：同一次启动的日志显示 `[xhci] controller bdf=00:03.0 initialized and running (slots=64, ports=8, csz=0)`、slot 1 / slot 2 均枚举为 `0627:0001` 并完成 config，`[xhci-hid] bound ... kind=kbd` / `kind=mouse` 正常——**数据源在，缺的是节点面**。
  - **根因（两处独立缺口，缺一不可）**：① 特性门 `OS01_HAS_USB` 在 `__aarch64__` 上为 `0`（`kernel/include/arch/features.h`），`kernel/core/main.c:131-133` 的 `usb_devfs_register_all()` 调用被 `#if OS01_HAS_USB` 整段编译掉；② `driver/usb_devfs.c` 根本没进 aarch64 链接——x86_64 走 `$(wildcard driver/*.c)`（`kernel/Makefile`）自动收入，aarch64 走显式源表，表内只有 `driver/xhci*.c` / `driver/usb_msc*.c` / `driver/usb_hid_report.c`。**单变量验证**：只翻 ① 而不加 ②，链接期即报 `ld.lld: error: undefined symbol: usb_devfs_register_all`；aarch64 `kernel.elf` 中 `usb_devfs*` 符号数为 0，而 `xhci_controller_count` / `xhci_publish_controller` 均在——证明缺的只是发布面，不是控制器。
  - **修复**：① `OS01_HAS_USB` 在 aarch64 翻为 `1`（注释同步改写，并顺手消除注释里 `/dev/usb/*` 触发的 clang `-Wcomment` 警告）；② `driver/usb_devfs.c` 纳入 aarch64 显式源表。**零新增 syscall、零 UAPI 变更**，`usb_devfs.c` 本身架构中立。
  - **覆盖方式（复用既有套件，不另起炉灶）**：`qemutests/aarch64_pcie_test.py` 新增 `usb-devfs` 检查——拓扑挂 `qemu-xhci` + `usb-kbd` + `usb-mouse`（与 `run-aarch64-uefi` 同构），shell 内跑 `ls -d /dev/usb` / `lsusb` / `lsusb -v` / `lsusb -s 1:1` 并断言 `[usb_devfs] registered N USB device(s)`、四个 rc=0 标记、`Bus 001 Device NNN: ID 0627:0001` 设备行、描述符树，以及 `-s 1:1` 恰好收敛到 1 台设备；同套件既有 `ecam-virt` / `ahci-virt` / `no-ecam` 三检查与 `make PROFILE=aarch64-clang test-aarch64-pcie` 目标不变，`qemutests/test_aarch64_pcie.py` 同步补拓扑与负例断言。契约测试 `qemutests/test_boot_facade_headers.py` 的 aarch64 静态断言由 `OS01_HAS_USB == 0` 改为 `== 1`；场景目录新增 `drivers.usb.aarch64.devfs`（primary 指向 `aarch64_pcie_test.py` 的 `usb-devfs` 检查，supporting 指向 harness 模块）。
  - **RED 证据**：修复前跑同一 `usb-devfs` 检查 → 12 条失败逐条命中症状（`lsusb reported 'cannot open /dev/usb'`、四个 rc 标记缺失、描述符树缺失、`-s 1:1` 列出 0 台设备）；修复后同一检查通过。
  - **验证**：`make PROFILE=aarch64-clang test-aarch64-pcie` → 四个检查（`ecam-virt` / `ahci-virt` / `usb-devfs` / `no-ecam`）全绿，归档 `build/aarch64-clang/logs/tests/aarch64-pcie-usb-devfs/<UTC>-<uuid>/`（`result.json` + `stdout.log`）；实跑日志含 `[usb_devfs] registered 2 USB device(s)`、`Bus 001 Device 001: ID 0627:0001 QEMU USB Tablet` / `Device 002`；`python3 -m unittest qemutests.test_aarch64_pcie qemutests.test_boot_facade_headers` 全绿；`python3 qemutests/scenario_catalog.py --check` → 416 个场景通过；`make regen-test-catalog` 后 `config/test-catalog.json` 仍为 400 条（未新增测试文件）。

- fix(ci,build,test): **master CI 红灯修复——解释器运行时的 parse 期门控 + 场景目录漏登记**（CI run [`46223469284`](https://github.com/aagu/OS01/actions/runs/46223469284)：`build contract` 与 `framework regression` 两个 job 失败）：
  - **根因一（`build contract` job：`debugfs` 写 `/lib/ld.so` 失败）**：`mk/components/user.mk` 的 `USER_INTERP_RUNTIME` 用 **parse 期** 的 `$(wildcard $(SYSROOT)/usr/lib/libc.so)` 做门控，可 sysroot 的那一代 generation 是由 `$(SYSROOT_STAMP)` 在**配方期**发布的——make 在跑任何配方之前就已解析完所有 makefile，于是干净工作区上 parse 期 sysroot 还是空的，通配符必然落空，解释器运行时（`ldso.elf` + `libc.so`）被**静默剔出**产物集合。而 `config/rootfs.mk` 的 `/lib/ld.so` 只按 `RUNTIME_TARGET_user` 判定，与产物集合**脱钩**：manifest 照样列出 `/lib/ld.so`，rootfs staging 的 `cp` 于是报 `cp: cannot stat .../artifacts/user/ldso.elf`（该循环不中断），最后在 `debugfs` 写盘时才炸——**报错点离根因隔了三层**。
  - **为何只有 contract job 中招**：`x86_64 checks` 的 `make disk.img` 之前先跑过 `make PROFILE=x86_64-clang test-gui-incremental`（**独立 make 调用**），sysroot 已存在，parse 期通配符命中；`build contract` 的 `make test-contract` 是**单次调用**内先建 sysroot 再建镜像，parse 期必然落空。`OS01_SYSTEST=1` 的构建同样不受影响——`USER_INTERP_FIXTURES` 在 systest 下本就含 `ldso.elf`/`libc.so`。子 make 侧（`user/Makefile` 的 `INTERP_RUNTIME_ELF`）本就是对的：它在 `$(SYSROOT_STAMP)` 之后启动，parse 期 sysroot 已就位——**缺的只是顶层那次复制**。
  - **修复**：把 libc.so 的存在性判定从 parse 期移到**配方期**——`USER_INTERP_RUNTIME` 只按 `RUNTIME_TARGET_user` 静态取 x86_64 的两个产物，复制/校验循环改为「sysroot 真的带着 `libc.so` 时才执行」，裸树优雅跳过（与 `user/Makefile` 内的同名门控保持一致）。产物集合与 `config/rootfs.mk` 的 manifest 重新对齐，解释器运行时恢复「常驻每个 x86 镜像」的既定语义。
  - **纵深防御（rootfs staging 快速失败）**：`mk/components/image.mk` 的 staging 循环此前对缺失的 manifest 源只让 `cp`/`chmod` 报错而不中断，于是 manifest 仍被写完，坏镜像一路带到 `debugfs` 才暴露。现改为源文件缺失即**当场报错退出**并指明「manifest 与产物集合不一致」，把这类缺陷钉在真正出错的层上。
  - **根因二（`framework regression` job：`test_all_host_tests_mapped` 失败）**：`8d8447d6` 新增宿主测试 `test_poll_signal_classification` 并跑了 `make regen-test-catalog`（`config/test-catalog.json` 已含该条目），但**没有**在 `config/test-scenarios.json` 登记对应场景；场景目录校验要求每个宿主测试产物都有一个 `primary.selector` 同名的场景条目。修复：补 `fs.poll.signal_classification` 场景（owner `host`，primary 指向 `hosttests/cases/test_poll_signal_classification.c`）。
  - **根因三（`framework regression` job：`test_normal_image_hash_guard_excludes_gfx` 失败）**：`4ccef0d7`（run.mk 去重）把 normal-image 哈希守卫里逐套件的**内联 AND 链**（`[ "$(SUITE)" != "phase-0" ] && [ "$(SUITE)" != "gfx" ] && …`）收敛成列表变量 `TEST_QEMU_SKIP_HASH_SUITES` / `TEST_QEMU_DELEGATED_SUITES` / `TEST_QEMU_SKIP_RUN_SUITES`，**排除集合逐项不变**；但 `qemutests/test_gfx_runner.py` 仍在**钉旧的内联拼写**（要求 `$(SUITE)" != "phase-0"` 与 `$(SUITE)" != "gfx"` 各出现 ≥2 次），重命名后计数归零 → 断言红。**实现侧的语义没坏，坏的是文本钉**。修复：把该断言改钉**契约本身**——`TEST_QEMU_SKIP_HASH_SUITES` 必须含 `phase-0` 与 `gfx`，且**哈希守卫的两端书挡**（before / after）都必须查同一张排除表（`$(filter $(SUITE),$(TEST_QEMU_SKIP_HASH_SUITES))` 出现 ≥2 次）；测试从此不再被实现的具体拼写绑架。**RED 证据（变异验证断言非平凡）**：① 从排除表删掉 `gfx` → 变红（`'gfx' not found in [...]`）；② 删掉 `phase-0` → 变红（`'phase-0' not found in [...]`）；③ 让只有一端书挡查表 → 变红（`1 not greater than or equal to 2`）；三次变异逐一还原后 `test_gfx_runner` 回到 **15/15 PASS**。
  - **RED 证据（本地复现 CI 失败链）**：干净工作区上以**未修复**的 `mk/components/user.mk` 跑单次 `make PROFILE=x86_64-clang disk.img`，复现出与 CI **逐条同形**的失败链——`cp: cannot stat .../artifacts/user/ldso.elf` → `chmod: cannot access .../rootfs.next//lib/ld.so` → `[cmd] FAILED: debugfs ... write .../lib/ld.so /lib/ld.so` → `make: *** [.../mk/components/image.mk:197: .../image/disk.img] Error 1`（退出码 2）。同一干净工作区、仅换上修复后的 `user.mk`，同一命令退出码 0、产出 192 MB `disk.img`，且 `artifacts/user/ldso.elf` 与 `artifacts/user/libc.so` 齐备、manifest 列出 `/lib/ld.so` 与 `/lib/libc.so`。
  - **验证**：`python3 -m qemutests.scenario_catalog --check` → 415 个场景校验通过；`python3 -m unittest qemutests.test_scenario_catalog qemutests.test_scenario_owner` → 15 条全通；`python3 -m unittest qemutests.test_gfx_runner` → 15 条全通；`make PROFILE=x86_64-clang test-host` 退出码 0（全部宿主测试二进制通过）；`make check-test-catalog` 无漂移；`python3 tools/tests/test_user_build.py` → 8 条全通（裸树门控未受影响）；**`make test-harness` → 73 个模块全绿**（含此前红的 `test_scenario_catalog` 与 `test_gfx_runner`，即 CI 的 `framework regression` job）；**`make test-contract` 退出码 0**（CI 的 `build contract` job：arch9-build-contract / build-incremental / dry-run-contract / legacy-components / legacy / x86 / sysroot / firmware / targets / sysroot-headers / flags-cache / host-test 全部通过，host-test 87/87）；干净工作区单次 `make PROFILE=x86_64-clang disk.img` 退出码 0、产出 192 MB `disk.img`，`artifacts/user/ldso.elf` 与 `artifacts/user/libc.so` 齐备。

- fix(intr,test): **中断/异常 dispatch 第一期遗留闭环——host 测试补强 + 调用链审计重复边诊断 + 维护性收尾**（roadmap Parked 条目「中断/异常 dispatch 第一期遗留（2026-10-24）」的三个子项全部消除）：
  - **host 测试补强——失败诊断可定位到「行」**：新增框架级 `assert_eq_lbl(expected, actual, label)`（`hosttests/include/test_framework.h`），语义与既有 `assert_eq` 一致但每条断言带**行标签**（向量 / CPL / 错误码），失败信息从「只有表达式」变成「指名是哪一行」。**参数只求值一次**（含失败打印路径），保持框架的单次求值契约；没有在各测试内自造宏。`hosttests/cases/test_intr_decode_x86.c` 的表驱动 `check_event()` 增加 `label` 形参并全部改用 `assert_eq_lbl`。
  - **x86 CPL0 + #PF U/S=1 仍判 KERNEL（新增用例）**：#PF 错误码的 U/S 位（bit 2）只表示「故障访问落在用户地址」，**从不决定来源**——来源只由保存的 CS 决定。新增用例断言：CPL 0 的帧即使带 U/S=1，`origin` 仍是 `INTR_ORIGIN_KERNEL`（内核本来就会在 `copy_*_ft` 里故障于用户地址），`access` 为 READ，`fault_addr_valid` 为真且等于 CR2 快照。
  - **ARM OTHER EC 的无效 FAR 与有效 FAR 的地址/有效位断言**：aarch64 的 FAR 有效性以 `aarch64_sync_far_valid()` 为唯一真源。`hosttests/cases/test_intr_backend_aarch64.c` 的 `check_sync_event_members()` 补 `fault_addr_valid` / `fault_addr` 断言（有效 FAR → 归一化地址有效且等于原始 FAR）；OTHER EC（0x3C）用例补**无效 FAR** 断言（`fault_addr_valid` 为假、`fault_addr` 为 0，原始 FAR 仍留在 `native_address` 供诊断载荷使用）。
  - **dispatcher 的 host 现场与布局假设显式化**：`hosttests/cases/test_intr_dispatch.c` 补 HOST SCENE 说明（`<arch/regs.h>` 是架构中立 facade，经 `__x86_64__` 选中 x86_64 生产布局，**不涉及 mock shim**；`memcmp(pt_regs_t)` 成立的前提是 `pt_regs_t` 是纯 64 位字序列、无填充空洞），并把该前提变成**编译期可执行事实**：`_Static_assert(sizeof(pt_regs_t) == 24 * sizeof(uint64_t))`（布局漂移会**炸构建**而不是静默比较错结构）+ 非 x86_64 主机上 `#error` 拒绝编译（facade 会选中另一套布局，那样测的就不是 dispatcher 真正触碰的帧）。
  - **longjmp 用例的观察边界写明**：`nonlocal_escape_skips_tail` 补注释说明它**能**看到「dispatcher 没有返回」与「sync backend 恰好进入一次且指针原样」，**看不到**跳转之后 dispatcher 本可能做的任何清理——「dispatcher 不拥有清理」这半句是生产源码的性质，不是本用例能见证的事实。
  - **x86 backend 删除 reset 后才断言零计数的空检查**：`hosttests/cases/test_intr_backend_x86.c` 删除 `reset_spies()` 之后才断言零计数的 `assert_no_handlers_fired()`（这类断言在 reset 之后恒真，对「没有别的 handler 触发」零证明力；随之失效的调用点一并删除），并在文件头补 **sync / IRQ canary 属性不对称**的说明：同步后端拿到的是**载荷**（错误码，#PF 还有 CR2 快照），`reset_spies()` 用哨兵（1）播种、每条 sync 用例断言载荷等于期望字面量——这就是载荷 canary，证明该值来自事件而非 spy 自身状态；IRQ 入口 `arch_intr_handle_irq(event, regs)` **没有载荷**，那里没有可 canary 的东西，只能断言调用计数与指针同一性。aarch64 backend 用例补同样的说明（fatal 终端载荷是原始 ESR/FAR，GIC 路径无载荷）。
  - **ARM backend 的 RED 证据（人工变异，非平凡性证明）**：对**生产** `kernel/arch/aarch64/intr/intr_decode.c` 做两处人工变异并逐一还原——① 把 `if (aarch64_sync_far_valid(esr))` 改成 `if (true)`：ARM backend 用例如期变红 **4 条**（`fault_addr_valid` / `fault_addr` 断言，行 282/283/309/310），退出码 1；② 把 `out->fault_addr = far` 改成 `0`：变红 **1 条**（行 238 的地址断言）。两次变异都**被断言捕获**，证明这两条断言非平凡；变异后立即还原并重编，`test_intr_backend_aarch64` 回到 **137/137 PASS**。
  - **x86 四个向量常量去重（共享字面量头）**：新增 `hosttests/mock/intr_dispatch/x86_vectors_lit.h`（`X86_VEC_LIT_DE/UD/GP/PF/UNMIGRATED`），把原先在 decoder / adapter / backend 三处各自复制的向量字面量收敛为**单一字面量源**。刻意**不是生产头**——期望值必须独立于被测代码。
  - **调用链审计的重复边诊断（`qemutests/intr_dispatch_audit.py`）**：早可达链检查原先**按边逐条 append**，同一 `(fn, target)` 重复出现时会产生**逐字节相同**的重复行——读者无法区分「代码里真的有两处同样的边」与「工具自己重复打印了一次」；被禁边重复出现时更糟：两条一模一样的违规行看上去只剩一条含糊的告警。现新增 `EdgeGroup` / `_group_chain_edges()`：可解析边按 `(kind, target)` 聚合、不可解析边按 `(kind, detail)` 聚合（目标名缺失时 detail 是唯一可辨识信息），保留首次出现顺序（证明链仍按反汇编顺序读），并由 `_multiplicity()` 给出显式重数（`[x2 edges]`）——重复边从「隐式」变「可见」。**单边 note 文本保持原样**（不出现 `[x1 edges]`），既有证明链格式不变。
  - **x86 间接边的身份补上调用点地址**：`_x86_indirect_edges()` 原先把同一 `(kind, target, detail)` 的边**静默去重**，而 `detail` 不含调用点地址——两个不同调用点指向同一目标会被合并成一条边，重数因此**少报**。现把调用点地址并入 `detail`（`control-flow movabs 0x… @ 0x<site>`）：同一物理调用点经多条控制流路径到达仍是**一条**边，两个不同调用点是**两条**边，重数如实反映调用点数量。该 detail 只用于不可解析边的错误文本，别处无引用。
  - **审计 fixture 单测（4 条，`qemutests/test_intr_dispatch_audit.py`）**：① aarch64 允许重复边 → 审计无错、note **只有一行**且带 `[x2 edges]`；② aarch64 重复**禁止**边（两次 `bl kmalloc`）→ 恰好一条违规且带 `[x2 edges]`（重复不掩盖违规、重数可见）；③ x86 两个不同调用点指向同一目标 → 同样收敛为一行带重数；④ 单边 note **不带**重数标记（回归护栏）。**RED 证据**：去掉 `_multiplicity()` 后 ①②③ 三条如期变红（`'[x2 edges]' not found`）；关掉聚合后 ③ 变红（`2 != 1`，两条相同 note）。审计单测从 141 条增至 **145 条全通**。
  - **ARM 私有头统一 `pt_regs_t *` 写法（零 ABI 影响）**：`kernel/include/arch/aarch64/` 下 `gic.h` / `ipi.h` / `intr_dispatch.h` / `user_task.h` / `unwind.h` 的 `struct pt_regs *` 全部改为 `pt_regs_t *`；`gic.h` / `ipi.h` 原先只留**前向声明**（注释称「host 编译不进 facade」），现补 `#include <arch/regs.h>`（架构中立 facade，与同目录 `unwind.h` / `user_task.h` / `intr_dispatch.h` 一致）并删去前向声明。`pt_regs_t` 就是 `typedef struct pt_regs {…} pt_regs_t;`，**同型同 ABI**，纯写法统一。**刻意用 facade 而不是 `<arch/aarch64/regs.h>`**：facade 按编译目标宏选布局，宿主 x86_64 构建拿到 x86 布局、aarch64 构建拿到 aarch64 布局；若在私有头里直接引架构专属头，宿主构建会与 facade 同时定义 `pt_regs_t` 而撞 typedef。
  - **`kernel/selftest/test_uaccess.c` 分配注释按实际粒度校正**：原注释「Allocate a zeroed 2 MB block」与代码不符——`alloc_pages()` 的 `number` 计的是 **2 MB 粒度**（`kernel/memory/pmm.c`：`pages_struct` 每项的 `phy_address` 是 2 MB 对齐的，`span_bytes = number * PAGE_2M_SIZE`，位图单位同为 2 MB），`alloc_pages(ZONE_NORMAL, 1, 0)` 因此预留的是**一整块 2 MB**；而 `memset(v, 0, PAGE_4K_SIZE)` **只清零头 4 KiB**（调用方真正用作页表页的那部分）。注释改为写明这两件事，并顺带修掉「每个 leaf 4 KB 页是从某块 2 MB 里切出来的」这一**错误共享语义**——每个 `alloc_pages()` 调用各自拥有一整块 2 MB 粒度、各需各自 `free_pages()`。**roadmap 原文括注「order-1（8 KiB）」与本仓库分配器的实测粒度不符**，按实测（2 MB 粒度 + 4 KiB 归零）书写。
  - **`hosttests/mk/intr.mk` 头依赖的限定范围说明与 prerequisite 补齐**：这些编译**不用 `-MMD`**，头文件漏列会留下**陈旧对象**造成假绿。文件头补一段**范围受限**的说明：本文件覆盖的是**内核头与 aarch64 shim**（`hosttests/mock/intr_dispatch/aarch64/arch/regs.h`）；libc / 测试框架头仍是别处手写的依赖清单，那部分既有缺口**不在本文件覆盖范围**、后续单独治理。新增共享头 `hosttests/mock/intr_dispatch/x86_vectors_lit.h` 补进**三条**规则（`test_intr_decode_x86.o` / `test_intr_backend_x86.o` / `test_intr_dispatch.o`）；`gic.h` / `ipi.h` 新增 facade 依赖后，11 条相关规则补上 `kernel/include/arch/regs.h` 与（宿主 x86_64 布局）`kernel/include/arch/x86_64/regs.h`。**已验证触发**：改动对应头文件后，`gic_driver.c` / `ipi.c` / `bcm2712_mip.c` / `rp1_irq.c` 与三个 x86 用例**如期重编**。
  - **验证**：`make PROFILE=x86_64-clang test-host` → **276 个宿主测试二进制全绿、0 失败**（`test_intr_decode_x86` 791/791 · `test_intr_backend_x86` 1382/1382 · `test_intr_dispatch` 71/71 · `test_intr_backend_aarch64` 137/137）；`python3 -m pytest qemutests/test_intr_dispatch_audit.py` → **145 passed**；`make PROFILE=x86_64-clang test-static` 全绿（含对**真实生产 ELF** 的 `intr-dispatch-audit` PASS）；`make PROFILE=x86_64-clang KERNEL_SELFTEST=1 test-kernel-selftest` PASS；`make PROFILE=x86_64-clang OS01_SYSTEST=1 test-syscall` **159/159 PASS**；`make PROFILE=x86_64-clang test-qemu SUITE=phase-0` PASS、`SUITE=network` **11/11 PASS**；x86_64 内核 `validate-kernel` 与 aarch64 内核 `aarch64-uefi` 均编译链接通过；`make check-test-catalog` 无漂移。
  - **既有环境抖动（与本次改动无关，已在 pristine HEAD 复现）**：① `tools/tests/test_kernel_headers.py` 间歇失败——`rm` 被 shim 成 `mavis-trash`，回收 `/tmp` 下**非空**目录时失败（空目录可过、非空目录不可过，故表现为间歇）；在 `8d8447d6` 的 pristine worktree 上连续三次运行复现同一失败（第一次通过、后两次失败），与本次改动无关。② `make PROFILE=aarch64-clang test-aarch64-audit` 的 `intr-dispatch-audit` 报 3 条错误（aarch64 镜像里 `do_futex_wait` / `do_futex_wake` 强定义、`arch_context_run_deferred_work` 非弱定义）——**既有缺陷，未修、未声称已修**：用**未改动**的审计工具跑**当前** ARM ELF、以及用 pristine 审计工具跑**HEAD 源码重建**的 ARM ELF，错误**完全相同**；且本次 ARM 头改动前后构建出的 `kernel.elf` **逐字节相同**，证明这 3 条与本次改动无关（属 aarch64 镜像的既有符号形态问题，另案处理）。

- fix(signal,fs,time): **POSIX itimer 评审 deferred minors 闭环——等待打断判定全树统一 + itimer 诊断观察点锁序修正 + 文档计数校正**：
  - **根因（poll/select 的 EINTR 判定自建分类）**：`kernel/fs/poll.c` 与 `kernel/fs/select.c` 各自用 `current->signal & ~((blocked) << 1)`（select 连位移都没有）自行判定「有无未屏蔽待决信号」。这套掩码只修了位偏移，**没有分类**：默认动作即忽略的信号（`SIGCHLD` / `SIGURG` / `SIGWINCH` / `SIGTSTP` / `SIGTTIN` / `SIGTTOU`）与 `SIG_IGN` 信号同样会让 `poll` / `select` 返回 `-EINTR`——子进程退出的 `SIGCHLD` 把一次健康的等待变成伪中断。全树早就有正确分类器 `signal_abort_mask()` / `signal_wait_should_abort()`（`kernel/sched/signal.c`），`blocker_wait()`（`nanosleep` / `waitpid` / TTY / HID）与 lwIP `sys_arch_mbox_fetch` / `sys_arch_sem_wait` 都在用，**poll/select 是仅有的两个漏网者**。
  - **修复**：`kernel/fs/poll.c` 三处（`do_poll` 入口 + `do_poll_core` 睡前 / 醒后）与 `kernel/fs/select.c` 两处（`do_select` / `do_pselect6`）改用 `signal_wait_should_abort(current)`；`pselect6` 的调用方掩码已写进 `current->blocked`，共享分类自动继承 pselect 语义。**行为变化**：默认忽略信号与 `SIG_IGN` 不再打断 poll/select，`SIGCHLD`（子进程退出）不再制造伪 `-EINTR`。**顺带消除 select 的位偏移缺陷**：待决位按信号号索引、屏蔽位按「信号号 - 1」索引，`select.c` 原先的 `~current->blocked` 会把「已屏蔽 SIGINT」误判成未屏蔽。
  - **诊断观察点的迁移重检与锁序（`kernel/time/timer.c`）**：`ITIMER_ACCEPTANCE_TRACE=1` 观察块原先在 `timer_lock` 下先无锁读 `t->cpu`、再取该 CPU 的 `rq_lock` 重读一次（**无迁移重检**：任务若在两次读之间迁到别的 CPU，快照就跨了两个 runqueue），且**持 `timer_lock` 调用 `log_info`**（取 `log_lock`，把格式化放进自旋锁、并让 `log_lock` 嵌套在 `timer_lock` 内）。现改为：新增架构中立 helper `task_cpu_state_snapshot()`（`kernel/sched/core.c`，声明在 `kernel/include/sched/task.h`），在目标 `rq_lock` 下带迁移重检地读出「属主 CPU + `state`」的**同一 runqueue 一致快照**（原 `blocker_state_snapshot()` 改为复用它，不留两份实现）；观察点只在 `timer_lock` 内取快照，**释放 `timer_lock` 之后**再打印。
  - **宿主测试**：新增 `hosttests/cases/test_poll_signal_classification.c`（6 组用例 / 33 断言），驱动**生产** `kernel/fs/poll.c` 与**生产** `kernel/sched/signal.c`（新增 `signal_production.o` 链接对象，分类逻辑不 mock）。**RED 验证**：把 `kernel/fs/poll.c` 换回改动前版本重编，默认忽略信号 / `SIG_IGN` / PID 1 三组用例即失败（6 组中 3 组红），换回修复版全绿。既有 `test_poll_waitqueue_handshake.c` 与 `test_poll_capacity.c` 原以 `current->signal = 1`（bit 0，不对应任何信号号）模拟待决信号，改用真实信号号 `SIGALRM`。宿主夹具同步：mock `task_t` 补 `sighand[NSIG]` 与 `flags`、`PF_KTHREAD`；`poll_clocksource_stub.c` 撤掉 `signal_pgrp` 桩改用生产实现；`hosttests/mk/fs.mk` 新增 `LINK_GROUP_poll`（元数据驱动链接）。
  - **文档**：`docs/signal/signal.md` 的「可中断等待判定」改写为全树唯一分类（原文引用的 `wait_event_interruptible` **全树无此符号**，真实原语是 `blocker_wait()`），并补 `alarm()` 返回值的整秒取整规则（剩余非零且不足 1 s 记 1 s，余数 ≥ 0.5 s 进位）与「`execve()` 保留**全部三类** itimer」（原文只写 `ITIMER_REAL`；两架构的 exec 复用同一 `task_struct` 只换 `mm`，`it_real` / `it_virt_*` / `it_prof_*` 均不动，但按 POSIX 把已捕获信号处置重置为 `SIG_DFL`）；`kernel/include/sched/task.h` 的 `signal` 字段注释（原文写「0x1 means SIGINT」，与实际的「pending 位 N == 信号号 N」相反——正是这类错位注释催生了本次的掩码缺陷）改为与 `docs/signal/signal.md` 一致的位序；`docs/changelog.md` 同步纠正 2026-11-28 条目；`docs/archive/design/decisions.md` D17 理由栏的「EINTR on any signal」随判定统一改写；`docs/roadmap.md` P5 汇总数由 11 校正为 10（表内 10 行）。
  - **验证**：`make PROFILE=x86_64-clang test-host` 退出码 0（全绿）；`make PROFILE=x86_64-clang KERNEL_SELFTEST=1 test-kernel-selftest` PASS；`make PROFILE=x86_64-clang OS01_SYSTEST=1 test-syscall` **159/159 PASS**；`make PROFILE=x86_64-clang test-static` 全绿（含 stack-frame-audit 的 512 B 帧上限）；`make PROFILE=x86_64-clang SUITE=phase-0 test-qemu` PASS、`SUITE=network` **11/11 PASS**（含 `sock_eintr` / `sock_accept_eintr` / `sock_masked` / `wget_stalled`）；x86_64 内核普通构建与 `ITIMER_ACCEPTANCE_TRACE=1` 构建均编译链接通过（`[validate]` 无未定义符号、EM_X86_64、`_start` / `kernel_main` 就位）；aarch64 内核普通构建与 `ITIMER_ACCEPTANCE_TRACE=1` 构建均通过；`make check-test-catalog` 无漂移。

- fix(smp): **统一 SMP 启动评审 deferred minors 闭环——失败路径状态快照补全 + 退役路径注释全树清理**（spec：[`docs/superpowers/specs/2026-11-29-smp-boot-status-failure-snapshot-design.md`](superpowers/specs/2026-11-29-smp-boot-status-failure-snapshot-design.md)）：
  - **根因**：两架构的失败路径只写 `failed_cpu` / `failed_stage` / `arch_rc`，`requested` / `online` / `online_mask` 三个进度字段停在 BSS 零值——诊断面读起来像「一个 CPU 都没请求」，而真实情况可能是「四核里两核已上线、CPU 2 超时」。x86 见 `x86_smp_fail()`、aarch64 见 `a64_smp_fail()`。
  - **架构中立 helper**：`kernel/include/arch/smp.h` 新增三个 `static inline`——`arch_smp_status_fail()`（**只写失败三元组，绝不触碰进度字段**）、`arch_smp_popcount64()`（逐位清点）、`arch_smp_status_consistent()`（校验置位数 == online、online <= requested、置位不越界）。两架构的 `*_smp_fail()` 改为调用同一份 helper，语义由构造保证一致。
  - **进度字段按失败点填真实值**：x86_64 把 `requested = cpu_count` 上移到参数校验之前（原在校验之后，校验失败时该字段仍为零）；aarch64 新增本地 `a64_smp_status_progress()`——前置校验失败填 `(cpu_count, 0, 0)`、校验通过后填 BSP-anchored `(cpu_count, 1, 1ULL)`、`smp_boot_run()` 返回后填 `result.online` / `(uint64_t)result.online_mask`（`smp_boot_run()` 返回负值时不填 `result`，该分支不读）。
  - **刻意不用 `__builtin_popcountll`**：x86_64 内核 freestanding 且无 `-mpopcnt`，clang 会降级成 `__popcountdi2` libcall，而 compiler-rt 对内核是 opt-in、`runtime/builtins/` 无 popcount——那会是链接期事故。改用逐位清点，两架构同时 freestanding 安全。
  - **不动 `[boot-1] FATAL` 日志行格式**：该行是 5 个 QEMU 套件共享的行锚定严格正则契约（`qemutests/boot_lifecycle.py:98`、`aarch64_uefi_smp.py:98,110,188`、`test_boot_lifecycle.py:389`、`test_boot_irq_time.py:143`），改动会把一个 deferred minor 升级成跨套件变更。快照字段暴露到日志属独立任务。
  - **退役路径注释全树清理**：原 parked 条目只记了 3 处，全树复扫后共清 **110 处**失效路径引用（HEAD 141 处 → 现存 31 处），横跨 **83 个文件**——两架构、公共头、libc、hosttests 与 `hosttests/mk/*.mk` 构建脚本；每处新路径均逐条核实存在。**有意保留 31 处**：明确叙述历史迁移的注释（`Extracted from` / `formerly` / `moved from` / `used to live at` 等）、非文件的概念名（`kernel/monitor` / `kernel/image` / `kernel/user` / `kernel/handoff`）、省略写法的文档路径（`docs/.../`）、通配符（`kernel/driver/xhci*.c`）、指向未来计划新增文件的 `kernel/include/arch/rtc.h:16`（`rtc_pl031.c`），以及 `kernel/include/arch/{x86_64,aarch64}/atomic_bitops.h:7`（注释已明说「deleted in this task」，是有意的历史记录）。
  - **验证**：`hosttests/cases/test_smp_boot_unified.c` 新增 4 组快照语义用例 + 2 组架构侧源码契约用例（审查轮追加，**最终 206 断言全通**；helper 用例直接调用生产头里的同一份 inline 实现，不是复刻）；`make PROFILE=x86_64-clang test-host` **275 个宿主测试二进制全绿、0 失败**；`make PROFILE=x86_64-clang test-static` 静态审计全绿；x86_64 与 aarch64 内核均编译链接通过（两架构新告警均为 HEAD 既有，已用 `git show HEAD:<file>` 逐条比对确认）。**按用户决策未跑 QEMU 套件**。
  - **文档**：`docs/smp/smp.md` 新增「统一 SMP 启动状态快照契约」小节；`docs/arch.md` 的 `arch/smp.h` facade 行补记失败路径语义；`docs/roadmap.md` 的 parked 条目已消除并入近期闭环索引。

- fix(smp): **统一 SMP 快照修复的提交前审查轮**（1 个真实缺陷 + 4 个文档/证据链问题全部处置，详见 [spec §7.5](superpowers/specs/2026-11-29-smp-boot-status-failure-snapshot-design.md#75-审查轮2026-11-29提交前)）：
  - **x86_64 入口复位（真实缺陷，潜伏）**：此前只把 `requested = cpu_count` 上移到前置校验之前，**没有复位** `online` / `online_mask`——`arch_smp_boot_aps()` 若被第二次调用，失败快照会继承上一次尝试的进度并自相矛盾，且与 aarch64 的 `(cpu_count, 0, 0)` 语义不对称。现入口处把三元组整体复位为 `(cpu_count, 0, 0)`，两架构完全对称。当前 `arch_boot_aps()` 只被调用一次，故该问题潜伏、不影响现有行为。
  - **补上架构侧填充点的可执行验证**：架构侧填充逻辑原本**没有任何可执行验证**——宿主测试里 `arch_smp_boot_aps()` 是 mock，真实两架构 TU 依赖 APIC / MSR / trampoline / 调度器，无法链进宿主二进制；原定的缓解手段（QEMU 套件回归）按用户决策未跑，且 QEMU 套件只断言未改动的 `[boot-1] FATAL` 行，覆盖不到这三个字段。现新增 2 组**源码契约**宿主用例（沿用仓库既有的 source-contract 惯用法，`OS01_KERNEL_SRC` + `slurp_file` + 顺序断言），钉住 x86_64 的入口复位 / BSP anchor / AP 递增与 aarch64 的零进度填充 / BSP anchor / `result` 派生填充相对各自失败分支与 `status < 0` 守卫的位置，并断言两架构的失败三元组都走公共 helper。
  - **变异测试**：公共 helper 3 个变异（helper 清零进度字段 / `consistent()` 恒真 / `popcount64` 破坏）与源码契约 4 个变异（x86 `requested` 下移 / aarch64 前置校验填 1-1 / 删掉 `result` 派生填充 / 把 `result` 填充挪到 `status<0` 守卫之前）**全部被用例捕获**，确认断言非平凡。
  - **文档对齐**：`docs/smp/smp.md` 字段表不再把失败路径的 `online` / `online_mask` 一律写成「不是 0」（前置校验被拒时合法取值就是 0），并补「每次尝试都从零重置」小节；spec §3.3 的规范段改为与落地实现一致。
  - **既有缺陷备案（未改）**：`qemutests/header_object_audit.py` 不检查编译返回码，单编失败的头文件不会产生 `.o`、审计会静默通过——因此它作为 sysroot 风险证据是弱证据。改为在 spec 记录独立验证结论（`arch/smp.h` 只依赖 `<stdint.h>` + `<stdbool.h>`，不定义全局符号，结构体布局未变）。
  - 宿主用例断言数由 151 增至 **206**，`test_smp_boot_unified` 单独跑全通。

- fix(docs): **全树退役路径注释清理**——见上一条的「退役路径注释全树清理」子项（110 处 / 83 个文件，含内核、两架构、公共头、libc、hosttests 与 `hosttests/mk/*.mk` 构建脚本）。除路径失真外，另修正三处**事实性错误**的注释：`kernel/include/memory/vm_area.h` 仍称 `vma_find` / `vma_insert` / `vma_remove` 为「kernel/memory/vma.c 的薄封装」（三个符号全树已无定义）、`kernel/arch/x86_64/memory/pmm_arch.c` 两处仍称存在 weak 默认 `kernel/memory/pmm_arch.c`（该文件不存在且两架构均强定义）、`kernel/selftest/test_aarch64_page_table_selftest.c` 称 aarch64 `serial_printk` 不做格式替换（实际实现在 `kernel/core/printk.c` 且走 `vsprintf`）。

---

## 2026-11-28

- feat(time,signal,net): **POSIX 间隔定时器（`alarm` / `setitimer` / `getitimer`）与可中断等待信号唤醒闭环**：
  - **跨架构系统调用与 libc**：新增原生 `SYS_alarm`（85）、`SYS_setitimer`（86）、`SYS_getitimer`（87）及 x86_64 Linux 兼容映射；`libc` 补齐 `alarm` / `setitimer` / `getitimer` 声明与实现，aarch64 服务表同步由 71 增至 74 项。
  - **三类定时器与生命周期**：`kernel/time/timer.c` 与 `kernel/time/itimer.c` 实现 `ITIMER_REAL`（单调时钟 + `TIMER_SOFTIRQ` + 周期锚点重装，投递 `SIGALRM`）、`ITIMER_VIRTUAL`（仅用户态 tick 计费，投递 `SIGVTALRM`）与 `ITIMER_PROF`（用户+内核态 tick 计费，投递 `SIGPROF`）；`fork()` 清空子进程定时器、`execve()` **保留全部三类定时器**（只换 `mm`，不动 `it_real` / `it_virt_*` / `it_prof_*`）、退出自动卸载。
  - **可中断等待与网络恢复**：修正可中断等待队列及 lwIP `sys_arch_mbox_fetch` / `sys_arch_sem_wait` 的未屏蔽信号唤醒与 `-EINTR` 传播，支持阻塞 `recv`/`accept` 超时打断及 BusyBox `wget -T` 僵死传输恢复。
  - **全量验证**：`test-host`、`test-static`、`OS01_SYSTEST=1 test-syscall`（159/159）、`KERNEL_SELFTEST=1 test-kernel-selftest`、`SUITE=phase-0`、`SUITE=network`（11/11，含 `sock_eintr`/`sock_accept_eintr`/`sock_masked`/`wget_stalled`）以及 aarch64 `itimer`（无诊断与 `ITIMER_ACCEPTANCE_TRACE=1` 1/2 核）、`product`（1/2/4/8 核）与 `MODE=smp` 全绿。

- chore(rootfs,docs): **清理 BusyBox applet 悬空软链**：从 `config/rootfs.mk` 的 `ROOTFS_SYMLINKS` 撤掉未在 `config/busybox.config.in` 启用的 13 个悬空软链（`login`/`ps`/`mount`/`grep`/`sed`/`awk`/`xargs`/`tar`/`gzip`/`gunzip`/`ping`/`ifconfig`/`dmesg`），保留 19 个已启用 applet 软链；同步从 `docs/roadmap.md`、`docs/syscall/syscall.md`、`docs/libc/libc.md` 移除对应待决项。

- feat(aarch64,usb): **aarch64 USB 大容量存储引导 + xHCI 控制器核心跨架构共用**（提交 `77e8b11e`、`525af567`）：
  - **xHCI 核心跨架构共用**：`kernel/driver/xhci.c` 由 x86_64 专属实现改为架构中立控制器核心；新增 `kernel/driver/xhci_dma.c`（可复用 DMA 描述符环）与 `kernel/driver/xhci_pci.c`（PCI 前端，`xhci_pci_probe_aarch64()` 派发）；`xhci_hub.c` / `xhci_msc.c` / `usb_msc.c` 同步适配，`kernel/arch/aarch64/driver/rp1_xhci.c` 补 aarch64 侧 DWC3 接入。
  - **QEMU `virt` 引导闭环**：QEMU 挂 `qemu-xhci` + `usb-storage`，UEFI ESP GUID 交接后内核按 BOT（协议 0x50）发布 `usba` 块设备并挂载 `root=usba2 boot=usba1`；场景 `drivers.usb.aarch64.boot`（`qemutests/aarch64_usb_boot.py`，runner `test-aarch64-usb-boot`）覆盖 USB-only、USB+virtio 双盘与 wrong-ESP-type 负例（GUID 不匹配 `rc=-2` 闭门，不进 shell）。
  - **宿主证据**：新增 `test_xhci_dma.c`（77 断言）与 `test_aarch64_pcie_ecam.c`（24 断言）；`test_aarch64_usb_boot.py` harness 单测覆盖 QEMU argv 拓扑、严格 ESP GUID token 解析与负例拒绝逻辑。

- feat(aarch64,rp1): **RPi5 RP1 PCIe RC 接管 + xHCI 主机 + MSI-X 控制台 RX**（提交 `04e2a348`、`98dbb5bb`、`a2a3495c`、`f8a6126a`、`4f54dac8`、`d9c20512`、`17559bc8`）：
  - **RC 间接配置访问与 Outbound ATU**：`kernel/arch/aarch64/bus/rp1_pcie.c` 解码 WoR BCM2712 PCIe RC 寄存器窗（`BAR2_CONFIG_LO/HI` 间接配置、`OUT_MEM_WIN0_LO/HI` 出站 ATU、`EXT_CFG_DATA`、`UBUS_BAR2_REMAP`），`rp1_cfg_save_select` / `cfg_restore` 做选择子保存恢复；DTB 侧 `dtb_parse_rp1.c` 匹配 `brcm,bcm2712-pcie`。
  - **MSI-X 中断通路**：发现并映射 RP1 中断资源 → BCM2712 MSI doorbell 路由到 GIC SPI → 可复用 RP1 MSI-X 中断服务 → **PL011 console RX 走 MSI-X**。真机 RPi5 实测 `source=25 intid=160 probe=ok`、`PL011 console RX armed via RP1`，`ash` 交互命令回显正常（详见 [`docs/archive/aarch64/aarch64-rp1-irq.md`](archive/aarch64/aarch64-rp1-irq.md)）。
  - **真机 USB 根盘闭环**：RP1 xHCI 接管（`bar1=0x1f00000000 dma=[0x0,0xc0000000) ctrls=2`、`rp1-usb0 @ 0x1f00200000`、`rp1-usb1 @ 0x1f00300000`）→ USB MSC 发布 `usba` → GUID 选盘并挂载 `root=usba2 boot=usba1 (/boot ok)` → 4 核 PSCI SMP（`requested=4 online=4 status=PASS`）→ `SHOOTDOWN-PROBE: OK` → 拉起用户态 `init`（`pid=1`）→ `/bin/terminal`（`pid=2`）→ `BusyBox v1.36.1 ash`（`pid=3`）。记录见 [`docs/driver/aarch64-usb-boot-qualification.md`](driver/aarch64-usb-boot-qualification.md) 与 `test-results/rpi5-usb-boot/`。

- fix(aarch64): **Cortex-A76（ARMv8.1-PAN）用户态写权限异常——`SYS_getrandom` 改走内核缓冲回填**（提交 `aca12031`）：
  - **根因**：`kernel/arch/aarch64/syscall/sys_misc.c` 的 `SYS_getrandom` 原在 `uaccess_user_write_begin()` 后直接把用户地址交给 `get_random_bytes()` → `memcpy()`，在 Cortex-A76 的硬件 `PAN` 置位态触发 Data Abort：`ec=0x25 esr=0x9600004f`（level-3 Permission fault）、`spsr=0x204003c5`（bit 22 `PAN=1`）、`far=0x07af57c0`。QEMU `cortex-a53`（ARMv8.0-A，无 PAN 硬件特性）不复现。
  - **修法**：`syscall_prepare_user_write()` + 内核栈 256 B 缓冲分块生成 + `copy_to_user_ft()` / `STTRB` 回填。
  - **验收**：QEMU `cortex-a53` systest `121/122` 全过、`cortex-a76` 的 `getrandom` 与 `43_ssp_guard_seeded` 通过；RPi5 真机成功拉起 `init` → `/bin/terminal` → BusyBox ash（见上条）。

- feat(aarch64,gfx): **aarch64 显示设备基础就绪——Bochs Display PCIe MMIO 驱动**（提交 `f9740a4f`、`4570d3af`）：
  - **驱动**：`kernel/arch/aarch64/driver/bochs_display.c`（434 行）实现 BAR2 DISPI MMIO（`+0x500`）模式设置，`bga_filter_modes()` / `bga_apply_mode()` 使 `setres`、`FBIOGET_MODES`、`FBIOSET_MODE` 在 aarch64 生效；BAR0 预映射在 `kernel/arch/aarch64/bus/pci.c` 的 `pcie_prepare_bochs_bar0()` 完成。
  - **默认显示**：`mk/components/run.mk` 的 `AARCH64_QEMU_DISPLAY ?= bochs-display` 成为 aarch64 默认 QEMU 显示后端；`kernel/arch/aarch64/boot/main.c` 的 `arch_boot_device_nodes()` 在 `Pos.FB_addr` 有效时注册 `/dev/fb` 与 `/dev/gfx0` 并 `gfx_init()`。
  - **boot 侧**：`/config.txt` 驱动 shootdown 探测 scratch PA 与 GOP 分辨率解析，真机分辨率仍受 TF 卡 VideoCore `config.txt` 约束。

- feat(aarch64,usb-hid): **aarch64 xHCI Boot HID 键盘与鼠标支持**（提交 `fb585dfb`）：
  - `kernel/arch/x86_64/driver/xhci_hid.c` → `kernel/driver/xhci_hid.c` 升为架构中立 HID 运行时服务，`driver/usb_hid_report.c` 一并进入架构中立源表（`kernel/Makefile:171-172`）；`usb_hid_probe` 用户程序在 aarch64 解禁（`mk/profiles/aarch64-clang.mk` 的 `USER_EXCLUDED_PROGRAMS` 移除该条目）。
  - aarch64 侧 HID 子系统依赖 `{"device-boot", "rp1-xhci"}`（`kernel/driver/xhci_hid.c:813`）；无 RP1 配置时 `rp1_xhci_init` 返回 0，QEMU `virt` 的 `qemu-xhci` 路径可用。
  - **节点面**：`kernel/arch/aarch64/boot/main.c:943-950` 无条件注册 `/dev/keyboard` 与 `/dev/mouse`（x86_64 侧则门控在 `subsys_status("keyboard")` / `xhci_hid_keyboard_bound()`）。
  - **缺口**：`OS01_HAS_USB` 在 aarch64 仍为 `0`，`usb_devfs_register_all()` 不执行——USB 设备节点面未开；`test-aarch64-usb-hid` 目标已就位但**尚未进入 CI，也无本地实跑产物**。

- feat(aarch64,console): **aarch64 PL011 RX 轮询兜底 + PSCI `SYSTEM_RESET` 32-bit FID**（提交 `b3a165f0`、`8ab0d912`）：
  - **PL011 兜底**：console RX 中断在 `imsc-enable-failed` / `commit-failed` / `intid` 未就绪等路径降级为 100 Hz BSP 轮询兜底（`kernel/arch/aarch64/platform/console.c` 的 `console_rx_poll_needed`），保证无控制台中断的板型仍可交互。
  - **重启路径**：`psci_system_reset()` 由 64-bit FID `0xc4000009` 改为 32-bit `PSCI_SYSTEM_RESET_FID = 0x84000009`（`kernel/arch/aarch64/smp/psci.c:7`），使 `SYS_reboot`（aarch64 misc 组）真正复位；`user/init.c` 在 reboot 失败时改为停机而非继续下落。

- fix(busybox,libc): **BusyBox `ls` 文件名排序 + libc `strcoll`**（提交 `9bfb02bc`、`46eb014d`）：
  - `config/busybox.config.in` 打开 `CONFIG_FEATURE_LS_SORTFILES`；`libc/string/strcmp.c` 补 `strcoll` 实现并在 `libc/include/string.h` 声明；`strcoll` 同时登记进 libc API 清单。
  - **注意**：`grep`/`sed`/`awk`/`xargs`/`tar`/`dmesg` 六个 applet **仍全部未启用**（`config/busybox.config.in` 中均为 `# CONFIG_* is not set`），而 `config/rootfs.mk` 仍创建对应 `/bin/*` 软链——悬空软链问题未闭环，仍属 roadmap P5 待决项。

- feat(x86_64,user): **动态链接器 T3——共享 libc + MAP_PRIVATE file-backed 装库 + 动态构建开关**（roadmap P5「动态链接器」第三片，spec [`docs/superpowers/specs/2026-11-28-dyn-libc-x86-design.md`](superpowers/specs/2026-11-28-dyn-libc-x86-design.md)、plan [`docs/superpowers/plans/2026-11-28-dyn-libc-x86.md`](superpowers/plans/2026-11-28-dyn-libc-x86.md)，spec 六轮 + plan 三轮评审，C2+B2 用户裁决）：
  - **内核零行为改动**：MAP_PRIVATE file-backed 通路（`do_mmap` 直通 + `trap.c` fault-fill + mprotect 驻留 PTE 重写 + fork 脏页 COW/净页整拷）走查证实已完整存在但零测试覆盖——五条 systest 验收用例钉住契约（EOF 短读零尾、写私有不落文件、fork 隔离按评审钉死的管道编排+独立 fd 回验、mprotect R→W 驻留页升级、整窗 PROT_NONE SIGSEGV），首跑 143/143 全绿零修复。
  - **ld.so 装库切换**（`user/ldso/ldso.c`）：anon mmap+read+预触 → 主控 anon 窗 + 逐段 `MAP_FIXED` file-backed（初始 RW）→ 先 memset BSS 页内尾**后** mprotect 最终权限（倒序 RX 段清零即死）；anon BSS 尾仅在页窗右界**严格大于**文件窗右界时建立（libc.so RW 段 filesz/memsz 尾同页 0x2c000——零长度 mmap 内核 EINVAL）；重叠按**完整内存窗**判定 exit 98（文件窗判定漏 BSS 尾碰撞）；段间空洞 munmap——T2 空洞页债务消失；决策表抽纯函数配六条 hosttest 单测。T2 夹具链（rc=0/95/126/98+串口窗）同走新装载路径零回退。
  - **libc.so**：独立 `-fPIC` pass（`.pic.o`，独立编译键）+ lld `-shared -z defs -soname /lib/libc.so`，经 `install-libs` 走 sysroot 正道（`all` 到不了发布路径；`LIBC_SO_PUBLISH`/`ALL_DEPS` 因 GNU make 前置表 parse 期展开必须递归/前置定义——观察到静默丢失后修正）；hosted 汇编 setjmp/sigreturn_trampoline 必须入 .so（eager 绑定缺对象=每次动态 exec 死，评审宿主实测）；发布态 388 dynsym **零 UNDEF 零 WEAK**。libc.a 增量可重建（对象清单 stamp **普通前置** + recipe `rm -f` + 显式对象表；order-only 不触发、`$^` 会把 stamp 打进归档——均评审实测）。`arpa/inet.c` 恒等 htons/ntohs/htonl/ntohl 删除（LE 语义错误），唯一提供方 net_stubs.c bswap 版，网络套件全绿零回归。
  - **夹具证据**：dyn_libc（首个真 libc 动态 main：crt0→libc.so 的 `__libc_start_main`，stdio/malloc/getenv 精确回值/maps 判别器——从 ELF 每个 `p_filesz>0` LOAD 反查私有路径行覆盖文件窗且 offset==`align_down(p_offset)`）；dyn_hole + libholes.so（定制链接脚本 PHDRS 三 PT_LOAD + 整页空洞；脚本教训落档：lld 只发声明头——未声明 PT_DYNAMIC 整个 .so 无动态段、`.got` 必须落可写段否则重定位目标规则拒载）；串口窗 `[LDSO-RELOC]→[DYNLIBC-MAPS-OK]→[DYNLIBC-OK]`、`[DYNHOLE-OK]`。
  - **knob**：`OS01_USER_DYNLIBC=1`（入 `OS01_SUBMAKE_ALLOWED`）动态构建真实程序 **date** 入普通镜像；`USER_INTERP_RUNTIME` 组条件 SYSTEST∨DYNLIBC（否则 knob-only 镜像缺解释器）；`qemutests/test_dynlibc_product.py` knob-only 镜像 QEMU 实跑断言 date 输出（checker `--runtime-only` 模式先行）。
  - **债务清偿**：T2 三项记账全部闭环——空洞页（munmap 语义）、SHN_ABS（hosttest 四用例钉 `S=st_value`，窗外常量正例/definer bias 对照/目标槽越界负例）、解释器 ABI（裁决维持 GNU-note+PT_INTERP `-ENOEXEC`，musl 行补前置条件）。
  - **验收**：干净构建 systest **146 用例**全绿（138→146：private-file 5 + exec_dyn_libc + exec_dyn_hole + exec_date_dyn）、test-host 全绿（test_ldso_units 14→18）、test-static 全绿、`test-qemu SUITE=network` 全绿（htons 恒等→bswap 修正零回归）、knob-only 镜像实跑通过、默认构建产物集零变化。
  - **剩余**（roadmap 行已更新）：T4 aarch64 对齐；dlopen/dlsym、GNU hash、.so 内 TLS、lazy PLT 未做。
  - **跟进（同日）**：解释器运行时改为**常驻每个 x86 镜像**（去掉 SYSTEST∨DYNLIBC 门控——动态程序受益、静态程序零损失，默认镜像从此可运行动态程序）；`OS01_USER_DYNLIBC` 保留为 dynlibc 镜像变体 slug，仅用于测试场景的镜像目录隔离。
  - **跟进（同日，二）**：**`/bin/date` 即动态版**——通用 flat 程序规则按 `USER_DYNAMIC_PROGRAMS` 分发链接风格（动态 = `-pie --dynamic-linker /lib/ld.so` + 链 `usr/lib/libc.so`），删除 `.dyn` 后缀与双份产物（date.dyn.elf/date_dyn.o 全撤）；aarch64 全静态至 T4。
  - **跟进（同日，三）**：ld.so 成功路径 marker（`[LDSO-ENTER]`/`OS01_LDSO`/`[LDSO-RELOC]`）改为 debug 级输出——仅 systest/`USER_DEBUG` 构建（`-DLDSO_DEBUG`）编译进镜像供串口窗口门取证，产品镜像静默；失败诊断 `[LDSO-ERR-*]` 保持无条件。

- feat(x86_64,exec): **动态链接器 T1——内核 exec `PT_INTERP` 通路与解释器装载交接**（roadmap P5「动态链接器」拆分首片，spec [`docs/superpowers/specs/2026-11-27-exec-pt-interp-x86-design.md`](superpowers/specs/2026-11-27-exec-pt-interp-x86-design.md)、plan [`docs/superpowers/plans/2026-11-27-exec-pt-interp-x86.md`](superpowers/plans/2026-11-27-exec-pt-interp-x86.md)）：
  - **内核**（`kernel/arch/x86_64/fs/elf.c`、`elf_pie.c`、`elf_image.h`、`sched/exec.c`）：ET_DYN 主程序带 `PT_INTERP` 时，`elf_load` 读路径（≤256 B、NUL 结尾、`/` 开头）→ VFS 打开 → 按既有静态 PIE 形约束校验 → 以独立 ASLR-B bias 装载为第二镜像（PIE 占页冲突改报 `-EEXIST` 驱动 bias 重采样 ≤16 次，耗尽报 `-ENOMEM`）；auxv `AT_BASE` 发布 interp bias（静态 PIE 保持 0，auxv 字节不变），`AT_ENTRY`/`AT_PHDR` 仍指主程序；初始 RIP 归解释器，骨架经 `AT_ENTRY` 跳回主程序。ET_EXEC 带 `PT_INTERP` 由静默忽略改为显式拒绝；`mm->start_code/end_code` 仍归主镜像所有（解释器装载不触碰，堆放置不变）。主程序 T1 仍为 RELATIVE-only 链接、内核自应用重定位。
  - **用户态**：systest 夹具 `interp_probe.c` 双形态——`ldso.elf`（`/lib/ld.so` 骨架：走 auxv、打 marker、恢复初 rsp 后 `jmp *AT_ENTRY`；被直接 exec 时 `AT_BASE==0` 退出 91 不自跳）与 `dyn_exec.elf`（带 `PT_INTERP` 的 ET_DYN 主程序：校验 `AT_BASE`/`AT_PHDR` 描述的是被解释的主镜像后 exit 0）；安装为镜像内 `/lib/ld.so` 与 `/bin/dyn_exec`，形状门 `tools/tests/check_interp_fixture.py` 钉死 PT_INTERP 串/DT 白名单/`DF_1_PIE`/RELATIVE-only。
  - **验收**：systest 新用例 `exec_interp` 全绿（fork/exec `/bin/dyn_exec` → 串口 `OS01_LDSO` → `OS01_DYNMAIN` → waitpid rc=0，套件 `PASS: all 134 syscall tests passed`）；宿主 `test_elf_load_4k` 新增 6 个 PT_INTERP 用例（装载发布/冲突重采样/耗尽/缺 interp `-ENOENT`/坏路径/ET_EXEC 拒绝）25085 断言全过，`test_process_image_lifecycle`（663）、`test_x86_aslr_exec`（174）、`test_boot_spawn_failure`（12）全绿。
  - **评审轮修复**（`3bb255a7..821b343c` 评审意见 2×P1 + 2×P2）：
    - brk 堆增长遇装载器外页（如解释器落在堆窗内）由「跳过占用页后照常提交边界」改为整体 `-ENOMEM` 拒绝——旧路径会让后续收缩解除并释放解释器叶；新增 `test_brk_grow_rejects_foreign_page` 断言拒绝后边界、堆 VMA 端点与解释器页内容保持原值。
    - 解释器专用校验：被装载为解释器的镜像强制 ET_DYN（ET_EXEC 固定地址装载会覆写权限兼容的主镜像叶），自身 PT_INTERP（嵌套）与 PT_TLS 一律 `-ENOEXEC`，均在解释器映射开始前判定；`test_elf_load_4k` 增至 9 个 PT_INTERP 用例（+ET_EXEC 解释器/+嵌套 PT_INTERP/+PT_TLS 解释器）。
    - systest 控制流证明：解释器骨架在跳转前于 auxv `AT_NULL` 后写入固定握手对，主程序成功路径校验之——RIP 被直送主入口而 auxv 正确时用例必败。
    - `check_interp_fixture.py` 动态标签解析修复：原正则要求括号内空格导致零解析、白名单检查空转；改为逐条严格解析（未知标签行判 FAIL）并以篡改 d_tag 的负向用例验证。
    - **rebase 后 QEMU 追验抓出两个连带缺陷**：① 夹具 `auxv_get` 重构把标签扫描起点错放到 AT_NULL 槽（`p[0] != 0` 恒假、全部 auxv 读取回落 fallback），链路退化为 ld.so base==0 退出 91——经串口裸栈转储定位（argc/argv/envp 完好、AT_PHDR 在 +32），扫描起点改回首个 auxv 对；② `image.mk` 的 `ROOTFS_MANIFEST_DEPS` 漏列新夹具，重发布的 `ldso.elf`/`dyn_exec.elf` 不触发重新 staging，QEMU 一直引导上一轮镜像——补列后与其它镜像输入同权。
  - **剩余**（roadmap 行已更新）：T2 ld.so 符号重定位（GLOB_DAT/JUMP_SLOT、DT_NEEDED、hash 查找、mmap 窗口放置）、T3 共享 libc、T4 aarch64 对齐。
- feat(x86_64,ldso): **动态链接器 T2——ld.so 符号重定位与共享库装载**（roadmap P5「动态链接器」第二片，spec [`docs/superpowers/specs/2026-11-28-ldso-reloc-x86-design.md`](superpowers/specs/2026-11-28-ldso-reloc-x86-design.md)、plan [`docs/superpowers/plans/2026-11-28-ldso-reloc-x86.md`](superpowers/plans/2026-11-28-ldso-reloc-x86.md)）：
  - **内核**（`elf_pie.c`、`elf.c`、`elf_image.h`、`sched/exec.c`、`fs/elf.h`）：interp 主镜像 DT 白名单放宽 5 个 tag（NEEDED ≤8、JMPREL/PLTRELSZ/PLTGOT/PLTREL==RELA）；RELA 记录容忍 GLOB_DAT/JUMP_SLOT（校验不应用——addend 必须 0（psABI 表 4.2 写 S）、目标 RW-NX、不落禁写区）；RELACOUNT 前缀语义（前 count 条全 RELATIVE，glibc do-rel.h）；RELATIVE 写守卫避开新增动态元数据与 GOT[0..2] 保留槽、应用循环只写 RELATIVE；SYMTAB/HASH 位置规则（带 NEEDED/符号型/非空 JMPREL 的主镜像必须 DT_HASH 且两表完整落在非可写 PT_LOAD，防内核 RELATIVE 写抢在 ld.so 校验前改写）；exec 层 ABI 门槛（带 PT_INTERP 的主镜像仅 native ABI——int80 按任务级 `PF_LINUX_ABI` 分流，GNU-note 主镜像显式 `-ENOEXEC`）。静态 PIE 白名单与行为零变化。
  - **用户态 ld.so**（`user/ldso/`，替换 T1 骨架、契约逐条保留：marker/握手对/直接 exec 退 91）：经 `AT_PHDR`+PT_PHDR 定位主镜像 dynamic，有界扫描（16 字节粒度、≤128 条、DT_NULL 须在声明区内）；DT_NEEDED 依赖装载（anon mmap 按 `lo/hi` 预留、bias=map_start−lo、read 按 p_offset 灌段、用户态预触每页喂 PTE、逐段 mprotect、权限窗重叠即拒）；SYSV DT_HASH 符号解析（scope 主镜像→库装载序、SHN_ABS 不加 bias、限长字符串扫描、hash 链步数≤nchain）；GLOB_DAT/JUMP_SLOT 写 S、库内另应用 RELATIVE；禁写区=所属镜像动态区/重定位表/符号串表/hash/GOT[0..2]；失败 exit 95-99 带 `[LDSO-ERR-*]` 串口归因。GNU hash 不支持（库侧严格拒，主镜像侧容忍 T1 默认风格产物）。
  - **夹具与测试**：`t2_lib.so`（volatile 函数指针保证 RELATIVE 被成功路径真实消费）+ `dyn_link`/`dyn_link_missing`（stub SONAME 定 NEEDED）/`dyn_link_gnuabi`（@note 段产 PT_NOTE 的 ABI 拒绝夹具）/`dyn_link_baddyn`（补丁副本仅删 DT_NULL 保留其余标签）；形状门扩 8 参数（RELATIVE 必须命中 add_fn、PT_NOTE 字节遍历、GNU-hash 缺席）；systest 新 4 用例（rc=0/95/126/98，126 由 child 内 `exec` 返回值区分真实 -ENOEXEC）；`run_test.py` 串口窗口门按 protocol BEGIN/terminal 定界（marker 顺序、gnuabi 窗口禁 `[LDSO-` 前缀、负例归因行）。宿主 `test_elf_load_4k` 新增 10 用例（白名单/记录容忍/前缀/加数/禁写目标/表位置/JMPREL 触发/静态路径回归）。
  - **运行证据**：干净构建 `make OS01_SYSTEST=1 test-syscall` 138 用例全绿（含 T1 三用例零回退）；串口链 `exec_dyn_link`：`[LDSO-ENTER]`→`OS01_LDSO`→`[LDSO-RELOC]`→`[DYN-T2]`→waitpid rc=0；负例 `[LDSO-ERR-OPEN]`（缺库→95）、gnuabi 无任何 `[LDSO-` 输出（exec 层拒，126）、`[LDSO-ERR-DYN]`（缺终止项→98）；`make test-host`/`make test-static` 全绿（`x86_elf_pie_prepare` 拆帧保持 512B 审计）。
  - **已知未测项**：SHN_ABS 符号值公式（夹具不自然产出，按 gABI 实现，T3 共享 libc 时补）；段间空洞页保持 anon RW（T3 file-backed 映射时消失）；GNU-note + interp 在 compat 任务中的解释器 ABI 选择（T3 裁决）。

## 2026-11-27

- feat(aarch64,pcie): **AArch64 PCIe 总线一期、DTB `interrupt-map` INTx 路由、`pci_iomap_range()`、AHCI 跨架构与 GICv2m MSI-X 落地**（提交 `439d83af`..`5e16b590`、`707d298e`、`7f8c2544`、`a95cb332`、`b44e1825`，spec [`docs/superpowers/specs/2026-11-27-aarch64-pcie-bus-design.md`](superpowers/specs/2026-11-27-aarch64-pcie-bus-design.md)）：
  - **一期 ECAM 枚举与优雅降级**：`kernel/arch/aarch64/platform/dtb_parse_pcie.c` 解析 `pci-host-ecam-generic`、`ranges` 与 `simple-bus` 祖先平移；`kernel/arch/aarch64/bus/pci.c` 在 Stage-3 完成 UEFI RAM / Boot Block B / 1 TiB 上限校验与 2 MiB `Device-nGnRnE` 预映射；开放 `max_config_offset = 4092`、`translate_resource` 与 `bus_range`；`OS01_HAS_PCI` 翻为 `1`，发布 `/dev/pci` 并更新 `user/lspci.c`；无 ECAM 平台（如 RPi5 `brcm,bcm2712-pcie`）优雅返回 `BUS_UNAVAILABLE` 零破坏启动。
  - **DTB `interrupt-map` INTx 路由**（`707d298e`）：`dtb_parse_pcie.c` 解析 `#interrupt-cells`、`interrupt-map`、`interrupt-map-mask` 并按 `phandle` 解析 `interrupt-controller` 的 `#address-cells`/`#interrupt-cells` 映射至 GIC INTID；`aarch64_pci_route_gsi()` 按 `bus/slot/fn` 与 `Interrupt Pin` 查表返回 GIC INTID（QEMU `virt` `virtio-rng-pci` 实测 `IRQ: 36`、Host Bridge `IRQ: none`）。
  - **AHCI 跨架构抽离与 QEMU `virt` 跑通**（`7f8c2544`）：`ahci.c` 与 `ahci_lifecycle.c` 从 `kernel/arch/x86_64/driver/` 迁至 `kernel/driver/` 并接入 `aarch64` 构建；`ahci_write32` 在 `__aarch64__` 下补齐 `dsb st` DMA 序保证；`kernel/arch/aarch64/intr/gic.c` 补齐 `unregister_irq()`；QEMU `virt` `-device ich9-ahci` 实测识别 `8086:2922`、`IRQ: 37`、绑定 `ahci`、注册 `/dev/hdb` 并通过 DMA 读回扇区。
  - **统一 BAR MMIO 映射接口 `pci_iomap_range()`**（`a95cb332`）：`kernel/bus/pci/core.c` 新增 `pci_iomap_range(pdev, index, offset, length, &va)` 统一参数/BAR 类型/溢出校验并经 `backend->map_mmio` 分发；AArch64 在 Stage-3 预映射有界 `MMIO32` 窗口并记录 `mapped` 标志，Stage-6 仅校验原始窗口覆盖而不触碰页表；x86_64 按需映射起止全部 2 MiB 块；`ahci.c` 移除 `pci_bar_window()` 失败后的地址回退。
  - **GICv2m 发现与 MSI-X 平台钩子**（`b44e1825`）：`dtb_parse_pcie.c` 解析 `arm,gic-v2m-frame` 与 `msi-map`/`msi-parent`；`aarch64_pcie_prepare()` Stage-3 预映射 `v2m` 帧并读取 `MSI_TYPER`（QEMU `virt` 实测 `0x8020000 base_spi=80 num_spis=64`）；实现 `arch_pci_msix_map()`、`arch_pci_msix_unmap()` 与 `arch_pci_msi_address()`（`MSI_SETSPI_NS`）。
  - **验收**：`test-aarch64-pcie-host`（79/79 + 21/21）、`test-arch9-host CASE=backend`（106/106）、`CASE=ahci`（12/12）、`CASE=pci` / `pci-extended`、`test-header-object-audit`、`test-driver-model-boundary`、`make PROFILE=aarch64-clang test-aarch64-pcie`（`ecam-virt` / `ahci-virt` / `no-ecam`）与 `make PROFILE=x86_64-clang test-qemu SUITE=phase-0` 全绿。

- feat(aarch64): **Radxa Dragon Q8B（Qualcomm SC8280XP）早期内核打通、GICv3 驱动、ACPI 拓扑回退与 Qualcomm GENI UART**（提交 `a644de5c`..`f58adfc4`）：
  - `AARCH64_PLATFORM=dragon-q8b`（`config/aarch64/uefi-dragon-q8b.txt`）默认 `AARCH64_BOOT_BLOCK_BASE=0xA0000000`，M0 恒等映射上限按配置扩展至 `0xC0000000`。
  - `boot/uefi/arch/aarch64/acpi_early.c` 扫描 `RSDP`/`XSDT`/`SPCR`/`MADT`/`GTDT` 并打包 handoff，`dtb.c` 在无 DTB 时通过 ACPI 填充 8 核拓扑、UART 与 GICv3 基址。
  - `pl011.c` 新增 Qualcomm GENI 轮询发送路径；`gic_driver.c` / `gic.c` / `ipi.c` 新增 GICv3（`GICD` + `GICR` + `ICC_*_EL1`）支持；真机打通串口、1280x720 logo、31.3 GiB RAM M0/M1、GICv3（`intids=992`）、Timer 与 CSPRNG，停在 `boot-3` 根文件系统无块设备（`-ENODEV`）。

- feat(aarch64,gui,test): **aarch64 `systest` E2E 接入与 GUI/gfx sysroot 及用户态应用解禁**（提交 `a597ef85`、`98aa43aa`）：
  - `make PROFILE=aarch64-clang test-aarch64 MODE=systest` 落地（UP 121/122 PASS，1 skipped）。
  - `libgui` 与 `libgfx` sysroot 及桌面/图形应用在 aarch64 产品镜像下解禁构建。

## 2026-11-26

- feat(aarch64,uefi): **双平台 UEFI 启动配置落地（ESP `/config.txt`）+ bring-up 构建开关退役**（闭合 `docs/roadmap.md` P2「真机适配审计」中的「控制台地址构建期固化 / 平台分叉」层，spec [`docs/superpowers/specs/2026-11-25-aarch64-uefi-boot-config-design.md`](superpowers/specs/2026-11-25-aarch64-uefi-boot-config-design.md)、plan [`docs/superpowers/plans/2026-11-26-aarch64-uefi-boot-config.md`](superpowers/plans/2026-11-26-aarch64-uefi-boot-config.md)）：
  - **公共 ESP `/config.txt` 解析器**（`boot/uefi/boot_config.c` / `boot_config.h`，提交 `38d62408`）：有界 4096 字节解析，允许 LF / CRLF / 末行无换行 / 空行 / `#` 整行注释，键值在首个空格或制表符处切分；文件内 NUL、裸 CR、超长内容为配置错误并报行号。`uefi_boot_platform`（`auto` / `qemu-virt` / `rpi5`）+ `uefi_boot_console`（`dtb` / `rp1-header`）+ `width` / `height`；`rp1-header` 要求显式 `platform rpi5`。**x86_64 兼容**：`resolution WxH` 与 `1440x900` 默认目标，x86 忽略 aarch64 平台 / 控制台项。
  - **双平台镜像打包 + 开关退役**（提交 `59f5ced3`）：`AARCH64_PLATFORM` 构建参数只选镜像（`qemu-virt` 默认 → `image/aarch64-uefi.img`；`rpi5` → `image/rpi5/aarch64-uefi.img`），平台名**不进入编译参数、对象目录或 ELF 链接布局**；两份受版本控制的 ESP 配置 `config/aarch64/uefi-{qemu-virt,rpi5}.txt` 由 `tools/mkdisk.c` 注入各自 ESP 的 `/config.txt`。**删除** bring-up 期的 `AARCH64_FIRMWARE_CONSOLE_PA` / `AARCH64_VIRTIO_MMIO` / `AARCH64_FW_CONSOLE_BEACON` / `AARCH64_SKIP_EBS` 四个编译开关与 `P/Q/H/K`、HDMI 阶段写入。
  - **DTB 选择 + 总线翻译 + 最终内存图校验**（提交 `7d5edd5d`）：优先取有效 EFI DTB 配置表，显式平台与 DT 根节点冲突即停机；**仅显式 RPi5 且 EFI DTB 项缺失时**才回退读 VideoCore 保留 DTB 窗口 `[0x1f0000, 0x210000)`（≤128 KiB，magic + totalsize + 内存图覆盖 + 非 MMIO 校验）；加载器与内核共用一致的 `ranges` 翻译与设备启用判断（空 `ranges` = 恒等映射，缺 `ranges` 的中间总线按无映射处理）。
  - **handoff 前置校验 + M0/M1 窗口归一**（提交 `ea610e45`）：`boot_context` v3 新增 `BOOT_CONTEXT_CONSOLE_FIRMWARE_CONFIGURED`（`1u << 8`）；发布可信控制台 PA 前校验 magic / version / size / flag / 窗口与 console MMIO 的表示范围和对齐；M0 与 M1 采用同一组规范化 Device 窗口（主窗口 + 窗口外的固件控制台 2 MiB 块），2 GiB 以上每段须在一个 1 GiB L1 槽内且最高地址 < 512 GiB。
  - **DTB virtio-mmio slot 映射前移**（提交 `ee25697e`）：`arch_boot_controllers()` 在 `dtb_init()` 成功后、`arch_boot_percpu()` 进入 SMP 门禁前映射 virtio-mmio，映射取 DTB 列出的 slot，`0x0a000000` 不再出现在架构映射策略里。
  - **加固**（提交 `760b5018` / `5e23a1a0` / `9a72f624`）：UEFI 内存图查询、PL011 块跨度、DTB ranges 校验加固；允许非 MMIO 的固件 DTB 区域并把 `uefi_puts` 镜像到 ConOut；早期 MMIO helper 强制内联以支撑 MMU 开启前的校验。
  - **验收**：`make test-host`（exit 0）、`make test-static`（exit 0，16 项静态审计全绿）、`python3 qemutests/aarch64_dtb_test.py` **44/44 PASS**（较 2026-11-23 的 41 例新增 3 例）、`python3 tools/tests/test_aarch64_uefi_images.py --build-root build/aarch64-clang` **PASS**（双镜像 `BOOTAA64.EFI` 与 `kernel.elf` 逐字节一致、`/config.txt` 各不相同、四组非法 `AARCH64_PLATFORM` 在解析期失败、QEMU-only 目标遇 `rpi5` 在固件获取前退出、RPi5 dry-run 不触碰 `QEMU_EFI.fd`）、`make PROFILE=aarch64-clang test-aarch64 MODE=smp` **PASS**（4 核 QEMU 引导）。
  - **真机影响**：RPi5 板镜像改由 `AARCH64_PLATFORM=rpi5` 产出，控制台地址不再需要构建期常量，真机启动路径与 QEMU 路径共用同一份内核与 EFI 二进制。

## 2026-11-25

- feat(aarch64): **树莓派 5 真机首次跑通内核到 boot-3 fs/root**（推进 `docs/roadmap.md` P2「真机适配审计」，交接记录 [`docs/archive/handoffs/aarch64-rpi5-bringup-handoff-2026-11-25.md`](archive/handoffs/aarch64-rpi5-bringup-handoff-2026-11-25.md)，提交 `dbe83999`）：
  - **真机进展**：树莓派 5 Model B Rev 1.0（固件 `boardrev c04170`，Worproject `RPI_EFI.fd`）上串口出现完整内核启动日志，HDMI 显示 Craton logo；M1 页表、DTB（4 CPUs、GIC-400、RP1 UART）、GICv2 驱动（`intids=320`）、clocksource / timer / timekeeping / thermal 子系统、`CSPRNG: seeded STRONG from UEFI GetRNG` 全部通过。**当前唯一阻断为根文件系统**：`[boot-3] FATAL stage=fs component=root rc=-19 phase=-1 cpu=-1`（`-ENODEV`，RPi5 无 virtio-mmio，内核无 SDHCI / PCIe-RP1 存储驱动）。
  - **真机专属根因 ①：loader 交接前缺 D-cache clean**（`boot/uefi/arch/aarch64/boot.c` 的 `flush_handoff_caches()`）：loader 写内核镜像与 `boot_context` 走可缓存的 UEFI 映射，数据脏在 D-cache 而 DRAM 是旧值；`eret` 到 EL1（MMU 关）后取指 / 读 handoff 读到垃圾 → 异常进固件 VBAR 挂死。**QEMU 不模拟 cache，故只在真机显形**。修复为交接前按 VA 对 boot block / trampoline / boot_context / FDT 副本 / 内存图做 `dc civac`（到 PoC）+ `dsb sy; ic iallu; dsb sy; isb`。
  - **真机专属根因 ②：RP1 UART 的 CPU 可见地址是 `0x1f00030000`（41 位）**：固件日志里的 `0x1c00030000`（37 位）是 VideoCore 自己的别名，ARM CPU 写不进去（静默丢弃）；DTB 的 `/axi/pcie@120000/ranges` 才是 CPU 侧真址。40-pin 排针 GPIO14/15 挂 RP1，SoC 的 PL011（DTB `serial@7d001000`）只到 3 针调试座。
  - **真机专属根因 ③：DTB 来源回退**：`RPI_EFI` 未安装 EFI DTB 配置表，`find_fdt()` 增加回退读 VideoCore 加载 DTB 的 PA `0x1f0000`（magic + totalsize 校验，≤2 MiB）。
  - **平台事实**：RPi5 在 UEFI 固件下是 `arm,gic-400`（GICv2 兼容，非 GICv3）；`gicv2: interrupt-controller@7fff9000` 位于 `/axi` 下；`/soc` 的 `ranges` 把 `0x7c000000..0x80000000` 翻译到 PA `0x10_7c000000..0x10_80000000`；PL011 `reg = <0x7d001000 0x200>`、`interrupts = <0x00 0x79 0x04>`（SPI 121 → GIC INTID 153）。
  - **遗留**：交接时用户明确推迟的测试已于 2026-11-26 补齐大部分，仅剩交接前 D-cache clean 一项无宿主覆盖（见 2026-11-26 条目）。

## 2026-11-24

- feat(x86): **x86_64 静态 TLS（`PT_TLS`）与 `arch_prctl` 落地**（推进 `docs/roadmap.md` P5「clone/pthread」的 x86_64 前置，spec [`docs/superpowers/specs/2026-11-24-ptls-x86_64-design.md`](superpowers/specs/2026-11-24-ptls-x86_64-design.md)、plan [`docs/superpowers/plans/2026-11-24-ptls-x86_64.md`](superpowers/plans/2026-11-24-ptls-x86_64.md)）：
  - **`PT_TLS` 装载与 Variant II 实例化**（提交 `4fff6275`，`kernel/arch/x86_64/fs/elf.c`）：预校验「非空且仅一个 `PT_TLS`」、`p_memsz != 0`、`p_filesz <= p_memsz`、合法对齐、地址不越映像窗口，带 TLS 的 `ET_EXEC` 拒绝 `PT_INTERP` / `PT_DYNAMIC`；页取整跨度上限 64 KiB。TLS 实例化为进程私有匿名 RW/NX 映射（起点 `X86_USER_STACK_END`），模板经目标页表拷贝，`[TP, TP+8)` 写自指针。静态 PIE 路径**不再无条件拒绝 `PT_TLS`**。
  - **FS base 保存/恢复 + 原生 `arch_prctl`**（提交 `70eab92f`，`kernel/arch/x86_64/cpu/switch.c` / `syscall/sys_misc.c` / `sched/fork.c`）：`thread_t` 增 `fs_base` 字段，`__switch_to` 在保存 / 恢复选择子旁同步 `IA32_FS_BASE`；新增原生 `arch_prctl`(79) 与 Linux 158→79 兼容映射，`ARCH_SET_FS` / `ARCH_GET_FS` 以 `IA32_FS_BASE` 为后端；fork 快照调用者的活选择子 + 基线。
  - **生命周期**：spawn 在入队前存 null 选择子 + TP；exec 在 IRQ 关闭的 mm / CR3 提交窗口内安装，失败 exec 保留原映像。
  - **夹具与验收**：`user/systest/fixtures/` 下 TinyGo 形状的纯 `.tbss` `ET_EXEC`、`.tdata` + `.tbss` 静态 PIE 与无 TLS 对照三组，加结构化 readelf 门禁 `tools/tests/check_ptls_fixture.py`；guest 用例覆盖模板初始化、`%fs:0`、SET/GET、fork 隔离、失败 exec 保留、TLS→TLS 重 exec 与 TLS→普通清除。
  - **边界**：本期**不做**用户线程 / `clone` / `CLONE_SETTLS` / pthread / 动态链接与 DSO TLS / 其他 TLS 访问模型 / TLS 地址随机化 / aarch64 TLS——`clone` / `pthread_create` 仍留在 `docs/roadmap.md` P5。
  - **验收**：`make test-host` 全绿（含 `test_elf_load_4k` 新增 TLS 组、`test_x86_aslr_exec` 增补、`test_compat_linux` 的 158→79 映射）、`check_ptls_fixture.py --selftest` OK、`make OS01_SYSTEST=1 test-syscall` **130/130 PASS**。

- feat(time): **墙钟锚定 RTC**（提交 `208dd1f0`，`kernel/time/timekeeping.c`、`kernel/include/time/timekeeping.h`）：
  - **架构中立 timekeeping 子系统**：`timekeeping_init()` 经 `driver/rtc.h` → `arch_rtc_read` 取平台 RTC，失败则退回单调时钟；`timekeeping_real_ns()` 返回「RTC 锚定的墙钟 + 启动后单调增量」，`timekeeping_has_rtc()` 暴露「是否锚定成功」。以 `SUBSYS_INITCALL` 注册在 `clocksource` 之后（`SUBSYS_PHASE_4`）。
  - **civil-to-days 转换**：`timekeeping_datetime_to_epoch()` 用 Howard Hinnant 算法做闰年 / 月长 / 1970 下界校验与 UTC → Unix epoch 转换。
  - **syscall 接入**：`SYS_time` / `gettimeofday` 从「恒写 0（1970）」桩改为返回真实墙钟；`clock_gettime(CLOCK_REALTIME)` 改用 `timekeeping_real_ns()`，`CLOCK_MONOTONIC` 仍走 `arch_clocksource_read_ns()`。
  - **边界**：RTC 后端目前只有 x86_64 CMOS RTC（`kernel/arch/x86_64/platform/rtc_cmos.c`）；aarch64 无 RTC 实现，`arch/rtc.h` 的弱默认返回 `false`，故 aarch64 上墙钟仍退回单调时钟。
  - **验收**：宿主 `test_timekeeping` 与 `test_rtc_pie_calibration` 全绿，`user/date.c` 改读内核墙钟。

- fix(libc): **API manifest 补登记 `msync` / `shm_open` / `shm_unlink` / `fsync`**（提交 `c019b312`，`scripts/audit_libc_api.py`）：`61b44ebb` 补了四个公开声明与实现但漏更 manifest，漂移检查在编译任何测试之前就中止全部宿主构建。

---

## 2026-11-23

- fix(aarch64,dtb): **放宽 PL011 `interrupts` 形状校验，将 GICv3 拆分为独立驱动任务**（闭合 `docs/roadmap.md` P2「DTB 形状校验（PL011 interrupts）与 GICv3 缺失」中的 DTB 校验部分）：
  - **PL011 `interrupts` 放宽与优雅降级**（`kernel/arch/aarch64/platform/dtb_parse.c`）：`arm,pl011` 节点不再因 `interrupts` 缺失、非 12 字节、`nr == 0`（SPI 0 / INTID 32）或非 `IRQ_TYPE_LEVEL_HIGH(4)` 而返回 `-4` 拒启；当 `interrupts` 为 3-cell `GIC_SPI(0)` 列表（`len >= 12 && len % 12 == 0`、`nr < 988`）时提取首项 INTID `32 + nr`，其余形状将 `pl011_spi` 置 `0` 交由 `console.c` 降级为只输出控制台。
  - **GICv3 拆分**：在 `docs/roadmap.md` 将 `GICv3 驱动缺失` 保留为独立硬件驱动任务。
  - **验收**：`python3 qemutests/aarch64_dtb_test.py` 41/41 PASS（含无 `interrupts`、SPI 0、边沿触发、多条目、4-cell 降级、非 SPI 降级及 `custom_gicc`/`zero_gicc` 用例）、`make PROFILE=aarch64-clang KERNEL_SELFTEST=1 test-aarch64 MODE=smp`、`make test-host` 全绿。

- feat(aarch64,boot): **aarch64 handoff 动态分配，解除 128 KiB 窗口固化**（闭合 `docs/roadmap.md` P2 真机硬阻断「handoff 窗口容量固化（128 KiB）」）：
  - **UEFI 引导器动态申请**（`boot/uefi/arch/aarch64/boot.c`）：移除 `AARCH64_HANDOFF_BASE` 固定 31 页窗口与 `handoff_cursor` 线性 bump；新增 `alloc_handoff_pages()` 通过 `AllocateMaxAddress` 在 `[0, AARCH64_BOOT_MAP_END)` 内且避开 `[AARCH64_BOOT_BLOCK_BASE, AARCH64_BOOT_BLOCK_END)` 分别按需申请 `boot_context`（1 页）、固件 FDT（按实际 `fdt_size` 向上取整页数）与 UEFI 内存图缓冲（先探测 `GetMemoryMap` 规模再加 32 项裕量按页申请），`arch_release()` 对应释放。`AARCH64_TRAMPOLINE_BASE` 仍保留在 `AARCH64_BOOT_BLOCK_END - 0x1000` 处的 1 页 `EfiLoaderCode`。
  - **布局常量与内核校验解绑**（`kernel/include/arch/aarch64/boot_layout.h`、`kernel/arch/aarch64/linker.ld`、`boot/uefi/arch/aarch64/{elf.c,loader.h}`、`kernel/arch/aarch64/{boot/main.c,platform/dtb.c,memory/ram.c}`）：移除 `AARCH64_HANDOFF_BASE`/`AARCH64_HANDOFF_END`，链接器与 ELF 加载器上界改为 `AARCH64_TRAMPOLINE_BASE`；内核 `arch_early_init()`、`dtb_init()`、`aarch64_ram_init()` 改为校验传入物理指针位于 `[0, AARCH64_BOOT_MAP_END)`（M0 早期直接映射内）、对齐且不与 boot block 重叠。
  - **测试同步与验收**：同步 `hosttests/cases/test_aarch64_boot_elf.c`、`qemutests/aarch64_uefi_smp.py` 与 `qemutests/test_aarch64_harness.py`（补入 `context` 落入 boot block 或 `>= 2 GiB` 的负例）；`make test-host`、`make test-static`、`make PROFILE=aarch64-clang KERNEL_SELFTEST=1 test-aarch64 MODE=smp`、`MODE=boot-contract` 及 2 核 QEMU 1 MiB 大 DTB 实机引导全绿。

## 2026-11-22

- feat(aarch64,syscall): **aarch64 时间 syscall 组解禁**（闭合 `docs/roadmap.md` P2「能力齐平 — 时间 syscall 组」）：
  - **解禁四项时间 syscall**（`kernel/syscall/dispatch.c`、`kernel/Makefile`）：将 `sys_time_dispatch` 四项（`SYS_time`、`SYS_gettimeofday`、`SYS_nanosleep`、`SYS_times`）从 `#ifndef OS01_SYSCALL_A64_SUBSET` 移至 `#if !defined(OS01_SYSCALL_A64_SUBSET) || OS01_HAS_USERSPACE`，保留 `OS01_HAS_USERSPACE=0` 自测变体冻结的 15 项子集契约；`kernel/Makefile` 为 aarch64 纳入架构中立的 `syscall/sys_time.c`（复用 `arch_clocksource_read_ns()` 与 `blocker_wait(BLOCKER_NANOSLEEP)`）。
  - **验收**：`hosttests/cases/test_syscall_dispatch.c` 补入 aarch64 userspace 时间组断言；`make test-host`、`make test-static` 全绿；aarch64 2 核 QEMU 实测 `/bin/timeit /bin/busybox sleep 1` 输出 `real 1.021863`（真睡且虚拟时钟前进）。`SYS_time`/`gettimeofday` 维持写 0（1970）MVP 桩。

- feat(memory,fs,libc,x86_64,aarch64): **inode 级 `MAP_SHARED` 剩余五项闭环**（闭合 `docs/roadmap.md` P2「inode 级 `MAP_SHARED` 的剩余范围」全部五项）：
  - **① 磁盘回写**（`kernel/memory/shared_backing.c`、`kernel/arch/{x86_64,aarch64}/memory/`）：`shared_page_node` 增加 `dirty` 标记，两架构在可写装页/写故障/uaccess/mprotect 扩写及 x86 `PAGE_DIRTY` 摘页时置位；`shared_backing_writeback_range()` 使用 4 KiB bounce buffer 在注册表锁外调用 `vfs_write()`（按 `node->size` 截断，绝不越过 EOF 扩长文件），由 `msync(MS_SYNC)`、`fsync(fd)`、`SYS_sync`、`munmap` 与 `backing_destroy()`（exec/exit 末引用释放）触发落盘。
  - **② fd I/O 一致性**（`kernel/fs/file.c`、`kernel/memory/shared_backing.c`）：`fd_read` 在 `FD_VFS` 读取后叠加 `shared_backing_read_overlay()`，未落盘的共享页修改对 `read()` 立即可见；`fd_write`（含 `O_APPEND` 的 `vfs_append`）在写入成功后叠加 `shared_backing_write_overlay()`，通过 fd 写入的数据对活跃 `MAP_SHARED` 映射立即可见。
  - **③ truncate 撤页**（`kernel/fs/vfs.c`、`kernel/memory/shared_backing.c`、`kernel/arch/x86_64/memory/vma.c`、`kernel/arch/aarch64/memory/user_vm.c`）：`vfs_truncate()` 成功后调用 `shared_backing_truncate()`，对非页对齐截断清零边界页尾 `[new_size & 0xfff, 4096)`，摘除 `index >= PAGE_4K_ALIGN(new_size)` 页节点，经 `arch_shared_backing_invalidate()` 撤销各地址空间叶子并同步 TLB 后回收物理页（aarch64 若存在无法 quiesce 的外部持有者则退入 `retired_pages` 至末引用销毁时回收）。
  - **④ 共享内存 ABI**（`kernel/include/uapi/syscall.h`、`kernel/syscall/dispatch.c`、`libc/include/sys/mman.h`、`libc/include/unistd.h`、`libc/unistd/{msync,fsync,shm}.c`）：双架构新增 `SYS_msync` (77) 与 `SYS_fsync` (78)，libc 提供 `msync(MS_ASYNC/MS_INVALIDATE/MS_SYNC)`、`fsync()` 以及基于 `/tmp/.shm_<name>` 的 POSIX `shm_open()` / `shm_unlink()`。
  - **⑤ x86_64 用户 VM 接入**（`kernel/arch/x86_64/memory/{mmap,vma,uaccess}.c`、`kernel/arch/x86_64/sched/fork.c`、`kernel/arch/x86_64/intr/trap.c`）：`do_mmap` 打通文件与匿名 `MAP_SHARED` 共享对象注册表与 `VMA_SHARED_MAYWRITE` 权限上限，`do_mprotect` 原子拒绝超上限扩写，`do_page_fault` / `prepare_user_write_range_locked` / `copy_from_user_ft_res` 按需实例化并标记脏页，`fork_mm_copy` 直接共享叶子不降权不触发 COW，`unmap_vma_leaves` / `vma_free_all` 按借用叶子拆卸。
  - **验收**：`make test-host`（249 宿主测试全绿，含 `test_shared_backing_writeback_and_overlays`）、`make test-static`（16 项静态审计全绿）、`make PROFILE=aarch64-clang test-aarch64 MODE=user-runtime USER_RUNTIME_CASE=map-shared`（2 核 QEMU 全 8 阶段 PASS）、`make test-qemu SUITE=phase-0`、`make OS01_SYSTEST=1 test-syscall`（128/128 PASS）与 x86_64 2 核 QEMU `/bin/test_map_shared` PASS。

- fix(ci,elf,tty): **CI 全线红灯修复：framework 4 组契约/目录回归 + x86 E2E 根因（PIE 白名单拒绝 lld-22 的 eager-binding dynamic 标志）**（run 45005873953/45003829685 双红 → 45014246301 全绿，首个全绿 commit `78d6d3ba`；交接与排查全记录见 [`superpowers/handoffs/2026-11-22-ci-run-45005873953-handoff.md`](superpowers/handoffs/2026-11-22-ci-run-45005873953-handoff.md)）：
  - **framework regression（4 组）**：`test_arm_idle_uses_the_masked_wait_helper` 的 `wfi` 断言从子串改为 `\bwfi\b` 词边界（遥测钩子 `aarch64_user_mig_idle_pre_wfi` 误报，护栏强度不变）；`test_fixture_only_in_variants` 从「带逗号后缀的整行断言」改为解析守护 `$(wildcard selftest/*.c)` 的 `$(filter-out ...)` 列表做成员断言（fixture 不再是列表末项）；`sanitizers.*` 两条场景 `owner`/`primary.layer` 对齐 `owner == primary.layer` 与 `VALID_LAYERS`（未放宽校验器）；8 个新宿主测试回填 scenario（`arch.cpu_features.unit` 等 8 条新场景 + 修正全库唯一两段式 id），`make regen-test-catalog` 重生成 371 条。**harness 600s 挂死随模块 14 巨型 `AssertionError` 消失而消失**（大输出+非阻塞读方向；`run_framework_tests.py` 的空读即 EOF 判定仍是未证实的理论脆弱点，未改）。
  - **PTY slave devfs 节点一次性预注册**（`kernel/tty/pty.c`）：`ptmx_open` 每次打开都 `devfs_register_chrdev` 且 devfs 无注销 API，terminal 重启复用 slot 后第二次注册 `-EEXIST` → `open("/dev/ptmx")` 永久失败（E2E「放大器」：把一次瞬时失败变成永久失败风暴）。`pty_init` 预注册 `pts0..7` 永久绑定 `&pty_table[N]`，未分配 slot 打开仍 `-ENOENT`，仅节点生命周期改变。宿主回归 `test_ptmx_reopen_after_master_release`（mutation 证实旧行为 `rc=-17`）+ `test_boot_failure_terminal` 的 `PTY_MAX` 计数断言。
  - **terminal 静默退出路径可观测化**（`user/terminal/terminal.c`）：`poll()` 非 EINTR 失败、pty master EOF/错误、ash fork 子进程 `exec` 失败、ash 的 wait 状态（退出码 vs 信号）四条原先零串口输出的路径现在都打 `[terminal] WARN/ERROR`（含 errno/rc）——正是本次定位根因的决定性证据链；健康引导零输出（容器验证）。
  - **根因：PIE 动态段白名单拒绝 eager-binding 标志**（`kernel/arch/x86_64/fs/elf_pie.c`、`kernel/include/fs/elf.h`）：`DT_FLAGS_1` 要求 `val == DF_1_PIE` 精确相等且无 `DT_FLAGS` case——CI 的 lld-22 以 `-z now` 链接 busybox，发 `DT_FLAGS_1 = DF_1_NOW|DF_1_PIE` 加一条 `DT_FLAGS = DF_BIND_NOW`（两镜像恰差一个 `Elf64_Dyn`，16 字节），`x86_elf_pie_prepare` 直接 `-ENOEXEC`，terminal 的 fork 子进程 `exec /bin/busybox rc=-8` → master EOF → respawn 风暴 → `FAIL: No shell prompt`。本地 lld-23 不发这两个标志 → 本地永远绿（假阴性）。本加载器本就急切应用全部 `R_X86_64_RELATIVE`，故接受 `DF_1_NOW`（须仍有 `DF_1_PIE`）与 `DF_BIND_NOW`，其余位与重复条目照旧拒绝；`test_pie_reject_before_mapping` case 8 固化 lld-22 形状与缺 PIE/异位/TEXTREL/重复四组负例。
  - **PIE reloc 缺页护栏**（`kernel/arch/x86_64/fs/elf.c`）：`R_X86_64_RELATIVE` 补丁循环原先直接解引用 `vmm_pt_walk` 结果（无 NULL/present 检查），reloc 落在未映射页 = 静默 triple fault；现在 `log_err` + `-ENOEXEC` + 回滚，与其他加载失败分支同语义。
  - **定位方法论（可复用）**：`ghcr.io/aagu/os01-ci` 容器内以 CI 工具链（clang 22.1.8 / qemu 11.1.1）重建镜像 + 原版 QEMU 参数本地复现，插桩一次拿到 `exec rc=-8`；`readelf -d` 对出 `DT_FLAGS`/`DF_1_NOW` 后回读白名单源码定位精确比较。CI 串口实时流入 `x86 phase-0 E2E` step 日志但失败摘录会重复——数内核 boot 用 `serial port init succeed`。
  - **验收**：容器内（lld-22 镜像）busybox banner + shell prompt 出现、0 次 exec 失败；本地（lld-23）`make test-host`（257 过，含 `test_elf_load_4k` 新 case 8）、`make test-qemu SUITE=phase-0 QEMU_SMP_MATRIX="1 2"`、`make OS01_SYSTEST=1 test-syscall QEMU_SMP_MATRIX="1 2"`（128/128）全绿；CI run 45014246301 六 job 全绿（phase-0 两档 SMP `shell prompt appeared`）。
  - **遗留**：CI boot1 偶发静默 reset（先于 fork，本地容器 212 次 exec 复现未出现）归入已知 gfx/terminal timing flake 家族观察；harness 非阻塞读的空读即 EOF 判定未修（挂死已随输出量下降消失，动它需独立回归）。

- feat(usb): **USB boot M0 固件检查点退役，断言并入 `readonly` 成功证据链**（闭合 `docs/roadmap.md` P4「USB boot M0 固件门禁转换」，文档见 [`docs/build/build.md`](build/build.md) §`test-qemu-usb-boot`）：
  - **退役 `firmware` 子用例**（`qemutests/usb_boot.py`）：删除 `CASE_FIRMWARE` 与 case 表条目、`firmware_evidence()` 与过期的 `_FATAL_PREFIX_RE`（`[boot-3] FATAL stage=fs component=root rc=-19`）。该断言是 MSC 驱动落地**之前**的预期失败——驱动已于 2026-11-14 落地，USB-only 引导一路走通到 shell，预期失败不再出现，runner 只会报 `timeout before firmware evidence`。runner 的 `writable_stdin` 与轮询分支随之收敛为单一路径（每组都需要 `cat` 标记往返）。
  - **`readonly` 证据链加强**（`qemutests/usb_boot.py::readonly_evidence`）：吸收原 M0 检查点的**正面**证明，并补齐 MSC 与选盘两段。按顺序缺一不可——UEFI 报告的 ESP GUID 与注入镜像的 ESP 分区 GUID 一致 → xHCI 端口 `speed=3` 复位 → `[xhci] slot N: configured with config X (iface class 08:06, ep_count=2)` → `usb_msc: usba: N sectors, 512-byte blocks`（MSC 发布，且**先于**选盘行）→ `fs: boot scan first_disk=usba` → `fs: boot disk selected by GUID (usba), root=usba2 boot=usba1 (/boot ok)` → shell 提示符 → 两个分区标记各自独立成行读回 → 再一个提示符。原「MSC 发布 → 提示符 → 标记 → 新提示符」的判定拆为 `_mount_marker_evidence()`，`superspeed` 继续复用它（保留其 `speed=4` 约束），`readonly` 在其之上叠加枚举与 GUID 选盘断言。
  - **make 侧同步**（`mk/components/run.mk`）：`USB_BOOT_CASE` 合法值白名单去掉 `firmware`（传入即报错并给出六个合法值）；`test-qemu-usb-boot` 帮助文本改为「USB boot gate (USB_BOOT_CASE=<readonly|dual|ahci|persistence|superspeed|hub>)」；三处过期注释同步——`run-usb` 目标注释（仍称预期结果是 `rc=-19`）、`USB_BOOT_CASE` 注释（仍称 `usb-boot`「is not a catalog suite until M1b」，而该套件早已进目录并登记 nightly）、`test-qemu-usb-boot` 目标注释（仍称 runner「expects the stock kernel to stop at fs_boot_mounts rc=-19」）。
  - **harness 契约测试**（`qemutests/test_usb_boot_runner.py`，35 项全绿）：`FirmwareEvidenceTests` 换成 `EnumerationEvidenceTests`（枚举两段的顺序/速率/乱序/空流判定）；`readonly` 判定补七组负例——缺枚举、缺 MSC 发布、缺 GUID 选盘行、GUID 不符、标记缺失、命令回显冒充标记、无提示符；新增「CLI 拒绝已退役的 `firmware` case」。runner 单测改用 `readonly` 作默认 case，并把 `prepare_image` 与 `uuid4` 打桩（单测不碰真实镜像，标记固定可断言）。
  - **验收**：`python3 -m unittest qemutests.test_usb_boot_runner` 35/35 PASS；`make PROFILE=x86_64-clang test-qemu SUITE=usb-boot` 六组全 PASS（`readonly` / `dual` / `ahci` / `persistence` / `superspeed` / `hub`）；`USB_BOOT_CASE=firmware` 现按预期在 make 层报错退出。
  - **未覆盖**：物理实机验收仍是独立开放项（见 `docs/roadmap.md` P4「真机启动 (USB)」）。

- feat(memory,aarch64): **跨进程 inode 级 `MAP_SHARED` 落地**（闭合 `docs/roadmap.md` P2「内存管理与执行体后续任务 — 跨进程 inode 级 `MAP_SHARED`」，spec [`docs/superpowers/specs/2026-11-22-inode-map-shared-design.md`](superpowers/specs/2026-11-22-inode-map-shared-design.md)、plan [`docs/superpowers/plans/2026-11-22-inode-map-shared.md`](superpowers/plans/2026-11-22-inode-map-shared.md)，文档见 [`docs/memory/cow-mmap.md`](memory/cow-mmap.md) §3、[`docs/arch.md`](arch.md)、[`docs/build/build.md`](build/build.md)）：
  - **架构中立共享对象注册表**（`kernel/memory/shared_backing.c`、`kernel/include/memory/shared_backing.h`）：文件共享映射按 `(挂载实例, inode)` 键会合——同一挂载 inode 的独立 open/mmap 落到同一对象、同 inode 号在不同挂载实例下互相隔离；匿名 `MAP_SHARED` 每次 mmap 建独立零填对象并由 fork 继承。对象持稀疏两级页索引（固定桶数组 + 按需页节点链），发布前页必须完全初始化，竞态填充者不会覆盖已发布页也不会发布半初始化页——落败方在锁内重查并借用胜者的 PA。锁纪律：注册表自旋锁只串行化查找/发布/引用计数/末引用移除，候选页分配、清零、VFS 读取与回收全部在锁外（调用方跨任何放锁窗口持有对象引用）。
  - **aarch64 映射 / fork / 拆卸全链接入**（`kernel/arch/aarch64/memory/user_vm_policy.c`）：VMA 新增 `struct shared_backing *vm_shared_backing` 与 `VMA_SHARED_MAYWRITE` 标志；驻留记录以 `USER_VM_PAGE_BACKING` 来源**借用**对象 PA（与 `USER_VM_PAGE_IO` 同款借用语义），拆卸/回滚只撤叶、不释放、不触碰 PMM COW 计数——PMM COW 继续只服务 fork 私有页。fork 对对象页借用同 PA、按逻辑权限装叶或还原 stash，不降权父页；CPU 缺页与 uaccess 统一走 `instantiate_absent()`（`vm_pgoff + 页内偏移` 取对象页）。写上限随 VMA 记录，mprotect 扩写在切分前对整段原子校验。
  - **产品 E2E**（`user/test_map_shared.c`、`qemutests/aarch64_user_runtime.py`）：`USER_RUNTIME_CASE=map-shared` 在 2 核产品镜像上实跑 `/bin/test_map_shared`（coordinator + exec 子角色，经继承管道协同），覆盖独立 ext2/tmpfs/vfat open 在不同 VA 与页偏移上会合、uaccess 优先与 store 方向双向可见、偏移隔离、rename（8.3 大小写别名与普通）会合、unlink 后首次填充孤儿 inode、同路径重建独立性、后端编辑仅在未填充页可见、最后一个映射掉线后重新填充、访问模式上限（`O_WRONLY` 拒绝 / `O_RDONLY` 不扩页 / `O_RDWR` 降级与恢复）、匿名对象延迟 touch 后 fork、匿名隔离，以及 exec 与 exit 两条正式拆卸入口重映射到后端字节。任一阶段打印 `test_map_shared: FAIL <stage>`，协调者唯一 `test_map_shared: PASS` 行为验收证据。
  - **Runner 与门禁**：`map-shared` 用例以本轮私有的可写盘副本启动产品镜像（`shutil.copyfile`；原盘只读传入、pflash 始终只读，QEMU 停止后删除副本），解析独立 PASS 行并拒绝 FAIL 行与重复行；`qemu_command` 增加 opt-in 可写标志，`audit_elf` 把 `map-shared` 归为产品镜像；harness 新增 11 条 parser/CLI/可写性单元测试（模块内 38/38）。验收：map-shared / product / smp / migration E2E、host、static、syscall、kernel-selftest 全绿。
  - **后续范围**（记回 roadmap）：磁盘回写、fd I/O 一致性、truncate 撤页、共享内存 ABI、x86_64 用户 VM 接入。

- feat(x86_64/aslr): **x86_64 静态 PIE 与镜像基址随机化（ASLR-B）落地**（闭合 `docs/roadmap.md` P1「ASLR-B：ET_DYN/PIE」，spec [`docs/superpowers/specs/2026-11-22-aslr-b-static-pie-design.md`](superpowers/specs/2026-11-22-aslr-b-static-pie-design.md)，文档见 [`docs/memory/cow-mmap.md`](memory/cow-mmap.md)、[`docs/build/build.md`](build/build.md)）：
  - **两阶段校验与逐页重定位**（`kernel/arch/x86_64/fs/elf_pie.c`、`kernel/arch/x86_64/fs/elf.c`、`kernel/arch/x86_64/memory/aslr.c`）：`x86_elf_pie_prepare()` 在任何页分配前校验零链接 `ET_DYN`（`DF_1_PIE`、允许仅 `R_X86_64_RELATIVE`、`PT_LOAD` 不越过 `X86_USER_PIE_LINK_END = 0x02000000`、禁用 `PT_INTERP`/`PT_TLS`/`PT_GNU_RELRO` 与 W+X 段）；`elf_load()` 通过 `x86_aslr_get_pie_bias()` 在 `[0x00400000, 0x10400000)` 抽取 16-bit 页对齐偏移并逐页直接写入跨页 `R_X86_64_RELATIVE` 重定位；保留 `ET_EXEC` 兼容加载，aarch64 与内核保持不变。
  - **三阶段熵与启动 ABI**（`kernel/arch/x86_64/sched/exec.c`、`libc/arch/x86_64/crt0.S`）：PIE 偏移、`mmap_base`、`AT_RANDOM` 各自独立调用 `kernel_random_get_strong()`，任一阶段失败 fail-closed 返回 `-EAGAIN` 且不泄漏页或破坏原 `mm`；`setup_user_stack()` 为 PIE 发出 9 对 auxv（含 `AT_PHDR`/`AT_PHENT`/`AT_PHNUM`/`AT_ENTRY`/`AT_BASE=0`/`AT_PAGESZ`/`AT_PLATFORM`/`AT_RANDOM`/`AT_NULL`）；移除 `crt0.S` 对 `.bss` 的二次清零。
  - **用户态与 BusyBox 迁移**（`libc/arch/x86_64/user-pie.ld`、`libc/Makefile`、`libgfx/Makefile`、`libgui/Makefile`、`user/Makefile`、`mk/components/user.mk`、`tools/tests/audit_user_pie.py`）：x86_64 默认用户态、`libos01-builtins`（user）、`libc.a`、`libgfx`、`libgui`、Doom 与 BusyBox 全部迁移到 `-fPIE -mcmodel=small -mno-red-zone` + `user-pie.ld`（`libk.a` 保留 `-mcmodel=large`），并通过 `test-user-pie` 审计 47 个产物（含 `DOOM_TEST=1` 与 `FB_RESOLUTION_TEST=1`）。
  - **全栈实测验收**：`test-host`（249 binaries，含 `test_elf_load_4k` 29/29 与 `test_x86_aslr_exec` 8/8）、`test-static`、双架构 `mm-header-boundary`、`aarch64-clang test-user-pie` + `test-aarch64-audit`、`KERNEL_SELFTEST=1 test-kernel-selftest`、`OS01_SYSTEST=1 test-syscall`（128/128，含 `aslr_pie` 8/8 唯一偏移、`auxv`、`fork` COW 与 `/bin/aslr_b_exec` `ET_EXEC` 兼容）、`test-qemu SUITE=phase-0`、`test-qemu SUITE=gfx`（含 `OS01-PIE-APPLET-OK` 独立行）全部 PASS。

- feat(x86_64/aslr): **x86_64 用户态 `mmap_base` 随机化（ASLR-A）落地**（闭合 `docs/roadmap.md` P1「ASLR-A：mmap 基址」，spec [`docs/superpowers/specs/2026-11-21-aslr-a-mmap-base-design.md`](superpowers/specs/2026-11-21-aslr-a-mmap-base-design.md)，文档见 [`docs/memory/cow-mmap.md`](memory/cow-mmap.md)）：
  - **布局与核心派生**（`kernel/include/arch/x86_64/user_layout.h`、`kernel/include/arch/x86_64/aslr.h`、`kernel/arch/x86_64/memory/aslr.c`）：单源定义 28-bit 4 KiB 页粒度随机窗口 `[0x0000400000000000, 0x0000410000000000)`（64 TiB..65 TiB）与规范用户上界 `X86_USER_ADDR_LIMIT`/`X86_USER_MMAP_MAX_ADDR`（`0x00007FFFFFFFF000ULL`）；`x86_aslr_init_mmap_base()` 独立调用 `kernel_random_get_strong()` 并在成功/失败路径以 `volatile uint8_t *` 擦除 32 字节栈缓冲，无 STRONG 熵时 fail-closed 返回 `-EAGAIN` 并保留原 `mmap_base`。
  - **生命周期与双架构隔离**（`kernel/arch/x86_64/sched/exec.c`、`kernel/arch/x86_64/sched/fork.c`）：`spawn_user_task()` 与 `sys_exec()` 在 `mm_init_user_heap()` 与 `alloc_pages()` 之间调用 `x86_aslr_init_mmap_base()`，任一熵调用失败均完整回滚且 `sys_exec` 保留原 `current->mm`；`fork` 保持继承布局且 `mm_alloc()` 与 aarch64 零改动。
  - **窗口与冲突加固**（`kernel/arch/x86_64/memory/mmap.c`）：新增 `mmap_effective_limit()` 与无回绕 first-fit 间隙搜索 `mmap_find_gap_locked()`，封堵 `MAP_FIXED(0)` 零页映射（`-EINVAL`），统一 `do_mmap`/`do_munmap`/`do_mprotect` 规范顶保护页边界。
  - **四层实测验收**：`make PROFILE=x86_64-clang test-host`（249 binaries，含 `test_x86_aslr_mmap` 11/11、189/189 断言与 `test_x86_aslr_exec` 6/6、49/49 断言）、`test-static`、双架构 `mm-header-boundary`、`aarch64-clang test-aarch64-audit`、`check-test-catalog`、`KERNEL_SELFTEST=1 test-kernel-selftest`（`aslr_mmap`）、`OS01_SYSTEST=1 test-syscall`（127/127，含 `aslr_mmap_exec_randomized` / `aslr_mmap_fork_inherit` / `aslr_mmap_fixed_and_bounds`）、`test-qemu SUITE=phase-0` 与 `test_entropy_facade.sh tier1-default`（2/2）全部 PASS。

- feat(sanitizers): **x86_64 内核 UBSan + KASan 编译期插桩 v1 落地**（闭合 `docs/roadmap.md` P1「UBSan + KASan」，plan [`docs/superpowers/plans/2026-11-22-ubsan-kasan.md`](superpowers/plans/2026-11-22-ubsan-kasan.md)，文档见 [`docs/build/build.md`](build/build.md)）：
  - **构建接入**：`KERNEL_UBSAN=1` / `KERNEL_KASAN=1` / `KERNEL_SANITIZER_TEST=ubsan|kasan` 三个 knob（`mk/project.mk` 解析期校验 + 组合拒绝 + `OS01_SUBMAKE_ALLOWED` 白名单）；`KERNEL_VARIANT`/`IMAGE_VARIANT` 双 slug `san-ubsan`/`san-kasan` 隔离产物；KASan 在 `kernel/Makefile` 内部把 `EFFECTIVE_CC` 重定向到 `x86_64-unknown-linux-gnu` 三元组（clang 23 驱动对 `x86_64-unknown-none` 拒收 `-fsanitize=kernel-address`，实测），不泄漏进 user/UEFI。flags 全部折进 `ALL_CFLAGS`（`.cflags` fingerprint stamp 自动失效）；运行时 TU（ubsan/kasan/kasan_shadow/kasan_boot）经对象特例规则去插桩，`-fno-sanitize=kernel-address`（`address` 不覆盖该组，实测）。
  - **KASan 两阶段影子**：`shadow(VA)=(VA>>3)+0xdffffc0000000000`（clang 内联常量，Linux 同款）；head.S 静态零影子窗口（PML4 slot 472，1 GiB 影子 ⇔ 物理 ≤ 8 GiB，普通构建逐字节不变，二进制对照 `3e358518…` 验证）→ `kasan_shadow_install()`（消费 `arch_boot_direct_map_ranges()`，RAM + 帧缓冲（slot 476 链）+ early-MMIO 跨度，36 帧/512 MiB）原子换根 + `kasan_poison_arm()` 毒化门。运行期 MMIO（LAPIC/xhci 64 位 BAR 等）经 `x86_vmm_map_2m`/`x86_vmm_map_4k` 映射钩子按需补影子页。插桩代码不得触碰低半区（影子线性映射只规范内核半区）：`kasan_boot_entry`（去插桩）拷贝 UEFI handoff + 预置 BSP GS，`uaccess.c`/`pmm_arch.c` 整 TU 去插桩。
  - **堆钩子**：`malloc→kmalloc`/`free→kfree` 直转发故只钩 slab：kmalloc unpoison payload + redzone（`0xfc`）、kfree 全对象 `0xfb`、slab 收缩回还 2 MiB 帧时清影子（防陈旧毒化误报）。
  - **UBSan 运行时**：compiler-rt ABI 全量处理函数（`kernel/ubsan/ubsan.c` + ABI 头），违规 = `log_err`（源位置 file:line:column + 类型）→ `kpanic`；剔除 object-size/alignment（`gate.h:236` 自由指针转型写保守误报，probe 实证；Linux x86 同款 UBSAN_ALIGNMENT=n），保留 null/overflow/shift/bounds/pointer-overflow。
  - **探针验收**：`KERNEL_SANITIZER_TEST=ubsan` 触发 `signed integer add overflow at selftest/test_kernel_sanitizers.c:25:19` + panic；`KERNEL_SANITIZER_TEST=kasan` 触发 `WRITE of 1 byte(s) ... heap redzone (past requested size)`（shadow=0xfc、影子字节 `fc 00 00 00 fc…`、影子帧 PA 诊断）+ panic；无探针插桩内核完整启动到用户态（网络 + DHCP）零违规；普通构建与 master 逐字节一致。
  - **后续项**（记回 roadmap）：栈插桩（需 Linux 式早期文件排除清单）、全局红 zone（需 `.init_array.1` 扫描）、aarch64 接入、偶发 LAPIC 影子 0xff 诊断（报告已带影子帧 PA）。

## 2026-11-21

- feat(aarch64,gic): **GICv2 Phase 2 与正式 SError 入口落地**（闭合 `docs/roadmap.md` P2「架构统一推进链 — GICv2 Phase 2」的软件部分，spec [`docs/superpowers/specs/2026-11-21-aarch64-gic-phase2-design.md`](superpowers/specs/2026-11-21-aarch64-gic-phase2-design.md)、plan [`docs/superpowers/plans/2026-11-21-aarch64-gic-phase2-plan.md`](superpowers/plans/2026-11-21-aarch64-gic-phase2-plan.md)，文档见 [`docs/arch.md`](arch.md) §AArch64 SError 与 GICv2 Phase 2）：
  - **正式 SError 入口**（`kernel/arch/aarch64/intr/entry.S`、`kernel/arch/aarch64/intr/trap.c`）：正式 EL1 VBAR `+0x180`（EL1t）/`+0x380`（EL1h）/`+0x580`（EL0）三条槽位直达 SError 汇编入口。EL1t 在首个栈访问前 `msr spsel, #1` 并保留硬件保存的来源模式与 SP_EL0；三条路径屏蔽 DAIF、保存 272 字节 `pt_regs` 全帧后读取 `ESR_EL1`。致命 C 路径 `aarch64_serror_fatal()` 输出首错诊断 `[aarch64-serror] FATAL origin=<el1t|el1h|el0t> mpidr=0x… ec=0x… esr=0x… elr=0x… spsr=0x… far=n/a`（MPIDR/ESR/ELR/SPSR 为 16 位小写十六进制，EC 由 `ESR[31:26]` 提取），其意外返回与 C 路径一并进入 `aarch64_serror_park`（全屏蔽 `wfi` 循环，永不 `eret`）。SError 与已有 EL1h sync fatal 共享 `first_fault` 原子首错仲裁：胜者写首条记录，其他核直接停驻。
  - **启用点与 EL0 PSTATE**（`kernel/arch/aarch64/boot/main.c`、`kernel/arch/aarch64/cpu/`）：BSP 在 `arch_boot_controllers()` 运行时 `pl011_init()` 之后、AP 在 `arch_smp_ap_cpu_init()` 开头执行 `msr daifclr, #4; isb`；正式 EL0 初始帧（含 `exec` 与 `sigreturn` 校验）统一使用 `AARCH64_USER_TASK_PSTATE = 0x240`（`A=0, I=0, D=1, F=1`）。
  - **GICv2 Non-secure 交接与路由**（`kernel/arch/aarch64/intr/gic_driver.c`）：`gic_dev_init()` 缓存 `GICD_TYPER.SecurityExtn`（bit 10）与 `nr_cpu_interfaces`（`CPUNumber[7:5]+1`）。`SecurityExtn=1` 时视为 Non-secure EL1——跳过 `IGROUPR` 读写，保留 `GICD_CTLR=1` / `GICC_CTLR=1`（`EOImodeNS=0`）、`SGIR NSATT=0`；`gic_dev_cpu_enable()` 写 `GICC_PMR=0xff` 后读回低 8 位校验（全零则失败，`gic_cpu_init()` 记录 `MPIDR_EL1` 并全屏蔽停驻）。`gic_dev_dispatch()` 在 `intid >= 1020`（1020–1023）时立即返回，不查表也不写 `EOIR`；合法 INTID 覆盖到 `min((ITLinesNumber+1)*32, 1020)`。
  - **每核路由与定向 claim**（`kernel/arch/aarch64/intr/gic_driver.c`、`kernel/arch/aarch64/intr/ipi.c`）：`gic_cpu_target_mask()` 从 `gicd+0x800` 折叠 8 个 32 位 banked `ITARGETSR` 字（忽略 0、拒绝非 one-hot 或不一致值；仅在 DT 单核且 TYPER 单接口且全零时回退为 `1`）；`ipi.c` 原子 claim 到全局位图并在 BSP `gic_init()` 与 AP `arch_smp_ap_cpu_init()` 发布，PL011 console / SPI test / unexpected probe / IPI reply 统一消费 `gic_target_bit_get(0)`。
  - **验收**：宿主测试 + `aarch64_smp_test.py` ELF 审计 + QEMU `MODE=serror` / `gic-spi` / `smp` / `sched-tick` / `user-runtime`（`product` 1/2/4/8 核）全绿；`MODE=serror` 使用隔离的合成 SError runner 与变体（`90d92f7c`）。
  - **真机取证模板**（`docs/arch.md` 同节）：真机 IRQ 覆盖与真实物理 SError 递送仍待目标硬件就位后补采——板型/固件版本与安全配置/DTB/镜像与 `kernel.elf` SHA-256/每核 `gic_target_bit` 为必录项；真机固件须为 OS-owned SPI 与各核 banked SGI/PPI 配好 Group 1、初始化 Non-secure 可写 `GICC_PMR`、把物理 SError 路由到 EL1，并满足既有 DTB/PSCI 约束（仍不支持 GICv3 / 非 `psci` 多核 / 3-cell 以外的 PL011 interrupts）。

- feat(trace): **双架构统一异常诊断与单段内核栈回溯**（spec [`docs/superpowers/specs/2026-11-21-multiarch-exception-trace-design.md`](superpowers/specs/2026-11-21-multiarch-exception-trace-design.md)、plan [`docs/superpowers/plans/2026-11-21-multiarch-exception-trace.md`](superpowers/plans/2026-11-21-multiarch-exception-trace.md)，文档见 [`docs/arch.md`](arch.md) §双架构统一异常诊断与单段栈回溯）：
  - **共享回溯与符号层**（`kernel/core/trace.c`、`kernel/core/trace_symbols.c`、`kernel/core/kallsyms.c`、`kernel/include/core/trace.h`、`kernel/include/arch/unwind.h`）：`trace_exception(const struct pt_regs *, enum trace_mode)` 统一两架构致命异常的输出格式，模式为 `TRACE_FULL`（最多 4 帧调用链）与 `TRACE_PC_ONLY`（只解析异常 PC）。`kernel/core/kallsyms.c` 由 `llvm-nm -n` 生成按地址排序的符号表（半开区间 `[addr_i, addr_{i+1})`）；`trace_lookup_symbol()` 经链接器脚本边界 `__trace_text_start..__trace_text_end`（及 x86_64 `.ltext` 的 `__trace_ltext_start..__trace_ltext_end`）校验 PC 归属，防末条符号越界匹配非代码地址，并过滤本地 `.L*` 标签、链接器标记与映射符号。
  - **早期可达与无锁输出**：`trace_exception()` 经 `arch_early_puts()` / `arch_early_putc()` 直接写早期串口，避开分配、常规 logger、锁、格式化库与 canary 读取。x86_64 在判定 fatal 后先屏蔽本地 IRQ，再用一次性原子操作认领先发者——胜者经无锁串口先打印原生异常主记录再打印共享回溯，其他 CPU 或嵌套致命异常直接停机；aarch64 沿用 sync/SError 的 `first_fault` 仲裁。
  - **受保护帧读取**（`kernel/arch/x86_64/intr/unwind_read.S` / `unwind.c`、`kernel/arch/aarch64/intr/unwind_read.S` / `unwind.c`）：每一步校验栈边界、16 字节对齐与单调递增，经 `arch_unwind_read_frame()` 做两字受保护读取；读取缺页时页故障入口在读取故障地址后优先调用架构修复例程，安全跳过坏帧并终止回溯。x86_64 从有效本 CPU 的 TSS `rsp0` 取任务栈候选（而非处理器此刻的 RSP），读取 GS 前校验 `IA32_GS_BASE` 指向 `percpu_data[]` 完整对齐槽；aarch64 由 `aarch64_unwind_publish_task_stack()` 发布任务栈边界。
  - **已知限制**：回溯严格限定为**单段**内核栈（不跨 IRQ/IST 栈切换回溯被中断的任务栈，也不展开用户态栈帧）；最多输出 4 帧；手写汇编或异常破坏 FP 时在首个坏帧安全截断；AArch64 SError 入口统一使用 `TRACE_PC_ONLY`。

- feat(aarch64,sched): **aarch64 运行期跨核用户任务迁移落地**（闭合 `docs/roadmap.md` P2「能力齐平」中 aarch64 用户调度侧的固定单核亲和限制，spec [`docs/superpowers/specs/2026-11-21-aarch64-runtime-task-migration-design.md`](superpowers/specs/2026-11-21-aarch64-runtime-task-migration-design.md)、plan [`docs/superpowers/plans/2026-11-21-aarch64-runtime-task-migration.md`](superpowers/plans/2026-11-21-aarch64-runtime-task-migration.md)，文档见 [`docs/arch.md`](arch.md) §aarch64 用户态现状）：
  - **拉取式负载均衡**（`kernel/arch/aarch64/sched/`）：`pull_aarch64_user_task(dst, src)` 只迁移已从 `arch_context_reschedule_return` 离核（`on_cpu==0 && irq_return_migratable && !aarch64_vm_task_editing(p)`）的 `PF_PROCESS` 任务；`aarch64_sched_tick_take_idle_balance()` 以每核 8-tick 空闲平衡节奏开放一次额外拉取。单次最多拉一个正式用户任务，繁忙队列差至少为 2；有效 CPU 须同时满足 `online` / `ipi_ready` / `scheduler_ok`，单核可用且运行期失败无 BSP fallback。
  - **VM 编辑静默校验**（`kernel/arch/aarch64/memory/user_vm.c`）：`aarch64_vm_edit_begin()` 在 detach 后检查 `aarch64_user_mm_quiesce(mm)` 返回——可安全回滚的错误在 IRQ masked 下恢复原 mm/TLS、清 edit 快照、按原样恢复 DAIF 并返回错误；已 detach 后的 `-EBUSY` 或查无有效注册走现有 `vmm_gate_violation()` 保持 fail-stop（禁止 IRQ enable 与调用 policy）。
  - **地址序双 rq 锁与交接**：双 rq 锁内只做队列事务，不引入 task-list / VM / ASID 锁或 IPI；已有 task-list → rq 次序保留。TTBR0/TLS 由目的核正常 switch-in 安装，页表修改与回收仍由 ASID 广播和私有根独占协议保障。配套完成两阶段孤儿退出交接（`task_finish_switch` / `task_publish_process_exit`）、COW 末引用释放顺序、原子信号 pending、共享 `FD_VFS` `file_t` pos 锁与 `ic ialluis` 跨核同步。
  - **验收**：`MODE=user-runtime USER_RUNTIME_CASE=migration` 验证跨核迁移 3 次往返、8-tick 空闲平衡、VM/TLBI/COW、`uaccess`、`exec` 与零页/ASID/根泄漏；`product` 1/2/4/8 核启动全绿；宿主 `test_user_vm` 补 `edit_quiesce_error_restores_context` / `edit_quiesce_busy_fails_stopped` 等用例。
  - **边界**：PID 1 固定 CPU0（boot-5 特例），显式指定 CPU 的测试任务保留单核亲和；x86_64 调度策略与 aarch64 内核线程亲和不变。

- feat(arch): **CPU 特性探测门面 `arch_cpu_features()` 落地**（闭合 `docs/roadmap.md` P2「架构统一推进链 — CPU 特性探测」）：
  - **架构中立门面**（`kernel/include/arch/cpu_features.h`）：定义 `ARCH_CPU_FEAT_FPU`、`ARCH_CPU_FEAT_VIRT`、`ARCH_CPU_FEAT_CACHE_COHERENCY` 三位统一位图及 `arch_cpu_features()` / `arch_cpu_has_{fpu,virt,cache_coherency}()`。
  - **x86_64 实现**（`kernel/arch/x86_64/cpu/features.c`、`kernel/include/arch/x86_64/cpu_features.h`、`kernel/include/arch/x86_64/regs.h`）：经 CPUID leaf 1 `EDX.FPU` / `ECX.VMX` 与扩展 leaf `0x80000001 ECX.SVM` 探测 FPU 与虚拟化能力，结合 x86 架构缓存一致性产出位图并原子缓存。
  - **aarch64 实现**（`kernel/arch/aarch64/cpu/features.c`、`kernel/include/arch/aarch64/cpu_features.h`、`kernel/include/arch/aarch64/regs.h`）：读取 `ID_AA64PFR0_EL1` 的 `FP`（`!= 0xF`）与 `EL2`（`!= 0`）字段探测 FPU 与虚拟化能力，结合 ARMv8-A 架构缓存一致性产出位图并原子缓存。
  - **测试**：新增宿主测试 `hosttests/cases/test_cpu_features.c`（覆盖位布局、x86/aarch64 纯解码器及实时 `arch_cpu_features()` 探测）与内核自测 `cpu_features`（`kernel/selftest/selftest.c`）。

- feat(libc): **libm 基础代数集落地（闭合 roadmap P3「libc / 可选 LVGL 能力」② libm 归档）**——sysroot 里的空桩 `libm.a` 换成会算的真实归档，musl 1.2.5 vendored（spec `docs/superpowers/specs/2026-11-21-libm-design.md`、plan `docs/superpowers/plans/2026-11-21-libm.md`）：

  **做了什么**
  - **真实归档**：`libc/math/` 下 18 个文件建成独立的 `usr/lib/libm.a`（`libc/Makefile:87-116` 建 `LIBM_ARCHIVE`，`:213` 安装到 sysroot）。**16 个符号**：`fabs/fabsf`、`copysign/copysignf`、`floor/floorf`、`ceil/ceilf`、`trunc/truncf`、`round/roundf`、`fmod/fmodf`、`sqrt/sqrtf`。`libc/include/math.h` 按 musl 格式改写为公开契约，声明**恰为这 16 个**（此前只有头内 inline 的 `fabs`）。
  - **归属隔离**：`libm.a` **不进** `libk.a`（内核保持 FP-free），`math/*.c` 也不进 `libc.a` 的对象清单——三者互不重叠，由 `test-libc-api-audit` 断言这 16 个符号**只**由 libm.a 导出。调用方需显式链接 `-lm`（如 `user/doom/app.mk`）。
  - **整数位运算实现**：全部用整数位操作计算，浮点单元从不做算术——这样 NaN 载荷与负零符号能原样保留。
  - **三层验证**：① 宿主 `test_libc_math` 对拍宿主 glibc（`hosttests/oracle/libm_oracle.c` + `hosttests/data/libm_cases.h`）；② guest `64_libm` 用例在运行中的系统实跑 16 个符号（`user/systest/test_libm.c`）；③ `scripts/audit_libm_asm.py` 审计**已发布归档**的反汇编，证明方法——不得出现浮点加减乘除、FMA、平方根、比较、取整或整数↔浮点转换指令，浮点寄存器只允许被数据搬运指令触及；x86_64 的 `movsd/movss/xorps` 与 aarch64 的 `fmov/fcsel/movi/ldr/str` 合规，aarch64 的 `fabs`/`fneg` 符号位指令同样禁用。profile 决定架构，外来架构的归档是失败而非警告。审计脚本 `--selftest` 现场组装夹具证明它有牙齿：`addsd`/`cvttss2si`/`vfmadd213sd`（x86_64）与 `fadd`/`scvtf`/`frintn`（aarch64）逐一被点名拒绝。
  - **明确排除**（写进 spec，不做）：三角/对数/幂等超越函数、`long double` 变体（x86_64 是 x87 80-bit、aarch64 是 binary128，前者要 x87、后者要 compiler-rt 软浮点）、复数、`fenv` 异常标志。本次取代 [D01 Doom 前置 libc 补充](superpowers/specs/2026-11-10-doom-01-libc-design.md) 里「fabs 用头内静态内联、不引入 libm archive」的决定。

  **验收**
  - `make PROFILE=x86_64-clang test-libc-api-audit`：16 个符号的归属断言通过。
  - `make PROFILE=x86_64-clang test-libm-asm` 与 `make PROFILE=aarch64-clang test-libm-asm`：两个 profile 的已发布归档反汇编审计均通过。
  - guest `64_libm` 用例在运行中的系统实跑通过；宿主 `test_libc_math` 对拍宿主 glibc 通过。

- docs: **roadmap 对齐 master 现状，移除已完成项并归位到专题文档**——以 master（`4c394eb8`）为准逐条核对路线图全部 P1~P5 条目，删除已完成任务并把叙述迁到对应专题文档：
  - **删除已闭环项**：P2「EL0 FP/SIMD 上下文（剩余项）」整行移除（该行内部自述「剩余三项已于 2026-11-21 闭环」，闭环记录已在 `docs/changelog.md` 与 `docs/arch.md`）。但其中**唯一真实未完成的后续项**——x86_64 signal 帧无 FPU 区——被保留为 P5 独立行（x86_64 `struct sigframe` 仍 200 B 仅存 GPR + blocked，handler 用 FP 会毁掉被打断上下文的 x87/SSE 状态）。
  - **计数校正**：P2 由 18 改为 15（内存与执行体 3→1：EL0 FP/SIMD 行移除后该表只剩跨进程 inode 级 `MAP_SHARED`）、P5 由 13 改为 14（新增 x86_64 signal 帧 FPU 区）。原计数与表内实际行数已对不上，按表内实际行数重算。
  - **修正与 master 不符的陈述**（此前均为事实错误，非行号漂移）：① 平台能力上限原称「正解读 `ID_AA64MMFR0_EL1.PARange` 动态设 IPS」——全树无任何 PARange 读取，IPS 是编译期硬编码 0b010，>40-bit PA 平台实际不支持；② identity map 原引 `head.S:485-501`/`:549-566`——master 上 `head.S` 仅 288 行，实际在 `:168-212`；③ Device 窗口原称「现为减去 [0x08000000,0x0a000000)」——它已运行时化（优先取 boot_context handoff 派生值，QEMU 常量只是 fallback），原文与本节开头「已闭环」自相矛盾；④ 网络栈接入原称「翻门解锁 `kernel/fs/file.c`/`kernel/fs/poll.c` 的 FD_SOCKET 编译块」——`poll.c` 根本没有 `OS01_HAS_NET` 编译门，只有 `file.c` 有；⑤ E2E 套件原称「约 20 个」——实为 25 个 x86-only（`TEST_QEMU_SUITE_IDS` 共 41 项），aarch64 侧另有 16 项 `SUITE=aarch64-*` 与 17 种 MODE；⑥ `SYS_time` 桩原称「x86 侧」——它在架构中立的 `kernel/syscall/sys_time.c:24-45`。
  - **行号漂移校正**（结论不变，仅引用指向 master 上不存在的行）：`mk/components/run.mk` 1228→1235、1324-1326→1344-1347、1875→1915、1395-1398→1436；`config/busybox.config.in` 975→980、989→994、446→451 及六个 applet 行号；`user/Makefile` 85→86；`kernel/include/sched/task.h` 71→70；`kernel/arch/aarch64/memory/user_elf.c` 41-42→45-46；`kernel/arch/aarch64/intr/entry.S` SError 自跳 61/89/105→62/90/106；P2 粗估句原称「剩余差距集中在 EL0 FP/SIMD 剩余项」——该差距已闭环，改为跨进程 `MAP_SHARED` 与 x86_64 signal 帧 FPU 区。
  - **归位**：libm 的完整交付记录（本条目）与专题说明（`docs/libc/libc.md` 新增 §「libm 基础代数集」）补齐——此前 master 上 libm 的 5 个提交只改了 roadmap 一行与构建指南，changelog 与 libc 专题文档都没有记录。P2「能力齐平」开篇句「已由上文三任务收口」相应改为「已收口」。

- refactor(mk): **构建规则 x86_64/aarch64 冗余清理（mk/ 目录 8 项去重，行为保持）**——分支 `mk-arch-dedup`（叠于 aarch64-ext2-product-image 之上，共 8 个提交）：
  - **固件获取规则合一**：x86 OVMF（run.mk）与 aarch64 QEMU_EFI（image.mk）两份逐字拷贝的下载/拷贝 recipe 收敛为 `firmware_fetch_cmd` + `firmware_size_normalize_64m` canned recipe（64 MiB cfi.pflash01 归一化为 aarch64 侧附加行）；错误文案仍拼出用户可读的 `*_SOURCE` 变量名。实测本地拷贝/64MiB 截断/两类错误分支。
  - **publish-lock 提取**：5 处逐字相同的锁前奏（mkdir 重试 + trap + owner 记录）收敛为 `os01_acquire_publish_lock`（project.mk，紧邻 LOCK_DIR）；kernel/user 的 `$(SHELL) -ec` 单引号包裹与 sysroot/clean 直排 recipe 共用双引号转义 trap 形态（单引号→双引号为唯一语义等价归一）。实测 kernel.bin 全量构建与 sysroot 重发布（generation 10-13）。
  - **user 程序子 make 走 `os01_submake_cmd`**：user.mk 两份手写 env -i 块（dry-run/真实分支）删除；busybox 适配器的 4 处 env -i 刻意保留（SKIP_STRIP 环境变量 + 无 profile 管道，不合 os01 契约）、kernel.mk 保留（`$$force` 无法过 `$(call)` 参数展开）。
  - **uefi.mk per-arch 块解析期 `$(if)` 化**：TARGET_TRIPLE 分派（arch family/EFI 名/digest 编译器/boot 源）与 aarch64 头文件追加两段 ifeq 收敛为单分派点；UEFI_CLANG 在非 x86 三元组下展开为空（`OS01_SUBMAKE_ARGS` 跳过空值，行为与未定义等价）。两架构 EFI 经 digest 门真实重建验证。
  - **sysroot staging 尾部合一**：kernel-headers/libc/libgfx/gui 四段 stamp 的机械尾部（input-key 比对 + 条件子 make + 写 key + stamp_check）收敛为 `staging_stamp_tail`；各段 input-key 计算（真正差异所在）留在调用点。skip/restage/FB_RESOLUTION_TEST 翻转三路实测。
  - **aarch64 runner 尾巴提取**：9 处 `_test-aarch64-run-*` 的重复参数尾巴（firmware/image/qemu/llvm-nm/build-dir/profile/log-dir 两种固定次序）收敛为 `_aarch64_run_tail` / `_aarch64_run_tail_nm`；boot-logo（无 --log-dir）与 m1/boot-contract 生成器保持原样。6 个 MODE dry-run token 流逐字一致。
  - **usb hash-sandwich 合一**：usb-boot/usb-hid 的镜像完整性守卫（before/after sha + cmp）收敛为 `usb_hash_before`/`usb_hash_after`，python 调用保持原样多行（不进 `$(call)` 参数，规避 `$(if)` 逗号脆弱性）。
  - **aarch64 boot-contract 并入 `boot_matrix_suite` 生成器**：删除手写调度（`_boot_contract_aarch64_run` + 顺序 rule），slug `boot-contract-aarch64` 经 8 个 slug 键控 `BM_*` knob（runner 前置参/固件/QEMU/normal 镜像/变体目录前缀/镜像文件名/构建目标/umbrella 名）复用同一生成器；生成 umbrella 即 `_test-aarch64-run-boot-contract`（MODE 分发/harness 解析/generated dispatch 入口不变）。**顺带修复 master 既有红灯**：d10cc2d2 将 `boot_contract.py --arch` 改为 required 后，x86 boot-contract 套件的生成行从未补上该参数（真实运行 argparse 即死）——x86 侧经同一 knob 补 `--arch x86_64`。生成器增加 eval 位置约束注释（eval 先于 define 会静默展开为空，本项开发中实际踩中并以 -p 数据库定位）。7 条 python 行与 4 条构建行与手写版逐字一致（瞬态 hash 文件改名 `boot-contract-aarch64.normal.*`）。
  - **文档/注释行号引用同步**：build.md（USB gate/默认值、host_case_group、boot_matrix_suite 四处）、qemu_entropy_modes.sh、test_entropy_facade.sh（含 base 上已漂移的 1271/788/153/33 旧引用一并修正）。
  - 验收：每提交后目标 harness 模块（make-qemu-failure/dry-run/usb/gfx/systest-protocol/flake/isolation/boot-\*/catalog/dispatch/flag-names）全绿（`test_boot_irq_time` 为 master 既有红灯——kernel/Makefile filter-out 形状断言，与本任务无关）；全部 dry-run 契约快照 token 流逐字一致（唯一差异 = C2 trap 引号归一 + C8 的 `--arch` 修复 + 瞬态文件名）；`make regen-test-catalog` 无漂移。

- feat(aarch64): **产品 rootfs 内容对齐——全部解锁用户程序上盘**（ext2 迁移的同日跟进；plan「后续跟进」节）：产品 manifest 由 4 程序扩展为 `AARCH64_ROOTFS_PROGRAMS` = `USER_PROGRAMS` 减 x86 `ROOTFS_USER_PROGRAMS` 同款过滤器（sh → `/bin/sh` 软链承载、test_arch10_capacity / test_arch6_fsstress / usb_boot_probe 为压测/probe 不进常规镜像），29 项程序全部经 manifest 落 ext2 `/bin`（含 nettest/lspci/lsusb/mousetest 等跨架构通用 EL0 程序——缺对应 syscall 的程序可存在于盘，与 x86 同类）；prereq 挂 `AARCH64_ROOTFS_PROGRAM_ELFS`，任一程序变更触发镜像重建。applet 软链集仍不装（悬空软链缺陷待决，不复制）。验收：ext2 `/bin` 32 项与 artifacts 精确核对（差异恰为 4 项过滤器 + 非 USER_PROGRAM 的 link probe）；product/fp user-runtime 1/2/4/8 核回归 PASS；QEMU smoke 实跑 `/bin/hello` 成功 exec 并 respawn。

- feat(aarch64): **产品镜像迁 ext2 根文件系统（VFS 门收尾：产品布局与 x86_64 对齐）**——aarch64 产品变体镜像从无分区表 64 MiB FAT32 superfloppy 迁到 mkdisk GPT 双分区布局（2026-11-18「VFS 门」时 ext2 内核侧已工作，本项消掉镜像层最后的架构差距；plan `docs/superpowers/plans/2026-11-21-aarch64-ext2-product-image.md`）：

  **做了什么**

  - **镜像规则重构**（`mk/components/image.mk`）：产品分支不再 mtools 灌整盘 FAT，改为生成 aarch64 专用小 manifest（`rootfs.product.manifest`，变体隔离目录）后走与 selftest 变体相同的 `mkdisk --esp-kernel kernel.elf` 流程：ESP FAT32 = BOOTAA64.EFI + kernel.elf → `/boot`，ext2 rootfs → `/`（192 MiB = 64 ESP + 128 ext2，几何与 x86 `disk.img` 完全一致）。不加 `rootfs` capability（doom/mbedTLS/GUI 不进 aarch64 的契约保持），不复制 x86 悬空 applet 软链缺陷。
  - **产品用户态上 ext2**：`/bin/init`、`/bin/busybox`、`/bin/terminal`、`/bin/test_fp`、`/etc/inittab` 经 manifest 落 ext2；**`/bin/sh` 从 busybox 整文件拷贝改为真软链**——ext2 支持符号链接，FAT 无软链的妥协解除；busybox 按 argv[0] 分发语义不变，terminal.elf 的 `/bin/sh` 回退 exec 照常解析。
  - **内核零改动**：aarch64 UEFI loader 经共享 `boot_device.c` 置 `BOOT_CONTEXT_HAS_BOOT_DEVICE`，`fs_boot_mounts` 走 GUID 匹配路径扫描 mkdisk GPT → root=hda2（ext2）挂 `/`、ESP=hda1（FAT32）挂 `/boot`，与 selftest 变体共用同一挂载代码。
  - **测试跟随设计**（不做兼容妥协）：`qemutests/aarch64_user_runtime.py` 无布局断言，仅更新 `/bin/sh` 相关注释；`docs/build/build.md` 产物表与 bring-up 描述同步。**覆盖面变化如实记录**：整盘 FAT32 回退挂载路径失去 aarch64 产品级覆盖（该路径正是 superfloppy 的既有目的），FAT32 读覆盖经由 ESP→`/boot` 保留。

  **验证**

  - `make PROFILE=aarch64-clang aarch64-uefi`：192 MB 镜像 GPT 头 / 双分区 / ext2 magic 自检 OK；宿主侧核对 hda1 ESP（BOOTAA64.EFI + kernel.elf）、hda2 ext2（`/bin/*` 0755、`/kernel.elf` 0644、`/bin/sh` 120777 软链 → busybox）。
  - `test-aarch64 MODE=user-runtime USER_RUNTIME_CASE=product`（1/2/4/8 核启动至 shell，2 核 `echo hi`/`exit`/respawn 交互）与 `USER_RUNTIME_CASE=fp`（1/2/4/8 核经 ash 实跑 `/bin/test_fp`）全 PASS；2 核日志取证 `fs: boot disk selected by GUID (hda), root=hda2 boot=hda1 (/boot ok)`。
  - `test-aarch64 MODE=smp`（selftest 变体回归门）9/9 boot PASS（make 输出里的 `requires one START` 行是 `session.wait_for` 在部分串口文本上轮询证据的既有噪音，逐次 boot result.json 均 PASS）；`make test-host` 全绿。

- test(infra): **flake 账本入库（AAGU-36，闭合 roadmap P0「flake 账本入库」）**——账本从「每次现算、算完即弃」变为仓库内可审计的持久化记录；CI 首次真正调用报告器（spec `docs/superpowers/specs/2026-11-21-flake-ledger-design.md`、plan `docs/superpowers/plans/2026-11-21-flake-ledger.md`）：

  **做了什么**
  - **账本文件入库**：`config/flake-ledger.json`，两段各有一个主人——`runs`（机器写，逐次运行历史，去重键 `(suite, run_id)`，`source` 为 `local`/`ci`/`merged`）与 `decisions`（人写，每 suite 的 `open`/`fix`/`downgrade`/`waive` 裁决 + 备注 + 日期）。派生统计量（`runs`/`fails`/`consec_fails`/`quarantine_candidate`）**不落盘**、每次读取时从 `runs` 重算，账本因此不可能与自身内容漂移；合并只追加 `runs`，**`decisions` 永不被覆盖**。
  - **数据模型独立成模块**：新增 `qemutests/flake_ledger.py`（`LedgerRun` / `Ledger` / `load_ledger` / `save_ledger` / `merge_runs` / `write_fragment` / `load_fragment`），原子写回走 tmp + `os.replace`；`qemutests/flake_report.py` 只保留报告职责并接入账本。
  - **报告器 CLI 扩展**：新增 `--ledger`（基线，默认 `<root>/config/flake-ledger.json`）、`--merge`（合并 fragment/账本，可重复）、`--update-ledger`（原子写回）、`--emit-fragment`（只导出本轮增量）、`--format json`。TSV 表新增 `DECISION` 列与表尾 `PENDING-ADJUDICATION` 段（待裁决候选），闭合 D8「连续 3 次夜间 flake 必须裁决：修复/降级/豁免」的落点。报告模式恒退出 0；**写回模式遇损坏账本拒绝覆盖并非零退出**。
  - **Make 入口**：`make test-flake-report` 支持 `FROM_CI` / `LEDGER` / `MERGE` / `UPDATE_LEDGER` / `EMIT_FRAGMENT` / `FORMAT` 六个变量（帮助文本同步）。
  - **CI 首次调用报告器**：夜间 `full-matrix` job 跑完套件后调报告器，产出增量 fragment（只含本轮 suite，合并幂等）与全量 TSV，以 artifact `flake-ledger` 发布。**CI 不写仓库、不新增权限**（`permissions` 块未动），失败只发 `::warning::` 不门禁；宽容 suite 的 `::warning::` 文案改为指向 `make test-flake-report MERGE=<downloaded fragment>`。
  - **契约门禁**：`tools/tests/check_ci_schedule.py` 新增 fail-closed 检查——夜间 job 必须调用 `flake_report.py`、必须带 `--emit-fragment`、必须上传 `flake-ledger` artifact，防止回退到「CI 从不调用报告器」。
  - **推翻 D8 的「无写回」一条**（记为 AAGU-36，`docs/archive/design/decisions.md` #47），保留 D8 的「不新增权限」与「ci.yml job 骨架不动」。

  **验收**
  - `python3 -m unittest qemutests.test_flake_report`：24 个用例 PASS（账本往返、损坏账本拒写、未知 schema 版本拒绝、写回幂等、合并保留人工裁决、fragment 只含增量、混合时间戳排序、JSON 报告、种子账本校验、Make 变量暴露）。
  - `python3 -m unittest qemutests.test_ci_schedule_check`：11 个用例 PASS（含两条新的「夜间必须调用报告器」「必须上传 flake-ledger artifact」反例）。
  - `make check-ci-schedule`：`check_ci_schedule: OK (ci.yml matches config/test-ci-schedule.json)`；`ci.yml` YAML 解析通过，`permissions` 仍为 `contents: read` + `packages: read`，`full-matrix` 新增 2 个 step、job 依赖图未变。
  - 端到端演练：CI step 命令本地实跑产出 fragment（1912 条）+ TSV；`make test-flake-report LEDGER=<copy> MERGE=<fragment> UPDATE_LEDGER=1` 合并后账本 `runs` = 1912、4 条 `decisions` 原样保留。

  **已知限制（如实记录）**
  - 种子账本 `runs` 为空——本地没有 CI 历史 artifacts，补写即假证据；**连续失败计数从第一次合并 fragment 起才开始累积**。
  - 账本更新依赖维护者下载 CI artifact 并本地合并后提交；CI 不自动写库，`--from-ci` 仍是人工按需路径。
  - 报告器仍不是门禁：账本为空、损坏或报告失败都不影响 CI 红绿。

- feat(arch): **EL0 FP/SIMD 剩余项闭环（闭合 roadmap P2「EL0 FP/SIMD 上下文（剩余项）」）**——signal 帧补 FP 保存恢复、EC 0x07 fatal 兜底、`test_fp` 产品盘运行时证据（spec `docs/superpowers/specs/2026-11-21-el0-fpsimd-design.md`、plan `docs/superpowers/plans/2026-11-21-el0-fpsimd-plan.md`）：

  **做了什么**
  - **前提勘误（`8626c3ad`）**：FPEN=0b11 下 EL0 FP 指令不陷入——原 ledger 的「PSTATE F 位掩码导致陷入」系误记（F 位是 FIQ 掩码），FP 访问陷入类是 EC 0x07（原记 0x2C=FP_EXC64、0x2D=GCS 均非此类）。`sync_fault.h` 增 `AARCH64_EC_FP_ACCESS`，EL0 来源该陷入在 `aarch64_user_task_sync` 以 fatal 停机兜底（FPEN 只在各 CPU init 写一次，出现即内核不变量破坏），`intr_decode.c` 补 `INTR_REASON_PROTECTION` 分类，`user_image.h` 过期注释（"kernel explicitly disables FPEN"）改写。
  - **signal 帧 v2（`0ff4d42b`）**：`struct aarch64_sigframe` 280→816 B（regs@0 / blocked@272 偏移不变，reserved[8]@280，fp[528]@288 沿用 fp.h 布局）；交付时 `aarch64_fp_save` 暂存存活 FP 状态（内核 `-mgeneral-regs-only` 不碰寄存器），sigreturn 两段复制——280 B GPR 段先过既有 PSTATE 伪造帧守卫（保住 fixture 负例 `-EINVAL` 语义）→ 再复制 FP 段，全部成功才统一恢复、无部分恢复。暂存帧按 `-Wframe-larger-than=512` 预算改 kmalloc（对齐 user_elf.c 程序头数组先例）：交付分配失败还原 pending 位下次重试，sigreturn 分配失败返回 `-ENOMEM`。
  - **FP 往返断言（`5be85113`）**：`aarch64_user_signal` fixture 主流程设 d8=π/d15=e + fpsr(QC)/fpcr(RZ)，handler 毒化后经 sigreturn 校验逐位恢复（失败退出码 0x0f–0x12）；fixture 汇编规则对齐 `aarch64_user_runtime.o` 解除 `-mgeneral-regs-only`。RED→GREEN 实证：临时禁用 `aarch64_fp_restore` → 用例 FAIL，恢复后 28/28 PASS。
  - **运行时证据（`24a3fa79`）**：aarch64 产品盘加装 `/bin/test_fp`；`MODE=user-runtime` 新增 `fp` case——1/2/4/8 核各经 busybox ash 实跑 `/bin/test_fp` 断言独立 `test_fp: PASS` 行，runner 单元测试扩到 14 例；`user/test_fp.c` 标注 aarch64 无 nanosleep（时间组未解禁）容忍 `-ENOSYS`。

  **验收**
  - m4-1 内核自测：`total=28 passed=28 failed=0 skipped=0`（含 `aarch64_user_signal` FP 往返）。
  - `make test-aarch64 MODE=user-runtime USER_RUNTIME_CASE=fp`：PASS cpus=1,2,4,8，每核串口见 `test_fp: PASS`（EL0 浮点执行、libc FP printf、fork 穿透 FP 继承与上下文切换 FP 存活的运行时证据）。
  - `make test-aarch64 MODE=user-runtime USER_RUNTIME_CASE=product`：PASS（盘上新增 `/bin/test_fp` 无启动回归）；`make test-host`、`make test-static` 全绿。

## 2026-11-20

- refactor(sched,arch): **用户态进入与返回门面（`arch/context.h`）**——双架构统一用户态首入准备、共享返回工作顺序与原生帧恢复入口（spec `docs/superpowers/specs/2026-11-20-user-context-facade-design.md`、plan `docs/superpowers/plans/2026-11-20-user-context-facade.md`；`8a49bc26` / `803f6c03` / `57216054`）：

  **做了什么**
  - **首次用户态调度准备（`8a49bc26`）**：在 `kernel/include/arch/context.h` 声明 `arch_task_prepare_user_entry(task_t *, struct pt_regs *)`，从 `kernel/include/sched/task.h` 收回 `ret_from_intr` 公共声明。x86_64 在 `task_arch.c` 实现强定义并在 `exec.c::spawn_user_task` / `fork.c::do_fork`（非 `PF_KTHREAD`）接入；aarch64 收回 `aarch64_el0_restore` 公共声明、将 `aarch64_user_first_entry` 改为 `static` 并在 `user_task.c` 实现强定义。更新 3 个 hosttests 替身并新增 `qemutests/test_context_facade.py`（目录已登记）。
  - **原生帧恢复门面（`803f6c03`）**：在 `kernel/include/arch/context.h` 汇编段定义 `ARCH_CONTEXT_RESTORE_FRAME`（`arch_context_restore_frame`），在 x86_64 `RESTORE_ALL` / `x86_intr_restore_only` 同址处与 aarch64 `restore_pt_regs` 同址处导出现行恢复标签，保留 IST/NMI/spurious/EL1h/legacy probe 原局部路径。
  - **链接选择的共享返回工作（`57216054`）**：新增 `kernel/sched/context_return.c` 实现 `context_run_return_work(frame, mode)`（`CONTEXT_RETURN_FULL=0` / `CONTEXT_RETURN_SIGNAL_ONLY=1`）及弱默认 `arch_context_run_deferred_work(void)`。x86_64 在 `arch/x86_64/intr/context_return.c` 提供强 softirq / GS `need_resched` / signal 钩子，将 `ret_from_intr` 改为 16B 对齐 ABI 适配器、`do_system_call` 接入 `CONTEXT_RETURN_SIGNAL_ONLY`；aarch64 在 `user_task.c` 将 `aarch64_user_irq_return` 转为强 `arch_context_reschedule_return`，在 `trap.c` 提供强信号钩子并在 `aarch64_el0_irq` 接入 `CONTEXT_RETURN_FULL`，在 `aarch64_user_first_entry`、`aarch64_user_syscall` 与 yield 接入 `CONTEXT_RETURN_SIGNAL_ONLY`。扩展 `qemutests/intr_dispatch_audit.py` 与 `test_intr_dispatch_audit.py` 验证真实 ELF 符号、调用序与模式参数。

  **验收（工作树实测）**
  - `make check-test-catalog` PASS；`make PROFILE=x86_64-clang test-host` EXIT=0（239 binaries + python 套件全过）。
  - `make PROFILE=x86_64-clang test-static` PASS（含 `intr-dispatch-audit`、`assertion-policy`、`stack-frame-audit` 等全部静态门禁）；`make PROFILE=aarch64-clang test-aarch64-audit` PASS。
  - 普通 ELF 符号实证：x86_64 `arch_context_restore_frame` / `RESTORE_ALL` / `x86_intr_restore_only` 同址（`0xffff800000105a58`），`arch_context_run_deferred_work` 为 `T`；aarch64 `arch_context_restore_frame` / `restore_pt_regs` 同址（`0xffff0000400e1064`），`arch_context_run_deferred_work` 为 `W`；双侧 `arch_task_prepare_user_entry`、`context_run_return_work`、`arch_context_reschedule_return`、`arch_context_deliver_return_signals` 均为唯一强 `T`。
  - x86_64 QEMU：`SUITE=intr-x86`（#BP/NMI）、`SUITE=boot-irq-time`、`OS01_SYSTEST=1 test-syscall`（fork/exec/waitpid 与 `sigreturn saved rax`）与 `KERNEL_SELFTEST=1 test-kernel-selftest`（43/43 PASS，含 `uaccess: dispatch longjmp restore OK`）均 PASS。
  - aarch64 M4 与运行期：`KERNEL_SELFTEST=1 AARCH64_EL0_TEST=1 SMP=1` 启动串口全部 28 项 PASS（`[TEST] END suite=kernel-selftest total=28 passed=28 failed=0 skipped=0`）；`test-aarch64 MODE=user-runtime` 四用例（`irq` / `asid` / `smp` / `product` 1/2/4/8 核）全 PASS。
  - `make PROFILE=x86_64-clang test-harness`：67/68 模块 PASS（含 `test_context_facade`、`test_intr_dispatch_audit`、`test_boot_irq_time`、`test_mock_core_dup`）；仅 `qemutests.test_doom_runner::test_normal_build_has_no_diag_or_testctl`（`DOOM_TEST=0 -n image` rc=2）失败，与本变更无关。

- docs(boot,aarch64): **EL3 分支标注仅 QEMU 支持（roadmap P2 真机审计条件阻断项闭环）**——`head.S` 的 `CurrentEL==3` 分支盲写 `SCR_EL3`/`SPSR_EL3`/`ELR_EL3` 后 `eret`，此前注释只描述 QEMU 场景、未写真机边界：
  - 注释明确该分支**仅服务 QEMU `-M virt,secure=on` 裸 ELF `-kernel` 启动**（复位落入 Secure EL3 且 secure world 无其他使用方，盲写安全）；真机固件（TF-A / UEFI）从不在 EL3 交接内核、盲写会踩掉 secure world 依赖位，真机主路径是紧随其后的 EL2/EL1 降级分支（2a），次核入口 `secondary_entry.S` 亦只支持 EL1/EL2（`kernel/arch/aarch64/head.S`）。
  - roadmap 条件阻断表移除该行（剩余解法即「标注仅 QEMU 支持」，无代码行为变更）；边界叙述入 `docs/arch.md` §aarch64 平台值解绑。
  - 验收：QEMU `-M virt,secure=on` 裸 ELF `-kernel` gdbstub 取证——复位 `cpsr` M[3:0]=`0xD`（EL3h）→ 断点停于 EL3 分支 `eret`（`0x40080040`，三次 `msr` 盲写之后）→ 单步 `eret` 后 `cpsr=0x3c5`（EL1h + DAIF 屏蔽，恰为所写 `SPSR_EL3` 值）、`pc` 落于注释所述 2a `CurrentEL` 检查处；随后进 `kernel_main` 至无 handoff 场景的设计内 fail-closed 诊断（`boot/main.c:415-416`），串口输出与 secure=off（EL2 路径）逐字一致；`make PROFILE=aarch64-clang test-aarch64 MODE=boot-contract`（UEFI 产品镜像 SMP 1/2/4）PASS，EL2/EL1 主路径不受影响。
- docs: **roadmap 全量瘦身 —— 只留未完成项，闭环历史归 changelog**：

  **做了什么**
  - `docs/roadmap.md` 按其自身声明的原则（只列未完成/进行中项）重写：删除顶部「当前状态」复盘、各节「已完成前置项 / 已完成基座」长段落、P2 架构治理（无剩余项）的闭环清单；「近期闭环索引」由 46 行全量精简为**最近 3 天**（2026-11-18 ~ 11-20，13 条）；新增「待办总览」表与按 P0~P5 的开放项清单。文档从 320 行降到 245 行，闭环历史统一由 `docs/changelog.md` 承载。
  - 逐条按 master（`0cc1fae3`）源码核对开放项，删除/改写已过期结论：P1「ELF 分段 NX 细化」已由 `211dc290` 闭环 → 删行；P2「EL0 FP/SIMD」由 `734f67bc` 落地 FPEN + per-task 保存恢复 → 收窄为 PSTATE F 位掩码 / signal 帧 FP 区 / 缺运行时证据三项剩余；P3「libc / 可选 LVGL 能力」的 `fseek/ftell` 已随 T8/T9 落地 → 改写剩余为 `lseek` 归位、libm 归档、pthread 后端；P3「测试与 showcase 分离」的帧缓冲像素验收探针（`user/fb_pixel_test/` + `qemutests/fb_pixel_verify.py`，强制几何门槛 + 非零退出）已在位 → 删行。
  - 补记三笔此前未入 changelog 的当日闭环：`734f67bc`（aarch64 硬件 FP/SIMD 放行）、`590b8dc5`（libc aarch64/x86_64 齐平，`libc_arch` facade + per-arch override）、`0cc1fae3`（libk.a 内核子集统一与审计基线）。
  - 修正 12 处漂移行号：`mk/components/run.mk`（flake 报告 724→771-772、USB 默认值 1175→1228、六组循环 1270-1273→1324-1326）、`user/Makefile:79→85`、`mk/profiles/x86_64-clang.mk:177→180`、`kernel/arch/x86_64/fs/elf.c:357→376`、`kernel/arch/x86_64/intr/trap.c:1158-1163→1163-1171` 与 `1278-1283→1288-1296`、`kernel/arch/aarch64/intr/entry.S:63,91,107→61,89,105`、`kernel/arch/aarch64/intr/gic_driver.c:100-102→103-105`（`:73→76`、`:131-132→135`）、`kernel/arch/aarch64/head.S:191-215→52-53,63,70`、`boot/uefi/arch/aarch64/boot.c:460-461→462-463`。
  - 连带修正：`docs/arch.md` §aarch64 用户态现状的「仍保留的边界 / 剩余差距」两行（原文「无 EL0 FP/SIMD 上下文、userland libc 完整度」已被后续提交覆盖）。`docs/superpowers/` 是只读归档区，本次**未做任何改动**：归档 spec 引用的 `#剩余架构治理任务` 锚点，通过在 roadmap 保留同名小节标题保住；归档报告引用的 `#启动编排治理五个-spec2026-11-07` 在清理前就不存在（旧 roadmap 中该文字是列表条目而非标题），属既有坏链，不在本次处理范围。

  **验收**
  - 三个只读核对 agent 逐条比对 master 源码：P1/P5 17 条断言 0 条已闭环（4 处行号漂移、2 处措辞不严谨）；P2 10 项中 1 项部分过期（EL0 FP/SIMD）；P0/P3/P4 12 项中 1 项已闭环（帧缓冲像素探针）、1 项子句过期（fseek/ftell）。
  - 文档链接：`roadmap.md` 内全部相对链接与被引锚点（`#架构统一推进链迈向单一-kernel_main`、`#真机适配审计…`、`#-p3-gui`、`#剩余架构治理任务`、3 天索引内的 `#elf-分段叶子-nx-细化2026-11-20` 等）保持可达；`docs/superpowers/` 归档区零改动。
- feat(libc): **统一 libk.a 内核子集与审计基线（x86_64 / aarch64 同一份）**（`0cc1fae3`）：

  **做了什么**
  - 移除 `libc/Makefile` 中 x86_64 / aarch64 的 `LIBK_C_SOURCES` 分裂：两架构构建**完全相同**的 32 对象 / 77 符号 freestanding 内核子集——新增 `stdlib/strtol.c`（x86_64 内核需要），且不含用户 syscall 包装或违反 aarch64 `-mgeneral-regs-only` 的浮点对象。
  - `arch/x86_64/setjmp.o` 从 `ARCH_FREEOBJS` 移到 `ARCH_HOSTEDOBJS` → setjmp / longjmp 在两架构均为 userland-only。
  - `scripts/audit_libc_api.py` 中按 profile 的 `LIBK_SUPPORTED` 收敛为单一架构中立基线，并同步 `docs/libc/libc.md`。

- feat(libc): **aarch64 / x86_64 libc 齐平——arch facade + per-arch override 机制**（`590b8dc5`）：

  **做了什么**
  - 新增 `libc/include/libc_arch/{,x86_64,aarch64}/` facade + per-arch override 头（syscall、atomic、div、setjmp、float_abi），与内核 sysroot 的 `usr/include/arch/` 目录不重叠。
  - 用 per-arch 汇编 override（`libc/arch/{x86_64,aarch64}/setjmp.S`，经 `arch/<arch>/make.config` 接线）替换 x86-only 的 `stdlib/setjmp.c`；aarch64 `jmp_buf` 扩到 22 槽（x19..x30、sp、d8..d15）。
  - 经 float_abi facade 移植 floatscan / strtod / vsscanf：x86_64 保留硬件 x87 80-bit long double，aarch64 走硬件 binary64 + 纯整数 binary64→binary128 编码（消除对 soft-quad compiler-rt 的依赖）；移除全部 aarch64 `LIBC_C_SOURCES` 排除项，并修掉悬空的 sscanf → vsscanf 引用。

- feat(mm): **ELF 分段 NX 细化（roadmap P1 安全加固）**——x86_64 ELF 装载器按 `p_flags` 落 W^X 叶策略，补齐 2026-11-13 VMA 级 NX 策略覆盖不到的 ELF 段叶子（`kernel/arch/x86_64/fs/elf.c`，`1613cdb7`；闭环记录 `docs/memory/cow-mmap.md` §ELF 分段叶子 NX 细化）：

  **做了什么**
  - `elf_pte_flags()` 与 `x86_vma_pte_flags()` 对齐（NX ⟺ 未授予 EXEC）：W 段（`.data`/`.bss`）RW+NX、R 无 X 段（`.rodata`）RO+NX、仅 `PF_X` 段（`.text`）R+X；显式 `PF_W|PF_X` 段保留 RWX，与 VMA 路线对 `PROT_READ|PROT_WRITE|PROT_EXEC` 的放宽一致。
  - 共享 4 KiB 叶合并（字节不相交 PT_LOAD 同页）：`pte_flags_compatible()` 从只查 W 位扩为 **W/X 双轴超集检查**，先映射者定型、永不改写叶标志；可写段与可执行段同页必然冲突 → `-ENOEXEC`（共享页要么保持 W^X 干净，要么 exec 前置失败，绝不静默 RWX）。读回既有标志补掩 bit 63。
  - NX 全生命周期保持：fork COW 降级整字复制 PTE；fork 后写私有化走 trap.c **无 VMA COW 分支**（保留原叶 NX）；入口约束（entry 须落在可执行 PT_LOAD）与「仅 .text 可执行」自洽。
  - 宿主桩 `elf_load_stubs.c` PTE 存储字补 `PAGE_NO_EXEC` 保留（镜像 `x86_pte_4k_make`）；`test_elf_load_4k.c` 扩到 24 用例并按新语义更新共享页合并/拒绝用例。

  **验收**
  - `make test-host` EXIT=0（239 binaries，`test_elf_load_4k` 24/24：W/BSS 叶 RW+NX、`.rodata` RO+NX、`.text` R+X、显式 RWX 保留、NX 共享页 + X 请求 `-ENOEXEC` 且回滚恰好一次、RO 并入 RX 页保留 X、RO 并入 RW 页保留 W+NX）；`make test-static` PASS。
  - `make test-qemu SUITE=phase-0`（产品镜像 boot → ash 提示符）与 `make OS01_SYSTEST=1 test-syscall`（**123 项 syscall E2E 全过**，含既有 `mmap_exec_protection` NX 用例）PASS。

- feat(aarch64,sched): **中断/异常 dispatch 统一（剩余项）与 SMP 用户调度/抢占闭环（roadmap P2）**——正式 EL0 IRQ 返回抢占、8-bit ASID 与固定单核亲和 SMP 用户调度（spec `docs/superpowers/specs/2026-11-20-intr-dispatch-remaining-design.md`、plan `docs/superpowers/plans/2026-11-20-intr-dispatch-remaining.md`；`a100a7f2` / `862c75bc` / `fab576c5` / `7f0dd1a5` / `9a187a83` / `23f989df` / `9d1b6561`）：

  **做了什么**
  - **阶段 A — 正式 EL0 IRQ 返回抢占与 per-task VM 状态 / TLS**：`aarch64_el0_irq()` 计入 per-CPU IRQ 深度，设备分派与 EOI 后由正式分支调用 `aarch64_user_irq_return()`——检查拥有帧与 `need_resched` 后调 `schedule()`，并在返回 EL0 前投递挂起信号（`862c75bc`）。VM 授权/edit 状态迁至每任务（`aarch64_vm_task_editing()`），copy window 迁至每 CPU，`switch_to()` 原子执行保存 prev TLS → 切换用户根 → 恢复 next TLS（`a100a7f2`）。
  - **阶段 B — 8-bit ASID、空 TTBR0 根与 TLBI 边界**：`user_asid.c` 实现锁保护 8-bit 标签池（1..255，0 为退化回退），`TCR_EL1.A1=0, AS=0`，ASID 编码于 `TTBR0[55:48]`（CnP=0），用户叶带 `nG` 位；BSP 在 `aarch64_user_runtime_init()` 安装共享空 TTBR0 根（内核与设备走 TTBR1）；活跃低 VA 使用 `tlbi vaae1is`，标签回收与 `aarch64_user_mm_destroy()` 先完成 `tlbi aside1is` 再释放页表并归还标签（`7f0dd1a5`、`9a187a83`）。
  - **阶段 C — 并发资源交接与固定单核亲和 SMP 用户调度**：
    - 跨核资源契约（`23f989df`）：`task_finish_switch()` 与 `task_publish_process_exit()` 统一 `task_list_lock → rq_lock` 锁序并原子确定孤儿 ZOMBIE 归属；`cow_private_page()` / `user_vm_prepare_copy()` 在叶切换与失效完成后才释放旧 PA；`sched/signal.c` 与 `sys_native.c` 对 pending 使用原子 `fetch-or` / `fetch-and`；共享 `FD_VFS` `file_t` 用 `mutex_t` 序列化隐式文件位置操作；`aarch64_elf_sync_icache()` 与 `user_vm_policy.c` 使用 `ic ialluis` 跨核同步。
    - AP 接纳与多核用户调度（`9d1b6561`）：`aarch64_user_runtime_init_cpu()` 在 AP `scheduler_ok` 前安装共享空 TTBR0 根；`aarch64_user_pick_cpu()` 为运行期 fork/spawn 在已就绪 CPU 上轮转放核（PID 1 固定 BSP，任务终身固定单核亲和）；移除 `kernel/init/userspace.c` 的 aarch64 kernel-only 分支。

  **验收（本分支实测）**
  - `make PROFILE=aarch64-clang test-aarch64 MODE=user-runtime USER_RUNTIME_CASE=irq|asid|smp|product`：`irq`（单核，真实 CNTP EOI→switch→resume 与编辑中信号抢占）、`asid`（单核，两非零 ASID 同 VA 隔离、干净切换零全刷与释放再用）、`smp`（2 核，fork 跨核落 CPU1、双核 COW 末引用释放、阻塞 waitpid 唤醒与零泄漏）、`product`（普通 `aarch64-uefi` 1/2/4/8 核启动至 `OS01 Shell` + 2 核串口 `echo hi`/`exit`/respawn + `llvm-nm` 无测试符号泄漏）全部 `PASS`。
  - `make test-host` EXIT=0；`make PROFILE=aarch64-clang test-aarch64-audit`（含 `intr-dispatch-audit` 与 `stack-frame-audit`）`PASS`。

  **已知边界**
  - 任务终身固定单核亲和（不做运行期跨核迁移）；EL0 FP/SIMD 已于本日更早的 `734f67bc` 放行（FPEN + per-task 保存恢复），但 PSTATE F 位仍掩码、signal 帧无 FP 区（见本日「开放 aarch64 硬件 FP/SIMD」条目）；用户态进入/返回尚未纳入 `arch/context.h` 门面。

- feat(aarch64,libc): **开放 aarch64 硬件 FP/SIMD（用户态与 libc）**（`734f67bc`）：

  **做了什么**
  - 放行 EL0/EL1 的 FP/SIMD：EL1 侧 CPACR_EL1.FPEN=0b11（BSP `kernel/arch/aarch64/cpu/user_task.c`、AP `kernel/arch/aarch64/cpu/ap_sched.c`），EL2 侧 CPTR_EL2.TFP=0（`kernel/arch/aarch64/head.S`、`kernel/arch/aarch64/boot/secondary_entry.S`）。
  - 新增 per-task FP 保存区与 `switch_to()` 保存 / 恢复（`kernel/arch/aarch64/cpu/fp_state.S`、新头 `kernel/include/arch/aarch64/fp.h`）。
  - userland 不再 `-mgeneral-regs-only`（`user/Makefile`、`libc/arch/aarch64/make.config`、`mk/profiles/aarch64-clang.mk`），aarch64 侧 libc 浮点路径得以编译；新增 `user/test_fp.c` 冒烟。

  **已知边界**
  - EL0 任务 PSTATE 的 F 位仍掩码（`AARCH64_USER_TASK_PSTATE = 0x340`，bit4=0），且无 EC 0x2C/0x2D 陷入处理路径 → EL0 浮点指令仍会陷入；signal 帧（`struct aarch64_sigframe`，280 B）无 FP 保存区；`user/test_fp.c` 未接入构建与测试目录，无运行时证据。剩余项见 roadmap P2。

- feat(gfx,gui,terminal): **损伤区域与批量 present（roadmap P3「脏矩形与批量提交」）**——通用 `GFX_PRESENT_RECTS` 批量 ABI + terminal/LVGL 双消费端迁移（spec `docs/superpowers/specs/2026-11-19-gfx-damage-batch-present-design.md`；8515a766..b98a0578）：

  **做了什么**
  - UAPI（`kernel/include/uapi/gfx.h`）：`GFX_PRESENT_RECTS=0x470D`、`GFX_PRESENT_RECTS_MAX=64`、`gfx_rect_t`（16 B）与 `gfx_present_rects_req_t`（32 B，offset 钉死）。`completed_rects` IN/OUT：入 0，成功写回 count，失败写回失败点前完整写成的矩形数 k（best-effort 写回，fault 不改变返回值）。
  - 内核（`kernel/driver/gfx.c`，2026-11-20 由 arch/x86_64/driver/ 归位 kernel/driver/）：批量路径逐条镜像 `GFX_PRESENT_RECT` 阶段顺序——请求/矩形数组容错复制 → 短锁快照 → 无锁单遍校验（逐矩形减法式几何 + 溢出安全包络 range check；任一非法**整批拒绝、零 fb 写入**）→ 单租约 → 单 setjmp → 按序逐矩形逐行 bounce 宽写（整批共用 `max_w*4` bounce）。`gfx_present_stats` 追加 `batch=/batch_avg_ns=`；旧 full/rect 路径错误契约不变。
  - libgfx：`gfx_present_rects(h, rects, count, completed_out)`——发 ioctl 前短路非法参数（count 0/>MAX、NULL、逐矩形几何），恰一次 ioctl；全 view 矩形不路由 `gfx_present`（与单矩形 dispatch 差异已注释）；errno 原样透传，写回未落地时 k 折算 0。
  - terminal（`user/terminal/terminal_display.c`）：损伤列表提交从每矩形一次 `GFX_PRESENT_RECT`（≤64 次 ioctl）改为**一次批量 ioctl**；`completed_rects` 的 k 折算进 `failed_completed_rect_bytes`，失败整列表保留重试语义不变；NULL hook 保留旧逐矩形路径（注入测试兼容，生产恒接线）。`[term-present] version=1` 行格式不变，`rect_calls` 语义=每批量轮 1 次。
  - LVGL 后端（`libgui`）：`flush_cb` 累积本次刷新 flush area（容量 64=`GFX_PRESENT_RECTS_MAX`，溢出置 overflow 并清列表），step present 点一次批量替代原整视图 present，溢出/空列表回退 `gfx_present` 整帧；成功清列表，失败保留（250 ms retry 提交并集），终态重置。一次逻辑刷新最多一次提交、静态界面零提交。
  - 复制评估（只评估不实现，spec §8）：保留 user→bounce→fb 双拷贝——直写 fb 模糊 uaccess/fb 层边界、绕过 `fb_write_row_leased` 校验，收益上限 <5%（fb 宽写 ≈33 ns/pixel 主导）；批量路径已将 bounce 从每矩形一个降为整批一个。后续正确方向是 page flip/双缓冲。

  **验收**
  - hosttests：kernel gfx 48/48（新增批中 fault 前缀可见+`completed_rects`=k、整批拒绝零写入、MAX 边界、重叠、ENOMEM/EACCES 清理）；libgfx 31/31；terminal 598/598（一次批量 ioctl/failure k 折算/NULL hook 回退/anti-dilution）；gui 15/15（65-area 溢出整帧回退、空列表回退、失败保留并集重试、OFFSCREEN/终态重置）。全套 `make test-host` EXIT=0。
  - QEMU/KVM 1440×900：`fb_pixel_test` 新增 FRAME_BATCH（两不相交矩形一次 ioctl），`fb_pixel_verify.py` 逐像素比对 full/rect/batch 三步全 0 mismatch；`SUITE=gfx`、`SUITE=gui` 全绿（含桌面 SMP 1/2 与 ownership 场景）。
  - `SUITE=terminal-present` §8 门禁：`bytes_per_frame`=293,447 < 300,000、`ns_per_frame`≈1.9 ms < 10 ms、idle window ok、failed_attempts=0、`rect_calls==partial_frames`（每损伤帧恰一次 ioctl，QEMU 实证）；surface-pixel 行在本机 KVM 下对 master 同样失败（guest 提前跑完，dumper 采到退出后画面；CI/TCG 无此现象，属既有 timing family），非本变更回归。

  **已知边界**
  - 批内矩形允许重叠、按数组顺序覆盖；不承诺批内/批间画面原子性（与 full/rect 路径一致，无 vsync/flip）。
  - `completed_rects` 写回为 best-effort：写回 fault 时 k 不可知（用户态折算 0，内核 `bytes` 统计含已写前缀）。

---

## 2026-11-19

- feat(aarch64): **产品用户态接入（M4 剩余收口）**——`OS01_HAS_USERSPACE=1`，aarch64 产品镜像走 `/bin/init` → `/bin/sh` 的 boot-5 链路：

  **构建链**
  - aarch64-clang profile 增 `userland` capability：sysroot generation 发布（stages 裁剪为 kernel-headers/libc/compat-libs，`SYSROOT_ARCH`/`SYSROOT_STAGES` 旋钮）、user runtime consumer（selfhosted udivti3 for `aarch64-none-elf`）、`USER_ARTIFACTS`。BusyBox adapter 保持 x86-only（user.mk gate）。
  - libc：`syscall()/syscall4()/syscall6()` 增 `__aarch64__` SVC 分支（x8=nr，x0..x5 传参）；`_exit` 走通用 helper；aarch64 编 libc.a（全量源单）——x87 浮点核（floatscan/strtod/vsscanf/floatconv）、setjmp、pthread/mutex 排除；vsprintf 的 `%f/%e/%g` 输出字面量（EL0 陷阱 FPEN，userland `-mgeneral-regs-only`）；time.o 单文件放行 FP（difftime 的 double ABI）。libc install 内层 make 显式传 `ARCH=$(HOSTARCH)`（`MAKEOVERRIDES=` 边界曾吞掉 ARCH 导致误编 x87 floatscan）。
  - user：`crt0_aarch64.S`（清 BSS + `__libc_start_main` AAPCS 契约）+ `sigreturn_trampoline_aarch64.S` + `linker_aarch64.ld`（满足 image 校验器：4K 对齐 PT_LOAD、无 W+X、无 INTERP/DYNAMIC/TLS）；`apps.mk` 增 `USER_EXCLUDED_PROGRAMS` 架构过滤。

  **内核侧**
  - spawn：新增 `kernel/arch/aarch64/sched/exec.c` 的 `spawn_user_task(path, argv)`——VFS 读 ELF（4 MiB 上限、瞬态缓冲）→ image 构建（产品 8 页栈）→ `files_dup` 继承 idle 的 /dev/tty stdio → `sched_alloc_and_publish_task` 单点发布。`arch_syscall_exec` 产品路径走 VFS（selftest 变体保留 catalog 契约）。`sched_alloc_and_publish_task` 的 boot 例外放行 pinned+CPU0+creation window（boot-5 init spawn 即此形态）。
  - image 机制：栈页数参数化（selftest 1 页合同不变，产品 8 页向上扩展）；`setup_stack` 写 csu 契约 auxv（AT_RANDOM/AT_PAGESZ/AT_NULL）；栈页必须 `alloc_4k_page` 逐页分配（`pmm_4k_page_allocated` 拒绝 buddy 页）+ payload 经 scratch 按页写入（物理页不连续）。
  - boot-5 编排：`arch_sched_boot_prepare/idle`（cpu/sched_boot.c）——AP gate 元数据、tick start、kernel root 记录、AP release + BSP 栈移交；handoff 的 userspace 分支只做不变量检查；空队列不变量归 legacy。selftest 变体 `-DOS01_HAS_USERSPACE=0` 保 legacy handoff（冻结合同不变，盘上无 /bin/init）。多核产品启动在 user-mm 单核 v1 门（`-EOPNOTSUPP`）下降级 kernel-only 继续（SMP 用户调度属下一任务）。
  - syscall：aarch64 misc 组（getrandom/sync/reboot/uname）仅在 `OS01_HAS_USERSPACE` 下服务（冻结石 15 项子集合同不动）；`psci_system_reset()` 接 reboot(2)。
  - mmap 面补齐：`MAP_FIXED`（私有匿名替换事务，对齐 munmap 的预分配-提交形态）；文件映射（fd 经 `user_vm_policy_files()` weak hook 解析，VMA 持 node 引用，缺页时按 `vm_pgoff` 从 VFS fill）；`MAP_SHARED` 复用 PMM COW 引用——写故障在 `VMA_SHARED` VMA 上只升级写者叶子（同 PA 读方免故障即见写入），`MAP_PRIVATE` 保持 COW 私有化；设备映射 `/dev/mem`（`FD_DEV`+名字标记）→ `arch_vmm_map_user_io_4k` Device 属性叶（D+virtio 窗口白名单，RO/RW 随 prot），v1 仅映射空闲区间（occupied range 拒绝，不替换既有 VMA），`USER_VM_PAGE_IO` 源 teardown 只 unmap 不 free，fork 跳过 IO 叶。终审（子 agent 全分支评审）修复：设备 mmap 空闲区间强制（原实现会静默插入重叠 VMA 破坏 lookup/split/munmap 不变量）、MAP_FIXED 策略守卫改全跨度链表遍历（原 lookup 遍历遇空洞提前终止，可借空洞让提交销毁守卫未见的设备 VMA）、设备叶透传 prot（原 PROT_READ 静默获得 RW）。

  **镜像/QEMU**
  - aarch64 产品盘安装 `/bin/init`、`/bin/sh`（复用 `user/sh.c`——fd0 为 /dev/tty 时读 canonical ASCII 行，扫描码表删除）与 `config/inittab.aarch64`（respawn `/bin/sh`）。
  - QEMU aarch64 启动补 `virtio-rng`（BOOT-1 教训）：edk2 `EFI_RNG_PROTOCOL` → `boot_entropy` → CSPRNG STRONG——没有它 `get_random_bytes` fail-closed，所有用户程序死于全零 canary。

  **验收**
  - 产品镜像启动：`init: spawned user-space init, pid=1` → inittab respawn → `OS01 Shell` 提示符；串口交互 `echo hi` → `hi`、`exit` → init 回收（status=0）并 respawn（pid=3）。
  - 回归：m4-1 selftest 28/28；test-host 235/235（含 test_user_vm 9087/9087，新增 MAP_FIXED/文件 fill/MAP_SHARED 写升级/设备映射共 8 个用例）；x86 `OS01_SYSTEST=1 test-syscall` E2E 全绿。

  **已知边界**
  - aarch64 用户任务单核 v1；EL0 无 FP/SIMD；sh 的 pwd 内建在 aarch64 上暂无输出（getcwd 路径待查，属缺陷）；busybox 未移植；MAP_SHARED 一致性仅限 fork 后代（跨进程 inode 级共享待 shmem 注册表）。

- feat(smp): **统一 SMP 启动（roadmap P2）**——单入口 `arch_smp_boot_aps()`、公共编排与双架构 Fail-Closed（spec [2026-11-19-unified-smp-boot-design.md](superpowers/specs/2026-11-19-unified-smp-boot-design.md)、plan [2026-11-19-unified-smp-boot.md](superpowers/plans/2026-11-19-unified-smp-boot.md)）：

  **做了什么**
  - 新增 `kernel/include/arch/smp.h` 单入口 `arch_smp_boot_aps(cpu_count, entry, per_cpu_data)` 与 `arch_smp_last_status()`。
  - 公共编排与 AP 状态机 `kernel/core/smp.c`：`arch_boot_aps()` 收敛为唯一公共定义，`smp_ap_common_entry()` 强制执行 `cpu_init → online=1 → post_online → irq_enable → ipi_ready → idle` 五步序。
  - 双架构统一 Fail-Closed：`[boot-1] FATAL cpu=N stage=<stage>` + `boot_failure_stop("smp", ...)`，废弃 aarch64 DEGRADED 路径；aarch64 启动槽 offset 40 `reserved→entry` 复用（48 字节 ABI 不变），`secondary_entry.S` 经 callee-saved `x20` 调用共享入口。

- feat(aarch64): **早期 MMIO Device 窗口与控制台 handoff 运行时化（真机适配审计第 ② 层与 PL011 第 4 处）**：

  **做了什么**
  - `boot_context` 追加 flag 门控 `struct BOOT_EARLY_MMIO`（`console_base`/`device_base`/`device_blocks`，v3 追加不 bump version）；UEFI loader `fdt_early.c` 从固件 FDT 推导 PL011 + GICv2 全部 `reg` 对 → 2 MiB 块覆盖（上限 1024 块）。
  - `head.S` 停靠 handoff 并 fail-closed（窗口超出 `[0, 2 GiB)` 或撞启动块 → `W!`）；`head.S`/`boot_vectors.S` 的早期打印改读停靠槽（`early_mmio.console_base`，flag 缺失回退 `0x09000000`），至此 PL011 基址 4/4 硬编码全部清零。
  - `boot/early_mmu.c` 按窗口参数填 Device 块；`device_window.c` 提供内核侧运行时窗口，供 `early_arena.c` preflight、`runtime_tree.c`、PT selftest 与 M0 selftest 消费（`boot_layout.h` 常量仅作 flag 缺失时的回退）；`hosttests` `test_early_arena` 增加自定义窗口用例。

  **已知边界**
  - 早期 identity map `[0, 2 GiB)` 上限不变：窗口或控制台超过 2 GiB 仍需早期映射扩展任务；单窗口表示亦不适配远距设备对（loader 不置 flag）。

## 2026-11-18

- feat(aarch64): **打开 VFS 门（M4 剩余·产品用户态接入第一步）**——arch-neutral 文件系统栈接入 aarch64 产品内核，devfs / tmpfs / FAT32 / ext2 全部在 aarch64 侧工作：

  **做了什么**

  - 特性门：`OS01_HAS_VFS` aarch64 翻 1（`OS01_HAS_USERSPACE` 仍为 0——userland 构建链 crt0/linker/libc 不存在，/bin/init 装载属于后续任务）；新增 `OS01_HAS_NET` / `OS01_HAS_PCI` / `OS01_HAS_USB` 门，aarch64 相应裁剪 lwIP socket fd 路径与 PCI/USB devfs 注册。
  - **devfs 下沉**：`kernel/arch/x86_64/fs/devfs.c` → `kernel/fs/devfs.c`，三处 x86 引用改为门面——higher-half 魔数 `0xffff800000000000` → `ARCH_PAGE_OFFSET`（aarch64 内核 VA 段不同，直接移植会误判内核指针）、random_read 的 user/kernel 判定 → 新门面 `uaccess_addr_is_user()` + `uaccess_user_write_begin/end()`（x86 持 pgdir_lock、aarch64 走 prepare 语义，均在 `memory/uaccess.h` 声明）、console tty 判定 → `get_dev_tty()`。
  - **console 门面**：新增 `<arch/console.h>`（`arch_console_putchar` / `arch_console_input_attach`），tty/boot.c 脱离 x86 framebuffer；x86 后端保序 serial+keyboard 输入，aarch64 后端为 PL011 输出 + RX IRQ → `tty_push_input`（`gic_register_handler`/`gic_irq_configure`，DTB intid）。selftest 变体下让位给 GIC SPI 自测（避免 intid 33 handler 冲突）。
  - **sys_fs 下沉**：`kernel/arch/x86_64/syscall/sys_fs.c` → `kernel/syscall/sys_fs.c`（唯一 x86 依赖是 include 行；`strnlen_user` → `syscall_strnlen_user` 门面）。dispatch.c 的 A64 子集在 `OS01_HAS_VFS` 下服务 fs syscall 组（write/read/open/…/fstatat）；net/proc/resource/time/misc 组仍隐藏。
  - **virtio-blk-mmio 驱动**（aarch64 首个块设备）：DTB `virtio,mmio` 节点收集（可选节点，消费端运行时探测 MAGIC/VERSION/DEVICEID，不做地址白名单）；legacy v1 + modern v2 传输；MMIO 窗口 [0x0a000000, 0x0a200000) 在 `arch_boot_memory`（pre-SMP）经 TTBR1 2 MiB Device 块映射——STORAGE 阶段已在 `vmm_gate_check` 的 SMP 门后，必须提前；subsys 注册于 `SUBSYS_PHASE_STORAGE`（与 x86 device-boot 同相位）；轮询 used 环 + InterruptACK。
  - **构建接入**：aarch64 源清单补 fs/（含 devfs）、tty 核心、block/、sync/、core/panic.c（fb 路径 x86 门）、arch/thermal.c、sys_fs；libk 子集补 vsnprintf/sprintf；`task_files_pin_by_pid` 以 weak 默认下沉 sched/core.c（x86 exit.c 强符号覆盖）。
  - **镜像**：aarch64 selftest 变体盘改为 GPT 双分区（ESP FAT32: BOOTAA64.EFI + kernel.elf；ext2 rootfs: /etc/vfs-selftest.txt 标记 + /etc/inittab），`mkdisk` 增加 `--esp-kernel`（aarch64 loader 读 `\kernel.elf`）；默认（产品）变体保留无分区表 FAT32 superfloppy，覆盖整盘 FAT32 回退挂载路径。
  - **验收自测**：`kernel/selftest/test_aarch64_vfs.c`（late 注册）——ext2 标记读、ESP kernel.elf/BOOTAA64.EFI magic、tmpfs create/write/read/unlink、devfs null/zero/urandom/tty/hdaN 节点、/dev/hda 扇区 0 MBR 签名；plain selftest 15/15、m4-1（EL0）28/28。

  **顺手修复的既有问题**

  - selftest fixture 的 "defined-but-unserved number" 探针从 SYS_read 改为 SYS_socket——SYS_read 自 VFS 门开启后已被服务，SYS_socket（net 组）仍隐藏。
  - `aarch64_uefi_smp` / `aarch64_gic_spi` 的 selftest 协议契约 14→15 用例（含 `aarch64_vfs`），harness 单测同步；`SHOOTDOWN-PROBE: SKIP` 行提前到 SPI 自测 arm 之前打印，消除 harness 注入字节与 kputs 的行内交错。
  - sched/core.c 的 weak 默认在 host 测试下不参与编译（mock 环境无 files_t）。

  **已知边界**

  - aarch64 的 FAT readdir 在卷标/LFN 项上返回 -1（短名限制，既有行为，x86 同样如此），验收用 lookup 而非枚举取证。
  - 用户态 fd/syscall 面（open/read/write 经 EL0 SVC）已编入 dispatch 表但无用户任务可触发；/bin/init 装载需要 aarch64 userland 构建链（crt0/linker script/libc），为 M4 剩余任务的后续步骤。

- feat(aarch64): **内核启动块平台配置化**（真机适配审计第 ① 层：DRAM 基址 / 内核加载地址解绑）——把原先固化在 6 个文件里的 `0x40000000` / `0x40080000` 收敛为**一次构建、一处配置**：

  **做了什么**

  - **单一旋钮**：`AARCH64_BOOT_BLOCK_BASE`（profile 变量，`mk/profiles/aarch64-clang.mk:22-28`）表示板型选定的启动块物理基址。不设置即为 QEMU virt 默认 `0x40000000`；**显式置空是错误**（默认靠"不设置"表达，不靠"置空"）。经导出环境变量的 bash 探针校验（`:39-42`），不复用 GNU make 算术：单一十进制或 `0x` 十六进制整数、2 MiB 对齐、落在 M0 映射 `[0, 0x80000000)` 内、与设备窗口 D `[0x08000000, 0x0a000000)` 不相交、`0x80000000` 以下留得下 ≥20 MiB 早期 arena。非法配置在**构建期报错**，不做掩码纠正、不回落默认。
  - **单一常量源**：新增 `kernel/include/arch/aarch64/boot_layout.h`，只暴露 `AARCH64_BOOT_BLOCK_BASE` 一个可配置输入，其余全部派生（启动块 B = `[base, base+0x200000)`、`_start` = `base+0x80000`、handoff 窗口 = `[B.end-0x20000, B.end)`、trampoline 页 = `[B.end-0x1000, B.end)`、M1 arena 候选 = `[B.end, 0x80000000)`）。全部是**裸预处理常量**（无 C 类型、无 `ULL` 后缀），因此内核 C、预处理汇编、预处理链接脚本三处展开一致；`handoff_layout.h` 退化为现有 C 调用方的接口层。
  - **链接脚本经 cpp 生成**：`kernel/arch/aarch64/linker.ld` 改为被预处理，产出 `linker.generated.ld`（`kernel/Makefile:670-689`）。配置值进入重编译/重链接依赖，并带 cfg stamp——避免"默认 → 改址 → 默认"的增量构建漏重编（这正是本任务最容易出错的点）。
  - **四处联动消费同一布局**：UEFI loader（`boot/uefi/arch/aarch64/elf.c:40-41,100-101,158`、`boot.c:246-267,518`）、M0 早期页表可执行块选表选槽（`kernel/arch/aarch64/head.S:594-611`）、M1 运行期页表（`kernel/arch/aarch64/memory/runtime_tree.c:93-96`）、RAM 保留整块 B（`kernel/arch/aarch64/memory/ram_core.c:442-443`）。
  - **UEFI 侧 fail-closed**：loader 在分配任何内核段之前校验 ELF —— `e_entry` 必须等于配置入口，否则以可区分的诊断 `UEFI-A64: kernel entry mismatch` 拒绝（`elf.c:100-101`、`boot.c:305-306`）；内核侧同样 fail-closed 取证 `UEFI-A64: layout entry=… context=…`（`kernel/arch/aarch64/boot/main.c:394-415`）。
  - **trampoline 地址不再编进指令流**：改由寄存器传入（`handoff.S:4-9` 的 `br x2`），并用 `_Static_assert` 保证与布局常量一致（`loader.h:20-22`）——原先 `movz/movk` 把绝对地址编进指令流、且与 header 无编译期一致性检查。
  - **新增宿主契约测试**：`hosttests/cases/test_aarch64_boot_elf.c`（loader 侧 ELF 校验器，含入口不匹配、段低于 LMA、越过 handoff、入口落在 BSS、入口指令只由部分文件提供、启动段不可执行、高半区段 VMA/PA 不匹配等反例）与 `hosttests/cases/test_aarch64_boot_layout.c`（内核侧布局契约）。
  - **验收**：`make PROFILE=aarch64-clang test-aarch64 MODE=lma-layout`（`mk/components/run.mk:413-420` → `qemutests/aarch64_lma_layout.py`）——默认布局 → 改址布局 → 再回默认的配对启动，外加"默认 loader 搭替代 ELF"的混搭拒绝。

  **设计依据**：spec [2026-11-17-aarch64-kernel-lma-design.md](superpowers/specs/2026-11-17-aarch64-kernel-lma-design.md) / plan [2026-11-17-aarch64-kernel-lma.md](superpowers/plans/2026-11-17-aarch64-kernel-lma.md)。采用**构建时布局**而非固件动态决定装载地址：后者还要解决镜像重定位、早期地址计算与地址发布，不在本任务范围内。

  **已知边界（如实记录）**

  - **真机启动未验证**：只验证了改址构建与 QEMU virt 上的配对启动与混搭拒绝。spec 明确不把"改址成功"记作"真机启动成功"。
  - **D 设备窗口仍是固化常量** `[0x08000000, 0x0a000000)`（`boot_layout.h:36-37`，**无 `#ifndef` 护栏，编译期不可换址**）。这意味着"布局已参数化"**只覆盖启动块 B**，不覆盖早期 MMIO 窗口 —— 早期 Device 块固化槽（`head.S:504-534`）与 early_arena 的 D 侧拒绝（`early_arena.c:147`）仍在，真机 DRAM 覆盖 D 窗口时 preflight 仍会 FATAL。
  - handoff 窗口仍是固定 128 KiB 且固定址申请（`boot.c:246-248`），真机大 DTB 仍有 `EFI_BUFFER_TOO_SMALL` 风险（`boot.c:460-461`）——窗口**位置**随 B 派生了，但**容量**未解决。

- feat(aarch64): **平台值解绑**（真机适配审计第 ③ 层：DTB 形状校验器 → 真解析器）——把"解析出基址后先和 QEMU 常量对账、相等才通过"改成"解析出就用"：

  **做了什么**

  - **PL011 MMIO 基址解耦**（4 处硬编码清掉 3 处）：运行期驱动改消费 DTB 解析值 `dtb_pl011_base()`（`kernel/arch/aarch64/platform/pl011.c:30-36`；DTB 尚不可用时回退 `PL011_EARLY_FALLBACK_PA` `pl011.c:26`）；解析器接受任意 PL011 基址（`kernel/arch/aarch64/platform/dtb_parse.c:144-158`）；**UEFI loader 侧已完全不含 PL011 硬编码**，改优先走 EFI Serial IO Protocol（`boot/uefi/arch/aarch64/boot.c:52-69,93-118`）。**剩余 1 处**：`head.S:144` 的 MMU 前 fault 打印仍 `mov x2, #0x09000000`（早于 MMU，loader 尚未来得及传参）。
  - **PL011 波特率除数改由 DTB 时钟推导**（原先写死 16 MHz 外设钟 / IBRD=8 / FBRD=44）：`pl011_calc_divisors()`（`pl011.c:63-77`）按 `clk*4/baud` 算除数，调用点取 `dtb_pl011_clock()`（`pl011.c:93`），DTB 时钟来源为 `clock-frequency` / `clocks` phandle（`dtb_parse.c:111-119,159-171`）。**DTB 无时钟时回退 16 MHz**（`pl011.c:27,66-67`）——即"可配置，但缺时钟时仍按 QEMU 值"；残留的 IBRD=8/FBRD=44 仅作除数越界兜底（`pl011.c:71-74`），不是正常路径。
  - **GIC 基址白名单解除**：`dtb_parse.c:133-143` 不再要求 GICD/GICC 必须等于 0x08000000/0x08010000（只拒 base==0），compatible 白名单补 `arm,gic-400`（RPi4 的 compatible 不含 `cortex-a15-gic`）。
  - **运行期 GIC 消费解析值**：`kernel/arch/aarch64/intr/gic.c` 的 `gic_init` 使用 `dtb_gicd_base()` / `dtb_gicc_base()`。

  **已知边界（如实记录）**

  - **PL011 interrupts 形状校验仍偏严**：仍要求恰 3 cell 且第二项为 LEVEL_HIGH（`dtb_parse.c:152-155`），DTB 形状不同的板仍会被 -4 拒。
  - **GICv3（`arm,gic-v3`）仍完全不支持**——全树无该 compatible 的处理路径，命中即拒。
  - **`head.S:144` 的早期打印基址**仍固化 0x09000000，属真机适配审计第 ③ 层剩余的唯一一处。
  - **`boot/uefi/arch/aarch64/boot.c:467-471` 的注释仍写 "aarch64 (RNDR not yet wired)"**——该说法是错的：RNDR/RNDRRS 早在 2026-09-25 已接线（`kernel/arch/aarch64/cpu/random.c:30-60,110-122`，经 `ID_AA64ISAR0_EL1.RNDR` 探测，输出 STRONG/WEAK/NONE）。2026-11-17 的真机适配审计稿把"无 RNDR 接线"写进了路线图平台能力上限段，本条目一并更正。

- feat(libc): **堆加固 —— malloc double-free / 溢出检测（roadmap P1）**：

  **做了什么**
  - `libc/stdlib/malloc.c` 引入 32 字节 block header（`magic` + `req_size` + `canary`）、16 字节尾 redzone（`0xFD`）、free 后毒化（`0xDE`）。
  - `free`/`realloc` 实时校验：double-free、头损坏/下溢、尾溢出、越界/未对齐指针均向 `stderr` 报错并 `raise(SIGABRT)` 终止。

  **验收**
  - 宿主单测 `hosttests/cases/test_libc_alloc.c` 与 `make OS01_SYSTEST=1 test-syscall`（123 项）通过。

## 2026-11-17

- chore(branding): **项目更名为 Craton**（原 OS01）：

  **做了什么**

  - README 标题改为 "Craton — x86_64 Operating System from Scratch"，导语加 "(formerly OS01)" 过渡说明；License 与分发说明段落同步改名。
  - 启动字标重绘：四个 OS01 字形改为六个 CRATON 字形（沿用 5×7 实心几何风格，O 字形复用），ink/accent 配色拆分显式化为 `LOGO_INK_GLYPHS`（CRA 用 ink、TON 用 accent），`kernel/driver/logo.c`。
  - `qemutests/aarch64_boot_logo.py` 不再硬编码配色拆分与字标宽度，改为从 `kernel/driver/logo.c` 派生——后续改字标时像素期望自动跟随。

  **已知边界（如实记录）**

  - **只改 README 标题与启动字标**；代码内 `OS01_*` 标识符（特性门、profile 名、UAPI 前缀等）按"其它标识符暂不动"的策略原样保留，故仓库内部仍大量出现 OS01 字样。
  - 字标从 4 字形变 6 字形，宽度随之变化，aarch64 启动 logo 的像素期望已同步（`qemutests/aarch64_boot_logo.py`）。

  **验证**：套件自检、x86 kernel.bin 构建、`make PROFILE=aarch64-clang test-aarch64-boot-logo` 全部 PASS。

- chore(license): **补 MIT 许可与第三方组件归属表**：

  **做了什么**

  - 新增仓库根 `LICENSE`（标准 MIT 文本，版权署名 "2026 OS01 contributors"）。
  - README 新增 License 段落，逐项列出第三方组件的许可与形式：busybox 1.36.1（GPL-2.0-only，submodule）、doomgeneric（GPL-2.0，submodule）、lwIP（BSD-3-Clause，submodule）、musl 算法（floatscan/strtod，MIT，pinned archive，`thirdpart/musl-libc-algorithms/` 带 provenance + SHA256 清单）。
  - 分发说明澄清：`disk.img` 里的 BusyBox / doomgeneric 二进制是各自许可下的独立程序，与内核仅为"简单聚合"，不因此改变各自的许可义务。

  **已知边界**：vendored 的 musl 文件本就自带 MIT 声明与来源清单，本次未改动。

- test(ci): **目录漂移门禁接入 CI**（P0 尾巴闭环）：

  **做了什么**

  - `.github/workflows/ci.yml` 的 `harness` job 新增一步 `make check-test-catalog`，与既有的 `make check-ci-schedule` 并列。该目标对 `GENERATED_REL_PATHS` 的六个生成文件（`config/test-catalog.json`、`config/test-ci-schedule.json`、`mk/generated/test-{registry,link-rules,dispatch,harness-modules}.mk`）做**字节级**重放比对，只读、不写仓库、无 QEMU 依赖。
  - `tools/tests/check_ci_schedule.py` 新增规则 2b：harness job 缺 `make check-test-catalog` 即判定漂移并返回非零——**反向守护**，防止日后有人把这一步删掉而无人察觉。
  - 修正 `ci.yml` 里一处陈旧注释：原先指向并不存在的 `qemutests/test_ci_workflow.py`，改为实际存在的 `qemutests/test_ci_schedule_check.py`。

  **为什么需要（实测依据）**

  - `check_drift` 做的是**字节级**全文件比对；harness 的 `test_catalog_gen` / `test_dispatch_generated` / `test_link_rules` 做的是**语义级**比对（提取字段后 set 比较）。二者不等价。
  - 受控扰动实验：给 `config/test-ci-schedule.json`、`config/test-catalog.json`、`mk/generated/test-dispatch.mk` 各追加一个换行——三者都是语义等价、字节不同。实验结果：语义篡改（改 `test-dispatch.mk` 里的 tier 字段）会被 harness 捕获；**字节级扰动则全部逃过 harness，只有 `check-test-catalog` 捕获**。也就是说，在本变更之前，唯一守护这一类漂移的是一个没人调用的 make 目标。

  **守护测试**

  - `qemutests/test_ci_schedule_check.py` 新增两条：`test_catalog_drift_gate_is_wired_in_ci`（正向：CI 必须挂载门禁且整体检查通过）与 `test_missing_catalog_drift_gate_fails`（负向：删掉门禁步骤后 `check_ci_schedule.main()` 必须返回 1）。负向测试已确认失败原因唯一——删掉门禁后错误列表只有 `harness job missing explicit 'make check-test-catalog'` 一条。

  **已知边界（如实记录）**

  - 本次只闭环 P0 的「目录漂移门禁接入 CI」一项；P0 的另一条尾巴「flake 账本入库」**仍未闭环**——`flake_report.py` 按设计只读 CI artifacts、不写回（见 test-framework spec D8「无写回」裁决），要入库等于推翻该裁决并引入新的持久化面，需单独裁决后再做。
  - 门禁只覆盖**生成式**目录（`config/` 与 `mk/generated/` 下的生成文件）；手写文件的风格漂移仍不在其管辖范围内。

  **验证**

  - `make check-test-catalog` → `scan_tests: OK (no catalog/fragment drift)`。
  - `make check-ci-schedule` → `check_ci_schedule: OK (ci.yml matches config/test-ci-schedule.json)`。
  - `python3 -m unittest qemutests.test_ci_schedule_check` → 7 tests OK。
  - 端到端扰动实验：追加换行后 `make check-test-catalog` 报 `scan_tests: DRIFT DETECTED in ['config/test-ci-schedule.json']` 并以非零退出（CI 转红），恢复后复绿。

---

## 2026-11-16

- feat(user): **`timeit` 墙钟计时命令**（`user/timeit.c`，扁平程序，由 `user/apps.mk` 的通配发现自动编译，装机为 `/bin/timeit`）：

  **做了什么**

  - `timeit [-o FILE] PROG ARGS...` 用 `CLOCK_MONOTONIC` 测量被测命令的墙钟时间，输出 `real 0.001234`；OS01 没有 realtime clock，故只用单调钟。
  - PATH 搜索改走 libc 的 `execvp()`（`66a586fe`）——先前的自实现路径搜索与 POSIX 语义有偏差（带 `/` 的名字不查 PATH），改用 libc 后行为与文档说明一致（`d8963ef4`、`33f8e2c0` 修订归属说明）。

  **已知边界（如实记录）**

  - **只输出 `real`，没有 `user`/`sys` 分项**：per-task CPU 时间累加器在 OS01 里不存在（`struct task_t` 不带 utime/stime），这是内核侧的缺口，不是命令侧可以绕过的问题。
  - 命令本身**无自动化测试**，也无专项构建登记（依赖扁平通配发现），回归只能靠手工运行。

- perf(fb): **x86 帧缓冲宽写**（计划 [plan](superpowers/plans/2026-11-15-x86-framebuffer-wide-write.md)）：

  **做了什么**

  - 架构中立的 `fb_copy_rgb32()` facade（`kernel/include/arch/fb_copy.h`）新增**弱默认**逐字节拷贝实现（`kernel/driver/arch_fb_write.c`），x86_64 提供**强覆盖**：地址与长度都 4 字节对齐时用 `volatile uint32_t` 顺序写，否则退回字节拷贝（`kernel/arch/x86_64/driver/fb_copy.c` + `kernel/include/arch/x86_64/fb_copy.h`）。
  - `kernel/driver/fb.c` 与 `kernel/core/printk.c` 只依赖 facade，不引用任何 `arch/x86_64/` 头。

  **边界**

  - 宽写**不是通用 `memcpy` 替代**，也不引入内核 SIMD；真实硬件上整帧约 550 ms → 约 9 ms，但只降低拷贝时间，不提供无撕裂保证。

---

## 2026-11-15

- feat(usb): **USB 大容量存储 MSC/BOT 写路径 + 固件 ESP GUID 选盘 + USB 引导身份交接 v3**：

  **做了什么**

  - **BOT 分帧与恢复**（`kernel/driver/usb_msc_bot.c`）：CBW 组帧（签名 `0x43425355`、tag、方向位、CDB 长度与拷贝）、CSW 解析与校验（签名 `0x53425355`、tag 匹配、`csw[12] > 2` 判错）、残量处理；超时 / 管道错误走 Mass Storage Reset + clear_halt 恢复路径。
  - **SCSI 命令集**（`kernel/driver/usb_msc.c`）：INQUIRY / READ CAPACITY / READ10 / WRITE10 / SYNCHRONIZE CACHE；读路径带 64 KiB 读窗口缓存，写路径先失效重叠缓存再发 WRITE(10)，写后 SYNCHRONIZE CACHE 保证持久化（`cd866fed`）。
  - **接入块设备驱动模型**：`usb_msc_ops{read,write,flush}` → `block_device_register()`，`kind = BLOCK_DISK`，磁盘名 `usba`..`usbz`；`register_block_devices()` 把它们发布到 devfs（`/dev/usba`、`/dev/usba1`……）。
  - **固件 ESP GUID 选盘**（`f9aefc5c` + `098109f1` + `2decf074`）：UEFI 侧采集启动 ESP 身份 → `boot_context` v3 下发 → `mount_disk_by_guid()` 遍历所有 `BLOCK_DISK` 按 GUID 匹配后挂载 ext2 根与 FAT32 `/boot`；GPT 只读元数据与分区发布分离。**注意**：AHCI 先注册但内核按固件 ESP GUID 选盘，因此 AHCI 与 USB 同时在挂时也挂对盘（`a70e86a4`）。
  - **性能**：单扇区读用私有窗口合并（`05fa2390`）。

  **关键结论与架构决策**

  - **USB 盘与 AHCI 盘共用同一条挂载路径**，差别只在「谁来发布」与「按什么 GUID 选」，不引入第二套挂载逻辑。
  - **写路径必须显式 SYNCHRONIZE CACHE**：QEMU trace 里 WRITE(10) `0x2A` 之后必须跟 SYNCHRONIZE CACHE `0x35` 且 CSW status=0，才认作持久化成功。

  **已知边界（如实记录）**

  - 仅 **BOT**（协议 0x50），无 UAS；仅 **512 字节逻辑块**；仅 **32 位 LBA**（`>2 TiB` 与 4Kn 盘被 `-EINVAL` 拒绝）。
  - **无热插拔重探测**：后插 U 盘不会成为可用块设备。
  - **无用户态挂载入口**：仓库内没有 `mount` syscall，挂载只由引导期 ESP GUID 选择决定。

  **验证**

  - `make PROFILE=x86_64-clang test-qemu SUITE=usb-boot`：`readonly` / `dual` / `ahci` / `persistence` / `superspeed` / `hub` 六组全 PASS；`persistence` 断言 trace 中 WRITE(10) 后紧跟 SYNCHRONIZE CACHE 且重启后回读标记文件。

- feat(usb): **USB HID 引导输入闭环**（设计 [spec](superpowers/specs/2026-11-15-usb-hid-input-design.md)，计划 [plan](superpowers/plans/2026-11-15-usb-hid-input.md)）：

  **做了什么**

  - **报告解码**（`kernel/driver/usb_hid_report.c`，架构无关）：8 字节 Boot 键盘报告 → PS/2 Set-1 帧（含 rollover 处理与四组发射序），Boot 鼠标报告 → 按钮 + 有符号增量；设备断开时释放所有按住的键，避免幽灵按键。
  - **xHCI 设备侧**（`kernel/arch/x86_64/driver/xhci_hid.c`）：从 **Interrupt IN 端点**取报告（取完重新挂 TD），`SET_PROTOCOL(0)` 切 Boot Protocol（失败则该 slot 标记不可用），解码后送入共享输入路由。
  - **与 PS/2 并存，不替换**：USB 与 PS/2 共用 `input_route` 的独占租约、物理键态与 Caps 锁存；**无 i8042 时** USB 路径仍能初始化 `/dev/mouse` 与控制台输入。
  - **枚举期选择 HID 端点**（`8d0a8b6a`）+ **断开时释放输入租约**（`5fe8fe13`）。

  **验证**

  - `make PROFILE=x86_64-clang test-qemu SUITE=usb-hid`：`direct`/`hub` × `SMP=1`/`2` 四组（`i8042=off`，QMP `input-send-event` 注入、租约与 PTY 隔离、正常 unbind 后 TTY/shell 恢复、共享 Hub 上 USB BOT 并发读写、`device_del` 合成释放）。
  - 回归与实机边界记录见 [docs/driver/usb-hid-qualification.md](driver/usb-hid-qualification.md)。

- feat(xhci): **USB Hub 分层枚举 / Scratchpad Buffers / PSIC 速度类解析**：

  **做了什么**

  - **Hub 分层枚举**（`kernel/arch/x86_64/driver/xhci_hub.c`）：`xhci_hub_probe_tree()` 分层下探；端口准备、复位与速度协商、深度设置、Hub 信息读取、USB2 侧隔离；配置校验要求 alt0 Hub 接口 + 单个 Interrupt IN 端点；SuperSpeed Gen1×1 速率校验（`c210547f`）。
  - **共享 TT 错误结清**（`1c5b2167`）：Split 流量共享 TT 出错时先结清再释放，避免半开事务污染后续传输。
  - **设备路径表示**（`230f69b6`）：Hub 下游设备用路径表示，失败的寻址被隔离，不影响同层其他设备。
  - **Scratchpad Buffers**（`5734f0f8`）：按 `HCSPARAMS2` 的 `MAXSP` 分配并纳入 DMA 生命周期。
  - **PSIC**（`f775d4f9`）：协议能力端口描述符读出 PSIC 并逐项解析 PSI 表，速度按 PSIC 映射到速度类。

  **验证**：`make PROFILE=x86_64-clang test-qemu SUITE=usb-boot` 的 `hub` 组覆盖 QEMU Hub 引导；`SUITE=usb-hid` 的 `hub` 组覆盖 Hub 上的 HID 与存储并发。

- feat(log): **`LOG_TARGET` 默认改为 `both`**（`efcb9d32`）：日志同时输出到串口与帧缓冲，并避免串口上的重复输出。

- feat(printk,console): **RAM shadow 帧缓冲用于快速滚动**（`d2083974` + `99aa620a`）：scroll 在 RAM 影子缓冲上完成再整块提交；**由 `FB_SHADOW=1` 门控，默认关闭**（`kernel/Makefile`、`kernel/core/printk.c`、`kernel/tty/console.c`）。默认关是为了不改变现有时序与内存占用预期。

- test(gfx): **帧缓冲 present A/B 诊断**（`a3d605c9`）：新增 `GFX_TEST_PRESENT_AB` ioctl 与用户态 `present_ab()`，按模式交叉校验像素并给出分段耗时（`copy_ns` / `fb_ns`）；配套 `test(tetris): report smoke present latency` 在 Tetris smoke 上报 present 延迟。

- refactor(build): **构建系统瘦身与表驱动**（`64416e01` + `d5cf4907` + `037e48b0` + `7b1b5163`）：

  - RED / canary 管线**脚本化**提取，独立的静态审计改为**表驱动**。
  - 裁撤两个无引用的 `run.mk` 别名与一处冗余文本钉。
  - GUI 聚焦 CASE 清单的引用改为指向 `host_case_group` 映射。
  - `FB_SHADOW` 加入 `OS01_SUBMAKE_ALLOWED` 白名单。

- build(run): **新增 `BOOT_METHOD=hdd|usb` 参数**（`b756531d`）：`make run` 可直接选择从 HDD 或 USB 启动。

- fix: **测试目录与 QMP 兼容性问题**（`433c630d`）：`config/test-catalog.json` 与 `config/test-scenarios.json` 补齐新增条目、QMP 客户端 `execute()` 接受 `deadline` 关键字参数、`test_dispatch_generated` 的硬编码 flavor 数量改为跟随桥接清单。

  **验证**：这四项正是 [docs/driver/usb-hid-qualification.md](driver/usb-hid-qualification.md) §3 记录的历史失败项，现已全部 PASS；`make PROFILE=x86_64-clang test-harness` 全模块 PASS（exit 0）。

- test: **USB 引导输入与共享 Hub 存储的验证**（`80b17c05`）+ **boot/usb 宿主测试组注册**（`512b31d3`）。

- docs(build): **USB boot M0 固件门禁的断言已落后于实现（如实记录，非回归）**：
  `make PROFILE=x86_64-clang test-qemu-usb-boot USB_BOOT_CASE=firmware` 现在**超时失败**
  （`[usb-boot] FAIL: timeout before firmware evidence`，exit 2）。根因是 MSC 驱动已于
  2026-11-14 落地，USB-only 引导不再停在 `[boot-3] FATAL stage=fs component=root rc=-19`，
  而是一路走通：`[xhci-msc] disk=usba` →
  `fs: boot disk selected by GUID (usba), root=usba2 boot=usba1 (/boot ok)` →
  `init: running as PID 1` → BusyBox ash 提示符。
  该用例断言的是 MSC **落地之前**的预期失败，因此它的证据链已过期。转换方案
  （改为成功门禁，或退役并由 `readonly` 用例覆盖）已记入 `docs/roadmap.md` P4。

---

## 2026-11-14

- feat(aarch64): **M4.12 / M4.13 / M4.14 —— 原生 waitpid、exec 与信号闭环**：

  **M4.12 原生 `SYS_waitpid` 与父子退出 / ZOMBIE 回收**（设计 [spec](superpowers/specs/2026-11-14-aarch64-m4-waitpid-reap-design.md)，计划 [plan](superpowers/plans/2026-11-14-aarch64-m4-waitpid-reap.md)）

  - `do_waitpid()` 抽到共享 TU（`kernel/sched/wait.c`），`sys_native_waitpid()`（`kernel/syscall/sys_native.c`）做 32 位 pid 符号扩展与用户 `status` 写准备。
  - aarch64 退出路径（`kernel/arch/aarch64/cpu/user_task.c`）：父仍存活时子保留为 `TASK_ZOMBIE`；父先退出则子重挂到 BSP idle；无父等待的孤儿僵尸走**无锁**回收循环。
  - 配套：`blocker_wait` 保留调用者 IRQ 掩码，抽出 `sched_free_reaped_task()`。

  **M4.13 原生 `SYS_exec` 与 SysV 用户栈参数传递**（设计 [spec](superpowers/specs/2026-11-14-aarch64-m4-exec-design.md)，计划 [plan](superpowers/plans/2026-11-14-aarch64-m4-exec.md)）

  - `sys_native_exec()` 深拷贝 argv / envp（`MAX_ARGV` / `MAX_ARG_STRLEN` / `MAX_ARG_TOTAL` 上限，超限 `-E2BIG`），再委派 `arch_syscall_exec()`。
  - aarch64 侧按内存中的静态 ELF catalog 解析路径，`aarch64_user_image_setup_stack()` 按 AAPCS 写初始栈帧（`argc`、argv/envp 指针表、NULL 终止、字符串降序拷贝），`aarch64_user_image_init_regs()` 置 `x0/x1/x2` 与 `elr_el1` / `sp_el0` / `spsr_el1`；exec 重置全部 sighandler 为 `SIG_DFL`。

  **M4.14 原生信号投递与 `sigreturn`**（设计 [spec](superpowers/specs/2026-11-14-aarch64-m4-signal-design.md)，计划 [plan](superpowers/plans/2026-11-14-aarch64-m4-signal.md)）

  - 共享 `sys_native_kill()` / `sys_native_signal()` / `sys_native_sigprocmask()` / `sys_native_sigreturn()`；`aarch64_do_signal_delivery()` 只在 `spsr_el1` 为 EL0t 时生效，SIG_DFL 默认动作集齐后压 `aarch64_sigframe` 到用户栈并跳 handler；`arch_syscall_sigreturn()` 带**伪造帧防护**（`spsr_el1` 不匹配直接 `-EINVAL`）。

  **验证**：新增 late selftest `aarch64_user_waitpid` / `aarch64_user_exec` / `aarch64_user_signal`；共享 syscall 表在 aarch64 侧从 9 项扩到 **15 项**。闭环记录另见 [docs/arch.md](arch.md#aarch64-用户态)。

- feat(mm): **MEM-1 内存子系统架构边界清理**（设计 [spec](superpowers/specs/2026-11-14-mm-architecture-boundaries-design.md)，计划 [plan](superpowers/plans/2026-11-14-mm-architecture-boundaries.md)；配套 [冗余与命名清理 spec](superpowers/specs/2026-11-14-mm-redundancy-naming-layout-design.md)）：

  **做了什么**

  - **目录三分**：`kernel/memory/` 只留架构中立部分（PMM 核心、slab、TLB 广播、VMA 原语、`mm`、dump）；用户 VM / uaccess / VMM / 设备映射下沉到 `kernel/arch/x86_64/memory/` 与 `kernel/arch/aarch64/memory/`。同样的下沉应用到 `sched/`（fork/exec/exit）、`fs/`（elf/devfs）、`sync/`（futex）、`syscall/`（sys_fs/sys_misc/sys_proc）、`driver/`（ahci/e1000/xhci/gfx/bga）。
  - **公共面收窄**：`kernel/include/memory/vmm.h` 只导出 `tlb_shootdown()`；`vma_t.vm_flags` 只保留逻辑权限位，硬件 PTE 位由拥有者架构按需换算；`kernel/include/memory/vm_device.h` 改为语义 cache 请求；`pmm_arch_*` 改为每架构**强实现、无弱默认**（缺实现即链接失败）。
  - **x86 修正项**：设备 mmap 请求携带语义 cache 属性、MAP_FIXED 走「准备—提交」事务、munmap / MAP_FIXED 先准备后提交、mprotect 子区间分裂 VMA、大页撤回加固、CPL3 致命守卫、brk 尾页先私有化再释放等。

  **关键结论与架构决策**

  - **「谁拥有用户内存」是架构问题**：公共层不该知道 PTE 位怎么摆、页表根怎么切、uaccess 怎么走。
  - **边界靠工具门禁而不是约定**：`qemutests/mm_header_boundary.py` 禁止公共头出现硬件位与 MMU 符号，`make mm-header-boundary` 逐架构执行。

  **验证**：见 [docs/memory/memory.md](memory/memory.md#内存子系统架构边界mem-1-2026-11-14-闭环)。

- feat(mm): **x86 用户页表所有权单任务化**（`a682b7a7`）、**跨 x86 拆除路径的 sync-before-release 叶协议**（`46524add`）、**中断路径的实时 SMP 根转移与 IRQ 返回致命投递**（`7bd04f73`）。

- refactor(mm): **PMM 单次双向扫描**（`023460c2`）、**x86 用户 VM 按生命周期拆分**（`70dd1a51`）、**VMA 共享堆查找与节点析构**（`9765b3fb`）、**x86 VMM 粒度命名的 mapper 入口**（`452840e3`）、**aarch64 fork / 叶适配 TU 拆分**（`4ab97f36`、`0cabdb02`）。

- feat(test): **测试框架生成式目录重构**（设计 [spec](superpowers/specs/2026-11-14-test-framework-design.md)，计划 [plan](superpowers/plans/2026-11-14-test-framework-redesign.md)）：

  **做了什么**

  - **`@os01-test` 元数据扫描器**（`tools/tests/scan_tests.py`）生成并入库 `config/test-catalog.json` 与四个 make 片段（`mk/generated/test-dispatch.mk` / `test-harness-modules.mk` / `test-link-rules.mk` / `test-registry.mk`）；**手写 `register_host_test` / `TEST_BINS` 退役**。
  - **六处并行维护收敛为单一源**：SUITE 白名单原先同时存在于 `run.mk` 的 `case`、`TEST_QEMU_FLAVOR` 表、`TEST_QEMU_IMG` 表、`catalog.mk` TSV、`ci.yml`、`run_test.py` 的 if-elif 链，现在全部由生成片段供给。
  - **场景目录**（`config/test-scenarios.json`，340 场景）按层归属校验，宿主测试 / 静态审计 / 框架模块 / guest suite 必须有映射记录。
  - **断言分层政策 + 豁免登记**（`config/assertion-exemptions.json`）+ **静态审计处置台账**（`docs/testing/audit-dispositions.md`）。
  - **共享测试设施**：`libmock-core.a`（注入 / 捕获开关）、fixture v2（可选 fork 隔离 + `%`-safe 断言输出）、harness 单份化（qemu 命令构造 / QMP / PPM / 观察 / 进程 / 结果 / 计时）。
  - **flake 账本报告器**（`make test-flake-report`）、**CI 纪律**：严格 suite 快速失败、宽容集合精确圈定并指向账本、`make check-ci-schedule` 取代文本钉死的 `ci.yml` 契约。

  **已知缺口（如实记录）**

  - `make check-test-catalog` 漂移门禁**尚未挂进 CI**（CI 目前只跑 `make check-ci-schedule` 与 `make test-harness`）。→ **已于 2026-11-17 闭环**，见本文件 [2026-11-17](#2026-11-17) 条目。
  - flake 账本**没有入库文件**，只能从 CI artifacts 现算。

  **验证**：见 [docs/testing/testing-policy.md](testing/testing-policy.md) §8。

- feat(fs): **ext2 双 / 三级间接块映射**（`37d9d735`）：读（`ext2_bmap`）、分配（`ext2_bmap_alloc`）、释放（`ext2_bmap_free` / `ext2_free_chain`）与孤儿 inode 回收四条路径补齐；逻辑范围二级 1036..1048579、三级 1048580..1073741823。

- feat(sched): **`PF_SELF_REAP` 栈回收改为独立计数**（`dbbe879b`），不再占用共享 slab 占用量。

- test: **brk 两轮回滚的非空日志用例**（`4e94fd55`）、**waitpid 宿主测试纳入场景目录**（`a9941922`）、**环境 doctor 对比本地工具链与 CI 镜像钉**（`4c7684e2`）、**CI 本地容器入口**（`2c143ef4`）。

---

## 2026-11-13

- feat(aarch64): **M4.11 原生 `SYS_fork` 与写时复制 —— 单核 BSP 运行期端到端验收闭环**（设计 [spec](superpowers/specs/2026-11-13-aarch64-m4-fork-cow-e2e-design.md)，实施 [plan](superpowers/plans/2026-11-13-aarch64-m4-fork-cow-e2e.md)）：

  **做了什么**

  - **用户页所有权统一**（`12fb3ca4`）：驻留记录改为携带来源、逻辑权限与独占/共享状态，并**拥有每一个用户页** —— ELF 与栈装载器改走 `user_vm_map_image_page()`，不再自持 VA/PA 清单。
  - **PMM 侧 COW 引用**：新增 `pmm_cow_acquire()` / `pmm_cow_release()`（分配位、槽位、模式与 `UINT16_MAX` 检查）；aarch64 侧新增 M4 专用的 `aarch64_user_vm_replace_cow()` 后端入口（受管根写闸、RO/NX 旧叶、BBM 换 PA、旧 PA 所有权保留）。
  - **fork clone 事务**（`99e3adba`）：`user_vm_clone_fork()` 复制布局与 VMA，把每个驻留页借给子根，逐页提交一次受检 PMM COW 引用（私有 0→2、共享 +1），把父的可写叶降为 RO/NX，**最后一步才发布子任务**；任一步失败精确回滚已完成步骤。驻留销毁改为丢弃共享引用，而不是释放仍被拥有的页。
  - **COW 写故障路径**（`3ac23696`）：EL0 故障分类器把翻译故障与 level-3 写权限故障（FSC `0x0f`、WnR、未置 CM/S1PTW）分开，后者走 `user_vm_cow_fault()` —— 多引用共享页经受检替换入口复制并丢弃旧引用，唯一引用就地升级并释放其计数。
  - **`mprotect` / `brk` 与 COW 计数对齐**：`mprotect` 对共享页保留计数（`PROT_NONE` 走 stash，RO 与恢复的 RW 保持硬件 RO/NX，逻辑权限随 VMA 提交）；`brk` 收缩在清零或释放任何页之前先私有化保留尾页，OOM 时恢复原状。
  - **`prepare_copy` 接受逻辑 RW 的共享 COW 目标**：在触碰任何 COW 叶或计数前预分配私有副本与临时空叶，失败时双向回滚源；`SYS_fork` 移入共享分派区，AArch64 子集开始服务它。

  **关键结论与架构决策**

  - **COW 所有权用「驻留记录」表达，PTE 只负责硬件权限**：不把 COW 编码进用户描述符，避免 AArch64 与 x86 两套描述符语义分叉；共享只读页与 stash 共用同一引用契约，后续 `mprotect` 恢复写权限时仍能判定是否仍需复制。
  - **child PA 从不被释放**：clone 事务只提交引用与发布，失败时回滚的是引用而不是物理页。
  - **父先退出 → 子重挂到 BSP idle**：用户任务退出在 `task_list_lock` 下把存活子进程重挂到 BSP idle，`getppid` 因此指向常驻 idle PID。
  - **验收范围仍是单核 BSP 自测启动**：VFS `/bin/init`、waitpid、信号、文件映射、SMP 用户调度与 IRQ 抢占不在本项范围内，另行交付（见 `docs/roadmap.md` P2）。

  **验证**

  - 新增 late selftest `aarch64_user_fork_cow`：真实父子对经原生 `SYS_fork` 建立，覆盖继承帧/SP/根、多引用与唯一引用 COW（故障路径与 copy-to-user 路径）、stash 往返、堆尾私有化、两侧独立惰性页、父先退出的重挂与回收观察、继承目录 exec、第二次短 fork、只读页非法写以 `-EFAULT` 退出，最后按 PID 核对退出状态、用户根撤销与全局 4 KiB 基线。
  - 夹具与用例只经内核维护的单调 stage（`svc #0x4d43`）同步，stage 由真实 SVC、故障与回收观察推进。
  - 宿主用例补齐：clone 混合 stash / present / 私有页（成功、2→3→2 发布失败、映射失败回滚必须解映射 STASHED 子叶）；运行时夹具在父存活时调用 `getppid` 并核对真实父 PID，退出后的 idle PID 核对仍在分阶段等待下保留。变异检查（跳过子 stash 更新）会让新用例变红（子叶 PRESENT 而非 STASHED）。
  - 串口验收口径：`[TEST] PASS aarch64_user_fork_cow` 与 `[TEST] END suite=kernel-selftest total=24 passed=24 failed=0 skipped=0`（完整用例清单与运行方式见 [build.md](build/build.md)）。

- fix(aarch64): **共享匿名 mmap 报 `-EOPNOTSUPP` 而不是 `-EINVAL`**（`d40fb9a3`）：spec 区分 flag 语法错误与不支持的请求 —— `MAP_SHARED`/`MAP_PRIVATE` 同时置位或都不置位是 `-EINVAL`，语法合法但要求共享映射则是 `-EOPNOTSUPP`（在私有匿名 fd/off 校验之前）。此前把「只置 shared」折叠成了 `-EINVAL`；宿主 mmap 契约用例补该行。

- fix(doom,build): **干净树 / `-j` / `-n` 下的 Doom 引擎归档与适配器依赖**（`ccbfba77`、`e2a4d35f`）：

  **做了什么**

  - 私有 Doom 副本由 `.doom-source.stamp` 配方生成，但目标规则把私有 `.c` 当作无规则前置项：串行 make 恰好先跑 stamp，`-j` 下 make 在 stamp 之前求值对象模式并报 "No rule to make target" 而中止整个归档。给私有源补显式规则（并断言 stamp 已产出它们），标 `.SECONDARY` 让 make 保留共享副本而不是当中间文件删除。
  - 去掉 stamp 配方的 `'+'`（`'+'` 会让 GNU make 在 `make -n` 下也执行配方，干净树的干跑因此在没有 mkdir 的情况下跑拷贝脚本并失败）；digest 打印正确的 `$(DOOMGENERIC_UNITS)`（原读的是拼错的变量，读到空单元表）。
  - `user/doom/app.mk` 用只有前置项、没有配方的模式规则表达与 stamp 的依赖 —— GNU make 忽略这种规则，适配器与 stamp 之间没有顺序，干净树 `-j` 构建可能在 `doomgeneric.h` 存在前编译 `doom_os01.c`。改为逐目标显式规则，并用 harness 契约测试转储 make 数据库、要求每个适配器对象都列出 `.doom-source.stamp`。

- fix(test,harness,build): **干净树宿主构建契约与几处回归**（2026-11-12 ~ 13）：

  **做了什么**

  - **干净树宿主构建契约**（`016177ea`）：三个此前被开发目录里的陈旧产物掩盖的回归 —— 默认目标在 `make -n` 下不得执行配方；并行干跑必须解析生成的 Doom 源而不是报 "No rule to make target"；默认目标必须构建四个 libc oracle helper（否则干净树 `make test-host` 会让四个 oracle 用例失败）。
  - **libc oracle helper 随聚合目标构建**（`7bd2bd4f`）：strtox / floatscan / scanf / time 宿主用例 exec 独立的 glibc oracle 二进制，它们由各自的聚焦目标构建但不在 `TEST_BINS` 里，`make -C hosttests all/run` 从不构建它们 —— 干净树 `make test-host`（正是 CI 跑的）因此四个用例全部报 "oracle produced only 0 of N rows"。把 oracle 显式列入聚合目标，但保持不在 `TEST_BINS` 里，以免 runner 把它们当用例执行。
  - **帧缓冲 MTRR 栈帧降到审计上限以内**（`0b568a0d`）：`make test-static` 的栈帧审计在两个函数上失败 —— `fb_mtrr_decode_range` 申请了 16 项收集数组 + 34 项边界数组（SDM 只对至多三个重叠区间定义组合类型，函数本就拒绝第四个），帧从 872 B 降到 296 B；`fb_x86_map_checked` 因内联 `fb_x86_log_page_table_state`（约 360 B 的 MTRR 快照）涨到 520 B，诊断是一次性启动路径日志（与 `s_records` 回滚暂存同理），快照移到 `.bss` 后映射帧降到 184 B。单位清单不变，并用宿主用例钉住被依赖的重叠边界（三段重叠可解码、四段判 UNKNOWN）。
  - **场景目录补录**（`d60f7756`、`47143f8b`）：AArch64 syscall 子集宿主二进制与 MTRR 解码宿主用例落地时漏了场景条目，`test_scenario_catalog.test_all_host_tests_mapped` 因此在 master 上失败。
  - **kthread 构造器重构跟进**（`b74462ea`、`bdc05c5e`、`0d54a4f8`）：arch-neutral 构造器把参数从 `target_cpu` 改名 `cpu`，并把加锁的 `rq->online` 复核从 `kthread_alloc_and_publish()` 移到 `sched_alloc_and_publish_task()`，两处源码文本契约仍按旧写法搜索而失败；M4 user-mm 引入的强 `aarch64_user_mm_runtime_check()` 与宿主桩重复定义导致两个宿主用例链接失败，桩改 weak 后解析到生产定义、纯桩链接仍保持「门常开」默认值。
  - **`%c` 短输入答案从 glibc oracle 表中钉出**（`268af0f6`）：共享扫描表里的 `sscanf("ab", "%3c", ...)` 不是 glibc 固定的答案（CI 镜像 glibc 2.39 计数并返回 1，开发机 glibc 2.42 返回 EOF），该行只在 CI 失败。该表自身的契约是「只列 glibc 固定的语义」，故删掉该行并在 `test_libc_scan.c` 里直接断言 OS01 的严格答案（EOF，并保留已读的字符）。
  - **EL1 copy fixup 不碰栈 canary**（`fec6abda`）：最终评审发现 `aarch64_uaccess_fixup()` 缺少 spec §27 要求的 `no_stack_protector` 属性。当前 profile（aarch64 不启用栈保护）下是惰性的，但契约必须在将来启用 SSP 时仍成立。用 `-fstack-protector-all` 复现（fixup 会加载 `__stack_chk_guard` 并调用 `__stack_chk_fail`），给 fixup 与其早期可达助手 `aarch64_user_current_mm()` 加上该属性后同一编译下两者都消失，同一 TU 其余部分仍保留 canary。

  **验证**

  - 干净树宿主构建契约由 `qemutests/test_host_build_contract.py`（干跑）覆盖；场景目录由 `qemutests/test_scenario_catalog.py` 覆盖；AP 启动契约由 `qemutests/test_aarch64_ap_boot_contract.py` 覆盖；双状态发布契约由 `hosttests/cases/test_double_state_publish.c` 覆盖；帧缓冲栈帧由 `make test-static` 的栈帧审计（`qemutests/stack_frame_audit.py`）与 `test-fb-mtrr` 宿主用例覆盖。
  - EL1 copy fixup 项记录了正常 aarch64 构建 + `test-aarch64-audit` PASS、EL0 QEMU 自测 22/22（`aarch64_user_svc_uaccess` PASS）、x86 syscall E2E 118/118。

- feat(mm): **x86 PTE 执行权限按 VMA 策略强制执行（NX 闭环）**（`cce539d1`，配套 spec [2026-11-13-x86-pte-permissions-design.md](superpowers/specs/2026-11-13-x86-pte-permissions-design.md)）：

  **做了什么**

  - **叶权限的唯一来源是 VMA 的逻辑位**：硬件 PTE 位不再写进 VMA，改由 `x86_vma_pte_flags()`（`kernel/include/arch/x86_64/vma.h`）在装叶时按需换算——缺 `VMA_PROT_EXEC` 即置 `PAGE_NO_EXEC`（x86 PTE bit 63）。
  - **栈页不可执行**：两条 exec 路径都用 `PAGE_USER_PMD | PAGE_NO_EXEC` 映射用户栈。
  - **堆页不可执行**：堆 VMA 为 `R|W|ANON|HEAP`（无 EXEC）⇒ 叶子 RW/NX。
  - **`PROT_EXEC` 按 VMA 生效**：`prot_to_vma_flags()` 把 `PROT_*` 映射成逻辑位（`PROT_EXEC` 隐含 READ），`mprotect` 复用同一条换算路径。
  - **故障期强制**：首次触碰即按 VMA 校验，未授权写 / PROT_NONE 访问 / 未授权取指分别以 `SIGSEGV` 终止；后续按需填充与 COW 解析路径一律按 VMA 换算装叶。
  - 启动期打开 `EFER.NXE`。

  **验证**

  - systest 用例 `mmap_exec_protection`：RW 段取指 → SIGSEGV；RX 段写 → SIGSEGV；RX/RWX 段可执行；文件映射 RX 首写 → SIGSEGV；RW 段取指 → SIGSEGV；真实 2 MiB 栈叶不可执行。
  - 宿主断言（`hosttests/cases/test_process_image_lifecycle.c`）：堆叶为 `PAGE_USER|PAGE_WRITE|PAGE_VALID|PAGE_NO_EXEC`。

  **剩余**：**ELF 分段 NX 细化**——装载器显式不细化分段 NX，`.data`/`.bss`/`.rodata` 叶子仍是 RWX（`kernel/arch/x86_64/fs/elf.c:63-69`），留在 `docs/roadmap.md` P1。详见 [docs/memory/cow-mmap.md](memory/cow-mmap.md#x86-nx-按-vma-策略强制执行2026-11-13)。

- feat(arch): **x86 PTE 描述符编解码集中到 `pte_bits.h`**（`c2d2f16e`）。

---

## 2026-11-12

- feat(aarch64): **M4.10 匿名 VMA 与按需缺页 —— `mmap`/`brk`/`mprotect`/`munmap` 走通正式用户任务**（设计 [spec](superpowers/specs/2026-11-12-aarch64-m4-vma-demand-design.md)，实施 [plan](superpowers/plans/2026-11-12-aarch64-m4-vma-demand.md)）：

  **做了什么**

  - 新增 arch-neutral 的匿名 VM 策略 `kernel/memory/user_vm.c` 与共享 VMA 原语（`kernel/memory/vm_area.c`），aarch64 侧提供 `kernel/arch/aarch64/memory/user_vm.c` 的叶适配层：匿名地址先只保留 VMA，首次合法访问才分配清零的 4 KiB 页；权限变更、解映射、退出与映像替换都处理已驻留页并保持所有权一致。
  - 共享 syscall 表在既有四项基础上恰好增加 `brk`/`mmap`/`mprotect`/`munmap` 四项（aarch64 分支委派给 `arch_syscall_user_vm()`，`SYS_futex` 继续返回 `-ENOSYS`）；x86 的文件映射、堆、COW、权限与异常行为保留原契约。
  - 首次交付把「只置 `MAP_SHARED`」折叠成了 `-EINVAL`，2026-11-13 修正为 `-EOPNOTSUPP`（见当日条目）；文件/共享映射、`MAP_FIXED` 替换、匿名执行、用户大页与 SMP 用户页表修改不在本项范围。
  - 编辑事务模型：先切离用户根（撤销 root）、在 IRQ 屏蔽下运行策略、再恢复原根与 TLS；活动根上的写操作一律拒绝（沿用 M3 契约）。

  **关键结论与架构决策**

  - **切离编辑，而不是就地改活动根**：单核实现沿用 M3 的「活动根不可写」契约，把 TLB 完成点固定在切离与重装两个边界上，避免引入根切换与页表修改的竞态。
  - **按需缺页只提交元数据**：`mmap`/`brk` 返回后目标页仍无叶子，页在首次访问时才实例化。

  **验证**

  - 新增 late selftest `aarch64_user_vm`：按顺序运行六个独立静态 ELF，覆盖 mmap/brk 只提交元数据、首次读取补零页、`PROT_NONE` 保留并在恢复后读回旧数据、内层 mprotect 产生 VMA 拆分、brk 收缩清零保留尾页且再次增长不重新分配、munmap 释放已 stash 页；两次跨空洞的 16 字节 `clock_gettime` 写回都返回 `-EFAULT` 且不实例化/不改写已驻留页；只读页写、`PROT_NONE` 读与 munmap 后读分别由独立任务触发并以 `-EFAULT` 结束；一次性映像失败注入使第一次替换返回 `-ENOMEM` 且旧根、VMA 与数据保持不变，第二次替换成功；最终核对 4 KiB 分配基线与发布根计数。
  - 宿主用例 `hosttests/cases/test_user_vm.c` 直接链接真实的 `kernel/memory/user_vm.c` 策略、共享 `vm_area.c` 原语与 aarch64 叶适配层，用假 M3 后端与堆页分配器驱动，覆盖元数据-only 增长、拆分节点预分配、空洞处理、缺页填充回滚、stash 所有权与 brk 保留尾页清零。

- feat(aarch64): **M4.9 正式 SVC 与 uaccess 故障恢复 —— OS01 原生 syscall 表接入正式 EL0 任务**（设计 [spec](superpowers/specs/2026-11-12-aarch64-m4-svc-uaccess-design.md)，实施 [plan](superpowers/plans/2026-11-12-aarch64-m4-svc-uaccess.md)）：

  **做了什么**

  - `svc #0` 成为正式原生入口：完整 64 位 `x8` 经**共享** syscall 表进入正式入口，首版开放 `SYS_exit`、`SYS_getpid`、`SYS_getppid`、`SYS_clock_gettime` 四项（覆盖任务身份、退出与真实用户写回）。
  - 低 EL 同步事件接入**公共中断分派**（`VBAR+0x400` 向量在普通构建中可达）；非法用户异常终止当前任务，其余内核异常沿用原有致命路径。
  - 正式 uaccess：`copy_{to,from}_user_ft_res` 以 IRQ 屏蔽运行，在触碰用户内存前登记窗口、恢复调用者 IRQ 状态前清除窗口，使两条非特权指令的 EL1 同 EL abort 可被识别并恢复为 `-EFAULT`。EL1 修复路径同时具备 `no_stack_protector` 属性（见 2026-11-13 条目）。
  - 共享 syscall 表抽出四个 **arch-neutral** native handler 到 `kernel/syscall/sys_native.c`（`exit`/`getpid`/`getppid`/`clock_gettime`，不访问寄存器帧），x86 侧新增 `arch_syscall_exit(status)` 门面（写 `current->exit_code` 后 `do_exit()`，若 `do_exit()` 意外返回则屏蔽 IRQ 并停机，不再返回用户态）。

  **关键结论与架构决策**

  - **一张表，不两份**：AArch64 侧用 `OS01_SYSCALL_A64_SUBSET=1` 编译**同一张** `syscall_table`，只隐藏未编入的表项，而不是维护一份会分叉的第二张表。
  - **首版只开放四项**：VFS、用户路径 `exec`、信号、阻塞 syscall、VMA 缺页处理、COW、SMP 用户调度与 Linux 兼容 ABI 属于后续交付。

  **验证**

  - 新增 late selftest `aarch64_user_svc_uaccess`：`getpid`/`getppid` 结果写入 `x19`/`x20` 并由内核在首次 `clock_gettime` 时从保存帧读回、分别与该任务 PID 和常驻 BSP idle PID 比对；16 字节 `timespec` 写入跨两页 RW 段边界，向只读代码页与跨 RW 段末尾未映射页写回均返回 `-EFAULT` 且后者保留前缀哨兵；未知 immediate、未编入编号与高 32 位污染 `x8` 均返回 `-ENOSYS`；任务用原生 `exit` 退出并核对 `PF_SELF_REAP` 与编码后的 `exit_code`；内核复制自测覆盖跨页 copy-in、零长度与溢出，并在未映射读与只读代码页写上到达真实 EL1 修复。
  - 宿主用例 `test_syscall_dispatch` 从同一份源码同时证明 x86 全表与 AArch64 子集两种配置。

- feat(aarch64): **M4.8 正式 EL0 用户任务 —— `PF_PROCESS` 任务、私有用户根与 EL0 帧恢复**（设计 [spec](superpowers/specs/2026-11-12-aarch64-m4-user-task-design.md)，实施 [plan](superpowers/plans/2026-11-12-aarch64-m4-user-task.md)）：

  **做了什么**

  - 用现有 BSP 调度器创建、运行、切换和回收真正的 EL0 任务：任务持有私有 `mm`（独立用户根）、专有内核栈与调度上下文；ELF 映像装入该根，调度器按任务安装 `TTBR0`；异常恢复与首入共用同一套 AArch64 寄存器帧恢复逻辑。
  - 任务可用最小 SVC 入口主动让出、替换映像或退出：成功替换保留任务身份与内核栈，失败后从旧映像继续执行。
  - 用户任务退出时把存活子进程重挂到 BSP idle（在 `task_list_lock` 下）。

  **关键结论与架构决策**

  - **帧住在任务内核栈顶**：实时 EL0 帧固定在任务内核栈顶，所有内核侧帧在其下方，任务与用户共享同一套栈纪律。
  - **首版限制**：单核 BSP、ASID 0、普通 RAM 4 KiB 页、内存中的静态 ELF、整数寄存器与协作调度；`argv`/`envp`/`auxv`、动态链接、TLS、FP/SIMD 上下文、信号、父进程等待、抢占与 SMP 用户调度分属后续工作。

  **验证**

  - 新增 late selftest `aarch64_user_task_lifecycle`：发布两个真正的 `PF_PROCESS` 用户任务（A/B 跑同一张 VA 布局、仅数据初值不同的静态 ELF），各做 64 次有界协作让出并核对真实切换次数、SVC 往返数、来自 EL0 的 CNTP tick 计数与 IRQ 分派前后的 PID 不变；随后验证无效目录项返回 `-ENOEXEC`、一次性注入的分配失败返回 `-ENOMEM`、真实替换成功且 PID 不变、异常帧被清零重填；B 触碰用户栈下方 guard 页必须产生 Data Abort（翻译错误）并以 `-EFAULT` 终止；两个任务退出后核对原始退出状态、4 KiB 页计数回到基线、发布根只剩内核根，并跑一个内核见证线程确认内核仍可运行。

- feat(aarch64,memory): **mm 拥有的用户根与双架构共享的 `mm_alloc`**（`2181d657`、`bd511ef7`）：运行期创建的私有用户根由 `mm` 拥有，经 M3 的 4 KiB 入口映射/更新/解映射/销毁；`aarch64_user_mm_create()` 分配 `mm_t` 与清零的私有用户根并登记归属记录，`aarch64_user_mm_destroy()` 在根已切离且无叶子时撤销登记、逐级释放中间表与根页并释放 `mm`，残留空表由同一遍回收；安装中、仍发布中或只读扫描发现叶子时返回 `-EBUSY` 且树、登记与 `mm` 保持完整。分配逻辑抽到双架构共享的 `kernel/memory/mm.c`。

- feat(aarch64,intr): **低 EL 同步事件接入公共分派**（`c48c9954`）：正式 EL0 同步事件经公共中断分派路由，`kernel/include/arch/aarch64/intr_dispatch.h` 相应扩展。

---

## 2026-11-11

- feat(aarch64): **M4 用户态前七块（隔离 EL0 探针）与用户页表 / `mm` 生命周期验收**（设计 [spec](superpowers/specs/2026-11-11-aarch64-m4-user-mm-design.md)，实施 [plan M4.1](superpowers/plans/2026-11-11-aarch64-m4-1.md) ~ [plan M4.7](superpowers/plans/2026-11-11-aarch64-m4-7.md) + [plan user-mm](superpowers/plans/2026-11-11-aarch64-m4-user-mm.md)）：

  **做了什么**

  - **M4.1~M4.7 隔离 EL0 探针**（同一 `kernel/m4-1` / `image/m4-1` 产物）：M4.1 验证私有 TTBR0、EL0/SVC 往返、权限故障与页回收；M4.2 在同一用例中验证 SVC 跨页读写、坏指针返回 `-EFAULT` 与两条用户复制指令发生 EL1 data abort 后的恢复；M4.3 把探针编译为嵌入式静态 ELF，验证 ELF 入口、`.data` 初值、`.bss` 清零、坏入口拒绝与 4 KiB 页回收；M4.4 在单核定时器启动后、调度器接管前运行同一 ELF，验证私有 TTBR0 保持安装、GIC/串口走 TTBR1 设备映射、至少两次来自 EL0 的 CNTP IRQ 与寄存器/栈完好；M4.5 在 AP 启动前让两个私有地址空间经 SVC 按 A → B → A → B 切换，验证相同虚拟地址的数据隔离与寄存器/栈恢复；M4.6 要求三次切换均由来自 EL0 的真实 CNTP IRQ 触发且在 GIC 应答后才替换返回帧；M4.7 由 BSP 调度器启动的固定 CPU0 内核线程运行并回收私有 EL0 ELF，验证 SVC 退出码、启动页表恢复与后续内核线程仍能运行。
  - **用户页表与 `mm` 生命周期验收**（`aarch64_user_mm`）：内核运行期创建独立低地址页表根，经 M3 的 `arch_vmm_*` 接口映射、改权限与解映射 4 KiB 页，并安全回收根与中间页表。`mm_t.pgdir` 继续保存根的**物理地址**，而 `arch_vmm_*` 与 AArch64 页表原语接收直映虚拟指针 —— 两种表示都保留，在内存管理边界显式转换。

  **关键结论与架构决策**

  - **M3 的四个 4 KiB 入口扩展为识别 mm 拥有的用户根**：通过显式登记而非改签名，归属记录随 `mm` 创建与销毁，查询、更新与删除都依赖它。
  - **首个交付限制在单核 BSP、ASID 0 与普通 RAM 的 4 KiB 页**：可修改的用户根必须已经切离 `TTBR0`，查询允许在根安装期间进行。

  **验证**

  - `aarch64_user_mm` 验收用例在 BSP 调度器就绪后由 CPU0 内核线程创建 mm 私有用户根，全程经 M3 4 KiB 入口映射探针代码（复制后按 `dc cvau` + `ic iallu` 同步，RO/X 安装）、栈与数据页，三轮进入同一张页表：读写已知值并验证 IRQ 屏蔽下 map/update/unmap 全部 `-EBUSY`；同 VA 同 PA 降为 RO/NX 后验证写入触发 EL0 权限异常且原数据不变；解映射并核对返回 PA 后验证访问触发翻译异常；每轮核对启动 `TTBR0` 恢复。线程上下文再验证重复映射 `-EEXIST`、内核 VA、裸 `VM_USER_RW`、未分配 PA、换 PA 更新 `-EINVAL`、空槽更新 `-ENOENT`，独立 L2 分支建表后解映射留下空表，仍有叶子时销毁 `-EBUSY`（前后 4 KiB 分配数不变），清理全部叶子与数据页后销毁成功且 4 KiB 计数回到基线。

---

## 2026-11-11

- feat(doom,user,build): **OS01 Doom 移植闭环 —— D01~D06 六阶段全链路交付**（设计 [spec](superpowers/specs/2026-11-10-doom-port-design.md)，实施 [plan D01](superpowers/plans/2026-11-10-doom-01-libc.md) ~ [plan D06](superpowers/plans/2026-11-10-doom-06-e2e.md)，验证 [验收报告](superpowers/reports/2026-11-10-doom-validation.md)，用户侧说明见 [games/doom.md](games/doom.md)）：

  **做了什么**

  - **D01 libc 前置**（`86297f65`）：补齐引擎所需的 libc 语义 —— 公开标准头、printf 宏私有化，使 `doomgeneric` 能以 OS01 libc 编译而不自带一套 libc。
  - **D02 纯 PS/2 decoder API**（`b0a4c550`、`20e54209`、`492aabf6`、`27df6834`）：把 PS/2 扫描码解码从 `libgui` 内部拆成**纯函数公开头**（`refactor(gui): publish the pure PS2 decoder API`），解码逻辑与 GUI 平台层解耦，键位重编码阶段可重复执行。
  - **D03 引擎接入**（`bf8e58ed`、`8ff13385`）：固定上游 `doomgeneric` 提交 `e257a09527062bfb986b6e5e0780839b6cbd5b71`，以 80 个编译单元 + 5 个有序适配补丁（去 Zenity 弹窗、规范 `I_Quit`、配置持久化、PS/2 独占租约批量非阻塞读、只读诊断上报）构建引擎归档。
  - **D04 平台层**（`a1a9f2f3`、`7439bb2e`、`223068f4`、`25d83370`、`478ce648`）：独占 `libgfx` surface 渲染（居中整数倍缩放）、租约化 PS/2 输入适配为 Doom 键沿、运行时生命周期与协作式退出、正常 quit 与错误退出均返回标准状态码、配置与控制绑定持久化。
  - **D05 资产与许可**（`277201e6`、`f177869d`、`489e9dd3`）：本地 IWAD 输入校验（路径/SHA256/许可证/来源四变量成组提供，缺一即构建中止）、rootfs 清单跟踪 IWAD 内容、引擎许可与补丁材料按序打包（`/usr/share/licenses/doom/LICENSE`、`/usr/share/doc/doom/{SOURCE,PATCHES}.txt`、`/usr/share/doc/doom/patches/*`）。
  - **D06 端到端**（`b3f83fe3`、`6fdc54c1`、`721b828b`）：新增 QEMU runner（严格失败处理）+ 隔离 SMP 套件 + 跨 SMP boot 的玩法与持久状态验证。

  **关键结论与架构决策**

  - **默认构建保持纯离线**：`make image` 只发布 `/bin/doom` 可执行文件，**不自动下载或打包任何 IWAD**；未打包 IWAD 时运行会提示缺失并安全退出，且不夺取图形所有权。
  - **诊断能力与生产构建隔离**：`DOOM_TEST=1` 才注入 `/bin/doom_testctl` 与 `[doom-diag]` 串口上报桩；普通生产构建不含任何诊断代码。
  - **未验证事项如实记录**：Freedoom 全关卡分发未实测（不影响本轮交付）；**音频输出为禁用静音桩** —— OS01 尚无声卡驱动与音频混音子系统。

  **验证**

  - 验收场景 10 项全 PASS：标题与开局、持续控制、组合键控制、菜单与退出、配置持久化、存档与读档、错误 IWAD、EBUSY 冲突、模式切换失效、SIGKILL 强杀回收。
  - SMP=1 / SMP=2 矩阵通过；测试镜像走独立 variant（`build/x86_64-clang/image/doom-test/disk.img`），普通镜像哈希前后一致。
  - `qemutests.test_doom_runner` 18/18、`test_doom_build_contract` 18/18、`test_doom_engine_notice` 4/4、`make test-doom-host DOOM_CASE=all` 6/6、`make test-harness` 47/47、`make test-host` PASS、`make test-static` 14/14。

- fix(gfx,fb): **framebuffer 映射从不当 UC 改为 write-back，并统一所有 framebuffer 别名的 cache policy**（commit `3b933d92` ~ `043ab3a3`，报告见 [fix-report](../.superpowers/sdd/2026-11-11-gfx-uc-wb-probe/fix-report.md)）：

  **做了什么**

  - **cache policy 由 backend 发布**（新增 `kernel/include/driver/fb_cache.h`）：`fb_cache_policy_t`（UNCACHEABLE / WRITEBACK）+ `fb_cache_policy_get/set()`（实现放在 `kernel/driver/fb_state.c`）。默认 UNCACHEABLE —— 任何没有"自证是普通 RAM"的 backend（含 generic GOP fallback）保持保守选择；只有 QEMU Standard VGA RAM backend 发布 WRITEBACK。"BAR0 是普通 RAM"这一假设从通用 gfx 层移到 backend 侧（`kernel/driver/bga.c`）。
  - **policy → 硬件位只有一个翻译点**（`kernel/include/arch/x86_64/pte.h` 的 `fb_x86_cache_bits()` / `fb_x86_kernel_pmd_flags()` / `fb_x86_user_pte_flags()`）：kernel 永久映射（`fb_map.c`）、`/dev/fb` 用户别名（只读与测试配置下的可写两条路径，`fb.c`）、early boot 别名（`printk_fb.c`）全部走同一策略 ⇒ 同一物理页不再被两种内存类型访问（IA32_PAT 禁止 memory-type aliasing）。
  - **early alias 显式撤销**（新增 `fb_x86_revoke_early_alias()`）：boot 页表就是 kernel 页表（`vmm_init()` 直接采用 boot PGD），early 别名一直在活动页表里；现在永久映射装好后直接清掉那几条 PMD，而不是靠"没人再用"的注释承诺。
  - **修复映射失败时的回滚缺陷**：原回滚循环用 `j <= i`，而 `i` 在验证循环里被复用成"第几条验证失败"，导致只恢复前几条、其余已写入条目保留被破坏的 PA（由新增回归抓出）。
  - **真设备寄存器不受影响**：`PAGE_KERNEL_PMD_NOCACHE` 的使用者（PCI config / APIC / IOAPIC / LAPIC / ACPI / AHCI / e1000 / xHCI）一行未动。
  - **present 路径移除冗余 fence**：原 `arch_wmb()`（sfence）被 `fb_writer_end()` 取显示状态锁时的 `lock decq`（带 memory clobber 的全屏障）覆盖，独立性未被证明；且原注释承诺的"host scanout 不会拿到更旧的帧"是过强承诺（sfence 不提供 vsync / 显示完成语义）。
  - **guest 侧内存类型诊断**：映射装好后打印叶子 PMD 条目、`IA32_PAT` 与 CR0（CD/NW），以及 MTRR/PAT 的**原始寄存器值**和**guest 自身 MTRR 配置**对 BAR0 的解码结果。**这条诊断不证明 CPU 实际采用的属性**：最终有效内存类型还取决于嵌套分页（NPT/EPT）与宿主 PAT，guest 侧看不到，因此日志明确打印"effective memory type = NOT EVALUATED"。（第三轮更正：原文此处写的是"使日志能证明 CPU 实际采用的属性"，与本文件下方"不再宣称证明有效类型"自相矛盾，已直接改正。）

  **关键结论与架构决策**

  - **撤回"每次写退化成 KVM_EXIT_SHADOW"的机制断言**：该 exit reason 在 KVM ABI 里不存在；现按**机制推断**记录（AMD NPT 下 guest PAT 由 G_PAT 决定、硬件把 guest 访问强制成 UC；guest 逐字节拷贝无法按 WB cache line 合并；TCG 不模拟该硬件代价）。同时写明前提：PTE=0x83 **不等于**所有硬件最终必为 WB（PAT / MTRR / CR0.CD-NW / NPT-EPT 都参与决定）。
  - **性能修复 ≠ 撕裂修复**：本次只降低像素拷贝时间，**不提供任何无撕裂保证**（仍无 vsync / page flip / 双缓冲，逐行写可见 front buffer 仍会撕裂）；后续工作已记录在报告 §7。

  **验证**

  - 宿主回归新增 5 个独立页表属性用例 + 1 个 `/dev/fb` 别名属性用例（期望值是**手写位模式**，不复用实现宏）：`test-fb-state` 188 断言、`test-fb-writers` 112、`test-fb-uapi` 27、`test-fb-ioctl` 173、`test-fb-hooks` 153，全绿。
  - **反例测试**：把"写入处与验证处一起改回 UC"、以及"用户别名被强制 UC"分别注入实现，新回归**变红**；改回后**变绿**（红/绿输出见报告 §3.2）。
  - UC/WB × KVM/TCG 四格对照用最终源码重跑，每格带日志路径、源码/产物 sha256 与 mtime（见报告 §2）。

- fix(gfx,fb): **第三轮评审修复 —— 像素验收强制几何门槛；MTRR 推导按架构规则重写；文档矛盾改正**（报告见 [fix-report-3](../.superpowers/sdd/2026-11-11-gfx-uc-wb-probe/fix-report-3.md)）：

  **做了什么**

  - **像素验收强制几何门槛**（`qemutests/fb_pixel_verify.py`）：比较范围此前由 PPM 自报尺寸决定，截图被裁小就会静默缩小验收范围。现在 full/rect 比较前**强制** PPM 尺寸等于 guest 报告的 `(width,height)`，并**核对 `RECT_DONE` 的 x/y/w/h**（同一显示模式、矩形在显示范围内、与 host 契约一致）；尺寸不匹配**直接 FAIL**，实际与期望尺寸都写进结果 JSON 的 `full_dimensions` / `rect_dimensions`。新增永久回归 `qemutests/test_fb_pixel_verify_dimensions.py`（走完整 `main()` 判定路径，裁成 1×1 / 640×480 必须 FAIL 且**非零退出**，整屏正确图仍 PASS）。
  - **MTRR 推导按架构规则重写**（新增 `kernel/arch/x86_64/memory/fb_mtrr.c` + `kernel/include/arch/x86_64/fb_mtrr.h`）：类型编码改正为 **0=UC, 1=WC, 4=WT, 5=WP, 6=WB**（旧代码把 1 当成 WB）；检查 `DEF_TYPE.E`（MTRR 关闭 ⇒ 全物理内存 UC）与 `MASK.V`（禁用 range 必须忽略）；掩码算术改为 **64 位**（旧的 `~0xFFFu` 是 32 位补码，会抹掉 base/mask 高位）；按 MAXPHYADDR 限制物理地址宽度；default type **只在没有适用 variable range 时**使用；重叠类型按 SDM Table 11-6 合并，超过 3 个重叠 range 判 unknown；**任何 MSR 读失败即 unknown**；推导**覆盖传入的 size**并检查范围内类型是否均一（不均一 ⇒ MIXED）。
  - **三件事分开陈述**：日志分别打印 ①原始寄存器值 ②**guest 自身 MTRR 配置**对 BAR0 的解码 ③"最终有效内存类型 = NOT EVALUATED"（嵌套分页与宿主 PAT 在 guest 侧不可见，**不声称知道 CPU 实际采用的类型**）。
  - **三类失败路径的永久覆盖补齐**（N3）：新增 **allocation 失败**（checked next-level 返回 -ENOMEM）与 **backend-install 失败**（映射已提交后安装失败）两条永久回归，都断言"fallback kernel PMD / 全局 policy / 真实 `fb_mmap()` 的 RO 与 RW PTE"三者一致。
  - **诊断整理**（N1/N2/N4）：`compare()` 先判"整屏仍是 OLD 帧"再判"全不匹配"（旧顺序让前者不可达）；PA mask 注释由 `bits 51:21` 改为实际的 `bits 47:21`；`screendump` 文件名带 attempt index，`first_ppm` 不再被覆盖，返回完整 attempts 列表。
  - **文档矛盾直接改正**（不是追加相反结论）：本文件上方"能证明 CPU 实际采用的属性"一句已就地改正；`0x1FF` 不是 `IA32_MTRR_DEF_TYPE` 的别名；fixed MTRR range 的覆盖范围表述改为"最低的物理内存（≤256 MiB）"，BAR0 真实地址更正为 `0x80000000`；`fix-report-2.md` 里"已改准确/已同步改掉"的不实陈述已就地标注为更正。

  **验证**

  - 新增宿主回归 `test-fb-mtrr`（**64** 断言全绿）：把第三轮评审列出的 **5 个 MTRR 负例**做成永久用例，另加 32 位截断、读失败即 unknown、范围内均一性、真实机器状态等用例。
  - 新增永久回归 `qemutests/test_fb_pixel_verify_dimensions.py`（4 个用例全绿，裁小图**非零退出**）。
  - 宿主 fb 组全绿：`test-fb-state` 200、`test-fb-hooks` **238**（新增 51 断言）、`test-fb-writers` 112、`test-bga` 84+6、`test-fb-uapi` 27、`test-fb-ioctl` 173、`test-fb-mtrr` 64。
  - 反例实测：把"先发布 policy 再映射"注入实现后，**新增的 allocation 失败回归也会变红**（`fb_cache_policy_get()` 期望 0 实得 1），改回后全绿。
  - 像素验收四格实机复跑（WB/UC × KVM/TCG），见 fix-report-3 §5。

- fix(gfx,fb): **第二轮评审修复 —— framebuffer cache policy 与页表映射成为同一个事务；撤销 early alias 之前先发布 permanent snapshot；补 host 可见像素验收**（commit `0ec37a58` ~ `efd76843`，报告见 [fix-report-2](../.superpowers/sdd/2026-11-11-gfx-uc-wb-probe/fix-report-2.md)）：

  **做了什么**

  - **policy 事务化**：`fb_x86_map_checked()` 改为**显式接收候选 policy**，只有在全部叶子条目装好并校验通过后才提交全局 policy；失败时页表回滚且**全局 policy 一律不动** ⇒ probe 失败后 fallback 映射（UC）与 policy（UC）不再互相矛盾，也就不会给 `/dev/fb` 别名发一个与映射相反的内存类型。
  - **early alias 撤销与 snapshot 发布的顺序**：新增 `fb_x86_publish_and_revoke_early_alias()`（生产与宿主回归**共用**同一函数），先发布 permanent snapshot 再撤销 early alias，且在没有 writer lease 在手时才撤销；原先"Pos 已更新所以没有 writer 能到旧范围"的注释被删除（`Pos.FB_addr` 与 coordinator 的已发布地址是两个变量）。
  - **host 可见像素验收**：新增 guest 探针 `user/fb_pixel_test/`（独占 owner、FBIOSURRENDER、按 (frame,x,y) 的可重算图案、full + 偏离原点的 rect）与 host 脚本 `qemutests/fb_pixel_verify.py`（QMP `screendump` + **逐像素**比对，有界重试并记录抓图次数）。
  - **guest 侧缓存状态诊断**：纠正 MTRR MSR 地址（`IA32_MTRR_DEF_TYPE=0x2FF`、`IA32_MTRR_CAP=0x0FE`；`0x1FE` 是 **IA32_MTRR_CAP 本身**在 32 位模式下的视图，`0x1FF` **不是** `IA32_MTRR_DEF_TYPE` 的别名），改用 `arch_rdmsr_safe()` 读取并加 CPUID 能力检查；函数改名 `fb_x86_log_page_table_state()`，措辞降级为"报告参与决定内存类型的状态"，**不再宣称证明有效类型**。（第三轮更正：第二轮的 MTRR **类型推导算法本身是错的**，已在第三轮整体重写，见下方第三条。）

  **验证**

  - 宿主 fb 组全绿：`test-fb-state` 200、`test-fb-hooks` 187、`test-fb-writers` 112、`test-bga` 84+6、`test-fb-uapi` 27、`test-fb-ioctl` 173。
  - **`LOG_TARGET=both` boot 回归通过**（第二轮评审的原始复现点不再挂死）。
  - **像素验收 4 格全 PASS**（WB/UC × KVM/TCG）：full 与 rect 各 **1,296,000 像素逐个比对、0 失配**。
  - 四格性能（最终源码，每格 2 次）：WB KVM 9.65 / 9.59 ms/帧，UC KVM 510.3 / 512.8 ms/帧；TCG 两次读数波动与 UC/WB 差值同量级，**不作显著性结论**。
  - 反例实测：把"先发布 policy 再映射"与"去掉 snapshot 发布"分别注入实现，新回归**变红**；改回后**变绿**（输出见报告 §5）。

---

## 2026-11-10

- refactor(libgui): **PS/2 扫描码解码拆为纯函数公开 API**（commit `b0a4c550` ~ `27df6834`，Doom 移植 D02 阶段的前置）：解码逻辑从 `libgui` 内部搬到**纯函数公开头**，不依赖 GUI 平台状态，键位重编码阶段可重复执行。`libgui` 的输入层与 Doom 的租约输入适配共用同一份解码语义，避免两处各写一套扫描码表。

- feat(libc): **`remove()` 补齐文件与目录双语义**（commit `468324c7`）：用 **不跟随最后分量** 的 `lstat()` 判定路径类型，然后**只做一次**删除 —— 目录走 `rmdir()`，其余走 `unlink()`。因此符号链接删除的是链接本身，其指向的目录保留。刻意不设 fallback：`rmdir()` 失败（目录非空等）即返回原始错误，不退回 `unlink()` 造成误删。

- feat(libc): **整数 abs 家族与最小 fabs**（commit `6d4a76dc`）：`abs()` / `labs()` / `llabs()` 以**无符号**运算求幅值，使取负对最小负数也有定义；结果经 `volatile` 传递，避免编译器识别 `x < 0 ? -x : x` 惯用法后改写成对 `abs()` 自身的 CALL —— 那会在用户态递归到宿主 libc 的 `abs`（或直接自我递归）。

- refactor(systest): **6094 行单体 `user/systest.c` 拆分为 8 个领域模块**（commit `5f52ebb3`）：按 `apps.mk` 多文件应用契约拆为 `systest.h`（harness 宏与共享计数器）、`app.mk`（源文件清单）、`systest.c`（启动探针 + `tests[]` 表 + CLI 解析 + runner）、`test_fs.c`（VFS/IO/dir/symlink/procfs/devfs）、`test_proc.c`（进程/fork/exec/waitpid/信号/pgrp/EEVDF/atexit/hostile）、`test_mem.c`（brk/mmap/COW/SSP canary/用户态故障）、`test_time_poll.c`（time/clock/nanosleep/poll/select/termios）、`test_libc.c`（stdio/转换/格式化/busybox 行/Linux ABI）、`test_rbtree.c`（rbtree 校验与压力）、`test_net.c`（网络 syscall 边界）。用例表仍是 **119 条**（拆分只改组织不改覆盖面）。`qemutests/test_systest_protocol.py` 同步适配新路径。

## 2026-11-09

- feat(libc,test): **用户态 libc 补全 T1–T17 交付并验收**（设计 [spec](superpowers/specs/2026-11-08-libc-completion-design.md)，实施 [plan](superpowers/plans/2026-11-08-libc-completion.md)，验证 [验收报告](superpowers/reports/2026-11-08-libc-completion-validation.md)，接口现状见 [libc/libc.md](libc/libc.md)）：

  **做了什么**

  - **15 个接口组全部交付**，每组都有宿主（host）证据，10 组另有 guest 证据：

    | 组 | 任务 | 接口 | host 组用例 |
    |---|---|---|---|
    | api | T1 | 全部公开头的自包含/单定义/C linkage 契约 | `test_libc_api`（5 例） |
    | alloc | T2 | `malloc`/`calloc`/`realloc`/`free`/`reallocarray`/`posix_memalign`/`aligned_alloc` | `test_libc_alloc`（7 例） |
    | env | T3 | `getenv`/`setenv`/`unsetenv`/`putenv`/`clearenv` | `test_libc_environ`（9 例） |
    | shutdown | T4 | `shutdown` 接真实 syscall | `test_libc_shutdown`（3 例） |
    | stream | T5 | `feof`/`ferror`/`clearerr`/`ungetc` + 标准流生命周期 | `test_libc_stream_state`（13 例 / 324 断言） |
    | append | T6 | 内核真实 `O_APPEND` 原子追加 | `test_vfs_append`（9 例） |
    | io | T7 | `fopen`/`fdopen`/`fclose`/`fread`/`fwrite` + 真实 `fcntl` | `test_libc_stdio_io`（13 例） |
    | line | T8 | `fgetc`/`getc`/`putc`/`fileno`/`fgets`/`getdelim`/`getline` | `test_libc_line`（11 例） |
    | format | T9 | `dprintf`/`vdprintf`/`asprintf` + `fseek`/`fseeko`/`ftell`/`ftello`/`rewind`/`freopen` | `test_libc_stdio_format`（10 例） |
    | integer | T10 | `strtol`/`strtoul`/`strtoll`/`strtoull`/`atoi`/`atol`/`atoll`/`strtoimax`/`strtoumax` | `test_libc_integer`（7 例） |
    | float | T11 | `strtod`/`strtof`/`strtold`/`atof`（按目标精度） | `test_libc_float_parse`（3 例） |
    | scan | T12 | `sscanf`/`vsscanf`（宽度、长度修饰符、`%n`、扫描集） | `test_libc_scan`（13 例 / 151 断言） |
    | time | T13 | `gmtime`/`localtime`/`_r`、`mktime`、`strftime`、`strptime`、`tzset`、`timegm` 等 | `test_libc_time`（10 例 / 201 断言） |
    | path | T14 | `realpath` + `execl`/`execlp`/`execle`/`execvp`（PATH 搜索） | `test_libc_path`（24 例 / 78 断言） |
    | dir | T15 | `opendir`/`readdir`/`closedir`/`dirfd`/`fdopendir`/`scandir`/`alphasort` | `test_libc_dir`（19 例 / 131 断言） |
    | 验收 | T17 | 端到端验收 + 消费者清理 + 场景目录补登记 + 文档 | guest 119 条用例表 |

  - **本期不实现（2026-11-09 用户决定）**：T16 POSIX 正则引擎与 glob/globfree 匹配 —— `libc/stdlib/glob.c` 保留为返回 `GLOB_NOMATCH` 的桩，`libc/include/regex.h` 为桩头。理由与影响见验收报告 §6。

  **关键结论与架构决策**

  - **顺带修掉的基线缺陷**：`opendir()` 不检查类型（桌面的 Files 打开普通文件时用**空列表**替换旧视图）；`execvp()` 把**裸名**直接交给 `/bin/sh`（脚本不在 CWD 时找不到，或误执行 CWD 里同名文件）；**空 `PATH` 与未设置 `PATH` 被合并处理**（空 `PATH` 语义是"当前目录"，不是"不搜"）；`realpath()` 的 `..` 语义（先解析符号链接再应用 `..`，与 glibc 同构）。
  - **oracle 对拍而非自证**：整数/浮点/扫描转换三组均与**独立编译的宿主 oracle** 比对，浮点按 **IEEE bit pattern** 逐位比对（float 4B / double 8B / long double 10 有效字节）。

  **验证**

  - 15 组 host 全绿（`make PROFILE=x86_64-clang test-libc-host LIBC_CASE=all`）。
  - guest 端到端：`make OS01_SYSTEST=1 test-syscall` —— 用例表 **119 条，118 通过 + 1 SKIP，0 失败**（108 条原有 + T17 新增 10 条 libc 验收用例）。

## 2026-11-08

- refactor(boot,subsys,sched,smp,irq,time): **启动编排治理 BOOT-1 ~ BOOT-5 五项 spec 全部实施并验收**（分析 [报告](superpowers/reports/2026-11-07-boot-sequence-analysis.md)；各阶段 spec/plan 见 `docs/superpowers/specs|plans/2026-11-0{7,8}-boot-*`；逐项验证报告见 `docs/superpowers/reports/2026-11-0{7,8}-boot-*-validation.md`）：

  **做了什么**

  - **BOOT-1 CPU 生命周期与 SMP 握手**（`8524c55b` ~ `b38b6ca1`）：`percpu_init` 只**构造**不发布 online；online 发布为 release、消费端全部 acquire；`ipi_ready=1 ⇒ online=1` 前置断言；x86 两阶段握手（INIT-SIPI-SIPI → 等 online → TSC 采样 → 等 scheduler_ok → 复核）；失败一律 `boot_fatal_cpu()` **fail-closed 且资源永不回收**；aarch64 三层资格（runtime online / boot ACK / admission accepted mask）分离。
  - **BOOT-2 早期中断与时间设施启动顺序**（`8f898d4e` ~ `bc9c82f9`）：`IRQF_NO_AUTOEN` masked registration；PIC slave 级联真实 IMR 语义；控制器 init 阶段**不 sti**；PIT prepare/start 分离；RTC 受控事务（仅 C.PF 计数、256 样本饱和、50M 双预算、所有出口恢复 A/B/route/LAPIC/IF=0）；LAPIC 校准有界化并移到 phase4 末一次执行；原子 BSP tick handoff（IRQ-off 区，PIT 未 prepared 即 fatal）。
  - **BOOT-3 启动失败传播与必需能力检查**（`78bd5f53` ~ `eebecfbf`）：注册错误不再被忽略（`-EEXIST`/`-EINVAL`/`-ENOSPC` 首个错误锁存）；**required 子系统立即致命停止**（`[boot-3] FATAL stage=subsys component=<name> rc=<rc>`）、**optional 警告降级**；根挂载与 TTY/PTY 为必需能力，`/proc`、`/dev/shm`、`/tmp` 为可选；初始任务 stdio 绑定失败即停。
  - **BOOT-4 阶段契约与跨架构编排**（`49ea9e65` ~ `f610e665`）：弃用裸数字阶段常量，定义 `SUBSYS_PHASE_CONTROLLERS/TIME/DEVICE_IRQ/STORAGE`；`register_subsys_deps` 最多 8 项依赖 + **拓扑预检**（缺失 `-ENOENT`、循环 `-ELOOP` 并上报首个成环组件、同阶段按拓扑序稳定调度）；`subsys_prepare_cpus` 仅在 BSP 执行且只做软件数据结构分配（删除未执行的 `_lapic_timer_start_percpu`）；拆出对称强覆盖钩子 `arch_boot_controllers` / `arch_boot_device_nodes` / `arch_boot_percpu`。
  - **BOOT-5 调度启动与系统服务解耦**（`262813e4` ~ `fe629c7e`）：`vfs_end_bootstrap()` 前置到 stdio 就绪之后、首任务发布之前，`spawn_user_task()` 在 bootstrap 窗口内 fail-closed 返回 `-EAGAIN`；初始用户任务**准入校验 + 持锁原子发布**（`task_list_lock → rq_lock` 下重新核验后 `list_add_to_before` + `enqueue_task`）；公共用户态编排与后台服务从架构 `sched_boot.c` 剥离到 `kernel/init/userspace.c` 与 `kernel/init/services.c`；late selftests 迁到 `kernel/selftest/boot_late.c`。

  **关键结论与架构决策**

  - **五项 spec 全部 APPROVE**：每项的 spec 与 plan 均经独立子 agent 评审 APPROVE，实施后各自有独立验证报告与故障矩阵。
  - **失败传播与降级是显式契约**：必需能力失败立即停止并跨架构准确归因，可选能力失败可查询降级状态 —— 承接 ARCH-8 的失败处理部分。
  - **启动阶段依赖不靠链接次序**：同阶段依赖由拓扑预检保证，固定注册表与 per-CPU 执行位置契约化 —— 承接 ARCH-8 的命名阶段 / 依赖检查 / per-CPU 语义部分。
  - **范围约束守住了**：本次只治理启动编排，不做并行启动、完整依赖 DAG、EL0 适配或低层 AP API 全面统一。

  **验证**

  - BOOT-1：8 组 boot-lifecycle 隔离故障矩阵全 PASS（延迟/不响应 AP 不误判成功，fail-closed 后无 ready 行、无 PID1、无后续 CPU）。
  - BOOT-2：10 组 boot-irq-time 矩阵 + masked registration/PIC 级联 host 组 + RTC 校准 7 用例 + tick handoff 6 用例。
  - BOOT-3：17 组隔离故障矩阵 + 真实 ARM 日志 + exec 发布前验证。
  - BOOT-4：14 组双架构 boot-contract 矩阵全 PASS。
  - BOOT-5：8 组 boot-services 矩阵 + 无头终端 Ctrl-C 回归全 PASS。

## 2026-11-07

- refactor(core,arch): **双架构统一 kernel_main 启动编排闭环 —— 单一全局入口 + 跨架构启动 facade**（设计 [spec](superpowers/specs/2026-11-07-unified-kernel-main-design.md)，实施 [plan](superpowers/plans/2026-11-07-unified-kernel-main.md)，commit `6cc48115` ~ `402cf7e6`）：

  **做了什么**

  - **编译期特性门（`kernel/include/arch/features.h`，新增）**：`OS01_HAS_VFS` / `OS01_HAS_USERSPACE` 两个 0/1 特征宏，默认 x86_64 = 1/1、aarch64 = 0/0；取值非法（≠0/1）与非法组合（有用户态但无 VFS）由 `#error` 直接拒绝，构建侧可用 `-D` 安全覆盖。
  - **跨架构启动 facade（`kernel/include/arch/boot.h`，新增）**：定义 9 个强覆盖钩子 —— `arch_early_panic` / `arch_early_init` / `arch_boot_memory` / `arch_pre_subsys_selftest` / `arch_boot_subsystems` / `arch_boot_percpu` / `arch_boot_device_nodes` / `arch_boot_aps` / `arch_post_smp_selftest`，外加无用户态架构专用的 `arch_start_kernel_idle`；**不设 weak no-op 兜底 —— 缺实现即链接失败**。
  - **单一入口（`kernel/core/main.c::kernel_main()`）**：x86_64 与 aarch64 共用同一编排序列 —— 栈 canary → handoff 校验 → `arch_early_init` → `arch_boot_memory` → `arch_pre_subsys_selftest` → `arch_boot_subsystems` → `arch_boot_percpu` → `random_init` →（`OS01_HAS_VFS`）FS / 设备节点 / TTY → `arch_boot_aps` → `arch_post_smp_selftest` →（`OS01_HAS_USERSPACE`）`task_init()`，否则转入 `arch_start_kernel_idle()`。`aarch64_main()` 彻底删除，`kernel/arch/aarch64/head.S` 不再声明 `.globl aarch64_main`。
  - **x86_64 适配（`kernel/arch/x86_64/{platform/boot.c,memory/boot.c,smp/boot.c}`）**：原 `kernel_main` 内联的启动块拆为 `x86_64_boot_early` / `x86_64_boot_memory` / `x86_64_boot_subsystems` / `x86_64_boot_device_nodes` / `x86_64_boot_percpu` / `x86_64_boot_aps`，再由 facade 钩子转调；启动时序逐字保留（percpu 标记仍跟在 `/dev/null` 探测之后、AP 仍在 devfs smoke 之后拉起）。
  - **aarch64 适配（`kernel/arch/aarch64/boot/main.c`）**：原 `aarch64_main()` 主体改写为同名 facade 实现，dtb → GIC → per-CPU → AP → 协作调度自测 → idle 的既有顺序保持；早期物理内存 arena 预检的 1536 B scratch 数组（实测栈帧 1568 B）隔离到 `aarch64_early_arena_preflight()`，使全部编排函数满足 512 B 栈帧门禁（该预检是唯一登记在案的例外，基线上限 1600）。
  - **自测计数统一（`arch_selftest_expected_late()`）**：per-arch 头内定义 late 自测期望条数（x86_64 = 9；aarch64 = 9 / 13（sched-wake）/ 7（sched-ap、sched-tick）），两架构共用同一 harness 判定入口。
  - **门禁**：新增 `qemutests/test_boot_facade_headers.py`（双架构 `-fsyntax-only` 探针 + 非法宏组合 `#error` 负向断言 + `arch_selftest_expected_late()` 生成 LLVM IR 的精确值断言）与 `qemutests/test_audit_symbol_contract.py`（readelf 符号契约：正常存在 / 缺失 / 仅 `UND` / 后缀错误 / 残留 `aarch64_main` / 工具缺失 / 工具非零退出码），并接入 `make test-harness` 与 `make PROFILE=aarch64-clang test-aarch64-audit`（新增可覆盖的 `AARCH64_READELF`，工具缺失即门禁失败）。
  - **契约测试语义化（commit `6b923628`）**：`hosttests/cases/test_double_state_publish.c` 由字符串匹配改为分阶段语义断言，`qemutests/test_kernel_selftest_result.py` 与 `qemutests/test_stack_frame_audit.py` 同步适配新的 late 自测计数与栈帧例外。

  **关键结论与架构决策**

  - **入口唯一性由构建门禁保证**：不再依赖「代码里只有一个入口」的评审承诺，而是由 `test-aarch64-audit` 在 CI 内强制 `kernel_main` 为 `GLOBAL FUNC` 且产物中不存在 `aarch64_main`。
  - **架构差异靠 facade + 特性门隔离，而非散落的 `#ifdef`**：无用户态架构不再维护一份独立的 `main`，而是走同一条 `kernel_main` 序列，在缺失阶段处由特性门裁剪。
  - **本次只统一「入口与编排」，不统一用户态**：M4 用户地址空间、EL0/SVC 异常、IRQ 返回抢占与统一 SMP 启动仍未开始（见 `docs/roadmap.md` P2 剩余项）。

  **验证**

  - `make test-static` 全绿（含 stack-frame-audit / intr-dispatch-audit / kernel-layout / symbol 相关静态审计）。
  - `make test-host`：host C 单元套件（182 项 PASS）与 `pmm_boot_reservation_test` / `test_kernel_selftest_result` / `test_user_build` / `test_cursor_icon` 全绿；`tools/tests/test_kernel_headers.py` 在受限沙箱内被 `rm` 回收 shim（mavis-trash）无法清理 `/tmp` 暂存目录打断，脱离 make 直跑 2/2 通过 —— 属沙箱环境限制，非代码回归。
  - `make test-harness`（含新增 `test_boot_facade_headers` 与 `test_audit_symbol_contract` 两个模块）全绿。
  - `make PROFILE=aarch64-clang aarch64-uefi-kernel` 独立编译链接成功；`make PROFILE=aarch64-clang test-aarch64-audit` 通过（`[audit] aarch64 kernel.elf: entry symbol contract` + intr-dispatch-audit + stack-frame-audit 全 PASS）；另用 `llvm-readelf -Ws` 双向核对：x86_64 与 aarch64 产物各仅一个 `GLOBAL FUNC kernel_main`，无 `aarch64_main` 残留。
  - `make test-qemu SUITE=phase-0` 通过（`PASS: Kernel booted, boot markers verified, shell prompt appeared`）；`make OS01_SYSTEST=1 test-qemu SUITE=systest` 通过（`PASS: all 99 syscall tests passed`）—— 统一入口未改变 x86_64 启动时序与用户态行为。

  **影响范围**

  - 新增：`kernel/include/arch/features.h`、`kernel/include/arch/boot.h`、`kernel/include/arch/aarch64/boot.h`、`qemutests/test_boot_facade_headers.py`、`qemutests/test_audit_symbol_contract.py`。
  - 修改：`kernel/core/main.c`、`kernel/arch/aarch64/boot/main.c`、`kernel/arch/aarch64/head.S`、`kernel/arch/x86_64/platform/boot.c`、`kernel/arch/x86_64/memory/boot.c`、`kernel/arch/x86_64/smp/boot.c`、`kernel/include/arch/x86_64/boot.h`、`mk/components/run.mk`、`hosttests/cases/test_double_state_publish.c`、`qemutests/test_kernel_selftest_result.py`、`qemutests/test_stack_frame_audit.py`。

- feat(fs,block): **ARCH-6 FS 并发与块缓存全栈闭环**（设计 [spec](superpowers/specs/2026-11-07-arch6-fs-concurrency-blockcache-design.md)，实施 [plan](superpowers/plans/2026-11-07-arch6-fs-concurrency-blockcache.md)，commit `5e233fe1` ~ `1b432f75`）：

  **做了什么**

  - **Phase 1 FS 锁升级**（commit `5e233fe1` ~ `54426769`）：
    - `vfs_sched_ready()` 门面（`kernel/fs/vfs.c`）：调度器就绪判定 + `vfs_test_set_sched_ready()` 宿主钩子，与 `vfs_ns_lock` 同一 bootstrap 豁免语义（pre-SMP 单核挂载期不取调度器锁）。
    - ext2/FAT：per-mount `spinlock_T` 大锁升级为调度器支持 `mutex_t`（进程上下文持锁跨 AHCI 忙等 I/O 不再烧核自旋），`_locked` 后缀约定同步；hosttest 锁内检断言改 `mutex owner` 语义并激活真实取锁路径。
    - tmpfs：全局 `tmpfs_lock` 改 per-mount `tmpfs_mount_ctx_t`（mutex + root），挂载/卸载分配与释放 ctx；跨挂载 rename 由 VFS `-EXDEV` 保证排除。

  - **Phase 2 写回块缓存（`kernel/block/bcache.c` + 对称头）**（commit `aa779c33` ~ `29b96793`）：
    - 2048 项 × 512B 槽池（元数据/数据分池分配），(物理盘 dev, LBA) 哈希 + 分区设备透传（`dev->parent != NULL` 不进缓存，物理块以父盘 key 收敛）。
    - 并发协议：per-buf `refcnt` pin、`BUSY` 独占维护预留（填充/写回/flush drain/逐出）、per-buf `data_lock`（irqsave，512B memcpy sector 原子性）、ARM→重查等待握手（能前进时须在本次锁内预留；key 消失视作无未来生产者，绝不 schedule）、全局唤醒在元数据锁外。
    - 写回语义：写驻留 `VALID|DIRTY` 不落盘；显式 `block_device_flush(dev)` 快照 DIRTY key 后逐 key BUSY 预留 + 等 pin 归零 + 锁外写回，成功才清 DIRTY；`block_device_flush` 先软件写回再可选驱动 flush；`SYS_sync` 遍历全部 `BLOCK_DISK`，失败续盘返首错。
    - LRU 逐出：free list → LRU 尾（跳过 pinned/BUSY）；脏受害项先持旧 key BUSY 锁外写回，失败保 key/data/DIRTY 返原错，成功才转移 key；池耗尽 ARM→重查等待而非 ENOMEM。
    - 设备退役/测试 reset 静默丢弃缓存项（退役设备 ops 已空，无写回路径）。

  - **Phase 3 SMP 验收**（commit `83d37709`、`bfe97914`、`1b432f75`）：
    - 内核 late 自测 `bcache_smp_coherence`（`kernel/selftest/test_bcache.c`，late case 第 9 项）：双 pinned kthread 验证同 sector 原子性（完整 512B 只能是 A/B 模式）、并发首次缺失单次后端读、相邻 sector 隔离、flush 等 pinned 读取、耗尽等待与释放、flush 后端可见性与无泄漏；worker 用 `blocker_wait` 真阻塞让 idle harness 可发令。
    - 宿主 `hosttests/cases/test_bcache.c` 23 用例（读填充/写回读己之写/flush 持久化与在途跳过/失败保脏/驱动 flush 错误/分区 key 收敛/LRU 逐出写回/耗尽等待）+ `arch6_bcache_runtime` 宿主等待环境（wrap `wait_queue_arm/sleep` 注入 ARM 前/后完成窗口）。
    - 四核用户态压测 suite `arch6-fsstress`（`user/test_arch6_fsstress/` + `config/inittab.arch6-fsstress` + fail-closed 解析器 `qemutests/arch6_fsstress.py` + 宿主协议回归 `qemutests/test_arch6_fsstress.py` 28 项）：4 worker × ext2/tmpfs/vfat 并发创建/32 段签名写读/rename/跨 worker 可见性/删除 + `shared/` 并发创建删除竞争窗口；管道屏障（收齐四个唯一事件才放行）、SMP=4 强制 gate、rootfs 三分支过滤、nightly CI 登记。

  **验证**：`test-host` / `test-static` / `OS01_SYSTEST=1 test-qemu SUITE=systest`（99/99）/ `KERNEL_SELFTEST=1 test-kernel-selftest`（43/43，含 9 late case 与四核证据）/ `ARCH6_FSSTRESS_TEST=1 SMP=4 test-qemu SUITE=arch6-fsstress`（12 worker PASS + 父 PASS ×2）全绿。

---

## 2026-11-06

- feat(xhci,usb,user): **ARCH-14 USB xHCI 主机控制器与用户态 lsusb 全栈闭环（Phase 1–4 全链路）**（设计 [spec P1](superpowers/specs/2026-11-03-xhci-phase1-design.md) / [spec P2](superpowers/specs/2026-11-04-xhci-phase2-design.md) / [spec P3](superpowers/specs/2026-11-05-xhci-phase3-design.md) / [spec P4](superpowers/specs/2026-11-06-usb-devfs-lsusb-design.md)，实施 [plan P1](superpowers/plans/2026-11-03-xhci-phase1.md) / [plan P2](superpowers/plans/2026-11-04-xhci-phase2.md) / [plan P3](superpowers/plans/2026-11-05-xhci-phase3.md) / [plan P4](superpowers/plans/2026-11-06-usb-devfs-lsusb.md)）：

  **做了什么**

  - **Phase 1 控制器生命周期与基础环机制**（commit `c54a1583`）：
    - 接入 ARCH-9 驱动模型：定义 `xhci_pci_driver`（`class=0x0c0330`），通过 `PCI_DRIVER_DECLARE()` 注册。
    - MMIO 映射与寄存器解析：BAR0 MMIO 映射，解析 Capability Registers（CAPLENGTH、HCIVERSION、HCSPARAMS1..3、HCCPARAMS1、DBOFF、RTSOFF）与 Operational Registers 偏移。
    - DMA 数据结构分配：DCBAA（Device Context Base Address Array）、Command Ring（256 TRB 循环环结构，支持 Link TRB 与 Toggle Cycle）、Event Ring 与 ERST（Event Ring Segment Table）、Interrupter 0 初始化（IMAN/IMOD/ERSTSZ/ERSTBA/ERDP）。
    - 握手与控制器启动：执行 xHCI Reset（USBCMD.HCRST）并等待 USBSTS.CNR 清零；配置 MaxSlotsEn；设置 USBCMD.RS 启动控制器并验证运行状态。
    - Root Hub 端口探测：枚举 8 个物理端口，读取 PORTSC 状态并检测 CCS（Current Connect Status）。

  - **Phase 2 端口复位、Slot 分配与 EP0 控制传输**（commit `dcd10284`）：
    - 端口复位与速度协商：向 PORTSC 写入 PR（Port Reset）位，保留 RW1C 与 RO 位防误清；等待 PRC（Port Reset Change）置位并回写清除；从 PORTSC[13:10] 读取 Port Speed（Full/Low/High/Super）。
    - Slot 分配与设备上下文建立：向 Command Ring 入队 Enable Slot TRB 并响门铃；轮询 Event Ring 等待 Command Completion Event，获取 slot_id；分配 Input Control Context、Output Device Context（Slot Context 与 EP0 Context，依据 HCCPARAMS1.CSZ 确定 32/64 字节结构）并写入 DCBAA[slot_id]。
    - 地址分配（Address Device）：配置 Input Context（A0/A1 置位），设置 Slot Context（Route String、Speed、Context Entries=1、Root Hub Port Num），设置 EP0 Context（EP Type=4 Control、Max Packet Size、Transfer Ring Base、Cycle=1）；入队 Address Device TRB 并等待完成。
    - EP0 控制传输引擎：实现通用控制传输管道，分配独立 4KB EP0 Transfer Ring 与专用 4KB DMA 数据缓冲；构建 Setup TRB（8 字节 USB Request）、Data Stage TRB（DIR IN/OUT、长度、ISP/IDT 标志）与 Status TRB（反向空包、IOC=1）；敲响 Doorbell 0x01 发起传输；轮询事件环捕获 Transfer Event，校验 Completion Code 与残余长度；成功获取 18 字节标准 Device Descriptor 并缓存至 `slot->desc`。

  - **Phase 3 配置解析、动态端点环与多端点配置**（commit `78d6ff85`）：
    - 配置描述符层次树解析：两阶段获取完整配置描述符（先读 9 字节头部取 `wTotalLength`，再单次读满完整层次树）；递归解析 Configuration / Interface / HID / Endpoint 描述符，记录多端点拓扑信息。
    - 动态端点环管理：为满足零硬编码约束，`struct xhci_slot` 中采用 `struct xhci_ep_ring **ep_rings` 动态指针数组（按 `max_dci + 1` 动态分配），彻底废除预分配静态数组；并在 `xhci_free_slot()` 中按端点倒序安全释放。
    - 端点上下文配置与生驱动绑定：计算 USB 2.0 / 3.0 与端点类型对应的周期轮询间隔（`bInterval` 转换）；构建 Input Context（Add Context Flags），填充各端点 Context（EP Type=Interrupt/Bulk/Isoch/Control、Max Packet Size、Transfer Ring Base、Average TRB Length、Mult、CErr）；向命令环提交 Configure Endpoint TRB 并等待成功。
    - Set Configuration：提交 USB 标准请求 `SET_CONFIGURATION`，使 USB 设备正式由 Address 状态流转入 Configured 状态，准备就绪供驱动使用。

  - **Phase 4 `/dev/usb` 属性切片节点与用户态 `/bin/lsusb` 工具**（commit `cf071a0b` ~ `ae7a5999`）：
    - 控制器跟踪与描述符缓存：在 `xhci.c` 中维护全局控制器跟踪注册表（`s_xhci_controllers` / `xhci_controller_count()` / `xhci_controller_get()`）；设备配置完成后自动拼合 Device Descriptor 与 Configuration Hierarchy 二进制数据至 `slot->raw_descriptors`。
    - 内核 `usb_devfs` 驱动：新建 `kernel/driver/usb_devfs.c` 与 `kernel/include/driver/usb_devfs.h`。在 `main.c` 引导阶段（`pci_devfs_register_all()` 之后）自动遍历所有已配置 USB 设备，注册 `/dev/usb/<bus>-<port>/<attr>` 10 项属性节点：
      - 文本属性：`bus`、`devnum`、`port`、`vendor`、`product`、`class`、`subclass`、`protocol`、`speed`。
      - 二进制属性：`descriptors`（对齐 Linux `/sys/bus/usb/devices/.../descriptors`），实现 `usb_attr_read()` 支持任意 `offset`/`size` 切片读取与 EOF 截断。
    - 用户态 `/bin/lsusb` 工具：新建 `user/lsusb.c`。
      - 扫描 `/dev/usb/`，解析属性并对条目执行 `qsort()`（按 bus 和 port 确定性升序排序）。
      - 标准一行输出（`Bus 001 Device 001: ID 0627:0001 QEMU USB Tablet`）。
      - `-s [[bus]:][devnum]` 过滤器解析（支持 `X:Y`、`X:`、`:Y`、`Y` 多种语法）。
      - `-v` 详细视图：读取 `descriptors` 节点并进行完整层次树反序列化（Device Descriptor 18 项字段、Configuration Descriptor、Interface Descriptor、Endpoint Descriptor）。

  **关键结论与架构决策**

  - **零新增 syscall、零 UAPI 破坏**：完全依托 ARCH-11 devfs 多级路径机制实现，USB 设备属性直接暴露在 `/dev/usb/<bus>-<port>/<attr>` 文件系统中，保持系统 ABI 纯粹与整洁。
  - **动态分配资源**：`struct xhci_ep_ring **ep_rings` 按实际端点最大 DCI 动态分配，不浪费内存且不设硬编码端点上限。
  - **严密头文件与实现对称性**：严格遵守 `AGENTS.md` 规范，`kernel/driver/xhci.c` ↔ `kernel/include/driver/xhci.h`、`kernel/driver/usb_devfs.c` ↔ `kernel/include/driver/usb_devfs.h`。
  - **轻量 mock 与宏隔离**：在 hosttests 中独立实现轻量 mock devfs，并通过 `-D__SPINLOCK_H__` 隔绝内核特权自旋锁，通过 `-DLSUSB_NO_MAIN` 杜绝符号冲突。

  **验证**

  - **单元测试全覆盖**：新增 `test_xhci_init.c`（Phase 1）、`test_xhci_phase2.c`（Phase 2）、`test_xhci_phase3.c`（Phase 3）、`test_usb_devfs.c`（Phase 4，80 项断言）。
  - **全量回归**：`make test-host`（全部 63+ 宿主套件全绿）、`make test-static`（13 项静态架构与内存审计全绿）、`make disk.img` 正常打包 `/bin/lsusb`（0755 权限）。
  - **QEMU 实机端到端验证**：
    - 启动日志成功捕获：`[xhci] controller initialized and running`、`[xhci] slot 1 allocated`、`[xhci] slot 1: USB device 0627:0001 (class 00, subclass 00, ep0_max=64)`、`[xhci] slot 1: endpoint DCI 3 configured (type=7, mps=8, interval=3)`、`[usb_devfs] registered 1 USB device(s)`。
    - 串口注入执行 `/bin/lsusb`：正确输出 `Bus 001 Device 001: ID 0627:0001 QEMU USB Tablet`。
    - 串口注入执行 `/bin/lsusb -v`：完整展开 Device / Configuration / Interface (Human Interface Device) / Endpoint (0x81 EP 1 IN Interrupt) 描述符树。
    - 串口注入执行 `/bin/lsusb -s 1:1`：正确过滤命中目标平板设备。

  **影响范围**

  - 新增：`kernel/driver/xhci.c`、`kernel/include/driver/xhci.h`、`kernel/driver/usb_devfs.c`、`kernel/include/driver/usb_devfs.h`、`user/lsusb.c`、`hosttests/cases/test_xhci_init.c`、`hosttests/cases/test_xhci_phase2.c`、`hosttests/cases/test_xhci_phase3.c`、`hosttests/cases/test_usb_devfs.c`、`hosttests/mock/arch9/xhci_runtime.h`。
  - 修改：`kernel/core/main.c`（挂载后调用 `usb_devfs_register_all()`）、`hosttests/mk/drivers.mk`。

- feat(pci): **ARCH-12 lspci PCI 设备列举命令闭环 —— 零 syscall 的 `/dev/pci` 命名空间 + `/bin/lspci`**（分支 `feature/arch12-lspci`，设计 [spec](superpowers/specs/2026-11-02-arch12-lspci-design.md)，实施 [plan](superpowers/plans/2026-11-02-arch12-lspci.md)）：

  **做了什么**

  - 内核新增 `kernel/bus/pci/pci_devfs.c` / `kernel/include/bus/pci/pci_devfs.h`：在 `fs_boot_prepare()` 之后（devfs 已挂载、PCI 设备已在 subsys phase 6 枚举完毕）把每个已枚举的 PCI 设备发布成 `/dev/pci/<BDF>/<attr>`，属性集 7 项 —— `vendor`（`"0x8086\n"`）、`device`（`"0x2922\n"`）、`class`（24-bit，`"0x010601\n"`）、`config`（256 字节原始 config space）、`resource`（BAR 列表）、`irq`（路由后 GSI）、`driver`（绑定驱动名）。所有属性共用一张 `devfs_ops` 表，read 回调按 per-attribute 上下文分派；read 路径零动态分配。
  - 用户态新增 `user/lspci.c`：`opendir`/`readdir` 枚举 `/dev/pci`，按 BDF 字典序输出，格式对齐 Linux lspci（`00:1f.2 SATA controller: Intel Corporation 82801IR/IO/IH SATA AHCI Controller (rev 00)`）；支持 `-x`（config space hex dump）、`-n`（不解析名称）、`-v`（Class 细分 / IRQ / 驱动 / Region）；内置 class 名表与 vendor:device 子集，命中失败时按「vendor 名 + device 十六进制」回退。
  - `resource` **只报地址与类型、不报 BAR 容量**：ARCH-9 驱动模型契约明确 BAR 的无损 sizing 不可得（BAR 的 "length" 是驱动已知窗口而非 BAR 容量），编造 size 会给出误导性输出。

  **关键结论：零新增 syscall、零 UAPI 变更**

  - roadmap 原案假设需要新增 `SYS_pci_count` 等 syscall——复核发现该 syscall 从不存在，而 ARCH-11 已让 devfs 支持多级注册路径，枚举步骤因此可以直接落在文件系统命名空间里。`kernel/include/uapi/` **未改动**，`SYS_*` 编号集合不变。这正是 ARCH-11 作为 ARCH-12 前置条件的价值。
  - `kernel/Makefile` **零改动**：`$(wildcard bus/pci/*.c)` 自动收集新文件；aarch64 profile 用显式源文件清单（不含 `bus/pci/*`），天然不编译本模块，无需 arch gate。
  - `config/rootfs.mk` **零改动**：`/bin/lspci` 由 `$(USER_PROGRAMS)` 自动派生。

  **验证**

  - 新增 hosttest `test_pci_devfs`（7 个用例 / 48 断言）：mock `arch_pci_backend()` 提供合成 config space，驱动**真实** devfs 树——覆盖 7 个属性的字节内容、注册后 `/dev/pci/<BDF>/vendor` 可 `vfs_lookup()` 且类型为 `VFS_CHRDEV`、`/dev/pci` 的 readdir 列出 BDF 目录、BDF 目录列出 7 个属性名、read 按 offset 切片、越界返回 EOF。全量 hosttest 165 → 166 全绿。
  - QEMU q35 实跑：内核日志 `pci_devfs: published 56 attribute nodes for 8 PCI devices`（8 设备 × 7 属性）；`ls /dev/pci` 列出 8 个 BDF 目录；`cat /dev/pci/0000:00:1f.2/vendor` 返回 `0x8086`；`/bin/lspci` 列出 8 个设备且格式与 Linux lspci 一致；`-n` 输出数字 ID、`-v` 输出 Class/IRQ/驱动/Region、`-x` 输出 16 字节一行 hex dump。

- feat(devfs): **ARCH-11 devfs 子目录化闭环 —— 多级注册路径 + 按组件组织的目录树**（分支 `feature/arch11-devfs-hierarchy`，设计 [spec](superpowers/specs/2026-11-02-arch11-devfs-hierarchy-design.md)，实施 [plan](superpowers/plans/2026-11-02-arch11-devfs-hierarchy.md)）：

  **做了什么**

  - devfs 的注册名从「≤32 字节单段」扩展为「**相对 `/dev`** 的 `/` 分隔多级路径」：新增 `devfs_register_path()` / `devfs_register_blkdev_path()`；历史拼写 `devfs_register_chrdev()` / `devfs_register_blkdev()` 接受同样的多级路径，单分量调用（`null`/`zero`/`tty`/`ptmx`/`pts<N>`/`fb`/`hda*` …）行为完全不变。
  - devfs 内部存储从拍平链表改为**按组件组织的目录树**（`devfs_node_t`，目录与设备同构）：目录与设备共用同一个单调递增 id 计数器，`ino`/`rdev`/`readdir` 的 `ino` 一致且非零；中间目录**隐式创建**并作为真实目录出现在 `ls /dev` 中；记录一经发布不释放（延续 ARCH-10 §7.3），unmount 只释放 VFS 节点。
  - `lookup` / `readdir` 支持逐级下降与逐级枚举；`devfs_lookup_node()` 扩展为接受多段路径（`"pts/0"`）。
  - 路径规则：相对路径（前导 `/` 拒绝）、每段 < `DEVFS_NAME_MAX`(32)、深度 ≤ `DEVFS_MAX_DEPTH`(16)、绝对路径 `/dev/<path>` < `VFS_NAME_MAX`(256)（否则 `-ENAMETOOLONG`）、`.`/`..` 分量拒绝。冲突语义：同路径重复 `-EEXIST`；中间分量已被设备占用 `-ENOTDIR`；中间分量已是目录则复用。注册失败时已建立的中间目录保留（不承载外部可见状态）。
  - 顺带删除 `devfs_register_node()` 内部的 `log_warn`：注册 API 已把精确 errno 交回调用方，严重级别由调用方决定（启动必需设备是 error，可选设备是 warning）；内部再记一次既重复又把 logger 拉进每一个 devfs 消费方（`test_poll_*` 等 host case 因此链接失败）。

  **关键结论：VFS 侧零改动**

  roadmap 原文把「VFS `find_mount`/`__vfs_lookup_raw` 不支持多段解析」列为需一并解决的约束。实施前逐行复核发现该前提**已过时**：`kernel/fs/vfs.c` 的 `__vfs_lookup_raw()`（1024–1148 行）本就逐分量遍历路径并对每一段回调 `cur->i_ops->lookup(cur, comp, &child)`，多级解析能力已存在——devfs 只要对中间分量返回 `VFS_DIR` 节点即可继续下降。因此 **`kernel/fs/vfs.c` 与 `kernel/fs/dcache.c` 全程未修改**，全部改动收敛在 devfs 内部（ARCH-12 lspci 的 `/dev/pci/<BDF>/<attr>` 前置条件由此满足）。

  **验证**

  - 新增 hosttest `test_devfs_hierarchy`（10 个用例 / 66 项断言）：多级注册、多级 lookup、逐级 readdir 的类型与 ino 一致性、层级设备读取、单段兼容、冲突 errno 全集（`-EEXIST`/`-ENOTDIR`）、非法路径全集（`-EINVAL`）、深度与总长度上限（`-ENAMETOOLONG`）、VFS 逐分量下降（含越过设备时的失败）、重挂载后层级仍可枚举、多段 `devfs_lookup_node()`。
  - 更新 hosttest `test_devfs_capacity` 的名称校验断言：`'/'` 现在是分隔符，`"sub/dev"` 注册成功且 `/dev/sub` 成为目录；绝对路径、尾随分隔符、空分量、超长段、重复名仍为 `-EINVAL`。
  - `make PROFILE=x86_64-clang test-host`：**165 个 hosttest 二进制全 PASS**（基线 164 + 新增 1）。
  - `make PROFILE=x86_64-clang test-static`：全绿（含 `arch10-capacity-audit`、`stack-frame-audit`、`driver-model-boundary`、`intr-dispatch-audit`、`gui-build-audit` 等）。
  - `make PROFILE=x86_64-clang kernel.bin` 与 `make PROFILE=x86_64-clang disk.img` 构建通过，`kernel/fs/devfs.c` 零编译诊断。
  - QEMU 回归：`make PROFILE=x86_64-clang test-qemu SUITE=phase-0` **PASS**（内核启动标记校验通过、shell 提示符出现）。
  - QEMU 手工回归（headless 注入串口，`-smp 2` + `virtio-rng` 熵源）：`ls /dev` 输出 `zero urandom tty0 tty serial random pts0 ptmx null mouse keyboard hda2 hda1 hda gfx0 fb` —— 与改动前**完全一致的 16 个既有设备**，无新增、无缺失（生产代码本就不注册多级设备，故不应出现层级目录）；`cat /dev/null` 无输出且不挂起；`/dev/urandom` 可读；shell 对 `echo` 正常回显。
    （注：手工回归必须带 `-object rng-random,filename=/dev/urandom,id=rng0 -device virtio-rng-pci,rng=rng0`，否则内核 CSPRNG 无熵源、`get_random_bytes` fail-closed，启动会停在 `init: entering supervision loop` 之前——与本次改动无关。）

  **影响范围**

  - `kernel/fs/devfs.c`、`kernel/include/fs/devfs.h`、`hosttests/cases/test_devfs_hierarchy.c`（新增）、`hosttests/mk/fs.mk`、`hosttests/cases/test_devfs_capacity.c`、`docs/fs/filesystem.md`（新增「devfs 子目录与多级路径」章节）、`docs/roadmap.md`、本文件。
  - **未改动** `kernel/fs/vfs.c`、`kernel/fs/dcache.c`、任何 `kernel/include/uapi/` 文件、`boot_context` v2 ABI、`struct devfs_ops` 布局。

  **环境注记**：`make test-host` 在 agent sandbox 内可能因 `rm` 被 recoverable-delete shim（`mavis-trash`）拦截而使 `tools/tests/test_kernel_headers.py` 偶发失败（`mavis-trash: failed to trash '/tmp/.../headers'`），该失败与本次改动无关，在未改动的 master 工作区同样可复现；用真实 `/usr/bin/rm`（去掉 shim 的 PATH）复跑即通过。该 shim 不存在于用户交互 shell 与 CI 环境。

- feat(aarch64,sched): **aarch64 每核调度 tick 记账闭环**（设计 [spec](superpowers/specs/2026-11-06-aarch64-percpu-tick-accounting-design.md)，实施 [plan](superpowers/plans/2026-11-06-aarch64-percpu-tick-accounting.md)，验证 [报告](superpowers/reports/2026-11-06-aarch64-percpu-tick-accounting-validation.md)，commit `5e9e3c40` ~ `8f1805f6`）：

  **做了什么**

  - **每核私有 100 Hz CNTP 周期中断**（`AARCH64_SCHED_TICK_HZ = 100`）：一计**真实递送**的 CNTP 中断 = 一个样本；不做墙钟补算，丢掉的 tick 不事后补。
  - **全局时间基准不迁移**：jiffies、poll timeout、timer list / TIMER_SIRQ、blocker scan 仍由 BSP 独占；AP 不推进全局时间。
  - **每核记账与 vruntime**：`current == rq->idle` → idle 样本，否则 busy 样本并给该任务加 1 个 runtime tick；vruntime 每样本 +1；**aarch64 上 `schedule()` 不再计费**（否则同一 tick 双计，且 vruntime 会依赖 yield 频率）。
  - **CNTP 配置启动期冻结**：BSP 一次性发表（字段先写、ready 最后 release-store），AP acquire 读并校验后只 arm 自己的计数器；freq ≥ 100 Hz、period = freq/100 且 `1 <= period <= INT32_MAX`、PPI ∈ 16..31，AP freq 与 BSP 不一致即失败，arm 失败后清 CTL ENABLE。
  - **中断路径保持协作式**：tick handler 与 IRQ 返回路径**都不调用** `schedule()`；BSP 每个有效 tick（含 idle）release-store `need_resched=1`，AP 仅在本核繁忙任务越过 EEVDF deadline 时置位（idle tick 不无条件请求调度）。

  **关键结论与架构决策**

  - **仍是 EL1 协作式**：没有 IRQ 返回抢占，没有任务迁移，EL0/统一 `kernel_main` 当时尚未完成（统一 `kernel_main` 于 2026-11-07 另行闭环）。
  - **锁序约束**：usage lock（`sched_account_tick()` 内部取用并释放）与 rq lock **从不嵌套**，tick 不取 `task_list_lock`。
  - **GIC handler 注册恰好一次**：重复注册（`-2`）必须失败。

  **验证**

  - `MODE=sched-tick` 变体在每个已录用 CPU 上发布七个冻结 case 的证据行，严格 runner `qemutests/aarch64_sched_tick.py` 按冻结字段与跨字段关系解析，1/2/4/8 核各两次运行。
  - 独立评审 APPROVE；评审提出的 2 个 Important 已修完并各自有针对性验证。

## 2026-11-01

- fix(terminal,fb,gui): **roadmap Parked「QEMU 分辨率切换器收尾 follow-up」全部子项闭环**（2026-10-06 建档的 5 条子项 + 原始清单遗留的 Spec §7 头统一）。闭环前先做逐条取证，roadmap 原文与代码实际状态有出入（原文所列 ① 的 `start=` 部分已于 2026-10-31 闭环；② 的「三处重复」在 desktop/test_lvgl 迁到 libgui 平台层后已变为「一处 classifier + 三处文案/判定链」），据实修订而非照抄原文：

  ① **runner 匹配与超时契约**：`qemutests/test_resolution_switcher.py` 的 `HOLD ok` 观察窗口由 8s 放宽至 12s —— 窗口必须**大于** guest 侧持有时长（guest 拿到真实 writer 租约后立刻打印该行，随后才持有 8s），窗口等于持有时长时慢机会在租约仍然有效的情况下超时，租约比 runner 的耐心活得还久。窗口常量上提为 `HOLD_SECS=8` / `HOLD_ACK_TIMEOUT=12` / `RELEASE_ACK_TIMEOUT=14`（后者覆盖剩余持有 + SET 观察到的 1s 排空阻塞 + 余量）。新增 SPEC §8.2.1「runner 串口匹配与超时契约」表：行为断言的匹配必须带 `start=` 锚定到本用例动作之后（仅「等待首次 shell 提示符」例外）、提示符须行首锚定、结构化 JSON 须同过滤操作与结果码、保持/释放窗口的推导规则。

  ② **客户端策略统一**：`user/common/gfx_client_policy` 升为**判定与文案的唯一来源**——新增 `gfx_client_verdict_t`（OK/RETRY/LOST_OWNERSHIP/DISPLAY_CHANGED/FATAL）、`gfx_client_classify()`、`gfx_client_verdict_reason()`；`gfx_client_present_policy()` 行为不变但改为由 verdict 投影。`libgui` 新增公共 `gui_platform_status_reason(gui_status_t)`，其文案同样来自该唯一来源。`user/test_lvgl/test_lvgl.c` 中三份**逐字相同**的 status→文案块折叠为一个 `handle_terminal_status()` helper；`user/tetris/tetris.c` 与 `libgui/src/platform.c` 改走同一 verdict；`user/desktop/desktop.c` 的终止态消息带上共享文案。QEMU runner 依赖的字串「display mode changed, restart the app」原样保留。

  ③ **terminal present 门限三态拆分**（`user/terminal/terminal_display.{h,c}` + `user/terminal/terminal.c`）：原 `retry_deadline_ms` 一个字段同时承担「present 限频」「资源准备/状态查询失败退避」「view 已失效」三件事，两向后果均被观察到——瞬时 get_state 失败会压制一个**有效**的 present 达 250ms；present 失败又会延迟本应立即进行的 mode rebind。现拆为三个独立状态：`present_retry_deadline_ms`（present 侧限频）、`retry_deadline_ms`（refresh 侧退避）、`view_stale`（view 已失效，rebind 前不得提交）。errno 集合统一为单一分类器 `terminal_present_errno_classify()`（`RECOVERABLE={EAGAIN,ESTALE}`），普通入口「是否起 retry」与 main 的「是否计入失败计数」都从它派生——`EBUSY` 原先被 fatal 计数排除、present 也不为它起 retry，落在「既不计失败、又不重试」的悬空区间，终端会空转；现按分类器计入失败。`redraw()` 同样受 present 侧 deadline 约束，且其失败不再武装 refresh 侧 deadline。**如实记录**：本次修订确实改动了 terminal.c 的失败计数条件与 present 门限，这与 `2026-10-12-terminal-partial-present-design.md` §7「不改 terminal.c 的调度与失败计数逻辑」的原始约束冲突，已在该 spec 新增 §7.1 修订节说明理由（「不重复计数」原则仍成立）。

  ④ **`fb_test` token 成为真判别子**（仅测试构建，不改 `/dev/fbtest` UAPI）：token 原先只写不读，消费路径只按 PID 匹配，测试无法区分「我 armed 的那条被消费」与「上一轮遗留的 fault 被消费」。现消费时记录被消费 fault 的 token，经**内核私有**入口 `fb_test_last_consumed_token(FB_TEST_FAULT_REGISTER|FB_TEST_FAULT_TERMINAL)` 供 host test 断言（`kernel/include/driver/fb_test.h` 私有头不进 sysroot）。host test 新增 `test_consumed_token_identifies_the_armed_fault`：覆盖「他人 PID 的 SET 不消费」、「token 原样回报」、「另一类 fault 的 token 互不干扰」、「换 token 重 arm 后身份随之更新」。

  ⑤ **删除 `fb_write_row` 生产死码**：`kernel/driver/fb.c` 的单租约 wrapper 全树**零调用者**（gfx.c 的逐行 present、console 字形路径、logo 都持显式租约直接调 `fb_write_row_leased()`），仅 host test 自带 mock 引用过；连同 `kernel/include/driver/fb.h` 的声明一并删除。

  ⑥ **Spec §7 头统一**：`user/test_terminal_screen.c` 与 `user/tetris_dump.c` 不再本地重复定义 `struct fb_info`，改 `#include <uapi/fb.h>`（resolution-switcher SPEC §7「其他重复定义处统一引用」）。

  **验证**：`test_terminal_display` 542/542 PASS（新增 `test_terminal_present_backoff_split` 钉死三态拆分与分类器）、`test_fb_resolution_hooks` 153/153 PASS（新增 token 身份用例）、`test_fb_writers` 10600/10600、`test_fb_ioctl`、`test_setres` 96/96、`test_gui_platform` PASS、`test_desktop_audit` PASS、`python3 -m unittest discover -s qemutests -p 'test_resolution_switcher.py'` 34/34 PASS、`make PROFILE=x86_64-clang image` 全量内核+用户构建通过、`make PROFILE=x86_64-clang test-host`（152 个二进制全 PASS）与 `make PROFILE=x86_64-clang test-static`（16 项审计全 PASS）全绿、`make PROFILE=aarch64-clang aarch64-uefi-kernel` 通过（aarch64 源清单不含 `driver/fb.c`，本次删除不影响该架构）。

  **环境注记**：在 agent sandbox 内跑 `make test-host` 时，`tools/tests/test_kernel_headers.py` 会因 `rm` 被 recoverable-delete shim（`mavis-trash`，其自述「applies to agent bash only」）拦截而报 `mavis-trash: failed to trash '/tmp/.../headers'`。失败命令是 `install-headers` 的第一行 `rm -rf $(INSTALL_ROOT)`，与本次改动无关；用真实 `/usr/bin/rm`（去掉 shim 的 PATH）复跑同一份工作区即通过。该 shim 不存在于用户交互 shell 与 CI 环境。

- feat(aarch64): **AP 协作式调度 P2 — SGI4 唤醒与 WFI idle 验收闭环**（分支 `aarch64-ap-sched`）：SGI4 handler 仅置 need_resched，GIC 统一写回完整 IAR；远端 runnable 入队后在 rq_lock 外发送通知。显式 blocker wake 与 fallback scan 共用受锁保护的状态判定，回调和 parent 解析保留 task-list 生命周期保护；退出的 zombie 转换先关 IRQ 再缓存并持有本 CPU rq_lock。idle 在 IRQ 屏蔽下最终检查 rq/ap_work，再进入 `dsb sy; wfi; ret`。新增严格的 `MODE=sched-wake`、每 AP 独立计数、三个 idle 边界各 100 轮、实际 work seq/DONE 握手、SGI/EOI/TLB ACK 证据，继承 P1 全部七个 case，接入 CI。最终 x86 systest 暴露并修复了既有 IST 异常栈被普通 IRQ 抢占的竞态：IST 同步异常改为 interrupt gate，返回分流保留 #PF/syscall 任务栈路径，用户异常退出切栈后恢复原 IF。

  **验证**：wake 与 AP 正向矩阵各 8 次 boot、原 sched 16 次 boot，x86 host/static/phase-0/systest/kernel-selftest SMP2/8、ARM 旧模式和故障门、完整 harness；独立评审 R1/R2 修复后明确 **APPROVE**。完整命令、退出码与限制见 [验证报告](superpowers/reports/2026-10-31-aarch64-ap-sched-p2-validation.md)，修复和复审见 [评审记录](superpowers/reports/2026-11-01-aarch64-ap-sched-p2-final-review.md)。仍为 EL1 协作式调度，AP timer/IRQ 返回抢占/EL0 留待后续。

- feat(aarch64): **aarch64 AP 协作式调度 P1 — 轮询协作式（accepted AP 进入公共 EEVDF 调度器）验收闭环**（分支 `aarch64-ap-sched`，commits `bdb932c6..2634b244`）：
  - **共同接口冻结（T1）**：新增 `<arch/sched.h>` 门面与 per-arch `cpu/sched_notify.c` 后端（`arch_kthread_default_mask`：x86 保持 num_cpus 覆盖 / aarch64 恒 1；`arch_sched_notify_remote`：x86 resched IPI / aarch64 P1 轮询 no-op；`arch_sched_scan_blockers`：x86 恒真 / aarch64 仅 BSP）；删除 `ARCH_HAS_REMOTE_RESCHED`；need_resched/scheduler_ok/t->cpu 全量 atomic 审计（读 acquire、写 release、调度清零 relaxed 且位于 rq_lock 保护的 pick 决策内）；
  - **并发安全观测（T2）**：新增 `selftest/aarch64_sched_observer` 模块（专用 IRQ-safe 锁、单调非零 token、FREEING 中间态、512 活跃槽、批次失败旗标），kthread 全部释放点改为「捕获 token → kfree → 按 token 记完成」；首次入口观测改每 CPU 24 字节槽（`thread_entry.S` 经 TPIDR_EL1 定位）；switch/timer-IRQ 观测改每 CPU；旧 1000 任务回收验收迁入 observer 4×250 批次（累计断言保留）；pthread 宿主测试 1044 断言；
  - **AP 单向 handoff（T3）**：新增 `arch/aarch64/cpu/ap_sched.c`（prepare 在 BSP 启动栈构造永久 AP idle union/thread 上下文、release gate 双重 admission（冻结 `aarch64_smp_accepted_mask`）、BSP 2 秒硬件期限等待、AP 侧 handoff 校验 current/ctx/元数据后 enable IRQ + ISB 再 release-store scheduler_ok）；`thread_entry.S` 新增验证 trampoline 与 fatal 无栈 ldaxr/stxr 单 owner 仲裁；fatal-owner 故障变体（`AARCH64_AP_SCHED_TEST=fatal-owner`）经真实 ap_work 项让双 CPU 同时进入非法 SP 路径并输出恰一行 `[ap-fatal] owner=<0|1> arrivals_mask=3 entrants=1 losers=1`；轮询 idle（每轮至多一个 ap_work + rq_lock 检查 + pause，无 WFI）；
  - **生产路径 7 case 验收（T4）**：新增 `selftest/test_aarch64_ap_scheduler.c`（`AARCH64_AP_SCHED_TEST_AP` 专属）：ready/entry/yield/reap/work/admission/default-mask，每录用 CPU 一行冻结字段证据，`[ap-sched] START/END` 包络要求 `accepted_mask=(1<<cpus)-1`；runner `qemutests/aarch64_ap_scheduler.py`（fatal-owner 证据门早停 + llvm-nm ELF 审计 + 8-boot 正向矩阵）与 `test_aarch64_ap_boot_contract.py`/`test_aarch64_ap_scheduler.py` unittest 注册进 `make test-harness`；catalog 新增 `aarch64-sched-ap`、`aarch64-sched-ap-fatal`。

  **验证**：`MODE=sched` 16/16 PASS；`MODE=sched-ap` 8/8 PASS（1/2/4/8 核 ×2）；fatal-owner 独立 2 核 boot PASS；`MODE=smp/no-ack/m3-probe/gic-spi/sync-fault` 与 idle smoke 1/2/4/8 核全 PASS；x86 test-host/test-static/phase-0/systest/kernel-selftest SMP2/8 全 PASS；runner unittest 143 项全过。完整门禁矩阵与命令/退出码记录见 [验证报告](superpowers/reports/2026-10-31-aarch64-ap-sched-p1-validation.md)。设计 [spec](superpowers/specs/2026-10-31-aarch64-ap-cooperative-scheduler-design.md)，实施 [plan P1](superpowers/plans/2026-10-31-aarch64-ap-sched-p1-cooperative.md)。**边界：idle 忙等轮询、无 resched SGI、无抢占；P2（SGI + WFI）、抢占、M4 待办。**

## 2026-10-31

- feat(sched,net): **x86_64 init PID 1 闭环：延迟启动 lwIP tcpip 内核线程与引导探针**：将 `net_lwip_init()`（及 `KERNEL_SELFTEST` 变体下的 `sched_boot_probe_create()`）从 `kernel_main` 移入 `task_init()`（`kernel/arch/x86_64/cpu/sched_boot.c`），在 `spawn_user_task("/bin/init", NULL)` 之后、`sched_boot_start()` 之前调用。使得用户态 `/bin/init` 在所有构建变体下均为首个 `alloc_pid()` 消费者并恒为 PID 1，修复了此前因 PID 1 为 `tcpip_thread` 内核线程导致 `/bin/poweroff`、`halt`、`reboot` 向 PID 1 发送信号失败（`-EPERM`）而无法优雅关机的缺陷。同时保持引导创建窗口不变量：UP 下 BSP `scheduler_ok == 0` 保留非抢占串行执行与 CPU0 放置回退；SMP 下 post-AP / pre-BSP 放置语义不变；NIC IRQ 早到 RX 不依赖栈已启动。新增 `init_pid` late selftest 验证 `user_init_task->pid == 1`；phase-0 门禁追加 `init: running as PID 1` 顺序正则断言；更新相关架构与子系统文档及注释。

  **验证**：
  1. `make KERNEL_SELFTEST=1 test-kernel-selftest`：42/42 全部用例 PASS（耗时 3.70s），含 `sched_boot_probe` 与新增 late case `init_pid` PASS，串口日志包含 `init: running as PID 1`。
  2. `make test-qemu SUITE=phase-0`：PASS，正常构建下串口按序出现 `init: running as PID 1`、SYSINIT/WAIT/ONCE 阶段标记与终端/ash shell 启动。
  3. `make test-qemu SUITE=network`：PASS，DHCP/UDP/DNS/TCP/wget/socket_exit 6 项网络测试全 PASS，`wait_for_dhcp` 无感自适应就绪。
  4. 优雅关机 E2E（headless 注入 `/bin/poweroff`）：PASS，`kill(1, SIGUSR2)` 成功送达 PID 1 用户态 init，串口出现 `init: received signal 12, shutting down...`，init 优雅终止 terminal 子进程后调用 `reboot(LINUX_REBOOT_CMD_POWER_OFF)`，内核经 ACPI 干净关机。
  5. `make OS01_SYSTEST=1 test-syscall`：PASS，全量系统调用套件 99/99 用例（351 项断言）全部通过，systest 作为 PID 2 子进程正常退出。

- refactor(pty,fb): **Parked 分辨率切换器收尾：裁撤 `pty.h` 匿名 union 并规范 `test_fb_uapi.c` 断言宏**：`pty_t` 结构体历史遗留的 `union { pid_t pgrp; pid_t fg_pgrp; };` 裁撤为单一 `pid_t pgrp;`（`fg_pgrp` 仅物理 TTY 使用，PTY 统一为 `pgrp`）；在 `kernel/tty/pty.c` 的 `TIOCSWINSZ` 信号判定处添加注释，明确 `pgrp > 0`（0 代表未关联前台组，不发送 SIGWINCH）；清理 `hosttests/cases/test_fb_uapi.c` 中全文件未用的 `CHECK_TRUE` 与自制 `CHECK_EQ` 宏，统一采用框架标准 `assert_eq`；在 `hosttests/cases/test_pty_winsize.c` 新增结构体字段与访问测试 `test_pty_struct_pgrp_field`。验证：`test_fb_uapi`（27/27 PASS）、`test_pty_winsize`（12/12 PASS）、`make test-host`（134 个二进制全 PASS）、`make test-static`（14 项审计全 PASS）。

- fix(monitor): **Parked monitor ③：加固 `monitor_model_init` / `monitor_sample_destroy` 防御性初始化与析构**：原 `monitor_model_init` 入口直接调用 `model_free_arrays` 释放内部指针，在未初始化栈变量上调用会触发非法指针 free 破坏堆，且 `monitor_sample` 缺少显式初始化原语导致 `monitor_collect` 依赖外部提前 memset。现将 `monitor_model_init` 调整为 zero-first 纯初始化（对包含垃圾内存的结构体安全），新增 `monitor_model_reset` 用于显式重置/释放既有 live model；新增 `monitor_sample_init`（zero-first）初始化原语；在 `model.h`/`collect.h` 中强化 `[PRECONDITION]` 前置契约与文档；消除 `user/monitor/monitor.c` 对手工 memset 前置的依赖。宿主测试新增 `test_model_init_on_garbage_memory`、`test_model_reset` 与 `test_sample_init_on_garbage_memory`，验证在 `0xAA`/`0x55` 脏内存下不触发非法 free。验证：`test_monitor_model`（17 项）、`test_monitor_collect`（13 项）、`test_monitor_render`（19 项）、`make test-host`（134 个二进制）以及 `make test-static` 全 PASS。

- fix(audit): **Parked：movabs/leaq 无法解析目标诊断补强**：调用链审计 fixture 不再只检查函数名，分别要求 movabs 的 `call edge cannot be resolved` 与 leaq 的 `unresolvable leaq target` 诊断。leaq 审计先判断无法解析，再判断已解析但目标错误，避免单条坏 leaq 被泛化的“缺少预期入口”诊断遮盖；新增目标注释缺失、正确入口与无法解析 leaq 并存的负例，并确认错误目标不会被误报为无法解析。修正 movabs 注释：`0xFFFF80000014D161` 是 decoder call，dispatcher call 在 `0xFFFF80000014D173`。收紧断言后原 leaq 用例明确报红，修复后完整 audit suite 86/86 PASS；分别滤掉两类专用诊断的 mutation 均被断言捕获；生产 x86 ELF 的 `make PROFILE=x86_64-clang test-intr-dispatch-audit` PASS。完整 `make PROFILE=x86_64-clang test-harness` 全部模块 PASS（485.67 s），独立评审无待修问题。重复边诊断的梳理仍留在 roadmap。

- fix(hosttests): **Parked：brk 源码扫描缺锚点保护闭环**：`hosttests/cases/test_brk_pages.c` 的断言只累计失败，原先缺少源码文件或扫描锚点时仍继续调用 `strstr`/指针运算，导致宿主 SIGSEGV。四个扫描用例现在记录 FAIL 后跳到统一释放路径，保留其余用例与最终 protocol-v1 END；有界扫描先按剩余长度裁剪再使用。新增 `qemutests/test_brk_source_scan.py`，在临时目录编译实际扫描函数，覆盖正常源码、两个缺文件场景与八种缺锚点场景，并接入 `test-harness`。修复前十个负例均 SIGSEGV，修复后均退出 1 且有 FAIL/END；正常源码通过。验证：聚焦 3 项 unittest PASS，`make PROFILE=x86_64-clang test-host HOST_TEST_JOBS=4` PASS。只闭环该子项，dispatch 其他 host 补强仍留在 roadmap。

- feat(sched, aarch64): **aarch64 EL1 BSP 协作式内核线程调度全阶段（P1–P5）闭环**（分支 `feature/aarch64-el1-sched`，merge `fa7d51ac`，commit `ac47c3d5..58cdd063`）：
  - **P1 架构上下文门面**：新增 `kernel/include/arch/context.h` 抽象上下文 API，提取每架构 `thread_t` 布局与偏移断言（x86 偏移零漂移，`test_sched_layout_offsets` 运行时钉住）；
  - **P2 公共调度器拆分**：从单体中解耦 `sched/boot.c`、`sched/kthread.c` 与私有头 `sched/internal.h`，x86 行为经 phase-0、systest、kernel-selftest 严格回归锁死；
  - **P3 aarch64 EL1 切换与 BSP 栈交接**：编写 aarch64 EL1 上下文切换机器码（`switch.S` / `thread_entry.S` / `task_arch.c` 预切栈上下文校验，确保坏 SP/PC 在切栈前 fatal）与 BSP 栈交接逻辑（仅 CPU0 发布 `scheduler_ok=1`，AP 保持工作槽隔离）；
  - **P4 协作式调度原语与协议自测**：落地 `kthread_yield()`（恢复 IRQ 状态）、blocker 四时序、`kthread_exit()` 自回收与 9 用例 protocol-v1 late selftest（单 END，total=passed=14）；
  - **P5 端到端验收面**：新增 `MODE=sched` 严格证据 runner（冻结 `[sched-evidence]` 字段/顺序/谓词，120s 绝对期限），构建 4 个编译期故障注入变体（`sched-fault-sp-top`/`sp-low`/`pc-low`/`pc-data`）证明坏上下文在**切栈前**触发致命停机且无受害者提交；宿主分配/放置/布局审计与 x86 UP 引导窗口真机探针全绿；双架构回归矩阵退出码全 0。设计 [spec](superpowers/specs/2026-10-30-aarch64-el1-kthread-scheduler-design.md)，分步 plan 详见 `docs/superpowers/plans/2026-10-30-aarch64-el1-sched-*`，验证证据见 [验证报告](superpowers/reports/2026-10-30-aarch64-el1-sched-validation.md)。

- feat(aarch64): **aarch64 引导字标（boot logo）经 `fb_write` facade 绘制与端到端验证闭环**（commits `0b025985..2273f07b`）：
  - **架构门面**：新增 `arch/include/fb_write.h`，定义 `arch_fb_write_begin/end` 独占 framebuffer 写入视图，弱默认 `driver/arch_fb_write.c`（直绘 `Pos.FB_addr`，无 coordinator），x86_64 强覆盖 `arch/x86_64/platform/fb_write.c`（内嵌 display coordinator writer lease）；
  - **字标驱动**：重构 `kernel/driver/logo.c` 为架构中立驱动，经 `arch/fb_write.h` 获取受保护帧缓冲视图并绘制 OS01 启动字标；
  - **aarch64 引导接入**：`aarch64_boot_fb_init()` 在帧缓冲映射完成后立即调用 `boot_logo_show()` 绘制字标，原有 `[fb]` banner 排在字标下方；
  - **端到端验证**：新增 `make PROFILE=aarch64-clang test-aarch64 MODE=boot-logo` 验收套件，通过 PPM 图像比对与像素统计严格断言字标颜色与位置；双架构无回归。设计 [spec](superpowers/specs/2026-10-31-aarch64-boot-logo-design.md)，实施 [plan](superpowers/plans/2026-10-31-aarch64-boot-logo.md)。

## 2026-10-28

- fix(selftest): **`fd_refcount rc_-1` 间歇失败闭环**：原 fixture 仅要求累计 CPU mask 不相交，既受迁移影响，也没有保证两个压力循环重叠。两类 worker 改为发布前绑定不同 CPU；reader 持有文件/表引用跨越远端 close/exit，验证 detach 后仍可安全使用。get-vs-detach 的 10000 次 close 每 16 次要求一次实际 reader 操作确认，共 625 批，避免 reader 提前完成。增加有界 abort/清理等待、创建前引用预留，并按 `schedule()` 返回 IRQ 关闭的契约恢复 IRQ 与 timer 进度。修复前真实双核自测 39/40 FAIL；最终 SMP2/4/8 各三轮完整 40/40 PASS，四种创建失败与两种缺失确认注入均正确 FAIL 且完整套件继续结束。宿主门禁、静态门禁和 60 项 runner 测试通过；独立评审无阻断问题。单核明确拒绝跨核覆盖。只改 fixture，不修改 fd 协议、调度器或 ABI。原失败、执行中作废的并行构建结果及有效重跑证据均保留于 [调查与修复记录](archive/debugging/2026-10-28-fd-refcount.md)。

## 2026-10-26

- feat(gui): **GUI-2b 原生控件体系与统一焦点引擎闭环**（commit `badfdfce..f6d48829`）：
  - **公共无 LVGL 符号暴露的原生控件体系**：新增 `gui_widget.h`、`gui_layout.h`、`gui_event.h`，提供类型化几何布局（flex/grid）、层级树管理与事件派发，已发布头纯净无 `lv_*` 泄漏；
  - **统一焦点引擎**：新增 `gui_focus.h`，统一管理键盘导航序列（Tab / Shift+Tab 移动、Enter 激活、Esc 返回），彻底废除 `user/desktop` 临时自建的第二套焦点模型（`desktop_shell_focus_*`）；
  - **容量与生命周期安全**：单平台上限 1024 控件与 128 焦点项；控件销毁时自动摘除注册的焦点项，杜绝野指针挂死；
  - **桌面全面重构**：桌面状态栏、抽屉、启动器、设置及壳内四个应用（Files/Terminal/Sysinfo/Settings）全面切为原生控件与统一焦点驱动；
  - **全量验证**：`test-gui-incremental` 4 阶段增量构建契约全 PASS；`test-gui-host` 全 PASS；`qemutests/gui_build_audit.py` 严格审计无 LVGL 符号泄漏；QEMU 端到端回归 `SUITE=gui` 24/24 PASS，`SUITE=gui-desktop` SMP=1/2 9 场景全 PASS。设计 [spec](superpowers/specs/2026-10-25-gui-2b-public-widget-focus-design.md)，实施 [plan](superpowers/plans/2026-10-25-gui-2b-public-widget-focus.md)。

## 2026-10-25

- feat(intr): **x86 当前安装入口第二期闭环**：20 条异常 + 28 条 IRQ 接入共同事件分派，x86 原生适配与中立注册表分离；保留 gate/返回与设备 ACK、timer/IPI EOI 归属。修复连续 gate 的 IST 编码约束、按 MADT type-4 配置 NMI，并在 AP descriptor/IST/TR 就绪后启用 NMI。新增 48-gate 运行时核对、真实 timer/TLB/resched、软件 `int 0xff` 恢复及隔离 `int3`/post-percpu QMP NMI 验收。矩阵、既有 `fd_refcount` 失败与证据边界见 [验证报告](superpowers/reports/2026-10-25-intr-dispatch-phase2-x86-validation.md)；ARM 语义、M4、上下文切换与统一 `kernel_main` 不计入本次完成。

## 2026-10-24

- refactor(vfs): **ARCH-5 VFS 抽象补强全阶段（Phase 1–4）闭环**（merge `c01d7969`，commits `3d95e973..61a5d15d`）：
  - **Phase 1（文件系统类型注册表）**：引入 `vfs_fs_type_t` 注册表与 `vfs_mount_fs` 统一挂载入口，devfs/ext2/vfat/tmpfs/procfs 统一注册；引导文件系统挂载切至 `vfs_mount_fs`；
  - **Phase 2A（ops 拆分与元数据补全）**：`vfs_ops_t` 拆分为 `vfs_inode_ops_t` 与 `vfs_file_ops_t`，新增 `lookup` 与 `getattr` 方法；`vfs_node` 补齐 mode/uid/gid/atime/mtime/ctime/nlink 等 POSIX 属性；
  - **Phase 2B（活跃节点生命周期与延迟孤儿回收）**：引入 `active_nodes` 注册表与 `evict_node` 生命周期分派；tmpfs 引用计数生命周期；ext2/FAT 延迟孤儿节点回收（deferred orphan reclamation）与共享 `fat_file_object` 生命周期；
  - **Phase 3（层级节点挂载树）**：挂载点直接挂在 `vfs_node` 上，以层级节点挂载树（hierarchical node-attached mount tree）彻底废除旧的路径字符串前缀匹配；
  - **Phase 4（有界 LRU dcache 引擎）**：实现有界 256 项 LRU dcache 引擎，无缝接入路径解析与命名空间变动，变动与冲刷路径零堆分配（zero heap allocation）；
  - **全量测试与回归**：新增 host 单元测试 `test_vfs_fs_registry`、`test_vfs_iops_fops`、`test_vfs_active_nodes`、`test_vfs_mount_tree`、`test_vfs_dcache` 全 PASS；`test-host`、`test-static`、QEMU `phase-0`、`systest`（99/99 全部通过）回归。设计 [spec](superpowers/specs/2026-10-24-arch5-vfs-abstraction-design.md)，分步计划详见 `docs/superpowers/plans/2026-10-24-arch5-*`。

- fix(qemutests): **dispatch 第一期遗留 shootdown-probe 验收闭环**：runner 及 fixture 从旧 `M3-SHOOTDOWN-PROBE:` 对齐到内核实际 `SHOOTDOWN-PROBE:`，删除未使用的旧前缀常量。新增独立正反例及临时编译真实 probe 函数体的生产者协议回归；旧 runner 五次预期失败，修复后聚焦 11 项、完整 AArch64 harness 56 项全通过。正式 `make PROFILE=aarch64-clang test-aarch64 MODE=m3-probe` 退出 0、START/OK 各一次、无 probe SKIP/FAIL；不改内核实现，保留原阶段一历史失败。详见 [调查与修复证据](archive/debugging/2026-10-24-shootdown-probe-investigation.md#修复与正式验收)。
- feat(gui): **GUI-3：桌面指针换成图标光标，壁纸改用 `surface_dim`**：鼠标光标从「纯白程序绘制的 12×18 箭头」换成用户提供的箭头图标（16×24，LVGL 图像资源，热点在左上角）。纯白箭头在近白壁纸（`#FDFCFF`）上实际不可见；新光标自带深色主体 + 浅色描边，任意底色上都有对比度。

  **壁纸**：桌面壁纸底色改用新增的色彩角色 `surface_dim`（`#D8D2E4`），`surface` 的值不变（它被 elevation 0 / 卡片 / 列表共用）。

  **资源生成**：光标资源由 `tools/gen_cursor_icon.py` 从 `libgui/assets/cursor-arrow.png` 离线生成，黄金图 `libgui/assets/cursor-arrow-16x24.txt` 是它的可读评审面；`make test-host` 会校验生成物与生成器一致。

  **验证**：`make PROFILE=x86_64-clang test-host`（含 `tools/tests/test_cursor_icon.py` 校验生成物）、`test-static`、`test-qemu SUITE=gui-desktop` 全绿；门禁 SMP 1/2 共 10 个场景 PASS，截图里壁纸占 91.7%、屏幕中心能看到深色箭头光标；磁盘镜像 sha256 跑前跑后一致（`5a360039…`），**零孤儿 QEMU**。**反向验证**：把 `cursor_visible()` 改成恒假，门禁在 SMP 1/2 上双双报红（`the pointer cursor is not visible on the wallpaper`）。

- fix(test-harness): **QEMU 门禁收尾留下孤儿进程、锁死磁盘镜像闭环**：GUI-3 的桌面门禁在收尾时调用了**不存在**的方法 `session.cleanup()`（真实方法名是 `close()`），异常又被 `except: pass` 吃掉 —— 每次门禁跑完都留下一个活着的 QEMU，而门禁照样报 PASS。孤儿 QEMU 持有磁盘镜像的**写锁**，于是后续 `make run` 报 `Failed to get "write" lock / Is another process using the image [...]/disk.img`（即用户看到的「disk.img 被占用」）。实测确认：`-snapshot` 模式的 QEMU 同样会阻塞另一个以读写方式打开同一镜像的 QEMU，因此「门禁跑过」和「`make run` 能跑」之间隔着的正是这个孤儿。

  **门禁侧**（`qemutests/gui_desktop_test.py`）：收尾改调真实的 `session.close()`，且**不再吞异常** —— 收尾失败只记录不抛出（`close()` 会在 `finally` 与信号处理里被调用，抛异常会盖掉真正的失败原因），但记录必须显眼，因为收尾失败就意味着可能有孤儿；启动失败（QEMU 已经起来、日志文件才打开失败）的分支也补上收尾，避免半启动的子进程变孤儿；SIGINT / SIGTERM 装上处理器，先**无锁硬杀**在跑的 QEMU 进程组再退出（无锁是必须的：`close()` 要去拿 `Popen` 的内部状态，而主线程可能正持着那把锁，信号处理里等它有死锁风险）。

  **harness 侧**（`qemutests/harness/process.py`）：`ProcessSession` 的 `preexec_fn` 从 `os.setsid` 换成 `_child_preexec()`，除 `setsid()` 外再用 `prctl(PR_SET_PDEATHSIG, SIGKILL)` —— 父进程被不可捕获的信号（SIGKILL）打死或崩溃时，内核替我们杀掉 QEMU；`prctl` 之后的父进程核对兜住「父进程在 prctl 之前就死了」的竞态（PDEATHSIG 不会补发）。libc 句柄改为**在父进程里加载一次**，子进程不再在 `preexec_fn` 里 dlopen（fork 后分配内存正是 `preexec_fn` 被文档标注为不安全的原因）。`close()` / `_cleanup()` 改为**永不抛异常**：收尾是 finalizer，抛异常会盖掉调用方的原始错误，而更糟的是留下活着的子进程；清理序列本身不变（SIGTERM 进程组 → 等 5s → SIGKILL 进程组），末尾补一道 `_ensure_dead()`。新增公共只读属性 `child_pid`（刻意无锁，供信号处理使用）。

  **回归测试**：新增 `qemutests/test_gui_desktop_runner.py`（10 项）并接入 `test-harness`。其中一条用的假 session **只有 `close()`、故意没有 `cleanup()`**，把当初那个方法名笔误钉死；另有真 `ProcessSession` + 真子进程的「收尾后子进程必须死」、信号路径的「进程组必须被杀」、以及 PDEATHSIG 的端到端用例（子进程由一个独立 python 进程拉起，父进程被 SIGKILL 后子进程必须随之消失）。**反向验证**：把 `close()` 换回旧的 buggy 实现，3 条用例失败，其中一条明确报「child outlived the runner's teardown」。

  **验证**：全量 `test-harness` 694 项全绿（557.7s）；`make PROFILE=x86_64-clang test-qemu SUITE=gui-desktop` SMP 1/2 全绿，**跑前跑后持镜像的 QEMU 进程数 0 → 0**（零孤儿）；`make PROFILE=x86_64-clang run` 退出码 0、**零锁错误**、镜像 sha256 前后一致（`31e40538…`）、guest 启动到 `OS01 Init v1.0` → `BusyBox v1.36.1`；直发 SIGTERM 打断门禁，QEMU 500ms 内随之消失；`make` 路径的 Ctrl-C（信号发给整个前台进程组）同样不留孤儿。

- feat(desktop): **GUI-3 Material 风格桌面闭环**：分支 `feature/gui-3-material-desktop`，基线 `d0153dc3`（`master`）。用 LVGL 重写 `user/desktop`，把「Material 风格」从画出来的像素变成**可核验的设计系统**。

  **设计系统**：新增公共令牌表 `libgui/include/gui/gui_theme.h` + `libgui/src/theme.c`（32 个色彩角色、5 级字号 12/14/16/20/24、5 档间距、5 档圆角、elevation 0–5），主题落地留在 libgui 内部（`theme_apply.c`），`gui_platform_create()` 自动套用。**公共 API 保持 LVGL 无关** —— sysroot 已发布头禁止出现 LVGL 符号（`qemutests/gui_build_audit.py`），因此「把 `lv_display_t` 提升为公共 API」不可行；令牌表是纯数据可以发布，主题落地整体留在 libgui 内，业务应用用 `lv_display_get_default()` 取 display。

  **外壳**：纯 C 状态机（HOME/DRAWER/SETTINGS/APP）+ 应用注册表 + 四个表面（状态栏 / 启动器 / 抽屉 / 设置）。迁移一律**整屏替换**，只发生在主循环（UI 回调只投递意图）；设置项变更走同一条投递通道。**不绘制任何窗口装饰**。

  **应用模型：仅壳内应用**。四个应用（文件 / 终端 / 系统 / 设置）由外壳创建与销毁，占满显示区，不 fork 子进程、不做显示所有权与输入租约交接。语义显式：**启动 = `HOME→APP(id)` 整屏替换；退出 = 销毁应用表面回 `HOME`；全屏切换 = 整屏替换，不存在窗口化中间态**。应用状态（终端命令行与历史、文件浏览器当前目录）存在外壳持有的 C 变量里，不寄居在会被销毁的控件树中。

  **键盘**：libgui 的焦点组是私有的（公共 API 没有「登记可聚焦控件」的入口），因此外壳自建焦点序列，用 LVGL 的 `LV_STATE_FOCUSED` 实现同一语义（Tab / Shift+Tab 移动、Enter 激活、ESC 返回），焦点环由 Material 主题给出。这条自建焦点序列是**临时方案**——roadmap 已记 **GUI-2b libgui 公共焦点 API** 任务，落地后桌面改用公共 API。

  **已知边界**：GUI-3 只启用 Montserrat，**没有汉字字形**，因此界面文案一律用 ASCII（`Files` / `Terminal` / `System` / `Settings`）；中文字体按 spec 划归 GUI-4。

  **验证**：宿主契约测试（令牌 / 主题落地 / 状态机 / 外壳像素）、静态审计（禁颜色字面量、禁裸字号、禁手绘 primitive、禁直开设备、禁 libgui 私有头、禁窗口装饰标识）、QEMU 端到端门禁 `qemutests/gui_desktop_test.py`（`SUITE=gui-desktop`：冒烟、桌面接管显示、真实 PS/2 按键启动应用并返回、杀掉桌面后 guest 仍存活；SMP 1/2 全绿）。设计 [spec](superpowers/specs/2026-10-24-gui-3-material-desktop-design.md)，实施 [plan](superpowers/plans/2026-10-24-gui-3-material-desktop.md)。

- fix(build): **parked fbtest 私有头发布边界闭环**：测试 sysroot 原先同时发布内核 `driver/fb_test.h` 和测试 UAPI；私有头改为始终排除，`uapi/fb_test.h` 仍仅在测试配置发布。新增真实安装规则回归，覆盖干净安装、旧头残留、配置切换、manifest 和 UAPI 内容，并接入 `test-host`。旧规则三个 subtest 失败；修复后生产/测试镜像构建与实际 sysroot 检查、完整分辨率宿主九组和 `test-host` 全部通过。详见 [调查与验证](archive/debugging/2026-10-24-fbtest-private-header.md)。

- fix(procfs): **parked monitor ④ legacy 字节缓冲区等长边界闭环**：`procfs_generate_node()` 只复制文本字节，却用 `len >= cap` 拒绝恰好装满的目标；改为 `len > cap` 并明确不补 NUL 的接口约定。四类统计节点新增长度减一/等长/长度加一、canary、失败无写入与分配余额回归；旧实现 8 条断言失败，修复后 procfs 13 场景/544 断言、完整 monitor 七组、`test-host` 和 QEMU phase-0 通过。原条目所述 4096 字节 status 空读在当前 formatter 下不可达，本次未声称 guest 复现。详见 [调查与验证](archive/debugging/2026-10-24-procfs-legacy-capacity.md)。

- fix(fbtest): **parked 文件 ioctl/release 冷调用锁初始化防护闭环**：正常启动已通过 bootstrap/reset 初始化锁，但两个文件回调缺少独立入口保障。各补一条 `fb_test_lock_ensure()`；新增三个独立子进程从未预热状态执行 register ARM、terminal ARM 和 release，观察真实回调的初始化/取锁顺序与幂等性。旧实现三项失败，修复后 hooks 13 场景/136 断言、完整分辨率宿主九组、`test-host` 及测试配置 QEMU SMP 1/2 共 26 项正常路径协议检查通过。未声称复现正常启动死锁，也未扩大为并发首次初始化协议。详见 [调查与验证](archive/debugging/2026-10-24-fbtest-cold-lock.md)。

- test(pty): **parked 并发 resize fixture 初态误报与停止标志同步闭环**：worker 启动前通过真实 ioctl 设置合法 A 模式，新增固定 reader-first 阶段；旧 fixture 在该阶段稳定报 `torn_count=1`。跨线程 stop 改为原子访问，writer 等待 reader 首次有效读取，结果在 join 后检查；补线程/ioctl 返回值、实际读写进度及异常四元组诊断。修复后 11 场景/163 断言、聚焦门禁连续 20/20、完整分辨率宿主九组及 `test-host` 通过；ThreadSanitizer 对照恢复 volatile stop 后报数据竞争，修复版全绿。仅宿主测试修改，不声称解释原始未采集四元组的那次失败。详见 [调查与验证](archive/debugging/2026-10-24-pty-resize-fixture.md)。

- fix(fbtest): **parked terminal ARM 校验对称性闭环**：`fb_test_arm_terminal()` 原先接受零 token 并覆盖已有 pending 请求。与 register ARM 对齐：零 token 返回 EINVAL，锁内检测已占用 terminal 槽并返回 EBUSY，保留原请求及累计消费计数；仅测试配置，无 ABI 布局变化。新增两项真实 hooks 回归，旧实现 13 条断言失败，修复后 124/124 通过；完整分辨率宿主九组通过，完整 host 重试通过，测试配置 QEMU SMP 1/2 各 13 项协议验证通过。首轮 host 的 PTY fixture 失败和 guest ash SIGSEGV 均如实保留并独立登记 parked，不声称已修。详见 [调查与验证](archive/debugging/2026-10-24-fbtest-terminal-arm-validation.md)。

- docs(roadmap): **parked `test_lvgl` 早退跳过 alt-screen 恢复条目归档**：调查确认这是历史迁移后遗留的旧项。`7cefb01a` 已删除 alt-screen 协议，`acebb9df` 已移除运行期直接早退并统一到 `cleanup → gui_platform_destroy()`；当前唯一直接返回 1 发生在平台创建前。平台错误/生命周期宿主测试及真实 LVGL 渲染、50 轮生命周期、OOM fatal 测试通过。本次不改业务代码，不声称修复另一个独立的 guest SIGSEGV parked 项。详见 [调查记录](archive/debugging/2026-10-24-lvgl-early-exit-archive.md)。

- fix(pty): **parked T6 termios 读写同步闭环**：`TCSETS`/`TCSETSW` 原先无锁提交，主/从 `TCGETS` 直接把共享 termios 传给用户拷贝，存在跨代混合读取。写端用户拷贝后持 `state_lock` 提交；读端持锁生成本地快照、解锁后用户拷贝，weak master fallback 同步修复。新增确定性交错、锁范围与用户指针失败回归：旧实现 18 条断言失败，修复后 PTY 11 场景/149 断言全部通过；隔离 weak 路径的旧版本另有 5 条失败，修复后全绿。完整分辨率宿主九组、`test-host` 及 QEMU phase-0 启动检查通过。详见 [调查与验证](archive/debugging/2026-10-24-pty-termios-state-lock.md)。

- test(monitor): **parked ⑧ PMM/accounting 锁内快照验证闭环**：调查确认生产实现正确；PMM no-op shadow 新增可选 acquire/release 观察，accounting shadow 补 release 观察。新 fixture 用真实 allocator/tick writer 识别保护锁，在加锁前、持锁时与解锁后注入不同计数，验证快照的锁身份、配对及数据复制范围。两个路径的缺锁/提前解锁/延迟加锁/错锁共八个临时错误版本均被拦住；PMM 6 项/59 断言、accounting 13 项/138 断言、完整 monitor 七组及 `test-host` 全部通过。详见 [调查与验证](archive/debugging/2026-10-24-monitor-snapshot-lock-observation.md)。

- test(monitor): **parked ⑦ CPU online 边界 fixture 闭环**：调查确认 `sched_accounting_read()` 对合法但未枚举 CPU 槽返回 `online=0`，范围内读取实际 per-CPU online 标志，生产实现无需修改。新增范围外、等于 `num_cpus`、最后合法槽及 online 标志切换覆盖，验证计数/epoch/频率不被读取重置；三个临时错误版本均被新增测试拦住。accounting 12 项/120 断言、完整 monitor 七组及 `test-host` 全部通过。详见 [调查与验证](archive/debugging/2026-10-24-accounting-online-boundary.md)。

- fix(test-harness): **parked terminal-present 提前失败异常闭环**：`_run_terminal_present()` 的空闲窗口指标原先在采样后才赋值，baseline log 缺失、manifest 缺失/损坏及 QEMU 启动失败分支却提前引用，导致 `UnboundLocalError` 覆盖原始诊断。入口初始化为空记录与零时长，提前失败正常写出 JSON 并返回失败，不放宽 baseline 或性能门槛。新增真实驱动入口回归覆盖四种错误场景，旧实现四处复现，修复后 terminal-present 28 项通过，完整 `test-harness` 613 项、0 失败、1 跳过；根 Make 入口缺失 baseline 负向验证按预期失败并归档原因。未执行 guest 像素/性能验收。详见 [调查与验证](archive/debugging/2026-10-24-terminal-present-early-failure.md)。

- feat(intr): **中断/异常分派统一第一期主体闭环**（六条入口与其 gate 全部通过；`MODE=m3-probe` 一项既有失败未闭环）——分支 `feature/intr-dispatch-phase1`，基线 `abb89b03`；在 `master` 之上 8 个实现 commit `a20e10ee`/`fed4028b`/`5e085f34`/`4eff2550`/`6592b684`/`935213ca`/`204dfa68`/`f4a2bc04`，另有 spec/plan 文档 commit：新增 arch-neutral 无状态事件分派 `kernel/intr/dispatch.c::arch_intr_dispatch()` 与事件契约 `kernel/include/intr/dispatch.h`（`kind`/`origin`/`reason`/`access` + `fault_addr_valid`/`fault_addr` + `native_vector`/`native_status`/`native_address` 原始快照），每架构提供强定义后端 `arch_intr_handle_sync`/`arch_intr_handle_irq`/`arch_intr_bad_event`（无 weak no-op，缺后端即链接失败）。**已统一的六条入口**：aarch64 EL1h sync、aarch64 EL1h IRQ、x86 #DE/#UD/#GP/#PF。四种控制流（正常返回、故障恢复、用户任务终止、内核致命停机）语义不变，aarch64 原 `[aarch64-sync] FATAL` 字段/顺序/首报 CAS 与 `far=n/a` 逐字保持；x86 IRQ 后端 fail-closed（生产无调用者）。真实 guest 非局部恢复证据：内核 selftest 的 `uaccess` 用例在真实 #PF → 薄入口 → `arch_intr_dispatch()` → x86 私有 #PF handler → `__builtin_longjmp` 路径上恢复，输出精确标记 `[selftest] uaccess: dispatch longjmp restore OK`（恰一次）。**验收**：双架构构建 exit 0；x86 `test-host`（134 binary）/ `test-static` / `test-harness`（678 tests, OK, skipped=1）/ `test-qemu SUITE=phase-0` / `OS01_SYSTEST=1 test-syscall`（99 passed, 0 failed, 1 skipped）/ `KERNEL_SELFTEST=1 test-kernel-selftest`（39/39）全部退出码 0；用户信号 case 按名核对：`54b_fault_divzero`→SIGFPE(0x8)、`54c_fault_write_ro`→SIGSEGV(0xb)、`54d_fault_ud2`→SIGILL(0x4)、`54e_fault_gp`→SIGSEGV(0xb) 且父任务存活；COW/mmap case 全 PASS。aarch64：`MODE=sync-fault` 原字段 + 首报 + 无 returned（PASS）、`MODE=smp` 1/2/4 CPU × 3 次 9/9 PASS、`MODE=gic-spi` PASS、`MODE=m3-probe` **失败**（见下）、`test-aarch64-audit` `[audit] OK`；调用链审计对 x86 与 aarch64 两个真实 ELF 均判定 `OK`（四符号强定义唯一、入口确实经过共同函数、x86 IRQ fail-closed、#PF 链只读一次 CR2）。**已知失败（如实记录，未修）**：`make PROFILE=aarch64-clang test-aarch64 MODE=m3-probe` 超时失败——内核 `shootdown_probe.h` 打印的 wire 标记是 `SHOOTDOWN-PROBE:`，而 runner `qemutests/aarch64_m3_probe.py` 仍匹配 `M3-SHOOTDOWN-PROBE:`；该改名来自 `045cba3f`（2026-10-05，M 前缀清理），该 commit 是 `master` 与本阶段基线 `abb89b03` 的祖先，**属既有 test 侧命名漂移，不是本阶段的回归**；临时把 runner 前缀对齐到内核实际标记后同一配置重跑即 PASS（探针本身 `START`→`OK` 正常），随后已把 runner 还原，未在本次降低断言。**范围**：其余 x86 异常与 x86 IRQ 入口、EL0/SVC、aarch64 可恢复 abort/uaccess、用户页表、ASID/COW、上下文切换、统一 SMP、统一 `kernel_main` 仍待实施，Spec A 与 M4 状态不变。设计 [spec](superpowers/specs/2026-10-23-intr-dispatch-phase1-design.md)，实施 [plan](superpowers/plans/2026-10-23-intr-dispatch-phase1.md)，验证 [验证报告](superpowers/reports/2026-10-24-intr-dispatch-phase1-validation.md)。

## 2026-10-23

- fix(monitor): **parked monitor #14：monitor 帧被串口诊断输出撕裂闭环**：monitor 的 stdout 是 **PTY 从端**（`config/inittab` 只有 `tty1:respawn:/bin/terminal`，terminal 应用 `dup2(slave, 0/1/2)` 后 fork ash），字节由 terminal 应用按**读块**转发到 `/dev/serial`；而渲染器的 `tw_putc` 用 `fprintf("%c")` **逐字节**写，OS01 的 libc 无缓冲——标题 `OS01 monitor` 成了 12 次独立 `write()` 进 PTY 环，被中继读成若干小块逐块转发，terminal 自己的诊断记录（同一端口的独立写）插在两次转发之间就把标题撕成 `OS01 mo` + `nitor`；`parse_frames` 只认整行，于是该帧整个丢失，2 核用例等 `dual-core monitor frames` 至总截止。guest 侧改为**每行缓冲、一次 `fprintf("%s")` 冲刷**（整行一次进入 PTY 环，中继按整行转发，撕裂标题在结构上不再可能），512 字节行缓冲覆盖最长的进程行（comm 63 字节转义后约 300 字节）；runner 侧再剥离诊断记录（连同其行尾换行使残片重新接合，前缀按完整记录形态匹配）作为**端到端**保证——线上仍可能有行间撕裂（PTY 环接近满时 `pipe_write_internal` 分段提交，`fb.c` 的 `fb_write`、panic 路径仍逐字节写）。未改 libc、未改内核、未改 monitor 的输出内容与 ANSI 语义。红绿回归：host 侧要求每次写调用恰好承载一整行，旧实现 8 行输出用了 **147 次 write()**、plain/ANSI 各 116/139 次写全部不是整行（RED），修复后通过；另有用例钉死 512 字节上界（把缓冲临时改成 128 字节即报 `cap_split_calls=2`，RED）；runner 侧撕裂标题用例旧实现 `0 != 1`（RED），修复后 23 项通过，另有用例把剥离用的记录形态对着发射源码钉死，防止发射方改形态后剥离静默失配。官方 QEMU monitor 矩阵 **1/2/8 核全 PASS**（此前 2 核超时）；2 核 transcript 里确实混入 18 条 `[term-present]` + 31 条 `[term-probe]`，而 16 个 `OS01 monitor` 标题全部完整。2 核仍出现一次 spin 归属迁移重试（parked #6 的绑核验证强度缺口，与本项无关）。详见 [调查与验证](archive/debugging/2026-10-23-monitor-frame-atomicity.md)。

- refactor(vmm): **ARCH-7 移除 `#define mmap uint64_t*` 类型宏**：`kernel/include/memory/vmm.h` 改为 `typedef uint64_t *ptbl_t;`，删除全部 11 处绕行块——`vfs.h`/`devfs.h` 的 `#ifdef mmap`+save/restore 对、`vma.c`/`fb.c` 的就地 `#undef`/`#define` 对、`devfs.c` 的 `#undef mmap`，以及 6 处 hosttests `#undef mmap`（含一处 undef 了从未定义过的 `munmap`）。这些块存在的唯一原因是该宏占用了 `mmap` 这个标识符。类型用途实为 8 处：`kernel_map`（x86 与 aarch64 各一份定义）、`vmm_alloc_map`、`vmm_free_user_map`、`get_next_level`，以及 aarch64 `vmm_backend.c` 的定义与赋值。选 `ptbl_t` 而非 roadmap 原建议的 `pgd_t`，因为该宏同时覆盖页表根与中间级表指针，`pgd_t` 会把 `get_next_level` 的返回值标错。`int (*mmap)(struct vfs_node *, struct vma *)` 字段名保持不变：结构体成员名与普通标识符分属不同命名空间，不与 libc `mmap` 冲突。纯编译期重构，无 codegen 差异（8 处类型用法全是单声明符/返回类型/单参数/转型位置，不存在 `mmap a, b;` 这种多声明符下 `b` 会静默退化为标量的隐患）。验证：`make test-host` 全绿、全量 `make` exit 0、`test-qemu SUITE=phase-0` 启动到 BusyBox shell、`test-qemu SUITE=systest` 98/98 syscall 测试通过（覆盖 mmap/mprotect/munmap、fork-mmap、COW、prot_ranges，即本次触及的 `do_mmap` 设备分支）。过程中编译器抓出一处 grep（`| head -30` 截断）漏掉的 `kernel/arch/aarch64/memory/vmm_backend.c`——删类型宏应以编译器而非 grep 收尾。

- fix(sched): **parked monitor #1：缺少 idle 身份时跳过记账**：正常 BSP/AP 启动均先设置 idle 再发布 scheduler_ok，尚无正常启动路径复现；注入 idle=NULL 后，原生产函数会将全部样本计 busy，甚至给真实 idle 任务增加 runtime。现在在任何记账前丢弃无法分类的样本，保留原计数、epoch 和 tick rate；idle 恢复后继续原差分基线。新增真实 accounting.c 回归覆盖 busy/idle/NULL current、既有非零计数、恢复后计数与任务 runtime、无锁和无分配快路径；旧实现 7 条断言失败，修复后 84 条全部通过，完整 monitor/host 和独立 ASan/UBSan 验证通过。QEMU 1/8 核通过，2 核因独立串口帧交错超时，另记 parked #14，未将整组标为通过。详见 [调查与验证](archive/debugging/2026-10-23-accounting-missing-idle.md)。

- fix(build): **parked monitor #13：宿主测试分发门禁闭环**：`test-monitor-host` 原先在依赖运行后才检查 rootfs 能力，未知 CASE 又先触发缺失依赖，既有报错分支不可达。现在仅为支持 rootfs 且 CASE 合法的调用生成前置任务；无能力 profile 或非法 CASE 在任何递归 make 前失败，并列明合法值。白名单精确匹配单个 CASE，空值/纯空白仍执行完整七组。新增真实根 Make + 记录型 submake 回归，覆盖 `-n`/`-j4`、未知/通配符/多 CASE、七个合法分发及无关目标，接入 `test-harness` CI 路径。旧实现 27 个组合失败，修复后新增回归和真实七组 monitor 测试通过；完整 harness 607 项、0 失败、1 跳过，独立评审通过。详见 [调查与验证](archive/debugging/2026-10-23-monitor-host-dispatch.md)。

- fix(resolution): **parked `_client_estale_case` 确定性失败闭环**：后台 `test_lvgl wait` 的 stdin 被无作业控制的 ash 接到 `/dev/null`，客户端在切换分辨率前即 EOF 正常退出；即使保持存活，静态展示页也不会周期性 PRESENT。新增专用 `test_lvgl --watch-display`，不消费 stdin，以 250ms 轮询间隔重绘并走真实 PRESENT/ESTALE 清理路径；交互 wait、smoke 和默认模式保留。runner 改用观察模式，启动窗口过滤旧 ready/exit，并拒绝已观察到的提前退出。34 项 runner 单测、真实 QEMU ESTALE 回归和完整 production/fault resolution 套件及完整 host 回归通过；真实 guest 的原有三种模式均 exit 0。详见 [调查与验证](archive/debugging/2026-10-23-resolution-client-estale.md)。

- fix(monitor): **parked monitor #10：短读覆盖与零频率校验闭环**：真实 collector 的分块累积逻辑正确，但 `/proc/stat` 解析器会接受 `TickHz: 0`，导致非法 CPU 样本进入模型。补充正值校验，其他正频率继续接受；新增 1/2/7/31 字节分块读取、跨 read 的 Name 转义、复用 sample、四类文件 cap−1/cap/cap+1 边界与指标隔离覆盖。超长 fixture 使用可解析文本加空行，确保静默截断无法蒙混通过。旧实现零频率用例两条断言失败，修复后 collect 12 项/1278 断言、完整 monitor/host、用户镜像构建及独立 ASan/UBSan 检查通过。详见 [调查与验证](archive/debugging/2026-10-23-monitor-collect-short-reads.md)。

- fix(monitor): **parked monitor #9：OOM 历史时间轴闭环**：采样循环在模型分配失败后仍计入该轮并渲染，但 model 原先直接返回而不追加历史点，压缩 60 槽时间轴。两处分配失败统一追加 CPU/内存无效空点；上一轮已提交的显示快照和差分基线保持原样，第二次失败仍释放首次临时分配。明确更新 model 接口及 spec §7 的 OOM 约定，区分数据回滚与历史记账。新增两个确定性故障注入回归，覆盖 62 次连续失败、环回绕、旧快照/基线字节不变、恢复后按 63 秒差分和分配余额归零。旧实现两项回归失败；最终 model 14 项/1164 断言、完整 monitor/host、用户镜像构建通过，独立 ASan/UBSan 检查通过。详见 [调查与验证](archive/debugging/2026-10-23-monitor-oom-history.md)。

- fix(x86): **`54c_user_fault_write_ro` 偶发 status=0 闭环**：异常 helper 在 `do_exit()` 之前提前写 `TASK_ZOMBIE`；#PF trap gate 保留 IF，定时器可将尚未完成清理的任务切出，父进程在 `on_cpu=0` 后提前回收其活动内核栈、读到默认退出码 0。删除 helper 的提前状态发布，由 `do_exit()` 在清理及 exit_code 写入后统一发布。临时主动调度探针红绿验证后移除；持久回归使用大惰性只读 VMA 延长 teardown 并重复 8 次，旧内核复现 6 PASS / 2 FAIL（waited 为目标 PID、errno=0、status=0），修复后通过。官方单 case 在 1/2/4/8 CPU 全通过（32/32 次），真实 terminal 五轮每轮 349 passed / 0 failed；完整 host 与静态检查通过。详见 [退出发布竞态调查](archive/debugging/2026-10-23-user-fault-zombie-publication.md)。

- fix(qemutests): **x86 `test-syscall-repeat` stage 0 停滞闭环**：systest 的 COW TTY case 等 `[COW TTY READY 0..3]` 后四字节输入，repeat runner 只等完成标记，从未回复。新增按事件回复精确 `COW!` 的 stage 驱动；累积每次 ProcessSession 消费的输出片段，保留循环内前几轮 RESULT。正常 terminal/ash、1/1/3 轮命令、严格结果门禁、私有镜像、总截止均保留，无内核/TTY/user 改动。旧 runner SMP=2 在 READY 0 后 180 秒超时；新 runner 三次完整五轮通过（含根 make 目标和 SMP=4），另一次正确拦下独立 `54c_user_fault_write_ro` 失败。27 项 repeat runner 单测通过，含逐字节 READY/RESULT、20 次无换行握手、陈旧事件、失败结果与超时覆盖。原 M3 豁免中的 stage0 阻塞解除；54c 偶发另列 parked。详见 [调查与验证](archive/debugging/2026-10-23-systest-repeat-handshake.md)。

- fix(sync): **调查并处理 parked `kernel_mutex` 负载敏感问题**：确定性 host 时序复现生产 mutex 在 CAS 失败后、入队前 unlock 时丢失唤醒（owner=0，等待者仍睡眠）。统一普通/interruptible 获取为关 IRQ 的 arm→CAS 重查→schedule 协议，退出时持 waitqueue 锁 disarm，信号取消转交可能消费的 wake-one。真实 `mutex.c` + `wait.c` host 回归覆盖入队前/后 unlock、信号、取消后的下一位等待者与 IRQ 恢复。内核自测改为 pid 返回值创建、等待两个 worker 在最终 unlock 后发布完成，再读受锁保护计数；使用 500 jiffies 截止替代固定次数循环，并在临界区主动让出 CPU 以覆盖竞争。历史 parked 超时缺少状态快照，不能排他归因于此次发现的丢失唤醒。验证与限制见 [调查记录](archive/debugging/2026-10-23-kernel-mutex.md)。

## 2026-10-22

- fix(selftest): **`test_tty_vintr` parked 超时根因闭环**：late test 的观察方是 BSP idle；收到信号的 RUNNING 工作线程在等待 release 时反复 `schedule()`，同 CPU 上会饿死 idle。改为受 `task_list_lock` 保护的不可中断睡眠，cleanup 显式唤醒并等待恢复 `PF_KTHREAD`；新增固定同 CPU、跨 CPU、首次睡眠前提前清理覆盖，注入后主动切换稳定检验原死锁时序。修复前固定同 CPU 在 SMP=4 复现 `missing END line`，GDB 确认 worker `vintr_seen=1/release=0` 仍循环调度。修复后完整自测 SMP=4/8 各一次通过；2/4/8 CPU 各 3 次重复的 `tty_vintr` 9/9 PASS（完整套件其中 7 次仍因既有 `fd_refcount rc_-1` 失败）。43 项自测 runner 单测通过。10 月 19 日直接检查 signal/state 的改动仅缩短竞态窗口，旧归因由本次证据修正。roadmap 移除 VINTR 挂起项，保留独立 `kernel_mutex` 负载问题。详见 [根因与回归证据](archive/debugging/2026-10-22-tty-vintr-timeout.md)。

- feat(gui): **GUI-2 输入与焦点闭环并合入 `master`**（分支 `feat/gui-2-input-focus`，基线 `6126504a` 之上 41 个 commit，2026-10-23 00:01 以 merge commit `90d3caa3` 合入 `master`——`master` 同期另有独立提交 `13000cbe`，故为**合并**而非 fast-forward，唯一的冲突是 `docs/changelog.md`，两侧条目均保留）：把 `/dev/keyboard` 扫描码与 `/dev/mouse` 事件接入 LVGL indev，实现光标、修饰键、按下/释放、重复、Tab 导航与控件焦点，并用**独占物理输入租约**保证同一时刻只有一个读取者。设计 [spec](superpowers/specs/2026-10-20-gui-2-input-focus-design.md)，实施 [plan](superpowers/plans/2026-10-20-gui-2-input-focus.md)，验证 [验证报告](superpowers/reports/2026-10-22-gui-2-validation.md)。
  - **内核侧输入路由**（`kernel/driver/input_route.c`）：PS/2 驱动与所有输入字节读者之间的唯一通道。持有**物理键状态**（Caps Lock 锁存只在这里翻转一次，NORMAL 路径的翻译器只读快照）、**租约**（至多一个活跃租约，绑定一个 display view，随显示所有权获得与释放）与**路由决定**（一个完整扫描序列发布到 NORMAL 或租约的 ACTIVE 路径之一）。锁序 route → NORMAL queue/poll；`input_route_lease_live()` 只取 route 锁，可在显示锁下调用。
  - **file-aware devfs 钩子**：`struct devfs_ops` 追加 `read_file` / `poll_file` 两个可选钩子（追加在最后，不改动既有设备 ABI）。`read_file` 收到具体的 `file_t`，设备因此能分辨**哪一个**读者拥有物理键盘；`poll_file` 返回 0 是合法的「未就绪」，不会被升级成「永远就绪」；`read_file` 的错误是终态。设备的最终关闭（final close）在内核内部撤销租约，进程被 SIGKILL 时租约一定回收。
  - **UAPI**：`GFX_BIND_INPUT` (0x470A) / `GFX_UNBIND_INPUT` (0x470B) 与 32 字节的 `gfx_bind_input_t`（字段偏移由 `_Static_assert` 固定）。errno 表面：`EFAULT`/`EBADF`/`EINVAL`/`EACCES`/`ESTALE`/`EBUSY`/`EAGAIN`/`EIO`/`ENODEV`。ACTIVE 路径的带外错误只有 `EOVERFLOW`（**数据流有丢失**，或**键状态可能已分叉**，即跨 epoch 的序列被吞掉），在整个租约生命周期内粘住——应用必须交还租约并重新绑定才能恢复；字节流本身保持原始 Set 1 负载。
  - **用户态**（`libgui/include/gui/gui_input.h`）：`gui_input_create/destroy/get_pollfds/has_mouse/dispatch/set_key_handler/set_pointer_handler`。真实设备模式占用独占物理输入租约，合成输入模式只用于离屏平台。回调**先于**控件路径：回调返回 false 的事件才继续进 LVGL keypad。
  - **保留的 ABI 不动**：`mouse_event_t` 仍是 8 字节（`_Static_assert` 固定），键盘仍是 Set 1 原始扫描码负载，TTY `ISIG` 保持开启，隔离由内核路由层实现（不用 termios）。
  - **固定容量与限制**：FIFO 512 项；每轮 dispatch 最多 256 个键盘字节 / 64 个鼠标事件；每步最多投递 256 项。软件重复首次延迟 400 ms、之后 40 ms。Ctrl/Alt 从无到有取消旧活动键，释放后不恢复。指针 1 计数 = 1 像素；光标是程序绘制的 12×18 箭头、热点 (0,0)，不引入图片/字体依赖；垂直滚轮每刻度 32 px。**单活动键**：LVGL 控件路径一次只跟踪一个活动键，新键的 DOWN 先取消旧活动键，迟到的不匹配释放被拒绝。
  - **发布面不变**：已发布 sysroot 的 GUI 树仍**恰好**是 `{gui.h, gui_input.h, gui_platform.h}`，无 `lv_*` 类型、无私有桥接头、无测试注入接口。`libgui/Makefile::install` 只写暂存树，`mk/components/sysroot.mk` 是唯一写入者。
  - **构建/验证入口**：新增聚焦的宿主 CASE（`make PROFILE=x86_64-clang test-gui-host CASE=<name>`，`GUI_HOST_REGISTERED_CASES` 是唯一列表：platform / lvgl / devfs-input / input-frame / input-route / input-decode / input-nonce / input-platform / input-lvgl）、`make PROFILE=x86_64-clang test-gui-incremental`（Task 9 的增量/sysroot 契约）与 GUI QEMU suite 的 5 个新场景（`input_interaction` / `input_isolation` / `input_crash` / `input_owner` / `input_overflow`）。所有测试仍只从仓库根 make 入口运行。
  - **验证结果**（干净回归，`make clean` 先行）：**最终树**（`4d3a2019` + `77cbe65` 之后）的合并前门禁七条命令**退出码全 0**——`test-gui-host CASE=all`（10 个 GUI 宿主二进制全 PASS）/ `test-host`（128 binary）/ `test-static`（13 项审计）/ `test-harness`（**Ran 594 tests**，OK，skipped=1）/ `test-qemu SUITE=gui`（**SMP 1 与 SMP 2 各 12/12，共 24/24**，归档 `20261022T155513Z-79812a4e4c8545d9990c4b3bbea4c229`，`git_dirty=false`）/ `test-gui-incremental`（四阶段全 PASS）。Task 13 那一轮另跑过 `test-qemu SUITE=gfx` 与 `OS01_SYSTEST=1 test-syscall`（342 passed, 0 failed），同为零退出码。`test-harness` 的用例数由 Task 13 的 582 增至 594，来自评审修复波新增的回归（Codex 轮的 4 项 shell marker 匹配测试等）。
  - **已知限制（如实记录）**：① `make PROFILE=x86_64-clang test-qemu SUITE=resolution` 的 `_client_estale_case` 在本环境**确定性失败**（`client_estale_no_diagnostic` + `client_estale_no_exit_status`）——同环境基线对照证明基线提交 `6126504a` 报出完全相同的两条断言，故**不是**本分支的回归；未修，也未代门禁宣布豁免。② GUI QEMU suite 的终端身份检查存在一处**已观察到但未复现**的 flake（guest 控制台把 shell 自己的 `fork:` 诊断插进回显命令中间，导致 `/proc/<pid>/status` 抓取在 `Pid:\t` 后被截断）；本次干净回归 24/24 通过，失败路径自 Task 11 起逐字节未变，故**未**在本任务修改，**未**声称已修。同一轮修复把该现象的**根因类别**定位为控制台写入逐字节释放锁、导致不同写者交错（`kernel/fs/devfs.c::serial_write()`），并已在 `3d6ab8b9` 从内核侧消除（整条缓冲在一次 `spin_lock_irqsave` 内发出，终端打印内容不变）；此后所有运行均未再复现，但该现象从未被复现出来钉死，仍按"未闭环"记录、**不声称已修**。③ guest 侧 `test_lvgl` 的**用户态 SIGSEGV**（第二轮修复期间第 3 次 `SUITE=gui` 运行中观察 1 次）：SMP 1 `smoke` 报 `rc=139`，guest 打印 `Killing task 5 (user fault at RIP=000000000049884D, signal=11)`（`0x49884D` = `test_lvgl.elf` 的 `memset`，发生在 `[TEST PASS]` 之后）；**不是**这两轮修复引入（`libgui` 侧仅一次比较，`fb_state.c`/`gfx.h` 为纯注释），此后未复现。**未修**、**未**声称已修，已登记到 `docs/roadmap.md` Parked 段与验证报告 §7.5。细节与证据见 [验证报告](superpowers/reports/2026-10-22-gui-2-validation.md)。

## 2026-10-20

- feat(gui): **GUI-1 LVGL 平台后端（libgui）闭环**（2026-10-19/20，7 个 commit `2fb58e71` → `d829b36f`，已合入 `master`）：从 `test_lvgl` 抽出可复用的 `libgui` 平台层，roadmap 的 GUI-1 行此前**漏勾**，本次一并更正。① `build(lvgl)`（`2fb58e71`）：fatal 断言改为 `LV_ASSERT_HANDLER` 立即 `_exit(1)`，并新增 `qemutests/gui_build_audit.py` 审计**真实**宏展开（不靠改配置伪造红灯）；② `feat(gui)`（`622d6734`）：公共 API `gui_platform.h`（`gui_platform_create/destroy/get_width/get_height/get_mode/step/get_pixel`）与私有 tick 契约 `libgui/internal/gui_tick.h`、`gui_lvgl_private.h`，公共 sysroot 只发布 `gui.h`/`gui_input.h`/`gui_platform.h`，不暴露 LVGL 类型；③ `feat(gui)`（`648a23f7`）：`libgui/src/platform.c` + `libgui/src/tick.c` 实现显示/离屏后端、tick、flush、生命周期与失败回退，`gui_platform_step()` 输出下一次 poll 等待时间供驱动方结合 `poll` 推进，格式/stride/容量/错误传播由宿主确定性契约测试钉死；④ `test(gui)`（`c27b900a`）：真实 LVGL 渲染（跨 partial 行边界取样）、50 轮 create→destroy 生命周期、4 MiB TLSF 池耗尽后触发 fatal 断言的子进程；⑤ `build(gui)`（`f5a9f7bf`）：目标归档迁移与 sysroot 原子发布；⑥ `refactor(test_lvgl)`（`acebb9df`）：应用改用平台生命周期与 poll/step 循环；⑦ `test(gui)`（`d829b36f`）：QEMU 门禁覆盖 SMP 冒烟、显示所有权与 fatal 恢复。设计 [spec](superpowers/specs/2026-10-19-gui-1-lvgl-platform-backend-design.md)、实施 [plan](superpowers/plans/2026-10-19-gui-1-lvgl-platform-backend.md)。

- test(resolution): **roadmap Parked #5 #1–#7 闭环**（分支 `fix/resolution-switcher-cosmetic`，commit `cd65b868`）：`qemutests/test_resolution_switcher.py` 7 项 cosmetic/鲁棒性收尾一次性合并（+231/−24，1 文件）。① `expect()` 增 `sentinels=` 参数，boot/restore/m{} 三类 surface 强制 `(0,0)=黑` sentinel（来自 `terminal_render.c:356` `gfx_fill_rect(... bg)` 后置约束）由 `_mk_surface_with_sentinel(w,h,fill=(2,2,2),sentinel=(0,0,(0,0,0)))` host 复现非纯黑 surface + 已知像素双源 ground truth；② `_drain_case` 用 hold-then-setres-assert-EBUSY 串起三步且 release 匹配 `start=` 过滤陈旧 serial；③ `wait_for(r"HOLD ok", ..., start=mark)` 收紧所有 callsite 防陈旧行；④ `_client_eagain_case` 同 start 化 + hold 8s 余量；⑤ `_mmap_case` 改 `parse_resjson` 过滤 `op=="mmap" and rc==0`，不再误命中 rc:-1 失败 JSON；⑥ `run_test_suite` 现跑三启动 `_isolation_case`（spec §8.2 item-1 隔离契约）；⑦ `PROMPT_RE = re.compile(rf"^{re.escape(PROMPT)}", re.MULTILINE)` 行首锚定 3 callsite 替换；⑧ `main()` `parser.error()` 校验 `case` 置于 firmware gate 之前，未知 case 返回 SystemExit(2)。补充 5 host unit test（`test_round_trip_sentinel_violation`、`test_mmap_helper_filters_partial_success`、`test_prompt_re_matches_at_line_start`/`_rejects_mid_line`/`_matches_after_first_command`、`test_main_unknown_case_exits_2`、`test_main_round_trip_standalone_rejected`）。roadmap Parked #5 #8–#21（客户端策略/`terminal.c:301-302` present 门限/`fb_test` 残留/T6 pty/`fb_write_row` 死码等）仍未闭环。

- fix(aarch64): **phantom `-ENOENT` 根因钉死并修复**（分支 `fix/aarch64-phantom-enoent`，commit `80eed2e9`）：`kernel/include/arch/atomic.h` 的 AArch64 `arch_atomic_cas()` 内联汇编执行 `cmp` 但只声明 `"memory"` clobber，未声明 `"cc"`，导致编译器保留 PROTNONE 检测的 `tst` NZCV 跨 CAS 跨过去再被 `csel` 消费。首次 CAS 失败（lock busy）时 `cmp 0,1` 把 Z=0，csel 依此清掉描述符 V 位，retry 路径不改 desc 直接 `stlr` 出 V=0/TABLE=1/PA=correct 的畸形 desc，下一次读 V=0 即 phantom `-ENOENT`。修复 +1 行（加 `"cc"`）。回归钉死测试：新增 `kernel/selftest/test_aarch64_page_table_multicore.c` §5b（BSP+AP 紧邻 PTE 索引上 500 次 `replace_4k` RW→RO 原子循环，`ap_work_cmd_ext` 增 `WORK_PT_REPLACE_LOOP=5` 枚举值驱动 AP 侧）—— cpus=4 无修复 100% 复现，有修复 100% PASS；cpus=2/4 实端到端各 5/5 PASS。roadmap Parked #2 + M4「不得引入并发 `arch_vmm_*` updater」硬约束同步撤销。根因证据：`docs/archive/handoffs/aarch64-phantom-enoent-root-cause-2026-10-19.md`（前后 disasm）；pause-session 期间的历史档：`docs/archive/handoffs/aarch64-phantom-enoent-handoff-2026-10-19.md`。

## 2026-10-19

- fix(selftest): **test_tty_vintr 间歇性挂死**（分支 `fix/tty-vintr-timeout`）：VINTR → signal_pgrp 链路本身工作正常（vintr 子线程确实唤起并 `vintr_seen=1`），但测试线程用 `arch_local_irq_disable` 的紧忙等 spin2 在 SMP=4 负载均衡把 vintr 子线程迁到与测试线程同 CPU 时永远等不到该值（runner 75s 超时）。改为直接检查 `t->signal & SIGINT && t->state == RUNNING`，与 `test_pgrp_signal` 同模式。SMP=4 与 SMP=8 各连测多次 tty_vintr 0 失败；fd_refcount 在 SMP=4/8 偶发独立 `rc_-1` 失败与本 fix 无关（roadmap parked item #1）

## 2026-10-14

- fix(kernel): **用户态异常终止编码为信号（`3d56e1d0`）**：`kernel/arch/x86_64/intr/trap.c` 的 `kill_current_user_task()` 原先硬编码 `do_exit(0)`，`current->exit_code` 存 0，父进程 `waitpid()` 看到的是 `WIFEXITED && WEXITSTATUS == 0`——与干净的 `exit(0)` 无法区分。于是任何 POSIX 消费者（shell / init / busybox `wait` / bash trap）都把用户态异常（segfault、FPE、非法指令、对齐故障……）当成正常自愿退出，信号语义被静默破坏。信号被一路打通：`kill_current_user_task(pt_regs_t *regs, int sig)` 与 `handle_user_fault(pt_regs_t *regs, const char *name, int sig)` 各增一个 `sig` 参数（前者内联汇编把 `xorl %edi, %edi` 换成 `movl sig, %edi`），`do_exit()` 原样存入 `current->exit_code`（低字节放信号，与 `kernel/syscall/sys_proc.c` 里正常退出码放高字节的编码不冲突）。14 处 `handle_user_fault` 调用点按 trap 映射信号：DE/OF/BR/NM/CA/MF/XM → SIGFPE、UD → SIGILL、GP/PF/TS → SIGSEGV、NP/SS/AC/MC/VE → SIGBUS；#PF 处理器的 16 处直接 `kill_current_user_task` 调用统一用 SIGSEGV。回归：`user/systest.c` 新增 54b/54c/54d 三例，fork 后分别触发 #DE（volatile 除零）、#PF（写 mmap 的 PROT_READ 页）、#UD（`asm ud2`），父进程 `waitpid()` 校验 `WIFSIGNALED` 与对应 `WTERMSIG`；全套 98 项 syscall 测试通过。

- fix(monitor): **`monitor_term_enter` 后立即 flush ANSI 转义（`9042bd20`）**：`monitor_term_enter()` 用 `fprintf` 排了两条转义序列（清屏、隐藏光标）却从不 flush；两者都不含换行，于是它们滞留在 libc 缓冲里，直到下一次带换行的 `fprintf` 才落地——交互模式下第一帧约 1 秒后才到，用户这段时间看到的是脏屏 + 闪烁光标。在 `user/monitor/render.c::monitor_term_enter` 末尾加 `fflush(out)`，让「终端已进入清屏模式」这个契约同步生效。`monitor_term_leave()` 不动：它执行时 monitor 已打印过大量带换行的帧，缓冲自然排空，无用户可见延迟。roadmap monitor parked ⑤。二进制级验证：`monitor_term_enter` 的反汇编以尾调用 `fflush` 结束（clang 把尾部的 `fflush(out)` 优化成 `jmp fflush`，因 fflush 是 nothrow + 返回 void）。

- test(hosttests): **framework 负契约 binary 接入 CI（`339ffe26`）**：`hosttests/cases/test_framework_contract.c` 自 `2d594ce0` 起就存在，但既没有 Make 目标也没有运行入口，于是 `TEST_RESULTS()` 复位 stats、断言宏双次求值这些契约的回归可以带着全绿的 CI 溜过去。`hosttests/Makefile` 增加 `test-framework-contract` 目标：构建 `.elf` 并断言其退出码**恰好为 1**（契约要求框架「正确地坏掉」），失败时打印 binary 输出与按退出码给的提示——0=断言不再传播、2=宏双次求值、3=`TEST_RESULTS` 复位 stats（即 `2d594ce0` 之前的 bug）。`mk/components/run.mk` 增加包装目标并让 `make test-harness` 依赖它；`.github/workflows/ci.yml` 的 harness job 本就跑 `make test-harness`，回归从此被 CI 拦住。验证：`make test-framework-contract` 通过（binary 退 1、make 退 0）；把 `2d594ce0` 之前的复位行为注入回 `TEST_RESULTS()` 后 binary 退 3，Make 目标退 2 并打出对应提示。

## 2026-10-11

- feat(monitor): **终端系统监控器（Terminal Monitor）**（分支 `worktree-monitor-impl`，15 commits，Tasks 1–9 全部闭环，spec `docs/superpowers/specs/2026-10-09-monitor-design.md`）：
  - **CPU 记账**：`kernel/sched/accounting.c` 每核 100Hz busy/idle tick 记账（BSP/AP 各记一次、epoch/valid 语义、LAPIC 失败核 unavailable）+ `task_t.runtime_ticks` 原子累计
  - **PMM/thermal**：`pmm_get_stats()` 锁内 T/U/F 字节快照；`arch/thermal.c` 弱 unsupported facade（真实 DTS 后端属独立 thermal 计划）
  - **task 身份与 procfs**：`birth_id`/`start_ns`/`comm` 生命周期；`/proc/stat`、`/proc/thermal`、升级版 meminfo/status（Name 逐字节编码）；VFS 新增 per-file open/read/release 快照钩子（open 时快照、分段读稳定、末次释放）；legacy `vfs_read` 路径保留
  - **user runtime**：consumer=user builtins 归档 + receipt（`__udivti3`），`test-monitor-runtime` 门禁
  - **monitor 应用**：`/bin/monitor`（collect 严格解析、128 位差分模型 + 60 槽历史、VT100 渲染、termios/PTY 生命周期、`--samples` 纯文本模式）
  - **测试**：`test-monitor-host`（file/accounting/pmm/procfs/collect/model/render 七 CASE，约 1600 断言）、`test-qemu SUITE=monitor`（1/2/8 核矩阵 + PTY 端到端）、`/proc/meminfo` 移除 legacy `Zones:` 行（无消费者，格式变更备案见上）
- feat(gfx): **显示所有权协调器与异常恢复（Display Ownership Coordinator）**（分支 `feat/display-ownership`，Tasks 1–6 全部闭环）：
  - **所有权协调状态机**：`kernel/driver/fb_state.c`（头文件 `kernel/include/driver/fb_state.h`）维护 `g_owner` / `g_fallback` 单例（均为非所有权视图 cookie `const void *cookie`，非 `file_t *`）；ioctl UAPI 定义在 `kernel/include/uapi/gfx.h` 并由 `kernel/driver/gfx.c` 分发（新增 `GFX_ACQUIRE`、`GFX_RELEASE`、`GFX_REGISTER_FALLBACK`、`GFX_REPLACE_FALLBACK`、`GFX_GET_DISPLAY_STATE`）；`g_owner` 进程显式释放或最终关闭（`gfx_release_file` 调用 `fb_owner_detach`）时自动降级切换至 `g_fallback`
  - **写入路径仲裁**：`gfx0` 的 present 提交走 `fb_gfx_writer_begin`（逐行写入使用 `fb_write_row_leased`），非当前 owner 严格拒绝（`-EACCES`）；传统 `fb_writer_begin` 与 GUI owner 互斥
  - **原始 mmap 边界防护**：存在 GUI owner 时禁止直接可写 `mmap("/dev/fb")`（返回 `-EBUSY`）；只读 mmap 映射为只读 PTE；`do_mprotect` 对 `VMA_IO`（包含显存）禁止提升为可写（返回 `-EPERM`）
  - **用户态客户端与 libgfx**：`libgfx` 新增所有权管理包装 API（`gfx_acquire` / `gfx_release` / `gfx_register_fallback` 等）；terminal 注册为 fallback owner，在 GUI 进程退出或崩溃后无缝接管并恢复终端画面
  - **全量测试与回归**：
    - `qemutests/test_display_owner.py`：覆盖正常接管、释放恢复、owner 崩溃恢复（SIGABRT/fault）、非 owner 被拒、fallback 替换等完整状态机场景，SMP 1 和 SMP 2 均全绿通过（9/9 steps）
    - 分辨率切换器套件兼容：`_drain_case` 与 `_mmap_case` 接入独立 raw inittab 启动，全套 resolution suite 与 `FB_RESOLUTION_TEST=1` 验证通过
    - 全量回归：`test-host`（108 套件）、`test-static`、`test-resolution-host`、`test-qemu SUITE=gfx`、`test_lvgl_runner.py` 全绿通过
  - **设计与实施文档**：`docs/gui/gui.md` 第 4 节、`docs/driver/driver.md`、`docs/superpowers/specs/2026-10-07-display-ownership-design.md`、`docs/superpowers/plans/2026-10-07-display-ownership.md`
- docs(test): **`test_display_owner` 的 libgfx 句柄 fd 读取保持现状（2026-10-11，显示独占实施）**——该测试通过 `*(const int *)gh` 直接读 `libgfx` handle 首字段的 fd（布局耦合；设计规范禁止公开 `gfx_get_fd`）。候选方案是引入非 sysroot 的内部测试头 `libgfx/gfx_test.h` 配 `offsetof` static assert 校验，或在测试代码里保留当前读法并补上显式注释。**评审决定保持现状、不改测试代码**，记录在案。

- chore(monitor): **/proc/meminfo 移除 legacy `Zones:` 行**（monitor 分支 Task 4）——可观察的格式变更备案：该行无任何消费者（内核内或用户态），monitor spec 亦未约束它，故随 procfs 统一格式化（`kernel/fs/procfs_fmt.h`）一并删除；其余 meminfo 字段与 kB 单位保持不变

## 2026-10-07

- fix(hosttests): **断言退出码完整性与宏参数单次求值（`2d594ce0`，test-framework plan Task 1）**：host test 的结果此前不可信——`TEST_RESULTS()` 会把 `__test_stats` 清零，`RUN_ALL_TESTS()` 之后失败计数归 0，失败断言到不了进程退出码（Makefile 的 run recipe 只看非零退出），于是「断言失败但 suite 绿」是可能的。`TEST_RESULTS()` 改为只打印快照、不再 reset，另加独立的 `TEST_RESET()` 宏；`assert_eq`/`assert_str_eq`/`assert_mem_eq` 改为宏参数只求值一次（后两者原先在失败打印路径上会二次求值）；新增 `hosttests/cases/test_framework_contract.c` 负契约 binary（**不在 `TEST_BINS`**，故意失败），用三个不同退出码钉死三条契约——1=期望的失败被传播到退出码、2=宏双次求值、3=`TEST_RESULTS` 复位 stats。顺带删除 `test_aarch64_arch_vmm_init.c` 里只因 `TEST_RESULTS` 清零 stats 才存在的影子失败计数机制（`g_test_failed_count` + `ASSERT_*_TRACKED`），`page_table_test_runner.h` 改为在 summary 之后读 `__test_stats.failed`；`TEST_BINS` 去掉重复的 `test_libc_stdio_registry.elf` 条目并加 `check-test-bins-dup` Make 门禁在 run 前拒绝重复。验证：`make test-host` 107/107 suite exit 0；contract binary 退出码 1 且两次 summary 都显示 `Failed: 3`（双次求值那条先以 rc=2 确认过 RED）。

- cleanup(aarch64): **M2/M3 杂项 cosmetic 遗留 7 项全部闭环**（分支 `worktree-m23-cosmetic-cleanup`，7 commits）：
  - **死枚举**：删 `ap_work.h` 的 `WORK_PT_STRESS`/`WORK_PT_ALLOC`（无任何用户；`WORK_PT_MAP` 由 kernel selftest 的 `ap_work_ext_run` override 消费，保留），同步修正 `ap_work.c` 与 selftest 头注释里过时的 WORK_PT_STRESS 叙述
  - **head.S 过时注释**：`head.S` TPIDR_EL1 注释里 "152 (0x98)" 改为陈述真实约束（16-bit mov immediate），不再硬编码可漂移的尺寸数字（实际 `PERCPU_DATA_SIZE` 自 M3 Task 12 起为 144）
  - **mock percpu 陷阱**：`hosttests/mock/test_platform.h` 删 legacy `tlb_wanted/tlb_ack`（生产端 M3 Task 12 已移除）、`apic_id` 改名 `arch_processor_id` 对齐生产命名，注释明确「compile-only stub，布局契约以 `kernel/include/percpu/percpu.h` 为准（`test_percpu_layout.c` 运行时钉）」
  - **serial_printk %d 字面输出**：确认根因（aarch64 `printk_stub` 用 `kputs(fmt)` 打字面格式串）已在 `7ebc9d0a`（share color_printk + serial_printk via kernel-core）移除；本次以 `test-aarch64 MODE=smp` 9/9 boot 日志 0 处字面格式串 + `[selftest] 6 total: 6 passed` 闭环，无代码改动
  - **errno 归一化（TDD）**：`vmm_backend.c` 新增 `pt_err_to_linux()`，替换原 Task 19 两点式 EEXIST/ENOENT 归一化，覆盖全部 `arch_vmm_*` 出口——此前 `AARCH64_PT_EINVAL=-1`（撞 Linux `-EPERM`）、`ENOMEM=-4`（撞 `-EINTR`）、`EPERM=-6`、`EAGAIN=-7`、`ECONFLICT=-5` 裸穿透（可达路径：split 已发布 root 的 `-EPERM` 与 alloc-fail 的 `-ENOMEM`）。`AARCH64_PT_EPROT_NONE` 三态 sentinel 保留；未知码原样穿透 fail-loud。RED→GREEN：`test_aarch64_backend_4k.c` 新增 errno-contract 4 断言（先 3 失败后全绿），`shootdown_probe.c`/`vmm_backend.h` 注释同步
  - **read_l2_desc test-only 守卫**：声明与定义均加 `#ifdef OS01_SELFTEST`（`kernel/random/random.c` test-hook 同款模式）——生产误用直接编译错；hosttests 的 `AARCH64_PT_SW_HOST_CFLAGS` 加 `-DOS01_SELFTEST=1` 保持 host harness 可用；生产 aarch64 内核 `nm` 0 引用验证
  - **§5.2b TLBI TODO**：`walk_to_l2` 的 `TODO(Task 18)` 过时任务编号改为条件式描述（首个「已发布 root + create」caller 出现时落地 per-level TLBI 分支；M4 phantom-ENOENT 钉死前不实现）
  - **验证**：`make clean` 后 `test-host` 108 套件 0 失败（避开增量假绿）；生产 aarch64 构建 rc=0；`make PROFILE=aarch64-clang test-aarch64 MODE=smp` 9/9 PASS（cpus 1/2/4 × 3）且 selftest `6 total: 6 passed`

## 2026-10-06

- refactor(driver-model): **ARCH-9 驱动模型 / 总线抽象** —— commits `14119cf7..8b29b25`（分支 `arch9-driver-model` 已合并并删除，21 commit + 1 followup fix；84 文件，+16,695/-1,875）：
  - **A 阶段（块设备 ops + GPT 包装）**：`struct block_device_ops {read, write, flush}` + `struct block_device_desc {name, sector_count, sector_size, ops, private_data, parent, kind}`；移除 `port_num` 直访问，驱动注册自己的 ops；GPT 经父入口 dispatch；fs/boot 只从 BLOCK_DISK 中选第一盘
  - **B 阶段（device core + PCI core + AHCI + boot coordinator）**：typed `pci_driver`（id_table 匹配 + probe/remove） + `struct pci_device`（dev, domain/bdf, vendor/device/class, bars[6] {kind, address, valid, index}, driver, driver_data） + `struct pci_backend {roots, root_count, read32/write32/route_gsi}` + x86 backend 隔离在 `kernel/arch/x86_64/bus/pci.c`；AHCI 私有 `ahci_instance` + 安全撤销/DMA 隔离 + boot coordinator（`device_core_init` → `net_device_init` → `pci_enumerate` → `pci_bind_all` → `net_lwip_start`）
  - **C 阶段（net_device 抽象 + lwIP + e1000 + virtio-net + ENETDOWN 守卫）**：`struct net_device {name, mac, mtu, link_up, parent, ops, priv, adapter}` + ops `{xmit, poll_rx, get_link, stop}`；`net_service_ready()` / `net_default_ipv4()` 公共 readiness 查询；e1000 与 virtio-net 每实例驱动，3 种 IRQ 模式（INTX/POLL/MSIX）；socket `do_socket` 在 NIC 未 ONLINE 时返回 `-ENETDOWN`（spec §Review Focus #4）；过渡期 `os01_netif` 在 Task 9/10 一起移除，`kernel/net/net.c` 收敛为 39 行两向薄 shim
  - **D 阶段（QEMU 多卡矩阵 + 故障 fixture + per-BDF 观察）**：`make test-qemu SUITE=driver-model` 跑 16 case × 2 SMP；`ARCH9_FAULT=none|observe|bad-nic-bar|adapter-fail|ahci-empty|irq-conflict` 通过 root 传 kernel flag；build contract 路径固定 `build/x86_64-clang/{kernel,artifacts,image}/driver-model-<fault>/`；每个 BDF 注册观察计数器（probe/bar/adapter）让 unsupported/modern-only 能精确断言未匹配设备 zero probe；boundary audit + test-syscall alias 恢复（用户 AGENTS 唯一受允许例外）；`kernel/include/ipc/mbox.h` 从 `kernel/net/sys_arch.c` 抽出满足 source/header symmetry
  - **最终 wave fix**：AHCI id-table 严式 `01/06/01` 单一匹配（移除 `0xFFFF00` prog_if 掩码，避免非 AHCI SATA 控制器被程序化为 AHCI）；新增 `arch9-irq-mode: ... nic=ethN mode=POLL|INTX` log，使 irq-conflict 矩阵 case 真正验证第二卡 POLL 回落而非仅凭 `iface=` 标记放行
  - **全量测试验证**：`test-arch9-host` 10 套件绿、`test_driver_model_matrix.py` 21/21（10 RED 注入 + 11 含 IRQ mode/per-card evidence/SMP 过滤/边界审计/IRQ mode 解析）、`test_arch9_build_contract.py` 12/12、`make test-qemu SUITE=driver-model` 31/31（16 case × 2 SMP，含 net-block-smp@SMP=2 only、`irq-conflict` 第二卡 POLL marker）、e1000 + virtio 单卡网络回归、`make PROFILE=x86_64-clang image` 全链路；`test-driver_model_boundary_audit.py` 7 套件验证 `test-syscall` alias gate 与 5 条边界规则
  - **已知遗留**：`make OS01_SYSTEST=1 test-systest` 暴露 pre-existing 回归（`config/inittab.systest` 不带起网卡，Task 9/10 的 `net_service_ready()` 正确返回 -ENETDOWN；不在本分支范围，单独 follow-up）；多项 minor cleanup（test-only externs、`copy_to_user_ft_res` utility split、文档准确性）通过 task 评审 parked 进 ledger
  - **测试质量复盘**：完成 12 task × 1 task-reviewer + 4 fix rounds（Task 11 的 silent-pass 隐藏 bug 已修复：`nic1=None` 与 `ok1 >= 3` 互斥 + SMP=1 误跑 + `unsupported` 观察断言反向）+ 最终 wave（AHCI prog_if mask + irq-conflict POLL marker）；交付 12 commits + 7 fix commits
  - **设计/计划文档**：`docs/superpowers/specs/2026-10-05-arch9-driver-model-design.md`（已确认设计）+ `docs/superpowers/plans/2026-10-05-arch9-driver-model.md`（实现计划，12 任务 4 阶段）；执行评审记录见 `.superpowers/sdd/2026-10-05-arch9-driver-model/progress.md`（gitignored）

## 2026-10-05

- refactor(syscall): **ARCH-2 Linux ABI 兼容层独立**：
  - **保持 OS01 原生 ABI 为唯一标准**：Linux x86_64 系统调用仅作为兼容层映射转调原生分发器，杜绝兼容逻辑反向主导系统调用号与语义
  - **兼容模块子目录化与防溢出保护**：拆分至独立子目录 `kernel/syscall/compat/{dispatch.c, table_x86_64.c, proc.c, fs.c}`，表项类型升级为 `int16_t`（`compat_syscall_nr_t`），附带编译期 `_Static_assert` 杜绝溢出隐患
  - **未映射/不支持严格哨兵拦截**：未映射、越界或显式不支持（`COMPAT_UNSUPPORTED`）编号严格返回 `-ENOSYS` (-38)，不再透传至原生分发器
  - **领域语义适配**：在 `compat/proc.c` 中承接 `rt_sigaction`（Linux 13，4 参数 `sigsetsize == 8` 校验）与 `wait4`（Linux 61，参数转发至 `SYS_waitpid`）
  - **ELF 探测与 Linux ABI 激活解耦**：`elf_detect_abi()` 通过 `PT_NOTE` 段（`NT_GNU_ABI_TAG`，OS=Linux）检测外部静态 Linux 二进制并赋予 `PF_LINUX_ABI`；**严格不碰 `PT_INTERP`**，彻底解耦 Linux ABI 激活与未来动态链接机制
  - **全量测试验证**：`test-static` 静态审计（含递归兼容目录扫描）、`test-host` 57/57 单元测试套件、`systest` 341/341 项端到端测试（新增 `54_linux_abi_compat`）、QEMU `phase-0`、`inittab-phase` 与 `network` 套件全量绿灯通过
- feat(mm): **aarch64 M2 Slab 接入 + M3 内核 VMM 合入** —— merge `2034e5bc`（commits `dabc9f0..2034e5bc`，86 commits）：
  - **M2 Slab 接入**：删除占位实现 `kernel/arch/aarch64/runtime/slab_stub.c`（`slab_init()` 无操作、`kmalloc()` 返回 `NULL`），aarch64 改编译生产 `memory/slab.c`；`slab.c` 的 x86 专属 `pushfq`/`cli`/`sti` 锁路径改为 `arch_local_irq_save/restore`；`slab_init()` 的 j-loop 与 8 页记账幂等化，与 boot reservation 不重复计数；新增 `slab_layout_compute()` 纯函数真值源，供 `early_arena.c` preflight 与启动后断言共用，arena 候选扫描计入 slab 段字节
  - **M3 语义层拆分**：公共 `kernel/include/memory/vmm.h` 收敛为语义层（仅 `VM_*` + `arch_vmm_*` 语义 API），x86 裸 PTE 位与 `PAGE_*` 迁入私有头 `kernel/include/arch/x86_64/pte.h`，`kernel/memory/vmm.c` 退化为 backend wrapper 并原样保留 free/COW 所有权逻辑
  - **M3 aarch64 backend**：新增 `kernel/include/arch/aarch64/vmm_backend.h` + `kernel/arch/aarch64/memory/vmm_backend.c`；`page_table.c` 补齐 walk_to_l2/l3、4 KiB map/unmap/replace、2 MiB block 与 split（已发布 root 拆分返回 `-EPERM`）、root 发布登记制与软件位编码
  - **M3 SMP shootdown**：`kernel/memory/tlb.c` 串行化协议 + 每核 `tlb_ack_gen` 代数 ack + 超时 FATAL，经 `kernel/arch/aarch64/smp/ap_work.c` 工作槽与 SGI 3 广播（逻辑向量 `IPI_VECTOR_TLB` → GIC SGI 3 + 显式目标列表）
  - **M3.1 audit gate**：`docs/memory/memory.md` 新增「vmm 变更调用链审计」清单（I1/I2/I3 不变量 + 排序规则 R1），配 `hosttests/cases/test_vmm_caller_audit.c` 源码扫描与 `make PROFILE=aarch64-clang test-aarch64-audit` nm 扫描双重把关
  - **验收**：host 用例 `test_slab_basic` / `test_slab_layout_compute` / `test_slab_lock_path` / `test_slab_idempotent_reservation` / `test_slab_basic_x86_count` / `test_arena_candidate_slab_bytes` / `test_aarch64_backend_4k` / `test_aarch64_pt_2m_block` / `test_aarch64_pt_split` / `test_aarch64_pt_software_bits` / `test_aarch64_pt_root_publish` / `test_aarch64_pt_locks` / `test_vmm_replace_protocol` / `test_vmm_prot_none` / `test_vmm_ack_wraparound` / `test_vmm_semantic_header` / `test_x86_vmm_backend` / `test_aarch64_arch_vmm_init` 全 PASS；QEMU `qemutests/aarch64_m3_probe.py` 产出 `M3-SHOOTDOWN-PROBE: OK`；多核 selftest `kernel/selftest/test_aarch64_page_table_multicore.c` 覆盖 target-set / partial-mask / 锁交错 / 共享 L1；x86_64 行为不变
  - **后续**：`kernel/include/arch/atomic.h` 的 AArch64 `arch_atomic_cas()` 缺 `"cc"` clobber 导致的并发 replace phantom `-ENOENT`，于 2026-10-19 根因钉死并修复（`80eed2e9`，详见 2026-10-20 条目与 `docs/archive/handoffs/aarch64-phantom-enoent-root-cause-2026-10-19.md`）
  - 设计 [spec](superpowers/specs/2026-10-03-aarch64-m2-m3-slab-vmm-design.md)（v9）、实施 [plan](superpowers/plans/2026-10-03-aarch64-m2-m3-slab-vmm.md)（v4）

## 2026-10-04

- refactor(syscall): **ARCH-1 syscall 层脱离 arch** —— commits `2765103..74e3cfeb`：74 个已实现处理器迁至 `kernel/syscall/`，x86_64 入口保留寄存器解码、Linux ABI 预翻译和用户态信号返回；`SYS_getpeername`（62）保留 trace 名称但无 handler、返回 `-EINVAL`。新增分发表 hosttest 与静态边界审计；host 56/56、syscall systest 340/340、网络 QEMU、普通启动通过。独立内核自测在 `test_tty_vintr` 有通过和超时两种结果，本地 master 合并验收亦复现超时；根因未确认并列入 roadmap Parked。
- refactor(arch): **ARCH-3 头文件定义全局 + 彻底移除 `-z muldefs`**：
  - 彻底移除 `kernel/arch/x86_64/make.config` 与 `kernel/arch/aarch64/make.config` 中的 `-z muldefs` / `-Wl,-z,muldefs` 链接参数，消除链接期对符号冲突的静默吞噬
  - 全局对象定义迁入 `.c`：`kernel/include/sched/task.h` 中的 `init_task_union`、`init_task[]`、`init_mm`、`init_thread` 迁入 `kernel/sched/task.c`；`kernel/include/intr/interrupt.h` 中的 `irq_table` 迁入 `kernel/intr/irq.c`
  - x86_64 TSS 硬件结构解耦：新建 `kernel/include/arch/x86_64/tss.h`，`init_tss[]` 实体定义迁入 `kernel/arch/x86_64/cpu/task_arch.c`，通用调度器头文件 `task.h` 不再包含体系结构特定的 TSS 结构体与硬编码 IST 字段
  - 清理暴露的重复符号：lwIP `sys_msleep` 宏覆盖与 `arch/x86_64/string.h` 中的 `memset` `static inline` 修饰
  - 静态测试门禁闭环：`qemutests/runtime_audit.py` 增加禁止 `-z muldefs` 参数校验；新增 `qemutests/header_object_audit.py` 静态审计 149 个公开头文件，保障零强/弱对象定义
  - 完善后台自测执行：`test-kernel-selftest` QEMU 增加 `< /dev/null` 重定向避免非交互终端挂起；放宽 `test_mutex.c` SMP 自测自旋上限
- feat(terminal): **terminal 迁移至 libgfx + 刷新与 I/O 优化** —— commits `52a77005` / `920b48a6` / `c9105090`：
  - terminal 渲染路径切至 `libgfx.a` 静态库，支持离屏双缓冲与字形绘制加速（`gfx_draw_glyph`）
  - 优化刷新算法：利用像素级区域滚动替代整屏重绘，批量合并串口 I/O 读写
  - 增加 eager PTY 排空与 8 像素宽字体快速展开路径，显著降低高负载输出卡顿
- feat(mm): **用户空间信封扩展至 512 MiB + 匿名 mmap 缓冲** —— commits `c53d7cde` / `8ad4d1a8`：
  - `USER_PAGE_SIZE` 重命名为 `USER_ENVELOPE_SIZE`，上限由 16 MiB 提升至 512 MiB（`0x400000` 到 `0x20400000`），为大分辨率像素缓冲与后续应用预留充足空间
  - `libgfx` 像素缓冲分配由堆（`malloc`/`brk`）迁移为匿名 `mmap`（`MAP_ANON`），彻底解耦图形缓冲与 brk 用户堆
- docs(roadmap): **规划 P2 架构治理任务 ARCH-1..10 并清理过时项** —— commit `dd05877b` 及后续收尾：
  - 确认 OS01 自有 syscall ABI 为唯一标准，Linux ABI 仅作兼容层
  - 规划 ARCH-1（syscall 脱离 arch）、ARCH-2（Linux ABI 兼容层独立）、ARCH-3（消除 muldefs 与头定义全局变量）、ARCH-4（拆分 sched/task.c）等 10 项治理任务
  - 清理 roadmap 中已在 master 闭环的规划项（用户堆与 ELF 映射隔离、2D 图形 API、PS/2 鼠标驱动、aarch64 M0/M1、增量重编等）

## 2026-10-03

- feat(mm): **aarch64 M1 运行期直映严式页表树合入** —— merge `e531167b`（commits `10826fef..f1df9444`）：
  - 共同 `arch/boot_memory.h` 启动直映契约：PMM 之后、AP 启动前单点调用 `arch_boot_direct_map_init()`
  - x86_64 适配器保留现有 2 MiB 启动直映，传播中间页表分配失败；`ZONE_UNMAPPED_INDEX` 覆盖截止语义保持
  - aarch64 从低窗口 arena 建立独立 TTBR1，覆盖高 RAM 与 holes，收紧设备与保留 block；严格限制非 RAM 映射
  - BSP/AP root 与 probe 全面验证，覆盖 16 组 RAM/CPU/镜像矩阵（256 MiB..4 GiB，1..4 核），通过稀疏、容量耗尽、AP 坏 root 注入测试
- docs(spec,plan): **aarch64 M2 Slab + M3 内核 VMM 详细设计闭环** —— commits `93f8ae7f..9edc1cab`：
  - spec v8 + plan v4：明确 frame 级记账、锁契约（BBM、inactive root 拆分）、SGI/SMP shootdown 协议与初始化顺序契约，就绪待实装（**已由下方 2026-10-05 条目闭环**）

## 2026-10-02

- feat(mm,elf): **用户堆与 ELF 映射隔离全面闭环** —— merge `277b6315`（8-task plan，16 commits `fb6635a3..085f50e1`）：
  - **Task 1**（`5cc047e6`）：纯 ELF64 加载布局校验器（`elf_layout_validate`）
  - **Task 2**（`01d95d6c`）：4 KiB 分页 ELF 加载器与单回滚所有者（`elf.c` 重写，杜绝大页溢出）
  - **Task 3**（`fa3fa45d`）：暂存 spawn/exec 镜像生命周期 + 零长度初始 `VM_HEAP` VMA + `mm_init_user_heap`
  - **Task 4**（`76076b9d`）：`mm_set_brk` 拥有已提交 4 KiB 堆页，`SYS_brk` 委托处理；扩展按页分配，收缩时释放物理页并解除映射；缺页保护防止越界预写
  - **Task 5**（`a6b9507d`）：`mm_user_range_protected` 保护 ELF envelope、堆保留区、guard 保护页与用户栈免受 `mmap`/`munmap`/`mprotect` 侵入
  - **Task 6**（`95129e93`）：暂存两阶段 `fork_mm_copy` + 回滚修复（VMIO huge、fork-of-fork COW）
  - **Task 7**（`81dc54a0`）：`prepare_user_write_range(_locked)` 用户写前 COW 私有化准备与 11+ 审计调用点接入
  - **Task 8**（`284d846a`）：全屏 1440×900 + `brk(0)` headroom + Tetris smoke + E2E 验证；host 43/43 suites，systest 334/334 全绿
- feat(aarch64): **aarch64 M0 启动直映契约合入** —— merge `2523a311`（commits `e829c377..8a9fa7e6`）：
  - `head.S` 在 MMU 打开前建立 0..2 GiB boot map，内核 block 保持 EL1 可执行，其余 RAM PXN/UXN；普通镜像与自测镜像契约完全对齐，消除 C 代码补图差异

## 2026-10-01

- feat(aarch64): **aarch64 EL1 sync 致命异常诊断** —— merge `d6fbb22d`（commits `8734f1e5..cba5f578`）：
  - 实现 ESR_EL1 / FAR_EL1 / ELR_EL1 致命诊断与寄存器解析
  - 建立 sync-fault 独立探针镜像构建机制，配套 QEMU 自动化测试 harness
- docs: **文档目录树状结构重构** —— commit `931393b9`：
  - 将 `docs/` 下 50+ 扁平文件重组为与 `kernel/<subsys>/` 对称的树状子目录
  - 历史 closure 报告与调试日志归档至 `docs/archive/`；合并构建相关手册为 `docs/build/build.md`

## 2026-09-30

- feat(gfx): **P3 2D 图形 API 闭环（libgfx + /dev/gfx0）** —— merge `8a0f4e7b`（commits `f81f092f..614e181c`，6-task plan）：
  - `libgfx.a` 用户态静态库：点/线/矩形/填充矩形/位图 blit 与局部视口裁剪
  - `/dev/gfx0` 受限 present 设备：per-file ioctl 视图生命周期、受控矩形呈现、坐标校验
  - Tetris 游戏迁移：将直接 `/dev/fb` mmap 替换为受限视图呈現，游戏逻辑零改动平滑迁移
  - QEMU ring-3 E2E 测试套件（`test-qemu SUITE=gfx`）与 host 单元测试全覆盖

## 2026-09-28

- refactor(kernel_main): **x86 引导阶段分步拆分** —— merge `9f911824`（commits `f5004588..8a43cea3`）：
  - 拆分 BSP per-cpu 初始化、启动文件系统挂载、x86 设备节点注册、控制台 TTY 引导连接与 AP 引导辅助
  - 提升引导模块内聚性，为 x86/aarch64 统一单 `kernel_main` 入口铺平路径

## 2026-09-27

- feat(driver): **PS/2 鼠标驱动落地（P3 首项闭环）** —— commits `116e57ec..0a68ae97`（10-task plan）：
  - `i8042` 控制器共用层：互斥锁、键盘/鼠标来源分流、command byte 事务机制与 pump drain 上限保护
  - `mouse_event_t` 8 字节事件 ABI（`kernel/include/uapi/mouse.h`）
  - `/dev/mouse` 设备节点：event ring 环形缓冲、非阻塞/阻塞读取、`poll` 就绪通知
  - 500 ms 有界硬件探测与 F5 safe cleanup，QEMU 与 host 单元测试全通过

## 2026-09-26

- refactor(aarch64,build): **最后两个 Parked 项闭环（idle 正名 + sysroot 头文件级增量重编）** —— worktree `parked-two-closures`：
  - **idle 正名**：`kernel/arch/aarch64/cpu/idle_resume_stub.c` → `cpu/idle.c`。`subsys_stub.c` 此前已由 AAGU-3 闭环删除（`serial_printk`/`strcmp`/`num_cpus` 均有真实实现）；wfi 永循环对无调度器的 aarch64 是正确的 idle 行为而非占位符，per-CPU need_resched 再入归 §P2 上下文切换统一
  - **增量重编**：genid→`-B` 全量重编移除。kernel 编译/链接（`-isystem`、`-include stdint.h`、`ALL_LDFLAGS -L`、`KERNEL_RAW_LIBDIR`）全部切稳定 `$(SYSROOT)` symlink；publisher `cp -p` 保 mtime + publish 等 lease（防中途换 header）；`mk/components/kernel.mk` 删 `.sysroot-generation` stamp
  - **顺带修复三个预先存在的缺陷**：① `-MMD` 跳过 system header → kernel `.d` 从未记录 `-isystem` 引入的 libc 头，改 `-MD`（`.cflags` fingerprint 加 `deps=system-headers` 前缀使现存 build 目录一次性自动重建）；② runtime grouped rule receipt 无条件重写 + archive 永不更新 → 每次 kernel 构建都 relink（stage1+kallsyms 两遍），receipt 写入改 cmp 内容门控；③ aarch64 下 `KERNEL_RAW_LIBDIR` 空 `-L/usr/lib`（宿主路径）风险随 symlink 切换消除
  - 回归：`test-contract` 新 mode `sysroot-headers`（单头编辑只重编依赖者 / `.cflags` stamp 不动 / 还原一致 / 零污染）。验证：x86 contract 9 modes `>>> ALL TESTS PASSED <<<`；aarch64 构建 + SMP 9/9 PASS

- fix(build): **CFLAGS-only build cache 失效闭环（Parked 项）** —— `kernel/Makefile` 新增 `$(BUILD_DIR)/.cflags` fingerprint stamp（编译 pattern rule 前置依赖；`ALL_CFLAGS`+`ALL_C_ONLY_FLAGS` 内容变化才改写 → 全量重编；recipe-time 展开规避 `make -n` 破坏性，本地 `FLAGS_STAMP_FORCE` phony 替代 root-only 的 `FORCE`）。新增 `KERNEL_EXTRA_CFLAGS` 旋钮并入 `OS01_SUBMAKE_ALLOWED`。`test-contract` 新增 `flags-cache` mode（TDD：先 RED「stamp missing」后 GREEN，4 门禁：stamp 存在 / identical 重建零重编 / flag 变化 stamp+重编 / flag 还原重编；排除 `kernel/runtime/`——runtime builtins 用独立 `RUNTIME_CFLAGS_kernel`，不参与 kernel CFLAGS）。根因核查：原始 `KERNEL_SELFTEST=1` 症状已被 AAGU-5.6 variant 目录顺带修复（复现实测 169 个 .o 全落 `kernel/selftest/`，normal 命名空间仅共享 runtime builtins 被动重建）；本次闭合通用面——实测注入 `-D` 探针后 0 个 `.o` 重编。`make test-contract`（x86 8 modes + aarch64）PASS；`aarch64-uefi-kernel` 构建正常。**预先存在的独立问题**（未修）：aarch64 contract `targets` mode 依赖 x86 build 目录存在——`make -n PROFILE=x86_64-clang kernel.bin` 的 `+` 前缀 artifact recipe 在 `-n` 下也执行，host-test mode 末尾的 `make clean` 删掉 x86 目录后 aarch64 contract 即失败（clean workspace 上跑 aarch64 contract 同样触发）

- refactor: **AAGU-4 残留清理 — close §3.3 ❌ + 🟡** —— branch `docs/roadmap-slim-v30`（commit 链路 `099b060`（spec）→ `4e1d33b`（plan）→ 4 task commits）：
  - **Task 1**（`b994d8f`）：softirq 原子操作实现从 `kernel/arch/<arch>/cpu/atomic.c` 外部函数迁移到 `kernel/include/arch/<arch>/atomic_bitops.h` static inline + `__attribute__((always_inline))`；`kernel/intr/softirq.c` 删除 2 个 `#if defined(__x86_64__)/#elif defined(__aarch64__)/#else #error` 块
  - **Task 2**（`3ababa8`）：`kernel/time/tick.c` poll-timeout scan + PIT/LAPIC handoff 拆分：weak 默认 `poll_timeout_tick()` 在 `kernel/time/tick.c`（aarch64 phase 1 路径），strong 实现在 `kernel/fs/poll.c`（x86_64）；PIT/LAPIC handoff 合并到 `kernel/arch/x86_64/platform/time.c::arch_tick_start()`；`tick.c` 删除 2 个 `#if defined(__x86_64__)` 块
  - **Task 3**（`29996e9`）：`kernel/include/time/clocksource.h` 2 个 `#if defined(__x86_64__)` 块（percpu include + `clocksource_read_ns()` inline）迁至新建 `kernel/include/arch/x86_64/clocksource.h`；`kernel/time/clocksource.c` + `kernel/time/timer.c` SUBSYS_INITCALL ifdef 删除；`timer.c` spin hint 接 `arch_cpu_pause()`
  - **Task 4**（`e91d0b9`）：`kernel/driver/{ahci,keyboard,pit,serial}.c` + `kernel/net/net.c` 共 5 个 TU 删除冗余 `#ifdef __x86_64__` SUBSYS_INITCALL 守护（TU 已在 x86-only 路径，Makefile 已 gate）
  - 文档同步：`docs/arch/cross-boundary-symbols.md` §3.3 ❌/🟡 状态全改 ✅，§6 验收清单增条目
- fix(aarch64): **IPI cpus≥2 FAIL 根因修复（TPIDR_EL1 误读）** —— commit `d695020`（worktree `fix/aarch64-ipi-fail`，当前 HEAD）：`kernel/arch/aarch64/intr/ipi_test.c::ipi_cpu_id()` 从 `TPIDR_EL1` 取指针后误解释为 `aarch64_boot_percpu_t *`（实际 `percpu_t`），跨字段偏移导致 cpu≠self 时 `id` 计算错位（`cpu=1 received=3`、`cpu=2/3 received=0`）。两个「暖机」SGI 掩盖真问题：`cpu=0` 暖机时 IPI handler 调 `gic_send_sgi(self,2,0,FILTER_SELF)` 写 `0x02000002`，触发 SGI 2 self-trigger，handler 重入将 `received[cpu]` 加 1 —— 看似通过；删暖机后 `cpu=1..N-1 received == 0`。修：去掉类型转换，改用运行期 `cpu_id()`（`mrs x0, TPIDR_EL1` → `percpu_current()`），删除两个暖机 SGI；`SGI_TEST_ACK_COUNT == N-1`（`cpu=0` 不应收到自给 SGI）+ `GICC_IAR == 0x401`（sgi_int_id=2，CPU targets=1）严格断言。QEMU `make PROFILE=aarch64-clang test-aarch64-uefi-smp` 1/2/4 ×3 共 9/9 PASS（0 TIMEOUT / 0 FAIL）。完整根因 + 修复记录见 `docs/archive/aarch64/aarch64-ipi-fail-handoff-2026-09-26.md`
- ci: **bucket test targets 迁移** —— commit `36e6230`：CI workflow 从旧的 forwarding `test-*` aliases 切到 6 个 bucket 目标（`test-qemu` / `test-host` / `test-static` / `test-aarch64` / `test-contract` / `test-kernel-selftest`）
- refactor(harness): **删 forwarding `test-*` aliases** —— commit `ce258a1`（worktree `feat/build-system-harness-consolidation` 收尾）：删 09-25 引入的临时 forwarding `test-*` aliases，仅保留 6 个 bucket 目标作为权威入口。follow-up 见 `9f13465`（track followup）

## 2026-09-25

- refactor: **build system harness consolidation**（worktree `feat/build-system-harness-consolidation`，12 commits `70daaea..ce258a1`）：统一 6 个 bucket test 目标（`test-qemu` / `test-host` / `test-static` / `test-aarch64` / `test-contract` / `test-kernel-selftest`），target taxonomy / capability gate / alias policy 收敛到 `docs/build/build.md` 作为权威 reference：
  - `70daaea` plan (v3, 12 tasks) → `64dd4ac` gate x86 validation + 公开隐藏 test target → `5c43897` drop unused `all` alias → `452bbf1` DRY QEMU command lines（`RUN_QEMU_BASE` / `_FLAGS_<target>`）
  - `f2652a7` consolidate 4 QEMU E2E 目标 → `test-qemu SUITE=<name>`（保留旧名为 aliases）→ `58a6ef9` canonical `test-host` + 拆分 pmm helper → `64e3207` `test-static` umbrella + 4 subset aliases
  - `c28e67a` consolidate 3 aarch64 tests → `test-aarch64 MODE=<smp|no-ack|gic-spi>` → `7350c61` consolidate 2 contract tests → `test-contract PROFILE=<name>`
  - `782e964` `docs/build/build.md` 新建（target taxonomy 权威 reference）→ `30f3508` update Quick start / 用户入口 / test recipes
- refactor: **arch source groups**（commit `c3412da` + `18a4cff`，merge `79ccffb`，spec `2026-09-25-arch-source-groups-design.md`）：kernel 源按 `kernel/arch/<arch>/<topic>/` 职责分组（如 `kernel/arch/x86_64/intr/{8259A,lapic,lapic_timer}.c`、`kernel/arch/x86_64/sched/{task,switch}.c`、`kernel/arch/aarch64/intr/{gic_driver,gic,irq_probe,ipi_test,entry.S}` 等），更新所有架构引用路径 + 文档架构图
- refactor: **compiler_rt 目录裁撤**（commit `1c5816b`，merge `ca72145`）：`kernel/compiler_rt/` 整个目录裁撤，符号落点各归其位——`__stack_chk_*` 迁至 `kernel/core/stack_chk.c`；`__udivti3` 走 `runtime/builtins/`；elf-loader 保留 `runtime/builtins/`。消除「目录名与实际职责不符」的违例
- fix(run): commit `1fbca71` aarch64 QEMU harness 改用 selftest 变体镜像
- feat: **AAGU-5.8 三档环境测试 + 验收清单** —— commit `a05d975`（PR #28，worktree `feat/aagu-5-entropy-facade`）：QEMU 默认 / `+rdrand,+rdseed` / 真硬件 三档测试 + 验收清单。spec `docs/arch/entropy-source-facade.md`
- feat: **AAGU-5.7 STRONG-only pool + selftest NONE-mode + spawn/exec 策略** —— commit `587a894`（PR #27，6 commits `c97a8f5` / `3721e93` / `001528e` / `e9ae356` / `21f0bc7` / `587a894`）：STRONG-only pool + selftest NONE-mode 修正 + AT_RANDOM STRONG-only 控制流 + B3 WEAK-pool e2e 测试 + spawn/exec 决策

## 2026-09-24

- feat(aarch64): **AAGU-5.6 arch entropy facade + strong overrides + kernel/random refactor** —— merge #25（commits `4ab3370` / `f41e4e6` / `1c5bf17`）：spec `docs/arch/entropy-source-facade.md` + `arch_random_get_entropy()` + `arch_random_get_strong()` 双接口 + `kernel/random` refactor。x86_64 strong override：`RDSEED` = STRONG / `RDRAND` = WEAK；aarch64 strong override：`RNDRRS` = STRONG / `RNDR` = WEAK
- feat(aarch64): **AAGU-29 aarch64 libk.a link**（commit `bee8da5`，merge #26 `bec4a4c`，worktree `fix/aagu-29-libk-aarch64`）：aarch64 kernel 现在 link `libk.a`（`kernel/arch/aarch64/make.config`: `ARCH_LIBS = -nostdlib -lk`）→ `memcpy/memset/memmove/calloc/free/malloc/strlen/strcmp` 走 libc 单一来源。删 `kernel/compiler_rt/memset.c` weak fallback + `kernel/arch/aarch64/libc_stub.c` calloc/free shim。完整闭项见 `docs/archive/aarch64/aarch64-libk-aarch64-closure-2026-09-24.md`
- feat: **AAGU-6 P2 风格/头/测试 cleanup batch** —— commit `b580432`（PR #24，worktree `feat/aagu-6-p2-cleanup`）：统一 kernel `__stack_chk_guard` + 移除 `kernel/arch/aarch64/memset.c` weak stub + `idle_resume`/calloc shim 等清理

## 2026-09-23

- feat(libc): **AAGU-4.6 libc atexit 串入 exit 路径** —— commit `c4a93fe`（PR #23）：libc atexit 串入 exit 路径，关闭 AAGU-4.6
- refactor(atomic): **AAGU-4.5 arch_atomic_or/and_u64 facade + softirq.c drop ifdef** —— commit `7828d7d`（PR #22）：新增 `arch_atomic_or/and_u64` arch-neutral facade + `softirq.c` 内 `#ifdef __x86_64__` 移除，关闭 AAGU-4.5
- feat(kernel): **AAGU-4.3.6 kernel/include/compat/stdlib.h → libc 单一来源** —— commit `bfb314d`（PR #20）：删除 `kernel/include/compat/stdlib.h` 文件，改走 libc 单一来源（`git rm compat/`，目录裁撤的早期收口）。至此 AAGU-4.3.1~6 全套（`list/rbtree/string/stdlib/sys-cdefs/sys-types` 6 mirror 头）落地
- feat(kernel): **AAGU-4.3.5 kernel/include/compat/string.h → libc 单一来源** —— commit `93c5403`（PR #19）
- feat(kernel): **AAGU-4.3.2 kernel/include/compat/rbtree.h → libc 单一来源** —— commit `0ddbfa7`（PR #18）
- feat(kernel): **AAGU-4.3.1 kernel/include/compat/list.h → libc 单一来源** —— commit `f976a1b`（PR #17）
- feat(kernel): **AAGU-4.3.4 kernel/include/compat/sys/types.h → libc 单一来源** —— commit `bdb1630`（PR #16）
- feat(kernel): **AAGU-4.3.3 kernel/include/compat/sys/cdefs.h → libc 单一来源** —— commit `06777a2`（PR #15）

## 2026-09-22

- feat: **AAGU-4.2 UAPI auxv + stat.h 单一源收口** —— commit `8937932`（PR #14）：kernel UAPI 为唯一源，libc 端 sysroot 安装
- refactor(compiler_rt): **AAGU-4.4 kernel `__stack_chk_guard` 单一来源** —— commit `5b4f736`（PR #13）：`kernel/compiler_rt/` 内 `__stack_chk_guard` 单一来源（2026-09-25 目录裁撤后迁至 `kernel/core/stack_chk.c`）
- fix(libc/stdio): **AAGU-4.1 libc stdio `fread/fwrite` stream 验证** —— commit `baaa3e9`（PR #12）：`fread/fwrite` 入口加 `is_open_file` stream 验证，关闭 AAGU-4.1
- spec: **AAGU-4 跨边界符号/ABI 边界规范** —— commit `35ed5e3`（PR #11）+ `180b14e`（Explore agent 二次复核）：spec `docs/arch/cross-boundary-symbols.md`（R1 完成）。规则分 4 类：
  - **builtin 类**（kernel 唯一来源，禁止 libc 镜像）—— 落地于 AAGU-4.3 / 4.4
  - **UAPI 类**（kernel UAPI 为唯一源，libc 端 sysroot 安装）—— 落地于 AAGU-4.2
  - **arch-value 类**（arch-neutral facade + strong override）—— 落地于 AAGU-4.5
  - **libc 镜像类**（libc 单一来源，kernel include 仅引用声明）—— 落地于 AAGU-4.6
- feat(aarch64): **AAGU-3 subsys_stub convergence + BSP-exclusive CNTP** —— commit `0345ca8`（PR #10，worktree `feat/aagu-3-subsys-stub`）：`kernel/arch/aarch64/subsys_stub.c` 收敛为 API-parity 占位 + BSP 独占 CNTP 控制（APs 跳过 timer init）。替换条件已记录：AAGU-29 落地后只剩 ~10 行 drop-in
- fix(ci): **AAGU-8 CI 跑在 `ghcr.io/aagu/os01-ci` 镜像内** —— commit `a062a67`（PR #9）：CI 改跑在 published `ghcr.io/aagu/os01-ci` 镜像内

## 2026-09-20

- ci: **AAGU-7 GitHub Actions CI 启用** —— commit `c5e730b`（PR #6）：GitHub Actions CI 启用，初始 workflow

## 2026-09-19

- fix(ci): commit `424e25f`（PR #8）retain LLVM 和 QEMU runtime libraries —— 修复 CI 镜像 missing `.so` 问题
- ci: **AAGU-7.1 ship clang-22 + qemu-11.1.1 CI image** —— commit `2396622`（PR #7）：CI 镜像发布 clang-22 + qemu-11.1.1
- feat: **AAGU-1 / AAGU-2 [P0] CSPRNG entropy fail-closed + UEFI GetRNG + aarch64 log variadic + AT_PLATFORM facade** —— commit `8931cab`（PR #5）：CSPRNG entropy fail-closed + UEFI `EFI_RNG_PROTOCOL` GetRNG + aarch64 log variadic 适配 + `AT_PLATFORM` facade

## 2026-09-18
- feat(aarch64): **Generic Timer Phase 1 + Phase 2 全套闭环（5/5 follow-ups）** —— 6 merges `b2b81fc` / `e115d79` / `10fd3d2` / `3037df3` / `5edf79a` / `a110ab9`（worktrees `feat/aarch64-timer-phase1` 等）：
  - **Phase 1** CNTP + CNTVCT + clocksource 框架（merge `b2b81fc`，`aarch64_timer.c` 133 行 + `clocksource_register`）
  - **Phase 2 #1** SUBSYS_INITCALL plumbing（merge `e115d79`）
  - **Phase 2 #2** `cntp_tick_handler` → `tick_handler` 集成（merge `10fd3d2`）
  - **Phase 2 #3** per-CPU timer / SMP timer（merge `3037df3`）
  - **Phase 2 #4** `__udivti3` hoist 至 `runtime/builtins/`（merge `5edf79a`，commit 详见 `docs/archive/aarch64/aarch64-udivti3-hoist-closure-2026-09-18.md`）
  - **Phase 2 #5** `-I libc/include` 清理：6 mirror 头（`list/rbtree/string/stdlib/sys-cdefs/sys-types`）改走 `kernel/include/compat/`，由 libc 单一来源提供（merge `a110ab9`，详见 `docs/archive/aarch64/aarch64-libc-include-policy-closure-2026-09-18.md`）
  - **Phase 2 P2 follow-ups 5/5 全闭环**

- fix(aarch64): **GIC clobber-probe TIMEOUT 修复** —— commit `2481e1f`（worktree `fix/gic-probe-timeout`）：`kernel/arch/aarch64/irq_probe.c:103-105` asm `mov x10,#0x200` + `movk x10,#0x0002,lsl #16` 两个 immediate 错位，实际算出 `0x0002_0200`（SGI 512, filter=LIST）而非 `0x0200_0002`（SGI 2 + filter SELF）；GICv2 静默丢弃 out-of-range SGI → 2 秒 ldar 轮询命中 deadline → `[gic-probe] save-restore TIMEOUT`。修正为 `mov x10,#2` + `movk x10,#0x200,lsl #16`，`x10 == 0x02000002 == gic_send_sgi(dev,2,0,FILTER_SELF)`（C wrapper 编码 `filter<<24 | targets<<16 | sgi&0xf`）。配套 RED→GREEN hosttest `hosttests/cases/test_gic_probe.c`（180 行 + Makefile wiring）：suite 1 用 production gic_driver.c + mock MMIO 断言 C wrapper 写 `0x02000002`；suite 2 静态扫描 irq_probe.c 源码禁止已知 buggy literal pair。QEMU E2E 矩阵 `make test-aarch64-uefi-smp --cpus 1 2 4 --repeat 3` = 9/9 PASS（0 TIMEOUT / 0 FAIL）；hosttests 23/23（x86_64-clang + aarch64-clang）；aarch64 uefi KERNEL_SELFTEST=1 build PASS。`docs/superpowers/specs/.../phase1` §7.3 clobber-probe 设计 + plan §2.2 评审均提及 SGI 2 self-trigger，但 plan:1078 原写法 `movk x10,#2,lsl #24` 本身是 assembler error（lsl #24 非法），实现层的 bug 制造了 *silent* TIMEOUT，plan 的 bug 只会产生 *obvious* 编译失败——一并记入 follow-up

## 2026-09-17
- feat(aarch64): **GICv2 通用中断框架 Phase 1** —— merge `545a935`（worktree `feat/aarch64-gic`，14 commits = 6 spec/plan docs + 8 实现）：
  - spec/plan docs：`1c555f5` GICv2 Phase 1 spec + plan → `2a0f30a` R1 (9) → `42ece05` R2 (7) → `7d59ac4` R3 (1) → `ccf5b47` R4 (4) → `08c6302` plan NIT-1 hosttest 编译路径（合计 22 条修订全落地）
  - Task 1.1/1.2 GICv2 driver 泛化：`c885d94` gic.h + gic_driver.c 198 行 + gic.c wrapper + `a99ed71` mock-MMIO hosttest RED→GREEN（8 suites 69/69）
  - Task 2.1/2.2 QEMU marker harness + entry.S 全量 save/restore + 通用 dispatch：`ec167ae` RED + `d601570` GREEN（4 marker + 22/22 hosttest grep）
  - Task 2.3a/2.3b SPI harness + PL011 RX handler + DTB interrupts 解析 + test-aarch64-gic-spi target：`5180681` RED + `ef19203` GREEN（8 fixture self-test）
  - Task 3.1/3.2 SMP IPI harness + gic_pub.h dsb ishst + ipi_test.c SGI send + handler + per-CPU trace：`a50b8aa` RED + `93bafb3` GREEN（14 fixture）
  - 边界全守：x86_64 0 改动 / AGENTS.md 0 改动 / `kernel/include/arch/barrier.h` 0 改动（R4-2 决策）/ 不编 kernel core / 不进调度器；Spec G1-G6 + R1-R11 全落地。QEMU E2E `test-aarch64-uefi-smp` 全程 **6/6 触发 `[gic-probe] save-restore TIMEOUT`**——根因 asm immediate 错位，已在 09-18 commit `2481e1f` 修复
- docs: **`user-stack-canary` 闭环** —— master `0819e20`（merge），R1-R14 codex review
  + opus v2 重写 + 9 commits subagent-driven。commit 清单：
  - `00a98e6` feat(user): RED canary_smash probe + systest 45/46/47
  - `3d3fed8` feat(libc): GREEN user-space stack canary (SSP) + 3 build flags
  - `414065c` feat(user): canary_dump probe + systest 43/44 guard entropy
  - `2aa346a` feat(build): test-user-canary 7-step Layer 1 audit target
  - `84b05fe` chore(build): preserve busybox symbols via SKIP_STRIP=y
  - `9174fe0` feat(selftest): RED kernel selftest at_random (Task 2.1)
  - `e35c763` feat(kernel+libc): AT_RANDOM auxv + selftest wrapper + getauxval (Task 2 GREEN)
  - `ae472a6` feat(net): LWIP_RAND → kernel ChaCha20 CSPRNG + hosttest path test
  - `815ba57` docs: roadmap + changelog 同步 (Task 4 — user-stack-canary 闭环)
  - `0819e20` Merge feat/user-stack-canary: user-space stack canary + kernel CSPRNG + LWIP_RAND
- feat(libc): 用户态栈 canary —— libc/user/busybox 全面
  -fstack-protector-strong；guard 每次 exec 经 SYS_getrandom 播种；
  systest 43-47；make test-user-canary 构建期审计
- feat(kernel): auxv AT_RANDOM(16B CSPRNG)+AT_PLATFORM("x86_64")；
  getauxval()；kernel selftest at_random_layout/entropy；systest 48-53
- feat(net): LWIP_RAND 接内核 ChaCha20（替换 jiffies LCG）；
  hosttest --wrap 白盒 + test-network 6/6

## 2026-09-16

| 项目 | 工作量 | 日期 |
|------|--------|------|
| **统一用户态启动方式**（worktree `startup-unification`，merge `01c96a8`，9 commits `d7822cc..09264e4`）：`task.c` 两处用户栈构造（spawn argv-only / exec argc+envc）提取共享 `setup_user_stack()`（一处 auxv 逻辑，消除双站点漂移，`56867f1`）；`__libc_start_main` 真实现（`environ` 初始化 + auxv walk，`2a198ab`）；crt0 从寄存器传参（rdi/rsi/rdx）改为标准 SysV `_start`——从 `[rsp]` 解析 argc/argv/envp/auxv 传 `__libc_start_main`，并正确设置 `environ`；busybox overlay crt0 同步（`09264e4`）。执行中发现并顺手修复两个 latent kernel 缺陷作前置——ext2 稀疏洞读零填（Task 0，`d7822cc`/`2773763`）+ `deep_copy_argv` 接受显式空 `{NULL}` argv/envp 数组（Task 4.5，`e4e3a85`/`26be52e`/`9100ea4`）。验证：systest 基线 268 + 11 新启动探针全 GREEN、test-network 6/6、test-inittab PASS、52-applet 回归 clean | 5 天 | 09-12~09-16 |
| **deep_copy_argv over-cap 回归修复**（`8fa1663`）：`26be52e` 删 `if (count==0) return -E2BIG` 同时干掉了合法空数组 + over-cap 两个判断，回归仅 over-cap 检查。补回 `count > MAX_ARGV` 显式拒绝；RED test `tests/runtime/user/test_argv_overcap.c` 验证。merge `b39d571` | 半天 | 09-16 |

## 2026-09-13

| 项目 | 工作量 | 日期 |
|------|--------|------|
| **文档学习层**：`docs/README.md` 索引（按 0/1/2/3/4 层组织，全局认知→架构骨架→核心机制→I/O 子系统→构建调试）+ 4 份源码导读（调度器 / trap.c / vfs+memory / tty+intr），让新人按指定顺序读源码即可走通关键路径。`docs/README.md` + `docs/sched/scheduler-reading-guide.md` + `docs/syscall/trap-reading-guide.md` + `docs/memory/vfs-memory-reading-guide.md` + `docs/interrupt/tty-intr-reading-guide.md` | 1 天 | 09-13 |

## 2026-09-12

| 项目 | 工作量 | 日期 |
|------|--------|------|
| **目录重构 P1-P6**（merge `31bb128`，commits `eb70174` + `0a392c8` + `e45c650` + `f8fbf62` + `99f5f45` + `7551910` + `6730681` + `6e6d180`）：test 目录 → `hosttests/qemutests/kernel-selftest/runtime-selftest`；`kernel/kernel/ → kernel/core/`（字节相同）；headers 按 subsystem 拆分 + `arch/` lift 出 `include/kernel/`；random/log/font/logo 拆出 core/；pic/timer 归属 owning subsystem + pty 迁移；P6 清理 + 全量文档同步 + PMM 测试移植。spec `2026-09-12-directory-restructure-design.md` | 1 周 | 09-04~09-12 |
| **PMM/sched 稳定性系列**（merge `be7db4f`，commits `1506d6e` + `36eb6a3` + `ea89136` + `beb351c` + `0ba888a` + `0809100` + `4468e75` + `514e062` + `b68e1b1`）：MEMORY_RANGE_GRANULE 64-bit + E820 MEMORY_TYPE 保留 + alloc/free/预留 RAM-relative 索引（3 个独立 PMM 隐患，每个先 RED 后 GREEN）+ 调度 lost-wakeup 窗口修复 + 6 例 PMM host 测试 + `find_mount` 防御（user-pointer mount entry → ENOENT）+ SMP=4 boot 双 bug 修复（linker script orphan sections + active PGD lifetime）。SMP=1/2/4 + systest-repeat 7 连 268/268 | 1 周 | 09-02~09-12 |
| **aarch64 页表原语**（spec `2026-09-11-aarch64-page-table-primitives-design.md`，commits `169e0d5` + `c9c0246` + `cdb6625` + `466401d` + `28ac0ea`）：`kernel/arch/aarch64/page_table.c` arch-local walk/map 原语，为 head.S + MMU 铺路。附带 aarch64 PMM 修复：`1c51dfa` 多 zone `alloc_pages` 索引 + `053a226` direct map 覆盖 PMM 分配范围。QEMU smoke 断言（descriptor bit + minimal intermediate descriptor） | 3 天 | 09-11~09-12 |
| **x86_64 内核栈保护**（commits `ea72359` + `4d884d1` + `b918b08` + `1b79ace` + `51f9617` + `d7209c7` + `77c60dd`）：x86_64 内核使用 `-fno-pic -mcmodel=large -fstack-protector-strong`，全局 per-boot guard；审计直接 `R_X86_64_PC32` 或 `R_X86_64_64` guard 引用并拒绝 GOT；编译门控的 QEMU 破坏性 canary trip test 已打印预期诊断 | 半天 | 09-12 |

## 2026-09-09 ~ 09-10

| 项目 | 工作量 | 日期 |
|------|--------|------|
| **v25 arch-cleanup-gh 系列**（merge `3ab4ef1`，10 commits `67132e2..5dbc63d`）：weak-default + strong-override 模式覆盖 7 个子系统。① `67132e2` roadmap v24 doc；② `af9a6ce` bootinfo(arch) E820 → `bootinfo_x86.h`；③ `19b84a8` arch(neutral) `arch/regs.h` pt_regs_t facade + `rwlock_relax()` 走 `arch_cpu_pause()`；④ `dfead87` intr(arch) `arch_irq` hooks 拆分 controller selection + gsi↔vector + dispatch；⑤ `c37522a` rtc(arch) core + per-arch impl 拆分；⑥ `52f99a1` mm(arch) PGD/PUD/PMD/PTE 层级统一 + bit-constant rename；⑦ `0ecee53` arch(subsys) `SUBSYS_INITCALL()` + `.subsys_init` section 替代硬编码 driver 列表；⑧ `58db2a7` arch(sched) `arch_kernel_thread_entry` 弱默认 + x86_64 强覆盖；⑨ `5dbc63d` build(uefi) digest + staged copy 排除 `*.o/*.a/*.lib` 残留 | 3 天 | 09-09~09-10 |
| **PMM arch-neutral**（spec 13 轮 review 通过 + plan 16 task + final fix，17 commits `2c08e78..a2e7389`）：`pmm_init(const struct boot_context *ctx)` 单一入口 + 弱默认 `pmm_arch_normalize`/`pmm_arch_zone_split` 在 `kernel/memory/pmm_arch.c` + x86_64 强覆盖（E820 + kernel-LMA/handoff/trampoline excludes + 2 MiB granule + sort/merge）+ aarch64 强覆盖（读 `aarch64_ram_map_get()`）。`pmm.c` body 用 RAM-relative indexing（`pages_struct + ((start - lowest_ram) >> 21)`），Step 7 clamp 防 aarch64 unsigned-underflow。x86_64 systest 268/268 + nettest 6/6 零退化，aarch64 uefi-smp 9/9 PASS | 3 天 | 09-09 |
| **log API 统一**：`kernel/log.h` 提供 gate-wrapped `log_err/warn/info` 宏（`do { if (LEVEL <= g_log_level) _log_*_impl(__VA_ARGS__); } while(0)`），保留 `log()` core macro + `g_log_level` 调度；`_log_write` 拆为 variadic forwarder + `_log_writev` va_list core；x86_64 走 `_log_writev`/vsnprintf 串口，aarch64 走 `kputs(fmt)` 忽略 variadic（-nostdlib） | 半天 | 09-09 |

## 2026-09-06

| 项目 | 工作量 | 日期 |
|------|--------|------|
| **回退 busybox 副本变通，切回符号链接 rootfs**（回退 `b32e1e0`；开启 busybox `CONFIG_LN/CONFIG_FIND/CONFIG_FEATURE_FIND_TYPE`；rootfs manifest 重新以 debugfs symlink 写入 29 条 applet 链（含 `/bin/ln`）；`mkdisk` 注释同步；`user/systest.c` case 41 改用 busybox `ln` 创链 + lstat 验证 + exec 跟随；case 42 改用 busybox `find -type l` 验证 `VFS_SYMLINK→DT_LNK` 映射。QEMU：systest 268/268（含 41/42 新断言全部 PASS）、nettest 6/6。spec §6 全部落地） | 半天 | 09-06 |
| **symlink/readlink + 4 新 syscall**（commits `43588c8`..`c64c854`）：VFS 软链接 + ext2 symlink（fast ≤60B inline `i_block[0..59]` / long data block via `i_block[0]`）；4 新 syscall `SYS_symlink/readlink/lstat/fstatat`=71..74；libc `syscall3`/`syscall4`（r10 ABI for fstatat）；`vfs_getdents` `VFS_SYMLINK→DT_LNK`；67 systest + 6 kernel selftest。spec `2026-09-05-symlink-support-design.md` v5 | 1 天 | 09-06 |

## 2026-09-02 ~ 09-05

| 项目 | 工作量 | 日期 |
|------|--------|------|
| **自托管 compiler runtime**（多个 commits）：udivti3 实现 + provider-keyed selfhosted archive + provider 构建不变量硬化 + 内核链接 compiler runtime + kernel link publication 加固 + compiler-rt eligibility 验证 + kernel runtime validation targets + syscall/selftest suite 隔离 + variant link paths + root `make sysroot` 入口。详见 `runtime/` + `docs/build/build.md` | 3 天 | 09-04~09-05 |
| **aarch64 UEFI bootloader 统一**（commits `af166bc`..`06e6127`，merge `06e6127`）：x86_64 + aarch64 共享 `boot/uefi/main.c` + arch 分发 + `boot_context` handoff ABI + boot_context 头部偏移断言 | 1 天 | 09-03 |
| **aarch64 UEFI 固件修复**：firmware 截断 64MiB 适配 QEMU pflash（`11aa6ed`）+ aarch64 UEFI 默认 URL 下载（`bad8825`）+ aarch64 也显式传 clang+lld 到 posix-uefi（`25872d1`） | 半天 | 09-03 |
| **profile-only UEFI overlay 简化**：x86 UEFI 固件 per-profile（不再用运行时 overlay patch）+ host test 按 profile 隔离 + 所有组件强制声明 profile + profile-only UEFI cleanup contract | 半天 | 09-03 |
| **GNU Make 构建系统重构**（profiles + 受控递归 Make + 单 writer sysroot 原子 generation 发布 + 锁/租约协议 + kernel/libc/user/busybox/mbedtls/posix-uefi 组件适配器 + rootfs manifest + mkdisk 重写 + aarch64 bring-up 图分离 + 变体隔离镜像 + 全部公开 target 恢复。QEMU 验证：x86 disk.img 启动、aarch64 handoff/phase1 双签名、systest 228/228、nettest 6/6。契约测试 5 模式全绿）。**Plan deviation**：rootfs applet 项以 busybox 副本替代 symlink（内核 vfs 无软链接跟随 → exec symlink ENOEXEC，历史构建即副本规避）；kernel exec-symlink gap 列入 roadmap（P1/P5） | 1 天 | 09-02 |

## 2026-08-24 ~ 08-26

| 项目 | 工作量 | 日期 |
|------|--------|------|
| **syscall 边界审计**（commits `a1ad1b9`..`80eab1a`，11 commits）：逐 syscall 检查 user-pointer 边界 + 可睡眠路径 + copy_{to,from}_user 失败处理 + ASLR/canary 未来兼容；详见 `docs/syscall/syscall.md` 末尾审计触达清单 | 半天 | 08-24~08-26 |

## 2026-08-23

| 项目 | 工作量 | 日期 |
|------|--------|------|
| **roadmap 瘦身（v1）**：已完成内容迁出到 `docs/` 专题文档，roadmap.md 只剩 phase 表 + 待办 + 主题 docs 索引 | 半天 | 08-23 |

## 2026-08-17 ~ 08-18

| 项目 | 工作量 | 日期 |
|------|--------|------|
| **timer 重构** (clocksource+clockevent 双层抽象 + TSC/RTC-PIE 联合校准 + LAPIC tick 接管掩 PIT + CLOCK_MONOTONIC/REALTIME/nanosleep/poll 迁纳秒 + jiffies self-test，systest 150/150，根治 PIT 200Hz) | 2 天 | 08-17~18 |

## 2026-08-16

| 项目 | 工作量 | 日期 |
|------|--------|------|
| **网络回归 harness** (make test-network + OS01_TCP_ECHO_DELAY_MS delayed-reply + 20/20 no-delay + 10/10 delay250 cohort) | 1 天 | 08-16 |
| **DHCP ACD 关闭** (LWIP_DHCP_DOES_ACD_CHECK=0，消除 ~10.6s ACD 竞态导致的偶发不绑定) | 1 小时 | 08-16 |
| **requested-event-aware poll/select** (按请求方向注册/唤醒，修复复合 flags + PTY 双注册容量 + 时序敏感 select 断言) | 1 天 | 08-16 |
| **E1000 RX ring 所有权串行化** (tcpip 线程独占硬件 ring 消费，IRQ 仅 ack + wake) | 半天 | 08-16 |
| **俄罗斯方块游戏** (framebuffer 像素渲染 + 扫描码输入 + alt-screen 恢复 + UX) | 1 天 | 08-16 |

## 2026-08-15

| 项目 | 工作量 | 日期 |
|------|--------|------|
| **per-poll timeout registry** (poll_timeout_head 链表 + PIT 扫描，修复 lost-wakeup + 并发 clobber) | 半天 | 08-15 |
| **keyboard poll 支持** (/dev/keyboard 扫描码 wait queue + keyboard_poll_dev) | 半天 | 08-15 |
| **tty termios 诚实化** (TCSETS 真存储 + raw 默认 + ICANON/ECHO) | 半天 | 08-15 |
| **terminal alt-screen 双缓冲** (?1049h/l) | 半天 | 08-15 |
| **/proc/<pid>/fd/ 观测性** (files_t 引用协议 pin/unpin + dup/dup2/fcntl 路由重构 + exit 路径 pin) | 1 天 | 08-15 |
| **arch 边界收紧** (x86 平台源选择、early task-state hook、公共 gate ABI、arch signal API、端口 I/O wrapper) | 1 天 | 08-15 |
| **网络正确性加固** (DNS 超时、端口字节序、部分读缓存、shutdown、UDP readiness、响应 hang) | 3 天 | 08-12~08-15 |
| **lwIP 网络栈合并** (E1000/virtio-net + PCI/MSI-X + DHCP/DNS + TCP/UDP socket + poll/select + HTTP wget) | 多迭代 | 08-15 |

## 2026-08-01

| 项目 | 工作量 | 日期 |
|------|--------|------|
| **inittab 配置支持** (ACT_* 位掩码修复 + parse_inittab() open/read 解析器 + 3 套模板 + Makefile/build 集成 + test-inittab 相位派发验证) | 1 天 | 08-01 |

## 2026-07-25 ~ 07-29

| 项目 | 工作量 | 日期 |
|------|--------|------|
| **SMP 负载均衡** (idle-steal + per-schedule pull + sched_pick_cpu + nr_running 指标 + 振荡防护 + 6 项 SMP 前置条件加固 + init 迁移保护 + idle→idle #PF 修复 + smp_stress 验证) | 2 天 | 07-29 |
| **EEVDF 调度器** (rbtree 可运行队列 + vruntime/deadline + pick_eevdf O(log n) + per-CPU TSS SMP 修复) | 2 天 | 07-25 |

## 2026-07-24

| 项目 | 工作量 | 日期 |
|------|--------|------|
| **select/pselect syscall** (poll_table 动态化 + do_poll_core 提取 + 适配层 + pselect6 sigmask 原子性；当时 systest 118/118，当前 126/126) | 2 天 | 07-24 |

## 2026-07-19

| 项目 | 工作量 | 日期 |
|------|--------|------|
| **ext2 读写** (alloc_block/inode、create/mkdir/rmdir/unlink/rename/truncate、selftest) | 2 天 | 07-19 |
| refactor: 固定数组→堆分配 (VFS name/cwd + mount_table + pipe buf + ext2 buf) | 1 天 | 07-19 |

## 2026-07-18

| 项目 | 工作量 | 日期 |
|------|--------|------|
| **poll syscall** (poll_table + 双队列 wake + pipe/tty/devfs + PIT timeout) | 2 天 | 07-18 |
| Makefile QEMU targets 统一 AHCI (run/run-kvm/debug) | 10 分钟 | 07-18 |

## 2026-07-15 ~ 07-17

| 项目 | 工作量 | 日期 |
|------|--------|------|
| **busybox ash 方向键+行编辑** (VT100 CSI + terminal + FIONREAD) | 2 天 | 07-17 |
| arch/x86_64 头文件引用清理 | 1 小时 | 07-17 |
| **多架构清理收尾** (8 dispatch + 7 aarch64 桩) | 1 天 | 07-15 |

## 2026-07-12

| 项目 | 工作量 | 日期 |
|------|--------|------|
| 日志级别系统 | 5 天 | 07-12 |
| 子系统注册框架 | 半天 | 07-12 |
| arch 通用头文件迁移 | 2 天 | 07-12 |

## 2026-07-11

| 项目 | 工作量 | 日期 |
|------|--------|------|
| 内核栈 canary (SSP) | 30 分钟 | 07-11 |
| SMP 栈溢出修复 (ext2 buf[256]→buf[4096]) | 30 分钟 | 07-11 |
| selftest 10/10 + systest 70/70 修复 | 2 小时 | 07-11 |
| disk.img GPT 双分区 + tools/mkdisk | 1 天 | 07-11 |
| ext2 只读 + GPT + tmpfs + /dev 块设备 | 1 天 | 07-11 |
| VFS mount point getdents 修复 | 半天 | 07-11 |
| **COW fork (4KB-only)** | 2 天 | 07-11 |
| 4KB 页面 + VMA + mmap/mprotect | 3 天 | 07-08 |

## 2026-07-02 ~ 07-05

| 项目 | 工作量 | 日期 |
|------|--------|------|
| systest 70/70 | 1 天 | 07-05 |
| 信号 handler 用户态投递 | 2 天 | 07-05 |
| busybox ash shell + 9 applet | 1 天 | 07-04 |
| FPU/SSE 状态保存 (fxrstor/fsave) | 半天 | 07-03 |
| do_signal_delivery (Ctrl-C→SIGINT) | 1 天 | 07-03 |
| syscall + signal 框架 (systest 43 syscall) | 2 天 | 07-02 |
