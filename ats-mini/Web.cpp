#include "Web.h"
#include "Common.h"
#include "Storage.h"
#include "NetShare.h"
#include "Themes.h"
#include "Utils.h"
#include "Menu.h"
#include "Memories.h"
#include "Draw.h"
#include "Remote.h"
#include "BleMode.h"
#include "Ota.h"
#include "Patches.h"
#include "Backup.h"
#include "StationNames.h"
#include "PageTemplate.h"
#include "PageCommon.h"
#include "PageStatus.h"
#include "PageMemory.h"
#include "PageConfig.h"
#include "PageWiFi.h"
#include "PageNetRadio.h"
#include "PageNetTV.h"
#include "PageUpdate.h"
#include "PagePatches.h"
#include "PageEibi.h"
#include "NetRadio.h"
#include "NetTV.h"
#include "SysLog.h"
#include "Subsonic.h"
#include "Podcast.h"
#include "Qtfm.h"
#include "Fav.h"
#include "NetConn.h"
#include "EIBI.h"

#include <new>
#include <mutex>
#include <atomic>
#include <WiFi.h>
#include <AsyncTCP.h>
#include <ESPAsyncWebServer.h>
#include <LittleFS.h>
#include <time.h>
#include <esp_heap_caps.h>

static String loginUsername = "";
static String loginPassword = "";
static AsyncWebServer server(80);

// Guards the two credential strings: webInit() runs on the receiver task while
// the HTTP handlers run on the AsyncTCP task.
static std::mutex authMutex;

// The HTTP handlers run on the AsyncTCP task, the receiver loop on its own.
// A Preferences object keeps the open NVS handle in its own fields, so both
// tasks must not share one: a second begin() would drop the first handle and
// an end() would close the namespace the other task is still using. The web
// side therefore owns a private instance; NVS serializes access internally.
static Preferences webPrefs;

static void webSetConfig(AsyncWebServerRequest *request);
static void webSetWiFi(AsyncWebServerRequest *request);
static void webSetNetRadio(AsyncWebServerRequest *request);
static void webSetMemories(AsyncWebServerRequest *request);
static void webBackupDownload(AsyncWebServerRequest *request);
static void webUploadBackup(AsyncWebServerRequest *request, const String &filename,
                            size_t index, uint8_t *data, size_t len, bool final);
static void webRestoreComplete(AsyncWebServerRequest *request);
static bool webIsAuthenticated(AsyncWebServerRequest *request);
static void webUploadFirmwareComplete(AsyncWebServerRequest *request);
static void webUpdatePage(AsyncWebServerRequest *request, const OtaStatus &status = otaStatus(), int code = 0);
static void webUploadFirmware(AsyncWebServerRequest *request, const String &filename,
                              size_t index, uint8_t *data, size_t len, bool final);
static void webPatchesPage(AsyncWebServerRequest *request);
static void webPatchesComplete(AsyncWebServerRequest *request);
static void webUploadPatch(AsyncWebServerRequest *request, const String &filename,
                           size_t index, uint8_t *data, size_t len, bool final);
static void webEibiPage(AsyncWebServerRequest *request);
static void webEibiComplete(AsyncWebServerRequest *request);
static void webUploadEibi(AsyncWebServerRequest *request, const String &filename,
                          size_t index, uint8_t *data, size_t len, bool final);
static bool webParseDateTime(const String &text, uint32_t *epoch);

// R224: 所有页面统一 PSRAM 渲染 + 零复制发送，签名带出缓冲长度。
static const char *webPage(const char *body, const char *title, std::initializer_list<PageValue> values,
                           std::initializer_list<PageFragment> fragments, size_t *outLen);
static const char *webRadioPage(size_t *outLen);
static const char *webMemoryPage(size_t *outLen);
static const char *webConfigPage(size_t *outLen);
static const char *webWiFiPage(size_t *outLen);
static const char *webNetRadioPage(size_t *outLen);   // R222: PSRAM 缓冲 + 零复制发送
static const char *webNetTVPage(size_t *outLen);

// Apply Config settings on the main task, alongside receiver controls.
static struct
{
  std::mutex mutex;
  bool pending = false;
  int layout, region, stereo, brightness, sleepTimer, sleepMode, offTimer;
  int usbMode, tcpMode, bleMode, rds;
  int utcOffset, themeIndex;
  int volume;
  bool clamp, reverseScroll, halfStep, zoom;
  float battCal;
  bool setClock;
  uint32_t epoch;
} configSettings;

static std::atomic<int> pendingWiFiMode{-1};

struct BackupUploadState
{
  bool incomplete;
  bool tooLarge;
  bool failed;
  size_t limit;      // 本次上传允许的最大字节数（按 LittleFS 剩余空间算）
};

// 配置文件不再写死 64 KB：电台列表本身就可能几百 KB。
// 上限取 LittleFS 当前剩余空间减去 32 KB 余量（留给配置/皮肤/日志写入），
// 8M 和 16M 分区都能自适应；极小剩余空间时仍保证至少 64 KB。
static size_t backupUploadLimit()
{
  const size_t total = LittleFS.totalBytes();
  const size_t used  = LittleFS.usedBytes();
  size_t freeBytes = (total > used) ? (total - used) : 0;
  const size_t reserve = 32U * 1024U;
  if(freeBytes > reserve) freeBytes -= reserve;
  else freeBytes = 0;
  if(freeBytes < 64U * 1024U) freeBytes = 64U * 1024U;
  return(freeBytes);
}

static bool webIsAuthenticated(AsyncWebServerRequest *request)
{
  // Copy under the lock: authenticate() keeps using the strings while webInit()
  // may reassign them on the receiver task, and a reassignment reallocates the
  // buffer the pointers refer to.
  String user, pass;
  {
    std::lock_guard<std::mutex> lock(authMutex);
    user = loginUsername;
    pass = loginPassword;
  }

  return(user == "" || pass == "" || request->authenticate(user.c_str(), pass.c_str()));
}

// Keep in sync with MDNS.begin() in Network.cpp.
#define WEB_MDNS_HOST "atsmini"

// Extract the host part of an Origin/Referer value ("http://user@host:port/x").
// Returns an empty string when the value cannot be parsed.
static String webHeaderHost(const String &value)
{
  int scheme = value.indexOf("://");
  if(scheme < 0) return "";

  int start = scheme + 3;
  int end = value.indexOf('/', start);
  if(end < 0) end = value.length();
  String authority = value.substring(start, end);

  int at = authority.lastIndexOf('@');
  if(at >= 0) authority = authority.substring(at + 1);

  // Literal IPv6 address, optionally with a port.
  if(authority.startsWith("["))
  {
    int close = authority.indexOf(']');
    return close > 1 ? authority.substring(1, close) : "";
  }

  int colon = authority.indexOf(':');
  if(colon >= 0) authority = authority.substring(0, colon);
  return authority;
}

// Browsers attach the stored Basic credentials to a cross-site form post, so
// authentication alone does not stop a page served from another host from
// driving the receiver (changing settings, uploading a firmware image). Reject
// a write whose Origin/Referer names a different host. Requests carrying
// neither header -- curl, the app, command line tools -- are allowed, because
// those clients cannot be confused into sending someone else's request.
static bool webIsSameOrigin(AsyncWebServerRequest *request)
{
  const AsyncWebHeader *header = request->getHeader("Origin");
  if(!header) header = request->getHeader("Referer");
  if(!header) return true;

  String host = webHeaderHost(header->value());
  if(!host.length()) return true;

  if(host == WiFi.localIP().toString()) return true;
  if(host == WiFi.softAPIP().toString()) return true;

  String name = host;
  if(name.endsWith(".local")) name = name.substring(0, name.length() - 6);
  return(name.equalsIgnoreCase(WEB_MDNS_HOST));
}

// Gate for every handler that changes state: authentication plus the
// cross-origin check above. Sends the refusal itself and returns false.
static bool webAllowWrite(AsyncWebServerRequest *request)
{
  if(!webIsAuthenticated(request))
  {
    request->requestAuthentication();
    return false;
  }

  if(webIsSameOrigin(request)) return true;

  request->send(403, "text/plain", "Cross-origin request rejected.");
  return false;
}

// One download owns the PSRAM buffer until completion, disconnect, or failure.
static struct
{
  enum State { Pending, Ready, Failed } state = Pending;
  std::mutex mutex;
  uint8_t *bmp = nullptr;
  char filename[sizeof("screenshot-yyyy-mm-dd-hh-mm-ss.bmp")];

  // Caller holds mutex, including on capture timeout or failure.
  void release()
  {
    free(bmp);
    bmp = nullptr;
  }
} screenshot;

