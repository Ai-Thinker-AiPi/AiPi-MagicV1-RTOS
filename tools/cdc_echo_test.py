#!/usr/bin/env python3
"""USB-CDC 回环测试：向 CDC 端口发 N 字节并核对回读（M2a 验收用）。

用法：python3 tools/cdc_echo_test.py COM9 102400   # Windows；Linux 用 /dev/ttyACM0
前提：设备侧已执行 usbcdc echo on
"""
import serial, sys, threading, time, binascii

PORT = sys.argv[1] if len(sys.argv) > 1 else 'COM9'
N = int(sys.argv[2]) if len(sys.argv) > 2 else 100 * 1024
data = bytes((i * 37 + 11) & 0xFF for i in range(N))
rx = bytearray()
err = []
done = threading.Event()

def reader(s):
    try:
        while len(rx) < N:
            c = s.read(4096)
            if c:
                rx.extend(c)
            elif done.is_set() and len(rx) < N:
                # 再等一小会儿
                time.sleep(0.05)
                c = s.read(4096)
                if not c:
                    break
    except Exception as e:
        err.append(str(e))

def main():
    s = serial.Serial(PORT, 115200, timeout=0.2)
    s.dtr = True
    s.rts = True
    time.sleep(0.3)
    s.reset_input_buffer()
    t = threading.Thread(target=reader, args=(s,), daemon=True)
    t.start()
    t0 = time.time()
    sent = 0
    while sent < N:
        chunk = data[sent:sent + 1024]
        n = s.write(chunk)
        s.flush()
        sent += len(chunk)
        time.sleep(0.001)
    done.set()
    deadline = time.time() + 10
    while len(rx) < N and time.time() < deadline:
        time.sleep(0.05)
    dt = time.time() - t0
    ok = (bytes(rx) == data)
    print(f"port={PORT} sent={N} recv={len(rx)} match={ok} elapsed={dt:.2f}s "
          f"rate={N/1024/dt:.0f}KB/s err={err}")
    if not ok:
        for i in range(min(len(rx), N)):
            if rx[i] != data[i]:
                print("first diff at", i, hex(data[i]), hex(rx[i]))
                break
    s.close()
    return 0 if ok else 1

sys.exit(main())
