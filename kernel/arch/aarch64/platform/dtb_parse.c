/* Bounded, freestanding FDT v17 parser for QEMU virt and simple-bus SoCs:
 * BCM2712 hangs its PL011 and GIC-400 off a /soc bus whose ranges property
 * translates child addresses into the CPU physical view. */
#include <arch/aarch64/dtb.h>
#include <arch/aarch64/fdt_address.h>

#define FDT_MAGIC UINT32_C(0xd00dfeed)
#define MAX_DEPTH 8
#define MAX_FIXED_CLOCKS 4
/* Smallest register block a device may declare: a PL011 must reach through
 * ICR (0x44), the last register pl011.c touches (BCM2712 declares 0x200,
 * QEMU virt 0x1000); a GICD/GICC frame starts at 4 KiB. */
#define PL011_REG_SPAN 0x48
#define GIC_REG_SPAN 0x1000

struct property { uint32_t off; uint32_t len; };
struct node {
    uint32_t name_off;
    uint8_t address_cells, size_cells, parent_address_cells, parent_size_cells;
    bool cpus, cpu_child, has_phandle;
    uint32_t phandle, clock_frequency;
    uint32_t redist_regions;   /* #redistributor-regions (arm,gic-v3) */
    uint32_t redist_stride;    /* redistributor-stride in bytes */
    bool has_redist_regions, has_redist_stride;
    struct property reg, compatible, device_type, status, method, enable, interrupts, clocks;
    struct property ranges;
    /* interrupt domain bookkeeping: an explicit `interrupt-parent`, this
     * node's own `#interrupt-cells`, the controller / dma-coherent flags
     * and `interrupts-extended` (which replaces `interrupts`). */
    uint32_t interrupt_cells;
    uint32_t interrupt_parent;
    bool has_interrupt_cells, has_interrupt_parent;
    bool interrupt_controller, dma_coherent;
    struct property interrupts_extended;
};
/* One entry per open ancestor, indexed depth-1: the cells its children
 * encode addresses with, and its `ranges` (blob offset + length; a missing
 * or empty property means the bus is transparent). */
struct bus {
    uint32_t ranges_off, ranges_len;
    uint8_t address_cells, size_cells;
    bool has_ranges;
    bool cpus;
    uint32_t irq_parent;   /* interrupt domain this node's children default to */
};
struct fixed_clock_entry { uint32_t phandle, freq; };
struct parse_state {
    struct aarch64_platform_info *info;
    struct fixed_clock_entry clocks[MAX_FIXED_CLOCKS];
    uint32_t clock_count;
    uint32_t uart_clk_phandle;
    uint64_t target_console_pa;
    bool firmware_configured;
    uint32_t uart_matches;
    uint32_t non_psci_cpu_count;
    uint64_t first_non_psci_mpidr;
    bool count_only;
    bool psci, gic, uart, timer;
    bool uart_ok;    /* the chosen PL011 is enabled, not a disabled stand-in */
    uint32_t gic_irq_phandle;  /* phandle of the chosen GIC's interrupt domain */
};

/* The node walk keeps one open node plus a MAX_DEPTH ancestor stack.  Both
 * grew with the interrupt-domain bookkeeping and together would push
 * dtb_parse_internal() past the 512 B stack-frame budget
 * (qemutests/stack_frame_audit.py), so they live in a file-scope scratch
 * area.  Parsing is strictly serial: the boot path calls
 * aarch64_dtb_count_cpus() and then aarch64_dtb_parse*() from the BSP, and
 * the host tests call them one after another. */
static struct bus s_bus_stack[MAX_DEPTH];
static struct node s_current_node;

static uint32_t be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 |
           (uint32_t)p[2] << 8 | p[3];
}

static bool range(uint32_t size, uint32_t off, uint32_t len)
{
    return off <= size && len <= size - off;
}

static void zero(void *dst, uint32_t size)
{
    volatile uint8_t *p = dst;
    while (size--) *p++ = 0;
}

static bool equal(const uint8_t *a, const char *b)
{
    while (*a && *b && *a == (uint8_t)*b) { ++a; ++b; }
    return *a == (uint8_t)*b;
}

static bool node_is(const uint8_t *a, const char *b)
{
    while (*b && *a == (uint8_t)*b) { ++a; ++b; }
    return !*b && (!*a || *a == '@');
}

