# ── OS01 project configuration ──────────────────────────────────
# Included at the very top of the root Makefile. Selects the profile,
# includes it (toolchain + target config), and defines the capability
# gate and the controlled recursive-Make helper (os01_submake).
#
# Can also be invoked standalone for profile introspection:
#   make -f mk/project.mk PROFILE=<name> -n

include $(abspath $(dir $(lastword $(MAKEFILE_LIST)))/..)/mk/host-python.mk

PROFILE ?= x86_64-clang
# Offline builds use only local caches/sources and fail on any downloader.
OFFLINE ?= 0
# Default profile — owns the project-root kernel.bin / disk.img compat copies;
# `clean` removes them only when PROFILE == DEFAULT_PROFILE.
DEFAULT_PROFILE ?= x86_64-clang
# ── Image set selection ──────────────────────────────────────────
# Default product image is the minimal bootable base set. Payload sets
# (desktop/ssh/dev/games/compat/test-*) are selected explicitly with
# IMAGE_SET=<name> or through the suite mapping below.
IMAGE_SET_DEFAULT ?= base
# Explicit IMAGE_SET (command line, environment or override) always wins.
# Test suites that need payloads outside base select their set directory
# automatically; recursive sub-makes inherit SUITE/MODE through MAKEFLAGS
# or re-derive the same mapping from the variables below.
_OS01_SUITE_IMAGE_SET :=
ifneq ($(strip $(SUITE)),)
ifeq ($(filter $(SUITE),gfx gui resolution gui-desktop terminal-wm wm),$(SUITE))
_OS01_SUITE_IMAGE_SET := test-gui
endif
ifeq ($(SUITE),monitor)
_OS01_SUITE_IMAGE_SET := test-monitor
endif
ifeq ($(SUITE),driver-model)
_OS01_SUITE_IMAGE_SET := test-driver
endif
ifeq ($(SUITE),dynamic-smp-product)
_OS01_SUITE_IMAGE_SET := test-suite
endif
endif
ifeq ($(MODE),user-runtime)
ifneq ($(filter $(USER_RUNTIME_CASE),fp map-shared dynamic-smp-product),)
_OS01_SUITE_IMAGE_SET := test-suite
endif
endif
ifeq ($(origin IMAGE_SET),undefined)
IMAGE_SET := $(if $(_OS01_SUITE_IMAGE_SET),$(_OS01_SUITE_IMAGE_SET),$(IMAGE_SET_DEFAULT))
endif
ifeq ($(strip $(IMAGE_SET)),)
$(error IMAGE_SET must not be empty)
endif
KERNEL_SELFTEST ?=
KERNEL_CANARY_SELFTEST ?=
# Extra kernel compile flags (test/debug knob; also the flags-cache contract
# test's handle). Whitelisted below so it crosses the controlled sub-make
# boundary, and folded into ALL_CFLAGS by kernel/Makefile so the CFLAGS
# fingerprint stamp sees it.
KERNEL_EXTRA_CFLAGS ?=

# ── Shared variant validation helpers ────────────────────────────
define _require_bool_var
ifeq ($$(filter $$($(1)),0 1),)
$$(error $(1)='$$($(1))' must be 0 or 1)
endif
endef
$(eval $(call _require_bool_var,OFFLINE))

define _require_enum_var
ifneq ($$(strip $$($(1))),)
ifeq ($$(filter $$($(1)),$$($(2))),)
$$(error $(1)='$$($(1))' is not one of: $$($(2)))
endif
endif
endef

# Single-token -D<PREFIX>=<val> selector -> KERNEL_EXTRA_CFLAGS + *_CASE.
# $(1)=var $(2)=valid-list-var $(3)=cflag-var $(4)=case-var
define _kv_cflag_variant
$$(eval $$(call _require_enum_var,$(1),$(2)))
ifeq ($$($(1)),none)
$(3) :=
else ifneq ($$(strip $$($(1))),)
$(3) := -D$(1)=$$($(1))
else
$(3) :=
endif
ifneq ($$(strip $$($(3))),)
ifeq ($$(findstring $(1)=,$$(KERNEL_EXTRA_CFLAGS)),)
override KERNEL_EXTRA_CFLAGS := $$(strip $$(KERNEL_EXTRA_CFLAGS) $$($(3)))
endif
endif
$(4) := $$(firstword $$(foreach c,$$(filter-out none,$$($(2))),$$(if $$(findstring $(1)=$$(c),$$(KERNEL_EXTRA_CFLAGS)),$$(c))))
endef

