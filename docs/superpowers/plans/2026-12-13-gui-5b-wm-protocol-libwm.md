# GUI-5b 实施计划：图形旁路收紧、二进制窗口协议、`libwm` 客户端库与 `libgui` 窗口后端

- **状态**：Approved（已通过 Subagent Round-2 评审）
- **日期**：2026-12-13
- **对应设计规格**：[`docs/superpowers/specs/2026-12-13-gui-5b-wm-protocol-libwm-design.md`](../specs/2026-12-13-gui-5b-wm-protocol-libwm-design.md)（已 `APPROVE`）
- **目标分支**：`feat/gui-5b-wm-protocol-libwm`（基于 `master` `cbdbb45`）
- **目标架构**：`x86_64-clang` 与 `aarch64-clang` 双架构

---

## 1. 实施策略与提交切分总览

GUI-5b 切分为 **6 个边界清晰、每步均可独立编译与验收（strictly bisectable）的原子提交**：

| Commit | 主题 | 主要改动范围 | 本步独立验收门禁 |
|---|---|---|---|
| **Commit 1** | 设计规格与实施计划入库 | `docs/superpowers/specs/2026-12-13-gui-5b-wm-protocol-libwm-design.md`、`docs/superpowers/plans/2026-12-13-gui-5b-wm-protocol-libwm.md` | 文档完整性与格式检查 |
| **Commit 2** | 内核 UAPI、合成器独占租约与 `/dev/fb` + `/dev/gfx0` 旁路收紧 + `libgfx` 薄封装 | `kernel/include/uapi/gfx.h`、`kernel/include/driver/fb_state.h`、`kernel/driver/{fb_state.c,fb.c,gfx.c}`、`libgfx/{gfx.h,gfx.c}`、扩展 `hosttests/cases/test_{fb_state,fb_writers,fb_resolution_ioctl,gfx_device,gfx_file_lifecycle}.c` | 双架构 `kernel` + `validate-uefi` + `test-host-case`（fb/gfx 5 套件全绿） |
| **Commit 3** | 独立零控件依赖 `libwm`（`wm_proto` v1 + 客户端库 `.a`/`.so`）与双架构构建/sysroot 接入 | 新增 `libwm/{Makefile,include/wm/{wm_proto.h,wm.h},internal/wm_internal.h,src/{wm_proto.c,wm_client.c,wm_surface.c}}`；`mk/profiles/{x86_64,aarch64}-clang.mk`、`mk/components/{sysroot,user}.mk`、`user/Makefile`、`config/rootfs.mk` | 双架构 `make lib sysroot` + `test-libc-api-audit` |
| **Commit 4** | `libwm` 宿主测试与 Mock Server 闭环 | 新增 `hosttests/cases/test_wm_proto.c`、`hosttests/cases/test_wm_client.c`（含 `/* @os01-test ... */` 块）、`hosttests/mk/wm.mk`、`hosttests/Makefile`、`config/test-scenarios.json`、`make regen-test-catalog`（更新 `config/test-catalog.json` 与 `mk/generated/test-registry.mk`） | `check-test-catalog check-scenarios` + `test-host-case HOST_TEST_BINARIES='test_wm_proto test_wm_client'` |
| **Commit 5** | `libgui` 窗口化后端（`GUI_MODE_WINDOWED` + `GUI_INPUT_WINDOWED`）、宿主测试链接与构建审计适配 | `libgui/Makefile`、`libgui/include/gui/{gui_platform.h,gui_input.h}`、`libgui/internal/{gui_platform_private.h,gui_input_private.h}`、`libgui/src/{platform.c,render.c,input.c,input_dispatch.c}`、`hosttests/mk/gui.mk`（13 个既有 GUI 宿主测试接入 `libwm` 对象）、`hosttests/cases/test_gui_{font,widgets_ext}.c`、`user/{desktop,doom,test_gui_fault,test_gui_input,test_lvgl}/app.mk`、`qemutests/gui_build_audit.py` | 双架构 `lib sysroot user` + `test-gui-host` + `test-static`（含 `gui-build-audit`） |
| **Commit 6** | `libgui` windowed 宿主测试与全量双架构终验 | 新增 `hosttests/cases/test_gui_windowed.c`（含 `/* @os01-test ... */` 块）、`hosttests/mk/gui.mk`、`mk/components/test-host.mk`（`test-gui-host` 加入 `windowed`）、`config/test-scenarios.json`、`make regen-test-catalog`（更新 `config/test-catalog.json` 与 `mk/generated/test-registry.mk`）、`docs/roadmap.md` 状态同步 | 全量 `check-test-catalog check-scenarios test-host test-gui-host test-gui-incremental test-static` + 双架构 `kernel`/`user`/`validate-uefi`/静态 PIE `audit_user_pie.py` |

