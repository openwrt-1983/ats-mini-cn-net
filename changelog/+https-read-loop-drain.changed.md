# R634 修「HTTPS 下载慢」：R589 抽干循环其实只读了一条 TLS 记录

## 结论（板端实测推翻前两个假设）

| 假设 | 证据 | 判定 |
|---|---|---|
| R631：TCP 窗口 5760 太小 | b607 已把窗口改到 64KB，平均仍约 70KB/s | **不成立** |
| R633：板子协商成 11b/11g（76KB/s≈1Mbps 上限） | b607 日志纯 HTTP 电台 `win=520192B/2s`、`638976B/2s` = **260~320KB/s**，11b 物理上做不到 | **不成立** |

真正的现象（`captures/log-b607-20261213_2005.txt`，坚果云 44MB / 1411kbps WAV）：

```
1965s R588 fill=26931  win=26975B/2s   pos=26975
1967s R588 fill=42179  win=433040B/2s  pos=460015
1969s R588 fill=206019 win=520192B/2s  pos=980207
1971s R588 fill=492739 win=638976B/2s  pos=1619183
1973s R588 fill=230595 win=90112B/2s   pos=1709295
1975~1983s R588 fill=1219 win=0B/2s    pos=1709295   ← 连续 10 秒一个字节都没有
1986s net 下定决心忘记你….wav: 文件 20 秒没有音频
```

平均 = 突发约 320KB/s 后长时间归零 ≈ **70KB/s**，并且会被「20 秒没有音频」判失败。

对照 **12:13 旧固件**（窗口还是 5760，`captures/log-stutter-20261213_1235/log-21.txt`）：

```
win 稳定 98304~131072B/2s，pos 每 2 秒正好 +131072
```

+131072/2s = **每秒 4 个 16KB 的 TLS 记录**，这是「每轮只读 1 条记录」的铁证。

## 根因

`NetworkClientSecure::available()` → `data_to_read()` → `mbedtls_ssl_read(NULL,0)` +
`mbedtls_ssl_get_bytes_avail()`，**只返回「当前这条记录里还没解密的字节」**。

R589 的抽干循环：

```cpp
while (r589Total < r589Target && m_client->available() > 0) { ... }
```

读完当前记录后 `available()` 立刻变 0 → 循环退出 → 每轮 `processWebFile()` 只读
**1 个 16KB 记录**。速度被锁死在「主循环轮次 × 16KB」，与 TCP 窗口无关；把窗口从
5760 拉到 64KB 只是把「稳定 56KB/s」变成「突发 320KB/s + 长期 0」，平均值没变。

## 改动（只改一处读循环）

`ats-mini/libraries/ESP32AudioI2S/src/Audio.cpp` · `Audio::processWebFile()`：

```diff
-    while (r589Total < r589Target && m_client->available() > 0) {
-        const size_t  chunk = min((size_t)(r589Target - r589Total), (size_t)m_client->available());
+    while (r589Total < r589Target) {
+        const size_t  chunk = min((size_t)(r589Target - r589Total), (size_t)16384);
         const int32_t got   = audioFileRead(r589Ptr + r589Total, chunk);
         if (got <= 0) break;
         r589Total += (uint32_t)got;
     }
```

去掉 `available()` 门，固定按 16KB（一条 TLS 记录上限）读，由 `m_client->read()`
自己把下一条记录拉进来，读到 `got<=0` 或读满目标（`InBuff.writeSpace()` 与 512KB 取小）为止。

**未动**：TCP 窗口补丁、PHY、TLS 超时、连接（`DirectClient`/`LaneStream`）、InBuff 大小、
变频、解码、封面逻辑。内部堆(SRAM)/外部堆(PSRAM) 零新增分配（静态值 133172B 与 b607 完全一致）。

## 固件

- 编译：`./build.sh 16M`，EXIT=0；Sketch 3655063B、全局静态 133172B（零新增堆）。
- 产物：`out/16M/ats-mini_16M.merged-b611.bin`，MD5 `1d190aefc2397ed58064f5e217b2ae60`，
  已复制 `/mnt/sdb1/esp32/bin/`（旧 b610 已删，目录只留一份以免 bat 抓错包）。
- b611 同时包含 R633 的 `PHY=` 诊断日志，刷机后一条 `/log` 能同时看到 PHY 与新的 `win=`。

## 判读

刷机后播同一首坚果云 WAV，看 `/log`：

- `R588 win=` 应稳定在 **250~350KB/s 量级**（`500000~700000B/2s`），不再出现连续 `0B/2s`；
- 不再出现 `文件 20 秒没有音频`；
- `PHY=` 顺带确认链路（预期 11n，且已由 320KB/s 反证不是 11b）。

若仍偶发 `0B/2s`，说明对端（坚果云）确实会暂停发送，下一步再查服务器侧/换镜像源。

## 回退

`backup/backup_pre_r634_readgate_20261213_2015/Audio.cpp` 覆盖回去重编即可。
