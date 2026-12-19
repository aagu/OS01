# WB-2：原生开发者工作台闭环实施计划（Rev 2）

> **设计规范**：[`docs/superpowers/specs/2026-12-19-wb2-dev-workbench-design.md`](../specs/2026-12-19-wb2-dev-workbench-design.md)（Rev 2, APPROVED）
> **基线**：`master` (`97057e3`)　**分支**：`feat/wb2-dev-workbench`

## 总体策略与验证门禁

- 按 6 个原子提交分层推进（若前置核查发现 `libgui` 需独立池复用修复，则在 Commit 4 前单独拆出 1 个 `libgui` 修复提交），每一步均保持双架构（`x86_64-clang`、`aarch64-clang`）可编译、宿主测试全绿、无临时调试代码残留。
- **沙箱工具链与诚实报告约束（Clang 14）**：
  - 记录实际使用的主机工具链版本（当前沙箱为 `Debian clang 14.0.6` / `ld.lld 14.0.6`）。
  - 仅在命令真实以退出码 `0` 通过时才报告通过；若不相关目标因 Clang <16 缺少 C23 特性（如 `user/tetris/tetris.c` 的 `case` 后声明）阻塞全量 `make user` / 全量镜像，**不修改不相关源码**，而是针对所有 WB-2 目标独立完成双架构构建、`audit_user_pie.py`、全量 `test-host`、`check-test-catalog` 及可执行范围内的 QEMU 实测，并在 `APPLY.md` 与最终交付报告中明确区分“已实测通过”与“待 Clang 16+ 宿主补跑”的精确命令。
- 实施前先核查两个运行时前提：
  1. `libgui` 中 `gui_widget_set_text()` 是否支持原地覆写/释放旧字符串而不造成 `GUI_NATIVE_POOL_BYTES`（1 MiB）持续增长；若存在持续增长/泄漏，先独立提交 `libgui` 修复与回归单测，再进入 Commit 4。
  2. `mk/components/image.mk` 中 `aarch64` `testd` 镜像（`build/aarch64-clang/image/testd/disk.img`）的 `rootfs.product.manifest` 是否已包含 `wm`、`wm_demo`、`wm_gui_app`、`desktop`、`terminal`、`monitor`、`dte`、`tcc`、`/lib/libwm.so` 及壁纸资源。

---

## Commit 1：设计规范与实施计划文档

- **文件**：
  - `docs/superpowers/specs/2026-12-19-wb2-dev-workbench-design.md`
  - `docs/superpowers/plans/2026-12-19-wb2-dev-workbench-plan.md`
- **提交范围**：仅文档，作为后续代码与测试提交的契约基线。

---

## Commit 2：跨窗口文本剪贴板 IPC（`wm_proto` + `libwm` + `user/wm` + hosttests）

- **修改文件**：
  - `libwm/include/wm/wm_proto.h`：
    - 新增 `WM_CAP_CLIPBOARD (1u << 1)`、`WM_CLIPBOARD_MAX_BYTES 3840u`、`WM_CLIP_MIME_TEXT_UTF8 0u`。
    - 新增 `WM_REQ_CLIPBOARD_SET = 0x000Cu`、`WM_REQ_CLIPBOARD_GET = 0x000Du`、`WM_EVT_CLIPBOARD_DATA = 0x010Au`、`WM_EVT_CLIPBOARD_CHANGED = 0x010Bu`。
    - 定义 4 个 ABI 结构体及 `_Static_assert`（大小 `16/8/16/16` 及 `16 + WM_CLIPBOARD_MAX_BYTES <= WM_MAX_PAYLOAD_BYTES`）。
  - `libwm/include/wm/wm.h` & `libwm/internal/wm_internal.h` & `libwm/src/wm_client.c`：
    - 确认客户端 `RX/TX` 缓冲区容量 `>= 8192` 字节；`wm_connect()` 在 `HELLO` 中宣告 `WM_CAP_SHM_FD | WM_CAP_CLIPBOARD`。
    - `wm_callbacks_t` 尾部追加 `on_clipboard_data`、`on_clipboard_changed`。
    - 实现 `wm_clipboard_set_text()`、`wm_clipboard_request()`、`wm_client_has_capability()`，以及 `WM_EVT_CLIPBOARD_DATA` / `WM_EVT_CLIPBOARD_CHANGED` 解码与回调分发（校验载荷无溢出）。
  - `user/wm/wm_server.h` & `user/wm/wm_server.c` & `user/wm/wm_main.c`：
    - `wm_client_conn_t` 记录 `capabilities`；`wm_server_t` 增加合成器托管的 `clipboard_data[WM_CLIPBOARD_MAX_BYTES]`、`clipboard_len`、`clipboard_mime`、`clipboard_gen`。
    - `WELCOME` 宣告 `WM_CAP_SHM_FD | WM_CAP_CLIPBOARD`。
    - 实现 `WM_REQ_CLIPBOARD_SET` / `WM_REQ_CLIPBOARD_GET` 无溢出校验、能力门控（未协商返回 `WM_ERR_PROTOCOL`）、单调绕回跳过 `0` 的 `clipboard_gen`、其他支持能力客户端的 `WM_EVT_CLIPBOARD_CHANGED` 扇出、及源客户端断连持久化。
    - `wm_main.c` 探针写出 `clip_gen=%u`、`clip_len=%u`。
  - `hosttests/cases/test_wm_proto.c`、`test_wm_client.c`、`test_wm_compositor.c`：
    - 补充剪贴板帧编解码、超长/错长/`object_id != 0`/`reserved != 0`/未协商能力拒绝、`SET`/`GET` 往返、广播扇出、源客户端断开后持久化单测。
