# WB-4 实施计划：`libgui` 资源生命周期、帧时序与归档审计收口

> **对应规格**：`docs/superpowers/specs/2026-12-19-wb4-libgui-lifecycle-timing-archive-design.md`
> **工作分支**：`feat/wb4-libgui-lifecycle-timing-archive`
> **提交作者**：`aagu <aaguisme@gmail.com>`

---

## 分阶段提交规划

### Commit 1：设计规格与实施计划
- `docs/superpowers/specs/2026-12-19-wb4-libgui-lifecycle-timing-archive-design.md`
- `docs/superpowers/plans/2026-12-19-wb4-libgui-lifecycle-timing-archive.md`

---

### Commit 2：子系统一 — 统一帧耗时统计（`gui_timing`）与 `test_gui_timing`

#### 2.1 `libgui` 公共与内部头/实现
1. **新增 `libgui/include/gui/gui_timing.h`**
   - 包含 `#ifdef __cplusplus extern "C" { #endif` 保护，仅依赖 `<stdint.h>` 与 `<gui/gui_platform.h>`。
   - 定义 `GUI_TIMING_WINDOW_CAPACITY` (128u)、`gui_frame_sample_t`、`gui_timing_summary_t`。
   - 声明 `gui_platform_get_frame_timing()`、`gui_platform_reset_frame_timing()`。
2. **更新 `libgui/include/gui/gui.h`**
   - `#include <gui/gui_timing.h>`。
3. **更新 `libgui/internal/gui_tick.h` 与 `libgui/src/tick.c`**
   - 新增 `int gui_tick_now_ns(uint64_t *out)`：
     - 复用 `s_tick_error` 锁存；若已锁存则恢复 `errno` 返回 `-1`。
     - 调用 `clock_gettime(CLOCK_MONOTONIC, &ts)`；失败锁存 `s_tick_error` 并返回 `-1`。
     - 成功时计算 `ns = (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec`，同步更新 `s_last_tick = (uint32_t)(ns / 1000000ULL)`。
   - `gui_tick_now_ms()` 复用 `gui_tick_now_ns()`，保持既有 `test_gui_platform` 时钟故障注入契约（`g_gui_test_fail_clock_after_n = 1`）。
4. **新增 `libgui/internal/gui_timing_private.h` 与 `libgui/src/timing.c`**
   - 定义内嵌于 `struct gui_platform` 的 `gui_timing_state_t`（`samples_total_ns[128]` 环形缓冲、`window_head`、`window_count`、饱和累加和、`min_total_ns`、`max_total_ns`、`frames_total`、`width`、`height`、`resolution_changes`、`last`）。
   - 提供内部函数：`gui_timing_init()`、`gui_timing_on_resize()`、`gui_timing_reset()`、`gui_timing_record()`、`gui_timing_summarize()`。
   - 百分位数在栈上拷贝至多 128 项做插入排序，按 `idx = (n * p + 99u) / 100u - 1u` 计算 P50/P95/P99，零浮点、零堆分配。
   - 实现公共 API `gui_platform_get_frame_timing()` 与 `gui_platform_reset_frame_timing()`。
5. **更新 `libgui/internal/gui_platform_private.h` 与 `libgui/src/platform.c`**
   - `struct gui_platform` 内嵌 `gui_timing_state_t timing;`。
   - `gui_platform_create()` 中调用 `gui_timing_init(&p->timing, req_w, req_h)`。
   - `wm_apply_pending_configure()` 中仅当分辨率实际发生变化时调用 `gui_timing_on_resize(&p->timing, new_w, new_h)`。
   - `platform_step_body()`：
     - 入口用 `gui_tick_now_ns(&t_step_ns)` 派生 `t_before = t_step_ns / 1000000ULL`。
     - 在真正执行 `layout`、`draw`、`blit`、`present` 的路径上用 `gui_tick_now_ns()` 采集各阶段纳秒耗时、`upload_bytes`、`dirty_rects`、`full_frame`、`present_retried`。
     - 空闲步进及 `EAGAIN` 退避跳过步进（`now < retry_deadline_ms`）不记录样本。
     - `total_ns = layout_ns + draw_ns + blit_ns + present_ns`（饱和加），仅在发生渲染或提交时调用 `gui_timing_record()`。
