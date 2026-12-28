# FONT-2：FreeType2 Hinting 光栅化后端实现 Plan

> **日期**：2026-12-28
> **状态**：三轮评审通过（APPROVE）
> **规格基准**：[`docs/superpowers/specs/2026-12-28-font-2-freetype-hinting-design.md`](../specs/2026-12-28-font-2-freetype-hinting-design.md)（两轮评审通过，APPROVE）
> **目标**：用最小裁剪 FreeType2（`2.15.0`，`os01-packages` 双域包 `freetype-dev` / `freetype-host`）替换 `libgfx` 的 `stb_truetype` 后端，实现 100% 缩放下清晰的 hinting 与标准 `em` 字号缩放，修复终端 ASCII 墨迹越格，保持零 `FT_*` 符号外泄并通过双架构构建、审计、5 套黄金图与 QEMU 验收。

---

## 阶段总览

1. **Task 1（`os01-packages`）**：新增 FreeType `2.15.0` 双域配方（`freetype-dev` + `freetype-host`）并在 `config/packages.lock` 登记版本及输出
2. **Task 2（`libgfx` 后端）**：泛化 `gfx_ttf_backend.h`、实现 `gfx_ttf_ft.c`、更新 `gfx_font.c`（`vmetrics` 返回 `bool`）并删除 `gfx_ttf_stb.c`
3. **Task 3（`libgfx` 构建与隔离）**：接入 `sysroot.mk` 包前置依赖、用 `ld -r` + `objcopy` 局部化 FreeType 符号并更新许可与 `libgui` 配方
4. **Task 4（终端单元格）**：`terminal_fonts.c` 扫描 `0x20–0x7e` 合并墨迹边界，统一 `terminal_render.c` 与 `terminal_wm_render.c` 的横向起点、基线与裁剪
5. **Task 5（宿主构建与独立工具）**：迁移 `hosttests/mk/{gui,wm,terminal}.mk`、`tools/wm-viewer/Makefile` 与 5 个黄金图脚本至锁定的 `freetype-host`
6. **Task 6（测试、审计、黄金图与 QEMU 验收）**：补齐全部后端/hinting/缩放/失败注入单测，完成双架构审计、5 套黄金图复核与 x86_64/aarch64 QEMU 验收

---

## Task 1：`os01-packages` 新增 FreeType 2.15.0 双域配方

**位置**：独立配方仓 `os01-packages` 和本仓 `config/packages.lock`

- [ ] 在 `os01-packages/packages/freetype/` 按 `lz4` 模式新增 `source.json`、`recipe.json`、`build.mk`、`export.py` 和 `config/`。用 `source.kind = archive` 固定上游 FreeType 2.15.0 的 HTTPS 发布归档及核实后的 SHA-256，`os01_path` 为 `thirdpart/freetype`。声明 `host:clang` 和 `target:libc-dev` 构建依赖，分别产出以下两个域。
  - `freetype-dev`（target，依赖 `libc-dev`，`-fPIC` 编译，供共享库与静态 PIE 共用）
  - `freetype-host`（host，与 target 使用完全相同的模块配置）
- [ ] 各域在 `usr/include/freetype2/` 安装 `ft2build.h` 和完整的 `freetype/` 公开头文件树，归档为 `usr/lib/libfreetype.a`。在配方逐项声明输出文件。目标使用 SDK 的 `CC`、`AR`、`TARGET`、`SDK_ROOT` 和架构参数，确保 `-fPIC` 在 `-fPIE` 之后生效。宿主使用 `HOST_CC`、`HOST_AR` 和独立对象目录。
- [ ] 用配方的 `ftmodule.h`、`ftoption.h` 和源文件清单控制模块，检查安装头与实际编译配置一致。
  - **启用**：`base`、`sfnt`、`truetype`（含 bytecode 解释器）、`cff`、`psaux`、`psnames`、`pshinter`、`autofit`（含 `AF_CONFIG_OPTION_CJK`）、`smooth` 及必要支持代码。
  - **关闭**：独立 `type1`、`bdf`、`pcf`、`svg`、`lzw`、`zlib`、`bzip2`、`libpng`、`brotli`、`harfbuzz`、`woff2`、环境属性。
  - **target 约束**：使用内存 face，关闭文件流支持；适配 OS01 libc 分配/内存/字符串接口；核对全部未定义符号与编译器辅助调用，确认光栅化路径无浮点运算。
