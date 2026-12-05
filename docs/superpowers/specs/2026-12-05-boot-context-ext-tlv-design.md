# `boot_context` 可扩展 TLV 架构设计（冻结核心头 + Boot Extension Stream）

日期：2026-12-05

## 1. 背景与目标

`shared/include/core/bootinfo.h` 最初定义为架构无关的通用启动契约（v3，200 字节）。但在 aarch64 真机适配过程中，每接入一个需要 UEFI 阶段采集信息的板级设备，都被迫向 `struct boot_context` 尾部追加专属结构体并递增主版本号：

- `v3`（200B）：引入 `early_mmio`（偏移 176，由 `head.S` 在开 MMU 前按固定偏移读取）。
- `v4`（240B）：追加 `struct boot_rp1_pci_info rp1_pci`（RPi5 RP1 BAR0 + MSI-X）。
- `v5`（248B）：追加 `struct boot_q8b_usb_info q8b_usb`（Dragon Q8B 认证 USB profile ID）。

这种扁平追加模式已经引发四个结构性问题：

1. **版本与互斥组合爆炸**：`boot_context_valid()` 逐版本分支校验，且硬性规定 `RP1_PCI` 与 `Q8B_USB` 互斥，单块板卡同时需要多个设备 handoff 时无法表达。
2. **跨架构与通用层污染**：`boot/uefi/main.c`、`kernel/core/main.c`、`kernel/kasan/kasan_boot.c`（`kasan_boot_ctx_copy = *bootctx` 按值拷贝）和 `hosttests/cases/test_bootinfo_abi.c` 每次都要跟着改 `_Static_assert`；`kernel/fs/boot.c` 直接引用了 `BOOT_CONTEXT_HAS_Q8B_USB`。
3. **职责边界混淆**：Pre-MMU 必需字段、标准固件表（DTB/ACPI）可自发现的设备、以及仅 UEFI `ExitBootServices()`（EBS）前可得的协议数据混在同一个定长结构体中。
4. **维护成本线性上升**：任何单个设备的字段微调都牵动全仓库共享 ABI。

**目标**：将 `struct boot_context` 核心头永久冻结在定长布局，把所有板级/设备级 handoff 信息迁出至自描述的 TLV（Type-Length-Value）扩展流中。之后 aarch64（或 x86_64）新增设备 handoff 时，`bootinfo.h`、`head.S`、`boot/uefi/main.c`、`kernel/core/main.c`、`kasan_boot.c` 和另一架构零改动。

## 2. 分层准入边界

在扩展机制生效前，先明确三类数据的归属，防止扩展区沦为新的垃圾桶：

| 类别 | 归属 | 准入条件与示例 |
| --- | --- | --- |
| **核心启动契约** | `struct boot_context` 固定核心头 | 开 MMU 前必需或全架构通用的基础契约：`graphics`、`memory`、`firmware (dtb/acpi)`、`boot_cpu_id`、`boot_entropy`、`boot_device`、`early_mmio`、`ext`。 |
| **标准固件可描述设备** | **不进 handoff**，由内核自发现 | DTB `compatible` 或 ACPI 表（MADT/SPCR/GTDT/MCFG 等）可完整描述的常规外设（UART、GIC、VirtIO-MMIO、标准 ECAM PCIe）。 |
| **UEFI 协议/板级补充记录** | **TLV 扩展区** | 仅在 EBS 前通过 UEFI Protocol / SMBIOS / DevicePath 可得，或受固件状态约束的板级补充数据：RPi5 `rp1_pci`（`EFI_PCI_IO_PROTOCOL`）、Q8B `q8b_usb`（SMBIOS + USB DevicePath 资格认证）及未来同类设备。 |

## 3. ABI 与数据结构设计

### 3.1 冻结核心头（`struct boot_context`）

保留现有 `0..199` 字节的所有字段与偏移完全不变（`head.S` 引用的 `BOOT_CTX_EARLY_*_OFF` 零改动）。移除 `rp1_pci`、`q8b_usb`、`BOOT_CONTEXT_VERSION_RP1_PCI`、`BOOT_CONTEXT_VERSION_Q8B_USB`，在偏移 `200` 处追加 16 字节的 `struct boot_ext_region`（**不暴露 loader 内部 `capacity` 到 wire ABI**）：

