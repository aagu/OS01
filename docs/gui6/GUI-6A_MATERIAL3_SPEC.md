# GUI-6A: Material Design 3 视觉基础设施设计规格（Spec）

## 1. 范围与目标
`GUI-6A` 为 OS01 原生 GUI 栈补齐 Material Design 3 视觉基础设施，覆盖：
1. `libgfx` 共享 Design Tokens 与 8 套预生成色板（`libgfx/include/gfx_tokens.h`、`libgfx/src/gfx_tokens.c`）。
2. `libgfx` 纯整数渲染原语（抗锯齿圆角、圆角边框、胶囊/圆形、无 scratch buffer 圆角裁剪、Alpha Mask 图标着色、缓存式九宫格阴影、分级 CJK UI 字体回退）。
3. `libgui` 13 个 Material 3 核心组件与 State Layer 交互规范。
4. 构建期图标/字体转换脚本（生成扁平数组 `.h` 并提交入库，CI 零第三方 Python 图像库依赖）。
5. 独立验收程序 `user/gui_gallery`（`/bin/gui_gallery`，同步注册到 `config/rootfs.mk` 与 `mk/components/image.mk`）。

## 2. Design Tokens 规范（`libgfx/include/gfx_tokens.h`）

### 2.1 色彩与像素格式约定
- **像素格式**：**非预乘（Straight Alpha）`0xAARRGGBB`**，与现有 `gfx_draw_glyph_alpha`、`gfx_sprite_blit_argb` 保持完全一致。
- **Alpha 混合公式（纯整数）**：
  ```c
  // c ∈ {R, G, B}, a ∈ [0, 255]
  uint32_t out_c = (src_c * a + dst_c * (255u - a) + 127u) / 255u;
  ```
  所有帧缓冲写入按 `uint32_t` 4 字节对齐访问。
- **头文件与 PIE 约束**：
  - `libgfx/include/gfx_tokens.h` 引入 `<stdint.h>` 与 `<limits.h>`，声明 `extern const gfx_color_scheme_t g_m3_palettes[GFX_SEED_COUNT][2];`。
  - 唯一定义位于 `libgfx/src/gfx_tokens.c`，严禁在头文件中 `static const` 复制定义。

### 2.2 完整 8 套预生成色板（`0xFFRRGGBB`，与 Shell 03 逐字节一致）
`gfx_seed_t`: `GFX_SEED_SAGE = 0`, `GFX_SEED_SLATE = 1`, `GFX_SEED_ORCHID = 2`, `GFX_SEED_CLAY = 3`；`dark ∈ {0, 1}`。

