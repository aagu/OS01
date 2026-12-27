# FONT-1: OS01 矢量字体加载架构重构实施计划（Plan）

## 1. 实施概览与分支约定
- **前置基准**：`master @ 97b9c72`；已批准 Spec：`docs/superpowers/specs/2026-12-27-ttf-font-redesign-design.md`。
- **工作分支**：`feat/ttf-font-redesign`
- **Git 提交作者**：`user.name = aagu`，`user.email = aaguisme@gmail.com`
- **提交拆分原则**：拆分为 **4 个严格垂直切片**（Phase 1–4，对应 4 个独立可编译、可全量单测、可黄金回归、可回滚的 Commit；避免纯设计或纯测试阶段）。每个阶段新增/修改宿主测试后均同步运行 `make regen-test-catalog` 并更新 `config/test-scenarios.json`，保证 `check-test-catalog` 与 `check-scenarios` 在每一笔 Commit 上独立通过。

## 2. 分阶段实施计划（Phase 1–4）

### Phase 1（Commit 1）：磁盘 TTF 资产管线、`fonts` 包接线与死代码清理

- **目标**：在不改变现有运行时字体加载路径的前提下，建立 `assets/fonts/` 确定性 TTF 资产、离线校验门禁 `check-fonts`、`ospkg` `fonts` 包与双架构 rootfs 接线，并删除死代码 `tools/wm-viewer/wm_viewer_font.h`。
- **修改/新增文件**：
  - 新增 `tools/gen_font_assets.py`：
    - `--generate`：从宿主机上游字体（`DejaVuSans.ttf`、`DejaVuSansMono.ttf`、`NotoSansCJK-Regular.ttc`）通过 `fontTools` 确定性生成 `assets/fonts/{sans,mono,cjk}.ttf`（其中 `cjk.ttf` 覆盖 GUI-6A/6D 全部 UI 字符 + 3,500 常用简体汉字 + 全角标点，与既有中文 UI 用字 100% 重合），并输出 `assets/fonts/manifest.sha256`。
    - `--check`：纯标准库（无 Pillow / `fontTools` 依赖）校验 `assets/fonts/` 中 `.ttf` 魔数、体积上限与 SHA-256。
  - 新增 `assets/fonts/{sans,mono,cjk}.ttf`、`assets/fonts/LICENSE`、`assets/fonts/CREDITS.md`、`assets/fonts/manifest.sha256`。
  - 新增 `config/packages/fonts/recipe.json`（`"name": "fonts"`, `"domain": "runtime"`, `"type": "config"`, `"depends": []`，安装 3 个 `.ttf` 至 `/usr/share/fonts/` 与许可至 `/usr/share/licenses/fonts/LICENSE`）。
  - `config/packages/libgui/recipe.json`：`"depends"` 追加 `"fonts"`。
  - `config/rootfs.mk`：新增 `OS01_FONTS_DIR ?= $(OS01_ROOT)/assets/fonts` 与 `/usr/share/fonts/{sans,mono,cjk}.ttf`、`/usr/share/licenses/fonts/LICENSE` 文件项。
  - `mk/components/image.mk`（lines 306–312）：将 `$(OS01_FONTS_DIR)/{sans,mono,cjk}.ttf` 与 `LICENSE` 加入 `ROOTFS_MANIFEST_DEPS`，保证传统/testd manifest 路径增量重建有效。
  - `mk/components/test-host.mk`（lines 28–32）：将 `check-gfont` 替换为 `check-fonts`（运行 `python3 tools/gen_font_assets.py --check`）。
  - 删除 `tools/wm-viewer/wm_viewer_font.h`（195 KB 死代码），同步从 `tools/wm-viewer/Makefile:90` 移除其依赖。
- **阶段验收**：
  - `make PROFILE=x86_64-clang check-fonts` 通过；
  - `tools/pkg/` 配方校验与 `base` image-set 的 `check-image-budget` 零回归；
  - `tools/wm-viewer` 宿主机编译通过。

### Phase 2（Commit 2）：`libgfx` 统一 TTF 矢量引擎、`gfx_cjk_font` 切换与黄金基线同步

