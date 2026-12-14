# app/link 循环记录

> 每轮一行：改了什么、跑了哪些用例、结果与指标。计划见 `docs/link-plan.md`。

| 时间 | 里程碑 | 用例 | 结果 | 吞吐/耗时 | 备注 |
|---|---|---|---|---|---|
| 2026-12-14 17:20 | M0+M1 | `python3 tools/link_tool.py vectors` | PASS | — | T1：向量 A(136)/B(269) 与制品文档逐字节一致；C(402) 文档字段全对（文档未给 C 全文） |
| 2026-12-14 17:20 | M0+M1 | `python3 tools/link_tool.py selftest` | PASS | — | 空/hello/跨块/200 KB/300 KB 编码-解码往返 + 块号连续（含 255→1） |
| 2026-12-14 17:20 | M0+M1 | 实机 `link selftest` | BLOCKED | — | 无线串口调试器未枚举；后改用板载 CH340（usbipd 5-1 → /dev/ttyUSB0）恢复实机验证 |
| 2026-12-14 17:20 | M0+M1 | Standards 评审 R1 | FAIL | — | Doxygen 缺函数定义头、返回码应为 AXK_OK/AXK_ERROR、CLI 吞 selftest 结果等 |
| 2026-12-14 17:20 | M0+M1 | Spec 评审 R1 | FAIL | — | 未覆盖 T2–T6 分项、M1 判据未断言、块号未核对、4 KB 栈缓冲等 |
| 2026-12-14 17:40 | M0+M1 | 修复提交 | — | — | 提交 5e9983d：返回码/头注释/分项用例/块号校验/CRC32/静态缓冲/参数校验 |

**当前阻塞**：M0/M1 的实机验收（T2–T6 + M1 吞吐）与 `docs/link-log.md` 实机行需要在台架串口恢复后补跑；
需先释放 COM10 或把 5-4 设备 attach 给 WSL。
| 2026-12-14 17:50 | M0+M1 | Standards 评审 R2 | FAIL | — | 137 字符行、axk_link_open 丢弃返回值、背压重试重复、统计变量成堆、魔数未用宏、空 on_eot、poll 与 shell 并发 |
| 2026-12-14 17:50 | M0+M1 | Spec 评审 R2 | FAIL | — | 吞吐未进断言、T5/T6 未量化、T3 未用字面 hello、向量 C 缺数据块字段断言 |
| 2026-12-14 18:00 | M0+M1 | 修复提交 | — | — | bed6c7f：快照结构/魔数宏/互斥/now_us 计时/吞吐与 ≤30 s 断言/T3 字面载荷/向量 C 字段 |
| 2026-12-14 18:10 | M0+M1 | Standards 评审 R3 | FAIL | — | run_case 6 参数（规范 >5 用结构体）；顺带指出 lock 返回值被丢弃 |
| 2026-12-14 18:10 | M0+M1 | Spec 评审 R3 | **PASS** | — | 实机证据仍 pending（硬件阻塞），其余 M0/M1 实现满足计划 |
| 2026-12-14 18:20 | M0+M1 | 修复提交 | — | — | 3cf05ff：用例参数改 axk_link_case_cfg_t、lock 返回 bool 并检查、CRC32 最终异或 |
| 2026-12-14 18:25 | M0+M1 | Standards 评审 R4 | **PASS** | — | gate commit 3cf05ff；剩余仅 judgement 项（cmd_link 取锁失败仍返回 0，shell 惯例） |
| 2026-12-14 17:35 | M0+M1 | 实机 `link selftest`（首轮） | FAIL | 204800B/160ms | T5/T6/M1 报 `BLK_MISMATCH`：`axk_link_send` 按每次调用切块（4096B/次→5 块/次），与 begin 声明的总块数不符 |
| 2026-12-14 17:40 | M0+M1 | 修复：按库块规则喂（>882→1022，否则 ≤126） | — | — | 提交后重刷（`make ota` PASS 32.39s） |
| 2026-12-14 17:45 | M0+M1 | 实机 `link selftest`（复测） | **ALL PASS** | T5 1247 KB/s / T6 1453 KB/s / M1 1497 KB/s | T2/T3/T4/T5/T6/M1 全过：块号连续含 255→1、mismatch=0、desync/crc_err/short/gaps=0、xfer_ok 增量 1 |
