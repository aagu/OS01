# libgfx 依赖 libm 契约收敛设计规格（Option C）

- **日期**：2026-12-27
- **状态**：已实施并验证
- **对应 Roadmap 条目**：`docs/roadmap.md` P3 GUI — `libgfx` 依赖 `libm` 契约收敛
- **实现计划**：`docs/superpowers/plans/2026-12-27-libgfx-libm-contract-plan.md`

---

## 1. 背景与因果前提

### 1.1 问题现状

`libgfx/gfx_ttf_stb.c` 在启用 `stb_truetype`（`STB_TRUETYPE_IMPLEMENTATION`）时，通过 `STBTT_*` 宏自实现了一套 11 个静态数学 helper（`gfx_stb_floor`/`ceil`/`sqrt`/`pow`/`fmod`/`cos`/`acos`/`fabs` 等，以及对应的宏绑定），以规避 `libgfx` 直接依赖 `libm`。然而随着 `libgfx` 其余模块（如 `gfx_font.c` / `gfx_m3_primitives.c`）和 `libgfx.so` 已经链接 `-lm`，这种历史绕行带来了三类问题：

1. **静态/动态链接契约分裂**：`libgfx.so` 已显式 `NEEDED /lib/libm.so`，而部分静态链接 `-lgfx` 的用户态目标、宿主测试或构建审计脚本未统一携带 `-lm`，导致静态链接模式下容易出现未定义符号。
2. **重复维护低精度数学实现**：`libgfx/gfx_ttf_stb.c` 中重复维护泰勒级数/牛顿迭代的 `cos`/`acos`/`pow`/`sqrt`/`fmod` 等实现，与标准 `libc/math` 脱节。
3. **过时的用户态零浮点审计**：`scripts/audit_libm_asm.py` 及 `mk/components/test-static.mk` 中的 `test-libm-asm` 仍强制审计 `libm.a` 不含任何硬件 FP/SIMD 指令（SSE/AVX/NEON）。

### 1.2 核心因果前提（为何原约束已过时）

要求用户态 `libm` 满足「零浮点指令」的唯一必要前提，是内核**尚未**在多架构上完整支持用户态（Ring 3 / EL0）浮点与 SIMD 寄存器上下文的保存、恢复与切换。

当前 OS01 已在双架构上满足完整的用户态硬件 FP/SIMD 上下文切换前提：
- **`x86_64`**：内核已完成 FXSAVE/XSAVE 用户态 FPU/SSE 上下文保存与恢复。
- **`aarch64`**：内核已完成 EL0 FP/SIMD（`CPACR_EL1.FPEN` 与 `q0–q31`/`FPCR`/`FPSR`）上下文保存与恢复。

在此前提下：
- **内核态零浮点隔离仍必须保留**：`libk.a`（以及内核代码）不得引入任何 `libm` 或浮点依赖，由 `scripts/audit_libc_api.py` 持续守门。
- **用户态 `libm` 零浮点审计已失去成立前提**：继续要求用户态 `libm` 禁用硬件 FP/SIMD 指令既无安全收益，又阻碍标准 `<math.h>` 扩展，应当直接删除而非继续打补丁。

---

## 2. 方案选型与契约设计（Option C）

### 2.1 选型结论

采用 **Option C（最小化扩展 `libm` + `libgfx` 直接依赖 `<math.h>`/`-lm` + 删除过时零浮点审计）**：

- **不扩大 `libm` 范围**：仅补齐 `stb_truetype` 实际缺失的 3 个标准数学函数（`cos`、`acos`、`pow`），原有 16 个 vendored musl 基础代数/舍入函数保持不动。
- **不维持手工数学副本**：删除 `libgfx/gfx_ttf_stb.c` 中全部 11 个静态 `gfx_stb_*` 数学函数及 `STBTT_*` 覆写宏，统一改用 `<math.h>`，并将内部 `gfx_stb_floor(...)` 调用替换为 `floor(...)`。
- **不保留过时审计**：删除 `scripts/audit_libm_asm.py` 与 `test-libm-asm` 测试目标及活跃文档引用；内核 `libk.a` 零泄漏审计继续由 `scripts/audit_libc_api.py` 承担。

### 2.2 `libm` 导出契约

扩展后 `libm.a` / `libm.so` 稳定导出 **19 个**标准 `<math.h>` 符号（原有 16 个 + 新增 3 个）：

- **原有 16 个（vendored musl，保持不变）**：
  `ceil`, `ceilf`, `copysign`, `copysignf`, `fabs`, `fabsf`, `floor`, `floorf`, `fmod`, `fmodf`, `round`, `roundf`, `sqrt`, `sqrtf`, `trunc`, `truncf`
