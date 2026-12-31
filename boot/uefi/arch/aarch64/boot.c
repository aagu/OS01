/* boot/uefi/arch/aarch64/boot.c — aarch64 arch hooks.
 *
 * Kernel: validated ELF loaded at fixed PT_LOAD physical addresses
 *   inside the configured boot block (entry = AARCH64_KERNEL_ENTRY,
 *   see loader.h / boot_layout.h).
 * Handoff: boot_context, firmware FDT copy, raw UEFI memory map, and
 *   the 1-page EfiLoaderCode trampoline are dynamically allocated below
 *   AARCH64_BOOT_MAP_END (disjoint from the boot block) and passed by
 *   physical pointer.
 * Memory map: raw UEFI descriptors (BOOT_MEMORY_FORMAT_UEFI_RAW).
 */
#include <uefi.h>
#include "../arch.h"
#include "loader.h"
#include "cache_handoff.h"
#include "rp1_pci.h"
#include "ext_alloc.h"
#include <arch/aarch64/boot_ext.h>
#include <arch/aarch64/q8b_usb_profile.h>
#include <arch/aarch64/q8b_sdhci_profile.h>

#define AARCH64_MMAP_SLACK_ENTRIES 32u
#define AARCH64_MMAP_MIN_PAGES     8u
#define AARCH64_FDT_MAGIC          UINT32_C(0xd00dfeed)
#define AARCH64_FDT_HEADER_SIZE    UINT32_C(40)

_Static_assert(sizeof(struct boot_context) <= AARCH64_PAGE_SIZE,
               "boot_context exceeds first handoff page");

/* UEFI ACPI 2.0 Table GUID: 8868e871-e4f1-11d3-bc22-0080c73c8881. */
static const efi_guid_t acpi_20_table_guid = {
    0x8868e871U, 0xe4f1U, 0x11d3U,
    { 0xbcU, 0x22U, 0x00U, 0x80U, 0xc7U, 0x3cU, 0x88U, 0x81U }
};

/* UEFI Device Tree Table GUID: b1b621d5-f19c-41a5-830b-d9152c69aae0. */
static const efi_guid_t fdt_table_guid = {
    0xb1b621d5U, 0xf19cU, 0x41a5U,
    { 0x83U, 0x0bU, 0xd9U, 0x15U, 0x2cU, 0x69U, 0xaaU, 0xe0U }
};

extern const uint8_t aarch64_handoff_stub_start[];
extern const uint8_t aarch64_handoff_stub_end[];
__attribute__((noreturn)) void aarch64_enter_kernel(uint64_t entry,
                                                    uint64_t context_phys,
                                                    uint64_t trampoline_phys);

struct aarch64_fixed_allocation {
    efi_physical_address_t address;
    uintn_t pages;
};

static struct aarch64_fixed_allocation *kernel_allocations;
static struct aarch64_cache_span *kernel_cache_spans;
static uint16_t kernel_allocation_count;
static efi_physical_address_t aarch64_ctx_phys;
static efi_physical_address_t aarch64_fdt_phys;
static uintn_t aarch64_fdt_pages;
static efi_physical_address_t aarch64_acpi_phys;
static uintn_t aarch64_acpi_pages;
static efi_physical_address_t aarch64_mmap_phys;
static uintn_t aarch64_mmap_pages;
static efi_physical_address_t aarch64_trampoline_phys;
static struct aarch64_ext_alloc_state aarch64_ext_state;

static efi_serial_io_protocol_t *serial_io_protocol(void)
{
    static efi_serial_io_protocol_t *cached;
    static int probed;

    if (!probed) {
        efi_guid_t ser_guid = EFI_SERIAL_IO_PROTOCOL_GUID;
        efi_serial_io_protocol_t *ser = NULL;

        probed = 1;
        if (BS && BS->LocateProtocol &&
            !EFI_ERROR(BS->LocateProtocol(&ser_guid, NULL, (void **)&ser)) &&
            ser && ser->Write) {
            cached = ser;
        }
    }
    return cached;
}

static void conout_puts(const char *s)
{
    wchar_t buf[128];
    size_t n = 0;

    if (!ST || !ST->ConOut || !ST->ConOut->OutputString)
        return;

    while (*s) {
        buf[n++] = (wchar_t)(unsigned char)*s++;
        if (n == (sizeof(buf) / sizeof(buf[0])) - 1u) {
            buf[n] = L'\0';
            ST->ConOut->OutputString(ST->ConOut, buf);
            n = 0;
        }
    }
    if (n > 0) {
        buf[n] = L'\0';
        ST->ConOut->OutputString(ST->ConOut, buf);
    }
}

static void uefi_puts(const char *s)
{
    efi_serial_io_protocol_t *ser;

    if (!s || !*s)
        return;

    ser = serial_io_protocol();
    if (ser) {
        uintn_t total = 0;
        while (s[total])
            ++total;
        uintn_t off = 0;
        while (off < total) {
            uintn_t chunk = total - off;
            if (EFI_ERROR(ser->Write(ser, &chunk, (void *)(s + off))) ||
                chunk == 0)
                break;
            off += chunk;
        }
    }
    conout_puts(s);
}

static uint64_t s_rp1_console_pa;

void uefi_rp1_log(const char *s)
{
    uefi_puts(s);
    if (s_rp1_console_pa != 0u && s) {
        volatile uint32_t *dr = (volatile uint32_t *)(uintptr_t)s_rp1_console_pa;
        volatile uint32_t *fr = (volatile uint32_t *)(uintptr_t)(s_rp1_console_pa + 0x18u);
        while (*s) {
            while ((*fr & (1u << 5)) != 0u)
                ;
            *dr = (uint32_t)(uint8_t)*s++;
        }
    }
}

static uint32_t load_be32(const void *address)
{
    const uint8_t *bytes = (const uint8_t *)address;

    return ((uint32_t)bytes[0] << 24) |
           ((uint32_t)bytes[1] << 16) |
           ((uint32_t)bytes[2] << 8) |
           (uint32_t)bytes[3];
}

static uint64_t align_up_8(uint64_t value)
{
    return (value + UINT64_C(7)) & ~UINT64_C(7);
}

static uint64_t read_current_el(void)
{
    uint64_t current_el;

    __asm__ volatile("mrs %0, CurrentEL" : "=r"(current_el));
    return current_el;
}

static uint64_t read_mpidr(void)
{
    uint64_t mpidr;

    __asm__ volatile("mrs %0, mpidr_el1" : "=r"(mpidr));
    return mpidr;
}

static void synchronize_code_range(const void *address, uint64_t size)
{
    uint64_t ctr;
    uint64_t data_line;
    uint64_t instruction_line;
    uint64_t cursor;
    uint64_t end = (uint64_t)(uintptr_t)address + size;

    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    data_line = UINT64_C(4) << ((ctr >> 16) & UINT64_C(0xf));
    instruction_line = UINT64_C(4) << (ctr & UINT64_C(0xf));

    cursor = (uint64_t)(uintptr_t)address & ~(data_line - 1);
    for (; cursor < end; cursor += data_line)
        __asm__ volatile("dc cvau, %0" : : "r"(cursor) : "memory");
    __asm__ volatile("dsb ish" : : : "memory");

    cursor = (uint64_t)(uintptr_t)address & ~(instruction_line - 1);
    for (; cursor < end; cursor += instruction_line)
        __asm__ volatile("ic ivau, %0" : : "r"(cursor) : "memory");
    __asm__ volatile("dsb ish\n\tisb" : : : "memory");
}

static void release_kernel_allocations(void)
{
    while (kernel_allocation_count != 0) {
        const struct aarch64_fixed_allocation *allocation;

        kernel_allocation_count--;
        allocation = &kernel_allocations[kernel_allocation_count];
        (void)BS->FreePages(allocation->address, allocation->pages);
    }
    if (kernel_allocations) {
        free(kernel_allocations);
        kernel_allocations = NULL;
    }
    if (kernel_cache_spans) {
        free(kernel_cache_spans);
        kernel_cache_spans = NULL;
    }
}

static EFI_STATUS prepare_trampoline(void)
{
    uint64_t stub_size =
        (uint64_t)(aarch64_handoff_stub_end - aarch64_handoff_stub_start);
    void *destination;

    if (aarch64_trampoline_phys == 0 ||
        !aarch64_handoff_el_supported(read_current_el()) ||
        stub_size == 0 || stub_size > AARCH64_PAGE_SIZE) {
        uefi_puts("UEFI-A64: trampoline unreachable\r\n");
        return EFI_UNSUPPORTED;
    }

    destination = (void *)(uintptr_t)aarch64_trampoline_phys;
    memcpy(destination, aarch64_handoff_stub_start, (size_t)stub_size);
    if (memcmp(destination, aarch64_handoff_stub_start,
               (size_t)stub_size) != 0) {
        uefi_puts("UEFI-A64: trampoline unreachable\r\n");
        return EFI_DEVICE_ERROR;
    }
    synchronize_code_range(destination, stub_size);
    return EFI_SUCCESS;
}

