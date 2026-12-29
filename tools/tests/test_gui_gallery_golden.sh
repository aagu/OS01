#!/usr/bin/env bash
# tools/tests/test_gui_gallery_golden.sh — GUI-6A Material 3 Gallery Golden Test
#
# Builds user/gui_gallery/main.c with the host compiler against real libgfx and
# libgui M3 sources, renders 4 canonical Material 3 gallery scenes to binary PPM,
# and verifies SHA-256 golden digests against tests/golden/gui6a/manifest.sha256.
#
# Usage:
#   tools/tests/test_gui_gallery_golden.sh          # verify against golden manifest
#   tools/tests/test_gui_gallery_golden.sh --update # regenerate golden manifest

set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
GOLDEN_DIR="${ROOT}/tests/golden/gui6a"
MANIFEST="${GOLDEN_DIR}/manifest.sha256"
TMP_DIR="$(mktemp -d "${TMPDIR:-/tmp}/gui6a-golden.XXXXXX")"
trap 'rm -rf "$TMP_DIR"' EXIT

UPDATE=0
if [ "${1:-}" = "--update" ]; then
    UPDATE=1
fi

HOST_CC="${HOST_CC:-clang}"
PROFILE="${PROFILE:-x86_64-clang}"
FT_STAGE="${ROOT}/build/${PROFILE}/pkg/packages/freetype/freetype-host"
FT_INC="${FT_STAGE}/usr/include/freetype2"
FT_LIB="${FT_STAGE}/usr/lib/libfreetype.a"
if [ ! -f "$FT_LIB" ]; then
    make --no-print-directory -C "$ROOT" PROFILE="$PROFILE" pkg-freetype
fi
BIN="${TMP_DIR}/gui_gallery_host"

"$HOST_CC" -O2 -Wall -Wextra -Werror -DOS01_HOST_GALLERY "-DOS01_HOST_FONT_DIR=\"${ROOT}/assets/fonts\"" \
    -I"${ROOT}/libgui/include" -I"${ROOT}/libgfx" -I"${FT_INC}" \
    "${ROOT}/user/gui_gallery/main.c" \
    "${ROOT}/libgui/src/gui_m3_buttons.c" \
    "${ROOT}/libgui/src/gui_m3_nav.c" \
    "${ROOT}/libgui/src/gui_m3_inputs.c" \
    "${ROOT}/libgui/src/gui_m3_overlays.c" \
    "${ROOT}/libgfx/gfx_tokens.c" \
    "${ROOT}/libgfx/gfx_simd.c" \
    "${ROOT}/libgfx/gfx_m3_primitives.c" \
    "${ROOT}/libgfx/gfx_m3_shadow.c" \
    "${ROOT}/libgfx/gfx_icon.c" \
    "${ROOT}/libgfx/gfx_font.c" \
    "${ROOT}/libgfx/gfx_ttf_ft.c" \
    "${ROOT}/libgfx/gfx_cjk_font.c" \
    "$FT_LIB" -lm -o "$BIN"

SCENES=(
    "sage_light_100:--seed sage --light --scale 100"
    "sage_dark_150:--seed sage --dark --scale 150"
    "slate_light_200:--seed slate --light --scale 200"
    "orchid_dark_150_hc:--seed orchid --dark --scale 150 --high-contrast"
)

GEN_MANIFEST="${TMP_DIR}/manifest.sha256"
: > "$GEN_MANIFEST"

for entry in "${SCENES[@]}"; do
    name="${entry%%:*}"
    flags="${entry#*:}"
    out_ppm="${TMP_DIR}/${name}.ppm"
    # shellcheck disable=SC2086
    "$BIN" $flags --width 1280 --height 800 --dump-ppm "$out_ppm"
    if [ -n "${GOLDEN_PPM_DIR:-}" ]; then
        mkdir -p "${GOLDEN_PPM_DIR}/gui6a"
        cp "$out_ppm" "${GOLDEN_PPM_DIR}/gui6a/${name}.ppm"
    fi
    # Verify non-empty P6 1280x800 header (1280*800*3 = 3072000 bytes + header)
    size="$(wc -c < "$out_ppm")"
    if [ "$size" -lt 3072010 ]; then
        echo "FAIL: ${name}.ppm too small (${size} bytes)" >&2
        exit 1
    fi
    digest="$(sha256sum "$out_ppm" | awk '{print $1}')"
    printf '%s  %s.ppm\n' "$digest" "$name" >> "$GEN_MANIFEST"
done

# Ensure all 4 scenes rendered distinct images (no flat/broken fallback)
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
    echo "FAIL: GUI-6A gallery golden mismatch!" >&2
    exit 1
fi

echo "PASS: GUI-6A gallery golden verification (4 scenes match ${MANIFEST})"
