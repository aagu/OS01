# USBHP-2 实施计划：M2 HID 键鼠重连与多级 Hub 级联拓扑

- **关联设计**：`docs/superpowers/specs/2026-12-23-usbhp2-hid-hub-design.md`
- **分支**：`feat/usbhp2-hid-hub`（基于 `master` `1ccbeba`）

## 分步提交规划

1. **Commit 1 (`docs`)**：落地 `USBHP-2` 设计方案与实施计划。
2. **Commit 2 (`feat(xhci,hub,usb_devfs)`)**：
   - `kernel/driver/xhci.c` / `kernel/include/driver/xhci.h`：新增 `xhci_slot_is_descendant_of`、`xhci_find_child_slot_locked`、`xhci_collect_subtree_slots_locked`、`xhci_collect_root_port_slots_locked`、`xhci_reclaim_subtree_locked` 及 `slot->hub_port_probed_mask`。
   - `kernel/driver/xhci_hub.c` / `kernel/include/driver/xhci_hub.h`：新增 `xhci_hub_poll_port_status`、`xhci_hub_clear_port_changes`、`xhci_hub_probe_port`。
   - `kernel/driver/usb_devfs.c` / `kernel/include/driver/usb_devfs.h`：支持多级拓扑路径（`1-2.1.3`）与 `usb_devfs_unregister_location`。
3. **Commit 3 (`feat(xhci-hid,hotplug)`)**：
   - `kernel/driver/xhci_hid.c` / `kernel/include/driver/xhci_hid.h`：解除 `depth <= 1` 限制（支持 `depth 0..5` 祖先链监控）、在退役/UDM 注销后释放 `s_kind_bound[k]`、新增 `xhci_hid_detach_slot` 与 `xhci_hid_attach_slot`。
   - `kernel/driver/xhci_hotplug.c`：将 Root Port 与 Hub 下游端口插拔统一接入 HID 动态卸载/重绑定、`usb_devfs` 拓扑增删，并增加 200ms 自顶向下 Hub 端口运行期监控。
4. **Commit 4 (`test`)**：
   - 扩充 `hosttests/cases/test_usb_hotplug.c` 与 `hosttests/cases/test_usb_devfs.c`，覆盖多级 Hub 级联销毁顺序、拓扑路径、HID 反复重连与按键防粘连。
   - 扩充 `qemutests/usb_hotplug_e2e.py`，新增直连键鼠重绑定 + `usb-hub` 下游键鼠拔插与级联拔出 E2E 场景，并在 `x86_64` 与 `aarch64` 实跑通过。
5. **Commit 5 (`docs`)**：更新 `docs/roadmap.md` 标记 `USBHP-2` 验收完成。
