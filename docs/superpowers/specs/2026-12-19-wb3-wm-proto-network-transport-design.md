# WB-3: `wm_proto` v2 网络透明传输、LZ4 脏矩形帧与宿主机 SDL2 Viewer 设计文档

- **日期**：2026-12-19
- **所属主线**：主线 B（垂直整合极简图形工作台）`WB-3`
- **基线提交**：`6d571b4`（`master`）
- **目标分支**：`feat/wb3-wm-proto-network-transport`

---

## 1. 背景与目标

OS01 已具备原生合成器 `user/wm`、零依赖客户端库 `libwm`、窗口化终端 `user/terminal`、窗口化监控器 `user/monitor`、Dropbear SSH 与 `thirdpart/lz4`（v1.10.0）。当前 `wm_proto` v1 仅支持本机 `AF_UNIX` + 共享内存（`memfd_create` / `SCM_RIGHTS` 或 `shm_open`），无法跨主机传输像素与输入事件；同时在无头（headless，未接 HDMI 显示器、未注册 `/dev/fb`）的 Raspberry Pi 5 / Dragon Q8B 上，无法在本机启动 `/bin/wm`。

**WB-3 目标**：
1. **`wm_proto` v2 网络透明协议扩展**：在完全兼容 v1 `AF_UNIX` 零拷贝共享内存路径的前提下，新增能力协商位 `WM_CAP_INLINE_PIXELS` 与 `WM_CAP_LZ4_PIXELS`、内联缓冲声明请求 `WM_REQ_ATTACH_INLINE` 与分块像素上传请求 `WM_REQ_PUT_PIXELS`（支持 LZ4 压缩与不可压缩数据的 RAW 回退）。
2. **`libwm` 传输层抽象与零代码应用迁移**：`wm_connect()` 统一解析 `unix://` / 本地路径（默认 `AF_UNIX`）与 `tcp://<ipv4|localhost>:<port>`（`AF_INET` `SOCK_STREAM`）；TCP 模式下自动禁用共享内存、改为私有匿名 `mmap` 双缓冲 + 按槽位追踪的脏矩形条带切分 + LZ4 压缩上传。现有所有读取 `WM_SOCKET` 的应用（`terminal`、`monitor`、`desktop`、`wm_demo`、`wm_gui_app` 及所有 `libgui` 应用）**零代码修改**即可通过 `WM_SOCKET=tcp://127.0.0.1:5910` 远程运行，且在无 `/dev/fb` 的无头板卡上完整走通。
3. **`user/wm` 双传输服务端支持**：在保持默认仅监听 `/tmp/wm.sock`（安全基线不变）的基础上，新增可选 `--listen-tcp <ip>:<port>` 监听，统一接入 `kqueue` 事件循环，支持同一合成器同时服务本地 SHM 客户端与远程 TCP/LZ4 客户端。
4. **Dropbear SSH 端口转发开启**：在 `config/dropbear/localoptions.h` 中开启 `DROPBEAR_SVR_LOCALTCPFWD` 与 `DROPBEAR_SVR_REMOTETCPFWD`，使主力机可通过 `ssh -R 5910:127.0.0.1:5910 root@<board>` 零额外配置建立加密隧道。
5. **主力机原生 SDL2 Viewer（`tools/wm-viewer/`）**：采用「纯 C11 可移植协议核心 `wm_viewer_core` + 薄层 SDL2 窗口前端 `wm_viewer_sdl`」分层架构，在主力机充当 `wm_proto` v2 TCP 显示服务端（一窗口一原生 SDL2 窗口，支持脏矩形增量上传、键鼠/滚轮/缩放/关闭/剪贴板同步，以及无 SDL2 环境的 headless 自动化测试构建）。
6. **自动化回归与双架构验证**：新增 `test_wm_proto` v2 编解码/边界用例与 `test_wm_tcp` 真实 `AF_INET` loopback 端到端集成测试（同时覆盖 `libwm <-> user/wm` 与 `libwm <-> wm_viewer_core`），保持原有 `AF_UNIX` 套件零退化，并验证 `x86_64-clang` / `aarch64-clang` 双架构编译。

### 非目标（明确不做）
- 不在 `wm_proto` 内自建 TLS/加密鉴权层——传输加密与访问控制统一交由 Dropbear SSH 隧道（`ssh -R` / `ssh -L`）或受信任局域网承担。
- 不引入有损视频编码（H.264/VP9）或音频转发——仅支持无损 `WM_FORMAT_XRGB8888` + LZ4/RAW 脏矩形增量帧。
- 不在 `libwm` 中引入 DNS 解析或 IPv6（`AF_INET6`）——`tcp://` 仅接受 IPv4 点分十进制与 `localhost`（解析为 `127.0.0.1`），避免引入阻塞式域名解析依赖。
- 不在本阶段为 `user/wm` 新增 `--headless` 虚拟后端——无头 RPi 5 / Dragon Q8B 直接通过 `libwm` → SSH 隧道 → 主力机 `tools/wm-viewer` 即可无 `/dev/fb` 运行。

