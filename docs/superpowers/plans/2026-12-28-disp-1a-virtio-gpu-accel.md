# DISP-1A：VirtIO-GPU PCI 2D 呈现链路加速与双架构对齐实施计划

- **日期**：2026-12-28
- **关联规格**：`docs/superpowers/specs/2026-12-28-disp-1a-virtio-gpu-accel-design.md`
- **分支**：`feat/disp-1a-virtio-gpu-accel`

---

## 提交拆分与垂直切片规划

按逻辑清晰、每步可独立编译与验证的原则拆分为 5 个提交：

### Commit 1：`docs(disp-1a): add VirtIO-GPU 2D acceleration design spec and plan`
- 新增 `docs/superpowers/specs/2026-12-28-disp-1a-virtio-gpu-accel-design.md`
- 新增 `docs/superpowers/plans/2026-12-28-disp-1a-virtio-gpu-accel.md`

### Commit 2：`feat(display): extend UAPI, fb_backend_ops, fb_state, /dev/fb and /dev/gfx0 for DISP-1A`
- `kernel/include/uapi/fb.h`：新增 `FB_CAP_*`、`FB_FLUSH_RECTS_MAX`、`FB_CURSOR_MAX_SIZE`、7 个固定布局结构体及 `_Static_assert`、6 个 ioctl（`FBIOGET_CAPS`..`FBIOPOLL_DISPLAY_EVT`）。
- `kernel/include/uapi/gfx.h`：包含 `<uapi/fb.h>`，新增 `GFX_GET_DISPLAY_CAPS`、`GFX_CURSOR_SET_IMAGE`、`GFX_CURSOR_MOVE`、`GFX_POLL_DISPLAY_EVT`。
- `kernel/include/driver/fb_backend.h`：新增 `FB_BACKEND_FLAG_{BATCH_FLUSH,PAGEFLIP,HW_CURSOR,DISPLAY_EVENT}` 与 5 个可选后端钩子（`flush_rects`、`present_page`、`cursor_set_image`、`cursor_move`、`poll_display_event`）。
- `kernel/include/driver/fb_state.h` & `kernel/driver/fb_state.c`：实现 6 个锁安全后端分发封装与 `fb_owner_check()`。
- `kernel/driver/fb.c`：实现 `/dev/fb` 6 个新 ioctl（校验合成器隔离、`reserved`/`flags`、防溢出矩形、用户态拷贝）。
- `kernel/driver/gfx.c`：
  - 为新增 `fb_backend_*` / `fb_owner_check` 提供 weak 默认桩；
  - 升级 `GFX_PRESENT_RECTS`：双缓冲路径调用 `fb_backend_present_page`（成功与失败均跳过末尾 `fb_backend_flush_rect`）；非翻页路径调用 `fb_backend_flush_rects`；
  - 实现 `GFX_GET_DISPLAY_CAPS` / `GFX_CURSOR_SET_IMAGE` / `GFX_CURSOR_MOVE` / `GFX_POLL_DISPLAY_EVT`；
  - `gfx_view_t` 记录 `hw_cursor_used`，在 `GFX_RELEASE` / `gfx_release_file` 释放所有权前且无自旋锁时自动隐藏硬件光标。
- 验证：`test_fb_resolution_ioctl`、`test_fb_state_suite`、`test_gfx_device` 通过。

