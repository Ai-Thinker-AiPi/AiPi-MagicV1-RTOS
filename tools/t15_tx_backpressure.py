#!/usr/bin/env python3
"""T15：设备→主机方向背压。主机先不读，设备 TX 环满后短写，随后读回校验不丢字节。

用法（Windows，需 pyserial）：python tools/t15_tx_backpressure.py --port COM9 --bytes 200000
"""
import argparse
import re
import serial
import sys
import time


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", required=True)
    ap.add_argument("--bytes", type=int, default=200000)
    ap.add_argument("--stall", type=float, default=1.5, help="先不读的秒数，制造 TX 环满")
    ap.add_argument("--timeout", type=float, default=30.0)
    args = ap.parse_args()

    s = serial.Serial(args.port, 115200, timeout=0.2)
    s.dtr = True
    s.rts = True
    time.sleep(0.2)
    s.reset_input_buffer()
    s.write(b"AXKRST")
    s.flush()
    time.sleep(0.3)
    s.write(f"AXKSEND={args.bytes}".encode())
    s.flush()
    # 先读掉 AXKSEND start 应答（文本），避免混进数据流
    ack = b""
    ack_end = time.time() + 2.0
    while time.time() < ack_end:
        c = s.read(128)
        if c:
            ack += c
            if b"AXKSEND start" in ack:
                break
        else:
            time.sleep(0.01)
    # 同一 read 里可能已带出批量数据的前几个字节，不能丢
    pre = b""
    if b"AXKSEND start" in ack:
        pre = ack.split(b"AXKSEND start", 1)[1]
        if pre.startswith(b"\r\n"):
            pre = pre[2:]

    # 故意先不读：设备 TX 环填满后只能短写
    time.sleep(args.stall)

    got = bytearray(pre)
    end = time.time() + args.timeout
    while len(got) < args.bytes and time.time() < end:
        chunk = s.read(4096)
        if chunk:
            got.extend(chunk)
        else:
            time.sleep(0.01)
    # 数据读满后再收尾：AXKBULK done 与 AXKSTATS 都在数据之后
    tail = b""
    end = time.time() + 2.0
    while time.time() < end:
        c = s.read(256)
        if c:
            tail += c
        else:
            time.sleep(0.01)
    s.write(b"AXK?")
    s.flush()
    tail = b""
    end = time.time() + 2.0
    while time.time() < end:
        c = s.read(256)
        if c:
            tail += c
        else:
            time.sleep(0.01)
    s.close()

    # 设备数据是 0..255 递增序列；校验前 N 字节
    ok_seq = all(got[i] == (i & 0xFF) for i in range(min(len(got), args.bytes)))
    m = re.search(rb"AXKSTATS[^\r\n]*", tail)
    stats = m.group(0).decode("ascii", "replace") if m else "(no stats)"
    bm = re.search(rb"AXKBULK done short=(\d+)", bytes(got) + tail)
    bulk_short = int(bm.group(1)) if bm else -1
    ok = (len(got) >= args.bytes) and ok_seq and (bulk_short > 0)
    print(f"[{'PASS' if ok else 'FAIL'}] bytes={args.bytes} recv={len(got)} seq_ok={ok_seq} "
          f"bulk_short={bulk_short} | {stats}")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