---

## 2. `wm_proto` v2 线协议设计（`libwm/include/wm/wm_proto.h`）

### 2.1 版本与向后兼容策略

| 常量 / 字段 | 取值 | 说明 |
|-------------|------|------|
| `WM_PROTO_VERSION` | `1u`（不变） | 保持 v1 常量与既有 `_Static_assert` / 调用方完全兼容 |
| `WM_PROTO_VERSION_V2` | `2u` | v2 扩展帧头版本，允许单帧负载上限放宽至 `WM_V2_MAX_PAYLOAD_BYTES` |
| `WM_MAX_PAYLOAD_BYTES` | `4096u`（不变） | v1 帧最大负载（控制消息与剪贴板仍严格落在此范围内） |
| `WM_V2_MAX_PAYLOAD_BYTES` | `65536u`（64 KiB） | v2 帧最大负载（仅用于 `WM_REQ_PUT_PIXELS` 等 v2 扩展帧） |
| `WM_PIXEL_TILE_MAX_RAW` | `61440u`（60 KiB） | 单个像素条带未压缩字节上限；满足 `sizeof(wm_req_put_pixels_t) + 61440 = 61476 <= 65536` |

**握手与版本协商**：
- 客户端发送 `WM_REQ_HELLO` 时帧头 `hdr.version = 1`；在 `AF_UNIX` 上发送 `client_version = WM_PROTO_VERSION`（`1u`）与 `capabilities = WM_CAP_SHM_FD | WM_CAP_CLIPBOARD`（**严格维持 v1 SHM-only 零退化路径**，不在 `AF_UNIX` 声明 `WM_CAP_INLINE_PIXELS`）；在 `TCP` 上发送 `client_version = WM_PROTO_VERSION_V2`（`2u`）与 `capabilities = WM_CAP_CLIPBOARD | WM_CAP_INLINE_PIXELS | WM_CAP_LZ4_PIXELS`（显式不含 `WM_CAP_SHM_FD`）。
- 服务端在 `WM_EVT_WELCOME`（`hdr.version = 1`）中：
  - `user/wm` 的 `AF_UNIX` 连接：`server_version = 1`、`capabilities = WM_CAP_SHM_FD | WM_CAP_CLIPBOARD`，继续使用 8 KiB 内联 `rx_buf`，零额外内存与逻辑变化；
  - `user/wm` 的 `TCP` 连接与 `tools/wm-viewer`：`server_version = 2`、`capabilities = (client_caps & (WM_CAP_CLIPBOARD | WM_CAP_INLINE_PIXELS | WM_CAP_LZ4_PIXELS))`，服务端按需分配 `WM_V2_RX_BUF_CAP`（72 KiB）堆缓冲。
- `wm_client.c`（`WM_EVT_WELCOME` 校验）与 `wm_server.c`（`WM_REQ_HELLO` 校验）均将 `version` 校验更新为接受 `{WM_PROTO_VERSION, WM_PROTO_VERSION_V2}`（其中 `AF_UNIX` 连接若收到 `version == 2` 或超过 4096 字节负载仍按 `WM_ERR_PROTOCOL` 拒绝）。

### 2.2 新增消息类型与线格式

所有结构体均为小端（x86_64 与 aarch64 均为 little-endian），无隐式填充空洞，并附 `_Static_assert` 锁定 ABI 大小。

