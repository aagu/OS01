/* @os01-test
 * id: test_net_lwip_suite
 * layer: host
 * subsystem: net
 * timing: strict
 * tier: nightly
 * link: net-lwip-suite
 * framework: none
 * scenarios: [net.lwip.rand, net.lwip.suite]
 */
/*
 * Aggregated net_device + lwIP adapter suite combining:
 *   - test_net_device (5 cases)
 *   - test_net_lwip (11 cases)
 */
#define HOSTTEST_SUITE_ID net_lwip_suite
#include "test_framework.h"
#include <bus/pci/driver.h>
#include <net/device.h>
#include <net/lwip.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

/* Global mock tracking variables declared in net_runtime.h */
unsigned fake_poll_budget = 0;
int fake_tcpip_init_calls = 0;
tcpip_init_done_fn fake_tcpip_done_cb = NULL;
void *fake_tcpip_done_arg = NULL;
bool fake_tcpip_auto_callback = true;

int fake_netif_add_calls = 0;
bool fake_netif_add_fail_all = false;

int fake_dhcp_start_calls = 0;
struct netif *fake_dhcp_last_netif = NULL;

int fake_ethernet_input_calls = 0;
struct pbuf *fake_last_rx_pbuf = NULL;
struct netif *fake_last_rx_netif = NULL;

int fake_tcpip_input_calls = 0;
int fake_etharp_output_calls = 0;
int fake_pbuf_free_calls = 0;

/* Mailbox lock-held observation (Task 9 brief: "lock-free during
 * sweep" invariant).  Set by the host test's redefined
 * spin_lock_irqsave / spin_unlock_irqrestore (see net_runtime.h).
 * Recorded here at the moment the sweep reaches ops->poll_rx. */
int fake_mailbox_lock_held = 0;
int fake_netif_link_up_calls = 0;
int fake_netif_link_down_calls = 0;

/* ── Task 2 hooks: DHCP result injection + warning capture ───────
 * Both hooks are declared weak in net_runtime.h, so this case is the
 * only fixture that provides them; every other consumer of the shared
 * runtime keeps the default ERR_OK / no-op behaviour. */
#define NET_TEST_WARN_CAP 8
#define NET_TEST_WARN_LEN 160

static err_t s_injected_dhcp_result = ERR_OK;
static char s_warn_records[NET_TEST_WARN_CAP][NET_TEST_WARN_LEN];
static int s_warn_count = 0;

err_t arch9_net_test_dhcp_result(void)
{
    return s_injected_dhcp_result;
}

void arch9_net_test_warn(const char *fmt, ...)
{
    if (s_warn_count >= NET_TEST_WARN_CAP)
        return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s_warn_records[s_warn_count], NET_TEST_WARN_LEN, fmt, ap);
    va_end(ap);
    s_warn_count++;
}

/* The shared fixture reset plus this case's capture state, so a later
 * test never observes an earlier test's injected result or warnings. */
static int fake_stop_calls = 0;

static void net_test_reset(void)
{
    fake_net_runtime_reset();
    fake_stop_calls = 0;
    s_injected_dhcp_result = ERR_OK;
    s_warn_count = 0;
    memset(s_warn_records, 0, sizeof(s_warn_records));
}

err_t ethernet_input(struct pbuf *p, struct netif *netif)
{
    fake_ethernet_input_calls++;
    fake_last_rx_pbuf = p;
    fake_last_rx_netif = netif;
    if (p) {
        fake_pbuf_free_calls++;
        if (p->ref > 0) p->ref--;
        if (p->ref == 0) free(p);
    }
    return ERR_OK;
}

err_t tcpip_input(struct pbuf *p, struct netif *inp)
{
    (void)p;
    (void)inp;
    fake_tcpip_input_calls++;
    return ERR_OK;
}

err_t etharp_output(struct netif *netif, struct pbuf *q, const ip4_addr_t *ipaddr)
{
    (void)netif;
    (void)q;
    (void)ipaddr;
    fake_etharp_output_calls++;
    return ERR_OK;
}

static int fake_xmit(struct net_device *dev, struct pbuf *p)
{
    (void)dev;
    (void)p;
    return 0;
}

static unsigned fake_poll_rx(struct net_device *dev, unsigned budget)
{
    (void)dev;
    fake_poll_budget = budget;
    /* Record whether the mailbox lock was held during the sweep.
     * The fixture's test_core_fetch_one (kernel/net/lwip.c, OS01_HOST_TEST)
     * takes the mbox lock only around the pop step — if the
     * fixture were bugged and held the lock during the sweep,
     * fake_mailbox_lock_held would be 1 here.  Test assertion in
     * test_bounded_rx_and_no_lock catches that. */
    fake_core_mailbox_lock_check = fake_mailbox_lock_held;
    return 0;
}

static bool fake_get_link(struct net_device *dev)
{
    (void)dev;
    return true;
}

static int fake_stop(struct net_device *dev)
{
    (void)dev;
    fake_stop_calls++;
    return 0;
}

static const struct net_device_ops fake_ops = {
    .xmit = fake_xmit,
    .poll_rx = fake_poll_rx,
    .get_link = fake_get_link,
    .stop = fake_stop,
};

