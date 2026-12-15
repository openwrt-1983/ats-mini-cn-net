# R483 — DNS 污染缓解：FALLBACK 可信 DNS + DNS 失败回退域名启发式

## 问题
国内 IP 白名单 `isDomestic()` 内部靠 `WiFi.hostByName()` 解析域名再查 CIDR 表。
DNS 被污染/不响应时解析失败，原代码直接 `return false` 把域名判为国外：
白名单起步优化完全失效，国内源也被绕去国外连接，慢且不稳。

## 修复
- **P0 FALLBACK DNS**：`wifiConnected()` 用 `esp_netif_set_dns_info(ESP_NETIF_DNS_FALLBACK)`
  把 FALLBACK 设为阿里公共 DNS 223.5.5.5。乐鑫官方文档明确 DHCP 只覆盖
  MAIN/BACKUP，**FALLBACK 不会被 DHCP 覆盖**，专门留给 API 设置。
- **P1 / W1**：DNS 解析失败时不再一律判国外，回退域名启发式
  （`.cn` 与 qingting/qtfm/cnr/cctv/163/qq/baidu 等常见国内源关键词），
  至少这些域名仍按国内走直连探测；未知域名仍判国外走连接。

## 边界（诚实说明）
若主 DNS 直接返回假 IP（抢答/缓存投毒），lwIP 会采信首个应答，FALLBACK 帮不上；
这一层需要 DoH/DoT 或 DNSSEC，资源受限板子上代价高。当前用
「FALLBACK + 域名启发式 + 三段式回退自纠正」分层缓解，不宣称彻底根治 DNS 污染。
