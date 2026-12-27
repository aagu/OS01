# GUI-6A: Material Design 3 视觉基础设施实施计划（Plan）

## 1. 实施概览与分支约定
- **前置基准**：`master @ 5a3ee222`；已批准 Spec：`docs/gui6/GUI-6_MASTER_DESIGN.md`、`docs/gui6/GUI-6A_MATERIAL3_SPEC.md`。
- **工作分支**：`feat/gui-6a-material3`
- **Git 提交作者**：`user.name = aagu`，`user.email = aaguisme@gmail.com`
- **提交拆分原则**：拆分为 5 个原子垂直切片（Phase 1–5，对应 5 个独立可编译、可测试、可回滚 Commit）。

## 2. 分阶段实施计划（Phase 1–5）

### Phase 1（Commit 1）：`libgfx` 共享 Design Tokens 与 8 套预生成色板
- **修改/新增文件**：
  - 新增 `libgfx/include/gfx_tokens.h`（包含 `<stdint.h>` 与 `<limits.h>`）：定义 `gfx_seed_t`、`gfx_color_scheme_t`、`extern const gfx_color_scheme_t g_m3_palettes[GFX_SEED_COUNT][2]`、圆角/间距/Chrome/全整数排版（`42/20/15/13/11 sp`）、State Layer 常量、`focus_ring_dp = 0`、以及 `gui_clamp_scale_pct()`、`gui_dp_to_px()`、`gui_hairline_px()`。
  - 新增 `libgfx/src/gfx_tokens.c`：单 TU 定义完整 8×18 `0xFFRRGGBB` 色板数据。
  - 更新 `libgfx` 构建清单加入 `gfx_tokens.c`。
  - 新增 `tests/host/test_gui_theme_tokens.c` 并注册到 test catalog：校验 8 套色板、WCAG 对比度（正文 `>= 4.5:1` / UI 控件 `>= 3.0:1`，浮点隔离在 host 测试内）、`gui_dp_to_px` 溢出与钳位边界、`gui_hairline_px`。
- **阶段验收**：`make PROFILE=x86_64-clang check-test-catalog test-host`、`python3 scripts/audit_libc_api.py --audit`、`x86_64-clang` & `aarch64-clang` 编译 `libgfx` 通过。

### Phase 2（Commit 2）：`libgfx` 抗锯齿圆角、无缓冲圆角裁剪与九宫格阴影
- **修改/新增文件**：
  - 新增 `libgfx/include/gfx_m3.h`：声明 `gfx_fill_rounded_rect`、`gfx_stroke_rounded_rect`、`gfx_fill_circle`、`gfx_fill_pill`、`gfx_draw_elevation_shadow`。
  - 修改 `libgfx/include/gfx.h`：扩展 `gfx_clip_t` 增加 `int32_t radius_px` 及独立保存的 `clip_x, clip_y, clip_w, clip_h`（保证嵌套圆角裁剪原点准确、零全窗口 scratch buffer）。
  - 新增 `libgfx/src/gfx_m3_primitives.c`：Straight Alpha 纯整数混合、4 字节对齐 `uint32_t` 写入、常用半径 LUT（`< 4 KiB`）+ 纯整数 `4×4` 子像素覆盖率回退、逐扫描线圆角裁剪。
  - 新增 `libgfx/src/gfx_m3_shadow.c`：Level-1 / Level-2 缓存式九宫格阴影，严格只绘制外围 8 块 patch、跳过中心矩形。
  - 新增 `tests/host/test_gfx_m3_primitives.c` 并注册到 test catalog：校验 LUT 与回退误差 `<= 1/255`、嵌套裁剪零堆分配、阴影中心零修改、Straight Alpha 边界。
- **阶段验收**：`make PROFILE=x86_64-clang check-test-catalog test-host`、双架构编译 `libgfx` 通过。

### Phase 3（Commit 3）：构建期 22 图标 Alpha Mask 与 500 字 CJK UI 子集字库
- **修改/新增文件**：
  - 新增 `assets/icons/*.svg`（精确 22 个图标）与再生脚本 `tools/gen_gui_icons.py`、`tools/gen_cjk_atlas.py`（仅人工再生时调用，不进入常规 `make` 链）。
  - 新增入库生成文件（扁平 `uint8_t[]` + `uint32_t` 偏移，零指针数组）：
    - `libgfx/src/generated/gfx_icons_data.h`（`18,304 B ≈ 17.9 KiB`，仅由 `gfx_icon.c` `#include`）
    - `libgfx/src/generated/gfx_cjk_font_data.h`（`67,000 B ≈ 65.4 KiB < 128 KiB`，仅由 `gfx_cjk_font.c` `#include`）
  - 新增 `libgfx/src/gfx_icon.c` 与 `libgfx/src/gfx_cjk_font.c`（UTF-8 解码 -> 拉丁字库 -> CJK 二分查找与 `150%/200%` 纯整数缩放 -> Tofu `□` 回退；`Display 42sp` / `Headline 20sp` 限定 ASCII/数字）。
  - 新增 `tests/host/test_gfx_atlas_and_cjk.c` 并注册到 test catalog：校验 22 图标查询与越界安全、500 CJK 码点严格升序与二分查找、非法 UTF-8 防护、静态表 `< 128 KiB`。