static EFI_STATUS fetch_preliminary_mmap(void **buf_out, uint32_t *desc_size_out,
                                         uint32_t *count_out)
{
    uintn_t map_size = 0, map_key = 0, desc_size = 0;
    uint32_t desc_version = 0;
    void *buf = NULL;
    EFI_STATUS status;

    status = BS->GetMemoryMap(&map_size, NULL, &map_key,
                              &desc_size, &desc_version);
    if (status != EFI_BUFFER_TOO_SMALL || desc_size < 40u)
        return EFI_LOAD_ERROR;

    for (unsigned attempt = 0u; attempt < 4u; attempt++) {
        uintn_t alloc_size = map_size + (uintn_t)desc_size * 8u;
        buf = malloc(alloc_size);
        if (!buf)
            return EFI_OUT_OF_RESOURCES;
        map_size = alloc_size;
        status = BS->GetMemoryMap(&map_size, (efi_memory_descriptor_t *)buf,
                                  &map_key, &desc_size, &desc_version);
        if (!EFI_ERROR(status)) {
            if (desc_size < 40u || (map_size % desc_size) != 0u ||
                map_size == 0u || map_size / desc_size > UINT32_C(0xffffffff)) {
                free(buf);
                return EFI_LOAD_ERROR;
            }
            *buf_out = buf;
            *desc_size_out = (uint32_t)desc_size;
            *count_out = (uint32_t)(map_size / desc_size);
            return EFI_SUCCESS;
        }
        free(buf);
        buf = NULL;
        if (status != EFI_BUFFER_TOO_SMALL)
            return status;
    }
    return EFI_BUFFER_TOO_SMALL;
}

static EFI_STATUS alloc_handoff_pages(uintn_t pages,
                                      efi_physical_address_t *addr_out);

static EFI_STATUS copy_fdt_to_handoff(const void *src, uint32_t fdt_size,
                                      efi_physical_address_t *phys_out,
                                      uintn_t *pages_out)
{
    efi_physical_address_t fdt_phys = 0;
    uintn_t fdt_pages = (uintn_t)(((uint64_t)fdt_size + AARCH64_PAGE_SIZE - 1u) /
                                  AARCH64_PAGE_SIZE);
    EFI_STATUS status;

    status = alloc_handoff_pages(fdt_pages, &fdt_phys);
    if (EFI_ERROR(status))
        return status;
    memset((void *)(uintptr_t)fdt_phys, 0,
           (size_t)fdt_pages * (size_t)AARCH64_PAGE_SIZE);
    memcpy((void *)(uintptr_t)fdt_phys, src, (size_t)fdt_size);
    *phys_out = fdt_phys;
    *pages_out = fdt_pages;
    return EFI_SUCCESS;
}

static EFI_STATUS load_and_copy_fdt(const struct uefi_boot_config *config,
                                    efi_physical_address_t *phys_out,
                                    uintn_t *pages_out,
                                    uint32_t *size_out)
{
    uintn_t index;

    if (!phys_out || !pages_out || !size_out || !ST || !ST->ConfigurationTable)
        return EFI_INVALID_PARAMETER;

    for (index = 0; index < ST->NumberOfTableEntries; index++) {
        const efi_configuration_table_t *table = &ST->ConfigurationTable[index];
        const uint8_t *fdt = (const uint8_t *)table->VendorTable;
        uint32_t total_size;

        if (!guid_equal(&table->VendorGuid, &fdt_table_guid))
            continue;
        if (!fdt || load_be32(fdt) != AARCH64_FDT_MAGIC) {
            uefi_puts("UEFI-A64: corrupt EFI DTB\r\n");
            return EFI_LOAD_ERROR;
        }
        total_size = load_be32(fdt + sizeof(uint32_t));
        if (total_size < AARCH64_FDT_HEADER_SIZE ||
            total_size > UINT32_C(0x200000)) {
            uefi_puts("UEFI-A64: corrupt EFI DTB\r\n");
            return EFI_LOAD_ERROR;
        }
        *size_out = total_size;
        return copy_fdt_to_handoff(fdt, total_size, phys_out, pages_out);
    }

    /* EFI DTB table absent: only explicit RPi5 may fall back to VideoCore's
     * reserved DTB window [0x1f0000, 0x210000) after verifying readability in
     * the preliminary EFI memory map. */
    if (!config || config->platform != UEFI_BOOT_PLATFORM_RPI5) {
        uefi_puts("UEFI-A64: missing DTB\r\n");
        return EFI_NOT_FOUND;
    }

    {
        const uint64_t fw_pa = UINT64_C(0x1f0000);
        const uint8_t *fw_fdt = (const uint8_t *)(uintptr_t)fw_pa;
        void *mmap = NULL;
        uint32_t desc_size = 0, desc_count = 0, total_size = 0;
        EFI_STATUS status;

        status = fetch_preliminary_mmap(&mmap, &desc_size, &desc_count);
        if (EFI_ERROR(status)) {
            uefi_puts("UEFI-A64: preliminary memory map failed\r\n");
            return status;
        }
        if (!aarch64_fw_dtb_readable(mmap, desc_size, desc_count,
                                     fw_pa, AARCH64_FDT_HEADER_SIZE)) {
            free(mmap);
            uefi_puts("UEFI-A64: firmware DTB unreadable\r\n");
            return EFI_NOT_FOUND;
        }
        if (load_be32(fw_fdt) != AARCH64_FDT_MAGIC) {
            free(mmap);
            uefi_puts("UEFI-A64: corrupt firmware DTB\r\n");
            return EFI_LOAD_ERROR;
        }
        total_size = load_be32(fw_fdt + sizeof(uint32_t));
        if (total_size < AARCH64_FDT_HEADER_SIZE ||
            total_size > UINT32_C(0x20000)) {
            free(mmap);
            uefi_puts("UEFI-A64: corrupt firmware DTB\r\n");
            return EFI_LOAD_ERROR;
        }
        if (!aarch64_fw_dtb_readable(mmap, desc_size, desc_count,
                                     fw_pa, total_size)) {
            free(mmap);
            uefi_puts("UEFI-A64: firmware DTB truncated in memory map\r\n");
            return EFI_LOAD_ERROR;
        }
        free(mmap);
        *size_out = total_size;
        return copy_fdt_to_handoff(fw_fdt, total_size, phys_out, pages_out);
    }
}

const char_t *arch_kernel_path(void)
{
    return L"\\kernel.elf";
}

static EFI_STATUS alloc_handoff_pages_typed(uintn_t pages,
                                            efi_memory_type_t mem_type,
                                            efi_physical_address_t *addr_out)
{
    uint64_t bytes;
    efi_physical_address_t addr;
    EFI_STATUS status;

    if (!addr_out || pages == 0)
        return EFI_INVALID_PARAMETER;
    if ((uint64_t)pages > (~UINT64_C(0)) / AARCH64_PAGE_SIZE)
        return EFI_OUT_OF_RESOURCES;
    bytes = (uint64_t)pages * AARCH64_PAGE_SIZE;
    if (bytes > AARCH64_BOOT_MAP_END)
        return EFI_OUT_OF_RESOURCES;

    /* Kernel M0 boot page tables only map [0, AARCH64_BOOT_MAP_END),
     * and the boot block [AARCH64_BOOT_BLOCK_BASE, AARCH64_BOOT_BLOCK_END)
     * is reserved for kernel ELF segments. Allocate from the highest free
     * pages below AARCH64_BOOT_MAP_END, retrying below
     * AARCH64_BOOT_BLOCK_BASE if the first attempt lands inside B. */
    addr = (efi_physical_address_t)(AARCH64_BOOT_MAP_END - 1);
    status = BS->AllocatePages(AllocateMaxAddress, mem_type, pages, &addr);
    if (!EFI_ERROR(status)) {
        if (addr != 0 &&
            (addr + bytes <= AARCH64_BOOT_BLOCK_BASE ||
             addr >= AARCH64_BOOT_BLOCK_END)) {
            *addr_out = addr;
            return EFI_SUCCESS;
        }
        (void)BS->FreePages(addr, pages);
        if (AARCH64_BOOT_BLOCK_BASE >= bytes + AARCH64_PAGE_SIZE) {
            addr = (efi_physical_address_t)(AARCH64_BOOT_BLOCK_BASE - 1);
            status = BS->AllocatePages(AllocateMaxAddress, mem_type,
                                       pages, &addr);
            if (!EFI_ERROR(status)) {
                if (addr != 0 && addr + bytes <= AARCH64_BOOT_BLOCK_BASE) {
                    *addr_out = addr;
                    return EFI_SUCCESS;
                }
                (void)BS->FreePages(addr, pages);
            }
        }
        return EFI_OUT_OF_RESOURCES;
    }
    return status;
}

static EFI_STATUS alloc_handoff_pages(uintn_t pages,
                                      efi_physical_address_t *addr_out)
{
    return alloc_handoff_pages_typed(pages, EfiLoaderData, addr_out);
}

efi_status_t arch_init_handoff(struct boot_context **ctx_out)
{
    efi_physical_address_t addr;
    struct boot_context *ctx;
    EFI_STATUS status;

    status = alloc_handoff_pages(1, &addr);
    if (EFI_ERROR(status))
        return status;
    aarch64_ctx_phys = addr;

    status = alloc_handoff_pages_typed(1, EfiLoaderCode,
                                       &aarch64_trampoline_phys);
    if (EFI_ERROR(status))
        goto fail;

    memset((void *)(uintptr_t)aarch64_ctx_phys, 0, (size_t)AARCH64_PAGE_SIZE);
    ctx = (struct boot_context *)(uintptr_t)aarch64_ctx_phys;
    boot_context_init(ctx);
    aarch64_ext_alloc_init(&aarch64_ext_state, (uint64_t)aarch64_ctx_phys,
                           (void *)ctx, (uint32_t)AARCH64_PAGE_SIZE);
    ctx->boot_cpu_id = read_mpidr();
    ctx->flags |= BOOT_CONTEXT_HAS_BOOT_CPU_ID;

    status = prepare_trampoline();   /* pre-EBS so failure is reportable */
    if (EFI_ERROR(status))
        goto fail;

    *ctx_out = ctx;
    return EFI_SUCCESS;

fail:
    /* arch_release() is idempotent (its *_reserved flags clear on release),
     * so this internal fail path and the common main.c fail path calling
     * arch_release() again is safe — the second call is a no-op. */
    arch_release();
    return status;
}