```c
/* 新增能力位（HELLO / WELCOME） */
#define WM_CAP_INLINE_PIXELS (1u << 2)
#define WM_CAP_LZ4_PIXELS    (1u << 3)

/* 新增消息类型（Client -> Server） */
WM_REQ_ATTACH_INLINE = 0x000Eu,
WM_REQ_PUT_PIXELS    = 0x000Fu,

/* 像素条带编码格式 */
typedef enum wm_pixel_encoding {
    WM_PIXEL_ENC_RAW = 0u,  /* 紧凑行主序 XRGB8888，payload_bytes == raw_bytes */
    WM_PIXEL_ENC_LZ4 = 1u   /* LZ4_compress_default 原始块压缩，解压后恰好 raw_bytes 字节 */
} wm_pixel_encoding_t;

typedef struct wm_req_attach_inline {
    uint32_t buffer_id;   /* 0..1 */
    uint32_t buffer_gen;  /* 非零单调递增代数 */
    uint32_t width;       /* 1..WM_MAX_SURFACE_DIM */
    uint32_t height;      /* 1..WM_MAX_SURFACE_DIM */
    uint32_t stride;      /* bytes per row，必须 >= width*4 且 4 字节对齐 */
    uint32_t format;      /* 必须为 WM_FORMAT_XRGB8888 */
    uint32_t byte_size;   /* 必须 >= stride * height 且 <= WM_MAX_SHM_BYTES */
} wm_req_attach_inline_t; /* sizeof == 28 */

typedef struct wm_req_put_pixels {
    uint32_t buffer_id;     /* 目标槽位 0..1 */
    uint32_t buffer_gen;    /* 必须匹配该槽位已 attach 的 buffer_gen */
    uint32_t x;             /* 目标矩形左上角 x（surface 局部坐标） */
    uint32_t y;             /* 目标矩形左上角 y（surface 局部坐标） */
    uint32_t w;             /* 矩形宽（>0，且 x + w <= slot.width） */
    uint32_t h;             /* 矩形高（>0，且 y + h <= slot.height） */
    uint32_t encoding;      /* WM_PIXEL_ENC_RAW 或 WM_PIXEL_ENC_LZ4 */
    uint32_t raw_bytes;     /* 必须严格等于 (uint64_t)w * h * 4 且 <= WM_PIXEL_TILE_MAX_RAW */
    uint32_t payload_bytes; /* 紧随结构体后的线负载字节数 */
    /* 紧随 payload_bytes 字节的像素数据（RAW 或 LZ4 压缩块） */
} wm_req_put_pixels_t;      /* sizeof == 36 */
```

### 2.3 条带切分、双缓冲脏矩形同步与安全不变量

1. **条带切分不变量**：
   - `WM_MAX_SURFACE_DIM = 8192u`，单行最大字节数 `8192 * 4 = 32768 <= WM_PIXEL_TILE_MAX_RAW (61440)`，因此任何合法宽度的矩形都至少能按 1 行切分，绝不会出现单行超限。
   - 给定裁剪后的脏矩形 `(x, y, w, h)`，每次取 `band_h = min(h_rem, WM_PIXEL_TILE_MAX_RAW / (w * 4))`，将 `band_h` 行打包为紧凑缓冲 `raw_buf`（`raw_bytes = w * band_h * 4`）。
   - 若协商了 `WM_CAP_LZ4_PIXELS`，调用 `wm_proto_lz4_compress(raw_buf, raw_bytes, cmp_buf, raw_bytes - 1)`：
     - 返回值 `n > 0`（严格小于 `raw_bytes`）：以 `WM_PIXEL_ENC_LZ4` 发送 `n` 字节；
     - 返回 `<= 0`（不可压缩或压缩后不更小）：自动回退为 `WM_PIXEL_ENC_RAW` 发送 `raw_bytes` 字节。
   - 因而单帧负载上限严格满足 `36 + 61440 = 61476 <= WM_V2_MAX_PAYLOAD_BYTES (65536)`，杜绝任何情况下的帧超限。
2. **双缓冲每槽位脏矩形同步（防止 slot 0 / slot 1 脱节）**：
   - `libwm` 的 `wm_surface_commit()` 在 slot 0 与 slot 1 间交替提交（`next_acquire_slot = (buf->buffer_id + 1u) % WM_BUFFER_SLOTS`）。若帧 1 只画 `R1` 到 slot 0、帧 2 只画 `R2` 到 slot 1，服务端侧 slot 1 从未收到过 `R1`，仅上传 `R2` 会导致 `R1` 区域显示陈旧像素。
   - **解法**：在 `wm_shm_slot_t` 内为**每个槽位独立维护** `wm_rect_t pending_damage[WM_MAX_DAMAGE_RECTS]`、`uint32_t pending_damage_count` 与 `bool full_damage_pending`：
     - 槽位创建或 `wm_surface_resize()` 后，两槽位均置 `full_damage_pending = true`；
     - 每次应用调用 `wm_surface_damage(surface, rects, count)` 时，将裁剪后的 `rects` **同时追加到 slot 0 和 slot 1** 的 `pending_damage[]`（任一槽位超 `WM_MAX_DAMAGE_RECTS` 时该槽位退化为 `full_damage_pending = true`）；
     - 每次 `wm_surface_commit(surface, buf)` 仅上传当前提交槽位 `slot = &surface->slots[buf->buffer_id]` 的脏矩形（若 `full_damage_pending` 或 `pending_damage_count == 0` 则上传整帧），发送完成后**仅清空当前槽位**的 `pending_damage_count` / `full_damage_pending`，保留另一槽位的累积脏区，从而保证另一槽位下次提交时自动补齐 `R1 ∪ R2`，零陈旧像素残留。
