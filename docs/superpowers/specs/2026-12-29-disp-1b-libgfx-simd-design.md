# DISP-1B：`libgfx` 双架构 SIMD 2D 光栅化加速设计规范

> **状态**：Approved（Subagent 评审通过）
> **日期**：2026-12-29
> **基准**：`22c8ca0`（`master`）
> **关联路线图**：`docs/roadmap.md` — `DISP-1B`（与 `DISP-1A` 呈现链路加速及 `GUI-7` 声明式 UI 框架完全解耦）

---

## 1. 背景与目标

`DISP-1A` 已补齐双架构 `virtio-gpu-pci` 呈现加速（DMA 脏区批量提交、硬件光标平面、双缓冲翻页与动态分辨率事件）。像素光栅化统一由用户态 `libgfx` 承担，在当前 `master` 上所有 2D 像素循环均为标量逐像素实现：

- `libgfx/line.c`：`gfx__hline_impl`、`gfx__fill_rect_impl` 逐像素写循环；
- `libgfx/sprite.c`：`gfx_sprite_blit`（不透明分支仅走通用 `memcpy`）、`gfx_sprite_blit_argb`（逐像素 `blend_over_rgb32` 含整数除法 `/ 255u`）、`gfx_draw_glyph_alpha`（逐像素 `blend_over_rgb32`）；
- `libgfx/gfx_font.c`：`blit_a8_glyph_surface`（TTF 抗锯齿字形逐像素 `gfx_blend_straight_alpha` 含 `/ 255u`）；
- `libgfx/gfx_m3_primitives.c`：`gfx_m3_fill_rect` 与 `gfx_m3_fill_rrect` 的内部矩形/中间扫描线填充（不透明为逐像素赋值，半透明为逐像素 `blend_at` 含 `/ 255u`）；
- `libgfx/gfx_m3_bridge.c`：`gfx_m3_blit_xrgb` 的非圆角行与中间跨度拷贝。

### 目标

1. 为 `libgfx` 建立独立、纯整数、零浮点的内部 SIMD 跨度（span）加速模块 `libgfx/gfx_simd.{h,c}`，同时覆盖 **x86_64 SSE2** 与 **aarch64 NEON** 基线指令集（两架构 ABI 均强制保证，无需运行时 CPUID 分发）。
2. 覆盖 `docs/roadmap.md` `DISP-1B` 要求的全部 5 类 2D 热路径：
   - `fill_rect`（实心 32-bit 填充）
   - `blit_opaque`（不透明 32-bit 行拷贝，兼容非 4 字节对齐源 stride）
   - `blit_argb_alpha`（Porter-Duff `src-over` 逐像素 ARGB8888 混合）
   - `draw_glyph_alpha`（8-bpp 抗锯齿字形 alpha 混合，同时服务 `gfx_draw_glyph_alpha` 与 `gfx_font_draw_text`）
   - 圆角矩形内部填充（`gfx_m3_fill_rrect` 与 `gfx_m3_fill_rect` 的实心及恒定 alpha 半透明内部跨度）
3. **100% 逐像素比特级等价（Bit-Exact）**：SIMD 快路径与标量参考实现在全部 `(sr, dr, a) ∈ [0, 255]^3` 输入空间及所有边界对齐/长度下输出完全一致，确保既有 5 套 23 场景 Golden PPM 哈希零变化。
4. 保留完整标量参考实现供宿主测试逐像素等价断言与微基准对照（`test_gfx_simd`）。

### 非目标

- 不引入 AVX2 / SSSE3 / SSE4.1 / SVE 等非基线扩展，保证 `x86_64` 与 `aarch64` 最低硬件基线（含 QEMU 默认 CPU 模型、RPi 5、Orange Pi 6 Plus、通用 x86_64 UEFI 机器）均可直接执行。
- 不修改任何公开头文件（`gfx.h` / `gfx_m3.h` / `gfx_tokens.h` / `gfx_font.h`）的 API 签名或 ABI；`gfx_simd.h` 为 `libgfx` 私有头文件，不安装到 sysroot。
- 不引入任何浮点指令（保持 `libgfx` 核心光栅化零浮点确定性）。
- 不改动 `virtio-gpu` 内核驱动或引入 3D/着色器栈。

---

## 2. 精确整数除 255 数学等价证明

当前标量参考公式（`sprite.c:blend_over_rgb32` 与 `gfx_tokens.h:gfx_blend_straight_alpha`）为：

