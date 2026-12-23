# 低频率任务调度器（`axk_lowfreq`）

## 目标与边界

把“每 500ms/1s 轮询一次”的小任务从独立 FreeRTOS 任务收敛成**一个共享 worker + 多个作业**，
并在任务描述符上做作业级状态机，减少常驻栈和无效唤醒。

- `vTaskSuspend()` **不释放栈/TCB**，本模块不用它；挂起是作业状态 `SUSPENDED`。
- 所有 tick 必须**非阻塞、短执行**。会同步等网络/串口、最长可达数百 ms~15s 的逻辑（WiFi、SNTP、LAN OTA、
  CH_DDCP poll）留在自己的任务里，不迁入本 worker。
- 固定静态槽 `AXK_LOWFREQ_MAX_JOBS=8`，作业表无动态分配（worker 本身由 xTaskCreate 从 FreeRTOS 堆建一次）。
  共享 worker 栈 4KB，优先级 `tskIDLE_PRIORITY+2`。
- `period_ms` 必须 `1..0x7FFFFFFF`（signed diff 比较上限）；worker 单次最长睡 60s，更长周期分段睡，
  避免 1kHz 下 `pdMS_TO_TICKS` 的 uint32 溢出。
- tick 内可调 `axk_lowfreq_suspend()` 自挂起；初始化后不工作的作业应直接 `SUSPENDED`，不靠空醒来轮询。
- 约束仍是“tick 非阻塞”。共享 worker 被某个 tick 卡住会连带停住 diag 喂狗；例如 CH9438 驱动原有
  `s_ch_spi_lock` 是 `portMAX_DELAY`、SPI poll 访问没有超时上界，这是既有驱动风险，共享化后影响面扩大，
  需要避免把其它可能无限等待的接口加进来。

## 状态机

```
UNUSED ──register──> WAITING ──到 due/step──> RUNNING ──tick 返回且未挂起──> WAITING
                         │                      │
                     suspend                suspend（含 tick 内自挂起）
                         v                      v
                     SUSPENDED <────────────────┘
                         │ resume（due=now，唤醒 worker）
                         v
                      WAITING
```

实现（`app/core/axk_lowfreq.c/.h`）：

- `axk_lowfreq_start()`：幂等的 worker 启动。
- `axk_lowfreq_register(name, period_ms, tick, ctx)`：静态槽注册，初始 WAITING，首次 due=now+period。
- `axk_lowfreq_suspend()/resume()`：作业级挂起/恢复（只接受本调度器注册的句柄）。
- `axk_lowfreq_step(now_ms)`：到期调度核心；tick 执行期间不持有任何锁。tick 如果自挂起，返回后不会被
  重新排成 WAITING。
- worker：`ulTaskNotifyTake` 睡到最近 due（或注册/恢复的 notify）；无等待作业时无限期阻塞。
- 每次 tick 完成后置 `due = 完成时刻 + period`；任何迟到（包括迟到 < 一周期）都不补拍连跑，
  因此不会出现两个 tick 紧挨着执行导致计数跳拍。
- 每 10s 打一行 `[lowfreq] jobs=N stack_free=X words` 供栈水位验收。

## 已迁入的作业

| 作业 | 周期 | 原任务栈 | 迁移后行为 |
|---|---:|---:|---|
| `diag` | 1000ms | 2048B（原 `diag` 独立任务） | 始终 WAITING；每拍心跳/自检/喂狗/10s快照，逻辑不变 |
| `ch9438lp` | 500ms | 4096B（原 `axk_ch9438lp`） | 默认 `s_ch_auto=false` → 注册后 SUSPENDED；`ch9438 auto on` resume，`auto off` suspend；上下文搬到持久结构体 |

- 移除两个独立任务栈 **2048+4096=6144B**，新增共享 worker **4096B**，净少 **2048B** 栈预留；
  另外少了 2 个任务的 TCB/控制块。若实测水位余量足，后续可再下调 worker 栈。
- `axk_lan_ota`（poll 一次 HTTP 最长 5s）、`axk_sntp`（DNS/UDP 阻塞）、`axk_wifi`（连接状态等待）、
  `axk_ch_ddcp_poll`（串口调用最多 300ms）、`ccpwr`/`rgbled`/`wfg_portal`（事件驱动专用任务）**不迁入**，
  避免一个阻塞 tick 拖住喂狗和其它作业。
- 仅迁纯周期非阻塞逻辑；`diag` 保留 `tskIDLE_PRIORITY+2` 等效优先级，ch9438 lp 从 +1 升到共享 worker 的 +2
  （后者 tick 很短，且默认挂起、只在用户开 auto 后运行）。

## 主机单测（`make test-host`）

`tests/host/test_lowfreq.c`（直接 include 调度器实现 + FreeRTOS 最小桩，时间可注入）：

- **40 checks**：注册/首次 due、周期推进、到期不跑/重复不跑、挂起后 `wait_ms=NO_DEADLINE` 且不调度、
  resume due=now+wake、resume 幂等、tick 内自挂起保持 SUSPENDED、恢复后再挂起、多作业到期顺序、
  迟到<周期时完成后重排且不连跑、逾期不补拍、周期0/>INT32_MAX拒绝、8 个静态槽满后拒绝第 9 个、空句柄安全。
  说明：FreeRTOS tick 换算/worker 循环仍主要靠代码走查，mock 的临界区/notify 为空实现；大周期 clamp 已读码核对。
- 与既有 DDCP 61 checks + 卡片模型 19 checks 一起：`make test-host` 共 **120 checks 全 PASS**（-Werror）。
