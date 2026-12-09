#!/usr/bin/env python3
"""UART OTA 上位机：复位后直接升级，不需要按 BOOT。"""
import argparse
import binascii
import struct
import sys
import time

try:
    import serial
except ImportError:
    sys.exit("需要 pyserial：pip3 install pyserial")

MAGIC = b"AXKOTA1"
READY = b"AXKOTA:READY"
OK = b"AXKOTA:OK"
BANNER = b"Hello, AiPi-MagicV1!"


def read_until(ser, token, timeout):
    buf = b""
    end = time.time() + timeout
    while time.time() < end:
        chunk = ser.read(256)
        if chunk:
            buf += chunk
            if token in buf:
                return True, buf
        else:
            time.sleep(0.01)
    return False, buf


def reset_board(ser):
    ser.rts = True
    time.sleep(0.1)
    ser.rts = False
    time.sleep(0.5)


def one_cycle(port, baud, image):
    payload = image
    crc = binascii.crc32(payload) & 0xFFFFFFFF
    ser = serial.Serial(port, baud, timeout=0.2)
    try:
        reset_board(ser)
        # 启动阶段最多等 1.5 s；重复发 magic，直到设备回 READY
        for _ in range(30):
            ser.write(MAGIC)
            ok, _ = read_until(ser, READY, 0.3)
            if ok:
                break
        else:
            return False, "no READY"

        ser.write(struct.pack("<II", len(payload), crc))
        for off in range(0, len(payload), 4096):
            ser.write(payload[off:off + 4096])
        ser.flush()

        ok, buf = read_until(ser, OK, 60)
        if not ok:
            return False, "no OK: " + buf[-120:].decode("utf-8", "replace")

        ok, buf = read_until(ser, BANNER, 10)
        if not ok:
            return False, "no banner after reboot"
        return True, "ok"
    finally:
        ser.close()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default="/dev/ttyACM0")
    ap.add_argument("--baud", type=int, default=2000000)
    ap.add_argument("--image", required=True)
    ap.add_argument("--count", type=int, default=1)
    args = ap.parse_args()

    with open(args.image, "rb") as f:
        image = f.read()

    ok_count = 0
    for i in range(1, args.count + 1):
        t0 = time.time()
        ok, msg = one_cycle(args.port, args.baud, image)
        dt = time.time() - t0
        print(f"[{i:02d}/{args.count}] {'PASS' if ok else 'FAIL'} {dt:.2f}s {msg}", flush=True)
        if not ok:
            print("abort", flush=True)
            return 1
        ok_count += 1
    print(f"SUMMARY {ok_count}/{args.count} passed", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