```c
t = sr * a + dr * (255u - a) + 127u;
out = t / 255u;
```

其中 `sr, dr, a ∈ [0, 255]`。

在 SIMD 中，硬件没有 16-bit 向量除法指令。采用以下纯 16-bit 无符号整数恒等式：

```c
uint16_t x = (uint16_t)(sr * a + dr * (255u - a) + 128u);
uint16_t out = (uint16_t)((x + (x >> 8)) >> 8);
```

### 无溢出与比特级等价性证明

1. **无溢出界**：
   - `sr * a + dr * (255 - a) ≤ 255 * 255 = 65025`
   - `x = sr * a + dr * (255 - a) + 128 ∈ [128, 65153] ⊂ [0, 65535]`
   - `x >> 8 ∈ [0, 254]`
   - `x + (x >> 8) ≤ 65153 + 254 = 65407 < 65536`
   因此所有中间结果严格落在 `uint16_t` 范围内，无 16-bit 溢出风险。
2. **精确等价**：
   令 `t = 255 * q + r`，其中 `q ∈ [0, 255]`、`r ∈ [0, 254]`，且 `x = t + 1`。
   - 当 `q = 0`：`t ∈ [127, 254]`，`x ∈ [128, 255]`，`x >> 8 = 0`，`(x + 0) >> 8 = 0 = q`。
   - 当 `q ∈ [1, 255]`：
     `x = 255q + r + 1 = 256q + (r + 1 - q)`。
     - 若 `r + 1 ≥ q`（即 `0 ≤ r + 1 - q ≤ 254`）：
       `x >> 8 = q`，则 `x + (x >> 8) = 256q + (r + 1)`。
       因为 `r ≤ 254`，有 `1 ≤ r + 1 ≤ 255`，故 `(x + (x >> 8)) >> 8 = q`。
     - 若 `r + 1 < q`（即 `-254 ≤ r + 1 - q ≤ -1`）：
       `x = 256(q - 1) + (256 + r + 1 - q)`，其中 `2 ≤ 256 + r + 1 - q ≤ 255`，
       故 `x >> 8 = q - 1`，从而 `x + (x >> 8) = 256(q - 1) + (256 + r) = 256q + r`。
       因为 `0 ≤ r ≤ 254`，故 `(x + (x >> 8)) >> 8 = q`。
   - 边界检验：
     - `a = 0`：`x = 255 * dr + 128` → `out = dr`；
     - `a = 255`：`x = 255 * sr + 128` → `out = sr`。
3. **结论**：对全部 `256^3 = 16,777,216` 组 `(sr, dr, a)` 严格等价于 `(sr * a + dr * (255 - a) + 127) / 255`（0 误差）。宿主测试 `test_gfx_simd` 将对代表性全量与全边界组合进行断言校验。

---

## 3. 模块结构与接口设计

### 3.1 文件布局

- `libgfx/gfx_simd.h`（私有内部头文件，**不**安装至 `usr/include/`）
- `libgfx/gfx_simd.c`（由 `libgfx/Makefile` 的 `wildcard` 自动编入 `libgfx.a` 与 `libgfx.so`）

### 3.2 跨度 API（Span-Level Primitives）

所有跨度函数均操作单条水平扫描线（`count` 像素，允许 `count == 0` 安全返回），无内存分配、无系统调用、无浮点运算：

