# ── BOOT-1 CPU lifecycle host tests ─────────────────────────────
# Both cases compile the REAL production object and replace only the
# machine boundary via preinclude mocks (mock/boot_cpu_runtime.h for
# percpu.c, mock/x86_smp_boot_sync_runtime.h for boot_sync.c) — the
# construction and bounded-wait algorithms under test are never
# reimplemented in the tests.


# Private object names: no other suite may own the production compile of
# these sources, and a shared name would clobber that object.
BOOT_CPU_HOST_CFLAGS := $(HOST_CFLAGS) $(KERNEL_INC) $(LIBC_INC) -I$(TEST_INC)
BOOT_CPU_PROD_CFLAGS := $(BOOT_CPU_HOST_CFLAGS) \
    -include $(TEST_MOCK)/boot_cpu_runtime.h

$(TEST_BLD)/boot_cpu_percpu_production.o: $(TESTS_DIR)/kernel/percpu/percpu.c \
		$(TEST_MOCK)/boot_cpu_runtime.h \
		$(TESTS_DIR)/kernel/include/percpu/percpu.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT_CPU_PROD_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_boot_cpu_lifecycle.o: $(TEST_CASES)/test_boot_cpu_lifecycle.c \
		$(TEST_MOCK)/boot_cpu_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT_CPU_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_boot_cpu_lifecycle.elf: $(TEST_BLD)/test_boot_cpu_lifecycle.o \
		$(TEST_BLD)/boot_cpu_percpu_production.o
	$(HOST_CC) -o $@ $^

X86_BOOT_SYNC_HOST_CFLAGS := $(HOST_CFLAGS) $(KERNEL_INC) -I$(TEST_INC)
X86_BOOT_SYNC_PROD_CFLAGS := $(X86_BOOT_SYNC_HOST_CFLAGS) \
	-include $(TEST_MOCK)/x86_smp_boot_sync_runtime.h

