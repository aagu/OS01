# OSREF-2 ② wm_proto 分层、工作区与独立壁纸

## 范围

[路线图](../../roadmap.md#其他-os-设计借鉴) 的第二部分要求工作台能同时显示壁纸、普通窗口、状态栏和弹窗。验收场景是启动 WM 后由独立客户端提交壁纸，状态栏出现时普通窗口避开预留区，弹窗覆盖状态栏，关闭后恢复原来的输入和画面。旧 desktop 仍能在桌面上接收点击和键盘事件。

本设计以现有 `libwm/include/wm/wm_proto.h` 为基线。① 的 IDL 若先合入，按其已有入口声明新增消息并更新生成物。② 可独立验证，③ 的虚拟控制节点另行处理。首版采用单屏、矩形、不透明 XRGB8888 和创建时固定角色。状态栏和弹窗由客户端按需创建，默认只自动启动壁纸。没有多屏、任意锚点、模态、透明混合或运行时换层。

## 方案选择

复用旧 CREATE 的保留字段会触发旧服务端的零值检查，且 NORMAL 的零值默认语义容易与旧 BACKGROUND 标志冲突。新增 SET_LAYER 会引入首帧误映射和换层时的焦点迁移。采用能力协商后的独立创建请求，复用既有对象、缓冲和事件。场景继续使用一个有序数组，绘制、遮挡和命中共享同一顺序。

## 协议与 libwm

- `WM_CAP_LAYERS = 1u << 4`。新 libwm 在本地 v1 和 TCP v2 HELLO 请求该位。user/wm 仅在请求时回送，服务端以双方交集判断此能力，保留既有其他能力处理。旧客户端和旧服务端继续走原路径。原生 `tools/wm-viewer` 每个 surface 对应独立宿主窗口，保持原有能力集。新客户端连接它时可用旧 CREATE，显式分层请求在本地返回 `ENOTSUP`，不发帧、不分配对象。两端版本、帧长限制、像素传输和旧消息 ABI 沿用现有约定。 TCP 的 v2 指 HELLO/WELCOME 中的协议版本。分层创建与其他控制消息使用 v1 帧头，像素块沿用 v2 帧头。
- `WM_REQ_CREATE_LAYER_SURFACE = 0x0010`。沿用 `wm_req_create_surface_t` 的 88 字节布局，按小端依次为六个 uint32_t `surface_id, width, height, flags, layer, exclusive_zone` 和 64 字节 NUL 结尾的 title。新类型 `wm_req_create_layer_surface_t` 单独断言大小和字段偏移。头部 object_id 必须为 0，surface_id 非零且在本连接内唯一。旧 `WM_REQ_CREATE_SURFACE` 的 reserved0/1 仍须为零。
- `WM_LAYER_BACKGROUND=0, WM_LAYER_NORMAL=1, WM_LAYER_TOP=2, WM_LAYER_OVERLAY=3`。zone 是无符号像素数，0 表示无预留。所有尺寸先通过既有维度、紧密 XRGB8888 字节数和 64 MiB 上限校验，乘法用宽类型，实际 ATTACH 仍独立验证 stride、格式和大小。

| 新请求的 layer | flags | 尺寸与位置 | exclusive_zone | 输入 |
| --- | --- | --- | --- | --- |
| BACKGROUND | 0 | 屏幕尺寸，原点 | 0 | 仅绘制 |
| NORMAL | DECORATED、RESIZABLE 的任意组合 | 现有级联和 SSD 规则 | 0 | 普通窗口 |
| TOP | 0 | 全屏宽，高度 1 至 H（屏幕高度），顶边 | 0 或等于高度 | 指针 |
| OVERLAY | 0 | 宽高不超过屏幕，居中，余数向下取整 | 0 | 指针和键盘 |

正 zone 须使剩余高度至少为 `WM_MIN_CONTENT_H + WM_SSD_TITLE_H + WM_SSD_BORDER`，按现有 frame 高度合计 90 像素。先判断 H 是否至少为 90，再比较 zone ≤ H − 90。H=90 时只可用零预留，H=91 时 1 成功、2 拒绝。全场景仅允许一个正 zone 对象，创建时占用名额，首次成功 COMMIT 才预留空间。销毁或断连释放名额。零 zone TOP 可重叠，按层内顺序遮挡。首版沿用 user/wm 的信任模型，所有协商成功的连接可申请这些角色，包括显式启用的 TCP 监听。部署时仅向可信客户端开放。

旧 CREATE 带 BACKGROUND 标志时按现有规则去掉装饰和缩放，作为可交互的 BACKGROUND，保留原来的尺寸、原点和点击行为。其余旧 CREATE 映射到 NORMAL。新请求禁止旧 BACKGROUND 标志。

新增 `wm_surface_create_layer(client, width, height, flags, layer, exclusive_zone, title)`，返回 `wm_surface_t *`。复用 ID 分配、注册、双缓冲和失败回滚。libwm 用 WELCOME 尺寸检查静态约束，非法参数返回 NULL / EINVAL。创建仍是异步请求，服务端拒绝通过 on_error 报告，调用方停止使用对应对象并销毁本地句柄或断开连接。新请求的非 NORMAL 角色本地 resize 返回 EINVAL，服务端对其所有 ATTACH 路径拒绝尺寸不符的缓冲，检查在替换 pending、更新额度或切换 active 前完成，随帧收到的 fd 关闭。NORMAL 沿用原有 resize、CONFIGURE 和 ACK。分层创建无需额外 CONFIGURE。

TCP 新 API 在分配前检查紧密双缓冲的总字节数，超过 64 MiB 返回 ENOMEM，单帧上限 32 MiB。服务端以每次 ATTACH 的实际槽位和已有额度为准，保留单槽原始客户端能力。已有窗口或 pending 槽导致任一 ATTACH 超额时返回 NO_MEMORY，已成功的槽和创建名额仍归该对象。客户端收到创建或初始挂载错误后停止提交，销毁并释放名额，无法发送销毁时断开连接。需要确认初始挂载的客户端在首次提交前执行 roundtrip 并检查 on_error，不能仅用 PONG 判断成功。覆盖 32 MiB 边界、超限的本地拒绝、第二槽被拒后销毁及重试。

完整帧的错误沿用 `WM_EVT_ERROR`。长度错误、重复 ID、未知 opcode 用 PROTOCOL，未协商的分层请求用 PERMISSION，字段非法或预留名额冲突用 INVALID_ARG，容量不足用 NO_MEMORY。按长度、能力、字段、重复、名额、容量顺序检查。长度错误用头部 ID，能解出创建体时用请求中的 surface_id。拒绝时不改变已有窗口、缓冲、焦点、预留或损伤。坏帧头、异常附带 fd 和断连遵循现有连接清理规则。对象查找始终按连接和 ID 配对。

## 场景与工作区

在 `user/wm/wm_scene.*` 保存 layer、zone 和旧桌面身份。z_order 从底到顶依次为被动 BACKGROUND、旧桌面、NORMAL、TOP、OVERLAY。被动背景按创建顺序排列，后者在上。旧桌面保持新建插在其组底部。其余组新建在组顶，首次映射或点击时只允许 NORMAL 和 OVERLAY 在自己的组内提升。未映射对象不参与命中、遮挡、焦点和布局。句柄回收后重新初始化全部角色状态。

工作区是半开矩形 `[0,W) × [Z,H)`，Z 是已映射正 zone 的高度，否则为 0。所有 NORMAL 使用工作区，其他角色使用全屏。级联位置以工作区左上角为基准，使用现有级联偏移并按工作区夹取。Z 变化时保持 NORMAL 的绝对位置，必要时将 y 夹到 `[Z, max(Z,H-24)]`。撤销预留后保留当前坐标。拖动也使用此范围，水平保留原有标题可见规则。调整大小时用工作区高度替代屏幕高度，保留既有最小值和最大维度约束。已有窗口和客户端提交的尺寸允许超出工作区，裁剪可见部分，不强制重分配或发送额外 CONFIGURE。

工作区变化时取消正在进行的 SSD 操作，清除交互状态，已发出的 resize 配置按原协议处理。对旧、新可见区域均标记损伤，首版直接标记全屏。正常移动、换序、尺寸变化和销毁继续覆盖旧、新可见区域。渲染先将每个 frame 与对应区域相交，再用于遮挡、绘制和命中。客户端源坐标仍相对原始 content 原点，SSD 和损伤都受同一裁剪约束。底色填充未覆盖区域，光标最后绘制。

## 输入

- 从上向下命中可见矩形，跳过被动背景。被动背景不能获得焦点、事件或 grab。TOP 接收指针事件，点击不改变键盘焦点，不能 grab。对两者的非零 grab 请求返回 INVALID_ARG。旧桌面、NORMAL 和 OVERLAY 继续使用现有 grab 资格、焦点丢失时的键盘 grab 撤销和 Ctrl+Alt+Esc 释放规则。
- NORMAL 和 OVERLAY 首次映射在没有 SSD 操作或键盘 grab 时取得焦点。旧桌面仅在无焦点时自动获得焦点。点击可聚焦窗口按现有规则切换焦点，点击空白清空焦点。弹窗允许点击外部窗口切换焦点，仍保持在 OVERLAY 层。销毁焦点窗口时从顶向下选择首个可聚焦的已映射窗口，否则清零。
- 既有 SSD 操作和指针 grab 优先于普通命中。映射、销毁、换序、布局变化及指针 grab 或 SSD 结束后，按当前光标位置重新计算 hover，目标变化时向仍存活的旧目标发 LEAVE，向新目标发 ENTER。交互或 grab 期间延后同步。断连清理所有所属窗口及引用，最终焦点和 hover 只指向存活对象。

## 壁纸进程

将 `user/wm/wm_wallpaper.[ch]` 的加载、解码和缩放移入 `user/wm_wallpaper/`，保留 JPEG、BMP、PPM、输入限制、四种模式和默认路径。WM 渲染器只保留纯色底和普通合成路径。新增 `/bin/wm_wallpaper`，通过 `user/Makefile`、应用 app.mk 和 `config/packages/desktop/recipe.json` 纳入桌面包与双架构镜像。沿用 `WM_WALLPAPER_FILE` 和现有资源路径。

WM 完成监听、kqueue 注册和首帧纯色绘制后，在 `--exec` 前非阻塞启动一次子进程。壁纸和应用的映射顺序由调度决定，应用可先显示。沿用 `--wallpaper`、`--wallpaper-mode`、`--no-wallpaper` 的参数顺序语义。禁用或空路径时跳过。子进程恢复信号、关闭所有继承的非标准 fd，直接 exec 并传递实际 Unix socket、路径和模式。客户端读取 WELCOME，按屏幕尺寸加载，创建被动 BACKGROUND，按 stride 逐行复制并提交整帧，释放临时像素。随后阻塞等待连接事件，处理待发送数据、错误和断连，无周期刷新。独立执行时也可指定 Unix socket、路径和模式。

启动、连接、解码或提交失败时 WM 继续服务，缺失默认资源允许静默，显式路径失败输出诊断。客户端异常退出经常规断连清理和重绘露出底色，无自动重启。WM 跟踪子 PID，SIGCHLD 回收时清空匹配 PID，退出时终止并回收仍存活的壁纸子进程，避免误杀已回收 PID 或其他 `--exec` 子进程。

探针 `clients` 和 `windows` 分别统计实际连接和映射窗口。按 z_order 紧凑输出映射的 win_N，增加 layer、zone、被动身份和客户端 PID，保留已有字段。wallpaper 表示由本次启动的子 PID 对应的被动背景已映射，另报子 PID 和工作区顶部。探针变化检测覆盖新增字段及映射列表。QEMU 测试按角色筛选应用窗口，保留真实总数断言。

## 验收

| 层次 | 可观测结果 |
| --- | --- |
| `test_wm_suite` | 固定 wire 字节、能力协商、旧 reserved、非法层和 zone、极值、短包、重复 ID、跨连接隔离、错误恢复和 fd 回收。验证首次提交、错误尺寸、销毁与断连、句柄复用、z_order、焦点 fallback、hover、grab、SSD 与工作区变化。以像素和命中断言验证裁剪、遮挡、源偏移及回退，保留壁纸解码测试。 |
| `test_wm_tcp` | user/wm v2 分层和 inline 像素提交，真实 viewer core 不协商分层，显式请求在本地失败后普通窗口、输入、剪贴板和 RAW/LZ4 继续可用。 |
| 双架构 QEMU WM | 以独立 PID、映射状态和截图验证默认壁纸，等待 wallpaper=1 后在无遮挡、避开光标的区域轮询截图直至出现预期像素，杀死客户端后纯色回退，验证禁用、坏路径、自定义 socket 与正常退出回收。用测试客户端创建正 zone 状态栏和弹窗，核对工作区、像素、指针、键盘和焦点回退。保留现有 WM 和 terminal-wm 回归。 |
| 双架构远程 | 使用 QEMU SLIRP 与各架构已支持的网卡，待 DHCP 就绪后由各架构 guest 的 libwm 客户端连接宿主回环监听的 headless wm-viewer（guest 访问 10.0.2.2），验证无分层能力时普通窗口能输出预期 PPM。 |

按仓库测试规范更新场景和生成目录。运行宿主测试、静态审计、x86_64 与 aarch64 的 WM 和 terminal-wm E2E，覆盖 SMP=1/2，并按路线图执行 `KERNEL_LOCKDEP=1` 验证。同步现行 GUI 文档和路线图中的切片状态，验收以实际结果为准。
