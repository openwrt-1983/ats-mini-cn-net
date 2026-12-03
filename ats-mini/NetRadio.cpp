// ============================================================
// 修改前必读 —— ats-mini/实施规划.md（实时台账）
// ============================================================
// 每次打开本源码先读实施规划.md 的规则清单 + 待确认清单 + 交接页。
// 硬规则：①一次只改一条，先登记 R 号再动手；②默认只编/只发 16M，
// 8M 不复制桌面、不复制归档；③默认增量编译，clean 才全量；
// ④桌面旧固件用 rm -f 永久删除，不进回收站；⑤已否决方案不得重做；
// ⑥编译归档/复制桌面后不自动上传 GitHub Release，只有阿龙明确说"上传"
//   才传最新能用的一版（实施规划规则 30）。
// ============================================================

#include "Common.h"
#include <LittleFS.h>
#include <WiFi.h>
#include <atomic>
#include <strings.h>
#include <esp_heap_caps.h>
#include <mbedtls/platform.h>
#include "Audio.h"
#include "NetRadio.h"
#include "SysLog.h"
#include "NetShare.h"
#include "Subsonic.h"
#include "Podcast.h"
#include "Qtfm.h"
#include "Recent.h"
#include "NetConn.h"
#include "Utils.h"
#include "Menu.h"
#include "Storage.h"

//
// Network radio playback.
//
// Playlist: LittleFS "/netradio.txt", one station per line, "name,url".
// Playback: ESP32-audioI2S (helix mp3/aac decoders, HLS m3u8 support) running
// in its own FreeRTOS task, feeding I2S. The stock ATS-Mini board has no audio
// path wired from the ESP32: the I2S pins below land on the spare IO11/12/13
// pads, so sound requires an I2S DAC/amp (e.g. MAX98357A) or a board with a
// codec such as the LILYGO T-Embed. See docs/source/netradio.md.

#define NETRADIO_NAME_LEN      64
// Long enough for a WebDAV URL whose percent-encoded path can triple a
// Chinese filename (9 bytes per char).
#define NETRADIO_URL_LEN      384

// Spare GPIOs on the ATS-Mini board (NC pads). Persisted in LittleFS so the
// wiring can be matched to the MAX98357A from the web page without reflashing;
// changing the pins takes effect after the automatic restart.
// Default wiring verified on the user's board: BCLK=IO12, LRC=IO13, DIN=IO11.
#define NETRADIO_CFG_PATH "/netradio.cfg"
static uint8_t cfgBCLK = 12;
static uint8_t cfgLRC  = 13;
static uint8_t cfgDOUT = 11;

// 网络播放 idle timers and panel brightness, part of the same config file so
// they survive a reboot and are exported with the rest of the settings:
//   熄屏: seconds (0 = off, 5..90 in 5 s steps), blanks the panel, stream runs
//   休眠: minutes (0 = off, 1 or 5..300 in 5 min steps), stops and deep-sleeps
//   亮度: 10..255, 0 = follow the radio's brightness (never adjusted here)
static uint16_t cfgBlankSec = 0;
static uint16_t cfgSleepMin = 0;
static uint8_t  cfgBrightness = 0;
// 网络播放 border theme: 0 赤 1 橙 2 黄 3 绿 4 青 5 蓝 6 紫. Factory default 蓝.
static uint8_t  cfgTheme = 5;
// 播客 RSS 地址, same file as the other 网络播放 settings. Empty by default:
// the subscription list in "/podcast.cfg" is the only source of feeds.
static char cfgPodUrl[PODCAST_URL_LEN] = "";

// Network playback volume in 1 dB steps (0..NETRADIO_VOL_MAX), independent of
// the receiver volume knob: that knob is usually set low for the analog SI4732
// path, which would leave the I2S amp almost inaudible. The audio library
// spreads its total attenuation (-60 dB .. 0 dB) over volume_steps steps, so
// requesting NETRADIO_VOL_MAX steps makes every step exactly 1 dB.
// Factory default is 30 (-30 dB); the web page and the hold menu change it.
#define NETRADIO_VOL_DEFAULT 30
static std::atomic<uint8_t> cfgVolume{NETRADIO_VOL_DEFAULT};
static int appliedVolume = -1;  // I2S step currently pushed to the codec; -1 = reapply
static std::atomic<bool> netPaused{false};  // user-requested pause state
static bool appliedPause = false;           // pause state currently pushed to the codec

// 音频输出板型：各开源硬件除了 I2S 三根线，还多了「DAC 供电 / 静音 / 功放
// 使能」这些控制脚。I2S 三根线两种板子完全一样，差别只在电源这一段。
//   0 = ATS-Mini + MAX98357 直推（不驱动附加脚）
//   1 = 多波段+网络二合一 v2.2（PCM5102 + NS4160），出厂默认
// 屏幕（长按设置里的「音频输出」）和网页的「音频输出板型」都能改，存
// /netradio.cfg 的 board, 行，选完立即生效。R124 起恢复切换：某些板子
// 驱动附加脚会有底噪，可以选 0 把这几个脚彻底放开。
//
// 实测定论（2026-11-26，机主 PCM5102+NS4160 板）：
//   板型 1（驱动 GPIO14/3/10）→ 只要在播放，音量 0~60 都有持续滋滋底噪，
//   一按暂停就没了（暂停会 boardAudioIdle() 断电）；
//   切成板型 0（三个脚完全不驱动）→ 滋滋声消失，切回来又出现。
//   所以底噪来自这三个脚的驱动，不是 I2S / 解码 / 文件。保留开关让用户
//   按自己的板子二选一，默认仍是 1（保证二合一板开箱有声）。
static uint8_t cfgBoard = 1;
struct NetBoardWiring
{
  const char *name;
  int8_t dacEn;   // PCM5102 供电（高开低关），-1 = 没有
  int8_t mute;    // 静音（低电平解除），-1 = 没有
  int8_t ampEn;   // 功放使能（高开），-1 = 没有
};
static const NetBoardWiring kBoardWiring[NETRADIO_BOARD_COUNT] = {
  {"ATS-Mini + MAX98357 直推",     -1, -1, -1},
  {"二合一 v2.2 PCM5102+NS4160",   14,  3, 10},
};

// 切到「不发声」状态：先关功放，再静音，最后断 DAC 供电（顺序反了会有爆音）。
static void boardAudioIdle()
{
  const NetBoardWiring &w = kBoardWiring[cfgBoard];
  if(w.ampEn >= 0) { pinMode(w.ampEn, OUTPUT); digitalWrite(w.ampEn, LOW); }
  if(w.mute  >= 0) { pinMode(w.mute,  OUTPUT); digitalWrite(w.mute,  HIGH); }
  if(w.dacEn >= 0) { pinMode(w.dacEn, OUTPUT); digitalWrite(w.dacEn, LOW); }
}

// 切到「准备出声」状态：DAC 先上电并等 50 ms 稳定，再解除静音、开功放。
static void boardAudioActive()
{
  const NetBoardWiring &w = kBoardWiring[cfgBoard];
  if(w.dacEn >= 0)
  {
    pinMode(w.dacEn, OUTPUT); digitalWrite(w.dacEn, HIGH);
    delay(50);
  }
  if(w.mute  >= 0) { pinMode(w.mute,  OUTPUT); digitalWrite(w.mute,  LOW); }
  if(w.ampEn >= 0) { pinMode(w.ampEn, OUTPUT); digitalWrite(w.ampEn, HIGH); }
}

// While idle the I2S pins are driven LOW: an I2S DAC/amp without a clock
// auto-mutes, whereas floating pins pick up RF (Wi-Fi bursts) and power-supply
// ripple, which the amp turns into loud crackling. I2S itself is initialized
// lazily on the first play request.
static void i2sPinsIdle()
{
  pinMode(cfgBCLK, OUTPUT); digitalWrite(cfgBCLK, LOW);
  pinMode(cfgLRC,  OUTPUT); digitalWrite(cfgLRC,  LOW);
  pinMode(cfgDOUT, OUTPUT); digitalWrite(cfgDOUT, LOW);
  boardAudioIdle();
}

//
// Persisted pin wiring and volume ("/netradio.cfg", one "key,values" per line).
// Files written before the 12/13/11 default had no "cfg2" marker; those are
// ignored so the verified default wiring wins after a reflash. "cfg2" files
// stored the volume on the old 0..21 scale (≈2.9 dB per step); those values
// are rescaled to the current 1 dB scale.
//
#define NETRADIO_CFG_V2 "cfg2"
#define NETRADIO_CFG_V3 "cfg3"

static void loadNetConfig()
{
  if(!LittleFS.exists(NETRADIO_CFG_PATH)) return;
  File f = LittleFS.open(NETRADIO_CFG_PATH, "r");
  if(!f) return;

  String body = f.readString();
  f.close();
  bool v2 = false;
  if(body.indexOf(NETRADIO_CFG_V3) < 0)
  {
    if(body.indexOf(NETRADIO_CFG_V2) < 0)
    {
      Serial.println("[netradio] pre-v2 pin config ignored, using defaults");
      return;
    }
    v2 = true;  // volume stored on the old 0..21 scale
  }

  int start = 0;
  while(start < (int)body.length())
  {
    int end = body.indexOf('\n', start);
    if(end < 0) end = body.length();
    String line = body.substring(start, end);
    start = end + 1;
    line.trim();

    int b, l, d, v;
    if(sscanf(line.c_str(), "pins,%d,%d,%d", &b, &l, &d) == 3 &&
       b > 0 && b < 49 && l > 0 && l < 49 && d > 0 && d < 49 &&
       b != l && b != d && l != d)
    {
      cfgBCLK = (uint8_t)b;
      cfgLRC  = (uint8_t)l;
      cfgDOUT = (uint8_t)d;
    }
    else if(sscanf(line.c_str(), "vol,%d", &v) == 1 &&
            v >= 0 && v <= (v2 ? 21 : NETRADIO_VOL_MAX))
    {
      // Old scale: 21 steps over the same -60..0 dB range -> rescale to dB.
      if(v2) v = (int)lroundf(v * (float)NETRADIO_VOL_MAX / 21.0f);
      cfgVolume = (uint8_t)v;
    }
    else if(sscanf(line.c_str(), "blank,%d", &v) == 1 &&
            v >= 0 && v <= 90 && (v % 5) == 0)
      cfgBlankSec = (uint16_t)v;
    else if(sscanf(line.c_str(), "sleep,%d", &v) == 1 &&
            v >= 0 && v <= 300 && (v == 1 || (v % 5) == 0))
      cfgSleepMin = (uint16_t)v;
    else if(sscanf(line.c_str(), "bri,%d", &v) == 1 && v >= 0 && v <= 255)
      cfgBrightness = (uint8_t)v;
    else if(sscanf(line.c_str(), "theme,%d", &v) == 1 &&
            v >= 0 && v < NETRADIO_THEME_COUNT)
      cfgTheme = (uint8_t)v;
    // 板型切换（R124 恢复）: 接收机长按设置和网页里的「音频输出」都写这一行。
    else if(sscanf(line.c_str(), "board,%d", &v) == 1 &&
            v >= 0 && v < NETRADIO_BOARD_COUNT)
      cfgBoard = (uint8_t)v;
    else if(line.startsWith("pod,"))
    {
      String u = line.substring(4);
      u.trim();
      if(u.length() && u.length() < PODCAST_URL_LEN)
        strlcpy(cfgPodUrl, u.c_str(), sizeof(cfgPodUrl));
    }
  }
}

// Rewrite the whole config file, keeping the keys that were not touched.
static bool saveNetConfig()
{
  File f = LittleFS.open(NETRADIO_CFG_PATH, "w");
  if(!f) return(false);
  f.println(NETRADIO_CFG_V3);
  f.printf("pins,%d,%d,%d\n", cfgBCLK, cfgLRC, cfgDOUT);
  f.printf("vol,%d\n", (int)cfgVolume.load());
  f.printf("blank,%d\n", (int)cfgBlankSec);
  f.printf("sleep,%d\n", (int)cfgSleepMin);
  f.printf("bri,%d\n", (int)cfgBrightness);
  f.printf("theme,%d\n", (int)cfgTheme);
  f.printf("board,%d\n", (int)cfgBoard);
  f.printf("pod,%s\n", cfgPodUrl);
  f.close();
  return(true);
}

// 网络播放 settings are written 5 s after the last change, into their own
// file. The receiver's settings keep their own (independent) debounced NVS
// save in Storage.cpp, so the two systems never share a timer or a file.
#define NET_CFG_SAVE_DELAY 5000
static bool netCfgDirty = false;
static uint32_t netCfgDue = 0;

static void requestNetConfigSave()
{
  netCfgDirty = true;
  netCfgDue = millis() + NET_CFG_SAVE_DELAY;
}

// Write pending changes now (pins change, config restore, deep sleep).
void netRadioConfigFlush()
{
  if(!netCfgDirty) return;
  netCfgDirty = false;
  saveNetConfig();
}

void netRadioPins(int &bclk, int &lrc, int &dout)
{
  bclk = cfgBCLK;
  lrc  = cfgLRC;
  dout = cfgDOUT;
}

int netRadioVolume()
{
  return(cfgVolume.load());
}

// R191an: 电视外部音频的实时音量下发。tvAudioActive / i2sReady / audio 都在
// 文件后面才声明，故这里先声明、实现放在外部 MP3 辅助函数附近。
static void netTvVolumePush(uint8_t v);

// Apply a volume without touching flash. The knob calls this on every detent;
// the value is stored once when the edit finishes (rotating 60 steps used to
// rewrite "/netradio.cfg" 60 times).
void netRadioApplyVolume(int v)
{
  if(v < 0) v = 0;
  if(v > NETRADIO_VOL_MAX) v = NETRADIO_VOL_MAX;
  cfgVolume = (uint8_t)v;
  // Force the player task to push the new value to the codec immediately.
  appliedVolume = -1;
  // R191an: 网络电视走外部 MP3（netRadioTask 不在播放态），上面这一句
  // 没人接手——电视侧栏转音量时数字会变、声音要等退出编辑或换台重起音频
  // 才跟着变。电视音频活动期间直接把新值推给解码器，做到每格实时生效；
  // Flash 仍只在退出编辑态时写一次（netRadioSetVolume）。
  netTvVolumePush((uint8_t)v);
}

bool netRadioSetVolume(int v)
{
  if(v < 0 || v > NETRADIO_VOL_MAX) return(false);
  netRadioApplyVolume(v);
  requestNetConfigSave();
  return(true);
}

int netRadioBlankSeconds()
{
  return(cfgBlankSec);
}

int netRadioSleepMinutes()
{
  return(cfgSleepMin);
}

bool netRadioSetTimers(int blankSec, int sleepMin)
{
  if(blankSec < 0 || blankSec > 90 || (blankSec % 5)) return(false);
  if(sleepMin < 0 || sleepMin > 300 ||
     (sleepMin && sleepMin != 1 && (sleepMin % 5))) return(false);
  cfgBlankSec = (uint16_t)blankSec;
  cfgSleepMin = (uint16_t)sleepMin;
  requestNetConfigSave();
  return(true);
}

// Panel brightness of the 网络播放 screens, stored separately from the radio's
// brightness. 0 means "not set here": the desktop then uses the radio's value.
int netRadioBrightness()
{
  return(cfgBrightness);
}

// 主题: border colour of the 网络播放 screens (0 赤 .. 6 紫).
int netRadioTheme()
{
  return(cfgTheme);
}

bool netRadioSetTheme(int idx)
{
  if(idx < 0 || idx >= NETRADIO_THEME_COUNT) return(false);
  cfgTheme = (uint8_t)idx;
  requestNetConfigSave();
  return(true);
}

// 音频输出板型（0 本机 MAX98357 / 1 PCM5102+NS4160）。只涉及供电、静音、
// 功放使能这些 GPIO，I2S 三根线不变，所以改完当场生效：先按新板型切到
// 静音状态，任务下一轮再按播放状态重新上电。
int netRadioBoard()
{
  return(cfgBoard);
}

bool netRadioSetBoard(int idx)
{
  if(idx < 0 || idx >= NETRADIO_BOARD_COUNT) return(false);
  cfgBoard = (uint8_t)idx;
  boardAudioIdle();
  requestNetConfigSave();
  return(true);
}

const char *netRadioBoardName(int idx)
{
  if(idx < 0 || idx >= NETRADIO_BOARD_COUNT) return("");
  return(kBoardWiring[idx].name);
}

const char *netRadioPodcastUrl()
{
  return(cfgPodUrl);
}

bool netRadioSetPodcastUrl(const char *url)
{
  if(!url) return(false);
  // An empty value clears it; there is no built-in feed to fall back to.
  String u = url;
  u.trim();
  if(u.length() >= PODCAST_URL_LEN) return(false);
  strlcpy(cfgPodUrl, u.c_str(), sizeof(cfgPodUrl));
  requestNetConfigSave();
  return(true);
}

bool netRadioSetBrightness(int value)
{
  if(value < 0 || value > 255) return(false);
  cfgBrightness = (uint8_t)value;
  requestNetConfigSave();
  return(true);
}

// Configuration import: update the stored values in memory and rewrite the
// file once. -1 leaves a value untouched. Pins/volume are only stored here;
// the import reboots afterwards, so they are applied by the normal loaders.
bool netRadioRestoreConfig(int bclk, int lrc, int dout, int vol,
                           int blankSec, int sleepMin)
{
  if(bclk > 0 && lrc > 0 && dout > 0)
  {
    cfgBCLK = (uint8_t)bclk;
    cfgLRC  = (uint8_t)lrc;
    cfgDOUT = (uint8_t)dout;
  }
  if(vol >= 0) cfgVolume = (uint8_t)vol;
  if(blankSec >= 0) cfgBlankSec = (uint16_t)blankSec;
  if(sleepMin >= 0) cfgSleepMin = (uint16_t)sleepMin;
  netCfgDirty = false;      // this write carries every pending value
  return(saveNetConfig());
}

struct NetStation
{
  char name[NETRADIO_NAME_LEN];
  char url[NETRADIO_URL_LEN];
  char group[NETRADIO_GROUP_LEN];   // "" = 未分组
};

static NetStation *stations = nullptr;
static int stationCount = 0;

// Group index, built once after loading the playlist. With up to 5000 stations
// the old "scan the whole list for every lookup" would crawl during redraws.
struct NetGroup
{
  char name[NETRADIO_GROUP_LEN];
  int  count;
  int  start;
};
static NetGroup netGroups[NETRADIO_MAX_GROUPS];
static int netGroupCount = 0;
// 5000 台的两张索引表要是放内部 SRAM 要占 20 kB，正好把音频库的缓冲余量
// 吃穿（播放连不上，随后 panic）。改成按实际台数放到 PSRAM，用完即释放。
static int16_t  *stationGroup = nullptr;  // group per station, -1 = over limit
static uint16_t *groupItems = nullptr;    // station indices, grouped

