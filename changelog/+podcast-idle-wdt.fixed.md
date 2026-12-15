# R475 修复：播客流式下载触发任务看门狗复位

## 现象
烧 b453 后，点 `anchor.fm` 国外播客订阅（连接建立后读 RSS），紧接着又点
蜻蜓国内源，随即 task watchdog 复位。

## 根因（这次 PC 在 flash 区，addr2line 可解）
- `reset=任务看门狗`、`崩点 核0`
- `PC 0x42137B24 → delay()`；`0x4206F43B → HTTPClient::writeToStreamDataBlock()`
  （HTTPClient.cpp:1471 的读循环）
- `writeToStream` 读循环在数据持续流入时只走 `delay(0)`（= taskYIELD），
  只让给同/高优先级任务，不会让给低优先级 IDLE0。播客下载任务钉在核0、
  优先级1，持续读几百 KB RSS 不真让出 → 核0 IDLE0 长时间得不到调度喂狗
  → task watchdog。前后台两条网络请求并发使竞争加剧。

## 修复（只改 Podcast.cpp）
- `ItemCountSink`、`PodStreamParseSink` 的 `write()`：每累计 16KB 主动
  `vTaskDelay(1)` 真阻塞一拍，让 IDLE0 得以喂狗。几百 KB 只让出几十次，
  额外耗时可忽略。
- 三处 `podcount` 与一处 `podfetch` 任务从核0 挪到核1，避开核0 的
  WiFi/BT 协议栈，双保险杜绝 IDLE0 饿死。

## 验证要点
- 点订阅读 RSS、连续点多个源不再触发 task watchdog。
- 播客条数读取/进入列表/连接起步（R472）不回归。
- 播客下载速度无明显变慢。