- **新增 3 个（自包含 C11 硬件 FP 实现）**：
  - `libc/math/cos.c`：`double cos(double x)` — 象限归约（Cody-Waite 风格高精度 `pi/2` 分解）+ 高阶 minimax/Chebyshev 多项式逼近，正确处理 `NaN`/`±Inf`/`±0.0`。
  - `libc/math/acos.c`：`double acos(double x)` — 分段有理/多项式逼近（$|x| \le 0.5$ 直接展开，$|x| > 0.5$ 经半角恒等式 $\arccos(x) = 2\arcsin(\sqrt{(1-x)/2})$ 规约），域外 $|x| > 1$ 返回 `NaN`。
  - `libc/math/pow.c`：`double pow(double x, double y)` — 完整处理 IEEE-754 边界（$y=\pm 0$、$x=1$、$x=\pm 0$、$x=\pm\infty$、负底数整数/非整数次幂、溢出/下溢），一般正底数路径基于 `ldexp`/`frexp` 与高精度 $\ln$/$\exp$ 展开实现。

**精度与健壮性要求**：
- 对标宿主 glibc/libm oracle（`hosttests/test_libc_math.c`）：在常规定义域与 `stb_truetype` 典型输入下误差控制在低 ULP（`cos` / `acos` / `pow` 均覆盖常规域、边界值、特殊值 `NaN`/`Inf`/`±0` 与负底数奇偶整数次幂）。
- 内核 `libk.a` 必须保持 **0 个** `libm` 符号泄漏（`scripts/audit_libc_api.py` 校验 `libm.a` 19/19、`libk.a` 0 leaked）。

### 2.3 `libgfx` 与消费者链接契约

1. **动态库契约**：`libgfx.so` 显式链接 `-lm`，其 ELF `DT_NEEDED` 包含 `/lib/libc.so` 与 `/lib/libm.so`，不导出任何 `stbtt_*` 或 `gfx_stb_*` 符号。
2. **静态库契约**：`libgfx.a` 允许引用 `<math.h>` 符号（如 `ceil`/`fabs`/`floor`/`sqrt`/`cos`/`acos`/`pow`），不再包含任何 `gfx_stb_*` 符号。
3. **消费者对齐**：
   - 所有静态或混合链接 `-lgfx` 的用户态程序（`user/*/app.mk`）在链接标志中显式包含 `-lm`（置于 `-lgfx` 之后、`-lc` 之前）。
   - `qemutests/gui_build_audit.py` 的链接契约检查同步要求 `-lgfx` 消费者携带 `-lm`。
   - 宿主测试（如 `hosttests/mk/terminal.mk`）链接 `libgfx` 时统一携带 `-lm`。

---

## 3. 实施边界与删除项

- **删除**：
  - `scripts/audit_libm_asm.py`
  - `mk/components/test-static.mk` 中的 `test-libm-asm` 目标及总聚合依赖
  - `libgfx/gfx_ttf_stb.c` 中的 11 个 `gfx_stb_*` 静态数学函数与 `STBTT_*` 数学宏绑定
- **新增 / 修改**：
  - `libc/math/cos.c`、`libc/math/acos.c`、`libc/math/pow.c`
  - `libc/include/math.h`、`libc/Makefile`（或 `libm` 构建清单）、`scripts/audit_libc_api.py`（更新预期符号集为 19 个）
  - `hosttests/test_libc_math.c`（补充 `cos`/`acos`/`pow` 宿主 libm oracle 与边界单测）
  - `libgfx/gfx_ttf_stb.c`、`user/*/app.mk`、`qemutests/gui_build_audit.py`、`hosttests/mk/terminal.mk`
  - 活跃文档：`docs/roadmap.md`、`docs/libc/libc.md`、`docs/gui/gui.md`、`docs/testing/suites.md`、`thirdpart/musl-libc-algorithms.manifest`
- **不触碰**：
  - `docs/` 下的历史归档（`archive/`）、历史 changelog 与旧里程碑文档
  - 已有 16 个 vendored musl 基础数学源码文件

---

## 4. 验证矩阵

| 类别 | 验证项 | 覆盖范围 |
|---|---|---|
| 静态审计 | `test-libc-api-audit`、`test-archive-audit`、`check-test-catalog`、`test-gui-build-audit` | `x86_64-clang` & `aarch64-clang`（`libm.a` 19/19、`libk.a` 0 leaked） |
| 符号审计 | `llvm-readelf` / `llvm-nm` 检查 `libgfx.so`、`libgfx.a`、`libm.so`、`libm.a`、`libk.a` | 双架构 `DT_NEEDED` 与符号表一致性 |
| 宿主测试 | `test_libc_math` 及全部 7 个 GUI/TTF/WM/Terminal 宿主测试 | `cos`/`acos`/`pow` ULP 与边界、TTF 光栅化、CJK/Atlas、WM/Terminal |
| 双架构构建 | 完整 `make lib` + 用户态动态与纯静态（`USER_DYNAMIC_PROGRAMS=""`）ELF 链接 | `x86_64-clang` & `aarch64-clang` |
| QEMU E2E | `test-qemu SUITE=gfx`、`test-qemu SUITE=wm`（x86_64）及 `test-aarch64-wm`（aarch64） | 完整镜像构建、UEFI 启动、GFX/TTF/Tetris/Terminal/WM 端到端冒烟 |
