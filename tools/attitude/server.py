#!/usr/bin/env python3
"""板子姿态本地预览：读串口 #imu 行，通过 SSE 推给浏览器。"""
import argparse
import json
import os
import threading
import time
from urllib.parse import urlsplit
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

import re
import serial

STATE = {"x": 0.0, "y": 0.0, "z": 0.0, "seq": 0}
LOCK = threading.Lock()
HERE = None


def serial_reader(port, baud):
    """串口读线程：打不开就等一会重试，读到一半断了也重连。

    实测：设备复位或被别的进程碰一下，pyserial 会抛
    "device reports readiness to read but returned no data"，
    此时必须重开端口，否则页面会永远停在最后一帧。
    """
    while True:
        try:
            ser = serial.Serial()
            ser.port = port
            ser.baudrate = baud
            ser.timeout = 1.0
            ser.dtr = False
            ser.rts = False
            ser.open()
        except Exception as exc:  # noqa: BLE001 - 端口未就绪/被占用
            print(f"serial open failed: {exc}", flush=True)
            time.sleep(1.0)
            continue

        try:
            while True:
                line = ser.readline().decode("utf-8", "ignore").strip()
                m = re.search(r"#imu\s+(-?\d+)\s+(-?\d+)\s+(-?\d+)", line)
                if m:
                    with LOCK:
                        STATE["x"] = float(m.group(1))
                        STATE["y"] = float(m.group(2))
                        STATE["z"] = float(m.group(3))
                        STATE["seq"] += 1
        except Exception as exc:  # noqa: BLE001 - 拔插/复位后重连
            print(f"serial lost: {exc}", flush=True)
            time.sleep(0.5)
        finally:
            try:
                ser.close()
            except Exception:  # noqa: BLE001 - 关闭失败不影响重连
                pass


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
            while True:
                with LOCK:
                    seq = STATE["seq"]
                    data = dict(STATE)
                if seq != last:
                    last = seq
                    self.wfile.write(("data: " + json.dumps(data) + "\n\n").encode())
                    self.wfile.flush()
                time.sleep(0.03)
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
    ap.add_argument("--port", default="/dev/ttyACM0")
    ap.add_argument("--baud", type=int, default=2000000)
    ap.add_argument("--http", type=int, default=8090)
    args = ap.parse_args()
    HERE = os.path.dirname(os.path.abspath(__file__))

    threading.Thread(target=serial_reader, args=(args.port, args.baud), daemon=True).start()
    print(f"http://127.0.0.1:{args.http}  (serial {args.port} @ {args.baud})", flush=True)
    ThreadingHTTPServer(("127.0.0.1", args.http), Handler).serve_forever()


if __name__ == "__main__":
    main()