static const char *webScreenshotAcquire()
{
  std::unique_lock<std::mutex> lock(screenshot.mutex);
  if(screenshot.bmp) return "A screenshot download is already in progress.";
  screenshot.bmp = (uint8_t *)heap_caps_malloc(BMP_FILE_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if(!screenshot.bmp) return "无法分配截图缓冲区。";
  screenshot.state = screenshot.Pending;

  // Yield to the main loop, but do not hold up the async web task indefinitely.
  // One loop iteration is enough when the receiver is responsive; a longer
  // wait only blocks every other request while the main task is stuck elsewhere.
  uint32_t started = millis();
  while(screenshot.state == screenshot.Pending && millis() - started < 500)
  {
    lock.unlock();
    delay(1);
    lock.lock();
  }
  if(screenshot.state == screenshot.Ready) return nullptr;
  screenshot.release();
  return screenshot.state == screenshot.Pending ? "接收机忙，请稍后再试。" : "无法截取屏幕截图。";
}

static void webScreenshotRelease()
{
  std::lock_guard<std::mutex> lock(screenshot.mutex);
  screenshot.release();
}

void webScreenshotTick()
{
  // Capture between redraws. A timeout cancels pending work; once ready,
  // the buffer stays unchanged until the download ends.
  std::lock_guard<std::mutex> lock(screenshot.mutex);
  if(screenshot.bmp && screenshot.state == screenshot.Pending)
  {
    strcpy(screenshot.filename, "screenshot.bmp");
    if(clockGetDate(nullptr, nullptr, nullptr, nullptr))
    {
      time_t now = time(NULL) + getCurrentUTCOffset() * 15 * 60;
      struct tm fields;
      gmtime_r(&now, &fields);
      strftime(screenshot.filename, sizeof(screenshot.filename), "screenshot-%Y-%m-%d-%H-%M-%S.bmp", &fields);
    }
    screenshot.state = remoteCaptureBmp(screenshot.bmp) ? screenshot.Ready : screenshot.Failed;
  }
}

// Apply queued web operations on the main task. Screenshot capture runs earlier
// in the loop so these potentially blocking operations cannot delay it.
bool webTick()
{
  otaTick();
  // NVS is written from this task only; a restore may also schedule a restart.
  backupTick();
  bool redraw = patchesTick();
  std::unique_lock<std::mutex> lock(configSettings.mutex);
  if(configSettings.pending)
  {
    utcOffsetIdx = configSettings.utcOffset;
    if(rdsModeIdx != configSettings.rds)
      doRDSMode(configSettings.rds - rdsModeIdx);
    if(configSettings.setClock) clockSetEpoch(configSettings.epoch);
    themeIdx = configSettings.themeIndex;
    scrollDirection = configSettings.reverseScroll? -1 : 1;
    zoomMenu = configSettings.zoom;
    setEncoderHalfStep(configSettings.halfStep);
    uiLayoutIdx = configSettings.layout;
    if(FmRegionIdx != configSettings.region)
      doFmRegion(configSettings.region - FmRegionIdx);
    if(fmStereoIdx != configSettings.stereo)
      doFmStereo(configSettings.stereo - fmStereoIdx);
    currentBrt = configSettings.brightness;
    doBrt(0);
    // Radio volume from the web: same path as the encoder (fade the chip).
    // In standby the chip is powered down -- updating the global is enough,
    // the level is applied on wake with the mute fade-in.
    if(volume != configSettings.volume)
    {
      volume = configSettings.volume;
      if(!radioInStandby()) rx.setVolume(volume);
    }
    currentSleep = configSettings.sleepTimer;
    sleepModeIdx = configSettings.sleepMode;
    if(offTimerMinutes != configSettings.offTimer)
    {
      offTimerMinutes = configSettings.offTimer;
      offTimerRestart();
    }
    usbModeIdx = configSettings.usbMode;
    tcpModeIdx = configSettings.tcpMode;
    if(configSettings.bleMode == BLE_UNPAIR_ALL || bleModeIdx != configSettings.bleMode)
    {
      bleModeIdx = configSettings.bleMode;
      bleInit(bleModeIdx);
    }
    audioClamp = configSettings.clamp;
    batterySetCalibration(configSettings.battCal);
    digitalWrite(AUDIO_MUTE, audioClamp && (muteOn(MUTE_MAIN) || muteOn(MUTE_SQUELCH)));
    prefsRequestSave(SAVE_SETTINGS, true);
    configSettings.pending = false;
    redraw = true;
  }
  lock.unlock();

  int wifiMode = pendingWiFiMode.exchange(-1);
  if(wifiMode >= 0)
  {
    wifiModeIdx = wifiMode;
    prefsRequestSave(SAVE_SETTINGS, true);
    netInit(wifiModeIdx);
    redraw = true;
  }
  return redraw;
}

//
// Initialize internal web server
//
// Plain-text diagnostics for remote debugging: GET /log. The 运行日志 ring
// lives in PSRAM; this adds the live player state and the last failure, which
// are what usually explain why a file or a station would not play.
static const char *webLogText(size_t *outLen)
{
  static const char *const stateName[3] = { "IDLE", "CONNECTING", "PLAYING" };
  static const char *const ownerName[4] = { "none", "share", "subsonic", "podcast" };
  static PsPageBuf out;
  out.len = 0; out.fail = false;
  out += "ats-mini-cn-net /log\n";
  out += "uptime=";
  out += (unsigned long)(millis() / 1000);
  out += "s\nreset=";
  out += resetReasonText();
  out += "\nwifi=";
  out += WiFi.RSSI();
  out += "dBm ip=";
  out += WiFi.localIP().toString();
  out += "\n";

  const int st = netRadioState();
  const int owner = netRadioFileOwner();
  out += "state=";
  out += (st >= 0 && st < 3) ? stateName[st] : "?";
  out += " paused=";
  out += (netRadioPaused() ? 1 : 0);
  out += " owner=";
  out += (owner >= 0 && owner < 4) ? ownerName[owner] : "?";
  out += "\n";
  if(netRadioCurrent() >= 0)
  {
    out += "station=";
    out += netRadioCurrent();
    out += " \"";
    out += netRadioName(netRadioCurrent());
    out += "\"\n";
  }
  out += "file=\"";
  out += netRadioFileLabel();
  out += "\" path=\"";
  out += netRadioFilePath();
  out += "\"\npos=";
  out += netRadioElapsed();
  out += "/";
  out += netRadioDuration();
  out += "s br=";
  out += netRadioBitRate();
  out += " codec=";
  out += netRadioCodecName();
  out += " sr=";
  out += netRadioSampleRate();
  out += " ch=";
  out += netRadioChannels();
  out += " heaac=";
  out += (netRadioHeAac() ? 1 : 0);
  out += "\nerrors=";
  out += netRadioErrorCount();
  out += " audioStack=";
  out += netRadioTaskStack();
  out += "\nheap=";
  out += (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024);
  out += "/";
  out += (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024);
  out += "KB psram=";
  out += (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) / 1024);
  out += "KB\n";
  if(netRadioFailName()[0])
  {
    out += "lastFail=\"";
    out += netRadioFailName();
    out += "\" src=";
    out += netRadioFailSource();
    out += " reason=\"";
    out += netRadioFailReason();
    out += "\"\n";
  }
  if(netShareLastError()[0])
  {
    out += "shareErr=\"";
    out += netShareLastError();
    out += "\"\n";
  }

  // Firmware fingerprint plus log-health counters: without these a flash that
  // did not take, or a log that silently allocates nothing, looks exactly like
  // "no logs". fwBuildStamp() lives in the sketch, which is recompiled on every
  // build, so the value changes with each image.
  out += "fw=";
  out += fwBuildStamp();
  out += " log=";
  out += (sysLogBufferOk() ? "ok" : "fail");
  out += " writes=";
  out += (unsigned long)sysLogWrites();
  out += " prevWrites=";
  out += (unsigned long)sysLogPrevWrites();
  out += "\n";

  out += "-- log (newest first) --\n";
  if(sysLogRestored() > 0)
  {
    out += "restored=";
    out += sysLogRestored();   // kept from the boot that crashed (RTC mirror)
    out += " 上次异常重启前的日志\n";
  }
  for(int i = 0; i < sysLogCount(); i++)
  {
    out += sysLogLine(i);
    out += '\n';
  }
  *outLen = out.length();
  return out.c_str();
}

void webInit()
{
  // Reload authentication on each network initialization, but register routes once.
  String user, pass;
  webPrefs.begin("network", true, STORAGE_PARTITION);
  user = webPrefs.getString("loginusername", "");
  pass = webPrefs.getString("loginpassword", "");
  webPrefs.end();
  {
    std::lock_guard<std::mutex> lock(authMutex);
    loginUsername = user;
    loginPassword = pass;
  }

  static bool initialized = false;
  if(initialized) return;
  initialized = true;

  server.on("/", HTTP_ANY, [] (AsyncWebServerRequest *request) {
    // The status page carries the receiver IP, MAC, SSID and firmware version,
    // so it must not be readable without the same credentials as /config.
    if(!webIsAuthenticated(request)) return request->requestAuthentication();
    size_t len = 0;
    const char *page = webRadioPage(&len);
    request->send(200, "text/html", (const uint8_t *)page, len);
  });

  server.on("/memory", HTTP_GET, [] (AsyncWebServerRequest *request) {
    if(!webIsAuthenticated(request)) return request->requestAuthentication();
    size_t len = 0;
    const char *page = webMemoryPage(&len);
    request->send(200, "text/html", (const uint8_t *)page, len);
  });
  server.on("/memory", HTTP_POST, webSetMemories);

  server.on("/config", HTTP_ANY, [] (AsyncWebServerRequest *request) {
    if(!webIsAuthenticated(request)) return request->requestAuthentication();
    size_t len = 0;
    const char *page = webConfigPage(&len);
    request->send(200, "text/html", (const uint8_t *)page, len);
  });

  server.on("/wifi", HTTP_GET, [] (AsyncWebServerRequest *request) {
    if(!webIsAuthenticated(request)) return request->requestAuthentication();
    size_t len = 0;
    const char *page = webWiFiPage(&len);
    request->send(200, "text/html", (const uint8_t *)page, len);
  });
  server.on("/wifi", HTTP_POST, webSetWiFi);

  server.on("/netradio", HTTP_GET, [] (AsyncWebServerRequest *request) {
    if(!webIsAuthenticated(request)) return request->requestAuthentication();
    size_t len = 0;
    const char *page = webNetRadioPage(&len);
    // R222: 零复制流式发送，PSRAM 缓冲不在内部堆复制一份
    request->send(200, "text/html", (const uint8_t *)page, len);
  });
  server.on("/netradio", HTTP_POST, webSetNetRadio);

  // R191k 网络电视：分组/频道列表配置页（像网络收音机 /netradio 一样）。
  // 四段格式："分组|频道名|视频URL|音频URL"，音频留空（音频随 /av 同一条流）。
  server.on("/nettv", HTTP_GET, [] (AsyncWebServerRequest *request) {
    if(!webIsAuthenticated(request)) return request->requestAuthentication();
    size_t len = 0;
    const char *page = webNetTVPage(&len);
    request->send(200, "text/html; charset=utf-8", (const uint8_t *)page, len);
  });
  server.on("/nettv", HTTP_POST, [] (AsyncWebServerRequest *request) {
    if(!webAllowWrite(request)) return;
    if(!request->hasParam("list", true))
      return request->send(400, "text/plain", "缺少列表内容。");
    String lst = request->getParam("list", true)->value();
    if(!netTvSetList(lst.c_str()))
      return request->send(400, "text/plain", "列表无效：至少一行「分组|频道名|http视频URL|」（音频 URL 留空，末尾 | 保留）。");
    request->redirect("/nettv");
  });

  // Plain-text diagnostics (player state + PSRAM 运行日志) for remote support.
  server.on("/log", HTTP_GET, [] (AsyncWebServerRequest *request) {
    if(!webIsAuthenticated(request)) return request->requestAuthentication();
    size_t len = 0;
    const char *log = webLogText(&len);
    request->send(200, "text/plain; charset=utf-8", (const uint8_t *)log, len);
  });

  server.on("/screenshot.bmp", HTTP_GET, [] (AsyncWebServerRequest *request) {
    if(!webIsAuthenticated(request)) return request->requestAuthentication();
    if(const char *error = webScreenshotAcquire())
      return request->send(503, "text/plain", error);
    AsyncWebServerResponse *response = request->beginResponse(200, "image/bmp", screenshot.bmp, BMP_FILE_SIZE);
    if(!response)
    {
      webScreenshotRelease();
      return request->send(503, "text/plain", "Unable to start screenshot download.");
    }
    // The server closes the connection after the response; aborts release it too.
    request->onDisconnect(webScreenshotRelease);
    response->addHeader("Content-Disposition", String("attachment; filename=\"") + screenshot.filename + "\"");
    response->addHeader("Cache-Control", "no-store");
    request->send(response);
  });

  server.onNotFound([] (AsyncWebServerRequest *request) {
    request->send(404, "text/plain", "Not found");
  });

  // This method saves configuration form contents
  server.on("/setconfig", HTTP_POST, webSetConfig);

  // Configuration backup: download the whole setup as text, upload it back
  // after a reflash so nothing has to be dialled in again.
  server.on("/backup.txt", HTTP_GET, webBackupDownload);
  server.on("/restore", HTTP_POST, webRestoreComplete, webUploadBackup);

  // Register subpaths first: the server also matches /update to /update/... .
  server.on("/update/upload", HTTP_POST, webUploadFirmwareComplete, webUploadFirmware);
  server.on("/update", HTTP_GET, [](AsyncWebServerRequest *request) {
    if(!webIsAuthenticated(request)) return request->requestAuthentication();
    webUpdatePage(request, otaStatus(), 200);
  });
  server.on("/update", HTTP_POST, [](AsyncWebServerRequest *request) {
    if(!webAllowWrite(request)) return;
    if(!otaRequestLatest(request->hasParam("action", true) && request->getParam("action", true)->value() == "install"))
      return webUpdatePage(request, {OTA_FAILED, "已有升级正在进行。"}, 409);
    request->redirect("/update");
  });

  server.on("/patches", HTTP_GET, webPatchesPage);
  server.on("/patches", HTTP_POST, webPatchesComplete, webUploadPatch);

  // 导入 EiBi 时间表：文本收进 PSRAM，解析后由主循环换上，不写 flash。
  server.on("/eibi", HTTP_GET, [](AsyncWebServerRequest *request) {
    if(!webIsAuthenticated(request)) return request->requestAuthentication();
    webEibiPage(request);
  });
  server.on("/eibi", HTTP_POST, webEibiComplete, webUploadEibi);

  // Start web server
  server.begin();
}