- [ ] 在 `freetype-dev` 的 `usr/share/licenses/freetype/` 放置上游 `FTL.TXT` 和 `NOTICE`，注明使用 FreeType 及其版权归属。将配方文件纳入输入摘要，更新配方仓包清单和相关测试。
- [ ] 在配方仓根目录检查并获取锁定源，记录配方提交。
```sh
python3 check.py --os01 ../OS01
python3 -m unittest discover -s tests -v
python3 fetch_sources.py --out build/sources --packages freetype
```

- [ ] 在 OS01 根目录逐架构生成最小 SDK 和候选。以下命令使用相邻配方仓，`pkg-sdk` 只依赖内核头与 libc。

```sh
set -e
for profile in x86_64-clang aarch64-clang; do
    make PROFILE="$profile" pkg-sdk
    python3 ../os01-packages/build.py --package freetype \
        --sdk "build/$profile/pkg/sdk/sdk.json" \
        --sources-dir ../os01-packages/build/sources \
        --output-dir "build/$profile/p-candidates/freetype"
done
```

- [ ] 在 `config/packages.lock` 的 `packages` 中登记 format 3 版本锁。若两架构的 `latest` 指针已发布，可用 `make pkg-lock-sync PKGS=freetype` 生成条目并核对以下字段。

```json
"freetype": {
  "outputs": {
    "freetype-dev": {
      "build_edges": ["libc-dev"],
      "domain": "target",
      "runtime_edges": []
    },
    "freetype-host": {
      "build_edges": [],
      "domain": "host",
      "runtime_edges": []
    }
  },
  "publish": false,
  "version": "2.15.0"
}
```

- [ ] 逐架构核对 `candidate.json` 的版本、配方提交、源码与配方摘要、SDK 摘要、target、ABI、输出域和文件清单。用顶层物化规则校验候选的输出摘要与大小，核对 `build/<profile>/pkg/packages/freetype/materialize.json` 的实际来源及两个输出摘要。用 `llvm-readelf -h` 核对各归档成员架构。
- [ ] 在 `mk/components/packages.mk` 增加 `.PHONY` 入口 `pkg-freetype: $(PKG_STAMP_DIR)/freetype.stamp`，在两个 profile 各执行一次 `make PROFILE=<profile> pkg-freetype`。对已有 stamp，按锁、候选清单或源码输入变化重新物化，避免覆盖候选后沿用旧 stamp。
- [ ] `p-candidates` 存在时，物化器优先从该目录选择候选，目录缺包会直接失败。完整构建前确保每个需要物化的外部包均有候选。只验证 FreeType 时可用上面的单包命令。使用源码或缓存的构建树应以无候选目录的独立构建树运行，源码路径显式传 `PACKAGES_DIR=<os01-packages 路径>`。离线缓存需每个 profile 的 `by-version/<profile>/freetype/2.15.0.json` 和对应输出对象。
- [ ] format 3 锁登记版本、域和依赖边。配方提交和输出摘要由候选或版本记录提供。将实际使用的记录随验收报告保存，确认构建输入来自同一配方。完整构建使用已发布的版本记录或已验证的候选，避免本地候选与发布产物混用。

---

## Task 2：`libgfx` 后端替换（`gfx_ttf_backend.h` + `gfx_ttf_ft.c`）

**涉及文件**：
- 新增：`libgfx/gfx_ttf_backend.h`（由 `libgfx/gfx_ttf_stb.h` 泛化）
- 新增：`libgfx/gfx_ttf_ft.c`
- 修改：`libgfx/gfx_font.c`
- 删除：`libgfx/gfx_ttf_stb.h`、`libgfx/gfx_ttf_stb.c`（以及确认无其他引用后清理 `libgfx/thirdparty/stb_truetype.h`）

