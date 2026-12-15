// R464: 国内 IP 白名单判定实现。
// 域名 -> WiFi.hostByName 解析 -> 查 /cn_ip.txt CIDR 表 -> 是否国内。
// R472: DNS/判定结果改多条短期缓存；DNS 解析全程持锁，避免 podfetch/podcount
// 或播放任务并发 hostByName 踩 LWIP。
#include "IpWhiteList.h"
#include <LittleFS.h>
#include <WiFi.h>
#include <algorithm>
#include "SysLog.h"

static const char *kPath = "/cn_ip.txt";

struct IpRange
{
  uint32_t net;
  uint32_t mask;
};

static IpRange  *s_ranges = nullptr;   // PSRAM，排序后的 CIDR 段表
static size_t    s_count = 0;
static size_t    s_rawCount = 0;        // R468: /cn_ip.txt 非空行数（UI 显示口径）
static bool      s_loadTried = false;

// R472: 多条目 DNS + 判定缓存（原来只有 1 条，两个任务查不同 host 时会
// 同时打 hostByName）。固定 6 条、轮转覆盖，常驻内部 RAM 不足 1KB。
struct DnsCacheEntry
{
  char       host[96];
  IPAddress  ip;
  uint32_t   at;
};
static DnsCacheEntry s_dns[6];
static size_t        s_dnsNext = 0;

// R472: 同时保护 CIDR 表、DNS 缓存与 hostByName。load()/invalidate() 也走这把锁，
// 防止 Web 上传新表与播放/播客判定并发读写同一批静态数据。
static SemaphoreHandle_t s_lock = nullptr;
// R520（代码审查建议）：惰性初始化 if(!s_lock) 在首次并发时可创建两把锁。
// 用临界区保护创建，保证只建一次。
static portMUX_TYPE s_lockInitMux = portMUX_INITIALIZER_UNLOCKED;
static void ipwLock()
{
  if(!s_lock)
  {
    taskENTER_CRITICAL(&s_lockInitMux);
    if(!s_lock) s_lock = xSemaphoreCreateMutex();
    taskEXIT_CRITICAL(&s_lockInitMux);
  }
  if(s_lock) xSemaphoreTake(s_lock, portMAX_DELAY);
}
static void ipwUnlock()
{
  if(s_lock) xSemaphoreGive(s_lock);
}

static uint32_t toU32(const IPAddress &ip)
{
  return ((uint32_t)ip[0] << 24) | ((uint32_t)ip[1] << 16) |
         ((uint32_t)ip[2] << 8) | (uint32_t)ip[3];
}

static bool parseCidr(const char *line, IpRange &out)
{
  int a = 0, b = 0, c = 0, d = 0, p = 0;
  if(sscanf(line, "%d.%d.%d.%d/%d", &a, &b, &c, &d, &p) != 5) return false;
  if(a < 0 || a > 255 || b < 0 || b > 255 || c < 0 || c > 255 || d < 0 || d > 255) return false;
  if(p < 0 || p > 32) return false;
  const uint32_t net  = ((uint32_t)a << 24) | ((uint32_t)b << 16) |
                        ((uint32_t)c << 8) | (uint32_t)d;
  const uint32_t mask = (p == 0) ? 0UL : (0xFFFFFFFFUL << (32 - p));
  out.net  = net & mask;
  out.mask = mask;
  return true;
}

// 调用方必须持 s_lock。
static bool isDomesticIpLocked(const IPAddress &ip)
{
  if(!s_ranges || !s_count) return false;
  const uint32_t v = toU32(ip);
  size_t lo = 0, hi = s_count;
  while(lo < hi)
  {
    const size_t mid = (lo + hi) / 2;
    if(s_ranges[mid].net <= v) lo = mid + 1;
    else hi = mid;
  }
  if(lo == 0) return false;
  const IpRange &r = s_ranges[lo - 1];
  return ((v & r.mask) == r.net);
}

// R483 (W1): DNS 失败时的域名启发式兜底。与 NetStream::isDomesticByHostname
// 用同一套关键词，避免 DNS 被污染/不响应时把所有源一律判国外、白名单一层失效。
static bool isDomesticByHostnameFallback(const char *host)
{
  if(!host || !*host) return false;
  String h(host);
  h.toLowerCase();
  if(h.endsWith(".cn")) return true;
  static const char *cnKeywords[] = {
    "qingting", "dragonflyfm", "qtfm",
    "cnr.cn", "radio.cnr", "chnradio",
    "cctv", "cntv",
    "sohu", "163.com", "qq.com", "baidu.com",
    "bilibili", "douyin", "kuaishou",
    "zhihu", "weibo", "douban",
    "xiaohongshu",
    nullptr
  };
  for(int i = 0; cnKeywords[i]; i++)
    if(h.indexOf(cnKeywords[i]) >= 0) return true;
  return false;
}

