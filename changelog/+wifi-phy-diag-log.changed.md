# R633 记录协商 PHY / AP 能力 / 信道带宽（下载慢定位，只加日志）

## 背景

- 阿龙反馈 b607（lwIP TCP 窗口 5760→65534）刷机后仍约 **76KB/s**，不理想。
- 阿龙确认「不是服务器的问题，我用电脑下载很快」→ 服务器 / 账号 / WAN 全部排除，瓶颈在板端。
- 已核实 64KB 窗口确实编进了固件（`tcp_alloc` 字面量 `fffefffe`），所以窗口不是当前瓶颈。
- 76KB/s ≈ 0.6Mbps，**正好卡在 802.11b 1Mbps 的 TCP 上限**上 → 怀疑这块板子把链路协商成了 11b/11g，而不是 11n。

## 改动（零行为变化）

`ats-mini/Network.cpp`，WiFi 连接成功后（`netSetFallbackDns();` 之后）增加一段只读诊断日志：

```cpp
wifi_ap_record_t ap;
if(esp_wifi_sta_get_ap_info(&ap) == ESP_OK)
{
  wifi_phy_mode_t pm = WIFI_PHY_MODE_11B;
  esp_wifi_sta_get_negotiated_phymode(&pm);
  sysLog("wifi", "PHY=%d 11b=%d 11g=%d 11n=%d ch=%d sec=%d rssi=%d",
         (int)pm, ap.phy_11b, ap.phy_11g, ap.phy_11n, ap.primary, ap.second, ap.rssi);
}
```

- 不改 PHY 模式、不改窗口、不碰播放 / 连接 / 堆 / 变频。
- 只往 RAM 环形日志写一行，`/log` 可读。

## 判读方法（刷机后）

播放 20~30 秒，读 `/log` 里的这一行：

| 日志 | 结论 | 下一步 |
|---|---|---|
| `PHY=1`（11b）或 `PHY=2`（11g），且 `11n=1` | 板端协商在 11b/11g，AP 支持 11n | 下一版 `WiFi.setPhyMode(WIFI_PHY_MODE_11N)` 强制 11n 再测 |
| `PHY=3`（11n） | PHY 已是 11n，瓶颈不在速率档 | 转 2~3 路并发（看 `rangeOk`）或回连接多路 |
| `11n=0` | AP 本身只给 11b/11g | 换 AP / 换频段（5G 或 11n-only） |

## 固件

- 编译：`./build.sh 16M`，EXIT=0，Sketch 3655247B、全局静态 133172B（与 b607 持平 = 零新增静态堆）。
- 产物：`out/16M/ats-mini_16M.merged-b610.bin`，MD5 `54461ecad72a0e01755a9ac847569f2d`，已复制到 `/mnt/sdb1/esp32/bin/`。

## 回退

`ats-mini/backup_pre_r633_phy_20261213_1956/Network.cpp` 覆盖回去重编即可（本次只有这一处日志）。
