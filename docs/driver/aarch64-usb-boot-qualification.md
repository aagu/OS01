# AArch64 USB Mass Storage 引导集成复验与实机记录

本文档记录 `feat/aarch64-usb-boot` 分支上 AArch64 USB Mass Storage（512 B、单 LUN、BOT）引导的自动化验证结果、`/etc/usb-boot-check.sh` 脚本验证，以及 Raspberry Pi 5 Model B 物理实机的待测边界；Dragon Q8B 另有 2026-12-12 的 U 盘启动复验与 TF 卡启动对照（见 §1 末条）。

## 1. 实机与硬件覆盖（QEMU + RPi5 / Dragon Q8B 实机串口取证）

- **RPi5 实机实测结果（2026-11-28，`/dev/ttyUSB0` 115200 8N1）**：
  - 硬件与固件：`boardrev c04170`、`bcm2712-rpi-5-b.dtb`、WoR `RPI_EFI.fd`（v0.3 DT 模式），测试 U 盘 `Kingston DataTraveler 2.0 1.00`（`0951:1665`，High-Speed `speed=3`，30233588 扇区，512 B 块）；
  - **已实测通过**：RP1 xHCI 接管（`bar1=0x1f00000000 dma=[0x0,0xc0000000) ctrls=2`、`rp1-usb0 @ 0x1f00200000`、`rp1-usb1 @ 0x1f00300000`）→ USB MSC 发布 `usba` → GUID 选盘并挂载 `root=usba2 boot=usba1 (/boot ok)` → 4 核 PSCI SMP（`requested=4 online=4 status=PASS`）→ `SHOOTDOWN-PROBE: OK`（经 `config.txt` `platform rpi5` 传递 `0x2000000000`）→ 拉起用户态 `init`（`pid=1`）→ `/bin/terminal`（`pid=2`）→ `BusyBox v1.36.1 ash`（`pid=3`，提示符 `# `）；
  - **PAN 阻断已闭环**：拉起 `init` 后首个 `getrandom` 曾触发 Data Abort（`ec=0x25 esr=0x9600004f` level-3 Permission fault、`spsr=0x204003c5` 的 Cortex-A76 硬件 `ARMv8.1-PAN` 置位 `PAN=1`、`far=0x07af57c0`）——`SYS_getrandom` 已改为经内核栈 256 B 缓冲分块生成 + `copy_to_user_ft()` / `STTRB` 回填（提交 `aca12031`），真机随即恢复并继续拉起 `terminal` 与 BusyBox ash。闭环记录见 `docs/changelog.md` 2026-11-28；
  - **其余待补**：`OS01-USB# ` shell 标记读回与拔除 U 盘冷启动阴性验证；
  - 串口原始日志归档：`test-results/rpi5-usb-boot/{serial-live.log,serial-run2.log,serial-run3.log,serial-run4.log}`。
