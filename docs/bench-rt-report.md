# 实时性台架报告

- 数据来源：/mnt/c/Users/Seahi/AppData/Local/Temp/bench3.txt
- 生成时间：2026-12-09 22:11:26
- 环境：tick_hz,1000,period_ms,10,iterations,20000[0m

## 指标

| 指标 | 样本 | min | max | mean | p50 | p99 | 阈值(max/p99) | 判定 |
|---|---|---|---|---|---|---|---|---|
| switch_latency | 20000 | 0 | 4 | 0 | 1 | 1 | 50/30 | ✅ |
| mutex_cycle | 20000 | 0 | 16 | 0 | 1 | 1 | 20/10 | ✅ |
| periodic_jitter | 2001 | 0 | 790 | 0 | 4 | 4 | 2000/1000 | ✅ |
| clock_drift | 200 | 0 | 4 | 3 | 4 | 4 | 50/20 | ✅ |

## Soak 观测

- t_s,5,stack_left,559[0m
- t_s,10,stack_left,559[0m
- t_s,15,stack_left,559[0m
- t_s,20,stack_left,559[0m

## 结论

**全部达标**