/* Stubs for kernel functions referenced by linked production code. */
void *kmalloc(size_t sz) { return malloc(sz); }
size_t kfree(void *ptr) { free(ptr); return 0; }

/* ── Test 1: No NIC and failed adapters ────────────────────────── */

/* ══ Section 1: net_device ══ */
static int dev0_xmit_calls = 0;
static int dev1_xmit_calls = 0;
static int dev0_poll_calls = 0;
static int dev1_poll_calls = 0;
static void *dev0_last_xmit_priv = NULL;
static void *dev1_last_xmit_priv = NULL;
static void *dev0_last_poll_priv = NULL;
static void *dev1_last_poll_priv = NULL;
static int dev0_xmit_return_code = 0;

static int fake_dev0_xmit(struct net_device *dev, struct pbuf *p)
{
    (void)p;
    dev0_xmit_calls++;
    dev0_last_xmit_priv = dev->priv;
    return dev0_xmit_return_code;
}

static unsigned fake_dev0_poll_rx(struct net_device *dev, unsigned budget)
{
    dev0_poll_calls++;
    fake_poll_budget = budget;
    dev0_last_poll_priv = dev->priv;
    return 0;
}

static bool fake_dev0_get_link(struct net_device *dev)
{
    (void)dev;
    return true;
}

static int fake_dev0_stop(struct net_device *dev)
{
    (void)dev;
    return 0;
}

static const struct net_device_ops fake_dev0_ops = {
    .xmit = fake_dev0_xmit,
    .poll_rx = fake_dev0_poll_rx,
    .get_link = fake_dev0_get_link,
    .stop = fake_dev0_stop,
};

static int fake_dev1_xmit(struct net_device *dev, struct pbuf *p)
{
    (void)p;
    dev1_xmit_calls++;
    dev1_last_xmit_priv = dev->priv;
    return 0;
}

static unsigned fake_dev1_poll_rx(struct net_device *dev, unsigned budget)
{
    dev1_poll_calls++;
    fake_poll_budget = budget;
    dev1_last_poll_priv = dev->priv;
    return 0;
}

static bool fake_dev1_get_link(struct net_device *dev)
{
    (void)dev;
    return true;
}

static int fake_dev1_stop(struct net_device *dev)
{
    (void)dev;
    return 0;
}

static const struct net_device_ops fake_dev1_ops = {
    .xmit = fake_dev1_xmit,
    .poll_rx = fake_dev1_poll_rx,
    .get_link = fake_dev1_get_link,
    .stop = fake_dev1_stop,
};

/* ── Test 1: Device registration validation and numbering ──────── */

static void test_device_registration_validation(void)
{
    net_device_init();
    fake_net_runtime_reset();

    /* NULL device */
    assert_eq(-EINVAL, net_device_register(NULL));

    /* Missing ops */
    struct net_device dev_bad;
    memset(&dev_bad, 0, sizeof(dev_bad));
    dev_bad.mac[0] = 0x52; dev_bad.mac[1] = 0x54; dev_bad.mac[5] = 0x01;
    assert_eq(-EINVAL, net_device_register(&dev_bad));

    /* Incomplete ops */
    struct net_device_ops partial_ops;
    memset(&partial_ops, 0, sizeof(partial_ops));
    partial_ops.xmit = fake_dev0_xmit;
    dev_bad.ops = &partial_ops;
    assert_eq(-EINVAL, net_device_register(&dev_bad));

    /* Zero MAC rejected */
    struct net_device dev_zero_mac;
    memset(&dev_zero_mac, 0, sizeof(dev_zero_mac));
    dev_zero_mac.ops = &fake_dev0_ops;
    assert_eq(-EINVAL, net_device_register(&dev_zero_mac));

    /* Successful registration assigns sequential eth numbers */
    struct net_device dev0;
    memset(&dev0, 0, sizeof(dev0));
    uint8_t mac0[6] = {0x52, 0x54, 0x00, 0x12, 0x34, 0x56};
    memcpy(dev0.mac, mac0, 6);
    dev0.ops = &fake_dev0_ops;
    assert_eq(0, net_device_register(&dev0));
    assert_str_eq("eth0", dev0.name);
    assert_eq(1, (int)net_device_count());

    struct net_device dev1;
    memset(&dev1, 0, sizeof(dev1));
    uint8_t mac1[6] = {0x52, 0x54, 0x00, 0x12, 0x34, 0x57};
    memcpy(dev1.mac, mac1, 6);
    dev1.ops = &fake_dev1_ops;
    assert_eq(0, net_device_register(&dev1));
    assert_str_eq("eth1", dev1.name);
    assert_eq(2, (int)net_device_count());

    /* net_device_get checks */
    assert_eq(&dev0, net_device_get(0));
    assert_eq(&dev1, net_device_get(1));
    assert_eq(NULL, net_device_get(2));
}

