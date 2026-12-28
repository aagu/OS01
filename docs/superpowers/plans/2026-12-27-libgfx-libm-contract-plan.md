# libgfx 依赖 libm 契约收敛实施计划

> **Goal**: 按 Option C 收敛 `libgfx` 对 `libm` 的依赖契约：删除过时的用户态零浮点汇编审计，最小化补齐 `libm`（`cos`/`acos`/`pow`），切换 `libgfx/gfx_ttf_stb.c` 直接使用 `<math.h>` 并对齐所有静态 `-lgfx` 消费者的 `-lm` 链接契约，最后更新活跃文档并完成双架构静态审计、宿主测试与 QEMU E2E 验证。
>
> **Architecture**: 双架构（`x86_64` 与 `aarch64`）内核已完整支持 EL0/Ring3 硬件 FP/SIMD 上下文切换；内核态 `libk.a` 仍保持严格零浮点隔离（由 `scripts/audit_libc_api.py` 守门），用户态 `libm` 放开硬件 FP 并稳定导出 19 个标准数学符号。
>
> **Tech Stack**: C11, Clang/lld (`x86_64-clang`, `aarch64-clang`), GNU Make, Python 3 静态审计脚本, Host C 测试, QEMU/UEFI E2E 测试。
>
> **Design Spec**: `docs/superpowers/specs/2026-12-27-libgfx-libm-contract-design.md`

---

## 全局约束

- **保持最小改动**：仅新增 `cos.c`、`acos.c`、`pow.c` 三个自包含 C11 文件，不改动原有 16 个 vendored musl 文件。
- **彻底删除过时审计**：完整移除 `scripts/audit_libm_asm.py` 与 `test-libm-asm` 目标及活跃文档引用，不保留废弃桩。
- **静态与动态双模式一致**：`USER_DYNAMIC_PROGRAMS=""` 纯静态构建与默认动态构建均须通过链接与符号审计。
- **不改写历史文档**：仅更新活跃文档（`roadmap.md`、`libc.md`、`gui.md`、`suites.md`、`musl-libc-algorithms.manifest`）。

---

## Task 1：删除过时的用户态零浮点汇编审计

- [x] 删除 `scripts/audit_libm_asm.py`。
- [x] 从 `mk/components/test-static.mk` 移除 `test-libm-asm` 目标定义及聚合依赖。
- [x] 验证 `make PROFILE=x86_64-clang check-test-catalog` 通过。
- [x] 提交：`build(libm): remove obsolete zero-FP disassembly audit (audit_libm_asm)`。

---

## Task 2：最小化扩展 `libm`（`cos` / `acos` / `pow`）与 ULP Oracle 测试

- [x] 新增 `libc/math/cos.c`、`libc/math/acos.c`、`libc/math/pow.c`（C11 硬件 FP 实现，完整处理 `NaN`/`±Inf`/`±0`/负底数等 IEEE-754 边界）。
- [x] 更新 `libc/include/math.h` 声明与 `libm` 构建清单，将三者编入 `libm.a` 与 `libm.so`（不编入 `libk.a`）。
- [x] 更新 `scripts/audit_libc_api.py` 预期符号集合为 19 个（确保 `libm.a` 19/19、`libk.a` 0 leaked）。
- [x] 在 `hosttests/test_libc_math.c` 补充 `cos`/`acos`/`pow` 的宿主 glibc/libm oracle ULP 校验与边界用例。
- [x] 运行宿主测试 `test_libc_math` 与双架构 `test-libc-api-audit`、`test-archive-audit`。
- [x] 提交：`feat(libm): add minimal cos, acos, pow and ULP oracle tests`。

---

## Task 3：切换 `libgfx` 直接使用 `<math.h>`/`-lm` 并对齐消费者

- [x] 清理 `libgfx/gfx_ttf_stb.c`：移除 11 个静态 `gfx_stb_*` 数学函数及 `STBTT_*` 数学宏覆盖，包含 `<math.h>`，将 `gfx_stb_floor` 替换为 `floor`。
- [x] 对齐所有静态/混合链接 `-lgfx` 的用户态 `user/*/app.mk`，在 `-lgfx` 后显式补充 `-lm`。
- [x] 同步更新 `qemutests/gui_build_audit.py` 与 `hosttests/mk/terminal.mk` 的 `-lm` 链接规则。
- [x] 验证双架构 `libgfx.so`（`DT_NEEDED` 含 `/lib/libm.so`，无 `stbtt_*`/`gfx_stb_*` 导出）与 `libgfx.a` 符号表。
- [x] 验证双架构动态与纯静态（`USER_DYNAMIC_PROGRAMS=""`）GUI 用户态 ELF 链接，以及 `test-gui-build-audit` 与全部 7 个 GUI/TTF/WM/Terminal 宿主测试。
- [x] 提交：`refactor(libgfx): link libm directly and align static consumers`。

---

## Task 4：更新活跃文档、补齐 Spec/Plan 并完成双架构 QEMU E2E 验证

- [x] 更新 `docs/roadmap.md`（标记 P3 GUI `libgfx` 依赖 `libm` 条目完成并补充双架构 EL0 FP/SIMD 因果说明）。
- [x] 更新 `docs/libc/libc.md`、`docs/gui/gui.md`、`docs/testing/suites.md` 与 `thirdpart/musl-libc-algorithms.manifest`，移除过时的 `test-libm-asm` 与零浮点限制描述。
- [x] 提交文档更新：`docs: close libgfx-libm roadmap item and remove obsolete test-libm-asm references`。
- [x] 将本 Spec 与 Plan 文档纳入仓库并提交：`docs: add spec and implementation plan for libgfx-libm contract`。
- [x] 补全双架构外部依赖包缓存并运行完整构建与 QEMU E2E 验证：
  - `make -j4 PROFILE=x86_64-clang OFFLINE=1 lib`
  - `make -j4 PROFILE=aarch64-clang OFFLINE=1 lib`
  - `make -j4 PROFILE=x86_64-clang OFFLINE=1 test-qemu SUITE=gfx`
  - `make -j4 PROFILE=x86_64-clang OFFLINE=1 test-qemu SUITE=terminal-wm`
  - `make -j4 PROFILE=aarch64-clang OFFLINE=1 test-aarch64-terminal-wm`
