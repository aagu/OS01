# UDM 生产接线与驱动迁移规范

对应 [ARCH-9 二期后续](../../../docs/roadmap.md#udm-生产接线与驱动迁移arch-9-二期后续)。基于 `feat/udm` 的 `3b20013e`，延续 [UDM-1..4](../../../docs/driver/driver.md)。

## 目标与交付范围

让真实设备进入 UDM，使用现有启动和驱动入口，保持 x86_64 与 aarch64 的根盘选择、设备名、I/O 和回退行为。交付 PCI 枚举与资源、根盘诊断、三条总线的首批生产驱动迁移，以及受控的运行时拔出。首批范围选择 Q8B/RPi5 板载 xHCI、xHCI Boot HID 和 VirtIO MMIO 块设备。其余 PCI 驱动保留 ARCH-9 匹配，VirtIO PCI、USB MSC 与根盘热拔出、运行时插入/重绑、手工触发卸载、ACPI S3 硬件使能均留待后续。

采纳渐进接管：实例得到 UDM 身份，首批驱动由对应的总线真正驱动 probe，已有传输和 I/O 实现继续承担各自职责。仅做事后镜像虽容易保住启动，但不能验证总线绑定和发布所有权。整体切换会同时改变 USB 根盘、各架构网卡和控制台的生命周期，回归定位代价过大。

## PCI 枚举和 BAR

- `pci` 总线用每个已枚举 `pci_device` 内嵌的 `dev` 注册一次，完整 domain:BDF 作身份，保留失败/未绑定状态和 BDF 观测。现有 PCI 链表及索引是旧调用方的视图，PCI 层保持对象常驻并在 UDM 注册期间持有独立所有权。继续用 `.pci_drivers` 的匹配、分级与 probe；Inspect 读取 PCI 选中的驱动名。启动汇总按 PCI 枚举对象计一次，UDM 汇总按实际注册对象计一次。
- 在启动枚举、设备绑定前探测 Type 0 的六个和 Type 1 的两个标准 BAR，跳过 ROM 和桥的转发窗口。生产映射的已分配 BAR 用原始寄存器判定类型，按宽度读取全 1 写入后的地址掩码、恢复原值，验证非零、连续、幂次、对齐，以及边界无溢出；64 位两半一起处理，upper 槽永不成为独立资源。使用实现宽度处理 16 位/32 位 I/O 掩码。无分配地址的 BAR 不发布，本批不分配地址。
- 保存 Command，写低 16 位且高 16 位写零以保护 Status 的 W1C 位，暂关 I/O 和 Memory Decode；仅在后端明确授权该启动路径、BDF 可访问且初始 Bus Master Enable 为 0 时允许写探测。首批授权 x86 CF8 与 aarch64 QEMU virt 的原生可写 ECAM；aarch64 真机交接、白名单受限路径以及 BME 已开的设备走只读分支。不得为获取大小主动清 BME；禁止用 write32 返回 0 或位于 allowlist 推断可探测。关闭解码后读回确认 I/O 和 Memory Decode 都清零，再写 BAR；不能确认时禁止写 BAR，并按下述恢复规则处理 Command。BAR 原值全部恢复并确认后才恢复 Command。一次探测禁止与本内核配置写或驱动 probe 交错。探测报错后仍走恢复路径，能确认恢复则隔离单个错误窗口并记录原因；不能确认恢复则保留关闭解码的状态并走 `DEVICE_UNSAFE` 停机。命令恢复必须读回核对低 16 位；已写 BAR 恢复则按原始 BAR 可读值核对，包括 upper dword。恢复失败立即停止后续枚举和 probe；扫描层须显式透传正值 `DEVICE_UNSAFE`。根级配置访问故障在完成可行的恢复后保留现有根级错误语义和具体 errno。
- 对已知大小以整个窗口调用架构翻译，资源使用 CPU 地址、精确长度及对应 PIO/MMIO、64 位和预取属性。`pci_bar_window()` 同时验证请求落在已知 BAR 窗口内及原有平台约束。只读分支只接受平台已取得且按 BDF/BAR 验证的真实尺寸，缺少该数据时以 `size=0` 表示未知，不发布资源，保持已有受后端约束的映射行为。失败窗口与未知大小分别表示，失败窗口不能用未知大小路径访问。
- UDM 容量耗尽时 PCI 保留已有枚举、绑定、根盘和 `/dev/pci` 行为，记录 `pci_omitted=N`，Inspect 明示不完整。128 个 UDM 槽中为首批生产非 PCI 对象预留 16 个（上界为 RP1 两实例、Q8B 一实例、VirtIO 块四实例、HID 两接口）；PCI 超过 112 只影响 UDM 可见性。如果 HID 父 PCI 对象因容量缺席，接口以独立根登记，发布控制器 BDF 身份供关联。已注册对象保留稳定身份，重复启动入口不重复 sizing、绑定、注册或发布。

## 根盘诊断

- 保留 `fs_boot_mounts()` 的 profile + ESP GUID、无 profile 的 GUID、无身份的 first-disk/GPT 与整盘 FAT32 分支。数据来自实际决策，source 分别为 `profile-guid`、`firmware-guid`、`first-disk`，无有效选择策略时为 `none`。候选数为当前分支筛选后的 `BLOCK_DISK` 数，排除分区；尚未扫描记 0。disk 在唯一确定后填写，part 在知道将要挂载的设备后填写，整盘挂载时两者用同一个名字。
- 启动协调器在总线工作前记录 `bus_enum`；文件系统在块节点发布前记录 `block_register`，进入选择记 `root_match`，仅根挂载成功标 `mounted`、清零 err。失败保留最近阶段、已知数据及原 rc。GUID 歧义时不填写 disk/part；唯一匹配后发布或挂载失败保留已知身份。可选 `/boot` 失败继续走现有警告。
- `boot_failure_stop()` 的串口路径在原 FATAL 标记之后用 `log_err` 附同格式的 `root_diag` 单行，覆盖设备启动、devfs 与根挂载失败；保留 `device_fail_unsafe()` 原 panic 路径和原 reason，并在 panic 前用同一 formatter 输出诊断。早于初始化时使用零值状态，不扫描设备树、不分配、不等待锁；致命设备探测路径也写出最后阶段和真实 errno。正常态 `/proc/devices` 用同一格式。保留 `Version: 1`、摘要及原有字段，向后兼容增加省略标记；根诊断置于设备行之前。处理当前 4096 字节限制，通过已有 procfs 每文件快照钩子，让所有已注册设备与资源能在一次打开后分段读完。堆上复制元数据，单份文本上限 256 KiB（含 NUL），把行长和缩进计入上限；异常超限输出完整行和 `truncated=1`。直接 vnode 读仍可用，每次取新快照。非 VFS 和不链接 UDM 的配置照常构建。

## 首批总线绑定与节点所有权

| 总线 | 真实实例 | 绑定及发布 |
| --- | --- | --- |
| platform | aarch64 RPi5 `rp1-xhci`、Q8B `q8b-xhci` | 复用各自已验证的启动 profile/资源路由，每个 prepared RP1 控制器和唯一通过 profile gate 的 Q8B 控制器登记 platform 实例，只有匹配的描述符调用现有控制器接管逻辑。保留 profile、映射、IRQ、DMA 与 PCI 前端准入；普通 attach 错写入对应 UDM 设备，板级 optional wrapper 仍按既有语义允许 USB MSC 继续，unsafe 保留原致命路径。 |
| usb | xHCI Boot HID 键盘/鼠标接口 | 填实 slot、接口描述与父控制器，以 class=03/subclass=01/protocol=01 或 02 匹配。以同 slot 的候选组为单位保留现有优先级和回滚，失败接口不可留下 bound。类为 input，接口用 `DEV_NODE_NONE`。共享 `/dev/keyboard`、`/dev/mouse` 和 USB 枚举属性由原所有者发布。 |
| virtio | aarch64 VirtIO MMIO 块设备 | 扫描现有可用槽为非零设备 ID 的块实例，使用真实 MMIO transport adapter 与 `VIRTIO_DEV_BLK` 描述符调用块 probe。adapter 实际负责读/提交 features、读/写 status、reset、读块容量 config 和 notify；MMIO 队列、DMA、IRQ 与现有块 I/O 继续由相应代码负责。仅块设备注册成功返回 probe 0；空槽和非块槽不建实例，原可跳过的设备拒绝/协商失败在 UDM 中记未绑定或失败，wrapper 继续扫描，原致命错误停止。保留现有 legacy/modern 协商和容量校验。以 `device_class_bind_node()` 发布实际注册的整盘路径；GPT 分区和未迁移磁盘继续走原 devfs 路径。 |

- STORAGE 即 Phase 6；首批入口显式依赖同阶段的 `device-boot` 再做本实例的匹配、绑定，保持已有 USB MSC 依赖边，并让 aarch64 HID 等待 RP1 和 Q8B 各自的入口结束。确认各构建变体只声明实际链接的依赖。缺位按原无设备结果处理；探测由一个入口执行一次。容量/内存等 UDM 元数据错误若发生在触碰硬件之前，记录遗漏且由同一底层 probe 保留引导功能，不冒充 UDM 绑定；真实 probe 失败不绕回旧路径再探测。
- class core 在 devfs 挂载成功后发布，之后支持即时发布。原有发布者只跳过有明确 class 所有权的同一个块对象。重试不替换已发布节点。陌生路径冲突返回 `-EEXIST`，单项失败不阻塞其他延迟节点，失败发布不显示为 published。whole disk 有 class 所有权后由 class 处理失败与重试，旧批量入口继续记录发布错误但不能抢占；只有从未获得 class 所有权的兼容实例走旧路径。根挂载仍以块注册表为准。整盘节点和块对象保持启动期常驻；本批没有可拔出的 class devfs 节点。保留 devfs 路径、操作、权限和 `/dev` 发布次序中影响 ABI 的部分。

## 并发与运行时拔出

- 用架构中立 IRQ-save 自旋锁保护注册表、ID、父子拓扑和用于 Inspect/opens 的状态。注册项持引用，子持父引用；退出锁后执行最后一次 put。静态 bus/driver/class 描述符发布后不可变，本批运行时不撤销描述符。运行时遍历拿引用并在锁外调用回调，Inspect 复制同一代拓扑与可变元数据后才格式化；禁止在 registry 锁内运行驱动、类、VFS、PM 回调、日志和可能阻塞的操作。声明锁序并覆盖 class slots 与发布完成状态。公开 lookup 的运行期所有权明确交给调用者。
- PM 的 `s_pm_log` 由完整 PM 事务独占，覆盖回滚；和拓扑移除互斥，跨回调用短锁保护显式事务门，争用返回 `-EBUSY`。挂起完成后直到相应恢复完成，包含非 ACTIVE 节点的子树保持不可拔出；硬件操作在自旋锁之外。回滚顺序、引用与独立的操作边界须可测试。树快照不完整须在修改之前报错，不能静默跳过深层后代或溢出 rollback log。
- 运行时第一条生产拔出是既有 xHCI Boot HID 退役。IRQ 只提交原有事件/状态，由现有 BSP worker 或已证明可睡眠的退役路径处理。先停该接口的提交并按既有规则退役传输；离开 controller `io_lock` 和输入锁后调用 UDM。维持一次性键/鼠标释放；只移除触发退役的 HID 接口及其自身子树；controller、hub、MSC、共享输入和并存接口不由该动作撤销。幂等撤销 UDM 接口，且先向整个目标子树发布 removing 再自底向上撤销。与 PM 争用时保留待办引用并重试，worker 即使没有 active HID 也先处理待办；稳定身份加引用避免重复或过期事件作用于其他设备。
- 通过同一生命周期门线性化 opens 与 removing，新访问失败 `-ENODEV`，挂起时 `-EAGAIN`。已有引用可放回，移除后不能进硬件；HID 软件 ring 退役不证明 DMA 已停止；ring/DMA 仍由原 slot/controller 持有，只有其原有 quiescence 证明允许回收，不能确认时保留 quarantine/retained owner；最后一个引用释放前不回收 backing。HID 首批为内部接口，独立类节点的 devfs unlink 与 VFS open/release 接线留待需要可拔出的实际节点时交付。禁止将承载已挂载文件系统的设备交给拔出入口。

## 验收

- 宿主测试覆盖 BAR 类型、掩码、边界/翻译、W1C、注入错误后的状态恢复、禁止写的后端、注册容量与重复调用；验证原 PCI probe 只一次和失败归因。根盘夹具覆盖无盘、GUID 歧义、profile 过滤、整盘 FAT32、ext2 成功与失败、`/boot` 非致命。
- 宿主测试覆盖三个总线的实际适配入口、boot phase 顺序、class 延迟/即时发布、冲突及重试、HID 组回滚、共享输入 ABI。确定性并发夹具交错 Inspect、remove/PM、open/release；核对回滚顺序、遗留 DMA 的隔离及重试后恰好一次拔出。
- x86_64 产品 QEMU 核对 `/proc/devices` 实际 BDF/资源、AHCI 与 USB 根盘、失败串口记录和键鼠退役；aarch64 QEMU 核对 VirtIO MMIO 根盘及节点、PCI/USB 根盘回归。使用 QMP 现有 USB HID 拔出场景验证对应接口记录消失，存活实例、共享输入和根盘仍可访问。保留无设备负向控制。现有 host/static、boot-failure、driver-model、USB boot/HID 套件与 aarch64 PCIe、USB boot 复验纳入实现计划。
- RPi5、Q8B 分别以 [USB 真机引导资格](../../../docs/driver/aarch64-usb-boot-qualification.md) 的实际 profile 验证 xHCI、UDM 条目、串口与 USB 根盘；无板时明确记录待验，QEMU 证据只用于其覆盖的路径。实现落地之后同步现行驱动文档和路线图状态。
