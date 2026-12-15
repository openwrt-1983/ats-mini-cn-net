# R477 — 渐进式 M4A 大 stsz 表导致零采样、30s 无音频判失败（根治）

## 现象
b455（R476）烧录后，蜻蜓源《第一讲姚乃礼 01》：M4A 已正确识别（`R476 magic sniff codec 2 -> 4`）、
总时长 1797s 已解析、ASC `0x13 0x88 aot=2 sbr=1` + R182A 剥 SBR 都成功，但解码器 30 秒零采样，
`HE-AAC 30s 无音频，判失败` → 落回 IDLE。日志无 `m4a header ready` / `web stream ready`。

## 根因（下载真实文件分析 atom 坐实，非猜）
源 `vohwod-client-sign.qtfm.cn` 的这一集（length=5292662）是**渐进式 M4A（moov 在前）**：
```
ftyp @0
moov @28
  stsd @471   (esds/ASC)
  stsz @643   size=154844   ← 分帧表 154KB
  stco @155487 size=15500
mdat @170987 size=5121576
```
`stsz` 表 154KB > `UINT16_MAX(64KB)`，命中 `read_M4A_Header()` 开头的大 jump 分支
（`m4a jump to 155487`）。但该 jump 是为「非渐进 M4A：跳过前面 mdat 去尾部读 moov，
读完靠 mdat_startPos 回跳起播」设计的——渐进式没有这个回跳机制，它靠 headerSize
逐 atom 累加定位 mdat。jump 把文件指针甩到 stco@155487、InBuff.reset()、retvalue 清 0，
而 headerSize 没同步累加中间 atom，状态机错位：后续读到的 mdat 被当成 stbl 子 atom 跳过，
永远到不了 M4A_OKAY → 零采样 → 30s 判死。R476 修好了 codec 误判，把这个更深的老坑暴露出来。

## 修复（只改 libraries/ESP32AudioI2S/src/Audio.cpp，一处）
`read_M4A_Header()` 的大 jump 分支加 `!m_m4aHdr.progressive` 守卫：
- **非渐进 M4A（moov 在尾）**：保持原 jump（安全，靠 mdat_startPos 回跳）。
- **渐进式 M4A（moov 在前）**：禁用 jump，改走既有 `retvalue > len` 逐块跳过分支——
  状态机连续、headerSize 按 atom 正常累加到 mdat，能走到 M4A_OKAY。
- 加 WARN 诊断 `R477 progressive big atom ret=.. ctrl=.. -> step skip (no jump)`。

## 防误伤
- 只碰渐进式 M4A 且 retvalue>64KB 的路径（实测仅大 stsz/stco 表触发）；
- 非渐进 M4A、MP3/AAC/电台/FLAC/OGG/WAV 全部零改动；
- 逐块跳过是库原生既有路径（jump 之前的原始逻辑），非新写代码。

## 验收
烧 b456 后点蜻蜓《第一讲姚乃礼》：日志出现 `R477 progressive big atom ... step skip`，
随后 `m4a header ready` / `web stream ready` / 首声，30s 判失败消失。
其它 m4a（非渐进）、MP3/AAC/电台不回归。

## R478 后续修复（2026-12-09，b458）：R477 step skip 残留「点播放立马未在播放」
R477 上线后实测《第一讲姚乃礼 01》仍「点播放有点进度立马未在播放、时长 0s」：
step skip 期间 `m_m4aHdr.retvalue=154836` 一直保持 > `UINT16_MAX`，
`headerSeekPending` 只看 retvalue 恒 true → `progressiveNeedsMore` 要求 `!headerSeekPending`
→ 首段 20KB 用完后无法续读 stsz → `m4a header incomplete ctrl=12 skip=135007` →
`stopSong()` → 落回 IDLE。
修复：`headerSeekPending` 加 `!m_m4aHdr.progressive` 守卫，把渐进式 M4A 从「大 seek 挂起」
语义剥离，让续段条件在 step skip 后能正确触发；非渐进 M4A 尾部 seek 行为不变。
同批固件还包含 R238/R239：浏览任务外部强杀改为协作式回收（停止标志 + 信号量确认，
超时不强杀）。验收：起播出首声、出现 `m4a continue at` / `m4a header ready`，
不再 header incomplete / 落回 IDLE；其它 codec 与网盘浏览无回归。

