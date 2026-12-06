#include <arch/x86_64/apic.h>
#include <memory/memory.h>
#include <memory/pmm.h>
#include <memory/slab.h>
#include <memory/vmm.h>
#include <arch/x86_64/pte.h>   // PAGE_* x86 hardware PTE bits (Task 14 split)
#include <core/debug.h>
#include <errno.h>
#include <stdint.h>
#include <string.h>
#include <arch/x86_64/vmm.h>

#ifdef OS01_HOST_TEST
#undef Phy_To_Virt
#define Phy_To_Virt(addr) ((void *)(uintptr_t)(addr))
#endif

// ──────────────────────────────────────────────
//  ACPI structures (packed — these come from firmware)
// ──────────────────────────────────────────────

// RSDP: Root System Description Pointer
struct RSDP {
    char     Signature[8];   // "RSD PTR "
    uint8_t  Checksum;
    char     OEMID[6];
    uint8_t  Revision;
    uint32_t RsdtAddress;
    // If Revision >= 2:
    uint32_t Length;
    uint64_t XsdtAddress;
    uint8_t  ExtendedChecksum;
    uint8_t  Reserved[3];
} __attribute__((packed));

// SDT: System Description Table header (common to RSDT/XSDT/MADT/etc.)
struct SDT_HEADER {
    char     Signature[4];
    uint32_t Length;
    uint8_t  Revision;
    uint8_t  Checksum;
    char     OEMID[6];
    char     OEMTableID[8];
    uint32_t OEMRevision;
    uint32_t CreatorID;
    uint32_t CreatorRevision;
} __attribute__((packed));

// MADT entry header
struct MADT_ENTRY {
    uint8_t type;
    uint8_t length;
} __attribute__((packed));

// MADT type 0: Processor Local APIC
struct MADT_LAPIC {
    uint8_t  type;
    uint8_t  length;
    uint8_t  acpi_processor_id;
    uint8_t  apic_id;
    uint32_t flags;
} __attribute__((packed));

// MADT type 1: I/O APIC
struct MADT_IOAPIC {
    uint8_t  type;
    uint8_t  length;
    uint8_t  ioapic_id;
    uint8_t  reserved;
    uint32_t ioapic_address;
    uint32_t global_system_interrupt_base;
} __attribute__((packed));

// MADT type 2: Interrupt Source Override
struct MADT_ISO {
    uint8_t  type;
    uint8_t  length;
    uint8_t  bus_source;
    uint8_t  irq_source;
    uint32_t global_system_interrupt;
    uint16_t flags;
} __attribute__((packed));

// MADT type 4: Local APIC NMI
struct MADT_NMI {
    uint8_t  type;
    uint8_t  length;
    uint8_t  acpi_processor_id;
    uint16_t flags;
    uint8_t  lint;
} __attribute__((packed));

// MADT type 9: Processor Local x2APIC (ACPI 5.0+)
struct MADT_X2APIC {
    uint8_t  type;
    uint8_t  length;
    uint16_t reserved;
    uint32_t x2apic_id;          // 32-bit APIC ID
    uint32_t flags;
    uint32_t acpi_processor_id;  // 32-bit ACPI processor UID
} __attribute__((packed));

// Wrapper for the MADT (SDT header + MADT-specific fields)
struct MADT_HEADER {
    struct SDT_HEADER sdt;
    uint32_t LocalApicAddress;   // typically 0xFEE00000
    uint32_t Flags;              // bit 0 = PC-AT dual 8259 (PIC present)
    // Followed by variable-length MADT entries...
} __attribute__((packed));

// ──────────────────────────────────────────────
//  Global APIC info populated by ACPI parsing
// ──────────────────────────────────────────────

apic_info_t apic_info;

// MADT Flags stored during parsing (for trigger mode decisions)
static uint32_t madt_flags = 0;

// ──────────────────────────────────────────────
//  Helpers
// ──────────────────────────────────────────────

// Verify SDT checksum (all bytes sum to 0)
static int sdt_checksum_valid(void *table, uint32_t length)
{
    uint8_t sum = 0;
    uint8_t *p = (uint8_t *)table;
    for (uint32_t i = 0; i < length; i++)
        sum += p[i];
    return sum == 0;
}