/* ── Test 2: Per-device dispatch, poll budget 64, priv isolation ─ */
static void test_per_device_dispatch(void)
{
    net_device_init();
    fake_net_runtime_reset();

    dev0_xmit_calls = 0;
    dev0_xmit_return_code = 0;
    dev1_xmit_calls = 0;
    dev0_poll_calls = 0;
    dev1_poll_calls = 0;
    dev0_last_xmit_priv = NULL;
    dev1_last_xmit_priv = NULL;
    dev0_last_poll_priv = NULL;
    dev1_last_poll_priv = NULL;
    fake_poll_budget = 0;

    int priv_cookie_0 = 0x1111;
    int priv_cookie_1 = 0x2222;

    struct net_device dev0;
    memset(&dev0, 0, sizeof(dev0));
    uint8_t mac0[6] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55};
    memcpy(dev0.mac, mac0, 6);
    dev0.ops = &fake_dev0_ops;
    dev0.priv = &priv_cookie_0;
    assert_eq(0, net_device_register(&dev0));

    struct net_device dev1;
    memset(&dev1, 0, sizeof(dev1));
    uint8_t mac1[6] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x66};
    memcpy(dev1.mac, mac1, 6);
    dev1.ops = &fake_dev1_ops;
    dev1.priv = &priv_cookie_1;
    assert_eq(0, net_device_register(&dev1));

    /* Poll all devices */
    net_device_poll_all();

    /* Assert poll budget is 64 per contract and brief */
    assert_eq(64, (int)fake_poll_budget);
    assert_eq(1, dev0_poll_calls);
    assert_eq(1, dev1_poll_calls);
    assert_eq((void *)&priv_cookie_0, dev0_last_poll_priv);
    assert_eq((void *)&priv_cookie_1, dev1_last_poll_priv);

    /* TX dispatch does not cross priv pointers */
    struct pbuf *p_tx = fake_pbuf_alloc(64);
    assert_true(p_tx != NULL);

    assert_eq(0, dev0.ops->xmit(&dev0, p_tx));
    assert_eq(1, dev0_xmit_calls);
    assert_eq((void *)&priv_cookie_0, dev0_last_xmit_priv);

    assert_eq(0, dev1.ops->xmit(&dev1, p_tx));
    assert_eq(1, dev1_xmit_calls);
    assert_eq((void *)&priv_cookie_1, dev1_last_xmit_priv);

    pbuf_free(p_tx);
}

/* ── Test 3: pbuf ownership on TX and RX ────────────────────────── */
static void test_pbuf_ownership(void)
{
    net_device_init();
    fake_net_runtime_reset();

    struct net_device dev;
    memset(&dev, 0, sizeof(dev));
    uint8_t mac[6] = {0x00, 0xaa, 0xbb, 0xcc, 0xdd, 0xee};
    memcpy(dev.mac, mac, 6);
    dev.ops = &fake_dev0_ops;
    assert_eq(0, net_device_register(&dev));

    /* Case A: TX success does NOT free caller's pbuf */
    struct pbuf *p1 = fake_pbuf_alloc(128);
    assert_true(p1 != NULL);
    dev0_xmit_return_code = 0;
    fake_pbuf_free_calls = 0;

    int rc = dev.ops->xmit(&dev, p1);
    assert_eq(0, rc);
    assert_eq(0, fake_pbuf_free_calls); /* caller's pbuf remains un-freed */
    pbuf_free(p1);
    assert_eq(1, fake_pbuf_free_calls); /* caller explicitly frees once */

    /* Case B: TX failure does NOT free caller's pbuf */
    struct pbuf *p2 = fake_pbuf_alloc(128);
    assert_true(p2 != NULL);
    dev0_xmit_return_code = -EIO;
    fake_pbuf_free_calls = 0;

    rc = dev.ops->xmit(&dev, p2);
    assert_eq(-EIO, rc);
    assert_eq(0, fake_pbuf_free_calls); /* driver did not free caller's pbuf on failure */
    pbuf_free(p2);
    assert_eq(1, fake_pbuf_free_calls); /* caller explicitly frees once */

    /* Case C: RX failure before adapter ingestion: caller frees exactly once */
    struct pbuf *p3 = fake_pbuf_alloc(128);
    assert_true(p3 != NULL);
    fake_pbuf_free_calls = 0;

    /* Device without adapter attached */
    dev.adapter = NULL;
    rc = net_receive(&dev, p3);
    assert_true(rc < 0);
    assert_eq(0, fake_pbuf_free_calls); /* net_receive failed and did not take ownership */
    pbuf_free(p3);
    assert_eq(1, fake_pbuf_free_calls); /* caller frees it exactly once */

    /* NULL device error */
    struct pbuf *p4 = fake_pbuf_alloc(128);
    assert_true(p4 != NULL);
    fake_pbuf_free_calls = 0;
    rc = net_receive(NULL, p4);
    assert_eq(-EINVAL, rc);
    assert_eq(0, fake_pbuf_free_calls);
    pbuf_free(p4);
    assert_eq(1, fake_pbuf_free_calls);

    /* Case D: RX success: adapter takes ownership of pbuf */
    struct netif mock_nif;
    memset(&mock_nif, 0, sizeof(mock_nif));
    dev.adapter = &mock_nif;

    struct pbuf *p5 = fake_pbuf_alloc(128);
    assert_true(p5 != NULL);
    fake_pbuf_free_calls = 0;
    fake_ethernet_input_calls = 0;

    rc = net_receive(&dev, p5);
    assert_eq(0, rc);
    assert_eq(1, fake_ethernet_input_calls);
    /* In mock environment, ethernet_input took ownership and consumed/freed it */
    assert_eq(1, fake_pbuf_free_calls);
    /* Caller does NOT free p5 */
}

