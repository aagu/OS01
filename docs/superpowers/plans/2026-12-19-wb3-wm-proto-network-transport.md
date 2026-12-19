# WB-3: `wm_proto` v2 网络透明传输与宿主机 SDL2 Viewer 实施计划

- **日期**：2026-12-19
- **对应设计文档**：`docs/superpowers/specs/2026-12-19-wb3-wm-proto-network-transport-design.md`
- **目标分支**：`feat/wb3-wm-proto-network-transport`（基线 `6d571b4`）
- **作者身份**：`aagu <aaguisme@gmail.com>`

---

## 阶段划分与提交规划

| 阶段 | 提交主题 | 核心改动范围 | 独立验收门禁 |
|------|----------|--------------|--------------|
| **Commit 1** | `docs(wb3): add design spec and implementation plan for wm_proto v2 network transport` | `docs/superpowers/specs/...`、`docs/superpowers/plans/...` | 经子代理评审均获 `APPROVE` |
| **Commit 2** | `feat(libwm): add wm_proto v2 inline/LZ4 framing and TCP transport` | `libwm/`、`mk/components/sysroot.mk`、`hosttests/cases/test_wm_proto.c`、`hosttests/mk/wm.mk` | `test_wm_proto` / `test_wm_client` / `test_gui_windowed` / `test_terminal_wm` 全绿；双架构 `libwm` 零告警且 `llvm-nm` 确认 0 个 `LZ4_*` 导出符号 |
| **Commit 3** | `feat(wm): add optional --listen-tcp v2 inline/LZ4 server path and Dropbear TCP forwarding` | `user/wm/`、`config/dropbear/localoptions.h` | `test_wm_compositor` 全绿；双架构 `user/wm` / `user/terminal` / `user/monitor`（及 `dropbear` 若子模块就绪）零告警构建 |
| **Commit 4** | `feat(tools): add native SDL2 host viewer tools/wm-viewer and test_wm_tcp` | `tools/wm-viewer/`、`Makefile`、`hosttests/cases/test_wm_tcp.c`、`hosttests/mk/wm.mk`、`config/test-scenarios.json`、`config/test-catalog.json`、`mk/generated/test-registry.mk` | `test_wm_tcp`（子套件 A+B）全绿；`check-test-catalog` 零漂移；`tools/wm-viewer` 宿主构建与 headless 冒烟通过 |
| **Commit 5** | `docs(wb3): update roadmap, gui docs and changelog` | `docs/{roadmap,gui/gui,changelog}.md` | `check-test-catalog`、`audit_libc_api.py`、全量受影响宿主测试与双架构构建全绿 |

---

## 详细实施步骤

### Phase 1：文档定稿（Commit 1）
1. 确认 `docs/superpowers/specs/2026-12-19-wb3-wm-proto-network-transport-design.md` 与本计划文档均经子代理评审 `APPROVE`。
2. 提交 Commit 1。

### Phase 2：`wm_proto` v2 线协议、内置 LZ4 与 `libwm` TCP 传输（Commit 2）
1. **`libwm/include/wm/wm_proto.h`**：
   - 新增 `WM_PROTO_VERSION_V2 = 2u`、`WM_V2_MAX_PAYLOAD_BYTES = 65536u`、`WM_PIXEL_TILE_MAX_RAW = 61440u`。
   - 新增能力位 `WM_CAP_INLINE_PIXELS = (1u << 2)`、`WM_CAP_LZ4_PIXELS = (1u << 3)`。
   - 新增消息类型 `WM_REQ_ATTACH_INLINE = 0x000Eu`、`WM_REQ_PUT_PIXELS = 0x000Fu`，枚举 `wm_pixel_encoding_t`（`WM_PIXEL_ENC_RAW = 0u`、`WM_PIXEL_ENC_LZ4 = 1u`），结构体 `wm_req_attach_inline_t`（28 B）与 `wm_req_put_pixels_t`（36 B）及对应 `_Static_assert`（含 `sizeof(wm_req_put_pixels_t) + WM_PIXEL_TILE_MAX_RAW <= WM_V2_MAX_PAYLOAD_BYTES`）。
   - 声明 `wm_proto_encode_frame_ex()`、`wm_proto_try_decode_frame_ex()`、`wm_proto_lz4_compress()`、`wm_proto_lz4_decompress()`。
2. **`libwm/src/wm_lz4.c`**：
   - 定义 `LZ4_STATIC_LINKING_ONLY_DISABLE_MEMORY_ALLOCATION 1`、`LZ4LIB_VISIBILITY static` 以及 6 个未标注内部函数的 `wm_lz4_priv_*` 宏重命名后 `#include "../../../thirdpart/lz4/lib/lz4.c"`。
   - 以 `__attribute__((visibility("default")))` 导出 `wm_proto_lz4_compress()` 与 `wm_proto_lz4_decompress()`，校验 `src_len`/`dst_cap <= INT_MAX` 后转发至 `LZ4_compress_default()` / `LZ4_decompress_safe()`。