| Token 字段 | Sage Light | Sage Dark | Slate Light | Slate Dark | Orchid Light | Orchid Dark | Clay Light | Clay Dark |
|---|---|---|---|---|---|---|---|---|
| `primary` | `0xFF386A38` | `0xFF9AD196` | `0xFF345EA8` | `0xFFADC6FF` | `0xFF744C9E` | `0xFFDAB9FF` | `0xFF994624` | `0xFFFFB59A` |
| `on_primary` | `0xFFFFFFFF` | `0xFF0A3811` | `0xFFFFFFFF` | `0xFF002E69` | `0xFFFFFFFF` | `0xFF431D6C` | `0xFFFFFFFF` | `0xFF5B1B00` |
| `primary_container` | `0xFFB0E8AA` | `0xFF204F24` | `0xFFD8E2FF` | `0xFF18468F` | `0xFFEFDBFF` | `0xFF5B3584` | `0xFFFFDBCE` | `0xFF7B3010` |
| `on_primary_container` | `0xFF0C210E` | `0xFFB5EBB0` | `0xFF001A43` | `0xFFD8E2FF` | `0xFF2B0B4E` | `0xFFEFDBFF` | `0xFF380D00` | `0xFFFFDBCE` |
| `secondary` | `0xFF516350` | `0xFFB8CCB5` | `0xFF565E71` | `0xFFBEC6DC` | `0xFF635B70` | `0xFFCDC2DB` | `0xFF77574C` | `0xFFE7BDB0` |
| `secondary_container` | `0xFFD3E8CF` | `0xFF394B39` | `0xFFDAE2F9` | `0xFF3E4759` | `0xFFE9DEF8` | `0xFF4B4358` | `0xFFF8DFD6` | `0xFF5D4036` |
| `on_secondary_container` | `0xFF101F10` | `0xFFD4E8D0` | `0xFF131B2C` | `0xFFDAE2F9` | `0xFF1F182A` | `0xFFE9DEF8` | `0xFF2C160D` | `0xFFFFDBCE` |
| `surface` | `0xFFF4F7F2` | `0xFF111511` | `0xFFF5F7FC` | `0xFF111318` | `0xFFF9F6FC` | `0xFF141218` | `0xFFFCF6F3` | `0xFF181210` |
| `surface_container_low` | `0xFFECF1E9` | `0xFF181D18` | `0xFFEEF1F8` | `0xFF181C22` | `0xFFF3EFF7` | `0xFF1C1A22` | `0xFFF6EFE9` | `0xFF211A17` |
| `surface_container` | `0xFFE5EBE2` | `0xFF1E231E` | `0xFFE8ECF4` | `0xFF1F232A` | `0xFFEDE7F3` | `0xFF221F29` | `0xFFF0E8E2` | `0xFF27201C` |
| `surface_container_high` | `0xFFDFE6DC` | `0xFF272D27` | `0xFFE1E6F0` | `0xFF282D36` | `0xFFE6E0EE` | `0xFF2C2834` | `0xFFEAE1DA` | `0xFF322925` |
| `surface_container_highest` | `0xFFD5DDD2` | `0xFF313831` | `0xFFD8DFEB` | `0xFF323742` | `0xFFDFD8E8` | `0xFF363240` | `0xFFE3D9D1` | `0xFF3D332E` |
| `on_surface` | `0xFF181D18` | `0xFFE2E8E0` | `0xFF191C22` | `0xFFE2E5EE` | `0xFF1D1B20` | `0xFFE6E1EB` | `0xFF221A17` | `0xFFEEE0DA` |
| `on_surface_variant` | `0xFF444C43` | `0xFFC0C9BE` | `0xFF44474F` | `0xFFC4C6D0` | `0xFF49454E` | `0xFFCAC4CF` | `0xFF52443E` | `0xFFD7C2BA` |
| `outline` | `0xFF747D72` | `0xFF8B9489` | `0xFF74777F` | `0xFF8E9099` | `0xFF7A757F` | `0xFF948F99` | `0xFF85736D` | `0xFFA08D85` |
| `outline_variant` | `0xFFC4CDC1` | `0xFF3B443B` | `0xFFC5C8D2` | `0xFF3D424D` | `0xFFCBC5D1` | `0xFF46414D` | `0xFFD7C3BB` | `0xFF4F423C` |
| `error` | `0xFFBA1A1A` | `0xFFFFB4AB` | `0xFFBA1A1A` | `0xFFFFB4AB` | `0xFFBA1A1A` | `0xFFFFB4AB` | `0xFFBA1A1A` | `0xFFFFB4AB` |
| `on_error` | `0xFFFFFFFF` | `0xFF690005` | `0xFFFFFFFF` | `0xFF690005` | `0xFFFFFFFF` | `0xFF690005` | `0xFFFFFFFF` | `0xFF690005` |

### 2.3 尺寸、圆角、排版与 HiDPI 整数换算
- **纯整数 `dp -> px` 与物理 Hairline 换算**：
  ```c
  static inline uint32_t gui_clamp_scale_pct(uint32_t scale_pct) {
      if (scale_pct == 0u) return 100u;
      if (scale_pct < 100u) return 100u;
      if (scale_pct > 300u) return 300u;
      return scale_pct;
  }

  static inline int32_t gui_dp_to_px(int32_t dp, uint32_t scale_pct) {
      uint32_t s = gui_clamp_scale_pct(scale_pct);
      int64_t num = (int64_t)dp * (int64_t)s;
      int64_t px = (num >= 0) ? ((num + 50) / 100) : ((num - 50) / 100);
      if (px > INT32_MAX) return INT32_MAX;
      if (px < INT32_MIN) return INT32_MIN;
      return (int32_t)px;
  }

  static inline int32_t gui_hairline_px(uint32_t scale_pct) {
      return (gui_clamp_scale_pct(scale_pct) >= 200u) ? 2 : 1;
  }
  ```
