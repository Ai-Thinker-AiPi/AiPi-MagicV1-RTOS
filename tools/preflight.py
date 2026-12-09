#!/usr/bin/env python3
"""AiPi-OS 制品闸门（configure 期自检）。

校验 `libs/aipi-os/` 里的内核制品与当前 SDK / 工具链 / ABI 是否匹配。
没有制品时放行（`--allow-absent`），有制品时任何一项不符即失败——
这类不匹配不会在链接期报错，只会在上板后表现为结构体错位或浮点算错。

制品契约由内核仓 `tools/make_release.py` 定义：
  libs/aipi-os/
  ├─ include/axk/**            头文件
  ├─ lib/libaxk_core.a         静态库
  ├─ config/axk_config.h       冻结的端口配置（OPQ 尺寸 / 任务数 / 队列数）
  ├─ SYMBOLS.md                符号清单（导出 + 未定义）
  ├─ VERSION                   版本行（人读）
  ├─ MANIFEST.json             逐文件 SHA256 + tag/commit/sdk（机读，权威）
  └─ LICENSE

用法：
    python3 tools/preflight.py --repo-root . --allow-absent \
        --cc <riscv64-unknown-elf-gcc> --expect-cc 14.3.0 \
        --reference-abi os/drivers/lhal/src/pka/libpka_bl618dg_b0.a

退出码：0 = 通过或跳过；1 = 校验失败；2 = 制品缺失且未允许缺席。
"""

import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys


def run(cmd):
    """执行命令，返回 (returncode, stdout+stderr)。"""
    try:
        p = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
        return p.returncode, (p.stdout or "") + (p.stderr or "")
    except (OSError, subprocess.TimeoutExpired):
        return -1, ""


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
    """收集归档里所有成员的 GCC 版本号。"""
    rc, out = run([readelf, "-p", ".comment", archive])
    if rc != 0:
        return set()
    return {m.group(2) for m in re.finditer(r"GCC:\s*\(([^)]*)\)\s*([\d.]+)", out)}


def sdk_tag(repo_root):
    """读取 SDK 子仓库当前 tag，取不到返回 None。"""
    rc, out = run(["git", "-C", os.path.join(repo_root, "os"),
                   "describe", "--tags", "--always"])
    return out.strip() if rc == 0 and out.strip() else None


def main():
    ap = argparse.ArgumentParser(description="AiPi-OS 制品闸门")
    ap.add_argument("--repo-root", default=".")
    ap.add_argument("--allow-absent", action="store_true",
                    help="libs/aipi-os 为空时放行（骨架阶段用）")
    ap.add_argument("--cc", default="", help="当前工程使用的编译器全路径")
    ap.add_argument("--expect-cc", default="", help="期望的 GCC 版本（major.minor）")
    ap.add_argument("--reference-abi", default="",
                    help="SDK 自带的、与本目标同 ABI 的参考静态库")
    args = ap.parse_args()

    root = os.path.abspath(args.repo_root)
    axk_dir = os.path.join(root, "libs", "aipi-os")
    lib_dir = os.path.join(axk_dir, "lib")
    archives = sorted(f for f in os.listdir(lib_dir) if f.endswith(".a")) \
        if os.path.isdir(lib_dir) else []

    if not archives:
        msg = "[preflight] libs/aipi-os/lib 下没有 .a：跳过 AiPi-OS 制品校验"
        if args.allow_absent:
            print(msg + "（骨架阶段）")
            return 0
        print(msg + "，但当前未允许缺席")
        print("           用 axk-sync.py --write 放入制品，或加 --allow-absent")
        return 2

    failures = []

    def report(ok, name, detail):
        print("[preflight] %-5s %-12s %s" % ("OK" if ok else "FAIL", name, detail))
        if not ok:
            failures.append(name)

    # 1) MANIFEST 是机读权威，没有它无法判定"这一份"是哪一版
    man_path = os.path.join(axk_dir, "MANIFEST.json")
    if not os.path.isfile(man_path):
        print("[preflight] FAIL  manifest     缺 libs/aipi-os/MANIFEST.json（制品不完整，重跑 axk-sync.py）")
        return 1
    with open(man_path, encoding="utf-8") as fh:
        man = json.load(fh)

    # 2) 逐文件 SHA256：防止手改 .a、混版本头文件、漏拷 config
    files = man.get("files") or {}
    REQUIRED = (
        "VERSION", "SYMBOLS.md", "LICENSE", "config/axk_config.h",
        "lib/libaxk_core.a", "include/axk/kernel/axk_osal.h",
        "include/axk/platform/axk_port.h",
    )
    bad = []
    if not files:
        # 空清单会让下面的循环零次执行、整份校验"通过"——必须显式拦住
        bad.append("MANIFEST.files 为空")
    for rel in REQUIRED:
        if rel not in files:
            bad.append(rel + " 未列入 MANIFEST")
    for rel, digest in sorted(files.items()):
        path = os.path.join(axk_dir, rel)
        if not os.path.isfile(path):
            bad.append(rel + " 缺失")
        elif sha256(path) != digest:
            bad.append(rel + " 哈希不符")
    report(not bad, "manifest", "%d/%d 文件校验通过%s" %
           (len(files) - len(bad), len(files),
            "" if not bad else "｜" + ", ".join(bad[:3])))

    # 3) SDK 版本：制品出包时用的 SDK 必须与产品仓 os/ 子仓库同一份
    tag = sdk_tag(root)
    want = man.get("sdk", "")
    if not tag:
        report(False, "sdk", "取不到 SDK tag（os/ 未初始化？）；制品记 %s" % (want or "未填"))
    else:
        ok = bool(want) and tag.lstrip("v").split("-")[0] == want.lstrip("v").split("-")[0]
        report(ok, "sdk", "制品 %s / 子仓库 %s" % (want or "未填", tag))

    # 4) ABI：归档内部自洽，且与 SDK 自带参考库一致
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
                    report(same, "abi-ref", "参考 %s：%s" %
                           (os.path.basename(ref), got if same else "不一致"))

    # 5) 编译器版本与当前工具链一致（比 major.minor）
    if args.expect_cc:
        want_cc = ".".join(args.expect_cc.split(".")[:2])
        for name in archives:
            got = archive_gcc_versions(readelf, os.path.join(lib_dir, name))
            minors = {".".join(v.split(".")[:2]) for v in got}
            report(minors == {want_cc}, "compiler", "%s 制品 %s / 当前 %s" %
                   (name, ",".join(sorted(minors)) or "读不出", want_cc))

    print("")
    if failures:
        print("[preflight] 未通过：%s" % ", ".join(failures))
        print("            重跑 axk-sync.py --write，或退回内核仓重出对应目标")
        return 1
    print("[preflight] 通过：制品与 SDK / 工具链 / ABI 一致（tag=%s commit=%s）" %
          (man.get("tag", "?"), man.get("commit", "?")))
    return 0


if __name__ == "__main__":
    sys.exit(main())
