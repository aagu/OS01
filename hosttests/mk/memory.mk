# ── Memory Subsystem Host Tests (spec §5) ───────────────────────



# Basic PMM tests
$(TEST_BLD)/test_pmm_basic.elf: $(TEST_BLD)/test_pmm_basic.o $(LIBC_OBJS) $(MOCK_OBJS)
	$(HOST_CC) -o $@ $^

# PMM RAM-relative index
PMM_SHADOW_INC := -I$(TEST_MOCK)/pmm_include

$(TEST_BLD)/pmm_production.o: $(TESTS_DIR)/kernel/memory/pmm.c \
		$(TEST_MOCK)/pmm_include/arch/spinlock.h \
		$(TEST_MOCK)/pmm_include/arch/cpu.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(PMM_SHADOW_INC) $(KERNEL_INC) $(LIBC_INC) -c $< -o $@

# mm-architecture-boundaries Task 4: the weak pmm_arch.c default is
# gone — every pmm_arch_* hook is a per-arch strong definition.  Host
# fixtures link combinations of REAL production strategy objects and
# narrowly-scoped fixture stubs:
#   pmm_reserve_production.o     real x86 legacy-prefix reservation
#   pmm_arch_arm_production.o    real ARM normalize + zone split
#   pmm_arch_normalize_stub.o    fixture: normalize -> 0 (fatal)
#   pmm_arch_zone_stub.o         fixture: zone_split -> UINT64_MAX
#   aarch64_ram_map_stub.o       fixture: NULL unpublished RAM map
$(TEST_BLD)/pmm_reserve_production.o: $(TESTS_DIR)/kernel/arch/x86_64/memory/pmm_reserve.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(PMM_SHADOW_INC) $(KERNEL_INC) -c $< -o $@

$(TEST_BLD)/pmm_arch_arm_production.o: $(TESTS_DIR)/kernel/arch/aarch64/memory/pmm_arch.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(PMM_SHADOW_INC) $(KERNEL_INC) -c $< -o $@

$(TEST_BLD)/pmm_arch_normalize_stub.o: $(TEST_MOCK)/pmm_arch_fixture.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(PMM_SHADOW_INC) $(KERNEL_INC) -DPMM_FIXTURE_NORMALIZE -c $< -o $@

$(TEST_BLD)/pmm_arch_zone_stub.o: $(TEST_MOCK)/pmm_arch_fixture.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(PMM_SHADOW_INC) $(KERNEL_INC) -DPMM_FIXTURE_ZONE_SPLIT -c $< -o $@

$(TEST_BLD)/aarch64_ram_map_stub.o: $(TEST_MOCK)/aarch64_ram_map_stub.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(KERNEL_INC) -c $< -o $@

$(TEST_BLD)/test_pmm_ram_rel_index.o: $(TEST_CASES)/test_pmm_ram_rel_index.c \
		$(TESTS_DIR)/kernel/include/memory/pmm.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(KERNEL_INC) -I$(TEST_INC) -c $< -o $@

$(TEST_BLD)/test_pmm_ram_rel_index.elf: $(TEST_BLD)/test_pmm_ram_rel_index.o \
		$(TEST_BLD)/pmm_production.o \
		$(TEST_BLD)/pmm_reserve_production.o \
		$(TEST_BLD)/pmm_arch_normalize_stub.o \
		$(TEST_BLD)/pmm_arch_zone_stub.o \
		$(TEST_BLD)/pmm_boot_production.o
	$(HOST_CC) -o $@ $^

# Slab layout compute
$(TEST_BLD)/test_slab_layout_compute.o: $(TEST_CASES)/test_slab_layout_compute.c \
		$(TESTS_DIR)/kernel/include/memory/slab.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(KERNEL_INC) -I$(TEST_INC) $(FRAMEWORK_INC) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/slab_test_stubs.o: $(TEST_MOCK)/slab_test_stubs.c \
		$(TESTS_DIR)/kernel/include/memory/slab.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(KERNEL_INC) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/test_slab_layout_compute.elf: $(TEST_BLD)/test_slab_layout_compute.o \
		$(TEST_BLD)/slab_test_stubs.o \
		$(LIBC_OBJS) $(MOCK_OBJS)
	$(HOST_CC) -o $@ $^

# Slab lock path
$(TEST_BLD)/test_slab_lock_path.o: $(TEST_CASES)/test_slab_lock_path.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) -DOS01_KERNEL_SRC=\"$(TESTS_DIR)\" -I$(TEST_INC) $(FRAMEWORK_INC) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/test_slab_lock_path.elf: $(TEST_BLD)/test_slab_lock_path.o \
		$(LIBC_OBJS) $(MOCK_OBJS)
	$(HOST_CC) -o $@ $^

# Brk pages
BRK_HOST_CFLAGS := $(HOST_CFLAGS) $(LIBC_INC) \
                   $(KERNEL_INC) \
                   -include $(TEST_MOCK)/brk/brk_runtime.h \
                   -I$(TEST_MOCK) -I$(TEST_INC) \
                   -I$(TEST_MOCK)/brk

$(TEST_BLD)/brk_brk_production.o: $(TESTS_DIR)/kernel/arch/x86_64/memory/brk.c \
		$(TESTS_DIR)/kernel/include/memory/vma.h \
		$(TESTS_DIR)/kernel/include/memory/vm_area.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/vma.h \
		$(TEST_MOCK)/brk/brk_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BRK_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/vm_area_brk_production.o: $(TESTS_DIR)/kernel/memory/vm_area.c \
		$(TESTS_DIR)/kernel/include/memory/vm_area.h \
		$(TESTS_DIR)/kernel/include/memory/vma.h \
		$(TEST_MOCK)/brk/brk_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BRK_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/user_vm_fault_brk_production.o: $(TESTS_DIR)/kernel/memory/user_vm_fault.c \
		$(TESTS_DIR)/kernel/include/memory/user_vm_fault.h \
		$(TESTS_DIR)/kernel/include/memory/user_vm_range.h \
		$(TESTS_DIR)/kernel/include/memory/vma.h \
		$(TEST_MOCK)/brk/brk_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BRK_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/user_vm_cow_brk_production.o: $(TESTS_DIR)/kernel/memory/user_vm_cow.c \
		$(TESTS_DIR)/kernel/include/memory/user_vm_cow.h \
		$(TESTS_DIR)/kernel/include/memory/user_resident.h \
		$(TEST_MOCK)/brk/brk_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BRK_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/user_vm_heap_brk_production.o: $(TESTS_DIR)/kernel/memory/user_vm_heap.c \
		$(TESTS_DIR)/kernel/include/memory/user_vm_heap.h \
		$(TESTS_DIR)/kernel/include/memory/user_vm_cow.h \
		$(TESTS_DIR)/kernel/include/memory/user_vm_fault.h \
		$(TEST_MOCK)/brk/brk_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BRK_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/brk_stubs.o: $(TEST_MOCK)/brk/brk_stubs.c \
		$(TEST_MOCK)/brk/brk_stubs.h \
		$(TEST_MOCK)/brk/brk_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BRK_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_brk_pages.o: $(TEST_CASES)/test_brk_pages.c \
		$(TEST_MOCK)/brk/brk_stubs.h \
		$(TEST_INC)/mock_core.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BRK_HOST_CFLAGS) $(FRAMEWORK_INC) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/test_brk_pages.elf: $(TEST_BLD)/test_brk_pages.o \
		$(TEST_BLD)/brk_brk_production.o \
		$(TEST_BLD)/vm_area_brk_production.o \
		$(TEST_BLD)/user_vm_fault_brk_production.o \
		$(TEST_BLD)/user_vm_cow_brk_production.o \
		$(TEST_BLD)/user_vm_heap_brk_production.o \
		$(TEST_BLD)/user_resident_production.o \
		$(MOCK_PROFILE_mm-brk)
	$(HOST_CC) -o $@ $^

# SYS_brk dispatcher: the production syscall TU is linked so the
# delegation contract is observed by running it, not by grepping it.
$(TEST_BLD)/sys_mm_production.o: $(TESTS_DIR)/kernel/syscall/sys_mm.c \
		$(TESTS_DIR)/kernel/include/memory/vma.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/vma.h \
		$(TESTS_DIR)/kernel/include/uapi/syscall.h \
		$(TEST_MOCK)/brk/brk_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BRK_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_sys_brk_dispatch.o: $(TEST_CASES)/test_sys_brk_dispatch.c \
		$(TEST_MOCK)/brk/brk_stubs.h \
		$(TEST_INC)/mock_core.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BRK_HOST_CFLAGS) $(FRAMEWORK_INC) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/test_sys_brk_dispatch.elf: $(TEST_BLD)/test_sys_brk_dispatch.o \
		$(TEST_BLD)/sys_mm_production.o \
		$(TEST_BLD)/brk_brk_production.o \
		$(TEST_BLD)/vm_area_brk_production.o \
		$(TEST_BLD)/user_vm_fault_brk_production.o \
		$(TEST_BLD)/user_vm_cow_brk_production.o \
		$(TEST_BLD)/user_vm_heap_brk_production.o \
		$(TEST_BLD)/user_resident_production.o \
		$(MOCK_PROFILE_mm-brk)
	$(HOST_CC) -o $@ $^

# Protected ranges
PRANGES_HOST_CFLAGS := $(HOST_CFLAGS) $(LIBC_INC) \
                       $(KERNEL_INC) \
                       -include $(TEST_MOCK)/pranges/pranges_runtime.h \
                       -I$(TEST_MOCK) -I$(TEST_INC) \
                       -I$(TEST_MOCK)/pranges

