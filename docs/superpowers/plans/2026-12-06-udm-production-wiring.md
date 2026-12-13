# UDM 生产接线与驱动迁移实施计划

> 实现时使用 superpowers:subagent-driven-development 或 superpowers:executing-plans 逐项执行。每项先验证新增断言能区分旧行为，再实现并复验。

**目标**　让 UDM 管理 PCI 枚举对象和首批 platform、USB、VirtIO 驱动，提供真实根盘诊断与受控的 HID 运行时拔出。

**架构**　沿用 ARCH-9 PCI 匹配与 STORAGE 子系统编排，UDM 持有设备身份、拓扑及发布状态。复用现有 transport、块 I/O 和 HID worker。

**技术栈**　OS01 C 内核、CF8/ECAM、devfs/procfs、宿主 C 夹具、QEMU/QMP。

**Spec**　[UDM 生产接线与驱动迁移规范](../specs/2026-12-06-udm-production-wiring-design.md)，评审通过版 SHA-256 为 `cff2e428a3be278b11266639aae3a720fdaca03169cc7d93bac53f55ee7e0297`。

## 全局约束

- 在 `/home/aagu/OS01/.worktrees/udm` 的 `feat/udm` 上按任务顺序实现。保持双架构、现有启动顺序、根盘策略、设备名、I/O 和错误等级。架构边界遵循 [AGENTS.md](../../../AGENTS.md)。
- `DEVICE_MAX_DEVICES=128`，其中 16 槽留给首批生产非 PCI 对象。输出保留 `Version: 1`；设备快照文本上限 256 KiB 含 NUL。
- sizing 仅用于后端明确授权、BDF 可访问且初始 BME 为 0 的启动枚举。aarch64 真机交接和白名单受限路径走只读。现有 block/GPT、PCI/USB 的用户态枚举 ABI 继续可用。
- IRQ 只传事件。首批运行时拔出只接 xHCI Boot HID 内部接口，USB MSC、根盘与独立 class devfs 节点不进入拔出入口。维持现有 DMA 隔离和生命周期。
- 优先扩展已注册宿主夹具。新增 C 测试文件使用 `@os01-test` 元数据和 link group，在 `config/test-scenarios.json` 登记，执行 `make regen-test-catalog` 并提交生成物。
- 本计划中的提交点用于实现时分批审查。每项只暂存该项列出的实现、夹具和必要的生成物，先检查 `git diff --check`。

## 评审重点

| 失效场景 | 所属任务及预期 |
| --- | --- |
| remove 回调期间查询、竞争 PM 事务或释放最后一个引用 | 任务 1，引用稳定，复入不死锁，争用返回 `-EBUSY` |
| BAR upper half 写入失败或 backend 返回成功但没有修改 Command | 任务 2，验证实际关闭解码、完整恢复或停止继续 probe |
| 根匹配失败后还未初始化 procfs，或一次 read 只能读到设备树前部 | 任务 3，串口保留原失败及快照，重复读取有稳定边界 |
| class 发布发生真实重名、virtio 拒绝 FEATURES_OK 或无板启动 | 任务 4/5，保留原回退/错误等级，无幽灵 bound 或节点 |
| 最后一个活动 HID 退役时 PM 挡住拔出 | 任务 6，受控重试仍前进，持引用，无重复 release 或 DMA 回收 |

## 任务 1 — UDM 注册表、生命周期与 PM 事务

**文件**　`kernel/device/{core,pm,class}.c`、`kernel/include/device/{device,pm,class}.h`、`hosttests/cases/test_udm_{core,hotplug_pm,class_inspect}.c`、相关宿主锁替身及 `hosttests/mk/drivers.mk`。

**接口**　现有 `device_register()` 保留调用者在成功后把初始引用移交注册表的语义；需继续持有的生产调用者用 `device_get()` 独立持有。令现有 `struct device *device_find_by_name(const char *name)` 在锁内取引用，成功调用者须 put；同步更新全部调用点。提供 `int bus_bind_device(struct device *dev)`，只作用于已注册且 `DEV_DISCOVERED` 的一个实例，走其 `bus->match`，认领 `DEV_PROBING` 后锁外 probe，原样返回 probe errno。无匹配报 `-ENODEV`，同等级多匹配报 `-EEXIST`，已尝试绑定报 `-EALREADY`；普通失败保留其 errno，三条迁移均以该返回值决定原 wrapper 语义。保持旧 `bus_bind_all()` 的行为，不用它重扫目标实例。PM 与拔出共用 `int device_lifecycle_try_begin(void)` / `void device_lifecycle_end(void)` 的任务级事务门，门的标志由 registry IRQ-save 锁保护。

