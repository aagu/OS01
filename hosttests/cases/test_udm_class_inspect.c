/* @os01-test
 * id: test_udm_class_inspect
 * layer: host
 * subsystem: drivers
 * timing: strict
 * tier: pr
 * link: udm-class-inspect
 * scenarios: [drivers.udm.class_inspect]
 */
#include "test_framework.h"
#include <device/device.h>
#include <device/class.h>
#include <device/inspect.h>
#include <bus/platform/platform.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* ── Mock devfs publisher capturing chrdev & blkdev registrations ───── */
struct pub_rec {
    bool is_blk;
    char path[64];
    void *priv;
};

static struct pub_rec s_pubs[16];
static unsigned int   s_pub_count = 0;

static int mock_reg_chrdev(const char *path, void *priv, const struct devfs_ops *ops)
{
    (void)ops;
    if (s_pub_count < 16) {
        s_pubs[s_pub_count].is_blk = false;
        strncpy(s_pubs[s_pub_count].path, path, 63);
        s_pubs[s_pub_count].path[63] = '\0';
        s_pubs[s_pub_count].priv = priv;
        s_pub_count++;
    }
    return 0;
}

static int mock_reg_blkdev_rc = 0;
static const char *mock_reg_blkdev_fail_path = NULL;

static int mock_reg_blkdev(const char *path, struct block_device *blk)
{
    if (mock_reg_blkdev_fail_path && strcmp(path, mock_reg_blkdev_fail_path) == 0) {
        return mock_reg_blkdev_rc;
    }
    if (s_pub_count < 16) {
        s_pubs[s_pub_count].is_blk = true;
        strncpy(s_pubs[s_pub_count].path, path, 63);
        s_pubs[s_pub_count].path[63] = '\0';
        s_pubs[s_pub_count].priv = blk;
        s_pub_count++;
    }
    return 0;
}

static const struct device_class_devfs_hooks s_mock_devfs = {
    .register_chrdev = mock_reg_chrdev,
    .register_blkdev = mock_reg_blkdev,
};

static void reset_all(void)
{
    device_core_reset_for_test();
    device_classes_reset_for_test();
    device_inspect_reset_for_test();
    memset(s_pubs, 0, sizeof(s_pubs));
    s_pub_count = 0;
    mock_reg_blkdev_rc = 0;
    mock_reg_blkdev_fail_path = NULL;
    device_class_set_devfs_hooks_for_test(&s_mock_devfs);
}

/* ── Test 1: Five canonical classes & deferred/immediate devfs pub ──── */

