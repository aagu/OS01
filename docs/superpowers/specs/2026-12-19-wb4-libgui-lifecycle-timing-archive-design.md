# WB-4：`libgui` 资源生命周期、帧时序与归档审计收口设计规格

> **日期**：2026-12-19
> **路线图编号**：主线 B `WB-4`（同步收口原 P3 GUI「帧耗时与呈现能力」「内存池与资源生命周期」「构建与版本维护」遗留项）
> **适用架构**：`x86_64-clang`、`aarch64-clang`（双架构一致）

---

## 1. 背景与目标

`WB-2` 闭环后，OS01 原生极简图形工作台已具备 `user/wm` + `libwm` + `libgui` + `terminal` + `dte` + `tcc` + `monitor` 的完整双架构工作流，但 `docs/roadmap.md` 与 `docs/gui/gui.md` 中仍残留三处工程与验证债：

1. **统一帧耗时统计缺失**：现有计时均为零散诊断点（内核 `gfx_present_stats`、`GFX_TEST_PRESENT_AB`、`terminal` `[term-present]`、Tetris `elapsed_ns`），`libgui` 自身没有跨分辨率的帧耗时分布与阶段拆解统计。
2. **资源生命周期管理与极限回归缺失**：`.gfont` 外部字体已具备引用计数与 LRU 缓存，原生内存池也已改为每平台 1 MiB 匿名 `mmap`，但缺少显式引用计数的 `surface` / `layer` 资源对象与预算记账，也缺少反复创建/销毁、低内存注入和内存池耗尽的自动化回归门禁。
3. **归档构建一致性缺口**：`libc/Makefile` 中 `libk.a` 直接 `ar rcs` 不删包（删源码后旧 `.o` 成员残留），`libm.a` / `libgfx.a` / `libwm.a` 缺少对象清单 stamp 驱动的缩容重建，且仓库没有任何构建审计目标断言「归档成员 == 当前对象清单」。

`WB-4` 一次性收口上述三项，坚持 `docs/roadmap.md` 的范围守门原则：纯 C11、零浮点、零第三方大依赖、全自动化 hosttest 与静态构建门禁。

### 明确不做（Non-Goals）
- 不引入 PNG / JPEG / FreeType / ThorVG 等第三方图片或矢量解码库（`docs/gui/gui.md` 明确列为独立可选能力）。
- 不实现内核 vsync、page-flip 或 GPU 硬件加速后端。
- 不改变现有 `gui_widget_t` 值句柄契约、主题令牌表或 `wm_proto` v1 线协议。
- 不在本任务中迁移 `lseek` 头文件声明（属 `libc` POSIX 头清理项，不在 `WB-4` 验收范围）。

---

## 2. 子系统一：统一帧耗时统计（`gui_timing`）

### 2.1 公共接口（`libgui/include/gui/gui_timing.h`）

新增公共头 `libgui/include/gui/gui_timing.h`（带 `extern "C"` 保护，确保 C11 与 C++17 消费端均可零警告编译），由 `libgui/include/gui/gui.h` 自动聚合，经 `libgui/Makefile` 安装至 `$(STAGING_DIR)/gui/usr/include/gui/gui_timing.h`，并同步更新 `qemutests/gui_build_audit.py` 中的三处公共头清单：
- `GUI_PUBLIC_HEADERS`（line 34）
- `required_files`（lines 1961–1975）
- `GUI_STAGED_FILES`（lines 2422–2436）

