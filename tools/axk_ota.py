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



def draw_bar(done, total, t0):
    width = 28
    ratio = (done / total) if total else 1.0
    filled = int(ratio * width)
    if done > 0 and filled == 0:
        filled = 1
    speed = (done / 1024.0) / max(time.time() - t0, 1e-6)
    sys.stdout.write(
        "\r\x1b[32m" + "\u2588" * filled + "\x1b[0m"
        + "\x1b[90m" + "\u2591" * (width - filled) + "\x1b[0m"
        + f"  \x1b[1m{ratio * 100:5.1f}%\x1b[0m  {done}/{total} B  {speed:6.1f} KB/s"
    )
    sys.stdout.flush()


def reset_board(ser):
    ser.dtr = True
    time.sleep(0.15)
    ser.dtr = False
    time.sleep(0.5)

def one_cycle(port, baud, image, no_reset):
    payload = image
    crc = binascii.crc32(payload) & 0xFFFFFFFF
    ser = serial.Serial()
    ser.port = port
    ser.baudrate = baud
    ser.timeout = 0.2
    ser.dtr = False
    ser.rts = False
    ser.open()
    try:
        if not no_reset:
            reset_board(ser)
        # 启动阶段最多等 1.5 s；重复发 magic，直到设备回 READY
        for _ in range(30):
            ser.write(MAGIC)
            ok, _ = read_until(ser, READY, 0.3)
            if ok:
                break
        else:
            return False, "no READY"

        print("[1/4] 握手完成，等待设备擦除 ...", flush=True)
        ser.write(struct.pack("<II", len(payload), crc))
        ok, _ = read_until(ser, b"AXKOTA:SEND", 20)
        if not ok:
            return False, "no SEND"
        print("[2/4] 擦除完成，开始传输", flush=True)
        t0 = time.time()
        for off in range(0, len(payload), 2048):
            ser.write(payload[off:off + 2048])
            ser.flush()
            if not ser.read(1) == b"K":
                return False, "no block ACK"
            draw_bar(min(off + 2048, len(payload)), len(payload), t0)
        sys.stdout.write("\n")
        print("[3/4] 传输完成，等待设备校验并切换 bank", flush=True)
        ok, buf = read_until(ser, OK, 20)
        if not ok:
            msgs = [m for m in buf.decode("utf-8", "replace").splitlines() if "AXKOTA" in m]
            return False, "no OK: " + (" | ".join(msgs[-3:]) if msgs else buf[:120].decode("utf-8", "replace"))

        ok, buf = read_until(ser, BANNER, 20)
        if not ok:
            # 复位一次再等，排除偶发漏读
            reset_board(ser)
            ok, buf = read_until(ser, BANNER, 10)
            if not ok:
                return False, "no banner after reboot"
        return True, "ok"
    finally:
        ser.close()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default="/dev/ttyACM0")
    ap.add_argument("--baud", type=int, default=1500000)
    ap.add_argument("--image", required=True)
    ap.add_argument("--count", type=int, default=1)
    ap.add_argument("--no-reset", action="store_true")
    args = ap.parse_args()

    with open(args.image, "rb") as f:
        image = f.read()

    ok_count = 0
    for i in range(1, args.count + 1):
        t0 = time.time()
        ok, msg = one_cycle(args.port, args.baud, image, args.no_reset)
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