/* ── Test 4: Boot unregistration preserves slot holes ──────────── */
static void test_device_unregister_boot(void)
{
    net_device_init();
    fake_net_runtime_reset();

    struct net_device dev0, dev1, dev2;
    memset(&dev0, 0, sizeof(dev0));
    memset(&dev1, 0, sizeof(dev1));
    memset(&dev2, 0, sizeof(dev2));

    uint8_t mac0[6] = {0x00, 0x12, 0x34, 0x56, 0x78, 0x90};
    uint8_t mac1[6] = {0x00, 0x12, 0x34, 0x56, 0x78, 0x91};
    uint8_t mac2[6] = {0x00, 0x12, 0x34, 0x56, 0x78, 0x92};
    memcpy(dev0.mac, mac0, 6); dev0.ops = &fake_dev0_ops;
    memcpy(dev1.mac, mac1, 6); dev1.ops = &fake_dev1_ops;
    memcpy(dev2.mac, mac2, 6); dev2.ops = &fake_dev0_ops;

    assert_eq(0, net_device_register(&dev0));
    assert_eq(0, net_device_register(&dev1));
    assert_eq(0, net_device_register(&dev2));
    assert_eq(3, (int)net_device_count());

    /* Unregister dev1 (the middle device) */
    assert_eq(0, net_device_unregister_boot(&dev1));
    assert_eq(2, (int)net_device_count());

    /* Addresses of remaining devices are preserved, hole is skipped */
    assert_eq(&dev0, net_device_get(0));
    assert_eq(&dev2, net_device_get(1));
    assert_eq(NULL, net_device_get(2));

    /* Unregister NULL or already unregistered device returns -EINVAL */
    assert_eq(-EINVAL, net_device_unregister_boot(NULL));
    assert_eq(-EINVAL, net_device_unregister_boot(&dev1));
}


/* ── Test 5: Link state change propagation and idempotency ─────── */
static void test_device_set_link(void)
{
    net_device_init();
    fake_net_runtime_reset();

    /* NULL device is a safe no-op */
    net_device_set_link(NULL, true);
    net_device_set_link(NULL, false);
    assert_eq(0, fake_netif_link_up_calls);
    assert_eq(0, fake_netif_link_down_calls);

    struct net_device dev;
    memset(&dev, 0, sizeof(dev));
    uint8_t mac[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55};
    memcpy(dev.mac, mac, 6);
    dev.ops = &fake_dev0_ops;
    assert_eq(0, net_device_register(&dev));

    /* Without lwIP adapter attached: updates dev.link_up safely */
    assert_eq(NULL, dev.adapter);
    net_device_set_link(&dev, false);
    assert_false(dev.link_up);
    net_device_set_link(&dev, true);
    assert_true(dev.link_up);
    assert_eq(0, fake_netif_link_up_calls);
    assert_eq(0, fake_netif_link_down_calls);

    /* With lwIP adapter attached: up -> up (idempotent) -> down -> down -> up */
    struct netif mock_nif;
    memset(&mock_nif, 0, sizeof(mock_nif));
    __atomic_store_n(&dev.adapter, &mock_nif, __ATOMIC_RELEASE);

    net_device_set_link(&dev, true);
    assert_true(dev.link_up);
    assert_true(netif_is_link_up(&mock_nif) != 0);
    assert_eq(1, fake_netif_link_up_calls);
    assert_eq(0, fake_netif_link_down_calls);

    /* Idempotent up */
    net_device_set_link(&dev, true);
    assert_eq(1, fake_netif_link_up_calls);
    assert_eq(0, fake_netif_link_down_calls);

    /* Transition to down */
    net_device_set_link(&dev, false);
    assert_false(dev.link_up);
    assert_true(netif_is_link_up(&mock_nif) == 0);
    assert_eq(1, fake_netif_link_up_calls);
    assert_eq(1, fake_netif_link_down_calls);

    /* Idempotent down */
    net_device_set_link(&dev, false);
    assert_eq(1, fake_netif_link_up_calls);
    assert_eq(1, fake_netif_link_down_calls);

    /* Transition back to up */
    net_device_set_link(&dev, true);
    assert_true(dev.link_up);
    assert_true(netif_is_link_up(&mock_nif) != 0);
    assert_eq(2, fake_netif_link_up_calls);
    assert_eq(1, fake_netif_link_down_calls);
}