- [ ] 在 `test_udm_core` 测试已移除父节点拒绝新子、注册期间父引用计数、从遍历回调注销相邻对象及持引用查询后的延迟 release。用实际同步或通过宿主锁替身的可控 barrier 驱动交错，禁止以 sleep 猜时序。断言锁外回调能查询注册表。定向绑定验证只调用唯一匹配的 probe、单实例错误原样返回且第二次拒绝执行、并存实例未被触碰。结束后 `device_count()`、引用数和 release 次数正确。
- [ ] 在 `test_udm_hotplug_pm` 测试同时进入的 PM/拔出和 open/removing 交错。PM 回滚仅为已挂起的设备按逆序运行，第二事务得 `-EBUSY`；整棵待移除子树在第一个 remove 回调之前拒绝新 opens，挂起 opens 得 `-EAGAIN`；最后一个外部引用释放后 release 一次，quarantine 对象保留，深链超界报错且树状态原样。
- [ ] 运行 `make test-host-case HOST_TEST_BINARIES="test_udm_core test_udm_hotplug_pm test_udm_class_inspect"`。RED 必须来自缺接口或新增生命周期断言。
- [ ] 使用现有 arch spinlock 作 IRQ-save registry 锁，静态初始化须在 pre-slab 使用时有效。保护 ID、表与拓扑以及 lifecycle/class 状态；列出 PCI boot-only 的直接状态写与运行期写者的界线。注册/移除先做锁内状态提交，再做锁外 class/driver/release，回滚按对象身份，禁止回删当前数组的最后一项。通用遍历在锁内按单调注册序号保留本轮上限并逐个取引用，锁外回调并 put；跳过已删除的后续对象，本轮忽略新注册项。PM 事务门排除同步拓扑变更。Inspect 使用任务 3 的独立复制接口。class slots 如独立加锁，固定 registry→class 顺序，快照和回调不得反向加锁。
- [ ] 给 PM suspend/resume tree/all 与 hot unplug 加同一事务门；门覆盖回滚及所有退出路径。先校验深度/数量，再逐项推进。PM 非 ACTIVE 子树拔出返回 `-EBUSY`。状态机在锁内完成 open 获取、removing 标记和状态发布，驱动回调在锁外执行。删除从子到父，重复处理已移除目标为空操作。
- [ ] 重跑宿主命令和 `make test-static`，断言全过，提交 `fix(device): serialize registry and PM lifecycle`。

## 任务 2 — PCI BAR sizing 与真实对象注册

**文件**　`kernel/bus/pci/{core,bus}.c`、新增 `kernel/bus/pci/bar.c`、`kernel/include/{arch/pci.h,bus/pci/pci.h}`、`kernel/arch/{x86_64,aarch64}/bus/pci.c`、`kernel/arch/aarch64/{boot/main,driver/bochs_display}.c`、`kernel/Makefile`、`qemutests/aarch64_pcie_test.py`、PCI 与 UDM 夹具及其 `hosttests/mk/drivers.mk` 链接组。

**接口**　`struct pci_bar` 增加 `uint64_t size` 与 `bool prefetchable`。引入轻量 `struct pci_bdf { uint16_t domain; uint8_t bus, slot, fn; }`。共用无堆 helper `int pci_probe_bar_size(const struct pci_backend *backend, struct pci_bdf bdf, unsigned int index, enum pci_bar_kind kind, uint64_t *size, enum pci_error_scope *scope)`。输出 0 字节代表未授权/未知，负错误表示探测失败且原配置可证恢复，`DEVICE_UNSAFE` 表示无法确认恢复。提供 `unsigned int pci_udm_omitted_count(void)` 及只读 PCI driver name accessor 给 Inspect。

