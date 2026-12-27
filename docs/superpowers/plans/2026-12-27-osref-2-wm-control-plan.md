# OSREF-2 ③ 工作台虚拟控制节点实施计划

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**目标** 让 ash 和 dte 通过 `/dev/wm/resize` 调整焦点窗口内容尺寸，通过 `/dev/wm/clipboard` 读写 WM 剪贴板。

**架构** devfs 接收事务，合成器通过已持有的 gfx fd 在 kqueue 循环取件和回复。内核管理生命周期与快照，WM 复用 CONFIGURE 和剪贴板通知。

**技术栈** C11、OS01 UAPI、libgfx、libwm、BusyBox ash、dte、Make、hosttests、Python QEMU/QMP。

**设计** [OSREF-2 ③ spec](../specs/2026-12-27-osref-2-wm-control-design.md)。逐项执行，接口和错误码以该设计为准。

## 全局约束

- 双架构共用内核实现。固定宽度 UAPI，3872 字节消息，8 个槽，5 秒超时，单代最多一个已取请求。控制锁内禁止睡眠、分配和用户复制。
- 本机窗口限 NORMAL、DECORATED、RESIZABLE。尺寸行上限 32 字节，最小 96×64，单槽 64 MiB。剪贴板上限 3840 字节，MIME 0。保持现有 wm.ipc 和远程 viewer 兼容。
- 在仓库根执行命令。源码构建时显式导出 `PACKAGES_DIR=/home/aagu/os01-packages`。新 worktree 先运行 `make PROFILE=x86_64-clang lib`，再跑宿主测试。每次增删或更名 case 先登记场景，执行 `make regen-test-catalog`，提交生成物。每步提交只包含本任务文件。
- 每个任务先运行新增断言，确认缺失接口或行为导致失败，完成后重复同一命令。编译、链接或配置错误需单独排除。按实际结果写验收记录。

## 文件分工

| 路径 | 职责 |
| --- | --- |
| `kernel/include/uapi/wm_control.h`、`kernel/include/driver/wm_control.h`、`kernel/driver/wm_control.c` | 消息 ABI、队列、设备文件与服务入口 |
| `kernel/driver/{gfx,fb_state}.c`、`kernel/include/driver/{gfx,fb_state}.h` | 显示所有权、绑定、失效及 poll |
| `kernel/include/fs/devfs.h`、`kernel/fs/{devfs,file}.c`、`kernel/syscall/sys_fs.c` | 标志、整次 I/O、向量与 seek |
| `libgfx/{gfx.h,gfx.c}`、`user/wm/{wm_main,wm_server,wm_scene}.c`、`user/wm/wm_control.[ch]` | 借用 fd、事件循环、业务分派、尺寸策略 |
| `user/wmclip/`、`config/packages/desktop/recipe.json` | 流输入聚合与发布 |
| `hosttests/cases/test_wm_control.c`、`hosttests/cases/test_wm_suite.c`、`hosttests/mk/{display,wm}.mk` | 设备事务与 WM 行为 |
| `qemutests/{wm_e2e_test,terminal_wm_e2e}.py`、`config/test-scenarios.json` | 双架构 QEMU 行为与场景登记 |

## 评审重点

- 任务 2 在 TAKE 复制途中取消请求并复用槽，旧操作不得覆盖新请求。
- 任务 3 在显示模式变化后保留旧 gfx fd，持续报告 EOF，禁止空转。
- 任务 4 共享 fd 的第二个读取者遇到非阻塞锁竞争时立即返回 EAGAIN。
- 任务 5 焦点切换与发送队列饱和同时发生，失败不改旧 serial，成功只发给执行时的目标。
- 任务 7 分段 stdin 和 3841 字节输入均不能留下部分剪贴板。

## 任务 1　固定 UAPI 和测试入口

