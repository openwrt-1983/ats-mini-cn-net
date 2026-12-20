#ifndef NETRADIO_H
#define NETRADIO_H

#include "Common.h"
#include <FS.h>

// Station playback states
#define NETRADIO_IDLE       0
#define NETRADIO_CONNECTING 1
#define NETRADIO_PLAYING    2

// Playlist lives in LittleFS as "/netradio.txt", one station per line:
//   名称,URL
// See docs/source/netradio.md and the /netradio web page.

#define NETRADIO_PATH      "/netradio.txt"
#define NETRADIO_TEMP_PATH "/netradio.tmp"
// The receiver keeps this many stations in RAM (PSRAM). 20 groups x 300
// stations covers the 6000 ceiling; the web page refuses a longer list
// instead of silently dropping the tail.
// R506: 阿龙要求 20 组 / 每组 300 / 共 6000（原 16/320/5000）。
#define NETRADIO_MAX_STATIONS   6000
#define NETRADIO_MAX_GROUPS       20
#define NETRADIO_MAX_PER_GROUP   300

// R695: 码率显示归一化——菜单属性页/解码信息/Web 状态行共用同一套规则。
// 播放器反推的码率有偏差（实测 320k 电台报 320914bps），裸 (br+500)/1000 会显示 321。
// R696: 阿龙要求把 320 后面到 2400 以上的高码率档也补齐，档位表扩到 3072。
// R697(2026-12-15): 改为「先找距离最近的标准档，再判容差」，不再按表顺序取第一个
//   命中的档，避免高档容差重叠时把 2400 抢成 2304、2000 抢成 1920。
// R698(2026-12-15): 阿龙定稿——补齐 32~6400 全部标准码率档（47 档，最高 6144），
//   容差由 ±5% 收为**以标准档为中心 ±1%**（`best/100`；低档至少 1kbps 兜底，
//   否则 32 的 1% 整数除为 0 会使 32 档失去容差，并非改成固定 ±1kbps）。
//   依据：历史实测反推偏差最大仅 0.3%（320914→321、319/321 为 ±0.312%），
//   1% 已留 3 倍余量；扩到 47 档后 2% 会出现 4 对容差重叠
//   （256/265、512/529、1024/1058、2048/2117），5% 达 24 对，故 1% 唯一无重叠。
//   落在所有档 ±1% 之外的空隙值按原值显示；1~6400 归档覆盖率约 17.6%。
inline uint32_t netRadioDisplayKbps(uint32_t bps)
{
  if(!bps) return 0;
  static const uint32_t stdKbps[] = {
    32, 40, 48, 56, 64, 80, 88, 96, 112, 128, 144, 160,
    176, 192, 224, 256, 265, 320, 353, 384, 448, 512, 529, 576,
    640, 706, 768, 896, 1024, 1058, 1152, 1280, 1411, 1536, 1728, 1920,
    2048, 2117, 2304, 2400, 2560, 2822, 3072, 4234, 4608, 5645, 6144
  };
  const uint32_t kbps = (bps + 500U) / 1000U;   // 先四舍五入到整数 kbps
  uint32_t best = stdKbps[0];
  uint32_t bestDiff = 0xFFFFFFFFU;
  for(uint32_t k : stdKbps)
  {
    const uint32_t diff = (kbps > k) ? kbps - k : k - kbps;
    if(diff < bestDiff) { bestDiff = diff; best = k; }
  }
  const uint32_t tol = (best / 100U > 0U) ? best / 100U : 1U;   // ±1%
  return (bestDiff <= tol) ? best : kbps;
}

bool netRadioInit();               // boot: load the settings, start nothing
void netRadioStart();              // first entry into 网络播放: playlist + task
void netRadioTick();               // apply playlist reload requests (main loop)