```c
enum BOOT_CONTEXT_FLAGS {
    /* bits 0..8 保持与现有定义完全一致 */
    BOOT_CONTEXT_HAS_EXT = 1u << 9,   /* 取代原 RP1_PCI / Q8B_USB 专属 bit */
};

struct boot_ext_region {
    uint64_t phys;      /* 8B 对齐物理地址；未置 HAS_EXT 时必须为 0 */
    uint32_t size;      /* 有效 TLV 流总字节数（8B 对齐，>= 16）；未置 HAS_EXT 时必须为 0 */
    uint32_t reserved;  /* 必须为 0 */
};

struct boot_context {
    /* offset 0..199 与现有 v3 字节级一致 */
    uint32_t magic;
    uint32_t version;
    uint32_t size;
    uint32_t flags;
    uint32_t reserved;
    struct GRAPHICS_INFO graphics;
    struct BOOT_MEMORY_MAP memory;
    struct BOOT_FIRMWARE firmware;
    uint64_t boot_cpu_id;
    uint8_t  boot_entropy[32];
    struct boot_device_info boot_device;
    struct BOOT_EARLY_MMIO early_mmio;   /* offset 176, size 24 */
    struct boot_ext_region ext;          /* offset 200, size 16 */
};
```

关键 ABI 常量与版本策略（明确定案）：

- `BOOT_CONTEXT_VERSION_V3 = 3u`，`BOOT_CONTEXT_V3_SIZE = 200u`（旧 v3 兼容常量，不携带 `ext` 字段）。
- `BOOT_CONTEXT_VERSION = 6u`，`BOOT_CONTEXT_SIZE = 216u`（当前冻结版本，跳过历史 v4/v5 以避免语义冲突）。
- `boot_context_init(struct boot_context *ctx)` 零填充整个 `sizeof(*ctx)`（216B），并将 `ctx->version = BOOT_CONTEXT_VERSION`（6）、`ctx->size = BOOT_CONTEXT_SIZE`（216），`ctx->ext` 保持全 0、`BOOT_CONTEXT_HAS_EXT` 保持清零。
- 兼容策略：
  - `version == BOOT_CONTEXT_VERSION_V3 && size == BOOT_CONTEXT_V3_SIZE`（200）：合法旧版核心头，要求 `(flags & BOOT_CONTEXT_HAS_EXT) == 0`。
  - `version == BOOT_CONTEXT_VERSION && size == BOOT_CONTEXT_SIZE`（216）：当前冻结版本；若 `BOOT_CONTEXT_HAS_EXT == 0`，强制要求 `ext.phys == 0 && ext.size == 0 && ext.reserved == 0`；若 `BOOT_CONTEXT_HAS_EXT != 0`，强制要求 `ext.phys != 0 && ext.size >= sizeof(struct boot_ext_header) && ext.reserved == 0`（绝不允许 `HAS_EXT != 0 && ext.size == 0`）。
  - 所有字段采用定宽整数（`uint32_t`/`uint64_t`），保证 UEFI（LLP64/COFF）与内核（LP64/ELF）布局一致，由 `bootinfo.h`、`boot/uefi/main.c`、`kernel/core/main.c` 与 `test_bootinfo_abi.c` 共同 `_Static_assert` 锁定。

### 3.2 统一 TLV 记录头与命名空间

在独立共享头 `shared/include/core/boot_ext.h`（由 `bootinfo.h` 包含，置于 `shared/include/` 以遵守 `boot/` 不得引用 `kernel/` 的规则）中定义：

```c
struct boot_ext_header {
    uint32_t type;      /* [31:16] 命名空间，[15:0] 记录 ID（0 保留无效） */
    uint32_t size;      /* 本条记录总字节数（含 16B header + payload + padding），8B 对齐，>= 16 */
    uint16_t rev;       /* 本记录自身的独立小版本号（单设备演进不影响主 ABI） */
    uint16_t flags;     /* bit 0: BOOT_EXT_FLAG_REQUIRED；其余位必须为 0 */
    uint32_t reserved;  /* 必须为 0 */
};

#define BOOT_EXT_TYPE(ns, id)   (((uint32_t)(ns) << 16) | ((uint32_t)(id) & 0xffffu))
#define BOOT_EXT_NS_COMMON      0x0000u
#define BOOT_EXT_NS_X86_64      0x0001u
#define BOOT_EXT_NS_AARCH64     0x0002u

#define BOOT_EXT_FLAG_REQUIRED  (1u << 0)
#define BOOT_EXT_MAX_RECORDS    64u
#define BOOT_EXT_MAX_SIZE       (64u * 1024u) /* 64 KiB 上限（16 页） */

enum boot_ext_status {
    BOOT_EXT_OK          =  0,
    BOOT_EXT_ERR_INVALID = -1,
    BOOT_EXT_ERR_NOSPC   = -2,
    BOOT_EXT_ERR_LIMIT   = -3,
};
```

设计要点：

