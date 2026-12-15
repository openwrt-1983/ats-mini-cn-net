# R632（2026-12-13）WIFI 按钮状态与手动切换修复

## 现象
网络播放中点暂停后，网络测速面板的 WIFI 按钮由绿变红且不再变绿；在 WIFI 列表里切换其它已存 SSID 一直连不上（日志每 5 秒 `手动锁定重连` 重试）。

## 根因
- 板端本次启动为 `reset=软件重启 soft1`（崩溃回网络播放）。R630 的手动锁 `wifiManualIndex` 按设计重启归 -1，按钮绿字（原逻辑=手动锁）随之消失。
- 手动切 WiFi 时 `WiFi.begin()` 带了存储里旧的 `channel/bssid`；热点换信道/BSSID 后带旧值关联永远失败，重试分支也一直走同一条路。

## 修改
- `Network.cpp`：`netWifiConnectIndex()` 与 `wifiTryNext()` 手动锁定分支统一改用 `WiFi.begin(ssid, password)`，旧 channel/bssid 只用于列表显示。
- `Menu.cpp`：WIFI 按钮改为实际连接状态——连着绿、断开红；WIFI 列表绿字/箭头改为“当前实际连着的 SSID”。

## 验证
SSH 编译 b608 成功，全局静态 133172B 与 b607 持平（零新增）。待刷机实测：暂停/重启后连上 WiFi 按钮即变绿，切换任意已存 SSID 能正常关联。
