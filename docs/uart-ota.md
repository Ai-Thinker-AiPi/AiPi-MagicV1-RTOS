# UART OTA（免 BOOT 升级）· 归档说明

> 状态：历史上以 **2 Mbaud** 验收并归档（2026-12-09，实机 50/50 通过）；
> 2026-12-10 控制台/OTA 改为 **1.5 Mbaud** 后重新回归，见 §4 与 §6。
> 相关提交：`c3447bf` … `df3413c`

## 1. 目标

用 `make ota COMX=/dev/ttyUSB0` 直接升级运行中的固件，不再按 BOOT / 进 ISP。

## 2. 组成

| 文件 | 职责 |
|---|---|
| `app/boot/axk_boot_ota.c` | 启动窗口（1.5 s）等 `AXKOTA1`；擦非活动 FW bank；2 KB 分块收、每块回 `K`；CRC32 回读校验；翻分区表并复位 |
| `tools/axk_ota.py` | DTR 复位、握手、分块下发、进度条、banner 校验；`--count N` 压测 |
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
主机：每 2 KB 一块 → 设备回 "K"
设备：AXKOTA:OK → 复位进入新 bank
失败：AXKOTA:ERR-{PT,LEN,ERASE,RX,WRITE,CRC,READ,VERIFY,PTUPDATE}
```

## 6. 已知边界

- 首次必须 ISP；OTA 宿主本身不能自举；
- 写 Flash 期间掉电未做 soak；
- 只验证了同镜像升级，未验证跨版本/压缩镜像；
- **成功率**：改造前 1.5 Mbaud 下实测 2/5（`no SEND`，报文头错位）；改成「READY → 设备排空 FIFO（60 ms）→ 主机等 150 ms → 魔数 + 报文头」后 **5/5 PASS、3.56 s/次**。其他波特率一律 0/N（设备控制台就是 1.5 Mbaud），别为 ISP 降速后接着跑 OTA
- 主机会丢弃设备在失败窗口里的输出（已改为把 `AXKOTA:ERR-*` 摘出来打进错误信息，便于定位）
- 升级期间串口必须**独占**：`tools/attitude/server.py`、Seahi Serial 分栏都会占住设备，`make ota` 会直接报 `could not open port` 或设备侧 `multiple access`；升级前先 `fuser -v "${COMX:-/dev/ttyUSB0}"` 确认没人占用。
