# R505：网络播放起播门槛统一降到 6KB

阿龙要求「把起播设置为 6KB」。R504 刚把播客切下一集的准备窗口放到 9KB，普通起播/点播/电台/文件仍是 10KB；本轮按阿龙拍板把**所有起播路径**统一到 6KB。

## 改动（NetRadio.cpp）

- `NET_PLAY_MIN_HEAP`：10KB → **6KB**（普通点播、电台、文件的 IDLE 门槛 / 任务接单门槛 / 堆自愈判据）。
- `NET_NEXT_MIN_HEAP`：9KB → **6KB**（播客切下一集的 EOF 等堆 / IDLE 门槛 / 任务接单门槛 / R495 准备中重试判据）。
- 保留两个常量和 `netRadioNextPreparing()` 分支语义，不改控制流；以后要单独收紧「下一集」只改 `NET_NEXT_MIN_HEAP`。
- 6KB 是「放进库里试一次」的预判门槛，不是 mbedtls 的硬内存需求：TLS 16KB 记录缓冲已由 `netTlsCalloc` 重定向到 PSRAM，真不够库自己报错并走既有失败路径，不会静默/崩溃。
- R499~R503 的 WiFi 开关/巡视/冷却逻辑一行未动。

改前备份 `ats-mini/NetRadio.cpp.bak-pre-r505-20261209_184031`（改前 MD5 `9794ae204fb9fea6ae08840d074ba7d5`，与备份一致）。