// Ensure a physical address is mapped with 2MB MMIO page
// Falls within the first 32MB identity map (no-op), otherwise maps explicitly.
static void ensure_mapped(uint64_t phys_addr)
{
    uint64_t base = phys_addr & PAGE_2M_MASK;
    // The initial page tables map physical 0-32MB via both identity and
    // higher-half.  For anything above 32MB, explicitly request an MMIO
    // mapping so Phy_To_Virt() works.
    if (base >= 32UL * 1024 * 1024) {
        uintptr_t virt = (uintptr_t)Phy_To_Virt(base);
        // Check if already mapped (non-zero PDE entry)
        // We just call x86_vmm_map_2m unconditionally; it's idempotent for the
        // same physical->virtual mapping since get_next_level reuses existing
        // table entries.
        x86_vmm_map_2m(kernel_map, base, virt, PAGE_KERNEL_PMD_NOCACHE);
    }
}

// ──────────────────────────────────────────────
//  MADT parser
// ──────────────────────────────────────────────

bool madt_lapic_bootable(uint32_t flags)
{
    return (flags & 1u) != 0;
}

static void madt_reset_dynamic_tables(void)
{
    if (apic_info.lapics) {
        kfree(apic_info.lapics);
        apic_info.lapics = NULL;
    }
    if (apic_info.nmis) {
        kfree(apic_info.nmis);
        apic_info.nmis = NULL;
    }
    apic_info.lapic_count = 0;
    apic_info.nmi_count = 0;
    apic_info.ioapic_count = 0;
    apic_info.iso_count = 0;
}

static int madt_add_lapic(uint32_t apic_id, uint32_t acpi_id, uint32_t flags)
{
    for (uint32_t i = 0; i < apic_info.lapic_count; i++) {
        if (apic_info.lapics[i].apic_id == apic_id) {
            debug_irq("APIC:   duplicate APIC id=%u, rejecting MADT\n", apic_id);
            return -EINVAL;
        }
    }
    apic_info.lapics[apic_info.lapic_count].apic_id = apic_id;
    apic_info.lapics[apic_info.lapic_count].acpi_id = acpi_id;
    apic_info.lapics[apic_info.lapic_count].flags   = flags;
    apic_info.lapic_count++;
    return 0;
}

