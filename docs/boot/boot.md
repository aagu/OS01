# UEFI 引导与内核交接

双架构共用 [boot/uefi/main.c](../../boot/uefi/main.c)。[架构钩子](../../boot/uefi/arch/arch.h)负责内核装载、固件数据采集、内存映射和跳转。引导器与内核共享 [shared/](../../shared/) 中的 ABI。

| 平台 | EFI 程序 | 内核 | 内存图 |
| --- | --- | --- | --- |
| x86_64 | `BOOTX64.EFI` | `kernel.bin`，物理地址 `0x100000` | E820 |
| AArch64 | `BOOTAA64.EFI` | `kernel.elf`，入口为 `AARCH64_BOOT_BLOCK_BASE + 0x80000` | 原始 UEFI 描述符 |

## 固件交接顺序

1. `arch_init_handoff()` 准备交接区。x86_64 的 `boot_context` 位于物理地址 `0x60000`。AArch64 的布局由[启动块配置](../arch.md#启动块平台配置化加载地址层)决定。
2. `read_kernel_file()` 从启动卷读取内核，`arch_load_kernel()` 装载镜像。AArch64 校验 ELF 入口和各加载段范围。
3. 引导器读取 `config.txt`，调用 `arch_setup_graphics()` 和 `arch_fill_firmware()`。x86_64 收集 ACPI RSDP，AArch64 按平台处理 FDT 或 ACPI 表。
4. 获取 UEFI 内存图，调用 `arch_build_memory()` 并校验交接数据。若 `ExitBootServices()` 因 map key 失效失败，重新获取内存图后重试。
5. `arch_enter_kernel()` 将控制权和交接区物理地址传给架构入口。AArch64 通过 `x0` 传递地址。随后进入[共享内核启动流程](../architecture.md#内核启动顺序)。

## 引导参数结构及关键 ABI

**⚠️ 关键 ABI 说明**: x86_64 引导器使用 clang `--target=x86_64-pc-win32-coff` 编译（LLP64 数据模型：`sizeof(long)=4`），而内核使用 SysV LP64（`sizeof(long)=8`）。为避免结构体布局不匹配，**`boot_context` 及其子结构中的所有字段必须使用固定大小类型（`uint32_t`、`uint64_t`）**，绝不能使用 `unsigned long`、`unsigned int` 或指针。参见 `shared/include/core/bootinfo.h`（`boot_context` 核心 ABI）与 `shared/include/core/boot_ext.h`（TLV 扩展流 ABI）。

x86_64 和 aarch64 两个 UEFI 引导器都构建同一个 `boot_context` v6 结构体（在 `boot_context_init` 里初始化），magic 为 `BOOT_CONTEXT_MAGIC = 0x4f533031`，version 为 `BOOT_CONTEXT_VERSION`（6），size 等于 `BOOT_CONTEXT_SIZE`（216 字节）。内核通过 `boot_context_valid()` 校验三者后再继续；该校验同时接受 v3（`BOOT_CONTEXT_VERSION_V3` / `BOOT_CONTEXT_V3_SIZE` = 200 字节，且必须未置 `BOOT_CONTEXT_HAS_EXT`）与 v6——v6 下 `BOOT_CONTEXT_HAS_EXT` 置位时还会校验 `ctx->ext` 的 8 字节对齐、尺寸上下界（`>= sizeof(struct boot_ext_header)` 且 `<= BOOT_EXT_MAX_SIZE`）与 `reserved == 0`，未置位时要求 `ext` 三个字段全零。

引导程序传递给内核的引导参数结构如下（使用固定大小类型）：

```c
struct GRAPHICS_INFO
{
    uint32_t HorizontalResolution;
    uint32_t VerticalResolution;
    uint32_t PixelsPerScanLine;
    uint64_t FrameBufferBase;
    uint64_t FrameBufferSize;
};

enum BOOT_CONTEXT_FLAGS {
    BOOT_CONTEXT_HAS_FRAMEBUFFER = 1u << 0,
    BOOT_CONTEXT_HAS_MEMORY_MAP  = 1u << 1,
    BOOT_CONTEXT_HAS_DTB         = 1u << 2,
    BOOT_CONTEXT_HAS_ACPI        = 1u << 3,
    BOOT_CONTEXT_HAS_BOOT_CPU_ID = 1u << 4,
    BOOT_CONTEXT_HAS_BOOT_ENTROPY = 1u << 5,   /* EFI_RNG_PROTOCOL 取回的 32 B */
    BOOT_CONTEXT_HAS_BOOT_DEVICE  = 1u << 6,
    BOOT_CONTEXT_HAS_EARLY_MMIO   = 1u << 7,   /* aarch64 早期 console / device 窗口 */
    BOOT_CONTEXT_CONSOLE_FIRMWARE_CONFIGURED = 1u << 8,
    BOOT_CONTEXT_HAS_EXT          = 1u << 9,   /* v6 TLV 扩展流锚点 */
};

enum BOOT_MEMORY_FORMAT {
    BOOT_MEMORY_FORMAT_UNKNOWN = 0,
    /* 值 1 保留给 x86_64 专属的 BOOT_MEMORY_FORMAT_E820，见 shared/include/arch/x86_64/bootinfo_x86.h */
    BOOT_MEMORY_FORMAT_GENERIC = 2,
    BOOT_MEMORY_FORMAT_UEFI_RAW = 3,
};

struct BOOT_MEMORY_MAP {
    uint64_t entries;              /* 物理地址：条目 / 描述符数组 */
    uint32_t entry_count;
    uint32_t entry_size;
    uint32_t format;
    uint32_t descriptor_version;   /* UEFI 描述符版本，否则为 0 */
};

struct BOOT_FIRMWARE {
    uint64_t dtb;            /* FDT 物理地址（aarch64），否则为 0 */
    uint64_t acpi_rsdp;      /* ACPI RSDP 物理地址（x86_64），否则为 0 */
};

struct boot_device_info {           /* 有效条件：flags & BOOT_CONTEXT_HAS_BOOT_DEVICE */
    uint8_t  partition_guid[16];    /* ESP GPT UniquePartitionGUID 原始字节 */
    uint64_t partition_start_lba;
    uint64_t partition_size_lba;
    uint32_t partition_number;
    uint32_t signature_type;        /* UEFI HD node：1 = MBR，2 = GPT */
};

struct BOOT_EARLY_MMIO {            /* 有效条件：flags & BOOT_CONTEXT_HAS_EARLY_MMIO */
    uint64_t console_base;          /* 早期 UART 物理地址，0 = 架构回退常量 */
    uint64_t device_base;           /* 2 MiB 对齐的 device 窗口基址 */
    uint32_t device_blocks;         /* 窗口大小（2 MiB 块数，>= 1） */
    uint32_t reserved;
};

struct boot_ext_region {            /* 定义见 shared/include/core/boot_ext.h */
    uint64_t phys;                  /* 8 字节对齐物理地址；HAS_EXT 清零时为 0 */
    uint32_t size;                  /* TLV 流总字节数（8 字节对齐，>= 16）；HAS_EXT 清零时为 0 */
    uint32_t reserved;              /* 必须为 0 */
};

struct boot_context {
    uint32_t magic;                 /* = BOOT_CONTEXT_MAGIC (0x4f533031) */
    uint32_t version;               /* = BOOT_CONTEXT_VERSION (6) */
    uint32_t size;                  /* = BOOT_CONTEXT_SIZE (216) */
    uint32_t flags;                 /* BOOT_CONTEXT_HAS_* 位 */
    uint32_t reserved;
    struct GRAPHICS_INFO graphics;
    struct BOOT_MEMORY_MAP memory;
    struct BOOT_FIRMWARE firmware;
    uint64_t boot_cpu_id;
    uint8_t boot_entropy[32];       /* HAS_BOOT_ENTROPY 门控，内核 random_init() 先于 RDRAND/RDSEED 消费 */
    struct boot_device_info boot_device;
    struct BOOT_EARLY_MMIO early_mmio;  /* v3 追加，偏移 176 */
    struct boot_ext_region ext;         /* v6 追加，偏移 = BOOT_CONTEXT_V3_SIZE (200) */
};
```

`struct E820_ENTRY` 与 `BOOT_MEMORY_FORMAT_E820 = 1u` 已移出核心头，只存在于 `shared/include/arch/x86_64/bootinfo_x86.h`。冻结偏移由 `_Static_assert` 钉住（`early_mmio` @ 176、`ext` @ 200、`sizeof == 216`），并由 `test_bootinfo_abi.c` 复钉。

### boot_ext TLV 扩展流（v6）

v6 把平台/设备专属的交接数据全部搬出核心头，放进 `ctx->ext` 指向的 TLV 扩展流；仅当 `flags & BOOT_CONTEXT_HAS_EXT` 置位时有效。

```c
struct boot_ext_header {            /* 16 字节 */
    uint32_t type;                  /* [31:16] 命名空间，[15:0] 记录 ID（0 非法） */
    uint32_t size;                  /* 记录总长：16 B 头 + 载荷 + 填充，8 字节对齐，>= 16 */
    uint16_t rev;                   /* 记录级修订号 */
    uint16_t flags;                 /* bit0 = BOOT_EXT_FLAG_REQUIRED，其余位必须为 0 */
    uint32_t reserved;              /* 必须为 0 */
};
```

* **命名空间**：`BOOT_EXT_NS_COMMON`（0x0000）/ `BOOT_EXT_NS_X86_64`（0x0001）/ `BOOT_EXT_NS_AARCH64`（0x0002），记录类型为 `BOOT_EXT_TYPE(ns, id)`。
* **上限**：`BOOT_EXT_MAX_RECORDS = 64`、`BOOT_EXT_MAX_SIZE = 65536`（64 KiB，16 × 4 KiB 页）。
* **校验与遍历**：`boot_ext_validate_stream()`（always-inline，pre-MMU `.boot.text.early_mmu` 可直接调用）、`boot_ext_find()` / `boot_ext_count()` / `boot_ext_next()`；引导器侧用 `boot_ext_append_raw()` 追加记录。
* **aarch64 已定义记录**（`shared/include/arch/aarch64/boot_ext.h`）：`BOOT_EXT_A64_RP1_PCI`（id 1，载荷 `boot_rp1_pci_info`）、`BOOT_EXT_A64_Q8B_USB`（id 2，载荷 `boot_q8b_usb_info`，带 `BOOT_EXT_FLAG_REQUIRED`）、`BOOT_EXT_A64_PCI_ALLOWLIST`（id 3，载荷 `boot_pci_allowlist_info`，`BOOT_PCI_ALLOWLIST_MAX = 64`）。ACPI 表打包（SPCR / APIC / GTDT / 可选 MCFG）在 `shared/src/acpi_parse.c`。
* **REQUIRED 门禁**：两个架构都在 pre-MMU 阶段对带 `BOOT_EXT_FLAG_REQUIRED` 的记录做 fail-closed 检查（不认识即停），aarch64 侧入口是 `aarch64_boot_ext_check_required_at()`。


## 启动阶段约束

| Spec | 约束 | 实现 |
|------|---------|---------|
| **BOOT-1** CPU 生命周期与 SMP 握手 | percpu 构造 / online / ipi_ready / scheduler_ok 的生产者与消费者分离 | `percpu_init` 只构造不发布；online 以 release 发布、消费端全部 acquire；`ipi_ready=1 ⇒ online=1` 前置断言；x86 两阶段握手；失败 `boot_fatal_cpu()` fail-closed 且资源永不回收；aarch64 runtime online / boot ACK / admission accepted mask 三层资格分离 |
| **BOOT-2** 早期中断与时间设施启动顺序 | 控制器配置、masked handler 注册、中断源启动、CPU IRQ 放行四件事分离 | `IRQF_NO_AUTOEN` masked registration；PIC slave 级联按真实 IMR 语义；控制器 init 阶段**不 sti**；PIT prepare/start 分离；RTC 受控事务（有界校准、所有出口恢复硬件状态）；LAPIC 校准移至 phase4 末一次执行；原子 BSP tick handoff |
| **BOOT-3** 启动失败传播与必需能力检查 | 必需/可选策略可判定，失败可跨架构归因 | 注册错误不再被忽略；required 立即致命停止、optional 警告降级；根挂载与 TTY/PTY 为必需能力；初始任务 stdio 绑定失败即停（详见 [subsys.md](../subsys/subsys.md) 与 [arch.md](../arch.md)） |
| **BOOT-4** 阶段契约与跨架构编排 | 同阶段依赖不靠链接次序，per-CPU 执行位置明确 | 命名阶段常量 + `register_subsys_deps` 依赖声明 + 拓扑预检（缺失 `-ENOENT`、循环 `-ELOOP`）；`subsys_prepare_cpus` 仅在 BSP 执行且只做软件数据结构分配；拆出对称强覆盖钩子 |
| **BOOT-5** 调度启动与系统服务解耦 | 架构机制与公共策略分离，首任务发布原子化 | `vfs_end_bootstrap()` 前置到首任务发布之前，bootstrap 窗口内 `spawn_user_task()` fail-closed；初始用户任务准入校验 + 持锁原子发布；公共用户态编排与后台服务从架构 `sched_boot.c` 剥离到 `kernel/init/userspace.c` / `kernel/init/services.c` |

## 验证

```sh
make test-host
make test-qemu SUITE=boot-contract
make PROFILE=aarch64-clang test-aarch64 MODE=boot-contract
make PROFILE=aarch64-clang test-aarch64 MODE=smp
```

修改引导 ABI 时检查 `hosttests/cases/test_bootinfo_abi.c`。排查失败时先看串口输出中的阶段和组件名，再查[调试指南](../debug/debug.md)。
