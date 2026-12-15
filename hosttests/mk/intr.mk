# ── Intr Subsystem Host Tests (spec §5) ──────────────────────────

# ── Header prerequisites: scope ──────────────────────────────────
# The rules below list their headers as EXPLICIT prerequisites because
# these compiles do not use -MMD: a header change that is not listed
# leaves a stale object behind and the host test turns into a FALSE
# GREEN.
#
# SCOPE — this covers the KERNEL headers and the aarch64 shim
# (hosttests/mock/intr_dispatch/aarch64/arch/regs.h) only.  The libc
# and test-framework headers these compiles also read are still tracked
# by hand-written dependency lists elsewhere; that pre-existing gap is
# NOT covered here and is governed separately.


# aarch64 EL1h sync diagnostic helper (Task 1)
$(TEST_BLD)/test_aarch64_sync_fault.o: $(TEST_CASES)/test_aarch64_sync_fault.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/sync_fault.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(FRAMEWORK_INC) $(KERNEL_INC) -c $< -o $@

$(TEST_BLD)/test_aarch64_sync_fault.elf: $(TEST_BLD)/test_aarch64_sync_fault.o
	$(HOST_CC) -o $@ $<

# Normalized event decoders
X86_DECODE_HOST_CFLAGS := $(HOST_CFLAGS) $(FRAMEWORK_INC) $(KERNEL_INC) \
                          $(LIBC_INC)

A64_DECODE_HOST_CFLAGS := $(HOST_CFLAGS) $(FRAMEWORK_INC) \
                          -I$(TEST_MOCK)/intr_dispatch/aarch64 \
                          $(KERNEL_INC) $(LIBC_INC)