- **阶段验收**：
  - `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case CASE=test_wm_proto`（及 `test_wm_client`、`test_wm_compositor`）全绿。
  - 双架构（`x86_64-clang` 与 `aarch64-clang`）编译 `lib` 与 `wm.elf` 零警告通过，并对双架构 `wm.elf` 执行 `tools/tests/audit_user_pie.py` 审计通过。

---

## Commit 3：`user/terminal` 剪贴板快捷键、鼠标划选与 OSC 52（+ hosttests）

- **修改文件**：
  - `user/terminal/terminal_key.h` & `user/terminal/terminal_key.c`：
    - 新增 `term_key_action_t`（`NONE / COPY / PASTE`）与 `term_key_result_t.action`。
    - 在普通 `Ctrl` 分支前精确匹配 `(mods & (TERM_MOD_CTRL | TERM_MOD_SHIFT | TERM_MOD_ALT)) == (TERM_MOD_CTRL | TERM_MOD_SHIFT)`：`0x2E` (`c`) → `COPY`、`0x2F` (`v`) → `PASTE`；`WM_KEY_REPEAT` 吞掉返回 `false`；普通 `Ctrl+C` 保持 `send_sigint = true` 不变。
  - `user/terminal/terminal_core.h` & `user/terminal/terminal_core.c`：
    - 增加按需堆分配的 `osc_buf`（5400B）及 `term_core_set_osc52_cb()` 钩子，在 `term_core_free()` 释放。
    - 实现严格 RFC 4648 Base64 解码、跨读 `ST`（`ESC \`）与 `BEL` 终结、意外控制字节中止回落、空负载清空与 `?` 查询静默拒绝。
  - `user/terminal/terminal_wm_render.h` & `user/terminal/terminal_wm_render.c`：
    - 增加 `term_wm_render_set_selection()`，在渲染单元格时对选区内字符反转前景/背景色。
  - `user/terminal/terminal_wm.c`：
    - `term_wm_app_t` 改为 `calloc()` 堆分配，`PTY_TX_CAP` 扩至 `8192u`。
    - 实现 `on_wm_pointer` 鼠标左键拖选（仅在 resize / `alt_active` 切换时清选区）、`Ctrl+Shift+C` 选区/光标行提取（按 UTF-8 字符边界截断至 `3840B`）、`Ctrl+Shift+V` 异步请求与 `on_clipboard_data` 粘贴（过滤 `0x00`、`\r\n` → `\n`）、`on_error`/`on_disconnect` 清零 `paste_pending`、OSC 52 回调接入、及探针计数 `clipboard_copies` / `clipboard_pastes`。
  - `hosttests/cases/test_terminal_core.c` & `test_terminal_wm.c`：
    - 补充 `Ctrl+Shift+C/V`、`Ctrl+C` SIGINT 负向、修饰键防误触、选区文本提取与 UTF-8 边界截断、OSC 52 合法/非法 Base64 / 跨读 `ST` / `?` 查询拒绝单测。
- **阶段验收**：
  - `test_terminal_core`、`test_terminal_wm`、`test_terminal_render` 全绿。
  - 双架构编译 `terminal.elf` 并通过 `tools/tests/audit_user_pie.py`。

---

## Commit 4：`user/monitor` 64 核 `/proc/stat` 扩展与窗口化面板（+ hosttests）

- **前置独立提交（仅当 `libgui` `gui_widget_set_text()` 存在池增长/泄漏时）**：修复 `libgui` 文本池复用并补充 `libgui` 宿主回归测试。
- **修改文件**：
  - `user/monitor/collect.h` & `user/monitor/collect.c`：
    - `MONITOR_MAX_CPU` `8 → 64`，`MONITOR_STAT_CAP` `1024 → 8320`（`128 + 64 * 128`）。
    - `seen_cpu` 改为 `uint64_t`，先校验 `idx < MONITOR_MAX_CPU` 再使用 `UINT64_C(1) << idx`；`monitor_collect()` 使用 `malloc(MONITOR_STAT_CAP + 1)` 读 `/proc/stat` 并释放。
  - `user/monitor/monitor.c`：
    - `monitor_model` 与 `monitor_sample` 改为 `calloc()` 堆分配并在 `cleanup` 单一路径释放。
    - 扩展 CLI 参数解析（`--windowed`、`--socket`、`--width`、`--height`、`--title`、`--probe`，兼容 `--samples`），无 `--windowed` 时零改动走原 CLI/TTY 路径。
  - `user/monitor/monitor_wm.h` & `user/monitor/monitor_wm.c`（新增）：
    - 纯格式化辅助函数（与 `libgui` 解耦以便主机测试）：总览栏、CPU 行、溢出汇总、进程行。
    - 基于 `libgui`（`GUI_MODE_WINDOWED` + `GUI_INPUT_WINDOWED`）一次性创建固定 `<= 36` 个控件树并在 1s `CLOCK_MONOTONIC` 周期内原地调用 `gui_widget_set_text()` 刷新。
    - 支持窗口缩放重排、`q`/`Q`/关闭按钮/`SIGINT`/`SIGTERM` 退出与 `--probe` 原子写出。
  - `user/monitor/app.mk`：加入 `monitor_wm.c` 与 `-lgui -lwm -lgfx $(USER_RUNTIME_ARCHIVE)`。
  - `hosttests/cases/test_monitor_collect.c`、`test_monitor_model.c`、`test_monitor_wm_format.c` & `hosttests/mk/monitor.mk`：
    - 更新 16/64 核 `/proc/stat` 与越界拒绝用例，新增 `test_monitor_wm_format` 并保持 `monitor.mk` 不依赖 `libgui`/`libwm`。
- **阶段验收**：
  - `test_monitor_collect`、`test_monitor_model`、`test_monitor_render`、`test_monitor_wm_format` 全绿。
  - 双架构编译 `monitor.elf` 并通过 `tools/tests/audit_user_pie.py`。

---

## Commit 5：解禁 `aarch64` `wm`/`terminal-wm` E2E 与工作台闭环门禁

- **修改文件**：
  - `mk/components/image.mk`（如 `aarch64` `rootfs.product.manifest` 缺少 `wm`/`wm_demo`/`wm_gui_app`/`desktop`/`monitor` 或壁纸则补齐）。
  - `qemutests/wm_e2e_test.py`：
    - 新增 `--arch {x86_64,aarch64}`（默认 `x86_64`，保持现有 x86 调用零回归）与 `--qemu` 参数；`aarch64` 下构造 `bochs-display` + `usb_input="direct"` + `modern_virtio_mmio=True` + `pvpanic=True` 的 `MachineProfile`。
  - `qemutests/terminal_wm_e2e.py`：
    - 新增 `--arch {x86_64,aarch64}`（默认 `x86_64`）与 `--qemu` 参数。
    - 新增阶段 7a（`TermA` `Ctrl+Shift+C` → `wm` 探针 `clip_gen/clip_len` → `TermB` `Ctrl+Shift+V` 粘贴校验 + 断连持久化）、7b（粘贴最小 C 源码并 `/bin/tcc` 编译运行 + `/bin/dte` 可用性校验）、7c（`/bin/monitor --windowed --probe` 探针校验与优雅退出）。
  - `qemutests/suites.py` & `qemutests/run_test.py` & `mk/generated/test-dispatch.mk`：
    - 注册 `aarch64-wm`（`timeout_s=180`）与 `aarch64-terminal-wm`（`timeout_s=240`），重生成 `mk/generated/test-dispatch.mk`。
- **阶段验收**：
  - `make PROFILE=x86_64-clang check-test-catalog` 通过。
  - `x86_64` 与 `aarch64` 的 `wm` / `terminal-wm` E2E（SMP=1/2）实测通过（若受沙箱 Clang 14 阻塞全量镜像，按顶部约束透明记录并在 `APPLY.md` 给出精确验证命令）。

---

## Commit 6：路线图与文档收口

- **修改文件**：
  - `docs/roadmap.md`：仅在所有计划门禁已闭环或明确标注验证状态后更新 `WB-2` 进度与近期闭环索引。
  - `docs/changelog.md`：记录 WB-2 实测验证结果。
  - `docs/gui/gui.md`：补充剪贴板协议、`monitor --windowed` 与双架构 E2E 状态。

---

## 全量回归与交付清单

1. `python3 scripts/audit_libc_api.py --audit`
2. `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog test-host HOST_TEST_JOBS=4`
3. 双架构 `lib`、WB-2 目标产物（`wm.elf`、`terminal.elf`、`monitor.elf`、`wm_demo.elf`、`wm_gui_app.elf`）与 `tools/tests/audit_user_pie.py`
4. 双架构 QEMU E2E（`wm`、`terminal-wm`、`aarch64-wm`、`aarch64-terminal-wm`，如实记录沙箱实测结果与任何待 Clang 16+ 补跑项）
5. `git format-patch` 导出补丁包与 `APPLY.md`（author: `aagu <aaguisme@gmail.com>`）
