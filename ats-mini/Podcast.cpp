#include "Common.h"
#include <LittleFS.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <atomic>
#include <esp_heap_caps.h>
#include "Podcast.h"
#include "NetRadio.h"
#include "SysLog.h"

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
// 订阅表原来占内部 SRAM 41 KB，正好把音频库的缓冲余量吃掉。改为开机时
// 一次性放进 PSRAM，慢一点但内部堆全留给 WiFi 和播放。
static PodFeed *feeds = nullptr;
static bool ensureFeeds()
{
  if(feeds) return(true);
  feeds = (PodFeed *)ps_malloc(sizeof(PodFeed) * PODCAST_MAX_FEEDS);
  return(feeds != nullptr);   // R220：PSRAM 放不下就失败，绝不占用内部堆
}
static int feedCount = 0;
static int feedIdx = -1;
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
// Rows the group list is showing right now: the probe does these first, so the
// page on screen fills in before the rest of the list.
static volatile int8_t probeHead[8] = { -1, -1, -1, -1, -1, -1, -1, -1 };
static volatile uint32_t feedGen = 0;
static std::atomic<uint32_t> countSerial{0};
static TaskHandle_t probeTask = nullptr;

static bool ensureItems()
{
  if(items) return(true);
  // 200 entries * ~460 B: keep them in PSRAM so the internal heap stays free
  // for WiFi and the audio path. R220（阿龙长期规矩）：删掉内部堆回退，
  // PSRAM 放不下宁可加载失败，绝不切碎片内部堆。
  items = (PodItem *)ps_malloc(sizeof(PodItem) * PODCAST_MAX_ITEMS);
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

//
// Episode-count probe: the 播客 group list only shows "多少集" for the rows on
// screen, and a count can only come from downloading that feed once. A small
// background task does it one subscription at a time and keeps just the count.
//
static int fetchItemCount(const char *url)
{
  HTTPClient http;
  http.setTimeout(10000);
  // One-shot request. Without "Connection: close" a keep-alive server leaves
  // the socket open after the body, and the read loop below would then wait on
  // it forever — with one probe at a time that stalls every later count.
  http.setReuse(false);
  http.begin(url);
  const int code = http.GET();
  if(code != 200)
  {
    http.end();
    return(-1);
  }
  WiFiClient *stream = http.getStreamPtr();
  if(!stream)
  {
    http.end();
    return(-1);
  }
  // gzip would be counted as zero items; report failure instead of "0集".
  if(http.header("Content-Encoding").indexOf("gzip") >= 0)
  {
    http.end();
    return(-1);
  }

  const int bodyLen = http.getSize();          // -1 when chunked / unknown
  int count = 0;
  uint32_t total = 0;
  char tail[8];
  int tailLen = 0;
  const uint32_t limit = 4U * 1024U * 1024U;   // give up on runaway feeds
  const uint32_t started = millis();
  uint32_t lastData = started;

  while(total < limit)
  {
    // Content-Length known: stop exactly at the end of the body (0 = empty).
    if(bodyLen >= 0 && total >= (uint32_t)bodyLen) break;
    // A slow or half-closed connection must not block the whole queue: 8 s
    // without a byte (or 30 s in total) fails this probe, the next one runs.
    if((uint32_t)(millis() - started) > 30000 ||
       (uint32_t)(millis() - lastData) > 8000)
    {
      http.end();
      return(-1);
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

    // Count "<item>" across the chunk boundary: the last 5 bytes are carried
    // over, so a tag split between two reads is still found once.
    char scan[sizeof(buf) + 5];
    memcpy(scan, tail, tailLen);
    memcpy(scan + tailLen, buf, len);
    const int scanLen = tailLen + len;
    for(int i = 0; i + 6 <= scanLen; i++)
      if(scan[i] == '<' && memcmp(scan + i, "<item>", 6) == 0) count++;

    tailLen = scanLen < 5 ? scanLen : 5;
    memcpy(tail, scan + scanLen - tailLen, tailLen);
  }
  http.end();
  return(count);
}

static void podcastProbeTask(void *)
{
  for(;;)
  {
    vTaskDelay(pdMS_TO_TICKS(300));
    if(feedCount <= 0 || WiFi.status() != WL_CONNECTED) continue;
    // While a station is being connected the link belongs to the stream: a
    // background RSS download here can make the five connect attempts fail.
    if(netRadioState() == NETRADIO_CONNECTING) continue;
    // 播放中也不做后台 RSS 下载：TLS 会话和缓冲会和正在播放的流抢内部堆
    // （实测播放 SMB 时内部堆只剩 24KB，打开文件夹都会失败）。
    if(netRadioState() == NETRADIO_PLAYING) continue;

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

    const uint32_t gen = feedGen;
    char url[PODCAST_URL_LEN];
    if(!feeds) continue;
    strlcpy(url, feeds[idx].url, sizeof(url));
    const int n = fetchItemCount(url);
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
    }
    else
    {
      // Still unknown, retried after a short pause so it does not block the
      // other subscriptions.
      countRetryAt[idx] = millis() + 5000;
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
  if(!indices || count <= 0 || feedCount <= 0) return;
  if(!probeTask)
    xTaskCreatePinnedToCore(podcastProbeTask, "podcount", 8192, nullptr, 1,
                            &probeTask, 0);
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
  if(feedCount <= 0) return;
  if(!probeTask)
    xTaskCreatePinnedToCore(podcastProbeTask, "podcount", 8192, nullptr, 1,
                            &probeTask, 0);
  for(int i = 0; i < feedCount; i++)
    if(feedItems[i] == -1) countWanted[i] = 1;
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

// body 指向 PSRAM 里的定长缓冲（NUL 结尾），len 是已收到的字节数。
static bool parseFeed(const char *body, size_t len)
{
  if(!body || len == 0) return(false);
  if(!ensureItems()) return(false);

  // Parse into the array with a local counter and commit only at the end: a
  // refresh that fails (server error, empty feed) must not wipe the list that
  // is already loaded, otherwise the pane would go blank.
  int n = 0;
  const char *pos = body;
  while(n < PODCAST_MAX_ITEMS && (size_t)(pos - body) < len)
  {
    const char *a = strstr(pos, "<item>");
    if(!a) break;
    const char *b = strstr(a, "</item>");
    if(!b) break;
    pos = b + 7;

    // R224：正文已在 PSRAM，原先每条 item 再造一个内部堆 String chunk
    // （带 description 可 >4KB）+ 多次 substring，99 条就是几百次 realloc。
    // 现在全部在 [a,b) 上做指针扫描，直接拷进 PSRAM 表项。
    #define FIND_TAG(FROM, TAG) findInRange((FROM), b, (TAG))
    const char *t0 = FIND_TAG(a, "<title>");
    if(!t0) continue;
    const char *t1 = FIND_TAG(t0 + 7, "</title>");
    if(!t1) continue;
    const char *tp = t0 + 7;
    size_t tn = (size_t)(t1 - tp);
    if(tn >= 9 && !memcmp(tp, "<![CDATA[", 9))
    {
      tp += 9; tn -= 9;
      if(tn >= 3 && !memcmp(tp + tn - 3, "]]>", 3)) tn -= 3;
    }
    while(tn && (*tp == ' ' || *tp == '\t' || *tp == '\r' || *tp == '\n')) { tp++; tn--; }
    while(tn && (tp[tn-1] == ' ' || tp[tn-1] == '\t' || tp[tn-1] == '\r' || tp[tn-1] == '\n')) tn--;
    if(!tn) continue;

    const char *e0 = FIND_TAG(a, "enclosure");
    if(!e0) continue;
    const char *u0 = FIND_TAG(e0, "url=\"");
    if(!u0) continue;
    u0 += 5;
    const char *u1 = (const char *)memchr(u0, '"', (size_t)(b - u0));
    if(!u1 || (size_t)(u1 - u0) < 4 || memcmp(u0, "http", 4)) continue;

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
    n++;
    #undef FIND_TAG
  }
  if(n <= 0) return(false);
  count = n;
  return(true);
}

bool podcastInit()
{
  ensureFeeds();
  loadFeeds();
  feedIdx = (feedCount > 0) ? 0 : -1;
  count = 0;
  for(int i = 0; i < PODCAST_MAX_FEEDS; i++)
  {
    feedItems[i] = -1;
    countWanted[i] = 0;
    countFails[i] = 0;
    countRetryAt[i] = 0;
  }
  if(feedIdx >= 0)
    strlcpy(feedUrl, feeds[feedIdx].url, sizeof(feedUrl));
  // Episode lists are no longer cached in flash: free the files older builds
  // left behind, then download again on the first click.
  removePodcastCaches();
  return(feedIdx >= 0);
}

// 订阅正文上限：几 MB 的 RSS 也够放前几十集。正文一次性放 PSRAM 定长缓冲，
// 不再用 String 在内部堆里按 128 字节整块 realloc（几百 KB 的订阅实测会
// 反复搬家并把界面任务堵上几秒）。
#define PODCAST_BODY_CAP (512 * 1024)

// 定长接收体：收满 cap 后停止累积并置 overflow，解析用已读到的部分。
class PodBodySink : public Stream
{
public:
  PodBodySink(char *buf, size_t cap) : buf(buf), cap(cap) {}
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

// 下载 + 解析一个订阅。url/idx 由调用方快照，避免后台任务跑到一半订阅
// 被界面切走时写错表项。
static bool podcastFetchCore(const char *url, int idx)
{
  HTTPClient http;
  // 必须用 URL 版 begin()：它会按 https:// 自动选 NetworkClientSecure
  // （证书设为 insecure）。原来传的是普通 WiFiClient，https 的 RSS 连 TLS
  // 握手都没有，GET 不会返回 200，列表也就一直刷不出来。
  http.begin(url);
  http.setTimeout(15000);
  int code = http.GET();
  if(code != 200)
  {
    Serial.printf("[podcast] HTTP %d\n", code);
    sysLog("pod", "订阅拉取失败 HTTP %d", code);
    http.end();
    return(false);
  }
  // 正文写进 PSRAM 定长缓冲（writeToStream 同时负责 chunked 解码）：原来用
  // String 累积，每 128 字节整块 realloc，几百 KB 的订阅在内部堆只剩几十 KB
  // 时会反复搬家，日志里那次 3.4 秒阻塞就是这一步。
  char *body = (char *)ps_malloc(PODCAST_BODY_CAP + 1);
  if(!body)
  {
    sysLog("pod", "订阅缓冲分配失败 %uKB",
           (unsigned)(PODCAST_BODY_CAP / 1024));
    http.end();
    return(false);
  }
  const int announced = http.getSize();
  PodBodySink sink(body, PODCAST_BODY_CAP);
  http.writeToStream(&sink);
  body[sink.len] = '\0';
  http.end();

  if(sink.overflow)
    sysLog("pod", "订阅过大 截断 512KB");
  else if(announced > 0 && (int)sink.len < announced)
  {
    // A small feed must arrive completely, otherwise the list would silently
    // lose episodes.
    sysLog("pod", "订阅下载超时 %u/%u", (unsigned)sink.len, (unsigned)announced);
    free(body);
    return(false);
  }
  if(sink.len == 0)
  {
    sysLog("pod", "订阅正文为空");
    free(body);
    return(false);
  }

  const bool parsed = parseFeed(body, sink.len);
  free(body);
  if(!parsed) return(false);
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

// 阻塞版：界面兜底用（后台任务建不出来时才走）。
bool podcastFetch()
{
  if(WiFi.status() != WL_CONNECTED) return(false);
  if(!feeds || feedIdx < 0 || feedIdx >= feedCount) return(false);
  strlcpy(feedUrl, feeds[feedIdx].url, sizeof(feedUrl));
  return(podcastFetchCore(feedUrl, feedIdx));
}

//
// 后台拉订阅：512 KB 的订阅在主循环里同步下载 + 解析要卡 6 秒（日志实测
// 5998 ms），界面连旋钮都不响应。改成后台任务下载解析，界面照常画、照常
// 转；完成后由 netPlayPodcastTick() 取结果再进列表。
//
static std::atomic<int> podFetchState{0};   // 0空闲 1进行 2成功 3失败
static char podFetchUrl[256];
static int podFetchIdx = -1;

static void podFetchWorker(void *)
{
  const bool ok = podcastFetchCore(podFetchUrl, podFetchIdx);
  podFetchState.store(ok ? 2 : 3);
  vTaskDelete(nullptr);
}

bool podcastFetchStart()
{
  if(podFetchState.load() == 1) return(false);
  if(WiFi.status() != WL_CONNECTED) return(false);
  if(!feeds || feedIdx < 0 || feedIdx >= feedCount) return(false);
  strlcpy(feedUrl, feeds[feedIdx].url, sizeof(feedUrl));
  strlcpy(podFetchUrl, feedUrl, sizeof(podFetchUrl));
  podFetchIdx = feedIdx;
  podFetchState.store(1);
  if(xTaskCreatePinnedToCore(podFetchWorker, "podfetch", 16384, nullptr, 1,
                             nullptr, 0) != pdPASS)
  {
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
  return(feedCount);
}

const char *podcastFeedName(int idx)
{
  return((feeds && idx >= 0 && idx < feedCount) ? feeds[idx].name : "");
}

int podcastFeedItemCount(int idx)
{
  return((idx >= 0 && idx < feedCount) ? feedItems[idx] : -1);
}

int podcastFeedIndex()
{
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
  if(!feeds || idx < 0 || idx >= feedCount) return(false);
  if(idx == feedIdx) return(count > 0);
  // Browsing another group replaces the item array; stop the old episode's
  // auto-advance instead of letting it jump into the new list.
  if(playingItem >= 0 && playingFeed != idx) podcastResetPlaying();
  feedIdx = idx;
  strlcpy(feedUrl, feeds[idx].url, sizeof(feedUrl));
  count = 0;              // nothing cached: the caller fetches this feed
  return(false);
}

// Replace the subscription list from the web page ("组名,URL" per line).
bool podcastSetFeedText(const char *text)
{
  if(!text) return(false);
  if(!ensureFeeds()) return(false);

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