- [ ] 在删除旧后端之前，按 Task 6 保存两架构符号基线、旧版 PPM 和终端内存数据。Task 2、3、5 作为同一次后端切换完成，先接好目标及宿主入口再执行整树验证。
- [ ] 保留六个 `GFX_TTF_INTERNAL` 入口，`num_glyphs` 返回已校验数量，`find_glyph` 用 `FT_Get_Char_Index` 返回字形索引，缺字为 0。调用方串行访问同一 face，保留现有 LRU 键和生命周期。
- [ ] **契约调整**：将 `gfx_ttf_backend_vmetrics()` 返回值改为 `bool`；失败时 `gfx_font_get_metrics()` 走现有无 face 分支填写完整备用度量并返回 `false`。
- [ ] **SFNT/TTC 预校验**：保留 `validate_sfnt_bounds()` 对目录、表偏移和长度的校验；单字体只接受 `ttc_index == 0`；拒绝超出 TTC 数量或 16 位面索引范围的值（避免高位被解释为命名实例）。
- [ ] **按表目录决定加载策略**（忽略文件扩展名）：
  - 若选定 face 含 `CFF ` 表，或 TrueType 同时缺失 `fpgm`、`prep`、`cvt ` 三张提示表（覆盖当前 `sans.ttf`、`mono.ttf`、`cjk.ttf` 资产），则 `load_flags = FT_LOAD_RENDER | FT_LOAD_TARGET_NORMAL | FT_LOAD_NO_BITMAP | FT_LOAD_FORCE_AUTOHINT`。
  - 否则使用 `FT_LOAD_RENDER | FT_LOAD_TARGET_NORMAL | FT_LOAD_NO_BITMAP`（启用原生字节码解释器）。
  - 等宽探测与光栅化共用同一 `load_flags`。
- [ ] **生命周期与错误处理**：
  - `create`：每个 backend 独占 `FT_Library` 和 `FT_Face`；`FT_Init_FreeType` → `FT_New_Memory_Face` → `FT_Select_Charmap(FT_ENCODING_UNICODE)`；要求可缩放轮廓且 `num_glyphs > 0` 且可表示为 `int32_t`；任一步失败逆序清理并返回 `NULL`。
  - `destroy`：先 `FT_Done_Face`，再 `FT_Done_FreeType`（`gfx_font.c` 随后释放原始文件映射/缓冲区）。
  - `last_pixel_height`：更换字号前先清空，仅在 `FT_Set_Pixel_Sizes(face, 0, px)` 成功后写入，确保失败重试必重设。
- [ ] **度量与位图安全校验**：
  - 26.6 舍入：用宽整数实现最近整数舍入、半值远离零。
  - `a/d/h` 为 `ascender`/`descender`/`height` 舍入值；`line_height = max(1, px, h, a - d)`、`line_gap = line_height - (a - d)`；校验符号与字段范围后再窄化。
  - 等宽探测：用同一 `load_flags` 探测 `'M'`/`'i'`/`'0'`，任一缺失或不等时 `advance_mono = 0`，相同且为正取共同值；加载错误或溢出按度量失败处理。
  - 光栅化：先清零输出；拒绝 `gid <= 0` 或 `gid >= num_glyphs`；校验 `bearing_x/y` 可表示 `int16_t`、`advance` 可表示 `uint16_t`。空白字形返回 `true` + `NULL` 位图 + 零尺寸 + 有效 `advance`。
  - 非空位图：仅接受 `FT_PIXEL_MODE_GRAY`、256 级、有效 `buffer`、`w, h <= GFX_FONT_MAX_GLYPH_DIM`（256）；宽整数校验 `abs(pitch) >= width`、行偏移和 `width * rows`；按有符号 `pitch` 从逻辑顶行向下逐行复制 width 字节，紧凑 A8 缓冲由 LRU 独占。失败返回 false，由调用方填充 tofu 视图，失败结果不入缓存。

---

## Task 3：`libgfx` 目标构建、符号隔离与增量依赖

**涉及文件**：`mk/components/sysroot.mk`、`libgfx/Makefile`、`config/packages/libgui/recipe.json`

