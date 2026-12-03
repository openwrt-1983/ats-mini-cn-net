//
// NetShare - Samba (SMB2) and WebDAV file browsing/playback for the
// 网络播放 desktop.
//
// Config:      LittleFS /netplay.cfg, edited on the /netradio web page.
// Samba:       TinySMB (header-only SMB2 client, NTLMv2), exposed to the
//              audio library as an fs::FS so every codec it supports plays.
// WebDAV:      directory listings via PROPFIND, playback via
//              audio.connecttohost() with basic auth (plain HTTP(S)).
//
// Two separate SMB connections are used: one for browsing (main task) and
// one held open by the player task while a file streams.
//
#include "NetShare.h"
#include "NetRadio.h"
#include "NetConn.h"
#include "SysLog.h"

#include <WiFi.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <FS.h>
#include <LittleFS.h>
#include <atomic>
#include <vector>
#include <string>
#include <algorithm>

#include "SMB.h"

#define NETSHARE_CFG_PATH "/netplay.cfg"
// 单个目录最多保留的条目数：列表整体放在 PSRAM，条目多的音乐目录也能完整
// 显示；超过就截断（写日志），避免异常服务器把列表撑爆。
#define NETSHARE_MAX_ENTRIES 2000

static struct
{
  bool smbOn;
  char smbHost[64];
  char smbShare[64];
  char smbUser[64];
  char smbPass[64];
  bool davOn;
  char davUrl[160];
  char davUser[64];
  char davPass[64];
} cfg = {};

// WebDAV needs an absolute URL, but "192.168.1.100:5244/dav" is what people
// type: add http:// when no scheme was given (also repairs such a stored
// config). https:// is left untouched.
static String davNormalizeUrl(const String &in)
{
  String url = in;
  url.trim();
  if(!url.length()) return(url);
  String head = url.substring(0, 8);
  head.toLowerCase();
  if(head.startsWith("http://") || head.startsWith("https://")) return(url);
  return(String("http://") + url);
}

// Play-order mode for share playback, persisted in the same file ("mode|N").
static int loopMode = NETSHARE_LOOP_ALL;

// Queue of playable files from the directory where the current track was
// started. Browsing other folders does not disturb it.
static std::vector<std::string> playQueue;
// 与 playQueue 一一对应的服务器原始编码路径（WebDAV），SMB 为空串。
static std::vector<std::string> playQueueEnc;
static std::string playQueuePath = "/";
static int playQueuePos = -1;
// Quick failure already retried on this position (see autoAdvance).
static int retriedPos = -1;
static char playQueueDir[80] = "";

//
// Config
//
bool netShareInit()
{
  if(!LittleFS.exists(NETSHARE_CFG_PATH)) return(false);
  File f = LittleFS.open(NETSHARE_CFG_PATH, "r");
  if(!f) return(false);

  while(f.available())
  {
    String line = f.readStringUntil('\n');
    line.trim();

    // Fields are separated by '|', a separator that is illegal in URLs and
    // rejected on save, so values cannot run into each other.
    std::vector<String> v;
    int start = 0;
    for(;;)
    {
      int p = line.indexOf('|', start);
      if(p < 0)
      {
        v.push_back(line.substring(start));
        break;
      }
      v.push_back(line.substring(start, p));
      start = p + 1;
    }

    if(v[0] == "smb" && v.size() >= 5)
    {
      cfg.smbOn = v[1].length() > 0;
      strlcpy(cfg.smbHost, v[1].c_str(), sizeof(cfg.smbHost));
      strlcpy(cfg.smbShare, v[2].c_str(), sizeof(cfg.smbShare));
      strlcpy(cfg.smbUser, v[3].c_str(), sizeof(cfg.smbUser));
      strlcpy(cfg.smbPass, v[4].c_str(), sizeof(cfg.smbPass));
    }
    else if(v[0] == "dav" && v.size() >= 4)
    {
      String dav = davNormalizeUrl(v[1]);
      cfg.davOn = dav.length() > 0;
      strlcpy(cfg.davUrl, dav.c_str(), sizeof(cfg.davUrl));
      strlcpy(cfg.davUser, v[2].c_str(), sizeof(cfg.davUser));
      strlcpy(cfg.davPass, v[3].c_str(), sizeof(cfg.davPass));
    }
    else if(v[0] == "mode" && v.size() >= 2)
    {
      int m = v[1].toInt();
      if(m >= NETSHARE_LOOP_ALL && m <= NETSHARE_LOOP_ORDER) loopMode = m;
    }
  }
  f.close();

  Serial.printf("[netshare] config: smb=%s (%s/%s) dav=%s (%s)\n",
                cfg.smbOn ? "on" : "off", cfg.smbHost, cfg.smbShare,
                cfg.davOn ? "on" : "off", cfg.davUrl);
  return(true);
}

const char *netShareSmbHost()  { return(cfg.smbHost); }
const char *netShareSmbShare() { return(cfg.smbShare); }
const char *netShareSmbUser()  { return(cfg.smbUser); }
const char *netShareSmbPass()  { return(cfg.smbPass); }
const char *netShareDavUrl()   { return(cfg.davUrl); }
const char *netShareDavUser()  { return(cfg.davUser); }
const char *netShareDavPass()  { return(cfg.davPass); }
bool netShareSmbConfigured()   { return(cfg.smbOn && cfg.smbHost[0] && cfg.smbShare[0]); }
bool netShareDavConfigured()   { return(cfg.davOn && cfg.davUrl[0]); }

static bool netShareWriteCfg();

bool netShareConfigSave(const char *smbHost, const char *smbShare,
                        const char *smbUser, const char *smbPass,
                        const char *davUrl, const char *davUser,
                        const char *davPass)
{
  const char *fields[] = { smbHost, smbShare, smbUser, smbPass,
                           davUrl, davUser, davPass };
  for(const char *f : fields)
    if(f && (strchr(f, '|') || strchr(f, '\n') || strchr(f, '\r')))
      return(false);

  cfg.smbOn = smbHost && smbHost[0] && smbShare && smbShare[0];
  strlcpy(cfg.smbHost, smbHost ? smbHost : "", sizeof(cfg.smbHost));
  strlcpy(cfg.smbShare, smbShare ? smbShare : "", sizeof(cfg.smbShare));
  strlcpy(cfg.smbUser, smbUser ? smbUser : "", sizeof(cfg.smbUser));
  strlcpy(cfg.smbPass, smbPass ? smbPass : "", sizeof(cfg.smbPass));

  // Accept "host:port/path" as well as a full URL: the scheme is added here
  // once, so the stored value, the exported config and the player all agree.
  String dav = davUrl ? davNormalizeUrl(String(davUrl)) : String("");
  cfg.davOn = dav.length() > 0;
  strlcpy(cfg.davUrl, dav.c_str(), sizeof(cfg.davUrl));
  strlcpy(cfg.davUser, davUser ? davUser : "", sizeof(cfg.davUser));
  strlcpy(cfg.davPass, davPass ? davPass : "", sizeof(cfg.davPass));

  return(netShareWriteCfg());
}

static bool netShareWriteCfg();

// The play order is stored 5 s after the last change, in its own file: the
// receiver's settings (NVS) and the 网络播放 settings ("/netradio.cfg") each
// keep their own independent timer.
#define NETSHARE_CFG_SAVE_DELAY 5000
static bool cfgDirty = false;
static uint32_t cfgDue = 0;

static void requestCfgSave()
{
  cfgDirty = true;
  cfgDue = millis() + NETSHARE_CFG_SAVE_DELAY;
}

void netShareConfigFlush()
{
  if(!cfgDirty) return;
  cfgDirty = false;
  netShareWriteCfg();
}

void netShareConfigTick()
{
  if(cfgDirty && (int32_t)(millis() - cfgDue) >= 0)
    netShareConfigFlush();
}

static bool netShareWriteCfg()
{
  File f = LittleFS.open(NETSHARE_CFG_PATH, "w");
  if(!f) return(false);
  f.printf("smb|%s|%s|%s|%s\n", cfg.smbHost, cfg.smbShare, cfg.smbUser,
           cfg.smbPass);
  f.printf("dav|%s|%s|%s\n", cfg.davUrl, cfg.davUser, cfg.davPass);
  f.printf("mode|%d\n", loopMode);
  f.close();
  cfgDirty = false;
  Serial.println("[netshare] config saved");
  return(true);
}

//
// File browser
//
struct NetShareEntry
{
  // 名字和编码路径都是 PSRAM 里的深拷贝（见 psStrDup）：大目录用 std::string
  // 会把几十 KB 放进内部堆，浏览一次就把播放的余量吃光。
  char *name;
  bool isDir;
  uint32_t size;
  // WebDAV：PROPFIND 返回的原始（已百分号编码）子路径。播放时必须原样用它，
  // 不能再从解码后的文件名重新编码——有的服务器把空格编码成 '+'，重新编码会
  // 变成 %20，服务器按 '+' 匹配，直接 404，表现就是「无法解码」。SMB 留空。
  char *enc;
};

