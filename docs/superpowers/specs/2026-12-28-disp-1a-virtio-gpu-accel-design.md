# DISP-1A：VirtIO-GPU PCI 2D 呈现链路加速与双架构对齐设计规格

- **日期**：2026-12-28
- **状态**：Review-Ready
- **目标里程碑**：`docs/roadmap.md` — `DISP-1A`（2D 显示呈现加速与双架构对齐）
- **适用架构**：`x86_64-clang` 与 `aarch64-clang` 双架构齐平（同一份架构无关驱动 `kernel/driver/virtio_gpu_pci.c`）

---

## 1. 背景与目标

OS01 已具备架构无关的 Modern VirtIO 1.2 GPU PCI 2D 驱动（`kernel/driver/virtio_gpu_pci.c`），支持单缓冲 2D 扫描输出与单矩形 `flush_rect`。但现有呈现链路仍存在四个瓶颈：

1. **脏区合包放大**：`GFX_PRESENT_RECTS` 在提交给后端时将所有脏矩形折叠为单个外接包围盒再调用一次 `fb_backend_flush_rect`，当屏幕对角同时发生局部更新时会触发近乎全屏的 `TRANSFER_TO_HOST_2D + RESOURCE_FLUSH`。
2. **缺少 VirtIO-GPU 双缓冲翻页**：`virtio_gpu_pci.c` 仅分配单份扫描输出资源且未实现 `can_pageflip` / 原子翻页，合成器局部写入直接落入正在扫描输出的单一资源，存在撕裂窗口。
3. **软件光标导致全路径重绘**：`user/wm` 在鼠标移动时必须将新旧光标矩形加入 `scene->damage`、重绘底图/窗口并执行 `GFX_PRESENT_RECTS`，无法利用 VirtIO-GPU 硬件光标平面（`cursorq`、`UPDATE_CURSOR`、`MOVE_CURSOR`）。
4. **缺少统一扩展能力查询与动态分辨率通知**：用户态无法通过统一 `/dev/fb` 或 `/dev/gfx0` ioctl 查询后端加速能力（批量脏区、翻页、硬件光标、动态分辨率事件），也无法感知宿主窗口缩放触发的 `VIRTIO_GPU_EVENT_DISPLAY`。

**本规格目标**：
- 在 **x86_64** 与 **aarch64** 上统一支持 `virtio-gpu-pci` 2D 呈现加速，其中 aarch64 支持通过 `AARCH64_QEMU_DISPLAY=virtio-gpu-pci` 独立切换至 `virtio-gpu-pci` 驱动；
- 补齐统一 `/dev/fb` 与 `/dev/gfx0` 扩展 ioctl（能力查询、脏矩形批量提交、双缓冲防撕裂翻页、硬件光标设置与移动、动态分辨率事件轮询）；
- 在 `user/wm` 中接入硬件光标平面（检测到 `FB_CAP_HW_CURSOR` 时鼠标移动零底图重绘、零 `GFX_PRESENT_RECTS`），线性 `/dev/fb`（`bochs-display`、RPi 5 VideoCore Mailbox、x86 UEFI GOP、无头 `wm-viewer`）自动降级至软件光标，物理机零回归且既有 GUI-6B/6D Golden PPM 哈希 100% 一致；
- 严守架构边界：仅覆盖 2D 呈现加速，不引入 `virtio-gpu-gl-pci`（Virgl3D/Venus）或 3D 着色器栈。
- **aarch64 DMA 缓存一致性边界**：与既有 `virtio_gpu_pci.c`（`FB_CACHE_POLICY_WRITEBACK`）一致，`arch_wmb()`（`dmb st`）保证访存顺序，依赖 QEMU `virt` PCIe 的硬件 DMA 一致性（`dma-coherent`）；物理 RPi 5 走 `vc_mbox_fb.c`，不受影响。

---

## 2. VirtIO-GPU 1.2 线协议扩展（`kernel/include/driver/virtio_gpu.h`）

在保留所有既有 2D 控制命令与 `_Static_assert` 布局不变的前提下，补齐 VirtIO 1.2 §5.7.4 与 §5.7.6.10 定义的事件与光标命令：

- **配置空间事件位**：
  - `VIRTIO_GPU_EVENT_DISPLAY = (1u << 0)`