/* All callers validate NUL termination before using string helpers. */
static bool strings_valid(const uint8_t *b, struct property p)
{
    return p.len && b[p.off + p.len - 1] == 0;
}

static bool exact(const uint8_t *b, struct property p, const char *s)
{
    uint32_t n = 0;
    while (s[n]) ++n;
    return p.off && p.len == n + 1 && equal(b + p.off, s);
}

/* A node without `status`, or with it okay/ok, is enabled by the firmware. */
static bool enabled(const uint8_t *b, const struct node *n)
{
    return !n->status.off || exact(b, n->status, "okay") || exact(b, n->status, "ok");
}

static bool contains(const uint8_t *b, struct property p, const char *s)
{
    uint32_t i = 0;
    const uint8_t *d = b + p.off;
    if (!p.off) return false;
    while (i < p.len) {
        if (equal(d + i, s)) return true;
        while (d[i++]) { }
    }
    return false;
}

static bool valid_phandle(uint32_t v)
{
    return v != 0u && v != UINT32_MAX;
}

/* The interrupt domain a node's own `interrupts` cells are encoded for.
 * An explicit `interrupt-parent` wins; an illegal value parses to 0 and
 * blocks inheritance instead of silently falling back. */
static uint32_t node_irq_parent(const struct node *n, uint32_t inherited)
{
    if (n->has_interrupt_parent)
        return valid_phandle(n->interrupt_parent) ? n->interrupt_parent : 0u;
    return inherited;
}

/* The interrupt domain a node's children default to: a node that defines an
 * interrupt domain itself (with a usable phandle and no explicit redirect)
 * becomes the parent of its children, otherwise children inherit the node's
 * own parent. */
static uint32_t node_child_irq_parent(const struct node *n, uint32_t own)
{
    if (n->has_interrupt_cells && !n->has_interrupt_parent &&
        n->has_phandle && valid_phandle(n->phandle))
        return n->phandle;
    return own;
}

/* A usable GIC interrupt domain: zero-length `interrupt-controller`,
 * `#interrupt-cells = <3>` and a valid phandle. */
static uint32_t node_irq_domain_phandle(const struct node *n)
{
    if (!n->interrupt_controller || !n->has_interrupt_cells ||
        n->interrupt_cells != 3u || !n->has_phandle ||
        !valid_phandle(n->phandle))
        return 0u;
    return n->phandle;
}

static uint64_t decode(const uint8_t *p, uint32_t count)
{
    return count == 2 ? (uint64_t)be32(p) << 32 | be32(p + 4) : be32(p);
}

static bool device_reg_base(const uint8_t *b, const struct node *n, uint32_t index,
                            uint64_t min_size, uint64_t *base_out, uint64_t *size_out)
{
    uint32_t ac = n->parent_address_cells, sc = n->parent_size_cells;
    if ((ac != 1 && ac != 2) || (sc != 1 && sc != 2)) return false;
    uint32_t stride = (ac + sc) * 4;
    if (!n->reg.off || n->reg.len % stride ||
        !range(n->reg.len, index * stride, stride)) return false;
    const uint8_t *p = b + n->reg.off + index * stride;
    uint64_t sz = decode(p + ac * 4, sc);
    if (sz < min_size) return false;
    *base_out = decode(p, ac);
    if (size_out) *size_out = sz;
    return true;
}

/* Translate a node's bus interval [addr, addr + size) to the CPU physical view
 * using the shared fdt_address.h single-step translator. */
static bool to_cpu_pa(const uint8_t *b, const struct bus *stack, uint32_t depth,
                      uint64_t size, uint64_t *addr)
{
    for (uint32_t d = depth - 1; d > 1; --d) {
        const struct bus *bus = &stack[d - 1];
        struct aarch64_fdt_bus fbus = {
            .ranges = bus->has_ranges ? (b + bus->ranges_off) : 0,
            .ranges_len = bus->ranges_len,
            .child_cells = bus->address_cells,
            .parent_cells = stack[d - 2].address_cells,
            .size_cells = bus->size_cells,
            .has_ranges = bus->has_ranges,
        };
        if (!aarch64_fdt_translate_reg_step(&fbus, size, addr))
            return false;
    }
    return true;
}