# ── DRIVER_MODEL_FAULT — driver model matrix fault fixture ─────────
# Each non-none value enables a kernel-internal fault injection that the
# matrix harness drives per-case.  The enum lives here so both the
# profile (kernel build dir) and the matrix harness (path slugs) reject
# unknown values at parse time.
DRIVER_MODEL_FAULT ?= none
DRIVER_MODEL_FAULTS_VALID := none observe bad-nic-bar adapter-fail ahci-empty irq-conflict
$(eval $(call _require_enum_var,DRIVER_MODEL_FAULT,DRIVER_MODEL_FAULTS_VALID))
ifneq ($(filter none,$(DRIVER_MODEL_FAULT)),)
else ifneq ($(filter config/inittab.test,$(INITTAB_FILE)),)
$(error DRIVER_MODEL_FAULT=$(DRIVER_MODEL_FAULT) cannot be combined with INITTAB_FILE=config/inittab.test)
endif

# ── FB_RESOLUTION_TEST — test-only framebuffer fault surface ────
FB_RESOLUTION_TEST ?= 0
$(eval $(call _require_bool_var,FB_RESOLUTION_TEST))

# ── X86_INTR_FAULT_TEST — isolated destructive dispatch probe ────
# Probe-selection macro travels through KERNEL_EXTRA_CFLAGS; the variant
# slug is derived from that same macro.
X86_INTR_FAULT_TEST ?=
X86_INTR_FAULT_TESTS_VALID := none bp nmi trace-read trace-bad-fp
$(eval $(call _require_enum_var,X86_INTR_FAULT_TEST,X86_INTR_FAULT_TESTS_VALID))
ifeq ($(X86_INTR_FAULT_TEST),bp)
X86_INTR_FAULT_CFLAGS := -DX86_INTR_FAULT_TEST_BP=1
else ifeq ($(X86_INTR_FAULT_TEST),nmi)
X86_INTR_FAULT_CFLAGS := -DX86_INTR_FAULT_TEST_NMI=1
else ifeq ($(X86_INTR_FAULT_TEST),trace-read)
X86_INTR_FAULT_CFLAGS := -DX86_INTR_FAULT_TEST_TRACE_READ=1
else ifeq ($(X86_INTR_FAULT_TEST),trace-bad-fp)
X86_INTR_FAULT_CFLAGS := -DX86_INTR_FAULT_TEST_TRACE_BAD_FP=1
else
X86_INTR_FAULT_CFLAGS :=
endif
ifneq ($(strip $(X86_INTR_FAULT_CFLAGS)),)
ifeq ($(findstring $(X86_INTR_FAULT_CFLAGS),$(KERNEL_EXTRA_CFLAGS)),)
override KERNEL_EXTRA_CFLAGS := $(strip $(KERNEL_EXTRA_CFLAGS) $(X86_INTR_FAULT_CFLAGS))
endif
endif
X86_INTR_FAULT_CASE := $(if $(findstring X86_INTR_FAULT_TEST_BP,$(KERNEL_EXTRA_CFLAGS)),bp,$(if $(findstring X86_INTR_FAULT_TEST_NMI,$(KERNEL_EXTRA_CFLAGS)),nmi,$(if $(findstring X86_INTR_FAULT_TEST_TRACE_READ,$(KERNEL_EXTRA_CFLAGS)),trace-read,$(if $(findstring X86_INTR_FAULT_TEST_TRACE_BAD_FP,$(KERNEL_EXTRA_CFLAGS)),trace-bad-fp,))))

