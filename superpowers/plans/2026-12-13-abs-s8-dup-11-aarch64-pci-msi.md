# ABS-S8 + DUP-11 AArch64 PCI MSI 实施计划

> 执行时可按任务使用 superpowers:subagent-driven-development 或 superpowers:executing-plans。复选框用于记录实施和验证进度。

**目标**　为 AArch64 PCI MSI 域建立独立分发器，并复用 GICv2 SPI 生命周期和 MSI-X 表空解绑。

**架构**　`pci_msi.c` 强引用三个域 getter。GICv2m 与 MIP 共用 `gic_spi_msi.c`，三个后端共用 `pci_msi_table.c`；各后端继续处理自己的分配、映射前置条件及硬件资源。

**技术栈**　C、GNU Make、Clang/LLVM、宿主测试框架、QEMU virt 与 AArch64 UEFI。

**Spec**　[ABS-S8 + DUP-11 AArch64 PCI MSI 分发与 SPI 后端复用设计](../specs/2026-12-13-abs-s8-dup-11-aarch64-pci-msi-design.md)

## 全局约束

- 所有生产模块归入 `kernel/arch/aarch64/intr/`，跨文件声明放在 `kernel/include/arch/aarch64/`。生产使用现有 `intr/` wildcard。PCI 核心、x86_64、ABS-S10、ITS LPI 生命周期和 RP1 legacy IRQ 均沿用现有实现。
- 路由固定为 ITS → GICv2m → MIP，全部失配回退到 GICv2m ops。合法设备无支持域时 PCI 核心返回 `-ENOTSUP`，NULL PCI 分配参数返回 `-EINVAL`。
- GICv2m 目标位为 `0x01`，MIP 取 BSP 目标位。优先级保持 `0xA0`。保留现有发布屏障、MMIO 顺序、错误码及字段所有权。
- 沿用已有宿主测试 ID、scenario 与 link group 名，继续由元数据驱动注册。新增断言放在已有测试文件。每个任务通过自己的门禁后形成可独立构建的变更。
- 构建从仓库顶层执行。若用全新工作树，按 `AGENTS.md` 准备子模块，并在首轮 x86 宿主测试前执行 `make PROFILE=x86_64-clang lib`。

## 评审关注

- 三个后端同时匹配时选 ITS，随后依状态重新选择 GICv2m 或 MIP。全失配与 NULL 设备的域/PCI API 返回分别断言（任务 1）。
- SPI 占用应保留原 GIC handler，并清理失败向量。已启用的 SPI 应触发边沿设置失败，回滚后允许重新绑定（任务 2）。
- MIP 目标位为 `0x04` 时按掩码路由，为零时禁用 bind。unbind 不依赖该位，字段仍由上层清理（任务 2）。
- RP1 表窗末尾的最后一个完整条目可获直映，跨过末尾时交给 PCI mapper。ITS 解析失败时清输出，解析成功时保留宿主直映（任务 3）。
- QEMU GICv3 结果包含 ITS 就绪及全部 MSI 标记。QEMU GICv2 和 GICv3 的串口证据分别保存（任务 4）。

## 任务 0 · 记录现状

- [ ] 记录基线提交、工具链和固件路径。运行下面的宿主命令和任务 4 的两个 QEMU 命令，使用 `baseline` 命名其日志。保存实际退出码和串口检查点。对环境错误和已有失败保留原始日志，最终门禁仍要求通过。

```bash
make PROFILE=x86_64-clang test-host-case \
  HOST_TEST_BINARIES='test_aarch64_pcie_ecam test_aarch64_bcm2712_mip_msi test_gicv3_its test_pci_msi_core'
```

## 任务 1 · ABS-S8 独立域分发

**文件**　新建 `kernel/arch/aarch64/intr/pci_msi.c`、`kernel/include/arch/aarch64/pci_msi.h`。修改 `kernel/arch/aarch64/intr/gicv2m_msi.c`、`kernel/include/arch/aarch64/gicv3_its.h`、`hosttests/mk/{intr,memory}.mk`、`hosttests/cases/test_aarch64_{pcie_ecam,bcm2712_mip_msi}.c`。

**接口**

```c
const struct pci_msi_domain_ops *gicv2m_msi_domain_ops(void);
const struct pci_msi_domain_ops *arch_pci_msi_domain(const struct pci_device *pdev);
```

