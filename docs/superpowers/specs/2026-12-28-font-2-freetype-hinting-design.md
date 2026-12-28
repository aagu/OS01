# FONT-2：FreeType2 Hinting 光栅化后端设计 Spec

> **日期**：2026-12-28
> **状态**：两轮评审通过（APPROVE）
> **范围**：`libgfx` TTF 后端替换（`stb_truetype` → 裁剪后的 FreeType2），不改动 `libgui`、`user/wm`、`user/wm_shell`、`user/files`、`user/packages`、`user/settings`、`user/terminal` 公共 API。

## 1. 背景与根因

100% 缩放下（GUI 标称 `14px`、TUI 标称 `16px`）换用 TTF 后字体发虚，有两个叠加因素：

1. **无 hinting（像素网格对齐）**：`libgfx/gfx_ttf_stb.c` 使用 `stb_truetype` v1.26（`stbtt_MakeGlyphBitmap`），不支持 TrueType bytecode hinting 或 auto-hint。`DejaVuSans.ttf` / `DejaVuSansMono.ttf` / `NotoSansCJK` 的 1px 细笔画容易落在两列/两行像素之间，覆盖率分散在 ~40–60%，视觉上呈灰糊状。
2. **缩放基准偏小**：`stbtt_ScaleForPixelHeight()` 按 `ascent - descent` 缩放，而标准字体工具（如 FreeType `FT_Set_Pixel_Sizes()`）按 `units_per_EM`（em 字号）缩放。对 DejaVu 字体 `(ascent - descent) / em ≈ 1.16`，因此标称 `14px` / `16px` 实际仅相当于 `~12px` / `~13.7px` em。

已排除的替代实验（效果不足）：
- 小字号（`<= 17px`）A8 `gamma = 0.72` LUT 查表：实机 QEMU 100% 缩放下无肉眼可见改善（未对齐像素网格的灰边加深仍发虚）。
- 仅调大 100% 字号（GUI `14 → 16px`、TUI `16 → 18px`）：改善有限。
- 宿主 FreeType 2.15.0（pkg-config 版本 26.7.20）对照实验使用仓库字体。14 px 的 `sans.ttf` 字母 H 顶行最大 A8 覆盖率从无 hinting 的 52 提升到自动 hinting 的 255。相同字号的 `cjk.ttf` 汉字“中”默认加载时为 116，强制自动 hinting 后为 255。这里的对照固定 em 字号，具体数值只描述本次宿主实验。

## 2. 目标与边界

- GUI 使用 `sans.ttf` 和 `cjk.ttf`，终端使用 `mono.ttf`。在 100% 缩放下改善细笔画的覆盖率，保留 A8 灰度抗锯齿。四档缩放按 em 设定字号，检查整行宽度与单元格尺寸。
- 终端只覆盖现有单格字符。`terminal_core.c` 的 `map_unicode_to_glyph` 将输入映射到 8 位字形，中文落到 `?`。16 px 下中文位图可宽达 16 px，超过 10 px 的等宽 advance。保留现有映射、回退顺序和 PSF2 应急路径，中文双宽布局留给独立任务。
- 保持公共 API、按面独立的 LRU 和字体文件替换能力。替换文件后新开 face 生效，进程默认字体在下次启动时重新加载。保留内核与用户态分层，核心光栅化使用整数定点运算。
- 首版只提供一个 FreeType 后端。HarfBuzz、LCD、彩色 Emoji、可切换渲染模式和字体子集重生成均在范围之外。

## 3. 字体与光栅化

### 3.1 实际资产与加载策略

`tools/gen_font_assets.py` 的 `opts.hinting = False` 去掉了子集提示指令。两份 DejaVu 子集含 `glyf` / `loca`，缺少 `fpgm`、`prep` 和 `cvt `。Noto Sans CJK 子集虽然名为 `cjk.ttf`，实际是 `OTTO` 容器中的 `CFF ` 轮廓。按选定 face 的表目录判断类型，忽略扩展名。