- [ ] 在 `mk/components/sysroot.mk` 中为 `libgfx-install.stamp` 增加 `$(PKG_STAMP_DIR)/freetype.stamp` 前置依赖。
- [ ] 在 `libgfx-install.stamp` 输入键中加入 `materialize.json` 的目标输出摘要、头文件、归档、许可和构建配置。通过 `staging_stamp_tail` 第四参数跨越 `env -i` 传递包路径和输入键，避免子构建依赖顶层变量。

```makefile
$(call staging_stamp_tail,libgfx,libgfx,install,FREETYPE_STAGE="$(PKG_PKG_ROOT)/freetype/freetype-dev" LIBGFX_INPUT_KEY="$$in_key")
```

- [ ] 将传入的输入键写入 `.compile.key`，普通及 PIC 对象依赖编译键，合成对象直接依赖归档、符号清单和链接规则。安装清单只列实际安装文件。
- [ ] 在 `libgfx/Makefile` 从 `$(FREETYPE_STAGE)/usr/include/freetype2` 取头文件，从 `$(FREETYPE_STAGE)/usr/lib/libfreetype.a` 取归档。FreeType 头文件仅供内部编译。
  - 普通路径和 PIC 路径分别用 `$(TARGET_LD) -r` 合成单个可重定位对象。先传对应后端对象，再以 `--whole-archive` 和 `--no-whole-archive` 包围 FreeType 归档。
  - 再用 `$(LLVM_OBJCOPY) --keep-global-symbols=<清单>` 仅保留 6 个 `gfx_ttf_backend_*` 符号为全局定义（隐藏可见性），局部化其余 FreeType 定义并保留外部 libc 引用。
  - 从最终归档/共享库成员列表剔除原始后端对象，将合成对象纳入 `.libgfx_objlist.stamp` 与静态归档审计。
  - 共享库保留 `-z defs` 及现有 libc、libm 链接契约。静态消费者使用 `-lgfx -lm` 和系统库。
- [ ] 将 `FTL.TXT` 和 `NOTICE` 随 `libgfx` staging 放入 sysroot 的 `usr/share/licenses/freetype/`。在 `config/packages/libgui/recipe.json` 中逐项登记 `sysroot/usr/share/licenses/freetype/<文件名>` 到对应绝对路径的映射及 `license_files`，更新许可元数据，`revision` 从 2 增至 3。

---

## Task 4：终端单格墨迹边界扫描与对齐

**涉及文件**：
- `user/terminal/terminal_fonts.{h,c}`
- `user/terminal/terminal_render.c`
- `user/terminal/terminal_wm_render.c`

- [ ] 在 `term_font_t` 中记录横向绘制起点偏移（PSF2 为 `0`）。
- [ ] 每个缩放档首次初始化 `mono.ttf` 时，扫描可打印 ASCII `0x20–0x7e`：
  - 以原单格横向区间 `[0, advance_mono)`（沿用零 advance 回退宽度）和基线相对纵向区间 `[-ascender, line_height - ascender)` 为初始区间。
  - 逐个合并非空位图的 `[bearing_x, bearing_x + width)` 与 `[-bearing_y, height - bearing_y)`，立即消费视图。
  - 取合并区间跨度作为单元格宽高，负左端点与负上端点取反作为横向起点与新 `ascender`。
  - 扫描失败或结果越界时走原字体初始化失败路径。
- [ ] 让 `terminal_render.c` 和 `terminal_wm_render.c` 共用相同的横向起点、基线与单格裁剪；光标、选区、窗口尺寸和脏区均使用更新后的单元格宽高。
- [ ] 保留 `terminal_core.c` 的 8 位映射、回退顺序和 PSF2 应急路径。检查 `term_font_t` 的所有初始化点，使用宽整数计算边界并在转换前验证单元格尺寸和偏移。
- [ ] 在 `hosttests/mk/terminal.mk` 为 `terminal_render.o`、`terminal_display.o` 及其他使用 `term_font_t` 的对象补齐 `terminal_fonts.h` 依赖。覆盖 `test_terminal_suite.o` 和 `test_gui6e_terminal_monitor.o`，验证旧树升级时全部重编。

---