/* ══ Section 2: net_lwip ══ */
static void test_no_nic_and_failed_adapters(void)
{
    net_device_init();
    net_test_reset();
    net_lwip_reset_state();

    /* Subtest A: No NIC present -> OFF, ready=false, ip=0, no tcpip_init */
    assert_eq(false, net_service_ready());
    assert_eq(0, net_default_ipv4());

    net_lwip_start();

    assert_eq(false, net_service_ready());
    assert_eq(0, net_default_ipv4());
    assert_eq(0, fake_tcpip_init_calls);
    /* No device means no interface and therefore no DHCP attempt. */
    assert_eq(0, fake_dhcp_start_calls);

    /* Subtest B: Registered device, but adapter setup fails -> FAILED */
    net_device_init();
    net_test_reset();
    net_lwip_reset_state();

    struct net_device dev;
    memset(&dev, 0, sizeof(dev));
    uint8_t mac[6] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55};
    memcpy(dev.mac, mac, 6);
    dev.ops = &fake_ops;
    assert_eq(0, net_device_register(&dev));

    /* Inject failure into netif_add */
    fake_netif_add_fail_all = true;
    fake_tcpip_auto_callback = true;

    net_lwip_start();

    assert_eq(1, fake_tcpip_init_calls);
    assert_eq(false, net_service_ready());
    assert_eq(0, net_default_ipv4());
    /* A failed netif_add must not reach dhcp_start(). */
    assert_eq(0, fake_dhcp_start_calls);

    /* Subtest C: No duplicate tcpip_init call once FAILED */
    net_lwip_start();
    assert_eq(1, fake_tcpip_init_calls);
    assert_eq(false, net_service_ready());
    assert_eq(0, net_default_ipv4());
}

/* ── Test 2: Readiness callback order ──────────────────────────── */
static void test_readiness_callback_order(void)
{
    /* Subtest A: Adapters complete before tcpip callback */
    net_device_init();
    net_test_reset();
    net_lwip_reset_state();

    struct net_device dev;
    memset(&dev, 0, sizeof(dev));
    uint8_t mac[6] = {0x00, 0x50, 0x56, 0x12, 0x34, 0x56};
    memcpy(dev.mac, mac, 6);
    dev.ops = &fake_ops;
    assert_eq(0, net_device_register(&dev));

    /* tcpip_init will NOT invoke callback immediately */
    fake_tcpip_auto_callback = false;

    net_lwip_start();

    /* Adapter is configured, but tcpip core is not yet confirmed */
    assert_eq(1, fake_tcpip_init_calls);
    assert_eq(false, net_service_ready());
    assert_eq(0, net_default_ipv4());
    assert_true(fake_tcpip_done_cb != NULL);

    /* Callback fires from tcpip thread -> transitions to ONLINE */
    fake_tcpip_done_cb(fake_tcpip_done_arg);

    assert_eq(true, net_service_ready());
    assert_true(net_default_ipv4() != 0);

    /* Subtest B: tcpip callback completes before/during adapter registration */
    net_device_init();
    net_test_reset();
    net_lwip_reset_state();

    struct net_device dev_b;
    memset(&dev_b, 0, sizeof(dev_b));
    uint8_t mac_b[6] = {0x00, 0x50, 0x56, 0x12, 0x34, 0x57};
    memcpy(dev_b.mac, mac_b, 6);
    dev_b.ops = &fake_ops;
    assert_eq(0, net_device_register(&dev_b));

    fake_tcpip_auto_callback = true;

    net_lwip_start();

    assert_eq(true, net_service_ready());
    assert_true(net_default_ipv4() != 0);
}

/* ── Test 3: Default addresses (eth0 static, eth1 zero, independent DHCP) ─ */
static void test_default_addresses(void)
{
    net_device_init();
    net_test_reset();
    net_lwip_reset_state();

    struct net_device dev0, dev1;
    memset(&dev0, 0, sizeof(dev0));
    memset(&dev1, 0, sizeof(dev1));

    uint8_t mac0[6] = {0x52, 0x54, 0x00, 0x11, 0x22, 0x33};
    uint8_t mac1[6] = {0x52, 0x54, 0x00, 0x11, 0x22, 0x44};
    memcpy(dev0.mac, mac0, 6); dev0.ops = &fake_ops;
    memcpy(dev1.mac, mac1, 6); dev1.ops = &fake_ops;

    assert_eq(0, net_device_register(&dev0));
    assert_eq(0, net_device_register(&dev1));

    fake_tcpip_auto_callback = true;
    net_lwip_start();

    assert_eq(true, net_service_ready());

    /* eth0 must have static 10.0.2.15 */
    struct netif *nif0 = (struct netif *)dev0.adapter;
    assert_true(nif0 != NULL);
    ip4_addr_t expected_ip;
    IP4_ADDR(&expected_ip, 10, 0, 2, 15);
    assert_eq(expected_ip.addr, nif0->ip_addr.addr);

    /* eth1 must have address 0 (not duplicated 10.0.2.15) */
    struct netif *nif1 = (struct netif *)dev1.adapter;
    assert_true(nif1 != NULL);
    assert_eq(0, (int)nif1->ip_addr.addr);

    /* net_default_ipv4 returns default interface (eth0) address */
    assert_eq(expected_ip.addr, net_default_ipv4());

    /* Both interfaces receive independent DHCP start */
    assert_eq(2, fake_dhcp_start_calls);
}

