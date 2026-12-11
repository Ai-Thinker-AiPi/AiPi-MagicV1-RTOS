#!/bin/sh
# Power 板插件主机侧自测（自包含实现，不依赖第三方库，不需要硬件）
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
OUT="${1:-/tmp/power_test}"
gcc -std=c99 -Wall -Wextra -I"$HERE" -o "$OUT" "$HERE/power_plugin.c" "$HERE/test_host.c"
"$OUT"
