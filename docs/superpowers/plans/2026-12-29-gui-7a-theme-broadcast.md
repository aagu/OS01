# GUI-7A 实施计划：MD3 Theme Token 单一真源、`wm.ipc` 主题广播与 WM SSD 策略解耦

- **关联规格**：`docs/superpowers/specs/2026-12-29-gui-7a-theme-broadcast-design.md`（已获 Subagent 评审 `APPROVE`）
- **目标分支**：`feat/gui-7a-theme-broadcast`（基线 `44dfb63`）
- **交付方式**：6 个独立可编译、可审计的原子提交，完成后导出 `git format-patch` 归档与 `APPLY.md`

---

## 提交切分与逐步实施清单

### Commit 1：`docs(gui-7a): add design spec and implementation plan`
- **新增文件**：
  - `docs/superpowers/specs/2026-12-29-gui-7a-theme-broadcast-design.md`
  - `docs/superpowers/plans/2026-12-29-gui-7a-theme-broadcast.md`
- **验证**：文档链接与结构自检。

---

### Commit 2：`libui: scaffold libui_theme.a MD3 design token SSOT and hosttests`
- **新增文件**：
  - `libui/Makefile`：参照 `libwm/Makefile` 的单目录多产物模式，现阶段构建并安装 `libui_theme.a` 与 `usr/include/ui/theme.h`，生成 `$(BUILD_DIR)/.libui_theme_objlist.stamp` 供归档审计。
  - `libui/include/ui/theme.h`：定义 `ui_seed_t`、`ui_color_scheme_t`、圆角/4dp 间距/字号/State Layer Alpha/Chrome 几何常量、`ui_ssd_style_t`、`ui_clamp_scale_pct()`、`ui_dp_to_px()`、`ui_hairline_px()`，以及 `ui_theme_palette_get()`、`ui_theme_resolve_ssd_style()`、`ui_theme_parse_seed()`、`ui_theme_seed_name()`。
  - `libui/src/ui_theme.c`：8 套预设色板（与 `libgfx/gfx_tokens.c` 逐像素等价）、查表回退、SSD 样式解析与 seed 名称解析。
  - `hosttests/cases/test_ui_theme.c`：声明 `@os01-test` 元数据（含 `link: ui-theme` 与合规 `scenarios:` 条目，同步在 `qemutests/scenarios/` 或 `scenario_catalog.py` 既有域登记并通过 `scenario_catalog.py --check`），覆盖：
    - 8×19 色板与 `gfx_palette_get()` 逐字段等价性断言；
    - 越界 seed 回退 `UI_SEED_SAGE`；
    - `ui_theme_resolve_ssd_style()` 全字段非零校验、`focus_ring_dp` 钳位 `[0, 2]`、`dark_shadow` 同步；
    - `ui_theme_parse_seed()` 大小写不敏感与非法输入；
    - `ui_clamp_scale_pct()` / `ui_dp_to_px()` / `ui_hairline_px()` 边界值。
- **修改文件**：
  - `mk/profiles/x86_64-clang.mk`：新增 `LIBUI_BUILD_DIR := $(BUILD_DIR)/libui`。
  - `mk/profiles/aarch64-clang.mk`：新增 `LIBUI_BUILD_DIR := $(BUILD_DIR)/libui`，并在第 344 行 `SYSROOT_STAGES :=` 中加入 `libui`（位于 `libwm` 与 `gui` 之间）。
  - `mk/components/sysroot.mk`：`SYSROOT_STAGES ?=` 加入 `libui`，新增 `$(STAMPS_DIR)/libui-install.stamp`（依赖 `$(STAMPS_DIR)/libc-install.stamp`）。
  - `mk/components/test-static.mk`：`test-archive-audit` 依赖加入 `$(STAMPS_DIR)/libui-install.stamp`，为 build 与 staging 两处 `libui_theme.a` 添加 `audit_archive_members.py` 校验。
  - `hosttests/mk/gui.mk`：新增 `$(GUI_HOST_DIR)/ui_theme.o` 编译规则与 `LINK_CFLAGS_ui-theme` / `LINK_GROUP_ui-theme` / `LINK_LDFLAGS_ui-theme`。
  - 运行 `make PROFILE=x86_64-clang regen-test-catalog` 重新生成并提交 `mk/generated/test-link-rules.mk`、`mk/generated/test-registry.mk`、`mk/generated/test-scope.mk`。
  - `libgfx/gfx_tokens.h` 与 `libgui/include/gui/gui_theme.h`：添加注释标明单一真源已迁移至 `<ui/theme.h>`，保留过渡兼容。