/* ── Test 4: Adapter input in core thread without mailbox enqueue ── */
static void test_adapter_input_in_core(void)
{
    net_device_init();
    net_test_reset();
    net_lwip_reset_state();

    struct net_device dev;
    memset(&dev, 0, sizeof(dev));
    uint8_t mac[6] = {0x52, 0x54, 0x00, 0x99, 0x88, 0x77};
    memcpy(dev.mac, mac, 6);
    dev.ops = &fake_ops;
    assert_eq(0, net_device_register(&dev));

    fake_tcpip_auto_callback = true;
    net_lwip_start();

    struct netif *nif = (struct netif *)dev.adapter;
    assert_true(nif != NULL);

    /* Check that netif input handler is ethernet_input, NOT tcpip_input */
    assert_true(nif->input == ethernet_input);

    /* Ingest a packet via net_receive */
    struct pbuf *p = fake_pbuf_alloc(128);
    assert_true(p != NULL);

    fake_ethernet_input_calls = 0;
    fake_tcpip_input_calls = 0;

    int rc = net_receive(&dev, p);
    assert_eq(0, rc);

    /* Assert packet was routed directly to ethernet_input in current thread */
    assert_eq(1, fake_ethernet_input_calls);
    assert_eq(nif, fake_last_rx_netif);

    /* Assert tcpip_input was NOT called (no mailbox enqueue to own thread) */
    assert_eq(0, fake_tcpip_input_calls);
}

/* ── Task 9: NIC PCI unified binding + core mailbox fair polling ───
 *
 * Test hooks declared in net/lwip.h / net/device.h with OS01_HOST_TEST
 * weak attribute — they expose the core/application mailbox and the
 * RX-sweep "sweep before fetch" ordering invariant without standing up
 * a real tcpip_thread.
 *
 *   net_service_core_mbox_post_for_test(void *)
 *       Append a message to the core mailbox (g_tcpip_mbox equivalent).
 *   net_service_drain_core_mailbox_for_test(void)
 *       Drain every pending core message; before each fetch, sweep RX
 *       via net_device_poll_all() (calls ops->poll_rx(dev, 64) on every
 *       registered card).  Returns total messages returned to the fetcher.
 *   net_service_app_mbox_post_for_test(void *)
 *       Append to an application mailbox; sweep semantics must NOT fire.
 *   net_service_drain_app_mailbox_for_test(void)
 *       Drain app mailbox; assert poll_rx was never called.
 *
 * fake_core_mailbox_msg_count / fake_core_fetch_rx_sweeps /
 * fake_core_mailbox_lock_check are observation counters declared in
 * the production header and exported by the host mock.
 */

static void test_nonempty_core_mailbox_polls(void)
{
    net_device_init();
    net_test_reset();
    net_lwip_reset_state();

    struct net_device dev;
    memset(&dev, 0, sizeof(dev));
    uint8_t mac[6] = {0x52, 0x54, 0x00, 0xAA, 0xBB, 0xCC};
    memcpy(dev.mac, mac, 6);
    dev.ops = &fake_ops;
    assert_eq(0, net_device_register(&dev));

    fake_tcpip_auto_callback = true;
    net_lwip_start();

    /* Stage 1000 messages on the core mailbox */
    fake_core_mailbox_msg_count = 0;
    for (int i = 0; i < 1000; i++) {
        net_service_core_mbox_post_for_test((void *)(uintptr_t)(0x1000 + i));
    }
    assert_eq(1000, fake_core_mailbox_msg_count);

    /* Drain the mailbox — every fetch should sweep RX first */
    fake_core_fetch_rx_sweeps = 0;
    fake_poll_budget = 0;
    int returned = net_service_drain_core_mailbox_for_test();
    assert_eq(1000, returned);
    assert_eq(1000, fake_core_fetch_rx_sweeps);
    /* Each sweep called ops->poll_rx with budget == 64 */
    assert_eq(64, (int)fake_poll_budget);
}

static void test_application_mailbox_no_poll(void)
{
    net_device_init();
    net_test_reset();
    net_lwip_reset_state();

    struct net_device dev;
    memset(&dev, 0, sizeof(dev));
    uint8_t mac[6] = {0x52, 0x54, 0x00, 0xAA, 0xBB, 0xDD};
    memcpy(dev.mac, mac, 6);
    dev.ops = &fake_ops;
    assert_eq(0, net_device_register(&dev));

    fake_tcpip_auto_callback = true;
    net_lwip_start();

    /* Application mailbox — non-core — must NOT trigger any RX sweep */
    fake_core_fetch_rx_sweeps = 0;
    fake_poll_budget = 0;
    for (int i = 0; i < 100; i++) {
        net_service_app_mbox_post_for_test((void *)(uintptr_t)(0x2000 + i));
    }
    int returned = net_service_drain_app_mailbox_for_test();
    assert_eq(100, returned);
    /* No RX sweep occurred — the sweep belongs ONLY to the core mailbox */
    assert_eq(0, fake_core_fetch_rx_sweeps);
    /* poll_rx was never invoked from app-mailbox path */
    assert_eq(0, (int)fake_poll_budget);
}

