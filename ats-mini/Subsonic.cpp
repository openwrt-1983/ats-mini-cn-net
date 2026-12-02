//
// Subsonic client: 歌单 -> 曲目 -> 播放, configured on the /netradio page.
//
// API notes:
//   * Auth is the API's token scheme: token = md5(password + salt), 8 random
//     chars as salt. Only the token travels in the URL, never the password.
//   * HTTPS uses setInsecure() (no certificate check), like WebDAV playback.
//   * Responses are parsed by ArduinoJson with a filter, so only the names /
//     ids that the pane needs ever land in RAM.
//
#include "Subsonic.h"
#include "NetRadio.h"
#include "NetShare.h"   // 循环模式（和网盘播放共用同一设置）
#include "Utils.h"   // statusShow
#include "SysLog.h"

#include <WiFi.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <LittleFS.h>
#include <ArduinoJson.h>
#include <strings.h>

#include "SMB.h"   // smb::Crypto::md5 (header-only, already linked for Samba)

#define SUBSONIC_CFG_PATH "/subsonic.cfg"

static struct
{
  char host[64];
  int  port;
  char user[32];
  char pass[64];
  bool https;
  char path[40];          // optional reverse-proxy prefix, e.g. "/subsonic"
} cfg = { "", 4533, "", "", false, "" };

struct SubsonicPlaylist
{
  char id[SUBSONIC_PLAYLIST_ID];
  char name[SUBSONIC_PLAYLIST_NAME];
};

struct SubsonicTrack
{
  char id[SUBSONIC_ID_LEN];
  char title[SUBSONIC_TRACK_TITLE];
  char suffix[8];             // "flac", "mp3", "ape", ... (from the server)
};

static SubsonicPlaylist playlists[SUBSONIC_MAX_PLAYLISTS];
static int playlistCount = 0;
static SubsonicTrack tracks[SUBSONIC_MAX_TRACKS];
static int trackCount = 0;
static int playingTrack = -1;

//
// Config
//
bool subsonicInit()
{
  if(!LittleFS.exists(SUBSONIC_CFG_PATH)) return(false);
  File f = LittleFS.open(SUBSONIC_CFG_PATH, "r");
  if(!f) return(false);

  String line = f.readStringUntil('\n');
  f.close();
  line.trim();

  // subsonic|host|port|user|pass|https|path
  int p1 = line.indexOf('|');
  int p2 = (p1 < 0) ? -1 : line.indexOf('|', p1 + 1);
  int p3 = (p2 < 0) ? -1 : line.indexOf('|', p2 + 1);
  int p4 = (p3 < 0) ? -1 : line.indexOf('|', p3 + 1);
  int p5 = (p4 < 0) ? -1 : line.indexOf('|', p4 + 1);
  if(line.substring(0, p1) != "subsonic" || p5 < 0) return(false);

  String host = line.substring(p1 + 1, p2);
  int port = line.substring(p2 + 1, p3).toInt();
  String user = line.substring(p3 + 1, p4);
  String pass = line.substring(p4 + 1, p5);
  String rest = line.substring(p5 + 1);          // "https|path"
  int q = rest.indexOf('|');
  bool https = (q < 0 ? rest : rest.substring(0, q)).toInt() != 0;
  String path = (q < 0) ? "" : rest.substring(q + 1);

  strlcpy(cfg.host, host.c_str(), sizeof(cfg.host));
  strlcpy(cfg.user, user.c_str(), sizeof(cfg.user));
  strlcpy(cfg.pass, pass.c_str(), sizeof(cfg.pass));
  strlcpy(cfg.path, path.c_str(), sizeof(cfg.path));
  cfg.port = (port >= 1 && port <= 65535) ? port : 4533;
  cfg.https = https;

  Serial.printf("[subsonic] config: %s:%d user=%s%s\n", cfg.host, cfg.port,
                cfg.user, cfg.https ? " https" : "");
  return(true);
}

bool subsonicConfigured()
{
  return(cfg.host[0] && cfg.user[0] && cfg.pass[0]);
}

const char *subsonicHost()  { return(cfg.host); }
int  subsonicPort()         { return(cfg.port); }
const char *subsonicUser()  { return(cfg.user); }
const char *subsonicPass()  { return(cfg.pass); }
bool subsonicUseHttps()     { return(cfg.https); }
const char *subsonicPath()  { return(cfg.path); }

