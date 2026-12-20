#include "Common.h"
#include <LittleFS.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <esp_heap_caps.h>
#include "Qtfm.h"
#include "NetRadio.h"
#include "SysLog.h"
#include "HeapTrace.h"
#include "PsramBudget.h"

//
// 蜻蜓FM 电台表。接口（rapi.qtfm.cn）返回 JSON：
//   /categories                    -> Data.channel_categories[{id,title}]
//   /categories/<id>/channels      -> Data[{content_id,content_type,title,...}]
// 每个分类分页取全量（不再限制每组 10 台），跨组按 content_id 去重，结果
// 写进 "/qtfm.txt" 并读入 RAM（PSRAM）。
//

struct QtfGroup
{
  char name[QTFM_GROUP_NAME];
};

struct QtfStation
{
  char name[QTFM_NAME_LEN];
  uint32_t id;
  uint8_t group;
};

static QtfGroup groups[QTFM_MAX_GROUPS];
static int groupCount = 0;
static QtfStation *stations = nullptr;
static int stationCount = 0;
static bool s_tableLoaded = false;   // R682: 台表首次用到才读进 PSRAM（不再开机常驻）
static volatile int s_textBusy = 0;  // R683: 网页/备份导出正在读台表时挡住空闲释放
// content_id of the station that was last started through this module. The
// table can be reloaded while it plays, so the id (not the row) is remembered.
static uint32_t playingId = 0;

