# WB-2：原生开发者工作台闭环设计规范（Rev 2）

> **基准**：`master` (`97057e3`, 2026-12-19)　**路线图项**：主线 B `WB-2`　**目标架构**：`x86_64-clang` & `aarch64-clang`

## 1. 背景与目标

OS01 已完成 `WB-1`（BSD `kqueue`/`kevent` 事件驱动合成器 `user/wm`）、真彩窗口化终端 `user/terminal --windowed`、编辑器 `/bin/dte`、编译器 `/bin/tcc` 与双架构显示驱动（x86_64 BGA / aarch64 Bochs Display PCIe + RPi5 VideoCore mailbox）。

`WB-2` 的目标是将这些独立组件串成**低延迟、零旁路、双架构一致的极简开发者工作台闭环**，包含三个子目标：

1. **跨窗口文本剪贴板 IPC**：在 `wm_proto` v1（通过能力位向后兼容扩展）、`libwm`、`user/wm` 与 `user/terminal` 之间建立合成器托管的 UTF-8 文本剪贴板通道，支持鼠标划选复制、`Ctrl+Shift+C` / `Ctrl+Shift+V`、以及终端 OSC 52 写入。
2. **`user/monitor` 窗口化面板与 `/proc/stat` 采集上限突破**：
   - 将 `user/monitor` 的 `/proc/stat` 解析上限从 `8` 核 / `1024` 字节扩展至 `64` 核 / `8320` 字节（与内核 `kernel/include/fs/procfs_fmt.h` 的 `PROCFS_STAT_HDR_CAP + N * PROCFS_STAT_LINE_CAP` 精确对齐），并对读缓冲、`monitor_sample`、`monitor_model` 改用堆分配消除大栈帧风险。
   - 为 `user/monitor` 新增 `--windowed` 模式，基于 `libgui`（`GUI_MODE_WINDOWED` + `GUI_INPUT_WINDOWED`）采用固定控件树原地刷新渲染实时系统观测面板，保持现有 CLI/TTY 模式零回归、零 `/dev/fb`/`/dev/gfx0` 旁路。
3. **解禁 aarch64 `wm` 与 `terminal-wm` E2E 套件**：将 `qemutests/wm_e2e_test.py` 与 `qemutests/terminal_wm_e2e.py` 参数化支持 `--arch aarch64`（`bochs-display` + `usb-kbd`/`usb-mouse` + `MachineSession` / `testd`），在 `qemutests/suites.py` 注册 `aarch64-wm` 与 `aarch64-terminal-wm`，并补充剪贴板与工作台端到端用例。

### 非目标（Scope Guard）

- 不引入 X11/Wayland 协议兼容层或富媒体/图片 MIME 剪贴板（首版仅支持 `WM_CLIP_MIME_TEXT_UTF8`）。
- 不修改内核 `kqueue` / `AF_UNIX` / `procfs_snap.c` 的 ABI（内核 `/proc/stat` 已按 `num_cpus` 动态分配，无需改内核）。
- 不引入大体积第三方依赖；多行粘贴的 bracketed paste（`\x1b[200~`）留作后续增强。

---

## 2. 跨窗口文本剪贴板 IPC（`wm_proto` / `libwm` / `user/wm`）

### 2.1 协议扩展与编译期 ABI 锁定

保持 `WM_PROTO_VERSION = 1u` 与 `WM_MAX_PAYLOAD_BYTES = 4096u` 不变，通过 `HELLO` / `WELCOME` 的 `capabilities` 位掩码协商：

- 新增能力位：`#define WM_CAP_CLIPBOARD (1u << 1)`
- 新增上限：`#define WM_CLIPBOARD_MAX_BYTES 3840u`
- 新增 MIME 枚举：`#define WM_CLIP_MIME_TEXT_UTF8 0u`

#### 新增消息类型（`wm_msg_type_t`）

