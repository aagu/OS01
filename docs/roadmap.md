# OS01 优化路线图

> **基准**：`19c2b5c6c`（master，2027-01-01）　**日期**：2027-01-01

本文件**只列未完成 / 进行中**的规划项，且只保留**状态与指针**——每个缺口的现状、证据、文件行号与剩余范围记在专题文档里。已完成工作见 [`changelog.md`](changelog.md)，近期闭环条目另见本文件末尾的「近期闭环索引」，文档全景见 [`README.md`](README.md)。

**专题底账**（改代码前先读对应文档）：[`arch.md`](arch.md)（aarch64 能力齐平）· [`syscall/syscall.md`](syscall/syscall.md)（P5）· [`gui/gui.md`](gui/gui.md)（P3）· [`gui/GUI-6_MASTER_DESIGN.md`](gui/GUI-6_MASTER_DESIGN.md)（GUI-6）· [`driver/driver.md`](driver/driver.md)（P4 + aarch64 USB/显示/网卡）· [`net/network.md`](net/network.md)（lwIP + 网卡驱动）· [`build/build.md`](build/build.md)（P1 插桩）· [`libc/libc.md`](libc/libc.md) · [`signal/signal.md`](signal/signal.md) · [`fs/filesystem.md`](fs/filesystem.md) · [`testing/testing-policy.md`](testing/testing-policy.md)

## 待办总览