// R657: CPU 变频配置（Web 调试页设置，持久化到 /netradio.cfg "cpuck" 行，随备份导出/导入）。
//   mode: 0=内部设定(默认阈值见 CPU_TH_DEFAULT_*) 1=自定义(4 阈值) 80/160/240=锁定该档
//   阈值: t80up=80档升160  t160dn=160档降80  t160up=160档升240  t240dn=240档降160
//   只对网络播放生效；收音机态固定 80 MHz（用户 2026-12-14 确认）。
// 阈值允许范围 5~95（防止设成 0/100 让判据永远不触发）；越界 setter 返回 false。
uint32_t cpuFreqLockGet();           // 兼容接口：返回当前锁定档(0/80/160/240)
void   cpuFreqLockSet(uint32_t mhz); // 兼容接口：只改 mode，不动阈值，立即落盘
void   netRadioCpuConfig(int &mode, int &t80up, int &t160dn, int &t160up, int &t240dn);
bool   netRadioSetCpuConfig(int mode, int t80up, int t160dn, int t160up, int t240dn);
// R714: 内部设定(mode 0)真正在执行的 4 个默认阈值，与 NetRadio.cpp 变频判据
// 读的 CPU_TH_DEFAULT_* 同源。供 Web /debug 页在勾选「内部设定」时把输入框
// 显示成当前执行值（而不是用户保存的自定义值），避免静态文案过时骗人。
void   netRadioCpuDefaults(int &t80up, int &t160dn, int &t160up, int &t240dn);

int  netRadioBlankSeconds();       // 熄屏 timer, 0 = off (5 s steps)
int  netRadioSleepMinutes();       // 休眠 timer, 0 = off (1 or 5..300 min)
bool netRadioSetTimers(int blankSec, int sleepMin);
int  netRadioBrightness();         // 网络播放 panel brightness, 0 = radio's
bool netRadioSetBrightness(int value);
// 主题: border colour of the 网络播放 screens (0 赤 .. 6 紫).
#define NETRADIO_THEME_COUNT 7
int  netRadioTheme();
bool netRadioSetTheme(int idx);
// R359 开机默认启动: 0 = 收音机（出厂默认）, 1 = 网络播放。
// 存在 /netradio.cfg ("boot,n") 与配置文件的 netradio.boot 键，点选立即落盘。
int  netDefaultBoot();
bool netRadioSetDefaultBoot(int mode);
// 音频输出板型：0 = ATS-Mini + MAX98357，1 = 二合一 v2.2（PCM5102+NS4160）。
// 只影响 DAC 供电 / 静音 / 功放使能这些脚，I2S 三根线不变。
#define NETRADIO_BOARD_COUNT 2
int  netRadioBoard();
bool netRadioSetBoard(int idx);
const char *netRadioBoardName(int idx);
// 网页「重启设备」：确认之后安排一次干净重启（先落盘、停音频，再由
// netRadioTick 在主任务里 ESP.restart）。
void netRadioRequestReboot(uint32_t delayMs = 1500);
// 播客 RSS feed, stored in the same "/netradio.cfg" ("pod,<url>").
const char *netRadioPodcastUrl();
bool netRadioSetPodcastUrl(const char *url);
bool netRadioRestoreConfig(int bclk, int lrc, int dout, int vol,
                           int blankSec, int sleepMin);  // import: -1 = keep
// Write pending 网络播放 settings now (deep sleep, config restore).
void netRadioConfigFlush();
// 记忆播放: per-item byte position of 播客 / Samba / WebDAV files, kept in
// "/resume.cfg" so the same item continues where it stopped, also after a
// power cycle. tick() runs from the main loop, flush() before deep sleep.
void netRadioResumeTick();
void netRadioResumeFlush();

int  netRadioCount();
const char *netRadioName(int idx);
const char *netRadioUrl(int idx);   // "" when out of range (最近播放 replays)
int  netRadioState();
// R566（2026-12-11 20:46，阿龙定）：UI 交互预升频。网盘点目录等 CPU 占用不高、
// 判据要到解析/绘制那一拍才升 160（马后炮），故在重操作入口直接请求最低 160MHz
// 一段时间。只提不降，超时自动失效，不碰 R484~R559 任何判据阈值。
void netRadioBoostCpu(uint32_t ms);
// R364: 点播已发出但状态机可能还没切到 CONNECTING（异步）。后台 RSS 下载
// 用它在下载循环里即时判断“播放正在抢占内存”，立刻让出 3MB body。
bool netRadioPlayPending();
// R491: 切集清堆窗口。置位期间算「播放占用」，后台 RSS 计数探测必须让路，
// 否则它会在下一集起播前把刚回收的内部堆又吃光（实测最大连续块 8KB→6KB，
// 起播需 10KB 被 IDLE 门槛拒绝，卡在「准备中」）。下一集真正出声后自动清。
void netRadioSetNextPreparing(bool on);