```c
#define GUI_TIMING_WINDOW_CAPACITY 128u

typedef struct {
    uint64_t frame_seq;       /* 当前分辨率下 1-based 单调帧序号 */
    uint32_t width;           /* 本帧视口宽 */
    uint32_t height;          /* 本帧视口高 */
    uint64_t layout_ns;       /* 布局更新耗时（ns） */
    uint64_t draw_ns;         /* 控件树/图层/光标软件光栅化耗时（ns） */
    uint64_t blit_ns;         /* 条带 gfx_sprite_blit 或 WM SHM 拷贝耗时（ns） */
    uint64_t present_ns;      /* gfx_present* / wm_surface_commit 提交耗时（ns） */
    uint64_t total_ns;        /* 帧内渲染+上传+提交总耗时（ns） */
    uint64_t upload_bytes;    /* 本帧上传/拷贝像素字节数 */
    uint32_t dirty_rects;     /* 本帧渲染/提交脏矩形数（全屏重绘为 1） */
    uint8_t  full_frame;      /* 1 = 全屏重绘/提交，0 = 局部脏矩形 */
    uint8_t  present_retried; /* 1 = 本步 present 返回 EAGAIN 进入重试 */
    uint8_t  reserved[2];
} gui_frame_sample_t;

typedef struct {
    uint32_t width;              /* 当前统计绑定的分辨率宽 */
    uint32_t height;             /* 当前统计绑定的分辨率高 */
    uint32_t resolution_changes; /* 平台创建以来发生的分辨率切换次数 */
    uint32_t window_samples;     /* 滑动窗口内有效样本数（0..GUI_TIMING_WINDOW_CAPACITY） */
    uint32_t window_capacity;    /* 固定为 GUI_TIMING_WINDOW_CAPACITY（128） */
    uint32_t reserved;
    uint64_t frames_total;       /* 当前分辨率下累计已记录帧数（自创建/重置/切换起） */
    uint64_t min_total_ns;       /* 当前分辨率历史最小 total_ns（无样本为 0） */
    uint64_t max_total_ns;       /* 当前分辨率历史最大 total_ns（无样本为 0） */
    uint64_t avg_total_ns;       /* 当前分辨率累计均值 sum_total_ns / frames_total */
    uint64_t p50_total_ns;       /* 滑动窗口内 total_ns P50（最近秩整数算法） */
    uint64_t p95_total_ns;       /* 滑动窗口内 total_ns P95 */
    uint64_t p99_total_ns;       /* 滑动窗口内 total_ns P99 */
    uint64_t avg_layout_ns;      /* 当前分辨率累计 layout 均值 */
    uint64_t avg_draw_ns;        /* 当前分辨率累计 draw 均值 */
    uint64_t avg_blit_ns;        /* 当前分辨率累计 blit 均值 */
    uint64_t avg_present_ns;     /* 当前分辨率累计 present 均值 */
    uint64_t total_upload_bytes; /* 当前分辨率累计上传字节数 */
    gui_frame_sample_t last;     /* 最近一帧原始样本（无样本则全零） */
} gui_timing_summary_t;

int gui_platform_get_frame_timing(const gui_platform_t *platform,
                                  gui_timing_summary_t *out);
int gui_platform_reset_frame_timing(gui_platform_t *platform);
```

### 2.2 计时语义与不变量

1. **零堆分配、纯整数运算**：
   - `gui_timing_state_t` 内嵌于 `struct gui_platform` 中（128 项环形数组 `samples_total_ns[128]` + 累计和 + `last` 样本，仅约 1.2 KiB），运行期零 `malloc`/`mmap`。
   - 百分位数在 `gui_platform_get_frame_timing()` 中对至多 128 个 `uint64_t` 在栈上做插入排序，采用确定性最近秩（nearest-rank）公式：
     `idx = (n * p + 99u) / 100u - 1u`（其中 `n >= 1`，`p ∈ {50, 95, 99}`，结果钳位至 `[0, n - 1]`）。
   - 累计和采用饱和加法（`u64_sat_add`），防止长时间运行溢出回绕。
