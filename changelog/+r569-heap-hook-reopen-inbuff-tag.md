# R569 (2026-12-11 22:28) 重开堆统计钩子 + 给音频 InBuff 打点

## 背景
抓 5 分钟日志（captures/log5m-20261211-221815）确认：SMB 文件播放停播后堆不回收——
内部堆 61/30KB → 33/11KB，PSRAM 5000 → 2155KB（-2.85MB），停播后 57 秒纹丝不动。
根因之一是音频库 InBuff ≈ 2.16MB PSRAM（首次起播分配后常驻，stopSong 不释放）。
R563 关掉了堆钩子（/heap 404），无法分项定位，故按阿龙要求重开钩子。

## 改动（3 文件，已同步 GitHub）
- `ats-mini/HeapTrace.h`：`HEAP_TRACE_ENABLED 0 → 1`；新增 `HT_AUDIO_INBUF` tag。
- `ats-mini/HeapTrace.cpp`：名称表加"音频InBuff(常驻)"；新增 `extern "C" htAudioBufferTrack()`，
  开态用 htTrack 只登记 PSRAM 块（不接管释放），关态空 stub。
- `ats-mini/libraries/ESP32AudioI2S/src/buffers.hpp`：`AudioBuffer::init()` 分配成功后调
  `htAudioBufferTrack(m_bufferBegin, m_totalSize)`。库目录看不到 sketch 主目录的
  HeapTrace.h，故只 extern "C" 前向声明，零 include 依赖；钩子关闭时空 stub 零副作用。
- 关钩子回退：HeapTrace.h 改回 0 重编即可，无需动库代码。

## 编译/分发
- 本机 SSH clean 全量重编 16M（改了库头必须 clean，否则打点不生效），REMOTE_EXIT=0，2m41s。
- 产物 b539：merged MD5 `746017721480a3f9316221b4e669959c`，16,777,216 B；
  复制到 `/mnt/sdb1/esp32/bin/ats-mini_16M-b539-heapHookOpen.merged.bin`，两端一致。
- Global variables 139844B（比关钩子多约 6.7KB BSS = 登记簿，符合预期）。
- build-tag 自增 b540（提交 c49088d）；源码提交 445322d + c49088d 已推送，本地=远端。
- 固件内嵌版本戳以刷机后板子 /log 的 fw= 为准，本次未上机不报具体值。

## 待阿龙刷机验证
刷 b539 后访问 `/heap`（应不再 404），看"音频InBuff(常驻)"项：
- 应为 1 块 ≈ 2162KB PSRAM；起播后出现、停播后仍在 → 坐实常驻不释放（设计如此）。
- 若停播后该项归零但 PSRAM 仍低，则 2.85MB 缺口另有归属，再按 /heap 分项追。
- 本版钩子开着占约 6.7KB 内部堆，仅用于排查；查完按 R563 改回 0 重编。