6. **更新 `libgui/Makefile` 与 `qemutests/gui_build_audit.py`**
   - `libgui/Makefile`：`PLATFORM_C_SOURCES` 加入 `$(LIBGUI_DIR)/src/timing.c`（自动覆盖 `libgui.a` 与 `libgui.so`）；`install` 规则同步拷贝 `include/gui/gui_timing.h`。
   - `qemutests/gui_build_audit.py`：`GUI_PUBLIC_HEADERS`、`required_files`、`GUI_STAGED_FILES` 三处同步加入 `gui_timing.h`。
   - `hosttests/cases/gui_widget_public_consumer.c`：增加 `gui_timing.h` 类型与函数签名消费检查，确保 C11 与 C++17 双标准零警告。

#### 2.2 宿主测试 `test_gui_timing`
1. **扩展 `hosttests/mock/gui_test_runtime.{h,c}`**：
   - 新增内部纳秒时钟状态 `g_gui_test_now_ns`（与既有 `gui_test_set_now()` / `gui_test_advance_now()` 双向同步）。
   - 新增 `gui_test_set_now_ns(uint64_t ns)`、`gui_test_advance_now_ns(uint64_t ns)`、`g_gui_test_clock_auto_step_ns`、`g_gui_test_present_blocking_ns`。
2. **新增 `hosttests/cases/test_gui_timing.c`**：
   - 遵循 `hosttests/cases/` 头部元数据注释（供 `regen-test-catalog` 索引）。
   - 覆盖全部 6 组规格用例（NULL 防御、空闲与 EAGAIN 退避不污染、离屏/屏幕阶段耗时与上传字节、160 帧滑窗回绕与 P50/P95/P99 手工排序校验、`reset` 语义、窗口模式 resize 自动重置并递增 `resolution_changes`）。
3. **注册到 `hosttests/mk/gui.mk` 与 `mk/components/test-host.mk`**（`CASE=timing` -> `test-gui-timing`），并同步更新 `hosttests/mk/gui.mk` 中的 `GUI_NATIVE_CORE_OBJS` 加入 `$(GUI_NATIVE_CORE_DIR)/timing.o`。

#### 2.3 验证
- `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-gui-host CASE=timing`
- `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-gui-host CASE=platform`
- `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-gui-host CASE=widget`（触发 C11/C++17 `gui-widget-public-types` 检查）

---

### Commit 3：子系统二 — `surface` / `layer` 显式引用计数与 `test_gui_lifecycle`

#### 3.1 内部光栅结构重命名
- 将 `libgui/internal/gui_render_private.h`、`libgui/src/render.c`、`libgui/src/render_prim.c` 中的内部栈上结构 `gui_surface_t` 重命名为 `gui_raster_target_t`。

#### 3.2 `surface` / `layer` 公共头与实现
1. **扩展 `libgui/include/gui/gui_resource.h`**：
   - 新增 `GUI_SURFACE_BUDGET_BYTES`、`GUI_SURFACE_MAX_DIM`、`GUI_LAYER_MAX`、`GUI_SURFACE_POOL_THRESHOLD`。
   - 新增 `gui_surface_t`、`gui_layer_t`、`gui_resource_stats_t` 及全部公共 API 声明（位于既有 `extern "C"` 块内）。
