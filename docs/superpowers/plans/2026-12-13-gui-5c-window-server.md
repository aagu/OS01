# GUI-5c 实施计划：Window Server + 合成器（`user/wm`）、多客户端接入与 QEMU E2E

- **状态**：Approved（已通过独立 Subagent 评审）
- **日期**：2026-12-13
- **对应设计规格**：[`docs/superpowers/specs/2026-12-13-gui-5c-window-server-design.md`](../specs/2026-12-13-gui-5c-window-server-design.md)（已 `APPROVE`）
- **目标分支**：`feat/gui-5c-window-server`（基于 `master` `88bc7f2`）
- **目标架构**：`x86_64-clang` 与 `aarch64-clang` 双架构

---

## 1. 实施策略与提交切分总览

GUI-5c 切分为 **6 个边界清晰、每步均可独立编译与验收（strictly bisectable）的原子提交**：

| Commit | 主题 | 主要改动范围 | 本步独立验收门禁 |
|---|---|---|---|
| **Commit 1** | 设计规格与实施计划入库 | `docs/superpowers/specs/2026-12-13-gui-5c-window-server-design.md`、`docs/superpowers/plans/2026-12-13-gui-5c-window-server.md` | 文档完整性与双文档状态校验 |
| **Commit 2** | `user/wm` 纯逻辑层（`wm_rect` + `wm_scene`）与协议服务端（`wm_server`） | 新增 `user/wm/wm_rect.{h,c}`、`user/wm/wm_scene.{h,c}`、`user/wm/wm_server.{h,c}` | `clang -Wall -Wextra -Werror -fsyntax-only` 静态编译无警告校验 |
| **Commit 3** | `user/wm` 合成渲染器、`poll()` 主循环与构建接入 | 新增 `user/wm/wm_render.{h,c}`、`user/wm/wm_main.c`、`user/wm/app.mk`；`user/Makefile`（`USER_DYNAMIC_PROGRAMS` 加入 `wm`） | 双架构 `make lib sysroot user` 编译 `/bin/wm` + `test-static`（含 `gui_build_audit.py`） |
| **Commit 4** | 多进程客户端接入与 `user/desktop` 窗口化衔接 | 新增 `user/wm_demo/{app.mk,wm_demo.c}`、`user/wm_gui_app/{app.mk,wm_gui_app.c}`；修改 `user/desktop/desktop.c`、`user/Makefile`（`USER_DYNAMIC_PROGRAMS` 加入 `wm_demo`、`wm_gui_app`） | 双架构 `user` 全绿 + `test_desktop_audit` 全绿 + `test-libc-api-audit` 全绿 |
| **Commit 5** | 宿主单测闭环（`test_wm_compositor`）与测试目录注册 | 新增 `hosttests/cases/test_wm_compositor.c`；修改 `hosttests/mk/wm.mk`、`config/test-scenarios.json`、`make regen-test-catalog`（更新 `config/test-catalog.json` 与 `mk/generated/test-registry.mk`） | `check-test-catalog`、`check-scenarios`、`test-host-case`（`test_wm_compositor` + `test_wm_proto` + `test_wm_client` + `test_gui_windowed` + `test_desktop_audit`）与 `test-host` 全绿 |
| **Commit 6** | QEMU E2E 套件（`wm`）接入、`docs/roadmap.md` 更新与双架构终验 | 新增 `qemutests/wm_e2e_test.py`；修改 `qemutests/suites.py`、`qemutests/run_test.py`、`mk/components/test-qemu.mk`（`TEST_QEMU_SKIP_HASH_SUITES`）、`config/test-scenarios.json`、`make regen-test-catalog`（同步 `mk/generated/test-dispatch.mk`、`config/test-catalog.json`、`config/test-ci-schedule.json`）、`docs/roadmap.md` | `check-test-catalog` + `check-scenarios` + `check-ci-schedule` + `test-qemu SUITE=wm`（SMP=1/2）+ `test-qemu SUITE=gui-desktop` + 全量双架构终验 |

---

## 2. 分步详细任务清单

### Commit 1：设计规格与实施计划入库

- **文件**：
  - `docs/superpowers/specs/2026-12-13-gui-5c-window-server-design.md`
  - `docs/superpowers/plans/2026-12-13-gui-5c-window-server.md`

---

### Commit 2：`user/wm` 纯逻辑层与协议服务端（`wm_rect`, `wm_scene`, `wm_server`）

