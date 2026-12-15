# R607 — 不支持分片的源（数据胶囊）恢复单连接流式读，解决咔咔响，红叉保留

## 根因（板上 b577 实测日志铁证）
- 280-292s：数据胶囊探测 `WHOLE(single)`（不支持分片）→ R604 强推并发 → 每秒多次 `direct TLS ok`（335~1243ms 重建握手）→ 5 路 got 1~160KB/s < 需 172KB/s → `fill=4052` 贴 `need=4096` 下限 → 缓冲见底、咔咔响、不出声。
- 206-254s：单连接段无 lane 日志、`win=300KB+/2s`、`pos` 稳步推进 → 流畅。

## 改了什么
- `ats-mini/NetStream.cpp` 的 `applyProbeResult()` 一处：
  - 探测支持分片（坚果云 206+20KB）：`_rangeOk=true` → 保持 1→5 并发（不变）。
  - 探测不支持分片（数据胶囊 200/206+整段 44MB）：恢复 R603 单连接 passthrough（握手仅 1 次、读到文件尾），`_rangeOk=false` 保留 UI「2 + 红叉」。
- UI 红叉全套保留：含义 = 该源不支持分片、已自动走单连接。
- 连接实现、`openStream`/pump/closeAfter、R606 无白名单国内优先均不动；SRAM/PSRAM 不新增（passthrough 更省）。

## 固件 / 状态
- 仅源码改动，**未编译、未刷机**（本轮未授权编译）。板上固件仍 b577，不含 R606/R607。

## 验证标准（编译刷机后）
- 播数据胶囊：日志应出现 `R607 range NOT supported -> SINGLE stream passthrough`、TLS 握手仅 1 次、`win` 稳定 ≥172KB/s、fill 不再贴下限、无咔咔、能出声；UI 并发位显示 `2` + 红叉。
- 播坚果云：仍走并发、正常显示并发数、无红叉。
- 连接/电台/320k/本地网盘无回归。