2. **纳秒时钟与既有错误锁存兼容**：
   - `libgui/internal/gui_tick.h` / `libgui/src/tick.c` 新增 `int gui_tick_now_ns(uint64_t *out)`，与 `gui_tick_now_ms()` 共享同一个 `clock_gettime(CLOCK_MONOTONIC, &ts)` 与 `s_tick_error` 锁存机制，并在成功读取时同步更新 `s_last_tick = (uint32_t)(ns / 1000000ULL)`。
   - 耗时差值采用单调下界保护：`end >= start ? (end - start) : 0`。
   - `platform_step_body()` 入口由一次 `gui_tick_now_ns(&t_step_ns)` 同时派生 `t_before = t_step_ns / 1000000ULL`，不增加空转步进的系统调用次数，也不破坏 `test_gui_platform` 中 `g_gui_test_fail_clock_after_n = 1` 的既有契约。
3. **仅真实发生渲染或提交的帧计入样本**：
   - 静态无脏区且无 `pending_present` 的空闲 `gui_platform_step()` 不记录帧样本，避免空闲轮询把 `avg` / `p50` 稀释为 0。
   - `EAGAIN` 退避期内（`now < platform->retry_deadline_ms`）未实际发起渲染或 `present` 的步进同样**不计入帧样本**，避免轮询把 128 项滑动窗口填满 0ns 样本。
   - 屏幕模式（`GUI_MODE_ONSCREEN`）：`layout_ns` 统计 `gui_layout_update()`，`draw_ns` 统计条带光栅化 `render_region_into_surface()`，`blit_ns` 统计 `gfx_sprite_blit()`，`present_ns` 统计 `gfx_present()` / `gfx_present_rects()`，`upload_bytes` 统计实际提交给 `gfx_sprite_blit` 的像素字节数（若仅重试 present 且本步未重绘，则按待提交矩形或全屏像素字节计）。
   - 离屏模式（`GUI_MODE_OFFSCREEN`）：`layout_ns` + `draw_ns` 统计光栅化，`blit_ns = 0`，`present_ns = 0`，`upload_bytes` 统计本次渲染覆盖的像素字节数。
   - 窗口模式（`GUI_MODE_WINDOWED`）：`layout_ns` + `draw_ns` 统计光栅化到 `shadow_canvas`，`blit_ns` 统计 `wm_copy_rect()` 写入共享内存缓冲，`present_ns` 统计 `wm_surface_acquire_buffer` + `wm_surface_damage` + `wm_surface_commit`，`upload_bytes` 统计实际 `wm_copy_rect()` 拷贝的字节数。
   - `total_ns` 定义为本步中各阶段实际发生的测量总和：`layout_ns + draw_ns + blit_ns + present_ns`（确保 `total_ns` 恒满足 `>= layout_ns + draw_ns + blit_ns + present_ns`，消除外部回调或调度干扰造成的口径分裂）。
4. **跨分辨率统计隔离**：
   - `gui_platform_create()` 初始化 `timing.width = req_w`、`timing.height = req_h`、`resolution_changes = 0`。
   - 窗口模式 `wm_apply_pending_configure()` 导致 `width`/`height` 变化时，自动清空滑动窗口与累计统计，`resolution_changes++`，并更新 `timing.width`/`timing.height`，确保不同分辨率的帧耗时永不混算。
5. **错误契约**：
   - `gui_platform_get_frame_timing(platform, out)`：`out == NULL` 返回 `-1`（`errno = EINVAL`）；`platform == NULL` 清零 `*out` 并返回 `-1`（`errno = EINVAL`）。
   - `gui_platform_reset_frame_timing(platform)`：`platform == NULL` 返回 `-1`（`errno = EINVAL`）；成功清空窗口与累计值但保留当前 `width`/`height`/`resolution_changes`。

---

## 3. 子系统二：`surface` / `layer` 显式引用计数与资源生命周期

### 3.1 命名整理

当前 `libgui/internal/gui_render_private.h` 中的栈上光栅视图结构名为 `gui_surface_t`（全树仅内部 `gui_render_private.h` / `render.c` / `render_prim.c` 使用）。为将 `gui_surface_t` 留给公共引用计数表面对象，将内部光栅视图结构重命名为 `gui_raster_target_t`（零公共 ABI 与 hosttest 影响）。