- **目标**：在 `libgfx` 内建成单 TU 隔离的 `stb_truetype` 矢量光栅化引擎（`gfx_font.{h,c}`），切换 `libgfx/gfx_cjk_font.c` 至按需加载 `sans.ttf` + `cjk.ttf`，彻底删除 `gfx_ascii_font_data.h` 与 `gfx_cjk_font_data.h`（减少 74.2 KiB `.rodata` / 527 KB 源码），并同步更新 3 套黄金 PPM 脚本与基线，确保本 Commit 独立通过全部黄金回归。
- **修改/新增文件**：
  - 新增 `libgfx/thirdparty/stb_truetype.h` 与 `libgfx/thirdparty/LICENSE.stb_truetype`（注明上游版本与 SHA-256）。
  - 新增 `libgfx/gfx_ttf_stb.c`：
    - 定义 `STBTT_STATIC`、`STB_TRUETYPE_IMPLEMENTATION`，映射 `floor/ceil/sqrt/fabs/fmod` 至 OS01 `<math.h>`，提供 `static` 轻量 `cos`/`acos`/`pow` 辅助，禁用 `STBTT_assert` 生产中止，确保导出 **0 个 `stbtt_*` 符号**。
  - 新增 `libgfx/gfx_font.h` 与 `libgfx/gfx_font.c`：
    - 显式 `#include <sys/stat.h>`（声明 `access()` 与 `fstat()`）；
    - 实现路径解析（绝对路径 → `gfx_font_set_search_dir()` → `OS01_FONT_DIR` → `/usr/share/fonts` → `OS01_HOST_FONT_DIR`）；
    - 实现 `open` + `fstat` + `mmap(PROT_READ, MAP_PRIVATE, fd, 0)`（立即 `close(fd)`，`MAP_FAILED` 时回退 `malloc`+`read`）+ `stbtt_GetFontOffsetForIndex` / `stbtt_InitFont` 完整性校验；
    - 实现 `(pixel_height, codepoint)` 256 桶哈希 + 定容 LRU 位图缓存（默认 256 KiB，最小 4 KiB，单字形上限 256×256），绘制路径严格遵守单码点即取即混契约；
    - 实现 `gfx_font_default(SANS/CJK/MONO)` 单例懒加载、`gfx_font_default_reset_for_test()`、`gfx_utf8_decode()`、`gfx_font_draw_text()`、`gfx_font_measure_text()` 与缺失字体 Tofu 安全降级。
  - 修改 `libgfx/Makefile`：
    - 移除 `LIBGFX_ARCH_CFLAGS` 中已过时的 `$(filter -mgeneral-regs-only,...)`；
    - `$(SHARED)` 链接追加 `$(STAGING_DIR)/libc/usr/lib/libm.so`；
    - `install:`（line 137）拷贝列表追加 `$(LIBGFX_DIR)/gfx_font.h`。
  - 静态 `libgfx.a` 消费方补齐 `-lm`：更新 `user/doom_testctl/app.mk`、`user/usb_hid_probe/app.mk`（`APP_LDLIBS := -lgfx -lm`），并全量核查 `user/*/app.mk` 无遗漏。
  - 重构 `libgfx/gfx_cjk_font.c` 委托 `gfx_font` 渲染（`gfx_cjk_atlas_bytes()` 返回 `0u`）；删除 `libgfx/generated/gfx_ascii_font_data.h`、`libgfx/generated/gfx_cjk_font_data.h` 与 `tools/gen_cjk_atlas.py`。
  - 更新宿主机测试与工具构建：
    - `hosttests/mk/gui.mk`：`GUI_GFX_M3_OBJS`、`test_gfx_atlas_and_cjk.elf`、`test_gui_m3_widgets.elf` 补入 `gfx_font.o`/`gfx_ttf_stb.o`/`-lm`/`-DOS01_HOST_FONT_DIR`，并新增 `LINK_CFLAGS_gfx-font-ttf`、`LINK_GROUP_gfx-font-ttf`、`LINK_LDFLAGS_gfx-font-ttf` 供新单测链接；
    - `hosttests/mk/wm.mk`：`WM_GFX_M3_OBJS` 补入 `gfx_font.o`/`gfx_ttf_stb.o`，`LINK_LDFLAGS_wm-suite` 追加 `-lm`；
    - `tools/wm-viewer/Makefile`：补入 `gfx_font.o`/`gfx_ttf_stb.o`/`-lm`/`-DOS01_HOST_FONT_DIR`；
    - `tools/tests/test_wm_m3_golden.sh`、`tools/tests/test_shell_m3_golden.sh`、`tools/tests/test_gui_gallery_golden.sh`：编译链追加 `gfx_font.c`、`gfx_ttf_stb.c`、`-lm` 与 `-DOS01_HOST_FONT_DIR=\"${ROOT}/assets/fonts\"`，执行 `--update` 刷新 `tests/golden/{gui6a,gui6b,gui6d}/manifest.sha256` 并目视抽检生成的 PPM 图像。
  - 新增 `hosttests/cases/test_gfx_font_ttf.c`（声明 `link: gfx-font-ttf`），在 `config/test-scenarios.json` 注册对应场景，更新 `hosttests/cases/test_gfx_atlas_and_cjk.c` 断言（验证 `gfx_cjk_atlas_bytes() == 0u`、`gfx_cjk_glyph_count() >= 500u`、多字号宽度严格递增、中文非零像素渲染），运行 `make regen-test-catalog`。