- **头文件隔离**：`shared/include/core/bootinfo.h` 与 `shared/include/core/boot_ext.h` 不包含任何设备或板级结构体；aarch64 专属 tag 与 payload 定义在 `shared/include/arch/aarch64/boot_ext.h`，x86_64 专属定义在 `shared/include/arch/x86_64/boot_ext.h`。
- **多设备共存与多实例**：支持同一启动中组合任意不同 `type`，也允许需要多实例的 `type` 重复出现；但**单例记录**（如 `BOOT_EXT_A64_RP1_PCI`、`BOOT_EXT_A64_Q8B_USB`）由消费者显式拒绝 `count > 1`。
- **单设备独立演进与精确尺寸规则**：
  - 当前 `rev == 1` 的记录采用固定结构体布局，消费者强制校验 `hdr->rev == 1 && hdr->size == sizeof(struct boot_ext_<dev>)`（例如 `boot_ext_rp1_pci` = 56B，`boot_ext_q8b_usb` = 24B）。
  - 未来若单设备向 payload 尾部追加字段，递增 `rev`（例如 `rev == 2`），新消费者按 `rev` 分发并校验对应最小/精确长度，老设备与其他架构不受影响。
- **Fail-Closed 语义**：未设置 `BOOT_EXT_FLAG_REQUIRED` 的未知 `type` 自动按 `size` 跳过；设置 `BOOT_EXT_FLAG_REQUIRED` 的记录若不被内核识别或未通过前置校验，必须在启动早期 fail-closed 停机（见 5.3）。

## 4. 物理内存分配、缓存维护与生命周期

### 4.1 分配位置与两档策略（UEFI Loader 侧）

所有扩展区内存均在 **UEFI Bootloader 侧 EBS 之前** 分配，内核侧只读消费、不做动态分配。Loader 使用内部静态状态追踪缓冲区（不暴露 `capacity` 给内核）：

```c
/* boot/uefi/arch/aarch64/boot.c 内部状态 */
static efi_physical_address_t aarch64_ext_phys;   /* 仅外置态非 0；同页内联态恒为 0 */
static uintn_t                aarch64_ext_pages;  /* 仅外置态非 0；同页内联态恒为 0 */
static uint32_t               aarch64_ext_cap;    /* 当前可用容量（默认 3840） */
```

1. **未追加任何扩展记录时（零成本、完全兼容）**：
   - `arch_init_handoff()` 仍只分配 1 页 4 KiB（`aarch64_ctx_phys`，`EfiLoaderData`，全页清零），调 `boot_context_init(ctx)`。
   - `ctx->ext` 保持全 0、`BOOT_CONTEXT_HAS_EXT` 保持清零；`aarch64_ext_phys = 0`、`aarch64_ext_pages = 0`、`aarch64_ext_cap = AARCH64_PAGE_SIZE - 256`（3840B）。
   - 无扩展启动（如 `qemu-virt`、非 USB 的 `dragon-q8b`）在 `boot/uefi/main.c` 中直接通过 `boot_context_valid(ctx)`，无任何额外开销。
2. **默认同页内联（总扩展 ∈ (0, 3840] 字节，零额外分配）**：
   - 首次调用 `aarch64_boot_ext_append()` 且所需长度 `<= 3840` 时，直接写入同页尾部 `[aarch64_ctx_phys + 256, aarch64_ctx_phys + 4096)`；写入成功后设置 `ctx->ext.phys = aarch64_ctx_phys + 256`、`ctx->ext.size = new_size`、`ctx->ext.reserved = 0`，并置位 `BOOT_CONTEXT_HAS_EXT`。
   - **严格不变量**：同页内联态下 `aarch64_ext_phys == 0 && aarch64_ext_pages == 0`，确保 `arch_release()` 不会误二次释放 `aarch64_ctx_phys`，`flush_handoff_caches()` 也不会重复 flush 同一页。
3. **超页自动扩容（总扩展 ∈ (3840, 65536] 字节，独立连续物理页）**：
   - 当 `cur_size + rec_size > aarch64_ext_cap` 时：
     - 先检查 `cur_size + rec_size <= BOOT_EXT_MAX_SIZE`，计算 `new_pages = (needed + AARCH64_PAGE_SIZE - 1) / AARCH64_PAGE_SIZE`，强制校验 `new_pages <= BOOT_EXT_MAX_SIZE / AARCH64_PAGE_SIZE`（≤ 16 页，防乘法溢出）。
     - 调用 `alloc_handoff_pages(new_pages, &new_phys)`（`BS->AllocatePages(AllocateMaxAddress, EfiLoaderData, ...)`，自动落在 `[0, AARCH64_BOOT_MAP_END)` 且避开 `[AARCH64_BOOT_BLOCK_BASE, AARCH64_BOOT_BLOCK_END)`）。
     - 清零新页，将已有 `cur_size` 字节 `memcpy` 到 `new_phys`，追加新记录；若此前已处于外置态（`aarch64_ext_phys != 0`），释放旧外置页；更新 `aarch64_ext_phys = new_phys`、`aarch64_ext_pages = new_pages`、`aarch64_ext_cap = (uint32_t)(new_pages * AARCH64_PAGE_SIZE)`，并同步更新 `ctx->ext.phys = new_phys`、`ctx->ext.size = cur_size + rec_size`、`ctx->flags |= BOOT_CONTEXT_HAS_EXT`。
   - **失败清理**：`arch_release()` 在 `aarch64_ext_phys != 0` 时调用 `BS->FreePages(aarch64_ext_phys, aarch64_ext_pages)` 并清零状态。

