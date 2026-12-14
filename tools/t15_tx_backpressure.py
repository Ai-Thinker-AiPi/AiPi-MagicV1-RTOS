#!/usr/bin/env python3
"""T15：设备→主机方向的发送背压。

设备用 axk_link 发送 N 字节（0..255 循环序列）；主机先停读，制造 TX 环满 → 后端短写，
制品的 tx_partial 应 >0；随后读回并解码，校验载荷完整、与设备发送序列一致。

用法（Windows，需 pyserial）：python tools/t15_tx_backpressure.py --port COM9 --bytes 200000
"""
import argparse
import os
import re
import sys
import time

import serial

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import link_tool  # noqa: E402


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", required=True)
    ap.add_argument("--bytes", type=int, default=199584, help="建议取 126 的整数倍")
    ap.add_argument("--stall", type=float, default=1.5, help="先不读的秒数，制造 TX 环满")
    ap.add_argument("--timeout", type=float, default=60.0)
    args = ap.parse_args()
    want = args.bytes

    s = serial.Serial(args.port, 115200, timeout=0.2)
    s.dtr = True
    s.rts = True
    time.sleep(0.2)
    s.reset_input_buffer()
    s.write(b"AXKRST")
    s.flush()
    time.sleep(0.3)
    # 等上一次批量发送遗留的 TX 环排空（AXKRST 只停泵，不清环）后再取快照
    time.sleep(1.0)
    s.reset_input_buffer()
    # 取发送前快照（tx_partial/tx_bytes 是累计值，必须用差值断言）
    s.write(b"AXK?")
    s.flush()
    snap = b""
    snap_end = time.time() + 2.0
    while time.time() < snap_end:
        c = s.read(256)
        if c:
            snap += c
            if b"AXKSTATS" in snap and b"\r\n" in snap[snap.find(b"AXKSTATS"):]:
                break
        else:
            time.sleep(0.01)
    def stat(name, blob):
        mm = re.search(rb"tx_" + name + rb"=(\d+)", blob)
        return int(mm.group(1)) if mm else 0
    before_partial = stat(b"partial", snap)
    before_bytes = stat(b"bytes", snap)
    # 等上一次批量发送遗留的 TX 环排空（AXKRST 只停泵，不清环）
    time.sleep(1.0)
    s.reset_input_buffer()

    s.write(f"AXKSEND={want}".encode())
    s.flush()
    # 先吃掉 AXKSEND start 应答（可能带出数据前几个字节，一并保留）
    ack = bytearray()
    ack_end = time.time() + 2.0
    while time.time() < ack_end and b"AXKSEND start" not in ack:
        c = s.read(256)
        if c:
            ack.extend(c)
        else:
            time.sleep(0.01)
    idx_ack = bytes(ack).find(b"AXKSEND start")
    pre = bytes(ack[idx_ack + len(b"AXKSEND start"):]) if idx_ack >= 0 else b""
    if pre.startswith(b"\r\n"):
        pre = pre[2:]

    time.sleep(args.stall)     # 关键：主机先不读

    buf = bytearray(pre)
    end = time.time() + args.timeout
    while time.time() < end and b"AXKBULK done" not in buf:
        c = s.read(8192)
        if c:
            buf.extend(c)
        else:
            time.sleep(0.01)
    if b"AXKBULK done" not in buf:
        print(f"[FAIL] bytes={want} recv={len(buf)}：等不到 AXKBULK done")
        s.close()
        return 1

    idx = buf.find(b"AXKBULK done")
    stream = bytes(buf[:idx])
    tail = bytes(buf[idx:]) + s.read(512)
    m = re.search(rb"AXKBULK done short=(\d+) tx_partial=(\d+) tx_err=(\d+)", tail)
    if m is None:
        print(f"[FAIL] 收不到 AXKBULK 汇总行 tail={tail[-80:]!r}")
        s.close()
        return 1
    short, tx_partial, tx_err = (int(m.group(1)), int(m.group(2)), int(m.group(3)))
    d_partial = tx_partial - before_partial
    # done 行没有 tx_bytes，再查一次 AXKSTATS 取累计值
    s.write(b"AXK?")
    s.flush()
    snap2 = b""
    snap2_end = time.time() + 2.0
    while time.time() < snap2_end:
        c = s.read(256)
        if c:
            snap2 += c
            if b"AXKSTATS" in snap2 and b"\r\n" in snap2[snap2.find(b"AXKSTATS"):]:
                break
        else:
            time.sleep(0.01)
    d_bytes = stat(b"bytes", snap2) - before_bytes

    frames, errors, payload = link_tool.decode_frames(stream)
    expect = bytes((i & 0xFF) for i in range(want))
    payload = bytes(payload)
    ok = (payload == expect) and (not errors) and (d_partial > 0) and (d_bytes == want)
    print(f"[{'PASS' if ok else 'FAIL'}] bytes={want} frames={len(frames)} errors={len(errors)} "
          f"payload={len(payload)} short={short} d_tx_partial={d_partial} d_tx_bytes={d_bytes} "
          f"tx_err={tx_err}")
    if not ok:
        print(f"      errors[:3]={errors[:3]}")
    s.close()
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