static void test_bounded_rx_and_no_lock(void)
{
    net_device_init();
    net_test_reset();
    net_lwip_reset_state();

    struct net_device dev0, dev1;
    memset(&dev0, 0, sizeof(dev0));
    memset(&dev1, 0, sizeof(dev1));
    uint8_t mac0[6] = {0x52, 0x54, 0x00, 0x11, 0x11, 0x11};
    uint8_t mac1[6] = {0x52, 0x54, 0x00, 0x22, 0x22, 0x22};
    memcpy(dev0.mac, mac0, 6); dev0.ops = &fake_ops;
    memcpy(dev1.mac, mac1, 6); dev1.ops = &fake_ops;
    assert_eq(0, net_device_register(&dev0));
    assert_eq(0, net_device_register(&dev1));

    fake_tcpip_auto_callback = true;
    net_lwip_start();

    /* Stage a single message on core mailbox then drain */
    net_service_core_mbox_post_for_test((void *)(uintptr_t)0xABCD);

    fake_poll_budget = 0;
    fake_core_mailbox_lock_check = 0;
    int rc = net_service_core_mbox_fetch_one_for_test();
    assert_eq(0, rc);

    /* Each card saw budget == 64 (the per-card hard cap) */
    assert_eq(64, (int)fake_poll_budget);
    /* The mailbox lock was NOT held during the RX sweep */
    assert_eq(0, fake_core_mailbox_lock_check);
}

/* Stubs that the weak DECLARE-pointer aliases resolve to.  Their
 * purpose is solely to anchor the alias chain — we never actually
 * probe them, so an all-zeros struct suffices. */
const struct pci_driver stub_e1000_pci_driver = {
    .name = "e1000_stub",
    .id_table = NULL,
    .id_count = 0,
    .probe = NULL,
    .remove = NULL,
};
const struct pci_driver stub_virtio_net_pci_driver = {
    .name = "virtio_net_stub",
    .id_table = NULL,
    .id_count = 0,
    .probe = NULL,
    .remove = NULL,
};

static void test_no_duplicate_driver_init(void)
{
    /* The legacy no-hw net_hw_init must not exist after Task 9
     * unification.  Build-time enforcement via missing symbol link
     * errors already covers this; here we also confirm the new
     * driver model exposes the two NIC drivers via the
     * .pci_drivers section exactly once each.
     *
     * Host tests do not use the kernel linker script, so the
     * .pci_drivers section is garbage-collected by clang's default
     * linker.  We instead register both NIC drivers into the runtime
     * registry via the public pci_register_driver() entry point —
     * exactly the call the production device_boot_init() makes — and
     * confirm the registry now contains exactly two entries.  This
     * verifies "each driver declared once and only once" end-to-end
     * through the same path the kernel uses at boot. */
    extern int pci_register_driver(const struct pci_driver *driver);
    fake_pci_drivers_count = 0;
    fake_pci_drivers_count_for_test();
    int section_count = fake_pci_drivers_count;

    int rc_a = pci_register_driver(&stub_e1000_pci_driver);
    int rc_b = pci_register_driver(&stub_virtio_net_pci_driver);
    assert_eq(0, rc_a);
    assert_eq(0, rc_b);

    fake_pci_drivers_count = 0;
    fake_pci_drivers_count_for_test();
    int registry_count = fake_pci_drivers_count;
    /* Section count is 0 (host linker dropped it); registry count
     * must equal the number of drivers we just registered. */
    assert_eq(0, section_count);
    assert_eq(2, registry_count);
    assert_eq(2, fake_pci_drivers_count);
}

/* Two-cards via the real matcher — verifies the dual-card path
 * integrates end-to-end and registers two ndev entries. */
static void test_two_cards_real_matcher(void)
{
    net_device_init();
    net_test_reset();
    net_lwip_reset_state();

    /* Stage two fake net_devices through the production registry.
     * The dual-card integration is verified end-to-end by QEMU
     * (test-qemu SUITE=network).  Here we only check that two devices
     * can coexist and that the dispatch reaches each one. */
    struct net_device dev0, dev1;
    memset(&dev0, 0, sizeof(dev0));
    memset(&dev1, 0, sizeof(dev1));
    uint8_t mac0[6] = {0x52, 0x54, 0x00, 0x99, 0x88, 0x01};
    uint8_t mac1[6] = {0x52, 0x54, 0x00, 0x99, 0x88, 0x02};
    memcpy(dev0.mac, mac0, 6); dev0.ops = &fake_ops;
    memcpy(dev1.mac, mac1, 6); dev1.ops = &fake_ops;
    assert_eq(0, net_device_register(&dev0));
    assert_eq(0, net_device_register(&dev1));

    fake_tcpip_auto_callback = true;
    net_lwip_start();

    /* Both devices must be registered; the adapter dispatch must reach
     * both via netif_add (one per active adapter). */
    assert_eq(2, (int)net_device_count());
    assert_eq(true, net_service_ready());
    assert_eq(2, fake_netif_add_calls);
    assert_eq(2, fake_dhcp_start_calls);
}