1. **`user/wm/wm_rect.h` & `user/wm/wm_rect.c`（纯逻辑层，仅依赖 `<stdint.h>/<stddef.h>/<stdbool.h>`）**
   - 实现 `wm_irect_t`（`int32_t x, y, w, h`）基础几何：
     - `wm_irect_valid`、`wm_irect_contains`、`wm_irect_intersect`、`wm_irect_union`、`wm_irect_clamp`（64 位防溢出计算）。
     - `wm_irect_subtract(a, b, out[4])`：严格按上条/下条/左中块/右中块切分，保证 0–4 个互不重叠输出且面积精确守恒。
     - `wm_rect_list_push` / `wm_rect_list_merge`：合并重叠或相邻且同宽/同高的脏矩形；超出容量上限时折叠为最小包围盒。
     - `wm_occlude_rects(in, in_count, occs, occ_count, out, out_cap)`：工作集上限 `WM_OCCLUDE_WORK_MAX = 128`，超限时折叠包围盒后继续，零堆分配。
2. **`user/wm/wm_scene.h` & `user/wm/wm_scene.c`（纯逻辑层，仅依赖 `<wm/wm_proto.h>` 与 `wm_rect.h`）**
   - 定义窗口状态 `wm_window_t`、全局场景 `wm_scene_t`（`WM_MAX_WINDOWS = 32`）及事件回调表 `wm_scene_ops_t`（`emit_configure` / `emit_key` / `emit_pointer` / `emit_focus` / `emit_grab_state` / `emit_close` / `on_window_destroy`）。
   - 实现 SSD 几何换算：边框 `WM_SSD_BORDER = 2`、标题栏 `WM_SSD_TITLE_H = 24`、关闭按钮 `20×18`、右下角缩放手柄 `WM_SSD_RESIZE_GRIP = 12`、最小内容区 `96×64`、拖拽标题栏屏边最小留边 `32`；支持空标题回退语义标记。
   - 实现 Z-order 窗口栈（`wm_scene_raise`）、级联初始布局（`40 + (idx % 8) * 28, 40 + (idx % 8) * 24`）、`wm_scene_hit_test`（`WM_HIT_{NONE,CLIENT,TITLEBAR,CLOSE_BTN,RESIZE_BR,BORDER}`）。
   - 实现完整交互状态机（`WM_INTERACT_{NONE,MOVE,CLOSE_PRESS,RESIZE}`）：
     - 标题栏左键拖拽移动与双轴屏边夹紧；
     - 关闭按钮按下/移出取消/按钮内松开发 `WM_EVT_CLOSE`；
     - 右下角手柄拖拽发 `WM_EVT_CONFIGURE(RESIZING | ACTIVATED)`，松开去 `RESIZING`，不拉伸旧缓冲、等新尺寸 `COMMIT` 到达后再原子更新几何；
     - 焦点管理（`wm_scene_set_focus` 成对发射 `WM_EVT_FOCUS(0)/(1)`、撤销旧焦点键盘 grab、首次 `COMMIT` 自动置顶聚焦、销毁时回落新顶层）；
     - 指针路由（`pointer_grab_win` 优先，否则按内容区命中触发 `ENTER`/`LEAVE`/`MOTION`/`BUTTON`/`WHEEL`）与显式 grab（授权规则 + 拒绝返回 `(0, 0)` + `Ctrl+Alt+Esc` 安全逃生键）。
