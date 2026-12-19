// 可选: 打设计稿 DOM 几何（460 坐标）供与 LVGL 布局数值对照
// 用法: node tools/rgb_ui/measure_rgb2.mjs
import { chromium } from 'playwright';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
const here = path.dirname(fileURLToPath(import.meta.url));
const docs = path.resolve(here, '../../docs/rgb_ui');
const exe = process.env.CHROME_PATH;
const b = await chromium.launch(exe ? { executablePath: exe, args: ['--no-sandbox','--disable-gpu'] } : { args: ['--no-sandbox','--disable-gpu'] });
for (const i of [1, 2]) {
  const p = await b.newPage({ viewport: { width: 460, height: 460 } });
  await p.goto('file://' + path.join(docs, 'rgb2_wrap_R' + i + '.html'));
  await p.waitForTimeout(200);
  const res = await p.evaluate(() => {
    const out = [];
    for (const e of document.querySelectorAll('.rgb-screen, .rgb-screen *')) {
      const r = e.getBoundingClientRect();
      out.push([e.tagName, e.className, +r.x.toFixed(1), +r.y.toFixed(1), +r.width.toFixed(1), +r.height.toFixed(1)].join(' '));
    }
    return out;
  });
  console.log('===== R' + i); console.log(res.join('\n'));
  await p.close();
}
await b.close();
