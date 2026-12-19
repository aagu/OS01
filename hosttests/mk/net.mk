# ── Net Subsystem Host Tests (spec §5) ───────────────────────────



# LWIP_RAND white-box fixture
LWIP_HOST_CFLAGS := $(HOST_CFLAGS) $(KERNEL_INC)

$(TEST_BLD)/lwip_rand_production.o: $(TESTS_DIR)/kernel/net/lwip_sys_arch.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(LWIP_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_lwip_rand.o: $(TEST_CASES)/test_lwip_rand.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) -I$(TEST_INC) $(KERNEL_INC) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/test_lwip_rand.elf: $(TEST_BLD)/test_lwip_rand.o $(TEST_BLD)/lwip_rand_production.o
	$(HOST_CC) -Wl,--wrap=get_random_bytes -o $@ $^

.PHONY: test_lwip_rand
test_lwip_rand: $(TEST_BLD)/test_lwip_rand.elf
	$<

# ARCH-9 Phase C: net_device registry and lwIP adapter
NET_HOST_CFLAGS := $(HOST_CFLAGS) -D_GNU_SOURCE -I$(TEST_MOCK) $(FRAMEWORK_INC) $(LIBC_INC) $(KERNEL_INC) \
    -include $(TEST_MOCK)/arch9/net_runtime.h -DOS01_HOST_TEST