- **光标命令码**（加入 `enum virtio_gpu_ctrl_type`）：
  - `VIRTIO_GPU_CMD_UPDATE_CURSOR = 0x0300`
  - `VIRTIO_GPU_CMD_MOVE_CURSOR   = 0x0301`
- **光标资源常量**：
  - `VIRTIO_GPU_CURSOR_WIDTH  = 64u`
  - `VIRTIO_GPU_CURSOR_HEIGHT = 64u`
  - `VIRTIO_GPU_CURSOR_BYTES  = 16384u`（`64 * 64 * 4`，4 个 4 KiB 页）
- **线协议结构体与静态断言**：
  ```c
  struct __attribute__((packed)) virtio_gpu_cursor_pos {
      uint32_t scanout_id;
      uint32_t x;
      uint32_t y;
      uint32_t padding;
  };
  _Static_assert(sizeof(struct virtio_gpu_cursor_pos) == 16, "cursor_pos size");

  struct __attribute__((packed)) virtio_gpu_update_cursor {
      struct virtio_gpu_ctrl_hdr hdr;
      struct virtio_gpu_cursor_pos pos;
      uint32_t resource_id;
      uint32_t hot_x;
      uint32_t hot_y;
      uint32_t padding;
  };
  _Static_assert(sizeof(struct virtio_gpu_update_cursor) == 56, "update_cursor size");
  ```

---

## 3. 显示后端契约扩展（`fb_backend.h` / `fb_state.h`）

### 3.1 能力标志位（`fb_backend_caps.flags`）

```c
#define FB_BACKEND_FLAG_DYNAMIC_REMAP (1U << 0)
#define FB_BACKEND_FLAG_BATCH_FLUSH   (1U << 1)
#define FB_BACKEND_FLAG_PAGEFLIP      (1U << 2)
#define FB_BACKEND_FLAG_HW_CURSOR     (1U << 3)
#define FB_BACKEND_FLAG_DISPLAY_EVENT (1U << 4)
```

### 3.2 `struct fb_backend_ops` 新增可选钩子

所有新增钩子均为可选（`NULL` 表示不支持），既有驱动（`bga.c`、`vc_mbox_fb.c`、UEFI GOP）无需修改即可保持 100% 兼容：

```c
/* 批量刷新脏矩形（无 display_state_lock 调用；y_off 指定目标页的像素行偏移）。 */
int (*flush_rects)(void *ctx, uint32_t y_off,
                   const struct fb_rect *rects, uint32_t count);

/* 原子双缓冲翻页呈现：将 rects 传输至 y_off 对应后缓冲页，切换 scanout，再 flush。 */
int (*present_page)(void *ctx, uint16_t y_off,
                    const struct fb_rect *rects, uint32_t count);

/* 设置或隐藏硬件光标图像（width==0 && height==0 表示隐藏）。 */
int (*cursor_set_image)(void *ctx, uint32_t width, uint32_t height,
                        uint32_t hot_x, uint32_t hot_y,
                        const uint32_t *argb_pixels);

/* 移动硬件光标或切换可见性。 */
int (*cursor_move)(void *ctx, int32_t x, int32_t y, bool visible);

/* 检查并消费宿主动态分辨率事件（非阻塞，无变化时 changed=0 返回 0）。 */
int (*poll_display_event)(void *ctx, struct fb_display_event *out);
```

`s_vgpu_fb_ops` 注册以下全部钩子：`filter_modes`、`apply_mode`、`post_commit`、`can_pageflip`（`vgpu_can_pageflip`）、`flush_rect`、`flush_rects`、`present_page`、`cursor_set_image`、`cursor_move`、`poll_display_event`。

### 3.3 协调器安全封装（`kernel/driver/fb_state.c`）

**全局锁序**：保持既有协调器锁序 `display_mutex -> Pos.lock -> display_state_lock`；后端驱动互斥锁 `cmd_mutex` 仅在释放全部自旋锁之后获取，严禁在持有 `display_state_lock` 或 `Pos.lock` 时调用任何后端 I/O 回调。

