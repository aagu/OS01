# FONT-1: OS01 矢量字体加载架构重构设计规格（Spec）

## 1. 范围与目标

将 OS01 用户态字体系统从“多处代码内嵌预烘焙位图”彻底重构为**基于磁盘 `.ttf` / `.otf` / `.ttc` 的运行时矢量光栅化 + 共享缓存架构**，把全仓代码内嵌字体 `.rodata` 从 **580.7 KiB**（约 **3.4 MB** 生成源码/资产）压减至 **2.0–4.0 KiB**（压减率 **99.3%–99.6%**），同时为全系统（`libgfx`、`libgui`、`user/wm`、`user/wm_shell`、`user/terminal`、`user/gui_gallery`、`tools/wm-viewer`）提供任意字号无级清晰缩放与完整 Unicode/CJK 扩展能力。

### 1.1 现状盘点（基准：`97b9c72`）

| 子系统 / 文件 | 当前形态 | 源码/文件体积 | `.rodata` 体积 | 重构处置 |
| :--- | :--- | :--- | :--- | :--- |
| `libgui/src/font_builtin.c` | 15 档字号（12–48px）× 95 ASCII A8 C 数组 | 2.7 MB | 448.2 KiB | **彻底删除**，改由 `libgfx` TTF 引擎按需光栅化 |
| `libgfx/generated/gfx_cjk_font_data.h` | 500 汉字 16×16 4-bit Alpha 静态表 | 466 KB | 65.4 KiB | **彻底删除**，改由 `/usr/share/fonts/cjk.ttf` 加载 |
| `libgfx/generated/gfx_ascii_font_data.h` | 14px × 95 ASCII A8 静态表 | 61 KB | 8.8 KiB | **彻底删除**，消除与 `libgui` 重复 |
| `tools/wm-viewer/wm_viewer_font.h` | 9×14 LCD 静态表（死代码） | 195 KB | 35.1 KiB | **彻底删除**并清理 `Makefile` 依赖 |
| `user/terminal/terminal_font*.psf` | 4 档 PSF2（8×16/10×20/12×24/16×32）`objcopy` | 21.1 KB | 21.1 KiB | 切换 `/usr/share/fonts/mono.ttf`；可选保留 1 份 8×16（2.0 KiB）作单用户恢复兜底 |
| `kernel/driver/font.psf` | 8×16 128 字形 PSF2（`ld -r -b binary`） | 2.0 KB | 2.0 KiB | **保留**：VFS/ext2 挂载前早期 `printk` 与 panic 不可消除下限 |

### 1.2 纳入范围
1. **统一矢量光栅化底座（`libgfx`）**：在 `libgfx` 新增 `gfx_font.{h,c}` 与单 TU 封装的 `stb_truetype` 后端（`libgfx/gfx_ttf_stb.c`，零第三方符号泄露），支持 `.ttf` / `.otf` / `.ttc` 零拷贝只读 `mmap` 加载与定容 LRU 字形位图缓存。
2. **统一磁盘字体目录与 `ospkg` 打包**：建立 `/usr/share/fonts/` 标准目录与独立 `config/packages/fonts/recipe.json` 包，提供确定性搜索路径（显式路径 → `OS01_FONT_DIR` → `/usr/share/fonts` → 宿主机测试回退目录）。
3. **无侵入迁移 `libgfx` 与 `libgui`**：保持 `gfx_cjk_font.h` 与 `gui_resource.h` 公共 API 兼容，替换内部 `g_gui_builtin_fonts*` / `gui_font_get_builtin*` 度量访问接口；删除 `font_builtin.c`、`gfx_ascii_font_data.h`、`gfx_cjk_font_data.h`。
4. **终端等宽 TTF 渲染升级**：`user/terminal` 引入 `term_font_t` 抽象，默认从 `/usr/share/fonts/mono.ttf` 按需光栅化等宽 A8 字形（全屏走 `gfx_draw_glyph_alpha()`，窗口化走 XRGB8888 Alpha 混合），支持无级/多档缩放与可选 2.0 KiB 8×16 PSF2 应急回退。
5. **死代码与离线工具链清理、黄金测试与双架构验收**：删除 `tools/wm-viewer/wm_viewer_font.h` 及废弃位图生成脚本，更新 `check-gfont` → `check-fonts`、各宿主机测试 Makefile 与黄金 PPM 清单，并通过双架构（`x86_64-clang`、`aarch64-clang`）构建、符号/PIE/存档/预算审计与 QEMU E2E 验证。