# ── X86_SMP_BOOT_TEST — BOOT-1 CPU-lifecycle fault matrix ────────
X86_SMP_BOOT_TEST ?=
X86_SMP_BOOT_TESTS_VALID := none delay-online no-online no-scheduler
$(eval $(call _require_enum_var,X86_SMP_BOOT_TEST,X86_SMP_BOOT_TESTS_VALID))
ifeq ($(X86_SMP_BOOT_TEST),delay-online)
X86_SMP_BOOT_CFLAGS := -DX86_SMP_BOOT_TEST_DELAY_ONLINE=1
else ifeq ($(X86_SMP_BOOT_TEST),no-online)
X86_SMP_BOOT_CFLAGS := -DX86_SMP_BOOT_TEST_NO_ONLINE=1
else ifeq ($(X86_SMP_BOOT_TEST),no-scheduler)
X86_SMP_BOOT_CFLAGS := -DX86_SMP_BOOT_TEST_NO_SCHEDULER=1
else
X86_SMP_BOOT_CFLAGS :=
endif
ifneq ($(strip $(X86_SMP_BOOT_CFLAGS)),)
ifeq ($(findstring $(X86_SMP_BOOT_CFLAGS),$(KERNEL_EXTRA_CFLAGS)),)
override KERNEL_EXTRA_CFLAGS := $(strip $(KERNEL_EXTRA_CFLAGS) $(X86_SMP_BOOT_CFLAGS))
endif
endif
X86_SMP_BOOT_CASE := $(if $(findstring X86_SMP_BOOT_TEST_DELAY_ONLINE,$(KERNEL_EXTRA_CFLAGS)),delay-online,$(if $(findstring X86_SMP_BOOT_TEST_NO_ONLINE,$(KERNEL_EXTRA_CFLAGS)),no-online,$(if $(findstring X86_SMP_BOOT_TEST_NO_SCHEDULER,$(KERNEL_EXTRA_CFLAGS)),no-scheduler,)))
ifneq ($(strip $(X86_SMP_BOOT_CASE)),)
ifneq ($(filter 1,$(KERNEL_SELFTEST) $(OS01_SYSTEST) $(OS01_NETTEST) $(KERNEL_CANARY_SELFTEST) $(KERNEL_TEST_FORCE_NO_RNDRRS) $(FB_RESOLUTION_TEST) $(CAPACITY_TEST) $(ARCH6_FSSTRESS_TEST)),)
$(error X86_SMP_BOOT_TEST=$(X86_SMP_BOOT_CASE) cannot be combined with KERNEL_SELFTEST/OS01_SYSTEST/OS01_NETTEST/KERNEL_CANARY_SELFTEST/KERNEL_TEST_FORCE_NO_RNDRRS/FB_RESOLUTION_TEST/CAPACITY_TEST/ARCH6_FSSTRESS_TEST)
endif
endif

# ── BOOT-2..5 matrix selectors (via KERNEL_EXTRA_CFLAGS) ─────────
X86_BOOT_IRQ_TIME_TEST ?=
X86_BOOT_IRQ_TIME_TESTS_VALID := none force-rtc rtc-timeout bsp-lapic-fail unsafe-open
# override KERNEL_EXTRA_CFLAGS := $(strip $(KERNEL_EXTRA_CFLAGS) $(X86_BOOT_IRQ_TIME_CFLAGS))
$(eval $(call _kv_cflag_variant,X86_BOOT_IRQ_TIME_TEST,X86_BOOT_IRQ_TIME_TESTS_VALID,X86_BOOT_IRQ_TIME_CFLAGS,X86_BOOT_IRQ_TIME_CASE))

BOOT_FAILURE_TEST ?=
BOOT_FAILURE_TESTS_VALID := none required-subsys optional-subsys registration root tty pty stdio init child-fds
# override KERNEL_EXTRA_CFLAGS := $(strip $(KERNEL_EXTRA_CFLAGS) $(BOOT_FAILURE_CFLAGS))
$(eval $(call _kv_cflag_variant,BOOT_FAILURE_TEST,BOOT_FAILURE_TESTS_VALID,BOOT_FAILURE_CFLAGS,BOOT_FAILURE_CASE))

BOOT_CONTRACT_TEST ?=
BOOT_CONTRACT_TESTS_VALID := none reverse missing cycle
$(eval $(call _kv_cflag_variant,BOOT_CONTRACT_TEST,BOOT_CONTRACT_TESTS_VALID,BOOT_CONTRACT_CFLAGS,BOOT_CONTRACT_CASE))

BOOT_SERVICES_TEST ?= none
BOOT_SERVICES_TESTS_VALID := none overlap
$(eval $(call _kv_cflag_variant,BOOT_SERVICES_TEST,BOOT_SERVICES_TESTS_VALID,BOOT_SERVICES_CFLAGS,BOOT_SERVICES_CASE))
ifeq ($(BOOT_SERVICES_CASE),)
BOOT_SERVICES_CASE := $(if $(filter overlap,$(BOOT_SERVICES_TEST)),overlap,)
endif

# ── CAPACITY_TEST / ARCH6_FSSTRESS_TEST / DOOM_TEST ──────────────
CAPACITY_TEST ?= 0
$(eval $(call _require_bool_var,CAPACITY_TEST))

