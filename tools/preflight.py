#!/usr/bin/env python3
"""AiPi-MagicOS 制品自检（configure 期闸门）。

校验 `libs/axk` 里的内核静态库与当前 SDK / 工具链 / ABI 是否匹配。
没有制品时放行（`--allow-absent`），有制品时任何一项不符即失败——
因为这类不匹配的后果不是链接报错，而是上板后才炸（结构体错位、浮点约定、
静态池尺寸不符）。

用法：
    python3 tools/preflight.py --repo-root . --allow-absent \
        --cc <riscv64-unknown-elf-gcc> --expect-cc 14.3.0 \
        --reference-abi os/drivers/lhal/src/pka/libpka_bl618dg_b0.a

退出码：0 = 通过或跳过；1 = 校验失败；2 = 制品缺失且未允许缺席。
"""

import argparse
import hashlib
import os
import re
import shutil
import subprocess
import sys


def run(cmd):
    """执行命令，返回 (returncode, stdout)。"""
    try:
        p = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
        return p.returncode, (p.stdout or "") + (p.stderr or "")
    except (OSError, subprocess.TimeoutExpired):
        return -1, ""


def read_version(path):
    """读取 key=value 形式的制品锁文件，忽略注释与空行。"""
    data = {}
    with open(path, "r", encoding="utf-8") as fh:
        for line in fh:
            line = line.strip()
            if not line or line.startswith("#") or "=" not in line:
                continue
            key, _, value = line.partition("=")
            data[key.strip()] = value.strip()
    return data


def sha256(path):
    """计算文件 sha256。"""
    h = hashlib.sha256()
    with open(path, "rb") as fh:
        for chunk in iter(lambda: fh.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def find_readelf(cc):
    """优先取与编译器同目录的 readelf，其次退回 PATH。"""
    if cc:
        base = os.path.basename(cc).replace("gcc", "readelf")
        cand = os.path.join(os.path.dirname(os.path.abspath(cc)), base)
        if os.path.isfile(cand):
            return cand
    return shutil.which("readelf")


def archive_flags(readelf, archive):
    """收集归档里所有成员的 ELF Flags，返回去重后的集合。"""
    rc, out = run([readelf, "-h", archive])
    if rc != 0:
        return set()
    return {m.group(1).strip() for m in re.finditer(r"^\s*Flags:\s*(.+)$", out, re.M)}


def archive_gcc_versions(readelf, archive):
    """收集归档里所有成员的 GCC 版本号（major.minor[.patch]）。"""
    rc, out = run([readelf, "-p", ".comment", archive])
    if rc != 0:
        return set()
    return {m.group(2) for m in re.finditer(r"GCC:\s*\(([^)]*)\)\s*([\d.]+)", out)}


def sdk_tag(repo_root):
    """读取 SDK 子仓库当前 tag（取不到返回 None）。"""
    rc, out = run(["git", "-C", os.path.join(repo_root, "os"),
                   "describe", "--tags", "--always"])
    return out.strip() if rc == 0 and out.strip() else None


def main():
    ap = argparse.ArgumentParser(description="AiPi-MagicOS 制品自检")
    ap.add_argument("--repo-root", default=".")
    ap.add_argument("--allow-absent", action="store_true",
                    help="libs/axk 为空时放行（骨架阶段用）")
    ap.add_argument("--cc", default="", help="当前工程使用的编译器全路径")
    ap.add_argument("--expect-cc", default="", help="期望的 GCC 版本（major.minor）")
    ap.add_argument("--reference-abi", default="",
                    help="SDK 自带的、与本目标同 ABI 的参考静态库")
    args = ap.parse_args()

    root = os.path.abspath(args.repo_root)
    lib_dir = os.path.join(root, "libs", "axk", "lib")
    ver_file = os.path.join(root, "libs", "axk", "VERSION")
    archives = sorted(f for f in os.listdir(lib_dir) if f.endswith(".a")) \
        if os.path.isdir(lib_dir) else []

    if not archives:
        msg = "[preflight] libs/axk/lib 下没有 .a：跳过内核制品校验"
        if args.allow_absent:
            print(msg + "（骨架阶段）")
            return 0
        print(msg + "，但当前未允许缺席")
        print("           按 docs/integration.md 放入制品，或加 --allow-absent")
        return 2

    failures = []

    def report(ok, name, detail):
        print("[preflight] %-5s %-18s %s" % ("OK" if ok else "FAIL", name, detail))
        if not ok:
            failures.append(name)

    # 1) 制品锁必须存在
    if not os.path.isfile(ver_file):
        print("[preflight] FAIL  VERSION             缺 libs/axk/VERSION（模板见 libs/axk/VERSION.example）")
        return 1
    ver = read_version(ver_file)

    # 2) 每个 .a 的 sha256 必须与锁文件一致
    for name in archives:
        path = os.path.join(lib_dir, name)
        key = name[:-2].replace("-", "_") + "_sha256"
        expect = ver.get(key) or ver.get("lib_sha256")
        if not expect:
            report(False, "sha256", "%s 在 VERSION 里没有对应的 %s" % (name, key))
            continue
        actual = sha256(path)
        report(actual == expect, "sha256", "%s %s" % (name, actual[:16] + "..."))

    # 3) SDK 版本必须与产品仓钉的子仓库一致
    tag = sdk_tag(root)
    want_sdk = ver.get("sdk", "")
    if not tag:
        report(True, "sdk", "取不到 SDK tag（跳过）；锁文件记 %s" % (want_sdk or "未填"))
    else:
        ok = bool(want_sdk) and tag.lstrip("v").startswith(want_sdk.lstrip("v").split("-")[0])
        report(ok, "sdk", "锁文件 %s / 子仓库 %s" % (want_sdk or "未填", tag))

    # 4) ABI：归档内部必须自洽，且与 SDK 自带参考库一致
    readelf = find_readelf(args.cc)
    if not readelf:
        report(False, "abi", "找不到 readelf，无法校验")
    else:
        for name in archives:
            path = os.path.join(lib_dir, name)
            flags = archive_flags(readelf, path)
            if len(flags) != 1:
                report(False, "abi", "%s 内部 ABI 不一致：%s" % (name, sorted(flags) or "读不出"))
                continue
            got = flags.pop()
            report(True, "abi", "%s %s" % (name, got))
            ref = args.reference_abi
            if ref and os.path.isfile(ref):
                ref_flags = archive_flags(readelf, ref)
                if len(ref_flags) == 1:
                    same = ref_flags.pop() == got
                    report(same, "abi-ref", "参考 %s：%s" % (os.path.basename(ref), got if same else "不一致"))

    # 5) 编译器版本必须与当前工具链一致（比 major.minor）
    if args.expect_cc:
        want = ".".join(args.expect_cc.split(".")[:2])
        for name in archives:
            got = archive_gcc_versions(readelf, os.path.join(lib_dir, name))
            if not got:
                report(False, "compiler", "%s 无 .comment，无法判定编译器" % name)
                continue
            minors = {".".join(v.split(".")[:2]) for v in got}
            ok = (minors == {want})
            report(ok, "compiler", "%s 制品 %s / 当前 %s" % (name, ",".join(sorted(minors)), want))

    print("")
    if failures:
        print("[preflight] 未通过：%s" % ", ".join(failures))
        print("            修复方式见 docs/integration.md「制品分发与同步」")
        return 1
    print("[preflight] 通过：制品与 SDK / 工具链 / ABI 一致")
    return 0


if __name__ == "__main__":
    sys.exit(main())
