#include "Common.h"
#include <LittleFS.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <atomic>
#include <esp_heap_caps.h>
#include "HeapTrace.h"
#include "PsramBudget.h"
#include "Podcast.h"
#include "NetRadio.h"
#include "SysLog.h"
#include "NetStream.h"

//
// Minimal podcast list: one RSS 2.0 feed per subscription. The episode list of
// the selected feed lives in PSRAM only (no flash cache); the subscription
// list itself is the small "/podcast.cfg" file. No XML library: the feed is
// scanned for <item> blocks, which is all the standard podcast fields need.
//

struct PodItem
{
  char title[PODCAST_TITLE_LEN];
  char url[PODCAST_URL_LEN];
  uint16_t dur;
};

static PodItem *items = nullptr;
static int count = 0;
static char feedUrl[PODCAST_URL_LEN];

// 订阅列表: one feed per group. The item array holds the selected feed only.
struct PodFeed
{
  char name[PODCAST_GROUP_NAME];
  char url[PODCAST_URL_LEN];
};
// 订阅表原来占内部 SRAM 41 KB，正好把音频库的缓冲余量吃掉。改为放进
// PSRAM，内部堆全留给 WiFi 和播放。R682: 再改为首次用到才分配/读文件，
// 开机不再固定占这 41KB。
static PodFeed *feeds = nullptr;
static bool s_feedsLoaded = false;
static bool ensureFeeds()
{
  if(feeds) return(true);
  const size_t bytes = sizeof(PodFeed) * PODCAST_MAX_FEEDS;
  if(!psramCanAlloc(bytes)) netPsramReclaim();   // R683
  if(!psramCanAlloc(bytes))
  {
    sysLog("pod", "PSRAM 不足，订阅表暂不加载（需%uKB 空闲%uKB）",
           (unsigned)(bytes / 1024), (unsigned)(psramFreeBytes() / 1024));
    return(false);
  }
  feeds = (PodFeed *)htMalloc(HT_PODCAST, bytes,
                              MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  return(feeds != nullptr);   // R220：PSRAM 放不下就失败，绝不占用内部堆
}
static int feedCount = 0;
static int feedIdx = -1;
static int itemsFeedIdx = -1;   // R368: items[] 里填的是哪个订阅（探测任务写，podcastSelectFeed 读）
static std::atomic<int> podFetchState{0};   // 0空闲 1进行 2成功 3失败
// R234：每个订阅的章节排序方向（false=正序 / true=倒序）。原来放在 Menu.cpp
// 私有 static，播客模块看不到，导致播完切集只会往数组 +1 走、不跟随界面上
// 的正序/倒序。状态挪到这里，菜单与自动切集共用同一份。99 个 bool 很小，
// 保留内部 SRAM（不占 PSRAM，也不需要 PSRAM）。
static bool feedDesc[PODCAST_MAX_FEEDS];   // 默认全 false = 正序
// R235：播完该订阅最后一条（屏幕最底那条）后置位，供播放窗口显示
// "播放完成 / 本链接已完结"。点新集（含自动切集）或别的源接管时清除。
static bool listFinished = false;
// Episodes currently known per subscription (-1 = not fetched in this uptime).
// Episode lists live in PSRAM only; nothing is cached in flash, so entering a
// subscription downloads it again.
static int feedItems[PODCAST_MAX_FEEDS];
// Rows the group list wants counted (-1 = unknown, -2 = gave up) and the queue
// flags for the background probe. A failed download is retried after a short
// pause; after PODCAST_COUNT_RETRIES failures the feed is shown as
// 网络或连接不正常 for the rest of the uptime.
static volatile uint8_t countFails[PODCAST_MAX_FEEDS];
static volatile uint32_t countRetryAt[PODCAST_MAX_FEEDS];
static volatile uint8_t countWanted[PODCAST_MAX_FEEDS];
// R290: 正在整篇下载的订阅索引。后台计数探测看到它就跳过/中止，
// 避免同一个 RSS 建两条连接（日志里同一 URL 1 秒内两次 direct failed）。
static volatile int fullFetchIdx = -1;
// R472: 前台点进订阅时置位，后台 fetchItemCount 的读循环立即退出。
// 同时用一个互斥量把播客的网络请求串行化：前台下载拿到锁后独占网络，
// 不让 podfetch 与 podcount 同时做 DNS/TLS（R471 task watchdog 根因）。
static std::atomic<bool> g_podCountCancel{false};
static SemaphoreHandle_t s_podNetMutex = nullptr;
static void podNetLock()
{
  if(!s_podNetMutex) s_podNetMutex = xSemaphoreCreateMutex();
  if(s_podNetMutex) xSemaphoreTake(s_podNetMutex, portMAX_DELAY);
}
static void podNetUnlock()
{
  if(s_podNetMutex) xSemaphoreGive(s_podNetMutex);
}
static bool podcastCountCancelled()
{
  return g_podCountCancel.load();
}
class PodNetGuard
{
public:
  PodNetGuard() { podNetLock(); }
  ~PodNetGuard() { podNetUnlock(); }
};
// Rows the group list is showing right now: the probe does these first, so the
// page on screen fills in before the rest of the list.
static volatile int8_t probeHead[8] = { -1, -1, -1, -1, -1, -1, -1, -1 };
static volatile uint32_t feedGen = 0;
static std::atomic<uint32_t> countSerial{0};
static TaskHandle_t probeTask = nullptr;

static bool ensureItems()
{
  if(items) return(true);
  // 1200 entries * ~460 B: keep them in PSRAM so the internal heap stays free
  // for WiFi and the audio path. R220（阿龙长期规矩）：删掉内部堆回退，
  // PSRAM 放不下宁可加载失败，绝不切碎片内部堆。
  // R682: 分配前做预算判断（至少留 512KB 余量）；不够就跳过，下次进订阅再试。
  const size_t bytes = sizeof(PodItem) * PODCAST_MAX_ITEMS;
  if(!psramCanAlloc(bytes))
  {
    netPsramReclaim();   // R683: 先回收空闲缓存再试
  }
  if(!psramCanAlloc(bytes))
  {
    sysLog("pod", "PSRAM 不足，集列表暂不分配（需%uKB 空闲%uKB）",
           (unsigned)(bytes / 1024), (unsigned)(psramFreeBytes() / 1024));
    return(false);
  }
  items = (PodItem *)htMalloc(HT_PODCAST, bytes,
                              MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  return(items != nullptr);
}

static void addFeed(const char *name, const char *url)
{
  if(!ensureFeeds()) return;
  if(feedCount >= PODCAST_MAX_FEEDS) return;
  if(!name || !name[0] || !url || !url[0]) return;
  strlcpy(feeds[feedCount].name, name, sizeof(feeds[0].name));
  strlcpy(feeds[feedCount].url, url, sizeof(feeds[0].url));
  feedCount++;
}

// Remove the old flash caches that earlier builds wrote ("/podcast.txt" and
// the per-feed "/pod_xxxxxxxx.txt"): the episode lists are RAM-only now.
static void removePodcastCaches()
{
  LittleFS.remove(PODCAST_PATH);

  String names[24];
  int n = 0;
  File root = LittleFS.open("/");
  if(!root) return;
  File f = root.openNextFile();
  while(f && n < (int)ITEM_COUNT(names))
  {
    String name = f.name();
    if(!name.startsWith("/")) name = "/" + name;
    if(name.startsWith("/pod_") && name.endsWith(".txt"))
      names[n++] = name;
    f = root.openNextFile();
  }
  root.close();
  for(int i = 0; i < n; i++) LittleFS.remove(names[i]);
}

static void saveFeeds()
{
  if(!feeds) return;
  File f = LittleFS.open(PODCAST_FEEDS_PATH, "w");
  if(!f) return;
  for(int i = 0; i < feedCount; i++)
    f.printf("%s,%s\n", feeds[i].name, feeds[i].url);
  f.close();
}

// "/podcast.cfg": one "组名,URL" per line. A missing file (first boot after
// the update) adopts the old single-feed setting so nothing has to be redone.
static void loadFeeds()
{
  feedCount = 0;
  File f = LittleFS.open(PODCAST_FEEDS_PATH, "r");
  if(f)
  {
    // R221：行直读栈缓冲 + 指针切分，不再 String 中转碎内部堆。
    char lbuf[300];
    while(f.available() && feedCount < PODCAST_MAX_FEEDS)
    {
      int ln = f.readBytesUntil('\n', lbuf, sizeof(lbuf) - 1);
      lbuf[ln] = 0;
      char *s = lbuf;
      while(*s == ' ' || *s == '\t' || *s == '\r') s++;
      if(!*s || *s == '#') continue;
      char *comma = strchr(s, ',');
      const char *name, *url;
      if(comma > s) { *comma = 0; name = s; url = comma + 1; }
      else          { name = "播客"; url = s; }
      while(*url == ' ' || *url == '\t' || *url == '\r') url++;
      if(*name && !strncmp(url, "http", 4))
        addFeed(name, url);
    }
    f.close();
  }
  if(feedCount == 0)
  {
    // No built-in subscription: only an old single-feed setting is adopted.
    const char *u = netRadioPodcastUrl();
    if(u[0])
    {
      addFeed("播客", u);
      saveFeeds();
    }
  }
}

// R682: 订阅表延迟加载——开机 podcastInit 只清状态，不分配 feeds、不读
// /podcast.cfg；首次真正用到（菜单/网页/备份/探测/播放）才分配并读入。
static bool ensureFeedsLoaded()
{
  if(s_feedsLoaded) return(feeds != nullptr);
  s_feedsLoaded = true;
  if(!ensureFeeds()) { s_feedsLoaded = false; return(false); }
  loadFeeds();
  feedIdx = (feedCount > 0) ? 0 : -1;
  if(feedIdx >= 0) strlcpy(feedUrl, feeds[feedIdx].url, sizeof(feedUrl));
  // Episode lists are no longer cached in flash: free the files older builds
  // left behind, then download again on the first click.
  removePodcastCaches();
  return(true);
}

//
// Episode-count probe: the 播客 group list only shows "多少集" for the rows on
// screen, and a count can only come from downloading that feed once. A small
// background task does it one subscription at a time and keeps just the count.
// R365: 探测任务改流式数 <item>（ItemCountSink），不再下载正文/填 items[]。
// R467: 前台点进订阅也改流式解析（PodStreamParseSink），边收边填 items[]。
// 两条路径都不再需要 3MB 连续 PSRAM——8MB 里那块大块根本凑不出来。

// R467: 单条 item 解析（从原 parseFeed 循环体原样抽出，逻辑不变）
static bool parseOneItem(const char *a, const char *b, int n);

// R365: 流式计数 Sink——探测集数只需要数 <item> 出现次数，不需要整篇正文。
// 原来 fetchItemCount 也 ps_malloc(3MB) 存全文再 parseFeed，虽然读完就 free，
// 但连接卡住时（实测 SOCKET_DEAD 32~39s）这 3MB 会一直占着，和播放的
// LaneStream 槽 + 解码器缓冲挤爆 PSRAM（2241KB→19KB）。本 Sink 零大分配：
// 内部只留 5 字节尾巴处理跨块边界，边读边数，峰值从 3MB 降到几十字节。
class ItemCountSink : public Stream
{
public:
  static const char TAG[];                 // "<item>"
  static const size_t TAGLEN = 6;

  size_t write(uint8_t c) override { return(write(&c, 1)); }
  size_t write(const uint8_t *data, size_t n) override
  {
    const size_t N = PODCAST_MAX_ITEMS;
    // 尾巴 + 新数据里找 "<item>"。用一个小栈缓冲拼，避免大分配。
    char win[TAGLEN - 1 + 256];
    size_t wlen = 0;
    for(size_t i = 0; i < tailLen; ++i) win[wlen++] = tail[i];
    size_t pos = 0;
    while(pos < n)
    {
      size_t take = n - pos;
      if(take > sizeof(win) - wlen) take = sizeof(win) - wlen;
      if(take == 0)
      {
        // 窗口满：只保留尾部 TAGLEN-1 字节再继续
        for(size_t i = 0; i < TAGLEN - 1; ++i) win[i] = win[wlen - (TAGLEN - 1) + i];
        wlen = TAGLEN - 1;
        continue;
      }
      memcpy(win + wlen, data + pos, take);
      wlen += take;
      pos += take;
      // 数完整标签；counted 之前的窗口内容可丢弃
      size_t scan = 0;
      while(scan + TAGLEN <= wlen)
      {
        if(memcmp(win + scan, TAG, TAGLEN) == 0)
        {
          if(count < N) ++count;
          scan += TAGLEN;
        }
        else ++scan;
      }
      if(scan > 0)
      {
        memmove(win, win + scan, wlen - scan);
        wlen -= scan;
      }
    }
    // 保留末尾 TAGLEN-1 字节给下一次 write（跨块边界的半截标签）
    tailLen = wlen < TAGLEN - 1 ? wlen : TAGLEN - 1;
    for(size_t i = 0; i < tailLen; ++i) tail[i] = win[wlen - tailLen + i];
    // R475: writeToStream 读循环在数据持续流入时只 delay(0)=taskYIELD，不会让给
    // 低优先级 IDLE0；核0 的 podcount 连读几秒不真让出 → IDLE0 喂不上狗 →
    // task watchdog。每 16KB 主动 vTaskDelay(1) 真阻塞一拍，让 IDLE 能喂狗。
    yieldBudget += n;
    if(yieldBudget >= (16U * 1024U)) { yieldBudget = 0; vTaskDelay(1); }
    return(n);
  }
  int available() override { return(0); }
  int read() override { return(-1); }
  int peek() override { return(-1); }
  void flush() override {}

  int   count = 0;
private:
  char  tail[TAGLEN - 1];
  size_t tailLen = 0;
  size_t yieldBudget = 0;   // R475
};
const char ItemCountSink::TAG[] = "<item>";

//
static int fetchItemCount(const char *url, int idx)
{
  // R472: 与前台订阅下载串行化。前台会先置 g_podCountCancel 再等这把锁，
  // 已开始的后台探测在这里/读循环里立刻退出，不会继续和前台抢 DNS/TLS。
  PodNetGuard netGuard;
  // R491: 切集准备窗口一进来就退，不等读循环（读循环只在下载开始后才查）。
  if(podcastCountCancelled() || fullFetchIdx >= 0 || netRadioPlayPending())
  {
    sysLog("pod", "计数探测 R472 中止 idx=%d fullFetch=%d", idx, (int)fullFetchIdx);
    return(-3);
  }
  const uint32_t _t0 = millis();
  auto failCount = [&](const char *why, int detail) -> int
  {
    sysLog("pod", "计数探测失败 idx=%d 原因=%s d=%d 用时=%ums psram=%uKB fullFetch=%d",
           idx, why, detail, (unsigned)(millis() - _t0),
           (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024),
           (int)fullFetchIdx);
    return -1;
  };
  HTTPClient http;
  http.setTimeout(10000);
  // One-shot request. Without "Connection: close" a keep-alive server leaves
  // the socket open after the body, and the read loop below would then wait on
  // it forever — with one probe at a time that stalls every later count.
  http.setReuse(false);

  // R255: 直连 → 连接 → 直连，全失败才算失败
  // R472: 把中止回调传下去，分段切换处也能让路。
  const int code = NetStream::httpGet(http, url, false, podcastCountCancelled);
  if(code == -3)
  {
    http.end();
    sysLog("pod", "计数探测 R472 网络段中止 idx=%d", idx);
    return(-3);
  }
  if(code != 200)
  {
    http.end();
    return failCount("HTTP", code);
  }
  WiFiClient *stream = http.getStreamPtr();
  if(!stream)
  {
    http.end();
    return failCount("NO_STREAM", 0);
  }
  // gzip would be counted as zero items; report failure instead of "0集".
  if(http.header("Content-Encoding").indexOf("gzip") >= 0)
  {
    http.end();
    return failCount("GZIP", 0);
  }

  // R365: 流式计数——探测只要「几集」，不需要整篇正文。原来这里也
  // ps_malloc(3MB) 存全文再 parseFeed，连接卡住时（SOCKET_DEAD 实测 32~39s）
  // 3MB 一直占着，和播放的 LaneStream 槽 + 解码器缓冲挤爆 PSRAM → 解码器 OOM。
  // 现在用 ItemCountSink 边读边数 <item>，零大分配，峰值几十字节。
  // 探测不再填 items[]（前台点进订阅时 podcastFetchCore 会流式下载填好，
  // R467 后同样不占 3MB），因此也不设 itemsFeedIdx——让点进订阅照常走前台下载。
  ItemCountSink sink;

  const int bodyLen = http.getSize();
  uint32_t total = 0;
  const uint32_t limit = 4U * 1024U * 1024U;
  uint32_t lastData = millis();
  const uint32_t kIdleMs = 15000;

  while(total < limit)
  {
    // R364: 播放抢占——点播一旦发出，fileRequest/playRequest 立即置位
    // （比状态机切 CONNECTING 更早）。每读一轮就查，发现播放抢占立刻让路。
    if(podcastCountCancelled() || fullFetchIdx >= 0 || netRadioPlayPending())
    {
      http.end();
      sysLog("pod", "计数探测 R472 读循环中止 idx=%d", idx);
      return(-3);
    }
    if(bodyLen >= 0 && total >= (uint32_t)bodyLen) break;
    if((uint32_t)(millis() - lastData) > kIdleMs ||
       (!stream->available() && !stream->connected()))
    {
      http.end();
      return failCount((uint32_t)(millis() - lastData) > kIdleMs ? "IDLE_TIMEOUT" : "SOCKET_DEAD",
                       (int)(total / 1024));
    }
    if(!stream->available())
    {
      if(!stream->connected()) break;
      vTaskDelay(pdMS_TO_TICKS(20));
      continue;
    }
    char buf[512];
    const int len = stream->read((uint8_t *)buf, sizeof(buf));
    if(len <= 0)
    {
      if(!stream->connected()) break;
      vTaskDelay(pdMS_TO_TICKS(5));
      continue;
    }
    lastData = millis();
    total += (uint32_t)len;
    sink.write((uint8_t *)buf, len);
  }

  http.end();

  if(sink.count == 0 || total == 0)
  {
    return failCount(sink.count == 0 ? "NO_ITEMS" : "BODY_EMPTY", (int)(total / 1024));
  }
  sysLog("pod", "计数探测成功 idx=%d count=%d(流) 用时=%ums psram=%uKB",
         idx, sink.count, (unsigned)(millis() - _t0),
         (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
  return(sink.count);
}

static void podcastProbeTask(void *)
{
  for(;;)
  {
    vTaskDelay(pdMS_TO_TICKS(300));
    if(feedCount <= 0 || WiFi.status() != WL_CONNECTED) continue;
    // R491: 切集清堆的 10 秒窗口也算播放占用（此时 state 是 IDLE，只看
    // netRadioState() 会把探测放进来），必须在这里就挡住，别等下一集起播
    // 时才发现内部堆被 RSS 下载吃光。
    if(netRadioPlayPending()) continue;
    // While a station is being connected the link belongs to the stream: a
    // background RSS download here can make the five connect attempts fail.
    if(netRadioState() == NETRADIO_CONNECTING) continue;
    // 播放中也不做后台 RSS 下载：TLS 会话和缓冲会和正在播放的流抢内部堆
    // （实测播放 SMB 时内部堆只剩 24KB，打开文件夹都会失败）。
    if(netRadioState() == NETRADIO_PLAYING) continue;
    // R374: 前台正在整篇下载任何订阅时，探测任务完全让路。
    // 之前只挡同一个 idx，但探测别的 idx 会同时再申请 3MB body，
    // 加前台的 3MB body + items[] 552KB + 音频缓冲 → 爆 8MB PSRAM！
    if(fullFetchIdx >= 0) continue;

    int idx = -1;
    // Visible rows first, then the queue in subscription order. A feed whose
    // probe just failed waits a few seconds before its next attempt.
    for(int i = 0; i < 8 && idx < 0; i++)
    {
      const int k = probeHead[i];
      if(k >= 0 && k < feedCount && countWanted[k] && feedItems[k] == -1 &&
         (int32_t)(millis() - countRetryAt[k]) >= 0)
        idx = k;
    }
    for(int i = 0; i < feedCount && idx < 0; i++)
      if(countWanted[i] && feedItems[i] == -1 &&
         (int32_t)(millis() - countRetryAt[i]) >= 0) { idx = i; break; }
    if(idx < 0) continue;
    if(idx == fullFetchIdx) continue;

    const uint32_t gen = feedGen;
    char url[PODCAST_URL_LEN];
    if(!feeds) continue;
    strlcpy(url, feeds[idx].url, sizeof(url));
    const int n = fetchItemCount(url, idx);
    if(n == -3) continue;           // 已被整篇下载接管，不计失败
    if(gen != feedGen) continue;    // subscription list changed meanwhile

    if(n >= 0)
    {
      feedItems[idx] = n;
      countFails[idx] = 0;
      countWanted[idx] = 0;
    }
    else if(++countFails[idx] >= PODCAST_COUNT_RETRIES)
    {
      // Five failures: report the feed as unreachable instead of retrying it
      // for the rest of the uptime.
      feedItems[idx] = -2;
      countWanted[idx] = 0;
      sysLog("pod", "订阅计数放弃 idx=%d（%d 次失败）", idx, PODCAST_COUNT_RETRIES);
    }
    else
    {
      // Still unknown, retried after a short pause so it does not block the
      // other subscriptions.
      // R497: 固定 30s 改成指数退避 15s→30s→60s→120s→240s 封顶，失败越多
      // 重试越稀疏，别在切集窗口外疯狂抢堆抢网络（最多 5 次就放弃）。
      {
        uint32_t backoffMs = 15000u << (countFails[idx] > 4 ? 4 : (countFails[idx] - 1));
        if(backoffMs > 240000u) backoffMs = 240000u;
        countRetryAt[idx] = millis() + backoffMs;
      }
    }
    countSerial++;
  }
}

int podcastFeedCountFails(int idx)
{
  return((idx >= 0 && idx < feedCount) ? countFails[idx] : 0);
}

bool podcastFeedCountPending(int idx)
{
  return(idx >= 0 && idx < feedCount && countWanted[idx] != 0);
}

void podcastRequestCounts(const int *indices, int count)
{
  if(!indices || count <= 0) return;
  ensureFeedsLoaded();
  if(feedCount <= 0) return;
  if(!probeTask)
  {
    // R475: 挪到核1——WiFi/BT 协议栈与 IDLE0 在核0，播客长读别再压核0。
    // R498: 撤销 R496 的 PSRAM 栈——栈在 PSRAM 时，别的任务写 LittleFS 关 cache
    // 会连累本任务 panic（b470 首开机点收音机菜单崩溃，段102/核1，R247 同类坑）。
    // 任务栈必须留内部 RAM；只有纯数据缓冲才安全挪 PSRAM。
    xTaskCreatePinnedToCore(podcastProbeTask, "podcount", 8192, nullptr, 1,
                            &probeTask, 1);
  }
  int head = 0;
  for(int i = 0; i < 8; i++) probeHead[i] = -1;
  for(int i = 0; i < count; i++)
  {
    const int k = indices[i];
    // -2 means the probe already failed once this uptime: do not hammer it.
    if(k >= 0 && k < feedCount && feedItems[k] == -1)
    {
      countWanted[k] = 1;
      if(head < 8) probeHead[head++] = (int8_t)k;
    }
  }
}

// Entering 网络播放 queues every subscription: by the time 播客 is opened the
// visible rows usually already show their count instead of 读取中….
void podcastRequestAllCounts()
{
  ensureFeedsLoaded();
  if(feedCount <= 0) return;
  if(!probeTask)
  {
    // R475: 挪到核1——WiFi/BT 协议栈与 IDLE0 在核0，播客长读别再压核0。
    // R498: 撤销 R496 的 PSRAM 栈——栈在 PSRAM 时，别的任务写 LittleFS 关 cache
    // 会连累本任务 panic（b470 首开机点收音机菜单崩溃，段102/核1，R247 同类坑）。
    // 任务栈必须留内部 RAM；只有纯数据缓冲才安全挪 PSRAM。
    xTaskCreatePinnedToCore(podcastProbeTask, "podcount", 8192, nullptr, 1,
                            &probeTask, 1);
  }
  for(int i = 0; i < feedCount; i++)
    if(feedItems[i] == -1) countWanted[i] = 1;
}

// R260: -2 表示探测重试 3 次后放弃（旧代码要到重启才重来）。连接开关状态
// 变了（导入新补丁/打开开关）之后，把 -2 的订阅恢复成 -1 重新排队，
// 不必重启板子。
void podcastRetryFailedCounts()
{
  ensureFeedsLoaded();
  if(feedCount <= 0) return;
  bool any = false;
  for(int i = 0; i < feedCount; i++)
  {
    if(feedItems[i] != -2) continue;
    feedItems[i] = -1;
    countFails[i] = 0;
    countRetryAt[i] = 0;
    countWanted[i] = 1;
    any = true;
  }
  if(!any) return;
  if(!probeTask)
  {
    // R475: 挪到核1——WiFi/BT 协议栈与 IDLE0 在核0，播客长读别再压核0。
    // R498: 撤销 R496 的 PSRAM 栈——栈在 PSRAM 时，别的任务写 LittleFS 关 cache
    // 会连累本任务 panic（b470 首开机点收音机菜单崩溃，段102/核1，R247 同类坑）。
    // 任务栈必须留内部 RAM；只有纯数据缓冲才安全挪 PSRAM。
    xTaskCreatePinnedToCore(podcastProbeTask, "podcount", 8192, nullptr, 1,
                            &probeTask, 1);
  }
  countSerial++;
}

uint32_t podcastCountSerial()
{
  return(countSerial.load());
}

// R224：在 [start,end) 内找子串，避免 String::substring 造内部堆副本。
static const char *findInRange(const char *start, const char *end, const char *needle)
{
  const size_t nl = strlen(needle);
  if(nl > (size_t)(end - start)) return(nullptr);
  for(const char *p = start; p + nl <= end; p++)
    if(!memcmp(p, needle, nl)) return(p);
  return(nullptr);
}

// R224：时长解析的指针版，"164" 或 "01:02:03"。
static uint32_t parseDurationRaw(const char *s, size_t n)
{
  uint32_t total = 0;
  size_t start = 0;
  for(size_t i = 0; i <= n; i++)
  {
    if(i == n || s[i] == ':')
    {
      uint32_t v = 0;
      for(size_t j = start; j < i; j++)
        if(s[j] >= '0' && s[j] <= '9') v = v * 10 + (uint32_t)(s[j] - '0');
      total = total * 60 + v;
      start = i + 1;
    }
  }
  return(total);
}

// R467: 解析单个 <item>...</item>（a 指向 "<item>"，b 指向 "</item>" 的 '<'），
// 写入 items[n]。从原 parseFeed 循环体原样抽出，只把 continue 换成 return false。
static bool parseOneItem(const char *a, const char *b, int n)
{
  // R224：全部在 [a,b) 上做指针扫描，直接拷进 PSRAM 表项，
  // 不造内部堆 String chunk（带 description 可 >4KB，99 条几百次 realloc）。
  #define FIND_TAG(FROM, TAG) findInRange((FROM), b, (TAG))
  const char *t0 = FIND_TAG(a, "<title>");
  if(!t0) return false;
  const char *t1 = FIND_TAG(t0 + 7, "</title>");
  if(!t1) return false;
  const char *tp = t0 + 7;
  size_t tn = (size_t)(t1 - tp);
  if(tn >= 9 && !memcmp(tp, "<![CDATA[", 9))
  {
    tp += 9; tn -= 9;
    if(tn >= 3 && !memcmp(tp + tn - 3, "]]>", 3)) tn -= 3;
  }
  while(tn && (*tp == ' ' || *tp == '\t' || *tp == '\r' || *tp == '\n')) { tp++; tn--; }
  while(tn && (tp[tn-1] == ' ' || tp[tn-1] == '\t' || tp[tn-1] == '\r' || tp[tn-1] == '\n')) tn--;
  if(!tn) return false;

  const char *e0 = FIND_TAG(a, "enclosure");
  if(!e0) return false;
  const char *u0 = FIND_TAG(e0, "url=\"");
  if(!u0) return false;
  u0 += 5;
  const char *u1 = (const char *)memchr(u0, '"', (size_t)(b - u0));
  if(!u1 || (size_t)(u1 - u0) < 4 || memcmp(u0, "http", 4)) return false;

  uint32_t dur = 0;
  const char *d0 = FIND_TAG(a, "itunes:duration>");
  if(d0)
  {
    d0 += 17;
    const char *d1 = (const char *)memchr(d0, '<', (size_t)(b - d0));
    if(d1 && d1 > d0) dur = parseDurationRaw(d0, (size_t)(d1 - d0));
  }

  PodItem &it = items[n];
  size_t k = tn < sizeof(it.title) - 1 ? tn : sizeof(it.title) - 1;
  memcpy(it.title, tp, k); it.title[k] = 0;
  k = (size_t)(u1 - u0);
  if(k > sizeof(it.url) - 1) k = sizeof(it.url) - 1;
  memcpy(it.url, u0, k); it.url[k] = 0;
  it.dur = dur > 65535 ? 65535 : (uint16_t)dur;
  #undef FIND_TAG
  return true;
}

// R467: 流式解析 Sink——http.writeToStream() 每收到一块就回调 write()，
// 这里只留一个固定 64KB PSRAM 滑窗，凑齐完整 <item>...</item> 就立刻解析
// 进 items[] 并丢弃该条文本。峰值跟单条 item 大小有关、跟整篇 RSS 长度无关，
// 彻底不再申请 3MB 连续 PSRAM（实测 8MB 里只剩 1.3~2.2KB 时必失败）。
// chunked 解码由 HTTPClient::writeToStream 负责，回调里拿到的已是干净正文。
class PodStreamParseSink : public Stream
{
public:
  static const size_t WIN_CAP = 64U * 1024U;

  PodStreamParseSink() : win((char *)ps_malloc(WIN_CAP + 1)) {}
  ~PodStreamParseSink() { free(win); }

  bool ok() const { return(win != nullptr); }

  size_t write(uint8_t c) override { return(write(&c, 1)); }
  size_t write(const uint8_t *data, size_t n) override
  {
    if(!win) { total += n; return(n); }
    size_t pos = 0;
    while(pos < n)
    {
      // 滑窗将满：先消化完整条目；仍满说明当前单条 item 超长，进显式
      // 跳过模式——只等它的 </item>，结束后后续条目照常解析（不误伤）。
      if(wlen >= WIN_CAP - 1)
      {
        drain();
        if(wlen >= WIN_CAP - 1 && !skipping)
        {
          const size_t keep = 6;   // "</item>" 尾 6 字节，承接跨块
          memmove(win, win + wlen - keep, keep);
          wlen = keep;
          skipping = true;
          overflow = true;
        }
      }
      size_t take = WIN_CAP - wlen;   // 留 1 字节给 NUL
      if(take > n - pos) take = n - pos;
      memcpy(win + wlen, data + pos, take);
      wlen += take;
      pos += take;
      win[wlen] = '\0';
      drain();
    }
    total += n;
    // R475: 同 ItemCountSink——writeToStream 的 delay(0) 不让给 IDLE0，
    // 核0 podfetch 流式读几百 KB RSS 时不真让出 → task watchdog。
    // 每 16KB 主动让出一拍（真阻塞），IDLE0 得以喂狗；几百 KB 只让出几十次，
    // 额外耗时可忽略。
    yieldBudget += n;
    if(yieldBudget >= (16U * 1024U)) { yieldBudget = 0; vTaskDelay(1); }
    return(n);
  }
  int available() override { return(0); }
  int read() override { return(-1); }
  int peek() override { return(-1); }
  void flush() override {}

  int    n = 0;          // 已解析条目数（局部计数，成功才 commit 全局 count）
  size_t total = 0;      // 收到的总字节数（代替旧 sink.len 做截断判定）
  bool   overflow = false;   // 有超长 item 被跳过

private:
  void drain()
  {
    while(wlen > 0)
    {
      if(skipping)
      {
        // 跳过模式：只找超长条目的结束标签，找到就回到正常解析
        const char *end = strstr(win, "</item>");
        if(!end)
        {
          const size_t keep = 6;
          if(wlen > keep)
          {
            memmove(win, win + wlen - keep, keep);
            wlen = keep;
            win[wlen] = '\0';
          }
          return;
        }
        const size_t rem = wlen - (size_t)(end + 7 - win);
        memmove(win, end + 7, rem);
        wlen = rem;
        win[wlen] = '\0';
        skipping = false;
        continue;
      }
      char *a = strstr(win, "<item>");
      if(!a)
      {
        // 没有起始标签：只留末尾 5 字节，承接跨块的 "<item>"
        const size_t keep = 5;
        if(wlen > keep)
        {
          memmove(win, win + wlen - keep, keep);
          wlen = keep;
          win[wlen] = '\0';
        }
        return;
      }
      char *b = strstr(a + 6, "</item>");
      if(!b) return;   // 这条还没收全，等下一块
      if(n < PODCAST_MAX_ITEMS && parseOneItem(a, b, n)) ++n;
      const size_t consumed = (size_t)(b + 7 - win);
      const size_t rem = wlen - consumed;
      memmove(win, b + 7, rem);
      wlen = rem;
      win[wlen] = '\0';
    }
  }

  char  *win;
  size_t wlen = 0;
  bool   skipping = false;   // 超长条目跳过模式：只等 </item>，不误伤后续条目
  size_t yieldBudget = 0;    // R475: 每 16KB 真让出一拍，喂饱 IDLE0
};

// R683: 空闲归还 1200 条集列表（约 552KB PSRAM）。只在没有后台下载写 items
// 时释放；下次进入订阅会重新下载（原本就是 RAM-only、每次进入重下）。
bool podcastReleaseItems()
{
  if(!items) return(false);
  // 后台下载进行中或结果还没被主循环取走（2/3）都不释放，防止与结果消费竞争。
  if(podFetchState.load() != 0) return(false);
  htFree(items);
  items = nullptr;
  count = 0;
  itemsFeedIdx = -1;
  return(true);
}

bool podcastInit()
{
  // R472: 早点建好播客网络互斥量，避免两个任务首次同时创建。
  if(!s_podNetMutex) s_podNetMutex = xSemaphoreCreateMutex();
  g_podCountCancel.store(false);
  // R682: 订阅表(41KB PSRAM)不在开机分配/读取，延迟到 ensureFeedsLoaded()。
  s_feedsLoaded = false;
  feedIdx = -1;
  count = 0;
  feedUrl[0] = 0;
  for(int i = 0; i < PODCAST_MAX_FEEDS; i++)
  {
    feedItems[i] = -1;
    countWanted[i] = 0;
    countFails[i] = 0;
    countRetryAt[i] = 0;
  }
  return(feeds != nullptr && feedIdx >= 0);
}

// R467: 订阅正文不再整篇进 PSRAM——改由 http.writeToStream() 边收边解析。
// 旧的 3MB 定长缓冲在播放中根本分配不出来（8MB 被音频环/items[]/并发槽/TLS
// 占掉，空闲常只剩 1.3~2.2MB），点进订阅必弹「播客读取失败：检查网络」。

// 下载 + 解析一个订阅。url/idx 由调用方快照，避免后台任务跑到一半订阅
// 被界面切走时写错表项。
static bool podcastFetchCore(const char *url, int idx)
{
  if(!ensureItems())
  {
    sysLog("pod", "订阅 items 分配失败");
    return(false);
  }
  HTTPClient http;
  // 必须用 URL 版 begin()：它会按 https:// 自动选 NetworkClientSecure
  // （证书设为 insecure）。原来传的是普通 WiFiClient，https 的 RSS 连 TLS
  // 握手都没有，GET 不会返回 200，列表也就一直刷不出来。
  // R255: 直连 → 连接 → 直连，全失败才算失败
  http.setTimeout(15000);
  int code = NetStream::httpGet(http, url);
  if(code != 200)
  {
    Serial.printf("[podcast] HTTP %d\n", code);
    sysLog("pod", "订阅拉取失败 HTTP %d", code);
    http.end();
    return(false);
  }
  // gzip 是压缩字节，流式解析会数出 0 条；明确报失败而不是显示空列表
  // （与 fetchItemCount 同一口径）。
  if(http.header("Content-Encoding").indexOf("gzip") >= 0)
  {
    sysLog("pod", "订阅拉取失败 GZIP");
    http.end();
    return(false);
  }
  // R467: 流式解析——64KB 滑窗，零 3MB 分配。writeToStream 同时负责
  // chunked 解码，回调拿到的已是干净正文；边收边把整条 item 填进 items[]。
  const int announced = http.getSize();
  PodStreamParseSink sink;
  if(!sink.ok())
  {
    sysLog("pod", "订阅流式窗口分配失败 64KB");
    http.end();
    return(false);
  }
  http.writeToStream(&sink);
  http.end();

  if(sink.overflow)
    sysLog("pod", "订阅含超长条目已跳过");
  else if(announced > 0 && (int)sink.total < announced)
  {
    // A small feed must arrive completely, otherwise the list would silently
    // lose episodes.
    sysLog("pod", "订阅下载超时 %u/%u", (unsigned)sink.total, (unsigned)announced);
    return(false);
  }
  if(sink.total == 0 || sink.n <= 0)
  {
    sysLog("pod", sink.total == 0 ? "订阅正文为空" : "订阅无有效条目");
    return(false);
  }

  // 成功才 commit，失败不覆盖已有列表。
  count = sink.n;
  // RAM only: the list is downloaded again the next time this subscription is
  // opened (or after a reboot), so nothing has to be written to flash.
  if(idx >= 0 && idx < feedCount)
  {
    feedItems[idx] = count;
    countWanted[idx] = 0;
    countFails[idx] = 0;
    countRetryAt[idx] = 0;
  }
  countSerial++;
  Serial.printf("[podcast] %d items from %s\n", count, url);
  return(true);
}

//
// 后台拉订阅：512 KB 的订阅在主循环里同步下载 + 解析要卡 6 秒（日志实测
// 5998 ms），界面连旋钮都不响应。改成后台任务下载解析，界面照常画、照常
// 转；完成后由 netPlayPodcastTick() 取结果再进列表。
//（R647 审查修复 M15：此块前移到 podcastFetch 之前，让兜底版能检查后台状态。）
//
// R683: podFetchState 提前声明（podcastReleaseItems 在下面用它判断后台下载中）
static char podFetchUrl[256];
static int podFetchIdx = -1;

// 阻塞版：界面兜底用（后台任务建不出来时才走）。
bool podcastFetch()
{
  if(WiFi.status() != WL_CONNECTED) return(false);
  // R647 审查修复（M15）：后台 podfetch 任务正在下载（podFetchState==1，持
  // 有 s_podNetMutex）时，兜底版绝不能再进下面 PodNetGuard 的 portMAX_DELAY
  // 无限等锁——后台下载超时 15s×多段重试可达数十秒，主循环（旋钮/按键/UI）
  // 会全程冻结。已在后台下载时直接失败返回，调用方提示稍候。
  if(podFetchState.load() == 1) return(false);
  ensureFeedsLoaded();
  if(!feeds || feedIdx < 0 || feedIdx >= feedCount) return(false);
  strlcpy(feedUrl, feeds[feedIdx].url, sizeof(feedUrl));
  // R472: 先下中止令，再等后台探测释放网络锁；前台拿锁期间独占 DNS/TLS。
  countWanted[feedIdx] = 0;
  g_podCountCancel.store(true);
  fullFetchIdx = feedIdx;
  PodNetGuard netGuard;
  const bool ok = podcastFetchCore(feedUrl, feedIdx);
  fullFetchIdx = -1;
  g_podCountCancel.store(false);
  return(ok);
}

static void podFetchWorker(void *)
{
  // R472: podcastFetchStart() 已下中止令；这里等后台探测释放锁后独占网络。
  podNetLock();
  const bool ok = podcastFetchCore(podFetchUrl, podFetchIdx);
  fullFetchIdx = -1;
  g_podCountCancel.store(false);
  podNetUnlock();
  podFetchState.store(ok ? 2 : 3);
  vTaskDelete(nullptr);
}

bool podcastFetchStart()
{
  if(podFetchState.load() == 1) return(false);
  if(WiFi.status() != WL_CONNECTED) return(false);
  ensureFeedsLoaded();
  if(!feeds || feedIdx < 0 || feedIdx >= feedCount) return(false);
  strlcpy(feedUrl, feeds[feedIdx].url, sizeof(feedUrl));
  strlcpy(podFetchUrl, feedUrl, sizeof(podFetchUrl));
  podFetchIdx = feedIdx;
  // R290: 一开始就清掉这个订阅的计数请求并标记整篇下载中，
  // 后台探测任务看到后不会再为同一个 RSS 另建一条连接。
  // R472: 同时下中止令；哪怕后台已经开始某次探测，也会在分段/读循环处退出。
  countWanted[feedIdx] = 0;
  g_podCountCancel.store(true);
  fullFetchIdx = feedIdx;
  podFetchState.store(1);
  // R475: 挪到核1，避开核0 的 WiFi/BT 协议栈，杜绝 IDLE0 饿死看门狗。
  if(xTaskCreatePinnedToCore(podFetchWorker, "podfetch", 16384, nullptr, 1,
                             nullptr, 1) != pdPASS)
  {
    fullFetchIdx = -1;
    g_podCountCancel.store(false);
    podFetchState.store(0);
    return(false);
  }
  return(true);
}

bool podcastFetchBusy()
{
  return(podFetchState.load() == 1);
}

// 取一次结果：0 还没有 1 成功 2 失败（取走即清零）。
int podcastFetchTake()
{
  const int s = podFetchState.load();
  if(s != 2 && s != 3) return(0);
  podFetchState.store(0);
  return(s == 2 ? 1 : 2);
}

int podcastCount()
{
  return(count);
}

const char *podcastTitle(int idx)
{
  return((idx >= 0 && idx < count) ? items[idx].title : "");
}

const char *podcastItemUrl(int idx)
{
  return((idx >= 0 && idx < count) ? items[idx].url : "");
}

uint16_t podcastDuration(int idx)
{
  return((idx >= 0 && idx < count) ? items[idx].dur : 0);
}

const char *podcastFeedUrl()
{
  ensureFeedsLoaded();
  return(feedUrl);
}

//
// Playback queue: one item at a time, stepped by the knob like the Subsonic
// playlist. A finished episode continues with the next entry of the feed; the
// last one stops instead of wrapping (a feed is newest-first, wrapping back to
// the newest episode would be surprising).
//
static int playingItem = -1;
static int playingFeed = -1;

int podcastPlaying()
{
  return(playingItem);
}

int podcastPlayingFeed()
{
  return(playingFeed);
}

bool podcastPlayItem(int idx)
{
  if(idx < 0 || idx >= count) return(false);
  const char *u = items[idx].url;
  if(!u[0]) return(false);
  // reportFail = true: a broken episode raises the 播放失败 sheet instead of
  // being skipped (播客 keeps the old rule; only local protocols auto-skip).
  netRadioPlayUrl(u, nullptr, nullptr, items[idx].title, 0, true,
                  NETRADIO_OWNER_PODCAST);
  listFinished = false;              // R235：点新集，收掉上一条的"播放完成"
  sysLog("pod", "已请求 %d/%d", idx, count);
  playingItem = idx;
  playingFeed = feedIdx;
  return(true);
}

void podcastSkip(int step)
{
  if(!step || playingItem < 0) return;
  // step 可大于 1：网络播放里快转时按加速增量跳集（R82），边界夹紧。
  int next = playingItem + step;
  if(next < 0) next = 0;
  if(next >= count) next = count - 1;
  if(next == playingItem) return;
  if(!podcastPlayItem(next))
    Serial.printf("[podcast] skip to %d failed\n", next);
}

void podcastTick()
{
  if(!netRadioTakeTrackEndedFor(NETRADIO_OWNER_PODCAST)) return;
  if(playingItem < 0) return;
  if(playingFeed != feedIdx)
  {
    // The visible list moved to another subscription while this episode
    // played: its index means nothing in the new list.
    podcastResetPlaying();
    return;
  }
  // R234：播完自动切集要跟随该订阅的章节排序方向，和界面上「看到的下一条」
  // 保持一致：正序往数组 +1 走（屏幕往下），倒序往数组 -1 走（屏幕往下，
  // 数组索引反而减小）。终点也按方向判定——正序到数组末尾、倒序到数组开头，
  // 两种都是屏幕最底那条，才停在「未在播放」。
  const bool desc = podcastFeedIsDesc(playingFeed);
  const int dir = desc ? -1 : 1;
  sysLog("pod", "EOF item=%d count=%d feed=%d/%d dir=%d",
         playingItem, count, playingFeed, feedIdx, dir);
  // R240：沿屏幕方向找「下面还有的下一条」——只要屏幕没到最底就一定要接着
  // 播。正序 dir=+1 数组索引递增，倒序 dir=-1 数组索引递减（屏幕往下走），
  // 两者都用「越界 = 到屏幕最底」判定，不到底就绝不停止播放。
  // 遇到空 URL 的条目跳过继续往下找，而不是停播（用户："只要下面还有一个
  // 就一定要跳到下一个"）。
  int next = -1;
  for(int cand = playingItem + dir;
      cand >= 0 && cand < count;
      cand += dir)
  {
    if(items[cand].url[0])
    {
      next = cand;
      break;
    }
  }
  if(next < 0)
  {
    // 屏幕最底那条播完——不循环、停在播放窗口，显示"本链接已完结"。
    netRadioNextPrepareEnd();          // R240：收掉可能残留的准备中状态
    playingItem = -1;
    listFinished = true;
    Serial.println("[podcast] end of list");
    sysLog("pod", "列表结束 已完结");
    return;
  }
  // R240：切下一集前进入「准备中」状态，UI 在集数行显示。屏幕序号按方向算：
  // 正序 = next，倒序 = count-1-next（与 Menu.cpp:podcastEpisodeRowKind 同口径）。
  const int screenNext = desc ? (count - 1 - next) : next;
  netRadioNextPrepareBegin(screenNext);
  sysLog("pod", "切下一集 %d/%d", next, count);
  podcastPlayItem(next);
}

void podcastResetPlaying()
{
  playingItem = -1;
  playingFeed = -1;
  listFinished = false;              // R235：别的源接管，收掉播客完结文案
}

bool podcastListFinished()
{
  return(listFinished);
}

//
// 订阅 (groups). The selected feed's episodes are the only list in RAM, so the
// auto-advance above is tied to the feed that started playback.
//
int podcastFeedCount()
{
  ensureFeedsLoaded();
  return(feedCount);
}

const char *podcastFeedName(int idx)
{
  ensureFeedsLoaded();
  return((feeds && idx >= 0 && idx < feedCount) ? feeds[idx].name : "");
}

int podcastFeedItemCount(int idx)
{
  ensureFeedsLoaded();
  return((idx >= 0 && idx < feedCount) ? feedItems[idx] : -1);
}

int podcastFeedIndex()
{
  ensureFeedsLoaded();
  return(feedIdx);
}

bool podcastFeedIsDesc(int idx)
{
  return((idx >= 0 && idx < PODCAST_MAX_FEEDS) ? feedDesc[idx] : false);
}

void podcastFeedSetDesc(int idx, bool desc)
{
  if(idx >= 0 && idx < PODCAST_MAX_FEEDS) feedDesc[idx] = desc;
}

bool podcastSelectFeed(int idx)
{
  ensureFeedsLoaded();
  if(!feeds || idx < 0 || idx >= feedCount) return(false);
  if(idx == feedIdx) return(count > 0);
  // R365 起探测任务只数集数、不再填 items[]，itemsFeedIdx 也不再被赋值，
  // 因此 itemsReady 恒为 false——点进订阅照常走前台流式下载（R467 零 3MB）。
  // 保留这段判断只为兼容旧缓存路径，不给现在的流程添分支。
  bool itemsReady = (itemsFeedIdx == idx);
  // Browsing another group replaces the item array; stop the old episode's
  // auto-advance instead of letting it jump into the new list.
  if(playingItem >= 0 && playingFeed != idx) podcastResetPlaying();
  feedIdx = idx;
  strlcpy(feedUrl, feeds[idx].url, sizeof(feedUrl));
  if(itemsReady)
  {
    // 兼容旧缓存路径：仅当 itemsFeedIdx 真被赋过值时才跳过下载（当前恒不走）
    return(count > 0);
  }
  count = 0;              // nothing cached: the caller fetches this feed
  return(false);
}

// Replace the subscription list from the web page ("组名,URL" per line).
bool podcastSetFeedText(const char *text)
{
  if(!text) return(false);
  if(!ensureFeedsLoaded()) return(false);

  // 原来这是栈上 41 KB 的数组，主循环任务栈只有 8 KB，一导入就栈溢出复位。
  PodFeed *tmp = (PodFeed *)ps_malloc(sizeof(PodFeed) * PODCAST_MAX_FEEDS);
  if(!tmp) return(false);     // R220：PSRAM-only，不回退内部堆
  int n = 0;
  bool tooMany = false;
  // R221：指针扫描 + 栈行缓冲，解析零堆分配（text 本体是调用方已有的
  // String，不动它）。
  const char *pp = text;
  const char *tail = pp + strlen(text);
  char lbuf[300];
  while(pp < tail)
  {
    const char *nl = (const char *)memchr(pp, '\n', (size_t)(tail - pp));
    size_t len = nl ? (size_t)(nl - pp) : (size_t)(tail - pp);
    if(len >= sizeof(lbuf)) len = sizeof(lbuf) - 1;
    memcpy(lbuf, pp, len); lbuf[len] = 0;
    pp = nl ? nl + 1 : tail;
    char *s = lbuf;
    while(*s == ' ' || *s == '\t' || *s == '\r') s++;
    if(!*s || *s == '#') continue;
    char *comma = strchr(s, ',');
    const char *name = (comma > s) ? s : "播客";
    char *url = (comma > s) ? comma + 1 : s;
    if(comma > s) *comma = 0;
    while(*url == ' ' || *url == '\t' || *url == '\r') url++;
    // 去掉 name/url 尾部空白（行尾 \r 等）
    char *ne = s + strlen(s);
    while(ne > s && (ne[-1] == ' ' || ne[-1] == '\t' || ne[-1] == '\r')) *--ne = 0;
    char *ue = url + strlen(url);
    while(ue > url && (ue[-1] == ' ' || ue[-1] == '\t' || ue[-1] == '\r')) *--ue = 0;
    if(!*name || strncmp(url, "http", 4)) continue;
    if(strlen(url) >= PODCAST_URL_LEN) continue;   // would be truncated
    if(n >= PODCAST_MAX_FEEDS) { tooMany = true; break; }
    strlcpy(tmp[n].name, name, sizeof(tmp[n].name));
    strlcpy(tmp[n].url, url, sizeof(tmp[n].url));
    n++;
  }
  if(tooMany || n <= 0) { free(tmp); return(false); }

  // The item array is replaced below: nothing from the old list may keep
  // auto-advancing.
  podcastResetPlaying();
  feedGen++;                // discard a probe that is downloading right now
  feedCount = n;
  memcpy(feeds, tmp, sizeof(PodFeed) * n);
  free(tmp);
  saveFeeds();
  // Keep the legacy single-feed key in step with the first subscription, so an
  // older firmware still gets a usable address.
  netRadioSetPodcastUrl(feeds[0].url);
  feedIdx = 0;
  strlcpy(feedUrl, feeds[0].url, sizeof(feedUrl));
  count = 0;
  // The URLs changed: the old in-RAM counts no longer describe these feeds.
  for(int i = 0; i < PODCAST_MAX_FEEDS; i++)
  {
    feedItems[i] = -1;
    countWanted[i] = 0;
    countFails[i] = 0;
    countRetryAt[i] = 0;
  }
  return(true);
}

bool podcastFeedTextTo(char **out, size_t *len)
{
  ensureFeedsLoaded();
  if(!feeds) { *out = nullptr; *len = 0; return(false); }
  size_t need = 1;
  for(int i = 0; i < feedCount; i++)
    need += strlen(feeds[i].name) + 1 + strlen(feeds[i].url) + 1;
  char *p = (char *)heap_caps_malloc(need, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if(!p) { *out = nullptr; *len = 0; return(false); }
  char *q = p;
  for(int i = 0; i < feedCount; i++)
  {
    size_t n = strlen(feeds[i].name); memcpy(q, feeds[i].name, n); q += n; *q++ = ',';
    n = strlen(feeds[i].url); memcpy(q, feeds[i].url, n); q += n; *q++ = '\n';
  }
  *q = 0;
  *out = p; *len = (size_t)(q - p);
  return(true);
}

String podcastFeedText()
{
  char *p = nullptr; size_t n = 0;
  if(!podcastFeedTextTo(&p, &n)) return(String(""));
  String out(p, n);
  free(p);
  return(out);
}
