# R626（2026-12-13）坚果云 progressive M4A 续段崩溃修复

## 现象
播放坚果云 WebDAV 的 `gdg.m4a`（国内直连 progressive M4A）崩溃，本地同一文件正常、播客正常。
崩点反查：`multi_heap_internal_lock` + `xPortEnterCriticalTimeout`、PC=0 —— 内部堆元数据被写坏（反复 new/delete 官方 TLS 对象）。

## 根因（日志 + 代码取证）
- 首段 `Range: bytes=0-20479` 有界探测 → `R611 domestic direct SINGLE continuous stream`。
- 头部/续段解析多次前向 seek，`httpRange()` 里 `reuseConnection` 初值 true，但 `drainRangeResponse()` 因
  `remaining > 65536` 一律 `return false`（R172 为普通流式设计的保守上限）→ 判"不能复用" → 走
  `releaseStreamClient()`(delete 旧 LaneStream) + `openStreamClient()`(new 官方 NetworkClientSecure)，
  反复重建 mbedTLS 上下文写坏内部堆 → 崩。日志铁证：首段 R611 后 3 秒又出现 `R596 ... lanes ON`（第二次 new）。
- 本地走 `AUDIO_LOCALFILE` 不建/删 LaneStream；播客非 progressive、无此续段模式 —— 故都不崩。

## 修复（只改 Audio.cpp 一处，NetStream.cpp / 连接一行未动）
`Audio::drainRangeResponse()`：m4a 会话（`m_f_m4aRangeSession`）下放宽 65536 上限，允许把旧响应剩余
读到末尾、清空连接后原地复用；丢弃的字节由随后的新 Range 请求重新拉取。drain 循环原有 15s 超时 +
断连检查作兜底，读不完仍 `return false` 回退原 delete+new，不会排队死等。
门控确保 WAV/mp3/电台/播客（该标志恒 false）零影响。

## 状态
- 改前备份：`ats-mini/backup_pre_r626_m4a_reuse_20261213_1706/`。
- 待编译 + 板端实测（WAV / 坚果云 M4A）。
