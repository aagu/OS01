# DISP-1B：`libgfx` 双架构 SIMD 2D 光栅化加速实施计划

> **状态**：Approved（Subagent 评审通过）
> **日期**：2026-12-29
> **关联规范**：`docs/superpowers/specs/2026-12-29-disp-1b-libgfx-simd-design.md`（Approved）
> **分支**：`feat/disp-1b`（基于 `master` `22c8ca0`）

---

## 里程碑与提交拆分（5 个原子且可独立构建通过的提交）

### Commit 1：`docs(disp-1b): add libgfx dual-arch SIMD rasterization spec and implementation plan`
- 新增 `docs/superpowers/specs/2026-12-29-disp-1b-libgfx-simd-design.md`
- 新增 `docs/superpowers/plans/2026-12-29-disp-1b-libgfx-simd.md`

### Commit 2：`libgfx(simd): add SSE2/NEON span kernels with bit-exact scalar references`
- 新增 `libgfx/gfx_simd.h`（私有内部头文件，不安装至 sysroot）：声明 `gfx_simd_backend_name` 与 5 组 SIMD/标量跨度接口（`fill_u32`、`blit_opaque`、`blit_argb`、`draw_glyph_alpha`、`blend_const`）。
- 新增 `libgfx/gfx_simd.c`：
  - 小端序 `_Static_assert`。
  - 5 个标量参考实现（`*_scalar`，始终编译供单测等价校验与微基准对照）。
  - `x86_64` 基线 SSE2 实现（`<emmintrin.h>`，零 SSSE3/SSE4/AVX/FP 指令）：
    - `fill_u32` / `blit_opaque`：16 px 展开 → 4 px → 标量/`memcpy` 尾。
    - `blit_argb` / `draw_glyph_alpha`：4 px/iter，全 0 alpha 快跳、全 255 alpha 直写、精确 16-bit `(x + (x >> 8)) >> 8` 混合、`a == 0` 掩码保留 `dst` 原高字节。
    - `blend_const`：循环外预计算 `src*a+128` 与 `255-a`，循环内 4 px/iter 单次乘法。
  - `aarch64` 基线 NEON 实现（`<arm_neon.h>`，零 FP 指令）：
    - `fill_u32` / `blit_opaque`：16 px 展开 → 4 px → 标量/`memcpy` 尾。
    - `blit_argb` / `draw_glyph_alpha` / `blend_const`：8 px/iter，`vld4_u8` / `vst4_u8` 四通道解交织，`vmaxv_u8`/`vminv_u8` 快路径，`vmull_u8`/`vmlal_u8` + 精确 16-bit `/255` + `vbsl_u8` 保留 `a == 0` 原高字节。
- 更新 `libgfx/Makefile`：`$(BUILD_DIR)/%.o` 与 `%.pic.o` 增加 `$(LIBGFX_DIR)/gfx_simd.h` 依赖。

### Commit 3：`libgfx: wire 2D rasterization hot paths to SIMD span kernels and sync build wiring`
- 5 个 `libgfx` 调用点接入：
  - `libgfx/line.c`：`gfx__hline_impl`、`gfx__fill_rect_impl` 接入 `gfx_simd_fill_u32`。
  - `libgfx/sprite.c`：`gfx_sprite_blit`（`!use_color_key`）接入 `gfx_simd_blit_opaque`；`gfx_sprite_blit_argb` 接入 `gfx_simd_blit_argb(..., 0u)`；`gfx_draw_glyph_alpha` 接入 `gfx_simd_draw_glyph_alpha(..., fg_rgb, 0u)`。
  - `libgfx/gfx_font.c`：`blit_a8_glyph_surface` 在 `s->clip.radius_px <= 0 && src_a == 255u` 时接入 `gfx_simd_draw_glyph_alpha(..., rgb, 0xFF000000u)`。
  - `libgfx/gfx_m3_primitives.c`：`gfx_m3_fill_rect` 与 `gfx_m3_fill_rrect` 在 `s->clip.radius_px <= 0` 的中段整行与顶/底中间跨度接入 `gfx_simd_fill_u32`（`alpha == 255`）与 `gfx_simd_blend_const(..., 0xFF000000u)`（`0 < alpha < 255`）。
  - `libgfx/gfx_m3_bridge.c`：`gfx_m3_blit_xrgb` 的非圆角行与圆角行中间跨度接入 `gfx_simd_blit_opaque`。