协调器在 `display_state_lock` 下快照 `(ops, ctx, caps)` 后释放自旋锁，再调用后端回调：
- `int fb_backend_get_caps(struct fb_caps *out)`（未注册后端或线性驱动时返回 `flags=0, page_count=1`；支持 `can_pageflip(height)` 时置 `FB_CAP_PAGEFLIP` 与 `page_count=2`）
- `int fb_backend_flush_rects(uint32_t y_off, const struct fb_rect *rects, uint32_t count)`（无 `flush_rects` 时回退逐矩形调用 `flush_rect`，均无则 no-op 返回 0）
- `int fb_backend_present_page(uint16_t y_off, const struct fb_rect *rects, uint32_t count)`（无 `present_page` 时回退 `set_scanout_y_offset(y_off)`）
- `int fb_backend_cursor_set_image(uint32_t w, uint32_t h, uint32_t hot_x, uint32_t hot_y, const uint32_t *pixels)`（无钩子返回 `-ENOTSUP`）
- `int fb_backend_cursor_move(int32_t x, int32_t y, bool visible)`（无钩子返回 `-ENOTSUP`）
- `int fb_backend_poll_display_event(struct fb_display_event *out)`（无钩子输出 `changed=0` 返回 0）
- `int fb_owner_check(const void *cookie, uint64_t expected_mode)`（校验调用方是否为当前显示所有者且 `mode_seq` 未过期：未初始化 `-EAGAIN`、后端故障 `-EIO`、非所有者 `-EACCES`、代次过期 `-ESTALE`）

在 `kernel/driver/gfx.c` 中为上述新增函数提供 `__attribute__((weak))` 默认桩，确保未链接 `fb_state.c` 的独立 `test_gfx_*` 宿主测试继续零改动通过。

---

## 4. 统一 UAPI 扩展（`uapi/fb.h` & `uapi/gfx.h`）

### 4.1 `/dev/fb` 扩展（`kernel/include/uapi/fb.h`）

所有结构体严格 4/8 字节自然对齐，无隐式填充，保留既有 ABI 静态断言不变并追加新静态断言：

```c
#define FB_CAP_BATCH_FLUSH    (1u << 0)
#define FB_CAP_PAGEFLIP       (1u << 1)
#define FB_CAP_HW_CURSOR      (1u << 2)
#define FB_CAP_DISPLAY_EVENT  (1u << 3)

#define FB_FLUSH_RECTS_MAX    64u
#define FB_CURSOR_MAX_SIZE    64u

struct fb_rect {
    uint32_t x, y, w, h;
}; /* 16 bytes */

struct fb_caps {
    uint32_t flags;
    uint32_t max_cursor_w;
    uint32_t max_cursor_h;
    uint32_t max_flush_rects;
    uint32_t page_count;
    uint32_t reserved;
}; /* 24 bytes */

struct fb_flush_rects_req {
    uint64_t rects;     /* user ptr to struct fb_rect[count] */
    uint32_t count;     /* 1..FB_FLUSH_RECTS_MAX */
    uint32_t y_offset;  /* pixel row offset (0 or active height) */
}; /* 16 bytes */

struct fb_flip_req {
    uint32_t page_index; /* 0 or 1 */
    uint32_t flags;      /* must be 0 */
    uint64_t rects;      /* optional user ptr to struct fb_rect[rect_count] */
    uint32_t rect_count; /* 0 = full page, or 1..FB_FLUSH_RECTS_MAX */
    uint32_t reserved;   /* must be 0 */
}; /* 24 bytes */

struct fb_cursor_image_req {
    uint32_t width;      /* 0 = hide, else 1..FB_CURSOR_MAX_SIZE */
    uint32_t height;     /* 0 = hide, else 1..FB_CURSOR_MAX_SIZE */
    uint32_t hot_x;      /* < width when visible; 0 when hidden */
    uint32_t hot_y;      /* < height when visible; 0 when hidden */
    uint64_t pixels;     /* user ptr to ARGB8888 (width*height*4 bytes) */
    uint32_t flags;      /* must be 0 */
    uint32_t reserved;   /* must be 0 */
}; /* 32 bytes */

struct fb_cursor_move_req {
    int32_t  x;
    int32_t  y;
    uint32_t visible;    /* 0 or 1 */
    uint32_t reserved;   /* must be 0 */
}; /* 16 bytes */

struct fb_display_event {
    uint32_t changed;          /* 1 if host preferred mode changed since last poll */
    uint32_t preferred_width;
    uint32_t preferred_height;
    uint32_t reserved;
    uint64_t event_seq;        /* monotonic event counter */
}; /* 24 bytes */

#define FBIOGET_CAPS          0x00004606
#define FBIOFLUSH_RECTS       0x00004607
#define FBIOFLIP              0x00004608
#define FBIOSET_CURSOR_IMAGE  0x00004609
#define FBIOMOVE_CURSOR       0x0000460A
#define FBIOPOLL_DISPLAY_EVT  0x0000460B

_Static_assert(sizeof(struct fb_rect) == 16, "fb_rect ABI");
_Static_assert(sizeof(struct fb_caps) == 24, "fb_caps ABI");
_Static_assert(sizeof(struct fb_flush_rects_req) == 16, "fb_flush_rects_req ABI");
_Static_assert(offsetof(struct fb_flush_rects_req, count) == 8, "fb_flush_rects_req count offset");
_Static_assert(sizeof(struct fb_flip_req) == 24, "fb_flip_req ABI");
_Static_assert(offsetof(struct fb_flip_req, rects) == 8, "fb_flip_req rects offset");
_Static_assert(sizeof(struct fb_cursor_image_req) == 32, "fb_cursor_image_req ABI");
_Static_assert(offsetof(struct fb_cursor_image_req, pixels) == 16, "fb_cursor_image_req pixels offset");
_Static_assert(sizeof(struct fb_cursor_move_req) == 16, "fb_cursor_move_req ABI");
_Static_assert(sizeof(struct fb_display_event) == 24, "fb_display_event ABI");
_Static_assert(offsetof(struct fb_display_event, event_seq) == 16, "fb_display_event event_seq offset");
```