### 3.2 公共接口（扩展 `libgui/include/gui/gui_resource.h`）

在 `libgui/include/gui/gui_resource.h` 中新增不透明句柄 `gui_surface_t`、`gui_layer_t` 及资源统计快照 `gui_resource_stats_t`：

```c
/* 平台级表面像素预算上限：16 MiB（防止恶意/失控分配耗尽 512 MiB 用户地址空间） */
#define GUI_SURFACE_BUDGET_BYTES (16u * 1024u * 1024u)
/* 表面单边最大尺寸（与平台视口上限一致） */
#define GUI_SURFACE_MAX_DIM      4096u
/* 单平台最大并发附着图层数 */
#define GUI_LAYER_MAX            32u
/* 小于等于此阈值的表面优先从平台原生内存池分配，更大表面走独立匿名 mmap */
#define GUI_SURFACE_POOL_THRESHOLD (64u * 1024u)

typedef struct gui_surface gui_surface_t;
typedef struct gui_layer   gui_layer_t;

/* ── Surface（引用计数像素缓冲） ─────────────────────────────────── */
gui_surface_t *gui_surface_create(gui_platform_t *platform,
                                  uint32_t width, uint32_t height,
                                  gui_pixel_format_t format);
gui_surface_t *gui_surface_ref(gui_surface_t *surface);
void           gui_surface_unref(gui_surface_t *surface);
uint32_t       gui_surface_refcount(const gui_surface_t *surface);
uint32_t       gui_surface_get_width(const gui_surface_t *surface);
uint32_t       gui_surface_get_height(const gui_surface_t *surface);
uint32_t       gui_surface_get_stride_px(const gui_surface_t *surface);
gui_pixel_format_t gui_surface_get_format(const gui_surface_t *surface);
uint32_t      *gui_surface_pixels(gui_surface_t *surface);

/* ── Layer（引用计数合成图层） ───────────────────────────────────── */
gui_layer_t   *gui_layer_create(gui_platform_t *platform,
                                int32_t x, int32_t y, int32_t z_order);
gui_layer_t   *gui_layer_ref(gui_layer_t *layer);
void           gui_layer_unref(gui_layer_t *layer);
uint32_t       gui_layer_refcount(const gui_layer_t *layer);
int            gui_layer_set_surface(gui_layer_t *layer, gui_surface_t *surface);
gui_surface_t *gui_layer_get_surface(const gui_layer_t *layer);
int            gui_layer_set_pos(gui_layer_t *layer, int32_t x, int32_t y);
int            gui_layer_set_z_order(gui_layer_t *layer, int32_t z_order);
int            gui_layer_set_opacity(gui_layer_t *layer, uint8_t opacity);
int            gui_layer_set_visible(gui_layer_t *layer, bool visible);
int            gui_layer_detach(gui_layer_t *layer);

/* ── 资源生命周期与内存预算快照 ──────────────────────────────────── */
typedef struct {
    uint32_t live_surfaces;
    uint32_t live_layers;
    uint32_t attached_layers;
    uint32_t reserved;
    uint64_t surface_bytes;          /* 当前存活表面总像素字节数（mmap + pool） */
    uint64_t surface_max_bytes;      /* 历史峰值表面字节数 */
    uint64_t surface_budget_bytes;   /* 预算上限（GUI_SURFACE_BUDGET_BYTES） */
    uint64_t surface_mmap_bytes;     /* 其中走匿名 mmap 的字节数 */
    uint64_t surface_pool_bytes;     /* 其中走原生内存池的字节数 */
} gui_resource_stats_t;

int gui_platform_get_resource_stats(const gui_platform_t *platform,
                                    gui_resource_stats_t *out);
```

### 3.3 生命周期、所有权与安全不变量