- [ ] 声明 GICv2m getter。在 MIP fixture 增加同名的强 ITS getter `gicv3_its_msi_domain_ops()`，返回独立、仅有 `supported` 的静态 ops。支持谓词由 fixture 开关控制且拒绝 NULL。`reset_env()` 关闭该开关，`aarch64_v2m_query()` stub 也拒绝 NULL，贴合生产契约。扩充 `test_supported_and_domain_selection()`：
  - MIP 就绪且另两个开关为真，断言实际路由等于 ITS 测试 ops。关 ITS 后断言等于 GICv2m getter，再关 GICv2m 后断言等于真实 MIP getter。
  - 保持 ITS、GICv2m 开关关闭并调用 `bcm2712_mip_msi_set_platform_for_test(NULL)`。断言返回 GICv2m getter 且 `supported(&pdev)` 为 false，`pci_alloc_irq_vectors(&pdev, 1, 1, PCI_IRQ_FLAG_MSI) == -ENOTSUP`。随后恢复 MIP 平台。
  - 在 GICv2m 开关打开、MIP 平台已恢复时，断言 `arch_pci_msi_domain(NULL) == gicv2m_msi_domain_ops()`、回退域的 `supported(NULL)` 为 false，且 `pci_alloc_irq_vectors(NULL, 1, 1, PCI_IRQ_FLAG_MSI) == -EINVAL`。恢复开关，再运行原有 GICv3 和零 BSP 目标位的支持条件测试。
- [ ] 先运行 `make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES=test_aarch64_bcm2712_mip_msi`，确认新 getter 尚未定义，链接失败。
- [ ] 在 `gicv2m_msi.c` 以 getter 返回原静态 ops，删除其中的路由及两个弱声明。新 `pci_msi.c` 包含三个正常声明，用只读 getter 表按既定顺序探测并短路，失配时返回 GICv2m getter。修订 `gicv3_its.h` 的弱引用注释。
- [ ] 在 `hosttests/mk/intr.mk` 按 `RP1_MIP_HOST_CFLAGS` 编译实际分发器对象 `pci_msi_dispatch_production.o`，加入 `LINK_GROUP_rp1-mip-msi`，由测试文件强定义解析 ITS 引用。在 ECAM 的三个 GICv2m backend case 中从直接 getter 取得 ops，保留行为断言和 ECAM fixture。维护 `intr.mk`、`memory.mk` 中受影响对象的头依赖。ITS 宿主目标继续只运行真实 ITS 后端。
- [ ] 重跑任务 0 宿主命令，四个二进制均通过。用 `make PROFILE=aarch64-clang validate-kernel` 验证生产链接。确认 `gicv2m_msi.c` 只导出本域 getter，无路由定义和其他域的弱引用。

## 任务 2 · DUP-11 共用 GICv2 SPI 生命周期

**文件**　新建 `kernel/arch/aarch64/intr/gic_spi_msi.c`、`kernel/include/arch/aarch64/gic_spi_msi.h`。修改 `kernel/arch/aarch64/intr/{gicv2m_msi,bcm2712_mip_msi}.c`、`hosttests/mk/{intr,memory}.mk`、`hosttests/cases/test_aarch64_{pcie_ecam,bcm2712_mip_msi}.c`。

**接口**

```c
int gic_spi_msi_bind_handler(struct gic_dev *dev, struct pci_msi_vector *vec,
                             pci_irq_handler_fn handler, void *ctx,
                             const char *name, uint8_t target);
int gic_spi_msi_unbind_handler(struct gic_dev *dev, struct pci_msi_vector *vec);
```

