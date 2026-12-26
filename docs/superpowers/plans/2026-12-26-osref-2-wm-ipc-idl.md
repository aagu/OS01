# OSREF-2 ① 声明式 `.ipc` IDL 与 `wm_proto` 通道统一实施计划

> 对应目标路径：`docs/superpowers/plans/2026-12-26-osref-2-wm-ipc-idl.md`
> **For agentic workers:** 按任务顺序以垂直切片方式推进，每个任务独立完成「测试 → 实现 → 自动化验收 → 独立提交」。使用 `- [ ]` 跟踪进度。

**Goal** 以协议无关的 `scripts/gen_ipc.py` 和 `libwm/proto/wm.ipc` 作为单一真源，生成物理拆分的客户端/服务端 C11 编解码与回调表分发器，统一 `user/wm`、`libwm` 与 `tools/wm-viewer` 的 `AF_UNIX`/TCP 协议校验，并纳入 CI 一致性与符号隔离门禁。

**Architecture** `wm.ipc` 生成三份头文件（`wm_proto_{wire,client,server}_gen.h`）和三份源文件（`wm_proto_common_gen.c`、`wm_proto_client_gen.c`、`libwm/server/wm_proto_server_gen.c`）。`libwm.a`/`libwm.so` 仅含公共与客户端代码，服务端分发器编入独立归档 `libwm_server.a` 供 `user/wm` 链接，同时被 `tools/wm-viewer` 与 `hosttests` 直接复用。

**Tech Stack** Python 3（仅标准库）、C11、Clang/`ld.lld`、Make、`libwm`、`user/wm`、`tools/wm-viewer`、`hosttests`、QEMU E2E。

**Spec** [OSREF-2 ① 声明式 .ipc IDL 设计](../specs/2026-12-26-osref-2-wm-ipc-idl-design.md)。执行前先完整阅读 Spec §2.5（28 条消息门控总表）与 §4.2（错误码与 FD 所有权契约）。

## 全局约束

* **100% 线缆 ABI 兼容**：不改变 16B `wm_msg_hdr_t`、定长 POD 布局和 4 条变长消息的尾载荷格式；所有 28 条消息均保留 `_Static_assert(sizeof/offsetof)` 与最大帧长静态断言。

* **帧头版本与协商版本解耦**：`min_ver` 检查 `chan->negotiated_version`，不修改既有控制帧 `hdr->version=1` 与像素帧 `hdr->version=2` 的发送习惯。

* **统一错误码策略**：未知 opcode / 握手阶段违规 / 通道或版本不符 / 未协商能力 / 辅助 FD 缺失或多余 / `object_id` 作用域不符 → `WM_ERR_PROTOCOL`；已知消息的长度不匹配 / 保留位非零 / 字符串 NUL 或空/非空约束失败 / 枚举或数值范围越界 / 尾长溢出 → `WM_ERR_INVALID_ARG`。

* **目录与测试规范**：新增 `HOST_CASE` 在原 suite 注册并运行 `make regen-test-catalog`；源码构建显式传 `PACKAGES_DIR=/home/aagu/os01-packages`（按宿主环境）。下文 `H` 代表：

  ```
  make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES="test_wm_suite test_wm_tcp"
  
  ```

## 评审重点

1. `libwm.so` 与 `libwm.a` 零服务端符号泄漏（不得出现 `wm_proto_dispatch_req` / `wm_proto_decode_req_*` / `wm_proto_encode_evt_*`）（任务 1、2）。

2. `WM_REQ_ATTACH_SHM`（`shm_name [nonempty]`）与 `WM_REQ_ATTACH_SHM_FD`（`shm_name [empty]` + `fd=1`）共用 `wm_req_attach_shm_t` 时约束互不干扰（任务 1、2）。

3. `WM_EVT_ERROR`（`phase=any, obj=any`）握手前可正常回调，未知事件 opcode 静默忽略返回 `0`（任务 3）。

4. `user/wm/wm_server.c` 对每条 UNIX 帧调用 `pop_rx_fd_for_frame()`，分发失败时统一关闭 `attached_fd >= 0`，并在帧解码错误/`drop_requested` 时保留 `close_all_rx_fds(c)`（任务 4）。

5. `tools/wm-viewer/wm_viewer_core.c` 注册 `on_ack_configure`/`on_request_grab` no-op 回调，且握手前发送事件时帧头版本按 `negotiated_version == 2 ? 2 : 1` 钳位（任务 5）。

## 文件与职责

