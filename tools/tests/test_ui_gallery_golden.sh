#!/usr/bin/env bash
# tools/tests/test_ui_gallery_golden.sh — GUI-7C MD3 Widget Gallery Golden PPM Regression Test
#
# Usage:
#   tools/tests/test_ui_gallery_golden.sh          # verify against golden manifest
#   tools/tests/test_ui_gallery_golden.sh --update # regenerate golden manifest

set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
GOLDEN_DIR="${ROOT}/tests/golden/gui7c"
MANIFEST="${GOLDEN_DIR}/manifest.sha256"
TMP_DIR="$(mktemp -d "${TMPDIR:-/tmp}/gui7c-golden.XXXXXX")"
trap 'rm -rf "$TMP_DIR"' EXIT

UPDATE=0
if [ "$#" -gt 1 ]; then
    echo "Usage: $0 [--update]" >&2
    exit 2
elif [ "$#" -eq 1 ]; then
    if [ "$1" = "--update" ]; then
        UPDATE=1
    else
        echo "Usage: $0 [--update]" >&2
        exit 2
    fi
fi

HOST_CC="${HOST_CC:-clang}"
BIN="${TMP_DIR}/ui_gallery_golden_runner"

GFX_FLAGS=(
    -O2 -Wall -Wextra -Wno-unused-parameter -Wno-macro-redefined -DOS01_HOST_TEST
    -I"${ROOT}/libgfx"
    -I"${ROOT}/shared/include"
    -I"${ROOT}/kernel/include"
    "-Derrno=(*__errno_location())"
    -include "${ROOT}/hosttests/include/gfx_client_errno.h"
    "-DOS01_HOST_FONT_DIR=\"${ROOT}/assets/fonts\""
)

UI_FLAGS=(
    -O2 -std=c11 -Wall -Wextra -Werror -DOS01_HOST_TEST
    -I"${ROOT}/libui/include"
    -I"${ROOT}/libui/internal"
    -I"${ROOT}/libgfx"
    -I"${ROOT}/libwm/include"
    -I"${ROOT}/user/ui_gallery"
)

PROFILE="${PROFILE:-x86_64-clang}"
FT_STAGE="${ROOT}/build/${PROFILE}/pkg/packages/freetype/freetype-host"
FT_INC="${FT_STAGE}/usr/include/freetype2"
FT_LIB="${FT_STAGE}/usr/lib/libfreetype.a"
if [ ! -f "$FT_LIB" ]; then
    make --no-print-directory -C "$ROOT" PROFILE="$PROFILE" pkg-freetype
fi

# 1. Compile libgfx production objects (zero libgui!)
for src in gfx_tokens.c gfx_simd.c gfx_m3_primitives.c gfx_m3_shadow.c gfx_icon.c gfx_font.c gfx_cjk_font.c; do
    "$HOST_CC" "${GFX_FLAGS[@]}" -c "${ROOT}/libgfx/${src}" -o "${TMP_DIR}/${src%.c}.o"
done
"$HOST_CC" "${GFX_FLAGS[@]}" -I"${FT_INC}" -c "${ROOT}/libgfx/gfx_ttf_ft.c" -o "${TMP_DIR}/gfx_ttf_ft.o"

# 2. Compile libui core + widgets production objects (excluding ui_wm_bridge.c)
for src in ui_theme.c ui_arena.c ui_state.c ui_layout.c ui_render.c ui_core.c \
           ui_widgets_basic.c ui_widgets_nav.c ui_widgets_input.c ui_widgets_overlay.c; do
    "$HOST_CC" "${UI_FLAGS[@]}" -c "${ROOT}/libui/src/${src}" -o "${TMP_DIR}/${src%.c}.o"
done

# 3. Compile real /bin/ui_gallery model + declarative UI + golden runner
"$HOST_CC" "${UI_FLAGS[@]}" -c "${ROOT}/user/ui_gallery/gallery_model.c" -o "${TMP_DIR}/gallery_model.o"
"$HOST_CC" "${UI_FLAGS[@]}" -c "${ROOT}/user/ui_gallery/gallery_ui.c" -o "${TMP_DIR}/gallery_ui.o"
"$HOST_CC" "${UI_FLAGS[@]}" -c "${ROOT}/tools/tests/ui_gallery_golden_runner.c" -o "${TMP_DIR}/runner.o"

"$HOST_CC" "${TMP_DIR}"/*.o "$FT_LIB" -lm -o "$BIN"

SCENES=(
    "desktop_controls_sage_light:desktop_controls_sage_light:2764810"
    "compact_vlist_slate_dark_150:compact_vlist_slate_dark_150:2764810"
    "desktop_input_dialog_orchid_light:desktop_input_dialog_orchid_light:2764810"
    "mobile_popover_clay_light:mobile_popover_clay_light:987490"
)

GEN_MANIFEST="${TMP_DIR}/manifest.sha256"
: > "$GEN_MANIFEST"

for entry in "${SCENES[@]}"; do
    IFS=: read -r name scene min_bytes <<< "$entry"
    out_ppm="${TMP_DIR}/${name}.ppm"
    "$BIN" --scene "$scene" --dump-ppm "$out_ppm"
    if [ -n "${GOLDEN_PPM_DIR:-}" ]; then
        mkdir -p "${GOLDEN_PPM_DIR}/gui7c"
        cp "$out_ppm" "${GOLDEN_PPM_DIR}/gui7c/${name}.ppm"
    fi
    size="$(wc -c < "$out_ppm")"
    if [ "$size" -lt "$min_bytes" ]; then
        echo "FAIL: ${name}.ppm too small (${size} < ${min_bytes} bytes)" >&2
        exit 1
    fi
    digest="$(sha256sum "$out_ppm" | awk '{print $1}')"
    printf '%s  %s.ppm\n' "$digest" "$name" >> "$GEN_MANIFEST"
done

unique_count="$(awk '{print $1}' "$GEN_MANIFEST" | sort -u | wc -l)"
if [ "$unique_count" -ne 4 ]; then
    echo "FAIL: expected 4 distinct golden scene digests, got ${unique_count}" >&2
    cat "$GEN_MANIFEST" >&2
    exit 1
fi

if [ "$UPDATE" -eq 1 ]; then
    mkdir -p "$GOLDEN_DIR"
    cp "$GEN_MANIFEST" "$MANIFEST"
    echo "Updated ${MANIFEST}:"
    cat "$MANIFEST"
    exit 0
fi

if [ ! -f "$MANIFEST" ]; then
    echo "FAIL: golden manifest missing: ${MANIFEST} (run with --update first)" >&2
    exit 1
fi

if ! diff -u "$MANIFEST" "$GEN_MANIFEST"; then
    echo "FAIL: GUI-7C ui_gallery golden PPM mismatch!" >&2
    exit 1
fi

echo "PASS: GUI-7C ui_gallery golden PPM regression (4/4 scenes matched + idle 0-dirty verified)"