## Task 5：宿主构建与独立工具迁移

**涉及文件**：
- `hosttests/mk/gui.mk`（lines 33, 237, 619, 623, 635, 641, 668 等）
- `hosttests/mk/wm.mk`（line 71）
- `hosttests/mk/terminal.mk`（lines 72, 82）
- `tools/wm-viewer/Makefile`（line 52）
- `tools/tests/test_gui_gallery_golden.sh`
- `tools/tests/test_wm_m3_golden.sh`
- `tools/tests/test_shell_m3_golden.sh`
- `tools/tests/test_gui6f_golden.sh`
- `tools/tests/test_gui6g_golden.sh`

- [ ] 在 `hosttests/mk/pkg-stages.mk` 定义共享宿主路径 `$(HOST_PKG_ROOT)/freetype/freetype-host`，由 `$(HOST_PKG_STAMP_DIR)/freetype.stamp` 触发顶层物化。复用 `hosttests/mk/ospkg.mk` 的归档前置依赖模式。顶层向宿主子构建传递所需包配置，检查 `PACKAGES_DIR`、离线模式和自定义缓存能传回物化入口。
- [ ] 在 GUI 和 WM 两个对象目录编译 `gfx_ttf_ft.o`，显式传入 `-I<宿主路径>/usr/include/freetype2`，保留 `OS01_HOST_FONT_DIR`。更新 `gfx_font.o` 私有头依赖。以宿主输出摘要、头文件、归档及编译参数作为对象和链接依赖，支持按用例单独构建。
- [ ] 检查 `GUI_NATIVE_CORE_OBJS`、`GUI_GFX_M3_OBJS`、`WM_GFX_M3_OBJS` 及直接引用后端的链接组。将宿主归档放在引用对象之后，覆盖 `LINK_GROUP_*` 生成规则和 `test_gfx_atlas_and_cjk.elf` 独立链接规则。保留终端的 `--wrap=malloc`。检查所有含后端的链接命令和实际二进制，确认使用宿主归档。
- [ ] `tools/wm-viewer/Makefile` 和五个脚本从仓库根调用 `make PROFILE=<profile> pkg-freetype`，使用该 profile 的 `build/<profile>/pkg/packages/freetype/freetype-host`。显式给出头目录和归档路径，缺包时由顶层物化。构建前检查旧对象和旧链接结果的失效条件。
- [ ] 给五个黄金图脚本增加可选 `GOLDEN_PPM_DIR`。在临时目录清理及清单比较前复制各场景 PPM 到指定目录，按套件分目录保存。先在旧树保存基线，再用同样方式保存新图，保留默认校验和 `--update` 行为。

---

## Task 6：验证、审计、黄金图与 QEMU 验收

### 6.1 测试输入和错误路径

- [ ] 扩展 `hosttests/cases/test_gfx_font_ttf.c` 与 `test_gfx_atlas_and_cjk.c`。在 `hosttests/fixtures/fonts/` 保存固定输入、生成脚本及 SHA-256 清单。仅生成时使用 FontTools，测试直接读取已生成文件。
- [ ] 用 `TTCollection` 将 `assets/fonts/sans.ttf` 和 `mono.ttf` 按此顺序组合为双面 TTC，固定时间戳，随附原资产许可。检查索引 0、1 对应各自的 H 位图和等宽度量，拒绝索引 2 和 0x10000。以 `cjk.ttf` 原始字节另存为 .otf 验证按表识别。
- [ ] 用 `FontBuilder` 和 `TTGlyphPen` 生成独立的最小 TrueType 字体，包含 Unicode H、.notdef 和固定轮廓、度量。设置 `prep` 程序，给 H 加原生字节码，在 16 px 下以 `SHPIX` 沿 x 轴移动指定轮廓点一像素。生成时用锁定宿主库验证正常加载与强制自动 hinting 的 A8 有差异，记录具体字形、字号及参考摘要。用后端逐像素匹配原生结果。
- [ ] 从固定输入构造截断表、错误 cmap 和无效索引。验证缺字、空白、位图尺寸上限、bearing 和 advance 窄化、完整的备用度量。用 `14 / 28 / 14 px` 验证缓存命中，另用小缓存强制驱逐，检查 slot 重用后已复制的 A8 仍有效。
- [ ] 在 `gfx-font-ttf` 宿主链接组用 `--wrap` 包装 `FT_Set_Pixel_Sizes`、`FT_Load_Glyph`、`malloc` 等入口，按指定调用次序注入一次失败，其他调用转给 `__real_*`。分别命中度量探测、光栅化、位图分配和设字号失败，检查资源释放、失败不入缓存、同字号重试及旧字号恢复。
- [ ] 通过测试包装的 `FT_Load_Glyph` 提供受控位图，覆盖正负 pitch、行填充、无效模式及尺寸。负 pitch 样本的 buffer 指向逻辑顶行，向低地址遍历。检查输出逐行相同且无填充，恢复 slot 的原始 buffer 和元数据后再释放 face。