static std::atomic<int> playRequest{-1};     // station index to start
static std::atomic<bool> stopRequest{false};
static std::atomic<bool> reloadRequest{false};
// 快进快退 target in seconds (-1 = none). Only created while a file plays and
// performed by the player task, which owns the audio object.
static std::atomic<int32_t> seekRequest{-1};
static std::atomic<int> playerState{NETRADIO_IDLE};
static std::atomic<int> playerStation{-1};
static std::atomic<int> retryLeft{0};        // retries still to come (UI hint)
static std::atomic<int> lastFailStation{-1}; // station index of the last error
// R148/R150：所有网络播放（电台/网盘/播客/推流）统一最多重试 3 次，
// 间隔逐次拉长；整条重试链最多 90 秒，时间一到就按失败处理。
#define NETRADIO_RETRY_MAX 3                 // 首连之后的「重连 N 次」
#define NETRADIO_STATION_TRIES (NETRADIO_RETRY_MAX + 1)  // 首连 + 3 次重连
#define NETRADIO_RETRY_WINDOW_MS 90000u      // 整条重试链的总预算
static uint32_t netRadioRetryDelayMs(int attempt)
{
  // 第 1 次重试等 5 秒，第 2 次 10 秒，第 3 次 15 秒（合计 30 秒）。
  // 加上每次重启链路的 3~4 秒和链路恢复时间，正常网络下 40~55 秒走完；
  // 外层的 90 秒总窗口保证最坏情况也不会拖到一两分钟以上。
  static const uint8_t sec[NETRADIO_RETRY_MAX] = {5, 10, 15};
  if(attempt < 1) attempt = 1;
  if(attempt > NETRADIO_RETRY_MAX) attempt = NETRADIO_RETRY_MAX;
  return((uint32_t)sec[attempt - 1] * 1000u);
}
// 距离这条重试链的截止时间还剩多少毫秒（0 = 时间已用完）。
static uint32_t netRadioRetryLeftMs(uint32_t deadline)
{
  const uint32_t now = millis();
  return((int32_t)(deadline - now) > 0 ? deadline - now : 0u);
}
// R-20261202：AAC/HE-AAC 坏流保护。onAudioInfo() 在音频任务里统计「连续解码
// 错误」，到阈值只置原子标志；真正的停播放到主任务 netRadioTick() 里做
// （audio 对象归播放器任务所有，回调里不能动）。坏流若一直喂给解码器，
// faad2 解不动仍反复吐错，实测会走到 esp_system_abort 直接 panic 重启。
// 正常出过一个采样就把计数清零，健康流不会误伤。
static std::atomic<uint32_t> aacBadRun{0};
static std::atomic<bool> aacBadRequest{false};
#define AAC_BAD_LIMIT 24   // 连续 24 条解码错误（几秒内）判定为坏流

// R191j：网络电视音频专用标志。电视的视频流和音频流共用同一条 Wi-Fi，
// 音频失败若走通用「重启 Wi-Fi」重连链（netRequestConnect 拆 STA），会把
// 视频 WiFiClient 正在读的 socket 一起拆掉；音频任务与视频收流并发操作
// 非线程安全的 LWIP → pbuf/heap 损坏 → IWDT/panic 反复重启。
// owner=0 电台也用，无法区分，故用显式标志；NetTV 进入置位/退出清除。
static std::atomic<bool> tvAudioActive{false};
void netRadioSetTvActive(bool on) { tvAudioActive.store(on); }

// R148/R150：每一次重连之前都重启一次 Wi-Fi，并等它真正连上再开始倒计时
// （连上之后还要再等 5/10/15 秒才发起这次连接）。所有等待都受 deadline
// 限制，保证整条链不超过 90 秒。
static void netRadioRestartLink(const char *what, int retry, uint32_t deadline)
{
  // R191j：电视音频失败绝不拆 Wi-Fi——视频还在用这条链路收流，拆它等于
  // 自毁。WiFi 此刻本来就连着（视频在传），跳过重启/等待直接返回，让上层
  // 按 5/10/15s 节奏重试 connecttohost；推流恢复即可自动续上音频。
  if(tvAudioActive.load())
  {
    sysLog("net", "第 %d 次重连（电视音频：不重启 Wi-Fi）：%s", retry, what);
    return;
  }
  sysLog("net", "第 %d 次重连：重启 Wi-Fi（%s）", retry, what);
  netRequestConnect();
  // netRequestConnect 只是置一个请求位，主循环 3 秒去抖后才 netInit()。
  // 先把旧链路等下去，再等新链路连上，否则会误以为"还是连着的"提前返回。
  for(uint32_t waited = 0;
      waited < 3200 && !stopRequest && netRadioRetryLeftMs(deadline);
      waited += 100)
    vTaskDelay(100);
  for(uint32_t waited = 0;
      waited < 8000 && !stopRequest && netRadioRetryLeftMs(deadline);
      waited += 200)
  {
    if(WiFi.status() != WL_CONNECTED) break;
    vTaskDelay(200);
  }
  uint32_t waited = 0;
  while(WiFi.status() != WL_CONNECTED && waited < 35000 && !stopRequest &&
        netRadioRetryLeftMs(deadline))
  {
    vTaskDelay(200);
    waited += 200;
  }
  if(WiFi.status() == WL_CONNECTED)
    sysLog("net", "Wi-Fi 已恢复（%lums）：%s", (unsigned long)waited, what);
  else
    sysLog("net", "Wi-Fi 仍未连上（%lus），照样重试：%s",
           (unsigned long)(waited / 1000), what);
}
static std::atomic<bool> taskRunning{false};

// Arbitrary-file playback (Samba share / WebDAV URL), requested by NetShare:
// 1 = connecttoFS on a prepared fs::FS, 2 = connecttohost with credentials.
static std::atomic<int> fileRequest{0};
static fs::FS *playFs = nullptr;
static char playFsPath[NETRADIO_URL_LEN];
static char playUrl[NETRADIO_URL_LEN];
static char playUser[64];
static char playPwd[64];
static char fileLabel[NETRADIO_NAME_LEN];

// True while a Samba/WebDAV file is the current source: lets the UI tell a
// share track apart from a station and lets the task detect a natural EOF.
static std::atomic<bool> fileActive{false};
static std::atomic<bool> trackEnded{false};
// Which queue owns the file: a local-protocol queue auto-skips a file that
// cannot start, 播客 / 电台 (NONE) keep the "stay and report" behaviour.
static int reqOwner = NETRADIO_OWNER_NONE;
static int curOwner = NETRADIO_OWNER_NONE;
static std::atomic<int> trackEndOwner{NETRADIO_OWNER_NONE};
static std::atomic<bool> trackEndFail{false};
// The failure happened before any audio came out (dead SMB session, empty or
// truncated file). A quick failure is worth one retry; a slow start is not.
static std::atomic<bool> trackEndQuick{false};
// R240：播客切集「准备中」状态（UI 在集数行显示）。stage 0=不在准备，
// 1=清理/连接中（10 秒软等待），2=超时重试中（延伸到 30 秒后再报错）。
static std::atomic<int> nextPrepStage{0};
static std::atomic<int> nextPrepItem{-1};   // 屏幕序号（0 起）
static uint32_t nextPrepAt = 0;             // millis when preparing started
static uint32_t fileStartedAt = 0;      // millis when the file connected

// 断流看护 (weak-network recovery): the play clock of the current station or
// file is sampled every pass. No movement for 15 s with audio already coming
// out means the stream died: reconnect in place (files continue from the byte
// position via a Range request), up to 5 times per item (R148 backoff 5..25 s).
static uint32_t playWatchPos = 0;
static uint32_t playWatchAt = 0;
static int8_t   playReconLeft = NETRADIO_RETRY_MAX;

// 三档缓冲 (auto tiers): how much data has to be buffered before a new stream
// is reported as playing is decided by the current link quality. The library
// has no runtime buffer-size switch, so the tiers work on what is available:
// the connect timeout and the pre-buffer gate.
static int netBufferTier()
{
  const int rssi = WiFi.RSSI();
  if(rssi >= -62) return(0);       // 好: 8 KB, 短超时
  if(rssi >= -74) return(1);       // 中: 24 KB
  return(2);                      // 弱: 48 KB, 长超时
}

static void netPrebuffer();

// 计时（诊断）: millis when a Samba/WebDAV/podcast file was requested. /log then
// shows how long the connect and the first decoded sample took, which separates
// "slow network" from "slow decoder".
static uint32_t fileReqAt = 0;
// Did anything get decoded for the current file? A natural EOF zeroes the
// library's play time before we see the stop, so "time == 0" at EOF cannot be
// used to tell "finished" from "never produced audio"; latch it while playing.
static bool fileHadAudio = false;
// R188F：暴露「当前文件已吐出首声」给主循环做起播冻结的解冻信号。
// 只读：真正的置位/复位仍在 fileRequest 分支（1836-1838）与 1535。
bool netRadioHadAudio() { return(fileHadAudio); }
#define NETRADIO_FILE_IDLE_MS 20000UL   // no decoded sample in 20 s: skip it
#define NETRADIO_FILE_FAIL_MAX 32       // consecutive unplayable files: stop
static uint32_t fileFailRun = 0;
// "Skipped that one" notice, raised by the player task and shown by the main
// task (statusShow must only run there).
static std::atomic<bool> skipReport{false};
static char skipName[NETRADIO_NAME_LEN];

// Connection failure surfaced from the player task to the main task, which
// shows it on screen (statusShow must only run on the main task).
static std::atomic<bool> failReport{false};
static char failName[NETRADIO_NAME_LEN];
static std::atomic<bool> failPsram{false};  // setPinout failed: likely no PSRAM

// Last result for the desktop UI: cleared when a new play/stop begins.
static int lastError = 0;                   // NETRADIO_ERR_* / 0
static char lastFailName[NETRADIO_NAME_LEN];
#define NETRADIO_ERR_CONNECT 1
#define NETRADIO_ERR_PSRAM   2

// Detailed failure report for the 播放失败 sheet: the request that failed and
// the reason, plus a serial the desktop polls so the sheet opens once.
static char failSource[16];
static char failPath[NETRADIO_URL_LEN];
static char failReason[96];
static uint32_t failBytes = 0;
static std::atomic<uint32_t> failSerial{0};
// Size hint of the running file request (from the browser's listing).
static uint32_t reqSizeHint = 0;
// Request context of the current file, so a late (EOF) failure still names it.
static char curSource[16];
static char curPath[NETRADIO_URL_LEN];
// 完整 URL（带 ?查询串），收藏要用；curPath 去掉查询串只给界面显示。
static char curUrl[NETRADIO_URL_LEN];
static uint32_t curSize = 0;
// Raise the 播放失败 sheet for this request? False for automatic track changes.
static bool reqReportFail = true;
static bool curReportFail = true;
// When the current file started, for the "no audio after 10 s" skip.
// Diagnostics shown on the 系统信息 page.
static uint32_t decodeFailCount = 0;

// Strip the query string (Subsonic tokens, WebDAV parameters) before a URL is
// shown on screen: only the host and the path are useful in the failure sheet.
static void urlPathOnly(const char *url, char *out, size_t len)
{
  strlcpy(out, url ? url : "", len);
  char *q = strchr(out, '?');
  if(q) *q = '\0';
}

// 本机解码器播不了、或明确屏蔽的格式：文件名/URL 去掉查询串后以这些后缀结尾的，
// 列表里一律不显示，播放请求也直接拒绝（用户规则：不支持的就别显示出来）。
// m4a 是能播的，故意不在此列，别再把它当"不支持"。
static bool isBlockedPath(const char *p)
{
  if(!p || !p[0]) return(false);
  const char *q = strchr(p, '?');
  const size_t len = q ? (size_t)(q - p) : strlen(p);
  static const char *const exts[] = { ".flac", ".wma", ".ape", ".alac",
                                      ".dsf", ".dff", ".aiff", ".wv" };
  for(const char *k : exts)
  {
    const size_t n = strlen(k);
    if(len > n && strncasecmp(p + len - n, k, n) == 0) return(true);
  }
  return(false);
}

static void recordFail(const char *name, const char *source, const char *path,
                       uint32_t size, const char *reason)
{
  strlcpy(failName, name ? name : "", sizeof(failName));
  strlcpy(failSource, source ? source : "", sizeof(failSource));
  strlcpy(failPath, path ? path : "", sizeof(failPath));
  strlcpy(failReason, reason ? reason : "", sizeof(failReason));
  failBytes = size;
  lastError = NETRADIO_ERR_CONNECT;
  failSerial++;
}

// R146：一次「先报失败、后来真的出声」的计数，界面用它把自动弹出的失败页收掉。
static std::atomic<uint32_t> failClearSerial{0};

uint32_t netRadioFailClearSerial()
{
  return(failClearSerial.load());
}

// Failure of the file request that is being started. Automatic track changes
// (reportFail = false) only log it: the 播放失败 sheet is reserved for a file
// the user picked by hand.
static void recordFileFail(const char *reason)
{
  sysLog("net", "%s: %s", fileLabel[0] ? fileLabel : "?", reason);
  decodeFailCount++;
  if(!curReportFail)
  {
    Serial.printf("[netradio] auto-advance failure: %s\n", reason);
    return;
  }
  recordFail(fileLabel, curSource, curPath, curSize, reason);
}

// A local-protocol file the player gave up on: remember it for the status line
// (shown from the main task) instead of opening the blocking 播放失败 sheet.
static void skipNotice(const char *label)
{
  sysLog("net", "跳过无法播放的文件: %s", label && label[0] ? label : "?");
  decodeFailCount++;
  strlcpy(skipName, label ? label : "", sizeof(skipName));
  skipReport = true;
}

// Only the local-protocol queues give up on a file by themselves. 播客 keeps
// the old rule: a bad episode reports 播放失败 and stays, the listener presses
// 下一曲 to move on.
static bool ownerAutoSkips(int owner)
{
  return(owner == NETRADIO_OWNER_SHARE || owner == NETRADIO_OWNER_SUBSONIC);
}

// Ask the owning queue for the next track. Consecutive failures are counted so
// a folder / playlist where nothing plays stops instead of spinning forever.
static void requestFileAdvance(int owner)
{
  if(owner == NETRADIO_OWNER_NONE) return;
  if(fileFailRun >= NETRADIO_FILE_FAIL_MAX)
  {
    Serial.println("[netradio] too many unplayable files, queue stopped");
    strlcpy(skipName, "连续多首无法播放", sizeof(skipName));
    skipReport = true;
    fileFailRun = 0;
    return;
  }
  fileFailRun++;
  trackEndOwner = owner;
  trackEndFail = true;
  trackEnded = true;
}

// Restart bookkeeping for pin wiring changes: the pins cannot be switched
// while I2S is running, so saving a new wiring schedules a clean reboot a
// couple of seconds later (handled by netRadioTick on the main task).
static std::atomic<bool> rebootRequest{false};
static uint32_t rebootAt = 0;
// R229：这次重启是否要回到网络播放界面。R228 的堆碎片自愈走软件重启，
// 启动恢复原先只认崩溃/看门狗，导致重启后掉回收音机；这里补一次性标记。
static bool rebootToNetplay = false;

bool netRadioRebootPending()
{
  return(rebootRequest);
}

// 网页「重启设备」：页面上的确认框确认之后才走到这里。
// 先停音频，再安排一次延迟重启，由 netRadioTick 在主任务里执行。
void netRadioRequestReboot(uint32_t delayMs)
{
  if(delayMs < 300) delayMs = 300;
  stopRequest = true;
  if(!rebootRequest)
  {
    // R229：只有从网络播放/网络电视界面发起的自愈重启才回原界面。
    // 网页「重启设备」、引脚配置变更等其它路径保持原来的收尾行为。
    rebootToNetplay = (currentCmd == CMD_NETPLAY || currentCmd == CMD_NETTV);
    rebootAt = millis() + delayMs;
    rebootRequest = true;
  }
}

bool netRadioSetPins(int bclk, int lrc, int dout)
{
  if(bclk <= 0 || bclk > 48 || lrc <= 0 || lrc > 48 || dout <= 0 || dout > 48)
    return(false);
  if(bclk == lrc || bclk == dout || lrc == dout)
    return(false);

  // Unchanged wiring: accept silently. Playlist/volume saves also post the
  // pin fields, and those must not trigger a pointless restart.
  if((uint8_t)bclk == cfgBCLK && (uint8_t)lrc == cfgLRC &&
     (uint8_t)dout == cfgDOUT)
    return(true);

  cfgBCLK = (uint8_t)bclk;
  cfgLRC  = (uint8_t)lrc;
  cfgDOUT = (uint8_t)dout;

  if(!saveNetConfig()) return(false);
  netCfgDirty = false;      // written immediately: nothing left pending

  // Playing audio with a stale pin mapping would just be noise: stop first.
  stopRequest = true;
  if(!rebootRequest)
  {
    rebootToNetplay = false;      // 引脚变更是从设置页发起的，不回网络播放
    rebootAt = millis() + 2000;
    rebootRequest = true;
  }
  Serial.printf("[netradio] pin config saved: BCLK=%d LRC=%d DIN=%d, "
                "restarting to apply\n", bclk, lrc, dout);
  return(true);
}

// Monotonic counter bumped whenever playerState changes; the desktop uses it
// to trigger a redraw without polling the state every frame.
static std::atomic<uint32_t> stateSerial{0};

static Audio audio;

// 三档缓冲的起播门槛：等到够一档数据（或 4 秒）再算"已开始播放"。
static void netPrebuffer()
{
  const int tier = netBufferTier();
  const size_t need = tier == 0 ? 8192 : (tier == 1 ? 24576 : 49152);
  const uint32_t deadline = millis() + 4000;
  while(audio.isRunning() && audio.inBufferFilled() < need &&
        (int32_t)(deadline - millis()) > 0 && !stopRequest)
  {
    audio.loop();
    vTaskDelay(5);
  }
}
static TaskHandle_t netRadioTaskHandle = nullptr;
static bool i2sReady = false;   // setPinout() has succeeded
// Set on the first entry into 网络播放: until then the playlist is not in RAM
// and the player task does not exist (see netRadioStart).
static bool netRadioStarted = false;

