#!/usr/bin/env python3
"""姿态预览页自检：确认页面能开、静态资源能取、串口 #imu 真的在流。

页面“不动”通常只有三种原因，这个脚本一次分清：
  1. 服务端没起来 / 起在了别的目录（首页 404 或空响应）；
  2. 模型或 three.js 没取到（只有蓝盒子或黑屏）；
  3. 固件没在输出 #imu（上电后 rt_bench 会先跑 ~40 s，这期间页面没数据）。

用法：python3 selfcheck.py [--http 8090] [--timeout 60]
"""
import argparse
import json
import sys
import time
import urllib.request


def get(url, timeout=5.0):
    with urllib.request.urlopen(url, timeout=timeout) as r:
        return r.status, r.read()


def check_static(base):
    ok = True
    try:
        status, body = get(base + "/")
    except Exception as exc:  # noqa: BLE001
        print(f"FAIL 首页: {exc}（服务端没起来？）")
        return False
    print(f"{'ok  ' if status == 200 else 'FAIL'} 首页 {status} {len(body)} B")
    ok = ok and status == 200
    if b'id="calstat"' not in body:
        print("warn 首页不含映射状态行：可能是旧版页面（Ctrl+F5 强刷）")

    try:
        status, body = get(base + "/model.glb", timeout=20.0)
        magic = body[:4]
        good = status == 200 and magic == b"glTF"
        print(f"{'ok  ' if good else 'FAIL'} model.glb {status} {len(body)} B magic={magic!r}")
        ok = ok and good
    except Exception as exc:  # noqa: BLE001
        print(f"FAIL model.glb: {exc}")
        ok = False

    try:
        status, body = get(base + "/vendor/three.min.js", timeout=20.0)
        good = status == 200 and len(body) > 100000
        print(f"{'ok  ' if good else 'FAIL'} three.min.js {status} {len(body)} B")
        ok = ok and good
    except Exception as exc:  # noqa: BLE001
        print(f"FAIL three.min.js: {exc}")
        ok = False
    return ok


def wait_stream(base, timeout):
    """等一帧 seq>0 的 SSE 数据，并检查重力模长是否合理。"""
    deadline = time.time() + timeout
    while time.time() < deadline:
        try:
            with urllib.request.urlopen(base + "/events", timeout=3.0) as r:
                line = r.readline().decode("utf-8", "ignore").strip()
            if line.startswith("data:"):
                d = json.loads(line.split("data:", 1)[1])
                if d.get("seq", 0) > 0:
                    g = (d["x"] ** 2 + d["y"] ** 2 + d["z"] ** 2) ** 0.5
                    good = 500.0 <= g <= 1500.0
                    print(f"{'ok  ' if good else 'warn'} #imu seq={d['seq']} "
                          f"x={d['x']} y={d['y']} z={d['z']} |g|={g:.0f} mg")
                    if not good:
                        print("      |g| 不在 0.5–1.5 g：传感器可能没读到，或量程配置不对")
                    return True
        except Exception:  # noqa: BLE001
            pass
        time.sleep(0.5)
    print(f"FAIL {timeout}s 内没等到 #imu 数据")
    print("      排查：固件上电后 rt_bench 先跑 ~40 s；或串口被别的进程占用；"
          "或固件没输出 #imu")
    return False


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--http", type=int, default=8090)
    ap.add_argument("--timeout", type=float, default=60.0)
    args = ap.parse_args()
    base = f"http://127.0.0.1:{args.http}"

    ok = check_static(base)
    ok = wait_stream(base, args.timeout) and ok
    print("RESULT:", "PASS" if ok else "FAIL")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