| 方向 | 枚举名 | 数值 | `object_id` | 载荷结构 |
|------|--------|------|-------------|----------|
| Client → Server | `WM_REQ_CLIPBOARD_SET` | `0x000Cu` | 必须为 `0` | `wm_req_clipboard_set_t`（16B）后紧跟 `byte_len` 字节 UTF-8 文本 |
| Client → Server | `WM_REQ_CLIPBOARD_GET` | `0x000Du` | 必须为 `0` | `wm_req_clipboard_get_t`（8B） |
| Server → Client | `WM_EVT_CLIPBOARD_DATA` | `0x010Au` | `0` | `wm_evt_clipboard_data_t`（16B）后紧跟 `byte_len` 字节 UTF-8 文本 |
| Server → Client | `WM_EVT_CLIPBOARD_CHANGED` | `0x010Bu` | `0` | `wm_evt_clipboard_changed_t`（16B） |

#### 线缆结构体与编译期 `_Static_assert`

所有字段均为 `uint32_t`，在 `x86_64` 与 `aarch64` 上天然 4 字节对齐无隐式填充：

```c
typedef struct wm_req_clipboard_set {
    uint32_t mime_type;   /* WM_CLIP_MIME_TEXT_UTF8 */
    uint32_t byte_len;    /* 0..WM_CLIPBOARD_MAX_BYTES */
    uint32_t serial;      /* client-chosen request serial */
    uint32_t reserved;    /* must be 0 */
    /* Followed immediately by byte_len bytes on the wire. */
} wm_req_clipboard_set_t;

typedef struct wm_req_clipboard_get {
    uint32_t serial;      /* echoed in WM_EVT_CLIPBOARD_DATA */
    uint32_t reserved;    /* must be 0 */
} wm_req_clipboard_get_t;

typedef struct wm_evt_clipboard_data {
    uint32_t serial;      /* matches WM_REQ_CLIPBOARD_GET.serial */
    uint32_t mime_type;   /* WM_CLIP_MIME_TEXT_UTF8 */
    uint32_t byte_len;    /* 0..WM_CLIPBOARD_MAX_BYTES (0 when empty) */
    uint32_t generation;  /* current compositor clipboard generation */
    /* Followed immediately by byte_len bytes on the wire. */
} wm_evt_clipboard_data_t;

typedef struct wm_evt_clipboard_changed {
    uint32_t generation;  /* monotonically increasing (0 = empty, wraps skip 0) */
    uint32_t mime_type;   /* WM_CLIP_MIME_TEXT_UTF8 */
    uint32_t byte_len;    /* current clipboard byte length */
    uint32_t reserved;    /* 0 */
} wm_evt_clipboard_changed_t;
```

强制在 `wm_proto.h` 中加入 `_Static_assert`：
- `sizeof(wm_req_clipboard_set_t) == 16`
- `sizeof(wm_req_clipboard_get_t) == 8`
- `sizeof(wm_evt_clipboard_data_t) == 16`
- `sizeof(wm_evt_clipboard_changed_t) == 16`
- `sizeof(wm_req_clipboard_set_t) + WM_CLIPBOARD_MAX_BYTES <= WM_MAX_PAYLOAD_BYTES`
- `sizeof(wm_evt_clipboard_data_t) + WM_CLIPBOARD_MAX_BYTES <= WM_MAX_PAYLOAD_BYTES`

### 2.2 合成器服务端语义与安全模型（`user/wm/wm_server.{h,c}`）

- **信任模型**：OS01 WB-2 为单用户本地工作台环境，同一桌面会话内所有已握手且声明 `WM_CAP_CLIPBOARD` 的客户端均为同信任域协作进程，因此允许已协商能力的客户端执行 `SET`/`GET`（便于无窗口命令行剪贴板工具与测试客户端接入）；窗口应用自身（如 `terminal`）仅在聚焦状态响应快捷键。
- **状态存储**：在 `wm_server_t` 中维护合成器托管的剪贴板：
  - `uint8_t clipboard_data[WM_CLIPBOARD_MAX_BYTES]`
  - `uint32_t clipboard_len`（初始 `0`）
  - `uint32_t clipboard_mime`（初始 `WM_CLIP_MIME_TEXT_UTF8`）
  - `uint32_t clipboard_gen`（初始 `0` 表示空；每次合法 `SET` 后执行 `clipboard_gen++; if (clipboard_gen == 0u) clipboard_gen = 1u;` 保证单调且绕回跳过 `0`）。