| 路径 | 职责 | 
| ----- | ----- | 
| `scripts/gen_ipc.py`、`tools/tests/test_gen_ipc.py` | 协议无关 `.ipc` 编译器、`--check` 校验与生成器自测 | 
| `libwm/proto/wm.ipc` | `wm_proto` 28 条消息单一真源 | 
| `libwm/include/wm/wm_proto_{wire,client,server}_gen.h`、`libwm/include/wm/wm_proto.h` | 拆分生成头文件与兼容总入口 | 
| `libwm/src/wm_proto_{common,client}_gen.c`、`libwm/server/wm_proto_server_gen.c` | 拆分生成源文件（隔离 `libwm.so` 符号面） | 
| `libwm/Makefile`、`user/wm/app.mk`、`tools/wm-viewer/Makefile`、`hosttests/mk/wm.mk` | `libwm_server.a` 构建、sysroot 发布与三端链接 | 
| `mk/components/test-static.mk`、`config/test-scenarios.json` | `check-wm-proto`、`test-wm-proto-idl` 符号隔离审计与 `test-archive-audit` | 
| `libwm/src/{wm_client,wm_surface}.c`、`user/wm/wm_server.c`、`tools/wm-viewer/wm_viewer_core.c` | 三端重构至生成编解码与统一分发器 | 
| `hosttests/cases/{test_wm_suite,test_wm_tcp}.c`、`docs/{gui/gui,roadmap,changelog}.md` | 表驱动边界测试、错误码对齐与文档收口 | 

### 任务 1 协议无关 `.ipc` 编译器、`wm.ipc` 真源与拆分构建接入

**文件** `scripts/gen_ipc.py`、`tools/tests/test_gen_ipc.py`、`libwm/proto/wm.ipc`、`libwm/include/wm/wm_proto_{wire,client,server}_gen.h`、`libwm/include/wm/wm_proto.h`、`libwm/src/wm_proto_{common,client}_gen.c`、`libwm/server/wm_proto_server_gen.c`、`libwm/Makefile`、`tools/wm-viewer/Makefile`、`hosttests/mk/wm.mk`。

* \[ \] 先编写 `tools/tests/test_gen_ipc.py`，覆盖：

  * 最小协议解析（`protocol`/`const`/`enum`/`struct`/`req`/`evt`/`tail`/`payload ... where`）；

  * LP64 隐式 padding 检测（故意构造 `u8 + u32` 结构必须报错退出）；

  * `tail` 超出 `v1_max_body`/`v2_max_body`、未声明长度字段、`fd=1` 配 `transport=tcp` 等非法声明必须报错退出；

  * 确定性生成与 `--check` 校验（原样通过、篡改生成文件 1 字节后返回非 0 并输出 diff）。

* \[ \] 运行 `python3 tools/tests/test_gen_ipc.py` 确认初始失败（RED）。

* \[ \] 实现 `scripts/gen_ipc.py`（纯 Python 3 标准库）：

  * 支持 Spec §2 的全部语法、LP64 偏移计算与零隐式填充校验；

  * 生成三份头文件与三份 `.c` 文件（含完整 `_Static_assert(sizeof/offsetof)`、最大帧长断言、`wm_proto_msg_meta_t`、`wm_proto_encode_*`/`wm_proto_decode_*`、`wm_proto_dispatch_req()`/`wm_proto_dispatch_evt()`）。

* \[ \] 编写完整 `libwm/proto/wm.ipc`（严格对齐 Spec §2.5 的全部 28 条消息），运行生成器产出 6 个生成文件入仓。

* \[ \] 将 `libwm/include/wm/wm_proto.h` 精简为对外兼容入口（`#include <wm/wm_proto_wire_gen.h>` 与 `#include <wm/wm_proto_client_gen.h>`，保留帧编解码、LZ4 与 3 个手写校验声明）。

* \[ \] 更新构建脚本：

  * `libwm/Makefile`：新增 `SERVER_ARCHIVE := $(BUILD_DIR)/lib/libwm_server.a`（仅含 `wm_proto_server_gen.o`）与 `.libwm_server_objlist.stamp`，将其加入 `all:` 与 `install:`；将 `wm_proto_{wire,client}_gen.h` 加入 `%.o`/`%.pic.o` 以及显式 `wm_lz4.o`/`wm_lz4.pic.o` 规则依赖，将 `wm_proto_{wire,server}_gen.h` 加入 `wm_proto_server_gen.o` 依赖，并将 `wm_proto_server_gen.d` 追加到 `ALL_DEPS`；`install` 同步发布 `libwm_server.a` 与三份生成头文件；

  * `tools/wm-viewer/Makefile`：仅接入 `wm_proto_common_gen.o` 与 `wm_proto_server_gen.o`（**不编译 `wm_proto_client_gen.c`**），并将 `wm_proto_{wire,server}_gen.h` 加入相关 `.o` 依赖；

  * `hosttests/mk/wm.mk`：将 `wm_proto_common_gen.o` 与 `wm_proto_client_gen.o` 加入 `WM_HOST_OBJS`，将 `wm_proto_server_gen.o` 加入 `LINK_GROUP_wm-suite` 与 `test_wm_tcp.elf`。