- 统一使用 `FT_LOAD_RENDER | FT_LOAD_TARGET_NORMAL | FT_LOAD_NO_BITMAP`，输出灰度轮廓。CFF 和上述三张提示表均缺失的 TrueType 额外加 `FT_LOAD_FORCE_AUTOHINT`，包括当前三份资产。仅含字形级指令的 TrueType 也按此规则走自动 hinting。
- 其余 TrueType 交给 FreeType 默认选择，启用原生字节码解释器。用含有效程序的已知字体验证原生路径。加载策略在 face 创建时确定，等宽探测和光栅化使用相同策略。
- 支持 Unicode SFNT TrueType、OpenType CFF 和包含这些轮廓的 TTC。保留 `validate_sfnt_bounds` 对目录、表偏移和长度的校验，单字体只接受索引 0。拒绝超出 TTC 数量或 16 位面索引范围的值，避免高位被解释为命名实例。

### 3.2 私有接口与错误处理

将 `gfx_ttf_stb.h` 改名为 `gfx_ttf_backend.h`，用 `gfx_ttf_ft.c` 实现六个隐藏入口。每个 backend 独占 `FT_Library` 和 `FT_Face`。调用方串行访问同一 face 和进程默认字体，尺寸、slot 与 LRU 共享这一约束。

| 接口 | 契约 |
|---|---|
| `create` | 校验文件大小和索引后调用 `FT_Init_FreeType`、`FT_New_Memory_Face`、`FT_Select_Charmap(FT_ENCODING_UNICODE)`。要求可缩放轮廓和正数且可用 `int32_t` 表示的字形数。任一步失败逆序清理，返回 NULL。 |
| `destroy` | 先 `FT_Done_Face`，再 `FT_Done_FreeType`，最后由 `gfx_font.c` 释放原始文件映射或缓冲区。 |
| `num_glyphs` / `find_glyph` | 返回校验后的字形数和 `FT_Get_Char_Index` 结果。缺字返回 0，沿用现有回退顺序。 |
| `vmetrics` | 私有返回值改为 `bool`，成功后一次性写入全部请求的度量。失败由 `gfx_font_get_metrics` 走现有无 face 分支，填写完整备用度量并返回 false。 |
| `rasterize` | 先清零输出，拒绝无效 gid，加载失败或分配失败返回 false。调用方沿用 tofu 视图，失败结果不入缓存。 |

- 两个尺寸相关入口共用 `FT_Set_Pixel_Sizes(face, 0, px)`，沿用 `gfx_font.c` 的字号钳制。更换字号之前清空 `last_pixel_height`，成功后才记录，失败后重试必须重新设置。保留 256 桶和 `(pixel_height, codepoint)` 键。
- 用宽整数按 26.6 最近整数舍入，半值远离零。令 `a`、`d`、`h` 分别为 `ascender`、`descender`、`height` 的舍入值。取 `line_height = max(1, px, h, a - d)`，`line_gap = line_height - (a - d)`。校验符号和输出字段范围后再窄化。14 px 的 sans 实测为 13、−4、16，安全行高为 17。
- 用同一加载策略探测 M、i、0。缺少任一字符或三个 advance 不全相等时 `advance_mono = 0`，相同且为正时取共同值。实际加载错误或数值溢出按度量失败处理。
- 从 slot 读取 `bitmap_left`、`bitmap_top` 和舍入后的 `advance.x`。检查 bearing 可表示为 `int16_t`、advance 可表示为 `uint16_t`。空白字形成功返回 NULL 位图、零尺寸和有效 advance。
- 非空位图只接受 `FT_PIXEL_MODE_GRAY`、256 级、有效 buffer，宽和高各不超过 `GFX_FONT_MAX_GLYPH_DIM`（256）。用宽整数检查 `abs(pitch) >= width`、行偏移和 `width * rows` 可表示。按 FreeType 的有符号行步长从逻辑顶行向下复制，每行只取 width 字节。LRU 独占紧凑 A8 副本，下一次加载可覆盖 slot。