### 1.3 明确不做（Non-Goals）
- 不改造内核 `kernel/driver/font.psf`（2.0 KiB）早启控制台路径，不向内核引入任何浮点或 TTF 解析代码。
- 不引入 HarfBuzz / Pango 复杂文本塑形（BiDi、阿拉伯语连字、变体选择器、彩色 Emoji）；保持逐码点 UTF-8 轻量管线。
- 不实现次像素 LCD（RGB subpixel）渲染；统一采用 8-bit 灰度覆盖率（A8）抗锯齿，与 `libgfx` / `libgui` 现有 Alpha 混合管线保持一致。
- 不破坏 `base` image-set 的镜像预算（`fonts` 包仅由 `libgui` / `desktop` 依赖，不进入 `config/image-sets/base.json`）。

---

## 2. 矢量光栅化引擎选型与双架构浮点契约

### 2.1 引擎选型：`stb_truetype.h`（MIT / Public Domain）

对比候选方案：
- **FreeType**：功能最全，但源码庞大、构建系统复杂，违背 OS01 极简自研工具链原则。
- **libschrift**（ISC，~1,100 LOC）：极轻量，但**仅支持 TrueType 二次贝塞尔 `.ttf`**，不支持 `.otf`（CFF 三次曲线）和 `.ttc`（字体集合，如 `NotoSansCJK-Regular.ttc`）。
- **`stb_truetype.h`**（Public Domain / MIT，单头文件）：**同时原生支持 `.ttf`、`.otf`（CFF）与 `.ttc`**，零 stdio 依赖、支持自定义内存分配器，并通过 `#define STBTT_STATIC` 实现完全的静态符号隐藏。

因此选定 **`stb_truetype.h`**，参照 `libwm/src/wm_lz4.c` 的成熟先例，采用**单 TU 隔离封装**模式：
- 将上游固定版本的 `stb_truetype.h` 置于 `libgfx/thirdparty/stb_truetype.h`（附带 `LICENSE` 与版本/SHA-256 声明），仅由 `libgfx/gfx_ttf_stb.c` 一处 `#define STBTT_STATIC` + `#define STB_TRUETYPE_IMPLEMENTATION` 包含。
- `libgfx.so` / `libgfx.a` **导出 0 个 `stbtt_*` 符号**，并通过符号审计门禁强制校验。

### 2.2 OS01 `libm` 契约与数学函数映射

OS01 `libc/include/math.h`（`libm.a` / `libm.so`）当前稳定导出 16 个公共符号：`fabs/fabsf`、`copysign/copysignf`、`floor/floorf`、`ceil/ceilf`、`trunc/truncf`、`round/roundf`、`fmod/fmodf`、`sqrt/sqrtf`，**不含** `pow`、`cos`、`acos`。

为保证零 `libc/include/math.h` ABI 变更，`libgfx/gfx_ttf_stb.c` 在包含 `stb_truetype.h` 前显式绑定宏：
- 直接映射到 OS01 `libm`：`STBTT_ifloor(x) ((int)floor(x))`、`STBTT_iceil(x) ((int)ceil(x))`、`STBTT_sqrt(x) sqrt(x)`、`STBTT_fabs(x) fabs(x)`、`STBTT_fmod(x, y) fmod(x, y)`。
- 仅在 `stb_truetype` 的三次曲线/SDF 路径中引用到的 `STBTT_pow`、`STBTT_cos`、`STBTT_acos`：在 `gfx_ttf_stb.c` 内提供极简 `static` 实现（`STBTT_cos`/`STBTT_acos` 使用 6 阶多项式逼近，误差 `< 1e-6`；`STBTT_pow` 仅满足 CFF/SDF 辅助路径，避免引入额外外部符号）。
- 内存与字符串宏显式绑定至 `<stdlib.h>` / `<string.h>`：`STBTT_malloc`、`STBTT_free`、`STBTT_memcpy`、`STBTT_memset`、`STBTT_strlen`、`STBTT_assert(x) ((void)0)`（禁止生产库中 `abort`）。

### 2.3 双架构（`x86_64` / `aarch64`）FP/SIMD、头安装与静态/动态链接契约

