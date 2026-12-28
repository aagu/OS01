/* @os01-test
 * id: test_fb_resolution_ioctl
 * layer: host
 * subsystem: display
 * timing: strict
 * tier: nightly
 * link: fb-resolution-ioctl
 * scenarios: [display.fb.resolution_ioctl]
 */
/*
 * hosttests/cases/test_fb_resolution_ioctl.c
 *
 * Safe framebuffer ioctl dispatch and SET state machine tests
 * (QEMU Resolution Switcher Task 5).
 * (Spec §4, §5)
 */

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <errno.h>
#include <stdlib.h>
#include <test_framework.h>

#include "fb_resolution_runtime.h"
#include <uapi/fb.h>
#include <driver/fb.h>
#include <driver/fb_state.h>
#include <driver/bga.h>
#include <core/printk.h>
#include <tty/console.h>
#include <fs/file.h>
#include <fs/devfs.h>
#include <bus/pci/pci.h>

static int g_failed = 0;

#define CHECK_TRUE(cond) do { \
    if (!(cond)) { \
        g_failed++; \
        printf("  [FAIL] %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    } else { \
        __test_stats.passed++; \
        __test_stats.total++; \
    } \
} while (0)

#define CHECK_EQ(exp, act) do { \
    long _e = (long)(exp); \
    long _a = (long)(act); \
    if (_e != _a) { \
        g_failed++; \
        printf("  [FAIL] %s:%d: %s (expected %ld, got %ld)\n", __FILE__, __LINE__, #act, _e, _a); \
    } else { \
        __test_stats.passed++; \
        __test_stats.total++; \
    } \
} while (0)

position Pos;

/* ── Framebuffer Backing Memory ── */
#define TEST_FB_BYTES (16 * 1024 * 1024) /* 16 MB */
static uint32_t *g_test_vram = NULL;

/* ── Hardware Simulation State ── */
#define FAKE_PCI_BAR0_BASE 0xE0000000ULL
#define FAKE_PCI_CMD_DEFAULT 0x0003U
#define FAKE_PCI_STATUS_DEFAULT 0x02900000U

static uint32_t s_pci_conf[16];
static uint16_t s_dispi_regs[16];
static uint16_t s_dispi_index = 0;
static uint32_t s_dispi_write_count = 0;

/* BGA Fault Injection Knobs */
static bool s_inject_apply_readback_virt_w = false;
static bool s_inject_rollback_readback_fail = false;

typedef enum {
    FAKE_BGA_IDLE = 0,
    FAKE_BGA_PROGRAMMING,
    FAKE_BGA_APPLY_VERIFY,
    FAKE_BGA_ROLLING_BACK,
} fake_bga_phase_t;

static fake_bga_phase_t s_phase = FAKE_BGA_IDLE;

static uint16_t fake_io_read16(uint16_t port)
{
    if (port == VBE_DISPI_IOPORT_INDEX) {
        return s_dispi_index;
    }
    if (port == VBE_DISPI_IOPORT_DATA) {
        uint16_t idx = s_dispi_index;
        /* GETCAPS check */
        if (s_dispi_regs[VBE_DISPI_INDEX_ENABLE] & VBE_DISPI_GETCAPS) {
            if (idx == VBE_DISPI_INDEX_XRES) return 1920;
            if (idx == VBE_DISPI_INDEX_YRES) return 1080;
            if (idx == VBE_DISPI_INDEX_BPP)  return 32;
        }

        if (idx == VBE_DISPI_INDEX_VIRT_WIDTH && s_inject_apply_readback_virt_w && s_phase == FAKE_BGA_APPLY_VERIFY) {
            return 640; /* Corrupt readback during apply */
        }
        if (idx == VBE_DISPI_INDEX_XRES && s_inject_rollback_readback_fail && s_phase == FAKE_BGA_ROLLING_BACK) {
            return 123; /* Corrupt rollback readback */
        }

        if (idx < 16) {
            return s_dispi_regs[idx];
        }
        return 0;
    }
    return 0;
}

static void fake_io_write16(uint16_t port, uint16_t val)
{
    s_dispi_write_count++;
    if (port == VBE_DISPI_IOPORT_INDEX) {
        s_dispi_index = val;
    } else if (port == VBE_DISPI_IOPORT_DATA) {
        uint16_t idx = s_dispi_index;
        if (idx == VBE_DISPI_INDEX_ENABLE) {
            if (val == VBE_DISPI_DISABLED) {
                if (s_phase == FAKE_BGA_APPLY_VERIFY) {
                    s_phase = FAKE_BGA_ROLLING_BACK;
                } else {
                    s_phase = FAKE_BGA_PROGRAMMING;
                }
            } else if (val & VBE_DISPI_NOCLEARMEM) {
                if (s_phase == FAKE_BGA_PROGRAMMING) {
                    s_phase = FAKE_BGA_APPLY_VERIFY;
                }
            }
        }
        if (idx == VBE_DISPI_INDEX_VIRT_WIDTH && val > 0) {
            s_dispi_regs[VBE_DISPI_INDEX_VIRT_HEIGHT] = (uint16_t)((16 * 1024 * 1024) / (val * 4));
        }
        if (idx < 16) {
            s_dispi_regs[idx] = val;
        }
    }
}

static int fake_pci_read32(struct pci_device *pdev, uint16_t offset, uint32_t *out)
{
    (void)pdev;
    if (!out) return -EINVAL;
    uint16_t dword_idx = offset / 4;
    if (dword_idx >= 16) return -EINVAL;
    *out = s_pci_conf[dword_idx];
    return 0;
}

static int fake_pci_write32(struct pci_device *pdev, uint16_t offset, uint32_t val)
{
    (void)pdev;
    uint16_t dword_idx = offset / 4;
    if (dword_idx >= 16) return -EINVAL;

    if (dword_idx == 1) {
        uint16_t new_cmd = val & 0xFFFF;
        s_pci_conf[1] = (s_pci_conf[1] & 0xFFFF0000U) | new_cmd;
        return 0;
    }

    if (dword_idx == 4) { /* BAR0 sizing probe */
        if (val == 0xFFFFFFFFU) {
            s_pci_conf[4] = 0xFF000008U; /* 16 MB mask */
        } else {
            s_pci_conf[4] = val;
        }
        return 0;
    }

    s_pci_conf[dword_idx] = val;
    return 0;
}

/* ── Mock User-Memory and FT-Copy Instrumentation ── */
static uint32_t g_copy_from_user_count = 0;
static size_t   g_copy_from_user_bytes = 0;
static uint32_t g_copy_to_user_count = 0;
static size_t   g_copy_to_user_bytes __attribute__((unused)) = 0;

static bool g_mock_user_range_valid = true;
static bool g_mock_user_readonly = false;
static bool g_inject_copy_from_fail = false;
static bool g_inject_copy_to_fail = false;

bool syscall_check_user_range(uint64_t addr, uint64_t len, bool writable)
{
    if (addr == 0) return false;
    if (!g_mock_user_range_valid) return false;
    if (writable && g_mock_user_readonly) return false;
    (void)len;
    return true;
}

ssize_t copy_from_user_ft_res(void *dst, const void *src, size_t n,
                              void (*on_fault)(void *), void *arg)
{
    (void)on_fault; (void)arg;
    if (g_inject_copy_from_fail) {
        return -EFAULT;
    }
    g_copy_from_user_count++;
    g_copy_from_user_bytes += n;
    memcpy(dst, src, n);
    return (ssize_t)n;
}

ssize_t copy_to_user_ft_res(void *dst, const void *src, size_t n,
                            void (*on_fault)(void *), void *arg)
{
    (void)on_fault; (void)arg;
    if (g_inject_copy_to_fail) {
        return -EFAULT;
    }
    g_copy_to_user_count++;
    g_copy_to_user_bytes += n;
    memcpy(dst, src, n);
    return (ssize_t)n;
}

/* devfs, font and serial stubs */
#include <driver/font.h>

void write_serial_unlocked(unsigned char c) { (void)c; }
void write_serial(char c) { (void)c; }
void vfs_node_put(struct vfs_node *n) { (void)n; }
int x86_vmm_map_4k(uint64_t *pgdir, uint64_t phys, uint64_t virt, uint64_t flags) { (void)pgdir; (void)phys; (void)virt; (void)flags; return 0; }
void vmm_unmap_4k_page(uint64_t *pgdir, uint64_t virt) { (void)pgdir; (void)virt; }
int arch_vmm_query_4k(uint64_t *pgdir, uint64_t virt, uint64_t *phys_out, uint32_t *vm_out) { (void)pgdir; (void)virt; (void)phys_out; (void)vm_out; return -ENOENT; }

static struct {
    unsigned count;
    int col;
    int row;
} g_glyph;

void putchar_at_snap(const struct fb_snapshot *snap, int col, int row, unsigned int FRcolor, unsigned int BKcolor, unsigned char c)
{
    (void)snap; (void)FRcolor; (void)BKcolor; (void)c;
    g_glyph.count++;
    g_glyph.col = col;
    g_glyph.row = row;
}

static psf2_t g_test_font = {
    .magic = 0x864ab572,
    .version = 0,
    .headersize = 32,
    .flags = 0,
    .numglyph = 256,
    .bytesperglyph = 16,
    .height = 16,
    .width = 8,
};
psf2_t *font = &g_test_font;

/* ── Environment Setup Helper ── */
static void setup_test_environment(void)
{
    fb_resolution_runtime_reset();
    bga_reset_for_test();
    g_glyph.count = 0;

    if (!g_test_vram) {
        g_test_vram = (uint32_t *)malloc(TEST_FB_BYTES);
    }
    memset(g_test_vram, 0, TEST_FB_BYTES);

    g_copy_from_user_count = 0;
    g_copy_from_user_bytes = 0;
    g_copy_to_user_count = 0;
    g_copy_to_user_bytes = 0;
    g_mock_user_range_valid = true;
    g_mock_user_readonly = false;
    g_inject_copy_from_fail = false;
    g_inject_copy_to_fail = false;

    /* Initialize Fake Hardware */
    memset(s_pci_conf, 0, sizeof(s_pci_conf));
    s_pci_conf[0] = 0x11111234U; /* BGA */
    s_pci_conf[1] = FAKE_PCI_STATUS_DEFAULT | FAKE_PCI_CMD_DEFAULT;
    s_pci_conf[2] = 0x03000000U;
    s_pci_conf[4] = (uint32_t)(FAKE_PCI_BAR0_BASE | 0x08U);
    s_pci_conf[5] = 0;

    memset(s_dispi_regs, 0, sizeof(s_dispi_regs));
    s_dispi_index = 0;
    s_dispi_write_count = 0;
    s_dispi_regs[VBE_DISPI_INDEX_ID] = VBE_DISPI_ID5;
    s_dispi_regs[VBE_DISPI_INDEX_XRES] = 800;
    s_dispi_regs[VBE_DISPI_INDEX_YRES] = 600;
    s_dispi_regs[VBE_DISPI_INDEX_BPP] = 32;
    s_dispi_regs[VBE_DISPI_INDEX_ENABLE] = VBE_DISPI_ENABLED | VBE_DISPI_LFB_ENABLED;
    s_dispi_regs[VBE_DISPI_INDEX_BANK] = 0;
    s_dispi_regs[VBE_DISPI_INDEX_VIRT_WIDTH] = 800;
    s_dispi_regs[VBE_DISPI_INDEX_VIRT_HEIGHT] = 4096;
    s_dispi_regs[VBE_DISPI_INDEX_X_OFFSET] = 0;
    s_dispi_regs[VBE_DISPI_INDEX_Y_OFFSET] = 0;
    s_dispi_regs[VBE_DISPI_INDEX_VIDEO_MEMORY_64K] = 256; /* 16 MB */

    s_inject_apply_readback_virt_w = false;
    s_inject_rollback_readback_fail = false;
    s_phase = FAKE_BGA_IDLE;

    bga_set_transport_for_test(fake_io_read16, fake_io_write16, fake_pci_read32, fake_pci_write32);

    /* Setup Pos */
    memset(&Pos, 0, sizeof(Pos));
    Pos.XResolution = 800;
    Pos.YResolution = 600;
    Pos.Phy_addr = (uint32_t *)FAKE_PCI_BAR0_BASE;
    Pos.FB_addr = g_test_vram;
    Pos.FB_length = TEST_FB_BYTES;

    /* Bootstrap display coordinator */
    struct fb_info init_info = {
        .width = 800,
        .height = 600,
        .stride = 800 * 4,
        .bpp = 32,
        .format = FB_FORMAT_RGB32
    };
    fb_bootstrap_state(FAKE_PCI_BAR0_BASE, TEST_FB_BYTES, &init_info);
    fb_publish_initial_mapping(g_test_vram, TEST_FB_BYTES);
}

static void probe_test_bga(void)
{
    struct pci_device fake_pdev;
    memset(&fake_pdev, 0, sizeof(fake_pdev));
    fake_pdev.vendor = BGA_PCI_VENDOR_ID;
    fake_pdev.device = BGA_PCI_DEVICE_ID;
    fake_pdev.class_code = 0x030000;
    fake_pdev.bars[0].kind = PCI_BAR_MMIO32;
    fake_pdev.bars[0].address = FAKE_PCI_BAR0_BASE;
    fake_pdev.bars[0].valid = true;
    fake_pdev.bars[0].index = 0;

    struct pci_device_id match_id;
    memset(&match_id, 0, sizeof(match_id));
    match_id.vendor = BGA_PCI_VENDOR_ID;
    match_id.device = BGA_PCI_DEVICE_ID;

    int prc = bga_probe(&fake_pdev, &match_id);
    CHECK_EQ(0, prc);
    Pos.FB_addr = g_test_vram;
    s_dispi_write_count = 0;
}

/* ── Test 1: Query Pointer Directions and FBIOGET_MODES capacity handling ── */
static void test_query_pointer_directions(void)
{
    printf("\n--- test_query_pointer_directions ---\n");
    setup_test_environment();
    probe_test_bga();

    /* 1. FBIOGET_CURR_MODE: pure output, does NOT copy_from_user */
    struct fb_info curr_info;
    memset(&curr_info, 0xCC, sizeof(curr_info));
    g_copy_from_user_count = 0;
    g_copy_to_user_count = 0;

    int rc = fb_ops.ioctl(NULL, FBIOGET_CURR_MODE, &curr_info);
    CHECK_EQ(0, rc);
    CHECK_EQ(0, g_copy_from_user_count);
    CHECK_EQ(1, g_copy_to_user_count);
    CHECK_EQ(800, curr_info.width);
    CHECK_EQ(600, curr_info.height);
    CHECK_EQ(3200, curr_info.stride);
    CHECK_EQ(32, curr_info.bpp);
    CHECK_EQ(FB_FORMAT_RGB32, curr_info.format);

    /* 2. FBIOGET_STATE: pure output, does NOT copy_from_user */
    struct fb_state curr_state;
    memset(&curr_state, 0xCC, sizeof(curr_state));
    g_copy_from_user_count = 0;
    g_copy_to_user_count = 0;

    rc = fb_ops.ioctl(NULL, FBIOGET_STATE, &curr_state);
    CHECK_EQ(0, rc);
    CHECK_EQ(0, g_copy_from_user_count);
    CHECK_EQ(1, g_copy_to_user_count);
    CHECK_EQ(800, curr_state.info.width);
    CHECK_EQ(600, curr_state.info.height);
    CHECK_EQ(0, curr_state.reserved);
    CHECK_TRUE(curr_state.generation >= 1);

    /* 3. FBIOGET_MODES capacity handling */
    /* Case A: capacity 17 -> EINVAL */
    struct fb_modes_req req;
    memset(&req, 0xAA, sizeof(req));
    req.capacity = 17;
    rc = fb_ops.ioctl(NULL, FBIOGET_MODES, &req);
    CHECK_EQ(-EINVAL, rc);

    /* Case B: capacity 0 -> count 0, total 9, returns 0, modes zeroed */
    memset(&req, 0xAA, sizeof(req));
    req.capacity = 0;
    g_copy_from_user_count = 0;
    g_copy_from_user_bytes = 0;

    rc = fb_ops.ioctl(NULL, FBIOGET_MODES, &req);
    CHECK_EQ(0, rc);
    CHECK_EQ(1, g_copy_from_user_count);
    CHECK_EQ(sizeof(uint32_t), g_copy_from_user_bytes); /* Read ONLY capacity! */
    CHECK_EQ(0, req.capacity);
    CHECK_EQ(0, req.count);
    CHECK_EQ(9, req.total);
    for (int i = 0; i < FB_MAX_MODES; i++) {
        CHECK_EQ(0, req.modes[i].width);
        CHECK_EQ(0, req.modes[i].height);
    }

    /* Case C: capacity 1 -> truncate to 1, modes[0] populated, rest zeroed */
    memset(&req, 0xAA, sizeof(req));
    req.capacity = 1;
    rc = fb_ops.ioctl(NULL, FBIOGET_MODES, &req);
    CHECK_EQ(0, rc);
    CHECK_EQ(1, req.capacity);
    CHECK_EQ(1, req.count);
    CHECK_EQ(9, req.total);
    CHECK_EQ(640, req.modes[0].width);
    CHECK_EQ(480, req.modes[0].height);
    for (int i = 1; i < FB_MAX_MODES; i++) {
        CHECK_EQ(0, req.modes[i].width);
        CHECK_EQ(0, req.modes[i].height);
    }

    /* Case D: capacity 16 -> returns all 9 supported modes, remainder zeroed */
    memset(&req, 0xAA, sizeof(req));
    req.capacity = 16;
    rc = fb_ops.ioctl(NULL, FBIOGET_MODES, &req);
    CHECK_EQ(0, rc);
    CHECK_EQ(16, req.capacity);
    CHECK_EQ(9, req.count);
    CHECK_EQ(9, req.total);
    CHECK_EQ(640, req.modes[0].width);
    CHECK_EQ(800, req.modes[1].width);
    CHECK_EQ(1920, req.modes[8].width);
    for (int i = 9; i < FB_MAX_MODES; i++) {
        CHECK_EQ(0, req.modes[i].width);
        CHECK_EQ(0, req.modes[i].height);
    }
}

/* ── Test 2: Unknown cmd, FBIOSURRENDER, NULL pointers, range/copy faults ── */
static void test_ioctl_fault_cleanup(void)
{
    printf("\n--- test_ioctl_fault_cleanup ---\n");
    setup_test_environment();
    probe_test_bga();

    /* 1. Unknown cmd returns -ENOTTY immediately without inspecting arg */
    int rc = fb_ops.ioctl(NULL, 0x9999, NULL);
    CHECK_EQ(-ENOTTY, rc);
    rc = fb_ops.ioctl(NULL, 0x9999, (void *)0x12345678ULL);
    CHECK_EQ(-ENOTTY, rc);

    /* 2. FBIOSURRENDER takes no pointer arg, succeeds even if arg == NULL */
    rc = fb_ops.ioctl(NULL, FBIOSURRENDER, NULL);
    CHECK_EQ(0, rc);
    rc = fb_ops.ioctl(NULL, FBIOSURRENDER, (void *)0x12345678ULL);
    CHECK_EQ(0, rc);

    /* 3. Known ioctls with NULL pointer return -EFAULT */
    rc = fb_ops.ioctl(NULL, FBIOGET_MODES, NULL);
    CHECK_EQ(-EFAULT, rc);
    rc = fb_ops.ioctl(NULL, FBIOSET_MODE, NULL);
    CHECK_EQ(-EFAULT, rc);
    rc = fb_ops.ioctl(NULL, FBIOGET_CURR_MODE, NULL);
    CHECK_EQ(-EFAULT, rc);
    rc = fb_ops.ioctl(NULL, FBIOGET_STATE, NULL);
    CHECK_EQ(-EFAULT, rc);

    /* 4. Invalid user range -> -EFAULT */
    struct fb_info dummy_info;
    struct fb_set_mode_req dummy_set = { .width = 800, .height = 600, .bpp = 32 };
    g_mock_user_range_valid = false;

    rc = fb_ops.ioctl(NULL, FBIOGET_CURR_MODE, &dummy_info);
    CHECK_EQ(-EFAULT, rc);
    rc = fb_ops.ioctl(NULL, FBIOSET_MODE, &dummy_set);
    CHECK_EQ(-EFAULT, rc);
    g_mock_user_range_valid = true;

    /* 5. Read-only user buffer passed to output commands -> -EFAULT */
    g_mock_user_readonly = true;
    rc = fb_ops.ioctl(NULL, FBIOGET_CURR_MODE, &dummy_info);
    CHECK_EQ(-EFAULT, rc);
    rc = fb_ops.ioctl(NULL, FBIOGET_STATE, &dummy_info);
    CHECK_EQ(-EFAULT, rc);
    rc = fb_ops.ioctl(NULL, FBIOGET_MODES, &dummy_info);
    CHECK_EQ(-EFAULT, rc);
    g_mock_user_readonly = false;

    /* 6. Injected copy fault -> -EFAULT and no lock leak */
    g_inject_copy_to_fail = true;
    rc = fb_ops.ioctl(NULL, FBIOGET_CURR_MODE, &dummy_info);
    CHECK_EQ(-EFAULT, rc);
    g_inject_copy_to_fail = false;

    g_inject_copy_from_fail = true;
    rc = fb_ops.ioctl(NULL, FBIOSET_MODE, &dummy_set);
    CHECK_EQ(-EFAULT, rc);
    g_inject_copy_from_fail = false;

    /* Verify mutex was not leaked by checking next ioctl succeeds */
    rc = fb_ops.ioctl(NULL, FBIOGET_CURR_MODE, &dummy_info);
    CHECK_EQ(0, rc);
}

/* ── Test 3: SET no-op (same mode) does not touch hardware or alter state ── */
static void test_set_noop(void)
{
    printf("\n--- test_set_noop ---\n");
    setup_test_environment();
    probe_test_bga();

    /* Put sentinel pattern into framebuffer */
    g_test_vram[0] = 0xDEADBEEFU;
    g_test_vram[100] = 0xCAFEBABEU;

    Pos.XPosition = 10;
    Pos.YPosition = 5;
    console_init();
    console_putchar('A');
    CHECK_EQ(1, g_glyph.count);
    CHECK_EQ(0, g_glyph.col);
    CHECK_EQ(6, g_glyph.row);

    /* Get initial state */
    struct fb_state init_st;
    fb_ops.ioctl(NULL, FBIOGET_STATE, &init_st);
    uint64_t init_gen = init_st.generation;

    s_dispi_write_count = 0;

    /* Call FBIOSET_MODE with 800x600 (same mode, bpp=32) */
    struct fb_set_mode_req req = { .width = 800, .height = 600, .bpp = 32 };
    int rc = fb_ops.ioctl(NULL, FBIOSET_MODE, &req);
    CHECK_EQ(0, rc);

    /* Assert 0 hardware writes */
    CHECK_EQ(0, s_dispi_write_count);

    /* Assert generation unchanged */
    struct fb_state new_st;
    fb_ops.ioctl(NULL, FBIOGET_STATE, &new_st);
    CHECK_EQ(init_gen, new_st.generation);

    /* Assert framebuffer contents intact (no clearing) */
    CHECK_EQ(0xDEADBEEFU, g_test_vram[0]);
    CHECK_EQ(0xCAFEBABEU, g_test_vram[100]);

    CHECK_EQ(10, Pos.XPosition);
    CHECK_EQ(5, Pos.YPosition);
    console_putchar('B');
    CHECK_EQ(2, g_glyph.count);
    CHECK_EQ(1, g_glyph.col);
    CHECK_EQ(6, g_glyph.row);

    /* Call with bpp=0 (default 32) -> also no-op */
    req.bpp = 0;
    rc = fb_ops.ioctl(NULL, FBIOSET_MODE, &req);
    CHECK_EQ(0, rc);
    CHECK_EQ(0, s_dispi_write_count);
}

/* ── Test 4: SET rollback on apply failure ── */
static void test_set_rollback(void)
{
    printf("\n--- test_set_rollback ---\n");
    setup_test_environment();
    probe_test_bga();

    /* Fill framebuffer */
    memset(g_test_vram, 0x55, 800 * 600 * 4);

    Pos.XPosition = 7;
    Pos.YPosition = 3;
    console_init();
    console_putchar('A');
    CHECK_EQ(1, g_glyph.count);
    CHECK_EQ(0, g_glyph.col);
    CHECK_EQ(4, g_glyph.row);

    struct fb_state init_st;
    fb_ops.ioctl(NULL, FBIOGET_STATE, &init_st);
    uint64_t init_gen = init_st.generation;

    /* Inject apply readback failure -> BGA will rollback to 800x600 */
    s_inject_apply_readback_virt_w = true;
    s_inject_rollback_readback_fail = false;

    struct fb_set_mode_req req = { .width = 1024, .height = 768, .bpp = 32 };
    int rc = fb_ops.ioctl(NULL, FBIOSET_MODE, &req);
    CHECK_EQ(-EIO, rc);

    /* Mode remains old size */
    struct fb_state cur_st;
    fb_ops.ioctl(NULL, FBIOGET_STATE, &cur_st);
    CHECK_EQ(800, cur_st.info.width);
    CHECK_EQ(600, cur_st.info.height);

    /* Generation is incremented to invalidate views */
    CHECK_EQ(init_gen + 1, cur_st.generation);

    /* Old active area was cleared */
    CHECK_EQ(0u, g_test_vram[0]);
    CHECK_EQ(0u, g_test_vram[800 * 300]);

    CHECK_EQ(0, Pos.XPosition);
    CHECK_EQ(0, Pos.YPosition);
    console_putchar('B');
    CHECK_EQ(2, g_glyph.count);
    CHECK_EQ(0, g_glyph.col);
    CHECK_EQ(0, g_glyph.row);

    s_inject_apply_readback_virt_w = false;
}

/* ── Test 5: SET permanent backend failure ── */
static void test_set_failed_backend(void)
{
    printf("\n--- test_set_failed_backend ---\n");
    setup_test_environment();
    probe_test_bga();

    /* Inject failure on apply AND rollback -> BGA_FAILED */
    s_inject_apply_readback_virt_w = true;
    s_inject_rollback_readback_fail = true;

    struct fb_set_mode_req req = { .width = 1024, .height = 768, .bpp = 32 };
    int rc = fb_ops.ioctl(NULL, FBIOSET_MODE, &req);
    CHECK_EQ(-EIO, rc);

    /* Subsequent queries return -EIO */
    struct fb_state st;
    CHECK_EQ(-EIO, fb_ops.ioctl(NULL, FBIOGET_STATE, &st));

    struct fb_info info;
    CHECK_EQ(-EIO, fb_ops.ioctl(NULL, FBIOGET_CURR_MODE, &info));

    struct fb_modes_req mreq = { .capacity = 16 };
    CHECK_EQ(-EIO, fb_ops.ioctl(NULL, FBIOGET_MODES, &mreq));

    /* Subsequent SET returns -EIO and does not touch hardware */
    s_dispi_write_count = 0;
    req.width = 640;
    req.height = 480;
    CHECK_EQ(-EIO, fb_ops.ioctl(NULL, FBIOSET_MODE, &req));
    CHECK_EQ(0, s_dispi_write_count);

    /* FBIOSURRENDER still succeeds */
    CHECK_EQ(0, fb_ops.ioctl(NULL, FBIOSURRENDER, NULL));

    s_inject_apply_readback_virt_w = false;
    s_inject_rollback_readback_fail = false;
}

/* ── Test 6: raw sticky blocks changing layout (-EBUSY) but permits same mode (0) ── */
static void test_raw_sticky_behavior(void)
{
    printf("\n--- test_raw_sticky_behavior ---\n");
    setup_test_environment();
    probe_test_bga();

    /* Mark raw mmap seen */
    fb_mark_raw_mmap_seen();
    CHECK_TRUE(fb_has_raw_mmap_seen());

    /* Same mode succeeds with 0 */
    struct fb_set_mode_req same_req = { .width = 800, .height = 600, .bpp = 32 };
    int rc = fb_ops.ioctl(NULL, FBIOSET_MODE, &same_req);
    CHECK_EQ(0, rc);

    /* Changing mode returns -EBUSY */
    struct fb_set_mode_req diff_req = { .width = 1024, .height = 768, .bpp = 32 };
    rc = fb_ops.ioctl(NULL, FBIOSET_MODE, &diff_req);
    CHECK_EQ(-EBUSY, rc);
}

/* ── Test 7: Behavior when BGA backend is unprobed ── */
static void test_unprobed_bga(void)
{
    printf("\n--- test_unprobed_bga ---\n");
    setup_test_environment();
    /* Do NOT probe BGA */

    /* FBIOGET_CURR_MODE returns GOP initial mode */
    struct fb_info info;
    int rc = fb_ops.ioctl(NULL, FBIOGET_CURR_MODE, &info);
    CHECK_EQ(0, rc);
    CHECK_EQ(800, info.width);
    CHECK_EQ(600, info.height);

    /* FBIOGET_STATE returns GOP initial mode */
    struct fb_state st;
    rc = fb_ops.ioctl(NULL, FBIOGET_STATE, &st);
    CHECK_EQ(0, rc);
    CHECK_EQ(800, st.info.width);
    CHECK_EQ(1, st.generation);

    /* FBIOGET_MODES returns -ENODEV */
    struct fb_modes_req mreq = { .capacity = 16 };
    rc = fb_ops.ioctl(NULL, FBIOGET_MODES, &mreq);
    CHECK_EQ(-ENODEV, rc);

    /* FBIOSET_MODE returns -ENODEV */
    struct fb_set_mode_req sreq = { .width = 640, .height = 480, .bpp = 32 };
    rc = fb_ops.ioctl(NULL, FBIOSET_MODE, &sreq);
    CHECK_EQ(-ENODEV, rc);

    /* FBIOSURRENDER still succeeds */
    rc = fb_ops.ioctl(NULL, FBIOSURRENDER, NULL);
    CHECK_EQ(0, rc);
}

static void test_compositor_blocks_surrender_and_set_mode(void)
{
    printf("\n--- test_compositor_blocks_surrender_and_set_mode ---\n");
    setup_test_environment();
    probe_test_bga();

    int comp_cookie = 77;
    gfx_view_desc_t full = { 0, 0, 800, 600 };
    CHECK_EQ(0, fb_owner_acquire_ex(&comp_cookie, 1, GFX_ACQUIRE_FLAG_COMPOSITOR, &full));

    CHECK_EQ(-EACCES, fb_ops.ioctl(NULL, FBIOSURRENDER, NULL));

    struct fb_set_mode_req req = { 640, 480, 32 };
    CHECK_EQ(-EACCES, fb_ops.ioctl(NULL, FBIOSET_MODE, &req));

    /* After compositor exits/detaches, FBIOSURRENDER succeeds again */
    fb_owner_detach(&comp_cookie);
    CHECK_EQ(0, fb_ops.ioctl(NULL, FBIOSURRENDER, NULL));
}


/* ── Test 9: DISP-1A /dev/fb ioctls (caps, flush_rects, flip, cursor, poll_evt) ── */
static int g_mock_flush_calls;
static uint32_t g_mock_flush_count;
static int g_mock_flip_calls;
static uint16_t g_mock_flip_yoff;
static int g_mock_cursor_img_calls;
static uint32_t g_mock_cursor_w, g_mock_cursor_h;
static int g_mock_cursor_move_calls;
static int32_t g_mock_cursor_x, g_mock_cursor_y;
static uint32_t g_mock_cursor_visible;
static int g_mock_evt_pending;

static bool mock_accel_can_pageflip(void *ctx, uint32_t height)
{
    (void)ctx;
    return height > 0;
}

static int mock_accel_flush_rects(void *ctx, uint32_t y_off,
                                  const struct fb_rect *rects, uint32_t count)
{
    (void)ctx; (void)y_off;
    g_mock_flush_calls++;
    g_mock_flush_count = count;
    return (rects && count > 0) ? 0 : -EINVAL;
}

static int mock_accel_present_page(void *ctx, uint16_t y_off,
                                   const struct fb_rect *rects, uint32_t count)
{
    (void)ctx; (void)rects; (void)count;
    g_mock_flip_calls++;
    g_mock_flip_yoff = y_off;
    return 0;
}

static int mock_accel_cursor_set_image(void *ctx, uint32_t w, uint32_t h,
                                       uint32_t hot_x, uint32_t hot_y,
                                       const uint32_t *argb8888)
{
    (void)ctx; (void)argb8888; (void)hot_x; (void)hot_y;
    g_mock_cursor_img_calls++;
    g_mock_cursor_w = w;
    g_mock_cursor_h = h;
    return 0;
}

static int mock_accel_cursor_move(void *ctx, int32_t x, int32_t y, bool visible)
{
    (void)ctx;
    g_mock_cursor_move_calls++;
    g_mock_cursor_x = x;
    g_mock_cursor_y = y;
    g_mock_cursor_visible = visible ? 1u : 0u;
    return 0;
}

static int mock_accel_poll_evt(void *ctx, struct fb_display_event *out)
{
    (void)ctx;
    memset(out, 0, sizeof(*out));
    if (g_mock_evt_pending) {
        out->changed = 1;
        out->preferred_width = 1280;
        out->preferred_height = 720;
        out->event_seq = 1;
        g_mock_evt_pending = 0;
    }
    return 0;
}


static uint32_t mock_accel_filter_modes(void *ctx, const fb_backend_caps_t *caps,
                                        uint64_t mapped_size,
                                        struct fb_info out[FB_MAX_MODES])
{
    (void)ctx; (void)caps; (void)mapped_size; (void)out;
    return 0;
}

static enum fb_backend_result mock_accel_apply_mode(void *ctx,
                                                    const struct fb_info *target,
                                                    struct fb_mode_result *out)
{
    (void)ctx;
    if (out && target) {
        out->info = *target;
        out->phys_addr = 0;
        out->mapped_addr = NULL;
        out->mapped_size = 0;
    }
    return FB_BACKEND_APPLIED;
}

static const struct fb_backend_ops g_mock_accel_ops = {
    .filter_modes = mock_accel_filter_modes,
    .apply_mode = mock_accel_apply_mode,
    .name = "mock-virtio-gpu",
    .can_pageflip = mock_accel_can_pageflip,
    .flush_rects = mock_accel_flush_rects,
    .present_page = mock_accel_present_page,
    .cursor_set_image = mock_accel_cursor_set_image,
    .cursor_move = mock_accel_cursor_move,
    .poll_display_event = mock_accel_poll_evt,
};

static void test_disp1a_fb_ioctls(void)
{
    printf("\n--- test_disp1a_fb_ioctls ---\n");
    setup_test_environment();
    g_mock_flush_calls = 0;
    g_mock_flush_count = 0;
    g_mock_flip_calls = 0;
    g_mock_flip_yoff = 9999;
    g_mock_cursor_img_calls = 0;
    g_mock_cursor_move_calls = 0;
    g_mock_evt_pending = 0;

    /* 1. Without accelerated backend: flags=0, flip/cursor -> -ENOTSUP, poll -> changed=0 */
    struct fb_caps caps;
    CHECK_EQ(0, fb_ops.ioctl(NULL, FBIOGET_CAPS, &caps));
    CHECK_EQ(0u, caps.flags);
    CHECK_EQ(1u, caps.page_count);

    struct fb_flip_req flip = { .page_index = 1, .flags = 0, .rects = 0, .rect_count = 0, .reserved = 0 };
    CHECK_EQ(-ENOTSUP, fb_ops.ioctl(NULL, FBIOFLIP, &flip));

    struct fb_cursor_move_req cmove = { .x = 10, .y = 20, .visible = 1, .reserved = 0 };
    CHECK_EQ(-ENOTSUP, fb_ops.ioctl(NULL, FBIOMOVE_CURSOR, &cmove));

    struct fb_display_event ev;
    CHECK_EQ(0, fb_ops.ioctl(NULL, FBIOPOLL_DISPLAY_EVT, &ev));
    CHECK_EQ(0u, ev.changed);

    /* 2. Register accelerated mock backend */
    fb_backend_caps_t bcaps = {
        .vram_bytes = 16u * 1024u * 1024u,
        .max_width = 1920,
        .max_height = 1080,
        .max_bpp = 32,
        .flags = FB_BACKEND_FLAG_BATCH_FLUSH | FB_BACKEND_FLAG_PAGEFLIP |
                 FB_BACKEND_FLAG_HW_CURSOR | FB_BACKEND_FLAG_DISPLAY_EVENT,
    };
    static uint32_t mock_fb_buf[64];
    CHECK_EQ(0, fb_install_backend_ops(&g_mock_accel_ops, NULL, &bcaps, mock_fb_buf, 16u * 1024u * 1024u));

    CHECK_EQ(0, fb_ops.ioctl(NULL, FBIOGET_CAPS, &caps));
    CHECK_EQ((uint32_t)(FB_CAP_BATCH_FLUSH | FB_CAP_PAGEFLIP |
                        FB_CAP_HW_CURSOR | FB_CAP_DISPLAY_EVENT),
             caps.flags);
    CHECK_EQ(64u, caps.max_cursor_w);
    CHECK_EQ(64u, caps.max_cursor_h);
    CHECK_EQ(2u, caps.page_count);

    /* 3. FBIOFLUSH_RECTS happy path + validation */
    struct fb_rect rects[2] = { { 0, 0, 100, 50 }, { 10, 10, 20, 20 } };
    struct fb_flush_rects_req freq = { .rects = (uint64_t)(uintptr_t)rects, .count = 2, .y_offset = 0 };
    CHECK_EQ(0, fb_ops.ioctl(NULL, FBIOFLUSH_RECTS, &freq));
    CHECK_EQ(1, g_mock_flush_calls);
    CHECK_EQ(2u, g_mock_flush_count);

    struct fb_flush_rects_req bad_freq = { .rects = (uint64_t)(uintptr_t)rects, .count = 0, .y_offset = 0 };
    CHECK_EQ(-EINVAL, fb_ops.ioctl(NULL, FBIOFLUSH_RECTS, &bad_freq));
    bad_freq.count = FB_FLUSH_RECTS_MAX + 1;
    CHECK_EQ(-EINVAL, fb_ops.ioctl(NULL, FBIOFLUSH_RECTS, &bad_freq));
    struct fb_rect oob_rect = { 790, 0, 20, 10 };
    struct fb_flush_rects_req oob_freq = { .rects = (uint64_t)(uintptr_t)&oob_rect, .count = 1, .y_offset = 0 };
    CHECK_EQ(-EINVAL, fb_ops.ioctl(NULL, FBIOFLUSH_RECTS, &oob_freq));

    /* 4. FBIOFLIP happy path + bad page */
    flip.page_index = 1;
    CHECK_EQ(0, fb_ops.ioctl(NULL, FBIOFLIP, &flip));
    CHECK_EQ(1, g_mock_flip_calls);
    CHECK_EQ(600u, g_mock_flip_yoff);
    flip.page_index = 2;
    CHECK_EQ(-EINVAL, fb_ops.ioctl(NULL, FBIOFLIP, &flip));

    /* 5. FBIOSET_CURSOR_IMAGE & FBIOMOVE_CURSOR */
    uint32_t pixels[16 * 16];
    memset(pixels, 0xFF, sizeof(pixels));
    struct fb_cursor_image_req cimg = {
        .width = 16, .height = 16, .hot_x = 1, .hot_y = 2,
        .pixels = (uint64_t)(uintptr_t)pixels,
        .flags = 0, .reserved = 0,
    };
    CHECK_EQ(0, fb_ops.ioctl(NULL, FBIOSET_CURSOR_IMAGE, &cimg));
    CHECK_EQ(1, g_mock_cursor_img_calls);
    CHECK_EQ(16u, g_mock_cursor_w);
    CHECK_EQ(16u, g_mock_cursor_h);

    /* Invalid hotspot >= width */
    cimg.hot_x = 16;
    CHECK_EQ(-EINVAL, fb_ops.ioctl(NULL, FBIOSET_CURSOR_IMAGE, &cimg));

    CHECK_EQ(0, fb_ops.ioctl(NULL, FBIOMOVE_CURSOR, &cmove));
    CHECK_EQ(1, g_mock_cursor_move_calls);
    CHECK_EQ(10, g_mock_cursor_x);
    CHECK_EQ(20, g_mock_cursor_y);
    CHECK_EQ(1u, g_mock_cursor_visible);

    /* 6. FBIOPOLL_DISPLAY_EVT */
    g_mock_evt_pending = 1;
    CHECK_EQ(0, fb_ops.ioctl(NULL, FBIOPOLL_DISPLAY_EVT, &ev));
    CHECK_EQ(1u, ev.changed);
    CHECK_EQ(1280u, ev.preferred_width);
    CHECK_EQ(720u, ev.preferred_height);

    /* 7. Compositor isolation blocks mutating /dev/fb ioctls */
    int comp_cookie = 88;
    gfx_view_desc_t full = { 0, 0, 800, 600 };
    CHECK_EQ(0, fb_owner_acquire_ex(&comp_cookie, 1, GFX_ACQUIRE_FLAG_COMPOSITOR, &full));
    CHECK_EQ(-EACCES, fb_ops.ioctl(NULL, FBIOFLUSH_RECTS, &freq));
    flip.page_index = 0;
    CHECK_EQ(-EACCES, fb_ops.ioctl(NULL, FBIOFLIP, &flip));
    CHECK_EQ(-EACCES, fb_ops.ioctl(NULL, FBIOMOVE_CURSOR, &cmove));
    fb_owner_detach(&comp_cookie);
}

/* ── Main Test Runner ── */
static void fold_g_failed_teardown(void)
{
    if (g_failed > 0) {
        __test_stats.total += g_failed;
        __test_stats.failed += g_failed;
        g_failed = 0;
    }
}

HOST_CASE(fb_resolution_ioctl, test_query_pointer_directions, NULL, test_query_pointer_directions, fold_g_failed_teardown);
HOST_CASE(fb_resolution_ioctl, test_ioctl_fault_cleanup, NULL, test_ioctl_fault_cleanup, fold_g_failed_teardown);
HOST_CASE(fb_resolution_ioctl, test_set_noop, NULL, test_set_noop, fold_g_failed_teardown);
HOST_CASE(fb_resolution_ioctl, test_set_rollback, NULL, test_set_rollback, fold_g_failed_teardown);
HOST_CASE(fb_resolution_ioctl, test_set_failed_backend, NULL, test_set_failed_backend, fold_g_failed_teardown);
HOST_CASE(fb_resolution_ioctl, test_raw_sticky_behavior, NULL, test_raw_sticky_behavior, fold_g_failed_teardown);
HOST_CASE(fb_resolution_ioctl, test_unprobed_bga, NULL, test_unprobed_bga, fold_g_failed_teardown);
HOST_CASE(fb_resolution_ioctl, test_compositor_blocks_surrender_and_set_mode, NULL, test_compositor_blocks_surrender_and_set_mode, fold_g_failed_teardown);
HOST_CASE(fb_resolution_ioctl, test_disp1a_fb_ioctls, NULL, test_disp1a_fb_ioctls, fold_g_failed_teardown);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