ARCH6_FSSTRESS_TEST ?= 0
$(eval $(call _require_bool_var,ARCH6_FSSTRESS_TEST))
ifneq ($(filter 1,$(ARCH6_FSSTRESS_TEST)),)
ifneq ($(filter 1,$(TERM_PRESENT_TEST)),)
$(error ARCH6_FSSTRESS_TEST=1 cannot be combined with TERM_PRESENT_TEST=1)
endif
ifneq ($(INITTAB_FILE),config/inittab.arch6-fsstress)
$(error ARCH6_FSSTRESS_TEST=1 requires INITTAB_FILE=config/inittab.arch6-fsstress)
endif
endif

# ── Variant slugs (BEFORE the profile include!) ───────────────
# IMAGE_VARIANT / USER_VARIANT are immediate (:=) so the profile include
# and every component see the resolved paths at parse time.
ifneq ($(filter 1,$(KERNEL_CANARY_SELFTEST)),)
ifneq ($(filter 1,$(KERNEL_SELFTEST) $(OS01_SYSTEST) $(OS01_NETTEST) $(CAPACITY_TEST)),)
$(error KERNEL_CANARY_SELFTEST=1 cannot be combined with KERNEL_SELFTEST=1, OS01_SYSTEST=1, OS01_NETTEST=1, or CAPACITY_TEST=1)
endif
endif
ifeq ($(filter 1,$(TERM_PRESENT_TEST)),1)
USER_DEBUG := 1
endif

DOOM_TEST ?= 0
$(eval $(call _require_bool_var,DOOM_TEST))
OS01_TESTD ?= 0
$(eval $(call _require_bool_var,OS01_TESTD))
OS01_USERSPACE_TEST ?= 0
$(eval $(call _require_bool_var,OS01_USERSPACE_TEST))
ifneq ($(filter 1,$(OS01_USERSPACE_TEST)),)
ifneq ($(filter 1,$(OS01_SYSTEST) $(OS01_NETTEST) $(OS01_TESTD)),)
$(error OS01_USERSPACE_TEST=1 cannot be combined with OS01_SYSTEST=1, OS01_NETTEST=1, or OS01_TESTD=1)
endif
endif
ifneq ($(filter 1,$(DOOM_TEST)),)
ifneq ($(filter 1,$(TERM_PRESENT_TEST)),)
$(error DOOM_TEST=1 cannot be combined with TERM_PRESENT_TEST=1)
endif
endif

# ── KERNEL_UBSAN / KERNEL_KASAN — kernel sanitizer instrumentation ──
KERNEL_UBSAN ?= 0
KERNEL_KASAN ?= 0
KERNEL_LOCKDEP ?= 0
KERNEL_SANITIZER_TEST ?= none
$(eval $(call _require_bool_var,KERNEL_UBSAN))
$(eval $(call _require_bool_var,KERNEL_KASAN))
$(eval $(call _require_bool_var,KERNEL_LOCKDEP))
ifeq ($(filter $(KERNEL_SANITIZER_TEST),none ubsan kasan kasan-stack kasan-global),)
$(error KERNEL_SANITIZER_TEST='$(KERNEL_SANITIZER_TEST)' is not one of: none ubsan kasan kasan-stack kasan-global)
endif
ifeq ($(KERNEL_SANITIZER_TEST),ubsan)
ifneq ($(KERNEL_UBSAN),1)
$(error KERNEL_SANITIZER_TEST=ubsan requires KERNEL_UBSAN=1)
endif
endif
ifneq ($(filter $(KERNEL_SANITIZER_TEST),kasan kasan-stack kasan-global),)
ifneq ($(KERNEL_KASAN),1)
$(error KERNEL_SANITIZER_TEST=$(KERNEL_SANITIZER_TEST) requires KERNEL_KASAN=1)
endif
endif
ifneq ($(filter 1,$(KERNEL_UBSAN) $(KERNEL_KASAN)),)
ifneq ($(filter 1,$(TERM_PRESENT_TEST)),)
$(error KERNEL_UBSAN/KERNEL_KASAN cannot be combined with TERM_PRESENT_TEST=1)
endif
ifeq ($(PROFILE),aarch64-clang)
ifeq ($(KERNEL_UBSAN)$(KERNEL_KASAN),11)
$(error KERNEL_UBSAN and KERNEL_KASAN cannot be combined on aarch64-clang)
endif
else ifeq ($(filter x86_64-clang x86_64-clang-fixture,$(PROFILE)),)
$(error KERNEL_UBSAN/KERNEL_KASAN are only supported on x86_64 or aarch64-clang profiles; PROFILE='$(PROFILE)')
endif
endif