* \[ \] **验收**：运行 `python3 tools/tests/test_gen_ipc.py`、`scripts/gen_ipc.py --check ...`、双架构 `make PROFILE={x86_64-clang,aarch64-clang} lib`、`make wm-viewer-headless` 与 `H`，确认零回归通过。提交 `feat(wm): add declarative .ipc IDL compiler and generated wm_proto codecs`。

### 任务 2 表驱动协议边界测试与 CI 一致性/符号隔离门禁

**文件** `hosttests/cases/test_wm_suite.c`、`mk/components/test-static.mk`、`config/test-scenarios.json`（及生成目录）。

* \[ \] 在 `hosttests/cases/test_wm_suite.c` 新增 IDL 协议测试组（注册到 `test-scenarios.json`）：

  * `test_wm_idl_roundtrip_all`：遍历 `wm_proto_msg_meta` 全部 28 条消息，验证合法消息 `encode -> decode` 往返及与既有 wire 字节完全一致（含 `WM_REQ_CLIPBOARD_SET` / `WM_EVT_CLIPBOARD_DATA` 的 `byte_len == 0` 且 `view.data == NULL`）。

  * `test_wm_idl_decode_bounds`：逐条注入截断载荷、超长载荷、变长尾长不匹配与 `uint32_t` 乘法溢出（如 `count = 0x10000001u`）、非零 `reserved`、缺 NUL 的 `cstr`、`ATTACH_SHM` 空名、`ATTACH_SHM_FD` 非空名、`DAMAGE count = 0`、越界 `wm_layer`/`wm_pixel_encoding`/`wm_key_action`/`wm_pointer_kind`、非法 bitmask，断言均返回失败。

  * `test_wm_idl_dispatch_gates`：覆盖 `wm_proto_dispatch_req()` 全部 8 步顺序——未知 opcode、未握手发业务帧（`fatal_drop=1`）、重复 `HELLO`（`fatal_drop=1`）、TCP 发 `ATTACH_SHM`/`ATTACH_SHM_FD`、UNIX 发 `ATTACH_INLINE`/`PUT_PIXELS`、未协商 `WM_CAP_LAYERS`/`WM_CAP_CLIPBOARD`/`WM_CAP_SHM_FD`、缺失/多余 `attached_fd`、`object_id` 作用域错误、未注册 `ops` 回调返回 `WM_ERR_PROTOCOL`，以及已知消息字段非法返回 `WM_ERR_INVALID_ARG`。

* \[ \] 在 `mk/components/test-static.mk` 新增 `check-wm-proto` 目标并注册 `test-wm-proto-idl` 到 `STATIC_AUDIT_TARGETS`（显式声明前置依赖 `$(STAMPS_DIR)/libwm-install.stamp` 以确保干净构建树可独立运行）：

  * 执行 `scripts/gen_ipc.py --check` 校验生成物零漂移；

  * 使用 `$(LLVM_NM)` 校验 `$(LIBWM_BUILD_DIR)/lib/libwm.a` 与 `libwm.so` 不含 `wm_proto_dispatch_req`、`wm_proto_decode_req_`、`wm_proto_encode_evt_` 符号；

  * 将 `libwm_server.a:.libwm_server_objlist.stamp` 加入 `STATIC_AUDIT_ARG_archive-audit`（涵盖构建目录与 staging 目录）。

* \[ \] **验收**：运行 `make regen-test-catalog`、`H`、`make PROFILE=x86_64-clang test-wm-proto-idl test-archive-audit` 及 `make PROFILE=aarch64-clang test-archive-audit` 全绿。提交 `test(wm): add IDL boundary suite and static generation/symbol gates`。

### 任务 3 客户端重构（`libwm` 切换至生成编解码与 `wm_proto_dispatch_evt()`）

**文件** `libwm/internal/wm_internal.h`、`libwm/src/wm_client.c`、`libwm/src/wm_surface.c`、`hosttests/cases/test_wm_suite.c`。

