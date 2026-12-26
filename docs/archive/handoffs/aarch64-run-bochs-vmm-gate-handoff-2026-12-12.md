# aarch64 `make run`（bochs-display）启动挂死 handoff — 2026-12-12

状态：**已闭环修复**（同日后续提交）。初版取证停在精确调用链后按指示暂停；随后外部复核补齐了根因、
触发提交与对照实验，本文档已按确认事实修订（勘误见下），修复方案「Stage 3 预映射 + Stage 5 消费」
已实施并通过全部门禁（见文末「修复记录」）。

## 症状

`make PROFILE=aarch64-clang run`（SMP 默认 1，GTK 窗口 + `-device bochs-display`）：

- 串口停在 `subsys: init  thermal ... ok` 之后，**无** `[ap-sched]` / `init:` / ash；
- QEMU 窗口持续显示 "Guest has not initialized the display (yet)."——guest 从未编程 bochs-display；
- 无 panic 输出：内核静默停死（`vmm_gate_violation` 的弱默认是无限自旋，不打日志）。

对照：`MODE=boot-contract`（7/7）与 `MODE=smp`（9/9）**全绿**——这两个套件不挂
`-device bochs-display`，UEFI handoff 无 framebuffer（`[fb] no framebuffer in handoff`），
走不到本路径。`run` 是当前唯一复现入口。

## 复现配方

```bash
# 诊断 DTB（run.mk 的默认分支：dumpdtb + dtc，AARCH64_UEFI_SMP_DIAGNOSTIC_DTB 未定义即走此分支）
qemu-system-aarch64 -M virt,gic-version=2 -cpu cortex-a53 -smp 1 \
  -machine dumpdtb=/tmp/run.dtb.sparse -display none -m 512
dtc -I dtb -O dtb -o /tmp/run.dtb /tmp/run.dtb.sparse

# run 的完整设备组合（serial 换 stdio 便于观察；-display gtk 时出现用户截图中的窗口）
timeout 30 qemu-system-aarch64 -M virt,gic-version=2,acpi=off -cpu cortex-a53 -smp 1 -m 512 \
  -drive if=pflash,format=raw,readonly=on,build/aarch64-clang/firmware/QEMU_EFI.fd \
  -drive if=none,file=build/aarch64-clang/image/disk.img,format=raw,readonly=on,id=disk \
  -device virtio-blk-device,drive=disk -device virtio-rng-device \
  -device bochs-display -device qemu-xhci,id=xhci \
  -device usb-kbd,bus=xhci.0 -device usb-mouse,bus=xhci.0 \
  -dtb /tmp/run.dtb -serial stdio -display none -no-reboot -no-shutdown
```

注意必须带诊断 DTB（否则 EDK2 有 ACPI 不交 FDT，内核 no-DTB FATAL，见
[aarch64-uefi-acpi-vs-fdt] 结论）。

## 取证链（QEMU 11.1.4，本机 TCG）

1. **不崩、只停**：`-d int` 显示 handoff 后 IRQ 正常；`vmm_gate_violation` 弱默认
   （`kernel/arch/aarch64/memory/vmm_gate.c:25`）是 `for(;;)` 静默自旋，无任何日志。
2. **QMP `info registers`**（挂死 ~16 s 后）：`PC=ffff00004011eab4` → `vmm_gate_violation`；
   `X10=ffff000040191e08` → `s_slots`（`kernel/arch/aarch64/runtime/printk_fb.c` 的 fb
   ping-pong 槽位表）；PSTATE I/F 置位（自旋持锁态）。
3. **FP 链回溯**（QMP `x /56gx 0x<SP>`，注意 monitor `x` 走 MMU、`xp` 是物理地址）：

   ```
   vmm_gate_violation                     vmm_gate.c（自旋）
   ← aarch64_pt_map_4k_ext                vmm_backend.c/page_table.c（入口 vmm_gate_check()）
   ← aarch64_fb_remap_prepare             runtime/printk_fb.c（fb ping-pong 4 KiB 重映射）
   ← bochs_probe                          arch/aarch64/driver/bga.c
   ← restore_bar_and_cmd                  pci bar.c（probe 恢复 BAR 与命令寄存器）
   ```

