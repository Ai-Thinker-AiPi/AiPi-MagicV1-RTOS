#!/usr/bin/env python3
"""M4 故障注入验收：逐项跑 link_tool.py send --fault，断言结算原因与计数增量。

用法（Windows，需 pyserial）：python tools/m4_fault_check.py --port COM9
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile

CASES = {
    # fault: (期望结算 reason, 必须出现的计数增量 key)
    "none": (0, {"eot": 1, "xfers_ok": 1}),
    "crc": (4, {"crc_err": 1, "xfers_bad": 1}),
    "drop": (4, {"gaps": 1, "xfers_bad": 1, "eot": 1}),
    "drop-last": (2, {"xfers_bad": 1, "eot": 1}),
    "blk": (3, {"xfers_bad": 1, "eot": 1}),
    "burst": (0, {"desync": 4}),
    "short": (None, {"short": 1}),
    "eot-miss": (None, {}),
}


def run_case(tool, port, payload, fault):
    cmd = [sys.executable, tool, "send", "--port", port, "--file", payload,
           "--id", "300", "--wait", "5"]
    if fault != "none":
        cmd += ["--fault", fault]
    r = subprocess.run(cmd, capture_output=True, text=True, errors="replace")
    out = (r.stdout or "") + (r.stderr or "")
    reason = None
    m = re.search(r"reason=(\d+)", out)
    if m:
        reason = int(m.group(1))
    delta = {}
    dm = re.search(r"stats-delta ([^\r\n]*)", out)
    if dm:
        for item in dm.group(1).split():
            if "=" in item:
                k, v = item.split("=", 1)
                delta[k] = int(v)
    return reason, delta, out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", required=True)
    ap.add_argument("--tool", default=os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                                   "link_tool.py"))
    args = ap.parse_args()
    payload = os.path.join(tempfile.gettempdir(), "m4_payload.bin")
    with open(payload, "wb") as f:
        f.write(bytes((i * 97 + 13) & 0xFF for i in range(4000)))

    failed = 0
    for fault, (want_reason, want_delta) in CASES.items():
        reason, delta, out = run_case(args.tool, args.port, payload, fault)
        ok_flag = bool(re.search(r"ok=1", out))
        ok = (reason == want_reason) and all(delta.get(k, 0) == v for k, v in want_delta.items())
        if fault in ("none", "burst"):
            ok = ok and ok_flag
        if fault == "crc":
            ok = ok and (delta.get("crc_err", 0) == 1)
        if fault in ("short", "eot-miss"):
            # T10/T11：设备不能死，必须能开始并完成下一次传输
            r2, d2, out2 = run_case(args.tool, args.port, payload, "none")
            ok = ok and (r2 == 0) and bool(re.search(r"ok=1", out2))
        print(f"[{'PASS' if ok else 'FAIL'}] fault={fault:8s} reason={reason} delta={delta}")
        if not ok:
            failed += 1
            print("      " + out.strip().replace("\n", "\n      "))
    print(f"M4: {len(CASES) - failed}/{len(CASES)} PASS")
    return 0 if failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
