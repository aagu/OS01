/* kernel/bus/pci/core.c — Architecture-agnostic PCI core and enumeration */
#include <bus/pci/pci.h>
#include <bus/pci/driver.h>
#include <arch/pci.h>
#include <log/log.h>
#include <memory/slab.h>
#include <stdio.h>
#include <string.h>

static struct pci_device *s_pci_devices_head = NULL;
static unsigned int s_pci_device_count = 0;

struct pci_driver_entry {
    const struct pci_driver *driver;
    struct pci_driver_entry *next;
};
static struct pci_driver_entry *s_pci_drivers_head = NULL;
static bool s_pci_enumerated = false;

#define MAX_DOMAINS 16
struct visited_bus_map {
    uint16_t domain;
    uint8_t visited[32]; /* 256 bits */
};
static struct visited_bus_map s_visited[MAX_DOMAINS];
static unsigned int s_visited_domain_count = 0;

static bool bus_is_visited(uint16_t domain, uint8_t bus)
{
    for (unsigned int i = 0; i < s_visited_domain_count; i++) {
        if (s_visited[i].domain == domain) {
            return (s_visited[i].visited[bus / 8] & (1U << (bus % 8))) != 0;
        }
    }
    return false;
}

static void bus_mark_visited(uint16_t domain, uint8_t bus)
{
    for (unsigned int i = 0; i < s_visited_domain_count; i++) {
        if (s_visited[i].domain == domain) {
            s_visited[i].visited[bus / 8] |= (1U << (bus % 8));
            return;
        }
    }
    if (s_visited_domain_count < MAX_DOMAINS) {
        s_visited[s_visited_domain_count].domain = domain;
        memset(s_visited[s_visited_domain_count].visited, 0, 32);
        s_visited[s_visited_domain_count].visited[bus / 8] |= (1U << (bus % 8));
        s_visited_domain_count++;
    }
}

static int insert_device_sorted(struct pci_device *dev)
{
    struct pci_device **curr = &s_pci_devices_head;
    while (*curr) {
        struct pci_device *p = *curr;
        if (dev->domain < p->domain) {
            break;
        } else if (dev->domain == p->domain) {
            if (dev->bus < p->bus) {
                break;
            } else if (dev->bus == p->bus) {
                if (dev->slot < p->slot) {
                    break;
                } else if (dev->slot == p->slot) {
                    if (dev->fn < p->fn) {
                        break;
                    } else if (dev->fn == p->fn) {
                        /* Deduplication: BDF already exists */
                        return -EEXIST;
                    }
                }
            }
        }
        curr = &(*curr)->next;
    }
    dev->next = *curr;
    *curr = dev;
    s_pci_device_count++;
    return 0;
}

static void clear_bar_slot(struct pci_device *pdev, uint8_t idx)
{
    pdev->bars[idx].kind = PCI_BAR_NONE;
    pdev->bars[idx].valid = false;
    pdev->bars[idx].prefetchable = false;
    pdev->bars[idx].address = 0;
    pdev->bars[idx].size = 0;
    pdev->bars[idx].bus_address = 0;
    pdev->bars[idx].translated = false;
    pdev->bars[idx].index = idx;
}

static int pci_decode_standard_bars(const struct pci_backend *backend,
                                    struct pci_device *pdev,
                                    uint8_t num_bars,
                                    enum pci_error_scope *scope)
{
    bool bad_bar = false;
    struct pci_bdf bdf = {
        .domain = pdev->domain,
        .bus = pdev->bus,
        .slot = pdev->slot,
        .fn = pdev->fn,
    };