$(TEST_BLD)/net_device_production.o: $(TESTS_DIR)/kernel/net/device.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(NET_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/net_lwip_production.o: $(TESTS_DIR)/kernel/net/lwip.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(NET_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_net_device.o: $(TEST_CASES)/test_net_device.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(NET_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_net_device.elf: $(TEST_BLD)/test_net_device.o \
    $(TEST_BLD)/net_device_production.o \
    $(TEST_BLD)/net_lwip_production.o \
    $(LIBC_OBJS)
	$(HOST_CC) -o $@ $^

.PHONY: test-net
test-net: $(TEST_BLD)/test_net_device.elf
	$<

MBOX_INT_CFLAGS := $(HOST_CFLAGS) $(FRAMEWORK_INC) -I$(TEST_MOCK) $(KERNEL_INC) $(LIBC_INC) \
    -I$(TESTS_DIR)/thirdpart/lwip/src/include -I$(TESTS_DIR)/kernel/include/net \
    -DOS01_HOST_PERCPU_T_PROVIDED -DOS01_HOST_SPINLOCK_T_PROVIDED \
    -include $(TEST_MOCK)/mbox_interruptible_runtime.h -DOS01_HOST_TEST \
    -ffunction-sections -fdata-sections

$(TEST_BLD)/mbox_sys_arch_production.o: $(TESTS_DIR)/kernel/net/sys_arch.c \
		$(TEST_MOCK)/mbox_interruptible_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(MBOX_INT_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_mbox_interruptible.o: $(TEST_CASES)/test_mbox_interruptible.c \
		$(TEST_MOCK)/mbox_interruptible_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(MBOX_INT_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_mbox_interruptible.elf: $(TEST_BLD)/test_mbox_interruptible.o \
		$(TEST_BLD)/mbox_sys_arch_production.o
	$(HOST_CC) -Wl,--gc-sections -o $@ $^

$(TEST_BLD)/test_net_lwip.o: $(TEST_CASES)/test_net_lwip.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(NET_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_net_lwip.elf: $(TEST_BLD)/test_net_lwip.o \
    $(TEST_BLD)/net_device_production.o \
    $(TEST_BLD)/net_lwip_production.o \
    $(TEST_BLD)/device_core_production.o \
    $(TEST_BLD)/pci_bus_production.o \
    $(TEST_BLD)/pci_core_production.o \
    $(TEST_BLD)/pci_bar_production.o \
    $(TEST_BLD)/pci_match_production.o \
    $(TEST_BLD)/pci_platform_production.o \
    $(LIBC_OBJS)
	$(HOST_CC) -o $@ $^

.PHONY: test-lwip
test-lwip: $(TEST_BLD)/test_net_lwip.elf
	$<

# ARCH-9 Phase C Task 10: socket readiness and default-iface queries
SOCKET_HOST_CFLAGS := $(POLL_HOST_CFLAGS) -I$(TEST_MOCK) $(KERNEL_INC) $(LIBC_INC) \
    -include $(TEST_MOCK)/arch9/socket_runtime.h -DOS01_HOST_TEST

$(TEST_BLD)/net_socket_production.o: $(TESTS_DIR)/kernel/net/socket.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(SOCKET_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_socket_net_readiness.o: $(TEST_CASES)/test_socket_net_readiness.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(SOCKET_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_socket_net_readiness.elf: $(TEST_BLD)/test_socket_net_readiness.o \
    $(TEST_BLD)/net_socket_production.o \
    $(TEST_BLD)/net_lwip_production.o \
    $(TEST_BLD)/net_device_production.o \
    $(LIBC_OBJS)
	$(HOST_CC) -o $@ $^

.PHONY: test-socket
test-socket: $(TEST_BLD)/test_socket_net_readiness.elf
	$<

# ARCH-9 Phase C: e1000 private instance and IRQ modes
E1000_HOST_CFLAGS := $(HOST_CFLAGS) -ffunction-sections -fdata-sections -D_GNU_SOURCE -I$(TEST_MOCK) $(FRAMEWORK_INC) $(LIBC_INC) $(KERNEL_INC) \
    -include $(TEST_MOCK)/arch9/e1000_runtime.h -DOS01_HOST_TEST

$(TEST_BLD)/e1000_production.o: $(TESTS_DIR)/kernel/driver/e1000.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(E1000_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_e1000_instances.o: $(TEST_CASES)/test_e1000_instances.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(E1000_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_e1000_instances.elf: $(TEST_BLD)/test_e1000_instances.o \
    $(TEST_BLD)/e1000_production.o \
    $(TEST_BLD)/net_device_production.o \
    $(TEST_BLD)/device_core_production.o \
    $(TEST_BLD)/pci_bus_production.o \
    $(TEST_BLD)/pci_core_production.o \
    $(TEST_BLD)/pci_bar_production.o \
    $(TEST_BLD)/pci_match_production.o \
    $(TEST_BLD)/pci_platform_production.o \
    $(TEST_BLD)/pci_msi_production.o \
    $(TEST_BLD)/irq_production.o \
    $(TEST_BLD)/irq_route_production.o \
    $(LIBC_OBJS)
	$(HOST_CC) -Wl,--gc-sections -o $@ $^

.PHONY: test-e1000
test-e1000: $(TEST_BLD)/test_e1000_instances.elf
	$<

# Driver-model in-guest UDP probe: the shared retry helper
# (user/common/netmodeltest_probe.h) is a header-only production source, so
# the test compiles the SAME code the guest program runs.  The peer runs on
# real loopback UDP sockets in a thread — no syscall is stubbed.
LINK_CFLAGS_netmodeltest-probe = $(HOST_CFLAGS) -I$(TESTS_DIR)/user/common
LINK_LDFLAGS_netmodeltest-probe = -lpthread
LINK_GROUP_netmodeltest-probe :=

# ARCH-9 Phase C: virtio-net private instance and polling mode
VIRTIO_HOST_CFLAGS := $(HOST_CFLAGS) -D_GNU_SOURCE -I$(TEST_MOCK) $(FRAMEWORK_INC) $(LIBC_INC) $(KERNEL_INC) \
    -I$(TESTS_DIR)/thirdpart/lwip/src/include -I$(TESTS_DIR)/kernel/include/net \
    -include $(TEST_MOCK)/arch9/virtio_runtime.h -DOS01_HOST_TEST

$(TEST_BLD)/virtio_production.o: $(TESTS_DIR)/kernel/arch/x86_64/driver/virtio-net.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(VIRTIO_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/virtio_net_core_production.o: $(TESTS_DIR)/kernel/driver/virtio_net_core.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(VIRTIO_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_virtio_net_instances.o: $(TEST_CASES)/test_virtio_net_instances.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(VIRTIO_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_virtio_net_instances.elf: $(TEST_BLD)/test_virtio_net_instances.o \
    $(TEST_BLD)/virtio_production.o \
    $(TEST_BLD)/virtio_net_core_production.o \
    $(TEST_BLD)/net_device_production.o \
    $(TEST_BLD)/device_core_production.o \
    $(TEST_BLD)/pci_bus_production.o \
    $(TEST_BLD)/pci_core_production.o \
    $(TEST_BLD)/pci_bar_production.o \
    $(TEST_BLD)/pci_match_production.o \
    $(TEST_BLD)/pci_platform_production.o \
    $(TEST_BLD)/pci_msi_production.o \
    $(TEST_BLD)/irq_production.o \
    $(LIBC_OBJS)
	$(HOST_CC) -o $@ $^

.PHONY: test-virtio
test-virtio: $(TEST_BLD)/test_virtio_net_instances.elf
	$<

# DUP-5: virtio-net over modern virtio-mmio on the shared protocol core.
# The adapter owns the boot-CPU answer through its own runtime header, so
# the production percpu and subsys headers stay out of the host build.
VIRTIO_NET_MMIO_HOST_CFLAGS := $(HOST_CFLAGS) -D_GNU_SOURCE \
    -DOS01_HOST_PERCPU_T_PROVIDED -D_KERNEL_PERCPU_H -D_KERNEL_SUBSYS_H \
    -I$(TEST_MOCK) $(FRAMEWORK_INC) $(LIBC_INC) $(KERNEL_INC) \
    -I$(TESTS_DIR)/thirdpart/lwip/src/include -I$(TESTS_DIR)/kernel/include/net \
    -include $(TEST_MOCK)/arch9/virtio_net_mmio_runtime.h -DOS01_HOST_TEST

$(TEST_BLD)/virtio_net_mmio_production.o: $(TESTS_DIR)/kernel/driver/virtio_net_mmio.c \
		$(TEST_MOCK)/arch9/virtio_net_mmio_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(VIRTIO_NET_MMIO_HOST_CFLAGS) -c $< -o $@

# The fixture drives the real POSIX fork()/waitpid(): the OS01 libc
# <sys/syscall.h> ships a host stub that returns -ENOSYS and its <stdio.h>
# maps stdout to a literal, so the OS01 libc headers come last here.
# _GNU_SOURCE stays off: the force-included test_platform.h declares strstr
# itself, which glibc's <string.h> turns into a macro under __USE_GNU.
VIRTIO_NET_MMIO_TEST_CFLAGS := $(HOST_CFLAGS) \
    -DOS01_HOST_PERCPU_T_PROVIDED -D_KERNEL_PERCPU_H -D_KERNEL_SUBSYS_H \
    -I$(TEST_MOCK) $(FRAMEWORK_INC) $(KERNEL_INC) \
    -I$(TESTS_DIR)/thirdpart/lwip/src/include -I$(TESTS_DIR)/kernel/include/net \
    -idirafter $(TESTS_DIR)/libc/include \
    -include $(TEST_MOCK)/arch9/virtio_net_mmio_runtime.h -DOS01_HOST_TEST

LINK_CFLAGS_virtio-net-mmio = $(VIRTIO_NET_MMIO_TEST_CFLAGS)
LINK_GROUP_virtio-net-mmio := \
    $(TEST_BLD)/virtio_net_mmio_production.o \
    $(TEST_BLD)/virtio_net_core_production.o \
    $(TEST_BLD)/net_device_production.o \
    $(LIBC_OBJS)

.PHONY: test-virtio-net-mmio
test-virtio-net-mmio: $(TEST_BLD)/test_virtio_net_mmio.elf
	$<

# Cadence GEM (MACB) arch-neutral Ethernet driver host test
CADENCE_GEM_HOST_CFLAGS := $(HOST_CFLAGS) -D_GNU_SOURCE -I$(TEST_MOCK) $(FRAMEWORK_INC) $(LIBC_INC) $(KERNEL_INC) \
    -include $(TEST_MOCK)/arch9/cadence_gem_runtime.h -DOS01_HOST_TEST

$(TEST_BLD)/cadence_gem_production.o: $(TESTS_DIR)/kernel/driver/cadence_gem.c $(TEST_MOCK)/arch9/cadence_gem_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(CADENCE_GEM_HOST_CFLAGS) -c $< -o $@

LINK_CFLAGS_cadence-gem = $(CADENCE_GEM_HOST_CFLAGS)
LINK_GROUP_cadence-gem := $(TEST_BLD)/cadence_gem_production.o $(TEST_BLD)/net_device_production.o $(LIBC_OBJS)

.PHONY: test-cadence-gem
test-cadence-gem: $(TEST_BLD)/test_cadence_gem.elf
	$<

# Synopsys DesignWare XGMAC v3.01a arch-neutral core driver host test
DWXGMAC_HOST_CFLAGS := $(HOST_CFLAGS) -D_GNU_SOURCE -I$(TEST_MOCK) $(FRAMEWORK_INC) $(LIBC_INC) $(KERNEL_INC) \
    -include $(TEST_MOCK)/arch9/dwxgmac_runtime.h -DOS01_HOST_TEST

$(TEST_BLD)/dwxgmac_production.o: $(TESTS_DIR)/kernel/driver/dwxgmac.c $(TEST_MOCK)/arch9/dwxgmac_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(DWXGMAC_HOST_CFLAGS) -c $< -o $@

LINK_CFLAGS_dwxgmac = $(DWXGMAC_HOST_CFLAGS)
LINK_GROUP_dwxgmac := $(TEST_BLD)/dwxgmac_production.o $(TEST_BLD)/net_device_production.o $(LIBC_OBJS)

.PHONY: test-dwxgmac
test-dwxgmac: $(TEST_BLD)/test_dwxgmac.elf
	$<

# Qualcomm QPS615 / Toshiba TC956x PCIe NIC driver host test
$(TEST_BLD)/tc956x_net_production.o: $(TESTS_DIR)/kernel/driver/tc956x_net.c $(TEST_MOCK)/arch9/dwxgmac_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(DWXGMAC_HOST_CFLAGS) -c $< -o $@

LINK_CFLAGS_tc956x = $(DWXGMAC_HOST_CFLAGS)
LINK_GROUP_tc956x := $(TEST_BLD)/tc956x_net_production.o $(TEST_BLD)/dwxgmac_production.o $(TEST_BLD)/net_device_production.o $(LIBC_OBJS)

# Aggregated Ethernet MAC suite (@os01-test link: net-eth-suite)
LINK_CFLAGS_net-eth-suite = $(CADENCE_GEM_HOST_CFLAGS)
LINK_GROUP_net-eth-suite := \
    $(TEST_BLD)/cadence_gem_production.o \
    $(TEST_BLD)/tc956x_net_production.o \
    $(TEST_BLD)/dwxgmac_production.o \
    $(TEST_BLD)/net_device_production.o \
    $(LIBC_OBJS)

.PHONY: test-tc956x
test-tc956x: $(TEST_BLD)/test_tc956x.elf
	$<

# Modern VirtIO 1.0+ PCI transport and virtio-net-pci driver host test
$(TEST_BLD)/virtio_pci_production.o: $(TESTS_DIR)/kernel/bus/virtio/virtio_pci.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(VIRTIO_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/virtio_net_pci_production.o: $(TESTS_DIR)/kernel/driver/virtio_net_pci.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(VIRTIO_HOST_CFLAGS) -c $< -o $@

LINK_CFLAGS_virtio-pci-net = $(VIRTIO_HOST_CFLAGS)
LINK_GROUP_virtio-pci-net := \
    $(TEST_BLD)/virtio_pci_production.o \
    $(TEST_BLD)/virtio_net_pci_production.o \
    $(TEST_BLD)/virtio_net_core_production.o \
    $(TEST_BLD)/net_device_production.o \
    $(TEST_BLD)/device_core_production.o \
    $(TEST_BLD)/pci_bus_production.o \
    $(TEST_BLD)/pci_core_production.o \
    $(TEST_BLD)/pci_bar_production.o \
    $(TEST_BLD)/pci_match_production.o \
    $(TEST_BLD)/pci_platform_production.o \
    $(TEST_BLD)/pci_msi_production.o \
    $(LIBC_OBJS)