2. **新增 `libgui/internal/gui_resource_private.h` 与 `libgui/src/resource.c`**：
   - `struct gui_surface`：`platform` 指针、双向链表节点 `prev`/`next`、`refcount`、`width`/`height`/`stride_px`、`format`、`bytes`、`mmap_size`、`backed_by_pool`、`pixels`。
   - `struct gui_layer`：`platform` 指针、双向链表节点 `prev`/`next`、`refcount`、`attached`、`visible`、`opacity`、`x`/`y`/`z_order`、`create_seq`、`surface`。
   - 实现严格预算检查（`GUI_SURFACE_BUDGET_BYTES`）、64 KiB 池优先+池满回退 `mmap`（分别计入 `surface_pool_bytes` / `surface_mmap_bytes`）、溢出保护（`EOVERFLOW`）、图层上限（`GUI_LAYER_MAX`，超限 `ENOSPC`）。
   - 实现 `gui_resource_detach_all(gui_platform_t *p)`，在 `gui_platform_destroy()` 销毁 `p->pool` **之前**调用：
     - 解绑全部 `layer`（`platform = NULL`、`attached = false`、摘链）；
     - 迁移仍存活的 `pool`-backed `surface` 至独立匿名 `mmap`（固定仅用 `mmap`，失败则清零像素指针与尺寸），并断开所有存活 `surface` 的 `platform = NULL`。
   - 实现 `gui_layer_composite_pass(const gui_platform_t *p, gui_raster_target_t *dst, int32_t region_x, int32_t region_y, bool above_widgets)`：
     - 栈上收集至多 `GUI_LAYER_MAX` (32) 个符合条件（`visible && surface != NULL && surface->pixels != NULL && opacity > 0` 且 `z_order < 0` 或 `z_order >= 0`）的图层指针，按 `(z_order, create_seq)` 升序插入排序，纯整数混合 `XRGB8888` / `ARGB8888` 到 `dst`。
3. **集成至 `gui_platform_private.h`、`platform.c`、`render.c`、`libgui/Makefile`、`hosttests/mk/gui.mk`**：
   - `struct gui_platform` 增加 `surface_head`、`layer_head`、`layer_next_seq` 与资源统计字段。
   - `gui_platform_destroy()` 先调用 `gui_resource_detach_all(p)` 再 `gui_pool_destroy(&p->pool)`。
   - `render_region_into_surface()` 在背景填充后调用 `gui_layer_composite_pass(..., false)`，控件树绘制后调用 `gui_layer_composite_pass(..., true)`，再绘制光标。
   - `libgui/Makefile` 的 `PLATFORM_C_SOURCES` 加入 `$(LIBGUI_DIR)/src/resource.c`，`hosttests/mk/gui.mk` 的 `GUI_NATIVE_CORE_OBJS` 加入 `$(GUI_NATIVE_CORE_DIR)/resource.o`。
   - `hosttests/cases/gui_widget_public_consumer.c` 增加 `gui_surface_t` / `gui_layer_t` / `gui_resource_stats_t` 消费检查。

#### 3.3 宿主测试 `test_gui_lifecycle`
1. **检查 `hosttests/mock/gui_test_runtime.{h,c}`**：确认 `g_gui_test_fail_mmap_n`、`g_gui_test_fail_calloc` 与 `g_gui_test_counts` 足以精确命中低内存注入场景；如需 `g_gui_test_fail_calloc_n`（第 N 次 calloc 失败）则以向后兼容方式补充。
2. **新增 `hosttests/cases/test_gui_lifecycle.c`**：
   - 覆盖全部 5 大用例组（50 轮平台创建销毁、500 轮控件树创建销毁、`surface`/`layer` 引用计数/溢出/预算/池回退/先删平台迁出与失败路径/离屏合成像素核验、低内存 `mmap`/`calloc` 注入回滚、1 MiB 池耗尽与乱序释放合并恢复）。
3. **注册到 `hosttests/mk/gui.mk` 与 `mk/components/test-host.mk`**（`CASE=lifecycle` -> `test-gui-lifecycle`）。

#### 3.4 验证
- `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-gui-host CASE=all`

---

### Commit 4：子系统三 — 静态库防残留修复、`audit_archive_members.py` 与 `test-archive-audit`