static int parse_madt(struct MADT_HEADER *madt)
{
    if (!madt || madt->sdt.Length < sizeof(struct MADT_HEADER))
        return -EINVAL;

    madt_reset_dynamic_tables();
    apic_info.lapic_base = madt->LocalApicAddress;
    madt_flags = madt->Flags;  // cache for apic_madt_flags()
    uint32_t table_length = madt->sdt.Length;
    uint8_t *start = (uint8_t *)madt + sizeof(struct MADT_HEADER);
    uint8_t *end = (uint8_t *)madt + table_length;

    debug_irq("APIC: MADT at %p, length=%u, LAPIC base=%#010lx, flags=%#x\n",
                  madt, table_length, apic_info.lapic_base, madt->Flags);

    /* Pass 1: validate record bounds, addressability, and count dynamic entries. */
    uint32_t lapic_total = 0;
    uint32_t nmi_total = 0;
    uint8_t *ptr = start;

    while (ptr < end) {
        if ((size_t)(end - ptr) < sizeof(struct MADT_ENTRY))
            return -EINVAL;
        struct MADT_ENTRY *entry = (struct MADT_ENTRY *)ptr;
        if (entry->length < sizeof(struct MADT_ENTRY) || (size_t)(end - ptr) < entry->length)
            return -EINVAL;

        switch (entry->type) {
        case MADT_TYPE_LAPIC: {
            if (entry->length < sizeof(struct MADT_LAPIC))
                return -EINVAL;
            struct MADT_LAPIC *lapic = (struct MADT_LAPIC *)ptr;
            if (!madt_lapic_bootable(lapic->flags)) {
                if (lapic->flags & 2u) {
                    debug_irq("APIC:   LAPIC id=%u Online-Capable only, skipping\n",
                              lapic->apic_id);
                }
                break;
            }
            if (lapic->apic_id >= 0xFFu) {
                debug_irq("APIC:   LAPIC id=%u unaddressable (>= 0xFF)\n",
                          lapic->apic_id);
                return -EINVAL;
            }
            lapic_total++;
            break;
        }
        case MADT_TYPE_IOAPIC:
            if (entry->length < sizeof(struct MADT_IOAPIC))
                return -EINVAL;
            break;
        case MADT_TYPE_ISO:
            if (entry->length < sizeof(struct MADT_ISO))
                return -EINVAL;
            break;
        case MADT_TYPE_NMI:
            if (entry->length < sizeof(struct MADT_NMI))
                return -EINVAL;
            nmi_total++;
            break;
        case MADT_TYPE_X2APIC: {
            if (entry->length < sizeof(struct MADT_X2APIC))
                return -EINVAL;
            struct MADT_X2APIC *x2 = (struct MADT_X2APIC *)ptr;
            if (!madt_lapic_bootable(x2->flags)) {
                if (x2->flags & 2u) {
                    debug_irq("APIC:   x2APIC id=%u Online-Capable only, skipping\n",
                              x2->x2apic_id);
                }
                break;
            }
            if (x2->x2apic_id >= 0xFFu) {
                debug_irq("APIC:   x2APIC id=%u unaddressable (>= 0xFF)\n",
                          x2->x2apic_id);
                return -EINVAL;
            }
            lapic_total++;
            break;
        }
        default:
            break;
        }

        ptr += entry->length;
    }

    if (lapic_total > 0) {
        apic_info.lapics = kzalloc((size_t)lapic_total * sizeof(lapic_entry_t));
        if (!apic_info.lapics) {
            madt_reset_dynamic_tables();
            return -ENOMEM;
        }
    }
    if (nmi_total > 0) {
        apic_info.nmis = kzalloc((size_t)nmi_total * sizeof(lapic_nmi_t));
        if (!apic_info.nmis) {
            madt_reset_dynamic_tables();
            return -ENOMEM;
        }
    }

    /* Pass 2: populate dynamic tables in firmware order and reject duplicate IDs. */
    ptr = start;
    while (ptr < end) {
        struct MADT_ENTRY *entry = (struct MADT_ENTRY *)ptr;

        switch (entry->type) {

        case MADT_TYPE_LAPIC: {
            struct MADT_LAPIC *lapic = (struct MADT_LAPIC *)ptr;
            if (!madt_lapic_bootable(lapic->flags))
                break;
            if (madt_add_lapic(lapic->apic_id, lapic->acpi_processor_id,
                               lapic->flags) < 0) {
                madt_reset_dynamic_tables();
                return -EINVAL;
            }
            debug_irq("APIC:   LAPIC id=%u acpi=%u flags=%#x\n",
                      lapic->apic_id, lapic->acpi_processor_id, lapic->flags);
            break;
        }

        case MADT_TYPE_IOAPIC: {
            struct MADT_IOAPIC *ioapic = (struct MADT_IOAPIC *)ptr;
            if (apic_info.ioapic_count >= MAX_IOAPICS) {
                debug_irq("APIC: excess I/O APIC (> %d)\n", MAX_IOAPICS);
                madt_reset_dynamic_tables();
                return -E2BIG;
            }
            for (uint32_t i = 0; i < apic_info.ioapic_count; i++) {
                if (apic_info.ioapics[i].apic_id == ioapic->ioapic_id) {
                    madt_reset_dynamic_tables();
                    return -EINVAL;
                }
            }
            apic_info.ioapics[apic_info.ioapic_count].apic_id   = ioapic->ioapic_id;
            apic_info.ioapics[apic_info.ioapic_count].mmio_base = ioapic->ioapic_address;
            apic_info.ioapics[apic_info.ioapic_count].gsi_base  = ioapic->global_system_interrupt_base;
            debug_irq("APIC:   IOAPIC id=%u addr=%#010x gsi_base=%u\n",
                          ioapic->ioapic_id, ioapic->ioapic_address,
                          ioapic->global_system_interrupt_base);
            apic_info.ioapic_count++;
            break;
        }

        case MADT_TYPE_ISO: {
            struct MADT_ISO *iso = (struct MADT_ISO *)ptr;
            if (apic_info.iso_count < MAX_ISO_OVERRIDES) {
                apic_info.isos[apic_info.iso_count].bus_source = iso->bus_source;
                apic_info.isos[apic_info.iso_count].irq_source = iso->irq_source;
                apic_info.isos[apic_info.iso_count].gsi        = iso->global_system_interrupt;
                apic_info.isos[apic_info.iso_count].flags      = iso->flags;
                debug_irq("APIC:   ISO bus=%u irq=%u → GSI=%u flags=%#x\n",
                              iso->bus_source, iso->irq_source,
                              iso->global_system_interrupt, iso->flags);
                apic_info.iso_count++;
            }
            break;
        }

        case MADT_TYPE_NMI: {
            struct MADT_NMI *nmi = (struct MADT_NMI *)ptr;
            apic_info.nmis[apic_info.nmi_count++] = (lapic_nmi_t){
                .acpi_id = nmi->acpi_processor_id,
                .lint = nmi->lint,
                .flags = nmi->flags,
                .wildcard = (nmi->acpi_processor_id == 0xFFu),
            };
            debug_irq("APIC:   NMI acpi_processor=%u lint=%u flags=%#x\n",
                      nmi->acpi_processor_id, nmi->lint, nmi->flags);
            break;
        }

        case MADT_TYPE_X2APIC: {
            struct MADT_X2APIC *x2 = (struct MADT_X2APIC *)ptr;
            if (!madt_lapic_bootable(x2->flags))
                break;
            if (madt_add_lapic(x2->x2apic_id, x2->acpi_processor_id,
                               x2->flags) < 0) {
                madt_reset_dynamic_tables();
                return -EINVAL;
            }
            debug_irq("APIC:   x2APIC id=%u acpi=%u flags=%#x\n",
                      x2->x2apic_id, x2->acpi_processor_id, x2->flags);
            break;
        }

        default:
            debug_irq("APIC:   Unknown MADT entry type=%u len=%u\n",
                          entry->type, entry->length);
            break;
        }

        ptr += entry->length;
    }
    return 0;
}