**输入校验与权限边界**：
- 只读查询（`FBIOGET_CAPS`、`FBIOPOLL_DISPLAY_EVT`）允许任意 `/dev/fb` 持有者调用；
- 变更操作（`FBIOFLUSH_RECTS`、`FBIOFLIP`、`FBIOSET_CURSOR_IMAGE`、`FBIOMOVE_CURSOR`）在 `fb_is_compositor_active()` 为真时返回 `-EACCES`；
- 所有用户态指针必须在释放全部内核锁后经 `syscall_check_user_range` + `copy_from_user_ft`/`copy_to_user_ft` 拷贝，任意 `reserved`/`flags` 非零返回 `-EINVAL`；
- `fb_flush_rects_req`：`count == 0 || count > FB_FLUSH_RECTS_MAX` 返回 `-EINVAL`；`rects == 0` 返回 `-EFAULT`；逐矩形校验 `w > 0 && h > 0 && x <= fb_w && w <= fb_w - x && y <= fb_h && h <= fb_h - y`；
- `fb_flip_req`：`page_index > 1 || flags != 0 || reserved != 0 || rect_count > FB_FLUSH_RECTS_MAX` 返回 `-EINVAL`；后端 `page_count < 2` 返回 `-ENOTSUP`；`rect_count > 0 && rects == 0` 返回 `-EFAULT`；
- `fb_cursor_image_req`：`flags != 0 || reserved != 0` 返回 `-EINVAL`；拒绝混合尺寸（`(width == 0) != (height == 0)` 返回 `-EINVAL`）；隐藏时（`width == 0 && height == 0`）忽略 `pixels`/`hot_x`/`hot_y`（`hot_x == 0 && hot_y == 0` 推荐但不强制阻塞，或统一要求 `hot_x == 0 && hot_y == 0` — **规范要求隐藏时 `hot_x == 0 && hot_y == 0`，否则 `-EINVAL`**）；显示时要求 `width <= FB_CURSOR_MAX_SIZE && height <= FB_CURSOR_MAX_SIZE && hot_x < width && hot_y < height` 且 `pixels != 0`（为 0 返回 `-EFAULT`）；
- `fb_cursor_move_req`：`visible > 1 || reserved != 0` 返回 `-EINVAL`。

### 4.2 `/dev/gfx0` 扩展（`kernel/include/uapi/gfx.h`）

