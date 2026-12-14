#!/usr/bin/env python3
"""UART OTA 上位机：复位后直接升级，不需要按 BOOT。"""
import argparse
import binascii
import re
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



def read_until_any(ser, tokens, timeout):
    """等任意一个 token 出现（用于 SEND / RESUME 二选一）。"""
    buf = b""
    end = time.time() + timeout
    while time.time() < end:
        chunk = ser.read(256)
        if chunk:
            buf += chunk
            for t in tokens:
                if t in buf:
                    return True, buf
        else:
            time.sleep(0.01)
    return False, buf

def device_tail(buf, limit=3):
    """摘出设备在这段窗口里说过的 AXKOTA 行，失败时用来定位。"""
    lines = [ln for ln in buf.decode("utf-8", "replace").splitlines() if "AXKOTA" in ln]
    return (" | " + " / ".join(lines[-limit:])) if lines else ""


def wait_block_ack(ser, timeout):
    """等一个块的 ACK。

    设备每块回一个 'K'，但线上可能夹进零散字节（启动日志/上一块的残影），
    按"读一个字节必须等于 K"判会把偶发杂字节当成致命失败。这里改成在窗口内
    扫 'K'，并优先识别设备的错误行（"AXKOTA:ERR-*"，其中也含 K，必须先判）。
    """
    buf = b""
    end = time.time() + timeout
    while time.time() < end:
        # 必须按 1 字节读：read(N) 会等满 N 字节或超时才返回，每块白等一个串口超时
        ch = ser.read(1)
        if ch:
            buf += ch
            # 注意：错误行 "AXKOTA:ERR-*" 里也有 K，必须先把错误行判掉，
            # 且只认"整段就是一个 K"的 ACK，否则会把 AXK 的 K 当成 ACK。
            if b"AXKOTA:ERR" in buf:
                # 补齐整行：只截到 "AXKOTA:ERR" 会让现场看不出是 IMG 还是 CRC
                end_line = time.time() + 0.3
                while (b"\n" not in buf) and (time.time() < end_line):
                    more = ser.read(1)
                    if more:
                        buf += more
                return False, buf.decode("utf-8", "replace").strip()[:80]
            if buf.strip(b"\x00\r\n ") == b"K":
                return True, ""
            if buf.startswith(b"AXKOTA") and b"\n" in buf:
                return False, buf.decode("utf-8", "replace").strip()[:80]
        else:
            time.sleep(0.002)
    return False, "timeout"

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