- [ ] 在现有 fixture 增加特征测试，先在抽提之前证明行为基线。
  - ECAM 的 `case_gicv2m_msi_bind_dispatch_unbind()` 扩充断言。GICv2m SPI 80 已绑时 `gic_spi_get_state()` 返回 `target == 0x01`、`priority == 0xA0`。直接 unbind 移除 GIC handler，保留 `vec.handler == test_msi_cb` 和 `vec.ctx == &st`。
  - MIP 的 `test_msix_e2e_lifecycle_and_dispatch()` 以默认目标 `0x01` 完成 PCI 向量分配，并确认 SPI 160 的目标位是 `0x01`。在 `pci_irq_request()` 前改 `g_bsp_target` 为 `0x04`，请求成功后读取 SPI 160，断言 `target == 0x04`、`priority == 0xA0`。零目标下的解绑在下一个直接 ops 用例中验证。
  - 在 MIP fixture 增加 `test_spi_bind_errors_and_unbind_ownership()`，用 `TEST_ENTRY` 登记子用例。通过真实 MIP ops 测空向量、空 handler 为 `-EINVAL`，并覆盖 SPI 31、当前 `nr_intids` 和 `GIC_HANDLER_MAX` 的非法输入。GICv3 或目标位 0 时有效 bind 请求返回 `-ENOTSUP`，无向量字段和 GIC handler 变更。对已被 `legacy_dummy_handler` 占用的 SPI 160，断言 bind 返回 `-EBUSY`、原 handler 保留、失败向量的 `handler/ctx` 为 NULL。注销 fixture handler 后，在模拟 `GICD_ISENABLER` 预置 SPI 160，断言 bind 返回 `-1` 且回滚禁用该 SPI、注销自身 handler、清空 `handler/ctx`。立即重绑必须成功。随后预置 pending、将目标位清零，直接调用 MIP ops 的 unbind，断言 enable、pending 和 GIC handler 均清除，向量的 `registered/handler/ctx` 保持传入状态。
  - 在同一用例加一轮独立的 `reset_env()`，直接调用 MIP ops 分配和绑定一个向量。模拟 PCI 核心设 `registered = true` 后调用 MIP `free_vectors()`。断言 GIC handler 和向量的 `registered/handler/ctx` 都清除，并确认 `g_mip_regs[0x20U / 4U]`、`g_rc_regs[0x40d4U / 4U]` 恢复为 0。
  - 运行 `make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES='test_aarch64_pcie_ecam test_aarch64_bcm2712_mip_msi'`，两项都应通过。沿用 MIP fixture 对 ISENABLER、ICENABLER 和 pending 寄存器的现有仿真。
- [ ] 实现新 SPI helper。按 spec 的优先级校验输入，注册共享 trampoline，继承注册错误转换。生产使用 `arch_publish_handler_table()`，宿主保持 sequentially consistent fence。按发布 → 边沿 → 清 pending → `gic_irq_config(dev, spi, true, 0xA0U, target)` 执行，失败时同步禁用 → 注销 → 发布 → 清回调字段并返回原错误。unbind 按同步禁用 → 清 pending → 注销 → 发布执行，维持字段归属。
- [ ] 两个后端的 bind wrapper 分别传 `v2m_gic_dev()`、`0x01U`、缺省名 `pci-msi`，以及 `gic_dev_current()`、`gic_target_bit_get(0U)`、缺省名 `bcm2712-mip-msi`。使用明确的参数名保持设备、名称和目标位对应。两条 unbind wrapper 各传原 GIC 设备。MIP 的直接清理仍在 slot free 前经本后端 unbind，将状态和窗口管理留在原处。删除两个后端的旧 trampoline 和重复发布函数。
- [ ] 在 `hosttests/mk/intr.mk` 用 `AARCH64_GICV3_HOST_CFLAGS` 编译 `gic_spi_msi_production.o`，加入 `LINK_GROUP_rp1-mip-msi` 与 `hosttests/mk/memory.mk` 中的 `LINK_GROUP_aarch64-pcie-ecam`。补新头依赖。重跑该任务的两个宿主目标，全部通过。生产符号统一在任务 4 重新构建后检查。

## 任务 3 · DUP-11 共用 MSI-X 表空解绑

**文件**　新建 `kernel/arch/aarch64/intr/pci_msi_table.c`。修改 `kernel/include/arch/aarch64/pci_msi.h`、`kernel/arch/aarch64/intr/{gicv2m_msi,bcm2712_mip_msi,gicv3_its}.c`、`hosttests/mk/{intr,memory}.mk`、`hosttests/cases/test_{aarch64_bcm2712_mip_msi,gicv3_its}.c`。

**接口**

```c
void aarch64_msi_unmap_table_noop(const struct pci_device *pdev,
                                 void *virt, uint64_t table_bytes);
```

- [ ] 在 MIP fixture 增加 `test_msix_table_mapping()` 并用 `TEST_ENTRY` 登记。把现有 PCI MMIO stub 改成可记录参数、可返回指定值的 fixture，缺省维持现有 `-ENOTSUP`。断言两套 SPI 后端的 `unmap_msix_table` 函数指针相同。以 `table_base = g_plat.endpoint.bar0_cpu + g_plat.bar0.table_offset` 和现有 `g_plat.table_span` 验证：
  - `table_base + table_span - 16` 长 16，返回 0 与 `table_va + table_span - 16`，mapper 调用数仍为 0。调用空解绑后同一区间仍可映射且地址相同。
  - 同地址请求 17 字节，mapper 收到原始设备、PA 和 17 字节长度，返回指定的 `-ENOENT`，输出为 NULL。加一例 mapper 成功并透传其输出。空长度、空输出指针或空设备返回 `-EINVAL`，不增加 mapper 调用数。
  - GICv2m 侧关闭 `g_v2m_enabled` 时返回 `-ENOTSUP` 且清输出，不进入 mapper。GICv2m 支持时由现有 ECAM 用例确认真实 mapper 成功及错误返回。
