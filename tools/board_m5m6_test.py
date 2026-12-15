#!/usr/bin/env python3
"""M5/M6 上板测试（A1–C3 掉电保存、D1 console 内建命令、D2–D5/E1–E5 设备 selftest）。

在 WSL 里通过 CH340 /dev/ttyUSB0 执行；用例与期望来自制品 docs/board-test-m5-m6.md。
用法：python3 tools/board_m5m6_test.py [--port /dev/ttyUSB0]
"""
import argparse
import re
import sys
import time
from pathlib import Path

import serial

ANSI = re.compile(r"\x1b\[[0-9;]*[A-Za-z]")
RESULTS = []


def check(case, ok, detail=""):
    RESULTS.append((case, bool(ok), detail))
    print(("PASS" if ok else "FAIL"), case, str(detail)[:160], flush=True)


class Dev:
    def __init__(self, port):
        self.s = serial.Serial(port, 1500000, timeout=0.05)
        self.s.dtr = True
        self.s.rts = False
        time.sleep(0.2)

    def reset(self):
        self.s.reset_input_buffer()
        self.s.rts = True
        time.sleep(0.25)
        self.s.rts = False
        t0 = time.time()
        buf = ""
        while time.time() - t0 < 25:
            c = self.s.read(8192)
            if c:
                buf += c.decode("utf-8", "replace")
                if "bouffalolab />" in buf:
                    break
            time.sleep(0.03)
        return ANSI.sub("", buf)

    def cmd(self, text, wait=1.5):
        self.s.reset_input_buffer()
        self.s.write((text + "\r").encode())
        t0 = time.time()
        b = ""
        while time.time() - t0 < wait:
            c = self.s.read(8192)
            if c:
                b += c.decode("utf-8", "replace")
            time.sleep(0.01)
        return ANSI.sub("", b)

    def close(self):
        self.s.close()


def parse(txt):
    out = {}
    m = re.search(r"\[I\] param ([^\n]+)", txt)
    if m:
        out["param"] = m.group(1).strip()
    m = re.search(r"\[I\] state ([^\n]+)", txt)
    if m:
        out["state"] = m.group(1).strip()
    m = re.search(r"\[I\] key=1 len=2 value=([0-9A-F]+)", txt)
    if m:
        out["k1"] = m.group(1)
    m = re.search(r"\[I\] key=2 len=4 value=([0-9A-F]+)", txt)
    if m:
        out["k2"] = m.group(1)
    m = re.search(r"flash writes=(\d+) erases=(\d+)", txt)
    if m:
        out["flash"] = (int(m.group(1)), int(m.group(2)))
    return out


