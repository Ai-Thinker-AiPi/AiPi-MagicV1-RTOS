#!/usr/bin/env python3
"""AXK-RUN v4 产品侧实机验收工具（Issue #8，A2–A7）。

经 USB-CDC 的 axk_link + host-control 协议驱动设备：hello / program.info / run.status /
program.prepare / .run 传输 / program.reload / capability.report.request。
`.run` 由 AiPi-OS 参考编码器生成（--encoder 指向 axk_runfile.py）。

用法（示例）：
  python tools/rule_v4_hil.py --port COM9 status
  python tools/rule_v4_hil.py --port COM9 report
  python tools/rule_v4_hil.py --port COM9 accept --encoder <axk_runfile.py> \
         [--cases wait,toggle,rtc,offline,temp] [--ch-temp 3]

验收用例（本地 `led.fill` 颜色变化从设备串口日志 `[ledcap] fill #xxxx` 观察，本工具同步打印时间戳）：
  wait    : 红 -> WAIT 500ms -> 蓝（period=2000）
  toggle  : period=500ms 跨周期变量翻转 红/蓝交替
  rtc     : sys.rtc 读年 == 2026 -> 绿，否则红
  temp    : CH<ch> aht20 温度 > 31.00°C -> 红，否则绿（需 CH 上插 aht20）
  offline : 查询 run.status 后静默 3s 再查，runs 增长且 faults=0
"""
import argparse
import base64
import binascii
import json
import sys
import time
import zlib

# --- axk_link framing (mirrors AiPi-OS axk_link / tools/link_tool.py) --------
SOH, STX, EOT, PAD = 0x01, 0x02, 0x04, 0x1A
BLK_SHORT, BLK_LONG = 128, 1024
LEN_HDR = 2
SHORT_MAX = 882
XFER_MAGIC0, XFER_MAGIC1, XFER_VER = 0xA9, 0x4C, 1
XFER_HDR_LEN = 13
EOT_LEN = 3


def crc16_xmodem(data: bytes) -> int:
    crc = 0
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if (crc & 0x8000) else (crc << 1) & 0xFFFF
    return crc


def _block_for(rest: int) -> int:
    return BLK_LONG if rest > SHORT_MAX else BLK_SHORT


def count_blocks(total_len: int) -> int:
    n, rest = 0, total_len
    while rest > 0:
        take = min(rest, _block_for(rest) - LEN_HDR)
        rest -= take
        n += 1
    return n


def build_data_frame(blk: int, payload: bytes, block: int) -> bytes:
    body = len(payload).to_bytes(2, "big") + payload
    body += bytes([PAD]) * (block - len(body))
    crc = crc16_xmodem(body)
    return bytes([SOH if block == BLK_SHORT else STX, blk, (~blk) & 0xFF]) + body + crc.to_bytes(2, "big")


def encode_transfer(xfer_id: int, payload: bytes) -> bytes:
    xfer_id &= 0xFFFF
    out = bytearray()
    meta = bytes([XFER_MAGIC0, XFER_MAGIC1, XFER_VER]) + xfer_id.to_bytes(2, "big")
    meta += len(payload).to_bytes(4, "big") + count_blocks(len(payload)).to_bytes(2, "big")
    meta += crc16_xmodem(meta).to_bytes(2, "big")
    out += build_data_frame(1, meta, BLK_SHORT)
    blk = 2
    rest = payload
    while rest:
        block = _block_for(len(rest))
        take = min(len(rest), block - LEN_HDR)
        out += build_data_frame(blk, rest[:take], block)
        rest = rest[take:]
        blk = 1 if blk == 255 else blk + 1
    out += bytes([EOT]) + crc16_xmodem(bytes([EOT])).to_bytes(2, "big")
    return bytes(out)


