# R611 方案A：国内直连源统一单连接连续流（源码已改，未编译）

## 决定
阿龙 2026-12-13 11:23 拍板方案A：让"单路就够"的源（数据胶囊 / 坚果云等国内 WebDAV）
走单连接连续流，像一路读到底；并发只留给真正需要的连接场景。
代价已明确接受：UI 并发数字变 1（不再是 2 + 红叉的强制显示）。

## 为什么（并发的三个缺陷，R603~R609 实证）
1. **按序重组死锁**：`available()/read()` 只认 `_readPos/_chunk` 且必须 state==2，
   当前块那路假死后整个交付链冻结（坚果云播到 88% / pos=38862848 卡死 20s）。
   R609 自愈只是兜底，不是根治。
2. **窗口 / BDP 不足**：5 路并发中位 got≈160KB/s < 1411kbps WAV 需求≈172KB/s，
   fill 贴 need=4096 下限 → 咔咔。
3. **每块重建 TLS**：源忽略 `Range` 的 end 时（数据胶囊），每个 64KB 块都要新建连接，
   实测握手 335~1243ms/次，远慢于单路连续下载。

## 改法
- `ats-mini/NetStream.cpp` — `LaneStream::applyProbeResult()`：
  - 仍做一次 Range 探测，但**结论只用于 UI 红叉语义**（`_rangeOk=false` = 源忽略 Range end），
    不再决定传输方式；
  - **无条件**转单连接透传：`_passthrough=true` / `_slotCount=0` / `_laneLimit=0` /
    `_memOk=false`，把 `_reqBuf` 里 Audio 的原始请求头（`Range: bytes=0-`）写回 lane0；
  - 立刻释放已分配的重组槽与 `_pumpBuf`（置 nullptr，析构二次 free 安全），播放期间不再白占 PSRAM；
  - 新日志：`R611 domestic direct SINGLE continuous stream (rangeOk=N) -> no lanes, no TLS rebuild`。
- `ats-mini/Menu.cpp` — `netLaneDisplay()`：删掉 R604 的 `!rangeOk → shown=2` 强制分支，
  统一按 `floor = direct ? 1 : 2` 显示。国内单连接显示 1，连接仍保底 2 + 绿色。
  红叉语义保留（R605 覆盖在数字上的几何不变，只是数字从 2 变为 1）。
- `ats-mini/NetRadio.cpp`：仅更新 R596 的历史注释，说明方案A为什么回到单连接、原吞吐顾虑由阿龙拍板接受。

## 不做什么
- 连接实现零改动（`DirectClient` / `NetStream::openStream()` / `pump()` / `closeAfter`
  diff 计数 0）；连接播放仍 1→5 并发、保底 2 路、绿色显示。
- R606 无白名单三段式（国内→国外→国内→报告）原样保留。
- R609 死锁自愈代码保留（单连接下不会触发，连接仍受益）。
- 码率 / 变频 / 堆 / InBuff 2MB 一律不动；SRAM/PSRAM 不新增，反而释放重组槽。

## 勘误（2026-12-13 11:30，作废原"窗口÷RTT"风险论断）
原"已知代价"段说的 TCP 窗口 5.6KB÷RTT≈150KB/s 风险**是错的、已删除**：阿龙举反例——
外网单 TCP 连接能稳播 1500kbps FLAC（>1411kbps），证明单连接带宽根本不是瓶颈。真正的
代码层根因见实施规划第五十五节勘误 + R612：自写 `DirectTlsClient` 的 `available()` 用
零等待 select + 单 TLS record + 8KB buf，在 record 边界返回 0，让 Audio.cpp R589 的
`while(available()>0)` 取流循环反复提前退出，每轮只推进一块。R612 待办。

编译刷机后重点验证：坚果云与数据胶囊能否稳定播完 1411kbps WAV、UI 是否显示 1、红叉是否只在
数据胶囊出现、连接播放是否仍显示绿色 2+。

## 回退 / 状态
改前备份 `backup/backup_pre_r611_single_direct_20261213_1125/`
（NetStream.cpp / Menu.cpp / NetRadio.cpp / 修改台账.md）。
源码 commit `0a5d998`（+ 台账补记 `342e35a`），已推送 GitHub `openwrt-1983/ats-mini-cn-net` main。
**未编译**（阿龙本条只拍板方案A、未授权编译）：不编、不复制、不刷机，板上固件仍 b579（不含 R611）。