1. **显式引用计数与溢出保护**：
   - `gui_surface_create()` / `gui_layer_create()` 返回 `refcount == 1` 的句柄，所有权归调用方。
   - `*_ref()` 在 `NULL` 时设置 `errno = EINVAL` 返回 `NULL`；在 `refcount == UINT32_MAX` 时设置 `errno = EOVERFLOW` 返回 `NULL`（绝不回绕到 0）。
   - `*_unref(NULL)` 为安全 no-op；当 `refcount` 递减至 0 时，立即释放像素缓冲与对象本体。
2. **像素缓冲双层分配策略（对齐 `docs/gui/gui.md` 预算要求）**：
   - 仅支持 `GUI_PIXEL_FORMAT_XRGB8888` 和 `GUI_PIXEL_FORMAT_ARGB8888`（其余格式返回 `NULL`，`errno = EINVAL`）。
   - `width == 0 || height == 0 || width > GUI_SURFACE_MAX_DIM || height > GUI_SURFACE_MAX_DIM` 返回 `NULL`（`errno = EINVAL`）；乘法溢出返回 `EOVERFLOW`。
   - 先校验 `platform->res_surface_bytes + bytes <= GUI_SURFACE_BUDGET_BYTES`，超限直接拒绝并返回 `NULL`（`errno = ENOMEM`）。
   - 若 `bytes <= GUI_SURFACE_POOL_THRESHOLD`（64 KiB），先尝试从 `platform->pool` 分配：成功则标记 `backed_by_pool = true` 并计入 `surface_pool_bytes`；若池满则自动回退至页对齐匿名 `mmap`，标记 `backed_by_pool = false` 并**计入 `surface_mmap_bytes`**（不计入 `surface_pool_bytes`）。若 `bytes > GUI_SURFACE_POOL_THRESHOLD`，直接使用页对齐匿名 `mmap`（`backed_by_pool = false`，计入 `surface_mmap_bytes`）。
   - 表面像素在创建时清零，保证不泄露残留内存。
3. **平台销毁先于对象释放（Zero UAF 与单一释放契约）**：
   - `platform` 内部维护双向链表跟踪所有关联的活跃 `surface` 与已附着 `layer`（不额外持有引用计数，避免循环引用与忘记 detach 导致泄露）。
   - `gui_platform_destroy(platform)` 在销毁 `platform->pool` **之前**：
     - 对所有已附着 `layer` 执行解绑：`layer->platform = NULL`、`layer->attached = false`、摘链；调用方后续对已解绑 `layer` 的变更返回 `-1`（`errno = ESTALE`），最终 `gui_layer_unref()` 时释放 `layer` 并对其绑定的 `surface` 执行 `gui_surface_unref()`。
     - 对所有仍存活的 `surface`（`refcount > 0`）：
       - 若 `backed_by_pool == false`（本就由匿名 `mmap` 支撑），仅断开 `surface->platform = NULL` 并摘链；
       - 若 `backed_by_pool == true`，**固定仅使用页对齐匿名 `mmap`** 迁出其像素数据：分配 `mmap_size` 匿名映射、拷贝 `bytes` 像素、归还原池块，置 `backed_by_pool = false`、`platform = NULL` 并摘链；若迁出 `mmap` 失败，则归还原池块并置 `pixels = NULL`、`width = height = stride_px = 0`、`bytes = 0`、`mmap_size = 0`、`backed_by_pool = false`、`platform = NULL`（绝不留下指向已 `munmap` 池内存的悬空指针）。
     - 由此 `gui_surface_unref()` 在 `refcount` 归零时的释放路径严格唯一：`backed_by_pool == true`（必有 `platform != NULL`）走 `gui_pool_free()`；`backed_by_pool == false && pixels != NULL` 走 `munmap(pixels, mmap_size)`。对于正常按序先 `unref` 再 `destroy` 的路径，零额外拷贝，且严格维持 `mmap == munmap` 平衡。
