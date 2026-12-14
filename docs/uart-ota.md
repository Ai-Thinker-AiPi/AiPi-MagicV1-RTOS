# UART OTA（免 BOOT 升级）· 归档说明

> 状态：历史上以 **2 Mbaud** 验收并归档（2026-12-09，实机 50/50 通过）；
> 2026-12-10 控制台/OTA 改为 **1.5 Mbaud** 后重新回归，见 §4 与 §6。
> 相关提交：`c3447bf` … `df3413c`

## 1. 目标

用 `make ota COMX=/dev/ttyUSB0` 直接升级运行中的固件，不再按 BOOT / 进 ISP。

## 2. 组成

| 文件 | 职责 |
|---|---|
| `app/boot/axk_boot_ota.c` | 启动窗口（1.5 s）等 `AXKOTA1`；擦非活动 FW bank；2 KB 分块收、每块回 `K`；**首块即验 BFNP/FCFG 镜像头**；CRC32 + 落盘后头部复验；`AXKOTA:OK bank=<n>` 回报目标 bank；翻分区表并复位 |
| `tools/axk_ota.py` | DTR 复位、握手、本地镜像头预检、分块下发、抗干扰 ACK、进度条、**banner + bank 断言**；`--count N` 压测 |
| `Makefile` | `ota` 目标：自动定位工具链 → 编译默认板 → 串口升级 |
| `docs/ota-resource-budget.md` | RAM/Flash 预算与评审结论 |

## 3. 使用

```bash
# 首次装机（唯一需要 BOOT 的一次）：按住 BOOT → 点 RST → 松开
make flash CHIP=bl618dg BOARD=board/magicv1 COMX=/dev/ttyACM0 BAUDRATE=1500000

# 后续升级：与 make flash 同一套参数（COMX / BAUDRATE）
make ota COMX=/dev/ttyUSB0
make ota COMX=/dev/ttyUSB0 COUNT=50   # 压测
```

> 升级协议跑在**控制台串口**上，`--baud` 必须等于固件当前的 `CONFIG_CONSOLE_UART_BAUDRATE`：
> 2026-12-10 起为 **1 500 000**（仓根 `defconfig`，实际线速率 1.4815 Mbaud；`make ota` 默认值已同步）。
>
> **跨波特率那一次的已知现象**：下发仍按「旧固件」的速率进行；新固件复位后按新速率打印启动横幅，
> 上位机若还按旧速率读，就会等不到 `Hello, AiPi-MagicV1!` 而报 `no banner after reboot` ——
> 此时镜像其实已经写成功（`AXKOTA:OK` 已收到），改按新速率重开串口即可看到横幅。
> 不想看到这条假失败，这一次改用 ISP 烧录（`make flash`，需按 BOOT）。

## 4. 验收记录（2 Mbaud 基线，2026-12-09）

| 项 | 结果 |
|---|---|
| 50 次连续升级 | **50/50 PASS**，平均 3.32 s/次 |
| 吞吐 | 159 KB/s（2 Mbaud，2 KB 分块） |
| RAM 增量 | +2,128 B（预算 2.5 KB） |
| Flash 增量 | +2,016 B（预算 2.5 KB） |
| 动态分配 | 无 |

### 1.5 Mbaud 回归（2026-12-10）

| 项 | 结果 |
|---|---|
| 连续升级 | **5/5 PASS**（CH343 `1a86:55d3` → `/dev/ttyACM0`，`make ota COMX=/dev/ttyACM0 COUNT=5`） |
| 单次耗时 | **3.56 s**（镜像 87,584 B；传输约 0.8 s，其余为握手窗口、擦除、校验与复位后横幅校验） |
| 失败形态 | 仅剩「设备被拔/被占用」这类环境错误（`No such device`、`multiple access`） |

> 改造前同一套硬件上是 2/5（`no SEND`，报文头错位）；改法是 READY 之后设备先排空 FIFO、主机等 150 ms 再发「魔数 + 报文头」，见 §5。

## 5. 协议

