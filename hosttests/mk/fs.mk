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

# Aggregated VFS atomic append & memfd seals suite (14 cases)
LINK_CFLAGS_fs-memfd-append-suite = $(APPEND_HOST_CFLAGS) $(FRAMEWORK_INC)
LINK_LDFLAGS_fs-memfd-append-suite = -Wl,--gc-sections
LINK_GROUP_fs-memfd-append-suite := \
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

.PHONY: test-vfs-append test-memfd-seals
test-vfs-append test-memfd-seals: $(TEST_BLD)/test_fs_memfd_append_suite.elf
	$<

# Aggregated basic VFS, FAT32 & ELF validate suite
LINK_CFLAGS_fs-basic-suite = $(HOST_CFLAGS) $(FRAMEWORK_INC) $(KERNEL_INC) $(LIBC_INC)
LINK_GROUP_fs-basic-suite := $(TEST_BLD)/canon.o $(LIBC_OBJS) $(MOCK_OBJS)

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


# test_vfs_devfs_suite — generated via link: metadata (see mk/generated/test-link-rules.mk)
LINK_CFLAGS_vfs-devfs-suite = $(VFS_HOST_CFLAGS)
LINK_GROUP_vfs-devfs-suite = $(TEST_BLD)/vfs_production.o $(TEST_BLD)/dcache_production.o $(TEST_BLD)/ext2_production.o $(TEST_BLD)/fat_production.o $(TEST_BLD)/tmpfs_production.o $(TEST_BLD)/devfs_vfs_production.o $(TEST_BLD)/serial_sink_stub.o $(TEST_BLD)/rwlock.o $(LIBC_OBJS) $(MOCK_OBJS)
LINK_LDFLAGS_vfs-devfs-suite = -Wl,--gc-sections -Wl,--wrap=kmalloc

# test_blk_ioctl — devfs + vfs + blockdev + bcache + gpt
LINK_CFLAGS_blk-ioctl = $(VFS_HOST_CFLAGS)
LINK_GROUP_blk-ioctl = $(TEST_BLD)/vfs_production.o $(TEST_BLD)/dcache_production.o $(TEST_BLD)/tmpfs_production.o $(TEST_BLD)/devfs_vfs_production.o $(TEST_BLD)/blockdev_production.o $(TEST_BLD)/gpt_bootdev_production.o $(TEST_BLD)/serial_sink_stub.o $(TEST_BLD)/rwlock.o $(LIBC_OBJS) $(MOCK_OBJS)
LINK_LDFLAGS_blk-ioctl = -Wl,--gc-sections


# ELF layout validator
ELF_LAYOUT_HOST_CFLAGS := $(HOST_CFLAGS) $(FRAMEWORK_INC) $(LIBC_INC) \
                          $(KERNEL_INC)

$(TEST_BLD)/elf_layout.o: $(TESTS_DIR)/kernel/fs/elf_layout.c \
		$(TESTS_DIR)/kernel/include/fs/elf.h \
		$(TESTS_DIR)/kernel/include/fs/elf_layout.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(ELF_LAYOUT_HOST_CFLAGS) -c $< -o $@


# test_elf_layout — generated via link: metadata (see mk/generated/test-link-rules.mk)
LINK_CFLAGS_elf-layout = $(ELF_LAYOUT_HOST_CFLAGS)
LINK_GROUP_elf-layout = $(TEST_BLD)/elf_layout.o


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


# test_elf_load_4k — generated via link: metadata (see mk/generated/test-link-rules.mk)
LINK_CFLAGS_elf-load-4k = $(ELF_LOAD_HOST_CFLAGS)
LINK_GROUP_elf-load-4k = $(TEST_BLD)/elf_load_production.o $(TEST_BLD)/elf_load_common_production.o $(TEST_BLD)/elf_pie_production.o $(TEST_BLD)/elf_pie_common_production.o $(TEST_BLD)/elf_load_aslr_production.o $(TEST_BLD)/elf_load_common_aslr_production.o $(TEST_BLD)/elf_load_stubs.o $(TEST_BLD)/elf_load_vm_area.o $(TEST_BLD)/elf_layout.o $(TEST_BLD)/user_resident_production.o $(MOCK_OBJS)


# Canon line discipline test
$(TEST_BLD)/canon.o: $(TESTS_DIR)/kernel/tty/canon.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(FRAMEWORK_INC) $(LIBC_INC) $(KERNEL_INC) -c $< -o $@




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