`<uapi/gfx.h>` 包含 `<uapi/fb.h>`（`kernel/Makefile` 的 `install-headers` 已将整个 `kernel/include/` 同步至 sysroot），复用意图一致的 `struct fb_caps` / `struct fb_cursor_image_req` / `struct fb_cursor_move_req` / `struct fb_display_event`，新增 4 个 ioctl：

- `GFX_GET_DISPLAY_CAPS  0x470F`（输出 `struct fb_caps`）
- `GFX_CURSOR_SET_IMAGE  0x4710`（输入 `struct fb_cursor_image_req`；校验视图已配置 `-EINVAL`、当前为显示所有者 `-EACCES`、`mode_seq` 未过期 `-ESTALE`；无硬件光标返回 `-ENOTSUP`）
- `GFX_CURSOR_MOVE       0x4711`（输入 `struct fb_cursor_move_req`；同样校验视图已配置 `-EINVAL`、当前为显示所有者 `-EACCES`、`mode_seq` 未过期 `-ESTALE`；无硬件光标返回 `-ENOTSUP`）
- `GFX_POLL_DISPLAY_EVT  0x4712`（输出 `struct fb_display_event`）

**生命周期清理**：`gfx_view_t` 新增 `bool hw_cursor_used`。仅当 `v->hw_cursor_used == true` 且在释放/关闭时刻该视图仍为当前显示所有者（`fb_owner_check(v, 0) == 0`）时，在释放全部自旋锁之后、解除所有权之前调用 `fb_backend_cursor_set_image(0, 0, 0, 0, NULL)` 隐藏硬件光标并清零 `v->hw_cursor_used`，保证非所有者关闭句柄绝不影响当前合成器的光标。

---

## 5. `virtio_gpu_pci.c` 核心设计（双架构共用）

### 5.1 并发与锁序

- 统一使用 `inst->cmd_mutex` 串行化全部 VirtIO-GPU 设备状态与队列提交（`controlq` 与 `cursorq` 共用 `cmd_mutex`，消除双锁死锁风险并原子保护 `active`、`pending`、`cursor_res_id`、`cursor_visible`、`cursor_x/y`、`quarantined`）。
- 修复既有 `vgpu_cmd_get_display_info()` 的锁外读取竞争：通过 `vgpu_submit_cmd_locked()` 的 `resp_out` 参数在持有 `cmd_mutex` 期间将 `struct virtio_gpu_resp_display_info` 拷贝至调用方栈缓冲后再解锁。
- 修复 `vgpu_post_commit()` 的无锁字段读取：在 `cmd_mutex` 下快照 `active.width`/`active.height` 与 `active.res_ids[0]` 后再执行初始整屏刷新。

### 5.2 双缓冲资源管理与原子翻页

- `struct virtio_gpu_resource` 扩展为：
  ```c
  struct virtio_gpu_resource {
      uint32_t res_ids[2];
      uint32_t page_count;   /* 1 (single) or 2 (double-buffered) */
      uint32_t front_page;   /* 0 or 1 */
      uint32_t width;
      uint32_t height;
      uint32_t stride;
      void    *va;
      uint64_t pa;
      uint64_t page_bytes;   /* width * height * 4 */
      uint64_t size_bytes;   /* page_bytes * page_count */
      struct Page *page;
      uint32_t nr_blocks;
  };
  ```
- **创建逻辑 `vgpu_create_resource()`**：
  - 优先尝试为双缓冲分配 `2 * page_bytes`（`blocks = ceil(2 * page_bytes / PAGE_2M_SIZE) <= VGPU_MAX_BLOCKS`）；若超出上限或 `alloc_pages` 返回 `NULL`，降级为单缓冲 `page_count = 1`。
  - 封装 `vgpu_attach_backing_range(inst, res_id, base_pa, len_bytes)`：从任意物理起始地址 `base_pa`（不假设 2 MiB 对齐，例如 `1024×768×4 = 3 MiB` 时 `out->pa + page_bytes` 仅 4 KiB/1 MiB 对齐）按 `<= PAGE_2M_SIZE` 分片调用 `pci_dma_translate()` 并合并相邻 DMA 段。
  - 双缓冲时依次为 `res_ids[0]`（`pa`, `page_bytes`）与 `res_ids[1]`（`pa + page_bytes`, `page_bytes`）创建 2D 资源并绑定后备内存；任一步失败均回滚已创建资源并释放内存。
