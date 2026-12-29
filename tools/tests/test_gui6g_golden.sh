#!/usr/bin/env bash
# tools/tests/test_gui6g_golden.sh — GUI-6G /bin/settings Material 3 Golden PPM Regression Test
#
# Usage:
#   tools/tests/test_gui6g_golden.sh          # verify against golden manifest
#   tools/tests/test_gui6g_golden.sh --update # regenerate golden manifest

set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
GOLDEN_DIR="${ROOT}/tests/golden/gui6g"
MANIFEST="${GOLDEN_DIR}/manifest.sha256"
TMP_DIR="$(mktemp -d "${TMPDIR:-/tmp}/gui6g-golden.XXXXXX")"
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
BIN="${TMP_DIR}/gui6g_golden_runner"

GFX_FLAGS=(
    -O2 -Wall -Wextra -Wno-unused-parameter -Wno-macro-redefined -DOS01_HOST_TEST
    -I"${ROOT}/libgfx"
    -I"${ROOT}/shared/include"
    -I"${ROOT}/kernel/include"
    "-Derrno=(*__errno_location())"
    -include "${ROOT}/hosttests/include/gfx_client_errno.h"
    "-DOS01_HOST_FONT_DIR=\"${ROOT}/assets/fonts\""
)

APP_FLAGS=(
    -O2 -Wall -Wextra -Wno-unused-parameter -D_GNU_SOURCE -DOS01_HOST_TEST
    -I"${ROOT}/user/settings"
    -I"${ROOT}/user/common"
    -I"${ROOT}/libgui/include"
    -I"${ROOT}/libwm/include"
    -I"${ROOT}/libgfx"
)

PROFILE="${PROFILE:-x86_64-clang}"
FT_STAGE="${ROOT}/build/${PROFILE}/pkg/packages/freetype/freetype-host"
FT_INC="${FT_STAGE}/usr/include/freetype2"
FT_LIB="${FT_STAGE}/usr/lib/libfreetype.a"
if [ ! -f "$FT_LIB" ]; then
    make --no-print-directory -C "$ROOT" PROFILE="$PROFILE" pkg-freetype
fi

# 1. Compile libgfx production objects
for src in gfx_tokens.c gfx_simd.c gfx_m3_primitives.c gfx_m3_shadow.c gfx_m3_bridge.c gfx_icon.c gfx_font.c gfx_cjk_font.c; do
    "$HOST_CC" "${GFX_FLAGS[@]}" -c "${ROOT}/libgfx/${src}" -o "${TMP_DIR}/${src%.c}.o"
done
"$HOST_CC" "${GFX_FLAGS[@]}" -I"${FT_INC}" -c "${ROOT}/libgfx/gfx_ttf_ft.c" -o "${TMP_DIR}/gfx_ttf_ft.o"

# 2. Compile libgui M3 widgets (4 units)
for src in gui_m3_buttons.c gui_m3_nav.c gui_m3_inputs.c gui_m3_overlays.c; do
    "$HOST_CC" "${APP_FLAGS[@]}" -c "${ROOT}/libgui/src/${src}" -o "${TMP_DIR}/${src%.c}.o"
done

# 3. Compile shared common + settings modules + golden runner
for src in desktop_config.c sys_service.c; do
    "$HOST_CC" "${APP_FLAGS[@]}" -c "${ROOT}/user/common/${src}" -o "${TMP_DIR}/${src%.c}.o"
done
for src in settings_cli.c settings_model.c settings_layout.c; do
    "$HOST_CC" "${APP_FLAGS[@]}" -c "${ROOT}/user/settings/${src}" -o "${TMP_DIR}/${src%.c}.o"
done
"$HOST_CC" "${APP_FLAGS[@]}" -I"${ROOT}/kernel/include" -I"${ROOT}/shared/include" -c "${ROOT}/user/settings/settings_render.c" -o "${TMP_DIR}/settings_render.o"
"$HOST_CC" "${APP_FLAGS[@]}" -I"${ROOT}/kernel/include" -I"${ROOT}/shared/include" -c "${ROOT}/tools/tests/gui6g_golden_runner.c" -o "${TMP_DIR}/runner.o"

"$HOST_CC" "${TMP_DIR}"/*.o "$FT_LIB" -lm -o "$BIN"

SCENES=(
    "wide_appearance_light:wide_appearance_light:1843210"
    "compact_display_dark_125:compact_display_dark_125:998410"
    "wide_services_light:wide_services_light:1843210"
    "mobile_system_dark_confirm:mobile_system_dark_confirm:819010"
)

GEN_MANIFEST="${TMP_DIR}/manifest.sha256"
: > "$GEN_MANIFEST"

for entry in "${SCENES[@]}"; do
    IFS=: read -r name scene min_bytes <<< "$entry"
    out_ppm="${TMP_DIR}/${name}.ppm"
    "$BIN" --scene "$scene" --dump-ppm "$out_ppm"
    if [ -n "${GOLDEN_PPM_DIR:-}" ]; then
        mkdir -p "${GOLDEN_PPM_DIR}/gui6g"
        cp "$out_ppm" "${GOLDEN_PPM_DIR}/gui6g/${name}.ppm"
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
    echo "FAIL: GUI-6G /bin/settings M3 golden mismatch!" >&2
    exit 1
fi

echo "PASS: GUI-6G /bin/settings M3 golden verification (4 scenes match ${MANIFEST})"