# BSD kqueue/kevent host test link group (link: kqueue).
$(TEST_BLD)/kqueue_production.o: $(TESTS_DIR)/kernel/fs/kqueue.c \
		$(TESTS_DIR)/kernel/include/fs/kqueue.h \
		$(TESTS_DIR)/kernel/include/uapi/event.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(POLL_HOST_CFLAGS) -c $< -o $@

LINK_CFLAGS_kqueue = $(POLL_HOST_CFLAGS)
LINK_LDFLAGS_kqueue = -Wl,--gc-sections
LINK_GROUP_kqueue := $(TEST_BLD)/kqueue_production.o $(POLL_PRODUCTION_OBJS)


# Aggregated fs poll suite (link: poll-suite).  test_poll_suite.c merges
# test_poll_requested / test_poll_waitqueue_handshake / test_poll_capacity /
# test_devfs_input_dispatch (47 cases).  All four groups shared the same
# build config (POLL_HOST_CFLAGS + POLL_PRODUCTION_OBJS) but defined
# conflicting mocks for the production symbols; the suite carries one
# parameterized mock layer whose semantics each group's setup selects
# (kmalloc tracking/failure injection, wait-queue and schedule modes).
LINK_CFLAGS_poll-suite = $(POLL_HOST_CFLAGS)
LINK_GROUP_poll-suite = $(POLL_PRODUCTION_OBJS)
LINK_LDFLAGS_poll-suite = -Wl,--gc-sections


# ── ARCH-10 Task 7: the NOFILE=64 build of the SAME poll code ──
#
# The default build caps a poll() call at the compile-time descriptor
# capacity (16); a task with a raised soft limit must still be able to
# poll more descriptors.  This is a REAL SECOND BUILD of the poll
# suite source with -DOS01_NOFILE_CAPACITY=64: every layout
# consumer (the production objects, the suite TU and the NOFILE
# soft-limit stub) is compiled into a SEPARATE object directory, so the
# 16-layout objects are never mixed with the 64-layout ones.  The stub
# reports the capacity of ITS OWN build, so the 64 build's soft limit
# really is 64.  Every capacity expectation in test_poll_suite.c is
# derived from CAPACITY, so the same source asserts the same contract
# in both layouts; the nofile64-specific admission case compiles in
# only at CAPACITY >= 64.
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

$(POLL64_BLD)/test_poll_suite.o: $(TEST_CASES)/test_poll_suite.c
	@mkdir -p $(POLL64_BLD)
	$(HOST_CC) $(POLL64_HOST_CFLAGS) -c $< -o $@

$(POLL64_BLD)/test_poll_nofile64.elf: $(POLL64_BLD)/test_poll_suite.o $(POLL64_PRODUCTION_OBJS)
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


# test_pty_winsize — generated via link: metadata (see mk/generated/test-link-rules.mk)
LINK_CFLAGS_pty-winsize = $(PTY_HOST_CFLAGS)
LINK_GROUP_pty-winsize = $(TEST_BLD)/pty_production.o $(TEST_BLD)/pty_file_production.o $(NOFILE_SOFT_STUB_OBJ) $(VFS_APPEND_LINK_STUB_OBJ)
LINK_LDFLAGS_pty-winsize = -Wl,--gc-sections -lpthread


.PHONY: test-pty-winsize
test-pty-winsize: $(TEST_BLD)/test_pty_winsize.elf
	$<