- **阶段验收**：
  - `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang lib test-archive-audit`
  - `TMPDIR=/tmp make -j4 PROFILE=aarch64-clang lib test-archive-audit`
  - `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog test-host-case CASE=test_ui_theme`

---

### Commit 3：`libwm: add WM_CAP_THEME, theme_changed broadcast, shell_set_theme, and dp scale helpers`
- **修改文件**：
  - `libwm/include/wm/wm_scale.h`：新增 `wm_scale_clamp_pct()`（`[100, 300]` 连续钳位）、`wm_scale_dp_to_px()`、`wm_scale_hairline_px()`，注释明确其与离散 `wm_scale_normalize()` 的区别。
  - `libwm/proto/wm.ipc`：
    - `wm_cap_flags` 新增 `WM_CAP_THEME = 1 << 8`；
    - 新增 `req 0x0018 shell_set_theme [obj=root, transport=unix, cap=WM_CAP_SHELL_MGMT]`（含 `[range=0..255]` / `[range=0..0]` 等校验约束）；
    - 新增 `evt 0x0110 theme_changed [obj=root, cap=WM_CAP_THEME]`。
  - 运行 `python3 scripts/gen_ipc.py` 重新生成 `libwm/include/wm/wm_proto_{wire,client,server}_gen.h` 与 `libwm/src/wm_proto_{common,client}_gen.c`、`libwm/server/wm_proto_server_gen.c`。
  - `libwm/include/wm/wm.h`：`wm_callbacks_t` 尾部追加 `on_theme_changed`，声明 `wm_shell_set_theme()`。
  - `libwm/src/wm_client.c`：
    - 握手 `WM_REQ_HELLO`：当 `client->callbacks.on_theme_changed != NULL` 时置位 `WM_CAP_THEME`；
    - 在 `wm_proto_client_callbacks_t` 注册 `.on_theme_changed = cli_on_theme_changed` 转发至用户回调；
    - 实现 `wm_shell_set_theme()`。
- **阶段验收**：
  - `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-wm-proto lib`
  - `TMPDIR=/tmp make -j4 PROFILE=aarch64-clang lib`
  - `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case CASE=test_wm_proto_idl`
  - `llvm-readelf -d build/x86_64-clang/libwm/lib/libwm.so` 与 `aarch64-clang` 版本确认 `DT_NEEDED` 仅有 `/lib/libc.so`。

---

### Commit 4：`wm: decouple SSD rendering policy into wm_ssd_style_t and broadcast theme_changed`
- **修改文件**：
  - `user/wm/wm_scene.h`：移除 `#include <gfx_tokens.h>`；新增 `WM_SSD_DEFAULT_*` 常量（替换第 21-23 行 `WM_SSD_TITLE_H`/`WM_SSD_CLOSE_W`/`WM_SSD_CLOSE_H` 中的 `GFX_CHROME_*` 引用）与 `wm_ssd_style_t`；`wm_scene_t.theme_seed`（第 165 行）改为 `uint32_t` 并新增 `wm_ssd_style_t ssd_style`；声明 `wm_ssd_style_init_default()` 与 `wm_scene_apply_ssd_style()`。
  - `user/wm/wm_scene.c`：
    - 第 406、408 行 `GFX_SEED_SAGE`/`GFX_FOCUS_RING_DP_DEFAULT` 改为 `0u`；
    - 初始化 `ssd_style`（与 Sage Light 等价的中性默认值）；
    - 将全文件（第 111、474-494、1628、1644-1645、2269、2338-2340、2511 行）的 `gui_clamp_scale_pct()`/`gui_dp_to_px()`/`gui_hairline_px()` 与 `GFX_CHROME_*`/`GFX_RADIUS_WINDOW` 全部替换为 `wm_scale_*` 与 `scene->ssd_style.*`；
    - 实现 `wm_scene_apply_ssd_style()`（几何变化时刷新全部窗口 SSD 并触发 `wm_scene_relayout()`）。
  - `user/wm/wm_render.c`：移除 `#include <gfx_tokens.h>` 与 `gfx_palette_get()`；`ssd_draw_ctx_t` 改持 `const wm_ssd_style_t *style`；全部 17 个色槽、`pressed_alpha`、`dark_shadow` 与 `wm_scale_*` 从 `style` / `wm_scale.h` 读取。
  - `user/wm/wm_main.c`：第 326 行 `gfx_seed_t opt_seed = GFX_SEED_SAGE;` 改为 `uint32_t opt_seed = 0u;`，第 375、377、379、381 行 `GFX_SEED_SAGE`/`SLATE`/`ORCHID`/`CLAY` 改为 `0u`/`1u`/`2u`/`3u`。
  - `user/wm/wm_server.h` / `user/wm/wm_server.c`：
    - `wm_server_t` 增加 `uint32_t theme_generation`（初始化为 `1u`）；
    - `srv_on_hello()` 在 `c->is_tcp` 分支外协商 `WM_CAP_THEME`，并在发出 `WM_EVT_WELCOME` 后发送初始 `WM_EVT_THEME_CHANGED`；
    - 实现 `srv_on_shell_set_theme()` 并在服务端回调表中注册 `.on_shell_set_theme = srv_on_shell_set_theme`；
    - `srv_on_shell_set_config()` 第 1982 行 `GFX_SEED_CLAY` 改为 `3u`、第 2001 行移除 `(gfx_seed_t)` 强转，并在修改主题字段（且不含 `WM_SHELL_CFG_SCALE`）时调用 `broadcast_theme_changed()`；
    - `wm_server_set_scale()` 广播 `WM_EVT_OUTPUT_SCALE` 后同步调用 `broadcast_theme_changed()`。
