#!/usr/bin/env bash
# tools/tests/test_gui6f_golden.sh — GUI-6F Files & Packages Golden PPM Regression Test
#
# Usage:
#   tools/tests/test_gui6f_golden.sh          # verify against golden manifest
#   tools/tests/test_gui6f_golden.sh --update # regenerate golden manifest

set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
GOLDEN_DIR="${ROOT}/tests/golden/gui6f"
MANIFEST="${GOLDEN_DIR}/manifest.sha256"
TMP_DIR="$(mktemp -d "${TMPDIR:-/tmp}/gui6f-golden.XXXXXX")"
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
BIN="${TMP_DIR}/gui6f_golden_runner"

GFX_FLAGS=(
    -O2 -Wall -Wextra -Wno-unused-parameter -Wno-macro-redefined -DOS01_HOST_TEST
    -I"${ROOT}/libgfx" -I"${ROOT}/kernel/include" -I"${ROOT}/shared/include"
    "-Derrno=(*__errno_location())"
    -include "${ROOT}/hosttests/include/gfx_client_errno.h"
    "-DOS01_HOST_FONT_DIR=\"${ROOT}/assets/fonts\""
)

APP_FLAGS=(
    -O2 -Wall -Wextra -Wno-unused-parameter -D_GNU_SOURCE -DOS01_HOST_TEST
    -I"${ROOT}/user/files"
    -I"${ROOT}/user/packages"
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

# 2. Compile libgui M3 widgets
for src in gui_m3_buttons.c gui_m3_nav.c gui_m3_inputs.c gui_m3_overlays.c; do
    "$HOST_CC" "${APP_FLAGS[@]}" -c "${ROOT}/libgui/src/${src}" -o "${TMP_DIR}/${src%.c}.o"
done

# 3. Compile /bin/files modules
for src in files_fs.c files_model.c files_layout.c files_render.c; do
    "$HOST_CC" "${APP_FLAGS[@]}" -c "${ROOT}/user/files/${src}" -o "${TMP_DIR}/${src%.c}.o"
done

# 4. Compile /bin/packages modules
for src in pkg_parse.c pkg_proc.c pkg_model.c pkg_layout.c pkg_render.c; do
    "$HOST_CC" "${APP_FLAGS[@]}" -c "${ROOT}/user/packages/${src}" -o "${TMP_DIR}/${src%.c}.o"
done

# 5. Compile golden runner
"$HOST_CC" "${APP_FLAGS[@]}" -c "${ROOT}/tools/tests/gui6f_golden_runner.c" -o "${TMP_DIR}/runner.o"

"$HOST_CC" "${TMP_DIR}"/*.o "$FT_LIB" -lm -o "$BIN"

SCENES=(
    "files_wide_light:files_wide_light:1411210"
    "files_wide_dark:files_wide_dark:1411210"
    "files_mobile_light:files_mobile_light:729610"
    "packages_wide_light:packages_wide_light:1411210"
    "packages_wide_dark_log:packages_wide_dark_log:1411210"
    "packages_mobile_dialog:packages_mobile_dialog:729610"
)

GEN_MANIFEST="${TMP_DIR}/manifest.sha256"
: > "$GEN_MANIFEST"

for entry in "${SCENES[@]}"; do
    IFS=: read -r name scene min_bytes <<< "$entry"
    out_ppm="${TMP_DIR}/${name}.ppm"
    "$BIN" --scene "$scene" --dump-ppm "$out_ppm"
    if [ -n "${GOLDEN_PPM_DIR:-}" ]; then
        mkdir -p "${GOLDEN_PPM_DIR}/gui6f"
        cp "$out_ppm" "${GOLDEN_PPM_DIR}/gui6f/${name}.ppm"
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
if [ "$unique_count" -ne 6 ]; then
    echo "FAIL: expected 6 distinct golden scene digests, got ${unique_count}" >&2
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
    echo "FAIL: GUI-6F golden mismatch!" >&2
    exit 1
fi

echo "PASS: GUI-6F golden verification (6 scenes match ${MANIFEST})"