### 4.2 MMIO 冲突检查、EBS 前自检与真机缓存一致性

1. **MMIO 重叠检查与 EBS 前流自检（`boot/uefi/arch/aarch64/boot.c` 的 `arch_build_memory()`）**：
   - 若 `aarch64_ext_pages != 0`，执行 `range_overlaps_mmio((uint64_t)aarch64_ext_phys, (uint64_t)aarch64_ext_pages * AARCH64_PAGE_SIZE, ctx)`，重叠则拒绝并返回 `EFI_SECURITY_VIOLATION`。
   - 若 `(ctx->flags & BOOT_CONTEXT_HAS_EXT) != 0`，在 EBS 前调用 `boot_ext_validate_stream((const void *)(uintptr_t)ctx->ext.phys, ctx->ext.size)` 自检；失败则在 UEFI 控制台打印明确错误并中止启动，避免进入 `head.S` 后无串口静默停机。
2. **D-cache 清理到 PoC（`boot/uefi/arch/aarch64/cache_handoff.h`）**：
   - 同页内联态：`aarch64_flush_handoff_caches()` 清理 `ctx_phys` 整页（4 KiB）已完全覆盖。
   - 外置态：`struct aarch64_handoff_cache_regions` 增加 `uint64_t ext_phys` 与 `uint64_t ext_pages` 字段；当 `ext_phys != 0 && ext_pages != 0`（且 `ext_pages <= BOOT_EXT_MAX_SIZE / page_size`）时，对其执行 `dc civac` + `dsb sy`。同页内联态因 `aarch64_ext_phys == 0` 自动跳过。

### 4.3 内核侧访问方式、页表生命周期与 PMM 保护

- **aarch64 生命周期边界（关键约束）**：
  - `boot/uefi/arch/aarch64/boot.c` 以 `EfiLoaderData` 分配 `ctx` 与外置 `ext` 页。`kernel/arch/aarch64/memory/ram_core.c` 仅将 `AARCH64_EFI_CONVENTIONAL_MEMORY`（type 7）纳入 `aarch64_ram_map`，而 `kernel/arch/aarch64/memory/runtime_tree.c` 的 M1 `TTBR1` 仅映射 `B`（boot block）、`D`（device windows）和 `R`（type 7 RAM）。
  - 因此，**`EfiLoaderData` 不会被 PMM 回收覆写，但也不保证映射到 M1 `TTBR1` 高半区直映中**。
  - 在启动阶段 0–6（`boot-5` 为用户态切换/清空 `TTBR0` 之前），内核通过 **TTBR0 M0 恒等映射**以物理地址读取 `ctx->ext.phys`（与现有 `dtb.c` / `boot_mmio.c` 一致），**禁止在 M1 后对 `ctx->ext.phys` 使用 `Phy_To_Virt()`**。
  - 所有需要持久使用的平台/设备信息必须在 `boot-5` 前完成解析并拷贝至内核静态或堆内存；若未来需要提前撤除低半区恒等映射，须在 `arch_early_init` / `arch_boot_memory` 将 TLV 字节流整体拷贝至内核缓冲区或显式纳入 M1 映射，而非简单替换地址转换钩子。
- **x86_64 与 KASan 约束**：
  - `kernel/kasan/kasan_boot.c` 的 `kasan_boot_entry()` 仅拷贝 216 字节固定核心头（`kasan_boot_ctx_copy = *bootctx`），不再受 aarch64 设备数量影响。
  - x86_64 侧在插桩 C 代码中访问 `ctx->ext.phys`（包括 `arch_boot_ext_check_required()`）时，必须通过 `Phy_To_Virt(ctx->ext.phys)`（x86_64 高半区直映覆盖低 32 MiB handoff 区间）或在无插桩 TU 中访问，禁止在插桩 C 代码中直接解引用低半区物理地址。

## 5. 校验与 Fail-Closed 契约

### 5.1 核心头基础校验（`boot_context_valid`）

保持 `static inline __attribute__((always_inline))`、零 libc 依赖：