**文件** 新建 `kernel/include/uapi/wm_control.h`、`hosttests/cases/test_wm_control.c`，修改 `hosttests/mk/display.mk`、`config/test-scenarios.json`。使用 `kernel/Makefile` 的 install-headers 复制规则。

**接口** `wm_ctl_msg_t` 含 `uint64_t epoch,id`、`uint32_t op`、`int32_t status`、`uint32_t len,reserved`、`uint8_t data[WM_CTL_CLIP_MAX]`。定义 `WM_CTL_CLIP_MAX=3840`、`WM_CTL_SIZE_MAX=32`，操作 `WM_CTL_GET_SIZE`、`WM_CTL_SET_SIZE`、`WM_CTL_GET_CLIP`、`WM_CTL_SET_CLIP`、`WM_CTL_CLEAR_CLIP` 依次为 1 至 5。ioctl 按 spec 的 WM_CTL_CLEAR 和 GFX_WM_* 编号。

- [ ] 按 `test_gfx_input.c` 的元数据注册 `test_wm_control`，host、gui、strict、pr、link 为 `wm-control`，场景 `gui.wm.control`。在 `hosttests/mk/display.mk` 配置 LINK_CFLAGS_wm-control 和 LINK_GROUP_wm-control，首轮仅编译 ABI 测试。用 `HOST_CASE` 注册 `test_control_abi`，断言 sizeof 为 3872，各字段偏移为 0、8、16、20、24、28、32，五个 ioctl 编号分别为 0x5701、0x470F、0x4710、0x4711、0x4712。
- [ ] 执行 `make regen-test-catalog` 和 `make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES=test_wm_control`，确认缺少 UAPI。
- [ ] 实现头文件及静态断言，使用独立 include guard。内核和用户均通过 `<uapi/wm_control.h>` 引用。禁止直接引用 libwm 头。修改 kernel/Makefile 的 install-headers 排除私有 driver/wm_control.h，保留 uapi/wm_control.h。后续任务在 WM 侧断言上限与 `WM_CLIPBOARD_MAX_BYTES` 一致。
- [ ] 重跑同一宿主测试，执行 `make check-scenarios` 和 `make check-test-catalog`。通过后提交 `test(wm): define control ABI and host fixture`。

## 任务 2　有界请求、等待与取消

**文件** 新建 `kernel/driver/wm_control.c`、`kernel/include/driver/wm_control.h`，修改 `kernel/Makefile`、`hosttests/mk/display.mk`、`hosttests/cases/test_wm_control.c`，新建 `hosttests/mock/wm_control_runtime.h`。

**接口** 声明 `void wm_ctl_init(void)`，`int wm_ctl_bind(const void *view)`，`void wm_ctl_revoke(const void *view)`，`int wm_ctl_submit(wm_ctl_msg_t *msg)`，`int wm_ctl_take(const void *view, void *user)`，`int wm_ctl_reply(const void *view, const void *user)`。提交由调用者提供绑定 epoch、op、len、data，返回 0 或负 errno，成功原地写回复。另提供 `uint64_t wm_ctl_epoch(void)`，锁下返回当前代次，未绑定为 0。view 使用 gfx_view 指针作身份，禁止解引用。bind 和 revoke 由显示锁保护。