class LinkStream:
    """Incremental axk_link parser; feed bytes, get complete (xfer_id, payload)."""

    def __init__(self):
        self.buf = bytearray()
        self.active = None

    def feed(self, data: bytes):
        self.buf.extend(data)
        out = []
        i = 0
        buf = self.buf
        while i < len(buf):
            b = buf[i]
            if b == EOT:
                if i + EOT_LEN > len(buf):
                    break
                i += EOT_LEN
                if self.active is not None:
                    xid, plen, _pblocks, payload = self.active
                    if len(payload) == plen:
                        out.append((xid, bytes(payload)))
                self.active = None
                continue
            if b not in (SOH, STX):
                i += 1
                continue
            block = BLK_SHORT if b == SOH else BLK_LONG
            need = 1 + 2 + block + 2
            if i + need > len(buf):
                break
            blk, nblk = buf[i + 1], buf[i + 2]
            body = bytes(buf[i + 3:i + 3 + block])
            crc = int.from_bytes(buf[i + 3 + block:i + 5 + block], "big")
            if (blk ^ nblk) != 0xFF or blk == 0 or crc != crc16_xmodem(body):
                i += 1
                continue
            plen = int.from_bytes(body[:2], "big")
            if plen > block - LEN_HDR:
                i += 1
                continue
            payload = body[LEN_HDR:LEN_HDR + plen]
            i += need
            if (blk == 1 and plen == XFER_HDR_LEN and payload[0] == XFER_MAGIC0
                    and payload[1] == XFER_MAGIC1 and payload[2] == XFER_VER
                    and int.from_bytes(payload[11:13], "big") == crc16_xmodem(payload[:11])):
                xid = int.from_bytes(payload[3:5], "big")
                xlen = int.from_bytes(payload[5:9], "big")
                xblks = int.from_bytes(payload[9:11], "big")
                self.active = (xid, xlen, xblks, bytearray())
            elif self.active is not None:
                self.active[3].extend(payload)
        del buf[:i]
        return out


class ReportAssembler:
    """Reassemble capability.report chunks (source -> parsed report)."""

    def __init__(self):
        self.parts = {}
        self.reports = {}

    def feed(self, msg):
        if not isinstance(msg, dict) or msg.get("event") != "capability.report":
            return
        d = msg.get("data")
        if not isinstance(d, dict):
            return
        try:
            source, rid = str(d["source"]), int(d["report_id"])
            seq, total, off, total_len = int(d["seq"]), int(d["total"]), int(d["offset"]), int(d["total_len"])
            raw = base64.b64decode(d["chunk"], validate=True)
        except (KeyError, ValueError, TypeError, binascii.Error):
            return
        st = self.parts.setdefault((source, rid), {"total": total, "total_len": total_len, "chunks": {}})
        st["chunks"][seq] = (off, raw)
        if len(st["chunks"]) == total:
            blob = bytearray(total_len)
            for i in range(total):
                o, b = st["chunks"].get(i, (0, b""))
                blob[o:o + len(b)] = b
            try:
                parsed = json.loads(bytes(blob).decode("utf-8"))
            except (UnicodeDecodeError, ValueError):
                self.parts.pop((source, rid), None)
                return
            self.reports[source] = parsed
            self.parts.pop((source, rid), None)


class HostClient:
    def __init__(self, ser, verbose=False):
        self.ser = ser
        self.stream = LinkStream()
        self.verbose = verbose
        self.next_req = 1
        self.next_xfer = 0x2000
        self.events = []
        self.reports = ReportAssembler()

    def _send(self, payload, xfer_id):
        data = encode_transfer(xfer_id, payload)
        self.ser.write(data)
        if self.verbose:
            print("[tx] xfer=0x%04x payload=%dB" % (xfer_id, len(payload)), file=sys.stderr)

    def _receive_until(self, pred, timeout):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            chunk = self.ser.read(4096)
            if chunk:
                found = None
                for _xid, payload in self.stream.feed(chunk):
                    if not payload or payload[0] != 0x02:
                        continue
                    try:
                        msg = json.loads(payload[1:].decode("utf-8"))
                    except (UnicodeDecodeError, ValueError):
                        continue
                    if isinstance(msg, dict) and "event" in msg:
                        self.events.append(msg)
                        self.reports.feed(msg)
                        if self.verbose:
                            print("[evt] %s" % json.dumps(msg, ensure_ascii=False)[:200], file=sys.stderr)
                    if (found is None) and pred(msg):
                        found = msg
                if found is not None:
                    return found
            else:
                time.sleep(0.005)
        return None

    def request(self, op, params=None, timeout=3.0):
        rid = self.next_req
        self.next_req += 1
        msg = {"axk_host": 1, "id": rid, "op": op}
        if params is not None:
            msg["params"] = params
        xid = self.next_xfer
        self.next_xfer = (self.next_xfer + 1) & 0xFFFF
        if self.next_xfer in (0, 0x6000):
            self.next_xfer = 0x2000
        self._send(bytes([0x02]) + json.dumps(msg, separators=(",", ":"), ensure_ascii=False).encode("utf-8"), xid)
        return self._receive_until(
            lambda m: isinstance(m, dict) and m.get("id") == rid and "event" not in m, timeout)

    def send_run(self, run_bytes, transfer_id, timeout=4.0):
        self._send(bytes([0x01]) + run_bytes, transfer_id)
        return self._receive_until(
            lambda m: isinstance(m, dict) and m.get("event") == "program.result"
            and m.get("data", {}).get("transfer_id") == transfer_id, timeout)

    def drain(self, seconds):
        """Read and process any pending events/responses for `seconds` (does not send)."""
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            self._receive_until(lambda m: False, min(0.2, max(0.0, end - time.monotonic())))

    def report_request(self, timeout=4.0):
        self.reports.reports.clear()
        resp = self.request("capability.report.request", {}, timeout)
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            self._receive_until(lambda m: False, 0.2)
            if len(self.reports.reports) >= 7:
                break
        return resp