# ── Unified isolated-variant mutual-exclusion matrix ─────────────
ACTIVE_ISOLATED_VARIANTS := $(strip \
  $(if $(filter-out none,$(DRIVER_MODEL_FAULT)),DRIVER_MODEL_FAULT=$(DRIVER_MODEL_FAULT)) \
  $(if $(filter 1,$(FB_RESOLUTION_TEST)),FB_RESOLUTION_TEST=1) \
  $(if $(strip $(X86_INTR_FAULT_CASE)),X86_INTR_FAULT_TEST=$(X86_INTR_FAULT_CASE)) \
  $(if $(strip $(X86_SMP_BOOT_CASE)),X86_SMP_BOOT_TEST=$(X86_SMP_BOOT_CASE)) \
  $(if $(strip $(X86_BOOT_IRQ_TIME_CASE)),X86_BOOT_IRQ_TIME_TEST=$(X86_BOOT_IRQ_TIME_CASE)) \
  $(if $(strip $(BOOT_FAILURE_CASE)),BOOT_FAILURE_TEST=$(BOOT_FAILURE_CASE)) \
  $(if $(strip $(BOOT_CONTRACT_CASE)),BOOT_CONTRACT_TEST=$(BOOT_CONTRACT_CASE)) \
  $(if $(strip $(BOOT_SERVICES_CASE)),BOOT_SERVICES_TEST=$(BOOT_SERVICES_CASE)) \
  $(if $(filter 1,$(CAPACITY_TEST)),CAPACITY_TEST=1) \
  $(if $(filter 1,$(ARCH6_FSSTRESS_TEST)),ARCH6_FSSTRESS_TEST=1) \
  $(if $(filter 1,$(DOOM_TEST)),DOOM_TEST=1) \
  $(if $(filter 1,$(KERNEL_UBSAN) $(KERNEL_KASAN)),KERNEL_UBSAN/KERNEL_KASAN))
ifneq ($(ACTIVE_ISOLATED_VARIANTS),)
ifneq ($(words $(ACTIVE_ISOLATED_VARIANTS)),1)
$(error isolated variants cannot be combined: $(ACTIVE_ISOLATED_VARIANTS))
endif
ifneq ($(filter 1,$(KERNEL_SELFTEST) $(OS01_SYSTEST) $(OS01_NETTEST) $(KERNEL_CANARY_SELFTEST) $(KERNEL_TEST_FORCE_NO_RNDRRS)),)
$(error $(ACTIVE_ISOLATED_VARIANTS) cannot be combined with KERNEL_SELFTEST/OS01_SYSTEST/OS01_NETTEST/KERNEL_CANARY_SELFTEST/KERNEL_TEST_FORCE_NO_RNDRRS)
endif
endif

IMAGE_VARIANT := $(strip \
  $(if $(filter 1,$(DOOM_TEST)),doom-test) \
  $(if $(filter 1,$(ARCH6_FSSTRESS_TEST)),arch6-fsstress) \
  $(if $(filter 1,$(CAPACITY_TEST)),arch10-capacity) \
  $(if $(filter 1,$(OS01_SYSTEST)),systest) \
  $(if $(filter 1,$(OS01_TESTD)),testd) \
  $(if $(filter 1,$(OS01_USERSPACE_TEST)),userspace-test) \
  $(if $(filter 1,$(OS01_NETTEST)),nettest) \
  $(if $(filter 1,$(OS01_USER_DYNLIBC)),dynlibc) \
  $(if $(filter config/inittab.test,$(INITTAB_FILE)),inittab-test) \
  $(if $(filter 1,$(KERNEL_SELFTEST)),selftest) \
  $(if $(filter 1,$(KERNEL_CANARY_SELFTEST)),canary-selftest) \
  $(if $(filter 1,$(FB_RESOLUTION_TEST)),resolution-test) \
  $(if $(filter 1,$(TERM_PRESENT_TEST)),terminal-present) \
  $(if $(filter none,$(DRIVER_MODEL_FAULT)),,driver-model-$(DRIVER_MODEL_FAULT)) \
  $(if $(strip $(X86_INTR_FAULT_CASE)),intr-x86-fault-$(X86_INTR_FAULT_CASE)) \
  $(if $(strip $(X86_SMP_BOOT_CASE)),boot-lifecycle-$(X86_SMP_BOOT_CASE)) \
  $(if $(strip $(X86_BOOT_IRQ_TIME_CASE)),boot-irq-time-$(X86_BOOT_IRQ_TIME_CASE)) \
  $(if $(strip $(BOOT_FAILURE_CASE)),boot-failure-$(BOOT_FAILURE_CASE)) \
  $(if $(strip $(BOOT_CONTRACT_CASE)),boot-contract-$(BOOT_CONTRACT_CASE)) \
  $(if $(strip $(BOOT_SERVICES_CASE)),boot-services-$(BOOT_SERVICES_CASE)) \
  $(if $(filter 1,$(KERNEL_UBSAN)),san-ubsan) \
  $(if $(filter 1,$(KERNEL_KASAN)),san-kasan) \
  $(if $(filter 1,$(KERNEL_LOCKDEP)),lockdep))