static int activeBackend = 0;                 // 0 = browser closed
static int requestedBackend = 0;              // backend chosen by the caller
static std::string curPath = "/";
static char davErr[48] = "";                  // last WebDAV failure, "" = ok
// 目录列表整体在 PSRAM：entries 是 ps_malloc 的数组，前 entryCnt 条有效。
static NetShareEntry *entries = nullptr;
static int entryCnt = 0;
static std::atomic<uint32_t> shareSerial{0};

// PSRAM 深拷贝，空指针按空串处理。分配失败返回 nullptr（不做内部堆兜底：
// 这里本来就是为了不占内部堆）。
static char *psStrDup(const char *s)
{
  if(!s) s = "";
  const size_t n = strlen(s) + 1;
  char *p = (char *)ps_malloc(n);
  if(!p) return(nullptr);
  return((char *)memcpy(p, s, n));
}

// 释放整张列表：每条 name/enc 各自分配，先逐条释放再释放数组。
static void entriesFree()
{
  netShareLock();
  if(entries)
  {
    for(int i = 0; i < entryCnt; i++)
    {
      free(entries[i].name);
      free(entries[i].enc);
    }
    free(entries);
  }
  entries = nullptr;
  entryCnt = 0;
  netShareUnlock();
}

// 列目录用的临时表（PSRAM）：容量固定为 NETSHARE_MAX_ENTRIES，列完整体接管。
static NetShareEntry *listAlloc()
{
  return((NetShareEntry *)ps_malloc(sizeof(NetShareEntry) * NETSHARE_MAX_ENTRIES));
}

static bool listAdd(NetShareEntry *v, int &n, const char *name, bool isDir,
                    uint32_t size, const char *enc)
{
  if(!v || n >= NETSHARE_MAX_ENTRIES) return(false);
  char *nm = psStrDup(name);
  char *en = psStrDup(enc);
  if(!nm || !en)
  {
    free(nm);
    free(en);
    return(false);
  }
  v[n].name = nm;
  v[n].isDir = isDir;
  v[n].size = size;
  v[n].enc = en;
  n++;
  return(true);
}

// 丢弃一张还没接管的临时表（含每条名字）。
static void listFree(NetShareEntry *v, int n)
{
  if(!v) return;
  for(int i = 0; i < n; i++)
  {
    free(v[i].name);
    free(v[i].enc);
  }
  free(v);
}

// 列表换代锁（R93）。后台列目录任务在 entriesAdopt 里释放旧表并换新表，
// 界面若正好在逐行画旧表，就会用到已经释放的名字指针——这是「进 WebDAV
// 目录偶尔 panic、重启后又正常」的典型特征。画表和换代都过这把锁。
static SemaphoreHandle_t entriesMutex = nullptr;

static void entriesLockInit()
{
  if(!entriesMutex)
  {
    SemaphoreHandle_t m = xSemaphoreCreateRecursiveMutex();
    if(m) entriesMutex = m;        // 两个任务同时建也只留一把
  }
}

void netShareLock()
{
  entriesLockInit();
  if(entriesMutex) xSemaphoreTakeRecursive(entriesMutex, portMAX_DELAY);
}

void netShareUnlock()
{
  if(entriesMutex) xSemaphoreGiveRecursive(entriesMutex);
}

// 用新列表替换旧的：旧条目先释放，所有权转移给 entries。
static void entriesAdopt(NetShareEntry *v, int n)
{
  netShareLock();
  entriesFree();
  entries = v;
  entryCnt = n;
  netShareUnlock();
}

//
// 目录缓存 (R90)：每次成功列目录都把结果写一份到 LittleFS，再次点进同一个
// 目录时直接读文件上屏，不必等网络。缓存 6 小时内有效：超过 6 小时（或重启
// 过）再点进去，就按正常流程重新读一次网络并覆盖缓存，等于每 6 小时自动
// 刷新一遍，不会长期显示已删除的文件。
//
#define NS_CACHE_DIR "/nsc"
#define NS_CACHE_VER 0x4E534331u
#define NS_CACHE_TTL 21600000UL          // 6 小时
#define NS_CACHE_MAX 48                  // 缓存文件上限，超了整目录清空

struct NsCacheHead
{
  uint32_t ver;
  uint32_t boot;
  uint32_t stamp;                        // millis()
  uint32_t backend;
  uint16_t n;
  uint16_t pathLen;
};

#define NS_BOOT_MAGIC 0x4E53424Fu
RTC_NOINIT_ATTR static uint32_t nsCacheBootVal;
RTC_NOINIT_ATTR static uint32_t nsCacheBootMagic;

static uint32_t nsCacheBoot()
{
  static uint32_t boot = 0;
  if(!boot)
  {
    boot = (nsCacheBootMagic == NS_BOOT_MAGIC) ? nsCacheBootVal + 1 : 1;
    nsCacheBootVal = boot;
    nsCacheBootMagic = NS_BOOT_MAGIC;
  }
  return(boot);
}

// R155：目录缓存原来只用 (后端, 路径) 做键，同一协议下的多个账号都用 "/"，
// 于是进第二个 WebDAV 账号时直接命中第一个账号的缓存，界面显示上一份目录。
// 把当前连接的身份（Samba 主机/共享/用户、WebDAV 地址/用户）也混进哈希。
static uint32_t nsCacheConnHash()
{
  const char *parts[] = { cfg.smbHost, cfg.smbShare, cfg.smbUser,
                          cfg.davUrl, cfg.davUser };
  uint32_t h = 2166136261u;
  for(const char *s : parts)
  {
    for(const char *p = s; p && *p; p++)
    {
      h ^= (uint8_t)*p;
      h *= 16777619u;
    }
    h ^= 0x1Fu;          // 分隔符，避免 "ab"+"c" 与 "a"+"bc" 同键
    h *= 16777619u;
  }
  return(h);
}

static uint32_t nsCacheHash(int backend, const char *path)
{
  uint32_t h = 2166136261u;
  for(const char *p = path; p && *p; p++)
  {
    h ^= (uint8_t)*p;
    h *= 16777619u;
  }
  h ^= (uint32_t)backend;
  h *= 16777619u;
  h ^= nsCacheConnHash();
  h *= 16777619u;
  return(h);
}

static void nsCacheName(char *out, size_t n, int backend, const char *path)
{
  snprintf(out, n, NS_CACHE_DIR "/%08x.bin", (unsigned)nsCacheHash(backend, path));
}

static int nsCacheFileCount()
{
  File d = LittleFS.open(NS_CACHE_DIR);
  if(!d || !d.isDirectory()) return(0);
  int n = 0;
  for(File f = d.openNextFile(); f; f = d.openNextFile()) n++;
  return(n);
}

static void nsCacheClearAll()
{
  File d = LittleFS.open(NS_CACHE_DIR);
  if(!d || !d.isDirectory()) return;
  for(;;)
  {
    File f = d.openNextFile();
    if(!f) break;
    char p[48];
    snprintf(p, sizeof(p), "%s", f.path());
    f.close();
    LittleFS.remove(p);
  }
}

static void nsCacheSave(int backend, const char *path)
{
  if(!entries || entryCnt <= 0 || !path) return;
  netShareLock();
  if(!entries || entryCnt <= 0)
  {
    netShareUnlock();
    return;
  }
  if(!LittleFS.exists(NS_CACHE_DIR)) LittleFS.mkdir(NS_CACHE_DIR);
  if(nsCacheFileCount() >= NS_CACHE_MAX) nsCacheClearAll();
  char fn[40];
  nsCacheName(fn, sizeof(fn), backend, path);
  File f = LittleFS.open(fn, "w");
  if(!f)
  {
    netShareUnlock();
    return;
  }
  NsCacheHead h;
  h.ver = NS_CACHE_VER;
  h.boot = nsCacheBoot();
  h.stamp = (uint32_t)millis();
  h.backend = (uint32_t)backend;
  h.n = (uint16_t)entryCnt;
  h.pathLen = (uint16_t)strlen(path);
  f.write((const uint8_t *)&h, sizeof(h));
  f.write((const uint8_t *)path, h.pathLen);
  for(int i = 0; i < entryCnt; i++)
  {
    const uint16_t nl = (uint16_t)strlen(entries[i].name ? entries[i].name : "");
    const uint16_t el = (uint16_t)strlen(entries[i].enc ? entries[i].enc : "");
    const uint8_t dir = entries[i].isDir ? 1 : 0;
    const uint32_t size = entries[i].size;
    f.write(&dir, 1);
    f.write((const uint8_t *)&size, sizeof(size));
    f.write((const uint8_t *)&nl, sizeof(nl));
    if(nl) f.write((const uint8_t *)entries[i].name, nl);
    f.write((const uint8_t *)&el, sizeof(el));
    if(el) f.write((const uint8_t *)entries[i].enc, el);
  }
  f.close();
  netShareUnlock();
}