static bool ensureStations()
{
  if(stations) return(true);
  // ~328 KB (6000 x 56B): 全量台表放 PSRAM。R219（阿龙长期规矩：能放 PSRAM 的就放 PSRAM）：
  // 删掉内部堆回退——PSRAM 放不下宁可加载失败，也不许切碎片内部堆。
  // R682: 分配前做预算判断，至少给系统留 512KB 余量；不够就跳过，下次用到再试。
  const size_t bytes = sizeof(QtfStation) * QTFM_MAX_STATIONS;
  if(!psramCanAlloc(bytes))
  {
    // R683: 分配前先尝试回收空闲的可重建缓存（InBuff/播客集列表/搜索表等）
    netPsramReclaim();
  }
  if(!psramCanAlloc(bytes))
  {
    sysLog("qtfm", "PSRAM 不足，台表暂不加载（需%uKB 空闲%uKB）",
           (unsigned)(bytes / 1024), (unsigned)(psramFreeBytes() / 1024));
    return(false);
  }
  stations = (QtfStation *)htMalloc(HT_QT_FM_TABLE, bytes,
                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  return(stations != nullptr);
}

// Copy a name into a fixed field: delimiters used by our file formats (| for
// old tables, [ ], , for new grouped tables) and line breaks become spaces,
// and only whole UTF-8 characters are copied, so the stored text is never cut
// in the middle of a glyph.
static void safeName(char *dst, size_t len, const char *src)
{
  size_t j = 0;
  if(!src) src = "";
  for(size_t i = 0; src[i]; )
  {
    const unsigned char c = (unsigned char)src[i];
    const size_t n = (c < 0x80) ? 1 : (c >= 0xF0) ? 4 : (c >= 0xE0) ? 3
                     : (c >= 0xC0) ? 2 : 1;
    if(j + n >= len) break;          // the whole character + NUL must fit
    for(size_t k = 0; k < n; k++)
    {
      char ch = src[i + k];
      // Replace delimiters used in either old or new table format.
      if(ch == '|' || ch == ',' || ch == '[' || ch == ']'
         || ch == '\n' || ch == '\r') ch = ' ';
      dst[j++] = ch;
    }
    i += n;
  }
  dst[j] = '\0';
}

// Extract a content_id from a qingting live URL of the form
//   http://lhttp.qingting.fm/live/<id>/64k.mp3  （下载表/导出侧写入的域）
//   http://lhttp.qtfm.cn/live/<id>/64k.mp3     （qtfmPlay 实际生成播放的域）
// Returns 0 on failure.
// R647 审查修复：L8 —— 蜻蜓域名双轨识别。qtfmPlay 生成、最近播放里记录的是
// lhttp.qtfm.cn，而下载表与网页导出写的是 lhttp.qingting.fm，同一电台经两条
// 路径得到两个不同 URL（最近播放双条目、按 URL 匹配的重连/识别 miss）。
// 识别处改 host 白名单：qingting.fm / qingting.cn / qtfm.cn / qtfm.fm 的
// live URL 都算蜻蜓条目（.cn 与 .fm 双后缀都认）；播放 URL 生成侧（qtfmPlay
// 的 lhttp.qtfm.cn 是实测可播域）不动。
static uint32_t idFromQingtingUrl(const char *url)
{
  if(!url) return(0);
  // R647(L8): 先命中白名单 host 段（strstr 不锚定开头，http/https 都能配），
  // id 取自 host/live/ 之后。
  static const char *const kHosts[] = {
    "lhttp.qingting.fm/live/", "lhttp.qingting.cn/live/",
    "lhttp.qtfm.cn/live/",     "lhttp.qtfm.fm/live/",
  };
  const char *live = nullptr;
  size_t hl = 0;
  for(size_t h = 0; h < ITEM_COUNT(kHosts); h++)
  {
    live = strstr(url, kHosts[h]);
    if(live) { hl = strlen(kHosts[h]); break; }
  }
  if(!live) return(0);
  const char *p = live + hl;   // skip past "host/live/"
  char *endp = nullptr;
  const unsigned long v = strtoul(p, &endp, 10);
  if(endp == p) return(0);     // no digits
  return((uint32_t)v);
}

static int findGroup(const char *name)
{
  for(int i = 0; i < groupCount; i++)
    if(strcmp(groups[i].name, name) == 0) return(i);
  return(-1);
}

// Read "/qtfm.txt" into RAM. Lines keep the order the download wrote them
// (grouped by category), but the group of every station is stored explicitly,
// so counts and lookups do not depend on the file order.
//
// Accepts two formats:
//   OLD: one line per station "group|name|content_id"  (| delimiter)
//   NEW: optional "[group]" lines + "name,URL" lines   (, delimiter; URL must
//        be http://lhttp.qingting.fm/live/<id>/64k.mp3)
// Unrecognised lines are silently skipped, so the first-time download path
// (old format) and the web editor path (new format) both work.

// R221（阿龙长期规矩：能放 PSRAM 的就放 PSRAM + 解析不许碎内部堆）：
// 蜻蜓表可上千行，逐行 String 会产生几千次瞬态内部堆分配把堆打成筛子。
// 改为固定栈缓冲逐行读 + 指针切分，全程零堆分配。
static void qtfTrim(char *s)
{
  size_t lead = 0;
  while(s[lead] == ' ' || s[lead] == '\t' || s[lead] == '\r') lead++;
  if(lead) memmove(s, s + lead, strlen(s + lead) + 1);
  size_t len = strlen(s);
  while(len && (s[len - 1] == ' ' || s[len - 1] == '\t' || s[len - 1] == '\r'))
    s[--len] = 0;
}

static bool loadTable()
{
  groupCount = 0;
  stationCount = 0;
  // R683: 先确认台表文件存在再分配 328KB，文件不在就不白占 PSRAM。
  File f = LittleFS.open(QTFM_PATH, "r");
  if(!f) return(false);
  if(!ensureStations()) { f.close(); return(false); }

  int currentGroupIdx = -1;   // -1 = no "[group]" seen yet (new format)
  char lbuf[224];
  while(f.available() && stationCount < QTFM_MAX_STATIONS)
  {
    int ln = f.readBytesUntil('\n', lbuf, sizeof(lbuf) - 1);
    lbuf[ln] = 0;
    qtfTrim(lbuf);
    if(!lbuf[0] || lbuf[0] == '#') continue;

    // --- New format: "[group]" header line ---
    const size_t llen = strlen(lbuf);
    if(lbuf[0] == '[' && lbuf[llen - 1] == ']')
    {
      lbuf[llen - 1] = 0;
      char *g = lbuf + 1;
      qtfTrim(g);
      if(!*g) continue;
      // Ensure group exists.
      currentGroupIdx = findGroup(g);
      if(currentGroupIdx < 0)
      {
        if(groupCount >= QTFM_MAX_GROUPS) continue;
        currentGroupIdx = groupCount++;
        safeName(groups[currentGroupIdx].name, sizeof(groups[currentGroupIdx].name), g);
      }
      continue;
    }

    // --- Old format: "group|name|content_id" (two pipes) ---
    char *pipe1 = strchr(lbuf, '|');
    if(pipe1 && pipe1 > lbuf)
    {
      char *pipe2 = strchr(pipe1 + 1, '|');
      if(pipe2)
      {
        *pipe1 = 0; *pipe2 = 0;
        char *g = lbuf, *n = pipe1 + 1, *id = pipe2 + 1;
        qtfTrim(g); qtfTrim(n); qtfTrim(id);
        const uint32_t v = (uint32_t)strtoul(id, nullptr, 10);
        if(!*g || !*n || v == 0) continue;
        int gi = findGroup(g);
        if(gi < 0)
        {
          if(groupCount >= QTFM_MAX_GROUPS) continue;
          gi = groupCount++;
          safeName(groups[gi].name, sizeof(groups[gi].name), g);
        }
        safeName(stations[stationCount].name, sizeof(stations[0].name), n);
        stations[stationCount].id = v;
        stations[stationCount].group = (uint8_t)gi;
        stationCount++;
        continue;
      }
    }

    // --- New format: "name,URL" (comma, URL contains qingting live) ---
    char *comma = strchr(lbuf, ',');
    if(comma && comma > lbuf)
    {
      *comma = 0;
      char *n = lbuf, *url = comma + 1;
      qtfTrim(n); qtfTrim(url);
      if(!*n || !*url) continue;
      uint32_t v = idFromQingtingUrl(url);
      if(v == 0) continue;     // URL must be valid qingting live URL
      // Resolve group for new-format line: use current "[group]" or default
      // to "未分组" if none seen yet.
      int gi = currentGroupIdx;
      if(gi < 0)
      {
        gi = findGroup("未分组");
        if(gi < 0)
        {
          if(groupCount >= QTFM_MAX_GROUPS) continue;
          gi = groupCount++;
          safeName(groups[gi].name, sizeof(groups[gi].name), "未分组");
        }
        currentGroupIdx = gi;
      }
      safeName(stations[stationCount].name, sizeof(stations[0].name), n);
      stations[stationCount].id = v;
      stations[stationCount].group = (uint8_t)gi;
      stationCount++;
    }
  }
  f.close();
  return(stationCount > 0);
}

// R682: 弹性使用外部堆——开机 qtfmInit 只清状态、不读表/不分配 328KB；
// 首次真正要显示/播放/导出蜻蜓台表时才加载。分配失败（PSRAM 不足）不锁死，
// 下次调用再试。
static bool ensureLoaded()
{
  if(s_tableLoaded) return(true);
  s_tableLoaded = true;
  loadTable();
  if(!stations) s_tableLoaded = false;   // 分配失败：允许下次再试
  return(true);
}

bool qtfmInit()
{
  groupCount = 0;
  stationCount = 0;
  playingId = 0;
  s_tableLoaded = false;   // R682: 延迟到首次用到再 loadTable（省开机 328KB 外部堆）
  Serial.printf("[qtfm] init lazy\n");
  return(true);
}

// R683: 空闲归还蜻蜓台表占用的 PSRAM（约 328KB）。只释放内存，不清 /qtfm.txt；
// 下次列表/播放/网页导出用到时由 ensureLoaded() 自动重新读入。
bool qtfmRelease()
{
  if(s_textBusy) return(false);   // Web 异步任务正在导出，先不释放
  if(!stations) { s_tableLoaded = false; return(false); }
  htFree(stations);
  stations = nullptr;
  stationCount = 0;
  groupCount = 0;
  s_tableLoaded = false;
  return(true);
}

//
// 网页「蜻蜓FM」分类：电台列表的文本读写。/qtfm.txt 是蜻蜓FM 自己的配置文件，
// 和网络收音机的 /netradio.txt 各自独立，网页上也是单独一块。
//
// 输出新格式：先 [组名]，再 台名,URL；解析时同时兼容新旧格式，见 loadTable()。
//
// R221：列表文本在 PSRAM 组装（1080 台 ~60KB，String 渐增会打爆内部堆）。
// 缓冲保留到下次调用（发送/拼接期间要活着），调用方不要 free。
bool qtfmTableTextTo(char **buf, size_t *len)
{
  ensureLoaded();
  // R683: 不再把导出文本永久缓存在静态指针里（6000 台时约 576KB PSRAM 常驻
  // 不回收）。改为每次分配、调用方用完自行 free。（此前只被网页/备份两个
  // 短命路径使用，每次重新生成即可。）
  ++s_textBusy;   // 与 netPsramTrimIdle 的 qtfmRelease 互斥（Web 在 async_tcp 任务）
  const size_t cap = (size_t)stationCount * 96U + 256U;
  char *out = (char *)ps_malloc(cap);
  if(!out) { --s_textBusy; return(false); }
  size_t n = 0;
  auto put = [&](const char *s) {
    const size_t sl = strlen(s);
    if(n + sl < cap) { memcpy(out + n, s, sl); n += sl; }
  };

  put("# 蜻蜓FM 电台列表（独立分类）：[组名] + 台名,URL\n");
  put("# URL 示例：http://lhttp.qingting.fm/live/1234/64k.mp3\n");
  for(int g = 0; g < groupCount; g++)
  {
    // Skip groups that happen to have no stations (shouldn't normally happen).
    bool hasStations = false;
    for(int i = 0; i < stationCount; i++)
      if(stations[i].group == (uint8_t)g) { hasStations = true; break; }
    if(!hasStations) continue;

    put("[");
    put(groups[g].name);
    put("]\n");
    for(int i = 0; i < stationCount; i++)
    {
      if(stations[i].group != (uint8_t)g) continue;
      put(stations[i].name);
      put(",");
      char url[96];
      snprintf(url, sizeof(url),
               "http://lhttp.qingting.fm/live/%lu/64k.mp3",
               (unsigned long)stations[i].id);
      put(url);
      put("\n");
    }
  }
  out[n] = 0;
  *buf = out;
  *len = n;
  --s_textBusy;
  return(true);
}

String qtfmTableText()
{
  // 兼容包装，仅留给外部/旧代码调用；当前网页编辑页与备份导出都已改走
  // qtfmTableTextTo()（PSRAM 缓冲），调用它会造一份内部堆 String，禁止在新路径使用。
  char *b = nullptr; size_t l = 0;
  qtfmTableTextTo(&b, &l);
  String out(b ? b : "");
  if(b) free(b);   // R683: 调用方自己释放 PSRAM 文本
  return(out);
}

bool qtfmSetTableText(const char *text)
{
  // 按接收机同样的规则先数一遍：最多 QTFM_MAX_GROUPS 组、每组 QTFM_MAX_PER_GROUP
  // 台、共 QTFM_MAX_STATIONS 台（R506）。
  // 同时兼容新旧格式：[组名] + 台名,URL （新）和 组名|台名|content_id （旧）。
  // R221：全程指针扫描 + 栈行缓冲，解析零堆分配；上千行逐行 substring 曾把内部堆打碎。
  if(!text) return(false);
  char gNames[QTFM_MAX_GROUPS][48];
  int gCounts[QTFM_MAX_GROUPS];   // R506: 每组台数
  memset(gCounts, 0, sizeof(gCounts));
  int gCount = 0;
  int total = 0;
  int currentGroupIdx = -1;    // 新格式跟踪当前分组
  const char *pp = text;
  const char *tail = pp + strlen(text);
  char lbuf[224];

  while(pp < tail)
  {
    const char *nl = (const char *)memchr(pp, '\n', (size_t)(tail - pp));
    size_t len = nl ? (size_t)(nl - pp) : (size_t)(tail - pp);
    if(len >= sizeof(lbuf)) len = sizeof(lbuf) - 1;
    memcpy(lbuf, pp, len); lbuf[len] = 0;
    pp = nl ? nl + 1 : tail;
    qtfTrim(lbuf);
    if(!lbuf[0] || lbuf[0] == '#') continue;

    // 新格式分组行：[组名]
    const size_t llen = strlen(lbuf);
    if(lbuf[0] == '[' && lbuf[llen - 1] == ']')
    {
      lbuf[llen - 1] = 0;
      char *g = lbuf + 1;
      qtfTrim(g);
      if(!*g) continue;
      // 检查组是否存在
      bool known = false;
      for(int i = 0; i < gCount; i++)
        if(!strcmp(gNames[i], g)) { known = true; currentGroupIdx = i; break; }
      if(!known)
      {
        if(gCount >= QTFM_MAX_GROUPS) return(false);
        currentGroupIdx = gCount;
        strlcpy(gNames[gCount++], g, sizeof(gNames[0]));
      }
      continue;
    }

    // 旧格式：两个 |
    char *pipe1 = strchr(lbuf, '|');
    if(pipe1 && pipe1 > lbuf)
    {
      char *pipe2 = strchr(pipe1 + 1, '|');
      if(pipe2)
      {
        *pipe1 = 0; *pipe2 = 0;
        char *g = lbuf, *n = pipe1 + 1, *id = pipe2 + 1;
        qtfTrim(g); qtfTrim(n); qtfTrim(id);
        const uint32_t v = (uint32_t)strtoul(id, nullptr, 10);
        if(!*g || !*n || v == 0) continue;

        int gi = -1;   // R506: 记住组号，好按组计数
        for(int i = 0; i < gCount; i++)
          if(!strcmp(gNames[i], g)) { gi = i; break; }
        if(gi < 0)
        {
          if(gCount >= QTFM_MAX_GROUPS) return(false);
          gi = gCount;
          strlcpy(gNames[gCount++], g, sizeof(gNames[0]));
        }
        if(++gCounts[gi] > QTFM_MAX_PER_GROUP) return(false);  // R506
        if(++total > QTFM_MAX_STATIONS) return(false);
        continue;
      }
    }

    // 新格式：台名,URL
    char *comma = strchr(lbuf, ',');
    if(comma && comma > lbuf)
    {
      *comma = 0;
      char *n = lbuf, *url = comma + 1;
      qtfTrim(n); qtfTrim(url);
      if(!*n || !*url) continue;
      if(idFromQingtingUrl(url) == 0) continue;   // URL 必须合法
      // 新格式未分组的情况：用 "未分组"
      if(currentGroupIdx < 0)
      {
        bool known = false;
        for(int i = 0; i < gCount; i++)
          if(!strcmp(gNames[i], "未分组")) { known = true; currentGroupIdx = i; break; }
        if(!known)
        {
          if(gCount >= QTFM_MAX_GROUPS) return(false);
          currentGroupIdx = gCount;
          strlcpy(gNames[gCount++], "未分组", sizeof(gNames[0]));
        }
      }
      if(++gCounts[currentGroupIdx] > QTFM_MAX_PER_GROUP) return(false);  // R506
      if(++total > QTFM_MAX_STATIONS) return(false);
    }
  }
  if(total <= 0) return(false);

  LittleFS.remove(QTFM_TEMP_PATH);
  File out = LittleFS.open(QTFM_TEMP_PATH, "w");
  if(!out) return(false);
  // 1080 台一次写完要 0.87 s（日志实测），写 Flash 时主循环和音频跟着停。
  // 分 4 KB 一块写、每块让出 1 ms，总时间不变但不整段卡住（R94）。
  {
    const size_t len = strlen(text);
    const uint8_t *p = (const uint8_t *)text;
    size_t done = 0;
    while(done < len)
    {
      const size_t n = (len - done > 4096) ? 4096 : (len - done);
      const size_t w = out.write(p + done, n);
      if(w != n) { out.close(); LittleFS.remove(QTFM_TEMP_PATH); return(false); }
      done += n;
      if(done < len) delay(1);
    }
  }
  out.close();

  LittleFS.remove(QTFM_PATH);
  if(!LittleFS.rename(QTFM_TEMP_PATH, QTFM_PATH))
  {
    LittleFS.remove(QTFM_TEMP_PATH);
    return(false);
  }
  const bool ok = loadTable();
  s_tableLoaded = (stations != nullptr);
  sysLog("qtfm", "网页电台列表%s：%d组%d台", ok ? "已保存" : "读取失败",
         groupCount, stationCount);
  return(ok);
}

//
// HTTP + JSON. http:// only (the rapi.qtfm.cn endpoints are plain HTTP); the
// body is parsed straight from the socket with a filter, so the skipped
// fields (descriptions, cover URLs, now-playing data) never reach the heap.
//
static bool fetchJson(const char *url, JsonDocument &filter, JsonDocument &doc,
                      const char *what)
{
  HTTPClient http;
  // One-shot request: a keep-alive server would leave the socket open and the
  // next call would wait on it.
  http.setReuse(false);
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  http.setTimeout(8000);
  if(!http.begin(url))
  {
    sysLog("qtfm", "%s 连接失败", what);
    return(false);
  }
  const int code = http.GET();
  if(code != 200)
  {
    sysLog("qtfm", "%s HTTP %d", what, code);
    http.end();
    return(false);
  }
  // rapi.qtfm.cn 用 "Transfer-Encoding: chunked" 返回，而 getStreamPtr() 给的
  // 是原始 TCP 流，分块长度行（如 "1f4b\r\n"）会一起喂给 JSON 解析器。
  // R224：writeToStream 同样按分块头解码，但正文直接收进 PSRAM 定长缓冲，
  // 不再用 http.getString() 在内部堆再放一份（约 24KB，String 扩容翻倍）。
  constexpr size_t BODY_CAP = 64 * 1024;
  char *body = (char *)heap_caps_malloc(BODY_CAP + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if(!body)
  {
    sysLog("qtfm", "%s PSRAM 缓冲不足", what);
    http.end();
    return(false);
  }
  struct PsSink : public Stream
  {
    PsSink(char *b, size_t cap) : buf(b), cap(cap) {}
    size_t write(uint8_t c) override { return(write(&c, 1)); }
    size_t write(const uint8_t *d, size_t n) override
    {
      if(len + n > cap) { n = cap - len; overflow = true; }
      memcpy(buf + len, d, n); len += n; return(n);
    }
    int available() override { return(0); }
    int read() override { return(-1); }
    int peek() override { return(-1); }
    void flush() override {}
    char *buf; size_t cap, len = 0; bool overflow = false;
  } sink(body, BODY_CAP);
  http.writeToStream(&sink);
  body[sink.len] = 0;
  http.end();

  const DeserializationError err =
    deserializeJson(doc, body, sink.len, DeserializationOption::Filter(filter));
  free(body);
  if(err)
  {
    sysLog("qtfm", "%s JSON %s", what, err.c_str());
    return(false);
  }
  const char *status = doc["Success"] | "";
  if(strcmp(status, "ok") != 0)
  {
    sysLog("qtfm", "%s 状态 %s", what, status);
    return(false);
  }
  return(true);
}

struct QtfCat
{
  uint32_t id;
  char name[QTFM_GROUP_NAME];
};

bool qtfmDownload()
{
  if(WiFi.status() != WL_CONNECTED) return(false);
  // A stream may still be playing while the table is refreshed; the JSON
  // filter keeps the parsed result small, so a lowish heap is acceptable
  // (ArduinoJson reports OutOfMemory instead of crashing). R224: 正文已走
  // PSRAM，内部堆只剩过滤后的小 JsonDocument，门槛可放回正常水平。
  // R647 审查修复：L7 —— 门槛从 ESP.getFreeHeap()（总空闲）改为
  // ESP.getMaxAllocHeap()（最大连续块），与项目 R505/R170 统一口径：
  // 总空闲 16KB 而最大块只有几 KB 时，旧门槛放行后下载侧的堆分配仍必然
  // 失败。日志同步改报门槛用的指标。
  if(ESP.getMaxAllocHeap() < 16000)
  {
    sysLog("qtfm", "内存不足，下载跳过（最大连续 %uKB）",
           (unsigned)(ESP.getMaxAllocHeap() / 1024));
    return(false);
  }

  // Copy the category list out first: the JSON document can then be released
  // before the 13 channel requests start.
  QtfCat cats[QTFM_MAX_GROUPS];
  int catCount = 0;
  {
    JsonDocument filter;
    filter["Success"] = true;
    filter["Data"]["channel_categories"][0]["id"] = true;
    filter["Data"]["channel_categories"][0]["title"] = true;
    JsonDocument doc;
    if(!fetchJson("http://rapi.qtfm.cn/categories", filter, doc, "分类"))
      return(false);
    JsonArray arr = doc["Data"]["channel_categories"].as<JsonArray>();
    for(JsonObject c : arr)
    {
      if(catCount >= (int)ITEM_COUNT(cats)) break;
      const uint32_t id = c["id"] | 0;
      const char *title = c["title"] | "";
      if(id == 0 || !title[0]) continue;
      cats[catCount].id = id;
      safeName(cats[catCount].name, sizeof(cats[catCount].name), title);
      catCount++;
    }
  }
  if(catCount == 0)
  {
    sysLog("qtfm", "分类为空");
    return(false);
  }
  Serial.printf("[qtfm] %d categories\n", catCount);

  LittleFS.remove(QTFM_TEMP_PATH);
  File out = LittleFS.open(QTFM_TEMP_PATH, "w");
  if(!out)
  {
    sysLog("qtfm", "无法创建临时电台列表");
    return(false);
  }
  out.print("# 蜻蜓FM 电台列表（独立分类）：[组名] + 台名,URL\n");
  out.print("# URL 示例：http://lhttp.qingting.fm/live/1234/64k.mp3\n");

  // R219（阿龙长期规矩）：去重表只许 PSRAM；分配失败 seen 为空，
  // seenCount 保持 0，导出时自动跳过去重（534/539 行已有判空保护）。
  uint32_t *seen = (uint32_t *)ps_malloc(sizeof(uint32_t) * QTFM_MAX_STATIONS);
  int seenCount = 0;
  int total = 0;
  const uint32_t started = millis();

  for(int ci = 0; ci < catCount; ci++)
  {
    // Hard cap: the UI task is blocked here, a trickling server must not hold
    // it for minutes. Groups already downloaded stay in the (partial) table.
    bool outOfTime = false;
    int got = 0;
    bool firstInCategory = true;    // 每个分类开头写一次 [组名]
    // 每个分类不再只取前 10 台：按页一直取，直到返回不足一页（取完）为止。
    for(int page = 1; page <= QTFM_MAX_PAGES; page++)
    {
      if((uint32_t)(millis() - started) > 120000)
      {
        sysLog("qtfm", "下载超时，已收 %d 台", total);
        outOfTime = true;
        break;
      }

      char url[96];
      snprintf(url, sizeof(url),
               "http://rapi.qtfm.cn/categories/%lu/channels?page=%d&pagesize=%d",
               (unsigned long)cats[ci].id, page, QTFM_PAGE_SIZE);

      JsonDocument filter;
      filter["Success"] = true;
      filter["Data"][0]["content_id"] = true;
      filter["Data"][0]["content_type"] = true;
      filter["Data"][0]["title"] = true;
      JsonDocument doc;
      if(!fetchJson(url, filter, doc, cats[ci].name))
        break;                     // one bad page/group must not lose the others

      JsonArray list = doc["Data"].as<JsonArray>();
      const int pageItems = list.size();
      for(JsonObject ch : list)
      {
        const char *type = ch["content_type"] | "";
        if(strcmp(type, "channel") != 0) continue;
        const uint32_t id = ch["content_id"] | 0;
        const char *title = ch["title"] | "";
        if(id == 0 || !title[0]) continue;

        bool dup = false;
        for(int k = 0; k < seenCount; k++)
          if(seen[k] == id) { dup = true; break; }
        if(dup) continue;
        if(total >= QTFM_MAX_STATIONS) break;
        if(got >= QTFM_MAX_PER_GROUP) break;   // R506: 每组最多 300 台
        // No scratch buffer means no duplicate detection, not a crash.
        if(seen && seenCount < QTFM_MAX_STATIONS) seen[seenCount++] = id;

        // 第一个电台前写 [组名]
        if(firstInCategory)
        {
          out.printf("[%s]\n", cats[ci].name);
          firstInCategory = false;
        }
        char name[QTFM_NAME_LEN];
        safeName(name, sizeof(name), title);
        out.printf("%s,http://lhttp.qingting.fm/live/%lu/64k.mp3\n",
                   name, (unsigned long)id);
        total++;
        got++;
      }
      if(pageItems < QTFM_PAGE_SIZE) break;     // last page of this category
      if(total >= QTFM_MAX_STATIONS) break;
      if(got >= QTFM_MAX_PER_GROUP) break;      // R506: 该组已满 300 台，不再翻页
    }
    Serial.printf("[qtfm] %s: %d\n", cats[ci].name, got);
    if(outOfTime) break;
  }

  if(seen) free(seen);
  out.close();

  if(total <= 0)
  {
    // Keep the table that was there before instead of replacing it with an
    // empty one after a network failure.
    LittleFS.remove(QTFM_TEMP_PATH);
    sysLog("qtfm", "台表为空，保留原表");
    return(false);
  }

  LittleFS.remove(QTFM_PATH);
  if(!LittleFS.rename(QTFM_TEMP_PATH, QTFM_PATH))
  {
    sysLog("qtfm", "保存台表失败");
    LittleFS.remove(QTFM_TEMP_PATH);
    return(false);
  }
  if(!loadTable())
  {
    sysLog("qtfm", "台表读取失败");
    return(false);
  }
  s_tableLoaded = true;
  sysLog("qtfm", "台表 %d组%d台", groupCount, stationCount);
  Serial.printf("[qtfm] table %d groups %d stations\n", groupCount,
                stationCount);
  return(true);
}

int qtfmGroupCount()
{
  ensureLoaded();
  return(groupCount);
}

const char *qtfmGroupName(int idx)
{
  ensureLoaded();
  return((idx >= 0 && idx < groupCount) ? groups[idx].name : "");
}

int qtfmCount()
{
  ensureLoaded();
  return(stationCount);
}

const char *qtfmStationName(int idx)
{
  ensureLoaded();
  return((idx >= 0 && idx < stationCount) ? stations[idx].name : "");
}

int qtfmGroupStationCount(int idx)
{
  ensureLoaded();
  if(idx < 0 || idx >= groupCount) return(0);
  int n = 0;
  for(int i = 0; i < stationCount; i++)
    if(stations[i].group == idx) n++;
  return(n);
}

int qtfmStationInGroup(int groupIdx, int pos)
{
  ensureLoaded();
  if(groupIdx < 0 || groupIdx >= groupCount || pos < 0) return(-1);
  int n = 0;
  for(int i = 0; i < stationCount; i++)
  {
    if(stations[i].group != (uint8_t)groupIdx) continue;
    if(n == pos) return(i);
    n++;
  }
  return(-1);
}

bool qtfmPlay(int idx)
{
  ensureLoaded();
  if(idx < 0 || idx >= stationCount) return(false);
  if(WiFi.status() != WL_CONNECTED) return(false);

  char url[64];
  snprintf(url, sizeof(url), "http://lhttp.qtfm.cn/live/%lu/64k.mp3",
           (unsigned long)stations[idx].id);
  // 直播流没有时长，失败时和其它网络电台一样弹出 播放失败 详情。
  netRadioPlayUrl(url, nullptr, nullptr, stations[idx].name, 0, true,
                  NETRADIO_OWNER_QTMFM);
  sysLog("qtfm", "已请求 %d/%d %s", idx, stationCount, stations[idx].name);
  playingId = stations[idx].id;
  return(true);
}

uint32_t qtfmStationId(int idx)
{
  ensureLoaded();
  if(idx < 0 || idx >= stationCount) return(0);
  return(stations[idx].id);
}

bool qtfmOnAir(int idx)
{
  if(playingId == 0) return(false);
  ensureLoaded();
  if(idx < 0 || idx >= stationCount) return(false);
  if(stations[idx].id != playingId) return(false);
  return(qtfmStreamOnAir());
}

bool qtfmStreamOnAir()
{
  return(netRadioState() != NETRADIO_IDLE &&
         netRadioFileOwner() == NETRADIO_OWNER_QTMFM);
}
