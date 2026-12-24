#!/usr/bin/env node
/**
 * AiPi-MagicV1 临时局域网 OTA 服务器（npm 管理，无第三方依赖）
 *
 *   npm start -- --image ../../build/build_out/AiPi-MagicV1_bl618dg_ap.bin \
 *                --version v0.2.0-lan --build lan-test-1 --base http://192.168.16.8:8770
 *
 * 端点：
 *   GET /ota/latest  -> 200 JSON manifest（--no-update 时 204）
 *   GET /ota/fw.bin  -> 固件镜像
 *
 * 设备端唯一配置点：app/ota/axk_lan_ota.h 的 AXK_LAN_OTA_BASE_URL
 */
'use strict';
const http = require('http');
const fs = require('fs');
const path = require('path');

function parseArgs(argv) {
  const a = {
    host: '0.0.0.0', port: '8770',
    image: path.join(__dirname, '..', '..', 'build', 'build_out', 'AiPi-MagicV1_bl618dg_ap.bin'),
    version: 'v0.2.0-test', build: 'lan-test-1',
    notes: '修复 WiFi 断开后状态不同步问题',
    base: 'http://192.168.16.8:8770', noUpdate: false,
  };
  for (let i = 0; i < argv.length; i++) {
    const k = argv[i];
    if (k === '--no-update') { a.noUpdate = true; continue; }
    const v = argv[i + 1];
    if (v === undefined) throw new Error('missing value for ' + k);
    if (k === '--host') a.host = v;
    else if (k === '--port') a.port = v;
    else if (k === '--image') a.image = v;
    else if (k === '--version') a.version = v;
    else if (k === '--build') a.build = v;
    else if (k === '--notes') a.notes = v;
    else if (k === '--base') a.base = v;
    else throw new Error('unknown arg: ' + k);
    i++;
  }
  return a;
}

// CRC32 (IEEE) — 与设备端 axk_lo_crc_update / zlib.crc32 一致
function crc32(buf) {
  let c = 0xFFFFFFFF;
  for (let i = 0; i < buf.length; i++) {
    c ^= buf[i];
    for (let k = 0; k < 8; k++) c = (c >>> 1) ^ (0xEDB88320 & (0 - (c & 1)));
  }
  return (c ^ 0xFFFFFFFF) >>> 0;
}

function main() {
  const args = parseArgs(process.argv.slice(2));
  let img = fs.readFileSync(args.image);
  let imagePath = args.image;
  let format = 'raw';
  if (args.image.endsWith('.xz.ota')) {
    // SDK .xz.ota = 512B OTA header + raw .xz stream. Device OTA
    // wants only the xz payload; raw size/crc come from sibling .bin.
    const magic = Buffer.from([0xfd, 0x37, 0x7a, 0x58, 0x5a, 0x00]);
    const off = img.indexOf(magic);
    if (off < 0) throw new Error('not an xz.ota file (no XZ magic): ' + args.image);
    const rawPath = args.image.slice(0, -'.xz.ota'.length) + '.bin';
    const raw = fs.readFileSync(rawPath);
    img = img.subarray(off);
    imagePath = rawPath;
    format = 'xz';
    const crc = crc32(raw);
    const manifest = {
      version: args.version,
      build: args.build,
      size: raw.length,
      download_size: img.length,
      format,
      crc32: crc,
      url: args.base.replace(/\/$/, '') + '/ota/fw.bin',
      notes: args.notes.replace(/\\n/g, '\n'),
    };
    console.log(`image=${args.image} raw=${imagePath} size=${raw.length} download_size=${img.length} format=xz crc32=${crc.toString(16).padStart(8, '0')}`);
    console.log('manifest=' + JSON.stringify(manifest));
    return serve(args, img, manifest);
  }
  const crc = crc32(img);
  const manifest = {
    version: args.version,
    build: args.build,
    size: img.length,
    download_size: img.length,
    format,
    crc32: crc,
    url: args.base.replace(/\/$/, '') + '/ota/fw.bin',
    notes: args.notes.replace(/\\n/g, '\n'),
  };
  console.log(`image=${args.image} size=${img.length} crc32=${crc.toString(16).padStart(8, '0')}`);
  console.log('manifest=' + JSON.stringify(manifest));
  return serve(args, img, manifest);
}

function serve(args, img, manifest) {

  const server = http.createServer((req, res) => {
    if (req.method !== 'GET') { res.writeHead(405); res.end(); return; }
    if (req.url === '/ota/latest') {
      if (args.noUpdate) { res.writeHead(204); res.end(); return; }
      const body = Buffer.from(JSON.stringify(manifest), 'utf8');
      res.writeHead(200, { 'Content-Type': 'application/json', 'Content-Length': body.length });
      res.end(body);
    } else if (req.url === '/ota/fw.bin') {
      res.writeHead(200, { 'Content-Type': 'application/octet-stream', 'Content-Length': img.length });
      res.end(img);
    } else {
      res.writeHead(404); res.end();
    }
    console.log(`[srv] ${req.method} ${req.url} from ${req.socket.remoteAddress}`);
  });
  server.listen(Number(args.port), args.host, () => {
    console.log(`listening on ${args.host}:${args.port}`);
  });
  process.on('SIGINT', () => { server.close(); process.exit(0); });
}

if (require.main === module) main();
module.exports = { crc32 };
