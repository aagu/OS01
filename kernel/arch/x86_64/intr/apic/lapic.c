#include <arch/x86_64/apic.h>
#include <memory/memory.h>
#include <memory/pmm.h>
#include <memory/vmm.h>
#include <arch/x86_64/pte.h>   // PAGE_* x86 hardware PTE bits (Task 14 split)
#include <core/debug.h>
#include <arch/x86_64/msr.h>
#include <arch/x86_64/cpuid.h>
#include <arch/x86_64/gate.h>
#include <arch/irq.h>
#include <arch/x86_64/port_io.h>
#include <arch/thread.h>
#include <errno.h>
#include <stdint.h>
#include <arch/x86_64/vmm.h>

#ifdef OS01_HOST_TEST
#undef Phy_To_Virt
#define Phy_To_Virt(addr) ((void *)(uintptr_t)(addr))
#endif

// ──────────────────────────────────────────────
//  Internal state
// ──────────────────────────────────────────────

static int lapic_ready = 0;

// Forward declarations from sibling compilation units
extern int ioapic_init(void);

// ──────────────────────────────────────────────
//  LAPIC MMIO register access
//  Assumes the LAPIC base has been mapped at Phy_To_Virt(base).
//  Registers are 32-bit, 128-bit (16-byte) aligned.
// ──────────────────────────────────────────────

uint32_t lapic_read(uint32_t offset)
{
    volatile uint32_t *reg = (volatile uint32_t *)Phy_To_Virt(apic_info.lapic_base + offset);
    return *reg;
}

void lapic_write(uint32_t offset, uint32_t value)
{
    volatile uint32_t *reg = (volatile uint32_t *)Phy_To_Virt(apic_info.lapic_base + offset);
    *reg = value;
}

// ──────────────────────────────────────────────
//  EOI — signal end-of-interrupt to LAPIC
// ──────────────────────────────────────────────

uint32_t g_lapic_eoi_count = 0;

void lapic_eoi(void)
{
    g_lapic_eoi_count++;
    lapic_write(LAPIC_EOI, 0);
}

// ──────────────────────────────────────────────
//  Spurious interrupt stub
//  LAPIC may deliver spurious interrupts — no
//  EOI needed, just return via iretq.  Must be
//  raw assembly because set_intr_gate puts the
//  address directly in the IDT: a bare C function
//  would return via `ret` and leak CS+RFLAGS on
//  the stack (16 bytes per occurrence).
// ──────────────────────────────────────────────

extern void lapic_spurious_stub(void);

__asm__(
    ".globl lapic_spurious_stub\n\t"
    "lapic_spurious_stub:\n\t"
    "pushq $0\n\t"
    INTR_SAVE_ALL
    "movq %rsp, %rdi\n\t"
    "movq $0xff, %rsi\n\t"
    /* Align the C call independently of the interrupted RSP. Keep the
     * saved frame pointer in a callee-saved register; RESTORE_ALL will
     * restore its interrupted value from that frame. */
    "movq %rsp, %rbx\n\t"
    "andq $-16, %rsp\n\t"
    "call x86_irq_entry\n\t"
    "movq %rbx, %rsp\n\t"
    "jmp x86_intr_restore_only\n\t"
);

// ──────────────────────────────────────────────
//  Initialization
// ──────────────────────────────────────────────

int lapic_validate_xapic_mode(uint64_t apic_base_msr)
{
    if ((apic_base_msr & APIC_BASE_X2APIC) != 0) {
        debug_irq("APIC: IA32_APIC_BASE has x2APIC bit set (%#010lx); unsupported\n",
                  apic_base_msr);
        return -ENOTSUP;
    }
    return 0;
}

