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
HOST_TEST_RULEFILES := $(sort $(foreach id,$(HOST_TEST_SELECTED_IDS),$(HOST_TEST_RULEFILES_$(id))))

ifneq ($(HOST_TEST_MODE),full)
HOST_SELECTION_CHECK_OUTPUT := $(shell $(HOST_PYTHON3) "$(OS01_ROOT)/tools/tests/test_select.py" --root "$(OS01_ROOT)" --validate --scope "$(SCOPE)" --binaries "$(HOST_TEST_BINARIES)" 2>&1)
HOST_SELECTION_CHECK_RC := $(.SHELLSTATUS)
ifneq ($(HOST_SELECTION_CHECK_RC),0)
$(error $(HOST_SELECTION_CHECK_OUTPUT))
endif
endif