3. **解码端严格校验**：
   - 新增 `wm_proto_encode_frame_ex(dst, dst_cap, version, type, object_id, payload, payload_len, out_len)` 与 `wm_proto_try_decode_frame_ex(src, src_len, max_payload, out_hdr, out_payload, out_consumed)`：
     - 既有 `wm_proto_encode_frame()` / `wm_proto_try_decode_frame()` 语义不变（仅接受 `version == 1`、`length <= 4096`）；
     - `_ex` 版本接受 `version == 1`（要求 `length <= WM_MAX_PAYLOAD_BYTES`）或 `version == 2`（要求 `length <= max_payload && max_payload <= WM_V2_MAX_PAYLOAD_BYTES`）。
   - 服务端处理 `WM_REQ_PUT_PIXELS` 时依次校验：
     1. 帧头 `length >= sizeof(wm_req_put_pixels_t)` 且 `length - sizeof(wm_req_put_pixels_t) == req.payload_bytes`（减法防溢出）；
     2. `req.buffer_id < 2`、槽位存在且为 inline 模式、`slot.buffer_gen == req.buffer_gen`；
     3. `req.width > 0 && req.height > 0`、`req.x <= slot.width && req.width <= slot.width - req.x`、`req.y <= slot.height && req.height <= slot.height - req.y`；
     4. `(uint64_t)req.width * req.height * 4 == req.raw_bytes` 且 `req.raw_bytes <= WM_PIXEL_TILE_MAX_RAW`；
     5. 若 `WM_PIXEL_ENC_RAW`：`payload_bytes == raw_bytes`；若 `WM_PIXEL_ENC_LZ4`：`payload_bytes > 0` 且 `wm_proto_lz4_decompress()` 返回值**严格等于** `(int)raw_bytes`（否则返回 `WM_ERR_PROTOCOL` 且不写入目标缓冲）。
4. **双缓冲流控**：
   - `wm_surface_commit()` 发完条带 `WM_REQ_PUT_PIXELS` 后发送 `WM_REQ_COMMIT` 并置 `slot->busy = true`；服务端呈现后回发 `WM_EVT_BUFFER_RELEASE`，天然将 TCP/SSH 在途帧数限制在 2 帧以内。

---

## 3. `libwm` 传输层与内置 LZ4 编解码设计

### 3.1 端点解析（`wm_transport_kind_t`）

在 `libwm/internal/wm_internal.h` 新增传输类型：
```c
typedef enum wm_transport_kind {
    WM_TRANSPORT_UNIX = 0,
    WM_TRANSPORT_TCP  = 1
} wm_transport_kind_t;
```

`wm_connect(const char *endpoint, const wm_callbacks_t *callbacks, void *user_data)` 解析规则：
- `endpoint == NULL || endpoint[0] == '\0'` → `WM_TRANSPORT_UNIX`，路径 `WM_DEFAULT_SOCKET_PATH`（`"/tmp/wm.sock"`）。
- 以 `"unix://"` 开头 → `WM_TRANSPORT_UNIX`，路径为 `endpoint + 7`（非空）。
- 以 `"tcp://"` 开头 → `WM_TRANSPORT_TCP`，解析 `<host>:<port>`：
  - `<host>` 支持 `"localhost"`（映射 `127.0.0.1`）或标准 IPv4 点分十进制（经 `inet_pton(AF_INET, ...)` 校验）；
  - `<port>` 严格十进制整数 `1..65535`；非法格式直接返回 `NULL` 且 `errno = EINVAL`。
  - 创建 `socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0)`，若平台定义 `TCP_NODELAY` 则开启 `setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one))`，`connect()` 完成后经 `fcntl(F_SETFL, O_NONBLOCK)` 切换为非阻塞（OS01 内核 AF_INET 暂未实现非阻塞 connect 完成通知），后续握手与收发均走非阻塞 + `poll(WM_HANDSHAKE_TIMEOUT_MS)`。
- 其他任意非空字符串（如 `"/tmp/custom.sock"`）→ `WM_TRANSPORT_UNIX`，保持 100% 既有语义。

### 3.2 内置零冲突 LZ4 封装（`libwm/src/wm_lz4.c`）

