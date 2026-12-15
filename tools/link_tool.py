#!/usr/bin/env python3
"""axk_link 上位机参考实现：编码/解码/向量自检（与 axk_link.h / docs/host-link.md 对齐）。

用法：
  python3 tools/link_tool.py vectors
  python3 tools/link_tool.py encode --id 0x1234 --data 000102...
  python3 tools/link_tool.py decode --file captured.bin
"""
import argparse
import binascii
import os
import re
import sys
import time

SOH = 0x01
STX = 0x02
EOT = 0x04
PAD = 0x1A
BLOCK_SHORT = 128
BLOCK_LONG = 1024
PAYLOAD_SHORT = BLOCK_SHORT - 2
PAYLOAD_LONG = BLOCK_LONG - 2
XFER_MAGIC0 = 0xA9
XFER_MAGIC1 = 0x4C
XFER_VER = 0x01
XFER_HDR_LEN = 13


def crc16_xmodem(data, crc=0):
    for b in data:
        crc ^= (b << 8) & 0xFFFF
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if (crc & 0x8000) else (crc << 1) & 0xFFFF
    return crc


def count_blocks(total_len):
    """与 axk_link_count_blocks 同规则：剩余 ≤882 用 128 块，否则 1024 块。"""
    n = 0
    rem = total_len
    while rem > 0:
        if rem <= 882:
            rem -= PAYLOAD_SHORT
        else:
            rem -= PAYLOAD_LONG
        n += 1
    return n


def build_frame(blk, payload, long_block=False):
    """一帧：SOF + blk + ~blk + data area(len_hdr + payload + PAD) + CRC16(BE)。"""
    area_size = BLOCK_LONG if long_block else BLOCK_SHORT
    area = bytearray(area_size)
    area[0] = (len(payload) >> 8) & 0xFF
    area[1] = len(payload) & 0xFF
    area[2:2 + len(payload)] = payload
    for i in range(2 + len(payload), area_size):
        area[i] = PAD
    crc = crc16_xmodem(area)
    out = bytearray([STX if long_block else SOH, blk & 0xFF, (~blk) & 0xFF])
    out += area
    out.append((crc >> 8) & 0xFF)
    out.append(crc & 0xFF)
    return bytes(out)


def build_eot():
    return bytes([EOT, 0x40, 0x84])


def build_data_frames(payload):
    """按切块规则把载荷切成数据帧（块号从 2 开始，1 留给元数据块）。"""
    frames = []
    blk = 2
    off = 0
    total = len(payload)
    while off < total:
        rem = total - off
        if rem <= 882:
            chunk = payload[off:off + PAYLOAD_SHORT]
            long_block = False
        else:
            chunk = payload[off:off + PAYLOAD_LONG]
            long_block = True
        frames.append(build_frame(blk, chunk, long_block))
        blk = 1 if blk == 255 else blk + 1
        off += len(chunk)
    return frames


def build_meta_frame(xfer_id, total_len, total_blocks):
    hdr = bytearray(XFER_HDR_LEN)
    hdr[0] = XFER_MAGIC0
    hdr[1] = XFER_MAGIC1
    hdr[2] = XFER_VER
    hdr[3:5] = (xfer_id & 0xFFFF).to_bytes(2, "big")
    hdr[5:9] = (total_len & 0xFFFFFFFF).to_bytes(4, "big")
    hdr[9:11] = (total_blocks & 0xFFFF).to_bytes(2, "big")
    hdr[11:13] = crc16_xmodem(hdr[0:11]).to_bytes(2, "big")
    return build_frame(1, bytes(hdr), False)


def encode_frames(payload, xfer_id):
    """返回 [元数据帧, 数据帧..., EOT 帧]（M4 故障注入需要按帧改）。"""
    total = len(payload)
    blocks = count_blocks(total)
    frames = [build_meta_frame(xfer_id, total, blocks)]
    frames.extend(build_data_frames(payload))
    frames.append(build_eot())
    return frames


