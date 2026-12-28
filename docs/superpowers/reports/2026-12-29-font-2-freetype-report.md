# FONT-2：FreeType2 Hinting 后端实施与验证报告

> **日期**：2026-12-29
> **Spec**：[`docs/superpowers/specs/2026-12-28-font-2-freetype-hinting-design.md`](../specs/2026-12-28-font-2-freetype-hinting-design.md)
> **Plan**：[`docs/superpowers/plans/2026-12-28-font-2-freetype-hinting.md`](../plans/2026-12-28-font-2-freetype-hinting.md)
> **分支**：`os01-packages` `feat/freetype-2.15.0` (`36670fe`)；`OS01` `feat/font-2-freetype`

## 1. 产物与符号审计

| 项目 | `x86_64-clang` | `aarch64-clang` |
|---|---|---|
| `freetype-dev` `libfreetype.a` | FreeType `2.15.0`（内存-only，零文件流，零 `libm`） | FreeType `2.15.0`（内存-only，零文件流，零 `libm`） |
| `libgfx.a` | 632 KiB，零 `FT_*`/`ft_*` 泄漏 | 590 KiB，零 `FT_*`/`ft_*` 泄漏 |
| `libgfx.so` | 零 `FT_*`/`ft_*` 泄漏（`-z defs`） | 525 KiB，零 `FT_*`/`ft_*` 泄漏（`-z defs`） |
| `test_gfx.elf`（动态 PIE） | 18 KiB，`audit_user_pie.py` PASS | 17 KiB，`audit_user_pie.py` PASS |
| `font_static_probe.elf`（静态 PIE） | 594 KiB，0 `PT_INTERP` / 0 `DT_NEEDED` / 0 undefined，PASS | 569 KiB，0 `PT_INTERP` / 0 `DT_NEEDED` / 0 undefined，PASS |

`libgfx/Makefile` 通过 `ld.lld -r --whole-archive ... --no-whole-archive` + `llvm-objcopy --keep-global-symbols=libgfx/gfx_ttf_backend.syms` 仅保留 6 个 `gfx_ttf_backend_*` 隐藏符号。

## 2. 验证结果

- `os01-packages`：`python3 check.py` OK；`unittest` 28/28 PASS。
- `python3 scripts/audit_libc_api.py --audit`：OK。
- `make PROFILE=x86_64-clang check-test-catalog check-scenarios`：OK（623 scenarios，无漂移）。
- **宿主单测（9/9 PASS）**：
  - `test_gfx_atlas_and_cjk`
  - `test_gfx_font_ttf`（含 `hinting_and_cross_size_cache`：`sans.ttf` `'H'` 14px、`mono.ttf` `'H'` 16px、`cjk.ttf` `'中'` 14px 顶行最大 A8 覆盖率均为 `255`；`14 / 28 / 14 px` 跨字号缓存一致；非零/高位 TTC 索引拒绝）
  - `test_terminal_suite`（含 `0x20–0x7e` 墨迹边界合并与 `x_origin` 对齐）
  - `test_gui6e_terminal_monitor`
  - `test_gui_m3_widgets`
  - `test_gui6f_files`、`test_gui6f_packages`
  - `test_gui6g_settings`、`test_gui6g_sys_service`
- **全部 5 套黄金图（PASS）**：
  - `tools/tests/test_gui_gallery_golden.sh`（4 scenes，`gui6a`）
  - `tools/tests/test_wm_m3_golden.sh`（3 scenes，`gui6b`）
  - `tools/tests/test_shell_m3_golden.sh`（6 scenes，`gui6d`）
  - `tools/tests/test_gui6f_golden.sh`（6 scenes，`gui6f`，已修复 `/mnt/usb0` 侧栏裁切：`sb_w` `168→188dp`、`pw` `220→252dp`）
  - `tools/tests/test_gui6g_golden.sh`（4 scenes，`gui6g`）
- **QEMU 实机预览（`x86_64-clang IMAGE_SET=compat`）**：
  - 100% 缩放下 TUI 与 GUI 中英文均锐利清晰，标准 `em` 字号（较原 `stb_truetype` 约 +16%）。
  - 512 MiB 配置运行 `wm` / `wm_shell` / 双 `terminal` / `monitor` / `files` 正常无崩溃（RSS：`files` 4.8M、`wm_shell` 4.1–5.4M、`terminal` 7.4–8.2M、`monitor` 2.5M）。

## 3. 后续集成前提

- 合入 `OS01` `master` 前，需先合并并发布 `os01-packages` 的 `feat/freetype-2.15.0`（`36670fe`）以产出正式双架构 `freetype-dev` / `freetype-host` 缓存对象。
- 若需补齐完整回归，可在合并前补充：固定测试字体 fixture（双面 TTC、原生 bytecode TT）+ `--wrap` 失败注入用例、客体 `/bin/test_gfx --font-probe` 自动化对拍及 `aarch64` QEMU 冒烟。
