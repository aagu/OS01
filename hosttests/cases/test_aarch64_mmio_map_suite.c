/* @os01-test
 * id: test_aarch64_mmio_map_suite
 * layer: host
 * subsystem: memory
 * timing: strict
 * tier: pr
 * link: aarch64-mmio-map-suite
 * scenarios: [memory.aarch64.pcie_ecam, memory.aarch64.virtio_mmio_map]
 */
/*
 * Aggregates:
 *   - test_aarch64_pcie_ecam.c       (17 cases, 237 static asserts)
 *   - test_aarch64_virtio_mmio_map.c ( 4 cases, 28 static asserts)
 */
#include "test_framework.h"
#include <arch/pci.h>
#include <arch/aarch64/pcie.h>
#include <arch/virtio_mmio.h>
#include <arch/aarch64/virtio_mmio.h>
#include <arch/aarch64/dtb.h>
#include <arch/aarch64/rp1_pcie.h>
#include <arch/aarch64/gic.h>
#include <arch/pci_msi.h>
#include <arch/aarch64/pci_msi.h>

extern void gicv2m_msi_set_gic_dev_for_test(struct gic_dev *dev);
extern void gicv2m_msi_reset_for_test(void);
#include <arch/aarch64/page_table.h>
#include <arch/aarch64/boot_direct_map.h>
#include <arch/aarch64/handoff_layout.h>
#include <arch/aarch64/boot_layout.h>
#include <arch/aarch64/uefi_memory_map.h>
#include <arch/aarch64/vmm_gate.h>
#include <arch/mmu.h>
#include <bus/pci/pci.h>
#include <core/bootinfo.h>
#include <log/log.h>
#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

static uint8_t *pt_arena;
static size_t pt_arena_used;
static const size_t pt_arena_size = 2u * 1024u * 1024u;

static uint8_t *mmap_low;
static uint8_t *ecam_arena;
static uint64_t mock_root_pa;
static uint64_t *mock_root;
static unsigned ttbr1_read_count;

static struct aarch64_pcie_topology mock_topo;

static bool s_mock_qemu_virt = false;
bool dtb_is_qemu_virt(void) { return s_mock_qemu_virt; }

int g_log_level = LOG_INFO;
void _log_info_impl(const char *fmt, ...) { (void)fmt; }
void _log_warn_impl(const char *fmt, ...) { (void)fmt; }

/* The production PCI TU allocates the root descriptor on the heap
 * (the 512 B stack-frame budget forbids the 704 B copy on the stack),
 * so the host link needs the slab allocator's entry points. */
void *kmalloc(size_t size)
{
    return malloc(size ? size : 1);
}

size_t kfree(void *ptr)
{
    free(ptr);
    return 1;
}

struct test_efi_desc {
    uint32_t type;
    uint32_t pad;
    uint64_t phys_start;
    uint64_t virt_start;
    uint64_t num_pages;
    uint64_t attribute;
};

uint64_t alloc_4k_page(void)
{
    if (!pt_arena || pt_arena_used + 0x1000u > pt_arena_size) {
        return 0;
    }
    uint64_t pa = pt_arena_used + 0x100000u;
    memset(pt_arena + pt_arena_used, 0, 0x1000u);
    pt_arena_used += 0x1000u;
    return pa;
}

void free_4k_page(uint64_t pa) { (void)pa; }

uint64_t aarch64_read_ttbr1(void)
{
    ttbr1_read_count++;
    return mock_root_pa;
}

void tlb_invalidate_local(uint64_t va) { (void)va; }
void tlb_shootdown_all(uint64_t va) { (void)va; }


static struct aarch64_virtio_mmio_slot mock_slots[AARCH64_VIRTIO_MMIO_MAX];
static uint32_t mock_slot_count;

uint32_t dtb_virtio_mmio_count(void) { return mock_slot_count; }
const struct aarch64_virtio_mmio_slot *dtb_virtio_mmio_get(uint32_t i)
{
    if (i >= mock_slot_count)
        return NULL;
    return &mock_slots[i];
}

const struct aarch64_pcie_topology *aarch64_pcie_topology_get(void)
{
    return &mock_topo;
}