4. **图层合成与脏区联动**：
   - `gui_layer_set_surface(layer, surf)`：若 `surf != layer->surface`，先 `gui_surface_ref(surf)`（失败直接返回 `-1`，保持旧 surface 不变），再更新指针并 `gui_surface_unref(old)`，并标记旧/新覆盖区域脏。
   - `gui_layer_set_pos` / `set_z_order` / `set_opacity` / `set_visible` / `detach` 变更时标记对应区域脏，触发下一次 `gui_platform_step()` 重绘。
   - `render_region_into_surface()` 中合成顺序：
     1. 填充背景色 `c->target`；
     2. 合成所有 `visible && surface != NULL && opacity > 0` 且 `z_order < 0` 的图层（按 `z_order` 升序，同 `z_order` 按创建序）；
     3. 渲染根控件树；
     4. 合成所有 `z_order >= 0` 的图层（按 `z_order` 升序，同 `z_order` 按创建序）；
     5. 叠加软件光标（非窗口模式）。
   - 支持 `XRGB8888`（按 `layer->opacity` 混合）与 `ARGB8888`（按 `pixel_alpha * layer->opacity / 255` 预乘混合，纯整数 `(a * opacity + 127u) / 255u`）。

---

## 4. 子系统三：静态库删源码防残留与归档成员一致性审计

### 4.1 修复静态库归档规则

逐一检查仓库内自研静态库归档规则：

| 归档 | 所在 Makefile | 现状问题 | 修复方案 |
|------|---------------|----------|----------|
| `libk.a` | `libc/Makefile` | 无 `OBJLIST_STAMP`，无 `rm -f $@` | 新增 `LIBK_OBJLIST_STAMP`（普通前置）+ `@rm -f $@` + `$(TARGET_AR) rcs $@ $(LIBK_ALL_OBJS)` |
| `libm.a` | `libc/Makefile` | 有 `rm -f $@`，缺 `OBJLIST_STAMP`（删源码且剩余 `.o` 较旧时不触发重建） | 新增 `LIBM_OBJLIST_STAMP`（普通前置）+ `@rm -f $@` + `$(TARGET_AR) rcs $@ $(LIBM_OBJS)` |
| `libc.a` | `libc/Makefile` | 已有 `LIBC_OBJLIST_STAMP` + `rm -f $@` | 保持并纳入统一审计 |
| `libgui.a` | `libgui/Makefile` | 已有 `LIBGUI_OBJLIST_STAMP` + `rm -f $@` | 保持并纳入统一审计 |
| `libgfx.a` | `libgfx/Makefile` | 无 `OBJLIST_STAMP`，无 `rm -f $@`，原用 `$^` | 新增 `LIBGFX_OBJLIST_STAMP` + `@rm -f $@` + `$(TARGET_AR) rcs $@ $(OBJS)` |
| `libwm.a` | `libwm/Makefile` | 无 `OBJLIST_STAMP`，无 `rm -f $@`，原用 `$^` | 新增 `LIBWM_OBJLIST_STAMP` + `@rm -f $@` + `$(TARGET_AR) rcs $@ $(OBJS)` |

注意：所有 `*_OBJLIST_STAMP` 配方使用 `printf '%s\n' $(OBJS) > $@.tmp && (cmp -s $@.tmp $@ || mv -f $@.tmp $@) && rm -f $@.tmp`，避免残留 `.tmp` 文件，且归档配方**显式传对象列表**而不使用 `$^`（防止将 stamp 文本打包进 `.a`）。

### 4.2 新增归档成员一致性审计工具与 Make 目标

