# V4B 设计源规格（design_v4b_source.svg）

- viewBox 0 0 1024 1024；不含 <text>（文字为路径轮廓）
- 元素：833 path / 319 rect / 78 ellipse / 29 circle
- 主色：绿色 #1ff096；白 #fffeff；灰 #9f9e9e #7e7e7e #626360；底 #0b0b0b；描边 #3d3c3c #454545 #504f4f
- 460 显示：所有坐标 × 460/1024 = 0.44921875
- 卡片底部进度条（SVG）：rect(72.38,917.36,240.14,12.86,rx6.38) #3d3c3c；x=405.15 / 735.16 同规格
- 已开始按该 SVG 对齐实现：axk_home_ui.c 的 V4B 调色板已改为 SVG 精确值
