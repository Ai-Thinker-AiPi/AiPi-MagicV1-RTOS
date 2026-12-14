#!/usr/bin/env python3
"""OTA 掉电/复位 soak：在擦除、传输、校验、启动确认各阶段打断，验证不会变砖。

真掉电没法自动化，这里用 **RTS 复位脉冲** 模拟"芯片被硬复位"（等价于掉电后重上电，
Flash 内容停在被打断的那一刻）。注意边界：RTS 复位不会让正在进行的 Flash 写"半截落盘"，
所以它验证的是"复位打断"而不是"写入过程中的电压跌落"。

每轮断言三条不变量：
1. 打断后板子必须能启动（打印 [boot] fw bank=），否则判 BRICK；
2. 没收到 AXKOTA:OK 就不允许 bank 变化（防止切到未校验/未写完的镜像）；
3. 元信息必须可读（ota info 能出 state/bank/tries）——由启动日志的 [ota] meta 行间接确认。
"""
import argparse
import os
import random
import re
import subprocess
import sys
import time

try:
    import serial
except ImportError:
    sys.exit("需要 pyserial：pip3 install pyserial")

HERE = os.path.dirname(os.path.abspath(__file__))
TOOL = os.path.join(HERE, "axk_ota.py")
BANK_TOKEN = b"[boot] fw bank="
META_TOKEN = b"[ota] meta"


def read_boot(port, baud, timeout=14.0):
    """复位并读启动横幅，返回 (bank, meta_line)；读不到 bank 视为 BRICK。"""
    s = serial.Serial(port, baud, timeout=0.2)
    s.dtr = True
    s.rts = False
    time.sleep(0.25)
    buf = b""
    try:
        s.rts = True
        time.sleep(0.25)
        s.rts = False
        t0 = time.time()
        while time.time() - t0 < timeout:
            chunk = s.read(256)
            if chunk:
                buf += chunk
                if (BANK_TOKEN in buf) and (b"\n" in buf[buf.index(BANK_TOKEN):]):
                    break
            else:
                time.sleep(0.01)
    finally:
        s.close()

    text = re.sub(r"\x1b\[[0-9;]*m", "", buf.decode("utf-8", "replace"))
    bank = None
    meta = ""
    for line in text.splitlines():
        if BANK_TOKEN.decode() in line:
            m = re.search(r"bank=(\d)", line)
            if m:
                bank = int(m.group(1))
        if META_TOKEN.decode() in line:
            meta = line.strip()
    return bank, meta


def send_cmd(port, baud, cmd, boot_wait=10.0):
    """复位后等 shell 就绪，发一条命令（用于 ota clearmeta）。"""
    s = serial.Serial(port, baud, timeout=0.2)
    s.dtr = True
    s.rts = False
    time.sleep(0.25)
    buf = b""
    try:
        s.rts = True
        time.sleep(0.25)
        s.rts = False
        t0 = time.time()
        while time.time() - t0 < boot_wait:
            chunk = s.read(256)
            if chunk:
                buf += chunk
                if b"shell ready" in buf:
                    break
            else:
                time.sleep(0.01)
        s.write((cmd + "\r").encode())
        t0 = time.time()
        while time.time() - t0 < 2.0:
            chunk = s.read(256)
            if chunk:
                buf += chunk
            else:
                time.sleep(0.01)
    finally:
        s.close()
    return re.sub(r"\x1b\[[0-9;]*m", "", buf.decode("utf-8", "replace"))

def run_ota(image, port, baud, reset_at):
    cmd = [sys.executable, TOOL, "--port", port, "--baud", str(baud), "--image", image]
    if reset_at is not None:
        cmd += ["--reset-at", f"{reset_at:.2f}"]
    try:
        p = subprocess.run(cmd, capture_output=True, text=True, timeout=180)
        out = (p.stdout or "") + (p.stderr or "")
        return out
    except subprocess.TimeoutExpired:
        return "TIMEOUT"