static int finish_node(struct parse_state *s, const struct node *n, uint32_t depth,
                       const uint8_t *b, const struct bus *stack)
{
    struct aarch64_topology *t = &s->info->topology;
    if (n->cpu_child && exact(b, n->device_type, "cpu") && enabled(b, n)) {
        uint32_t ac = n->parent_address_cells;
        if ((ac != 1 && ac != 2) || !n->reg.off || n->reg.len != ac * 4)
            return -2;
        if (s->count_only) {
            t->cpu_count++;
            return 0;
        }
        if (!t->mpidr || t->cpu_count >= t->mpidr_capacity)
            return -2;
        uint64_t id = decode(b + n->reg.off, ac) & AARCH64_MPIDR_AFFINITY_MASK;
        for (uint32_t i = 0; i < t->cpu_count; ++i)
            if (t->mpidr[i] == id) return -2;
        if (!exact(b, n->enable, "psci")) {
            if (s->non_psci_cpu_count == 0)
                s->first_non_psci_mpidr = id;
            s->non_psci_cpu_count++;
        }
        t->mpidr[t->cpu_count++] = id;
    }
    if (s->count_only)
        return 0;
    if (depth == 1 && contains(b, n->compatible, "linux,dummy-virt"))
        s->info->qemu_virt = true;
    if (n->has_phandle && n->clock_frequency > 0) {
        if (s->uart && s->uart_clk_phandle == n->phandle && !s->info->pl011_clock)
            s->info->pl011_clock = n->clock_frequency;
        if (s->clock_count < MAX_FIXED_CLOCKS) {
            s->clocks[s->clock_count].phandle = n->phandle;
            s->clocks[s->clock_count].freq = n->clock_frequency;
            s->clock_count++;
        }
    }
    /* psci and timer are root children on every supported platform. */
    if (depth == 2 &&
        (node_is(b + n->name_off, "psci") || contains(b, n->compatible, "arm,psci-0.2") ||
         contains(b, n->compatible, "arm,psci-1.0") || contains(b, n->compatible, "arm,psci"))) {
        if (s->psci) return -3;
        s->psci = true;
        t->psci_compatible = contains(b, n->compatible, "arm,psci-0.2") ||
                             contains(b, n->compatible, "arm,psci-1.0");
        if (!t->psci_compatible) return -3;
        if (exact(b, n->method, "hvc")) t->conduit = PSCI_CONDUIT_HVC;
        else if (exact(b, n->method, "smc")) t->conduit = PSCI_CONDUIT_SMC;
        else return -3;
    }
    /* Devices are searched on every bus: SoCs hang them off simple-bus
     * containers whose ranges translate child addresses to the CPU view. */
    if (contains(b, n->compatible, "arm,cortex-a15-gic") ||
        contains(b, n->compatible, "arm,gic-400")) {
        uint64_t gicd_base = 0, gicd_size = 0;
        uint64_t gicc_base = 0, gicc_size = 0;
        /* A disabled GIC is absent, not an error. */
        if (!enabled(b, n)) return 0;
        if (s->gic ||
            !device_reg_base(b, n, 0, GIC_REG_SPAN, &gicd_base, &gicd_size) ||
            !device_reg_base(b, n, 1, GIC_REG_SPAN, &gicc_base, &gicc_size)) return -4;
        if (!to_cpu_pa(b, stack, depth, gicd_size, &gicd_base) ||
            !to_cpu_pa(b, stack, depth, gicc_size, &gicc_base)) return 0;
        if (gicd_base == 0 || gicc_base == 0) return -4;
        s->gic = true;
        s->gic_irq_phandle = node_irq_domain_phandle(n);
        s->info->gicd_base = gicd_base;
        s->info->gicd_size = gicd_size;
        s->info->gicc_base = gicc_base;
    } else if (contains(b, n->compatible, "arm,gic-v3")) {
        /* GICv3 discovery (spec §3.4.3 point 1): reg = GICD followed by
         * #redistributor-regions GICR regions; validate every range and
         * the redistributor stride before accepting the controller. */
        if (!enabled(b, n)) return 0;
        uint32_t ac = n->parent_address_cells, sc = n->parent_size_cells;
        if (s->gic || !n->reg.off ||
            (ac != 1 && ac != 2) || (sc != 1 && sc != 2)) return -4;
        uint32_t entry = (ac + sc) * 4u;
        if (n->reg.len < entry * 2u || (n->reg.len % entry) != 0u) return -4;
        uint32_t pairs = n->reg.len / entry;
        uint32_t regions = pairs - 1u;
        if (regions == 0u || regions > AARCH64_GIC_MAX_REDIST_REGIONS) return -4;
        if (n->has_redist_regions && n->redist_regions != regions) return -4;
        uint32_t stride = n->has_redist_stride ? n->redist_stride : 0x20000u;
        if (stride < 0x20000u || (stride % 0x20000u) != 0u) return -4;

        uint64_t gicd_base = 0, gicd_size = 0;
        if (!device_reg_base(b, n, 0, 0x10000u, &gicd_base, &gicd_size))
            return -4;
        if (!to_cpu_pa(b, stack, depth, gicd_size, &gicd_base) ||
            gicd_base == 0u) return -4;

        struct aarch64_gic_region regions_out[AARCH64_GIC_MAX_REDIST_REGIONS];
        for (uint32_t i = 0; i < regions; i++) {
            uint64_t base = 0, size = 0;
            if (!device_reg_base(b, n, i + 1u, stride, &base, &size) ||
                size < stride)
                return -4;
            if (!to_cpu_pa(b, stack, depth, size, &base) || base == 0u)
                return -4;
            regions_out[i].base = base;
            regions_out[i].size = size;
            regions_out[i].from_gicc = false;
        }
        s->gic = true;
        s->gic_irq_phandle = node_irq_domain_phandle(n);
        s->info->gic_version = 3;
        s->info->gicd_base = gicd_base;
        s->info->gicd_size = gicd_size;
        s->info->gicr_stride = stride;
        s->info->gicr_region_count = regions;
        for (uint32_t i = 0; i < regions; i++)
            s->info->gicr_region[i] = regions_out[i];
        s->info->gicr_base = regions_out[0].base;
        s->info->gicc_base = 0;
    }
    if (contains(b, n->compatible, "arm,pl011")) {
        uint64_t base = 0, size = 0;
        bool on = enabled(b, n);
        if (s->firmware_configured)
            return 0;
        if (s->target_console_pa != 0) {
            if (!on)
                return 0;
            if (!device_reg_base(b, n, 0, PL011_REG_SPAN, &base, &size))
                return -4;
            if (!to_cpu_pa(b, stack, depth, size, &base))
                return 0;
            if (base == 0)
                return -4;
            if (base != s->target_console_pa)
                return 0;
            s->uart_matches++;
            if (s->uart_matches > 1)
                return -4;
        } else {
            /* The console is the first enabled PL011 in tree order.  A disabled
             * one only stands in when nothing enabled shows up, so a firmware
             * that left uart0 status=disabled still gets diagnostics instead of
             * a mute kernel; it never displaces an enabled console. */
            if (s->uart && (!on || s->uart_ok)) return 0;
            if (!device_reg_base(b, n, 0, PL011_REG_SPAN, &base, &size)) return on ? -4 : 0;
            if (!to_cpu_pa(b, stack, depth, size, &base)) return 0;
            if (base == 0) return on ? -4 : 0;
        }
        s->uart = true;
        s->uart_ok = on;
        s->info->pl011_base = base;
        s->info->pl011_spi = 0;
        s->info->pl011_clock = 0;
        s->uart_clk_phandle = 0;
        /* interrupts is optional / board-shaped: when present as 3-cell
         * GIC_SPI(0) entries <0 nr flags> with nr < 988 (INTID 32..1019),
         * extract the first entry's SPI INTID; otherwise degrade
         * pl011_spi to 0 so console.c falls back to output-only rather
         * than failing boot. */
        if (n->interrupts.off && n->interrupts.len >= 12 &&
            (n->interrupts.len % 12) == 0 &&
            be32(b + n->interrupts.off) == 0 &&
            be32(b + n->interrupts.off + 4) < 988) {
            s->info->pl011_spi = 32u + be32(b + n->interrupts.off + 4);
        } else {
            s->info->pl011_spi = 0;
        }
        if (n->clock_frequency > 0) {
            s->info->pl011_clock = n->clock_frequency;
        } else if (n->clocks.off && n->clocks.len >= 4) {
            uint32_t ph = be32(b + n->clocks.off);
            for (uint32_t i = 0; i < s->clock_count; ++i) {
                if (s->clocks[i].phandle == ph) {
                    s->info->pl011_clock = s->clocks[i].freq;
                    break;
                }
            }
            if (!s->info->pl011_clock)
                s->uart_clk_phandle = ph;
        }
    }
    if (contains(b, n->compatible, "virtio,mmio")) {
        /* Optional transport slot: collect reg base + SPI instead of
         * validating against fixed QEMU constants (the consumer probes
         * MAGIC/VERSION/DEVICEID at runtime).  reg = <addr size> with the
         * parent's cells; the virtio-mmio window is 512 bytes (0x200).
         * interrupts, when present, is <GIC_SPI(0) nr flags>; both
         * rising-edge (1) and level-high (4) are accepted.  The parent
         * phandle is staged in `spi` and resolved to an INTID by
         * dtb_parse_internal() once the chosen GIC is known, so node order
         * does not matter. */
        if (enabled(b, n)) {
            uint32_t ac = n->parent_address_cells, sc = n->parent_size_cells;
            if ((ac != 1 && ac != 2) || (sc != 1 && sc != 2) ||
                !n->reg.off || n->reg.len != (ac + sc) * 4)
                return -4;
            const uint8_t *rp = b + n->reg.off;
            uint64_t base = decode(rp, ac);
            uint64_t size = decode(rp + ac * 4, sc);
            if (size < 0x200 || size > UINT64_MAX - base) return -4;
            if (!to_cpu_pa(b, stack, depth, size, &base)) return -4;
            if (base == 0 || (base & 3u) != 0) return -4;
            if (s->info->virtio_mmio_count < AARCH64_VIRTIO_MMIO_MAX) {
                struct aarch64_virtio_mmio_slot *slot =
                    &s->info->virtio_mmio[s->info->virtio_mmio_count++];
                /* A node at depth D reads its parent's bus entry, which
                 * the parent wrote into stack[D - 2] (see to_cpu_pa()). */
                uint32_t irq_parent = node_irq_parent(
                    n, depth >= 2 ? stack[depth - 2].irq_parent : 0u);
                slot->base = base;
                slot->spi = 0;
                slot->trigger = 0;
                slot->dma_coherent = n->dma_coherent;
                if (!n->interrupts_extended.off && irq_parent != 0u &&
                    n->interrupts.off && n->interrupts.len == 12u) {
                    uint32_t type = be32(b + n->interrupts.off);
                    uint32_t raw = be32(b + n->interrupts.off + 4u);
                    uint32_t flags = be32(b + n->interrupts.off + 8u);
                    if (type == 0u && raw <= 987u &&
                        (flags == 1u || flags == 4u)) {
                        slot->spi = irq_parent;          /* staged phandle */
                        slot->trigger = (raw << 3) | flags;
                    }
                }
            }
        }
    }
    if (contains(b, n->compatible, "brcm,bcm2835-mbox") && enabled(b, n)) {
        if (s->info->mbox_base == 0u) {
            uint64_t base = 0u, size = 0u;
            if (device_reg_base(b, n, 0u, 0x40u, &base, &size) &&
                to_cpu_pa(b, stack, depth, size, &base) &&
                base != 0u && size >= 0x40u) {
                s->info->mbox_base = base;
                s->info->mbox_size = size;
            }
        }
    }
    if (contains(b, n->compatible, "arm,pl031") && enabled(b, n)) {
        if (s->info->pl031_base == 0u) {
            uint64_t base = 0u, size = 0u;
            if (device_reg_base(b, n, 0u, 0x1000u, &base, &size) &&
                to_cpu_pa(b, stack, depth, size, &base) &&
                base != 0u && size >= 0x1000u) {
                s->info->pl031_base = base;
                s->info->pl031_size = size;
            }
        }
    }
    if (depth == 2 && contains(b, n->compatible, "arm,armv8-timer")) {
        if (s->timer || !enabled(b, n) ||
            !n->interrupts.off || n->interrupts.len < 12 || n->interrupts.len % 12)
            return -4;
        bool has_cntp = false;
        for (uint32_t off = 0; off < n->interrupts.len; off += 12) {
            const uint8_t *ip = b + n->interrupts.off + off;
            if (be32(ip) == 1 && be32(ip + 4) == 14) {
                has_cntp = true;
                break;
            }
        }
        if (!has_cntp) return -4;
        s->timer = true;
        s->info->cntp_ppi = 30;
    }
    return 0;
}