USER_VARIANT  := $(if $(filter 1,$(DOOM_TEST)),doom-diag)$(if $(filter 1,$(ARCH6_FSSTRESS_TEST)),arch6-fsstress)$(if $(filter 1,$(CAPACITY_TEST)),arch10-capacity)$(if $(filter 1,$(OS01_SYSTEST)),systest)$(if $(filter 1,$(FB_RESOLUTION_TEST)),resolution-test)$(if $(filter 1,$(USER_DEBUG)),user-debug)$(if $(filter 1,$(OS01_TESTD)),testd)$(if $(filter 1,$(OS01_USERSPACE_TEST)),userspace-test)

OS01_ROOT := $(abspath $(dir $(lastword $(MAKEFILE_LIST)))/..)
OS01_PROFILE_FILE := $(OS01_ROOT)/mk/profiles/$(PROFILE).mk
ifeq ($(wildcard $(OS01_PROFILE_FILE)),)
$(error unsupported PROFILE='$(PROFILE)')
endif
include $(OS01_PROFILE_FILE)

# Image-set-scoped output root: the default set keeps the historical
# build/<profile>/image layout; every other set lives under
# build/<profile>/image/sets/<set>, so images, staging trees, manifests and
# writable test disks of different sets can never collide.
IMAGE_SET_ROOT := $(BUILD_DIR)/image$(if $(filter $(IMAGE_SET),$(IMAGE_SET_DEFAULT)),,/sets/$(IMAGE_SET))

# x86-only feature gates (TARGET_TRIPLE is resolved by the profile include above).
define _require_x86_target
ifneq ($$(filter 1,$$($(1))),)
ifeq ($$(filter x86_64%,$$(TARGET_TRIPLE)),)
$$(error $(1)=1 is only supported on x86 targets; TARGET_TRIPLE='$$(TARGET_TRIPLE)')
endif
endif
endef
$(foreach v,FB_RESOLUTION_TEST CAPACITY_TEST KERNEL_CANARY_SELFTEST,$(eval $(call _require_x86_target,$(v))))

# ── Capability gate ────────────────────────────────────────────
# $(call require_capability,<cap>) aborts during parse / recipe
# expansion when the selected profile does not declare <cap>.
define require_capability
$(if $(filter $(1),$(PROFILE_CAPABILITIES)),,$(error PROFILE='$(PROFILE)' lacks capability '$(1)'))
endef

# Same gate but a no-op when the capability name is empty (generated
# rules that pass an optional capability).
define require_capability_opt
$(if $(1),$(call require_capability,$(1)))
endef

# ── Controlled recursive Make ──────────────────────────────────
# GNU Make's MFLAGS contains only options, never command-line variable
# definitions.  Using it directly avoids trying to parse MAKEFLAGS ourselves:
# escaped whitespace in a value (VAR=one\ two) spans Make words and can leave
# a tail that looks like an option or target after a word-at-a-time filter.
# MFLAGS also keeps concatenated letter flags in their required leading,
# dash-prefixed form and preserves jobserver/long options.  Whitelisted
# overrides are passed explicitly by OS01_SUBMAKE_ARGS below.
OS01_SUBMAKEFLAGS = $(MFLAGS)

COMPILER_LAUNCHER ?=
CCACHE_DIR ?=
CCACHE_BASEDIR ?=
CCACHE_COMPILERCHECK ?=