int lapic_init(void)
{
    uint32_t eax, ebx, ecx, edx;

    // 1. Verify LAPIC support via CPUID leaf 1, EDX bit 9
    cpuid(1, &eax, &ebx, &ecx, &edx);
    if (!(edx & CPUID_FEAT_EDX_APIC)) {
        debug_irq("APIC: CPUID reports no APIC support\n");
        return 0;
    }
    debug_irq("APIC: CPUID APIC feature present\n");

    // 2. Read IA32_APIC_BASE MSR for the LAPIC base address and check x2APIC mode
    uint64_t apic_base_msr = rdmsr(IA32_APIC_BASE);
    int mode_rc = lapic_validate_xapic_mode(apic_base_msr);
    if (mode_rc < 0) {
        return mode_rc;
    }
    uint64_t msr_base = apic_base_msr & APIC_BASE_ADDR_MASK;

    // If MADT provided a different base, prefer it (should match in practice)
    if (apic_info.lapic_base != 0 && apic_info.lapic_base != msr_base) {
        debug_irq("APIC: MADT base (%#010lx) differs from MSR (%#010lx), using MADT\n",
                      apic_info.lapic_base, msr_base);
    }
    if (apic_info.lapic_base == 0) {
        apic_info.lapic_base = msr_base;
    }
    // Default fallback
    if (apic_info.lapic_base == 0) {
        apic_info.lapic_base = DEFAULT_LAPIC_BASE;
    }

    debug_irq("APIC: LAPIC base = %#010lx\n", apic_info.lapic_base);

    // 3. Map the LAPIC MMIO region (2MB page, uncacheable)
    uint64_t lapic_page = apic_info.lapic_base & PAGE_2M_MASK;
    x86_vmm_map_2m(kernel_map, lapic_page,
                 (uintptr_t)Phy_To_Virt(lapic_page), PAGE_KERNEL_PMD_NOCACHE);

    // 4. Ensure APIC is enabled in the MSR (set bit 11)
    if (!(apic_base_msr & APIC_BASE_ENABLE)) {
        wrmsr(IA32_APIC_BASE, apic_base_msr | APIC_BASE_ENABLE);
        debug_irq("APIC: enabled via IA32_APIC_BASE MSR\n");
    }

    // 5. Set Spurious Interrupt Vector Register
    //    bit 8 = APIC Software Enable, bits 0-7 = spurious vector (0xFF)
    lapic_write(LAPIC_SVR, APIC_SPURIOUS_VAL);
    debug_irq("APIC: SVR set to %#x (spurious vector %#x)\n",
                  APIC_SPURIOUS_VAL, SPURIOUS_VECTOR);

    // 6. Set Task Priority Register to 0 (accept all interrupts)
    lapic_write(LAPIC_TPR, 0);

    // 7. Configure Logical Destination Register and Destination Format Register
    //    Use flat model: DFR = all 1s, LDR = logical ID = 1 for BSP
    lapic_write(LAPIC_DFR, 0xFFFFFFFF);
    lapic_write(LAPIC_LDR, (1 << 24));   // logical APIC ID for BSP

    // 8. Mask all LVT entries initially
    lapic_write(LAPIC_LVT_TIMER,   LVT_MASK);
    lapic_write(LAPIC_LVT_LINT0,   LVT_MASK | LVT_DELIVERY_EXTINT);  // LINT0 = ExtINT for PIC compatibility
    lapic_write(LAPIC_LVT_LINT1, LVT_MASK);
    lapic_configure_nmi();
    lapic_write(LAPIC_LVT_ERROR,   LVT_MASK);
    lapic_write(LAPIC_LVT_PERF,    LVT_MASK);
    lapic_write(LAPIC_LVT_THERMAL, LVT_MASK);

    // 9. Clear Error Status Register
    lapic_write(LAPIC_ESR, 0);
    lapic_write(LAPIC_ESR, 0);   // write twice — first write clears, second re-clears

    // 10. EOI any stale pending interrupt
    lapic_write(LAPIC_EOI, 0);

    // 11. Install spurious interrupt stub at the spurious vector
    set_intr_gate_raw(SPURIOUS_VECTOR, 0, lapic_spurious_stub);

    lapic_ready = 1;
    debug_irq("APIC: LAPIC initialized, id=%#x\n", lapic_read(LAPIC_ID));

    return 1;
}