efi_status_t arch_load_kernel(const void *image, uint64_t image_size,
                              uint64_t *entry_out)
{
    const uint8_t *bytes = (const uint8_t *)image;
    const struct aarch64_elf64_ehdr *ehdr;
    uint16_t index;

    release_kernel_allocations();
    {
        int rc = aarch64_elf_validate(image, image_size, entry_out);

        if (rc != 0) {
            /* Only the actual entry-address mismatch (the configured
             * boot block entry vs the ELF's e_entry) gets the dedicated
             * diagnostic: a paired BOOTAA64.EFI + kernel.elf built for
             * different layouts must be unmistakable. */
            if (rc == AARCH64_ELF_ERR_ENTRY_MISMATCH)
                uefi_puts("UEFI-A64: kernel entry mismatch\r\n");
            else
                uefi_puts("UEFI-A64: bad ELF\r\n");
            return EFI_LOAD_ERROR;
        }
    }

    ehdr = (const struct aarch64_elf64_ehdr *)bytes;
    kernel_allocations =
        malloc((size_t)ehdr->e_phnum * sizeof(*kernel_allocations));
    if (!kernel_allocations) {
        uefi_puts("UEFI-A64: load allocation failed\r\n");
        return EFI_OUT_OF_RESOURCES;
    }
    kernel_cache_spans =
        malloc((size_t)ehdr->e_phnum * sizeof(*kernel_cache_spans));
    if (!kernel_cache_spans) {
        release_kernel_allocations();
        uefi_puts("UEFI-A64: load allocation failed\r\n");
        return EFI_OUT_OF_RESOURCES;
    }
    for (index = 0; index < ehdr->e_phnum; index++) {
        const struct aarch64_elf64_phdr *phdr =
            (const struct aarch64_elf64_phdr *)
            (bytes + ehdr->e_phoff +
             (uint64_t)index * ehdr->e_phentsize);
        efi_physical_address_t allocation;
        uint64_t component_end;
        uint64_t component_pages;
        uint64_t component_start;
        uint64_t interval_start;
        uint64_t interval_pages;
        uint16_t previous;
        int changed;
        int previously_allocated = 0;
        EFI_STATUS status;

        if (phdr->p_type != AARCH64_PT_LOAD)
            continue;
        if (aarch64_page_interval(phdr->p_paddr, phdr->p_memsz,
                                  &interval_start, &interval_pages) != 0) {
            release_kernel_allocations();
            uefi_puts("UEFI-A64: bad ELF\r\n");
            return EFI_LOAD_ERROR;
        }
        if (interval_pages == 0)
            continue;

        component_start = interval_start;
        component_end = interval_start + interval_pages * AARCH64_PAGE_SIZE;
        do {
            uint16_t scan;

            changed = 0;
            for (scan = 0; scan < ehdr->e_phnum; scan++) {
                const struct aarch64_elf64_phdr *other =
                    (const struct aarch64_elf64_phdr *)
                    (bytes + ehdr->e_phoff +
                     (uint64_t)scan * ehdr->e_phentsize);
                uint64_t other_end;
                uint64_t other_pages;
                uint64_t other_start;

                if (other->p_type != AARCH64_PT_LOAD ||
                    aarch64_page_interval(other->p_paddr, other->p_memsz,
                                          &other_start, &other_pages) != 0 ||
                    other_pages == 0)
                    continue;
                other_end = other_start + other_pages * AARCH64_PAGE_SIZE;
                if (other_start < component_end &&
                    component_start < other_end) {
                    if (other_start < component_start) {
                        component_start = other_start;
                        changed = 1;
                    }
                    if (other_end > component_end) {
                        component_end = other_end;
                        changed = 1;
                    }
                }
            }
        } while (changed);

        for (previous = 0; previous < index; previous++) {
            const struct aarch64_elf64_phdr *other =
                (const struct aarch64_elf64_phdr *)
                (bytes + ehdr->e_phoff +
                 (uint64_t)previous * ehdr->e_phentsize);
            uint64_t other_end;
            uint64_t other_pages;
            uint64_t other_start;

            if (other->p_type != AARCH64_PT_LOAD ||
                aarch64_page_interval(other->p_paddr, other->p_memsz,
                                      &other_start, &other_pages) != 0 ||
                other_pages == 0)
                continue;
            other_end = other_start + other_pages * AARCH64_PAGE_SIZE;
            if (other_start < component_end && component_start < other_end) {
                previously_allocated = 1;
                break;
            }
        }
        if (previously_allocated)
            continue;

        component_pages =
            (component_end - component_start) / AARCH64_PAGE_SIZE;
        allocation = (efi_physical_address_t)component_start;
        status = BS->AllocatePages(AllocateAddress, EfiLoaderData,
                                   (uintn_t)component_pages, &allocation);
        if (EFI_ERROR(status) || allocation != component_start) {
            if (!EFI_ERROR(status)) {
                (void)BS->FreePages(allocation, (uintn_t)component_pages);
            }
            release_kernel_allocations();
            uefi_puts("UEFI-A64: load allocation failed\r\n");
            return EFI_ERROR(status) ? status : EFI_OUT_OF_RESOURCES;
        }
        kernel_allocations[kernel_allocation_count].address = allocation;
        kernel_allocations[kernel_allocation_count].pages =
            (uintn_t)component_pages;
        kernel_cache_spans[kernel_allocation_count].base = (uint64_t)allocation;
        kernel_cache_spans[kernel_allocation_count].size =
            (uint64_t)component_pages * (uint64_t)AARCH64_PAGE_SIZE;
        kernel_allocation_count++;
    }

    /* Copy only after every coalesced page interval has been reserved. */
    for (index = 0; index < ehdr->e_phnum; index++) {
        const struct aarch64_elf64_phdr *phdr =
            (const struct aarch64_elf64_phdr *)
            (bytes + ehdr->e_phoff +
             (uint64_t)index * ehdr->e_phentsize);

        if (phdr->p_type != AARCH64_PT_LOAD)
            continue;
        memcpy((void *)(uintptr_t)phdr->p_paddr,
               bytes + phdr->p_offset, (size_t)phdr->p_filesz);
        memset((void *)(uintptr_t)(phdr->p_paddr + phdr->p_filesz), 0,
               (size_t)(phdr->p_memsz - phdr->p_filesz));
        if (phdr->p_memsz != 0)
            synchronize_code_range((const void *)(uintptr_t)phdr->p_paddr,
                                   phdr->p_memsz);
    }

    return EFI_SUCCESS;
}

efi_status_t arch_setup_graphics(struct boot_context *ctx,
                                 const struct uefi_boot_config *config)
{
    return uefi_setup_graphics(ctx, config, 0);
}

static void uefi_put_hex64(uint64_t val)
{
    char buf[19];
    static const char hex[] = "0123456789abcdef";
    buf[0] = '0';
    buf[1] = 'x';
    for (int i = 0; i < 16; i++)
        buf[2 + i] = hex[(val >> ((15 - i) * 4)) & 0xf];
    buf[18] = '\0';
    uefi_puts(buf);
}

static void *find_config_table(const efi_guid_t *target)
{
    uintn_t i;
    if (!ST || !ST->ConfigurationTable)
        return NULL;
    for (i = 0; i < ST->NumberOfTableEntries; i++) {
        if (guid_equal(&ST->ConfigurationTable[i].VendorGuid, target))
            return ST->ConfigurationTable[i].VendorTable;
    }
    return NULL;
}

