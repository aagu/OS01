# Native host workstation viewer for OS01 wm_proto v2 over TCP/SSH
#
# Usage:
#   make -C tools/wm-viewer                     # auto-detects SDL2 via pkg-config
#   make -C tools/wm-viewer WM_VIEWER_HEADLESS=1 # headless-only build (no SDL2 required)

OS01_ROOT ?= $(abspath ../..)
CC        ?= cc
PKG_CONFIG ?= pkg-config

BUILD_DIR ?= $(OS01_ROOT)/build/tools/wm-viewer
TARGET    ?= $(BUILD_DIR)/wm-viewer
OBJ_DIR   := $(if $(filter 1,$(WM_VIEWER_HEADLESS)),$(BUILD_DIR)/headless,$(BUILD_DIR))
PROFILE   ?= x86_64-clang
WM_VIEWER_LZ4_STAGE ?= $(OS01_ROOT)/build/$(PROFILE)/pkg/packages/lz4/lz4-host
WM_VIEWER_FT_STAGE  ?= $(OS01_ROOT)/build/$(PROFILE)/pkg/packages/freetype/freetype-host
WM_VIEWER_FT_INC    := $(WM_VIEWER_FT_STAGE)/usr/include/freetype2
WM_VIEWER_FT_LIB    := $(WM_VIEWER_FT_STAGE)/usr/lib/libfreetype.a

CFLAGS_BASE := -std=c11 -O2 -Wall -Wextra -Wno-unused-parameter -D_GNU_SOURCE \
               -I$(OS01_ROOT)/libwm/include -I$(OS01_ROOT)/libgfx -I$(CURDIR) \
               -I$(WM_VIEWER_LZ4_STAGE)/usr/include \
               -DOS01_HOST_FONT_DIR=\"$(OS01_ROOT)/assets/fonts\"

ifeq ($(WM_VIEWER_HEADLESS),1)
    HAS_SDL2 := 0
else
    HAS_SDL2 := $(shell $(PKG_CONFIG) --exists sdl2 2>/dev/null && echo 1 || echo 0)
endif

ifeq ($(HAS_SDL2),1)
    SDL_CFLAGS := $(shell $(PKG_CONFIG) --cflags sdl2)
    SDL_LIBS   := $(shell $(PKG_CONFIG) --libs sdl2)
    MODE_FLAGS := $(SDL_CFLAGS)
    MODE_LIBS  := $(SDL_LIBS)
else
    MODE_FLAGS := -DWM_VIEWER_HEADLESS_ONLY
    MODE_LIBS  :=
endif

WM_PROTO_GEN_HDRS := \
    $(OS01_ROOT)/libwm/include/wm/wm_proto.h \
    $(OS01_ROOT)/libwm/include/wm/wm_proto_wire_gen.h \
    $(OS01_ROOT)/libwm/include/wm/wm_proto_server_gen.h

OBJS := \
    $(OBJ_DIR)/wm_proto.o \
    $(OBJ_DIR)/wm_proto_common_gen.o \
    $(OBJ_DIR)/wm_proto_server_gen.o \
    $(OBJ_DIR)/wm_lz4.o \
    $(OBJ_DIR)/gfx_tokens.o \
    $(OBJ_DIR)/gfx_simd.o \
    $(OBJ_DIR)/gfx_m3_primitives.o \
    $(OBJ_DIR)/gfx_icon.o \
    $(OBJ_DIR)/gfx_font.o \
    $(OBJ_DIR)/gfx_ttf_ft.o \
    $(OBJ_DIR)/gfx_cjk_font.o \
    $(OBJ_DIR)/wm_viewer_core.o \
    $(OBJ_DIR)/wm_viewer_chrome.o \
    $(OBJ_DIR)/wm_viewer_sdl.o \
    $(OBJ_DIR)/wm_viewer_main.o

.PHONY: all clean headless

all: $(TARGET)

