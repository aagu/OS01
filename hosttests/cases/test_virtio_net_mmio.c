/* @os01-test
 * id: test_virtio_net_mmio
 * layer: host
 * subsystem: net
 * timing: strict
 * tier: pr
 * link: virtio-net-mmio
 * scenarios: [net.virtio.mmio_core]
 */
/* hosttests/cases/test_virtio_net_mmio.c — the production virtio-net MMIO
 * adapter driven through the shared protocol core.
 *
 * The fixture simulates the MMIO hardware helpers (register, status,
 * feature, ring and interrupt mechanics) and the arch facade, records the
 * per-slot operation order, and drives the adapter through the public init
 * entry and the registered net_device operations.  Every independent
 * scenario runs in a forked child so the adapter's static instance table
 * starts empty; a re-scan inside one scenario stays in that child.
 */
#include "test_framework.h"
#include <driver/virtio_mmio.h>
#include <driver/virtio_net_mmio.h>
#include <driver/virtio_net_core.h>
#include <arch/virtio_mmio.h>
#include <net/device.h>
#include <bus/virtio/vring.h>
#include <errno.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#define TEST_CASE(name) printf("\n  [TEST] %s\n", name)

/* ── Slab and mailbox stubs ─────────────────────────────────────────── */
void *kmalloc(size_t sz) { return malloc(sz); }
void kfree(void *ptr) { free(ptr); }

uint32_t fake_sys_mbox_wake_count = 0;
void sys_mbox_wake(void) { fake_sys_mbox_wake_count++; }

/* ── Net runtime globals the linked production objects reference ───── */
int fake_pbuf_free_calls = 0;
bool s_inject_pbuf_take_fail = false;
bool s_inject_net_register_fail = false;
uint32_t fake_alloc_4k_count = 0;
uint32_t fake_free_4k_count = 0;

int fake_ethernet_input_calls = 0;
static struct netif s_fake_netif;

/* Stack hand-off hook: a scenario runs a callback while a frame is being
 * delivered, which is how an in-flight operation is produced. */
static void (*s_rx_hook)(void) = NULL;

err_t ethernet_input(struct pbuf *p, struct netif *netif)
{
    (void)netif;
    fake_ethernet_input_calls++;
    if (p)
        pbuf_free(p);
    if (s_rx_hook)
        s_rx_hook();
    return ERR_OK;
}

err_t etharp_output(struct netif *netif, struct pbuf *q, const ip4_addr_t *ipaddr)
{
    (void)netif; (void)q; (void)ipaddr;
    return ERR_OK;
}

err_t tcpip_input(struct pbuf *p, struct netif *inp)
{
    (void)p; (void)inp;
    return ERR_OK;
}

/* ── Fake physical address pool (this translation unit only) ───────── */
uint8_t *s_fake_pa_map = NULL;
uint64_t s_fake_pa_next = VIRTIO_FAKE_PA_BASE;
bool    s_fake_pa_ready = false;