# TTY/PTY job control host unit tests (private objects isolated from pty-winsize)
$(TEST_BLD)/tty_jobctl_tty_production.o: $(TESTS_DIR)/kernel/tty/tty.c \
		$(TEST_MOCK)/pty_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(PTY_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/tty_jobctl_pty_production.o: $(TESTS_DIR)/kernel/tty/pty.c \
		$(TEST_MOCK)/pty_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(PTY_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/tty_jobctl_file_production.o: $(TESTS_DIR)/kernel/fs/file.c \
		$(TEST_MOCK)/pty_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(PTY_HOST_CFLAGS) -c $< -o $@

LINK_CFLAGS_tty-job-control = $(PTY_HOST_CFLAGS)
LINK_GROUP_tty-job-control = $(TEST_BLD)/tty_jobctl_tty_production.o $(TEST_BLD)/tty_jobctl_pty_production.o $(TEST_BLD)/tty_jobctl_file_production.o $(TEST_BLD)/canon.o $(NOFILE_SOFT_STUB_OBJ) $(VFS_APPEND_LINK_STUB_OBJ)
LINK_LDFLAGS_tty-job-control = -Wl,--gc-sections

# devfs input dispatch — merged into test_poll_suite (GUI-2 legacy
# alias kept: CASE=devfs-input now runs the whole poll suite binary).
.PHONY: test-gui-devfs-input
test-gui-devfs-input: $(TEST_BLD)/test_poll_suite.elf
	python3 $(TESTS_DIR)/qemutests/run_hosttests.py \
	    --build-dir $(BUILD_DIR) --profile $(PROFILE) \
	    --timeout $(HOST_TEST_TIMEOUT) \
	    $<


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


# test_nofile_limits — generated via link: metadata (see mk/generated/test-link-rules.mk)
LINK_CFLAGS_nofile-limits = $(FD_INSTALL_HOST_CFLAGS) -D'errno=(*__errno_location())' -include $(TEST_INC)/gfx_client_errno.h
LINK_GROUP_nofile-limits = $(VFS_APPEND_LINK_STUB_OBJ) $(TEST_BLD)/fd_install_file_production.o $(TEST_BLD)/fd_install_socket_production.o $(TEST_BLD)/fd_install_pty_production.o $(TEST_BLD)/fd_install_wait_production.o $(TEST_BLD)/fd_install_stubs.o $(TEST_BLD)/sched_resource_production.o $(TEST_BLD)/sys_resource_production.o $(TEST_BLD)/libc_resource_production.o $(TEST_BLD)/sched_pledge_production.o $(TEST_BLD)/syscall_dispatch_production.o $(TEST_BLD)/compat_dispatch_production.o $(TEST_BLD)/compat_table_x86_64_production.o $(TEST_BLD)/compat_proc_production.o $(TEST_BLD)/compat_fs_production.o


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


# test_pci_devfs — generated via link: metadata (see mk/generated/test-link-rules.mk)
LINK_CFLAGS_pci-devfs = $(VFS_HOST_CFLAGS)
LINK_GROUP_pci-devfs = $(TEST_BLD)/vfs_production.o $(TEST_BLD)/dcache_production.o $(TEST_BLD)/ext2_production.o $(TEST_BLD)/fat_production.o $(TEST_BLD)/tmpfs_production.o $(TEST_BLD)/devfs_vfs_production.o $(TEST_BLD)/pci_core_fs_production.o $(TEST_BLD)/pci_bar_fs_production.o $(TEST_BLD)/pci_devfs_production.o $(TEST_BLD)/serial_sink_stub.o $(TEST_BLD)/rwlock.o $(LIBC_OBJS) $(MOCK_OBJS)
LINK_LDFLAGS_pci-devfs = -Wl,--gc-sections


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

$(TEST_BLD)/ext2_offline.o: $(TEST_MOCK)/ext2_offline.c $(TEST_MOCK)/ext2_offline.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) -c $< -o $@

LINK_CFLAGS_ext2-crash = $(LINK_CFLAGS_ext2-bcache)
LINK_LDFLAGS_ext2-crash = $(LINK_LDFLAGS_ext2-bcache)
LINK_GROUP_ext2-crash := \
	$(LINK_GROUP_ext2-bcache) \
	$(TEST_BLD)/crash_disk.o \
	$(TEST_BLD)/ext2_fsck_checker.o \
	$(TEST_BLD)/ext2_offline.o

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


# test_boot_failure_terminal — generated via link: metadata (see mk/generated/test-link-rules.mk)
LINK_CFLAGS_boot-failure-terminal = $(BOOT3_HOST_CFLAGS)
LINK_GROUP_boot-failure-terminal = $(TEST_BLD)/boot3_tty_boot_production.o $(TEST_BLD)/pty_production.o
LINK_LDFLAGS_boot-failure-terminal = -Wl,--gc-sections -lpthread


.PHONY: test_boot_failure_terminal
test_boot_failure_terminal: $(TEST_BLD)/test_boot_failure_terminal.elf
	$<

# BOOT-5 Task 1: VFS bootstrap end contract test



# test_boot_services_vfs — generated via link: metadata (see mk/generated/test-link-rules.mk)
LINK_CFLAGS_boot-services-vfs = $(VFS_HOST_CFLAGS)
LINK_GROUP_boot-services-vfs = $(TEST_BLD)/vfs_production.o $(TEST_BLD)/dcache_production.o $(TEST_BLD)/ext2_production.o $(TEST_BLD)/fat_production.o $(TEST_BLD)/tmpfs_production.o $(TEST_BLD)/devfs_vfs_production.o $(TEST_BLD)/serial_sink_stub.o $(TEST_BLD)/rwlock.o $(TEST_BLD)/boot3_exec_production.o $(TEST_BLD)/boot3_user_stack_build_production.o $(TEST_BLD)/boot3_aslr_production.o $(TEST_BLD)/boot3_common_aslr_production.o $(TEST_BLD)/cpumask_production.o $(LIBC_OBJS) $(MOCK_OBJS)
LINK_LDFLAGS_boot-services-vfs = -Wl,--gc-sections -Wl,--wrap=vfs_lookup -lpthread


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

# POSIX advisory byte-range record locking (fcntl F_GETLK/F_SETLK/F_SETLKW)
$(TEST_BLD)/flock_production.o: $(TESTS_DIR)/kernel/fs/flock.c \
		$(TESTS_DIR)/kernel/include/fs/flock.h \
		$(TEST_MOCK)/fd_install_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(UNIX_SOCKET_HOST_CFLAGS) -c $< -o $@


# Aggregated Unix socket + fcntl record lock suite (@os01-test link: fs-ipc-suite)
LINK_CFLAGS_fs-ipc-suite = $(UNIX_SOCKET_HOST_CFLAGS)
LINK_LDFLAGS_fs-ipc-suite := -Wl,--gc-sections
LINK_GROUP_fs-ipc-suite := \
	$(TEST_BLD)/flock_production.o \
	$(TEST_BLD)/unix_socket_production.o \
	$(TEST_BLD)/unix_poll_production.o \
	$(TEST_BLD)/fd_install_file_production.o \
	$(TEST_BLD)/fd_install_socket_production.o \
	$(TEST_BLD)/fd_install_pty_production.o \
	$(TEST_BLD)/fd_install_wait_production.o \
	$(VFS_APPEND_LINK_STUB_OBJ) \
	$(TEST_BLD)/sched_resource_production.o \
	$(TEST_BLD)/fd_install_stubs.o

# Kernel log ring buffer (bugreport Phase 1)
KLOG_RING_HOST_CFLAGS := $(HOST_CFLAGS) -DOS01_HOST_TEST -D__SPINLOCK_H__ -include $(TEST_MOCK)/test_platform.h $(KERNEL_INC)
$(TEST_BLD)/klog_ring_production.o: $(TESTS_DIR)/kernel/log/klog_ring.c $(TESTS_DIR)/kernel/include/log/klog_ring.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(KLOG_RING_HOST_CFLAGS) -c $< -o $@

LINK_CFLAGS_klog-ring = $(KLOG_RING_HOST_CFLAGS)
LINK_GROUP_klog-ring = $(TEST_BLD)/klog_ring_production.o

# Userland bugreport pure-logic host tests (Phase 3)
BUGREPORT_HOST_CFLAGS := $(HOST_CFLAGS) -DOS01_HOST_TEST -I$(TESTS_DIR)/user/bugreport
$(TEST_BLD)/bugreport_config.o: $(TESTS_DIR)/user/bugreport/config.c $(TESTS_DIR)/user/bugreport/bugreport.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BUGREPORT_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/bugreport_tar.o: $(TESTS_DIR)/user/bugreport/tar.c $(TESTS_DIR)/user/bugreport/bugreport.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BUGREPORT_HOST_CFLAGS) -c $< -o $@