def encode(payload, xfer_id):
    return b"".join(encode_frames(payload, xfer_id))


def decode_frames(data):
    """把字节流解析成 (frames, errors, payload)。"""
    i = 0
    frames = []
    errors = []
    payload = bytearray()
    total = len(data)
    while i < total:
        b = data[i]
        if b == EOT:
            if i + 3 <= total and data[i:i + 3] == bytes([EOT, 0x40, 0x84]):
                frames.append(("eot", None, b""))
                i += 3
            else:
                errors.append(("bad_eot", i))
                i += 1
            continue
        if b not in (SOH, STX):
            errors.append(("desync", i, b))
            i += 1
            continue
        area_size = BLOCK_LONG if b == STX else BLOCK_SHORT
        frame_len = 1 + 2 + area_size + 2
        if i + frame_len > total:
            errors.append(("short_frame", i))
            break
        blk = data[i + 1]
        nblk = data[i + 2]
        area = data[i + 3:i + 3 + area_size]
        crc = (data[i + 3 + area_size] << 8) | data[i + 4 + area_size]
        if (blk ^ nblk) != 0xFF or blk == 0:
            errors.append(("bad_blk", i, blk))
        if crc16_xmodem(area) != crc:
            errors.append(("crc", i, blk))
        ln = (area[0] << 8) | area[1]
        if 2 + ln > area_size:
            errors.append(("len", i, blk, ln))
            ln = area_size - 2
        pd = bytes(area[2:2 + ln])
        is_meta = (blk == 1) and (ln == XFER_HDR_LEN) and (pd[0] == XFER_MAGIC0) and \
                  (pd[1] == XFER_MAGIC1) and (pd[2] == XFER_VER) and \
                  ((crc16_xmodem(pd[0:11]) == ((pd[11] << 8) | pd[12])))
        if is_meta:
            frames.append(("meta", blk, pd))
        else:
            frames.append(("data", blk, pd))
            payload += pd
        i += frame_len
    return frames, errors, bytes(payload)


# 向量 A/B 的逐字节基线从制品文档直接读（libs/aipi-os/docs/host-link.md §九），
# 避免把长 hex 抄进代码后与文档漂移。
def _doc_vectors():
    path = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                        "..", "libs", "aipi-os", "docs", "host-link.md")
    with open(path, encoding="utf-8") as f:
        text = f.read()
    out = {}
    for name in ("A", "B"):
        m = re.search(r"### 向量 " + name + r"[^\n]*\n\s*```\n(.*?)```", text, re.S)
        if not m:
            raise SystemExit("找不到向量 " + name)
        hexstr = "".join("".join(line.split()) for line in m.group(1).strip().splitlines())
        out[name] = bytes.fromhex(hexstr)
    return out


def cmd_vectors(_args):
    vectors = _doc_vectors()
    expected_a, expected_b = vectors["A"], vectors["B"]
    ok = True
    a = encode(b"", 11)
    b = encode(b"hello", 7)
    c = encode(bytes(range(200)), 0x1234)
    print(f"A: len={len(a)} expect={len(expected_a)} match={a == expected_a}")
    ok &= (a == expected_a)
    print(f"B: len={len(b)} expect={len(expected_b)} match={b == expected_b}")
    ok &= (b == expected_b)
    # 向量 C 在文档里不列全文，只列关键字段：id=12 34 / len=C8 / blocks=00 02 / hdr_crc=A2 1D
    area_c = c[3:3 + BLOCK_SHORT]
    # 数据块：blk=02/03、~blk=FD/FC、len=00 7E / 00 4A（文档 §九 向量 C 列出）
    c_ok = (len(c) == 402) and (area_c[5:7] == (0x1234).to_bytes(2, "big")) and \
           (area_c[7:11] == (200).to_bytes(4, "big")) and \
           (area_c[11:13] == (2).to_bytes(2, "big")) and \
           (area_c[13:15] == bytes.fromhex("A21D")) and \
           (c[133:136] == bytes([0x01, 0x02, 0xFD])) and \
           (c[136:138] == bytes.fromhex("007E")) and \
           (c[266:269] == bytes([0x01, 0x03, 0xFC])) and \
           (c[269:271] == bytes.fromhex("004A"))
    print(f"C: len={len(c)} expect=402 match={c_ok}")
    ok &= c_ok
    for name, payload, xfer in (("A", b"", 11), ("B", b"hello", 7), ("C", bytes(range(200)), 0x1234)):
        frames, errs, got = decode_frames(encode(payload, xfer))
        good = (not errs) and (got == payload)
        print(f"decode {name}: frames={len(frames)} errors={errs} payload_ok={got == payload}")
        ok &= good
    return 0 if ok else 1