    for (uint8_t bar_idx = 0; bar_idx < num_bars; bar_idx++) {
        uint32_t bar_val = 0;
        int rc = backend->read32(pdev->domain, pdev->bus, pdev->slot, pdev->fn,
                                 (uint16_t)(0x10U + bar_idx * 4U), &bar_val, scope);
        if (rc != 0) {
            if (*scope == PCI_ERROR_ROOT) {
                return rc;
            }
            bad_bar = true;
            break;
        }
        if (bar_val == 0) {
            clear_bar_slot(pdev, bar_idx);
            continue;
        }

        enum pci_bar_kind kind = PCI_BAR_NONE;
        uint8_t space = 0;
        uint64_t pci_addr = 0;
        bool is_64 = false;
        bool prefetchable = false;

        if (bar_val & 0x01U) {
            kind = PCI_BAR_IO;
            space = PCI_SPACE_IO;
            pci_addr = bar_val & ~0x03ULL;
        } else {
            uint8_t mem_type = (bar_val >> 1) & 0x03U;
            prefetchable = ((bar_val & 0x08U) != 0U);
            if (mem_type == 0x00U) {
                kind = PCI_BAR_MMIO32;
                space = PCI_SPACE_MMIO32;
                pci_addr = bar_val & ~0x0FULL;
            } else if (mem_type == 0x02U) {
                if ((uint8_t)(bar_idx + 1U) >= num_bars) {
                    bad_bar = true;
                    break;
                }
                uint32_t upper_val = 0;
                rc = backend->read32(pdev->domain, pdev->bus, pdev->slot, pdev->fn,
                                     (uint16_t)(0x10U + (bar_idx + 1U) * 4U), &upper_val, scope);
                if (rc != 0) {
                    if (*scope == PCI_ERROR_ROOT) {
                        return rc;
                    }
                    bad_bar = true;
                    break;
                }
                kind = PCI_BAR_MMIO64;
                space = PCI_SPACE_MMIO64;
                pci_addr = ((uint64_t)upper_val << 32) | (bar_val & ~0x0FULL);
                is_64 = true;
            } else {
                bad_bar = true;
                break;
            }
        }

        if (pci_addr == 0ULL && !backend->translate_resource) {
            clear_bar_slot(pdev, bar_idx);
            if (is_64) {
                clear_bar_slot(pdev, (uint8_t)(bar_idx + 1U));
                bar_idx++;
            }
            continue;
        }

        uint64_t bar_size = 0ULL;
        enum pci_error_scope bar_scope = PCI_ERROR_FUNCTION;
        int sz_rc = pci_probe_bar_size(backend, bdf, bar_idx, kind, &bar_size, &bar_scope);
        if (sz_rc == DEVICE_UNSAFE) {
            *scope = bar_scope;
            return DEVICE_UNSAFE;
        }
        if (sz_rc < 0) {
            if (bar_scope == PCI_ERROR_ROOT) {
                *scope = PCI_ERROR_ROOT;
                return sz_rc;
            }
            clear_bar_slot(pdev, bar_idx);
            if (is_64) {
                clear_bar_slot(pdev, (uint8_t)(bar_idx + 1U));
                bar_idx++;
            }
            bad_bar = true;
            continue;
        }

        if (bar_size == 0ULL && backend->prepared_bar_size) {
            bar_size = backend->prepared_bar_size(bdf, bar_idx, pci_addr);
        }

        if (bar_size > 0ULL && pci_addr > UINT64_MAX - bar_size) {
            clear_bar_slot(pdev, bar_idx);
            if (is_64) {
                clear_bar_slot(pdev, (uint8_t)(bar_idx + 1U));
                bar_idx++;
            }
            bad_bar = true;
            continue;
        }

        uint64_t cpu_addr = pci_addr;
        bool translated = false;
        if (backend->translate_resource) {
            int trc = backend->translate_resource(pdev->domain, space, pci_addr, bar_size, &cpu_addr);
            if (trc != 0 && kind == PCI_BAR_MMIO64 && pci_addr < 0x100000000ULL &&
                (bar_size == 0ULL || bar_size <= 0x100000000ULL - pci_addr)) {
                trc = backend->translate_resource(pdev->domain, PCI_SPACE_MMIO32, pci_addr, bar_size, &cpu_addr);
            }
            if (trc != 0) {
                clear_bar_slot(pdev, bar_idx);
                if (is_64) {
                    clear_bar_slot(pdev, (uint8_t)(bar_idx + 1U));
                    bar_idx++;
                }
                if (pci_addr == 0ULL) {
                    continue;
                }
                log_warn("pci: %lu:%lu:%lu.%lu BAR%u translate failed (addr=%lx rc=%d)\n",
                         (unsigned long)pdev->domain, (unsigned long)pdev->bus,
                         (unsigned long)pdev->slot, (unsigned long)pdev->fn,
                         (unsigned int)bar_idx, (unsigned long)pci_addr, trc);
                bad_bar = true;
                continue;
            }
            translated = true;
        }

        pdev->bars[bar_idx].kind = kind;
        pdev->bars[bar_idx].address = cpu_addr;
        pdev->bars[bar_idx].size = bar_size;
        pdev->bars[bar_idx].prefetchable = prefetchable;
        pdev->bars[bar_idx].bus_address = pci_addr;
        pdev->bars[bar_idx].translated = translated;
        pdev->bars[bar_idx].valid = true;
        pdev->bars[bar_idx].index = bar_idx;

        if (is_64) {
            /* Upper slot is not independently usable */
            pdev->bars[bar_idx + 1].kind = PCI_BAR_UPPER;
            pdev->bars[bar_idx + 1].address = cpu_addr;
            pdev->bars[bar_idx + 1].size = 0ULL;
            pdev->bars[bar_idx + 1].prefetchable = false;
            pdev->bars[bar_idx + 1].bus_address = pci_addr;
            pdev->bars[bar_idx + 1].translated = translated;
            pdev->bars[bar_idx + 1].valid = false;
            pdev->bars[bar_idx + 1].index = (uint8_t)(bar_idx + 1U);
            bar_idx++;
        }
    }

    if (bad_bar) {
        pdev->dev.state = DEV_FAILED;
        pdev->dev.last_error = -EINVAL;
        pdev->enum_error = true;
    }
    return 0;
}

static int scan_bus(const struct pci_backend *backend, uint16_t domain, uint8_t bus);

