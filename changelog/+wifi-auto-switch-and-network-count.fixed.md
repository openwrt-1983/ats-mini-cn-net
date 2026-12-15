# R539 — WiFi 断网自动换网修复 + 已存网络数量改为变量（最多 9 个）

## 背景
阿龙实测：断网后等 5 分钟 WiFi 一直红、从不自动换网。抓板端 /log 坐实：
- `173s 巡检断连 status=6` → `176s 轻量重连` → `176s 连接失败（2个已存网络）`，全程只连第 1 个网络，从不切第 2 个。
- 阿龙澄清软重启是手动的（非崩溃）。
- 阿龙问「存 9/10/15 个网络能不能有几个轮流测几个」，最终拍板上限 9 个。

## 根因（官方查证 + 源码核对）
官方 ESP-IDF v5.3.2 `esp_wifi.h` 原文：`esp_wifi_connect()` "attempts to connect to an AP only once… Users are suggested to implement reconnection logic in their application" —— 底层只连一次，换网必须应用层做（项目状态机正是如此）。
真正 bug：`netStarted`（30s 总超时计时器）全文件只在 `netInit()` 赋值一次；断网后巡检触发的「轻量重连」只重置 `attemptStarted`、没重置 `netStarted`，导致重连刚发起就用开机时的陈旧值判定"已超时 30s"→ `wifiConnectionFailed()` → Idle + disconnect，5s 后本该触发的 `wifiTryNext()`（切下一个网络）永远轮不到。日志「轻量重连」与「连接失败」同一秒即铁证。

## 改动
### Network.cpp（换网 + 数量）
1. 新增 `wifiNetworkCount` 变量：netInit 时逐个槽位读，`存几个算几个`，有 SSID 的紧凑排列，不留空洞。上限常量 `MAX_WIFI_NETWORKS = 9`（Common.h，Web 表单共用）。
2. 轻量重连分支补 `netStarted = now` —— **换网 bug 核心修复**，让 5s 窗口正常跑、能触发 `wifiTryNext()`。
3. 轻量重连时标记第 0 个已试、其余清零，失败后 `wifiTryNext()` 会挑下一个网络，不重复选第 0 个。
4. `wifiTryNext()` 每次换网也重置 `netStarted`，保证存 9 个网络时每个都有完整 5s 探测窗口，不会在第 6 个就因 30s 总超时放弃。新增「换网尝试: SSID (共N个已存, RSSI x)」日志。
5. 空网络判断、Scanning 遍历、Probe 遍历、报数日志全部改用 `wifiNetworkCount`，不写死 3。

### NetRadio.cpp（补 R538 盲区）
断流即时重连链循环顶部（计数/日志之前）新增 `WiFi.status()!=WL_CONNECTED` 门控：WiFi 没连就不计入重试、不打「断流重连 N/5」刷屏（sysLog 不去重，门控前移前每 2s 会刷一条 1/5）、不做无效 connecttohost，只打一条「等待联网后重连(不空转)」并 2s 复查；连上才做真实重连。90s 窗口到期自然进冷却块（那里已有 R538 门控 + 恢复自动续播）。

### Web.cpp / PageWiFi.h（表单）
WiFi 配置页从写死 3 行改为 fragment 动态渲染：至少 3 行、最多 9 行，显示已存的所有网络 + 空槽供新增；保存/校验循环扩到 9 个槽位。

## 备份
`ats-mini/backup_pre_r539_20261210_171449/`（Network.cpp / Web.cpp / PageWiFi.h / NetRadio.cpp 四份，改前 MD5 已核对一致）。

## 待实测
编译 16M → 烧录 → 断网：应见「换网尝试: XXX」逐个试已存网络、WiFi 恢复自动续播；断网期音频层不再刷 `connecttohost failed`，改出「断流重连：WiFi 未连，等待联网后重连(不空转)」。配置页能看到/保存最多 9 个网络。