static void webUploadFirmware(AsyncWebServerRequest *request, const String &filename,
                              size_t index, uint8_t *data, size_t len, bool)
{
  if(request->getResponse()) return;
  if(!webAllowWrite(request)) return;

  if(!index)
  {
    if(!filename.endsWith(".bin"))
      return webUpdatePage(request, {OTA_FAILED, "请选择固件 .bin 文件。"});
    const auto *param = request->getParam("size", true);
    if(!param) return webUpdatePage(request, {OTA_FAILED, "固件大小无效。"});
    size_t imageSize = strtoul(param->value().c_str(), nullptr, 10);
    // Round-trip the number to reject signs, whitespace, suffixes, and overflow.
    if(!imageSize || imageSize > request->contentLength() || String(imageSize) != param->value())
      return webUpdatePage(request, {OTA_FAILED, "固件大小无效。"});
    if(!otaBegin(imageSize))
      return webUpdatePage(request, {OTA_FAILED, "已有升级正在进行。"}, 409);
    request->client()->setRxTimeout(15);
    request->onDisconnect([]() { otaEndUpload(); });
  }

  if(!otaWrite(data, len)) return webUpdatePage(request);
}

static void webUploadFirmwareComplete(AsyncWebServerRequest *request)
{
  if(!webAllowWrite(request)) return;
  if(request->getResponse()) return; // Preserve an upload error queued above.
  if(!request->hasParam("firmware", true, true))
    return webUpdatePage(request, {OTA_FAILED, "未上传完整固件。"});
  otaFinish();
  webUpdatePage(request);
}

//
// Configuration backup: everything the receiver persists, as a text file.
//

static void webBackupDownload(AsyncWebServerRequest *request)
{
  if(!webIsAuthenticated(request)) return request->requestAuthentication();

  // R221：导出缓冲在 PSRAM 组装，响应直接引用，内部堆零占用。
  char *body = nullptr;
  size_t bodyLen = 0;
  if(!backupBuildTo(&body, &bodyLen) || !body)
    return request->send(503, "text/plain", "无法生成配置文件。");

  AsyncWebServerResponse *response = request->beginResponse(
    200, "text/plain; charset=utf-8", (const uint8_t *)body, bodyLen);
  if(!response) return request->send(503, "text/plain", "无法生成配置文件。");

  // Suffix with the tail of the MAC so backups from two receivers on the same
  // computer do not overwrite each other in the downloads folder.
  String name = getMACAddress();
  name.replace(":", "");
  if(name.length() > 4) name = name.substring(name.length() - 4);
  String filename = "ats-mini-config-" + name + ".txt";

  response->addHeader("Content-Disposition", String("attachment; filename=\"") + filename + "\"");
  response->addHeader("Cache-Control", "no-store");
  response->addHeader("Connection", "close");
  request->send(response);
}

static void webUploadBackup(AsyncWebServerRequest *request, const String &,
                            size_t index, uint8_t *data, size_t len, bool final)
{
  if(request->getResponse()) return;
  if(!webAllowWrite(request)) return;

  if(index == 0)
  {
    LittleFS.remove(BACKUP_TMP_PATH);

    BackupUploadState *state = new(std::nothrow) BackupUploadState();
    if(!state) return;
    state->incomplete = false;
    state->tooLarge = false;
    state->failed = false;
    state->limit = backupUploadLimit();
    request->_tempObject = state;
    request->onDisconnect([request, state]() {
      if(state->incomplete) request->_tempFile.close();
      // 已经交给主任务处理的文件不能删：backupTick() 还要读它，成功后由
      // backupTick() 自己清理。这里只清理上传失败或浏览器放弃的上传。
      if(!backupRestorePending()) LittleFS.remove(BACKUP_TMP_PATH);
      request->_tempObject = nullptr;
      delete state;
    });

    request->_tempFile = LittleFS.open(BACKUP_TMP_PATH, "w");
    state->incomplete = !!request->_tempFile;
    if(!state->incomplete) state->failed = true;
  }

  BackupUploadState *state = static_cast<BackupUploadState *>(request->_tempObject);
  if(!state) return;

  if(request->_tempFile && len)
  {
    if((index + len) > state->limit)
    {
      state->tooLarge = true;
      state->incomplete = false;
      request->_tempFile.close();
      LittleFS.remove(BACKUP_TMP_PATH);
    }
    else if(request->_tempFile.write(data, len) != len)
    {
      state->failed = true;
      state->incomplete = false;
      request->_tempFile.close();
      LittleFS.remove(BACKUP_TMP_PATH);
    }
  }

  if(final && request->_tempFile) request->_tempFile.close();
  if(final) state->incomplete = false;
}

static void webRestoreComplete(AsyncWebServerRequest *request)
{
  if(!webAllowWrite(request)) return;
  if(request->getResponse()) return;

  BackupUploadState *state = static_cast<BackupUploadState *>(request->_tempObject);
  const char *error = nullptr;
  if(state && state->tooLarge) error = "文件太大，设备存储空间放不下，请先清理设备上的文件再导入。";
  else if(state && state->failed) error = "无法写入临时文件，请重试。";
  else if(!backupRequestRestore()) error = "已经有一个导入正在进行，请等待设备重启。";

  if(!error)
  {
    // The main task owns NVS writes. Wait for it here so the upload context
    // (and its cleanup) cannot delete the file before it has been parsed.
    // 解析后要连续写 NVS / LittleFS，Wi-Fi（尤其是临时热点）开着时一次
    // flash 擦写就可能超过 3 秒，原来的 3 秒上限会把正常导入误报成“设备忙”。
    uint32_t started = millis();
    while(backupRestorePending() && (uint32_t)(millis() - started) < 20000) delay(10);
    if(backupRestorePending()) error = "设备忙，导入未开始，请重试。";
    else if(!backupRestoreDone()) error = backupRestoreError();
  }

  String message;
  int code = 200;
  if(error)
  {
    message = error;
    code = 400;
  }
  else
  {
    message = "已导入 " + String(backupRestoreApplied()) + " 项设置";
    if(backupRestoreSkipped())
      message += "，跳过 " + String(backupRestoreSkipped()) + " 行无法识别的内容";
    message += "。设备将在几秒内自动重启，重启后按新的设置工作。";
  }

  size_t len = 0;
  const char *page = webPage(pageRestore, pageRestoreTitle, {
    {"title", pageRestoreTitle}, {"message", message}
  }, {
    {"navigation", [](PsPageBuf &out) { webNavigation(out, "/config"); }}
  }, &len);
  AsyncWebServerResponse *response = request->beginResponse(code, "text/html", (const uint8_t *)page, len);
  if(!response) return request->send(503, "text/plain", "内存不足，请重试。");
  response->addHeader("Cache-Control", "no-store");
  response->addHeader("Connection", "close");
  request->send(response);
  // R191aw: 结果页已排队发送，握手给 backupTick()——重启提前到 ~1.5 秒后，
  // 不再依赖固定 2.5 秒兜底（失败路径 restartAt 为 0，调用内部直接返回）。
  backupRestoreWebAcked();
}

static bool webConfigNumber(AsyncWebServerRequest *request, const char *name, int &value,
                            int minimum, int maximum, int step = 1)
{
  if(!request->hasParam(name, true)) return false;
  const String &text = request->getParam(name, true)->value();
  if(!text.length()) return false;
  int number = 0;
  for(size_t i = 0; i < text.length(); i++)
  {
    if(text[i] < '0' || text[i] > '9') return false;
    number = number * 10 + text[i] - '0';
    if(number > maximum) return false;
  }
  if(number < minimum || (number - minimum) % step) return false;
  value = number;
  return true;
}

static bool webConfigFloat(AsyncWebServerRequest *request, const char *name, float &value,
                           float minimum, float maximum)
{
  if(!request->hasParam(name, true)) return false;
  String text = request->getParam(name, true)->value();
  text.trim();
  if(!text.length()) return false;
  bool dot = false;
  for(size_t i = 0; i < text.length(); i++)
  {
    const char c = text[i];
    if(c == '.')
    {
      if(dot) return false;
      dot = true;
    }
    else if(c < '0' || c > '9') return false;
  }
  const float number = text.toFloat();
  if(number < minimum || number > maximum) return false;
  value = number;
  return true;
}

void webSetConfig(AsyncWebServerRequest *request)
{
  if(!webAllowWrite(request)) return;

  int layout, region, stereo, brightness, sleepTimer, sleepMode, offTimer;
  int usbMode, tcpMode, bleMode, rds;
  int utcOffset, themeIndex;
  int volume;
  float battCal;
  if(!webConfigNumber(request, "uilayout", layout, 0, getTotalUILayouts() - 1) ||
     !webConfigNumber(request, "fmregion", region, 0, getTotalFMRegions() - 1) ||
     !webConfigNumber(request, "fmstereo", stereo, 0, getTotalFMStereoModes() - 1) ||
     !webConfigNumber(request, "volume", volume, 0, 63) ||
     !webConfigNumber(request, "brightness", brightness, 10, 255, 5) ||
     !webConfigNumber(request, "sleeptimer", sleepTimer, 0, 255, 5) ||
     !webConfigNumber(request, "sleepmode", sleepMode, 0, getTotalSleepModes() - 1) ||
     !webConfigNumber(request, "offtimer", offTimer, 0, 240, 5) ||
     !webConfigNumber(request, "usbmode", usbMode, 0, getTotalUSBModes() - 1) ||
     !webConfigNumber(request, "tcpmode", tcpMode, 0, getTotalTCPModes() - 1) ||
     !webConfigNumber(request, "blemode", bleMode, 0, getTotalBluetoothModes() - 1) ||
     !webConfigNumber(request, "rds", rds, 0, getTotalRDSModes() - 1) ||
     !webConfigNumber(request, "utcoffset", utcOffset, 0, getTotalUTCOffsets() - 1) ||
     !webConfigNumber(request, "theme", themeIndex, 0, getTotalThemes() - 1) ||
     !webConfigFloat(request, "battcal", battCal, 1.5f, 3.0f))
    return request->send(400, "text/plain", "Invalid configuration value. Reload the Config page and try again.");

  uint32_t epoch;
  bool setClock = false;

  if(request->hasParam("datetime", true))
  {
    String dateTime = request->getParam("datetime", true)->value();
    if(dateTime != "")
    {
      if(!webParseDateTime(dateTime, &epoch))
        return request->send(400, "text/plain", "Date/time must use the YYYY-mm-dd HH:MM:SS format and contain a valid date and time.");
      // The form now takes local time, so shift it back to UTC before it
      // reaches the RTC. Use the offset submitted with this same request:
      // webTick() applies configSettings.utcOffset later, so utcOffsetIdx still
      // holds the previous zone here.
      int64_t utc = (int64_t)epoch - (int64_t)utcOffsets[utcOffset].offset * 15 * 60;
      if(utc <= 0)
        return request->send(400, "text/plain", "Date/time is out of range for the selected time zone.");
      epoch = (uint32_t)utc;
      setClock = true;
    }
  }

  {
    std::lock_guard<std::mutex> lock(configSettings.mutex);
    configSettings.utcOffset = utcOffset;
    configSettings.themeIndex = themeIndex;
    configSettings.reverseScroll = request->hasParam("scroll", true);
    configSettings.zoom = request->hasParam("zoom", true);
    configSettings.halfStep = request->hasParam("encoderhalfstep", true);
    configSettings.rds = rds;
    configSettings.setClock = setClock;
    configSettings.epoch = setClock? epoch : 0;
    configSettings.layout = layout;
    configSettings.region = region;
    configSettings.stereo = stereo;
    configSettings.brightness = brightness;
    configSettings.volume = volume;
    configSettings.sleepTimer = sleepTimer;
    configSettings.sleepMode = sleepMode;
    configSettings.offTimer = offTimer;
    configSettings.usbMode = usbMode;
    configSettings.tcpMode = tcpMode;
    configSettings.bleMode = bleMode;
    configSettings.clamp = request->hasParam("audioclamp", true);
    configSettings.battCal = battCal;
    configSettings.pending = true;
  }

  // Show config page again
  request->redirect("/config");
}