- **Dragon Q8B 实机实测结果（2026-12-05，`/dev/ttyUSB0` 115200 8N1）**：
  - 硬件与固件：Radxa Dragon Q8B（`Radxa Computer Co., Ltd.` / `Radxa Dragon Q8B` / `V1.306`，SMBIOS T0 `Qualcomm Technologies, Inc.` `6.0.261015.BOOT.MXF.1.1.c1-00167-MAKENA-1`），测试 U 盘 `Kingston DataTraveler 2.0 1.00`（`0951:1665`，High-Speed `speed=3`，30233588 扇区，512 B 块）直插 USB0 根端口；
  - **已实测通过**：UEFI 匹配 SMBIOS 与 USB0 DevicePath 后传递 v5 `boot_context`（`UEFI-Q8B: qualified USB profile=1`）→ `q8b-xhci` 接管固件已配置的 SC8280XP DWC3 host（`q8b-usb0 @ 0xa400000 dma=[0x80000000,0xc80000000) (slots=64, ports=6)`）并通过 SMMUv2 `@ 0x15000000` 只读校验（`SMR[8]=0x80000800` → `S2CR[8]=0x00000006` → `CB6 @ 0x15086000 SCTLR.M=0` 恒等直通）→ USB MSC 发布 `usba` → GUID 选盘并挂载 `root=usba2 boot=usba1 (/boot ok)` → 8 核 PSCI SMP（`requested=8 online=8 status=PASS`）→ `SHOOTDOWN-PROBE: OK` → 拉起用户态 `init`（`pid=1`）→ `/bin/terminal`（`pid=3`）→ `BusyBox v1.36.1 (ash)`（`pid=4`）；外接 USB Hub（`1a86:8091`）及 HID 键鼠（`0513:0318`）同步枚举可用；
  - **`ash` 内实测**：验证 `/boot`、`/dev`（`usba`/`usba1`/`usba2`、`keyboard`/`mouse`/`fb`/`gfx0`）、`lsusb`、`lspci`、`hello`（`pid=9`）、`timeit /bin/hello`（`0.007563`）与 `systest`（产物镜像内未打入 `OS01_SYSTEST=1` 辅助测试二进制，`total=149 passed=140 failed=8 skipped=1`；6 例因辅助文件缺失返回 `rc=127`，另 `pselect_sleep` 与 `53_cow_kernel_outputs` 失败）；
  - 串口原始日志归档：`test-results/dragon-q8b-usb-boot/{diag-run1.log,diag-run2.log,diag-run3.log,diag-run4.log,live-run1.log,ash-manual.log}`。
- **Dragon Q8B 实机复验（2026-12-12，U 盘启动 + TF 卡启动对照，`/dev/ttyUSB0` 115200 8N1）**：
  - 启动源：UEFI 启动菜单手工选 `UEFI USB Kingston DataTraveler 2.0 60A44C3FACD3FDB1896F24BB`；U 盘 ESP GUID `fffb4e3f-8dcf-f4a4-2dd5-1253681aec91`（TF 卡为 `2173595d-244b-3ac3-b8ae-1e8198637736`），`UEFI-Q8B: qualified USB profile=1`；
  - **xHCI 枚举与绑定**：`[xhci] slot 1: USB device 0951:1665`（`root=1 port=0 speed=3 iface=08:06:50`）→ `[xhci-msc] probing disk=usba q8b-usb0 slot=1`；`slot 2: 1a86:8091` Hub（`[xhci-hub] ready … protocol=usb2 ports=4 ttt=1`，本轮**无下游设备**）；`slot 3: 0513:0318` HID（`root=4 speed=2`）→ `[xhci-hid] bound … iface=0 dci=3 kind=kbd` / `iface=1 dci=5 kind=mouse`；`[q8b-xhci] q8b-usb0 running @ 0xa400000 dma=[0x80000000,0xc80000000) (slots=64, ports=6)`；
  - **根盘与节点**：`fs: boot disk selected by GUID (usba), root=usba2 boot=usba1 (/boot ok)`，`/dev/usba1 /boot vfat ro`、`/dev/usba2 / ext2 ro`；`/dev/usba`(111) / `/dev/usba1`(112) / `/dev/usba2`(113) / `/dev/keyboard`(107) / `/dev/mouse`(108) 均已发布；`lsusb` 列出 Bus 001 Device 001/002(`1a86:8091`)/003(`0513:0318`)；
  - **UDM 快照**：`cat /proc/devices` → `buses=4 devices=10 bound=5 failed=0 unbound=5 quarantined=0`、`root_diag stage=mounted source=profile-guid candidates=1 disk=usba part=usba2 err=0`；`q8b-xhci-0`（platform / `q8b-xhci`，MMIO `0xa400000..0xa40ffff`，`refs=3`）、`xhci-hid-kbd`、`xhci-hid-mouse`（usb / `xhci-hid`，class=input）；
  - **启动源对称性（对照 TF 卡启动）**：TF 卡启动时 UEFI 只下发 SDHCI handoff，内核 `[q8b-xhci] no Q8B USB host configured`、`[usb_devfs] registered 0 USB device(s)`、`lsusb: cannot open /dev/usb`（U 盘插着也不注册 xHCI）；U 盘启动时反向 `[q8b-sdhci] no Q8B SDHCI host configured`。→ 核对 `os01,q8b-xhci` 与 USB 根盘/HID 条目**必须走 U 盘启动**；匹配键在快照里体现为设备名 `q8b-xhci-0`（日志未打印匹配键字符串）；
  - **本轮差异**：U 盘上的 `BOOTAA64.EFI` 是 SDHCI Phase 0 诊断构建，另输出了 DevicePath / SDCC2 MMIO / Apps SMMU 流表定标数据（每行前缀与每个字节各重复一次，使用前需去重）；两块 TC956x 网卡 probe 均为 `link=down`、未取得 DHCP；本轮未做 `ash` 内交互，取证走串口；
  - 串口与板端归档：`test-results/dragon-q8b-verify-2026-12-12/{usb-boot-02.txt,usb-boot-02.log,usb-session-01.log,usb-session-02.log,REPORT.md}`，结论见 `docs/changelog.md` 2026-12-12。

