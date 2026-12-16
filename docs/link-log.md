# app/link 循环记录

> 每轮一行：改了什么、跑了哪些用例、结果与指标。计划见 `docs/link-plan.md`。

| 轮次（按发生顺序） | 里程碑 | 用例 | 结果 | 吞吐/耗时 | 备注 |
|---|---|---|---|---|---|
| R01 | M0+M1 | PC `link_tool.py vectors/selftest` | PASS | — | 向量 A/B 逐字节一致、C 文档字段全对；编解码往返 + 块号 255→1 全过 |
| R02 | M0+M1 | Standards 评审 R1 | FAIL | — | Doxygen 缺函数定义头、返回码应为 AXK_OK/AXK_ERROR、CLI 吞 selftest 结果等 |
| R03 | M2a | T13 USB-CDC 枚举 | PASS | — | usbipd 出现 ffff:0002「USB 串行设备 (COM9)」，产品串 AiPi-MagicV1 HOST |
| R04 | M0+M1 | Spec 评审 R1 | FAIL | — | 未覆盖 T2–T6 分项、M1 判据未断言、块号未核对、4 KB 栈缓冲等 |
| R05 | M0+M1 | 修复提交 5e9983d | — | — | 返回码/头注释/分项用例/块号校验/CRC32/静态缓冲/参数校验 |
| R06 | M0+M1 | 实机 `link selftest`（首轮，CH340 /dev/ttyUSB0） | FAIL | 204800B/160ms | T5/T6/M1 报 BLK_MISMATCH：send 按每次调用切块（4096B/次→5 块/次）与 begin 声明不符 |
| R07 | M0+M1 | 修复：按库块规则喂（>882→1022，否则 ≤126） | — | — | 重刷 `make ota` PASS 32.39s |
| R08 | M0+M1 | 实机 `link selftest`（复测） | **ALL PASS** | T5 1247 / T6 1453 / M1 1497 KB/s | T2–T6/M1 全过：块号连续含 255→1、mismatch=0、desync/crc_err/short/gaps=0 |
| R09 | M0+M1 | Standards 评审 R2 | FAIL | — | 137 字符行、open 返回值丢弃、背压重试重复、统计变量成堆、魔数未用宏、空 on_eot、poll 与 shell 并发 |
| R10 | M0+M1 | Spec 评审 R2 | FAIL | — | 吞吐未进断言、T3 未用字面 hello、向量 C 缺数据块字段断言 |
| R11 | M0+M1 | 修复提交 bed6c7f | — | — | 快照结构/魔数宏/互斥/now_us 计时/吞吐与 ≤30 s 断言/T3 字面载荷/向量 C 字段 |
| R12 | M0+M1 | Standards 评审 R3 | FAIL | — | run_case 6 参数（规范 >5 用结构体）、lock 返回值被丢弃 |
| R13 | M0+M1 | Spec 评审 R3 | PASS | — | 仅剩实机证据 pending（当时串口阻塞）；其余实现满足计划 |
| R14 | M2a | 10 min 空闲稳定 | **PASS** | — | 10 min 无操作后发 hello：digest reason=0 crc=3610a686（设备一直在线） |
| R15 | M0+M1 | 修复提交 3cf05ff | — | — | 用例参数改 axk_link_case_cfg_t、lock 返回 bool 并检查、CRC32 最终异或 |
| R16 | M0+M1 | Standards 评审 R4 | PASS | — | gate commit 3cf05ff；剩余仅 judgement 项 |
| R17 | M0+M1 | Spec 评审 delta（2008555 之后） | FAIL | — | 截尾块 883–1021 B 时 chunk 未 clamp 到 rem；link-log 表格被截断、阻塞说明过期 |
| R18 | M4/M5 | 第三轮评审整改 | — | — | rx_armed 在 RESET/DISCONNECTED 也清；批量发送抽 helper、硬失败 reset、short 计数改为背压事件数、魔数改宏；T15 断言改为 Δtx_partial/Δtx_bytes |
| R19 | M4 | 复测 6/6（delta 用等值断言） | **PASS** | — | drop→GAP+gaps=1 等全部精确匹配 |
| R20 | M5 | T15 复测（Δ 断言） | **PASS** | — | payload=199584、errors=0、Δtx_partial=1、Δtx_bytes=199584、short=586 |
| R21 | M0+M1 | 修复：chunk clamp + link-log 重写 | — | — | `chunk = min(rem, 1022)`；记录表按时间排序 |
| R22 | M4 | 控制通道加空闲门禁 + drop 改中间块 | 6/6 PASS | — | drop→GAP（reason=4）+ gaps+1；short/eot-miss 后设备可继续下一次传输 |
| R23 | M0+M1 | 实机复测（含 442 KB 边界） | **ALL PASS** | T5 1395 / T6 1299 / M1 1333 / 442K 1464 KB/s | 442 KB 末块 884 B 走长块 clamp 正确（blks=443/443）；M0/M1 测试+双轨评审全部通过 |
| R24 | M2a | CDC 回环 100 KB（新脚本 cdc_echo_test） | PASS | 620 KB/s，match=True，0 丢字节 | 设备侧 echo on；读侧线程并行读 |
| R25 | M4/M5 | 第二轮评审整改 | — | — | rx_armed 在 RESET/DISCONNECT/SUSPEND 未清 → 重枚举后 RX 永久死（实缺陷）；T15 改走 axk_link 发送路径才有 tx_partial/tx_err；块统一 126 B 避免逐调用切块多出发块 |
| R26 | M2b | PC 工具发向量 A/B/C 到 COM9，CH340 看结算 | **ALL PASS** | — | hello: id=7 len=5 blks=1 ok=1 crc=3610a686；empty: id=0xb len=0 ok=1 crc=0；cross: id=0x1234 len=200 blks=2 ok=1 crc=ed086180 |
| R27 | M4 | 复测 6/6 | **PASS** | — | crc→GAP+crc_err=1、drop→GAP+gaps=1、burst→OK+desync=4、short→short=1、eot-miss 无结算；short/eot-miss 后均能再传 |
| R28 | M5 | T15 设备→主机背压（axk_link 发送路径） | **PASS** | — | 199584 B 全收、frames=1586、errors=0、tx_partial=1（主机停读 1.5 s 造成短写） |
| R29 | M2a/M2b | 首轮双轨评审（Standards R1 / Spec R1） | FAIL | — | Standards：app 直调 board、ISR 拷贝 >64B、命名 aipi_os_*、单字母变量、include 分组、临界区注释；Spec：M2a 拔插/10min/Linux 未测、T14 断连未清环、T16 未验证可能丢字节、send 缺摘要、后端切换丢统计 |
| R30 | M5 | 重枚举后收数据（验证 rx_armed 修复） | **PASS** | — | 复位重枚举后 cross 向量 reason=0 crc=ed086180 |
| R31 | M2a/M2b | 修复：chunk=64、改名 axk_usb_cdc_*、互斥/环重入、断开清环、poll 任务 2 ms、摘要回传、发送节流 | — | — | 另修复 tx_kick 竞态（读下标在 write 后推进导致同包双发+下溢持续发 0，实测 1.35 MB/s 零流） |
| R32 | M2a/M2b | 复测：echo 100 KB / 向量 A·B·C 摘要 / 200 KB / 复位×5 重枚举 | **PASS** | echo 664 KB/s；200 KB 1.33 s | 摘要求证：hello/empty/cross 与 expect_crc 一致；200 KB reason=0 ok=1；5 次复位 5 次 present False→True |
| R33 | M2a | 10 min 空闲稳定 | 待下轮 | — | 设备保持上电；下轮先查 COM9 仍在 + 发一帧 hello 摘要 |
| R34 | M2a/M2b | 第二轮双轨评审（Standards R2 / Spec R2） | 1 硬违规 + 1 真缺陷 | — | Standards：epoch/send 注释错位、init 注释被前向声明占用、剩余单字母变量；Spec：SUSPEND 后 RESUME 不复位 ready → CDC 永久死 |
| R35 | M2a/M2b | 修复：RESUME 恢复 ready 并重 arm OUT（v2 suspend 会清 FIFO）、port len==0 契约、摘要重试改为遇 0 即停、注释/命名清理 | — | — | 另删除未用 ops 表与 epoch API |
| R36 | M2a/M2b | 复测：向量 A/B/C + 200 KB | **PASS** | 200 KB 1.26 s | 摘要 CRC 全对；200 KB reason=0 ok=1 blks=204 |
| R37 | M2a/M2b | port len==0 契约（send/recv/flash）统一 | PASS | — | Spec 指出的最后小缺陷：非 HOST 通道也按 axk_port.h 返回 0/AXK_OK |
| R38 | M3 | 200 KB 随机文件 10×（首轮） | 8/10 | 1.3~16.2 s | 偶发丢字节：RX 环 8 KB 被打满；第 8 次把残留半帧并入下一包（GAP） |
| R39 | M3 | 加固：RX 环 16→32 KB、poll 任务优先级 HIGH、OUT 按 MPS 收 + 64 B 分片、arm 前先验空间（NAK 反压） | — | — | 每步复测 |
| R40 | M3 | 200 KB 随机文件 10× × 2 轮 | **20/20 PASS** | 最大 1.79 s（≤5 s） | CRC32 全部与 PC 一致；无丢块；pacing 512 B/2 ms |
| R41 | M4 | 测试控制通道 `AXK?`/`AXKRST`（走 CDC 空闲时整包） | PASS | — | 设备回 AXKSTATS 行；工具用前/后差值断言计数与注入次数吻合 |
| R42 | M5 | T14 中途复位/断开 → 重连再传 | PASS | — | 传 200 KB 到 2 s 时板子复位，主机侧 ClearCommError；重枚举后 cross 向量 reason=0 crc=ed086180，无串包 |
| R43 | M5 | T15 无节流 200 KB 单次写入（NAK 反压） | PASS | 2.87 s | pace 65536B/0ms，digest reason=0 blks=204，无丢失 |
| R44 | M4 | 扩展故障 8 项（含 LEN_MISMATCH/BLK_MISMATCH） | **8/8 PASS** | — | drop-last→reason=2；改元数据 total_blocks→reason=3；drop→GAP；burst→OK+desync=4；short/eot-miss 无结算 |
| R45 | M5 | T15 复测（Δ 断言 + 快照后移） | **PASS** | — | payload=199584、errors=0、Δtx_partial=1、Δtx_bytes=199584、short=565 |
| R46 | M5 | T17 1 h 长稳（最终固件） | 启动 | — | 200 KB/6 s，日志 t17_soak.log |
| R47 | M5 | T17 1 h 长稳 | **390/390 PASS** | 60.1 min，1297 KB/min | 200 KB/轮，0 失败；每轮 digest crc=e58dfe8d 与 PC 一致 |
| R48 | M0–M5 | 串口工具（Seahi Serial MCP，COM8 1.5M）复核 | **PASS** | — | `link info`→backend=loop；`link selftest`：T2–T6/M1 全 PASS（M1 1554 KB/s），`selftest ALL PASS` |
| R49 | 全部 | 收口 | **完成** | — | M0/M1/M2a/M2b/M3/M4/M5 测试与双轨评审（Standards/Spec 均 PASS）全部通过 |
| R50 | 全部 | 制品对齐远程：libs/aipi-os v0.0.20→v0.0.22（tag 52f489a / kernel 9b43dff，ddcp v1.5.2） | — | — | v0.0.21 修块数口径/背压重试 P0；v0.0.22 对齐 DDCP 子模块 v1.5.2（仅 docs/reviews）。lib/include 与 v0.0.21 逐字节相同；preflight 42/42 |
| R51 | M0–M5 | v0.0.21/v0.0.22 实机回归（串口 + CDC） | **PASS** | T5 1338 KB/s / M1 1341 KB/s | 固件用 v0.0.21 库（与 v0.0.22 二进制相同）；selftest T2–T6/M1、向量 A/B/C、200 KB、M4 8/8、T15 全 PASS |
| R52 | 全部 | USB-CDC → AiPi-OS 专项复测（v0.0.22 固件）+ 开发报告 | **PASS** | 200 KB 3.27 s ×3；T15 199584 B | 串口 MCP：usbcdc rx=660924 tx=207139 drop=0；向量 A/B/C、M4 8/8、T15 全 PASS；报告写入 AiPi-OS-Lib `docs/usb-cdc-dev-report.md`（提交 0b59113） |
| R53 | 全部 | 制品同步远程 v0.0.22→v0.0.25（tag c4a3307 / kernel 736b51a，ddcp v1.5.2） | — | — | v0.0.23–25 无代码/库改动（仅 docs + VERSION/MANIFEST 元数据：exec 无插件测试方案 / state-param 契约 v0.2 / host-link USB-CDC 回执 / usb-cdc-dev-report）；lib/include 与 v0.0.22 逐字节一致；preflight manifest 44/44、check_ddcp_sync PASS |
| R54 | M5/M6 | 同步 aipi-os v0.0.25→v0.0.28（ddcp v1.5.2） | — | — | tag 71f2da9 / kernel 25f1193；v0.0.26 M5 param/state/persist、v0.0.27 M6 console/logdump、v0.0.28 测试说明；preflight 按 v0.0.28 校验 |
| R55 | M5/M6 | 产品侧接入：Flash 双扇区区（0x601000 state / 0x603000 param / 0x605000 slot，各 2 扇区 4KB）+ console/logdump + m5/m6 测试命令 + link console 回环 | — | — | 代码 app/service/axk_app_service.c；link app 增加 console hook/响应泵与载荷缓冲；diag ctx 访问器 |
| R56 | M5/M6 | 上板 23 条用例（board-test-m5-m6.md A1–F2） | **23/23 PASS** | — | A/B/C param/state 掉电与坏份回退 11 条；D1–D5 console 6+1 条（selftest 21 项全过）；E1–E5 logdump；F1/F2 经 axk_link 控制台回环 PASS |
| R57 | M5/M6 | 首轮评审整改 + 复测：写入计数验证 no-op、C1 两区修复、C3 冷启动、F 帧级校验 | **PASS** | — | A–E 25 项检查全过（含 flash writes/erases 增量 0）；F1/F2 帧校验 id=0x6000 total_len 64/18 blocks=1 seq_ok eot=1；设备 link stats xfer_ok=2 tx_bytes=82 tx_err=0 |
| R58 | M5/M6 | 上板测试报告归档到 AiPi-OS-Lib | — | — | `docs/board-test-m5-m6-report.md`（AiPi-OS-Lib 提交 7e5bd69），含 A1–F2 23 条实测、D1/m6/link stats 原始输出、内核反馈（on_block 不交付元数据块）与限制 |
| R59 | DDCP | DDCP v1.5.2 主机自检 + Power↔Core 上板联调 | **PASS** | — | Power 仓 `tools/ddcp_selftest/run.sh` ALL PASS、host_tests 19/19；Core `pwr` 实测：ready 8 caps（1.1–1.8）、demo 1.1→1、mask=0x01、read ch1 0 mA、raw 1.7.9→1、未知工具/越界 mask=64 被拒；报告 `AiPi-OS-Lib docs/ddcp-link-test-report.md`（af92fb0） |
| R60 | DDCP | aiPi-os v0.0.31→v0.0.32（ddcp v1.5.2→v1.6.0, ABI v1.3）+ 主页消费 | **PASS** | — | Power v0.2.6 tools/list 3 页翻页；实机 `[ddcp] ready: 8 caps`；主页 `home ports ready=1 ok=1 mask=0x00 over=0x00 health=0x1c`；新增 `axk_ddcp_app_has_cap()`；preflight 54/54 |