* \[ \] 先在 `test_wm_suite.c` 补充客户端事件分发用例 `test_wm_client_idl_dispatch`（同步更新 `test-scenarios.json` 并运行 `make regen-test-catalog`）：

  * 握手前收到 `WM_EVT_ERROR`（`object_id=0`）正常回调 `on_error`；

  * 握手完成后收到重复 `WM_EVT_WELCOME` 返回协议错误；

  * 收到未知事件 opcode（合法帧头）静默忽略并返回 `0`；

  * 收到 `WM_EVT_KEY` 非零 `reserved` 或越界 `action` 返回 `-1`。

* \[ \] 在 `wm_client_t` 中嵌入 `wm_proto_channel_ctx_t chan`，在连接建立与 `wm_client_connect()` 握手循环中用 `wm_proto_decode_evt_welcome()` 解码 `WM_EVT_WELCOME` 并同步更新 `transport`/`greeted`/`negotiated_version`/`negotiated_caps`/`max_payload`；后续读帧循环向 `wm_proto_try_decode_frame_ex()` 传入 `client->chan.max_payload`。

* \[ \] 将 `libwm/src/wm_client.c` 与 `libwm/src/wm_surface.c` 中所有请求发送路径改用生成的 `wm_proto_encode_req_*()`（保持控制消息发 v1 帧头、TCP 像素消息发 v2 帧头）。

* \[ \] 将 `wm_client_handle_frame()` 中的手写 `switch (hdr->type)` 替换为 `wm_proto_dispatch_evt(&client->chan, hdr, payload, &s_client_evt_ops, client)`。

* \[ \] **验收**：运行双架构 `make PROFILE={x86_64-clang,aarch64-clang} lib`、`python3 scripts/audit_libc_api.py --audit`、`make PROFILE=x86_64-clang test-wm-proto-idl` 与 `H` 全绿。提交 `refactor(libwm): migrate client codec and event dispatch to generated IDL`。

### 任务 4 服务端重构（`user/wm/wm_server.c` 通道统一与 `wm_proto_dispatch_req()` 接入）

**文件** `user/wm/app.mk`、`user/wm/wm_server.h`、`user/wm/wm_server.c`、`hosttests/cases/test_wm_suite.c`、`hosttests/cases/test_wm_tcp.c`。

* \[ \] 先在 `test_wm_suite.c` 补充服务端通道统一与 FD 防泄漏用例 `test_wm_server_stray_fd_and_unified_errors`（同步更新 `test-scenarios.json` 并运行 `make regen-test-catalog`）：

  * 向非 `ATTACH_SHM_FD` 请求（如 `WM_REQ_PING`）随帧附带一个有效 fd，断言服务端返回 `WM_ERR_PROTOCOL` 且关闭该 fd（无 fd 泄漏）；

  * 覆盖粘包场景 `[PING][ATTACH_SHM_FD+fd]`（按 `AF_UNIX` `recvmsg` 边界校验辅助 fd 归属不串帧）；

  * 验证 Spec §4.2 的统一错误码归类（未协商能力/通道不符 → `WM_ERR_PROTOCOL`，长度/字段错误 → `WM_ERR_INVALID_ARG`）。

* \[ \] 更新 `user/wm/app.mk`：`APP_LDLIBS := -lwm_server -lwm -lgfx -lgui`；在 `user/wm/wm_server.c` 中显式 `#include <wm/wm_proto_server_gen.h>`。

* \[ \] 统一接收缓冲与解包循环：在 `wm_client_conn_t` 中保留 UNIX 固定内联缓冲 `rx_inline[WM_CLIENT_RX_CAP]`（8 KiB，避免膨胀 `wm_server_t` BSS）与 TCP 堆分配缓冲 `rx_heap`（`WM_CLIENT_V2_RX_CAP`），通过统一指针/容量视图 `uint8_t *rx_ptr; size_t rx_cap;` 与 `wm_proto_channel_ctx_t chan` 收口，删除两套平行解包分支，统一按 `c->rx_cap` 执行 `recv`/`recvmsg` 并按 `c->chan.max_payload` 调用 `wm_proto_try_decode_frame_ex()`。

* \[ \] 对 UNIX 连接解出的每一帧均调用 `pop_rx_fd_for_frame()`，传入 `wm_proto_dispatch_req(&c->chan, &hdr, payload, fd, &s_server_req_ops, &ctx, &err)`；当返回非 0 时：

  * 若 `fd >= 0` 则立即 `close(fd)`；

  * 发送 `send_error(srv, client_idx, err.object_id, err.code, err.req_type, err.detail)`；

  * 若 `err.fatal_drop` 置位则设置 `c->drop_requested = true`；

  * 在 `wm_proto_try_decode_frame_ex() < 0` 或 `drop_requested` 断连清理路径上继续保留 `close_all_rx_fds(c)`。

