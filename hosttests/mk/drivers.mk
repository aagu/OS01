# ── Drivers Subsystem Host Tests (spec §5) ───────────────────────



# PS/2 Mouse & Keyboard over i8042
I8042_HOST_CFLAGS := $(HOST_CFLAGS) $(KERNEL_INC) $(LIBC_INC) -I$(TEST_INC) \
    -D_ARCH_IO_H -D_ARCH_X86_64_PORT_IO_H -D_ARCH_SPINLOCK_H -D_ARCH_CPU_H \
    -include $(TEST_MOCK)/i8042_test_runtime.h

KBD_SHADOW_INC := -I$(TEST_MOCK)/kbd_include
KBD_HOST_CFLAGS := $(HOST_CFLAGS) $(KBD_SHADOW_INC) $(KERNEL_INC) \
    $(LIBC_INC) -I$(TEST_INC) \
    -DOS01_HOST_TEST -D_ARCH_IO_H -D_ARCH_X86_64_PORT_IO_H -D_ARCH_SPINLOCK_H -D_ARCH_CPU_H \
    -include $(TEST_MOCK)/i8042_test_runtime.h

$(TEST_BLD)/i8042_production.o: $(TESTS_DIR)/kernel/arch/x86_64/driver/i8042.c \
		$(TESTS_DIR)/kernel/include/driver/i8042.h \
		$(TEST_MOCK)/i8042_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(I8042_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/input_arbitrate_production.o: $(TESTS_DIR)/kernel/arch/x86_64/driver/input_arbitrate.c \
		$(TESTS_DIR)/kernel/include/driver/keyboard.h \
		$(TESTS_DIR)/kernel/include/driver/mouse.h \
		$(TESTS_DIR)/kernel/include/driver/xhci_hid.h \
		$(TEST_MOCK)/kbd_include/subsys/subsys.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(KBD_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/ps2_kbd_production.o: $(TESTS_DIR)/kernel/arch/x86_64/driver/ps2_kbd.c \
		$(TESTS_DIR)/kernel/include/driver/keyboard.h \
		$(TESTS_DIR)/kernel/include/driver/i8042.h \
		$(TEST_MOCK)/i8042_test_runtime.h \
		$(TEST_MOCK)/kbd_include/intr/interrupt.h \
		$(TEST_MOCK)/kbd_include/core/debug.h \
		$(TEST_MOCK)/kbd_include/subsys/subsys.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(KBD_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/keyboard_production.o: $(TESTS_DIR)/kernel/driver/keyboard.c \
		$(TESTS_DIR)/kernel/include/driver/keyboard.h \
		$(TESTS_DIR)/kernel/include/driver/i8042.h \
		$(TEST_MOCK)/i8042_test_runtime.h \
		$(TEST_MOCK)/kbd_include/tty/tty.h \
		$(TEST_MOCK)/kbd_include/fs/vfs.h \
		$(TEST_MOCK)/kbd_include/fs/poll.h \
		$(TEST_MOCK)/kbd_include/intr/interrupt.h \
		$(TEST_MOCK)/kbd_include/core/debug.h \
		$(TEST_MOCK)/kbd_include/percpu/percpu.h \
		$(TEST_MOCK)/kbd_include/subsys/subsys.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(KBD_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/input_ps2_production.o: $(TESTS_DIR)/kernel/driver/input_ps2.c \
		$(TESTS_DIR)/kernel/include/driver/input_ps2.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(KERNEL_INC) -c $< -o $@

$(TEST_BLD)/input_route_kbd_production.o: $(TESTS_DIR)/kernel/driver/input_route.c \
		$(TESTS_DIR)/kernel/include/driver/input_route.h \
		$(TESTS_DIR)/kernel/include/driver/input_ps2.h \
		$(TEST_MOCK)/kbd_include/fs/file.h \
		$(TEST_MOCK)/kbd_include/fs/poll.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(KBD_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_i8042_demux.o: $(TEST_CASES)/test_i8042_demux.c \
		$(TESTS_DIR)/kernel/include/driver/i8042.h \
		$(TESTS_DIR)/kernel/include/driver/keyboard.h \
		$(TEST_MOCK)/i8042_test_runtime.h \
		$(TEST_MOCK)/kbd_include/tty/tty.h \
		$(TEST_MOCK)/kbd_include/fs/poll.h \
		$(TEST_MOCK)/kbd_include/percpu/percpu.h \
		$(TEST_MOCK)/kbd_include/subsys/subsys.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(KBD_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_i8042_demux.elf: $(TEST_BLD)/test_i8042_demux.o \
		$(TEST_BLD)/i8042_production.o \
		$(TEST_BLD)/input_arbitrate_production.o \
		$(TEST_BLD)/ps2_kbd_production.o \
		$(TEST_BLD)/keyboard_production.o \
		$(TEST_BLD)/input_route_kbd_production.o \
		$(TEST_BLD)/input_ps2_production.o
	$(HOST_CC) -o $@ $^

.PHONY: test_i8042_demux
test_i8042_demux: $(TEST_BLD)/test_i8042_demux.elf
	$<

$(TEST_BLD)/mouse_proto_production.o: $(TESTS_DIR)/kernel/driver/mouse_proto.c $(TESTS_DIR)/kernel/include/driver/mouse_proto.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(KERNEL_INC) -c $< -o $@

$(TEST_BLD)/test_mouse_proto.o: $(TEST_CASES)/test_mouse_proto.c $(TESTS_DIR)/kernel/include/driver/mouse_proto.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(KERNEL_INC) -I$(TEST_INC) -c $< -o $@

$(TEST_BLD)/test_mouse_proto.elf: $(TEST_BLD)/test_mouse_proto.o $(TEST_BLD)/mouse_proto_production.o
	$(HOST_CC) -o $@ $^

.PHONY: test_mouse_proto
test_mouse_proto: $(TEST_BLD)/test_mouse_proto.elf
	$<

$(TEST_BLD)/ps2_mouse_production.o: $(TESTS_DIR)/kernel/arch/x86_64/driver/ps2_mouse.c $(TESTS_DIR)/kernel/include/driver/mouse.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(KBD_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/mouse_init_mouse_production.o: $(TESTS_DIR)/kernel/driver/mouse.c $(TESTS_DIR)/kernel/include/driver/mouse.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(KBD_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/mouse_init_route_production.o: $(TESTS_DIR)/kernel/driver/input_route.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(KBD_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/mouse_init_ps2_production.o: $(TESTS_DIR)/kernel/driver/input_ps2.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(KBD_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_mouse_init.o: $(TEST_CASES)/test_mouse_init.c $(TESTS_DIR)/kernel/include/driver/mouse.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(KBD_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_mouse_init.elf: $(TEST_BLD)/test_mouse_init.o \
		$(TEST_BLD)/ps2_mouse_production.o \
		$(TEST_BLD)/mouse_init_mouse_production.o \
		$(TEST_BLD)/mouse_init_route_production.o \
		$(TEST_BLD)/mouse_init_ps2_production.o
	$(HOST_CC) -o $@ $^

.PHONY: test_mouse_init
test_mouse_init: $(TEST_BLD)/test_mouse_init.elf
	$<

# ARCH-9 Phase A: Block device ops & partition wrapping
BLOCK_HOST_CFLAGS := $(HOST_CFLAGS) -I$(TEST_MOCK) $(FRAMEWORK_INC) $(LIBC_INC) $(KERNEL_INC) \
    -include $(TEST_MOCK)/arch9/block_runtime.h -DOS01_HOST_TEST

$(TEST_BLD)/blockdev_production.o: $(TESTS_DIR)/kernel/block/blockdev.c \
		$(TESTS_DIR)/kernel/include/block/blockdev.h \
		$(TEST_MOCK)/arch9/block_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BLOCK_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_block_device_ops.o: $(TEST_CASES)/test_block_device_ops.c \
		$(TESTS_DIR)/kernel/include/block/blockdev.h \
		$(TEST_MOCK)/arch9/block_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BLOCK_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_block_device_ops.elf: $(TEST_BLD)/test_block_device_ops.o $(TEST_BLD)/blockdev_production.o $(TEST_BLD)/bcache_production.o $(TEST_BLD)/bcache_wait.o $(TEST_BLD)/arch6_bcache_runtime.o $(LIBC_OBJS)
	$(HOST_CC) -o $@ $^

.PHONY: test-block
test-block: $(TEST_BLD)/test_block_device_ops.elf
	$<

# ARCH-6: block cache read core + deterministic wait harness.  The bcache
# objects and the production wait queue are compiled with the arch6 runtime
# (same spinlock_T/task_t layout across objects); the elf wraps
# wait_queue_arm/sleep so cases can inject completion windows.
# Note: no FRAMEWORK_INC here — test_platform.h would conflict with the
# arch6 runtime's spinlock_T/task_t substrate (mutex_runtime.h pattern).
BCACHE_HOST_CFLAGS := $(HOST_CFLAGS) -I$(TEST_MOCK) -I$(TEST_INC) $(LIBC_INC) $(KERNEL_INC) \
    -include $(TEST_MOCK)/arch6_bcache_runtime.h -DOS01_HOST_TEST

$(TEST_BLD)/bcache_production.o: $(TESTS_DIR)/kernel/block/bcache.c \
		$(TESTS_DIR)/kernel/include/block/bcache.h \
		$(TESTS_DIR)/kernel/include/block/blockdev.h \
		$(TEST_MOCK)/arch6_bcache_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BCACHE_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/bcache_wait.o: $(TESTS_DIR)/kernel/sync/wait.c \
		$(TEST_MOCK)/arch6_bcache_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BCACHE_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/arch6_bcache_runtime.o: $(TEST_MOCK)/arch6_bcache_runtime.c \
		$(TEST_MOCK)/arch6_bcache_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) -I$(TEST_MOCK) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/test_bcache.o: $(TEST_CASES)/test_bcache.c \
		$(TESTS_DIR)/kernel/include/block/bcache.h \
		$(TESTS_DIR)/kernel/include/block/blockdev.h \
		$(TEST_MOCK)/arch6_bcache_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BCACHE_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_bcache.elf: $(TEST_BLD)/test_bcache.o \
		$(TEST_BLD)/bcache_production.o \
		$(TEST_BLD)/bcache_wait.o \
		$(TEST_BLD)/arch6_bcache_runtime.o \
		$(TEST_BLD)/blockdev_production.o \
		$(LIBC_OBJS)
	$(HOST_CC) -Wl,--wrap=wait_queue_arm -Wl,--wrap=wait_queue_sleep -o $@ $^

.PHONY: test-bcache
test-bcache: $(TEST_BLD)/test_bcache.elf
	$<

# ARCH-9 Phase B: PCI driver model & enumeration
PCI_HOST_CFLAGS := $(HOST_CFLAGS) -D_GNU_SOURCE -I$(TEST_MOCK) $(FRAMEWORK_INC) $(LIBC_INC) $(KERNEL_INC) \
    -include $(TEST_MOCK)/arch9/pci_runtime.h -DOS01_HOST_TEST

$(TEST_BLD)/device_core_production.o: $(TESTS_DIR)/kernel/device/core.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(PCI_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/pci_core_production.o: $(TESTS_DIR)/kernel/bus/pci/core.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(PCI_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/pci_bar_production.o: $(TESTS_DIR)/kernel/bus/pci/bar.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(PCI_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/pci_match_production.o: $(TESTS_DIR)/kernel/bus/pci/match.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(PCI_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/pci_platform_production.o: $(TESTS_DIR)/kernel/bus/pci/platform.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(PCI_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/pci_bus_production.o: $(TESTS_DIR)/kernel/bus/pci/bus.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/platform_bus_production.o: $(TESTS_DIR)/kernel/bus/platform/core.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/usb_bus_production.o: $(TESTS_DIR)/kernel/bus/usb/core.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/virtio_bus_production.o: $(TESTS_DIR)/kernel/bus/virtio/core.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_pci_driver_model.o: $(TEST_CASES)/test_pci_driver_model.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(PCI_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_pci_driver_model.elf: $(TEST_BLD)/test_pci_driver_model.o \
    $(TEST_BLD)/device_core_production.o \
    $(TEST_BLD)/pci_bus_production.o \
    $(TEST_BLD)/pci_core_production.o \
    $(TEST_BLD)/pci_bar_production.o \
    $(TEST_BLD)/pci_match_production.o \
    $(TEST_BLD)/pci_platform_production.o \
    $(LIBC_OBJS)
	$(HOST_CC) -o $@ $^

.PHONY: test-pci
test-pci: $(TEST_BLD)/test_pci_driver_model.elf
	$<

# AArch64 Phase-1: 4 KiB ECAM config space, BAR & ranges translation
LINK_CFLAGS_pci-extended-config = $(PCI_HOST_CFLAGS)
LINK_GROUP_pci-extended-config := \
    $(TEST_BLD)/device_core_production.o \
    $(TEST_BLD)/pci_bus_production.o \
    $(TEST_BLD)/pci_core_production.o \
    $(TEST_BLD)/pci_bar_production.o \
    $(TEST_BLD)/pci_match_production.o \
    $(TEST_BLD)/pci_platform_production.o \
    $(TEST_BLD)/pci_msi_production.o \
    $(LIBC_OBJS)

.PHONY: test-pci-extended-config
test-pci-extended-config: $(TEST_BLD)/test_pci_extended_config.elf
	$<

# Cross-arch PCI MSI / MSI-X core host unit tests
$(TEST_BLD)/pci_msi_production.o: $(TESTS_DIR)/kernel/bus/pci/msi.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(PCI_HOST_CFLAGS) -c $< -o $@

LINK_CFLAGS_pci-msi-core = $(PCI_HOST_CFLAGS)
LINK_GROUP_pci-msi-core := \
    $(TEST_BLD)/device_core_production.o \
    $(TEST_BLD)/pci_bus_production.o \
    $(TEST_BLD)/pci_core_production.o \
    $(TEST_BLD)/pci_bar_production.o \
    $(TEST_BLD)/pci_match_production.o \
    $(TEST_BLD)/pci_platform_production.o \
    $(TEST_BLD)/pci_msi_production.o \
    $(LIBC_OBJS)

.PHONY: test-pci-msi-core
test-pci-msi-core: $(TEST_BLD)/test_pci_msi_core.elf
	$<

# ARCH-9 Phase B: x86 backend, resource access and IRQ preservation
BACKEND_HOST_CFLAGS := $(HOST_CFLAGS) -D_GNU_SOURCE -I$(TEST_MOCK) $(FRAMEWORK_INC) $(LIBC_INC) $(KERNEL_INC) \
    -include $(TEST_MOCK)/arch9/backend_runtime.h -DOS01_HOST_TEST

$(TEST_BLD)/x86_pci_production.o: $(TESTS_DIR)/kernel/arch/x86_64/bus/pci.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BACKEND_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/irq_production.o: $(TESTS_DIR)/kernel/intr/irq.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BACKEND_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_pci_backend_irq.o: $(TEST_CASES)/test_pci_backend_irq.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BACKEND_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_pci_backend_irq.elf: $(TEST_BLD)/test_pci_backend_irq.o \
    $(TEST_BLD)/x86_pci_production.o \
    $(TEST_BLD)/pci_bus_production.o \
    $(TEST_BLD)/pci_core_production.o \
    $(TEST_BLD)/pci_bar_production.o \
    $(TEST_BLD)/pci_match_production.o \
    $(TEST_BLD)/pci_platform_production.o \
    $(TEST_BLD)/device_core_production.o \
    $(TEST_BLD)/irq_production.o \
    $(LIBC_OBJS)
	$(HOST_CC) -lpthread -o $@ $^

.PHONY: test-backend
test-backend: $(TEST_BLD)/test_pci_backend_irq.elf
	$<

# ARCH-9 Phase B: AHCI lifecycle & driver model
AHCI_HOST_CFLAGS := $(HOST_CFLAGS) -D_GNU_SOURCE -I$(TEST_MOCK) $(FRAMEWORK_INC) $(LIBC_INC) $(KERNEL_INC) \
    -include $(TEST_MOCK)/arch9/ahci_runtime.h -DOS01_HOST_TEST

$(TEST_BLD)/ahci_lifecycle_production.o: $(TESTS_DIR)/kernel/driver/ahci_lifecycle.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(AHCI_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/ahci_production.o: $(TESTS_DIR)/kernel/driver/ahci.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(AHCI_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_ahci_lifecycle.o: $(TEST_CASES)/test_ahci_lifecycle.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(AHCI_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_ahci_lifecycle.elf: $(TEST_BLD)/test_ahci_lifecycle.o \
    $(TEST_BLD)/ahci_production.o \
    $(TEST_BLD)/ahci_lifecycle_production.o \
    $(TEST_BLD)/blockdev_production.o \
    $(TEST_BLD)/bcache_production.o \
    $(TEST_BLD)/bcache_wait.o \
    $(TEST_BLD)/arch6_bcache_runtime.o \
    $(TEST_BLD)/device_core_production.o \
    $(TEST_BLD)/pci_bus_production.o \
    $(TEST_BLD)/pci_core_production.o \
    $(TEST_BLD)/pci_bar_production.o \
    $(TEST_BLD)/pci_match_production.o \
    $(TEST_BLD)/pci_platform_production.o \
    $(LIBC_OBJS)
	$(HOST_CC) -o $@ $^

.PHONY: test-ahci
test-ahci: $(TEST_BLD)/test_ahci_lifecycle.elf
	$<

# ARCH-9 Phase B: Phase 6 device coordinator and root requirement
BOOT_HOST_CFLAGS := $(HOST_CFLAGS) -D_GNU_SOURCE -I$(TEST_MOCK) $(FRAMEWORK_INC) $(LIBC_INC) $(KERNEL_INC) \
    -include $(TEST_MOCK)/arch9/boot_runtime.h -DOS01_HOST_TEST

$(TEST_BLD)/device_boot_production.o: $(TESTS_DIR)/kernel/device/boot.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/fs_boot_production.o: $(TESTS_DIR)/kernel/fs/boot.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_device_boot.o: $(TEST_CASES)/test_device_boot.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_device_boot.elf: $(TEST_BLD)/test_device_boot.o \
    $(TEST_BLD)/device_boot_production.o \
    $(TEST_BLD)/pci_bus_production.o \
    $(TEST_BLD)/fs_boot_production.o \
    $(TEST_BLD)/device_core_production.o \
    $(TEST_BLD)/blockdev_production.o \
    $(TEST_BLD)/bcache_production.o \
    $(TEST_BLD)/bcache_wait.o \
    $(TEST_BLD)/arch6_bcache_runtime.o \
    $(TEST_BLD)/pci_core_production.o \
    $(TEST_BLD)/pci_bar_production.o \
    $(TEST_BLD)/pci_match_production.o \
    $(TEST_BLD)/pci_platform_production.o \
    $(LIBC_OBJS)
	$(HOST_CC) -o $@ $^

.PHONY: test-device-boot
test-device-boot: $(TEST_BLD)/test_device_boot.elf
	$<

# xHCI Phase 1: Controller Skeleton & Ring Init
XHCI_HOST_CFLAGS := $(HOST_CFLAGS) -D_GNU_SOURCE -I$(TEST_MOCK) $(FRAMEWORK_INC) $(LIBC_INC) $(KERNEL_INC) \
    -include $(TEST_MOCK)/arch9/xhci_runtime.h -DOS01_HOST_TEST

$(TEST_BLD)/xhci_production.o: $(TESTS_DIR)/kernel/driver/xhci.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(XHCI_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/xhci_pci_production.o: $(TESTS_DIR)/kernel/driver/xhci_pci.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(XHCI_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/xhci_hub_production.o: $(TESTS_DIR)/kernel/driver/xhci_hub.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(XHCI_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/xhci_hid_desc_production.o: $(TESTS_DIR)/kernel/driver/xhci_hid_desc.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(XHCI_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_xhci_init.o: $(TEST_CASES)/test_xhci_init.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(XHCI_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_xhci_init.elf: $(TEST_BLD)/test_xhci_init.o \
    $(TEST_BLD)/xhci_production.o \
    $(TEST_BLD)/xhci_dma_production.o \
    $(TEST_BLD)/xhci_pci_production.o \
    $(TEST_BLD)/xhci_hub_production.o \
    $(TEST_BLD)/xhci_hid_desc_production.o \
    $(TEST_BLD)/device_core_production.o \
    $(TEST_BLD)/pci_bus_production.o \
    $(TEST_BLD)/pci_core_production.o \
    $(TEST_BLD)/pci_bar_production.o \
    $(TEST_BLD)/pci_match_production.o \
    $(TEST_BLD)/pci_platform_production.o \
    $(LIBC_OBJS)
	$(HOST_CC) -o $@ $^

.PHONY: test-xhci
test-xhci: $(TEST_BLD)/test_xhci_init.elf
	$<

$(TEST_BLD)/test_xhci_phase2.o: $(TEST_CASES)/test_xhci_phase2.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(XHCI_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_xhci_phase2.elf: $(TEST_BLD)/test_xhci_phase2.o \
    $(TEST_BLD)/xhci_production.o \
    $(TEST_BLD)/xhci_dma_production.o \
    $(TEST_BLD)/xhci_pci_production.o \
    $(TEST_BLD)/xhci_hub_production.o \
    $(TEST_BLD)/xhci_hid_desc_production.o \
    $(TEST_BLD)/device_core_production.o \
    $(TEST_BLD)/pci_bus_production.o \
    $(TEST_BLD)/pci_core_production.o \
    $(TEST_BLD)/pci_bar_production.o \
    $(TEST_BLD)/pci_match_production.o \
    $(TEST_BLD)/pci_platform_production.o \
    $(LIBC_OBJS)
	$(HOST_CC) -o $@ $^

.PHONY: test-xhci-phase2
test-xhci-phase2: $(TEST_BLD)/test_xhci_phase2.elf
	$<

$(TEST_BLD)/xhci_msc_production.o: $(TESTS_DIR)/kernel/driver/xhci_msc.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(XHCI_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_xhci_phase3.o: $(TEST_CASES)/test_xhci_phase3.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(XHCI_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_xhci_phase3.elf: $(TEST_BLD)/test_xhci_phase3.o \
    $(TEST_BLD)/xhci_production.o \
    $(TEST_BLD)/xhci_dma_production.o \
    $(TEST_BLD)/xhci_pci_production.o \
    $(TEST_BLD)/xhci_hub_production.o \
    $(TEST_BLD)/xhci_hid_desc_production.o \
    $(TEST_BLD)/xhci_msc_production.o \
    $(TEST_BLD)/device_core_production.o \
    $(TEST_BLD)/pci_bus_production.o \
    $(TEST_BLD)/pci_core_production.o \
    $(TEST_BLD)/pci_bar_production.o \
    $(TEST_BLD)/pci_match_production.o \
    $(TEST_BLD)/pci_platform_production.o \
    $(LIBC_OBJS)
	$(HOST_CC) -o $@ $^

.PHONY: test-xhci-phase3
test-xhci-phase3: $(TEST_BLD)/test_xhci_phase3.elf
	$<

# Phase 4: USB devfs & lsusb
USB_DEVFS_HOST_CFLAGS := $(XHCI_HOST_CFLAGS) -D__SPINLOCK_H__

$(TEST_BLD)/test_usb_devfs.o: $(TEST_CASES)/test_usb_devfs.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(USB_DEVFS_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/usb_devfs_production.o: $(TESTS_DIR)/kernel/driver/usb_devfs.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(USB_DEVFS_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/lsusb_production.o: $(TESTS_DIR)/user/lsusb.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(USB_DEVFS_HOST_CFLAGS) -DLSUSB_NO_MAIN -c $< -o $@

$(TEST_BLD)/test_usb_devfs.elf: $(TEST_BLD)/test_usb_devfs.o \
    $(TEST_BLD)/usb_devfs_production.o \
    $(TEST_BLD)/lsusb_production.o \
    $(TEST_BLD)/xhci_production.o \
    $(TEST_BLD)/xhci_dma_production.o \
    $(TEST_BLD)/xhci_pci_production.o \
    $(TEST_BLD)/xhci_hub_production.o \
    $(TEST_BLD)/xhci_hid_desc_production.o \
    $(TEST_BLD)/device_core_production.o \
    $(TEST_BLD)/pci_bus_production.o \
    $(TEST_BLD)/pci_core_production.o \
    $(TEST_BLD)/pci_bar_production.o \
    $(TEST_BLD)/pci_match_production.o \
    $(TEST_BLD)/pci_platform_production.o \
    $(LIBC_OBJS)
	$(HOST_CC) -o $@ $^

.PHONY: test-usb-devfs
test-usb-devfs: $(TEST_BLD)/test_usb_devfs.elf
	$<

# USB Mass Storage (BOT + SCSI + read-ahead)
USB_MSC_HOST_CFLAGS := $(HOST_CFLAGS) -D_GNU_SOURCE -I$(TEST_MOCK) $(FRAMEWORK_INC) $(LIBC_INC) $(KERNEL_INC) \
    -include $(TEST_MOCK)/arch9/usb_msc_mutex.h \
    -include $(TEST_MOCK)/arch9/xhci_runtime.h -DOS01_HOST_TEST

$(TEST_BLD)/usb_msc_bot_production.o: $(TESTS_DIR)/kernel/driver/usb_msc_bot.c \
    $(TESTS_DIR)/kernel/include/driver/usb_msc_bot.h \
    $(TESTS_DIR)/kernel/include/driver/usb_msc.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(USB_MSC_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/usb_msc_production.o: $(TESTS_DIR)/kernel/driver/usb_msc.c \
    $(TESTS_DIR)/kernel/include/driver/usb_msc.h \
    $(TESTS_DIR)/kernel/include/driver/usb_msc_bot.h \
    $(TESTS_DIR)/kernel/include/block/blockdev.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(USB_MSC_HOST_CFLAGS) -c $< -o $@

LINK_CFLAGS_usb-msc = $(HOST_CFLAGS) -D_GNU_SOURCE -I$(TEST_MOCK) $(FRAMEWORK_INC) $(LIBC_INC) $(KERNEL_INC) \
    -include $(TEST_MOCK)/arch9/usb_msc_mutex.h -DOS01_HOST_TEST
LINK_LDFLAGS_usb-msc = -lpthread
LINK_GROUP_usb-msc := \
    $(TEST_BLD)/usb_msc_bot_production.o \
    $(TEST_BLD)/usb_msc_production.o \
    $(TEST_BLD)/blockdev_production.o \
    $(TEST_BLD)/bcache_production.o \
    $(TEST_BLD)/bcache_wait.o \
    $(TEST_BLD)/arch6_bcache_runtime.o \
    $(LIBC_OBJS)

.PHONY: test-usb-msc
test-usb-msc: $(TEST_BLD)/test_usb_msc.elf
	$<

# UEFI boot device path parser
$(TEST_BLD)/uefi_boot_device.o: $(TESTS_DIR)/boot/uefi/boot_device.c \
    $(TESTS_DIR)/boot/uefi/boot_device.h \
    $(TESTS_DIR)/shared/include/arch/aarch64/q8b_usb_profile.h \
    $(TESTS_DIR)/shared/include/arch/aarch64/q8b_sdhci_profile.h \
    $(TESTS_DIR)/shared/include/core/bootinfo.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(KERNEL_INC) -c $< -o $@

LINK_CFLAGS_boot-devpath = $(HOST_CFLAGS) $(FRAMEWORK_INC) $(LIBC_INC) $(KERNEL_INC)
LINK_GROUP_boot-devpath := $(TEST_BLD)/uefi_boot_device.o

.PHONY: test-boot-devpath
test-boot-devpath: $(TEST_BLD)/test_boot_devpath.elf
	$<

# USB Boot HID report decoder
$(TEST_BLD)/usb_hid_report_production.o: $(TESTS_DIR)/kernel/driver/usb_hid_report.c \
    $(TESTS_DIR)/kernel/include/driver/usb_hid_report.h \
    $(TESTS_DIR)/kernel/include/driver/input_ps2.h \
    $(TESTS_DIR)/kernel/include/uapi/mouse.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(KERNEL_INC) -c $< -o $@

LINK_CFLAGS_usb-hid-report = $(HOST_CFLAGS) $(FRAMEWORK_INC) $(LIBC_INC) $(KERNEL_INC)
LINK_GROUP_usb-hid-report := $(TEST_BLD)/usb_hid_report_production.o

.PHONY: test-usb-hid-report test_usb_hid_report
test-usb-hid-report test_usb_hid_report: $(TEST_BLD)/test_usb_hid_report.elf
	$<

# xHCI Boot HID config descriptor scanner & endpoint selection
LINK_CFLAGS_xhci-hid-desc = $(XHCI_HOST_CFLAGS)
LINK_GROUP_xhci-hid-desc := \
    $(TEST_BLD)/xhci_production.o \
    $(TEST_BLD)/xhci_dma_production.o \
    $(TEST_BLD)/xhci_pci_production.o \
    $(TEST_BLD)/xhci_hub_production.o \
    $(TEST_BLD)/xhci_hid_desc_production.o \
    $(TEST_BLD)/device_core_production.o \
    $(TEST_BLD)/pci_bus_production.o \
    $(TEST_BLD)/pci_core_production.o \
    $(TEST_BLD)/pci_bar_production.o \
    $(TEST_BLD)/pci_match_production.o \
    $(TEST_BLD)/pci_platform_production.o \
    $(LIBC_OBJS)

.PHONY: test-xhci-hid-desc test_xhci_hid_desc
test-xhci-hid-desc test_xhci_hid_desc: $(TEST_BLD)/test_xhci_hid_desc.elf
	$<

# xHCI shared completion events & asynchronous Interrupt IN
LINK_CFLAGS_xhci-intr-in = $(XHCI_HOST_CFLAGS)
LINK_GROUP_xhci-intr-in := \
    $(TEST_BLD)/xhci_production.o \
    $(TEST_BLD)/xhci_dma_production.o \
    $(TEST_BLD)/xhci_pci_production.o \
    $(TEST_BLD)/xhci_hub_production.o \
    $(TEST_BLD)/xhci_hid_desc_production.o \
    $(TEST_BLD)/device_core_production.o \
    $(TEST_BLD)/pci_bus_production.o \
    $(TEST_BLD)/pci_core_production.o \
    $(TEST_BLD)/pci_bar_production.o \
    $(TEST_BLD)/pci_match_production.o \
    $(TEST_BLD)/pci_platform_production.o \
    $(LIBC_OBJS)

.PHONY: test-xhci-intr-in test_xhci_intr_in
test-xhci-intr-in test_xhci_intr_in: $(TEST_BLD)/test_xhci_intr_in.elf
	$<

# xHCI Boot HID runtime service (binding, monitor, disconnect, teardown)
$(TEST_BLD)/xhci_hid_production.o: $(TESTS_DIR)/kernel/driver/xhci_hid.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(XHCI_HOST_CFLAGS) -c $< -o $@

LINK_CFLAGS_xhci-hid-service = $(XHCI_HOST_CFLAGS)
LINK_GROUP_xhci-hid-service := \
    $(TEST_BLD)/xhci_production.o \
    $(TEST_BLD)/xhci_dma_production.o \
    $(TEST_BLD)/xhci_pci_production.o \
    $(TEST_BLD)/xhci_hub_production.o \
    $(TEST_BLD)/xhci_hid_desc_production.o \
    $(TEST_BLD)/xhci_hid_production.o \
    $(TEST_BLD)/usb_hid_report_production.o \
    $(TEST_BLD)/device_core_production.o \
    $(TEST_BLD)/device_class_production.o \
    $(TEST_BLD)/device_pm_production.o \
    $(TEST_BLD)/usb_bus_production.o \
    $(TEST_BLD)/platform_bus_production.o \
    $(TEST_BLD)/pci_bus_production.o \
    $(TEST_BLD)/pci_core_production.o \
    $(TEST_BLD)/pci_bar_production.o \
    $(TEST_BLD)/pci_match_production.o \
    $(TEST_BLD)/pci_platform_production.o \
    $(LIBC_OBJS)

.PHONY: test-xhci-hid-service test_xhci_hid_service
test-xhci-hid-service test_xhci_hid_service: $(TEST_BLD)/test_xhci_hid_service.elf
	$<

# xHCI DMA ops, non-identity bus addressing, cache sync ordering & aarch64 PCI probe
$(TEST_BLD)/xhci_dma_production.o: $(TESTS_DIR)/kernel/driver/xhci_dma.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(XHCI_HOST_CFLAGS) -c $< -o $@

# Shared platform xHCI frontend; the read spy maps xhci_read32 onto a
# counting shim so short-aperture rejection can prove "no read happened".
$(TEST_BLD)/xhci_platform_production.o: $(TESTS_DIR)/kernel/driver/xhci_platform.c \
		$(TESTS_DIR)/kernel/include/driver/xhci_platform.h \
		$(TESTS_DIR)/kernel/include/driver/xhci.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(XHCI_HOST_CFLAGS) -DOS01_XHCI_PLATFORM_READ_SPY -c $< -o $@

$(TEST_BLD)/aarch64_xhci_dma_production.o: $(TESTS_DIR)/kernel/arch/aarch64/driver/xhci_dma.c \
		$(TESTS_DIR)/kernel/include/arch/cache.h \
		$(TESTS_DIR)/kernel/include/arch/barrier.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(XHCI_HOST_CFLAGS) -c $< -o $@

LINK_CFLAGS_xhci-dma = $(XHCI_HOST_CFLAGS)
LINK_GROUP_xhci-dma := \
    $(TEST_BLD)/xhci_dma_production.o \
    $(TEST_BLD)/aarch64_xhci_dma_production.o \
    $(TEST_BLD)/xhci_production.o \
    $(TEST_BLD)/xhci_pci_production.o \
    $(TEST_BLD)/xhci_hub_production.o \
    $(TEST_BLD)/xhci_hid_desc_production.o \
    $(TEST_BLD)/xhci_msc_production.o \
    $(TEST_BLD)/device_core_production.o \
    $(TEST_BLD)/pci_bus_production.o \
    $(TEST_BLD)/pci_core_production.o \
    $(TEST_BLD)/pci_bar_production.o \
    $(TEST_BLD)/pci_match_production.o \
    $(TEST_BLD)/pci_platform_production.o

$(TEST_BLD)/dtb_parse_rp1_production.o: $(TESTS_DIR)/kernel/arch/aarch64/platform/dtb_parse_rp1.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(XHCI_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/rp1_pcie_production.o: $(TESTS_DIR)/kernel/arch/aarch64/bus/rp1_pcie.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(XHCI_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/rp1_xhci_production.o: $(TESTS_DIR)/kernel/arch/aarch64/driver/rp1_xhci.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/rp1_xhci.h \
		$(TESTS_DIR)/kernel/include/driver/xhci.h \
		$(TESTS_DIR)/kernel/include/driver/xhci_platform.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(XHCI_HOST_CFLAGS) -c $< -o $@

LINK_CFLAGS_rp1-xhci = $(XHCI_HOST_CFLAGS)
LINK_GROUP_rp1-xhci := \
    $(TEST_BLD)/dtb_parse_rp1_production.o \
    $(TEST_BLD)/rp1_pcie_production.o \
    $(TEST_BLD)/rp1_xhci_production.o \
    $(TEST_BLD)/xhci_platform_production.o \
    $(TEST_BLD)/device_core_production.o \
    $(TEST_BLD)/platform_bus_production.o \
    $(LIBC_OBJS)

.PHONY: test-aarch64-rp1-xhci
test-aarch64-rp1-xhci: $(TEST_BLD)/test_aarch64_rp1_xhci.elf
	$<

$(TEST_BLD)/rp1_pcie_hw_production.o: \
		$(TESTS_DIR)/kernel/arch/aarch64/bus/rp1_pcie_hw.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/rp1_pcie.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/rp1_xhci.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/boot_mmio.h \
		$(TESTS_DIR)/shared/include/core/bootinfo.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(XHCI_HOST_CFLAGS) -c $< -o $@

LINK_CFLAGS_rp1-topology = $(XHCI_HOST_CFLAGS)
LINK_GROUP_rp1-topology := \
    $(TEST_BLD)/dtb_parse_rp1_production.o \
    $(TEST_BLD)/rp1_pcie_production.o \
    $(TEST_BLD)/rp1_pcie_hw_production.o \
    $(LIBC_OBJS)

.PHONY: test-aarch64-rp1-topology
test-aarch64-rp1-topology: $(TEST_BLD)/test_aarch64_rp1_topology.elf
	$<

$(TEST_BLD)/q8b_platform_res_production.o: \
		$(TESTS_DIR)/kernel/arch/aarch64/driver/q8b_platform_res.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/q8b_platform_res.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/boot_mmio.h \
		$(TESTS_DIR)/shared/include/core/bootinfo.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(AARCH64_PT_SW_HOST_CFLAGS) -DAARCH64_PCIE_HOST_TEST=1 -c $< -o $@

$(TEST_BLD)/q8b_xhci_resources_production.o: \
		$(TESTS_DIR)/kernel/arch/aarch64/driver/q8b_xhci_resources.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/q8b_xhci.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/q8b_platform_res.h \
		$(TESTS_DIR)/shared/include/arch/aarch64/q8b_usb_profile.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/xhci_dma.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/boot_mmio.h \
		$(TESTS_DIR)/shared/include/core/bootinfo.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(AARCH64_PT_SW_HOST_CFLAGS) -DAARCH64_PCIE_HOST_TEST=1 -c $< -o $@

LINK_CFLAGS_q8b-xhci-resources = $(AARCH64_PT_SW_HOST_CFLAGS) -DAARCH64_PCIE_HOST_TEST=1
LINK_GROUP_q8b-xhci-resources := \
    $(TEST_BLD)/q8b_platform_res_production.o \
    $(TEST_BLD)/q8b_xhci_resources_production.o \
    $(TEST_BLD)/boot_mmio_production.o \
    $(TEST_BLD)/aarch64_pt_production.o \
    $(LIBC_OBJS)

$(TEST_BLD)/q8b_xhci_attach_production.o: \
		$(TESTS_DIR)/kernel/arch/aarch64/driver/q8b_xhci.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/q8b_xhci.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/q8b_platform_res.h \
		$(TESTS_DIR)/shared/include/arch/aarch64/q8b_usb_profile.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/xhci_dma.h \
		$(TESTS_DIR)/kernel/include/driver/xhci.h \
		$(TESTS_DIR)/kernel/include/driver/xhci_platform.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(XHCI_HOST_CFLAGS) -c $< -o $@

LINK_CFLAGS_q8b-xhci-attach = $(XHCI_HOST_CFLAGS)
LINK_GROUP_q8b-xhci-attach := \
    $(TEST_BLD)/q8b_xhci_attach_production.o \
    $(TEST_BLD)/q8b_xhci_resources_production.o \
    $(TEST_BLD)/q8b_platform_res_production.o \
    $(TEST_BLD)/aarch64_xhci_dma_production.o \
    $(TEST_BLD)/xhci_msc_production.o \
    $(TEST_BLD)/xhci_platform_production.o \
    $(TEST_BLD)/device_core_production.o \
    $(TEST_BLD)/platform_bus_production.o \
    $(TEST_BLD)/subsys_production.o \
    $(TEST_BLD)/cpumask_production.o \
    $(LIBC_OBJS)





# AArch64 UEFI kernel-ELF validator — the production boot/uefi elf.c
# compiled twice (default 0x40000000 layout, and the 0x42000000
# relocated layout with compile-time renamed exports), linked side by
# side into one binary (LMA Task 2).
$(TEST_BLD)/aarch64_boot_elf_default.o: $(TESTS_DIR)/boot/uefi/arch/aarch64/elf.c \
    $(TESTS_DIR)/boot/uefi/arch/aarch64/loader.h \
    $(TESTS_DIR)/shared/include/arch/aarch64/handoff_layout.h \
    $(TESTS_DIR)/shared/include/arch/aarch64/boot_layout.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(KERNEL_INC) -c $< -o $@

$(TEST_BLD)/aarch64_boot_elf_alt.o: $(TESTS_DIR)/boot/uefi/arch/aarch64/elf.c \
    $(TESTS_DIR)/boot/uefi/arch/aarch64/loader.h \
    $(TESTS_DIR)/shared/include/arch/aarch64/handoff_layout.h \
    $(TESTS_DIR)/shared/include/arch/aarch64/boot_layout.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(KERNEL_INC) \
	  -DAARCH64_BOOT_BLOCK_BASE=0x42000000 \
	  -Daarch64_elf_validate=aarch64_elf_validate_alt \
	  -Daarch64_page_interval=aarch64_page_interval_alt -c $< -o $@

LINK_CFLAGS_aarch64-boot-elf = $(HOST_CFLAGS) $(FRAMEWORK_INC) $(LIBC_INC) $(KERNEL_INC)
LINK_GROUP_aarch64-boot-elf := \
    $(TEST_BLD)/aarch64_boot_elf_default.o \
    $(TEST_BLD)/aarch64_boot_elf_alt.o

# AArch64 loader early-MMIO FDT walker (roadmap P2 hardcode item:
# head.S Device block slots come from the platform via boot_context).
$(TEST_BLD)/aarch64_fdt_early_production.o: \
		$(TESTS_DIR)/boot/uefi/arch/aarch64/fdt_early.c \
		$(TESTS_DIR)/boot/uefi/arch/aarch64/loader.h \
		$(TESTS_DIR)/shared/include/arch/aarch64/handoff_layout.h \
		$(TESTS_DIR)/shared/include/arch/aarch64/boot_layout.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(KERNEL_INC) -c $< -o $@

LINK_CFLAGS_aarch64-fdt-early = $(HOST_CFLAGS) $(FRAMEWORK_INC) $(LIBC_INC) $(KERNEL_INC)
LINK_GROUP_aarch64-fdt-early := \
    $(TEST_BLD)/aarch64_fdt_early_production.o

# UEFI ESP /config.txt parser (no firmware dependencies)
$(TEST_BLD)/uefi_boot_config.o: $(TESTS_DIR)/boot/uefi/boot_config.c \
		$(TESTS_DIR)/boot/uefi/boot_config.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(LIBC_INC) -c $< -o $@

LINK_CFLAGS_uefi-boot-config = $(HOST_CFLAGS) $(FRAMEWORK_INC) $(LIBC_INC)
LINK_GROUP_uefi-boot-config := $(TEST_BLD)/uefi_boot_config.o

# Aggregated boot loader suite (@os01-test link: boot-loader-suite)
LINK_CFLAGS_boot-loader-suite = $(HOST_CFLAGS) $(FRAMEWORK_INC) $(LIBC_INC) $(KERNEL_INC)
LINK_GROUP_boot-loader-suite := \
    $(TEST_BLD)/aarch64_boot_elf_default.o \
    $(TEST_BLD)/aarch64_boot_elf_alt.o \
    $(TEST_BLD)/aarch64_fdt_early_production.o \
    $(TEST_BLD)/uefi_boot_config.o \
    $(TEST_BLD)/uefi_boot_device.o

# AArch64 UEFI boot memory & DTB window safety checks
$(TEST_BLD)/aarch64_uefi_boot_memory.o: \
		$(TESTS_DIR)/boot/uefi/arch/aarch64/boot_memory.c \
		$(TESTS_DIR)/boot/uefi/arch/aarch64/loader.h \
		$(TESTS_DIR)/shared/include/arch/aarch64/uefi_memory_map.h \
		$(TESTS_DIR)/shared/include/core/bootinfo.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(KERNEL_INC) -c $< -o $@

LINK_CFLAGS_aarch64-uefi-boot-memory = $(HOST_CFLAGS) $(FRAMEWORK_INC) $(LIBC_INC) $(KERNEL_INC)
LINK_GROUP_aarch64-uefi-boot-memory := $(TEST_BLD)/aarch64_uefi_boot_memory.o

# AArch64 ASLR (kernel/arch/aarch64/memory/aslr.c)
$(TEST_BLD)/aarch64_aslr.o: $(TESTS_DIR)/kernel/arch/aarch64/memory/aslr.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/aslr.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/user_layout.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/user_image.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/mmu.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) -include $(TESTS_DIR)/hosttests/mock/test_platform.h -D__KERNEL_ARCH_CPU_H__ -D__SPINLOCK_H__ -I$(TESTS_DIR)/hosttests/mock $(LIBC_INC) $(KERNEL_INC) -c $< -o $@

$(TEST_BLD)/aarch64_common_aslr.o: $(TESTS_DIR)/kernel/memory/aslr.c \
		$(TESTS_DIR)/kernel/include/memory/aslr.h \
		$(TESTS_DIR)/kernel/include/arch/user_layout.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/user_layout.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/user_image.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/mmu.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) -U__x86_64__ -D__aarch64__ -include $(TESTS_DIR)/hosttests/mock/test_platform.h -D__KERNEL_ARCH_CPU_H__ -D__SPINLOCK_H__ -I$(TESTS_DIR)/hosttests/mock $(LIBC_INC) $(KERNEL_INC) -c $< -o $@

LINK_CFLAGS_aarch64-aslr = $(HOST_CFLAGS) $(FRAMEWORK_INC) -D__KERNEL_ARCH_CPU_H__ -D__SPINLOCK_H__ -I$(TESTS_DIR)/hosttests/mock $(LIBC_INC) $(KERNEL_INC)
LINK_GROUP_aarch64-aslr := $(TEST_BLD)/aarch64_aslr.o $(TEST_BLD)/aarch64_common_aslr.o

.PHONY: test-aarch64-boot-elf
test-aarch64-boot-elf: $(TEST_BLD)/test_aarch64_boot_elf.elf
	$<

# AArch64 UEFI RP1 PCI capture
$(TEST_BLD)/rp1_uefi_pci.o: \
		$(TESTS_DIR)/boot/uefi/arch/aarch64/rp1_pci.c \
		$(TESTS_DIR)/boot/uefi/arch/aarch64/rp1_pci.h \
		$(TESTS_DIR)/shared/include/core/bootinfo.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) -DOS01_HOST_TEST $(KERNEL_INC) -c $< -o $@

LINK_CFLAGS_rp1-uefi-pci = $(HOST_CFLAGS) -DOS01_HOST_TEST $(FRAMEWORK_INC) $(LIBC_INC) $(KERNEL_INC)
LINK_GROUP_rp1-uefi-pci := $(TEST_BLD)/rp1_uefi_pci.o

.PHONY: test-aarch64-uefi-rp1-pci
test-aarch64-uefi-rp1-pci: $(TEST_BLD)/test_aarch64_uefi_rp1_pci.elf
	$<

# ── AArch64 DTB two-pass + multi-page UEFI ACPI (remove-nr-cpus Task 5) ──
AARCH64_TOPO_CFLAGS := $(HOST_CFLAGS) -Wno-unused-function -DOS01_HOST_PERCPU_T_PROVIDED \
	-U__x86_64__ -D__aarch64__ \
	-I$(TEST_MOCK)/intr_dispatch/aarch64 $(KERNEL_INC) $(LIBC_INC)

$(TEST_BLD)/a64_topo_dtb_parse.o: $(TESTS_DIR)/kernel/arch/aarch64/platform/dtb_parse.c $(TESTS_DIR)/kernel/include/arch/aarch64/dtb.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(AARCH64_TOPO_CFLAGS) -c $< -o $@

$(TEST_BLD)/a64_topo_acpi_parse.o: $(TESTS_DIR)/shared/src/acpi_parse.c $(TESTS_DIR)/shared/include/arch/aarch64/acpi.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(AARCH64_TOPO_CFLAGS) -c $< -o $@

$(TEST_BLD)/a64_topo_acpi_early.o: $(TESTS_DIR)/boot/uefi/arch/aarch64/acpi_early.c $(TESTS_DIR)/shared/include/arch/aarch64/acpi.h $(TESTS_DIR)/boot/uefi/arch/aarch64/loader.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(AARCH64_TOPO_CFLAGS) -c $< -o $@

$(TEST_BLD)/a64_topo_dtb.o: $(TESTS_DIR)/kernel/arch/aarch64/platform/dtb.c $(TESTS_DIR)/shared/include/arch/aarch64/acpi.h $(TESTS_DIR)/kernel/include/arch/aarch64/dtb.h $(TESTS_DIR)/kernel/include/arch/aarch64/gic.h $(TESTS_DIR)/kernel/include/arch/aarch64/pcie.h $(TESTS_DIR)/kernel/include/arch/aarch64/thermal_dtb.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(AARCH64_TOPO_CFLAGS) -c $< -o $@

LINK_CFLAGS_aarch64-topology-parse = $(AARCH64_TOPO_CFLAGS)
LINK_GROUP_aarch64-topology-parse := \
	$(TEST_BLD)/a64_topo_dtb_parse.o \
	$(TEST_BLD)/a64_topo_acpi_parse.o \
	$(TEST_BLD)/a64_topo_acpi_early.o \
	$(TEST_BLD)/a64_topo_dtb.o

# Serial core + arch-neutral UART chip drivers (Phase 1)
SERIAL_CORE_HOST_CFLAGS := $(HOST_CFLAGS) -DOS01_HOST_TEST \
    -include $(TEST_MOCK)/test_platform.h -D__SPINLOCK_H__ -D__KERNEL_ARCH_CPU_H__ \
    -I$(TEST_MOCK) $(FRAMEWORK_INC) $(LIBC_INC) $(KERNEL_INC)

$(TEST_BLD)/serial_core_production.o: $(TESTS_DIR)/kernel/driver/serial_core.c \
		$(TESTS_DIR)/kernel/include/driver/uart.h \
		$(TESTS_DIR)/kernel/include/driver/serial.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(SERIAL_CORE_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/uart_ns16550_production.o: $(TESTS_DIR)/kernel/driver/uart_ns16550.c \
		$(TESTS_DIR)/kernel/include/driver/uart_ns16550.h \
		$(TESTS_DIR)/kernel/include/driver/uart.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(SERIAL_CORE_HOST_CFLAGS) -c $< -o $@

LINK_CFLAGS_serial-core = $(SERIAL_CORE_HOST_CFLAGS)
LINK_GROUP_serial-core := \
    $(TEST_BLD)/serial_core_production.o \
    $(TEST_BLD)/uart_ns16550_production.o \
    $(LIBC_OBJS)

.PHONY: test-serial-core
test-serial-core: $(TEST_BLD)/test_serial_core.elf
	$<

# UDM-1: Unified device core, resource model & multi-bus coordinator
LINK_CFLAGS_udm-core = $(BOOT_HOST_CFLAGS)
LINK_GROUP_udm-core := \
    $(TEST_BLD)/device_boot_production.o \
    $(TEST_BLD)/pci_bus_production.o \
    $(TEST_BLD)/device_core_production.o \
    $(TEST_BLD)/blockdev_production.o \
    $(TEST_BLD)/bcache_production.o \
    $(TEST_BLD)/bcache_wait.o \
    $(TEST_BLD)/arch6_bcache_runtime.o \
    $(TEST_BLD)/pci_core_production.o \
    $(TEST_BLD)/pci_bar_production.o \
    $(TEST_BLD)/pci_match_production.o \
    $(TEST_BLD)/pci_platform_production.o \
    $(LIBC_OBJS)

.PHONY: test-udm-core
test-udm-core: $(TEST_BLD)/test_udm_core.elf
	$<

# UDM-2: Multi-bus integration (PCI / Platform / USB / VirtIO)
LINK_CFLAGS_udm-buses = $(BOOT_HOST_CFLAGS)
LINK_GROUP_udm-buses := \
    $(TEST_BLD)/device_boot_production.o \
    $(TEST_BLD)/device_core_production.o \
    $(TEST_BLD)/pci_bus_production.o \
    $(TEST_BLD)/platform_bus_production.o \
    $(TEST_BLD)/usb_bus_production.o \
    $(TEST_BLD)/virtio_bus_production.o \
    $(TEST_BLD)/blockdev_production.o \
    $(TEST_BLD)/bcache_production.o \
    $(TEST_BLD)/bcache_wait.o \
    $(TEST_BLD)/arch6_bcache_runtime.o \
    $(TEST_BLD)/pci_core_production.o \
    $(TEST_BLD)/pci_bar_production.o \
    $(TEST_BLD)/pci_match_production.o \
    $(TEST_BLD)/pci_platform_production.o \
    $(LIBC_OBJS)

.PHONY: test-udm-buses
test-udm-buses: $(TEST_BLD)/test_udm_buses.elf
	$<

# UDM-3: Five device classes, unified devfs publishing & Inspect snapshot
$(TEST_BLD)/device_class_production.o: $(TESTS_DIR)/kernel/device/class.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/device_inspect_production.o: $(TESTS_DIR)/kernel/device/inspect.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT_HOST_CFLAGS) -c $< -o $@

LINK_CFLAGS_udm-class-inspect = $(BOOT_HOST_CFLAGS)
LINK_GROUP_udm-class-inspect := \
    $(TEST_BLD)/device_core_production.o \
    $(TEST_BLD)/device_class_production.o \
    $(TEST_BLD)/device_inspect_production.o \
    $(TEST_BLD)/platform_bus_production.o \
    $(LIBC_OBJS)

.PHONY: test-udm-class-inspect
test-udm-class-inspect: $(TEST_BLD)/test_udm_class_inspect.elf
	$<

# UDM-4: Dynamic hot-unplug & device-tree power management
$(TEST_BLD)/device_pm_production.o: $(TESTS_DIR)/kernel/device/pm.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT_HOST_CFLAGS) -c $< -o $@

LINK_CFLAGS_udm-hotplug-pm = $(BOOT_HOST_CFLAGS)
LINK_GROUP_udm-hotplug-pm := \
    $(TEST_BLD)/device_core_production.o \
    $(TEST_BLD)/device_class_production.o \
    $(TEST_BLD)/device_inspect_production.o \
    $(TEST_BLD)/device_pm_production.o \
    $(LIBC_OBJS)

# Aggregated UDM suite (@os01-test link: udm-suite)
LINK_CFLAGS_udm-suite = $(BOOT_HOST_CFLAGS)
LINK_GROUP_udm-suite := \
    $(LINK_GROUP_udm-buses) \
    $(TEST_BLD)/device_class_production.o \
    $(TEST_BLD)/device_inspect_production.o \
    $(TEST_BLD)/device_pm_production.o

.PHONY: test-udm-hotplug-pm
test-udm-hotplug-pm: $(TEST_BLD)/test_udm_hotplug_pm.elf
	$<

# UDM Task 4: VirtIO MMIO block device UDM binding
$(TEST_BLD)/virtio_mmio_production.o: $(TESTS_DIR)/kernel/driver/virtio_mmio.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT_HOST_CFLAGS) -D__KERNEL_ARCH_CPU_H__ -D_ARCH_MMU_H -DARCH_PAGE_OFFSET=0UL -c $< -o $@

$(TEST_BLD)/virtio_blk_production.o: $(TESTS_DIR)/kernel/driver/virtio_blk.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT_HOST_CFLAGS) -D__KERNEL_ARCH_CPU_H__ -D_ARCH_MMU_H -DARCH_PAGE_OFFSET=0UL -c $< -o $@

LINK_CFLAGS_virtio-blk-udm = $(BOOT_HOST_CFLAGS) -D__KERNEL_ARCH_CPU_H__ -D_ARCH_MMU_H -DARCH_PAGE_OFFSET=0UL
LINK_LDFLAGS_virtio-blk-udm = -Wl,--wrap=virtio_mmio_read_status
LINK_GROUP_virtio-blk-udm := \
    $(TEST_BLD)/device_core_production.o \
    $(TEST_BLD)/device_class_production.o \
    $(TEST_BLD)/virtio_bus_production.o \
    $(TEST_BLD)/virtio_mmio_production.o \
    $(TEST_BLD)/virtio_blk_production.o \
    $(LIBC_OBJS)

.PHONY: test-virtio-blk-udm
test-virtio-blk-udm: $(TEST_BLD)/test_virtio_blk_udm.elf
	$<

# AArch64 Raspberry Pi 5 RP1 Ethernet platform glue host test
RP1_ETH_HOST_CFLAGS := $(HOST_CFLAGS) -D_GNU_SOURCE -I$(TEST_MOCK) $(FRAMEWORK_INC) $(LIBC_INC) $(KERNEL_INC) \
    -include $(TEST_MOCK)/arch9/rp1_eth_runtime.h -DOS01_HOST_TEST -DOS01_HAS_NET=1

$(TEST_BLD)/rp1_eth_production.o: $(TESTS_DIR)/kernel/arch/aarch64/driver/rp1_eth.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/rp1_eth.h \
		$(TESTS_DIR)/kernel/include/driver/cadence_gem.h \
		$(TEST_MOCK)/arch9/rp1_eth_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(RP1_ETH_HOST_CFLAGS) -c $< -o $@

LINK_CFLAGS_rp1-eth = $(RP1_ETH_HOST_CFLAGS)
LINK_GROUP_rp1-eth := \
    $(TEST_BLD)/rp1_eth_production.o \
    $(TEST_BLD)/device_core_production.o \
    $(TEST_BLD)/platform_bus_production.o \
    $(LIBC_OBJS)

.PHONY: test-aarch64-rp1-eth
test-aarch64-rp1-eth: $(TEST_BLD)/test_aarch64_rp1_eth.elf
	$<

# Architecture-neutral SDHCI core & SD card block driver
SDHCI_HOST_CFLAGS := $(HOST_CFLAGS) -D_GNU_SOURCE -I$(TEST_MOCK) $(FRAMEWORK_INC) $(LIBC_INC) $(KERNEL_INC) \
    -include $(TEST_MOCK)/arch9/usb_msc_mutex.h \
    -include $(TEST_MOCK)/arch9/xhci_runtime.h -DOS01_HOST_TEST

$(TEST_BLD)/sdhci_production.o: $(TESTS_DIR)/kernel/driver/sdhci.c \
		$(TESTS_DIR)/kernel/include/driver/sdhci.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(SDHCI_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/sd_card_production.o: $(TESTS_DIR)/kernel/driver/sd_card.c \
		$(TESTS_DIR)/kernel/include/driver/sd_card.h \
		$(TESTS_DIR)/kernel/include/driver/sdhci.h \
		$(TESTS_DIR)/kernel/include/block/blockdev.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(SDHCI_HOST_CFLAGS) -c $< -o $@

LINK_CFLAGS_sdhci = $(SDHCI_HOST_CFLAGS)
LINK_GROUP_sdhci := \
    $(TEST_BLD)/sdhci_production.o \
    $(LIBC_OBJS)

.PHONY: test-sdhci
test-sdhci: $(TEST_BLD)/test_sdhci.elf
	$<

LINK_CFLAGS_sd-card = $(SDHCI_HOST_CFLAGS)
LINK_LDFLAGS_sd-card = -lpthread
LINK_GROUP_sd-card := \
    $(TEST_BLD)/sd_card_production.o \
    $(TEST_BLD)/sdhci_production.o \
    $(TEST_BLD)/blockdev_production.o \
    $(TEST_BLD)/bcache_production.o \
    $(TEST_BLD)/bcache_wait.o \
    $(TEST_BLD)/arch6_bcache_runtime.o \
    $(LIBC_OBJS)

.PHONY: test-sd-card
test-sd-card: $(TEST_BLD)/test_sd_card.elf
	$<

# Dragon Q8B SDCC2 (sdhci-msm-v5) board driver
$(TEST_BLD)/q8b_sdhci_resources_production.o: \
		$(TESTS_DIR)/kernel/arch/aarch64/driver/q8b_sdhci_resources.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/q8b_sdhci.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/q8b_platform_res.h \
		$(TESTS_DIR)/shared/include/arch/aarch64/q8b_sdhci_profile.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/boot_mmio.h \
		$(TESTS_DIR)/shared/include/core/bootinfo.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(AARCH64_PT_SW_HOST_CFLAGS) -DAARCH64_PCIE_HOST_TEST=1 -c $< -o $@

$(TEST_BLD)/q8b_rpmh_production.o: \
		$(TESTS_DIR)/kernel/arch/aarch64/driver/q8b_rpmh.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/q8b_rpmh.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(SDHCI_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/q8b_sdhci_production.o: \
		$(TESTS_DIR)/kernel/arch/aarch64/driver/q8b_sdhci.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/q8b_sdhci.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/q8b_rpmh.h \
		$(TESTS_DIR)/shared/include/arch/aarch64/q8b_sdhci_profile.h \
		$(TESTS_DIR)/kernel/include/driver/sdhci.h \
		$(TESTS_DIR)/kernel/include/driver/sd_card.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(SDHCI_HOST_CFLAGS) -c $< -o $@

LINK_CFLAGS_q8b-sdhci = $(SDHCI_HOST_CFLAGS)
LINK_LDFLAGS_q8b-sdhci = -lpthread
LINK_GROUP_q8b-sdhci := \
    $(TEST_BLD)/q8b_sdhci_production.o \
    $(TEST_BLD)/q8b_rpmh_production.o \
    $(TEST_BLD)/q8b_platform_res_production.o \
    $(TEST_BLD)/sd_card_production.o \
    $(TEST_BLD)/sdhci_production.o \
    $(TEST_BLD)/blockdev_production.o \
    $(TEST_BLD)/bcache_production.o \
    $(TEST_BLD)/bcache_wait.o \
    $(TEST_BLD)/arch6_bcache_runtime.o \
    $(TEST_BLD)/device_core_production.o \
    $(TEST_BLD)/platform_bus_production.o \
    $(LIBC_OBJS)

# Aggregated SDHCI / SD-card / Q8B SDCC2 suite (@os01-test link: sdhci-suite)
LINK_CFLAGS_sdhci-suite = $(SDHCI_HOST_CFLAGS)
LINK_LDFLAGS_sdhci-suite = -lpthread
LINK_GROUP_sdhci-suite := $(LINK_GROUP_q8b-sdhci)

.PHONY: test-q8b-sdhci
test-q8b-sdhci: $(TEST_BLD)/test_q8b_sdhci.elf
	$<

# Architecture-neutral fan core driver
FAN_CORE_HOST_CFLAGS := $(HOST_CFLAGS) -D_GNU_SOURCE -I$(TEST_MOCK) $(FRAMEWORK_INC) $(LIBC_INC) $(KERNEL_INC) -DOS01_HOST_TEST

$(TEST_BLD)/fan_core_production.o: $(TESTS_DIR)/kernel/driver/fan.c \
		$(TESTS_DIR)/kernel/include/driver/fan.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(FAN_CORE_HOST_CFLAGS) -c $< -o $@

LINK_CFLAGS_fan-core = $(FAN_CORE_HOST_CFLAGS)
LINK_GROUP_fan-core := \
    $(TEST_BLD)/fan_core_production.o

# Dragon Q8B SPMI v5 + LPG ch3 fan driver
Q8B_FAN_HOST_CFLAGS := $(FAN_CORE_HOST_CFLAGS)

$(TEST_BLD)/q8b_spmi_production.o: $(TESTS_DIR)/kernel/arch/aarch64/driver/q8b_spmi.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/q8b_spmi.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(Q8B_FAN_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/q8b_fan_production.o: $(TESTS_DIR)/kernel/arch/aarch64/driver/q8b_fan.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/q8b_fan.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/q8b_spmi.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(Q8B_FAN_HOST_CFLAGS) -c $< -o $@

LINK_CFLAGS_q8b-fan = $(Q8B_FAN_HOST_CFLAGS)
LINK_GROUP_q8b-fan := \
    $(TEST_BLD)/q8b_spmi_production.o \
    $(TEST_BLD)/q8b_fan_production.o

# Aggregated fan suite (@os01-test link: fan-suite)
LINK_CFLAGS_fan-suite = $(FAN_CORE_HOST_CFLAGS)
LINK_GROUP_fan-suite := \
    $(TEST_BLD)/fan_core_production.o \
    $(TEST_BLD)/q8b_spmi_production.o \
    $(TEST_BLD)/q8b_fan_production.o

# VER-4: Architecture-neutral UDM platform bridge for serial/UART ports
SERIAL_UDM_HOST_CFLAGS := $(BOOT_HOST_CFLAGS) -D__KERNEL_ARCH_CPU_H__

$(TEST_BLD)/serial_udm_production.o: $(TESTS_DIR)/kernel/driver/serial_udm.c \
		$(TESTS_DIR)/kernel/include/driver/serial_udm.h \
		$(TESTS_DIR)/kernel/include/driver/uart.h \
		$(TESTS_DIR)/kernel/include/driver/uart_ns16550.h \
		$(TESTS_DIR)/kernel/include/driver/uart_pl011.h \
		$(TESTS_DIR)/kernel/include/driver/uart_geni.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(SERIAL_UDM_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/serial_udm_core_production.o: $(TESTS_DIR)/kernel/driver/serial_core.c \
		$(TESTS_DIR)/kernel/include/driver/uart.h \
		$(TESTS_DIR)/kernel/include/driver/serial.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(SERIAL_UDM_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/serial_udm_ns16550_production.o: $(TESTS_DIR)/kernel/driver/uart_ns16550.c \
		$(TESTS_DIR)/kernel/include/driver/uart_ns16550.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(SERIAL_UDM_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/serial_udm_pl011_production.o: $(TESTS_DIR)/kernel/driver/uart_pl011.c \
		$(TESTS_DIR)/kernel/include/driver/uart_pl011.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(SERIAL_UDM_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/serial_udm_geni_production.o: $(TESTS_DIR)/kernel/driver/uart_geni.c \
		$(TESTS_DIR)/kernel/include/driver/uart_geni.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(SERIAL_UDM_HOST_CFLAGS) -c $< -o $@

LINK_CFLAGS_serial-udm = $(SERIAL_UDM_HOST_CFLAGS)
LINK_GROUP_serial-udm := \
    $(TEST_BLD)/serial_udm_production.o \
    $(TEST_BLD)/serial_udm_core_production.o \
    $(TEST_BLD)/serial_udm_ns16550_production.o \
    $(TEST_BLD)/serial_udm_pl011_production.o \
    $(TEST_BLD)/serial_udm_geni_production.o \
    $(TEST_BLD)/device_core_production.o \
    $(TEST_BLD)/device_class_production.o \
    $(TEST_BLD)/device_inspect_production.o \
    $(TEST_BLD)/device_pm_production.o \
    $(TEST_BLD)/platform_bus_production.o \
    $(LIBC_OBJS)

# Aggregated serial suite (@os01-test link: serial-suite)
LINK_CFLAGS_serial-suite = $(SERIAL_UDM_HOST_CFLAGS)
LINK_GROUP_serial-suite := $(LINK_GROUP_serial-udm)

.PHONY: test-serial-udm
test-serial-udm: $(TEST_BLD)/test_serial_udm.elf
	$<