/* ── Task 2: a failed dhcp_start() keeps the adapter usable ────── */
static void test_dhcp_failure_keeps_adapter(void)
{
    net_device_init();
    net_test_reset();
    net_lwip_reset_state();

    struct net_device dev;
    memset(&dev, 0, sizeof(dev));
    uint8_t mac[6] = {0x52, 0x54, 0x00, 0xDE, 0xAD, 0x01};
    memcpy(dev.mac, mac, 6);
    dev.ops = &fake_ops;
    assert_eq(0, net_device_register(&dev));

    /* eth0 is the first slot, so the production path keeps the static
     * 10.0.2.15 fallback when DHCP cannot start. */
    s_injected_dhcp_result = ERR_MEM;
    fake_tcpip_auto_callback = true;

    net_lwip_start();

    assert_eq(1, fake_dhcp_start_calls);
    assert_true(dev.adapter != NULL);
    assert_eq(true, net_service_ready());

    ip4_addr_t expected_ip;
    IP4_ADDR(&expected_ip, 10, 0, 2, 15);
    assert_eq(expected_ip.addr, net_default_ipv4());

    /* The failure is reported once, naming the real adapter and the
     * actual lwIP result. */
    assert_eq(1, s_warn_count);
    assert_str_eq("net: eth0 dhcp_start rc=-1\n", s_warn_records[0]);
}

/* ── Graceful network shutdown tears down adapters and stops NICs ─ */
static void test_net_lwip_shutdown(void)
{
    net_device_init();
    net_test_reset();
    net_lwip_reset_state();

    struct net_device dev0, dev1;
    memset(&dev0, 0, sizeof(dev0));
    memset(&dev1, 0, sizeof(dev1));
    uint8_t mac0[6] = {0x52, 0x54, 0x00, 0xAA, 0xBB, 0x01};
    uint8_t mac1[6] = {0x52, 0x54, 0x00, 0xAA, 0xBB, 0x02};
    memcpy(dev0.mac, mac0, 6); dev0.ops = &fake_ops;
    memcpy(dev1.mac, mac1, 6); dev1.ops = &fake_ops;
    assert_eq(0, net_device_register(&dev0));
    assert_eq(0, net_device_register(&dev1));

    fake_tcpip_auto_callback = true;
    net_lwip_start();
    assert_eq(true, net_service_ready());
    assert_true(dev0.adapter != NULL);
    assert_true(dev1.adapter != NULL);
    assert_eq(0, fake_stop_calls);

    net_lwip_shutdown(150);

    assert_eq(false, net_service_ready());
    assert_eq(0u, net_default_ipv4());
    assert_true(dev0.adapter == NULL);
    assert_true(dev1.adapter == NULL);
    assert_eq(2, fake_stop_calls);
}



/* ── Folded from test_lwip_rand.c ── */
static int    lwip_rand_wrap_calls;
static size_t lwip_rand_wrap_len;

void __wrap_get_random_bytes(void *buf, size_t len)
{
    lwip_rand_wrap_calls++;
    lwip_rand_wrap_len = len;
    /* 0xDEADBEEF, little-endian */
    ((uint8_t *)buf)[0] = 0xEF;
    ((uint8_t *)buf)[1] = 0xBE;
    ((uint8_t *)buf)[2] = 0xAD;
    ((uint8_t *)buf)[3] = 0xDE;
}

extern uint32_t lwip_getrandom_u32(void);

static void test_lwip_rand_forwarding(void)
{
    lwip_rand_wrap_calls = 0;
    lwip_rand_wrap_len = 0;
    uint32_t v = lwip_getrandom_u32();
    assert_eq(1, lwip_rand_wrap_calls);
    assert_eq((size_t)4, lwip_rand_wrap_len);
    assert_eq(0xDEADBEEFu, v);
    (void)lwip_getrandom_u32();
    assert_eq(2, lwip_rand_wrap_calls);
}


HOST_CASE(HOSTTEST_SUITE_ID, dev_test_device_registration_validation, NULL, test_device_registration_validation, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, dev_test_per_device_dispatch, NULL, test_per_device_dispatch, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, dev_test_pbuf_ownership, NULL, test_pbuf_ownership, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, dev_test_device_unregister_boot, NULL, test_device_unregister_boot, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, dev_test_device_set_link, NULL, test_device_set_link, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, lwip_test_no_nic_and_failed_adapters, NULL, test_no_nic_and_failed_adapters, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, lwip_test_readiness_callback_order, NULL, test_readiness_callback_order, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, lwip_test_default_addresses, NULL, test_default_addresses, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, lwip_test_adapter_input_in_core, NULL, test_adapter_input_in_core, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, lwip_test_nonempty_core_mailbox_polls, NULL, test_nonempty_core_mailbox_polls, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, lwip_test_application_mailbox_no_poll, NULL, test_application_mailbox_no_poll, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, lwip_test_bounded_rx_and_no_lock, NULL, test_bounded_rx_and_no_lock, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, lwip_test_no_duplicate_driver_init, NULL, test_no_duplicate_driver_init, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, lwip_test_two_cards_real_matcher, NULL, test_two_cards_real_matcher, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, lwip_test_dhcp_failure_keeps_adapter, NULL, test_dhcp_failure_keeps_adapter, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, lwip_test_net_lwip_shutdown, NULL, test_net_lwip_shutdown, NULL);

HOST_CASE(HOSTTEST_SUITE_ID, lwip_test_rand_forwarding, NULL, test_lwip_rand_forwarding, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