$(TEST_BLD)/x86_boot_sync_production.o: \
		$(TESTS_DIR)/kernel/arch/x86_64/smp/boot_sync.c \
		$(TESTS_DIR)/kernel/include/arch/x86_64/smp/boot_sync.h \
		$(TEST_MOCK)/x86_smp_boot_sync_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(X86_BOOT_SYNC_PROD_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_x86_smp_boot_sync.o: $(TEST_CASES)/test_x86_smp_boot_sync.c \
		$(TEST_MOCK)/x86_smp_boot_sync_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(X86_BOOT_SYNC_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_x86_smp_boot_sync.elf: $(TEST_BLD)/test_x86_smp_boot_sync.o \
		$(TEST_BLD)/x86_boot_sync_production.o
	$(HOST_CC) -o $@ $^

# Focused dispatch (root entry: make test-boot-lifecycle-host CASE=...):
#   construction — the real construction test + existing layout/publish
#                  tests; does NOT build the wait binary
#   wait         — only the bounded-wait helper test
#   all          — both groups
.PHONY: test_boot_lifecycle_construction test_boot_lifecycle_wait test_boot_lifecycle_all
test_boot_lifecycle_construction: $(TEST_BLD)/test_boot_cpu_lifecycle.elf \
		test_percpu_layout test_double_state_publish
	$(TEST_BLD)/test_boot_cpu_lifecycle.elf

test_boot_lifecycle_wait: $(TEST_BLD)/test_x86_smp_boot_sync.elf
	$(TEST_BLD)/test_x86_smp_boot_sync.elf

test_boot_lifecycle_all: test_boot_lifecycle_construction test_boot_lifecycle_wait \
	test_tlb_serial_protocol

# ── Sched Subsystem Host Tests (spec §5) ────────────────────────


# Focused boundary test links the production dispatcher.
$(TEST_BLD)/syscall_dispatch_production.o: $(TESTS_DIR)/kernel/syscall/dispatch.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(KERNEL_INC) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/test_syscall_dispatch.o: $(TEST_CASES)/test_syscall_dispatch.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(KERNEL_INC) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/test_syscall_dispatch.elf: $(TEST_BLD)/test_syscall_dispatch.o $(TEST_BLD)/syscall_dispatch_production.o
	$(HOST_CC) -o $@ $^

.PHONY: test-syscall-dispatch
test-syscall-dispatch: $(TEST_BLD)/test_syscall_dispatch.elf \
		$(TEST_BLD)/test_syscall_dispatch_subset.elf
	$(TEST_BLD)/test_syscall_dispatch.elf
	$(TEST_BLD)/test_syscall_dispatch_subset.elf

# ── AArch64 syscall subset (M4 Task 1) ─────────────────────────
#
# The SAME production dispatcher source, compiled with the AArch64
# subset configuration: only the four shared native entries stay
# visible.  The case source is shared with the full-table binary — the
# subset assertions live behind OS01_SYSCALL_A64_SUBSET in the case
# itself, so both configurations are proven by one source of truth.


$(TEST_BLD)/syscall_dispatch_a64_subset_production.o: \
		$(TESTS_DIR)/kernel/syscall/dispatch.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(KERNEL_INC) -DOS01_SYSCALL_A64_SUBSET=1 \
		-DOS01_HAS_NET=1 -DOS01_HAS_USERSPACE=1 -DOS01_HAS_VFS=1 \
		-c $< -o $@

$(TEST_BLD)/test_syscall_dispatch_subset.o: $(TEST_CASES)/test_syscall_dispatch.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(KERNEL_INC) -DOS01_SYSCALL_A64_SUBSET=1 \
		-DOS01_HAS_NET=1 -DOS01_HAS_USERSPACE=1 -DOS01_HAS_VFS=1 \
		-c $< -o $@

$(TEST_BLD)/test_syscall_dispatch_subset.elf: \
		$(TEST_BLD)/test_syscall_dispatch_subset.o \
		$(TEST_BLD)/syscall_dispatch_a64_subset_production.o
	$(HOST_CC) -o $@ $^

$(TEST_BLD)/compat_dispatch_production.o: $(TESTS_DIR)/kernel/syscall/compat/dispatch.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(KERNEL_INC) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/compat_table_x86_64_production.o: $(TESTS_DIR)/kernel/syscall/compat/table_x86_64.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(KERNEL_INC) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/compat_proc_production.o: $(TESTS_DIR)/kernel/syscall/compat/proc.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(KERNEL_INC) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/compat_fs_production.o: $(TESTS_DIR)/kernel/syscall/compat/fs.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(KERNEL_INC) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/test_compat_linux.o: $(TEST_CASES)/test_compat_linux.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(KERNEL_INC) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/test_compat_linux.elf: $(TEST_BLD)/test_compat_linux.o \
    $(TEST_BLD)/sched_resource_production.o \
    $(TEST_BLD)/syscall_dispatch_production.o \
    $(TEST_BLD)/compat_dispatch_production.o \
    $(TEST_BLD)/compat_table_x86_64_production.o \
    $(TEST_BLD)/compat_proc_production.o \
    $(TEST_BLD)/compat_fs_production.o
	$(HOST_CC) -o $@ $^

.PHONY: test-compat-linux
test-compat-linux: $(TEST_BLD)/test_compat_linux.elf
	$<

$(TEST_BLD)/sched_resource_production.o: $(TESTS_DIR)/kernel/sched/resource.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(KERNEL_INC) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/sys_resource_production.o: $(TESTS_DIR)/kernel/syscall/sys_resource.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(KERNEL_INC) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/libc_resource_production.o: $(TESTS_DIR)/libc/resource/resource.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(KERNEL_INC) $(LIBC_INC) -D'errno=(*__errno_location())' -include $(TEST_INC)/gfx_client_errno.h -c $< -o $@

# The test_nofile_limits case (ARCH-10 Task 5 resource limits + Task 6
# descriptor installation) is built by hosttests/mk/fs.mk — it links the
# production descriptor-installation objects.

# Standalone wait test
$(TEST_BLD)/test_wait_basic.elf: $(TEST_BLD)/test_wait_basic.o
	$(HOST_CC) -o $@ $<

# Standalone exact-address futex test
$(TEST_BLD)/test_futex_exact.elf: $(TEST_BLD)/test_futex_exact.o
	$(HOST_CC) -o $@ $<

# Sync primitive test — compiles the real rwlock/seqlock implementations.
$(TEST_BLD)/test_sync_primitives.o: $(TEST_CASES)/test_sync_primitives.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(SYNC_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/rwlock.o: $(TESTS_DIR)/kernel/sync/rwlock.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(SYNC_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/seqlock.o: $(TESTS_DIR)/kernel/sync/seqlock.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(SYNC_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_sync_primitives.elf: $(TEST_BLD)/test_sync_primitives.o \
		$(TEST_BLD)/rwlock.o $(TEST_BLD)/seqlock.o
	$(HOST_CC) -pthread -o $@ $^

# Mutex handshake test
MUTEX_HOST_CFLAGS := $(HOST_CFLAGS) -include $(TEST_MOCK)/mutex_runtime.h \
    -I$(TEST_INC) $(KERNEL_INC) -idirafter $(TESTS_DIR)/libc/include

$(TEST_BLD)/mutex_handshake.o: $(TESTS_DIR)/kernel/sync/mutex.c $(TEST_MOCK)/mutex_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(MUTEX_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/mutex_wait.o: $(TESTS_DIR)/kernel/sync/wait.c $(TEST_MOCK)/mutex_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(MUTEX_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_mutex_handshake.o: $(TEST_CASES)/test_mutex_handshake.c $(TEST_MOCK)/mutex_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(MUTEX_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_mutex_handshake.elf: $(TEST_BLD)/test_mutex_handshake.o \
        $(TEST_BLD)/mutex_handshake.o $(TEST_BLD)/mutex_wait.o
	$(HOST_CC) -Wl,--wrap=wait_queue_arm -Wl,--wrap=wait_queue_sleep -o $@ $^

# ap_work protocol hosttest (M3 Task 10)
AP_WORK_HOST_CFLAGS := $(HOST_CFLAGS) $(KERNEL_INC)
AP_WORK_PROD_CFLAGS := $(AP_WORK_HOST_CFLAGS) \
                        -include $(TEST_MOCK)/ap_work_test_runtime.h

$(TEST_BLD)/ap_work_production.o: $(TESTS_DIR)/kernel/arch/aarch64/smp/ap_work.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/ap_work.h \
		$(TEST_MOCK)/ap_work_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(AP_WORK_PROD_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_ap_work_protocol.o: $(TEST_CASES)/test_ap_work_protocol.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/ap_work.h \
		$(TEST_MOCK)/ap_work_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(AP_WORK_HOST_CFLAGS) $(FRAMEWORK_INC) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/test_ap_work_protocol.elf: $(TEST_BLD)/test_ap_work_protocol.o \
		$(TEST_BLD)/ap_work_production.o
	$(HOST_CC) -o $@ $^

.PHONY: test_ap_work_protocol
test_ap_work_protocol: $(TEST_BLD)/test_ap_work_protocol.elf
	$<

# percpu_t layout pin hosttest (M3 Task 9)
$(TEST_BLD)/test_percpu_layout.o: $(TEST_CASES)/test_percpu_layout.c \
		$(TESTS_DIR)/kernel/include/percpu/percpu.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) -I$(TEST_INC) $(KERNEL_INC) $(LIBC_INC) \
		-c $< -o $@

$(TEST_BLD)/test_percpu_layout.elf: $(TEST_BLD)/test_percpu_layout.o
	$(HOST_CC) -o $@ $^

.PHONY: test_percpu_layout
test_percpu_layout: $(TEST_BLD)/test_percpu_layout.elf
	$<

# Process-image lifecycle test
LIFECYCLE_HOST_CFLAGS := $(HOST_CFLAGS) $(LIBC_INC) \
                         $(KERNEL_INC) \
                         -include $(TEST_MOCK)/lifecycle/lifecycle_runtime.h \
                         -I$(TEST_MOCK) -I$(TEST_INC) \
                         -I$(TEST_MOCK)/lifecycle

$(TEST_BLD)/brk_lifecycle_production.o: $(TESTS_DIR)/kernel/arch/x86_64/memory/brk.c \
		$(TESTS_DIR)/kernel/include/memory/vma.h \
		$(TESTS_DIR)/kernel/include/memory/vm_area.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/vma.h \
		$(TEST_MOCK)/lifecycle/lifecycle_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(LIFECYCLE_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/mmap_lifecycle_production.o: $(TESTS_DIR)/kernel/arch/x86_64/memory/mmap.c \
		$(TESTS_DIR)/kernel/include/memory/vma.h \
		$(TESTS_DIR)/kernel/include/memory/vm_area.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/vma.h \
		$(TEST_MOCK)/lifecycle/lifecycle_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(LIFECYCLE_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/vma_production.o: $(TESTS_DIR)/kernel/arch/x86_64/memory/vma.c \
		$(TESTS_DIR)/kernel/include/memory/vma.h \
		$(TESTS_DIR)/kernel/include/memory/vm_area.h \
		$(TESTS_DIR)/kernel/include/sched/task.h \
		$(TEST_MOCK)/lifecycle/lifecycle_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(LIFECYCLE_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/vm_area_lifecycle_production.o: $(TESTS_DIR)/kernel/memory/vm_area.c \
		$(TESTS_DIR)/kernel/include/memory/vm_area.h \
		$(TESTS_DIR)/kernel/include/memory/vma.h \
		$(TEST_MOCK)/lifecycle/lifecycle_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(LIFECYCLE_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/user_vm_range_lifecycle_production.o: $(TESTS_DIR)/kernel/memory/user_vm_range.c \
		$(TESTS_DIR)/kernel/include/memory/user_vm_range.h \
		$(TESTS_DIR)/kernel/include/memory/vm_area.h \
		$(TESTS_DIR)/kernel/include/memory/vma.h \
		$(TEST_MOCK)/lifecycle/lifecycle_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(LIFECYCLE_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/user_vm_fault_lifecycle_production.o: $(TESTS_DIR)/kernel/memory/user_vm_fault.c \
		$(TESTS_DIR)/kernel/include/memory/user_vm_fault.h \
		$(TESTS_DIR)/kernel/include/memory/user_vm_range.h \
		$(TESTS_DIR)/kernel/include/memory/vma.h \
		$(TEST_MOCK)/lifecycle/lifecycle_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(LIFECYCLE_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/user_vm_cow_lifecycle_production.o: $(TESTS_DIR)/kernel/memory/user_vm_cow.c \
		$(TESTS_DIR)/kernel/include/memory/user_vm_cow.h \
		$(TESTS_DIR)/kernel/include/memory/user_resident.h \
		$(TEST_MOCK)/lifecycle/lifecycle_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(LIFECYCLE_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/user_vm_heap_lifecycle_production.o: $(TESTS_DIR)/kernel/memory/user_vm_heap.c \
		$(TESTS_DIR)/kernel/include/memory/user_vm_heap.h \
		$(TESTS_DIR)/kernel/include/memory/user_vm_cow.h \
		$(TESTS_DIR)/kernel/include/memory/user_vm_fault.h \
		$(TEST_MOCK)/lifecycle/lifecycle_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(LIFECYCLE_HOST_CFLAGS) -c $< -o $@

# mm_alloc moved out of vma.c (aarch64 M4 user-mm plan Task 1) — the
# lifecycle suite links the production mm.c object so the mm_t lifecycle
# stays covered by the same harness.
$(TEST_BLD)/mm_production.o: $(TESTS_DIR)/kernel/memory/mm.c \
		$(TESTS_DIR)/kernel/include/memory/mm.h \
		$(TESTS_DIR)/kernel/include/memory/vma.h \
		$(TEST_MOCK)/lifecycle/lifecycle_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(LIFECYCLE_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/lifecycle_stubs.o: $(TEST_MOCK)/lifecycle/lifecycle_stubs.c \
		$(TEST_MOCK)/lifecycle/lifecycle_stubs.h \
		$(TEST_MOCK)/lifecycle/lifecycle_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(LIFECYCLE_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_process_image_lifecycle.o: $(TEST_CASES)/test_process_image_lifecycle.c \
		$(TEST_MOCK)/lifecycle/lifecycle_stubs.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(LIFECYCLE_HOST_CFLAGS) $(FRAMEWORK_INC) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/test_process_image_lifecycle.elf: $(TEST_BLD)/test_process_image_lifecycle.o \
		$(TEST_BLD)/brk_lifecycle_production.o \
		$(TEST_BLD)/mmap_lifecycle_production.o \
		$(TEST_BLD)/vma_production.o \
		$(TEST_BLD)/vm_area_lifecycle_production.o \
		$(TEST_BLD)/user_vm_range_lifecycle_production.o \
		$(TEST_BLD)/user_vm_fault_lifecycle_production.o \
		$(TEST_BLD)/user_vm_cow_lifecycle_production.o \
		$(TEST_BLD)/user_vm_heap_lifecycle_production.o \
		$(TEST_BLD)/mm_production.o \
		$(TEST_BLD)/user_resident_production.o \
		$(TEST_BLD)/lifecycle_stubs.o
	$(HOST_CC) -Wl,--wrap=kmalloc,--wrap=kfree -o $@ $^

# Fork / teardown 4 KiB ownership test
FORK_USER_MAP_HOST_CFLAGS := $(HOST_CFLAGS) $(LIBC_INC) \
                              $(KERNEL_INC) \
                              -include $(TEST_MOCK)/fork_user_map/fork_user_map_runtime.h \
                              -I$(TEST_MOCK) -I$(TEST_INC) \
                              -I$(TEST_MOCK)/fork_user_map

$(TEST_BLD)/brk_fork_user_map_production.o: $(TESTS_DIR)/kernel/arch/x86_64/memory/brk.c \
		$(TESTS_DIR)/kernel/include/memory/vma.h \
		$(TESTS_DIR)/kernel/include/memory/vm_area.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/vma.h \
		$(TEST_MOCK)/fork_user_map/fork_user_map_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(FORK_USER_MAP_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/vma_fork_user_map_production.o: $(TESTS_DIR)/kernel/arch/x86_64/memory/vma.c \
		$(TESTS_DIR)/kernel/include/memory/vma.h \
		$(TESTS_DIR)/kernel/include/memory/vm_area.h \
		$(TEST_MOCK)/fork_user_map/fork_user_map_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(FORK_USER_MAP_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/vm_area_fork_user_map_production.o: $(TESTS_DIR)/kernel/memory/vm_area.c \
		$(TESTS_DIR)/kernel/include/memory/vm_area.h \
		$(TESTS_DIR)/kernel/include/memory/vma.h \
		$(TEST_MOCK)/fork_user_map/fork_user_map_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(FORK_USER_MAP_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/user_vm_fault_fork_user_map_production.o: $(TESTS_DIR)/kernel/memory/user_vm_fault.c \
		$(TESTS_DIR)/kernel/include/memory/user_vm_fault.h \
		$(TESTS_DIR)/kernel/include/memory/user_vm_range.h \
		$(TESTS_DIR)/kernel/include/memory/vma.h \
		$(TEST_MOCK)/fork_user_map/fork_user_map_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(FORK_USER_MAP_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/user_vm_cow_fork_user_map_production.o: $(TESTS_DIR)/kernel/memory/user_vm_cow.c \
		$(TESTS_DIR)/kernel/include/memory/user_vm_cow.h \
		$(TESTS_DIR)/kernel/include/memory/user_resident.h \
		$(TEST_MOCK)/fork_user_map/fork_user_map_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(FORK_USER_MAP_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/user_vm_heap_fork_user_map_production.o: $(TESTS_DIR)/kernel/memory/user_vm_heap.c \
		$(TESTS_DIR)/kernel/include/memory/user_vm_heap.h \
		$(TESTS_DIR)/kernel/include/memory/user_vm_cow.h \
		$(TESTS_DIR)/kernel/include/memory/user_vm_fault.h \
		$(TEST_MOCK)/fork_user_map/fork_user_map_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(FORK_USER_MAP_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/mm_fork_user_map_production.o: $(TESTS_DIR)/kernel/memory/mm.c \
		$(TESTS_DIR)/kernel/include/memory/mm.h \
		$(TEST_MOCK)/fork_user_map/fork_user_map_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(FORK_USER_MAP_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/fork_user_map_stubs.o: $(TEST_MOCK)/fork_user_map/fork_user_map_stubs.c \
		$(TEST_MOCK)/fork_user_map/fork_user_map_stubs.h \
		$(TEST_MOCK)/fork_user_map/fork_user_map_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(FORK_USER_MAP_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_fork_user_map.o: $(TEST_CASES)/test_fork_user_map.c \
		$(TEST_MOCK)/fork_user_map/fork_user_map_stubs.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(FORK_USER_MAP_HOST_CFLAGS) $(FRAMEWORK_INC) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/test_fork_user_map.elf: $(TEST_BLD)/test_fork_user_map.o \
		$(TEST_BLD)/brk_fork_user_map_production.o \
		$(TEST_BLD)/vma_fork_user_map_production.o \
		$(TEST_BLD)/vm_area_fork_user_map_production.o \
		$(TEST_BLD)/user_vm_fault_fork_user_map_production.o \
		$(TEST_BLD)/user_vm_cow_fork_user_map_production.o \
		$(TEST_BLD)/user_vm_heap_fork_user_map_production.o \
		$(TEST_BLD)/mm_fork_user_map_production.o \
		$(TEST_BLD)/user_resident_production.o \
		$(TEST_BLD)/fork_user_map_stubs.o
	$(HOST_CC) -o $@ $^

# M3 Task 11: BSP double-state publish ordering
GIC_MARKER_CFLAGS ?= $(HOST_CFLAGS) -DOS01_KERNEL_SRC=\"$(TESTS_DIR)\" \
                     -I$(TEST_INC) -include $(TEST_MOCK)/test_platform.h

$(TEST_BLD)/test_double_state_publish.o: $(TEST_CASES)/test_double_state_publish.c \
		$(TESTS_DIR)/kernel/core/smp.c \
		$(TESTS_DIR)/kernel/arch/aarch64/boot/main.c \
		$(TESTS_DIR)/kernel/arch/aarch64/smp/smp.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(GIC_MARKER_CFLAGS) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/test_double_state_publish.elf: $(TEST_BLD)/test_double_state_publish.o
	$(HOST_CC) -o $@ $<

.PHONY: test_double_state_publish
test_double_state_publish: $(TEST_BLD)/test_double_state_publish.elf
	$<

# Clocksource test
CLOCKSOURCE_HOST_CFLAGS := $(HOST_CFLAGS) $(KERNEL_INC) $(LIBC_INC) -I$(TEST_INC)
CLOCKSOURCE_PREINCLUDE := -include $(TEST_MOCK)/clocksource_test_runtime.h

$(TEST_BLD)/clocksource_production.o: $(TESTS_DIR)/kernel/time/clocksource.c \
		$(TESTS_DIR)/kernel/include/time/clocksource.h \
		$(TESTS_DIR)/kernel/include/time/clocksource_internal.h \
		$(TEST_MOCK)/clocksource_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(CLOCKSOURCE_HOST_CFLAGS) \
		$(CLOCKSOURCE_PREINCLUDE) -c $< -o $@

$(TEST_BLD)/clocksource_test_stubs.o: $(TEST_MOCK)/clocksource_test_stubs.c \
		$(TEST_MOCK)/clocksource_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(CLOCKSOURCE_HOST_CFLAGS) \
		$(CLOCKSOURCE_PREINCLUDE) -c $< -o $@

$(TEST_BLD)/test_clocksource.o: $(TEST_CASES)/test_clocksource.c \
		$(TESTS_DIR)/kernel/include/time/clocksource.h \
		$(TESTS_DIR)/kernel/include/time/clocksource_internal.h \
		$(TEST_MOCK)/clocksource_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(CLOCKSOURCE_HOST_CFLAGS) \
		$(CLOCKSOURCE_PREINCLUDE) -c $< -o $@

$(TEST_BLD)/test_clocksource.elf: $(TEST_BLD)/test_clocksource.o \
		$(TEST_BLD)/clocksource_production.o \
		$(TEST_BLD)/clocksource_test_stubs.o
	$(HOST_CC) -o $@ $^

.PHONY: test_clocksource
test_clocksource: $(TEST_BLD)/test_clocksource.elf
	$<

# M3.5 Task 23: smp_starting gate
$(TEST_BLD)/test_smp_starting_gate.o: $(TEST_CASES)/test_smp_starting_gate.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/vmm_gate.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/dtb.h \
		$(TEST_MOCK)/vmm_gate_test_runtime.h \
		$(TESTS_DIR)/kernel/arch/aarch64/memory/page_table.c \
		$(TESTS_DIR)/kernel/arch/aarch64/memory/vmm_backend.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(VMM_GATE_HOST_CFLAGS) -DOS01_KERNEL_SRC=\"$(TESTS_DIR)\" \
		$(FRAMEWORK_INC) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/test_smp_starting_gate.elf: $(TEST_BLD)/test_smp_starting_gate.o \
		$(TEST_BLD)/vmm_gate_production.o \
		$(TEST_BLD)/cpumask_production.o
	$(HOST_CC) -o $@ $^

.PHONY: test_smp_starting_gate
test_smp_starting_gate: $(TEST_BLD)/test_smp_starting_gate.elf
	$<

# EL1 scheduler context, constructor and layout regression tests.


# aarch64 EL1 scheduler plan Phase 5 Task 4 (spec §10.1 items 1-2):
# host-compiles the REAL <arch/context.h> facade so the kernel's own
# compile-time layout asserts run in a host build too, then checks the
# x86 thread_t offsets against their RECORDED values (independent of the
# header's asserts — editing those alone cannot hide a drift).
$(TEST_BLD)/test_sched_layout_offsets.elf: $(TEST_CASES)/test_sched_layout_offsets.c \
		$(TESTS_DIR)/kernel/include/arch/context.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/context.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(KERNEL_INC) -I$(TEST_INC) $(LIBC_INC) -c $< -o $(TEST_BLD)/test_sched_layout_offsets.o
	$(HOST_CC) -o $@ $(TEST_BLD)/test_sched_layout_offsets.o

.PHONY: test-sched-layout-offsets
test-sched-layout-offsets: $(TEST_BLD)/test_sched_layout_offsets.elf
	$<

# aarch64 EL1 scheduler plan Phase 1, Task 2: common switch tail.
# Host-compiles the REAL kernel/sched/kthread.c against
# mock/switch_complete_test_runtime.h, which short-circuits sched/task.h +
# sched/internal.h + memory/slab.h and provides a test-controlled current
# plus spy task_finish_switch / kfree (defined in the test TU).  The spy
# finish POISONS prev's members, so the case proves the tail captures the
# objects to release BEFORE the on_cpu publish (spec §8.3: a waiter may
# free prev the moment task_finish_switch clears on_cpu) and never reads
# prev after it.
SWITCH_TAIL_HOST_CFLAGS := $(HOST_CFLAGS) $(KERNEL_INC) $(LIBC_INC)
SWITCH_TAIL_PROD_CFLAGS := $(SWITCH_TAIL_HOST_CFLAGS) \
                           -include $(TEST_MOCK)/switch_complete_test_runtime.h

$(TEST_BLD)/switch_complete_production.o: $(TESTS_DIR)/kernel/sched/kthread.c \
		$(TEST_MOCK)/switch_complete_test_runtime.h \
		$(TESTS_DIR)/kernel/include/sched/internal.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(SWITCH_TAIL_PROD_CFLAGS) -c $< -o $@

$(TEST_BLD)/switch_complete_tail_production.o: $(TESTS_DIR)/kernel/sched/kthread.c \
		$(TEST_MOCK)/switch_complete_test_runtime.h \
		$(TESTS_DIR)/kernel/include/sched/internal.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(SWITCH_TAIL_PROD_CFLAGS) -DSWITCH_COMPLETE_WITH_PROD_CORE -c $< -o $@

$(TEST_BLD)/switch_complete_core_production.o: $(TESTS_DIR)/kernel/sched/core.c \
		$(TEST_MOCK)/switch_complete_test_runtime.h \
		$(TESTS_DIR)/kernel/include/sched/internal.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(SWITCH_TAIL_PROD_CFLAGS) -DSWITCH_COMPLETE_WITH_PROD_CORE -Dschedule=prod_core_schedule -c $< -o $@

$(TEST_BLD)/switch_complete_boot_production.o: $(TESTS_DIR)/kernel/sched/boot.c \
		$(TEST_MOCK)/switch_complete_test_runtime.h \
		$(TESTS_DIR)/kernel/include/sched/boot.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(SWITCH_TAIL_PROD_CFLAGS) -DSWITCH_COMPLETE_WITH_PROD_CORE -c $< -o $@

$(TEST_BLD)/test_switch_complete.o: $(TEST_CASES)/test_switch_complete.c \
		$(TEST_MOCK)/switch_complete_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(FRAMEWORK_INC) $(SWITCH_TAIL_HOST_CFLAGS) -DSWITCH_COMPLETE_WITH_PROD_CORE -c $< -o $@

# Phase 2: the production kthread.o now also carries the constructor,
# which references the boot window — boot.o rides along (its window
# simply stays closed through the tail cases).
$(TEST_BLD)/test_switch_complete.elf: $(TEST_BLD)/test_switch_complete.o \
		$(TEST_BLD)/switch_complete_tail_production.o \
		$(TEST_BLD)/switch_complete_core_production.o \
		$(TEST_BLD)/switch_complete_boot_production.o \
		$(TEST_BLD)/sched_resource_production.o \
		$(TEST_BLD)/cpumask_production.o
	$(HOST_CC) -o $@ $^

.PHONY: test-switch-complete
test-switch-complete: $(TEST_BLD)/test_switch_complete.elf
	$<

# aarch64 EL1 scheduler plan Phase 2, Task 1: the arch-neutral kthread
# constructor + boot creation window.  Reuses the SAME production object
# as test_switch_complete (the REAL kernel/sched/kthread.c host-compiled
# against mock/switch_complete_test_runtime.h — now also carrying
# kthread_alloc_and_publish) and adds the REAL kernel/sched/boot.c (the
# window state machine) as a second production object.  The extended mock
# provides the fail-index slab, the mock percpu and the spy surface; the
# test drives the production constructor and the production window latch,
# never a copy of either.
$(TEST_BLD)/sched_boot_production.o: $(TESTS_DIR)/kernel/sched/boot.c \
		$(TEST_MOCK)/switch_complete_test_runtime.h \
		$(TESTS_DIR)/kernel/include/sched/boot.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(SWITCH_TAIL_PROD_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_kthread_ctor.o: $(TEST_CASES)/test_kthread_ctor.c \
		$(TEST_MOCK)/switch_complete_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(FRAMEWORK_INC) $(SWITCH_TAIL_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_kthread_ctor.elf: $(TEST_BLD)/test_kthread_ctor.o \
		$(TEST_BLD)/switch_complete_production.o \
		$(TEST_BLD)/sched_boot_production.o \
		$(TEST_BLD)/sched_resource_production.o \
		$(TEST_BLD)/cpumask_production.o
	$(HOST_CC) -o $@ $^

.PHONY: test-kthread-ctor
test-kthread-ctor: $(TEST_BLD)/test_kthread_ctor.elf
	$<

# ── P1 Task 1: AP cooperative scheduling contracts ──────────────
# The common binary links the REAL core.c + balance.c with controllable
# arch-hook spies; two backend binaries link the REAL per-arch
# sched_notify.c objects (plain freestanding C, host-compilable).


SCHED_NOTIFY_CFLAGS := $(HOST_CFLAGS) $(KERNEL_INC) $(LIBC_INC) -I$(TEST_INC)
SCHED_NOTIFY_PROD_CFLAGS := $(SCHED_NOTIFY_CFLAGS) \
    -include $(TEST_MOCK)/sched_notify_test_runtime.h

$(TEST_BLD)/sched_notify_core_production.o: $(TESTS_DIR)/kernel/sched/core.c \
		$(TEST_MOCK)/sched_notify_test_runtime.h \
		$(TESTS_DIR)/kernel/include/sched/internal.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(SCHED_NOTIFY_PROD_CFLAGS) -c $< -o $@

$(TEST_BLD)/sched_notify_balance_production.o: $(TESTS_DIR)/kernel/sched/balance.c \
		$(TEST_MOCK)/sched_notify_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(SCHED_NOTIFY_PROD_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_sched_notify.o: $(TEST_CASES)/test_sched_notify.c \
		$(TEST_MOCK)/sched_notify_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(FRAMEWORK_INC) $(SCHED_NOTIFY_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_sched_notify.elf: $(TEST_BLD)/test_sched_notify.o \
		$(TEST_BLD)/sched_notify_core_production.o \
		$(TEST_BLD)/sched_notify_balance_production.o \
		$(TEST_BLD)/cpumask_production.o
	$(HOST_CC) -o $@ $^

$(TEST_BLD)/sched_notify_x86_backend_production.o: \
		$(TESTS_DIR)/kernel/arch/x86_64/cpu/sched_notify.c \
		$(TEST_MOCK)/sched_notify_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(SCHED_NOTIFY_PROD_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_sched_notify_x86_backend.o: \
		$(TEST_CASES)/test_sched_notify_x86_backend.c \
		$(TEST_MOCK)/sched_notify_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(FRAMEWORK_INC) $(SCHED_NOTIFY_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_sched_notify_x86_backend.elf: \
		$(TEST_BLD)/test_sched_notify_x86_backend.o \
		$(TEST_BLD)/sched_notify_x86_backend_production.o \
		$(TEST_BLD)/cpumask_production.o
	$(HOST_CC) -o $@ $^

$(TEST_BLD)/sched_notify_aarch64_backend_production.o: \
		$(TESTS_DIR)/kernel/arch/aarch64/cpu/sched_notify.c \
		$(TEST_MOCK)/sched_notify_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(SCHED_NOTIFY_PROD_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_sched_notify_aarch64_backend.o: \
		$(TEST_CASES)/test_sched_notify_aarch64_backend.c \
		$(TEST_MOCK)/sched_notify_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(FRAMEWORK_INC) $(SCHED_NOTIFY_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_sched_notify_aarch64_backend.elf: \
		$(TEST_BLD)/test_sched_notify_aarch64_backend.o \
		$(TEST_BLD)/sched_notify_aarch64_backend_production.o \
		$(TEST_BLD)/cpumask_production.o
	$(HOST_CC) -o $@ $^

.PHONY: test-sched-notify
test-sched-notify: $(TEST_BLD)/test_sched_notify.elf \
                   $(TEST_BLD)/test_sched_notify_x86_backend.elf \
                   $(TEST_BLD)/test_sched_notify_aarch64_backend.elf
	$(TEST_BLD)/test_sched_notify.elf
	$(TEST_BLD)/test_sched_notify_x86_backend.elf
	$(TEST_BLD)/test_sched_notify_aarch64_backend.elf

# ── P1 Task 2: concurrency-safe scheduler observer ──────────────
# Compiles the REAL kernel/selftest/aarch64_sched_observer.c against a
# pthread-backed spin surface and drives it from real host threads.


# No LIBC_INC: the OS01 libc ships a pthread.h stub that would shadow
# the host glibc header (same reason test_sync_primitives omits it).
OBSERVER_CFLAGS := $(HOST_CFLAGS) $(KERNEL_INC) -I$(TEST_INC) \
    -DOS01_SELFTEST=1
OBSERVER_PROD_CFLAGS := $(OBSERVER_CFLAGS) -pthread \
    -DOS01_HOST_SCHED_OBSERVER=1 \
    -include $(TEST_MOCK)/aarch64_sched_observer_runtime.h

$(TEST_BLD)/sched_observer_production.o: \
		$(TESTS_DIR)/kernel/selftest/aarch64_sched_observer.c \
		$(TESTS_DIR)/kernel/include/selftest/aarch64_sched_observer.h \
		$(TEST_MOCK)/aarch64_sched_observer_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(OBSERVER_PROD_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_aarch64_sched_observer.o: \
		$(TEST_CASES)/test_aarch64_sched_observer.c \
		$(TEST_MOCK)/aarch64_sched_observer_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(FRAMEWORK_INC) $(OBSERVER_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_aarch64_sched_observer.elf: \
		$(TEST_BLD)/test_aarch64_sched_observer.o \
		$(TEST_BLD)/sched_observer_production.o
	$(HOST_CC) -pthread -o $@ $^

.PHONY: test-aarch64-sched-observer
test-aarch64-sched-observer: $(TEST_BLD)/test_aarch64_sched_observer.elf
	$<

# ── P2 Task 2: blocker protocol + wake producers ────────────────
# Compiles the REAL core.c against the blocker mock; every case drives
# the production blocker_wait / blocker_wake / task_wake /
# task_finish_switch — never a reimplementation.


BLOCKER_CFLAGS := $(HOST_CFLAGS) $(KERNEL_INC) $(LIBC_INC) -I$(TEST_INC)
BLOCKER_PROD_CFLAGS := $(BLOCKER_CFLAGS) \
    -include $(TEST_MOCK)/blocker_runtime.h

$(TEST_BLD)/blocker_core_production.o: $(TESTS_DIR)/kernel/sched/core.c \
		$(TEST_MOCK)/blocker_runtime.h \
		$(TESTS_DIR)/kernel/include/sched/internal.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BLOCKER_PROD_CFLAGS) -ffunction-sections -c $< -o $@

$(TEST_BLD)/test_blocker_remote_wake.o: $(TEST_CASES)/test_blocker_remote_wake.c \
		$(TEST_MOCK)/blocker_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(FRAMEWORK_INC) $(BLOCKER_CFLAGS) -c $< -o $@

# --wrap=schedule: the spy counts calls while the production core.o
# keeps calling (the cases that need the REAL schedule() call
# __real_schedule through the wrapper).
$(TEST_BLD)/blocker_balance_production.o: $(TESTS_DIR)/kernel/sched/balance.c \
		$(TEST_MOCK)/blocker_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BLOCKER_PROD_CFLAGS) -c $< -o $@

$(TEST_BLD)/blocker_signal_production.o: $(TESTS_DIR)/kernel/sched/signal.c \
		$(TEST_MOCK)/blocker_runtime.h \
		$(TESTS_DIR)/kernel/include/sched/signal.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BLOCKER_PROD_CFLAGS) -ffunction-sections -fdata-sections -c $< -o $@

$(TEST_BLD)/test_blocker_remote_wake.elf: $(TEST_BLD)/test_blocker_remote_wake.o \
		$(TEST_BLD)/blocker_core_production.o \
		$(TEST_BLD)/blocker_balance_production.o \
		$(TEST_BLD)/blocker_signal_production.o \
		$(TEST_BLD)/cpumask_production.o
	$(HOST_CC) -Wl,--wrap=schedule -Wl,--gc-sections -o $@ $^

$(TEST_BLD)/test_signal_wait_rules.o: $(TEST_CASES)/test_signal_wait_rules.c \
		$(TEST_MOCK)/blocker_runtime.h \
		$(TESTS_DIR)/kernel/include/sched/signal.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(FRAMEWORK_INC) $(BLOCKER_CFLAGS) -ffunction-sections -fdata-sections -c $< -o $@

$(TEST_BLD)/test_signal_wait_rules.elf: $(TEST_BLD)/test_signal_wait_rules.o \
		$(TEST_BLD)/blocker_signal_production.o
	$(HOST_CC) -Wl,--gc-sections -o $@ $^

.PHONY: test-blocker-remote-wake
test-blocker-remote-wake: $(TEST_BLD)/test_blocker_remote_wake.elf
	$<

# ── aarch64 per-CPU tick accounting (Task 1 + Task 2) ───────────
# Compiles the REAL kernel/arch/aarch64/platform/time.c,
# kernel/arch/aarch64/cpu/sched_tick.c, kernel/sched/fair.c and
# kernel/sched/accounting.c against mock/aarch64_sched_tick_runtime.h,
# which replaces ONLY the machine / GIC / DTB / IRQ / CPU-identity
# boundaries.  The configuration validation, the publish/acquire
# protocol, the TVAL -> CTL -> ISB -> read-back arm order, the
# ENABLE-clearing failure path, the ready / started / admission gates
# and the exact busy/idle accounting increments are the PRODUCTION
# algorithm — the mock never re-implements them.


# No LIBC_INC: the fixture captures the log lines through the host's
# vsnprintf and the OS01 libc headers would shadow <stdio.h>.
SCHED_TICK_CFLAGS := $(HOST_CFLAGS) $(KERNEL_INC) -I$(TEST_INC)
SCHED_TICK_PROD_CFLAGS := $(SCHED_TICK_CFLAGS) \
    -include $(TEST_MOCK)/aarch64_sched_tick_runtime.h \
    -ffunction-sections -fdata-sections

# Private object names: the monitor plan already owns
# accounting_production.o — a shared name would clobber that object.
$(TEST_BLD)/aarch64_timer_production.o: \
		$(TESTS_DIR)/kernel/arch/aarch64/platform/time.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/timer.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/sched_tick.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/reg.h \
		$(TEST_MOCK)/aarch64_sched_tick_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(SCHED_TICK_PROD_CFLAGS) -c $< -o $@

$(TEST_BLD)/aarch64_sched_tick_production.o: \
		$(TESTS_DIR)/kernel/arch/aarch64/cpu/sched_tick.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/sched_tick.h \
		$(TEST_MOCK)/aarch64_sched_tick_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(SCHED_TICK_PROD_CFLAGS) -c $< -o $@

# The REAL update_curr(): fair.c's runqueue helpers are dropped by
# --gc-sections, but update_curr itself must never be stubbed.
$(TEST_BLD)/aarch64_fair_production.o: \
		$(TESTS_DIR)/kernel/sched/fair.c \
		$(TEST_MOCK)/aarch64_sched_tick_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(SCHED_TICK_PROD_CFLAGS) -c $< -o $@

# The REAL per-CPU usage counters.
$(TEST_BLD)/aarch64_accounting_production.o: \
		$(TESTS_DIR)/kernel/sched/accounting.c \
		$(TEST_MOCK)/aarch64_sched_tick_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(SCHED_TICK_PROD_CFLAGS) -c $< -o $@

# The real red-black tree: fair.c's enqueue/dequeue helpers reference
# it.  Compiled against the OS01 libc headers only — this object never
# includes <stdio.h>.
$(TEST_BLD)/aarch64_sched_tick_rbtree.o: \
		$(TESTS_DIR)/libc/rbtree/rbtree.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) -I$(TESTS_DIR)/libc/include -c $< -o $@

# The test TU does NOT use FRAMEWORK_INC: the mock owns the whole
# host surface (percpu_t, task_t, the lock recorder and the current
# accessor), and test_platform.h would collide with it.
$(TEST_BLD)/test_aarch64_sched_tick.o: \
		$(TEST_CASES)/test_aarch64_sched_tick.c \
		$(TEST_MOCK)/aarch64_sched_tick_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(SCHED_TICK_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_aarch64_sched_tick.elf: \
		$(TEST_BLD)/test_aarch64_sched_tick.o \
		$(TEST_BLD)/aarch64_timer_production.o \
		$(TEST_BLD)/aarch64_sched_tick_production.o \
		$(TEST_BLD)/aarch64_fair_production.o \
		$(TEST_BLD)/aarch64_accounting_production.o \
		$(TEST_BLD)/aarch64_sched_tick_rbtree.o \
		$(TEST_BLD)/cpumask_production.o
	$(HOST_CC) -Wl,--gc-sections -o $@ $^

.PHONY: test-aarch64-sched-tick-host
test-aarch64-sched-tick-host: $(TEST_BLD)/test_aarch64_sched_tick.elf
	$<

# ── aarch64 schedule-charge regression (Task 2, step 2) ─────────
# The REAL kernel/sched/core.c + fair.c + balance.c, host-compiled
# through the blocker mock in its BLOCKER_RUNTIME_REAL_FAIR mode:
# update_curr() is the REAL implementation, so the assertion is about
# the real vruntime value and never about a call counter.
#
# The same sources are compiled TWICE:
#   - the aarch64 view (-D__aarch64__): core.c takes the aarch64
#     branch, so schedule() does NOT charge the vruntime;
#   - the x86_64 view: schedule() still charges it.
# The host system ABI macros are preserved (-U__x86_64__ would break
# the host libc) and the machine headers are masked by the preinclude.


CHARGE_HOST_CFLAGS := $(HOST_CFLAGS) $(KERNEL_INC) $(LIBC_INC) -I$(TEST_INC)
CHARGE_AARCH64_CFLAGS := $(CHARGE_HOST_CFLAGS) -D__aarch64__ \
    -DBLOCKER_RUNTIME_REAL_FAIR=1 \
    -include $(TEST_MOCK)/blocker_runtime.h
CHARGE_X86_CFLAGS := $(CHARGE_HOST_CFLAGS) \
    -DBLOCKER_RUNTIME_REAL_FAIR=1 \
    -include $(TEST_MOCK)/blocker_runtime.h

$(TEST_BLD)/aarch64_charge_rbtree.o: $(TESTS_DIR)/libc/rbtree/rbtree.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) -I$(TESTS_DIR)/libc/include -c $< -o $@

$(TEST_BLD)/aarch64_charge_aarch64_core.o: \
		$(TESTS_DIR)/kernel/sched/core.c \
		$(TEST_MOCK)/blocker_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(CHARGE_AARCH64_CFLAGS) -c $< -o $@

$(TEST_BLD)/aarch64_charge_aarch64_fair.o: \
		$(TESTS_DIR)/kernel/sched/fair.c \
		$(TEST_MOCK)/blocker_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(CHARGE_AARCH64_CFLAGS) -c $< -o $@

$(TEST_BLD)/aarch64_charge_aarch64_balance.o: \
		$(TESTS_DIR)/kernel/sched/balance.c \
		$(TEST_MOCK)/blocker_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(CHARGE_AARCH64_CFLAGS) -c $< -o $@

$(TEST_BLD)/aarch64_charge_aarch64_test.o: \
		$(TEST_CASES)/test_aarch64_sched_charge.c \
		$(TEST_MOCK)/blocker_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(FRAMEWORK_INC) $(CHARGE_HOST_CFLAGS) -DBLOCKER_RUNTIME_REAL_FAIR=1 -DEXPECT_SCHED_CHARGE=0 -c $< -o $@

$(TEST_BLD)/test_aarch64_sched_charge_aarch64.elf: \
		$(TEST_BLD)/aarch64_charge_aarch64_test.o \
		$(TEST_BLD)/aarch64_charge_aarch64_core.o \
		$(TEST_BLD)/aarch64_charge_aarch64_fair.o \
		$(TEST_BLD)/aarch64_charge_aarch64_balance.o \
		$(TEST_BLD)/aarch64_charge_rbtree.o \
		$(TEST_BLD)/blocker_signal_production.o \
		$(TEST_BLD)/cpumask_production.o
	$(HOST_CC) -Wl,--gc-sections -o $@ $^

$(TEST_BLD)/aarch64_charge_x86_core.o: \
		$(TESTS_DIR)/kernel/sched/core.c \
		$(TEST_MOCK)/blocker_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(CHARGE_X86_CFLAGS) -c $< -o $@

$(TEST_BLD)/aarch64_charge_x86_fair.o: \
		$(TESTS_DIR)/kernel/sched/fair.c \
		$(TEST_MOCK)/blocker_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(CHARGE_X86_CFLAGS) -c $< -o $@

$(TEST_BLD)/aarch64_charge_x86_balance.o: \
		$(TESTS_DIR)/kernel/sched/balance.c \
		$(TEST_MOCK)/blocker_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(CHARGE_X86_CFLAGS) -c $< -o $@

$(TEST_BLD)/aarch64_charge_x86_test.o: \
		$(TEST_CASES)/test_aarch64_sched_charge.c \
		$(TEST_MOCK)/blocker_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(FRAMEWORK_INC) $(CHARGE_HOST_CFLAGS) -DBLOCKER_RUNTIME_REAL_FAIR=1 -DEXPECT_SCHED_CHARGE=1 -c $< -o $@

$(TEST_BLD)/test_aarch64_sched_charge_x86.elf: \
		$(TEST_BLD)/aarch64_charge_x86_test.o \
		$(TEST_BLD)/aarch64_charge_x86_core.o \
		$(TEST_BLD)/aarch64_charge_x86_fair.o \
		$(TEST_BLD)/aarch64_charge_x86_balance.o \
		$(TEST_BLD)/aarch64_charge_rbtree.o \
		$(TEST_BLD)/blocker_signal_production.o \
		$(TEST_BLD)/cpumask_production.o
	$(HOST_CC) -Wl,--gc-sections -o $@ $^

.PHONY: test-aarch64-sched-charge-host
test-aarch64-sched-charge-host: \
		$(TEST_BLD)/test_aarch64_sched_charge_aarch64.elf \
		$(TEST_BLD)/test_aarch64_sched_charge_x86.elf
	$(TEST_BLD)/test_aarch64_sched_charge_aarch64.elf
	$(TEST_BLD)/test_aarch64_sched_charge_x86.elf

# ── BOOT-3 failure policy host tests ─────────────────────────────


BOOT3_HOST_CFLAGS := -I$(TEST_MOCK)/boot_failure -I$(TEST_MOCK)/include $(HOST_CFLAGS) $(KERNEL_INC) $(LIBC_INC) -I$(TEST_INC)

$(TEST_BLD)/boot3_subsys_production.o: $(TESTS_DIR)/kernel/subsys/subsys.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT3_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/boot3_test_subsys.o: $(TEST_CASES)/test_boot_failure_subsys.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT3_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_boot_failure_subsys.elf: \
		$(TEST_BLD)/boot3_test_subsys.o \
		$(TEST_BLD)/boot3_subsys_production.o \
		$(TEST_BLD)/cpumask_production.o \
		$(TEST_BLD)/cpumask_alloc_stub.o
	$(HOST_CC) -o $@ $^

.PHONY: test_boot_failure_subsys
test_boot_failure_subsys: $(TEST_BLD)/test_boot_failure_subsys.elf
	$<

$(TEST_BLD)/boot3_log_failure_production.o: $(TESTS_DIR)/kernel/core/boot_failure.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT3_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/boot3_log_core.o: $(TESTS_DIR)/kernel/log/log.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT3_HOST_CFLAGS) -D__SPINLOCK_H__ \
		-include $(TEST_MOCK)/test_platform.h -DLOG_TARGET_SERIAL=1 -c $< -o $@

$(TEST_BLD)/boot3_test_log.o: $(TEST_CASES)/test_boot_failure_log.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT3_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_boot_failure_log.elf: \
		$(TEST_BLD)/boot3_test_log.o \
		$(TEST_BLD)/boot3_log_failure_production.o \
		$(TEST_BLD)/boot3_log_core.o
	$(HOST_CC) -o $@ $^

.PHONY: test_boot_failure_log
test_boot_failure_log: $(TEST_BLD)/test_boot_failure_log.elf
	$<



$(TEST_BLD)/boot3_stdio_production.o: $(TESTS_DIR)/kernel/sched/boot_stdio.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT3_HOST_CFLAGS) -ffunction-sections -fdata-sections -c $< -o $@

$(TEST_BLD)/boot3_file_production.o: $(TESTS_DIR)/kernel/fs/file.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT3_HOST_CFLAGS) -ffunction-sections -fdata-sections -c $< -o $@

$(TEST_BLD)/boot3_test_stdio.o: $(TEST_CASES)/test_boot_stdio.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT3_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_boot_stdio.elf: \
		$(TEST_BLD)/boot3_test_stdio.o \
		$(TEST_BLD)/boot3_stdio_production.o \
		$(TEST_BLD)/boot3_file_production.o \
		$(VFS_APPEND_LINK_STUB_OBJ)
	$(HOST_CC) -Wl,--gc-sections -Wl,--wrap=calloc -o $@ $^

.PHONY: test_boot_stdio
test_boot_stdio: $(TEST_BLD)/test_boot_stdio.elf
	$<

$(TEST_BLD)/boot3_exec_production.o: $(TESTS_DIR)/kernel/arch/x86_64/sched/exec.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT3_HOST_CFLAGS) -ffunction-sections -fdata-sections -c $< -o $@

$(TEST_BLD)/boot3_user_stack_build_production.o: $(TESTS_DIR)/kernel/memory/user_stack_build.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT3_HOST_CFLAGS) -ffunction-sections -fdata-sections -c $< -o $@

$(TEST_BLD)/boot3_aslr_production.o: $(TESTS_DIR)/kernel/arch/x86_64/memory/aslr.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT3_HOST_CFLAGS) -ffunction-sections -fdata-sections -c $< -o $@

$(TEST_BLD)/boot3_common_aslr_production.o: $(TESTS_DIR)/kernel/memory/aslr.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT3_HOST_CFLAGS) -ffunction-sections -fdata-sections -c $< -o $@

$(TEST_BLD)/boot3_test_spawn_failure.o: $(TEST_CASES)/test_boot_spawn_failure.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT3_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_boot_spawn_failure.elf: \
		$(TEST_BLD)/boot3_test_spawn_failure.o \
		$(TEST_BLD)/boot3_exec_production.o \
		$(TEST_BLD)/boot3_user_stack_build_production.o \
		$(TEST_BLD)/boot3_aslr_production.o \
		$(TEST_BLD)/boot3_common_aslr_production.o \
		$(TEST_BLD)/cpumask_production.o
	$(HOST_CC) -Wl,--gc-sections -o $@ $^

.PHONY: test_boot_spawn_failure
test_boot_spawn_failure: $(TEST_BLD)/test_boot_spawn_failure.elf
	$<

$(TEST_BLD)/boot3_sched_boot_production.o: $(TESTS_DIR)/kernel/arch/x86_64/cpu/sched_boot.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT3_HOST_CFLAGS) -ffunction-sections -fdata-sections -c $< -o $@

$(TEST_BLD)/boot3_test_task_init.o: $(TEST_CASES)/test_boot_task_init.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT3_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_boot_task_init.elf: \
		$(TEST_BLD)/boot3_test_task_init.o \
		$(TEST_BLD)/boot5_userspace_production.o
	$(HOST_CC) -Wl,--gc-sections -o $@ $^

# ── BOOT-5 Task 2: initial spawn placement & publication ─────────


$(TEST_BLD)/boot5_balance_production.o: $(TESTS_DIR)/kernel/sched/balance.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT3_HOST_CFLAGS) -ffunction-sections -fdata-sections -c $< -o $@

$(TEST_BLD)/boot5_boot_production.o: $(TESTS_DIR)/kernel/sched/boot.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT3_HOST_CFLAGS) -ffunction-sections -fdata-sections -c $< -o $@

$(TEST_BLD)/boot5_userspace_production.o: $(TESTS_DIR)/kernel/init/userspace.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT3_HOST_CFLAGS) -DOS01_SELFTEST=1 -ffunction-sections -fdata-sections -c $< -o $@

$(TEST_BLD)/boot5_services_production.o: $(TESTS_DIR)/kernel/init/services.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT3_HOST_CFLAGS) -ffunction-sections -fdata-sections -c $< -o $@

$(TEST_BLD)/boot5_late_production.o: $(TESTS_DIR)/kernel/selftest/boot_late.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT3_HOST_CFLAGS) -DOS01_SELFTEST=1 -ffunction-sections -fdata-sections -c $< -o $@

$(TEST_BLD)/boot5_mechanisms_sched_boot.o: $(TESTS_DIR)/kernel/arch/x86_64/cpu/sched_boot.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT3_HOST_CFLAGS) -ffunction-sections -fdata-sections -c $< -o $@

$(TEST_BLD)/boot5_mechanisms_task_arch.o: $(TESTS_DIR)/kernel/arch/x86_64/cpu/task_arch.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT3_HOST_CFLAGS) -ffunction-sections -fdata-sections -c $< -o $@

$(TEST_BLD)/test_boot_services_spawn.o: $(TEST_CASES)/test_boot_services_spawn.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT3_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_boot_services_spawn.elf: \
		$(TEST_BLD)/test_boot_services_spawn.o \
		$(TEST_BLD)/boot3_exec_production.o \
		$(TEST_BLD)/boot3_user_stack_build_production.o \
		$(TEST_BLD)/boot3_aslr_production.o \
		$(TEST_BLD)/boot3_common_aslr_production.o \
		$(TEST_BLD)/cpumask_production.o \
		$(TEST_BLD)/boot5_balance_production.o \
		$(TEST_BLD)/boot5_boot_production.o \
		$(TEST_BLD)/cpumask_production.o
	$(HOST_CC) -Wl,--gc-sections -Wl,--wrap=sched_notify_remote -Wl,--wrap=malloc -Wl,--wrap=calloc -o $@ $^

# x86_64 ASLR spawn/exec integration tests (isolated non-privileged mmu.h mock)
ASLR_EXEC_HOST_CFLAGS := -I$(TEST_MOCK)/aslr_exec -DOS01_HOST_SPINLOCK_T_PROVIDED $(BOOT3_HOST_CFLAGS)

$(TEST_BLD)/aslr_exec_exec_production.o: $(TESTS_DIR)/kernel/arch/x86_64/sched/exec.c \
		$(TEST_MOCK)/aslr_exec/arch/x86_64/mmu.h \
		$(TEST_MOCK)/aslr_exec/arch/irq.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(ASLR_EXEC_HOST_CFLAGS) -ffunction-sections -fdata-sections -c $< -o $@

$(TEST_BLD)/aslr_exec_user_stack_build_production.o: $(TESTS_DIR)/kernel/memory/user_stack_build.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(ASLR_EXEC_HOST_CFLAGS) -ffunction-sections -fdata-sections -c $< -o $@

$(TEST_BLD)/aslr_exec_aslr_production.o: $(TESTS_DIR)/kernel/arch/x86_64/memory/aslr.c \
		$(TESTS_DIR)/kernel/include/arch/x86_64/aslr.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/user_layout.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(ASLR_EXEC_HOST_CFLAGS) -ffunction-sections -fdata-sections -c $< -o $@

$(TEST_BLD)/aslr_exec_common_aslr_production.o: $(TESTS_DIR)/kernel/memory/aslr.c \
		$(TESTS_DIR)/kernel/include/memory/aslr.h \
		$(TESTS_DIR)/kernel/include/arch/user_layout.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(ASLR_EXEC_HOST_CFLAGS) -ffunction-sections -fdata-sections -c $< -o $@

$(TEST_BLD)/aslr_exec_mm_production.o: $(TESTS_DIR)/kernel/memory/mm.c \
		$(TESTS_DIR)/kernel/include/memory/mm.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(ASLR_EXEC_HOST_CFLAGS) -ffunction-sections -fdata-sections -c $< -o $@

$(TEST_BLD)/aslr_exec_sched_exec_production.o: $(TESTS_DIR)/kernel/sched/exec.c \
		$(TESTS_DIR)/kernel/include/sched/process.h \
		$(TESTS_DIR)/kernel/include/arch/process.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(ASLR_EXEC_HOST_CFLAGS) -ffunction-sections -fdata-sections -c $< -o $@

$(TEST_BLD)/aslr_exec_task_mm_production.o: $(TESTS_DIR)/kernel/sched/task_mm.c \
		$(TESTS_DIR)/kernel/include/sched/task.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(ASLR_EXEC_HOST_CFLAGS) -ffunction-sections -fdata-sections -c $< -o $@

$(TEST_BLD)/aslr_exec_identity_production.o: $(TESTS_DIR)/kernel/sched/identity.c \
		$(TESTS_DIR)/kernel/include/sched/task.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(ASLR_EXEC_HOST_CFLAGS) -ffunction-sections -fdata-sections -c $< -o $@

$(TEST_BLD)/aslr_exec_exit_production.o: $(TESTS_DIR)/kernel/arch/x86_64/sched/exit.c \
		$(TESTS_DIR)/kernel/include/arch/x86_64/vma.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(ASLR_EXEC_HOST_CFLAGS) -ffunction-sections -fdata-sections -c $< -o $@

$(TEST_BLD)/aslr_exec_common_exit_production.o: $(TESTS_DIR)/kernel/sched/exit.c \
		$(TESTS_DIR)/kernel/include/sched/task.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(ASLR_EXEC_HOST_CFLAGS) -ffunction-sections -fdata-sections -c $< -o $@

$(TEST_BLD)/aslr_exec_brk_production.o: $(TESTS_DIR)/kernel/arch/x86_64/memory/brk.c \
		$(TESTS_DIR)/kernel/include/arch/x86_64/vma.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(ASLR_EXEC_HOST_CFLAGS) -ffunction-sections -fdata-sections -c $< -o $@

$(TEST_BLD)/aslr_exec_vm_area_production.o: $(TESTS_DIR)/kernel/memory/vm_area.c \
		$(TESTS_DIR)/kernel/include/memory/vm_area.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(ASLR_EXEC_HOST_CFLAGS) -ffunction-sections -fdata-sections -c $< -o $@

# The REAL user-stack installer/writer and the REAL shared bounded
# writer: the exec entry points must build the frame through them.
$(TEST_BLD)/aslr_exec_user_stack_production.o: \
		$(TESTS_DIR)/kernel/arch/x86_64/memory/user_stack.c \
		$(TESTS_DIR)/kernel/include/arch/x86_64/user_stack.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(ASLR_EXEC_HOST_CFLAGS) -ffunction-sections -fdata-sections -c $< -o $@

$(TEST_BLD)/aslr_exec_shared_user_stack_production.o: \
		$(TESTS_DIR)/kernel/memory/user_stack.c \
		$(TESTS_DIR)/kernel/include/memory/user_stack.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(ASLR_EXEC_HOST_CFLAGS) -ffunction-sections -fdata-sections -c $< -o $@

$(TEST_BLD)/test_x86_aslr_exec.o: $(TEST_CASES)/test_x86_aslr_exec.c \
		$(TEST_MOCK)/aslr_exec/arch/x86_64/mmu.h \
		$(TEST_MOCK)/aslr_exec/arch/irq.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(ASLR_EXEC_HOST_CFLAGS) -I$(TEST_INC) -c $< -o $@

$(TEST_BLD)/test_x86_aslr_exec.elf: \
		$(TEST_BLD)/test_x86_aslr_exec.o \
		$(TEST_BLD)/aslr_exec_exec_production.o \
		$(TEST_BLD)/aslr_exec_user_stack_build_production.o \
		$(TEST_BLD)/aslr_exec_aslr_production.o \
		$(TEST_BLD)/aslr_exec_common_aslr_production.o \
		$(TEST_BLD)/cpumask_production.o \
		$(TEST_BLD)/aslr_exec_mm_production.o \
		$(TEST_BLD)/aslr_exec_sched_exec_production.o \
		$(TEST_BLD)/aslr_exec_task_mm_production.o \
		$(TEST_BLD)/aslr_exec_identity_production.o \
		$(TEST_BLD)/aslr_exec_exit_production.o \
		$(TEST_BLD)/aslr_exec_common_exit_production.o \
		$(TEST_BLD)/aslr_exec_brk_production.o \
		$(TEST_BLD)/aslr_exec_vm_area_production.o \
		$(TEST_BLD)/aslr_exec_user_stack_production.o \
		$(TEST_BLD)/aslr_exec_shared_user_stack_production.o
	$(HOST_CC) -Wl,--gc-sections -Wl,--wrap=malloc -Wl,--wrap=calloc -o $@ $^

$(TEST_BLD)/test_boot_services_sequence.o: $(TEST_CASES)/test_boot_services_sequence.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT3_HOST_CFLAGS) -DOS01_SELFTEST=1 -c $< -o $@

$(TEST_BLD)/test_boot_services_sequence.elf: \
		$(TEST_BLD)/test_boot_services_sequence.o \
		$(TEST_BLD)/boot5_userspace_production.o
	$(HOST_CC) -Wl,--gc-sections -o $@ $^

$(TEST_BLD)/test_boot_services_services.o: $(TEST_CASES)/test_boot_services_services.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT3_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_boot_services_services.elf: \
		$(TEST_BLD)/test_boot_services_services.o \
		$(TEST_BLD)/boot5_services_production.o
	$(HOST_CC) -Wl,--gc-sections -o $@ $^

$(TEST_BLD)/test_boot_services_late.o: $(TEST_CASES)/test_boot_services_late.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT3_HOST_CFLAGS) -DOS01_SELFTEST=1 -c $< -o $@

$(TEST_BLD)/test_boot_services_late.elf: \
		$(TEST_BLD)/test_boot_services_late.o \
		$(TEST_BLD)/boot5_late_production.o
	$(HOST_CC) -Wl,--gc-sections -o $@ $^

$(TEST_BLD)/test_boot_services_mechanisms.o: $(TEST_CASES)/test_boot_services_mechanisms.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT3_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_boot_services_mechanisms.elf: \
		$(TEST_BLD)/test_boot_services_mechanisms.o \
		$(TEST_BLD)/boot5_mechanisms_sched_boot.o \
		$(TEST_BLD)/boot5_mechanisms_task_arch.o
	$(HOST_CC) -Wl,--gc-sections -o $@ $^

.PHONY: test_boot_services_spawn test_boot_services_sequence test_boot_services_services test_boot_services_late test_boot_services_mechanisms
test_boot_services_spawn: $(TEST_BLD)/test_boot_services_spawn.elf
	$<
test_boot_services_sequence: $(TEST_BLD)/test_boot_services_sequence.elf
	$<
test_boot_services_services: $(TEST_BLD)/test_boot_services_services.elf
	$<
test_boot_services_late: $(TEST_BLD)/test_boot_services_late.elf
	$<
test_boot_services_mechanisms: $(TEST_BLD)/test_boot_services_mechanisms.elf
	$<

.PHONY: test_boot_task_init
test_boot_task_init: $(TEST_BLD)/test_boot_task_init.elf
	$<

# ── BOOT-4 stage contract host tests ─────────────────────────────


BOOT4_HOST_CFLAGS := -I$(TEST_MOCK)/boot_failure -I$(TEST_MOCK)/include $(HOST_CFLAGS) $(KERNEL_INC) $(LIBC_INC) -I$(TEST_INC)

$(TEST_BLD)/boot4_test_subsys.o: $(TEST_CASES)/test_boot_contract_subsys.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT4_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_boot_contract_subsys.elf: \
		$(TEST_BLD)/boot4_test_subsys.o \
		$(TEST_BLD)/boot3_subsys_production.o \
		$(TEST_BLD)/cpumask_production.o \
		$(TEST_BLD)/cpumask_alloc_stub.o
	$(HOST_CC) -o $@ $^

.PHONY: test_boot_contract_subsys
test_boot_contract_subsys: $(TEST_BLD)/test_boot_contract_subsys.elf
	$<

$(TEST_BLD)/boot4_test_cpu_prepare.o: $(TEST_CASES)/test_boot_contract_cpu_prepare.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT4_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_boot_contract_cpu_prepare.elf: \
		$(TEST_BLD)/boot4_test_cpu_prepare.o \
		$(TEST_BLD)/boot3_subsys_production.o \
		$(TEST_BLD)/cpumask_production.o \
		$(TEST_BLD)/cpumask_alloc_stub.o
	$(HOST_CC) -o $@ $^

.PHONY: test_boot_contract_cpu_prepare
test_boot_contract_cpu_prepare: $(TEST_BLD)/test_boot_contract_cpu_prepare.elf
	$<

$(TEST_BLD)/boot4_test_softirq.o: $(TEST_CASES)/test_boot_contract_softirq.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT2_REG_HOST_CFLAGS) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/boot4_softirq_production.o: $(TESTS_DIR)/kernel/intr/softirq.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT2_REG_HOST_CFLAGS) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/boot4_timer_production.o: $(TESTS_DIR)/kernel/time/timer.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT2_REG_HOST_CFLAGS) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/test_boot_contract_softirq.elf: \
		$(TEST_BLD)/boot4_test_softirq.o \
		$(TEST_BLD)/boot4_softirq_production.o \
		$(TEST_BLD)/boot4_timer_production.o \
		$(TEST_BLD)/boot2-context/runtime.o
	$(HOST_CC) -Wl,--gc-sections -o $@ $^

.PHONY: test_boot_contract_softirq
test_boot_contract_softirq: $(TEST_BLD)/test_boot_contract_softirq.elf
	$<

$(TEST_BLD)/boot4_test_sequence.o: $(TEST_CASES)/test_boot_contract_sequence.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT4_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_boot_contract_sequence.elf: $(TEST_BLD)/boot4_test_sequence.o
	$(HOST_CC) -o $@ $^

.PHONY: test_boot_contract_sequence
test_boot_contract_sequence: $(TEST_BLD)/test_boot_contract_sequence.elf
	$<

$(TEST_BLD)/boot4_test_checks.o: $(TEST_CASES)/test_boot_contract_checks.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT4_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/boot4_common_checks_production.o: $(TESTS_DIR)/kernel/core/boot_contract.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT4_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/boot4_x86_checks_production.o: $(TESTS_DIR)/kernel/arch/x86_64/platform/boot_contract.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT4_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_boot_contract_checks.elf: \
		$(TEST_BLD)/boot4_test_checks.o \
		$(TEST_BLD)/boot4_common_checks_production.o \
		$(TEST_BLD)/boot4_x86_checks_production.o
	$(HOST_CC) -o $@ $^

$(TEST_BLD)/boot4_test_checks_a64.o: $(TEST_CASES)/test_boot_contract_checks.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT4_HOST_CFLAGS) -U__x86_64__ -D__aarch64__ -c $< -o $@

$(TEST_BLD)/boot4_a64_checks_production.o: $(TESTS_DIR)/kernel/arch/aarch64/platform/boot_contract.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT4_HOST_CFLAGS) -U__x86_64__ -D__aarch64__ -c $< -o $@

$(TEST_BLD)/test_boot_contract_checks_a64.elf: \
		$(TEST_BLD)/boot4_test_checks_a64.o \
		$(TEST_BLD)/boot4_common_checks_production.o \
		$(TEST_BLD)/boot4_a64_checks_production.o
	$(HOST_CC) -o $@ $^

.PHONY: test_boot_contract_checks
test_boot_contract_checks: $(TEST_BLD)/test_boot_contract_checks.elf $(TEST_BLD)/test_boot_contract_checks_a64.elf
	$(TEST_BLD)/test_boot_contract_checks.elf
	$(TEST_BLD)/test_boot_contract_checks_a64.elf

# ── Unified SMP boot orchestrator (kernel/core/smp.c) ────────────
# Compiles the REAL public orchestrator + AP state machine against the
# preinclude mock smp_boot_unified_runtime.h; the machine boundary
# (arch hooks, arch_local_irq_enable, arch_mb, boot_failure_stop, the
# log sinks) is replaced by the test TU, the Fail-Closed policy and the
# 5-step AP lifecycle order are the production code.

$(TEST_BLD)/smp_boot_unified_production.o: $(TESTS_DIR)/kernel/core/smp.c \
		$(TEST_MOCK)/smp_boot_unified_runtime.h \
		$(TESTS_DIR)/kernel/include/arch/smp.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT4_HOST_CFLAGS) -include $(TEST_MOCK)/smp_boot_unified_runtime.h -c $< -o $@

# The test TU links the REAL percpu.h/spinlock.h layouts, so the
# force-included test_platform.h stubs are skipped via the same guard
# mechanism their comments document.
# OS01_KERNEL_SRC lets the case read the two arch SMP TUs and pin the
# position of their snapshot-fill statements (source-contract check).
LINK_CFLAGS_smp-boot-unified = $(BOOT4_HOST_CFLAGS) \
	-DOS01_HOST_PERCPU_T_PROVIDED -DOS01_HOST_SPINLOCK_T_PROVIDED \
	-DOS01_KERNEL_SRC=\"$(TESTS_DIR)\"
LINK_GROUP_smp-boot-unified := $(TEST_BLD)/smp_boot_unified_production.o \
	$(TEST_BLD)/cpumask_production.o

.PHONY: test_smp_boot_unified
test_smp_boot_unified: $(TEST_BLD)/test_smp_boot_unified.elf
	$<

# ── Shared waitpid + sys_native_waitpid (AArch64 M4.12) ────────────


$(TEST_BLD)/test_waitpid.o: $(TEST_CASES)/test_waitpid.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(KERNEL_INC) $(LIBC_INC) -I$(TEST_INC) -c $< -o $@

$(TEST_BLD)/wait_production.o: $(TESTS_DIR)/kernel/sched/wait.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(KERNEL_INC) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/sys_native_production.o: $(TESTS_DIR)/kernel/syscall/sys_native.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(KERNEL_INC) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/test_waitpid.elf: \
		$(TEST_BLD)/test_waitpid.o \
		$(TEST_BLD)/wait_production.o \
		$(TEST_BLD)/sys_native_production.o
	$(HOST_CC) -o $@ $^

.PHONY: test-waitpid
test-waitpid: $(TEST_BLD)/test_waitpid.elf
	$<

# ── aarch64 runtime task migration host suite ────────────────────
SCHED_A64_MIG_CFLAGS := $(HOST_CFLAGS) $(KERNEL_INC) $(LIBC_INC) -I$(TEST_INC) \
	-DSCHED_AARCH64_MIGRATION_HOST=1
SCHED_A64_MIG_PROD_CFLAGS := $(SCHED_A64_MIG_CFLAGS) \
	-include $(TEST_MOCK)/sched_notify_test_runtime.h

$(TEST_BLD)/sched_a64_mig_core.o: $(TESTS_DIR)/kernel/sched/core.c \
		$(TEST_MOCK)/sched_notify_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(SCHED_A64_MIG_PROD_CFLAGS) -c $< -o $@

$(TEST_BLD)/sched_a64_mig_balance.o: $(TESTS_DIR)/kernel/sched/balance.c \
		$(TEST_MOCK)/sched_notify_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(SCHED_A64_MIG_PROD_CFLAGS) -c $< -o $@

$(TEST_BLD)/sched_a64_mig_fair.o: $(TESTS_DIR)/kernel/sched/fair.c \
		$(TEST_MOCK)/sched_notify_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(SCHED_A64_MIG_PROD_CFLAGS) -c $< -o $@

$(TEST_BLD)/sched_a64_mig_rbtree.o: $(TESTS_DIR)/libc/rbtree/rbtree.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) -I$(TESTS_DIR)/libc/include -c $< -o $@

LINK_CFLAGS_sched-aarch64-migration = $(SCHED_A64_MIG_CFLAGS)
LINK_GROUP_sched-aarch64-migration := \
	$(TEST_BLD)/sched_a64_mig_core.o \
	$(TEST_BLD)/sched_a64_mig_balance.o \
	$(TEST_BLD)/sched_a64_mig_fair.o \
	$(TEST_BLD)/sched_a64_mig_rbtree.o \
	$(TEST_BLD)/cpumask_production.o

# ── itimer syscall dispatch & UAPI host suite (Task 1 / Task 5) ──
$(TEST_BLD)/itimer_dispatch_stubs.o: $(TEST_MOCK)/itimer_dispatch_stubs.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(KERNEL_INC) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/sys_time_production.o: $(TESTS_DIR)/kernel/syscall/sys_time.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(KERNEL_INC) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/itimer_dispatch_itimer.o: $(TESTS_DIR)/kernel/time/itimer.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(KERNEL_INC) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/itimer_dispatch_timer.o: $(TESTS_DIR)/kernel/time/timer.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(KERNEL_INC) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/syscall_dispatch_a64_prod_production.o: $(TESTS_DIR)/kernel/syscall/dispatch.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(KERNEL_INC) -DOS01_SYSCALL_A64_SUBSET=1 -DOS01_HAS_USERSPACE=1 -DOS01_HAS_VFS=1 -DOS01_HAS_NET=1 -c $< -o $@

$(TEST_BLD)/syscall_dispatch_a64_frozen_production.o: $(TESTS_DIR)/kernel/syscall/dispatch.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(KERNEL_INC) -DOS01_SYSCALL_A64_SUBSET=1 -DOS01_HAS_USERSPACE=0 -DOS01_HAS_VFS=1 -DOS01_HAS_NET=0 -c $< -o $@

LINK_CFLAGS_itimer-dispatch = $(HOST_CFLAGS) $(KERNEL_INC) $(LIBC_INC)
LINK_GROUP_itimer-dispatch := \
	$(TEST_BLD)/syscall_dispatch_production.o \
	$(TEST_BLD)/sys_time_production.o \
	$(TEST_BLD)/itimer_dispatch_itimer.o \
	$(TEST_BLD)/itimer_dispatch_timer.o \
	$(TEST_BLD)/compat_dispatch_production.o \
	$(TEST_BLD)/compat_table_x86_64_production.o \
	$(TEST_BLD)/compat_proc_production.o \
	$(TEST_BLD)/compat_fs_production.o \
	$(TEST_BLD)/itimer_dispatch_stubs.o

LINK_CFLAGS_itimer-dispatch-a64 = $(HOST_CFLAGS) $(KERNEL_INC) $(LIBC_INC) \
	-DOS01_SYSCALL_A64_SUBSET=1 -DOS01_HAS_USERSPACE=1 -DOS01_HAS_VFS=1 \
	-DOS01_HAS_NET=1
LINK_GROUP_itimer-dispatch-a64 := \
	$(TEST_BLD)/syscall_dispatch_a64_prod_production.o \
	$(TEST_BLD)/sys_time_production.o \
	$(TEST_BLD)/itimer_dispatch_itimer.o \
	$(TEST_BLD)/itimer_dispatch_timer.o \
	$(TEST_BLD)/itimer_dispatch_stubs.o

LINK_CFLAGS_itimer-dispatch-frozen = $(HOST_CFLAGS) $(KERNEL_INC) $(LIBC_INC) \
	-DOS01_SYSCALL_A64_SUBSET=1 -DOS01_HAS_USERSPACE=0 -DOS01_HAS_VFS=1 \
	-DOS01_HAS_NET=0
LINK_GROUP_itimer-dispatch-frozen := \
	$(TEST_BLD)/syscall_dispatch_a64_frozen_production.o \
	$(TEST_BLD)/sys_time_production.o \
	$(TEST_BLD)/itimer_dispatch_itimer.o \
	$(TEST_BLD)/itimer_dispatch_timer.o \
	$(TEST_BLD)/itimer_dispatch_stubs.o

# ── itimer REAL protocol & timer queue host suite (Task 4) ──────
ITIMER_PROTO_CFLAGS := $(HOST_CFLAGS) $(KERNEL_INC) $(LIBC_INC) -I$(TEST_MOCK) \
	-DOS01_HOST_PERCPU_T_PROVIDED -DOS01_HOST_SPINLOCK_T_PROVIDED \
	-include $(TEST_MOCK)/itimer_protocol_runtime.h

$(TEST_BLD)/itimer_protocol_timer.o: $(TESTS_DIR)/kernel/time/timer.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(ITIMER_PROTO_CFLAGS) -c $< -o $@

$(TEST_BLD)/itimer_protocol_tick.o: $(TESTS_DIR)/kernel/time/tick.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(ITIMER_PROTO_CFLAGS) -c $< -o $@

$(TEST_BLD)/itimer_protocol_itimer.o: $(TESTS_DIR)/kernel/time/itimer.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(ITIMER_PROTO_CFLAGS) -c $< -o $@

$(TEST_BLD)/itimer_protocol_sync.o: $(TEST_MOCK)/itimer_protocol_sync.c \
		$(TEST_MOCK)/itimer_protocol_sync.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) -pthread -c $< -o $@

LINK_CFLAGS_itimer-protocol = $(ITIMER_PROTO_CFLAGS)
LINK_GROUP_itimer-protocol := \
	$(TEST_BLD)/itimer_protocol_timer.o \
	$(TEST_BLD)/itimer_protocol_tick.o \
	$(TEST_BLD)/itimer_protocol_itimer.o \
	$(TEST_BLD)/itimer_protocol_sync.o
LINK_LDFLAGS_itimer-protocol = -lpthread

# Aggregated itimer math + protocol suite (@os01-test link: itimer-suite)
LINK_CFLAGS_itimer-suite = $(ITIMER_PROTO_CFLAGS)
LINK_GROUP_itimer-suite := $(LINK_GROUP_itimer-protocol)
LINK_LDFLAGS_itimer-suite = -lpthread

# ── Dynamic cpumask_t unit tests (remove-nr-cpus Task 1) ────────
CPUMASK_HOST_CFLAGS := $(HOST_CFLAGS) $(KERNEL_INC) $(LIBC_INC) -I$(TEST_INC) \
	-ffunction-sections -fdata-sections -include $(TEST_MOCK)/test_platform.h

$(TEST_BLD)/cpumask_production.o: $(TESTS_DIR)/kernel/lib/cpumask.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(CPUMASK_HOST_CFLAGS) -c $< -o $@

LINK_CFLAGS_cpumask = $(CPUMASK_HOST_CFLAGS)
LINK_GROUP_cpumask := $(TEST_BLD)/cpumask_production.o

# ── Dynamic sched/SMP cpumask tests (remove-nr-cpus Task 2) ─────
SCHED_CPUMASK_CFLAGS := $(SWITCH_TAIL_PROD_CFLAGS) -DTEST_NO_PICKER_STUB
$(TEST_BLD)/sched_cpumask_kthread.o: $(TESTS_DIR)/kernel/sched/kthread.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(SCHED_CPUMASK_CFLAGS) -c $< -o $@

$(TEST_BLD)/sched_cpumask_boot.o: $(TESTS_DIR)/kernel/sched/boot.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(SCHED_CPUMASK_CFLAGS) -c $< -o $@

$(TEST_BLD)/sched_cpumask_balance.o: $(TESTS_DIR)/kernel/sched/balance.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(SCHED_CPUMASK_CFLAGS) -c $< -o $@

LINK_CFLAGS_sched-cpumask = $(SWITCH_TAIL_HOST_CFLAGS) -DTEST_NO_PICKER_STUB \
	-DOS01_HOST_PERCPU_T_PROVIDED
LINK_GROUP_sched-cpumask := \
	$(TEST_BLD)/sched_cpumask_kthread.o \
	$(TEST_BLD)/sched_cpumask_boot.o \
	$(TEST_BLD)/sched_cpumask_balance.o \
	$(TEST_BLD)/sched_resource_production.o \
	$(TEST_BLD)/cpumask_production.o

# ── vmm_gate early-slot migration + 65-CPU consumers (remove-nr-cpus
# P3 Task 7).  The case links the REAL vmm_gate.c (memory.mk's
# vmm_gate_production.o, compiled against mock/vmm_gate_test_runtime.h)
# and the REAL cpumask.c; the case file owns the 66-slot percpu fixture.
VMM_GATE_MIG_CFLAGS := $(HOST_CFLAGS) $(KERNEL_INC) $(LIBC_INC) -I$(TEST_INC) \
	-DOS01_KERNEL_SRC=\"$(TESTS_DIR)\"
LINK_CFLAGS_vmm-gate-migration = $(VMM_GATE_MIG_CFLAGS)
LINK_GROUP_vmm-gate-migration := \
	$(TEST_BLD)/vmm_gate_production.o \
	$(TEST_BLD)/cpumask_production.o

# ── Dynamic percpu_data + early BSP slot (remove-nr-cpus Task 6) ──
PERCPU_DYN_CFLAGS := $(HOST_CFLAGS) -Wno-unused-function \
	-DOS01_HOST_PERCPU_T_PROVIDED -DOS01_HOST_SPINLOCK_T_PROVIDED \
	-I$(TEST_MOCK)/boot_irq_time -I$(TEST_INC) $(KERNEL_INC) $(LIBC_INC)

$(TEST_BLD)/percpu_dyn_percpu.o: $(TESTS_DIR)/kernel/percpu/percpu.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(PERCPU_DYN_CFLAGS) -c $< -o $@

$(TEST_BLD)/percpu_dyn_rbtree.o: $(TESTS_DIR)/libc/rbtree/rbtree.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(PERCPU_DYN_CFLAGS) -c $< -o $@

$(TEST_BLD)/percpu_dyn_unwind.o: $(TESTS_DIR)/kernel/arch/x86_64/intr/unwind.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(PERCPU_DYN_CFLAGS) -c $< -o $@

LINK_CFLAGS_percpu-dynamic = $(PERCPU_DYN_CFLAGS)
LINK_GROUP_percpu-dynamic := \
	$(TEST_BLD)/percpu_dyn_percpu.o \
	$(TEST_BLD)/percpu_dyn_rbtree.o \
	$(TEST_BLD)/percpu_dyn_unwind.o

# ── Common sched_fork() orchestration unit tests (lifecycle-1 Task 2) ──
SCHED_FORK_HOST_CFLAGS := $(HOST_CFLAGS) $(KERNEL_INC) $(LIBC_INC) -I$(TEST_INC) \
	-DOS01_SELFTEST=1
SCHED_FORK_PROD_CFLAGS := $(SCHED_FORK_HOST_CFLAGS) \
	-include $(TEST_MOCK)/sched_fork_test_runtime.h

$(TEST_BLD)/sched_fork_production.o: $(TESTS_DIR)/kernel/sched/fork.c \
		$(TESTS_DIR)/kernel/include/sched/process.h \
		$(TESTS_DIR)/kernel/include/arch/process.h \
		$(TESTS_DIR)/kernel/include/selftest/fork.h \
		$(TEST_MOCK)/sched_fork_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(SCHED_FORK_PROD_CFLAGS) -c $< -o $@

LINK_CFLAGS_sched-fork = $(SCHED_FORK_HOST_CFLAGS) $(FRAMEWORK_INC)
LINK_GROUP_sched-fork := $(TEST_BLD)/sched_fork_production.o

# ── mm_t refcount / IRQ release contract + sched_exec (lifecycle-2) ──
SCHED_EXEC_HOST_CFLAGS := $(HOST_CFLAGS) $(FRAMEWORK_INC) \
	-DOS01_HOST_SPINLOCK_T_PROVIDED \
	-D__KERNEL_ARCH_CPU_H__ -I$(TEST_MOCK)/sched_exec $(KERNEL_INC) $(LIBC_INC) \
	-ffunction-sections -fdata-sections

$(TEST_BLD)/sched_exec_mm_production.o: $(TESTS_DIR)/kernel/memory/mm.c \
		$(TESTS_DIR)/kernel/include/memory/mm.h \
		$(TESTS_DIR)/kernel/include/sched/task.h \
		$(TEST_MOCK)/sched_exec/arch/irq.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(SCHED_EXEC_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/sched_exec_exec_production.o: $(TESTS_DIR)/kernel/sched/exec.c \
		$(TESTS_DIR)/kernel/include/sched/process.h \
		$(TESTS_DIR)/kernel/include/arch/process.h \
		$(TESTS_DIR)/kernel/include/sched/task.h \
		$(TEST_MOCK)/sched_exec/arch/irq.h \
		$(TEST_MOCK)/sched_exec/arch/spinlock.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(SCHED_EXEC_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/sched_exec_identity_production.o: $(TESTS_DIR)/kernel/sched/identity.c \
		$(TESTS_DIR)/kernel/include/sched/task.h \
		$(TEST_MOCK)/sched_exec/arch/irq.h \
		$(TEST_MOCK)/sched_exec/arch/spinlock.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(SCHED_EXEC_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/sched_exec_task_mm_production.o: $(TESTS_DIR)/kernel/sched/task_mm.c \
		$(TESTS_DIR)/kernel/include/sched/task.h \
		$(TEST_MOCK)/sched_exec/arch/irq.h \
		$(TEST_MOCK)/sched_exec/arch/spinlock.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(SCHED_EXEC_HOST_CFLAGS) -c $< -o $@

LINK_CFLAGS_sched-exec = $(SCHED_EXEC_HOST_CFLAGS)
LINK_LDFLAGS_sched-exec = -Wl,--gc-sections
LINK_GROUP_sched-exec := $(TEST_BLD)/sched_exec_mm_production.o \
	$(TEST_BLD)/sched_exec_exec_production.o \
	$(TEST_BLD)/sched_exec_identity_production.o \
	$(TEST_BLD)/sched_exec_task_mm_production.o


# ── arch fork validation (x86_64) ──────────────────────────────
# The PRODUCTION arch fork TU is linked into the host binary so the
# validation gate is observed by RUNNING arch_fork_validate() instead
# of grepping kernel/arch/x86_64/sched/fork.c.  The production object
# and the test TU share the real kernel headers, so task_t / mm_t /
# pt_regs_t have the production layout on both sides.
ARCH_FORK_VALIDATE_HOST_CFLAGS := $(HOST_CFLAGS) -DOS01_SELFTEST=1 -DARCH_PAGE_OFFSET=0 \
	$(KERNEL_INC) $(LIBC_INC) -I$(TEST_INC)

$(TEST_BLD)/arch_fork_production.o: \
		$(TESTS_DIR)/kernel/arch/x86_64/sched/fork.c \
		$(TESTS_DIR)/kernel/include/sched/task.h \
		$(TESTS_DIR)/kernel/include/arch/process.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(ARCH_FORK_VALIDATE_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/arch_fork_validate_stubs.o: \
		$(TEST_MOCK)/arch_fork_validate/arch_fork_validate_stubs.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(ARCH_FORK_VALIDATE_HOST_CFLAGS) -c $< -o $@

# NOTE: no $(FRAMEWORK_INC) here — it force-includes
# hosttests/mock/test_platform.h, whose minimal rdtsc/spinlock_T clash
# with the real kernel headers this test deliberately uses.
$(TEST_BLD)/test_arch_fork_validate.o: \
		$(TEST_CASES)/test_arch_fork_validate.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(ARCH_FORK_VALIDATE_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_arch_fork_validate.elf: \
		$(TEST_BLD)/test_arch_fork_validate.o \
		$(TEST_BLD)/arch_fork_production.o \
		$(TEST_BLD)/user_resident_production.o \
		$(TEST_BLD)/arch_fork_validate_stubs.o
	$(HOST_CC) -Wl,--wrap=calloc -o $@ $^

# ── thread_group_t lifecycle host test ──
$(TEST_BLD)/test_thread_group.o: $(TEST_CASES)/test_thread_group.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(KERNEL_INC) $(LIBC_INC) -I$(TESTS_DIR)/hosttests/include -c $< -o $@

$(TEST_BLD)/thread_group_production.o: $(TESTS_DIR)/kernel/sched/thread.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(KERNEL_INC) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/test_thread_group.elf: $(TEST_BLD)/test_thread_group.o \
		$(TEST_BLD)/thread_group_production.o
	$(HOST_CC) -o $@ $^

# ── VER-3 mini-lockdep core unit test ──
LOCKDEP_HOST_CFLAGS := $(HOST_CFLAGS) -DCONFIG_KERNEL_LOCKDEP=1 \
	$(KERNEL_INC) -I$(TEST_INC)

$(TEST_BLD)/lockdep_core.o: $(TESTS_DIR)/kernel/sync/lockdep.c \
		$(TESTS_DIR)/kernel/include/sync/lockdep.h \
		$(TESTS_DIR)/kernel/include/sync/lockdep_spin.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(LOCKDEP_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_lockdep.o: $(TEST_CASES)/test_lockdep.c \
		$(TESTS_DIR)/kernel/include/sync/lockdep.h \
		$(TESTS_DIR)/kernel/include/sync/lockdep_spin.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(LOCKDEP_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_lockdep.elf: $(TEST_BLD)/test_lockdep.o \
		$(TEST_BLD)/lockdep_core.o
	$(HOST_CC) -o $@ $^

# ── VER-3 deterministic concurrency + mini-lockdep host suites ──
CONC_HOST_CFLAGS := $(HOST_CFLAGS) -DCONFIG_KERNEL_LOCKDEP=1 -DOS01_CONC_TEST=1 \
	-I$(TEST_MOCK) -I$(TEST_INC) $(LIBC_INC) $(KERNEL_INC)

CONC_RUNTIME_CFLAGS := $(CONC_HOST_CFLAGS) -include $(TEST_MOCK)/det_conc_runtime.h

$(TEST_BLD)/conc_det_sched.o: $(TEST_MOCK)/det_sched.c $(TEST_MOCK)/det_sched.h \
		$(TESTS_DIR)/kernel/include/sync/lockdep.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) -DCONFIG_KERNEL_LOCKDEP=1 -DOS01_CONC_TEST=1 -I$(TEST_MOCK) -I$(TEST_INC) $(KERNEL_INC) -c $< -o $@

$(TEST_BLD)/conc_lockdep_core.o: $(TESTS_DIR)/kernel/sync/lockdep.c \
		$(TESTS_DIR)/kernel/include/sync/lockdep.h \
		$(TESTS_DIR)/kernel/include/sync/lockdep_spin.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(LOCKDEP_HOST_CFLAGS) -DOS01_CONC_TEST=1 -c $< -o $@

$(TEST_BLD)/conc_futex_stubs.o: $(TEST_MOCK)/conc_futex_stubs.c $(TEST_MOCK)/det_conc_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(CONC_RUNTIME_CFLAGS) -c $< -o $@

$(TEST_BLD)/conc_mutex_production.o: $(TESTS_DIR)/kernel/sync/mutex.c $(TEST_MOCK)/det_conc_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(CONC_RUNTIME_CFLAGS) -c $< -o $@

$(TEST_BLD)/conc_wait_production.o: $(TESTS_DIR)/kernel/sync/wait.c $(TEST_MOCK)/det_conc_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(CONC_RUNTIME_CFLAGS) -c $< -o $@

$(TEST_BLD)/conc_futex_production.o: $(TESTS_DIR)/kernel/sync/futex.c $(TEST_MOCK)/det_conc_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(CONC_RUNTIME_CFLAGS) -c $< -o $@

$(TEST_BLD)/conc_bcache_production.o: $(TESTS_DIR)/kernel/block/bcache.c $(TEST_MOCK)/det_conc_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(CONC_RUNTIME_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_conc_mutex_futex.o: $(TEST_CASES)/test_conc_mutex_futex.c $(TEST_MOCK)/det_conc_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(CONC_RUNTIME_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_conc_mutex_futex.elf: $(TEST_BLD)/test_conc_mutex_futex.o \
		$(TEST_BLD)/conc_mutex_production.o \
		$(TEST_BLD)/conc_wait_production.o \
		$(TEST_BLD)/conc_futex_production.o \
		$(TEST_BLD)/conc_futex_stubs.o \
		$(TEST_BLD)/conc_det_sched.o \
		$(TEST_BLD)/conc_lockdep_core.o
	$(HOST_CC) -o $@ $^

$(TEST_BLD)/test_conc_bcache.o: $(TEST_CASES)/test_conc_bcache.c $(TEST_MOCK)/det_conc_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(CONC_RUNTIME_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_conc_bcache.elf: $(TEST_BLD)/test_conc_bcache.o \
		$(TEST_BLD)/conc_bcache_production.o \
		$(TEST_BLD)/conc_wait_production.o \
		$(TEST_BLD)/conc_det_sched.o \
		$(TEST_BLD)/conc_lockdep_core.o
	$(HOST_CC) -o $@ $^

$(TEST_BLD)/test_conc_sched.o: $(TEST_CASES)/test_conc_sched.c $(TEST_MOCK)/det_conc_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(CONC_RUNTIME_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_conc_sched.elf: $(TEST_BLD)/test_conc_sched.o \
		$(TEST_BLD)/conc_det_sched.o \
		$(TEST_BLD)/conc_lockdep_core.o
	$(HOST_CC) -o $@ $^

CONC_UNIX_CFLAGS = $(UNIX_SOCKET_HOST_CFLAGS) -DCONFIG_KERNEL_LOCKDEP=1 -DOS01_CONC_TEST=1

$(TEST_BLD)/conc_unix_socket_production.o: $(TESTS_DIR)/kernel/fs/unix_socket.c \
		$(TESTS_DIR)/kernel/include/fs/unix_socket.h \
		$(TEST_MOCK)/fd_install_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(CONC_UNIX_CFLAGS) -c $< -o $@

$(TEST_BLD)/conc_unix_poll_production.o: $(TESTS_DIR)/kernel/fs/poll.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(CONC_UNIX_CFLAGS) -c $< -o $@

$(TEST_BLD)/conc_unix_file_production.o: $(TESTS_DIR)/kernel/fs/file.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(CONC_UNIX_CFLAGS) -c $< -o $@

$(TEST_BLD)/conc_unix_wait_production.o: $(TESTS_DIR)/kernel/sync/wait.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(CONC_UNIX_CFLAGS) -c $< -o $@

$(TEST_BLD)/conc_unix_mutex_production.o: $(TESTS_DIR)/kernel/sync/mutex.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(CONC_UNIX_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_conc_unix_socket.o: $(TEST_CASES)/test_conc_unix_socket.c \
		$(TEST_MOCK)/fd_install_test_runtime.h $(TEST_MOCK)/det_sched.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(CONC_UNIX_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_conc_unix_socket.elf: $(TEST_BLD)/test_conc_unix_socket.o \
		$(TEST_BLD)/conc_unix_socket_production.o \
		$(TEST_BLD)/conc_unix_poll_production.o \
		$(TEST_BLD)/conc_unix_file_production.o \
		$(TEST_BLD)/conc_unix_wait_production.o \
		$(TEST_BLD)/conc_unix_mutex_production.o \
		$(TEST_BLD)/fd_install_stubs.o \
		$(TEST_BLD)/sched_resource_production.o \
		$(VFS_APPEND_LINK_STUB_OBJ) \
		$(TEST_BLD)/conc_det_sched.o \
		$(TEST_BLD)/conc_lockdep_core.o
	$(HOST_CC) -Wl,--gc-sections -Wl,--wrap=task_wake -o $@ $^