- **连接能力与缓冲区容量**：
  - `wm_client_conn_t` 新增 `uint32_t capabilities` 字段，记录 `HELLO` 声明的能力位；服务端 `WELCOME` 宣告 `WM_CAP_SHM_FD | WM_CAP_CLIPBOARD`。
  - 服务端既有每连接缓冲区为 `WM_CLIENT_RX_CAP = 8192u`、`WM_CLIENT_TX_CAP = 16384u`（均 `>= 2 * (sizeof(wm_msg_hdr_t) + WM_MAX_PAYLOAD_BYTES)` 级别，可完整容纳单帧最大 `3872` 字节剪贴板消息）。所有回复与扇出均通过既有的非阻塞 `tx_buf` 入队与 `wm_server_flush_client()` 排空；若慢客户端 `tx_buf` 溢出则按既有策略置 `drop_requested = true` 断开，绝不撕裂帧或阻塞合成器。
- **严格无溢出校验顺序**：
  - 所有帧先经 `wm_proto_try_decode_frame()` 按 `hdr.length` 完整切帧并消费 `out_consumed` 字节，因此载荷校验失败后连接帧边界始终保持同步，不会出现流错位。
  - 若 `!c->greeted` 或 `(c->capabilities & WM_CAP_CLIPBOARD) == 0u`：返回 `WM_ERR_PROTOCOL`。
  - `WM_REQ_CLIPBOARD_SET` 校验顺序（先判下界与独立上限，再做减法避免 `uint32_t` 溢出）：
    1. `hdr.object_id != 0u` → `WM_ERR_INVALID_ARG`
    2. `hdr.length < sizeof(wm_req_clipboard_set_t)` → `WM_ERR_INVALID_ARG`
    3. 拷贝 `wm_req_clipboard_set_t req`，检查 `req.reserved != 0u || req.mime_type != WM_CLIP_MIME_TEXT_UTF8 || req.byte_len > WM_CLIPBOARD_MAX_BYTES` → `WM_ERR_INVALID_ARG`
    4. 检查 `(hdr.length - sizeof(wm_req_clipboard_set_t)) != req.byte_len` → `WM_ERR_INVALID_ARG`
    - 校验失败不修改现有剪贴板，不断开连接。
  - `WM_REQ_CLIPBOARD_GET` 校验顺序：
    1. `hdr.object_id != 0u || hdr.length != sizeof(wm_req_clipboard_get_t)` → `WM_ERR_INVALID_ARG`
    2. 拷贝 `wm_req_clipboard_get_t req`，检查 `req.reserved != 0u` → `WM_ERR_INVALID_ARG`
    - 合法时向请求方单播 `WM_EVT_CLIPBOARD_DATA`（空剪贴板时 `byte_len = 0, generation = 0`）。
- **广播与持久化**：
  - 合法 `SET` 成功后，仅向其他 `in_use && greeted && (capabilities & WM_CAP_CLIPBOARD)` 的活跃连接扇出 `WM_EVT_CLIPBOARD_CHANGED`。
  - 源客户端正常断开或被 `SIGKILL` 后，合成器托管的 `clipboard_data` 保持有效。
- **探针可观测性（`user/wm/wm_main.c`）**：`--probe` 新增 `clip_gen=%u` 与 `clip_len=%u`。

### 2.3 `libwm` 客户端 API（`libwm/include/wm/wm.h`、`libwm/src/wm_client.c`）

- 在 `wm_callbacks_t` 尾部追加两个可选回调（零初始化即忽略，兼容旧调用方）：
  ```c
  void (*on_clipboard_data)(wm_client_t *client,
                            const wm_evt_clipboard_data_t *ev,
                            const uint8_t *data,
                            void *user_data);
  void (*on_clipboard_changed)(wm_client_t *client,
                               const wm_evt_clipboard_changed_t *ev,
                               void *user_data);
  ```