`libwm` 同时产出 `libwm.a` 与 `libwm.so`（`-z defs` 仅链 `libc.so`）。针对 `thirdpart/lz4/lib/lz4.c` 中有 6 个未带 `LZ4LIB_API` 标注的内部函数（`LZ4_compress_destSize_extState`、`LZ4_compress_fast_extState_fastReset`、`LZ4_compress_forceExtDict`、`LZ4_decompress_safe_forceExtDict`、`LZ4_decompress_safe_partial_forceExtDict`、`LZ4_loadDict_internal`）以及 `-Wunused-function` 告警，采用以下隔离方案：
- 新增 `libwm/src/wm_lz4.c`，在 `#include "../../../thirdpart/lz4/lib/lz4.c"` 之前：
  ```c
  #define LZ4_STATIC_LINKING_ONLY_DISABLE_MEMORY_ALLOCATION 1
  #define LZ4LIB_VISIBILITY static
  /* 重命名未标注 LZ4LIB_API 的 6 个内部函数，配合 -fvisibility=hidden 杜绝任何 LZ4_* 全局符号泄漏 */
  #define LZ4_compress_destSize_extState            wm_lz4_priv_compress_destSize_extState
  #define LZ4_compress_fast_extState_fastReset      wm_lz4_priv_compress_fast_extState_fastReset
  #define LZ4_compress_forceExtDict                 wm_lz4_priv_compress_forceExtDict
  #define LZ4_decompress_safe_forceExtDict          wm_lz4_priv_decompress_safe_forceExtDict
  #define LZ4_decompress_safe_partial_forceExtDict  wm_lz4_priv_decompress_safe_partial_forceExtDict
  #define LZ4_loadDict_internal                     wm_lz4_priv_loadDict_internal
  ```
- 对外提供两个稳定封装函数（声明在 `wm_proto.h`，供 `libwm`、`user/wm` 与 `tools/wm-viewer` 共享）：
  - `int wm_proto_lz4_compress(const uint8_t *src, size_t src_len, uint8_t *dst, size_t dst_cap);`
  - `int wm_proto_lz4_decompress(const uint8_t *src, size_t src_len, uint8_t *dst, size_t dst_cap);`
  （`wm_lz4.c` 仅对这两个导出函数标注 `__attribute__((visibility("default")))`，其余全为 `static` 或 `hidden`，且 `libwm/Makefile` 对 `wm_lz4.o` / `wm_lz4.pic.o` 单独加 `-fvisibility=hidden -Wno-unused-function`，并由 `llvm-nm --defined-only -g` 审计确认 `libwm.a` / `libwm.so` 导出 **0 个** `LZ4_*` 符号且编译 **0 告警**。）

### 3.3 动态 TX 缓冲与大帧流式刷新

- 本地 `AF_UNIX` 连接维持原有 16 KiB 内联 `tx_buf`，零额外堆开销。
- TCP/v2 连接在 `wm_connect()` 成功握手后按需分配 128 KiB 堆发送缓冲（`tx_dyn_buf` / `tx_cap`，在 `wm_disconnect()` 中 `free`），并提供内部 `wm_client_send_msg_v2()`（带 `poll(POLLOUT, WM_HANDSHAKE_TIMEOUT_MS)` 有界阻塞刷新），保证一次完整 `wm_surface_commit()` 连续发送多条 60 KiB 像素条带时既不会因缓冲满误返 `EAGAIN`，也不会发出截断帧。

---

## 4. `user/wm` 双传输服务端设计

### 4.1 监听与 `kqueue` 集成

- `wm_server_t` 新增 `int tcp_listen_fd`（在 `wm_server_init()` 中初始化为 `-1`，在 `wm_server_shutdown()` 中关闭并重置为 `-1`）与 `char tcp_bind_addr[64]`。
- 新增 `int wm_server_listen_tcp(wm_server_t *srv, const char *host_port)`：
  - 解析 `<ipv4|localhost>:<port>`（支持 `0.0.0.0:<port>` 与 `127.0.0.1:<port>`，端口 `0` 允许内核分配临时端口便于测试，通过 `getsockname()` 回填实际端口）；
  - `socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, IPPROTO_TCP)` + `SO_REUSEADDR` + `bind` + `listen(fd, 16)`；
  - `wm_main.c` 新增 `--listen-tcp <ip>:<port>` 参数；若指定则将 `tcp_listen_fd` 以 `WM_UDATA_TCP_LISTEN` 注册进同一 `kqueue`，与 `WM_UDATA_LISTEN` 并行 `accept`。默认不开启 TCP 监听，保持原有本地安全基线。
