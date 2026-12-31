// 用法: node tools/rgb_ui/render_rgb_assets.mjs [outdir]
//   outdir 默认 /tmp/rgb2_assets
// 依赖: npm 的 playwright（以及其 Chromium；也可用 CHROME_PATH 指定）
// 产物:
//   ref_R1.png / ref_R2.png  460x460 设计稿基准（与 rgb2_wrap_R*.html 对应）
//   discshot.png             460x460 rgb2_discsrc.html（隐藏 .rgb-knob）→ 给 gen_rgb_disc.py
//   icon_sun.png / icon_moon.png  透明底白色描边 SVG（17x17 / 15x15）→ 转 ARGB8888 用
import { chromium } from 'playwright';
import path from 'node:path';
import fs from 'node:fs';
import { fileURLToPath } from 'node:url';

const here = path.dirname(fileURLToPath(import.meta.url));
const root = path.resolve(here, '../..');
const docs = path.join(root, 'docs', 'rgb_ui');
const out = process.argv[2] ?? '/tmp/rgb2_assets';
fs.mkdirSync(out, { recursive: true });

const exe = process.env.CHROME_PATH;
const b = await chromium.launch(exe ? { executablePath: exe, args: ['--no-sandbox', '--disable-gpu'] }
                                    : { args: ['--no-sandbox', '--disable-gpu'] });

for (const [name, file] of [['ref_R1', 'rgb2_wrap_R1.html'], ['ref_R2', 'rgb2_wrap_R2.html'],
                             ['discshot', 'rgb2_discsrc.html']]) {
  const p = await b.newPage({ viewport: { width: 460, height: 460 }, deviceScaleFactor: 1 });
  await p.goto('file://' + path.join(docs, file));
  await p.waitForTimeout(300);
  await p.screenshot({ path: path.join(out, name + '.png') });
  await p.close();
}

const items = [
  { name: 'sun', w: 17, h: 17, svg: '<svg width="17" height="17" viewBox="0 0 18 18" fill="none" stroke="white" stroke-width="1.5" stroke-linecap="round"><circle cx="9" cy="9" r="3.4"/><path d="M9 1.8v1.8M9 14.4v1.8M1.8 9h1.8M14.4 9h1.8M3.9 3.9l1.3 1.3M12.8 12.8l1.3 1.3M14.1 3.9l-1.3 1.3M5.2 12.8l-1.3 1.3"/></svg>' },
  { name: 'moon', w: 15, h: 15, svg: '<svg width="15" height="15" viewBox="0 0 16 16" fill="none" stroke="white" stroke-width="1.5" stroke-linejoin="round"><path d="M13.2 9.6A5.8 5.8 0 0 1 6.4 2.8a5.8 5.8 0 1 0 6.8 6.8Z"/></svg>' },
  /* R3 锁定 / R4 已接管 提示条图标（16x16，白色描边，运行时 recolor） */
  { name: 'lock', w: 16, h: 16, svg: '<svg width="16" height="16" viewBox="0 0 24 24" fill="none" stroke="white" stroke-width="1.9" stroke-linecap="round" stroke-linejoin="round"><rect x="5" y="10.5" width="14" height="10" rx="2.5"/><path d="M8.2 10.5V8a3.8 3.8 0 0 1 7.6 0v2.5"/></svg>' },
  { name: 'check', w: 16, h: 16, svg: '<svg width="16" height="16" viewBox="0 0 24 24" fill="none" stroke="white" stroke-width="2.4" stroke-linecap="round" stroke-linejoin="round"><path d="M4.8 12.6 9.5 17.2 19.4 7"/></svg>' }
];
for (const it of items) {
  const p = await b.newPage({ viewport: { width: 60, height: 60 } });
  /* 关键：inline SVG 默认落在文本基线上会把图标整体下移 ~2px 并被 16px 画布裁掉底部（锁/勾曾因此缺边）；
   * 用 line-height:0 + svg{display:block} 让图标从 (0,0) 起绘制。 */
  await p.setContent('<style>html,body{margin:0;padding:0;line-height:0}svg{display:block}</style><body style="margin:0;background:transparent">' + it.svg + '</body>');
  await p.waitForTimeout(100);
  await p.screenshot({ path: path.join(out, 'icon_' + it.name + '.png'), omitBackground: true,
                       clip: { x: 0, y: 0, width: it.w, height: it.h } });
  await p.close();
}
await b.close();
console.log('rendered to', out);