- 新增三个接口：
  - `int wm_clipboard_set_text(wm_client_t *client, const char *utf8, size_t len);`
    - 未连接返回 `-1`（`ENOTCONN`），服务端未宣告 `WM_CAP_CLIPBOARD` 返回 `-1`（`ENOTSUP`），`len > WM_CLIPBOARD_MAX_BYTES` 返回 `-1`（`EMSGSIZE`），`len > 0 && !utf8` 返回 `-1`（`EINVAL`）。
  - `int wm_clipboard_request(wm_client_t *client, uint32_t *out_serial);`
    - 生成递增非零 `serial` 并发送 `WM_REQ_CLIPBOARD_GET`，非阻塞返回 `0`。
  - `bool wm_client_has_capability(const wm_client_t *client, uint32_t cap);`
- `wm_connect()` 在 `HELLO` 中宣告 `WM_CAP_SHM_FD | WM_CAP_CLIPBOARD`。
- 核实并保证 `libwm/internal/wm_internal.h` 中客户端 `RX/TX` 缓冲容量 `>= 8192` 字节（满足单帧最大 `3872` 字节剪贴板消息的无撕裂收发）。

---

## 3. `user/terminal` 剪贴板、划选与 OSC 52 集成

### 3.1 键盘快捷键与防冲突（`terminal_key.{h,c}` & `terminal_wm.c`）

- OS01 内核的 USB HID 驱动与 PS/2 驱动在进入 `/dev/keyboard` 前已统一归一化为 PS/2 Set-1 扫描码（`x86_64` 与 `aarch64` 一致：`C = 0x2E`、`V = 0x2F`）。
- 在 `term_key_result_t` 新增 `term_key_action_t`（`TERM_KEY_ACTION_NONE / COPY / PASTE`）。
- **精确修饰键匹配**：在 `term_key_translate()` 进入第 3 步 `Ctrl` 分支前，仅当 `(mods & (TERM_MOD_CTRL | TERM_MOD_SHIFT | TERM_MOD_ALT)) == (TERM_MOD_CTRL | TERM_MOD_SHIFT)` 时检查基础键：
  - `'c'`（`0x2E`）：仅在 `ev->action == WM_KEY_DOWN` 时返回 `action = TERM_KEY_ACTION_COPY`、`len = 0`、`send_sigint = false`；`WM_KEY_REPEAT` 返回 `false`（吞掉不漏给 PTY）；`WM_KEY_UP` 已在函数入口统一返回 `false`。
  - `'v'`（`0x2F`）：仅在 `ev->action == WM_KEY_DOWN` 时返回 `action = TERM_KEY_ACTION_PASTE`、`len = 0`；`WM_KEY_REPEAT` 返回 `false`。
- 普通 `Ctrl+C`（无 Shift）行为完全不变，继续设置 `send_sigint = true` 并发送 `0x03`。

### 3.2 鼠标划选、UTF-8 安全截断与文本提取

- `term_wm_app_t` 改为在 `terminal_wm_run()` 中通过 `calloc(1, sizeof(*app))` 堆分配（避免 `PTY_TX_CAP = 8192u` 增大栈帧）。
- 指针回调 `on_wm_pointer`：左键按记录锚点 `(row, col)`，拖动更新终点并置 `sel_active = true`，抬起停止拖动；单击未拖动则清除选区。
- 选区失效策略：仅在窗口 resize 或切换 alternate screen（`alt_active` 变化）时清除选区（不因后台普通 PTY 输出无故清除正在拖选的高亮）。
- 渲染器 `term_wm_render_set_selection()` 对选区内单元格反转前景/背景色。
- **复制语义（`Ctrl+Shift+C`）**：
  - `sel_active` 为真时提取规范化选区（空 glyph 视为空格，每行去除尾部空格，多行以 `\n` 拼接）；无选区时回退提取当前光标所在行（去尾部空格）。
  - 若长度超过 `WM_CLIPBOARD_MAX_BYTES`，按 UTF-8 字符边界回退截断（不劈裂多字节序列）。
  - 调用 `wm_clipboard_set_text()` 并递增 `clipboard_copies` 探针计数。