- `wm_client_conn_t` 新增：
  - `bool is_tcp;`
  - `uint8_t *v2_rx_buf; size_t v2_rx_cap;`（仅 TCP 客户端按需分配 72 KiB 堆缓冲，**在 `wm_server_drop_client()` 执行 `memset(c, 0, sizeof(*c))` 之前 `free(c->v2_rx_buf)`**；本地 `AF_UNIX` 客户端保持 8 KiB 内联 `rx_buf`）；
  - `uint64_t inline_bytes_total;`（单客户端所有 inline 槽位像素缓冲总字节数，硬上限 `WM_MAX_SHM_BYTES` = 64 MiB，每次槽位 `munmap` 时精确扣减）。

### 4.2 服务端协议处理与资源隔离

- `accept` TCP 连接时：跳过 `SO_PEERCRED`（`peer_pid = 0`），开启 `TCP_NODELAY`（若定义），读路径直接使用 `recv(..., MSG_DONTWAIT)`（不走带 `MSG_CMSG_CLOEXEC` / `SCM_RIGHTS` 的 `recvmsg`）。
- TCP 客户端若非法发送 `WM_REQ_ATTACH_SHM` 或 `WM_REQ_ATTACH_SHM_FD`，一律回复 `WM_ERR_PERMISSION` 并拒绝。
- `WM_REQ_ATTACH_INLINE`：
  - 校验 `c->is_tcp`（或 `c->capabilities & WM_CAP_INLINE_PIXELS`）、`buffer_id < 2`、`buffer_gen != 0`、`flags == 0`、`wm_proto_validate_surface_dims()`、以及 `client->inline_bytes_total - replaced_bytes + new_bytes <= WM_MAX_SHM_BYTES`。
  - 使用匿名 `mmap(NULL, byte_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0)` 分配像素槽位（标记 `slot->is_inline = true`，复用现有 `wm_shm_slot_t` 与 `wm_render.c` 合成管线——**`wm_render.c` 零修改即可直接渲染 TCP 窗口**）。
  - **resize 两阶段槽位提升说明**：`libwm` 在 `wm_surface_resize()` 时为新尺寸的 slot 0 / slot 1 分配各自独立的 `buffer_gen` 并写入 `pending_slots[0..1]`。服务端处理 `WM_REQ_PUT_PIXELS` 时按 `buffer_id` 优先匹配 `pending_slots[id]`（若 `mapped && buffer_gen == req.buffer_gen`），否则匹配 `slots[id]`；`WM_REQ_COMMIT` 命中 `pending_slots[id]` 时，按既有逻辑提升该槽位至 `slots[id]`，若另一 `pending_slots[other]` 存在同尺寸新槽位（`pending_slots[other].mapped && pending_slots[other].width == new_w && pending_slots[other].height == new_h`），同时一并提升至 `slots[other]`，避免双缓冲第二槽位在 resize 后滞留在 `pending_slots`。
- `WM_REQ_PUT_PIXELS`：
  - 解码条带到 60 KiB 临时缓冲（LZ4 走 `wm_proto_lz4_decompress()`），逐行 `memcpy` 到匹配槽位的 `(x, y, width, height)` 区域，并追加至窗口 `pending_damage[]`，后续 `WM_REQ_COMMIT` 复用既有合成与 `WM_EVT_BUFFER_RELEASE` 路径。

---

## 5. Dropbear SSH 端口转发（`config/dropbear/localoptions.h`）

经核查 `config/dropbear/dropbear-sources.mk` 已包含 `svr-tcpfwd.c`、`tcp-accept.c`、`netio.c`、`listener.c`、`svr-forward.c` 与 `fake-rfc2553.c`，且 OS01 `libc` 已实现 `getaddrinfo`/`freeaddrinfo`/`gai_strerror`（`config/dropbear/config.h:66-69` 已启用）。本次仅需在 `config/dropbear/localoptions.h` 中开启：

```c
#define DROPBEAR_SVR_LOCALTCPFWD 1
#define DROPBEAR_SVR_REMOTETCPFWD 1
```

效果：
- 用户在主力机执行 `ssh -R 5910:127.0.0.1:5910 root@<rpi5-ip>` 后，RPi 5 本地 `127.0.0.1:5910` 经加密 SSH 通道直通主力机 `tools/wm-viewer` 的监听端口。
- 保持 `DROPBEAR_SVR_PUBKEY_AUTH 1`、`DROPBEAR_SVR_PASSWORD_AUTH 0` 不变，默认只绑定远端转发至回环地址 `127.0.0.1`。

---

## 6. 主力机原生 SDL2 Viewer（`tools/wm-viewer/`）

### 6.1 分层架构

