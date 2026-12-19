# ── FS Subsystem Host Tests (spec §5) ───────────────────────────


# ── ext2 logical→physical block mapping ─────────────────────────
#
# test_ext2_bmap drives the REAL kernel/fs/ext2.c (the same
# ext2_production.o the other filesystem host tests link) against a RAM
# disk that holds a hand-built ext2 image whose file spans the direct,
# single-indirect AND double-indirect block ranges.  The driver used to
# return "no mapping" for every logical block past the single-indirect
# range ("double/triple indirect not implemented"), so the tail of any
# file larger than 4 MiB read back as a zero-filled hole.



# ── libc-completion T6: kernel atomic append ──────────────────
#
# test_vfs_append drives the REAL fd_write → vfs_append →
# {tmpfs,ext2,fat} chain over a RAM disk.  The FS production objects
# are the SAME objects the registry test links (compiled against
# vfs_test_runtime.h); only file.c is recompiled here, because its
# new O_APPEND path needs vfs_append_runtime.h (scheduler stubs +
# fault injection) on top of the VFS runtime.  This binary must NOT
# link mock_kernel.o: vfs_append_runtime.c owns kmalloc (fault
# injection) and the printk/panic stubs.

APPEND_HOST_CFLAGS := $(HOST_CFLAGS) -ffunction-sections -fdata-sections \
    -Wno-unused-function -D__SPINLOCK_H__ -DOS01_HOST_TEST \
    -include $(TEST_MOCK)/vfs_append_runtime.h \
    -I$(TEST_MOCK) -I$(TEST_MOCK)/append_include \
    $(KERNEL_INC) $(LIBC_INC) -I$(TEST_INC)

