# ── Test selection (generated metadata -> Make variables) ────────
# Requires mk/generated/test-scope.mk to be included first.  Selection is
# resolved before any component/test rule is loaded so irrelevant stages and
# optional dependencies never enter the dependency graph.

HOST_TEST_MODE := full
HOST_TEST_SELECTED_IDS :=

ifneq ($(strip $(HOST_TEST_BINARIES)),)
HOST_TEST_MODE := binaries
HOST_TEST_SELECTED_IDS := $(sort $(foreach b,$(HOST_TEST_BINARIES),$(HOST_TEST_ENTRY_OF_BIN_$(b))))
else ifneq ($(strip $(SCOPE)),)
HOST_TEST_MODE := scope
HOST_TEST_SELECTED_IDS := $(sort $(foreach id,$(HOST_TEST_ENTRIES),$(if $(filter $(HOST_TEST_SCOPE_$(id)),$(SCOPE)),$(id))))
else
HOST_TEST_SELECTED_IDS := $(sort $(HOST_TEST_ENTRIES))
endif

HOST_TEST_SELECTED_BINS := $(sort $(foreach id,$(HOST_TEST_SELECTED_IDS),$(filter $(HOST_TEST_RUNNABLE_BINS),$(HOST_TEST_BINARIES_$(id)))))
HOST_TEST_REQUIRED_TOKENS := $(sort $(foreach id,$(HOST_TEST_SELECTED_IDS),$(HOST_TEST_REQUIRES_$(id))))
HOST_TEST_REQUIRED_PATHS := $(sort $(foreach t,$(HOST_TEST_REQUIRED_TOKENS),\
  $(if $(filter path:%,$(t)),$(patsubst path:%,%,$(t)),\
  $(if $(filter thirdpart:%,$(t)),thirdpart/$(patsubst thirdpart:%,%,$(t)),))))
HOST_TEST_REQUIRED_PREREQS := $(addprefix $(OS01_ROOT)/,$(HOST_TEST_REQUIRED_PATHS))
HOST_TEST_NEEDS_SYSROOT := $(if $(filter sysroot,$(HOST_TEST_REQUIRED_TOKENS)),1,)
# Rulefiles to load.  The order matters: hand-written rules expand their
# prerequisite lines immediately, so a rulefile referencing another file's
# variables (gui.mk uses wm.mk's WM_HOST_OBJS) must be read after it.  Sort
# would put gui.mk before wm.mk and break subset runs, so the known files are
# kept in the same relative order as the full-mode include block in
# hosttests/Makefile; rulefiles beyond that list (new files) go last, sorted.
HOST_TEST_RULEFILE_ORDER := libc.mk memory.mk sched.mk fs.mk intr.mk drivers.mk \
  net.mk display.mk terminal.mk monitor.mk wm.mk gui.mk doom.mk ospkg.mk fand.mk
HOST_TEST_RULEFILES := $(sort $(foreach id,$(HOST_TEST_SELECTED_IDS),$(HOST_TEST_RULEFILES_$(id))))
HOST_TEST_RULEFILES := \
  $(foreach f,$(HOST_TEST_RULEFILE_ORDER),$(filter $(f),$(HOST_TEST_RULEFILES))) \
  $(sort $(filter-out $(HOST_TEST_RULEFILE_ORDER),$(HOST_TEST_RULEFILES)))

ifneq ($(HOST_TEST_MODE),full)
HOST_SELECTION_CHECK_OUTPUT := $(shell $(HOST_PYTHON3) "$(OS01_ROOT)/tools/tests/test_select.py" --root "$(OS01_ROOT)" --validate --scope "$(SCOPE)" --binaries "$(HOST_TEST_BINARIES)" 2>&1)
HOST_SELECTION_CHECK_RC := $(.SHELLSTATUS)
ifneq ($(HOST_SELECTION_CHECK_RC),0)
$(error $(HOST_SELECTION_CHECK_OUTPUT))
endif
endif
