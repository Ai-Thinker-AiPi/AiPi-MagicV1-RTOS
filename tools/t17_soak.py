#!/usr/bin/env python3
"""T17：1 h 长稳。反复发 200 KB，统计成功率与吞吐，异常立即记日志。

用法（Windows，需 pyserial）：python tools/t17_soak.py --port COM9 --minutes 60 --interval 6
"""
import argparse
import os
import random
import re
import subprocess
import sys
import tempfile
import time


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", required=True)
    ap.add_argument("--minutes", type=float, default=60.0)
    ap.add_argument("--interval", type=float, default=6.0, help="每轮间隔（秒）")
    ap.add_argument("--log", default=os.path.join(tempfile.gettempdir(), "t17_soak.log"))
    ap.add_argument("--tool", default=os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                                   "link_tool.py"))
    args = ap.parse_args()

    payload = os.path.join(tempfile.gettempdir(), "t17_payload.bin")
    with open(payload, "wb") as f:
        f.write(bytes(random.getrandbits(8) for _ in range(200 * 1024)))

    end = time.time() + args.minutes * 60.0
    total = ok = 0
    t0 = time.time()
    with open(args.log, "w", encoding="utf-8") as log:
        log.write(f"# t17 start {time.strftime('%Y-%m-%d %H:%M:%S')} port={args.port}\n")
        log.flush()
        while time.time() < end:
            total += 1
            r = subprocess.run([sys.executable, args.tool, "send", "--port", args.port,
                                "--file", payload, "--id", str(1000 + total), "--wait", "20"],
                               capture_output=True, text=True, errors="replace")
            out = (r.stdout or "") + (r.stderr or "")
            passed = bool(re.search(r"-> PASS", out))
            if passed:
                ok += 1
            m = re.search(r"digest .*", out)
            line = (f"{time.strftime('%H:%M:%S')} #{total} {'PASS' if passed else 'FAIL'} "
                    f"{m.group(0)[:110] if m else out.strip()[:110]}")
            log.write(line + "\n")
            log.flush()
            print(line, flush=True)
            time.sleep(max(0.0, args.interval))
    dt = time.time() - t0
    summary = (f"T17: {ok}/{total} PASS in {dt/60:.1f} min "
               f"({total*200*1024/1024/dt*60:.0f} KB/min), log={args.log}")
    with open(args.log, "a", encoding="utf-8") as log:
        log.write(summary + "\n")
    print(summary)
    return 0 if ok == total else 1


if __name__ == "__main__":
    sys.exit(main())