- **EL0 浮点支持**：`mk/profiles/x86_64-clang.mk` 与 `mk/profiles/aarch64-clang.mk` 均已启用用户态硬件 FP/SIMD（AArch64 `CPACR_EL1.FPEN = 0b11`，`arch_task_switch` 保存/恢复 FP 状态；`RUNTIME_CFLAGS_user` 不含 `-mgeneral-regs-only`）。
- **`libgfx/Makefile` 变更**：
  - 移除 `LIBGFX_ARCH_CFLAGS` 中已过时的 `$(filter -mgeneral-regs-only,...)`；
  - `libgfx.so` 链接命令行追加 `$(STAGING_DIR)/libc/usr/lib/libm.so`，使 `DT_NEEDED` 为 `/lib/libc.so` 与 `/lib/libm.so`（均已由 `libc` staging 阶段在 `libgfx` 之前发布）；
  - `install:` 规则（`libgfx/Makefile:137`）的头文件拷贝列表**必须加入 `$(LIBGFX_DIR)/gfx_font.h`**，安装至 `$(INSTALL_ROOT)/usr/include/gfx_font.h`。
- **静态 `libgfx.a` 消费方补齐 `-lm`**：
  - `user/doom_testctl/app.mk`（当前 `APP_LDLIBS := -lgfx`）与 `user/usb_hid_probe/app.mk`（当前 `APP_LDLIBS := -lgfx`）均属静态目录程序（不在 `USER_DYNAMIC_PROGRAMS` 中，`user/Makefile:904-908` 未使用 `--gc-sections`），必须追加 `-lm`（即 `APP_LDLIBS := -lgfx -lm`），并在实施时复查全部 `user/*/app.mk` 中任何链接 `-lgfx` 的静态程序。
- **宿主机测试 Makefile 与黄金脚本同步更新**：
  - `hosttests/mk/gui.mk`：
    - `GUI_NATIVE_CORE_OBJS`（lines 29–37）移除 `font_builtin.o`，补入 `gfx_font.o` 与 `gfx_ttf_stb.o`；
    - `GUI_GFX_M3_OBJS`（lines 228–233）补入 `gfx_font.o` 与 `gfx_ttf_stb.o`；
    - `test_gfx_atlas_and_cjk.elf`（lines 622–624）与 `test_gui_m3_widgets.elf`（lines 645–654）链接行追加 `-lm` 并纳入 `gfx_font.o` / `gfx_ttf_stb.o`。
  - `hosttests/mk/wm.mk`：
    - `WM_GFX_M3_OBJS`（lines 64–70）补入 `gfx_font.o` 与 `gfx_ttf_stb.o`；
    - `LINK_LDFLAGS_wm-suite`（line 79）追加 `-lm`。
  - `hosttests/mk/terminal.mk`：
    - `LINK_GROUP_terminal-suite` 与 `LINK_LDFLAGS_terminal-suite`（lines 62–63）纳入 `gfx_font.o`、`gfx_ttf_stb.o` 并追加 `-lm`。
  - `tools/wm-viewer/Makefile`（lines 50, 90）与 `tools/tests/test_{wm_m3,shell_m3,gui_gallery}_golden.sh`：补入 `gfx_font.c`、`gfx_ttf_stb.c`、`-lm` 及 `-DOS01_HOST_FONT_DIR=\"$(ROOT)/assets/fonts\"`。

---

## 3. 磁盘字体资产规范与 `ospkg` 打包设计

### 3.1 仓库与 Rootfs 布局

仓库内存放路径：`assets/fonts/`，镜像安装路径：`/usr/share/fonts/`：

| Rootfs 路径 | 仓库源路径 | 用途 | 选型与体积预算 |
| :--- | :--- | :--- | :--- |
| `/usr/share/fonts/sans.ttf` | `assets/fonts/sans.ttf` | UI 比例无衬线主字体（Latin / 标点 / 常用符号） | `DejaVuSans.ttf`（开源 Bitstream Vera / DejaVu 许可，~742 KiB；或子集化 Latin+符号 ~250 KiB） |
| `/usr/share/fonts/mono.ttf` | `assets/fonts/mono.ttf` | 终端与代码等宽字体 | `DejaVuSansMono.ttf`（~336 KiB） |
| `/usr/share/fonts/cjk.ttf` | `assets/fonts/cjk.ttf` | UI 与终端中文回退字体 | 从 `NotoSansCJK-Regular.ttc`（OFL-1.1）通过 `fontTools` 确定性子集化生成 TrueType `.ttf`（覆盖 GUI-6A/6D 全部 UI 用字 + 常用 3,500 级汉字 + 全角标点，约 0.8–1.5 MiB；用户亦可在运行时替换为任意完整 `.ttf`/`.ttc`） |
| `/usr/share/licenses/fonts/LICENSE` | `assets/fonts/LICENSE` | 字体开源许可汇总（DejaVu + SIL OFL 1.1） | ~6 KiB |

### 3.2 离线生成工具与 Make 校验门禁替代