static int pci_scan_function(const struct pci_backend *backend, uint16_t domain, uint8_t bus,
                             uint8_t slot, uint8_t fn, bool *out_present)
{
    if (out_present) {
        *out_present = false;
    }

    enum pci_error_scope scope = PCI_ERROR_FUNCTION;
    uint32_t id_reg = 0;
    int rc = backend->read32(domain, bus, slot, fn, 0x00, &id_reg, &scope);
    if (rc != 0) {
        if (scope == PCI_ERROR_ROOT) {
            return rc;
        }
        /* Single function backend error */
        struct pci_device *pdev = (struct pci_device *)kmalloc(sizeof(struct pci_device));
        if (!pdev) {
            return -ENOMEM;
        }
        memset(pdev, 0, sizeof(*pdev));
        pdev->dev.id = device_alloc_id();
        snprintf(pdev->dev.name, sizeof(pdev->dev.name), "pci:%04x:%02x:%02x.%u", domain, bus, slot, fn);
        pdev->domain = domain;
        pdev->bus = bus;
        pdev->slot = slot;
        pdev->fn = fn;
        pdev->dev.state = DEV_FAILED;
        pdev->dev.last_error = rc;
        pdev->enum_error = true;
        if (insert_device_sorted(pdev) != 0) {
            kfree(pdev);
        }
        if (out_present) {
            *out_present = true;
        }
        return 0;
    }

    if (id_reg == 0xFFFFFFFFU || (id_reg & 0xFFFF) == 0xFFFF) {
        /* Device absent */
        return 0;
    }

    if (out_present) {
        *out_present = true;
    }

    uint16_t vendor = id_reg & 0xFFFF;
    uint16_t device = (id_reg >> 16) & 0xFFFF;

    /* Read class code and revision at 0x08 */
    uint32_t class_reg = 0;
    rc = backend->read32(domain, bus, slot, fn, 0x08, &class_reg, &scope);
    if (rc != 0) {
        if (scope == PCI_ERROR_ROOT) {
            return rc;
        }
        struct pci_device *pdev = (struct pci_device *)kmalloc(sizeof(struct pci_device));
        if (!pdev) {
            return -ENOMEM;
        }
        memset(pdev, 0, sizeof(*pdev));
        pdev->dev.id = device_alloc_id();
        snprintf(pdev->dev.name, sizeof(pdev->dev.name), "pci:%04x:%02x:%02x.%u", domain, bus, slot, fn);
        pdev->domain = domain;
        pdev->bus = bus;
        pdev->slot = slot;
        pdev->fn = fn;
        pdev->vendor = vendor;
        pdev->device = device;
        pdev->dev.state = DEV_FAILED;
        pdev->dev.last_error = rc;
        pdev->enum_error = true;
        if (insert_device_sorted(pdev) != 0) {
            kfree(pdev);
        }
        return 0;
    }
    uint32_t class_code = (class_reg >> 8) & 0xFFFFFF;

    /* Read header type at 0x0C */
    uint32_t hdr_reg = 0;
    rc = backend->read32(domain, bus, slot, fn, 0x0C, &hdr_reg, &scope);
    if (rc != 0) {
        if (scope == PCI_ERROR_ROOT) {
            return rc;
        }
        struct pci_device *pdev = (struct pci_device *)kmalloc(sizeof(struct pci_device));
        if (!pdev) {
            return -ENOMEM;
        }
        memset(pdev, 0, sizeof(*pdev));
        pdev->dev.id = device_alloc_id();
        snprintf(pdev->dev.name, sizeof(pdev->dev.name), "pci:%04x:%02x:%02x.%u", domain, bus, slot, fn);
        pdev->domain = domain;
        pdev->bus = bus;
        pdev->slot = slot;
        pdev->fn = fn;
        pdev->vendor = vendor;
        pdev->device = device;
        pdev->class_code = class_code;
        pdev->dev.state = DEV_FAILED;
        pdev->dev.last_error = rc;
        pdev->enum_error = true;
        if (insert_device_sorted(pdev) != 0) {
            kfree(pdev);
        }
        return 0;
    }
    uint8_t header_type = (hdr_reg >> 16) & 0xFF;

    struct pci_device *pdev = (struct pci_device *)kmalloc(sizeof(struct pci_device));
    if (!pdev) {
        return -ENOMEM;
    }
    memset(pdev, 0, sizeof(*pdev));
    pdev->dev.id = device_alloc_id();
    snprintf(pdev->dev.name, sizeof(pdev->dev.name), "pci:%04x:%02x:%02x.%u", domain, bus, slot, fn);
    pdev->domain = domain;
    pdev->bus = bus;
    pdev->slot = slot;
    pdev->fn = fn;
    pdev->vendor = vendor;
    pdev->device = device;
    pdev->class_code = class_code;
    pdev->dev.state = DEV_DISCOVERED;

    uint8_t hdr_layout = header_type & 0x7F;
    if (hdr_layout == 0) {
        /* Standard Type 0 header */
        uint32_t sub_reg = 0;
        if (backend->read32(domain, bus, slot, fn, 0x2C, &sub_reg, &scope) == 0) {
            pdev->subvendor = sub_reg & 0xFFFF;
            pdev->subdevice = (sub_reg >> 16) & 0xFFFF;
        }

        int bar_rc = pci_decode_standard_bars(backend, pdev, 6, &scope);
        if (bar_rc != 0) {
            kfree(pdev);
            return bar_rc;
        }
    } else if (hdr_layout == 1) {
        /* PCI-to-PCI Bridge: decode standard BAR0/BAR1 first */
        int bar_rc = pci_decode_standard_bars(backend, pdev, 2, &scope);
        if (bar_rc != 0) {
            kfree(pdev);
            return bar_rc;
        }
        uint32_t bus_reg = 0;
        if (backend->read32(domain, bus, slot, fn, 0x18, &bus_reg, &scope) != 0) {
            pdev->enum_error = true;
            pdev->dev.state = DEV_FAILED;
            pdev->dev.last_error = -EIO;
        } else {
            uint8_t secondary = (bus_reg >> 8) & 0xFF;
            uint8_t subordinate = (bus_reg >> 16) & 0xFF;
            bool bad_bridge = (secondary == 0 || secondary <= bus || secondary > subordinate);
            if (!bad_bridge && backend->bus_range) {
                uint8_t dom_start = 0;
                uint8_t dom_end = 255;
                if (backend->bus_range(domain, &dom_start, &dom_end) != 0 ||
                    secondary < dom_start || subordinate > dom_end) {
                    bad_bridge = true;
                }
            }
            if (bad_bridge) {
                /* Invalid bridge, isolate branch */
                log_warn("pci: %lu:%lu:%lu.%lu invalid bridge bus range sec=%u sub=%u\n",
                         (unsigned long)domain, (unsigned long)bus,
                         (unsigned long)slot, (unsigned long)fn,
                         (unsigned int)secondary, (unsigned int)subordinate);
                pdev->enum_error = true;
            } else {
                int ins_rc = insert_device_sorted(pdev);
                if (ins_rc != 0) {
                    kfree(pdev);
                    return ins_rc;
                }
                for (uint16_t b = secondary; b <= subordinate; b++) {
                    if (!bus_is_visited(domain, (uint8_t)b)) {
                        bus_mark_visited(domain, (uint8_t)b);
                        int b_rc = scan_bus(backend, domain, (uint8_t)b);
                        if (b_rc != 0) {
                            return b_rc;
                        }
                    }
                }
                return 0;
            }
        }
    }

    int ins_rc = insert_device_sorted(pdev);
    if (ins_rc != 0) {
        kfree(pdev);
        return ins_rc;
    }
    return 0;
}

