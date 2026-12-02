# R191j 网络电视：音频断流触发「重启 Wi-Fi」导致看门狗/panic 反复重启（已修）

## 现象
进入网络电视后板子反复崩溃重启。`/log` 显示 `reset=中断看门狗`、
`restored=24`（连续 8 次 interrupt watchdog + 1 次 panic `0x421A7619`
= `esp_pbuf_free` heap 损坏）。

## 根因（日志 newest-first 倒读）
```
98s  tv 视频已连接=1                      视频 WiFiClient 正在读 25fps 流
99s  aud connecttohost 8081/audio failed  推流音频掉线
99s  net 第 1 次重连：重启 Wi-Fi（网络电视）  ← 崩溃触发点
→ IWDT / panic 反复重启
```
电视音频走 `netRadioPlayUrl(owner=0)`，失败后进入 NetRadio 通用重试链；
`netRadioRestartLink()` 无条件调 `netRequestConnect()` 拆 STA 重连，把视频
正在读的 socket 一起拆掉。音频重连任务与视频收流并发操作非线程安全的
LWIP → pbuf/heap 损坏 → 中断看门狗/panic。

`owner=0` 普通电台也用，无法据此区分电视，必须显式标志。

## 修复
- `NetRadio.cpp/.h`：新增 `netRadioSetTvActive(bool)` 与 `tvAudioActive` 标志；
  `netRadioRestartLink()` 见标志为真时**跳过 `netRequestConnect()` 及等 WiFi
  的循环**，直接返回。上层仍按 5/10/15 秒节奏重试 `connecttohost`，推流恢复
  即可自动续上音频。电视模式下 WiFi 本来就是通的（视频在传），拆它只会两败俱伤。
- `NetTV.cpp`：`netTvEnter()` 置位、`netTvExit()` 在停音频前清除标志；普通电台/
  网盘/播客播放不受影响，保留原有「重启 Wi-Fi」重连机制。

## 验收
音频流掉线时点电视：板子不再重启、不 panic，视频继续播放；推流音频恢复后
电视音频自动续上。普通网络电台断网重连行为不变。