def run(port):
    d = Dev(port)
    d.reset()
    d.cmd("m5 wipe", 2.0)
    d.reset()  # C3：擦空后冷启动（RTS 复位）再看默认值
    f = parse(d.cmd("m5 status", 1.3))
    check("C3", f.get("param") == "source=0 seq=0 degraded=0"
          and f.get("state") == "phase=idle last_diag=0 boot_ok=0 source=0 seq=0 degraded=0"
          and f.get("k1") == "0000" and f.get("k2") == "00000000", f)

    o = d.cmd("m5 state idle", 1.0)
    check("B3-idle-idle", "m5 state idle -> FAIL" in o)

    o = d.cmd("m5 set 1 AABB", 1.0)
    f = parse(d.cmd("m5 status", 1.2))
    check("A1-ram", ("m5 set key=1 -> OK" in o) and f.get("k1") == "AABB"
          and f.get("param") == "source=0 seq=0 degraded=0", f)
    d.reset()
    f = parse(d.cmd("m5 status", 1.4))
    check("A1-reboot", f.get("k1") == "0000" and f.get("param") == "source=0 seq=0 degraded=0", f)

    d.cmd("m5 set 1 AABB", 1.0)
    d.cmd("m5 commit", 1.4)
    f = parse(d.cmd("m5 status", 1.2))
    check("A2-commit", f.get("param") == "source=1 seq=1 degraded=0" and f.get("k1") == "AABB", f)
    d.reset()
    f = parse(d.cmd("m5 status", 1.4))
    check("A2-reboot", f.get("param") == "source=1 seq=1 degraded=0" and f.get("k1") == "AABB", f)

    d.cmd("m5 set 2 10203040", 1.0)
    d.cmd("m5 commit", 1.4)
    f = parse(d.cmd("m5 status", 1.2))
    check("A3-commit", f.get("param") == "source=2 seq=2 degraded=0" and f.get("k2") == "10203040", f)
    d.reset()
    f = parse(d.cmd("m5 status", 1.4))
    check("A3-reboot", f.get("param") == "source=2 seq=2 degraded=0"
          and f.get("k1") == "AABB" and f.get("k2") == "10203040", f)

    d.cmd("m5 set 1 AABB", 1.0)
    before = parse(d.cmd("m5 status", 1.2)).get("flash")
    d.cmd("m5 commit", 1.4)
    f = parse(d.cmd("m5 status", 1.2))
    check("A4-no-write", f.get("param") == "source=2 seq=2 degraded=0"
          and f.get("flash") == before, f)

    d.cmd("m5 state run", 1.0)
    d.cmd("m5 bootok 7", 1.0)
    d.cmd("m5 scommit", 1.4)
    f = parse(d.cmd("m5 status", 1.2))
    check("B1-commit", f.get("state") == "phase=run last_diag=0 boot_ok=7 source=1 seq=1 degraded=0", f)
    d.reset()
    f = parse(d.cmd("m5 status", 1.4))
    check("B1-reboot", f.get("state") == "phase=run last_diag=0 boot_ok=7 source=1 seq=1 degraded=0", f)

    d.cmd("m5 state fault 4", 1.0)
    d.cmd("m5 bootok 8", 1.0)
    d.cmd("m5 scommit", 1.4)
    f = parse(d.cmd("m5 status", 1.2))
    check("B2-commit", f.get("state") == "phase=fault last_diag=4 boot_ok=8 source=2 seq=2 degraded=0", f)
    d.reset()
    f = parse(d.cmd("m5 status", 1.4))
    check("B2-reboot", f.get("state") == "phase=fault last_diag=4 boot_ok=8 source=2 seq=2 degraded=0", f)

    o = d.cmd("m5 state run", 1.0)
    before = parse(d.cmd("m5 status", 1.2)).get("flash")
    d.cmd("m5 scommit", 1.2)
    f = parse(d.cmd("m5 status", 1.2))
    check("B3-fault-run", ("m5 state run -> FAIL" in o)
          and f.get("state") == "phase=fault last_diag=4 boot_ok=8 source=2 seq=2 degraded=0"
          and f.get("flash") == before, f)

    d.cmd("m5 state idle", 1.0)
    f = parse(d.cmd("m5 status", 1.2))
    ok_ram = f.get("state", "").startswith("phase=idle")
    d.reset()
    f = parse(d.cmd("m5 status", 1.4))
    check("B4-uncommitted-lost", ok_ram
          and f.get("state") == "phase=fault last_diag=4 boot_ok=8 source=2 seq=2 degraded=0", f)

    o1 = d.cmd("m5 flip p 1", 1.0)
    o2 = d.cmd("m5 flip s 1", 1.0)
    d.reset()
    f = parse(d.cmd("m5 status", 1.5))
    c1 = (f.get("param") == "source=1 seq=1 degraded=1" and f.get("k1") == "AABB"
          and f.get("k2") == "00000000"
          and f.get("state") == "phase=run last_diag=0 boot_ok=7 source=1 seq=1 degraded=1")
    check("C1-fallback", ("-> OK" in o1) and ("-> OK" in o2) and c1, f)
    d.cmd("m5 set 1 CCDD", 1.0)
    d.cmd("m5 commit", 1.4)
    d.cmd("m5 bootok 9", 1.0)
    d.cmd("m5 scommit", 1.4)
    f = parse(d.cmd("m5 status", 1.2))
    check("C1-repair-commit", f.get("param", "").endswith("degraded=0")
          and f.get("state", "").endswith("degraded=0") and f.get("k1") == "CCDD", f)

    for c in ("m5 flip p 0", "m5 flip p 1", "m5 flip s 0", "m5 flip s 1"):
        d.cmd(c, 1.0)
    d.reset()
    f = parse(d.cmd("m5 status", 1.5))
    c2 = (f.get("param") == "source=0 seq=0 degraded=1" and f.get("k1") == "0000"
          and f.get("k2") == "00000000"
          and f.get("state") == "phase=idle last_diag=0 boot_ok=0 source=0 seq=0 degraded=1")
    check("C2-both-bad", c2, f)

    def con_hex(cmdtext):
        o = d.cmd("m6 run " + cmdtext, 2.0)
        m = re.search(r"\[m6\] hex=([0-9A-F]+)", o)
        if not m:
            return None
        return bytes.fromhex(m.group(1)).decode("utf-8", "replace")

    h = con_hex("help")
    check("D1-help", h == "built-in: help state param slot diag link\n"
          "custom: logdump setp commitp setstate\n", repr(h))
    h = con_hex("state")
    check("D1-state", h is not None and re.fullmatch(
        r"state phase=(idle|run|fault) last_diag=\d+ boot_ok=\d+ source=[012] seq=\d+"
        r" degraded=[01]\n", h) is not None, repr(h))
    h = con_hex("param")
    check("D1-param", h is not None and re.fullmatch(
        r"param source=[012] seq=\d+ degraded=[01]\nkey=1 len=2 value=[0-9A-F]{4}\n"
        r"key=2 len=4 value=[0-9A-F]{8}\n", h) is not None, repr(h))
    h = con_hex("slot")
    check("D1-slot", h is not None and re.fullmatch(
        r"slot active=(none|[01])\nslot idx=0 state=[0-3] seq=\d+ tries=\d+\n"
        r"slot idx=1 state=[0-3] seq=\d+ tries=\d+\n", h) is not None, repr(h))
    h = con_hex("diag")
    check("D1-diag", h is not None and re.fullmatch(
        r"diag uptime_ms=\d+ heartbeats=\d+ misses=\d+ check_runs=\d+ check_fails=\d+"
        r" faults=\d+ last_fault=\d+ healthy=[01]\n", h) is not None, repr(h))
    h = con_hex("link")
    check("D1-link", h is not None and re.fullmatch(
        r"link rx_bytes=\d+ rx_blocks=\d+ rx_eot=\d+ rx_crc_err=\d+ rx_blk_err=\d+"
        r" rx_desync_bytes=\d+ rx_short_events=\d+\nlink tx_blocks=\d+ tx_bytes=\d+"
        r" tx_partial=\d+ tx_err=\d+ tx_xfers=\d+ rx_xfers_ok=\d+ rx_xfers_bad=\d+"
        r" rx_xfer_gaps=\d+\n", h) is not None, repr(h))

    o = d.cmd("m6 selftest", 8.0)
    fails = re.findall(r"\[m6\] (\S+) FAIL", o)
    m = re.search(r"\[m6\] selftest pass=(\d+) fail=(\d+)", o)
    check("D2-D5/E1-E5", (m is not None) and (m.group(2) == "0") and (int(m.group(1)) >= 21),
          (m.group(0) if m else "no summary") + " fails=" + ",".join(fails))
    d.close()
    passed = sum(1 for _, ok, _ in RESULTS if ok)
    print("SUMMARY pass=%d fail=%d" % (passed, len(RESULTS) - passed))
    return 0 if passed == len(RESULTS) else 1


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default="/dev/ttyUSB0")
    args = ap.parse_args()
    if not Path(args.port).exists():
        sys.exit("port not found: " + args.port)
    return run(args.port)


if __name__ == "__main__":
    sys.exit(main())
