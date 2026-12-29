#!/usr/bin/env bash
# tools/tests/test_wm_m3_golden.sh — GUI-6B WM Material 3 Golden PPM Regression Test
#
# Compiles the real compositor (wm_rect + wm_scene + wm_server + wm_render + libgfx M3)
# into a host headless runner, renders 3 canonical scenes (Desktop 100% Sage Light,
# Compact 150% Sage Dark split, Mobile 390x844 Slate Light) to P6 PPM, and verifies
# SHA-256 digests against tests/golden/gui6b/manifest.sha256.
#
# Usage:
#   tools/tests/test_wm_m3_golden.sh          # verify against golden manifest
#   tools/tests/test_wm_m3_golden.sh --update # regenerate golden manifest

set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
GOLDEN_DIR="${ROOT}/tests/golden/gui6b"
MANIFEST="${GOLDEN_DIR}/manifest.sha256"
TMP_DIR="$(mktemp -d "${TMPDIR:-/tmp}/gui6b-golden.XXXXXX")"
trap 'rm -rf "$TMP_DIR"' EXIT

UPDATE=0
if [ "${1:-}" = "--update" ]; then
    UPDATE=1
fi

HOST_CC="${HOST_CC:-clang}"
BIN="${TMP_DIR}/wm_m3_golden_runner"

LZ4_INC="${ROOT}/build/x86_64-clang/pkg/packages/lz4/lz4-host/usr/include"
if [ ! -d "$LZ4_INC" ]; then
    LZ4_INC="${ROOT}/hosttests/include"
fi

COMMON_FLAGS=(
    -O2 -Wall -Wextra -Wno-unused-parameter -D_GNU_SOURCE -DOS01_HOST_TEST
    -I"${ROOT}/libwm/include" -I"${ROOT}/libwm/internal"
    -I"${ROOT}/user/wm" -I"${ROOT}/user/wm_wallpaper"
    -I"${ROOT}/libgfx" -I"${ROOT}/libui/include" -I"${ROOT}/libgui/include"
    -I"${LZ4_INC}"
    -idirafter "${ROOT}/kernel/include" -idirafter "${ROOT}/shared/include"
)

GFX_FLAGS=(
    -O2 -Wall -Wextra -Wno-unused-parameter -Wno-macro-redefined -DOS01_HOST_TEST
    -I"${ROOT}/libgfx" -I"${ROOT}/kernel/include" -I"${ROOT}/shared/include"
    "-Derrno=(*__errno_location())"
    -include "${ROOT}/hosttests/include/gfx_client_errno.h"
    "-DOS01_HOST_FONT_DIR=\"${ROOT}/assets/fonts\""
)

PROFILE="${PROFILE:-x86_64-clang}"
FT_STAGE="${ROOT}/build/${PROFILE}/pkg/packages/freetype/freetype-host"
FT_INC="${FT_STAGE}/usr/include/freetype2"
FT_LIB="${FT_STAGE}/usr/lib/libfreetype.a"
if [ ! -f "$FT_LIB" ]; then
    make --no-print-directory -C "$ROOT" PROFILE="$PROFILE" pkg-freetype
fi

# Compile libgfx production objects (with host errno shim)
for src in gfx.c line.c sprite.c gfx_tokens.c gfx_simd.c gfx_m3_primitives.c gfx_m3_shadow.c gfx_m3_bridge.c gfx_icon.c gfx_font.c gfx_cjk_font.c; do
    "$HOST_CC" "${GFX_FLAGS[@]}" -c "${ROOT}/libgfx/${src}" -o "${TMP_DIR}/${src%.c}.o"
done
"$HOST_CC" "${GFX_FLAGS[@]}" -I"${FT_INC}" -c "${ROOT}/libgfx/gfx_ttf_ft.c" -o "${TMP_DIR}/gfx_ttf_ft.o"

# Compile WM + libwm + runner objects
"$HOST_CC" "${COMMON_FLAGS[@]}" -c "${ROOT}/libui/src/ui_theme.c" -o "${TMP_DIR}/ui_theme.o"
"$HOST_CC" "${COMMON_FLAGS[@]}" -c "${ROOT}/tools/tests/wm_m3_golden_runner.c" -o "${TMP_DIR}/runner.o"
"$HOST_CC" "${COMMON_FLAGS[@]}" -c "${ROOT}/user/wm/wm_rect.c" -o "${TMP_DIR}/wm_rect.o"
"$HOST_CC" "${COMMON_FLAGS[@]}" -c "${ROOT}/user/wm/wm_scene.c" -o "${TMP_DIR}/wm_scene.o"
"$HOST_CC" "${COMMON_FLAGS[@]}" -c "${ROOT}/user/wm/wm_server.c" -o "${TMP_DIR}/wm_server.o"
"$HOST_CC" "${COMMON_FLAGS[@]}" -c "${ROOT}/user/wm/wm_render.c" -o "${TMP_DIR}/wm_render.o"
"$HOST_CC" "${COMMON_FLAGS[@]}" -c "${ROOT}/libwm/src/wm_proto.c" -o "${TMP_DIR}/wm_proto.o"
"$HOST_CC" "${COMMON_FLAGS[@]}" -c "${ROOT}/libwm/src/wm_proto_common_gen.c" -o "${TMP_DIR}/wm_proto_common_gen.o"
"$HOST_CC" "${COMMON_FLAGS[@]}" -c "${ROOT}/libwm/server/wm_proto_server_gen.c" -o "${TMP_DIR}/wm_proto_server_gen.o"
"$HOST_CC" "${COMMON_FLAGS[@]}" -fvisibility=hidden -Wno-unused-function -c "${ROOT}/libwm/src/wm_lz4.c" -o "${TMP_DIR}/wm_lz4.o"

"$HOST_CC" "${TMP_DIR}"/*.o "$FT_LIB" -lrt -lpthread -lm -o "$BIN"

SCENES=(
    "desktop_1280x720_sage_light_100:desktop:2764810"
    "compact_1280x720_sage_dark_150_split:compact_split:2764810"
    "mobile_390x844_slate_light_100:mobile:987490"
)

GEN_MANIFEST="${TMP_DIR}/manifest.sha256"
: > "$GEN_MANIFEST"

for entry in "${SCENES[@]}"; do
    IFS=: read -r name scene min_bytes <<< "$entry"
    out_ppm="${TMP_DIR}/${name}.ppm"
    "$BIN" --scene "$scene" --dump-ppm "$out_ppm"
    size="$(wc -c < "$out_ppm")"
    if [ "$size" -lt "$min_bytes" ]; then
        echo "FAIL: ${name}.ppm too small (${size} < ${min_bytes} bytes)" >&2
        exit 1
    fi
    digest="$(sha256sum "$out_ppm" | awk '{print $1}')"
    printf '%s  %s.ppm\n' "$digest" "$name" >> "$GEN_MANIFEST"
done

unique_count="$(awk '{print $1}' "$GEN_MANIFEST" | sort -u | wc -l)"
if [ "$unique_count" -ne 3 ]; then
    echo "FAIL: expected 3 distinct golden scene digests, got ${unique_count}" >&2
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
    echo "FAIL: GUI-6B WM M3 golden mismatch!" >&2
    exit 1
fi

echo "PASS: GUI-6B WM M3 golden verification (3 scenes match ${MANIFEST})"
