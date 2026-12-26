# OSREF-2 ① 声明式 `.ipc` IDL 与 `wm_proto` 通道统一设计

> 对应目标路径：`docs/superpowers/specs/2026-12-26-osref-2-wm-ipc-idl-design.md`
> 基准仓库：`aagu/OS01`（`master`，`OSREF-2` ② 已合入）

## 1. 范围与定位

本设计落实 [roadmap.md](../../roadmap.md#其他-os-设计借鉴) 中 `OSREF-2` 的第 ① 项：引入极简、协议无关的声明式 `.ipc` IDL 编译器 `scripts/gen_ipc.py`，以 `libwm/proto/wm.ipc` 作为 `wm_proto` v1/v2 协议的单一真源（SSOT），自动生成零堆分配 C11 线缆类型、静态 ABI 断言、编解码函数与回调表驱动的请求/事件分发器，并重构 `user/wm/wm_server.c`、`libwm/src/wm_client.c` 与 `tools/wm-viewer/wm_viewer_core.c`，统一本地 `AF_UNIX` 与远程 TCP 通道的帧校验与路由。

### 1.1 设计目标
- **100% 二进制线缆兼容**：沿用现有 16 字节 `wm_msg_hdr_t`（小端，magic `0x4D573130`）+ 定长 POD struct + 紧随其后的变长尾载荷布局，零拷贝热路径（`WM_REQ_PUT_PIXELS`、`WM_REQ_DAMAGE`、`WM_REQ_CLIPBOARD_SET`、`WM_EVT_CLIPBOARD_DATA`）保持原有开销。
- **协议无关的通用生成器**：`scripts/gen_ipc.py` 不硬编码 `wm_proto` 语义，所有前缀、magic、版本、载荷上限与错误码枚举均由 `.ipc` 头部声明，后续 OS01 内部守护进程（如 `fand`、桌面扩展服务）可直接复用同一工具链。
- **物理拆分客户端与服务端代码**：生成产物按职责拆分为独立 `.h`/`.c` 文件；服务端分发器编入独立静态库 `libwm_server.a`，不进入 `libwm.so` / `libwm.a`，保持客户端共享库最小导出面。
- **消除三端校验漂移**：将长度匹配、保留位归零、字符串 NUL 终结、枚举/数值范围、变长尾溢出、`object_id` 作用域、握手状态、能力位与通道/FD 门控全部收敛到生成层统一执行。
- **入仓生成物 + CI 一致性门禁**：生成代码提交到仓库，通过 `scripts/gen_ipc.py --check` 接入 `make check-wm-proto` 与静态审计门禁。

### 1.2 明确非目标
- 不改变 `OSREF-2` ② 已确定的分层布局语义与 `WM_REQ_CREATE_LAYER_SURFACE` 88 字节 ABI。
- 不涉足 `OSREF-2` ③ 的 Plan 9 风格虚拟控制节点（`/proc/wm/` 或 `/dev/clipboard`），其文本/原始流接口继续独立演进。
- 不将 `user/testd` 串口 RPC、PTY/管道、`dropbear`/`ospkg`/`bugreport`/`curl` 等外部或流式协议迁入 `.ipc`。
- 不引入 C++、运行时反射、动态内存分配或第三方 Python 依赖（仅使用 Python 3.8+ 标准库）。

## 2. `.ipc` DSL 语法与语义规范

### 2.1 词法与顶层结构
- 行注释使用 `// ...`，块注释使用 `/* ... */`；标识符满足 `[A-Za-z_][A-Za-z0-9_]*`；整数字面量支持十进制、十六进制（`0x...`）、位移表达式（`1 << N`）与简单乘法常量表达式（如 `64 * 1024 * 1024`）。
- 单个 `.ipc` 文件包含五类顶层声明：
  1. **协议头 `protocol`**：声明协议名、C 符号前缀、magic、版本上限与错误码类型。
  2. **常量 `const` / 位掩码 `flags` / 枚举 `enum`**：映射到 C 宏或 `typedef enum`。
  3. **可复用子结构 `struct`**：如 `wm_rect`，按显式字段顺序生成小端 POD 结构。
  4. **请求 `req` 与事件 `evt`**：声明 opcode、方向、门控属性、定长字段与可选变长尾载荷。

### 2.2 语法示例（覆盖 `wm_proto` 全部模式）

```ipc
protocol wm_proto {
    prefix      = "wm";
    magic       = 0x4D573130;
    v1_version  = 1;
    v2_version  = 2;
    v1_max_body = 4096;
    v2_max_body = 65536;
    error_enum  = wm_err;
}

const WM_MAX_DAMAGE_RECTS    = 64;
const WM_TITLE_MAX           = 64;
const WM_SHM_NAME_MAX        = 64;
const WM_MAX_SURFACE_DIM     = 8192;
const WM_CLIPBOARD_MAX_BYTES = 3840;
const WM_PIXEL_TILE_MAX_RAW  = 61440;

enum wm_layer : u32 {
    WM_LAYER_BACKGROUND = 0,
    WM_LAYER_NORMAL     = 1,
    WM_LAYER_TOP        = 2,
    WM_LAYER_OVERLAY    = 3,
}

struct wm_rect {
    u32 x;
    u32 y;
    u32 w;
    u32 h;
}

// 1) 握手请求（仅未握手时允许；UNIX 下要求 client_version==1 留待 on_hello 语义层检查）
req 0x0001 hello [obj=root, phase=handshake] {
    u32 client_version [range=1..2];
    u32 capabilities;
    zero u32 reserved0;
    zero u32 reserved1;
}

// 2) 零载荷对象请求 / 事件
req 0x0003 destroy_surface [obj=surface];
evt 0x0108 close           [obj=surface];

// 3) 能力门控 + 枚举 + 定长 NUL 字符串
req 0x0010 create_layer_surface [obj=root, cap=WM_CAP_LAYERS] {
    u32 surface_id [min=1];
    u32 width      [range=1..WM_MAX_SURFACE_DIM];
    u32 height     [range=1..WM_MAX_SURFACE_DIM];
    u32 flags;
    enum wm_layer layer;
    u32 exclusive_zone;
    cstr[WM_TITLE_MAX] title;
}

// 4) 同载荷复用的按消息字段覆盖：ATTACH_SHM 要求非空名，ATTACH_SHM_FD 要求空名 + 1 个 fd
req 0x0005 attach_shm [obj=surface, transport=unix] {
    u32 buffer_id  [max=1];
    u32 buffer_gen [min=1];
    u32 width      [range=1..WM_MAX_SURFACE_DIM];
    u32 height     [range=1..WM_MAX_SURFACE_DIM];
    u32 stride;
    u32 format;
    u32 byte_size;
    zero u32 reserved;
    cstr[WM_SHM_NAME_MAX] shm_name [nonempty];
}

req 0x000B attach_shm_fd [obj=surface, transport=unix, cap=WM_CAP_SHM_FD, fd=1]
    payload wm_req_attach_shm where { shm_name [empty]; };

// 5) 变长结构体数组尾载荷（count 必须 >= 1）
req 0x0006 damage [obj=surface] {
    u32 count [range=1..WM_MAX_DAMAGE_RECTS];
    zero u32 reserved;
    tail wm_rect rects[count];
}

// 6) v2 TCP 变长字节流尾载荷（RAW/LZ4 跨字段算术校验留在 on_put_pixels）
req 0x000F put_pixels [obj=surface, transport=tcp, min_ver=2, cap=WM_CAP_INLINE_PIXELS] {
    u32 buffer_id  [max=1];
    u32 buffer_gen [min=1];
    u32 x;
    u32 y;
    u32 w [range=1..WM_MAX_SURFACE_DIM];
    u32 h [range=1..WM_MAX_SURFACE_DIM];
    enum wm_pixel_encoding encoding;
    u32 raw_bytes     [range=1..WM_PIXEL_TILE_MAX_RAW];
    u32 payload_bytes [range=1..WM_PIXEL_TILE_MAX_RAW];
    tail u8 data[payload_bytes];
}

// 7) 允许空尾载荷的剪贴板消息（byte_len == 0 时 view->data 为 NULL）
req 0x000C clipboard_set [obj=root, cap=WM_CAP_CLIPBOARD] {
    u32 mime_type [range=0..0];
    u32 byte_len  [max=WM_CLIPBOARD_MAX_BYTES];
    u32 serial;
    zero u32 reserved;
    tail u8 data[byte_len];
}

// 8) 握手事件与全阶段错误事件
evt 0x0100 welcome [obj=root, phase=handshake] {
    u32 server_version [range=1..2];
    u32 capabilities;
    u32 screen_width;
    u32 screen_height;
    u32 format;
    zero u32 reserved;
}

evt 0x0101 error [obj=any, phase=any] {
    u32 code;
    u32 req_type;
    u32 detail;
    zero u32 reserved;
}
```

### 2.3 类型系统与字段约束
- **定长标量**：`u8`/`u16`/`u32`/`u64`、`i8`/`i16`/`i32`/`i64`、`enum <name>`（按其声明的底层整数宽度编码）。
- **定长字符串 `cstr[N]`**：生成 `char field[N]`；默认解码强制 `memchr(field, '\0', N) != NULL`；可选附加 `[nonempty]`（额外要求 `field[0] != '\0'`）或 `[empty]`（要求 `field[0] == '\0'`）；编码时校验调用方输入满足同一约束。
- **保留零字段 `zero <scalar> <name>`**：解码时强制 `field == 0`；编码时允许自动清零或校验为 0。
- **数值与位掩码约束**：`[min=A]`、`[max=B]`、`[range=A..B]`、`[mask=EXPR]`（检查 `(val & ~(EXPR)) == 0`）。
- **变长尾载荷 `tail <T> <name>[<len_field>]`**：每条消息最多声明一个 `tail`，且必须位于消息末尾；`<len_field>` 必须是同消息中的前置无符号整型字段。生成器自动计算并检查：
  - `fixed_size = sizeof(fixed_struct)`；
  - 宽整数（`uint64_t`）计算 `tail_bytes = (uint64_t)hdr_struct.<len_field> * sizeof(T)`；
  - 校验 `hdr_len >= fixed_size` 且 `(uint64_t)(hdr_len - fixed_size) == tail_bytes`；
  - 当 `<len_field> == 0` 且允许为 0 时（如 `WM_REQ_CLIPBOARD_SET`、`WM_EVT_CLIPBOARD_DATA`），解包视图的尾指针 `view->data` 置为 `NULL`；
  - 静态断言 `sizeof(fixed_struct) + max(<len_field>) * sizeof(T) <= channel_max_body`（按消息 `min_ver` 选 v1 或 v2 上限）。
- **结构复用 `payload <struct_name> [where { ... }]`**：用于 `WM_REQ_ATTACH_SHM_FD` 复用 `wm_req_attach_shm_t`，并通过 `where` 块覆盖单字段静态约束（如 `shm_name [empty]`），避免重复定义等价结构体。
- **自然对齐与零隐式填充校验**：`scripts/gen_ipc.py` 按 C11 LP64（x86_64 与 aarch64 一致）计算每个结构体字段偏移和总大小；若出现编译器隐式 padding（相邻字段空洞或尾部对齐补齐），生成器直接报错，强制在 `.ipc` 中显式写出 `zero` 填充字段，保证双架构及宿主 `wm-viewer` 字节布局严格一致。
- **保留在手写语义层的跨字段校验**：涉及上下文状态或跨字段算术的规则保留在手写回调与 `libwm/src/wm_proto.c`：
  - `wm_proto_validate_shm_name(name, peer_pid)`（绑定 `SO_PEERCRED` PID 前缀）；
  - `wm_proto_validate_surface_dims(w, h, stride, format, byte_size)`；
  - `wm_proto_validate_layer(req, screen_w, screen_h)`；
  - `on_put_pixels` 中的 `raw_bytes == (uint64_t)w * h * 4u`、`WM_PIXEL_ENC_RAW` 下 `payload_bytes == raw_bytes`、`WM_PIXEL_ENC_LZ4` 解压后长度匹配与 `x+w <= surface.w`/`y+h <= surface.h`；
  - `on_hello` 中 `UNIX` 通道强制 `client_version == 1`。

### 2.4 消息级属性（门控元数据）
| 属性 | 可选值 | 默认值 | 含义 |
|---|---|---|---|
| `obj` | `root` / `surface` / `any` | `root` | `root` 要求 `hdr.object_id == 0`；`surface` 要求 `hdr.object_id != 0`；`any` 不限制 |
| `phase` | `handshake` / `ready` / `any` | `ready` | `handshake` 仅在 `!greeted` 时合法；`ready` 仅在 `greeted` 后合法；`any` 不限制 |
| `transport` | `unix` / `tcp` / `any` | `any` | `unix` 仅限 AF_UNIX；`tcp` 仅限 TCP 通道；`any` 双通道通用 |
| `min_ver` | `1` / `2` | `1` | 要求 `chan->negotiated_version >= min_ver`（**检查协商版本，而非帧头 `hdr->version`**） |
| `cap` | `<WM_CAP_*>` | `0` | 要求 `(chan->negotiated_caps & cap) == cap` |
| `fd` | `0` / `1` | `0` | `1` 要求随帧携带有效 `attached_fd >= 0`（仅允许 `transport=unix`）；`0` 要求无附带 fd |

### 2.5 全部 28 条 `wm_proto` 消息门控总表
| Opcode | 名称 | 方向 | `obj` | `phase` | `transport` | `min_ver` | `cap` | `fd` | 关键静态约束 |
|---|---|---|---|---|---|---|---|---|---|
| `0x0001` | `hello` | req | `root` | `handshake` | `any` | 1 | 0 | 0 | `client_version 1..2`, `zero reserved0/1` |
| `0x0002` | `create_surface` | req | `root` | `ready` | `any` | 1 | 0 | 0 | `surface_id>=1`, `w/h 1..8192`, `flags mask(DECORATED\|RESIZABLE\|BACKGROUND)`, `zero reserved0/1`, `cstr title` |
| `0x0003` | `destroy_surface` | req | `surface` | `ready` | `any` | 1 | 0 | 0 | 零载荷 |
| `0x0004` | `set_title` | req | `surface` | `ready` | `any` | 1 | 0 | 0 | `cstr[64] title` |
| `0x0005` | `attach_shm` | req | `surface` | `ready` | `unix` | 1 | 0 | 0 | `buffer_id 0..1`, `buffer_gen>=1`, `zero reserved`, `cstr[64] shm_name [nonempty]` |
| `0x0006` | `damage` | req | `surface` | `ready` | `any` | 1 | 0 | 0 | `count 1..64`, `zero reserved`, `tail wm_rect rects[count]` |
| `0x0007` | `commit` | req | `surface` | `ready` | `any` | 1 | 0 | 0 | `buffer_id 0..1`, `buffer_gen>=1`, `zero flags` |
| `0x0008` | `ack_configure` | req | `surface` | `ready` | `any` | 1 | 0 | 0 | `serial>=1`, `zero reserved` |
| `0x0009` | `request_grab` | req | `surface` | `ready` | `any` | 1 | 0 | 0 | `grab_mask mask(POINTER\|KEYBOARD)`, `zero flags` |
| `0x000A` | `ping` | req | `root` | `ready` | `any` | 1 | 0 | 0 | `zero reserved` |
| `0x000B` | `attach_shm_fd` | req | `surface` | `ready` | `unix` | 1 | `SHM_FD` | 1 | `payload wm_req_attach_shm where { shm_name [empty]; }` |
| `0x000C` | `clipboard_set` | req | `root` | `ready` | `any` | 1 | `CLIPBOARD` | 0 | `mime_type==0`, `byte_len 0..3840`, `zero reserved`, `tail u8 data[byte_len]` |
| `0x000D` | `clipboard_get` | req | `root` | `ready` | `any` | 1 | `CLIPBOARD` | 0 | `zero reserved` |
| `0x000E` | `attach_inline` | req | `surface` | `ready` | `tcp` | 2 | `INLINE_PIXELS` | 0 | `buffer_id 0..1`, `buffer_gen>=1`, `w/h 1..8192` |
| `0x000F` | `put_pixels` | req | `surface` | `ready` | `tcp` | 2 | `INLINE_PIXELS` | 0 | `buffer_id 0..1`, `buffer_gen>=1`, `w/h 1..8192`, `enum encoding`, `raw/payload 1..61440`, `tail u8 data[payload_bytes]` |
| `0x0010` | `create_layer_surface` | req | `root` | `ready` | `any` | 1 | `LAYERS` | 0 | `surface_id>=1`, `w/h 1..8192`, `enum wm_layer`, `cstr[64] title` |
| `0x0100` | `welcome` | evt | `root` | `handshake` | `any` | 1 | 0 | 0 | `server_version 1..2`, `zero reserved` |
| `0x0101` | `error` | evt | `any` | `any` | `any` | 1 | 0 | 0 | `zero reserved` |
| `0x0102` | `configure` | evt | `surface` | `ready` | `any` | 1 | 0 | 0 | `zero reserved0/1` |
| `0x0103` | `buffer_release` | evt | `surface` | `ready` | `any` | 1 | 0 | 0 | `buffer_id 0..1`, `buffer_gen>=1` |
| `0x0104` | `key` | evt | `surface` | `ready` | `any` | 1 | 0 | 0 | `enum wm_key_action`, `zero reserved` |
| `0x0105` | `pointer` | evt | `surface` | `ready` | `any` | 1 | 0 | 0 | `enum wm_pointer_kind`, `zero reserved0/1` |
| `0x0106` | `focus` | evt | `surface` | `ready` | `any` | 1 | 0 | 0 | `zero reserved` |
| `0x0107` | `grab_state` | evt | `surface` | `ready` | `any` | 1 | 0 | 0 | `grab_mask mask(POINTER\|KEYBOARD)` |
| `0x0108` | `close` | evt | `surface` | `ready` | `any` | 1 | 0 | 0 | 零载荷 |
| `0x0109` | `pong` | evt | `root` | `ready` | `any` | 1 | 0 | 0 | `zero reserved` |
| `0x010A` | `clipboard_data` | evt | `root` | `ready` | `any` | 1 | `CLIPBOARD` | 0 | `mime_type==0`, `byte_len 0..3840`, `tail u8 data[byte_len]` |
| `0x010B` | `clipboard_changed` | evt | `root` | `ready` | `any` | 1 | `CLIPBOARD` | 0 | `mime_type==0`, `byte_len 0..3840`, `zero reserved` |

## 3. 文件拆分与模块边界

为保证 `libwm.so` 不导出任何服务端分发符号，同时让 `user/wm`、`tools/wm-viewer` 与 `hosttests` 干净复用服务端生成代码，采用如下物理拆分：

| 文件路径 | 归属 | 产物去向 | 职责 |
|---|---|---|---|
| `scripts/gen_ipc.py` | 工具链 | 仓库脚本 | 通用 `.ipc` 解析器、布局校验器、C11 代码生成器与 `--check` 校验器 |
| `libwm/proto/wm.ipc` | 真源 | 仓库真源 | `wm_proto` 28 条消息、常量、枚举与约束声明 |
| `libwm/include/wm/wm_proto_wire_gen.h` | 生成（入仓） | sysroot `usr/include/wm/` | 常量、枚举、POD struct、变长 `*_view_t`、`_Static_assert`、`wm_proto_msg_meta_t`、`wm_proto_channel_ctx_t` |
| `libwm/include/wm/wm_proto_client_gen.h` | 生成（入仓） | sysroot `usr/include/wm/` | 16 条 `wm_proto_encode_req_*`、12 条 `wm_proto_decode_evt_*`、`wm_proto_evt_ops_t`、`wm_proto_dispatch_evt()` |
| `libwm/include/wm/wm_proto_server_gen.h` | 生成（入仓） | sysroot `usr/include/wm/` | 16 条 `wm_proto_decode_req_*`、12 条 `wm_proto_encode_evt_*`、`wm_proto_req_ops_t`、`wm_proto_dispatch_req()` |
| `libwm/include/wm/wm_proto.h` | 手写（保留） | sysroot `usr/include/wm/` | 对外兼容入口：`#include` `wire_gen.h` 与 `client_gen.h`，保留帧编解码、LZ4 与语义校验函数声明 |
| `libwm/src/wm_proto_common_gen.c` | 生成（入仓） | `libwm.a` / `libwm.so` / `wm-viewer` / `hosttests` | `wm_proto_find_msg_meta()` 与共享元数据查表 |
| `libwm/src/wm_proto_client_gen.c` | 生成（入仓） | `libwm.a` / `libwm.so` / `hosttests` | 客户端编解码与 `wm_proto_dispatch_evt()` 实现 |
| `libwm/server/wm_proto_server_gen.c` | 生成（入仓） | `libwm_server.a` / `wm-viewer` / `hosttests` | 服务端编解码与 `wm_proto_dispatch_req()` 实现（**绝不编入 `libwm.a` / `libwm.so`**） |
| `libwm/src/wm_proto.c` | 手写（保留） | `libwm.a` / `libwm.so` / `wm-viewer` / `hosttests` | `wm_proto_encode_frame_ex`、`wm_proto_try_decode_frame_ex`、`validate_shm_name`、`validate_surface_dims`、`validate_layer` |

### 3.1 构建与符号隔离
- **`libwm/Makefile`**：
  - 继续用 `wildcard $(LIBWM_DIR)/src/*.c` 构建 `libwm.a` 与 `libwm.so`（自动包含 `wm_proto_common_gen.c` 与 `wm_proto_client_gen.c`，天然排除 `libwm/server/`）；
  - 新增静态归档 `libwm_server.a`（仅含 `wm_proto_server_gen.o`）及 `.libwm_server_objlist.stamp`；
  - 将 `wm_proto_wire_gen.h`、`wm_proto_client_gen.h` 加入 `%.o`/`%.pic.o` 模式规则依赖，将 `wm_proto_wire_gen.h`、`wm_proto_server_gen.h` 加入 `wm_proto_server_gen.o` 依赖；
  - `install` 目标同步发布 `libwm_server.a` 与三份 `wm_proto_*_gen.h` 到 `$(INSTALL_ROOT)/usr/{lib,include/wm}/`。`mk/components/sysroot.mk` 已对 `find $(OS01_ROOT)/libwm` 计算 SHA-256，无需额外修改即可自动重算 staging 缓存键。
- **`user/wm/`**：`user/wm/wm_server.c` 显式 `#include <wm/wm_proto_server_gen.h>`；`user/wm/app.mk` 将 `APP_LDLIBS` 更新为 `-lwm_server -lwm -lgfx -lgui`。
- **`tools/wm-viewer/`**：`wm_viewer_core.c` 显式 `#include <wm/wm_proto_server_gen.h>`，并为无操作请求 `on_ack_configure` 与 `on_request_grab` 注册显式 no-op 回调（避免触发 `ops->on_<req> == NULL` 的 `WM_ERR_PROTOCOL`）；`tools/wm-viewer/Makefile` 增加 `wm_proto_common_gen.o`、`wm_proto_server_gen.o` 编译规则，并将 `wm_proto_wire_gen.h`、`wm_proto_server_gen.h` 加入相关 `.o` 依赖。
- **`hosttests/mk/wm.mk`**：将 `wm_proto_common_gen.o`、`wm_proto_client_gen.o` 加入 `WM_HOST_OBJS`，将 `wm_proto_server_gen.o` 加入 `LINK_GROUP_wm-suite` 与 `test_wm_tcp.elf`。
- **`mk/components/test-static.mk`**：在 `STATIC_AUDIT_ARG_archive-audit` 中纳入 `libwm_server.a` 与 `.libwm_server_objlist.stamp`。

## 4. 统一通道、分发器与错误码契约

### 4.1 统一通道上下文 `wm_proto_channel_ctx_t` 与帧版本语义
```c
typedef enum wm_proto_transport {
    WM_PROTO_TRANSPORT_UNIX = 0u,
    WM_PROTO_TRANSPORT_TCP  = 1u
} wm_proto_transport_t;

typedef struct wm_proto_channel_ctx {
    uint32_t transport;          /* wm_proto_transport_t */
    uint32_t negotiated_version; /* 0 before HELLO/WELCOME, else 1 or 2 */
    uint32_t negotiated_caps;    /* WM_CAP_* bitmask */
    uint32_t max_payload;        /* 4096 for UNIX v1, 65536 for TCP v2 */
    uint8_t  greeted;            /* 0 before handshake complete, 1 after */
} wm_proto_channel_ctx_t;
```
- **帧头 `hdr->version` 与协商版本 `chan->negotiated_version` 解耦**：
  - `wm_proto_try_decode_frame_ex()` 仅将 `hdr->version`（1 或 2）视为帧载荷上限选择器（1 → 4096 B，2 → 65536 B），再与 `chan->max_payload` 取较小值。
  - 这保持了既有三端的全部线缆行为：`libwm` 在 TCP v2 连接上对控制请求仍发 v1 帧头、仅对 `ATTACH_INLINE`/`PUT_PIXELS` 发 v2 帧头；`user/wm` 对所有事件发 v1 帧头；`tools/wm-viewer` 对事件发 `c->negotiated_version` 帧头。
  - IDL 的 `min_ver` 属性严格检查 `chan->negotiated_version`，不要求控制帧改变 `hdr->version`。
- **服务端接收管线统一**：`user/wm/wm_server.c` 移除 `c->rx_buf` 与 `c->v2_rx_buf` 的双套解包分支，统一依据 `c->chan.max_payload` 调用 `wm_proto_try_decode_frame_ex()`（UNIX 初始化 `transport=UNIX, max_payload=4096`，TCP 初始化 `transport=TCP, max_payload=65536`）。

### 4.2 服务端分发接口与错误码规则
```c
typedef struct wm_proto_dispatch_err {
    wm_err_t code;          /* WM_ERR_PROTOCOL or WM_ERR_INVALID_ARG */
    uint32_t object_id;     /* hdr->object_id */
    uint16_t req_type;      /* hdr->type */
    uint32_t detail;        /* offending length / field value / 0 */
    uint8_t  fatal_drop;    /* 1 if connection must be dropped */
} wm_proto_dispatch_err_t;

int wm_proto_dispatch_req(const wm_proto_channel_ctx_t *chan,
                          const wm_msg_hdr_t *hdr,
                          const uint8_t *payload,
                          int attached_fd,
                          const wm_proto_req_ops_t *ops,
                          void *user_ctx,
                          wm_proto_dispatch_err_t *out_err);
```
- **严格校验顺序**（进入任何 `ops->on_<req>` 之前完成）：
  1. **消息类型查表**：未知 `hdr->type` 或非请求方向 → `WM_ERR_PROTOCOL`。
  2. **握手阶段（`phase`）**：
     - `!chan->greeted` 且非 `phase=handshake` → `WM_ERR_PROTOCOL`，`fatal_drop = 1`。
     - `chan->greeted` 且为 `phase=handshake`（重复 `WM_REQ_HELLO`）→ `WM_ERR_PROTOCOL`，`fatal_drop = 1`。
  3. **通道与协商版本（`transport` / `min_ver`）**：违背 → `WM_ERR_PROTOCOL`。
  4. **能力位（`cap`）**：`(chan->negotiated_caps & meta->required_cap) != meta->required_cap` → `WM_ERR_PROTOCOL`。
  5. **辅助 FD 匹配（`fd`）**：`meta->expects_fd && attached_fd < 0` 或 `!meta->expects_fd && attached_fd >= 0` → `WM_ERR_PROTOCOL`。
  6. **对象作用域（`obj`）**：`root` 要求 `hdr->object_id == 0`，`surface` 要求 `hdr->object_id != 0`；违背 → `WM_ERR_PROTOCOL`。
  7. **解码与静态字段边界校验**：调用生成的 `wm_proto_decode_req_<name>()`，检查固定长度、变长尾溢出、所有 `zero` 保留字段、`cstr` NUL/非空/空约束、枚举与数值范围；任一失败 → `WM_ERR_INVALID_ARG`（其中未握手阶段的 `WM_REQ_HELLO` 解码失败额外置 `fatal_drop = 1`）。
  8. **回调分发**：`ops->on_<req> == NULL` → `WM_ERR_PROTOCOL`；否则调用对应强类型回调（变长消息传 `const wm_req_<name>_view_t *`，`fd=1` 消息额外传 `int attached_fd`）。

- **FD 所有权与防泄漏契约**：
  - `wm_proto_dispatch_req()` 保持纯逻辑、不调用 `close()`（便于宿主无真实 fd 单元测试）。
  - **所有权规则**：若 `wm_proto_dispatch_req()` 返回非 0（未进入业务回调），调用方必须关闭 `attached_fd >= 0`；一旦进入 `ops->on_attach_shm_fd(..., attached_fd)`，fd 所有权即移交给业务回调。
  - `user/wm/wm_server.c` 对 UNIX 连接解出的**每一帧**均调用 `pop_rx_fd_for_frame()` 取出随帧 fd 传入 `wm_proto_dispatch_req()`，确保非 `ATTACH_SHM_FD` 消息夹带意外 fd 时在步骤 5 统一拒绝并关闭，彻底杜绝 fd 泄漏。

- **与既有实现及测试的显式对齐清单**：
  按统一错误码策略（握手/通道/能力/FD/作用域/未知 opcode → `WM_ERR_PROTOCOL`；已知消息的长度/保留位/NUL/枚举/范围/尾长错误 → `WM_ERR_INVALID_ARG`），以下既有差异点将在对应垂直切片中同步对齐：
  - `WM_REQ_CREATE_LAYER_SURFACE`、`WM_REQ_ATTACH_SHM`（TCP 侧）、`WM_REQ_ATTACH_INLINE`、`WM_REQ_PUT_PIXELS` 在能力未协商或通道不允许时，由原先的 `WM_ERR_PERMISSION` 统一为 `WM_ERR_PROTOCOL`；此外 `CREATE_LAYER_SURFACE` 缺 `WM_CAP_LAYERS` 时在步骤 4 拦截，错误报告的 `object_id` 为 `hdr->object_id`（`0`）而非解码后的 `req.surface_id`。
  - 已知消息的长度错误（`CREATE_SURFACE`、`CREATE_LAYER_SURFACE`、`DESTROY_SURFACE`、`SET_TITLE`、`ATTACH_SHM`、`ATTACH_SHM_FD`、`ATTACH_INLINE`、`PUT_PIXELS`、`DAMAGE`、`COMMIT`、`ACK_CONFIGURE`、`REQUEST_GRAB`）统一返回 `WM_ERR_INVALID_ARG`（`HELLO` 在未握手时仍置 `fatal_drop = 1`）。
  - `WM_REQ_CREATE_SURFACE` 统一要求 `hdr->object_id == 0`（`libwm` 已始终发 0，收紧原先 `wm_server.c` 额外放行的 `hdr->object_id == req.surface_id`）。
  - `tools/wm-viewer/wm_viewer_core.c` 自动获得与 `wm_server.c` 一致的 `reserved == 0`、`cstr` NUL、`WM_REQ_DAMAGE count >= 1`、`object_id` 作用域校验，并显式注册 `on_ack_configure`/`on_request_grab` no-op 回调。

### 4.3 客户端分发接口 `wm_proto_dispatch_evt`
```c
int wm_proto_dispatch_evt(const wm_proto_channel_ctx_t *chan,
                          const wm_msg_hdr_t *hdr,
                          const uint8_t *payload,
                          const wm_proto_evt_ops_t *ops,
                          void *user_ctx);
```
- **前向兼容规则**：收到**未知事件 opcode**（且帧头合法）时返回 `0`（静默忽略，保持 `libwm/src/wm_client.c` 既有前向兼容语义）；收到**已知事件**但违反 `phase`、`obj`、长度或字段静态约束时返回 `-1`。
- `WM_EVT_ERROR` 声明为 `[obj=any, phase=any]`，确保握手失败时服务端发回的错误帧能正常派发到 `on_error`；`WM_EVT_WELCOME` 声明为 `[obj=root, phase=handshake]`，握手完成后若再次收到则拒绝。
- `libwm/src/wm_client.c` 与 `libwm/src/wm_surface.c` 维护同步的 `wm_proto_channel_ctx_t`，发送侧统一改用 `wm_proto_encode_req_*()`，接收侧统一改用 `wm_proto_dispatch_evt()`。

## 5. `scripts/gen_ipc.py` 编译器与 CI 门禁

- **CLI 接口**：
  - 生成：`python3 scripts/gen_ipc.py --input libwm/proto/wm.ipc --header-dir libwm/include/wm --client-src libwm/src --server-src libwm/server`
  - 校验：`python3 scripts/gen_ipc.py --check --input libwm/proto/wm.ipc --header-dir libwm/include/wm --client-src libwm/src --server-src libwm/server`
- **确定性保证**：输出不含时间戳或绝对路径，头部注释固定 `/* AUTO-GENERATED by scripts/gen_ipc.py from libwm/proto/wm.ipc — DO NOT EDIT */`，行尾统一 LF，声明与 switch 分支严格按 `.ipc` 顺序输出。
- **静态检查与门禁集成**：
  - `mk/components/test-static.mk` 新增 `check-wm-proto` 目标并作为 `test-wm-proto-idl` 纳入 `STATIC_AUDIT_TARGETS`；CI 每次运行自动执行 `--check`，并校验 `libwm.a` / `libwm.so` 不含 `wm_proto_dispatch_req`、`wm_proto_decode_req_*`、`wm_proto_encode_evt_*` 符号。

## 6. 验收矩阵

| 层次 | 验收范围与通过标准 |
|---|---|
| **生成器自测** | `scripts/gen_ipc.py` 单元测试（DSL 解析、隐式 padding 拒绝、非法 `tail`/超限长度拒绝、`--check` 一致性通过与篡改后失败）。 |
| **`hosttests` 协议鲁棒性** | `test_wm_suite` 新增表驱动 IDL 套件：遍历全部 28 条消息验证正常往返编码/解码、字节级 ABI 不变、截断包、超长尾包、尾长乘法溢出、非零 `reserved`、未终结/空/非空 `cstr`、`DAMAGE count=0`、空剪贴板 `byte_len=0`、越界枚举、`object_id` 违规、未握手/重复 `HELLO`、未知事件忽略、TCP 伪造 `ATTACH_SHM`/`ATTACH_SHM_FD`、未协商能力拦截与意外 `attached_fd` 零泄漏。 |
| **`test_wm_tcp`** | 验证重构后的 `user/wm` 与 `tools/wm-viewer` 共享 `wm_proto_dispatch_req()`，TCP v2 握手、RAW/LZ4 像素块、剪贴板、no-op `ACK_CONFIGURE`/`REQUEST_GRAB`、无分层能力降级与畸形帧拒绝全绿。 |
| **双架构构建与静态审计** | `x86_64-clang` 与 `aarch64-clang` 编译 `libwm.a`/`libwm.so`/`libwm_server.a`/`wm.elf` 与 `wm-viewer-headless`；`check-wm-proto`、`test-archive-audit`、`audit_libc_api.py`、`audit_user_pie.py` 与 `libwm.so` 无服务端符号审计全绿。 |
| **双架构 QEMU E2E** | `x86_64` 与 `aarch64` 运行 `wm_e2e_test.py`、`terminal_wm_e2e.py`（含独立壁纸、分层工作区、剪贴板与远程 `wm-viewer` 回归），确认零回归。 |