- **阶段验收**：
  - 双架构（`x86_64-clang` 与 `aarch64-clang`）执行 `llvm-nm -D build/<profile>/libgfx/lib/libgfx.so | grep stbtt` 输出为空，`llvm-readelf -d` 确认 `DT_NEEDED` 仅含 `/lib/libc.so` 与 `/lib/libm.so`；
  - `make PROFILE=x86_64-clang check-test-catalog check-scenarios test-host-case CASE=test_gfx_font_ttf`、`test_gfx_atlas_and_cjk`、`test_wm_suite` 全部通过；
  - 3 套黄金测试脚本（`test_gui_gallery_golden.sh`、`test_wm_m3_golden.sh`、`test_shell_m3_golden.sh`）校验通过；
  - 双架构（`x86_64-clang` & `aarch64-clang`）编译 `lib`、`wm.elf`、`wm_shell.elf`、`doom_testctl.elf`、`usb_hid_probe.elf` 通过。

### Phase 3（Commit 3）：`libgui` 全面迁移至 `gfx_font` 并删除 2.7 MB `font_builtin.c`

- **目标**：彻底移除 `libgui/src/font_builtin.c`（448.2 KiB `.rodata` / 29,145 行），将 `libgui` 全部字号角色与外部字体加载统一至 `libgfx` TTF 引擎，同时保持 `gui_resource.h` 公共 ABI 与历史 `.gfont` v1 兼容。
- **修改/新增文件**：
  - 删除 `libgui/src/font_builtin.c` 与 `tools/gen_gfont.py`；从 `libgui/Makefile` 与 `hosttests/mk/gui.mk`（`GUI_NATIVE_CORE_OBJS`）移除 `font_builtin.c`/`.o`（补入 `gfx_font.o`/`gfx_ttf_stb.o`）。
  - 修改 `libgui/internal/gui_font_private.h`：移除 `g_gui_builtin_fonts*`、`gui_builtin_glyph_t`、`gui_builtin_font_t`、`gui_font_get_builtin*`，新增 `gui_font_metrics_t` 与 `gui_font_get_metrics()` / `gui_font_get_metrics_scaled()`。
  - 修改 `libgui/src/font.c`：
    - 实现 `gui_font_get_metrics_scaled()`（按 5 档基础字号 `24/20/16/14/12` 与 `gui_dp_to_px` 查 `gfx_font_get_metrics()`，缺失时使用确定性整数度量）；
    - `gui_font_load_file()` 按魔数自动分发 TTF/OTF/TTC（走 `gfx_font_face_open()`）与 `"GFNT"`（保留只读 `.gfont` v1 加载器）；
    - `gui_font_lookup_glyph_scaled()` 按 `sans.ttf` → `fallback` → `cjk.ttf` → Tofu 链查找；
    - `gui_builtin_ascii_glyph_scaled()` 改为薄封装委托 `gfx_font_get_glyph()`。
  - 迁移全部内部度量调用点：`libgui/src/layout.c:287`、`libgui/src/render.c:209,328`、`hosttests/mock/gui_native_fixture.c:573`、`hosttests/cases/test_gui_integration_suite.c:402`。
  - 修改 `hosttests/mock/gui_test_runtime.c`：
    - `__wrap_mmap` 对只读常规文件 `MAP_PRIVATE`（`fd >= 0 && prot == PROT_READ && (flags & MAP_PRIVATE)`）直接透传 `__real_mmap` 并记录映射区以便 `__wrap_munmap` 同步透传，避免干扰帧缓冲/表面/内存池的 `g_gui_test_counts.mmap` 与 `g_gui_test_fail_mmap_n` 注入；
    - `hosttests/mock/gui_native_fixture.c` teardown 调用 `gfx_font_default_reset_for_test()`。
  - 扩展 `hosttests/cases/test_gui_integration_suite.c` 与 `hosttests/cases/test_gui_platform.c`：覆盖 TTF 与 `.gfont` v1 双格式加载、5 档字号随 `scale_pct` 严格递增及 OOM 故障注入隔离测试。