4. **触发条件**（`vmm_gate.c:208 vmm_gate_check()`）：`smp_starting != 0` 后任何 PT 修改
   要求 `ipi_ready_count >= dtb_cpu_count()`。run 挂死时 BSP 尚未走到 ipi_ready publish
   （串口无 `[ap-sched] release gate open` 行），`ipi_ready_count == 0 < expected` → violation。
5. **时序窗口**：`bochs_probe` 发生在 subsys/device 阶段（thermal 之后、SMP bring-up 完成
   之前）——`aarch64_fb_remap_prepare` 直接对 TTBR1 root 做 `aarch64_pt_map_4k_ext`，撞上
   未就绪的 gate。

## 根因（外部复核确认）

**Bochs 驱动在 VMM 禁止修改页表的启动窗口内，为 BAR0 显存新建了 TTBR1 映射。**

- `arch_boot_percpu()` 先设置 `smp_starting=1`，随后设备初始化调用 `bochs_probe()`；BSP 要到
  `arch_boot_runtime()` 才发布 `ipi_ready`。QMP 实测挂死现场为 `smp_starting=1`、
  `ipi_ready_count=0`、`dtb_cpu_count()=1`——**单核拓扑也要把 BSP 计入 gate 期望值**，因此
  第一次 4 KiB 映射就触发 `vmm_gate_violation()`，进入无日志的无限循环。此时驱动还没执行
  显示模式设置，所以串口停在 `thermal ... ok`，屏幕也一直未初始化。
  [启动顺序](../kernel/core/main.c) · [bochs probe](../kernel/arch/aarch64/driver/bga.c) · [VMM gate](../kernel/arch/aarch64/memory/vmm_gate.c)
- **触发提交 = `813e187e`**（aarch64 framebuffer write-combining）：把 Bochs probe 中获取
  BAR0 地址的 `pci_iomap_range()` 换成 `aarch64_fb_remap_prepare()`——前者经 backend
  `map_mmio` 消费 Stage-3 已预映射的 2 MiB Device 块（零页表写入），后者在 probe 阶段新建
  4 KiB WC 叶子，把页表写入带进了禁改窗口。`git blame` 与父提交差异定位，与下文 A/B 结果
  （故障早于当天四治理提交）一致。
- **对照实验**（同一份镜像、无窗口 QEMU）：挂 `bochs-display` 复现挂死；仅移除该设备即进入
  BusyBox ash。

**勘误**：本文档初版推测「`aarch64-pcie-bochs-virt` 套件驱动 bochs 却通过」——**实际本地归档为
FAIL**，按归档参数重放命中同一 gate，完整帧链确认为 `device_boot_init → bus_bind_all →
pci_bus_probe → bochs_probe`。该套件失败与 `run` 同因，随本次修复一并闭环。

## A/B 裁决：既有问题，非 2026-12-12 回归

```bash
git checkout b20f63f3 -- kernel/   # 当天四提交（c0472563/706081ab/169ee189/56ae9644）之前的 master
make PROFILE=aarch64-clang LOG_TARGET=both image
# 同一 QEMU 命令复跑 → 同样停在 "subsys: init thermal ... ok"
git checkout HEAD -- kernel/       # 恢复（注意：git rm 删掉的文件会被 checkout 带回暂存区，需再次 git rm -f）
```

基线内核的指纹：`[time] RTC wall clock: %04u-…` 原样格式串（DUP-10 之前的 mini formatter），
确凿为旧代码。**同挂点复现，裁决为既有问题。**

顺带确认：`vmm_gate_check` 与四提交改动面（log.c 迁移、Pos.lock 静态初始化、RTC 契约拍平、
PCI 旧 MSI-X 删除、e1000 legacy 删除）零交集。

## 为什么此前未暴露

- `run` 是唯一默认挂 `bochs-display` 的入口；EDK2 无 BochsDisplayDxe，handoff 无
  framebuffer（串口有 `[fb] no framebuffer in handoff; color_printk disabled` +
  `[logo] skipped: no framebuffer`），显示模式由内核 bochs 驱动自行设置——probe 内的
  fb remap 是这条内核驱动路径独有的 PT 修改。