1. **审计脚本**：`scripts/audit_archive_members.py`
   - 接受 `--ar <llvm-ar>` 以及重复的 `--check <archive_path>:<objlist_stamp_path>` 参数。
   - 对每一组 `(archive, stamp)`：
     - 调用 `llvm-ar t <archive>` 读取实际成员列表（过滤空行）；
     - 拒绝任何非 `.o` 成员（防止 `.stamp` 等杂文件被误打入 `.a`）；
     - 读取 `<stamp>` 中的对象路径列表，提取各自 basename 构成期望列表；
     - 使用**多重集（`collections.Counter`）严格相等断言**：`Counter(actual_members) == Counter(expected_basenames)`（兼容 `libc.a` 中已存在的合法跨子目录同名目标文件 `stdlib/exit.c` + `unistd/exit.c` → `exit.o`×2、`time/time.c` + `unistd/time.c` → `time.o`×2，同时能精准捕获重复注入或少编同名成员的计数偏差）；
     - 不一致时输出精确 `extra`（陈旧残留或多余计数成员）与 `missing`（缺失或不足计数成员）清单并以非零退出。
2. **Make 门禁目标**：`test-archive-audit`（定义于 `mk/components/test-static.mk`）
   - 独立目标**不加 `x86-qemu` 能力门禁**（仅需 `userland` 能力，确保 `PROFILE=x86_64-clang` 与 `PROFILE=aarch64-clang` 双架构均可直接运行）。
   - 前置自研库 staging stamps：`$(STAMPS_DIR)/libc-install.stamp`、`$(STAMPS_DIR)/libgfx-install.stamp`、`$(STAMPS_DIR)/libwm-install.stamp`、`$(STAMPS_DIR)/gui-install.stamp`（不依赖第三方联网下载如 `sqlite3-fetch.stamp`，保持完全离线可复现）。
   - 同时检查构建目录与 staging 中的 `libc.a`、`libk.a`、`libm.a`、`libgfx.a`、`libwm.a`、`libgui.a` 与对应 `objlist.stamp` 的成员多重集完全一致。
   - 接入 `test-static` 聚合目标（保证 CI 自动执行）。
3. **脚本单测与增量回归**：
   - 在 `qemutests/test_build_incremental.py` 中新增 `ArchiveMemberContractTests`：
     - 测试 `audit_archive_members.py` 正常通过（含合法重复 basename 计数匹配）、检测注入的伪造残留 `.o`（返回非零并报告 `extra`）、检测重复计数偏差（如多出一个合法同名 `.o` 报错）、检测非 `.o` 成员、检测缺失 `.o`（返回非零并报告 `missing`）；
     - 端到端验证 `libk.a` / `libc.a` / `libm.a` / `libgui.a` / `libgfx.a` / `libwm.a` 全部通过 `make PROFILE=x86_64-clang test-archive-audit`；
     - 验证向已构建的 `libk.a` 注入一个伪造旧成员后，一旦 `LIBK_OBJLIST_STAMP` 变化触发重建，`rm -f $@` 会彻底清除该陈旧成员。

---

## 5. 极限与生命周期回归测试设计

新增两个注册到 `mk/components/test-host.mk` 的 `host_case_group`（`test-gui-host`）及测试目录（`regen-test-catalog` / `check-test-catalog`）的宿主测试套：

### 5.1 `test_gui_timing`（`CASE=timing`）
- 扩展 `hosttests/mock/gui_test_runtime.{h,c}`：新增 `gui_test_set_now_ns(uint64_t ns)`、`gui_test_advance_now_ns(uint64_t ns)` 及 `g_gui_test_clock_auto_step_ns`（可选自动步进）与 `g_gui_test_present_blocking_ns`，与既有毫秒 API 完全向后兼容。
- 覆盖用例：
  1. NULL / 错误参数防御（`out` 清零、`EINVAL`）。
  2. 空闲步进与 `EAGAIN` 退避期内步进不污染帧统计（`frames_total == 0`）。
  3. 离屏模式 / 屏幕模式单帧 `layout_ns` / `draw_ns` / `blit_ns` / `present_ns` / `total_ns` / `upload_bytes` / `dirty_rects` 精确核验。
  4. 滑动窗口满容与回绕（连续 160 帧 > 128 容量），验证 `window_samples == 128`、`frames_total == 160`、`min`/`max`/`avg`/`p50`/`p95`/`p99` 与手工排序基准逐项相等。
  5. `gui_platform_reset_frame_timing()` 清零窗口与计数但保留分辨率。
  6. 窗口模式分辨率变更（`wm_apply_pending_configure` resize）自动重置统计并递增 `resolution_changes`。