static int property(const uint8_t *b, struct node *n, const uint8_t *name, struct property p)
{
    struct property *dst = 0;
    bool str = false;
    if (equal(name, "#address-cells") || equal(name, "#size-cells")) {
        if (p.len != 4) return -1;
        uint32_t v = be32(b + p.off);
        if (equal(name, "#address-cells")) n->address_cells = (uint8_t)v;
        else n->size_cells = (uint8_t)v;
        return 0;
    }
    if (equal(name, "phandle") || equal(name, "linux,phandle")) {
        if (p.len != 4) return -1;
        if (!n->has_phandle || equal(name, "phandle")) {
            n->phandle = be32(b + p.off);
            n->has_phandle = true;
        }
        return 0;
    }
    if (equal(name, "#redistributor-regions")) {
        if (p.len != 4) return -1;
        n->redist_regions = be32(b + p.off);
        n->has_redist_regions = true;
        return 0;
    }
    if (equal(name, "redistributor-stride")) {
        if (p.len == 4) {
            n->redist_stride = be32(b + p.off);
        } else if (p.len == 8) {
            uint64_t v = decode(b + p.off, 2);
            if (v > UINT32_MAX) return -1;
            n->redist_stride = (uint32_t)v;
        } else {
            return -1;
        }
        n->has_redist_stride = true;
        return 0;
    }
    if (equal(name, "clock-frequency")) {
        if (p.len == 4) {
            n->clock_frequency = be32(b + p.off);
        } else if (p.len == 8) {
            uint64_t f = decode(b + p.off, 2);
            if (f <= UINT32_MAX)
                n->clock_frequency = (uint32_t)f;
        } else {
            return -1;
        }
        return 0;
    }
    if (equal(name, "#interrupt-cells")) {
        if (p.len == 4) {
            n->interrupt_cells = be32(b + p.off);
            n->has_interrupt_cells = true;
        }
        return 0;
    }
    if (equal(name, "interrupt-parent")) {
        n->has_interrupt_parent = true;
        n->interrupt_parent = (p.len == 4) ? be32(b + p.off) : 0u;
        return 0;
    }
    if (equal(name, "interrupt-controller")) {
        n->interrupt_controller = (p.len == 0);
        return 0;
    }
    if (equal(name, "dma-coherent")) {
        n->dma_coherent = (p.len == 0);
        return 0;
    }
    if (equal(name, "interrupts-extended")) {
        if (!n->interrupts_extended.off) n->interrupts_extended = p;
        return 0;
    }
    if (equal(name, "reg")) dst = &n->reg;
    else if (equal(name, "interrupts")) dst = &n->interrupts;
    else if (equal(name, "clocks")) dst = &n->clocks;
    else if (equal(name, "ranges")) dst = &n->ranges;
    else if (equal(name, "compatible")) { dst = &n->compatible; str = true; }
    else if (equal(name, "device_type")) { dst = &n->device_type; str = true; }
    else if (equal(name, "status")) { dst = &n->status; str = true; }
    else if (equal(name, "method")) { dst = &n->method; str = true; }
    else if (equal(name, "enable-method")) { dst = &n->enable; str = true; }
    if (str && !strings_valid(b, p)) return -1;
    if (dst) {
        if (dst->off) return -1;
        *dst = p;
    }
    return 0;
}

