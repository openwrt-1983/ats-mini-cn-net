# R689 WiFi 启动/重连按最强信号选网，不再被 3 秒兜底截胡到槽位 1

- 文件：`ats-mini/Network.cpp`
- 3 秒兜底（CONNECT_TIME=3000ms）：`netState` 为 Scanning/Probing/Connecting/Retry 时不抢跑（打 `R689 3秒兜底让路` 日志），交给状态机自身超时推进。修复开机扫描刚选出最强 AP（AP-B -35dBm）就被兜底 `WiFi.disconnect(false)` 踢掉、落回槽位 1 的 AP-A（-52dBm）的竞态。
- 轻量重连：不再写死 `wifiNetworks[0]`；清 `tried` 后调用 `wifiTryNext()`——网络测速 WIFI 页手动锁定（`wifiManualIndex >= 0`）优先，否则按 RSSI 选已存网络里最强；没有有效扫描记录时走 Retry→1 秒后重扫再选最强。手动锁定仍只在本次运行有效，重启恢复自动选最强。
- 内部堆 SRAM / 外部堆 PSRAM 零新增分配；不动连接、取流、变频、堆。