// mbedTLS allocator for the network side (installed in netRadioInit). A TLS
// handshake needs a ~16 KB record buffer and the audio path already owns the
// big internal blocks (I2S DMA ring, task stacks), so those allocations could
// fail and every HTTPS stream ended in "连接失败" while plain HTTP played.
// None of it is DMA'd, so take PSRAM first and fall back to internal RAM.
static void *netTlsCalloc(size_t n, size_t size)
{
  void *p = heap_caps_calloc(n, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if(!p) p = heap_caps_calloc(n, size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  return(p);
}

// R242（2026-12-03）：起播内存门槛从 16KB 降到 10KB。
// 依据：① TLS 的 16KB 记录缓冲已被 netTlsCalloc 重定向到 PSRAM（板端长期余
// 5.4MB），不再吃内部堆；② 门槛是「预判值」不是硬要求，R170 注释已写明真不够
// 时库会自己报 TLS 错误、失败路径照常记录，不会静默/崩溃；③ 实测播完一集后
// 内部堆最大连续块 13KB，原 16KB 门槛把播客切下一集挡死，而 13KB > 10KB 可以
// 放进去试播。统一成一个常量，四处门槛（IDLE/fileRequest/EOF/自愈）口径一致。
static const uint32_t NET_PLAY_MIN_HEAP = 10U * 1024U;

//
// 记忆播放 ("resume"): the byte position of the current file (播客 episode,
// Samba / WebDAV track) is remembered per item, so reopening the same item
// continues where it stopped — also after a power cycle. The audio task only
// publishes the live position; the main task owns the table and writes
// "/resume.cfg" at most once a minute (at once when paused / stopped).
//
#define RESUME_PATH       "/resume.cfg"
#define RESUME_MAX_ITEMS  24
#define RESUME_SAVE_MS    60000UL

struct ResumeEntry { uint32_t hash; uint32_t pos; };
static ResumeEntry resumeTab[RESUME_MAX_ITEMS];
static int resumeCount = 0;
static bool resumeDirty = false;
static uint32_t resumeSavedAt = 0;

// Published by the audio task (it must not touch LittleFS).
static std::atomic<uint32_t> resumePubHash{0};
static std::atomic<uint32_t> resumePubPos{0};
static std::atomic<bool> resumePubValid{false};
static std::atomic<bool> resumePubEnded{false};
// Position the next file should start at (looked up on the request).
static std::atomic<uint32_t> resumeSeek{0};
// Hash of the file the audio task currently has open.
static uint32_t resumeCurHash = 0;

static uint32_t resumeHash(const char *s)
{
  uint32_t h = 2166136261u;
  while(s && *s) { h ^= (uint8_t)*s++; h *= 16777619u; }
  return(h ? h : 1);
}

static uint32_t resumeLookup(uint32_t h)
{
  for(int i = 0; i < resumeCount; i++)
    if(resumeTab[i].hash == h) return(resumeTab[i].pos);
  return(0);
}

static void resumeStore(uint32_t h, uint32_t pos)
{
  if(!h) return;
  for(int i = 0; i < resumeCount; i++)
    if(resumeTab[i].hash == h)
    {
      if(resumeTab[i].pos != pos) { resumeTab[i].pos = pos; resumeDirty = true; }
      return;
    }
  if(resumeCount >= RESUME_MAX_ITEMS)
  {
    memmove(&resumeTab[0], &resumeTab[1],
            sizeof(ResumeEntry) * (RESUME_MAX_ITEMS - 1));
    resumeCount = RESUME_MAX_ITEMS - 1;
  }
  resumeTab[resumeCount].hash = h;
  resumeTab[resumeCount].pos = pos;
  resumeCount++;
  resumeDirty = true;
}

static void resumeForget(uint32_t h)
{
  for(int i = 0; i < resumeCount; i++)
    if(resumeTab[i].hash == h)
    {
      memmove(&resumeTab[i], &resumeTab[i + 1],
              sizeof(ResumeEntry) * (resumeCount - i - 1));
      resumeCount--;
      resumeDirty = true;
      return;
    }
}

static void resumeLoad()
{
  resumeCount = 0;
  resumeDirty = false;
  File f = LittleFS.open(RESUME_PATH, "r");
  if(!f) return;
  while(f.available() && resumeCount < RESUME_MAX_ITEMS)
  {
    String line = f.readStringUntil('\n');
    line.trim();
    const int comma = line.indexOf(',');
    if(comma <= 0) continue;
    const uint32_t h =
      (uint32_t)strtoul(line.substring(0, comma).c_str(), nullptr, 10);
    const uint32_t p =
      (uint32_t)strtoul(line.substring(comma + 1).c_str(), nullptr, 10);
    if(h && p)
    {
      resumeTab[resumeCount].hash = h;
      resumeTab[resumeCount].pos = p;
      resumeCount++;
    }
  }
  f.close();
}

static void resumeWrite()
{
  File f = LittleFS.open(RESUME_PATH, "w");
  if(!f) return;
  for(int i = 0; i < resumeCount; i++)
    f.printf("%lu,%lu\n", (unsigned long)resumeTab[i].hash,
             (unsigned long)resumeTab[i].pos);
  f.close();
  resumeSavedAt = millis();
  resumeDirty = false;
}

// Audio task only: publish the open file's byte position. "force" saves the
// position even when the stream is paused (the pause handler calls it).
static void resumePublish(bool force)
{
  if(!resumeCurHash || !fileActive || playerState != NETRADIO_PLAYING ||
     !audio.isRunning())
    return;
  if(!force && netPaused.load()) return;
  const uint32_t dur = audio.getAudioFileDuration();
  const uint32_t cur = audio.getAudioCurrentTime();
  const uint32_t pos = audio.getAudioFilePosition();
  // Ignore the first seconds (nothing worth remembering) and the last half
  // minute (the episode would end immediately next time).
  if(cur < 5 || pos == 0) return;
  if(dur && cur + 30 >= dur)
  {
    resumePubHash.store(resumeCurHash);
    resumePubEnded.store(true);
    return;
  }
  resumePubHash.store(resumeCurHash);
  resumePubPos.store(pos);
  resumePubValid.store(true);
}

// Main task: consume what the audio task published, write flash (throttled).
void netRadioResumeTick()
{
  if(resumePubEnded.exchange(false))
  {
    resumeForget(resumePubHash.load());
    resumeWrite();
  }
  if(resumePubValid.exchange(false))
    resumeStore(resumePubHash.load(), resumePubPos.load());

  const bool settled = (playerState.load() != NETRADIO_PLAYING) ||
                       netPaused.load();
  if(resumeDirty &&
     (settled || (uint32_t)(millis() - resumeSavedAt) >= RESUME_SAVE_MS))
    resumeWrite();
}

// Deep sleep / leaving 网络播放: keep the very last position.
void netRadioResumeFlush()
{
  if(resumePubValid.exchange(false))
    resumeStore(resumePubHash.load(), resumePubPos.load());
  if(resumeDirty) resumeWrite();
}


static void trim(char *text)
{
  size_t len = strlen(text);
  while(len && (text[len-1] == '\r' || text[len-1] == '\n' ||
                text[len-1] == ' '  || text[len-1] == '\t'))
    text[--len] = '\0';
  size_t start = 0;
  while(text[start] == ' ' || text[start] == '\t') start++;
  if(start) memmove(text, text + start, len - start + 1);
}

static void clearStations()
{
  free(stations);
  stations = nullptr;
  free(stationGroup);
  stationGroup = nullptr;
  free(groupItems);
  groupItems = nullptr;
  stationCount = 0;
  netGroupCount = 0;
}

// Build the group index in file order. Stations beyond the 16-group / 320-per-
// group ceiling keep -1 and are left out of the group lists (the web page
// refuses such a list, so this only protects a hand-edited file).
static void buildGroupIndex()
{
  free(stationGroup);
  stationGroup = nullptr;
  free(groupItems);
  groupItems = nullptr;
  netGroupCount = 0;
  if(stationCount <= 0) return;

  const size_t bytes = (size_t)stationCount;
  // R219（阿龙长期规矩：能放 PSRAM 的就放 PSRAM）：索引表只许 PSRAM，
  // 不再回退内部堆——回退会切碎片内部堆，TLS 拿不到 16KB 连续块，播放卡顿断流。
  // PSRAM 放不下就放弃索引（分组菜单为空），绝不吃内部堆。
  stationGroup = (int16_t *)ps_malloc(bytes * sizeof(int16_t));
  groupItems = (uint16_t *)ps_malloc(bytes * sizeof(uint16_t));
  if(!stationGroup || !groupItems)
  {
    free(stationGroup);
    stationGroup = nullptr;
    free(groupItems);
    groupItems = nullptr;
    return;                      // no index: group menus come up empty
  }
  for(int i = 0; i < stationCount; i++) stationGroup[i] = -1;

  for(int i = 0; i < stationCount; i++)
  {
    const char *label = stations[i].group[0] ? stations[i].group : "未分组";
    int g = 0;
    for(; g < netGroupCount; g++)
      if(strcmp(netGroups[g].name, label) == 0) break;
    if(g == netGroupCount)
    {
      if(netGroupCount >= NETRADIO_MAX_GROUPS) { stationGroup[i] = -1; continue; }
      strlcpy(netGroups[g].name, label, sizeof(netGroups[g].name));
      netGroups[g].count = 0;
      netGroupCount++;
    }
    if(netGroups[g].count >= NETRADIO_MAX_PER_GROUP) { stationGroup[i] = -1; continue; }
    stationGroup[i] = (int16_t)g;
    netGroups[g].count++;
  }

  int offset = 0;
  for(int g = 0; g < netGroupCount; g++)
  {
    netGroups[g].start = offset;
    offset += netGroups[g].count;
  }
  int cursor[NETRADIO_MAX_GROUPS];
  for(int g = 0; g < netGroupCount; g++) cursor[g] = netGroups[g].start;
  for(int i = 0; i < stationCount; i++)
  {
    int g = stationGroup[i];
    if(g < 0) continue;
    groupItems[cursor[g]++] = (uint16_t)i;
  }
}

// One playlist line -> name / url. False for blank lines, comments, [组名]
// headers and lines without a usable "名称,URL" pair. `buffer` is modified.
static bool parseStationLine(char *buffer, char **name, char **url)
{
  if(!*buffer || *buffer == '#') return(false);
  const size_t len = strlen(buffer);
  if(buffer[0] == '[' && buffer[len - 1] == ']') return(false);
  char *comma = strchr(buffer, ',');
  if(!comma) return(false);
  *comma = '\0';
  char *n = buffer;
  char *u = comma + 1;
  trim(n);
  trim(u);
  if(!*n || !*u) return(false);
  *name = n;
  *url = u;
  return(true);
}

static bool loadPlaylist()
{
  clearStations();

  if(!LittleFS.exists(NETRADIO_PATH))
  {
    // Seed with the two example stations on first boot.
    File file = LittleFS.open(NETRADIO_PATH, "w");
    if(file)
    {
      file.print("[新闻]\n");
      file.print("中国之声,http://ngcdn001.cnr.cn/live/zgzs/index.m3u8\n");
      file.print("[音乐]\n");
      file.print("厦门音乐,http://lhttp.qingting.fm/live/1739/64k.mp3\n");
      file.close();
    }
  }

  File file = LittleFS.open(NETRADIO_PATH, "r");
  if(!file) return(false);

  // First pass counts the stations, then the second pass allocates exactly that
  // many entries. Reserving the whole 5000-entry ceiling (~2.3 MB of PSRAM) for
  // a short list left too little contiguous memory for the audio library's
  // buffers, and playback then failed with "缺少 PSRAM".
  int want = 0;
  while(file.available() && want < NETRADIO_MAX_STATIONS)
  {
    // R221：行直接读进栈缓冲，不再 String 中转——122 台两遍扫描几百次
    // 瞬态内部堆分配会碎堆。
    char buffer[NETRADIO_NAME_LEN + NETRADIO_URL_LEN + 2];
    int ln = file.readBytesUntil('\n', buffer, sizeof(buffer) - 1);
    buffer[ln] = 0;
    trim(buffer);
    char *name = nullptr, *url = nullptr;
    if(parseStationLine(buffer, &name, &url)) want++;
  }

  if(want > 0)
  {
    // R219（阿龙长期规矩：能放 PSRAM 的就放 PSRAM）：台表数组只许 PSRAM，
    // 不再回退内部堆；PSRAM 放不下就加载失败并留日志，绝不占用内部堆。
    stations = (NetStation *)ps_malloc((size_t)want * sizeof(NetStation));
    if(!stations)
    {
      file.close();
      sysLog("net", "台表 PSRAM 分配失败 %u 台 x%uB，拒绝放内部堆",
             (unsigned)want, (unsigned)sizeof(NetStation));
      return(false);
    }
  }
  file.seek(0);

  char curGroup[NETRADIO_GROUP_LEN] = "";
  while(file.available() && stationCount < want)
  {
    // R221：同第一遍，行直读栈缓冲，不再 String 中转。
    char buffer[NETRADIO_NAME_LEN + NETRADIO_URL_LEN + 2];
    int ln = file.readBytesUntil('\n', buffer, sizeof(buffer) - 1);
    buffer[ln] = 0;
    trim(buffer);

    // Format: [组名] before a run of stations, then name,url.
    // (empty lines and # comments are ignored)
    if(!*buffer || *buffer == '#') continue;
    const size_t len = strlen(buffer);
    if(buffer[0] == '[' && buffer[len - 1] == ']')
    {
      buffer[len - 1] = '\0';
      char *g = buffer + 1;
      trim(g);
      strlcpy(curGroup, g, sizeof(curGroup));
      continue;
    }
    char *name = nullptr, *url = nullptr;
    if(!parseStationLine(buffer, &name, &url)) continue;
    // 不支持/已屏蔽的格式（flac、wma、ape…）电台列表里不显示。
    if(isBlockedPath(url)) continue;
    // 去重：名称和地址两处字符完全相同的条目只保留第一条
    // （配置文件里同一电台会被列两次，搜索时会看起来像重复项）。
    bool dup = false;
    for(int i = 0; i < stationCount; i++)
      if(!strcmp(stations[i].url, url) && !strcmp(stations[i].name, name))
      {
        dup = true;
        break;
      }
    if(dup) continue;

    strlcpy(stations[stationCount].name, name, NETRADIO_NAME_LEN);
    strlcpy(stations[stationCount].url, url, NETRADIO_URL_LEN);
    strlcpy(stations[stationCount].group, curGroup, NETRADIO_GROUP_LEN);
    stationCount++;
  }

  file.close();
  buildGroupIndex();
  return(true);
}

//
// Lazy I2S initialization: keeps the pins quiet from boot until first use.
// `label` names the thing being started (for failure messages).
//
// The ICY StreamTitle (current song on an internet station) is only delivered
// through the info callback in this library version; keep the last one here so
// the screen can show it.
static char icyTitle[128] = "";

static void onAudioInfo(Audio::msg_t m)
{
  if(!m.msg) return;
  if(m.e == Audio::evt_streamtitle)
  {
    strlcpy(icyTitle, m.msg, sizeof(icyTitle));
    return;
  }
  // Library errors / warnings go into the PSRAM log ring as well, so the
  // /log page explains why a file or stream stopped (unknown Content-Type,
  // header timeout, TLS, decoder trouble...). The string carries ANSI colour
  // codes; strip them before it is stored.
  if(m.e == Audio::evt_log && m.s &&
     (strcmp(m.s, "LOGE") == 0 || strcmp(m.s, "LOGW") == 0))
  {
    char clean[160];
    size_t out = 0;
    for(const char *p = m.msg; *p && out < sizeof(clean) - 1; p++)
    {
      if(*p == '\033')
      {
        p++;
        if(*p == '[')
          while(*p && *p != 'm') p++;
        continue;
      }
      clean[out++] = *p;
    }
    clean[out] = '\0';
    if(clean[0]) sysLog("aud", "%s", clean);

    // R-20261202：坏流保护计数。只认 AAC 解码器明确报的「码流不合法」类
    // 错误，HE-AAC 的 "not yet implemented" 提示不算（那类会出声）。
    // 音频任务里只累计 + 置标志，停播交给主任务，避免跨任务动 audio。
    if(strstr(clean, "Bitstream value not allowed") ||
       strstr(clean, "Array index out of range") ||
       strstr(clean, "Invalid number of channels"))
    {
      const uint32_t n = aacBadRun.fetch_add(1) + 1;
      if(n >= AAC_BAD_LIMIT) aacBadRequest.store(true);
    }
  }
}

static bool ensureI2S(const char *label)
{
  if(i2sReady) return(true);

  // The DMA ring is internal RAM: 16 buffers x 256 frames x 8 bytes needs one
  // contiguous 32 kB block. With a fragmented heap (web page / TLS sessions)
  // that allocation failed and every stream then reported "缺少 PSRAM" even
  // though PSRAM had megabytes free.
  // R141：HE-AAC（M4A）解码比 MP3 重，8 个描述符只有约 46 ms，解码稍慢就
  // 直接断音。改用 12 个（约 69 ms），但需要 24 kB 连续内部内存，最大连续块
  // 不够时仍退回 8 个，避免又把"缺 PSRAM"的老问题带回来。
  audio.settings.DMA_DESC_NUM = (ESP.getMaxAllocHeap() >= 24000) ? 12 : 8;

  i2sReady = audio.setPinout(cfgBCLK, cfgLRC, cfgDOUT);

  if(i2sReady)
  {
    // Keep the audio task on its default core 0 (the library's own
    // recommendation: the Arduino loop runs on core 1, so the decoder must not
    // share that core). Pinning it to core 1 made the audio task -- which does
    // blocking network reads -- preempt the UI loop and could take the unit
    // down with the task watchdog at the end of a stream.
    Audio::audio_info_callback = onAudioInfo;
    // The library spreads its -60..0 dB range over volume_steps steps; with
    // NETRADIO_VOL_MAX steps every volume step is exactly 1 dB. Must be set
    // before the first setVolume().
    audio.setVolumeSteps(NETRADIO_VOL_MAX);
    audio.setMute(true);
    // R97 实测：强制只解 AAC-LC 核心层后 HE-AAC 依旧无声（库作者注释所说不假），
    // 且 HE-AAC 标志被清掉，8 秒快速判失败也失效了。开关保留、默认不开，
    // m4a HE-AAC 走原有的 8 秒判失败路径。
    // Slow NAS/session setups and long stream headers must not be mistaken
    // for a dead server.
    audio.setConnectionTimeout(20000, 20000);
    Serial.println("[netradio] I2S initialized");
    return(true);
  }

  Serial.printf("[netradio] setPinout FAILED (internal RAM %u KB free, "
                "largest %u KB; PSRAM %u KB free)\n",
                (unsigned)(ESP.getFreeHeap() / 1024),
                (unsigned)(ESP.getMaxAllocHeap() / 1024),
                (unsigned)(ESP.getFreePsram() / 1024));
  i2sPinsIdle();
  lastError = NETRADIO_ERR_PSRAM;
  strlcpy(lastFailName, label, sizeof(lastFailName));
  strlcpy(failName, label, sizeof(failName));
  failPsram = true;
  return(false);
}

//
// Player task: owns the Audio object and services play/stop/reload requests.
//
static void netRadioTask(void *)
{
  // Keep the DAC/amp muted until something actually plays: floating I2S pins
  // would otherwise amplify Wi-Fi RF and supply noise as crackling.
  i2sPinsIdle();
  taskRunning = true;
  Serial.printf("[netradio] task started, I2S BCLK=%d LRC=%d DOUT=%d, "
                "netVolume=%d, PSRAM=%u KB\n",
                cfgBCLK, cfgLRC, cfgDOUT, (int)cfgVolume.load(),
                (unsigned)(ESP.getPsramSize() / 1024));

  for(;;)
  {
    int prevState = playerState;

    if(reloadRequest.exchange(false))
    {
      bool playing = playerStation >= 0;
      int current = playerStation;
      loadPlaylist();
      // The playing station may have disappeared from the new list.
      if(playing && (current >= stationCount))
      {
        stopRequest = true;
      }
    }

    if(stopRequest.exchange(false))
    {
      // R240：用户中途切台/停止，取消「下一集准备中」显示。
      netRadioNextPrepareEnd();
      resumePublish(true);       // remember where the file stopped
      resumeCurHash = 0;
      if(audio.isRunning()) audio.stopSong();
      audio.setMute(true);
      playerStation = -1;
      playerState = NETRADIO_IDLE;
      fileActive = false;
      seekRequest = -1;
      lastError = 0;
      curOwner = NETRADIO_OWNER_NONE;
      fileFailRun = 0;
      aacBadRun.store(0);
      aacBadRequest.store(false);
    }

    int play = playRequest.exchange(-1);
    if(play >= 0 && play < stationCount)
    {
      if(!ensureI2S(stations[play].name))
      {
        playerStation = -1;
        continue;
      }

      if(audio.isRunning()) audio.stopSong();
      appliedVolume = -1;
      netPaused = false;
      appliedPause = false;
      lastError = 0;
      playerStation = play;
      playerState = NETRADIO_CONNECTING;
      fileActive = false;
      seekRequest = -1;
      curOwner = NETRADIO_OWNER_NONE;
      fileFailRun = 0;
      subsonicResetPlaying();
      podcastResetPlaying();
      lastFailStation = -1;
      icyTitle[0] = '\0';

      // 首连失败后最多重连 3 次（见 R150）；弱信号自动加长单次连接等待。
      const int tier = netBufferTier();
      const uint32_t connMs = 5000 + tier * 5000;
      audio.setConnectionTimeout(connMs, connMs);
      sysLog("net", "缓冲档 %d（RSSI %d）", tier, (int)WiFi.RSSI());
      // R148/R150：首连失败后最多重试 3 次（5/10/15 秒），全部等待加起来
      // 不超过 90 秒；继续失败就报错，不再长时间卡在重连。
      bool ok = false, cancelled = false;
      // 90 秒从「第一次连接失败」开始算，不含首连本身花的时间。
      uint32_t retryDeadline = 0;
      for(int attempt = 0; attempt < NETRADIO_STATION_TRIES && !cancelled;
          attempt++)
      {
        if(attempt)
        {
          if(attempt == 1) retryDeadline = millis() + NETRADIO_RETRY_WINDOW_MS;
          if(netRadioRetryLeftMs(retryDeadline) == 0)
          {
            sysLog("net", "90 秒重试窗口用完：%s", stations[play].name);
            break;
          }
          retryLeft = NETRADIO_STATION_TRIES - attempt;
          char hint[20];
          // R148/R150：先重启 Wi-Fi 并等它连上，再按 5/10/15 秒倒计时。
          snprintf(hint, sizeof(hint), "重启 Wi-Fi");
          statusShow(stations[play].name, hint,
                     netRadioRetryLeftMs(retryDeadline));
          netRadioRestartLink(stations[play].name, attempt, retryDeadline);
          if(stopRequest) { cancelled = true; break; }
          uint32_t waitMs = netRadioRetryDelayMs(attempt);
          const uint32_t leftMs = netRadioRetryLeftMs(retryDeadline);
          if(waitMs > leftMs) waitMs = leftMs;
          snprintf(hint, sizeof(hint), "重连 %d/%d", attempt,
                   NETRADIO_RETRY_MAX);
          statusShow(stations[play].name, hint, waitMs);
          sysLog("net", "重连 %d/%d：%s", attempt, NETRADIO_RETRY_MAX,
                 stations[play].name);
          Serial.printf("[netradio] retry %d/%d in %lu ms\n", attempt,
                        NETRADIO_RETRY_MAX, (unsigned long)waitMs);
          for(uint32_t waited = 0; waited < waitMs; waited += 100)
          {
            if(stopRequest) { cancelled = true; break; }
            vTaskDelay(100);
          }
          if(cancelled) break;
          if(audio.isRunning()) audio.stopSong();
        }

        Serial.printf("[netradio] connecting \"%s\" -> %s\n",
                      stations[play].name, stations[play].url);
        // R152: 电台走默认 UA（WebDAV 专用 UA 只给网盘用）
        audio.setHttpUserAgent(nullptr);
        ok = audio.connecttohost(stations[play].url);
        if(ok && audio.isRunning()) break;
      }
      retryLeft = 0;

      if(cancelled)
      {
        stopRequest = false;
        playerStation = -1;
        playerState = NETRADIO_IDLE;
        continue;
      }

      playerState = ok && audio.isRunning()? NETRADIO_PLAYING : NETRADIO_IDLE;
      if(playerState == NETRADIO_PLAYING)
      {
        netPrebuffer();            // 三档缓冲：按信号强度等够起播数据
        audio.setMute(false);
        playWatchPos = 0;
        playWatchAt = millis();
        playReconLeft = NETRADIO_RETRY_MAX;
        recentAdd(NETRADIO_OWNER_NONE, stations[play].name, stations[play].url);
        Serial.println("[netradio] playing");
      }
      else
      {
        Serial.printf("[netradio] connect FAILED after %d tries (ok=%d running=%d)\n",
                      NETRADIO_STATION_TRIES, ok, audio.isRunning());
        // Record the failure for the desktop UI and show it on screen from
        // the main task. The log line is 78 bytes, so it carries the station,
        // the scheme and the internal heap (HTTPS needs room for the TLS
        // handshake) instead of the full URL.
        lastError = NETRADIO_ERR_CONNECT;
        lastFailStation = play;
        strlcpy(lastFailName, stations[play].name, sizeof(lastFailName));
        strlcpy(failName, stations[play].name, sizeof(failName));
        failReport = true;
        playerStation = -1;
        if(strncmp(stations[play].url, "https://", 8) == 0)
        {
          char tls[64];
          const int code = audio.lastTlsError(tls, sizeof(tls));
          sysLog("net", "连接失败：%s HTTPS %d 堆%u/%uKB",
                 stations[play].name, code,
                 (unsigned)(ESP.getFreeHeap() / 1024),
                 (unsigned)(ESP.getMaxAllocHeap() / 1024));
        }
        else
          sysLog("net", "连接失败：%s 堆%u/%uKB", stations[play].name,
                 (unsigned)(ESP.getFreeHeap() / 1024),
                 (unsigned)(ESP.getMaxAllocHeap() / 1024));
      }
    }

    // File playback from a Samba share or a WebDAV URL (see NetShare).
    int freq = fileRequest.exchange(0);
    if(freq != 0)
    {
      const char *label = fileLabel;
      // 记忆播放: where the same item stopped last time (0 = start normally).
      const uint32_t seekPos = resumeSeek.exchange(0);
      const uint32_t newHash = resumeHash(freq == 1 ? playFsPath : playUrl);

      // Remember the request: a failure can surface later (EOF without any
      // audio) and the 播放失败 sheet still has to name this file. The owner
      // decides the source name: 播客 and Subsonic are also plain HTTP URLs,
      // so the transport alone would label them "WebDAV".
      const int owner = reqOwner;
      if(owner == NETRADIO_OWNER_PODCAST)
        strlcpy(curSource, "播客", sizeof(curSource));
      else if(owner == NETRADIO_OWNER_SUBSONIC)
        strlcpy(curSource, "Subsonic", sizeof(curSource));
      else if(owner == NETRADIO_OWNER_QTMFM)
        strlcpy(curSource, "蜻蜓FM", sizeof(curSource));
      else if(freq == 1)
        strlcpy(curSource, "Samba", sizeof(curSource));
      else
        strlcpy(curSource, "WebDAV", sizeof(curSource));
      if(freq == 1)
      {
        strlcpy(curPath, playFsPath, sizeof(curPath));
        curUrl[0] = '\0';
      }
      else
      {
        urlPathOnly(playUrl, curPath, sizeof(curPath));
        strlcpy(curUrl, playUrl, sizeof(curUrl));
      }
      curSize = reqSizeHint;
      curReportFail = reqReportFail;
      // The queue that asked for this file: it decides whether a file that
      // cannot start is reported (播客 / 电台) or skipped (Samba/WebDAV/Subsonic).
      curOwner = owner;
      trackEndFail = false;
      trackEndQuick = false;

      // 不支持/已屏蔽的格式（flac、wma、ape…）不交给解码器。
      // 手动选的文件提示原因并停下，自动连播则直接跳过。
      if(isBlockedPath(freq == 1 ? playFsPath : playUrl))
      {
        sysLog("net", "格式已屏蔽：%s", label);
        resumePublish(true);       // keep the position of the file we leave
        if(audio.isRunning()) audio.stopSong();
        audio.setMute(true);
        resumeCurHash = 0;
        playerStation = -1;
        playerState = NETRADIO_IDLE;
        fileActive = false;
        if(curReportFail)
          recordFileFail("格式不支持（flac/wma/ape 等）");
        else
        {
          // 不置 trackEndQuick：这是明确屏蔽，不必对同一个文件再重试一次。
          skipNotice(label);
          requestFileAdvance(curOwner);
        }
        continue;
      }

      if(!ensureI2S(label))
      {
        char why[64];
        snprintf(why, sizeof(why), "音频初始化失败（内存不足，堆剩 %uKB）",
                 (unsigned)(ESP.getFreeHeap() / 1024));
        recordFileFail(why);
        continue;
      }

      // Files come from a NAS: give SMB/WebDAV the long timeout again.
      audio.setConnectionTimeout(20000, 20000);

      resumePublish(true);       // keep the position of the file we leave
      if(audio.isRunning()) audio.stopSong();
      // 旧流放掉之后再回收一次浏览/播客探测任务：界面线程那次回收是在旧流还
      // 占着内存时做的，实际腾不出块（实测 stopSong 前 69/30KB）。
      netShareTrimMemory(true);
      // 旧流放掉之后才量内存：这里是 TLS/解码第一次大分配的真实位置。
      // 电台还在播时在界面线程量会被旧缓冲骗到（只剩 30 KB），把能放的播客
      // 挡成「未在播放」；stopSong() 之后通常就有 60 KB 以上的连续块。
      {
        // mbedtls 的 TLS 缓冲是 16 KB 收 + 4 KB 发分开申请的，不需要一整块
        // 40 KB；实测电台停掉后最大连续块 30 KB 左右，按 40 KB 判会把所有
        // 播客挡死（日志 `拒绝播放 堆72/30KB 需40`）。
        // R170（2026-11-28）：cstcloud https 点播实测「堆82→49/最大块20KB」被
        // 24 KB 门槛挡成「内存不足」，但堆总量还有 49 KB——mbedtls 收/发是
        // 16K+4K 分开两次申请，单次要的是 16 KB，不是 24 KB 连续块。门槛按
        // 真正的单次最大分配 16 KB 判，让 20 KB 的块能进；真不够时库自己会
        // 报 TLS 错误，下面的失败路径照常记录（不会静默、不会崩）。
        const bool tlsFile = (freq == 2) && strncasecmp(playUrl, "https", 5) == 0;
        (void)tlsFile;   // R242：TLS 门槛与 HTTP 统一，保留变量供日志/后续扩展
        const uint32_t needFile = NET_PLAY_MIN_HEAP;
        const uint32_t maxAlloc = ESP.getMaxAllocHeap();
        if(maxAlloc < needFile)
        {
          // R228（2026-12-03）：切台/播完切下一集时旧流刚 stopSong，内部堆可能
          // 还在碎片状态（现场 25/13KB），这里第一次量不够。以前直接判「内存不足」
          // 并停在 IDLE，用户点任何台都撞同一道门槛、全变「未播放」，要等 R214 的
          // 10 分钟自愈或手动重启。现在先做一次深回收（连目录列表一起还），给堆
          // 一点时间落地再复量；复量够了就继续往下起播，仍不够才判失败。
          netShareTrimMemory(false);
          uint32_t maxAlloc2 = ESP.getMaxAllocHeap();
          // R238：同 IDLE 门槛处，vTaskDelete 的栈由 Idle 回收，需分段让出
          // 才能落地。原来只 delay(150) 实测复量仍 13KB；这里最多让出 600ms，
          // 够 16KB 立刻往下起播，避免明明有堆却被判死重启。
          for(int w = 0; w < 6 && maxAlloc2 < needFile; ++w)
          {
            delay(100);
            maxAlloc2 = ESP.getMaxAllocHeap();
          }
          if(maxAlloc2 < needFile)
          {
            sysLog("net", "拒绝播放 堆%u/%uKB→%uKB 需%u %s",
                   (unsigned)(ESP.getFreeHeap() / 1024),
                   (unsigned)(maxAlloc / 1024), (unsigned)(maxAlloc2 / 1024),
                   (unsigned)(needFile / 1024), label);
            audio.setMute(true);
            playerStation = -1;
            playerState = NETRADIO_IDLE;
            fileActive = false;
            if(curReportFail)
              recordFileFail("内存不足，稍后再试");
            else
            {
              skipNotice(label);
              requestFileAdvance(curOwner);
            }
            // R228：连深回收都救不回 = 堆已严重碎片化，此时停在 IDLE 会让
            // 后续所有播放请求都撞同一门槛（用户实测「点什么都未播放」）。
            // 主动安排 2 秒后优雅重启自愈，好过让用户卡死或手动重启。
            sysLog("net", "堆碎片无法恢复 安排2秒后重启自愈");
            netRadioRequestReboot(2000);
            continue;
          }
          sysLog("net", "深回收后堆恢复 %u→%uKB 继续起播 %s",
                 (unsigned)(maxAlloc / 1024), (unsigned)(maxAlloc2 / 1024), label);
        }
      }
      resumeCurHash = 0;
      appliedVolume = -1;
      netPaused = false;
      appliedPause = false;
      lastError = 0;
      lastFailStation = -1;
      playerStation = -1;
      playerState = NETRADIO_CONNECTING;
      fileActive = false;
      fileHadAudio = false;
      seekRequest = -1;
      // R-20261202：每首/每站重新起播，坏流计数从头算。
      aacBadRun.store(0);
      aacBadRequest.store(false);
      Serial.printf("[netradio] connecting file \"%s\"\n", label);

      // R152: WebDAV 取流同样要带 Zotero UA（数据胶囊一类服务端按客户端
      // 类型放行，默认浏览器 UA 会 403）；播客 / Subsonic / 推流保持默认。
      audio.setHttpUserAgent((freq == 2 && curOwner == NETRADIO_OWNER_SHARE)
                             ? NETSHARE_DAV_UA : nullptr);

      bool ok = false;
      // R148/R150：网盘/播客/推流同样 3 次重连、整条链 90 秒；每次重连前先
      // 重启 Wi-Fi 并等它连上，再按 5/10/15 秒倒计时，界面提示「重连 N 次」。
      // 90 秒从「第一次连接失败」开始算，不含首连本身花的时间。
      uint32_t retryDeadline = 0;
      for(int attempt = 0; attempt < NETRADIO_STATION_TRIES && !stopRequest;
          attempt++)
      {
        if(attempt)
        {
          if(attempt == 1) retryDeadline = millis() + NETRADIO_RETRY_WINDOW_MS;
          if(netRadioRetryLeftMs(retryDeadline) == 0)
          {
            sysLog("net", "90 秒重试窗口用完：%s", label);
            break;
          }
          retryLeft = NETRADIO_STATION_TRIES - attempt;
          char hint[20];
          snprintf(hint, sizeof(hint), "重启 Wi-Fi");
          statusShow(label, hint, netRadioRetryLeftMs(retryDeadline));
          netRadioRestartLink(label, attempt, retryDeadline);
          if(stopRequest) break;
          uint32_t waitMs = netRadioRetryDelayMs(attempt);
          const uint32_t leftMs = netRadioRetryLeftMs(retryDeadline);
          if(waitMs > leftMs) waitMs = leftMs;
          snprintf(hint, sizeof(hint), "重连 %d/%d", attempt,
                   NETRADIO_RETRY_MAX);
          statusShow(label, hint, waitMs);
          sysLog("net", "重连 %d/%d：%s", attempt, NETRADIO_RETRY_MAX,
                 label);
          for(uint32_t waited = 0; waited < waitMs; waited += 100)
          {
            if(stopRequest) break;
            vTaskDelay(100);
          }
          if(stopRequest) break;
          if(audio.isRunning()) audio.stopSong();
        }
        sysLog("net", "连接 %s", label);
        if(freq == 1 && playFs)
          ok = audio.connecttoFS(*playFs, playFsPath);
        else if(freq == 2)
          ok = audio.connecttohost(playUrl,
                                   playUser[0] ? playUser : nullptr,
                                   playPwd[0] ? playPwd : nullptr);
        if(ok && audio.isRunning()) break;
      }
      retryLeft = 0;

      playerState = ok && audio.isRunning()? NETRADIO_PLAYING : NETRADIO_IDLE;
      fileActive = (playerState == NETRADIO_PLAYING);
      // 文件不走起播缓冲门槛：文件有明确进度和续播点，等缓冲再解除静音会
      // 把开头几秒吞掉（WebDAV 小文件尤其明显）。三档缓冲只作用于直播流。
      sysLog("dbg", "连接完成 %lums freq=%d ok=%d 态=%d",
             (unsigned long)(millis() - fileReqAt), freq, (int)ok,
             (int)playerState);
      if(playerState == NETRADIO_PLAYING)
      {
        playWatchPos = 0;
        playWatchAt = millis();
        playReconLeft = NETRADIO_RETRY_MAX;
        // Recent list: URL sources only (电台/播客/Subsonic/WebDAV/蜻蜓FM).
        // Samba files need the mounted SMB fs, so they are skipped here.
        if(freq == 2)
          recentAdd(curOwner, label, playUrl);
        // A local-protocol file with no decoded sample after 20 s is skipped
        // (see the loop below). Podcasts / stations are exempt: a slow HE-AAC
        // episode must never be cut by a timer.
        fileStartedAt = millis();
        resumeCurHash = newHash;
        if(seekPos && !audio.setAudioFilePosition(seekPos))
          Serial.printf("[netradio] resume seek %lu failed, start at 0\n",
                        (unsigned long)seekPos);
        // R216：播客/在线音源起播预缓冲——先攒够约 30 秒音频（64kbps≈240KB/s
        // 的消耗速度，取 192KB 折中）再出声；CDN 快时 1~2 秒就够，慢源 8 秒
        // 上限放行不干等。这样起播后缓冲里有一段跑道，短暂断流不再立刻卡声。
        // WebDAV（NETRADIO_OWNER_SHARE）不缓冲：小文件，等缓冲会吞开头几秒。
        if(freq == 2 && curOwner != NETRADIO_OWNER_SHARE && !stopRequest)
        {
          const size_t preNeed = 192U * 1024U;
          const uint32_t preDeadline = millis() + 8000;
          statusShow(fileLabel[0] ? fileLabel : "播客", "缓冲中", 9000);
          while(audio.isRunning() && audio.inBufferFilled() < preNeed &&
                (int32_t)(preDeadline - millis()) > 0 && !stopRequest)
          {
            audio.loop();
            vTaskDelay(5);
          }
          sysLog("dbg", "R216 预缓冲 fill=%uKB %lums",
                 (unsigned)(audio.inBufferFilled() / 1024),
                 (unsigned long)(millis() - fileReqAt));
        }
        audio.setMute(false);
        Serial.println("[netradio] playing file");
        // R146：真的开声了——之前那次「连接失败」已经不再成立，
        // 让界面把自动弹出的播放失败页收起来。
        failClearSerial++;
      }
      else
      {
        Serial.printf("[netradio] file connect FAILED (ok=%d running=%d)\n",
                      ok, audio.isRunning());
        strlcpy(lastFailName, label, sizeof(lastFailName));
        if(curReportFail)
        {
          // 用户手动选的文件：停下来报告原因，不静默跳到下一首。
          recordFileFail(ok ? "无法解码（格式不支持、采样率不支持或文件损坏）"
                            : "连接失败（地址、账号或服务器不可达）");
        }
        else if(ownerAutoSkips(curOwner))
        {
          // Local protocol queue: do not stop on one bad file, move on.
          trackEndQuick = true;
          skipNotice(label);
          requestFileAdvance(curOwner);
        }
        else
          recordFileFail(ok ? "无法解码（格式不支持、采样率不支持或文件损坏）"
                            : "连接失败（地址、账号或服务器不可达）");
      }
    }

    // Use the dedicated network playback volume (web page setting); the
    // receiver knob is for the analog SI4732 path and usually sits low,
    // which would leave the I2S amp nearly inaudible.
    int vol = cfgVolume.load();
    if(vol != appliedVolume && playerState == NETRADIO_PLAYING)
    {
      audio.setVolume(vol);
      appliedVolume = vol;
    }

    // Pause/resume: push the user's toggle to the decoder exactly once per
    // request (pauseResume() flips between pause and resume).
    if(playerState == NETRADIO_PLAYING)
    {
      bool want = netPaused.load();
      if(want != appliedPause)
      {
        if(want) resumePublish(true);   // save the position before pausing
        audio.pauseResume();
        appliedPause = want;
      }
    }
    else if(appliedPause)
      appliedPause = false;

    // 快进快退 request from the UI. The library only seeks while it is running
    // (a pause clears that flag), so a paused file is resumed first and the
    // seek is applied on the next pass. The target is relative to the live
    // position, which keeps multi-detent jumps in one step.
    if(seekRequest >= 0 && fileActive && playerState == NETRADIO_PLAYING)
    {
      const int32_t target = seekRequest;
      if(netPaused.load())
        netPaused = false;             // resume, then seek next pass
      else if(audio.isRunning())
      {
        const int32_t cur = (int32_t)audio.getAudioCurrentTime();
        seekRequest = -1;
        bool done = audio.setTimeOffset(target - cur);
        if(!done && target <= 65535)
          done = audio.setAudioPlayTime((uint16_t)target);
        if(done)
          Serial.printf("[netradio] seek to %ld s\n", (long)target);
        else
          sysLog("net", "快进失败：%s", fileLabel[0] ? fileLabel : "?");
      }
    }
    else if(seekRequest >= 0 && playerState == NETRADIO_IDLE)
      seekRequest = -1;                // the file is gone: drop a stale request

    if(i2sReady) audio.loop();

    // R-20261202：坏流保护落地。音频任务累计 AAC 解码错误到阈值后只置标志，
    // 这里在主任务里真正停播：坏流不再继续喂解码器，避免走到 abort/panic。
    // 播客/电台是用户挑的源，停下并报明确原因；自动跳过的队列照旧续下一首。
    if(aacBadRequest.exchange(false) && fileActive &&
       playerState == NETRADIO_PLAYING)
    {
      sysLog("net", "AAC 坏流连续 %u 次解码错误，自动停播：%s",
             (unsigned)AAC_BAD_LIMIT, fileLabel[0] ? fileLabel : "?");
      if(audio.isRunning()) audio.stopSong();
      audio.setMute(true);
      playerState = NETRADIO_IDLE;
      fileActive = false;
      seekRequest = -1;
      aacBadRun.store(0);
      if(curReportFail || !ownerAutoSkips(curOwner))
        recordFileFail("无法解码（音频流损坏，已自动停止以防重启）");
      else
      {
        skipNotice(fileLabel);
        requestFileAdvance(curOwner);
      }
    }

    // 断流看护：已经在出声的电台/文件，播放时钟 15 秒不前进就当作流断了，
    // 原地重连（文件先记下已播字节，重连后用 setAudioFilePosition 发 Range
    // 续播），每首/每个电台最多 3 次。界面此时显示"连接中"，重试次数在
    // 播放页的提示行里。
    if(playerState == NETRADIO_PLAYING && !netPaused.load() && !stopRequest &&
       (playerStation >= 0 || fileHadAudio))
    {
      const uint32_t cur = audio.getAudioCurrentTime();
      if(cur != playWatchPos)
      {
        playWatchPos = cur;
        playWatchAt = millis();
      }
      // 文件（WebDAV/Samba/播客）在缓冲里还有数据时只是暂时卡顿，不算断流；
      // 只有缓冲空了、时钟也停了才算流断。电台没有文件缓冲，按时钟即可。
      else if((uint32_t)(millis() - playWatchAt) >
                (playerStation >= 0 ? 15000u : 25000u) &&
              (playerStation >= 0 || audio.inBufferFilled() == 0) &&
              playReconLeft > 0)
      {
        const bool station = (playerStation >= 0);
        const uint32_t pos = station ? 0 : audio.getAudioFilePosition();
        audio.setMute(true);
        if(audio.isRunning()) audio.stopSong();
        appliedVolume = -1;
        playerState = NETRADIO_CONNECTING;

        bool ok = false;
        int reconAttempt = 0;
        const char *what = station ? "电台"
                                   : (fileLabel[0] ? fileLabel : "文件");
        // R150：每次断流也走一条独立的 90 秒重试链（最多 3 次）。
        const uint32_t reconDeadline = millis() + NETRADIO_RETRY_WINDOW_MS;
        while(!ok && playReconLeft > 0 && !stopRequest)
        {
          if(netRadioRetryLeftMs(reconDeadline) == 0)
          {
            sysLog("net", "断流重试 90 秒窗口用完：%s", what);
            break;
          }
          reconAttempt++;
          // R148/R150：每次重连前先重启 Wi-Fi 并等它连上，再按 5/10/15 秒倒计时。
          char hint[20];
          snprintf(hint, sizeof(hint), "重启 Wi-Fi");
          statusShow(what, hint, netRadioRetryLeftMs(reconDeadline));
          netRadioRestartLink(what, reconAttempt, reconDeadline);
          if(stopRequest) break;
          uint32_t waitMs = netRadioRetryDelayMs(reconAttempt);
          const uint32_t leftMs = netRadioRetryLeftMs(reconDeadline);
          if(waitMs > leftMs) waitMs = leftMs;
          snprintf(hint, sizeof(hint), "重连 %d/%d", reconAttempt,
                   NETRADIO_RETRY_MAX);
          statusShow(what, hint, waitMs);
          sysLog("net", "断流重连 %d/%d：%s", reconAttempt,
                 NETRADIO_RETRY_MAX, what);
          for(uint32_t waited = 0; waited < waitMs; waited += 100)
          {
            if(stopRequest) break;
            vTaskDelay(100);
          }
          if(stopRequest) break;
          Serial.printf("[netradio] stream stalled, reconnect %d/%d\n",
                        reconAttempt, NETRADIO_RETRY_MAX);
          if(station)
          {
            audio.setHttpUserAgent(nullptr);   // R152: 电台用默认 UA
            ok = audio.connecttohost(stations[playerStation].url);
          }
          else if(freq == 1 && playFs)
            ok = audio.connecttoFS(*playFs, playFsPath);
          else if(freq == 2)
            ok = audio.connecttohost(playUrl,
                                     playUser[0] ? playUser : nullptr,
                                     playPwd[0] ? playPwd : nullptr);
          ok = ok && audio.isRunning();
          playReconLeft--;
          if(!ok && audio.isRunning()) audio.stopSong();
        }

        if(ok && !stopRequest)
        {
          if(!station && pos > 0)
          {
            audio.setAudioFilePosition(pos);
            Serial.printf("[netradio] resume at byte %lu\n",
                          (unsigned long)pos);
          }
          audio.setMute(false);
          playerState = NETRADIO_PLAYING;
          playWatchPos = 0;
          playWatchAt = millis();
        }
        else if(!stopRequest)
        {
          audio.setMute(true);
          playerState = NETRADIO_IDLE;
          fileActive = false;
          seekRequest = -1;
          sysLog("net", "断流重连失败：%s",
                 station ? "电台" : (fileLabel[0] ? fileLabel : "文件"));
          if(station)
          {
            lastFailStation.store(playerStation);
            lastError = -1;
            playerStation = -1;
          }
          else
          {
            strlcpy(lastFailName, fileLabel, sizeof(lastFailName));
            if(curReportFail || !ownerAutoSkips(curOwner))
              recordFileFail("断流重连失败");
            else
            {
              skipNotice(fileLabel);
              requestFileAdvance(curOwner);
            }
          }
        }
      }
    }

    // 记忆播放: publish the file position every 5 s; the main task writes it
    // (flash is only touched there, once a minute or when playback settles).
    {
      static uint32_t resumePubAt = 0;
      if((uint32_t)(millis() - resumePubAt) >= 5000)
      {
        resumePubAt = millis();
        resumePublish(false);
      }
    }

    // Latch "there was real audio" while the file plays; at EOF the library
    // has already reset its clock, so it cannot be judged then.
    if(fileActive && playerState == NETRADIO_PLAYING &&
       audio.getAudioCurrentTime() > 0)
    {
      if(!fileHadAudio)
        sysLog("net", "首声 %lums", (unsigned long)(millis() - fileReqAt));
      fileHadAudio = true;
      // 正常出声：这次解码错误 streak 结束，清零坏流计数。
      if(aacBadRun.load()) aacBadRun.store(0);
    }

    // 非渐进 M4A（moov 在文件尾部）：库是支持的——它会额外发两次 HTTPS 请求
    // （先读文件尾部的 moov，再回到 mdat 开头），弱网下要 20~45 秒才出声，
    // Audio.cpp 的超时已放宽到 45 s。以前这里一看到非渐进就放弃，导致这类
    // 单集永远放不了；现在改成耐心等待，超过 70 秒仍没有声音才判失败。
    // R176：粘滞非渐进标志。isM4ANonProgressive() 是实时值——头部解析时
    // mdat_seen=true，但 header ready 后库可能重建 m4aHdr 把它清零，判死时
    // 已变 false（《序言》日志：1090s 非渐进=true，1097s 判死按 false 处理）。
    // 一次连接内只要观察到过非渐进就锁存 true，让下面的 8s 判死与 160s
    // 耐心等待用同一口径；!fileActive 时清零，下一条重新判定。
    static bool npNonProgLatched = false;
    static bool npWaitNoted = false;
    static uint32_t npWaitSince = 0;
    if(!fileActive)
    {
      npNonProgLatched = false;
      npWaitNoted = false;
      npWaitSince = 0;
    }
    else
    {
      // 只在还没出声时观察；一旦出声就不再锁存新的非渐进状态。
      if(playerState == NETRADIO_PLAYING && !fileHadAudio &&
         audio.isM4ANonProgressive())
        npNonProgLatched = true;

      if(playerState == NETRADIO_PLAYING && npNonProgLatched &&
         audio.getAudioCurrentTime() == 0)
      {
        if(!npWaitNoted)
        {
          npWaitNoted = true;
          npWaitSince = millis();
          sysLog("net", "非渐进 M4A，读取尾部索引：%s", fileLabel[0] ? fileLabel : "?");
        }
        // 尾部 moov 要走三次 HTTPS（三次 TLS 握手，本机每次 8~10 s）再加上
        // 下载 moov，70 s 会把仍在正常推进的集数误杀。音频库那边的头阶段硬上限
        // 是 150 s 且「有数据就重新计时」，这里放宽到 160 s 只作兜底，让库自己
        // 决定成败（2026-11-26，日志实测 44 s 时被 45 s 规则误杀）。
        else if((uint32_t)(millis() - npWaitSince) > 160000)
        {
          sysLog("net", "非渐进 M4A 等待超时：%s", fileLabel[0] ? fileLabel : "?");
          strlcpy(lastFailName, fileLabel, sizeof(lastFailName));
          audio.setMute(true);
          if(audio.isRunning()) audio.stopSong();
          playerState = NETRADIO_IDLE;
          fileActive = false;
          seekRequest = -1;
          if(curReportFail)
          {
            // 用户手动选的文件：报告原因后停下，不自动跳走。
            recordFileFail("非渐进 M4A 索引/音频连接超时");
          }
          else if(ownerAutoSkips(curOwner))
          {
            skipNotice(fileLabel);
            requestFileAdvance(curOwner);
          }
          else
            recordFileFail("非渐进 M4A 索引/音频连接超时");
        }
      }
    }

    // Local-protocol files only: a file that connected but never produced a
    // single decoded sample for 20 s is given up on. 播客 and 电台 are exempt,
    // so a slow HE-AAC episode can never be cut by a timer.
    // R168: require audio.isRunning(). At natural EOF the library clears its
    // running flag and zeroes the clock; without this guard the watchdog fires
    // first (fileActive/playerState not yet cleared by the EOF handler below)
    // and misreports "文件 20 秒没有音频" on any file longer than 20 s,
    // especially after seeking near the end. EOF is handled by the
    // !audio.isRunning() block further down; a genuinely stuck stream keeps
    // isRunning() true with a frozen clock and is still caught here.
    if(fileActive && playerState == NETRADIO_PLAYING &&
       audio.isRunning() && ownerAutoSkips(curOwner) && !netPaused.load())
    {
      if(audio.getAudioCurrentTime() > 0)
        fileFailRun = 0;   // really playing: the failure streak is over
      else if((uint32_t)(millis() - fileStartedAt) >=
                 ((curOwner == NETRADIO_OWNER_SHARE && !fileHadAudio) ? 45000UL : NETRADIO_FILE_IDLE_MS))  // R169: 本地文件读头阶段(还没出声)放宽到 45s
      {
        if(audio.isRunning()) audio.stopSong();
        audio.setMute(true);
        playerState = NETRADIO_IDLE;
        fileActive = false;
        if(curReportFail)
        {
          // 用户手动选的文件：报告后停下，不自动跳走。
          recordFileFail("文件 20 秒没有音频（格式、码率或服务器返回异常）");
        }
        else
        {
          Serial.println("[netradio] file silent for 20 s, next track");
          skipNotice(fileLabel);
          requestFileAdvance(curOwner);
        }
      }
    }

    // HE-AAC（SBR/PS）：头解析完就能判定，但库里解不出来时不报错，要等
    // 连接/解码超时（约 40 s）才走到 EOF，界面一直像卡着。头已解析、8 s
    // 还没出过一个采样，就直接判失败（R64）。正常出过音频的 HE-AAC 不受
    // 影响：fileHadAudio 一旦为真这里就不再进。
    // 例外（R109）：moov 在文件尾部的非渐进 m4a（播客常见）不算——库会先
    // 跳过整个 mdat 读完尾部 moov（此时 ASC 已解析、isM4AHeAac() 为真），
    // 再回头从 mdat 开头顺序解码，1~2 MB 的集数要 20~45 秒才出声。这条
    // 8 秒判死会把它当成「HE-AAC 不支持」，正是用户说的「以前能播、现在
    // 不能」。这类文件交给上面那条 70 秒的耐心等待，不在这里计时。
    // R176：这里原来用实时 !audio.isM4ANonProgressive() 做豁免，但 header ready
    // 后库会重置 mdat_seen 使实时值变 false（《序言》1090s=true/1097s=false），
    // 非渐进文件因此被误杀。改用上面锁存的 npNonProgLatched：一次连接内只要
    // 曾观察到非渐进就始终豁免 8s，交给 160s 耐心等待。渐进 HE-AAC（真解不出）
    // 的 npNonProgLatched 恒为 false，仍在 8s 内按原规则判失败。
    // R177：阶梯式首声检查。R176 的 8s 一次性判死（及粘滞标志）实测都会误杀
    // 《序言》：头文件 29s 就 ready、缓冲 33s 已满 10KB，但解码器还没吐出首声，
    // 35s 按 8s 规则被杀。用户要求分段判断：5/10/15/20/25/30s 逐档检查，
    // 出声就放行、没出声打一行阶段日志再等下一档，30s 仍无音频才判失败。
    // 每档只播报一次（heaacStep 记录已播报档位），不刷屏。
    static int heaacStep = -1;   // -1=还没开始等待；0..5 对应 5/10/.../30s
    if(!fileActive || fileHadAudio) heaacStep = -1;  // 新连接/已出声则复位
    if(fileActive && playerState == NETRADIO_PLAYING && !netPaused.load() &&
       !fileHadAudio && audio.isM4AHeAac() &&
       curOwner != NETRADIO_OWNER_SHARE)   // R169: 本地文件(SMB)交给 45s 耐心等待
    {
      static const uint16_t heaacMarks[6] = {5000, 10000, 15000, 20000, 25000, 30000};
      const uint32_t waited = (uint32_t)(millis() - fileStartedAt);
      int mark = -1;
      for(int i = 5; i >= 0; --i)
        if(waited >= heaacMarks[i]) { mark = i; break; }
      if(mark > heaacStep)
      {
        heaacStep = mark;
        if(mark < 5)  // 5/10/15/20/25s：还没到最终线，打一行继续等
        {
          sysLog("net", "HE-AAC 等待 %us 仍无音频，继续",
                 (unsigned long)(heaacMarks[mark] / 1000u));
        }
        else  // 30s：最后一道，仍无音频才判失败（能进到这里说明一直没出声）
        {
          // R217（2026-12-02）：30s 无音频 ≠ 编解码不支持。b290 实测（丑娘娘-1）
          // 30 秒只收到 ~17KB 就连接沉默（CDN/网关瞬断），而 ASC/SBR 其实都解析
          // 成功了。这里先原地轻量重连一次（不重启 Wi-Fi），换一条新 TCP/TLS
          // 常能救活；重连成功后 HE-AAC 等待阶梯重新计时。重连也救不活才判失败。
          bool heaacRetried = false;
          if(playReconLeft > 0 && freq == 2 &&
             curOwner != NETRADIO_OWNER_SHARE && !stopRequest)
          {
            playReconLeft--;
            heaacRetried = true;
            sysLog("net", "HE-AAC 30s 无音频 -> 原地重连（余 %d 次）",
                   (int)playReconLeft);
            const uint32_t rpos = audio.getAudioFilePosition();
            audio.setMute(true);
            if(audio.isRunning()) audio.stopSong();
            appliedVolume = -1;
            playerState = NETRADIO_CONNECTING;
            bool ok = audio.connecttohost(playUrl,
                                          playUser[0] ? playUser : nullptr,
                                          playPwd[0] ? playPwd : nullptr);
            ok = ok && audio.isRunning();
            if(ok && !stopRequest)
            {
              if(rpos) audio.setAudioFilePosition(rpos);
              audio.setMute(false);
              playerState = NETRADIO_PLAYING;
              playWatchPos = 0;
              playWatchAt = millis();
              fileStartedAt = millis();  // 等待阶梯重新计时
              heaacStep = -1;            // 阶梯档位复位，否则重连后不再报档
              failClearSerial++;         // R146：收掉可能已弹出的失败页
            }
          }
          if(!heaacRetried || playerState != NETRADIO_PLAYING)
          {
            if(audio.isRunning()) audio.stopSong();
            audio.setMute(true);
            playerState = NETRADIO_IDLE;
            fileActive = false;
            seekRequest = -1;
            sysLog("net", "HE-AAC 30s 无音频，判失败");
            if(curReportFail || !ownerAutoSkips(curOwner))
              recordFileFail("30s 无音频（原地重连仍无数据）");
            else
            {
              skipNotice(fileLabel);
              requestFileAdvance(curOwner);
            }
          }
        }
      }
    }

    // 规避（临时）: HE-AAC (SBR) files panic while the decoder handles the last
    // data block — /log shows "last frames" and then a reset before the library
    // reports EOF. End such a file ourselves 3 s before its end and let the
    // owning queue move on, so that final block is never decoded. AAC-LC, MP3,
    // FLAC and the radio streams are untouched.
    if(fileActive && playerState == NETRADIO_PLAYING && !netPaused.load() &&
       audio.isM4AHeAac())
    {
      const uint32_t dur = audio.getAudioFileDuration();
      const uint32_t cur = audio.getAudioCurrentTime();
      if(dur > 10 && cur + 3 >= dur)
      {
        sysLog("net", "HE-AAC 结尾规避 %lu/%lus", (unsigned long)cur,
               (unsigned long)dur);
        if(resumeCurHash)
        {
          resumePubHash.store(resumeCurHash);
          resumePubEnded.store(true);
          resumeCurHash = 0;
        }
        audio.setMute(true);
        if(audio.isRunning()) audio.stopSong();
        // R244（2026-12-03）：播客/HE-AAC 走的就是这条分支（日志「HE-AAC 结尾规避」），
        // 原来 stopSong 后立刻置 trackEnded 就去起下一集，旧流的解码/TLS/HTTP 缓冲
        // 刚 free、堆还没合并，连续播几集内部堆就越碎越厉害（实测 169→79/39KB，
        // 最终 26/13KB 触发 10 分钟自愈重启）。这里与自然结束分支对齐：清内存 +
        // 每 100ms 复量、最多等 3 秒，堆一够就提前走，让每集都在干净堆上起播。
        netShareTrimMemory(false);
        const uint32_t needNext = NET_PLAY_MIN_HEAP;
        const uint32_t heaacCleanAt = millis();
        for(int w = 0; w < 30 && ESP.getMaxAllocHeap() < needNext; ++w)
        {
          delay(100);                   // 在 netRadioTask 里让出，Idle 回收刚 free 的块
          if((w % 10) == 9) netShareTrimMemory(false);
          if((uint32_t)(millis() - heaacCleanAt) >= 3000) break;
        }
        sysLog("eof", "HE-AAC切集清堆 owner%d 堆%u/%uKB 等%ums", curOwner,
               (unsigned)(ESP.getFreeHeap() / 1024),
               (unsigned)(ESP.getMaxAllocHeap() / 1024),
               (unsigned)(millis() - heaacCleanAt));
        playerState = NETRADIO_IDLE;
        fileActive = false;
        seekRequest = -1;
        trackEndOwner = curOwner;
        trackEndFail = false;
        trackEnded = true;
      }
    }

    // Natural end of a share file: the library clears its running flag at EOF
    // (a pause does too, hence the netPaused guard). Report it once so the
    // owning queue (NetShare / Subsonic / 播客) can start the next entry.
    if(fileActive && playerState == NETRADIO_PLAYING &&
       !netPaused.load() && !audio.isRunning())
    {
      // Nothing was ever decoded: the header or the first frames were
      // rejected. Judged by the latch: the library zeroes its clock at EOF.
      const bool noAudio = !fileHadAudio;
      sysLog("eof", "播完 noAudio%d owner%d", (int)noAudio, curOwner);
      // R218（2026-12-02）：没出过声就断的播客/在线音源，先原地轻量重连再判死。
      // b293 实测新死法：TLS 握手成功、请求已发出，但服务器响应头 9 秒不回
      // 一个字节（库 readHeader timeout 自杀），走到这条 noAudio 路径——
      // R217 挂在 HE-AAC 30s 判失败分支，够不着这里。换一条新 TCP/TLS
      // 常能救活（瞬断）；救活则不当作播完处理，续播点也保留。
      bool noAudioRetried = false;
      if(noAudio && freq == 2 && curOwner != NETRADIO_OWNER_SHARE &&
         playReconLeft > 0 && !stopRequest)
      {
        playReconLeft--;
        noAudioRetried = true;
        sysLog("net", "noAudio 无声失败 -> 原地重连（余 %d 次）",
               (int)playReconLeft);
        const uint32_t rpos = audio.getAudioFilePosition();
        if(audio.isRunning()) audio.stopSong();
        appliedVolume = -1;
        playerState = NETRADIO_CONNECTING;
        bool ok = audio.connecttohost(playUrl,
                                      playUser[0] ? playUser : nullptr,
                                      playPwd[0] ? playPwd : nullptr);
        ok = ok && audio.isRunning();
        if(ok && !stopRequest)
        {
          if(rpos) audio.setAudioFilePosition(rpos);
          audio.setMute(false);
          playerState = NETRADIO_PLAYING;
          playWatchPos = 0;
          playWatchAt = millis();
          fileStartedAt = millis();  // 等待阶梯重新计时
          heaacStep = -1;
          failClearSerial++;         // R146：收掉可能已弹出的失败页
        }
        else
        {
          noAudioRetried = false;    // 重连没成，照常走失败报告
          if(audio.isRunning()) audio.stopSong();
        }
      }
      if(!noAudioRetried)
      {
      // The item is over: drop its resume point so it starts from the top the
      // next time it is picked.
      if(resumeCurHash)
      {
        resumePubHash.store(resumeCurHash);
        resumePubEnded.store(true);
        resumeCurHash = 0;
      }
      audio.setMute(true);
      playerState = NETRADIO_IDLE;
      fileActive = false;
      seekRequest = -1;
      if(noAudio)
        Serial.println("[netradio] file produced no audio");
      else
        Serial.println("[netradio] end of file");
      if(noAudio && curReportFail)
      {
        // 手动选的文件：报告原因并停下，不再无限跳过。
        // 带上库内部的 m4a 判定，方便定位“连上但没声音”的音频。
        char why[96];
        snprintf(why, sizeof(why), "无法解码（HE-AAC%d 非渐进%d 时长%lus）",
                 (int)audio.isM4AHeAac(), (int)audio.isM4ANonProgressive(),
                 (unsigned long)audio.getAudioFileDuration());
        sysLog("net", "解码失败：%s %s", fileLabel[0] ? fileLabel : "?", why);
        recordFileFail(why);
      }
      else if(noAudio && ownerAutoSkips(curOwner))
      {
        trackEndQuick = true;
        skipNotice(fileLabel);
        requestFileAdvance(curOwner);
      }
      else if(noAudio)
      {
        // 播客 / 其它: no auto-skip on a broken episode, report it and stay.
        recordFileFail("无法解码（格式不支持、文件损坏或链接失效）");
      }
      else
      {
        // R240（2026-12-03）：正常播完这一集，真正停掉上一集的流再切下一集。
        // 原来这里只 setMute(true)、没 stopSong()，上一集的解码链/TLS/HTTP
        // 缓冲一直占着内部堆（实测 26/13KB），podcastTick 紧接着就发起下一集，
        // 主循环 IDLE 门槛量到 13KB<16KB 直接判死重启——这才是「播完第1条不往
        // 第2条播、然后崩溃」的真正原因。
        // 在本任务（netRadioTask）里 stopSong 释放旧流，再留一段时间让堆合并
        // 落地（用户要求「跳下一个之前多空一些时间清理上一集、准备下一集」），
        // 每 100ms 复量，够 16KB 就提前结束等待，最多等 3 秒，避免干等。
        if(audio.isRunning()) audio.stopSong();
        audio.setMute(true);
        netShareTrimMemory(false);
        const uint32_t needNext = NET_PLAY_MIN_HEAP;   // R242：10KB
        const uint32_t t0 = millis();
        for(int w = 0; w < 30 && ESP.getMaxAllocHeap() < needNext; ++w)
        {
          delay(100);                   // 在 netRadioTask 里让出，Idle 回收刚 free 的块
          if((w % 10) == 9) netShareTrimMemory(false);
          if((uint32_t)(millis() - t0) >= 3000) break;
        }
        sysLog("eof", "请求下一集 owner%d 清后堆%u/%uKB 等%ums", curOwner,
               (unsigned)(ESP.getFreeHeap() / 1024),
               (unsigned)(ESP.getMaxAllocHeap() / 1024),
               (unsigned)(millis() - t0));
        trackEndOwner = curOwner;
        trackEndFail = false;
        trackEnded = true;
      }
      }
    }

    if(playerState != prevState) stateSerial++;

    // 板型供电/静音跟随播放状态：只有真的在出声时才给 DAC / 功放上电，
    // 暂停、缓冲、失败都回到断电静音，避免 PCM5102 空载输出的底噪。
    {
      static int8_t boardOn = -1;
      const int8_t want = (playerState == NETRADIO_PLAYING && !netPaused.load()) ? 1 : 0;
      if(want != boardOn)
      {
        boardOn = want;
        if(want) boardAudioActive();
        else     boardAudioIdle();
      }
    }
    vTaskDelay(1);
  }
}

bool netRadioInit()
{
  // The local test tone is gone: drop the WAV older builds left in LittleFS.
  LittleFS.remove("/nettest.wav");
  // TLS handshake buffers for the network side. mbedTLS normally takes them
  // from internal DRAM, which on this board is already tight (I2S DMA ring,
  // Wi-Fi, player task stack): a 16 KB handshake buffer could not always be
  // allocated and every HTTPS station then failed with "连接失败" while plain
  // HTTP played. These buffers are never DMA'd, so PSRAM is the better heap;
  // internal RAM stays the fallback when PSRAM is exhausted.
  mbedtls_platform_set_calloc_free(netTlsCalloc, heap_caps_free);
  // Boot only reads the small settings files (/netradio.cfg, Samba/WebDAV,
  // Subsonic): the web page and the config export need them even when the
  // receiver is on the radio. The playlist, the audio path and the player task
  // start on the first entry into 网络播放 (netRadioStart), so nothing of the
  // network player runs while the radio display is up.
  loadNetConfig();
  resumeLoad();
  subsonicInit();
  netShareInit();
  // 多连接列表：首次启动把单份配置迁移成第一条，然后让选中的连接生效。
  ncInit();
  for(int k = 0; k < NC_KIND_COUNT; k++)
    if(ncCount(k) > 0) ncApply(k, ncActive(k));
  podcastInit();
  qtfmInit();
  return(true);
}

// First entry into 网络播放: load the playlist and start the player task.
// Idempotent; nothing here runs while the receiver is on the radio.
void netRadioStart()
{
  if(netRadioStarted) return;
  netRadioStarted = true;
  // Strongest link for browsing and streaming (Network.cpp uses the same
  // maximum; setting it again here covers a link raised before that event).
  WiFi.setTxPower(WIFI_POWER_19_5dBm);
  loadPlaylist();
  if(!netRadioTaskHandle)
    // Priority 3, above the UI loop (1): a whole-panel redraw must never starve
    // the FLAC/AAC decoder. The task sleeps 1 ms per pass, so the UI still gets
    // its turns.
    xTaskCreatePinnedToCore(netRadioTask, "netradio", 16384, nullptr, 3,
                            &netRadioTaskHandle, 1);
}

// 播放器首次大分配要一块连续内部堆；长时间跑网络功能后堆总量够、连续块不够
// （实测空闲 81 KB 但最大块只剩 30 KB）。空闲时先占住一块，播放前再释放：
// free 掉的这块本身仍是连续的，最大连续块立刻抬起来，TLS/解码就能落下。
// R244（2026-12-03）：原来是 44 KB——那是 TLS 缓冲还在内部堆的年代给 TLS 留的。
// 现在 mbedtls 缓冲早已重定向 PSRAM（netTlsCalloc），起播门槛也降到 10 KB，
// 再占 44 KB 就是白糟蹋 28 KB 内部堆（内部 heap 一共才 320 KB）。降到 16 KB：
// 仍高于 10 KB 门槛、留足起播余量，同时把 28 KB 还给系统供连续播放周转。
#define PLAY_RESERVE_BYTES (16U * 1024U)
static void *playReserve = nullptr;
int netRadioState();

static void playReserveHold()
{
  // 播放中或已有请求在排队时不要再占：那会把播放器刚腾出的连续块又切走。
  if(playReserve || fileRequest || netRadioState() != NETRADIO_IDLE) return;
  playReserve = malloc(PLAY_RESERVE_BYTES);
  if(!playReserve)
  {
    // 这里不要清浏览列表：界面可能正显示着它。只在 1 分钟打一次日志，
    // 方便看出「播放结束后没抢回连续块」到底发生在什么时候。
    static uint32_t lastLog = 0;
    if((uint32_t)(millis() - lastLog) > 60000)
    {
      lastLog = millis();
      sysLog("net", "预占失败 堆%u/%uKB 需%u",
             (unsigned)(ESP.getFreeHeap() / 1024),
             (unsigned)(ESP.getMaxAllocHeap() / 1024),
             (unsigned)(PLAY_RESERVE_BYTES / 1024));
    }
  }
}

static void playReserveRelease()
{
  if(!playReserve) return;
  free(playReserve);
  playReserve = nullptr;
}

// R214（2026-12-02 21:15）：内部堆碎片自愈。长时间跑网络功能后内部堆只碎不还
// （2026-12-02 晚实测：开机 83/43KB → 几轮播放失败+浏览播客后 27/13KB），播放
// 被「内存不足」挡掉，继续恶化会把主循环饿死、看门狗复位（当晚实录两次）。
// 空闲时分级自救：先回收空闲浏览任务，5 秒后还不行连目录列表一起还；若持续
// 10 分钟仍凑不出 16KB 连续块（连播客的 TLS 都落不下），记日志后优雅重启——
// 重启发生在空闲时，只相当于重新开机，好过「点播放被拒→看门狗咬人」。
// R216（2026-12-02）：①堆趋势日志不再只限空闲，播放中也每 2 分钟记一行——
// 实测播放中堆会持续碎化（47/30KB→30/13KB），没有趋势数据就看不到渗漏速度；
// ②播放中加「轻度」巡检：最大块掉下 16KB 时限频 15 秒回收浏览任务
// （netShareTrimMemory(true) 只还浏览/探测，不碰播放资源），给 TLS 挤出
// 连续块，缓解越播越卡→TLS 变慢→断流的死亡螺旋。深回收/重启仍只在空闲做。
static uint32_t heapLowSince = 0;    // 非零 = 内部堆最大块掉下 16KB 的时刻
static bool heapDeepTrimmed = false; // 第二级回收（连目录列表）是否已做过
static uint32_t heapTrendAt = 0;     // 上次堆趋势日志时刻
static uint32_t heapBusyTrimAt = 0;  // 播放中轻度回收的上次时刻（限频）

static void heapSelfHeal()
{
  const uint32_t now = millis();
  if((uint32_t)(now - heapTrendAt) > 120000)
  {
    heapTrendAt = now;
    sysLog("net", "堆趋势 堆%u/%uKB psram%uKB",
           (unsigned)(ESP.getFreeHeap() / 1024),
           (unsigned)(ESP.getMaxAllocHeap() / 1024),
           (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) / 1024));
  }

  const bool idle = netRadioState() == NETRADIO_IDLE &&
                    !fileRequest.load() && playRequest.load() < 0;
  if(!idle)
  {
    // R216：播放/连接/排队期间不干预深回收（计时清零），只做轻量巡检。
    heapLowSince = 0;
    heapDeepTrimmed = false;
    if(playerState == NETRADIO_PLAYING &&
       ESP.getMaxAllocHeap() < NET_PLAY_MIN_HEAP &&   // R242：10KB，与起播门槛一致
       (uint32_t)(now - heapBusyTrimAt) > 15000)
    {
      heapBusyTrimAt = now;
      sysLog("net", "播放中堆紧张 堆%u/%uKB 回收浏览任务(轻度)",
             (unsigned)(ESP.getFreeHeap() / 1024),
             (unsigned)(ESP.getMaxAllocHeap() / 1024));
      netShareTrimMemory(true);
    }
    return;
  }

  const uint32_t need = NET_PLAY_MIN_HEAP;   // R242：与播放门槛一致（10KB）
  if(ESP.getMaxAllocHeap() >= need)    // 够用：清零计时，什么都不做
  {
    heapLowSince = 0;
    heapDeepTrimmed = false;
    return;
  }

  if(!heapLowSince)                    // 刚掉下 16KB：第一级回收（保目录列表）
  {
    heapLowSince = now;
    sysLog("net", "堆紧张 堆%u/%uKB 先回收浏览任务",
           (unsigned)(ESP.getFreeHeap() / 1024),
           (unsigned)(ESP.getMaxAllocHeap() / 1024));
    netShareTrimMemory(true);
    return;
  }
  if(!heapDeepTrimmed && (uint32_t)(now - heapLowSince) >= 5000)
  {
    heapDeepTrimmed = true;            // 5 秒还没恢复：连目录列表一起还
    netShareTrimMemory(false);
    return;
  }
  if((uint32_t)(now - heapLowSince) >= 600000)  // 10 分钟仍凑不出 16KB
  {
    sysLog("net", "堆碎片10分钟未恢复 堆%u/%uKB 自动重启自愈",
           (unsigned)(ESP.getFreeHeap() / 1024),
           (unsigned)(ESP.getMaxAllocHeap() / 1024));
    // R243（2026-12-03）：这条 10 分钟自愈路径此前直接 ESP.restart()，
    // 没打「回网络播放」标记；复位原因是软件重启（非崩溃），开机恢复两个
    // 条件都不满足 → 掉回收音机（用户实测「错误页卡住→重启后进收音机」）。
    // 与 R228 的 2 秒自愈路径口径一致：在网播/电视界面才打标，其它界面不动。
    if(currentCmd == CMD_NETPLAY || currentCmd == CMD_NETTV)
      rebootReturnMarkNetplay();
    // R233：同 R228 自愈路径，重启前刷整环日志到 Flash 快照。
    sysLogSaveFlash();
    delay(300);                        // 给环形日志/串口留落盘时间
    ESP.restart();
  }
}

void netRadioTick()
{
  // R240：切集准备状态机（主循环推进，UI 读状态显示「下一集准备中」）。
  // 下一集一出声就立刻清除——不空等满 10 秒；10 秒还没出来升到 stage2
  // （连接较慢，延长到 30 秒）；30 秒仍没出来才判失败、报错并收起状态。
  if(nextPrepStage.load() != 0)
  {
    const bool nowPlaying = (playerState == NETRADIO_PLAYING && !netPaused.load());
    if(nowPlaying)
    {
      sysLog("pod", "准备完成 下一集已出声 用时%ums",
             (unsigned)(millis() - nextPrepAt));
      netRadioNextPrepareEnd();
    }
    else
    {
      const uint32_t el = millis() - nextPrepAt;
      if(nextPrepStage.load() == 1 && el >= 10000)
      {
        nextPrepStage.store(2);
        sysLog("pod", "准备超10秒 延长等待到30秒");
      }
      if(nextPrepStage.load() == 2 && el >= 30000)
      {
        sysLog("pod", "准备超30秒 报连接失败");
        statusShow("下一集连接失败", "网络异常或音频不可用", 5000);
        recordFileFail("下一集连接超时");
        netRadioNextPrepareEnd();
      }
    }
  }

  // 空闲时预占连续块，播放时释放（见 playReserveRelease 的说明）。
  playReserveHold();
  // R214：空闲时巡检内部堆碎片，分级回收，10 分钟救不回来就优雅重启。
  heapSelfHeal();

  // 发射功率也是两边分开的：只在网络播放界面用最高档，切回收音机就恢复
  // 原来的 17 dBm（WiFi 事件可能重置功率，所以每 2 s 复核一次）。
  static bool txMax = false;
  static uint32_t txAt = 0;
  if(currentCmd == CMD_NETPLAY)
  {
    if(!txMax || (uint32_t)(millis() - txAt) > 2000)
    {
      txAt = millis();
      if(WiFi.getTxPower() != WIFI_POWER_19_5dBm)
        WiFi.setTxPower(WIFI_POWER_19_5dBm);
      txMax = true;
    }
  }
  else if(txMax)
  {
    WiFi.setTxPower(WIFI_POWER_17dBm);
    txMax = false;
  }

  // Deferred config writes, 5 s after the last change. The receiver's own
  // settings are saved by prefsTickTime() into NVS; these two files are the
  // network side and keep their own timers.
  if(netCfgDirty && (int32_t)(millis() - netCfgDue) >= 0)
    netRadioConfigFlush();
  netShareConfigTick();

  // 记忆播放: absorb the position the audio task published (also while the
  // 网络播放 screen is already gone, so a stop after leaving is kept).
  netRadioResumeTick();

  // R232（2026-12-03）：网络播放 CPU 三档，收音机/其它界面固定 80 MHz 不动。
  //   240 = 网播界面空闲、起播/连接、缓冲吃紧（原来的满速档，保持流畅）
  //   160 = 稳态播放且缓冲连续充足 8 秒（唯一自动降档，省电降发热）
  //    80 = 非网播（收音机、设置页等）—— 原来就锁死的档，绝不动。
  // HE-AAC 等慢解码会让缓冲下降，自然落到 240，不用 singles out 编解码器。
  //
  // 不留雷的约束：
  //  ① 目标档每秒只判一次，不在每个 loop 摸音频缓冲区（它有互斥锁）；
  //     刚进网播（目标仍是 80）时强制立即判一次，不等那一秒。
  //  ② 升档立即、降档要缓冲连续充足 8 秒，避免抖动导致来回跳。
  //  ③ 切档后 2 秒冷却，锁住真实频率，不让相邻判定立刻再切。
  //  ④ 退出网播立刻清计时和冷却，回来时第一拍就能生效；睡眠/网页改引脚
  //     等其它路径动过频率后，也靠真实频率比对在下一拍纠正回来。
  //  ⑤ S3 这三档都是 PLL 供电、APB 恒 80 MHz，变频不影响 I2S/WiFi 时钟。
  static uint32_t cpuWant = 80;      // 上次判定出的目标档（80 = 未进网播）
  static uint32_t cpuCoolUntil = 0;  // 切档冷却截止
  static uint32_t cpuHighSince = 0;  // 缓冲连续充足的起点
  static uint32_t cpuLastMs = 0;     // 上次判定时刻
  const int st = playerState.load();
  const bool netBusy = (st != NETRADIO_IDLE) || (currentCmd == CMD_NETPLAY);

  if(!netBusy)
  {
    if(cpuWant != 80)                // 刚退出网播：立刻恢复 80，不受冷却期拖延
    {
      cpuWant = 80;
      cpuCoolUntil = 0;
    }
    cpuHighSince = 0;
  }
  else if((uint32_t)(millis() - cpuLastMs) >= 1000 || cpuWant == 80)
  {
    cpuLastMs = millis();
    if(st != NETRADIO_PLAYING)
    {
      // 界面空闲 / 连接中：保持原来的 240，旋钮重绘和 TLS 握手都不降速。
      cpuWant = 240;
      cpuHighSince = 0;
    }
    else
    {
      // 稳态播放：缓冲连续充足 8 秒才降到 160；否则一律 240。
      const bool ran = audio.isRunning();
      const uint32_t filled = ran ? audio.inBufferFilled() : 0;
      const uint32_t total = ran ? audio.getInBufferSize() : 0;
      // 低于 12.5% 吃紧、高于 25% 充足（2 MB 池 → 256KB / 512KB）。
      const uint32_t lowMark  = total ? total / 8 : 256U * 1024U;
      const uint32_t highMark = total ? total / 4 : 512U * 1024U;
      if(!ran || filled < lowMark)   // 吃紧或未起播：立即回 240
      {
        cpuWant = 240;
        cpuHighSince = 0;
      }
      else if(filled > highMark)     // 充足：起算滞回
      {
        if(!cpuHighSince) cpuHighSince = millis();
        cpuWant = (millis() - cpuHighSince >= 8000) ? 160 : 240;
      }
      else                           // 中间带：保持现状，不来回跳
      {
        cpuHighSince = 0;
      }
    }
  }

  uint32_t want = cpuWant;
  if((uint32_t)(millis() - cpuCoolUntil) < 2000)
    want = getCpuFrequencyMhz();     // 冷却期锁住真实频率
  const uint32_t nowFreq = getCpuFrequencyMhz();
  if(nowFreq != want)
  {
    setCpuFrequencyMhz(want);
    cpuCoolUntil = millis();
    sysLog("cpu", "网络播放变频 %u→%u MHz (state %d)",
           (unsigned)nowFreq, (unsigned)want, st);
  }

  // Applying a new pin wiring needs a clean restart; give the web response
  // two seconds to reach the browser first.
  if(rebootRequest && millis() >= rebootAt)
  {
    Serial.println("[netradio] restarting (web / pin request)");
    Serial.flush();
    // 和菜单「软重启」一样先落盘，避免复位时 Flash 还在写。
    netRadioConfigFlush();
    prefsSave(SAVE_SETTINGS | SAVE_CUR_BAND);
    // R229：网络播放里的自愈重启要回到网络播放界面，否则用户会看到
    // 「重启完怎么跑到收音机去了」。标记只在启动时读取一次并清除。
    if(rebootToNetplay) rebootReturnMarkNetplay();
    // R233：自愈重启前把整个 PSRAM 日志环（256 条）刷到 LittleFS 快照，
    // 重启后 diskInit() 会读回，抓 /log 就能看到触发这次重启的现场。
    sysLogSaveFlash();
    delay(100);
    ESP.restart();
  }

  // Show a connection failure once. statusShow() runs on the main task only.
  if(failPsram.exchange(false))
  {
    char why[64];
    snprintf(why, sizeof(why), "音频初始化失败：内存不足（堆剩 %uKB）",
             (unsigned)(ESP.getFreeHeap() / 1024));
    statusShow(failName, why, 6000);
  }
  else if(failReport.exchange(false))
  {
    char why[64];
    snprintf(why, sizeof(why), "网络错误：连接失败（已重试 %d 次）",
             NETRADIO_RETRY_MAX);
    statusShow(failName, why, 6000);
  }

  // Advance the Samba/WebDAV queue or the Subsonic playlist when a track
  // ended on its own (each queue only sees its own notice). Only worth
  // running once the player has been started from 网络播放.
  if(netRadioStarted)
  {
    netShareTick();
    subsonicTick();
    podcastTick();
  }

  // "Skipped that one" comes last: the next track's "连接中..." status raised
  // by the ticks above must not hide why the previous file did not play.
  if(skipReport.exchange(false))
  {
    // A folder full of broken files would otherwise flash one notice per file.
    // Count the run and show a single line while the queue keeps advancing.
    static uint32_t lastSkipAt = 0;
    static int skipRun = 0;
    const uint32_t now = millis();
    if(lastSkipAt && (uint32_t)(now - lastSkipAt) < 8000) skipRun++;
    else skipRun = 1;
    lastSkipAt = now;
    char title[48];
    if(skipRun > 1)
      snprintf(title, sizeof(title), "无法播放，已跳过 %d 次", skipRun);
    else
      strlcpy(title, "已跳过无法播放的文件", sizeof(title));
    statusShow(title, skipName[0] ? skipName : nullptr, 2500);
  }
}

int netRadioCount()
{
  return(stationCount);
}

const char *netRadioName(int idx)
{
  if(idx < 0 || idx >= stationCount) return("");
  return(stations[idx].name);
}

const char *netRadioUrl(int idx)
{
  if(idx < 0 || idx >= stationCount) return("");
  return(stations[idx].url);
}

// Group lookups go through the index built by buildGroupIndex(): O(1) even
// with the full 1000-station playlist.
int netRadioGroupCount()
{
  return(netGroupCount);
}

const char *netRadioGroupName(int idx)
{
  if(idx < 0 || idx >= netGroupCount) return("");
  return(netGroups[idx].name);
}

int netRadioGroupOfStation(int stationIdx)
{
  if(!stationGroup || stationIdx < 0 || stationIdx >= stationCount) return(-1);
  return(stationGroup[stationIdx]);
}

int netRadioGroupStationCount(int idx)
{
  if(idx < 0 || idx >= netGroupCount) return(0);
  return(netGroups[idx].count);
}

int netRadioStationInGroup(int groupIdx, int pos)
{
  if(!groupItems) return(-1);
  if(groupIdx < 0 || groupIdx >= netGroupCount) return(-1);
  if(pos < 0 || pos >= netGroups[groupIdx].count) return(-1);
  return(groupItems[netGroups[groupIdx].start + pos]);
}

int netRadioState()
{
  return(playerState);
}

int netRadioCurrent()
{
  return(playerStation);
}

void netRadioToggle(int idx)
{
  if(idx < 0 || idx >= stationCount) return;

  // Playing the same station again stops it (only while it is really on).
  if(playerStation == idx && playerState != NETRADIO_IDLE)
  {
    stopRequest = true;
    return;
  }
  if(playerState != NETRADIO_IDLE)
    stopRequest = true;   // switching: drop the current stream first

  if(WiFi.status() != WL_CONNECTED)
  {
    statusShow("未连接 Wi-Fi", "电台播放需要联网，热点无互联网", 5000);
    return;
  }

  // Immediate feedback; the player task reports success (marker) or failure.
  statusShow(stations[idx].name, "连接中...", 3000);
  subsonicResetPlaying();
  resumeSeek = 0;        // a station has no file position
  playRequest = idx;
}

// Explicit start used by the group list. Unlike the toggle there is no stop
// path: the station is already playing, paused or a different one is on air,
// every case ends with this station playing.
void netRadioPlay(int idx)
{
  if(idx < 0 || idx >= stationCount) return;

  if(playerStation == idx && playerState != NETRADIO_IDLE)
  {
    // Paused: resume. The player task pushes the change to the decoder on its
    // next pass (netPaused vs appliedPause), so only the flag is cleared here.
    if(netPaused.exchange(false)) stateSerial++;
    return;
  }

  if(WiFi.status() != WL_CONNECTED)
  {
    statusShow("未连接 Wi-Fi", "电台播放需要联网，热点无互联网", 5000);
    return;
  }

  // 同 netRadioPlayUrl()：没在播时才按现状判内存（正在播时旧流的缓冲还占着，
  // 量出来必然偏小）。换台由下面的 stopRequest 先停旧流，任务停完才 connect。
  const bool busy = (playerState != NETRADIO_IDLE);
  if(!busy && ESP.getMaxAllocHeap() < 24U * 1024U)
  {
    // R228：与 netRadioPlayUrl 一致，堆碎片化时停在 IDLE 会让后续换台全被拒，
    // 安排 2 秒后优雅重启自愈，避免「点什么都未播放」卡死。
    statusShow(stations[idx].name, "内存不足，正在重启整理…", 5000);
    sysLog("net", "换台门槛拒绝 堆碎片 安排2秒后重启自愈");
    netRadioRequestReboot(2000);
    return;
  }

  if(busy)
    stopRequest = true;             // switch away from the current stream
  statusShow(stations[idx].name, "连接中...", 3000);
  subsonicResetPlaying();
  resumeSeek = 0;                   // a station has no file position
  playRequest = idx;
}

void netRadioStop()
{
  netPaused = false;
  appliedPause = false;
  stopRequest = true;
}

// R191an: 电视侧栏转音量时把新值当场推给外部 MP3 解码器。radio 路径仍由
// netRadioTask 每轮检查 appliedVolume 下发，电视路径没有这个循环，所以只
// 在 tvAudioActive 时直接写；不碰 Flash（保存仍在退出编辑态时完成）。
static void netTvVolumePush(uint8_t v)
{
  if(!tvAudioActive.load() || !i2sReady) return;
  audio.setVolume(v);
  appliedVolume = v;
}

// R191ar: 电视侧栏「偏」= 音频偏移，单位 0.1 秒。R191az 语义反转（方案 B）：
//   负值（减）= 音频延后 N×0.1 秒——块在 PSRAM 环形队列里压 N×0.1 秒再喂解码器；
//   正值（加）= 音频提前——直播音频无法比到达更早，等效实现为视频延后，
//   由 NetTV 的视频帧延迟队列处理（netTvVideoDelayApplyOffset / tvVDelay*）。
// 上限 ±5.0 秒（±50，用户定，省 PSRAM）。换台/进出电视时清队列；
// R191av：改偏移不清队列（只平移到期时间），边听边调全程有声。
static int8_t  tvAudioOffsetDeci = 0;          // -50..50，0.1 秒为单位
// R191av: 字节环形缓冲替代原 32 槽 × 8192B 固定队列。旧队列最多缓冲约 8 秒
// （128kbps MP3 一块约 250ms），偏移设到 8 秒以上时块等不到到期就被挤掉，
// 一块也进不了解码器 → 彻底静音。按字节计后 ±9.0 秒内任意常见码率都放得下。
static constexpr size_t   TV_DELAY_CAP   = 1024UL * 1024UL;  // 1 MB (PSRAM)
static constexpr uint16_t TV_DELAY_SLOTS = 512;              // 块元数据容量
static constexpr uint32_t TV_AUDIO_LATE_MS = 400;           // R191bb: 迟到超过此值丢块，不灌 InBuff
struct TvDelayChunk { uint32_t due; uint16_t len; uint32_t off; };
static TvDelayChunk tvDelayChunks[TV_DELAY_SLOTS];  // 静态 RAM 元数据（约 6 KB）
static uint8_t *tvDelayBuf  = nullptr;              // ps_malloc: TV_DELAY_CAP
static uint16_t tvDelayHead = 0;                    // 写端（新块入队处）
static uint16_t tvDelayTail = 0;                    // 读端（最老的块）
static uint32_t tvDelayWrOff = 0;                   // 下一块在 buf 里的写入偏移
static size_t   tvDelayBytes = 0;                   // 当前缓冲字节数

static void tvAudioDelayClear()
{
  tvDelayHead = tvDelayTail = 0;
  tvDelayWrOff = 0;
  tvDelayBytes = 0;
}

// 丢掉最老的一块（队满挤掉 / 偏移调整时按需丢弃）。
static void tvDelayDropOldest()
{
  if(tvDelayTail == tvDelayHead) return;
  tvDelayBytes -= tvDelayChunks[tvDelayTail].len;
  tvDelayTail = (tvDelayTail + 1) % TV_DELAY_SLOTS;
}

void netRadioSetAudioOffset(int8_t deci)
{
  if(deci < -30) deci = -30;             // R191az: 上限 ±3.0 秒（用户定）
  if(deci > 30) deci = 30;
  if(deci == tvAudioOffsetDeci) return;
  // R191av/R191az: 不清队列。音频延迟 = off<0 ? -off*100 : 0 ms（负值才延后），
  // 已排队块的到期时间按「音频延迟的变化量」整体平移：延迟调大 → 平滑增大、
  // 不断声；调小/归零 → 到期时间前移、声音快速追上。彻底消除「拧一格哑 0.1 秒」。
  const int32_t oldDelay = tvAudioOffsetDeci < 0 ? -(int32_t)tvAudioOffsetDeci * 100 : 0;
  const int32_t newDelay = deci < 0 ? -(int32_t)deci * 100 : 0;
  const int32_t deltaMs = newDelay - oldDelay;
  for(uint16_t i = tvDelayTail; i != tvDelayHead; i = (i + 1) % TV_DELAY_SLOTS)
  {
    const int64_t due = (int64_t)tvDelayChunks[i].due + deltaMs;
    tvDelayChunks[i].due = (uint32_t)(due < 0 ? 0 : due);
  }
  tvAudioOffsetDeci = deci;
}

int8_t netRadioAudioOffset() { return tvAudioOffsetDeci; }

// R191p: 外部喂数据模式（网络电视单连接复用）。
// 注意：这里直接操作 audio 对象（本文件内的 static 实例），不经过 netRadio 的
// 状态机/stopRequest —— 否则后台 netRadio 任务会跟外部流抢占解码器。
// beginExternalMP3 内部已 stopSong() 清理旧播放状态。
bool netRadioBeginExternalMP3()
{
  tvAudioDelayClear();
  // R191z: 网络电视不经过 netRadioTask，之前从没调过 ensureI2S()/setPinout()，
  // m_f_I2S_init 一直是 false —— audioTask 里 `if (m_f_I2S_init) performAudioTask()`
  // 永远跳过解码，音频块全堆在 InBuff（/log 显示「音频已喂 600 块」却没声音）。
  // 这里补上 I2S 初始化；已初始化时 ensureI2S 立即返回 true，可重复调用。
  if(!ensureI2S("网络电视"))
  {
    sysLog("tv", "外部音频失败：I2S 初始化失败");
    return false;
  }
  // ensureI2S 会 setMute(true)，且音频任务的网络播放音量独立于收音机旋钮。
  // 和 netRadioTask 起播时（1395/1674 行）一致：先设网络播放音量、再解除静音。
  // beginExternalMP3 内 `m_audio_items.mute = m_f_mute` 会保留这里的 false。
  int vol = cfgVolume.load();
  audio.setVolume(vol);
  appliedVolume = vol;
  audio.setMute(false);
  sysLog("tv", "外部音频 I2S 就绪 音量=%d", vol);
  return audio.beginExternalMP3();
}

// R191ae: 换台轻量复位。不重建 I2S / decoder，只清缓冲与 DSP 状态，
// 避免 stopSong 等解码锁造成 1 秒级主循环阻塞和跨台 Huffman 串扰。
void netRadioResetExternalMP3()
{
  tvAudioDelayClear();
  audio.resetExternalMP3();
}

// R191bb: 每 tick 由 netTvTick() 调用，把到期块喂进解码器。
// 旧版只在收到新音频块时查到期，网络一静默队列就没人驱动；现在改成
// 独立驱动，且迟到太多的块跳过不喂 —— 宁可短暂丢字，也不把主循环阻塞后的
// 积压一次性灌进 InBuff 造成持续漂移（19:14 日志实证的「卡卡卡」根因）。
void netRadioPumpExternalMP3()
{
  const uint32_t now = millis();
  while(tvDelayTail != tvDelayHead &&
        (int32_t)(now - tvDelayChunks[tvDelayTail].due) >= 0)
  {
    const uint32_t due = tvDelayChunks[tvDelayTail].due;
    if((int32_t)(now - due) <= (int32_t)TV_AUDIO_LATE_MS)
      audio.feedExternalMP3(tvDelayBuf + tvDelayChunks[tvDelayTail].off,
                            tvDelayChunks[tvDelayTail].len);
    tvDelayDropOldest();
  }
}

// R191bb: 音频块带 pts 到期时刻入队，不再「收到即喂」。
// 用户负偏移语义原样保留：减 = 音频延后 |off|×0.1 秒（叠加在 pts due 上）。
size_t netRadioFeedExternalMP3(const uint8_t* data, size_t len, uint32_t dueMs)
{
  netRadioPumpExternalMP3();          // 先喂到期块
  // R191bn: 板端兜底。推流端 v13.5 已丢弃 ID3v2 标签，这里再挡一层——
  // 万一旧版 avmux / 换台残留把 ID3 标签当音频块送过来，直接丢弃，
  // 绝不喂进 MP3 解码器（否则起播报 invalid Huffman / overran bitstream 破音）。
  // ID3 标签在流里是独立一块（实测 44 字节整块、后面才是 FF FB 真实帧），
  // 丢整块不会丢音频数据。
  if(len >= 3 && data[0] == 'I' && data[1] == 'D' && data[2] == '3') return 0;
  const int off = tvAudioOffsetDeci;
  const uint32_t delay = off < 0 ? (uint32_t)(-off) * 100UL : 0;
  const uint32_t due = dueMs + delay;
  // 迟到太多直接丢：不灌 InBuff、不制造 MP3 码流断裂
  if((int32_t)(millis() - due) > (int32_t)TV_AUDIO_LATE_MS) return 0;
  if(!tvDelayBuf) tvDelayBuf = (uint8_t*)ps_malloc(TV_DELAY_CAP);
  if(!tvDelayBuf) return audio.feedExternalMP3(data, len);             // PSRAM 不足降级
  if(len > TV_DELAY_CAP) return audio.feedExternalMP3(data, len);      // 异常大块直喂
  // 空间不够时丢最老块，直到放得下（1MB 下正常码率几乎不会触发）。
  while(TV_DELAY_CAP - tvDelayBytes < len && tvDelayTail != tvDelayHead)
    tvDelayDropOldest();
  // 块不允许跨越缓冲区末尾（feedExternalMP3 需要连续内存）：写入点越界时
  // 回卷到 0，并把占据 [0, len) 区域的最老块丢掉，保证写入区与残留块不重叠。
  if(len == 0) return 0;
  if(tvDelayWrOff >= TV_DELAY_CAP || tvDelayWrOff + len > TV_DELAY_CAP)
  {
    tvDelayWrOff = 0;
    while(tvDelayTail != tvDelayHead && tvDelayChunks[tvDelayTail].off < len)
      tvDelayDropOldest();
  }
  if(TV_DELAY_CAP - tvDelayBytes < len)                // 队列空仍放不下（几乎不可能）
    return audio.feedExternalMP3(data, len);
  TvDelayChunk &c = tvDelayChunks[tvDelayHead];
  c.off = tvDelayWrOff;
  c.len = (uint16_t)len;
  c.due = due;                         // R191bb: pts 统一时间轴上的到期时刻
  memcpy(tvDelayBuf + tvDelayWrOff, data, len);
  tvDelayWrOff += len;
  tvDelayBytes += len;
  tvDelayHead = (tvDelayHead + 1) % TV_DELAY_SLOTS;
  return len;
}

void netRadioEndExternalMP3()
{
  tvAudioDelayClear();
  audio.endExternalMP3();
}

// Pause / resume the current playback (station or file). State stays
// NETRADIO_PLAYING while paused; the UI shows "已暂停" via netRadioPaused().
bool netRadioPaused()
{
  return(netPaused.load());
}

bool netRadioTogglePause()
{
  bool p = !netPaused.load();
  netPaused.store(p);
  stateSerial++;
  return(p);
}

void netRadioPlayFs(fs::FS &fs, const char *path, const char *label,
                    uint32_t size, bool reportFail, int owner)
{
  if(WiFi.status() != WL_CONNECTED)
  {
    statusShow(label, "Samba 播放需要联网", 5000);
    return;
  }
  // 换源先丢掉上一路：任务下一轮立刻 stopSong()/setMute(true)，
  // 解码缓冲还回内部堆；暂停标志也一起清，界面不沿用上一次的「已暂停」。
  if(playerState != NETRADIO_IDLE || playRequest.load() >= 0 || fileRequest.load())
  {
    if(netPaused.exchange(false)) stateSerial++;
    stopRequest = true;
  }
  playFs = &fs;
  strlcpy(playFsPath, path, sizeof(playFsPath));
  strlcpy(fileLabel, label, sizeof(fileLabel));
  playUser[0] = playPwd[0] = '\0';
  reqSizeHint = size;
  reqReportFail = reportFail;
  reqOwner = owner;
  subsonicResetPlaying();
  podcastResetPlaying();
  resumeSeek = resumeLookup(resumeHash(path));
  statusShow(label, "连接中...", 3000);
  fileReqAt = millis();
  fileRequest = 1;
}

void netRadioPlayUrl(const char *url, const char *user, const char *pwd,
                     const char *label, uint32_t size, bool reportFail,
                     int owner)
{
  if(WiFi.status() != WL_CONNECTED)
  {
    statusShow(label, "网络播放需要联网", 5000);
    return;
  }
  // 音频库建立一条流要 ~46 KB 连续堆，但明文 HTTP 用得更少：按协议分档，
  // 内部堆紧张时不要连明文电台一起挡掉。
  // 播放前先回收空闲的浏览任务（20 KB 栈在内部堆上），碎片严重时这一步就能
  // 腾出足够大的连续块；仍不够才拒绝，并且这次一定写日志，不再静默失败。
  // R242：门槛已按协议统一，tls 判定不再参与门槛计算（保留日志口径说明）。
  // 明文 HTTP 的库缓冲全在 PSRAM（2 MB 输入环等），起播只需要几 KB 内部堆。
  // 原来按 26 KB 判，实测最大块 21 KB 就被挡在门外（显示「未在播放」）。
  // HTTPS 也不再按 40 KB 判：mbedtls 的 TLS 缓冲是 16 KB 收 + 4 KB 发分开
  // 申请的，实测停掉电台后最大连续块只有 30 KB，按 40 KB 判会把播客全挡死。
  // R170（2026-11-28）：cstcloud https 点播现场 堆82→49/最大块20KB 被 24 KB
  // 挡成「内存不足」，而 TLS 单次最大分配其实是 16 KB；门槛统一降到 16 KB，
  // 让 20 KB 的块能进（真不够库会报 TLS 错误，失败路径照常记录）。
  const uint32_t need = NET_PLAY_MIN_HEAP;   // R242：10KB（原 16KB 把 13KB 的播客挡死）
  // 先释放空闲时预占的连续块：它本身就是一整块，最大连续块立刻抬到 44 KB，
  // 碎片再严重也能让 TLS/解码的首次大分配落得下。
  playReserveRelease();
  // 正在播电台/文件时不能在这里量内存：旧流的解码缓冲还占着（实测电台在播时
  // 最大连续块只剩 30 KB），量出来必然不够，于是明明能放的播客被挡成「未在
  // 播放，已暂停」，点一下反而把还在播的电台恢复出来。任务接单后会先
  // stopSong() 放掉旧流，真正的大分配在那之后，门槛放到那里再判（见
  // fileRequest 分支）。这里只挡「本来就没在播」的情况。
  const bool busy = (playerState != NETRADIO_IDLE) ||
                    playRequest.load() >= 0 || fileRequest.load() != 0;
  // 换源：上一路立刻停（任务下一轮 stopSong() 把解码缓冲还回内部堆），
  // 暂停标志一起清，界面不再显示上一次的「已暂停」。
  if(busy)
  {
    if(netPaused.exchange(false)) stateSerial++;
    stopRequest = true;
  }
  if(!busy)
  {
    if(ESP.getMaxAllocHeap() < need)
      netShareTrimMemory(true);
    if(ESP.getMaxAllocHeap() < need)
      netShareTrimMemory(false); // 还不行就连目录列表一起还，尽量凑出连续块
    uint32_t maxAlloc = ESP.getMaxAllocHeap();
    const uint32_t maxAllocFirst = maxAlloc;
    // R236（2026-12-03）：播完上一集切下一集时，EOF 已把状态置成 IDLE，走的
    // 正是这条门槛；而 R228 的「深回收+延时+复量」只加在 fileRequest 分支，
    // 这里第一次量到 13KB 就直接判死重启，恰好绕过了 R228。按用户要求：
    // 上一集的内存先清干净，再给堆一点时间合并、复量一次，够就继续缓存/播放
    // 下一集；仍不够才重启自愈。
    bool remeasured = false;
    if(maxAlloc < need)
    {
      // R240：与 EOF 分支的清理等待保持一致，最多 3 秒、每 100ms 复量，
      // 期间周期性深回收，堆一够 16KB 就立刻起播下一集。原来只等 600ms，
      // 碰上刚 stopSong、堆还在碎片合并就来不及，仍会误判重启。
      for(int w = 0; w < 30 && maxAlloc < need; ++w)
      {
        delay(100);
        if((w % 10) == 9) netShareTrimMemory(false);
        maxAlloc = ESP.getMaxAllocHeap();
      }
      remeasured = true;
    }
    if(maxAlloc < need)
    {
      sysLog("net", "拒绝播放 堆%u/%uKB→%uKB 需%u %s",
             (unsigned)(ESP.getFreeHeap() / 1024),
             (unsigned)(maxAllocFirst / 1024), (unsigned)(maxAlloc / 1024),
             (unsigned)(need / 1024), label ? label : "");
      // R240：播客切集场景不走重启——重启会抹掉「准备中」状态、回到网络播放
      // 看着像「点不动」。交给切集状态机：界面显示准备中，10 秒升连接较慢，
      // 30 秒仍不成才报错。这里直接返回，fileRequest 不置位、保持 IDLE。
      if(owner == NETRADIO_OWNER_PODCAST && netRadioNextPreparing())
      {
        sysLog("net", "IDLE门槛拒绝 播客切集交给准备状态机 不重启");
        return;
      }
      // R228：这是「点什么都未播放」的直接卡点。堆已深回收仍凑不出 16KB，
      // 说明内部堆严重碎片化，停在 IDLE 只会让后续每次点击都撞同一道门槛。
      // 安排 2 秒后优雅重启自愈（等价于用户手动重启，但自动完成）。
      statusShow(label, "内存不足，正在重启整理…", 5000);
      sysLog("net", "IDLE门槛拒绝 堆碎片 安排2秒后重启自愈");
      netRadioRequestReboot(2000);
      return;
    }
    if(remeasured)
      sysLog("net", "R236 清旧集后堆恢复 %u→%uKB 继续缓存下一集 %s",
             (unsigned)(maxAllocFirst / 1024), (unsigned)(maxAlloc / 1024),
             label ? label : "");
  }
  strlcpy(playUrl, url, sizeof(playUrl));
  strlcpy(playUser, user ? user : "", sizeof(playUser));
  strlcpy(playPwd, pwd ? pwd : "", sizeof(playPwd));
  strlcpy(fileLabel, label, sizeof(fileLabel));
  playFs = nullptr;
  reqSizeHint = size;
  reqReportFail = reportFail;
  reqOwner = owner;
  // A Samba/WebDAV file replaces any Subsonic track / podcast; Subsonic and
  // 播客 select their item again right after this call, so the reset is safe.
  subsonicResetPlaying();
  podcastResetPlaying();
  resumeSeek = resumeLookup(resumeHash(url));
  statusShow(label, "连接中...", 3000);
  fileReqAt = millis();
  fileRequest = 2;
}

const char *netRadioFileLabel()
{
  return(playerState == NETRADIO_IDLE ? "" : fileLabel);
}

// 快进快退: only a playing file has a position to seek to; stations are live
// streams (the popup already explains that they are not supported).
void netRadioSeekTo(uint32_t sec)
{
  if(!fileActive || playerState != NETRADIO_PLAYING) return;
  seekRequest = (int32_t)sec;
}

void netRadioRequestReload()
{
  reloadRequest = true;
}

uint32_t netRadioStateSerial()
{
  return(stateSerial);
}

int netRadioLastError()
{
  return(lastError);
}

const char *netRadioLastFailName()
{
  return(lastFailName);
}

//
// 播放失败 detail: polled by the desktop, which opens its sheet once per new
// serial. The values belong to the last failed request, not to the one playing.
//
uint32_t netRadioFailSerial()
{
  return(failSerial.load());
}

const char *netRadioFailName()   { return(failName); }
const char *netRadioFailSource() { return(failSource); }
const char *netRadioFailPath()   { return(failPath); }
uint32_t netRadioFailSize()      { return(failBytes); }
const char *netRadioFailReason() { return(failReason); }

void netRadioFailFile(const char *name, const char *source, const char *path,
                      uint32_t size, const char *reason)
{
  recordFail(name, source, path, size, reason);
}

//
// Metadata for the MP3-player style now-playing screen. The audio object is
// owned by the player task, but these are plain reads of 32-bit counters and
// pointers to static strings, safe from the UI task.
//
uint32_t netRadioElapsed()
{
  return(playerState == NETRADIO_PLAYING ? audio.getAudioCurrentTime() : 0);
}

uint32_t netRadioDuration()
{
  return(fileActive ? audio.getAudioFileDuration() : 0);
}

uint32_t netRadioBitRate()
{
  return(playerState == NETRADIO_PLAYING ? audio.getBitRate() : 0);
}

// Size of the current file (Content-Length for WebDAV/Subsonic, the share's
// file size for Samba). 0 when the source does not report one.
uint32_t netRadioFileSize()
{
  return(playerState == NETRADIO_PLAYING ? audio.getFileSize() : 0);
}

// Path / URL of the file being played (query string already stripped).
const char *netRadioFilePath()
{
  return(playerState == NETRADIO_IDLE ? "" : curPath);
}

// 完整 URL（含查询串），收藏 Subsonic / 播客 / WebDAV 时要原样保存。
const char *netRadioFileUrl()
{
  return(playerState == NETRADIO_IDLE ? "" : curUrl);
}

uint8_t netRadioBitsPerSample()
{
  return(playerState == NETRADIO_PLAYING ? audio.getBitsPerSample() : 0);
}

// HE-AAC (SBR/PS): the container plays but the decoder leaves the time at 0:00.
bool netRadioHeAac()
{
  return(playerState == NETRADIO_PLAYING ? audio.isM4AHeAac() : false);
}

const char *netRadioCodecName()
{
  return(playerState == NETRADIO_PLAYING ? audio.getCodecname() : "");
}

uint32_t netRadioErrorCount()
{
  return(decodeFailCount);
}

uint32_t netRadioTaskStack()
{
  return(audio.getStackHighWaterMark());
}

uint32_t netRadioSampleRate()
{
  return(playerState == NETRADIO_PLAYING ? audio.getSampleRate() : 0);
}

uint8_t netRadioChannels()
{
  return(playerState == NETRADIO_PLAYING ? audio.getChannels() : 0);
}

const char *netRadioStreamTitle()
{
  return(playerState == NETRADIO_PLAYING ? icyTitle : "");
}

int netRadioRetryLeft()
{
  return(retryLeft.load());
}

bool netRadioFailed()
{
  return(lastError != 0 && playerState == NETRADIO_IDLE &&
         lastFailStation.load() >= 0);
}

const char *netRadioFailedName()
{
  return(lastFailName);
}

// R240：播客切集「准备中」状态读写。
bool netRadioNextPreparing() { return(nextPrepStage.load() != 0); }
int  netRadioNextPrepareStage() { return(nextPrepStage.load()); }
int  netRadioNextPrepareItem() { return(nextPrepItem.load()); }
void netRadioNextPrepareBegin(int screenItem)
{
  nextPrepItem.store(screenItem);
  nextPrepAt = millis();
  nextPrepStage.store(1);
  sysLog("pod", "准备下一集 屏幕第%d集 起10s窗口", screenItem + 1);
}
void netRadioNextPrepareEnd()
{
  nextPrepStage.store(0);
  nextPrepItem.store(-1);
}

bool netRadioTakeTrackEndedFor(int owner)
{
  // Only the queue that owned the finished file may consume the notice, so a
  // share EOF can never make the Subsonic playlist advance (or vice versa).
  if(trackEndOwner.load() != owner) return(false);
  trackEndOwner = NETRADIO_OWNER_NONE;
  return(trackEnded.exchange(false));
}

bool netRadioTrackEndFailed()
{
  return(trackEndFail.load());
}

bool netRadioTrackEndQuick()
{
  return(trackEndQuick.load());
}

int netRadioFileOwner()
{
  return(curOwner);
}
