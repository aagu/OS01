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
		$(TEST_MOCK)/kbd_include/fs/poll.h \
		$(TEST_MOCK)/kbd_include/time/timer.h \
		$(TEST_MOCK)/kbd_include/time/clockevent.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(KBD_HOST_CFLAGS) -c $< -o $@


# test_i8042_demux — generated via link: metadata (see mk/generated/test-link-rules.mk)
LINK_CFLAGS_i8042-demux = $(KBD_HOST_CFLAGS)
LINK_GROUP_i8042-demux = $(TEST_BLD)/i8042_production.o $(TEST_BLD)/input_arbitrate_production.o $(TEST_BLD)/ps2_kbd_production.o $(TEST_BLD)/keyboard_production.o $(TEST_BLD)/input_route_kbd_production.o $(TEST_BLD)/input_ps2_production.o


.PHONY: test_i8042_demux
test_i8042_demux: $(TEST_BLD)/test_i8042_demux.elf
	$<

$(TEST_BLD)/mouse_proto_production.o: $(TESTS_DIR)/kernel/driver/mouse_proto.c $(TESTS_DIR)/kernel/include/driver/mouse_proto.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(KERNEL_INC) -c $< -o $@


# test_mouse_proto — generated via link: metadata (see mk/generated/test-link-rules.mk)
LINK_CFLAGS_mouse-proto = $(HOST_CFLAGS) $(KERNEL_INC) -I$(TEST_INC)
LINK_GROUP_mouse-proto = $(TEST_BLD)/mouse_proto_production.o


.PHONY: test_mouse_proto
test_mouse_proto: $(TEST_BLD)/test_mouse_proto.elf
	$<