3. **`user/wm/wm_server.h` & `user/wm/wm_server.c`（协议/传输与 SHM 生命周期层）**
   - 维护固定客户端数组 `WM_MAX_CLIENTS = 16`、每客户端非阻塞 `rx_buf[8192]` / `tx_buf[16384]`、每窗口双缓冲槽 `slots[2]` + `pending_slots[2]` + 待释放队列 `pending_release[16]`。
   - 实现 `wm_server_listen`、`wm_server_accept`（`O_NONBLOCK` + `SO_PEERCRED` `cred.pid > 0` 绑定 `peer_pid`）、`wm_server_drop_client`（`POLLHUP`/`POLLERR`/EOF/`EPIPE`/`TX 溢出` 时原子回收窗口、交互态、grab、hover、焦点并 `munmap` 全部 `slots[]`/`pending_slots[]`）。
   - 基于 `wm_proto_try_decode_frame()` 实现握手状态机及规格 §5.2 全部 10 条 `WM_REQ_*` 校验与分发：
     - `WM_REQ_HELLO` → `WM_EVT_WELCOME`（版本不符或未握手提前发其他请求返 `WM_ERR_PROTOCOL` 并断连）；
     - `WM_REQ_CREATE_SURFACE` / `DESTROY_SURFACE` / `SET_TITLE`；
     - `WM_REQ_ATTACH_SHM`：`wm_proto_validate_shm_name(..., peer_pid)` + `wm_proto_validate_surface_dims()` + `shm_open(O_RDONLY)` + **无条件立即 `shm_unlink`** + `fstat` + `mmap(PROT_READ, MAP_SHARED)` + `pending_slots` 防覆盖泄漏（写入前先 `munmap` 旧 `pending_slots[slot]`）；
     - `WM_REQ_DAMAGE`（变长校验 + 防溢出夹紧）、`WM_REQ_COMMIT`（`(buffer_id, buffer_gen)` 校验、晋升 `pending_slots`、旧活跃槽入队 `pending_release[]`、无待处理 damage 时全内容区标脏、原子更新尺寸）、`WM_REQ_ACK_CONFIGURE`、`WM_REQ_REQUEST_GRAB`、`WM_REQ_PING` → `WM_EVT_PONG`。
   - 提供 `wm_server_drain_releases()`：每轮事件循环尾部无条件排空所有窗口 `pending_release[]` 回发 `WM_EVT_BUFFER_RELEASE`，确保全遮挡窗口与同 tick 连续双提交均无 `EAGAIN` 死锁。
4. **本步验证命令**
   ```bash
   clang -Wall -Wextra -Werror -D_GNU_SOURCE -Ilibwm/include -Iuser/wm -fsyntax-only \
     user/wm/wm_rect.c user/wm/wm_scene.c user/wm/wm_server.c
   ```

---

### Commit 3：`user/wm` 合成渲染器、`poll()` 主循环与构建接入

1. **`user/wm/wm_render.h` & `user/wm/wm_render.c`（合成渲染层）**
   - 内置紧凑 8×8 ASCII 位图字体表，用于绘制 SSD 标题栏文字（空标题时绘制 `"OS01 Window"`）。
   - 实现 `wm_render_frame(gfx, scene, server, ptr_x, ptr_y, state)`：
     - 汇总 `scene->damage[]` + 上一帧/本帧光标矩形，合并并上限收敛至 `GFX_PRESENT_RECTS_MAX (64)`；
     - 壁纸层：总脏区减去全部 `mapped` 窗口 `frame_rect` 后 `gfx_fill_rect` 填充；
     - 窗口层（按 Z-order 底→顶）：每个窗口局部受脏区减去所有上方窗口 `frame_rect`，空则完全跳过；否则逐个可见子矩形设置 `gfx_set_clip()` 绘制 SSD 边框/标题栏/关闭 `X`/缩放手柄及 `gfx_sprite_blit()` 零中间拷贝贴图；
     - 光标层：全屏 clip 下绘制 16×16 轮廓+填充指针光标；
     - `present_count > 0` 时执行单次 `gfx_present_rects(gfx, rects, count, &completed)`，随后清空场景脏区。
2. **`user/wm/wm_main.c`（进程入口与 `poll()` 循环）**
   - CLI 解析：`--socket <path>`（默认 `/tmp/wm.sock`）、`--probe <nonce>`、`--exec <cmd>`。
   - 初始化顺序：`SIGPIPE` 忽略 + `SIGINT`/`SIGTERM` 置 `g_stop` → `/dev/fb` `read` 分辨率 → `gfx_open` + `gfx_acquire_compositor` → 打开 `/dev/keyboard`（必需）与 `/dev/mouse`（可选）→ `gfx_bind_input` + `gui_ps2_init` → `wm_server_listen` → 若有 `--exec` 则 `fork`+`setenv("WM_SOCKET", ...)` 启动首客户端 → 写初始 `--probe` 状态文件（原子临时文件 + `rename`）。
   - `poll()` 主循环（20 ms 超时）：处理新连接、客户端 `POLLIN`/`POLLOUT`/`POLLHUP`/`POLLERR`、`/dev/keyboard` Set 1 字节流（`gui_ps2_feed` + `gui_ps2_expire` + `Ctrl+Alt+Esc` 逃生拦截）、`/dev/mouse` 8 字节 `mouse_event_t` 包 → `wm_render_frame()` → **无条件调用 `wm_server_drain_releases()`** → 非阻塞 flush TX → `waitpid(-1, NULL, WNOHANG)` 回收子进程 → 状态变化时刷新探针文件。
   - 退出清理：释放全部客户端与 shm、`unlink(sock_path)`、`gfx_unbind_input`、关闭输入 fd、`gfx_release`、`gfx_close`。