static int dtb_parse_internal(const void *blob, uint32_t size,
                              uint64_t bsp, uint64_t console_pa,
                              bool firmware_configured, bool count_only,
                              struct aarch64_platform_info *out)
{
    uint64_t *saved_mpidr = out ? out->topology.mpidr : 0;
    uint32_t saved_cap = out ? out->topology.mpidr_capacity : 0;
    if (out) {
        zero(out, sizeof(*out));
        out->topology.mpidr = saved_mpidr;
        out->topology.mpidr_capacity = saved_cap;
        if (!count_only && saved_mpidr && saved_cap)
            zero(saved_mpidr, saved_cap * (uint32_t)sizeof(uint64_t));
    }
    if (!blob || !out || size < 40) return -1;
    const uint8_t *b = blob;
    uint32_t total = be32(b + 4), so = be32(b + 8), no = be32(b + 12);
    uint32_t ro = be32(b + 16), ns = be32(b + 32), ss = be32(b + 36);
    if (be32(b) != FDT_MAGIC || total < 40 || total > size ||
        be32(b + 20) < 17 || be32(b + 24) > 17 ||
        so < 40 || no < 40 || ro < 40 || (so & 3) || (ro & 7) ||
        !range(total, so, ss) || !range(total, no, ns) ||
        !range(total, ro, 16)) return -1;
    if (so < no + ns && no < so + ss) return -1;
    /* The reservation map must terminate within the blob, outside both blocks. */
    uint32_t rp = ro;
    for (;;) {
        if (!range(total, rp, 16) || (rp < so + ss && so < rp + 16) ||
            (rp < no + ns && no < rp + 16)) return -1;
        if (!decode(b + rp, 2) && !decode(b + rp + 8, 2)) break;
        rp += 16;
    }

