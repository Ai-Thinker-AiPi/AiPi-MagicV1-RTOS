#!/usr/bin/env python3
"""check_flash_regions.py — 编译期把「分区表外」的存储区与分区表做一次冲突校验。

背景：配网页(0x300000) / gzip 页(0x30A000) / 系统设置(0x30E000) / WiFi 凭据(0x30F000)
都寄生在双 bank 之间的 64KB 对齐余量 (0x300000..0x310000) 里。源文件里的 _Static_assert
只能证明它们彼此不重叠（自证），不能证明分区表没有把它们划进某个分区。这里读
board/magicv1/config/partition_cfg_8M.toml 的真实分区条目做校验，并在 CMake 配置期调用：
分区表一改（bank 大小移动）就 FATAL_ERROR，别等 OTA 把用户设置/凭据踩掉。

退出码：0=OK；1=冲突/配置异常。
"""
import argparse
import os
import re
import sys

FLASH_SIZE = 8 * 1024 * 1024
REGION_TABLE = "board/magicv1/config/partition_cfg_8M.toml"

# 必须与 app/wifi_portal/axk_wifi_portal.c / app/ui/axk_settings.c / app/wireless/axk_wifi_cred.c
# 的宏一致（含 16B 头；page 最大到 gz 基址；gz 最大到 settings 扇区；settings/cred 各 4KB）。
REGIONS = [
    ("wifi page plain", 0x300000, 0x30A000),
    ("wifi page gzip", 0x30A000, 0x30E000),
    ("system settings", 0x30E000, 0x30F000),
    ("wifi credentials", 0x30F000, 0x310000),
]


def parse_entries(text):
    """极简 [[pt_entry]] 解析（Python 3.8 无 tomllib）：只取 name/addressN/sizeN。"""
    entries = []
    cur = None
    for raw in text.splitlines():
        line = raw.split("#", 1)[0].strip()
        if not line:
            continue
        if line.startswith("[[pt_entry]]"):
            cur = {}
            entries.append(cur)
            continue
        if cur is None:
            continue
        m = re.match(r"([A-Za-z0-9_]+)\s*=\s*(.+)$", line)
        if m:
            cur[m.group(1)] = m.group(2).strip().strip('"')
    return entries


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--repo-root", default=os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    ap.add_argument("--table", default=None)
    args = ap.parse_args()
    root = os.path.abspath(args.repo_root)
    path = args.table or os.path.join(root, REGION_TABLE)
    if not os.path.isfile(path):
        print("[flash-regions] ERROR: partition table not found: %s" % path)
        return 1
    with open(path, "r", encoding="utf-8") as f:
        entries = parse_entries(f.read())

    spans = []
    for e in entries:
        name = e.get("name", "?")
        for ak, sk in (("address0", "size0"), ("address1", "size1")):
            try:
                addr = int(e.get(ak, "0"), 0)
                size = int(e.get(sk, "0"), 0)
            except ValueError:
                print("[flash-regions] ERROR: bad number in entry %s" % name)
                return 1
            if size > 0:
                spans.append((addr, addr + size, "%s/%s" % (name, ak)))
    if not spans:
        print("[flash-regions] ERROR: no partition entries parsed from %s" % path)
        return 1

    errors = []
    for name, start, end in REGIONS:
        if start >= end or end > FLASH_SIZE:
            errors.append("%-18s 0x%06x..0x%06x out of flash range" % (name, start, end))
            continue
        for ps, pe, pname in spans:
            if start < pe and ps < end:
                errors.append(
                    "%-18s 0x%06x..0x%06x OVERLAPS partition %s 0x%06x..0x%06x"
                    % (name, start, end, pname, ps, pe)
                )
    if errors:
        for x in errors:
            print("[flash-regions] CONFLICT: " + x)
        print("[flash-regions] FAILED: partition table %s conflicts with partition-external storage" % path)
        return 1
    print("[flash-regions] OK: %d partition-external regions clear of %d partition span(s) in %s"
          % (len(REGIONS), len(spans), os.path.relpath(path, root)))
    for name, start, end in REGIONS:
        print("[flash-regions]   %-18s 0x%06x..0x%06x" % (name, start, end))
    return 0


if __name__ == "__main__":
    sys.exit(main())