headless:
	@$(MAKE) WM_VIEWER_HEADLESS=1 TARGET=$(BUILD_DIR)/wm-viewer-headless all

$(OBJ_DIR):
	@mkdir -p $(OBJ_DIR)

$(OBJ_DIR)/wm_proto.o: $(OS01_ROOT)/libwm/src/wm_proto.c $(WM_PROTO_GEN_HDRS) | $(OBJ_DIR)
	$(CC) $(CFLAGS_BASE) -c $< -o $@

$(OBJ_DIR)/wm_proto_common_gen.o: $(OS01_ROOT)/libwm/src/wm_proto_common_gen.c $(WM_PROTO_GEN_HDRS) | $(OBJ_DIR)
	$(CC) $(CFLAGS_BASE) -c $< -o $@

$(OBJ_DIR)/wm_proto_server_gen.o: $(OS01_ROOT)/libwm/server/wm_proto_server_gen.c $(WM_PROTO_GEN_HDRS) | $(OBJ_DIR)
	$(CC) $(CFLAGS_BASE) -c $< -o $@

$(OBJ_DIR)/wm_lz4.o: $(OS01_ROOT)/libwm/src/wm_lz4.c $(WM_VIEWER_LZ4_STAGE)/usr/include/lz4/lz4.c | $(OBJ_DIR)
	@test -f "$(WM_VIEWER_LZ4_STAGE)/usr/include/lz4/lz4.c" || { \
	  echo "ERROR: missing materialized host lz4 source $(WM_VIEWER_LZ4_STAGE)/usr/include/lz4/lz4.c" >&2; \
	  exit 1; }
	$(CC) $(CFLAGS_BASE) -fvisibility=hidden -Wno-unused-function -c $< -o $@

$(OBJ_DIR)/wm_viewer_core.o: wm_viewer_core.c wm_viewer_core.h $(WM_PROTO_GEN_HDRS) | $(OBJ_DIR)
	$(CC) $(CFLAGS_BASE) -c $< -o $@

$(OBJ_DIR)/wm_viewer_chrome.o: wm_viewer_chrome.c wm_viewer_chrome.h $(WM_PROTO_GEN_HDRS) | $(OBJ_DIR)
	$(CC) $(CFLAGS_BASE) -c $< -o $@

$(WM_VIEWER_FT_LIB):
	@$(MAKE) --no-print-directory -C "$(OS01_ROOT)" PROFILE="$(PROFILE)" pkg-freetype

$(OBJ_DIR)/gfx_ttf_ft.o: $(OS01_ROOT)/libgfx/gfx_ttf_ft.c $(OS01_ROOT)/libgfx/gfx_ttf_backend.h $(OS01_ROOT)/libgfx/gfx_font.h $(WM_VIEWER_FT_LIB) | $(OBJ_DIR)
	$(CC) $(CFLAGS_BASE) -I$(WM_VIEWER_FT_INC) -c $< -o $@

$(OBJ_DIR)/gfx_%.o: $(OS01_ROOT)/libgfx/gfx_%.c | $(OBJ_DIR)
	$(CC) $(CFLAGS_BASE) -c $< -o $@

$(OBJ_DIR)/wm_viewer_sdl.o: wm_viewer_sdl.c wm_viewer_core.h wm_viewer_chrome.h wm_viewer_keymap.h | $(OBJ_DIR)
	$(CC) $(CFLAGS_BASE) $(MODE_FLAGS) -c $< -o $@

$(OBJ_DIR)/wm_viewer_main.o: wm_viewer_main.c wm_viewer_core.h | $(OBJ_DIR)
	$(CC) $(CFLAGS_BASE) $(MODE_FLAGS) -c $< -o $@

$(TARGET): $(OBJS) $(WM_VIEWER_FT_LIB)
	$(CC) -o $@ $(OBJS) $(WM_VIEWER_FT_LIB) $(MODE_LIBS) -lm

clean:
	rm -rf $(BUILD_DIR)