- **`vgpu_can_pageflip(ctx, height)`**：在 `cmd_mutex` 下检查 `!inst->quarantined && inst->active.page_count == 2u && inst->active.height == height && inst->active.res_ids[0] != 0u && inst->active.res_ids[1] != 0u`。
- **原子翻页 `vgpu_present_page(ctx, y_off, rects, count)`**：
  1. 获取 `cmd_mutex`，校验 `!quarantined && active.page_count == 2u` 且 `y_off == 0 || y_off == cur_h`；计算 `target_page = (y_off == 0) ? 0u : 1u` 与 `res_id = active.res_ids[target_page]`；
  2. 执行 `arch_wmb()`；
  3. 对 `rects[0..count-1]`（若 `count == 0` 则整帧 `(0, 0, cur_w, cur_h)`）逐矩形裁剪至 `[0, cur_w) × [0, cur_h)`，使用**资源局部偏移** `offset = (uint64_t)ry * cur_stride + (uint64_t)rx * 4ULL`（不加 `y_off * cur_stride`）提交 `TRANSFER_TO_HOST_2D(res_id, r, offset)`；
  4. 提交 `SET_SCANOUT(scanout_id=0, resource_id=res_id, r={0, 0, cur_w, cur_h})` 原子切换显示扫描页；
  5. 对同一批裁剪矩形提交 `RESOURCE_FLUSH(res_id, r)`；
  6. 全部成功后更新 `active.front_page = target_page` 并释放 `cmd_mutex`。
- **批量脏区刷新 `vgpu_flush_rects(ctx, y_off, rects, count)`**：
  - 在 `cmd_mutex` 下按 `y_off` 选择目标资源（`page_count == 2 && y_off == cur_h` 选 `res_ids[1]`，否则选 `res_ids[active.front_page]`）；
  - 逐有效裁剪矩形使用资源局部 `offset` 提交 `TRANSFER_TO_HOST_2D` + `RESOURCE_FLUSH`。
- **与 `kernel/driver/gfx.c` 的协同**：
  - 在 `GFX_PRESENT_RECTS` 的 `use_pageflip` 分支中：写入后缓冲页后，用 `upload_rects` 调用 `fb_backend_present_page((uint16_t)back_y_off, ...)`；无论成功或失败（失败时设 `v->pf_need_full_sync = true; rc = -EIO;`），**均跳过末尾的 `fb_backend_flush_rect()`**，避免向错误页面刷新包围盒；
  - 在非 `use_pageflip` 分支中：若 `rc == 0` 且 `completed > 0`，直接用 `krects[0..completed-1]` 调用 `fb_backend_flush_rects(0, ...)`，取代原有的外接包围盒单次 `fb_backend_flush_rect()`。

### 5.3 硬件光标平面（`cursorq` = Virtqueue 1）

- 通用化 `vgpu_setup_queue(inst, qidx, &vq)`，在 `probe` 时初始化 `controlq (0)`，随后尝试初始化 `cursorq (1)`。若 `cursorq` 不可用（`max_size < VGPU_VQ_MIN_SIZE` 或分配失败），设 `has_cursor = false` 并跳过 `FB_BACKEND_FLAG_HW_CURSOR`，不阻断 `probe`。
- 为硬件光标分配 4 个 4 KiB 页（`cursor_pages_va[4]` / `cursor_pages_pa[4]`，共 16 KiB）及 1 个 4 KiB `cursor_cmd` DMA 页；在 `probe` 阶段创建 `64×64` `VIRTIO_GPU_FORMAT_B8G8R8A8_UNORM` 2D 资源 `cursor_res_id` 并通过 4 条 `virtio_gpu_mem_entry` 绑定后备内存。
- `vgpu_submit_cursor_cmd_locked(inst, cmd)`（调用方持有 `cmd_mutex`）：
  - 单描述符链：`desc[0] = { addr=cursor_cmd_dma, len=sizeof(struct virtio_gpu_update_cursor), flags=0, next=0 }`（无响应描述符，符合 VirtIO 1.2 §5.7.6.10）；
  - 写入 `avail->ring`、`arch_wmb()`、更新 `avail->idx`、`arch_wmb()`、`virtio_pci_modern_queue_notify(..., VIRTIO_GPU_VQ_CURSOR, cursorq.notify_off)`；
  - 轮询 `cursorq.used->idx` 至多 `VGPU_CMD_TIMEOUT_US`；超时后设 `inst->quarantined = true` 并调用 `device_quarantine(&inst->pdev->dev, inst)` 返回 `-ETIMEDOUT`；完成后读 ISR。