- [ ] 参照 `test_kqueue_poll_suite.c` 的调度夹具，为 control 组单独编译生产对象，提供时钟、调度、用户复制和任务身份替身，避免与 fb_resolution_runtime.h 的 dummy wait_queue_t 混用。用生产队列对象。新增 `test_control_fifo`，断言八个并发请求按提交顺序取出，第九个 EAGAIN，第二次 TAKE 在首件未完成时 EAGAIN。错误 id、epoch、op、长度、status、保留字段均不能完成首件。服务线程和同 tgid 的另一线程提交返回 EDEADLK，非绑定线程 TAKE、REPLY 返回 EACCES。
- [ ] 新增 `test_control_cancel` 和 `test_control_copy_race`，在 arm 前后注入完成、撤销、信号和超时，断言优先级、唤醒次数、无残留等待者。让 TAKE 的用户复制暂停，取消并回收槽，提交新件后恢复旧复制，断言 ESTALE 且新件仍可取。覆盖 EFAULT、迟到回复、重复回复、超时后无未取残留。用可控时钟推进至 5 秒，避免真实等待。
- [ ] 运行 `make regen-test-catalog` 和 `make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES=test_wm_control`，确认接口缺失。
- [ ] 实现静态槽和队列，记录绑定线程 pid、tgid、epoch。初始化锁、poll 链和每槽等待队列。按 FREE→QUEUED→TAKEN→DONE→FREE 转换，取消从 QUEUED 或 TAKEN 进入 DONE。取消时摘除排队项并清除相符的执行标记，禁止 epoch 或 id 回绕复用，耗尽时 EOVERFLOW。
- [ ] 实现提交和等待。借鉴 `kernel/fs/poll.c` 的 arm 后复查及 `kernel/time/sleep.c` 的定时器生命周期。单调截止时间换算 tick 向上取整，先看终态，再看 `signal_wait_should_abort(current)`，最后超时。释放控制锁后 schedule。先 disarm、del_timer_sync，最后锁下取结果并释放槽。撤销只终结未完成项，已完成结果保留给等待者。
- [ ] 实现 TAKE 和 REPLY。用户结构用堆缓冲，检查范围、prefault 和 fault-safe 复制。TAKE 回锁重新核对身份及 epoch/id，EFAULT 只取消匹配槽。REPLY 严格验证回复，错误结构 EINVAL，过时 ESTALE。大小、状态和保留字段按 spec 限制，拒绝未经定义的负 errno。
- [ ] 将对象纳入内核和宿主链接，重跑上述测试，确认所有时序分支通过。提交 `feat(wm): add bounded synchronous control transactions`。

## 任务 3　绑定合成器与 kqueue 就绪

**文件** 修改 `kernel/driver/{fb_state,gfx,wm_control}.c`、`kernel/include/driver/{fb_state,gfx,wm_control}.h`、`hosttests/mock/{fb_resolution_runtime,wm_control_runtime}.h`、`hosttests/mk/{display,gui}.mk`、`hosttests/cases/{test_gfx_input,test_wm_control}.c`。

**接口** `int fb_wm_bind(gfx_view_t *view)`、`int fb_wm_unbind(gfx_view_t *view)`，在 fb_state.h 前置声明 `struct gfx_view` 并用 `struct gfx_view *`，与 gfx_view_t 同型。新增 `uint32_t wm_ctl_poll(const void *view, uint32_t requested, struct poll_table *pt)`。提供 `int wm_ctl_unbind(const void *view)` 验证当前服务线程，撤销路径另用 wm_ctl_revoke。gfx_view 增加从未绑定、已绑定、已撤销三态。服务 ioctl 从 `gfx_ioctl_file()` 进入。