$(TEST_BLD)/brk_pranges_production.o: $(TESTS_DIR)/kernel/arch/x86_64/memory/brk.c \
		$(TESTS_DIR)/kernel/include/memory/vma.h \
		$(TESTS_DIR)/kernel/include/memory/vm_area.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/vma.h \
		$(TEST_MOCK)/pranges/pranges_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(PRANGES_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/mmap_pranges_production.o: $(TESTS_DIR)/kernel/arch/x86_64/memory/mmap.c \
		$(TESTS_DIR)/kernel/include/memory/vma.h \
		$(TESTS_DIR)/kernel/include/memory/vm_area.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/vma.h \
		$(TEST_MOCK)/pranges/pranges_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(PRANGES_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/vma_pranges_production.o: $(TESTS_DIR)/kernel/arch/x86_64/memory/vma.c \
		$(TESTS_DIR)/kernel/include/memory/vma.h \
		$(TESTS_DIR)/kernel/include/memory/vm_area.h \
		$(TEST_MOCK)/pranges/pranges_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(PRANGES_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/vm_area_pranges_production.o: $(TESTS_DIR)/kernel/memory/vm_area.c \
		$(TESTS_DIR)/kernel/include/memory/vm_area.h \
		$(TESTS_DIR)/kernel/include/memory/vma.h \
		$(TEST_MOCK)/pranges/pranges_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(PRANGES_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/user_vm_range_pranges_production.o: $(TESTS_DIR)/kernel/memory/user_vm_range.c \
		$(TESTS_DIR)/kernel/include/memory/user_vm_range.h \
		$(TESTS_DIR)/kernel/include/memory/vm_area.h \
		$(TESTS_DIR)/kernel/include/memory/vma.h \
		$(TEST_MOCK)/pranges/pranges_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(PRANGES_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/user_vm_fault_pranges_production.o: $(TESTS_DIR)/kernel/memory/user_vm_fault.c \
		$(TESTS_DIR)/kernel/include/memory/user_vm_fault.h \
		$(TESTS_DIR)/kernel/include/memory/user_vm_range.h \
		$(TESTS_DIR)/kernel/include/memory/vma.h \
		$(TEST_MOCK)/pranges/pranges_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(PRANGES_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/user_vm_cow_pranges_production.o: $(TESTS_DIR)/kernel/memory/user_vm_cow.c \
		$(TESTS_DIR)/kernel/include/memory/user_vm_cow.h \
		$(TESTS_DIR)/kernel/include/memory/user_resident.h \
		$(TEST_MOCK)/pranges/pranges_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(PRANGES_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/user_vm_heap_pranges_production.o: $(TESTS_DIR)/kernel/memory/user_vm_heap.c \
		$(TESTS_DIR)/kernel/include/memory/user_vm_heap.h \
		$(TESTS_DIR)/kernel/include/memory/user_vm_cow.h \
		$(TESTS_DIR)/kernel/include/memory/user_vm_fault.h \
		$(TEST_MOCK)/pranges/pranges_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(PRANGES_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/pranges_stubs.o: $(TEST_MOCK)/pranges/pranges_stubs.c \
		$(TEST_MOCK)/pranges/pranges_stubs.h \
		$(TEST_MOCK)/pranges/pranges_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(PRANGES_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_user_protected_ranges.o: $(TEST_CASES)/test_user_protected_ranges.c \
		$(TEST_MOCK)/pranges/pranges_stubs.h \
		$(TEST_INC)/mock_core.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(PRANGES_HOST_CFLAGS) $(FRAMEWORK_INC) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/test_user_protected_ranges.elf: $(TEST_BLD)/test_user_protected_ranges.o \
		$(TEST_BLD)/brk_pranges_production.o \
		$(TEST_BLD)/mmap_pranges_production.o \
		$(TEST_BLD)/vma_pranges_production.o \
		$(TEST_BLD)/vm_area_pranges_production.o \
		$(TEST_BLD)/user_vm_range_pranges_production.o \
		$(TEST_BLD)/user_vm_fault_pranges_production.o \
		$(TEST_BLD)/user_vm_cow_pranges_production.o \
		$(TEST_BLD)/user_vm_heap_pranges_production.o \
		$(TEST_BLD)/user_resident_production.o \
		$(MOCK_PROFILE_mm-pranges)
	$(HOST_CC) -o $@ $^

# User write COW
UWRITE_COW_HOST_CFLAGS := $(HOST_CFLAGS) $(LIBC_INC) \
                              $(KERNEL_INC) \
                              -include $(TEST_MOCK)/uwrite_cow/uwrite_cow_runtime.h \
                              -I$(TEST_MOCK) -I$(TEST_INC) \
                              -I$(TEST_MOCK)/uwrite_cow

$(TEST_BLD)/uaccess_uwrite_cow_production.o: $(TESTS_DIR)/kernel/arch/x86_64/memory/uaccess.c \
		$(TESTS_DIR)/kernel/include/memory/uaccess.h \
		$(TEST_MOCK)/uwrite_cow/uwrite_cow_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(UWRITE_COW_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/vm_area_uwrite_cow_production.o: $(TESTS_DIR)/kernel/memory/vm_area.c \
		$(TESTS_DIR)/kernel/include/memory/vm_area.h \
		$(TESTS_DIR)/kernel/include/memory/vma.h \
		$(TEST_MOCK)/uwrite_cow/uwrite_cow_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(UWRITE_COW_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/user_vm_fault_uwrite_cow_production.o: $(TESTS_DIR)/kernel/memory/user_vm_fault.c \
		$(TESTS_DIR)/kernel/include/memory/user_vm_fault.h \
		$(TESTS_DIR)/kernel/include/memory/user_vm_range.h \
		$(TESTS_DIR)/kernel/include/memory/vma.h \
		$(TEST_MOCK)/uwrite_cow/uwrite_cow_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(UWRITE_COW_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/user_vm_cow_uwrite_cow_production.o: $(TESTS_DIR)/kernel/memory/user_vm_cow.c \
		$(TESTS_DIR)/kernel/include/memory/user_vm_cow.h \
		$(TESTS_DIR)/kernel/include/memory/user_resident.h \
		$(TEST_MOCK)/uwrite_cow/uwrite_cow_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(UWRITE_COW_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/uwrite_cow_stubs.o: $(TEST_MOCK)/uwrite_cow/uwrite_cow_stubs.c \
		$(TEST_MOCK)/uwrite_cow/uwrite_cow_stubs.h \
		$(TEST_MOCK)/uwrite_cow/uwrite_cow_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(UWRITE_COW_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_user_write_cow.o: $(TEST_CASES)/test_user_write_cow.c \
		$(TEST_MOCK)/uwrite_cow/uwrite_cow_stubs.h \
		$(TEST_INC)/mock_core.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(UWRITE_COW_HOST_CFLAGS) $(FRAMEWORK_INC) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/test_user_write_cow.elf: $(TEST_BLD)/test_user_write_cow.o \
		$(TEST_BLD)/uaccess_uwrite_cow_production.o \
		$(TEST_BLD)/vm_area_uwrite_cow_production.o \
		$(TEST_BLD)/user_vm_fault_uwrite_cow_production.o \
		$(TEST_BLD)/user_vm_cow_uwrite_cow_production.o \
		$(TEST_BLD)/user_resident_production.o \
		$(MOCK_PROFILE_mm-uwrite-cow)
	$(HOST_CC) -o $@ $^

# PMM boot layout calculator
PMM_BOOT_HOST_CFLAGS := $(HOST_CFLAGS) $(KERNEL_INC) -I$(TEST_INC) \
                        -include $(TEST_MOCK)/test_platform.h

$(TEST_BLD)/pmm_boot_production.o: $(TESTS_DIR)/kernel/memory/pmm_boot.c \
		$(TESTS_DIR)/kernel/include/memory/pmm_boot.h \
		$(TESTS_DIR)/kernel/include/memory/pmm.h \
		$(TESTS_DIR)/kernel/include/memory/memory_map.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(PMM_BOOT_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_page_table_layout.o: $(TEST_CASES)/test_page_table_layout.c \
		$(TESTS_DIR)/kernel/include/memory/pmm_boot.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(PMM_BOOT_HOST_CFLAGS) $(FRAMEWORK_INC) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/test_page_table_layout.elf: $(TEST_BLD)/test_page_table_layout.o \
		$(TEST_BLD)/pmm_boot_production.o
	$(HOST_CC) -o $@ $^

.PHONY: test-page-table-layout
test-page-table-layout: $(TEST_BLD)/test_page_table_layout.elf $(TEST_BLD)/test_page_table_runner.elf
	$(TEST_BLD)/test_page_table_layout.elf
	$(TEST_BLD)/test_page_table_runner.elf

# PMM boot reservation
PMM_RESERVATION_TEST_CFLAGS := $(HOST_CFLAGS) $(PMM_SHADOW_INC) $(KERNEL_INC) \
                               -I$(TEST_INC) $(FRAMEWORK_INC) $(LIBC_INC)

$(TEST_BLD)/test_page_table_reservation.o: $(TEST_CASES)/test_page_table_reservation.c \
		$(TESTS_DIR)/kernel/include/memory/pmm.h \
		$(TESTS_DIR)/kernel/include/memory/pmm_arch.h \
		$(TESTS_DIR)/kernel/include/memory/pmm_boot.h \
		$(TESTS_DIR)/kernel/include/memory/memory_map.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(PMM_RESERVATION_TEST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_page_table_reservation.elf: $(TEST_BLD)/test_page_table_reservation.o \
		$(TEST_BLD)/pmm_production.o \
		$(TEST_BLD)/pmm_reserve_production.o \
		$(TEST_BLD)/pmm_arch_normalize_stub.o \
		$(TEST_BLD)/pmm_arch_zone_stub.o \
		$(TEST_BLD)/pmm_boot_production.o
	$(HOST_CC) -o $@ $^

.PHONY: test-page-table-reservation
test-page-table-reservation: $(TEST_BLD)/test_page_table_reservation.elf
	$<

# Early arena
EARLY_ARENA_HOST_CFLAGS := $(HOST_CFLAGS) $(PMM_SHADOW_INC) $(KERNEL_INC) \
                           -I$(TEST_INC) $(LIBC_INC)

$(TEST_BLD)/early_arena_production.o: $(TESTS_DIR)/kernel/arch/aarch64/memory/early_arena.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/early_arena.h \
		$(TESTS_DIR)/kernel/include/memory/pmm.h \
		$(TESTS_DIR)/kernel/include/memory/pmm_boot.h \
		$(TESTS_DIR)/kernel/include/memory/memory_map.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(EARLY_ARENA_HOST_CFLAGS) -c $< -o $@
$(TEST_BLD)/device_window_production.o: \
		$(TESTS_DIR)/kernel/arch/aarch64/memory/device_window.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/device_window.h \
		$(TESTS_DIR)/shared/include/core/bootinfo.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(EARLY_ARENA_HOST_CFLAGS) -c $< -o $@

LINK_CFLAGS_aarch64-device-window = $(EARLY_ARENA_HOST_CFLAGS) $(FRAMEWORK_INC) $(LIBC_INC)
LINK_GROUP_aarch64-device-window := \
    $(TEST_BLD)/device_window_production.o


$(TEST_BLD)/test_early_arena.o: $(TEST_CASES)/test_early_arena.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/early_arena.h \
		$(TESTS_DIR)/kernel/include/memory/pmm.h \
		$(TESTS_DIR)/kernel/include/memory/pmm_boot.h \
		$(TESTS_DIR)/kernel/include/memory/memory_map.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(EARLY_ARENA_HOST_CFLAGS) $(FRAMEWORK_INC) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/test_early_arena.elf: $(TEST_BLD)/test_early_arena.o \
		$(TEST_BLD)/device_window_production.o \
		$(TEST_BLD)/early_arena_production.o \
		$(TEST_BLD)/pmm_production.o \
		$(TEST_BLD)/pmm_arch_arm_production.o \
		$(TEST_BLD)/aarch64_ram_map_stub.o \
		$(TEST_BLD)/pmm_boot_production.o
	$(HOST_CC) -o $@ $^

$(TEST_BLD)/early_arena_exhaust_production.o: $(TESTS_DIR)/kernel/arch/aarch64/memory/early_arena.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(EARLY_ARENA_HOST_CFLAGS) -DAARCH64_EARLY_ARENA_EXHAUST=1 -c $< -o $@

$(TEST_BLD)/test_early_arena_exhaust.o: $(TEST_CASES)/test_early_arena_exhaust.c \
		$(TEST_INC)/page_table_test_runner.h \
		$(TESTS_DIR)/kernel/include/memory/slab.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(EARLY_ARENA_HOST_CFLAGS) $(FRAMEWORK_INC) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/test_early_arena_exhaust.elf: $(TEST_BLD)/test_early_arena_exhaust.o $(TEST_BLD)/early_arena_exhaust_production.o $(TEST_BLD)/device_window_production.o $(TEST_BLD)/pmm_boot_production.o
	$(HOST_CC) -o $@ $^

.PHONY: test-early-arena
test-early-arena: $(TEST_BLD)/test_early_arena.elf $(TEST_BLD)/test_early_arena_exhaust.elf \
    $(TEST_BLD)/test_arena_layout_chain.elf \
    $(TEST_BLD)/test_arena_2gib_boundary.elf \
    $(TEST_BLD)/test_arena_candidate_slab_bytes.elf \
    $(TEST_BLD)/test_arena_table_base_shift.elf
	$(TEST_BLD)/test_early_arena.elf
	$(TEST_BLD)/test_early_arena_exhaust.elf
	$(TEST_BLD)/test_arena_layout_chain.elf
	$(TEST_BLD)/test_arena_2gib_boundary.elf
	$(TEST_BLD)/test_arena_candidate_slab_bytes.elf
	$(TEST_BLD)/test_arena_table_base_shift.elf

$(TEST_BLD)/test_arena_layout_chain.o: $(TEST_CASES)/test_arena_layout_chain.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/early_arena.h \
		$(TESTS_DIR)/kernel/include/memory/pmm.h \
		$(TESTS_DIR)/kernel/include/memory/pmm_boot.h \
		$(TESTS_DIR)/kernel/include/memory/memory_map.h \
		$(TESTS_DIR)/kernel/include/memory/slab.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(EARLY_ARENA_HOST_CFLAGS) $(FRAMEWORK_INC) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/test_arena_layout_chain.elf: $(TEST_BLD)/test_arena_layout_chain.o \
		$(TEST_BLD)/device_window_production.o \
		$(TEST_BLD)/early_arena_production.o \
		$(TEST_BLD)/pmm_production.o \
		$(TEST_BLD)/pmm_arch_arm_production.o \
		$(TEST_BLD)/aarch64_ram_map_stub.o \
		$(TEST_BLD)/pmm_boot_production.o
	$(HOST_CC) -o $@ $^

$(TEST_BLD)/test_arena_2gib_boundary.o: $(TEST_CASES)/test_arena_2gib_boundary.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/early_arena.h \
		$(TESTS_DIR)/kernel/include/memory/pmm.h \
		$(TESTS_DIR)/kernel/include/memory/pmm_boot.h \
		$(TESTS_DIR)/kernel/include/memory/memory_map.h \
		$(TESTS_DIR)/kernel/include/memory/slab.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(EARLY_ARENA_HOST_CFLAGS) $(FRAMEWORK_INC) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/test_arena_2gib_boundary.elf: $(TEST_BLD)/test_arena_2gib_boundary.o \
		$(TEST_BLD)/device_window_production.o \
		$(TEST_BLD)/early_arena_production.o \
		$(TEST_BLD)/pmm_production.o \
		$(TEST_BLD)/pmm_arch_arm_production.o \
		$(TEST_BLD)/aarch64_ram_map_stub.o \
		$(TEST_BLD)/pmm_boot_production.o
	$(HOST_CC) -o $@ $^

$(TEST_BLD)/test_arena_candidate_slab_bytes.o: $(TEST_CASES)/test_arena_candidate_slab_bytes.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/early_arena.h \
		$(TESTS_DIR)/kernel/include/memory/pmm.h \
		$(TESTS_DIR)/kernel/include/memory/pmm_boot.h \
		$(TESTS_DIR)/kernel/include/memory/memory_map.h \
		$(TESTS_DIR)/kernel/include/memory/slab.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(EARLY_ARENA_HOST_CFLAGS) $(FRAMEWORK_INC) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/test_arena_candidate_slab_bytes.elf: $(TEST_BLD)/test_arena_candidate_slab_bytes.o \
		$(TEST_BLD)/device_window_production.o \
		$(TEST_BLD)/early_arena_production.o \
		$(TEST_BLD)/pmm_production.o \
		$(TEST_BLD)/pmm_arch_arm_production.o \
		$(TEST_BLD)/aarch64_ram_map_stub.o \
		$(TEST_BLD)/pmm_boot_production.o
	$(HOST_CC) -o $@ $^

$(TEST_BLD)/test_arena_table_base_shift.o: $(TEST_CASES)/test_arena_table_base_shift.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/early_arena.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/runtime_tree.h \
		$(TESTS_DIR)/kernel/include/memory/pmm.h \
		$(TESTS_DIR)/kernel/include/memory/pmm_boot.h \
		$(TESTS_DIR)/kernel/include/memory/memory_map.h \
		$(TESTS_DIR)/kernel/include/memory/slab.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(EARLY_ARENA_HOST_CFLAGS) $(FRAMEWORK_INC) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/test_arena_table_base_shift.elf: $(TEST_BLD)/test_arena_table_base_shift.o \
		$(TEST_BLD)/device_window_production.o \
		$(TEST_BLD)/early_arena_production.o \
		$(TEST_BLD)/pmm_production.o \
		$(TEST_BLD)/pmm_arch_arm_production.o \
		$(TEST_BLD)/aarch64_ram_map_stub.o \
		$(TEST_BLD)/pmm_boot_production.o \
		$(TEST_BLD)/runtime_tree_production.o
	$(HOST_CC) -o $@ $^

# Runtime page-table tree builder
RUNTIME_TREE_HOST_CFLAGS := $(HOST_CFLAGS) $(PMM_SHADOW_INC) $(KERNEL_INC) \
                           -I$(TEST_INC)

$(TEST_BLD)/runtime_tree_production.o: \
		$(TESTS_DIR)/kernel/arch/aarch64/memory/runtime_tree.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/runtime_tree.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/early_arena.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/page_table.h \
		$(TESTS_DIR)/kernel/include/memory/memory_map.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(RUNTIME_TREE_HOST_CFLAGS) -Wframe-larger-than=1024 -Werror=frame-larger-than -c $< -o $@

$(TEST_BLD)/test_page_table_tree.o: $(TEST_CASES)/test_page_table_tree.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/runtime_tree.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/early_arena.h \
		$(TESTS_DIR)/kernel/include/memory/memory_map.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(RUNTIME_TREE_HOST_CFLAGS) $(FRAMEWORK_INC) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/test_page_table_tree.elf: $(TEST_BLD)/test_page_table_tree.o \
		$(TEST_BLD)/runtime_tree_production.o $(TEST_BLD)/device_window_production.o
	$(HOST_CC) -o $@ $^

.PHONY: test-page-table-tree
test-page-table-tree: $(TEST_BLD)/test_page_table_tree.elf
	$<

# Boot direct map contract (x86)
PT_CONTRACT_HOST_CFLAGS := $(HOST_CFLAGS) -DOS01_HOST_TEST -I$(TEST_MOCK)/page_table_include $(KERNEL_INC) -I$(TEST_INC)

$(TEST_BLD)/boot_direct_map_production.o: \
		$(TESTS_DIR)/kernel/arch/x86_64/memory/boot_direct_map.c \
		$(TESTS_DIR)/kernel/include/arch/boot_memory.h \
		$(TESTS_DIR)/kernel/include/memory/memory.h \
		$(TESTS_DIR)/kernel/include/memory/memory_map.h \
		$(TESTS_DIR)/kernel/include/memory/pmm.h \
		$(TESTS_DIR)/kernel/include/memory/vmm.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(PT_CONTRACT_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_page_table_contract.o: $(TEST_CASES)/test_page_table_contract.c \
		$(TESTS_DIR)/kernel/include/arch/boot_memory.h \
		$(TESTS_DIR)/kernel/include/memory/memory.h \
		$(TESTS_DIR)/kernel/include/memory/memory_map.h \
		$(TESTS_DIR)/kernel/include/memory/pmm.h \
		$(TESTS_DIR)/kernel/include/memory/vmm.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(PT_CONTRACT_HOST_CFLAGS) $(FRAMEWORK_INC) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/test_page_table_contract.elf: $(TEST_BLD)/test_page_table_contract.o \
		$(TEST_BLD)/boot_direct_map_production.o
	$(HOST_CC) -o $@ $^

.PHONY: test-page-table-contract-x86
test-page-table-contract-x86: $(TEST_BLD)/test_page_table_contract.elf $(TEST_BLD)/test_page_table_vmm.elf \
    $(TEST_BLD)/test_page_table_install.elf $(TEST_BLD)/test_page_table_cleanup.elf \
    $(TEST_BLD)/test_page_table_publish.elf
	$(TEST_BLD)/test_page_table_contract.elf
	$(TEST_BLD)/test_page_table_vmm.elf

# Page table VMM contract
$(TEST_BLD)/page_table_vmm_production.o: $(TESTS_DIR)/kernel/arch/x86_64/memory/vmm.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(PT_CONTRACT_HOST_CFLAGS) $(LIBC_INC) -ffunction-sections -fdata-sections -c $< -o $@

$(TEST_BLD)/test_page_table_vmm.o: $(TEST_CASES)/test_page_table_vmm.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(PT_CONTRACT_HOST_CFLAGS) $(FRAMEWORK_INC) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/test_page_table_vmm.elf: $(TEST_BLD)/test_page_table_vmm.o $(TEST_BLD)/page_table_vmm_production.o
	$(HOST_CC) -Wl,--gc-sections -Wl,--wrap=calloc -o $@ $^

# aarch64 page table install & root publish
PT_A64_CFLAGS := $(HOST_CFLAGS) -DOS01_HOST_TEST -DOS01_SELFTEST=1 -I$(TEST_MOCK)/page_table_aarch64_include -I$(TEST_MOCK)/page_table_include $(KERNEL_INC)

$(TEST_BLD)/page_table_install_production.o: $(TESTS_DIR)/kernel/arch/aarch64/memory/boot_direct_map.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(PT_A64_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_page_table_install.o: $(TEST_CASES)/test_page_table_install.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(PT_A64_CFLAGS) $(FRAMEWORK_INC) -c $< -o $@

$(TEST_BLD)/test_page_table_install.elf: $(TEST_BLD)/test_page_table_install.o $(TEST_BLD)/page_table_install_production.o $(TEST_BLD)/runtime_tree_production.o $(TEST_BLD)/device_window_production.o $(TEST_BLD)/vmm_gate_production.o $(TEST_BLD)/vmm_gate_test_stubs.o $(TEST_BLD)/cpumask_production.o
	$(HOST_CC) -o $@ $^

.PHONY: test-page-table-install
test-page-table-install: $(TEST_BLD)/test_page_table_install.elf
	$(TEST_BLD)/test_page_table_install.elf
	$(TEST_BLD)/test_page_table_cleanup.elf

$(TEST_BLD)/test_aarch64_pt_root_publish.o: $(TEST_CASES)/test_aarch64_pt_root_publish.c \
		$(TESTS_DIR)/kernel/arch/aarch64/memory/boot_direct_map.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(PT_A64_CFLAGS) -DOS01_KERNEL_SRC=\"$(TESTS_DIR)\" \
		$(FRAMEWORK_INC) -c $< -o $@

$(TEST_BLD)/test_aarch64_pt_root_publish.elf: $(TEST_BLD)/test_aarch64_pt_root_publish.o \
		$(TEST_BLD)/page_table_install_production.o \
		$(TEST_BLD)/device_window_production.o \
		$(TEST_BLD)/runtime_tree_production.o \
		$(TEST_BLD)/vmm_gate_production.o \
		$(TEST_BLD)/vmm_gate_test_stubs.o \
		$(TEST_BLD)/cpumask_production.o
	$(HOST_CC) -o $@ $^

.PHONY: test-aarch64-pt-root-publish
test-aarch64-pt-root-publish: $(TEST_BLD)/test_aarch64_pt_root_publish.elf
	$(TEST_BLD)/test_aarch64_pt_root_publish.elf

# Page table cleanup
$(TEST_BLD)/page_table_smoke_production.o: $(TESTS_DIR)/kernel/arch/aarch64/memory/page_table_smoke.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(PT_A64_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_page_table_cleanup.o: $(TEST_CASES)/test_page_table_cleanup.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(PT_A64_CFLAGS) $(FRAMEWORK_INC) -c $< -o $@

$(TEST_BLD)/test_page_table_cleanup.elf: $(TEST_BLD)/test_page_table_cleanup.o $(TEST_BLD)/page_table_smoke_production.o
	$(HOST_CC) -no-pie -o $@ $^

# Page table publish
$(TEST_BLD)/page_table_selftest_production.o: $(TESTS_DIR)/kernel/arch/aarch64/memory/page_table_selftest.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) -DOS01_HOST_TEST -DOS01_SELFTEST=1 $(PMM_SHADOW_INC) -I$(TEST_MOCK)/page_table_aarch64_include -I$(TEST_MOCK)/page_table_include $(KERNEL_INC) -ffunction-sections -fdata-sections -c $< -o $@

$(TEST_BLD)/test_page_table_publish.o: $(TEST_CASES)/test_page_table_publish.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(PT_A64_CFLAGS) $(FRAMEWORK_INC) -c $< -o $@

$(TEST_BLD)/test_page_table_publish.elf: $(TEST_BLD)/test_page_table_publish.o $(TEST_BLD)/page_table_selftest_production.o $(TEST_BLD)/device_window_production.o
	$(HOST_CC) -Wl,--gc-sections -o $@ $^

.PHONY: test-page-table-publish
test-page-table-publish: $(TEST_BLD)/test_page_table_publish.elf
	$<

# VMM audit gate
VMM_AUDIT_CFLAGS := $(HOST_CFLAGS) -DOS01_KERNEL_SRC=\"$(TESTS_DIR)\" \
                    -I$(TEST_INC) -include $(TEST_MOCK)/test_platform.h

$(TEST_BLD)/test_vmm_caller_audit.o: \
		$(TEST_CASES)/test_vmm_caller_audit.c \
		$(TESTS_DIR)/kernel/memory/slab.c \
		$(TESTS_DIR)/kernel/arch/x86_64/memory/vmm.c \
		$(TESTS_DIR)/kernel/memory/tlb.c \
		$(TESTS_DIR)/kernel/arch/aarch64/memory/early_arena.c \
		$(TESTS_DIR)/kernel/arch/aarch64/memory/page_table.c \
		$(TESTS_DIR)/kernel/arch/aarch64/intr/ipi.c \
		$(TESTS_DIR)/kernel/Makefile
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(VMM_AUDIT_CFLAGS) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/test_vmm_caller_audit.elf: \
		$(TEST_BLD)/test_vmm_caller_audit.o
	$(HOST_CC) -o $@ $^

.PHONY: test_vmm_caller_audit
test_vmm_caller_audit: $(TEST_BLD)/test_vmm_caller_audit.elf
	$<

# Public VMM header contract
$(TEST_BLD)/test_vmm_semantic_header.o: \
		$(TEST_CASES)/test_vmm_semantic_header.c \
		$(TESTS_DIR)/kernel/include/memory/vmm.h \
		$(TESTS_DIR)/kernel/include/memory/memory.h \
		$(TESTS_DIR)/kernel/include/memory/vma.h \
		$(TESTS_DIR)/kernel/include/arch/mmu.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/vmm.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/mmu.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/pte.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/pte_bits.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/vmm_backend.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) -I$(TEST_INC) $(KERNEL_INC) $(LIBC_INC) \
		-c $< -o $@

$(TEST_BLD)/test_vmm_semantic_header.elf: $(TEST_BLD)/test_vmm_semantic_header.o
	$(HOST_CC) -o $@ $^

.PHONY: test_vmm_semantic_header
test_vmm_semantic_header: $(TEST_BLD)/test_vmm_semantic_header.elf
	$<

# x86 VMM backend
$(TEST_BLD)/x86_vmm_backend_production.o: $(TESTS_DIR)/kernel/arch/x86_64/memory/vmm.c \
		$(TESTS_DIR)/kernel/include/memory/vmm.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/pte.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/pte_bits.h \
		$(TESTS_DIR)/kernel/include/arch/mmu.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(PT_CONTRACT_HOST_CFLAGS) $(LIBC_INC) \
		-DARCH_PAGE_OFFSET=0 \
		-ffunction-sections -fdata-sections -c $< -o $@

$(TEST_BLD)/test_x86_vmm_backend.o: $(TEST_CASES)/test_x86_vmm_backend.c \
		$(TESTS_DIR)/kernel/include/memory/vmm.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/pte.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/pte_bits.h \
		$(TESTS_DIR)/kernel/include/arch/mmu.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(PT_CONTRACT_HOST_CFLAGS) $(FRAMEWORK_INC) $(LIBC_INC) \
		-DARCH_PAGE_OFFSET=0 \
		-c $< -o $@

$(TEST_BLD)/test_x86_vmm_backend.elf: \
		$(TEST_BLD)/test_x86_vmm_backend.o \
		$(TEST_BLD)/x86_vmm_backend_production.o \
		$(TEST_BLD)/user_resident_production.o
	$(HOST_CC) -Wl,--gc-sections -Wl,--wrap=calloc -o $@ $^

# aarch64 page table primitives & backend
AARCH64_PT_SW_HOST_CFLAGS := $(HOST_CFLAGS) -DOS01_SELFTEST=1 \
                              -I$(TEST_MOCK)/page_table_aarch64_include \
                              $(KERNEL_INC) $(LIBC_INC)

$(TEST_BLD)/aarch64_pt_production.o: \
		$(TESTS_DIR)/kernel/arch/aarch64/memory/page_table.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/page_table.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/vmm_backend.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/vmm_gate.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/boot_direct_map.h \
		$(TESTS_DIR)/kernel/include/memory/pmm.h \
		$(TESTS_DIR)/kernel/include/arch/mmu.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(AARCH64_PT_SW_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_aarch64_pt_software_bits.o: \
		$(TEST_CASES)/test_aarch64_pt_software_bits.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/page_table.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/vmm_backend.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(AARCH64_PT_SW_HOST_CFLAGS) $(FRAMEWORK_INC) -c $< -o $@

$(TEST_BLD)/test_aarch64_pt_software_bits.elf: \
		$(TEST_BLD)/test_aarch64_pt_software_bits.o \
		$(TEST_BLD)/aarch64_pt_production.o
	$(HOST_CC) -o $@ $^

.PHONY: test_aarch64_pt_software_bits
test_aarch64_pt_software_bits: $(TEST_BLD)/test_aarch64_pt_software_bits.elf
	$<

$(TEST_BLD)/test_aarch64_pt_locks.o: $(TEST_CASES)/test_aarch64_pt_locks.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/page_table.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/vmm_backend.h \
		$(TESTS_DIR)/kernel/include/arch/spinlock.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(AARCH64_PT_SW_HOST_CFLAGS) \
		-DOS01_KERNEL_SRC=\"$(TESTS_DIR)\" \
		$(FRAMEWORK_INC) -c $< -o $@

$(TEST_BLD)/test_aarch64_pt_locks.elf: \
		$(TEST_BLD)/test_aarch64_pt_locks.o \
		$(TEST_BLD)/aarch64_pt_production.o
	$(HOST_CC) -o $@ $^

.PHONY: test_aarch64_pt_locks
test_aarch64_pt_locks: $(TEST_BLD)/test_aarch64_pt_locks.elf
	$<

$(TEST_BLD)/test_aarch64_pt_2m_block.o: $(TEST_CASES)/test_aarch64_pt_2m_block.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/page_table.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/vmm_backend.h \
		$(TESTS_DIR)/kernel/include/arch/spinlock.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(AARCH64_PT_SW_HOST_CFLAGS) \
		-DOS01_KERNEL_SRC=\"$(TESTS_DIR)\" \
		$(FRAMEWORK_INC) -c $< -o $@

$(TEST_BLD)/test_aarch64_pt_2m_block.elf: \
		$(TEST_BLD)/test_aarch64_pt_2m_block.o \
		$(TEST_BLD)/aarch64_pt_production.o
	$(HOST_CC) -o $@ $^

.PHONY: test_aarch64_pt_2m_block
test_aarch64_pt_2m_block: $(TEST_BLD)/test_aarch64_pt_2m_block.elf
	$<

$(TEST_BLD)/vmm_backend_production.o: \
		$(TESTS_DIR)/kernel/arch/aarch64/memory/vmm_backend.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/page_table.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/vmm_backend.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/vmm_gate.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/boot_direct_map.h \
		$(TESTS_DIR)/kernel/include/memory/vmm.h \
		$(TESTS_DIR)/kernel/include/memory/pmm.h \
		$(TESTS_DIR)/kernel/include/arch/mmu.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(AARCH64_PT_SW_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/user_vm_leaf_backend_production.o: \
		$(TESTS_DIR)/kernel/arch/aarch64/memory/user_vm_leaf.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/user_vm_leaf.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/page_table.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/vmm_backend.h \
		$(TESTS_DIR)/kernel/include/memory/vmm.h \
		$(TESTS_DIR)/kernel/include/log/log.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(AARCH64_PT_SW_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_aarch64_backend_4k.o: $(TEST_CASES)/test_aarch64_backend_4k.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/page_table.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/vmm_backend.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/user_vm_leaf.h \
		$(TESTS_DIR)/kernel/include/memory/vmm.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(AARCH64_PT_SW_HOST_CFLAGS) \
		-DOS01_KERNEL_SRC=\"$(TESTS_DIR)\" \
		$(FRAMEWORK_INC) -c $< -o $@

# The shared bounded writer, compiled against THIS fixture's
# ARCH_PAGE_OFFSET so Phy_To_Virt() lands in the same direct-map
# window the mock PMM pool is mapped into.
$(TEST_BLD)/user_stack_backend_4k_production.o: \
		$(TESTS_DIR)/kernel/memory/user_stack.c \
		$(TESTS_DIR)/kernel/include/memory/user_stack.h \
		$(TESTS_DIR)/kernel/include/memory/pmm.h \
		$(TESTS_DIR)/kernel/include/arch/mmu.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(AARCH64_PT_SW_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_aarch64_backend_4k.elf: \
		$(TEST_BLD)/test_aarch64_backend_4k.o \
		$(TEST_BLD)/aarch64_pt_production.o \
		$(TEST_BLD)/vmm_backend_production.o \
		$(TEST_BLD)/user_vm_leaf_backend_production.o \
		$(TEST_BLD)/user_stack_backend_4k_production.o \
		$(TEST_BLD)/vmm_gate_test_stubs.o
	$(HOST_CC) -Wl,--wrap=aarch64_pt_replace_4k -o $@ $^

.PHONY: test_aarch64_backend_4k
test_aarch64_backend_4k: $(TEST_BLD)/test_aarch64_backend_4k.elf
	$<

# ── AArch64 M4 anonymous-VM policy (real policy + vm_area + adapter) ──
USER_VM_HOST_CFLAGS := $(HOST_CFLAGS) $(LIBC_INC) \
                       -I$(TEST_MOCK)/page_table_aarch64_include \
                       $(KERNEL_INC) \
                       -DOS01_HOST_SPINLOCK_T_PROVIDED \
                       -include $(TEST_MOCK)/user_vm_runtime.h \
                       -I$(TEST_MOCK) -I$(TEST_INC)

$(TEST_BLD)/user_vm_policy_production.o: $(TESTS_DIR)/kernel/arch/aarch64/memory/user_vm_policy.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/user_vm_policy.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/user_vm_internal.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/user_vm_leaf.h \
		$(TESTS_DIR)/kernel/include/memory/vm_area.h \
		$(TESTS_DIR)/kernel/include/memory/vmm.h \
		$(TEST_MOCK)/user_vm_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(USER_VM_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/vm_area_user_vm_production.o: $(TESTS_DIR)/kernel/memory/vm_area.c \
		$(TESTS_DIR)/kernel/include/memory/vm_area.h \
		$(TESTS_DIR)/kernel/include/memory/vma.h \
		$(TEST_MOCK)/user_vm_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(USER_VM_HOST_CFLAGS) -c $< -o $@

# The REAL AArch64 transaction state machine + leaf adapter.  The
# runtime shim replaces only the hardware boundary (IRQ save/restore,
# frame admission, TTBR0, published root, root switch, TLS); the
# wrapper, state machine and leaf adapter are the production
# implementation.  Both objects compile under USER_VM_HOST_CFLAGS and
# link into the same elf — the leaf object is separate from the
# AARCH64_PT_SW_HOST_CFLAGS one used by test_aarch64_backend_4k.
$(TEST_BLD)/user_vm_transaction_production.o: \
		$(TESTS_DIR)/kernel/arch/aarch64/memory/user_vm.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/user_vm.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/user_vm_policy.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/user_task.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/page_table.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/vmm_backend.h \
		$(TESTS_DIR)/kernel/include/memory/vmm.h \
		$(TEST_MOCK)/user_vm_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(USER_VM_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/user_vm_leaf_production.o: \
		$(TESTS_DIR)/kernel/arch/aarch64/memory/user_vm_leaf.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/user_vm_leaf.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/page_table.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/vmm_backend.h \
		$(TESTS_DIR)/kernel/include/memory/vmm.h \
		$(TEST_MOCK)/user_vm_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(USER_VM_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/user_vm_fork_production.o: \
		$(TESTS_DIR)/kernel/arch/aarch64/memory/user_vm_fork.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/user_vm_policy.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/user_vm_internal.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/user_vm_leaf.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/vmm_backend.h \
		$(TESTS_DIR)/kernel/include/memory/pmm.h \
		$(TESTS_DIR)/kernel/include/memory/vm_area.h \
		$(TEST_MOCK)/user_vm_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(USER_VM_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/user_vm_runtime.o: $(TEST_MOCK)/user_vm_runtime.c \
		$(TEST_MOCK)/user_vm_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(USER_VM_HOST_CFLAGS) -pthread -c $< -o $@

# The REAL architecture-neutral shared backing registry.  The mock
# runtime replaces the allocators and the VFS read; -pthread carries
# the two-thread fill-race case.
$(TEST_BLD)/shared_backing_production.o: $(TESTS_DIR)/kernel/memory/shared_backing.c \
		$(TESTS_DIR)/kernel/include/memory/shared_backing.h \
		$(TEST_MOCK)/user_vm_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(USER_VM_HOST_CFLAGS) -pthread -c $< -o $@

$(TEST_BLD)/test_user_vm.o: $(TEST_CASES)/test_user_vm.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/user_vm_leaf.h \
		$(TESTS_DIR)/kernel/include/memory/vma.h \
		$(TESTS_DIR)/kernel/include/memory/shared_backing.h \
		$(TEST_MOCK)/user_vm_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(USER_VM_HOST_CFLAGS) -pthread \
		-DOS01_KERNEL_SRC=\"$(TESTS_DIR)\" \
		$(FRAMEWORK_INC) -c $< -o $@

$(TEST_BLD)/user_vm_fault_production.o: $(TESTS_DIR)/kernel/memory/user_vm_fault.c \
		$(TESTS_DIR)/kernel/include/memory/user_vm_fault.h \
		$(TESTS_DIR)/kernel/include/memory/user_vm_range.h \
		$(TESTS_DIR)/kernel/include/memory/vma.h \
		$(TEST_MOCK)/user_vm_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(USER_VM_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/user_vm_cow_production.o: $(TESTS_DIR)/kernel/memory/user_vm_cow.c \
		$(TESTS_DIR)/kernel/include/memory/user_vm_cow.h \
		$(TESTS_DIR)/kernel/include/memory/user_resident.h \
		$(TEST_MOCK)/user_vm_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(USER_VM_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/user_vm_heap_production.o: $(TESTS_DIR)/kernel/memory/user_vm_heap.c \
		$(TESTS_DIR)/kernel/include/memory/user_vm_heap.h \
		$(TESTS_DIR)/kernel/include/memory/user_vm_cow.h \
		$(TESTS_DIR)/kernel/include/memory/user_vm_fault.h \
		$(TEST_MOCK)/user_vm_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(USER_VM_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_user_vm.elf: \
		$(TEST_BLD)/test_user_vm.o \
		$(TEST_BLD)/user_vm_policy_production.o \
		$(TEST_BLD)/user_vm_fork_production.o \
		$(TEST_BLD)/vm_area_user_vm_production.o \
		$(TEST_BLD)/user_vm_range_production.o \
		$(TEST_BLD)/user_vm_fault_production.o \
		$(TEST_BLD)/user_vm_cow_production.o \
		$(TEST_BLD)/user_vm_heap_production.o \
		$(TEST_BLD)/user_vm_transaction_production.o \
		$(TEST_BLD)/user_vm_leaf_production.o \
		$(TEST_BLD)/shared_backing_production.o \
		$(TEST_BLD)/user_resident_production.o \
		$(TEST_BLD)/user_vm_runtime.o
	$(HOST_CC) -pthread -o $@ $^

.PHONY: test-user-vm
test-user-vm: $(TEST_BLD)/test_user_vm.elf
	$<

$(TEST_BLD)/test_vmm_replace_protocol.o: $(TEST_CASES)/test_vmm_replace_protocol.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/page_table.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/vmm_backend.h \
		$(TESTS_DIR)/kernel/include/memory/vmm.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(AARCH64_PT_SW_HOST_CFLAGS) \
		-DOS01_KERNEL_SRC=\"$(TESTS_DIR)\" \
		$(FRAMEWORK_INC) -c $< -o $@

$(TEST_BLD)/test_vmm_replace_protocol.elf: \
		$(TEST_BLD)/test_vmm_replace_protocol.o \
		$(TEST_BLD)/aarch64_pt_production.o \
		$(TEST_BLD)/vmm_backend_production.o \
		$(TEST_BLD)/vmm_gate_test_stubs.o
	$(HOST_CC) -o $@ $^

.PHONY: test_vmm_replace_protocol
test_vmm_replace_protocol: $(TEST_BLD)/test_vmm_replace_protocol.elf
	$<

$(TEST_BLD)/test_vmm_prot_none.o: $(TEST_CASES)/test_vmm_prot_none.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/page_table.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/vmm_backend.h \
		$(TESTS_DIR)/kernel/include/memory/vmm.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(AARCH64_PT_SW_HOST_CFLAGS) \
		-DOS01_KERNEL_SRC=\"$(TESTS_DIR)\" \
		$(FRAMEWORK_INC) -c $< -o $@

$(TEST_BLD)/test_vmm_prot_none.elf: \
		$(TEST_BLD)/test_vmm_prot_none.o \
		$(TEST_BLD)/aarch64_pt_production.o \
		$(TEST_BLD)/vmm_backend_production.o \
		$(TEST_BLD)/vmm_gate_test_stubs.o
	$(HOST_CC) -o $@ $^

.PHONY: test_vmm_prot_none
test_vmm_prot_none: $(TEST_BLD)/test_vmm_prot_none.elf
	$<

# TLB shootdown infrastructure & ack wraparound
TLB_SD_HOST_CFLAGS := $(HOST_CFLAGS) $(KERNEL_INC)
TLB_SD_PROD_CFLAGS := $(TLB_SD_HOST_CFLAGS) $(LIBC_INC) \
                      -include $(TEST_MOCK)/tlb_test_runtime.h

$(TEST_BLD)/tlb_production.o: $(TESTS_DIR)/kernel/memory/tlb.c \
		$(TEST_MOCK)/tlb_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(TLB_SD_PROD_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_vmm_ack_wraparound.o: \
		$(TEST_CASES)/test_vmm_ack_wraparound.c \
		$(TEST_MOCK)/tlb_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(TLB_SD_HOST_CFLAGS) -I$(TEST_INC) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/test_vmm_ack_wraparound.elf: \
		$(TEST_BLD)/test_vmm_ack_wraparound.o \
		$(TEST_BLD)/tlb_production.o \
		$(TEST_BLD)/cpumask_production.o
	$(HOST_CC) -o $@ $^

.PHONY: test_vmm_ack_wraparound
test_vmm_ack_wraparound: $(TEST_BLD)/test_vmm_ack_wraparound.elf
	$<

# VMM gate foundational primitives
VMM_GATE_HOST_CFLAGS := $(HOST_CFLAGS) $(KERNEL_INC)
VMM_GATE_PROD_CFLAGS := $(VMM_GATE_HOST_CFLAGS) \
                        -include $(TEST_MOCK)/vmm_gate_test_runtime.h

$(TEST_BLD)/vmm_gate_production.o: $(TESTS_DIR)/kernel/arch/aarch64/memory/vmm_gate.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/vmm_gate.h \
		$(TEST_MOCK)/vmm_gate_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(VMM_GATE_PROD_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_foundational_primitives.o: $(TEST_CASES)/test_foundational_primitives.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/vmm_gate.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/dtb.h \
		$(TEST_MOCK)/vmm_gate_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(VMM_GATE_HOST_CFLAGS) $(FRAMEWORK_INC) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/test_foundational_primitives.elf: $(TEST_BLD)/test_foundational_primitives.o \
		$(TEST_BLD)/vmm_gate_production.o \
		$(TEST_BLD)/cpumask_production.o
	$(HOST_CC) -o $@ $^

# Also linked into the four arch_vmm_* backend ELFs (aarch64 M4 plan
# Task 2): supplies the user-mm ownership/runtime/busy and
# pmm_4k_page_allocated() dependencies the backend's user-root branch
# gained (production user_mm.c is aarch64-kernel-only).
$(TEST_BLD)/vmm_gate_test_stubs.o: $(TEST_MOCK)/vmm_gate_test_stubs.c \
		$(TEST_MOCK)/vmm_gate_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(VMM_GATE_HOST_CFLAGS) -I$(TEST_MOCK) -c $< -o $@

.PHONY: test_foundational_primitives
test_foundational_primitives: $(TEST_BLD)/test_foundational_primitives.elf
	$<

# aarch64 pt split
$(TEST_BLD)/test_aarch64_pt_split.o: $(TEST_CASES)/test_aarch64_pt_split.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/page_table.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/vmm_backend.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/vmm_gate.h \
		$(TESTS_DIR)/kernel/include/arch/spinlock.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(AARCH64_PT_SW_HOST_CFLAGS) \
		-DOS01_KERNEL_SRC=\"$(TESTS_DIR)\" \
		$(FRAMEWORK_INC) -c $< -o $@

$(TEST_BLD)/test_aarch64_pt_split.elf: $(TEST_BLD)/test_aarch64_pt_split.o \
		$(TEST_BLD)/aarch64_pt_production.o \
		$(TEST_BLD)/vmm_gate_production.o \
		$(TEST_BLD)/vmm_gate_test_stubs.o \
		$(TEST_BLD)/cpumask_production.o
	$(HOST_CC) -o $@ $^

.PHONY: test-aarch64-pt-split
test-aarch64-pt-split: $(TEST_BLD)/test_aarch64_pt_split.elf
	$(TEST_BLD)/test_aarch64_pt_split.elf

# aarch64 virtio-mmio pre-SMP DTB mapping
$(TEST_BLD)/aarch64_virtio_mmio_production.o: \
		$(TESTS_DIR)/kernel/arch/aarch64/driver/virtio_mmio.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/virtio_mmio.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/page_table.h \
		$(TESTS_DIR)/shared/include/arch/aarch64/uefi_memory_map.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/dtb.h \
		$(TESTS_DIR)/shared/include/core/bootinfo.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(AARCH64_PT_SW_HOST_CFLAGS) -c $< -o $@

LINK_CFLAGS_aarch64-virtio-mmio-map = $(HOST_CFLAGS) -DOS01_SELFTEST=1 \
	-I$(TEST_MOCK)/page_table_aarch64_include \
	$(KERNEL_INC) -idirafter $(TESTS_DIR)/libc/include $(FRAMEWORK_INC)
LINK_GROUP_aarch64-virtio-mmio-map := \
	$(TEST_BLD)/aarch64_virtio_mmio_production.o \
	$(TEST_BLD)/aarch64_pt_production.o \
	$(TEST_BLD)/vmm_gate_production.o \
	$(TEST_BLD)/vmm_gate_test_stubs.o \
	$(TEST_BLD)/cpumask_production.o

# aarch64 arch_vmm_init
$(TEST_BLD)/test_aarch64_arch_vmm_init.o: \
		$(TEST_CASES)/test_aarch64_arch_vmm_init.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/page_table.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/vmm_backend.h \
		$(TESTS_DIR)/kernel/include/memory/vmm.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(AARCH64_PT_SW_HOST_CFLAGS) \
		-DOS01_KERNEL_SRC=\"$(TESTS_DIR)\" \
		$(FRAMEWORK_INC) -c $< -o $@

$(TEST_BLD)/test_aarch64_arch_vmm_init.elf: \
		$(TEST_BLD)/test_aarch64_arch_vmm_init.o \
		$(TEST_BLD)/aarch64_pt_production.o \
		$(TEST_BLD)/vmm_backend_production.o \
		$(TEST_BLD)/vmm_gate_test_stubs.o
	$(HOST_CC) -o $@ $^

.PHONY: test_aarch64_arch_vmm_init
test_aarch64_arch_vmm_init: $(TEST_BLD)/test_aarch64_arch_vmm_init.elf
	$<

# aarch64 user ASID pool
$(TEST_BLD)/aarch64_user_asid_production.o: \
		$(TESTS_DIR)/kernel/arch/aarch64/memory/user_asid.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/user_asid.h \
		$(TESTS_DIR)/kernel/include/arch/spinlock.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(AARCH64_PT_SW_HOST_CFLAGS) -c $< -o $@

LINK_CFLAGS_aarch64-user-asid = $(AARCH64_PT_SW_HOST_CFLAGS) $(FRAMEWORK_INC)
LINK_GROUP_aarch64-user-asid := $(TEST_BLD)/aarch64_user_asid_production.o

# Shootdown probe logic
SHOOTDOWN_PROBE_HOST_CFLAGS := $(HOST_CFLAGS) $(KERNEL_INC) \
                        -I$(TEST_MOCK)/page_table_aarch64_include \
                        -DOS01_KERNEL_SRC=\"$(TESTS_DIR)\"

$(TEST_BLD)/test_aarch64_scratch_probe_logic.o: \
		$(TEST_CASES)/test_aarch64_scratch_probe_logic.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/boot/shootdown_probe.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(SHOOTDOWN_PROBE_HOST_CFLAGS) -I$(TEST_INC) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/test_aarch64_scratch_probe_logic.elf: \
		$(TEST_BLD)/test_aarch64_scratch_probe_logic.o
	$(HOST_CC) -o $@ $^

.PHONY: test_aarch64_scratch_probe_logic
test_aarch64_scratch_probe_logic: $(TEST_BLD)/test_aarch64_scratch_probe_logic.elf
	$<

# Slab idempotent reservation & x86 count
SLAB_SHADOW_INC := -I$(TEST_MOCK)/slab_include

$(TEST_BLD)/slab_production.o: $(TESTS_DIR)/kernel/memory/slab.c \
		$(TESTS_DIR)/kernel/include/memory/slab.h \
		$(TESTS_DIR)/kernel/include/memory/pmm.h \
		$(TEST_MOCK)/slab_include/arch/spinlock.h \
		$(TEST_MOCK)/slab_include/arch/irq.h \
		$(TEST_MOCK)/slab_include/percpu/percpu.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(PMM_SHADOW_INC) $(SLAB_SHADOW_INC) $(KERNEL_INC) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/test_slab_idempotent_reservation.o: $(TEST_CASES)/test_slab_idempotent_reservation.c \
		$(TESTS_DIR)/kernel/include/memory/pmm.h \
		$(TESTS_DIR)/kernel/include/memory/slab.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(PMM_SHADOW_INC) $(SLAB_SHADOW_INC) $(KERNEL_INC) \
		-I$(TEST_INC) $(FRAMEWORK_INC) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/slab_color_stub.o: $(TEST_MOCK)/slab_color_stub.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_slab_idempotent_reservation.elf: $(TEST_BLD)/test_slab_idempotent_reservation.o \
		$(TEST_BLD)/slab_production.o \
		$(TEST_BLD)/slab_color_stub.o \
		$(TEST_BLD)/pmm_production.o \
		$(TEST_BLD)/pmm_reserve_production.o \
		$(TEST_BLD)/pmm_arch_normalize_stub.o \
		$(TEST_BLD)/pmm_arch_zone_stub.o \
		$(TEST_BLD)/pmm_boot_production.o \
		$(LIBC_OBJS)
	$(HOST_CC) -o $@ $^

$(TEST_BLD)/test_slab_basic_x86_count.o: $(TEST_CASES)/test_slab_basic_x86_count.c \
		$(TESTS_DIR)/kernel/include/memory/pmm.h \
		$(TESTS_DIR)/kernel/include/memory/slab.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(PMM_SHADOW_INC) $(SLAB_SHADOW_INC) $(KERNEL_INC) \
		-I$(TEST_INC) $(FRAMEWORK_INC) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/test_slab_basic_x86_count.elf: $(TEST_BLD)/test_slab_basic_x86_count.o \
		$(TEST_BLD)/slab_production.o \
		$(TEST_BLD)/slab_color_stub.o \
		$(TEST_BLD)/pmm_production.o \
		$(TEST_BLD)/pmm_reserve_production.o \
		$(TEST_BLD)/pmm_arch_normalize_stub.o \
		$(TEST_BLD)/pmm_arch_zone_stub.o \
		$(TEST_BLD)/pmm_boot_production.o \
		$(LIBC_OBJS)
	$(HOST_CC) -o $@ $^

# ── AArch64 boot block ownership through M1 (LMA Task 4) ──────
# The production early_arena.c / runtime_tree.c / ram_core.c compiled
# with the relocated layout (B = 0x02000000) so the ownership contract
# is proven against a distinguished object, not the default constants.
BOOT_LAYOUT_HOST_CFLAGS := $(HOST_CFLAGS) $(PMM_SHADOW_INC) $(KERNEL_INC) \
                           -I$(TEST_INC) $(LIBC_INC)

$(TEST_BLD)/boot_layout_arena_production.o: \
		$(TESTS_DIR)/kernel/arch/aarch64/memory/early_arena.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/early_arena.h \
		$(TESTS_DIR)/shared/include/arch/aarch64/boot_layout.h \
		$(TESTS_DIR)/kernel/include/memory/pmm.h \
		$(TESTS_DIR)/kernel/include/memory/pmm_boot.h \
		$(TESTS_DIR)/kernel/include/memory/memory_map.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT_LAYOUT_HOST_CFLAGS) \
	  -DAARCH64_BOOT_BLOCK_BASE=0x02000000 -c $< -o $@

$(TEST_BLD)/boot_layout_tree_production.o: \
		$(TESTS_DIR)/kernel/arch/aarch64/memory/runtime_tree.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/runtime_tree.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/early_arena.h \
		$(TESTS_DIR)/shared/include/arch/aarch64/boot_layout.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/page_table.h \
		$(TESTS_DIR)/kernel/include/memory/memory_map.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT_LAYOUT_HOST_CFLAGS) \
	  -DAARCH64_BOOT_BLOCK_BASE=0x02000000 -c $< -o $@

$(TEST_BLD)/boot_layout_ram_core_production.o: \
		$(TESTS_DIR)/kernel/arch/aarch64/memory/ram_core.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/ram_core.h \
		$(TESTS_DIR)/shared/include/arch/aarch64/boot_layout.h \
		$(TESTS_DIR)/shared/include/core/bootinfo.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT_LAYOUT_HOST_CFLAGS) \
	  -DAARCH64_BOOT_BLOCK_BASE=0x02000000 -c $< -o $@

LINK_CFLAGS_aarch64-boot-layout = $(HOST_CFLAGS) $(PMM_SHADOW_INC) $(KERNEL_INC) \
    -I$(TEST_INC) $(LIBC_INC)

$(TEST_BLD)/early_mmu_production.o: $(TESTS_DIR)/kernel/arch/aarch64/boot/early_mmu.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(KERNEL_INC) -c $< -o $@

LINK_GROUP_aarch64-boot-layout := \
    $(TEST_BLD)/early_mmu_production.o \
    $(TEST_BLD)/boot_layout_arena_production.o \
    $(TEST_BLD)/boot_layout_tree_production.o \
    $(TEST_BLD)/device_window_production.o \
    $(TEST_BLD)/boot_layout_ram_core_production.o \
    $(TEST_BLD)/pmm_production.o \
    $(TEST_BLD)/pmm_arch_arm_production.o \
    $(TEST_BLD)/aarch64_ram_map_stub.o \
    $(TEST_BLD)/pmm_boot_production.o

.PHONY: test-aarch64-boot-layout
test-aarch64-boot-layout: $(TEST_BLD)/test_aarch64_boot_layout.elf
	$<

# x86_64 ASLR mmap_base tests
ASLR_MMAP_HOST_CFLAGS := $(HOST_CFLAGS) $(LIBC_INC) \
                         $(KERNEL_INC) \
                         -include $(TEST_MOCK)/lifecycle/lifecycle_runtime.h \
                         -I$(TEST_MOCK) -I$(TEST_INC) \
                         -I$(TEST_MOCK)/lifecycle

$(TEST_BLD)/aslr_mmap_aslr_production.o: $(TESTS_DIR)/kernel/arch/x86_64/memory/aslr.c \
		$(TESTS_DIR)/kernel/include/arch/x86_64/aslr.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/user_layout.h \
		$(TEST_MOCK)/lifecycle/lifecycle_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(ASLR_MMAP_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/aslr_mmap_common_aslr_production.o: $(TESTS_DIR)/kernel/memory/aslr.c \
		$(TESTS_DIR)/kernel/include/memory/aslr.h \
		$(TESTS_DIR)/kernel/include/arch/user_layout.h \
		$(TEST_MOCK)/lifecycle/lifecycle_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(ASLR_MMAP_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_x86_aslr_mmap.o: $(TEST_CASES)/test_x86_aslr_mmap.c \
		$(TEST_MOCK)/lifecycle/lifecycle_stubs.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/aslr.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/user_layout.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(ASLR_MMAP_HOST_CFLAGS) $(FRAMEWORK_INC) -c $< -o $@

$(TEST_BLD)/test_x86_aslr_mmap.elf: $(TEST_BLD)/test_x86_aslr_mmap.o \
		$(TEST_BLD)/aslr_mmap_aslr_production.o \
		$(TEST_BLD)/aslr_mmap_common_aslr_production.o \
		$(TEST_BLD)/mmap_lifecycle_production.o \
		$(TEST_BLD)/brk_lifecycle_production.o \
		$(TEST_BLD)/vma_production.o \
		$(TEST_BLD)/vm_area_lifecycle_production.o \
		$(TEST_BLD)/user_vm_range_lifecycle_production.o \
		$(TEST_BLD)/user_vm_fault_lifecycle_production.o \
		$(TEST_BLD)/user_vm_cow_lifecycle_production.o \
		$(TEST_BLD)/user_vm_heap_lifecycle_production.o \
		$(TEST_BLD)/mm_production.o \
		$(TEST_BLD)/user_resident_production.o \
		$(TEST_BLD)/lifecycle_stubs.o
	$(HOST_CC) -o $@ $^

# AArch64 PCIe DTB topology parser (Phase-1)
$(TEST_BLD)/aarch64_dtb_pcie_production.o: \
		$(TESTS_DIR)/kernel/arch/aarch64/platform/dtb_parse_pcie.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/pcie.h \
		$(TESTS_DIR)/shared/include/arch/aarch64/fdt_address.h \
		$(TESTS_DIR)/kernel/include/arch/pci.h \
		$(TESTS_DIR)/kernel/include/log/log.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(KERNEL_INC) -DOS01_HOST_TEST -c $< -o $@

LINK_CFLAGS_aarch64-dtb-pcie = $(HOST_CFLAGS) $(KERNEL_INC) $(FRAMEWORK_INC) -DOS01_HOST_TEST
LINK_GROUP_aarch64-dtb-pcie := \
	$(TEST_BLD)/aarch64_dtb_pcie_production.o \
	$(TEST_BLD)/serial_sink_stub.o \
	$(LIBC_OBJS)

.PHONY: test-aarch64-dtb-pcie
test-aarch64-dtb-pcie: $(TEST_BLD)/test_aarch64_dtb_pcie.elf
	$<

# AArch64 PCIe ECAM MMIO pre-mapping & backend (Phase-1)
$(TEST_BLD)/aarch64_pcie_production.o: \
		$(TESTS_DIR)/kernel/arch/aarch64/bus/pci.c \
		$(TESTS_DIR)/kernel/include/arch/pci.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/pcie.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/page_table.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/boot_direct_map.h \
		$(TESTS_DIR)/shared/include/arch/aarch64/uefi_memory_map.h \
		$(TESTS_DIR)/shared/include/arch/aarch64/handoff_layout.h \
		$(TESTS_DIR)/shared/include/arch/aarch64/boot_layout.h \
		$(TESTS_DIR)/shared/include/core/bootinfo.h \
		$(TESTS_DIR)/kernel/include/memory/pmm.h \
		$(TESTS_DIR)/kernel/include/log/log.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(AARCH64_PT_SW_HOST_CFLAGS) -DAARCH64_PCIE_HOST_TEST=1 -c $< -o $@

$(TEST_BLD)/boot_mmio_production.o: $(TESTS_DIR)/kernel/arch/aarch64/memory/boot_mmio.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(AARCH64_PT_SW_HOST_CFLAGS) -DAARCH64_PCIE_HOST_TEST=1 -c $< -o $@

$(TEST_BLD)/pci_bar_aarch64_production.o: $(TESTS_DIR)/kernel/bus/pci/bar.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(AARCH64_PT_SW_HOST_CFLAGS) -DAARCH64_PCIE_HOST_TEST=1 -c $< -o $@

$(TEST_BLD)/gicv2m_msi_production.o: $(TESTS_DIR)/kernel/arch/aarch64/intr/gicv2m_msi.c \
		$(TESTS_DIR)/kernel/include/arch/pci_msi.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/pci_msi.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/gic_spi_msi.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/pcie.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/gic.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(AARCH64_PT_SW_HOST_CFLAGS) -DAARCH64_PCIE_HOST_TEST=1 -DOS01_HOST_TEST=1 -c $< -o $@

LINK_CFLAGS_aarch64-pcie-ecam = $(HOST_CFLAGS) -DOS01_SELFTEST=1 \
	-I$(TEST_MOCK)/page_table_aarch64_include \
	$(KERNEL_INC) -idirafter $(TESTS_DIR)/libc/include \
	-DAARCH64_PCIE_HOST_TEST=1 -DOS01_HOST_TEST=1 $(FRAMEWORK_INC)
LINK_GROUP_aarch64-pcie-ecam := \
	$(TEST_BLD)/aarch64_pcie_production.o \
	$(TEST_BLD)/gicv2m_msi_production.o \
	$(TEST_BLD)/gic_spi_msi_production.o \
	$(TEST_BLD)/pci_msi_table_production.o \
	$(TEST_BLD)/gic_driver_production.o \
	$(TEST_BLD)/pci_bar_aarch64_production.o \
	$(TEST_BLD)/boot_mmio_production.o \
	$(TEST_BLD)/aarch64_pt_production.o \
	$(TEST_BLD)/vmm_gate_production.o \
	$(TEST_BLD)/vmm_gate_test_stubs.o \
	$(TEST_BLD)/cpumask_production.o \
	$(TEST_BLD)/serial_sink_stub.o \
	$(LIBC_OBJS)

.PHONY: test-aarch64-pcie-ecam
test-aarch64-pcie-ecam: $(TEST_BLD)/test_aarch64_pcie_ecam.elf
	$<

# ── Dynamic TLB shootdown + PSCI boot cpumask tests (Task 3) ───
TLB_CPUMASK_CFLAGS := $(HOST_CFLAGS) \
	-include $(TEST_MOCK)/tlb_test_runtime.h \
	$(KERNEL_INC) $(LIBC_INC) -I$(TEST_INC)

$(TEST_BLD)/tlb_cpumask_tlb.o: $(TESTS_DIR)/kernel/memory/tlb.c \
		$(TEST_MOCK)/tlb_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(TLB_CPUMASK_CFLAGS) -c $< -o $@

$(TEST_BLD)/tlb_cpumask_smp_boot_core.o: $(TESTS_DIR)/kernel/arch/aarch64/smp/smp_boot_core.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(KERNEL_INC) $(LIBC_INC) -c $< -o $@

LINK_CFLAGS_tlb-shootdown-cpumask = $(TLB_CPUMASK_CFLAGS) \
	-DOS01_HOST_PERCPU_T_PROVIDED -DOS01_HOST_SPINLOCK_T_PROVIDED
LINK_GROUP_tlb-shootdown-cpumask := \
	$(TEST_BLD)/tlb_cpumask_tlb.o \
	$(TEST_BLD)/tlb_cpumask_smp_boot_core.o \
	$(TEST_BLD)/cpumask_production.o

# ── Shared user resident leaf ownership (User VM 1 Task 1) ──────
$(TEST_BLD)/user_resident_production.o: $(TESTS_DIR)/kernel/memory/user_resident.c \
		$(TESTS_DIR)/kernel/include/memory/user_resident.h \
		$(TESTS_DIR)/kernel/include/memory/pmm.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(KERNEL_INC) $(LIBC_INC) -c $< -o $@

LINK_CFLAGS_user-resident = $(HOST_CFLAGS) $(KERNEL_INC) $(LIBC_INC)
LINK_GROUP_user-resident := $(TEST_BLD)/user_resident_production.o

# ── Shared backing installation & cross-mm invalidation (User VM 1 Task 5) ──
X86_BACKING_RES_CFLAGS := $(HOST_CFLAGS) $(LIBC_INC) \
	-DOS01_HOST_SPINLOCK_T_PROVIDED \
	$(KERNEL_INC) \
	-include $(TEST_MOCK)/backing_inval/x86_backing_runtime.h \
	-I$(TEST_MOCK) -I$(TEST_INC) -I$(TEST_MOCK)/backing_inval

$(TEST_BLD)/vma_backing_inval_production.o: $(TESTS_DIR)/kernel/arch/x86_64/memory/vma.c \
		$(TESTS_DIR)/kernel/include/memory/vma.h \
		$(TESTS_DIR)/kernel/include/memory/shared_backing.h \
		$(TEST_MOCK)/backing_inval/x86_backing_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(X86_BACKING_RES_CFLAGS) -DOS01_BACKING_INVALIDATION_HOST_TEST -c $< -o $@

$(TEST_BLD)/uaccess_backing_inval_production.o: $(TESTS_DIR)/kernel/arch/x86_64/memory/uaccess.c \
		$(TESTS_DIR)/kernel/include/memory/uaccess.h \
		$(TEST_MOCK)/backing_inval/x86_backing_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(X86_BACKING_RES_CFLAGS) -c $< -o $@

$(TEST_BLD)/vm_area_backing_inval_production.o: $(TESTS_DIR)/kernel/memory/vm_area.c \
		$(TEST_MOCK)/backing_inval/x86_backing_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(X86_BACKING_RES_CFLAGS) -c $< -o $@

$(TEST_BLD)/shared_backing_x86_inval_production.o: $(TESTS_DIR)/kernel/memory/shared_backing.c \
		$(TEST_MOCK)/backing_inval/x86_backing_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(X86_BACKING_RES_CFLAGS) -c $< -o $@

$(TEST_BLD)/user_vm_fault_x86_inval_production.o: $(TESTS_DIR)/kernel/memory/user_vm_fault.c \
		$(TESTS_DIR)/kernel/include/memory/user_vm_fault.h \
		$(TESTS_DIR)/kernel/include/memory/user_vm_range.h \
		$(TESTS_DIR)/kernel/include/memory/vma.h \
		$(TEST_MOCK)/backing_inval/x86_backing_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(X86_BACKING_RES_CFLAGS) -c $< -o $@

$(TEST_BLD)/user_vm_cow_x86_inval_production.o: $(TESTS_DIR)/kernel/memory/user_vm_cow.c \
		$(TESTS_DIR)/kernel/include/memory/user_vm_cow.h \
		$(TESTS_DIR)/kernel/include/memory/user_resident.h \
		$(TEST_MOCK)/backing_inval/x86_backing_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(X86_BACKING_RES_CFLAGS) -c $< -o $@

LINK_CFLAGS_x86-backing-residency = $(X86_BACKING_RES_CFLAGS) $(FRAMEWORK_INC) -pthread
LINK_LDFLAGS_x86-backing-residency = -pthread
LINK_GROUP_x86-backing-residency := \
	$(TEST_BLD)/vma_backing_inval_production.o \
	$(TEST_BLD)/uaccess_backing_inval_production.o \
	$(TEST_BLD)/vm_area_backing_inval_production.o \
	$(TEST_BLD)/shared_backing_x86_inval_production.o \
	$(TEST_BLD)/user_vm_fault_x86_inval_production.o \
	$(TEST_BLD)/user_vm_cow_x86_inval_production.o \
	$(TEST_BLD)/user_resident_production.o

$(TEST_BLD)/user_vm_backing_inval_production.o: \
		$(TESTS_DIR)/kernel/arch/aarch64/memory/user_vm.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/user_vm.h \
		$(TESTS_DIR)/kernel/include/memory/shared_backing.h \
		$(TEST_MOCK)/user_vm_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(USER_VM_HOST_CFLAGS) -DOS01_BACKING_INVALIDATION_HOST_TEST -pthread -c $< -o $@

LINK_CFLAGS_aarch64-backing-invalidation = $(USER_VM_HOST_CFLAGS) -DOS01_BACKING_INVALIDATION_HOST_TEST -pthread
LINK_LDFLAGS_aarch64-backing-invalidation = -pthread
LINK_GROUP_aarch64-backing-invalidation := \
	$(TEST_BLD)/user_vm_policy_production.o \
	$(TEST_BLD)/user_vm_fork_production.o \
	$(TEST_BLD)/vm_area_user_vm_production.o \
	$(TEST_BLD)/user_vm_range_production.o \
	$(TEST_BLD)/user_vm_fault_production.o \
	$(TEST_BLD)/user_vm_cow_production.o \
	$(TEST_BLD)/user_vm_heap_production.o \
	$(TEST_BLD)/user_vm_backing_inval_production.o \
	$(TEST_BLD)/user_vm_leaf_production.o \
	$(TEST_BLD)/shared_backing_production.o \
	$(TEST_BLD)/user_resident_production.o \
	$(TEST_BLD)/user_vm_runtime.o

$(TEST_BLD)/user_vm_range_production.o: $(TESTS_DIR)/kernel/memory/user_vm_range.c \
		$(TESTS_DIR)/kernel/include/memory/user_vm_range.h \
		$(TESTS_DIR)/kernel/include/memory/vm_area.h \
		$(TESTS_DIR)/kernel/include/memory/vma.h \
		$(TESTS_DIR)/kernel/include/memory/shared_backing.h \
		$(TEST_MOCK)/user_vm_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(USER_VM_HOST_CFLAGS) -c $< -o $@

LINK_CFLAGS_user-vm-range = $(USER_VM_HOST_CFLAGS) -pthread
LINK_LDFLAGS_user-vm-range = -pthread
LINK_GROUP_user-vm-range := \
	$(TEST_BLD)/user_vm_range_production.o \
	$(TEST_BLD)/user_vm_fault_production.o \
	$(TEST_BLD)/user_vm_cow_production.o \
	$(TEST_BLD)/user_vm_heap_production.o \
	$(TEST_BLD)/vm_area_user_vm_production.o \
	$(TEST_BLD)/shared_backing_production.o \
	$(TEST_BLD)/user_resident_production.o \
	$(TEST_BLD)/user_vm_runtime.o

# ── Bounded user stack writer (User VM 3 Task 1) ──────────────
# The REAL shared TU, compiled with ARCH_PAGE_OFFSET=0 so a fixture
# "physical" address is the host address of a page image and the
# production Phy_To_Virt() collapses to the identity map.
USER_STACK_HOST_CFLAGS := $(HOST_CFLAGS) -DARCH_PAGE_OFFSET=0 \
                          $(KERNEL_INC) $(LIBC_INC)

$(TEST_BLD)/user_stack_production.o: $(TESTS_DIR)/kernel/memory/user_stack.c \
		$(TESTS_DIR)/kernel/include/memory/user_stack.h \
		$(TESTS_DIR)/kernel/include/memory/vma.h \
		$(TESTS_DIR)/kernel/include/memory/memory.h \
		$(TESTS_DIR)/kernel/include/memory/pmm.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(USER_STACK_HOST_CFLAGS) -c $< -o $@

LINK_CFLAGS_user-stack-writer = $(USER_STACK_HOST_CFLAGS)
LINK_GROUP_user-stack-writer := $(TEST_BLD)/user_stack_production.o

# ── x86 user stack installer / writer (User VM 3 Task 2) ─────────
# Real mapper (vmm.c) + real VMA list + real installer/writer + the
# shared bounded writer.  The installer/writer/VMA TUs need a complete
# mm_t, which the force-included runtime header provides; the page-table
# TUs compile against the real headers with ARCH_PAGE_OFFSET=0.
X86_USTACK_HOST_CFLAGS := $(HOST_CFLAGS) $(LIBC_INC) \
                          $(KERNEL_INC) \
                          -include $(TEST_MOCK)/x86_user_stack/x86_user_stack_runtime.h \
                          -I$(TEST_MOCK) -I$(TEST_INC) \
                          -DARCH_PAGE_OFFSET=0
X86_USTACK_PT_CFLAGS := $(PT_CONTRACT_HOST_CFLAGS) $(LIBC_INC) \
                       -DARCH_PAGE_OFFSET=0

$(TEST_BLD)/x86_user_stack_production.o: \
		$(TESTS_DIR)/kernel/arch/x86_64/memory/user_stack.c \
		$(TESTS_DIR)/kernel/include/arch/x86_64/user_stack.h \
		$(TESTS_DIR)/kernel/include/memory/user_stack.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(X86_USTACK_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/x86_user_stack_vmm_production.o: \
		$(TESTS_DIR)/kernel/arch/x86_64/memory/vmm.c \
		$(TESTS_DIR)/kernel/include/arch/x86_64/vmm.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(X86_USTACK_PT_CFLAGS) -ffunction-sections -fdata-sections -c $< -o $@

$(TEST_BLD)/x86_user_stack_vm_area_production.o: \
		$(TESTS_DIR)/kernel/memory/vm_area.c \
		$(TESTS_DIR)/kernel/include/memory/vm_area.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(X86_USTACK_HOST_CFLAGS) -c $< -o $@

LINK_CFLAGS_x86-user-stack = $(X86_USTACK_HOST_CFLAGS) \
                             -ffunction-sections -fdata-sections
LINK_LDFLAGS_x86-user-stack = -Wl,--gc-sections -Wl,--wrap=calloc
LINK_GROUP_x86-user-stack := \
	$(TEST_BLD)/x86_user_stack_production.o \
	$(TEST_BLD)/x86_user_stack_vmm_production.o \
	$(TEST_BLD)/x86_user_stack_vm_area_production.o \
	$(TEST_BLD)/user_resident_production.o \
	$(TEST_BLD)/user_stack_production.o

# ── aarch64 product user stack (User VM 3 Task 3) ──────────────
# REAL image constructor + REAL ELF parser + REAL shared layout
# validator + REAL resident policy / fork transaction + the shared
# bounded writer.  Only the two AArch64 cache-maintenance assembly
# entries of user_elf.c are excluded from THIS host build; the
# runtime supplies the aarch64_elf_clean_code_page /
# aarch64_elf_sync_icache stubs.
$(TEST_BLD)/aarch64_user_image_production.o: \
		$(TESTS_DIR)/kernel/arch/aarch64/memory/user_image.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/user_image.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/user_elf.h \
		$(TESTS_DIR)/kernel/include/memory/user_stack.h \
		$(TEST_MOCK)/user_vm_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(USER_VM_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/aarch64_user_elf_production.o: \
		$(TESTS_DIR)/kernel/arch/aarch64/fs/user_elf.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/user_elf.h \
		$(TEST_MOCK)/user_vm_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(USER_VM_HOST_CFLAGS) \
		-DOS01_AARCH64_USER_ELF_HOST_NO_CACHE_ASM -c $< -o $@

$(TEST_BLD)/elf_layout_a64_production.o: \
		$(TESTS_DIR)/kernel/fs/elf_layout.c \
		$(TESTS_DIR)/kernel/include/fs/elf_layout.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(USER_VM_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/user_stack_a64_production.o: \
		$(TESTS_DIR)/kernel/memory/user_stack.c \
		$(TESTS_DIR)/kernel/include/memory/user_stack.h \
		$(TEST_MOCK)/user_vm_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(USER_VM_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/elf_load_a64_production.o: \
		$(TESTS_DIR)/kernel/fs/elf_load.c \
		$(TESTS_DIR)/kernel/include/fs/elf_load.h \
		$(TEST_MOCK)/user_vm_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(USER_VM_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/elf_pie_a64_production.o: \
		$(TESTS_DIR)/kernel/fs/elf_pie.c \
		$(TESTS_DIR)/kernel/include/fs/elf_pie.h \
		$(TEST_MOCK)/user_vm_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(USER_VM_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/user_stack_build_a64_production.o: \
		$(TESTS_DIR)/kernel/memory/user_stack_build.c \
		$(TESTS_DIR)/kernel/include/memory/user_stack_build.h \
		$(TEST_MOCK)/user_vm_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(USER_VM_HOST_CFLAGS) -c $< -o $@

LINK_CFLAGS_aarch64-user-image-stack = $(USER_VM_HOST_CFLAGS) -pthread
LINK_LDFLAGS_aarch64-user-image-stack = -pthread
LINK_GROUP_aarch64-user-image-stack := \
	$(TEST_BLD)/aarch64_user_image_production.o \
	$(TEST_BLD)/aarch64_user_elf_production.o \
	$(TEST_BLD)/elf_layout_a64_production.o \
	$(TEST_BLD)/elf_load_a64_production.o \
	$(TEST_BLD)/user_stack_a64_production.o \
	$(TEST_BLD)/user_stack_build_a64_production.o \
	$(TEST_BLD)/elf_pie_a64_production.o \
	$(TEST_BLD)/user_vm_policy_production.o \
	$(TEST_BLD)/user_vm_fork_production.o \
	$(TEST_BLD)/vm_area_user_vm_production.o \
	$(TEST_BLD)/user_vm_range_production.o \
	$(TEST_BLD)/user_vm_fault_production.o \
	$(TEST_BLD)/user_vm_cow_production.o \
	$(TEST_BLD)/user_vm_heap_production.o \
	$(TEST_BLD)/user_vm_leaf_production.o \
	$(TEST_BLD)/shared_backing_production.o \
	$(TEST_BLD)/user_resident_production.o \
	$(TEST_BLD)/user_vm_runtime.o

# Aggregated user VM range + AArch64 user image/stack suite (@os01-test link: user-vm-stack-suite)
LINK_CFLAGS_user-vm-stack-suite = $(USER_VM_HOST_CFLAGS) -pthread
LINK_LDFLAGS_user-vm-stack-suite = -pthread
LINK_GROUP_user-vm-stack-suite := $(LINK_GROUP_aarch64-user-image-stack)

# ── AArch64 cross-core IPI remote mm/TLB quiesce engine ─────────
MM_QUIESCE_HOST_CFLAGS := $(HOST_CFLAGS) -DOS01_HOST_TEST $(KERNEL_INC) \
                          -include $(TEST_MOCK)/mm_quiesce_test_runtime.h

$(TEST_BLD)/vmm_gate_mm_quiesce_production.o: \
		$(TESTS_DIR)/kernel/arch/aarch64/memory/vmm_gate.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/vmm_gate.h \
		$(TEST_MOCK)/mm_quiesce_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(MM_QUIESCE_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/user_mm_quiesce_production.o: \
		$(TESTS_DIR)/kernel/arch/aarch64/memory/user_mm_quiesce.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/vmm_gate.h \
		$(TEST_MOCK)/mm_quiesce_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(MM_QUIESCE_HOST_CFLAGS) -c $< -o $@

LINK_CFLAGS_aarch64-mm-quiesce = $(MM_QUIESCE_HOST_CFLAGS) $(FRAMEWORK_INC) $(LIBC_INC)
LINK_GROUP_aarch64-mm-quiesce := \
	$(TEST_BLD)/user_mm_quiesce_production.o \
	$(TEST_BLD)/vmm_gate_mm_quiesce_production.o \
	$(TEST_BLD)/cpumask_production.o

# ── KASan shadow boundaries + x86_64 VMM lifetime ───────────────
KASAN_BOUNDARIES_HOST_CFLAGS := $(PT_CONTRACT_HOST_CFLAGS) $(LIBC_INC) \
	-DOS01_KASAN=1 -DARCH_PAGE_OFFSET=0 \
	-DKASAN_KERNEL_VA_BASE=0x0000400000000000ULL \
	-DKASAN_SHADOW_OFFSET=0x0000100000000000ULL \
	-DKASAN_SHADOW_BASE=0x0000180000000000ULL \
	-DKASAN_SHADOW_PML4_INDEX=48 \
	-DKASAN_FB_PML4_INDEX=49

$(TEST_BLD)/kasan_shadow_host.o: \
		$(TESTS_DIR)/kernel/arch/x86_64/memory/kasan_shadow.c \
		$(TESTS_DIR)/kernel/include/kasan/kasan.h \
		$(TESTS_DIR)/kernel/include/arch/kasan.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/vmm.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/pte.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(KASAN_BOUNDARIES_HOST_CFLAGS) -ffunction-sections -fdata-sections -c $< -o $@

$(TEST_BLD)/x86_vmm_kasan_host.o: \
		$(TESTS_DIR)/kernel/arch/x86_64/memory/vmm.c \
		$(TESTS_DIR)/kernel/include/kasan/kasan.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/vmm.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/pte.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(KASAN_BOUNDARIES_HOST_CFLAGS) -ffunction-sections -fdata-sections -c $< -o $@

$(TEST_BLD)/kasan_core_host.o: \
		$(TESTS_DIR)/kernel/kasan/kasan.c \
		$(TESTS_DIR)/kernel/include/kasan/kasan.h \
		$(TESTS_DIR)/kernel/include/arch/kasan.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(KASAN_BOUNDARIES_HOST_CFLAGS) -ffunction-sections -fdata-sections -c $< -o $@

$(TEST_BLD)/kasan_globals_host.o: \
		$(TESTS_DIR)/kernel/kasan/globals.c \
		$(TESTS_DIR)/kernel/include/kasan/kasan.h \
		$(TESTS_DIR)/kernel/include/arch/kasan.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(KASAN_BOUNDARIES_HOST_CFLAGS) -ffunction-sections -fdata-sections -c $< -o $@

$(TEST_BLD)/kasan_fork_helper.o: $(TEST_MOCK)/kasan_fork_helper.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) -O2 -c $< -o $@

LINK_CFLAGS_kasan-boundaries = $(KASAN_BOUNDARIES_HOST_CFLAGS) $(FRAMEWORK_INC)
LINK_LDFLAGS_kasan-boundaries = -Wl,--gc-sections -Wl,--wrap=calloc
LINK_GROUP_kasan-boundaries := \
	$(TEST_BLD)/kasan_shadow_host.o \
	$(TEST_BLD)/kasan_core_host.o \
	$(TEST_BLD)/kasan_globals_host.o \
	$(TEST_BLD)/x86_vmm_kasan_host.o \
	$(TEST_BLD)/user_resident_production.o \
	$(TEST_BLD)/kasan_fork_helper.o