bool subsonicConfigSave(const char *host, int port, const char *user,
                        const char *pass, bool https, const char *path)
{
  const char *fields[] = { host, user, pass, path };
  for(const char *s : fields)
    if(s && (strchr(s, '|') || strchr(s, '\n') || strchr(s, '\r')))
      return(false);
  if(!host || strlen(host) >= sizeof(cfg.host)) return(false);
  if(user && strlen(user) >= sizeof(cfg.user)) return(false);
  if(pass && strlen(pass) >= sizeof(cfg.pass)) return(false);
  if(path && strlen(path) >= sizeof(cfg.path)) return(false);

  strlcpy(cfg.host, host, sizeof(cfg.host));
  strlcpy(cfg.user, user ? user : "", sizeof(cfg.user));
  strlcpy(cfg.pass, pass ? pass : "", sizeof(cfg.pass));
  strlcpy(cfg.path, path ? path : "", sizeof(cfg.path));
  cfg.port = (port >= 1 && port <= 65535) ? port : 4533;
  cfg.https = https;

  File f = LittleFS.open(SUBSONIC_CFG_PATH, "w");
  if(!f) return(false);
  f.printf("subsonic|%s|%d|%s|%s|%d|%s\n", cfg.host, cfg.port, cfg.user,
           cfg.pass, cfg.https ? 1 : 0, cfg.path);
  f.close();
  playlistCount = trackCount = 0;
  playingTrack = -1;
  Serial.println("[subsonic] config saved");
  return(true);
}