    struct parse_state state;
    /* Properties precede children in FDT, so finalize each node before its
     * first child and retain only ancestry cells and ranges. A full node
     * per depth exceeds the early BSP's 4 KiB stack. */
    struct bus *stack = s_bus_stack;
    struct node *current = &s_current_node;
    zero(&state, sizeof(state));
    state.info = out;
    state.target_console_pa = console_pa;
    state.firmware_configured = firmware_configured;
    state.count_only = count_only;
    uint32_t pos = 0, depth = 0;
    bool root = false, end = false, pending = false;
    const uint8_t *st = b + so;
    while (pos < ss) {
        if (!range(ss, pos, 4)) { zero(out, sizeof(*out)); return -1; }
        uint32_t token = be32(st + pos);
        pos += 4;
        if (token == 1) {
            if (depth == MAX_DEPTH || (!depth && root)) { zero(out, sizeof(*out)); return -1; }
            if (pending) {
                int rc = finish_node(&state, current, depth, b, stack);
                if (rc) { zero(out, sizeof(*out)); return rc; }
                {
                    uint32_t own = node_irq_parent(
                        current,
                        depth >= 2 ? stack[depth - 2].irq_parent : 0u);
                    stack[depth - 1].irq_parent =
                        node_child_irq_parent(current, own);
                }
                stack[depth - 1].address_cells = current->address_cells;
                stack[depth - 1].size_cells = current->size_cells;
                stack[depth - 1].cpus = current->cpus;
                stack[depth - 1].has_ranges = current->ranges.off != 0;
                stack[depth - 1].ranges_len = current->ranges.len;
                stack[depth - 1].ranges_off = current->ranges.off;
            }
            uint32_t start = pos;
            while (pos < ss && st[pos]) ++pos;
            if (pos == ss) { zero(out, sizeof(*out)); return -1; }
            ++pos;
            uint32_t pad = (4 - (pos & 3)) & 3;
            if (!range(ss, pos, pad)) { zero(out, sizeof(*out)); return -1; }
            pos += pad;
            struct node *n = current;
            zero(n, sizeof(*n));
            n->name_off = so + start;
            n->address_cells = 2; n->size_cells = 1;
            if (depth) {
                n->parent_address_cells = stack[depth - 1].address_cells;
                n->parent_size_cells = stack[depth - 1].size_cells;
                n->cpu_child = stack[depth - 1].cpus;
            } else {
                if (st[start]) { zero(out, sizeof(*out)); return -1; }
                root = true;
            }
            n->cpus = depth == 1 && equal(b + n->name_off, "cpus");
            ++depth;
            pending = true;
        } else if (token == 2) {
            if (!depth) { zero(out, sizeof(*out)); return -1; }
            if (pending) {
                int rc = finish_node(&state, current, depth, b, stack);
                if (rc) { zero(out, sizeof(*out)); return rc; }
                pending = false;
            }
            --depth;
        } else if (token == 3) {
            if (!depth || !pending || !range(ss, pos, 8)) { zero(out, sizeof(*out)); return -1; }
            uint32_t len = be32(st + pos), nameoff = be32(st + pos + 4);
            pos += 8;
            if (!range(ss, pos, len) || nameoff >= ns) { zero(out, sizeof(*out)); return -1; }
            uint32_t ni = nameoff;
            while (ni < ns && b[no + ni]) ++ni;
            if (ni == ns) { zero(out, sizeof(*out)); return -1; }
            struct property p = { so + pos, len };
            int rc = property(b, current, b + no + nameoff, p);
            if (rc) { zero(out, sizeof(*out)); return rc; }
            pos += len;
            uint32_t pad = (4 - (pos & 3)) & 3;
            if (!range(ss, pos, pad)) { zero(out, sizeof(*out)); return -1; }
            pos += pad;
        } else if (token == 9) {
            if (depth || !root || pos != ss) { zero(out, sizeof(*out)); return -1; }
            end = true;
            break;
        } else if (token != 4) { zero(out, sizeof(*out)); return -1; }
    }
    if (!end) { zero(out, sizeof(*out)); return -1; }
    if (count_only)
        return 0;
    struct aarch64_topology *t = &state.info->topology;
    bsp &= AARCH64_MPIDR_AFFINITY_MASK;
    uint32_t bsp_index = t->cpu_count;
    for (uint32_t i = 0; i < t->cpu_count; ++i)
        if (t->mpidr[i] == bsp) bsp_index = i;
    if (bsp_index == t->cpu_count) { zero(out, sizeof(*out)); return -2; }
    if (state.non_psci_cpu_count > 1 ||
        (state.non_psci_cpu_count == 1 && state.first_non_psci_mpidr != bsp)) {
        zero(out, sizeof(*out));
        return -3;
    }
    if (t->cpu_count > 1 && !state.psci) { zero(out, sizeof(*out)); return -3; }
    /* Stable ordering keeps the firmware's AP order and places BSP at zero. */
    for (uint32_t i = bsp_index; i > 0; --i) t->mpidr[i] = t->mpidr[i - 1];
    t->mpidr[0] = bsp;
    if (!state.gic || !state.timer) { zero(out, sizeof(*out)); return -4; }
    if (state.firmware_configured) {
        state.info->pl011_base = console_pa;
        state.info->pl011_spi = 0;
        state.info->pl011_clock = 0;
    } else {
        if (!state.uart) { zero(out, sizeof(*out)); return -4; }
        if (console_pa != 0 && state.uart_matches != 1) { zero(out, sizeof(*out)); return -4; }
    }
    /* Turn each staged interrupt-parent phandle into a GIC SPI INTID, but
     * only when it names the GIC this platform actually selected; anything
     * else keeps the slot (base + dma-coherent) with an unusable IRQ. */
    for (uint32_t i = 0; i < state.info->virtio_mmio_count; ++i) {
        struct aarch64_virtio_mmio_slot *slot = &state.info->virtio_mmio[i];
        if (slot->spi != 0u && slot->spi == state.gic_irq_phandle) {
            slot->spi = 32u + (slot->trigger >> 3);
            slot->trigger &= 7u;
        } else {
            slot->spi = 0u;
            slot->trigger = 0u;
        }
    }
    return 0;
}