- `ctx != NULL && ctx->magic == BOOT_CONTEXT_MAGIC`。
- 若 `ctx->version == BOOT_CONTEXT_VERSION_V3`：要求 `ctx->size == BOOT_CONTEXT_V3_SIZE`（200）且 `(ctx->flags & BOOT_CONTEXT_HAS_EXT) == 0`。
- 若 `ctx->version == BOOT_CONTEXT_VERSION`（6）：要求 `ctx->size == BOOT_CONTEXT_SIZE`（216），且：
  - 若 `(ctx->flags & BOOT_CONTEXT_HAS_EXT) == 0`：要求 `ctx->ext.phys == 0 && ctx->ext.size == 0 && ctx->ext.reserved == 0`；
  - 若 `(ctx->flags & BOOT_CONTEXT_HAS_EXT) != 0`：要求 `ctx->ext.phys != 0`、`(ctx->ext.phys & 7u) == 0`、`ctx->ext.size >= sizeof(struct boot_ext_header)`、`ctx->ext.size <= BOOT_EXT_MAX_SIZE`、`(ctx->ext.size & 7u) == 0`、`ctx->ext.reserved == 0`。
- 其他版本号一律返回 `false`。

### 5.2 Pre-MMU 校验顺序与流完整性（`kernel/arch/aarch64/boot/early_mmu.c`）

`aarch64_boot_validate_handoff(const struct boot_context *ctx)` 运行在 `.boot.text.early_mmu`（Pre-MMU 低地址段），**严格遵循“先校验跨度，再读取字段”**：

1. 校验基础头跨度：`aarch64_boot_handoff_span_valid(ctx_pa, BOOT_CONTEXT_V3_SIZE)`（覆盖偏移 `0..199`，包含 `magic`/`version`/`size`）。
2. 仅读取 `ctx->magic`、`ctx->version`、`ctx->size`，确认 `magic == BOOT_CONTEXT_MAGIC` 且 `(version == 3 && size == 200) || (version == 6 && size == 216)`。
3. **先**校验完整核心头跨度：`aarch64_boot_handoff_span_valid(ctx_pa, ctx->size)`（确保偏移 `200..215` 在合法映射与非 boot-block 区间内），**再**调用 `boot_context_valid(ctx)`。
4. 校验早期 MMIO：`aarch64_early_mmio_valid(ctx)`。
5. 若 `(ctx->flags & BOOT_CONTEXT_HAS_EXT) != 0`：
   - 校验扩展区跨度：`aarch64_boot_handoff_span_valid(ctx->ext.phys, ctx->ext.size)`；
   - **通用区间不相交校验**（覆盖同页与跨页重叠）：令 `ctx_end = ctx_pa + ctx->size`、`ext_end = ext_pa + ctx->ext.size`，要求 `!(ext_pa < ctx_end && ext_end > ctx_pa)`；
   - 校验 `[ext_pa, ext_end)` 不与早期 MMIO 设备窗口（`[device_base, device_base + (device_blocks << 21))`）及固件控制台 2 MiB 块重叠；
   - 调用 `boot_ext_validate_stream((const void *)(uintptr_t)ctx->ext.phys, ctx->ext.size)` 线性扫描所有 TLV 记录：
     - 每条记录满足 `rem >= sizeof(struct boot_ext_header)`、`hdr->type != 0`、`hdr->reserved == 0`、`(hdr->flags & ~BOOT_EXT_FLAG_REQUIRED) == 0`、`hdr->size >= sizeof(struct boot_ext_header)`、`(hdr->size & 7u) == 0`、`hdr->size <= rem`；
     - 总记录数 `<= BOOT_EXT_MAX_RECORDS`；
     - 结束时 `offset == ctx->ext.size`（无截断、无尾部残留）。
6. 任一条件失败，返回 `false`，由 `head.S` 沿用既有 fail-closed 停机契约（halt，不发布 UART）。

注：`kernel/arch/aarch64/boot/main.c:493` 对 `boot_context` 尺寸的日志/检查以 `ctx->size >= BOOT_CONTEXT_V3_SIZE` 与 `boot_context_valid(ctx)` 为准，同步核对确保覆盖 216 字节核心头。

### 5.3 `BOOT_EXT_FLAG_REQUIRED` 双架构统一 Fail-Closed 契约

为杜绝“未知或畸形 `REQUIRED` 记录被静默忽略或降级回退”的漏洞：