# os01_submake — root-only controlled sub-make. The leading "+" is a recipe
# prefix (runs even under -n) and is not part of the shell command; there is
# deliberately no second "+" in front of $(MAKE).
# os01_submake_cmd is the command without the "+" prefix, safe inside shell blocks.
os01_submake_cmd = env -i PATH="$(PATH)" HOME="$(HOME)" TMPDIR="$(TMPDIR)" \
  $(if $(COMPILER_LAUNCHER),COMPILER_LAUNCHER="$(COMPILER_LAUNCHER)") \
  $(if $(CCACHE_DIR),CCACHE_DIR="$(CCACHE_DIR)") \
  $(if $(CCACHE_BASEDIR),CCACHE_BASEDIR="$(CCACHE_BASEDIR)") \
  $(if $(CCACHE_COMPILERCHECK),CCACHE_COMPILERCHECK="$(CCACHE_COMPILERCHECK)") \
  MAKEFLAGS="$(OS01_SUBMAKEFLAGS)" $(MAKE) MAKEOVERRIDES= \
  -C $(1) OS01_PROFILE_FILE="$(OS01_PROFILE_FILE)" PROFILE="$(PROFILE)" $(2)

define os01_submake
+$(call os01_submake_cmd,$(1),$(2))
endef

# Whitelisted overrides allowed across the controlled sub-make boundary.
# Each is appended as an explicit command-line argument only when set; never
# through MAKEFLAGS. UEFI_CLANG and the QEMU / firmware path overrides are
# explicitly allowed by the spec and included here so the adapters of later
# tasks can rely on them without rework. OS01_SUBMAKE_ARGS is recursive so it
# is evaluated at recipe-expansion time — after the root Makefile has applied
# its LOG_TARGET / INITTAB_FILE / ... defaults.  Every value is shell-quoted
# (the arguments reach the sub-make through a recipe shell) so an absolute
# toolchain path containing spaces survives as a single VAR=value argument.
OS01_SUBMAKE_ALLOWED := IMAGE_SET OSPKG_TRUST_JSON OFFLINE SCOPE CLANG UEFI_CLANG LLVM_AR LLVM_NM LLVM_OBJCOPY LLVM_OBJDUMP LLVM_READOBJ LLVM_READELF TARGET_LD RUNTIME_PROVIDER LOG_TARGET KERNEL_SELFTEST KERNEL_CANARY_SELFTEST KERNEL_TEST_FORCE_NO_RNDRRS KERNEL_EXTRA_CFLAGS KERNEL_EXTRA_LDFLAGS OS01_SYSTEST OS01_TESTD OS01_USERSPACE_TEST OS01_NETTEST OS01_USER_DYNLIBC INITTAB_FILE AARCH64_QEMU SMP AARCH64_EL0_TEST AARCH64_SMP_TEST_NO_ACK_CPU AARCH64_SYNC_FAULT_TEST AARCH64_SERROR_TEST AARCH64_EXCEPTION_TRACE_TEST AARCH64_M1_TEST AARCH64_SCHED_TEST AARCH64_AP_SCHED_TEST AARCH64_SCHED_TICK_TEST AARCH64_USER_RUNTIME_TEST AARCH64_UEFI_FIRMWARE_SOURCE AARCH64_PLATFORM AARCH64_BOOT_BLOCK_BASE AARCH64_BUILD_ROOT QEMU_BIN DEBUG DEBUG_CHANNELS DRIVER_MODEL_FAULT FB_SHADOW FB_RESOLUTION_TEST USER_DEBUG TERM_PRESENT_TEST COMPILER_LAUNCHER CCACHE_DIR CCACHE_BASEDIR CCACHE_COMPILERCHECK HOST_TEST_JOBS CAPACITY_TEST ARCH6_FSSTRESS_TEST BOOT_FAILURE_TEST BOOT_CONTRACT_TEST BOOT_SERVICES_TEST DOOM_TEST KERNEL_UBSAN KERNEL_KASAN KERNEL_LOCKDEP KERNEL_SANITIZER_TEST SANITIZER_EXCLUDE_FILE ITIMER_ACCEPTANCE ITIMER_ACCEPTANCE_TRACE AARCH64_NET_BOOT_TEST ARCH_ENABLE_LWIP OS01_PCI_MSI_SELFTEST OS01_Q8B_SDHCI_DIAG
OS01_SUBMAKE_ARGS = $(foreach v,$(OS01_SUBMAKE_ALLOWED),$(if $($(v)),$(v)="$($(v))"))

