# R627（2026-12-13）：修 R626 未根治的坚果云 M4A 续段崩溃 —— m4a drain 超时 15s→60s

## 现象
b593 板端实测（阿龙 17:32「坚果云 M4A 又崩溃了」，抓日志 `captures/log-heap-verify-20261213_1730/`）：
`f061(uptime=791s) → f063(uptime=8s)`，`reset=程序异常 Panic`，崩点 `核1 PC=0x00000000`。

## 根因链（崩溃前恢复的 64 条日志）
- `774s m4a range session 0-20479`（跳封面只读前 20KB 头部；封面跳过已生效，与本次崩溃无关）
- `775s m4a drain large remaining 5137071 (R626 reuse)` —— R626 放开了 65536 上限，敢 drain 5MB
- `790s drain timeout left 2658991` —— **drain 固定 15s 超时，5MB 只读掉约 2.5MB**
- `790s cannot drain/reuse, reconnect` —— 超时 return false，回退 delete+new 重建官方 TLS
- `791s range 145950 connected 0ms + R596 又开 lane slots=6/6` —— 反复分配/重建
- `核1 PC=0` —— 堆被写坏后跳空指针

R626 只放宽了"能不能 drain"的 65536 上限，没解决"drain 来不及"的 15s 超时，所以超时后仍走 delete+new，崩溃没根治。

## 改动
只改 `ats-mini/libraries/ESP32AudioI2S/src/Audio.cpp` 的 `Audio::drainRangeResponse()`：
- 超时值由固定 `15000` 改为 `m_f_m4aRangeSession ? 60000 : 15000`（m4a 60s、其它 15s）
- WARN 日志带上 limit 值；对应注释同步

按实测约 170KB/s，5MB 需约 30s，60s 留一倍余量，让 drain 读完成功复用连接、不再 delete+new。

## 边界
- 只动这一个函数。连接 `DirectClient`/stream 路径、WAV/mp3/电台/播客/本地、堆、解码、变频、取流主循环、封面逻辑一律不碰。
- `drainRangeResponse()` 只被 m4a 会话的 httpRange 调用，非 m4a 该位恒 false，超时仍 15s，零影响。
- 内部堆(SRAM)/外部堆(PSRAM) 分配零改动。

## 状态
已改未编译（阿龙 17:37「按上面的修改建议改，我试试」，先交源码）。备份 `backup/backup_pre_r627_drain_timeout_20261213_1738/`。
待编译刷机实测：坚果云 M4A 续段不崩 + WAV 无回归。
