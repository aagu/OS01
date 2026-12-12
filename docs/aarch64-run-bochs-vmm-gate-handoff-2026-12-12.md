# aarch64 `make run`（bochs-display）启动挂死 handoff — 2026-12-12

状态：**未修**。A/B 基线已裁决为**既有问题**（早于 2026-12-12 的 DUP-10/12、ABS-D5/D6 四提交），
与当天主线改动无因果。取证已到精确调用链，修复方向候选见文末；按用户指示停止排查，本文档供后续接手。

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

## 修复方向候选（未实施、未验证）

1. **时序**：bochs probe（或其 fb remap）推迟到 `ipi_ready_count` 达标之后；或将
   `aarch64_fb_remap_prepare` 的 TTBR1 修改改走授权的 edit 事务（`aarch64_vm_edit_begin`
   类路径）而非裸 `aarch64_pt_map_4k_ext`。
2. **gate 语义**：单核拓扑（`dtb_cpu_count()==1`、无 AP）下 `smp_starting` 开闸但 BSP
   自身 `ipi_ready` 尚未 publish 的窗口是否应豁免——需对照 C2 spec 的开闸定义。
3. **可观测性（低成本，建议无论如何先做）**：`vmm_gate_violation` 弱默认先 `log_err` 一次
   再自旋（注意该路径上 log 不得再触发 PT 修改；串口直写 `serial_printk` 类早期输出需对照
   日志规范豁免清单）。
4. 旁证待查：`aarch64-pcie-bochs-virt` 套件同样驱动 bochs 却通过——确认其 probe 时序/
   SMP 配置与本路径的差异（本地 `build/aarch64-clang/logs/tests/aarch64-pcie-bochs-virt/`
   有历史归档）。

## 关联

- DUP-10 闭环（56ae9644）后 aarch64 首次启用统一 `log.c` 的 `LOG_TARGET_FB` 路径，
  顺带修复了 `Pos.lock` BSS 零值=已锁的潜伏挂死（见 changelog 2026-12-12）——与本问题
  无关，但取证时曾作为嫌疑排除。
- 本机 QEMU 基线失败台账（记忆卡 aarch64-local-qemu-baseline-reds）应增记本条：
  `run`（bochs-display）在 subsys thermal 后 vmm_gate_violation 挂死，A/B 已核验勿判回归。