3. **`user/wm/app.mk` & `user/Makefile`**
   - 按 `user/apps.mk` 规范编写 `user/wm/app.mk`：定义 `APP_SOURCES := wm_rect.c wm_scene.c wm_server.c wm_render.c wm_main.c` 与 `APP_LDLIBS := -lwm -lgfx -lgui`（应用名由目录名 `wm` 自动推导，不使用不存在的 `APP_NAME`/`APP_SRCS`；仅调用公共 `gui_ps2_*` 解码器）。
   - 在 `user/Makefile` 的 `USER_DYNAMIC_PROGRAMS` 中追加 `wm`（与 `desktop`/`doom`/`terminal` 保持一致的动态链接策略）。
4. **本步验证命令**
   ```bash
   TMPDIR=/tmp make -j4 PROFILE=x86_64-clang lib sysroot user
   TMPDIR=/tmp make -j4 PROFILE=aarch64-clang lib sysroot user
   TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-static
   ```

---

### Commit 4：多进程客户端接入与 `user/desktop` 窗口化衔接

1. **`user/wm_demo/{app.mk, wm_demo.c}`（原生 `libwm` 客户端，零 `libgui`/`libgfx` 依赖）**
   - `APP_SOURCES := wm_demo.c`、`APP_LDLIBS := -lwm`。
   - 支持 `--socket <path>`、`--title <name>`、`--color <hex>`、`--width <w>`、`--height <h>`、`--grab-on-key`（按 `g` 申请 `WM_GRAB_POINTER | WM_GRAB_KEYBOARD`，按 `u` 释放）、`--probe <path>`（原子写出 `configure`/`focus`/`key`/`pointer`/`grab_state`/`close` 计数与当前宽高）、`--probe-bypass <out_path>`（依次测试 `/dev/fb` 只读 `mmap`、`FBIOSURRENDER`、`FBIOSET_MODE`、`/dev/gfx0` `GFX_CREATE_VIEW` 返回 `EACCES`）。
   - 完整响应 `WM_EVT_CONFIGURE`（`wm_surface_resize` + `wm_surface_ack_configure` + 重绘纯色/边框/对角标记 + `COMMIT`）与 `WM_EVT_CLOSE`。
2. **`user/wm_gui_app/{app.mk, wm_gui_app.c}`（轻量 `libgui` 窗口化客户端）**
   - `APP_SOURCES := wm_gui_app.c`、`APP_LDLIBS := -lgui -lwm -lgfx`。
   - 使用 `GUI_MODE_WINDOWED` + `GUI_INPUT_WINDOWED`，构建带 `GUI_WIDGET_LABEL` 与 `GUI_WIDGET_BUTTON` 的轻量窗口，支持 `--socket`/`--title`/`--width`/`--height`/`--probe`，记录按钮点击数、按键计数与当前窗口尺寸。
3. **`user/desktop/desktop.c` & `user/Makefile`**
   - 在 `user/desktop/desktop.c` 检查 `--windowed`（可选 `--socket`、`--width`、`--height`）或无 `smoke`/`probe` 参数且 `getenv("WM_SOCKET")` 非空时，配置 `GUI_MODE_WINDOWED` + `GUI_INPUT_WINDOWED`，默认 `520×360`、`WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE`，**不赋值标题字段（保持 `NULL`）**，并在 `GUI_MODE_WINDOWED` 下将 `GUI_STATUS_CLOSED` 视为 `rc = 0` 正常退出。
   - 其余路径 100% 保持原 `GUI_MODE_ONSCREEN` / `GUI_MODE_OFFSCREEN` 逻辑，不改动 `desktop_shell.c` / `desktop_apps.c` / `desktop_registry.c` 与 `hosttests/cases/test_desktop_audit.c`。
   - 在 `user/Makefile` 的 `USER_DYNAMIC_PROGRAMS` 中追加 `wm_demo`、`wm_gui_app`。