```
tools/wm-viewer/
├── Makefile              # 原生宿主构建：自动检测 pkg-config sdl2；支持 WM_VIEWER_HEADLESS=1
├── wm_viewer_core.h      # 纯 C11 便携协议服务端核心接口（零 SDL2 依赖）
├── wm_viewer_core.c      # TCP 监听、多客户端/多窗口、LZ4/RAW 解码、configure/clipboard/事件编码
├── wm_viewer_keymap.h    # SDL_Scancode -> OS01 PS/2 Set 1 physical_key + 修饰键映射表
├── wm_viewer_sdl.c       # SDL2 窗口后端（每 surface 一原生窗口、SDL_UpdateTexture 脏矩形更新、输入/剪贴板桥接）
└── wm_viewer_main.c      # CLI 入口（--listen <ip:port>、--headless、--dump-ppm <dir>、--max-frames <n>）
```

### 6.2 `wm_viewer_core` 核心行为

- 直接复用 `libwm/include/wm/wm_proto.h`、`libwm/src/wm_proto.c`、`libwm/src/wm_lz4.c`（与 OS01 目标端 100% 共享同一套线协议与 LZ4 编解码）。
- 通过后端回调表 `wm_viewer_backend_t` 与前端解耦：
  - `on_window_create(win)` / `on_window_destroy(win)` / `on_window_title(win, title)`
  - `on_window_present(win, pixels, w, h, stride, dirty_rects, dirty_count)`
  - `on_clipboard_update(utf8, len)`
- 收到 `WM_REQ_CREATE_SURFACE` 时自动回复初始 `WM_EVT_CONFIGURE(serial, w, h, WM_STATE_ACTIVATED)`，确保 `libgui` / `terminal` / `monitor` 立即进入可绘制状态。
- 前端事件注入接口：`wm_viewer_send_key()`、`wm_viewer_send_pointer()`、`wm_viewer_send_configure()`、`wm_viewer_send_focus()`、`wm_viewer_send_close()`、`wm_viewer_set_clipboard()`。
- 收到 `WM_REQ_COMMIT` 后先调用 `on_window_present`，再立即回发 `WM_EVT_BUFFER_RELEASE`，维持 2 帧在途流控。

### 6.3 `wm_viewer_sdl` 键盘与像素映射

- **像素格式**：OS01 `WM_FORMAT_XRGB8888`（小端内存中 `B, G, R, X`）精确对应 `SDL_PIXELFORMAT_XRGB8888`，零格式转换，直接 `SDL_UpdateTexture(tex, &sdl_rect, pixels + y*w + x, stride)`。
- **键盘映射与防重发**：
  - `wm_viewer_keymap.h` 将全部字母、数字、标点、功能键、方向键（`0x100 | sc`）与修饰键（`LSHIFT=1<<0` .. `CAPS=1<<6`）精确映射为 OS01 PS/2 Set 1 `physical_key`（满足 `terminal_key.c` 通过 `gui_ps2_scancode_to_ascii(physical_key, 0, 0)` 解析 `Ctrl+<key>` 与 `Ctrl+Shift+C/V` 的契约）。
  - 防双重字符投递：`SDL_KEYDOWN` 在非纯文本输入键（控制键、方向键、回车、退格、Tab、Escape 或按下 `Ctrl`/`Alt`/`Super` 修饰键时）直接发送 `wm_evt_key_t`（`Ctrl`/`Alt` 组合键置 `codepoint = 0`）；普通可打印字符由 `SDL_KEYDOWN` 记录当前 `physical_key` 并由紧随的 `SDL_TEXTINPUT`（或无 `SDL_TEXTINPUT` 时按 ASCII 映射）一次性携带 `codepoint` 发送，杜绝字符重复输入。
- **窗口关闭**：点击任一 SDL2 窗口关闭按钮发送 `WM_EVT_CLOSE`；客户端断开后自动销毁对应 SDL2 窗口。

---

## 7. 测试与验证计划

1. **协议与编解码单测（`hosttests/cases/test_wm_proto.c`）**：
   - `wm_proto_encode_frame_ex` / `wm_proto_try_decode_frame_ex` v1/v2 边界与 64 KiB 负载上限校验；
   - `WM_REQ_ATTACH_INLINE` / `WM_REQ_PUT_PIXELS` ABI 尺寸、RAW 与 LZ4 往返、不可压缩数据自动回退 RAW、损坏 LZ4 负载拒绝、越界 `(x, y, w, h)` 拒绝、`raw_bytes` 算术溢出拒绝。