- [ ] 扩展 `test_pci_driver_model` 与 `test_aarch64_pcie_ecam` 的 cfg 模型，以状态机模拟真实全 1 写读掩码、W1C 和假成功，而非 RAM 回显。断言 PIO 16/32、MMIO32/64、prefetch、桥 BAR0/1 与下游枚举、跳过 upper/ROM、未分配地址、未知尺寸不产生资源、已知 0x1000 窗口边界 `offset=0xfff,len=1` 成功及 `len=2` 失败。断言全窗翻译失败、base/offset 溢出、非连续掩码、Command 假成功、64 位半写失败、根级错误、恢复失败的行为和写入顺序。扩展 `test_udm_buses` 验证唯一完整 BDF、112 的 PCI 注册上限、113 台时的遗漏数、PCI probe 对每个合格对象只跑一次及重复入口无新配置写。
- [ ] 运行 `make test-host-case HOST_TEST_BINARIES="test_pci_driver_model test_udm_buses test_aarch64_pcie_ecam"`。RED 是 BAR 顺序/窗口或 UDM 数量断言。
- [ ] 在 backend 增加带 BDF 的 `bool (*can_size_bar)(struct pci_bdf bdf)` 及可选已测尺寸 accessor。CF8 许可正常扫描目标。aarch64 仅允许 `dtb_is_qemu_virt()` 为真且未开启 BDF allowlist 的原生可写 ECAM；`dtb_init(bootctx)` 已在 `aarch64_pcie_prepare()` 之前，未知/无该 DTB 证据走只读。测试断言真机、未知 ECAM、allowlist 和 BME=1 都没有 sizing 写。helper 再检查初始 BME、关 I/O/MEM 并读回；保存原两半并按实际宽度探测、恢复和核对。Status W1C 高 16 位写零；恢复窗口未确认前不恢复 decode。使用 boot 枚举独占，不能出现后续配置写抢占未完成的事务。
- [ ] 让 aarch64 的 `pcie_prepare_bochs_bar0()` 使用同一 helper；将实际测出的 BAR 大小与 64 MiB 的早期映射上限分开，缓存尺寸的 BDF/index/原始基址，后续仅在配置值一致时复用。xHCI 早期的 0x4000 映射长度不能充作已测尺寸。移除 `driver/bochs_display.c` 的第二次写探测，让驱动消费 `pci_bar.size`，并区分测得的实际 BAR、已映射的 VRAM 最大长度、DISPI 报告容量。对于不准写或 BME 已开的 Bochs，若没有平台已测大小，保留已有 GOP 模式和映射，不借猜测的 BAR 尺寸扩映或接管 modeset；无 GOP 则保留现有无 framebuffer 路径。传递早期 sizing 的 `DEVICE_UNSAFE` 给 aarch64 接手处走原致命路径；可选无桥/普通准备失败保持旧行为。独立确认启动栈与 host 单链接组包含共享实现。
- [ ] 把 Type 0/1 的标准 BAR decode 走同一逻辑，用已知窗口全长做 CPU 翻译，保留低位 64→32 aperture 回退。未知尺寸用已有架构映射限制；失败窗口对驱动不可用。检查算术边界用减法，Address+len 不得回绕。修正扫描中的正值 unsafe 透传。遍历现有 PCI 对象填资源、注册内嵌 dev，并把真实 PCI 驱动名导给 Inspect，保留原 BDF 测试观测和 PCI tally。对容量失败为 SSH/磁盘等旧 probe 保留原路径，记 `pci_omitted`。
- [ ] 重跑宿主命令、`make test-qemu SUITE=driver-model`、`make PROFILE=aarch64-clang test-aarch64-pcie`，包括新增 `bochs-virt` 场景（`-device bochs-display`，不附 ramfb）。断言 PCI 的 MMIO64 BAR0 数值与早期映射匹配，串口出现 `[bochs-display] bound`，访客读取 `/dev/fb` 元数据且仍到 shell。对未授权/BME=1 用宿主夹具断言零 sizing 写、无虚构全窗且 GOP 保留。核对原错误注入仍有效及 ECAM 无设备时可启动，提交 `feat(pci): publish enumerated devices and sized BARs`。