---

## 2. 分步详细任务清单

### Commit 1：设计规格与实施计划入库

- **文件**：
  - `docs/superpowers/specs/2026-12-13-gui-5b-wm-protocol-libwm-design.md`
  - `docs/superpowers/plans/2026-12-13-gui-5b-wm-protocol-libwm.md`

---

### Commit 2：内核图形旁路收紧、合成器独占租约与 `libgfx` 薄封装

1. **UAPI 与 `libgfx`**
   - `kernel/include/uapi/gfx.h`：新增 `GFX_ACQUIRE_EX (0x470E)`、`GFX_ACQUIRE_FLAG_COMPOSITOR (1u << 0)`、`GFX_DISPLAY_STATE_COMPOSITOR (1u << 2)`、`gfx_acquire_req_t`（8 B，含 `_Static_assert`）。
   - `libgfx/gfx.h` & `libgfx/gfx.c`：新增 `int gfx_acquire_compositor(gfx_handle_t *h)`。
2. **显示协调器（`kernel/include/driver/fb_state.h` & `kernel/driver/fb_state.c`）**
   - `fb_snapshot_t` 追加 `bool compositor_active`，在 `fb_snapshot_read()` 同一把 `display_state_lock` 下原子填充 `out->compositor_active = g_owner_is_compositor`。
   - 新增状态 `g_owner_is_compositor`、`g_compositor_mode_seq` 及函数 `fb_owner_acquire_ex(cookie, expected_mode, flags, view_rect)`、`fb_is_compositor_active(void)`；`fb_owner_acquire()` 转发至 `fb_owner_acquire_ex(cookie, expected_mode, 0, NULL)`。
   - 按 Spec §2.2 严格顺序校验：`expected_mode != g_fb_state.generation` → `-ESTALE` 优先于全屏几何校验（`-EINVAL`）；拒绝 `cookie == g_fallback` 请求 compositor（`-EINVAL`）；非持有者在 compositor 激活期调用返回 `-EACCES`。
   - 在 `fb_owner_release()`、`fb_owner_detach()`、`fb_mark_failed()`、`fb_commit_layout_locked()` 中原子清除 `g_owner_is_compositor` / `g_compositor_mode_seq`。
   - `fb_owner_get_state()` 在 `g_owner == cookie && g_owner_is_compositor` 时置 `GFX_DISPLAY_STATE_COMPOSITOR`。
   - `fb_owner_register_fallback()` 在 `g_owner_is_compositor` 为真时返回 `-EACCES`；`fb_owner_replace_fallback()` 在 `g_owner_is_compositor` 为真时返回 `-EACCES` 且任意状态下拒绝 `new_cookie == g_owner`（`-EINVAL`）。
   - `fb_set_mode()` 在 `fb_control_lock()` 内检测到 `fb_is_compositor_active()` 返回 `-EACCES`。
3. **驱动拦截点（`kernel/driver/fb.c` & `kernel/driver/gfx.c`）**
   - `fb.c`：`fb_mmap()` 在 `fb_control_lock()` 内，若 `fb_is_compositor_active()` 为真，只读映射返回 `-EACCES`，可写映射在 `!fb_is_raw_writable_allowed()`（`-EPERM`）之后返回 `-EACCES`；`FBIOSURRENDER` 在 `fb_control_lock()` 内检测到 `fb_is_compositor_active()` 返回 `-EACCES`。
   - `gfx.c`：`gfx_ioctl_create_view()` 读取 `fb_snapshot_read(&snap)` 后立即检查 `if (snap.compositor_active) return -EACCES;`；`gfx_ioctl()` 新增 `case GFX_ACQUIRE_EX:`，通过 `copy_from_user_ft` 校验 `reserved == 0`，快照 `v->mode_seq` 与 `gfx_view_desc_t` 后调用 `fb_owner_acquire_ex()`。