### 3.3 布局与终端单元格

GUI 测量和绘制共用同一 advance，基线按主字体度量定位。检查混排的实际墨迹边界，必要时调整控件内边距、行高或字号。重点复核 Files、Packages、Settings、wm_shell 和 WM 标题栏。

终端在每个缩放档首次初始化时扫描 `mono.ttf` 的可打印 ASCII（0x20–0x7e）。实测 16 px 下 #、%、&、_ 有非零像素超出原单格。以原单格横向区间 `[0, advance_mono)` 和基线相对纵向区间 `[-ascender, line_height - ascender)` 为起点，沿用现有零 advance 回退宽度。逐个合并非空位图的 `[bearing_x, bearing_x + width)` 和 `[-bearing_y, height - bearing_y)`，立即消费视图。用合并区间的跨度作为宽高，负的左端点和上端点分别取反作为横向起点和新 ascender。扫描失败或结果超出终端支持范围时走原字体初始化失败路径。

`terminal_render.c` 和 `terminal_wm_render.c` 共用这个横向起点、基线和单格裁剪。光标、选区、窗口尺寸与脏区使用同一组宽高。扫描只在初始化时执行，PSF2 横向起点为 0。

## 4. 配方、构建与发布

### 4.1 依赖

在 `os01-packages` 新增 FreeType 2.15.0 配方，固定上游来源和摘要，按 `config/packages.lock` 锁定配方提交及双架构输出。沿用 lz4 的双域模式，提供 `freetype-dev`（target，依赖 `libc-dev`）与 `freetype-host`（host），均包含对应头文件和静态归档。两者使用相同模块配置。目标归档使用 `-fPIC`，供共享库和静态 PIE 共用。

- 编译 base、sfnt、truetype、cff、psaux、psnames、pshinter、autofit、smooth 及其必要支持代码。启用 TrueType 解释器和 `AF_CONFIG_OPTION_CJK`。关闭独立 Type1、BDF、PCF、SVG、LZW、zlib、bzip2、libpng、brotli、HarfBuzz、WOFF2 和环境属性。
- 目标使用内存 face，关闭文件流支持。由配方适配 OS01 libc 的分配、内存和字符串接口，核对全部未定义符号及编译器辅助调用。保留现有 libm 链接契约，检查光栅化路径无浮点运算。
- 从顶层通过 `$(PKG_STAMP_DIR)/freetype.stamp` 物化锁定输出，优先使用候选或缓存，源码构建传 `PACKAGES_DIR=<os01-packages 路径>`。依赖缺失直接报错。SDK 仍只依赖内核头和 libc，避免依赖最终 sysroot。
- 采用 FTL。由配方携带上游许可和署名，随 `libgfx` staging 放入 sysroot 的 `usr/share/licenses/freetype/`。在 `config/packages/libgui/recipe.json` 的文件清单和 `license_files` 登记并更新版本修订号，核对镜像中的许可和署名。

### 4.2 目标链接与增量构建

- `mk/components/sysroot.mk` 给 `libgfx-install.stamp` 增加包前置依赖，把锁定输出摘要、头文件、归档和构建配置纳入输入键。直接使用 `$(PKG_PKG_ROOT)/freetype/freetype-dev`，无需公开 FreeType 头文件。更新编译键、链接依赖和 staging manifest，确保更换依赖后普通对象、PIC 对象及两份库都重建。
- 删除旧后端源文件，确保 `libgfx/Makefile` 通配只选中一份实现。普通和 PIC 路径分别用目标链接器 `-r` 将后端对象与完整 FreeType 归档合成一个可重定位对象，再用目标 objcopy 只保留六个隐藏后端入口为全局定义，局部化其他定义，保留外部 libc 引用。原始后端对象从最终成员列表剔除。
- 将合成对象纳入 `.libgfx_objlist.stamp` 和静态归档审计。共享库使用对应 PIC 合成对象，保留 `-z defs`。静态消费者只需 `-lgfx` 和已有系统库。用 `nm -g` 检查静态归档的外部定义及未解析引用，用 `readelf --dyn-syms` 检查共享库。两者均不得暴露 FreeType 符号，公共导出与迁移前一致。