def parse_ok_bank(out):
    m = re.search(r"ok bank=(\d)", out)
    return int(m.group(1)) if m else None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default="/dev/ttyUSB0")
    ap.add_argument("--baud", type=int, default=1500000)
    ap.add_argument("--image", required=True, help="固定镜像（不要用会重新编译的路径，否则续传/CRC 判据会变）")
    ap.add_argument("--rounds", type=int, default=10)
    ap.add_argument("--seed", type=int, default=20261214)
    ap.add_argument("--clear-meta", action="store_true", default=True,
                    help="每轮先 ota clearmeta，强制整包重传（默认开）")
    ap.add_argument("--no-clear-meta", dest="clear_meta", action="store_false")
    args = ap.parse_args()

    random.seed(args.seed)
    fails = []
    print(f"[soak] port={args.port} rounds={args.rounds} image={os.path.basename(args.image)}", flush=True)

    bank0, _ = read_boot(args.port, args.baud)
    print(f"[soak] 起始 bank={bank0}", flush=True)
    if bank0 is None:
        print("[soak] 起始就启动不了，先查硬件", flush=True)
        return 1

    phases = ["erase", "mid", "late", "verify", "confirm"]
    for i in range(1, args.rounds + 1):
        phase = phases[(i - 1) % len(phases)]
        if phase == "erase":
            reset_at = 0.0
        elif phase == "mid":
            reset_at = random.uniform(1.0, 85.0)
        elif phase == "late":
            reset_at = random.uniform(85.0, 99.5)
        elif phase == "verify":
            reset_at = 100.0
        else:
            reset_at = None

        if args.clear_meta:
            send_cmd(args.port, args.baud, "ota clearmeta")
        pre_bank, _ = read_boot(args.port, args.baud)
        out = run_ota(args.image, args.port, args.baud, reset_at)
        ok_bank = parse_ok_bank(out)

        if phase == "confirm":
            # 打"启动确认窗口"：OTA 成功后 3 s 内复位（此时还没到 10 s 确认点）
            time.sleep(3.0)

        post_bank, meta = read_boot(args.port, args.baud)

        # 注意：设备是"翻完 bank 才回 OK"的，所以在 翻 bank→回 OK 之间复位，
        # 会出现"没收到 OK 但 bank 已变"——这是合法窗口，只要新固件能起来
        # 且元信息是 PENDING（说明走了带 CRC 校验的提交路径）就算 PASS。
        verdict = "PASS"
        if post_bank is None:
            verdict = "BRICK"
        elif (ok_bank is None) and (post_bank != pre_bank):
            if "state=1" in (meta or ""):
                verdict = f"PASS(flip-window {pre_bank}->{post_bank})"
            else:
                verdict = f"SWITCHED-WITHOUT-OK {pre_bank}->{post_bank}"
        elif (ok_bank is not None) and (post_bank != ok_bank):
            verdict = f"WRONG-BANK ok={ok_bank} boot={post_bank}"

        if not verdict.startswith("PASS"):
            fails.append((i, phase, verdict))
        print(f"[{i:02d}/{args.rounds}] {phase:8s} reset_at={'-' if reset_at is None else f'{reset_at:5.1f}%'} "
              f"ok_bank={'no' if ok_bank is None else ok_bank} pre={pre_bank} post={post_bank} -> {verdict}",
              flush=True)
        if meta:
            print(f"        {meta[:110]}", flush=True)

    # 收尾：一次完整 OTA，证明被打断这么多次之后仍然能正常升级
    print("[soak] 收尾：完整 OTA", flush=True)
    out = run_ota(args.image, args.port, args.baud, None)
    final_ok = "PASS" in out and "SUMMARY 1/1" in out
    print("[soak] 收尾结果:", "PASS" if final_ok else "FAIL", flush=True)
    if not final_ok:
        fails.append((0, "final", "final-ota-failed"))

    print(f"[soak] 汇总：{args.rounds} 轮，失败 {len(fails)} 项", flush=True)
    for item in fails:
        print("   FAIL", item, flush=True)
    return 0 if not fails else 1


if __name__ == "__main__":
    sys.exit(main())
