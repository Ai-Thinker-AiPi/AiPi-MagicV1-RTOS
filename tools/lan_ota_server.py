#!/usr/bin/env python3
"""临时局域网 OTA 测试服务器（PC 上跑）。

- GET /ota/latest  -> 200 JSON manifest（或 --no-update 时 204）
- GET /ota/fw.bin  -> 固件镜像（供设备 HTTP GET 下载）

用法: python tools/lan_ota_server.py --host 0.0.0.0 --port 8770 \
        --image build/build_out/AiPi-MagicV1_bl618dg_ap.bin \
        --version v0.2.0-test --build lan-test-1 --base http://192.168.16.8:8770

设备端唯一配置点: app/ota/axk_lan_ota.h 的 AXK_LAN_OTA_BASE_URL。
"""
import argparse
import json
import os
import zlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="0.0.0.0")
    ap.add_argument("--port", type=int, default=8770)
    ap.add_argument("--image", required=True)
    ap.add_argument("--version", default="v0.2.0-test")
    ap.add_argument("--build", default="lan-test-1")
    ap.add_argument("--notes", default="临时局域网 OTA 测试\n修复若干问题")
    ap.add_argument("--base", default="http://192.168.16.8:8770")
    ap.add_argument("--no-update", action="store_true")
    args = ap.parse_args()

    with open(args.image, "rb") as f:
        img = f.read()
    crc = zlib.crc32(img) & 0xFFFFFFFF
    manifest = {
        "version": args.version,
        "build": args.build,
        "size": len(img),
        "crc32": crc,
        "url": args.base.rstrip("/") + "/ota/fw.bin",
        "notes": args.notes,
    }
    print("image=%s size=%d crc32=%08x" % (args.image, len(img), crc), flush=True)
    print("manifest=" + json.dumps(manifest, ensure_ascii=False), flush=True)

    class H(BaseHTTPRequestHandler):
        def log_message(self, fmt, *a):
            print("[srv] " + (fmt % a), flush=True)

        def do_GET(self):
            if self.path == "/ota/latest":
                if args.no_update:
                    self.send_response(204)
                    self.send_header("Content-Length", "0")
                    self.end_headers()
                    return
                body = json.dumps(manifest, ensure_ascii=False).encode("utf-8")
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
            elif self.path == "/ota/fw.bin":
                self.send_response(200)
                self.send_header("Content-Type", "application/octet-stream")
                self.send_header("Content-Length", str(len(img)))
                self.end_headers()
                try:
                    self.wfile.write(img)
                except Exception as e:
                    print("[srv] send aborted: %s" % e, flush=True)
            else:
                self.send_error(404)

    srv = ThreadingHTTPServer((args.host, args.port), H)
    print("listening on %s:%d" % (args.host, args.port), flush=True)
    srv.serve_forever()


if __name__ == "__main__":
    main()