## 任务 3 — 根盘诊断与可分段读取的 Inspect

**文件**　`kernel/fs/{boot,procfs,procfs_snap}.c`、`kernel/device/{boot,core,inspect}.c`、`kernel/include/{fs/procfs,device/device,device/inspect}.h`、`kernel/core/boot_failure.c`、`hosttests/cases/test_{boot_failure_mounts,boot_failure_log,udm_class_inspect,monitor_procfs}.c`、对应 test link groups、`qemutests/{boot_failure,test_boot_failure}.py`。

**接口**　沿用 `device_inspect_set_root_diag()`，增加 `size_t device_inspect_format_root_diag(char *buf, size_t cap, int64_t fatal_rc)`，`fatal_rc=0` 采用快照自身的错误，其余仅覆盖本行格式化的 err。在 core 提供 `int device_snapshot_copy(struct device_snapshot *out)`，调用者预分配可容纳 128 项的输出，core 在一次 registry 临界区内复制整代元数据和同代 class 状态。输出全为值、编号和定长或有稳定生命周期的名字。生产路径通过 `procfs_open_file()` / `procfs_read_file()` / `procfs_release_file()` 读单一快照。

- [ ] 在 mounts/log 夹具断言 `profile-guid` 的候选数排除分区与其他 profile，`firmware-guid` 的两盘同 GUID 为 `-EINVAL` 且名称为空，无盘保留 `-ENODEV`，错误 ESP 为 `-ENOENT`，整盘 FAT32 的 disk/part 同名。断言 ext2 注入失败保留 disk、已确定 part 与 `-EIO`，可选 /boot 挂载失败时 `mounted err=0`。日志夹具同时断言原 FATAL/raw rc 和新增同格式诊断。把 QEMU root 故障判定扩展为 FATAL 后跟 `root_match` 及相同错误，增加缺行/错值的 parser 反例。
- [ ] 在 Inspect/procfs 夹具造含 128 设备、每项 8 资源的树，并让产出的文本超过 4096 字节。断言最后一个设备及资源可读，逐段拼接等于同次打开的串，期间拔除一个设备，旧 fd 输出不变，新 fd 缺少该设备。缩短缓冲 fixture 应出现整行结尾的 `truncated=1`。断言失败分配无残留。
- [ ] 运行 `make test-host-case HOST_TEST_BINARIES="test_boot_failure_mounts test_boot_failure_log test_udm_class_inspect"`、`make test-monitor-host CASE=procfs` 及 `python3 -m unittest qemutests.test_boot_failure`。RED 应出于新增诊断/分页证据缺失。
- [ ] 在 device-boot 的枚举入口和 fs 的实际分支记录 stage。采集选择后的候选数、磁盘与 part，所有原始错误分支保持返回值及 log marker；发布分区前若只能确定 GPT entry，则先记录 disk，获得实际块对象名后记录 part。磁盘选择和 /boot 警告保持原有。早期 fatal 只使用固定栈小缓冲与启动期单写者的诊断副本，避免抢 registry 锁或扫描树；复用格式同时保留旧启动标记与 `device_fail_unsafe()` 的 panic reason。
- [ ] 在锁内一次复制父 ID/状态/类发布元数据/PCI driver name 与资源，锁外格式化为同一快照。使用堆缓存并按实际长度分配文本，不让 128 项数组上栈。文本先旧摘要和 root_diag，再按树输出，追加 `pci_omitted=N` 及必要的截断标记。复用现有 per-file snapshot；直接 vnode read 每次重建并取请求片段，更新 devices 节点容量/长度限制。non-VFS 配置及最小 host 链接保持可用。
- [ ] 重跑以上宿主及 parser 命令，再执行 `make test-qemu SUITE=boot-failure`，验证 early 和 root 故障的串口、原有 marker、停机边界，提交 `feat(device): report production boot and inspect snapshots`。

## 任务 4 — VirtIO MMIO 块设备绑定与 class 发布