### 6.2 参考图与布局

- [ ] 用锁定宿主库直接调用 FreeType 生成参考数据，逐像素比对后端 A8、bearing 和 advance。记录字体摘要、FreeType 版本、加载 flags、字号、度量和位图。对 `sans.ttf` 的 H（14 px）、`mono.ttf` 的 H（16 px）和 `cjk.ttf` 的“中”（14 px），要求生产 flags 相对同字号 `FT_LOAD_NO_HINTING` 的顶行最大覆盖率提高并达到 255。
- [ ] 在 `test_terminal_suite` 和 `test_gui6e_terminal_monitor` 检查终端 16/20/24/32 px 下单元格宽高逐档递增。对照全部可打印 ASCII 的 A8 混合结果，覆盖全屏和 WM 路径、相邻格、边缘、缩放切换、光标和脏区，保留 PSF2 和输入映射回归。
- [ ] 在 GUI 测试中对 14/18/21/28 px 的同一混排样本比较整行宽度与绘制总 advance，检查逐档增加。用主字体基线核对中文回退的墨迹边界。修复 Files、Packages、Settings、wm_shell 和 WM 标题栏的裁切或布局回归，再复跑相关测试。

```sh
make lib
make check-fonts
make test-host-case HOST_TEST_BINARIES="test_gfx_font_ttf test_gfx_atlas_and_cjk test_terminal_suite test_gui6e_terminal_monitor"
make test-host
```

### 6.3 双架构构建、符号和增量检查

- [ ] 在 `user/test_gfx/test_gfx.c` 增加 `--font-probe` 分支，在打开图形设备之前执行。通过公共 API 打开三份字体，按 6.2 的样本逐项输出可比较的单行记录，包含字体名、码点、字号、位图尺寸、bearing、advance 和完整 A8 十六进制字节。任一缺字、tofu 或错误返回非零，成功输出独立结束标记。宿主参考使用相同字段顺序。
- [ ] 保留 `USER_DYNAMIC_PROGRAMS` 中的 `test_gfx` 作为客体探针。其 `-lgfx -lm` 由 `user_dyn_ldlibs` 解析成共享库。另在 `user/Makefile` 的 `directory_program` 展开后复用 `USER_APP_test_gfx_OBJECTS`，用 `USER_RAW_LDFLAGS` 生成独立静态 PIE。仅在 `USER_PROGRAMS` 包含 `test_gfx` 时将该产物加入 `all`。

```makefile
ifneq ($(filter test_gfx,$(USER_PROGRAMS)),)
all: $(BUILD_DIR)/font_static_probe.elf
$(BUILD_DIR)/font_static_probe.elf: $(USER_APP_test_gfx_OBJECTS) $(COMMON_LINK_DEPS) \
        $(call user_lib_dep,-lgfx -lm) $(TARGET_LIBC)
	$(TARGET_LD) $(USER_RAW_LDFLAGS) -o $@ $(CRT0_OBJ) $(USER_APP_test_gfx_OBJECTS) -lgfx -lm -lc
	$(OBJ_CPY) --strip-debug $@
endif
```