static void webSetWiFi(AsyncWebServerRequest *request)
{
  if(!webAllowWrite(request)) return;

  int wifiMode;
  if(!webConfigNumber(request, "wifimode", wifiMode, 0, getTotalWiFiModes() - 1))
    return request->send(400, "text/plain", "Invalid Wi-Fi mode.");

  // Validate every credential before touching NVS: a rejected form must not
  // leave the earlier entries -- including the login pair below -- already
  // rewritten.
  // 802.11 limits: SSID is 0..32 octets (empty clears the slot), a WPA
  // passphrase is 8..63 or empty for an open network. Without this an
  // over-long value is stored truncated and the receiver then fails to
  // associate with a password that still looks correct on the page.
  for(int j=0 ; j<3 ; j++)
  {
    char nameSSID[16], namePASS[16];

    sprintf(nameSSID, "wifissid%d", j+1);
    sprintf(namePASS, "wifipass%d", j+1);

    if(!request->hasParam(nameSSID, true) || !request->hasParam(namePASS, true)) continue;

    const String &ssid = request->getParam(nameSSID, true)->value();
    const String &pass = request->getParam(namePASS, true)->value();
    if(ssid.length() > 32 || pass.length() > 63 || (pass.length() && pass.length() < 8))
      return request->send(400, "text/plain",
        "SSID 需为 1-32 字节，密码需为空（开放网络）或 8-63 字节。");
  }

  webPrefs.begin("network", false, STORAGE_PARTITION);

  // Save user name and password
  if(request->hasParam("username", true) && request->hasParam("password", true))
  {
    String user = request->getParam("username", true)->value();
    String pass = request->getParam("password", true)->value();

    {
      std::lock_guard<std::mutex> lock(authMutex);
      loginUsername = user;
      loginPassword = pass;
    }

    webPrefs.putString("loginusername", user);
    webPrefs.putString("loginpassword", pass);
  }

  // Save SSIDs and their passwords
  bool haveSSID = false;
  for(int j=0 ; j<3 ; j++)
  {
    char nameSSID[16], namePASS[16];

    sprintf(nameSSID, "wifissid%d", j+1);
    sprintf(namePASS, "wifipass%d", j+1);

    if(request->hasParam(nameSSID, true) && request->hasParam(namePASS, true))
    {
      String ssid = request->getParam(nameSSID, true)->value();
      String pass = request->getParam(namePASS, true)->value();
      webPrefs.putString(nameSSID, ssid);
      webPrefs.putString(namePASS, pass);
      haveSSID |= ssid != "" && pass != "";
    }
  }

  // Save hidden SSID scanning preference
  bool wifiScanHidden = request->hasParam("wifiscanhidden", true);
  netSetScanHidden(wifiScanHidden);
  webPrefs.putBool("wifiscanhidden", wifiScanHidden);

  webPrefs.end();

  if(wifiMode != wifiModeIdx)
  {
    // R191aw: 导入配置解析中或已写完等重启时禁止切 Wi-Fi 模式——netInit()
    // 会先把 Wi-Fi 关成 NULL 再重建 AP，链路断开可能把临时配置文件删掉。
    if(backupImportBusy())
    {
      request->send(409, "text/plain",
        "Configuration import is in progress. Wait for the device to restart, then change the Wi-Fi mode.");
      return;
    }
    // Finish the response before switching off or reconfiguring its network.
    AsyncWebServerResponse *response = request->beginResponse(200, "text/plain",
      "Settings saved. Wi-Fi mode is changing. Reconnect to the receiver if needed. "
      "Off and Sync Only do not provide a web interface.");
    response->addHeader("Connection", "close");
    request->onDisconnect([wifiMode]() { pendingWiFiMode.store(wifiMode); });
    request->send(response);
    return;
  }

  request->redirect("/wifi");

  // If we are currently in AP mode, and infrastructure mode requested,
  // and there is at least one SSID / PASS pair, request network connection
  if(haveSSID && (wifiModeIdx>NET_AP_ONLY) && (WiFi.status()!=WL_CONNECTED))
    netRequestConnect();
}

// Parses the form's YYYY-mm-dd HH:MM:SS by reading the fields as if they were
// UTC (that is clockUTCDateTimeToEpoch's contract). The page collects local
// time, so the caller subtracts the selected zone before storing the value.
static bool webParseDateTime(const String &text, uint32_t *epoch)
{
  int year, month, day, hour, minute, second;
  return(epoch && text.length() == 19 &&
         sscanf(text.c_str(), "%4d-%2d-%2d %2d:%2d:%2d",
                &year, &month, &day, &hour, &minute, &second) == 6 &&
         clockUTCDateTimeToEpoch(year, month, day, hour, minute, second, epoch));
}