// 读缓存并接管为当前列表。成功返回 true。
static bool nsCacheLoad(int backend, const char *path)
{
  if(!path) return(false);
  char fn[40];
  nsCacheName(fn, sizeof(fn), backend, path);
  File f = LittleFS.open(fn, "r");
  if(!f) return(false);
  NsCacheHead h;
  if(f.read((uint8_t *)&h, sizeof(h)) != (int)sizeof(h) ||
     h.ver != NS_CACHE_VER || h.boot != nsCacheBoot() ||
     h.backend != (uint32_t)backend || h.n == 0 ||
     h.n > NETSHARE_MAX_ENTRIES || h.pathLen == 0 || h.pathLen > 190)
  {
    f.close();
    return(false);
  }
  if((uint32_t)(millis() - h.stamp) > NS_CACHE_TTL)
  {
    f.close();
    return(false);
  }
  char cp[192];
  if(f.read((uint8_t *)cp, h.pathLen) != (int)h.pathLen)
  {
    f.close();
    return(false);
  }
  cp[h.pathLen] = '\0';
  if(strcmp(cp, path) != 0)             // 哈希撞了
  {
    f.close();
    return(false);
  }
  NetShareEntry *found = listAlloc();
  if(!found)
  {
    f.close();
    return(false);
  }
  int n = 0;
  bool bad = false;
  for(int i = 0; i < h.n && !bad; i++)
  {
    uint8_t dir = 0;
    uint32_t size = 0;
    uint16_t nl = 0, el = 0;
    if(f.read(&dir, 1) != 1 ||
       f.read((uint8_t *)&size, sizeof(size)) != (int)sizeof(size) ||
       f.read((uint8_t *)&nl, sizeof(nl)) != (int)sizeof(nl) ||
       nl == 0 || nl > 300)
    {
      bad = true;
      break;
    }
    char name[304];
    if(f.read((uint8_t *)name, nl) != (int)nl)
    {
      bad = true;
      break;
    }
    name[nl] = '\0';
    if(f.read((uint8_t *)&el, sizeof(el)) != (int)sizeof(el) || el > 600)
    {
      bad = true;
      break;
    }
    char enc[604];
    if(el && f.read((uint8_t *)enc, el) != (int)el)
    {
      bad = true;
      break;
    }
    enc[el] = '\0';
    if(!listAdd(found, n, name, dir != 0, size, el ? enc : name))
    {
      bad = true;
      break;
    }
  }
  f.close();
  if(bad || n == 0)
  {
    listFree(found, n);
    return(false);
  }
  entriesAdopt(found, n);
  netShareLock();
  curPath = path;
  netShareUnlock();
  shareSerial++;
  sysLog("dbg", "缓存列表 %s 项%d", path, n);
  return(true);
}

// 异步目录读取:目录查询是阻塞网络操作,放在界面任务里会把画面和旋钮冻住。
// 界面只登记路径并立即返回;后台任务执行查询。读取期间 browseBusy 为真,
// 所有目录访问器返回安全值,界面显示「读取中…」。
static std::string browsePath;                // 后台任务要打开的目录
static char browseOldPath[192] = "/";         // 读取期间对外显示的原路径
static std::atomic<bool> browseBusy{false};   // 共享的 entries/curPath 正在改写
static std::atomic<int> browseState{0};       // 0空闲 1已登记 2执行中 3成功 4失败
static SemaphoreHandle_t browseSem = nullptr;
static TaskHandle_t browseTask = nullptr;

//
// 目录缓存的延迟写入（2026-11-26）。
//
// 以前列完目录就在后台任务里直接写 LittleFS：写 Flash 时缓存被关掉，主循环
// 那边又在整屏重绘，Wi-Fi/BLE 中断插进来执行放在 Flash 里的驱动代码，就崩在
// pp_coex_tx_request / lmacProcessShortRetryFail（两次 panic 现场都是
// 段A160=drawScreen + 段B208=缓存刚写完）。
//
// 现在只登记待写，由主循环的 nsCacheIdleTick() 在「没在播放、没在读目录、
// 列表没换过」时补写，避免三件事撞在一起。列表已经换掉就丢弃这次的缓存，
// 下次列目录会重新登记。
//
static volatile bool nsCachePend = false;
static char nsCachePendPath[192] = {0};
static int  nsCachePendBackend = 0;
static uint32_t nsCachePendSerial = 0;

static void nsCacheDefer(int backend, const char *path, uint32_t serial)
{
  if(!path || !path[0]) return;
  netShareLock();
  strlcpy(nsCachePendPath, path, sizeof(nsCachePendPath));
  nsCachePendBackend = backend;
  nsCachePendSerial = serial;
  nsCachePend = true;
  netShareUnlock();
}

// 主循环每轮调用，真正写缓存只发生在这里。
void nsCacheIdleTick()
{
  if(!nsCachePend) return;
  // 播放中一律不碰 Flash：解码/I2S 和 Wi-Fi 都在忙，写缓存的收益远小于风险。
  if(netRadioState() != NETRADIO_IDLE) return;
  // 目录还在读，等它结束。
  const int st = browseState.load();
  if(st == 1 || st == 2) return;
  if(shareSerial.load() != nsCachePendSerial)
  {
    nsCachePend = false;   // 列表已经换了，这份缓存作废
    return;
  }
  char path[192];
  netShareLock();
  strlcpy(path, nsCachePendPath, sizeof(path));
  const int backend = nsCachePendBackend;
  nsCachePend = false;
  netShareUnlock();
  netShareDbgMark2(207);
  nsCacheSave(backend, path);
  netShareDbgMark2(208);
  sysLog("dbg", "缓存补写 %s", path);
}

// 崩溃定位（临时诊断）：阶段编号放 RTC 内存，panic 重启不会被清零。
// magic 不对说明是冷启动（随机值），按 0 处理。
#define DBG_MARK_MAGIC 0x5A5A1234u
RTC_NOINIT_ATTR static uint32_t dbgMarkVal;
RTC_NOINIT_ATTR static uint32_t dbgMarkMagic;

void netShareDbgMark(uint32_t code)
{
  dbgMarkVal = code;
  dbgMarkMagic = DBG_MARK_MAGIC;
}

uint32_t netShareDbgLast()
{
  if(dbgMarkMagic != DBG_MARK_MAGIC) return(0);
  return(dbgMarkVal);
}

// 浏览任务专用槽（见 NetShare.h 说明）。
RTC_NOINIT_ATTR static uint32_t dbgMark2Val;
RTC_NOINIT_ATTR static uint32_t dbgMark2Magic;

void netShareDbgMark2(uint32_t code)
{
  dbgMark2Val = code;
  dbgMark2Magic = DBG_MARK_MAGIC;
}

uint32_t netShareDbg2()
{
  if(dbgMark2Magic != DBG_MARK_MAGIC) return(0);
  return(dbgMark2Val);
}

// Samba: two independent connections (browse on the main task, streaming on
// the player task) so browsing never disturbs ongoing playback.
static WiFiClient smbBrowseNet;
static SMBClient smbBrowse(smbBrowseNet);
static SMBFS smbBrowseFS(smbBrowse);
static bool smbBrowseUp = false;

static WiFiClient smbPlayNet;
static SMBClient smbPlay(smbPlayNet);
static SMBFS smbPlayFS(smbPlay);
static bool smbPlayUp = false;

// Basename of a share path ("Music/x.mp3" -> "x.mp3").
static const char *baseName(const std::string &p)
{
  size_t pos = p.find_last_of('/');
  return(pos == std::string::npos ? p.c_str() : p.c_str() + pos + 1);
}

// Extensions the audio library can decode (it picks the codec purely by
// extension). The browser lists only these, so files the receiver cannot play
// never show up in the first place. FLAC is deliberately blocked: it is not
// listed, not queued and cannot be started.
bool netShareExtSupported(const char *name)
{
  // R158：FLAC 已按用户要求屏蔽（部分曲子软解卡顿），要放开再把 ".flac" 加回来。
  static const char *const exts[] = { ".mp3", ".wav", ".ogg",
                                      ".oga", ".opus", ".m4a", ".aac" };
  const char *dot = name ? strrchr(name, '.') : nullptr;
  if(!dot) return(false);
  for(const char *k : exts)
    if(strcasecmp(dot, k) == 0) return(true);
  return(false);
}

static void sortEntries(NetShareEntry *v, int n)
{
  std::sort(v, v + n,
            [](const NetShareEntry &a, const NetShareEntry &b)
            {
              if(a.isDir != b.isDir) return(a.isDir);
              return(strcasecmp(a.name, b.name) < 0);
            });
}

static bool smbList(const char *path)
{
  File dir = smbBrowseFS.open(path);
  if(!dir || !dir.isDirectory())
  {
    Serial.printf("[netshare] smb open \"%s\" failed\n", path);
    return(false);
  }

  // 先在临时表里建好,成功才替换。列目录失败时保留原列表,界面不会变成
  // “标题还是 Samba/WebDAV、下面却没有文件”,再按返回即可重试。
  NetShareEntry *found = listAlloc();
  if(!found)
  {
    sysLog("dbg", "列表内存不足 堆%uKB", (unsigned)(ESP.getFreeHeap() / 1024));
    entriesFree();
    dir.close();
    return(false);
  }

  int n = 0;
  int total = 0;
  File f = dir.openNextFile();
  while(f)
  {
    std::string name = f.name();
    // Some FS adapters return the full path; keep the basename only.
    const char *bn = baseName(name);
    if(bn[0] && strcmp(bn, ".") != 0 && strcmp(bn, "..") != 0 &&
       (f.isDirectory() || netShareExtSupported(name.c_str())))
    {
      total++;
      if(n < NETSHARE_MAX_ENTRIES &&
         !listAdd(found, n, bn, f.isDirectory(), (uint32_t)f.size(), ""))
      {
        sysLog("dbg", "列表内存不足 堆%uKB", (unsigned)(ESP.getFreeHeap() / 1024));
        listFree(found, n);
        entriesFree();
        dir.close();
        return(false);
      }
    }
    f.close();
    f = dir.openNextFile();
  }
  dir.close();
  if(total > NETSHARE_MAX_ENTRIES)
    sysLog("dbg", "列表超限 截断 %d/%d", NETSHARE_MAX_ENTRIES, total);
  // R247：一个目录项都没读到时，以前这里 return(true) 把「读失败」当成
  // 「空目录」——SMB 会话超时/NAS 没回（实测 20 秒）或堆紧张读不出来时，
  // 界面就只剩一行 ..，就是反复出现的空列表老问题。现在判为失败：保留
  // 原列表/提示打开失败，用户可以重试，不再把失败结果当空目录上屏。
  if(n == 0)
  {
    sysLog("dbg", "SMB 空结果 判为读取失败 堆%uKB",
           (unsigned)(ESP.getFreeHeap() / 1024));
    listFree(found, 0);
    entriesFree();
    dir.close();
    return(false);
  }
  sortEntries(found, n);
  entriesAdopt(found, n);
  return(true);
}