1. **修复静态库 Makefile 规则**：
   - `libc/Makefile`：新增 `LIBK_OBJLIST_STAMP`（普通前置）+ `@rm -f $@` + `$(TARGET_AR) rcs $@ $(LIBK_ALL_OBJS)`；新增 `LIBM_OBJLIST_STAMP`（普通前置）+ `@rm -f $@` + `$(TARGET_AR) rcs $@ $(LIBM_OBJS)`；整理 `LIBC_OBJLIST_STAMP` 确保无 `.tmp` 残留。
   - `libgfx/Makefile`：新增 `LIBGFX_OBJLIST_STAMP` + `@rm -f $@` + `$(TARGET_AR) rcs $@ $(OBJS)`（替换 `$^`）。
   - `libwm/Makefile`：新增 `LIBWM_OBJLIST_STAMP` + `@rm -f $@` + `$(TARGET_AR) rcs $@ $(OBJS)`（替换 `$^`）。
2. **新增 `scripts/audit_archive_members.py`**：
   - 解析 `--ar <llvm-ar>` 与多个 `--check <archive>:<stamp>`。
   - 调用 `<ar> t <archive>` 获取实际成员；拒绝非 `.o` 成员；从 `<stamp>` 提取期望 basename 列表；使用 `collections.Counter` 做多重集严格相等校验，不匹配时打印精确 `extra` / `missing` 并返回非零。
3. **新增 `test-archive-audit` 目标（`mk/components/test-static.mk`）**：
   - 仅要求 `$(call require_capability,userland)`（无 `x86-qemu` 门禁，支持 `x86_64-clang` 与 `aarch64-clang`）。
   - 依赖 `$(STAMPS_DIR)/libc-install.stamp`、`$(STAMPS_DIR)/libgfx-install.stamp`、`$(STAMPS_DIR)/libwm-install.stamp`、`$(STAMPS_DIR)/gui-install.stamp`。
   - 调用 `python3 scripts/audit_archive_members.py --ar $(LLVM_AR)` 同时校验构建目录与 staging 目录中的 `libc.a`、`libk.a`、`libm.a`、`libgfx.a`、`libwm.a`、`libgui.a` 与各自 `.lib*_objlist.stamp`（`.libc_objlist.stamp` / `.libk_objlist.stamp` / `.libm_objlist.stamp` / `.libgfx_objlist.stamp` / `.libwm_objlist.stamp` / `.libgui_objlist.stamp`）。
   - 加入 `test-static` 聚合目标。
4. **新增回归测试 `ArchiveMemberContractTests`（`qemutests/test_build_incremental.py`）**：
   - 单元测试 `audit_archive_members.py`（正常、合法重复 basename、多余残留 `.o`、重复计数偏差、非 `.o` 成员、缺失 `.o`）。
   - 端到端运行 `make PROFILE=x86_64-clang test-archive-audit`。
   - 注入伪造 `.o` 到 `libk.a`，触发 `LIBK_OBJLIST_STAMP` 重建，断言陈旧成员被彻底清除。

#### 验证
- `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-archive-audit`
- `TMPDIR=/tmp make -j4 PROFILE=aarch64-clang test-archive-audit`
- `python3 -m unittest qemutests/test_build_incremental.py -k ArchiveMemberContractTests -v`
- `python3 -m unittest qemutests/test_gui_build_audit.py -v`

---

### Commit 5：测试目录刷新与文档收口

1. 运行 `TMPDIR=/tmp make PROFILE=x86_64-clang regen-test-catalog` 并确认 `check-test-catalog` 通过。
2. 更新 `docs/roadmap.md`：将主线 B `WB-4` 标记为已完成并记录验收证据。
3. 更新 `docs/gui/gui.md`：更新「帧耗时与呈现能力」「内存池与资源生命周期」「构建与版本维护」章节的现状与验证结果。
4. 更新 `docs/changelog.md`：在顶部追加 `WB-4` 变更条目。
5. 全量回归复核：
   - `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog`
   - `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-gui-host CASE=all`
   - `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-archive-audit`
   - `TMPDIR=/tmp make -j4 PROFILE=aarch64-clang test-archive-audit`
   - `python3 -m unittest qemutests/test_build_incremental.py -k ArchiveMemberContractTests -v`
   - `python3 -m unittest qemutests/test_gui_build_audit.py -v`
   - `python3 scripts/audit_libc_api.py --audit`
6. 导出 `git format-patch` 系列与 `APPLY.md` 至交付目录并通过 `google:show_file` 呈现。