- 同步全部既有直接编译 `libgfx/*.c` 的构建规则（严格遵守单目标文件防重定义，保证本提交独立可编可测）：
  - `hosttests/mk/display.mk`：新增 `libgfx_simd_production.o`，加入 `LINK_GROUP_gfx-libgfx-suite`，为 `libgfx_line_production.o`/`libgfx_sprite_production.o` 补齐 `gfx_simd.h` 依赖。
  - `hosttests/mk/gui.mk`：新增 `$(GUI_HOST_DIR)/gfx_simd.o`，为 `$(GUI_HOST_DIR)/gfx_m3_primitives.o` 与 `$(GUI_HOST_DIR)/gfx_font.o` 补齐 `$(TESTS_DIR)/libgfx/gfx_simd.h` 依赖，并将 `$(GUI_HOST_DIR)/gfx_simd.o` 加入全部 6 处既有消费组/目标（`GUI_NATIVE_CORE_OBJS`、`GUI_GFX_M3_OBJS`、`test_gfx_m3_primitives.elf`、`test_gfx_atlas_and_cjk.elf`、`LINK_GROUP_gfx-font-ttf`、`test_gui_m3_widgets.elf`）。
  - `hosttests/mk/wm.mk`：将 `$(WM_HOST_DIR)/gfx_simd.o` 加入 `WM_GFX_M3_OBJS`，补齐 `gfx_simd.h` 依赖。
  - `hosttests/mk/terminal.mk`：将 `$(GUI_HOST_DIR)/gfx_simd.o` 加入 `LINK_GROUP_terminal-suite` 与 `LINK_GROUP_gui6e-terminal-monitor`。
  - `tools/tests/test_{gui_gallery,wm_m3,shell_m3,gui6f,gui6g}_golden.sh`：将 `gfx_simd.c` 加入 `libgfx` 源码列表。
  - `tools/wm-viewer/Makefile`：将 `$(OBJ_DIR)/gfx_simd.o` 加入 `OBJS`。

### Commit 4：`test(disp-1b): add test_gfx_simd bit-exact equivalence and microbenchmark suite`
- 新增 `hosttests/cases/test_gfx_simd.c`（`@os01-test`，`id: test_gfx_simd`，`subsystem: gui`，`tier: pr`）：
  - 后端名称断言（`x86_64` → `"sse2"`，`aarch64` → `"neon"`）。
  - 精确 `/255` 数学公式全边界 + 全 256×256 扫描校验。
  - 5 个跨度内核覆盖长度 `0..257`、源/目标非对齐字节偏移、非零目标高字节保持、越界哨兵检查。
  - 7 个高层 `libgfx` API 端到端一致性校验（对比纯标量参考结果）。
  - `CLOCK_MONOTONIC` 微基准输出（标量 vs SIMD MPix/s 与加速比）。
- 在 `hosttests/mk/gui.mk` 新增 `$(GUI_HOST_DIR)/gfx_m3_bridge.o` 编译规则、`$(TEST_BLD)/test_gfx_simd.elf`（仅链接唯一一份 `$(GUI_HOST_DIR)/gfx_simd.o`）及 `test-gfx-simd` 目标。
- 运行 `TMPDIR=/tmp make PROFILE=x86_64-clang regen-test-catalog` 更新 `mk/generated/test-*.mk`。

### Commit 5：`docs(roadmap): mark DISP-1B complete and record dual-arch verification`
- 更新 `docs/roadmap.md`（将 `DISP-1B` 标记为已完成，更新 `DISP-1` 未完成计数为 0）及 `docs/gui/gui.md` / `docs/changelog.md` 记录本次实施、反汇编验证、微基准数据与全套门禁验收结果。

---

## 验收执行清单

1. `python3 scripts/audit_libc_api.py --audit`
2. `TMPDIR=/tmp make PROFILE=x86_64-clang check-test-catalog`
3. 宿主测试：`test_gfx_simd` + 全量 GUI / display / wm / terminal 宿主测试套件
4. 双架构构建与静态审计：
   - `x86_64-clang`：`lib`、`user`、`test-archive-audit`、`test-gui-build-audit`、`audit_user_pie.py`
   - `aarch64-clang`：`lib`、`user`、`test-archive-audit`、`audit_user_pie.py`
   - `llvm-objdump -d` 验证 `x86_64` SSE2 与 `aarch64` NEON 向量指令且零浮点指令
5. 5 套 23 场景 Golden PPM 回归（`test_gui_gallery_golden.sh`、`test_wm_m3_golden.sh`、`test_shell_m3_golden.sh`、`test_gui6f_golden.sh`、`test_gui6g_golden.sh`）哈希 100% 一致
6. 双架构 QEMU E2E（`x86_64` `wm`/`terminal-wm`/`gui-desktop` 与 `aarch64` `test-aarch64-wm`/`test-aarch64-terminal-wm`）
7. 导出 `git format-patch` 归档与 `APPLY.md`。