4. **内核宿主测试同步与扩展**
   - 同步更新 `hosttests/cases/test_gfx_device.c`、`hosttests/cases/test_gfx_file_lifecycle.c` 本地桩以提供 `fb_owner_acquire_ex` 与 `fb_snapshot_t.compositor_active`。
   - 扩展 `test_fb_state.c`、`test_fb_writers.c`、`test_fb_resolution_ioctl.c`、`test_gfx_device.c`、`test_gfx_file_lifecycle.c`，覆盖 Spec §6 第 1 条全部正向/越权/崩溃回退场景。
5. **本步验证命令**
   ```bash
   TMPDIR=/tmp make -j4 PROFILE=x86_64-clang kernel.bin validate-uefi
   TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=qemu-virt aarch64-uefi-kernel
   TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case \
     HOST_TEST_BINARIES='test_fb_state test_fb_writers test_fb_resolution_ioctl test_gfx_device test_gfx_file_lifecycle'
   ```

---

### Commit 3：独立零控件依赖 `libwm` 与双架构构建/Sysroot/Rootfs 接入

1. **协议与公共头（`libwm/include/wm/wm_proto.h` & `libwm/include/wm/wm.h`）**
   - 定版 Spec §3.2–§3.4 全量常量、枚举、定宽结构体与 `_Static_assert`，仅依赖 `<stdint.h>` / `<stddef.h>`。
   - `wm.h` 声明不透明句柄 `wm_client_t` / `wm_surface_t` 与 Spec §4.2 全部公共 API，含 `extern "C"` 保护，零 `libgui`/`libgfx` 依赖。
2. **核心实现（`libwm/internal/wm_internal.h` & `libwm/src/{wm_proto.c,wm_client.c,wm_surface.c}`）**
   - `wm_proto.c`：实现 `wm_proto_encode_frame`、`wm_proto_try_decode_frame`、`wm_proto_validate_shm_name`、`wm_proto_validate_surface_dims`（纯函数，无 OS 依赖）。
   - `wm_client.c`：实现 `AF_UNIX` `SOCK_STREAM | SOCK_NONBLOCK` 建连、`HELLO`/`WELCOME` 阻塞握手（带超时）、非阻塞 TX/RX 缓冲（`MSG_NOSIGNAL | MSG_DONTWAIT`）、`wm_client_flush`/`wm_client_dispatch`/`wm_client_roundtrip`、断连与 `WM_EVT_ERROR` 处理。
   - `wm_surface.c`：实现 surface 注册表、双缓冲 shm 创建（`"/<shm_name>"` 包装、`O_CREAT | O_EXCL` 遇 `EEXIST` 重试 8 次、`ftruncate` + `mmap(MAP_SHARED)` + 发送失败回滚 `shm_unlink`）、单调 `buffer_gen` 防 ABA、`damage`/`commit`/`resize`/`ack_configure`/`request_grab`。
3. **双架构构建、Sysroot 与 Rootfs 接入**
   - 新增 `libwm/Makefile`（参照 `libgfx/Makefile` 模式，产出 `libwm.a` 与 `libwm.so`，SONAME `/lib/libwm.so`，仅链接 `libc.so`，支持 content-gated `.compile.key` 与 `install` manifest）。
   - `mk/profiles/x86_64-clang.mk` 与 `mk/profiles/aarch64-clang.mk`：新增 `LIBWM_BUILD_DIR := $(BUILD_DIR)/libwm`；`aarch64-clang.mk` 的 `SYSROOT_STAGES` 加入 `libwm`。
   - `mk/components/sysroot.mk`：默认 `SYSROOT_STAGES` 加入 `libwm`；新增 `$(STAMPS_DIR)/libwm-install.stamp`（依赖 `libc-install.stamp`）；`$(STAMPS_DIR)/gui-install.stamp` 增加 `libwm-install.stamp` 依赖并在 `in_key` 中纳入 `libwm-install.stamp.receipt`。
   - `user/Makefile`（`INTERP_RUNTIME_ELF` 与 `USER_SHARED_LIBS` 加入 `wm`）、`mk/components/user.mk`（`USER_INTERP_RUNTIME` 加入 `libwm.so`）、`config/rootfs.mk`（加入 `/lib/libwm.so`）。