static int scan_bus(const struct pci_backend *backend, uint16_t domain, uint8_t bus)
{
    for (uint8_t slot = 0; slot < 32; slot++) {
        bool fn0_present = false;
        int rc = pci_scan_function(backend, domain, bus, slot, 0, &fn0_present);
        if (rc != 0) {
            return rc;
        }
        /* When function 0 is present, scan functions 1..7 (supporting Q35 and multifunction devices) */
        if (fn0_present) {
            for (uint8_t fn = 1; fn < 8; fn++) {
                bool dummy_present = false;
                rc = pci_scan_function(backend, domain, bus, slot, fn, &dummy_present);
                if (rc != 0) {
                    return rc;
                }
            }
        }
    }
    return 0;
}

int pci_enumerate(void)
{
    if (s_pci_enumerated) {
        return 0;
    }

    const struct pci_backend *backend = arch_pci_backend();
    if (!backend) {
        return BUS_UNAVAILABLE;
    }

    if (!backend->roots || backend->root_count == 0) {
        s_pci_enumerated = true;
        return 0;
    }

    s_visited_domain_count = 0;

    for (unsigned int i = 0; i < backend->root_count; i++) {
        uint16_t domain = backend->roots[i].domain;
        uint8_t bus = backend->roots[i].bus;

        if (!bus_is_visited(domain, bus)) {
            bus_mark_visited(domain, bus);
            int rc = scan_bus(backend, domain, bus);
            if (rc != 0) {
                return rc;
            }
        }
    }

    s_pci_enumerated = true;
    return 0;
}

int pci_register_driver(const struct pci_driver *driver)
{
    if (!driver || !driver->name) {
        return -EINVAL;
    }

    for (struct pci_driver_entry *e = s_pci_drivers_head; e; e = e->next) {
        if (strcmp(e->driver->name, driver->name) == 0) {
            return -EEXIST;
        }
    }

    struct pci_driver_entry *entry = (struct pci_driver_entry *)kmalloc(sizeof(struct pci_driver_entry));
    if (!entry) {
        return -ENOMEM;
    }
    entry->driver = driver;
    entry->next = NULL;

    if (!s_pci_drivers_head) {
        s_pci_drivers_head = entry;
    } else {
        struct pci_driver_entry *tail = s_pci_drivers_head;
        while (tail->next) {
            tail = tail->next;
        }
        tail->next = entry;
    }

    return 0;
}