def cmd_selftest(_args):
    """离线自检：T1 向量 + T2–T6 编解码往返 + 块号/切块规则。"""
    rc = cmd_vectors(_args)
    ok = (rc == 0)
    cases = [
        ("empty", b""),
        ("hello", b"hello"),
        ("cross", bytes(range(200))),
        ("200k", bytes((i * 37) & 0xFF for i in range(200 * 1024))),
        ("wrap300k", bytes((i * 91) & 0xFF for i in range(300 * 1024))),
    ]
    for name, payload in cases:
        frames, errs, got = decode_frames(encode(payload, 0x1234))
        data_blks = [f[1] for f in frames if f[0] == "data"]
        seq_ok = all(data_blks[i] == (1 if data_blks[i - 1] == 255 else data_blks[i - 1] + 1)
                     for i in range(1, len(data_blks)))
        good = (not errs) and (got == payload) and seq_ok
        print(f"{name}: frames={len(frames)} errors={errs} payload_ok={got == payload} "
              f"seq_ok={seq_ok} blocks={len(data_blks)} -> {'PASS' if good else 'FAIL'}")
        ok &= good
    print("selftest", "ALL PASS" if ok else "FAILED")
    return 0 if ok else 1

def cmd_encode(args):
    payload = bytes.fromhex(args.data) if args.data else b""
    out = encode(payload, args.id)
    print(out.hex())
    return 0


def cmd_decode(args):
    with open(args.file, "rb") as f:
        data = f.read()
    frames, errs, payload = decode_frames(data)
    print(f"frames={len(frames)} errors={errs} payload_len={len(payload)}")
    print("payload_crc32=%08x" % (binascii.crc32(payload) & 0xFFFFFFFF))
    return 0 if not errs else 1


STATS_RE = re.compile(rb"AXKSTATS ([^\r\n]*)")


def parse_stats(blob):
    """把 AXKSTATS 一行解析成 dict。"""
    m = STATS_RE.search(blob)
    if m is None:
        return None
    out = {}
    for item in m.group(1).split():
        if b"=" in item:
            k, v = item.split(b"=", 1)
            try:
                out[k.decode()] = int(v)
            except ValueError:
                pass
    return out


def read_stats(ser, timeout=2.0):
    """主动查一次设备统计（链路空闲时使用）。"""
    ser.write(b"AXK?")
    ser.flush()
    buf = b""
    end = time.time() + timeout
    while time.time() < end:
        c = ser.read(256)
        if c:
            buf += c
            st = parse_stats(buf)
            if st is not None:
                return st
        else:
            time.sleep(0.01)
    return None


