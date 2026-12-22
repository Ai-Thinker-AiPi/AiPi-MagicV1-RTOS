# SNTP 网络对时（2026-12-22）

需求：每次上电联网成功后识别一次时间误差，决定是否更新 RTC。

## 触发

- `axk_wifi_mark_got_ip()`（GOT IP 事件与 netif 轮询兜底都会到这里）在末尾调 `axk_sntp_on_got_ip()`：
  只做 `xSemaphoreGive(s_axk_sntp_req_sem)` → 不阻塞、不在 lwIP 回调里做 DNS/UDP。
- `main()` 在 `axk_wifi_start()` 之后调 `axk_sntp_init()` 创建 4KB 后台任务（tskIDLE_PRIORITY+2）。
- 每次 GOT IP（上电自带凭据连上 / 配网成功 / 重连）都会触发一次；不是只跑一次全局。

## 取时（自写 raw-UDP NTP，不把 lwIP apps/sntp 编入）

- `app/wireless/axk_sntp.c`：48 字节 NTP 请求（LI=0,VN=4,Mode=3），UDP 123；
  解析 transmit timestamp（偏移 40..43 大端 NTP 秒）− 2208988800 → Unix epoch（UTC）。
- 服务器轮询：`ntp.aliyun.com` → `ntp1.aliyun.com` → `pool.ntp.org` → `time.apple.com`。
  DNS 用 lwIP `dns_gethostbyname`（调用在 `LOCK_TCPIP_CORE()` 内，回调在 tcpip 线程只写 flag）。
  DNS 每台等 2.5s、NTP 响应每台等 2.5s；一轮 4 台都失败 → 8s 后重试，最多 3 轮 →
  放弃等下一次 GOT IP（全程只是后台任务里的 vTaskDelay 轮询，不阻塞 UI/配网）。
  每次解析前清 flag，超时迟到的回调被下一次的 flag 重置丢弃。

## 比较与写 RTC

- `axk_rtc_read(&tm)` 读 BM8563；**RTC 存本地时间 Asia/Shanghai（UTC+8）**。
  比较：`rtc_utc = fields_as_epoch(tm) - 8h`；`diff = ntp_epoch - rtc_utc`。
- **阈值 2s**：`|diff| > 2` → 写 RTC；否则 skip（不动 RTC）。
  日志：
  `[sntp] got 2026-12-22 03:10:17 UTC (epoch 1797909017); rtc 2025-12-07 00:10:22 (as UTC 2025-12-06 16:10:22); diff=32871595s -> update RTC`
  `[sntp] got ... diff=0s -> skip RTC (<=2s)`
- 写 RTC：新 `axk_rtc_write(&tm)`（BM8563 0x02..0x08 一次 8 字节写：秒 bit7 VL 清 0、BCD、
  wday 0..6、年 2000..2099；I2C 总线锁 + 写后 axk_rtc_read 回读比对，失败返回 -1）。
  写入值 = NTP UTC epoch + 8h 再拆本地字段；成功后日志 `[sntp] RTC updated -> ... (UTC+8; wday=…)`。
- 日期/epoch 用 Howard Hinnant days_from_civil / civil_from_days（不依赖 newlib 时区/ timegm）。

## 使用时长联动

`axk_app_service_usage_seconds() = RTC 秒 − 首次使用时间`。RTC 被改了 diff 秒后：
- 若已有 first（非 0）：`first += diff`（`axk_app_service_usage_first_set`）→ 使用时长不变；
  日志 `[sntp] usage_first shifted by <diff>s -> <new> (usage duration unchanged)`。
- 若没有 first：调 `axk_app_service_usage_first_ensure()` 补记当前 RTC 秒。
（注意：若 RTC 被回拨到早于已记录的 first，开机时 usage_first_ensure 会先把 first 设为
 回拨后的 now —— 之后的 SNTP 会把 first 平移同样的 diff，使用时长从那一刻重新计时。）

## 实测（板子：FAE@Seahi_5G ch149，Windows 路由器）

1. 首次（RTC 仍是编译时间 2025-12-07，NTP 当前时间 2026-12-22）：
```
[I] [wifi] GOT IP(event), rssi=-30 dBm ch=149
[I] [sntp] response from ntp.aliyun.com
[I] [sntp] got 2026-12-22 03:10:17 UTC (epoch 1797909017); rtc 2025-12-07 00:10:22 (as UTC 2025-12-06 16:10:22); diff=32871595s -> update RTC
[I] [sntp] RTC updated -> 2026-12-22 11:10:17 (UTC+8; wday=2)
```
2. 已同步后再次 GOT IP（重启后自动连上）：
```
[I] [sntp] got 2026-12-22 03:11:33 UTC (epoch 1797909093); rtc 2026-12-22 11:11:33 (as UTC 2026-12-22 03:11:33); diff=0s -> skip RTC (<=2s)
```
3. 用临时钩子把 RTC 拨回 2025-12-07（wifi rtcbad）→ 复位 → 联网：
```
[I] [sntp] got 2026-12-22 03:17:34 UTC (epoch 1797909454); rtc 2025-12-07 00:10:31 (as UTC 2025-12-06 16:10:31); diff=32872023s -> update RTC
[I] [sntp] RTC updated -> 2026-12-22 11:17:34 (UTC+8; wday=2)
[I] [sntp] usage_first shifted by 32872023s -> 851253453 (usage duration unchanged)
```
（验证钩子 `wifi prov/usage/rtcbad` 测完已删，不在提交内。）

## 失败处理

- DNS 失败 → `[sntp] dns <name> failed`，换下一台；无响应 → `[sntp] ntp <name> no response`；
  wifi 掉线 → 本轮中止，8s 后重试（仅当仍在线）；3 轮失败 → `give up this round (will retry on next GOT IP)`。
- 失败不写 RTC、不阻塞配网/UI/状态机（SNTP 独立任务，睡眠等信号量）。