4. **本步验证命令**
   ```bash
   TMPDIR=/tmp make -j4 PROFILE=x86_64-clang lib sysroot test-libc-api-audit
   TMPDIR=/tmp make -j4 PROFILE=aarch64-clang lib sysroot test-libc-api-audit
   ```

---

### Commit 4：`libwm` 宿主测试与 Mock Server 闭环

1. **新增测试文件（含 `@os01-test` 元数据块）**
   - `hosttests/cases/test_wm_proto.c`：文件头添加 `/* @os01-test id: test_wm_proto, layer: host, subsystem: gui, timing: strict, tier: pr, scenarios: [...] */`；覆盖全量结构体 `_Static_assert`、正常编解码、单字节拆包与多帧粘包、非法魔数/版本/超长负载、`wm_proto_validate_shm_name` 路径穿越与跨 PID 校验、`wm_proto_validate_surface_dims` 溢出校验。
   - `hosttests/cases/test_wm_client.c`：文件头添加 `/* @os01-test id: test_wm_client, ... */`；内建宿主机非阻塞 mock server（基于 `AF_UNIX` 命名套接字 + `SO_PEERCRED` + `shm_open` 校验 + 立即 `shm_unlink`），覆盖：
     - 握手与屏幕信息查询；
     - 创建 surface + 双缓冲 `ATTACH_SHM` + 验证服务端 `shm_unlink` 后二次 `shm_open("/<name>", O_RDONLY, 0)` 返回 `ENOENT`；
     - `DAMAGE` + `COMMIT` + 服务端读取像素一致性校验 + `BUFFER_RELEASE`；
     - 双缓冲占满返回 `EAGAIN` 背压，收到 release 后恢复；
     - `WM_EVT_CONFIGURE` → `wm_surface_resize()` → `ACK_CONFIGURE`，且模拟延迟到达的旧代 `WM_EVT_BUFFER_RELEASE(old_gen)` 被静默忽略（防 ABA 验证）；
     - `KEY` / `POINTER` / `FOCUS` / `GRAB_STATE` / `CLOSE` 回调与服务端断连（`EPIPE`）。
2. **接入测试构建、场景与目录注册**
   - 新增 `hosttests/mk/wm.mk` 并在 `hosttests/Makefile` 中置于 `include mk/gui.mk` 之前引入（确保共享的 `WM_HOST_OBJS` 在 `gui.mk` 解析前置依赖前已展开），构建可复用的宿主 `libwm` 对象（`$(TEST_BLD)/wm_{proto,client,surface}.o`）及 `test_wm_proto.elf`、`test_wm_client.elf`（宿主机按需链接 `-lrt`）。
   - 在 `config/test-scenarios.json` 为 `test_wm_proto` 与 `test_wm_client` 添加对应的 `host` 层 scenario 条目（`primary.selector` 精确匹配 test id，不向遗留 `config/test-bridge.json` 新增条目）。
   - 执行 `make regen-test-catalog` 并提交同步生成的 `config/test-catalog.json` 与 `mk/generated/test-registry.mk`。
3. **本步验证命令**
   ```bash
   TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog check-scenarios
   TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES='test_wm_proto test_wm_client'
   ```

---

### Commit 5：`libgui` 窗口化后端（`GUI_MODE_WINDOWED` + `GUI_INPUT_WINDOWED`）、宿主测试链接与构建审计适配

