# R615 — 国内单连接 available() 改回官方驱动式语义（2026-12-13）

## 背景

外网 WebDAV 1411kbps WAV 播放卡顿。R589 时代用 Arduino 官方 `WiFiClientSecure` 实测流畅，
R598 换成自写 `DirectTlsClient` 后开始卡。R613（bioRecv 8ms 等待）没根治，
R614（available 改消费式 tlsRead）实测更卡（win 中位 88→74KB/s）。

阿龙要求不要回退、查清资料再改。

## 查证结论（Arduino 官方 3.3.12 源码）

- `NetworkClientSecure::available()`(NetworkClientSecure.cpp:300) → `data_to_read()`(ssl_client.cpp:418)
  用 `mbedtls_ssl_read(ssl, NULL, 0)` **驱动但不消费**：把底层收满一整条 16KB TLS record，
  再用 `mbedtls_ssl_get_bytes_avail()` 报数。一次 available 就返回"一条完整 record 就绪"。
- `read()`(268) 设 `SO_RCVTIMEO` 阻塞读；底层 `peek_net_receive()` select 带 `socket_timeout`(默认30s)。
- `processWebFile` 跑在 `netRadioTask`(prio3,core1)，UI 主 loop 是 prio1 —— 阻塞取流任务不卡 UI。

## 根因（R614 为什么更卡）

R614 把 available 做成**消费式** `tlsRead(_buf,8192)`（真读真搬进 _buf），叠加 R613 bioRecv 8ms 截断：
外网一条 16KB record 被 TCP 拆多段、段间 RTT 空隙 >8ms → 8ms 没等到下一段就 WANT_READ→0→
Audio R589 `while(available()>0)` 提前退出。且 available 一轮被调两次(4948/4949)、阻塞发生在
`bytesWritten()`(4957) 之前 → 取流任务轮转从近 1kHz 掉到 ~125Hz、InBuff 水位更新延迟 → 更卡。

## 改动（只动 DirectTlsClient，连接零改动）

1. `DirectTlsClient::available()`：mbedLeft=0 时改回官方 `mbedtls_ssl_read(&_ssl, NULL, 0)`
   驱动收满 record（不搬 _buf、不消费），再 `get_bytes_avail()` 报数。`read()` 保持 memcpy 消费。
2. `DIRECT_BIO_WAIT_MS` 8→50ms：让一次 bio 读能等到下一条 TCP 段、收满 record，有界防坏连接。

连接 `DirectClient` 整类（available 501 / bioRecv 708 / tlsRead 719）、
`openStream`/`pump`/`closeAfter`、Audio.cpp 共用循环、InBuff 2MB、堆、码率、UI 均未改。

## 验证

- 改前备份 `backup/backup_pre_r615_available_drive_native_20261213_1304/`
- 连接整类 513 行改前改后逐字 diff 为空（git diff 3 个 hunk 行号 156/1974/1992 均在 DirectTlsClient 区）
- `git diff --check` 通过
- 未编译（未授权）

## 待实测

编译刷机后重点看：数据胶囊/坚果云 1411kbps WAV 的 win 是否摆脱 16KB×主循环频率、
是否稳定高于 176KB/s 需求、fill 是否不再贴底、能否流畅播完；连接播放是否不受影响。