- [ ] 在 `test_gfx_input.c` 新增 `test_control_owner`，使用真实 fb_state 和 gfx ioctl。在该用例初始化时调用 gfx_init()，用夹具提供成功发布的 devfs 边界，断言普通 GFX_ACQUIRE 的 view 绑定返回 EACCES。释放后用 g_user_page 传 `gfx_acquire_req_t`，置 flags 为 GFX_ACQUIRE_FLAG_COMPOSITOR、reserved 为 0，调用 GFX_ACQUIRE_EX，断言绑定成功、重复 EBUSY。分别触发 release、detach、布局提交、后端失效和显式解绑，断言未完成请求 ENODEV、旧 fd 持续 HUP、重绑旧 view 被拒绝、新 view 可用。测试原 input lease 与 WM 控制独立。
- [ ] 在 `test_wm_control.c` 新增 `test_control_poll`，覆盖空队列注册→提交唤醒→TAKE→队列清空，以及撤销唤醒与普通 gfx 原就绪掩码。验证未完成第一件时第二件不会引发服务忙循环。按 `kernel/fs/kqueue.c` 的 HUP 转换验证 EV_EOF。
- [ ] 运行 `make regen-test-catalog` 和 `make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES="test_wm_control test_gfx_input test_gfx_device test_kqueue_poll_suite"`，确认 BIND 和 poll 行为缺失。
- [ ] 在 `gfx_init()` 初始化控制队列，任务 4 接入节点发布后由发布结果控制 BIND。由 `fb_wm_bind()` 在 display_state_lock 下检查 owner、compositor、mode 和后端，按 display_state_lock → 控制锁进入绑定。独立于输入租约，在 `fb_mark_failed()`、`fb_commit_layout_locked()`、`fb_owner_release()`、`fb_owner_detach()` 的实际失效点撤销，不持有失效 view 引用。显式解绑先验证服务线程。所有状态读写使用同一锁序。
- [ ] 由 gfx 的 `poll_file` 调用 `wm_ctl_poll()`。仅当队首可取时返回 POLLIN|POLLRDNORM，空队列或正在执行时在控制锁下登记 poll_wait。提交、可取性恢复或撤销时按 `input_route.c` 的唤醒模式处理等待链。曾绑定 view 撤销后返回 POLLHUP。未绑定的普通 view 保留 devfs 默认掩码。
- [ ] 在宿主构建中为真实控制测试链接生产实现。在 gfx-input 组单独编译 wm_control.c，使用 fb_resolution_runtime.h 的任务与锁布局，补充 tgid、task_tgid、等待队列、信号、时钟、定时器、调度及用户访问替身。沿用真实 gfx 和 fb_state 对象，避免跨夹具传递不同布局的 task_struct。任务 4 的发布调用在该组用 devfs_register_path 与 devfs_unregister_path 替身记录节点注册，实际 devfs 连通性由 test_wm_control 验证。其他隔离 gfx、fb_state 夹具按现有 input_route 弱引用模式处理缺失依赖，仅限 OS01_HOST_TEST。检查所有直接链接 gfx、fb_state 的组。重跑上述四个测试，确认所有权和 kqueue 回归通过。提交 `feat(gfx): bind control service to compositor ownership`。

## 任务 4　设备文件、快照和 syscall 边界

**文件** 修改 `kernel/include/fs/devfs.h`、`kernel/fs/{devfs,file}.c`、`kernel/syscall/sys_fs.c`、`kernel/driver/{wm_control,gfx}.c`、`kernel/include/driver/wm_control.h`、`hosttests/include/fs/devfs.h`、`hosttests/cases/test_wm_control.c`、`hosttests/mk/{display,gui}.mk`、`hosttests/cases/test_gfx_input.c`。

**接口** `int (*open_flags)(const char *path, int flags, struct file **out_file)`，`int wm_ctl_publish(void)`，`bool wm_ctl_is_file(const struct file *f)`。以专用 file_ops 指针判断节点，两个 devfs_ops 各自选择节点种类。私有状态记录 epoch、类型、快照长度、游标与缓存。