```c
/* 返回当前编译生效的后端名称："sse2" | "neon" | "scalar" */
const char *gfx_simd_backend_name(void);

/* 1. 32-bit 实心填充：dst[0..count-1] = color */
void gfx_simd_fill_u32(uint32_t *dst, size_t count, uint32_t color);
void gfx_simd_fill_u32_scalar(uint32_t *dst, size_t count, uint32_t color);

/* 2. 不透明 32-bit 行拷贝：支持任意字节对齐的 src（非重叠） */
void gfx_simd_blit_opaque(uint32_t *dst, const void *src, size_t count);
void gfx_simd_blit_opaque_scalar(uint32_t *dst, const void *src, size_t count);

/* 3. Porter-Duff src-over ARGB8888 混合（支持任意字节对齐 src）：
 *    - a == 0: 保持 dst[i] 原值不变（含高 8 位）
 *    - a == 255: dst[i] = dst_alpha_or | (src_rgb & 0x00FFFFFFu)
 *    - 1..254: 逐通道精确混合并写回 dst_alpha_or | rgb
 *    dst_alpha_or 仅允许 0x00000000u（gfx_sprite_blit_argb）或 0xFF000000u（M3/surface） */
void gfx_simd_blit_argb(uint32_t *dst, const void *src, size_t count,
                        uint32_t dst_alpha_or);
void gfx_simd_blit_argb_scalar(uint32_t *dst, const void *src, size_t count,
                               uint32_t dst_alpha_or);

/* 4. 8-bpp 抗锯齿字形 alpha 混合（单一前景色 fg_rgb）：
 *    - alpha[i] == 0: 保持 dst[i] 原值不变（含高 8 位）
 *    - alpha[i] == 255: dst[i] = dst_alpha_or | (fg_rgb & 0x00FFFFFFu)
 *    - 1..254: 逐通道精确混合并写回 dst_alpha_or | rgb */
void gfx_simd_draw_glyph_alpha(uint32_t *dst, const uint8_t *alpha,
                               size_t count, uint32_t fg_rgb,
                               uint32_t dst_alpha_or);
void gfx_simd_draw_glyph_alpha_scalar(uint32_t *dst, const uint8_t *alpha,
                                      size_t count, uint32_t fg_rgb,
                                      uint32_t dst_alpha_or);

/* 5. 恒定颜色 + 恒定 alpha 覆盖混合（用于 fill_rect / fill_rrect 半透明内部）：
 *    - alpha == 0: 无操作
 *    - alpha == 255: 等价于 fill_u32(dst, count, dst_alpha_or | (src_rgb & 0x00FFFFFFu))
 *    - 1..254: 预计算 s*a+128，每像素仅 1 次乘法 */
void gfx_simd_blend_const(uint32_t *dst, size_t count, uint32_t src_rgb,
                          uint8_t alpha, uint32_t dst_alpha_or);
void gfx_simd_blend_const_scalar(uint32_t *dst, size_t count, uint32_t src_rgb,
                                 uint8_t alpha, uint32_t dst_alpha_or);
```

### 3.3 条件编译与强制标量开关

- 默认检测顺序：
  1. 若定义 `GFX_SIMD_FORCE_SCALAR` → 走标量实现（`backend_name = "scalar"`）
  2. 否则若 `#if defined(__x86_64__) && defined(__SSE2__)` → 走 SSE2 实现（`<emmintrin.h>`，`backend_name = "sse2"`）
  3. 否则若 `#if defined(__aarch64__) && defined(__ARM_NEON)` → 走 NEON 实现（`<arm_neon.h>`，`backend_name = "neon"`）
  4. 否则 → 走标量实现（`backend_name = "scalar"`）
- 标量参考函数（`*_scalar`）在任何架构下始终编译并可被 `test_gfx_simd` 直接调用，保证单次 `test-host` 运行即可同时执行 SIMD 与标量参考实现并逐像素对比。

---

## 4. 双架构 SIMD 微架构实现细节

### 4.1 x86_64 SSE2（`<emmintrin.h>`，纯基线 SSE2）

| 内核 | 主循环宽度 | 关键指令与快路径 | 尾部处理 |
|------|-----------|------------------|----------|
| `fill_u32` | 16 px (4×`_mm_storeu_si128`) → 4 px | `_mm_set1_epi32` + 非对齐向量写 | 0..3 px 标量循环 |
| `blit_opaque` | 16 px (4×`_mm_loadu_si128`/`_mm_storeu_si128`) → 4 px | 兼容任意字节偏移 `src` | `memcpy` 0..3 px |
| `blit_argb` | 4 px / iter | 全 0 alpha 向量快速跳过；全 255 alpha 向量直接掩码写；混合路径 `_mm_unpack{lo,hi}_epi8` + `_mm_shuffle{lo,hi}_epi16(0xFF)` 广播 alpha + `_mm_mullo_epi16` + exact `/255` + `_mm_packus_epi16` + `a==0` 掩码保留 `dst` 原值 | 0..3 px 标量循环 |
| `draw_glyph_alpha` | 4 px / iter | 读 4 字节 `a4`：`a4==0` 快速跳过（字形空白区热路径）；`a4==0xFFFFFFFF` 直接写实色向量；混合路径展开 4 字节 alpha 至两对 16-bit 向量并与预广播 `fg_u16` 混合 + `a==0` 掩码保留 `dst` 原值 | 0..3 px 标量循环 |
| `blend_const` | 4 px / iter | 循环外预计算 `src_pre = [sb*a+128, sg*a+128, sr*a+128, 0]` 与 `inv = 255-a`，循环内每像素仅 1 次 `_mm_mullo_epi16` | 0..3 px 标量循环 |