def open_serial(port, baud):
    import serial
    return serial.Serial(port, baudrate=baud, timeout=0.02, write_timeout=2)


RED, GREEN, BLUE = -2048, 2016, 31   # RGB565 0xF800 / 0x07E0 / 0x001F as int16


def program_wait():
    return {"v": 4,
            "code": [[1, 0, RED], [4, 0, 0], [10, 0, 500], [1, 0, BLUE], [4, 0, 0], [0, 0, 0]],
            "caps": [[0, 21, "led.fill", 0]], "trig": []}


def program_toggle():
    return {"v": 4,
            "code": [[6, 0, 0], [8, 0, 7], [1, 0, BLUE], [4, 0, 0], [1, 0, 0], [5, 0, 0], [0, 0, 0],
                     [1, 0, RED], [4, 0, 0], [1, 0, 1], [5, 0, 0], [0, 0, 0]],
            "caps": [[0, 21, "led.fill", 0]], "trig": []}


def program_rtc():
    return {"v": 4,
            "code": [[1, 0, 0], [3, 0, 0], [1, 0, 2026], [9, 0, 0], [8, 0, 8],
                     [1, 0, GREEN], [4, 1, 0], [0, 0, 0],
                     [1, 0, RED], [4, 1, 0], [0, 0, 0]],
            "caps": [[0, 30, "sys.rtc", 0], [0, 21, "led.fill", 0]], "trig": []}


def program_eventonly():
    # v4 仅事件触发型：period_ms 省略（≡0）；仅当 Power 通道 1 的 (1,1,7) 事件到达时置绿一次
    return {"v": 4,
            "code": [[1, 0, GREEN], [4, 0, 0], [0, 0, 0]],
            "caps": [[0, 21, "led.fill", 0]], "trig": [[1, 1, 7]]}


def program_temp(ch):
    return {"v": 4,
            "code": [[2, 0, 0], [1, 0, 3100], [9, 0, 4], [8, 0, 7],
                     [1, 0, RED], [4, 1, 0], [0, 0, 0],
                     [1, 0, GREEN], [4, 1, 0], [0, 0, 0]],
            "caps": [[2, 1, "aht20.temp", ch], [0, 21, "led.fill", 0]], "trig": []}


def print_json(label, obj):
    print("%s: %s" % (label, json.dumps(obj, ensure_ascii=False) if obj is not None else "NO RESPONSE"))


def install_run(client, encode_program, prog, period_ms, tag, status=None):
    """prepare -> .run transfer -> program.reload；返回 (run_status dict or None, ok)。"""
    raw = encode_program(prog)
    crc = zlib.crc32(raw) & 0xFFFFFFFF
    tid = (0x30 + (int(time.time()) & 0x3F)) & 0xFFFF
    params = {"transfer_id": tid, "file_len": len(raw), "file_crc32": crc, "runfile_version": 4}
    if period_ms is not None:
        params["period_ms"] = period_ms
    resp = client.request("program.prepare", params)
    if not (resp and resp.get("ok")):
        print_json("[%s] prepare FAILED" % tag, resp)
        return None, False
    res = client.send_run(raw, tid)
    if not (res and res.get("data", {}).get("ok")):
        print_json("[%s] program.result FAILED" % tag, res)
        return None, False
    d = res["data"]["result"]
    crc_key = d.get("crc32", d.get("crc"))
    rel = client.request("program.reload", {"slot": d["slot"], "seq": d["seq"], "crc32": crc_key})
    if not (rel and rel.get("ok")):
        print_json("[%s] reload FAILED" % tag, rel)
        return None, False
    print("[%s] installed slot=%s seq=%s period=%s reload=accepted" % (tag, d["slot"], d["seq"], period_ms), flush=True)
    time.sleep(0.6)
    st = client.request("run.status", {}, 3.0)
    info = client.request("program.info", {}, 3.0)
    return {"run": st, "info": info, "tag": tag}, True