```text
主机：DTR 低脉冲复位 → 反复发 "AXKOTA1"
设备：AXKOTA:READY
设备：排空接收 FIFO（60 ms 静默窗口，丢掉握手期残留的魔数字节）
主机：等 150 ms → 再发 "AXKOTA1" + u32 长度 + u32 CRC32（小端）
设备：AXKOTA:SEND
主机：每 2 KB 一块 → 设备回 "K"（首块设备校验 BFNP/FCFG，非 BL618 镜像立即 ERR-IMG）
设备：CRC32 一致 + 落盘后头部复验通过 → AXKOTA:OK bank=<n> → 复位进入新 bank
主机：等 "Hello, AiPi-MagicV1!" → 等 "[boot] fw bank=<n>"，断言与 OK 回报的一致
失败：AXKOTA:ERR-{PT,LEN,IMG,ERASE,RX,WRITE,CRC,READ,VERIFY,PTUPDATE}
```

## 6. 已知边界

- 首次必须 ISP；OTA 宿主本身不能自举；
- 写 Flash 期间掉电未做 soak；
- 只验证了同镜像升级，未验证跨版本/压缩镜像；
- **成功率**：改造前 1.5 Mbaud 下实测 2/5（`no SEND`，报文头错位）；改成「READY → 设备排空 FIFO（60 ms）→ 主机等 150 ms → 魔数 + 报文头」后 **5/5 PASS、3.56 s/次**。其他波特率一律 0/N（设备控制台就是 1.5 Mbaud），别为 ISP 降速后接着跑 OTA
- 主机会丢弃设备在失败窗口里的输出（已改为把 `AXKOTA:ERR-*` 摘出来打进错误信息，便于定位）
- 升级期间串口必须**独占**：`tools/attitude/server.py`、Seahi Serial 分栏都会占住设备，`make ota` 会直接报 `could not open port` 或设备侧 `multiple access`；升级前先 `fuser -v "${COMX:-/dev/ttyUSB0}"` 确认没人占用。

## 7. 镜像门禁与成功判据（2026-12-14）

无线 OTA 与 `make ota` 写的是**同一个非活动 bank**，所以写入链路必须先在这里验干净。

**镜像门禁（三道）**

1. **主机侧预检**：镜像 < 16 B 或开头不是 `BFNP`/`FCFG` → 直接拒绝下发（0.00 s 失败，不发一个字节）；
2. **设备侧首块校验**：收到第一块 2 KB 就验 `BFNP`（0x00）+ `FCFG`（0x08）→ 不合法立即 `AXKOTA:ERR-IMG`，
   **不写、不切 bank**（避免 1.8 MB 垃圾刷进 Flash 再把设备切过去变砖）；
3. **落盘后复验**：CRC 通过后再从 Flash 读回头 16 字节验一次头，防"CRC 对但写错地址/写坏头"。

**成功判据（旧固件无法冒充）**

- 设备 `AXKOTA:OK` 现在带目标 bank：`AXKOTA:OK bank=1`；
- 新固件启动横幅带 bank：`[boot] fw bank=1 ver=0.1.0-dev build=<编译时间>`；
- 主机断言二者一致（不一致 → `bank 不一致：设备回报 1，实际起在 0`），并打印 `ok bank=<n>`。
  只看 `Hello, AiPi-MagicV1!` 分不清"真升级"和"没换 bank"——旧固件打印的是同一句。

**实测（2026-12-14，1.5 Mbaud）**

| 用例 | 结果 |
|---|---|
| 连续 3 轮 `make ota COUNT=3` | **3/3 PASS**，35.3–35.6 s/轮，bank 逐轮翻转（0→1→0） |
| 坏镜像（4 KB 0xAA，跳过主机预检走设备门禁） | **`no block ACK @0/4096: AXKOTA:ERR-IMG`**，2.4 s 失败，bank 不变、板子照常启动 |
| 坏镜像（默认路径） | 主机侧 0.00 s 拒绝，不发数据 |


## 8. 启动回滚与断点续传（2026-12-14）

### 8.1 启动回滚（起不来自动退回上一个 bank）

记录放在**分区表之外的空闲 Flash**（`0x600000`，FW1 结束处），4 KB 一个扇区，
扇区内按 36 B 一条**追加**写（113 条一条不擦），带 magic/version/seq/CRC。

流程：

1. OTA 写完、翻 bank 之前登记 `PENDING`（bank/镜像长度/CRC + 上一个 bank 的长度），然后复位；
2. 每次启动 `axk_ota_meta_boot_begin()` 先跑：`PENDING` 就把 `tries+1`，并打印
   `[ota] 启动尝试 n/3`；
3. 跑到 10 s（`tick==200`）才 `axk_ota_meta_confirm()`，打印 `[ota] 启动已确认`；
4. `tries` 超过 3 → 把分区表 `active_index` 切回上一个 bank（并恢复它的 `len`）、
   打印 `[ota] bank=X 连续 3 次未确认启动 → 回滚到 bank=Y` 后复位。