- **新增测试**：
  - `hosttests/cases/test_wm_theme_broadcast.c`（声明 `@os01-test` 元数据，含 `link: wm-theme-broadcast` 与合规 `scenarios:` 条目），并在 `hosttests/mk/wm.mk` 中定义 `LINK_CFLAGS_wm-theme-broadcast`、`LINK_GROUP_wm-theme-broadcast`、`LINK_LDFLAGS_wm-theme-broadcast`，随后运行 `make PROFILE=x86_64-clang regen-test-catalog` 更新并提交 `mk/generated/test-{link-rules,registry,scope}.mk`。覆盖：
    1. 协商 `WM_CAP_THEME` 的客户端握手后立即收到 `generation == 1` 的初始快照；
    2. 未协商 `WM_CAP_THEME` 的客户端不收到多余事件；
    3. 非特权 UNIX 客户端调用 `wm_shell_set_theme()` 被拒返回 `WM_ERR_PERMISSION`；
    4. 特权 Shell 调用 `wm_shell_set_theme()` 更新 `scene->ssd_style`（含自定义颜色与几何变更触发 relayout）并向协商客户端广播 `generation == 2`；
    5. `wm_client_set_scale()` 变更缩放时同步广播 `theme_changed`（含更新后的 `scale_pct` 与 `form_factor`）；
    6. 旧 `wm_shell_set_config()` 更改 `dark_mode`/`focus_ring_dp` 仍兼容触发广播。
- **阶段验收**：
  - `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog test-host-case CASE=test_wm_theme_broadcast`
  - `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case CASE=test_desktop_wm_e2e`
  - 双架构构建 `user/wm`（确认 `user/wm/app.mk` 不链接 `-lui_theme`）。

---