//
// 电台分组. "/netradio.txt" may carry a "[组名]" line before the stations
// that belong to it; stations without one fall into 未分组. Orders follow the
// file, so the receiver and the web page always agree.
//
#define NETRADIO_GROUP_LEN 24
int  netRadioGroupCount();
const char *netRadioGroupName(int idx);        // "未分组" for the empty group
int  netRadioGroupOfStation(int stationIdx);   // -1 when out of range
int  netRadioGroupStationCount(int idx);
// Absolute station index of the pos-th station inside group idx, -1 if none.
int  netRadioStationInGroup(int groupIdx, int pos);
int  netRadioCurrent();            // playing station index, -1 when idle
uint32_t netRadioStateSerial();    // bumped on every state change (UI refresh)
int  netRadioLastError();          // 0=none 1=connect failed 2=audio init failed
const char *netRadioLastFailName();
void netRadioToggle(int idx);      // start or stop a station
// Start a station explicitly (no stop path): a station already on air is left
// alone, a paused one resumes, anything else is switched over. Used by the
// group list so entering / picking a station always ends in playback.
void netRadioPlay(int idx);
bool netRadioPaused();             // true while playback is paused
bool netRadioTogglePause();        // pause/resume; returns the new paused state
void netRadioStop();
void netRadioStopNow();  // g9: immediate stop + external-heap release (click-while-playing)
void netSearchApi();       // g18: Radio Browser API 搜索（网络档，触发即搜）
void netRadioRequestReload();      // called by the web server after saving

// R191p: 外部喂数据模式（网络电视单连接复用）。NetTV 收到复用流里的 MP3 块后
// 通过这些包装函数喂给音频库共用的 Audio 对象，无需自己持有第二个 Audio。
bool   netRadioBeginExternalMP3();                  // 进入外部 MP3 流播放状态
void   netRadioResetExternalMP3();                  // R191ae: 换台轻量复位（清缓冲+decoder状态，不重建）
size_t netRadioFeedExternalMP3(const uint8_t* data, size_t len, uint32_t dueMs); // R191bb: 带 pts 到期时刻入队
void   netRadioPumpExternalMP3();                  // R191bb: 每 tick 把到期块喂解码器
void   netRadioEndExternalMP3();                    // 结束外部流

// Queue a file request belongs to. A local-protocol queue (Samba/WebDAV folder,
// Subsonic playlist) skips a file that cannot start on its own; 播客 / 电台 use
// NETRADIO_OWNER_NONE and keep the "stay and report" behaviour.
#define NETRADIO_OWNER_NONE     0
#define NETRADIO_OWNER_SHARE    1   // Samba / WebDAV folder queue
#define NETRADIO_OWNER_SUBSONIC 2   // Subsonic playlist
#define NETRADIO_OWNER_PODCAST  3   // 播客 list: own queue, knob skips episodes
#define NETRADIO_OWNER_QTMFM    4   // 蜻蜓FM live stream (no queue)

// Play an arbitrary file: either from an external fs::FS (Samba share via
// SMBFS) or from a password-protected URL (WebDAV). The audio library
// detects the codec from the extension, so every format it supports
// (MP3/AAC/FLAC/OGG/OPUS/WAV/M4A) plays the same way as streams do.
// The label is shown on the desktop status line while playing; size is the
// byte count from the browser (0 = unknown) and only feeds the failure sheet.
// reportFail = false for automatic track changes: a track that cannot start
// then stays silent instead of opening the 播放失败 sheet (only a manual pick
// raises it).
// owner names the queue the track came from: a local-protocol queue skips a
// file that cannot start (and one that never produces a sample within 15 s),
// while 播客 / 电台 (NETRADIO_OWNER_NONE) keep the old "stay and report" rule.
void netRadioPlayFs(fs::FS &fs, const char *path, const char *label,
                    uint32_t size = 0, bool reportFail = true,
                    int owner = NETRADIO_OWNER_NONE);