> **约束核查**：绝不使用 SSSE3（如 `pshufb`）或 SSE4.1（如 `pblendvb`），全部指令严格限定在 x86-64 ABI 基线 SSE2 内；不触碰任何浮点寄存器算术指令（`addss`/`mulps` 等）。

### 4.2 aarch64 NEON（`<arm_neon.h>`，纯 ARMv8-A 基线 NEON）

| 内核 | 主循环宽度 | 关键指令与快路径 | 尾部处理 |
|------|-----------|------------------|----------|
| `fill_u32` | 16 px (4×`vst1q_u32`) → 4 px | `vdupq_n_u32` + `vst1q_u32` | 0..3 px 标量循环 |
| `blit_opaque` | 16 px (4×`vld1q_u8`/`vst1q_u8`) → 4 px | 字节向量加载，天然支持非对齐 `src` | `memcpy` 0..3 px |
| `blit_argb` | 8 px / iter | `vld4_u8` 直接解交织为 `B/G/R/A` 四通道；`vmaxv_u8(A)==0` 跳过；`vminv_u8(A)==255` 直接替换 `A` 通道写回；混合路径 `vmull_u8`/`vmlal_u8` + exact `/255` + `vmovn_u16` + `vbsl_u8` 保留 `a==0` 原高字节 + `vst4_u8` | 0..7 px 标量循环 |
| `draw_glyph_alpha` | 8 px / iter | `vld1_u8` 读 8 字节 alpha；`vmaxv_u8(a)==0` 跳过；`vminv_u8(a)==255` 直接写实色；混合路径 `vld4_u8(dst)` + `vmull_u8`/`vmlal_u8` + `vbsl_u8` + `vst4_u8` | 0..7 px 标量循环 |
| `blend_const` | 8 px / iter | 循环外预计算 `pre_b/g/r = vdupq_n_u16(c*a+128)` 与 `inv = vdup_n_u8(255-a)`，循环内 `vld4_u8` + `vmlal_u8` + exact `/255` + `vst4_u8` | 0..7 px 标量循环 |

> **端序说明**：OS01 在 `x86_64` 与 `aarch64` 上均为小端序（Little-Endian），内存中 `uint32_t 0xAARRGGBB` 的 4 字节顺序为 `[B, G, R, A]`，对应 `vld4_u8` 的 `val[0]=B, val[1]=G, val[2]=R, val[3]=A`。在 `gfx_simd.c` 中加入 `_Static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, ...)` 静态防线。

---

## 5. 调用点接入清单

| 文件 | 函数 | 接入跨度内核 | 条件 / 降级 |
|------|------|--------------|-------------|
| `libgfx/line.c` | `gfx__hline_impl` | `gfx_simd_fill_u32` | 无条件 |
| `libgfx/line.c` | `gfx__fill_rect_impl` | `gfx_simd_fill_u32` | 每行调用 |
| `libgfx/sprite.c` | `gfx_sprite_blit` | `gfx_simd_blit_opaque` | `!use_color_key` 时每行调用 |
| `libgfx/sprite.c` | `gfx_sprite_blit_argb` | `gfx_simd_blit_argb(..., 0u)` | 每行调用 |
| `libgfx/sprite.c` | `gfx_draw_glyph_alpha` | `gfx_simd_draw_glyph_alpha(..., fg_rgb, 0u)` | 每行调用 |
| `libgfx/gfx_font.c` | `blit_a8_glyph_surface` | `gfx_simd_draw_glyph_alpha(..., rgb, 0xFF000000u)` | `s->clip.radius_px <= 0 && src_a == 255u` 时走 SIMD 快路径；圆角裁剪或半透明文本保留原标量路径 |
| `libgfx/gfx_m3_primitives.c` | `gfx_m3_fill_rect` | `gfx_simd_fill_u32` / `gfx_simd_blend_const` | `s->clip.radius_px <= 0` 时全行分别走不透明/半透明 SIMD；圆角裁剪走标量 |
| `libgfx/gfx_m3_primitives.c` | `gfx_m3_fill_rrect` | `gfx_simd_fill_u32` / `gfx_simd_blend_const` | `s->clip.radius_px <= 0` 时：中段整行（`!in_y_corner`）与顶/底圆角行的中间跨度 `[mx0, mx1)` 走 SIMD；四角抗锯齿像素与圆角裁剪保留标量 |
| `libgfx/gfx_m3_bridge.c` | `gfx_m3_blit_xrgb` | `gfx_simd_blit_opaque` | 非圆角整行及圆角行中间跨度 `[mid_x0, mid_x1)` 走 SIMD |

