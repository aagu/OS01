# ── uACPI 7.0.0 kernel integration (AML-1/2/3) ──────────────────
# Included by kernel/Makefile. Pins thirdpart/uacpi via thirdpart/uacpi.manifest
# and exposes:
#   OS01_HAS_AML          (default 1; set 0 to strip uACPI and fall back to stubs)
#   OS01_UACPI_BAREBONES  (default 0 on both x86_64 and aarch64 as of AML-3)

OS01_ROOT ?= $(abspath $(dir $(lastword $(MAKEFILE_LIST)))/../..)
include $(OS01_ROOT)/thirdpart/uacpi.manifest

OS01_HAS_AML ?= 1
# AML-3: full uACPI 7.0.0 on both x86_64 and aarch64 (with UACPI_REDUCED_HARDWARE on aarch64).
OS01_UACPI_BAREBONES ?= 0

UACPI_SRC_DIR := $(OS01_ROOT)/$(UACPI_SOURCE)/source
UACPI_INC_DIR := $(OS01_ROOT)/$(UACPI_SOURCE)/include
UACPI_CFG_DIR := $(OS01_ROOT)/config/uacpi

# Explicit list of upstream source/*.c only (excludes tests/ and build files).
UACPI_C_FILES := \
	default_handlers.c \
	event.c \
	interpreter.c \
	io.c \
	mutex.c \
	namespace.c \
	notify.c \
	opcodes.c \
	opregion.c \
	osi.c \
	registers.c \
	resources.c \
	sleep.c \
	stdlib.c \
	tables.c \
	types.c \
	uacpi.c \
	utilities.c

UACPI_SOURCES := $(addprefix $(UACPI_SRC_DIR)/,$(UACPI_C_FILES))
UACPI_OBJECTS := $(patsubst $(UACPI_SRC_DIR)/%.c,$(BUILD_DIR)/uacpi/%.o,$(UACPI_SOURCES))
UACPI_STAMP   := $(BUILD_DIR)/uacpi/.manifest.stamp

ALL_CFLAGS += -DOS01_HAS_AML=$(OS01_HAS_AML)

ifneq ($(OS01_HAS_AML),0)
ALL_CFLAGS += -I$(UACPI_INC_DIR) -I$(UACPI_CFG_DIR) -DUACPI_OVERRIDE_CONFIG
ifneq ($(OS01_UACPI_BAREBONES),0)
ALL_CFLAGS += -DUACPI_BAREBONES_MODE
else ifneq ($(filter aarch64%,$(ARCH)$(TARGET_TRIPLE)),)
ALL_CFLAGS += -DUACPI_REDUCED_HARDWARE
endif

KERNEL_OBJECTS += $(UACPI_OBJECTS)
endif

# Verify submodule presence, exact pinned HEAD, and pristine worktree before compiling.
$(UACPI_STAMP): $(OS01_ROOT)/thirdpart/uacpi.manifest
	@mkdir -p $(dir $@)
	@$(SHELL) -ec '\
	  test -f "$(UACPI_SRC_DIR)/uacpi.c" || { \
	    echo "ERROR: thirdpart/uacpi submodule not initialized (run git submodule update --init thirdpart/uacpi)" >&2; \
	    exit 1; \
	  }; \
	  head_sha=$$(git -C "$(OS01_ROOT)/$(UACPI_SOURCE)" rev-parse HEAD 2>/dev/null || true); \
	  if [ "$$head_sha" != "$(UACPI_REVISION)" ]; then \
	    echo "ERROR: thirdpart/uacpi HEAD ($$head_sha) != pinned UACPI_REVISION ($(UACPI_REVISION))" >&2; \
	    exit 1; \
	  fi; \
	  dirty=$$(git -C "$(OS01_ROOT)/$(UACPI_SOURCE)" status --porcelain 2>/dev/null || true); \
	  if [ -n "$$dirty" ]; then \
	    echo "ERROR: thirdpart/uacpi worktree is dirty" >&2; \
	    exit 1; \
	  fi; \
	  touch "$@"'

# Third-party uACPI translation units: keep OS01 kernel warnings strict, relax
# only third-party frame-size limit if needed on individual upstream files.
UACPI_CFLAGS := -Wno-unused-parameter

$(BUILD_DIR)/uacpi/%.o: $(UACPI_SRC_DIR)/%.c $(UACPI_STAMP) $(FLAGS_STAMP)
	@mkdir -p $(dir $@)
	$(EFFECTIVE_CC) $(ALL_CFLAGS) $(ALL_C_ONLY_FLAGS) $(UACPI_CFLAGS) -MD -MP -c $< -o $@