void virtio_fake_pa_init(void)
{
    if (s_fake_pa_ready)
        return;
    void *p = mmap(NULL, (size_t)VIRTIO_FAKE_PA_SPAN,
                   PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    s_fake_pa_map = (p == MAP_FAILED) ? NULL : (uint8_t *)p;
    s_fake_pa_next = VIRTIO_FAKE_PA_BASE;
    s_fake_pa_ready = true;
}

#define MAX_MOCK_4K 4096
static uint64_t s_mock_4k_pa[MAX_MOCK_4K];
static bool     s_mock_4k_in_use[MAX_MOCK_4K];

uint64_t alloc_4k_page(void)
{
    virtio_fake_pa_init();
    if (!s_fake_pa_map)
        return 0;
    for (uint32_t i = 0; i < MAX_MOCK_4K; i++) {
        if (s_mock_4k_in_use[i])
            continue;
        uint64_t pa = (s_fake_pa_next + 4095ULL) & ~4095ULL;
        if (pa + 4096ULL > VIRTIO_FAKE_PA_BASE + VIRTIO_FAKE_PA_SPAN)
            return 0;
        s_fake_pa_next = pa + 4096ULL;
        s_mock_4k_in_use[i] = true;
        s_mock_4k_pa[i] = pa;
        void *va = virtio_fake_phy_to_virt(pa);
        if (va)
            memset(va, 0, 4096);
        fake_alloc_4k_count++;
        return pa;
    }
    return 0;
}

void free_4k_page(uint64_t phys)
{
    for (uint32_t i = 0; i < MAX_MOCK_4K; i++) {
        if (s_mock_4k_in_use[i] && s_mock_4k_pa[i] == phys) {
            s_mock_4k_in_use[i] = false;
            s_mock_4k_pa[i] = 0;
            fake_free_4k_count++;
            return;
        }
    }
}

/* ── Boot CPU model ─────────────────────────────────────────────────── */
static struct mmio_fake_percpu s_bsp = { .cpu_id = 0 };
static struct mmio_fake_percpu s_ap  = { .cpu_id = 1 };
struct mmio_fake_percpu *mmio_fake_this_cpu = &s_bsp;

/* ── Simulated MMIO hardware ────────────────────────────────────────── */
enum {
    EV_RESET = 1,
    EV_FEATURES,
    EV_CONFIG_GEN,
    EV_RING_ALLOC,
    EV_QUEUE_READY,
    EV_IRQ_REQUEST,
    EV_DRIVER_OK,
    EV_NOTIFY,
    EV_IRQ_RELEASE,
};

#define MAX_EVENTS 128
#define MAX_SLOTS  8

struct mock_slot {
    uint64_t base;
    uint32_t irq, trigger;
    bool     dma_coherent, qemu_virt;
    uint32_t magic, version, device_id;
    uint32_t feat_lo, feat_hi;
    uint32_t queue_num_max[2];
    uint32_t queue_ready[2];
    uint32_t queue_sel;
    uint32_t feat_sel;           /* DEVICE_FEATURES_SEL / DRIVER_FEATURES_SEL */
    uint32_t status;
    bool     reset_stuck;        /* status never settles back to zero */
    bool     refuse_features_ok; /* FEATURES_OK is not reported back */
    uint32_t cfg_gen;
    uint32_t cfg_bumps_left;     /* ConfigGeneration changes still to inject */
    uint32_t isr;                /* raw interrupt status */
    uint32_t last_ack;
    uint32_t last_ack_writes;
    uint8_t  mac[6];
    uint16_t link_status;
    /* observation */
    int      ev[MAX_EVENTS];
    int      ev_n;
    uint32_t accesses;
    uint32_t status_writes;
    uint32_t notify[2];
    uint32_t ring_allocs;
    uint32_t ring_frees;
    /* interrupt ownership through the arch facade */
    arch_virtio_mmio_irq_fn irq_fn;
    uint64_t irq_param;
    bool     irq_requested;
    int      irq_request_rc;
    int      irq_release_rc;
};

static struct mock_slot s_slots[MAX_SLOTS];
static uint32_t s_slot_count;
static int      s_map_early_rc;

/* A ring allocation carries no device pointer, so the slot that asked for
 * it is remembered: queue_limit() names the pending owner and the ring
 * pointer stays mapped to it until ring_free(). */
#define MAX_RING_OWNERS 16
static struct mock_slot *s_pending_ring_owner;
static struct {
    struct virtio_mmio_ring *ring;
    struct mock_slot        *slot;
} s_ring_owners[MAX_RING_OWNERS];
static uint32_t s_ring_owner_n;

static struct mock_slot *slot_by_base(uint64_t base)
{
    for (uint32_t i = 0; i < s_slot_count; i++)
        if (s_slots[i].base == base)
            return &s_slots[i];
    return NULL;
}

static struct mock_slot *slot_by_dev(const struct virtio_mmio_dev *d)
{
    return d ? slot_by_base(d->base) : NULL;
}

static void record(struct mock_slot *s, int ev)
{
    if (s && s->ev_n < MAX_EVENTS)
        s->ev[s->ev_n++] = ev;
}

static int ev_index(const struct mock_slot *s, int ev)
{
    for (int i = 0; i < s->ev_n; i++)
        if (s->ev[i] == ev)
            return i;
    return -1;
}

static int ev_count(const struct mock_slot *s, int ev)
{
    int n = 0;
    for (int i = 0; i < s->ev_n; i++)
        if (s->ev[i] == ev)
            n++;
    return n;
}

static uint32_t reg_read(const struct mock_slot *s, uint32_t off)
{
    switch (off) {
    case VMMIO_MAGIC:             return s->magic;
    case VMMIO_VERSION:           return s->version;
    case VMMIO_DEVICE_ID:         return s->device_id;
    case VMMIO_VENDOR_ID:         return 0x554d4551u;
    case VMMIO_DEVICE_FEATURES:   return (s->feat_sel == 0u) ? s->feat_lo
                                                              : s->feat_hi;
    case VMMIO_QUEUE_NUM_MAX:     return (s->queue_sel < 2u)
                                          ? s->queue_num_max[s->queue_sel] : 0u;
    case VMMIO_QUEUE_READY:       return (s->queue_sel < 2u)
                                          ? s->queue_ready[s->queue_sel] : 0u;
    case VMMIO_INTERRUPT_STATUS:  return s->isr;
    case VMMIO_CONFIG_GENERATION: return s->cfg_gen;
    case VMMIO_STATUS:            return s->status;
    default:                      return 0u;
    }
}

uint32_t virtio_mmio_read32(const struct virtio_mmio_dev *d, uint32_t off)
{
    struct mock_slot *s = slot_by_dev(d);
    if (!s)
        return 0u;
    s->accesses++;
    if (off == VMMIO_STATUS && s->reset_stuck)
        return VIRTIO_S_DEVICE_NEEDS_RESET;   /* never settles to zero */
    if (off == VMMIO_STATUS && s->refuse_features_ok)
        return s->status & ~VIRTIO_S_FEATURES_OK;
    return reg_read(s, off);
}

void virtio_mmio_write32(struct virtio_mmio_dev *d, uint32_t off, uint32_t v)
{
    struct mock_slot *s = slot_by_dev(d);
    if (!s)
        return;
    s->accesses++;
    switch (off) {
    case VMMIO_STATUS:
        s->status_writes++;
        s->status = v;
        break;
    case VMMIO_QUEUE_SEL:
        s->queue_sel = v;
        break;
    case VMMIO_DEVICE_FEATURES_SEL:
    case VMMIO_DRIVER_FEATURES_SEL:
        s->feat_sel = v;
        break;
    case VMMIO_QUEUE_READY:
        if (v != 0u && s->queue_sel < 2u) {
            s->queue_ready[s->queue_sel] = 1u;
            record(s, EV_QUEUE_READY);
        }
        break;
    case VMMIO_QUEUE_NOTIFY:
        if (v < 2u)
            s->notify[v]++;
        record(s, EV_NOTIFY);
        break;
    case VMMIO_INTERRUPT_ACK:
        s->last_ack = v;
        s->last_ack_writes++;
        break;
    default:
        break;
    }
}

uint8_t virtio_mmio_read8(const struct virtio_mmio_dev *d, uint32_t off)
{
    struct mock_slot *s = slot_by_dev(d);
    if (!s)
        return 0u;
    s->accesses++;
    if (off >= VMMIO_CONFIG && off < VMMIO_CONFIG + 6u)
        return s->mac[off - VMMIO_CONFIG];
    if (off == VMMIO_CONFIG + 6u)
        return (uint8_t)(s->link_status & 0xffu);
    if (off == VMMIO_CONFIG + 7u)
        return (uint8_t)((s->link_status >> 8) & 0xffu);
    return 0u;
}

uint16_t virtio_mmio_read16(const struct virtio_mmio_dev *d, uint32_t off)
{
    struct mock_slot *s = slot_by_dev(d);
    if (!s)
        return 0u;
    s->accesses++;
    if (off == VMMIO_CONFIG + 6u)
        return s->link_status;
    return 0u;
}

int32_t virtio_mmio_config_generation(const struct virtio_mmio_dev *d)
{
    struct mock_slot *s = slot_by_dev(d);
    if (!s)
        return 0;
    s->accesses++;
    record(s, EV_CONFIG_GEN);
    int32_t v = (int32_t)s->cfg_gen;
    if (s->cfg_bumps_left > 0u) {
        s->cfg_gen++;
        s->cfg_bumps_left--;
    }
    return v;
}

void virtio_mmio_write_status(struct virtio_mmio_dev *d, uint32_t status)
{
    virtio_mmio_write32(d, VMMIO_STATUS, status);
}

uint32_t virtio_mmio_read_status(const struct virtio_mmio_dev *d)
{
    return virtio_mmio_read32(d, VMMIO_STATUS);
}

bool virtio_mmio_probe(struct virtio_mmio_dev *d, uint64_t base,
                       uint32_t want_device_id)
{
    if (!d)
        return false;
    memset(d, 0, sizeof(*d));
    struct mock_slot *s = slot_by_base(base);
    if (!s)
        return false;
    s->accesses++;
    d->base = base;
    d->version = s->version;
    d->device_id = s->device_id;
    return s->magic == VIRTIO_MMIO_MAGIC_VALUE && s->device_id == want_device_id;
}

int virtio_mmio_reset(struct virtio_mmio_dev *d, uint32_t spin_limit)
{
    struct mock_slot *s = slot_by_dev(d);
    if (!s)
        return -EINVAL;
    record(s, EV_RESET);
    virtio_mmio_write_status(d, 0);
    for (uint32_t i = 0; i < spin_limit; i++) {
        if (virtio_mmio_read_status(d) == 0u)
            return 0;
    }
    return -ETIMEDOUT;
}

static int status_expect(struct virtio_mmio_dev *d, uint32_t bits)
{
    virtio_mmio_write_status(d, bits);
    uint32_t st = virtio_mmio_read_status(d);
    if ((st & bits) != bits)
        return -EIO;
    if (st & (VIRTIO_S_DEVICE_NEEDS_RESET | VIRTIO_S_FAILED))
        return -EIO;
    return 0;
}

int virtio_mmio_reset_and_ack(struct virtio_mmio_dev *d, uint32_t spin_limit)
{
    int rc = virtio_mmio_reset(d, spin_limit);
    if (rc)
        return rc;
    rc = status_expect(d, VIRTIO_S_ACKNOWLEDGE);
    if (rc)
        return rc;
    return status_expect(d, VIRTIO_S_ACKNOWLEDGE | VIRTIO_S_DRIVER);
}

int virtio_mmio_negotiate(struct virtio_mmio_dev *d, uint32_t want_lo,
                          uint32_t want_hi, uint32_t *got_lo, uint32_t *got_hi)
{
    struct mock_slot *s = slot_by_dev(d);
    if (!s)
        return -EINVAL;
    if (s->version != 2u)
        return -ENOTSUP;
    record(s, EV_FEATURES);
    virtio_mmio_write32(d, VMMIO_DEVICE_FEATURES_SEL, 0);
    uint32_t lo = virtio_mmio_read32(d, VMMIO_DEVICE_FEATURES);
    virtio_mmio_write32(d, VMMIO_DEVICE_FEATURES_SEL, 1);
    uint32_t hi = virtio_mmio_read32(d, VMMIO_DEVICE_FEATURES);
    if (got_lo) *got_lo = lo;
    if (got_hi) *got_hi = hi;
    if (!(hi & VMMIO_F_VERSION_1_WORD))
        return -ENOTSUP;

    virtio_mmio_write32(d, VMMIO_DRIVER_FEATURES_SEL, 0);
    virtio_mmio_write32(d, VMMIO_DRIVER_FEATURES, want_lo & lo);
    virtio_mmio_write32(d, VMMIO_DRIVER_FEATURES_SEL, 1);
    virtio_mmio_write32(d, VMMIO_DRIVER_FEATURES, want_hi & hi);

    virtio_mmio_write_status(d, virtio_mmio_read_status(d) | VIRTIO_S_FEATURES_OK);
    if (!(virtio_mmio_read_status(d) & VIRTIO_S_FEATURES_OK))
        return -EPROTO;
    return 0;
}

void virtio_mmio_set_driver_ok(struct virtio_mmio_dev *d)
{
    struct mock_slot *s = slot_by_dev(d);
    record(s, EV_DRIVER_OK);
    virtio_mmio_write_status(d, virtio_mmio_read_status(d) | VIRTIO_S_DRIVER_OK);
}

int virtio_mmio_queue_limit(struct virtio_mmio_dev *d, uint16_t qidx,
                            uint32_t *out)
{
    struct mock_slot *s = slot_by_dev(d);
    if (!s || !out)
        return -EINVAL;
    s_pending_ring_owner = s;
    virtio_mmio_write32(d, VMMIO_QUEUE_SEL, qidx);
    uint32_t v = virtio_mmio_read32(d, VMMIO_QUEUE_NUM_MAX);
    if (v == 0u || v == UINT32_MAX)
        return -ENODEV;
    *out = v;
    return 0;
}

int virtio_mmio_ring_alloc(struct virtio_mmio_ring *r, uint16_t size, bool legacy)
{
    (void)legacy;
    if (!r || size == 0u)
        return -EINVAL;
    memset(r, 0, sizeof(*r));

    uint64_t pa[3] = { 0, 0, 0 };
    void *va[3] = { NULL, NULL, NULL };
    for (uint32_t i = 0; i < 3u; i++) {
        pa[i] = alloc_4k_page();
        if (!pa[i])
            goto fail;
        va[i] = virtio_fake_phy_to_virt(pa[i]);
        if (!va[i])
            goto fail;
        memset(va[i], 0, PAGE_4K_SIZE);
    }
    r->size = size;
    r->desc = va[0];  r->desc_pa = pa[0];
    r->avail = va[1]; r->avail_pa = pa[1];
    r->used = va[2];  r->used_pa = pa[2];
    if (s_pending_ring_owner)
        s_pending_ring_owner->ring_allocs++;
    if (s_ring_owner_n < MAX_RING_OWNERS) {
        s_ring_owners[s_ring_owner_n].ring = r;
        s_ring_owners[s_ring_owner_n].slot = s_pending_ring_owner;
        s_ring_owner_n++;
    }
    return 0;

fail:
    for (uint32_t i = 0; i < 3u; i++)
        if (pa[i])
            free_4k_page(pa[i]);
    memset(r, 0, sizeof(*r));
    return -ENOMEM;
}

void virtio_mmio_ring_free(struct virtio_mmio_ring *r)
{
    if (!r)
        return;
    if (r->desc_pa)  free_4k_page(r->desc_pa);
    if (r->avail_pa) free_4k_page(r->avail_pa);
    if (r->used_pa)  free_4k_page(r->used_pa);
    for (uint32_t i = 0; i < s_ring_owner_n; i++) {
        if (s_ring_owners[i].ring != r)
            continue;
        if (s_ring_owners[i].slot)
            s_ring_owners[i].slot->ring_frees++;
        s_ring_owners[i] = s_ring_owners[--s_ring_owner_n];
        break;
    }
    memset(r, 0, sizeof(*r));
}

int virtio_mmio_queue_program(struct virtio_mmio_dev *d, uint16_t qidx,
                              struct virtio_mmio_ring *r)
{
    struct mock_slot *s = slot_by_dev(d);
    if (!s || !r || r->size == 0u)
        return -EINVAL;
    virtio_mmio_write32(d, VMMIO_QUEUE_SEL, qidx);
    if (virtio_mmio_read32(d, VMMIO_QUEUE_READY) != 0u)
        return -EBUSY;
    virtio_mmio_write32(d, VMMIO_QUEUE_NUM, r->size);
    virtio_mmio_write32(d, VMMIO_QUEUE_DESC_LOW,  (uint32_t)(r->desc_pa & 0xffffffffu));
    virtio_mmio_write32(d, VMMIO_QUEUE_DESC_HIGH, (uint32_t)(r->desc_pa >> 32));
    virtio_mmio_write32(d, VMMIO_QUEUE_AVAIL_LOW, (uint32_t)(r->avail_pa & 0xffffffffu));
    virtio_mmio_write32(d, VMMIO_QUEUE_AVAIL_HIGH,(uint32_t)(r->avail_pa >> 32));
    virtio_mmio_write32(d, VMMIO_QUEUE_USED_LOW,  (uint32_t)(r->used_pa & 0xffffffffu));
    virtio_mmio_write32(d, VMMIO_QUEUE_USED_HIGH, (uint32_t)(r->used_pa >> 32));
    virtio_mmio_write32(d, VMMIO_QUEUE_READY, 1u);
    return 0;
}

void virtio_mmio_queue_notify(struct virtio_mmio_dev *d, uint16_t qidx)
{
    virtio_mmio_write32(d, VMMIO_QUEUE_NOTIFY, qidx);
}

uint32_t virtio_mmio_irq_status(struct virtio_mmio_dev *d)
{
    return virtio_mmio_read32(d, VMMIO_INTERRUPT_STATUS);
}

void virtio_mmio_irq_ack(struct virtio_mmio_dev *d, uint32_t status)
{
    status &= VMMIO_ISR_KNOWN_MASK;
    if (status)
        virtio_mmio_write32(d, VMMIO_INTERRUPT_ACK, status);
}

/* ── Arch facade ────────────────────────────────────────────────────── */
uint32_t arch_virtio_mmio_slot_count(void) { return s_slot_count; }

int arch_virtio_mmio_map_early(void) { return s_map_early_rc; }

int arch_virtio_mmio_slot_get(uint32_t index, struct arch_virtio_mmio_slot *out)
{
    if (!out || index >= s_slot_count)
        return -ENOENT;
    memset(out, 0, sizeof(*out));
    out->base = s_slots[index].base;
    out->irq = s_slots[index].irq;
    out->trigger = s_slots[index].trigger;
    out->dma_coherent = s_slots[index].dma_coherent;
    out->qemu_virt = s_slots[index].qemu_virt;
    return 0;
}

int arch_virtio_mmio_irq_request(const struct arch_virtio_mmio_slot *slot,
                                 arch_virtio_mmio_irq_fn fn, uint64_t param)
{
    struct mock_slot *s = slot ? slot_by_base(slot->base) : NULL;
    if (!s)
        return -EINVAL;
    record(s, EV_IRQ_REQUEST);
    if (s->irq_request_rc != 0)
        return s->irq_request_rc;
    s->irq_fn = fn;
    s->irq_param = param;
    s->irq_requested = true;
    return 0;
}

int arch_virtio_mmio_irq_release(uint32_t intid)
{
    struct mock_slot *s = NULL;
    for (uint32_t i = 0; i < s_slot_count; i++)
        if (s_slots[i].irq == intid)
            s = &s_slots[i];
    if (!s)
        return -EINVAL;
    record(s, EV_IRQ_RELEASE);
    if (s->irq_release_rc != 0)
        return s->irq_release_rc;
    s->irq_requested = false;
    s->irq_fn = NULL;
    return 0;
}

static void fire_irq(struct mock_slot *s)
{
    if (s && s->irq_fn)
        s->irq_fn(s->irq_param);
}

/* ── Fixture helpers ────────────────────────────────────────────────── */
static void env_reset(void)
{
    memset(s_slots, 0, sizeof(s_slots));
    s_slot_count = 0;
    s_map_early_rc = 0;
    s_pending_ring_owner = NULL;
    s_ring_owner_n = 0;
    fake_alloc_4k_count = 0;
    fake_free_4k_count = 0;
    fake_pbuf_free_calls = 0;
    fake_sys_mbox_wake_count = 0;
    fake_ethernet_input_calls = 0;
    s_inject_pbuf_take_fail = false;
    s_inject_net_register_fail = false;
    s_rx_hook = NULL;
    mmio_fake_this_cpu = &s_bsp;
    memset(&s_fake_netif, 0, sizeof(s_fake_netif));
    memset(s_mock_4k_in_use, 0, sizeof(s_mock_4k_in_use));
    virtio_fake_pa_init();
    s_fake_pa_next = VIRTIO_FAKE_PA_BASE;
}

static struct mock_slot *add_slot(uint64_t base)
{
    struct mock_slot *s = &s_slots[s_slot_count++];
    memset(s, 0, sizeof(*s));
    s->base = base;
    s->irq = 0x20u + (uint32_t)s_slot_count;
    s->trigger = ARCH_VIRTIO_MMIO_TRIGGER_LEVEL;
    s->dma_coherent = true;
    s->qemu_virt = true;
    s->magic = VIRTIO_MMIO_MAGIC_VALUE;
    s->version = 2u;
    s->device_id = VIRTIO_NET_MMIO_DEVICE_ID;
    s->feat_lo = VIRTIO_NET_MMIO_F_MAC;
    s->feat_hi = VMMIO_F_VERSION_1_WORD;
    s->queue_num_max[0] = 64u;
    s->queue_num_max[1] = 64u;
    s->link_status = VIRTIO_NET_MMIO_LINK_UP;
    for (uint32_t i = 0; i < 6u; i++)
        s->mac[i] = (uint8_t)(0x02u + i);
    return s;
}

static struct virtio_net_core *core_of(struct net_device *ndev)
{
    return ndev ? (struct virtio_net_core *)ndev->priv : NULL;
}

/* Device side: complete one RX descriptor. */
static void rx_complete(struct virtio_net_core *core, uint16_t id, uint32_t len)
{
    volatile struct vring_used *used = core->rx.used;
    uint16_t idx = used->idx;
    used->elem[idx % core->rx.size].id = id;
    used->elem[idx % core->rx.size].len = len;
    used->idx = (uint16_t)(idx + 1u);
}

/* Write the 12-byte header plus `payload` bytes into an RX buffer. */
static void rx_frame(struct virtio_net_core *core, uint16_t id,
                     uint16_t num_buffers, uint32_t payload, uint8_t fill)
{
    uint8_t *buf = core->rx_buf_va[id];
    memset(buf, 0, VIRTIO_NET_CORE_RX_BUF_SIZE);
    uint16_t nb = num_buffers;
    memcpy(buf + 10, &nb, sizeof(nb));
    memset(buf + VIRTIO_NET_MMIO_HDR_SIZE, fill, payload);
}

static void tx_complete(struct virtio_net_core *core, uint16_t id)
{
    volatile struct vring_used *used = core->tx.used;
    uint16_t idx = used->idx;
    used->elem[idx % core->tx.size].id = id;
    used->elem[idx % core->tx.size].len = 0;
    used->idx = (uint16_t)(idx + 1u);
}

static struct pbuf *make_pbuf(uint16_t len)
{
    struct pbuf *p = fake_pbuf_alloc(len);
    if (p)
        memset(p->payload, 0xAB, len);
    return p;
}

static void run_isolated(void (*fn)(void))
{
    fflush(stdout);
    /* The child inherits the parent's counters, so only the failures it
     * adds itself decide its exit status. */
    int before = __test_stats.failed;
    pid_t pid = fork();
    assert_true(pid >= 0);
    if (pid == 0) {
        fn();
        fflush(stdout);
        _exit((__test_stats.failed - before) > 0 ? 1 : 0);
    }
    int status = 0;
    assert_eq((long)pid, (long)waitpid(pid, &status, 0));
    assert_true(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

/* ── Scenario: slot contract ───────────────────────────────────────── */
static void sc_slot_contract(void)
{
    env_reset();

    struct mock_slot *not_net = add_slot(0x0a000000ULL);
    not_net->device_id = 2u;                       /* a block device */
    struct mock_slot *v1 = add_slot(0x0a000200ULL);
    v1->version = 1u;
    struct mock_slot *incoherent = add_slot(0x0a000400ULL);
    incoherent->dma_coherent = false;
    struct mock_slot *not_qemu = add_slot(0x0a000600ULL);
    not_qemu->qemu_virt = false;
    struct mock_slot *no_mac = add_slot(0x0a000800ULL);
    no_mac->feat_lo = 0u;
    struct mock_slot *no_v1 = add_slot(0x0a000a00ULL);
    no_v1->feat_hi = 0u;

    virtio_net_mmio_init();

    /* Every rejected slot stays silent: no status write on a slot that
     * was never accepted, and no queue published on one that failed the
     * feature contract. */
    assert_eq(0u, not_net->status_writes);
    assert_eq(0u, v1->status_writes);
    assert_eq(0u, incoherent->status_writes);
    assert_eq(0u, not_qemu->status_writes);
    assert_eq(0u, no_mac->queue_ready[0]);
    assert_eq(0u, no_mac->queue_ready[1]);
    assert_eq(0u, no_mac->ring_allocs);
    assert_eq(0u, no_v1->queue_ready[0]);
    assert_eq(0u, no_v1->queue_ready[1]);
    assert_eq(0u, no_v1->ring_allocs);
    assert_eq(0u, net_device_count());
}

/* ── Scenario: queue depth, config bracket and link ────────────────── */
static void sc_queue_depth_and_config(void)
{
    env_reset();

    struct mock_slot *too_small = add_slot(0x0a000000ULL);
    too_small->queue_num_max[0] = 3u;
    too_small->queue_num_max[1] = 3u;
    struct mock_slot *odd = add_slot(0x0a000200ULL);
    odd->queue_num_max[0] = 63u;
    odd->queue_num_max[1] = 63u;
    struct mock_slot *full = add_slot(0x0a000400ULL);
    full->feat_lo = VIRTIO_NET_MMIO_F_MAC | VIRTIO_NET_MMIO_F_STATUS;
    /* The MAC read is retried: the generation changes three times
     * before one bracket is consistent. */
    full->cfg_bumps_left = 3u;

    virtio_net_mmio_init();

    /* A depth below the minimum is refused outright. */
    assert_eq(0u, too_small->queue_ready[0]);
    assert_eq(0u, too_small->ring_allocs);

    assert_eq(2u, net_device_count());
    struct net_device *ndev0 = net_device_get(0);
    struct net_device *ndev1 = net_device_get(1);
    assert_true(ndev0 != NULL);
    assert_true(ndev1 != NULL);

    struct virtio_net_core *core0 = core_of(ndev0);
    struct virtio_net_core *core1 = core_of(ndev1);
    assert_eq(32, core0->rx.size);
    assert_eq(32, core0->tx.size);
    assert_eq(64, core1->rx.size);
    assert_eq(64, core1->tx.size);

    /* The MAC survived the generation changes and reached the object. */
    for (uint32_t i = 0; i < 6u; i++)
        assert_eq(full->mac[i], ndev1->mac[i]);

    /* The status feature was negotiated: the link is read live. */
    assert_true(ndev1->link_up);
    full->link_status = 0u;
    assert_false(ndev1->ops->get_link(ndev1));
    full->link_status = VIRTIO_NET_MMIO_LINK_UP;
    assert_true(ndev1->ops->get_link(ndev1));

    /* Without the status feature the link is reported as usable. */
    assert_true(ndev0->ops->get_link(ndev0));
}

/* ── Scenario: interrupt paths ─────────────────────────────────────── */
static void sc_irq_paths(void)
{
    env_reset();

    struct mock_slot *poll = add_slot(0x0a000000ULL);
    poll->irq_request_rc = -ENOTSUP;      /* the facade refuses the line */
    struct mock_slot *irq = add_slot(0x0a000200ULL);

    virtio_net_mmio_init();
    assert_eq(2u, net_device_count());

    struct net_device *ndev_poll = net_device_get(0);
    struct net_device *ndev_irq = net_device_get(1);
    assert_true(ndev_poll != NULL);
    assert_true(ndev_irq != NULL);
    assert_eq(NIC_POLL, ndev_poll->irq_mode);
    assert_eq(NIC_INTX, ndev_irq->irq_mode);

    struct virtio_net_core *core_poll = core_of(ndev_poll);
    /* Polling suppresses used-buffer notifications on both rings. */
    assert_true((core_poll->rx.avail->flags & VRING_AVAIL_F_NO_INTERRUPT) != 0u);
    assert_true((core_poll->tx.avail->flags & VRING_AVAIL_F_NO_INTERRUPT) != 0u);

    /* The interrupt is taken before DRIVER_OK, and the first RX kick
     * happens after it. */
    int irq_req = ev_index(irq, EV_IRQ_REQUEST);
    int drv_ok = ev_index(irq, EV_DRIVER_OK);
    int first_notify = ev_index(irq, EV_NOTIFY);
    assert_true(irq_req >= 0);
    assert_true(drv_ok >= 0);
    assert_true(first_notify >= 0);
    assert_true(irq_req < drv_ok);
    assert_true(drv_ok < first_notify);

    /* A mixed raw status acknowledges only the defined bits. */
    irq->isr = VMMIO_ISR_USED_BUFFER | 0x8000u;
    uint32_t wakes = fake_sys_mbox_wake_count;
    fire_irq(irq);
    assert_eq(VMMIO_ISR_USED_BUFFER, irq->last_ack);
    assert_true(fake_sys_mbox_wake_count > wakes);
    assert_eq(1u, ndev_irq->ops->get_irq_count(ndev_irq));

    /* An undefined bit alone is never acknowledged and never wakes. */
    irq->isr = 0x8000u;
    uint32_t acks = irq->last_ack_writes;
    wakes = fake_sys_mbox_wake_count;
    fire_irq(irq);
    assert_eq(acks, irq->last_ack_writes);
    assert_eq(wakes, fake_sys_mbox_wake_count);
    assert_eq(1u, ndev_irq->ops->get_irq_count(ndev_irq));

    /* The polling instance owns no interrupt and reports no count. */
    assert_eq(0u, ndev_poll->ops->get_irq_count(ndev_poll));
}

/* ── Scenario: batches, headers and transmit limits ─────────────────── */
static void sc_batch_and_header(void)
{
    env_reset();
    add_slot(0x0a000000ULL);

    virtio_net_mmio_init();
    struct net_device *ndev = net_device_get(0);
    assert_true(ndev != NULL);
    struct virtio_net_core *core = core_of(ndev);
    assert_eq(64, core->rx.size);

    /* A 17-entry snapshot is consumed 16 + 1. */
    for (uint16_t i = 0; i < 17u; i++) {
        rx_frame(core, i, 0u, 64u, (uint8_t)i);
        rx_complete(core, i, VIRTIO_NET_MMIO_HDR_SIZE + 64u);
    }
    ndev->adapter = &s_fake_netif;

    uint16_t avail_before = core->rx.avail->idx;
    assert_eq(16u, ndev->ops->poll_rx(ndev, 64));
    assert_true(core->rx.avail->idx != avail_before);
    assert_eq(1u, ndev->ops->poll_rx(ndev, 64));

    /* num_buffers 0 and 1 are accepted, 2 is dropped and still refilled. */
    rx_frame(core, 20u, 0u, 100u, 0x11);
    rx_complete(core, 20u, VIRTIO_NET_MMIO_HDR_SIZE + 100u);
    rx_frame(core, 21u, 1u, 100u, 0x22);
    rx_complete(core, 21u, VIRTIO_NET_MMIO_HDR_SIZE + 100u);
    rx_frame(core, 22u, 2u, 100u, 0x33);
    rx_complete(core, 22u, VIRTIO_NET_MMIO_HDR_SIZE + 100u);

    avail_before = core->rx.avail->idx;
    assert_eq(2u, ndev->ops->poll_rx(ndev, 64));
    assert_eq(3, (int)(uint16_t)(core->rx.avail->idx - avail_before));

    /* The largest accepted payload is 1600 bytes. */
    rx_frame(core, 23u, 0u, 1600u, 0x44);
    rx_complete(core, 23u, VIRTIO_NET_MMIO_HDR_SIZE + 1600u);
    assert_eq(1u, ndev->ops->poll_rx(ndev, 64));

    /* A refused frame frees the pbuf and reports nothing delivered. */
    rx_frame(core, 40u, 0u, 64u, 0x66);
    rx_complete(core, 40u, VIRTIO_NET_MMIO_HDR_SIZE + 64u);
    ndev->adapter = NULL;              /* the stack refuses the frame */
    int frees = fake_pbuf_free_calls;
    assert_eq(0u, ndev->ops->poll_rx(ndev, 64));
    assert_true(fake_pbuf_free_calls > frees);
    ndev->adapter = &s_fake_netif;

    /* Transmit: a zeroed 12-byte header, 4084 bytes fit one page and
     * 4085 does not. */
    struct pbuf *big = make_pbuf(4084u);
    assert_true(big != NULL);
    assert_eq(0, ndev->ops->xmit(ndev, big));
    uint16_t tx_id = core->tx.avail->ring[(uint16_t)(core->tx.avail->idx - 1u) %
                                          core->tx.size];
    uint8_t *page = core->tx_buf_va[tx_id];
    assert_true(page != NULL);
    for (uint32_t i = 0; i < VIRTIO_NET_MMIO_HDR_SIZE; i++)
        assert_eq(0, page[i]);
    assert_eq(VIRTIO_NET_MMIO_HDR_SIZE + 4084u, core->tx.desc[tx_id].len);
    pbuf_free(big);

    struct pbuf *over = make_pbuf(4085u);
    assert_true(over != NULL);
    assert_eq(-EMSGSIZE, ndev->ops->xmit(ndev, over));
    pbuf_free(over);

    /* The completion returns the page by its used id. */
    uint32_t frees_before = fake_free_4k_count;
    tx_complete(core, tx_id);
    struct pbuf *small = make_pbuf(64u);
    assert_eq(0, ndev->ops->xmit(ndev, small));
    pbuf_free(small);
    assert_true(fake_free_4k_count > frees_before);

    /* Burst TX completions are reclaimed on poll_rx() even when traffic
     * stops and no follow-up xmit() occurs. */
    uint16_t burst_ids[4];
    burst_ids[0] = core->tx.avail->ring[(uint16_t)(core->tx.avail->idx - 1u) %
                                        core->tx.size];
    for (unsigned i = 1u; i < 4u; i++) {
        struct pbuf *bp = make_pbuf(64u);
        assert_true(bp != NULL);
        assert_eq(0, ndev->ops->xmit(ndev, bp));
        burst_ids[i] = core->tx.avail->ring[(uint16_t)(core->tx.avail->idx - 1u) %
                                            core->tx.size];
        pbuf_free(bp);
    }
    assert_eq(4u, core->tx_inflight);
    frees_before = fake_free_4k_count;
    for (unsigned i = 0u; i < 4u; i++)
        tx_complete(core, burst_ids[i]);
    assert_eq(0u, ndev->ops->poll_rx(ndev, 64));
    assert_eq(0u, core->tx_inflight);
    assert_eq(frees_before + 4u, fake_free_4k_count);
}

/* ── Scenario: a duplicate id past the first batch ─────────────────── */
static void sc_duplicate_id(void)
{
    env_reset();
    add_slot(0x0a000000ULL);

    virtio_net_mmio_init();
    struct net_device *ndev = net_device_get(0);
    assert_true(ndev != NULL);
    struct virtio_net_core *core = core_of(ndev);
    ndev->adapter = &s_fake_netif;

    for (uint16_t i = 0; i < 17u; i++) {
        uint16_t id = (uint16_t)(30u + i);
        rx_frame(core, id, 0u, 32u, 0x55);
        rx_complete(core, id, VIRTIO_NET_MMIO_HDR_SIZE + 32u);
    }
    /* The duplicate only shows up past the first batch. */
    volatile struct vring_used *used = core->rx.used;
    used->elem[(uint16_t)(used->idx - 1u) % core->rx.size].id = 30u;

    uint16_t avail_before = core->rx.avail->idx;
    int input_calls = fake_ethernet_input_calls;
    assert_eq(0u, ndev->ops->poll_rx(ndev, 64));
    assert_eq(avail_before, core->rx.avail->idx);
    assert_eq(input_calls, fake_ethernet_input_calls);
}

/* ── Scenario: initial reset timeout ───────────────────────────────── */
static void sc_initial_reset_timeout(void)
{
    env_reset();
    struct mock_slot *stuck = add_slot(0x0a000000ULL);
    stuck->reset_stuck = true;

    virtio_net_mmio_init();

    assert_eq(0u, net_device_count());
    assert_eq(0u, stuck->ring_allocs);
    assert_eq(0u, fake_alloc_4k_count);

    /* The retired slot is never touched again, not even by a re-scan. */
    uint32_t accesses = stuck->accesses;
    int resets = ev_count(stuck, EV_RESET);
    virtio_net_mmio_init();
    assert_eq(accesses, stuck->accesses);
    assert_eq(resets, ev_count(stuck, EV_RESET));
    assert_eq(0u, fake_free_4k_count);
}

/* ── Scenario: a retired slot keeps the name allocation ────────────── */
static void sc_retired_slot_keeps_name(void)
{
    env_reset();
    struct mock_slot *stuck = add_slot(0x0a000000ULL);
    stuck->reset_stuck = true;
    struct mock_slot *good = add_slot(0x0a000200ULL);

    virtio_net_mmio_init();

    assert_eq(1u, net_device_count());
    struct net_device *ndev = net_device_get(0);
    assert_true(ndev != NULL);
    assert_str_eq("eth0", ndev->name);
    assert_true(good->queue_ready[0] != 0u);
}

/* ── Scenario: the interrupt cannot be revoked ─────────────────────── */
static void sc_irq_release_failure(void)
{
    env_reset();
    struct mock_slot *s = add_slot(0x0a000000ULL);
    s->irq_release_rc = -EIO;

    virtio_net_mmio_init();
    struct net_device *ndev = net_device_get(0);
    assert_true(ndev != NULL);

    uint32_t frees = fake_free_4k_count;
    int resets = ev_count(s, EV_RESET);        /* the probe reset */
    assert_eq(1, ndev->ops->stop(ndev));       /* DEVICE_UNSAFE */
    /* The IRQ could not be revoked: no reset, no page returned. */
    assert_eq(resets, ev_count(s, EV_RESET));
    assert_eq(frees, fake_free_4k_count);
    assert_true(s->irq_requested);

    /* A retired instance still acknowledges an owned interrupt, but it
     * never wakes the stack. */
    s->isr = VMMIO_ISR_USED_BUFFER;
    uint32_t wakes = fake_sys_mbox_wake_count;
    fire_irq(s);
    assert_eq(VMMIO_ISR_USED_BUFFER, s->last_ack);
    assert_eq(wakes, fake_sys_mbox_wake_count);
}

/* ── Scenario: the teardown reset never settles ────────────────────── */
static void sc_reset_timeout_after_publish(void)
{
    env_reset();
    struct mock_slot *s = add_slot(0x0a000000ULL);

    virtio_net_mmio_init();
    struct net_device *ndev = net_device_get(0);
    assert_true(ndev != NULL);
    assert_true(s->queue_ready[0] != 0u);

    s->reset_stuck = true;
    uint32_t frees = fake_free_4k_count;
    assert_eq(1, ndev->ops->stop(ndev));       /* DEVICE_UNSAFE */
    assert_eq(frees, fake_free_4k_count);
    assert_true(ev_index(s, EV_RESET) >= 0);
}

/* ── Scenario: registration failure recycles in order ──────────────── */
static void sc_register_failure(void)
{
    env_reset();
    struct mock_slot *bad = add_slot(0x0a000000ULL);
    s_inject_net_register_fail = true;

    virtio_net_mmio_init();
    assert_eq(0u, net_device_count());

    /* The interrupt was revoked and the reset confirmed before the
     * pages and the rings went back. */
    assert_true(ev_index(bad, EV_IRQ_RELEASE) >= 0);
    assert_true(ev_index(bad, EV_RESET) >= 0);
    assert_true(fake_free_4k_count > 0u);
    assert_eq(fake_alloc_4k_count, fake_free_4k_count);
}

/* ── Scenario: stop context ────────────────────────────────────────── */
static struct net_device *s_hook_dev;
static int s_hook_rc;

static void stop_hook(void)
{
    s_hook_rc = s_hook_dev->ops->stop(s_hook_dev);
}

static void sc_stop_context(void)
{
    env_reset();
    add_slot(0x0a000000ULL);

    virtio_net_mmio_init();
    struct net_device *ndev = net_device_get(0);
    assert_true(ndev != NULL);
    struct virtio_net_core *core = core_of(ndev);

    /* A non-BSP caller changes nothing and may still use the device. */
    mmio_fake_this_cpu = &s_ap;
    assert_eq(-EPERM, ndev->ops->stop(ndev));
    assert_true(core->ready);
    struct pbuf *p = make_pbuf(64u);
    assert_eq(0, ndev->ops->xmit(ndev, p));
    pbuf_free(p);
    mmio_fake_this_cpu = &s_bsp;

    /* A stop that arrives while a frame is being handed to the stack
     * closes the gate and keeps every resource. */
    ndev->adapter = &s_fake_netif;
    s_hook_dev = ndev;
    s_hook_rc = 0;
    s_rx_hook = stop_hook;
    rx_frame(core, 3u, 0u, 64u, 0x77);
    rx_complete(core, 3u, VIRTIO_NET_MMIO_HDR_SIZE + 64u);

    uint32_t frees = fake_free_4k_count;
    ndev->ops->poll_rx(ndev, 64);
    assert_eq(-EAGAIN, s_hook_rc);
    assert_eq(frees, fake_free_4k_count);

    /* New I/O is refused while the gate is closed. */
    struct pbuf *q = make_pbuf(64u);
    assert_true(ndev->ops->xmit(ndev, q) != 0);
    pbuf_free(q);
    assert_eq(0u, ndev->ops->poll_rx(ndev, 64));

    /* The retry succeeds and releases exactly once. */
    s_rx_hook = NULL;
    uint32_t allocs = fake_alloc_4k_count;
    assert_eq(0, ndev->ops->stop(ndev));
    assert_eq(allocs, fake_free_4k_count);
    assert_eq(0, ndev->ops->stop(ndev));    /* idempotent */
    assert_eq(allocs, fake_free_4k_count);
}

/* ── Test entry points ─────────────────────────────────────────────── */
static void test_mmio_qemu_slot_and_irq_paths(void)
{
    TEST_CASE("slot contract, queue depth, config and IRQ paths");
    run_isolated(sc_slot_contract);
    run_isolated(sc_queue_depth_and_config);
    run_isolated(sc_irq_paths);
}

static void test_mmio_batch_and_header(void)
{
    TEST_CASE("batches, headers and transmit limits");
    run_isolated(sc_batch_and_header);
    run_isolated(sc_duplicate_id);
}

static void test_mmio_quarantine(void)
{
    TEST_CASE("teardown, quarantine and re-scan");
    run_isolated(sc_initial_reset_timeout);
    run_isolated(sc_retired_slot_keeps_name);
    run_isolated(sc_irq_release_failure);
    run_isolated(sc_reset_timeout_after_publish);
    run_isolated(sc_register_failure);
    run_isolated(sc_stop_context);
}

int main(void)
{
    printf("\n=== virtio-net MMIO adapter and shared core test suite ===\n");

    test_mmio_qemu_slot_and_irq_paths();
    test_mmio_batch_and_header();
    test_mmio_quarantine();

    TEST_RESULTS();
    if (__test_stats.failed == 0)
        printf("\nAll virtio-net MMIO tests passed successfully!\n\n");
    return __test_stats.failed ? 1 : 0;
}
