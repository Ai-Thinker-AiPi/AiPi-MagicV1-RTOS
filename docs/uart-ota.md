# UART OTA（免 BOOT 升级）· 归档说明

> 状态：**已完成并归档**（2026-12-09）· 实机 50/50 通过
> 相关提交：`c3447bf` … `df3413c`

## 1. 目标

用 `make ota COMX=/dev/ttyACM0` 直接升级运行中的固件，不再按 BOOT / 进 ISP。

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
make flash CHIP=bl618dg BOARD=board/magicv1 COMX=/dev/ttyACM0 BAUDRATE=2000000

# 后续升级
make ota COMX=/dev/ttyACM0
make ota COMX=/dev/ttyACM0 COUNT=50   # 压测
```

## 4. 验收记录

| 项 | 结果 |
|---|---|
| 50 次连续升级 | **50/50 PASS**，平均 3.32 s/次 |
| 吞吐 | 159 KB/s（2 Mbaud，2 KB 分块） |
| RAM 增量 | +2,128 B（预算 2.5 KB） |
| Flash 增量 | +2,016 B（预算 2.5 KB） |
| 动态分配 | 无 |

## 5. 协议

```text
主机：DTR 复位 → "AXKOTA1"
设备：AXKOTA:READY
主机：u32 长度 + u32 CRC32（小端）
设备：AXKOTA:SEND
主机：每 2 KB 一块 → 设备回 "K"
设备：AXKOTA:OK → 复位进入新 bank
失败：AXKOTA:ERR-{PT,LEN,ERASE,RX,WRITE,CRC,READ,VERIFY,PTUPDATE}
```

## 6. 已知边界

- 首次必须 ISP；OTA 宿主本身不能自举；
- 写 Flash 期间掉电未做 soak；
- 只验证了同镜像升级，未验证跨版本/压缩镜像；
- 升级期间串口必须独占（先停 Seahi Serial 监控）。
