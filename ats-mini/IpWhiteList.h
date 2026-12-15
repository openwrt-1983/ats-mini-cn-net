// R464: 国内 IP 白名单判定。
// 域名 -> 本地 DNS 解析出 IP -> 查 /cn_ip.txt 的 CIDR 段表（PSRAM）-> 是否国内。
// 只用于「选国内直连还是国外连接」的线路判定，绝不拿 IP 替换 NetStream 包里的目标域名，
// 否则内层 TLS 的 SNI / 证书校验会失败。
#ifndef IP_WHITE_LIST_H
#define IP_WHITE_LIST_H

#include <Arduino.h>

class IpWhiteList
{
public:
  // 首次调用时从 LittleFS 读 /cn_ip.txt，解析 CIDR 到 PSRAM、排序并合并重叠段。
  // 之后走缓存，不重复读盘；文件不存在/内容为空时 available() 返回 false。
  static void load();

  // 是否已成功加载至少一条 CIDR（未上传/坏文件时 false）。
  static bool available();

  // 判定 host 是否国内：DNS 解析 -> 查表 -> 多条缓存（默认 5 分钟）。
  // R472: DNS/查表全程互斥，避免并发 hostByName；解析失败 / 表不可用时返回 false。
  static bool isDomestic(const char *host);

  // Web 上传新表后调用，强制下次判定重新读盘。
  static void invalidate();

  // 当前加载的 CIDR 段数（合并重叠段后，诊断用）。
  static size_t count();

  // R468: /cn_ip.txt 的非空行数，与 Web 补丁页显示的条数同口径（UI 显示用）。
  // 走 load() 缓存，O(1)；上传新表 invalidate() 后下次自动重数。
  static size_t rawCount();

  // 缓存 TTL（毫秒）。
  static constexpr uint32_t kCacheTtlMs = 300000UL;
};

#endif // IP_WHITE_LIST_H