- **阶段验收**：`make PROFILE=x86_64-clang check-test-catalog test-host`、双架构编译通过。

### Phase 4（Commit 4）：`libgui` 主题升级与 13 个 Material 3 核心组件
- **修改/新增文件**：
  - 更新 `libgui/include/gui_theme.h` 与 `libgui/src/gui_theme.c`：接入 `gfx_tokens.h`，支持 8 套色板动态切换、`OS01_SCALE` 整数缩放与 `gui_draw_state_layer()`（以 `on_surface` / `on_primary` 做 Straight Alpha 混合）。
  - 新增 `libgui/include/gui_m3_widgets.h` 及模块化实现：
    - `libgui/src/gui_m3_buttons.c`：`IconButton`、`Button`、`Chip`、`SegmentedButton`
    - `libgui/src/gui_m3_nav.c`：`NavigationRail`、`NavigationBar`、`SearchBar`
    - `libgui/src/gui_m3_inputs.c`：`Switch`、`Slider`、`ProgressIndicator`、`Card`
    - `libgui/src/gui_m3_overlays.c`：`Snackbar`、`Dialog`（含 `gui_surface_t` 按需创建/关闭释放引用计数与 `16 MiB` 预算耗尽 `NULL` 降级）
  - 新增 `tests/host/test_gui_m3_widgets.c` 并注册到 test catalog：校验 13 组件在 `100%/150%/200%` 下的整数布局、hit-test、焦点遍历、状态迁移与 OOM 降级。
- **阶段验收**：`make PROFILE=x86_64-clang check-test-catalog test-host`、`python3 scripts/audit_libc_api.py --audit`、双架构编译 `libgui` 通过。

### Phase 5（Commit 5）：`/bin/gui_gallery` 验收程序、Rootfs 同步与视觉黄金测试
- **修改/新增文件**：
  - 新增 `user/gui_gallery/main.c`（及构建规则）：独立 WM 客户端，展示全部 13 组件、22 图标、中英混排排版阶梯、8 套色板切换与 `100%/150%/200%` 预览；支持 `--seed=<sage|slate|orchid|clay> --dark=<0|1> --scale=<100|150|200>`。
  - 更新 `config/rootfs.mk` 与 `mk/components/image.mk`（`rootfs.product.manifest`）：同步注册 `/bin/gui_gallery`。
  - 新增 `tools/tests/test_gui_gallery_golden.sh` 与精简基线目录 `tests/golden/gui6a/`（覆盖 Sage Light `@ 100%`、Sage Dark `@ 150%`、Slate Light `@ 200%`）；编写脚本前先在源码树内核对 `tools/wm-viewer` 的精确无头 PPM 参数。
- **全套收口门禁**：
  1. `python3 scripts/audit_libc_api.py --audit`
  2. `make PROFILE=x86_64-clang check-test-catalog test-host`
  3. `make PROFILE=x86_64-clang` 与 `make PROFILE=aarch64-clang` 双架构完整构建通过
  4. `python3 tools/tests/audit_user_pie.py --machine aarch64` 校验 `/bin/gui_gallery` 零非法重定位
  5. `rootfs.product.manifest` 与 `config/rootfs.mk` 同步校验通过
  6. QEMU 运行 `/bin/gui_gallery` + `tools/wm-viewer` 无头 PPM 黄金测试通过。

## 3. 风险点与预案

| 风险项 | 影响 | 预案 |
|---|---|---|
| 现有 `libgfx`/`libgui` 内部结构体命名与草案细微差异 | 编译期适配 | Phase 1/2 动手前先核对 `libgfx/include/` 与 `libgui/include/` 实文件，保持现有公开符号 100% 向后兼容，新增能力以增量头文件/字段扩展。 |
| `tools/wm-viewer` 无头模式参数与预期不同 | Phase 5 视觉脚本失败 | Phase 5 编码前核对 `tools/wm-viewer/` 源码 CLI 解析后再固化脚本参数。 |
| Rootfs 体积与黄金基线占用 | 镜像与仓库体积 | 静态资源合计 `< 90 KiB`（图标 `~18 KiB` + CJK `~65.4 KiB` + LUT `< 4 KiB`），对 rootfs 影响极小；`tests/golden/gui6a/` 保持精简 3 组关键视图。 |
