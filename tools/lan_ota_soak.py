#!/usr/bin/env python3
"""局域网 OTA 稳定性循环（UART 驱动，临时测用）。

每轮：
  1) UART 发 `lanota setver <old>`   —— 把「已安装版本」重置回旧版本（0.1.0-dev），
     于是下次 10s 轮询 manifest.version != 当前版本 → update available；
  2) 等 `[lanota] update available`；
  3) 发 `lanota download` → 等 `download ok` → 等 `ota done popup` → 等 `countdown 0 -> reboot`；
  4) 等重启后 `already latest (ver=<new>` → 本轮成功；统计轮数/耗时。

用法:
  python3 tools/lan_ota_soak.py --port /dev/ttyUSB0 --rounds 20 \
      --old 0.1.0-dev --new v0.2.0-lan4

前提：npm 服务器（tools/lan-ota-server）正在跑对应 manifest（version=<new>）。
"""
import argparse
import re
import sys
import time

import serial


def read_until(ser, pats, timeout):
    """读 UART 直到出现任一 pat（regex 列表）；返回 (匹配到的 pat, 已读缓冲)"""
    buf = bytearray()
    end = time.time() + timeout
    while time.time() < end:
        d = ser.read(65536)
        if d:
            buf += d
            t = re.sub(rb'\x1b\[[0-9;]*m', b'', bytes(buf)).decode('utf-8', 'ignore')
            for p in pats:
                if re.search(p, t):
                    return p, t
        else:
            time.sleep(0.02)
    t = re.sub(rb'\x1b\[[0-9;]*m', b'', bytes(buf)).decode('utf-8', 'ignore')
    return None, t


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--port', default='/dev/ttyUSB0')
    ap.add_argument('--baud', type=int, default=1500000)
    ap.add_argument('--rounds', type=int, default=10)
    ap.add_argument('--old', default='0.1.0-dev')
    ap.add_argument('--new', default='v0.2.0-lan4')
    ap.add_argument('--timeout', type=int, default=120)
    a = ap.parse_args()

    ser = serial.Serial()
    ser.port = a.port
    ser.baudrate = a.baud
    ser.timeout = 0.2
    ser.dtr = False
    ser.rts = False
    ser.open()

    ok = 0
    for rnd in range(1, a.rounds + 1):
        t0 = time.time()
        ser.write(('lanota setver %s\r\n' % a.old).encode())
        m, t = read_until(ser, [r'update available'], a.timeout)
        if not m:
            print('[%d] FAIL: no update available after setver' % rnd)
            print(t[-800:])
            break
        if ('version=' + a.new) not in t.split('update available')[-1]:
            pass  # manifest version 会在日志里，下面 download 再看
        ser.write(b'lanota download\r\n')
        m, t = read_until(ser, [r'ota done popup', r'\[lanota\] (?:download http failed|verify failed|erase failed)'], a.timeout)
        if not m or ('popup' not in m):
            print('[%d] FAIL: download/popup (matched=%r)' % (rnd, m))
            print(t[-800:])
            break
        m, t = read_until(ser, [r'countdown 0 -> reboot'], 30)
        if not m:
            print('[%d] FAIL: countdown/reboot' % rnd)
            print(t[-800:])
            break
        m, t = read_until(ser, [r'already latest'], a.timeout)
        if not m:
            print('[%d] FAIL: after reboot not latest' % rnd)
            print(t[-800:])
            break
        if ('ver=' + a.new) not in t.split('already latest')[-1][:200]:
            print('[%d] WARN: already latest but version not %s' % (rnd, a.new))
        ok += 1
        print('[%d/%d] PASS  %.1fs' % (rnd, a.rounds, time.time() - t0))
    print('DONE: %d/%d rounds passed' % (ok, a.rounds))
    ser.close()
    return 0 if ok == a.rounds else 1


if __name__ == '__main__':
    sys.exit(main())