- [ ] 新增 `test_control_open`、`test_control_snapshot`、`test_control_write`。用真实 devfs、file 分派和模拟 WM 回复。断言未绑定 ENODEV，O_CREAT|O_TRUNC 无副作用，O_APPEND 和非法访问模式 EINVAL，读写方向 EBADF。以 1、2、余量分段读取，中途替换剪贴板并 dup，核对两 fd 共享原快照和 EOF，新打开读到新值。用户复制出错不推进游标。旧 fd 换代后 ENODEV。非阻塞锁竞争和首次取快照 EAGAIN，已有快照仍可读。
- [ ] 验证 0 字节空指针、32/33、3840/3841、跨页 EFAULT、第二节点注册失败回滚、清空 ioctl 与未知命令。超长、错误方向和复制故障时断言请求数不增加。通过测试夹具记录最终释放次数，dup 最后一次关闭才释放状态。
- [ ] 运行 `make regen-test-catalog` 和 `make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES="test_wm_control test_vfs_devfs_suite test_file_lifecycle_suite test_gfx_device test_gfx_input"`，确认新节点缺失。
- [ ] 在 devfs_open_node 优先调用 open_flags，沿用旧 open 的成功和失败回收规则。由 gfx_init 发布 `wm/resize`、`wm/clipboard`，只回滚本次注册项。发布失败时记录 log_err，拒绝绑定。按任务 2 的代次保护检查 open 和提交，禁止跨服务转交。
- [ ] 实现自定义 file_ops 的 read、write、ioctl、poll。仅对控制节点提前分派零长度 I/O。按 pos_lock 串行化，非阻塞时 trylock，首次 GET 缓存结果，复制成功后推进游标。写入先检查上限再整段复制，提交成功返回原长度。用 devfs release_file 回收，避免重复释放。poll 只报告允许方向，代次失效 HUP。
- [ ] 在 sys_fs 中为控制节点处理 writev、lseek、F_SETFL。sys_open_at 在 fd_alloc 成功后，对带 O_CLOEXEC 的控制 fd 设置 FD_CLOEXEC，验证 F_GETFD。当前内核的 exec 关闭行为不作为服务撤销条件。多段非空 writev 在循环前返回 EINVAL，单段走正常 fd_write。lseek 固定引用后拒绝 ESPIPE，所有出口配对释放。F_SETFL 拒绝 O_APPEND，O_NONBLOCK 立即生效。补齐用户态真实 syscall 检查见任务 8。
- [ ] 重跑五个宿主测试，执行 `make PROFILE=x86_64-clang kernel.bin` 和 `make PROFILE=aarch64-clang kernel`。确认生产链接与两架构编译通过。提交 `feat(devfs): expose atomic WM control nodes`。

## 任务 5　WM 业务分派

**文件** 新建 `user/wm/wm_control.[ch]`，修改 `user/wm/{wm_scene,wm_server}.[ch]`、`user/wm/app.mk`、`hosttests/mk/wm.mk`、`hosttests/cases/test_wm_suite.c`。

**接口** `void wm_control_dispatch(wm_server_t *srv, wm_ctl_msg_t *msg)` 原地回复。新增 `int wm_server_control_resize(wm_server_t *srv, uint32_t width, uint32_t height)`，`void wm_server_replace_clipboard(wm_server_t *srv, const uint8_t *data, uint32_t len, uint32_t source)`。source 为 UINT32_MAX 时通知全部合格客户端。场景提供 `void wm_scene_resize_limits(const wm_scene_t *scene, const wm_window_t *win, uint32_t *max_w, uint32_t *max_h)` 和 `uint32_t wm_scene_next_serial(wm_scene_t *scene)`。

