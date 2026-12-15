# R509：内层 TLS fatal alert 诊断日志（只加日志，不改握手逻辑）

板子刷 b478/R508（`fw=ats-mini-cn-net 2026-12-09 22:46:32`）后日志证明：
R508 的整条连接重建生效（`-0x0050 CONN_RESET` 消失），但**第 2 轮强制 TLS1.2 也拿到
`-0x7780` fatal alert**，5 次重连全部固定复现。说明根因不是「TLS1.3 被拒、降 1.2 就好」，
而是对端在握手阶段主动回了某一种 TLS Alert。现有日志只打了 mbedTLS 错误码 `-0x7780`，
没打 Alert 的具体 description，无法判断是 `handshake_failure(40)` / `access_denied(49)` /
`protocol_version(70)` / `insufficient_security(71)` / `unsupported_extension(110)` /
`no_application_protocol(120)` 中的哪一种——不同值对应完全不同的修法。

## 改动（仅诊断，不动播放/握手行为）

- `NetStream.cpp` 新增 `innerTlsAlertName()`：用 mbedTLS 官方 `MBEDTLS_SSL_ALERT_MSG_*`
  常量把 description 翻成可读名字（避免硬编码记错）。
- `innerTlsAttempt()` 握手循环里，收到 `MBEDTLS_ERR_SSL_FATAL_ALERT_MESSAGE` 时，
  在 `innerTlsCleanup()` 之前抓 `_ssl.private_in_msg[0]`（level）和 `[1]`（description）
  存到成员变量（mbedTLS 3.x 字段被 `MBEDTLS_PRIVATE` 包裹，默认展开为 `private_in_msg`；
  已用最小 sketch 编译探针验证可直接访问）。
- `startInnerTls()` 的 fatal alert 分支日志改为：
  `inner TLS fatal alert for <host> (-0x7780): level=<n> desc=<n>(<name>) force12=<0/1> ver=<版本>, stream must reconnect`

## 刷机后看什么

播一次「日本」源，抓 `/log` 里 `inner TLS fatal alert ... desc=` 这一行：
- `desc=40(handshake_failure)` → cipher/版本不匹配，改 cipher 策略
- `desc=70(protocol_version)` / `71(insufficient_security)` → TLS 版本被拒，另找出路
- `desc=49(access_denied)` / `112(unrecognized_name)` → CDN/域名层拒绝（SNI/来源 IP）
- `desc=110(unsupported_extension)` / `120(no_application_protocol)` → 扩展/ALPN 不兼容
- 对比 `force12=0` 与 `force12=1` 两轮的 desc 是否相同，可判断降版本有没有改变对端行为

拿到具体 desc 后再定最终修法，本批次不做任何猜测性改动。

## 状态

- 版本号仍 `ats-mini-cn-net` 无后缀；build-tag 由编译脚本自增。
- 只读编译验证通过（临时 build 目录，未动正式 out/），语法无误。
- 本批次为诊断固件，只编译+复制 16M 全量包，不上传 Release（未收到发布指令）。
