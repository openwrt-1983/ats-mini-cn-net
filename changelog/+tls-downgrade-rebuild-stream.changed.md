# R508：内层 TLS1.3 fatal alert 降级改为整条连接重建

阿龙要求「把所有的特仑苏协议都启用了」（经确认即 TLS 协议）；S3 的 mbedTLS 只编译了
TLS1.2 / TLS1.3 两种，目标就是让这两种都真正可用。

## 背景：R507 只做对一半

- R507 把 R301 写好的 `force12=true` 分支接上：内层 TLS1.3 被对端回 fatal alert
  `-0x7780`（`MBEDTLS_ERR_SSL_FATAL_ALERT_MESSAGE`）后，在同一条 直连连接上
  清掉内层 TLS 再用 TLS1.2 重握。
- 板子实测 `fw=ats-mini-cn-net 2026-12-09 22:15:53`（b477/R507）证明这条路是错的：
  `190s STREAM OK` → `191s inner TLS TLS1.3 alert ... retry TLS1.2` →
  `191s inner TLS handshake failed ... -0x0050`（`MBEDTLS_ERR_NET_CONN_RESET`）。
  **fatal alert 就是对端关连接的信号，原 socket 已死，同 socket 重握必然 reset。**
  结果 `audio lanes failed ... (direct fallback)`，直连也失败，用户看到「连接中 / 没声音 / 并发数 0」。

## 全局复查（不只盯报错点）

- 全项目只有 `NetStream::connect()` 一个内层 TLS 入口，网页探测 / 音频流 / 播客 /
  境外电台全走它，一处改完全覆盖。
- 外层 R352 早有正确写法：`AES-GCM 失败 → 清 TLS + _sock.stop() + 重连 TCP + 重握`；
  内层缺的就是这个对称 fallback。
- `innerTlsAttempt/innerTlsCleanup` 有 init 标志保护，可安全重复调用；
  两轮重试共用同一服务端 IP 和 DNS 缓存（外层本来就是好的，不该换服务端）。

## 本次改法（R508）

- `startInnerTls(host, force12=false)`：遇到 fatal alert **只置 `_innerFatalAlert` 标志并返回失败**，
  不再在同一条连接上重握；日志改成 `inner TLS fatal alert ... stream must reconnect`。
- `NetStream::connect()` 改成最多两轮：
  - 第 0 轮正常握手；fatal alert 时 `delete tun` 整条重建。
  - 第 1 轮 `force12=true`：新 TCP → 外层 TLS → 连接帧 → 新连接强制 TLS1.2 握内层。
  - 只降一次；第二轮再失败 / 超时 / 断网就结束，不无限重试、不误判服务端故障。
- 与外层 R352 fallback 完全同构；`noteStreamSuccess()` 仍只认外层连接，内层失败不封服务端。
- 日志链：`inner TLS fatal alert ... stream must reconnect` →
  `inner TLS retry: rebuild stream with TLS1.2 only` → `inner TLS ok (TLS1.2)`。

## 同步与发布

- README 第十七批、Release 说明（tools/release.sh）同步改为 R508 最新，R507 降级为历史，
  并明确标注 R507 同 socket 重握已作废。
- 源码同步 GitHub commit `62119d9`；只读编译验证通过（临时目录，未动正式 out/、未动 build-tag）。
- 版本号仍 `ats-mini-cn-net` 无后缀（第 1 次上传规则），标签/Release 同名不随更新改变。