- [ ] 在 compositor 组新增 `test_control_resize` 及 `test_control_queue_failure`。用真实 server fixture 设置两个窗口，切换焦点后执行请求，解码目标队列中的 CONFIGURE。断言状态 ACTIVATED、非零 serial、正确 surface_id、另一队列无新增帧。读回旧尺寸，提交新缓冲后再读新值。已有 pending serial 时请求当前尺寸，断言仍发一帧且新 serial 替代旧值。读写均断言无焦点或未映射 ENOENT，TCP、非 NORMAL、无装饰或不可缩放 EOPNOTSUPP，连接关闭 EPIPE。写入时抓取或拖动 EBUSY，队列满 EAGAIN，编码失败 EIO。失败保持原 pending serial。
- [ ] 新增 `test_control_syntax`，覆盖 `96 64`、`640 400\n`、工作区边界和 4096×4096 单槽上限。拒绝 `0 1`、`+96 64`、`096 64`、双空格、NUL、额外 LF、溢出、尺寸 95×64、4096×4097。断言语法 EINVAL、越界 ERANGE，最大值测试使用足够大的模拟工作区。
- [ ] 新增 `test_control_clipboard`，经 IPC SET 后节点 GET，经节点 SET 后 IPC GET，比较精确字节、MIME、generation、通知对象和次数。验证空清除、3840 字节、重复写入、回绕至 1、断开来源后仍可读。核对未协商能力的连接不收通知。
- [ ] 执行 `make regen-test-catalog` 和 `make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES="test_wm_suite test_wm_tcp"`，确认分派接口缺失。
- [ ] 抽取拖拽边界和 serial 分配函数。解析以 len 为界，先校验格式再用溢出检测转换。读写复用资格判定，写入额外检查交互和单槽上限。通过生成的 encoder 和目标协商版本发最终 CONFIGURE，检查容量后直接入队，禁止走满队列时会断开客户端的路径，最后更新 pending serial。保持拖拽和慢客户端的原处理。
- [ ] 抽取剪贴板替换函数，保持 IPC 源排除规则。控制 GET 仅复制快照。回复清零未用字段并保留 epoch、id、op。将 wm_control.c 加入 app.mk 与 wm-suite 链接。更新 `gui.wm.compositor` 场景，重跑两个宿主套件和 `make check-wm-proto`。提交 `feat(wm): handle focused resize and shared clipboard controls`。

## 任务 6　服务事件循环

**文件** 修改 `libgfx/{gfx.h,gfx.c}`、`user/wm/{wm_main.c,wm_control.[ch]}`、`hosttests/cases/{test_gfx_libgfx_suite,test_wm_suite}.c`、`hosttests/mk/wm.mk`。

**接口** `int gfx_get_fd(const gfx_handle_t *h)` 返回借用 fd，空句柄返回 -1 并设置 EINVAL。 `int wm_control_drain(wm_server_t *srv, int fd)` 返回 0 或 -1，errno 保留失败原因。所有无参数 ioctl 显式传 `(uint64_t)0`，结构参数传 `(uint64_t)(uintptr_t)&msg`，符合 libc 的 varargs 读取。

- [ ] 新增 `test_gfx_borrowed_fd`、`test_control_drain`，验证借用 fd 不增加关闭次数、每轮至多 8 条、EAGAIN 正常结束、过期回复被丢弃、服务失效终止。使用宿主 ioctl 替身，断言操作顺序及请求 id。
- [ ] 运行 `make regen-test-catalog` 和 `make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES="test_gfx_libgfx_suite test_wm_suite"`，确认入口缺失。
- [ ] 实现 fd 访问函数。WM 在启动阶段用 F_SETFD 设置 FD_CLOEXEC，不依赖 exec 自动关闭，绑定后注册独立 `WM_UDATA_CONTROL`，将 init_ev 扩至 7，检查事件数组容量。初始注册成功才发布 ready。用静态消息缓冲循环 TAKE、dispatch、REPLY。遇到 TAKE ESTALE 丢弃输出，遇到 REPLY ESTALE 继续取件。处理控制 fd 的 EV_EOF、EV_ERROR 和不可恢复错误，走统一释放路径。先解绑再关闭 kqueue 和 gfx。
- [ ] 重跑测试，执行 `make PROFILE=x86_64-clang user`、`make PROFILE=aarch64-clang user`，核对两架构 wm.elf 及 libgfx 导出。提交 `feat(wm): serve control transactions from kqueue`。

## 任务 7　流式剪贴板与镜像

**文件** 新建 `user/wmclip/{app.mk,main.c}`，修改 `config/packages/desktop/recipe.json`、`qemutests/terminal_wm_e2e.py`、`config/test-scenarios.json`。现有 `user/apps.mk` 自动发现目录，`config/rootfs.mk` 自动包含 testd 应用。

**接口** `int main(int argc, char **argv)`。无参数聚合 stdin，`--clear` 清空，其他参数返回非零。只在读取成功后打开设备。

