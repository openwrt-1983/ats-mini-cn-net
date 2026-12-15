// Network streaming helpers: direct connections, adaptive multi-lane audio,
// HTTP fetching, speed probing and mbedTLS PSRAM allocator setup.
// R250.1: ESP32 内置 网络连接 —— 多服务端支持

#include "Common.h"
#include "NetStream.h"
#include "Storage.h"
#include "SysLog.h"     // R250.3: sysLog() 写入 PSRAM ring buffer，/log 接口才能看到
#include "HeapTrace.h"

#include <LittleFS.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <mbedtls/sha256.h>
// R252: 内层 TLS（https 目标）——mbedTLS 直接跑在外层 WiFiClientSecure 之上
#include <mbedtls/ssl.h>
#include <mbedtls/entropy.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/error.h>
#include <mbedtls/platform.h>
#include <sys/select.h>   // R310: fdHasData() 用 select 做零等待探测
#include <sys/socket.h>   // R310: bioRecv() 用 recv(MSG_PEEK) 区分「暂时没数据」和「对端已关」
#include <errno.h>        // R312: 非阻塞 send/recv 判断 EAGAIN/EWOULDBLOCK
#include <esp_heap_caps.h>
#include <strings.h>      // R360: strcasecmp/strncasecmp

// R368b-D: 保护 close() 的「延后一代删除」槽。5 路并发下播放任务一次 stop
static SemaphoreHandle_t s_tcpConnectMutex = nullptr;
static SemaphoreHandle_t s_netDnsMutex  = nullptr;
static void netConnectLock()
{
  if(!s_tcpConnectMutex) s_tcpConnectMutex = xSemaphoreCreateMutex();
  if(s_tcpConnectMutex) xSemaphoreTake(s_tcpConnectMutex, portMAX_DELAY);
}
static void netConnectUnlock()
{
  if(s_tcpConnectMutex) xSemaphoreGive(s_tcpConnectMutex);
}
class NetConnectGuard
{
public:
  NetConnectGuard() { netConnectLock(); }
  ~NetConnectGuard() { netConnectUnlock(); }
};
static void *psram_calloc_cb(size_t n, size_t size)
{
  size_t total = n * size;
  if(total == 0) total = 1;
  void *p = heap_caps_malloc(total, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if(!p) p = heap_caps_malloc(total, MALLOC_CAP_8BIT);
  if(p) memset(p, 0, total);
  return p;
}

static void psram_free_cb(void *p)
{
  if(p) heap_caps_free(p);
}

static const char *kFwStampPath = "/net-fw.txt";
static const char *kSpeedPath   = "/net-speed.json";
static const char *kFwStamp = __DATE__ " " __TIME__;
void NetStream::initMbedtlsPsramEarly()
{
  static bool done = false;
  if(done) return;
  done = true;

  // PSRAM 可用才切。ESP32-S3 板（N8R2/N16R32）都有 PSRAM，但若板子没焊或初始化
  // 失败（heap_caps_malloc 全 nullptr），留一条走内部堆的退路。
  void *probe = psram_calloc_cb(1, 1);
  if(!probe)
  {
    sysLog("boot", "mbedtls alloc -> internal (no PSRAM)");
    return;
  }
  psram_free_cb(probe);

  int rc = mbedtls_platform_set_calloc_free(psram_calloc_cb, psram_free_cb);
  sysLog("boot", "mbedtls alloc -> %s (%s)",
         rc == 0 ? "PSRAM" : "internal",
         rc == 0 ? "OK" : "mbedtls rejected");
}

static bool isLanHost(const String &h)
{
  if(h == "localhost" || h.endsWith(".local")) return true;
  int a = 0, b = 0, c = 0, d = 0;
  if(sscanf(h.c_str(), "%d.%d.%d.%d", &a, &b, &c, &d) == 4)
  {
    if(a == 10 || a == 127) return true;
    if(a == 192 && b == 168) return true;
    if(a == 172 && b >= 16 && b <= 31) return true;
    if(a == 169 && b == 254) return true;
  }
  return false;
}

// R464: 域名启发式，仅在 IP 白名单未上传/坏文件时作为回退。
static bool isDomesticByHostname(const String &h)
{
  if(h.endsWith(".cn")) return true;
  const char *cnKeywords[] = {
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

// R464: host 是否国内（IP 白名单优先，回退域名启发式）。
bool NetStream::isDomesticHost(const char *host)
{
  if(!host || !*host) return true;
  String h(host);
  h.toLowerCase();
  if(isLanHost(h)) return true;
  if(IpWhiteList::available()) return IpWhiteList::isDomestic(host);
  return isDomesticByHostname(h);
}

bool NetStream::probeDirect(const char *host, uint16_t port, uint32_t timeoutMs)
{
  if(!host || !*host) return false;
  WiFiClient probe;
  probe.setTimeout(timeoutMs);
  bool ok = false;
  {
    NetConnectGuard connectGuard;   // R472: DNS+TCP connect 串行化
    ok = probe.connect(host, port, timeoutMs);
  }
  if(ok) probe.stop();
  return ok;
}

// ---------------- SHA224（直连 协议规定用 SHA224，不是 SHA256） ----------------

bool NetStream::saveSpeedResults(const int *ms)
{
  if(!ms) return false;
  JsonDocument doc;
  JsonArray arr = doc["ms"].to<JsonArray>();
  for(int i = 0; i < 8; i++) arr.add(ms[i]);
  const bool hasNtp = ntpIsAvailable();
  doc["ts"] = hasNtp ? (long)time(nullptr) : 0;
  doc["up"] = (unsigned long)millis();
  File f = LittleFS.open(kSpeedPath, "w");
  if(!f) return false;
  serializeJson(doc, f);
  f.close();
  return true;
}

int NetStream::loadSpeedResults(int *ms)
{
  File f = LittleFS.open(kSpeedPath, "r");
  if(!f) return -1;
  JsonDocument doc;
  const DeserializationError err = deserializeJson(doc, f);
  f.close();
  if(err) return -1;

  JsonArray arr = doc["ms"].as<JsonArray>();
  if(arr.size() != 8) return -1;
  for(int i = 0; i < 8; i++) ms[i] = arr[i].as<int>();

  // 距今多少分钟：能用 NTP 就对绝对时间，否则只能对同一次开机内的 millis
  const long ts = doc["ts"] | 0;
  const unsigned long up = doc["up"] | 0UL;
  if(ts > 0 && ntpIsAvailable())
  {
    long diff = (long)time(nullptr) - ts;
    if(diff < 0) diff = 0;
    return (int)(diff / 60);
  }
  if(up > 0 && millis() >= up) return (int)((millis() - up) / 60000UL);
  return -1;
}

// R264/R279: 网络测速面板用的轻量测速。成功返回往返毫秒数，失败返回 -2（界面显示“不通”）
namespace {

constexpr uint32_t LANE_CHUNK = 64U * 1024U;             // 每块默认 64KB（内存不足时自动降级，见 _chunk）
constexpr uint32_t LANE_CHUNK_MIN = 16U * 1024U;         // 块大小下限 16KB
constexpr int      LANE_MAX   = 5;                        // 最多 5 路
constexpr int      LANE_SLOTS = 6;                        // 重组窗口槽位数（5 路 + 1 冗余）
constexpr uint32_t LANE_DEFAULT_TARGET = 48U * 1024U;     // 码率未知时兜底目标 48KB/s
constexpr size_t   LANE_REQ_CAP = 4096;                    // 原始 HTTP 请求头缓冲容量
// R609: 当前读取块无进展超过此时间(ms)→判该路假死，关连接+重派，破解按序重组死锁。
// 正常一块 64KB，即使 172KB/s 需求也仅 0.4s 下完；3s 无任何字节属明确异常。
constexpr uint32_t LANE_STALL_MS = 3000;
// R599: pump 抽干缓冲——原 tmp[2048] 在 loopTask 栈上(栈仅9KB)，放大到16KB会爆栈，
// 故改 PSRAM 成员 _pumpBuf(16KB)。一次 pump 循环 read 直到本块填满或 av=0，
// 把每轮"只读2KB"变成"抽干已到数据"，破解拉模式下 R589 空转。guard 防死循环。
constexpr size_t   LANE_PUMP_BUF = 16U * 1024U;
constexpr int      LANE_PUMP_MAX_ROUNDS = 64;
                                                          // 注意：_reqBuf 是指针，sizeof(_reqBuf)==4，
                                                          // 必须用本常量，切勿再写 sizeof(_reqBuf)
static NetworkClient *directLaneConnect(const char *host, uint16_t port, bool ssl,
                                        uint32_t connectTimeoutMs = 20000)
{
  if(!host || !*host) return nullptr;
  if(ssl)
  {
    // R616: 国内单连接换回 Arduino 官方 NetworkClientSecure(=WiFiClientSecure)。
    // R589（用户实测不卡）时代 Audio 的 m_client 就是它，取流走官方驱动式
    // available()/read()；R598 换成自写 DirectTlsClient 后开始卡，R613/614/615
    // 三次微调都没治本。本处直接换回官方客户端，取流路径回到 R589 行为。
    // setInsecure() 照抄 R589 Audio.cpp:98（3.3.12=Arduino core 3.x），跳过证书
    // 校验兼容 WebDAV 自签/过期证书。阻塞握手只在起播同步调用、非取流热路径。
    NetworkClientSecure *s = new (std::nothrow) NetworkClientSecure();
    if(!s) return nullptr;
    s->setInsecure();
    s->setTimeout(20000);             // 读/写超时（官方文档默认 30s，收敛到 20s）
    // R647 审查修复（M9）：连接超时参数化——探针传 8000（原来写死 20000，
    // 探针最坏 20s 建连 + 8s 等响应头 ≈28s 卡住取流任务）。
    s->setConnectionTimeout(connectTimeoutMs);
    int r;
    { NetConnectGuard g; r = s->connect(host, port); }
    if(r != 1) { delete s; return nullptr; }
    return s;
  }
  WiFiClient *c = new (std::nothrow) WiFiClient();
  if(!c) return nullptr;
  c->setTimeout(20000);
  c->setConnectionTimeout(connectTimeoutMs);   // R647(M9)
  int r;
  { NetConnectGuard g; r = c->connect(host, port); }
  if(r != 1) { delete c; return nullptr; }
  return c;
}

struct LaneSlot {
  uint8_t *buf = nullptr;      // LANE_CHUNK bytes, PSRAM
  uint32_t idx = 0;            // 绝对块号（= 绝对偏移 / LANE_CHUNK）
  uint32_t filled = 0;         // 已下载字节
  uint32_t want = LANE_CHUNK;  // 期望字节（末块可能短）
  uint8_t  state = 0;          // 0=FREE 1=LOADING 2=READY
  uint32_t lastProg = 0;       // R609: 最近一次有下载进度的时间(millis)，死锁检测用
};

struct LaneConn {
  NetworkClient *tun = nullptr;
  int      slot = -1;          // 当前负责的槽（-1 = 空闲）
  bool     hdrDone = false;    // 本次响应的 HTTP 头是否已跳过
  int      hdrState = 0;       // \r\n\r\n 匹配状态机
  uint32_t bytes = 0;          // 累计下载（诊断）
  bool     closeAfter = false; // 源站忽略 Range 回整文件 → 读完本块即关连接，避免残留污染下次请求
  char     hdr[1024] = {0};    // 本次响应头（用于解析 Content-Length）
  uint32_t hdrLen = 0;
};

// R648（阿龙日志分析）：Range 探测结论负缓存——同 host:port 60 秒内不重探。
// 坚果云/数据胶囊连发 Range 探测触发服务器频控（200→401→403 波动），探测结论
// 又稳定（WHOLE/拒绝），重探纯浪费 2~8 秒。固定 4 槽轮转，host 超 63 字节
// 不缓存。probeRangeCapable 只在音频任务（流钩子）单线程调用，无需加锁。
struct RangeProbeCacheEntry
{
  char     host[64];
  uint16_t port;
  uint32_t at;
  bool     capable;
  int      status;
};
static RangeProbeCacheEntry s_rangeProbeCache[4];

// R656（阿龙 2026-12-14）：源站响应头快照——b644 实测坚果云「连接成功 505ms ok=1
// 但 fill=0KB 1 秒内 noAudio」，日志里没有源站真实响应，缺最后一块拼图。
// WHOLE/连接/直连所有响应头字节都过 LaneStream::read() 的透传分支，在此截取
// 前 280 字节存文件级静态区（LaneStream 析构后仍可安全读）。NetRadio 在 noAudio
// 报告处打出，一眼看出源站回的是 200+音频还是 401/403/404 错误页 / 200+CL0。
static char   s_lastRespHdr[300];
static size_t s_lastRespHdrLen = 0;
static int s_rangeProbeNext = 0;

class LaneStream : public NetworkClient
{
public:
  // R379: 当前实际在跑的路数 = 还活着（未关掉）的连接条数。
  // 降档时 stop() 会把多余连接置 nullptr，所以这里读到的就是"此刻几路在跑"，
  // 不是 _lanesWanted（目标档），UI 要的是真实值。
  int activeLanes() const
  {
    int n = 0;
    for(int i = 0; i < LANE_MAX; ++i) if(_lanes[i].tun) ++n;
    return n;
  }

  // R596: 是否国内直连并发（UI 上色用：国内蓝 / 连接绿）
  bool isDirect() const { return _directMode; }

  // R604: 源站是否支持 Range 分片（UI 画红叉用）。直连探测/连接 closeAfter 置位。
  bool rangeCapable() const { return _rangeOk; }

  LaneStream(const char *host, uint16_t port, bool ssl, uint32_t (*bitrateFn)(),
             uint32_t (*fillFn)(), NetworkClient *firstClient, bool directMode = true)
    : _port(port), _ssl(ssl), _bitrateFn(bitrateFn), _fillFn(fillFn),
      _directMode(directMode), _laneMin(1)
  {
    if(host) strlcpy(_host, host, sizeof(_host));
    s_lastRespHdrLen = 0;      // R656: 新流开始清旧快照
    s_lastRespHdr[0] = '\0';
    // lane0 连接由工厂函数预先建好（连接或直连；失败则整个返回 nullptr → Audio 直连）
    _lanes[0].tun = firstClient;
    if(_lanes[0].tun) _lanes[0].tun->setConnectionTimeout(20000);
    _connectedOnce = true;

    // R365: 并发与解码器按重要性排序——解码器缓冲优先。
    // 有意义的并发至少要 2 路 = 3 槽(2 数据 + 1 冗余)，最小块 16KB → 48KB，
    // 加 _reqBuf 4KB 与余量共 ~80KB。PSRAM 低于此就不为凑 1 路白占重组槽，
    // 直接进 passthrough（write/read/available 全程透传 lane0，零额外分配），
    // 把内存全留给解码器。实测内存不足时强行 1 路并发导致解码器 OOM 弹「无法解码」。
    const size_t psramFree = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    // R611（方案A）：国内直连一律单连接连续流。"单路就够"的源（数据胶囊/坚果云等）
    // 不再进 Range 并发，彻底绕开按序死锁 / 窗口不足 / 每块重建 TLS 三缺陷。
    // write() 收到完整请求头后仍探一次源站 Range 能力，但只为 UI 红叉保留语义，
    // 探测后无条件转 passthrough（见 applyProbeResult）。
    // 探测只在直连(_directMode)路径做；连接路径不探测、仍走 1→5 并发，行为不变。
    // 低 PSRAM 时仍无条件 passthrough（解码器优先，安全兜底），不探测。
    if(psramFree < 80U * 1024U)
    {
      _passthrough = true;
      _slotCount = 0;
      _laneLimit = 0;
      _memOk = false;
      sysLog("lane", "alloc SKIP low psram=%uKB -> passthrough (decoder priority)",
             (unsigned)(psramFree / 1024));
      return;
    }
    if(_directMode)
    {
      // R611: 直连仍探一次（仅记 UI 红叉语义），探测后无条件转单连接流式读。
      _directProbePending = true;
      sysLog("lane", "R611 domestic direct pending range probe (UI marker only -> single stream)");
    }

    // 分配重组槽：块大小自适应降级（64→32→16KB），任一策略成功即用。
    // 只要拿到 >=2 个槽就启用并发（2 路起步），不再因为一个槽失败就全盘 bypass。
    auto allocBuf = [](size_t sz) -> uint8_t *
    {
      uint8_t *p = (uint8_t *)heap_caps_malloc(sz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
      if(!p) p = (uint8_t *)heap_caps_malloc(sz, MALLOC_CAP_8BIT);
      if(!p) p = (uint8_t *)malloc(sz);
      return p;
    };
    _slotCount = 0;
    for(uint32_t trial = LANE_CHUNK; ; trial /= 2)
    {
      int ok = 0;
      for(int i = 0; i < LANE_SLOTS; ++i)
      {
        _slots[i].buf = allocBuf(trial);
        if(!_slots[i].buf) break;
        ++ok;
      }
      if(ok == LANE_SLOTS)
      {
        _chunk = trial; _slotCount = ok; break;         // 全部拿到，采用该块大小
      }
      // 未拿满：释放本次结果，降级重试
      for(int i = 0; i < LANE_SLOTS; ++i)
      {
        if(_slots[i].buf) { heap_caps_free(_slots[i].buf); _slots[i].buf = nullptr; }
      }
      if(trial > LANE_CHUNK_MIN) continue;              // 64→32→16
      // 已到下限仍拿不满：能拿几个算几个，用下限块大小
      ok = 0;
      for(int i = 0; i < LANE_SLOTS; ++i)
      {
        _slots[i].buf = allocBuf(trial);
        if(!_slots[i].buf) break;
        ++ok;
      }
      _chunk = trial; _slotCount = ok;
      break;
    }
    _laneLimit = _slotCount - 1;
    if(_laneLimit < 0) _laneLimit = 0;
    if(_laneLimit > LANE_MAX) _laneLimit = LANE_MAX;
    _memOk = (_slotCount >= 2);

    _reqBuf = (char *)htMalloc(HT_TLS, LANE_REQ_CAP, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if(!_reqBuf) _reqBuf = (char *)htMalloc(HT_TLS, LANE_REQ_CAP, MALLOC_CAP_8BIT);
    // R510（代码审查 H3）：总量>=80KB 但已碎片化时 _reqBuf 两次分配都会失败，
    // 此前只置 _memOk=false、_passthrough 仍为 false，write() 里 memcpy(_reqBuf)
    // 会对 NULL 解引用崩溃。这里一旦分配不到重组缓冲就立即进 passthrough——
    // write() 在入口直接透传 lane0，全程不再碰 _reqBuf（含 parseRequest/
    // enterPassthrough/makeRangeReq 链），把内存全留给解码器。
    if(!_reqBuf)
    {
      _memOk = false;
      _passthrough = true;
      sysLog("lane", "alloc _reqBuf FAILED -> passthrough (avoid NULL deref)");
    }

    // R599: pump 抽干缓冲(PSRAM 16KB)——替换原 pump 栈上 tmp[2048]（loopTask 栈仅9KB）
    // 仅在并发启用(非 passthrough/memOk)时分配；分配失败退回栈上小缓冲，保证不崩。
    if(_memOk && !_passthrough)
    {
      _pumpBuf = allocBuf(LANE_PUMP_BUF);
      if(!_pumpBuf)
        sysLog("lane", "R599 pumpBuf alloc FAILED -> fallback small stack tmp");
    }
    sysLog("lane", "alloc chunk=%uKB slots=%d/%d laneLimit=%d memOk=%d pumpBuf=%d heap=%uKB psram=%uKB",
           (unsigned)(_chunk / 1024), _slotCount, LANE_SLOTS, _laneLimit, _memOk ? 1 : 0,
           _pumpBuf ? 1 : 0,
           (unsigned)(ESP.getFreeHeap() / 1024),
           (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
    _lastTick = millis();
  }

  ~LaneStream() override
  {
    stop();
    for(int i = 0; i < LANE_SLOTS; ++i) if(_slots[i].buf) heap_caps_free(_slots[i].buf);
    if(_pumpBuf) { heap_caps_free(_pumpBuf); _pumpBuf = nullptr; }
    if(_reqBuf) htFree(_reqBuf);
  }

  // ---- NetworkClient 接口 ----
  int connect(const char *, uint16_t) override
  {
    // lane0 连接已在构造时由工厂函数建好；这里保持 NetworkClient 语义返回成功。
    return _lanes[0].tun ? 1 : 0;
  }
  int connect(const char *h, uint16_t p, int32_t) override { return connect(h, p); }
  int connect(IPAddress, uint16_t) override { return 1; }
  int connect(IPAddress, uint16_t, int32_t) override { return 1; }
  void setConnectionTimeout(uint32_t ms) override { _timeout = ms; }
  uint8_t connected() override
  {
    // R647 审查修复（H3b）：原来恒报已连接（_stopped ? 0 : 1）——底层 5 条连接
    // 全部死亡（WiFi 掉线/服务端断）也返回 1，Audio 的断连快速检测全部失真，
    // R510~R536 断网自愈被拖慢一个超时周期。现在：直播/复用/直通看 lane0
    // 实连；并发模式任一 lane 存活即连接；全死但有未吐完的重组数据时按
    // 客户端惯例保持可读（available>0）。
    if(_stopped) return 0;
    // R648：服务器拒绝（403 等）——连接层直接失败，Audio 的 connecttohost 快速
    // 放弃，NetRadio 报「连接失败」而不是硬读错误页 20 秒。
    if(_probeRejected) return 0;
    if(_liveMode)
    {
      if(_liveHdrPos < _realHdrLen) return 1;
      if(_liveBodyPos < _slots[0].filled) return 1;
      return _lanes[0].tun && _lanes[0].tun->connected() ? 1 : 0;
    }
    if(_passthrough) return _lanes[0].tun ? _lanes[0].tun->connected() : 0;
    for(int i = 0; i < LANE_MAX; ++i)
      if(_lanes[i].tun && _lanes[i].tun->connected()) return 1;
    if(_outHeaderPos < _outHeaderLen) return 1;
    for(int k = 0; k < _slotCount; ++k)
      if(_slots[k].state == 2) return 1;
    return 0;
  }
  void flush() override {}
  int peek() override { return -1; }

  size_t write(const uint8_t *buf, size_t size) override
  {
    if(_stopped || !buf || !size) return 0;
    if(_passthrough)
      return _lanes[0].tun ? _lanes[0].tun->write(buf, size) : 0;
    if(_reqReady)
    {
      // R647 审查修复（H3a）：Audio 的 m4a Range 会话在 drain 完旧响应后会在同一
      // 连接上发新请求（Audio.cpp drainRangeResponse 成功后 print(rqh)）。原来对
      // _reqReady 后的一切 write 静默吞掉（return size）——新请求被丢弃、
      // parseHttpRangeHeader 永远等不到响应 → seek 失败 → stopSong，连接 m4a
      // 的尾部 moov 读取全部踩坑。现在识别「以 GET 开头的新请求头」：转入复用
      // 直通（enterReusePassthrough）并把它原样转发给 lane0，后续 read/available
      // 直通原始字节，Audio 自己解析每段真实响应头。
      if(!_liveMode && size >= 4 && strncmp((const char *)buf, "GET ", 4) == 0)
      {
        enterReusePassthrough();
        return _lanes[0].tun ? _lanes[0].tun->write(buf, size) : 0;
      }
      return size;   // 请求已处理，其余 write 忽略
    }
    size_t take = size;
    // R361 修复：_reqBuf 是指针，sizeof(_reqBuf)==4（32位），此前只拷 3 字节就卡死，
    // 导致 parseRequest 从不执行、聚合流零数据。改用容量常量。
    if(take > LANE_REQ_CAP - 1 - _reqLen) take = LANE_REQ_CAP - 1 - _reqLen;
    memcpy(_reqBuf + _reqLen, buf, take);
    _reqLen += take;
    _reqBuf[_reqLen] = '\0';
    if(strstr(_reqBuf, "\r\n\r\n"))
    {
      _reqReady = true;
      // R611: 直连探源站 Range 能力仅为 UI 红叉留语义，探测后无条件单连接；
      // 连接(_directMode=false)无操作。探测会置 _passthrough，必须在此拦截、跳过 parseRequest。
      if(_directProbePending)
      {
        applyProbeResult();
        // R648：服务器拒绝（403 等）——请求头直接丢弃（不转发 lane0、不建单流），
        // 连接层快速失败。
        if(_probeRejected) return 0;
        if(_passthrough) return take;   // 已透传请求头，后续 read/available 走 passthrough
      }
      parseRequest();
    }
    return take;
  }
  size_t write(uint8_t b) override { return write(&b, 1); }

  // 关闭一条 lane 连接：普通 WiFiClient(Secure)，stop 后 delete。
  void closeLaneConn(NetworkClient *c)
  {
    if(!c) return;
    if(_directMode) { c->stop(); delete c; }
    else { c->stop(); delete c; }
  }

  void stop() override
  {
    if(_stopped) return;
    _stopped = true;
    for(int i = 0; i < LANE_MAX; ++i)
    {
      if(_lanes[i].tun)
      {
        closeLaneConn(_lanes[i].tun);
        _lanes[i].tun = nullptr;
        _lanes[i].slot = -1;
      }
    }
  }

  // R460: 内存紧急降档——把 lane1~4 的连接立刻关掉，只留 lane0，
  // 目标档压到 1，马上归还 4 套 mbedTLS 上下文（内部堆）。供播放起播门槛
  // 堆不足时调用，替代原来的「2 秒后重启自愈」。正在供数的槽标记为待重建，
  // 由后续 schedule() 在堆恢复后按需重新升档；本条流不中断。
  int trimForMemory()
  {
    if(_stopped) return 0;
    int freed = 0;
    for(int i = 1; i < LANE_MAX; ++i)
    {
      if(_lanes[i].tun)
      {
        closeLaneConn(_lanes[i].tun);
        _lanes[i].tun = nullptr;
        ++freed;
      }
      _lanes[i].slot = -1;
      _lanes[i].hdrDone = false;
      _lanes[i].hdrLen = 0;
    }
    // 释放 LOADING/READY 的重组槽（保留槽 0 给 lane0 继续用）
    for(int k = 1; k < _slotCount; ++k)
    {
      if(_slots[k].state != 0)
      {
        _slots[k].state = 0;
        if(_slots[k].buf) _slots[k].buf[0] = 0;
      }
    }
    _lanesWanted = 1;              // 压到最低档，阻止 pump 立刻重新升档
    _downMode = false;
    _enoughHold = 0;
    _downTimer = 0;
    if(freed)
      sysLog("lane", "trimForMemory freed %d lanes (R460)", freed);
    return freed;
  }

  int available() override
  {
    pump();
    // R648：服务器拒绝——读层直接报 -1（Audio 的 processWebFile 见 -1 快速
    // 失败，connecttohost 返回 false），不空等 20 秒超时。
    if(_probeRejected) return -1;
    if(_liveMode)
    {
      // R647 审查修复（H2）：直播/无长度流——先回放已消费的真实响应头与槽0已
      // 缓冲的 body，再看 lane0 原始字节。
      int n = 0;
      if(_liveHdrPos < _realHdrLen) n += (int)(_realHdrLen - _liveHdrPos);
      if(_liveBodyPos < _slots[0].filled) n += (int)(_slots[0].filled - _liveBodyPos);
      if(_lanes[0].tun) n += _lanes[0].tun->available();
      return n;
    }
    if(_passthrough) return _lanes[0].tun ? _lanes[0].tun->available() : 0;
    if(_outHeaderPos < _outHeaderLen) return (int)(_outHeaderLen - _outHeaderPos);
    if(!_headerReady) return 0;
    LaneSlot *s = findSlot(_readPos / _chunk);
    if(!s || s->state != 2) return 0;
    uint32_t off = _readPos % _chunk;
    return s->filled > off ? (int)(s->filled - off) : 0;
  }

  int read() override
  {
    uint8_t b = 0;
    int n = read(&b, 1);
    return n == 1 ? (int)b : -1;
  }

  int read(uint8_t *buf, size_t len) override
  {
    pump();
    if(_liveMode)
    {
      // R647 审查修复（H2）：真实响应头回放（无 Content-Length/chunked 的原始头
      // 交给 Audio 自行走流式）→ 槽0 已缓冲 body 回放 → lane0 原始字节直通。
      // 彻底绕开「块完成后注入新 Range 请求 → 后续音频字节被当 HTTP 头扫描
      // 丢弃 → lastProg 每字节刷新令 R609 自愈永久失效」的死循环。
      if(_liveHdrPos < _realHdrLen)
      {
        size_t n = len;
        if(n > _realHdrLen - _liveHdrPos) n = _realHdrLen - _liveHdrPos;
        memcpy(buf, _realHdr + _liveHdrPos, n);
        _liveHdrPos += (uint32_t)n;
        return (int)n;
      }
      if(_liveBodyPos < _slots[0].filled)
      {
        size_t n = len;
        if(n > _slots[0].filled - _liveBodyPos) n = _slots[0].filled - _liveBodyPos;
        memcpy(buf, _slots[0].buf + _liveBodyPos, n);
        _liveBodyPos += (uint32_t)n;
        return (int)n;
      }
      return _lanes[0].tun ? _lanes[0].tun->read(buf, len) : -1;
    }
    if(_passthrough)
    {
      if(!_lanes[0].tun) return -1;
      const int rn = _lanes[0].tun->read(buf, len);
      // R656: 响应头快照——透传前 280 字节存文件级静态区，头部收齐（\r\n\r\n）
      // 或写满即停，不影响转发。流销毁后 NetRadio 仍可安全读 s_lastRespHdr。
      if(rn > 0 && !_respHdrDone)
      {
        const size_t room = sizeof(s_lastRespHdr) - 1 - s_lastRespHdrLen;
        const size_t take = (size_t)rn < room ? (size_t)rn : room;
        memcpy(s_lastRespHdr + s_lastRespHdrLen, buf, take);
        s_lastRespHdrLen += take;
        s_lastRespHdr[s_lastRespHdrLen] = '\0';
        if(s_lastRespHdrLen >= sizeof(s_lastRespHdr) - 1 ||
           strstr(s_lastRespHdr, "\r\n\r\n"))
          _respHdrDone = true;
      }
      return rn;
    }
    // 先吐合成的 HTTP 响应头（让 Audio 正常解析 codec / 文件长度）
    if(_outHeaderPos < _outHeaderLen)
    {
      size_t n = len;
      if(n > _outHeaderLen - _outHeaderPos) n = _outHeaderLen - _outHeaderPos;
      memcpy(buf, _outHeader + _outHeaderPos, n);
      _outHeaderPos += n;
      return (int)n;
    }
    if(!_headerReady) return -1;
    // 从当前块按绝对偏移顺序吐数据
    uint32_t chunk = _readPos / _chunk;
    LaneSlot *s = findSlot(chunk);
    if(!s || s->state != 2) return -1;
    uint32_t off = _readPos % _chunk;
    if(off >= s->filled) return -1;
    size_t n = len;
    if(n > s->filled - off) n = s->filled - off;
    memcpy(buf, s->buf + off, n);
    _readPos += n;
    if(!_bodyStarted)
    {
      _bodyStarted = true;   // R368b-C: 已吐出首字节 body，测速采样从此有效
      // R372b（b399）：连接重建/起播后缓冲从 0 开始填充，此刻 fill 必然很低，
      // 若立即判 SHORT 会把"恢复期"误算成"供给不足"而盲升档。记下首字节
      // 时刻，给 3 秒宽限期让缓冲填起来，期间不动升降档判据。每次 Audio
      // 重连都会新建 LaneStream，这个宽限自动重新生效。
      _measureAt = millis();
    }
    // 块消费完 → 释放槽、把占用它的 lane 置回空闲（连接保留复用），再补下一块
    const bool blockDone = (uint64_t)_readPos >= (uint64_t)chunk * _chunk + s->want;
    if(blockDone)
    {
      const int slotNo = (int)(s - _slots);
      for(int i = 0; i < LANE_MAX; ++i)
        if(_lanes[i].slot == slotNo)
        {
          if(_lanes[i].closeAfter && _lanes[i].tun)
          {
            // 源站回整文件：连接里有我们需要之外的残留，关闭重建，避免污染
            closeLaneConn(_lanes[i].tun);
            _lanes[i].tun = nullptr;
          }
          _lanes[i].slot = -1;      // 连接复用（或等待重建）：schedule() 发下一个 Range
          _lanes[i].hdrDone = false;
          _lanes[i].hdrState = 0;
          _lanes[i].hdrLen = 0;
          _lanes[i].closeAfter = false;
          if(i == 0) _realHdrLen = 0;   // R368b-B：lane0 新块重新收头，清零旧头
          break;
        }
      s->state = 0;
      s->buf[0] = 0;
      schedule();
    }
    return (int)n;
  }

private:
  void parseRequest()
  {
    sysLog("lane", "req ready len=%u hasCRLF=%d", (unsigned)_reqLen,
           strstr(_reqBuf, "\r\n\r\n") ? 1 : 0);
    // 解析 GET /path HTTP/1.1 与 Range: bytes=N-
    if(strncmp(_reqBuf, "GET ", 4) == 0)
    {
      char *p1 = _reqBuf + 4;
      char *p2 = strchr(p1, ' ');
      if(p2)
      {
        size_t n = (size_t)(p2 - p1);
        if(n >= sizeof(_path)) n = sizeof(_path) - 1;
        memcpy(_path, p1, n);
        _path[n] = '\0';
      }
    }
    _rangeStart = 0;
    char *r = strstr(_reqBuf, "Range: bytes=");
    if(r) _rangeStart = strtoul(r + 13, nullptr, 10);

    // R465（用户拍板）：只要本条流走连接，一律走多路 Range 并发，不再按扩展名 bypass。
    // 上一版把 .m3u8/.m3u/.asx/.pls 打成 passthrough(单路)，用户明确指出「除了播客
    // RSS 拉取列表，其他所有播放都要多路并发并显示并发数」，320K 国外电台单路不够。
    // 播客 RSS 拉取走 httpGet()→直连连接() 拿原始 直连连接，根本
    // 不经过 LaneStream，本来就不受本并发逻辑管辖——那才是用户认可的例外。
    // 唯一保留的单路回退：_memOk=false（PSRAM 不足，解码器优先，安全兜底）。
    const bool bypass = _memOk ? false : true;
    if(bypass || !_lanes[0].tun)
    {
      enterPassthrough();
      return;
    }

    _readPos = _rangeStart;
    // R452/R457: 重连/起播直接拉满到实际上限档（正常=5），不再 2 路起步慢慢爬。
    // 实测 2→5 每秒 +1 路、每路重建连接 1.1~4.3s，全程 8~9s 才用上，期间
    // got 0~15KB/s < need 48KB/s 一直在卡；而且这段爬升每次重连都要重来一遍。
    // R457: 原头阶段守卫（只派前 2 块）让 UI 仍显示 2→5 爬升，且只有 2 路供数
    // 时续播预读 32KB/8s 只读到 17KB → seek 放弃 → 5 次重连全败。已取消守卫，
    // write 阶段一次派满到 _laneLimit。时序安全：请求头在 Audio::print(rqh)
    // 里同步发出，readHeader() 的 5000ms 超时在 write 返回之后才开始计时。
    // _laneLimit 已按实际重组槽数算好（内存不足会降），这里不会超过物理上限。
    // R596: 阿龙拍板——连接起播仍拉满；国内直连「最开始用一条，不够再逐条加」，
    // 所以起播 =1（之后由 tick() 每秒不够 +1、上限 _laneLimit，够了往降、保底 1）。
    _lanesWanted = _directMode ? 1 : _laneLimit;
    // R410(b410): 连接安全下限硬保 2 路（实测降到1路吞吐 12~32KB/s < 需求，缓冲
    // 抽干后又 1→5 重建连接是卡顿放大器）；国内直连保底 1 路（阿龙要求）。
    if(_lanesWanted > _laneLimit) _lanesWanted = _laneLimit;
    if(_lanesWanted < _laneMin) _lanesWanted = _laneMin;
    _initialDispatched = false;
    schedule();                       // 派前两块（含建 lane 1 连接，同步，在 readHeader 之前）
  }

  void enterPassthrough()
  {
    _passthrough = true;
    if(_lanes[0].tun)
      _lanes[0].tun->write((const uint8_t *)_reqBuf, _reqLen);
    sysLog("lane", "%s bypass(single) memOk=%d tun0=%d slots=%d chunk=%uKB",
           _path[0] ? _path : "?", _memOk ? 1 : 0, _lanes[0].tun ? 1 : 0,
           _slotCount, (unsigned)(_chunk / 1024));
  }

  // R647 审查修复（H2）：直播流（响应无 Content-Length：icecast 持续推流/
  // chunked）无法按 Range 分片重组——每条连接都是一次性的连续流。检测到后关掉
  // 其余 lane 与它们的槽；lane0 已消费的真实响应头由 read() 从 _realHdr 回放
  // （Audio 拿到无长度的真实头 → 流式自解析，chunked 也能自解），槽0 已缓冲的
  // body 随后回放，之后 read() 直通 lane0 原始字节。
  void enterLivePassthrough()
  {
    if(_liveMode || _stopped) return;
    _liveMode = true;
    for(int i = 1; i < LANE_MAX; ++i)
    {
      if(_lanes[i].tun) { closeLaneConn(_lanes[i].tun); _lanes[i].tun = nullptr; }
      _lanes[i].slot = -1;
    }
    for(int k = 1; k < _slotCount; ++k)
      if(_slots[k].state) { _slots[k].state = 0; if(_slots[k].buf) _slots[k].buf[0] = 0; }
    _rangeOk = false;    // UI 红叉：直播流无法分段
    _lanesWanted = 1;
    sysLog("lane", "R647 live stream (no Content-Length) -> single-lane raw passthrough");
  }

  // R647 审查修复（H3a）：Range 会话复用（m4a seek 后的新 GET）转入直通——
  // 新请求由 write() 原样转发 lane0，响应由 Audio 自行解析（真实 HTTP 头
  // 语义，drainRangeResponse/parseHttpRangeHeader 的契约），其余 lane 与未
  // 消费槽全部丢弃（Audio 已 drain 完它要的段）。
  void enterReusePassthrough()
  {
    if(_stopped) return;
    _liveMode = false;
    _passthrough = true;
    for(int i = 1; i < LANE_MAX; ++i)
    {
      if(_lanes[i].tun) { closeLaneConn(_lanes[i].tun); _lanes[i].tun = nullptr; }
      _lanes[i].slot = -1;
    }
    for(int k = 0; k < _slotCount; ++k)
      if(_slots[k].state) { _slots[k].state = 0; if(_slots[k].buf) _slots[k].buf[0] = 0; }
    sysLog("lane", "R647 range-session reuse -> passthrough on lane0");
  }

  LaneSlot *findSlot(uint32_t idx)
  {
    for(int i = 0; i < _slotCount; ++i)
      if(_slots[i].state != 0 && _slots[i].idx == idx) return &_slots[i];
    return nullptr;
  }

  bool findNextChunk(uint32_t from, uint32_t &out)
  {
    for(uint32_t c = from; c < from + (uint32_t)_slotCount; ++c)
    {
      bool used = false;
      for(int i = 0; i < _slotCount; ++i)
        if(_slots[i].state != 0 && _slots[i].idx == c) { used = true; break; }
      if(!used) { out = c; return true; }
    }
    return false;
  }

  // 用原始请求头派生一条带指定 Range 的请求（保留 Host/Authorization/UA 等）
  int makeRangeReq(uint32_t start, uint32_t end, char *out, size_t cap)
  {
    // 复制原始请求头，替换 Range 行
    const char *r = strstr(_reqBuf, "Range: bytes=");
    if(!r)
      return snprintf(out, cap, "%s", _reqBuf);
    size_t headLen = (size_t)(r - _reqBuf);
    const char *eol = strstr(r, "\r\n");
    size_t tailOff = eol ? (size_t)(eol - _reqBuf) + 2 : _reqLen;
    int n = snprintf(out, cap, "%.*sRange: bytes=%lu-%lu\r\n%s",
                     (int)headLen, _reqBuf,
                     (unsigned long)start, (unsigned long)end,
                     _reqBuf + tailOff);
    if(n < 0) n = 0;
    if((size_t)n >= cap) n = (int)cap - 1;
    return n;
  }

  // R603: 探测源站是否尊重带 end 的 Range（决定直连走并发还是单连接）。
  // 用 Audio 已给的完整请求头（含 Authorization/Host/UA）派生 `Range: bytes=0-20479`，
  // 走一条临时直连连接发出，读响应头判定：
  //   206 且 Content-Length <= 21KB（只回探测段）→ 尊重分段 → true → 并发；
  //   200 或 Content-Length 远大于探测段（回整文件）→ false → passthrough 单连接。
  // 判据与既有 closeAfter（respLen > s.want + 64）同源。连接路径不会调用本函数。
  bool probeRangeCapable()
  {
    // R648（阿龙日志分析）：Range 探测负缓存——同 host:port 60 秒内不重探。
    // 坚果云/数据胶囊连发 Range 探测会触发服务器频控（实测同服务器探测结果
    // 200→401→403 波动），且探测结论稳定（capable 或拒绝），重探纯浪费 2~8 秒。
    // 缓存命中直接返回上次结论（403 时 _probeStatus 成员保留，applyProbeResult
    // 照样走拒绝路径，行为一致）。
    for(int i = 0; i < 4; i++)
    {
      auto &ce = s_rangeProbeCache[i];
      if(ce.host[0] && ce.port == _port && !strcmp(ce.host, _host) &&
         (int32_t)(millis() - ce.at) < 60000)
        return ce.capable;
    }

    char req[1024];
    int n = makeRangeReq(0, 20479, req, sizeof(req));
    // R647 审查修复（M9）：探针建连超时 8s（原来 directLaneConnect 内部已用
    // 20s 完成建连，后面那行 setConnectionTimeout(8000) 对已建立的连接无效；
    // 读响应头循环的 8s 上限保留）。
    NetworkClient *p = directLaneConnect(_host, _port, _ssl, 8000);
    if(!p)
    {
      sysLog("lane", "R603 range probe connect FAILED -> assume whole-file (single)");
      return false;
    }
    p->write((const uint8_t *)req, (size_t)n);
    // R645①只读探针：记实际发出的探测 Range 头（去掉 CRLF，截 40 字符防超 110B 日志槽）
    {
      char rh[41] = {0};
      const char *rr = strstr(req, "Range:");
      if(rr)
      {
        int rl = 0;
        while(rr[rl] && rr[rl] != '\r' && rr[rl] != '\n' && rl < 40) { rh[rl] = rr[rl]; ++rl; }
        rh[rl] = '\0';
      }
      sysLog("lane", "R645 probe req %s", rh);
    }

    char hdr[2048];
    int hl = 0, hs = 0;
    uint32_t t0 = millis();
    while(millis() - t0 < 8000 && hl < (int)sizeof(hdr) - 1)
    {
      int av = p->available();
      if(av <= 0) { delay(2); continue; }
      int c = p->read();
      if(c < 0) { delay(2); continue; }
      hdr[hl++] = (char)c;
      if(hs == 0 && c == '\r') hs = 1;
      else if(hs == 1 && c == '\n') hs = 2;
      else if(hs == 2 && c == '\r') hs = 3;
      else if(hs == 3 && c == '\n') break;
      else hs = (c == '\r') ? 1 : 0;
    }
    hdr[hl] = '\0';
    // R645①只读探针（必须在 close 前采样）：探测响应首行状态 + 读完头后 body 可读字节。
    // avail>0 说明源站在探测连接上确实吐了数据（后面 0 字节是透传路径问题）；
    // avail=0 且 clen 正常 → 源站探测连接只给头不给 body（空响应）。
    // R648：同时解析首行状态码——非 2xx（401/403/404/5xx）说明服务器明确拒绝，
    // 不能当「不支持 Range」继续 WHOLE 硬读（坚果云 403 错误页被当文件读→
    // 「无法解码」就是这么来的）。
    {
      int av = p->available();
      char st[25] = {0};
      int sl = 0;
      while(sl < 24 && hdr[sl] && hdr[sl] != '\r' && hdr[sl] != '\n') { st[sl] = hdr[sl]; ++sl; }
      st[sl] = '\0';
      sysLog("lane", "R645 probe st=%s av=%d", st, av);
      // R648：状态码解析（"HTTP/1.1 403 Forbidden" → 403）。3xx 重定向按 2xx 放行
      // （跟随重定向的源站正常）；>=400 记录拒绝码。
      _probeStatus = 200;
      const char *sp1 = strchr(hdr, ' ');
      if(sp1)
      {
        int code = atoi(sp1 + 1);
        if(code >= 300 && code < 400) code = 200;   // 重定向按可访问处理
        _probeStatus = code;
      }
    }
    closeLaneConn(p);

    const bool is206 = strstr(hdr, "206") != nullptr;
    uint32_t clen = 0;
    char *cl = strstr(hdr, "Content-Length:");
    if(cl) clen = strtoul(cl + 15, nullptr, 10);
    // 尊重分段：206 且响应段长度接近探测请求(20480)，允许少量余量
    const bool capable = is206 && clen > 0 && clen <= 21U * 1024U;
    sysLog("lane", "R603 range probe %s:%u 206=%d clen=%u -> %s",
           _host, _port, is206 ? 1 : 0, (unsigned)clen, capable ? "RANGE(concurrent)" : "WHOLE(single)");
    // R648：结论入负缓存（60s 内同 host:port 不重探，避开频控）。
    {
      auto &ce = s_rangeProbeCache[s_rangeProbeNext];
      s_rangeProbeNext = (s_rangeProbeNext + 1) & 3;
      strlcpy(ce.host, _host, sizeof(ce.host));
      ce.port = _port;
      ce.at = millis();
      ce.capable = capable;
      ce.status = _probeStatus;
    }
    return capable;
  }

  // R603: 探测结论落地——不支持分段则转 passthrough，把 Audio 的原始请求
  // （Range: bytes=0-，已缓存在 _reqBuf）原样透传给 lane0 建好的连接。
  void applyProbeResult()
  {
    if(!_directProbePending) return;
    _directProbePending = false;

    // R648 勘误（阿龙 2026-12-14 实测反馈）：坚果云对【带 Range 的探测请求】回 403，
    // 但对【真实播放请求（不带 Range / open-ended）】是放行的——之前固件探测见 403
    // → WHOLE 单流硬读 → **能播**（只是慢/卡）。R648 初版把 403 当「服务器拒绝」
    // 直接放弃播放，误杀了能播的源。403 的正确语义只是「不支持 Range 分段」：
    // 落到下面 WHOLE 单流路径继续播（老行为），不放弃。_probeRejected 机制保留但
    // 不再由 403 触发（仅留作未来真·拒绝场景的钩子）。负缓存（60s 不重探）保留——
    // 避免坚果云/数据胶囊连发探测触发频控（200→401→403 波动）。
    // 真正的连接失败（建连超时/拒绝）在 probeRangeCapable 里已按 WHOLE 兜底，不在此处理。

    // R649（阿龙 2026-12-14 定）：国内并发全撤——数据胶囊/坚果云等国内源永远
    // WHOLE 单连接连续流，不走分片并发。R645 的 range-capable→CONCURRENT 路径
    // 对国内源无益（单流就够，并发重组/窗口/TLS 重建反而更慢），且 403 探测
    // 误判曾导致不能播。现在 applyProbeResult() 里 _rangeOk 不再触发并发，
    // 一律落 WHOLE passthrough 单流。
    // _rangeOk 仅保留给 UI 红叉语义。

    // R654b（阿龙 2026-12-14）：并发全撤后 Range 探测的唯一产出只剩 UI 红叉
    // 语义，但每次播放白付一次 TLS 握手 + 探测往返（数据胶囊实测重建 TLS
    // 1.1s/次、坚果云 2~8s），且探测请求与紧随其后的播放请求两连发，是触发
    // 服务端频控/风控（坚果云 403 波动）的头号嫌疑。现在直连路径不再探测：
    // 收到请求头直接落 WHOLE 剥 Range 透传——起播快 2~8 秒（用户要求的
    // "速度调快"），频控风险一并消除。_rangeOk 保持默认 true（UI 乐观不画
    // 红叉）。probeRangeCapable()/负缓存保留为死代码，留给未来真·并发场景。
    // R611: 并发专用资源立刻释放，播放期间别白占 PSRAM（单连接一个字节都不用）。
    // 置 nullptr 后析构里的二次 heap_caps_free 是安全的。
    for(int i = 0; i < LANE_SLOTS; ++i)
    {
      if(_slots[i].buf) { heap_caps_free(_slots[i].buf); _slots[i].buf = nullptr; }
    }
    if(_pumpBuf) { heap_caps_free(_pumpBuf); _pumpBuf = nullptr; }

    // 源站原请求头透传给预建好的 lane0，握手仅 1 次。
    // R651（阿龙 2026-12-14 实测）：坚果云等源站对 `Range: bytes=0-`（open-ended）
    // 也回 403——WHOLE 单流透传这个头 → fill=0 → 无法解码。剥掉 Range 行，让源站
    // 按普通 GET 放行（回 200 + Content-Length + body）。WHOLE 单流本就不需要 Range
    // （从字节 0 读到文件尾），剥掉安全。分两段写给 lane0：①Range 行之前 ②Range 行之后。
    _passthrough = true;
    _slotCount = 0;
    _laneLimit = 0;
    _memOk = false;
    if(_lanes[0].tun && _reqBuf)
    {
      // 找任意 Range 行（"Range: bytes=0-\r\n" 或 "Range: bytes=0-20479\r\n"）
      const char *rng = strstr(_reqBuf, "Range:");
      if(rng)
      {
        const char *eol = strstr(rng, "\r\n");
        if(eol)
        {
          const size_t before = rng - _reqBuf;
          const size_t skip  = (eol + 2) - rng;   // 含 \r\n
          if(before > 0) _lanes[0].tun->write((const uint8_t *)_reqBuf, before);
          _lanes[0].tun->write((const uint8_t *)(eol + 2), _reqLen - before - skip);
        }
        else
          _lanes[0].tun->write((const uint8_t *)_reqBuf, _reqLen);
      }
      else
        _lanes[0].tun->write((const uint8_t *)_reqBuf, _reqLen);
    }
    {
      const char *eol1 = strstr(_reqBuf, "\r\n");
      int fl = eol1 ? (int)(eol1 - _reqBuf) : (int)strlen(_reqBuf);
      // R658: 原来只打前 72 字节，中文文件名的编码路径被截断看不全。
      // 拆成每条 88 字节的多条日志打全首行（GET 路径 + HTTP 版本），只读。
      int off = 0, part = 0;
      while(off < fl && part < 6)
      {
        int n = fl - off;
        if(n > 88) n = 88;
        sysLog("lane", "R658 请求行[%d]: %.*s", part, n, _reqBuf + off);
        off += n;
        ++part;
      }
      sysLog("lane", "R656 WHOLE single stream (no probe, Range stripped) -> no lanes%s",
             strstr(_reqBuf, "Authorization:") ? " [auth]" : " [NO-auth]");
    }
  }

  void schedule()
  {
    if(_passthrough || !_memOk || !_reqReady) return;
    // R465 保险：小文件（播放列表文本等）总长小于一块时，到达 total 后必须停止派块，
    // 否则 findNextChunk() 会把已消费的块号当空闲再派一遍，造成同一段无限重下。
    if(_total && _readPos >= _total) return;
    // R457: 取消「头阶段只派 2 块」守卫，重连/起播一次派满到目标档（正常=5）。
    // 原先为怕同步建 5 条连接阻塞 readHeader 才留 2 块，但实测 readHeader 的
    // 5000ms 超时从 write 返回后才开始计时，建连接发生在 write() 内部，不会
    // 触发读头超时；反倒是只有 2 路时续播预读 32KB 读不满，seek 放弃→重连全败。
    // _initialDispatched 仍保留，避免同一请求头重复派块。

    uint32_t readChunk = (uint32_t)(_readPos / _chunk);
    // R457: 直接按目标档派块（重连即 5），不再头阶段压到 2。
    const int wanted = _lanesWanted;
    // 统计当前活跃 lane 数
    int active = 0;
    for(int i = 0; i < LANE_MAX; ++i) if(_lanes[i].slot >= 0) ++active;
    if(active >= wanted) return;

    for(int i = 0; i < LANE_MAX && active < wanted; ++i)
    {
      LaneConn &l = _lanes[i];
      if(l.slot >= 0) continue;
      uint32_t chunk;
      if(!findNextChunk(readChunk, chunk)) break;

      // 找空闲槽（只在实际分配到的槽里找，降级后尾部槽 buf 为空不可用）
      int si = -1;
      for(int k = 0; k < _slotCount; ++k) if(_slots[k].state == 0) { si = k; break; }
      if(si < 0) break;

      // 建连（同步；仅升路/起播时发生，不在音频紧读路径高频触发）
      if(!l.tun)
      {
        l.tun = directLaneConnect(_host, _port, _ssl);
        if(!l.tun)
        {
          sysLog("lane", "R596 lane%d direct connect failed", i + 1);
          break;
        }
        l.tun->setConnectionTimeout(20000);
      }
      l.hdrDone = false;
      l.hdrState = 0;

      uint32_t start = chunk * _chunk;
      uint32_t end = start + _chunk - 1;
      uint32_t want = _chunk;
      if(_total && end >= _total) { end = _total - 1; want = _total - start; }
      char req[1024];
      int n = makeRangeReq(start, end, req, sizeof(req));
      l.tun->write((const uint8_t *)req, (size_t)n);

      LaneSlot &s = _slots[si];
      s.idx = chunk; s.filled = 0; s.want = want; s.state = 1;
      s.lastProg = millis();          // R609: 新块起始进度时间，避免沿用旧时间戳误判死锁
      l.slot = si;
      ++active;
    }
    if(!_headerReady) _initialDispatched = true;
    if(active != _lastActive)
    {
      sysLog("lane", "active %d/%d want=%d heap=%uKB psram=%uKB",
             active, LANE_MAX, _lanesWanted,
             (unsigned)(ESP.getFreeHeap() / 1024),
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
      _lastActive = active;
    }
  }

  void buildSyntheticHeader()
  {
    // R368b-A：整条流只合成一次对外头。后续 lane0 每块的新响应头只用于
    // 本块 closeAfter 判定，绝不再走到这里重建（否则每次 strtok 破坏
    // _realHdr，total 解析失败→0x7FFFFFFF，且每 5 秒刷 header ready）。
    if(_syntheticHeaderDone) return;
    _syntheticHeaderDone = true;
    _realHdr[_realHdrLen] = '\0';
    char ct[64] = "audio/mpeg";
    uint32_t total = 0;
    int status = 0;
    char location[768] = {0};   // cloudfront 带签名 token 的 Location 可能较长
    // R368b-B：strtok 是破坏性解析（把 \r\n 改成 \0）。即便只调一次，也用
    // strtok_r + 本地 save 指针，避免源串被改写、便于以后复用与审查。
    char *save = nullptr;
    char *line = strtok_r(_realHdr, "\r\n", &save);
    while(line)
    {
      if(strncasecmp(line, "HTTP/", 5) == 0)
      {
        // "HTTP/1.1 302 Found" → 跳过 "HTTP/1.1 " 8+1 位取状态码
        const char *sp = strchr(line, ' ');
        if(sp) status = atoi(sp + 1);
      }
      else if(strncasecmp(line, "Location:", 9) == 0)
      {
        char *v = line + 9;
        while(*v == ' ') ++v;
        strlcpy(location, v, sizeof(location));
      }
      else if(strncasecmp(line, "Content-Type:", 13) == 0)
      {
        char *v = line + 13;
        while(*v == ' ') ++v;
        size_t n = 0;
        while(v[n] && v[n] != ';' && n < sizeof(ct) - 1) { ct[n] = v[n]; ++n; }
        ct[n] = '\0';
      }
      else if(strncasecmp(line, "Content-Range:", 14) == 0)
      {
        char *slash = strrchr(line, '/');
        if(slash) total = strtoul(slash + 1, nullptr, 10);
      }
      else if(strncasecmp(line, "Content-Length:", 15) == 0 && total == 0)
        total = strtoul(line + 15, nullptr, 10);
      line = strtok_r(nullptr, "\r\n", &save);
    }

    // R366: 源站 3xx 重定向（anchor.fm 等会把 enclosure 302 到真 CDN）：
    // 旧实现无条件把响应伪造成 206 + total(错误页长度 117)，吞掉 Location，
    // Audio 看不到跳转 → 把 117 字节错误页当音频读 90s → 弹「无法解码」。
    // b390 bypass(single) 时源站真实 302 + Location 原样透传，Audio 既有逻辑
    // (parseHeaderLine → Redirect → stop + httpPrint) 能跟随到 cloudfront 拿真音频。
    // 这里检出 3xx + 绝对 Location 就合成重定向头交回 Audio 走同一条已验证路径。
    if(status >= 300 && status < 400 &&
       (strncmp(location, "http://", 7) == 0 || strncmp(location, "https://", 8) == 0))
    {
      int n = snprintf(_outHeader, sizeof(_outHeader),
                       "HTTP/1.1 %d Redirect\r\n"
                       "Location: %s\r\n"
                       "Content-Length: 0\r\n"
                       "\r\n",
                       status, location);
      if(n < 0) n = 0;
      if((size_t)n >= sizeof(_outHeader)) n = sizeof(_outHeader) - 1;
      _outHeaderLen = (uint32_t)n;
      _outHeaderPos = 0;
      _total = 0;
      _headerReady = true;
      sysLog("lane", "redirect %d -> Audio follows Location (%.96s)", status, location);
      return;
    }

    if(!total) total = 0x7FFFFFFFu;   // 源站没给长度：让 Audio 一直读到我们停
    _total = total;

    // R465 保险：首轮派块时 _total 还是 0，各槽 want 被设成整块(64KB)。小文件
    // （播放列表文本等）真实长度可能只有几 KB，不收敛 want 就永远填不满槽、
    // read() 一直返回 -1。按真实 total 收敛；完全越界的槽直接回收连接，避免
    // 白占资源、UI 虚报路数。
    if(total != 0x7FFFFFFFu)
    {
      for(int k = 0; k < _slotCount; ++k)
      {
        LaneSlot &sl = _slots[k];
        if(sl.state == 0) continue;
        const uint32_t st = sl.idx * _chunk;
        if(st >= total)
        {
          for(int i = 0; i < LANE_MAX; ++i)
            if(_lanes[i].slot == k)
            {
              if(_lanes[i].tun) { closeLaneConn(_lanes[i].tun); _lanes[i].tun = nullptr; }
              _lanes[i].slot = -1;
              _lanes[i].hdrDone = false;
              _lanes[i].hdrLen = 0;
              break;
            }
          sl.state = 0;
          continue;
        }
        const uint32_t remaining = total - st;
        if(sl.want > remaining) sl.want = remaining;
      }
    }

    int n = snprintf(_outHeader, sizeof(_outHeader),
                     "HTTP/1.1 206 Partial Content\r\n"
                     "Content-Type: %s\r\n"
                     "Content-Range: bytes %lu-%lu/%lu\r\n"
                     "Content-Length: %lu\r\n"
                     "Accept-Ranges: bytes\r\n"
                     "Connection: keep-alive\r\n"
                     "\r\n",
                     ct,
                     (unsigned long)_rangeStart,
                     (unsigned long)(total == 0x7FFFFFFFu ? total : total - 1),
                     (unsigned long)total,
                     // R532（第二轮复审中危5）：_rangeStart 来自对端 Range 头 strtoul，
                     // 异常值可大于 total，total-_rangeStart 无符号下溢成巨大 Content-Length
                     // 导致客户端假缓冲。钳到 0，与上面的 remaining 口径一致。
                     (unsigned long)(total == 0x7FFFFFFFu ? total :
                                     (total > _rangeStart ? total - _rangeStart : 0)));
    if(n < 0) n = 0;
    if((size_t)n >= sizeof(_outHeader)) n = sizeof(_outHeader) - 1;
    _outHeaderLen = (uint32_t)n;
    _outHeaderPos = 0;
    _headerReady = true;
    sysLog("lane", "header ready type=%s total=%u range=%u", ct, total, _rangeStart);
  }

  // 非阻塞推进所有 lane：跳过 HTTP 头、把 body 写入对应槽
  void pump()
  {
    if(_stopped || _passthrough) return;
    // R647 审查修复（H2）：直播模式不再推进 lane 状态机（read() 直通 lane0）；
    // 检测点所在的当前轮次会把已读 body 继续写进槽0 供回放，后续轮次直接返回。
    if(_liveMode) return;
    uint32_t now = millis();
    // 每秒评估路数（合成头就绪后才开始，起播头阶段不建连接）
    if(_headerReady && (uint32_t)(now - _lastTick) >= 1000)
    {
      tick(now - _lastTick);
      _lastTick = now;
      // 路数变化后立刻按新目标派块（升速不必等当前块播完才生效）
      schedule();
    }

    // R599: 抽干缓冲——优先用 PSRAM 成员 _pumpBuf(16KB)，未分配到则退回栈上小缓冲。
    // 栈上只留 2KB 兜底，绝不在 loopTask 栈(9KB)放大数组。
    uint8_t stackTmp[2048];
    uint8_t *buf = _pumpBuf ? _pumpBuf : stackTmp;
    const size_t bufCap = _pumpBuf ? LANE_PUMP_BUF : sizeof(stackTmp);
    for(int i = 0; i < LANE_MAX; ++i)
    {
      LaneConn &l = _lanes[i];
      if(!l.tun || l.slot < 0) continue;
      LaneSlot &s = _slots[l.slot];
      // R599: 循环抽干——一次 pump 把本 lane 当前已到的数据尽量读进槽，
      // 直到本块填满(state==2)/av=0/到达 guard 上限。替代原"每轮只读一次2KB"，
      // 破解拉模式下 R589 抽干循环因 available()==0 空转导致的取流瓶颈。
      // guard 防异常：即便源站持续灌数据也不会在单 lane 上无限打转卡住其它 lane。
      int rounds = 0;
      while(s.state == 1 && rounds++ < LANE_PUMP_MAX_ROUNDS)
      {
        int av = l.tun->available();
        if(av <= 0) break;
        if((size_t)av > bufCap) av = (int)bufCap;
        int got = l.tun->read(buf, (size_t)av);
        if(got <= 0) break;
        s.lastProg = now;                     // R609: 任意字节到达(含HTTP头)即刷新，真·假死才超时

        int p = 0;
        // 跳过响应头（每条连接都存头解析 Content-Length；lane 0 另存一份用于合成头）
        if(!l.hdrDone)
        {
          while(p < got)
          {
            char c = (char)buf[p];
            if(i == 0 && _realHdrLen < sizeof(_realHdr) - 1)
              _realHdr[_realHdrLen++] = c;
            if(l.hdrLen < sizeof(l.hdr) - 1) l.hdr[l.hdrLen++] = c;
            ++p;
            if(l.hdrState == 0 && c == '\r') l.hdrState = 1;
            else if(l.hdrState == 1 && c == '\n') l.hdrState = 2;
            else if(l.hdrState == 2 && c == '\r') l.hdrState = 3;
            else if(l.hdrState == 3 && c == '\n') { l.hdrDone = true; break; }
            else l.hdrState = (c == '\r') ? 1 : 0;
          }
          if(!l.hdrDone) continue;
          l.hdr[l.hdrLen] = '\0';
          // 源站是否忽略了 Range 上限、回整文件？若是，读完本块就关连接，
          // 否则残留 body 会污染这条连接上下一个 Range 响应。
          uint32_t respLen = 0;
          char *cl = strstr(l.hdr, "Content-Length:");
          if(cl) respLen = strtoul(cl + 15, nullptr, 10);
          l.closeAfter = (respLen > s.want + 64);
          // R604: 连接源回整段(忽略 Range end)=不支持分片 → UI 标记红叉。
          if(l.closeAfter) _rangeOk = false;
          // R647 审查修复（H2）：lane0 首响应无 Content-Length = 直播/无长度流，
          // Range 分片重组不可能成立（块完成后重注入请求必被当垃圾字节扫掉，
          // 且 lastProg 每字节刷新令 R609 自愈永久失效）→ 转单路直通，真实头
          // 回放给 Audio。其余 lane 的同型响应不再关心（马上被关闭）。
          if(i == 0 && respLen == 0 && !_passthrough)
          {
            enterLivePassthrough();
          }
          else if(i == 0) buildSyntheticHeader();
        }
        // body 写入槽（严格只写本块 want 字节）
        if(p < got && s.state == 1)
        {
          size_t n = (size_t)(got - p);
          if(n > s.want - s.filled) n = s.want - s.filled;
          if(n > 0)
          {
            memcpy(s.buf + s.filled, buf + p, n);
            s.filled += (uint32_t)n;
            l.bytes += (uint32_t)n;
            _gotBytes += (uint32_t)n;
            if(s.filled >= s.want) s.state = 2;   // READY
          }
        }
      }  // while 抽干
    }
  }

  // R609: 按序重组死锁自愈。read() 严格按序只认 _readPos 所在块且须 state==2(READY)，
  // 若该块那一路连接假死（av=0 但连接没断、仍占 slot 被算 active），pump 永远填不满它、
  // schedule 又因路数够不补派 → 后面块全下好也吐不出 → win=0 20s 报失败（实测播到88%
  // 块593 卡死）。这里每秒检测：当前读取块若长时间无任何进度，判定假死——关掉负责它的
  // 连接、释放槽、立刻重派该块，让别的路重下，恢复按序交付。连接实现零改动。
  void checkStall()
  {
    if(_stopped || _passthrough || !_headerReady || !_bodyStarted) return;
    if(_total && _readPos >= _total) return;          // 已播完，非死锁
    const uint32_t now = millis();
    const uint32_t rchunk = (uint32_t)(_readPos / _chunk);
    LaneSlot *s = findSlot(rchunk);
    bool stalled = false;
    if(s && s->state == 1)
    {
      // 当前块在 LOADING 但长时间没数据 → 该路假死
      if(s->lastProg && (uint32_t)(now - s->lastProg) > LANE_STALL_MS) stalled = true;
    }
    else if(!s && _initialDispatched)
    {
      // 当前读取块没有任何槽在下它（调度漏块）→ 补派。给 3s 宽限，避开起播/消费间隙。
      if(!_stallNoSlotAt) _stallNoSlotAt = now;
      if((uint32_t)(now - _stallNoSlotAt) > LANE_STALL_MS) stalled = true;
    }
    else _stallNoSlotAt = 0;
    if(!stalled) return;

    int slotNo = s ? (int)(s - _slots) : -1;
    // 关掉负责该槽的连接（连接/直连各自的正确关法），置回空闲，让 schedule 重派
    for(int i = 0; i < LANE_MAX; ++i)
    {
      LaneConn &l = _lanes[i];
      if(slotNo >= 0 && l.slot == slotNo)
      {
        if(l.tun) { closeLaneConn(l.tun); l.tun = nullptr; }
        l.slot = -1; l.hdrDone = false; l.hdrState = 0; l.hdrLen = 0; l.closeAfter = false;
      }
    }
    if(s) { s->state = 0; s->buf[0] = 0; s->lastProg = 0; }
    _stallNoSlotAt = 0;
    schedule();
    sysLog("lane", "R609 stalled chunk=%u (slot=%d) -> reset lane + reschedule (self-heal)",
           (unsigned)rchunk, slotNo);
  }

  void tick(uint32_t dt)
  {
    checkStall();                 // R609: 每秒先做按序死锁自愈检测，再做升降档
    uint32_t need = LANE_DEFAULT_TARGET;
    if(_bitrateFn)
    {
      uint32_t br = _bitrateFn();
      if(br > 0) need = br / 8;               // bit/s → byte/s
    }
    // R368b-C: 起播头阶段 Audio 还没读 body，pump 采样恒为 0。此时判
    // 「不够」会每秒盲升一路直到 5（日志里全是 got 0KB/s）。在真正吐出
    // 首字节 body 之前不做测速判据，保持 2 路起步；测速从此刻起才有效。
    if(!_bodyStarted)
    {
      _gotBytes = 0;   // 清掉起播期可能攒下的无效采样
      return;
    }
    // R372b（b399）：首字节后 3 秒宽限期。连接重建后缓冲从 0 填起，这段
    // 低 fill 是恢复过程而非真实供给能力，不计入测速判据，避免误升档/误判。
    if(_measureAt && (uint32_t)(millis() - _measureAt) < 3000)
    {
      _gotBytes = 0;   // 宽限期内采样作废
      return;
    }
    uint32_t got = _gotBytes;
    _gotBytes = 0;
    // R370: 主判据改用 Audio 输入缓冲水位。pump 采样(got)依赖 Audio 拉动，
    // 缓冲满时恒为 0（实测升档期全是 got=0），无法反映网络能力、降档永不触发。
    // 缓冲水位与变频逻辑同源（NetRadio.cpp:2737）：>25% 供给充足、<12.5% 吃紧，
    // 中间带保持上一状态形成滞回，避免抖动。fillFn 为空时回退旧 got 判据。
    bool enough;
    if(_fillFn)
    {
      const uint32_t pct = _downFillPct = _fillFn();   // 0~100；R455 存一份供降档门专用
      // R455（用户要求）三段式：余量<40% 无条件升档、40~50% 保持、>=50% 才降档。
      // 升档阈值从 13% 放宽到 40%，并去掉滞回——网络一波动掉出 40% 就立刻升档补速。
      // pct 在 40~50% 时 enough=true 会进入降档分支，但下面的降档门要求 >=50%，
      // 于是既不升（enough 真）也不降（门未开），正好是用户要的「保持」区间。
      enough = (pct >= 40);
      if(enough != _lastEnough)
        sysLog("lane", "fill %u%% -> %s (need %uKB/s got %uKB/s)",
               (unsigned)pct, enough ? "HOLD/DOWN" : "UP",
               (unsigned)(need / 1024), (unsigned)(got / 1024));
      _lastEnough = enough;
    }
    else
    {
      enough = (uint64_t)got * 10 >= (uint64_t)need * 11;  // 旧判据，留 10% 余量
    }

    if(!enough)
    {
      // 不够：立刻取消降档、清零计时，每秒 +1 路（不超过实际上限）
      // R455: 按用户要求移除「降到某档后 SHORT 就记住不再降回该档」的学习机制
      // （原 R378）。现在降档下限固定为保底 2 路：任何档位只要余量 >=50% 稳 60s
      // 都能降，一路可降到 2 路；余量掉了就在这里无条件升回，不再记黑名单。
      _downMode = false;
      _enoughHold = 0;
      _downTimer = 0;
      if(_lanesWanted < _laneLimit)
      {
        ++_lanesWanted;
        sysLog("lane", "UP -> %d/%d (got %uKB/s need %uKB/s)",
               _lanesWanted, _laneLimit, (unsigned)(got / 1024), (unsigned)(need / 1024));
      }
    }
    else
    {
      // R455/R456 三段式智能降档（用户拍板）：判据用可靠缓冲水位 _fillFn，不是
      // 乱跳的单帧 got。①余量<40% 无条件升档（每秒+1）；②40~50% 保持当前路数
      // 不动；③余量>=50% 连续稳 60s（R454 从 30s 改来）后降 1 路，不再要求满档
      // （4路/3路余量高照样降），一路降到保底 2 路为止；每 60s 降 1 路。
      // R455 已删除旧的「降档黑名单」(_minSafeLanes/_lastDownLane)机制——降到某档
      // 后 SHORT 会无条件升回，但不再记住该档不安全，任何档位余量高都可再降。
      // R456 修正撤销阈值 40→50（原 40 在 else 分支内永不可达，见下方）。
      // 降档时关闭闲置连接，stop() free 掉每路两套 mbedTLS 上下文回收内部堆；
      // 正在传数据的 lane 不动，等它完成下一拍再关。
      if(_fillFn)
      {
        // R456: 撤销阈值 40→50。原值 40 位于 else(pct>=40) 分支内，永不可达=
        // 死代码——降档一旦启动就停不下来。改成 50 后：40~50% 保持区会撤销
        // 计时、保持路数；<40% 早已在 !enough 分支升档并清零，完美衔接。
        if(_downFillPct < 50 && (_enoughHold || _downMode))
        {
          // 余量掉回 50% 以下（含 40~50% 保持区）：撤销降档计时，保持当前路数不动
          _downMode = false;
          _enoughHold = 0;
          _downTimer = 0;
          sysLog("lane", "fill %u%% <50%% -> 撤销降档(保持%d路)",
                 (unsigned)_downFillPct, _lanesWanted);
        }
        // R596: 降档下限用 _laneMin（连接2 / 国内直连1）
        else if(_downFillPct >= 50 && _lanesWanted > _laneMin && !_downMode)
        {
          // R455（用户要求）：降档不再要求满档——4 档、3 档只要余量 >=50% 且稳 60s
          // 同样降 1 路，一路可降到保底 2 路（>2 判断）为止。降到某档后若余量
          // 掉回 <40% 会走升档分支无条件升回，不再记黑名单。
          if(!_enoughHold) _enoughHold = millis();
          else if((uint32_t)(millis() - _enoughHold) >= 60000)
          {
            _downMode = true;
            _downTimer = millis();
            sysLog("lane", "%d路 余量>=50%%稳定60s -> 降档开始", _lanesWanted);
          }
        }
      }
      else if(_lanesWanted > _laneMin && !_downMode)
      {
        // 无 fillFn 的历史路径：回退原判据（enough 已为真），保底 _laneMin（连接2/国内1）
        if(!_enoughHold) _enoughHold = millis();
        else if((uint32_t)(millis() - _enoughHold) >= 60000)
        {
          _downMode = true;
          _downTimer = millis();
          sysLog("lane", "%d路 稳定60s -> 降档开始", _lanesWanted);
        }
      }
      if(_downMode && (uint32_t)(millis() - _downTimer) >= 60000)
      {
        _downTimer = millis();
        // R455: 降档下限固定保底 2 路，绝不再降到 1（学习黑名单机制已移除）。
        // 同时保证 _laneLimit<2（槽数不够）时仍能正常停止降档。
        if(_lanesWanted > _laneMin)
        {
          const int before = ESP.getFreeHeap() / 1024;
          --_lanesWanted;
          // 关闭「编号≥wanted 且闲置」的连接，回收其内部堆
          int closed = 0;
          for(int i = LANE_MAX - 1; i >= _lanesWanted; --i)
          {
            LaneConn &l = _lanes[i];
            if(l.tun && l.slot < 0)
            {
              closeLaneConn(l.tun);
              l.tun = nullptr;
              ++closed;
            }
          }
          const int after = ESP.getFreeHeap() / 1024;
          sysLog("lane", "DOWN -> %d/%d (need %uKB/s) 回收%d路 堆%d->%dKB",
                 _lanesWanted, _laneLimit, (unsigned)(need / 1024),
                 closed, before, after);
        }
        else
        {
          _downMode = false;   // 已到安全下限，停止降档
        }
      }
    }
  }

  // ---- 成员 ----
  char     _host[160] = {0};
  uint16_t _port = 443;
  bool     _ssl = true;
  uint32_t (*_bitrateFn)() = nullptr;
  uint32_t (*_fillFn)() = nullptr;   // R370: Audio 输入缓冲水位百分比 0~100
  bool     _lastEnough = false;      // R370: 上次供给判据，中间带滞回用
  uint32_t _downFillPct = 0;         // R453: 本轮缓冲水位，供降档门（>=50%/<=40% 滞回）专用
  bool     _directMode = true;       // 直连并发模式
  int      _laneMin = 1;             // 降档保底路数
  uint32_t _timeout = 20000;

  LaneSlot _slots[LANE_SLOTS];
  LaneConn _lanes[LANE_MAX];
  bool     _memOk = true;
  uint32_t _chunk = LANE_CHUNK;          // 实际块大小（内存不足时 64→32→16KB 降级）
  int      _slotCount = LANE_SLOTS;      // 实际分配到的重组槽数
  int      _laneLimit = LANE_MAX;        // 实际并发上限 = min(槽数-1, 5)

  char    *_reqBuf = nullptr;
  uint8_t *_pumpBuf = nullptr;   // R599: pump 抽干缓冲(PSRAM 16KB)，替换原栈上 tmp[2048]
  size_t   _reqLen = 0;
  bool     _respHdrDone = false;   // R656: 响应头快照已收齐
  bool     _reqReady = false;
  char     _path[512] = {0};
  uint32_t _rangeStart = 0;
  uint32_t _total = 0;

  bool     _connectedOnce = false;
  bool     _stopped = false;
  bool     _passthrough = false;
  // R603: 国内直连待探测标志——write() 收到完整请求头后再探源站是否尊重 Range 分段。
  // 连接路径 _directMode=false，此标志恒 false，探测逻辑绝不触发。
  bool     _directProbePending = false;
  // R604: 源站是否支持 Range 分片（供 UI 在并发数处画红叉）。默认 true=乐观；
  // 直连探测不支持→false；连接在 closeAfter(源站回整段)触发时→false。
  bool     _rangeOk = true;
  // R648：探测响应的 HTTP 状态码（probeRangeCapable 解析首行写入）。
  // >=400 表示服务器明确拒绝（坚果云 WebDAV 对 Range 探测回 403），
  // 播放不该硬读错误页。
  int      _probeStatus = 200;
  // R648：服务器拒绝标志——置位后 write() 吞请求头、available()=-1、
  // connected()=0，让 Audio 的 connecttohost 快速失败，NetRadio 报「连接失败/服务器拒绝」。
  bool     _probeRejected = false;

  char     _realHdr[2048] = {0};
  uint32_t _realHdrLen = 0;
  char     _outHeader[1024] = {0};   // 重定向头(Location 可带签名 token)需足够空间
  uint32_t _outHeaderLen = 0;
  uint32_t _outHeaderPos = 0;
  bool     _headerReady = false;
  // R368b：合成头只做一次。lane0 每消费完一块都会复用连接重发 Range，
  // 新响应头到达时不能再重建对外头（否则 strtok 破坏 _realHdr、total 解析
  // 失败落到 0x7FFFFFFF，且每 5 秒刷一次 header ready）。
  bool     _syntheticHeaderDone = false;

  uint64_t _readPos = 0;          // 已吐给 Audio 的绝对偏移
  int      _lanesWanted = 2;      // 目标路数 1..5
  // R456: 降档下限固定 2 路，旧的黑名单学习成员(_minSafeLanes/_lastDownLane)已全部删除
  bool     _initialDispatched = false;
  int      _lastActive = -1;

  uint32_t _gotBytes = 0;         // 过去 1 秒下载字节
  // R368b-C: 起播头阶段 Audio 还没开始读 body，pump 的字节采样恒为 0。
  // 若此时用 got=0 判「带宽不够」会每秒 +1 路盲升到 5。只有真正吐出过
  // body 数据后，测速采样才有意义，测速判据才生效。
  bool     _bodyStarted = false;
  uint32_t _measureAt = 0;         // R372b: 首字节 body 时刻，3 秒测速宽限期起点
  uint32_t _lastTick = 0;
  uint32_t _stallNoSlotAt = 0;   // R609: 当前读取块无槽的起始时刻（补派宽限）
  bool     _downMode = false;
  uint32_t _enoughHold = 0;
  uint32_t _downTimer = 0;

  // R647 审查修复（H2）：直播流单路直通模式（见 enterLivePassthrough）。
  bool     _liveMode = false;
  uint32_t _liveHdrPos = 0;    // _realHdr 回放游标（已消费的真实响应头）
  uint32_t _liveBodyPos = 0;   // 槽0 已缓冲 body 的回放游标
};

// R379: 当前音频流唯一的 LaneStream 指针，供 UI 读"当前几路在跑"。
// R617: netRadioTask 的 stopSong() 与 Audio 任务的 httpRange() 会并发释放同一个
// LaneStream（都经 releaseStreamClient→closeAudioStream）。用临界区保护"比对+置空"
// 的原子性，杜绝两个任务同时通过检查各 delete 一次造成 double-free（崩在
// multi_heap_internal_lock、PC=0）。UI 读也进同一临界区取快照，避免读到正在删的对象。
// 取流热路径 read()/available() 不碰这个指针，临界区不影响吞吐。
static LaneStream *volatile s_audioLaneStream = nullptr;
// R647 审查修复（M6）：对象级互斥——trimAudioLanesForMemory（取流任务）与
// closeAudioStream（Audio httpRange 路径，audioTask）可能并发操作同一个
// LaneStream；原来 trim 在锁外裸读全局指针就调 trimForMemory()（内部关连接
// 释放 TLS 上下文），与并发的 delete 形成 delete-while-read（R617 同型，
// 唯独漏掉的第 5 个访问点）。关闭侧必须成功（portMAX_DELAY），trim 侧尽力
// 而为（200ms 等不到就跳过本次）。
static SemaphoreHandle_t s_audioLaneSem = nullptr;
static portMUX_TYPE s_audioLaneMux = portMUX_INITIALIZER_UNLOCKED;

} // namespace
NetworkClient *NetStream::openDirectAudioStream(const char *host, uint16_t port, bool ssl,
                                                  uint32_t (*bitrateFn)(),
                                                  uint32_t (*fillFn)())
{
  if(!host || !*host) return nullptr;
  NetworkClient *first = directLaneConnect(host, port, ssl);
  if(!first)
  {
    sysLog("lane", "R596 lane0 direct connect %s:%u failed (fallback Audio direct)", host, port);
    return nullptr;
  }
  LaneStream *ls = new (std::nothrow) LaneStream(host, port, ssl, bitrateFn, fillFn, first, true);   // R647(L17)：nothrow
  if(!ls)
  {
    sysLog("lane", "R596 LaneStream alloc OOM -> direct fallback");
    if(first) { first->stop(); delete first; }
    return nullptr;
  }
  portENTER_CRITICAL(&s_audioLaneMux);  // R617: 与 close/UI 读同一把锁
  s_audioLaneStream = ls;
  portEXIT_CRITICAL(&s_audioLaneMux);
  sysLog("lane", "R596 domestic direct lanes %s:%u ssl=%d (start 1 lane)", host, port, ssl ? 1 : 0);
  return ls;
}

void NetStream::closeAudioStream(NetworkClient *client)
{
  if(!client) return;
  LaneStream *s = static_cast<LaneStream *>(client);
  // R617: 幂等关闭。netRadioTask(stopSong) 与 Audio 任务(httpRange) 可能并发拿
  // 同一个 LaneStream 指针走到这里（releaseStreamClient 无锁双删是 gdg.m4a 崩溃
  // 根因）。临界区内完成"比对当前登记指针 + 置空"，只有一个调用者拿到真正的
  // 对象；第二个调用者看到 s_audioLaneStream 已不是它、直接返回，杜绝 double-free。
  // delete 放到临界区外，避免持锁做耗时 free（与 R368b 连接 close 同一写法）。
  bool mine = false;
  if(!s_audioLaneSem) s_audioLaneSem = xSemaphoreCreateMutex();
  if(s_audioLaneSem) xSemaphoreTake(s_audioLaneSem, portMAX_DELAY);   // R647(M6)：与 trim 串行
  portENTER_CRITICAL(&s_audioLaneMux);
  if(s_audioLaneStream == s) { s_audioLaneStream = nullptr; mine = true; }
  portEXIT_CRITICAL(&s_audioLaneMux);
  if(mine) delete s;
  if(s_audioLaneSem) xSemaphoreGive(s_audioLaneSem);
}

// R379: UI 查询当前音频并发路数；无 LaneStream（直连/未播放）返回 0。
// R617: 三个 UI 查询与 closeAudioStream 共用 s_audioLaneMux：在临界区内读指针
// 并当场调用纯读方法，保证读到的指针在调用期间不会被另一任务 delete（取快照后
// 出临界区再调方法仍有 UAF 窗口）。activeLanes/isDirect/rangeCapable 都是纯字段
// 读取、无阻塞，可安全放在临界区内。
int NetStream::audioLanes()
{
  int n = 0;
  portENTER_CRITICAL(&s_audioLaneMux);
  LaneStream *s = s_audioLaneStream;
  if(s) n = s->activeLanes();
  portEXIT_CRITICAL(&s_audioLaneMux);
  return n;
}

// R656: 最近一次音频透传流捕获的源站响应头快照（无则空串；LaneStream
// 析构后仍可安全读——快照存文件级静态区，不在实例里）。
const char *NetStream::audioLaneRespHdr()
{
  return s_lastRespHdr;
}

// R596: UI 查询当前 LaneStream 是否国内直连并发（国内蓝 / 连接绿）。无流返回 false。
bool NetStream::audioLanesDirect()
{
  bool direct = false;
  portENTER_CRITICAL(&s_audioLaneMux);
  LaneStream *s = s_audioLaneStream;
  if(s) direct = s->isDirect();
  portEXIT_CRITICAL(&s_audioLaneMux);
  return direct;
}

// R604: UI 查询当前源是否支持 Range 分片。false 时并发数画红叉提示该源回整段。
// 无流返回 true（乐观，不误报）；封装修复连接/直连两条路径都能置位。
bool NetStream::audioLaneRangeOk()
{
  bool ok = true;
  portENTER_CRITICAL(&s_audioLaneMux);
  LaneStream *s = s_audioLaneStream;
  if(s) ok = s->rangeCapable();
  portEXIT_CRITICAL(&s_audioLaneMux);
  return ok;
}

// R460: 起播门槛堆不足时，把当前音频并发连接紧急降到 1 路释放内部堆，
// 替代「2 秒后重启自愈」。返回释放的连接条数（0=没有并发流/已是单路）。
int NetStream::trimAudioLanesForMemory()
{
  // R647 审查修复（M6）：与 closeAudioStream 串行（对象级互斥），杜绝 trim 与
  // 并发 delete 的 use-after-free；等锁 200ms 超时说明正在关闭，跳过本次。
  if(!s_audioLaneSem) s_audioLaneSem = xSemaphoreCreateMutex();
  if(!s_audioLaneSem) return 0;
  if(xSemaphoreTake(s_audioLaneSem, pdMS_TO_TICKS(200)) != pdTRUE) return 0;
  portENTER_CRITICAL(&s_audioLaneMux);
  LaneStream *s = s_audioLaneStream;
  portEXIT_CRITICAL(&s_audioLaneMux);
  const int n = s ? s->trimForMemory() : 0;
  xSemaphoreGive(s_audioLaneSem);
  return n;
}

// ---------------- 协议核心 ----------------

static bool isRedirectCode(int code)
{
  return code == 301 || code == 302 || code == 303 || code == 307 || code == 308;
}

static String absoluteRedirect(const String &base, const String &loc)
{
  if(loc.startsWith("http://") || loc.startsWith("https://")) return loc;
  const bool tls = base.startsWith("https://");
  if(loc.startsWith("//")) return String(tls ? "https:" : "http:") + loc;

  String rest = base;
  const int schemeEnd = rest.indexOf("://");
  if(schemeEnd >= 0) rest = rest.substring(schemeEnd + 3);
  const int slash = rest.indexOf('/');
  const String origin = slash >= 0 ? rest.substring(0, slash) : rest;
  if(loc.startsWith("/"))
    return String(tls ? "https://" : "http://") + origin + loc;

  // 相对路径（少见）：以当前 URL 的最后一级目录为基准
  const int lastSlash = base.lastIndexOf('/');
  const int originEnd = schemeEnd >= 0 ? schemeEnd + 3 : 0;
  if(lastSlash > originEnd) return base.substring(0, lastSlash + 1) + loc;
  return String(tls ? "https://" : "http://") + origin + "/" + loc;
}

// R255 统一三段式出口：先直连（国内/直连可用就走这里）→ 直连不通走连接 →
// 连接也不通再直连一次 → 仍然失败才判定失败。任何一段成功都立刻返回。


// ---------------- 初始化 ----------------

void NetStream::init()
{
  // 编译期戳用于判断固件是否更新；更新后丢弃过期的测速缓存。
  File f = LittleFS.open(kFwStampPath, "r");
  String old;
  if(f) { old = f.readString(); f.close(); }
  old.trim();
  if(old != kFwStamp)
  {
    LittleFS.remove(kSpeedPath);
    File w = LittleFS.open(kFwStampPath, "w");
    if(w) { w.print(kFwStamp); w.close(); }
    sysLog("net", "firmware changed, speed cache cleared");
  }
  sysLog("net", "net stream build %s %s", __DATE__, __TIME__);
}

// ---------------- 直连 HTTP GET ----------------

// 手动跟随重定向，支持中止回调；返回最后一次 GET 状态码（200 = 成功）。
int NetStream::httpGet(HTTPClient &http, const char *url,
                       bool reuse, bool (*cancelFn)())
{
  auto cancelled = [&]() -> bool { return cancelFn && cancelFn(); };
  String current(url);
  int code = -1;

  for(int hop = 0; hop < 4; hop++)
  {
    if(cancelled())
    {
      http.end();
      return -3;
    }
    http.setReuse(reuse);
    if(!http.begin(current.c_str())) return -1;
    http.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
    {
      NetConnectGuard connectGuard;   // DNS/TCP 建连串行化
      code = http.GET();
    }
    if(cancelled())
    {
      http.end();
      return -3;
    }
    if(code == HTTP_CODE_OK) return code;
    if(isRedirectCode(code))
    {
      String loc = http.header("Location");
      if(loc.length())
      {
        String next = absoluteRedirect(current, loc);
        sysLog("net", "redirect (%d) %s -> %s", code, current.c_str(), next.c_str());
        http.end();
        current = next;
        continue;
      }
    }
    sysLog("net", "direct failed (%d) %s", code, current.c_str());
    http.end();
    return code;
  }
  return -1;
}

// ---------------- 轻量测速 ----------------

int NetStream::speedProbe(const char *url)
{
  if(!url || !*url) return -2;
  HTTPClient http;
  uint32_t t0 = millis();
  int code = -1;
  bool begun = false;
  NetworkClientSecure *sec = nullptr;

  if(strncmp(url, "https://", 8) == 0)
  {
    sec = new NetworkClientSecure();
    sec->setInsecure();
    sec->setTimeout(3000);
    begun = http.begin(*sec, url);
  }
  else
  {
    begun = http.begin(url);
  }
  http.setConnectTimeout(3000);
  http.setTimeout(3000);
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  if(begun) code = http.GET();
  if(begun) http.end();
  if(sec) { delete sec; sec = nullptr; }

  const uint32_t dt = millis() - t0;
  const bool ok = (code == 204 || code == 200);
  sysLog("net", "speed probe %s -> code=%d (%ums) %s",
         url, code, (unsigned)dt, ok ? "UP" : "DOWN");
  return ok ? (int)dt : -2;
}