def current_status(client, tag):
    st = client.request("run.status", {}, 3.0)
    print_json("[%s] run.status" % tag, st)
    return st


def cmd_status(client, args):
    info = client.request("program.info", {}, 3.0)
    # 首个 0x02 请求会触发设备自动 capability.report 分片；收完再发下一条，避免与响应共用状态机的竞态
    t0 = time.monotonic()
    while (time.monotonic() - t0 < 4.0) and (len(client.reports.reports) < 7):
        client.drain(0.1)
    client.drain(0.3)
    print_json("program.info", info)
    print_json("hello", client.request("hello", {}, 3.0))
    print_json("run.status", client.request("run.status", {}, 3.0))
    return 0


def cmd_report(client, args):
    resp = client.report_request(args.timeout)
    print_json("report.request", resp)
    for src in sorted(client.reports.reports):
        rep = client.reports.reports[src]
        caps = rep.get("caps", [])
        print("%s: plugin=%s caps=%d %s" % (
            src, rep.get("plugin"), len(caps),
            ", ".join("%s.%s(%s)" % (c.get("plugin_id"), c.get("cap_id"), c.get("name")) for c in caps)))
    return 0


def cmd_stress(client, args):
    """竞态回归：触发 7 源 capability.report 流后不等分片收完就连发控制请求。

    修复前：新请求在分片发送期间到达会覆盖发送缓冲/状态机，导致响应丢失/报告失败。
    修复后：请求被暂存（设备日志 [w2] request deferred），当前分片发完后优先处理，响应全部返回，
    且 7 个 source 的 report 仍完整收齐。
    """
    client.reports.reports.clear()
    resp = client.request("capability.report.request", {}, 3.0)
    print_json("report.request", resp)
    ok = bool(resp and resp.get("ok"))
    for op, params in (("program.info", {}), ("run.status", {}), ("hello", {}),
                       ("program.info", {}), ("run.status", {})):
        r = client.request(op, params, 3.0)
        good = bool(r and r.get("ok"))
        print("[stress] %s -> %s" % (op, "OK" if good else "NO/ERR"), flush=True)
        ok = ok and good
    t0 = time.monotonic()
    while (time.monotonic() - t0 < 5.0) and (len(client.reports.reports) < 7):
        client.drain(0.1)
    srcs = sorted(client.reports.reports)
    print("[stress] sources=%d %s" % (len(srcs), ",".join(srcs)), flush=True)
    ok = ok and len(srcs) == 7
    print("STRESS", "PASS" if ok else "FAIL")
    return 0 if ok else 1