## R479 后续修复（2026-12-09）：m_audioFileSize 误用段长导致续段永远不触发
R478 实测（b458）仍失败：`m4a hdr ... seek=0` 证明 R478 守卫已生效，但没有任何
`m4a continue at`，仍 `m4a header incomplete` → stopSong → IDLE。
根因：`parseHttpResponseHeader()` 把 `m_audioFileSize` 设为 HTTP Content-Length
（首段只有 20480 B），而非 `Content-Range` 里的全文件长度（5292662 B）。
于是首段读完 `m_audioFilePosition == m_audioFileSize`，续段条件 `pos < size` 恒 false，
且 `atEof` 误判文件已读完。
修复：在 M4A Range 会话 `validProbe` 分支用 `rangeTotal` 覆盖 `m_audioFileSize`
（`Audio.cpp:5714` 一处），使续段条件成立、起播链路打通。R477/R478 保持原样。
非 M4A / 200 响应 / 本地文件 / 断点续播零影响；进度条改为显示真实文件长度。

## R480 后续修复（2026-12-09）：HE-AAC 首声等待 30s 按死误杀慢网
R479 实测（b459）：续段链路打通（`m4a continue at 20480`、`range ok ... total 5292662`、
时长 1797s、进入 PLAYING），但仍在 30s 后被判「无音频」落回 IDLE。
根因：`NetRadio.cpp` 的 HE-AAC 首声等待是 6 档 5/10/15/20/25/30s 纯时间阶梯，
唯一放行信号是「解码器吐出音频时钟」（`fileHadAudio`），完全不看数据是否还在往下走；
现场数据其实在下（psram 2223→2138KB、`R216 预缓冲 fill=192KB`），却被 30s 硬超时误杀。
修复：判死阈值 30s → 300s，30s 检测一次共 9 次中间档（30/60/.../270s 只打日志），
第 10 档 300s 才判失败；并用与 R354 断流看护同款的非阻塞信号
（`getAudioFilePositionNonBlocking()` / `inBufferFilledNonBlocking()`）检测：底层字节或缓冲
只要还在增长就刷新数据流动时间、归零静止计时，慢网/缓冲在涨时阶梯永远停在早期档，
不会被墙钟时间判死；只有数据真的停了且静止满 300s 才判失败（保留兜底，避免真卡死永远转圈）。
重连成功后游标复位。其它 codec / 电台 / 本地文件 / R217 重连 / R354 断流看护零影响。
另案（本版未碰）：状态行 `codec=MP3` 与 `isM4AHeAac()=m_M4A_sbr=true` 矛盾，
疑用 MP3 解码器解 HE-AAC 致音频时钟恒 0；若本版仍无首声再单独开 R 号处理。

## R481 后续修复（2026-12-09）：签名 URL 的 query 污染后缀判定，播客 HE-AAC 用错解码器
R480 之前一直没根治的真凶：播客的 `.m4a` 是带 `?sign=...` 的签名 URL。
`connecttohost()` 把 query 拼进 `extension` 后才用 `ends_with(".m4a")` 判
`m_expectedCodec`，签名串让这个判断恒为假，`m_expectedCodec` 停在 NONE；
服务器又把 .m4a 的 Content-Type 误报成 `audio/mpeg`，`parseContentType()` 于是把
`m_codec` 判成 MP3。更糟的是 decoder 在 magic sniff 之前就按 MP3 建好且永不重建，
结果用 MP3 解码器解 HE-AAC 数据 → 音频时钟恒 0 → 等到 300s 也永远没有首声。
状态行 `codec=MP3 heaac=1` 就是这个矛盾的直接证据。
修复：在拼 query **之前**先算出干净的 `.m4a` 后缀（`connecttohost` 与 `httpPrint`
两处），用它判定 `m_expectedCodec`，让首次连接就把 codec 定成 M4A，
decoder 从一开始就建 AAC。R476/R477/R478/R479/R480 全部保留，其它 codec /
电台 / 本地文件零影响（普通无 query 的 URL 判定结果不变）。