- **圆角令牌（整数 dp）**：`GFX_RADIUS_WINDOW = 8`、`GFX_RADIUS_CARD = 16`、`GFX_RADIUS_SHEET = 26`、`GFX_RADIUS_MOBILE_ICON = 16`、`GFX_RADIUS_PILL = 9999`（渲染时自动钳位至 `min(w, h) / 2`）。
- **间距阶梯（整数 dp）**：`4, 8, 12, 16, 24, 32`。
- **Chrome 指标（整数 dp）**：`TOPBAR_H = 32`、`RAIL_W = 68`、`SHELF_H = 54`、`MOBILE_STATUS_H = 36`、`TITLEBAR_H = 42`、`WIN_BTN_SIZE = 28`（Compact `30`）、`POPOVER_GAP = 8`。
- **焦点描边默认令牌**：`focus_ring_dp = 0`（无黑色描边，靠标题栏 `surface_container_high` 提亮与 Level-2 阴影区分焦点；支持主题配置项切为 `focus_ring_dp = 2` 使用 `primary` 色作为无障碍高对比模式）。
- **排版阶梯（全整数 sp）**：
  - `GFX_TEXT_DISPLAY = 42`（仅 ASCII/数字，用于时钟与核心指标）
  - `GFX_TEXT_HEADLINE = 20`（仅 ASCII/数字与拉丁标题）
  - `GFX_TEXT_TITLE = 15`（窗口标题/分组标题）
  - `GFX_TEXT_BODY = 13`（正文与列表项）
  - `GFX_TEXT_LABEL = 11`（徽章/辅助标签/按钮文字）
- **State Layer 透明度（`0..255`）**：Hover `20`（~8%）、Focus `26`（~10%）、Pressed `31`（~12%）、Disabled content `97`（~38%）、Disabled container `31`（~12%）；按目标内容色（`on_surface` 或 `on_primary`）走 Straight Alpha 混合。

## 3. `libgfx` 渲染原语升级

### 3.1 抗锯齿圆角与无缓冲圆角裁剪
- **双路径抗锯齿**：
  - 快速路径：预计算常用整数半径 `r ∈ {4, 6, 8, 12, 16, 20, 24, 26, 32}` px 的 1/4 圆角覆盖率 LUT（静态 `.rodata` 约 `3,192 B < 4 KiB`）。
  - 通用回退路径：任何未命中 LUT 的半径（含 `125%`/`150%` 缩放后的半径与 `RADIUS_PILL` 钳位半径）采用纯整数 `4×4` 子像素覆盖率采样（零浮点、与 LUT 路径单像素误差 `<= 1/255`）。
- **API**：
  - `gfx_fill_rounded_rect(surface, rect, radius_px, argb)`
  - `gfx_stroke_rounded_rect(surface, rect, radius_px, stroke_px, argb)`
  - `gfx_fill_circle(surface, cx, cy, r_px, argb)` / `gfx_fill_pill(surface, rect, argb)`
- **无 scratch buffer 圆角裁剪**：
  - 扩展 `gfx_clip_t` 增加 `int32_t radius_px` 与独立保存的裁剪框原点/尺寸（`clip_x, clip_y, clip_w, clip_h`），确保嵌套绘制时按**逐扫描线（per-scanline）**准确计算圆角有效边界与覆盖 alpha，**零全窗口离屏缓冲分配**。

### 3.2 缓存式九宫格阴影（Elevation Level 1 & Level 2）
- 提供两档预生成 8-bit 阴影角/边模板：Level-1（卡片/控件，`blur=6px, y_off=2px`）、Level-2（活动窗口/悬浮窗，`blur=14px, y_off=6px`）。
- 绘制时**严格只绘制外围 8 块 patch（跳过中心区域）**，避免重复绘制窗口内部像素并防止透明窗口中心叠黑。

### 3.3 构建期 Alpha Mask 图标管线（精确 22 个内置图标）
- **清单**：`terminal`, `monitor`, `files`, `packages`, `settings`, `apps`, `overview`, `split`, `wifi`, `ssh`, `usb`, `sun`, `moon`, `brightness`, `volume`, `search`, `close`, `minimize`, `maximize`, `restore`, `power`, `editor`（`editor` 预留给 GUI-7）。
- **资源格式与 PIE 零重定位**：
  - `16×16` 与 `24×24` 两档 8-bit Alpha Mask，共 `22 × (256 + 576) = 18,304 B`（`~17.9 KiB`）。
  - 生成文件 `libgfx/src/generated/gfx_icons_data.h` **仅包含扁平 `const uint8_t g_gfx_icon_pixels[]` 与 `uint32_t` 偏移表**（零指针数组），且仅在 `libgfx/src/gfx_icon.c` 中 `#include`，避免 `.rodata` 重复与 `aarch64` PIE 重定位。
  - 生成产物随仓库提交，日常/CI 构建零外部 Python 图像库依赖；`tools/gen_gui_icons.py` 仅在修改 SVG 源文件时手动执行。