- `vgpu_cursor_set_image(ctx, w, h, hot_x, hot_y, argb_pixels)`（持 `cmd_mutex`）：
  - 若 `!has_cursor || cursor_res_id == 0` 返回 `-ENOTSUP`；
  - 隐藏（`w == 0 && h == 0`）：提交 `UPDATE_CURSOR(resource_id=0)`，置 `cursor_visible = false`；
  - 显示：清零 4 页光标缓冲，按行写入 `w × h` ARGB8888 像素至 64×64 左上角，`arch_wmb()`，**先在 `controlq` 同步完成 `TRANSFER_TO_HOST_2D(cursor_res_id, 0, 0, 64, 64)`（等待 `controlq.used->idx` 返回）**，再在 `cursorq` 提交 `UPDATE_CURSOR(resource_id=cursor_res_id, hot_x, hot_y, cursor_x, cursor_y)`，置 `cursor_visible = true`、`cursor_image_ready = true`。
- `vgpu_cursor_move(ctx, x, y, visible)`（持 `cmd_mutex`）：
  - 若 `!has_cursor || cursor_res_id == 0` 返回 `-ENOTSUP`；
  - 将负坐标夹紧至 `0`，更新 `cursor_x/cursor_y`；
  - 若 `visible && !cursor_image_ready`（尚未上传任何光标图像），仅记录坐标返回 `0`（不显示未初始化纹理）；
  - 若 `visible != cursor_visible`，提交 `UPDATE_CURSOR`（切换 `resource_id` 为 `cursor_res_id` 或 `0`）；否则在 `visible == true` 时提交轻量 `MOVE_CURSOR`（`visible == false` 且持续隐藏时为 no-op 返回 `0`）。
- 隔离与释放：`remove()` 在 `!quarantined` 且 `reset` 成功后释放 `cursorq`、`cursor_cmd` DMA 页及 4 个 4 KiB 光标页；`quarantined` 时保留全部 DMA 页不归还 PMM。

### 5.4 动态分辨率通知（`VIRTIO_GPU_EVENT_DISPLAY`）

- `vgpu_poll_display_event(ctx, out)`（持 `cmd_mutex`）：
  - 读取 `VIRTIO_GPU_CFG_EVENTS_READ`；
  - 若 `(events & VIRTIO_GPU_EVENT_DISPLAY) != 0`：写回 `VIRTIO_GPU_CFG_EVENTS_CLEAR`，调用 `vgpu_cmd_get_display_info_locked()` 读取最新 `pmodes[0]`，更新 `preferred_w`/`preferred_h` 并递增 `display_event_seq`，输出 `changed = 1`；
  - 否则输出 `changed = 0` 及当前缓存的 `preferred_w`/`preferred_h`/`display_event_seq`。

---

## 6. 用户态接入（`libgfx` + `user/wm`）与 aarch64 切换

### 6.1 `libgfx` 公共接口（`libgfx/gfx.h` & `libgfx/gfx.c`）

新增 4 个轻量封装，保持与既有 `gfx_present_*` 一致的 errno 透传契约：
- `int gfx_get_display_caps(gfx_handle_t *h, struct fb_caps *out);`
- `int gfx_cursor_set_image(gfx_handle_t *h, uint32_t w, uint32_t h_, uint32_t hot_x, uint32_t hot_y, const uint32_t *argb_pixels);`
- `int gfx_cursor_move(gfx_handle_t *h, int32_t x, int32_t y, bool visible);`
- `int gfx_poll_display_event(gfx_handle_t *h, struct fb_display_event *out);`

### 6.2 `user/wm` 硬件光标与自动降级