$(TEST_BLD)/ps2_mouse_production.o: $(TESTS_DIR)/kernel/arch/x86_64/driver/ps2_mouse.c $(TESTS_DIR)/kernel/include/driver/mouse.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(KBD_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/mouse_init_mouse_production.o: $(TESTS_DIR)/kernel/driver/mouse.c $(TESTS_DIR)/kernel/include/driver/mouse.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(KBD_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/mouse_init_ps2_production.o: $(TESTS_DIR)/kernel/driver/input_ps2.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(KBD_HOST_CFLAGS) -c $< -o $@


# test_mouse_init — generated via link: metadata (see mk/generated/test-link-rules.mk)
LINK_CFLAGS_mouse-init = $(KBD_HOST_CFLAGS)
LINK_GROUP_mouse-init = $(TEST_BLD)/ps2_mouse_production.o $(TEST_BLD)/mouse_init_mouse_production.o $(TEST_BLD)/input_route_kbd_production.o $(TEST_BLD)/mouse_init_ps2_production.o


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


# test_block_device_ops — generated via link: metadata (see mk/generated/test-link-rules.mk)
LINK_CFLAGS_block-device-ops = $(BLOCK_HOST_CFLAGS)
LINK_GROUP_block-device-ops = $(TEST_BLD)/blockdev_production.o $(TEST_BLD)/bcache_production.o $(TEST_BLD)/bcache_wait.o $(TEST_BLD)/arch6_bcache_runtime.o $(LIBC_OBJS)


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


# test_bcache — generated via link: metadata (see mk/generated/test-link-rules.mk)
LINK_CFLAGS_bcache = $(BCACHE_HOST_CFLAGS)
LINK_GROUP_bcache = $(TEST_BLD)/bcache_production.o $(TEST_BLD)/bcache_wait.o $(TEST_BLD)/arch6_bcache_runtime.o $(TEST_BLD)/blockdev_production.o $(LIBC_OBJS)
LINK_LDFLAGS_bcache = -Wl,--wrap=wait_queue_arm -Wl,--wrap=wait_queue_sleep


.PHONY: test-bcache
test-bcache: $(TEST_BLD)/test_bcache.elf
	$<

# ARCH-9 Phase B: PCI driver model & enumeration
PCI_HOST_CFLAGS := $(HOST_CFLAGS) -D_GNU_SOURCE -I$(TEST_MOCK) $(FRAMEWORK_INC) $(LIBC_INC) $(KERNEL_INC) \
    -include $(TEST_MOCK)/arch9/pci_runtime.h -DOS01_HOST_TEST

$(TEST_BLD)/device_core_production.o: $(TESTS_DIR)/kernel/device/core.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(PCI_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/device_devres_production.o: $(TESTS_DIR)/kernel/device/devres.c $(TESTS_DIR)/kernel/include/device/devres.h $(TESTS_DIR)/kernel/include/device/device.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(PCI_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/pci_core_production.o: $(TESTS_DIR)/kernel/bus/pci/core.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(PCI_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/pci_devres_production.o: $(TESTS_DIR)/kernel/bus/pci/devres.c $(TESTS_DIR)/kernel/include/bus/pci/devres.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(PCI_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/pci_devres_irq_production.o: $(TESTS_DIR)/kernel/bus/pci/devres.c $(TESTS_DIR)/kernel/include/bus/pci/devres.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(PCI_HOST_CFLAGS) -DOS01_UDM_SANDBOX_IRQ=1 -c $< -o $@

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


# test_pci_driver_model — generated via link: metadata (see mk/generated/test-link-rules.mk)
LINK_CFLAGS_pci-driver-model = $(PCI_HOST_CFLAGS)
LINK_GROUP_pci-driver-model = $(TEST_BLD)/device_core_production.o $(TEST_BLD)/device_devres_production.o $(TEST_BLD)/pci_bus_production.o $(TEST_BLD)/pci_core_production.o $(TEST_BLD)/pci_bar_production.o $(TEST_BLD)/pci_match_production.o $(TEST_BLD)/pci_platform_production.o $(LIBC_OBJS)


.PHONY: test-pci
test-pci: $(TEST_BLD)/test_pci_driver_model.elf
	$<

# AArch64 Phase-1: 4 KiB ECAM config space, BAR & ranges translation
LINK_CFLAGS_pci-extended-config = $(PCI_HOST_CFLAGS)
LINK_GROUP_pci-extended-config := \
    $(TEST_BLD)/device_core_production.o $(TEST_BLD)/device_devres_production.o \
    $(TEST_BLD)/pci_bus_production.o \
    $(TEST_BLD)/pci_core_production.o \
    $(TEST_BLD)/pci_bar_production.o \
    $(TEST_BLD)/pci_match_production.o \
    $(TEST_BLD)/pci_platform_production.o \
    $(TEST_BLD)/pci_msi_production.o \
    $(LIBC_OBJS)

.PHONY: test-pci-extended-config
test-pci-extended-config: $(TEST_BLD)/test_pci_extended_config_suite.elf
	$<

# Cross-arch PCI MSI / MSI-X core host unit tests
$(TEST_BLD)/pci_msi_production.o: $(TESTS_DIR)/kernel/bus/pci/msi.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(PCI_HOST_CFLAGS) -c $< -o $@



# ARCH-9 Phase B: x86 backend, resource access and IRQ preservation
BACKEND_HOST_CFLAGS := $(HOST_CFLAGS) -D_GNU_SOURCE -I$(TEST_MOCK) $(FRAMEWORK_INC) $(LIBC_INC) $(KERNEL_INC) \
    -include $(TEST_MOCK)/arch9/backend_runtime.h -DOS01_HOST_TEST

$(TEST_BLD)/x86_pci_production.o: $(TESTS_DIR)/kernel/arch/x86_64/bus/pci.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BACKEND_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/irq_production.o: $(TESTS_DIR)/kernel/intr/irq.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BACKEND_HOST_CFLAGS) -c $< -o $@


# test_pci_backend_irq — generated via link: metadata (see mk/generated/test-link-rules.mk)
LINK_CFLAGS_pci-backend-irq = $(BACKEND_HOST_CFLAGS)
LINK_GROUP_pci-backend-irq = $(TEST_BLD)/x86_pci_production.o $(TEST_BLD)/pci_bus_production.o $(TEST_BLD)/pci_core_production.o $(TEST_BLD)/pci_bar_production.o $(TEST_BLD)/pci_match_production.o $(TEST_BLD)/pci_platform_production.o $(TEST_BLD)/device_core_production.o $(TEST_BLD)/device_devres_production.o $(TEST_BLD)/irq_production.o $(LIBC_OBJS)
LINK_LDFLAGS_pci-backend-irq = -lpthread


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


# test_ahci_lifecycle — generated via link: metadata (see mk/generated/test-link-rules.mk)
LINK_CFLAGS_ahci-lifecycle = $(AHCI_HOST_CFLAGS)
LINK_GROUP_ahci-lifecycle = $(TEST_BLD)/ahci_production.o $(TEST_BLD)/ahci_lifecycle_production.o $(TEST_BLD)/blockdev_production.o $(TEST_BLD)/bcache_production.o $(TEST_BLD)/bcache_wait.o $(TEST_BLD)/arch6_bcache_runtime.o $(TEST_BLD)/device_core_production.o $(TEST_BLD)/device_devres_production.o $(TEST_BLD)/pci_devres_production.o $(TEST_BLD)/pci_bus_production.o $(TEST_BLD)/pci_core_production.o $(TEST_BLD)/pci_bar_production.o $(TEST_BLD)/pci_match_production.o $(TEST_BLD)/pci_platform_production.o $(LIBC_OBJS)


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


# test_device_boot — generated via link: metadata (see mk/generated/test-link-rules.mk)
LINK_CFLAGS_device-boot = $(BOOT_HOST_CFLAGS)
LINK_GROUP_device-boot = $(TEST_BLD)/device_boot_production.o $(TEST_BLD)/pci_bus_production.o $(TEST_BLD)/fs_boot_production.o $(TEST_BLD)/device_core_production.o $(TEST_BLD)/device_devres_production.o $(TEST_BLD)/blockdev_production.o $(TEST_BLD)/bcache_production.o $(TEST_BLD)/bcache_wait.o $(TEST_BLD)/arch6_bcache_runtime.o $(TEST_BLD)/pci_core_production.o $(TEST_BLD)/pci_bar_production.o $(TEST_BLD)/pci_match_production.o $(TEST_BLD)/pci_platform_production.o $(LIBC_OBJS)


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


# test_xhci_suite — generated via link: metadata (see mk/generated/test-link-rules.mk)
LINK_CFLAGS_xhci-suite = $(XHCI_HOST_CFLAGS)
LINK_GROUP_xhci-suite = $(TEST_BLD)/xhci_production.o $(TEST_BLD)/xhci_dma_production.o $(TEST_BLD)/xhci_pci_production.o $(TEST_BLD)/xhci_hub_production.o $(TEST_BLD)/xhci_hid_desc_production.o $(TEST_BLD)/xhci_msc_production.o $(TEST_BLD)/device_core_production.o $(TEST_BLD)/device_devres_production.o $(TEST_BLD)/pci_bus_production.o $(TEST_BLD)/pci_core_production.o $(TEST_BLD)/pci_devres_production.o $(TEST_BLD)/pci_bar_production.o $(TEST_BLD)/pci_match_production.o $(TEST_BLD)/pci_platform_production.o $(LIBC_OBJS)


.PHONY: test-xhci
test-xhci: $(TEST_BLD)/test_xhci_suite.elf
	$<

$(TEST_BLD)/xhci_msc_production.o: $(TESTS_DIR)/kernel/driver/xhci_msc.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(XHCI_HOST_CFLAGS) -c $< -o $@


.PHONY: test-xhci-phase3
test-xhci-phase3: $(TEST_BLD)/test_xhci_suite.elf
	$<

# Phase 4: USB devfs & lsusb
USB_DEVFS_HOST_CFLAGS := $(XHCI_HOST_CFLAGS) -D__SPINLOCK_H__


$(TEST_BLD)/usb_devfs_production.o: $(TESTS_DIR)/kernel/driver/usb_devfs.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(USB_DEVFS_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/lsusb_production.o: $(TESTS_DIR)/user/lsusb.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(USB_DEVFS_HOST_CFLAGS) -DLSUSB_NO_MAIN -c $< -o $@

# test_usb_devfs — generated via link: metadata (see mk/generated/test-link-rules.mk)
LINK_CFLAGS_usb-devfs = $(USB_DEVFS_HOST_CFLAGS)
LINK_GROUP_usb-devfs = $(TEST_BLD)/usb_devfs_production.o $(TEST_BLD)/lsusb_production.o $(TEST_BLD)/xhci_production.o $(TEST_BLD)/xhci_dma_production.o $(TEST_BLD)/xhci_pci_production.o $(TEST_BLD)/xhci_hub_production.o $(TEST_BLD)/xhci_hid_desc_production.o $(TEST_BLD)/device_core_production.o $(TEST_BLD)/device_devres_production.o $(TEST_BLD)/pci_bus_production.o $(TEST_BLD)/pci_core_production.o $(TEST_BLD)/pci_devres_production.o $(TEST_BLD)/pci_bar_production.o $(TEST_BLD)/pci_match_production.o $(TEST_BLD)/pci_platform_production.o $(LIBC_OBJS)


.PHONY: test-usb-devfs
test-usb-devfs: $(TEST_BLD)/test_usb_devfs.elf
	$<

# Phase 5: USB Hotplug Core Engine (USBHP-1 M1)
$(TEST_BLD)/xhci_hotplug_production.o: $(TESTS_DIR)/kernel/driver/xhci_hotplug.c \
    $(TESTS_DIR)/kernel/include/driver/xhci_hotplug.h \
    $(TESTS_DIR)/kernel/include/driver/xhci.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(USB_DEVFS_HOST_CFLAGS) -c $< -o $@

# test_usb_hotplug — generated via link: metadata (see mk/generated/test-link-rules.mk)
LINK_CFLAGS_usb-hotplug = $(USB_DEVFS_HOST_CFLAGS)
LINK_GROUP_usb-hotplug = $(TEST_BLD)/xhci_hotplug_production.o $(TEST_BLD)/usb_devfs_production.o $(TEST_BLD)/xhci_production.o $(TEST_BLD)/xhci_dma_production.o $(TEST_BLD)/xhci_pci_production.o $(TEST_BLD)/xhci_hub_production.o $(TEST_BLD)/xhci_hid_desc_production.o $(TEST_BLD)/xhci_hid_production.o $(TEST_BLD)/usb_hid_report_production.o $(TEST_BLD)/device_core_production.o $(TEST_BLD)/device_devres_production.o $(TEST_BLD)/device_class_production.o $(TEST_BLD)/device_pm_production.o $(TEST_BLD)/usb_bus_production.o $(TEST_BLD)/pci_bus_production.o $(TEST_BLD)/pci_core_production.o $(TEST_BLD)/pci_devres_production.o $(TEST_BLD)/pci_bar_production.o $(TEST_BLD)/pci_match_production.o $(TEST_BLD)/pci_platform_production.o $(LIBC_OBJS)

.PHONY: test-usb-hotplug
test-usb-hotplug: $(TEST_BLD)/test_usb_hotplug.elf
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

# xHCI extended suite (TEST-2: 7 sources -> 1 binary).  The RP1 and Q8B
# device-attach flavors need their own mock bindings for the shared xHCI
# frontend seams while the DMA/HID groups exercise the real xhci.c, so
# rp1_xhci.c / q8b_xhci.c / xhci_platform.c / xhci_msc.c are compiled
# twice more with -D renames (rp1x_ / q8bx_ prefixes).
$(TEST_BLD)/rp1x_xhci_production.o: $(TESTS_DIR)/kernel/arch/aarch64/driver/rp1_xhci.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/rp1_xhci.h \
		$(TESTS_DIR)/kernel/include/driver/xhci.h \
		$(TESTS_DIR)/kernel/include/driver/xhci_platform.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(XHCI_HOST_CFLAGS) \
	  -Dxhci_unpublish_controller=rp1x_xhci_unpublish_controller \
	  -Daarch64_boot_mmio_ctx_init=rp1x_aarch64_boot_mmio_ctx_init \
	  -Daarch64_boot_mmio_map=rp1x_aarch64_boot_mmio_map \
	  -Dxhci_dwc3_check_host=rp1x_dwc3_check_host \
	  -Dxhci_platform_prepare=rp1x_xhci_platform_prepare \
	  -Dxhci_platform_register_bind=rp1x_xhci_platform_register_bind \
	  -Dxhci_platform_start=rp1x_xhci_platform_start \
	  -c $< -o $@

$(TEST_BLD)/q8bx_xhci_attach_production.o: \
		$(TESTS_DIR)/kernel/arch/aarch64/driver/q8b_xhci.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/q8b_xhci.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/q8b_platform_res.h \
		$(TESTS_DIR)/shared/include/arch/aarch64/q8b_usb_profile.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/xhci_dma.h \
		$(TESTS_DIR)/kernel/include/driver/xhci.h \
		$(TESTS_DIR)/kernel/include/driver/xhci_platform.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(XHCI_HOST_CFLAGS) \
	  -Dxhci_unpublish_controller=q8bx_xhci_unpublish_controller \
	  -Dxhci_dwc3_check_host=q8bx_dwc3_check_host \
	  -Dxhci_platform_prepare=q8bx_xhci_platform_prepare \
	  -Dxhci_platform_register_bind=q8bx_xhci_platform_register_bind \
	  -Dxhci_platform_start=q8bx_xhci_platform_start \
	  -c $< -o $@

# RP1-flavor platform xHCI frontend (read spy kept; frontend seams renamed)
$(TEST_BLD)/rp1x_xhci_platform_production.o: $(TESTS_DIR)/kernel/driver/xhci_platform.c \
		$(TESTS_DIR)/kernel/include/driver/xhci_platform.h \
		$(TESTS_DIR)/kernel/include/driver/xhci.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(XHCI_HOST_CFLAGS) -DOS01_XHCI_PLATFORM_READ_SPY \
	  -Dxhci_dwc3_check_host=rp1x_dwc3_check_host \
	  -Dxhci_platform_prepare=rp1x_xhci_platform_prepare \
	  -Dxhci_platform_register_bind=rp1x_xhci_platform_register_bind \
	  -Dxhci_platform_start=rp1x_xhci_platform_start \
	  -Dxhci_alloc_dma=rp1x_xhci_alloc_dma \
	  -Dxhci_free_dma=rp1x_xhci_free_dma \
	  -Dxhci_parse_capabilities=rp1x_xhci_parse_capabilities \
	  -Dxhci_probe_ports=rp1x_xhci_probe_ports \
	  -Dxhci_program_rings=rp1x_xhci_program_rings \
	  -Dxhci_publish_controller=rp1x_xhci_publish_controller \
	  -Dxhci_reset=rp1x_xhci_reset \
	  -Dxhci_run=rp1x_xhci_run \
	  -Dxhci_stop=rp1x_xhci_stop \
	  -Dxhci_test_platform_read32=rp1x_test_platform_read32 \
	  -c $< -o $@

# Q8B-flavor platform xHCI frontend (read spy kept; frontend seams renamed)
$(TEST_BLD)/q8bx_xhci_platform_production.o: $(TESTS_DIR)/kernel/driver/xhci_platform.c \
		$(TESTS_DIR)/kernel/include/driver/xhci_platform.h \
		$(TESTS_DIR)/kernel/include/driver/xhci.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(XHCI_HOST_CFLAGS) -DOS01_XHCI_PLATFORM_READ_SPY \
	  -Dxhci_dwc3_check_host=q8bx_dwc3_check_host \
	  -Dxhci_platform_prepare=q8bx_xhci_platform_prepare \
	  -Dxhci_platform_register_bind=q8bx_xhci_platform_register_bind \
	  -Dxhci_platform_start=q8bx_xhci_platform_start \
	  -Dxhci_alloc_dma=q8bx_xhci_alloc_dma \
	  -Dxhci_free_dma=q8bx_xhci_free_dma \
	  -Dxhci_parse_capabilities=q8bx_xhci_parse_capabilities \
	  -Dxhci_probe_ports=q8bx_xhci_probe_ports \
	  -Dxhci_program_rings=q8bx_xhci_program_rings \
	  -Dxhci_publish_controller=q8bx_xhci_publish_controller \
	  -Dxhci_reset=q8bx_xhci_reset \
	  -Dxhci_run=q8bx_xhci_run \
	  -Dxhci_stop=q8bx_xhci_stop \
	  -Dxhci_test_platform_read32=q8bx_test_platform_read32 \
	  -c $< -o $@

# xHCI Boot HID runtime service production (binding, monitor, disconnect, teardown)
$(TEST_BLD)/xhci_hid_production.o: $(TESTS_DIR)/kernel/driver/xhci_hid.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(XHCI_HOST_CFLAGS) -c $< -o $@

# Q8B-flavor MSC storage frontend (transfer/transport seams renamed;
# xhci_controller_count/get, device_fail_unsafe and register_subsys_deps
# stay plain so both flavors resolve the shared suite dispatchers)
$(TEST_BLD)/q8bx_xhci_msc_production.o: $(TESTS_DIR)/kernel/driver/xhci_msc.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(XHCI_HOST_CFLAGS) \
	  -Dusb_msc_probe=q8bx_usb_msc_probe \
	  -Dxhci_bulk_transfer=q8bx_xhci_bulk_transfer \
	  -Dxhci_clear_halt=q8bx_xhci_clear_halt \
	  -Dxhci_control_no_data=q8bx_xhci_control_no_data \
	  -Dxhci_recover_bulk_timeout=q8bx_xhci_recover_bulk_timeout \
	  -Dxhci_slot_transport_usable=q8bx_xhci_slot_transport_usable \
	  -Dxhci_speed_class=q8bx_xhci_speed_class \
	  -Dxhci_stop=q8bx_xhci_stop \
	  -Dxhci_msc_probe_controller=q8bx_xhci_msc_probe_controller \
	  -Dxhci_msc_attach_slot=q8bx_xhci_msc_attach_slot \
	  -Dxhci_msc_detach_slot=q8bx_xhci_msc_detach_slot \
	  -Dxhci_msc__test_register=q8bx_xhci_msc__test_register \
	  -c $< -o $@

# test_xhci_ext_suite — aggregated RP1/Q8B/DMA/HID xHCI suite
LINK_CFLAGS_xhci-ext-suite = $(XHCI_HOST_CFLAGS)
LINK_GROUP_xhci-ext-suite := \
    $(TEST_BLD)/xhci_production.o \
    $(TEST_BLD)/xhci_dma_production.o \
    $(TEST_BLD)/xhci_pci_production.o \
    $(TEST_BLD)/xhci_hub_production.o \
    $(TEST_BLD)/xhci_hid_desc_production.o \
    $(TEST_BLD)/xhci_hid_production.o \
    $(TEST_BLD)/usb_hid_report_production.o \
    $(TEST_BLD)/xhci_msc_production.o \
    $(TEST_BLD)/q8bx_xhci_msc_production.o \
    $(TEST_BLD)/aarch64_xhci_dma_production.o \
    $(TEST_BLD)/rp1x_xhci_production.o \
    $(TEST_BLD)/q8bx_xhci_attach_production.o \
    $(TEST_BLD)/rp1x_xhci_platform_production.o \
    $(TEST_BLD)/q8bx_xhci_platform_production.o \
    $(TEST_BLD)/dtb_parse_rp1_production.o \
    $(TEST_BLD)/rp1_pcie_production.o \
    $(TEST_BLD)/rp1_pcie_hw_production.o \
    $(TEST_BLD)/q8b_platform_res_production.o \
    $(TEST_BLD)/q8b_xhci_resources_production.o \
    $(TEST_BLD)/device_core_production.o $(TEST_BLD)/device_devres_production.o \
    $(TEST_BLD)/device_class_production.o \
    $(TEST_BLD)/device_pm_production.o \
    $(TEST_BLD)/usb_bus_production.o \
    $(TEST_BLD)/platform_bus_production.o \
    $(TEST_BLD)/subsys_production.o \
    $(TEST_BLD)/cpumask_production.o \
    $(TEST_BLD)/pci_bus_production.o \
    $(TEST_BLD)/pci_core_production.o \
	$(TEST_BLD)/pci_devres_production.o \
    $(TEST_BLD)/pci_bar_production.o \
    $(TEST_BLD)/pci_match_production.o \
    $(TEST_BLD)/pci_platform_production.o \
    $(LIBC_OBJS)

.PHONY: test-xhci-ext-suite test_xhci_ext_suite
test-xhci-ext-suite test_xhci_ext_suite: $(TEST_BLD)/test_xhci_ext_suite.elf
	$<

# xHCI DMA ops production (shared: real suites + ext-suite)
$(TEST_BLD)/xhci_dma_production.o: $(TESTS_DIR)/kernel/driver/xhci_dma.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(XHCI_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/aarch64_xhci_dma_production.o: $(TESTS_DIR)/kernel/arch/aarch64/driver/xhci_dma.c \
		$(TESTS_DIR)/kernel/include/arch/cache.h \
		$(TESTS_DIR)/kernel/include/arch/barrier.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(XHCI_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/dtb_parse_rp1_production.o: $(TESTS_DIR)/kernel/arch/aarch64/platform/dtb_parse_rp1.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(XHCI_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/rp1_pcie_production.o: $(TESTS_DIR)/kernel/arch/aarch64/bus/rp1_pcie.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(XHCI_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/rp1_pcie_hw_production.o: \
		$(TESTS_DIR)/kernel/arch/aarch64/bus/rp1_pcie_hw.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/rp1_pcie.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/rp1_xhci.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/boot_mmio.h \
		$(TESTS_DIR)/shared/include/core/bootinfo.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(XHCI_HOST_CFLAGS) -c $< -o $@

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

$(TEST_BLD)/sky1_xhci_production.o: \
		$(TESTS_DIR)/kernel/arch/aarch64/driver/sky1_xhci.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/sky1_xhci.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/xhci_dma.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/boot_mmio.h \
		$(TESTS_DIR)/kernel/include/driver/xhci.h \
		$(TESTS_DIR)/kernel/include/driver/xhci_platform.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(XHCI_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/sky1_xhci_platform_production.o: \
		$(TESTS_DIR)/kernel/driver/xhci_platform.c \
		$(TESTS_DIR)/kernel/include/driver/xhci_platform.h \
		$(TESTS_DIR)/kernel/include/driver/xhci.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(XHCI_HOST_CFLAGS) -c $< -o $@

LINK_CFLAGS_sky1-xhci = $(XHCI_HOST_CFLAGS)
SMMUV3_HOST_CFLAGS := $(HOST_CFLAGS) $(KERNEL_INC) $(LIBC_INC) -DOS01_HOST_TEST

$(TEST_BLD)/smmuv3_check_production.o: \
		$(TESTS_DIR)/kernel/arch/aarch64/driver/smmuv3_check.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/smmuv3_check.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(SMMUV3_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/smmuv3_acpi_parse_production.o: \
		$(TESTS_DIR)/shared/src/acpi_parse.c \
		$(TESTS_DIR)/shared/include/arch/aarch64/acpi.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(SMMUV3_HOST_CFLAGS) -c $< -o $@

LINK_CFLAGS_aarch64-smmuv3 = $(SMMUV3_HOST_CFLAGS)
LINK_GROUP_aarch64-smmuv3 := \
    $(TEST_BLD)/smmuv3_check_production.o \
    $(TEST_BLD)/smmuv3_acpi_parse_production.o \
    $(LIBC_OBJS)

LINK_GROUP_sky1-xhci := \
    $(TEST_BLD)/sky1_xhci_production.o \
    $(TEST_BLD)/sky1_xhci_platform_production.o \
    $(TEST_BLD)/aarch64_xhci_dma_production.o \
    $(TEST_BLD)/device_core_production.o \
    $(TEST_BLD)/device_devres_production.o \
    $(TEST_BLD)/device_class_production.o \
    $(TEST_BLD)/device_pm_production.o \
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


# AArch64 loader early-MMIO FDT walker (roadmap P2 hardcode item:
# head.S Device block slots come from the platform via boot_context).
$(TEST_BLD)/aarch64_fdt_early_production.o: \
		$(TESTS_DIR)/boot/uefi/arch/aarch64/fdt_early.c \
		$(TESTS_DIR)/boot/uefi/arch/aarch64/loader.h \
		$(TESTS_DIR)/shared/include/arch/aarch64/handoff_layout.h \
		$(TESTS_DIR)/shared/include/arch/aarch64/boot_layout.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(KERNEL_INC) -c $< -o $@


# UEFI ESP /config.txt parser (no firmware dependencies)
$(TEST_BLD)/uefi_boot_config.o: $(TESTS_DIR)/boot/uefi/boot_config.c \
		$(TESTS_DIR)/boot/uefi/boot_config.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(LIBC_INC) -c $< -o $@


# Aggregated boot loader suite (@os01-test link: boot-loader-suite)
LINK_CFLAGS_boot-loader-suite = $(HOST_CFLAGS) $(FRAMEWORK_INC) $(LIBC_INC) $(KERNEL_INC)
LINK_GROUP_boot-loader-suite := \
    $(TEST_BLD)/aarch64_boot_elf_default.o \
    $(TEST_BLD)/aarch64_boot_elf_alt.o \
    $(TEST_BLD)/aarch64_fdt_early_production.o \
    $(TEST_BLD)/uefi_boot_config.o \
    $(TEST_BLD)/aarch64_uefi_boot_memory.o \
    $(TEST_BLD)/uefi_boot_device.o

# AArch64 UEFI boot memory & DTB window safety checks
$(TEST_BLD)/aarch64_uefi_boot_memory.o: \
		$(TESTS_DIR)/boot/uefi/arch/aarch64/boot_memory.c \
		$(TESTS_DIR)/boot/uefi/arch/aarch64/loader.h \
		$(TESTS_DIR)/shared/include/arch/aarch64/uefi_memory_map.h \
		$(TESTS_DIR)/shared/include/core/bootinfo.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(KERNEL_INC) -c $< -o $@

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



# UDM-1: Unified device core, resource model & multi-bus coordinator


# UDM-2: Multi-bus integration (PCI / Platform / USB / VirtIO)


# UDM-3: Five device classes, unified devfs publishing & Inspect snapshot
$(TEST_BLD)/device_class_production.o: $(TESTS_DIR)/kernel/device/class.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/device_inspect_production.o: $(TESTS_DIR)/kernel/device/inspect.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT_HOST_CFLAGS) -c $< -o $@



# UDM-4: Dynamic hot-unplug & device-tree power management
$(TEST_BLD)/device_pm_production.o: $(TESTS_DIR)/kernel/device/pm.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT_HOST_CFLAGS) -c $< -o $@


# Aggregated UDM suite (@os01-test link: udm-suite)
LINK_CFLAGS_udm-suite = $(BOOT_HOST_CFLAGS)
LINK_GROUP_udm-suite := \
    $(TEST_BLD)/device_core_production.o $(TEST_BLD)/device_devres_production.o \
    $(TEST_BLD)/pci_bus_production.o \
    $(TEST_BLD)/platform_bus_production.o \
    $(TEST_BLD)/usb_bus_production.o \
    $(TEST_BLD)/virtio_bus_production.o \
    $(TEST_BLD)/pci_core_production.o \
    $(TEST_BLD)/pci_bar_production.o \
    $(TEST_BLD)/pci_match_production.o \
    $(TEST_BLD)/pci_platform_production.o \
    $(LIBC_OBJS) \
    $(TEST_BLD)/device_class_production.o \
    $(TEST_BLD)/device_inspect_production.o \
    $(TEST_BLD)/device_pm_production.o \
    $(TEST_BLD)/device_boot_production.o \
    $(TEST_BLD)/blockdev_production.o \
    $(TEST_BLD)/bcache_production.o \
    $(TEST_BLD)/bcache_wait.o \
    $(TEST_BLD)/arch6_bcache_runtime.o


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
    $(TEST_BLD)/device_core_production.o $(TEST_BLD)/device_devres_production.o \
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
    $(TEST_BLD)/device_core_production.o $(TEST_BLD)/device_devres_production.o \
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


# Aggregated SDHCI / SD-card / Q8B SDCC2 suite (@os01-test link: sdhci-suite)
LINK_CFLAGS_sdhci-suite = $(SDHCI_HOST_CFLAGS)
LINK_LDFLAGS_sdhci-suite = -lpthread
LINK_GROUP_sdhci-suite := \
    $(TEST_BLD)/sdhci_production.o \
    $(TEST_BLD)/sd_card_production.o \
    $(TEST_BLD)/q8b_rpmh_production.o \
    $(TEST_BLD)/q8b_sdhci_production.o \
    $(TEST_BLD)/q8b_platform_res_production.o \
    $(TEST_BLD)/blockdev_production.o \
    $(TEST_BLD)/bcache_production.o \
    $(TEST_BLD)/bcache_wait.o \
    $(TEST_BLD)/arch6_bcache_runtime.o \
    $(TEST_BLD)/device_core_production.o $(TEST_BLD)/device_devres_production.o \
    $(TEST_BLD)/platform_bus_production.o \
    $(LIBC_OBJS)


# Architecture-neutral fan core driver
FAN_CORE_HOST_CFLAGS := $(HOST_CFLAGS) -D_GNU_SOURCE -I$(TEST_MOCK) $(FRAMEWORK_INC) $(LIBC_INC) $(KERNEL_INC) -DOS01_HOST_TEST

$(TEST_BLD)/fan_core_production.o: $(TESTS_DIR)/kernel/driver/fan.c \
		$(TESTS_DIR)/kernel/include/driver/fan.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(FAN_CORE_HOST_CFLAGS) -c $< -o $@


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


# Aggregated fan suite (@os01-test link: fan-suite)
LINK_CFLAGS_fan-suite = $(FAN_CORE_HOST_CFLAGS) -I$(TESTS_DIR)/user/fand
LINK_GROUP_fan-suite := \
    $(TEST_BLD)/fan_core_production.o \
    $(TEST_BLD)/q8b_spmi_production.o \
    $(TEST_BLD)/q8b_fan_production.o \
    $(TEST_BLD)/fand_curve_host.o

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


# Aggregated serial suite (@os01-test link: serial-suite)
LINK_CFLAGS_serial-suite = $(SERIAL_UDM_HOST_CFLAGS)
LINK_GROUP_serial-suite := \
    $(TEST_BLD)/serial_udm_production.o \
    $(TEST_BLD)/serial_udm_core_production.o \
    $(TEST_BLD)/serial_udm_ns16550_production.o \
    $(TEST_BLD)/serial_udm_pl011_production.o \
    $(TEST_BLD)/serial_udm_geni_production.o \
    $(TEST_BLD)/device_core_production.o $(TEST_BLD)/device_devres_production.o \
    $(TEST_BLD)/device_class_production.o \
    $(TEST_BLD)/device_inspect_production.o \
    $(TEST_BLD)/device_pm_production.o \
    $(TEST_BLD)/platform_bus_production.o \
    $(TEST_BLD)/pci_bus_production.o \
    $(TEST_BLD)/pci_core_production.o \
    $(TEST_BLD)/pci_bar_production.o \
    $(TEST_BLD)/pci_match_production.o \
    $(TEST_BLD)/pci_platform_production.o \
    $(LIBC_OBJS) \
    $(TEST_BLD)/mock_kernel.o


# ── OSREF-4: UDM devres + Mock PCI/IRQ/DMA Driver Sandbox (real CONFIG_KERNEL_LOCKDEP=1) ──
UDM_SANDBOX_CFLAGS := $(HOST_CFLAGS) -DCONFIG_KERNEL_LOCKDEP=1 -DOS01_UDM_SANDBOX_IRQ=1 \
    -I$(TEST_MOCK) -I$(TEST_INC) $(LIBC_INC) $(KERNEL_INC) \
    -include $(TEST_MOCK)/udm_sandbox_runtime.h

$(TEST_BLD)/udm_ld_lockdep.o: $(TESTS_DIR)/kernel/sync/lockdep.c \
        $(TESTS_DIR)/kernel/include/sync/lockdep.h $(TESTS_DIR)/kernel/include/sync/lockdep_spin.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) -DCONFIG_KERNEL_LOCKDEP=1 $(KERNEL_INC) -I$(TEST_INC) -c $< -o $@

$(TEST_BLD)/udm_ld_sandbox.o: $(TEST_MOCK)/udm_sandbox.c $(TEST_MOCK)/udm_sandbox.h $(TEST_MOCK)/udm_sandbox_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(UDM_SANDBOX_CFLAGS) -c $< -o $@

$(TEST_BLD)/udm_ld_device_core.o: $(TESTS_DIR)/kernel/device/core.c $(TEST_MOCK)/udm_sandbox_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(UDM_SANDBOX_CFLAGS) -c $< -o $@

$(TEST_BLD)/udm_ld_device_devres.o: $(TESTS_DIR)/kernel/device/devres.c $(TEST_MOCK)/udm_sandbox_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(UDM_SANDBOX_CFLAGS) -c $< -o $@

$(TEST_BLD)/udm_ld_device_class.o: $(TESTS_DIR)/kernel/device/class.c $(TEST_MOCK)/udm_sandbox_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(UDM_SANDBOX_CFLAGS) -c $< -o $@

$(TEST_BLD)/udm_ld_device_pm.o: $(TESTS_DIR)/kernel/device/pm.c $(TEST_MOCK)/udm_sandbox_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(UDM_SANDBOX_CFLAGS) -c $< -o $@

$(TEST_BLD)/udm_ld_pci_bus.o: $(TESTS_DIR)/kernel/bus/pci/bus.c $(TEST_MOCK)/udm_sandbox_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(UDM_SANDBOX_CFLAGS) -c $< -o $@

$(TEST_BLD)/udm_ld_pci_core.o: $(TESTS_DIR)/kernel/bus/pci/core.c $(TEST_MOCK)/udm_sandbox_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(UDM_SANDBOX_CFLAGS) -c $< -o $@

$(TEST_BLD)/udm_ld_pci_devres.o: $(TESTS_DIR)/kernel/bus/pci/devres.c $(TESTS_DIR)/kernel/include/bus/pci/devres.h $(TEST_MOCK)/udm_sandbox_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(UDM_SANDBOX_CFLAGS) -c $< -o $@

$(TEST_BLD)/udm_ld_pci_bar.o: $(TESTS_DIR)/kernel/bus/pci/bar.c $(TEST_MOCK)/udm_sandbox_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(UDM_SANDBOX_CFLAGS) -c $< -o $@

$(TEST_BLD)/udm_ld_pci_match.o: $(TESTS_DIR)/kernel/bus/pci/match.c $(TEST_MOCK)/udm_sandbox_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(UDM_SANDBOX_CFLAGS) -c $< -o $@

$(TEST_BLD)/udm_ld_pci_platform.o: $(TESTS_DIR)/kernel/bus/pci/platform.c $(TEST_MOCK)/udm_sandbox_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(UDM_SANDBOX_CFLAGS) -c $< -o $@

$(TEST_BLD)/udm_ld_platform_bus.o: $(TESTS_DIR)/kernel/bus/platform/core.c $(TEST_MOCK)/udm_sandbox_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(UDM_SANDBOX_CFLAGS) -c $< -o $@

$(TEST_BLD)/udm_ld_serial_udm.o: $(TESTS_DIR)/kernel/driver/serial_udm.c $(TEST_MOCK)/udm_sandbox_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(UDM_SANDBOX_CFLAGS) -c $< -o $@

$(TEST_BLD)/udm_ld_serial_core.o: $(TESTS_DIR)/kernel/driver/serial_core.c $(TEST_MOCK)/udm_sandbox_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(UDM_SANDBOX_CFLAGS) -c $< -o $@

$(TEST_BLD)/udm_ld_xhci.o: $(TESTS_DIR)/kernel/driver/xhci.c $(TEST_MOCK)/udm_sandbox_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(UDM_SANDBOX_CFLAGS) -c $< -o $@

$(TEST_BLD)/udm_ld_xhci_dma.o: $(TESTS_DIR)/kernel/driver/xhci_dma.c $(TEST_MOCK)/udm_sandbox_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(UDM_SANDBOX_CFLAGS) -c $< -o $@

$(TEST_BLD)/udm_ld_xhci_pci.o: $(TESTS_DIR)/kernel/driver/xhci_pci.c $(TEST_MOCK)/udm_sandbox_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(UDM_SANDBOX_CFLAGS) -c $< -o $@

$(TEST_BLD)/udm_ld_xhci_hub.o: $(TESTS_DIR)/kernel/driver/xhci_hub.c $(TEST_MOCK)/udm_sandbox_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(UDM_SANDBOX_CFLAGS) -c $< -o $@

$(TEST_BLD)/udm_ld_xhci_hid_desc.o: $(TESTS_DIR)/kernel/driver/xhci_hid_desc.c $(TEST_MOCK)/udm_sandbox_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(UDM_SANDBOX_CFLAGS) -c $< -o $@


LINK_CFLAGS_udm-driver-sandbox = $(UDM_SANDBOX_CFLAGS)
LINK_GROUP_udm-driver-sandbox := \
    $(TEST_BLD)/udm_ld_lockdep.o \
    $(TEST_BLD)/udm_ld_sandbox.o \
    $(TEST_BLD)/udm_ld_device_core.o \
    $(TEST_BLD)/udm_ld_device_devres.o \
    $(TEST_BLD)/udm_ld_device_class.o \
    $(TEST_BLD)/udm_ld_device_pm.o \
    $(TEST_BLD)/udm_ld_pci_bus.o \
    $(TEST_BLD)/udm_ld_pci_core.o \
	$(TEST_BLD)/udm_ld_pci_devres.o \
    $(TEST_BLD)/udm_ld_pci_bar.o \
    $(TEST_BLD)/udm_ld_pci_match.o \
    $(TEST_BLD)/udm_ld_pci_platform.o \
    $(TEST_BLD)/udm_ld_platform_bus.o \
    $(TEST_BLD)/udm_ld_serial_udm.o \
    $(TEST_BLD)/udm_ld_serial_core.o \
    $(TEST_BLD)/udm_ld_xhci.o \
    $(TEST_BLD)/udm_ld_xhci_dma.o \
    $(TEST_BLD)/udm_ld_xhci_pci.o \
    $(TEST_BLD)/udm_ld_xhci_hub.o \
    $(TEST_BLD)/udm_ld_xhci_hid_desc.o


# ── uACPI 7.0.0 Barebones + ACPI IOVA host test (AML-1) ──────
UACPI_HOST_CFLAGS := $(HOST_CFLAGS) -DOS01_HOST_TEST -DUACPI_OVERRIDE_CONFIG -DUACPI_BAREBONES_MODE \
	-Wno-unused-parameter -I$(TESTS_DIR)/thirdpart/uacpi/include \
	-I$(TESTS_DIR)/config/uacpi $(KERNEL_INC)

UACPI_BAREBONES_SRCS := tables.c uacpi.c utilities.c stdlib.c types.c
UACPI_BAREBONES_OBJS := $(patsubst %.c,$(TEST_BLD)/uacpi_bb_%.o,$(UACPI_BAREBONES_SRCS))

$(TEST_BLD)/uacpi_bb_%.o: $(TESTS_DIR)/thirdpart/uacpi/source/%.c $(TESTS_DIR)/config/uacpi/uacpi_config.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(UACPI_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/uacpi_bb_iova.o: $(TESTS_DIR)/kernel/acpi/acpi_iova.c $(TESTS_DIR)/kernel/include/acpi/acpi_iova.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(UACPI_HOST_CFLAGS) -c $< -o $@

LINK_CFLAGS_uacpi-barebones = $(UACPI_HOST_CFLAGS)
LINK_GROUP_uacpi-barebones := $(UACPI_BAREBONES_OBJS) $(TEST_BLD)/uacpi_bb_iova.o

# ── uACPI 7.0.0 OSL sync & workqueue deterministic concurrency test (AML-2) ──
UACPI_SYNC_CFLAGS := $(CONC_RUNTIME_CFLAGS) -DOS01_HOST_TEST

$(TEST_BLD)/uacpi_sync_semaphore.o: $(TESTS_DIR)/kernel/sync/semaphore.c \
		$(TESTS_DIR)/kernel/include/sync/semaphore.h $(TEST_MOCK)/det_conc_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(UACPI_SYNC_CFLAGS) -c $< -o $@

$(TEST_BLD)/uacpi_sync_acpi_wq.o: $(TESTS_DIR)/kernel/acpi/acpi_wq.c \
		$(TESTS_DIR)/kernel/include/acpi/acpi_wq.h $(TEST_MOCK)/det_conc_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(UACPI_SYNC_CFLAGS) -c $< -o $@

LINK_CFLAGS_uacpi-osal-sync = $(UACPI_SYNC_CFLAGS)
LINK_GROUP_uacpi-osal-sync := \
	$(TEST_BLD)/uacpi_sync_semaphore.o \
	$(TEST_BLD)/uacpi_sync_acpi_wq.o \
	$(TEST_BLD)/conc_wait_production.o \
	$(TEST_BLD)/conc_futex_stubs.o \
	$(TEST_BLD)/conc_det_sched.o \
	$(TEST_BLD)/conc_lockdep_core.o

# ── uACPI 7.0.0 Full-Mode AML eval + _PRT + PCI RMW host test (AML-2) ───────
UACPI_FULL_HOST_CFLAGS := $(HOST_CFLAGS) -DOS01_HOST_TEST -DOS01_HAS_AML=1 -DUACPI_OVERRIDE_CONFIG \
	-Wno-unused-parameter -I$(TESTS_DIR)/thirdpart/uacpi/include \
	-I$(TESTS_DIR)/config/uacpi $(KERNEL_INC)

UACPI_FULL_SRCS := \
	default_handlers.c event.c interpreter.c io.c mutex.c namespace.c \
	notify.c opcodes.c opregion.c osi.c registers.c resources.c \
	sleep.c stdlib.c tables.c types.c uacpi.c utilities.c
UACPI_FULL_OBJS := $(patsubst %.c,$(TEST_BLD)/uacpi_full_%.o,$(UACPI_FULL_SRCS))

$(TEST_BLD)/uacpi_full_%.o: $(TESTS_DIR)/thirdpart/uacpi/source/%.c $(TESTS_DIR)/config/uacpi/uacpi_config.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(UACPI_FULL_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/uacpi_full_prt.o: $(TESTS_DIR)/kernel/acpi/acpi_prt.c $(TESTS_DIR)/kernel/include/acpi/acpi_core.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(UACPI_FULL_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/uacpi_full_crs.o: $(TESTS_DIR)/kernel/acpi/acpi_crs.c $(TESTS_DIR)/kernel/include/acpi/acpi_core.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(UACPI_FULL_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/uacpi_full_pci_cfg_rw.o: $(TESTS_DIR)/kernel/bus/pci/pci_cfg_rw.c $(TESTS_DIR)/kernel/include/bus/pci/pci_cfg_rw.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) -DOS01_HOST_TEST -include $(TEST_MOCK)/test_platform.h \
		-D__SPINLOCK_H__ -D__KERNEL_ARCH_CPU_H__ -I$(TEST_MOCK) $(KERNEL_INC) -c $< -o $@

LINK_CFLAGS_uacpi-aml-eval = $(UACPI_FULL_HOST_CFLAGS)
LINK_GROUP_uacpi-aml-eval := \
	$(UACPI_FULL_OBJS) \
	$(TEST_BLD)/uacpi_bb_iova.o \
	$(TEST_BLD)/uacpi_full_prt.o \
	$(TEST_BLD)/uacpi_full_crs.o \
	$(TEST_BLD)/uacpi_full_pci_cfg_rw.o

# ── AArch64 UEFI ACPI handoff packing host test (AML-3) ─────────────────────
AARCH64_ACPI_HANDOFF_CFLAGS := $(HOST_CFLAGS) -DOS01_HOST_TEST \
	-DAARCH64_BOOT_BLOCK_BASE=0x40000000 -Wno-unused-function \
	$(KERNEL_INC) $(LIBC_INC)

$(TEST_BLD)/a64_handoff_acpi_early.o: $(TESTS_DIR)/boot/uefi/arch/aarch64/acpi_early.c \
		$(TESTS_DIR)/shared/include/arch/aarch64/acpi.h $(TESTS_DIR)/boot/uefi/arch/aarch64/loader.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(AARCH64_ACPI_HANDOFF_CFLAGS) -c $< -o $@

$(TEST_BLD)/a64_handoff_acpi_parse.o: $(TESTS_DIR)/shared/src/acpi_parse.c \
		$(TESTS_DIR)/shared/include/arch/aarch64/acpi.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(AARCH64_ACPI_HANDOFF_CFLAGS) -c $< -o $@

LINK_CFLAGS_aarch64-acpi-handoff = $(AARCH64_ACPI_HANDOFF_CFLAGS)
LINK_GROUP_aarch64-acpi-handoff := \
	$(TEST_BLD)/a64_handoff_acpi_early.o \
	$(TEST_BLD)/a64_handoff_acpi_parse.o

# ── OPI6P-M4 ACPI ThermalZone._TMP & ACPI Fan host test ─────────────────────
ACPI_THERMAL_FAN_HOST_CFLAGS := $(FAN_CORE_HOST_CFLAGS) -DOS01_HAS_AML=1 -DUACPI_OVERRIDE_CONFIG \
	-Wno-unused-parameter -I$(TESTS_DIR)/thirdpart/uacpi/include -I$(TESTS_DIR)/config/uacpi

$(TEST_BLD)/acpi_thermal_host.o: $(TESTS_DIR)/kernel/acpi/acpi_thermal.c \
		$(TESTS_DIR)/kernel/include/acpi/acpi_thermal.h \
		$(TESTS_DIR)/kernel/include/arch/thermal.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(ACPI_THERMAL_FAN_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/acpi_fan_host.o: $(TESTS_DIR)/kernel/acpi/acpi_fan.c \
		$(TESTS_DIR)/kernel/include/acpi/acpi_fan.h \
		$(TESTS_DIR)/kernel/include/acpi/acpi_wq.h \
		$(TESTS_DIR)/kernel/include/driver/fan.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(ACPI_THERMAL_FAN_HOST_CFLAGS) -c $< -o $@

LINK_CFLAGS_acpi-thermal-fan = $(ACPI_THERMAL_FAN_HOST_CFLAGS)
LINK_GROUP_acpi-thermal-fan := \
	$(UACPI_FULL_OBJS) \
	$(TEST_BLD)/uacpi_bb_iova.o \
	$(TEST_BLD)/fan_core_production.o \
	$(TEST_BLD)/acpi_thermal_host.o \
	$(TEST_BLD)/acpi_fan_host.o