### 3.3 粘贴状态机与 PTY 背压安全

- 按下 `Ctrl+Shift+V` 时置 `app->paste_pending = true` 并记录 `app->paste_serial`。
- 若收到 `on_error`（针对 `WM_REQ_CLIPBOARD_GET`）或 `on_disconnect`，立即清零 `app->paste_pending = false`，防止状态机卡死。
- 收到 `on_clipboard_data` 且 `app->paste_pending && ev->serial == app->paste_serial` 时：
  - 清零 `app->paste_pending`。
  - 过滤 `0x00`，将 `\r\n` 归一化为 `\n`（`pty_tx_enqueue()` 会按当前 `termios` 的 `ICRNL` 标志决定发 `\n` 或 `\r`，兼容 cooked shell 与 raw TUI）。
  - `PTY_TX_CAP` 扩至 `8192u`；若当前环形缓冲剩余空间不足，优先写入可容纳的前缀字节并保留已有队列（绝不覆盖未发送字节、绝不阻塞 WM 事件循环），递增 `clipboard_pastes` 探针计数。

### 3.4 OSC 52 写入支持（`terminal_core.{h,c}`）

- **零栈膨胀**：`term_core_t` **不内嵌** `char osc_buf[5400]`，改为仅增加 3 个轻量字段：`char *osc_buf`、`size_t osc_len`、`size_t osc_cap`、`bool osc_overflow` 及回调 `void (*on_osc52)(const uint8_t *data, size_t len, void *ctx)` + `void *osc_ctx`。
- 仅在解析到 OSC 序列且以 `52;` 开头时按需 `malloc(5400)`（或在 `term_core_free()` 统一释放），保持 `sizeof(term_core_t)` 几乎不变。
- **解析与容错规则**：
  - 支持 `BEL`（`0x07`）与 `ST`（`ESC \`，支持跨 `term_core_input()` 字节流拆分，`csi_state == 5`）。
  - 遇到意外控制字节（`< 0x20` 且非 `0x07`/`0x1B`/`0x09`/`0x0A`/`0x0D`）或长度超过 `5400` 字节时，置 `osc_overflow = true` 并等待终结符后安全丢弃（对意外控制字节立即中止 OSC 回到正常状态 `csi_state = 0`，避免吞噬后续终端输出）。
  - 选择器允许 `c`/`p`/`s`/空字符串；负载为 `?` 时静默拒绝（不回写 PTY，防止剪贴板窃取）；空负载调用回调传入 `len = 0`（清空剪贴板）。
  - 严格 RFC 4648 Base64 解码：跳过 ASCII 空白，校验字符集、填充 `=`/`==` 位置及长度模 4，且解码输出上限 `WM_CLIPBOARD_MAX_BYTES (3840)`；任何非法输入安静丢弃不触发回调。

---

## 4. `user/monitor`：突破 `/proc/stat` 上限与窗口化面板

### 4.1 突破 8 核 / 1024 字节 `/proc/stat` 上限

- 内核 `kernel/fs/procfs_snap.c` 已按 `PROCFS_STAT_HDR_CAP (128) + num_cpus * PROCFS_STAT_LINE_CAP (128)` 动态分配，无需改内核。
- `user/monitor/collect.h`：
  - `#define MONITOR_MAX_CPU 64`
  - `#define MONITOR_STAT_HDR_CAP 128`
  - `#define MONITOR_STAT_LINE_CAP 128`
  - `#define MONITOR_STAT_CAP (MONITOR_STAT_HDR_CAP + MONITOR_MAX_CPU * MONITOR_STAT_LINE_CAP)`（`= 8320`）
- `user/monitor/collect.c`：
  - `seen_cpu` 改为 `uint64_t`，先校验 `idx < MONITOR_MAX_CPU`（即 `< 64`），再使用 `UINT64_C(1) << idx`，杜绝位移 UB。
  - `monitor_collect()` 为 `/proc/stat` 堆分配 `MONITOR_STAT_CAP + 1` 字节（兼容 `read_file_bounded()` 探测超限截断的 `+1` 读法，并在退出前释放；`malloc` 失败时标记 `stat_valid = 0`）。