def cmd_accept(client, args):
    encoder = args.encoder
    if encoder is None:
        print("--encoder <axk_runfile.py> required for accept", file=sys.stderr)
        return 2
    import importlib.util
    spec = importlib.util.spec_from_file_location("axk_runfile", encoder)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    encode_program = mod.encode_program

    cases = [c.strip() for c in args.cases.split(",") if c.strip()]
    results = []

    # 若上次中断留下 active PENDING 槽：先 reload 让程序跑起来，再开始用例（避免下一条 prepare BUSY）
    info0 = client.request("program.info", {}, 3.0)
    if info0 and info0.get("ok"):
        r0 = info0.get("result", {})
        act = r0.get("active", -1)
        slots = r0.get("slots", [])
        if 0 <= act < len(slots) and slots[act].get("state") == "PENDING":
            sl = slots[act]
            rel = client.request("program.reload", {"slot": sl.get("slot", act), "seq": sl.get("seq"),
                                                   "crc32": sl.get("crc32")})
            print_json("[initial] recovered pending reload", rel)
            time.sleep(0.8)
    st0 = current_status(client, "initial")
    # 第一个 0x02 请求后设备会自动开始 capability.report 分片；等在途分片全部收完再发下一条请求，
    # 避免与响应共用缓冲/状态机时被新请求打断（产品侧已知竞态，见 docs/rule-engine-v4-product.md）。
    t0 = time.monotonic()
    while (time.monotonic() - t0 < 4.0) and (len(client.reports.reports) < 7):
        client.drain(0.1)
    client.drain(0.3)
    print("[initial] auto capability.report drained sources=%d" % len(client.reports.reports), flush=True)

    def run_case(name, prog, period, wait_after):
        print("[%s] starting (period=%s)" % (name, period), flush=True)
        out, ok = install_run(client, encode_program, prog, period, name)
        if ok:
            print_json("[%s] run.status" % name, out["run"])
            print_json("[%s] program.info" % name, out["info"])
            time.sleep(wait_after)
            st = current_status(client, name + "+")
            results.append((name, True, st))
        else:
            results.append((name, False, None))

    if "wait" in cases:
        run_case("wait", program_wait(), 2000, 2.5)
    if "toggle" in cases:
        run_case("toggle", program_toggle(), 500, 3.0)
        if "offline" in cases:
            a = client.request("run.status", {}, 3.0)
            time.sleep(3.0)
            b = client.request("run.status", {}, 3.0)
            ra = a.get("result", {}) if a and a.get("ok") else {}
            rb = b.get("result", {}) if b and b.get("ok") else {}
            print("[offline] before=%s after(3s)=%s" % (json.dumps(ra), json.dumps(rb)), flush=True)
            ok = (rb.get("faults", 1) == 0 and int(rb.get("runs", 0)) > int(ra.get("runs", 0)))
            results.append(("offline", ok, rb))
            cases.remove("offline")
    if "rtc" in cases:
        run_case("rtc", program_rtc(), 1000, 2.0)
    if "eventonly" in cases:
        # 无事件时应保持 runs 不增长（state=running, faults=0）
        print("[eventonly] installing event-only v4 program (period_ms omitted)", flush=True)
        out, ok = install_run(client, encode_program, program_eventonly(), None, "eventonly")
        if ok:
            print_json("[eventonly] run.status", out["run"])
            a = client.request("run.status", {}, 3.0)
            time.sleep(2.5)
            b = client.request("run.status", {}, 3.0)
            ra = a.get("result", {}) if a and a.get("ok") else {}
            rb = b.get("result", {}) if b and b.get("ok") else {}
            print("[eventonly] before=%s after(2.5s)=%s" % (json.dumps(ra), json.dumps(rb)), flush=True)
            good = (rb.get("state") == "running" and rb.get("faults", 1) == 0 and
                    int(rb.get("runs", 0)) == int(ra.get("runs", -1)) == 0)
            results.append(("eventonly", good, rb))
        else:
            results.append(("eventonly", False, None))
    if "temp" in cases:
        ch = args.ch_temp if args.ch_temp else 1
        run_case("temp", program_temp(ch), 1000, 2.0)

    print("=== summary ===")
    for name, ok, st in results:
        print("%s: %s %s" % (name, "OK" if ok else "FAIL", json.dumps(st) if st else ""))
    return 0 if all(r[1] for r in results) else 1


def main(argv=None):
    ap = argparse.ArgumentParser(description="AXK-RUN v4 product-side HIL acceptance (Issue #8)")
    ap.add_argument("--port", default="COM9")
    ap.add_argument("--baud", type=int, default=115200)
    ap.add_argument("--verbose", action="store_true")
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("status")
    p_rep = sub.add_parser("report")
    p_rep.add_argument("--timeout", type=float, default=4.0)
    sub.add_parser("stress")
    p_acc = sub.add_parser("accept")
    p_acc.add_argument("--encoder", default=None)
    p_acc.add_argument("--cases", default="wait,toggle,offline,rtc,eventonly,temp")
    p_acc.add_argument("--ch-temp", type=int, default=1)
    args = ap.parse_args(argv)

    ser = open_serial(args.port, args.baud)
    client = HostClient(ser, verbose=args.verbose)
    try:
        if args.cmd == "status":
            return cmd_status(client, args)
        if args.cmd == "report":
            return cmd_report(client, args)
        if args.cmd == "stress":
            return cmd_stress(client, args)
        if args.cmd == "accept":
            return cmd_accept(client, args)
    finally:
        try:
            ser.close()
        except Exception:
            pass
    return 0


if __name__ == "__main__":
    sys.exit(main())