static void test_classes_and_devfs_publish(void)
{
    reset_all();
    assert_eq(0, device_core_init());
    assert_eq(0, device_classes_init());

    assert_true(device_class_find("tty") == device_class_get(DEVICE_CLASS_TTY));
    assert_true(device_class_find("block") == device_class_get(DEVICE_CLASS_BLOCK));
    assert_true(device_class_find("net") == device_class_get(DEVICE_CLASS_NET));
    assert_true(device_class_find("input") == device_class_get(DEVICE_CLASS_INPUT));
    assert_true(device_class_find("display") == device_class_get(DEVICE_CLASS_DISPLAY));

    /* Reject leading '/' in relative devfs path */
    struct device d_bad;
    device_init(&d_bad, "bad0", NULL);
    struct device_class_node bad_node;
    memset(&bad_node, 0, sizeof(bad_node));
    bad_node.kind = DEV_NODE_CHRDEV;
    strcpy(bad_node.devfs_path, "/ttyS0");
    assert_eq(-EINVAL, device_class_bind_node(&d_bad, DEVICE_CLASS_TTY, &bad_node));

    /* Register chrdev + blkdev BEFORE devfs is ready -> deferred */
    struct device d_tty, d_blk;
    device_init(&d_tty, "ttyS0", NULL);
    struct device_class_node n_tty;
    memset(&n_tty, 0, sizeof(n_tty));
    n_tty.kind = DEV_NODE_CHRDEV;
    strcpy(n_tty.devfs_path, "ttyS0");
    int tty_priv = 1;
    n_tty.priv = &tty_priv;
    assert_eq(0, device_class_bind_node(&d_tty, DEVICE_CLASS_TTY, &n_tty));
    assert_eq(0, device_register(&d_tty));

    device_init(&d_blk, "hda", NULL);
    struct device_class_node n_blk;
    memset(&n_blk, 0, sizeof(n_blk));
    n_blk.kind = DEV_NODE_BLKDEV;
    strcpy(n_blk.devfs_path, "hda");
    assert_eq(0, device_class_bind_node(&d_blk, DEVICE_CLASS_BLOCK, &n_blk));
    assert_eq(0, device_register(&d_blk));

    assert_eq(0u, s_pub_count); /* Still deferred */
    assert_false(device_class_get_node(&d_tty)->published);
    assert_false(device_class_get_node(&d_blk)->published);

    /* Publish all pending nodes once /dev is mounted (idempotent) */
    assert_eq(2, device_class_publish_all());
    assert_eq(2u, s_pub_count);
    assert_false(s_pubs[0].is_blk);
    assert_eq(0, strcmp(s_pubs[0].path, "ttyS0"));
    assert_true(s_pubs[1].is_blk);
    assert_eq(0, strcmp(s_pubs[1].path, "hda"));
    assert_true(device_class_get_node(&d_tty)->published);
    assert_true(device_class_get_node(&d_blk)->published);
    assert_eq(0, device_class_publish_all()); /* Idempotent second call */

    /* After devfs is ready, new devices publish immediately on register */
    struct device d_kbd;
    device_init(&d_kbd, "kbd0", NULL);
    struct device_class_node n_kbd;
    memset(&n_kbd, 0, sizeof(n_kbd));
    n_kbd.kind = DEV_NODE_CHRDEV;
    strcpy(n_kbd.devfs_path, "input/kbd0");
    assert_eq(0, device_class_bind_node(&d_kbd, DEVICE_CLASS_INPUT, &n_kbd));
    assert_eq(0, device_register(&d_kbd));
    assert_eq(3u, s_pub_count);
    assert_eq(0, strcmp(s_pubs[2].path, "input/kbd0"));
    assert_true(device_class_get_node(&d_kbd)->published);

    assert_eq(1u, device_class_count_devices(DEVICE_CLASS_TTY));
    assert_eq(1u, device_class_count_devices(DEVICE_CLASS_BLOCK));
    assert_eq(1u, device_class_count_devices(DEVICE_CLASS_INPUT));
    assert_eq(0u, device_class_count_devices(DEVICE_CLASS_NET));

    /* Unregister clears class node slot cleanly */
    device_unregister(&d_kbd);
    assert_true(device_class_get_node(&d_kbd) == NULL);
    device_unregister(&d_blk);
    device_unregister(&d_tty);
}

/* ── Test 2: Inspect snapshot (device tree, resources & root_diag) ──── */

static void test_inspect_snapshot_format(void)
{
    reset_all();
    assert_eq(0, device_core_init());
    assert_eq(0, device_classes_init());
    assert_eq(0, platform_bus_init());
    device_class_set_devfs_ready(true);

    struct device soc;
    device_init(&soc, "soc0", NULL);
    assert_eq(0, device_register(&soc));

    struct platform_device uart;
    memset(&uart, 0, sizeof(uart));
    device_init(&uart.dev, "pl011@9000000", &soc);
    strcpy(uart.compatible, "arm,pl011");
    struct resource r_mmio = resource_mmio(0x09000000ULL, 0x1000ULL, 0, "regs");
    struct resource r_irq  = resource_irq(33ULL, RESOURCE_F_IRQ_LEVEL, "spi");
    assert_eq(0, device_add_resource(&uart.dev, &r_mmio));
    assert_eq(0, device_add_resource(&uart.dev, &r_irq));
    struct device_class_node n_uart;
    memset(&n_uart, 0, sizeof(n_uart));
    n_uart.kind = DEV_NODE_CHRDEV;
    strcpy(n_uart.devfs_path, "ttyAMA0");
    assert_eq(0, device_class_bind_node(&uart.dev, DEVICE_CLASS_TTY, &n_uart));
    assert_eq(0, platform_device_register(&uart));

    device_inspect_set_root_diag(ROOT_DIAG_MOUNTED, "virtio-mmio", 1,
                                 "hda", "hda2", 0);

    char buf[2048];
    size_t len = device_inspect_format(buf, sizeof(buf));
    assert_true(len > 0 && len < sizeof(buf));
    assert_true(strstr(buf, "Version: 1") != NULL);
    assert_true(strstr(buf, "summary buses=1 devices=2") != NULL);
    assert_true(strstr(buf, "root_diag stage=mounted source=virtio-mmio candidates=1 disk=hda part=hda2 err=0") != NULL);
    assert_true(strstr(buf, "dev id=1 name=soc0 ") != NULL);
    assert_true(strstr(buf, "  dev id=2 name=pl011@9000000 bus=platform class=tty ") != NULL);
    assert_true(strstr(buf, "devfs=/dev/ttyAMA0") != NULL);
    assert_true(strstr(buf, "    res mmio 0x9000000..0x9000fff size=0x1000") != NULL);
    assert_true(strstr(buf, "    res irq 33 ") != NULL);

    /* Small buffer truncation safety: complete line boundary + truncated=1\n */
    char tiny[32];
    size_t tlen = device_inspect_format(tiny, sizeof(tiny));
    assert_true(tlen > 0u && tlen < sizeof(tiny));
    assert_eq('\0', tiny[tlen]);
    assert_eq('\n', tiny[tlen - 1]);
    assert_true(strstr(tiny, "truncated=1\n") != NULL);

    platform_device_unregister(&uart);
    device_unregister(&soc);
}