// Minimal percent-decoding for display names (%20 etc.).
static String urlDecode(const String &in)
{
  String out;
  out.reserve(in.length());
  for(size_t i = 0; i < in.length(); i++)
  {
    char c = in[i];
    if(c == '%' && i + 2 < in.length() &&
       isxdigit((unsigned char)in[i+1]) && isxdigit((unsigned char)in[i+2]))
    {
      char hex[3] = { in[i+1], in[i+2], 0 };
      out += (char)strtol(hex, nullptr, 16);
      i += 2;
    }
    else if(c == '+')
      out += ' ';
    else
      out += c;
  }
  return(out);
}

// Percent-encode a share path for use inside a URL (keeps '/').
static String urlEncodePath(const String &in)
{
  String out;
  out.reserve(in.length() * 2);
  const char *hex = "0123456789ABCDEF";
  for(size_t i = 0; i < in.length(); i++)
  {
    unsigned char c = (unsigned char)in[i];
    if((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
       (c >= '0' && c <= '9') || c == '/' || c == '.' || c == '-' ||
       c == '_' || c == '~')
      out += (char)c;
    else
    {
      out += '%';
      out += hex[c >> 4];
      out += hex[c & 0xF];
    }
  }
  return(out);
}

static bool davIsDirHref(const String &href)
{
  return(href.length() > 0 && href[href.length() - 1] == '/');
}

// 在 [p, limit) 内忽略大小写找 needle，找不到返回 nullptr。
static const char *davFindCI(const char *p, const char *limit, const char *needle)
{
  const size_t k = strlen(needle);
  for(const char *q = p; q + k <= limit; q++)
    if(strncasecmp(q, needle, k) == 0) return(q);
  return(nullptr);
}

// R140：坚果云这类服务器给子目录的 href 不带结尾斜杠，只看斜杠会把文件夹当
// 文件、再被扩展名过滤掉。这里在“本条 entry 内”（到下一条 href 之前）找
// <D:collection/>，找到就算目录。
//
// R153：只认“空的 resourcetype 元素”。以前直接搜 "collection" 子串，
// CSTCloud 每条结果里都有 <D:iscollection>0</D:iscollection>，于是每个
// 文件都被当成目录：列表里显示成 "xxx.m3u8/"、还绕过音频扩展名过滤。
static bool davEntryIsCollection(const char *p, const char *limit)
{
  const char *nh = davFindCI(p, limit, "href");
  if(nh) limit = nh;
  if(limit - p > 4096) limit = p + 4096;

  static const char kTag[] = "collection";
  const size_t kLen = sizeof(kTag) - 1;
  const char *q = p;
  while((q = davFindCI(q, limit, kTag)) != nullptr)
  {
    // 只认开始标签。结束标签 </D:iscollection> 里也含 "collection"，
    // 而且它后面紧跟 '>' + '<'，不排掉就会把每个文件判成目录（R154）。
    // 向前找最近的 '<' / '>'：停在 '<' 说明还在标签内，下一个字符是 '/'
    // 就是结束标签。
    const char *b = q;
    while(b > p && b[-1] != '<' && b[-1] != '>') b--;
    if(b > p && b[-1] == '<' && b < limit && *b == '/')
    {
      q += kLen;
      continue;
    }
    const char *t = q + kLen;
    while(t < limit && (*t == ' ' || *t == '\t' || *t == '\r' || *t == '\n')) t++;
    if(t < limit && *t == '/') return(true);      // <D:collection/>
    if(t < limit && *t == '>')
    {
      const char *r = t + 1;
      while(r < limit && (*r == ' ' || *r == '\t' || *r == '\r' || *r == '\n')) r++;
      if(r < limit && *r == '<') return(true);    // <D:collection></D:collection>
    }
    q += kLen;                                     // iscollection 之类，继续找
  }
  return(false);
}

// Turn a PROPFIND href (path or absolute URL, possibly percent-encoded)
// into a share-internal path starting at the configured base.
static String davHrefToPath(const String &href)
{
  String h = href;
  int scheme = h.indexOf("://");
  if(scheme > 0)
  {
    int slash = h.indexOf('/', scheme + 3);
    h = (slash >= 0) ? h.substring(slash) : "/";
  }
  // Strip the base path from the configured URL, keeping the sub-path.
  String base = cfg.davUrl;
  int bs = base.indexOf("://");
  int bslash = (bs >= 0) ? base.indexOf('/', bs + 3) : -1;
  String basePath = (bslash >= 0) ? base.substring(bslash) : "";
  if(basePath.endsWith("/")) basePath.remove(basePath.length() - 1);
  if(basePath.length() && h.startsWith(basePath))
    h = h.substring(basePath.length());
  if(!h.startsWith("/")) h = "/" + h;
  return(h);
}

// PROPFIND 正文上限（PSRAM 里一次性分配，不再随长度 realloc）。
#define DAV_BODY_CAP (512 * 1024)

// 定长接收体：把 PROPFIND 正文直接写进 PSRAM 缓冲，超过 cap 就截断并置
// overflow。用它替掉 HTTPClient::getString()：String 是按 128 字节追加、
// 每次整块 realloc，197KB 的目录体（/无损音乐）在内部堆只剩几十 KB 时会
// 反复搬家，实测打开就 panic。
class DavBodySink : public Stream
{
public:
  DavBodySink(char *buf, size_t cap) : buf(buf), cap(cap) {}
  size_t write(uint8_t c) override { return(write(&c, 1)); }
  size_t write(const uint8_t *data, size_t n) override
  {
    if(len + n > cap)
    {
      n = cap - len;
      overflow = true;
    }
    memcpy(buf + len, data, n);
    len += n;
    return(n);
  }
  int available() override { return(0); }
  int read() override { return(-1); }
  int peek() override { return(-1); }
  void flush() override {}

  char *buf;
  size_t cap;
  size_t len = 0;
  bool overflow = false;
};

static bool davListTry(const char *path, bool useHttps)
{
  // R170 诊断：进入列目录尝试时的堆基线（纯日志，不改逻辑）
  sysLog("dbg", "R170d try-in https%d 堆%uKB", (int)useHttps,
         (unsigned)(ESP.getFreeHeap() / 1024));
  String url = davNormalizeUrl(cfg.davUrl);
  // R137：地址没写 https 时先按 http 试；useHttps 为真则强制走 https。
  if(useHttps && url.startsWith("http://"))
    url = String("https://") + url.substring(7);
  // Strip a trailing slash so appending the encoded path can never double it.
  // The request path itself is always appended ("/" for the root), so the root
  // collection is PROPFINDed WITH its trailing slash: many servers answer a
  // missing slash with a 301 the HTTPClient would not follow.
  if(url.endsWith("/")) url.remove(url.length() - 1);
  url += urlEncodePath(path);

  HTTPClient http;
  WiFiClient plain;
  WiFiClientSecure secure;
  davErr[0] = '\0';
  bool begun = false;
  if(url.startsWith("https:"))
  {
    secure.setInsecure();
    begun = http.begin(secure, url);
  }
  else
    begun = http.begin(plain, url);
  if(!begun)
  {
    strlcpy(davErr, "地址无效", sizeof(davErr));
    return(false);
  }

  const char *user = cfg.davUser[0] ? cfg.davUser : nullptr;
  const char *pass = cfg.davPass[0] ? cfg.davPass : nullptr;
  if(user) http.setAuthorization(user, pass);
  http.setUserAgent(NETSHARE_DAV_UA);   // R152: 服务端按客户端类型放行
  http.addHeader("Depth", "1");
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  http.setTimeout(20000);

  // R140：显式声明要哪些属性。以前发的是“无正文”的 PROPFIND（等于 allprop），
  // 正文大、各服务器返回的属性集也不一样；只要 resourcetype + 长度足够解析。
  static const char *const kDavProps =
    "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
    "<D:propfind xmlns:D=\"DAV:\"><D:prop>"
    "<D:resourcetype/><D:getcontentlength/>"
    "</D:prop></D:propfind>";
  http.addHeader("Content-Type", "text/xml; charset=utf-8");
  int code = http.sendRequest("PROPFIND", String(kDavProps));
  sysLog("dbg", "DAV 响应 %d 长度%d 堆%uKB", code, http.getSize(),
         (unsigned)(ESP.getFreeHeap() / 1024));
  sysLog("dbg", "R170d after-req 堆%uKB",
         (unsigned)(ESP.getFreeHeap() / 1024));
  bool ok = false;
  if(code == 207 || code == 200)
  {
    // 防御：个别服务器会返回巨大的目录体（或错误页）。正文一次性放进
    // PSRAM（DAV_BODY_CAP 封顶），解析只取前 NETSHARE_MAX_ENTRIES 项。
    const int announced = http.getSize();
    if(announced > DAV_BODY_CAP)
    {
      strlcpy(davErr, "目录过大", sizeof(davErr));
      http.end();
      return(false);
    }
    // Skip the first entry (the collection itself) by remembering the
    // request path's decoded form.
    String self = path;
    // R220（阿龙长期规矩）：512KB 目录响应体只许 PSRAM，不回退内部堆
    // （内部堆最大块本来就装不下 512KB，回退是死代码，删掉以免误导）。
    char *body = (char *)ps_malloc(DAV_BODY_CAP + 1);
    if(!body)
    {
      strlcpy(davErr, "内存不足", sizeof(davErr));
      http.end();
      return(false);
    }
    DavBodySink sink(body, DAV_BODY_CAP);
    // writeToStream 负责 chunked 解码（这台服务器的 207 就是「长度 -1」分块）。
    netShareDbgMark(150);
    http.writeToStream(&sink);
    netShareDbgMark(151);
    body[sink.len] = '\0';
    sysLog("dbg", "DAV 正文 %u 堆%uKB ps%uKB", (unsigned)sink.len,
           (unsigned)(ESP.getFreeHeap() / 1024),
           (unsigned)(ESP.getFreePsram() / 1024));
    sysLog("dbg", "R170d after-stream 堆%uKB",
           (unsigned)(ESP.getFreeHeap() / 1024));
    if(sink.overflow)
    {
      strlcpy(davErr, "目录过大", sizeof(davErr));
      free(body);
      http.end();
      return(false);
    }
    if(sink.len > 0)
    {
      const size_t bodyLen = sink.len;

      // 临时表:失败/空响应时不要清掉当前列表,否则界面会显示“没有文件”。
      NetShareEntry *found = listAlloc();
      if(!found)
      {
        strlcpy(davErr, "内存不足", sizeof(davErr));
        sysLog("dbg", "列表内存不足 堆%uKB", (unsigned)(ESP.getFreeHeap() / 1024));
        entriesFree();
        free(body);
        http.end();
        return(false);
      }
      int n = 0;
      // 逐标签扫描,但全程只用指针,不再为每个标签建 String。大目录的
      // PROPFIND 正文能到几百 KB(上万个标签),按标签分配小 String 会把
      // 内部堆碎片化,这是之前打开大目录直接 panic 的原因。
      const char *bp = body;
      const char *bend = bp + bodyLen;
      const char *cur = bp;
      while(n < NETSHARE_MAX_ENTRIES)
      {
        // Walk tag by tag and only react to a real <...href...> opening
        // element. Matching the bare substring "href>" (the old approach)
        // also hit closing tags and attribute text, which fed XML chunks
        // like "<D:propstat><D:prop><D:getcontentlength>..." into the list
        // on some servers.
        const char *lt = (const char *)memchr(cur, '<', (size_t)(bend - cur));
        if(!lt) break;
        const char *gt = (const char *)memchr(lt, '>', (size_t)(bend - lt));
        if(!gt) break;
        const bool selfClosing = (gt > lt + 1 && gt[-1] == '/');
        const char *ts = lt + 1;
        const char *te = selfClosing ? gt - 1 : gt;
        const char *sp = (const char *)memchr(ts, ' ', (size_t)(te - ts));
        if(sp) te = sp;
        const size_t tlen = (size_t)(te - ts);
        cur = gt + 1;
        const bool isHref = (tlen == 4 && strncasecmp(ts, "href", 4) == 0) ||
                            (tlen > 5 && te[-5] == ':' &&
                             strncasecmp(te - 4, "href", 4) == 0);
        if(!isHref) continue;

        String href;
        if(!selfClosing)
        {
          // The href element never nests, so the next "</" closes it.
          const char *h2 = strstr(cur, "</");
          if(!h2 || h2 >= bend) break;
          href.concat(cur, (unsigned)(h2 - cur));
          const char *closeGt = (const char *)memchr(h2, '>', (size_t)(bend - h2));
          if(!closeGt) break;
          cur = closeGt + 1;
        }

        String p = davHrefToPath(urlDecode(href));
        // 同一条 href 的“未解码”版本，留给播放用（见 NetShareEntry::enc）。
        String pe = davHrefToPath(href);
        if(p == "/" ) continue;
        if(p == self || p == self + (self.endsWith("/") ? "" : "/")) continue;
        if(p.length() <= 1) continue;

        // Folders keep their trailing slash; strip it or baseName() would
        // return "" (the slash IS the last character) and silently drop
        // EVERY directory from the list.
        while(p.length() > 1 && p.endsWith("/")) p.remove(p.length() - 1);
        std::string bn = baseName(p.c_str());
        if(bn.empty()) continue;
        bool isDir = davIsDirHref(href);
        if(!isDir) isDir = davEntryIsCollection(cur, bend);
        if(!isDir && !netShareExtSupported(bn.c_str())) continue;

        // "getcontentlength>" 是 17 个字符，原来的 +18 会把第一位数字也跳掉
        // （44101234 读成 4101234 → 显示 3.9 MB，R43）。正文已 NUL 结尾，
        // 所以 strstr/strtoul 不会越界。
        uint32_t size = 0;
        const char *clp = strstr(cur, "getcontentlength>");
        if(clp && clp < bend && clp - cur < 1200)
          size = (uint32_t)strtoul(clp + 17, nullptr, 10);
        if(!listAdd(found, n, bn.c_str(), isDir, size, pe.c_str()))
        {
          strlcpy(davErr, "内存不足", sizeof(davErr));
          sysLog("dbg", "列表内存不足 堆%uKB", (unsigned)(ESP.getFreeHeap() / 1024));
          listFree(found, n);
          entriesFree();
          free(body);
          http.end();
          return(false);
        }
      }
      if(n >= NETSHARE_MAX_ENTRIES && cur < bend)
      {
        int more = 0;
        for(const char *q = cur; (q = strstr(q, "href")) != nullptr; q += 4) more++;
        if(more)
          sysLog("dbg", "列表超限 截断 %d/%d", NETSHARE_MAX_ENTRIES, n + more);
      }
      sortEntries(found, n);
      sysLog("dbg", "DAV 解析 %u 项", (unsigned)n);
      if(n == 0 && bodyLen > 0)
      {
        // 临时诊断（R140）：一条都没解析出来时，把正文头 160 字节打进日志，
        // 用来区分“目录里确实没音频”和“服务器返回的格式没见过”。问题确认后删。
        char head[161];
        const size_t hl = (bodyLen < 160) ? bodyLen : 160;
        memcpy(head, body, hl);
        head[hl] = '\0';
        for(size_t k = 0; k < hl; k++)
          if(head[k] == '\r' || head[k] == '\n') head[k] = ' ';
        sysLog("dav", "0 项 正文头: %s", head);
      }
      netShareDbgMark(152);
      netShareDbgMark2(201);
      sysLog("dbg", "R170d pre-adopt 堆%uKB",
             (unsigned)(ESP.getFreeHeap() / 1024));
      entriesAdopt(found, n);
      sysLog("dbg", "R170d post-adopt 堆%uKB",
             (unsigned)(ESP.getFreeHeap() / 1024));
      netShareDbgMark(153);
      netShareDbgMark2(202);
      // The listing worked even when nothing is left after filtering: an empty
      // folder (or one that only holds non-audio files) is not a connection
      // error, the pane simply shows 目录为空.
      ok = true;
      if(entryCnt == 0)
        Serial.printf("[netshare] dav %s: no playable entries, %u bytes body\n",
                      path, (unsigned)bodyLen);
    }
    else
      strlcpy(davErr, "空响应", sizeof(davErr));
    netShareDbgMark2(203);
    free(body);
    sysLog("dbg", "R170d post-freeBody 堆%uKB",
           (unsigned)(ESP.getFreeHeap() / 1024));
    netShareDbgMark2(204);
  }
  else
  {
    if(code <= 0)
      strlcpy(davErr, "网络无响应", sizeof(davErr));
    else
      snprintf(davErr, sizeof(davErr), "HTTP %d", code);
    Serial.printf("[netshare] dav PROPFIND %s -> %d\n", path, code);
  }

  netShareDbgMark2(205);
  http.end();
  sysLog("dbg", "R170d try-out https%d 堆%uKB", (int)useHttps,
         (unsigned)(ESP.getFreeHeap() / 1024));
  netShareDbgMark2(206);
  return(ok);
}

// R137：地址没写 http(s):// 时默认按 http 访问；http 失败再试 https，
// 通了就把地址改写成 https 存回配置，后续列目录 / 播放都用 https。
static bool davList(const char *path)
{
  const String configured = davNormalizeUrl(cfg.davUrl);
  if(configured.startsWith("https://"))
    return(davListTry(path, true));

  if(davListTry(path, false)) return(true);
  sysLog("dbg", "R170d between-try 堆%uKB",
         (unsigned)(ESP.getFreeHeap() / 1024));

  // 401/403 说明 http 已经通了、只是账号或权限不对，这时不再改试 https，
  // 否则真正的报错会被"网络无响应"盖掉。
  if(strstr(davErr, "401") || strstr(davErr, "403")) return(false);

  sysLog("netshare", "WebDAV http 失败(%s)，改试 https", davErr);
  if(!davListTry(path, true)) return(false);
  sysLog("dbg", "R170d after-https 堆%uKB",
         (unsigned)(ESP.getFreeHeap() / 1024));

  if(configured.startsWith("http://"))
  {
    String up = String("https://") + configured.substring(7);
    if(netShareConfigSave(netShareSmbHost(), netShareSmbShare(),
                          netShareSmbUser(), netShareSmbPass(),
                          up.c_str(), cfg.davUser, cfg.davPass))
      sysLog("netshare", "WebDAV 已改用 https");
    // R160：多账号列表也要一起改，否则下次 ncApply() 又把 http 写回 cfg。
    int fixed = ncFixUrl(NC_KIND_DAV, configured.c_str(), up.c_str());
    if(fixed) sysLog("netshare", "WebDAV 地址已落盘为 https（%d 条账号）", fixed);
  }
  return(true);
}

bool netShareBrowseBegin(int backend)
{
  if(backend != NETSHARE_SMB && backend != NETSHARE_DAV) return(false);
  // 上一次异步读取还在跑,或者结果没人取走:不能从界面任务同时动 entries。
  const int st = browseState.load();
  if(st == 1 || st == 2) return(false);
  if(st == 3 || st == 4) browseState.store(0);
  if(!WiFi.isConnected()) return(false);
  requestedBackend = backend;
  activeBackend = backend;

  sysLog("dbg", "网盘 开始 %d 堆%uKB", backend,
         (unsigned)(ESP.getFreeHeap() / 1024));
  // 根目录也交给后台任务读，界面任务只显示“读取中…”，避免在界面栈上
  // 做 HTTP/SMB 列目录（崩溃点就在这一段）。
  if(!netShareBrowseStart("/"))
  {
    // 后台任务建不出来（内存不足）：退回原来的同步方式。
    if(!netShareBrowseOpen("/"))
    {
      requestedBackend = 0;
      activeBackend = 0;
      return(false);
    }
  }
  sysLog("dbg", "网盘 已排队 异步%d 堆%uKB",
         (int)netShareBrowsePending(), (unsigned)(ESP.getFreeHeap() / 1024));
  return(true);
}

bool netShareBrowseOpen(const char *path)
{
  if(!WiFi.isConnected() || requestedBackend == 0) return(false);
  sysLog("dbg", "列目录 %s", path);

  bool ok = false;
  if(requestedBackend == NETSHARE_SMB && cfg.smbOn &&
     cfg.smbHost[0] && cfg.smbShare[0])
  {
    if(!smbBrowseUp)
    {
      Serial.printf("[netshare] smb browse connect \\\\%s\\%s\n",
                    cfg.smbHost, cfg.smbShare);
      // Some NAS take a while to answer the session setup (sleeping disks,
      // slow auth); a too-short timeout looks like "connection failed".
      smbBrowse.setTimeout(20000);
      smbBrowseUp = smbBrowse.begin(cfg.smbHost, cfg.smbShare, cfg.smbUser,
                                    cfg.smbPass);
      if(!smbBrowseUp)
        Serial.println("[netshare] smb browse connect FAILED");
    }
    if(smbBrowseUp)
      ok = smbList(path);
    // Do not call end() here: on a session the NAS already dropped, its
    // tree-disconnect / logoff would wait for the reply timeout twice and
    // freeze the UI. The next begin() stops the old socket and logs in again.
    if(!ok) smbBrowseUp = false;
  }
  else if(requestedBackend == NETSHARE_DAV && cfg.davOn && cfg.davUrl[0])
    ok = davList(path);

  if(ok)
  {
    netShareLock();
    curPath = path;
    netShareUnlock();
    shareSerial++;
    // 成功列目录后**不立刻**写缓存（R90 调整）：以前在后台任务里直接写
    // LittleFS，正好和主循环的整屏重绘、Wi-Fi 中断撞车，崩在 Wi-Fi 驱动的
    // pp_coex_tx_request（2026-11-26 两次 panic，段A160/段B208 就是这里）。
    // 现在只登记「待写」，等播放停止、没有目录读取时由主循环补写。
    nsCacheDefer(requestedBackend, path, shareSerial.load());
  }
  sysLog("dbg", "列目录结果 %d 项%d", (int)ok, entryCnt);
  return(ok);
}

//
// 异步目录读取:界面登记路径后立即返回,后台任务做阻塞的 SMB/WebDAV 查询。
// 界面用 netShareBrowsePoll() 取结果,期间显示「读取中…」,旋钮和画面不冻结。
//
static void browseWorker(void *)
{
  for(;;)
  {
    if(xSemaphoreTake(browseSem, portMAX_DELAY) != pdTRUE) continue;
    if(browseState.exchange(2) != 1) continue;
    netShareDbgMark(140);
    netShareDbgMark2(200);
    const bool ok = netShareBrowseOpen(browsePath.c_str());
    netShareDbgMark(141);
    // 栈余量（字节）：davList 里 HTTPClient + String 解析比较吃栈，
    // R46 崩溃后靠这行确认到底是栈还是别的原因。
    sysLog("dbg", "列表就绪 %d 项%d 栈%u 堆%uKB", (int)ok, entryCnt,
           (unsigned)uxTaskGetStackHighWaterMark(nullptr),
           (unsigned)(ESP.getFreeHeap() / 1024));
    browseBusy.store(false);
    browseState.store(ok ? 3 : 4);
    netShareDbgMark(142);
  }
}

bool netShareBrowseStart(const char *path)
{
  if(!path) return(false);
  const int st = browseState.load();
  if(st == 1 || st == 2) return(false);        // 后台正在读,不能抢同一份列表
  if(st == 3 || st == 4) browseState.store(0); // 上次结果没人取走,直接作废
  // 本机 5 分钟内读过的目录：直接上屏，不再发请求（R90）。
  // 置成「成功」让界面轮询照常取走结果，界面代码不用改。
  if(nsCacheLoad(activeBackend, path))
  {
    browseState.store(3);
    return(true);
  }
  if(!browseSem) browseSem = xSemaphoreCreateBinary();
  if(!browseSem) return(false);
  // 栈 10KB：R247（2026-12-03）。原 20KB 是给 davList 的 HTTPClient + 14KB
  // 响应 String 解析留的，但 R221 已把响应体挪到 PSRAM（davList 里
  // ps_malloc(DAV_BODY_CAP+1)），实测栈高水位只剩 17340/20480 —— 实际只用了
  // 2.6KB。20KB 白占内部堆，堆紧张时 heapSelfHeal 反复删它、下次列目录又要
  // 重建 20KB 连续块（堆最大块只剩 3~5KB 时建不起来 → 卡在读取中/空列表）。
  // 降到 10KB 省出 10KB 内部堆，仍留 7KB+ 余量，比实际用量大 3 倍，安全。
  // 注意：栈必须放内部 RAM。曾把这块挪到 PSRAM，结果 nsCacheSave() 写 LittleFS
  // 时 Flash 操作会关缓存，栈在 PSRAM 直接 panic（复位=程序异常，段102）。
  if(!browseTask &&
     xTaskCreatePinnedToCore(browseWorker, "netbrowse", 10240, nullptr, 1,
                             &browseTask, 1) != pdPASS)
  {
    browseTask = nullptr;
    return(false);
  }
  // 先保存旧路径(读取期间对外显示它),再标记占用,最后登记新路径。
  strlcpy(browseOldPath, netShareCurPath(), sizeof(browseOldPath));
  browsePath = path;
  browseBusy.store(true);
  browseState.store(1);
  xSemaphoreGive(browseSem);
  return(true);
}

int netShareBrowsePoll()
{
  const int st = browseState.load();
  if(st != 3 && st != 4) return(0);            // 仍在读取
  browseState.store(0);
  return(st == 3 ? 1 : 2);
}

bool netShareBrowseBusy()
{
  const int st = browseState.load();
  return(st == 1 || st == 2);
}

bool netShareBrowsePending()
{
  const int st = browseState.load();
  return(st == 1 || st == 2);
}

void netShareTrimMemory(bool keepEntries)
{
  // 读取中不动；只回收空闲资源。
  // R239（2026-12-03）：原判断 `browseState != 0` 把「3成功/4失败但结果没人
  // 取走」也当成忙，直接 return——播客浏览完列表后状态一直停在 3，于是
  // netShareTrimMemory 每次调用都被跳过，20KB 浏览任务栈常驻内部堆，日志
  // 反复打「回收浏览任务(轻度)」却堆纹丝不动（26/13KB），切下一集凑不出
  // 16KB 被拒、2 秒重启自愈，崩完回来才是「网络播放菜单点不动」。
  // 只有 1已登记/2执行中 才是真正在读、不能碰；3/4 是完成态，结果若没人
  // 取走本来就会被下次 BrowseStart 作废，可安全回收，界面下一次要列表会
  // 重新发请求。browseBusy 是改写 entries 的标志，同样必须避开。
  const int bst = browseState.load();
  if(browseBusy.load() || bst == 1 || bst == 2) return;

  if(!keepEntries)
  {
    // 浏览器已经关闭：目录列表下次进入会重新列，直接归还内存。
    entriesFree();
  }

  // 空闲的浏览任务常驻要占 8KB 内部栈：停止播放时删掉，下次浏览再建。
  if(browseTask)
  {
    vTaskDelete(browseTask);
    browseTask = nullptr;
    // R238：vTaskDelete 只是把任务标记删除，真正的栈/TCB 内存在 Idle 任务里
    // 才归还。原来删完立刻返回，调用方（播客切集门槛）几毫秒后就复量堆，
    // Idle 还没跑 → 日志出现「先回收浏览任务」但堆仍 26/13KB 没变。
    // 主动让出一个 tick 给 Idle 清理，再让调用方复量，堆才真正落地。
    vTaskDelay(1);
  }
  if(browseSem)
  {
    vSemaphoreDelete(browseSem);
    browseSem = nullptr;
  }
}

int netShareActiveBackend()
{
  return(activeBackend);
}

const char *netShareCurPath()
{
  // 后台任务正在改写 curPath/entries:返回登记时保存的路径,避免读到半边。
  if(browseBusy.load()) return(browseOldPath);
  return(curPath.c_str());
}

int netShareEntryCount()
{
  if(browseBusy.load()) return(0);
  return(entryCnt);
}

// 列表是否真的载入过（区别于「载入了但目录为空」）。停止播放会释放 entries，
// 只剩 curPath；界面据此显示「未打开目录」，而不是骗人的「目录为空」（R54）。
bool netShareListValid()
{
  return(!browseBusy.load() && entries != nullptr);
}

const char *netShareEntryName(int idx)
{
  if(browseBusy.load() || !entries || idx < 0 || idx >= entryCnt) return("");
  return(entries[idx].name);
}

bool netShareEntryIsDir(int idx)
{
  if(browseBusy.load() || !entries || idx < 0 || idx >= entryCnt) return(false);
  return(entries[idx].isDir);
}

uint32_t netShareEntrySize(int idx)
{
  if(browseBusy.load() || !entries || idx < 0 || idx >= entryCnt) return(0);
  return(entries[idx].size);
}

const char *netShareEntryEnc(int idx)
{
  if(browseBusy.load() || !entries || idx < 0 || idx >= entryCnt) return("");
  return(entries[idx].enc);
}

// 属性页用：只取文件开头 len 字节（HTTP Range），用来读 WAV/FLAC/MP3 头，
// 让“没在播”的文件也能显示码率/声道/位深/时长。返回实际字节数，<0 失败。
int netSharePeek(const char *enc, uint8_t *buf, int len)
{
  return(netSharePeekAt(enc, 0, buf, len));
}

// 同 netSharePeek，但从 offset 起取：MP3 的 ID3v2 标签（带封面）常常超过
// 4 KB，需要按标签长度定位到真实音频帧（R73 回归：标签过大时码率/音频全空）。
int netSharePeekAt(const char *enc, uint32_t offset, uint8_t *buf, int len)
{
  if(!enc || !*enc || !buf || len <= 0) return(-1);
  // Samba：enc 这里给的是共享内的完整路径（/目录/文件）。用一条临时独立连接
  // 读一小段就断，不碰播放和浏览那两条会话（R96）。
  if(activeBackend == NETSHARE_SMB && cfg.smbOn &&
     cfg.smbHost[0] && cfg.smbShare[0])
  {
    WiFiClient peekNet;
    SMBClient peekCli(peekNet);
    peekCli.setTimeout(8000);
    if(!peekCli.begin(cfg.smbHost, cfg.smbShare, cfg.smbUser, cfg.smbPass))
      return(-1);
    SMBFS peekFs(peekCli);
    File f = peekFs.open(enc, "r");
    int got = -1;
    if(f)
    {
      if(!offset || f.seek(offset))
      {
        got = 0;
        while(got < len)
        {
          const int r = f.read(buf + got, len - got);
          if(r <= 0) break;
          got += r;
        }
        if(got <= 0) got = -1;
      }
      f.close();
    }
    peekCli.end();
    return(got);
  }
  if(!cfg.davUrl[0]) return(-1);
  String url = davNormalizeUrl(cfg.davUrl);
  if(url.endsWith("/")) url.remove(url.length() - 1);
  url += enc;

  HTTPClient http;
  WiFiClient plain;
  WiFiClientSecure secure;
  bool begun = false;
  if(url.startsWith("https:"))
  {
    secure.setInsecure();
    begun = http.begin(secure, url);
  }
  else
    begun = http.begin(plain, url);
  if(!begun) return(-1);

  const char *user = cfg.davUser[0] ? cfg.davUser : nullptr;
  const char *pass = cfg.davPass[0] ? cfg.davPass : nullptr;
  if(user) http.setAuthorization(user, pass);
  http.setUserAgent(NETSHARE_DAV_UA);   // R152: 与列表、取流保持同一个 UA
  char range[48];
  snprintf(range, sizeof(range), "bytes=%lu-%lu", (unsigned long)offset,
           (unsigned long)(offset + (uint32_t)len - 1));
  http.addHeader("Range", range);
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  http.setTimeout(8000);

  int code = http.GET();
  int got = -1;
  if(code == 200 || code == 206)
  {
    WiFiClient *s = http.getStreamPtr();
    got = 0;
    const uint32_t t0 = millis();
    while(got < len && millis() - t0 < 4000)
    {
      if(s->available())
      {
        const int r = s->read(buf + got, len - got);
        if(r > 0) { got += r; continue; }
      }
      if(!s->connected()) break;
      delay(1);
    }
  }
  http.end();
  return(got);
}

const char *netShareLastError()
{
  return(davErr);
}

uint32_t netShareSerial()
{
  return(shareSerial.load());
}

// Start a file by its share path, using the backend that is open.
// reportFail = false for automatic track changes: those stay silent instead of
// opening the 播放失败 sheet.
static bool playPath(const char *full, uint32_t size = 0,
                     bool reportFail = true, const char *encPath = nullptr)
{
  if(activeBackend == NETSHARE_SMB && cfg.smbOn)
  {
    if(!smbPlayUp)
    {
      sysLog("dbg", "SMB 连接 %s", cfg.smbHost);
      smbPlay.setTimeout(30000);
      smbPlayUp = smbPlay.begin(cfg.smbHost, cfg.smbShare, cfg.smbUser,
                                cfg.smbPass);
      sysLog("dbg", "SMB 连接结果 %d", (int)smbPlayUp);
      if(!smbPlayUp)
      {
        Serial.println("[netshare] smb play connect FAILED");
        if(reportFail)
          netRadioFailFile(baseName(full), "Samba", full, size,
                           "Samba 连接失败（服务器、共享或账号）");
        return(true);
      }
    }
    sysLog("dbg", "SMB 文件 %s  maxRead=%u", full, (unsigned)smbPlay.maxReadSize());
    netRadioPlayFs(smbPlayFS, full, baseName(full), size, reportFail,
                   NETRADIO_OWNER_SHARE);
    return(true);
  }

  if(activeBackend == NETSHARE_DAV && cfg.davOn)
  {
    String url = davNormalizeUrl(cfg.davUrl);
    if(url.endsWith("/")) url.remove(url.length() - 1);
    // 有 PROPFIND 给的原始编码路径就直接用：服务器把空格编码成 '+' 时，
    // 重新编码成 %20 会 404（R6 无法解码的真正原因）。
    if(encPath && encPath[0])
      url += encPath;
    else
      url += urlEncodePath(full);
    sysLog("dbg", "DAV 文件 %s", url.c_str());
    netRadioPlayUrl(url.c_str(), cfg.davUser, cfg.davPass, baseName(full),
                    size, reportFail, NETRADIO_OWNER_SHARE);
    return(true);
  }
  return(false);
}

// The album box names the folder (or the share at the root).
static void updateQueueDir()
{
  if(playQueuePath == "/")
    strlcpy(playQueueDir,
            activeBackend == NETSHARE_SMB ? cfg.smbShare : "WebDAV",
            sizeof(playQueueDir));
  else
    strlcpy(playQueueDir, baseName(playQueuePath), sizeof(playQueueDir));
}

// Snapshot the playable files of the current directory as the play queue.
static void buildQueue()
{
  playQueue.clear();
  playQueueEnc.clear();
  playQueuePos = -1;
  for(int i = 0; i < entryCnt; i++)
  {
    const NetShareEntry &e = entries[i];
    if(!e.isDir && netShareExtSupported(e.name))
    {
      playQueue.push_back(e.name);
      playQueueEnc.push_back(e.enc);
    }
  }
  playQueuePath = curPath;
  updateQueueDir();
}

static bool playQueueEntry(int idx, bool reportFail = true)
{
  if(idx < 0 || idx >= (int)playQueue.size()) return(false);
  std::string full = playQueuePath == "/"
                       ? "/" + playQueue[idx]
                       : playQueuePath + "/" + playQueue[idx];
  playQueuePos = idx;
  Serial.printf("[netshare] play \"%s\"\n", full.c_str());
  const char *enc = (idx < (int)playQueueEnc.size() && !playQueueEnc[idx].empty())
                      ? playQueueEnc[idx].c_str() : nullptr;
  return(playPath(full.c_str(), 0, reportFail, enc));
}

bool netSharePlayEntry(int idx)
{
  if(browseBusy.load()) return(false);   // 目录正在后台重读,列表不可信
  if(!entries || idx < 0 || idx >= entryCnt) return(false);
  const NetShareEntry &e = entries[idx];
  if(e.isDir) return(false);

  std::string full = curPath == "/" ? "/" + std::string(e.name)
                                    : curPath + "/" + e.name;

  buildQueue();
  for(int i = 0; i < (int)playQueue.size(); i++)
    if(playQueue[i] == e.name) { playQueuePos = i; break; }
  retriedPos = -1;

  Serial.printf("[netshare] play \"%s\"\n", full.c_str());
  return(playPath(full.c_str(), e.size, true, (e.enc && e.enc[0]) ? e.enc : nullptr));
}

//
// 收藏回放：按「后端 + 共享内路径」直接播放，不依赖浏览列表是否打开。
// Samba 用播放专用的那条连接（smbPlay），路径就是共享内路径（"/Music/a.mp3"）。
//
// 收藏用：把浏览列表里的某个文件转成能直接回放的路径/URL。
// Samba 存共享内路径；WebDAV 存完整 URL（优先用 PROPFIND 带回的原始编码
// 路径，服务器把空格编码成 '+' 时再编码成 %20 会 404，和播放时同一套规则）。
bool netShareEntryFavPath(int idx, int *backend, char *out, size_t len)
{
  if(browseBusy.load()) return(false);   // 目录正在后台重读,列表不可信
  if(!entries || idx < 0 || idx >= entryCnt || !out || len == 0) return(false);
  const NetShareEntry &e = entries[idx];
  if(e.isDir) return(false);

  const std::string full = curPath == "/" ? "/" + std::string(e.name)
                                          : curPath + "/" + e.name;

  if(activeBackend == NETSHARE_SMB)
  {
    if(full.size() >= len) return(false);
    strlcpy(out, full.c_str(), len);
    if(backend) *backend = NETSHARE_SMB;
    return(true);
  }
  if(activeBackend == NETSHARE_DAV && cfg.davOn)
  {
    String url = davNormalizeUrl(cfg.davUrl);
    if(url.endsWith("/")) url.remove(url.length() - 1);
    if(e.enc && e.enc[0]) url += e.enc;
    else url += urlEncodePath(full.c_str());
    if(url.length() >= len) return(false);
    strlcpy(out, url.c_str(), len);
    if(backend) *backend = NETSHARE_DAV;
    return(true);
  }
  return(false);
}

bool netSharePlayFav(int backend, const char *path)
{
  if(!path || !path[0]) return(false);
  if(backend == NETSHARE_SMB && !cfg.smbOn) return(false);
  if(backend == NETSHARE_DAV && !cfg.davOn) return(false);

  // 收藏是单曲回放：把队列清空，播完就停，不会跳到上次浏览目录的下一首。
  playQueue.clear();
  playQueueEnc.clear();
  playQueuePos = -1;

  const int saved = activeBackend;
  activeBackend = backend;
  const bool ok = playPath(path, 0, true, nullptr);
  activeBackend = saved;
  return(ok);
}

//
// Play order: the queue is the directory the current track came from, so the
// modes keep working while the user browses elsewhere.
//
int netShareLoopMode()
{
  return(loopMode);
}

const char *netShareLoopName()
{
  switch(loopMode)
  {
    case NETSHARE_LOOP_ONE:     return("单曲循环");
    case NETSHARE_LOOP_SHUFFLE: return("随机播放");
    case NETSHARE_LOOP_ORDER:   return("顺序播放");
    default:                    return("一直循环");
  }
}

void netShareCycleLoop()
{
  loopMode = (loopMode + 1) % 4;
  requestCfgSave();    // a lost mode is cosmetic, no need to surface it
  Serial.printf("[netshare] loop mode -> %d\n", loopMode);
}

// Apply the play-order mode without writing "/netplay.cfg": the knob calls
// this on every detent, and the value is stored once when the edit finishes.
void netShareApplyLoopMode(int mode)
{
  if(mode >= 0 && mode <= NETSHARE_LOOP_ORDER) loopMode = mode;
}

bool netShareSetLoopMode(int mode)
{
  if(mode < 0 || mode > NETSHARE_LOOP_ORDER) return(false);
  loopMode = mode;
  requestCfgSave();
  return(true);
}

bool netShareSkip(int step)
{
  if(playQueue.empty()) return(false);
  int n = (int)playQueue.size();
  int pos = playQueuePos < 0 ? 0 : playQueuePos;
  if(step) pos = ((pos + step) % n + n) % n;
  retriedPos = -1;
  // 手动上一曲/下一曲本身就是“跳过”动作：失败时继续走，不弹失败框。
  return(playQueueEntry(pos, false));
}

// Next track after a track ended by itself or had to be skipped, honouring
// the play-order mode. A quick failure is retried once on the same entry;
// after that it is not repeated, so a bad file cannot spin the queue.
static bool autoAdvance()
{
  if(playQueue.empty()) return(false);
  const bool failed = netRadioTrackEndFailed();
  int n = (int)playQueue.size();
  int pos = playQueuePos < 0 ? 0 : playQueuePos;

  if(!failed) retriedPos = -1;
  if(failed)
  {
    // A Samba read failure is often a session the NAS already dropped: without
    // a fresh login every following entry fails the same way. Drop the flag and
    // let the next begin() open a clean socket (it stops the old one first, so
    // no blocking logoff on the UI task).
    if(activeBackend == NETSHARE_SMB && smbPlayUp)
    {
      smbPlayUp = false;
      sysLog("net", "SMB 会话重置，准备重连");
    }
    // A failure before any audio (dead session / truncated file) gets one more
    // try on the same entry, so a transient error does not eat the picked song.
    if(netRadioTrackEndQuick() && retriedPos != pos)
    {
      retriedPos = pos;
      return(playQueueEntry(pos, false));
    }
    retriedPos = -1;
  }

  if(failed && n <= 1) return(false);

  // Automatic continuation: a track that cannot start must not pop the
  // 播放失败 sheet, only a file the user picked by hand does.
  if(!failed && loopMode == NETSHARE_LOOP_ONE)
    return(playQueueEntry(pos, false));
  if(loopMode == NETSHARE_LOOP_SHUFFLE)
  {
    if(n == 1) return(playQueueEntry(0, false));
    int next;
    do { next = (int)random(n); } while(next == pos);
    return(playQueueEntry(next, false));
  }
  // 顺序播放：播到队列最后一个就停，不回绕。
  if(loopMode == NETSHARE_LOOP_ORDER && pos + 1 >= n) return(false);
  return(playQueueEntry((pos + 1) % n, false));
}

void netShareTick()
{
  if(!netRadioTakeTrackEndedFor(NETRADIO_OWNER_SHARE)) return;
  if(!autoAdvance())
    Serial.println("[netshare] track ended, queue is empty or unplayable");
}

int netShareQueueCount() { return((int)playQueue.size()); }
int netShareQueuePos()   { return(playQueuePos); }
const char *netShareQueueDir() { return(playQueueDir); }

// 正在播放的共享文件，转为与 netShareCurPath() 相同的形式，供浏览列表显示
// 绿色和播放箭头。WebDAV 的播放地址是完整 URL 且经过百分号编码，而浏览路径
// 是解码后的相对路径，直接比较永远不会相等，所以这里去掉主机和配置里的
// 基础路径后再解码。没有在播放共享文件时返回空串。
const char *netSharePlayingPath()
{
  static String out;
  out = "";
  const char *p = netRadioFilePath();
  if(!p[0] || netRadioFileOwner() != NETRADIO_OWNER_SHARE) return(out.c_str());

  // Samba：播放路径本身就是共享内路径。
  if(strncmp(p, "http://", 7) != 0 && strncmp(p, "https://", 8) != 0)
  {
    out = p;
    return(out.c_str());
  }

  String h(p);
  int scheme = h.indexOf("://");
  if(scheme >= 0)
  {
    int slash = h.indexOf('/', scheme + 3);
    h = (slash >= 0) ? h.substring(slash) : "/";
  }
  // 与播放时拼 URL 的方式一致（先规范化），去掉配置 URL 里的基础路径。
  String base(davNormalizeUrl(cfg.davUrl));
  int bs = base.indexOf("://");
  int bslash = (bs >= 0) ? base.indexOf('/', bs + 3) : -1;
  String basePath = (bslash >= 0) ? base.substring(bslash) : "";
  if(basePath.endsWith("/")) basePath.remove(basePath.length() - 1);
  if(basePath.length() && h.startsWith(basePath))
    h = h.substring(basePath.length());
  if(!h.startsWith("/")) h = "/" + h;
  out = urlDecode(h);
  return(out.c_str());
}
