#!/bin/sh
# 校验 DDCP 协议头在 AiPi-OS 制品内自洽，并在 third_party/ddcp 存在时与库源码一致。
#
# 背景：设备侧（BL618）报文实现来自 libs/aipi-os/lib/libaxk_core.a，制品 VERSION.json 记录
# 其打包的 ddcp_tag；MANIFEST.json 记录每个文件的 sha256。third_party/ddcp 子模块已在
# aa20354 移除（Power 板插件恢复自包含实现），所以默认只做制品自检。
set -e
ROOT=$(cd "$(dirname "$0")/.." && pwd)
OS="$ROOT/libs/aipi-os"
LIB="$ROOT/third_party/ddcp"

python3 - "$OS" "$LIB" <<'PY'
import hashlib, json, os, sys
os_dir, lib_dir = sys.argv[1], sys.argv[2]
ver = json.load(open(os.path.join(os_dir, "VERSION.json"), encoding="utf-8"))
man = json.load(open(os.path.join(os_dir, "MANIFEST.json"), encoding="utf-8"))
files = man.get("files", {})
print(f"artifact: {ver.get('lib_tag')} ddcp_tag={ver.get('ddcp_tag')}")
fail = 0
for name in ("axk_ddcp.h", "axk_ddcp_plugin.h", "axk_ddcp_cjson.h"):
    rel = f"include/axk/comm/{name}"
    if rel not in files:
        print(f"MISSING manifest entry {rel}")
        fail = 1
        continue
    p = os.path.join(os_dir, rel)
    h = hashlib.sha256(open(p, "rb").read()).hexdigest()
    if h != files[rel]:
        print(f"DIFF    {name} (sha256 != MANIFEST)")
        fail = 1
    elif os.path.isdir(os.path.join(lib_dir, "include")):
        lp = os.path.join(lib_dir, rel)
        if not os.path.exists(lp):
            print(f"MISSING third_party {name}")
            fail = 1
        elif open(lp, "rb").read() != open(p, "rb").read():
            print(f"DIFF    {name} (third_party/ddcp vs 制品)")
            fail = 1
        else:
            print(f"OK      {name}")
    else:
        print(f"OK      {name} (artifact only; third_party/ddcp removed)")
sys.exit(1 if fail else 0)
PY
