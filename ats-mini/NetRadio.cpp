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
#include "NetDirect.h"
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
#include "HeapTrace.h"
#include "PsramBudget.h"
#include <esp_attr.h>     // R640: RTC_NOINIT_ATTR 临时锁频（掉电丢失）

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
// R359: 开机默认启动模式, 0 = 收音机（出厂默认，保持旧行为）, 1 = 网络播放。
// 存在 /netradio.cfg 的 "boot,n" 行，也随配置文件导出为 netradio.boot，
// 这样每次刷机后导入配置文件即可全自动进入网络播放。
static uint8_t cfgDefaultBoot = 0;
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
// R657: CPU 变频配置——mode + 4 个自定义阈值，持久化到 /netradio.cfg "cpuck" 行。
//   mode 0=内部设定(默认阈值) 1=自定义(用下面 4 阈值) 80/160/240=锁定该档
//   默认阈值 R715(2026-12-16 阿龙指定): 80档>40升 / 160档<30降、>70升 / 240档<50降。
//   只对网络播放生效，收音机态固定 80 MHz。
#define CPU_TH_DEFAULT_80UP  40
#define CPU_TH_DEFAULT_160DN 30
// R713(2026-12-16): 80→70、70→45，消除「160 档恒定 77% 够不到 80 门槛钉死
// 160，240 档折算约 51% 又被 <70 拉回」的死区/横跳。b700 实测日志:
//   变频诊断 want=160 cur=160 pct=77/66（瞬时多在 77~80，平滑 41~72），
//   160→240 判据是「瞬时>th160Up 且 3s 窗口攒满 7 拍」，80 门槛永远攒不满；
//   同样负载换 240MHz 约 51%(77%×160/240)，原 240 档 <70 平滑必降回 160，
//   会 160↔240 反复横跳。改 70/45 后：160 档 77% 稳升 240，240 档 51%
//   稳住不降，仅真轻负载(<45% 平滑，如暂停/空闲)才降 160 省电。
// R715(2026-12-16 18:02 阿龙): 只把 240 档降档 45→50，其余三个(40/30/70)
//   保持 R713 现值，即阿龙指定「80 高于 40 升 / 160 低于 30 降、高于 70 升 /
//   240 低于 50 降」。注意 240 档平滑实测 36~58，门槛抬到 50 后低于门槛的拍数
//   变多，配合 15s/8 次与升频后 30s 不降频的守卫，可能比 45 更易降回 160；
//   拍数/窗口/冷却/滞回逻辑一概不动，自定义阈值 cfgCpuT* 与 PageDebug 5~95 不动。
#define CPU_TH_DEFAULT_160UP 70
#define CPU_TH_DEFAULT_240DN 50
#define CPU_TH_MIN 5
#define CPU_TH_MAX 95
static uint8_t cfgCpuMode   = 0;
static uint8_t cfgCpuT80Up  = CPU_TH_DEFAULT_80UP;
static uint8_t cfgCpuT160Dn = CPU_TH_DEFAULT_160DN;
static uint8_t cfgCpuT160Up = CPU_TH_DEFAULT_160UP;
static uint8_t cfgCpuT240Dn = CPU_TH_DEFAULT_240DN;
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
    // R359: 开机默认启动 0=收音机 1=网络播放；缺行/旧配置默认 0，不回归。
    else if(sscanf(line.c_str(), "boot,%d", &v) == 1 && v >= 0 && v <= 1)
      cfgDefaultBoot = (uint8_t)v;
    // 板型切换（R124 恢复）: 接收机长按设置和网页里的「音频输出」都写这一行。
    else if(sscanf(line.c_str(), "board,%d", &v) == 1 &&
            v >= 0 && v < NETRADIO_BOARD_COUNT)
      cfgBoard = (uint8_t)v;
    // R657: CPU 变频配置行 "cpuck,<mode>,<t80up>,<t160dn>,<t160up>,<t240dn>"。
    // 缺行/越界一律保持默认，不让坏配置把变频判据带沟里。
    else if(line.startsWith("cpuck,"))
    {
      int m=-1, a=-1, b=-1, c=-1, d=-1;
      if(sscanf(line.c_str(), "cpuck,%d,%d,%d,%d,%d", &m,&a,&b,&c,&d) == 5 &&
         (m==0 || m==1 || m==80 || m==160 || m==240) &&
         a>=CPU_TH_MIN && a<=CPU_TH_MAX && b>=CPU_TH_MIN && b<=CPU_TH_MAX &&
         c>=CPU_TH_MIN && c<=CPU_TH_MAX && d>=CPU_TH_MIN && d<=CPU_TH_MAX)
      {
        cfgCpuMode=(uint8_t)m; cfgCpuT80Up=(uint8_t)a; cfgCpuT160Dn=(uint8_t)b;
        cfgCpuT160Up=(uint8_t)c; cfgCpuT240Dn=(uint8_t)d;
      }
    }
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
  f.printf("boot,%d\n", (int)cfgDefaultBoot);   // R359
  f.printf("board,%d\n", (int)cfgBoard);
  // R657: CPU 变频配置随配置文件一起落盘/导出。
  f.printf("cpuck,%d,%d,%d,%d,%d\n", (int)cfgCpuMode, (int)cfgCpuT80Up,
           (int)cfgCpuT160Dn, (int)cfgCpuT160Up, (int)cfgCpuT240Dn);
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

// R359 开机默认启动: 0 = 收音机, 1 = 网络播放。点选后立即写盘：这里直接
// saveNetConfig() 而不用 requestNetConfigSave() 的 5 s 防抖，因为用户从菜单
// 点选后马上会看到提示，配置必须当场落盘（刷机/断电不会丢）。
int netDefaultBoot()
{
  return((int)cfgDefaultBoot);
}