- [ ] 在终端双窗口启动后增加 `term_wm_control_stream`，先用 `printf '%s' 'ash-direct' > /dev/wm/clipboard`，断言 rc=0、读回恰好 10 字节且无 LF。再用 `_run_cmd_with_rc` 经 ash 向 wmclip 的 stdin 分段写入，比较 `cat /dev/wm/clipboard` 与原始文件。验证 3840 字节成功，3841 字节失败且旧内容保留，读错误不提交，空输入和 --clear 清空。核对 clip_gen 只在成功时增加一次。
- [ ] 运行 `make PROFILE=x86_64-clang test-qemu SUITE=terminal-wm`，确认失败原因是缺少 /bin/wmclip。
- [ ] 读至 EOF 或 3841 字节，处理 EINTR，超长退出。一次 write 提交非空内容，空输入或 --clear 发 WM_CTL_CLEAR。失败输出 errno，禁止盲目重试写入。将 artifact/wmclip.elf 以 0755 纳入 desktop 包。
- [ ] 更新 `gui.terminal.wm_e2e`，执行 `make regen-test-catalog`，重跑终端套件并检查 testd 内实际命令。另用 `make PROFILE=x86_64-clang IMAGE_SET=desktop image` 验证发布路径。提交 `feat(wm): add bounded clipboard stream command`。

## 任务 8　双架构 shell 与编辑器验收

**文件** 修改 `qemutests/{wm_e2e_test,terminal_wm_e2e}.py`、`config/test-scenarios.json`。新增 testd 专用 `user/test_wm_control.c`，在 `user/apps.mk` 依 OS01_TESTD 过滤。复用现有 probe、QMP、RunReport 及临时目录。

**接口** `/bin/test_wm_control` 模式 `fd` 检查真实 syscall，`restart` 持有旧 fd 并通过测试临时文件同步重启，`absent` 验证无服务。每个模式返回 0 才通过，失败输出具体 errno 和断言名。

- [ ] 在 WM E2E 新增 `wm_control_lifecycle`。独立 socket、probe 和 PID，先 absent，再启动 WM，等待 ready 后运行 fd。验证 writev 多段拒绝、单段完整提交、零长度、lseek、F_SETFL、O_CLOEXEC 与 F_GETFD、dup、读取快照和超长错误。以握手文件确认 restart 已打开旧 fd 后杀掉 WM，等待退出，启动新 WM 后核对旧 fd ENODEV 和新 fd 正常。限时清理残余进程、套接字和同步文件。
- [ ] 在 `_run_wm_layer_focus_and_clip()` 的独立 NORMAL demo 场景新增 `wm_control_resize`。在 LyNorm 获焦、LyOv 启动前记录初始尺寸和 configure 计数，使用 `echo '320 200' > /dev/wm/resize`。轮询目标 probe 与 WM 内容矩形，断言仅焦点窗口变更，读回 `320 200`。非法输入、越界和弹窗获取焦点时检查失败及尺寸不变。在 LyOv 获焦后检查拒绝，待焦点回归 LyNorm 后恢复初始尺寸。沿用原层叠、壁纸和 viewer 回归。
- [ ] 在 TermB 关闭前完成双窗口验收，并保留后续持久化检查所需的原剪贴板内容。拆为以下步骤，记录 `term_wm_control_editor` 的独立结果。
- [ ] 在双窗口已映射、原 stage 5 复制前，用 QMP 在 TermA 执行 ash 脚本，向剪贴板写入精确多行文本。切到 TermB，确认焦点后启动接收脚本，按 Ctrl+Shift+V 并核对粘贴文件和计数增量。用 OSC 52 写入后，从节点读回精确字节。让原 stage 5 重新设置 WB2_CLIP_OK，保留断连检查。
- [ ] 在 TermA 的 PTY 中运行 `/bin/dte -c`，用独立临时文件准备 spec 的 /tmp/notes.txt，删除旧输出，再按 spec 的两个剪贴板 exec 命令和 open 命令分别传入 -c，最后追加 `-c 'quit -f'`。用独立脚本文件传递引号，禁止 dte 缓冲区管道。核对编辑器退出码、节点实际内容、输出文件与原文件逐字节一致。使用大于 512 字节的样本验证跨管道容量的文件传输，且总长不超过 3840 字节。
- [ ] 在 TermB 启动后台脚本，等待本轮独立触发文件后执行 `/bin/dte -c` 的 resize 命令及 `-c 'quit -f'`，记录退出码。切回 TermA，运行独立的 `--winch-probe`，等 ready 和 WM focused 同时确认 TermA 后由 testd 创建触发文件。等待 TermA 的 resize_count 增长、内容尺寸变为 640×400、PTY 行列和像素与终端 probe 一致，TermB 尺寸保持原值。核对实际节点读回。清理探针和后台任务，按相同流程复原原尺寸及焦点，避免干扰后续拖拽、复制、关闭、滚动与 tcc 场景。
- [ ] 运行 `make PROFILE=x86_64-clang test-qemu SUITE=wm` 和 `make PROFILE=x86_64-clang test-qemu SUITE=terminal-wm`，用状态和退出码定位失败，补齐夹具与实现缺陷。所有新增 case 按既有 outcomes 记录，超时走 _fail。将新增断言写入 `gui.wm.e2e`、`gui.terminal.wm_e2e`。执行 `make regen-test-catalog`、`make check-scenarios`、`make check-test-catalog`。提交 `test(wm): exercise shell and editor controls in QEMU`。