static void setup_fixture(struct boot_context *ctx,
                          const struct test_efi_desc *descs,
                          uint32_t desc_count)
{
    pt_arena = mmap((void *)(uintptr_t)(ARCH_PAGE_OFFSET + 0x100000u),
                    pt_arena_size, PROT_READ | PROT_WRITE,
                    MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    assert_true(pt_arena != MAP_FAILED);
    pt_arena_used = 0;
    s_mock_qemu_virt = false;

    mmap_low = mmap((void *)(uintptr_t)0x20000000u, 0x10000u,
                    PROT_READ | PROT_WRITE,
                    MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    assert_true(mmap_low != MAP_FAILED);
    if (descs && desc_count > 0) {
        memcpy(mmap_low, descs, (size_t)desc_count * sizeof(*descs));
    }

    aarch64_pt_init_locks();
    mock_root_pa = alloc_4k_page();
    mock_root = (uint64_t *)(uintptr_t)(mock_root_pa + ARCH_PAGE_OFFSET);
    ttbr1_read_count = 0;
    memset(&mock_topo, 0, sizeof(mock_topo));

    boot_context_init(ctx);
    ctx->flags = BOOT_CONTEXT_HAS_MEMORY_MAP;
    ctx->memory.entries = (uint64_t)(uintptr_t)mmap_low;
    ctx->memory.entry_size = sizeof(*descs);
    ctx->memory.entry_count = desc_count;
    ctx->memory.format = BOOT_MEMORY_FORMAT_UEFI_RAW;
    ctx->memory.descriptor_version = 1;
}

static void run_isolated(void (*fn)(void))
{
    pid_t pid = fork();
    assert_true(pid >= 0);
    if (pid == 0) {
        fn();
        _exit(__test_stats.failed ? 1 : 0);
    }
    int status = 0;
    assert_eq(pid, waitpid(pid, &status, 0));
    assert_true(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

static void case_zero_roots_graceful_fallback(void)
{
    struct boot_context ctx;
    struct test_efi_desc descs[1] = {
        { .type = AARCH64_UEFI_MEM_CONVENTIONAL, .phys_start = 0x40000000u, .num_pages = 0x1000u }
    };
    setup_fixture(&ctx, descs, 1u);
    assert_eq(0, aarch64_pcie_prepare(&ctx));
    assert_eq(0u, ttbr1_read_count);
    assert_null(arch_pci_backend());
}

static void case_m0_memory_map_bounds(void)
{
    struct boot_context ctx;
    struct test_efi_desc descs[1] = {
        { .type = AARCH64_UEFI_MEM_CONVENTIONAL, .phys_start = 0x40000000u, .num_pages = 0x1000u }
    };
    setup_fixture(&ctx, descs, 1u);
    mock_topo.root_count = 1;
    mock_topo.roots[0].valid = true;
    mock_topo.roots[0].kind = AARCH64_PCIE_CTRL_ECAM_GENERIC;
    mock_topo.roots[0].domain = 0;
    mock_topo.roots[0].bus_start = 0;
    mock_topo.roots[0].bus_end = 1;
    mock_topo.roots[0].reg_cpu_base = 0x10000000ULL;
    mock_topo.roots[0].reg_size = 0x200000ULL;

    /* 1. entries == 0 */
    ctx.memory.entries = 0;
    assert_eq(0, aarch64_pcie_prepare(&ctx));
    assert_null(arch_pci_backend());

    /* 2. entry_size < AARCH64_UEFI_MEM_DESC_MIN_SIZE */
    ctx.memory.entries = (uint64_t)(uintptr_t)mmap_low;
    ctx.memory.entry_size = AARCH64_UEFI_MEM_DESC_MIN_SIZE - 4u;
    assert_eq(0, aarch64_pcie_prepare(&ctx));
    assert_null(arch_pci_backend());

    /* 3. count * stride overflow */
    ctx.memory.entry_size = sizeof(*descs);
    ctx.memory.entry_count = UINT32_MAX;
    ctx.memory.entry_size = 0x10000000u;
    assert_eq(0, aarch64_pcie_prepare(&ctx));
    assert_null(arch_pci_backend());

    /* 4. entries + map_bytes overflow */
    ctx.memory.entries = UINT64_MAX - 16ULL;
    ctx.memory.entry_size = sizeof(*descs);
    ctx.memory.entry_count = 1u;
    assert_eq(0, aarch64_pcie_prepare(&ctx));
    assert_null(arch_pci_backend());

    /* 5. map_end > AARCH64_BOOT_MAP_END */
    ctx.memory.entries = (uint64_t)AARCH64_BOOT_MAP_END - 8ULL;
    ctx.memory.entry_size = sizeof(*descs);
    ctx.memory.entry_count = 1u;
    assert_eq(0, aarch64_pcie_prepare(&ctx));
    assert_null(arch_pci_backend());

    /* 6. Overlap with Boot Block B */
    ctx.memory.entries = (uint64_t)AARCH64_BOOT_BLOCK_BASE;
    ctx.memory.entry_size = sizeof(*descs);
    ctx.memory.entry_count = 1u;
    assert_eq(0, aarch64_pcie_prepare(&ctx));
    assert_null(arch_pci_backend());
}

static void case_ram_pa_limit_and_partial_conflict(void)
{
    struct boot_context ctx;
    struct test_efi_desc descs[2] = {
        { .type = AARCH64_UEFI_MEM_CONVENTIONAL, .phys_start = 0x40000000u, .num_pages = 0x1000u },
        { .type = AARCH64_UEFI_MEM_CONVENTIONAL, .phys_start = 0x12000000u, .num_pages = 1u },
    };
    setup_fixture(&ctx, descs, 2u);

    /* Root 0: overlaps RAM at 0x12000000 */
    mock_topo.roots[0].valid = true;
    mock_topo.roots[0].kind = AARCH64_PCIE_CTRL_ECAM_GENERIC;
    mock_topo.roots[0].domain = 0;
    mock_topo.roots[0].bus_start = 0;
    mock_topo.roots[0].bus_end = 0;
    mock_topo.roots[0].reg_cpu_base = 0x12000000ULL;
    mock_topo.roots[0].reg_size = 0x100000ULL;

    /* Root 1: >= AARCH64_PT_PA_LIMIT (1 TiB) */
    mock_topo.roots[1].valid = true;
    mock_topo.roots[1].kind = AARCH64_PCIE_CTRL_ECAM_GENERIC;
    mock_topo.roots[1].domain = 1;
    mock_topo.roots[1].bus_start = 0;
    mock_topo.roots[1].bus_end = 0;
    mock_topo.roots[1].reg_cpu_base = AARCH64_PT_PA_LIMIT;
    mock_topo.roots[1].reg_size = 0x100000ULL;

    /* Root 2: 4 MiB spanning 2 blocks (0x24000000 and 0x24200000), 2nd block conflicts with Normal RAM block */
    assert_eq(0, aarch64_pt_map_2m_block(mock_root, ARCH_PAGE_OFFSET + 0x24200000ULL,
                                         0x24200000ULL, AARCH64_PT_KERNEL_RW));
    mock_topo.roots[2].valid = true;
    mock_topo.roots[2].kind = AARCH64_PCIE_CTRL_ECAM_GENERIC;
    mock_topo.roots[2].domain = 2;
    mock_topo.roots[2].bus_start = 0;
    mock_topo.roots[2].bus_end = 3;
    mock_topo.roots[2].reg_cpu_base = 0x24000000ULL;
    mock_topo.roots[2].reg_size = 0x400000ULL;

    /* Root 3: clean 2 MiB root at 0x28000000 -> remains enabled */
    assert_true(mmap((void *)(uintptr_t)(ARCH_PAGE_OFFSET + 0x28000000ULL),
                     0x200000ULL, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) != MAP_FAILED);
    mock_topo.roots[3].valid = true;
    mock_topo.roots[3].kind = AARCH64_PCIE_CTRL_ECAM_GENERIC;
    mock_topo.roots[3].domain = 3;
    mock_topo.roots[3].bus_start = 0;
    mock_topo.roots[3].bus_end = 1;
    mock_topo.roots[3].reg_cpu_base = 0x28000000ULL;
    mock_topo.roots[3].reg_size = 0x200000ULL;
    mock_topo.root_count = 4;

    assert_eq(0, aarch64_pcie_prepare(&ctx));

    const struct pci_backend *be = arch_pci_backend();
    assert_not_null(be);
    assert_eq(1u, be->root_count);
    assert_eq(3u, be->roots[0].domain);

    /* Root 2 first block mapped safely, second block untouched Normal RAM */
    uint64_t desc = 0;
    assert_eq(0, aarch64_pt_read_l2_desc(mock_root, ARCH_PAGE_OFFSET + 0x24000000ULL, &desc));
    assert_eq(aarch64_pt_encode_block_desc(0x24000000ULL, AARCH64_PT_KERNEL_RW | AARCH64_PT_DEVICE, 0), desc);
    assert_eq(0, aarch64_pt_read_l2_desc(mock_root, ARCH_PAGE_OFFSET + 0x24200000ULL, &desc));
    assert_eq(aarch64_pt_encode_block_desc(0x24200000ULL, AARCH64_PT_KERNEL_RW, 0), desc);
}

static void case_ecam_access_ranges_and_errors(void)
{
    struct boot_context ctx;
    struct test_efi_desc descs[1] = {
        { .type = AARCH64_UEFI_MEM_CONVENTIONAL, .phys_start = 0x40000000u, .num_pages = 0x1000u }
    };
    setup_fixture(&ctx, descs, 1u);

    /* Map fake ECAM backing at ARCH_PAGE_OFFSET + 0x10000000 (2 MiB, buses 2..3) */
    const uint64_t ecam_pa = 0x10000000ULL;
    ecam_arena = mmap((void *)(uintptr_t)(ARCH_PAGE_OFFSET + ecam_pa),
                      0x200000ULL, PROT_READ | PROT_WRITE,
                      MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    assert_true(ecam_arena != MAP_FAILED);

    mock_topo.root_count = 1;
    mock_topo.roots[0].valid = true;
    mock_topo.roots[0].kind = AARCH64_PCIE_CTRL_ECAM_GENERIC;
    mock_topo.roots[0].domain = 0;
    mock_topo.roots[0].bus_start = 2;
    mock_topo.roots[0].bus_end = 3;
    mock_topo.roots[0].reg_cpu_base = ecam_pa;
    mock_topo.roots[0].reg_size = 0x200000ULL;
    mock_topo.roots[0].range_count = 3;
    mock_topo.roots[0].ranges[0] = (struct aarch64_pcie_range){
        .space = PCI_SPACE_IO, .prefetchable = false,
        .pci_base = 0x0ULL, .cpu_base = 0x3eff0000ULL, .size = 0x10000ULL
    };
    mock_topo.roots[0].ranges[1] = (struct aarch64_pcie_range){
        .space = PCI_SPACE_MMIO32, .prefetchable = false,
        .pci_base = 0x10000000ULL, .cpu_base = 0x10000000ULL, .size = 0x2eff0000ULL
    };
    mock_topo.roots[0].ranges[2] = (struct aarch64_pcie_range){
        .space = PCI_SPACE_MMIO64, .prefetchable = true,
        .pci_base = 0x8000000000ULL, .cpu_base = 0x8000000000ULL, .size = 0x8000000000ULL
    };

    assert_eq(0, aarch64_pcie_prepare(&ctx));

    /* Verify Device 2 MiB descriptor installed before SMP */
    uint64_t desc = 0;
    assert_eq(0, aarch64_pt_read_l2_desc(mock_root, ARCH_PAGE_OFFSET + ecam_pa, &desc));
    assert_eq(aarch64_pt_encode_block_desc(ecam_pa, AARCH64_PT_KERNEL_RW | AARCH64_PT_DEVICE, 0), desc);

    const struct pci_backend *be = arch_pci_backend();
    assert_not_null(be);
    assert_eq(4092u, be->max_config_offset);

    /* Verify ECAM offset encoding for bus=3 (bus - bus_start = 1), slot=4, fn=2, offset=0xFFC */
    uint64_t expected_off = (1ULL << 20) | (4ULL << 15) | (2ULL << 12) | 0xFFCU;
    *(volatile uint32_t *)(ecam_arena + expected_off) = 0x12345678U;

    enum pci_error_scope scope = PCI_ERROR_ROOT;
    uint32_t val = 0;
    assert_eq(0, be->read32(0, 3, 4, 2, 0xFFC, &val, &scope));
    assert_eq(0x12345678U, val);
    assert_eq(PCI_ERROR_FUNCTION, scope);

    assert_eq(0, be->write32(0, 3, 4, 2, 0x100, 0xCAFEBABEU, &scope));
    uint64_t off100 = (1ULL << 20) | (4ULL << 15) | (2ULL << 12) | 0x100ULL;
    assert_eq(0xCAFEBABEU, *(volatile uint32_t *)(ecam_arena + off100));

    /* Error scopes */
    assert_eq(-ENODEV, be->read32(1, 3, 4, 2, 0, &val, &scope));
    assert_eq(PCI_ERROR_ROOT, scope);
    assert_eq(-EINVAL, be->read32(0, 1, 0, 0, 0, &val, &scope)); /* bus < bus_start */
    assert_eq(PCI_ERROR_FUNCTION, scope);
    assert_eq(-EINVAL, be->read32(0, 4, 0, 0, 0, &val, &scope)); /* bus > bus_end */
    assert_eq(-EINVAL, be->read32(0, 2, 32, 0, 0, &val, &scope));
    assert_eq(-EINVAL, be->read32(0, 2, 0, 8, 0, &val, &scope));
    assert_eq(-EINVAL, be->read32(0, 2, 0, 0, 4096, &val, &scope));
    assert_eq(-EINVAL, be->read32(0, 2, 0, 0, 0x102, &val, &scope));

    /* route_gsi == -ENOTSUP */
    struct pci_device dummy_dev;
    memset(&dummy_dev, 0, sizeof(dummy_dev));
    assert_eq(-ENOTSUP, be->route_gsi(&dummy_dev, &val));

    /* bus_range */
    uint8_t bs = 0, be_num = 0;
    assert_eq(0, be->bus_range(0, &bs, &be_num));
    assert_eq(2, bs);
    assert_eq(3, be_num);
    assert_eq(-ENODEV, be->bus_range(1, &bs, &be_num));

    /* translate_resource for IO / MMIO32 / MMIO64 */
    uint64_t cpu_pa = 0;
    assert_eq(0, be->translate_resource(0, PCI_SPACE_IO, 0x1000ULL, 0, &cpu_pa));
    assert_eq(0x3eff1000ULL, cpu_pa);
    assert_eq(0, be->translate_resource(0, PCI_SPACE_MMIO32, 0x10004000ULL, 0x1000ULL, &cpu_pa));
    assert_eq(0x10004000ULL, cpu_pa);
    assert_eq(0, be->translate_resource(0, PCI_SPACE_MMIO64, 0x8000001000ULL, 0, &cpu_pa));
    assert_eq(0x8000001000ULL, cpu_pa);
    assert_eq(-ENOENT, be->translate_resource(0, PCI_SPACE_MMIO32, 0x70000000ULL, 0, &cpu_pa));
    assert_eq(-EOVERFLOW, be->translate_resource(0, PCI_SPACE_MMIO64, UINT64_MAX - 4ULL, 16ULL, &cpu_pa));
}

static void case_ecam_interrupt_map_routing(void)
{
    struct boot_context ctx;
    struct test_efi_desc descs[1] = {
        { .type = AARCH64_UEFI_MEM_CONVENTIONAL, .phys_start = 0x40000000u, .num_pages = 0x1000u }
    };
    setup_fixture(&ctx, descs, 1u);

    const uint64_t ecam_pa = 0x10000000ULL;
    ecam_arena = mmap((void *)(uintptr_t)(ARCH_PAGE_OFFSET + ecam_pa),
                      0x200000ULL, PROT_READ | PROT_WRITE,
                      MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    assert_true(ecam_arena != MAP_FAILED);

    mock_topo.root_count = 1;
    mock_topo.roots[0].valid = true;
    mock_topo.roots[0].kind = AARCH64_PCIE_CTRL_ECAM_GENERIC;
    mock_topo.roots[0].domain = 0;
    mock_topo.roots[0].bus_start = 0;
    mock_topo.roots[0].bus_end = 1;
    mock_topo.roots[0].reg_cpu_base = ecam_pa;
    mock_topo.roots[0].reg_size = 0x200000ULL;
    mock_topo.roots[0].has_int_map = true;
    mock_topo.roots[0].int_map_mask[0] = 0x1800U;
    mock_topo.roots[0].int_map_mask[3] = 0x7U;
    mock_topo.roots[0].int_map_count = 2;
    mock_topo.roots[0].int_map[0] = (struct aarch64_pcie_intmap_entry){
        .addr_hi = 0x0800U, .int_pin = 1U, .gic_intid = 36U
    };
    mock_topo.roots[0].int_map[1] = (struct aarch64_pcie_intmap_entry){
        .addr_hi = 0x0800U, .int_pin = 2U, .gic_intid = 37U
    };

    assert_eq(0, aarch64_pcie_prepare(&ctx));
    const struct pci_backend *be = arch_pci_backend();
    assert_not_null(be);

    struct pci_device dev;
    memset(&dev, 0, sizeof(dev));
    dev.domain = 0;
    dev.bus = 0;
    dev.slot = 1;
    dev.fn = 0;

    uint32_t gsi = 0;
    /* pin == 0 -> -ENOTSUP */
    *(volatile uint32_t *)(ecam_arena + (1ULL << 15) + 0x3CU) = 0x00000000U;
    assert_eq(-ENOTSUP, be->route_gsi(&dev, &gsi));

    /* pin == 1 (INTA) -> INTID 36 */
    *(volatile uint32_t *)(ecam_arena + (1ULL << 15) + 0x3CU) = 0x00000100U;
    assert_eq(0, be->route_gsi(&dev, &gsi));
    assert_eq(36U, gsi);

    /* pin == 2 (INTB) -> INTID 37 */
    *(volatile uint32_t *)(ecam_arena + (1ULL << 15) + 0x3CU) = 0x00000200U;
    assert_eq(0, be->route_gsi(&dev, &gsi));
    assert_eq(37U, gsi);

    /* unmapped pin == 3 -> -ENOENT */
    *(volatile uint32_t *)(ecam_arena + (1ULL << 15) + 0x3CU) = 0x00000300U;
    assert_eq(-ENOENT, be->route_gsi(&dev, &gsi));

    /* unknown domain -> -ENODEV */
    dev.domain = 1;
    assert_eq(-ENODEV, be->route_gsi(&dev, &gsi));
}

static void case_ecam_mmio_window_bounds_and_isolation(void)
{
    struct boot_context ctx;
    /* RAM at 0x40000000..0x42000000 and 0x30000000..0x30200000 (conflict with root 0 range[2]) */
    struct test_efi_desc descs[2] = {
        { .type = AARCH64_UEFI_MEM_CONVENTIONAL, .phys_start = 0x40000000u, .num_pages = 0x2000u },
        { .type = AARCH64_UEFI_MEM_CONVENTIONAL, .phys_start = 0x30000000u, .num_pages = 0x200u },
    };
    setup_fixture(&ctx, descs, 2u);

    assert_true(mmap((void *)(uintptr_t)(ARCH_PAGE_OFFSET + 0x10000000ULL),
                     0x200000ULL, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) != MAP_FAILED);
    assert_true(mmap((void *)(uintptr_t)(ARCH_PAGE_OFFSET + 0x18000000ULL),
                     0x200000ULL, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) != MAP_FAILED);

    mock_topo.root_count = 2;

    /* Root 0: domain=0, ECAM at 0x10000000 (2 MiB)
     * - range[0]: unaligned MMIO32 [0x12000000, 0x12300000) (3 MiB, crosses 0x12200000 2 MiB boundary)
     * - range[1]: skipped huge MMIO32 [0x14000000, 0x54000001) (> 1 GiB)
     * - range[2]: RAM-conflicting MMIO32 [0x30000000, 0x30100000) (fails Stage-3 map)
     */
    mock_topo.roots[0].valid = true;
    mock_topo.roots[0].kind = AARCH64_PCIE_CTRL_ECAM_GENERIC;
    mock_topo.roots[0].domain = 0;
    mock_topo.roots[0].bus_start = 0;
    mock_topo.roots[0].bus_end = 1;
    mock_topo.roots[0].reg_cpu_base = 0x10000000ULL;
    mock_topo.roots[0].reg_size = 0x200000ULL;
    mock_topo.roots[0].range_count = 3;
    mock_topo.roots[0].ranges[0] = (struct aarch64_pcie_range){
        .space = PCI_SPACE_MMIO32, .pci_base = 0x12000000ULL, .cpu_base = 0x12000000ULL, .size = 0x00300000ULL
    };
    mock_topo.roots[0].ranges[1] = (struct aarch64_pcie_range){
        .space = PCI_SPACE_MMIO32, .pci_base = 0x14000000ULL, .cpu_base = 0x14000000ULL, .size = (1ULL << 30) + 1ULL
    };
    mock_topo.roots[0].ranges[2] = (struct aarch64_pcie_range){
        .space = PCI_SPACE_MMIO32, .pci_base = 0x30000000ULL, .cpu_base = 0x30000000ULL, .size = 0x00100000ULL
    };

    /* Root 1: domain=1, ECAM at 0x18000000 (2 MiB), MMIO32 [0x20000000, 0x20100000) */
    mock_topo.roots[1].valid = true;
    mock_topo.roots[1].kind = AARCH64_PCIE_CTRL_ECAM_GENERIC;
    mock_topo.roots[1].domain = 1;
    mock_topo.roots[1].bus_start = 0;
    mock_topo.roots[1].bus_end = 1;
    mock_topo.roots[1].reg_cpu_base = 0x18000000ULL;
    mock_topo.roots[1].reg_size = 0x200000ULL;
    mock_topo.roots[1].range_count = 1;
    mock_topo.roots[1].ranges[0] = (struct aarch64_pcie_range){
        .space = PCI_SPACE_MMIO32, .pci_base = 0x20000000ULL, .cpu_base = 0x20000000ULL, .size = 0x00100000ULL
    };

    assert_eq(0, aarch64_pcie_prepare(&ctx));
    const struct pci_backend *be = arch_pci_backend();
    assert_not_null(be);
    assert_not_null(be->map_mmio);

    void *va = NULL;
    /* 1) Crossing 2 MiB boundary inside range[0] ([0x12000000, 0x12300000)) -> succeeds */
    assert_eq(0, be->map_mmio(0, 0x121FF000ULL, 0x2000ULL, &va));
    assert_eq((uintptr_t)(ARCH_PAGE_OFFSET + 0x121FF000ULL), (uintptr_t)va);

    /* 2) Request ending exactly at raw window end (0x12300000, while 2 MiB PT covers 0x12400000) -> succeeds */
    assert_eq(0, be->map_mmio(0, 0x122FF000ULL, 0x1000ULL, &va));
    assert_eq((uintptr_t)(ARCH_PAGE_OFFSET + 0x122FF000ULL), (uintptr_t)va);

    /* 3) 1 byte past raw window end -> -ENOENT (2 MiB rounding must NOT expand allowed range) */
    va = (void *)0x1234;
    assert_eq(-ENOENT, be->map_mmio(0, 0x122FF000ULL, 0x1001ULL, &va));
    assert_null(va);

    /* 4) Root 1's window [0x20000000, 0x20100000) must NOT satisfy domain 0 */
    assert_eq(-ENOENT, be->map_mmio(0, 0x20000000ULL, 0x1000ULL, &va));
    /* But succeeds on domain 1 up to exact raw end */
    assert_eq(0, be->map_mmio(1, 0x200FF000ULL, 0x1000ULL, &va));
    assert_eq(-ENOENT, be->map_mmio(1, 0x200FF000ULL, 0x1001ULL, &va));

    /* 5) Skipped (> 1 GiB) and RAM-conflicting windows are NOT queryable */
    assert_eq(-ENOENT, be->map_mmio(0, 0x14000000ULL, 0x1000ULL, &va));
    assert_eq(-ENOENT, be->map_mmio(0, 0x30000000ULL, 0x1000ULL, &va));

    /* 6) Invalid length / domain */
    assert_eq(-EINVAL, be->map_mmio(0, 0x12000000ULL, 0ULL, &va));
    assert_eq(-ENODEV, be->map_mmio(9, 0x12000000ULL, 0x1000ULL, &va));
}

static void case_ecam_gicv2m_msix(void)
{
    struct boot_context ctx;
    struct test_efi_desc descs[1] = {
        { .type = AARCH64_UEFI_MEM_CONVENTIONAL, .phys_start = 0x40000000u, .num_pages = 0x1000u }
    };
    setup_fixture(&ctx, descs, 1u);

    /* Map fake GICv2m frame at ARCH_PAGE_OFFSET + 0x08020000 (inside 0x08000000 2 MiB block) */
    assert_true(mmap((void *)(uintptr_t)(ARCH_PAGE_OFFSET + 0x10000000ULL),
                     0x200000ULL, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) != MAP_FAILED);
    const uint64_t v2m_blk_pa = 0x08000000ULL;
    uint8_t *v2m_arena = mmap((void *)(uintptr_t)(ARCH_PAGE_OFFSET + v2m_blk_pa),
                              0x200000ULL, PROT_READ | PROT_WRITE,
                              MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    assert_true(v2m_arena != MAP_FAILED);

    /* MSI_TYPER @ 0x08020008: base_spi=80 (0x50 << 16), num_spis=64 (0x40) */
    *(volatile uint32_t *)(v2m_arena + 0x20008ULL) = (80U << 16) | 64U;

    mock_topo.root_count = 1;
    mock_topo.roots[0].valid = true;
    mock_topo.roots[0].kind = AARCH64_PCIE_CTRL_ECAM_GENERIC;
    mock_topo.roots[0].domain = 0;
    mock_topo.roots[0].bus_start = 0;
    mock_topo.roots[0].bus_end = 1;
    mock_topo.roots[0].msi_phandle = 0x8003U;
    mock_topo.roots[0].reg_cpu_base = 0x10000000ULL;
    mock_topo.roots[0].reg_size = 0x200000ULL;
    mock_topo.roots[0].range_count = 1;
    mock_topo.roots[0].ranges[0] = (struct aarch64_pcie_range){
        .space = PCI_SPACE_MMIO32, .pci_base = 0x12000000ULL, .cpu_base = 0x12000000ULL, .size = 0x00100000ULL
    };
    mock_topo.v2m.valid = true;
    mock_topo.v2m.phandle = 0x8003U;
    mock_topo.v2m.reg_cpu_base = 0x08020000ULL;
    mock_topo.v2m.reg_size = 0x1000ULL;

    assert_eq(0, aarch64_pcie_prepare(&ctx));

    struct pci_device dev;
    memset(&dev, 0, sizeof(dev));
    dev.domain = 0;

    /* Doorbell derivation from the parsed GICv2m MSI_TYPER frame */
    uint64_t doorbell_phys = 0;
    uint32_t base_spi = 0, num_spis = 0;
    assert_true(aarch64_v2m_query(&dev, &doorbell_phys, &base_spi, &num_spis));
    assert_eq(0x08020040ULL, doorbell_phys);
    assert_eq(80U, base_spi);
    assert_eq(64U, num_spis);

    /* Unknown domain rejected */
    dev.domain = 1;
    assert_false(aarch64_v2m_query(&dev, &doorbell_phys, &base_spi, &num_spis));
}

/* 2026-11-27 regression guard: the PCIe Stage-3 pre-map installs Device
 * blocks over the WHOLE PCIe MMIO32 bus window ([0x10000000, 0x40000000) on
 * QEMU virt) at 2 MiB granularity.  The M3.5 shootdown probe maps its two
 * scratch pages at a kernel VA whose 2 MiB block must stay UNMAPPED — when
 * the pre-map claimed that block the probe failed with "scratch-non-empty"
 * and halted the kernel before the SMP scheduler selftest ever ran.  This
 * case pins the invariant: the probe's scratch PA stays outside every
 * device window the pre-map installs. */
static void case_scratch_probe_va_outside_pcie_device_windows(void)
{
    struct boot_context ctx;
    struct test_efi_desc descs[1] = {
        { .type = AARCH64_UEFI_MEM_CONVENTIONAL, .phys_start = 0x40000000u, .num_pages = 0x1000u }
    };
    setup_fixture(&ctx, descs, 1u);

    /* QEMU virt DTB PCIe ranges (the same fixture the live DTB produces). */
    mock_topo.root_count = 1;
    mock_topo.roots[0].valid = true;
    mock_topo.roots[0].kind = AARCH64_PCIE_CTRL_ECAM_GENERIC;
    mock_topo.roots[0].domain = 0;
    mock_topo.roots[0].bus_start = 0;
    mock_topo.roots[0].bus_end = 255;
    mock_topo.roots[0].reg_cpu_base = 0x4010000000ULL;
    mock_topo.roots[0].reg_size = 0x10000000ULL;
    mock_topo.roots[0].range_count = 3;
    mock_topo.roots[0].ranges[0] = (struct aarch64_pcie_range){
        .space = PCI_SPACE_IO, .prefetchable = false,
        .pci_base = 0x0ULL, .cpu_base = 0x3eff0000ULL, .size = 0x10000ULL
    };
    mock_topo.roots[0].ranges[1] = (struct aarch64_pcie_range){
        .space = PCI_SPACE_MMIO32, .prefetchable = false,
        .pci_base = 0x10000000ULL, .cpu_base = 0x10000000ULL, .size = 0x2eff0000ULL
    };
    mock_topo.roots[0].ranges[2] = (struct aarch64_pcie_range){
        .space = PCI_SPACE_MMIO64, .prefetchable = true,
        .pci_base = 0x8000000000ULL, .cpu_base = 0x8000000000ULL, .size = 0x8000000000ULL
    };

    assert_eq(0, aarch64_pcie_prepare(&ctx));

    /* The scratch PA must be 2 MiB-aligned: map_4k_new cannot split an
     * occupied 2 MiB block, so the probe needs a whole free block. */
    assert_eq(0, AARCH64_SHOOTDOWN_PROBE_SCRATCH_PA & 0x1FFFFFu);

    /* Sanity: the PCIe MMIO32 window IS pre-mapped — proves this fixture
     * exercises the real pre-map path instead of a no-op. */
    uint64_t desc = 0;
    assert_eq(0, aarch64_pt_read_l2_desc(mock_root, ARCH_PAGE_OFFSET + 0x10000000ULL, &desc));
    assert_true(desc != 0);

    /* The invariant: the probe's scratch block stays unmapped. */
    desc = 0;
    int rc = aarch64_pt_read_l2_desc(mock_root,
                                      ARCH_PAGE_OFFSET + AARCH64_SHOOTDOWN_PROBE_SCRATCH_PA,
                                      &desc);
    assert_true(rc != AARCH64_PT_OK || desc == 0);
}

static void case_ecam_xhci_high_bar0_mapping(void)
{
    struct boot_context ctx;
    struct test_efi_desc descs[1] = {
        { .type = AARCH64_UEFI_MEM_CONVENTIONAL, .phys_start = 0x40000000u, .num_pages = 0x1000u }
    };
    setup_fixture(&ctx, descs, 1u);

    ecam_arena = mmap((void *)(uintptr_t)(ARCH_PAGE_OFFSET + 0x10000000ULL),
                      0x200000ULL, PROT_READ | PROT_WRITE,
                      MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    assert_true(ecam_arena != MAP_FAILED);
    memset(ecam_arena, 0xFF, 0x200000ULL);

    /* Place qemu-xhci (1b36:000d, class 0c0330) at bus=0, slot=1, fn=0 with 64-bit BAR0 @ 0x8000000000 */
    uintptr_t cfg_off = (1ULL << 15);
    *(volatile uint32_t *)(ecam_arena + cfg_off + 0x00) = 0x000d1b36U;
    *(volatile uint32_t *)(ecam_arena + cfg_off + 0x08) = (0x0c0330U << 8);
    *(volatile uint32_t *)(ecam_arena + cfg_off + 0x10) = 0x00000004U;
    *(volatile uint32_t *)(ecam_arena + cfg_off + 0x14) = 0x00000080U;

    mock_topo.root_count = 1;
    mock_topo.roots[0].valid = true;
    mock_topo.roots[0].kind = AARCH64_PCIE_CTRL_ECAM_GENERIC;
    mock_topo.roots[0].domain = 0;
    mock_topo.roots[0].bus_start = 0;
    mock_topo.roots[0].bus_end = 1;
    mock_topo.roots[0].reg_cpu_base = 0x10000000ULL;
    mock_topo.roots[0].reg_size = 0x200000ULL;
    mock_topo.roots[0].range_count = 1;
    mock_topo.roots[0].ranges[0] = (struct aarch64_pcie_range){
        .space = PCI_SPACE_MMIO64,
        .pci_base = 0x8000000000ULL,
        .cpu_base = 0x8000000000ULL,
        .size = 0x10000000ULL,
    };

    assert_eq(0, aarch64_pcie_prepare(&ctx));

    struct pci_device pdev;
    memset(&pdev, 0, sizeof(pdev));
    pdev.domain = 0;
    pdev.bus = 0;
    pdev.slot = 1;
    pdev.fn = 0;
    pdev.vendor = 0x1b36;
    pdev.device = 0x000d;
    pdev.class_code = 0x0c0330U;
    pdev.bars[0].valid = true;
    pdev.bars[0].kind = PCI_BAR_MMIO64;
    pdev.bars[0].address = 0x8000000000ULL;

    /* Full MMIO64 window must NOT be marked mapped */
    const struct pci_backend *be = arch_pci_backend();
    assert_true(be != NULL && be->map_mmio != NULL);
    void *va = NULL;
    assert_eq(0, be->map_mmio(0, 0x8000000000ULL, 0x4000ULL, &va));
    assert_eq((uintptr_t)(ARCH_PAGE_OFFSET + 0x8000000000ULL), (uintptr_t)va);
    assert_eq(-ENOENT, be->map_mmio(0, 0x8000000000ULL, 0x4001ULL, &va));
    assert_eq(-ENOENT, be->map_mmio(0, 0x8000004000ULL, 0x1000ULL, &va));
    assert_true(aarch64_pcie_xhci_bar0_ready(&pdev));

    /* BAR relocation rejected */
    *(volatile uint32_t *)(ecam_arena + cfg_off + 0x10) = 0x00010004U;
    assert_true(!aarch64_pcie_xhci_bar0_ready(&pdev));

    /* Unmatched PCI ID rejected */
    *(volatile uint32_t *)(ecam_arena + cfg_off + 0x10) = 0x00000004U;
    *(volatile uint32_t *)(ecam_arena + cfg_off + 0x00) = 0x12345678U;
    assert_eq(0, aarch64_pcie_prepare(&ctx));
    assert_true(!aarch64_pcie_xhci_bar0_ready(&pdev));
    assert_eq(-ENOENT, be->map_mmio(0, 0x8000000000ULL, 0x4000ULL, &va));

    /* Insufficient MMIO64 range (< 16 KiB) rejected */
    *(volatile uint32_t *)(ecam_arena + cfg_off + 0x00) = 0x000d1b36U;
    mock_topo.roots[0].ranges[0].size = 0x2000ULL;
    assert_eq(0, aarch64_pcie_prepare(&ctx));
    assert_true(!aarch64_pcie_xhci_bar0_ready(&pdev));

    /* Overlap with RAM rejected */
    struct test_efi_desc ram_overlap[2] = {
        { .type = AARCH64_UEFI_MEM_CONVENTIONAL, .phys_start = 0x40000000u, .num_pages = 0x1000u },
        { .type = AARCH64_UEFI_MEM_CONVENTIONAL, .phys_start = 0x8000000000ULL, .num_pages = 0x10u },
    };
    setup_fixture(&ctx, ram_overlap, 2u);
    mock_topo.root_count = 1;
    mock_topo.roots[0].valid = true;
    mock_topo.roots[0].kind = AARCH64_PCIE_CTRL_ECAM_GENERIC;
    mock_topo.roots[0].domain = 0;
    mock_topo.roots[0].bus_start = 0;
    mock_topo.roots[0].bus_end = 1;
    mock_topo.roots[0].reg_cpu_base = 0x10000000ULL;
    mock_topo.roots[0].reg_size = 0x200000ULL;
    mock_topo.roots[0].range_count = 1;
    mock_topo.roots[0].ranges[0] = (struct aarch64_pcie_range){
        .space = PCI_SPACE_MMIO64,
        .pci_base = 0x8000000000ULL,
        .cpu_base = 0x8000000000ULL,
        .size = 0x10000000ULL,
    };
    assert_eq(0, aarch64_pcie_prepare(&ctx));
    assert_true(!aarch64_pcie_xhci_bar0_ready(&pdev));
}

static void case_bar_sizing_gate_and_bochs_bar0(void)
{
    struct boot_context ctx;
    struct test_efi_desc descs[1] = {
        { .type = AARCH64_UEFI_MEM_CONVENTIONAL, .phys_start = 0x40000000u, .num_pages = 0x1000u },
    };
    setup_fixture(&ctx, descs, 1u);

    mock_topo.root_count = 1;
    mock_topo.roots[0].valid = true;
    mock_topo.roots[0].kind = AARCH64_PCIE_CTRL_ECAM_GENERIC;
    mock_topo.roots[0].domain = 0;
    mock_topo.roots[0].bus_start = 0;
    mock_topo.roots[0].bus_end = 1;
    mock_topo.roots[0].reg_cpu_base = 0x10000000ULL;
    mock_topo.roots[0].reg_size = 0x200000ULL;
    mock_topo.roots[0].range_count = 1;
    mock_topo.roots[0].ranges[0] = (struct aarch64_pcie_range){
        .space = PCI_SPACE_MMIO64,
        .pci_base = 0x8000000000ULL,
        .cpu_base = 0x8000000000ULL,
        .size = 0x10000000ULL,
    };

    assert_eq(0, aarch64_pcie_prepare(&ctx));
    const struct pci_backend *be = arch_pci_backend();
    assert_true(be != NULL);
    assert_true(be->can_size_bar != NULL);
    /* Non-virt DTB must deny BAR sizing */
    assert_false(be->can_size_bar((struct pci_bdf){ 0, 0, 1, 0 }));
}


/* ── GICv2m PCI MSI / MSI-X backend unit tests ───────────────── */
static uint32_t s_v2m_gicd_mock[0x400];
static uint32_t s_v2m_gicc_mock[0x20];

static void setup_mock_gicv2_dev(struct gic_dev *gdev, uint32_t nr_intids, bool is_v3)
{
    memset(s_v2m_gicd_mock, 0, sizeof(s_v2m_gicd_mock));
    memset(s_v2m_gicc_mock, 0, sizeof(s_v2m_gicc_mock));
    memset(gdev, 0, sizeof(*gdev));
    s_v2m_gicd_mock[0x004U / 4U] = (nr_intids / 32U) - 1U; /* GICD_TYPER.ITLinesNumber */
    s_v2m_gicd_mock[0x008U / 4U] = 0x0200143BU; /* GICD_IIDR (ARM GIC-400) */
    assert_eq(0, gic_dev_init(gdev, s_v2m_gicd_mock, s_v2m_gicc_mock));
    gdev->is_v3 = is_v3;
    gicv2m_msi_reset_for_test();
    gicv2m_msi_set_gic_dev_for_test(gdev);
}

static void setup_v2m_pcie_fixture(struct boot_context *ctx,
                                   uint32_t spi_base,
                                   uint32_t spi_num)
{
    static const struct test_efi_desc descs[1] = {
        { .type = AARCH64_UEFI_MEM_CONVENTIONAL, .phys_start = 0x40000000u, .num_pages = 0x1000u },
    };
    setup_fixture(ctx, descs, 1u);

    assert_true(mmap((void *)(uintptr_t)(ARCH_PAGE_OFFSET + 0x10000000ULL),
                     0x200000ULL, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) != MAP_FAILED);
    uint8_t *v2m_arena = mmap((void *)(uintptr_t)(ARCH_PAGE_OFFSET + 0x08000000ULL),
                              0x200000ULL, PROT_READ | PROT_WRITE,
                              MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    assert_true(v2m_arena != MAP_FAILED);
    *(volatile uint32_t *)(v2m_arena + 0x20008ULL) = (spi_base << 16) | spi_num;

    mock_topo.root_count = 1;
    mock_topo.roots[0].valid = true;
    mock_topo.roots[0].kind = AARCH64_PCIE_CTRL_ECAM_GENERIC;
    mock_topo.roots[0].domain = 0;
    mock_topo.roots[0].bus_start = 0;
    mock_topo.roots[0].bus_end = 1;
    mock_topo.roots[0].reg_cpu_base = 0x10000000ULL;
    mock_topo.roots[0].reg_size = 0x200000ULL;
    mock_topo.roots[0].msi_phandle = 0x8003U;
    mock_topo.roots[0].range_count = 1;
    mock_topo.roots[0].ranges[0] = (struct aarch64_pcie_range){
        .space = PCI_SPACE_MMIO32,
        .pci_base = 0x12000000ULL,
        .cpu_base = 0x12000000ULL,
        .size = 0x00100000ULL,
    };
    mock_topo.v2m.valid = true;
    mock_topo.v2m.phandle = 0x8003U;
    mock_topo.v2m.reg_cpu_base = 0x08020000ULL;
    mock_topo.v2m.reg_size = 0x1000ULL;
    assert_eq(0, aarch64_pcie_prepare(ctx));
}

static void dummy_static_spi_handler(uint32_t intid, uint64_t param, pt_regs_t *regs)
{
    (void)intid; (void)param; (void)regs;
}

struct test_msi_cb_state {
    uint32_t calls;
    uint32_t last_irq;
};

static void test_msi_cb(uint32_t irq, void *ctx, pt_regs_t *regs)
{
    (void)regs;
    struct test_msi_cb_state *st = (struct test_msi_cb_state *)ctx;
    st->calls++;
    st->last_irq = irq;
}

static void case_gicv2m_msi_supported_and_clamping(void)
{
    struct boot_context ctx;
    setup_v2m_pcie_fixture(&ctx, 80U, 64U);

    struct pci_device dev;
    memset(&dev, 0, sizeof(dev));
    dev.domain = 0;
    dev.bus = 0;
    dev.slot = 1;

    const struct pci_msi_domain_ops *ops = gicv2m_msi_domain_ops();
    assert_not_null(ops);

    /* GICv3 must not use GICv2m backend */
    struct gic_dev gdev;
    setup_mock_gicv2_dev(&gdev, 128U, true);
    assert_false(ops->supported(&dev));
    struct pci_msi_vector vecs[16];
    assert_eq(-ENOTSUP, ops->alloc_vectors(&dev, 1U, false, vecs));

    /* GICv2 with nr_intids=96 clamps [80, 80+64) down to [80, 96) = 16 SPIs */
    setup_mock_gicv2_dev(&gdev, 96U, false);
    assert_true(ops->supported(&dev));
    assert_eq(0, ops->alloc_vectors(&dev, 16U, false, vecs));
    assert_eq(80U, vecs[0].arch_irq);
    assert_eq(95U, vecs[15].arch_irq);
    assert_eq(0x08020040ULL, vecs[0].msg.address);
    assert_eq(80U, vecs[0].msg.data);

    struct pci_msi_vector extra;
    assert_eq(-ENOSPC, ops->alloc_vectors(&dev, 1U, false, &extra));
    ops->free_vectors(&dev, vecs, 16U);

    /* Unknown domain rejected */
    dev.domain = 1;
    assert_false(ops->supported(&dev));
}

static void case_gicv2m_msi_alloc_pow2_skip_static_and_rollback(void)
{
    struct boot_context ctx;
    setup_v2m_pcie_fixture(&ctx, 80U, 16U); /* [80, 96) */

    struct gic_dev gdev;
    setup_mock_gicv2_dev(&gdev, 128U, false);

    struct pci_device dev;
    memset(&dev, 0, sizeof(dev));
    dev.domain = 0;

    const struct pci_msi_domain_ops *ops = gicv2m_msi_domain_ops();
    assert_not_null(ops);

    /* Pre-register static SPI 80; allocator must skip it */
    assert_eq(0, gic_register_handler(80U, dummy_static_spi_handler, 0, "static"));

    struct pci_msi_vector v2[2];
    assert_eq(0, ops->alloc_vectors(&dev, 2U, false, v2));
    assert_eq(81U, v2[0].arch_irq);
    assert_eq(82U, v2[1].arch_irq);

    /* Contiguous pow2=4 must align to multiple of 4 -> 84..87 */
    struct pci_msi_vector v4[4];
    assert_eq(0, ops->alloc_vectors(&dev, 4U, true, v4));
    assert_eq(84U, v4[0].arch_irq);
    assert_eq(85U, v4[1].arch_irq);
    assert_eq(86U, v4[2].arch_irq);
    assert_eq(87U, v4[3].arch_irq);

    /* Exhaustion rollback: 9 free left (83, 88..95); asking for 12 must fail cleanly */
    struct pci_msi_vector v12[12];
    assert_eq(-ENOSPC, ops->alloc_vectors(&dev, 12U, false, v12));

    /* Asking for 9 succeeds -> proves rollback didn't leak bits */
    struct pci_msi_vector v9[9];
    assert_eq(0, ops->alloc_vectors(&dev, 9U, false, v9));
    assert_eq(83U, v9[0].arch_irq);
    assert_eq(88U, v9[1].arch_irq);
    assert_eq(95U, v9[8].arch_irq);

    /* Free v4 (84..87) and verify pow2=4 reuses 84..87 */
    ops->free_vectors(&dev, v4, 4U);
    struct pci_msi_vector v4_reuse[4];
    assert_eq(0, ops->alloc_vectors(&dev, 4U, true, v4_reuse));
    assert_eq(84U, v4_reuse[0].arch_irq);
    assert_eq(87U, v4_reuse[3].arch_irq);

    ops->free_vectors(&dev, v2, 2U);
    ops->free_vectors(&dev, v9, 9U);
    ops->free_vectors(&dev, v4_reuse, 4U);
    assert_eq(0, gic_unregister_handler(80U));
}

static void case_gicv2m_msi_bind_dispatch_unbind(void)
{
    struct boot_context ctx;
    setup_v2m_pcie_fixture(&ctx, 80U, 16U);

    struct gic_dev gdev;
    setup_mock_gicv2_dev(&gdev, 128U, false);

    struct pci_device dev;
    memset(&dev, 0, sizeof(dev));
    dev.domain = 0;

    const struct pci_msi_domain_ops *ops = gicv2m_msi_domain_ops();
    assert_not_null(ops);

    struct pci_msi_vector vec;
    memset(&vec, 0, sizeof(vec));
    assert_eq(0, ops->alloc_vectors(&dev, 1U, false, &vec));
    assert_eq(80U, vec.arch_irq);

    struct test_msi_cb_state st = { 0, 0 };
    assert_eq(0, ops->bind_handler(&dev, &vec, test_msi_cb, &st, "xhci-msi"));
    assert_not_null(gic_get_handler(80U, NULL));

    /* GICv2m binds its SPI with target bit 0x01 at priority 0xA0 */
    struct gic_spi_state spi_st;
    assert_eq(0, gic_spi_get_state(&gdev, 80U, &spi_st));
    assert_eq(0x01u, spi_st.target);
    assert_eq(0xA0u, spi_st.priority);

    /* GICD_ISENABLER[80/32] bit (80%32) must be set */
    uint32_t isenabler = s_v2m_gicd_mock[(0x100U / 4U) + (80U / 32U)];
    assert_true((isenabler & (1U << (80U % 32U))) != 0);

    /* GICD_ICFGR[80/16] edge bit ((80%16)*2 + 1) must be set */
    uint32_t icfgr = s_v2m_gicd_mock[(0xC00U / 4U) + (80U / 16U)];
    assert_true((icfgr & (1U << ((80U % 16U) * 2U + 1U))) != 0);

    /* Simulate GIC dispatch for INTID 80 via GICC_IAR (offset 0x00C) */
    s_v2m_gicc_mock[0x00CU / 4U] = 80U;
    gic_dev_dispatch(&gdev, NULL);
    assert_eq(1U, st.calls);
    assert_eq(80U, st.last_irq);

    /* Unbind clears handler and writes ICENABLER */
    assert_eq(0, ops->unbind_handler(&dev, &vec));
    assert_null(gic_get_handler(80U, NULL));
    uint32_t icenabler = s_v2m_gicd_mock[(0x180U / 4U) + (80U / 32U)];
    assert_true((icenabler & (1U << (80U % 32U))) != 0);

    /* Direct unbind removes the GIC handler but leaves the vector's
     * handler/ctx ownership with the caller */
    assert_true(vec.handler == test_msi_cb);
    assert_true(vec.ctx == &st);

    /* MSI-X table mapping hook delegates to pre-mapped PCI MMIO window */
    void *tbl = NULL;
    assert_eq(0, ops->map_msix_table(&dev, 0x12041000ULL, 0x1000ULL, &tbl));
    assert_eq((uintptr_t)(ARCH_PAGE_OFFSET + 0x12041000ULL), (uintptr_t)tbl);
    ops->unmap_msix_table(&dev, tbl, 0x1000ULL);
    assert_eq(-ENOENT, ops->map_msix_table(&dev, 0x13000000ULL, 0x1000ULL, &tbl));

    ops->free_vectors(&dev, &vec, 1U);
}

static uint32_t s_mock_rp1_cfg[1024];
static uint32_t s_mock_rp1_table[64];
static uint32_t s_mock_rp1_pba[4];
static uint32_t s_mock_rp1_apb[64];

static int mock_rp1_cfg_read32(const struct aarch64_rp1_irq_platform *p,
                               uint16_t off, uint32_t *value)
{
    (void)p;
    if (!value || (off & 3U) != 0U || off > 4092U) {
        return -EINVAL;
    }
    *value = s_mock_rp1_cfg[off / 4U];
    return 0;
}

static int mock_rp1_cfg_write32(const struct aarch64_rp1_irq_platform *p,
                                uint16_t off, uint32_t value)
{
    (void)p;
    if ((off & 3U) != 0U || off > 4092U) {
        return -EINVAL;
    }
    s_mock_rp1_cfg[off / 4U] = value;
    return 0;
}

static void case_bcm2712_rp1_pci_root_backend(void)
{
    memset(&mock_topo, 0, sizeof(mock_topo));
    struct boot_context ctx;
    memset(&ctx, 0, sizeof(ctx));
    assert_eq(0, aarch64_pcie_prepare(&ctx));
    assert_null(arch_pci_backend());

    memset(s_mock_rp1_cfg, 0, sizeof(s_mock_rp1_cfg));
    s_mock_rp1_cfg[0x00U / 4U] = 0x00011de4U;
    s_mock_rp1_cfg[0x04U / 4U] = 0x00100006U;

    struct aarch64_rp1_irq_platform plat;
    memset(&plat, 0, sizeof(plat));
    plat.valid = true;
    plat.desc.rc_reg_base = 0x1000120000ULL;
    plat.desc.rc_reg_size = 0x9310ULL;
    plat.endpoint.bus = 1U;
    plat.endpoint.device = 0U;
    plat.endpoint.function = 0U;
    plat.endpoint.bar0_pci = 0xc0410000ULL;
    plat.endpoint.bar0_cpu = 0x1f00410000ULL;
    plat.endpoint.bar1_pci = 0xc0000000ULL;
    plat.endpoint.bar1_cpu = 0x1f00000000ULL;
    plat.endpoint.outbound_pci_base = 0xc0000000ULL;
    plat.endpoint.outbound_cpu_base = 0x1f00000000ULL;
    plat.endpoint.outbound_size = 0x1000000ULL;
    plat.bar0.bar0_size = 0x4000ULL;
    plat.bar0.table_offset = 0x0U;
    plat.bar0.pba_offset = 0x2000U;
    plat.table_va = (volatile uint8_t *)s_mock_rp1_table;
    plat.table_span = sizeof(s_mock_rp1_table);
    plat.pba_va = (volatile uint8_t *)s_mock_rp1_pba;
    plat.pba_span = sizeof(s_mock_rp1_pba);
    plat.apb_va = (volatile uint8_t *)s_mock_rp1_apb;
    plat.apb_span = sizeof(s_mock_rp1_apb);

    assert_eq(0, aarch64_pcie_register_rp1_root(&plat, mock_rp1_cfg_read32, mock_rp1_cfg_write32));
    assert_eq(-EEXIST, aarch64_pcie_register_rp1_root(&plat, mock_rp1_cfg_read32, mock_rp1_cfg_write32));

    const struct pci_backend *be = arch_pci_backend();
    assert_not_null(be);
    assert_eq(1U, be->root_count);
    assert_eq(0U, be->roots[0].domain);
    assert_eq(1U, be->roots[0].bus);

    /* Matching BDF reads/writes live RP1 config; non-matching slots return 0xFFFFFFFF safely */
    uint32_t v = 0U;
    enum pci_error_scope scope = PCI_ERROR_ROOT;
    assert_eq(0, be->read32(0U, 1U, 0U, 0U, 0x00U, &v, &scope));
    assert_eq(0x00011de4U, v);
    assert_eq(0, be->read32(0U, 1U, 1U, 0U, 0x00U, &v, &scope));
    assert_eq(0xFFFFFFFFU, v);
    assert_eq(0, be->write32(0U, 1U, 0U, 0U, 0x04U, 0x00000406U, &scope));
    assert_eq(0x00000406U, s_mock_rp1_cfg[0x04U / 4U]);
    assert_eq(0, be->write32(0U, 1U, 2U, 0U, 0x04U, 0xDEADBEEFU, &scope));
    assert_eq(0x00000406U, s_mock_rp1_cfg[0x04U / 4U]);

    /* Resource translation and prepared BAR sizes */
    uint64_t cpu_pa = 0ULL;
    assert_eq(0, be->translate_resource(0U, PCI_SPACE_MMIO32, 0xc0410000ULL, 0x4000ULL, &cpu_pa));
    assert_eq(0x1f00410000ULL, cpu_pa);
    assert_eq(0, be->translate_resource(0U, PCI_SPACE_MMIO64, 0xc0000000ULL, 0x400000ULL, &cpu_pa));
    assert_eq(0x1f00000000ULL, cpu_pa);

    struct pci_bdf rp1_bdf = { .domain = 0U, .bus = 1U, .slot = 0U, .fn = 0U };
    assert_eq(0x4000ULL, be->prepared_bar_size(rp1_bdf, 0U, 0xc0410000ULL));
    assert_eq(0x400000ULL, be->prepared_bar_size(rp1_bdf, 1U, 0xc0000000ULL));

    /* MMIO mapping for MSI-X table, PBA, and APB */
    void *va = NULL;
    assert_eq(0, be->map_mmio(0U, 0x1f00410000ULL, 64ULL, &va));
    assert_eq((uintptr_t)s_mock_rp1_table, (uintptr_t)va);
    assert_eq(0, be->map_mmio(0U, 0x1f00412000ULL, 8ULL, &va));
    assert_eq((uintptr_t)s_mock_rp1_pba, (uintptr_t)va);
    assert_eq(0, be->map_mmio(0U, 0x1f00108000ULL, 64ULL, &va));
    assert_eq((uintptr_t)s_mock_rp1_apb, (uintptr_t)va);
    assert_eq(-ENOENT, be->map_mmio(0U, 0x1f00500000ULL, 64ULL, &va));
}


static void case_bridge_intx_swizzle_and_cycle_guard(void)
{
    struct boot_context ctx;
    struct test_efi_desc descs[1] = {
        { .type = AARCH64_UEFI_MEM_CONVENTIONAL, .phys_start = 0x40000000u, .num_pages = 0x1000u },
    };
    setup_fixture(&ctx, descs, 1u);

    ecam_arena = mmap((void *)(uintptr_t)(ARCH_PAGE_OFFSET + 0x10000000ULL),
                      0x300000ULL, PROT_READ | PROT_WRITE,
                      MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    assert_true(ecam_arena != MAP_FAILED);
    memset(ecam_arena, 0xFF, 0x300000ULL);

    /* Bus 1 slot 0 fn 0: INTA (pin 1) behind root port bus 0 slot 1 */
    uint8_t *b1s0 = ecam_arena + ((1ULL << 20) | (0ULL << 15));
    *(volatile uint32_t *)(b1s0 + 0x3CU) = (1U << 8);
    /* Bus 2 slot 3 fn 0: INTB (pin 2) behind bridge bus 1 slot 2 -> root port bus 0 slot 1 */
    uint8_t *b2s3 = ecam_arena + ((2ULL << 20) | (3ULL << 15));
    *(volatile uint32_t *)(b2s3 + 0x3CU) = (2U << 8);

    mock_topo.root_count = 1;
    mock_topo.roots[0].valid = true;
    mock_topo.roots[0].kind = AARCH64_PCIE_CTRL_ECAM_GENERIC;
    mock_topo.roots[0].domain = 0;
    mock_topo.roots[0].bus_start = 0;
    mock_topo.roots[0].bus_end = 2;
    mock_topo.roots[0].reg_cpu_base = 0x10000000ULL;
    mock_topo.roots[0].reg_size = 0x300000ULL;
    mock_topo.roots[0].has_int_map = true;
    mock_topo.roots[0].int_map_mask[0] = 0x00FFF800U; /* bus + slot */
    mock_topo.roots[0].int_map_mask[3] = 0x00000007U; /* pin */
    mock_topo.roots[0].int_map_count = 4;
    for (uint32_t pin = 1U; pin <= 4U; pin++) {
        mock_topo.roots[0].int_map[pin - 1U] = (struct aarch64_pcie_intmap_entry){
            .addr_hi = (0U << 16) | (1U << 11), /* root port bus 0 slot 1 */
            .int_pin = pin,
            .gic_intid = 35U + pin, /* pin 1->36, 2->37, 3->38, 4->39 */
        };
    }

    assert_eq(0, aarch64_pcie_prepare(&ctx));
    const struct pci_backend *be = arch_pci_backend();
    assert_not_null(be);

    struct pci_device rp0 = { .domain = 0, .bus = 0, .slot = 1, .fn = 0 };
    struct pci_device ep1 = { .domain = 0, .bus = 1, .slot = 0, .fn = 0, .parent_bridge = &rp0 };
    uint32_t gsi = 0;
    /* Single bridge: pin 1, slot 0 -> swizzle(1, 0) = 1 -> rp0 pin 1 -> GSI 36 */
    assert_eq(0, be->route_gsi(&ep1, &gsi));
    assert_eq(36U, gsi);

    /* Two-level bridge: ep2(bus 2, slot 3, pin 2) -> br1(bus 1, slot 2) -> rp0(bus 0, slot 1)
     * Level 1: swizzle(2, 3) = ((1 + 3) % 4) + 1 = 1
     * Level 2: swizzle(1, 2) = ((0 + 2) % 4) + 1 = 3 -> rp0 pin 3 -> GSI 38 */
    struct pci_device br1 = { .domain = 0, .bus = 1, .slot = 2, .fn = 0, .parent_bridge = &rp0 };
    struct pci_device ep2 = { .domain = 0, .bus = 2, .slot = 3, .fn = 0, .parent_bridge = &br1 };
    assert_eq(0, be->route_gsi(&ep2, &gsi));
    assert_eq(38U, gsi);

    /* Cycle guard -> -ELOOP */
    br1.parent_bridge = &ep2;
    assert_eq(-ELOOP, be->route_gsi(&ep2, &gsi));
}

static void case_dma_translation_identity_offset_and_bounds(void)
{
    struct boot_context ctx;
    struct test_efi_desc descs[1] = {
        { .type = AARCH64_UEFI_MEM_CONVENTIONAL, .phys_start = 0x40000000u, .num_pages = 0x1000u },
    };
    setup_fixture(&ctx, descs, 1u);

    mock_topo.root_count = 2;
    /* Domain 0: no dma-ranges (identity) */
    mock_topo.roots[0].valid = true;
    mock_topo.roots[0].kind = AARCH64_PCIE_CTRL_ECAM_GENERIC;
    mock_topo.roots[0].domain = 0;
    mock_topo.roots[0].bus_start = 0;
    mock_topo.roots[0].bus_end = 0;
    mock_topo.roots[0].reg_cpu_base = 0x10000000ULL;
    mock_topo.roots[0].reg_size = 0x100000ULL;
    mock_topo.roots[0].has_dma_ranges = false;

    /* Domain 1: RPi5-like offset PCI 0x10_00000000 <-> CPU 0x0, size 4 GiB */
    mock_topo.roots[1].valid = true;
    mock_topo.roots[1].kind = AARCH64_PCIE_CTRL_ECAM_GENERIC;
    mock_topo.roots[1].domain = 1;
    mock_topo.roots[1].bus_start = 0;
    mock_topo.roots[1].bus_end = 0;
    mock_topo.roots[1].reg_cpu_base = 0x11000000ULL;
    mock_topo.roots[1].reg_size = 0x100000ULL;
    mock_topo.roots[1].has_dma_ranges = true;
    mock_topo.roots[1].dma_range_count = 1;
    mock_topo.roots[1].dma_ranges[0] = (struct aarch64_pcie_dma_range){
        .pci_base = 0x1000000000ULL,
        .cpu_base = 0x0ULL,
        .size = 0x100000000ULL,
    };

    assert_eq(0, aarch64_pcie_prepare(&ctx));
    const struct pci_backend *be = arch_pci_backend();
    assert_not_null(be);
    assert_not_null(be->translate_dma);
    assert_not_null(be->translate_dma_to_cpu);

    uint64_t out = 0ULL;
    /* Identity */
    assert_eq(0, be->translate_dma(0, 0x41234000ULL, 4096ULL, &out));
    assert_eq(0x41234000ULL, out);
    assert_eq(0, be->translate_dma_to_cpu(0, 0x41234000ULL, 4096ULL, &out));
    assert_eq(0x41234000ULL, out);

    /* Offset */
    assert_eq(0, be->translate_dma(1, 0x41234000ULL, 4096ULL, &out));
    assert_eq(0x1041234000ULL, out);
    assert_eq(0, be->translate_dma_to_cpu(1, 0x1041234000ULL, 4096ULL, &out));
    assert_eq(0x41234000ULL, out);

    /* Out of range / invalid / overflow */
    assert_eq(-ERANGE, be->translate_dma(1, 0x100000000ULL, 4096ULL, &out));
    assert_eq(-ERANGE, be->translate_dma_to_cpu(1, 0x0ULL, 4096ULL, &out));
    assert_eq(-EINVAL, be->translate_dma(1, 0x1000ULL, 0ULL, &out));
    assert_eq(-EOVERFLOW, be->translate_dma(1, UINT64_MAX - 10ULL, 20ULL, &out));
}

static void case_stage3_virtio_pci_behind_bridge_bar_premap(void)
{
    struct boot_context ctx;
    struct test_efi_desc descs[1] = {
        { .type = AARCH64_UEFI_MEM_CONVENTIONAL, .phys_start = 0x40000000u, .num_pages = 0x1000u },
    };
    setup_fixture(&ctx, descs, 1u);
    s_mock_qemu_virt = true;

    ecam_arena = mmap((void *)(uintptr_t)(ARCH_PAGE_OFFSET + 0x10000000ULL),
                      0x200000ULL, PROT_READ | PROT_WRITE,
                      MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    assert_true(ecam_arena != MAP_FAILED);
    memset(ecam_arena, 0xFF, 0x200000ULL);

    /* Bus 0 slot 1 fn 0: Type 1 Root Port -> secondary bus 1 */
    uint8_t *rp = ecam_arena + (1ULL << 15);
    *(volatile uint32_t *)(rp + 0x00U) = 0x000C1B36U;
    *(volatile uint32_t *)(rp + 0x0CU) = (0x01U << 16);
    *(volatile uint32_t *)(rp + 0x18U) = 0x00010100U; /* pri=0, sec=1, sub=1 */

    /* Bus 1 slot 0 fn 0: Modern virtio-net-pci (0x1af4:0x1041) with MMIO64 BAR4 */
    uint8_t *vdev = ecam_arena + (1ULL << 20);
    *(volatile uint32_t *)(vdev + 0x00U) = 0x10411AF4U;
    *(volatile uint32_t *)(vdev + 0x04U) = (1U << 20) | 0x0002U; /* CapList + MemSpace */
    *(volatile uint32_t *)(vdev + 0x0CU) = 0x00000000U; /* Type 0 */
    /* BAR4 (offset 0x20) = 64-bit MMIO at 0x80_00000000 */
    *(volatile uint32_t *)(vdev + 0x20U) = 0x00000004U; /* 64-bit */
    *(volatile uint32_t *)(vdev + 0x24U) = 0x00000080U;
    /* Cap pointer = 0x40 */
    *(volatile uint32_t *)(vdev + 0x34U) = 0x00000040U;
    /* Cap 0x09 (cfg_type=1, bar=4) at 0x40 -> next 0x50 */
    *(volatile uint32_t *)(vdev + 0x40U) = (1U << 24) | (16U << 16) | (0x50U << 8) | 0x09U;
    *(volatile uint32_t *)(vdev + 0x44U) = 4U; /* bar=4 */
    /* Cap 0x11 (MSI-X, BIR=4) at 0x50 -> next 0x00 */
    *(volatile uint32_t *)(vdev + 0x50U) = (0U << 8) | 0x11U;
    *(volatile uint32_t *)(vdev + 0x54U) = 0x00001004U; /* offset 0x1000, BIR=4 */

    /* Note: in host test, ECAM memory is plain RAM so pci_probe_bar_size writing
     * 0xFFFFFFFF reads back 0xFFFFFFFF (~0xF = 0xFFFFFFF0 -> size 16 B) — wait:
     * writing 0xFFFFFFFF to bar_lo and 0xFFFFFFFF to bar_hi yields mask = ~0xF,
     * so ~mask + 1 = 16 B (valid non-zero <= 16 MiB) and pci_probe_bar_size restores
     * bar_lo/bar_hi! */
    mock_topo.root_count = 1;
    mock_topo.roots[0].valid = true;
    mock_topo.roots[0].kind = AARCH64_PCIE_CTRL_ECAM_GENERIC;
    mock_topo.roots[0].domain = 0;
    mock_topo.roots[0].bus_start = 0;
    mock_topo.roots[0].bus_end = 1;
    mock_topo.roots[0].reg_cpu_base = 0x10000000ULL;
    mock_topo.roots[0].reg_size = 0x200000ULL;
    mock_topo.roots[0].range_count = 1;
    mock_topo.roots[0].ranges[0] = (struct aarch64_pcie_range){
        .space = PCI_SPACE_MMIO64,
        .pci_base = 0x8000000000ULL,
        .cpu_base = 0x8000000000ULL,
        .size = 0x10000000ULL,
    };

    assert_eq(0, aarch64_pcie_prepare(&ctx));
    const struct pci_backend *be = arch_pci_backend();
    assert_not_null(be);

    struct pci_bdf vbdf = { .domain = 0, .bus = 1, .slot = 0, .fn = 0 };
    uint64_t prep_sz = be->prepared_bar_size(vbdf, 4U, 0x8000000000ULL);
    assert_true(prep_sz > 0ULL);

    void *va = NULL;
    assert_eq(0, be->map_mmio(0U, 0x8000000000ULL, prep_sz, &va));
    assert_eq((uintptr_t)(ARCH_PAGE_OFFSET + 0x8000000000ULL), (uintptr_t)va);
}


static void case_ecam_same_domain_disjoint_bus_ranges(void)
{
    struct boot_context ctx;
    struct test_efi_desc descs[1] = {
        { .type = AARCH64_UEFI_MEM_CONVENTIONAL, .phys_start = 0xA8000000u, .num_pages = 0x1000u }
    };
    setup_fixture(&ctx, descs, 1u);

    /* Map two fake 2 MiB ECAM windows for Segment 0:
     *   Root 0: Bus 0x60..0x61 at 0x26000000 (device 0x60:00.0 -> VID/DID 0x11112222)
     *   Root 1: Bus 0x30..0x31 at 0x23000000 (device 0x30:00.0 -> VID/DID 0x33334444) */
    uint8_t *ecam_hi = mmap((void *)(uintptr_t)(ARCH_PAGE_OFFSET + 0x26000000ULL),
                            0x200000ULL, PROT_READ | PROT_WRITE,
                            MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    assert_true(ecam_hi != MAP_FAILED);
    uint8_t *ecam_lo = mmap((void *)(uintptr_t)(ARCH_PAGE_OFFSET + 0x23000000ULL),
                            0x200000ULL, PROT_READ | PROT_WRITE,
                            MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    assert_true(ecam_lo != MAP_FAILED);
    *(volatile uint32_t *)(ecam_hi + 0x0u) = 0x11112222u;
    *(volatile uint32_t *)(ecam_lo + 0x0u) = 0x33334444u;

    mock_topo.root_count = 2;
    mock_topo.roots[0].valid = true;
    mock_topo.roots[0].kind = AARCH64_PCIE_CTRL_ECAM_GENERIC;
    mock_topo.roots[0].domain = 0;
    mock_topo.roots[0].bus_start = 0x60;
    mock_topo.roots[0].bus_end = 0x61;
    mock_topo.roots[0].reg_cpu_base = 0x26000000ULL;
    mock_topo.roots[0].reg_size = 0x200000ULL;

    mock_topo.roots[1].valid = true;
    mock_topo.roots[1].kind = AARCH64_PCIE_CTRL_ECAM_GENERIC;
    mock_topo.roots[1].domain = 0;
    mock_topo.roots[1].bus_start = 0x30;
    mock_topo.roots[1].bus_end = 0x31;
    mock_topo.roots[1].reg_cpu_base = 0x23000000ULL;
    mock_topo.roots[1].reg_size = 0x200000ULL;

    assert_eq(0, aarch64_pcie_prepare(&ctx));
    const struct pci_backend *be = arch_pci_backend();
    assert_not_null(be);
    assert_not_null(be->bus_range);

    /* bus_range(0) must span [0x30, 0x61] across both roots */
    uint8_t bstart = 0, bend = 0;
    assert_eq(0, be->bus_range(0u, &bstart, &bend));
    assert_eq(0x30u, bstart);
    assert_eq(0x61u, bend);

    /* read32 routes bus 0x60 to Root 0 and bus 0x30 to Root 1 */
    uint32_t val = 0;
    enum pci_error_scope scope = PCI_ERROR_FUNCTION;
    assert_eq(0, be->read32(0u, 0x60u, 0u, 0u, 0u, &val, &scope));
    assert_eq(0x11112222u, val);

    val = 0;
    assert_eq(0, be->read32(0u, 0x30u, 0u, 0u, 0u, &val, &scope));
    assert_eq(0x33334444u, val);

    /* Gap bus 0x50 between the two roots returns -EINVAL */
    assert_eq(-EINVAL, be->read32(0u, 0x50u, 0u, 0u, 0u, &val, &scope));
}

/* ══ Section 2: aarch64 virtio-mmio map (4 cases) ═══════════════ */
static void vmmio_setup_fixture(struct boot_context *ctx,
                          const struct test_efi_desc *descs,
                          uint32_t desc_count)
{
    s_mock_qemu_virt = true;
    pt_arena = mmap((void *)(uintptr_t)(ARCH_PAGE_OFFSET + 0x100000u),
                    pt_arena_size, PROT_READ | PROT_WRITE,
                    MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    assert_true(pt_arena != MAP_FAILED);
    pt_arena_used = 0;

    mmap_low = mmap((void *)(uintptr_t)0x20000000u, 0x10000u,
                    PROT_READ | PROT_WRITE,
                    MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    assert_true(mmap_low != MAP_FAILED);
    memcpy(mmap_low, descs, (size_t)desc_count * sizeof(*descs));

    aarch64_pt_init_locks();
    mock_root_pa = alloc_4k_page();
    mock_root = (uint64_t *)(uintptr_t)(mock_root_pa + ARCH_PAGE_OFFSET);
    ttbr1_read_count = 0;
    mock_slot_count = 0;

    boot_context_init(ctx);
    ctx->flags = BOOT_CONTEXT_HAS_MEMORY_MAP;
    ctx->memory.entries = (uint64_t)(uintptr_t)mmap_low;
    ctx->memory.entry_size = sizeof(*descs);
    ctx->memory.entry_count = desc_count;
    ctx->memory.format = BOOT_MEMORY_FORMAT_UEFI_RAW;
    ctx->memory.descriptor_version = 1;
}


static void case_zero_slots_no_ttbr1(void)
{
    struct boot_context ctx;
    struct test_efi_desc descs[1] = {
        { .type = AARCH64_UEFI_MEM_CONVENTIONAL, .phys_start = 0x40000000u, .num_pages = 0x1000u }
    };
    vmmio_setup_fixture(&ctx, descs, 1u);
    assert_eq(0, aarch64_virtio_mmio_prepare(&ctx));
    assert_eq(0u, ttbr1_read_count);
}

static void case_merge_and_cross_block_and_smp_gate(void)
{
    struct boot_context ctx;
    struct test_efi_desc descs[1] = {
        { .type = AARCH64_UEFI_MEM_CONVENTIONAL, .phys_start = 0x40000000u, .num_pages = 0x1000u }
    };
    uint64_t desc = 0;

    vmmio_setup_fixture(&ctx, descs, 1u);
    mock_slot_count = 3u;
    mock_slots[0].base = UINT64_C(0x0a000000);
    mock_slots[1].base = UINT64_C(0x0a000200);
    mock_slots[2].base = UINT64_C(0x0a1fff00); /* crosses 0x0a200000 */

    assert_eq(0, aarch64_virtio_mmio_prepare(&ctx));
    assert_eq(0, aarch64_pt_read_l2_desc(mock_root, ARCH_PAGE_OFFSET + UINT64_C(0x0a000000), &desc));
    assert_eq(aarch64_pt_encode_block_desc(UINT64_C(0x0a000000), AARCH64_PT_KERNEL_RW | AARCH64_PT_DEVICE, 0), desc);
    assert_eq(0, aarch64_pt_read_l2_desc(mock_root, ARCH_PAGE_OFFSET + UINT64_C(0x0a200000), &desc));
    assert_eq(aarch64_pt_encode_block_desc(UINT64_C(0x0a200000), AARCH64_PT_KERNEL_RW | AARCH64_PT_DEVICE, 0), desc);

    /* After prepare, entering SMP gate and calling arch_virtio_mmio_map_early()
     * must return 0 without reading TTBR1 or touching page tables. */
    unsigned reads_before = ttbr1_read_count;
    smp_starting_enter();
    assert_eq(0, arch_virtio_mmio_map_early());
    assert_eq(reads_before, ttbr1_read_count);
}

static void case_idempotent_existing_device_block(void)
{
    struct boot_context ctx;
    struct test_efi_desc descs[1] = {
        { .type = AARCH64_UEFI_MEM_CONVENTIONAL, .phys_start = 0x40000000u, .num_pages = 0x1000u }
    };
    vmmio_setup_fixture(&ctx, descs, 1u);
    assert_eq(0, aarch64_pt_map_2m_block(mock_root, ARCH_PAGE_OFFSET + UINT64_C(0x0a000000),
                                         UINT64_C(0x0a000000),
                                         AARCH64_PT_KERNEL_RW | AARCH64_PT_DEVICE));
    mock_slot_count = 1u;
    mock_slots[0].base = UINT64_C(0x0a000000);
    assert_eq(0, aarch64_virtio_mmio_prepare(&ctx));
}

static void case_conflicts_leave_descriptor_untouched(void)
{
    struct boot_context ctx;
    struct test_efi_desc descs[2] = {
        { .type = AARCH64_UEFI_MEM_CONVENTIONAL, .phys_start = 0x40000000u, .num_pages = 0x1000u },
        { .type = AARCH64_UEFI_MEM_CONVENTIONAL, .phys_start = 0x0c000000u, .num_pages = 1u }, /* < 2 MiB RAM */
    };
    uint64_t desc = 0;

    /* 1. Normal block conflict */
    vmmio_setup_fixture(&ctx, descs, 2u);
    assert_eq(0, aarch64_pt_map_2m_block(mock_root, ARCH_PAGE_OFFSET + UINT64_C(0x0a000000),
                                         UINT64_C(0x0a000000), AARCH64_PT_KERNEL_RW));
    uint64_t normal_desc = 0;
    assert_eq(0, aarch64_pt_read_l2_desc(mock_root, ARCH_PAGE_OFFSET + UINT64_C(0x0a000000), &normal_desc));
    assert_eq(AARCH64_PT_ECONFLICT, aarch64_pt_ensure_device_2m(mock_root, ARCH_PAGE_OFFSET + UINT64_C(0x0a000000), UINT64_C(0x0a000000)));
    assert_eq(0, aarch64_pt_read_l2_desc(mock_root, ARCH_PAGE_OFFSET + UINT64_C(0x0a000000), &desc));
    assert_eq(normal_desc, desc);

    /* 2. Wrong PA conflict */
    assert_eq(0, aarch64_pt_map_2m_block(mock_root, ARCH_PAGE_OFFSET + UINT64_C(0x0a200000),
                                         UINT64_C(0x0a400000), AARCH64_PT_KERNEL_RW | AARCH64_PT_DEVICE));
    assert_eq(AARCH64_PT_ECONFLICT, aarch64_pt_ensure_device_2m(mock_root, ARCH_PAGE_OFFSET + UINT64_C(0x0a200000), UINT64_C(0x0a200000)));

    /* 3. L3 table conflict */
    assert_eq(0, aarch64_pt_map_4k(mock_root, ARCH_PAGE_OFFSET + UINT64_C(0x0a400000),
                                   UINT64_C(0x0a400000), AARCH64_PT_KERNEL_RW | AARCH64_PT_DEVICE));
    assert_eq(AARCH64_PT_ECONFLICT, aarch64_pt_ensure_device_2m(mock_root, ARCH_PAGE_OFFSET + UINT64_C(0x0a400000), UINT64_C(0x0a400000)));

    /* 4. Non-empty software descriptor conflict (PROTNONE) */
    assert_eq(0, aarch64_pt_map_4k_new(mock_root, ARCH_PAGE_OFFSET + UINT64_C(0x0a600000),
                                       UINT64_C(0x0a600000), AARCH64_PT_KERNEL_RW, AARCH64_PT_SOFTWARE_PROTNONE));
    assert_eq(AARCH64_PT_ECONFLICT, aarch64_pt_ensure_device_2m(mock_root, ARCH_PAGE_OFFSET + UINT64_C(0x0a600000), UINT64_C(0x0a600000)));

    /* 5. Small (< 2 MiB) RAM overlap rejected */
    mock_slot_count = 1u;
    mock_slots[0].base = UINT64_C(0x0c000000);
    assert_true(aarch64_virtio_mmio_prepare(&ctx) < 0);
}


static void iso_case_zero_roots_graceful_fallback(void) { run_isolated(case_zero_roots_graceful_fallback); }
static void iso_case_m0_memory_map_bounds(void) { run_isolated(case_m0_memory_map_bounds); }
static void iso_case_ram_pa_limit_and_partial_conflict(void) { run_isolated(case_ram_pa_limit_and_partial_conflict); }
static void iso_case_ecam_access_ranges_and_errors(void) { run_isolated(case_ecam_access_ranges_and_errors); }
static void iso_case_ecam_interrupt_map_routing(void) { run_isolated(case_ecam_interrupt_map_routing); }
static void iso_case_ecam_mmio_window_bounds_and_isolation(void) { run_isolated(case_ecam_mmio_window_bounds_and_isolation); }
static void iso_case_ecam_gicv2m_msix(void) { run_isolated(case_ecam_gicv2m_msix); }
static void iso_case_scratch_probe_va_outside_pcie_device_windows(void) { run_isolated(case_scratch_probe_va_outside_pcie_device_windows); }
static void iso_case_ecam_xhci_high_bar0_mapping(void) { run_isolated(case_ecam_xhci_high_bar0_mapping); }
static void iso_case_bar_sizing_gate_and_bochs_bar0(void) { run_isolated(case_bar_sizing_gate_and_bochs_bar0); }
static void iso_case_gicv2m_msi_supported_and_clamping(void) { run_isolated(case_gicv2m_msi_supported_and_clamping); }
static void iso_case_gicv2m_msi_alloc_pow2_skip_static_and_rollback(void) { run_isolated(case_gicv2m_msi_alloc_pow2_skip_static_and_rollback); }
static void iso_case_gicv2m_msi_bind_dispatch_unbind(void) { run_isolated(case_gicv2m_msi_bind_dispatch_unbind); }
static void iso_case_bcm2712_rp1_pci_root_backend(void) { run_isolated(case_bcm2712_rp1_pci_root_backend); }
static void iso_case_bridge_intx_swizzle_and_cycle_guard(void) { run_isolated(case_bridge_intx_swizzle_and_cycle_guard); }
static void iso_case_dma_translation_identity_offset_and_bounds(void) { run_isolated(case_dma_translation_identity_offset_and_bounds); }
static void iso_case_stage3_virtio_pci_behind_bridge_bar_premap(void) { run_isolated(case_stage3_virtio_pci_behind_bridge_bar_premap); }
static void iso_case_ecam_same_domain_disjoint_bus_ranges(void) { run_isolated(case_ecam_same_domain_disjoint_bus_ranges); }
static void iso_case_zero_slots_no_ttbr1(void) { run_isolated(case_zero_slots_no_ttbr1); }
static void iso_case_merge_and_cross_block_and_smp_gate(void) { run_isolated(case_merge_and_cross_block_and_smp_gate); }
static void iso_case_idempotent_existing_device_block(void) { run_isolated(case_idempotent_existing_device_block); }
static void iso_case_conflicts_leave_descriptor_untouched(void) { run_isolated(case_conflicts_leave_descriptor_untouched); }

HOST_CASE(HOSTTEST_SUITE_ID, ecam_case_zero_roots_graceful_fallback, NULL, iso_case_zero_roots_graceful_fallback, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, ecam_case_m0_memory_map_bounds, NULL, iso_case_m0_memory_map_bounds, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, ecam_case_ram_pa_limit_and_partial_conflict, NULL, iso_case_ram_pa_limit_and_partial_conflict, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, ecam_case_ecam_access_ranges_and_errors, NULL, iso_case_ecam_access_ranges_and_errors, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, ecam_case_ecam_interrupt_map_routing, NULL, iso_case_ecam_interrupt_map_routing, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, ecam_case_ecam_mmio_window_bounds_and_isolation, NULL, iso_case_ecam_mmio_window_bounds_and_isolation, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, ecam_case_ecam_gicv2m_msix, NULL, iso_case_ecam_gicv2m_msix, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, ecam_case_scratch_probe_va_outside_pcie_device_windows, NULL, iso_case_scratch_probe_va_outside_pcie_device_windows, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, ecam_case_ecam_xhci_high_bar0_mapping, NULL, iso_case_ecam_xhci_high_bar0_mapping, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, ecam_case_bar_sizing_gate_and_bochs_bar0, NULL, iso_case_bar_sizing_gate_and_bochs_bar0, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, ecam_case_gicv2m_msi_supported_and_clamping, NULL, iso_case_gicv2m_msi_supported_and_clamping, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, ecam_case_gicv2m_msi_alloc_pow2_skip_static_and_rollback, NULL, iso_case_gicv2m_msi_alloc_pow2_skip_static_and_rollback, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, ecam_case_gicv2m_msi_bind_dispatch_unbind, NULL, iso_case_gicv2m_msi_bind_dispatch_unbind, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, ecam_case_bcm2712_rp1_pci_root_backend, NULL, iso_case_bcm2712_rp1_pci_root_backend, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, ecam_case_bridge_intx_swizzle_and_cycle_guard, NULL, iso_case_bridge_intx_swizzle_and_cycle_guard, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, ecam_case_dma_translation_identity_offset_and_bounds, NULL, iso_case_dma_translation_identity_offset_and_bounds, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, ecam_case_stage3_virtio_pci_behind_bridge_bar_premap, NULL, iso_case_stage3_virtio_pci_behind_bridge_bar_premap, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, ecam_case_ecam_same_domain_disjoint_bus_ranges, NULL, iso_case_ecam_same_domain_disjoint_bus_ranges, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, vmmio_case_zero_slots_no_ttbr1, NULL, iso_case_zero_slots_no_ttbr1, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, vmmio_case_merge_and_cross_block_and_smp_gate, NULL, iso_case_merge_and_cross_block_and_smp_gate, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, vmmio_case_idempotent_existing_device_block, NULL, iso_case_idempotent_existing_device_block, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, vmmio_case_conflicts_leave_descriptor_untouched, NULL, iso_case_conflicts_leave_descriptor_untouched, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