---

## 6. 构建与测试同步清单（含单一目标文件防重定义约束）

由于部分宿主测试和 Golden 脚本直接逐文件编译 `libgfx/*.c` 而非链接 `libgfx.a`，新增 `libgfx/gfx_simd.c` 需严格按以下清单同步，并确保**每个测试二进制仅链接唯一一份 `gfx_simd` 目标文件**，避免重复符号错误：

1. **`libgfx/Makefile`**：
   - `wildcard $(LIBGFX_DIR)/*.c` 自动纳管 `gfx_simd.c`（进入 `libgfx.a` 与 `libgfx.so`）。
   - 在 `$(BUILD_DIR)/%.o` 与 `$(BUILD_DIR)/%.pic.o` 规则依赖中补齐 `$(LIBGFX_DIR)/gfx_simd.h`。
2. **`hosttests/mk/display.mk`**：
   - 新增 `$(TEST_BLD)/libgfx_simd_production.o`（依赖 `libgfx/gfx_simd.c` 与 `libgfx/gfx_simd.h`）。
   - 为 `libgfx_line_production.o` 与 `libgfx_sprite_production.o` 补齐 `$(TESTS_DIR)/libgfx/gfx_simd.h` 依赖。
   - 将 `$(TEST_BLD)/libgfx_simd_production.o` 加入 `LINK_GROUP_gfx-libgfx-suite`。
3. **`hosttests/mk/gui.mk`**：
   - 新增 `$(GUI_HOST_DIR)/gfx_simd.o`（依赖 `libgfx/gfx_simd.c` 与 `libgfx/gfx_simd.h`）。
   - 为 `$(GUI_HOST_DIR)/gfx_m3_primitives.o` 与 `$(GUI_HOST_DIR)/gfx_font.o` 补齐 `$(TESTS_DIR)/libgfx/gfx_simd.h` 依赖。
   - 显式将 `$(GUI_HOST_DIR)/gfx_simd.o` 加入全部 6 处直接消费组/目标：
     1. `GUI_NATIVE_CORE_OBJS`
     2. `GUI_GFX_M3_OBJS`
     3. `$(TEST_BLD)/test_gfx_m3_primitives.elf`
     4. `$(TEST_BLD)/test_gfx_atlas_and_cjk.elf`
     5. `LINK_GROUP_gfx-font-ttf`
     6. `$(TEST_BLD)/test_gui_m3_widgets.elf`
   - 新增 `test_gfx_simd.elf` 与 `test-gfx-simd` 目标（链接 `$(GUI_HOST_DIR)/gfx_simd.o`、`$(GUI_HOST_DIR)/gfx_m3_primitives.o`、`$(GUI_HOST_DIR)/gfx_m3_bridge.o`、`$(GUI_HOST_DIR)/gfx_tokens.o`、`$(TEST_BLD)/libgfx_line_production.o`、`$(TEST_BLD)/libgfx_sprite_production.o`——注意**仅**链接 `$(GUI_HOST_DIR)/gfx_simd.o`，不重复链接 `libgfx_simd_production.o`）。
   - `LINK_GROUP_desktop-wm-e2e` 通过 `$(WM_GFX_M3_OBJS)` 获得唯一一份 `$(WM_HOST_DIR)/gfx_simd.o`，**不得**再追加 `libgfx_simd_production.o` 或 `$(GUI_HOST_DIR)/gfx_simd.o`。
4. **`hosttests/mk/wm.mk`**：
   - `$(WM_HOST_DIR)/gfx_%.o` 模式规则自动编译 `$(WM_HOST_DIR)/gfx_simd.o`，并为 `gfx_m3_primitives.o` / `gfx_m3_bridge.o` / `gfx_font.o` 增加 `$(TESTS_DIR)/libgfx/gfx_simd.h` 依赖。
   - 将 `$(WM_HOST_DIR)/gfx_simd.o` 加入 `WM_GFX_M3_OBJS`（`LINK_GROUP_wm-suite` 通过 `$(WM_GFX_M3_OBJS)` 获得唯一一份 `gfx_simd.o`，**不得**再追加 `libgfx_simd_production.o`）。