## 任务 9　交付与门禁

**文件** 更新 `docs/gui/gui.md`、`docs/testing/suites.md`。验证通过后更新 `docs/roadmap.md`、`docs/changelog.md`，新增 `docs/superpowers/reports/YYYY-MM-DD-osref-2-wm-control.md`，日期取实施日。

- [ ] 写出节点语法、单次写入边界、wmclip 流输入和清空、dte exec 用法、超时后读回、权限范围、实际提交与成功入队的区别。更新两套 E2E 覆盖说明。
- [ ] 在根目录执行以下命令，逐条确认退出码为 0。核对生成目录、静态审计、ABI 和 IDL 一致性。

```sh
make PROFILE=x86_64-clang lib
make PROFILE=x86_64-clang test-host
make PROFILE=x86_64-clang test-static
make PROFILE=aarch64-clang test-static
make check-wm-proto
make check-scenarios
make check-test-catalog
git diff --check
```

- [ ] 执行以下矩阵，每组均验证 SMP=1/2、所有新增 case、原有壁纸、焦点、远程 viewer 和终端场景。按 RunReport 与串口日志核对架构、镜像变体和退出状态。lockdep 组检查 `[lockdep] VIOLATION`、panic 和异常退出，任何命中视为失败。aarch64 目标直接调用 test-aarch64-*，按其实际 IMAGE_SET_ROOT 核对镜像。

```sh
for lockdep in 0 1; do
    make PROFILE=x86_64-clang KERNEL_LOCKDEP="$lockdep" test-qemu SUITE=wm || exit 1
    make PROFILE=x86_64-clang KERNEL_LOCKDEP="$lockdep" test-qemu SUITE=terminal-wm || exit 1
    make PROFILE=aarch64-clang KERNEL_LOCKDEP="$lockdep" test-aarch64-wm || exit 1
    make PROFILE=aarch64-clang KERNEL_LOCKDEP="$lockdep" test-aarch64-terminal-wm || exit 1
done
```

- [ ] 将实际命令、结果、日志路径、失败和复测结果写入报告。全部通过后更新路线图中 OSREF-2 行、汇总计数、推进顺序和变更记录，保留其他方向。重新执行 `git diff --check` 和 `make check-test-catalog`，提交 `docs(wm): record control nodes and dual-architecture validation`。