**文件**　`kernel/device/class.c`、`kernel/include/device/class.h`、`kernel/fs/boot.c`、`kernel/bus/virtio/core.c`、`kernel/driver/{virtio_mmio,virtio_blk}.c`、`kernel/include/driver/virtio_mmio.h`、扩展 `hosttests/cases/test_udm_class_inspect.c`，新增 `hosttests/cases/test_virtio_blk_udm.c` 及 `hosttests/mk/drivers.mk`、场景索引、生成物。

**接口**　通过 `virtio_device_register()`、`virtio_register_driver()` 和任务 1 的 `bus_bind_device()` 绑定一个目标实例。块 probe 签名 `static int virtio_blk_udm_probe(struct virtio_device *vdev)`，只有 block 注册成功可返回 0。提供 `int device_class_publish_block_node(const struct block_device *bdev, bool *owned)`，按指针设 owned。无所有权时返回 0 并令旧路径接手；有所有权时返回发布结果，包含已发布幂等 0。

- [ ] 在 class 夹具断言 devfs ready 前挂起、就绪后发布、同意图重试幂等、冲突返回 `-EEXIST` 且状态不变，前一项失败后下一项仍发布。在新夹具借 MMIO 替身断言空槽无实例，legacy/modern 真实状态/容量与 queue notify 保持，缺 VERSION_1/拒绝 FEATURES_OK 无 bound，继续后一个槽；致命错误停止，block 注册失败时，在释放任何已发布的 queue/ring 页面前确认 transport reset，模拟确认失败时保留 DMA 和 owner。class 只发布成功注册的整盘；在 legacy→class→legacy 三盘夹具中检查发布顺序和三者对应的实际 block 指针。未获取 class 所有权的块由原路径发布；class 路径冲突或容量失败时仍保留自己的重试责任。根挂载不依赖 devfs 发布成功。
- [ ] 为 `test_virtio_blk_udm` 写元数据、`drivers.udm.virtio_blk` 场景及生产链链接。运行 `make regen-test-catalog` 和 `make test-host-case HOST_TEST_BINARIES="test_virtio_blk_udm test_udm_class_inspect"`，确认 RED 来自真实 transport/bind 或发布条件。
- [ ] 给 VirtIO blk 的 STORAGE 入口添加 `device-boot` 依赖，沿用既有 slot 枚举。一份驱动描述符按 `VIRTIO_DEV_BLK` 匹配每个已验证实例。分离常驻 UDM wrapper 与可能释放的 `virtio_blk_dev`，probe 出错时先清空 transport/driver 私有引用指向，保留失败的 UDM 状态与可用标识。4 个 wrapper 槽满而成功块设备不足 4 时回收最早的已隔离失败诊断项，记录被替换项，继续允许后面的有效槽启动；quarantine 项不回收。MMIO ops 实现状态、features、配置读取、notify 和 reset，保留 legacy 无高位/FEATURES_OK 与 modern 拒绝检查。保留现有容量、命名、块读写和队列路径。队列 ready/PFN 已发布后的失败经有界 reset 确认后释放 backing；确认失败保留 DMA/owner、返回 `DEVICE_UNSAFE` 并停止继续启动。失败区别 skip、fatal 与仅 UDM 元数据失败；后者在接触硬件前转同一底层 probe，播报遗漏。
- [ ] `fs_boot_prepare()` 在 devfs 成功后标 ready，驱动为原名登记整盘 class 节点。在旧 block 循环内按原顺序调用 `device_class_publish_block_node()`；class 晚到实例用即时发布，延迟的其他类节点用通用 flush。旧路径跳过 class 拥有的对象，仍发布未迁移磁盘及分区。class slot 锁内准备、锁外 VFS 操作、按同对象/状态确认，冲突不得冒领。保留普通 devfs 出错日志及独立根挂载。
- [ ] 重跑宿主命令，运行 `make PROFILE=aarch64-clang test-aarch64-pcie` 的 virt 根盘路径，确认 `/dev/hda` 及分区与用户态启动，提交 `feat(virtio): bind MMIO block devices through UDM`。

## 任务 5 — Platform xHCI 接管

**文件**　`kernel/arch/aarch64/driver/{rp1_xhci,q8b_xhci}.c`、`kernel/bus/platform/core.c`、`kernel/include/driver/xhci.h`、`kernel/driver/xhci_pci.c`、`hosttests/cases/test_{q8b_xhci_attach,aarch64_rp1_xhci,udm_buses}.c`、`hosttests/mk/drivers.mk`。

