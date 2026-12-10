#!/usr/bin/env python3
"""刷写前释放串口：关闭 Seahi Serial 的 WSL 面板监控。

Seahi Serial 的面板会独占 /dev/ttyUSB* /dev/ttyACM*，导致 make ota / make flash
打不开端口或握手失败。本脚本通过 Seahi 的 MCP HTTP 端点调用 serial_close。

用法：
    python3 tools/serial_release.py [--url URL]

端点来源（按顺序）：
    1) --url
    2) 环境变量 SEAHI_SERIAL_URL
    3) Windows %APPDATA%\\seahi-serial\\mcp-endpoint.json 的 urlStreamable
"""
import argparse
import json
import os
import pathlib
import sys
import urllib.request


def find_endpoint(explicit):
    if explicit:
        return explicit
    env = os.environ.get("SEAHI_SERIAL_URL")
    if env:
        return env

    candidates = []
    appdata = os.environ.get("APPDATA")
    if appdata:
        candidates.append(pathlib.Path(appdata) / "seahi-serial" / "mcp-endpoint.json")
    # WSL 里通过 /mnt/<盘符> 访问 Windows 的 AppData（不一定在 C 盘）
    for drive in pathlib.Path("/mnt").glob("[a-z]"):
        users = drive / "Users"
        if not users.is_dir():
            continue
        try:
            for home in users.iterdir():
                candidates.append(home / "AppData" / "Roaming" / "seahi-serial" / "mcp-endpoint.json")
        except OSError:
            continue

    for path in candidates:
        try:
            if path.is_file():
                cfg = json.loads(path.read_text(encoding="utf-8"))
                url = cfg.get("urlStreamable")
                if url:
                    return url
        except OSError:
            continue
    return None


def rpc(url, session, payload, extra_headers=None):
    data = json.dumps(payload).encode()
    headers = {
        "content-type": "application/json",
        "accept": "application/json, text/event-stream",
    }
    if session:
        headers["mcp-session-id"] = session
    if extra_headers:
        headers.update(extra_headers)

    req = urllib.request.Request(url, data=data, headers=headers, method="POST")
    with urllib.request.urlopen(req, timeout=10) as resp:
        session_id = resp.headers.get("mcp-session-id")
        body = resp.read().decode("utf-8", "replace")
    return session_id, body


def close_pane(url, pane):
    session, _ = rpc(url, None, {
        "jsonrpc": "2.0", "id": 1, "method": "initialize",
        "params": {"protocolVersion": "2024-11-05", "capabilities": {},
                   "clientInfo": {"name": "axk-preflash", "version": "1.0"}},
    })
    _, body = rpc(url, session, {
        "jsonrpc": "2.0", "id": 2, "method": "tools/call",
        "params": {"name": "serial_close", "arguments": {"pane": pane}},
    })
    return body


def main():
    ap = argparse.ArgumentParser(description="关闭 Seahi Serial 面板，释放串口")
    ap.add_argument("--url", help="Seahi MCP 端点（默认自动探测）")
    ap.add_argument("--pane", default="wsl", help="面板名，默认 wsl")
    args = ap.parse_args()

    url = find_endpoint(args.url)
    if not url:
        print("serial_release: 未找到 Seahi 端点，跳过（不阻塞刷写）", file=sys.stderr)
        return 0

    try:
        close_pane(url, args.pane)
    except Exception as exc:  # noqa: BLE001 - 端点不可达不应阻塞刷写
        print(f"serial_release: 关闭面板失败（{exc}），继续", file=sys.stderr)
        return 0

    print(f"serial_release: 已请求关闭面板 {args.pane}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
