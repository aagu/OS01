# Every generated .d file under $(TEST_BLD), at ANY nesting depth.
#
# The previous depth-limited wildcard (…/*.d …/*/*.d …/*/*/*.d) silently
# ignored every object nested deeper than three levels — the
# arch/x86_64/** tree is four to eight levels deep — so their header
# dependencies were never applied and the objects stayed stale across
# kernel header changes.  That is how boot2-context linked a boot_irq.o
# still compiled against the pre-1d0581d6 static percpu_data layout
# against a new percpu.o: x86_boot_irq_context_prepare() then read the
# wrong percpu_t fields and the BOOT-2 context/tick/rtc tests died with
# "[boot-2] FATAL stage=context".
#
# Enumerate instead of guessing depths: the kernel build derives its
# dependency list from the known object list (kernel/Makefile: ALL_DEPS)
# and is depth-agnostic for the same reason.  The scan costs a few
# milliseconds; on a clean tree TEST_BLD does not exist yet and the
# (silent) find returns nothing, which is correct — a first build
# compiles everything anyway.
HOST_DEPFILES := $(sort $(shell find $(TEST_BLD) -name '*.d' 2>/dev/null) $(HOST_EXTRA_DEPFILES))

host_stale_dep_object = $(if $(filter $(1:.d=.o):,$(firstword $(2))),$(if $(filter %.c %.cc %.cpp %.cxx %.s %.S,$(word 2,$(2))),$(if $(wildcard $(word 2,$(2))),,$(1:.d=.o))))
HOST_STALE_DEP_OBJECTS := $(strip $(foreach depfile,$(HOST_DEPFILES),$(call host_stale_dep_object,$(depfile),$(filter-out \,$(file <$(depfile))))))

ifneq ($(HOST_STALE_DEP_OBJECTS),)
.PHONY: _host_depfile_rebuild
$(HOST_STALE_DEP_OBJECTS): _host_depfile_rebuild
endif

-include $(filter-out $(HOST_STALE_DEP_OBJECTS:.o=.d),$(HOST_DEPFILES))