* \[ \] 将 16 个请求处理器迁移至强类型 `s_server_req_ops` 回调表，保留手写语义校验（`on_hello` 的 UNIX-v1 限制、`on_attach_shm` 的 `wm_proto_validate_shm_name`、`on_create_layer_surface` 的 `wm_proto_validate_layer`、`on_put_pixels` 的 RAW/LZ4 与区域边界校验），并将事件发送路径切换至 `wm_proto_encode_evt_*()`。

* \[ \] 按 Spec §4.2 对齐清单，更新 `test_wm_suite.c` 与 `test_wm_tcp.c` 中既有断言：

  * 未协商能力/通道不符由 `WM_ERR_PERMISSION` 更新为 `WM_ERR_PROTOCOL`（含 `CREATE_LAYER_SURFACE` 缺 `WM_CAP_LAYERS` 时错误 `object_id = 0`）；

  * 已知消息长度错误由 `WM_ERR_PROTOCOL` 更新为 `WM_ERR_INVALID_ARG`；

  * `WM_REQ_CREATE_SURFACE` 拒绝非零 `hdr->object_id`。

* \[ \] **验收**：运行双架构 `make PROFILE={x86_64-clang,aarch64-clang} user`、`python3 tools/tests/audit_user_pie.py` 与 `H` 全绿。提交 `refactor(wm): unify server channel framing and dispatch via generated IDL`。

### 任务 5 `tools/wm-viewer` 重构、双架构 QEMU E2E 验收与文档收口

**文件** `tools/wm-viewer/wm_viewer_core.h`、`tools/wm-viewer/wm_viewer_core.c`、`hosttests/cases/test_wm_tcp.c`、`docs/gui/gui.md`、`docs/roadmap.md`、`docs/changelog.md`。

* \[ \] 先在 `test_wm_tcp.c` 补充 `wm-viewer` 协议对齐用例：

  * 发送带非零 `reserved` 的 `WM_REQ_PING`、`count=0` 的 `WM_REQ_DAMAGE`、缺 NUL 标题的 `WM_REQ_CREATE_SURFACE`，断言 `wm_viewer_core` 与 `wm_server` 返回一致的 `WM_ERR_INVALID_ARG`；

  * 握手失败触发 `WM_EVT_ERROR` 时断言帧头 `hdr.version == WM_PROTO_VERSION`（不为 0）；

  * 发送合法 `WM_REQ_ACK_CONFIGURE` 与 `WM_REQ_REQUEST_GRAB`，断言 `wm_viewer_core` 作为 no-op 正常处理且不返回错误。

* \[ \] 重构 `tools/wm-viewer/wm_viewer_core.c`：

  * 显式 `#include <wm/wm_proto_server_gen.h>`，在 `viewer_client_t` 维护 `wm_proto_channel_ctx_t chan`（`transport=WM_PROTO_TRANSPORT_TCP, max_payload=WM_V2_MAX_PAYLOAD_BYTES`）；

  * 将 `viewer_dispatch_frame()` 替换为 `wm_proto_dispatch_req()`，注册全量支持的回调以及 `on_ack_configure` / `on_request_grab` 显式 no-op 回调；

  * 事件发送改用 `wm_proto_encode_evt_*()`，并保持帧头版本钳位 `uint16_t ver = (c->chan.negotiated_version == WM_PROTO_VERSION_V2) ? WM_PROTO_VERSION_V2 : WM_PROTO_VERSION;`。

* \[ \] 编译宿主 `make wm-viewer-headless`（环境含 SDL2 时一并编译 `make wm-viewer`）并运行 `H`。

* \[ \] 执行全量双架构回归门禁：

  * `make PROFILE=x86_64-clang check-test-catalog test-host test-static`

  * `make PROFILE=x86_64-clang KERNEL_LOCKDEP=1 disk.img` 与 `qemutests/wm_e2e_test.py`、`qemutests/terminal_wm_e2e.py`（覆盖 SMP=1/2 与远程 `wm-viewer`）

  * `make PROFILE=aarch64-clang aarch64-uefi` 与 aarch64 WM / terminal-wm / 远程 `wm-viewer` E2E

* \[ \] 更新 `docs/gui/gui.md`（记录 `.ipc` IDL 真源、拆分库边界与 `check-wm-proto` 入口）、`docs/roadmap.md`（将 `OSREF-2` ① 标记为已完成）与 `docs/changelog.md`。

* \[ \] 提交 `refactor(wm-viewer): adopt generated wm_proto dispatcher and close OSREF-2 IDL`。