**接口**　用 `platform_device_register()` / `platform_driver_register()` 和任务 1 的 `bus_bind_device()`，probe 签名 `static int rp1_xhci_platform_probe(struct platform_device *pdev)`、`static int q8b_xhci_platform_probe(struct platform_device *pdev)`。给 `struct xhci_controller` 增加 `struct device *udm_parent`，其绑定对象在控制器使用期间常驻。PCI 前端仅为已注册的 PCI 对象填写该字段。

- [ ] 扩展现有 RP1/Q8B 夹具。断言无 profile 或无 prepared 设备时不触碰寄存器，RP1 两个已准备控制器各生成一个实例并各 probe 一次；Q8B 普通错记录失败且保持 optional wrapper 的可继续语义，unsafe 保留原 fatal。模拟无 PCI 父项的控制器和旧 USB 启动依赖，确认没有重复控制器。
- [ ] 运行 `make test-host-case HOST_TEST_BINARIES="test_aarch64_rp1_xhci test_q8b_xhci_attach test_udm_buses"`，核对 RED 来自缺少实例、parent 或错误归因。
- [ ] 每个 prepared 控制器登记唯一实例，复用已得到的窗口/路由。DTB 可用时使用真实 compatible；仅通过板级固件 profile 得到的设备使用板级明确声明的匹配键（固定 `os01,rp1-xhci` 与 `os01,q8b-xhci`），不伪造 ACPI HID。配置成功后把实际 controller 和其 UDM provider 关联。普通 attach 错在实例状态可见，缺板仍由原入口返回原结果。记录遗漏兼容路径时保持同一 attach 实现。
- [ ] 重跑宿主命令及 `make PROFILE=aarch64-clang test-aarch64-usb-boot`，验证缺板时 QEMU 的 PCI xHCI/MSC 依赖仍通，提交 `feat(platform): bind board xHCI controllers through UDM`。

## 任务 6 — USB Boot HID 并网和任务上下文拔出

**文件**　`kernel/driver/xhci_hid.c`、`kernel/bus/usb/core.c`、`kernel/include/{bus/usb/usb,driver/xhci_hid}.h`、`hosttests/cases/test_{xhci_hid_service,udm_buses,udm_hotplug_pm}.c`、`hosttests/mk/drivers.mk`、`qemutests/{usb_hid,test_usb_hid_runner}.py`、`user/usb_hid_probe/main.c`。

**接口**　`static int xhci_hid_usb_probe(struct usb_interface_device *udev, const struct usb_device_id *id)`，匹配 03/01/01 和 03/01/02，组内每个注册实例交给任务 1 的 `bus_bind_device()`。保留 `xhci_hid_service_once(uint64_t now_ns)`，它在正常报告服务前消费 task-context UDM 待办。使用任务 1 的 `device_hot_unplug()`，由待办持活动代的引用。