- `user/monitor/monitor.c` & `monitor_wm.c`：
  - `struct monitor_model`（含 `cpu_rows[64]` + `cpu_base[64]`，约 6 KiB）与 `struct monitor_sample`（含 `cpu[64]`，约 3 KiB）统一改为 `calloc()` 堆分配并在单一退出路径释放，彻底消除栈溢出风险。
- 同步更新 `hosttests/cases/test_monitor_collect.c` 与 `test_monitor_model.c`，新增 16 核 / 64 核解析、第 65 核（`cpu64:`）拒绝、以及超 `MONITOR_STAT_CAP` 拒绝用例。

### 4.2 `user/monitor` 窗口化面板（`monitor_wm.{h,c}`）

- **CLI 兼容**：无 `--windowed` 时走原 CLI/TTY 路径，不连接 WM 也不打开图形设备；新增 `--windowed`、`--socket <path>`、`--width <px>`、`--height <px>`、`--title <str>`、`--probe <path>`，`--samples <N>` 可与 `--windowed` 组合。
- **固定控件树原地刷新（零 `GUI_NATIVE_POOL_BYTES` 池抖动）**：
  - 仅在初始化阶段一次性创建有界数量的 `libgui` 控件（总计 ≤ 36 个，远低于 1 MiB 池上限）：
    - 顶栏 3 个标签：CPU 总览、内存总览、温度与核心数
    - 多核区最多 16 个核心标签（双列 8 行）+ 1 个溢出汇总标签（`ncpu > 16` 时显示 `+K more CPUs`，未使用的核心标签置空隐藏）
    - 进程表 1 个表头标签 + 12 个进程行标签（`PID  S  CPU%    RSS    NAME`）
    - 底部 1 个提示标签（`[q / Close] Quit | 1s refresh`）
  - 每次 1 秒采样仅原地调用 `gui_widget_set_text()` 更新文本，绝不每帧销毁/重建控件。
  - 窗口尺寸变化时仅重新计算各控件的 `gui_geometry_t`。
- **事件循环与退出**：复用 `CLOCK_MONOTONIC` 1s 周期 + `poll(gui_input_get_pollfds(), nfds, timeout_ms)`；按 `q`/`Q`、收到 `GUI_STATUS_CLOSED`、`SIGINT`/`SIGTERM` 或达到 `--samples` 轮次时走单一清理路径退出。
- **构建与审计隔离**：
  - `user/monitor/app.mk` 加入 `monitor_wm.c` 并链接 `-lgui -lwm -lgfx $(USER_RUNTIME_ARCHIVE)`，双架构产物须通过 `tools/tests/audit_user_pie.py`。
  - `hosttests/mk/monitor.mk` 保持隔离（不引入 `monitor_wm.c` 与 `libgui`/`libwm` 依赖）；纯文本格式化辅助函数抽离并新增宿主单测 `test_monitor_wm_format`。

---

## 5. 解禁 aarch64 `wm` / `terminal-wm` E2E 套件与工作台门禁

### 5.1 aarch64 镜像与输入/显示路径

- 核实 `mk/components/image.mk` 中 `aarch64` `testd` 镜像（`build/aarch64-clang/image/testd/disk.img`）包含 `/bin/wm`、`/bin/wm_demo`、`/bin/wm_gui_app`、`/bin/desktop`、`/bin/terminal`、`/bin/monitor`、`/bin/dte`、`/bin/tcc`、`/lib/libwm.so` 与默认壁纸资源。
- `aarch64` QEMU 拓扑：`MachineProfile(arch="aarch64", ..., usb_input="direct", extra=("-device", "bochs-display"), modern_virtio_mmio=True, pvpanic=True, snapshot=True)`。
- 指针与键盘一致性：
  - 鼠标采用 `usb-mouse` + 既有的 `_move_pointer_to()` 闭环反馈（读取 `/bin/wm` 探针 `ptr_x`/`ptr_y` 迭代修正至误差 `<= 2px`），避免相对位移漂移。
  - 键盘通过 `usb-kbd` 注入 QMP qcode（`ctrl` + `shift` + `c`/`v`），由内核 USB HID 驱动统一映射为 PS/2 Set-1 扫描码，在阶段 7 显式断言 `x86_64` 与 `aarch64` 下 `Ctrl+Shift+C/V` 均准确触发复制/粘贴且 `Ctrl+C` 仍发送 `SIGINT`。