3. **`libwm/src/wm_proto.c`**：
   - 实现 `wm_proto_encode_frame_ex()`（`version == 1` 限 `WM_MAX_PAYLOAD_BYTES`，`version == 2` 限 `WM_V2_MAX_PAYLOAD_BYTES`）与 `wm_proto_try_decode_frame_ex(src, src_len, max_payload, ...)`。
   - 既有 `wm_proto_encode_frame()` / `wm_proto_try_decode_frame()` 直接委托或保持严格 v1 行为。
4. **`libwm/internal/wm_internal.h` & `libwm/src/wm_client.c`**：
   - 新增 `wm_transport_kind_t`（`WM_TRANSPORT_UNIX` / `WM_TRANSPORT_TCP`）；`wm_client_t` 新增 `transport`、`tx_dyn_buf`、`tx_cap`。
   - 实现端点解析辅助 `wm_parse_endpoint()`：`NULL`/空串/`/path`/`unix://` 走 `AF_UNIX`；`tcp://<ipv4|localhost>:<port>` 走 `AF_INET` `SOCK_STREAM | SOCK_NONBLOCK`，可选 `TCP_NODELAY`，经 `poll(POLLOUT)` + `SO_ERROR` 完成非阻塞建连。
   - 握手：`AF_UNIX` 发送 `client_version = 1` + `WM_CAP_SHM_FD | WM_CAP_CLIPBOARD`；`TCP` 发送 `client_version = 2` + `WM_CAP_CLIPBOARD | WM_CAP_INLINE_PIXELS | WM_CAP_LZ4_PIXELS`，握手成功后分配 128 KiB `tx_dyn_buf`（`wm_disconnect()` 中 `free`）。
   - `WM_EVT_WELCOME` 版本校验接受 `{WM_PROTO_VERSION, WM_PROTO_VERSION_V2}`；`wm_client_send_msg_v2()` 支持 v2 大帧编码与有界阻塞刷新。
5. **`libwm/src/wm_surface.c`**：
   - `wm_shm_slot_t` 新增 `is_inline`、`pending_damage[WM_MAX_DAMAGE_RECTS]`、`pending_damage_count`、`full_damage_pending`。
   - `wm_surface_alloc_pair()`：当 `client->transport == WM_TRANSPORT_TCP`（或协商 `WM_CAP_INLINE_PIXELS` 且无 SHM）时，以匿名 `mmap(MAP_PRIVATE | MAP_ANONYMOUS)` 分配本地双缓冲，发送 `WM_REQ_ATTACH_INLINE`，两槽位均置 `full_damage_pending = true`。
   - `wm_surface_damage()`：inline 模式下将裁剪后的脏矩形**同时追加至 slot 0 与 slot 1** 的 `pending_damage[]`（溢出置该槽位 `full_damage_pending = true`），不再发送冗余 `WM_REQ_DAMAGE`。
   - `wm_surface_commit()`：inline 模式下按当前槽位的脏矩形（若 `full_damage_pending` 或 `pending_damage_count == 0` 则取整帧）切分水平条带（`band_h = max(1, WM_PIXEL_TILE_MAX_RAW / (w * 4))`），先试 `wm_proto_lz4_compress()`（若严格小于 `raw_bytes` 用 `WM_PIXEL_ENC_LZ4`，否则回退 `WM_PIXEL_ENC_RAW`），逐条带发 `WM_REQ_PUT_PIXELS` 后发 `WM_REQ_COMMIT`，并**仅清空当前槽位**脏矩形列表。
6. **`libwm/Makefile` & `mk/components/sysroot.mk`**：
   - `libwm/Makefile`：`$(BUILD_DIR)/wm_lz4.o` 与 `$(BUILD_DIR)/wm_lz4.pic.o` 使用专用编译规则附加 `-fvisibility=hidden -Wno-unused-function`，同时保留原有全部公共/内部头文件、`$(LIBWM_COMPILE_KEY)` 与 `$(OS01_ROOT)/thirdpart/lz4/lib/lz4.c` 前置依赖。
   - `mk/components/sysroot.mk`：在 `$(STAMPS_DIR)/libwm-install.stamp` 的 `in_key` 输入哈希中纳入 `sha256sum $(OS01_ROOT)/thirdpart/lz4/lib/lz4.c`，确保上游 `lz4.c` 变更能触发 `libwm` 重编与重新 staging。