- **双架构统一入口**：在 `kernel/core/main.c` 中紧随 `arch_early_init(bootctx)` 调用架构接口 `int arch_boot_ext_check_required(const struct boot_context *bootctx)`（声明在 `kernel/include/arch/boot.h`）；返回非 0 时立即记录 `log_err` 并调用 `boot_failure_stop("boot", "boot-ext", rc, -1, -1)` 停机。
- **x86_64 实现**：若 `HAS_EXT` 置位，先通过 `Phy_To_Virt(bootctx->ext.phys)` 校验 `boot_ext_validate_stream()`（失败返回 `-EINVAL`）；遍历所有记录，**当前 x86_64 若遇到任意带 `BOOT_EXT_FLAG_REQUIRED` 的记录一律返回 `-ENOTSUP`（fail-closed）**，非 `REQUIRED` 未知记录跳过。
- **aarch64 实现**：若 `HAS_EXT` 置位，先校验 `boot_ext_validate_stream()`（失败返回 `-EINVAL`）；遍历所有记录，统计单例 `type` 出现次数：
  - `BOOT_EXT_A64_Q8B_USB`：允许出现最多 1 次；若出现，必须满足 `aarch64_q8b_usb_handoff_valid()`（见 7.1）；否则返回 `-EINVAL`。
  - `BOOT_EXT_A64_RP1_PCI`：允许出现最多 1 次；若出现且带 `REQUIRED`（或格式不符 `rev == 1 && size == 56`），须校验通过，否则返回 `-EINVAL`。
  - 其他带 `BOOT_EXT_FLAG_REQUIRED` 的未知 `type` 一律返回 `-ENOTSUP`。
- **所有消费者防降级规则**：`arch_boot_disk_profile_id()`、`aarch64_q8b_xhci_prepare()`、`aarch64_rp1_pcie_prepare()` 在 `HAS_EXT` 置位时，**必须先校验 `boot_ext_validate_stream()`**；若流损坏或单例重复，必须返回负错误码，绝不可当作“记录不存在”降级到默认路径或首盘挂载。

## 6. Freestanding API 设计（`shared/include/core/boot_ext.h`）

所有内联函数严格 freestanding、零 libc 依赖（严禁调用 `memcpy`/`memset` 或引用 `<errno.h>`），供 UEFI loader、`.boot.text.early_mmu`、内核和 `hosttests` 共同使用：

```c
/* Pre-MMU 可安全内联：禁止编译器生成高半区非内联调用 */
static inline __attribute__((always_inline)) bool boot_ext_validate_stream(
    const void *base, uint32_t size);

/* 遍历记录：cur == NULL 返回首条，否则返回下一条；末尾或非法返回 NULL */
static inline const struct boot_ext_header *boot_ext_next(
    const void *base, uint32_t size, const struct boot_ext_header *cur);

/* 按 type 和第 index 个实例查找记录；调用前须保证流已通过 validate */
static inline const struct boot_ext_header *boot_ext_find(
    const void *base, uint32_t size, uint32_t type, uint32_t index);

/* 统计指定 type 的出现次数（用于单例唯一性校验） */
static inline uint32_t boot_ext_count(
    const void *base, uint32_t size, uint32_t type);

/* 纯内存追加（返回 enum boot_ext_status，不负责页扩容） */
static inline int boot_ext_append_raw(
    void *base, uint32_t capacity, uint32_t *size_inout,
    uint32_t type, uint16_t rev, uint16_t flags,
    const void *payload, uint32_t payload_size);
```

`boot_ext_append_raw()` 的精确校验与写入契约：
- 校验 `base != NULL`、`size_inout != NULL`、`type != 0`、`(flags & ~BOOT_EXT_FLAG_REQUIRED) == 0`、`payload_size == 0 || payload != NULL`；
- 校验 `*size_inout <= capacity`、`(*size_inout & 7u) == 0`、`(capacity & 7u) == 0`、`capacity <= BOOT_EXT_MAX_SIZE`；
- 防 `uint32_t` 溢出：校验 `payload_size <= BOOT_EXT_MAX_SIZE - (uint32_t)sizeof(struct boot_ext_header)`，再按 8 字节向上对齐 `aligned_payload = (payload_size + 7u) & ~7u`，`rec_size = sizeof(struct boot_ext_header) + aligned_payload`；
- 扫描现有记录计数（或由已有流校验确认），若当前记录数 `>= BOOT_EXT_MAX_RECORDS` 返回 `BOOT_EXT_ERR_LIMIT`；
- 若 `rec_size > capacity - *size_inout` 或 `rec_size > BOOT_EXT_MAX_SIZE - *size_inout` 返回 `BOOT_EXT_ERR_NOSPC`；
- 用手写字节循环拷贝 `payload`，并将尾部填充区间 `[payload_size, aligned_payload)` **显式清零**，写入 `boot_ext_header`，更新 `*size_inout += rec_size`，返回 `BOOT_EXT_OK`。

## 7. 现有设备、通用层与构建清单迁移

### 7.1 `rp1_pci` 与 `q8b_usb` 迁出 `bootinfo.h`

新建 `shared/include/arch/aarch64/boot_ext.h`：