- **阶段验收**：
  - `make PROFILE=x86_64-clang check-test-catalog check-scenarios test-gui-host` 全量通过；
  - 双架构（`x86_64-clang` & `aarch64-clang`）构建 `lib` + `user`，确认 `libgui.so` 体积减少约 448 KiB，且 `audit_user_pie.py` 与 `test-archive-audit` 通过。

### Phase 4（Commit 4）：`user/terminal` 等宽 TTF 渲染升级、PSF2 裁剪与全量双架构 QEMU E2E 验收

- **目标**：将 `/bin/terminal` 切换至 `/usr/share/fonts/mono.ttf` 按需 A8 抗锯齿渲染，删除 `10x20`/`12x24`/`16x32` 三份内嵌 PSF2（仅按 `CONFIG_TERM_EMBED_FALLBACK ?= 1` 保留 1 份 2.0 KiB 8×16 应急兜底），并完成全量工程门禁与双架构 QEMU E2E 回归验证。
- **修改/新增文件**：
  - 重构 `user/terminal/terminal_fonts.{h,c}`：定义 `term_font_t`、`term_font_for_scale()`、`term_font_from_psf2()`；默认加载 `gfx_font_default(GFX_FONT_FAMILY_MONO)` 并按 `scale_pct` 计算等宽单元格尺寸；缺失 `mono.ttf` 且 `CONFIG_TERM_EMBED_FALLBACK=1` 时回退内嵌 8×16 PSF2。
  - 更新 `user/terminal/terminal_render.{h,c}`：接受 `const term_font_t *`，TTF 模式使用 `gfx_fill_rect` + `gfx_draw_glyph_alpha()`，PSF2 应急模式保持 `gfx_draw_glyph()`。
  - 更新 `user/terminal/terminal_wm_render.{h,c}`：接受 `const term_font_t *`，TTF 模式以纯整数 Alpha 混合写入 `shadow` 缓冲。
  - 更新 `user/terminal/terminal_display.{h,c}`、`user/terminal/terminal.c`、`user/terminal/terminal_wm.c`：将 `const psf2_t *` 字段与参数统一迁移至 `const term_font_t *`。
  - 删除 `user/terminal/terminal_font_{10x20,12x24,16x32}.psf` 与 `tools/gen_term_fonts.py`；精简 `user/terminal/app.mk`（仅在 `CONFIG_TERM_EMBED_FALLBACK=1` 时链接 `terminal_font.o`）。
  - 更新 `hosttests/mk/terminal.mk`（加入 `gfx_font.o`、`gfx_ttf_stb.o`、`-lm`、`-DOS01_HOST_FONT_DIR`）与 `hosttests/cases/test_terminal_suite.c`（用 `term_font_from_psf2()` 包装合成 `psf2_t` 测试并新增 `mono.ttf` 渲染/缩放/降级断言）。
- **全量最终验收门禁**：
  1. `python3 scripts/audit_libc_api.py --audit`
  2. `make PROFILE=x86_64-clang check-fonts check-test-catalog check-scenarios test-host HOST_TEST_JOBS=4`
  3. 3 套黄金测试：`tools/tests/test_gui_gallery_golden.sh`、`tools/tests/test_wm_m3_golden.sh`、`tools/tests/test_shell_m3_golden.sh`
  4. 双架构（`x86_64-clang` & `aarch64-clang`）构建 `lib` + `user`（验证 `CONFIG_TERM_EMBED_FALLBACK=1` 与 `0`）+ `audit_user_pie.py` + `test-archive-audit` + `llvm-nm -D libgfx.so` 零 `stbtt_*` 导出检查
  5. `check-image-budget` 确认 `base` 镜像零回归
  6. 双架构无头 QEMU E2E：`terminal-wm` 与 `gui-desktop` 套件通过