static void test_inspect_128_devices_and_truncation(void)
{
    device_core_reset_for_test();
    device_classes_reset_for_test();
    device_inspect_reset_for_test();
    assert_eq(0, device_core_init());
    assert_eq(0, device_classes_init());

    static struct device devs[DEVICE_MAX_DEVICES];
    for (unsigned int i = 0; i < DEVICE_MAX_DEVICES; i++) {
        char nm[32];
        snprintf(nm, sizeof(nm), "dev%03u", i);
        device_init(&devs[i], nm, NULL);
        for (unsigned int r = 0; r < DEVICE_MAX_RESOURCES; r++) {
            struct resource res = (r == 7u)
                ? resource_irq(32u + i, 0, "irq")
                : resource_mmio(0x10000000ULL + ((uint64_t)i << 16) + ((uint64_t)r << 12),
                                0x1000ULL, 0, "mmio");
            assert_eq(0, device_add_resource(&devs[i], &res));
        }
        assert_eq(0, device_register(&devs[i]));
    }

    static char big[262144];
    size_t n = device_inspect_format(big, sizeof(big));
    assert_true(n > 4096u && n < sizeof(big));
    assert_true(strstr(big, "name=dev127 ") != NULL);
    assert_true(strstr(big, "res irq 159 ") != NULL);
    assert_true(strstr(big, "truncated=1") == NULL);

    /* Short buffer ends on a complete line with truncated=1 */
    char small[512];
    size_t sn = device_inspect_format(small, sizeof(small));
    assert_true(sn > 0 && sn < sizeof(small));
    assert_true(strstr(small, "truncated=1\n") != NULL);
    assert_eq('\n', small[sn - 1]);

    /* device_inspect_format_root_diag with fatal_rc override */
    device_inspect_set_root_diag(ROOT_DIAG_ROOT_MATCH, "profile-guid", 2, "hda", "hda2", 0);
    char rdbuf[256];
    size_t rdlen = device_inspect_format_root_diag(rdbuf, sizeof(rdbuf), -5);
    assert_true(rdlen > 0);
    assert_true(strstr(rdbuf, "root_diag stage=root_match source=profile-guid candidates=2 disk=hda part=hda2 err=-5") != NULL);
    assert_eq(0, device_inspect_get_root_diag()->last_error);

    for (unsigned int i = 0; i < DEVICE_MAX_DEVICES; i++) {
        device_unregister(&devs[i]);
    }
}

struct mock_blk {
    char name[32];
};