- [ ] 在 HID service 宿主夹具用两接口同 slot 及模拟第二接口失败，断言待办、UDM、ring prepare/retire 和 `s_kind_bound` 一致回退。父项存在时为 PCI/platform controller，缺席时 USB 根项仍带物理 controller 身份。busy PM 发生在最后一个 HID 退役时，断言首次仅退役 ring、合成 release 一次并保留队列，释放 PM 门后在无 active 的下一轮注销一次；断言无 DMA free，另一个接口及共享输入节点未被拔出。
- [ ] 扩展 QEMU direct/hub 场景，把标记夹住的 `cat /proc/devices` 放到删除前、退役判定后。前置快照取得键盘与鼠标的 UDM ID。Round 2 probe 通过可选参数携带两个 ID；在收到合成 Shift 释放后，以已有输入 poll tick 从新打开的 `/proc/devices` 取样，观察键盘 ID 消失且鼠标 ID 仍在时输出一条带 nonce 的中间见证。runner 收到见证后才删除鼠标，超时即失败。结束后回到 ash 核对两个 ID 均消失及控制器/共享节点仍在。保留既有键释放、PTY、共享 hub storage 读写证据；让 runner 单测拒绝错误 ID、无基线、仅有 shell 命令回显的输入。
- [ ] 运行 `make test-host-case HOST_TEST_BINARIES="test_xhci_hid_service test_udm_buses test_udm_hotplug_pm"`、`python3 -m unittest qemutests.test_usb_hid_runner`，RED 须来自对应 UDM 状态或证据缺失。
- [ ] 保留既有候选排序、slot 组提交与协议准备，先登记该组 interface 上的匹配信息，USB driver probe 执行现有 per-interface 准备，全部成功才提交 active 状态。若组登记/类元数据在触碰硬件前失败，撤销该组已登记对象并记录遗漏，由同一底层组准备逻辑兼容执行一次。真实 probe 失败只走退役已准备 ring 和撤销该组登记的回滚路径。给实际接口绑定 input 类且不建私有 devfs 节点。aarch64 HID STORAGE 增加 `q8b-xhci` 同阶段依赖，与 RP1 一起受实际构建变体门禁。
- [ ] 在原退役路径记录持引用的 UDM 待办，保留现有数据通道 release。出 controller `io_lock` 及 input 锁后在 worker 取出待办。遭 `-EBUSY` 保留待办并在下轮重试，重复退役不重入；没有 active HID 时也消费待办；`arch_usb_hid_start_worker()` 在 active 或有 pending 其一成立时启动。早期/非 worker 的 detach 只在明确无并发的 boot 路径同步收尾，其余移交同一任务路径。ring/DMA 保持 slot/controller 原所有权及隔离。
- [ ] 重跑宿主和 runner 单测，运行 `make test-qemu SUITE=usb-hid` 与 `make PROFILE=aarch64-clang test-aarch64-usb-hid`，提交 `feat(usb): bind and retire boot HID interfaces through UDM`。

## 任务 7 — 双架构产品验收与文档收尾

**文件**　`qemutests/{usb_boot,aarch64_usb_boot,aarch64_pcie_test}.py` 及现有对应 runner 单测、`docs/driver/driver.md`、`docs/roadmap.md`、`docs/changelog.md`。

- [ ] 在已有测试的私有镜像和串口证据中增补产品态 Inspect 检查。x86 测 AHCI/USB 根盘，aarch64 测 virtio-blk、ECAM/AHCI、PCI xHCI USB 根盘和 no-ECAM 对照；匹配本场景实际磁盘、根分区、过滤后的候选数和阶段，校验有 BAR 的可探测实例中 `end-start+1=size` 且检查一个模型已知的窗口宽度，避免仅断言 devices 非零。检查原有 `lspci`、`lsusb` 及对应设备 I/O。扩展 runner 的正反例并运行相应 `python3 -m unittest`。
- [ ] 从 worktree 顶层执行以下 gate。QEMU 产物使用现有 runner 的隔离方式，保留串口日志与结果摘要。最终标准为各命令退出 0 且场景均 PASS。

```sh
make test-host
make test-static
make check-scenarios
make test-qemu SUITE=phase-0
make test-qemu SUITE=driver-model
make test-qemu SUITE=boot-failure
make test-qemu SUITE=usb-boot
make test-qemu SUITE=usb-hid
make PROFILE=aarch64-clang test-aarch64-pcie
make PROFILE=aarch64-clang test-aarch64-usb-boot
make PROFILE=aarch64-clang test-aarch64-usb-hid
make PROFILE=aarch64-clang AARCH64_PLATFORM=rpi5 aarch64-uefi
make PROFILE=aarch64-clang AARCH64_PLATFORM=dragon-q8b aarch64-uefi
```

- [ ] 在两块板按 [USB 真机引导资格](../../../docs/driver/aarch64-usb-boot-qualification.md) 的实际 profile 入 ash，留存串口及 `cat /proc/devices`，核对对应 platform xHCI 条目、root/boot 设备、USB 根盘读写与 HID。无板则分别登记待验与具体剩余入口，QEMU 和构建证据保持各自口径。
- [ ] 依据实际结果更新现行驱动文档、路线图和 changelog。保留未取得的真机验证及 spec 明示的后续范围，禁止改动只读档案。提交 `test(docs): qualify UDM production wiring`。
