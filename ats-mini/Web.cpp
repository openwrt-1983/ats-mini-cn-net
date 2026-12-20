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
#include "NetDirect.h"
#include "Backup.h"
#include "StationNames.h"
#include "PageTemplate.h"
#include "PageCommon.h"
#include "PageStatus.h"
#include "PageMemory.h"
#include "PageConfig.h"
#include "PageDebug.h"    // R620: 独立调试页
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
#include "HeapTrace.h"
#include "NetTraffic.h"   // R624: 页脚网络收发速率

#include <new>
#include <mutex>
#include <atomic>
#include <WiFi.h>
#include <AsyncTCP.h>
#include <ESPAsyncWebServer.h>
#include <LittleFS.h>
#include <time.h>
#include <esp_heap_caps.h>
#include <esp32-hal-cpu.h>       // R541: getCpuFrequencyMhz()
#include <esp_timer.h>           // R541: 微秒级墙钟，用于 CPU 占用采样窗口
#include <freertos/FreeRTOS.h>
#include <freertos/idf_additions.h> // R541: ulTaskGetIdleRunTimeCounterForCore()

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
static void webSetDebug(AsyncWebServerRequest *request);   // R620
static void webSetNetRadio(AsyncWebServerRequest *request);
static void webSetMemories(AsyncWebServerRequest *request);
static void webBackupDownload(AsyncWebServerRequest *request);
static void webUploadBackup(AsyncWebServerRequest *request, const String &filename,
                            size_t index, uint8_t *data, size_t len, bool final);
static void webRestoreComplete(AsyncWebServerRequest *request);
static void webRestoreStatus(AsyncWebServerRequest *request);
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
static const char *webDebugPage(size_t *outLen);   // R620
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
// R655: web控制命令队列——async 线程只记编号，webTick 在主循环里执行真实动作
//（doVolume/rx I2C、netRadioStop 等必须在主任务跑，避免和 loop 并发打架）。
// 1=音量大 2=音量小 3=静音切换 4=播放 5=暂停 6=停止 7=音量拉条直接设定
// R678: 音量拉条目标值（0..NETRADIO_VOL_MAX），-1=无待处理；配合命令码 7 使用。
static std::atomic<int> pendingRadioCmd{-1};
static std::atomic<int> pendingNetVol{-1};

// R661: web控制的静音用「音量跳到0」实现（网播没有独立静音开关）。
// <0 = 未静音；>=0 = 静音前的音量（再点静音恢复到该值）。调音量自动解除静音。
static std::atomic<int> webNetMutePrev{-1};

// R661: web控制状态行文本，调试页静态渲染与 /radiostate 定时刷新共用一份。
// 音量显示网播那套（0..NETRADIO_VOL_MAX），不再是收音机的 x/63；播放时带歌名。
static void webRadioStateString(char *out, size_t cap)
{
  const int vol = netRadioVolume();
  const bool muted = (webNetMutePrev.load() >= 0);
  const int st = netRadioState();
  const char *state = (st == NETRADIO_PLAYING)
                      ? (netRadioPaused() ? "已暂停" : "播放中")
                      : (st == NETRADIO_CONNECTING ? "连接中" : "未播放");
  // 文件类（网盘/SMB/Subsonic）用文件名；电台用当前电台名。
  const char *label = netRadioFileLabel();
  if(!label || !*label)
  {
    const int cur = netRadioCurrent();
    label = (cur >= 0) ? netRadioName(cur) : "";
  }
  // R687: 末尾追加当前播放码率(kbps)与格式(MP3/WAV/FLAC/AAC/M4A...)，同样用 ｜ 分隔。
  const uint32_t br = netRadioAudioBitrate();
  const char *fmt = netRadioAudioFormat();
  char brbuf[16];
  // R695: 统一走 netRadioDisplayKbps()（标准档末位 ±3kbps 吸附），
  // 原来裸 (br+500)/1000 会把 320914 显示成 321。
  if(br > 0) snprintf(brbuf, sizeof(brbuf), "%lukbps", (unsigned long)netRadioDisplayKbps(br));
  else snprintf(brbuf, sizeof(brbuf), "--");
  // R688: 两行排版——第一行放音量/状态/码率/格式等数据，第二行单独放
  // 歌名/电台名/播客名（前面带 \n，页面用 white-space:pre-line 换行显示），
  // 名字过长由页面 word-break 自动折行，不再横向超出版面。
  snprintf(out, cap, "音量 %d/%d%s ｜ %s ｜ %s ｜ %s\n%s",
           vol, NETRADIO_VOL_MAX, muted ? "（静音）" : "", state,
           brbuf, (fmt && *fmt) ? fmt : "--",
           (label && *label) ? label : "");
}

// R619: 「保存并重启」按钮。HTTP 任务与主任务分属两个线程：webSetConfig 在
// configSettings.mutex 内把它和 pending 一起置位，webTick 在同一把锁内把
// 配置交出去落 NVS 后才消费它，避免配置还没写完就重启。
static std::atomic<bool> configRebootAfterSave{false};

static constexpr size_t BACKUP_UPLOAD_BUFFER_SIZE = 16U * 1024U;

struct BackupUploadState
{
  bool incomplete;
  bool tooLarge;
  bool failed;
  size_t limit;      // 本次上传允许的最大字节数（按 LittleFS 剩余空间算）
  uint8_t *buffer = nullptr;
  size_t buffered = 0;
  size_t received = 0;
  uint32_t startedAt = 0;
  ~BackupUploadState() { if(buffer) heap_caps_free(buffer); }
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
    htFree(bmp);
    bmp = nullptr;
  }
} screenshot;