int pci_bind_all(void)
{
    if (!s_pci_enumerated) {
        return -EIO;
    }

    int fatal_result = 0;

    for (struct pci_device *pdev = s_pci_devices_head; pdev; pdev = pdev->next) {
        if (pdev->dev.state == DEV_BOUND || pdev->dev.state == DEV_FAILED || pdev->enum_error) {
            continue;
        }

        const struct pci_driver *best_driver = NULL;
        const struct pci_device_id *best_id = NULL;
        int best_rank = 0; /* 0 = none, 1 = exact, 2 = class */
        bool conflict = false;

        for (const struct pci_driver_entry *e = s_pci_drivers_head; e; e = e->next) {
            const struct pci_driver *drv = e->driver;
            const struct pci_device_id *id = pci_match_id(drv, pdev);
            if (!id) {
                continue;
            }

            int rank = (id->vendor != PCI_ID_ANY && id->device != PCI_ID_ANY) ? 1 : 2;
            if (best_rank == 0 || rank < best_rank) {
                best_driver = drv;
                best_id = id;
                best_rank = rank;
                conflict = false;
            } else if (rank == best_rank) {
                conflict = true;
            }
        }

        if (best_rank == 0) {
            pdev->dev.state = DEV_UNBOUND;
            pdev->driver = NULL;
            continue;
        }

        if (conflict) {
            pdev->dev.state = DEV_FAILED;
            pdev->dev.last_error = -EEXIST;
            pdev->driver = NULL;
            continue;
        }

        pdev->dev.state = DEV_PROBING;
        int rc = best_driver->probe ? best_driver->probe(pdev, best_id) : -ENODEV;
        if (rc == 0) {
            pdev->dev.state = DEV_BOUND;
            pdev->driver = best_driver;
            pdev->dev.last_error = 0;
        } else if (rc == -ENODEV) {
            pdev->dev.state = DEV_UNBOUND;
            pdev->driver = NULL;
            pdev->dev.last_error = -ENODEV;
        } else if (rc == DEVICE_UNSAFE) {
            pdev->dev.state = DEV_FAILED;
            pdev->driver = NULL;
            pdev->dev.last_error = DEVICE_UNSAFE;
            fatal_result = DEVICE_UNSAFE;
        } else {
            pdev->dev.state = DEV_FAILED;
            pdev->driver = NULL;
            pdev->dev.last_error = rc;
        }
    }

    return fatal_result;
}

unsigned int pci_device_count(void)
{
    return s_pci_device_count;
}

struct pci_device *pci_device_get(unsigned int index)
{
    struct pci_device *p = s_pci_devices_head;
    while (p && index > 0) {
        p = p->next;
        index--;
    }
    return p;
}

struct pci_device *pci_device_lookup(uint16_t domain, uint8_t bus, uint8_t slot, uint8_t fn)
{
    for (struct pci_device *p = s_pci_devices_head; p; p = p->next) {
        if (p->domain == domain && p->bus == bus && p->slot == slot && p->fn == fn) {
            return p;
        }
    }
    return NULL;
}

int pci_bar_window(const struct pci_device *pdev, unsigned int index, enum pci_bar_kind required,
                   uint64_t offset, uint64_t length, uint64_t *physical)
{
    if (!pdev || !physical || length == 0) {
        return -EINVAL;
    }
    if (index >= 6) {
        return -EINVAL;
    }
    if (required == PCI_BAR_NONE || required == PCI_BAR_UPPER) {
        return -EINVAL;
    }

    const struct pci_bar *bar = &pdev->bars[index];
    if (!bar->valid || bar->kind == PCI_BAR_NONE || bar->kind == PCI_BAR_UPPER) {
        return -EINVAL;
    }

    /* I/O and MMIO cannot be mixed */
    if (required == PCI_BAR_IO) {
        if (bar->kind != PCI_BAR_IO) {
            return -EINVAL;
        }
    } else if (required == PCI_BAR_MMIO32) {
        if (bar->kind != PCI_BAR_MMIO32 && bar->kind != PCI_BAR_MMIO64) {
            return -EINVAL;
        }
    } else if (required == PCI_BAR_MMIO64) {
        if (bar->kind != PCI_BAR_MMIO64 && bar->kind != PCI_BAR_MMIO32) {
            return -EINVAL;
        }
    } else {
        return -EINVAL;
    }

    /* Check integer overflow for offset + length using subtraction */
    if (offset > UINT64_MAX - length) {
        return -EINVAL;
    }
    uint64_t end_off = offset + length;

    /* Check BAR window bounds when size is known */
    if (bar->size > 0ULL && (offset > bar->size || length > bar->size - offset)) {
        return -EOVERFLOW;
    }

    /* Check integer overflow for bar->address + offset + length */
    if (bar->address > UINT64_MAX - end_off) {
        return -EINVAL;
    }

    if (required == PCI_BAR_MMIO32) {
        const uint64_t check_base = bar->translated ? bar->bus_address : bar->address;
        if (check_base > UINT64_MAX - end_off) {
            return -EINVAL;
        }
        if (check_base > 0x100000000ULL || end_off > 0x100000000ULL - check_base) {
            return -EOVERFLOW;
        }
    }

    *physical = bar->address + offset;
    return 0;
}