7. **测试与审计（`hosttests/mk/wm.mk`、`hosttests/cases/test_wm_proto.c`）**：
   - `hosttests/mk/wm.mk`：将 `$(WM_HOST_DIR)/wm_lz4.o` 加入 `WM_HOST_OBJS` 并为其编写专用编译规则（附加 `-Wno-unused-function` 且显式依赖 `$(TESTS_DIR)/thirdpart/lz4/lib/lz4.c`）；同时在 `test_wm_proto.elf` 链接规则中显式加入 `$(WM_HOST_DIR)/wm_lz4.o`。
   - 扩展 `hosttests/cases/test_wm_proto.c` 覆盖 v2 帧头、LZ4/RAW 往返、不可压缩回退、损坏 LZ4 拒绝与溢出边界。
   - 运行 `test_wm_proto`、`test_wm_client`、`test_gui_windowed`、`test_terminal_wm`，双架构编译 `libwm` 并用 `llvm-nm --defined-only -g` 验证 0 `LZ4_*` 导出、`llvm-readelf -d` 验证 `libwm.so` 仅依赖 `libc.so`。

### Phase 3：`user/wm` 双传输服务端与 Dropbear SSH 转发（Commit 3）
1. **`user/wm/wm_server.h` & `user/wm/wm_server.c`**：
   - `wm_shm_slot_t` 新增 `bool is_inline;`；`wm_client_conn_t` 新增 `bool is_tcp;`、`uint8_t *v2_rx_buf;`、`size_t v2_rx_cap;`、`uint64_t inline_bytes_total;`；`wm_server_t` 新增 `int tcp_listen_fd;`、`uint16_t tcp_listen_port;`、`char tcp_bind_addr[64];`。
   - `wm_server_init()` 置 `tcp_listen_fd = -1`；`wm_server_shutdown()` 关闭 `tcp_listen_fd` 并置 `-1`。
   - 实现 `wm_server_listen_tcp(srv, host_port)` 与 `wm_server_accept_tcp_pending(srv)`：TCP 接入跳过 `SO_PEERCRED`（`peer_pid = 0`）、分配 72 KiB `v2_rx_buf`、读路径使用 `recv(..., MSG_DONTWAIT)`。
   - `wm_server_drop_client()`：在 `memset(c, 0, sizeof(*c))` 之前 `free(c->v2_rx_buf)`，在 `munmap` inline 槽位时精确扣减 `inline_bytes_total`。
   - `WM_REQ_HELLO`：接受 `{1, 2}`，TCP 客户端不返回 `WM_CAP_SHM_FD`，返回 `WM_CAP_CLIPBOARD | WM_CAP_INLINE_PIXELS | WM_CAP_LZ4_PIXELS`；`AF_UNIX` 维持 v1。
   - TCP 客户端发送 `WM_REQ_ATTACH_SHM` / `WM_REQ_ATTACH_SHM_FD` 时一律返回 `WM_ERR_PERMISSION`。
   - 实现 `WM_REQ_ATTACH_INLINE`（匿名 `mmap` 分配、64 MiB 客户端预算校验）与 `WM_REQ_PUT_PIXELS`（减法边界校验、`raw_bytes` 校验、经 `-lwm` 调用 `wm_proto_lz4_decompress()` 解压到 60 KiB 临时缓冲并逐行拷贝到匹配 `pending_slots[id]` 或 `slots[id]`，记录 `pending_damage`）。
   - `WM_REQ_COMMIT` 命中 `pending_slots[id]` 提升时，同步检查同尺寸 `pending_slots[other]` 并提升至 `slots[other]`。
2. **`user/wm/wm_main.c`**：
   - 新增 `--listen-tcp <ip>:<port>` CLI 选项与 `WM_UDATA_TCP_LISTEN` kqueue 注册/分发。
3. **`config/dropbear/localoptions.h`**：
   - 开启 `DROPBEAR_SVR_LOCALTCPFWD 1` 与 `DROPBEAR_SVR_REMOTETCPFWD 1`。
4. **验证**：
   - 运行 `test_wm_compositor`；双架构编译 `user/wm`、`user/terminal`、`user/monitor`（及 `dropbear` 若 `thirdpart/dropbear` 已初始化）。

### Phase 4：主力机原生 SDL2 Viewer（`tools/wm-viewer/`）、`test_wm_tcp` 与目录登记（Commit 4）
1. **`tools/wm-viewer/wm_viewer_core.{h,c}`**：
   - 复用 `libwm/include/wm/wm_proto.h`、`libwm/src/wm_proto.c`、`libwm/src/wm_lz4.c`。
   - 实现 `wm_viewer_core_t`（`poll()` 驱动，支持 `wm_viewer_core_init`、`wm_viewer_core_listen_tcp`（含端口 `0` 临时端口）、`wm_viewer_core_poll_once`、`wm_viewer_core_shutdown`、多客户端多窗口管理、自动发送初始 `WM_EVT_CONFIGURE`、LZ4/RAW 像素解码与双缓冲 `WM_EVT_BUFFER_RELEASE`、剪贴板同步、`wm_viewer_send_{key,pointer,configure,focus,close}`、PPM 导出辅助）。