static const char *webScreenshotAcquire()
{
  std::unique_lock<std::mutex> lock(screenshot.mutex);
  if(screenshot.bmp) return "A screenshot download is already in progress.";
  screenshot.bmp = (uint8_t *)htMalloc(HT_SCREENSHOT, BMP_FILE_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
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
    // R619: 配置已交给 prefsTickTime() 落 NVS，再给 netRadioTick 2 秒执行
    // 软重启（stopRequest 也会先停掉网络播放），保证"保存好了以后再重启"。
    if(configRebootAfterSave.exchange(false)) netRadioRequestReboot(2000);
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

  // R655/R656: 执行调试页排队的收音机命令，全部用设备菜单同款函数：
  // 音量 doVolume()（调音量自动解除静音、写 SI4732、落盘，R132 同口径）；
  // 静音是编码器短按同款的开/关切换；播放/暂停/停止对接网络播放菜单动作
  // （R656：netPlayerMenuPlay/netPlayerMenuStop = 菜单 PM_PLAY/PM_STOP 同一份，
  //  网页不再自写一套。停止走菜单「停止播放」全套：关播放页+回收浏览任务）。
  // 待机时芯片断电，doVolume 里的 rx.setVolume 由 SI4732 fork 的总线
  // 超时保护安全返回，只更新全局，唤醒后按新音量淡入。
  const int radioCmd = pendingRadioCmd.exchange(-1);
  if(radioCmd > 0)
  {
    switch(radioCmd)
    {
      // R661: web控制音量/静音改为「网络播放」那套——用户播网歌时调的直接就是
      // 网播音量（存 /netradio.cfg、0..NETRADIO_VOL_MAX），不再是收音机 SI4732
      // 的 doVolume/muteOn（播网歌时按它没反应，就是根因）。用菜单同款 netRadio*
      // 函数，立即生效并持久化。静音=音量跳0，记住原值；再点恢复。
      case 1:
      {
        webNetMutePrev.store(-1);   // 手动调音量即解除静音
        int v = netRadioVolume() + 1;
        if(v > NETRADIO_VOL_MAX) v = NETRADIO_VOL_MAX;
        netRadioSetVolume(v);
        break;
      }
      case 2:
      {
        webNetMutePrev.store(-1);
        int v = netRadioVolume() - 1;
        if(v < 0) v = 0;
        netRadioSetVolume(v);
        break;
      }
      case 3:
      {
        const int prev = webNetMutePrev.load();
        if(prev < 0) { webNetMutePrev.store(netRadioVolume()); netRadioSetVolume(0); }
        else { netRadioSetVolume(prev); webNetMutePrev.store(-1); }
        break;
      }
      // 播放：空闲/已暂停 → 菜单 PM_PLAY 起播当前或恢复；播放中保持不动
      case 4:
        if(netRadioState() != NETRADIO_PLAYING || netRadioPaused()) netPlayerMenuPlay();
        break;
      // 暂停：播放中 → 菜单 PM_PLAY 切到暂停；已暂停/空闲保持不动
      case 5:
        if(netRadioState() == NETRADIO_PLAYING && !netRadioPaused()) netPlayerMenuPlay();
        break;
      case 6: netPlayerMenuStop(); break;   // 停止 = 菜单「停止播放」全套
      // R678: 音量拉条——直接设到指定值(0..NETRADIO_VOL_MAX)，解除静音。
      // 拉到 0 即静音（网播无独立静音开关，音量 0 = 静音）；拉回非 0 自动恢复。
      case 7:
      {
        int v = pendingNetVol.exchange(-1);
        if(v >= 0)
        {
          if(v > NETRADIO_VOL_MAX) v = NETRADIO_VOL_MAX;
          webNetMutePrev.store(-1);          // 拖动拉条即解除静音记忆
          netRadioSetVolume(v);              // 菜单同款，立即生效并落盘 /netradio.cfg
        }
        break;
      }
    }
    redraw = true;   // 让设备屏幕立即反映音量/静音/播放状态变化
  }
  return redraw;
}

//
// Initialize internal web server
//
// Plain-text diagnostics for remote debugging: GET /log. The 运行日志 ring
// lives in PSRAM; this adds the live player state and the last failure, which
// are what usually explain why a file or a station would not play.
// R735: 改成由调用方传入 R706 的 8 槽缓冲——原函数内 `static PsPageBuf out` 是
// 全站唯一没纳入槽保护的页面缓冲：并发抓日志(网页自动刷新+curl)会互相覆盖，
// 且首次要 realloc ~20KB。由 handler 借空闲槽传入，稳态复用已分配 PSRAM=零 realloc。
static void webLogText(PsPageBuf &out)
{
  static const char *const stateName[3] = { "IDLE", "CONNECTING", "PLAYING" };
  static const char *const ownerName[4] = { "none", "share", "subsonic", "podcast" };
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
}

// R647: static fallbacks live in flash and do not borrow a PSRAM page slot.
static const char WEB_PAGE_OOM[] =
  "<!DOCTYPE html><html><head><meta charset=\"utf-8\">"
  "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
  "<title>ATS-Mini</title></head>"
  "<body style=\"font-family:sans-serif;padding:24px;line-height:1.6\">"
  "<h3>内存不足</h3>"
  "<p>设备扩展内存暂时不够，无法生成这个页面。请稍后重试，或先关闭"
  "正在播放的网络电台再刷新。</p>"
  "<p><a href=\"/\">返回首页</a></p></body></html>";
static const char WEB_PAGE_BUSY[] =
  "<!DOCTYPE html><html><head><meta charset=\"utf-8\">"
  "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
  "<title>ATS-Mini</title></head>"
  "<body style=\"font-family:sans-serif;padding:24px;line-height:1.6\">"
  "<h3>页面正在发送</h3><p>设备忙，请稍后重试。</p>"
  "<p><a href=\"/\">返回首页</a></p></body></html>";

// R706: every rendered page owns one slot until AsyncTCP destroys the response
// (normal completion or client disconnect). Never recycle a slot by age/count.
static PsPageBuf sPages[8];

static void webReleasePage(const uint8_t *content)
{
  for(auto &page : sPages)
    if(page.inUse && (const uint8_t *)page.p == content)
    {
      page.inUse = false;
      return;
    }
}

class WebPageResponse final : public AsyncProgmemResponse
{
  const uint8_t *_borrowed;
public:
  WebPageResponse(int code, const char *contentType, const uint8_t *content,
                  size_t len) :
    AsyncProgmemResponse(code, contentType, content, len), _borrowed(content) {}
  ~WebPageResponse() { webReleasePage(_borrowed); }
};

// Returns nullptr after sending a retryable error. The caller must not use the
// page pointer in that case: static fallbacks do not own a PSRAM slot.
static AsyncWebServerResponse *webPageResponse(AsyncWebServerRequest *request,
                                                const char *page, size_t len,
                                                const char *contentType,
                                                int code = 200)
{
  if(page == WEB_PAGE_BUSY || page == WEB_PAGE_OOM)
  {
    const bool oom = page == WEB_PAGE_OOM;
    AsyncWebServerResponse *retry = oom
      ? request->beginResponse(503, "text/html; charset=utf-8", WEB_PAGE_OOM)
      : request->beginResponse(503, "text/plain; charset=utf-8", "设备忙，请稍后重试。");
    if(retry)
    {
      retry->addHeader("Retry-After", "1");
      retry->addHeader("Cache-Control", "no-store");
      request->send(retry);
    }
    else
      request->send(503, "text/plain; charset=utf-8", "设备忙，请稍后重试。");
    return nullptr;
  }
  auto *response = new(std::nothrow) WebPageResponse(code, contentType,
                                                    (const uint8_t *)page, len);
  if(!response)
  {
    webReleasePage((const uint8_t *)page);
    AsyncWebServerResponse *retry = request->beginResponse(503, "text/plain; charset=utf-8", "设备忙，请稍后重试。");
    if(retry)
    {
      retry->addHeader("Retry-After", "1");
      retry->addHeader("Cache-Control", "no-store");
      request->send(retry);
    }
    else
      request->send(503, "text/plain; charset=utf-8", "设备忙，请稍后重试。");
    return nullptr;
  }
  response->addHeader("Cache-Control", "no-store");
  return response;
}

static void webSendPage(AsyncWebServerRequest *request, const char *page,
                        size_t len, const char *contentType = "text/html")
{
  AsyncWebServerResponse *response = webPageResponse(request, page, len, contentType);
  if(response) request->send(response);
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
    webSendPage(request, page, len);
  });

  server.on("/memory", HTTP_GET, [] (AsyncWebServerRequest *request) {
    if(!webIsAuthenticated(request)) return request->requestAuthentication();
    size_t len = 0;
    const char *page = webMemoryPage(&len);
    webSendPage(request, page, len);
  });
  server.on("/memory", HTTP_POST, webSetMemories);

  server.on("/config", HTTP_ANY, [] (AsyncWebServerRequest *request) {
    if(!webIsAuthenticated(request)) return request->requestAuthentication();
    size_t len = 0;
    const char *page = webConfigPage(&len);
    webSendPage(request, page, len);
  });

  // R620: 独立调试页（堆统计钩子 + 音频输出接线），原两处控件保留。
  server.on("/debug", HTTP_GET, [] (AsyncWebServerRequest *request) {
    if(!webIsAuthenticated(request)) return request->requestAuthentication();
    size_t len = 0;
    const char *page = webDebugPage(&len);
    webSendPage(request, page, len, "text/html; charset=utf-8");
  });
  server.on("/debug", HTTP_POST, webSetDebug);

  server.on("/wifi", HTTP_GET, [] (AsyncWebServerRequest *request) {
    if(!webIsAuthenticated(request)) return request->requestAuthentication();
    size_t len = 0;
    const char *page = webWiFiPage(&len);
    webSendPage(request, page, len);
  });
  server.on("/wifi", HTTP_POST, webSetWiFi);

  // R662: 扫描附近 WiFi，给 Wi-Fi 页「扫描」按钮用。同步扫描一次（约 1~3 秒），
  // 返回「SSID\tRSSI」逐行文本；前端点某个 SSID 填到第一个空的 SSID 框。
  // 只读：不改网络配置、不触发连接，和网络状态机互不影响。
  server.on("/wifiscan", HTTP_GET, [] (AsyncWebServerRequest *request) {
    if(!webIsAuthenticated(request)) return request->requestAuthentication();
    String out;
    int16_t n = WiFi.scanNetworks();   // 同步扫描（含隐藏 SSID 取决于系统设置）
    for(int16_t i = 0; i < n; ++i)
    {
      String ssid = WiFi.SSID(i);
      if(!ssid.length()) continue;     // 隐藏网络的空 SSID 跳过
      ssid.replace("\t", " ");         // 前端按 tab 分段，去掉 SSID 里的 tab
      ssid.replace("\n", " ");
      out += ssid;
      out += '\t';
      out += String(WiFi.RSSI(i));
      out += '\n';
    }
    request->send(200, "text/plain; charset=utf-8", out);
  });

  // R690: 网页「探测数据胶囊 UA」按钮。POST 启后台探测（候选 UA 依次发
  // 只读 PROPFIND Depth:0），GET 轮询：IDLE / RUNNING / DONE+结果文本。
  // 不改任何配置；探测任务 15KB 栈跑在独立后台任务里（web 任务栈不够 TLS）。
  server.on("/davua", HTTP_POST, [] (AsyncWebServerRequest *request) {
    if(!webAllowWrite(request)) return;
    if(!request->hasParam("url", true))
      return request->send(400, "text/plain; charset=utf-8", "缺少数据胶囊地址。");
    String url = request->getParam("url", true)->value();
    String user = request->hasParam("user", true) ? request->getParam("user", true)->value() : "";
    String pass = request->hasParam("pass", true) ? request->getParam("pass", true)->value() : "";
    String ua = request->hasParam("ua", true) ? request->getParam("ua", true)->value() : "";
    url.trim(); user.trim(); pass.trim(); ua.trim();
    if(!url.length())
      return request->send(400, "text/plain; charset=utf-8", "数据胶囊地址为空。");
    if(!netShareDavUaProbeStart(url.c_str(), user.c_str(), pass.c_str(), ua.c_str()))
      return request->send(409, "text/plain; charset=utf-8",
                           "探测没开始：正在探测中，或设备内部堆不足（先停止播放再试）。");
    request->send(200, "text/plain; charset=utf-8", "STARTED");
  });
  server.on("/davua", HTTP_GET, [] (AsyncWebServerRequest *request) {
    if(!webIsAuthenticated(request)) return request->requestAuthentication();
    const int st = netShareDavUaProbeState();
    if(st == 1) return request->send(200, "text/plain; charset=utf-8", "RUNNING");
    if(st != 2) return request->send(200, "text/plain; charset=utf-8", "IDLE");
    request->send(200, "text/plain; charset=utf-8",
                  String("DONE\n") + netShareDavUaProbeResult());
  });

  server.on("/netradio", HTTP_GET, [] (AsyncWebServerRequest *request) {
    if(!webIsAuthenticated(request)) return request->requestAuthentication();
    size_t len = 0;
    const char *page = webNetRadioPage(&len);
    // R222: 零复制流式发送，PSRAM 缓冲不在内部堆复制一份
    webSendPage(request, page, len);
  });
  server.on("/netradio", HTTP_POST, webSetNetRadio);

  // R191k 网络电视：分组/频道列表配置页（像网络收音机 /netradio 一样）。
  // 四段格式："分组|频道名|视频URL|音频URL"，音频留空（音频随 /av 同一条流）。
  server.on("/nettv", HTTP_GET, [] (AsyncWebServerRequest *request) {
    if(!webIsAuthenticated(request)) return request->requestAuthentication();
    size_t len = 0;
    const char *page = webNetTVPage(&len);
    webSendPage(request, page, len, "text/html; charset=utf-8");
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
    // R735: 与全站其它页面一致，借 R706 的 8 槽缓冲——稳态零 realloc、并发抓日志
    // 各用各的槽不互相覆盖；WebPageResponse 析构时自动 webReleasePage 归还。
    PsPageBuf *slot = nullptr;
    for(auto &c : sPages) if(!c.inUse) { slot = &c; break; }
    if(!slot)
    {
      AsyncWebServerResponse *retry = request->beginResponse(503, "text/plain; charset=utf-8", "设备忙，请稍后重试。");
      if(retry) { retry->addHeader("Retry-After", "1"); request->send(retry); }
      else request->send(503, "text/plain; charset=utf-8", "设备忙，请稍后重试。");
      return;
    }
    slot->inUse = true;
    webLogText(*slot);
    AsyncWebServerResponse *resp = webPageResponse(request, slot->c_str(), slot->len,
                                                   "text/plain; charset=utf-8");
    if(resp) request->send(resp);
  });

  // R661: 调试页 web控制状态行的局部刷新源——只回一行纯文本（网播音量/静音/
  // 播放状态/歌名），给页面 JS 每 2 秒拉一次，解决「播歌了但网页一直显示未播放」。
  server.on("/radiostate", HTTP_GET, [] (AsyncWebServerRequest *request) {
    if(!webIsAuthenticated(request)) return request->requestAuthentication();
    char state[256];
    webRadioStateString(state, sizeof(state));
    request->send(200, "text/plain; charset=utf-8", state);
  });

  // R560/R618: 逐模块堆占用明细。打过 tag 的模块是板子实时实测值，
  // 未归类部分是"系统总量-打tag合计"的差额推算（日志里拿不到逐笔归因）。
  // R618: 路由始终注册（不再编译期裁剪）；钩子未启用时 htReport 返回提示文本。
  server.on("/heap", HTTP_GET, [] (AsyncWebServerRequest *request) {
    if(!webIsAuthenticated(request)) return request->requestAuthentication();
    const size_t cap = 8 * 1024;
    char *buf = (char *)heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if(!buf) buf = (char *)malloc(cap);
    if(!buf) return request->send(503, "text/plain", "no memory for heap report");
    size_t n = htReport(buf, cap);
    AsyncWebServerResponse *resp = request->beginResponse(
      200, "text/plain; charset=utf-8", (const uint8_t *)buf, n);
    if(!resp) { free(buf); return request->send(503, "text/plain", "no memory for response"); }
    request->onDisconnect([buf](){ free(buf); });
    resp->addHeader("Cache-Control", "no-store");
    request->send(resp);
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
  server.on("/restore/status", HTTP_GET, webRestoreStatus);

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

static bool backupUploadFlush(AsyncWebServerRequest *request, BackupUploadState *state)
{
  if(!state->buffered) return true;
  if(!request->_tempFile ||
     request->_tempFile.write(state->buffer, state->buffered) != state->buffered)
  {
    state->failed = true;
    state->incomplete = false;
    request->_tempFile.close();
    LittleFS.remove(BACKUP_TMP_PATH);
    return false;
  }
  state->buffered = 0;
  return true;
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
    state->received = 0;
    state->buffered = 0;
    state->startedAt = millis();
    if(state->incomplete)
      state->buffer = static_cast<uint8_t *>(heap_caps_malloc(
        BACKUP_UPLOAD_BUFFER_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if(!state->incomplete) state->failed = true;
  }

  BackupUploadState *state = static_cast<BackupUploadState *>(request->_tempObject);
  if(!state) return;

  if(len) state->received += len;
  if(request->_tempFile && len)
  {
    if((index + len) > state->limit)
    {
      state->tooLarge = true;
      state->incomplete = false;
      request->_tempFile.close();
      LittleFS.remove(BACKUP_TMP_PATH);
    }
    else if(state->buffer)
    {
      // R725: 先累积到 16KB 再写 Flash，避免每个 TCP 分片都调用 File.write。
      while(len)
      {
        const size_t space = BACKUP_UPLOAD_BUFFER_SIZE - state->buffered;
        const size_t take = len < space ? len : space;
        memcpy(state->buffer + state->buffered, data, take);
        state->buffered += take;
        data += take;
        len -= take;
        if(state->buffered == BACKUP_UPLOAD_BUFFER_SIZE &&
           !backupUploadFlush(request, state)) break;
      }
    }
    else if(request->_tempFile.write(data, len) != len)
    {
      state->failed = true;
      state->incomplete = false;
      request->_tempFile.close();
      LittleFS.remove(BACKUP_TMP_PATH);
    }
  }

  if(final && request->_tempFile)
  {
    backupUploadFlush(request, state);
    request->_tempFile.close();
  }
  if(final)
  {
    state->incomplete = false;
    if(!state->tooLarge && !state->failed)
      sysLog("web", "配置上传完成 bytes=%lu 用时=%lums",
             (unsigned long)state->received,
             (unsigned long)(millis() - state->startedAt));
  }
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

  String message;
  int code = 200;
  if(error)
  {
    message = error;
    code = 400;
  }
  else
  {
    // R724: 提交后立即回执。解析和写盘由主任务 backupTick() 完成，Web
    // 任务不能同步等待，否则 AsyncTCP 单任务会被独占，页面像卡死一样。
    // 导入明细仍由 backupTick() 写入 /log，断开浏览器也不会丢失。
    message = "配置文件已接收，设备正在导入并会自动重启，请勿断电。";
    message += "导入明细可在设备日志中查看。";
  }

  size_t len = 0;
  const char *page = webPage(pageRestore, pageRestoreTitle, {
    {"title", pageRestoreTitle}, {"message", message}
  }, {
    {"navigation", [](PsPageBuf &out) { webNavigation(out, "/config"); }}
  }, &len);
  AsyncWebServerResponse *response = webPageResponse(request, page, len, "text/html", code);
  if(!response) return;
  response->addHeader("Connection", "close");
  request->send(response);
  // R654：结果页已发出，告知 backupTick() 解析完成后重启提前到 ~1.5s
  backupRestoreWebSubmitted();
}

static void webRestoreStatus(AsyncWebServerRequest *request)
{
  if(!webIsAuthenticated(request)) return request->requestAuthentication();

  String message;
  const bool running = backupRestorePending();
  if(running)
  {
    message = "设备正在导入配置，请稍候，不要断电。";
  }
  else if(backupRestoreDone())
  {
    // 【阿龙硬性要求，勿改】导入成功后的结果窗口必须显示条数：
    //   "已导入 N 项设置" = 成功条数（backupRestoreApplied()）
    //   "跳过 M 行无法识别的内容" = 失败/跳过条数（backupRestoreSkipped()）
    // 这两项一个都不能删、不能改名、不能改成只说"导入成功"。
    // 结果页 /restore/status 由 PageConfig.h 的 pageRestore 轮询显示，
    // 改动此分支或前端显示前，务必先确认成功/失败条数仍会出现在窗口里。
    message = "已导入 " + String(backupRestoreApplied()) + " 项设置";
    if(backupRestoreSkipped())
      message += "，跳过 " + String(backupRestoreSkipped()) + " 行无法识别的内容";
    message += "。设备将在几秒内自动重启，重启后按新的设置工作。";
  }
  else if(backupRestoreError())
  {
    message = backupRestoreError();
  }
  else
  {
    message = "没有正在进行的配置导入。";
  }

  AsyncWebServerResponse *response = request->beginResponse(
    200, "text/plain; charset=utf-8", message);
  if(!response) return;
  response->addHeader("Cache-Control", "no-store");
  response->addHeader("X-Restore-State", running ? "running" : "done");
  request->send(response);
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

  // R622: 堆统计调试钩子已迁到独立调试页 /debug（webDebugSave）统一管理。
  // 设置页不再有该勾选框，故此处不再 htRtcSet——否则每次保存设置页都会
  // 因缺 heaptrace 参数误把调试页刚打开的钩子关掉。钩子开关只走 /debug。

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

  bool saveAndReboot = request->hasParam("configreboot", true);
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
    // R619: 与 pending 在同一把锁内置位，webTick 处理完这一批配置后消费。
    if(saveAndReboot) configRebootAfterSave = true;
  }

  // R619: 点「保存并重启」时返回等待页，不跳回 /config——设备马上要断网，
  // 跳回去只会让用户对着一张正在消失的页面。
  if(saveAndReboot)
  {
    String page = F("<!DOCTYPE HTML><HTML><HEAD><META CHARSET='utf-8'>"
                    "<META HTTP-EQUIV='refresh' CONTENT='14; URL=/'>"
                    "<TITLE>正在保存并重启</TITLE></HEAD>"
                    "<BODY STYLE='font-family:sans-serif;padding:24px'>"
                    "<H1>正在保存并重启…</H1>"
                    "<P>设置已写好，约 2 秒后接收机自动软件重启，约 10 秒后回来；"
                    "堆统计开关在重启后生效。</P>"
                    "<P>14 秒后自动回到<A HREF='/'>首页</A>，没跳回去就手动刷新。</P>"
                    "</BODY></HTML>");
    request->send(200, "text/html; charset=utf-8", page);
    return;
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
  for(int j=0 ; j<MAX_WIFI_NETWORKS ; j++)   // R539: 校验全部 9 个槽位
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
  for(int j=0 ; j<MAX_WIFI_NETWORKS ; j++)   // R539: 保存全部 9 个槽位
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

// R541: 页脚 CPU 数值。频率用 Arduino 官方 getCpuFrequencyMhz()；占用率用
// ESP-IDF FreeRTOS 运行时间统计（sdkconfig 已开 CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS）
// 的两个核 Idle 任务计数器，按「本次页面生成 - 上次页面生成」的窗口现算，
// 因此每次刷新都会变，不是固定值。运行时间计数器单位=微秒（ESP_TIMER 时钟源）。
static void webCpuStats(char *mhzBuf, size_t mhzLen,
                        char *usedBuf, size_t usedLen,
                        char *freeBuf, size_t freeLen)
{
  snprintf(mhzBuf, mhzLen, "%lu", (unsigned long)getCpuFrequencyMhz());

  static int64_t sLastUs = 0;
  static uint32_t sLastIdle[2] = {0, 0};
  static uint32_t sBusyPercent = 0;

#if !CONFIG_FREERTOS_SMP && CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS
  const int64_t nowUs = esp_timer_get_time();
  const uint32_t idle[2] = {
    ulTaskGetIdleRunTimeCounterForCore(0),
    ulTaskGetIdleRunTimeCounterForCore(1)
  };
  if(sLastUs == 0)
  {
    sLastUs = nowUs;
    sLastIdle[0] = idle[0]; sLastIdle[1] = idle[1];
  }
  else if(nowUs > sLastUs)
  {
    const uint64_t spanUs = (uint64_t)(nowUs - sLastUs);
    // 刷新太快时窗口太短，沿用上一次结果，避免抖动/除零。
    if(spanUs >= 200000ULL)
    {
      // uint32 减法天然处理 32 位计数器回绕。
      const uint32_t d0 = idle[0] - sLastIdle[0];
      const uint32_t d1 = idle[1] - sLastIdle[1];
      const uint64_t idleUs = (uint64_t)d0 + (uint64_t)d1;
      const uint64_t capacityUs = spanUs * 2ULL;   // ESP32-S3 双核
      const uint64_t busyUs = (idleUs >= capacityUs) ? 0ULL : (capacityUs - idleUs);
      uint64_t pct = (busyUs * 100ULL + capacityUs / 2ULL) / capacityUs;
      if(pct > 100ULL) pct = 100ULL;
      sBusyPercent = (uint32_t)pct;
      sLastUs = nowUs;
      sLastIdle[0] = idle[0]; sLastIdle[1] = idle[1];
    }
  }
#endif

  snprintf(usedBuf, usedLen, "%lu", (unsigned long)sBusyPercent);
  snprintf(freeBuf, freeLen, "%lu", (unsigned long)(100U - sBusyPercent));
}

// R224 + R706：所有页面（含 /memory 的 260KB 表格）统一 PSRAM 渲染 +
// 零复制发送。每块按需翻倍扩容；响应结束/断连前保持占用，绝不覆盖在途页。
static const char *webPage(const char *body, const char *title,
                           std::initializer_list<PageValue> values,
                           std::initializer_list<PageFragment> fragments,
                           size_t *outLen)
{
  PsPageBuf *acquired = nullptr;
  for(auto &candidate : sPages)
    if(!candidate.inUse) { acquired = &candidate; break; }
  if(!acquired)
  {
    if(outLen) *outLen = sizeof(WEB_PAGE_BUSY) - 1;
    return WEB_PAGE_BUSY;
  }
  acquired->inUse = true;
  PsPageBuf &page = *acquired;
  page.len = 0; page.fail = false;   // 只复用已归还的 PSRAM 缓冲，不释放
  pageAppend(page, pageStart, {{"title", title}});
  pageAppend(page, body, values, fragments);
  multi_heap_info_t heap, psram;
  heap_caps_get_info(&heap, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  heap_caps_get_info(&psram, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  char hb[32], hf[32], pb[32], pf[32];
  char cm[16], cu[8], cf[8];
  char nu[16], nd[16];
  snprintf(hb, sizeof(hb), "%.1f", heap.total_allocated_bytes / 1024.0);
  snprintf(hf, sizeof(hf), "%.1f", heap.total_free_bytes / 1024.0);
  snprintf(pb, sizeof(pb), "%.1f", psram.total_allocated_bytes / 1024.0);
  snprintf(pf, sizeof(pf), "%.1f", psram.total_free_bytes / 1024.0);
  webCpuStats(cm, sizeof(cm), cu, sizeof(cu), cf, sizeof(cf));
  // R624: 页脚网络行——SSID 取当前连接，上传/下载取 NetTraffic 每秒速率。
  // SSID 有 HTML 特殊字符风险，先做实体转义；未联网显示 "--"。
  String netSsid;
  if(WiFi.status() == WL_CONNECTED) netSsid = WiFi.SSID();
  if(!netSsid.length()) netSsid = "--";
  netSsid.replace("&", "&amp;"); netSsid.replace("<", "&lt;"); netSsid.replace(">", "&gt;");
  snprintf(nu, sizeof(nu), "%u", (unsigned)netTrafficUpKbps());
  snprintf(nd, sizeof(nd), "%u", (unsigned)netTrafficDownKbps());
  pageAppend(page, pageEnd, {
    {"heap_used", hb, strlen(hb)}, {"heap_free", hf, strlen(hf)},
    {"psram_used", pb, strlen(pb)}, {"psram_free", pf, strlen(pf)},
    {"cpu_mhz", cm, strlen(cm)}, {"cpu_used", cu, strlen(cu)},
    {"cpu_free", cf, strlen(cf)},
    {"net_ssid", netSsid.c_str(), netSsid.length()},
    {"net_up", nu, strlen(nu)}, {"net_down", nd, strlen(nd)}
  });
  // R647 审查修复（L21）：PSRAM 耗尽时不再返回空串——原先调用者会照常
  // send(200) 发空白页，用户只看到白屏不知所措。返回一个纯静态兜底页
  // （字面量在 flash，不占 RAM/PSRAM），至少给出可读的提示。
  if(page.fail)
  {
    page.inUse = false;
    if(outLen) *outLen = sizeof(WEB_PAGE_OOM) - 1;
    return(WEB_PAGE_OOM);
  }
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
    {"half_step", halfStep? "CHECKED" : ""}, {"zoom", zoom? "CHECKED" : ""},
    {"heaptrace", htRtcOn()? "CHECKED" : ""}  // R618: 读 RTC（重启后生效的意图值）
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

// R620: 独立调试页渲染。钩子的"意图值"读 RTC（htRtcOn），接线/板型读现有
// netRadio* 接口，占位符与 PageDebug.h 一一对应。整页仍走 webPage 的 PSRAM
// 缓冲，不额外占内部堆。
static const char *webDebugPage(size_t *outLen)
{
  int bclk, lrc, dout;
  netRadioPins(bclk, lrc, dout);
  char bbuf[8], lbuf[8], dbuf[8];
  snprintf(bbuf, sizeof(bbuf), "%d", bclk);
  snprintf(lbuf, sizeof(lbuf), "%d", lrc);
  snprintf(dbuf, sizeof(dbuf), "%d", dout);
  const int board = netRadioBoard();
  // R657: CPU 变频配置（mode + 4 阈值，已持久化）——填调试页占位符。
  int cpuMode=0, cpuT80up=0, cpuT160dn=0, cpuT160up=0, cpuT240dn=0;
  netRadioCpuConfig(cpuMode, cpuT80up, cpuT160dn, cpuT160up, cpuT240dn);
  char t80buf[8], t160dbuf[8], t160ubuf[8], t240dbuf[8];
  snprintf(t80buf,  sizeof(t80buf),  "%d", cpuT80up);
  snprintf(t160dbuf, sizeof(t160dbuf), "%d", cpuT160dn);
  snprintf(t160ubuf, sizeof(t160ubuf), "%d", cpuT160up);
  snprintf(t240dbuf, sizeof(t240dbuf), "%d", cpuT240dn);
  // R714: 内部设定(mode 0)真正在执行的 4 个默认门限——与变频判据同源，
  // 供 /debug 页在勾选「内部设定」时把灰显输入框显示成当前执行状态，
  // 并替换两处写死的静态文案。cfgCpuT*（用户保存的自定义值）一概不动。
  int def80up=0, def160dn=0, def160up=0, def240dn=0;
  netRadioCpuDefaults(def80up, def160dn, def160up, def240dn);
  char d80buf[8], d160dbuf[8], d160ubuf[8], d240dbuf[8];
  snprintf(d80buf,   sizeof(d80buf),   "%d", def80up);
  snprintf(d160dbuf, sizeof(d160dbuf), "%d", def160dn);
  snprintf(d160ubuf, sizeof(d160ubuf), "%d", def160up);
  snprintf(d240dbuf, sizeof(d240dbuf), "%d", def240dn);
  const char *thdis = (cpuMode == 1) ? "" : " DISABLED";  // 非自定义模式禁用输入框

  // R661: web控制状态行——网播音量/静音/播放状态/歌名，R655 的收音机 x/63 已弃用。
  // 只读安全：/log 页同样在 async 线程读这些接口（webLogText）。
  char rstate[256];
  webRadioStateString(rstate, sizeof(rstate));
  // R678: 音量拉条当前值（网播音量 0..NETRADIO_VOL_MAX）
  char netvolbuf[8];
  snprintf(netvolbuf, sizeof(netvolbuf), "%d", netRadioVolume());

  return webPage(pageDebug, pageDebugTitle, {
    {"title", pageDebugTitle},
    {"heaptrace", htRtcOn()? "CHECKED" : ""},
    // R657: CPU 变频配置模式 + 4 阈值占位符。
    {"mode0",   cpuMode == 0   ? " CHECKED" : ""},
    {"mode1",   cpuMode == 1   ? " CHECKED" : ""},
    {"mode80",  cpuMode == 80  ? " CHECKED" : ""},
    {"mode160", cpuMode == 160 ? " CHECKED" : ""},
    {"mode240", cpuMode == 240 ? " CHECKED" : ""},
    {"th80up", t80buf}, {"th160dn", t160dbuf},
    {"th160up", t160ubuf}, {"th240dn", t240dbuf},
    {"thdis", thdis},
    {"def80up", d80buf}, {"def160dn", d160dbuf},
    {"def160up", d160ubuf}, {"def240dn", d240dbuf},
    {"bclk", bbuf}, {"lrc", lbuf}, {"dout", dbuf},
    {"board0", board == 0 ? " SELECTED" : ""},
    {"board1", board == 1 ? " SELECTED" : ""},
    {"radiostate", rstate},
    {"netvol", netvolbuf}
  }, {
    {"navigation", [](PsPageBuf &out) { webNavigation(out, "/debug"); }}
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

  // R662: 固定显示全部 MAX_WIFI_NETWORKS(9) 个槽位——不再按非空行数隐藏空框，
  // 这样「扫描附近 WiFi」点一下总能填到最上面一个空 SSID 框。
  String ssids[MAX_WIFI_NETWORKS], passes[MAX_WIFI_NETWORKS];
  webPrefs.begin("network", true, STORAGE_PARTITION);
  for(int i = 0; i < MAX_WIFI_NETWORKS; ++i)
  {
    char key[16];
    snprintf(key, sizeof(key), "wifissid%d", i + 1);
    ssids[i] = webPrefs.getString(key, "");
    snprintf(key, sizeof(key), "wifipass%d", i + 1);
    passes[i] = webPrefs.getString(key, "");
  }
  bool scanHidden = webPrefs.getBool("wifiscanhidden", false);
  webPrefs.end();
  int showCount = MAX_WIFI_NETWORKS;   // R662: 固定 9 行

  return webPage(pageWiFi, pageWiFiTitle, {
    {"title", pageWiFiTitle},
    {"username", user}, {"password", pass},
    {"scan_hidden", scanHidden? "CHECKED" : ""}
  }, {
    {"navigation", [](PsPageBuf &out) { webNavigation(out, "/wifi"); }},
    {"wifi_options", [](PsPageBuf &out) {
      webConfigOptions(out, wifiModeDesc, getTotalWiFiModes(), wifiModeIdx);
    }},
    {"wifi_networks", [&](PsPageBuf &out) {
      for(int i = 0; i < showCount; ++i)
      {
        String idx = String(i + 1);
        // g1: 第 1 块无 ↑、第 9 块无 ↓（越界按钮置灰禁用）。
        pageAppend(out, pageWiFiNetwork, {
          {"idx", idx}, {"ssid", ssids[i]}, {"pass", passes[i]},
          {"up_disabled", i == 0 ? "DISABLED" : ""},
          {"down_disabled", i == showCount - 1 ? "DISABLED" : ""}
        });
      }
    }}
  }, outLen);
}

//
// Network radio playlist editor
//
// R647 审查修复（L21）：webNetRadioRead() 已删除——整文件 readString 进内部
// 堆的旧读取函数全工程无调用者（编辑页自 R222 起直接把文件读进 PSRAM，见
// webNetRadioPage），属死代码。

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

// R647 审查修复（L21 补遗）：R222 的 webEscapeHtmlTo() 已删除——HEAD 里就只剩
// 定义无调用者（编辑页大文本的转义自 R222 起走 pageAppend 的 raw PageValue
// 路径），与 webNetRadioRead 同属 R222 重构遗留死代码。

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
  if(qtfmTableTextTo(&qt, &qn)) { bQtfm.add(qt, qn); free(qt); }   // R683: 用完归还导出缓冲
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
  webSendPage(request, page, len);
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

// R620: 调试页保存。复用网络播放页已验证的引脚/板型接口，堆钩子只写 RTC。
// 引脚变更 netRadioSetPins 内部已安排 2 秒重启；钩子变更需要显式补一次。
// netRadioRequestReboot 在 rebootRequest 已置位时不改 rebootAt，两处均为 2 秒，
// 因此先后顺序不影响最终重启时刻。
static void webSetDebug(AsyncWebServerRequest *request)
{
  if(!webAllowWrite(request)) return;

  // R652/R655: web控制——收音机音量/静音/播放/暂停/停止。async 线程只把命令
  // 编号排队（真实动作由 webTick 在主循环里用设备菜单同款函数执行），然后
  // 303 回调试页：没有中间页、没有等待，状态行立即刷新，可以连续点。
  if(request->hasParam("radioui", true))
  {
    const String cmd = request->getParam("radioui", true)->value();
    int rc = -1;
    if(cmd == "音量大")           rc = 1;
    else if(cmd == "音量小")      rc = 2;
    else if(cmd == "静音")        rc = 3;
    else if(cmd == "播放")        rc = 4;
    else if(cmd == "暂停")        rc = 5;
    else if(cmd == "停止")        rc = 6;
    if(rc > 0) pendingRadioCmd.store(rc);
    return request->redirect("/debug");
  }

  // R678: 音量拉条——range onchange 提交 vol=0..60，async 线程只记目标值，
  // 真实设定由 webTick 用菜单同款 netRadioSetVolume 在主循环执行（避免并发打架）。
  if(request->hasParam("vol", true))
  {
    int v = request->getParam("vol", true)->value().toInt();
    if(v < 0) v = 0;
    if(v > NETRADIO_VOL_MAX) v = NETRADIO_VOL_MAX;
    pendingNetVol.store(v);
    pendingRadioCmd.store(7);              // 命令 7 = 设音量到 pendingNetVol
    return request->redirect("/debug");
  }

  // 堆统计钩子：只写 RTC 临时区，不进 NVS/备份；未勾选时清标志。
  htRtcSet(request->hasParam("heaptrace", true));

  // R657: CPU 变频配置——mode(0 内部设定/1 自定义/80/160/240 锁定) + 4 自定义阈值，
  // 全部持久化到 netradio.cfg，掉电/重刷保留、随备份导出。禁用的输入框不提交，沿用当前值。
  {
    int newMode=-1, t80up, t160dn, t160up, t240dn;
    netRadioCpuConfig(newMode, t80up, t160dn, t160up, t240dn);  // 缺省=当前值
    if(request->hasParam("cpumode", true))
    {
      const long m = request->getParam("cpumode", true)->value().toInt();
      if(!(m==0 || m==1 || m==80 || m==160 || m==240))
        return request->send(400, "text/plain", "变频模式无效：只能选 内部设定 / 自定义 / 80 / 160 / 240 MHz。");
      newMode = (int)m;
    }
    // 4 个阈值只在提交时更新（自定义模式由 JS 放行；非自定义禁用的字段不会到达这里）。
    struct { const char *key; int *dst; } ths[] = {
      {"cpth80up", &t80up}, {"cpth160dn", &t160dn},
      {"cpth160up", &t160up}, {"cpth240dn", &t240dn}
    };
    for(auto &e : ths)
      if(request->hasParam(e.key, true))
        *e.dst = request->getParam(e.key, true)->value().toInt();
    if(!netRadioSetCpuConfig(newMode, t80up, t160dn, t160up, t240dn))
      return request->send(400, "text/plain", "CPU 阈值无效：4 个占用率门限都必须是 5~95 的整数。");
  }

  // 音频输出板型：0 MAX98357 / 1 PCM5102+NS4160。
  if(request->hasParam("netboard", true))
  {
    const long b = request->getParam("netboard", true)->value().toInt();
    if(b < 0 || b > 1)
      return request->send(400, "text/plain", "板型无效：只接受 0 或 1。");
    netRadioSetBoard((int)b);
  }

  // I2S 引脚：与网络播放页同一套校验与保存（内部会安排 2 秒重启）。
  int bclk, lrc, dout;
  bool pinsGiven = webNetRadioParsePins(request, bclk, lrc, dout);
  if(pinsGiven && !netRadioSetPins(bclk, lrc, dout))
    return request->send(400, "text/plain",
                         "引脚无效：三个 GPIO 必须都在 1~48 之间且互不相同。");

  // 钩子/板型改动也要重启才生效；幂等，不覆盖引脚已安排的重启时刻。
  netRadioRequestReboot(2000);

  String page = F("<!DOCTYPE HTML><HTML><HEAD><META CHARSET='utf-8'>"
                  "<META HTTP-EQUIV='refresh' CONTENT='14; URL=/debug'>"
                  "<TITLE>正在保存并重启</TITLE></HEAD>"
                  "<BODY STYLE='font-family:sans-serif;padding:24px'>"
                  "<H1>正在保存并重启…</H1>"
                  "<P>调试设置已写好，约 2 秒后接收机自动软件重启，约 10 秒后回来；"
                  "堆统计开关与 CPU 锁频在重启后生效。</P>"
                  "<P>14 秒后自动回到<A HREF='/debug'>调试页</A>，没跳回去就手动刷新。</P>"
                  "</BODY></HTML>");
  request->send(200, "text/html; charset=utf-8", page);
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
                             davPass.c_str(), netShareDavUa()))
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

  // Keep the file inside the 512 KB littlefs partition (partitions*.csv).
  // R506: 逻辑台数上限提到 6000，但台表文件仍受 512 KB 分区硬限；
  // 长 URL 的列表可能先撞到这个字节上限，属物理约束，不是台数限制。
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
        "URL 必须是 http://lhttp.qingting.fm/live/<id>/64k.mp3；"
        "最多 20 组、每组 300 台、共 6000 台。");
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
  AsyncWebServerResponse *response = webPageResponse(request, page, len, "text/html", code);
  if(!response) return;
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
  if(!state) return request->redirect("/patches");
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
    if(error) sysLog("web", "patch delete: %s", error);
    return request->redirect("/patches");
  }
  if(!request->_tempObject)
  {
    if(!request->hasParam("slot", true) || !request->hasParam("action", true))
      return request->redirect("/patches");
    String slot = request->getParam("slot", true)->value();
    String action = request->getParam("action", true)->value();
    const char *error = nullptr;
    if(slot.length() != 1 || slot[0] < '0' || slot[0] > '3') error = "Invalid patch slot.";
    else if(action == "select") patchesRequestSelection(slot[0] - '0', error);
    else error = "Upload one complete .bin patch.";
    if(error) sysLog("web", "patch select: %s", error);
    return request->redirect("/patches");
  }
  PatchUpload *state = static_cast<PatchUpload *>(request->_tempObject);
  state->finish();
  if(state->error) sysLog("web", "patch upload: %s", state->error);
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
        const char *disabled = "";   // R280: 删除勾选框始终可勾选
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
    }},
  }, &len);
  AsyncWebServerResponse *response = webPageResponse(request, page, len, "text/html");
  if(!response) return;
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
    // R647 审查修复（B1）：导入所有权归属本请求（传 request 作 owner）——
    // 断线回调只中止属于本请求的导入，不再用静态 eibiImportAbort() 误杀
    // 其他请求/菜单正在进行的导入。
    if(!eibiImportBeginWeb(request->contentLength(), request))
      return request->send(503, "text/plain", "PSRAM 不足或已有导入任务。");
    // 浏览器中途取消/断线时释放半截文本，否则下一次导入会被当成“正在导入”。
    request->onDisconnect([request]() { eibiImportAbortWeb(request); });
  }

  if(len && !eibiImportWrite(data, len))
  {
    // R647 审查修复（B1）：同上——本请求自己的导入用带 owner 的中止。
    eibiImportAbortWeb(request);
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

  AsyncWebServerResponse *response = webPageResponse(request, page, len, "text/html");
  if(!response) return;
  request->send(response);
}