4. **本步验证命令**
   ```bash
   TMPDIR=/tmp make -j4 PROFILE=x86_64-clang user test-libc-api-audit
   TMPDIR=/tmp make -j4 PROFILE=aarch64-clang user test-libc-api-audit
   TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES='test_desktop_audit'
   ```

---

### Commit 5：宿主单测闭环（`test_wm_compositor`）与测试目录注册

1. **`hosttests/cases/test_wm_compositor.c`**
   - 顶部严格使用 `tools/tests/scan_tests.py` 的多行标准元数据块：
     ```c
     /* @os01-test
      * id: test_wm_compositor
      * layer: host
      * subsystem: gui
      * timing: strict
      * tier: pr
      * scenarios: [gui.wm.compositor]
      */
     ```
   - 覆盖规格 §9 第 1 条全部 8 类断言：
     - `wm_rect`：差集（无交、全包、4 向切分）、多层遮挡裁剪、超 `WM_OCCLUDE_WORK_MAX` / `GFX_PRESENT_RECTS_MAX` 折叠收敛；
     - `wm_scene`：级联排布、Z-order 提升、SSD 各热区命中测试、标题栏拖拽与屏边夹紧、关闭按钮按下/移出取消/内松发 `CLOSE`、缩放发 `CONFIGURE` 与提交前保持旧尺寸；
     - 焦点与 grab：成对 `WM_EVT_FOCUS`、指针 `ENTER`/`LEAVE`/`MOTION`/`BUTTON`/`WHEEL`、grab 授权/拒绝/失焦回收/`Ctrl+Alt+Esc` 逃生；
     - `wm_server` 真实 `AF_UNIX` + `shm_open` 集成测试：`SO_PEERCRED`、10 条 `WM_REQ_*` 校验（含 `PING`→`PONG`、`DAMAGE` 变长与溢出夹紧、无 damage 默认全标脏）、`shm_unlink` 即时清理、双缓冲交替释放、同 tick 双提交释放、全遮挡窗口 `BUFFER_RELEASE` 无死锁、重复未提交 resize 不泄漏旧 `pending_slots`、客户端 `close`/`SIGKILL` 模拟断连原子回收。
2. **`hosttests/mk/wm.mk`、`config/test-scenarios.json` & Catalog 同步**
   - `hosttests/mk/wm.mk` 新增 `test_wm_compositor.elf`（链接 `wm_rect.o`、`wm_scene.o`、`wm_server.o` 与 `WM_HOST_OBJS`，加 `-lrt -lpthread`）。注：遵循 `hosttests/mk/wm.mk` 与 `mk/components/test-host.mk` 现有约定，`test-gui-host` 保留为 `gui.mk` 的 22 个既有 `libgui` 用例回归门禁，`test_wm_compositor` 与 `test_wm_proto`/`test_wm_client` 同归入 `wm.mk` 并通过 `test-host` 与 `test-host-case` 运行。
   - `config/test-scenarios.json` 新增 `gui.wm.compositor` 条目。
   - 运行 `make regen-test-catalog` 更新 `config/test-catalog.json` 与 `mk/generated/test-registry.mk`。
3. **本步验证命令**
   ```bash
   TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog check-scenarios
   TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case \
     HOST_TEST_BINARIES='test_wm_compositor test_wm_proto test_wm_client test_gui_windowed test_desktop_audit'
   TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-gui-host test-host
   ```

---

### Commit 6：QEMU E2E 套件（`wm`）、`docs/roadmap.md` 更新与双架构终验