const char *pci_device_driver_name(const struct pci_device *pdev)
{
    if (!pdev || !pdev->driver || !pdev->driver->name) {
        return NULL;
    }
    return pdev->driver->name;
}

int pci_iomap_range(const struct pci_device *pdev, unsigned int index,
                    uint64_t offset, uint64_t length, void **out_virt)
{
    if (!out_virt) {
        return -EINVAL;
    }
    *out_virt = NULL;
    if (!pdev || length == 0 || index >= 6) {
        return -EINVAL;
    }

    const struct pci_bar *bar = &pdev->bars[index];
    if (!bar->valid ||
        (bar->kind != PCI_BAR_MMIO32 && bar->kind != PCI_BAR_MMIO64)) {
        return -EINVAL;
    }

    uint64_t cpu_phys = 0;
    int rc = pci_bar_window(pdev, index, bar->kind, offset, length, &cpu_phys);
    if (rc != 0) {
        return rc;
    }

    const struct pci_backend *backend = arch_pci_backend();
    if (!backend) {
        return BUS_UNAVAILABLE;
    }
    if (!backend->map_mmio) {
        return -ENOTSUP;
    }

    void *va = NULL;
    rc = backend->map_mmio(pdev->domain, cpu_phys, length, &va);
    if (rc != 0) {
        return rc;
    }
    *out_virt = va;
    return 0;
}

__attribute__((weak))
bool arch_pci_device_ready(const struct pci_device *pdev)
{
    (void)pdev;
    return true;
}

int pci_map_bar_mmio(const struct pci_device *pdev, unsigned int index,
                     uint64_t min_size, uint64_t *phys_out,
                     void **virt_out, uint64_t *len_out)
{
    if (!pdev || !virt_out || min_size == 0 || index >= 6) {
        return -EINVAL;
    }
    *virt_out = NULL;
    if (phys_out) {
        *phys_out = 0;
    }
    if (len_out) {
        *len_out = 0;
    }

    const struct pci_bar *bar = &pdev->bars[index];
    if (!bar->valid ||
        (bar->kind != PCI_BAR_MMIO32 && bar->kind != PCI_BAR_MMIO64)) {
        return -EINVAL;
    }

    uint64_t mmio_phys = bar->address;
    if (bar->size > 0) {
        int rc = pci_bar_window(pdev, index, bar->kind, 0, min_size, &mmio_phys);
        if (rc != 0) {
            return rc;
        }
    }

    const struct pci_backend *backend = arch_pci_backend();
    if (!backend) {
        return BUS_UNAVAILABLE;
    }

    void *va = NULL;
    if (backend->map_mmio) {
        int rc = backend->map_mmio(pdev->domain, mmio_phys, min_size, &va);
        if (rc != 0) {
            return rc;
        }
    } else {
#ifdef OS01_HOST_TEST
        va = (void *)(uintptr_t)mmio_phys;
#else
        return -ENOTSUP;
#endif
    }

    if (phys_out) {
        *phys_out = mmio_phys;
    }
    *virt_out = va;
    if (len_out) {
        *len_out = (bar->size >= min_size) ? bar->size : min_size;
    }
    return 0;
}

static inline uint16_t pci_config_limit(const struct pci_backend *backend)
{
    return (backend && backend->max_config_offset > 252U &&
            backend->max_config_offset <= 4092U)
               ? backend->max_config_offset
               : 252U;
}

int pci_config_read32(struct pci_device *pdev, uint16_t offset, uint32_t *out)
{
    if (!pdev || !out || (offset & 3U) != 0) {
        return -EINVAL;
    }
    const struct pci_backend *backend = arch_pci_backend();
    if (!backend || !backend->read32) {
        return BUS_UNAVAILABLE;
    }
    if (offset > pci_config_limit(backend)) {
        return -EINVAL;
    }
    enum pci_error_scope scope = PCI_ERROR_FUNCTION;
    return backend->read32(pdev->domain, pdev->bus, pdev->slot, pdev->fn, offset, out, &scope);
}

int pci_config_write32(struct pci_device *pdev, uint16_t offset, uint32_t value)
{
    if (!pdev || (offset & 3U) != 0) {
        return -EINVAL;
    }
    const struct pci_backend *backend = arch_pci_backend();
    if (!backend || !backend->write32) {
        return BUS_UNAVAILABLE;
    }
    if (offset > pci_config_limit(backend)) {
        return -EINVAL;
    }
    enum pci_error_scope scope = PCI_ERROR_FUNCTION;
    return backend->write32(pdev->domain, pdev->bus, pdev->slot, pdev->fn, offset, value, &scope);
}

int pci_set_bus_master(struct pci_device *pdev, bool enabled)
{
    if (!pdev) {
        return -EINVAL;
    }
    uint32_t reg = 0;
    int rc = pci_config_read32(pdev, 0x04, &reg);
    if (rc != 0) {
        return rc;
    }
    if (enabled) {
        reg |= (1U << 2);
    } else {
        reg &= ~(1U << 2);
    }
    return pci_config_write32(pdev, 0x04, reg);
}

