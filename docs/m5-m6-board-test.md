# M5/M6 上板测试记录（AiPi-MagicV1 / BL618DG）

- 日期：2026-12-15
- 执行方：产品仓 `AiPi-MagicV1-RTOS`
- 制品：`aipi-os-beta-v0.0.28`（tag commit 71f2da9 / kernel 25f1193 / ddcp v1.5.2 / SDK v2.3.40）
- 判据：制品 `docs/board-test-m5-m6.md`、`docs/state-param-contract.md` v1.0、`docs/console-logdump-contract.md` v1.0
- 产品胶水：`app/service/axk_app_service.c`（Flash 区域、console/logdump、m5/m6 测试命令、link console 回环）

## 一、Flash 区域

| 区域 | 基址 | 大小 | 说明 |
|---|---|---|---|
| OTA 元信息 | 0x600000 | 4 KB | 既有（app/boot/axk_boot_meta.h） |
| state | 0x601000 | 8 KB（2×4 KB） | axk_state_t，sector_bytes=4096 |
| param | 0x603000 | 8 KB（2×4 KB） | axk_param_t，2 键（k1=2B, k2=4B） |
| slot | 0x605000 | 16 KB（2×8 KB） | 测试 console `slot` 用（EMPTY） |

## 二、记录表（A–F，共 23 条）

| # | 期望摘要 | 实测 | 通过 |
|---|---|---|---|
| A1 | 未 commit 不持久化 | RAM=`key1=AABB`；重启回 `0000`，param source=0 seq=0 | ✅ |
| A2 | 首次 commit → `source=1 seq=1` 重启保持 | commit 后及重启后：source=1 seq=1 degraded=0，key1=AABB | ✅ |
| A3 | 第二次 commit → `source=2 seq=2` | 重启后 source=2 seq=2，key1=AABB key2=10203040 | ✅ |
| A4 | 同值 set/commit 不写盘 | 再次 set 同值 commit 后 source=2 seq=2；`flash writes/erases` 增量 0 | ✅ |
| B1 | RUN+boot_ok=7+commit，重启仍 run | state phase=run last_diag=0 boot_ok=7 source=1 seq=1 degraded=0 | ✅ |
| B2 | FAULT→重启保留 phase/fault diag/boot_ok | 重启后 phase=fault last_diag=4 boot_ok=8 source=2 seq=2 | ✅ |
| B3 | 非法迁移被拒且不改状态 | IDLE→IDLE FAIL；FAULT→RUN FAIL；随后 scommit 返回 OK 且 source=2 seq=2 不变，`flash writes/erases` 增量 0 | ✅ |
| B4 | 未 commit 迁移重启丢失 | RAM 变 idle；重启回 fault（上次 commit 的 source=2 seq=2） | ✅ |
| C1 | 单份坏 → 回退 + degraded=1；commit 修复 | flip 活跃 B 后：param source=1 seq=1 degraded=1，state source=1 seq=1 degraded=1；param 改值 commit 与 state bootok=9 commit 后两区均 degraded=0（param source=2 seq=2，state seq=2） | ✅ |
| C2 | 两份坏 → 默认值/IDLE + degraded=1 | param source=0 seq=0 degraded=1 默认值；state phase=idle source=0 degraded=1 | ✅ |
| C3 | 空 Flash 首启为默认值 / IDLE / degraded=0 | `m5 wipe` 擦空后 RTS 冷启动再查：param source=0 seq=0 degraded=0，state phase=idle boot_ok=0 source=0 seq=0 degraded=0，键值 0000/00000000 | ✅ |
| D1 | 6 条内建命令输出逐字一致 | help/state/param/slot/diag/link 输出与契约正则逐项匹配（hex 回读校验） | ✅ |
| D2 | 参数错误/未知命令/超长行/恢复 | selftest：D2-unexpected-arg / unknown-cmd / line-too-long / recover 全 PASS | ✅ |
| D3 | 未接线 → `not attached` | selftest：state/param/slot/diag/link 5 条 not attached 全 PASS | ✅ |
| D4 | 分片/NUL/空行/无换行不执行 | selftest：D4-split-feed / nul-ignored / empty-line / no-newline-no-exec 全 PASS | ✅ |
| D5 | 扩展命令注册/重名/内建/表满/help 列出 | selftest：D5-register-rules / D5-help-custom（`custom: logdump a b c`）PASS | ✅ |
| E1 | 快照顺序与换行 | `line1\nline2\nline3\n`，records=3，truncated=0 | ✅ |
| E2 | 超长行截断 + truncated_lines | truncated_lines=1，text_bytes_total +128，行恰 128 字节 | ✅ |
| E3 | 溢出挤最旧行 + dropped_lines | 9×126B 行：records=8 bytes=1024 dropped_lines=1，快照最新 8 行 | ✅ |
| E4 | 快照只拷完整行 + truncated 标志 + 无副作用 | cap 8/7 → 6B + truncated=1；cap 2 → 0B + truncated=1；cap0/NULL → 0B；两次一致 | ✅ |
| E5 | clear 归零 | 全部计数 0，快照空，truncated=0 | ✅ |
| F1 | link 下发 state → 响应一致、结算 OK | PC `console --text state` → `state phase=run last_diag=0 boot_ok=7 source=1 seq=1 degraded=0`（64B）；帧校验：id=0x6000 total_len=64 total_blocks=1 data_blocks=1 seq_ok=True eot=1 errors=[]；设备 `link stats` xfer_ok=2 rx_crc_err=0 tx_err=0 | ✅ |
| F2 | link 下发 logdump → 快照响应、结算 OK | PC `console --text logdump` → `line one\nline two\n`（18B）；帧校验：id=0x6000 total_len=18 total_blocks=1 data_blocks=1 seq_ok=True eot=1 errors=[]；设备 `link stats` tx_bytes=82/2 次传输、tx_err=0 | ✅ |

## 三、执行方式

- 串口（WSL `/dev/ttyUSB0`，CH340 1.5 M）：`tools/board_m5m6_test.py`（A/B/C/D/E，含 RTS 硬件复位重启验证）
- CDC 回环（Windows COM9）：`tools/link_tool.py console --port COM9 --text "state"` / `--text "logdump"`
- 设备 shell：`m5 ...`（param/state 操作、flip 模拟坏份、wipe）、`m6 run/log/status/con/selftest`

## 四、备注

- `m6 selftest` 内置 21 项断言（D2–D5 + E1–E5），上板实测 pass=21 fail=0。
- `m5 status` 额外打印 `flash writes/erases` 计数，用于 A4/B3 的"不写盘/commit no-op"直接验证。
- F1/F2 的控制台模式下设备不发摘要文本，PC 工具改为对收到的 `axk_link` 流做帧级校验（meta 的 id/total_len/total_blocks、块号连续、EOT、CRC 校验无错），并配合设备 `link stats`（xfer_ok=2、tx_err=0、tx_bytes=82）。
- 重启用 RTS 硬件复位（芯片从 Flash 重新启动）：只证明"重启后从 Flash 重载"；**不**等价于真正拔电（不覆盖断电保持时间、写/擦中掉电），拔电与写中掉电未做，需要时补测。
- 发现并修正的一个实现问题：制品 `axk_link` 不会把元数据块交付到 `on_block`，因此控制台载荷缓冲不能依赖"元数据块"来清空；改为在每次新传输的首个数据块回调里按 `xfer_active` 清空。

> 本记录的完整报告版已归档到 AiPi-OS-Lib：`docs/board-test-m5-m6-report.md`（提交 7e5bd69）。