1. **`qemutests/wm_e2e_test.py`、`qemutests/suites.py`、`qemutests/run_test.py`、`mk/components/test-qemu.mk`、`config/test-scenarios.json` & 目录生成**
   - 新增 `qemutests/wm_e2e_test.py`：参照 `qemutests/gui_desktop_test.py` 的串口自动化与 QMP `screendump` 基础设施，并参照 `qemutests/gui_input_test.py` 的 QMP 相对鼠标注入模式（`rel` `x`/`y` 与 `btn` `left`/`right`/`wheel-up`/`wheel-down`），在 Python 内部驱动 `CORE_MATRIX = (1, 2)` 分别于 SMP=1 与 SMP=2 下执行并断言：
     1. 启动 `/bin/wm --probe <nonce>` 独占显示，运行 `wm_demo --probe-bypass` 验证 `/dev/fb` 只读 `mmap`、`FBIOSURRENDER`、`FBIOSET_MODE` 与 `/dev/gfx0` `GFX_CREATE_VIEW` 均返回 `EACCES`；
     2. 同时启动 3 个独立客户端进程（原生 `libwm` 客户端 `wm_demo`、`libgui` 客户端 `wm_gui_app`、`desktop --windowed`），检查各客户端探针与 QMP `screendump` 多窗口重叠渲染；
     3. QMP 注入鼠标移动与左键点击下层窗口验证 Z-order 提升与焦点切换（探针 + 屏幕像素变化双证）；
     4. QMP 注入鼠标拖拽标题栏移动、拖拽右下角缩放手柄验证 `CONFIGURE` + `COMMIT` 新尺寸；
     5. QMP 注入键盘事件验证焦点投递，以及 `wm_demo --grab-on-key` 触发 grab 后拦截测试与释放；
     6. `kill -9`（`SIGKILL`）杀掉前台客户端，验证 `/bin/wm` 存活、窗口回收、焦点自动回落下层窗口且下层区域重绘；
     7. 优雅停止 `/bin/wm`，验证 `/tmp/wm.sock` 清理、显示租约归还后可再次打开 `/dev/fb`/`/dev/gfx0` 且无内核 panic。
   - 修改 `qemutests/suites.py` 注册完整字段的 `wm` 套件：
     - `kind: "suite"`, `id: "wm"`, `layer: "qemu_e2e"`, `subsystem: "gui"`, `timing: "strict"`, `tier: "nightly"`, `scenarios: ["gui.wm.e2e"]`, `profile: "x86_64-clang"`, `capability: "x86-qemu"`, `variant: "none"`, `cpus: "1,2"`, `memory_mib: 512`, `timeout_s: 120`, `image_policy: "read-only"`, `resource: "shared"`, `entrypoint: "test-qemu SUITE=wm"`, `prepare_target: "_test-suite-prepare"`, `run_target: "_test-suite-run"`, `flavor: ""`, `image_var: "$(NORMAL_IMAGE)"`, `runner_module: "qemutests.wm_e2e_test"`。
   - 修改 `qemutests/run_test.py`：新增 `elif args.test_name == "wm": from qemutests.wm_e2e_test import test_wm; result = test_wm(tester)` 分支。
   - 修改 `mk/components/test-qemu.mk`：将 `wm` 追加到 `TEST_QEMU_SKIP_HASH_SUITES`，避免复用 `$(NORMAL_IMAGE)` 时被镜像哈希守卫误杀。
   - 修改 `config/test-scenarios.json` 注册 `gui.wm.e2e` 场景，并**强制执行** `make regen-test-catalog` 更新并提交 `mk/generated/test-dispatch.mk`、`config/test-catalog.json` 与 `config/test-ci-schedule.json`。
2. **`docs/roadmap.md`**
   - 更新 `GUI-5c` 状态为已完成并补充对应验证记录。
3. **全量终验命令**
   ```bash
   TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog check-scenarios check-ci-schedule test-libc-api-audit test-static test-host test-gui-host
   TMPDIR=/tmp make -j4 PROFILE=x86_64-clang kernel.bin user disk.img validate-uefi
   TMPDIR=/tmp make -j4 PROFILE=aarch64-clang lib sysroot user kernel.bin aarch64-uefi-kernel
   TMPDIR=/tmp make PROFILE=x86_64-clang test-qemu SUITE=wm
   TMPDIR=/tmp make PROFILE=x86_64-clang test-qemu SUITE=gui-desktop
   ```

---

## 3. 风险与注意事项

- **Clang 14 沙盒构建约束**：若构建全量 `user`/`disk.img` 时遇到仓库既有无关文件（如 `user/tetris/tetris.c`）因 Clang 14.0.6 不支持 C23 语法而失败，严禁修改无关文件，按项目规范如实排查与报告。
- **QMP PS/2 相对鼠标坐标校准**：QEMU `gui` 套件默认走 PS/2 相对鼠标（无 `usb-tablet`），编写 `qemutests/wm_e2e_test.py` 时参照 `qemutests/gui_input_test.py` 的 `rel` + `btn` 注入辅以 `wm` 探针上报的实时指针坐标，实现精确闭环定位拖拽。
- **子模块完整性**：构建前初始化所需 `thirdpart/*` 子模块，保持子模块工作区干净不修改。