bool netRadioSetDefaultBoot(int mode)
{
  if(mode < 0 || mode > 1) return(false);
  if(cfgDefaultBoot == (uint8_t)mode) return(true);  // 没变化，不写 Flash
  cfgDefaultBoot = (uint8_t)mode;
  return(saveNetConfig());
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

// Group index, built once after loading the playlist. With up to 6000 stations
// the old "scan the whole list for every lookup" would crawl during redraws.
struct NetGroup
{
  char name[NETRADIO_GROUP_LEN];
  int  count;
  int  start;
};
static NetGroup netGroups[NETRADIO_MAX_GROUPS];
static int netGroupCount = 0;
// 6000 台的两张索引表要是放内部 SRAM 要占 24 kB，正好把音频库的缓冲余量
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
// R491: 切集清堆窗口标志。R240 原意是「跳下一个之前多空一些时间清理上一集、
// 准备下一集」；旧实现只等 3 秒且把状态置 IDLE，后台计数探测正好趁这段时间
// 反复抓 RSS，把刚回收的堆又吃光。置位期间 netRadioPlayPending() 返回 true，
// 探测任务/读循环一律让路。60 秒上限防止下一集一直起不来时探测被永久饿死。
static std::atomic<bool> g_nextEpisodePreparing{false};
static uint32_t g_nextPrepareAt = 0;
// R495: 下一集「堆够了就重试」的计数/节流，提升为文件级以便
// netRadioNextPrepareBegin() 在每次切集时清零。
static uint32_t nextRetryAt = 0;
static int nextRetryCnt = 0;
static std::atomic<int> retryLeft{0};        // retries still to come (UI hint)
static std::atomic<int> lastFailStation{-1}; // station index of the last error
// R148/R150：所有网络播放（电台/网盘/播客/推流）统一最多重试 5 次，
// 间隔逐次拉长；整条重试链最多 5 分钟，时间一到就按失败处理。
#define NETRADIO_RETRY_MAX 5                 // R336: 3→5 次重连
#define NETRADIO_STATION_TRIES (NETRADIO_RETRY_MAX + 1)  // 首连 + 5 次重连
#define NETRADIO_RETRY_WINDOW_MS 300000u     // R336: 90s→300s 总预算
static uint32_t netRadioRetryDelayMs(int attempt)
{
  // R337: 1/2/3/5/5 秒，整条链 16 秒；300 秒总窗口仍兜底。
  static const uint8_t sec[NETRADIO_RETRY_MAX] = {1, 2, 3, 5, 5};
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
// R575：24 → 512。R574 已在编译级关掉 SBR/PS，HE-AAC 按 LC 核心解码，
// 起播瞬间会集中吐几十~上百条无害的 "Bitstream/Invalid channels" 诊断错误
// （12-12 实测某条播客起播 2 秒 201 条），旧阈值 24 会在出声前误判坏流停播。
// 出声后 aacBadRun 照常清零；真坏流（持续无输出）仍会在 512 条停播，不埋雷。
#define AAC_BAD_LIMIT 512  // 连续 512 条解码错误判定为坏流（R575 起播抗误判）

// R191j：电视外部音频标志。owner=0 电台也用，无法区分，故用显式标志；
// NetTV 进入置位/退出清除。R499 起「播放失败/断流就重启 Wi-Fi」的重连链
// 已整体删除，本标志不再参与重连判断，仅保留给电视音量实时下发等用途。
static std::atomic<bool> tvAudioActive{false};
void netRadioSetTvActive(bool on) { tvAudioActive.store(on); }

// R683: 只有主任务（界面/loopTask）可以真正释放可重建 PSRAM 缓存；Web/后台
// 探测/取歌单线程里调用只登记"待回收"，由主任务下一拍 netRadioTick() 执行，
// 避免与界面重绘并发读写 PSRAM 表（见 netPsramReclaim）。
static TaskHandle_t s_psramMainTask = nullptr;
static std::atomic<bool> s_psramReclaimPending{false};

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
// R512（代码审查 H1）：freq 是 netRadioTask 每轮 for 迭代的局部变量，起播块
// （fileRequest.exchange(0)）之后就被 exchange 成 0；而断流看护/播客冷却重连/
// HE-AAC 重连/noAudio 重连都在后续迭代执行，此前读 freq==1/2 永远为假，导致
// 文件（WebDAV/Samba/播客）重连分支全部失效、卡在 CONNECTING 静音。这里持久化
// 当前文件类型，随 curOwner 一起维护：起播时记录、停播/切台时清零。仅在
// netRadioTask 单任务内读写，无需 atomic。
static int curFreq = 0;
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
static uint32_t playWatchFilePos = 0;   // R354: 已消费文件字节数，慢源断流判活用
static uint32_t playWatchAt = 0;
static uint32_t playWatchFill = 0;       // R745: 电台 InBuff 水位采样，缓冲活性豁免用
// R748: 断流续播门槛窗口。电台断流重连后起播门槛临时降到 64KB（续播模式），
// 出声后 20s 窗口到期恢复 320KB——等效「断流保留缓存」： refill 从 ~10s
// 缩到 ~2s，静音缺口 15s→5s。窗口保证切台/新起播不受低门槛影响。
static uint32_t r748ResumeUntil = 0;
static int8_t   playReconLeft = NETRADIO_RETRY_MAX;
// R482: 断流看护额度耗尽后的「新一轮」冷却。原逻辑 playReconLeft 减到 0 后
// `playReconLeft > 0` 门槛永远不满足，看护永久哑火 → 状态卡在 PLAYING/br=0
// （UI 显示「连接中」且永远没声音）。现在额度耗尽时满额重启一轮，带 15s 冷却
// 防止每拍刷屏；网络恢复即成功，不会无限快速重连。
static uint32_t reconRoundAt = 0;
#define R482_RECON_COOLDOWN_MS 15000UL
// R457: 播客断流重连次数用尽后不落 IDLE（用户要求"不要停止播放、不要显示未在播放"），
// 改为进入下一轮有限重试。轮次仅用于日志/冷却递增，播客不设硬上限（网络恢复即成功），
// 每轮仍走 NETRADIO_RETRY_MAX 次 + 逐次 1/2/3/5/5s 退避，不会每拍刷屏。
static uint8_t  podReconRound = 0;
static uint32_t podReconNextAt = 0;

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
// R527（代码审查 M2）：本标志由 netRadioTask 写、netRadioHadAudio() 供 UI 任务
// 跨核读，普通 bool 属数据竞争。改 atomic（其余 playerState/playerStation/
// fileActive 早已是 atomic，curOwner/lastError 无跨任务 getter 故不动）。
static std::atomic<bool> fileHadAudio{false};
// R438: 库内 connecttohost() 开头 setDefaults() 会清 m_avr_file_duration /
// m_audioCurrentTime / m_audioFilePosition（Audio.cpp:267,279）。读头超时
// 恰好走这条路，R437 若直接读库值会拿到全 0，midDur>0 判据失效又误切集。
// 出声后每拍把时长/进度/字节位置缓存到 NetRadio 层，库清零时用缓存兜底；
// 同时缓存进度能区分「真播完」(cached cur 接近 dur) 与「中途失败」(差得远)。
static uint32_t midFailDurCache = 0;
static uint32_t midFailCurCache = 0;
static uint32_t midFailPosCache = 0;
// R487: 库内 Range 续播（src=2）后，Audio 库的播放时钟 m_samples_since_start
// 在 setDefaults 时清零、而 applyResumeAfterHeader 在 M4A 首声前拿不到
// m_total_samples_in_file（=0），基准被算成 0 → 时钟从 2 秒重新数，
// 显示归零且 HE-AAC 结尾规避 cur+3>=dur 永远够不着（cur=181 vs dur=2474）
// → 播到文件尾卡死不切下一集。这里在续播成功那一刻用「续播字节/总字节×总时长」
// 换算出真实已播秒数作为时钟偏移，netRadioElapsed() 与结尾规避都加上它，
// 显示从 2290 秒接续、末尾能正常触发切集。新歌起播/切集/结尾清零，不污染别的场景。
static uint32_t resumeTimeOffset = 0;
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
    // R647 审查修复（L3）：CMD_NETTV 无赋值点，死比较删除；电视播放时
    // currentCmd 就是 CMD_NETPLAY，回网播界面行为不变。
    rebootToNetplay = (currentCmd == CMD_NETPLAY);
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
// R505（2026-12-09 18:40 阿龙「把起播设置为 6KB」）原为 6KB 预判门槛；
// R717（2026-12-17 阿龙要求）改回 10KB：普通点播/电台/文件、播客切下一集、换台
// 均按 10KB 预判。TLS 16KB 记录缓冲在 PSRAM，门槛只是「放进库里试一次」的预判值，
// 真不够库自己报错走既有失败路径，不会静默/崩溃。
static const uint32_t NET_PLAY_MIN_HEAP = 10U * 1024U;
// R504 原为播客切集 9KB 专窗；R505 起与 NET_PLAY_MIN_HEAP 同值，R717 同为 10KB。
// 保留常量只为保留「下一集准备窗口」这条分支语义，以后要单独收紧只改这里。
static const uint32_t NET_NEXT_MIN_HEAP = 10U * 1024U;

//
// 记忆播放 ("resume"): the byte position of the current file (播客 episode,
// Samba / WebDAV track, Subsonic track) is remembered per item, so reopening
// the same item continues where it stopped — also after a power cycle. The
// audio task only publishes the live position; the main task owns the table
// and writes "/resume.cfg" at most once a minute (at once when paused/stopped).
// R450: 只覆盖「点播的文件」——网盘两协议(Samba/WebDAV)、播客/推流 URL、
// Subsonic。网络收音机/网络电视/蜻蜓FM 都是直播，没有续播概念，一律不记。
#define RESUME_PATH       "/resume.cfg"
#define RESUME_MAX_ITEMS  24
#define RESUME_SAVE_MS    60000UL
// R450: 下次打开从断点前 10 秒续播（用户口径：5~10 秒都行，取 10 秒留缓冲）。
// 当前档位播放不足 10 秒就直接从头开始，不写记忆条目。
#define RESUME_REWIND_SEC 10UL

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

// R450: 记忆播放只覆盖「点播的文件」：播客、网盘两协议(Samba/WebDAV)、Subsonic。
// 网络收音机/网络电视(owner=NONE)与蜻蜓FM(QTMFM)都是直播，没有续播概念：
// 既不读断点也不写 resume.cfg，避免直播被记成某个字节位置、下次点开乱跳。
static bool resumeOwnerEligible(int owner)
{
  return(owner == NETRADIO_OWNER_PODCAST ||
         owner == NETRADIO_OWNER_SHARE   ||
         owner == NETRADIO_OWNER_SUBSONIC);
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
  // R450: 记忆播放回退 10 秒存入（原 30 秒改小，用户口径 5~10 秒都行）。
  // 按已播秒数 cur 判断：不足 10 秒直接从头播，不写条目；超过则回退 10 秒
  // 对应的字节数（播完判定仍按原始 cur/pos，不受影响）。
  // R456: 回退字节改用「平均码率 pos/cur」而非 getBitRate() 瞬时码率——VBR
  // 播客瞬时码率忽高忽低，用它会多退或少退十几秒；平均码率反映真实进度。
  // 平均算不出（pos/cur 为 0）时回退 getBitRate() 瞬时码率兜底；码率全未知
  // 时存原位置仍可续播。newInBuffStart 会把越过音频起点的位置 clamp 到
  // m_audioDataStart，安全。
  uint32_t savePos = pos;
  if(cur <= RESUME_REWIND_SEC) savePos = 0;   // 低于提前量：从头播
  else
  {
    // pos 是绝对文件字节位置（可能含 ID3 头），cur 是已解码秒数；pos/cur 在
    // 头部固定开销之外近似平均字节/秒，对 VBR 比瞬时 getBitRate() 稳。
    uint32_t avgBytesPerSec = pos / cur;
    if(!avgBytesPerSec)
    {
      const uint32_t bitrate = audio.getBitRate();
      if(bitrate > 0) avgBytesPerSec = bitrate / 8u;
    }
    if(avgBytesPerSec)
    {
      const uint32_t backBytes = avgBytesPerSec * RESUME_REWIND_SEC;
      savePos = (pos > backBytes) ? (pos - backBytes) : 0;
    }
  }
  resumePubHash.store(resumeCurHash);
  resumePubPos.store(savePos);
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
  htFree(stations);
  stations = nullptr;
  htFree(stationGroup);
  stationGroup = nullptr;
  htFree(groupItems);
  groupItems = nullptr;
  stationCount = 0;
  netGroupCount = 0;
}

// Build the group index in file order. Stations beyond the 20-group / 300-per-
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
  stationGroup = (int16_t *)htMalloc(HT_STATION_TABLE, bytes * sizeof(int16_t),
                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  groupItems = (uint16_t *)htMalloc(HT_STATION_TABLE, bytes * sizeof(uint16_t),
                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if(!stationGroup || !groupItems)
  {
    htFree(stationGroup);
    stationGroup = nullptr;
    htFree(groupItems);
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
  // many entries. Reserving the whole 6000-entry ceiling (~2.8 MB of PSRAM) for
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
    stations = (NetStation *)htMalloc(HT_STATION_TABLE, (size_t)want * sizeof(NetStation),
                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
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

// R432：律动条跟随音量。音频任务在 onAudioInfo(evt_vu) 里只写一个原子量
// （左右声道 bars 电平的较大值 0~255），UI 任务读它映射到 V 形点亮半径。
// 不跨任务动 audio 对象，零锁零阻塞。
static std::atomic<uint8_t> netVuLevel{0};

static void onAudioInfo(Audio::msg_t m)
{
  if(!m.msg) return;
  if(m.e == Audio::evt_vu)
  {
    // evt_vu 的左右声道 bars 电平在 vec1[0]/vec1[1]（0~255）。取较大值作
    // 响度，供 UI 律动条从中间往外扩。只写原子量，不碰 audio 对象。
    uint32_t l = m.vec1.size() > 0 ? m.vec1[0] : 0;
    uint32_t r = m.vec1.size() > 1 ? m.vec1[1] : 0;
    netVuLevel.store((uint8_t)(l > r ? l : r));
    return;
  }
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
    // R750：原 for+p++ 写法在未闭合 ESC[（或单独的 ESC）时，内层 while 把
    // p 推到 NUL 后 continue 的 p++ 会越过字符串结尾继续扫堆内存（越界读）。
    // 改索引循环：边界由循环条件统一管住，各分支自行推进 i，不再有越界步进。
    size_t i = 0;
    while(m.msg[i] && out < sizeof(clean) - 1)
    {
      if(m.msg[i] == '\033')
      {
        i++;
        if(m.msg[i] == '[')
          while(m.msg[i] && m.msg[i] != 'm') i++;
        continue;
      }
      clean[out++] = m.msg[i];
      i++;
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

// R394: 音频流（播客/电台/网盘）统一走国内直连聚合流（LaneStream 单连接透传）。
// Audio 拿到的即标准 NetworkClient；失败返回 nullptr，由 Audio 按原生直连兜底。
static NetworkClient *audioStreamOpen(const char *host, uint16_t port, bool ssl)
{
  if(!host || !*host) return nullptr;
  NetworkClient *s = NetDirect::openAudioStream(host, port, ssl,
                                                netRadioBitRate, netRadioFillPct);
  if(s) sysLog("lane", "audio direct stream %s:%u", host, port);
  else  sysLog("lane", "audio direct stream failed %s:%u (native fallback)", host, port);
  return s;
}

static void audioStreamClose(NetworkClient *stream)
{
  // 聚合流有独立的释放路径（关闭连接 + 释放 PSRAM 重组缓冲）
  NetDirect::closeAudioStream(stream);
}

static bool ensureI2S(const char *label)
{
  // R647 审查修复（L12）：原 `if(i2sReady) return;` 无原子保护——netRadioTask
  // 与 loopTask（电视音频经 netRadioBeginExternalMP3）在首播竞争窗口可双双
  // 通过检查，双初始化 I2S（两次 setPinout/i2s_new_channel，DMA 句柄泄漏）。
  // portMUX 原子 test-and-set 占位：后来者本轮直接失败返回，调用方稍后重试
  // （i2sReady 置位后即走快速路径）。竞争窗口只存在于「尚未初始化」的一次
  // 性首播，正常路径仅多一对进出临界区的纳秒级开销。
  static bool i2sBusy = false;
  static portMUX_TYPE i2sInitMux = portMUX_INITIALIZER_UNLOCKED;
  bool first = false;
  portENTER_CRITICAL(&i2sInitMux);
  if(i2sReady) { portEXIT_CRITICAL(&i2sInitMux); return(true); }
  if(!i2sBusy) { i2sBusy = true; first = true; }
  portEXIT_CRITICAL(&i2sInitMux);
  if(!first)
  {
    sysLog("aud", "R647 I2S 初始化竞争，本轮放弃稍后重试：%s", label);
    return(false);
  }

  // The DMA ring is internal RAM: 16 buffers x 256 frames x 8 bytes needs one
  // contiguous 32 kB block. With a fragmented heap (web page / TLS sessions)
  // that allocation failed and every stream then reported "缺少 PSRAM" even
  // though PSRAM had megabytes free.
  // R141：HE-AAC（M4A）解码比 MP3 重，8 个描述符只有约 46 ms，解码稍慢就
  // 直接断音。改用 12 个（约 69 ms），但需要 24 kB 连续内部内存，最大连续块
  // 不够时仍退回 8 个，避免又把"缺 PSRAM"的老问题带回来。
  audio.settings.DMA_DESC_NUM = (ESP.getMaxAllocHeap() >= 24000) ? 12 : 8;

  const bool ok = audio.setPinout(cfgBCLK, cfgLRC, cfgDOUT);

  // 就绪标志与占位一起在临界区内原子发布，消除跨核可见性窗口。
  portENTER_CRITICAL(&i2sInitMux);
  i2sReady = ok;
  i2sBusy = false;
  portEXIT_CRITICAL(&i2sInitMux);

  if(i2sReady)
  {
    // Keep the audio task on its default core 0 (the library's own
    // recommendation: the Arduino loop runs on core 1, so the decoder must not
    // share that core). Pinning it to core 1 made the audio task -- which does
    // blocking network reads -- preempt the UI loop and could take the unit
    // down with the task watchdog at the end of a stream.
    Audio::audio_info_callback = onAudioInfo;
    // R432：开 VU 表，音频任务每 ~46ms 发一次 evt_vu（左右声道电平），供 UI
    // 律动条跟随音量往外扩。库内 VU 硬件加速、带 attack/release 平滑，开销极小；
    // 只用事件里已有的电平值，不改库的解码/取流逻辑。
    audio.settings.VU_LEVEL = true;
    // R729(2026-12-17, 阿龙定): 起播「攒够 2 片才出声」+ 续拉缓存「约 1M」。
    // 实测中国之声单片≈252296B(246KB)、#EXTINF≈10s、192kbps≈24KB/s。
    //   起播门槛 BUFFER_TRESHOLD_HLS: 库默认 64KB → R729 定 500KB(2 片)。
    //     R747(2026-12-17, 阿龙定): 500KB→320KB(2 片 MP3 分片)。音悦台实测——
    //     MP3 分片 160KB、fill 爬 ~30KB/s，500KB 需 ~16s 不间断，但 hndt 源站
    //     每 10~15s 掐一次连接（b725 实测会话全死于 connection lost/timeout，
    //     R746 门控豁免已让 fill 持续爬升但永远差临门一脚）；320KB 只需 ~11s，
    //     源站给 11s 干净窗口即可出声，仍有 2 片预载防开头断供；起播后 R746 的
    //     384KB 续拉门控照常防分片边界露底。TS 台单片 253KB，320KB≈1.3 片，
    //     起播略快于原 500KB 方案，续拉水位不受影响。
    //   续拉水位 HLS_TS_RELOAD_LEVEL: R713 的 1536KB(1.5M) → 1024KB(1M)。
    //     低于 1M 就回 AUDIO_PLAYLISTDATA 拉下一片；库内 hlsTsReloadLevel() 按
    //     InBuff 75%(2MB×0.75=1.5MB) 夹上限，1M<1.5M 不被夹、实际生效 1M。
    // InBuff 2MB 容量不动、零新增分配；阈值数字 40/30/70/50、变频判据、
    // M3U8 首片等待、限速/WiFi/解码器/界面一概不碰。
    // R749(2026-12-18, 阿龙定): 起播门槛 320KB → 16KB，点台即出声（约 0.5s）。
    // 低于 1 片分片，起播后靠 R746 豁免持续灌片、R711 续拉门控(384KB)填空窗。
    audio.settings.BUFFER_TRESHOLD_HLS = 16u * 1024u;    // R749: 16KB 即播
    audio.settings.HLS_TS_RELOAD_LEVEL = 1024u * 1024u;  // R729: 续拉缓存 1M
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
    Audio::setStreamHooks(audioStreamOpen, audioStreamClose); // R394: 取流钩子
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

// R537: HE-AAC 等待阶梯提升到文件作用域，供冷却重连成功后复位——否则重连
// 从头播时旧 fpos 游标大于新位置，数据流不再刷新，300s 判定会立刻再次触发。
static int heaacStep = -1;
static uint32_t heaacLastFpos = 0, heaacLastFill = 0, heaacDataAt = 0;

// R536（2026-12-10）：把 R457「播客断流/无声/中途失败后不落 IDLE、保持
// CONNECTING + 冷却轮次重试」的统一自愈机制扩展到**所有网络播放来源**——
// 网络收音机电台 / WebDAV / Samba / 播客 / Subsonic / 蜻蜓FM。断网后 WiFi
// 由 Network.cpp 自动重连，但重连回来没有任何回调通知本任务恢复播放；旧代码
// 只有播客在重连失败后保持预约，电台/网盘一律落 IDLE 停播，于是"断网后
// 不再继续播放"。所有播放中失败路径统一调用本函数预约下一轮，网恢复即自愈。
// 只做"静音 + 保持 CONNECTING + 排冷却预约"，真正连接由冷却驱动块按来源分派。
static void netScheduleCooldownRetry(const char *what)
{
  audio.setMute(true);
  if(audio.isRunning()) audio.stopSong();
  appliedVolume = -1;
  playerState = NETRADIO_CONNECTING;   // 不落 IDLE：UI 显示"缓冲中"，非"未在播放"
  g_autoReconnectByte = 0;            // 作废未消费的续播标记，避免下次误续播
  g_autoReconnectSrc  = 0;
  playReconLeft = NETRADIO_RETRY_MAX;  // 下一轮重新满额
  ++podReconRound;
  const uint32_t cool = 2000U * (podReconRound < 10 ? podReconRound : 10); // 2/4/.../20s
  podReconNextAt = millis() + cool;
  sysLog("net", "%s重连未成 第%u轮 冷却%us后继续(不停止/不切集)",
         what, (unsigned)podReconRound, (unsigned)(cool / 1000));
}

// R536: 冷却到点后按当前来源重新连接（电台 / Samba / URL 文件统一分派）。
// 只负责发起连接并返回 ok，成功后的状态复位由调用方做。
static bool netTryReconnectCurrent()
{
  // R647 审查修复（L13）：补齐起播门槛（R568 口径统一漏网——
  // netRadioPlay/netRadioPlayUrl/EOF 切集都有，唯独冷却重连漏了）。门槛值见 NET_PLAY_MIN_HEAP（R717 起 10KB）。
  // 与 netRadioPlay 同款先降并发释放连接堆再复量；仍不够则本轮放弃——
  // 冷却机制按既有节奏自动再试，堆恢复即续播。这里不安排重启自愈：
  // 冷却重连是后台自愈而非用户主动点播，重启会打断用户当前操作，
  // 与 netRadioPlay（主动点播）的自愈口径有意区分。
  if(ESP.getMaxAllocHeap() < NET_PLAY_MIN_HEAP)
  {
    int freed = NetDirect::trimAudioLanesForMemory();
    if(freed) sysLog("net", "R647 冷却重连门槛 已降并发释放%d条连接", freed);
    if(freed) vTaskDelay(2);   // 让 Idle 回收被删连接的 TCB/栈
    if(ESP.getMaxAllocHeap() < NET_PLAY_MIN_HEAP)
    {
      sysLog("net", "R647 冷却重连门槛拒绝 最大连续块%uKB 本轮跳过",
             (unsigned)(ESP.getMaxAllocHeap() / 1024));
      return(false);
    }
  }

  bool ok = false;
  if(playerStation >= 0 && playerStation < stationCount)   // 网络收音机电台
  {
    audio.setHttpUserAgent(nullptr);   // R152: 电台走默认 UA
    ok = audio.connecttohost(stations[playerStation].url);
  }
  else if(curFreq == 1 && playFs)                          // Samba 文件
    ok = audio.connecttoFS(*playFs, playFsPath);
  else                                                     // URL: WebDAV/播客/Subsonic/蜻蜓
  {
    audio.setHttpUserAgent((curFreq == 2 && curOwner == NETRADIO_OWNER_SHARE)
                           ? netShareDavActiveUa() : nullptr);
    ok = audio.connecttohost(playUrl,
                             playUser[0] ? playUser : nullptr,
                             playPwd[0] ? playPwd : nullptr);
  }
  return ok && audio.isRunning();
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
    // R491: 下一集真正进入播放态，切集清堆窗口结束，恢复后台计数探测。
    // 只在 PLAYING 清——CONNECTING/IDLE 期间继续挡着，别让探测抢起播资源。
    if(playerState == NETRADIO_PLAYING && g_nextEpisodePreparing.load())
      g_nextEpisodePreparing.store(false);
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
      curFreq = 0;   // R512: 停播清零，避免下一条电台误读旧文件类型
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
      curFreq = 0;   // R512: 切到电台清零，避免文件重连分支误触发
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
          // R499: 不再重启 Wi-Fi（原 netRadioRestartLink 已删）；大幅退避后
          // 直接重试 connecttohost，WiFi 断连由 Network 的自动重连负责。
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
        playWatchFilePos = 0;
        playWatchAt = millis();
        playReconLeft = NETRADIO_RETRY_MAX;
        podReconRound = 0;         // R537: 首连成功归零，避免旧轮次残留
        podReconNextAt = 0;
        recentAdd(NETRADIO_OWNER_NONE, stations[play].name, stations[play].url);
        Serial.println("[netradio] playing");
      }
      else if(!stopRequest)
      {
        // R537: 网络播放层全部自愈——电台首连失败（含断网时点台/切台）
        // 不再落 IDLE 停播、不弹失败页。保持 CONNECTING + 冷却重试，
        // WiFi 恢复后由冷却驱动块按 stations[playerStation].url 自动重连。
        // playerStation 保留 play 供重连取 URL；不置 failReport（仍在重试，非终态）。
        Serial.printf("[netradio] connect FAILED after %d tries (ok=%d running=%d), cooldown retry\n",
                      NETRADIO_STATION_TRIES, ok, audio.isRunning());
        lastError = NETRADIO_ERR_CONNECT;
        lastFailStation = play;
        strlcpy(lastFailName, stations[play].name, sizeof(lastFailName));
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
        netScheduleCooldownRetry(stations[play].name);   // 保留 playerStation=play
      }
      else
      {
        // 用户主动停播：落 IDLE，不自愈
        lastError = 0;
        playerStation = -1;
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
      curFreq = freq;   // R512: 持久化文件类型，供后续迭代的断流/冷却重连读取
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
        // 起播门槛统一（点播/电台/文件/播客切下一集同一口径），值见 NET_*_MIN_HEAP（R717 起 10KB）。
        const uint32_t needFile = (curOwner == NETRADIO_OWNER_PODCAST && netRadioNextPreparing())
                                  ? NET_NEXT_MIN_HEAP : NET_PLAY_MIN_HEAP;
        const uint32_t maxAlloc = ESP.getMaxAllocHeap();
        if(maxAlloc < needFile)
        {
          // R460: 先把当前音频并发连接紧急降到 1 路，立刻归还 4 套 mbedTLS
          // 上下文（内部堆）——这是"点国内播放一下就崩溃"的治本：5 路并发把
          // 最大连续块吃空，降档后通常就有 20KB+ 可用，无需重启。
          int freed = NetDirect::trimAudioLanesForMemory();
          if(freed)
            sysLog("net", "R460 起播门槛堆不足 已降并发释放%d条连接", freed);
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
      // R438: 新文件起播清掉上一首的兜底缓存，防止旧时长/位置串到新集。
      midFailDurCache = 0;
      midFailCurCache = 0;
      midFailPosCache = 0;
      resumeTimeOffset = 0;   // R487: 新集清掉上一首的续播时钟偏移
      seekRequest = -1;
      // R-20261202：每首/每站重新起播，坏流计数从头算。
      aacBadRun.store(0);
      aacBadRequest.store(false);
      Serial.printf("[netradio] connecting file \"%s\"\n", label);

      // R152: WebDAV 取流同样要带 Zotero UA（数据胶囊一类服务端按客户端
      // 类型放行，默认浏览器 UA 会 403）；R690: 优先用连接内 UA（已探测），
      // 否则内置 UA。播客 / Subsonic / 推流保持默认。
      audio.setHttpUserAgent((freq == 2 && curOwner == NETRADIO_OWNER_SHARE)
                             ? netShareDavActiveUa() : nullptr);

      bool ok = false;
      // R499: 网盘/播客/推流重连不再重启 Wi-Fi（原 netRadioRestartLink 已删），
      // 按退避倒计时直接重试 connecttohost，界面提示「重连 N 次」。
      // 300 秒总窗口从「第一次连接失败」开始算，不含首连本身花的时间。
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
          // R499: 不再重启 Wi-Fi（原 netRadioRestartLink 已删）；大幅退避后
          // 直接重试 connecttohost，WiFi 断连由 Network 的自动重连负责。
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
        // R450: 记忆播放前置注入——Samba(freq==1, connecttoFS) 与 URL(freq==2,
        // connecttohost) 两条路径都在各自 setDefaults() 之后消费 g_memSeekPos
        // 到 m_resumeFilePos，走 newInBuffStart 可靠跳转，不依赖事后 seek 的
        // br=0 守卫。失败重试时库会消费掉标志，所以每次连接前都重装一次。
        // 非记忆播放 seekPos=0，不影响正常起播。
        if(seekPos)
        {
          // 用户主动点播的记忆播放：清掉可能残留的断流续播标志，保证两条
          // 注入路径不会在同一条连接里打架（记忆播放优先）。
          g_autoReconnectByte = 0;
          g_autoReconnectSrc  = 0;
          g_memSeekPos = seekPos;
        }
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
        playWatchFilePos = 0;
        playWatchAt = millis();
        playReconLeft = NETRADIO_RETRY_MAX;
        podReconRound = 0;           // R457: 新一轮播放，播客重连轮次归零
        podReconNextAt = 0;
        // Recent list: URL sources only (电台/播客/Subsonic/WebDAV/蜻蜓FM).
        // Samba files need the mounted SMB fs, so they are skipped here.
        if(freq == 2)
          recentAdd(curOwner, label, playUrl);
        // A local-protocol file with no decoded sample after 20 s is skipped
        // (see the loop below). Podcasts / stations are exempt: a slow HE-AAC
        // episode must never be cut by a timer.
        fileStartedAt = millis();
        // R450: 只给点播文件记位置：播客 / 网盘(Samba/WebDAV) / Subsonic。
        // 网络收音机、网络电视(owner=NONE)和蜻蜓FM(QTMFM)是直播，一律不写表。
        resumeCurHash = resumeOwnerEligible(owner) ? newHash : 0;
        // R450: Samba 和 URL 都已经前置注入 m_resumeFilePos，由 newInBuffStart
        // 跳转。这里不再事后 setAudioFilePosition：它会把已经跳过的位置再写
        // 一次 m_resumeFilePos，造成二次跳转；而且 R410 实测新流 br=0 时它
        // 直接返回 false，正是记忆播放以前一直失效的根因。
        // R216：播客/在线音源起播预缓冲——先攒够约 30 秒音频（64kbps≈240KB/s
        // 的消耗速度，取 192KB 折中）再出声；CDN 快时 1~2 秒就够，慢源 8 秒
        // 上限放行不干等。这样起播后缓冲里有一段跑道，短暂断流不再立刻卡声。
        // WebDAV（NETRADIO_OWNER_SHARE）不缓冲：小文件，等缓冲会吞开头几秒。
        if(freq == 2 && curOwner != NETRADIO_OWNER_SHARE && !stopRequest)
        {
          const size_t preNeed = 192U * 1024U;
          const uint32_t preDeadline = millis() + 20000;   // R334: 8s→20s，等 6 路爬坡完再出声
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
        // R581（2026-12-12）：网盘文件（Samba/WebDAV，OWNER_SHARE）动态预缓冲，
        // 修「第1首歌开头卡」。原逻辑连接成功即解除静音，缓冲还没攒够，解码器
        // 现解现填→开头一顿一顿（实测连接仅 24ms，首声却 4666ms）。
        // 动态判据(R583)：攒够「能播 5 秒」的音频字节数（真实码率÷8×5），码率高多攒、
        // 码率低少攒，攒够即出声、不够保持静音继续收——数据攒在 InBuff(2MB) 不丢，
        // 出声后从头播，不吞开头。注意是「攒够 5 秒音频量」不是「固定等 5 秒」：
        // 网络快很快攒够，网络慢就久一点，10 秒兜底防坏源永远卡「加载中」。
        // 三道防雷：① 头未解析(br=0)临时按 2000kbps 兜底，audio.loop() 解析出真实码率后
        // need 每轮重算自动纠正；② 小文件按 curSize 收敛不做无谓等待；③ 10 秒超时放行。
        // 上限 1.5MB 只防 InBuff(2MB) 溢出，正常码率(≤2400kbps)碰不到，不再像旧 192KB
        // 那样把高码率文件砍平。只作用 OWNER_SHARE，与 R216 播客缓冲互斥，电台/本地不受影响。
        if(playerState == NETRADIO_PLAYING &&
           curOwner == NETRADIO_OWNER_SHARE && !stopRequest)
        {
          // R584(2026-12-12) 替代 R583「攒 5 秒字节数」判据：高码率连续流
          // （1411kbps WAV）边下边解，InBuff 水位永远涨不到 5 秒量（实测 fill 只有
          // 2~3KB）→ R583 每次撞满 10 秒兜底，首声被人为拖慢。改判据为「库首帧
          // 解码就绪」：processWebFile 在头解析 + InBuff 超过 1 个 maxBlockSize 时
          // 置 m_f_stream=true（日志 `web stream ready`），此时出声有 Real 缓冲托底、
          // 不会破音；实测该信号在 181s 就置位，比等 861KB 快得多。10 秒兜底保留
          // 防坏源卡「加载中」。只动 OWNER_SHARE，电台/播客/本地不受影响。
          // R648（阿龙日志分析）：单流慢源（数据胶囊 206=0 WHOLE 单流）时首帧信号
          // 迟迟不就绪（头解析依赖连续供给），判据干等到撞 10 秒兜底——实测
          // fill 已 686KB 远超 1 个 maxBlock 仍 ready=0，首声 35 秒。补字节数兑底：
          // fill≥128KB（够首帧解码+2 秒余量）直接放行，不再等首帧信号。
          const uint32_t preDeadline = millis() + 10000;   // 10 秒兜底（防坏源）
          bool           streamReady = false;
          statusShow(fileLabel[0] ? fileLabel : "加载中", "缓冲中", 10000);
          while(audio.isRunning() && !stopRequest &&
                (int32_t)(preDeadline - millis()) > 0)
          {
            if(audio.isStreamReady() ||
               audio.inBufferFilled() >= 128U * 1024U) { streamReady = true; break; }
            audio.loop();
            vTaskDelay(5);
          }
          sysLog("dbg", "R584 网盘起播判据 ready=%d fill=%uKB br=%u %lums",
                 (int)streamReady, (unsigned)(audio.inBufferFilled() / 1024),
                 (unsigned)audio.getBitRate(),
                 (unsigned long)(millis() - fileReqAt));
        }
        audio.setMute(false);
        Serial.println("[netradio] playing file");
        // R146：真的开声了——之前那次「连接失败」已经不再成立，
        // 让界面把自动弹出的播放失败页收起来。
        failClearSerial++;
      }
      else if(!stopRequest)
      {
        // R537: 网络播放层全部自愈——文件首连失败（含断网起播）不再落 IDLE、
        // 不报连接失败、不静默切下一首。保持 CONNECTING + 冷却重试，网恢复
        // 即由冷却驱动块按当前来源(playUrl / playFsPath + curFreq)重连重试播放。
        Serial.printf("[netradio] file connect FAILED (ok=%d running=%d), cooldown retry\n",
                      ok, audio.isRunning());
        strlcpy(lastFailName, label, sizeof(lastFailName));
        netScheduleCooldownRetry(label);
      }
      else
      {
        // 用户主动停播：保留原报告/跳过逻辑
        Serial.printf("[netradio] file connect FAILED (ok=%d running=%d)\n",
                      ok, audio.isRunning());
        strlcpy(lastFailName, label, sizeof(lastFailName));
        if(curReportFail)
        {
          recordFileFail(ok ? "无法解码（格式不支持、采样率不支持或文件损坏）"
                            : "连接失败（地址、账号或服务器不可达）");
        }
        else if(ownerAutoSkips(curOwner))
        {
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
    // R680: pauseResume() 在 mutex_audioTask 0.3s 拿不到时会返回 false 且什么都不做
    // （卡顿时 audioTask 正持锁解码）。原来不看返回值、无条件 appliedPause=want，
    // 于是暂停请求被静默吞掉、永不重试——表现为"卡了点暂停没反应"。改为只有真正
    // 执行成功才记账；失败保持 appliedPause 不变，下一轮继续重试，直到生效。
    if(playerState == NETRADIO_PLAYING)
    {
      bool want = netPaused.load();
      if(want != appliedPause)
      {
        // 保存进度只在真正要暂停且本轮成功时做，避免重试期间重复写表。
        // pauseResume() 成功返回 true 表示 m_f_running 已翻转。
        if(audio.pauseResume())
        {
          if(want) resumePublish(true);   // save the position before pausing
          appliedPause = want;
        }
        // 失败：appliedPause 不变，下一轮重试（失败原因见 pauseResume 内的日志）。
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
      // R748: 续播门槛窗口到期恢复（R749 起门槛本身就是 16KB，这里同步为 16KB）。
      if(r748ResumeUntil && millis() >= r748ResumeUntil)
      {
        audio.settings.BUFFER_TRESHOLD_HLS = 16u * 1024u;
        r748ResumeUntil = 0;
        sysLog("net", "R748 续播门槛恢复16KB");
      }
      const bool station = (playerStation >= 0);
      // R354: 文件断流判据在「播放时钟」之外增加「已消费文件字节数」信号。
      // 慢源（320kbps 播客，实测 ~0.8KB/s）下音频时钟可能 25 s 只走
      // 几秒，但底层字节仍在缓慢推进——此时不该判流断。getAudioFilePosition()
      // = m_audioFilePosition - inBufferFilled()，字节增长就说明流还活着。
      const uint32_t fpos = station ? 0 : audio.getAudioFilePositionNonBlocking();
      const uint32_t cur = audio.getAudioCurrentTime();
      if(!station)
      {
        // R438: 只在库给出有效值时更新，库被 setDefaults 清零的 0 不覆盖缓存。
        const uint32_t dNow = audio.getAudioFileDuration();
        if(dNow > 0) midFailDurCache = dNow;
        if(cur > 0) midFailCurCache = cur;
        if(fpos > 0) midFailPosCache = fpos;
      }
      // R745: 电台缓冲活性豁免——水位还在动（数据在进/在消费）= 流活着，
      // 不判死。音悦台 MP3 HLS：R729 起播门槛 500KB、MP3 拉取 ~31KB/s，
      // 15s 只攒 374KB——解码被 guard 拦（时钟不动）但数据一直在进，旧判据
      // 15s 直接杀会话→断流重连死循环。fill 涨=还没攒够门槛，给它时间；
      // fill 停滞+时钟不动才真判死。电台水位每拍采样，有变化就刷新计时。
      if(station) {
        const uint32_t fillNow = audio.inBufferFilledNonBlocking();
        if(fillNow != playWatchFill) {
          playWatchFill = fillNow;
          playWatchAt = millis();
        }
      }
      if(cur != playWatchPos || fpos != playWatchFilePos)
      {
        playWatchPos = cur;
        playWatchFilePos = fpos;
        playWatchAt = millis();
      }
      // 文件（WebDAV/Samba/播客）在缓冲里还有数据时只是暂时卡顿，不算断流；
      // 只有缓冲空了、时钟和字节位置都停了才算流断。电台没有文件缓冲，按时钟即可。
      // R439: 库内重连（g_autoReconnectSrc!=0）自带 90s 窗口，在途时本看护
      // 不能抢连接——b434 实测两条路径并发，5 次重连一次都没建成功。
      // 让库先跑完：库成功会刷新 playWatchAt，这里自然不触发；库放弃后
      // 标志清零，看护再接管。超时放宽到 100s > 库的 90s 窗口。
      else if((uint32_t)(millis() - playWatchAt) >
                (station ? 15000u :
                 (g_autoReconnectSrc ? 100000u : 25000u)) &&
              (station || audio.inBufferFilledNonBlocking() == 0) &&
              (playReconLeft > 0 ||
               (uint32_t)(millis() - reconRoundAt) >= R482_RECON_COOLDOWN_MS))
      {
        // R482: 额度耗尽不是「不再重试」，而是满额开启新一轮（15s 冷却防刷屏）。
        // 这样即使之前多次断流把额度用光，本次卡在 PLAYING 也能被看护拉回来。
        if(playReconLeft <= 0)
        {
          playReconLeft = NETRADIO_RETRY_MAX;
          reconRoundAt = millis();
          sysLog("net", "断流看护额度耗尽 -> 新一轮（%s）",
                 station ? "电台" : (fileLabel[0] ? fileLabel : "文件"));
        }
        // R439: 库 setDefaults() 会把位置清零，直接用库值会从头播（回 000）。
        // 优先用库留下的续播字节，再用播放中缓存的最后有效位置兜底。
        const uint32_t pos = station ? 0
                             : (g_autoReconnectByte ? g_autoReconnectByte
                                : (midFailPosCache ? midFailPosCache
                                                   : audio.getAudioFilePosition()));
        audio.setMute(true);
        if(audio.isRunning()) audio.stopSong();
        appliedVolume = -1;
        playerState = NETRADIO_CONNECTING;
        // R748/R749: 电台断流续播——起播门槛 16KB（与默认一致，续播~0.5s 出声）；
        // 20s 窗口保留，到期恢复 16KB。
        if(station)
        {
          audio.settings.BUFFER_TRESHOLD_HLS = 16u * 1024u;
          r748ResumeUntil = millis() + 20000u;
          sysLog("net", "R748 断流续播: 门槛16KB(20s窗口)");
        }

        bool ok = false;
        int reconAttempt = 0;
        bool wifiWaitLogged = false;   // R538b: WiFi 未连等待日志防刷屏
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
          // R538b：WiFi 门控前移到计数/日志之前——断网时不计入重试、不刷
          // "断流重连 N/5"、不空转 connecttohost；每 2s 只复查一次，联网后
          // 自动继续下面的真实重连。依据 Arduino-ESP32 官方 WiFi API：
          // status()!=WL_CONNECTED 时无 STA 链路，此时任何 TCP/DNS 必失败。
          if(WiFi.status() != WL_CONNECTED)
          {
            if(!wifiWaitLogged)
            {
              sysLog("net", "断流重连：WiFi 未连，等待联网后重连(不空转)：%s", what);
              wifiWaitLogged = true;
            }
            vTaskDelay(2000);
            if(stopRequest) break;
            continue;
          }
          wifiWaitLogged = false;
          reconAttempt++;
          char hint[20];
          // R499: 断流重连不再重启 Wi-Fi（原 netRadioRestartLink 已删）；
          // 大幅退避后直接重试，WiFi 断连由 Network 的自动重连负责。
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
          // R538b：WiFi 门控已前移到循环顶部（计数/日志之前），走到这里说明
          // WiFi 已连、退避等待也完成，才做真实 connecttohost，不再空转。
          Serial.printf("[netradio] stream stalled, reconnect %d/%d\n",
                        reconAttempt, NETRADIO_RETRY_MAX);
          if(station)
          {
            audio.setHttpUserAgent(nullptr);   // R152: 电台用默认 UA
            ok = audio.connecttohost(stations[playerStation].url);
          }
          else if(curFreq == 1 && playFs)   // R512: 断流看护在后续迭代，freq 已清零
            ok = audio.connecttoFS(*playFs, playFsPath);
          else if(curFreq == 2)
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
            // R354: 记录续播成败。慢源重连时码率可能还没解析出来（br=0），
            // setAudioFilePosition 会因 getBitRate()==0 返回 false 而从头播，
            // 表现就是位置归零。打日志以便实测区分「真断流」与「误判+续播失败」。
            const bool resumed = audio.setAudioFilePosition(pos);
            sysLog("net", "断流续播 byte %lu %s",
                   (unsigned long)pos, resumed ? "OK" : "失败(码率未就绪,从头)");
            Serial.printf("[netradio] resume at byte %lu -> %s\n",
                          (unsigned long)pos, resumed ? "ok" : "failed");
          }
          audio.setMute(false);
          playerState = NETRADIO_PLAYING;
          playWatchPos = 0;
          playWatchFilePos = 0;
          playWatchAt = millis();
          // R482: 重连成功后必须恢复看护额度。原代码只在这里设回 PLAYING，
          // playReconLeft 却被上面的 playReconLeft-- 减到 0（第 5 次才连上时），
          // 之后断流看护的 `playReconLeft > 0` 门槛永远不满足 → 状态卡在
          // PLAYING/br=0，R401 显示「连接中」，用户看到一直连接中却没声音。
          playReconLeft = NETRADIO_RETRY_MAX;
        }
        else if(!stopRequest)
        {
          // R536: 原 R457 只对播客"断流重连未成"保持 CONNECTING + 冷却重试，
          // 电台/网盘/Subsonic/蜻蜓一律落 IDLE 停播——这正是"断网后不再继续
          // 播放"的根因。现在所有来源统一走同一套自愈：保持 CONNECTING、
          // 按轮次冷却后重连，网恢复即出声；只有用户主动停播(stopRequest)
          // 才落 IDLE（外层已排除）。电台的 playerStation 保留，供冷却
          // 驱动块取 stations[playerStation].url 重连。
          netScheduleCooldownRetry(
            station ? stations[playerStation].name
                    : (fileLabel[0] ? fileLabel : "文件"));
        }
      }
    }

    // R457→R536: 冷却重连驱动块。上面失败分支保持 CONNECTING（不落 IDLE），
    // 本块在冷却到点后按当前来源自动发起下一轮连接。R536 从"仅播客"扩展到
    // 所有网络播放来源：电台 / WebDAV / Samba / 播客 / Subsonic / 蜻蜓FM，
    // 由 netTryReconnectCurrent() 分派。只在 CONNECTING + 有冷却预约时动作；
    // 用户停播/切台会清预约，立即作废。
    if(!stopRequest && podReconNextAt &&
       (int32_t)(millis() - podReconNextAt) >= 0 &&
       playerState == NETRADIO_CONNECTING)
    {
      const char *what = (playerStation >= 0)
                         ? stations[playerStation].name
                         : (fileLabel[0] ? fileLabel : "文件");
      // R538（2026-12-10，依据 Arduino-ESP32 官方 WiFi API：status()!=
      // WL_CONNECTED 时 TCP/DNS 均不可用）：断网期间 connecttohost 注定失败。
      // 现场日志 74~151s 连续 7 轮空转、CPU 48%、反复 failed 后软件重启即此因。
      // WiFi 重连是 ESP-IDF 栈 + Network 层的职责，音频层只等待：保持 CONNECTING
      // 不落 IDLE、不切集、不空转，2s 复查一次；WiFi 一连回就走下面的真实重连
      // 恢复播放，从而"断网→WiFi 恢复→自动续播"闭环成立。
      static bool reconWaitLogged = false;
      if(WiFi.status() != WL_CONNECTED)
      {
        podReconNextAt = millis() + 2000;   // 短复查，不递增轮次、不做无效连接
        if(!reconWaitLogged)
        {
          sysLog("net", "冷却到期但 WiFi 未连，等待联网后自动续播：%s", what);
          reconWaitLogged = true;
        }
      }
      else
      {
        reconWaitLogged = false;
        podReconNextAt = 0;             // 一次性触发
        audio.setMute(true);
        if(audio.isRunning()) audio.stopSong();
        appliedVolume = -1;
        sysLog("net", "冷却结束 发起第%u轮重连：%s",
               (unsigned)(podReconRound + 1), what);
        bool ok = netTryReconnectCurrent();
        if(ok && !stopRequest)
        {
          // 与原 R457 播客冷却重连一致：这里从头播、不做事后 seek。
          // 预约时已清 g_autoReconnectByte，续播字节无从取得；断流内的
          // 即时重连（2140 附近）才用 midFailPosCache 做 Range 续播。
          g_autoReconnectByte = 0;
          g_autoReconnectSrc  = 0;
          audio.setMute(false);
          playerState = NETRADIO_PLAYING;
          const bool stationNow = (playerStation >= 0);
          fileActive = !stationNow;     // 电台无文件语义；文件恢复 true
          if(!stationNow) fileHadAudio = false;
          // R537: 复位 HE-AAC 等待阶梯 + 数据流游标，重连从头播后重新计时，
          // 避免旧 fpos 游标卡住导致刚恢复又被 300s 判死。
          heaacStep = -1; heaacLastFpos = 0; heaacLastFill = 0; heaacDataAt = 0;
          playWatchPos = 0;
          playWatchFilePos = 0;
          playWatchAt = millis();
          fileStartedAt = millis();
          playReconLeft = NETRADIO_RETRY_MAX;
          const unsigned doneRound = (unsigned)(podReconRound + 1);
          podReconRound = 0;
          failClearSerial++;
          sysLog("net", "第%u轮重连成功 恢复播放：%s", doneRound, what);
        }
        else
        {
          if(audio.isRunning()) audio.stopSong();
          // 本轮首连也失败：继续排下一轮冷却，保持 CONNECTING 不落 IDLE
          ++podReconRound;
          const uint32_t cool = 2000U * (podReconRound < 10 ? podReconRound : 10);
          podReconNextAt = millis() + cool;
          sysLog("net", "第%u轮首连未成 冷却%us后重试(不停止)：%s",
                 (unsigned)podReconRound, (unsigned)(cool / 1000), what);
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
    // R663（2026-12-14 21:37 阿龙先定「不要限速、速度不要改动」，21:39 追加
    // R664 恢复码率 2 倍限额；本条只管判死误判，速度由 R664 定）：b664 坚果云
    // 1411k WAV 已 142s 出首声，猛读一批后源站停供约 10s，缓冲抽干使库播放时钟
    // 归零；本看护按「20s 无 currentTime」误判为「从未出声」并在 163s 判死，
    // 抢在下面 25s 断流看护之前。加 !fileHadAudio 后，这条只看「连接后从未出过
    // 声」的文件；已出过声的文件若真断流，交给下方 playWatch 看护（缓冲空+
    // 时钟/字节冻结才断点续播），源站短暂停供恢复后也能自然续播。
    // 不改取流速度/cap/R642/连接/缓冲，零新增堆。
    if(fileActive && playerState == NETRADIO_PLAYING &&
       audio.isRunning() && !fileHadAudio && ownerAutoSkips(curOwner) && !netPaused.load())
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
    // 《序言》：头文件 29s 就 ready、缓冲 33s 已满 10KB，但解码器还没吐出首声。
    // R480（2026-12-09）：阿龙指出「有数据流往下走就不该判死，网络慢 300s 才对，
    // 30s 检测一次、检测 9 次」。原 6 档 5/10/15/20/25/30s 改为 10 档
    // 30/60/.../270/300s（30s 一档，9 次中间检测 + 第 10 档 300s 判死），
    // 且以「数据静止时长」而非纯墙钟计时：底层字节/缓冲只要还在涨就刷新
    // heaacDataAt 续命，静止满 300s 才判失败。慢网/缓冲在涨不再被误杀。
    // 每档只播报一次（heaacStep 记录已播报档位），不刷屏。
    // R537: 阶梯变量已提升到文件作用域（见 netScheduleCooldownRetry 上方），
    // 冷却重连成功后复位，避免从头播时旧游标误触发 300s 判死。
    if(!fileActive || fileHadAudio) { heaacStep = -1; heaacLastFpos = 0; heaacLastFill = 0; heaacDataAt = 0; }
    if(fileActive && playerState == NETRADIO_PLAYING && !netPaused.load() &&
       !fileHadAudio && audio.isM4AHeAac() &&
       curOwner != NETRADIO_OWNER_SHARE)   // R169: 本地文件(SMB)交给 45s 耐心等待
    {
      // R480：数据流续命信号——与 R354 断流看护同款（Audio.cpp:6843/7801，非阻塞）。
      // fpos = getAudioFilePositionNonBlocking()（= m_audioFilePosition - inBufferFilled，
      // 字节增长说明流还活着）；fill = inBufferFilledNonBlocking()（缓冲水位）。
      // 任一比上次检测有增长 → 数据还在往下走 → 刷新 heaacDataAt，静止计时归零，
      // 阶梯永远停在早期档，不会因纯墙钟 30s 被误杀。
      const uint32_t fposNow = audio.getAudioFilePositionNonBlocking();
      const uint32_t fillNow = audio.inBufferFilledNonBlocking();
      if(fposNow > heaacLastFpos || fillNow > heaacLastFill)
      {
        heaacLastFpos = fposNow;
        heaacLastFill = fillNow;
        heaacDataAt = millis();
      }
      static const uint32_t heaacMarks[10] = {30000u, 60000u, 90000u, 120000u, 150000u,
                                              180000u, 210000u, 240000u, 270000u, 300000u};
      // R480：计时基准改为「最后数据流动时间」（没观察到流动时用连接时间）。
      const uint32_t dataIdleSince = heaacDataAt ? heaacDataAt : fileStartedAt;
      const uint32_t waited = (uint32_t)(millis() - dataIdleSince);
      int mark = -1;
      for(int i = 9; i >= 0; --i)
        if(waited >= heaacMarks[i]) { mark = i; break; }
      if(mark > heaacStep)
      {
        heaacStep = mark;
        if(mark < 9)  // 30/60/.../270s：9 次中间检测，打一行继续等
        {
          sysLog("net", "HE-AAC 等待 %us 仍无音频，继续",
                 (unsigned long)(heaacMarks[mark] / 1000u));
        }
        else  // 300s：数据静止满 300s 才判失败（R480，原来 30s 太短误杀慢网）
        {
          // R217（2026-12-02）：无音频 ≠ 编解码不支持。b290 实测（丑娘娘-1）
          // 曾只收到 ~17KB 就连接沉默（CDN/网关瞬断），而 ASC/SBR 其实都解析
          // 成功了。这里先原地轻量重连一次（不重启 Wi-Fi），换一条新 TCP/TLS
          // 常能救活；重连成功后 HE-AAC 等待阶梯重新计时。重连也救不活才判失败。
          bool heaacRetried = false;
          if(playReconLeft > 0 && curFreq == 2 &&   // R512: HE-AAC 重连读持久类型
             curOwner != NETRADIO_OWNER_SHARE && !stopRequest)
          {
            playReconLeft--;
            heaacRetried = true;
            sysLog("net", "HE-AAC 300s 无音频 -> 原地重连（余 %d 次）",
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
              playWatchFilePos = 0;
              playWatchAt = millis();
              playReconLeft = NETRADIO_RETRY_MAX;  // R482: HE-AAC 重连成功同样恢复看护额度
              fileStartedAt = millis();  // 等待阶梯重新计时
              heaacStep = -1;            // 阶梯档位复位，否则重连后不再报档
              heaacLastFpos = 0; heaacLastFill = 0; heaacDataAt = millis();  // R480 数据流游标复位
              failClearSerial++;         // R146：收掉可能已弹出的失败页
            }
          }
          if(!heaacRetried || playerState != NETRADIO_PLAYING)
          {
            // R537: 网络播放层全部自愈——HE-AAC 300s 无音频（含断网）不再
            // 落 IDLE/报失败/切集，交冷却驱动块按轮次重连，网恢复即重试播放。
            // 阶梯变量已在预约时随 netScheduleCooldownRetry 后新一轮 !fileActive 复位。
            if(!stopRequest)
            {
              sysLog("net", "HE-AAC 300s 无音频，进入冷却重试：%s",
                     fileLabel[0] ? fileLabel : "网络流");
              netScheduleCooldownRetry(fileLabel[0] ? fileLabel : "网络流");
            }
            else
            {
              if(audio.isRunning()) audio.stopSong();
              audio.setMute(true);
              playerState = NETRADIO_IDLE;
              fileActive = false;
              seekRequest = -1;
              sysLog("net", "HE-AAC 300s 无音频，判失败（用户停播）");
              if(curReportFail || !ownerAutoSkips(curOwner))
                recordFileFail("300s 无音频（原地重连仍无数据）");
              else
              {
                skipNotice(fileLabel);
                requestFileAdvance(curOwner);
              }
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
      const uint32_t dur = audio.getAudioFileDuration()
                           ? audio.getAudioFileDuration() : midFailDurCache;
      // R487: 用带续播偏移的时钟，避免 Range 续播后 cur 归零导致结尾规避
      // 永远够不着 dur、播到文件尾卡死不切下一集。
      const uint32_t cur = netRadioElapsed();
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
        // R493: 按阿龙要求改成「探测到堆够就播，不够就继续加载」——
        // 堆够立即 break 起播；不够则每 100ms 复量、每秒深回收，最多等 60 秒。
        // R491 的「准备中」窗口继续挡住后台 RSS 计数探测，别让它抢刚回收的堆。
        // 60 秒仍凑不出才放弃（交给 IDLE 门槛/自愈重启），避免无限等永久卡死。
        netRadioSetNextPreparing(true);
        netShareTrimMemory(false);
        const uint32_t needNext = NET_PLAY_MIN_HEAP;   // 起播门槛（R717 起 10KB）
        const uint32_t heaacCleanAt = millis();
        for(int w = 0; w < 600 && ESP.getMaxAllocHeap() < needNext; ++w)
        {
          delay(100);                   // 在 netRadioTask 里让出，Idle 回收刚 free 的块
          if((w % 10) == 9) netShareTrimMemory(false);
          if((uint32_t)(millis() - heaacCleanAt) >= 60000) break;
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
      // R398(b403)/R437: 区分「真播完」和「中途读失败被误判播完」。
      // 播客慢源时库内续播 seek 要一次读 65535 字节，3s 读不满就
      // stopSong()；库内重连读 HTTP 头 5s 超时（readHeader timeout）也会
      // 让 m_f_running 清零。这两条都不是 EOF，但原来只有 src=3 那条带标志
      // 会被识别，读头超时那条没标志就被当成播完 → pod EOF 切下一集 →
      // 进度归零（实测 pos 12/8375s 就切集，而节目有两小时）。
      // R437 改通用判据：出过声 + 时长已知 + 距结尾还 >30 秒 = 中途失败，
      // 一律原地重连、绝不切集（重连次数用尽也不切）。真播完由上面
      // HE-AAC 分支 cur+3>=dur 拦住；时长未知(dur=0) 不受影响照常切集。
      // R438: 读头超时走 connecttohost() -> setDefaults()，库里时长/时钟已被
      // 清零；用播放中缓存的最后有效值兜底。真播完时缓存 cur 接近 dur，
      // midFail 自然为 false，正常切集不受影响。
      const uint32_t midDur = midFailDurCache
                              ? midFailDurCache : audio.getAudioFileDuration();
      const uint32_t midCur = midFailCurCache
                              ? midFailCurCache : audio.getAudioCurrentTime();
      const bool midFail = fileHadAudio && midDur > 0 &&
                           (midCur + 30 < midDur);
      bool midFailRetried = false;
      if(midFail && !stopRequest)
      {
        midFailRetried = true;   // 判为中途失败就绝不切集，次数用尽也一样
        if(playReconLeft > 0)
        {
          playReconLeft--;
          // 优先用库已记下的续播字节(src=3/2)，否则取当前已消费位置。
          // 统一按 src=2 让 connecttohost 在 Range 请求前装回 m_resumeFilePos；
          // 不再事后 setAudioFilePosition——那对播客会重建连接并报
          // "skip to new position was not successful"（R410 实测）。
          // R438: 库读头超时后 getAudioFilePosition() 可能已归零，优先用
          // 播放中缓存的最后有效字节位置，避免不切集却从头播。
          const uint32_t rpos = g_autoReconnectByte
                                ? g_autoReconnectByte
                                : (midFailPosCache ? midFailPosCache
                                                   : audio.getAudioFilePosition());
          g_autoReconnectByte = rpos;
          g_autoReconnectSrc  = 2;
          sysLog("net", "中途读失败原地续播 byte=%lu 位%lu/%lus(余%d次)",
                 (unsigned long)rpos, (unsigned long)midCur,
                 (unsigned long)midDur, (int)playReconLeft);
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
            // 位置已由库在 Range 里带上，这里不再 seek；
            // 下面的 g_autoReconnectByte 分支会复位断流看护基准。
            audio.setMute(false);
            playerState = NETRADIO_PLAYING;
            playWatchPos = 0;
            playWatchFilePos = 0;
            playWatchAt = millis();
            fileStartedAt = millis();
            heaacStep = -1;
            failClearSerial++;
            sysLog("net", "中途读失败续播成功 位%lu/%lus",
                   (unsigned long)audio.getAudioCurrentTime(),
                   (unsigned long)midDur);
          }
          else if(!stopRequest)
          {
            // R536: 所有来源中途读失败续播未成都保持 CONNECTING + 冷却重试
            // （原仅播客），网恢复即自愈，不落 IDLE、不切集。
            netScheduleCooldownRetry(fileLabel[0] ? fileLabel : "文件");
          }
        }
        else if(!stopRequest)
        {
          // 必须退出 PLAYING，否则下一拍又进这里每秒刷一次日志。
          // R536: 所有来源次数用尽同样不落 IDLE，冷却后下一轮继续（原仅播客），
          // 网恢复即自愈。
          netScheduleCooldownRetry(fileLabel[0] ? fileLabel : "文件");
        }
      }

      // Nothing was ever decoded: the header or the first frames were
      // rejected. Judged by the latch: the library zeroes its clock at EOF.
      const bool noAudio = !fileHadAudio;
      if(midFailRetried)
        sysLog("eof", "中途读失败不切集 owner%d", (int)curOwner);
      else
        sysLog("eof", "播完 noAudio%d owner%d", (int)noAudio, curOwner);
      // R218（2026-12-02）：没出过声就断的播客/在线音源，先原地轻量重连再判死。
      // b293 实测新死法：TLS 握手成功、请求已发出，但服务器响应头 9 秒不回
      // 一个字节（库 readHeader timeout 自杀），走到这条 noAudio 路径——
      // R217 挂在 HE-AAC 30s 判失败分支，够不着这里。换一条新 TCP/TLS
      // 常能救活（瞬断）；救活则不当作播完处理，续播点也保留。
      bool noAudioRetried = false;
      if(noAudio && curFreq == 2 && curOwner != NETRADIO_OWNER_SHARE &&   // R512: noAudio 重连读持久类型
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
          playWatchFilePos = 0;
          playWatchAt = millis();
          playReconLeft = NETRADIO_RETRY_MAX;  // R482: noAudio 重连成功同样恢复看护额度
          fileStartedAt = millis();  // 等待阶梯重新计时
          heaacStep = -1;
          failClearSerial++;         // R146：收掉可能已弹出的失败页
        }
        else if(!stopRequest)
        {
          // R536: 所有来源无声重连未成都保持 CONNECTING + 冷却下一轮
          // （原仅播客），不切集、不落 IDLE，网恢复即自愈。
          noAudioRetried = true;   // 保持 true，跳过下方切集/失败报告块
          netScheduleCooldownRetry(fileLabel[0] ? fileLabel : "网络流");
        }
      }
      if(!noAudioRetried && !midFailRetried)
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
        // R656: 源站响应头快照——"连上但 0 字节音频"的决定性证据（坚果云
        // 401/403/404 错误页、200+Content-Length:0、302 登录页一抓一个准）。
        {
          const char *rh = NetDirect::audioLaneRespHdr();
          if(rh && rh[0])
          {
            // R658: SYSLOG_LEN=110，原来整条塞进一条日志被截在 "|Conte"，
            // 看不到 403 的具体原因。这里把快照按 88 字节一段拆成多条打全，
            // \r\n 换 |，只读、不改取流逻辑。
            const size_t rlen = strlen(rh);
            size_t off = 0;
            int part = 0;
            char seg[96];
            while(off < rlen && part < 6)
            {
              size_t n = rlen - off;
              if(n > 88) n = 88;
              size_t oi = 0;
              for(size_t i = 0; i < n && oi < sizeof(seg) - 1; ++i)
              {
                char c = rh[off + i];
                if(c == '\r') continue;
                if(c == '\n') c = '|';
                seg[oi++] = c;
              }
              seg[oi] = '\0';
              sysLog("net", "R658 响应头[%d/%d]: %s", part, (int)((rlen + 87) / 88), seg);
              off += n;
              ++part;
            }
          }
          else
            sysLog("net", "R658 响应头: (空——透传流没吐任何字节，lane0 连接可能未建立或立即断开)");
        }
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
        // 每 100ms 复量，够 10KB 就立刻起播（R493），不够则深回收继续等到 60 秒兜底。
        if(audio.isRunning()) audio.stopSong();
        audio.setMute(true);
        // R493: 探测到堆够就播，不够就每秒深回收继续等，最多 60 秒；
        // R491 的「准备中」窗口继续挡住后台 RSS 计数探测。
        netRadioSetNextPreparing(true);
        netShareTrimMemory(false);
        const uint32_t needNext = NET_NEXT_MIN_HEAP;   // 下一集起播门槛（R717 起 10KB）
        const uint32_t t0 = millis();
        for(int w = 0; w < 600 && ESP.getMaxAllocHeap() < needNext; ++w)
        {
          delay(100);                   // 在 netRadioTask 里让出，Idle 回收刚 free 的块
          if((w % 10) == 9) netShareTrimMemory(false);
          if((uint32_t)(millis() - t0) >= 60000) break;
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
  // R683: 记住主任务句柄（setup/loop 同任务），外部堆回收只在这里真正执行。
  s_psramMainTask = xTaskGetCurrentTaskHandle();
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
  // g85：台表改为常驻外部堆后，开机就把 /qtfm.txt 读进 PSRAM 一次——
  // 之后所有列表/搜索/播放都直接用，不再有首次使用时 750ms~2.2s 的解析停顿
  //（以前这一下是「静置后转不动 / 亮屏慢」的直接原因）。迟开机无影响：
  // 这是本任务早期，界面还没画。
  {
    const int qtfmN = qtfmCount();
    sysLog("qtfm", "台表常驻预载 %d 台", qtfmN);
  }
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
    // R701(2026-12-16)：优先级 3→1，与主循环(loopTask p1)同级。
    // 根因：断流重连时本任务里的 connecttohost()（DNS+TCP/TLS 握手，最长
    // 20s）在 core1 上以 p3 抢占 p1 的主循环，导致 UI/netRadioTick/netTickTime
    // 被饿死十几秒（日志「循环阻塞 16s」），连 WiFi 巡检 netTickTime 都跟着卡。
    // 真正的 PCM 解码/I2S 早就在 core0 的 audio 任务(p5)，与本任务不在同一核，
    // 所以降到 p1 不会饿死解码；同优先级时间片轮转让主循环每 tick 都能跑。
    // WiFi 的自动重连/切 AP 由 Network.cpp 的 setAutoReconnect + netTickTime 负责，
    // 与本任务解耦（R499 已删 netRadio 自己重启 WiFi 的逻辑），不受此改动影响。
    // 副作用：整屏重画若很重，本任务的起播/重连调度可能晚几十 ms 才轮到；
    // 取流在 core0 audio 任务、缓冲够大，不会因此断流。若实测出现音频卡顿，
    // 回退方案是把优先级改回 3、改用「缩短单次连接超时」（connMs / setConnectionTimeout）。
    // R579(2026-12-12): 16KB→13KB(R578)→9KB。实测本地MP3最大用量约3.9KB，
    // 9KB 余量约5KB；历史前科：8KB 时 WebDAV 深目录曾打穿栈 panic，9KB 仅比 8KB 多 1KB，
    // 风险偏高，必须实测网络电台/AAC/WebDAV 深目录，异常立即回退 16384。
    // R716(2026-12-17): 阿龙要求把 netradio 栈恢复回 16KB(16384)，消除深目录/网络电台/AAC 栈余量偏小的风险。
    // 只改栈大小；优先级保持 R701 的 1、核绑定、音频库/网络/WiFi 逻辑一概不动。
    xTaskCreatePinnedToCore(netRadioTask, "netradio", 16384, nullptr, 1,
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
       ESP.getMaxAllocHeap() < NET_PLAY_MIN_HEAP &&   // 与起播门槛一致（R717 起 10KB）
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

  const uint32_t need = NET_PLAY_MIN_HEAP;   // 与起播门槛一致（R717 起 10KB）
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
    // R647 审查修复（L3）：CMD_NETTV 无赋值点，死比较删除；电视播放时
    // currentCmd 就是 CMD_NETPLAY，打标行为不变。
    if(currentCmd == CMD_NETPLAY)
      rebootReturnMarkNetplay();
    // R233：同 R228 自愈路径，重启前刷整环日志到 Flash 快照。
    sysLogSaveFlash();
    delay(300);                        // 给环形日志/串口留落盘时间
    ESP.restart();
  }
}

// ——————————————————————————————————————————————————————————————————————————————
// R640（2026-12-13）调试锁频 → R657（阿龙 2026-12-14 18:45）升级为完整 CPU 变频配置：
// Web「调试」页设 mode(内部设定/自定义/锁定档) + 4 个自定义阈值，全部持久化到
// /netradio.cfg "cpuck" 行，掉电/重刷保留，随配置导出/导入。仅网播生效，收音机态固定 80。
//   mode 0=内部设定(默认阈值) 1=自定义(读 cfgCpuT*) 80/160/240=锁定该档
// 变频判据阈值/计数/冷却逻辑一字未改，只是把 4 个阈值改成读配置（mode=1 时）。
// ——————————————————————————————————————————————————————————————————————————————
uint32_t cpuFreqLockGet()
{
  // 只有强制锁定档才返回非 0；内部设定(0)/自定义(1)都返回 0 → 走自动判据。
  return (cfgCpuMode == 80 || cfgCpuMode == 160 || cfgCpuMode == 240) ? cfgCpuMode : 0;
}

void cpuFreqLockSet(uint32_t mhz)
{
  // 兼容接口：只改锁定档位，不动自定义阈值；立即落盘。
  if(cfgCpuMode == (uint8_t)mhz) return;
  cfgCpuMode = (mhz == 80 || mhz == 160 || mhz == 240) ? (uint8_t)mhz : 0;
  saveNetConfig();
}

void netRadioCpuConfig(int &mode, int &t80up, int &t160dn, int &t160up, int &t240dn)
{
  mode   = cfgCpuMode;
  t80up  = cfgCpuT80Up;
  t160dn = cfgCpuT160Dn;
  t160up = cfgCpuT160Up;
  t240dn = cfgCpuT240Dn;
}

// R714: Web /debug 页勾选「内部设定」时显示的「正在执行的设置」。只读，
// 与 3744~3747 行变频判据在非自定义模式读的 CPU_TH_DEFAULT_* 完全同源，
// 保证页面显示的就是固件真正执行的 4 个门限（R715 后为 40/30/70/50）。
// 不写配置、不落盘、不改变频判据；零新增分配。
void netRadioCpuDefaults(int &t80up, int &t160dn, int &t160up, int &t240dn)
{
  t80up  = CPU_TH_DEFAULT_80UP;
  t160dn = CPU_TH_DEFAULT_160DN;
  t160up = CPU_TH_DEFAULT_160UP;
  t240dn = CPU_TH_DEFAULT_240DN;
}

bool netRadioSetCpuConfig(int mode, int t80up, int t160dn, int t160up, int t240dn)
{
  if(!(mode == 0 || mode == 1 || mode == 80 || mode == 160 || mode == 240)) return false;
  if(t80up <CPU_TH_MIN || t80up >CPU_TH_MAX || t160dn<CPU_TH_MIN || t160dn>CPU_TH_MAX ||
     t160up<CPU_TH_MIN || t160up>CPU_TH_MAX || t240dn<CPU_TH_MIN || t240dn>CPU_TH_MAX)
    return false;
  cfgCpuMode   = (uint8_t)mode;
  cfgCpuT80Up  = (uint8_t)t80up;
  cfgCpuT160Dn = (uint8_t)t160dn;
  cfgCpuT160Up = (uint8_t)t160up;
  cfgCpuT240Dn = (uint8_t)t240dn;
  return saveNetConfig();
}

// R566（2026-12-11 20:46，阿龙定）：UI 交互预升频总开关。
// 出问题改 0 重编即完全回退（判据阈值一个字没动），不用 revert 多处代码。
#define UI_BOOST_ENABLE 1
// UI boost 截止绝对时间戳（文件作用域：netRadioBoostCpu 写、netRadioTick 读）。
// millis 回绕安全用有符号差值判断，与 R547 起播窗口同款写法。
static uint32_t cpuUiBoostUntil = 0;
void netRadioBoostCpu(uint32_t ms)
{
  cpuUiBoostUntil = millis() + ms;
  // g70：搜索页交互时立刻升满频——静置后第一下转动不能先慢一帧（80MHz 下
  // 整屏重画 ~1.2s，就是「转不动」的观感）。窗口过后变频逻辑照常收回。
  if(menuSearchPaneOpen() && !sleepOn() && getCpuFrequencyMhz() < 240)
    setCpuFrequencyMhz(240);
}

void netRadioTick()
{
  // R240：切集准备状态机（主循环推进，UI 读状态显示「下一集准备中」）。
  // 下一集一出声就立刻清除——不空等满 10 秒；10 秒还没出来升到 stage2
  // （连接较慢，继续等）；R350 起等到 5 分钟仍没出来才判失败、报错并收起状态。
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
        sysLog("pod", "准备超10秒 继续等到5分钟");
      }
      // R495: 原来的准备状态机「只等不重试」——下一集在 318s 被 IDLE 门槛
      // （堆19/9KB→9KB 需10）拒掉后，fileRequest 没置位，playerState 停在
      // IDLE，这里就干等到 5 分钟报失败，期间再没重新发起过播放，用户看到
      // 「下一集一直加载不出来」。改成主动重试：每 5 秒看一次，只要内部堆
      // 凑出起播门槛且没在播，就重新 podcastPlayItem(playingItem) 发起下一集；
      // 堆是碎片时光等不会变好，重试 6 次（约 30 秒）仍起不来就重启自愈，
      // 重启后堆是干净的，靠续播机制接着播，而不是卡在 IDLE 装「准备中」。
      if(el >= 5000 &&
         (uint32_t)(millis() - nextRetryAt) >= 5000 &&
         netRadioState() == NETRADIO_IDLE &&
         !fileRequest.load() && playRequest.load() < 0 &&
         ESP.getMaxAllocHeap() >= NET_NEXT_MIN_HEAP)   // 下一集重试按门槛判定（R717 起 10KB）
      {
        nextRetryAt = millis();
        ++nextRetryCnt;
        const int item = podcastPlaying();
        sysLog("pod", "R495 准备中重试%d 堆%uKB item=%d", nextRetryCnt,
               (unsigned)(ESP.getMaxAllocHeap() / 1024), item);
        if(item >= 0) podcastPlayItem(item);
        if(nextRetryCnt >= 6)
        {
          // 6 次都没真起播（堆一直卡门槛）= 碎片化，重启换干净堆自愈。
          // R497: 阿龙要求保护 Flash——去掉 sysLogSaveFlash()，改用 sysLog
          // 写 PSRAM ring buffer（有 RTC 镜像，重启后 /log 仍看得到现场）。
          // R647 审查修复（L3）：CMD_NETTV 无赋值点，死比较删除。
          if(currentCmd == CMD_NETPLAY)
            rebootReturnMarkNetplay();
          sysLog("pod", "R497 重启自愈 重试6次未起播 不写Flash");
          netRadioRequestReboot(2000);
        }
      }
      if(nextPrepStage.load() == 2 && el >= 300000)
      {
        // R350: 30 秒→5 分钟。网络卡住时先给足时间，不要过早弹"连接失败"。
        sysLog("pod", "准备超5分钟 报连接失败");
        statusShow("下一集连接失败", "网络异常或音频不可用", 8000);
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

  // R377（b401）库内部自动重连归零 → 自动续播（A 日志 + B 续播）
  // Audio 库内部 connecttohost（MP3_NEED_RESTART / streamDetection）会 stopSong
  // 清零进度，绕过 NetRadio 的断流看护。库在重连前把已消费字节存进
  // g_autoReconnectByte；这里等新流 br 就绪后用同样的字节位置续播，做到
  // 「从哪停从哪开始」。正常起播/切集不打这个标记，故不会误判。
  if(g_autoReconnectByte && !stopRequest.load())
  {
    const uint8_t src = g_autoReconnectSrc;
    // 90 秒还没等到可用新流：丢弃标记，避免下次无关播放被误续播到旧位置。
    if((uint32_t)(millis() - g_autoReconnectMs) > 90000)
    {
      sysLog("net", "库内重连续播放弃(90s超时) src=%d byte=%lu",
             (int)src, (unsigned long)g_autoReconnectByte);
      g_autoReconnectByte = 0;
      g_autoReconnectSrc = 0;
    }
    // 新流已就绪：codec/码率解析出来了，库内续播位置也已装好。
    else if(audio.getBitRate() > 0 && audio.isRunning())
    {
      const uint32_t saved = g_autoReconnectByte;
      g_autoReconnectByte = 0;   // 一次性消费，杜绝重复续播
      g_autoReconnectSrc = 0;
      // R410(b410): src=1/2 是 Audio 库内部 connecttohost，库已在新流 Range 请求
      // 之前把 saved 装进 m_resumeFilePos（Audio.cpp connecttohost），这里绝不能
      // 再 setAudioFilePosition 事后 seek——实测它在重连后的新流状态下返回 false，
      // 日志打「失败(从头)」并且进度从 0 开始。只复位断流看护基准即可。
      // src=3 的显式重连在 midFail 分支已清零标志并单独 seek，不走这里。
      sysLog("net", "库内重连Range续播 src=%d byte=%lu",
             (int)src, (unsigned long)saved);
      // R487: 用续播字节占比反推真实已播秒数，作为库时钟偏移。库的播放时钟在
      // setDefaults 清零、M4A 首声前 applyResumeAfterHeader 拿不到 total_samples
      // 把基准算成 0，会从 2 秒重新数——显示归零、HE-AAC 结尾规避 cur+3>=dur
      // 永远够不着 dur 而卡死。让 netRadioElapsed()/结尾规避都加上这个偏移，
      // 显示从 2290 秒接续、播到文件尾能正常触发切集。
      {
        const uint32_t fsz = audio.getFileSize();
        const uint32_t dur = audio.getAudioFileDuration()
                             ? audio.getAudioFileDuration() : midFailDurCache;
        if(fsz > 0 && dur > 0 && saved < fsz)
        {
          resumeTimeOffset = (uint32_t)(((uint64_t)dur * saved) / fsz);
          sysLog("net", "续播时钟对齐 byte=%lu/%lu 偏移%lus 时长%lus",
                 (unsigned long)saved, (unsigned long)fsz,
                 (unsigned long)resumeTimeOffset, (unsigned long)dur);
        }
      }
      // 位置直接跳到 saved，复位断流看护的观察基准，避免误判「位置跳变=流断」
      playWatchPos = 0;
      playWatchFilePos = 0;
      playWatchAt = millis();
    }
  }

  // R232（2026-12-03）→ R484/R485/R488 → R545（阿龙定：网播全场景自动变频）
  // → R546（降档阈值 50%→60%）→ R547（阿龙 2026-12-10 20:55：降档<70%/升档>80%
  // + 起播 30 秒 240 满速）→ R548（2026-12-10 21:22：修窗口常驻不降档+诊断日志）：
  // 收音机/其它非网播界面固定 80 MHz 不动；只有网络播放这边按占用率自动三档。
  //   240 = CPU 占用 >80% / 起播后头 30 秒满速 / 刚起播未采到 / M4A 全程锁档
  //   160 = CPU 占用 70~80% 中间带（保持，不来回跳）
  //    80 = CPU 占用 <70% 且持续 60 秒逐档降（省电降发热），或睡眠强制最低档
  // R545 变更（阿龙明确）：除 M4A 锁 240 这一条例外保留外，网播其它场景
  //（桌面没在播/空闲/连接中/MP3 播放）一律按占用率自由升降，最低 80、上限 240；
  // 原来"非 PLAYING 就锁 240"的分支取消。收音机那边固定 80 不受影响。
  // R546 变更：降档阈值 <50%→<60%，升档仍 >70%（现已被 R547 再改为 70/80）。
  // R547 变更（阿龙 2026-12-10 20:55）：
  //  ① 降档阈值 <60%→<70%，升档 >70%→>80%，中间保持带 60~70%→70~80%；
  //     时间门槛不变（连续60秒逐档、2秒冷却）。
  //  ② 新增"起播满速窗口"：按下编码器点播 / 播放任务开始，首次进入 CONNECTING
  //     启动 30 秒 240 满速——不等出声音，连接/缓冲阶段就拉满，保证起播解码流畅；
  //     30 秒后回到正常占用率判据。
  // R548 变更（2026-12-10 21:22，修 R547 现场 bug：播 10 分钟仍锁 240 不降档）：
  //  根因=直播流周期性重连反复闪入 CONNECTING，每次都把窗口续到 +30 秒，
  //  窗口永不结束、判据永远不执行 → cpuWant 死钉 240。改为"一次性 arm"：
  //  仅本次会话首次进 CONNECTING 起一次 30 秒窗口（armed→false），重连不再续期；
  //  真正停播回 IDLE 才重新 arm。另加每秒一行"变频诊断"日志（st/want/pct/
  //  boost/low/cur/armed），抓 /log 可定位判据卡点，bug 修好后可删除。
  // 判据沿革：R232 看"输入缓冲水位"，HE-AAC 下水位虚高误降 160 → 卡/爆音；
  // R484 改看真正负载 cpuUsagePercent()（ats-mini.ino 每秒算一次）；
  // R485 M4A 全程锁 240；R488 扩成三档 + 70/50 阈值 + 升档立即 + 降档 60s；
  // R545 取消非 PLAYING 锁档 + 睡眠强制 80 + 网播界面空闲也采样；
  // R546 降档阈值 50%→60%；R547 阈值 70/80 + 起播 30 秒 240 满速。
  //
  // 不留雷的约束：
  //  ① 目标档每秒只判一次；刚进网播（目标仍是 80）时强制立即判一次。
  //  ② 70~80% 中间带保持现状，滞回防抖，不来回跳。
  //  ③ 升档立即（绕过冷却）；降档必须 <70% 连续满 60 秒，且冷却 2 秒防抖。
  //     降档逐档走（240→160→80），每降一档重新累计 60 秒，避免一次跳到底。
  //  ④ 退出网播/起播/升档立刻清低占用计时；回来时第一拍就能生效。
  //  ⑤ 起播满速窗口用绝对时间戳 + 有符号差值判断，millis 回绕安全；睡眠强制 80
  //     优先于窗口（真在睡眠里不会起播，不冲突）。
  //  ⑥ S3 这三档都是 PLL 供电、APB 恒 80 MHz，变频不影响 I2S/WiFi 时钟（乐鑫官方
  //     电源管理文档确认 ESP32-S3 支持 80/160/240 三档且 APB 恒 80，I2S/WiFi 有 PM 锁）。
  // R551 变更（2026-12-10 22:05，阿龙重新定则：改为【按当前档位】分档滞回控制）：
  //  根因=R549/R550 用单一固定阈值（升>80/降<70），但不同频率下同一负载占用率天然
  //  不同（80MHz 下平滑 63~80%、240MHz 下 30~50%），单一阈值无法两头兼顾 → 要么钉死80
  //  要么钉死240。阿龙定则按当前档位分别设阈值：
  //    80 档：>50% 升 160（最低档只升不降）；
  //    160 档：<60% 降 80、>70% 升 240、60~70% 保持；
  //    240 档：<80% 降 160（最高档只降不升；R550 历史值，现值见 CPU_TH_DEFAULT_*）。
  //  判据统一读 EMA 平滑值抹平尖峰；升档立即、降档连续 60 秒防抖。30s 满速窗口、
  //  收音机 80、M4A 锁 240、睡眠 80 均不变。R550 那版(瞬时升档)未分发即被本版取代。
  static uint32_t cpuWant = 80;      // 上次判定出的目标档（80 = 未进网播）
  static uint32_t cpuCoolUntil = 0;  // 降档冷却截止（升档不受它约束）
  static uint32_t cpuLastMs = 0;     // 上次判定时刻（降档计数每秒一拍）
  static uint32_t cpuLowSince = 0;   // R558: 降档计数窗口起点（15秒滚动窗口），0=未开始
  static uint32_t cpuLowCount = 0;   // R558: 当前窗口内满足降档条件的次数，满8次降一档
  // R559（阿龙 2026-12-11 12:00 定）：160→240 升档改【持续性判定】——防每10秒拉
  // 分片那一秒的瞬时尖峰误升。3 秒滚动窗口、每 300ms 一拍、累计满 7 拍
  // 瞬时>th160Up(R715 起 70) 才升 240（7/10≈70%）。单秒尖峰在 300ms 网格
  // 最多命中 3~4 拍，够不到 7 拍 → 不再误升；真持续吃力 10 拍里轻松 7 拍 →
  // 照样升。80→160 仍读瞬时立即升、不动。
  static uint32_t cpuUpSince = 0;    // 升档计数窗口起点（3秒滚动窗口），0=未开始
  static uint32_t cpuUpCount = 0;    // 当前窗口内瞬时>th160Up 的拍数，满7拍升 240
  static uint32_t cpuUpLastMs = 0;   // 上次升档检测时刻（300ms一拍）
  // R648：最近一次升频时刻（毫秒）——升频后 30 秒内禁止降频，防单流慢源
  // 缓冲抖时低占用计数快速凑满 8 次导致 80↔160 横跳（实测 110s 升 160、
  // 108s 就降回 80，CPU 占用才 30~40%）。
  static uint32_t cpuUpAtMs = 0;
  static int      cpuPrevState = NETRADIO_IDLE;  // R547: 上一拍状态，用于检测进入 CONNECTING
  static uint32_t cpuBoostUntil = 0;             // R547: 起播满速窗口截止（绝对时间戳）
  static bool     cpuBoostArmed = true;  // R548: 本次会话是否允许起播满速（一次性开关）
  const int st = playerState.load();
  const bool netBusy = (st != NETRADIO_IDLE) || (currentCmd == CMD_NETPLAY);

  // R548/R551 诊断 → R597（阿龙 2026-12-12 22:47 定：变频诊断日志节流）：
  // 原来 netBusy 每秒刷一行太密。现改为：变频发生立即打一行；不变频则每 10 秒心跳一行；
  // 变频会把 10 秒计时归零 —— 变频后重新等满 10 秒才发下一条心跳。
  // 字段含义不变：st=状态 want=目标档 pct=瞬时/平滑占用率（R556：升档读瞬时、降档读平滑；阈值按 want 档位分档）
  // boost=窗口剩余ms(负=已过期) low=窗口起点秒数/窗口内累计次数(满8降档,R558窗口15秒)
  // up=升档窗口起点毫秒/窗口内累计超阈拍数(满7升240,R559窗口3秒/300ms一拍)
  // cur=实际频率 armed=本次会话是否还可满速
  {
    static uint32_t cpuDiagAt = 0;
    static uint32_t cpuDiagPrevFreq = 0;   // R597: 上一拍实际频率，用于检测变频事件
    const uint32_t diagFreq = getCpuFrequencyMhz();
    const bool diagFreqChanged = (cpuDiagPrevFreq != 0 && diagFreq != cpuDiagPrevFreq);
    cpuDiagPrevFreq = diagFreq;
    if(netBusy && (diagFreqChanged || (uint32_t)(millis() - cpuDiagAt) >= 10000))
    {
      cpuDiagAt = millis();   // R597: 变频与心跳都归零 10 秒计时
      sysLog("cpu", "变频诊断 st=%d want=%u pct=%u/%u boost=%ld uib=%ld low=%lus/%u up=%lums/%u cur=%u armed=%d",
             st, (unsigned)cpuWant, (unsigned)cpuUsagePercent(),
             (unsigned)cpuUsagePercentSmooth(),
             (long)((int32_t)(cpuBoostUntil - millis())),
             (long)((int32_t)(cpuUiBoostUntil - millis())),
             (unsigned long)(cpuLowSince ? (millis() - cpuLowSince)/1000 : 0),
             (unsigned)cpuLowCount,
             (unsigned long)(cpuUpSince ? (millis() - cpuUpSince) : 0),
             (unsigned)cpuUpCount,
             (unsigned)diagFreq, (int)cpuBoostArmed);
    }
  }

  // R640: 调试锁频——非 0 时完全绕过下面的自动变频判据（含起播满速窗口、
  // UI 预升频、降档冷却），把频率钉在选定档位；选「内部设定」则走原路径。
  // 同步 cpuWant，解锁后的第一拍判据从锁定档位起步，不会跳回旧目标。
  // R657: 加 netBusy 守卫——锁定档只在【网络播放】生效；收音机态走 else 分支
  // 的 !netBusy 恢复 80MHz 路径，锁频不染指收音机（用户确认「只支持网播」）。
  const uint32_t cpuLockMhz = cpuFreqLockGet();
  if(cpuLockMhz != 0 && netBusy)
  {
    cpuPrevState = st;
    cpuWant = cpuLockMhz;
    const uint32_t nowFreq = getCpuFrequencyMhz();
    if(nowFreq != cpuLockMhz)
    {
      setCpuFrequencyMhz(cpuLockMhz);
      cpuCoolUntil = millis();
      sysLog("cpu", "调试锁频 %u→%u MHz (state %d)",
             (unsigned)nowFreq, (unsigned)cpuLockMhz, st);
    }
  }
  else
  {
  // R548: 起播满速改为"一次性"——只有本次会话尚未满速过（armed）时，首次进入
  // CONNECTING 才启动 30 秒窗口，随即清 armed。直播流周期性重连会反复闪入
  // CONNECTING（PLAYING→CONNECTING→PLAYING），armed 已清则不再续期窗口，
  // 30 秒后必然回占用率判据，根治"窗口常驻导致 cpuWant 永远锁 240 不降档"。
  // 只有真正停播回到 IDLE（!netBusy）才重新 arm，允许下次点播再满速一次。
  if(cpuBoostArmed && st == NETRADIO_CONNECTING && cpuPrevState != NETRADIO_CONNECTING)
  {
    cpuBoostUntil = millis() + 30000u;
    cpuBoostArmed = false;
  }
  cpuPrevState = st;

  if(!netBusy)
  {
    cpuBoostArmed = true;            // R548: 真正退出网播，下次起播允许再满速一次
    if(cpuWant != 80)                // 刚退出网播：立刻恢复 80，不受冷却期拖延
    {
      cpuWant = 80;
      cpuCoolUntil = 0;
      cpuLowSince = 0;
    }
  }
  else if(sleepOn())   // R545: 睡眠强制最低 80，防止变频判据把睡眠频率又升上去
  {
    if(cpuWant != 80)
    {
      cpuWant = 80;
      cpuCoolUntil = 0;
      cpuLowSince = 0;
    }
  }
  else if((int32_t)(cpuBoostUntil - millis()) > 0)   // R547: 起播 30 秒 240 满速
  {
    // 出声音之前（连接/缓冲阶段）就锁定 240，保证起播解码流畅；窗口期内不走
    // 占用率判据，也不累计低占用时间，窗口结束后第一拍从零开始计时。
    if(cpuWant != 240)
    {
      cpuWant = 240;
      cpuLowSince = 0;
    }
    cpuLastMs = millis();   // 窗口结束后不立刻补判，下一拍按正常节拍走
  }
  else
  {
    // ================= R556 判据（阿龙 2026-12-11 09:18 定）=================
    // R558（阿龙 2026-12-11 10:40）：仅降档窗口 60秒/30次→15秒/8次，判据/升档/阈值全不变
    // 阈值按【当前档位】分档滞回：
    // R715 现行阈值（阿龙 2026-12-16 18:02 定，只改数值、判据逻辑不动）：
    //   80 档：占用 >40% 升 160（最低档，只升不降）
    //   160 档：>70% 升 240，<30% 降 80，30~70% 保持
    //   240 档：<50% 降 160（最高档，只降不升；R639 定 50→70、R713 70→45、R715 45→50）
    // 升档：读【瞬时值】cpuUsagePercent()——不评测、不平滑、绕过 2s 冷却。
    //       80→160 越线这一拍就升（真立即）；160→240 走 R559 的 3s 窗口每 300ms
    //       一拍攒满 7 拍才升（约 2.1~3 秒），不是立即。R549 起错把升档也接到
    //       EMA 平滑值上，瞬时冲到 88~94% 时平滑才 75，够不到门槛卡在 160——本次纠正。
    // 降档：读【平滑值】cpuUsagePercentSmooth()+计数器——每秒判一次，15 秒滚动窗口内（R558）
    //       累计满 8 次低占用才降一档；中间带/瞬时尖峰不清零（只暂停）。
    // M4A 锁 240、睡眠 80、起播满速窗口均不变。
    const uint8_t cpuPctNow = cpuUsagePercent();       // 瞬时占用率——升档用（不评测；80→160 立即，160→240 需 7 拍）
    const uint8_t cpuPctAvg = cpuUsagePercentSmooth(); // EMA 平滑占用率——降档用（评测抹尖峰）
    const uint32_t curFreq = cpuWant;                 // 当前目标档作为分档依据
    // R657: mode=1 自定义读配置阈值，否则用内部设定默认值（40/30/70/50，R715）。
    // 计数/冷却/滞回/满速窗口逻辑一概不动，只是把 4 个阈值改成变量。
    const bool   cpuCustom = (cfgCpuMode == 1);
    const uint8_t th80Up  = cpuCustom ? cfgCpuT80Up  : CPU_TH_DEFAULT_80UP;
    const uint8_t th160Dn = cpuCustom ? cfgCpuT160Dn : CPU_TH_DEFAULT_160DN;
    const uint8_t th160Up = cpuCustom ? cfgCpuT160Up : CPU_TH_DEFAULT_160UP;
    const uint8_t th240Dn = cpuCustom ? cfgCpuT240Dn : CPU_TH_DEFAULT_240DN;
    // R576: 删除 M4A 无条件锁 240 的例外（SBR 已于 R574 编译层裁掉，CPU 占用降到约 51%，
    // 无需再全程满速；M4A 现与 MP3 同走占用判据，低占用按 15s/8 次降档省电）。

    // R558（阿龙 2026-12-11 10:40）：15 秒滚动窗口——超窗则重置计数与起点（millis 回绕安全）
    if(cpuLowSince && (uint32_t)(millis() - cpuLowSince) >= 15000)
    {
      cpuLowSince = 0;
      cpuLowCount = 0;
    }
    // R559（阿龙 2026-12-11 12:00）：升档 3 秒滚动窗口——超窗重置计数与起点
    if(cpuUpSince && (uint32_t)(millis() - cpuUpSince) >= 3000)
    {
      cpuUpSince = 0;
      cpuUpCount = 0;
    }

    bool didUp = false;   // 本拍是否已升档（升档后本拍不再判降档，保持原互斥语义）

    // ---- 升档 ----
    if(cpuPctNow == 0)
    {
      // 尚未采到有效值（刚起播采样还没跑出第一拍），按安全侧锁 240。
      cpuWant = 240; didUp = true;
      cpuLowSince = 0; cpuLowCount = 0;
      cpuUpSince = 0;  cpuUpCount = 0;
    }
    else if(curFreq <= 80 && cpuPctNow > th80Up)
    {
      // 80→160：门槛 >th80Up（内部设定 40=R591 定；自定义读配置）；读瞬时值、越线立即升、不评测。
      cpuWant = 160; didUp = true;
      cpuLowSince = 0; cpuLowCount = 0;
      cpuUpSince = 0;  cpuUpCount = 0;
    }
    else if(curFreq <= 160 && curFreq > 80)
    {
      // 160→240：R629 定瞬时判据；每 300ms 一拍，3 秒窗口内累计满 7 拍
      // 瞬时>th160Up(R715 起 70) 才升，约 2.1~3 秒，不是立即。
      // 其余拍数/窗口规则不动，降档 <30 也不动。
      // 中间带/低占用不清零，只暂停累计；80→160 不动。
      if((uint32_t)(millis() - cpuUpLastMs) >= 300)
      {
        cpuUpLastMs = millis();
        if(cpuPctNow > th160Up)   // R657: 内部设定 70(R715) / 自定义读配置
        {
          if(!cpuUpSince) cpuUpSince = millis();
          cpuUpCount++;
          if(cpuUpCount >= 7)
          {
            cpuWant = 240; didUp = true;
            cpuLowSince = 0; cpuLowCount = 0;
            cpuUpSince = 0;  cpuUpCount = 0;
          }
        }
      }
    }
    // R648：升频时刻记录（供降频兑底守卫用）。
    if(didUp) cpuUpAtMs = millis();
    // ---- 降档（本拍未升档才判；每秒一拍，读平滑值，15 秒窗口内累计 8 次才降，R558）----
    if(!didUp && (uint32_t)(millis() - cpuLastMs) >= 1000)
    {
      cpuLastMs = millis();
      // R657: 内部设定 30/50(R715)，自定义读配置（th160Dn/th240Dn）。
      // R728: 撤销 R727「播放中不降频」——R727 判据(变频横跳致哑)经日志证伪：
      // 锁 240 仍卡、全程 want=240 cur=240 无横跳，卡与频率无关。恢复 R727 前
      // 的自动降档判据；M3U8 首片立即取(R727 另一处)与阈值一概不动。
      const bool low160 = (curFreq <= 160 && curFreq > 80 && cpuPctAvg < th160Dn);  // 160 档降 80（平滑值）
      const bool low240 = (curFreq > 160 && cpuPctAvg < th240Dn);                   // 240 档降 160（平滑值）
      // R648：升频后 30 秒内不降频——升频说明供给吃力，先稳一程；单流慢源缓冲
      // 抖时低占用计数会快速凑满 8 次，80↔160 来回横跳（实测 110s 升、108s 降回）。
      const bool upGrace = (int32_t)(millis() - cpuUpAtMs) < 30000;
      if((low160 || low240) && !upGrace)
      {
        if(!cpuLowSince) cpuLowSince = millis();   // 窗口起点：第一拍低占用时刻
        cpuLowCount++;
        if(cpuLowCount >= 8)                        // R558: 满 8 次才降一档，逐档不跳级
        {
          cpuWant = low240 ? 160 : 80;
          cpuLowSince = 0;
          cpuLowCount = 0;
          cpuUpSince = 0;
          cpuUpCount = 0;
        }
      }
      // 中间带 / 高占用：不重置计数（暂停累计，尖峰不打断），只有升档或降档才清零。
    }
  }

  uint32_t want = cpuWant;
  // R566: UI 交互预升频——只在网播界面(非收音机)、非睡眠、boost 未到期时，
  // 把目标档兜底到 160。判据/阈值/计数一个字没动，只在这里钳一次；
  // 放在冷却判断之前 → want 升高被判为升档、绕过 2 秒冷却立即生效。
  // 两道守卫缺一不可：非网播(收音机)或睡眠时判据本就要 80，不能被拉回 160。
#if UI_BOOST_ENABLE
  if(netBusy && !sleepOn() && (int32_t)(cpuUiBoostUntil - millis()) > 0 && want < 160)
    want = 160;
#endif
  // g70：撤掉 g64 的「搜索页恒 240」。g69 日志已证卡顿真因是每 60 秒一次
  // 800ms 主循环堵死（240MHz 下照卡），与频率无关，恒 240 只是白费电。
  // 改成交互窗口：转动/点击给 3 秒 boost，窗口内 240MHz（转动帧 ~160ms），
  // 窗口过后交给空闲判据回 80MHz。
  if(searchUi && (int32_t)(cpuUiBoostUntil - millis()) > 0) want = 240;
  // R488: 升档立即（want 高于当前频率时绕过冷却）；只有降档才受 2 秒冷却约束。
  const uint32_t curFreqNow = getCpuFrequencyMhz();
  const bool isUpStep = (want > curFreqNow);
  if(!isUpStep && (uint32_t)(millis() - cpuCoolUntil) < 2000)
    want = getCpuFrequencyMhz();     // 降档冷却期锁住真实频率
  const uint32_t nowFreq = getCpuFrequencyMhz();
  if(nowFreq != want)
  {
    setCpuFrequencyMhz(want);
    cpuCoolUntil = millis();
    sysLog("cpu", "网络播放变频 %u→%u MHz (state %d)",
           (unsigned)nowFreq, (unsigned)want, st);
  }
  } // R640/R657: 非「网播+锁频」才走上面的自动变频判据（收音机态在此恢复 80MHz）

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

  // R683: 停播空闲 60 秒后回收 InBuff(最大4MB)/空闲列表缓存（R683b 阿龙定
  // 为 60s，避免刚停又点播反复重分）；之后每 15 秒复查一次（界面收起后可再
  // 回收对应缓存）。放在主任务 netRadioTick() 里而不是播放器任务里执行：
  // 和界面（列表/搜索/菜单）同一个任务串行，释放列表缓存不会与界面重绘并发。
  // 播放/暂停/电视中不回收。
  {
    // 别处（后台线程）登记的内存吃紧回收请求，在主任务立刻执行。
    if(s_psramReclaimPending.exchange(false)) netPsramTrimIdle();
    static uint32_t idleTrimNext = 0;
    const bool idleNow = (netRadioState() == NETRADIO_IDLE) &&
                         !audio.isRunning() && !tvAudioActive.load();
    if(!idleNow) idleTrimNext = 0;
    else if(idleTrimNext == 0) idleTrimNext = millis() + 60000;
    else if((int32_t)(millis() - idleTrimNext) >= 0)
    {
      idleTrimNext = millis() + 15000;
      // g69：手上还在转/点就不回收——回收一次 800~900ms（设备日志），正好把
      // 「静置后转一下」那一下吃掉。等输入停 3 秒（且界面不忙）再收。
      if(netUiIdleMs() >= 3000) netPsramTrimIdle();
    }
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
// with the full 6000-station playlist.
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

// R364: 播放抢占信号。比 netRadioState() 更早、更全——
// 点播后 netRadioPlayUrl() 会先置 fileRequest/playRequest，状态机要下一轮
// tick 才切 CONNECTING。后台 RSS 下载在循环里查这个，一旦用户点播立即让出
// 3MB body，避免和播放的 LaneStream 槽 + 解码器缓冲挤爆 PSRAM。
void netRadioSetNextPreparing(bool on)
{
  g_nextEpisodePreparing.store(on);
  if(on) g_nextPrepareAt = millis();
}

bool netRadioPlayPending()
{
  // R491: 切集清堆窗口也算「播放占用」，后台 RSS 计数探测必须让路。
  // R497: 窗口 60 秒→5 分钟，与准备状态机兜底 5 分钟对齐——原来 R493 等堆
  // 一放弃，探测窗口也同刻失效，探测立刻扑上来抢堆。起播后 1509 行会清标志，
  // 不会永久饿死探测。
  if(g_nextEpisodePreparing.load() &&
     (uint32_t)(millis() - g_nextPrepareAt) < 300000u) return true;
  return (playerState != NETRADIO_IDLE) ||
         playRequest.load() >= 0 ||
         fileRequest.load() != 0 ||
         stopRequest.load() != 0;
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

  // R647 审查修复（L13）：补齐换台起播门槛（R568 口径统一漏网——
  // netRadioPlay/netRadioPlayUrl/EOF 切集都有，唯独本入口漏了）。逻辑与
  // netRadioPlay 完全同款：未播时才判（正在播时旧流缓冲还占着，量出来必然
  // 偏小）；先降并发释放连接堆再复量，仍不够才安排重启自愈。
  const bool busyT = (playerState != NETRADIO_IDLE);
  if(!busyT && ESP.getMaxAllocHeap() < NET_PLAY_MIN_HEAP)
  {
    // R460: 先降并发释放连接堆，再复量；够则继续换台，不重启。
    int freed = NetDirect::trimAudioLanesForMemory();
    if(freed) sysLog("net", "R460 换台门槛 已降并发释放%d条连接", freed);
    vTaskDelay(2);   // 让 Idle 回收被删连接的 TCB/栈
    if(ESP.getMaxAllocHeap() >= NET_PLAY_MIN_HEAP)
    {
      sysLog("net", "R460 换台门槛 降档后堆恢复 继续换台");
      // 落到下方正常换台流程
    }
    else
    {
      // R228：降档+回收后仍不够，才安排重启自愈（最后兕底）。
      statusShow(stations[idx].name, "内存不足，正在重启整理…", 5000);
      sysLog("net", "换台门槛拒绝 降档后堆仍碎片 安排2秒后重启自愈");
      netRadioRequestReboot(2000);
      return;
    }
  }

  // Immediate feedback; the player task reports success (marker) or failure.
  statusShow(stations[idx].name, "连接中...", 3000);
  subsonicResetPlaying();
  resumeSeek = 0;        // a station has no file position
  g_memSeekPos = 0;      // R449: 电台无记忆播放，清残留防误注入电台流
  podReconNextAt = 0;    // R536: 切台作废上一首的冷却重连预约
  podReconRound = 0;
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
  // R568(2026-12-11)：换台门槛 24KB→6KB，与全局起播门槛 NET_PLAY_MIN_HEAP 统一。
  // 24KB 是 R460(12-08) 遗留值：那时 TLS 连接往内部堆放缓冲，需要 24KB 连续块；
  // R505 已把 TLS 16KB 记录缓冲移到 PSRAM、全局起播门槛降到 6KB，唯独这里漏改。
  // 现场：播 234s 后空闲 24KB 但最大连续块仅 13KB，够起播(6KB)却被此处 24KB
  // 挡住 → 降档仍不够 → 误触发重启自愈。改 6KB 后与 fileRequest/EOF/自愈口径一致。
  if(!busy && ESP.getMaxAllocHeap() < NET_PLAY_MIN_HEAP)
  {
    // R460: 先降并发释放连接堆，再复量；够则继续换台，不重启。
    int freed = NetDirect::trimAudioLanesForMemory();
    if(freed) sysLog("net", "R460 换台门槛 已降并发释放%d条连接", freed);
    vTaskDelay(2);   // 让 Idle 回收被删连接的 TCB/栈
    if(ESP.getMaxAllocHeap() >= NET_PLAY_MIN_HEAP)
    {
      sysLog("net", "R460 换台门槛 降档后堆恢复 继续换台");
      // 落到下方正常换台流程
    }
    else
    {
      // R228：降档+回收后仍不够，才安排重启自愈（最后兜底）。
      statusShow(stations[idx].name, "内存不足，正在重启整理…", 5000);
      sysLog("net", "换台门槛拒绝 降档后堆仍碎片 安排2秒后重启自愈");
      netRadioRequestReboot(2000);
      return;
    }
  }

  if(busy)
    stopRequest = true;             // switch away from the current stream
  statusShow(stations[idx].name, "连接中...", 3000);
  subsonicResetPlaying();
  resumeSeek = 0;                   // a station has no file position
  g_memSeekPos = 0;                 // R449: 电台无记忆播放，清残留防误注入电台流
  podReconNextAt = 0;               // R536: 切台作废上一首的冷却重连预约
  podReconRound = 0;
  playRequest = idx;
}

void netRadioStop()
{
  netPaused = false;
  appliedPause = false;
  stopRequest = true;
  g_autoReconnectByte = 0;   // R377: 停播作废未消费的续播标记，防止下次误续播
  g_autoReconnectSrc = 0;
  g_memSeekPos = 0;          // R449: 停播作废未消费的记忆播放注入
  podReconNextAt = 0;        // R457: 取消播客冷却重连预约，停播后不再自动重连
  podReconRound = 0;
}

// g9（阿龙 2026-12-19）：网络电台「播放中点一下就停止」的立即停止入口。
// netRadioStop() 只是向任务发停止请求；这里再加一次外部堆回收（浏览任务栈 +
// 列表/缓冲缓存），做到「杀后台 + 清缓存」一步到位。光标/界面一概不动——
// 停止后看起来就像暂停了一样。
void netRadioStopNow()
{
  netRadioStop();
  netShareTrimMemory(true);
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
  if(!tvDelayBuf) tvDelayBuf = (uint8_t*)htMalloc(HT_AUDIO_DELAY, TV_DELAY_CAP,
                                                  MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if(!tvDelayBuf) return audio.feedExternalMP3(data, len);             // PSRAM 不足降级
  if(len > TV_DELAY_CAP) return audio.feedExternalMP3(data, len);      // 异常大块直喂
  // R750：块元数据 c.len 是 uint16_t，64KB~1MB 的块若进队列会被静默截断，
  // tvDelayBytes 记全量而 tvDelayDropOldest 减的是截断值 → 记账失真、空间
  // 检查下溢后 memcpy 可能踩到仍在途的块。超 65535 的块同样直喂，不做延迟。
  if(len > 65535) return audio.feedExternalMP3(data, len);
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
  // R683: 退出电视立即归还 1MB 音频延迟环（原实现只是清队列，1MB 永远常驻）。
  if(tvDelayBuf) { htFree(tvDelayBuf); tvDelayBuf = nullptr; }
}

// R683: 外部堆按需回收——把"停播空闲且可重建"的缓存归还给系统。
// 任何正在播放/暂停（m_f_running 或非 IDLE）/电视中都不动，避免打断播放；
// 界面正开着的列表缓存也不动（否则下一帧刷新又要从 flash/网络重载）。
// 返回回收后的空闲 PSRAM 字节数。只在本文件实现，Qtfm/Podcast/NetTV 在
// 分配吃紧时先调它再重新做预算判断。
static void tvAudioDelayFree()
{
  if(tvDelayBuf) { htFree(tvDelayBuf); tvDelayBuf = nullptr; }
  tvAudioDelayClear();
}

size_t netPsramReclaim()
{
  if(s_psramMainTask && xTaskGetCurrentTaskHandle() != s_psramMainTask)
  {
    s_psramReclaimPending.store(true);
    return psramFreeBytes();
  }
  if(playerState != NETRADIO_IDLE || audio.isRunning() || tvAudioActive.load())
    return psramFreeBytes();

  audio.releaseInBuff();
  if(tvDelayBuf) tvAudioDelayFree();
  // g85：蜻蜓台表（1065 台，约 336KB）改成常驻外部堆——阿龙要求。
  // 之前空闲就 qtfmRelease()，下次用到 ensureLoaded() 要重解析 /qtfm.txt，
  // 实测 240MHz 下 750ms、80MHz 下 2.2s（静置后第一下转动/亮屏首帧卡顿的
  // 根因）。PSRAM 常态空闲 7MB 以上，为省这 336KB 反复重解析不划算。
  if(!menuPodcastEpisodesOpen()) podcastReleaseItems();
  if(!menuSubsonicPaneOpen()) subsonicReleaseTables();
  if(!menuSearchPaneOpen()) menuReleaseSearchCache();
  return psramFreeBytes();
}

void netPsramTrimIdle()
{
  if(playerState != NETRADIO_IDLE || audio.isRunning() || tvAudioActive.load()) return;
  const uint32_t t0 = millis();                    // g69：回收耗时取证
  const size_t before = psramFreeBytes();
  const size_t after = netPsramReclaim();
  const uint32_t dt = millis() - t0;
  // g69：原来只在回收出空间时打日志，看不出「卡多久」。实测这次回收 800~900ms，
  // 正是编码器「静置后转一下不动」的元凶，故耗时>150ms 也打一行。
  if(after > before || dt >= 150)
    sysLog("mem", "空闲回收 %ums PSRAM +%uKB 现空闲%uKB", (unsigned)dt,
           (unsigned)((after > before ? after - before : 0) / 1024),
           (unsigned)(after / 1024));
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
  // R450: 只有点播文件才读断点；直播(NONE/QTMFM)即使 URL 曾被误记也不跳。
  resumeSeek = resumeOwnerEligible(owner) ? resumeLookup(resumeHash(path)) : 0;
  g_memSeekPos = 0;   // 新请求先清旧残留，连接循环里再按 resumeSeek 重装
  podReconNextAt = 0; // R536: Samba 新点播作废旧流的冷却重连预约
  podReconRound = 0;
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
  // R377: 新的点播请求来了，作废上一条流可能残留的续播标记（库内部重连
  // 不经过这里，不会被误清）。
  g_autoReconnectByte = 0;
  g_autoReconnectSrc = 0;
  podReconNextAt = 0;        // R457: 新点播作废旧播客的冷却重连预约
  podReconRound = 0;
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
  // 播客切集准备窗口与普通起播同为起播门槛（R717 起 10KB）；保留分支只为标识「下一集准备窗口」。
  const bool nextPrep = (owner == NETRADIO_OWNER_PODCAST && netRadioNextPreparing());
  const uint32_t need = nextPrep ? NET_NEXT_MIN_HEAP : NET_PLAY_MIN_HEAP;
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
      // R460: 最后兜底前再降一次并发释放连接堆（IDLE 时通常已无 LaneStream，
      // 但若上一首刚停、连接对象还没被 Audio 层回收，这里仍能救回来）。
      int freed = NetDirect::trimAudioLanesForMemory();
      if(freed) sysLog("net", "R460 IDLE门槛 已降并发释放%d条连接", freed);
      if(freed)
      {
        vTaskDelay(2);
        if(ESP.getMaxAllocHeap() >= need)
        {
          sysLog("net", "R460 IDLE门槛 降档后堆恢复 继续起播 %s", label);
          // 落到下方正常起播流程
        }
        else
        {
          statusShow(label, "内存不足，正在重启整理…", 5000);
          sysLog("net", "IDLE门槛拒绝 降档后堆仍碎片 安排2秒后重启自愈");
          netRadioRequestReboot(2000);
          return;
        }
      }
      else
      {
        // R228：已无并发连接可降仍凑不出起播门槛 = 真的严重碎片，兜底重启。
        statusShow(label, "内存不足，正在重启整理…", 5000);
        sysLog("net", "IDLE门槛拒绝 堆碎片 安排2秒后重启自愈");
        netRadioRequestReboot(2000);
        return;
      }
    }
    if(remeasured)
      sysLog("net", "R236 清旧集后堆恢复 %u→%uKB 继续缓存下一集 %s",
             (unsigned)(maxAllocFirst / 1024), (unsigned)(maxAlloc / 1024),
             label ? label : "");
  }
  // R325: anchor.fm 的跟踪地址形如
  // https://anchor.fm/s/<id>/podcast/play/<n>/https%3A%2F%2F<真实地址>
  // 播放器拿到它会得到 301（大小未知/下一集连接超时），这里直接把末尾
  // URL 编码的真实地址解出来，绕开跳转。
  {
    const char *p = strstr(url, "/play/");
    const char *tail = p ? strchr(p + 6, '/') : nullptr;
    if (false && tail && (strncasecmp(tail + 1, "http", 4) == 0 ||
                 strncasecmp(tail + 1, "http%3A", 7) == 0)) {
      char out[NETRADIO_URL_LEN];
      size_t o = 0;
      for (const char *s = tail + 1; *s && o + 1 < sizeof(out); s++) {
        if (*s == '%' && s[1] && s[2]) {
          auto hv = [](char c) {
            if (c >= '0' && c <= '9') return c - '0';
            c |= 32;
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            return -1;
          };
          const int h = hv(s[1]), l = hv(s[2]);
          if (h >= 0 && l >= 0) { out[o++] = (char)((h << 4) | l); s += 2; continue; }
        }
        out[o++] = *s;
      }
      out[o] = 0;
      if (strncasecmp(out, "http", 4) == 0) {
        strlcpy(playUrl, out, sizeof(playUrl));
        sysLog("net", "R325 anchor 跳转已解开 -> %.60s", playUrl);
      } else {
        strlcpy(playUrl, url, sizeof(playUrl));
      }
    } else {
      strlcpy(playUrl, url, sizeof(playUrl));
    }
  }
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
  // R450: 只有播客/网盘/Subsonic 这类点播才读断点；网络收音机、网络电视
  // (owner=NONE)与蜻蜓FM(QTMFM)是直播，一律从头播、不吃上次位置。
  resumeSeek = resumeOwnerEligible(owner) ? resumeLookup(resumeHash(url)) : 0;
  g_memSeekPos = 0;   // 新请求先清旧残留，连接循环里再按 resumeSeek 重装
  statusShow(label, "连接中...", 3000);
  fileReqAt = millis();
  fileRequest = 2;
}

const char *netRadioFileLabel()
{
  return(playerState == NETRADIO_IDLE ? "" : fileLabel);
}

// R687: 给 web 控制状态行提供当前播放码率(getBitRate, bps)与解码格式名
// (getCodecname: WAV/MP3/AAC/M4A/FLAC/OPUS/VORBIS/OGG)。空闲时返回 0/""。
uint32_t netRadioAudioBitrate()
{
  return(playerState == NETRADIO_IDLE ? 0 : audio.getBitRate());
}

const char *netRadioAudioFormat()
{
  if(playerState == NETRADIO_IDLE) return("");
  const char *n = audio.getCodecname();
  if(!n || !*n || !strcmp(n, "unknown")) return("");
  return(n);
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
  // R448: 重连那一瞬 setDefaults 会把库的播放时钟清 0，画面显示 0:00 看着像
  // 从头播。仅在「本来就在播文件、只是这一刻库值被清零」时用缓存兜底
  // （缓存只在新歌起播时清零，重连不清）；保留原来的状态门控，连接中/暂停/
  // 电台直播等照旧返回 0，不破坏「缓冲中」等 UI 判断。
  if(playerState != NETRADIO_PLAYING) return 0;
  const uint32_t cur = audio.getAudioCurrentTime();
  // R487: 库内 Range 续播后库时钟从 2 重新数，但它只是「续播点之后的秒数」。
  // 若已记下续播偏移且库时钟明显还没追上（刚归零），返回 偏移+库时钟，
  // 显示就从 2290 秒接续而非归零。库时钟自然涨过偏移后（极端长续播）不再重复加。
  if(cur > 0)
  {
    if(resumeTimeOffset > 0 && cur < resumeTimeOffset)
      return resumeTimeOffset + cur;
    return cur;
  }
  if(resumeTimeOffset > 0) return resumeTimeOffset;   // 库归零那一瞬也用偏移顶住
  if(fileActive && midFailCurCache > 0) return midFailCurCache;
  return 0;
}

uint32_t netRadioDuration()
{
  // R448: 同 netRadioElapsed，重连时时长被清 0 会显示 --:--，用缓存兜底。
  // 保留 fileActive 门控：电台/非文件仍返回 0（直播无总时长）。
  if(!fileActive) return 0;
  const uint32_t dur = audio.getAudioFileDuration();
  if(dur > 0) return dur;
  if(midFailDurCache > 0) return midFailDurCache;
  return 0;
}

uint32_t netRadioBitRate()
{
  return(playerState == NETRADIO_PLAYING ? audio.getBitRate() : 0);
}

// R370: Audio 输入缓冲水位百分比 0~100，供 NetDirect 并发流判「网络供给够不够」。
// 与变频逻辑（本文件 cpuWanted 那段）同源：filled/total。audio 由播放任务持有，
// 这里只读 32 位计数器，与 netRadioBitRate 一样从 UI 任务读是安全的。
uint32_t netRadioFillPct()
{
  if(!audio.isRunning()) return 0;
  const uint32_t total = audio.getInBufferSize();
  if(!total) return 0;
  const uint32_t filled = audio.inBufferFilledNonBlocking();
  return (uint32_t)(((uint64_t)filled * 100) / total);
}

// R432：VU 表响度 0~255，UI 律动条读它决定从中间往外扩几格。原子读，任意任务安全。
uint8_t netRadioVuLevel()
{
  return netVuLevel.load();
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
  // R495: 新一集重新计数，避免上一集残留的重试次数让这集过早重启。
  nextRetryAt = 0;
  nextRetryCnt = 0;
  // R497: 切下一集时重新刷新挡探测窗口——原来只有 HE-AAC 结尾那一处置
  // preparing，netRadioNextPrepareBegin 只置 nextPrepStage，窗口按旧时间戳
  // 可能已到期，探测立刻扑上来抢堆。这里重刷一次，保证整个切集窗口都挡住。
  netRadioSetNextPreparing(true);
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

// g18：Radio Browser API 搜索（网络档）——占位 stub：标记搜索结束。
// 完整 HTTPS 任务（WiFiClientSecure + JSON 解析 + 结果显示）下一批实现。
// g49：Radio Browser API 真搜索——已上屏汉字当关键词，HTTPS 搜全球电台。
#include <WiFiClientSecure.h>
#include <Preferences.h>   // g99：NVS 存「上次成功的电台库 IP」
#include <ArduinoJson.h>

extern char g_netCommitted[24];   // Menu.cpp 的 searchCommitted（汉字关键词）
static const char *searchCommittedForNet() { return(g_netCommitted); }

NetSearchHit *netSearchHits = nullptr;   // Menu.cpp 绘制/点击共用
int netSearchResultCount = 0;
char netSearchStatus[48] = "";   // g94：网搜状态文案——搜索页 0 结果时区分「没有」与「连不上」
bool netSearchDone = false;     // g95：网搜是否走完（镜像有响应含 0 结果=完成；连不上/WiFi未连/无关键词=未完成）

// g97：radio-browser JSON 解析（镜像循环与按 IP 直连兜底共用）。
// 返回 -1=解析/分配失败（调用方继续试下一个）；0=API 明确无匹配（结束）；
// >0=命中条数（结束）。
static int netSearchParse(const char *payload, const char *src)
{
  JsonDocument doc;
  if(deserializeJson(doc, payload))
  {
    sysLog("net", "g96 [%s] json err", src);
    return(-1);
  }
  // g90：API 返回顶层数组——原来按 doc["stations"] 取（对象写法）永远空。
  JsonArray arr = doc.as<JsonArray>();
  if(arr.size() == 0)
  {
    sysLog("net", "g96 [%s] no result", src);
    strlcpy(netSearchStatus, "电台库没有此台", sizeof(netSearchStatus));   // g94：连上了、API 明确无匹配
    netSearchDone = true;   // g95：搜完了，0 结果也是完成
    return(0);
  }
  if(!netSearchHits) netSearchHits = (NetSearchHit *)ps_malloc(
      50 * sizeof(NetSearchHit));
  if(!netSearchHits) { sysLog("net", "g96 分配失败"); return(-1); }
  int n = 0;
  for(JsonObject obj : arr)
  {
    const char *nm = obj["name"] | "";
    const char *url = obj["url_resolved"] | "";
    if(!*nm || !*url || n >= 50) continue;
    snprintf(netSearchHits[n].name, sizeof(netSearchHits[n].name), "%s", nm);
    snprintf(netSearchHits[n].url, sizeof(netSearchHits[n].url), "%s", url);
    n++;
  }
  netSearchResultCount = n;
  snprintf(netSearchStatus, sizeof(netSearchStatus), "全球电台库 %d 台", n);   // g94
  netSearchDone = true;   // g95
  sysLog("net", "g96 网搜[%s] %d条 via %s", g_netCommitted, n, src);
  return(n);
}

// g98：按 IP 直连取数——443 走 TLS 无 SNI（Host 在加密层内），80 走明文。
// 返回 netSearchParse 的结果：-1=失败可继续试，0=无匹配，>0=命中条数。
// 正文缓冲 ps_malloc（PSRAM 外部堆，阿龙 2026-12-20 问确认），上限 128KB，
// 解析完立即 free——内部堆零占用。
static int netSearchIpFetch(const char *ip, int port, bool tls, const char *enc)
{
  sysLog("net", "g97 IP直连兜底 [%s:%d] %s", ip, port,
         tls ? "无SNI+TLS内Host" : "明文Host");
  WiFiClient *cli = nullptr;
  WiFiClientSecure sec;
  WiFiClient plain;
  if(tls)
  {
    sec.setInsecure();
    sec.setTimeout(8000);
    if(!sec.connect(ip, 443))
    {
      sysLog("net", "g97 [%s] 连接失败", ip);
      sec.stop();
      return(-1);
    }
    cli = &sec;
  }
  else
  {
    plain.setTimeout(8000);
    if(!plain.connect(ip, 80))
    {
      sysLog("net", "g97 [%s] 连接失败", ip);
      plain.stop();
      return(-1);
    }
    cli = &plain;
  }
  char req[300];
  snprintf(req, sizeof(req),
           "GET /json/stations/search?name=%s&hidebroken=true&limit=50&order=name&reverse=false HTTP/1.1\r\n"
           "Host: all.api.radio-browser.info\r\n"
           "Connection: close\r\n\r\n", enc);
  cli->print(req);
  // 状态行 → 响应头 → 按 Content-Length 定长读正文。
  String statusLine = cli->readStringUntil('\n');
  statusLine.trim();
  int httpCode = 0;
  if(sscanf(statusLine.c_str(), "HTTP/%*d.%*d %d", &httpCode) != 1)
    httpCode = 0;
  int contentLen = -1;
  while(cli->connected())
  {
    String h = cli->readStringUntil('\n');
    h.trim();
    if(!h.length()) break;   // 空行=头结束
    int cl = 0;
    if(sscanf(h.c_str(), "Content-Length: %d", &cl) == 1 && cl > 0)
      contentLen = cl;
  }
  if(httpCode != 200 || contentLen <= 0 || contentLen > 128 * 1024)
  {
    sysLog("net", "g97 [%s:%d] HTTP %d len %d", ip, port, httpCode, contentLen);
    cli->stop();
    return(-1);
  }
  char *body = (char *)ps_malloc(contentLen + 1);   // 外部堆
  if(!body) { sysLog("net", "g97 分配失败"); cli->stop(); return(-1); }
  int got = 0;
  const unsigned long g97t0 = millis();
  while(got < contentLen && millis() - g97t0 < 15000 && cli->connected())
  {
    const int avail = cli->available();
    if(avail > 0)
    {
      const int n = cli->read((uint8_t *)body + got, contentLen - got);
      if(n > 0) got += n;
    }
    else delay(2);
  }
  cli->stop();
  if(got < contentLen)
  {
    sysLog("net", "g97 [%s:%d] 读不满 %d/%d", ip, port, got, contentLen);
    free(body);
    return(-1);
  }
  body[got] = '\0';
  // g99：连通即学——这条 IP 证明能拿到完整响应，写进 NVS 当「上次成功 IP」；
  // 服务器搬家后只要设备 DNS 能解析出新地址，候选制会自动跟（DNS 候选第一）。
  {
    Preferences prefs;
    prefs.begin("netrb", false);
    if(prefs.getString("lastip", "") != String(ip))
      prefs.putString("lastip", ip);
    prefs.end();
  }
  const int r = netSearchParse(body, ip);
  free(body);   // 用完即还
  return(r);
}

void netSearchApi()
{
  netSearchResultCount = 0;
  netSearchStatus[0] = '\0';   // g94
  netSearchDone = false;       // g95
  const char *kw = (const char *)searchCommittedForNet();
  if(!kw || !*kw)
  {
    sysLog("net", "g90 网搜跳过：无关键词");
    strlcpy(netSearchStatus, "没有关键词", sizeof(netSearchStatus));   // g94
    return;
  }
  if(WiFi.status() != WL_CONNECTED)
  {
    sysLog("net", "g90 网搜跳过：WiFi未连");
    strlcpy(netSearchStatus, "WiFi 未连接", sizeof(netSearchStatus));   // g94
    return;
  }

  // g90：关键词百分号编码——中文直接拼 URL，请求层就会被拒（阿龙报
  // 「转到网络按钮没有显示搜索网络的东西」的两个原因之一）。
  char enc[80];
  int ei = 0;
  for(const unsigned char *p = (const unsigned char *)kw; *p && ei < (int)sizeof(enc) - 4; p++)
  {
    if((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
       (*p >= '0' && *p <= '9') || *p == '-' || *p == '_')
      enc[ei++] = (char)*p;
    else
      ei += snprintf(enc + ei, 4, "%%%02X", *p);
  }
  enc[ei] = '\0';

  // g99：全程 30 秒预算——阿龙「有变化时不要出新问题」：任一条路变成
  // 卡死型故障（连接黑洞/超时等待），整个尝试阶梯（8 次镜像方案 + IP 直连
  // 兜底）最坏能拖好几分钟、屏幕冻在「正在搜索」。到点就停，状态报
  // 「搜索超时」，和「连不上」区分开。
  const unsigned long g99t0 = millis();
  const unsigned long G99_BUDGET = 30000;

  // g96：网搜走直连 GET（自动跟随重定向），与播客 RSS 同一条路。
  // 镜像名单为官方现行分站；同一镜像按 http → https 逐个方案尝试，
  // 失败自动换下一镜像/方案，最后落 g97 的按 IP 直连兜底。
  // g99：整个搜索 30 秒预算，到点即停，屏幕给出明确结论。
static const char *const apiMirrors[] = {
    "all.api.radio-browser.info", "de1.api.radio-browser.info",
    "nl1.api.radio-browser.info", "fi1.api.radio-browser.info"
  };
  const int apiMirrorN = (int)(sizeof(apiMirrors) / sizeof(apiMirrors[0]));
  // g98：每个镜像「http → https」逐个试——站方将来可能强制 https。
static const char *const apiSchemes[] = { "http", "https" };
  bool netHit = false;
  for(int m = 0; m < apiMirrorN && !netHit; m++)
  {
    if(millis() - g99t0 > G99_BUDGET)   // g99：预算到点就停
    {
      sysLog("net", "g99 搜索超时（镜像层 m=%d）", m);
      break;
    }
    const char *host = apiMirrors[m];
    for(int sc = 0; sc < 2 && !netHit; sc++)
    {
      if(millis() - g99t0 > G99_BUDGET)   // g99
      {
        sysLog("net", "g99 搜索超时（方案层 m=%d）", m);
        break;
      }
      char fullUrl[280];
      snprintf(fullUrl, sizeof(fullUrl),
               "%s://%s/json/stations/search?name=%s&hidebroken=true&limit=50&order=name&reverse=false",
               apiSchemes[sc], host, enc);
      HTTPClient http;
      http.setTimeout(8000);
      http.setReuse(false);   // one-shot：keep-alive 会把读循环挂在半开连接上（同播客探测）
      sysLog("net", "g96 [%s] 发请求(%s 直连)", host, apiSchemes[sc]);
      const int httpCode = NetDirect::httpGetDirect(http, fullUrl, false);
      if(httpCode != 200)
      {
        sysLog("net", "g96 [%s] %s HTTP %d", host, apiSchemes[sc], httpCode);
        http.end();
        continue;   // 同镜像换下一个方案
      }
      // ESP32 HTTPClient 无 read()——getString() 收集整个 JSON 再解析。
      const String payload = http.getString();
      http.end();
      if(!payload.length()) { sysLog("net", "g96 [%s] %s empty", host, apiSchemes[sc]); continue; }
      if(netSearchParse(payload.c_str(), host) < 0) continue;   // 解析失败→换方案
      netHit = true;   // 0（无匹配）或 >0（有结果）都收工
    }
  }

  // g97/g98/g99：镜像全没走通时按 IP 直连 443 兜底：TLS 不带 SNI、Host 头
  // 藏在加密层里。ESP32 HTTPClient 禁 addHeader 改 Host（源码明写不许），
  // 所以手写 HTTP 请求；证书不校验（无 SNI 无从域匹配，同播客 RSS 口径）。
  // g99：IP 候选制——① 现场 DNS 解析 all.api（异常保留段 198.18.0.0/15 丢弃）；
  // ② NVS「上次成功 IP」；③ 固件内置 IP（最后的底）。候选去重后逐试，
  // 每候选「443(TLS 无 SNI) → 80(明文)」逐个来。
  String ipCand[4];
  int nCand = 0;
  {
    IPAddress dnsIp;
    if(WiFi.hostByName(apiMirrors[0], dnsIp) == 1 && dnsIp[0] != 0 &&
       !(dnsIp[0] == 198 && (dnsIp[1] == 18 || dnsIp[1] == 19)))   // 假 IP 防护；198.18.0.0/15 为保留段，上半段 198.19.x 也丢
      ipCand[nCand++] = dnsIp.toString();
    Preferences prefs;
    prefs.begin("netrb", true);   // 只读拿上次成功 IP
    String last = prefs.getString("lastip", "");
    prefs.end();
    if(last.length() && (nCand == 0 || last != ipCand[0]))
      ipCand[nCand++] = last;
  }
  static const char *const apiRealIps[] = { "91.98.4.78", "5.222.54.53" };
  for(int b = 0; b < 2 && nCand < 4; b++)
  {
    bool dup = false;
    for(int j = 0; j < nCand; j++)
      if(ipCand[j] == String(apiRealIps[b])) { dup = true; break; }
    if(!dup) ipCand[nCand++] = String(apiRealIps[b]);
  }
  sysLog("net", "g99 兜底候选 %d 个%s", nCand, nCand > 0 ? "" : "（全空）");
  for(int ci = 0; ci < nCand && netSearchResultCount == 0 && !netSearchDone; ci++)
  {
    if(millis() - g99t0 > G99_BUDGET)   // g99：预算到点就停
    {
      sysLog("net", "g99 搜索超时（兜底层 ci=%d/%d）", ci, nCand);
      break;
    }
    // g98：每 IP「443(TLS 无 SNI) → 80(明文)」逐个试。
    if(netSearchIpFetch(ipCand[ci].c_str(), 443, true, enc) < 0 &&
       netSearchResultCount == 0 && !netSearchDone)
      netSearchIpFetch(ipCand[ci].c_str(), 80, false, enc);
  }

  // g94：所有镜像一个都没走通（DNS 异常/HTTP 失败/空响应/JSON 错）→ 状态
  // 写「连不上电台库」，和「没搜到」区分开，屏幕永远有明确结论。
  // g99：预算耗尽报「搜索超时」——哪条路卡死拖满 30 秒，和「连不上」分开。
  if(netSearchResultCount == 0 && !netSearchStatus[0])
  {
    if(millis() - g99t0 >= G99_BUDGET)
      strlcpy(netSearchStatus, "搜索超时", sizeof(netSearchStatus));
    else
      strlcpy(netSearchStatus, "连不上电台库", sizeof(netSearchStatus));
  }
}