```c
#define BOOT_EXT_A64_RP1_PCI   BOOT_EXT_TYPE(BOOT_EXT_NS_AARCH64, 1u)
#define BOOT_EXT_A64_Q8B_USB   BOOT_EXT_TYPE(BOOT_EXT_NS_AARCH64, 2u)

struct boot_rp1_pci_info { /* 字段与现有定义完全一致（40B） */ };
struct boot_q8b_usb_info { /* 字段与现有定义完全一致（8B） */ };

struct boot_ext_rp1_pci {
    struct boot_ext_header hdr;   /* 16B */
    struct boot_rp1_pci_info info;/* 40B -> total 56B */
};

struct boot_ext_q8b_usb {
    struct boot_ext_header hdr;   /* 16B */
    struct boot_q8b_usb_info info;/* 8B  -> total 24B */
};
```

- **RPi5 RP1 PCI**：
  - `boot/uefi/arch/aarch64/rp1_pci.h`、`rp1_pci.c`、`kernel/include/arch/aarch64/rp1_pcie.h` 改为 `#include <arch/aarch64/boot_ext.h>`。
  - `boot/uefi/arch/aarch64/boot.c` 在 `arch_fill_firmware()` 中调用 `aarch64_boot_ext_append(ctx, BOOT_EXT_A64_RP1_PCI, 1u, 0u, &rp1_tmp, sizeof(rp1_tmp))`。
  - `kernel/arch/aarch64/bus/rp1_pcie_hw.c` 改为校验流 + 单例查询 `BOOT_EXT_A64_RP1_PCI`（要求 `count <= 1`、`rev == 1`、`size == sizeof(struct boot_ext_rp1_pci)`）。
- **Dragon Q8B USB（保持完整 Fail-Closed 语义）**：
  - `boot/uefi/arch/aarch64/boot.c` 的 `fill_dragon_q8b_acpi()` 在匹配到 USB 路由后，先调用 `aarch64_boot_ext_append(ctx, BOOT_EXT_A64_Q8B_USB, 1u, BOOT_EXT_FLAG_REQUIRED, &q8b_info, sizeof(q8b_info))`；**若追加失败（例如扩容 OOM），必须立即打印错误并返回 `EFI_LOAD_ERROR` 中止启动**，绝不可在保留 `BOOT_CONTEXT_HAS_BOOT_DEVICE` 的情况下继续进入内核。
  - 在 `shared/include/arch/aarch64/boot_ext.h` 提供 `aarch64_q8b_usb_handoff_valid(const struct boot_context *ctx, const struct boot_q8b_usb_info **out)`：校验流合法、`BOOT_EXT_A64_Q8B_USB` 唯一（`count == 1`）、`(hdr->flags & BOOT_EXT_FLAG_REQUIRED) != 0`、`hdr->rev == 1`、`hdr->size == sizeof(struct boot_ext_q8b_usb)`、`info.profile_id != 0`、`info.reserved == 0`，以及完整的 `HAS_ACPI`、`HAS_BOOT_DEVICE`、`signature_type == 2`、`partition_number != 0`、`partition_size_lba != 0`、非零 16B `partition_guid`（与原 v5 `boot_context_valid()` 强校验逐条等价）。
  - **白名单职责分工**：`aarch64_q8b_usb_handoff_valid()` 与 `arch_boot_ext_check_required()` 校验上述协议格式与必备上下文不变量；`q8b_usb_profile_lookup(profile_id)` 白名单匹配留在 `kernel/arch/aarch64/driver/q8b_xhci_resources.c`（未知 `profile_id` 返回 `-ENODEV` 且不发布 Q8B 块盘；随后 `fs_boot_mounts()` 因 `profile_id > 0` 拒绝回退首盘并以 `-ENODEV` 停机），既维持完整 fail-closed，又与 `test_q8b_xhci_resources.c` 及 `test_gpt_bootdev.c` 的模块边界完全一致。

### 7.2 解除 `kernel/fs/boot.c` 的板级耦合

在 `kernel/include/arch/boot.h` 增加架构中立接口：

```c
int arch_boot_disk_profile_id(const struct boot_context *bootctx,
                              uint32_t *profile_id_out);
```

- 返回 `0` 且 `*profile_id_out == 0`：普通启动（按既有 GUID/首盘逻辑）。
- 返回 `0` 且 `*profile_id_out > 0`：带限定来源 profile 的启动，传给 `mount_disk_by_guid(bootctx, profile_id)`。
- 返回负错误码（如 `-EINVAL`）：扩展流损坏或 Q8B 交接畸形，`fs_boot_mounts()` 立即 `boot_failure_stop("fs", "root", rc, -1, -1)`，**严禁回退首盘**。
- `x86_64` 默认实现返回 `0`（`*profile_id_out = 0`）；`aarch64` 实现先校验 `HAS_EXT` 流合法性，若存在 `BOOT_EXT_A64_Q8B_USB` 则通过 `aarch64_q8b_usb_handoff_valid()` 提取 `profile_id`。

### 7.3 全仓同步修改与构建清单

以下位置须在重构时一并同步更新：