1. **公共头与内部结构**
   - `libgui/include/gui/gui_platform.h`：追加 `GUI_MODE_WINDOWED = 2`、`GUI_STATUS_CLOSED = 4`、`gui_config_t` 尾部字段（`window_title`、`wm_socket_path`、`window_flags`）。
   - `libgui/include/gui/gui_input.h`：追加 `GUI_INPUT_WINDOWED = 2`。
   - `libgui/internal/gui_platform_private.h`：在 `struct gui_platform` 中加入 `wm_client_t *wm_client`、`wm_surface_t *wm_surface`、`wm_slot_full_sync[2]`、`wm_last_committed_slot`、`wm_prev_dirty[]`、`wm_prev_dirty_full`、`pending_cfg_*`、`wm_closed`。
   - `libgui/internal/gui_input_private.h`：在 `gui_input_item_t` 增加绝对坐标指针字段，声明 `gui_input_dispatch_pointer_abs()` 与 `gui_input_on_resize()`。
2. **平台、渲染与输入实现**
   - `libgui/src/platform.c`：
     - `gui_platform_create()` 在 `mode != GUI_MODE_WINDOWED` 时严格不读尾部三字段；`GUI_MODE_WINDOWED` 下建连 `wm_connect` + `wm_surface_create`，分配持久化 `shadow_canvas`（不分配 `draw_buf`，`renderer_name = "os01-wm"`）；
     - `gui_platform_step()` 顶部派发 `wm_client_dispatch()`、应用挂起 `CONFIGURE` resize（重建 `shadow_canvas` + `wm_surface_resize` + `ack_configure` + 更新 `input->dispatch.width/height`）、将 `WM_EVT_CLOSE`/断连收敛至 `GUI_STATUS_CLOSED`；提交阶段实现 Spec §5.2 的双缓冲一致性拷贝（含 `wm_last_committed_slot` 连续同槽复用保护与 `EAGAIN` 保留脏区）；
     - `gui_platform_status_reason()` 补齐 `case GUI_STATUS_CLOSED:`。
   - `libgui/src/render.c`：`GUI_MODE_WINDOWED` 复用 `shadow_canvas` 线性写入路径，并确保不绘制 `gui_cursor_icon`。
   - `libgui/src/input.c` & `libgui/src/input_dispatch.c`：实现 `GUI_INPUT_WINDOWED` 创建、抑制 `cursor_shown`、`gui_input_has_mouse()` 返回 `true`、`gui_input_get_pollfds()` 暴露 `wm_client` fd（含按需 `POLLOUT`）、`gui_input_dispatch()` 泵入 `wm` 事件至 FIFO、`gui_input_dispatch_pointer_abs()`（含 `WM_POINTER_LEAVE` 清悬停与失焦取消按键）。
3. **宿主测试构建适配（保证 Commit 5 `test-gui-host` 独立全绿）**
   - `hosttests/mk/gui.mk`：`GUI_HOST_CFLAGS` 增加 `-I$(TESTS_DIR)/libwm/include`；为 13 个链接 `platform.o` 的既有 GUI 宿主测试目标（`test_gui_platform`、`test_gui_lvgl_integration`、`test_gui_theme_apply`、`test_desktop_shell`、`test_gui_widget_layout`、`test_gui_widget_appearance`、`test_gui_widget_event`、`test_gui_focus`、`test_gui_widget`、`test_gui_input_platform`、`test_gui_input_lvgl`、`test_gui_font`、`test_gui_widgets_ext`）接入 Commit 4 构建的 `libwm` 宿主对象（`wm_{proto,client,surface}.o`，按需 `-lrt`）。
   - 同步将 `hosttests/cases/test_gui_font.c:193` 与 `hosttests/cases/test_gui_widgets_ext.c:63,152,232` 的位置初始化 `gui_config_t` 改为指定初始化，避免 `-Wextra` 下 `-Wmissing-field-initializers`。
