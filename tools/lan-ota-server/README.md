# aipi-lan-ota-server（临时局域网 OTA 测试服务器，npm 管理）

设备端唯一的配置点是 `app/ota/axk_lan_ota.h` 的 `AXK_LAN_OTA_BASE_URL`（默认 `http://192.168.16.8:8770`）。
本服务只实现两个端点：

- `GET /ota/latest` → 200 JSON manifest；`--no-update` 时 204
- `GET /ota/fw.bin` → 固件镜像（设备 HTTP 轮询发现后下载）

## 用法

```bash
cd tools/lan-ota-server
npm start -- --image ../../build/build_out/AiPi-MagicV1_bl618dg_ap.bin \
  --version v0.2.0-lan --build lan-test-1 \
  --base http://192.168.16.8:8770 --port 8770
```

可选参数：`--host 0.0.0.0`（默认）、`--notes "更新说明"`、`--no-update`。

无第三方依赖（只用 node 内置 http/fs/path），`node server.js` 等价。

manifest：`{"version","build","size","crc32","url","notes"}` —— `crc32` 与设备端 `axk_lo_crc_update`/zlib 一致（IEEE）。
`--notes` 里的 `\n` 会被转成换行（设备 U3 页按行显示，最多 3 行）。