def cmd_send(args):
    """把编码后的帧写到 host 通道（USB-CDC 串口）。设备侧结算见设备日志。"""
    import serial  # 延迟导入：vectors/selftest 不需要 pyserial

    if args.cases:
        cases = {
            "empty": b"",
            "hello": b"hello",
            "cross": bytes(range(200)),
            "200k": bytes((i * 37) & 0xFF for i in range(200 * 1024)),
        }
        if args.cases not in cases:
            sys.exit("未知用例：" + args.cases)
        payload = cases[args.cases]
    elif args.file:
        with open(args.file, "rb") as f:
            payload = f.read()
    elif args.hex:
        payload = bytes.fromhex(args.hex)
    else:
        sys.exit("需要 --file / --hex / --case")

    xfer_id = args.id
    if xfer_id is None:
        xfer_id = {"empty": 11, "hello": 7, "cross": 0x1234}.get(args.cases, 1)
    frames = encode_frames(payload, xfer_id)
    if args.fault == "crc":
        # 改第一帧数据块的 CRC16 末字节 → 设备应记 rx_crc_err 并丢块（GAP）
        idx = 1 if len(frames) > 2 else len(frames) - 1
        f = bytearray(frames[idx])
        f[-1] ^= 0x5A
        frames[idx] = bytes(f)
    elif args.fault == "drop":
        # 删掉中间一帧数据块（保留前后块）→ 块号缺口 → 结算 GAP、rx_xfer_gaps+1
        if len(frames) > 3:
            del frames[2]
    elif args.fault == "burst":
        # 在两帧之间插垃圾字节 → 设备重同步（desync）
        frames.insert(1, b"\xAA\x55\x00\x7F")
    elif args.fault == "short":
        # EOT 只发一半 → 半帧超时（rx_short_events）
        frames[-1] = frames[-1][:max(1, len(frames[-1]) // 2)]
    elif args.fault == "drop-last":
        # 删掉最后一个数据块（块号仍连续）→ 结算 LEN_MISMATCH
        if len(frames) > 3:
            del frames[-2]
    elif args.fault == "blk":
        # 改元数据块声明的 total_blocks（+1）并重算头 CRC 与帧 CRC → 块号连续但数量与声明不符 → BLK_MISMATCH
        mf = bytearray(frames[0])
        area = mf[3:3 + BLOCK_SHORT]
        area = bytearray(area)
        blocks = (area[2 + 9] << 8) | area[2 + 10]
        blocks = (blocks + 1) & 0xFFFF
        area[2 + 9] = (blocks >> 8) & 0xFF
        area[2 + 10] = blocks & 0xFF
        hc = crc16_xmodem(area[2:2 + 11])
        area[2 + 11] = (hc >> 8) & 0xFF
        area[2 + 12] = hc & 0xFF
        mf[3:3 + BLOCK_SHORT] = area
        fc = crc16_xmodem(area)
        mf[3 + BLOCK_SHORT] = (fc >> 8) & 0xFF
        mf[3 + BLOCK_SHORT + 1] = fc & 0xFF
        frames[0] = bytes(mf)
    elif args.fault == "eot-miss":
        # 不发 EOT → 不结算
        frames = frames[:-1]
    out = b"".join(frames)
    expect_crc = binascii.crc32(payload) & 0xFFFFFFFF
    ser = serial.Serial(args.port, args.baud, timeout=args.timeout)
    ok = False
    try:
        ser.dtr = True
        ser.rts = True
        if not args.no_reset:
            # 先清掉设备上可能残留的中途状态，保证每条用例从干净链路开始
            ser.write(b"AXKRST")
            ser.flush()
            deadline = time.time() + 2.0
            rbuf = b""
            while time.time() < deadline:
                c = ser.read(64)
                if c:
                    rbuf += c
                    if b"AXKRST ok" in rbuf:
                        break
        stats_before = read_stats(ser)
        # 主机侧节流：设备 RX 环 32 KB，一次 write 206 KB 仍可能打满；按 512 B 分包发。
        # 按 1 KB 分包发、每包让出 2 ms：200 KB 约多花 0.4 s，设备轮询任务能跟上。
        for start in range(0, len(out), args.pace_bytes):
            ser.write(out[start:start + args.pace_bytes])
            ser.flush()
            if args.pace_bytes < len(out):
                time.sleep(args.pace_delay)
        # 等设备摘要（AXKLINK ... 一行文本，由设备在传输结算后经同一 CDC 发回）
        buf = b""
        end = time.time() + args.wait
        m = None
        while time.time() < end:
            chunk = ser.read(256)
            if chunk:
                buf += chunk
                m = re.search(rb"AXKLINK id=0x([0-9A-Fa-f]+) reason=(\d+) len=(\d+) blks=(\d+) "
                              rb"ok=(\d+) crc=([0-9A-Fa-f]+)", buf)
                if m is not None:
                    break
            else:
                time.sleep(0.01)
        if m is None:
            # 没有结算（eot-miss / short 等）：主动查一次设备统计
            ser.write(b"AXK?")
            ser.flush()
            deadline = time.time() + 2.0
            while time.time() < deadline:
                c = ser.read(256)
                if c:
                    buf += c
                    sm = re.search(rb"AXKSTATS[^\r\n]*", buf)
                    if sm is not None:
                        st_after = parse_stats(buf)
                        print(f"sent {len(out)} bytes (fault={args.fault or 'none'}) -> {args.port} | "
                              f"NO DIGEST | {sm.group(0).decode('ascii', 'replace')}")
                        if (stats_before is not None) and (st_after is not None):
                            keys = ("crc_err", "blk_err", "desync", "short", "gaps", "eot",
                                    "xfers_ok", "xfers_bad")
                            print("  stats-delta " +
                                  " ".join(f"{k}={st_after.get(k, 0) - stats_before.get(k, 0)}"
                                           for k in keys))
                        return 0
            print(f"sent {len(out)} bytes (fault={args.fault or 'none'}) -> {args.port} | "
                  f"NO DIGEST, NO STATS (tail={buf[-80:]!r})")
        else:
            got_id = int(m.group(1), 16)
            reason = int(m.group(2))
            got_len = int(m.group(3))
            got_blks = int(m.group(4))
            got_ok = int(m.group(5))
            got_crc = int(m.group(6), 16)
            ok = (got_ok == 1) and (reason == 0) and (got_len == len(payload)) and \
                 (got_id == xfer_id) and (got_crc == expect_crc)
            deltas = {}
            st_after = read_stats(ser)
            if (stats_before is not None) and (st_after is not None):
                for k in ("crc_err", "blk_err", "desync", "short", "gaps", "eot", "xfers_ok",
                          "xfers_bad"):
                    deltas[k] = st_after.get(k, 0) - stats_before.get(k, 0)
                print("  stats-delta " + " ".join(f"{k}={v}" for k, v in deltas.items()))
            print(f"sent {len(out)} bytes (pace {args.pace_bytes}B/{args.pace_delay*1000:.1f}ms) -> {args.port} | "
                  f"digest id=0x{got_id:04x} reason={reason} fault={args.fault or 'none'} "
                  f"len={got_len} blks={got_blks} ok={got_ok} crc={got_crc:08x} "
                  f"expect_crc={expect_crc:08x} -> {'PASS' if ok else 'FAIL'}")
    finally:
        ser.close()
    return 0 if ok else 1

def cmd_console(args):
    """M6 F1/F2：把一行 console 命令作为 axk_link 载荷发给设备，收下帧化响应并解码。"""
    import serial

    text = args.text
    if not text.endswith("\n"):
        text += "\n"
    payload = text.encode()
    out = encode(payload, args.id)
    ser = serial.Serial(args.port, args.baud, timeout=args.timeout)
    buf = b""
    try:
        ser.dtr = True
        ser.rts = True
        time.sleep(0.2)
        ser.reset_input_buffer()
        for start in range(0, len(out), args.pace_bytes):
            ser.write(out[start:start + args.pace_bytes])
            ser.flush()
            if args.pace_bytes < len(out):
                time.sleep(0.002)
        # 读响应：看到 EOT 帧后再等一小段静默
        end = time.time() + args.wait
        last_rx = time.time()
        while time.time() < end:
            c = ser.read(4096)
            if c:
                buf += c
                last_rx = time.time()
            elif (buf and (time.time() - last_rx) > 0.25):
                break
            else:
                time.sleep(0.01)
    finally:
        ser.close()
    frames, errors, resp = decode_frames(buf)
    resp_text = bytes(resp).decode("utf-8", "replace")
    # 帧结构校验（等价于设备侧结算 OK）：meta(total_len/total_blocks/id/hdr_crc) + 连续块号 + EOT
    settle_ok = False
    detail = ""
    metas = [f for f in frames if f[0] == "meta"]
    datas = [f for f in frames if f[0] == "data"]
    eots = [f for f in frames if f[0] == "eot"]
    if len(metas) == 1 and len(eots) == 1 and frames and frames[-1][0] == "eot":
        pd = metas[0][2]
        got_id = (pd[3] << 8) | pd[4]
        total_len = int.from_bytes(pd[5:9], "big")
        total_blocks = (pd[9] << 8) | pd[10]
        blks = [f[1] for f in datas]
        seq_ok = all(blks[i] == ((2 + i - 1) % 255 + 1) for i in range(len(blks)))
        settle_ok = (got_id == args.id) and (total_len == len(resp)) and \
                    (total_blocks == len(datas)) and seq_ok
        detail = (f"id=0x{got_id:04x} total_len={total_len} total_blocks={total_blocks} "
                  f"data_blocks={len(datas)} seq_ok={seq_ok} eot=1")
    ok = (not errors) and (len(resp) > 0) and settle_ok
    print(f"console -> {args.port}: sent={len(payload)}B frames={len(frames)} errors={errors} "
          f"resp_len={len(resp)} {detail} {'PASS' if ok else 'FAIL'}")
    print("----- response -----")
    sys.stdout.write(resp_text)
    if not resp_text.endswith("\n"):
        print()
    print("--------------------")
    return 0 if ok else 1


def main():
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest="cmd")
    sub.add_parser("vectors")
    sub.add_parser("selftest")
    enc = sub.add_parser("encode")
    enc.add_argument("--id", type=lambda s: int(s, 0), default=1)
    enc.add_argument("--data", default="")
    snd = sub.add_parser("send")
    snd.add_argument("--port", required=True)
    snd.add_argument("--baud", type=int, default=115200)
    snd.add_argument("--timeout", type=float, default=0.5)
    snd.add_argument("--id", type=lambda s: int(s, 0), default=None)
    snd.add_argument("--file", default=None)
    snd.add_argument("--hex", default=None)
    snd.add_argument("--case", dest="cases", default=None)
    snd.add_argument("--wait", type=float, default=8.0, help="等设备摘要的超时（秒）")
    snd.add_argument("--fault", choices=["crc", "drop", "burst", "short", "eot-miss",
                                          "drop-last", "blk"], default=None,
                     help="M4 故障注入")
    snd.add_argument("--no-reset", action="store_true", help="发送前不先 AXKRST 清状态")
    snd.add_argument("--pace-bytes", type=int, default=512, help="每包节流字节数")
    snd.add_argument("--pace-delay", type=float, default=0.002, help="每包之间的等待（秒）")
    con = sub.add_parser("console")
    con.add_argument("--port", required=True)
    con.add_argument("--baud", type=int, default=115200)
    con.add_argument("--timeout", type=float, default=0.5)
    con.add_argument("--id", type=lambda s: int(s, 0), default=0x6000)
    con.add_argument("--text", required=True, help="console 命令行（自动补换行）")
    con.add_argument("--wait", type=float, default=4.0)
    con.add_argument("--pace-bytes", type=int, default=512)
    dec = sub.add_parser("decode")
    dec.add_argument("--file", required=True)
    args = ap.parse_args()
    if args.cmd == "vectors":
        return cmd_vectors(args)
    if args.cmd == "selftest":
        return cmd_selftest(args)
    if args.cmd == "encode":
        return cmd_encode(args)
    if args.cmd == "decode":
        return cmd_decode(args)
    if args.cmd == "send":
        return cmd_send(args)
    if args.cmd == "console":
        return cmd_console(args)
    ap.print_help()
    return 1


if __name__ == "__main__":
    sys.exit(main())