### 5.2 `test_gui_lifecycle`（`CASE=lifecycle`）
- 覆盖用例：
  1. **平台反复创建/销毁（50 轮）**：验证每轮结束后 `g_gui_test_counts.mmap == g_gui_test_counts.munmap`、零泄露、次轮 `pool_used == 0`。
  2. **控件树反复创建/销毁（500 轮）**：混合创建 container / label / button / slider / textinput、写入长文本并销毁，验证最终 `stat_widgets_live == 0`、`pool_used == 0`、`pool_max_used` 稳定有界不随轮次单调增长。
  3. **`surface` / `layer` 引用计数与生命周期**：
     - 创建、`ref`/`unref` 计数变化、`refcount == UINT32_MAX` 溢出返回 `EOVERFLOW`；
     - `gui_layer_set_surface()` 切换表面时的引用计数增减顺序（先 ref 新再 unref 旧，同表面幂等）；
     - 池内分配、池满回退 `mmap` 时 `surface_mmap_bytes` 记账准确；
     - 超出 `GUI_SURFACE_BUDGET_BYTES`（16 MiB）和 `GUI_LAYER_MAX`（32）时明确失败返回 `ENOMEM` / `ENOSPC` 且不破坏已有资源；
     - 平台先于 `surface`/`layer` 销毁（分别覆盖 pool-backed 迁出 `mmap` 与原有 mmap-backed 表面，以及迁出 `mmap` 失败路径），验证无 UAF、`layer` 返回 `ESTALE`、延迟 `unref` 干净释放且 `mmap == munmap`；
     - 离屏模式图层合成像素级验证：`z_order < 0` 在控件下、`z_order >= 0` 在控件上、`opacity` 与 `ARGB8888` 混合、`visible = false` 隐藏。
  4. **低内存故障注入（`mmap` / `calloc` 失败）**：
     - 注入 `g_gui_test_fail_mmap_n`（逐个命中 `draw_buf` / `shadow_canvas` / `pool` / `surface`）与 `g_gui_test_fail_calloc`，验证每次失败均完整回滚且 `mmap == munmap`、原有平台与控件树状态完好。
  5. **原生内存池耗尽与恢复**：
     - 交替分配不同尺寸块填满 1 MiB 原生池至 100%，随后尝试 `gui_widget_set_text()`、`gui_textinput_insert()` 与 `gui_pool_alloc()`，验证全部优雅返回错误（`-1` / `NULL` + `ENOMEM`）、不崩溃且原有控件文本保持完整；
     - 按乱序释放所有占位块，验证边界标记双向合并后 `pool_used == 0` 且可再次分配接近 `pool_total` 的大块，随后控件文本更新恢复正常。

---

## 6. 验收标准

1. `make PROFILE=x86_64-clang check-test-catalog` 通过。
2. `make PROFILE=x86_64-clang test-gui-host CASE=all`（含新增 `timing` 与 `lifecycle`）全绿。
3. `make PROFILE=x86_64-clang test-archive-audit` 与 `make PROFILE=aarch64-clang test-archive-audit` 均通过（`libc.a`、`libk.a`、`libm.a`、`libgfx.a`、`libwm.a`、`libgui.a`）。
4. `python3 -m unittest qemutests/test_build_incremental.py -k ArchiveMemberContractTests` 通过，`qemutests/test_gui_build_audit.py` 通过。
5. 双架构自研库 staging（`libc`、`libgfx`、`libwm`、`gui`）零警告编译通过，`python3 scripts/audit_libc_api.py --audit` 通过。
6. `docs/roadmap.md`、`docs/gui/gui.md`、`docs/changelog.md` 同步更新并闭环 `WB-4`。