$(TEST_BLD)/x86_intr_decode_production.o: \
		$(TESTS_DIR)/kernel/arch/x86_64/intr/intr_decode.c \
		$(TESTS_DIR)/kernel/include/arch/x86_64/intr_decode.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/intr_vectors.h \
		$(TESTS_DIR)/kernel/include/intr/dispatch.h \
		$(TESTS_DIR)/kernel/include/arch/regs.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/regs.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(X86_DECODE_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_intr_decode_x86.o: $(TEST_CASES)/test_intr_decode_x86.c \
		$(TESTS_DIR)/kernel/include/arch/x86_64/intr_decode.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/intr_vectors.h \
		$(TESTS_DIR)/kernel/include/intr/dispatch.h \
		$(TESTS_DIR)/kernel/include/arch/regs.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/regs.h \
		$(TEST_MOCK)/intr_dispatch/x86_vectors_lit.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(X86_DECODE_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_intr_decode_x86.elf: $(TEST_BLD)/test_intr_decode_x86.o \
		$(TEST_BLD)/x86_intr_decode_production.o
	$(HOST_CC) -o $@ $^

$(TEST_BLD)/aarch64_intr_decode_production.o: \
		$(TESTS_DIR)/kernel/arch/aarch64/intr/intr_decode.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/intr_decode.h \
		$(TESTS_DIR)/kernel/include/intr/dispatch.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/sync_fault.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/regs.h \
		$(TEST_MOCK)/intr_dispatch/aarch64/arch/regs.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(A64_DECODE_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_intr_decode_aarch64.o: \
		$(TEST_CASES)/test_intr_decode_aarch64.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/intr_decode.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/uaccess.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/sync_fault.h \
		$(TESTS_DIR)/kernel/include/intr/dispatch.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/regs.h \
		$(TEST_MOCK)/intr_dispatch/aarch64/arch/regs.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(A64_DECODE_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_intr_decode_aarch64.elf: \
		$(TEST_BLD)/test_intr_decode_aarch64.o \
		$(TEST_BLD)/aarch64_intr_decode_production.o
	$(HOST_CC) -o $@ $^

# Common stateless dispatcher
INTR_DISPATCH_HOST_CFLAGS := $(HOST_CFLAGS) $(FRAMEWORK_INC) $(KERNEL_INC) \
                             -idirafter $(TESTS_DIR)/libc/include

$(TEST_BLD)/intr_dispatch_production.o: $(TESTS_DIR)/kernel/intr/dispatch.c \
		$(TESTS_DIR)/kernel/include/intr/dispatch.h \
		$(TESTS_DIR)/kernel/include/arch/intr.h \
		$(TESTS_DIR)/kernel/include/arch/regs.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/regs.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(INTR_DISPATCH_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_intr_dispatch.o: $(TEST_CASES)/test_intr_dispatch.c \
		$(TESTS_DIR)/kernel/include/intr/dispatch.h \
		$(TESTS_DIR)/kernel/include/arch/intr.h \
		$(TESTS_DIR)/kernel/include/arch/regs.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/regs.h \
		$(TEST_MOCK)/intr_dispatch/x86_vectors_lit.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(INTR_DISPATCH_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_intr_dispatch.elf: \
		$(TEST_BLD)/test_intr_dispatch.o \
		$(TEST_BLD)/intr_dispatch_production.o
	$(HOST_CC) -o $@ $^

# aarch64 routing backend
A64_BACKEND_HOST_CFLAGS := $(HOST_CFLAGS) $(FRAMEWORK_INC) \
                          -I$(TEST_MOCK)/intr_dispatch/aarch64 \
                          $(KERNEL_INC) -idirafter $(TESTS_DIR)/libc/include

$(TEST_BLD)/aarch64_intr_backend_production.o: \
		$(TESTS_DIR)/kernel/arch/aarch64/intr/dispatch.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/intr_dispatch.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/intr_decode.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/gic.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/user_task.h \
		$(TESTS_DIR)/kernel/include/arch/intr.h \
		$(TESTS_DIR)/kernel/include/intr/dispatch.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/sync_fault.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/regs.h \
		$(TEST_MOCK)/intr_dispatch/aarch64/arch/regs.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(A64_BACKEND_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/intr_dispatch_aarch64_production.o: \
		$(TESTS_DIR)/kernel/intr/dispatch.c \
		$(TESTS_DIR)/kernel/include/intr/dispatch.h \
		$(TESTS_DIR)/kernel/include/arch/intr.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/regs.h \
		$(TEST_MOCK)/intr_dispatch/aarch64/arch/regs.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(A64_BACKEND_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_intr_backend_aarch64.o: \
		$(TEST_CASES)/test_intr_backend_aarch64.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/intr_decode.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/intr_dispatch.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/gic.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/user_task.h \
		$(TESTS_DIR)/kernel/include/arch/intr.h \
		$(TESTS_DIR)/kernel/include/intr/dispatch.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/regs.h \
		$(TEST_MOCK)/intr_dispatch/aarch64/arch/regs.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(A64_BACKEND_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_intr_backend_aarch64.elf: \
		$(TEST_BLD)/test_intr_backend_aarch64.o \
		$(TEST_BLD)/aarch64_intr_backend_production.o \
		$(TEST_BLD)/aarch64_intr_decode_production.o \
		$(TEST_BLD)/intr_dispatch_aarch64_production.o
	$(HOST_CC) -o $@ $^

# x86_64 routing backend
X86_BACKEND_HOST_CFLAGS := $(HOST_CFLAGS) $(FRAMEWORK_INC) $(KERNEL_INC) \
                           -idirafter $(TESTS_DIR)/libc/include

$(TEST_BLD)/x86_intr_backend_production.o: \
		$(TESTS_DIR)/kernel/arch/x86_64/intr/dispatch.c \
		$(TESTS_DIR)/kernel/include/arch/x86_64/intr_dispatch.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/intr_decode.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/intr_vectors.h \
		$(TESTS_DIR)/kernel/include/arch/intr.h \
		$(TESTS_DIR)/kernel/include/intr/dispatch.h \
		$(TESTS_DIR)/kernel/include/arch/regs.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/regs.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(X86_BACKEND_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_intr_backend_x86.o: \
		$(TEST_CASES)/test_intr_backend_x86.c \
		$(TESTS_DIR)/kernel/include/arch/x86_64/intr_dispatch.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/intr_decode.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/intr_vectors.h \
		$(TESTS_DIR)/kernel/include/arch/intr.h \
		$(TESTS_DIR)/kernel/include/intr/dispatch.h \
		$(TESTS_DIR)/kernel/include/arch/regs.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/regs.h \
		$(TEST_MOCK)/intr_dispatch/x86_vectors_lit.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(X86_BACKEND_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_intr_backend_x86.elf: \
		$(TEST_BLD)/test_intr_backend_x86.o \
		$(TEST_BLD)/x86_intr_backend_production.o \
		$(TEST_BLD)/x86_intr_decode_production.o \
		$(TEST_BLD)/intr_dispatch_production.o
	$(HOST_CC) -o $@ $^

# GICv2 driver
GIC_HOST_CFLAGS := $(HOST_CFLAGS) $(KERNEL_INC)

$(TEST_BLD)/gic_driver_production.o: $(TESTS_DIR)/kernel/arch/aarch64/intr/gic_driver.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/gic.h \
		$(TESTS_DIR)/kernel/include/arch/regs.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/regs.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(GIC_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/gic_driver_mmio_trace.o: $(TESTS_DIR)/kernel/arch/aarch64/intr/gic_driver.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/gic.h \
		$(TESTS_DIR)/kernel/include/arch/regs.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/regs.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(GIC_HOST_CFLAGS) -DOS01_HOST_GIC_MMIO_TRACE=1 -DOS01_HOST_GIC_MMIO_READ_TRACE=1 -c $< -o $@

$(TEST_BLD)/test_gic_driver.o: $(TEST_CASES)/test_gic_driver.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/gic.h \
		$(TESTS_DIR)/kernel/include/arch/regs.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/regs.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(GIC_HOST_CFLAGS) $(FRAMEWORK_INC) $(LIBC_INC) -c $< -o $@

# gic_driver.c now references the cpumask_* bitmap API for full-MPIDR
# masks; the pure helpers need an allocator pair on the host.
$(TEST_BLD)/cpumask_alloc_stub.o: $(TEST_MOCK)/cpumask_alloc_stub.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_gic_driver.elf: $(TEST_BLD)/test_gic_driver.o $(TEST_BLD)/gic_driver_mmio_trace.o \
		$(TEST_BLD)/cpumask_production.o $(TEST_BLD)/cpumask_alloc_stub.o
	$(HOST_CC) -o $@ $^

.PHONY: test_gic_driver
test_gic_driver: $(TEST_BLD)/test_gic_driver.elf
	$<

# GICv3 MPIDR/SGI1R redistributor enumeration (remove-nr-cpus Task 11).
# Reuses the GICv2 driver object (target asm is compiled out on the host)
# plus the production IPI router and the dynamic cpumask helpers.
AARCH64_GICV3_HOST_CFLAGS := $(HOST_CFLAGS) $(KERNEL_INC) $(LIBC_INC)
LINK_CFLAGS_aarch64-gicv3-ipi = $(AARCH64_GICV3_HOST_CFLAGS)
LINK_GROUP_aarch64-gicv3-ipi := \
	$(TEST_BLD)/gic_driver_production.o \
	$(TEST_BLD)/aarch64_ipi_production.o \
	$(TEST_BLD)/cpumask_production.o \
	$(TEST_BLD)/cpumask_alloc_stub.o

# GICv3 core controller contract host tests (with MMIO read/write trace seams).
LINK_CFLAGS_aarch64-gicv3-core = $(AARCH64_GICV3_HOST_CFLAGS)
LINK_GROUP_aarch64-gicv3-core := \
	$(TEST_BLD)/gic_driver_mmio_trace.o \
	$(TEST_BLD)/aarch64_ipi_production.o \
	$(TEST_BLD)/cpumask_production.o \
	$(TEST_BLD)/cpumask_alloc_stub.o

# GICv3 LPI & ITS driver + PCI MSI/MSI-X domain backend host tests.
$(TEST_BLD)/gicv3_its_production.o: $(TESTS_DIR)/kernel/arch/aarch64/intr/gicv3_its.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/gicv3_its.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/gic.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/pcie.h \
		$(TESTS_DIR)/kernel/include/arch/pci_msi.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/pci_msi.h \
		$(TESTS_DIR)/kernel/include/bus/pci/pci.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(AARCH64_GICV3_HOST_CFLAGS) -c $< -o $@

LINK_CFLAGS_aarch64-gicv3-its = $(AARCH64_GICV3_HOST_CFLAGS)
LINK_GROUP_aarch64-gicv3-its := \
	$(TEST_BLD)/gicv3_its_production.o \
	$(TEST_BLD)/pci_msi_table_production.o \
	$(TEST_BLD)/gic_driver_production.o \
	$(TEST_BLD)/cpumask_production.o \
	$(TEST_BLD)/cpumask_alloc_stub.o

# BCM2712 MIP + RP1 inbound window (Task 3)
RP1_MIP_HOST_CFLAGS := $(HOST_CFLAGS) -DOS01_HOST_GIC_MMIO_TRACE=1 -DOS01_HOST_GIC_MMIO_READ_TRACE=1 \
                       $(KERNEL_INC) $(LIBC_INC)

$(TEST_BLD)/rp1_mip_pcie_production.o: $(TESTS_DIR)/kernel/arch/aarch64/bus/rp1_pcie.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/rp1_pcie.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/rp1_xhci.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(RP1_MIP_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/bcm2712_mip_production.o: $(TESTS_DIR)/kernel/arch/aarch64/intr/bcm2712_mip.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/bcm2712_mip.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/rp1_pcie.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/gic.h \
		$(TESTS_DIR)/kernel/include/arch/regs.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/regs.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(RP1_MIP_HOST_CFLAGS) -c $< -o $@

LINK_CFLAGS_rp1-mip = $(RP1_MIP_HOST_CFLAGS) $(FRAMEWORK_INC)
LINK_GROUP_rp1-mip := \
    $(TEST_BLD)/rp1_mip_pcie_production.o \
    $(TEST_BLD)/bcm2712_mip_production.o \
    $(TEST_BLD)/gic_driver_mmio_trace.o \
    $(TEST_BLD)/cpumask_production.o \
    $(TEST_BLD)/cpumask_alloc_stub.o \
    $(LIBC_OBJS)

.PHONY: test-aarch64-bcm2712-mip
test-aarch64-bcm2712-mip: $(TEST_BLD)/test_aarch64_bcm2712_mip.elf
	$<

# BCM2712 MIP PCI MSI/MSI-X domain backend
$(TEST_BLD)/bcm2712_mip_msi_production.o: $(TESTS_DIR)/kernel/arch/aarch64/intr/bcm2712_mip_msi.c \
		$(TESTS_DIR)/kernel/include/arch/pci_msi.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/pci_msi.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/gic_spi_msi.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/bcm2712_mip.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/rp1_pcie.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/gic.h \
		$(TESTS_DIR)/kernel/include/bus/pci/msi.h \
		$(TESTS_DIR)/kernel/include/bus/pci/pci.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(RP1_MIP_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/pci_msi_mip_production.o: $(TESTS_DIR)/kernel/bus/pci/msi.c \
		$(TESTS_DIR)/kernel/include/bus/pci/msi.h \
		$(TESTS_DIR)/kernel/include/bus/pci/pci.h \
		$(TESTS_DIR)/kernel/include/arch/pci_msi.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(RP1_MIP_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/gicv2m_msi_mip_production.o: $(TESTS_DIR)/kernel/arch/aarch64/intr/gicv2m_msi.c \
		$(TESTS_DIR)/kernel/include/arch/pci_msi.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/pci_msi.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/gic_spi_msi.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/pcie.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/gic.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(RP1_MIP_HOST_CFLAGS) -c $< -o $@

# Shared GICv2 SPI bind/unbind lifecycle behind the GICv2m and MIP backends.
$(TEST_BLD)/gic_spi_msi_production.o: $(TESTS_DIR)/kernel/arch/aarch64/intr/gic_spi_msi.c \
		$(TESTS_DIR)/kernel/include/arch/pci_msi.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/gic_spi_msi.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/gic.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(AARCH64_GICV3_HOST_CFLAGS) -c $< -o $@

# Shared no-op MSI-X table unmap behind all three AArch64 MSI backends.
$(TEST_BLD)/pci_msi_table_production.o: $(TESTS_DIR)/kernel/arch/aarch64/intr/pci_msi_table.c \
		$(TESTS_DIR)/kernel/include/arch/pci_msi.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/pci_msi.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(AARCH64_GICV3_HOST_CFLAGS) -c $< -o $@

# AArch64 PCI MSI domain dispatcher (probed through three strong getters;
# the ITS getter resolves against the test fixture's strong definition).
$(TEST_BLD)/pci_msi_dispatch_production.o: $(TESTS_DIR)/kernel/arch/aarch64/intr/pci_msi.c \
		$(TESTS_DIR)/kernel/include/arch/pci_msi.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/pci_msi.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/bcm2712_mip.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/gicv3_its.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(RP1_MIP_HOST_CFLAGS) -c $< -o $@

LINK_CFLAGS_rp1-mip-msi = $(RP1_MIP_HOST_CFLAGS) $(FRAMEWORK_INC)
LINK_GROUP_rp1-mip-msi := \
    $(TEST_BLD)/bcm2712_mip_msi_production.o \
    $(TEST_BLD)/bcm2712_mip_production.o \
    $(TEST_BLD)/gicv2m_msi_mip_production.o \
    $(TEST_BLD)/gic_spi_msi_production.o \
    $(TEST_BLD)/pci_msi_mip_production.o \
    $(TEST_BLD)/pci_msi_dispatch_production.o \
    $(TEST_BLD)/pci_msi_table_production.o \
    $(TEST_BLD)/rp1_mip_pcie_production.o \
    $(TEST_BLD)/gic_driver_mmio_trace.o \
    $(TEST_BLD)/cpumask_production.o \
    $(TEST_BLD)/cpumask_alloc_stub.o \
    $(LIBC_OBJS)

.PHONY: test-aarch64-bcm2712-mip-msi
test-aarch64-bcm2712-mip-msi: $(TEST_BLD)/test_aarch64_bcm2712_mip_msi.elf
	$<

# RP1 MSI-X interrupt service (Task 4)
$(TEST_BLD)/rp1_irq_production.o: $(TESTS_DIR)/kernel/arch/aarch64/intr/rp1_irq.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/rp1_irq.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/bcm2712_mip.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/rp1_pcie.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/gic.h \
		$(TESTS_DIR)/kernel/include/arch/regs.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/regs.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(RP1_MIP_HOST_CFLAGS) -c $< -o $@

LINK_CFLAGS_rp1-irq = $(RP1_MIP_HOST_CFLAGS) $(FRAMEWORK_INC)
LINK_GROUP_rp1-irq := \
    $(TEST_BLD)/rp1_irq_production.o \
    $(TEST_BLD)/rp1_mip_pcie_production.o \
    $(TEST_BLD)/bcm2712_mip_production.o \
    $(TEST_BLD)/gic_driver_mmio_trace.o \
    $(TEST_BLD)/cpumask_production.o \
    $(TEST_BLD)/cpumask_alloc_stub.o \
    $(LIBC_OBJS)

.PHONY: test-aarch64-rp1-irq
test-aarch64-rp1-irq: $(TEST_BLD)/test_aarch64_rp1_irq.elf
	$<

# RP1 console IRQ attach (Task 5)
RP1_CON_HOST_CFLAGS := $(HOST_CFLAGS) -DAARCH64_RP1_IRQ_DIAGNOSTIC=1 \
                       $(KERNEL_INC) $(LIBC_INC)

$(TEST_BLD)/rp1_console_production.o: $(TESTS_DIR)/kernel/arch/aarch64/platform/console.c \
		$(TESTS_DIR)/kernel/include/arch/console.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/console.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/uart.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/rp1_irq.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/rp1_pcie.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(RP1_CON_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/rp1_console_selftest_check.o: $(TESTS_DIR)/kernel/arch/aarch64/platform/console.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(RP1_CON_HOST_CFLAGS) -DOS01_SELFTEST=1 -c $< -o $@

$(TEST_BLD)/rp1_pl011_production.o: $(TESTS_DIR)/kernel/arch/aarch64/platform/pl011.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/uart.h \
		$(TESTS_DIR)/kernel/include/driver/uart.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(RP1_CON_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/rp1_serial_core_production.o: $(TESTS_DIR)/kernel/driver/serial_core.c \
		$(TESTS_DIR)/kernel/include/driver/uart.h \
		$(TESTS_DIR)/kernel/include/driver/serial.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(RP1_CON_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/rp1_uart_pl011_production.o: $(TESTS_DIR)/kernel/driver/uart_pl011.c \
		$(TESTS_DIR)/kernel/include/driver/uart_pl011.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(RP1_CON_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/rp1_uart_geni_production.o: $(TESTS_DIR)/kernel/driver/uart_geni.c \
		$(TESTS_DIR)/kernel/include/driver/uart_geni.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(RP1_CON_HOST_CFLAGS) -c $< -o $@

LINK_CFLAGS_rp1-console = $(RP1_CON_HOST_CFLAGS) $(FRAMEWORK_INC)
LINK_GROUP_rp1-console := \
    $(TEST_BLD)/rp1_console_production.o \
    $(TEST_BLD)/rp1_pl011_production.o \
    $(TEST_BLD)/rp1_serial_core_production.o \
    $(TEST_BLD)/rp1_uart_pl011_production.o \
    $(TEST_BLD)/rp1_uart_geni_production.o \
    $(LIBC_OBJS)

.PHONY: test-aarch64-rp1-console
test-aarch64-rp1-console: $(TEST_BLD)/test_aarch64_rp1_console.elf $(TEST_BLD)/rp1_console_selftest_check.o
	$(TEST_BLD)/test_aarch64_rp1_console.elf

# GENI (Dragon Q8B) console polled RX (SPCR iface 0x13; no DTB SPI)
GENI_CON_HOST_CFLAGS := $(HOST_CFLAGS) $(KERNEL_INC) $(LIBC_INC)

$(TEST_BLD)/geni_console_production.o: $(TESTS_DIR)/kernel/arch/aarch64/platform/console.c \
		$(TESTS_DIR)/kernel/include/arch/console.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/console.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/uart.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/rp1_irq.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/rp1_pcie.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(GENI_CON_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/geni_pl011_production.o: $(TESTS_DIR)/kernel/arch/aarch64/platform/pl011.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/uart.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(GENI_CON_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/geni_uart_production.o: $(TESTS_DIR)/kernel/driver/uart_geni.c \
		$(TESTS_DIR)/kernel/include/driver/uart_geni.h \
		$(TESTS_DIR)/kernel/include/log/log.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(GENI_CON_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/geni_serial_core_production.o: $(TESTS_DIR)/kernel/driver/serial_core.c \
		$(TESTS_DIR)/kernel/include/driver/uart.h \
		$(TESTS_DIR)/kernel/include/driver/serial.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(GENI_CON_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/geni_uart_pl011_production.o: $(TESTS_DIR)/kernel/driver/uart_pl011.c \
		$(TESTS_DIR)/kernel/include/driver/uart_pl011.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(GENI_CON_HOST_CFLAGS) -c $< -o $@

LINK_CFLAGS_geni-console = $(GENI_CON_HOST_CFLAGS) $(FRAMEWORK_INC)
LINK_GROUP_geni-console := \
    $(TEST_BLD)/geni_console_production.o \
    $(TEST_BLD)/geni_pl011_production.o \
    $(TEST_BLD)/geni_serial_core_production.o \
    $(TEST_BLD)/geni_uart_pl011_production.o \
    $(TEST_BLD)/geni_uart_production.o \
    $(LIBC_OBJS)

.PHONY: test-aarch64-geni-console
test-aarch64-geni-console: $(TEST_BLD)/test_aarch64_geni_console.elf
	$(TEST_BLD)/test_aarch64_geni_console.elf

# aarch64 ipi_broadcast
AARCH64_IPI_HOST_CFLAGS := $(HOST_CFLAGS) $(KERNEL_INC)

$(TEST_BLD)/aarch64_ipi_production.o: $(TESTS_DIR)/kernel/arch/aarch64/intr/ipi.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/ipi.h \
		$(TESTS_DIR)/kernel/include/intr/ipi.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/dtb.h \
		$(TESTS_DIR)/kernel/include/arch/regs.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/regs.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(AARCH64_IPI_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_aarch64_ipi_broadcast.o: $(TEST_CASES)/test_aarch64_ipi_broadcast.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/ipi.h \
		$(TESTS_DIR)/kernel/include/intr/ipi.h \
		$(TESTS_DIR)/kernel/include/arch/regs.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/regs.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(AARCH64_IPI_HOST_CFLAGS) $(FRAMEWORK_INC) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/test_aarch64_ipi_broadcast.elf: $(TEST_BLD)/test_aarch64_ipi_broadcast.o \
		$(TEST_BLD)/aarch64_ipi_production.o $(TEST_BLD)/gic_driver_production.o \
		$(TEST_BLD)/cpumask_production.o $(TEST_BLD)/cpumask_alloc_stub.o
	$(HOST_CC) -o $@ $^

.PHONY: test_aarch64_ipi_broadcast
test_aarch64_ipi_broadcast: $(TEST_BLD)/test_aarch64_ipi_broadcast.elf
	$<

# aarch64 gic_target_bit_init
$(TEST_BLD)/test_aarch64_gic_target_probe.o: \
		$(TEST_CASES)/test_aarch64_gic_target_probe.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/ipi.h \
		$(TESTS_DIR)/kernel/include/intr/ipi.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/dtb.h \
		$(TESTS_DIR)/kernel/include/arch/regs.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/regs.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(AARCH64_IPI_HOST_CFLAGS) \
		-DOS01_KERNEL_SRC=\"$(TESTS_DIR)\" \
		$(FRAMEWORK_INC) -idirafter $(TESTS_DIR)/libc/include -c $< -o $@

$(TEST_BLD)/test_aarch64_gic_target_probe.elf: \
		$(TEST_BLD)/test_aarch64_gic_target_probe.o \
		$(TEST_BLD)/aarch64_ipi_production.o $(TEST_BLD)/gic_driver_production.o \
		$(TEST_BLD)/cpumask_production.o $(TEST_BLD)/cpumask_alloc_stub.o
	$(HOST_CC) -o $@ $^

.PHONY: test_aarch64_gic_target_probe
test_aarch64_gic_target_probe: $(TEST_BLD)/test_aarch64_gic_target_probe.elf
	$<

# TLB serial protocol
$(TEST_BLD)/test_tlb_serial_protocol.o: \
		$(TEST_CASES)/test_tlb_serial_protocol.c \
		$(TEST_MOCK)/tlb_test_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(TLB_SD_HOST_CFLAGS) -I$(TEST_INC) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/test_tlb_serial_protocol.elf: \
		$(TEST_BLD)/test_tlb_serial_protocol.o \
		$(TEST_BLD)/tlb_production.o \
		$(TEST_BLD)/cpumask_production.o
	$(HOST_CC) -o $@ $^

.PHONY: test_tlb_serial_protocol
test_tlb_serial_protocol: $(TEST_BLD)/test_tlb_serial_protocol.elf
	$<

# x86 ipi_ready publish-point
X86_PUBLISH_CFLAGS := $(HOST_CFLAGS) -DOS01_KERNEL_SRC=\"$(TESTS_DIR)\" \
                      -I$(TEST_INC) -include $(TEST_MOCK)/test_platform.h

$(TEST_BLD)/test_x86_ipi_ready_publish.o: \
		$(TEST_CASES)/test_x86_ipi_ready_publish.c \
		$(TESTS_DIR)/kernel/core/smp.c \
		$(TESTS_DIR)/kernel/arch/x86_64/smp/boot.c \
		$(TESTS_DIR)/kernel/arch/x86_64/smp/smp.c \
		$(TESTS_DIR)/kernel/arch/x86_64/intr/apic/ipi.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(X86_PUBLISH_CFLAGS) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/test_x86_ipi_ready_publish.elf: \
		$(TEST_BLD)/test_x86_ipi_ready_publish.o
	$(HOST_CC) -o $@ $^

.PHONY: test_x86_ipi_ready_publish
test_x86_ipi_ready_publish: $(TEST_BLD)/test_x86_ipi_ready_publish.elf
	$<

# GIC clobber-probe
$(TEST_BLD)/test_gic_probe.o: $(TEST_CASES)/test_gic_probe.c \
		$(TESTS_DIR)/kernel/arch/aarch64/intr/irq_probe.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/gic.h \
		$(TESTS_DIR)/kernel/include/arch/regs.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/regs.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(GIC_HOST_CFLAGS) $(GIC_MARKER_CFLAGS) $(FRAMEWORK_INC) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/test_gic_probe.elf: $(TEST_BLD)/test_gic_probe.o $(TEST_BLD)/gic_driver_production.o \
		$(TEST_BLD)/cpumask_production.o $(TEST_BLD)/cpumask_alloc_stub.o
	$(HOST_CC) -o $@ $^

.PHONY: test_gic_probe
test_gic_probe: $(TEST_BLD)/test_gic_probe.elf
	$<

# ── BOOT-2 boot-irq-time host tests ─────────────────────────────
# Compiles the REAL kernel/intr/irq.c and the REAL 8259A controller
# against the boot_irq_time port-IMR/IF mock.  Private object dir keeps
# the production compile isolated from the IRQ_CHAIN suite.


BOOT2_REG_HOST_CFLAGS := $(HOST_CFLAGS) -ffunction-sections -fdata-sections \
    -DOS01_HOST_TEST -I$(TEST_MOCK)/boot_irq_time -I$(TEST_INC) $(KERNEL_INC)
BOOT2_REG_SOURCES := intr/irq.c \
    arch/x86_64/intr/irq_route.c arch/x86_64/intr/irq_hooks.c \
    arch/x86_64/intr/irq_entry.c arch/x86_64/intr/vector_dispatch.c \
    arch/x86_64/intr/pic_8259a.c \
    arch/x86_64/intr/apic/ioapic.c intr/dispatch.c \
    arch/x86_64/intr/dispatch.c intr/bad_event.c \
    arch/x86_64/intr/intr_decode.c \
    arch/x86_64/intr/apic/lapic_timer.c arch/x86_64/platform/time.c \
    time/tick.c time/timer.c intr/softirq.c
BOOT2_REG_OBJS := $(TEST_BLD)/boot2-registration/runtime.o \
    $(addprefix $(TEST_BLD)/boot2-registration/,$(BOOT2_REG_SOURCES:.c=.o))

$(TEST_BLD)/boot2-registration/%.o: $(TESTS_DIR)/kernel/%.c
	@mkdir -p $(dir $@)
	$(HOST_CC) $(BOOT2_REG_HOST_CFLAGS) $(LIBC_INC) -MMD -MP -c $< -o $@

$(TEST_BLD)/boot2-registration/runtime.o: $(TEST_MOCK)/boot_irq_time/runtime.c
	@mkdir -p $(dir $@)
	$(HOST_CC) $(BOOT2_REG_HOST_CFLAGS) $(LIBC_INC) -MMD -MP -c $< -o $@

$(TEST_BLD)/test_boot_irq_registration.o: $(TEST_CASES)/test_boot_irq_registration.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT2_REG_HOST_CFLAGS) -idirafter $(TESTS_DIR)/libc/include -MMD -MP -c $< -o $@

$(TEST_BLD)/test_boot_irq_registration.elf: $(BOOT2_REG_OBJS) $(TEST_BLD)/test_boot_irq_registration.o
	$(HOST_CC) -Wl,--wrap=arch_irq_select_controller -Wl,--gc-sections -o $@ $^

.PHONY: test_boot_irq_registration
test_boot_irq_registration: $(TEST_BLD)/test_boot_irq_registration.elf
	$<

# Focused BOOT-2 groups.  Task 1 ships the registration group; the
# context / rtc / handoff groups are added by their own tasks — the root
# dispatcher already accepts their CASE names, and a missing group
# target must never block the registration RED.
.PHONY: test_boot_irq_time_registration
test_boot_irq_time_registration: test_boot_irq_registration

# Context + RTC groups (BOOT-2 Task 2).  Both compile the REAL chain
# (registry/dispatch/PIC/IOAPIC-link/pit/tick/timer/softirq) plus, for
# rtc, the REAL rtc_pie.c transaction and time.c frequency cache; for
# context, the REAL orchestrator (platform/boot.c) and BOOT-1 percpu
# constructor (smp/boot.c) against the boot_irq_time machine mocks.


BOOT2_CORE_SOURCES := intr/irq.c \
    arch/x86_64/intr/irq_route.c arch/x86_64/intr/irq_hooks.c \
    arch/x86_64/intr/irq_entry.c arch/x86_64/intr/vector_dispatch.c \
    arch/x86_64/intr/pic_8259a.c arch/x86_64/intr/apic/ioapic.c \
    intr/dispatch.c arch/x86_64/intr/dispatch.c \
    intr/bad_event.c arch/x86_64/intr/intr_decode.c \
    arch/x86_64/driver/pit.c time/tick.c time/timer.c intr/softirq.c \
    percpu/percpu.c
BOOT2_CONTEXT_SOURCES := $(BOOT2_CORE_SOURCES) \
    arch/x86_64/platform/boot_irq.c subsys/subsys.c \
    arch/x86_64/smp/boot.c arch/x86_64/platform/boot.c \
    arch/x86_64/intr/apic/lapic_timer.c arch/x86_64/platform/time.c
BOOT2_RTC_SOURCES := $(BOOT2_CORE_SOURCES) \
    arch/x86_64/platform/rtc_pie.c arch/x86_64/platform/time.c \
    arch/x86_64/platform/boot_irq.c \
    arch/x86_64/intr/apic/lapic_timer.c

$(TEST_BLD)/boot2-context/%.o: $(TESTS_DIR)/kernel/%.c
	@mkdir -p $(dir $@)
	$(HOST_CC) $(BOOT2_REG_HOST_CFLAGS) $(LIBC_INC) -MMD -MP -c $< -o $@

$(TEST_BLD)/boot2-rtc/%.o: $(TESTS_DIR)/kernel/%.c
	@mkdir -p $(dir $@)
	$(HOST_CC) $(BOOT2_REG_HOST_CFLAGS) $(LIBC_INC) -MMD -MP -c $< -o $@

$(TEST_BLD)/boot2-context/runtime.o: $(TEST_MOCK)/boot_irq_time/runtime.c
	@mkdir -p $(dir $@)
	$(HOST_CC) $(BOOT2_REG_HOST_CFLAGS) $(LIBC_INC) -MMD -MP -c $< -o $@

$(TEST_BLD)/boot2-rtc/runtime.o: $(TEST_MOCK)/boot_irq_time/runtime.c
	@mkdir -p $(dir $@)
	$(HOST_CC) $(BOOT2_REG_HOST_CFLAGS) $(LIBC_INC) -MMD -MP -c $< -o $@

$(TEST_BLD)/test_boot_irq_context.o: $(TEST_CASES)/test_boot_irq_context.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT2_REG_HOST_CFLAGS) -idirafter $(TESTS_DIR)/libc/include -MMD -MP -c $< -o $@

$(TEST_BLD)/test_rtc_pie_calibration.o: $(TEST_CASES)/test_rtc_pie_calibration.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT2_REG_HOST_CFLAGS) -idirafter $(TESTS_DIR)/libc/include -MMD -MP -c $< -o $@

$(TEST_BLD)/test_boot_irq_context.elf: $(addprefix $(TEST_BLD)/boot2-context/,$(BOOT2_CONTEXT_SOURCES:.c=.o)) \
		$(TEST_BLD)/boot2-context/runtime.o $(TEST_BLD)/test_boot_irq_context.o
	$(HOST_CC) -Wl,--wrap=arch_irq_select_controller -Wl,--gc-sections -o $@ $^

$(TEST_BLD)/test_rtc_pie_calibration.elf: $(addprefix $(TEST_BLD)/boot2-rtc/,$(BOOT2_RTC_SOURCES:.c=.o)) \
		$(TEST_BLD)/boot2-rtc/runtime.o $(TEST_BLD)/test_rtc_pie_calibration.o
	$(HOST_CC) -Wl,--wrap=arch_irq_select_controller -Wl,--gc-sections -o $@ $^


$(TEST_BLD)/test_boot_tick_handoff.o: $(TEST_CASES)/test_boot_tick_handoff.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(BOOT2_REG_HOST_CFLAGS) -idirafter $(TESTS_DIR)/libc/include -MMD -MP -c $< -o $@

$(TEST_BLD)/test_boot_tick_handoff.elf: $(addprefix $(TEST_BLD)/boot2-context/,$(BOOT2_CONTEXT_SOURCES:.c=.o)) \
		$(TEST_BLD)/boot2-context/runtime.o $(TEST_BLD)/test_boot_tick_handoff.o
	$(HOST_CC) -Wl,--wrap=arch_irq_select_controller -Wl,--gc-sections -o $@ $^

.PHONY: test_boot_irq_time_handoff
test_boot_irq_time_handoff: $(TEST_BLD)/test_boot_tick_handoff.elf
	$<

.PHONY: test_boot_irq_time_context test_boot_irq_time_rtc
test_boot_irq_time_context: $(TEST_BLD)/test_boot_irq_context.elf
	$<
test_boot_irq_time_rtc: $(TEST_BLD)/test_rtc_pie_calibration.elf
	$<


# x86 IRQ chain test
IRQ_CHAIN_HOST_CFLAGS := $(HOST_CFLAGS) -ffunction-sections -fdata-sections -DOS01_HOST_TEST \
    -I$(TEST_MOCK)/intr_irq -I$(TEST_INC) $(KERNEL_INC)
IRQ_CHAIN_SOURCES := arch/x86_64/intr/irq_entry.c \
    intr/irq.c \
    arch/x86_64/intr/irq_route.c \
    arch/x86_64/intr/irq_hooks.c arch/x86_64/intr/vector_dispatch.c \
    arch/x86_64/intr/pic_8259a.c arch/x86_64/intr/apic/lapic_timer.c \
    arch/x86_64/intr/apic/ipi.c
IRQ_CHAIN_OBJS := $(TEST_BLD)/irq-chain/runtime.o \
    $(addprefix $(TEST_BLD)/irq-chain/,$(IRQ_CHAIN_SOURCES:.c=.o))

$(TEST_BLD)/irq-chain/%.o: $(TESTS_DIR)/kernel/%.c
	@mkdir -p $(dir $@)
	$(HOST_CC) $(IRQ_CHAIN_HOST_CFLAGS) $(LIBC_INC) -MMD -MP -c $< -o $@

$(TEST_BLD)/irq-chain/runtime.o: $(TEST_MOCK)/intr_irq/runtime.c
	@mkdir -p $(dir $@)
	$(HOST_CC) $(IRQ_CHAIN_HOST_CFLAGS) $(LIBC_INC) -MMD -MP -c $< -o $@

$(TEST_BLD)/test_intr_irq_x86.o: $(TEST_CASES)/test_intr_irq_x86.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(IRQ_CHAIN_HOST_CFLAGS) -idirafter $(TESTS_DIR)/libc/include -MMD -MP -c $< -o $@

$(TEST_BLD)/test_intr_irq_x86.elf: $(IRQ_CHAIN_OBJS) \
        $(TEST_BLD)/test_intr_irq_x86.o \
        $(TEST_BLD)/x86_intr_backend_production.o \
        $(TEST_BLD)/x86_intr_decode_production.o \
        $(TEST_BLD)/intr_dispatch_production.o
	$(HOST_CC) -Wl,--gc-sections -o $@ $^

.PHONY: test-intr-irq-x86
test-intr-irq-x86: $(TEST_BLD)/test_intr_irq_x86.elf
	python3 $(TESTS_DIR)/qemutests/run_hosttests.py \
	    --build-dir $(BUILD_DIR) --profile $(PROFILE) \
	    --timeout $(HOST_TEST_TIMEOUT) $<

# x86 intr probe
$(TEST_BLD)/test_x86_intr_probe.o: $(TEST_CASES)/test_x86_intr_probe.c $(TESTS_DIR)/kernel/include/selftest/x86_intr.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) -idirafter $(TESTS_DIR)/kernel/include -c $< -o $@

$(TEST_BLD)/test_x86_intr_probe.elf: $(TEST_BLD)/test_x86_intr_probe.o
	$(HOST_CC) -o $@ $^

# LAPIC NMI
$(TEST_BLD)/lapic_nmi_production.o: $(TESTS_DIR)/kernel/arch/x86_64/intr/apic/nmi.c $(TESTS_DIR)/kernel/include/arch/x86_64/apic.h $(TESTS_DIR)/kernel/arch/x86_64/intr/apic/acpi.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) -Wno-unused-function -ffunction-sections -fdata-sections $(KERNEL_INC) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/test_lapic_nmi.o: $(TEST_CASES)/test_lapic_nmi.c $(TESTS_DIR)/kernel/include/arch/x86_64/apic.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) -Wno-unused-function -ffunction-sections -fdata-sections $(KERNEL_INC) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/test_lapic_nmi.elf: $(TEST_BLD)/test_lapic_nmi.o $(TEST_BLD)/lapic_nmi_production.o
	$(HOST_CC) -Wl,--gc-sections -o $@ $^

.PHONY: test-lapic-nmi
test-lapic-nmi: $(TEST_BLD)/test_lapic_nmi.elf
	$<

# ── P2 Task 1: resched SGI4 transport ───────────────────────────
# Compiles the REAL ipi.c + gic_driver.c with mock MMIO; the handler's
# need_resched slot resolves through the host seam.


$(TEST_BLD)/test_aarch64_resched_sgi.o: $(TEST_CASES)/test_aarch64_resched_sgi.c \
		$(TESTS_DIR)/kernel/include/arch/aarch64/ipi.h \
		$(TESTS_DIR)/kernel/include/intr/ipi.h \
		$(TESTS_DIR)/kernel/include/arch/regs.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/regs.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(AARCH64_IPI_HOST_CFLAGS) $(FRAMEWORK_INC) $(LIBC_INC) -c $< -o $@

$(TEST_BLD)/resched_gic_driver_production.o: $(TESTS_DIR)/kernel/arch/aarch64/intr/gic_driver.c \
        $(TESTS_DIR)/kernel/include/arch/aarch64/gic.h \
        $(TESTS_DIR)/kernel/include/arch/regs.h \
        $(TESTS_DIR)/kernel/include/arch/x86_64/regs.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(GIC_HOST_CFLAGS) -DOS01_HOST_GIC_MMIO_TRACE=1 -c $< -o $@

$(TEST_BLD)/test_aarch64_resched_sgi.elf: $(TEST_BLD)/test_aarch64_resched_sgi.o \
		$(TEST_BLD)/aarch64_ipi_production.o $(TEST_BLD)/resched_gic_driver_production.o \
		$(TEST_BLD)/cpumask_production.o $(TEST_BLD)/cpumask_alloc_stub.o
	$(HOST_CC) -o $@ $^

.PHONY: test-aarch64-resched-sgi
test-aarch64-resched-sgi: $(TEST_BLD)/test_aarch64_resched_sgi.elf
	$<

# ── P2 Task 3: masked-WFI idle step ─────────────────────────────
# Compiles the REAL idle.c against the idle mock; the wait helper is a
# mock here (the real `dsb sy; wfi; ret` ELF is audited by the harness).


IDLE_WAKE_CFLAGS := $(HOST_CFLAGS) $(KERNEL_INC) $(LIBC_INC) -I$(TEST_INC)
IDLE_WAKE_PROD_CFLAGS := $(IDLE_WAKE_CFLAGS) \
    -include $(TEST_MOCK)/aarch64_idle_runtime.h

$(TEST_BLD)/idle_wakeup_production.o: $(TESTS_DIR)/kernel/arch/aarch64/cpu/idle.c \
		$(TEST_MOCK)/aarch64_idle_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(IDLE_WAKE_PROD_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_aarch64_idle_wakeup.o: $(TEST_CASES)/test_aarch64_idle_wakeup.c \
		$(TEST_MOCK)/aarch64_idle_runtime.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(FRAMEWORK_INC) $(IDLE_WAKE_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_aarch64_idle_wakeup.elf: $(TEST_BLD)/test_aarch64_idle_wakeup.o \
		$(TEST_BLD)/idle_wakeup_production.o
	$(HOST_CC) -o $@ $^

.PHONY: test-aarch64-idle-wakeup
test-aarch64-idle-wakeup: $(TEST_BLD)/test_aarch64_idle_wakeup.elf
	$<

# IRQ capacity and dynamic registry
$(TEST_BLD)/intr_irq_production.o: $(TESTS_DIR)/kernel/intr/irq.c
	@mkdir -p $(dir $@)
	$(HOST_CC) $(IRQ_CHAIN_HOST_CFLAGS) $(LIBC_INC) -MMD -MP -c $< -o $@

$(TEST_BLD)/arch_irq_hooks.o: $(TESTS_DIR)/kernel/intr/arch_irq_hooks.c
	@mkdir -p $(dir $@)
	$(HOST_CC) $(IRQ_CHAIN_HOST_CFLAGS) -MMD -MP -c $< -o $@

$(TEST_BLD)/irq_route_production.o: $(TESTS_DIR)/kernel/arch/x86_64/intr/irq_route.c
	@mkdir -p $(dir $@)
	$(HOST_CC) $(IRQ_CHAIN_HOST_CFLAGS) $(LIBC_INC) -MMD -MP -c $< -o $@

$(TEST_BLD)/x86_msi_production.o: $(TESTS_DIR)/kernel/arch/x86_64/intr/msi.c
	@mkdir -p $(dir $@)
	$(HOST_CC) $(IRQ_CHAIN_HOST_CFLAGS) $(LIBC_INC) -MMD -MP -c $< -o $@

$(TEST_BLD)/subsys_production.o: $(TESTS_DIR)/kernel/subsys/subsys.c
	@mkdir -p $(dir $@)
	$(HOST_CC) $(IRQ_CHAIN_HOST_CFLAGS) $(LIBC_INC) -MMD -MP -c $< -o $@

$(TEST_BLD)/lapic_production.o: $(TESTS_DIR)/kernel/arch/x86_64/intr/apic/lapic.c
	@mkdir -p $(dir $@)
	$(HOST_CC) $(IRQ_CHAIN_HOST_CFLAGS) $(LIBC_INC) -MMD -MP -c $< -o $@

$(TEST_BLD)/test_irq_capacity.o: $(TEST_CASES)/test_irq_capacity.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(IRQ_CHAIN_HOST_CFLAGS) $(FRAMEWORK_INC) -MMD -MP -c $< -o $@

$(TEST_BLD)/test_irq_capacity.elf: $(TEST_BLD)/test_irq_capacity.o \
        $(TEST_BLD)/intr_irq_production.o \
        $(TEST_BLD)/arch_irq_hooks.o \
        $(TEST_BLD)/irq_route_production.o \
        $(TEST_BLD)/x86_msi_production.o \
        $(TEST_BLD)/subsys_production.o \
        $(TEST_BLD)/cpumask_production.o \
        $(TEST_BLD)/lapic_production.o
	$(HOST_CC) -Wl,--gc-sections -o $@ $(filter %.o,$^)

.PHONY: test-irq-capacity
test-irq-capacity: $(TEST_BLD)/test_irq_capacity.elf
	python3 $(TESTS_DIR)/qemutests/run_hosttests.py \
	    --build-dir $(BUILD_DIR) --profile $(PROFILE) \
	    --timeout $(HOST_TEST_TIMEOUT) $<

# Trace symbol lookup production tests (Task 1)
TRACE_SYMBOLS_HOST_CFLAGS := $(HOST_CFLAGS) $(FRAMEWORK_INC) $(KERNEL_INC) \
                             -idirafter $(TESTS_DIR)/libc/include

$(TEST_BLD)/trace_symbols_production.o: \
		$(TESTS_DIR)/kernel/core/trace_symbols.c \
		$(TESTS_DIR)/kernel/include/core/trace_symbols.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(TRACE_SYMBOLS_HOST_CFLAGS) -MMD -MP -c $< -o $@

$(TEST_BLD)/test_trace_symbols.o: \
		$(TEST_CASES)/test_trace_symbols.c \
		$(TESTS_DIR)/kernel/include/core/trace_symbols.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(TRACE_SYMBOLS_HOST_CFLAGS) \
	    -DTRACE_SYMBOLS_EMPTY_ELF='"$(TEST_BLD)/test_trace_symbols_empty.elf"' \
	    -DTRACE_SYMBOLS_MISSING_ELF='"$(TEST_BLD)/test_trace_symbols_missing.elf"' \
	    -MMD -MP -c $< -o $@

$(TEST_BLD)/test_trace_symbols_empty.o: \
		$(TEST_CASES)/test_trace_symbols.c \
		$(TESTS_DIR)/kernel/include/core/trace_symbols.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(TRACE_SYMBOLS_HOST_CFLAGS) -DTRACE_SYMBOLS_FIXTURE_EMPTY \
	    -MMD -MP -c $< -o $@

$(TEST_BLD)/test_trace_symbols_missing.o: \
		$(TEST_CASES)/test_trace_symbols.c \
		$(TESTS_DIR)/kernel/include/core/trace_symbols.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(TRACE_SYMBOLS_HOST_CFLAGS) -DTRACE_SYMBOLS_FIXTURE_MISSING \
	    -MMD -MP -c $< -o $@

$(TEST_BLD)/test_trace_symbols_empty.elf: $(TEST_BLD)/test_trace_symbols_empty.o \
		$(TEST_BLD)/trace_symbols_production.o
	$(HOST_CC) -o $@ $^

$(TEST_BLD)/test_trace_symbols_missing.elf: $(TEST_BLD)/test_trace_symbols_missing.o \
		$(TEST_BLD)/trace_symbols_production.o
	$(HOST_CC) -o $@ $^

$(TEST_BLD)/test_trace_symbols.elf: $(TEST_BLD)/test_trace_symbols.o \
		$(TEST_BLD)/trace_symbols_production.o \
		$(TEST_BLD)/test_trace_symbols_empty.elf \
		$(TEST_BLD)/test_trace_symbols_missing.elf
	$(HOST_CC) -o $@ $(TEST_BLD)/test_trace_symbols.o $(TEST_BLD)/trace_symbols_production.o

# x86_64 unwind #PF fixup production tests (Task 2 & 3)
X86_UNWIND_HOST_CFLAGS := -g -O0 -Wall -Wextra -Wno-unused-parameter -DOS01_HOST_TEST \
                          -I$(TEST_INC) $(KERNEL_INC) \
                          -idirafter $(TESTS_DIR)/libc/include

$(TEST_BLD)/x86_unwind_production.o: \
		$(TESTS_DIR)/kernel/arch/x86_64/intr/unwind.c \
		$(TESTS_DIR)/kernel/include/arch/unwind.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/unwind.h \
		$(TESTS_DIR)/kernel/include/arch/regs.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/regs.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) -g -O0 -Wall -Wextra -Wno-unused-parameter -DOS01_HOST_TEST \
	    $(KERNEL_INC) $(LIBC_INC) -MMD -MP -c $< -o $@

$(TEST_BLD)/test_unwind_fixup_x86.o: \
		$(TEST_CASES)/test_unwind_fixup_x86.c \
		$(TESTS_DIR)/kernel/include/arch/unwind.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/unwind.h \
		$(TESTS_DIR)/kernel/include/arch/regs.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/regs.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(X86_UNWIND_HOST_CFLAGS) -MMD -MP -c $< -o $@

$(TEST_BLD)/test_unwind_fixup_x86.elf: \
		$(TEST_BLD)/test_unwind_fixup_x86.o \
		$(TEST_BLD)/x86_unwind_production.o
	$(HOST_CC) -o $@ $^

# Shared exception trace walker production tests (Task 3)
TRACE_WALKER_HOST_CFLAGS := $(HOST_CFLAGS) $(FRAMEWORK_INC) $(KERNEL_INC) \
                            -idirafter $(TESTS_DIR)/libc/include

$(TEST_BLD)/trace_production.o: \
		$(TESTS_DIR)/kernel/core/trace.c \
		$(TESTS_DIR)/kernel/include/core/trace.h \
		$(TESTS_DIR)/kernel/include/core/trace_symbols.h \
		$(TESTS_DIR)/kernel/include/core/unwind.h \
		$(TESTS_DIR)/kernel/include/arch/unwind.h \
		$(TESTS_DIR)/kernel/include/arch/early_print.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(TRACE_WALKER_HOST_CFLAGS) -MMD -MP -c $< -o $@

$(TEST_BLD)/unwind_production.o: \
		$(TESTS_DIR)/kernel/core/unwind.c \
		$(TESTS_DIR)/kernel/include/core/unwind.h \
		$(TESTS_DIR)/kernel/include/arch/unwind.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(TRACE_WALKER_HOST_CFLAGS) -MMD -MP -c $< -o $@

$(TEST_BLD)/test_exception_trace.o: \
		$(TEST_CASES)/test_exception_trace.c \
		$(TESTS_DIR)/kernel/include/core/trace.h \
		$(TESTS_DIR)/kernel/include/core/trace_symbols.h \
		$(TESTS_DIR)/kernel/include/core/unwind.h \
		$(TESTS_DIR)/kernel/include/arch/unwind.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(TRACE_WALKER_HOST_CFLAGS) -MMD -MP -c $< -o $@

$(TEST_BLD)/test_exception_trace.elf: \
		$(TEST_BLD)/test_exception_trace.o \
		$(TEST_BLD)/trace_production.o \
		$(TEST_BLD)/unwind_production.o
	$(HOST_CC) -o $@ $^

# x86_64 stack ownership tests (Task 3)
$(TEST_BLD)/test_unwind_x86_stack.o: \
		$(TEST_CASES)/test_unwind_x86_stack.c \
		$(TESTS_DIR)/kernel/include/arch/unwind.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/unwind.h \
		$(TESTS_DIR)/kernel/include/arch/regs.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/regs.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(X86_UNWIND_HOST_CFLAGS) -MMD -MP -c $< -o $@

$(TEST_BLD)/test_unwind_x86_stack.elf: \
		$(TEST_BLD)/test_unwind_x86_stack.o \
		$(TEST_BLD)/x86_unwind_production.o
	$(HOST_CC) -o $@ $^

# AArch64 unwind fixup & stack ownership tests (Task 4)
A64_UNWIND_HOST_CFLAGS := -g -O0 -Wall -Wextra -Wno-unused-parameter -DOS01_HOST_TEST \
                          -I$(TEST_INC) -I$(TEST_MOCK)/intr_dispatch/aarch64 \
                          $(KERNEL_INC) -idirafter $(TESTS_DIR)/libc/include

$(TEST_BLD)/aarch64_unwind_production.o: \
		$(TESTS_DIR)/kernel/arch/aarch64/intr/unwind.c \
		$(TESTS_DIR)/kernel/include/arch/unwind.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/unwind.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/regs.h \
		$(TEST_MOCK)/intr_dispatch/aarch64/arch/regs.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) -g -O0 -Wall -Wextra -Wno-unused-parameter -DOS01_HOST_TEST \
	    -U__x86_64__ -D__aarch64__ \
	    -I$(TEST_MOCK)/intr_dispatch/aarch64 $(KERNEL_INC) $(LIBC_INC) \
	    -MMD -MP -c $< -o $@

$(TEST_BLD)/test_unwind_aarch64.o: \
		$(TEST_CASES)/test_unwind_aarch64.c \
		$(TESTS_DIR)/kernel/include/arch/unwind.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/unwind.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/regs.h \
		$(TEST_MOCK)/intr_dispatch/aarch64/arch/regs.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(A64_UNWIND_HOST_CFLAGS) -MMD -MP -c $< -o $@

$(TEST_BLD)/test_unwind_aarch64.elf: \
		$(TEST_BLD)/test_unwind_aarch64.o \
		$(TEST_BLD)/aarch64_unwind_production.o
	$(HOST_CC) -o $@ $^

# Softirq exchange-claim test (itimer Task 6)
$(TEST_BLD)/test_softirq_claim.o: $(TEST_CASES)/test_softirq_claim.c \
		$(TESTS_DIR)/kernel/intr/softirq.c \
		$(TESTS_DIR)/kernel/include/intr/softirq.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(HOST_CFLAGS) $(FRAMEWORK_INC) $(KERNEL_INC) $(LIBC_INC) -MMD -MP -c $< -o $@

$(TEST_BLD)/test_softirq_claim.elf: $(TEST_BLD)/test_softirq_claim.o
	$(HOST_CC) -o $@ $^

# ── x86 MADT two-pass parse + BSP=CPU 0 (remove-nr-cpus Task 4) ──
X86_MADT_PARSE_CFLAGS := $(HOST_CFLAGS) -Wno-unused-function -DOS01_HOST_PERCPU_T_PROVIDED -DOS01_HOST_SPINLOCK_T_PROVIDED \
	-I$(TEST_MOCK)/x86_madt -I$(TEST_MOCK)/boot_irq_time \
	-I$(TEST_INC) $(KERNEL_INC) $(LIBC_INC)

$(TEST_BLD)/x86_madt_acpi.o: $(TESTS_DIR)/kernel/arch/x86_64/intr/apic/acpi.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(X86_MADT_PARSE_CFLAGS) -c $< -o $@

$(TEST_BLD)/x86_madt_nmi.o: $(TESTS_DIR)/kernel/arch/x86_64/intr/apic/nmi.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(X86_MADT_PARSE_CFLAGS) -c $< -o $@

$(TEST_BLD)/x86_madt_lapic.o: $(TESTS_DIR)/kernel/arch/x86_64/intr/apic/lapic.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(X86_MADT_PARSE_CFLAGS) -c $< -o $@

$(TEST_BLD)/x86_madt_boot.o: $(TESTS_DIR)/kernel/arch/x86_64/smp/boot.c
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(X86_MADT_PARSE_CFLAGS) -c $< -o $@

LINK_CFLAGS_x86-madt-parse = $(X86_MADT_PARSE_CFLAGS)
LINK_GROUP_x86-madt-parse := \
	$(TEST_BLD)/x86_madt_acpi.o \
	$(TEST_BLD)/x86_madt_nmi.o \
	$(TEST_BLD)/x86_madt_lapic.o \
	$(TEST_BLD)/x86_madt_boot.o

# ── x86 per-AP GDT/TSS/IST builder (remove-nr-cpus Task 9) ─────
# Pure header-inline construction (kernel/include/arch/x86_64/tss.h):
# the test needs the kernel headers and nothing else.  The link group is
# intentionally empty — the UUT is compiled into the case TU.
X86_AP_GDT_TSS_CFLAGS := $(HOST_CFLAGS) -I$(TEST_MOCK)/boot_irq_time \
	-DOS01_KERNEL_SRC=\"$(TESTS_DIR)\" $(KERNEL_INC) $(LIBC_INC)
LINK_CFLAGS_x86-ap-gdt-tss = $(X86_AP_GDT_TSS_CFLAGS)
LINK_GROUP_x86-ap-gdt-tss :=

# ── AArch64 low-address AP boot descriptor + AP idle storage plan
# (remove-nr-cpus Task 10).  Pure headers; source-scan access needs
# OS01_KERNEL_SRC.
# The aarch64 headers pull the real percpu_t (host shadow supplies the
# lock/per-CPU plumbing), so suppress the kernel spinlock headers.
AARCH64_BOOT_DESC_CFLAGS := $(HOST_CFLAGS) -I$(TEST_MOCK)/boot_irq_time \
	-D__SPINLOCK_H__ -D_ARCH_AARCH64_SPINLOCK_H \
	-DOS01_HOST_PERCPU_T_PROVIDED -DOS01_MOCK_SCHED_BALANCE_CAND \
	-DOS01_KERNEL_SRC=\"$(TESTS_DIR)\" $(KERNEL_INC) $(LIBC_INC)
LINK_CFLAGS_aarch64-boot-desc = $(AARCH64_BOOT_DESC_CFLAGS)
LINK_GROUP_aarch64-boot-desc :=


# ── x86_64 signal delivery CPL gate ───────────────────────────
# The PRODUCTION trap TU is linked into the host binary so the CPL
# guard is observed by RUNNING arch_do_signal_delivery() instead of
# grepping kernel/arch/x86_64/intr/trap.c.  --gc-sections drops the
# trap.c functions the test never calls, so only the handful of symbols
# the delivery path needs have to be stubbed.
ARCH_SIGNAL_DELIVERY_HOST_CFLAGS := $(HOST_CFLAGS) -DOS01_SELFTEST=1 \
	$(KERNEL_INC) $(LIBC_INC) -I$(TEST_INC) \
	-I$(TEST_MOCK)/arch_signal_delivery \
	-ffunction-sections -fdata-sections

$(TEST_BLD)/x86_trap_production.o: \
		$(TESTS_DIR)/kernel/arch/x86_64/intr/trap.c \
		$(TESTS_DIR)/kernel/include/sched/task.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/trap.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/fpu.h \
		$(TESTS_DIR)/kernel/include/uapi/time.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(ARCH_SIGNAL_DELIVERY_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/x86_syscall_frame_production.o: \
		$(TESTS_DIR)/kernel/arch/x86_64/intr/syscall_frame.c \
		$(TESTS_DIR)/kernel/include/sched/task.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/fpu.h \
		$(TESTS_DIR)/kernel/include/uapi/time.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(ARCH_SIGNAL_DELIVERY_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/arch_signal_delivery_stubs.o: \
		$(TEST_MOCK)/arch_signal_delivery/arch_signal_delivery_stubs.c \
		$(TEST_MOCK)/arch_signal_delivery/arch_signal_delivery_stubs.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(ARCH_SIGNAL_DELIVERY_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_arch_signal_delivery.o: \
		$(TEST_CASES)/test_arch_signal_delivery.c \
		$(TEST_MOCK)/arch_signal_delivery/arch_signal_delivery_stubs.h \
		$(TESTS_DIR)/kernel/include/arch/x86_64/fpu.h \
		$(TESTS_DIR)/kernel/include/uapi/time.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(ARCH_SIGNAL_DELIVERY_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/arch_signal_delivery_signal_production.o: \
		$(TESTS_DIR)/kernel/sched/signal.c \
		$(TESTS_DIR)/kernel/include/sched/signal.h \
		$(TESTS_DIR)/kernel/include/sched/task.h
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(ARCH_SIGNAL_DELIVERY_HOST_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_arch_signal_delivery.elf: \
		$(TEST_BLD)/test_arch_signal_delivery.o \
		$(TEST_BLD)/x86_trap_production.o \
		$(TEST_BLD)/x86_syscall_frame_production.o \
		$(TEST_BLD)/arch_signal_delivery_signal_production.o \
		$(TEST_BLD)/arch_signal_delivery_stubs.o
	$(HOST_CC) -Wl,--gc-sections -o $@ $^

# ── AArch64 production-TU signal delivery behavior test ───────────────
# Compiles the real kernel/arch/aarch64/intr/signal.c and kernel/sched/signal.c
# on the host with the AArch64 pt_regs_t layout (via mock arch/regs.h) and
# --gc-sections so only the delivery path symbols need host stubs.
AARCH64_SIGDELIV_CFLAGS := $(HOST_CFLAGS) -DOS01_SELFTEST=1 \
	-I$(TEST_MOCK)/aarch64_signal_delivery \
	-I$(TEST_MOCK)/intr_dispatch/aarch64 \
	$(KERNEL_INC) $(LIBC_INC) -I$(TEST_INC) \
	-ffunction-sections -fdata-sections

AARCH64_SIGDELIV_MOCK_HDRS := \
	$(TEST_MOCK)/aarch64_signal_delivery/arch/cpu.h \
	$(TEST_MOCK)/aarch64_signal_delivery/arch/context.h \
	$(TEST_MOCK)/aarch64_signal_delivery/arch/spinlock.h \
	$(TEST_MOCK)/intr_dispatch/aarch64/arch/regs.h

$(TEST_BLD)/aarch64_signal_production.o: \
		$(TESTS_DIR)/kernel/arch/aarch64/intr/signal.c \
		$(TESTS_DIR)/kernel/include/arch/thread.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/regs.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/syscall.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/user_task.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/user_vm.h \
		$(TESTS_DIR)/kernel/include/sched/signal.h \
		$(TESTS_DIR)/kernel/include/sched/task.h \
		$(AARCH64_SIGDELIV_MOCK_HDRS)
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(AARCH64_SIGDELIV_CFLAGS) -c $< -o $@

$(TEST_BLD)/aarch64_sigdeliv_signal_production.o: \
		$(TESTS_DIR)/kernel/sched/signal.c \
		$(TESTS_DIR)/kernel/include/sched/signal.h \
		$(TESTS_DIR)/kernel/include/sched/task.h \
		$(AARCH64_SIGDELIV_MOCK_HDRS)
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(AARCH64_SIGDELIV_CFLAGS) -c $< -o $@

$(TEST_BLD)/aarch64_signal_delivery_stubs.o: \
		$(TEST_MOCK)/aarch64_signal_delivery/aarch64_signal_delivery_stubs.c \
		$(TEST_MOCK)/aarch64_signal_delivery/aarch64_signal_delivery_stubs.h \
		$(AARCH64_SIGDELIV_MOCK_HDRS)
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(AARCH64_SIGDELIV_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_aarch64_signal_delivery.o: \
		$(TEST_CASES)/test_aarch64_signal_delivery.c \
		$(TEST_MOCK)/aarch64_signal_delivery/aarch64_signal_delivery_stubs.h \
		$(TESTS_DIR)/kernel/include/arch/thread.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/regs.h \
		$(TESTS_DIR)/kernel/include/arch/aarch64/syscall.h \
		$(AARCH64_SIGDELIV_MOCK_HDRS)
	@mkdir -p $(TEST_BLD)
	$(HOST_CC) $(AARCH64_SIGDELIV_CFLAGS) -c $< -o $@

$(TEST_BLD)/test_aarch64_signal_delivery.elf: \
		$(TEST_BLD)/test_aarch64_signal_delivery.o \
		$(TEST_BLD)/aarch64_signal_production.o \
		$(TEST_BLD)/aarch64_sigdeliv_signal_production.o \
		$(TEST_BLD)/aarch64_signal_delivery_stubs.o
	$(HOST_CC) -Wl,--gc-sections -o $@ $^
