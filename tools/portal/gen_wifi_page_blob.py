#!/usr/bin/env python3
"""Generate app/wifi_portal/axk_wifi_page_blob.c and axk_wifi_page_gz_blob.c
from the single source of truth tools/portal/axk_wifi_page.html.

Usage: python3 tools/portal/gen_wifi_page_blob.py
"""
import gzip
import pathlib

ROOT = pathlib.Path(__file__).resolve().parents[2]
SRC = pathlib.Path(__file__).with_name("axk_wifi_page.html")
OUT_PLAIN = ROOT / "app/wifi_portal/axk_wifi_page_blob.c"
OUT_GZ = ROOT / "app/wifi_portal/axk_wifi_page_gz_blob.c"


def bytes_block(data: bytes) -> str:
    lines = []
    for i in range(0, len(data), 16):
        lines.append("    " + ", ".join("0x%02X" % b for b in data[i:i + 16]) + ("," if i + 16 < len(data) else ""))
    return "\n".join(lines)


def main() -> None:
    data = SRC.read_bytes()
    n = len(data)
    plain = f"""/**
 * @file    axk_wifi_page_blob
 * @brief   AiPi 配网页（手机 Web）源内容：编译进固件，首次进入配网时写入 Flash 0x300000
 *          源: tools/portal/axk_wifi_page.html（{n} 字节）—— 由 tools/portal/gen_wifi_page_blob.py 生成，勿手改
 */
#include <stdint.h>
#include "axk_ui_res.h"

const uint32_t axk_wifi_page_blob_len = {n}U;

AXK_UI_RES_PSRAM uint8_t axk_wifi_page_blob[{n}] = {{
{bytes_block(data)}
}};
"""
    gz = gzip.compress(data, compresslevel=9, mtime=0)
    ng = len(gz)
    gzc = f"""/**
 * @file    axk_wifi_page_gz
 * @brief   AiPi 配网页的 gzip 压缩版本（{ng} 字节 / 原 {n} 字节）：Accept-Encoding: gzip 的客户端发这份
 *          由 tools/portal/gen_wifi_page_blob.py 从 tools/portal/axk_wifi_page.html 生成
 */
#include <stdint.h>
#include "axk_ui_res.h"

const uint32_t axk_wifi_page_gz_len = {ng}U;

AXK_UI_RES_PSRAM uint8_t axk_wifi_page_gz[{ng}] = {{
{bytes_block(gz)}
}};
"""
    with open(OUT_PLAIN, "w", encoding="utf-8", newline="\n") as f:
        f.write(plain)
    with open(OUT_GZ, "w", encoding="utf-8", newline="\n") as f:
        f.write(gzc)
    print(f"html {n} B -> plain {n} B / gz {ng} B")


if __name__ == "__main__":
    main()