// R224：所有页面（含 /memory 的 260KB 表格）统一 PSRAM 渲染 + 零复制发送。
// AsyncProgmemResponse 只借指针不复制，轮转 8 个缓冲避免慢客户端与下一次
// 渲染撞同一块；每块按需翻倍扩容，平时只占几 KB。
static const char *webPage(const char *body, const char *title,
                           std::initializer_list<PageValue> values,
                           std::initializer_list<PageFragment> fragments,
                           size_t *outLen)
{
  static PsPageBuf sPages[8];
  static uint8_t sNext = 0;
  PsPageBuf &page = sPages[(sNext++) & 7];
  page.len = 0; page.fail = false;   // 复用 PSRAM 缓冲，不释放
  pageAppend(page, pageStart, {{"title", title}});
  pageAppend(page, body, values, fragments);
  multi_heap_info_t heap, psram;
  heap_caps_get_info(&heap, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  heap_caps_get_info(&psram, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  char hb[32], hf[32], pb[32], pf[32];
  snprintf(hb, sizeof(hb), "%.1f", heap.total_allocated_bytes / 1024.0);
  snprintf(hf, sizeof(hf), "%.1f", heap.total_free_bytes / 1024.0);
  snprintf(pb, sizeof(pb), "%.1f", psram.total_allocated_bytes / 1024.0);
  snprintf(pf, sizeof(pf), "%.1f", psram.total_free_bytes / 1024.0);
  pageAppend(page, pageEnd, {
    {"heap_used", hb, strlen(hb)}, {"heap_free", hf, strlen(hf)},
    {"psram_used", pb, strlen(pb)}, {"psram_free", pf, strlen(pf)}
  });
  if(page.fail) { if(outLen) *outLen = 0; return(""); }
  if(outLen) *outLen = page.len;
  return page.c_str();
}

static const char *webRadioPage(size_t *outLen)
{
  String ip = "";
  String ssid = "";
  String receiverTime = "Not synchronized";
  int offsetMinutes = getCurrentUTCOffset() * 15;
  int offsetMagnitude = abs(offsetMinutes);
  char utcOffset[10];
  snprintf(utcOffset, sizeof(utcOffset), "UTC%c%02d:%02d",
           offsetMinutes < 0? '-' : '+', offsetMagnitude / 60, offsetMagnitude % 60);
  String freq = currentMode == FM?
    String(currentFrequency / 1000000.0) + "MHz "
  : String(currentFrequency / 1000.0) + "kHz ";

  if(clockAvailable())
  {
    time_t localTime = time(NULL) + offsetMinutes * 60;
    struct tm fields;
    gmtime_r(&localTime, &fields);
    char text[20];

    strftime(text, sizeof(text),
             clockGetDate(NULL, NULL, NULL, NULL)? "%Y-%m-%d %H:%M:%S" : "%H:%M:%S",
             &fields);

    receiverTime = text;
  }

  receiverTime += " (" + String(utcOffset) + ")";

  if(WiFi.status()==WL_CONNECTED)
  {
    ip = WiFi.localIP().toString();
    ssid = WiFi.SSID();
  }
  else
  {
    ip = WiFi.softAPIP().toString();
    ssid = String(RECEIVER_NAME);
  }

  // Cached value: the ADC burst belongs to the main task (batteryVoltage()
  // never samples), so serving a page cannot race the display.
  const float battVolts = batteryVoltage();
  const String battery = battVolts > 0.1f? String(battVolts, 2) + "V" : String("--");

  const char *page = webPage(pageStatus, pageStatusTitle, {
    {"title", pageStatusTitle},
    {"ip", ip}, {"ssid", ssid},
    {"mac", String(getMACAddress())}, {"version", String(getVersion(true))},
    {"time", receiverTime}, {"band", getCurrentBand()->bandName},
    {"frequency", freq}, {"mode", bandModeDesc[currentMode]},
    {"rssi", String(rssi)}, {"snr", String(snr)}, {"battery", battery},
    {"reset", resetReasonText()}
  }, {
    {"navigation", [](PsPageBuf &out) { webNavigation(out, "/"); }}
  }, outLen);
  // Leaves a trace on the serial port: if the receiver still restarts when a
  // page is fetched, the log shows whether the page was built and how much RAM
  // was left at that moment.
  Serial.printf("[web] status page %u B, free heap %u, psram %u\n",
                (unsigned)*outLen, (unsigned)ESP.getFreeHeap(),
                (unsigned)ESP.getFreePsram());
  return page;
}

// A memory name is UTF-8: printable ASCII or well-formed multi-byte
// sequences, at most MEMORY_NAME_LEN - 1 bytes.
static bool webNameValid(const String &text)
{
  if(text.length() >= MEMORY_NAME_LEN) return false;

  size_t i = 0;
  while(i < text.length())
  {
    uint8_t c = (uint8_t)text[i];
    if(c < 0x80)
    {
      if(c < 0x20 || c == 0x7f) return false;
      i++;
      continue;
    }

    size_t length = (c & 0xe0)==0xc0? 2 : (c & 0xf0)==0xe0? 3 : (c & 0xf8)==0xf0? 4 : 0;
    if(!length) return false;
    if(i + length > text.length()) return false;
    for(size_t k=1 ; k<length ; k++)
      if(((uint8_t)text[i + k] & 0xc0)!=0x80) return false;
    i += length;
  }

  return true;
}

static void webSetMemories(AsyncWebServerRequest *request)
{
  if(!webAllowWrite(request)) return;

  // Validate a complete replacement before modifying any live slots.
  Memory *pending = static_cast<Memory *>(ps_calloc(getTotalMemories(), sizeof(Memory)));
  if(!pending) return request->send(503, "text/plain", "Not enough memory to save the slots.");
  const char *error = nullptr;
  int slot = 0;
  for(; slot<getTotalMemories() ; slot++)
  {
    String suffix(slot);
    const auto *name = request->getParam("name" + suffix, true);
    const auto *band = request->getParam("band" + suffix, true);
    const auto *freq = request->getParam("freq" + suffix, true);
    const auto *mode = request->getParam("mode" + suffix, true);
    if(!name || !band || !freq || !mode)
    {
      error = "Missing slot fields.";
      break;
    }

    Memory &mem = pending[slot];
    const String &label = name->value();
    if(!webNameValid(label)) error = "Names must be UTF-8 text of at most 8 Chinese (or 24 ASCII) characters.";
    if(error) break;
    memcpy(mem.name, label.c_str(), label.length());

    const String &number = freq->value();
    if(!number.length() || number.length()>10) error = "Invalid frequency in Hz.";
    uint64_t hz = 0;
    for(size_t i=0 ; !error && i<number.length() ; i++)
    {
      if(number[i]<'0' || number[i]>'9') error = "Invalid frequency in Hz.";
      else hz = hz * 10 + number[i] - '0';
    }
    if(hz>UINT32_MAX) error = "Frequency is out of range.";
    if(error) break;
    mem.freq = hz;

    mem.mode = AM;
    if(mode->value().length() || mem.freq)
    {
      mem.mode = 0xff;
      for(int i=0 ; i<getTotalModes() ; i++)
        if(mode->value() == bandModeDesc[i]) mem.mode = i;
      if(mem.mode == 0xff)
      {
        error = "Unknown mode.";
        break;
      }
    }

    mem.band = 0xff;
    for(int i=0 ; i<getTotalBands() ; i++)
    {
      if(band->value() != bands[i].bandName) continue;
      // Resolve duplicate band names using the frequency and mode.
      if(mem.freq && !isMemoryInBand(&bands[i], &mem)) continue;
      mem.band = i;
      break;
    }
    if(mem.band == 0xff)
    {
      if(!mem.freq && !band->value().length()) mem.band = 0;
      else
      {
        error = "Frequency or mode does not match the band.";
        break;
      }
    }
  }

  if(error)
  {
    free(pending);
    {
      size_t len = 0;
      const char *page = webPage(pageMemoryError, pageMemoryTitle, {
        {"title", pageMemoryTitle},
        {"slot", String(slot + 1)}, {"error", error}
      }, {}, &len);
      return request->send(400, "text/html", (const uint8_t *)page, len);
    }
  }

  setMemories(pending);
  free(pending);
  prefsRequestSave(SAVE_MEMORIES, true);
  request->redirect("/memory");
}

static const char *webMemoryPage(size_t *outLen)
{
  return webPage(pageMemory, pageMemoryTitle, {
    {"title", pageMemoryTitle}, {"toolbar", pageMemoryToolbar}
  }, {
    {"navigation", [](PsPageBuf &out) { webNavigation(out, "/memory"); }},
    {"presets", [](PsPageBuf &out) {
      out += F("<DATALIST ID=\"station-names\">");
      for(int i=0 ; i<stationNamePresetCount ; i++)
      {
        out += F("<OPTION VALUE=\"");
        out += stationNamePresets[i];
        out += F("\">");
      }
      out += F("</DATALIST>");
    }},
    {"rows", [](PsPageBuf &out) {
      for(int j=0 ; j<MEMORY_COUNT ; j++)
      {
        const Memory mem = getMemory(j);
        const char *band = mem.freq && mem.band<getTotalBands()? bands[mem.band].bandName : "";
        char slot[4];
        snprintf(slot, sizeof(slot), "%02d", j+1);
        pageAppend(out, pageMemoryRow, {
          {"index", String(j)}, {"slot", slot}, {"name", mem.name}, {"frequency", String(mem.freq)},
          {"up_disabled", j==0? "DISABLED" : ""},
          {"down_disabled", j==getTotalMemories()-1? "DISABLED" : ""}
        }, {
          {"bands", [&](PsPageBuf &out) {
            for(int i=0 ; i<getTotalBands() ; i++)
            {
              bool duplicate = false;
              for(int k=0 ; k<i ; k++)
                if(!strcmp(bands[k].bandName, bands[i].bandName)) duplicate = true;
              if(duplicate) continue;
              pageAppend(out, pageMemoryOption, {
                {"value", bands[i].bandName}, {"selected", !strcmp(band, bands[i].bandName)? "SELECTED" : ""}
              });
            }
          }},
          {"modes", [&](PsPageBuf &out) {
            for(int i=0 ; i<getTotalModes() ; i++)
              pageAppend(out, pageMemoryOption, {
                {"value", bandModeDesc[i]}, {"selected", mem.freq && mem.mode==i? "SELECTED" : ""}
              });
          }}
        });
      }
    }}
  }, outLen);
}

template<typename Out>
static void webConfigOptions(Out &out, const char *const *labels, int count, int selected)
{
  for(int index = 0; index < count; index++)
  {
    pageAppend(out, pageConfigThemeOption, {
      {"value", String(index)}, {"selected", index==selected? "SELECTED" : ""}, {"label", labels[index]}
    });
  }
}

const char *webConfigPage(size_t *outLen)
{
  int layout, region, stereo, brightness, sleepTimer, sleepMode, offTimer;
  int usbMode, tcpMode, bleMode, rds;
  int utcOffset, themeIndex;
  int radioVolume;
  bool clamp, reverseScroll, halfStep, zoom;
  float battCal, battVolts;
  {
    // A redirect may arrive before the main task has applied the saved values.
    std::lock_guard<std::mutex> lock(configSettings.mutex);
    utcOffset = configSettings.pending ? configSettings.utcOffset : utcOffsetIdx;
    themeIndex = configSettings.pending ? configSettings.themeIndex : themeIdx;
    reverseScroll = configSettings.pending ? configSettings.reverseScroll : scrollDirection < 0;
    zoom = configSettings.pending ? configSettings.zoom : zoomMenu;
    halfStep = configSettings.pending ? configSettings.halfStep : encoderHalfStep;
    rds = configSettings.pending ? configSettings.rds : rdsModeIdx;
    layout = configSettings.pending ? configSettings.layout : uiLayoutIdx;
    region = configSettings.pending ? configSettings.region : FmRegionIdx;
    stereo = configSettings.pending ? configSettings.stereo : fmStereoIdx;
    brightness = configSettings.pending ? configSettings.brightness : currentBrt;
    // 电波收音机（SI4732）自己的音量；网络播放的音量独立存在 /netradio.cfg
    // （见 /netradio 页），两者互不影响。
    radioVolume = configSettings.pending ? configSettings.volume : volume;
    sleepTimer = configSettings.pending ? configSettings.sleepTimer : currentSleep;
    sleepMode = configSettings.pending ? configSettings.sleepMode : sleepModeIdx;
    offTimer = configSettings.pending ? configSettings.offTimer : offTimerMinutes;
    usbMode = configSettings.pending ? configSettings.usbMode : usbModeIdx;
    tcpMode = configSettings.pending ? configSettings.tcpMode : tcpModeIdx;
    bleMode = configSettings.pending ? configSettings.bleMode : bleModeIdx;
    if(bleMode == BLE_UNPAIR_ALL) bleMode = BLE_OFF;
    clamp = configSettings.pending ? configSettings.clamp : audioClamp;
    battCal = configSettings.pending ? configSettings.battCal : batteryCalibration();
  }
  // Cached cell voltage; the ADC is sampled on the main task only.
  battVolts = batteryVoltage();

  return webPage(pageConfig, pageConfigTitle, {
    {"title", pageConfigTitle},
    {"brightness", String(brightness)}, {"sleep_timer", String(sleepTimer)},
    {"volume", String(radioVolume)},
    {"battcal", String(battCal, 2)}, {"battvolts", String(battVolts, 2)},
    {"off_timer", String(offTimer)}, {"audio_clamp", clamp? "CHECKED" : ""},
    {"scroll", reverseScroll? "CHECKED" : ""},
    {"half_step", halfStep? "CHECKED" : ""}, {"zoom", zoom? "CHECKED" : ""}
  }, {
    {"navigation", [](PsPageBuf &out) { webNavigation(out, "/config"); }},
    {"usb_options", [&](PsPageBuf &out) { webConfigOptions(out, usbModeDesc, getTotalUSBModes(), usbMode); }},
    {"tcp_options", [&](PsPageBuf &out) { webConfigOptions(out, tcpModeDesc, getTotalTCPModes(), tcpMode); }},
    {"ble_options", [&](PsPageBuf &out) { webConfigOptions(out, bleModeDesc, getTotalBluetoothModes(), bleMode); }},
    {"layout_options", [&](PsPageBuf &out) { webConfigOptions(out, uiLayoutDesc, getTotalUILayouts(), layout); }},
    {"rds_options", [&](PsPageBuf &out) {
      for(int i=0 ; i<getTotalRDSModes(); i++)
        pageAppend(out, pageConfigThemeOption, {
          {"value", String(i)}, {"selected", rds==i? "SELECTED" : ""}, {"label", rdsMode[i].desc}
        });
    }},
    {"region_options", [&](PsPageBuf &out) {
      for(int i=0 ; i<getTotalFMRegions(); i++)
        pageAppend(out, pageConfigThemeOption, {
          {"value", String(i)}, {"selected", region==i? "SELECTED" : ""}, {"label", fmRegions[i].desc}
        });
    }},
    {"stereo_options", [&](PsPageBuf &out) { webConfigOptions(out, fmStereoDesc, getTotalFMStereoModes(), stereo); }},
    {"sleep_options", [&](PsPageBuf &out) { webConfigOptions(out, sleepModeDesc, getTotalSleepModes(), sleepMode); }},
    {"utc_options", [&](PsPageBuf &out) {
      for(int i=0 ; i<getTotalUTCOffsets(); i++)
        pageAppend(out, pageConfigUtcOption, {
          {"value", String(i)}, {"minutes", String(utcOffsets[i].offset * 15)},
          {"selected", utcOffset==i? "SELECTED" : ""}, {"label", utcOffsets[i].desc}
        });
    }},
    {"theme_options", [&](PsPageBuf &out) {
      for(int i=0 ; i<getTotalThemes(); i++)
        pageAppend(out, pageConfigThemeOption, {
          {"value", String(i)}, {"selected", themeIndex==i? "SELECTED" : ""}, {"label", theme[i].name}
        });
    }}
  }, outLen);
}

static const char *webWiFiPage(size_t *outLen)
{
  String user, pass;
  {
    std::lock_guard<std::mutex> lock(authMutex);
    user = loginUsername;
    pass = loginPassword;
  }

  webPrefs.begin("network", true, STORAGE_PARTITION);
  String ssid1 = webPrefs.getString("wifissid1", "");
  String pass1 = webPrefs.getString("wifipass1", "");
  String ssid2 = webPrefs.getString("wifissid2", "");
  String pass2 = webPrefs.getString("wifipass2", "");
  String ssid3 = webPrefs.getString("wifissid3", "");
  String pass3 = webPrefs.getString("wifipass3", "");
  bool scanHidden = webPrefs.getBool("wifiscanhidden", false);
  webPrefs.end();

  return webPage(pageWiFi, pageWiFiTitle, {
    {"title", pageWiFiTitle},
    {"username", user}, {"password", pass},
    {"ssid1", ssid1}, {"pass1", pass1}, {"ssid2", ssid2}, {"pass2", pass2},
    {"ssid3", ssid3}, {"pass3", pass3}, {"scan_hidden", scanHidden? "CHECKED" : ""}
  }, {
    {"navigation", [](PsPageBuf &out) { webNavigation(out, "/wifi"); }},
    {"wifi_options", [](PsPageBuf &out) {
      webConfigOptions(out, wifiModeDesc, getTotalWiFiModes(), wifiModeIdx);
    }}
  }, outLen);
}

//
// Network radio playlist editor
//

static String webNetRadioRead()
{
  String content;
  if(LittleFS.exists(NETRADIO_PATH))
  {
    File file = LittleFS.open(NETRADIO_PATH, "r");
    if(file)
    {
      content = file.readString();
      file.close();
    }
  }
  return(content);
}

static String webEscapeHtml(const String &text)
{
  String out;
  out.reserve(text.length() + 16);
  for(size_t i = 0; i < text.length(); i++)
  {
    char ch = text[i];
    if(ch == '&') out += "&amp;";
    else if(ch == '<') out += "&lt;";
    else if(ch == '>') out += "&gt;";
    else out += ch;
  }
  return(out);
}

// R222：PSRAM 版 HTML 转义。源可以是 PSRAM 原始缓冲或普通 String；输出全程
// PSRAM，避免编辑页大文本（蜻蜓 60KB/电台/电视/播客）在内部堆渐增 realloc。
static void webEscapeHtmlTo(PsPageBuf &out, const char *src, size_t len)
{
  out.reserve(out.length() + len * 2 + 16);
  for(size_t i = 0; i < len; i++)
  {
    const char ch = src[i];
    if(ch == '&') out.add("&amp;", 5);
    else if(ch == '<') out.add("&lt;", 4);
    else if(ch == '>') out.add("&gt;", 4);
    else out.add(ch);
  }
}

// R222：网络配置页整页走 PSRAM。所有大 textarea 的源文本先装进 PSRAM 缓冲，
// 以 raw PageValue 传入（pageAppend 直接从 PSRAM 读 + 转义到 PSRAM 输出），
// 全程零大 String、零内部堆渐增；send 端用 (uint8_t*,len) 零复制流式发出。
static const char *webNetRadioPage(size_t *outLen)
{
  static PsPageBuf bPlaylist, bQtfm, bFavs, bNetconn, bPodfeeds;
  bPlaylist.len = 0; bPlaylist.fail = false;
  bQtfm.len = 0;     bQtfm.fail = false;
  bFavs.len = 0;     bFavs.fail = false;
  bNetconn.len = 0;  bNetconn.fail = false;
  bPodfeeds.len = 0; bPodfeeds.fail = false;

  // 播放列表：直接把文件读进 PSRAM（96KB 配置不再经内部堆 String）
  if(LittleFS.exists(NETRADIO_PATH))
  {
    File pf = LittleFS.open(NETRADIO_PATH, "r");
    if(pf)
    {
      char chunk[512];
      while(pf.available())
      {
        size_t got = pf.readBytes(chunk, sizeof(chunk));
        if(!got) break;
        bPlaylist.add(chunk, got);
      }
      pf.close();
    }
  }
  // 蜻蜓台表：已有 PSRAM 版生成器
  char *qt = nullptr; size_t qn = 0;
  if(qtfmTableTextTo(&qt, &qn)) bQtfm.add(qt, qn);
  // R224：四个 textarea 的数据源也全走 PSRAM 生成器，不再先在内部堆
  // 构造一份 String（最多 90KB 的频道表）再拷进 PSRAM。
  char *txt = nullptr; size_t txtLen = 0;
  if(favTextTo(&txt, &txtLen))       { bFavs.add(txt, txtLen);     free(txt); }
  if(ncTextSectionsTo(&txt, &txtLen)){ bNetconn.add(txt, txtLen);  free(txt); }
  if(podcastFeedTextTo(&txt, &txtLen)){ bPodfeeds.add(txt, txtLen); free(txt); }

  int bclk, lrc, dout;
  netRadioPins(bclk, lrc, dout);
  char bbuf[8], lbuf[8], dbuf[8], vbuf[8], blbuf[8], slbuf[8], brbuf[8];
  snprintf(bbuf, sizeof(bbuf), "%d", bclk);
  snprintf(lbuf, sizeof(lbuf), "%d", lrc);
  snprintf(dbuf, sizeof(dbuf), "%d", dout);
  snprintf(vbuf, sizeof(vbuf), "%d", netRadioVolume());
  snprintf(blbuf, sizeof(blbuf), "%d", netRadioBlankSeconds());
  snprintf(slbuf, sizeof(slbuf), "%d", netRadioSleepMinutes());
  snprintf(brbuf, sizeof(brbuf), "%d", netRadioBrightness());
  char scPort[8];
  snprintf(scPort, sizeof(scPort), "%d", subsonicPort());
  const int loop = netShareLoopMode();
  const int theme = netRadioTheme();
  const int board = netRadioBoard();

  // 小凭据字段仍走 webEscapeHtml（几十字节，内部堆无感）
  return webPage(pageNetRadio, pageNetRadioTitle, {
    {"title", pageNetRadioTitle},
    {"playlist", bPlaylist.c_str(), bPlaylist.length()},
    {"qtfmtabs", bQtfm.c_str(), bQtfm.length()},
    {"favs", bFavs.c_str(), bFavs.length()},
    {"netconn", bNetconn.c_str(), bNetconn.length()},
    {"podfeeds", bPodfeeds.c_str(), bPodfeeds.length()},
    {"bclk", bbuf}, {"lrc", lbuf}, {"dout", dbuf}, {"volume", vbuf},
    {"blank", blbuf}, {"sleep", slbuf}, {"brightness", brbuf},
    {"theme0", theme == 0 ? " SELECTED" : ""},
    {"theme1", theme == 1 ? " SELECTED" : ""},
    {"theme2", theme == 2 ? " SELECTED" : ""},
    {"theme3", theme == 3 ? " SELECTED" : ""},
    {"theme4", theme == 4 ? " SELECTED" : ""},
    {"theme5", theme == 5 ? " SELECTED" : ""},
    {"theme6", theme == 6 ? " SELECTED" : ""},
    {"board0", board == 0 ? " SELECTED" : ""},
    {"board1", board == 1 ? " SELECTED" : ""},
    {"loop0", loop == 0 ? " SELECTED" : ""},
    {"loop1", loop == 1 ? " SELECTED" : ""},
    {"loop2", loop == 2 ? " SELECTED" : ""},
    {"loop3", loop == 3 ? " SELECTED" : ""},
    {"smb_host", webEscapeHtml(netShareSmbHost())},
    {"smb_share", webEscapeHtml(netShareSmbShare())},
    {"smb_user", webEscapeHtml(netShareSmbUser())},
    {"smb_pass", webEscapeHtml(netShareSmbPass())},
    {"dav_url", webEscapeHtml(netShareDavUrl())},
    {"dav_user", webEscapeHtml(netShareDavUser())},
    {"dav_pass", webEscapeHtml(netShareDavPass())},
    {"sc_host", webEscapeHtml(subsonicHost())},
    {"sc_port", scPort},
    {"sc_user", webEscapeHtml(subsonicUser())},
    {"sc_pass", webEscapeHtml(subsonicPass())},
    {"sc_https", subsonicUseHttps() ? " CHECKED" : ""},
    {"sc_path", webEscapeHtml(subsonicPath())}
  }, {
    {"navigation", [](PsPageBuf &out) { webNavigation(out, "/netradio"); }}
  }, outLen);
}

// R191k 网络电视配置页：和网络播放页共用 pageStart/pageEnd 模板，顶部导航保持在
// 页面上方原位，频道列表作为下方表格框里的文本框出现，不再手写一份独立的 HTML。
static const char *webNetTVPage(size_t *outLen)
{
  static PsPageBuf bChan;
  bChan.len = 0; bChan.fail = false;
  char *ch = nullptr; size_t chLen = 0;
  if(netTvListTextTo(&ch, &chLen)) { bChan.add(ch, chLen); free(ch); }
  return webPage(pageNetTV, pageNetTVTitle, {
    {"title", pageNetTVTitle}, {"channels", bChan.c_str(), bChan.length()}
  }, {
    {"navigation", [](PsPageBuf &out) { webNavigation(out, "/nettv"); }}
  }, outLen);
}

// HTML for a successful save that includes a pin change: the device restarts
// to apply the new wiring, so point the user at the post-reboot page instead
// of a redirect that would race the reboot.
static void webNetRadioSavedPins(AsyncWebServerRequest *request,
                                 int bclk, int lrc, int dout)
{
  size_t len = 0;
  const char *page = webPage(pageNetRadioSaved, pageNetRadioTitle, {
    {"title", pageNetRadioTitle},
    {"bclk", String(bclk)}, {"lrc", String(lrc)}, {"dout", String(dout)}
  }, {}, &len);
  request->send(200, "text/html", (const uint8_t *)page, len);
}

static bool webNetRadioParsePins(AsyncWebServerRequest *request,
                                 int &bclk, int &lrc, int &dout)
{
  if(!request->hasParam("bclk", true) || !request->hasParam("lrc", true) ||
     !request->hasParam("dout", true))
    return(false);
  bclk = request->getParam("bclk", true)->value().toInt();
  lrc  = request->getParam("lrc", true)->value().toInt();
  dout = request->getParam("dout", true)->value().toInt();
  return(true);
}

static void webSetNetRadio(AsyncWebServerRequest *request)
{
  if(!webAllowWrite(request)) return;

  // 软重启（R126）：页面上先弹确认框，确认后才带 reboot=1 提交到这里。
  // 只安排重启，不做别的，返回一张等待页（12 秒后自动回首页）。
  if(request->hasParam("reboot", true))
  {
    netRadioRequestReboot(1200);
    String page = F("<!DOCTYPE HTML><HTML><HEAD><META CHARSET='utf-8'>"
                    "<META HTTP-EQUIV='refresh' CONTENT='12; URL=/'>"
                    "<TITLE>正在重启</TITLE></HEAD>"
                    "<BODY STYLE='font-family:sans-serif;padding:24px'>"
                    "<H1>正在重启…</H1>"
                    "<P>接收机已收到重启指令，大约 10 秒后自动回来；"
                    "设置、电台列表、收藏都不会丢。</P>"
                    "<P>12 秒后自动回到<A HREF='/'>首页</A>，没跳回去就手动刷新。</P>"
                    "</BODY></HTML>");
    request->send(200, "text/html; charset=utf-8", page);
    return;
  }

  // Volume applies immediately (no restart); invalid values are ignored so a
  // client without JS slider support cannot break the playlist save.
  if(request->hasParam("volume", true))
    netRadioSetVolume(request->getParam("volume", true)->value().toInt());

  // 屏幕亮度: the network screens' own value (0 = follow the radio's). Clamped
  // instead of rejected; it only affects the network desktop.
  if(request->hasParam("brightness", true))
  {
    long bri = request->getParam("brightness", true)->value().toInt();
    if(bri < 0) bri = 0;
    if(bri > 255) bri = 255;
    netRadioSetBrightness((int)bri);
  }

  // 界面主题: border colour of the network screens (0 赤 .. 6 紫).
  if(request->hasParam("nettheme", true))
  {
    const long t = request->getParam("nettheme", true)->value().toInt();
    if(t < 0 || t >= NETRADIO_THEME_COUNT)
      return request->send(400, "text/plain", "主题无效：只接受 0～6。");
    netRadioSetTheme((int)t);
  }

  // 音频输出板型: 0 本机 MAX98357 / 1 二合一 v2.2（PCM5102+NS4160）。
  if(request->hasParam("netboard", true))
  {
    const long b = request->getParam("netboard", true)->value().toInt();
    if(b < 0 || b > 1)
      return request->send(400, "text/plain", "板型无效：只接受 0 或 1。");
    netRadioSetBoard((int)b);
  }

  // 熄屏/休眠 timers: same values as the hold menu writes into "/netradio.cfg".
  // A missing field keeps the stored timer; an out-of-range value is rejected
  // instead of silently clearing it.
  if(request->hasParam("blank", true) || request->hasParam("sleep", true))
  {
    const int blankSec = request->hasParam("blank", true)
      ? request->getParam("blank", true)->value().toInt()
      : netRadioBlankSeconds();
    const int sleepMin = request->hasParam("sleep", true)
      ? request->getParam("sleep", true)->value().toInt()
      : netRadioSleepMinutes();
    if(!netRadioSetTimers(blankSec, sleepMin))
      return request->send(400, "text/plain",
                           "定时无效：熄屏填 0～90 秒且为 5 的倍数，休眠填 0、1 或 5～300 分钟。");
  }

  // 我的收藏（每行 名称,路径）：网页里可以增删改，保存立即生效，
  // 空文本等于清空收藏。
  if(request->hasParam("favs", true))
  {
    String favErr;
    if(!favSetText(request->getParam("favs", true)->value().c_str(), favErr))
      return request->send(400, "text/plain", "收藏没有保存：" + favErr);
  }

  // 网络共享（Samba / WebDAV / Subsonic 多连接）：一行一条，[分组] 分节。
  if(request->hasParam("netconn", true))
  {
    String ncErr;
    if(!ncSetText(request->getParam("netconn", true)->value().c_str(), ncErr))
      return request->send(400, "text/plain", "网络共享没有保存：" + ncErr);
    // 列表中选中的那条立即生效（清空后自然什么都不做）。
    for(int k = 0; k < NC_KIND_COUNT; k++)
      if(ncCount(k) > 0) ncApply(k, ncActive(k));
  }

  // 播客 subscriptions ("组名,URL" per line). An older cached page may still
  // post pod_url only; that becomes a single subscription.
  if(request->hasParam("podfeeds", true))
  {
    if(!podcastSetFeedText(request->getParam("podfeeds", true)->value().c_str()))
      return request->send(400, "text/plain",
                           "播客订阅无效：每行 组名,URL，URL 必须 http:// 或 https:// 开头，最多 99 个订阅。");
  }
  else if(request->hasParam("pod_url", true))
    netRadioSetPodcastUrl(request->getParam("pod_url", true)->value().c_str());

  // Samba/WebDAV settings: applied at once, no restart needed.
  {
    // Copy the fields first: .c_str() of a temporary String would die at the
    // end of each expression.
    String smbHost = request->hasParam("smb_host", true)
      ? request->getParam("smb_host", true)->value() : "";
    String smbShare = request->hasParam("smb_share", true)
      ? request->getParam("smb_share", true)->value() : "";
    String smbUser = request->hasParam("smb_user", true)
      ? request->getParam("smb_user", true)->value() : "";
    String smbPass = request->hasParam("smb_pass", true)
      ? request->getParam("smb_pass", true)->value() : "";
    String davUrl = request->hasParam("dav_url", true)
      ? request->getParam("dav_url", true)->value() : "";
    String davUser = request->hasParam("dav_user", true)
      ? request->getParam("dav_user", true)->value() : "";
    String davPass = request->hasParam("dav_pass", true)
      ? request->getParam("dav_pass", true)->value() : "";

    // Play order of the network playlist (0 全部 / 1 单曲 / 2 随机).
    if(request->hasParam("loop", true))
    {
      long mode = request->getParam("loop", true)->value().toInt();
      netShareSetLoopMode((int)mode);
    }
    // 老版页面的单个 Samba/WebDAV 表单已经换成 netconn 文本框；这里只在
    // 页面确实提交了老字段时才写，避免每次保存把当前连接清空。
    if(request->hasParam("smb_host", true) || request->hasParam("dav_url", true))
    {
      if(!netShareConfigSave(smbHost.c_str(), smbShare.c_str(), smbUser.c_str(),
                             smbPass.c_str(), davUrl.c_str(), davUser.c_str(),
                             davPass.c_str()))
        return request->send(400, "text/plain",
                             "配置无效：值里不能包含「|」或换行符。");
    }
  }

  // Subsonic server: address, port, account, HTTPS flag and path prefix.
  // sc_host is always submitted by the form, so a missing one means an older
  // page (or another client) that must not clear the stored settings.
  if(request->hasParam("sc_host", true))
  {
    String scHost = request->getParam("sc_host", true)->value();
    String scUser = request->hasParam("sc_user", true)
      ? request->getParam("sc_user", true)->value() : "";
    String scPass = request->hasParam("sc_pass", true)
      ? request->getParam("sc_pass", true)->value() : "";
    String scPath = request->hasParam("sc_path", true)
      ? request->getParam("sc_path", true)->value() : "";
    long scPort = request->hasParam("sc_port", true)
      ? request->getParam("sc_port", true)->value().toInt() : 4533;
    bool scHttps = request->hasParam("sc_https", true);
    if(!subsonicConfigSave(scHost.c_str(), (int)scPort, scUser.c_str(),
                           scPass.c_str(), scHttps, scPath.c_str()))
      return request->send(400, "text/plain",
                           "Subsonic 配置无效：值里不能包含「|」或换行符。");
  }

  int bclk, lrc, dout;
  bool pinsGiven = webNetRadioParsePins(request, bclk, lrc, dout);
  if(pinsGiven && !netRadioSetPins(bclk, lrc, dout))
    return request->send(400, "text/plain",
                         "引脚无效：三个 GPIO 必须都在 1~48 之间且互不相同。");

  if(!request->hasParam("playlist", true))
  {
    if(pinsGiven) return webNetRadioSavedPins(request, bclk, lrc, dout);
    return request->send(400, "text/plain", "Missing playlist field.");
  }

  const String &playlist = request->getParam("playlist", true)->value();

  // Keep the file comfortably inside the LittleFS partition. 1000 stations at
  // ~100 bytes each stay well under this.
  if(playlist.length() > 512U * 1024U)
    return request->send(413, "text/plain; charset=utf-8",
                         "播放列表过大，请精简到 512 KB 以内。");

  // Count stations and groups exactly like the receiver: empty lines, #
  // comments and "[组名]" lines do not take a station slot. The limits are
  // NETRADIO_MAX_STATIONS in total, NETRADIO_MAX_GROUPS groups and
  // NETRADIO_MAX_PER_GROUP stations per group; a larger list is refused here
  // instead of being silently truncated on load.
  {
    String groupNames[NETRADIO_MAX_GROUPS];
    int groupCounts[NETRADIO_MAX_GROUPS];
    int groupCount = 0;
    String curGroup = "未分组";
    int stations = 0;
    String error;
    int start = 0;
    while(start < (int)playlist.length() && !error.length())
    {
      int eol = playlist.indexOf('\n', start);
      String line = (eol < 0) ? playlist.substring(start)
                              : playlist.substring(start, eol);
      start = (eol < 0) ? (int)playlist.length() : eol + 1;
      line.trim();
      if(!line.length() || line[0] == '#') continue;
      if(line[0] == '[' && line[line.length() - 1] == ']')
      {
        String name = line.substring(1, line.length() - 1);
        name.trim();
        curGroup = name.length() ? name : String("未分组");
        continue;
      }
      if(line.indexOf(',') < 0) continue;
      stations++;

      int g = 0;
      for(; g < groupCount; g++)
        if(groupNames[g] == curGroup) break;
      if(g == groupCount)
      {
        if(groupCount >= NETRADIO_MAX_GROUPS)
        {
          error = "分组超过 " + String(NETRADIO_MAX_GROUPS) +
                  " 个，请先合并或删除一些分组。";
          break;
        }
        groupNames[groupCount] = curGroup;
        groupCounts[groupCount] = 0;
        groupCount++;
      }
      if(++groupCounts[g] > NETRADIO_MAX_PER_GROUP)
      {
        error = "分组「" + curGroup + "」超过 " +
                String(NETRADIO_MAX_PER_GROUP) + " 台，请拆分或删除一些电台。";
        break;
      }
    }
    if(!error.length() && stations > NETRADIO_MAX_STATIONS)
      error = "电台太多：当前 " + String(stations) + " 台，最多 " +
              String(NETRADIO_MAX_STATIONS) + " 台。";
    if(error.length())
      return request->send(400, "text/plain; charset=utf-8", error);
  }

  // 蜻蜓FM 电台列表：独立分类，存自己的 /qtfm.txt，和上面的网络收音机列表互不影响。
  // 这一行一字不写（空表）时跳过，免得把已经下载好的电台列表清空。
  if(request->hasParam("qtfmtabs", true))
  {
    String tabs = request->getParam("qtfmtabs", true)->value();
    tabs.trim();
    if(tabs.length() > 0 && !qtfmSetTableText(tabs.c_str()))
      return request->send(400, "text/plain; charset=utf-8",
        "蜻蜓FM 电台列表没有保存：每行要写成 [组名]（分组行）+ 台名,URL，"
        "URL 必须是 http://lhttp.qingting.fm/live/<id>/64k.mp3；最多 16 组、1400 台。");
  }

  File file = LittleFS.open(NETRADIO_TEMP_PATH, "w");
  if(!file)
    return request->send(500, "text/plain", "无法写入播放列表文件。");
  file.print(playlist);
  file.close();

  if(!LittleFS.rename(NETRADIO_TEMP_PATH, NETRADIO_PATH))
  {
    LittleFS.remove(NETRADIO_TEMP_PATH);
    return request->send(500, "text/plain", "无法保存播放列表文件。");
  }

  // The player task reloads the list on its next loop pass.
  netRadioRequestReload();

  if(pinsGiven) return webNetRadioSavedPins(request, bclk, lrc, dout);
  request->redirect("/netradio");
}

// Explicit request errors leave the active operation's status unchanged.
static void webUpdatePage(AsyncWebServerRequest *request, const OtaStatus &status, int code)
{
  const bool busy = status.phase == OTA_CHECK_QUEUED || status.phase == OTA_QUEUED ||
                    status.phase == OTA_CONNECTING || status.phase == OTA_WRITING;
  const bool complete = status.phase == OTA_COMPLETE || status.phase == OTA_REBOOT_PENDING;
  const bool available = status.phase == OTA_AVAILABLE;
  const char *refresh = complete? pageUpdateComplete : busy? pageUpdateBusy : "";
  size_t len = 0;
  const char *page = webPage(pageUpdate, pageUpdateTitle, {
    {"title", pageUpdateTitle},
    {"message", status.message},
    {"action", available? "install" : "check"}, {"disabled", busy || complete? "DISABLED" : ""},
    {"button", available? "Update" : "Check for updates"}, {"refresh", refresh}
  }, {
    {"navigation", [](PsPageBuf &out) { webNavigation(out, "/update"); }}
  }, &len);
  if(!code) code = status.phase == OTA_FAILED? 400 : 200;
  AsyncWebServerResponse *response = request->beginResponse(code, "text/html", (const uint8_t *)page, len);
  if(!response) return request->send(503, "text/plain", "内存不足，请重试。");
  response->addHeader("Cache-Control", "no-store");
  response->addHeader("Connection", "close");
  request->send(response);
}

static PatchUpload *webPatchBegin(AsyncWebServerRequest *request)
{
  if(request->_tempObject) return static_cast<PatchUpload *>(request->_tempObject);
  PatchUpload *state = new(std::nothrow) PatchUpload();
  if(!state) return nullptr;
  request->_tempObject = state;
  request->onDisconnect([request, state]() {
    // Destroy the C++ upload context before the server frees _tempObject.
    request->_tempObject = nullptr;
    delete state;
  });
  if(!request->hasParam("slot", true) || !request->hasParam("action", true))
  {
    state->error = "Missing patch slot or action.";
    return state;
  }
  String slot = request->getParam("slot", true)->value();
  String action = request->getParam("action", true)->value();
  if(slot.length() != 1 || slot[0] < '0' || slot[0] > '3' ||
     action != "upload")
  {
    state->error = "Invalid patch slot or action.";
    return state;
  }
  uint8_t mode = PATCH_MODE_COUNT;
  if(request->hasParam("mode", true))
    for(uint8_t i = 0; i < PATCH_MODE_COUNT; i++)
      if(request->getParam("mode", true)->value() == patchModeNames[i]) mode = i;
  state->begin(slot[0] - '0', static_cast<PatchMode>(mode));
  return state;
}

static void webUploadPatch(AsyncWebServerRequest *request, const String &filename,
                           size_t index, uint8_t *data, size_t len, bool final)
{
  if(request->getResponse()) return;
  if(!webAllowWrite(request)) return;
  if(filename.isEmpty() && index == 0 && len == 0 && final) return;
  PatchUpload *state = webPatchBegin(request);
  if(!state) return request->send(503, "text/plain", "Not enough memory to process the patch set.");
  if(state->error) return;
  if(index == 0)
  {
    String extension = filename;
    extension.toLowerCase();
    if(!extension.endsWith(".bin"))
    {
      state->error = "Upload exactly one .bin patch file.";
      return;
    }
  }

  state->write(index, data, len, final);
}

static void webPatchesComplete(AsyncWebServerRequest *request)
{
  if(!webAllowWrite(request)) return;
  if(request->getResponse()) return;
  if(request->hasParam("delete", true))
  {
    PatchUpload *state = static_cast<PatchUpload *>(request->_tempObject);
    if(state)
    {
      // Discard any uploaded file and release its reservation before deletion.
      state->error = "Upload discarded.";
      state->finish();
    }
    const char *error = nullptr;
    String slot = request->hasParam("slot", true)? request->getParam("slot", true)->value() : "";
    if(slot.length() != 1 || slot[0] < '1' || slot[0] > '3') error = "Invalid patch slot.";
    else patchesDelete(slot[0] - '0', error);
    if(error) return request->send(400, "text/plain", error);
    return request->redirect("/patches");
  }
  if(!request->_tempObject)
  {
    if(!request->hasParam("slot", true) || !request->hasParam("action", true))
      return request->send(400, "text/plain", "Missing patch slot or action.");
    String slot = request->getParam("slot", true)->value();
    String action = request->getParam("action", true)->value();
    const char *error = nullptr;
    if(slot.length() != 1 || slot[0] < '0' || slot[0] > '3') error = "Invalid patch slot.";
    else if(action == "select") patchesRequestSelection(slot[0] - '0', error);
    else error = "Upload one complete .bin patch.";
    if(error) return request->send(400, "text/plain", error);
    return request->redirect("/patches");
  }
  PatchUpload *state = static_cast<PatchUpload *>(request->_tempObject);
  state->finish();
  if(state->error)
    return request->send(400, "text/plain", state->error);
  request->redirect("/patches");
}

static void webPatchesPage(AsyncWebServerRequest *request)
{
  if(!webIsAuthenticated(request)) return request->requestAuthentication();
  bool busy;
  uint8_t selected;
  patchesSnapshot(selected, busy);
  size_t len = 0;
  const char *page = webPage(pagePatches, pagePatchesTitle, {
    {"title", pagePatchesTitle}, {"busy", busy? pagePatchesBusy : ""},
    {"disabled", busy? "DISABLED" : ""}
  }, {
    {"navigation", [](PsPageBuf &out) { webNavigation(out, "/patches"); }},
    {"options", [&](PsPageBuf &out) {
      for(uint8_t slot = 0; slot <= PATCH_SET_COUNT; slot++)
      {
        if(slot && !patchesModes(slot)) continue;
        pageAppend(out, pagePatchOption, {
          {"value", String(slot)}, {"selected", slot == selected? "SELECTED" : ""}, {"label", patchSetNames[slot]}
        });
      }
    }},
    {"sets", [&](PsPageBuf &out) {
      for(uint8_t slot = 1; slot <= PATCH_SET_COUNT; slot++)
      {
        const char *disabled = busy || selected == slot? "DISABLED" : "";
        uint8_t modes = patchesModes(slot);
        String installed;
        for(uint8_t mode = 0; mode < PATCH_MODE_COUNT; mode++)
        {
          if(mode) installed += " · ";
          installed += patchModeNames[mode];
          installed += (modes & (1U << mode))? ": uploaded" : ": Default";
        }
        pageAppend(out, pagePatchSet, {
          {"slot", String(slot)}, {"name", patchSetNames[slot]}, {"installed", installed}, {"disabled", disabled}
        }, {
          {"options", [](PsPageBuf &out) {
            for(uint8_t mode = 0; mode < PATCH_MODE_COUNT; mode++)
              pageAppend(out, pagePatchOption, {
                {"value", patchModeNames[mode]}, {"selected", ""}, {"label", patchModeNames[mode]}
              });
          }},
          {"delete", [&](PsPageBuf &out) {
            if(modes) pageAppend(out, pagePatchDelete, {{"slot", String(slot)}, {"disabled", disabled}});
          }}
        });
      }
    }}
  }, &len);
  AsyncWebServerResponse *response = request->beginResponse(200, "text/html", (const uint8_t *)page, len);
  if(!response) return request->send(503, "text/plain", "内存不足，请重试。");
  response->addHeader("Cache-Control", "no-store");
  if(busy) response->addHeader("Refresh", "2; url=/patches");
  request->send(response);
}

//
// 导入 EiBi 时间表：上传的 eibi.txt 收进 PSRAM，解析成紧凑表，不写 flash。
// 网页任务只负责解析和排队，换表由主循环（eibiTick）完成，避免和查询抢内存。
//
static void webUploadEibi(AsyncWebServerRequest *request, const String &filename,
                          size_t index, uint8_t *data, size_t len, bool final)
{
  (void)final;
  if(request->getResponse()) return;
  if(!webAllowWrite(request)) return;

  if(index == 0)
  {
    String name = filename;
    name.toLowerCase();
    if(!name.endsWith(".txt"))
      return request->send(400, "text/plain", "请上传 eibi.txt 文本文件。");
    if(!eibiImportBegin(request->contentLength()))
      return request->send(503, "text/plain", "PSRAM 不足或已有导入任务。");
    // 浏览器中途取消/断线时释放半截文本，否则下一次导入会被当成“正在导入”。
    request->onDisconnect([]() { eibiImportAbort(); });
  }

  if(len && !eibiImportWrite(data, len))
  {
    eibiImportAbort();
    request->send(503, "text/plain", "PSRAM 不足，导入失败。");
  }
}

static void webEibiComplete(AsyncWebServerRequest *request)
{
  if(!webAllowWrite(request)) return;
  if(request->getResponse()) return;

  // 自定义下载源表单（普通 POST），和文件上传共用 /eibi。
  if(request->hasParam("action", true) &&
     request->getParam("action", true)->value() == "urls")
  {
    const char *error = nullptr;
    for(int i = 0; i < EIBI_URL_COUNT; i++)
    {
      char key[8];
      snprintf(key, sizeof(key), "url%d", i + 1);
      String url = request->hasParam(key, true)
                     ? request->getParam(key, true)->value() : String();
      url.trim();
      if(!eibiSetCustomUrl(i, url.c_str(), &error))
        return request->send(400, "text/plain", error);
    }
    return request->redirect("/eibi?sv=1");
  }

  // 必须真的带了一个文件才转换：防止浏览器没选文件时，把上一次残留的半截
  // 文本当成一次导入提交上去。
  if(!request->hasParam("eibi", true, true))
    return request->redirect("/eibi?err=1");

  const int entries = eibiImportCommit();
  if(entries <= 0)
    return request->redirect("/eibi?err=1");

  request->redirect("/eibi?ok=1");
}

static void webEibiPage(AsyncWebServerRequest *request)
{
  char status[48];
  const int entries = eibiEntryCount();
  if(entries > 0)
    snprintf(status, sizeof(status), "已加载 %d 条（PSRAM）", entries);
  else
    strlcpy(status, "未加载（重启后需重新导入）", sizeof(status));

  const char *note = "";
  if(request->hasParam("ok"))
    note = "上传成功。请到收音机『设置 → 手动 EiBi』按一下，才会转换/刷新台名。";
  else if(request->hasParam("err")) note = "导入失败：没有收到文件，或文件里没有可用的 EiBi 条目。";
  else if(request->hasParam("sv"))  note = "下载源已保存。";

  char urls[EIBI_URL_COUNT][EIBI_URL_LEN];
  for(int i = 0; i < EIBI_URL_COUNT; i++)
    eibiGetCustomUrl(i, urls[i], sizeof(urls[i]));

  size_t len = 0;
  const char *page = webPage(pageEibi, pageEibiTitle, {
    {"title", pageEibiTitle}, {"status", status}, {"note", note},
    {"url1", String(urls[0])}, {"url2", String(urls[1])}, {"url3", String(urls[2])}
  }, {
    {"navigation", [](PsPageBuf &out) { webNavigation(out, "/eibi"); }}
  }, &len);

  AsyncWebServerResponse *response = request->beginResponse(200, "text/html", (const uint8_t *)page, len);
  if(!response) return request->send(503, "text/plain", "内存不足，请重试。");
  response->addHeader("Cache-Control", "no-store");
  request->send(response);
}