### Commit 3：`feat(virtio-gpu): add double-buffering, batch flush, HW cursor plane, and display events`
- `kernel/include/driver/virtio_gpu.h`：新增 `VIRTIO_GPU_EVENT_DISPLAY`、`VIRTIO_GPU_CMD_{UPDATE,MOVE}_CURSOR`、`VIRTIO_GPU_CURSOR_*`、`virtio_gpu_cursor_pos`（16B）、`virtio_gpu_update_cursor`（56B）与 `_Static_assert`。
- `kernel/driver/virtio_gpu_pci.c`（x86_64 与 aarch64 共用）：
  - 统一 `cmd_mutex` 保护 `controlq`、`cursorq` 与驱动状态；修复 `vgpu_cmd_get_display_info()` 锁外读 `resp_va` 竞争与 `vgpu_post_commit()` 无锁读 `active`；
  - 双缓冲资源管理（`res_ids[2]`、`page_count` 1/2、非 2 MiB 对齐安全的 `vgpu_attach_backing_range()`、OOM 自动单缓冲降级）、`vgpu_can_pageflip`、`vgpu_present_page`（`TRANSFER_TO_HOST_2D` 资源局部 offset -> `SET_SCANOUT` -> `RESOURCE_FLUSH`）与 `vgpu_flush_rects`；
  - 通用化 `vgpu_setup_queue()` 初始化 `cursorq (1)`，分配 4×4 KiB 光标页 + 64×64 `B8G8R8A8_UNORM` 资源，实现 `vgpu_cursor_set_image`（先同步等待 `controlq` 传输再发 `cursorq` `UPDATE_CURSOR`）、`vgpu_cursor_move`（未上传前 no-op、可见性变化发 `UPDATE_CURSOR`、纯移动发 `MOVE_CURSOR`）与 `cursorq` 超时隔离；
  - 实现 `vgpu_poll_display_event()` 读取并清除 `VIRTIO_GPU_EVENT_DISPLAY` 后查询最新 `GET_DISPLAY_INFO`。
- `hosttests/cases/test_virtio_gpu_pci.c`：扩展 mock 设备支持 `cursorq`（vq 1）、双资源 `SET_SCANOUT`/局部 offset 校验、事件位注入，覆盖全部新增逻辑与异常路径。
- 验证：`test_virtio_gpu_pci` 通过。

### Commit 4：`feat(wm): wire libgfx display caps & HW cursor plane with automatic software fallback`
- `libgfx/gfx.h` & `libgfx/gfx.c`：新增 `gfx_get_display_caps`、`gfx_cursor_set_image`、`gfx_cursor_move`、`gfx_poll_display_event`。
- `user/wm/wm_render.h`、`user/wm/wm_render.c`、`user/wm/wm_main.c`：
  - 新增 `wm_render_enable_hw_cursor()` 与 `wm_render_sync_hw_cursor()`；
  - `hw_cursor_active == true` 时在 `wm_main.c` 主循环中剔除 `cursor_dirty`，鼠标移动仅发 `gfx_cursor_move()`，零底图重绘与零 `gfx_present_rects()`；
  - `hw_cursor_active == false` 时保持原软件光标路径 100% 不变。
- `hosttests/cases/test_wm_suite.c`（或对应 WM 测试）：验证硬件光标启用时指针移动不产生 scene damage 且不调用软件 `draw_cursor`，禁用时保持软件光标行为。
- 验证：WM 宿主测试与 GUI-6B/6D 无头 PPM Golden 回归 100% 哈希一致。

### Commit 5：`test(disp-1a): align aarch64 virtio-gpu-pci switch, dual-arch QEMU E2E, and roadmap status`
- `mk/components/run.mk`：校验并文档化 `AARCH64_QEMU_DISPLAY=virtio-gpu-pci` 切换。
- `qemutests/virtio_gpu_e2e.py`：双架构（`x86_64` `-vga virtio` + `aarch64` `-device virtio-gpu-pci`）无头 QEMU E2E 验证脚本，覆盖 `virtio-gpu-pci` 绑定（`pages=2`、`cursorq`）、`FBIOGET_CAPS`、批量脏区提交、翻页与硬件光标。
- `docs/roadmap.md`：按实际完成与验证结果更新 `DISP-1A` 状态说明。

---

## 全量验收清单

- `python3 scripts/audit_libc_api.py --audit` -> `[audit] OK`
- `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog check-scenarios` -> 0 drift
- `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host HOST_TEST_JOBS=4` -> 全部通过
- 双架构构建：`x86_64-clang`（`lib`, `kernel.bin`, `validate-uefi`, `user`）与 `aarch64-clang`（`qemu-virt` / `rpi5` / `dragon-q8b` `aarch64-uefi-kernel` & `BOOTAA64.EFI`, `lib`, `user` + `audit_user_pie.py --machine aarch64`）
- GUI-6B/6D 无头 PPM Golden 回归 100% 一致
- 双架构无头 QEMU E2E 验证通过