/* The count-only pass still needs a full aarch64_platform_info out struct,
 * which is ~648 B and would blow the 512 B stack budget
 * (qemutests/stack_frame_audit.py).  aarch64_dtb_count_cpus() runs once
 * from dtb_init() (BSP, post-heap) and from host tests; the parser zeroes
 * the struct on every call, so a file-scope scratch buffer is equivalent
 * to the former stack temporary without the frame. */
static struct aarch64_platform_info s_count_cpus_info;

int aarch64_dtb_count_cpus(const void *blob, uint32_t size,
                           uint32_t *cpu_count_out)
{
    if (!cpu_count_out)
        return -1;
    *cpu_count_out = 0;
    int rc = dtb_parse_internal(blob, size, 0, 0, true, true,
                                &s_count_cpus_info);
    if (rc == 0)
        *cpu_count_out = s_count_cpus_info.topology.cpu_count;
    return rc;
}

int aarch64_dtb_parse_for_console(const void *blob, uint32_t size,
                                  uint64_t bsp, uint64_t console_pa,
                                  bool firmware_configured,
                                  struct aarch64_platform_info *out)
{
    return dtb_parse_internal(blob, size, bsp, console_pa,
                              firmware_configured, false, out);
}

int aarch64_dtb_parse(const void *blob, uint32_t size, uint64_t bsp,
                      struct aarch64_platform_info *out)
{
    return aarch64_dtb_parse_for_console(blob, size, bsp, 0, false, out);
}