- `wm_render_state_t` 增加硬件光标状态字段（`hw_cursor_active`、`hw_cursor_scale_pct`、`hw_cursor_x`、`hw_cursor_y`、`hw_cursor_pos_valid`）。
- 在 `wm_main.c` 获取合成器租约后调用 `wm_render_enable_hw_cursor(gfx, &rs, srv.scene.scale_pct)`：查询 `gfx_get_display_caps()`，仅当 `(caps.flags & FB_CAP_HW_CURSOR) != 0` 且首次 `gfx_cursor_set_image()` 成功时启用 `rs.hw_cursor_active = true`；否则保持 `false`（自动软件降级）。
- **主循环 `wm_main.c:874-888`**：
  - 当 `rs.hw_cursor_active == true` 时：
    - 先调用 `wm_render_sync_hw_cursor(gfx, &srv, &rs)` 处理缩放变化（重传光标位图）及指针坐标变化（仅发送 `gfx_cursor_move(gfx, ptr_x, ptr_y, true)`）；
    - **`cursor_dirty` 恒为 `false`**，从 `frame_dirty` 中完全剔除光标移动，使得 `srv.scene.damage_count == 0u` 时完全跳过 `wm_render_frame()` 与 `gfx_present_rects()`；
  - 当 `rs.hw_cursor_active == false` 时：保持原有 `cursor_dirty` 与软件光标绘制路径 100% 不变，确保无头 `tools/wm-viewer` 与线性 `/dev/fb` 的 PPM 输出逐像素一致。

### 6.3 aarch64 `virtio-gpu-pci` 独立切换

- `kernel/arch/aarch64/bus/pci.c` 已预映射 `0x1AF4:0x1040..0x107F`（覆盖 `0x1050`），`kernel/Makefile` 已将 `virtio_gpu_pci.c` 编入双架构共享内核。
- 在 `mk/components/run.mk` 中校验 `AARCH64_QEMU_DISPLAY` 允许 `bochs-display` 与 `virtio-gpu-pci`，并更新帮助文档说明 `AARCH64_QEMU_DISPLAY=virtio-gpu-pci` 切换方式。
- 新增双架构 QEMU E2E 测试脚本 `qemutests/virtio_gpu_e2e.py`，分别在 `x86_64`（`-vga virtio`）与 `aarch64`（`-device virtio-gpu-pci`）上启动真实内核并验证：`virtio-gpu-pci` 探测绑定（含 `pages=2`、`cursorq`）、`FBIOGET_CAPS`、脏区批量提交、双缓冲翻页与硬件光标 ioctl。

---

## 7. 验证与工程门禁

1. `python3 scripts/audit_libc_api.py --audit`
2. `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog check-scenarios`
3. 宿主单元测试：
   - 扩展 `test_virtio_gpu_pci` 覆盖：光标线协议布局、双缓冲资源分配（含非 2 MiB 对齐 `res_ids[1]`）与 OOM 单缓冲降级、批量 `flush_rects` 与原子 `present_page`（验证 `TRANSFER_TO_HOST_2D -> SET_SCANOUT -> RESOURCE_FLUSH` 顺序与资源局部 offset）、`cursorq` `UPDATE_CURSOR`/`MOVE_CURSOR`/隐藏/未上传前移动/超时隔离、`VIRTIO_GPU_EVENT_DISPLAY` 轮询；
   - 扩展 `test_fb_resolution_ioctl` / `test_gfx_device` / `test_wm_suite` 覆盖新 ioctl 校验、合成器隔离、以及 WM 硬件光标启用时零脏区提交与自动软件降级；
   - 全量 `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host HOST_TEST_JOBS=4` 通过。
4. 双架构构建与审计：
   - `x86_64-clang`：`lib`、`kernel.bin`、`validate-uefi`、`user`；
   - `aarch64-clang`：`qemu-virt` / `rpi5` / `dragon-q8b` 三平台 `aarch64-uefi-kernel` 与 `BOOTAA64.EFI`，以及 `lib`、`user` + `python3 tools/tests/audit_user_pie.py --machine aarch64`。
5. 既有 GUI-6B/6D 无头 PPM Golden 回归 100% 哈希一致。
6. 双架构（`x86_64` + `aarch64`）无头 QEMU E2E 验证 `virtio-gpu-pci` 探测、脏区提交、双缓冲翻页与硬件光标。