- **运行时着色**：`gfx_draw_icon(surface, x, y, icon_id, size_px, argb_tint)`。

### 3.4 分级 CJK UI 字体子集（严格 `< 128 KiB`）
- **数据布局与精确内存核算**：
  - 基础字形采用 **`16×16` 4-bit Alpha**（每字形 `128 B`），收录 `500` 个覆盖 Shell/控制中心/设置/文件/包管理的高频简体中文 UI 字符：
    - 像素位图：`500 × 128 B = 64,000 B`
    - 升序 `uint16_t` 码点表：`500 × 2 B = 1,000 B`（二分查找 `O(log N)`）
    - 度量与索引表：`500 × 4 B = 2,000 B`
    - **总计 `67,000 B`（`~65.4 KiB`）**，远低于 `128 KiB` 上限。
  - 扁平数组 + 整数偏移（零指针数组，PIE 洁净），`libgfx/src/generated/gfx_cjk_font_data.h` 提交入库且仅在 `libgfx/src/gfx_cjk_font.c` 中 `#include`。
- **HiDPI 与回退策略**：
  - ASCII/数字由拉丁字库覆盖全部 5 档字号；`Display 42sp` 与 `Headline 20sp` 限定 ASCII/数字。
  - CJK 在 `150%` / `200%` 下对 `16×16` 4-bit 基础字形做纯整数缩放（`200%` 整数 2×，`150%` 纯整数 `3:2` 重采样）；未命中码点回退 Tofu（`□`）。

## 4. `libgui` Material 3 组件体系（13 个核心组件）
所有组件统一支持 `gui_theme_t` 8 套色板动态切换、`OS01_SCALE` 整数缩放、键盘焦点导航与 State Layer 反馈：
1. `IconButton`（Standard / Filled / Tonal，圆形或胶囊）
2. `Button`（Filled / Tonal / Outlined / Text，胶囊圆角）
3. `NavigationRail`（Compact 左侧 `68 dp` 竖排导航 + 顶部启动器入口）
4. `NavigationBar`（Mobile 底部 `54 dp` 托盘 + 胶囊激活指示器）
5. `SearchBar`（胶囊搜索栏 + 图标 + 文本输入）
6. `Card`（Elevated / Filled / Outlined，`16 dp` 圆角）
7. `Switch`（轨道/滑块状态层）
8. `Slider`（连续/分档轨道 + 胶囊滑块，用于亮度/音量）
9. `Chip`（Assist / Filter / Status，胶囊或 `8 dp`）
10. `SegmentedButton`（用于 `100% / 125% / 150% / 200%` HiDPI 切换）
11. `Snackbar`（底部轻量操作反馈条）
12. `Dialog`（`26 dp` 圆角模态确认框，Overlay 表面按需创建/关闭释放并遵守 `16 MiB` 预算 OOM 降级）
13. `ProgressIndicator`（Linear / Determinate & Indeterminate）

## 5. 独立验收程序与测试设计
- **`user/gui_gallery`（`/bin/gui_gallery`）**：独立 WM 客户端，展示全部 13 个组件、22 个图标、中英混排排版阶梯、8 套色板一键切换与 `100% / 150% / 200%` 缩放预览；同步注册到 `config/rootfs.mk` 与 `mk/components/image.mk`（`rootfs.product.manifest`）。
- **Host 单元测试（纳入 `check-test-catalog` 与 `test-host`）**：
  1. `test_gui_theme_tokens`：校验 8 套色板完整性、WCAG 对比度阈值（正文 `>= 4.5:1`，UI 控件/边框 `>= 3.0:1`；浮点仅限 host 测试）、`gui_dp_to_px` 边界与溢出钳位、`gui_hairline_px`。
  2. `test_gfx_m3_primitives`：校验圆角 LUT 与 `4×4` 回退一致性（`<= 1/255`）、嵌套无缓冲圆角裁剪边界、九宫格阴影跳过中心区、Straight Alpha 混合精度。
  3. `test_gfx_atlas_and_cjk`：校验 22 图标查询与越界处理、500 CJK 码点表严格升序与二分查找、UTF-8 解码与 Tofu 回退、静态表 `< 128 KiB`。
  4. `test_gui_m3_widgets`：校验 13 组件整数布局、hit-test、焦点遍历、状态迁移及 `16 MiB` 预算耗尽时的 `NULL` 安全降级。
- **视觉黄金测试**：复用 `tools/wm-viewer` 无头 PPM 导出进行比对（具体无头 CLI 参数在实现阶段核对 `tools/wm-viewer` 源码后锁定）。