- **共享 ABI `_Static_assert` 与版本构造点**：
  - `boot/uefi/main.c`（L11–24）、`kernel/core/main.c`（L11–22）：移除 `V4/V5`、`rp1_pci`、`q8b_usb` 断言，改为锁定 `BOOT_CONTEXT_VERSION == 6u`、`BOOT_CONTEXT_SIZE == 216u`、`offsetof(struct boot_context, ext) == 200`。
  - 既有宿主测试中硬编码 `BOOT_CONTEXT_VERSION` + `BOOT_CONTEXT_V3_SIZE` 的 4 处构造点：`hosttests/cases/test_pmm_boot_reservation.c`、`test_boot_contract_sequence.c`、`test_aarch64_topology_parse.c`、`test_aarch64_device_window.c`（统一改用 `BOOT_CONTEXT_VERSION_V3` 或 `BOOT_CONTEXT_SIZE`）。
- **UEFI 构建输入与增量缓存键**：
  - `mk/components/uefi.mk`（`UEFI_BOOT_INPUTS`）：公共列表加入 `shared/include/core/boot_ext.h`；aarch64 列表加入 `shared/include/arch/aarch64/boot_ext.h` 与 `boot/uefi/arch/aarch64/cache_handoff.h`。
  - `boot/uefi/Makefile`：公共依赖加入 `shared/include/core/boot_ext.h`；`UEFI_LAYOUT_HEADERS` 加入 `shared/include/arch/aarch64/boot_ext.h` 与 `boot/uefi/arch/aarch64/cache_handoff.h`，确保头文件修改能正确触发 `.aarch64_layout_cfg` 失效与重编。

## 8. 明确不做（Non-Goals）

- 不在本次重构中把 `early_mmio`、`graphics`、`memory`、`firmware` 等现有 v3 核心字段迁入 TLV（保持 `head.S` 汇编偏移和早期路径零改动）。
- 不引入动态设备树修补（DTB overlay / `fdt_setprop`）作为通用 handoff 通道——Dragon Q8B 等纯 ACPI 平台没有 DTB，TLV 扩展区同时覆盖 DTB 与 ACPI 两条启动路径。
- 不支持在内核运行期修改或追加 TLV 扩展区（handoff 严格只读）。

## 9. 验收矩阵

| 层级 | 验收项 |
| --- | --- |
| 宿主测试（`make test-host`） | 1. 同步更新既有受影响测试：`test_bootinfo_abi.c`、`test_aarch64_boot_layout.c`、`test_aarch64_rp1_topology.c`、`test_aarch64_rp1_console.c`、`test_aarch64_uefi_rp1_pci.c`、`test_q8b_xhci_resources.c`、`test_gpt_bootdev.c`、`test_aarch64_handoff_cache.c`（补充外置页 `ext_phys`/`ext_pages` flush 与内联态跳过用例）、`test_pmm_boot_reservation.c`、`test_boot_contract_sequence.c`、`test_aarch64_topology_parse.c`、`test_aarch64_device_window.c`。<br>2. 新增 `hosttests/cases/test_boot_ext_tlv.c`（`@os01-test` + `make regen-test-catalog`），覆盖：空流与无扩展 v6/v3 兼容、单/多记录追加与查找、同类型多实例与单例重复拒绝、非 8B 对齐拒绝、长度溢出/截断拒绝、padding 清零验证、`reserved != 0` / 非法 `flags` 拒绝、超 `MAX_RECORDS` 与 `MAX_SIZE` 拒绝、跨页与 `ctx` 重叠及与早期 MMIO 重叠拒绝、未知可选 tag 跳过、双架构未知 `REQUIRED` tag fail-closed、超 3840B 外置扩容与 `arch_release` 不二次释放、以及 TLV 损坏/缺 `REQUIRED`/重复 Q8B 记录时 `fs_boot_mounts()` 拒绝回退首盘。 |
| 静态与双架构构建 | `make test-static`；`make -j4 kernel.bin` 与 `make -j4 PROFILE=aarch64-clang kernel.bin`；`x86_64` 与 `aarch64` 两套 UEFI loader（含 `AARCH64_PLATFORM=qemu-virt`、`rpi5`、`dragon-q8b`）编译通过；验证改动 `boot_ext.h` 能触发 UEFI 增量重编。 |
| QEMU 回归 | `make test-qemu SUITE=phase-0`（x86_64，含 KASan 路径验证）；aarch64 QEMU virt 引导与 USB 回归，确认无扩展时走默认路径、有扩展时解析正常。 |
| 真机回归（后续实施阶段） | RPi5（`BOOT_EXT_A64_RP1_PCI`）与 Dragon Q8B（`BOOT_EXT_A64_Q8B_USB` + `REQUIRED` 阴性用例）启动日志与根盘挂载行为与重构前完全一致。 |