- [ ] 在 ITS fixture 的 `test_its_msi_lifecycle_and_stall_rollback()` 使用已解析的 `pdev`，断言 `map_msix_table(&pdev, 0x1000ULL, 16ULL, &virt) == 0` 且地址等于 `(void *)(uintptr_t)0x1000ULL`。调用空解绑。用 NULL 设备确认返回 `-ENOTSUP` 且清空已预置输出。保留所有 LPI 动作与命令队列断言。
- [ ] 跑任务 0 宿主命令，确认空解绑指针比较在当前两套实现上失败。
- [ ] 定义共享无操作函数，改三套 ops 的指针。删除三处重复空函数。移除 MIP 的弱 mapper 声明及存在性分支，在 RP1 路径未命中时直接调用 `aarch64_pci_map_mmio_dev()`。GICv2m 保留 `aarch64_v2m_query()` 门控，ITS 保留设备解析门控与宿主地址直映。三个生产 mapper 仍共用现有函数。
- [ ] 在 `hosttests/mk/intr.mk` 按 `AARCH64_GICV3_HOST_CFLAGS` 编译 `pci_msi_table_production.o`，加入 `LINK_GROUP_aarch64-gicv3-its`、`LINK_GROUP_rp1-mip-msi` 与 `hosttests/mk/memory.mk` 的 `LINK_GROUP_aarch64-pcie-ecam`。补头依赖，ITS 测试不链接分发器或 SPI helper。重跑任务 0 宿主命令，四项均通过。

## 任务 4 · 最终门禁

- [ ] 从顶层运行以下命令，分别成功退出。两个 `validate-kernel` 均确认 ELF 架构与无未定义符号。x86_64 完整宿主、静态审计和 scenario 一致性检查均通过。

```bash
make PROFILE=x86_64-clang validate-kernel
make PROFILE=aarch64-clang validate-kernel
make PROFILE=x86_64-clang test-host
make PROFILE=x86_64-clang test-static
make check-test-catalog check-scenarios
```

- [ ] 用 LLVM 工具核查生产 `build/aarch64-clang/kernel/arch/aarch64/intr/` 中的对象。对 `pci_msi.o` 执行 `llvm-nm`，确认 `arch_pci_msi_domain` 为 `T`、三个 getter 为 `U`（强未定义引用，最终已链接）。两个 SPI 后端对象均引用共享 bind/unbind，三个域后端对象均引用共享空解绑。验收使用未改变平台配置的正常内核产物。检查本次改动的编译告警与 `git diff --check`。
- [ ] 在任务 0 和此处使用同一工具链、固件及 QEMU 拓扑。以下为默认构建根命令。每次运行前若默认串口文件 `build/aarch64-clang/logs/aarch64-pci-msi/pci-msi-aarch64.serial.log` 已存在，先移至证据目录并标记为旧文件。记录本次命令输出和真实退出码，然后仅保存本次新生成的串口文件。用 `baseline` 或 `candidate` 加 GIC 版本命名证据。构建阶段中止时，记录未生成串口证据及构建失败点。

```bash
make PROFILE=aarch64-clang AARCH64_PLATFORM=qemu-virt AARCH64_GIC_VERSION=2 test-aarch64-pci-msi
# 保存 GICv2 串口日志后再运行 GICv3。
make PROFILE=aarch64-clang AARCH64_PLATFORM=qemu-virt AARCH64_GIC_VERSION=3 test-aarch64-pci-msi
```

- [ ] 两次 runner 都须退出 0。串口按序包含 `MSIX_DELIVERY PASS`、`MSIX_MASK PASS`、`MSI_DELIVERY PASS`、`ALL PASS`，GICv3 另需 `[gicv3-its] ready:`。宿主 MIP 用例负责 RP1 槽位、窗口、旧 IRQ 共存及回滚证据。记录对应结果与日志位置。存在失败或缺少可比较证据时，保留实际状态与第一个未通过的检查点。