| 优先级 | 主题 | 未完成项 | 备注 |
|-------|------|---------|------|
| **P0** | 工程与测试基础设施 | 0 | — |
| **P1** | 安全加固 | 0 | — |
| **P2** | aarch64 适配 | 2 | 能力齐平 2（PCIe 二期 / E2E 套件） |
| **P2** | 架构治理 / 扩展性 | 0 | [子系统与跨架构治理](#p2-子系统与跨架构治理代码去重与抽象校准)（前六轮 49 项 `DUP-1..21` / `ABS-S1..17` / `ABS-D1..11` 与第七轮 7 项 `DUP-22..25` / `ABS-S18..19` / `ABS-D12` 已全部闭环） |
| **P3** | GUI | 2 | 优化验证 1（可选能力：FreeType2 TTF 后端已随 FONT-2 落地，图片解码库仍缺）+ aarch64 GUI 栈 1（GUI-4/5/6、GUI-7、DISP-1 均已闭环；余可选图片解码库与 `gfx`/`gui`/`gui-desktop` E2E 套件 aarch64 化） |
| **P4** | 硬件适配 | 5 | USB 2 · NVMe · HPET · ACPI S3 |
| **P5** | ABI 扩展 / 兼容性 | 4 | syscall 与 libc 缺口，底账见 [`syscall/syscall.md`](syscall/syscall.md#roadmap-p5-abi-扩展--兼容性缺口技术底账) |
| **专题（OSPKG）** | [`ospkg` 构建与发布体系改进](#ospkg-构建与发布体系改进) | 0 | `OSPKG-1..7` 已于 M1–M3 闭环，`OSPKG-8..14` 已于 M4–M6 全部闭环（含 `os01-packages` 侧 `OSPKG-11` 防漂移门禁） |
| **横跨 P0–P5** | [其他 OS 设计借鉴](#其他-os-设计借鉴) | 2 | 2 项架构借鉴（`OSREF-0` / `OSREF-2` / `OSREF-3` / `OSREF-4` / `OSREF-5` 已闭环；事件队列 P5 已随 `WB-1` 闭环） |

推进顺序：[`ospkg` 构建与发布体系改进](#ospkg-构建与发布体系改进) 的 `OSPKG-1..14` 已于 M1–M6 全部闭环，后续按需推进 [其他 OS 设计借鉴](#其他-os-设计借鉴) 剩余 `OSREF-1` / `OSREF-6` 及原有 P2–P5 遗留项，不盲目扩张通用 Linux 兼容清单。

---

## `ospkg` 构建与发布体系改进

来源：2026-12-31 `OPI6P` 真机升级与 `packages.yml` 发布排查实录。

| 编号 | 问题 | 建议改进方向 |
|------|------|-------------|
| `OSPKG-1` ✅ | **元数据多处重复 & `auto_bump_revision` 报错误导** | **已闭环（M1）**：外部包已解耦 `packaging_revision`（有效 revision = `upstream_revision + packaging_revision`）；`config/inittab*` 移除外部包静态条目收敛为单一来源；`auto_bump_revision.py` 按差异源精确提示 `external.json` vs `os01-packages` |
| `OSPKG-2` ✅ | **冲突校验滞后（编译完才炸）** | **已闭环（M1）**：新增只读预检 `tools/pkg/auto_bump_revision.py preflight` 与 `make pkg-preflight`（离线秒级通过），已接入 PR/push `check` 阶段及 `build-targets` 构建前门禁 |
| `OSPKG-3` ✅ | **发布链路重、反馈慢**：单次 `packages.yml` 约 25 分钟，哪怕只改一个小包或一行 `inittab`，仍全量构建 `x86_64-clang`、`aarch64-clang`、`aarch64-opi6plus` 并完整跑 `testing` → acceptance → `stable` | **已闭环（M3）**：`scripts/mk_pkg_repo.py` 新增 `--only-repack` 增量重打包（`mk/components/ospkg.mk` 透传 `PKG_ONLY_REPACK`），硬链接复用未变更 `.ospkg` 并自动清理旧对象；`gcs_store.py` 新增 `fetch-channels --pointer-only` 与 8 路并发 `push`；`packages.yml` 在 `build-targets`/`acceptance` 接入 `ccache` + `pkg-cache` 缓存、并发 `materialize.py`、增量重打包及指针级频道拉取/晋级校验 |
| `OSPKG-4` ✅ | **工具链脚本与双仓耦合膨胀**：`tools/pkg/` 已达 22 个 Python 模块（约 500 KB，`release.py` 73 KB、`plan.py` 55 KB、`compose.py` 48 KB、`v2.py` 41 KB、`materialize.py` 40 KB）；本地开发需传 `PACKAGES_DIR` 而 CI 严禁 `PACKAGES_DIR`，易出现本地通过而 CI 失败 | **已闭环（M3）**：提取纯标准库 `tools/pkg/_common.py` 统一 15 个模块的 hash/规范 JSON/原子写/RFC3339/store URL/image-set 校验；`auto_bump_revision.py preflight` 新增 `--strict-ci`、`PACKAGES_DIR` 警告与 CI 门禁、`--offline` 跳过项显式报告及 `--sdk-json` 一致性校验；`packages.mk` 打印 `PACKAGES_DIR` 本地覆写提示，CI `py_compile` 全量覆盖 `tools/pkg/*.py` 与 `scripts/mk_pkg_repo.py` |
| `OSPKG-5` ✅ | **无电池 RTC 板卡 HTTPS 更新受阻 & `opi6plus` 缺 acceptance** | **已闭环（M2）**：新增内核 `SYS_clock_settime`（`103`，含 x86_64 Linux 兼容表 `[227]`、IRQ 安全 `seqlock` 写路径、CMOS RTC 最佳努力回写与 `pledge` 约束）及 `libc` 封装；`ospkg` 内置零外链依赖的 SNTP v4（RFC 4330 Era 0/1）+ 原生 TCP HTTP/1.0 `HEAD` `Date:` 兜底、`ospkg sync-time` 子命令及 `CLOCK_REALTIME < 2025-01-01` 时 HTTPS 自动校准（支持 `--no-time-sync` / `OSPKG_NO_TIME_SYNC=1`）；`opi6plus` 已收归 `aarch64-clang` 统一覆盖 |
| `OSPKG-6` ✅ | **开发期缺少局域网快速热推路径** | **已闭环（M1）**：新增宿主机本地 Overlay Proxy（`tools/pkg/dev_proxy.py`，本地命中 + GCS 回源与落盘缓存）、单包构建 `make dev-pkg PKG=<name>` / `make dev-proxy`，以及非持久化未签名开发模式 `ospkg --dev-repo <url>`（零落盘污染签名状态，支持同 version/revision 按 `sha256` 差异重装） |
| `OSPKG-7` ✅ | **`protected` 一刀切禁死在线 `upgrade`** | **已闭环（M2）**：保持零 DB/线缆格式破坏，解耦 `protected`（`essential`）语义——`remove`/`purge`/`autoremove` 及导致卸载的初始安装回滚（`PKGINFO.prev == NONE`）仍无条件拒绝，在线原子 `upgrade` 与版本 `rollback` 正式放开；为 `init`/`libc` 开启 `reboot_required: true` 并在批量升级/回滚后提示重启；移除 `fand` 的错误 `protected: true` 并修复 `disposition` 继承逻辑使历史已装 `fand` 升级后自动降级为 `explicit` |
| `OSPKG-8` ✅ | **P0 · 缺 `replaces` / `obsoletes` 包更名迁移语义**：`libgui` 退役更名 `gui-libs` 后，OPI6P 真机升级 `apps`/`desktop`/`games`/`tests` 全部报错 `path conflict: /lib/libgfx.so owned by libgui and gui-libs` | **已闭环（M4）**：保持 `INDEX.v2`（14 列）与 `release.json`（9 键）零破坏，在 `recipe.json` 与 `PKGINFO` 新增可选 `replaces` 键（空时不输出，兼容旧版客户端）；`ospkg_apply.c` 实现 Stage A `state/retire.pending` → Stage B 豁免冲突与所有权移交 → Stage C `op=retire` 独占文件清理及崩溃恢复；为 `libgfx`/`gui-libs` 声明 `replaces: ["libgui"]` 并递增 revision |
| `OSPKG-9` ✅ | **P0 · `packaging_revision` 分散计算导致发布链路漏改**：Run `53098314347` 挂在 `apply_bumps_to_lock()` 漏折算偏移（PR #155 修复），Run `53099910275` 挂在 `release.py` 校验上游 `candidate-manifest.json` 未减去偏移（PR #157 修复） | **已闭环（M5）**：将 `effective_revision` / `upstream_revision_from_effective` / `load_external_packaging_revisions` 与多输出包映射收敛为 `tools/pkg/_common.py` 单一 helper，统一 `release.py`/`auto_bump_revision.py`/`mk_pkg_repo.py`/`prepare_ospkg_v2_e2e.py` 并修复多输出包键覆盖；新增 `tools/tests/test_pkg_revision_pipeline.py` 全链路集成测试并接入 `packages.yml` CI |
| `OSPKG-10` ✅ | **P0 · 旧版 `ospkg` 自升级死锁 & `--dry-run` 误报**：OPI6P 运行 M2 之前的 `ospkg 0.2.0` 时，`ospkg upgrade ospkg` 被 `protected` 拒绝；`ospkg --dry-run upgrade` 报 `SHA-256 mismatch for init` | **已闭环（M4）**：`ospkg_apply.c` 新增 `ospkg_probe_cached_archive()` 实现两级 `--dry-run` 预览（存在未缓存或过期缓存时优雅降级为索引级预览，彻底消除过期缓存引发的 `SHA-256 mismatch` 误报）；`dev_proxy.py` 新增 `/bootstrap/ospkg` 与 `/bootstrap/ospkg.sha256`（含 ELF64 LE 与 `e_machine` 校验）并补充 `docs/pkg/bootstrap-upgrade.md` 一次性自举升级说明 |
| `OSPKG-11` ✅ | **P1 · `os01-packages` 重建产物未强制 bump 上游 `revision`**：Run `53096336475` 中 `busybox`/`curl` 在 libc 更新后产物哈希变化但 `revision` 仍为 `3`（通过 `os01-packages` PR #9/#10 解决） | **已闭环（M5，跨仓 `os01-packages`）**：`pkg_cache.py` 新增 `RevisionConflictError`、`check_published_revision_conflict()`（拉取 `stable`/`testing` 已发布 `INDEX.v2` 并比对 `pkg-cache/by-version/` 及 `latest/` 纯上游基线，同 `revision` 下输出摘要变化或回退时零上传拒写）与 `check-revision-conflict` CLI，并接入 `os01-packages/.github/workflows/packages.yml` |
| `OSPKG-12` ✅ | **P1 · 大包下载可靠性不足**：OPI6P `ospkg upgrade fonts` 直接报 `download failed for fonts`；`ospkg_fetch.c` 中 `curl --max-time 30` 无重试 | **已闭环（M6）**：`ospkg_fetch.c` 升级为 `--connect-timeout 15 --speed-limit 1024 --speed-time 30 --max-time 300/60`、最多 2 次指数退避重试（仅对瞬态网络/429/5xx 重试，4xx/超限快速失败）、双非阻塞管道 `poll()` 收集 `stderr` 诊断；`main.c` 支持 `--timeout` / `--retries` 与 `OSPKG_FETCH_TIMEOUT` / `OSPKG_FETCH_RETRIES` |
| `OSPKG-13` ✅ | **P1 · `ospkg_v2_e2e.py` 串口时序抖动**：Run `53101284974` 的 `acceptance (x86_64-clang)` 因 `dhcp_coarse_tmr()` 日志打断命令回显导致 `missing command markers`（重跑即过，浪费约 14 分钟） | **已闭环（M6）**：`kernel/include/net/lwipopts.h` 将 `DHCP_DEBUG` 改为默认关闭（通过 `OS01_LWIP_DHCP_DEBUG` 按需开启）；`qemutests/ospkg_v2_e2e.py` 收紧 `x86_64` 串口分片 pacing（16B/10ms）并将命令起止 marker 锚定到行首 |
| `OSPKG-14` ✅ | **P2 · 错误输出末尾字面量 `\n` 细节缺陷**：真机升级冲突报错打印为 `libgui and gui-libs\n#`（换行符被转义为字面量） | **已闭环（M4）**：修复 `user/ospkg/ospkg_apply.c` 中 43 处 `\\n` 笔误，并在 `tools/tests/test_pkg_mk_repo.py` 新增静态防回归检查 |

## P2 aarch64 适配

底账：[`arch.md`](arch.md#aarch64-能力齐平剩余缺口roadmap-p2-的技术底账) · [`driver/driver.md`](driver/driver.md#aarch64-usb--hid--显示接入2026-11-28)

### 能力齐平：对标 x86_64 的剩余缺口

| 任务 | 剩余范围 | 前置 |
|------|----------|------|
| PCIe 总线二期 | **剩余**：带非 1:1 `dma-ranges` 窗口的通用 PCIe 端点硬件真机取证（Q8B 仅 TC956x、RPi5 仅板载 RP1）。底账见 [`arch.md`](arch.md#缺口-1pcie-总线二期与设备生态) | PCIe 一期 ✅ |
| E2E 套件 aarch64 化 | `test-qemu` 的 **19 个 x86-only 套件**仍待按需逐套件解禁；aarch64 侧已有 `test-aarch64 MODE=<...>` + `test-aarch64-pcie` + `SUITE=aarch64-*` **10 项**（含 `aarch64-wm`、`aarch64-terminal-wm`、`aarch64-systest`、`aarch64-job-control-e2e`）+ `test-contract`。**剩余**：按需迁移其余 x86-only E2E 套件（如 `terminal-present` 等） | 无硬前置 |

**平台能力上限（非阻断）**：PA 上限 40-bit / 1 TiB（未实现 `PARange` 动态探测——全树无 `ID_AA64MMFR0` 读取，IPS 为编译期硬编码）；AArch64 M0 早期页表为两阶段白名单映射（仅 B ∪ D ∪ handoff/early_arena，`PA [0, 2 MiB)` 始终未映射），M1 完成后 BSP/AP 的 `TTBR0_EL1` 停放于共享空根；`x86_64` 在 Post-SMP `arch_boot_runtime()` 撤销 `kernel_map[0]`。详见 [`arch.md`](arch.md#平台能力上限非阻断选型需知)。

## P2 子系统与跨架构治理（代码去重与抽象校准）

前六轮治理扫描识别的 **49 项**原子任务（`DUP-1..21`、`ABS-S1..17`、`ABS-D1..11`）已全部闭环（详见 [`changelog.md`](changelog.md)）。

### 第七轮扫描：全树演进后治理（`1b527f4`，2026-12-31，7 项全部闭环）

本轮覆盖 `a00492d..1b527f4` 演进后新增的 uACPI 跨架构适配、动态链接器（`DYNLINK-M1..M4`）、`libui` 全面迁移后的遗留 `libgui` 与桌面应用 CLI、以及双架构 `fw_cfg` / `aslr` 封装，原拆分为 **7 项**可独立验收的原子任务，已全部闭环（详见 [`changelog.md`](changelog.md)）：`DUP-22`（彻底退役 `libgui/`）随 `19c2b5c6c`（PR #148）、`ABS-S18`（拆解 `ldso.c` 架构耦合）随 `f9530f546`、`DUP-24`（`fw_cfg` 协议解析上提至架构中立驱动）随 `7bb4ba3ba`、`DUP-25`（桌面应用共享 CLI/环境解析）、`ABS-D12`（删除双架构 ASLR 透传壳并上提解释器偏置）、`DUP-23` + `ABS-S19`（ACPI 跨架构收敛：IOVA 映射/延迟初始化/失败回滚/释放编排上提 `kernel/acpi/acpi_map.c` 与 `acpi_map_ops_t` 单页回调契约；6 个按位宽 I/O 端口符号收敛为 `arch_acpi_io_read/write(port, width, ...)` 单一入口 + weak `-ENOTSUP` 兜底）随 `7d4485a1`。

## P3 GUI

底账：[`gui/gui.md`](gui/gui.md#p3-gui-后续规划中)

| 项 | 剩余范围 | 依赖 |
|----|----------|------|
| 可选能力（图片解码库） | 图片解码库（PNG / JPEG / ThorVG 等）随 LVGL 移除后全树无 vendored 源码，若要支持需重新引入并逐项审计（`lseek` 声明归位、`pthread` v1、帧时序、surface/layer 生命周期与归档审计均已闭环；`FONT-2` 已引入裁剪 FreeType2 2.15.0 作为 `libgfx` TTF hinting 后端，不等于图片解码） | — |
| aarch64 GUI 栈 | 显示驱动（Bochs Display PCIe + RPi5 VideoCore mailbox，`setres -l` 真机已取证）与 `DISP-1A` 双架构 `virtio-gpu-pci`（`AARCH64_QEMU_DISPLAY=virtio-gpu-pci`）已就绪；`aarch64-wm` / `aarch64-terminal-wm` E2E 已闭环；**仍缺**：`gfx`/`gui`/`gui-desktop` E2E 套件仍是 x86-only | 显示驱动 ✅ |

> GUI-6（Craton Desktop Environment，GUI-6A–GUI-6H 含 OPI6 Plus + 7 寸屏真机验收）、GUI-7（`libui` 声明式 UI）、DISP-1（`virtio-gpu-pci` 呈现加速 + 双架构 SIMD 光栅化）以及 **OPI6P（`M1`–`M4`，Orange Pi 6 Plus 真机硬件适配，含 Sky1 xHCI、双 RTL8126 5GbE 纯 MSI-X 与 `opi6plus` 签名 channel、ACPI 温控、`CIXHA015` `EC0_` 风扇与 Workbench/优雅关机）**均已闭环，实现记录见 [`gui/gui.md`](gui/gui.md)、[`driver/driver.md`](driver/driver.md#orange-pi-6-pluscix-p1-cd8160--sky1驱动接入2026-12-30--2026-12-31) 与 [`changelog.md`](changelog.md)。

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

依赖链：`ELF loader ✅ → 动态链接器 T1–T4 + DYNLINK-M1–M4 ✅（双架构：搜索路径/DT_GNU_HASH/RELRO/构造析构/dlopen/共享库 TLS）→ Alpine apk/musl`；`futex ✅ → 原生 1:1 线程 + pthread + Linux SYS_clone(CLONE_THREAD) + sem_* ✅`；`socket ✅ → AF_UNIX 流式 + SCM_RIGHTS + memfd_create ✅`；`curl ✅（CURL-1–CURL-6 闭环：双架构 HTTP/HTTPS + mbedTLS + CA bundle 受控 QEMU 验收）· mbedTLS ✅（os01-packages 配方为 curl 提供 HTTPS 后端；OS01 侧 libmbedtls.a 仍供 ospkg 复用 SHA-256，BusyBox 走内建 TLS）→ HTTPS`；`ospkg ✅（原生包管理客户端，2026-12-10）→ 自有包生态`；`作业控制 ✅（stop/continue 状态机 + SIGTTIN/SIGTTOU/VSUSP + /bin/os01-sh bg/fg/jobs，双架构 QEMU/LOCKDEP E2E 闭环，2026-12-27，见 superpowers/reports/2026-12-27-job-control-report.md）`。

aarch64 的 BusyBox wget HTTPS 按需验证。双架构 HTTPS 与证书校验由 `test-curl-tls` 覆盖，见[网络与套接字](net/network.md)。

| 项 | 剩余范围 |
|----|----------|
| rt_sigaction | 现代信号语义（SA_RESTART / si_value / 实时信号）——**载体已有**（`sys_native_signal` 存取 `sa_flags`/`sa_mask`/`sa_restorer`，trap 侧合入 `sa_mask`，libc `sigaction()` 是真实入口），**但三项语义 0/3**：内核仍无原生 `SYS_sigaction`，兼容层只转发到 `SYS_signal`，`SA_RESTART` 全树零消费、无 `si_value`、无实时信号（`NSIG 32`） |
| FIFO 命名管道 | `S_IFIFO` 语义 + mkfifo（当前仅有 pipe 的合成 stat，无 mkfifo） |
| AF_UNIX/socketpair | **剩余**：抽象地址、数据报（`SOCK_DGRAM`）待后续按需补齐 |
| Alpine apk/musl | musl 二进制包兼容路线——前置裁决：GNU-note 主镜像 + `PT_INTERP` 维持 exec 两入口 `-ENOEXEC`，打开 GNU-note 动态二进制前须先裁决解释器任务级 `PF_LINUX_ABI` 分流（现状见 [`syscall/syscall.md`](syscall/syscall.md#roadmap-p5-abi-扩展--兼容性缺口技术底账) 动态链接器小节）。**相邻但不覆盖本项**：OS01 原生包管理路线 `ospkg`（static-PIE 客户端）已闭环，但走自有索引与包格式，**不等价于** apk 仓库兼容 |

## 其他 OS 设计借鉴

围绕 OS01「可验证双架构参考内核 + 垂直整合极简图形工作台」的双主线定位，筛选出 5 项**实现体量可控、正交性强、非重型 Linux 兼容负担**的外部 OS 设计纳入后续路线图（下表仅列仍待实施的 2 项；`OSREF-0` / `OSREF-2` / `OSREF-3` / `OSREF-4` / `OSREF-5` 等已闭环项见 [`changelog.md`](changelog.md)）。**执行原则**：每项均按垂直切片独立完成「设计方案（Spec/Plan）→ 核心实现 → 自动化验收（`hosttests` / `KERNEL_LOCKDEP=1` / 双架构 QEMU E2E）」闭环后再合入 `master`。

**下一阶段重点**：`OSREF-2` ①②③ 与 `OSREF-5` ①② 已全部闭环；其余方向（`OSREF-1` / `OSREF-6`）作为后续排期按需承接。

| 编号 | 建议优先级 | 方向与首版垂直切片范围 | 独立验收标准 | 设计来源 |
|------|-----------|----------------------|--------------|----------|
| **OSREF-1** | P2（方向 1） | **目录级路径沙箱（`unveil`）与可选能力模式（Capsicum）**。在 `os01_pledge` v1 基础上新增进程级定长路径白名单前缀表（`r/w/x/c` 掩码），在 VFS `namei` 解析入口强制校验并支持单调锁死；评估基于目录 fd 的相对 `openat` 防 `..` 逃逸模式，首批接入 `dropbear`/`ospkg`/`wm` 缩窄权限边界。 | `hosttests` 与双架构 `systest` 覆盖白名单收紧、符号链接/`..` 逃逸拦截、子进程继承与越权 `-EACCES`/`-ENOENT` 行为；接入首个守护进程并过双架构 QEMU E2E。 | OpenBSD [unveil(2)](https://man.openbsd.org/unveil.2) · FreeBSD Capsicum |
| **OSREF-6** | P2（方向 6） | **UEFI A/B 双槽原子更新与启动失败自动回滚**。在 `boot/uefi` 与 ESP 分区引入轻量 `bootstate`（`active_slot`/`pending_slot`/`boot_tries`），`ospkg` 更新内核或系统基础包时写入非活动槽位并置尝试计数；用户态 `init` 启动至健康点后写入 `boot_ok` 提交，若早期崩溃则下次上电自动回滚旧槽位，提升 RPi5 与 x86_64 实机迭代效率。 | `hosttests` 覆盖状态机切换、尝试计数耗尽回滚与坏配置容错；双架构 QEMU 模拟坏内核槽位自动回滚到可用槽位 E2E 通过，并在物理机验证远程更新与回滚闭环。 | Android A/B Boot Slots · OSTree |

**推进与范围约束**：
- **优先级节奏**：`OSREF-2`（①/②/③）与 `OSREF-5`（①/②）已全部闭环；随后结合实机调优需求推进 `OSREF-6` 与安全深化项 `OSREF-1`。
- **明确不引入项**：不照搬 Linux 重型设备/控制面抽象（完整 `kobject/sysfs`、`cgroups`/`namespaces`、`io_uring`）、不盲目扩张完整 POSIX/glibc/Wayland 兼容层、不做将 `bcache`/`ext2`/TCP 全部拆至用户态的极端微内核重构。

---

## Parked（未闭环 follow-on，随时可拾起）

当前仍挂起项（均不阻塞主线）：

- **aarch64 RP1 MSI-X / 控制台 RX 中断评审 deferred minors（2026-11-28）**：
  - RPi5 实机 `rp1_irq_probe` A/B 诊断计数对比（可选）：标准镜像已完成 RPi5 实机冷启动 `PL011 console RX armed via RP1 source=25 intid=160` 与 `ash` 交互验证；如需留存 `irq` vs `poll` 字节计数对比，可再重编诊断镜像执行 `tools/tests/aarch64_rp1_irq_board.py`（详见 `archive/aarch64/aarch64-rp1-irq.md`）。

- **测试配置 QEMU 中 ash 用户态 SIGSEGV（2026-10-24 偶发）**：
  - 验证 terminal ARM 时观察到一次，后续放慢命令发送后通过。尚未定位，详见 [terminal ARM 调查](archive/debugging/2026-10-24-fbtest-terminal-arm-validation.md)。

- **USB 热插拔实机回归余项（2026-12-24 归档）**：
  - x86_64（Ryzen 7845HX）实机回归清单尚未执行；RPi5 实机 `irq_mode=poll`（`rp1_irq_prepare(src=31/36)` 返回 `-EBUSY`，疑为 EDK2 固件残留 RP1 APB/PBA 中断使能）待冷启动区分与接管修复。详见 [`driver/usb-hotplug-hw-regression.md`](driver/usb-hotplug-hw-regression.md)。
- **ACPI 实机回归（Ryzen 7845HX）待执行**：uACPI 7.0.0 AML 栈已完成宿主与 QEMU 验收；实机回归清单见 [`driver/acpi-aml-hw-regression.md`](driver/acpi-aml-hw-regression.md)。

- **物理 SError 真机递送待验证（2026-12-27）**：
  - 软件侧 SError 三入口（EL1t/EL1h/EL0t）首错诊断与停驻已由 QEMU `MODE=serror` 合成入口验收；RPi5 使用 VideoCore + WoR UEFI（无 TF-A），其 GICv2 NS Group 1 交接与实机 IRQ 覆盖已于 2026-12-27 取证，但 RPi5 / Dragon Q8B 均无文档化 SError 注入通路（现场亦无调试注入器），物理 SError 递送尚未取得真机证据；待具备文档化注入能力的平台或调试接口。详见 [`arch.md`](arch.md#aarch64-serror-与-gicv2-phase-22026-11-21)。

- **Craton 改名暂缓（2026-11-17 用户决定）**：
  - README + boot logo 已改（`13c379be`）并验收；**GitHub repo 名与其余 OS01 字符串（2026-11-17 实测 5159 处 / 926 文件：docs 317、kernel 207、hosttests 154、qemutests 99、user 42、libc 23）明确暂缓**，含 `OS01_*` 构建标识符族（`OS01_PROFILE_FILE` / `OS01_SYSTEST` / `OS01_SELFTEST` 等）、include 路径 `<os01/compiler_rt.h>`、LICENSE/README/AGENTS.md 标题行。机械但广面的替换，宜与 repo 重命名同批做。

- **OS01 独立安装工具 `os01-install` 与 `ospkg --root` 自举闭环（2027-01-01，M1–M3 代码与宿主/双架构编译验证已落地，待双架构 QEMU 重启 E2E 与 OPI6P 实机回归）**：
  - 已完成 `ospkg --root` 离线自举回退（`repo.conf`、`arch`、`/etc/ssl/certs`、跳过 `reboot_pending`）、统一 `ospkg_sync_system_state()`（BusyBox applet 符号链接 + `/etc/inittab` 同步，兼容手工/compose 产物）与 `ospkg sync-system` 子命令（`test_ospkg_suite` 16/16 通过）；
  - 已完成独立薄编排工具 `/bin/os01-install`（支持 `--from-repo` 联网自举与 `--from-live` 离线白名单克隆，编译期从 `config/image-sets/*.json` 生成 profile 表，`test_os01_install` 5/5 通过，双架构动态 ELF 编译通过）及双架构两阶段 QEMU 重启门禁 `test-qemu-os01-install` / `test-aarch64-os01-install`；真机实测清单见 [`superpowers/reports/2027-01-01-opi6p-tf-install-hw-checklist.md`](superpowers/reports/2027-01-01-opi6p-tf-install-hw-checklist.md)。

- **OPI6PLUS TF 卡 GPT 分区与 FAT32/EXT2 格式化支持（2027-01-01，内核/用户态实现与宿主交叉校验已落地，待双架构 QEMU E2E 与 OPI6P 实机回归）**：
  - 已完成内核 `BLK*` ioctl、`BLKRRPART` 热重扫、`devfs` 块设备 `SYS_fsync`、启动期次盘 GPT 扫描与 `usb_msc` TUR 重试，以及共享格式化库 `user/diskfmt/` 与 `/bin/mkpart`、`/bin/mkfs.vfat`、`/bin/mkfs.ext2`（`test_blk_ioctl` + `test_diskfmt` 含 `fsck.vfat -n`/`e2fsck -fn` 宿主机单测全绿，双架构 QEMU 门禁 `test-qemu-disk-mkfs` / `test-aarch64-disk-mkfs` 已就绪）；真机实测清单见 [`superpowers/reports/2027-01-01-opi6p-tf-mkfs-hw-checklist.md`](superpowers/reports/2027-01-01-opi6p-tf-mkfs-hw-checklist.md)。

- **双架构早期低地址映射收敛与 Sky1 `[0, 0x200000)` 根因治理（`LMAP-M1`–`LMAP-M4`，2026-12-31，代码与 QEMU/宿主验证已闭环，待 OPI6P 实机回归）**：
  - 已完成根因收敛与双架构治理（详见 [`superpowers/specs/2026-12-31-dual-arch-early-low-map-hardening-design.md`](superpowers/specs/2026-12-31-dual-arch-early-low-map-hardening-design.md) 与 [`superpowers/plans/2026-12-31-dual-arch-early-low-map-hardening-plan.md`](superpowers/plans/2026-12-31-dual-arch-early-low-map-hardening-plan.md)）：
    - `LMAP-M1`：统一 `x86_64` / `aarch64` 高半区 `boot_context` 归一化，并将 AArch64 `PA [0, 2 MiB)` 未映射收敛为全平台通用契约；
    - `LMAP-M2`：全量收口 AArch64 低半区 VA 访问、将 handoff/DTB/ACPI 显式映射至 `TTBR1_EL1`，并在 M1/AP 入口立即将 `TTBR0_EL1` 切换至只读空页表（零页）；
    - `LMAP-M3`：`x86_64` 在 `arch_boot_runtime()`（Post-SMP）原子撤销 `kernel_map[0]` 并执行 `tlb_shootdown()`，保留与 `kernel_map[256]` 共享的高半区 PUD；
    - `LMAP-M4`：AArch64 M0 页表改为两阶段最小白名单映射（开 MMU 前仅映射 `B ∪ D ∪ {ctx, ext, mmap}`，`early_arena_preflight` 后补映 `early_arena`），彻底消除低地址空洞/未知 MMIO 的推测读取窗口。详见实机基线 [`superpowers/reports/2026-12-30-opi6p-smp-hardware-validation.md`](superpowers/reports/2026-12-30-opi6p-smp-hardware-validation.md)。

## 近期闭环索引（2026-12-30 ~ 2027-01-02）

完整「做了什么 / 关键结论 / 验证」见 [`changelog.md`](changelog.md)；此处只列条目名。窗口外的更早条目同样可在 changelog 中查到。

| 闭环项 | 日期 | 详情 |
|--------|------|------|
| **`DUP-23` + `ABS-S19`：ACPI 跨架构收敛（2027-01-02）**：IOVA 映射/延迟初始化/失败回滚/释放编排上提至 `kernel/acpi/acpi_map.c`（`acpi_map_ops_t`：窗口基址、一次性 arch 回调、按范围内存属性、单页 map/unmap、可选解映射后 TLB 同步），双架构 `acpi_arch.c` 仅留单页回调（x86 保留手写 4K walker——`arch_vmm_map_4k_new` 为 aarch64 专属）；6 个按位宽 `arch_acpi_io_{read,write}{8,16,32}` 符号收敛为 `arch_acpi_io_read/write(port, width, ...)` 单一入口（weak `-ENOTSUP` 兜底于 `uacpi_osal.c`，x86 强覆盖，aarch64 删 41 行空桩）；双架构 kernel 编译、`make test-host` 265 PASS/0 fail、`make test-static` 19/19、双架构 QEMU ACPI E2E（q35 / virt,acpi=on，SMP=2 含 `_S5` poweroff）全绿 | 2027-01-02 | [report](superpowers/reports/2027-01-02-dup-23-abs-s19-acpi-map-report.md) · [changelog](changelog.md#2027-01-02) |
| **`ABS-D12`：删除双架构 ASLR 透传壳并上提解释器偏置（2027-01-01）**：调用点直接使用 `<memory/aslr.h>`，中立层新增 `aslr_get_interp_bias()`（基于 `ARCH_USER_INTERP_BIAS_{BASE,BITS}`）；双架构 `aslr.c` 仅保留布局 `_Static_assert`，删除 `arch/{x86_64,aarch64}/aslr.h` 与 12 个 `x86_aslr_*` / `aarch64_aslr_*` 透传函数；ASLR 宿主 7 套件、x86 内核自测/193 syscall E2E 与 aarch64 systest 全绿 | 2027-01-01 | [report](superpowers/reports/2027-01-01-abs-d12-aslr-facade-report.md) · [changelog](changelog.md#2027-01-01) |
| **`DUP-25`：四个 libui 桌面应用共享 CLI/环境解析（2027-01-01）**：新增 `user/common/app_cli.{h,c}`，统一 `--socket`/`--probe`/`--width`/`--height`/`--scale`/`--seed`/`--dark`/`--light`、严格整数解析、大小写无关种子名/数字别名、`WM_SOCKET`/`OS01_SCALE`/`OS01_THEME_SEED`/`OS01_THEME_DARK` 解析与 `WM_DEFAULT_SOCKET_PATH` 默认常量；4 个应用删除私有 seed 映射与硬编码 `/tmp/wm.sock`，仅保留专有选项；新增 `app_cli_helpers` 宿主用例并通过 `desktop_libui_apps` E2E | 2027-01-01 | [report](superpowers/reports/2027-01-01-dup-25-desktop-cli-report.md) · [changelog](changelog.md#2027-01-01) |
| **`DUP-24`：`fw_cfg` 协议解析上提至架构中立驱动（2027-01-01）**：新增 `kernel/driver/fw_cfg.c` 统一 `FW_CFG_SIGNATURE` 探测、`FW_CFG_FILE_DIR` 目录遍历、`be32()`/`be16()` 与按名读取；双架构 `kernel/arch/{x86_64,aarch64}/driver/fw_cfg.c` 仅保留 `arch_fw_cfg_select()` / `arch_fw_cfg_read8()` 传输原语（aarch64 保留 `aarch64_fw_cfg_set_mmio()`）；新增 `test_fw_cfg_parse_file` 宿主用例覆盖 mock 传输全路径 | 2027-01-01 | [report](superpowers/reports/2027-01-01-dup-24-fw-cfg-report.md) · [changelog](changelog.md#2027-01-01) |
| **`ABS-S18`：动态链接器架构解耦（2027-01-01）**：`user/ldso/ldso.c`（4,493→4,373 行）与 `ldso_elf.h` 的 14+2 处 `__aarch64__`/`__x86_64__` 条件编译归零，架构专有 syscall/TP/TLS Variant I/II/DTV 影子槽/TLSDESC/入口跳转收敛至 `user/ldso/arch/{x86_64,aarch64}/ldso_arch.h`（单 TU 头内联，`arch/ldso_arch.h` 唯一派发点；`tlsdesc.S` 移入 aarch64 目录）；宿主 `test_ldso_units` 契约不变，双架构 DYNLINK-M1..M4 宿主+QEMU E2E 全绿（x86 191/191，aarch64 169/170 skipped=1） | 2027-01-01 | [spec](superpowers/specs/2027-01-01-abs-s18-ldso-arch-split-design.md) · [report](superpowers/reports/2027-01-01-abs-s18-ldso-arch-split-report.md) · [changelog](changelog.md#2027-01-01) |
| **`libgui` 彻底退役（2027-01-01）**：删除 `libgui/` 源码/头文件/构建与发行接线；删除 libgui 专用宿主/QEMU/探针测试与旧黄金脚本；`libgui` 包更名 `gui-libs`（仅 `libgfx.so`/`libwm.so`/`libui.so`）；`test_display_owner watch` 取代 `test_lvgl` | 2027-01-01 | [changelog](changelog.md#2027-01-01) · [gui](gui/gui.md#libgui-彻底退役2027-01-01) |
| **`OSREF-5` ② 显式内核睡眠契约（`ASSERT_CAN_SLEEP`）闭环**：复用 `percpu_t` 原 `vm_irq_depth` 槽位统一每核 `irq_depth`/`softirq_depth` SSOT 并收口 `aarch64/user_vm`；提供零开销 `ASSERT_CAN_SLEEP()`（仅 `KERNEL_LOCKDEP=1` 生效），覆盖 hard-IRQ / softirq / 纯 `preempt_disable()` 与 6 处核心阻塞原语，`test_lockdep` 补齐 6 组负向与边界用例 | 12-31 | [spec](superpowers/specs/2026-12-31-osref-5-assert-can-sleep-design.md) · [plan](superpowers/plans/2026-12-31-osref-5-assert-can-sleep-plan.md) |
| **遗留 `libgui` 用户程序迁移（2026-12-31）**：`user/wm` 光标资产下沉 `libgfx` 并去除 `-lgui`；`/bin/wm_gui_app`、`/bin/monitor --windowed` 迁移至 `libui.so`；`/bin/gui_gallery` 与 `gui6a` 黄金回归退役（`ui_gallery` 取代）；剩余 `-lgui` 仅 3 个 libgui 专用探针 | 12-31 | [changelog](changelog.md#2026-12-31) · [gui](gui/gui.md#遗留-libgui-用户程序迁移2026-12-31) |
| **路线图清理（2026-12-31，OPI6P 专题闭环移除）**：`OPI6P-M1`–`M4` 全部真机闭环，移除待办总览行与专题章节；同步更新 `docs/driver/driver.md` 现行驱动状态（双 RTL8126 纯 MSI-X、`CIXHA015` `EC0_` 风扇、Sky1 xHCI/Hub/TF/掉电持久性） | 12-31 | [driver](driver/driver.md#orange-pi-6-pluscix-p1-cd8160--sky1驱动接入2026-12-30--2026-12-31) · [changelog](changelog.md#2026-12-31) |
| **`OPI6P-M2`–`M4` 全部真机闭环**：`M2` xHCI/HID/Hub 热插拔/TF 读盘/掉电持久性；`M3` RTL8126 单向量 MSI-X 修复（`23fe72dd`，RTT `0.065–0.150 ms`）+ `eth0`/`eth1` 双口与 GCS `testing`/`stable` 签名 channel 发布（`ospkg-20261231-318`）；`M4` `CIXHA015` `EC0_` 风扇接入（`8d520aee`）、Workbench 与优雅关机；顺手修复 `Ctrl-C` 误杀 `dropbear` 及 `/bin/console` 透传 `Ctrl-C`（`dd4ff2e0`） | 12-31 | [report](superpowers/reports/2026-12-30-opi6p-smp-hardware-validation.md) · [checklist](superpowers/reports/2026-12-31-opi6p-m4-hw-validation-checklist.md) |
| **路线图清理（2026-12-31，GUI-6H、GUI-7D、DISP-1、OPI6P-M1 闭环）**：移除已完成 `GUI-6`、`GUI-7` 与 `DISP-1` 专题（未完成项均归 0，待办总览行与专题章节删除），移除 `OPI6P-M1` 里程碑行（OPI6P 未完成项 4→3）并刷新 `OPI6P-M2`/`M3` 真机状态与 `opi6plus` channel 进展；基准更新至 `a4ac44c2`；测试目录计数刷新为 `config/test-catalog.json` 645 条目 / `config/test-scenarios.json` 634 场景（0 空 `scenarios`）；将 `docs/gui6` 合并入 `docs/gui`（总纲与原型）；同步 gui/arch/memory/bringup-guide/driver/testing/changelog 文档 | 12-31 | [changelog](changelog.md#2026-12-31) |
| **`GUI-6H`：Craton Desktop Environment 真机验收闭环**（OPI6 Plus 接 7 寸屏完成真机回归与性能验收；GUI-6A–GUI-6H 与整个 GUI-6 专题闭环） | 12-31 | [changelog](changelog.md#2026-12-31) · [gui](gui/GUI-6_MASTER_DESIGN.md) |
| **`GUI-7D`：原生应用迁移至 `libui.so` 与 GUI-7 闭环**（`/bin/wm_shell`、`/bin/settings`、`/bin/packages`、`/bin/files` 声明式迁移并删除旧 layout/render；`libui` WM bridge 扩展 `mark_dirty`/`set_extra_fd`/`wm_client`；Material Symbols 导航图标；`desktop_libui_apps` E2E；`libgui` 遗留应用进一步缩减） | 12-31 | [changelog](changelog.md#2026-12-31) · [gui](gui/gui.md) |
| **`OPI6P-M4`：ACPI 温控、ACPI Fan 驱动与 `fand --wait-sec` 落地 + 真机温控取证**（uACPI `ThermalZone._TMP` 延迟绑定、ACPI Fan 经 `ACPI_WQ_NOTIFY` 桥接 `/dev/fan0` 与 UDM shutdown failsafe；OPI6P 实机 13/13 ThermalZone 采样正常，板载 DSDT 无标准 ACPI Fan；余 `cix-ec-fan`/Workbench/优雅关机验收） | 12-31 | [spec](superpowers/specs/2026-12-31-opi6p-m4-thermal-fan-workbench-design.md) · [checklist](superpowers/reports/2026-12-31-opi6p-m4-hw-validation-checklist.md) · [changelog](changelog.md#2026-12-31) |
| **`OPI6P-M3`：双 RTL8126 5GbE、SMMUv3 bypass 校验与 `opi6plus` 发布目标**（IORT SMMUv3 解析与 Stage-3 静默校验、Sky1 多根 CRS/PCI BAR 预映射、`rtl8126` 驱动接入 lwIP；OPI6P 实机双 SMMUv3 `bypass=ok`、双网口探测、`eth0` DHCP、`wget`/`curl`、Dropbear SSH 登录；`aarch64/opi6plus` release target 与 `ospkg` 平台支持落地；余 `eth1`/MSI-X/channel 首次发布） | 12-31 | [spec](superpowers/specs/2026-12-30-opi6p-m3-rtl8126-smmuv3-design.md) · [changelog](changelog.md#2026-12-31) |
| **`LMAP-M1`–`M4`：双架构早期低地址映射收口与空指针/推测访问防护**（AArch64 M0 两阶段白名单 + `PA [0, 2 MiB)` 永不映射、M1/AP `TTBR0_EL1` 立即切共享空根、高半区 bootctx 规范化、`x86_64` Post-SMP 撤销 `kernel_map[0]`；代码/QEMU/宿主验证闭环，待 OPI6P 实机回归） | 12-31 | [spec](superpowers/specs/2026-12-31-dual-arch-early-low-map-hardening-design.md) · [plan](superpowers/plans/2026-12-31-dual-arch-early-low-map-hardening-plan.md) · [changelog](changelog.md#2026-12-31) |
| **`OPI6P-M1` 真机闭环与 `OPI6P-M2` Sky1 xHCI / USB 根盘取证**（`opi6plus` 平台目标与 `0xA8000000` 布局、DBG2/IORT 两跳/MCFG 多区间；`sky1_xhci` 驱动与 16 控制器容量；OPI6P 干净镜像复验 `requested=12 online=12`、自旋锁、runtime、11 AP 调度与 BusyBox `ash`，10/10 xHCI `running`、USB 根盘 `root=usba2`、HID 绑定；M2 余 HID 实际输入/热插拔/TF 卡） | 12-30 | [report](superpowers/reports/2026-12-30-opi6p-smp-hardware-validation.md) · [changelog](changelog.md#2026-12-30) |
| **`libterm` / `/bin/console` / `/bin/terminal` 拆分**（私有 `libterm.a` 统一 VT 核心、脏区与 PTY 生命周期；TUI 控制台独立为 `/bin/console` 且零 `libwm`，GUI 窗口终端 `/bin/terminal` 剥离 TUI/`/dev/fb` 路径；`terminal.libterm.pty` 场景与 inittab 同步） | 12-30 | [spec](superpowers/specs/2026-12-30-libterm-console-split-design.md) · [plan](superpowers/plans/2026-12-30-libterm-console-split-plan.md) · [changelog](changelog.md#2026-12-30) |
| **`GUI-7C`：MD3 黄金控件集、虚拟列表、UTF-8 TextField 与 `/bin/ui_gallery` 闭环**（`libui` 扩展事件/剪贴板/模态焦点与覆盖层、`<ui/widgets.h>` 全控件集、`/bin/ui_gallery` 展厅、`test_ui_widgets` 与 4 场景黄金 PPM） | 12-30 | [changelog](changelog.md#2026-12-30) · [gui](gui/gui.md) · [spec](superpowers/specs/2026-12-30-gui-7c-md3-widgets-design.md) |
| **`GUI-7B`：`libui.so` 声明式 UI 内核、纯整数 Flexbox 布局与脏区 Diff 闭环**（帧级 Arena 零逐帧分配、C11 作用域宏 DSL、`UI_CUSTOM_CANVAS`、纯整数三趟 Flexbox 与 UTF-8/CJK 折行、三形态响应式断点、64-bit ID 持久化状态池与原地墓碑重哈希、Command List 64-bit 哈希脏区 Diff 与阴影外扩、事件驱动 `poll()` WM 桥接与 16 MiB 表面预算；双架构 `libui.so`/`libui.a` 零浮点、严格 `DT_NEEDED` 仅 `/lib/libwm.so`+`/lib/libgfx.so`+`/lib/libc.so`；`test_ui_core` 8 用例与 3 场景黄金 PPM 通过，既有 5 套 23 场景黄金 PPM 零漂移） | 12-30 | [changelog](changelog.md#2026-12-30) · [gui](gui/gui.md) · [spec](superpowers/specs/2026-12-30-gui-7b-declarative-core-design.md) |