def one_cycle(port, baud, image, no_reset, allow_bad_image=False, reset_at=None):
    payload = image
    # 主机侧先挡一次：不是 BL618 启动镜像连发都不发
    if (not allow_bad_image) and ((len(payload) < 16)
                                   or (payload[:4] != b"BFNP") or (payload[8:12] != b"FCFG")):
        return False, "本地镜像头非法（应为 BFNP + FCFG），拒绝下发（--allow-bad-image 可跳过）"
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
        ok, buf = read_until_any(ser, (b"AXKOTA:SEND", b"AXKOTA:RESUME "), 20)
        if not ok:
            return False, "no SEND/RESUME" + device_tail(buf)

        start = 0
        reset_off = None if reset_at is None else int(len(payload) * float(reset_at) / 100.0)
        if reset_off is not None and reset_off <= 0:
            # 擦除/握手窗口的掉电模拟
            reset_board(ser)
            return False, "RESET_AT erase-window"
        m_res = re.search(rb"AXKOTA:RESUME (\d+)", buf)
        if m_res is not None:
            start = int(m_res.group(1))
            if (start <= 0) or (start >= len(payload)) or (start % 2048):
                return False, f"设备回报的续传偏移非法：{start}"
            print(f"[2/4] 断点续传：设备已有 {start} B，从该处继续", flush=True)
        else:
            print("[2/4] 擦除完成，开始传输", flush=True)

        t0 = time.time()
        for off in range(start, len(payload), 2048):
            ser.write(payload[off:off + 2048])
            ser.flush()
            ok_ack, note = wait_block_ack(ser, 3.0)
            if not ok_ack:
                return False, f"no block ACK @{off}/{len(payload)}: {note}"
            # 每 256 KB 让一口：设备可能要落续传进度（擦/写 Flash 期间会短暂停住
            # 中断），主机若立刻发下一块会把 UART FIFO 顶溢出。
            if ((off + 2048) % (128 * 1024)) == 0:
                time.sleep(0.50)
            if (reset_off is not None) and (off >= reset_off):
                # 掉电模拟：写到一半时复位（RTS 脉冲），设备来不及回 OK
                reset_board(ser)
                return False, f"RESET_AT {off}"
            draw_bar(min(off + 2048, len(payload)), len(payload), t0)
        sys.stdout.write("\n")
        if (reset_at is not None) and (float(reset_at) >= 100.0):
            # 切 bank 窗口的掉电模拟：数据已全部写完，设备正在校验/翻分区表
            reset_board(ser)
            return False, "RESET_AT verify-window"
        print("[3/4] 传输完成，等待设备校验并切换 bank", flush=True)
        ok, buf = read_until(ser, OK, 20)
        # OK 之后紧跟 " bank=<n>"，read_until 只读到 token 就返回，这里再补读一个换行
        _, tail_done = read_until(ser, b"\n", 1)
        buf_done = buf + tail_done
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

        # 成功判据：新固件打印的 bank 必须等于 AXKOTA:OK 里回报的 bank。
        # 旧固件也打印同一句 Hello banner，只看 banner 分不清"真升级"和"没换 bank"。
        # 注意：读 BANNER 时可能已经把后续几行一起吃进 buf，所以要在 buf + 新读里一起找
        ok_new, buf_new = read_until(ser, b"[boot] fw bank=", 10)
        combined = buf + buf_new
        m_bank = re.search(rb"\[boot\] fw bank=(\d)", combined)
        if m_bank is None:
            # 旧固件没有这行（升级前的老镜像）：退回旧判据放行，并明确标出来
            return True, "ok（设备固件无 [boot] fw bank= 行，按旧判据放行）"
        booted = int(m_bank.group(1))
        m_want = re.search(rb"AXKOTA:OK bank=(\d)", buf_done)
        if m_want is not None and int(m_want.group(1)) != booted:
            return False, f"bank 不一致：设备回报 {m_want.group(1).decode()}，实际起在 {booted}"
        return True, f"ok bank={booted}"
    finally:
        ser.close()


def run_with_retry(args, image, attempts):
    """单次 OTA 失败时自动重试：复位 → 握手 → 设备按断点续传接着发。

    偶发 no block ACK 在 1.5 Mbaud 下是链路噪声，重试一次通常就过；
    设备每 512 KB 落一次进度，所以重试最多重发最后 512 KB，而不是整包。
    """
    last = ""
    for att in range(1, attempts + 1):
        ok, msg = one_cycle(args.port, args.baud, image, args.no_reset,
                            args.allow_bad_image, args.reset_at)
        if ok:
            return True, (msg if att == 1 else f"{msg}（第 {att} 次尝试成功）")
        if ("RESET_AT" in msg) or ("本地镜像头非法" in msg):
            return False, msg
        last = msg
        if att < attempts:
            print(f"[retry] 第 {att} 次中断：{msg} —— 复位后按断点续传重试", flush=True)
            time.sleep(1.0)
    return False, f"{last}（已重试 {attempts} 次）"

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default="/dev/ttyACM0")
    ap.add_argument("--baud", type=int, default=1500000)
    ap.add_argument("--image", required=True)
    ap.add_argument("--count", type=int, default=1)
    ap.add_argument("--no-reset", action="store_true")
    ap.add_argument("--attempts", type=int, default=3,
                    help="单次 OTA 的中断重试次数（默认 3，靠断点续传接着发）")
    ap.add_argument("--reset-at", type=float, default=None,
                    help="测试钩子：传输到该百分比时发 RTS 复位脉冲（模拟掉电），0 = 擦除窗口")
    ap.add_argument("--allow-bad-image", action="store_true",
                    help="仅测试用：跳过主机侧镜像头检查，让设备侧门禁暴露出来")
    args = ap.parse_args()

    with open(args.image, "rb") as f:
        image = f.read()

    ok_count = 0
    for i in range(1, args.count + 1):
        t0 = time.time()
        ok, msg = run_with_retry(args, image, args.attempts)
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