// ──────────────────────────────────────────────
//  Public API: parse ACPI tables from RSDP
// ──────────────────────────────────────────────

int acpi_parse(uint64_t rsdp_phys)
{
    if (!rsdp_phys) {
        debug_irq("APIC: RSDP is NULL — no ACPI tables available\n");
        return 0;
    }

    // Map the RSDP's 2MB region
    ensure_mapped(rsdp_phys);

    struct RSDP *rsdp = (struct RSDP *)Phy_To_Virt(rsdp_phys);

    // Validate signature
    if (memcmp(rsdp->Signature, "RSD PTR ", 8) != 0) {
        debug_irq("APIC: RSDP signature mismatch\n");
        return 0;
    }

    // Validate checksum
    if (!sdt_checksum_valid(rsdp, 20)) {
        debug_irq("APIC: RSDP checksum invalid\n");
        return 0;
    }

    debug_irq("APIC: RSDP found, Revision=%u\n", rsdp->Revision);

    // Prefer XSDT (64-bit pointers) when available, otherwise RSDT (32-bit)
    uint64_t sdt_phys;
    int use_xsdt = 0;

    if (rsdp->Revision >= 2 && rsdp->XsdtAddress != 0) {
        sdt_phys  = rsdp->XsdtAddress;
        use_xsdt  = 1;
    } else {
        sdt_phys  = rsdp->RsdtAddress;
    }

    // Map the SDT region
    ensure_mapped(sdt_phys);

    struct SDT_HEADER *sdt = (struct SDT_HEADER *)Phy_To_Virt(sdt_phys);

    if (!sdt_checksum_valid(sdt, sdt->Length)) {
        debug_irq("APIC: %s checksum invalid\n", use_xsdt ? "XSDT" : "RSDT");
        return 0;
    }

    // Count entry pointers
    uint32_t entry_count = (sdt->Length - sizeof(struct SDT_HEADER))
                           / (use_xsdt ? 8 : 4);

    debug_irq("APIC: %s at %p, %u entries\n",
                  use_xsdt ? "XSDT" : "RSDT", sdt, entry_count);

    // Walk entries looking for MADT and FADT
    for (uint32_t i = 0; i < entry_count; i++) {
        uint64_t entry_phys;

        if (use_xsdt) {
            uint64_t *xsdt_entries = (uint64_t *)((uint8_t *)sdt + sizeof(struct SDT_HEADER));
            entry_phys = xsdt_entries[i];
        } else {
            uint32_t *rsdt_entries = (uint32_t *)((uint8_t *)sdt + sizeof(struct SDT_HEADER));
            entry_phys = rsdt_entries[i];
        }

        ensure_mapped(entry_phys);

        struct SDT_HEADER *table = (struct SDT_HEADER *)Phy_To_Virt(entry_phys);

        // Verify checksum before accessing Length
        if (!sdt_checksum_valid(table, table->Length)) {
            debug_irq("APIC:   table at %p checksum invalid, skipping\n", table);
            continue;
        }

        if (memcmp(table->Signature, "APIC", 4) == 0) {
            int madt_rc = parse_madt((struct MADT_HEADER *)table);
            if (madt_rc < 0)
                return madt_rc;
        } else if (memcmp(table->Signature, "FACP", 4) == 0) {
            // FADT: store PM1a Control port for ACPI shutdown
            // PM1a_CNT_BLK is at offset 64 in the FADT (v1+)
            uint32_t pm1a = *(uint32_t *)((uint8_t *)table + 64);
            if (pm1a) {
                apic_info.pm1a_port = (uint16_t)(pm1a & 0xFFFF);
                debug_irq("APIC: FADT PM1a_CNT_BLK=%#x (port=%#x)\n",
                              pm1a, (unsigned)apic_info.pm1a_port);
            }
        }
    }

    if (apic_info.lapic_count == 0) {
        debug_irq("APIC: MADT not found — no LAPIC data\n");
        return 0;
    }
    return 1;
}