int apic_available(void)
{
    return lapic_ready;
}

// ──────────────────────────────────────────────
//  APIC subsystem init: ACPI → LAPIC → IOAPIC
// ──────────────────────────────────────────────

#if defined(OS01_HOST_TEST)
int g_test_inject_apic_fail = 1;
#endif

int apic_init(uint64_t rsdp_phys)
{
#if defined(OS01_HOST_TEST)
    if (g_test_inject_apic_fail != 1) {
        int simulated_rc = g_test_inject_apic_fail;
        if (simulated_rc < 0) {
            return simulated_rc;
        }
        if (simulated_rc == 0) {
            return 0;
        }
    }
#endif
    debug_irq("APIC: initializing (RSDP=%#010lx)\n", rsdp_phys);

    // 1. Parse ACPI tables to find LAPIC / IOAPIC info
    int acpi_rc = acpi_parse(rsdp_phys);
    if (acpi_rc < 0) {
        debug_irq("APIC: ACPI parse fatal error: %d\n", acpi_rc);
        return acpi_rc;
    }
    if (acpi_rc == 0) {
        debug_irq("APIC: ACPI parse failed — using default LAPIC base\n");
        apic_info.lapic_base = DEFAULT_LAPIC_BASE;
    }

    // 2. Initialize the Local APIC
    int lapic_rc = lapic_init();
    if (lapic_rc < 0) {
        debug_irq("APIC: LAPIC init fatal error: %d\n", lapic_rc);
        return lapic_rc;
    }
    if (lapic_rc == 0) {
        debug_irq("APIC: LAPIC init failed — staying on PIC\n");
        arch_outb(0x22, 0x70);
        arch_outb(0x23, 0x00);
        return 0;
    }

    // 3. Initialize I/O APICs
    int io_rc = ioapic_init();
    if (io_rc < 0) {
        debug_irq("APIC: IOAPIC init fatal error: %d\n", io_rc);
        return io_rc;
    }

    if (io_rc == 0) {
        // Legitimate no-IOAPIC: restore PIC mode / IMCR and configure LINT0 ExtINT
        debug_irq("APIC: no IOAPIC found — falling back to legacy PIC\n");
        arch_outb(0x22, 0x70);
        arch_outb(0x23, 0x00);
        if (lapic_ready) {
            lapic_write(LAPIC_LVT_LINT0, LVT_DELIVERY_EXTINT);
        }
        return 0;
    }

    return 0;
}

#include <core/panic.h>
#include <subsys/subsys.h>
// Register this driver into the platform's subsystem table. The
// _register function is collected by arch_register_subsys() at boot via
// the .subsys_init linker section; it calls register_subsys() to queue
// the init wrapper for subsys_init_phase() to run later. The split
// (register vs init) ensures each driver's init runs ONCE — at the
// right phase — and never during the .subsys_init pass (which would
// race init order with sibling drivers).
// This file lives under kernel/arch/x86_64/intr/ so it is x86_64-only by
// directory placement; the previous #ifdef __x86_64__ guard is now dead
// and was removed when the file was relocated (AAGU-4.5).
extern uint64_t arch_boot_rsdp;

#if defined(OS01_HOST_TEST)
int _apic_init_wrapper(void);
int _apic_init_wrapper(void)
#else
static int _apic_init_wrapper(void)
#endif
{
    int rc = apic_init(arch_boot_rsdp);
    if (rc < 0) {
        kpanic("apic: initialization failed: %d\n", rc);
    }
    return rc;
}
static int _apic_register(void)
{
    return register_subsys("apic", _apic_init_wrapper, SUBSYS_PHASE_3, 0);
}
SUBSYS_INITCALL(_apic_register);