### 5.2 Runner 参数化、阶段 7 拆解与目录注册

- `qemutests/wm_e2e_test.py` 与 `qemutests/terminal_wm_e2e.py` 新增 `--arch {x86_64,aarch64}` 与 `--qemu` 参数。
- `terminal_wm_e2e.py` 新增拆分子阶段的**阶段 7（WB-2 工作台闭环，双架构执行）**：
  - **7a（跨窗口剪贴板与断连持久化）**：在 `TermA` 输出含唯一令牌的文本并通过 `Ctrl+Shift+C` 复制，校验 `wm` 探针 `clip_gen >= 1`、`clip_len > 0`；切换焦点到 `TermB` 按 `Ctrl+Shift+V` 粘贴并校验落地文件内容一致；进一步验证源客户端断开后剪贴板仍可被读取。
  - **7b（`dte`/`tcc` 工作流闭环）**：在工作台终端中通过剪贴板粘贴最小 C 源码，调用 `/bin/tcc` 编译并运行输出校验令牌（兼验证 `/bin/dte --version` 或非交互就绪）。
  - **7c（`monitor --windowed` 观测面板）**：启动 `/bin/monitor --windowed --probe /tmp/mon.probe`，校验 `wm` 窗口数增加、探针 `ready=1`、`rounds >= 2`、`ncpu == smp`、`nproc >= 3`，随后发送 `q` 或关闭按钮优雅退出且无内核 panic。
- **TEST-1 v2 门禁与目录注册**：
  - 在 `qemutests/suites.py` 注册 `aarch64-wm`（`timeout_s: 180`）与 `aarch64-terminal-wm`（`timeout_s: 240`），`profile: "aarch64-clang"`、`capability: "aarch64-qemu"`、`variant: "testd"`、`flavor: "OS01_TESTD=1"`、`image_var: "$(BUILD_DIR)/image/testd/disk.img"`。
  - 在 `qemutests/run_test.py` 增加 `aarch64-wm` 与 `aarch64-terminal-wm` 派发，重生成 `mk/generated/test-dispatch.mk`，确保 `make check-test-catalog` 零漂移通过。
  - 全程保留 QMP 截图留证、`/dev/testchan` 结构化事件与 `forensics.json` 归档，零串口自由文本抓取。

---

## 6. 独立验收标准

1. **宿主单测与静态审计**：
   - `python3 scripts/audit_libc_api.py --audit` 通过。
   - `make PROFILE=x86_64-clang check-test-catalog test-host HOST_TEST_JOBS=4` 全绿，覆盖：
     - 剪贴板线协议编解码、溢出/非法参数/未协商能力拒绝、断连持久化；
     - `Ctrl+Shift+C/V` 精确修饰键与 `Ctrl+C` SIGINT 负向测试、选区提取与 UTF-8 截断、OSC 52 Base64 与 `?` 查询拒绝；
     - 16/64 核 `/proc/stat` 解析、超 64 核与超 `MONITOR_STAT_CAP` 拒绝、`monitor_wm` 格式化逻辑。
2. **双架构编译与 PIE 审计**：
   - `x86_64-clang` 与 `aarch64-clang` 的 `lib`、`user`、`testd` 镜像均编译通过，且 `tools/tests/audit_user_pie.py` 对双架构 `monitor` / `terminal` / `wm` 产物全绿。
3. **双架构 QEMU E2E**：
   - `x86_64`：`SUITE=wm`、`SUITE=terminal-wm`（SMP=1/2）全绿。
   - `aarch64`：`SUITE=aarch64-wm`、`SUITE=aarch64-terminal-wm`（SMP=1/2）全绿，无内核 panic。