- 新增离线维护脚本 `tools/gen_font_assets.py`：支持 `--generate`（从宿主机上游 TTF/TTC 复现 `assets/fonts/{sans,mono,cjk}.ttf` 与 `assets/fonts/manifest.sha256`）与 `--check`（无 Pillow/TTF 依赖即可校验 `assets/fonts/` 下各文件 SHA-256 与魔数完整性）。
- 废弃旧位图生成脚本与目标：
  - 删除 `tools/gen_gfont.py`、`tools/gen_cjk_atlas.py`、`tools/gen_term_fonts.py`；
  - 将 `mk/components/test-host.mk:30-32` 的 `check-gfont` 目标替换为 `check-fonts`（运行 `python3 tools/gen_font_assets.py --check`），避免因删除 `libgui/src/font_builtin.c` 留下断链目标。

### 3.3 `ospkg` 打包与 Rootfs 接线

- 新增 `config/packages/fonts/recipe.json`：
  - `"name": "fonts"`，`"domain": "runtime"`，`"type": "config"`，`"depends": []`；
  - 安装 `source/assets/fonts/{sans,mono,cjk}.ttf` 至 `/usr/share/fonts/`，安装 `source/assets/fonts/LICENSE` 至 `/usr/share/licenses/fonts/LICENSE`（mode `0644`）。
- 依赖与镜像接线：
  - `config/packages/libgui/recipe.json` 的 `"depends"` 追加 `"fonts"`（自动覆盖 `desktop.json`、`compat.json`、`test-gui.json`、`test-monitor.json`、`games.json`、`test-driver.json`、`test-suite.json`）；
  - `config/rootfs.mk` 增加 `OS01_FONTS_DIR ?= $(OS01_ROOT)/assets/fonts` 与 4 条 `/usr/share/fonts/*`、`/usr/share/licenses/fonts/LICENSE` 项（与 `WM_WALLPAPER_FILE` 模式一致）；
  - `mk/components/image.mk:306-312` 的 `ROOTFS_MANIFEST_DEPS` 同步加入这 4 个字体/许可文件依赖，确保 `IMAGE_VARIANT=testd` 等传统 manifest 路径在字体更新时触发增量重建；
  - `config/image-sets/base.json` **不包含** `fonts`，`config/image-budget.json` 中 `base` 的 `max_files: 30` 与 `max_used_bytes` 预算零受影响。

### 3.4 统一字体路径解析策略

`gfx_font_resolve_path(const char *rel_name, char *out_buf, size_t out_sz)` 按以下顺序定位字体文件（首次 `access(path, R_OK) == 0` 即命中；注意 OS01 libc 中 `access()` 声明在 `<sys/stat.h>`，`libgfx/gfx_font.c` 必须显式 `#include <sys/stat.h>`）：
1. 若传入路径以 `/` 开头，直接使用该绝对路径。
2. 进程级显式配置目录（由 `gfx_font_set_search_dir(dir)` 设置）。
3. 环境变量 `OS01_FONT_DIR`（非空时拼接 `<OS01_FONT_DIR>/<rel_name>`）。
4. 运行时默认目录 `/usr/share/fonts/<rel_name>`。
5. 可选编译期宿主机回退 `OS01_HOST_FONT_DIR`（仅在 `OS01_HOST_TEST`、`OS01_HOST_GALLERY` 或 `tools/wm-viewer` 编译时定义，指向仓库 `assets/fonts`）。

---

## 4. `libgfx` 统一矢量字体引擎（`gfx_font.{h,c}`）

### 4.1 公共数据结构与 API（`libgfx/gfx_font.h`）