int pci_set_decode(struct pci_device *pdev, bool io, bool mmio)
{
    if (!pdev) {
        return -EINVAL;
    }
    uint32_t reg = 0;
    int rc = pci_config_read32(pdev, 0x04, &reg);
    if (rc != 0) {
        return rc;
    }
    if (io) {
        reg |= (1U << 0);
    } else {
        reg &= ~(1U << 0);
    }
    if (mmio) {
        reg |= (1U << 1);
    } else {
        reg &= ~(1U << 1);
    }
    return pci_config_write32(pdev, 0x04, reg);
}

int pci_set_intx(struct pci_device *pdev, bool enabled)
{
    if (!pdev) {
        return -EINVAL;
    }
    uint32_t reg = 0;
    int rc = pci_config_read32(pdev, 0x04, &reg);
    if (rc != 0) {
        return rc;
    }
    if (enabled) {
        reg &= ~(1U << 10);
    } else {
        reg |= (1U << 10);
    }
    return pci_config_write32(pdev, 0x04, reg);
}

int pci_route_gsi(struct pci_device *pdev, uint32_t *out)
{
    if (!pdev || !out) {
        return -EINVAL;
    }
    const struct pci_backend *backend = arch_pci_backend();
    if (!backend || !backend->route_gsi) {
        return BUS_UNAVAILABLE;
    }
    return backend->route_gsi(pdev, out);
}

static int pci_msix_find_table(struct pci_device *pdev, uint8_t *out_cap_ptr,
                               uint32_t *out_cap_dword, uint64_t *out_table_phys)
{
    if (!pdev) {
        return -EINVAL;
    }

    uint32_t cmd_status = 0;
    int rc = pci_config_read32(pdev, 0x04, &cmd_status);
    if (rc != 0) {
        return rc;
    }
    if (!(cmd_status & (1U << 20))) {
        return -ENOTSUP;
    }

    uint32_t cap_ptr_reg = 0;
    rc = pci_config_read32(pdev, 0x34, &cap_ptr_reg);
    if (rc != 0) {
        return rc;
    }
    uint8_t cap_ptr = (uint8_t)(cap_ptr_reg & 0xFF);

    bool visited[256] = {0};
    unsigned int steps = 0;
    uint8_t msix_cap_ptr = 0;
    uint32_t msix_dword = 0;

    while (cap_ptr != 0) {
        if (cap_ptr < 0x40 || (cap_ptr & 3) != 0 || cap_ptr > 0xFC) {
            return -EINVAL;
        }
        if (visited[cap_ptr]) {
            return -ELOOP;
        }
        visited[cap_ptr] = true;
        if (++steps > 48) {
            return -ELOOP;
        }

        uint32_t dword = 0;
        rc = pci_config_read32(pdev, cap_ptr, &dword);
        if (rc != 0) {
            return rc;
        }

        uint8_t cap_id = (uint8_t)(dword & 0xFF);
        if (cap_id == 0x11) {
            msix_cap_ptr = cap_ptr;
            msix_dword = dword;
            break;
        }
        cap_ptr = (uint8_t)((dword >> 8) & 0xFF);
    }

    if (msix_cap_ptr == 0) {
        return -ENOTSUP;
    }

    uint32_t table_reg = 0;
    rc = pci_config_read32(pdev, msix_cap_ptr + 4, &table_reg);
    if (rc != 0) {
        return rc;
    }

    uint8_t bir = (uint8_t)(table_reg & 0x07);
    uint32_t tbl_off = table_reg & ~0x07U;

    if (bir >= 6) {
        return -EINVAL;
    }

    uint64_t table_phys = 0;
    rc = pci_bar_window(pdev, bir, pdev->bars[bir].kind, tbl_off, 16, &table_phys);
    if (rc != 0) {
        return rc;
    }
    if (pdev->bars[bir].kind != PCI_BAR_MMIO32 && pdev->bars[bir].kind != PCI_BAR_MMIO64) {
        return -EINVAL;
    }

    if (out_cap_ptr) *out_cap_ptr = msix_cap_ptr;
    if (out_cap_dword) *out_cap_dword = msix_dword;
    if (out_table_phys) *out_table_phys = table_phys;
    return 0;
}

int pci_msix_prepare(struct pci_device *pdev, uint8_t vector)
{
    uint8_t msix_cap_ptr = 0;
    uint32_t msix_dword = 0;
    uint64_t table_phys = 0;

    int rc = pci_msix_find_table(pdev, &msix_cap_ptr, &msix_dword, &table_phys);
    if (rc != 0) {
        return rc;
    }

    void *table_virt = NULL;
    rc = arch_pci_msix_map(pdev, table_phys, &table_virt);
    if (rc != 0 || !table_virt) {
        return (rc != 0) ? rc : -ENOMEM;
    }

    volatile uint32_t *entry = (volatile uint32_t *)table_virt;
    uint32_t msi_addr = arch_pci_msi_address(pdev);
    entry[0] = msi_addr;
    entry[1] = 0;
    entry[2] = (uint32_t)vector;
    entry[3] = 1; /* Keep masked */

    arch_pci_msix_unmap(pdev, table_virt);

    msix_dword |= 0x80000000U;
    return pci_config_write32(pdev, msix_cap_ptr, msix_dword);
}