- [ ] 在 `mk/components/test-host.mk` 的 `test-user-pie` 审计参数中加入 `$(USER_BUILD_DIR)/font_static_probe.elf`，沿用现有 `$(USER_ARTIFACTS)` 前置依赖驱动用户子构建。默认产物路径为 `build/<profile>/user/font_static_probe.elf`，镜像通过 `tests` 包安装动态版 `test_gfx.elf`。
- [ ] 在两个 profile 上分别执行以下命令。AArch64 使用独立的架构和归档审计入口。

```sh
make PROFILE=x86_64-clang lib test-static test-user-pie
make PROFILE=aarch64-clang lib test-aarch64-audit test-archive-audit test-user-pie
```

- [ ] 对 `build/<profile>/libgfx/lib/libgfx.a` 执行 `llvm-nm -g` 和 `llvm-ar t`，确认外部定义及未解析引用中无 FreeType 符号，合成对象只出现一次，成员与 `.libgfx_objlist.stamp` 一致。对同目录 `libgfx.so` 执行 `llvm-readelf --dyn-syms -W`，核对公共导出与基线一致，六个私有入口均隐藏。
- [ ] 对 `libgfx.so`、`build/<profile>/artifacts/user/test_gfx.elf` 和 `build/<profile>/user/font_static_probe.elf` 分别执行 `llvm-readelf -d -r -W` 和 `llvm-nm -u`。核对共享库和动态探针的导入符号由对应 OS01 共享库提供。静态探针须无未解析外部符号、`DT_NEEDED` 和 `PT_INTERP`，用 `llvm-readelf -lW` 核对程序头。对照目标架构的 PIE 规则检查重定位及文本段，确认静态链接行只用 `-lgfx -lm -lc`。用 `llvm-objdump -d` 检查光栅化路径的浮点指令，记录双架构归档和共享库大小。
- [ ] 对照干净树和旧 stb 构建树升级结果，检查符号、归档成员、宿主测试与渲染数据。记录物化摘要、`.compile.key`、`.libgfx_objlist.stamp`、安装收据和两份库及宿主二进制的摘要与时间戳。换用同版本但内容不同的已验证候选，检查包重物化、目标普通及 PIC 对象、宿主对象和消费者重链。恢复正式候选再连续运行两次，对比无变化时的构建日志和时间戳，确认跳过重复编译与链接。

### 6.4 黄金图和客体验收

- [ ] 在旧树保存基线后，再用新后端运行 `tools/tests/test_{gui_gallery,wm_m3,shell_m3,gui6f,gui6g}_golden.sh` 对应的五个脚本。比较每个场景的 PPM，记录文字基线、换行、截断、按钮及列表的差异。修复布局问题并复跑，确认变化后才执行 `--update`，最后无参数复跑校验 `tests/golden/gui6{a,b,d,f,g}/manifest.sha256`。
- [ ] 在两个 profile 的 `IMAGE_SET=compat` 镜像检查 `tests` 包的 `/bin/test_gfx` 和 `libgui` 依赖的 `fonts` 包。用以下入口分别启动，AArch64 引导冒烟单独运行。

```sh
make PROFILE=x86_64-clang IMAGE_SET=compat MEMORY=512M run
make PROFILE=aarch64-clang test-aarch64 MODE=smp
make PROFILE=aarch64-clang IMAGE_SET=compat MEMORY=512M run
```

- [ ] 在两架构客体 shell 执行 `/bin/test_gfx --font-probe`。从终端或串口捕获记录，校验结束标记和退出码，用宿主参考数据逐字段比对三份字体的 A8 与度量。核对镜像内 `/usr/share/licenses/freetype/FTL.TXT` 和 `NOTICE` 与配方内容一致。
- [ ] x86_64 保存 100%/125%/150%/200% 原尺寸截图，检查细笔画和紧凑按钮。用相同 512 MiB 配置、窗口大小和内容，记录迁移前后四个终端的 `/proc/<pid>/status` 中 VmRSS。预热后反复切换字号，比较每轮相同状态的占用，关闭实例后检查退出和资源回收。记录 OOM、异常退出和持续增长情况。
- [ ] 在 `docs/superpowers/reports/` 归档命令、输入摘要、参考数据、构建审计和截图对照结果，列出失败项及复验结论。
