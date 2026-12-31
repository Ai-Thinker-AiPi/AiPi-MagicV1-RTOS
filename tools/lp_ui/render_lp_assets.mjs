// 渲染逻辑程序页图标（设计稿 docs/lp_ui/AiPi逻辑程序_预览.html 内联 SVG）。
// 用法: node tools/lp_ui/render_lp_assets.mjs [outdir]
// 依赖: npm playwright（或 CHROME_PATH 指向本机 Chromium）。
// 注意: svg 必须 display:block + 容器 line-height:0，否则 inline SVG 基线会让图标下移被裁切。
import { chromium } from 'playwright';
import path from 'node:path';
import fs from 'node:fs';

const out = process.argv[2] ?? '/tmp/lp_assets';
fs.mkdirSync(out, { recursive: true });
const exe = process.env.CHROME_PATH;
const b = await chromium.launch(exe ? { executablePath: exe, args: ['--no-sandbox', '--disable-gpu'] }
                                    : { args: ['--no-sandbox', '--disable-gpu'] });
const icons = [
  { name: 'home', w: 20, h: 20, svg: '<svg width="20" height="20" viewBox="0 0 24 24" fill="none" stroke="white" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><path d="M3.5 10.5 12 3.5l8.5 7"/><path d="M5.5 9.5V20h5v-5.5h3V20h5V9.5"/></svg>' },
  { name: 'flow', w: 34, h: 34, svg: '<svg width="34" height="34" viewBox="0 0 24 24" fill="none" stroke="white" stroke-width="1.6" stroke-linecap="round" stroke-linejoin="round"><circle cx="6" cy="5.5" r="2.4"/><circle cx="18" cy="5.5" r="2.4"/><circle cx="12" cy="18.5" r="2.4"/><path d="M7.8 7.2 10.8 16.4M16.2 7.2 13.2 16.4"/></svg>' }
];
for (const it of icons) {
  const p = await b.newPage({ viewport: { width: it.w, height: it.h } });
  await p.setContent('<style>html,body{margin:0;padding:0;line-height:0}svg{display:block}</style><body style="margin:0;background:transparent">' + it.svg + '</body>');
  await p.waitForTimeout(100);
  await p.screenshot({ path: path.join(out, 'icon_' + it.name + '.png'), omitBackground: true,
                       clip: { x: 0, y: 0, width: it.w, height: it.h } });
  await p.close();
}
await b.close();
console.log('rendered to', out);