## 2. `/etc/usb-boot-check.sh` 验收脚本验证（QEMU `virt`）

在 `build/aarch64-clang/image/aarch64-uefi.img` 的临时私有副本上注入 `/usb-root.txt` 与 `/boot/USBESP.TXT` 标记，并将 `/etc/inittab` 设为 `tty1:respawn:/bin/sh /etc/usb-boot-check.sh`（重定向至 `/dev/tty`、依次 `cat` 两处标记、`exec /bin/sh -i` 输出 `PS1='OS01-USB# '`），经 `qemu-system-aarch64` USB-only 启动实测通过（`T5_SCRIPT_CHECK_PASS`）。

## 3. 自动化回归矩阵

| # | 命令 | 结果 | 说明 |
|---|------|------|------|
| 1 | `make PROFILE=x86_64-clang check-test-catalog` | PASS | 目录无漂移（384 项） |
| 2 | `make PROFILE=x86_64-clang test-harness` | PASS | Python harness 回归（含 `test_aarch64_usb_boot`、`test_harness_qemu_cmd`） |
| 3 | `test_aarch64_rp1_xhci` / `test_xhci_dma` / `test_aarch64_pcie_ecam` / `test-pmm-boot-reservation` | PASS | 32/32、77/77、24/24、6/6 全通过 |
| 4 | `test-xhci` / `test-xhci-phase2` / `test-xhci-phase3` / `test-usb-devfs` / `test-xhci-hid-*` | PASS | 7 套 xHCI 宿主套件全通过 |
| 5 | `make PROFILE=x86_64-clang test-header-object-audit test-driver-model-boundary` | PASS | 头文件与驱动边界静态审计通过 |
| 6 | `make PROFILE=x86_64-clang test-qemu SUITE=usb-boot` & `SUITE=usb-hid` | PASS | x86_64 USB 启动（6/6）与 USB HID（4/4）回归通过 |
| 7 | `make PROFILE=aarch64-clang test-aarch64-usb-boot` | PASS | `usb-only`、`dual`、`wrong-esp-type` 全通过（源镜像与固件 sha256 不变） |
| 8 | `make PROFILE=aarch64-clang test-aarch64-pcie` | PASS | `ecam-virt`、`ahci-virt`、`no-ecam` 全通过 |
| 9 | `make PROFILE=aarch64-clang AARCH64_PLATFORM=rpi5 aarch64-uefi` | PASS | RPi5 UEFI 镜像构建通过 |
| 10 | `make PROFILE=aarch64-clang AARCH64_PLATFORM=dragon-q8b aarch64-uefi` | PASS | Dragon Q8B UEFI 镜像构建通过 |

> 注：顶层 `make PROFILE=x86_64-clang test-host` 存在 `master` 既有 `scripts/audit_libc_api.py` manifest 漂移（`sys/uio.h`、`openat`、`dup3`、`pipe2`）；`make PROFILE=aarch64-clang test-aarch64 MODE=user-runtime USER_RUNTIME_CASE=product` `cpu=1` 通过，`cpu=2` 存在 `master` 既有 `SHOOTDOWN-PROBE: FAIL scratch-non-empty`（`0x10000000` 与 `aarch64_pcie_prepare` MMIO32 窗冲突）。