```c
#define GFX_FONT_MAX_FILE_BYTES      (32u * 1024u * 1024u)
#define GFX_FONT_DEFAULT_CACHE_BYTES (256u * 1024u)
#define GFX_FONT_MIN_CACHE_BYTES     (4u * 1024u)
#define GFX_FONT_MAX_PIXEL_HEIGHT    256u
#define GFX_FONT_MAX_GLYPH_DIM       256u

typedef struct gfx_font_face gfx_font_face_t;

typedef struct {
    int16_t  ascender;      /* px, 基线以上（正值） */
    int16_t  descender;     /* px, 基线以下（负值或 0） */
    int16_t  line_gap;      /* px */
    uint16_t line_height;   /* px, 保证 >= 1 */
    uint16_t advance_mono;  /* 等宽字体参考步进（测量 'M'/'0'），比例字体为 0 */
} gfx_font_metrics_t;

typedef struct {
    const uint8_t *bitmap;  /* A8 行优先覆盖率；空白或 tofu 时为 NULL。
                             * 生命周期契约：仅在下一次对同一 face 调用
                             * gfx_font_get_glyph() 触发 LRU 淘汰前有效；
                             * 调用方必须立即消费或拷贝，不可跨字形缓存指针。 */
    uint16_t       width;
    uint16_t       height;
    int16_t        bearing_x;
    int16_t        bearing_y; /* 相对基线向上为正 */
    uint16_t       advance;
    bool           is_tofu;
} gfx_glyph_view_t;

/* 搜索目录配置（进程级，单线程安全契约） */
int  gfx_font_set_search_dir(const char *dir);

/* 字体文件加载与引用计数释放（支持 .ttf / .otf / .ttc，ttc_index 默认 0） */
gfx_font_face_t *gfx_font_face_open(const char *path_or_name,
                                    uint32_t ttc_index,
                                    size_t cache_bytes);
void             gfx_font_face_ref(gfx_font_face_t *face);
int              gfx_font_face_unref(gfx_font_face_t *face);
uint32_t         gfx_font_face_refcount(const gfx_font_face_t *face);

/* 度量查询、码点存在性检查与光栅化查缓存 */
bool gfx_font_get_metrics(gfx_font_face_t *face, uint16_t pixel_height,
                          gfx_font_metrics_t *out);
bool gfx_font_has_codepoint(const gfx_font_face_t *face, uint32_t codepoint);
bool gfx_font_get_glyph(gfx_font_face_t *face, uint16_t pixel_height,
                        uint32_t codepoint, gfx_glyph_view_t *out);

/* 全局默认字族懒加载句柄（sans / cjk / mono，进程级单例，首次访问加载） */
typedef enum {
    GFX_FONT_FAMILY_SANS = 0,
    GFX_FONT_FAMILY_CJK  = 1,
    GFX_FONT_FAMILY_MONO = 2,
    GFX_FONT_FAMILY_COUNT
} gfx_font_family_t;

gfx_font_face_t *gfx_font_default(gfx_font_family_t family);
void             gfx_font_default_reset_for_test(void);

/* 统一 UTF-8 解码与混合字体文本绘制/测量 */
uint32_t gfx_utf8_decode(const char **cursor);
int32_t  gfx_font_draw_text(gfx_surface_t *s,
                            gfx_font_face_t *primary,
                            gfx_font_face_t *fallback,
                            uint16_t pixel_height,
                            const char *utf8,
                            int32_t x, int32_t y,
                            uint32_t argb);
int32_t  gfx_font_measure_text(gfx_font_face_t *primary,
                               gfx_font_face_t *fallback,
                               uint16_t pixel_height,
                               const char *utf8);
```

### 4.2 内存映射、安全校验与 LRU 字形缓存

1. **安全加载路径**：
   - `open(path, O_RDONLY)` + `fstat()`；拒绝非常规文件、`st_size < 12` 或 `st_size > GFX_FONT_MAX_FILE_BYTES`（返回 `EINVAL`）。
   - 优先 `mmap(NULL, file_size, PROT_READ, MAP_PRIVATE, fd, 0)`（双架构 `x86_64` / `aarch64` 内核均已完整支持 `offset = 0` 的只读文件 `MAP_PRIVATE` 映射），成功后立即 `close(fd)`（内核页缓存自动在 `wm`、`wm_shell`、`terminal` 等多进程间共享只读字体页，零文件描述符长期占用）；若 `mmap` 返回 `MAP_FAILED`，回退到 `malloc(file_size)` + 循环 `read()`。
   - 调用 `stbtt_GetFontOffsetForIndex(data, ttc_index)` 与 `stbtt_InitFont(&info, data, offset)` 校验字体表完整性；失败则立即 `munmap`/`free` 并返回 `NULL`（`errno = EINVAL`）。
2. **定容 LRU 字形缓存与指针生命周期**：
   - 缓存键：`(uint16_t pixel_height, uint32_t codepoint)`，256 桶哈希 + 双向 LRU 链表。
   - 缓存上限默认 `256 KiB`（可由调用方配置，最小 `4 KiB`）；单字形超过 `GFX_FONT_MAX_GLYPH_DIM`（256×256）或超出 `cache_limit` 时拒绝缓存并安全返回 Tofu。
   - 指针契约：`gfx_font_draw_text()` 每次对单个码点调用 `gfx_font_get_glyph()` 后**立即完成像素混合**，绝不在下一次 `gfx_font_get_glyph()` 之后复用旧 `bitmap` 指针。
   - 缺失时调用 `stbtt_GetGlyphBitmapBox` + `stbtt_MakeGlyphBitmap` 光栅化到缓存块，计算 `bearing_x = ix0`、`bearing_y = -iy0`、`advance = round(advanceWidth * scale)`。
