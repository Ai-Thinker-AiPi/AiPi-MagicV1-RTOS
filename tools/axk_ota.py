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



def device_tail(buf, limit=3):
    """摘出设备在这段窗口里说过的 AXKOTA 行，失败时用来定位。"""
    lines = [ln for ln in buf.decode("utf-8", "replace").splitlines() if "AXKOTA" in ln]
    return (" | " + " / ".join(lines[-limit:])) if lines else ""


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
    """DTR 低脉冲复位板子。

    实测（MagicV1 + 板载 CH340，1.5 Mbaud）：复位线接的是 RTS，脉冲 250 ms 即可；
    DTR 是使能语义，拉低会把芯片按住，必须全程保持低电平。
    """
    # 这块板上复位接的是 RTS（Seahi Serial 的 serial_set_lines rts=true→false 可复现），
    # DTR 是「使能」语义：拉低会把芯片按住，所以全程保持 DTR 为低、只脉冲 RTS。
    ser.rts = True
    time.sleep(0.25)
    ser.rts = False
    time.sleep(0.3)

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
        last = b""
        for _ in range(30):
            ser.write(MAGIC)
            ok, last = read_until(ser, READY, 0.3)
            if ok:
                break
        else:
            return False, "no READY" + device_tail(last)

        print("[1/4] 握手完成，等待设备擦除 ...", flush=True)
        header = struct.pack("<II", len(payload), crc)
        # 设备在 READY 之后先排空 FIFO（AXK_OTA_DRAIN_MS = 60 ms），这里必须等更久再发，
        # 否则这帧「魔数 + 报文头」会被排空动作吃掉；魔数用于让设备重新对齐字节边界。
        time.sleep(0.15)
        ser.write(MAGIC + header)
        ok, buf = read_until(ser, b"AXKOTA:SEND", 20)
        if not ok:
            return False, "no SEND" + device_tail(buf)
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
