# R567 目录缓存批量写（点进目录"半天才出画"真凶）

## 现象
阿龙反馈 b536（fw 2026-12-11 21:08:09）点了目录仍要好长时间才进去。R566 把 CPU 从 80 提到 160 后仍慢 → 证明不是 CPU 算力瓶颈。

## 日志铁证（b535 uptime=104s，45s 同一秒，按时间正序）
1. `列目录 /内嵌歌词` → `DAV 207` → `正文15468` → `解析31项` → `列表就绪`：网络 1 秒内完成，快。
2. `缓存补写 /内嵌歌词`：主循环写 LittleFS 目录缓存。
3. `循环阻塞 585ms`：下一轮主循环发现被堵 585ms。
4. `界面列表 项31`：界面这时才刷新 → 体感"点进去慢"。

## 根因
`nsCacheSave()` 对每个条目发 6 次零散 `f.write`（31 项≈186 次）。LittleFS 每次写都要读-改-写整个 Flash 块，累积 585ms，堵在主循环里把出画推迟。频率 80→160 对 Flash IO 无效。

## 改动（NetShare.cpp）
- 加开关 `NS_CACHE_BULK_WRITE 1`（改 0 重编即回退原逐字段写）。
- `nsCacheSave()`：先算总长 → `ps_malloc` 一次分配 → 按 `nsCacheLoad` 完全相同的布局拼整块 → **一次 `f.write(blob, off)` 写完** → 释放。PSRAM 不足时自动回退原逐字段写，缓存不丢。
- 安全性：数据 buffer 放 PSRAM 有 `Ota.cpp`（ps_malloc buffer 直接喂 Flash 写）成熟先例；历史 R102 panic 是"任务**栈**放 PSRAM 撞写 Flash 关 cache"，栈始终在内部 RAM，未动。写入格式与 `nsCacheLoad` 逐字段读完全对齐。
- `nsCacheIdleTick()` 打点 `缓存补写 <path> <n>项 写盘<N>ms`，编译后可直接验证耗时是否从 585ms 降到几十 ms。

## 状态
已编译 b537（SSH clean 16M），复制 merged 到 bin/；未打包 zip、未上传 Release。待阿龙烧录实测。
