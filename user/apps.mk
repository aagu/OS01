# Shared discovery contract: included by both root publishing and user builds.
# Only immediate user/*/app.mk directories define applications; common/ has none.
USER_SOURCE_DIR := $(OS01_ROOT)/user
USER_APP_MAKEFILES := $(sort $(wildcard $(USER_SOURCE_DIR)/*/app.mk))
ifeq ($(filter 1,$(OS01_TESTD) $(OS01_USERSPACE_TEST)),)
USER_APP_MAKEFILES := $(filter-out $(USER_SOURCE_DIR)/testd/app.mk,$(USER_APP_MAKEFILES))
endif
ifeq ($(filter 1,$(OS01_TESTD) $(OS01_SYSTEST)),)
USER_APP_MAKEFILES := $(filter-out $(USER_SOURCE_DIR)/gui_catalog_probe/app.mk,$(USER_APP_MAKEFILES))
endif
ifeq ($(filter 1,$(DOOM_TEST))$(filter doom-diag,$(USER_VARIANT)),)
USER_APP_MAKEFILES := $(filter-out $(USER_SOURCE_DIR)/doom_testctl/app.mk,$(USER_APP_MAKEFILES))
endif
ifneq ($(KERNEL_SELFTEST)-$(RUNTIME_TARGET_user),1-x86_64-unknown-none)
USER_APP_MAKEFILES := $(filter-out $(USER_SOURCE_DIR)/x86_fork_probe/app.mk,$(USER_APP_MAKEFILES))
endif
USER_FLAT_SOURCES := $(notdir $(wildcard $(USER_SOURCE_DIR)/*.c))
ifneq ($(FB_RESOLUTION_TEST),1)
USER_FLAT_SOURCES := $(filter-out test_resolution.c,$(USER_FLAT_SOURCES))
endif
ifneq ($(ITIMER_ACCEPTANCE),1)
USER_FLAT_SOURCES := $(filter-out itimer_probe.c,$(USER_FLAT_SOURCES))
endif
ifneq ($(OS01_TESTD),1)
USER_FLAT_SOURCES := $(filter-out test_curl_dns.c test_event_trace.c test_wm_control.c,$(USER_FLAT_SOURCES))
endif
ifneq ($(filter 1,$(OS01_SYSTEST) $(OS01_TESTD) $(OS01_USERSPACE_TEST)),1)
USER_FLAT_SOURCES := $(filter-out test_af_unix.c test_job_control_pty.c,$(USER_FLAT_SOURCES))
endif
# aarch64 network boot probe (roadmap P2 task 2): only the dedicated
# AARCH64_NET_BOOT_TEST=1 aarch64 product image carries it.  The ordinary
# product image and every x86 image exclude it, so a normal build never
# ships a probe that expects a NIC.
ifneq ($(AARCH64_NET_BOOT_TEST)-$(RUNTIME_TARGET_user),1-aarch64-none-elf)
USER_FLAT_SOURCES := $(filter-out aarch64_net_boot_probe.c,$(USER_FLAT_SOURCES))
endif
USER_FLAT_PROGRAMS := $(basename $(USER_FLAT_SOURCES))
USER_DIRECTORY_PROGRAMS := $(notdir $(patsubst %/,%,$(dir $(USER_APP_MAKEFILES))))
USER_EXTRA_DIRECTORY_PROGRAMS :=

# Reset each manifest's inputs and snapshot immediately: no cross-app leakage.
# APP_SOURCES are relative to APP_DIR; APP_SHARED_SOURCES are relative to user/.
# An app.mk may also list additional programs in APP_EXTRA_PROGRAMS (each with
# APP_<prog>_{SOURCES,SHARED_SOURCES,CFLAGS,LDFLAGS,LDLIBS,EXTRA_OBJS}) that
# live in the same directory and share private build artifacts (e.g., libterm.a).
define register_extra_user_app
ifeq ($$(strip $$(APP_$(1)_SOURCES)),)
$$(error $(2) must define non-empty APP_$(1)_SOURCES for extra program $(1))
endif
USER_EXTRA_DIRECTORY_PROGRAMS += $(1)
USER_APP_$(1)_DIR := $$(APP_DIR)
USER_APP_$(1)_SOURCES := $$(addprefix $$(APP_DIR)/,$$(APP_$(1)_SOURCES)) $$(APP_$(1)_SHARED_SOURCES)
USER_APP_$(1)_CFLAGS := $$(APP_$(1)_CFLAGS)
USER_APP_$(1)_LDFLAGS := $$(APP_$(1)_LDFLAGS)
USER_APP_$(1)_LDLIBS := $$(APP_$(1)_LDLIBS)
USER_APP_$(1)_EXTRA_OBJS := $$(APP_$(1)_EXTRA_OBJS)
endef

define load_user_app
APP_DIR := $(patsubst $(USER_SOURCE_DIR)/%,%,$(patsubst %/,%,$(dir $(1))))
APP_SOURCES :=
APP_SHARED_SOURCES :=
APP_CFLAGS :=
APP_LDFLAGS :=
APP_LDLIBS :=
APP_EXTRA_OBJS :=
APP_EXTRA_PROGRAMS :=
include $(1)
ifeq ($$(strip $$(APP_SOURCES)),)
$$(error $(1) must define non-empty APP_SOURCES)
endif
USER_APP_$(notdir $(patsubst %/,%,$(dir $(1))))_DIR := $$(APP_DIR)
USER_APP_$(notdir $(patsubst %/,%,$(dir $(1))))_SOURCES := $$(addprefix $$(APP_DIR)/,$$(APP_SOURCES)) $$(APP_SHARED_SOURCES)
USER_APP_$(notdir $(patsubst %/,%,$(dir $(1))))_CFLAGS := $$(APP_CFLAGS)
USER_APP_$(notdir $(patsubst %/,%,$(dir $(1))))_LDFLAGS := $$(APP_LDFLAGS)
USER_APP_$(notdir $(patsubst %/,%,$(dir $(1))))_LDLIBS := $$(APP_LDLIBS)
USER_APP_$(notdir $(patsubst %/,%,$(dir $(1))))_EXTRA_OBJS := $$(APP_EXTRA_OBJS)
$$(foreach extra,$$(APP_EXTRA_PROGRAMS),$$(eval $$(call register_extra_user_app,$$(extra),$(1))))
endef
$(foreach app,$(USER_APP_MAKEFILES),$(eval $(call load_user_app,$(app))))

USER_DIRECTORY_PROGRAMS := $(sort $(USER_DIRECTORY_PROGRAMS) $(USER_EXTRA_DIRECTORY_PROGRAMS))
USER_DUPLICATES := $(filter $(USER_FLAT_PROGRAMS),$(USER_DIRECTORY_PROGRAMS))
ifneq ($(strip $(USER_DUPLICATES)),)
$(error duplicate user program names: $(USER_DUPLICATES))
endif
USER_PROGRAMS := $(sort $(USER_FLAT_PROGRAMS) $(USER_DIRECTORY_PROGRAMS))
# Arch-scoped exclusion (2026-11-18): aarch64 userland has no libgfx /
# libgfx / libui / mbedTLS sysroot libraries yet, so directory apps whose
# app.mk links them cannot build on this arch.  The profile names the
# list (aarch64-clang.mk: USER_EXCLUDED_PROGRAMS); x86 leaves it empty.
ifneq ($(strip $(USER_EXCLUDED_PROGRAMS)),)
USER_PROGRAMS := $(filter-out $(USER_EXCLUDED_PROGRAMS),$(USER_PROGRAMS))
endif
ifneq ($(filter busybox,$(USER_PROGRAMS)),)
$(error user program name busybox is reserved for the external busybox package)
endif