$(TEST_BLD)/vfs_append_runtime.o: $(TEST_MOCK)/vfs_append_runtime.c \
        $(TEST_MOCK)/vfs_append_runtime.h \
        $(TEST_MOCK)/vfs_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(APPEND_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/append_file_production.o: $(TESTS_DIR)/kernel/fs/file.c \
        $(TESTS_DIR)/kernel/include/fs/file.h \
        $(TEST_MOCK)/vfs_append_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(APPEND_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_vfs_append.o: $(TEST_CASES)/test_vfs_append.c \
        $(TEST_MOCK)/vfs_append_runtime.h \
        $(TEST_MOCK)/vfs_ram_disk.h \
        $(TESTS_DIR)/kernel/include/fs/vfs.h \
        $(TESTS_DIR)/kernel/include/fs/file.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(APPEND_HOST_CFLAGS) $(FRAMEWORK_INC) -c $< -o $@

$(TEST_BLD)/test_vfs_append.elf: $(TEST_BLD)/test_vfs_append.o \
        $(TEST_BLD)/vfs_production.o \
        $(TEST_BLD)/dcache_production.o \
        $(TEST_BLD)/ext2_production.o \
        $(TEST_BLD)/fat_production.o \
        $(TEST_BLD)/tmpfs_production.o \
        $(TEST_BLD)/devfs_vfs_production.o \
        $(TEST_BLD)/append_file_production.o \
        $(TEST_BLD)/vfs_append_runtime.o \
        $(TEST_BLD)/serial_sink_stub.o \
        $(TEST_BLD)/rwlock.o \
        $(LIBC_OBJS)
	$(HOST_CC) -Wl,--gc-sections -o $@ $^

.PHONY: test-vfs-append
test-vfs-append: $(TEST_BLD)/test_vfs_append.elf
	$<

$(TEST_BLD)/test_memfd_seals.o: $(TEST_CASES)/test_memfd_seals.c \
        $(TEST_MOCK)/vfs_append_runtime.h \
        $(TESTS_DIR)/kernel/include/fs/tmpfs.h \
        $(TESTS_DIR)/kernel/include/fs/vfs.h \
        $(TESTS_DIR)/kernel/include/fs/file.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(APPEND_HOST_CFLAGS) $(FRAMEWORK_INC) -c $< -o $@

$(TEST_BLD)/test_memfd_seals.elf: $(TEST_BLD)/test_memfd_seals.o \
        $(TEST_BLD)/vfs_production.o \
        $(TEST_BLD)/dcache_production.o \
        $(TEST_BLD)/ext2_production.o \
        $(TEST_BLD)/fat_production.o \
        $(TEST_BLD)/tmpfs_production.o \
        $(TEST_BLD)/devfs_vfs_production.o \
        $(TEST_BLD)/append_file_production.o \
        $(TEST_BLD)/vfs_append_runtime.o \
        $(TEST_BLD)/serial_sink_stub.o \
        $(TEST_BLD)/rwlock.o \
        $(LIBC_OBJS)
	$(HOST_CC) -Wl,--gc-sections -o $@ $^

.PHONY: test-memfd-seals
test-memfd-seals: $(TEST_BLD)/test_memfd_seals.elf
	$<

# Basic VFS & FAT32 tests
$(TEST_BLD)/test_vfs_basic.elf: $(TEST_BLD)/test_vfs_basic.o $(LIBC_OBJS) $(MOCK_OBJS)
	$(HOST_CC) -o $@ $^

$(TEST_BLD)/test_fat32_basic.elf: $(TEST_BLD)/test_fat32_basic.o $(LIBC_OBJS) $(MOCK_OBJS)
	$(HOST_CC) -o $@ $^

# Full VFS mock infrastructure
VFS_HOST_CFLAGS := $(HOST_CFLAGS) -ffunction-sections -fdata-sections \
    -Wno-unused-function -D__SPINLOCK_H__ -DOS01_HOST_TEST \
    -include $(TEST_MOCK)/vfs_test_runtime.h \
    -I$(TEST_MOCK)/include $(KERNEL_INC) $(LIBC_INC) -I$(TEST_INC)

$(TEST_BLD)/vfs_production.o: $(TESTS_DIR)/kernel/fs/vfs.c \
		$(TESTS_DIR)/kernel/include/fs/vfs.h \
		$(TEST_MOCK)/vfs_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(VFS_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/dcache_production.o: $(TESTS_DIR)/kernel/fs/dcache.c \
		$(TESTS_DIR)/kernel/include/fs/dcache.h \
		$(TESTS_DIR)/kernel/include/fs/vfs.h \
		$(TEST_MOCK)/vfs_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(VFS_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/ext2_production.o: $(TESTS_DIR)/kernel/fs/ext2.c \
		$(TESTS_DIR)/kernel/include/fs/ext2.h \
		$(TESTS_DIR)/kernel/include/fs/vfs.h \
		$(TEST_MOCK)/vfs_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(VFS_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/fat_production.o: $(TESTS_DIR)/kernel/fs/fat.c \
		$(TESTS_DIR)/kernel/include/fs/fat.h \
		$(TESTS_DIR)/kernel/include/fs/vfs.h \
		$(TEST_MOCK)/vfs_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(VFS_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/tmpfs_production.o: $(TESTS_DIR)/kernel/fs/tmpfs.c \
		$(TESTS_DIR)/kernel/include/fs/tmpfs.h \
		$(TESTS_DIR)/kernel/include/fs/vfs.h \
		$(TEST_MOCK)/vfs_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(VFS_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/devfs_vfs_production.o: $(TESTS_DIR)/kernel/fs/devfs.c \
		$(TESTS_DIR)/kernel/include/fs/devfs.h \
		$(TESTS_DIR)/kernel/include/fs/vfs.h \
		$(TEST_MOCK)/vfs_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(VFS_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_vfs_fs_registry.o: $(TEST_CASES)/test_vfs_fs_registry.c \
		$(TESTS_DIR)/kernel/include/fs/vfs.h \
		$(TEST_MOCK)/vfs_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(VFS_HOST_CFLAGS) $(FRAMEWORK_INC) -c $< -o $@

$(TEST_BLD)/test_vfs_fs_registry.elf: $(TEST_BLD)/test_vfs_fs_registry.o \
		$(TEST_BLD)/vfs_production.o \
		$(TEST_BLD)/dcache_production.o \
		$(TEST_BLD)/ext2_production.o \
		$(TEST_BLD)/fat_production.o \
		$(TEST_BLD)/tmpfs_production.o \
		$(TEST_BLD)/devfs_vfs_production.o \
		$(TEST_BLD)/serial_sink_stub.o \
		$(TEST_BLD)/rwlock.o \
		$(LIBC_OBJS) $(MOCK_OBJS)
	$(HOST_CC) -Wl,--gc-sections -o $@ $^

$(TEST_BLD)/test_vfs_iops_fops.o: $(TEST_CASES)/test_vfs_iops_fops.c \
		$(TESTS_DIR)/kernel/include/fs/vfs.h \
		$(TEST_MOCK)/vfs_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(VFS_HOST_CFLAGS) $(FRAMEWORK_INC) -c $< -o $@

$(TEST_BLD)/test_vfs_iops_fops.elf: $(TEST_BLD)/test_vfs_iops_fops.o \
		$(TEST_BLD)/vfs_production.o \
		$(TEST_BLD)/dcache_production.o \
		$(TEST_BLD)/ext2_production.o \
		$(TEST_BLD)/fat_production.o \
		$(TEST_BLD)/tmpfs_production.o \
		$(TEST_BLD)/devfs_vfs_production.o \
		$(TEST_BLD)/serial_sink_stub.o \
		$(TEST_BLD)/rwlock.o \
		$(LIBC_OBJS) $(MOCK_OBJS)
	$(HOST_CC) -Wl,--gc-sections -o $@ $^

$(TEST_BLD)/test_vfs_mount_tree.o: $(TEST_CASES)/test_vfs_mount_tree.c \
		$(TESTS_DIR)/kernel/include/fs/vfs.h \
		$(TEST_MOCK)/vfs_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(VFS_HOST_CFLAGS) $(FRAMEWORK_INC) -c $< -o $@

$(TEST_BLD)/test_vfs_mount_tree.elf: $(TEST_BLD)/test_vfs_mount_tree.o \
		$(TEST_BLD)/vfs_production.o \
		$(TEST_BLD)/dcache_production.o \
		$(TEST_BLD)/ext2_production.o \
		$(TEST_BLD)/fat_production.o \
		$(TEST_BLD)/tmpfs_production.o \
		$(TEST_BLD)/devfs_vfs_production.o \
		$(TEST_BLD)/serial_sink_stub.o \
		$(TEST_BLD)/rwlock.o \
		$(LIBC_OBJS) $(MOCK_OBJS)
	$(HOST_CC) -Wl,--gc-sections -o $@ $^

$(TEST_BLD)/test_vfs_dcache.o: $(TEST_CASES)/test_vfs_dcache.c \
		$(TESTS_DIR)/kernel/include/fs/vfs.h \
		$(TEST_MOCK)/vfs_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(VFS_HOST_CFLAGS) $(FRAMEWORK_INC) -c $< -o $@

$(TEST_BLD)/test_vfs_dcache.elf: $(TEST_BLD)/test_vfs_dcache.o \
		$(TEST_BLD)/vfs_production.o \
		$(TEST_BLD)/dcache_production.o \
		$(TEST_BLD)/ext2_production.o \
		$(TEST_BLD)/fat_production.o \
		$(TEST_BLD)/tmpfs_production.o \
		$(TEST_BLD)/devfs_vfs_production.o \
		$(TEST_BLD)/serial_sink_stub.o \
		$(TEST_BLD)/rwlock.o \
		$(LIBC_OBJS) $(MOCK_OBJS)
	$(HOST_CC) -Wl,--gc-sections -o $@ $^

# ELF validate test
$(TEST_BLD)/test_elf_validate.elf: $(TEST_BLD)/test_elf_validate.o $(LIBC_OBJS) $(MOCK_OBJS)
	$(HOST_CC) -o $@ $^

# ELF layout validator
ELF_LAYOUT_HOST_CFLAGS := $(HOST_CFLAGS) $(FRAMEWORK_INC) $(LIBC_INC) \
                          $(KERNEL_INC)

$(TEST_BLD)/elf_layout.o: $(TESTS_DIR)/kernel/fs/elf_layout.c \
		$(TESTS_DIR)/kernel/include/fs/elf.h \
		$(TESTS_DIR)/kernel/include/fs/elf_layout.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(ELF_LAYOUT_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_elf_layout.o: $(TEST_CASES)/test_elf_layout.c \
		$(TESTS_DIR)/kernel/include/fs/elf.h \
		$(TESTS_DIR)/kernel/include/fs/elf_layout.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(ELF_LAYOUT_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_elf_layout.elf: $(TEST_BLD)/test_elf_layout.o $(TEST_BLD)/elf_layout.o
	$(HOST_CC) -o $@ $^

# Per-4 KiB ELF loader test
ELF_LOAD_HOST_CFLAGS := $(HOST_CFLAGS) $(LIBC_INC) \
                        $(KERNEL_INC) \
                        -include $(TEST_MOCK)/elf_load/elf_load_runtime.h \
                        -I$(TEST_MOCK) -I$(TEST_INC) \
                        -I$(TEST_MOCK)/elf_load

$(TEST_BLD)/elf_load_common_production.o: $(TESTS_DIR)/kernel/fs/elf_load.c \
		$(TESTS_DIR)/kernel/include/fs/elf.h \
		$(TESTS_DIR)/kernel/include/fs/elf_load.h \
		$(TEST_MOCK)/elf_load/elf_load_stubs.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(ELF_LOAD_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/elf_load_production.o: $(TESTS_DIR)/kernel/arch/x86_64/fs/elf.c \
		$(TESTS_DIR)/kernel/include/fs/elf.h \
		$(TESTS_DIR)/kernel/include/fs/elf_layout.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/elf_image.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/elf_pie.h \
		$(TEST_MOCK)/elf_load/elf_load_stubs.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(ELF_LOAD_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/elf_pie_production.o: $(TESTS_DIR)/kernel/arch/x86_64/fs/elf_pie.c \
		$(TESTS_DIR)/kernel/include/fs/elf.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/elf_pie.h \
		$(TEST_MOCK)/elf_load/elf_load_stubs.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(ELF_LOAD_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/elf_pie_common_production.o: $(TESTS_DIR)/kernel/fs/elf_pie.c \
		$(TESTS_DIR)/kernel/include/fs/elf.h \
		$(TESTS_DIR)/kernel/include/fs/elf_pie.h \
		$(TEST_MOCK)/elf_load/elf_load_stubs.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(ELF_LOAD_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/elf_load_aslr_production.o: $(TESTS_DIR)/kernel/arch/x86_64/memory/aslr.c \
		$(TESTS_DIR)/kernel/include/arch/x86_64/aslr.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/user_layout.h \
		$(TEST_MOCK)/elf_load/elf_load_stubs.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(ELF_LOAD_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/elf_load_common_aslr_production.o: $(TESTS_DIR)/kernel/memory/aslr.c \
		$(TESTS_DIR)/kernel/include/memory/aslr.h \
		$(TESTS_DIR)/kernel/include/arch/user_layout.h \
		$(TEST_MOCK)/elf_load/elf_load_stubs.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(ELF_LOAD_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/elf_load_stubs.o: $(TEST_MOCK)/elf_load/elf_load_stubs.c \
		$(TEST_MOCK)/elf_load/elf_load_stubs.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(ELF_LOAD_HOST_CFLAGS) -c $< -o $@

# Shared VMA list primitives, compiled with the same forced-include
# runtime header so the loader, the test and the list walker all see
# the same simulated mm_t (vma_list offset).
$(TEST_BLD)/elf_load_vm_area.o: $(TESTS_DIR)/kernel/memory/vm_area.c \
		$(TESTS_DIR)/kernel/include/memory/vm_area.h \
		$(TESTS_DIR)/kernel/include/memory/vma.h \
		$(TEST_MOCK)/elf_load/elf_load_stubs.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(ELF_LOAD_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_elf_load_4k.o: $(TEST_CASES)/test_elf_load_4k.c \
		$(TEST_MOCK)/elf_load/elf_load_stubs.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(ELF_LOAD_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_elf_load_4k.elf: $(TEST_BLD)/test_elf_load_4k.o \
		$(TEST_BLD)/elf_load_production.o \
		$(TEST_BLD)/elf_load_common_production.o \
		$(TEST_BLD)/elf_pie_production.o \
		$(TEST_BLD)/elf_pie_common_production.o \
		$(TEST_BLD)/elf_load_aslr_production.o \
		$(TEST_BLD)/elf_load_common_aslr_production.o \
		$(TEST_BLD)/elf_load_stubs.o \
		$(TEST_BLD)/elf_load_vm_area.o \
		$(TEST_BLD)/elf_layout.o \
		$(TEST_BLD)/user_resident_production.o \
		$(MOCK_OBJS)
	$(HOST_CC) -o $@ $^

# Canon line discipline test
$(TEST_BLD)/canon.o: $(TESTS_DIR)/kernel/tty/canon.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(FRAMEWORK_INC) $(LIBC_INC) $(KERNEL_INC) -c $< -o $@

$(TEST_BLD)/test_canon.o: $(TEST_CASES)/test_canon.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(FRAMEWORK_INC) $(LIBC_INC) $(KERNEL_INC) -c $< -o $@

$(TEST_BLD)/test_canon.elf: $(TEST_BLD)/test_canon.o $(TEST_BLD)/canon.o
	$(HOST_CC) -o $@ $^

# Poll test infrastructure
$(TEST_BLD)/poll_production.o: $(TESTS_DIR)/kernel/fs/poll.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(POLL_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/select_production.o: $(TESTS_DIR)/kernel/fs/select.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(POLL_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/file_poll_production.o: $(TESTS_DIR)/kernel/fs/file.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(POLL_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/tty_poll_production.o: $(TESTS_DIR)/kernel/tty/tty.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(POLL_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/devfs_poll_production.o: $(TESTS_DIR)/kernel/fs/devfs.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(POLL_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/poll_clocksource_stub.o: $(TEST_MOCK)/poll_clocksource_stub.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(POLL_HOST_CFLAGS) -c $< -o $@

# The wait-interruption classification (signal_abort_mask /
# signal_wait_should_abort) is the PRODUCTION code the poll/select
# syscalls use to decide whether a pending signal aborts the wait.
# Linked as production code, never mocked.
$(TEST_BLD)/signal_production.o: $(TESTS_DIR)/kernel/sched/signal.c \
		$(TESTS_DIR)/kernel/include/sched/signal.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(POLL_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/serial_sink_stub.o: $(TEST_MOCK)/serial_sink_stub.c \
		$(TEST_MOCK)/test_platform.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) -D__SPINLOCK_H__ -DOS01_HOST_TEST \
		-include $(TEST_MOCK)/test_platform.h \
		$(KERNEL_INC) $(LIBC_INC) -I$(TEST_INC) -c $< -o $@

$(TEST_BLD)/poll_vfs_stubs.o: $(TEST_MOCK)/poll_vfs_stubs.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(POLL_HOST_CFLAGS) -c $< -o $@

POLL_PRODUCTION_OBJS := \
    $(TEST_BLD)/poll_production.o \
    $(TEST_BLD)/poll_vfs_stubs.o \
    $(TEST_BLD)/select_production.o \
    $(TEST_BLD)/file_poll_production.o \
    $(TEST_BLD)/tty_poll_production.o \
    $(TEST_BLD)/devfs_poll_production.o \
    $(TEST_BLD)/poll_clocksource_stub.o \
    $(TEST_BLD)/signal_production.o \
    $(TEST_BLD)/serial_sink_stub.o \
    $(NOFILE_SOFT_STUB_OBJ) \
    $(VFS_APPEND_LINK_STUB_OBJ)

# Production link group for the poll/select host tests (consumed by the
# generated rules in mk/generated/test-link-rules.mk for entries with
# `link: poll`).  The group carries the REAL poll/select sources plus the
# REAL wait-interruption classification (kernel/sched/signal.c).
LINK_CFLAGS_poll = $(POLL_HOST_CFLAGS)
LINK_LDFLAGS_poll = -Wl,--gc-sections
LINK_GROUP_poll := $(POLL_PRODUCTION_OBJS)

# BSD kqueue/kevent host test link group (link: kqueue).
$(TEST_BLD)/kqueue_production.o: $(TESTS_DIR)/kernel/fs/kqueue.c \
		$(TESTS_DIR)/kernel/include/fs/kqueue.h \
		$(TESTS_DIR)/kernel/include/uapi/event.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(POLL_HOST_CFLAGS) -c $< -o $@

LINK_CFLAGS_kqueue = $(POLL_HOST_CFLAGS)
LINK_LDFLAGS_kqueue = -Wl,--gc-sections
LINK_GROUP_kqueue := $(TEST_BLD)/kqueue_production.o $(POLL_PRODUCTION_OBJS)

$(TEST_BLD)/test_poll_requested.o: $(TEST_CASES)/test_poll_requested.c
	$(HOST_CC) $(POLL_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_poll_requested.elf: $(TEST_BLD)/test_poll_requested.o $(POLL_PRODUCTION_OBJS)
	$(HOST_CC) -Wl,--gc-sections -o $@ $^

$(TEST_BLD)/test_poll_waitqueue_handshake.o: $(TEST_CASES)/test_poll_waitqueue_handshake.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(POLL_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_poll_waitqueue_handshake.elf: $(TEST_BLD)/test_poll_waitqueue_handshake.o $(POLL_PRODUCTION_OBJS)
	$(HOST_CC) -Wl,--gc-sections -o $@ $^

# ── ARCH-10 Task 7: the poll capacity contract ───────────────
#
# test_poll_capacity.c drives the REAL production poll/select code
# and asserts the per-call capacity contract (the descriptor count is
# bounded by the task's RLIMIT_NOFILE soft limit; both buffers are
# heap-allocated; a wait chain that cannot be fully registered fails
# with -ENOMEM instead of sleeping forever).
$(TEST_BLD)/test_poll_capacity.o: $(TEST_CASES)/test_poll_capacity.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(POLL_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_poll_capacity.elf: $(TEST_BLD)/test_poll_capacity.o $(POLL_PRODUCTION_OBJS)
	$(HOST_CC) -Wl,--gc-sections -o $@ $^

# ── ARCH-10 Task 7: the NOFILE=64 build of the SAME poll code ──
#
# The default build caps a poll() call at the compile-time descriptor
# capacity (16); a task with a raised soft limit must still be able to
# poll more descriptors.  This is a REAL SECOND BUILD of the same
# production sources with -DOS01_NOFILE_CAPACITY=64: every layout
# consumer (the production objects, the case TU and the NOFILE
# soft-limit stub) is compiled into a SEPARATE object directory, so the
# 16-layout objects are never mixed with the 64-layout ones.  The stub
# reports the capacity of ITS OWN build, so the 64 build's soft limit
# really is 64.
POLL64_BLD := $(TEST_BLD)/nofile64
POLL64_HOST_CFLAGS := $(POLL_HOST_CFLAGS) -DOS01_NOFILE_CAPACITY=64

$(POLL64_BLD)/poll_production.o: $(TESTS_DIR)/kernel/fs/poll.c
	@mkdir -p $(POLL64_BLD)
	$(HOST_CC) $(POLL64_HOST_CFLAGS) -c $< -o $@

$(POLL64_BLD)/select_production.o: $(TESTS_DIR)/kernel/fs/select.c
	@mkdir -p $(POLL64_BLD)
	$(HOST_CC) $(POLL64_HOST_CFLAGS) -c $< -o $@

$(POLL64_BLD)/file_poll_production.o: $(TESTS_DIR)/kernel/fs/file.c
	@mkdir -p $(POLL64_BLD)
	$(HOST_CC) $(POLL64_HOST_CFLAGS) -c $< -o $@

$(POLL64_BLD)/tty_poll_production.o: $(TESTS_DIR)/kernel/tty/tty.c
	@mkdir -p $(POLL64_BLD)
	$(HOST_CC) $(POLL64_HOST_CFLAGS) -c $< -o $@

$(POLL64_BLD)/devfs_poll_production.o: $(TESTS_DIR)/kernel/fs/devfs.c
	@mkdir -p $(POLL64_BLD)
	$(HOST_CC) $(POLL64_HOST_CFLAGS) -c $< -o $@

$(POLL64_BLD)/poll_clocksource_stub.o: $(TEST_MOCK)/poll_clocksource_stub.c
	@mkdir -p $(POLL64_BLD)
	$(HOST_CC) $(POLL64_HOST_CFLAGS) -c $< -o $@

$(POLL64_BLD)/signal_production.o: $(TESTS_DIR)/kernel/sched/signal.c \
		$(TESTS_DIR)/kernel/include/sched/signal.h
	@mkdir -p $(POLL64_BLD)
	$(HOST_CC) $(POLL64_HOST_CFLAGS) -c $< -o $@

$(POLL64_BLD)/serial_sink_stub.o: $(TEST_MOCK)/serial_sink_stub.c \
		$(TEST_MOCK)/test_platform.h
	@mkdir -p $(POLL64_BLD)
	$(HOST_CC) $(HOST_CFLAGS) -D__SPINLOCK_H__ -DOS01_HOST_TEST \
		-DOS01_NOFILE_CAPACITY=64 \
		-include $(TEST_MOCK)/test_platform.h \
		$(KERNEL_INC) $(LIBC_INC) -I$(TEST_INC) -c $< -o $@

# The soft-limit snapshot stub must report THIS build's capacity.
$(POLL64_BLD)/nofile_soft_stub.o: $(TEST_MOCK)/nofile_soft_stub.c
	@mkdir -p $(POLL64_BLD)
	$(HOST_CC) $(HOST_CFLAGS) -DOS01_NOFILE_CAPACITY=64 $(KERNEL_INC) -c $< -o $@

$(POLL64_BLD)/poll_vfs_stubs.o: $(TEST_MOCK)/poll_vfs_stubs.c
	@mkdir -p $(POLL64_BLD)
	$(HOST_CC) $(POLL64_HOST_CFLAGS) -c $< -o $@

POLL64_PRODUCTION_OBJS := \
    $(POLL64_BLD)/poll_production.o \
    $(POLL64_BLD)/poll_vfs_stubs.o \
    $(POLL64_BLD)/select_production.o \
    $(POLL64_BLD)/file_poll_production.o \
    $(POLL64_BLD)/tty_poll_production.o \
    $(POLL64_BLD)/devfs_poll_production.o \
    $(POLL64_BLD)/poll_clocksource_stub.o \
    $(POLL64_BLD)/signal_production.o \
    $(POLL64_BLD)/serial_sink_stub.o \
    $(POLL64_BLD)/nofile_soft_stub.o \
    $(VFS_APPEND_LINK_STUB_OBJ)

$(POLL64_BLD)/test_poll_capacity.o: $(TEST_CASES)/test_poll_capacity.c
	@mkdir -p $(POLL64_BLD)
	$(HOST_CC) $(POLL64_HOST_CFLAGS) -c $< -o $@

$(POLL64_BLD)/test_poll_nofile64.elf: $(POLL64_BLD)/test_poll_capacity.o $(POLL64_PRODUCTION_OBJS)
	$(HOST_CC) -Wl,--gc-sections -o $@ $^

# PTY window resize notifications
PTY_HOST_CFLAGS := $(HOST_CFLAGS) -ffunction-sections -fdata-sections \
    -Wno-unused-function -D__SPINLOCK_H__ -DOS01_HOST_TEST \
    -include $(TEST_MOCK)/pty_test_runtime.h \
    -I$(TEST_MOCK)/include $(KERNEL_INC) $(LIBC_INC) -I$(TEST_INC)

$(TEST_BLD)/pty_production.o: $(TESTS_DIR)/kernel/tty/pty.c \
		$(TEST_MOCK)/pty_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(PTY_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/pty_file_production.o: $(TESTS_DIR)/kernel/fs/file.c \
		$(TEST_MOCK)/pty_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(PTY_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_pty_winsize.o: $(TEST_CASES)/test_pty_winsize.c \
		$(TEST_MOCK)/pty_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(PTY_HOST_CFLAGS) $(FRAMEWORK_INC) -c $< -o $@

$(TEST_BLD)/test_pty_winsize.elf: $(TEST_BLD)/test_pty_winsize.o \
		$(TEST_BLD)/pty_production.o \
		$(TEST_BLD)/pty_file_production.o \
		$(NOFILE_SOFT_STUB_OBJ) \
		$(VFS_APPEND_LINK_STUB_OBJ)
	$(HOST_CC) -Wl,--gc-sections -lpthread -o $@ $^

.PHONY: test-pty-winsize
test-pty-winsize: $(TEST_BLD)/test_pty_winsize.elf
	$<

# devfs input dispatch
.PHONY: test-gui-devfs-input
test-gui-devfs-input: $(TEST_BLD)/test_devfs_input_dispatch.elf
	python3 $(TESTS_DIR)/qemutests/run_hosttests.py \
	    --build-dir $(BUILD_DIR) --profile $(PROFILE) \
	    --timeout $(HOST_TEST_TIMEOUT) \
	    $<

$(TEST_BLD)/test_devfs_input_dispatch.o: $(TEST_CASES)/test_devfs_input_dispatch.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(POLL_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_devfs_input_dispatch.elf: $(TEST_BLD)/test_devfs_input_dispatch.o $(POLL_PRODUCTION_OBJS)
	$(HOST_CC) -Wl,--gc-sections -o $@ $^

$(TEST_BLD)/test_devfs_capacity.o: $(TEST_CASES)/test_devfs_capacity.c \
		$(TESTS_DIR)/kernel/include/fs/vfs.h \
		$(TESTS_DIR)/kernel/include/fs/devfs.h \
		$(TEST_MOCK)/vfs_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(VFS_HOST_CFLAGS) $(FRAMEWORK_INC) -c $< -o $@

$(TEST_BLD)/test_devfs_capacity.elf: $(TEST_BLD)/test_devfs_capacity.o \
		$(TEST_BLD)/vfs_production.o \
		$(TEST_BLD)/dcache_production.o \
		$(TEST_BLD)/ext2_production.o \
		$(TEST_BLD)/fat_production.o \
		$(TEST_BLD)/tmpfs_production.o \
		$(TEST_BLD)/devfs_vfs_production.o \
		$(TEST_BLD)/serial_sink_stub.o \
		$(TEST_BLD)/rwlock.o \
		$(LIBC_OBJS) $(MOCK_OBJS)
	$(HOST_CC) -Wl,--gc-sections -Wl,--wrap=kmalloc -o $@ $^

# ── ARCH-11: devfs sub-directory hierarchy ─────────────────────
#
# The case drives the PRODUCTION devfs tree: multi-component
# registration paths, per-level lookup and readdir, and the path
# validation rules.
$(TEST_BLD)/test_devfs_hierarchy.o: $(TEST_CASES)/test_devfs_hierarchy.c \
		$(TESTS_DIR)/kernel/include/fs/vfs.h \
		$(TESTS_DIR)/kernel/include/fs/devfs.h \
		$(TEST_MOCK)/vfs_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(VFS_HOST_CFLAGS) $(FRAMEWORK_INC) -c $< -o $@

$(TEST_BLD)/test_devfs_hierarchy.elf: $(TEST_BLD)/test_devfs_hierarchy.o \
		$(TEST_BLD)/vfs_production.o \
		$(TEST_BLD)/dcache_production.o \
		$(TEST_BLD)/ext2_production.o \
		$(TEST_BLD)/fat_production.o \
		$(TEST_BLD)/tmpfs_production.o \
		$(TEST_BLD)/devfs_vfs_production.o \
		$(TEST_BLD)/serial_sink_stub.o \
		$(TEST_BLD)/rwlock.o \
		$(LIBC_OBJS) $(MOCK_OBJS)
	$(HOST_CC) -Wl,--gc-sections -o $@ $^

# ── ARCH-10 Task 6: NOFILE soft limit at descriptor installation ──
#
# The case drives the PRODUCTION descriptor-installation code:
#   kernel/fs/file.c      fd_alloc_limit / fd_dup / fd_dup2 / do_pipe
#   kernel/net/socket.c   socket() / accept() install paths
#   kernel/tty/pty.c      PTMX install path
#   kernel/sync/wait.c    the pipe wait queues
#
# Those TUs use the REAL kernel headers (the production task_t and the
# production spinlock), so the mock runtime only supplies the lwIP
# surface kernel/net/socket.c needs (its real lwIP headers are
# compiled out under OS01_HOST_TEST) and the observation counters.
FD_INSTALL_HOST_CFLAGS := $(HOST_CFLAGS) -ffunction-sections -fdata-sections \
    -Wno-unused-function -DOS01_HOST_TEST \
    -include $(TEST_MOCK)/fd_install_test_runtime.h \
    $(KERNEL_INC) $(LIBC_INC) -I$(TEST_INC) -I$(TEST_MOCK) \
    -I$(TEST_MOCK)/fd_install_include -I$(TEST_MOCK)/include

$(TEST_BLD)/fd_install_file_production.o: $(TESTS_DIR)/kernel/fs/file.c \
		$(TESTS_DIR)/kernel/include/fs/file.h \
		$(TEST_MOCK)/fd_install_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(FD_INSTALL_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/fd_install_socket_production.o: $(TESTS_DIR)/kernel/net/socket.c \
		$(TEST_MOCK)/fd_install_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(FD_INSTALL_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/fd_install_pty_production.o: $(TESTS_DIR)/kernel/tty/pty.c \
		$(TEST_MOCK)/fd_install_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(FD_INSTALL_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/fd_install_wait_production.o: $(TESTS_DIR)/kernel/sync/wait.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(FD_INSTALL_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/fd_install_stubs.o: $(TEST_MOCK)/fd_install_stubs.c \
		$(TEST_MOCK)/fd_install_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(FD_INSTALL_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_nofile_limits.o: $(TEST_CASES)/test_nofile_limits.c \
		$(TEST_MOCK)/fd_install_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(FD_INSTALL_HOST_CFLAGS) -D'errno=(*__errno_location())' \
		-include $(TEST_INC)/gfx_client_errno.h -c $< -o $@

$(TEST_BLD)/test_nofile_limits.elf: $(TEST_BLD)/test_nofile_limits.o \
    $(VFS_APPEND_LINK_STUB_OBJ) \
    $(TEST_BLD)/fd_install_file_production.o \
    $(TEST_BLD)/fd_install_socket_production.o \
    $(TEST_BLD)/fd_install_pty_production.o \
    $(TEST_BLD)/fd_install_wait_production.o \
    $(TEST_BLD)/fd_install_stubs.o \
    $(TEST_BLD)/sched_resource_production.o \
    $(TEST_BLD)/sys_resource_production.o \
    $(TEST_BLD)/libc_resource_production.o \
    $(TEST_BLD)/syscall_dispatch_production.o \
    $(TEST_BLD)/compat_dispatch_production.o \
    $(TEST_BLD)/compat_table_x86_64_production.o \
    $(TEST_BLD)/compat_proc_production.o \
    $(TEST_BLD)/compat_fs_production.o
	$(HOST_CC) -o $@ $^

.PHONY: test-nofile-limits
test-nofile-limits: $(TEST_BLD)/test_nofile_limits.elf
	$<

# ── AF_UNIX socketpair white-box timing tests ─────────────────
#
# Links the PRODUCTION local socket implementation and the REAL poll
# wait-entry registration/cleanup, on the same descriptor-installation
# runtime as test_nofile_limits.  The case drives the deterministic
# interleavings the guest suite cannot hit (SHUT_RD mid-read, faulted
# user copy, producer-detached poll entries, enqueue-before-schedule).
# The generated link rule force-includes test_platform.h (source for the
# framework include) whose TSC/CR3 stubs collide with the real x86_64
# cpu.h that task.h pulls in.  These TUs never use the TSC: skip the real
# header and let test_platform supply the two helpers.
UNIX_SOCKET_HOST_CFLAGS := $(FD_INSTALL_HOST_CFLAGS) -D_ARCH_CPU_H

$(TEST_BLD)/unix_socket_production.o: $(TESTS_DIR)/kernel/fs/unix_socket.c \
		$(TESTS_DIR)/kernel/include/fs/unix_socket.h \
		$(TEST_MOCK)/fd_install_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(UNIX_SOCKET_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/unix_poll_production.o: $(TESTS_DIR)/kernel/fs/poll.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(UNIX_SOCKET_HOST_CFLAGS) -c $< -o $@

LINK_CFLAGS_unix-socket := $(UNIX_SOCKET_HOST_CFLAGS)
LINK_LDFLAGS_unix-socket := -Wl,--gc-sections
LINK_GROUP_unix-socket := \
	$(TEST_BLD)/unix_socket_production.o \
	$(TEST_BLD)/unix_poll_production.o \
	$(TEST_BLD)/fd_install_file_production.o \
	$(TEST_BLD)/fd_install_wait_production.o \
	$(TEST_BLD)/fd_install_stubs.o \
	$(TEST_BLD)/sched_resource_production.o \
	$(VFS_APPEND_LINK_STUB_OBJ)

# ── ARCH-12: the PCI device namespace in devfs ────────────────
#
# The case drives the PRODUCTION devfs tree and the PRODUCTION PCI
# core: the case TU supplies a mock arch_pci_backend() that serves a
# synthetic configuration space, and publishes a synthetic device
# through pci_devfs_register_device().
#
# pci core is compiled with the VFS runtime flags (not PCI_HOST_CFLAGS):
# pci_devfs.c pulls in fs/devfs.h -> fs/vfs.h -> arch/spinlock.h, and that
# header is only excluded by the -D__SPINLOCK_H__ that VFS_HOST_CFLAGS
# carries.  The object gets its own name so it does not collide with the
# PCI_HOST_CFLAGS build of the same source in hosttests/mk/drivers.mk.
#
# pci core is compiled with -ffunction-sections (VFS_HOST_CFLAGS) and the
# binary is linked with --gc-sections: only pci_enumerate() reaches
# device_alloc_id(), and the case never enumerates, so
# kernel/device/core.c stays out of the link surface.
$(TEST_BLD)/pci_core_fs_production.o: $(TESTS_DIR)/kernel/bus/pci/core.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(VFS_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/pci_bar_fs_production.o: $(TESTS_DIR)/kernel/bus/pci/bar.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(VFS_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/pci_devfs_production.o: $(TESTS_DIR)/kernel/bus/pci/pci_devfs.c \
		$(TESTS_DIR)/kernel/include/bus/pci/pci_devfs.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(VFS_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_pci_devfs.o: $(TEST_CASES)/test_pci_devfs.c \
		$(TESTS_DIR)/kernel/include/bus/pci/pci_devfs.h \
		$(TEST_MOCK)/vfs_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(VFS_HOST_CFLAGS) $(FRAMEWORK_INC) -c $< -o $@

$(TEST_BLD)/test_pci_devfs.elf: $(TEST_BLD)/test_pci_devfs.o \
		$(TEST_BLD)/vfs_production.o \
		$(TEST_BLD)/dcache_production.o \
		$(TEST_BLD)/ext2_production.o \
		$(TEST_BLD)/fat_production.o \
		$(TEST_BLD)/tmpfs_production.o \
		$(TEST_BLD)/devfs_vfs_production.o \
		$(TEST_BLD)/pci_core_fs_production.o \
		$(TEST_BLD)/pci_bar_fs_production.o \
		$(TEST_BLD)/pci_devfs_production.o \
		$(TEST_BLD)/serial_sink_stub.o \
		$(TEST_BLD)/rwlock.o \
		$(LIBC_OBJS) $(MOCK_OBJS)
	$(HOST_CC) -Wl,--gc-sections -o $@ $^

# ── ext2 block-mapping test (direct / single- / double-indirect) ──
#
# Production link group for FS hosttests (consumed by generated rules in
# mk/generated/test-link-rules.mk for entries with `link: fs-prod`).
LINK_CFLAGS_fs-prod = $(VFS_HOST_CFLAGS)
LINK_LDFLAGS_fs-prod = -Wl,--gc-sections
LINK_GROUP_fs-prod := \
	$(TEST_BLD)/vfs_production.o \
	$(TEST_BLD)/dcache_production.o \
	$(TEST_BLD)/ext2_production.o \
	$(TEST_BLD)/serial_sink_stub.o \
	$(TEST_BLD)/rwlock.o \
	$(LIBC_OBJS) $(MOCK_OBJS)

# Full VFS + ext2 + blockdev + bcache chain (no stubbed block_device_read/write).
LINK_CFLAGS_ext2-bcache = $(VFS_HOST_CFLAGS) -I$(TEST_MOCK)
LINK_LDFLAGS_ext2-bcache = -Wl,--gc-sections
LINK_GROUP_ext2-bcache := \
	$(TEST_BLD)/vfs_production.o \
	$(TEST_BLD)/dcache_production.o \
	$(TEST_BLD)/ext2_production.o \
	$(TEST_BLD)/blockdev_production.o \
	$(TEST_BLD)/bcache_production.o \
	$(TEST_BLD)/bcache_wait.o \
	$(TEST_BLD)/arch6_bcache_runtime.o \
	$(TEST_BLD)/serial_sink_stub.o \
	$(TEST_BLD)/rwlock.o \
	$(LIBC_OBJS) $(MOCK_OBJS)

# VER-2 crash-consistency simulator + pure-C ext2 checker (extends ext2-bcache)
$(TEST_BLD)/crash_disk.o: $(TEST_MOCK)/crash_disk.c $(TEST_MOCK)/crash_disk.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(LINK_CFLAGS_ext2-bcache) -c $< -o $@

$(TEST_BLD)/ext2_fsck_checker.o: $(TEST_MOCK)/ext2_fsck_checker.c $(TEST_MOCK)/ext2_fsck_checker.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(LINK_CFLAGS_ext2-bcache) -c $< -o $@

LINK_CFLAGS_ext2-crash = $(LINK_CFLAGS_ext2-bcache)
LINK_LDFLAGS_ext2-crash = $(LINK_LDFLAGS_ext2-bcache)
LINK_GROUP_ext2-crash := \
	$(LINK_GROUP_ext2-bcache) \
	$(TEST_BLD)/crash_disk.o \
	$(TEST_BLD)/ext2_fsck_checker.o

.PHONY: test-ext2-bmap
test-ext2-bmap: $(TEST_BLD)/test_ext2_bmap.elf
	$<

# ── BOOT-3 mounts & terminal host tests ───────────────────────────


$(TEST_BLD)/boot3_fs_boot_production.o: $(TESTS_DIR)/kernel/fs/boot.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT3_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/boot3_test_mounts.o: $(TEST_CASES)/test_boot_failure_mounts.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT3_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_boot_failure_mounts.elf: \
		$(TEST_BLD)/boot3_test_mounts.o \
		$(TEST_BLD)/boot3_fs_boot_production.o
	$(HOST_CC) -o $@ $^

.PHONY: test_boot_failure_mounts
test_boot_failure_mounts: $(TEST_BLD)/test_boot_failure_mounts.elf
	$<

$(TEST_BLD)/boot3_tty_boot_production.o: $(TESTS_DIR)/kernel/tty/boot.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT3_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/boot3_pty_production.o: $(TESTS_DIR)/kernel/tty/pty.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(PTY_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_boot_failure_terminal.o: $(TEST_CASES)/test_boot_failure_terminal.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT3_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_boot_failure_terminal.elf: \
		$(TEST_BLD)/test_boot_failure_terminal.o \
		$(TEST_BLD)/boot3_tty_boot_production.o \
		$(TEST_BLD)/boot3_pty_production.o
	$(HOST_CC) -Wl,--gc-sections -lpthread -o $@ $^

.PHONY: test_boot_failure_terminal
test_boot_failure_terminal: $(TEST_BLD)/test_boot_failure_terminal.elf
	$<

# BOOT-5 Task 1: VFS bootstrap end contract test


$(TEST_BLD)/test_boot_services_vfs.o: $(TEST_CASES)/test_boot_services_vfs.c \
		$(TESTS_DIR)/kernel/include/fs/vfs.h \
		$(TEST_MOCK)/vfs_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(VFS_HOST_CFLAGS) $(FRAMEWORK_INC) -c $< -o $@

$(TEST_BLD)/test_boot_services_vfs.elf: \
		$(TEST_BLD)/test_boot_services_vfs.o \
		$(TEST_BLD)/vfs_production.o \
		$(TEST_BLD)/dcache_production.o \
		$(TEST_BLD)/ext2_production.o \
		$(TEST_BLD)/fat_production.o \
		$(TEST_BLD)/tmpfs_production.o \
		$(TEST_BLD)/devfs_vfs_production.o \
		$(TEST_BLD)/serial_sink_stub.o \
		$(TEST_BLD)/rwlock.o \
		$(TEST_BLD)/boot3_exec_production.o \
		$(TEST_BLD)/boot3_user_stack_build_production.o \
		$(TEST_BLD)/boot3_aslr_production.o \
		$(TEST_BLD)/boot3_common_aslr_production.o \
		$(TEST_BLD)/cpumask_production.o \
		$(LIBC_OBJS) $(MOCK_OBJS)
	$(HOST_CC) -Wl,--gc-sections -Wl,--wrap=vfs_lookup -lpthread -o $@ $^

.PHONY: test_boot_services_vfs
test_boot_services_vfs: $(TEST_BLD)/test_boot_services_vfs.elf
	$<

# GPT metadata / boot device selection
GPT_BOOTDEV_HOST_CFLAGS := $(HOST_CFLAGS) -D_GNU_SOURCE -I$(TEST_MOCK) \
    $(FRAMEWORK_INC) $(LIBC_INC) $(KERNEL_INC) \
    -include $(TEST_MOCK)/arch9/boot_runtime.h -DOS01_HOST_TEST

$(TEST_BLD)/gpt_bootdev_production.o: $(TESTS_DIR)/kernel/fs/gpt.c \
		$(TESTS_DIR)/kernel/include/fs/gpt.h \
		$(TESTS_DIR)/kernel/include/block/blockdev.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(GPT_BOOTDEV_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/gpt_bootdev_fs_boot.o: $(TESTS_DIR)/kernel/fs/boot.c \
		$(TESTS_DIR)/kernel/include/fs/boot.h \
		$(TESTS_DIR)/kernel/include/fs/gpt.h \
		$(TESTS_DIR)/shared/include/core/bootinfo.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(GPT_BOOTDEV_HOST_CFLAGS) -c $< -o $@

LINK_CFLAGS_gpt-bootdev = $(GPT_BOOTDEV_HOST_CFLAGS)
LINK_GROUP_gpt-bootdev := $(TEST_BLD)/gpt_bootdev_production.o \
    $(TEST_BLD)/gpt_bootdev_fs_boot.o $(LIBC_OBJS)

.PHONY: test-gpt-bootdev
test-gpt-bootdev: $(TEST_BLD)/test_gpt_bootdev.elf
	$<

# FAT32 atomic file-over-file rename (ospkg Phase 0)
LINK_CFLAGS_fat32-atomic-rename = $(VFS_HOST_CFLAGS) -I$(TEST_MOCK) $(FRAMEWORK_INC)
LINK_GROUP_fat32-atomic-rename := \
		$(TEST_BLD)/vfs_production.o \
		$(TEST_BLD)/dcache_production.o \
		$(TEST_BLD)/ext2_production.o \
		$(TEST_BLD)/fat_production.o \
		$(TEST_BLD)/tmpfs_production.o \
		$(TEST_BLD)/devfs_vfs_production.o \
		$(TEST_BLD)/serial_sink_stub.o \
		$(TEST_BLD)/rwlock.o \
		$(LIBC_OBJS) $(MOCK_OBJS)
LINK_LDFLAGS_fat32-atomic-rename = -Wl,--gc-sections

# POSIX advisory byte-range record locking (fcntl F_GETLK/F_SETLK/F_SETLKW)
$(TEST_BLD)/flock_production.o: $(TESTS_DIR)/kernel/fs/flock.c \
		$(TESTS_DIR)/kernel/include/fs/flock.h \
		$(TEST_MOCK)/fd_install_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(UNIX_SOCKET_HOST_CFLAGS) -c $< -o $@

LINK_CFLAGS_fcntl-lock := $(UNIX_SOCKET_HOST_CFLAGS)
LINK_LDFLAGS_fcntl-lock := -Wl,--gc-sections
LINK_GROUP_fcntl-lock := \
	$(TEST_BLD)/flock_production.o \
	$(TEST_BLD)/fd_install_file_production.o \
	$(TEST_BLD)/fd_install_wait_production.o \
	$(TEST_BLD)/fd_install_stubs.o \
	$(TEST_BLD)/sched_resource_production.o \
	$(VFS_APPEND_LINK_STUB_OBJ)

# Aggregated Unix socket + fcntl record lock suite (@os01-test link: fs-ipc-suite)
LINK_CFLAGS_fs-ipc-suite = $(UNIX_SOCKET_HOST_CFLAGS)
LINK_LDFLAGS_fs-ipc-suite := -Wl,--gc-sections
LINK_GROUP_fs-ipc-suite := \
	$(TEST_BLD)/flock_production.o \
	$(LINK_GROUP_unix-socket)