int pci_msix_unmask(struct pci_device *pdev)
{
    uint8_t msix_cap_ptr = 0;
    uint32_t msix_dword = 0;
    uint64_t table_phys = 0;

    int rc = pci_msix_find_table(pdev, &msix_cap_ptr, &msix_dword, &table_phys);
    if (rc != 0) {
        return rc;
    }

    void *table_virt = NULL;
    rc = arch_pci_msix_map(pdev, table_phys, &table_virt);
    if (rc != 0 || !table_virt) {
        return (rc != 0) ? rc : -ENOMEM;
    }

    volatile uint32_t *entry = (volatile uint32_t *)table_virt;
    entry[3] = 0; /* Unmask vector */

    arch_pci_msix_unmap(pdev, table_virt);
    return 0;
}

int pci_msix_enable(struct pci_device *pdev, uint8_t vector)
{
    int rc = pci_msix_prepare(pdev, vector);
    if (rc != 0) {
        return rc;
    }
    return pci_msix_unmask(pdev);
}

int pci_interrupts_disable(struct pci_device *pdev)
{
    if (!pdev) {
        return -EINVAL;
    }

    pci_free_irq_vectors(pdev);

    uint32_t cmd_status = 0;
    int rc = pci_config_read32(pdev, 0x04, &cmd_status);
    if (rc != 0) {
        return rc;
    }

    if (cmd_status & (1U << 20)) {
        uint32_t cap_ptr_reg = 0;
        rc = pci_config_read32(pdev, 0x34, &cap_ptr_reg);
        if (rc != 0) {
            return rc;
        }
        uint8_t cap_ptr = (uint8_t)(cap_ptr_reg & 0xFF);

        bool visited[256] = {0};
        unsigned int steps = 0;

        while (cap_ptr != 0) {
            if (cap_ptr < 0x40 || (cap_ptr & 3) != 0 || cap_ptr > 0xFC) {
                return -EINVAL;
            }
            if (visited[cap_ptr]) {
                return -ELOOP;
            }
            visited[cap_ptr] = true;
            if (++steps > 48) {
                return -ELOOP;
            }

            uint32_t dword = 0;
            rc = pci_config_read32(pdev, cap_ptr, &dword);
            if (rc != 0) {
                return rc;
            }

            uint8_t cap_id = (uint8_t)(dword & 0xFF);
            if (cap_id == 0x05) {
                if (dword & (1U << 16)) {
                    dword &= ~(1U << 16);
                    rc = pci_config_write32(pdev, cap_ptr, dword);
                    if (rc != 0) {
                        return rc;
                    }
                }
            } else if (cap_id == 0x11) {
                if (dword & (1U << 31)) {
                    dword &= ~(1U << 31);
                    rc = pci_config_write32(pdev, cap_ptr, dword);
                    if (rc != 0) {
                        return rc;
                    }
                }
            }
            cap_ptr = (uint8_t)((dword >> 8) & 0xFF);
        }
    }

    return pci_set_intx(pdev, false);
}

#ifdef OS01_HOST_TEST
void pci_core_reset_for_test(void)
{
    struct pci_device *p = s_pci_devices_head;
    while (p) {
        struct pci_device *next = p->next;
        kfree(p);
        p = next;
    }
    s_pci_devices_head = NULL;
    s_pci_device_count = 0;

    struct pci_driver_entry *e = s_pci_drivers_head;
    while (e) {
        struct pci_driver_entry *next = e->next;
        kfree(e);
        e = next;
    }
    s_pci_drivers_head = NULL;
    s_pci_enumerated = false;
    s_visited_domain_count = 0;
}

/* ── Test-only hooks (Task 9) ──────────────────────────────────── */
/* Weak definition of the observation counter — kernel/net/lwip.c
 * provides a strong definition when that translation unit is linked
 * (lwIP stack tests).  Bare PCI tests link only pci_core.o and pick
 * up this weak symbol, so the link succeeds without dragging in
 * kernel/net/lwip.c's lwIP dependency graph. */
__attribute__((weak)) int fake_pci_drivers_count = 0;

/* Count entries currently registered in the runtime driver list
 * (s_pci_drivers_head).  Reflects how many drivers pci_register_driver()
 * has accepted — i.e. how many NICs the boot coordinator would bind.
 * For the .pci_drivers-section counting invariant (compile-time
 * "exactly two drivers emit PCI_DRIVER_DECLARE"), the production
 * linker script is the canonical source; host tests instead verify
 * the registry path by calling pci_register_driver() directly. */
int fake_pci_drivers_count_for_test(void)
{
    int n = 0;
    struct pci_driver_entry *e = s_pci_drivers_head;
    while (e) {
        n++;
        e = e->next;
    }
    fake_pci_drivers_count = n;
    return n;
}
#endif