//
// URL helpers
//
static void urlEncodeTo(const char *in, char *out, size_t len)
{
  static const char hex[] = "0123456789ABCDEF";
  size_t o = 0;
  for(const uint8_t *p = (const uint8_t *)in; *p && o + 4 < len; p++)
  {
    const uint8_t c = *p;
    if((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
       (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~')
      out[o++] = (char)c;
    else
    {
      out[o++] = '%';
      out[o++] = hex[c >> 4];
      out[o++] = hex[c & 15];
    }
  }
  out[o] = '\0';
}

// salt (8 chars) + token (md5 of password+salt, 32 lowercase hex chars)
static void makeAuth(char *salt, size_t saltLen, char *token, size_t tokenLen)
{
  static const char chars[] = "abcdefghijklmnopqrstuvwxyz0123456789";
  size_t n = saltLen - 1;
  for(size_t i = 0; i < n; i++) salt[i] = chars[esp_random() % 36];
  salt[n] = '\0';

  char buf[96];
  snprintf(buf, sizeof(buf), "%s%s", cfg.pass, salt);
  uint8_t digest[16];
  smb::Crypto::md5((const uint8_t *)buf, strlen(buf), digest);

  static const char hex[] = "0123456789abcdef";
  size_t o = 0;
  for(size_t i = 0; i < 16 && o + 2 < tokenLen; i++)
  {
    token[o++] = hex[digest[i] >> 4];
    token[o++] = hex[digest[i] & 15];
  }
  token[o] = '\0';
}

static String apiUrl(const char *method, const char *extra, bool json)
{
  char salt[9], token[33];
  makeAuth(salt, sizeof(salt), token, sizeof(token));
  char user[sizeof(cfg.user) * 3 + 1];
  urlEncodeTo(cfg.user, user, sizeof(user));

  String url;
  url.reserve(320);
  url = cfg.https ? "https://" : "http://";
  url += cfg.host;
  url += ':';
  url += cfg.port;

  // Optional reverse-proxy prefix (normalised to "/xxx").
  if(cfg.path[0])
  {
    if(cfg.path[0] != '/') url += '/';
    url += cfg.path;
    if(url.endsWith("/")) url.remove(url.length() - 1);
  }
  url += "/rest/";
  url += method;
  url += "?u=";
  url += user;
  url += "&t=";
  url += token;
  url += "&s=";
  url += salt;
  url += "&v=1.16.1&c=ats-mini";
  if(json) url += "&f=json";
  if(extra) url += extra;
  return(url);
}

// 歌单 JSON 正文可以到 90 KB，内部堆最大连续块只有 30 KB 左右，
// http.getString() 会整段失败。正文先落 PSRAM，再带 Filter 解析。
#define SUBSONIC_BODY_CAP (512 * 1024)

class SubBodySink : public Stream
{
public:
  SubBodySink(char *b, size_t c) : buf(b), cap(c) {}
  size_t write(uint8_t ch) override { return(write(&ch, 1)); }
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

// 上一次请求的 HTTP 状态（<=0 表示连不上 / 超时），供 R137 判断要不要改试 https。
static int fetchLastCode = 0;

static bool fetchJsonOnce(const char *method, const char *extra,
                          JsonDocument &filter, JsonDocument &doc,
                          const char *what)
{
  String url = apiUrl(method, extra, true);
  Serial.printf("[subsonic] %s -> %s\n", what, url.c_str());

  HTTPClient http;
  WiFiClient plain;
  WiFiClientSecure secure;
  if(cfg.https)
  {
    secure.setInsecure();
    http.begin(secure, url);
  }
  else
    http.begin(plain, url);
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  http.setTimeout(12000);

  const int code = http.GET();
  fetchLastCode = code;
  bool ok = false;
  if(code == 200)
  {
    char *body = (char *)ps_malloc(SUBSONIC_BODY_CAP + 1);
    if(!body)
      sysLog("sub", "%s 缓冲分配失败(%uKB)", what,
             (unsigned)(SUBSONIC_BODY_CAP / 1024));
    else
    {
      SubBodySink sink(body, SUBSONIC_BODY_CAP);
      http.writeToStream(&sink);     // 同时负责 chunked 解码
      body[sink.len] = '\0';
      if(sink.overflow)
        sysLog("sub", "%s 正文超过 %uKB", what,
               (unsigned)(SUBSONIC_BODY_CAP / 1024));
      DeserializationError err =
        deserializeJson(doc, body, sink.len, DeserializationOption::Filter(filter));
      if(err)
      {
        Serial.printf("[subsonic] %s JSON error: %s (%u bytes)\n", what,
                      err.c_str(), (unsigned)sink.len);
        sysLog("sub", "%s JSON 错 %s 正文%uB", what, err.c_str(),
               (unsigned)sink.len);
      }
      else
      {
        JsonObject r = doc["subsonic-response"];
        const char *status = r["status"] | "";
        if(strcmp(status, "ok") == 0)
          ok = true;
        else
        {
          Serial.printf("[subsonic] %s status=%s error=%d\n", what, status,
                        (int)(r["error"]["code"] | 0));
          sysLog("sub", "%s 被拒 code=%d", what,
                 (int)(r["error"]["code"] | 0));
        }
      }
      free(body);
    }
  }
  else
  {
    Serial.printf("[subsonic] %s HTTP %d\n", what, code);
    sysLog("sub", "%s HTTP %d", what, code);
  }

  http.end();
  return(ok);
}

// R137：地址没写 https 时默认按 http 访问；http 失败再试 https，
// 通了就把 https 写回配置，后续歌单 / 封面 / 播放都用 https。
static bool fetchJson(const char *method, const char *extra,
                      JsonDocument &filter, JsonDocument &doc,
                      const char *what)
{
  if(cfg.https)
    return(fetchJsonOnce(method, extra, filter, doc, what));

  if(fetchJsonOnce(method, extra, filter, doc, what)) return(true);

  // 只有“连不上 / 400 / 重定向”才值得改试 https；401/403/404 之类说明
  // http 已经通了，再试 https 只会把真正的报错盖掉。
  if(!(fetchLastCode <= 0 || fetchLastCode == 400 ||
       (fetchLastCode >= 301 && fetchLastCode <= 308)))
    return(false);

  Serial.printf("[subsonic] http 失败(%d)，改试 https\n", fetchLastCode);
  sysLog("sub", "http 失败(%d), 改试 https", fetchLastCode);
  cfg.https = true;
  const bool ok = fetchJsonOnce(method, extra, filter, doc, what);
  if(ok)
    subsonicConfigSave(cfg.host, cfg.port, cfg.user, cfg.pass, true, cfg.path);
  else
    cfg.https = false;
  return(ok);
}

//
// Playlists
//
bool subsonicFetchPlaylists()
{
  playlistCount = 0;
  trackCount = 0;
  if(!subsonicConfigured()) return(false);

  JsonDocument filter;
  filter["subsonic-response"]["status"] = true;
  filter["subsonic-response"]["playlists"]["playlist"][0]["id"] = true;
  filter["subsonic-response"]["playlists"]["playlist"][0]["name"] = true;

  JsonDocument doc;
  if(!fetchJson("getPlaylists", "", filter, doc, "getPlaylists"))
    return(false);

  JsonArray arr = doc["subsonic-response"]["playlists"]["playlist"]
                    .as<JsonArray>();
  for(JsonObject p : arr)
  {
    if(playlistCount >= SUBSONIC_MAX_PLAYLISTS) break;
    strlcpy(playlists[playlistCount].id, p["id"] | "",
            SUBSONIC_PLAYLIST_ID);
    strlcpy(playlists[playlistCount].name, p["name"] | "歌单",
            SUBSONIC_PLAYLIST_NAME);
    playlistCount++;
  }

  Serial.printf("[subsonic] %d playlists\n", playlistCount);
  return(playlistCount > 0);
}

int subsonicPlaylistCount() { return(playlistCount); }

const char *subsonicPlaylistName(int idx)
{
  return((idx >= 0 && idx < playlistCount) ? playlists[idx].name : "");
}

static bool suffixPlayable(const char *s);

// R162：没写标签的文件，服务器会拿文件名当 title（带 .mp3/.m4a 等后缀），
// 有的有、有的没有，列表里看着不统一。读入后统一裁掉音频后缀，只影响显示
// （URL 仍然用 id）。
static void stripAudioSuffix(char *s)
{
  static const char *const exts[] = {
    ".mp3", ".m4a", ".m4b", ".aac", ".ogg", ".oga", ".opus", ".flac",
    ".wav", ".wma", ".ape", ".dsf"
  };
  if(!s) return;
  const size_t n = strlen(s);
  for(size_t i = 0; i < sizeof(exts) / sizeof(exts[0]); i++)
  {
    const size_t e = strlen(exts[i]);
    if(n > e && !strcasecmp(s + n - e, exts[i]))
    {
      s[n - e] = '\0';
      return;
    }
  }
}

bool subsonicOpenPlaylist(int idx)
{
  trackCount = 0;
  if(idx < 0 || idx >= playlistCount) return(false);

  char id[SUBSONIC_PLAYLIST_ID * 3 + 1];
  urlEncodeTo(playlists[idx].id, id, sizeof(id));
  char extra[SUBSONIC_PLAYLIST_ID * 3 + 8];
  snprintf(extra, sizeof(extra), "&id=%s", id);

  JsonDocument filter;
  filter["subsonic-response"]["status"] = true;
  filter["subsonic-response"]["playlist"]["entry"][0]["id"] = true;
  filter["subsonic-response"]["playlist"]["entry"][0]["title"] = true;
  filter["subsonic-response"]["playlist"]["entry"][0]["suffix"] = true;

  JsonDocument doc;
  if(!fetchJson("getPlaylist", extra, filter, doc, "getPlaylist"))
    return(false);

  JsonArray arr = doc["subsonic-response"]["playlist"]["entry"]
                    .as<JsonArray>();
  for(JsonObject e : arr)
  {
    if(trackCount >= SUBSONIC_MAX_TRACKS) break;
    // 不支持解码的格式（wma、ape、alac、flac…）列表里不显示，也不进播放队列。
    if(!suffixPlayable(e["suffix"] | "")) continue;
    strlcpy(tracks[trackCount].id, e["id"] | "", SUBSONIC_ID_LEN);
    strlcpy(tracks[trackCount].title, e["title"] | "曲目",
            SUBSONIC_TRACK_TITLE);
    stripAudioSuffix(tracks[trackCount].title);   // R162
    strlcpy(tracks[trackCount].suffix, e["suffix"] | "", sizeof(tracks[0].suffix));
    trackCount++;
  }

  Serial.printf("[subsonic] playlist %d: %d tracks\n", idx, trackCount);
  return(trackCount > 0);
}

int subsonicTrackCount() { return(trackCount); }

const char *subsonicTrackTitle(int idx)
{
  return((idx >= 0 && idx < trackCount) ? tracks[idx].title : "");
}

// The audio library picks its decoder from the file extension, so a suffix it
// cannot handle (ape, wma, alac, dsf, ...) would connect and then never produce
// a sample. Subsonic sends the real suffix with the playlist, so those tracks
// are filtered out when the playlist is opened and never appear in the list.
// FLAC stays blocked on purpose, even if a server labels an entry that way.
static bool suffixPlayable(const char *s)
{
  if(!s || !s[0]) return(true);   // server did not report one: try it anyway
  static const char *const exts[] = { "mp3", "wav", "ogg", "oga",
                                      "opus", "m4a", "aac" };
  for(const char *k : exts)
    if(strcasecmp(s, k) == 0) return(true);
  return(false);
}

// First playable track at or after `from`, wrapping once. -1 when the whole
// playlist is made of formats the decoder cannot handle.
static int nextPlayable(int from)
{
  if(trackCount <= 0) return(-1);
  if(from < 0 || from >= trackCount) from = 0;
  int t = from;
  for(int i = 0; i < trackCount; i++)
  {
    if(suffixPlayable(tracks[t].suffix)) return(t);
    t = (t + 1) % trackCount;
  }
  return(-1);
}

bool subsonicPlayTrack(int idx)
{
  if(idx < 0 || idx >= trackCount) return(false);

  const int t = nextPlayable(idx);
  if(t < 0)
  {
    statusShow("没有可播放的曲目", "列表里都是不支持的格式", 4000);
    return(false);
  }

  char id[SUBSONIC_ID_LEN * 3 + 1];
  urlEncodeTo(tracks[t].id, id, sizeof(id));
  char extra[SUBSONIC_ID_LEN * 3 + 32];
  // Ask for the file itself (format=raw) instead of an MP3 transcode: a FLAC
  // starts playing as soon as the first bytes arrive, while the server-side
  // encoder added several seconds of delay before the first audio frame.
  snprintf(extra, sizeof(extra), "&id=%s&format=raw", id);

  String url = apiUrl("stream", extra, false);
  // NetRadio keeps the URL in a 384-byte buffer; refuse rather than truncate.
  if(url.length() >= 384)
  {
    Serial.printf("[subsonic] stream URL too long (%u)\n",
                  (unsigned)url.length());
    return(false);
  }

  netRadioPlayUrl(url.c_str(), nullptr, nullptr, tracks[t].title, 0, false,
                  NETRADIO_OWNER_SUBSONIC);
  playingTrack = t;

  if(t != idx)
  {
    // Say why the picked track did not start instead of leaving 0:00 on screen.
    // After netRadioPlayUrl, so its "连接中..." notice cannot hide this one.
    char msg[72];
    snprintf(msg, sizeof(msg), "%s（.%s）",
             tracks[idx].title, tracks[idx].suffix);
    statusShow("已跳过不支持的格式", msg, 3000);
    Serial.printf("[subsonic] skip \"%s\" (.%s) -> \"%s\"\n",
                  tracks[idx].title, tracks[idx].suffix, tracks[t].title);
  }
  return(true);
}

int subsonicPlayingTrack() { return(playingTrack); }

// Called from NetRadio's main-task tick: a Subsonic track ended by itself or
// had to be skipped, so continue with the next playable entry of the playlist.
void subsonicTick()
{
  if(!netRadioTakeTrackEndedFor(NETRADIO_OWNER_SUBSONIC)) return;
  if(trackCount <= 0) return;
  const int cur = playingTrack;
  if(cur < 0) return;
  if(netRadioTrackEndFailed() && trackCount <= 1)
  {
    // Nothing else to try: stop instead of retrying the same broken file.
    subsonicResetPlaying();
    return;
  }
  // 循环模式与网盘播放一致：一直循环回到第一首，单曲重复当前，随机抽一首，
  // 顺序播放播到最后一首就停。播放失败时不要重复同一首，继续往后走。
  const int mode = netShareLoopMode();
  if(!netRadioTrackEndFailed() && mode == NETSHARE_LOOP_ONE && cur < trackCount)
  {
    subsonicPlayTrack(cur);
    return;
  }
  // 顺序播放：最后一首放完就停止，不回绕到第一首。
  if(mode == NETSHARE_LOOP_ORDER && cur + 1 >= trackCount)
  {
    subsonicResetPlaying();
    return;
  }
  if(mode == NETSHARE_LOOP_SHUFFLE && trackCount > 1)
  {
    int next;
    do { next = (int)random(trackCount); } while(next == cur);
    subsonicPlayTrack(next);
    return;
  }
  subsonicPlayTrack((cur + 1) % trackCount);
}

void subsonicResetPlaying() { playingTrack = -1; }
