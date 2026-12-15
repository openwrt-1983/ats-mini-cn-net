# R538（2026-12-10 16:42）断网冷却重试加 WiFi 门控：WiFi 未连时不空转 connecttohost

## 现场证据（阿龙报告「一点网络电台 WiFi 就变红」，抓板端 /log）
- 抓 `captures/log-wifi-red-20261210_163114/`，板子当时刚软件重启（`uptime=15s`、`reset=软件重启`、`fw=... 16:18:24` 非本会话产物），靠 `restored=64` 拿到重启前现场。
- 故障链（时间倒序）：`153s wifi WIFI 巡检发现断连(status=6=WL_DISCONNECTED,netState=0)` → `126/96s wifi 轻量重连: mode=1 → 连接失败（2 个已存网络）` 反复 → `74~151s net 冷却第 1~7 轮重连：中国之声` ↔ `aud [Audio.cpp:653] Request ".../zgzs/index.m3u8" failed!` 全程空转 → `156s btn cmd14848` 连点后软件重启（`crashed0 rtc1 soft1`，非 panic；堆 47/30KB、CPU 48%）。

## 根因
- WiFi 变红是**真断连**（`Draw.cpp` `getWiFiStatus()<0`→红；`Network.cpp:556` 在 STA 下 `WiFi.status()!=WL_CONNECTED` 返回 -1），不是显示假象。
- 断网期间 WiFi 重连由 ESP-IDF 栈（`setAutoReconnect(true)`，`Network.cpp:947 wifiConnected`）和 Network 巡检/轻量重连负责；但 R536/R537 的音频冷却块在 WiFi 还没连回时，每 2/4/6…20s 持续 `connecttohost`——按 Arduino-ESP32 官方 WiFi API，`status()!=WL_CONNECTED` 时 TCP/DNS 均不可用，这些连接**注定失败**，白白耗 CPU（48%）、刷屏、堆积资源，是软件重启的诱因。音频层的盲目重试救不了 WiFi 层断连。

## 改法（只动 NetRadio.cpp 冷却驱动块，+23/-3）
- 冷却到期后、发起 `netTryReconnectCurrent()` 之前，先判 `WiFi.status()!=WL_CONNECTED`：
  - **未连**：不调用 connecttohost，`podReconNextAt=now+2000` 短复查，保持 `CONNECTING` 不落 IDLE、不切集、轮次不递增；首次打一条 `冷却到期但 WiFi 未连，等待联网后自动续播：%s`（`static reconWaitLogged` 防刷屏）。
  - **已连**：走原逻辑真正重连（成功恢复播放 / 失败排下一轮冷却）。
- 效果：切断「断网期间无效连接空转」，`断网 → WiFi 由底层恢复 → 音频层 2s 内复查 → 自动续播` 闭环成立；WiFi 未连时不再刷屏、不再空耗 CPU。

## 依据（官方文档）
- Arduino-ESP32 官方 WiFi API（`docs.espressif.com/projects/arduino-esp32/en/latest/api/wifi.html`）：`WiFi.status()` 反映 STA 连接状态；`setAutoReconnect(bool)` 在连接丢失后由协议栈自动重连；STA 未连接时无可用网络链路。
- ESP-IDF ESP32-S3 Wi-Fi API（`docs.espressif.com/projects/esp-idf/en/v5.3.2/esp32s3/api-reference/network/esp_wifi.html`）：`esp_wifi_disconnect` / `esp_wifi_connect` 语义；断连恢复是 WiFi 驱动职责。

## 备份 / 校验
- 备份 `ats-mini/NetRadio.cpp.bak-pre-r538-20261210_1642`（改前 MD5 `1bad93b4d8884e6dbbbf88c58c7caf66`，与源一致）；`git diff --check` 通过。

## 待实测（未关单）
- 烧录后断网 → WiFi 恢复，日志应见 `冷却到期但 WiFi 未连，等待联网后自动续播` →（WiFi 回来后）`冷却结束 发起第N轮重连` → `第N轮重连成功 恢复播放`，且断网期间不再有 `第N轮首连未成` 空转刷屏。
- **边界**：若路由器侧 WiFi 一直连不回（`连接失败（2 个已存网络）` 持续），音频层会一直保持 CONNECTING 等待（屏幕「缓冲中」）——这是预期：WiFi 不通任何网络播放都无法进行。WiFi 层连不回的根因（信号/路由器/DHCP）不属本次音频层改动范围。
