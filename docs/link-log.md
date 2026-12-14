# app/link 循环记录

> 每轮一行：改了什么、跑了哪些用例、结果与指标。计划见 `docs/link-plan.md`。

| 时间 | 里程碑 | 用例 | 结果 | 吞吐/耗时 | 备注 |
|---|---|---|---|---|---|
| 2026-12-14 17:20 | M0+M1 | `python3 tools/link_tool.py vectors` | PASS | — | T1：向量 A(136)/B(269) 与制品文档逐字节一致；C(402) 文档字段全对（文档未给 C 全文） |
| 2026-12-14 17:20 | M0+M1 | `python3 tools/link_tool.py selftest` | PASS | — | 空/hello/跨块/200 KB/300 KB 编码-解码往返 + 块号连续（含 255→1） |
| 2026-12-14 17:20 | M0+M1 | 实机 `link selftest` | BLOCKED | — | 无线串口调试器未枚举（COM10 消失，/dev/ttyUSB0 无），M0/M1 代码未刷入板子 |
| 2026-12-14 17:20 | M0+M1 | Standards 评审 R1 | FAIL | — | Doxygen 缺函数定义头、返回码应为 AXK_OK/AXK_ERROR、CLI 吞 selftest 结果等 |
| 2026-12-14 17:20 | M0+M1 | Spec 评审 R1 | FAIL | — | 未覆盖 T2–T6 分项、M1 判据未断言、块号未核对、4 KB 栈缓冲等 |
| 2026-12-14 17:40 | M0+M1 | 修复提交 | — | — | 提交 5e9983d：返回码/头注释/分项用例/块号校验/CRC32/静态缓冲/参数校验 |

**当前阻塞**：M0/M1 的实机验收（T2–T6 + M1 吞吐）与 `docs/link-log.md` 实机行需要在台架串口恢复后补跑；
需先释放 COM10 或把 5-4 设备 attach 给 WSL。
