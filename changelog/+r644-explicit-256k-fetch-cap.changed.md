# R644 — 取流目标上限改回显式 256KB，去掉 writeSpace 65535 硬顶，R641 保留作保险

## 背景
阿龙要求「把取流目标上限从 writeSpace() 的 65535 改回一个显式的大值，改成 256k，速度可以到 300，
现在有限速套着跑不到 300」，并确认「就是你说的方法」。

b611 实测路线：一轮 processWebFile 连读多条 16KB TLS 记录 → 596KB/s。
当前代码 `r589Target = min(writeSpace(), r641Target)` 有两层套子把目标压回 64KB：
1. `writeSpace()` 被 buffers.hpp 的 `MAX_TRANSFER_SIZE=65535` 截断（连续可写空间/单次提交硬顶）；
2. R641 按码率 quota 在码率已知时进一步压低。

## 改动（只改 Audio.cpp processWebFile 取流循环 + R588 日志 cap 字段）
1. 目标上限改显式：`r589Cap = min(256*1024, r641Target)`，不再 min writeSpace()。
2. 分段提交保安全：`MAX_TRANSFER_SIZE=65535` 是「单块连续可写空间 / 单次 bytesWritten 上限」，
   超额会被 bytesWritten() 截断（见 buffers.hpp:389）。故写入循环改为：每段按当前
   `writeSpace()`(≤65535) 取 `wptr=getWritePtr()`，段内连读多条 16KB 记录，段末
   `bytesWritten(segGot)`，再取下一段，累计到 256KB。既不越连续空间/bufferEnd，
   又能一轮读够多条 TLS 记录。
3. R641 按码率限速保留作保险：三处 `512*1024`→`256*1024`（码率未知默认 / quota 硬顶 /
   起播 fill<8192 填满），与显式 cap 对齐，避免猛冲重现 b611 的 4.3MB 停流。
4. R642 空窗重试（got<=0 区分真 EOF/断连 vs TLS 批次空窗、10ms×≤300ms）原样保留。
5. R588 日志 cap 字段由 `r641Target` 改打 `r589Cap`（真·生效上限）。

**零堆影响**：内部 SRAM / 外部 PSRAM 均无新增；连接 / LaneStream / R642 / chunk=16KB /
InBuff / 解码 / 变频 / WiFi / 堆钩子一概不碰。

## 验证（未编译）
- 改前 Audio.cpp MD5 `cbbb36f85e11597071ff05099b765c20`，改后 `b11dedd9f89229a2d2fe5c9414da7459`
- diff 仅 Audio.cpp 一处取流循环 + R588 cap 字段，`git diff --check` 干净，`512*1024` 无残留
- **未编译未复制固件**（阿龙本条未说编译，按规矩不动）；待授权编译刷机实测：
  数据胶囊 2304k 一轮 win 是否从 64KB 级升到 256KB 级、平均速度能否到 300KB/s、
  是否重现 4.3MB 停流、320k/电台/连接无回归