3. **无磁盘字体时的降级行为**：
   - 若 `sans.ttf` / `cjk.ttf` 均无法打开，`gfx_font_draw_text` / `gfx_font_measure_text` 不崩溃、不解引用空指针，而是基于 `pixel_height` 生成确定性度量的 Tofu 空心框（宽 `max(6, pixel_height * 3 / 5)`，高 `pixel_height`）。

### 4.3 `gfx_cjk_font.h` 兼容门面

保留 `libgfx/gfx_cjk_font.h` 的全部公开函数，零调用点修改 `user/wm/wm_render.c`、`user/wm_shell/shell_render.c`、`user/gui_gallery/main.c`、`tools/wm-viewer/wm_viewer_sdl.c` 与 `libgui/src/gui_m3_*.c`：
- `gfx_cjk_decode_utf8` → 转发 `gfx_utf8_decode`。
- `gfx_cjk_draw_text(s, utf8, x, y, scale_pct, argb)` 与 `gfx_cjk_measure_text(utf8, scale_pct)` → 计算 `px = gui_dp_to_px(14, scale_pct)`，委托 `gfx_font_draw_text` / `gfx_font_measure_text` 使用 `gfx_font_default(GFX_FONT_FAMILY_SANS)` + `gfx_font_default(GFX_FONT_FAMILY_CJK)`。
- `gfx_cjk_lookup(cp)` → 查询 `gfx_font_default(GFX_FONT_FAMILY_CJK)` 是否包含 `cp`（包含返回 `>= 0` 的 glyph index，缺失返回 `-1`）。
- `gfx_cjk_atlas_bytes()` → 返回静态内嵌图集字节数 `0u`（用于单测断言“零静态内嵌”）。
- `gfx_cjk_glyph_count()` → 返回当前已加载 `cjk.ttf` 的字形数（未加载时为 `0u`）。

---

## 5. `libgui` 字体层重构（消除 2.7 MB `font_builtin.c`）

1. **删除内嵌文件与静态表**：
   - 删除 `libgui/src/font_builtin.c`（29,145 行，448.2 KiB `.rodata`）；
   - 从 `libgui/Makefile` 移除 `font_builtin.c`；
   - 从 `libgui/internal/gui_font_private.h` 删除 `g_gui_builtin_fonts`、`g_gui_builtin_fonts_scaled`、`gui_builtin_glyph_t`、`gui_builtin_font_t` 以及 `gui_font_get_builtin()` / `gui_font_get_builtin_scaled()`。
2. **内部度量访问器替换（覆盖全部 4 处调用点）**：
   - 在 `libgui/internal/gui_font_private.h` 新增纯值返回的度量接口：
     ```c
     typedef struct {
         uint16_t pixel_height;
         int16_t  ascender;
         int16_t  descender;
         uint16_t line_height;
     } gui_font_metrics_t;

     void gui_font_get_metrics(gui_theme_font_t role, gui_font_metrics_t *out);
     void gui_font_get_metrics_scaled(gui_theme_font_t role, uint32_t scale_pct,
                                      gui_font_metrics_t *out);
     ```
   - `gui_font_get_metrics_scaled()` 根据 `role` 基础逻辑字号（`DISPLAY=24, HEADING=20, TITLE=16, BODY=14, LABEL=12`）计算 `px = gui_dp_to_px(base_px, scale_pct)`，查询 `gfx_font_get_metrics(gfx_font_default(GFX_FONT_FAMILY_SANS), px, ...)`；若磁盘字体不可用，回退到确定性整数度量（`ascender = px * 4 / 5`，`descender = -(px / 5)`，`line_height = px + 2`）。
   - 同步迁移所有原 `gui_font_get_builtin*` 调用点：
     - `libgui/src/font.c`（lines 454–469, 488, 581, 631）
     - `libgui/src/layout.c`（line 287）
     - `libgui/src/render.c`（lines 209, 328）
     - `hosttests/mock/gui_native_fixture.c`（line 573）
     - `hosttests/cases/test_gui_integration_suite.c`（line 402）
3. **`gui_font_load_file(path, cache_bytes)` 双格式自动识别**：
   - 读取文件前 4 字节魔数：
     - `0x00010000` / `"OTTO"` / `"true"` / `"ttcf"` → 委托 `gfx_font_face_open(path, 0, cache_bytes)`；
     - `"GFNT"` → 保留现有 ~180 行纯读取 `.gfont` v1 加载器（0 字节内嵌字体，仅用于向后兼容历史 `.gfont` 文件及 `test_gui_integration_suite` 合成测试）。
   - `gui_font_unload` 继续严格执行 `refcount > 0` 返回 `-1 / EBUSY` 语义。