void netRadioPlayUrl(const char *url, const char *user, const char *pwd,
                     const char *label, uint32_t size = 0,
                     bool reportFail = true, int owner = NETRADIO_OWNER_NONE);
// R191j：网络电视音频置位后，连接失败的重连不再重启 Wi-Fi（视频与音频共用
// 同一条 Wi-Fi，拆它会打断视频收流并导致 LWIP heap 损坏崩溃）。NetTV 进入
// 置 true、退出置 false；普通电台/网盘/播客不受影响。
void netRadioSetTvActive(bool on);
const char *netRadioFileLabel();   // label of the file being played, "" if none
// R687: web 控制状态行显示当前播放码率(bps, 0=未知)与解码格式名(MP3/WAV/M4A/FLAC/...，空=无)。
uint32_t netRadioAudioBitrate();
const char *netRadioAudioFormat();

// 快进快退: ask the player task to jump to an absolute position (seconds) in
// the file on air. Ignored when a station (or nothing) is playing; the seek
// runs on the task that owns the audio object.
void netRadioSeekTo(uint32_t sec);

//
// Playback failure report, used by the 播放失败 sheet: the request that failed
// (name / source / path / size) plus the reason. netRadioFailSerial() is bumped
// on every new failure, so the desktop opens the sheet exactly once.
//
uint32_t netRadioFailSerial();
// R146：后面某次播放真的出声了（连接慢/重试成功），界面据此收起 播放失败 sheet。
// 每次「文件真的开始播放」都会自增。
uint32_t netRadioFailClearSerial();
const char *netRadioFailName();
const char *netRadioFailSource();
const char *netRadioFailPath();
uint32_t netRadioFailSize();
const char *netRadioFailReason();
// Report a file that cannot even be started (unsupported extension) from the
// browser, so it reaches the user through the same sheet.
void netRadioFailFile(const char *name, const char *source, const char *path,
                      uint32_t size, const char *reason);

// Metadata for the now-playing screen (stations and files alike):
// elapsed in seconds, duration in seconds (0 for live streams), bitrate in
// b/s, codec name ("MP3", "AAC", ...), sample rate in Hz and channel count.
uint32_t netRadioElapsed();
uint32_t netRadioDuration();
bool netRadioHadAudio();   // 当前文件已吐出首声（R188F 起播冻结解冻信号；每首新歌复位）
uint32_t netRadioFileSize(); // bytes, 0 when unknown / nothing playing
const char *netRadioFilePath(); // path / URL of the file being played, "" = none
const char *netRadioFileUrl();  // full URL incl. query string, "" for fs files
uint8_t netRadioBitsPerSample();
bool netRadioHeAac();           // current M4A uses HE-AAC (SBR/PS), cannot decode
uint32_t netRadioErrorCount();  // decoder / file failures since power-on
uint32_t netRadioTaskStack();   // audio task stack high-water mark, in BYTES
                                 // (R647 审查修复 L10：ESP-IDF 的 StackType_t 是 uint8_t，
                                 // uxTaskGetStackHighWaterMark 返回的就是字节；原注释写
                                 // "in words" 是误导——按它砍栈会算错 4 倍，R578/R579 曾中招)
uint32_t netRadioBitRate();
uint32_t netRadioFillPct();   // R370: 输入缓冲水位 0~100，供并发流判供给
uint8_t  netRadioVuLevel();   // R432: VU 表响度 0~255，供律动条跟随音量往外扩
const char *netRadioCodecName();
uint32_t netRadioSampleRate();
uint8_t netRadioChannels();
const char *netRadioStreamTitle(); // ICY title of a stream, "" when unknown