LINK_CFLAGS_bugreport-logic = $(BUGREPORT_HOST_CFLAGS)
LINK_GROUP_bugreport-logic = $(TEST_BLD)/bugreport_config.o $(TEST_BLD)/bugreport_tar.o

# Per-CPU event trace (OSREF-5 ①).  The cases drive the REAL
# kernel/trace/event.c ring protocol; the deterministic pause points exist
# only in the host-test build of that object.
#
# The case TU is a glibc/pthread program: it gets only the kernel include
# path (as in Task 1), never $(LIBC_INC) — libc/include shadows assert.h,
# pthread.h, sched.h ... with the OS01 copies, which hangs the gate
# handshake.  The production object and the per-CPU runtime object carry
# the full kernel headers; the production object alone gets OS01_CONC_TEST,
# so arch/irq.h routes arch_local_irq_save/restore to the det_sched_irq_*
# doubles the case defines, and mock/event_trace/arch/percpu.h replaces
# the %gs:0 read.
EVENT_TRACE_HOST_CFLAGS := $(HOST_CFLAGS) -DCONFIG_KERNEL_EVENT_TRACE=1 -pthread \
    -I$(TEST_MOCK)/event_trace $(KERNEL_INC)
EVENT_TRACE_KERNEL_CFLAGS := $(EVENT_TRACE_HOST_CFLAGS) $(LIBC_INC)

