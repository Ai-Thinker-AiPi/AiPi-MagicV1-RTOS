# 通用插件卡片 UI（预设模板）预览

设计稿：WorkBuddy `AiPi插件卡片_通用_预览.html`（224×101、圆角12、2 列 8px）。
实现：`app/ui/axk_gcard.c`（`axk_gcard.h`），挂到主页 1s 刷新里 `axk_gcard_preview_poll(s_home_screen)`。

## 打开预览

UART shell：`gcard preview` → **只覆盖 2×3 卡片网格区域**（(0,66,460,322)，主页其他元素不动）；`gcard next` / `gcard prev` 翻页；`gcard close` 关闭。
6 页，每页一组 6 张卡片：

1. PT0-A · 通用模板（6 类卡片骨架）
2. PT0-B · 通用状态变体（6 种状态：正常/告警/故障/离线/待配对/空槽位）
3. PT1 · 数值型传感器（单值 / 双值 / 三值）
4. PT2 · 状态型传感器
5. PT3 · 开关型执行器
6. PT4 · 电机 / 调节型执行器

## 卡片视图模型（`gc_vm_t`，后续由实际插件数据填充）

- `kind`: NUM1（单值 46px 居中）/ MULTI（主值 38px + 次值≤2 右下）/ STATE（30px 状态词 + 副说明）/
  SWITCH（状态词 + 44×26 开关）/ VAR（执行器可变值 + 操作）
- `state`: NORMAL / WARN / FAULT / OFFLINE / PENDING / INIT / EMPTY（配色、边框、状态点、图标位）
- 字段：`ch/name/value/unit/sub label,value,unit ×2/status/right(查看› 控制› 调节› 最后 10:32)/sw`

## 说明

- 本轮只做**预设模板 + 静态样例预览**（数据来自设计稿样例）；后续接真实插件的 DDCP manifest / state 数据。
- 字体：为预览样例补了 8 个字体的字形（font16/18/20、small13、body14/15、bold25 等）。
- 设备 460 版卡片宽 214（原 224×101 于 480 折算）；开关 44×26；示例文案按设计稿。