4. **字形查找链与 `gui_builtin_ascii_glyph_scaled()` 兼容封装**：
   - `gui_font_lookup_glyph_scaled(role, scale_pct, fallback, cp, out)` 查找链：`gfx_font_default(GFX_FONT_FAMILY_SANS)` → 平台显式绑定的 `fallback`（TTF 或 `.gfont`）→ `gfx_font_default(GFX_FONT_FAMILY_CJK)` → Tofu 占位符。
   - `gui_builtin_ascii_glyph_scaled()` 保留公共签名（`libgui/include/gui/gui_resource.h` ABI 零破坏），内部委托 `gfx_font_get_glyph(gfx_font_default(GFX_FONT_FAMILY_SANS), px, cp, &v)` 与 `gui_font_get_metrics_scaled()` 填充 `gui_builtin_ascii_glyph_t`。
5. **Host 测试 `mmap` 包装隔离（`hosttests/mock/gui_test_runtime.c`）**：
   - `hosttests/mk/gui.mk` 通过 `GUI_PLATFORM_WRAPS` / `GUI_INTEGRATION_WRAPS` 包装了 `mmap`/`munmap`，`hosttests/mock/gui_test_runtime.c:280-296` 的 `__wrap_mmap` 当前会无条件累加 `g_gui_test_counts.mmap` 并消耗 `g_gui_test_fail_mmap_n` 故障注入计数。
   - 为避免懒加载字体 `mmap(PROT_READ, MAP_PRIVATE, fd >= 0, 0)` 干扰帧缓冲/表面/内存池（均为匿名 `MAP_ANONYMOUS` 或 `fd == -1` / `/dev/fb`）的测试计数与 OOM 故障注入：
     - `__wrap_mmap` 对只读常规文件映射（`fd >= 0 && (flags & MAP_PRIVATE) && prot == PROT_READ`）直接透传 `__real_mmap`，不累加 `g_gui_test_counts.mmap` 且不消耗 `g_gui_test_fail_mmap_n`；对应的 `__wrap_munmap` 同步通过小表或匿名范围区分不误扣计数；
     - `gui_native_fixture.c` 的测试 teardown 调用 `gfx_font_default_reset_for_test()` 清理单例句柄，保证用例间零串扰。

---

## 6. `user/terminal` 等宽 TTF 渲染升级

### 6.1 `term_font_t` 抽象（`user/terminal/terminal_fonts.h`）

将 `terminal_render_t`、`terminal_wm_render_t`、`terminal_display_t`、`terminal_wm.c`、`terminal.c` 对 `const psf2_t *font` 的直接依赖替换为统一只读句柄 `term_font_t`：

```c
typedef struct term_font {
    uint32_t         width;        /* 单元格像素宽（cell_w >= 4） */
    uint32_t         height;       /* 单元格像素高（cell_h >= 8） */
    int32_t          ascender;     /* 基线偏移（px） */
    uint32_t         pixel_height; /* TTF 渲染字号（px） */
    bool             is_psf2;      /* false = TTF A8 模式；true = 应急 PSF2 1-bpp 模式 */
    gfx_font_face_t *ttf;          /* TTF 模式下非 NULL */
    const psf2_t    *psf2;         /* 应急模式下非 NULL */
} term_font_t;

const term_font_t *term_font_for_scale(uint32_t scale_pct);
bool               term_font_from_psf2(const psf2_t *psf, term_font_t *out);
```

- **单元格几何对齐**：按 `scale_pct` 计算 `cell_h = gui_dp_to_px(16, scale_pct)`（100%→16, 125%→20, 150%→24, 200%→32）与 `cell_w = max(advance_mono, cell_h / 2)`，保持既有行列数与缩放步进语义。
- **渲染管线升级**：
  - **全屏 `/dev/fb`（`user/terminal/terminal_render.c`）**：TTF 模式下先以 `bg` 填充单元格矩形，再对 `gfx_font_get_glyph()` 返回的 A8 位图调用 `gfx_draw_glyph_alpha()`；应急 PSF2 模式保留原 `gfx_draw_glyph()` 1-bpp 路径。
  - **窗口化 SHM（`user/terminal/terminal_wm_render.c`）**：TTF 模式下将 A8 覆盖率以纯整数 `(fg * a + bg * (255 - a) + 127) / 255` 混合写入 `shadow` 缓冲，零浮点、零 syscall。