static bool q8b_str_eq(const char *a, const char *b)
{
    if (!a || !b)
        return false;
    while (*a && *b) {
        if (*a != *b)
            return false;
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static const char *q8b_smbios_str(const uint8_t *str_start, const uint8_t *end, uint8_t idx)
{
    if (idx == 0u)
        return NULL;
    const uint8_t *p = str_start;
    uint8_t cur = 1u;
    while (p < end) {
        if (*p == 0u) {
            if (p + 1u < end && p[1] == 0u)
                break;
            p++;
            cur++;
            continue;
        }
        if (cur == idx) {
            const uint8_t *s = p;
            while (s < end && *s != 0u)
                s++;
            return (s < end) ? (const char *)p : NULL;
        }
        while (p < end && *p != 0u)
            p++;
    }
    return NULL;
}

static bool q8b_match_smbios(const struct q8b_smbios_id *id)
{
    static const efi_guid_t smbios3_guid = {
        0xf2fd1544u, 0x9794u, 0x4a2cu,
        { 0x99u, 0x2eu, 0xe5u, 0xbbu, 0xcfu, 0x20u, 0xe3u, 0x94u }
    };
    static const efi_guid_t smbios2_guid = {
        0xeb9d2d31u, 0x2d88u, 0x11d3u,
        { 0x9au, 0x16u, 0x00u, 0x90u, 0x27u, 0x3fu, 0xc1u, 0x4du }
    };
    const uint8_t *table = NULL;
    uint32_t max_len = 0u;

    if (!id)
        return false;

    const uint8_t *ep3 = (const uint8_t *)find_config_table(&smbios3_guid);
    if (ep3 && ep3[0] == '_' && ep3[1] == 'S' && ep3[2] == 'M' && ep3[3] == '3' && ep3[4] == '_') {
        max_len = (uint32_t)ep3[12] | ((uint32_t)ep3[13] << 8) |
                  ((uint32_t)ep3[14] << 16) | ((uint32_t)ep3[15] << 24);
        uint64_t taddr = 0;
        for (int i = 0; i < 8; i++)
            taddr |= (uint64_t)ep3[16 + i] << (8 * i);
        table = (const uint8_t *)(uintptr_t)taddr;
    } else {
        const uint8_t *ep2 = (const uint8_t *)find_config_table(&smbios2_guid);
        if (ep2 && ep2[0] == '_' && ep2[1] == 'S' && ep2[2] == 'M' && ep2[3] == '_') {
            max_len = (uint32_t)ep2[22] | ((uint32_t)ep2[23] << 8);
            uint32_t taddr = (uint32_t)ep2[24] | ((uint32_t)ep2[25] << 8) |
                             ((uint32_t)ep2[26] << 16) | ((uint32_t)ep2[27] << 24);
            table = (const uint8_t *)(uintptr_t)taddr;
        }
    }
    if (!table || max_len == 0u || max_len > 0x10000u)
        return false;

    bool t0_ok = false, t1_ok = false, t2_ok = false;
    const uint8_t *p = table;
    const uint8_t *end = table + max_len;
    while (p + 4u <= end) {
        uint8_t type = p[0];
        uint8_t len = p[1];
        if (len < 4u || p + len > end)
            break;
        const uint8_t *str_start = p + len;
        const uint8_t *next = str_start;
        while (next + 1u < end && !(next[0] == 0u && next[1] == 0u))
            next++;
        next = (next + 2u <= end) ? (next + 2u) : end;

        if (type == 0u && len >= 8u) {
            t0_ok = q8b_str_eq(q8b_smbios_str(str_start, next, p[4]), id->bios_vendor) &&
                    q8b_str_eq(q8b_smbios_str(str_start, next, p[5]), id->bios_version);
        } else if (type == 1u && len >= 8u) {
            t1_ok = q8b_str_eq(q8b_smbios_str(str_start, next, p[4]), id->sys_manufacturer) &&
                    q8b_str_eq(q8b_smbios_str(str_start, next, p[5]), id->sys_product);
        } else if (type == 2u && len >= 7u) {
            t2_ok = q8b_str_eq(q8b_smbios_str(str_start, next, p[5]), id->board_product) &&
                    q8b_str_eq(q8b_smbios_str(str_start, next, p[6]), id->board_version);
        } else if (type == 127u) {
            break;
        }
        p = next;
    }
    return t0_ok && t1_ok && t2_ok;
}

#ifdef OS01_Q8B_SDHCI_DIAG
typedef struct {
    uint32_t media_id;
    uint8_t removable_media;
    uint8_t media_present;
    uint8_t logical_partition;
    uint8_t read_only;
    uint8_t write_caching;
    uint8_t pad[3];
    uint32_t block_size;
    uint32_t io_align;
    uint64_t last_block;
} q8b_efi_block_io_media_t;

typedef struct {
    uint64_t revision;
    q8b_efi_block_io_media_t *media;
} q8b_efi_block_io_protocol_t;

static void q8b_diag_put_hex_bytes(const uint8_t *buf, size_t len)
{
    static const char hex[] = "0123456789abcdef";
    char s[4];
    for (size_t i = 0; i < len; i++) {
        s[0] = hex[(buf[i] >> 4) & 0xfu];
        s[1] = hex[buf[i] & 0xfu];
        s[2] = (i + 1u < len) ? ' ' : '\0';
        s[3] = '\0';
        uefi_puts(s);
    }
}

static bool q8b_diag_dp_has_sd_node(const uint8_t *dp, size_t len)
{
    static const uint8_t qcom_sdcc2_venhw[20] = {
        0x01u, 0x04u, 0x14u, 0x00u,
        0x41u, 0x1du, 0x53u, 0xd1u, 0x80u, 0x3fu, 0x91u, 0x40u,
        0x8du, 0x0au, 0x54u, 0x1fu, 0x59u, 0x23u, 0x6du, 0x66u
    };
    size_t off = 0u;
    while (off + 4u <= len) {
        uint8_t type = dp[off];
        uint8_t sub = dp[off + 1u];
        size_t nlen = (size_t)dp[off + 2u] | ((size_t)dp[off + 3u] << 8);
        if (nlen < 4u || nlen > len - off)
            return false;
        if (type == 0x7fu && sub == 0xffu)
            break;
        if (type == 0x03u && sub == 0x1au && nlen == 5u)
            return true;
        if (nlen == sizeof(qcom_sdcc2_venhw) &&
            memcmp(dp + off, qcom_sdcc2_venhw, sizeof(qcom_sdcc2_venhw)) == 0)
            return true;
        off += nlen;
    }
    return false;
}

static void q8b_sdhci_diag_dump(const struct q8b_sdhci_profile *prof,
                                const struct uefi_boot_devpath_view *boot_dp)
{
    static const efi_guid_t block_io_guid = {
        0x964e5b21u, 0x6459u, 0x11d2u,
        { 0x8eu, 0x39u, 0x00u, 0xa0u, 0xc9u, 0x69u, 0x72u, 0x3bu }
    };
    efi_guid_t dp_guid = EFI_DEVICE_PATH_PROTOCOL_GUID;
    efi_handle_t *handles = NULL;
    uintn_t hcount = 0;
    bool saw_active_sd = false;

    uefi_puts("UEFI-Q8B-SDHCI-DIAG: start\r\n");
    if (boot_dp && boot_dp->bytes && boot_dp->size > 0u) {
        uefi_puts("UEFI-Q8B-SDHCI-DIAG: loaded_dp=");
        q8b_diag_put_hex_bytes(boot_dp->bytes, boot_dp->size);
        uefi_puts("\r\n");
    }

    if (BS && BS->LocateHandleBuffer &&
        !EFI_ERROR(BS->LocateHandleBuffer(ByProtocol, (efi_guid_t *)&block_io_guid,
                                          NULL, &hcount, &handles)) &&
        handles) {
        for (uintn_t i = 0; i < hcount; i++) {
            q8b_efi_block_io_protocol_t *bio = NULL;
            efi_device_path_t *dp = NULL;
            if (EFI_ERROR(BS->HandleProtocol(handles[i], (efi_guid_t *)&block_io_guid, (void **)&bio)) ||
                !bio || !bio->media || !bio->media->media_present)
                continue;
            if (EFI_ERROR(BS->HandleProtocol(handles[i], &dp_guid, (void **)&dp)) || !dp)
                continue;
            size_t dplen = os01_bounded_devpath_size((const uint8_t *)dp, 4096u);
            if (dplen == 0u)
                continue;
            if (bio->media->logical_partition) {
                if (q8b_diag_dp_has_sd_node((const uint8_t *)dp, dplen)) {
                    uefi_puts("UEFI-Q8B-SDHCI-DIAG: part_bio_dp=");
                    q8b_diag_put_hex_bytes((const uint8_t *)dp, dplen);
                    uefi_puts("\r\n");
                }
                continue;
            }
            uefi_puts("UEFI-Q8B-SDHCI-DIAG: raw_bio_dp=");
            q8b_diag_put_hex_bytes((const uint8_t *)dp, dplen);
            uefi_puts("\r\n");
            if (q8b_diag_dp_has_sd_node((const uint8_t *)dp, dplen))
                saw_active_sd = true;
        }
        BS->FreePool(handles);
    }

    if (saw_active_sd && prof && prof->mmio_base != 0u) {
        volatile const uint32_t *base = (volatile const uint32_t *)(uintptr_t)prof->mmio_base;
        uefi_puts("UEFI-Q8B-SDHCI-DIAG: mmio_base=");
        uefi_put_hex64(prof->mmio_base);
        uefi_puts(" pstate="); uefi_put_hex64(base[0x24u / 4u]);
        uefi_puts(" hctl="); uefi_put_hex64(base[0x28u / 4u]);
        uefi_puts(" clk="); uefi_put_hex64(base[0x2cu / 4u]);
        uefi_puts(" hctl2="); uefi_put_hex64(base[0x3cu / 4u]);
        uefi_puts(" cap0="); uefi_put_hex64(base[0x40u / 4u]);
        uefi_puts(" cap1="); uefi_put_hex64(base[0x44u / 4u]);
        uefi_puts(" ver="); uefi_put_hex64(base[0xfcu / 4u]);
        uefi_puts("\r\n");
        uefi_puts("UEFI-Q8B-SDHCI-DIAG: dll="); uefi_put_hex64(base[0x200u / 4u]);
        uefi_puts(" vspec="); uefi_put_hex64(base[0x20cu / 4u]);
        uefi_puts(" pwr_st="); uefi_put_hex64(base[0x240u / 4u]);
        uefi_puts(" pwr_msk="); uefi_put_hex64(base[0x244u / 4u]);
        uefi_puts(" mci_ver="); uefi_put_hex64(base[0x318u / 4u]);
        uefi_puts("\r\n");
    }

    if (prof && prof->smmu_base != 0u && prof->smmu_max_readable_smrg > 0u) {
        volatile const uint32_t *smmu = (volatile const uint32_t *)(uintptr_t)prof->smmu_base;
        uint32_t idr1 = smmu[0x24u / 4u];
        uint32_t page_sz = (idr1 & (1u << 31)) ? 0x10000u : 0x1000u;
        uint32_t numpagendxb = (idr1 >> 28) & 7u;
        uint32_t cb_base = (uint32_t)((1u << (numpagendxb + 1u)) * page_sz);
        for (uint32_t i = 0; i < prof->smmu_max_readable_smrg; i++) {
            uint32_t smr = smmu[(0x800u + i * 4u) / 4u];
            if ((smr & (1u << 31)) == 0u)
                continue;
            uint32_t s2cr = smmu[(0xc00u + i * 4u) / 4u];
            uint32_t s2type = (s2cr >> 16) & 3u;
            uint32_t cbsctlr = 0u;
            if (s2type == 0u) {
                uint32_t cbndx = s2cr & 0xffu;
                uint64_t cboff = (uint64_t)cb_base + (uint64_t)cbndx * page_sz;
                if (cboff + 4u <= prof->smmu_size)
                    cbsctlr = smmu[cboff / 4u];
            }
            uefi_puts("UEFI-Q8B-SDHCI-DIAG: smrg="); uefi_put_hex64(i);
            uefi_puts(" smr="); uefi_put_hex64(smr);
            uefi_puts(" s2cr="); uefi_put_hex64(s2cr);
            uefi_puts(" cbsctlr="); uefi_put_hex64(cbsctlr);
            uefi_puts("\r\n");
        }
    }
    uefi_puts("UEFI-Q8B-SDHCI-DIAG: end\r\n");
}
#endif

static int uefi_ext_alloc_pages_cb(void *opaque, uint32_t pages,
                                   uint64_t *phys_out, void **ptr_out)
{
    efi_physical_address_t addr = 0;
    EFI_STATUS status;
    (void)opaque;

    status = alloc_handoff_pages((uintn_t)pages, &addr);
    if (EFI_ERROR(status))
        return -1;
    *phys_out = (uint64_t)addr;
    *ptr_out = (void *)(uintptr_t)addr;
    return 0;
}

static void uefi_ext_free_pages_cb(void *opaque, uint64_t phys, uint32_t pages)
{
    (void)opaque;
    if (phys != 0u && pages != 0u)
        (void)BS->FreePages((efi_physical_address_t)phys, (uintn_t)pages);
}

static const struct aarch64_ext_alloc_ops aarch64_uefi_ext_ops = {
    .alloc_pages = uefi_ext_alloc_pages_cb,
    .free_pages  = uefi_ext_free_pages_cb,
};

static int aarch64_boot_ext_append(struct boot_context *ctx,
                                   uint32_t type, uint16_t rev, uint16_t flags,
                                   const void *payload, uint32_t payload_size)
{
    return aarch64_ext_alloc_append(&aarch64_ext_state, ctx,
                                    &aarch64_uefi_ext_ops, NULL,
                                    type, rev, flags, payload, payload_size);
}

typedef efi_status_t (EFIAPI *q8b_pci_io_get_loc_t)(
    void *This, uintn_t *SegmentNumber, uintn_t *BusNumber,
    uintn_t *DeviceNumber, uintn_t *FunctionNumber);

typedef efi_status_t (EFIAPI *q8b_pci_io_get_bar_attr_t)(
    void *This, uint8_t BarIndex, uint64_t *Supports, void **Resources);

struct q8b_efi_pci_io_protocol {
    void *pad0[14];
    q8b_pci_io_get_loc_t      get_location;       /* slot 14 */
    void                     *attributes;         /* slot 15 */
    q8b_pci_io_get_bar_attr_t get_bar_attributes; /* slot 16 */
};

static uint16_t q8b_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint64_t q8b_le64(const uint8_t *p)
{
    return ((uint64_t)p[0]) |
           ((uint64_t)p[1] << 8) |
           ((uint64_t)p[2] << 16) |
           ((uint64_t)p[3] << 24) |
           ((uint64_t)p[4] << 32) |
           ((uint64_t)p[5] << 40) |
           ((uint64_t)p[6] << 48) |
           ((uint64_t)p[7] << 56);
}

static void q8b_collect_pci_allowlist(struct boot_context *ctx)
{
    efi_guid_t pci_io_guid = {
        0x4cf5b200, 0x68b8, 0x4ca5,
        { 0x9e, 0xec, 0xb2, 0x3e, 0x3f, 0x50, 0x02, 0x9a }
    };
    static struct boot_pci_allowlist_info al;
    static struct boot_pci_bars_info bars;
    uintn_t count = 0;
    efi_handle_t *handles = NULL;
    efi_status_t st;

    memset(&al, 0, sizeof(al));
    memset(&bars, 0, sizeof(bars));
    st = BS->LocateHandleBuffer(ByProtocol, &pci_io_guid, NULL, &count, &handles);
    if (EFI_ERROR(st) || !handles)
        return;

    for (uintn_t i = 0; i < count; i++) {
        struct q8b_efi_pci_io_protocol *pci = NULL;
        uintn_t seg = 0, bus = 0, dev = 0, fn = 0;
        bool dup = false;

        if (EFI_ERROR(BS->HandleProtocol(handles[i], &pci_io_guid, (void **)&pci)) || !pci)
            continue;
        if (EFI_ERROR(pci->get_location(pci, &seg, &bus, &dev, &fn)))
            continue;
        if (seg > 0xFFFFu || bus > 0xFFu || dev >= 32u || fn >= 8u)
            continue;

        for (uint32_t j = 0; j < al.count; j++) {
            if (al.entries[j].domain == (uint16_t)seg &&
                al.entries[j].bus == (uint8_t)bus &&
                al.entries[j].slot == (uint8_t)dev &&
                al.entries[j].fn == (uint8_t)fn) {
                dup = true;
                break;
            }
        }
        if (dup)
            continue;
        if (al.count >= BOOT_PCI_ALLOWLIST_MAX)
            break;

        al.entries[al.count].domain = (uint16_t)seg;
        al.entries[al.count].bus = (uint8_t)bus;
        al.entries[al.count].slot = (uint8_t)dev;
        al.entries[al.count].fn = (uint8_t)fn;
        al.count++;

        if (!pci->get_bar_attributes)
            continue;

        for (uint8_t bar_idx = 0u; bar_idx < 6u && bars.count < BOOT_PCI_BARS_MAX; bar_idx++) {
            uint64_t supports = 0;
            void *res = NULL;
            efi_status_t bst = pci->get_bar_attributes(pci, bar_idx, &supports, &res);
            if (EFI_ERROR(bst) || !res)
                continue;

            const uint8_t *b = (const uint8_t *)res;
            /* ACPI 2.0 QWORD Address Space Descriptor: tag 0x8A, length 43,
             * resource type 0 (Memory). */
            if (b[0] == 0x8Au && q8b_le16(b + 1) == 43u && b[3] == 0u) {
                uint64_t cpu_addr = q8b_le64(b + 14);
                uint64_t addr_trans = q8b_le64(b + 30);
                uint64_t addr_len = q8b_le64(b + 38);
                uint64_t pci_addr = cpu_addr + addr_trans;
                if (addr_len != UINT64_C(0) &&
                    cpu_addr <= (~UINT64_C(0)) - addr_len &&
                    pci_addr <= (~UINT64_C(0)) - addr_len) {
                    uint8_t space = (pci_addr + addr_len <= UINT64_C(0x100000000))
                                        ? BOOT_PCI_BAR_SPACE_MMIO32
                                        : BOOT_PCI_BAR_SPACE_MMIO64;
                    uint8_t flags = (((b[5] >> 1) & 0x3u) == 0x2u)
                                        ? BOOT_PCI_BAR_FLAG_PREFETCH
                                        : 0u;
                    struct boot_pci_bar_entry *e = &bars.entries[bars.count++];
                    e->pci_addr = pci_addr;
                    e->cpu_addr = cpu_addr;
                    e->size     = addr_len;
                    e->domain   = (uint16_t)seg;
                    e->bus      = (uint8_t)bus;
                    e->slot     = (uint8_t)dev;
                    e->fn       = (uint8_t)fn;
                    e->bar_idx  = bar_idx;
                    e->space    = space;
                    e->flags    = flags;
                }
            }
            BS->FreePool(res);
        }
    }
    BS->FreePool(handles);

    if (al.count > 0u) {
        if (aarch64_boot_ext_append(ctx, BOOT_EXT_A64_PCI_ALLOWLIST, 1u, 0u,
                                    &al, sizeof(al)) != BOOT_EXT_OK) {
            uefi_puts("UEFI-Q8B: warn: failed to append PCI allowlist boot_ext\r\n");
        } else {
            uefi_puts("UEFI-A64: PCI allowlist entries=");
            uefi_put_hex64((uint64_t)al.count);
            uefi_puts("\r\n");
        }
    }
    if (bars.count > 0u) {
        if (aarch64_boot_ext_append(ctx, BOOT_EXT_A64_PCI_BARS, 1u, 0u,
                                    &bars, sizeof(bars)) != BOOT_EXT_OK) {
            uefi_puts("UEFI-Q8B: warn: failed to append PCI bars boot_ext\r\n");
        } else {
            uefi_puts("UEFI-A64: PCI bars=");
            uefi_put_hex64((uint64_t)bars.count);
            uefi_puts("\r\n");
        }
    }
}

static efi_status_t fill_aarch64_acpi(struct boot_context *ctx,
                                      const struct uefi_boot_devpath_view *devpath,
                                      bool is_q8b)
{
    void *rsdp = find_config_table(&acpi_20_table_guid);
    efi_physical_address_t acpi_phys = 0;
    struct aarch64_acpi_info acpi = {0};
    EFI_STATUS status;

    if (!rsdp) {
        uefi_puts("UEFI-Q8B: missing ACPI 2.0 RSDP\r\n");
        return EFI_LOAD_ERROR;
    }

    uint64_t rsdp_phys = (uint64_t)(__UINTPTR_TYPE__)rsdp;
    uint32_t acpi_bytes = 0u;
    uint32_t acpi_pages = 0u;
    if (aarch64_acpi_measure_handoff(rsdp_phys,
                                     &acpi_bytes, &acpi_pages, &acpi) != 0 ||
        acpi_pages == 0u) {
        uefi_puts(is_q8b ? "UEFI-Q8B: ACPI measure failed\r\n"
                         : "UEFI-A64: ACPI measure failed\r\n");
        return EFI_LOAD_ERROR;
    }

    status = alloc_handoff_pages_typed((uintn_t)acpi_pages,
                                       EfiACPIReclaimMemory, &acpi_phys);
    if (EFI_ERROR(status)) {
        uefi_puts(is_q8b ? "UEFI-Q8B: ACPI handoff alloc failed\r\n"
                         : "UEFI-A64: ACPI handoff alloc failed\r\n");
        return status;
    }
    if (aarch64_acpi_pack_handoff(rsdp_phys,
                                  (void *)(__UINTPTR_TYPE__)acpi_phys,
                                  acpi_pages * (uint32_t)AARCH64_PAGE_SIZE,
                                  (uint64_t)acpi_phys, &acpi) != 0) {
        (void)BS->FreePages(acpi_phys, (uintn_t)acpi_pages);
        uefi_puts("UEFI-Q8B: ACPI pack failed\r\n");
        return EFI_LOAD_ERROR;
    }
    aarch64_acpi_phys = acpi_phys;
    aarch64_acpi_pages = (uintn_t)acpi_pages;

    ctx->firmware.acpi_rsdp = (uint64_t)acpi_phys;
    ctx->flags |= BOOT_CONTEXT_HAS_ACPI;

    ctx->early_mmio.console_base = acpi.spcr_base;
    {
        if (acpi.gicd_base == 0u ||
            acpi.gicd_base > ~UINT64_C(0) - UINT64_C(0x10000)) {
            (void)BS->FreePages(acpi_phys, (uintn_t)acpi_pages);
            aarch64_acpi_phys = 0;
            aarch64_acpi_pages = 0;
            uefi_puts("UEFI-Q8B: invalid ACPI GICD base\r\n");
            return EFI_LOAD_ERROR;
        }
        uint64_t win_start = acpi.gicd_base;
        uint64_t win_end = acpi.gicd_base + UINT64_C(0x10000);
        /* Include every MADT GICR discovery range; a GICC-only single-frame
         * redistributor descriptor reserves at least 256 KiB (0x40000) to
         * cover GICv4 VLPIS=1 frames.  Fail closed on overflow or block limit. */
        if (acpi.gicr_region_count != 0u) {
            for (uint32_t i = 0; i < acpi.gicr_region_count; i++) {
                uint64_t base = acpi.gicr_region[i].base;
                uint64_t size = acpi.gicr_region[i].size;
                if (acpi.gicr_region[i].from_gicc && size < UINT64_C(0x40000))
                    size = UINT64_C(0x40000);
                else if (size == 0u)
                    size = UINT64_C(0x100000);
                if (base == 0u)
                    continue;
                if (base > ~UINT64_C(0) - size) {
                    (void)BS->FreePages(acpi_phys, (uintn_t)acpi_pages);
                    aarch64_acpi_phys = 0;
                    aarch64_acpi_pages = 0;
                    uefi_puts("UEFI-Q8B: ACPI GICR range overflow\r\n");
                    return EFI_LOAD_ERROR;
                }
                uint64_t end = base + size;
                if (base < win_start)
                    win_start = base;
                if (end > win_end)
                    win_end = end;
            }
        } else if (acpi.gicr_base != 0u) {
            uint64_t gicr_span = acpi.gicr_len ? (uint64_t)acpi.gicr_len : UINT64_C(0x100000);
            if (acpi.gicr_base > ~UINT64_C(0) - gicr_span) {
                (void)BS->FreePages(acpi_phys, (uintn_t)acpi_pages);
                aarch64_acpi_phys = 0;
                aarch64_acpi_pages = 0;
                uefi_puts("UEFI-Q8B: ACPI GICR base overflow\r\n");
                return EFI_LOAD_ERROR;
            }
            uint64_t gicr_end = acpi.gicr_base + gicr_span;
            if (acpi.gicr_base < win_start)
                win_start = acpi.gicr_base;
            if (gicr_end > win_end)
                win_end = gicr_end;
        }
        /* Include ITS regions located within [0, 2 GiB) so they are mapped
         * as Device-nGnRnE in the early boot table and avoid AARCH64_PT_ECONFLICT. */
        for (uint32_t i = 0; i < acpi.its_count; i++) {
            uint64_t base = acpi.its[i].base_addr;
            uint64_t size = acpi.its[i].size ? acpi.its[i].size : UINT64_C(0x20000);
            if (base == 0u)
                continue;
            if (base > ~UINT64_C(0) - size) {
                (void)BS->FreePages(acpi_phys, (uintn_t)acpi_pages);
                aarch64_acpi_phys = 0;
                aarch64_acpi_pages = 0;
                uefi_puts("UEFI-Q8B: ACPI ITS range overflow\r\n");
                return EFI_LOAD_ERROR;
            }
            uint64_t end = base + size;
            if (end <= UINT64_C(0x80000000)) {
                uint64_t cand_start = base < win_start ? base : win_start;
                uint64_t cand_end = end > win_end ? end : win_end;
                if (cand_end <= ~UINT64_C(0) - UINT64_C(0x1fffff)) {
                    uint64_t ab = cand_start & ~UINT64_C(0x1fffff);
                    uint64_t ae = (cand_end + UINT64_C(0x1fffff)) & ~UINT64_C(0x1fffff);
                    if (((ae - ab) >> 21) <= UINT64_C(1024)) {
                        win_start = cand_start;
                        win_end = cand_end;
                    }
                }
            }
        }
        if (win_end > ~UINT64_C(0) - UINT64_C(0x1fffff)) {
            (void)BS->FreePages(acpi_phys, (uintn_t)acpi_pages);
            aarch64_acpi_phys = 0;
            aarch64_acpi_pages = 0;
            uefi_puts("UEFI-Q8B: ACPI early_mmio align overflow\r\n");
            return EFI_LOAD_ERROR;
        }
        uint64_t aligned_base = win_start & ~UINT64_C(0x1fffff);
        uint64_t aligned_end = (win_end + UINT64_C(0x1fffff)) & ~UINT64_C(0x1fffff);
        uint64_t blocks = (aligned_end - aligned_base) >> 21;
        if (aligned_end <= aligned_base || blocks == 0u || blocks > UINT64_C(1024)) {
            (void)BS->FreePages(acpi_phys, (uintn_t)acpi_pages);
            aarch64_acpi_phys = 0;
            aarch64_acpi_pages = 0;
            uefi_puts("UEFI-Q8B: ACPI early_mmio exceeds block limit\r\n");
            return EFI_LOAD_ERROR;
        }
        ctx->early_mmio.device_base = aligned_base;
        ctx->early_mmio.device_blocks = (uint32_t)blocks;
    }
    ctx->early_mmio.reserved = 0u;
    ctx->flags |= BOOT_CONTEXT_HAS_EARLY_MMIO |
                  BOOT_CONTEXT_CONSOLE_FIRMWARE_CONFIGURED;

    uefi_puts(is_q8b ? "UEFI-Q8B: ACPI packed gicd=" : "UEFI-A64: ACPI packed gicd=");
    uefi_put_hex64(acpi.gicd_base);
    uefi_puts(" gicr=");
    uefi_put_hex64(acpi.gicr_base);
    uefi_puts(" uart=");
    uefi_put_hex64(acpi.spcr_base);
    uefi_puts(acpi.aml_packed ? " aml=1\r\n" : " aml=0\r\n");
    if (acpi.tables_truncated)
        uefi_puts("UEFI-A64: warn: ACPI tables truncated at 32\r\n");
    if (!acpi.aml_packed)
        uefi_puts("UEFI-A64: warn: FADT missing HW_REDUCED_ACPI or DSDT; AML disabled\r\n");

    if (is_q8b) {
    /* Q8B SDHCI (TF card) qualification: independent of USB, driven purely
     * by the UEFI-selected boot device path. */
    {
        const struct q8b_sdhci_profile *sd_prof =
            q8b_sdhci_profile_lookup(Q8B_SDHCI_PROFILE_ID_DRAGON_Q8B);
        if (sd_prof && q8b_match_smbios(&sd_prof->smbios)) {
#ifdef OS01_Q8B_SDHCI_DIAG
            q8b_sdhci_diag_dump(sd_prof, devpath);
#endif
            if (devpath && devpath->bytes) {
                struct boot_device_info hd_info;
                int mrc = q8b_sdhci_match_devpath(sd_prof, devpath, &hd_info);
                if (mrc == -22) {
                    uefi_puts("UEFI-Q8B: SDHCI route matched without valid GPT HD\r\n");
                    return EFI_LOAD_ERROR;
                }
                if (mrc == 0) {
                    struct boot_q8b_sdhci_info sd_info = {
                        .profile_id = sd_prof->profile_id,
                        .reserved = 0u,
                    };
                    if (aarch64_boot_ext_append(ctx, BOOT_EXT_A64_Q8B_SDHCI, 1u,
                                                BOOT_EXT_FLAG_REQUIRED,
                                                &sd_info, sizeof(sd_info)) != BOOT_EXT_OK) {
                        uefi_puts("UEFI-Q8B: failed to append Q8B SDHCI boot_ext\r\n");
                        return EFI_LOAD_ERROR;
                    }
                    ctx->boot_device = hd_info;
                    ctx->flags |= BOOT_CONTEXT_HAS_BOOT_DEVICE;
                    uefi_puts("UEFI-Q8B: qualified SDHCI boot profile=1\r\n");
                }
            }
        }
    }

    /* Q8B USB qualification: only activates when a verified profile entry
     * matches both firmware identity and the current USB devpath. */
    {
        const struct q8b_usb_profile *prof = q8b_usb_profile_lookup(1u);
        if (prof && q8b_match_smbios(&prof->smbios) && devpath && devpath->bytes) {
            struct boot_device_info hd_info;
            int mrc = q8b_usb_match_devpath(prof, devpath, &hd_info);
            if (mrc == -22) {
                uefi_puts("UEFI-Q8B: USB route matched without valid GPT HD\r\n");
                return EFI_LOAD_ERROR;
            }
            if (mrc == 0) {
                struct boot_q8b_usb_info q8b_info = {
                    .profile_id = prof->profile_id,
                    .reserved = 0u,
                };
                if (aarch64_boot_ext_append(ctx, BOOT_EXT_A64_Q8B_USB, 1u,
                                            BOOT_EXT_FLAG_REQUIRED,
                                            &q8b_info, sizeof(q8b_info)) != BOOT_EXT_OK) {
                    uefi_puts("UEFI-Q8B: failed to append Q8B USB boot_ext\r\n");
                    return EFI_LOAD_ERROR;
                }
                ctx->boot_device = hd_info;
                ctx->flags |= BOOT_CONTEXT_HAS_BOOT_DEVICE;
                uefi_puts("UEFI-Q8B: qualified USB profile=1\r\n");
            }
        }
    }
    }

    q8b_collect_pci_allowlist(ctx);
    return capture_entropy(ctx);
}

static void capture_boot_time(struct boot_context *ctx)
{
    efi_time_t t;
    uint64_t cntpct = 0u;
    struct boot_time_info bt;

    if (!ctx || !RT || !RT->GetTime)
        return;
    memset(&t, 0, sizeof(t));
    if (EFI_ERROR(RT->GetTime(&t, NULL)))
        return;
    __asm__ __volatile__("isb\n\tmrs %0, cntpct_el0" : "=r"(cntpct));

    if (t.Year < 1970u || t.Year > 9999u ||
        t.Month < 1u || t.Month > 12u ||
        t.Day < 1u || t.Day > 31u ||
        t.Hour > 23u || t.Minute > 59u || t.Second > 59u ||
        t.Nanosecond >= UINT32_C(1000000000))
        return;

    memset(&bt, 0, sizeof(bt));
    bt.cntpct = cntpct;
    bt.year = t.Year;
    bt.month = t.Month;
    bt.day = t.Day;
    bt.hour = t.Hour;
    bt.minute = t.Minute;
    bt.second = t.Second;
    bt.flags = BOOT_TIME_FLAG_HAS_CNTPCT;
    bt.nanosecond = t.Nanosecond;
    bt.reserved = 0u;

    if (aarch64_boot_ext_append(ctx, BOOT_EXT_A64_BOOT_TIME, 1u, 0u,
                                &bt, sizeof(bt)) != BOOT_EXT_OK) {
        uefi_puts("UEFI-A64: warn: failed to append boot time boot_ext\r\n");
    }
}

static uint16_t ktest_bswap16(uint16_t x)
{
    return (uint16_t)((x << 8) | (x >> 8));
}

static uint32_t ktest_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

static uint16_t ktest_be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static int ktest_str_eq_n(const char *a, const char *b, size_t max_len)
{
    for (size_t i = 0; i < max_len; i++) {
        if (a[i] != b[i])
            return 0;
        if (a[i] == '\0')
            return 1;
    }
    return 1;
}

static void capture_ktest_config(struct boot_context *ctx,
                                 const void *fdt_blob, uint32_t fdt_size)
{
    uint64_t fw_base = 0u, fw_size = 0u;
    if (!aarch64_fdt_find_fw_cfg_mmio(fdt_blob, fdt_size, &fw_base, &fw_size))
        return;

    volatile uint16_t *sel_reg = (volatile uint16_t *)(uintptr_t)(fw_base + 0x08u);
    volatile uint8_t *data_reg = (volatile uint8_t *)(uintptr_t)(fw_base + 0x00u);

    *sel_reg = ktest_bswap16(0x0000u); /* FW_CFG_SIGNATURE */
    char sig[4];
    for (int i = 0; i < 4; i++)
        sig[i] = (char)*data_reg;
    if (!(sig[0] == 'Q' && sig[1] == 'E' && sig[2] == 'M' && sig[3] == 'U'))
        return;

    *sel_reg = ktest_bswap16(0x0019u); /* FW_CFG_FILE_DIR */
    uint8_t cnt_raw[4];
    for (int i = 0; i < 4; i++)
        cnt_raw[i] = *data_reg;
    uint32_t count = ktest_be32(cnt_raw);
    if (count > 256u)
        count = 256u;

    uint16_t f_sel = 0u;
    uint32_t f_size = 0u;
    int found = 0;
    for (uint32_t i = 0; i < count; i++) {
        uint8_t ent[64];
        for (int j = 0; j < 64; j++)
            ent[j] = *data_reg;
        if (!found && ktest_str_eq_n((const char *)(ent + 8), "opt/os01/test", 56)) {
            f_size = ktest_be32(ent);
            f_sel = ktest_be16(ent + 4);
            found = 1;
        }
    }
    if (!found || f_size == 0u)
        return;

    struct boot_ktest_config_info info;
    memset(&info, 0, sizeof(info));
    uint32_t to_read = (f_size < (BOOT_KTEST_CONFIG_MAX - 1u))
                           ? f_size
                           : (BOOT_KTEST_CONFIG_MAX - 1u);
    *sel_reg = ktest_bswap16(f_sel);
    for (uint32_t i = 0; i < to_read; i++)
        info.data[i] = (char)*data_reg;
    info.data[to_read] = '\0';
    info.len = to_read;
    info.reserved = 0u;

    if (aarch64_boot_ext_append(ctx, BOOT_EXT_A64_KTEST_CONFIG, 1u, 0u,
                                &info, sizeof(info)) != BOOT_EXT_OK) {
        uefi_puts("UEFI-A64: warn: failed to append ktest config boot_ext\r\n");
    }
}

efi_status_t arch_fill_firmware(struct boot_context *ctx,
                                const struct uefi_boot_config *config,
                                const struct uefi_boot_devpath_view *devpath)
{
    efi_physical_address_t fdt_phys = 0;
    uintn_t fdt_pages = 0;
    uint32_t fdt_size = 0;
    const char *required_compat = NULL;
    uint64_t fw_console_pa = 0u;
    struct aarch64_early_mmio_handoff early_mmio;
    enum aarch64_fdt_scan_result scan_rc;
    EFI_STATUS status;

    if (config && (config->platform == UEFI_BOOT_PLATFORM_DRAGON_Q8B ||
                   config->platform == UEFI_BOOT_PLATFORM_OPI6PLUS)) {
        status = fill_aarch64_acpi(ctx, devpath,
                                   config->platform == UEFI_BOOT_PLATFORM_DRAGON_Q8B);
        if (!EFI_ERROR(status))
            capture_boot_time(ctx);
        return status;
    }

    status = load_and_copy_fdt(config, &fdt_phys, &fdt_pages, &fdt_size);
    if (status == EFI_NOT_FOUND &&
        (!config || config->platform != UEFI_BOOT_PLATFORM_RPI5) &&
        find_config_table(&acpi_20_table_guid) != NULL) {
        status = fill_aarch64_acpi(ctx, devpath, false);
        if (!EFI_ERROR(status))
            capture_boot_time(ctx);
        return status;
    }
    if (EFI_ERROR(status))
        return status;

    aarch64_fdt_phys = fdt_phys;
    aarch64_fdt_pages = fdt_pages;
    ctx->firmware.dtb = (uint64_t)fdt_phys;
    ctx->flags |= BOOT_CONTEXT_HAS_DTB;

    if (config) {
        if (config->platform == UEFI_BOOT_PLATFORM_QEMU_VIRT)
            required_compat = "linux,dummy-virt";
        else if (config->platform == UEFI_BOOT_PLATFORM_RPI5)
            required_compat = "raspberrypi,5-model-b";

        if (config->console == UEFI_BOOT_CONSOLE_RP1_HEADER) {
            fw_console_pa = UINT64_C(0x1f00030000);
            s_rp1_console_pa = fw_console_pa;
        }
    }

    scan_rc = aarch64_fdt_boot_scan((const void *)(uintptr_t)fdt_phys, fdt_size,
                                    required_compat, fw_console_pa, &early_mmio);
    if (scan_rc == AARCH64_FDT_SCAN_PLATFORM_MISMATCH) {
        uefi_puts("UEFI-A64: platform mismatch\r\n");
        return EFI_LOAD_ERROR;
    }
    if (scan_rc != AARCH64_FDT_SCAN_OK) {
        uefi_puts("UEFI-A64: DTB missing early MMIO\r\n");
        return EFI_LOAD_ERROR;
    }

    ctx->early_mmio.console_base = early_mmio.console_base;
    ctx->early_mmio.device_base = early_mmio.device_base;
    ctx->early_mmio.device_blocks = early_mmio.device_blocks;
    ctx->early_mmio.reserved =
        (config && config->platform == UEFI_BOOT_PLATFORM_RPI5)
            ? (uint32_t)(UINT64_C(0x2000000000) >> 21)
            : 0u;
    ctx->flags |= BOOT_CONTEXT_HAS_EARLY_MMIO;
    if (fw_console_pa != 0u) {
        struct boot_rp1_pci_info rp1_tmp;
        ctx->flags |= BOOT_CONTEXT_CONSOLE_FIRMWARE_CONFIGURED;
        if (uefi_rp1_pci_capture(&rp1_tmp) == 0) {
            if (aarch64_boot_ext_append(ctx, BOOT_EXT_A64_RP1_PCI, 1u, 0u,
                                        &rp1_tmp, sizeof(rp1_tmp)) != BOOT_EXT_OK) {
                uefi_puts("UEFI-A64: failed to append RP1 PCI boot_ext\r\n");
                return EFI_LOAD_ERROR;
            }
        }
    }

    capture_boot_time(ctx);
    if (config && config->platform == UEFI_BOOT_PLATFORM_QEMU_VIRT)
        capture_ktest_config(ctx, (const void *)(uintptr_t)fdt_phys, fdt_size);
    status = capture_entropy(ctx);
    return status;
}

void arch_memory_buffer(efi_physical_address_t *phys_out,
                        uint64_t *capacity_out)
{
    uintn_t map_size = 0, map_key = 0, desc_size = 0;
    uint32_t desc_version = 0;
    uint64_t slack_bytes;
    uint64_t total_bytes;
    uintn_t pages;
    efi_physical_address_t mmap_phys = 0;
    EFI_STATUS status;

    if (aarch64_mmap_phys) {
        (void)BS->FreePages(aarch64_mmap_phys, aarch64_mmap_pages);
        aarch64_mmap_phys = 0;
        aarch64_mmap_pages = 0;
    }

    status = BS->GetMemoryMap(&map_size, NULL, &map_key,
                              &desc_size, &desc_version);
    if (status != EFI_BUFFER_TOO_SMALL || desc_size == 0) {
        *phys_out = 0;
        *capacity_out = 0;
        return;
    }

    if ((uint64_t)desc_size > (~UINT64_C(0)) / AARCH64_MMAP_SLACK_ENTRIES) {
        *phys_out = 0;
        *capacity_out = 0;
        return;
    }
    slack_bytes = (uint64_t)desc_size * AARCH64_MMAP_SLACK_ENTRIES;
    if ((uint64_t)map_size > (~UINT64_C(0)) - slack_bytes) {
        *phys_out = 0;
        *capacity_out = 0;
        return;
    }
    total_bytes = (uint64_t)map_size + slack_bytes;
    pages = (uintn_t)((total_bytes + AARCH64_PAGE_SIZE - 1) / AARCH64_PAGE_SIZE);
    if (pages < AARCH64_MMAP_MIN_PAGES)
        pages = AARCH64_MMAP_MIN_PAGES;

    status = alloc_handoff_pages(pages, &mmap_phys);
    if (EFI_ERROR(status)) {
        *phys_out = 0;
        *capacity_out = 0;
        return;
    }

    aarch64_mmap_phys = mmap_phys;
    aarch64_mmap_pages = pages;
    *phys_out = mmap_phys;
    *capacity_out = (uint64_t)pages * AARCH64_PAGE_SIZE;
}

static int range_overlaps_mmio(uint64_t start, uint64_t size,
                               const struct boot_context *ctx)
{
    uint64_t end;
    uint64_t win_base = ctx->early_mmio.device_base;
    uint64_t win_end = win_base + ((uint64_t)ctx->early_mmio.device_blocks << 21);

    if (size == 0u || start > (~UINT64_C(0)) - size)
        return 1;
    end = start + size;
    if (start < win_end && win_base < end)
        return 1;
    if ((ctx->flags & BOOT_CONTEXT_CONSOLE_FIRMWARE_CONFIGURED) != 0u) {
        uint64_t cbase = ctx->early_mmio.console_base & ~UINT64_C(0x1fffff);
        uint64_t cend = cbase + UINT64_C(0x200000);
        if (start < cend && cbase < end)
            return 1;
    }
    return 0;
}

efi_status_t arch_build_memory(struct boot_context *ctx,
                               efi_physical_address_t desc_phys,
                               uintn_t desc_size, uintn_t desc_count,
                               uint32_t desc_version)
{
    ctx->memory.entries = desc_phys;
    ctx->memory.entry_count = (uint32_t)desc_count;
    ctx->memory.entry_size = (uint32_t)desc_size;
    ctx->memory.format = BOOT_MEMORY_FORMAT_UEFI_RAW;
    ctx->memory.descriptor_version = desc_version;
    ctx->flags |= BOOT_CONTEXT_HAS_MEMORY_MAP;

    if (!aarch64_early_mmio_map_safe(ctx) ||
        aarch64_trampoline_phys == 0 ||
        range_overlaps_mmio((uint64_t)aarch64_trampoline_phys,
                            (uint64_t)AARCH64_PAGE_SIZE, ctx) ||
        range_overlaps_mmio((uint64_t)aarch64_ctx_phys,
                            (uint64_t)AARCH64_PAGE_SIZE, ctx) ||
        (aarch64_fdt_pages != 0 &&
         range_overlaps_mmio((uint64_t)aarch64_fdt_phys,
                             (uint64_t)aarch64_fdt_pages * AARCH64_PAGE_SIZE, ctx)) ||
        (aarch64_acpi_phys != 0 &&
         range_overlaps_mmio((uint64_t)aarch64_acpi_phys,
                             (uint64_t)aarch64_acpi_pages * AARCH64_PAGE_SIZE, ctx)) ||
        range_overlaps_mmio((uint64_t)aarch64_mmap_phys,
                            (uint64_t)aarch64_mmap_pages * AARCH64_PAGE_SIZE, ctx) ||
        (aarch64_ext_state.ext_pages != 0u &&
         range_overlaps_mmio(aarch64_ext_state.ext_phys,
                             (uint64_t)aarch64_ext_state.ext_pages * AARCH64_PAGE_SIZE, ctx)))
        return EFI_SECURITY_VIOLATION;

    if ((ctx->flags & BOOT_CONTEXT_HAS_EXT) != 0u &&
        !boot_ext_validate_stream((const void *)(uintptr_t)ctx->ext.phys,
                                  ctx->ext.size)) {
        uefi_puts("UEFI-A64: corrupt boot_ext TLV stream before EBS\r\n");
        return EFI_LOAD_ERROR;
    }

#if defined(AARCH64_FIRMWARE_CONSOLE_PA) && AARCH64_FW_CONSOLE_BEACON
    {
        /* One round per GetMemoryMap → ExitBootServices attempt. */
        static unsigned ebs_attempts;
        ++ebs_attempts;
        fb_beacon_bar(3);                 /* memory map obtained */
        fb_beacon_retry(ebs_attempts);    /* second-row attempt marker */
        pre_ebs_uart_mark((uint64_t)AARCH64_FIRMWARE_CONSOLE_PA, 'P');
        pre_ebs_uart_mark(UINT64_C(0x1f00030000), 'Q');
    }
#endif
    return EFI_SUCCESS;
}

void arch_release(void)
{
    release_kernel_allocations();
    if (aarch64_trampoline_phys != 0) {
        (void)BS->FreePages(aarch64_trampoline_phys, 1);
        aarch64_trampoline_phys = 0;
    }
    if (aarch64_mmap_phys) {
        (void)BS->FreePages(aarch64_mmap_phys, aarch64_mmap_pages);
        aarch64_mmap_phys = 0;
        aarch64_mmap_pages = 0;
    }
    if (aarch64_fdt_phys) {
        (void)BS->FreePages(aarch64_fdt_phys, aarch64_fdt_pages);
        aarch64_fdt_phys = 0;
        aarch64_fdt_pages = 0;
    }
    if (aarch64_acpi_phys) {
        (void)BS->FreePages(aarch64_acpi_phys, aarch64_acpi_pages);
        aarch64_acpi_phys = 0;
        aarch64_acpi_pages = 0;
    }
    aarch64_ext_alloc_release(&aarch64_ext_state, &aarch64_uefi_ext_ops, NULL);
    if (aarch64_ctx_phys) {
        (void)BS->FreePages(aarch64_ctx_phys, 1);
        aarch64_ctx_phys = 0;
    }
}

void arch_puts(const char *s)
{
    uefi_puts(s);
}

/* Cache maintenance for the handoff.
 *
 * The kernel's first instructions run at EL1 with the MMU off, so its
 * fetches and data reads bypass the caches and see DRAM directly. Every
 * byte this loader wrote (kernel image, boot_context, FDT copy, memory
 * map, trampoline) went through cacheable UEFI mappings and may still be
 * dirty in the D-cache. Without a clean to the point of coherency the
 * kernel executes stale DRAM (undefined instruction -> firmware VBAR ->
 * hang) or reads a stale boot_context. QEMU does not model caches, so this
 * only shows up on hardware. Per-VA `dc civac` over the exact regions
 * avoids depending on cache geometry from CCSIDR. */

static uint64_t hw_read_ctr(void *ctx)
{
    (void)ctx;
    uint64_t ctr;
    __asm__ __volatile__("mrs %0, ctr_el0" : "=r"(ctr));
    return ctr;
}

static void hw_dc_civac(void *ctx, uint64_t addr)
{
    (void)ctx;
    __asm__ __volatile__("dc civac, %0" :: "r"(addr) : "memory");
}

static void hw_dsb_sy(void *ctx)
{
    (void)ctx;
    __asm__ __volatile__("dsb sy" ::: "memory");
}

static void hw_ic_iallu(void *ctx)
{
    (void)ctx;
    __asm__ __volatile__("ic iallu" ::: "memory");
}

static void hw_isb(void *ctx)
{
    (void)ctx;
    __asm__ __volatile__("isb" ::: "memory");
}

static void flush_handoff_caches(void)
{
    const struct aarch64_handoff_cache_regions regions = {
        .boot_block_base = 0u,
        .boot_block_size = 0u,
        .kernel_spans = kernel_cache_spans,
        .kernel_span_count = (uint32_t)kernel_allocation_count,
        .trampoline_base = (uint64_t)aarch64_trampoline_phys,
        .page_size = (uint64_t)AARCH64_PAGE_SIZE,
        .ctx_phys = (uint64_t)aarch64_ctx_phys,
        .fdt_phys = (uint64_t)(aarch64_fdt_phys ? aarch64_fdt_phys : aarch64_acpi_phys),
        .fdt_pages = (uint64_t)(aarch64_fdt_phys ? aarch64_fdt_pages : aarch64_acpi_pages),
        .mmap_phys = (uint64_t)aarch64_mmap_phys,
        .mmap_pages = (uint64_t)aarch64_mmap_pages,
        .ext_phys = aarch64_ext_state.ext_phys,
        .ext_pages = (uint64_t)aarch64_ext_state.ext_pages,
    };
    const struct aarch64_cache_ops hw_ops = {
        .read_ctr = hw_read_ctr,
        .dc_civac = hw_dc_civac,
        .dsb_sy = hw_dsb_sy,
        .ic_iallu = hw_ic_iallu,
        .isb = hw_isb,
    };

    aarch64_flush_handoff_caches(&regions, &hw_ops, NULL);
}

__attribute__((noreturn)) void arch_enter_kernel(uint64_t entry,
                                                 uint64_t context_phys)
{
    flush_handoff_caches();
    aarch64_enter_kernel(entry, context_phys, (uint64_t)aarch64_trampoline_phys);
}
