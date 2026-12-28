#!/bin/sh
# 产品侧纯逻辑 host 单测：不需要固件、硬件或串口。
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
CC=${HOST_CC:-gcc}
OUT=$(mktemp -d "${TMPDIR:-/tmp}/axk_host_tests.XXXXXX")
trap 'rm -rf "$OUT"' EXIT HUP INT TERM
CFLAGS="-std=c11 -Wall -Wextra -Werror -Wno-unused-function -Wno-unused-parameter -Wno-unused-variable"
INC="-I$ROOT/tests/host/stubs -I$ROOT/libs/aipi-os/include -I$ROOT/libs/aipi-os/config -I$ROOT/bsp/uart -I$ROOT/app/ddcp -I$ROOT/app/ui"

echo "== test_ch_ddcp =="
# shellcheck disable=SC2086
$CC $CFLAGS $INC -o "$OUT/test_ch_ddcp" "$ROOT/tests/host/test_ch_ddcp.c"
"$OUT/test_ch_ddcp"

echo "== test_prog_routing =="
# shellcheck disable=SC2086
$CC $CFLAGS $INC -DconfigSTACK_DEPTH_TYPE=uint32_t -I"$ROOT/app" -I"$ROOT/app/host_ctrl" \
    -I"$ROOT/app/service" -I"$ROOT/app/core" -I"$ROOT/app/capability" -I"$ROOT/board/magicv1" \
    -o "$OUT/test_prog_routing" "$ROOT/tests/host/test_prog_routing.c"
"$OUT/test_prog_routing"

echo "== test_gcard_model =="
# shellcheck disable=SC2086
$CC $CFLAGS $INC -o "$OUT/test_gcard_model" "$ROOT/tests/host/test_gcard_model.c"
"$OUT/test_gcard_model"

echo "== test_lowfreq =="
# shellcheck disable=SC2086
$CC $CFLAGS $INC -I"$ROOT/app/core" -o "$OUT/test_lowfreq" "$ROOT/tests/host/test_lowfreq.c"
"$OUT/test_lowfreq"

echo "== test_wifi_cred =="
# shellcheck disable=SC2086
$CC $CFLAGS $INC -I"$ROOT/app/core" -I"$ROOT/app/wireless" -o "$OUT/test_wifi_cred" "$ROOT/tests/host/test_wifi_cred.c" "$ROOT/app/wireless/axk_wifi_cred.c" "$ROOT/app/core/axk_crc32.c"
"$OUT/test_wifi_cred"

echo "== test_ddcp_evt =="
# shellcheck disable=SC2086
$CC $CFLAGS $INC -o "$OUT/test_ddcp_evt" "$ROOT/tests/host/test_ddcp_evt.c" "$ROOT/app/ddcp/axk_ddcp_evt.c"
"$OUT/test_ddcp_evt"

echo "== test_sys_cap =="
# shellcheck disable=SC2086
$CC $CFLAGS $INC -I"$ROOT/app/capability" -I"$ROOT/app/boot" -o "$OUT/test_sys_cap" \
    "$ROOT/tests/host/test_sys_cap.c" "$ROOT/app/capability/axk_sys_cap.c"
"$OUT/test_sys_cap"
