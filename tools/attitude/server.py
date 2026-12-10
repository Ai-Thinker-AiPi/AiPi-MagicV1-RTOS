#!/usr/bin/env python3
"""板子姿态本地预览：读串口 #imu 行，通过 SSE 推给浏览器。"""
import argparse
import glob
import json
import os
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import urlsplit

import re
import serial

STATE = {"x": 0.0, "y": 0.0, "z": 0.0, "seq": 0}
# 端口开着但长时间没有任何输出就认为板子卡死；正常启动时 bench 会每 5 s 打一行
IDLE_RESET_S = 30.0
READ_RETRY = 5
LOCK = threading.Lock()
HERE = None


def resolve_port(preferred):
    """把 --port 解析成真实设备路径；preferred 为 auto/空时自动扫描。"""
    if preferred and preferred != "auto":
        return preferred if os.path.exists(preferred) else None
    # by-id 的名字最稳定，拔插后不变
    for pattern in ("/dev/serial/by-id/*", "/dev/ttyACM*", "/dev/ttyUSB*"):
        for path in sorted(glob.glob(pattern)):
            return path
    return None


def open_serial(port, baud):
    """按固定参数打开端口（DTR/RTS 保持不置位，避免一开就复位）。"""
    ser = serial.Serial()
    ser.port = port
    ser.baudrate = baud
    ser.timeout = 1.0
    ser.dtr = False
    ser.rts = False
    ser.open()
    return ser


def pulse_reset(ser):
    """给板子一个确定的 DTR 边沿：卡死在 CDC 写里的固件只有这样才回得来。"""
    ser.dtr = True
    time.sleep(0.15)
    ser.dtr = False


def serial_reader(port, baud):
    """串口读线程：掉线重连 + 静默卡死自动复位。

    两类实测故障：
      1. 拔插 / 被别的进程碰一下：pyserial 抛
         "device reports readiness to read but returned no data"，重开端口即可；
      2. 端口还在、板子已经卡死：一个字都不来，重开也没用，必须 DTR 复位。
    """
    need_reset = False
    last_port = None
    while True:
        real = resolve_port(port)
        if real is None:
            print(f"serial port not found (want {port}), waiting...", flush=True)
            time.sleep(1.0)
            continue
        if real != last_port:
            print(f"serial port: {real}", flush=True)
            last_port = real
        try:
            ser = open_serial(real, baud)
        except Exception as exc:  # noqa: BLE001 - 端口未就绪/被占用
            print(f"serial open failed: {exc}", flush=True)
            time.sleep(1.0)
            continue

        if need_reset:
            try:
                pulse_reset(ser)
                print("serial reset (DTR pulse) to wake a wedged board", flush=True)
                time.sleep(1.5)  # 复位后 USB 侧会短暂读不到东西
            except Exception as exc:  # noqa: BLE001 - 复位失败也继续尝试读
                print(f"serial dtr pulse failed: {exc}", flush=True)

        last_rx = time.monotonic()
        retries = 0
        try:
            while True:
                try:
                    line = ser.readline().decode("utf-8", "ignore").strip()
                except Exception as exc:  # noqa: BLE001 - 复位后的瞬时错误
                    retries += 1
                    if retries > READ_RETRY:
                        raise
                    print(f"serial read retry {retries}: {exc}", flush=True)
                    time.sleep(0.5)
                    continue
                retries = 0
                if line:
                    last_rx = time.monotonic()
                m = re.search(r"#imu\s+(-?\d+)\s+(-?\d+)\s+(-?\d+)", line)
                if m:
                    with LOCK:
                        STATE["x"] = float(m.group(1))
                        STATE["y"] = float(m.group(2))
                        STATE["z"] = float(m.group(3))
                        STATE["seq"] += 1
                elif time.monotonic() - last_rx > IDLE_RESET_S:
                    need_reset = True
                    raise TimeoutError
        except TimeoutError:
            print(f"serial silent {IDLE_RESET_S:.0f}s, pulsing reset", flush=True)
        except Exception as exc:  # noqa: BLE001 - 端口级错误
            print(f"serial lost: {exc}", flush=True)
            need_reset = False
        finally:
            try:
                ser.close()
            except Exception:  # noqa: BLE001 - 关闭失败不影响重连
                pass

        time.sleep(1.0 if need_reset else 2.0)

class Handler(BaseHTTPRequestHandler):
    def do_GET(self):
        path = urlsplit(self.path).path
        if path in ("/", "/index.html"):
            body = open(HERE + "/index.html", "rb").read()
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Cache-Control", "no-store")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        elif path == "/model.glb" or path.startswith("/vendor/"):
            fn = HERE + path
            try:
                body = open(fn, "rb").read()
            except OSError:
                self.send_error(404)
                return
            ctype = "model/gltf-binary" if path.endswith(".glb") else "application/javascript"
            self.send_response(200)
            self.send_header("Content-Type", ctype)
            self.send_header("Cache-Control", "no-store")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        elif path == "/events":
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Cache-Control", "no-cache")
            self.end_headers()
            last = -1
            try:
                while True:
                    with LOCK:
                        seq = STATE["seq"]
                        data = dict(STATE)
                    if seq != last:
                        last = seq
                        self.wfile.write(("data: " + json.dumps(data) + "\n\n").encode())
                        self.wfile.flush()
                    time.sleep(0.03)
            except (BrokenPipeError, ConnectionResetError):
                # 浏览器刷新/关页很正常，别把 traceback 刷满日志
                pass
        elif path == "/favicon.ico":
            self.send_response(204)
            self.end_headers()
        else:
            self.send_error(404)

    def log_message(self, *args):
        pass


def main():
    global HERE
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default="auto",
                    help="串口设备；auto 表示自动扫描 ttyACM*/ttyUSB*/by-id")
    ap.add_argument("--baud", type=int, default=1500000)
    ap.add_argument("--http", type=int, default=8090)
    args = ap.parse_args()
    HERE = os.path.dirname(os.path.abspath(__file__))

    threading.Thread(target=serial_reader, args=(args.port, args.baud), daemon=True).start()
    print(f"http://127.0.0.1:{args.http}  (serial {resolve_port(args.port) or args.port}"
          f" @ {args.baud})", flush=True)
    ThreadingHTTPServer(("127.0.0.1", args.http), Handler).serve_forever()


if __name__ == "__main__":
    main()