- CI/本地门禁（boot-contract、smp、network、pci-msi）都不挂 bochs-display。
- `vmm_gate_violation` 静默自旋，故障现场不可见，启动看起来只是"卡住"。

## 修复记录（已实施、已验证）

采用方案「**Stage 3 预映射 + Stage 5 消费**」——BAR0 显存映射移入 PCIe 预映射阶段，probe 只
消费现成映射，保留 VMM gate 的 SMP 保护语义：

1. **Stage 3（`arch/aarch64/bus/pci.c`）**：扩展 `pcie_prepare_bochs_bar0()` 同时识别
   MMIO32 与 MMIO64 的 Bochs BAR0，沿用 BAR 尺寸、PCI→CPU 地址转换与 UEFI RAM 重叠校验，
   将显存区间以 `Normal-NC` 映射到直映地址（新增 `aarch64_pt_ensure_normal_nc_2m()` 与
   `aarch64_boot_mmio_map_nc()`），记录 BDF/PA/VA/长度。通用 MMIO32 窗口在 BAR0 边界切分
   （`pcie_map_mmio32_window()`），其余区域保持 `Device-nGnRnE`——BAR0（0x10000000）落在
   通用窗口内，不切分会产生同 PA 的 Device/Normal-NC 双映射。root 需先于预映射发布进
   `s_ready_roots[]`（`can_size_bar`/`translate_resource` 都查发布副本），MMIO32 标记完成后
   回写刷新 `mapped` 标志。
2. **Stage 5（`arch/aarch64/driver/bga.c`）**：`bochs_probe()` 经
   `aarch64_pcie_bochs_bar0_lookup()` 按 BDF + BAR0 地址核对预映射记录，两条 GOP 分支共用
   直映 VA，替换 `aarch64_fb_remap_prepare/commit/abort()`；预映射缺失时记录原因并返回
   `-ENODEV`，系统继续启动。ping-pong 槽位机制仅剩运行期 setres 换模式路径使用（gate
   开闸后，合法）。
3. **hosttest**：`test_aarch64_pt_software_bits.c` 新增
   `test_ensure_normal_nc_2m_block_and_alias_conflict`——断言 NC 2 MiB 块描述符属性、幂等
   re-ensure、同 VA Device 映射被拒（ECONFLICT，即「BAR0 无残留 Device 别名」的可执行形式）。

**门禁结果**：`aarch64_pcie_test.py --check all` 五案（ecam-virt/ahci-virt/usb-devfs/
bochs-virt/no-ecam）全 PASS；bochs-virt 1 核与 2 核分别 PASS（`[bochs-display] bound
1024x768`、`__FB_LS_RC=0__`、`__BOCHS_LSPCI_RC=0__`、`__BOCHS_DONE__`）；`make run`（挂
bochs-display）进入 BusyBox ash，`/dev/fb` + `/dev/gfx0` 在位，`setres 800 600` 切换成功
（`setres -l` 报 `Current: 800x600 (CURRENT)`）；`MODE=boot-contract` 7/7、`MODE=smp` 9/9、
`make test-host` 343 PASS（含新增断言）、`make test-static` 全绿。串口证据
`pcie: bochs-BAR0 pre-map NC pa=10000000 va=ffff000010000000 size=1000000`（BAR0 Normal-NC）
+ probe 零 remap 调用（BAR2 仍经 `pci_iomap_range` 走 Device 预映射块）。

## 关联

- DUP-10 闭环（56ae9644）后 aarch64 首次启用统一 `log.c` 的 `LOG_TARGET_FB` 路径，
  顺带修复了 `Pos.lock` BSS 零值=已锁的潜伏挂死（见 changelog 2026-12-12）——与本问题
  无关，但取证时曾作为嫌疑排除。
- 本机 QEMU 基线失败台账（记忆卡 aarch64-local-qemu-baseline-reds）已增记本条并随修复
  闭环销账：`run`（bochs-display）在 subsys thermal 后 vmm_gate_violation 挂死，
  A/B 已核验勿判回归；修复后 `run` 恢复进 ash。
- 初版候选方向（时序推迟/gate 单核豁免/violation 可观测性）已被 Stage 3/5 方案取代；
  「violation 先打日志再自旋」的可观测性改进仍未做，留作独立小项。
