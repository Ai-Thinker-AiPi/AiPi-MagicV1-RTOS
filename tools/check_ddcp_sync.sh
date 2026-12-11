#!/bin/sh
# 校验 DDCP 协议头在「库(third_party/ddcp)」与「AiPi-OS(libs/aipi-os)」之间一致。
#
# 为什么必须一致：设备侧（BL618）的报文实现来自 libs/aipi-os/lib/libaxk_core.a，
# 插件侧（Power 板 CH32V203）编译 third_party/ddcp 的源码；两侧头文件一旦漂移，
# 分帧/字段语义会静默不一致。CI 与升级 SDK 后都该跑一次。
set -e
ROOT=$(cd "$(dirname "$0")/.." && pwd)
LIB="$ROOT/third_party/ddcp/include/axk/comm"
OS="$ROOT/libs/aipi-os/include/axk/comm"
fail=0

for f in axk_ddcp.h axk_ddcp_plugin.h axk_ddcp_cjson.h; do
    if [ ! -f "$LIB/$f" ] || [ ! -f "$OS/$f" ]; then
        echo "MISSING $f"
        fail=1
        continue
    fi
    if cmp -s "$LIB/$f" "$OS/$f"; then
        echo "OK      $f"
    else
        echo "DIFF    $f   (third_party/ddcp \\$ $(git -C "$ROOT/third_party/ddcp" describe --tags --always 2>/dev/null || echo '?') )"
        fail=1
    fi
done

[ "$fail" = 0 ] && echo "ddcp headers in sync" || echo "ddcp headers OUT OF SYNC"
exit $fail
