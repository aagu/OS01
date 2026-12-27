# OSREF-2 ③ 工作台虚拟控制节点设计

## 目标与取舍

[路线图 OSREF-2](../../roadmap.md#其他-os-设计借鉴)要求 ash 与 dte 能脚本化控制缩放和剪贴板。按 [WM 分层设计](2026-12-25-osref-2-wm-layers-design.md)和 `wm_scene_handle_pointer()` 的缩放语义，首版调整本机焦点窗口的内容宽高，单位为像素。显示模式、DPI、字体、任意窗口寻址和远程控制留在范围外。

选用 devfs 字符节点，利用每次打开的私有状态与最终关闭钩子。procfs 的快照适合只读信息，双向命令还需扩展其写路径。单独的 shell 客户端虽能访问现有剪贴板 IPC，但缺少直接重定向和缩放入口。通过现有合成器的 gfx 文件描述转交命令，复用显示所有权和 kqueue，避免独立服务注册与新网络协议。WM 仍独占场景和剪贴板状态，内核只暂存有界请求、回复与读快照。

## 用户契约

支持图形工作台的双架构内核在 devfs 发布 `/dev/wm/resize` 与 `/dev/wm/clipboard`。节点常驻，未绑定服务时打开返回 ENODEV。OS01 当前单用户环境下，本地进程共享控制权限，与本机 WM 剪贴板能力一致。节点本身无网络入口，远程登录后在 guest 执行的程序也属于本地进程。程序应只向可信内容开放剪贴板读取。保留现有终端 OSC 52 查询限制。

```sh
cat /dev/wm/resize
echo '640 400' > /dev/wm/resize
printf '%s' '你好' > /dev/wm/clipboard
cat /dev/wm/clipboard
/bin/wmclip < notes.txt
/bin/wmclip --clear
```

在 dte 命令行执行以下命令。示例使用已保存的 /tmp/notes.txt 和独立的输出路径，先确认输出路径可覆盖。

```text
exec -s /bin/ash -c '/bin/wmclip < /tmp/notes.txt'
exec -s /bin/ash -c 'cat /dev/wm/clipboard > /tmp/from-clip.txt'
open /tmp/from-clip.txt
exec -s /bin/ash -c 'echo 640 400 > /dev/wm/resize'
```

锁定版 dte 的 fork_exec 在父进程等待错误管道 EOF 后才泵送缓冲区。当前 OS01 的 pipe2 和 exec 路径不能保证该管道在 exec 时关闭。使用 ash 的文件重定向，让子进程独立完成 I/O，避免 exec -i buffer 和 -o buffer 的管道互等。编辑器保存普通文件的临时文件和 rename 流程不适用于设备。

- 支持 O_RDONLY、O_WRONLY、O_RDWR、O_CLOEXEC 和 shell 的 O_CREAT、O_TRUNC。打开和关闭无写入副作用。拒绝 O_APPEND 和非法访问模式（EINVAL），错误方向 EBADF。非阻塞操作需要转交 WM 时返回 EAGAIN，缓存读取可立即完成。lseek 返回 ESPIPE。节点不提供 mmap 或普通文件截断。 F_SETFL 不允许设置 O_APPEND，变更 O_NONBLOCK 后按新值执行。非阻塞 I/O 对共享 pos_lock 用 mutex_trylock，竞争返回 EAGAIN。
- 每个打开文件描述绑定当前服务代次。首次非零长度读取向 WM 取快照，按字节分段读到 EOF，同一描述的 dup、fork 共享游标，重新打开获取新值。快照在服务换代后失效，旧描述后续操作返回 ENODEV。读取失败不推进游标。写入独立于读取游标，已取得的快照保持到关闭。
- 每个非空 write 是独立事务，成功返回完整字节数。有效描述、方向和代次下零长度 I/O 返回 0，允许空指针。超过节点上限先报 E2BIG，禁止分块提交、短写和关闭时隐式提交。writev 按现有逐段分派会破坏原子性，控制节点对多段非空 writev 在第一段前拒绝 EINVAL。readv 顺序消费相同快照。用户地址错误 EFAULT，分配失败 ENOMEM。
- `resize` 读取返回当前已提交内容尺寸 `W H\n`。写入最多 32 字节，语法为两个 ASCII 十进制正整数，中间一个空格，末尾可有一个 LF。拒绝前导零、符号、额外空白、NUL 和尾随数据。语法错误 EINVAL，数值溢出或越界 ERANGE。
- `clipboard` 读写原始字节，保留换行，空内容读 EOF。单次写入最多 3840 字节，按 `WM_CLIPBOARD_MAX_BYTES` 校验，不附加 NUL。沿用现有文本 MIME 0 和协议的字节语义，应用负责 UTF-8 编码。清空用写端专用 `WM_CTL_CLEAR` ioctl，其他未知命令 ENOTTY。多次 write 会分别替换内容，流式生产者用 `wmclip` 读取 stdin 至 EOF，最多缓存 3841 字节，超长或输入失败时不提交。空输入执行清空，非空只写一次。失败输出 stderr 并非零退出，成功退出 0。命令随 desktop 包和 testd 镜像发布。

## WM 执行规则

`user/wm/wm_server.c` 从 `srv_on_clipboard_set()` 抽出统一替换函数，更新 data、len、mime 和非零 generation，回绕跳过零。沿用生成的 `CLIPBOARD_CHANGED`，IPC 写入仍排除发起者，节点写入和清空通知所有已握手且协商 `WM_CAP_CLIPBOARD` 的有效客户端。慢客户端沿用现有队列溢出处理。读取不改变 generation。节点与普通客户端以 WM 事件循环的实际处理顺序串行化。

`resize` 在执行时解析 `scene.focused_win`。无有效已映射窗口返回 ENOENT。连接已失效或待丢弃返回 EPIPE。读写均要求 `is_tcp == false`、NORMAL、DECORATED 和 RESIZABLE，其他返回 EOPNOTSUPP。读出当前 content_w、content_h，允许观察尚未提交的调整前尺寸。写入时若 interact_mode 非 NONE 或任一显式抓取非零，返回 EBUSY。

复用 `wm_scene_handle_pointer()` 的尺寸边界计算，最小 96×64，最大取工作区宽高与 `WM_MAX_SURFACE_DIM` 的逐维较小值，保持拖拽原有最小值兜底。另校验本机单槽 `W × H × 4` 与 `WM_MAX_SHM_BYTES`，使用宽整数防溢出。脚本越界返回 ERANGE，拒绝静默裁剪。按拖拽结束语义发送一个 `WM_EVT_CONFIGURE`，状态为 ACTIVATED，使用同一非零 serial 分配器。对当前尺寸的请求也发送事件，允许覆盖尚未兑现的请求。先检查目标连接、编码和发送队列容量，失败返回 EPIPE、EIO 或 EAGAIN，保留原 pending serial。入队成功才更新 pending serial。成功表示已向目标排队，实际尺寸由客户端 ACK、缓冲提交和正常场景更新决定。焦点变化不重定向已排队的请求。保持现有拖拽、层布局、损伤、帧调度与 TCP 客户端路径。TCP 双缓冲限制由原协议路径处理。

## 内核与服务协议

在 `kernel/include/uapi/wm_control.h` 定义固定宽度 ABI，由 sysroot 发布。WM_CTL_CLEAR 为 0x5701，GFX_WM_BIND、GFX_WM_TAKE、GFX_WM_REPLY、GFX_WM_UNBIND 依次为 0x470F 至 0x4712。BIND、UNBIND、CLEAR 无参数，TAKE 输出结构，REPLY 输入结构。首版仅在本机使用，无指针字段，所有保留字和未使用字节清零。请求和回复共用 3872 字节结构，依次为 u64 epoch、u64 id、u32 op、i32 status、u32 len、u32 reserved、u8 data[3840]。静态断言大小与偏移。op 依次为 1 GET_SIZE、2 SET_SIZE、3 GET_CLIP、4 SET_CLIP、5 CLEAR。SET_SIZE 传原始命令，SET_CLIP 传原始内容，其余请求无负载。请求 status 为 0。回复回显 epoch、id、op，status 为 0 或约定负 errno，只有成功的 GET 携带数据。错误回复 len 为零，允许 ENOENT、EOPNOTSUPP、EBUSY、EINVAL、ERANGE、EPIPE、EIO、EAGAIN。GET_SIZE 成功负载为规范尺寸行，GET_CLIP 为 0 至 3840 字节。拒绝超界长度、无效状态、非零保留字段及不匹配的回复。无效回复不完成当前请求，过时代次或 id 返回 ESTALE。

- `kernel/driver/wm_control.c` 管理控制状态，`kernel/include/driver/wm_control.h` 声明内核接口。由双架构共用的 gfx_init() 在 gfx0 注册后初始化并用 devfs_register_path 发布两个节点，失败回滚已发布节点并记录错误，BIND 返回 ENODEV。用自定义 FD_DEV 的 file_ops 直接处理完整用户请求，复用 devfs 的 node 引用和最终释放路径。按文件的 pos_lock 串行化 I/O，用户复制在自旋锁外完成。保留普通设备的分块语义。增加可选的 devfs open_flags 回调，优先传入 flags，旧 open 保留。按控制节点专用 file_ops 身份在 fd_read/write 的通用零长度检查前分派，sys_fs 的用户地址预检允许零长度空指针。SYS_lseek 先用 files_get_file 固定引用，所有出口配对释放。只对控制节点处理 lseek、writev、F_SETFL 约束。节点 poll 表示可发起的读写方向，失效返回 POLLHUP。
- 经 `kernel/driver/gfx.c` 的 ioctl_file 执行 BIND、TAKE、REPLY、UNBIND。仅当前有效 compositor view 可绑定，重复绑定 EBUSY，其他 view EACCES。记录绑定线程 pid 及 task_tgid(current)，服务 ioctl 只允许该线程，继承者和其他线程返回 EACCES。绑定在 `fb_state.c` 的 display_state_lock 下验证 owner、compositor 标志和当前 mode，按 display_state_lock → 控制锁顺序发布新代次。所有权丢失、模式失效、后端故障、最终关闭和显式解绑在同一保护下撤销。禁止仅依赖 owner generation，因为模式变化也会使 view 失效。撤销清除绑定、取消所有未完成请求、唤醒等待者与服务 poll，旧代次不复用。view 保留已撤销标记，直到销毁，禁止同一 view 再绑定。控制锁内不回调显示层。
- `libgfx` 提供借用 fd 的访问函数。WM 在取得合成器、初始化监听与 kqueue 后给 gfx fd 设置 FD_CLOEXEC，绑定并注册普通 level-triggered EVFILT_READ，成功后再发布 ready。绑定后 gfx 的 poll_file 在存在待取请求时报告可读，空队列用 poll_wait 注册，撤销报告 HUP。曾绑定且已撤销的 view 保持 HUP，只有从未绑定的普通 gfx 保留原就绪语义。每次事件最多处理 8 条，TAKE 无请求返回 EAGAIN。收到 EV_EOF、服务失效或其他不可恢复 ioctl 错误走统一退出清理，先解绑再关闭 kqueue 和 gfx。REPLY 返回 ESTALE 时丢弃过期结果，再以 TAKE 判断服务是否仍有效。服务对象使用堆或静态缓冲，避免大栈帧。
- 控制锁保护固定 8 个槽与 FIFO，每槽独立等待队列。提交时分配非零单调 id，槽满返回 EAGAIN，同一服务 tgid 同步访问节点返回 EDEADLK。每代至多一个执行中的请求。TAKE 在锁下将队首置为已取并复制到独立内核暂存，锁外复制到用户。回锁核对 epoch 和 id，复制失败时仅取消匹配请求并唤醒请求方，返回 EFAULT。若已过期，返回 ESTALE，服务丢弃该次输出。REPLY 先复制并校验，再锁下匹配同代已取槽，成功转为完成并唤醒请求方。错误回复不改变槽状态。操作期间保留文件引用，不把用户指针或任务地址交给服务。
- 等待采用 arm、锁下复查、schedule、disarm，配合单调时钟和同步撤销的超时定时器，最长 5 秒。完成与撤销在锁下先到先得。等待者复查时先看终态，再用 signal_wait_should_abort(current) 检查可中断信号，最后检查超时。未取请求超时返回 ETIMEDOUT，信号中断返回 EINTR，撤销返回 ENODEV。已取后发生这些错误，操作可能已执行，调用方应读回状态再决定是否重试。等待者独占槽至 wait_queue_disarm_wq 和 del_timer_sync 完成，随后复制结果并释放槽。迟到回复不得触及复用槽。锁内只做有界内存操作、状态转换和唤醒，不分配、不睡眠、不访问用户内存。退出、超时、复制故障均回收资源。

## 验收

- 宿主测试覆盖 UAPI 布局、所有权与换代、并发队列、入队与睡眠间唤醒、超时和信号、复制故障、旧回复、fd 共享与方向、超长和多段输入、快照与清空。WM 测试验证语法、尺寸边界、焦点、TCP 和非 NORMAL 拒绝、队列失败时的 serial、提交前后尺寸、剪贴板双向互通与通知以及 generation 回绕。
- 两架构 `wm` 与 `terminal-wm` 使用 testd，另跑 KERNEL_LOCKDEP=1 变体。实际 ash 重定向和 dte exec 执行两类操作，检查字节结果、焦点窗口的 CONFIGURE/提交及 PTY 尺寸变化。验证未启动、退出、重启和旧 fd，保留壁纸、层叠、远程 wm-viewer、跨窗口复制与 OSC 52 回归。以观测到的状态和退出码判定，避免仅检查命令文本或固定延时。
- 更新 GUI 用户文档、测试场景、生成目录和适用的构建清单。运行宿主、静态审计、协议一致性检查和双架构 QEMU，核对 lockdep 日志与 RunReport。实现阶段再按真实结果更新路线图和变更记录。