**实测（串口日志，2026-12-14）**

```
[I] [ota] meta: state=1 bank=1 tries=0 ...
[W] [ota] 启动尝试 1/3（bank=1，还差 2 次未确认就回滚）
[W] [ota] 启动尝试 2/3（bank=1，还差 1 次未确认就回滚）
[W] [ota] 启动尝试 3/3（bank=1，还差 0 次未确认就回滚）
[E] [ota] bank=1 连续 3 次未确认启动 → 回滚到 bank=0（len=0）
[E] [ota] 已回滚，复位进入 bank=0
[I] [ota] meta: state=2 bank=0 tries=0 ...
[I] [boot] fw bank=0 ver=0.1.0-dev build=Dec 14 2026 15:21:21   ← 起的是另一个 bank 的旧固件
```

测试钩子：`ota testfail on`（把记录摆成"待确认 + test_fail"，之后每次启动到 10 s 主动停住，
模拟新固件起不来）；`ota testfail off`、`ota info`、`ota confirm`。

**边界**：回滚依赖"新固件至少能跑到 `main()` 第 10 秒"。如果新镜像连 `main()` 之前的
boot2/SDK 初始化都过不去，本机制观察不到——那需要一级 loader 参与，属后续工作。

### 8.2 断点续传（OTA 中断后续传）

- 设备每 512 KB 把进度（`tx_off`）追加写进元信息扇区，**写完再回 ACK**
  （反过来会让主机下一块灌进 UART 造成溢出，实测会在 256 KB 处稳定失败）；
- 主机下次握手时若镜像的 **长度 + CRC32** 与记录一致、且 `tx_off` 合法（2 KB 对齐），
  设备不回 `AXKOTA:SEND` 而是回 `AXKOTA:RESUME <off>`，主机从该偏移继续发；
- 设备会先把已写入的前缀从 Flash 读回来重算 CRC，整包 CRC 仍必须对得上，
  最后一道 `ERR-CRC`/`ERR-IMG` 门禁不变（对不上就不切 bank）。

**实测**

```
[2/4] 断点续传：设备已有 524288 B，从该处继续
[01/1] PASS 24.04s ok bank=0        （整包下发是 30.7 s）
```

> **前置条件（2026-12-14 已解决）**：续传要求镜像逐字节没变。此前 `make ota` 每次
> 重链接产出的字节不同（CRC 变化），跨两次 `make ota` 不会续传；现已把构建做成
> **可复现**（见 §10.2），同源码两次构建 CRC 一致，所以"中断后重跑 make ota"会真正续传。

## 9. 掉电/复位 soak（2026-12-14）

真掉电没法自动化，用 **RTS 复位脉冲**近似"掉电后重上电"：在升级的各个阶段把芯片硬复位，
Flash 内容就停在被打断的那一刻。**边界**：RTS 复位不会让正在进行的 Flash 页写"半截落盘"
（页写是原子的），所以它验证的是"复位打断"，不是"写入过程中电压跌落"。

### 9.1 工具

```bash
# 固定镜像（不要用会重新编译的路径，否则续传/CRC 判据会变）
cp build/build_out/AiPi-MagicV1_bl618dg_ap.bin /tmp/pinned.bin
python3 tools/ota_soak.py --port /dev/ttyUSB0 --baud 1500000 --image /tmp/pinned.bin --rounds 10
```

- `tools/axk_ota.py --reset-at <pct>`：测试钩子，传输到该百分比时发 RTS 脉冲；
  `0` = 擦除/握手窗口，`100` = 数据发完、设备正在校验/翻分区表的窗口；
- `tools/ota_soak.py`：按 **erase → mid → late → verify → confirm** 五种阶段轮转，
  每轮先用 `ota clearmeta` 清掉续传进度强制整包，再做不变量判定。

**每轮断言**

1. 打断后板子必须能启动（打印 `[boot] fw bank=`）→ 否则 `BRICK`；
2. 没收到 `AXKOTA:OK` 时，bank 变化只允许发生在"翻完 bank、还没回 OK"的合法窗口
   （此时元信息必须是 `state=1` PENDING）→ 否则 `SWITCHED-WITHOUT-OK`；
3. 收到 OK 时，启动的 bank 必须等于 OK 回报的 bank → 否则 `WRONG-BANK`。

### 9.2 实测（2026-12-14）