4. **目标构建、消费者链接与静态审计适配**
   - `libgui/Makefile`：新增 `-I$(STAGING_DIR)/libwm/usr/include` 与 `$(STAGING_DIR)/libwm/usr/lib/libwm.so`。
   - `user/{desktop,doom,test_gui_fault,test_gui_input,test_lvgl}/app.mk`：补充 `-lwm`（`-lgui -lwm -lgfx`）。
   - `qemutests/gui_build_audit.py`：
     - 将 `_LINK_PROBE_NEGATIVE`（行 854）的 `gui_config_t` 改为指定初始化；
     - 在 `audit_link_probe()` 的 `link_cmd`（行 990）与 `neg_link`（行 1049）补充 `"-lwm"`；
     - 在 `audit_ps2_decoder_link_map()`（行 1370/1467）的 `link_cmd` 补充 `"-lwm"` 并显式断言 `libwm_members == []`（零 `libwm.a` 成员拉入）。
5. **本步验证命令**
   ```bash
   TMPDIR=/tmp make -j4 PROFILE=x86_64-clang lib sysroot user test-gui-host test-static
   TMPDIR=/tmp make -j4 PROFILE=aarch64-clang lib sysroot user
   ```

---

### Commit 6：`libgui` windowed 宿主测试与全量双架构终验

1. **新增 `hosttests/cases/test_gui_windowed.c`（含 `@os01-test` 元数据块）**
   - 文件头添加 `/* @os01-test id: test_gui_windowed, layer: host, subsystem: gui, timing: strict, tier: pr, scenarios: [...] */`。
   - 挂载 mock server，端到端验证：
     - `GUI_MODE_WINDOWED` + `GUI_INPUT_WINDOWED` 初始化、控件创建与持久化 `shadow_canvas` 同步至双缓冲（两槽像素无残影、无软件光标）；
     - 双缓冲满时 `gui_platform_step()` 返回 `GUI_STATUS_EAGAIN` 且不丢脏区，release 后成功提交；
     - `WM_EVT_CONFIGURE` 动态 resize 更新 `gui_platform_get_width/height()`、画布重绘及输入夹紧边界；
     - 绝对坐标指针点击按钮、悬停后 `WM_POINTER_LEAVE` 清悬停、键盘事件触发文本输入、失焦取消按键；
     - `WM_EVT_CLOSE` 与服务端断连收敛至 `GUI_STATUS_CLOSED` 且 `gui_platform_status_reason()` 返回 `"window closed"`。
2. **宿主构建、`test-gui-host` 注册、场景与路线图同步**
   - `hosttests/mk/gui.mk`：新增 `test_gui_windowed.elf` 与 `.PHONY: test-gui-windowed`；**不套用 `GUI_INTEGRATION_WRAPS`**（避免 `gui_test_runtime.c` 拦截真实 `AF_UNIX` + `shm_open` + `mmap`，仅按需桩化 `gfx_*` 符号）。
   - `mk/components/test-host.mk`：在 `test-gui-host`（行 265 `host_case_group`）追加 `windowed` / `windowed:test-gui-windowed`。
   - `config/test-scenarios.json`：添加 `test_gui_windowed` 的 `host` 层 scenario 条目。
   - 执行 `make regen-test-catalog` 提交更新后的 `config/test-catalog.json` 与 `mk/generated/test-registry.mk`。
   - 更新 `docs/roadmap.md` 中 `GUI-5b` 的规格与计划链接及状态。
3. **终验全量门禁**
   ```bash
   TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog check-scenarios test-host test-gui-host test-gui-incremental test-libc-api-audit test-static
   TMPDIR=/tmp make -j4 PROFILE=x86_64-clang kernel.bin validate-uefi user
   for p in qemu-virt rpi5 dragon-q8b; do
     TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=$p aarch64-uefi-kernel
     TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=$p build/aarch64-clang/uefi/BOOTAA64.EFI
   done
   TMPDIR=/tmp make -j4 PROFILE=aarch64-clang lib sysroot user test-libc-api-audit
   ```
   - 对双架构静态 PIE 产物（不含 `USER_DYNAMIC_PROGRAMS` 的 `PT_INTERP` 动态 ELF）执行 `python3 tools/tests/audit_user_pie.py` 抽验，确保 `git status` 干净、无遗留临时文件。
