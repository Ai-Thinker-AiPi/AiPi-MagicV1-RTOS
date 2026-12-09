#!/usr/bin/env python3
"""板子姿态本地预览：读串口 #imu 行，通过 SSE 推给浏览器。"""
import argparse
import json
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

import re
import serial

STATE = {"x": 0.0, "y": 0.0, "z": 0.0, "seq": 0}
LOCK = threading.Lock()
HERE = None


def serial_reader(port, baud):
    ser = serial.Serial()
    ser.port = port
    ser.baudrate = baud
    ser.timeout = 1.0
    ser.dtr = False
    ser.rts = False
    ser.open()
    while True:
        line = ser.readline().decode("utf-8", "ignore").strip()
        m = re.search(r"#imu\s+(-?\d+)\s+(-?\d+)\s+(-?\d+)", line)
        if m:
            with LOCK:
                STATE["x"] = float(m.group(1))
                STATE["y"] = float(m.group(2))
                STATE["z"] = float(m.group(3))
                STATE["seq"] += 1


class Handler(BaseHTTPRequestHandler):
    def do_GET(self):
        if self.path in ("/", "/index.html"):
            body = open(HERE + "/index.html", "rb").read()
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Cache-Control", "no-store")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        elif self.path == "/model.glb" or self.path.startswith("/vendor/"):
            fn = HERE + self.path
            try:
                body = open(fn, "rb").read()
            except OSError:
                self.send_error(404)
                return
            ctype = "model/gltf-binary" if self.path.endswith(".glb") else "application/javascript"
            self.send_response(200)
            self.send_header("Content-Type", ctype)
            self.send_header("Cache-Control", "no-store")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        elif self.path == "/events":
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
    HERE = __file__.rsplit("/", 1)[0]

    threading.Thread(target=serial_reader, args=(args.port, args.baud), daemon=True).start()
    print(f"http://127.0.0.1:{args.http}  (serial {args.port} @ {args.baud})", flush=True)
    ThreadingHTTPServer(("127.0.0.1", args.http), Handler).serve_forever()


if __name__ == "__main__":
    main()