- **内嵌裁剪**：
  - 删除 `user/terminal/terminal_font_{10x20,12x24,16x32}.psf` 与 `user/terminal/app.mk` 中对应的 3 条 `objcopy` 规则。
  - 通过 `CONFIG_TERM_EMBED_FALLBACK ?= 1` 控制仅保留 1 份 `terminal_font.psf`（8×16，2.0 KiB）作为 `/usr/share/fonts/mono.ttf` 丢失时的单用户恢复兜底（置 `0` 时 `terminal.elf` 达到 0 B 内嵌字体）。
  - `term_font_from_psf2()` 同时供 `hosttests/cases/test_terminal_suite.c` 中合成 `psf2_t` 测试用例（lines 2001, 2043, 3927–3938, 4581–4585, 4632–4638）平滑包装，无需重写全部终端核心单元测试。

---

## 7. `tools/wm-viewer` 清理与内核基线

- **`tools/wm-viewer`**：删除死代码 `tools/wm-viewer/wm_viewer_font.h`（195 KB / 35.1 KiB `.rodata`），移除 `tools/wm-viewer/Makefile:90` 对它的依赖，补入 `gfx_font.o`、`gfx_ttf_stb.o` 与 `-lm`，并将 `OS01_HOST_FONT_DIR` 默认指向仓库 `assets/fonts`。
- **`kernel/driver/font.psf`**：保持 2.0 KiB 不变，明确记录为内核早启/panic 的不可消除基线。

---

## 8. 测试策略、黄金回归与工程门禁

1. **新增/更新 Host 单元测试**：
   - 新增 `hosttests/cases/test_gfx_font_ttf.c`：覆盖 `.ttf`/`.otf`/`.ttc` 加载、非法/截断/超大文件拒绝（`EINVAL`）、`OS01_FONT_DIR` 优先级、LRU 缓存驱逐、多字号无级缩放（12/14/18/24/36/48px 度量严格递增）、CJK 查表与 Tofu 回退、缺失磁盘字体时的安全降级。
   - 更新 `hosttests/cases/test_gfx_atlas_and_cjk.c`：同步替换旧静态图集硬编码断言（line 64 `500u`、line 65 `67000u`、line 104 `0x9F9Fu`、lines 115/118/136/137 固定像素宽、line 161 `?` vs `？` 逐像素相等），改为验证 `gfx_cjk_atlas_bytes() == 0u`、`gfx_cjk_glyph_count() >= 500u`、CJK 实测非零像素渲染与多缩放宽度严格递增。
   - 更新 `hosttests/cases/test_gui_integration_suite.c` 与 `hosttests/cases/test_gui_platform.c`：验证 TTF 与遗留 `.gfont` v1 双格式加载、5 档角色字号随 `scale_pct` 严格递增，以及 `gui_test_runtime` 下 `mmap` 计数与 OOM 故障注入零串扰。
   - 更新 `hosttests/cases/test_terminal_suite.c`：用 `term_font_from_psf2()` 包装既有合成 `psf2_t` 用例，并新增 `mono.ttf` 单元格对齐、A8 抗锯齿渲染、运行时缩放切换回滚与缺失 `mono.ttf` 时降级至 8×16 应急 PSF2 的测试用例。
2. **黄金 PPM 视觉回归**：
   - 更新 `tools/tests/test_wm_m3_golden.sh`、`tools/tests/test_shell_m3_golden.sh`、`tools/tests/test_gui_gallery_golden.sh`（加入 `gfx_font.c`、`gfx_ttf_stb.c`、`-lm`、`-DOS01_HOST_FONT_DIR=...`），通过 `--update` 刷新 `tests/golden/{gui6a,gui6b,gui6d}/manifest.sha256` 并抽检生成的 PPM 图像。
3. **强制工程门禁**：
   - 符号纯净审计：`llvm-nm -D build/<profile>/libgfx/lib/libgfx.so` 确认 **0 个 `stbtt_*` 导出符号**，`DT_NEEDED` 仅含 `/lib/libc.so` 与 `/lib/libm.so`；
   - `python3 scripts/audit_libc_api.py --audit`；
   - `make PROFILE=x86_64-clang check-fonts check-test-catalog check-scenarios test-host`；
   - 双架构（`x86_64-clang` & `aarch64-clang`）编译 `lib` + `user` + `audit_user_pie.py` + `test-archive-audit`；
   - `check-image-budget` 验证 `base` 镜像预算零回归；
   - 双架构 QEMU E2E：`terminal-wm` 与 `gui-desktop` 套件通过。