$(TEST_BLD)/event_trace_production.o: $(TESTS_DIR)/kernel/trace/event.c \
		$(TESTS_DIR)/kernel/include/trace/event.h $(TEST_MOCK)/event_trace/arch/percpu.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(EVENT_TRACE_KERNEL_CFLAGS) -DOS01_CONC_TEST=1 -c $< -o $@

$(TEST_BLD)/event_trace_export.o: $(TESTS_DIR)/kernel/trace/export.c \
		$(TESTS_DIR)/kernel/include/trace/export.h $(TESTS_DIR)/kernel/include/trace/event.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(EVENT_TRACE_KERNEL_CFLAGS) -c $< -o $@

$(TEST_BLD)/event_trace_runtime.o: $(TEST_MOCK)/event_trace/runtime.c \
		$(TEST_MOCK)/event_trace/runtime.h $(TEST_MOCK)/event_trace/arch/percpu.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(EVENT_TRACE_KERNEL_CFLAGS) -c $< -o $@

# The REAL procfs (directory, file hooks) with tracing enabled, compiled on
# the full kernel headers; the link keeps only what the cases reach.  The
# per-process readdir is intercepted through --wrap so the case can read the
# start index the root readdir hands it.  The pure formatter TU is built
# here under its own object name on purpose: naming monitor.mk's object
# would add monitor.mk to the rule-file closure of every fs.mk test.
EVENT_TRACE_PROCFS_CFLAGS := $(EVENT_TRACE_KERNEL_CFLAGS) -ffunction-sections -fdata-sections \
    -Wno-unused-function -I$(TEST_MOCK)/include

$(TEST_BLD)/event_trace_procfs.o: $(TESTS_DIR)/kernel/fs/procfs.c \
		$(TESTS_DIR)/kernel/include/fs/procfs.h $(TESTS_DIR)/kernel/include/trace/export.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(EVENT_TRACE_PROCFS_CFLAGS) -c $< -o $@

$(TEST_BLD)/event_trace_procfs_snap.o: $(TESTS_DIR)/kernel/fs/procfs_snap.c \
		$(TESTS_DIR)/kernel/include/fs/procfs.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(EVENT_TRACE_PROCFS_CFLAGS) -c $< -o $@

$(TEST_BLD)/event_trace_procfs_fmt.o: $(TESTS_DIR)/kernel/fs/procfs_fmt.c \
		$(TESTS_DIR)/kernel/include/fs/procfs_fmt.h $(TESTS_DIR)/kernel/include/arch/thermal.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(EVENT_TRACE_PROCFS_CFLAGS) -c $< -o $@

$(TEST_BLD)/event_trace_procfs_runtime.o: $(TEST_MOCK)/event_trace/procfs_runtime.c \
		$(TEST_MOCK)/event_trace/procfs_runtime.h $(TEST_MOCK)/event_trace/arch/percpu.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(EVENT_TRACE_PROCFS_CFLAGS) -c $< -o $@

# test_event_trace — generated via link: metadata (see mk/generated/test-link-rules.mk)
LINK_CFLAGS_event-trace = $(EVENT_TRACE_HOST_CFLAGS)
LINK_LDFLAGS_event-trace = -pthread -Wl,--gc-sections -Wl,--wrap=snprintf -Wl,--wrap=procfs_readdir_tasks
LINK_GROUP_event-trace = $(TEST_BLD)/event_trace_production.o $(TEST_BLD)/event_trace_export.o \
    $(TEST_BLD)/event_trace_runtime.o $(TEST_BLD)/event_trace_procfs.o \
    $(TEST_BLD)/event_trace_procfs_snap.o $(TEST_BLD)/event_trace_procfs_runtime.o \
    $(TEST_BLD)/event_trace_procfs_fmt.o

