#!/bin/sh
# Power 板插件的主机侧自测（用真实 DDCP 库 + cJSON 后端，不需要硬件）
#
# 关键：把本目录放在库 config 目录之前，让本工程的 ddcp_config.h 覆盖库默认值
#       （DDCP_USE_CJSON=1），从而不改动 third_party/ddcp 子模块。
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
LIB="$ROOT/third_party/ddcp"
CJ="$ROOT/os/components/utils/cjson"
OUT="${1:-/tmp/power_test_cjson}"

gcc -std=c99 -Wall -Wextra \
    -I"$HERE" \
    -I"$LIB/include" \
    -I"$LIB/config" \
    -I"$CJ" \
    -o "$OUT" \
    "$HERE/power_plugin.c" \
    "$HERE/test_host.c" \
    "$LIB/src/axk_ddcp.c" \
    "$LIB/src/axk_ddcp_plugin.c" \
    "$LIB/src/axk_ddcp_cjson.c" \
    "$CJ/cJSON.c"

"$OUT"