5. **`hosttests/mk/terminal.mk`**：
   - 将 `$(GUI_HOST_DIR)/gfx_simd.o` 加入 `LINK_GROUP_terminal-suite` 与 `LINK_GROUP_gui6e-terminal-monitor`（两者均已链接 `$(GUI_HOST_DIR)/gfx_font.o` 与 `gfx_m3_primitives.o`，**不得**再追加 `libgfx_simd_production.o`）。
6. **5 套 Golden PPM 回归脚本**：
   - `tools/tests/test_gui_gallery_golden.sh`、`test_wm_m3_golden.sh`、`test_shell_m3_golden.sh`、`test_gui6f_golden.sh`、`test_gui6g_golden.sh` 均将 `gfx_simd.c` 加入 `libgfx` 源码列表。
7. **`tools/wm-viewer/Makefile`**：
   - 将 `$(OBJ_DIR)/gfx_simd.o` 加入 `OBJS`。
8. **测试目录生成**：
   - 运行 `make regen-test-catalog` 更新 `mk/generated/test-*.mk` 注册 `test_gfx_simd`。

---

## 7. 验证与验收标准

1. **新增宿主单元测试 `hosttests/cases/test_gfx_simd.c`（`id: test_gfx_simd`，`subsystem: gui`，`tier: pr`）**：
   - 验证 `gfx_simd_backend_name()` 在 `x86_64` 主机为 `"sse2"`（或在 `aarch64` 为 `"neon"`）。
   - 验证精确 `/255` 数学公式在全部边界与代表性全量组合下的逐像素零误差（含 `0, 1, 2, 127, 128, 254, 255` 笛卡尔积 + 全 256×256 `(sr, a)` / `(dr, a)` 扫描 + PRNG 覆盖）。
   - 覆盖全部 5 个跨度内核：长度 `0, 1, 2, 3, 4, 5, 7, 8, 9, 15, 16, 17, 31, 32, 33, 63, 64, 65, 257`，以及 `dst`/`src` 指针 0/1/2/3/4/8/12 字节偏移与 `dst` 预设非零高字节（验证 `a==0` 不污染高字节）和边界哨兵（无越界写）。
   - 覆盖高层 API 端到端一致性：`gfx_fill_rect`、`gfx_sprite_blit`、`gfx_sprite_blit_argb`、`gfx_draw_glyph_alpha`、`gfx_m3_fill_rect`、`gfx_m3_fill_rrect`、`gfx_m3_blit_xrgb` 与标量结果 100% 逐像素一致。
   - **微基准对照（Microbenchmark）**：在 `test_gfx_simd` 中使用 `clock_gettime(CLOCK_MONOTONIC)` 测量 5 类热路径在典型帧尺寸（如 `640×480` 填充/拷贝/混合、字形批量绘制）下的标量 vs SIMD 吞吐（MPix/s 与加速比）并打印结构化报告（不设脆弱的硬性时间阈值以避免 CI 抖动）。
2. **反汇编静态指令验证**：
   - 对 `build/x86_64-clang/libgfx/gfx_simd.o` 运行 `llvm-objdump -d`：确认含 SSE2 向量指令（`movdqu`/`pmullw`/`punpcklbw`/`packuswb`），且无任何 AVX/SSSE3 或浮点算术指令。
   - 对 `build/aarch64-clang/libgfx/gfx_simd.o` 运行 `llvm-objdump -d`：确认 `__ARM_NEON` 实际生效（`gfx_simd_backend_name` 返回 `"neon"`），含 NEON 向量指令（`st1`/`ld4`/`st4`/`umull`/`umlal`/`xtn`），且无任何标量/向量浮点算术指令（`fadd`/`fmul`/`fdiv`）。
3. **统一工程门禁**：
   - `python3 scripts/audit_libc_api.py --audit`
   - `TMPDIR=/tmp make PROFILE=x86_64-clang check-test-catalog`
   - `test-host`（全量 GUI / display 套件 + `test_gfx_simd`）
   - `x86_64-clang` 与 `aarch64-clang` `lib`、`user`、`test-archive-audit`、`test-gui-build-audit` 及 `audit_user_pie.py`
   - 全部 5 套 23 场景 Golden PPM 回归脚本（哈希 100% 一致，零变化）
   - 双架构 QEMU E2E（`x86_64` `wm`/`terminal-wm`/`gui-desktop` 与 `aarch64` `test-aarch64-wm`/`test-aarch64-terminal-wm`）