// ──────────────────────────────────────────────
//  ISO lookup: ISA IRQ → GSI (with overrides)
// ──────────────────────────────────────────────

uint32_t isa_irq_to_gsi(uint8_t isa_irq)
{
    // Check for ISO overrides
    for (uint32_t i = 0; i < apic_info.iso_count; i++) {
        if (apic_info.isos[i].irq_source == isa_irq)
            return apic_info.isos[i].gsi;
    }
    // Default: ISA IRQ N → GSI N
    return isa_irq;
}

// ──────────────────────────────────────────────
//  MADT Flags accessor
// ──────────────────────────────────────────────

uint32_t apic_madt_flags(void)
{
    return madt_flags;
}

// ──────────────────────────────────────────────
//  Trigger mode recommendation for a GSI
// ──────────────────────────────────────────────

uint8_t irq_trigger_for_gsi(uint32_t gsi)
{
    // 1. Check ISO overrides first (highest priority)
    for (uint32_t i = 0; i < apic_info.iso_count; i++) {
        if (apic_info.isos[i].gsi == gsi) {
            uint8_t trig = apic_info.isos[i].flags & ISO_TRIGGER_MASK;
            if (trig == ISO_TRIGGER_EDGE || trig == ISO_TRIGGER_LEVEL)
                return trig;
            // ISO_TRIGGER_CONF_BUS → fall through to defaults
            break;
        }
    }

    // 2. GSI-range defaults
    if (gsi < 16) {
        // ISA IRQs: edge-triggered (ISA bus convention).
        // Exception: serial IRQ4 — the UART asserts its line until
        // the RX FIFO is drained, requiring level-triggered mode.
        if (gsi == 4)
            return ISO_TRIGGER_LEVEL;
        return ISO_TRIGGER_EDGE;
    }

    // PCI INTx (GSI 16+): level-triggered active-low per PCI spec §6.2.4
    return ISO_TRIGGER_LEVEL;
}