static void test_publish_block_node_contract(void)
{
    reset_all();
    assert_eq(0, device_core_init());
    assert_eq(0, device_classes_init());

    struct mock_blk b_vda = { .name = "vda" };
    struct mock_blk b_other = { .name = "hda" };

    struct device d_vda;
    device_init(&d_vda, "virtio_blk0", NULL);
    struct device_class_node n_vda;
    memset(&n_vda, 0, sizeof(n_vda));
    n_vda.kind = DEV_NODE_BLKDEV;
    strcpy(n_vda.devfs_path, "vda");
    n_vda.blk_dev = (struct block_device *)&b_vda;
    assert_eq(0, device_class_bind_node(&d_vda, DEVICE_CLASS_BLOCK, &n_vda));
    assert_eq(0, device_register(&d_vda));

    /* Before devfs ready: owned=true, deferred (no mock_reg_blkdev call yet) */
    bool owned = false;
    assert_eq(0, device_class_publish_block_node((const struct block_device *)&b_vda, &owned));
    assert_true(owned);
    assert_eq(0u, s_pub_count);
    assert_false(device_class_get_node(&d_vda)->published);

    /* Unmanaged block device -> owned=false, rc=0 */
    owned = true;
    assert_eq(0, device_class_publish_block_node((const struct block_device *)&b_other, &owned));
    assert_false(owned);
    assert_eq(0u, s_pub_count);

    /* devfs becomes ready -> publish_all publishes vda */
    device_class_set_devfs_ready(true);
    assert_eq(1, device_class_publish_all());
    assert_eq(1u, s_pub_count);
    assert_eq(0, strcmp(s_pubs[0].path, "vda"));
    assert_true(device_class_get_node(&d_vda)->published);

    /* Idempotent retry after already published */
    owned = false;
    assert_eq(0, device_class_publish_block_node((const struct block_device *)&b_vda, &owned));
    assert_true(owned);
    assert_eq(1u, s_pub_count);

    /* -EEXIST conflict leaves published=false and returns -EEXIST */
    struct mock_blk b_vdb = { .name = "vdb" };
    struct device d_vdb;
    device_init(&d_vdb, "virtio_blk1", NULL);
    struct device_class_node n_vdb;
    memset(&n_vdb, 0, sizeof(n_vdb));
    n_vdb.kind = DEV_NODE_BLKDEV;
    strcpy(n_vdb.devfs_path, "vdb");
    n_vdb.blk_dev = (struct block_device *)&b_vdb;
    device_class_set_devfs_ready(false);
    assert_eq(0, device_class_bind_node(&d_vdb, DEVICE_CLASS_BLOCK, &n_vdb));
    assert_eq(0, device_register(&d_vdb));
    device_class_set_devfs_ready(true);
    mock_reg_blkdev_fail_path = "vdb";
    mock_reg_blkdev_rc = -EEXIST;

    owned = false;
    assert_eq(-EEXIST, device_class_publish_block_node((const struct block_device *)&b_vdb, &owned));
    assert_true(owned);
    assert_false(device_class_get_node(&d_vdb)->published);

    /* Single node failure in publish_all does not block subsequent healthy nodes */
    struct mock_blk b_vdc = { .name = "vdc" };
    struct device d_vdc;
    device_init(&d_vdc, "virtio_blk2", NULL);
    struct device_class_node n_vdc;
    memset(&n_vdc, 0, sizeof(n_vdc));
    n_vdc.kind = DEV_NODE_BLKDEV;
    strcpy(n_vdc.devfs_path, "vdc");
    n_vdc.blk_dev = (struct block_device *)&b_vdc;
    device_class_set_devfs_ready(false);
    assert_eq(0, device_class_bind_node(&d_vdc, DEVICE_CLASS_BLOCK, &n_vdc));
    assert_eq(0, device_register(&d_vdc));
    device_class_set_devfs_ready(true);
    assert_eq(-EEXIST, device_class_publish_all());
    assert_false(device_class_get_node(&d_vdb)->published);
    assert_true(device_class_get_node(&d_vdc)->published);

    /* Legacy -> class -> legacy 3-disk ordering & ownership check */
    device_unregister(&d_vdc);
    device_unregister(&d_vdb);
    device_unregister(&d_vda);
    reset_all();
    assert_eq(0, device_core_init());
    assert_eq(0, device_classes_init());
    device_class_set_devfs_ready(true);

    struct mock_blk b_leg0 = { .name = "hda" };
    struct mock_blk b_cls1 = { .name = "vda" };
    struct mock_blk b_leg2 = { .name = "sda" };

    struct device d_cls1;
    device_init(&d_cls1, "virtio_blk_mid", NULL);
    struct device_class_node n_cls1;
    memset(&n_cls1, 0, sizeof(n_cls1));
    n_cls1.kind = DEV_NODE_BLKDEV;
    strcpy(n_cls1.devfs_path, "vda");
    n_cls1.blk_dev = (struct block_device *)&b_cls1;
    device_class_set_devfs_ready(false);
    assert_eq(0, device_class_bind_node(&d_cls1, DEVICE_CLASS_BLOCK, &n_cls1));
    assert_eq(0, device_register(&d_cls1));
    device_class_set_devfs_ready(true);

    const struct mock_blk *disks[3] = { &b_leg0, &b_cls1, &b_leg2 };
    for (int i = 0; i < 3; i++) {
        bool is_owned = false;
        assert_eq(0, device_class_publish_block_node((const struct block_device *)disks[i], &is_owned));
        if (!is_owned) {
            assert_eq(0, mock_reg_blkdev(disks[i]->name, (struct block_device *)disks[i]));
        }
    }
    assert_eq(3u, s_pub_count);
    assert_eq(0, strcmp(s_pubs[0].path, "hda"));
    assert_eq(0, strcmp(s_pubs[1].path, "vda"));
    assert_eq(0, strcmp(s_pubs[2].path, "sda"));

    device_unregister(&d_cls1);
}

int main(void)
{
    TEST_SUITE("UDM-3 Five Device Classes, DevFS Auto-Publish & Inspect Snapshot");
    test_classes_and_devfs_publish();
    test_inspect_snapshot_format();
    test_inspect_128_devices_and_truncation();
    test_publish_block_node_contract();
    TEST_RESULTS();
}
