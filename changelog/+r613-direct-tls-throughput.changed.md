# R613 — 国内单连接 TLS 取流吞吐修复（连接零改动，未编译）

## 背景
阿龙实证：同样 ESP32-S3 板子，别人单线程能跑 500KB/s，我们只有 ~150KB/s，
且外网单连接能稳播 1500kbps FLAC（>1411kbps WAV），证明不是带宽问题，是代码层问题。

## 根因（对照 Arduino 官方源码实证）
官方 `NetworkClientSecure::read()`（NetworkClientSecure.cpp:255）：
- 设 `SO_RCVTIMEO` 阻塞读；
- 底层 `get_net_receive()`(ssl_client.cpp:503) → `peek_net_receive()`(491) 用 **select 带 timeout 阻塞等数据**，
  `mbedtls_net_recv()` 一次收满一条 TLS record。

我们的 `DirectTlsClient::bioRecv()`（NetStream.cpp:2121）：
- `recv(..., MSG_DONTWAIT)`，一遇 EAGAIN **立刻**返回 `MBEDTLS_ERR_SSL_WANT_READ`；
- 一条 16KB TLS record 被 TCP 拆成多段到达时，`mbedtls_ssl_read` 只把已到的那一段交上层就返回，
  `mbedtls_ssl_get_bytes_avail()` 见 0 → `available()` 返回 0 → Audio 的 R589 循环
  `while(r589Total<target && m_client->available()>0)`（Audio.cpp:4948）见 0 即退出；
- 一条 record 要跨多轮主循环才拼齐，取流节奏被主循环（UI 重绘）频率锁死 → ~150KB/s。

## 改动（只 2 处，均在 DirectTlsClient，国内直连专用）
1. 新增常量 `DIRECT_BIO_WAIT_MS = 8`（NetStream.cpp:162）。
2. `DirectTlsClient::bioRecv()` 的 EAGAIN 分支：由「立刻 WANT_READ」改为
   `select` **有限等待**（累计 8ms 上限；数据到就 continue 回去 recv，超时/出错才 WANT_READ），
   让一次 `tlsRead` 尽量收满一条 record，逼近官方阻塞 bio 的吞吐行为。

## 明确未动
- **连接零改动**：`DirectClient::bioRecv`(707) / `available`(500) / `tlsRead`(718)、
  `openStream`、`pump`、`closeAfter` 一行未改；逐字比对改前备份 diff 为空。
- `available()` / `read()` 的 `fdHasData` 门控保留（有数据放行、无数据返回 0 本就合理）。
- `_buf` 8KB 分配、record 拼装内存模型、握手逻辑均未动。
- 堆（SRAM/PSRAM）、InBuff 2MB、码率、变频、UI 显示均未动。

## 状态
- 改前备份：`backup/backup_pre_r613_direct_tls_throughput_20261213_1157/`。
- `git diff --check` 通过；连接 bioRecv 逐字比对一致。
- **未编译**（未授权）：不编、不复制、不刷机，板上固件仍 b579，不含 R613。
- 待授权编译后实测国内单连接吞吐是否从 ~150KB/s 提升。