2. **`tools/wm-viewer/wm_viewer_keymap.h`**：
   - 完整 `SDL_Scancode` → OS01 PS/2 Set 1 `physical_key` 静态映射表（字母/数字/标点/功能键/方向键 `0x100|sc`）与 `SDL_Keymod` → OS01 修饰键位掩码映射函数。
3. **`tools/wm-viewer/wm_viewer_sdl.c` & `tools/wm-viewer/wm_viewer_main.c`**：
   - 编译宏 `WM_VIEWER_HEADLESS_ONLY` 隔离 SDL2 头文件依赖：
     - 完整模式（宿主机有 `sdl2`）：每 surface 创建独立 `SDL_Window` + `SDL_Renderer` + `SDL_TEXTUREACCESS_STREAMING`（`SDL_PIXELFORMAT_XRGB8888`）纹理，脏矩形 `SDL_UpdateTexture`，`SDL_KEYDOWN`/`SDL_TEXTINPUT` 去重与 `Ctrl`/`Alt` `codepoint=0` 约定，鼠标/滚轮/缩放/关闭/SDL 剪贴板同步。
     - Headless 模式（`--headless` / `--dump-ppm <dir>` / `--max-frames <n>`）：无 SDL2 依赖也可运行真实 TCP 协议循环与 PPM 帧导出。
4. **`tools/wm-viewer/Makefile` & 根 `Makefile`**：
   - `tools/wm-viewer/Makefile` 自动探测 `pkg-config --exists sdl2`（默认构建完整 SDL2 二进制，或 `WM_VIEWER_HEADLESS=1` 构建 headless 二进制）；根 `Makefile` 新增 `wm-viewer` 与 `wm-viewer-headless` 便捷目标。
5. **`hosttests/cases/test_wm_tcp.c`、`hosttests/mk/wm.mk` 与测试目录**：
   - 编写 `test_wm_tcp.c`（附 `/* @os01-test ... id: test_wm_tcp ... scenarios: [gui.wm.tcp_transport] */` 头部注释），包含 Sub-suite A（`libwm <-> wm_server`）与 Sub-suite B（`libwm <-> wm_viewer_core`），完整覆盖能力协商、SHM 权限拒绝、交替槽位局部脏矩形（验证无陈旧像素残影）、LZ4 压缩与随机噪声 RAW 回退、resize 双槽提升、键鼠/滚轮/关闭事件、跨窗口剪贴板、2 帧流控、并发 `AF_UNIX`+TCP 共存、异常断连内存回收。
   - 在 `hosttests/mk/wm.mk` 新增 `$(WM_HOST_DIR)/wm_viewer_core.o` 编译规则（含 `-I$(TESTS_DIR)/tools/wm-viewer`）及 `test_wm_tcp.elf` 链接规则（链接 `$(WM_HOST_OBJS)`、`wm_viewer_core.o`、`wm_rect.o`、`wm_scene.o`、`wm_server.o`、`wm_wallpaper.o`）。
   - 在 `config/test-scenarios.json` 注册 `gui.wm.tcp_transport`，立即运行 `TMPDIR=/tmp make PROFILE=x86_64-clang regen-test-catalog` 更新 `config/test-catalog.json` 与 `mk/generated/test-registry.mk`，确保 Commit 4 自身即通过 `check-test-catalog`。

### Phase 5：文档更新与全量收口（Commit 5）
1. 更新 `docs/roadmap.md`（标记 `WB-3` 闭环）、`docs/gui/gui.md`（补充 `wm_proto` v2 TCP/LZ4 架构、SSH `-R` 用法与 `tools/wm-viewer` 构建运行说明）、`docs/changelog.md`。
2. 执行最终全量验收：
   - `TMPDIR=/tmp make PROFILE=x86_64-clang check-test-catalog`
   - `python3 scripts/audit_libc_api.py --audit`
   - 全部 WM / GUI 宿主测试：`test_wm_proto`、`test_wm_client`、`test_wm_compositor`、`test_wm_tcp`、`test_terminal_wm`、`test_gui_windowed`、`test_monitor_wm_format`
   - 双架构构建 `libwm`（含 `llvm-nm` 符号审计与 `llvm-readelf` `DT_NEEDED` 审计）、`user/wm`、`user/terminal`、`user/monitor`
   - `tools/wm-viewer` 构建与 headless 冒烟验证
3. 导出 `git format-patch` 系列与 `APPLY.md`（作者 `aagu <aaguisme@gmail.com>`）。