# ── D05: Doom asset root-level input validation ───────────────
unexport DOOM_IWAD DOOM_IWAD_SHA256 DOOM_IWAD_LICENSE DOOM_IWAD_SOURCE
DOOM_ASSET_COUNT := $(words $(if $(strip $(value DOOM_IWAD)),1,) $(if $(strip $(value DOOM_IWAD_SHA256)),1,) $(if $(strip $(value DOOM_IWAD_LICENSE)),1,) $(if $(strip $(value DOOM_IWAD_SOURCE)),1,))
ifneq ($(filter 1 2 3,$(DOOM_ASSET_COUNT)),)
  ifeq ($(filter clean,$(MAKECMDGOALS)),)
    $(error partial DOOM_IWAD asset inputs: all four variables (DOOM_IWAD, DOOM_IWAD_SHA256, DOOM_IWAD_LICENSE, DOOM_IWAD_SOURCE) must be provided together)
  endif
endif

# ── Sysroot generation protocol (spec: sysroot single-writer) ──
# The publish lock lives at build/.locks/<profile>/publish — OUTSIDE
# $(BUILD_DIR), so profile clean (rm -rf build/<profile>) can never remove it.
# It is acquired by atomic mkdir, retried for 60 s, and only a stale lock is
# removed by `make unlock-profile FORCE_UNLOCK=1`. publish, clean and
# unlock-profile all use it.
LOCK_DIR := $(OS01_ROOT)/build/.locks/$(PROFILE)/publish
# Generation read leases: one empty directory per in-flight artifact recipe
# consuming the published generation. publish/clean check them while holding
# the lock; clean fails (and deletes nothing) if any lease exists.
LEASES_DIR := $(BUILD_DIR)/leases
# Published immutable generations and the publish stamp (sysroot.mk is the
# only writer of both).
SYSROOT_GENERATIONS_DIR := $(BUILD_DIR)/sysroot-generations
SYSROOT_STAMP := $(BUILD_DIR)/stamps/sysroot.stamp

# os01_acquire_publish_lock — shared publish-lock prologue (shell text, one
# logical line: every newline backslash-escaped, same shape as
# os01_submake_cmd). Acquires $(LOCK_DIR) by atomic mkdir with the 60 s
# bounded retry, installs the remove-on-exit trap and writes the owner
# record; the caller releases the lock (rm owner + rmdir) and owns whatever
# comes next (generation resolution, lease creation, lease wait). Every
# recipe that takes the publish lock — sysroot publish (sysroot.mk), the
# kernel/user/busybox artifact recipes (kernel.mk/user.mk) and clean
# (run.mk) — expands this instead of carrying its own copy. The trap uses
# the double-quote-escaped form so the same text also works inside the
# $(SHELL) -ec '...' single-quoted wrappers of kernel.mk/user.mk (no raw
# single quotes); with no shell-expandable content inside, it is equivalent
# to the single-quoted form previously used by sysroot.mk/run.mk.
define os01_acquire_publish_lock
mkdir -p "$(dir $(LOCK_DIR))"; \
i=0; \
while ! mkdir "$(LOCK_DIR)" 2>/dev/null; do \
  i=$$((i+1)); \
  if [ $$i -ge 600 ]; then \
    echo "ERROR: publish lock $(LOCK_DIR) held by:"; \
    cat "$(LOCK_DIR)/owner" 2>/dev/null || true; \
    exit 1; \
  fi; \
  sleep 0.1; \
done; \
trap "rm -f \"$(LOCK_DIR)/owner\"; rmdir \"$(LOCK_DIR)\" 2>/dev/null || true" EXIT; \
echo "$$$$ $(MAKECMDGOALS) $$(date +%s)" > "$(LOCK_DIR)/owner";
endef

# FORCE — always out-of-date prerequisite for recipes that must run on every
# invocation (content-gated staging stamps, the kernel artifact recipe).
.PHONY: FORCE
FORCE:

# DRY_RUN — nonempty exactly when the current invocation is a dry run (-n).
# GNU make puts the bare-letter flags as the FIRST word of MAKEFLAGS whenever
# any letter flag is set (e.g. "n", "knw"); value flags (-j2, -Oline for
# --output-sync=line, ...) start with "-" and are excluded, so a bare-letter
# first word containing "n" means -n precisely.
DRY_RUN = $(if $(filter-out -%,$(firstword $(MAKEFLAGS))),$(findstring n,$(firstword $(MAKEFLAGS))))