### Commit 5：`wm_shell,terminal: wire libui_theme.a SSD push and live WM_EVT_THEME_CHANGED hot-reload`
- **修改文件**：
  - `user/wm_shell/app.mk`：`APP_LDLIBS` 增加 `-lui_theme`。
  - `user/wm_shell/shell_wm_bridge.c`（注：`shell_state.{h,c}` 与 `shell_wm_bridge.h` 保持不变，仍沿用 `gfx_seed_t`，仅在 `push_wm_theme()` 边界处转换为 `(ui_seed_t)br->state.seed`）：
    - 引入 `<ui/theme.h>`；
    - 新增 `push_wm_theme(shell_wm_bridge_t *br)`（门控 `if (!br->state.privileged) return;`），调用 `ui_theme_resolve_ssd_style()` 填充 `wm_req_shell_set_theme_t` 并发送 `wm_shell_set_theme()`；
    - 在 `shell_wm_bridge_init()` 握手成功后、Control Center 主题意图执行时、`desktop_config_watch` 检测到主题/深浅色/焦点环变化时调用 `push_wm_theme()`。
  - `user/terminal/app.mk`：`APP_LDLIBS` 增加 `-lui_theme`。
  - `user/terminal/terminal_wm_theme.{h,c}`：切换为 `#include <ui/theme.h>`、`ui_seed_t`、`ui_theme_palette_get()`、`ui_theme_parse_seed()`、`ui_theme_seed_name()`。
  - `user/terminal/terminal_wm.h`：`terminal_wm_config_t` 新增 `bool theme_pinned_by_cli;`。
  - `user/terminal/terminal.c`：第 243 行 `GFX_SEED_SAGE` 改为 `UI_SEED_SAGE`；`--dark`/`--light` 置位 `theme_pinned_by_cli = true`；`--seed` 检查 `term_wm_theme_parse_seed()` 返回值，仅在返回 `true` 时置位 `theme_pinned_by_cli = true`。
  - `user/terminal/terminal_wm.c`：第 1033 行 `GFX_SEED_SAGE` 改为 `UI_SEED_SAGE`；注册 `.on_theme_changed = on_wm_theme_changed`，非 pinned 且 `(seed, dark)` 变化时调用 `term_wm_theme_resolve()` 并触发全屏脏区重绘提交。
  - `hosttests/cases/test_gui6e_terminal_monitor.c`：适配 `ui_seed_t` / `UI_SEED_*`。
  - `hosttests/mk/terminal.mk`：更新第 59 行 `terminal_wm_render.o` 与第 63-67 行 `terminal_wm_theme.o` 依赖（加入 `-I$(TESTS_DIR)/libui/include` 与 `$(TESTS_DIR)/libui/include/ui/theme.h`），并在 `LINK_GROUP_terminal-suite` 与第 82 行 `LINK_GROUP_gui6e-terminal-monitor` 中加入 `$(GUI_HOST_DIR)/ui_theme.o`。
  - `hosttests/mk/gui.mk`：第 685 行 `$(GUI_WM_SHELL_DIR)/%.o` 编译规则增加 `-I$(TESTS_DIR)/libui/include`，第 258 行 `LINK_GROUP_desktop-wm-e2e` 增加 `$(GUI_HOST_DIR)/ui_theme.o`。
- **阶段验收**：
  - `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case CASE=test_gui6e_terminal_monitor`
  - `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case CASE=test_terminal_suite`
  - `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case CASE=test_desktop_suite`
  - `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case CASE=test_desktop_wm_e2e`
  - `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case CASE=test_shell_layout_and_apps`
  - 双架构构建 `wm`、`wm_shell`、`terminal`、`settings`、`files`、`packages` 并运行 `python3 tools/tests/audit_user_pie.py`。

---

### Commit 6：`docs(gui): lock in 4-library GUI architecture boundaries and mark GUI-7A complete`
- **修改文件**：
  - `docs/gui/gui.md`：记录最终四库架构边界（`libgfx` / `libinput` / `libwm` / `libui` + 冻结退役的 `libgui`）、WM SSD 机制与策略分离、`WM_CAP_THEME` 与 `WM_EVT_THEME_CHANGED` 协议说明。
  - `docs/roadmap.md`：更新 `GUI-7A` 状态为已闭环，并记录已锁定的四库边界与 `libinput` 独立拆分方向。
  - `docs/changelog.md`：追加 `GUI-7A` 闭环条目。

---

## 最终统一验收门禁（全部实测通过后才交付）

```bash
python3 scripts/audit_libc_api.py --audit
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-wm-proto check-test-catalog test-archive-audit
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case CASE=test_ui_theme
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case CASE=test_wm_proto_idl
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case CASE=test_wm_theme_broadcast
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case CASE=test_gui6e_terminal_monitor
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case CASE=test_terminal_suite
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case CASE=test_desktop_suite
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case CASE=test_desktop_wm_e2e
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case CASE=test_shell_layout_and_apps
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang lib
TMPDIR=/tmp make -j4 PROFILE=aarch64-clang lib test-archive-audit
```
并同步验证双架构 `wm` / `wm_shell` / `terminal` 动态 PIE 构建与 `audit_user_pie.py`、以及 `libwm.so` 仅依赖 `/lib/libc.so`。