// Retries still to come in the current connection attempt (0 = none).
// A station is tried five times, three seconds apart, before it is reported
// as a network error.
int netRadioRetryLeft();

// True once the last station attempt ended in a network error (cleared when
// the next attempt starts); netRadioFailedName() is the station it happened on.
bool netRadioFailed();
const char *netRadioFailedName();

// R240：播客播完上一集、正在清理内存并准备下一集的阶段。UI 在集数行显示
// 「下一集准备中」。0=不在准备；1=准备中（10 秒软等待）；2=超时重试中（到 30 秒）。
// nextItem 是屏幕序号（0 起），供 UI 显示「第 N 集准备中」。
bool  netRadioNextPreparing();
int   netRadioNextPrepareStage();
int   netRadioNextPrepareItem();
void  netRadioNextPrepareBegin(int screenItem);
void  netRadioNextPrepareEnd();

// True once after a file reached its natural end (not a pause or a stop), or
// after the player gave up on one (start failure / 20 s without a sample).
// The caller (NetShare, Subsonic) uses it to advance its own queue, so the
// owner of the finished file is passed in and every other queue ignores it.
bool netRadioTakeTrackEndedFor(int owner);
// True when the track end reported above was a failure, not a natural EOF
// (single-track repeat modes must not restart a file that cannot play).
bool netRadioTrackEndFailed();
// True when the failure above happened before any audio was decoded (connect
// refused, empty file). Such a failure is worth exactly one retry.
bool netRadioTrackEndQuick();
// Queue that owns the current / last file (NETRADIO_OWNER_*), so the knob
// knows which list to step through.
int  netRadioFileOwner();

// I2S pin wiring, persisted in LittleFS ("/netradio.cfg") so the MAX98357A
// can be matched without reflashing: default wiring BCLK=12, LRC=13, DIN=11.
void netRadioPins(int &bclk, int &lrc, int &dout);
bool netRadioSetPins(int bclk, int lrc, int dout); // save + schedule reboot
bool netRadioRebootPending();      // true while waiting to restart

// Network playback volume, independent of the receiver volume knob.
// The audio library spreads its total attenuation (-60 dB .. 0 dB) evenly
// over volume_steps steps, so with NETRADIO_VOL_MAX = 60 every step is
// exactly 1 dB. Persisted in "/netradio.cfg"; applies immediately, no
// restart needed.
#define NETRADIO_VOL_MAX 60
int  netRadioVolume();             // 0..NETRADIO_VOL_MAX, 1 dB per step
void netRadioApplyVolume(int v);   // knob: apply now (含电视外部音频), flash only when done
bool netRadioSetVolume(int v);

// R191ar: 网络电视「偏」——音频偏移，单位 0.1 秒，范围 ±9.0 秒（±90）。
// 正值把外部 MP3 块延后 N×0.1 秒再喂解码器（真实延迟）；负值直播无法提前，
// 只存值供侧栏显示，不改音频时序。不写 Flash。
void netRadioSetAudioOffset(int8_t deci);
int8_t netRadioAudioOffset();

// R683: 外部堆按需回收。播放/暂停/电视中不动；空闲时归还 InBuff、电视延迟环、
// 蜻蜓台表、播客集列表、Subsonic 表、搜索结果等可重建缓存，返回回收后空闲字节。
size_t netPsramReclaim();
void   netPsramTrimIdle();

#endif // NETRADIO_H

// g49：Radio Browser API 全球搜索结果（网络档）——汉字关键词搜全球电台。
struct NetSearchHit { char name[64]; char url[128]; };
extern NetSearchHit *netSearchHits;   // Menu.cpp 定义，NetRadio.cpp 填
extern int netSearchResultCount;
extern char netSearchStatus[48];      // g94：网搜状态文案（没有关键词/WiFi未连/连不上电台库/没有此台/搜到N台），搜索页 0 结果时显示
extern bool netSearchDone;            // g95：网搜是否走完（完成含 0 结果；连不上/WiFi未连=未完成），重搜档状态行用
void netSearchApi();                  // 已上屏汉字 → HTTPS 真搜 Radio Browser