| 批次 | 轮数 | 结果 |
|---|---|---|
| 首轮试跑（随机阶段） | 6 | 6/6 PASS |
| 随机阶段扩展 | 12 | 12/12 PASS |
| 五阶段轮转（含 verify/confirm） | 5 | 5/5 PASS |
| 五阶段轮转扩展 | 10 | 10/10 PASS |

**合计 33 轮零失败**，收尾的完整 OTA 每次都 PASS。其中 `verify` 阶段实打实命中了
"翻完 bank 但还没回 OK" 的窗口：

```
[04/10] verify  reset_at=100.0% ok_bank=no pre=1 post=0 -> PASS(flip-window 1->0)
        [I] [ota] meta: state=1 bank=0 ... prev_len=1850944
```

即：复位发生在切 bank 之后、OK 之前，设备起的是新 bank（镜像已通过 CRC 校验），
元信息是 PENDING，随后 10 s 确认——行为正确。

`confirm` 阶段验证的是"升级成功后 10 s 确认窗口内复位"：下次启动会多计一次尝试
（`[ota] 启动尝试 1/3`），仍然正常启动新固件。

**顺带观察**：1.5 Mbaud 下偶发 `no block ACK`（本次 30 余次升级里出现 ≤4 次，
分布在 2.9%~64%），重试即过——属链路/USB 侧偶发，不是 OTA 逻辑错误；真要压干净，
需要给传输加"块级重传"，见后续工作。

## 10. 失败自动重试 + 可复现构建（2026-12-14）

### 10.0 测试环境（重要前提）

当前台架用的是**无线串口调试器**（串口跑在无线桥上），链路本身有随机延迟与丢字节，
所以 `no block ACK` 属**环境噪声**、不是固件缺陷：表现为随机出现在 2.9%~94% 之间、
每次重试都能过，且换一段时间的失败率与负载无关。

对策（都已实现）：主机每 128 KB 让 0.5 s 避开设备写元信息的窗口 + 失败自动重试续传。
**正式出货前的烧录与验收建议改有线**：无线桥的抖动虽被重试兜住，但会拉长单次升级
时间（实测同一镜像 25 s ~ 65 s 不等），也不适合做定时/无人值守的升级。

### 10.1 失败自动重试（复用断点续传）

`tools/axk_ota.py` 默认 `--attempts 3`：单次传输失败（`no block ACK` / 超时 / 断链）时，
自动复位 → 重新握手 → 设备回 `AXKOTA:RESUME <off>` → 从断点接着发。
设备每 512 KB 落一次进度，所以最坏只重发最后 512 KB，而不是整包。

**实测（同一晚的真实偶发）**

```
[retry] 第 1 次中断：no block ACK @1740800/1850944: timeout —— 复位后按断点续传重试
[2/4] 断点续传：设备已有 1572864 B，从该处继续
[01/1] PASS 40.77s ok bank=1（第 2 次尝试成功）
```

另一次跨 `make ota` 的实测：中断后重跑 → `设备已有 524288 B` → **PASS 65.57 s（第 3 次尝试成功）**
（当晚 USB 侧抖动偏多，重试机制把 2 次 ACK 超时都吸收掉了）。

### 10.2 可复现构建

两次 `make` 出来的镜像必须逐字节一致，续传的 CRC 判据才成立。三处改动：

1. **时间戳来源**：SDK 的 `board.c` 会把 `"Build:" __TIME__ ", " __DATE__` 编进镜像；
   仓根 `Makefile` 里 `export SOURCE_DATE_EPOCH ?= 1765000000`，GCC 据此固定
   `__DATE__`/`__TIME__`（SDK 子仓库不动）；
2. **LTO 随机种子**：`CMakeLists.txt` 加 `-frandom-seed=0x4d5656`（compile + link）；
3. **固件标识**：启动横幅原来是 `build=__DATE__ __TIME__`（每次重编都变），
   改为 `commit=<git 短 hash>`（CMake 用 `git rev-parse --short HEAD` 生成 `AXK_FW_COMMIT`）。

**验证**：`make clean && make` → `cp bin r1` → `make` → `cp bin r2`，两个文件逐字节相同
（CRC 都是 `6a7515f3`）；改动前同样的操作会有 4–9 字节差异（就是 Build 时间串）。

**代价/边界**：固件里 `Build:` 一行永远显示 `2026-01-06 05:46:40`（`SOURCE_DATE_EPOCH`
对应时刻），现场识别版本请用横幅里的 `commit=`。