2. **真实 TCP 端到端宿主集成测试（`hosttests/cases/test_wm_tcp.c`，新场景 `gui.wm.tcp_transport`）**：
   - **子套件 A（`libwm` ↔ `user/wm` `wm_server`）**：在 `127.0.0.1:0` 启动 `wm_server_listen_tcp()`，通过 `wm_connect("tcp://127.0.0.1:<port>")` 连接两个客户端，验证：
     - `WM_CAP_INLINE_PIXELS | WM_CAP_LZ4_PIXELS` 协商成功且无 `WM_CAP_SHM_FD`；
     - 拒绝 TCP 客户端伪造 `WM_REQ_ATTACH_SHM`（返回 `WM_ERR_PERMISSION`）；
     - 整帧、连续交替槽位局部脏矩形（验证 slot 0 `R1` + slot 1 `R2` 无脱节陈旧像素）、高压缩率走 LZ4 与随机噪声回退 RAW 逐像素一致；
     - 跨窗口 resize（含两槽位同时从 `pending_slots` 提升）、键盘/鼠标/滚轮/关闭事件往返、跨窗口剪贴板同步、`WM_EVT_BUFFER_RELEASE` 2 帧流控、异常断连资源与 `v2_rx_buf` 完全回收；
     - 同一 `wm_server` 同时挂载本地 `AF_UNIX` 客户端与 TCP 客户端互不干扰。
   - **子套件 B（`libwm` ↔ `tools/wm-viewer` `wm_viewer_core`）**：启动 `wm_viewer_core` TCP 监听，由 `libwm` 通过 `tcp://127.0.0.1:<port>` 连接并渲染多脏矩形、缩放、键鼠、剪贴板与关闭流程，逐像素校验 `wm_viewer_core` 解码输出。
3. **既有回归零退化**：
   - `test_wm_proto`、`test_wm_client`、`test_wm_compositor`、`test_terminal_wm`、`test_gui_windowed`、`test_monitor_wm_format` 全绿；
   - `check-test-catalog`（含 `config/test-scenarios.json` 新场景）与 `scripts/audit_libc_api.py --audit` 全绿。
4. **双架构目标构建、符号审计与 Dropbear 转发验证**：
   - `x86_64-clang` 与 `aarch64-clang` 构建 `libwm`（`.a` + `.so`）、`user/wm`、`user/terminal`、`user/monitor` 与 `dropbear`（如 `thirdpart/dropbear` 已初始化），确认零告警、零未定义符号、`libwm.so` 无新增 `DT_NEEDED`，且 `llvm-nm --defined-only -g` 确认 `libwm.a` / `libwm.so` 均 **0 个** `LZ4_*` 导出符号。
   - `tools/wm-viewer` 在宿主机构建验证（有 SDL2 时编译完整 SDL2 二进制，无 SDL2 时编译 `WM_VIEWER_HEADLESS=1` 二进制并运行 headless 冒烟）。
   - 若 QEMU 镜像可构建（未受外部 `sqlite3` 上游校验阻断），补充在 QEMU 下验证 `WM_SOCKET=tcp://127.0.0.1:5910` 窗口化终端与监控器远程渲染。

---

## 8. 风险与缓解

| 风险 | 缓解措施 |
|------|----------|
| `libwm.so` / `libwm.a` 内嵌 `lz4.c` 泄漏符号或产生告警 | `LZ4LIB_VISIBILITY static` + 宏重命名 6 个未标注内部函数 + `-fvisibility=hidden -Wno-unused-function`，并用 `llvm-nm --defined-only -g` 自动化审计零 `LZ4_*` 导出 |
| 双缓冲交替槽位局部脏矩形导致画面残影 | 每槽位独立维护 `pending_damage[]` 与 `full_damage_pending`，`wm_surface_damage()` 双槽同步记录、`commit()` 仅清当前槽位 |
| 远端恶意构造超大 `WM_REQ_PUT_PIXELS` 或非法 LZ4 流 | 硬限 `WM_V2_MAX_PAYLOAD_BYTES=65536`、`WM_PIXEL_TILE_MAX_RAW=61440`、单客户端 `inline_bytes_total <= 64 MiB`，减法溢出检查与 `LZ4_decompress_safe` 精确长度比对 |
| TCP 大帧发送遇 `EAGAIN` 半包导致协议帧断裂 | TCP/v2 使用 128 KiB 堆 TX 缓冲 + 完整帧原子入队 + `poll(POLLOUT)` 有界刷新，确保永不发出截断帧 |
| Dropbear 开启 `TCPFWD` 引发编译或运行期 `getaddrinfo` 细节问题 | `svr-tcpfwd.c`/`tcp-accept.c` 与 `libc` `getaddrinfo` 已就绪；实编 `dropbear` 目标并检查 `AI_PASSIVE`/纯数字端口行为 |
| 本地 `AF_UNIX` 性能或兼容性退化 | `AF_UNIX` 严格维持 v1 SHM-only 路径，零 LZ4 调用、零额外堆缓冲，全套既有 `test_wm_*` 回归守门 |