// 调用方必须持 s_lock；不再从 load() 内部再取锁，避免 isDomestic() 嵌套死锁。
static void loadLocked()
{
  if(s_loadTried) return;
  s_loadTried = true;

  // invalidate() 只置脏标志、不立刻 free，避免与正在查表的播放任务竞态；
  // 真正的释放在这里统一做，文件被删掉时也不会残留旧表。
  if(s_ranges) { free(s_ranges); s_ranges = nullptr; }
  s_count = 0;
  s_rawCount = 0;   // R468: 重数前置零，文件被删/清空时不残留旧条数

  File f = LittleFS.open(kPath, "r");
  if(!f) return;

  char buf[256];

  // 第一遍：数非空行（按字节块读，避免逐字节调用拖慢起播）
  // R519（代码审查 M6）：lines 无上限，恶意/超大文件会让 lines*sizeof(IpRange)
  // 溢出或 OOM。封顶 65536 行（远大于实际 CIDR 表规模），超限即停止计数。
  constexpr size_t kMaxIpLines = 65536;
  size_t lines = 0;
  bool inLine = false;
  while(f.available() && lines < kMaxIpLines)
  {
    const int n = f.readBytes(buf, sizeof(buf));
    if(n <= 0) break;
    for(int i = 0; i < n; ++i)
    {
      const unsigned char ch = (unsigned char)buf[i];
      if(ch == '\n') { if(inLine) ++lines; inLine = false; }
      else if(ch != '\r' && ch != ' ' && ch != '\t') inLine = true;
      if(lines >= kMaxIpLines) break;
    }
  }
  if(inLine && lines < kMaxIpLines) ++lines;
  s_rawCount = lines;   // R468: 与 Web 补丁页 webIpWhiteCount() 同口径
  if(!lines) { f.close(); return; }

  IpRange *arr = (IpRange *)ps_malloc(lines * sizeof(IpRange));
  if(!arr) { f.close(); return; }

  // 第二遍：解析 CIDR（行跨块也能正确接续）
  f.seek(0);
  char line[64];
  size_t li = 0, idx = 0;
  while(f.available())
  {
    const int n = f.readBytes(buf, sizeof(buf));
    if(n <= 0) break;
    for(int i = 0; i < n; ++i)
    {
      const unsigned char ch = (unsigned char)buf[i];
      if(ch == '\n')
      {
        line[li] = '\0';
        IpRange r;
        if(li && idx < lines && parseCidr(line, r)) arr[idx++] = r;   // R519: 边界保护
        li = 0;
      }
      else if(ch != '\r' && li < sizeof(line) - 1)
      {
        line[li++] = (char)ch;
      }
    }
  }
  if(li)
  {
    line[li] = '\0';
    IpRange r;
    if(idx < lines && parseCidr(line, r)) arr[idx++] = r;   // R519: 边界保护
  }
  f.close();

  if(!idx) { free(arr); return; }

  std::sort(arr, arr + idx, [](const IpRange &a, const IpRange &b) {
    if(a.net != b.net) return a.net < b.net;
    return a.mask < b.mask;
  });

  // 合并被前一段完全包含的段，减少二分查找深度
  size_t w = 0;
  for(size_t i = 1; i < idx; ++i)
  {
    const uint32_t prevEnd = arr[w].net | ~arr[w].mask;
    if(arr[i].net >= arr[w].net && arr[i].net <= prevEnd && arr[w].mask <= arr[i].mask)
      continue;
    arr[++w] = arr[i];
  }
  idx = w + 1;

  s_ranges = arr;
  s_count  = idx;
  sysLog("ipwhite", "loaded %u CIDR ranges from %s (R464)", (unsigned)idx, kPath);
}

void IpWhiteList::load()
{
  ipwLock();
  loadLocked();
  ipwUnlock();
}

bool IpWhiteList::available()
{
  ipwLock();
  loadLocked();
  const bool ok = (s_count > 0);
  ipwUnlock();
  return ok;
}

bool IpWhiteList::isDomestic(const char *host)
{
  if(!host || !*host) return false;
  ipwLock();
  loadLocked();
  if(!s_ranges || !s_count)   // 未上传/坏文件：交由调用方回退域名启发式
  {
    ipwUnlock();
    return false;
  }

  const uint32_t now = millis();
  for(size_t i = 0; i < sizeof(s_dns) / sizeof(s_dns[0]); ++i)
  {
    DnsCacheEntry &e = s_dns[i];
    if(e.host[0] && strcmp(e.host, host) == 0 &&
       (uint32_t)(now - e.at) < kCacheTtlMs)
    {
      const bool cached = isDomesticIpLocked(e.ip);
      ipwUnlock();
      return cached;
    }
  }

  IPAddress ip;
  // ESP32 Arduino 3.x 的 hostByName 只有两参数（内部超时 5s），不能传第三个 timeout。
  // R472: 在锁内解析，避免两个任务同时打 LWIP DNS。
  if(!WiFi.hostByName(host, ip))
  {
    ipwUnlock();
    // R483 (W1): 原逻辑此处直接 return false，把域名一律判国外；DNS 污染/
    // 不响应时白名单起步优化完全失效。现在回退域名启发式，至少 .cn 与常见
    // 国内源域名仍按国内处理（走直连探测），未知域名仍判国外走连接。
    const bool guess = isDomesticByHostnameFallback(host);
    sysLog("ipwhite", "DNS failed for %s -> W1 域名启发式 domestic=%d (R483)",
           host, guess ? 1 : 0);
    return guess;
  }

  const bool found = isDomesticIpLocked(ip);
  DnsCacheEntry &slot = s_dns[s_dnsNext];
  strlcpy(slot.host, host, sizeof(slot.host));
  slot.ip  = ip;
  slot.at  = millis();
  s_dnsNext = (s_dnsNext + 1) % (sizeof(s_dns) / sizeof(s_dns[0]));
  ipwUnlock();

  sysLog("ipwhite", "%s -> %s domestic=%d (R464)", host, ip.toString().c_str(), found ? 1 : 0);
  return found;
}

void IpWhiteList::invalidate()
{
  // 只标脏，不立刻 free —— 释放放到 load() 里，避免与播放任务的查表竞态。
  ipwLock();
  s_loadTried = false;
  memset(s_dns, 0, sizeof(s_dns));
  s_dnsNext = 0;
  ipwUnlock();
}

size_t IpWhiteList::count()
{
  ipwLock();
  loadLocked();
  const size_t n = s_count;
  ipwUnlock();
  return n;
}

size_t IpWhiteList::rawCount()
{
  ipwLock();
  loadLocked();
  const size_t n = s_rawCount;
  ipwUnlock();
  return n;
}