### 4.3 宿主入口

宿主统一使用锁定的 `$(PKG_PKG_ROOT)/freetype/freetype-host`，通过顶层物化后传入宿主子构建和独立工具。显式指定头目录和归档路径，禁止隐式使用系统 FreeType 或目标归档。将锁定摘要、头文件、归档及编译参数纳入宿主对象和链接依赖。

同步更新 `hosttests/mk/{gui,wm,terminal}.mk` 的对象、链接组和独立规则，以及 `tools/wm-viewer/Makefile` 和五个黄金图脚本。保留 `OS01_HOST_FONT_DIR`，归档放在引用对象之后。独立入口缺少宿主包时调用顶层物化目标。检查增量构建中旧 stb 对象和旧二进制不会被复用。

## 5. 验收

1. **后端与资产**。运行 `make check-fonts`，扩展 `test_gfx_font_ttf` 和 `test_gfx_atlas_and_cjk`。用固定输入验证三份资产、OTF、含不同字形的多面 TTC、越界索引、截断表、错误 cmap、缺字、空白、负 pitch、行填充、超限尺寸和窄化失败。注入设字号、探测、加载及分配失败，检查返回值、完整输出、资源释放、同字号重试和 LRU。交替请求 14、28、14 px，核对缓存命中与跨字号结果。
2. **实际 hinting**。用锁定宿主库直接渲染参考位图，逐像素比对后端 A8、bearing 和 advance。对 `sans.ttf` 的 H（14 px）、`mono.ttf` 的 H（16 px）和 `cjk.ttf` 的“中”（14 px）分别比较同字号 `FT_LOAD_NO_HINTING` 与生产 flags，要求顶行最大覆盖率提高且达到 255。另用含原生字节码的固定测试字体，选择原生与强制自动结果不同的字形，验证后端匹配原生结果。记录字体摘要、库版本、flags 和输出。
3. **缩放与布局**。GUI body 按 14/18/21/28 px，终端按 16/20/24/32 px 检查整行宽度和单格宽高逐档增加。测量与绘制的总 advance 一致。两条终端路径逐字符对照 A8 混合结果，覆盖相邻格、边缘、缩放切换、光标和脏区，确保无墨迹丢失或越格。保留 `test_terminal_suite` 的 PSF2 与输入映射回归。
4. **构建与审计**。新工作树先运行 `make lib` 再运行 `make test-host`。双 profile 分别运行 `make PROFILE=<profile> lib`、`test-static` 和 `test-user-pie`，再对 `libgfx.so` 和静态链接探针检查符号、依赖和重定位。探针实际调用字体 API，链接行不加 `-lfreetype`。比较干净构建、旧树升级、包更新和无变化重建的产物与依赖。检查目标归档与共享库实际体积及浮点指令。
5. **黄金图**。先确认宿主后端与参考位图一致，再运行 `tools/tests/test_{gui_gallery,wm_m3,shell_m3,gui6f,gui6g}_golden.sh` 对应的五个脚本。保存新旧 PPM，逐场景检查文字基线、换行、截断、按钮和列表。只对确认的变化执行 `--update`，再无参数复跑，核对 `tests/golden/gui6{a,b,d,f,g}/` 清单。
6. **QEMU**。在 x86_64 运行 `make PROFILE=x86_64-clang IMAGE_SET=compat run`，检查四档 GUI 和终端原尺寸截图，重点对照 100% 的细笔画。用相同 512 MiB 配置对比迁移前后四个终端实例的内存占用，反复切换字号并关闭，检查无 OOM、持续增长或异常退出。aarch64 运行 `make PROFILE=aarch64-clang test-aarch64 MODE=smp` 做引导冒烟，另在目标用户态运行字体探针，核对三份资产的 A8 与宿主参考结果。
