# R625 去掉 /log 里的上传/下载速度日志（已改）

## 需求
阿龙：上传速度和下载速度「不要让日志输出了，你抓就行，不用我自己看」。

## 改动（纯删日志，统计与网页显示全保留）
- `ats-mini/NetTraffic.cpp`：
  - 删 `netTrafficTick()` 里每 30 秒的 `sysLog("net", "上传 %uKB/s 下载 %uKB/s (R624)", …)` 及配套 `static uint32_t logAt`；
  - 删不再使用的 `#include "SysLog.h"`。
- **保留**：lwIP netif hook 的收发字节统计、每秒速率计算、`netTrafficUpKbps()/netTrafficDownKbps()` 接口；网页页脚「网络：ssid / 上传 / 下载」三值照常实时显示。
- 内部堆(SRAM)/外部堆(PSRAM) 均不碰；取流/音频/变频/连接零改动。

## 改后确认
- `git diff` 仅 NetTraffic.cpp；`sysLog/SysLog` 零残留；`git diff --check` 通过。
- SSH 编译 **b592** 成功（REMOTE_EXIT=0，Sketch 3653251B/21%、全局 133148B/40%，与 b591 全局值一致，证明零新增堆；warning 全为既有项，无 NetTraffic 报错）。
- 16M merged MD5 `851eba4fac74e797fc4b5c94e9fd55f3`，`out/16M/`、`/mnt/sdb1/esp32/bin/`、桌面三处一致；旧 b591 已清理。
- build-tag 已自增 b593（下一版号）。

## 回退
备份目录 `backup_pre_r625_no_netlog_20261213_1651/` 覆盖回 NetTraffic.cpp；或 `git revert <R625 commit>`。

## 状态
已编译 b592，待板端刷机确认页脚网络行数值仍实时变化、`/log` 不再出现网速日志。