# diskfmt pure C library objects for test_diskfmt
$(TEST_BLD)/diskfmt_gpt.o: $(TESTS_DIR)/user/diskfmt/gpt_fmt.c $(TESTS_DIR)/user/diskfmt/gpt_fmt.h $(TESTS_DIR)/user/diskfmt/diskfmt_io.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) -I$(TESTS_DIR)/user/diskfmt -c $< -o $@

$(TEST_BLD)/diskfmt_fat32.o: $(TESTS_DIR)/user/diskfmt/fat32_fmt.c $(TESTS_DIR)/user/diskfmt/fat32_fmt.h $(TESTS_DIR)/user/diskfmt/diskfmt_io.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) -I$(TESTS_DIR)/user/diskfmt -c $< -o $@

$(TEST_BLD)/diskfmt_ext2.o: $(TESTS_DIR)/user/diskfmt/ext2_fmt.c $(TESTS_DIR)/user/diskfmt/ext2_fmt.h $(TESTS_DIR)/user/diskfmt/diskfmt_io.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) -I$(TESTS_DIR)/user/diskfmt -c $< -o $@

$(TEST_BLD)/diskfmt_host_io.o: $(TEST_MOCK)/diskfmt_host_io.c $(TEST_MOCK)/diskfmt_host_io.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) -I$(TEST_MOCK) -c $< -o $@

LINK_CFLAGS_diskfmt = $(VFS_HOST_CFLAGS) -I$(TESTS_DIR)/user/diskfmt -I$(TEST_MOCK)
LINK_LDFLAGS_diskfmt = -Wl,--gc-sections
LINK_GROUP_diskfmt = $(TEST_BLD)/vfs_production.o $(TEST_BLD)/dcache_production.o \
    $(TEST_BLD)/ext2_production.o $(TEST_BLD)/fat_production.o \
    $(TEST_BLD)/tmpfs_production.o $(TEST_BLD)/devfs_vfs_production.o \
    $(TEST_BLD)/blockdev_production.o $(TEST_BLD)/gpt_bootdev_production.o \
    $(TEST_BLD)/diskfmt_gpt.o $(TEST_BLD)/diskfmt_fat32.o $(TEST_BLD)/diskfmt_ext2.o \
    $(TEST_BLD)/diskfmt_host_io.o \
    $(TEST_BLD)/serial_sink_stub.o $(TEST_BLD)/rwlock.o \
    $(TEST_LIBC_CORE_OBJS) $(TEST_BLD)/mock_kernel.o

# os01-install host-testable library objects for test_os01_install
OS01_INSTALL_HOST_GEN_H := $(TEST_BLD)/os01_install/image_sets_gen.h
$(OS01_INSTALL_HOST_GEN_H): $(TESTS_DIR)/scripts/gen_install_profiles.py \
		$(TESTS_DIR)/config/image-sets/base.json \
		$(TESTS_DIR)/config/image-sets/ssh.json \
		$(TESTS_DIR)/config/image-sets/desktop.json \
		$(TESTS_DIR)/config/image-sets/compat.json
	@mkdir -p $(dir $@)
	python3 $(TESTS_DIR)/scripts/gen_install_profiles.py \
		--sets-dir $(TESTS_DIR)/config/image-sets \
		--output $@

$(TEST_BLD)/os01_install_boot_copy.o: $(TESTS_DIR)/user/os01_install/boot_copy.c $(TESTS_DIR)/user/os01_install/os01_install.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) -I$(TESTS_DIR)/user/os01_install -c $< -o $@

$(TEST_BLD)/os01_install_live_clone.o: $(TESTS_DIR)/user/os01_install/live_clone.c $(TESTS_DIR)/user/os01_install/os01_install.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) -I$(TESTS_DIR)/user/os01_install -c $< -o $@

LINK_CFLAGS_os01-install = -I$(TESTS_DIR)/user/os01_install -I$(TEST_BLD)/os01_install
LINK_LDFLAGS_os01-install =
LINK_GROUP_os01-install = $(TEST_BLD)/os01_install_boot_copy.o $(TEST_BLD)/os01_install_live_clone.o
$(TEST_BLD)/test_os01_install.o: $(OS01_INSTALL_HOST_GEN_H)
