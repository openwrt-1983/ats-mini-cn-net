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

#include "math.h"
#include "esp_attr.h"   // R496: EXT_RAM_BSS_ATTR 把大缓冲挪到 PSRAM
#include "Common.h"
#include "Themes.h"
#include "Utils.h"
#include "Draw.h"
#include "EIBI.h"
#include "Ota.h"
#include "BleMode.h"
#include "Menu.h"
#include "Memories.h"
#include "Patches.h"
#include "NetDirect.h"
#include "Storage.h"
#include "NetRadio.h"
#include "NetTV.h"
#include "NetShare.h"
#include "Subsonic.h"
#include "Podcast.h"
#include "Qtfm.h"
#include "Recent.h"
#include "Fav.h"
#include "NetConn.h"
#include "Backup.h"
#include "SysLog.h"
#include "Pinyin.h"

#include <WiFi.h>
#include <LittleFS.h>
#include <esp_idf_version.h>
#include <esp_ota_ops.h>
#include <time.h>

//
// Bands Menu
//
// TO CONFIGURE YOUR OWN BAND PLAN:
// Add new bands by inserting new lines in the table below. Remove
// bands by deleting lines. Change bands by editing lines below.
//
// NOTE:
// You have to RESET PREFERENCES after adding or removing lines in this
// table. Turn your receiver on with the encoder push button pressed
// at first time to RESET the preferences.
//

int bandIdx = 0;

// All band frequencies are in Hz.
// Band limits are expanded to align with the nearest tuning scale mark
// Do not forget to update the bands table in the manual.md
Band bands[] =
{
  {"VHF",  FM_BAND_TYPE, FM,  64000000, 108000000, 103900000, 2, 0, 0, 0},
  // All band. LW, MW and SW (from 150kHz to 30MHz)
  {"ALL",  SW_BAND_TYPE, AM,    150000,  30000000,  15000000, 1, 4, 0, 0},
  {"11M",  SW_BAND_TYPE, AM,  25600000,  26100000,  25850000, 1, 4, 0, 0},
  {"13M",  SW_BAND_TYPE, AM,  21500000,  21900000,  21650000, 1, 4, 0, 0},
  {"15M",  SW_BAND_TYPE, AM,  18900000,  19100000,  18950000, 1, 4, 0, 0},
  {"16M",  SW_BAND_TYPE, AM,  17400000,  18100000,  17650000, 1, 4, 0, 0},
  {"19M",  SW_BAND_TYPE, AM,  15100000,  15900000,  15450000, 1, 4, 0, 0},
  {"22M",  SW_BAND_TYPE, AM,  13500000,  13900000,  13650000, 1, 4, 0, 0},
  {"25M",  SW_BAND_TYPE, AM,  11000000,  13000000,  11850000, 1, 4, 0, 0},
  {"31M",  SW_BAND_TYPE, AM,   9000000,  11000000,   9650000, 1, 4, 0, 0},
  {"41M",  SW_BAND_TYPE, AM,   7000000,   9000000,   7300000, 1, 4, 0, 0},
  {"49M",  SW_BAND_TYPE, AM,   5000000,   7000000,   6000000, 1, 4, 0, 0},
  {"60M",  SW_BAND_TYPE, AM,   4000000,   5100000,   4950000, 1, 4, 0, 0},
  {"75M",  SW_BAND_TYPE, AM,   3500000,   4000000,   3950000, 1, 4, 0, 0},
  {"90M",  SW_BAND_TYPE, AM,   3000000,   3500000,   3300000, 1, 4, 0, 0},
//  {"25M",  SW_BAND_TYPE, AM,  11600000,  12100000,  11850000, 1, 4, 0},
//  {"31M",  SW_BAND_TYPE, AM,   9400000,   9900000,   9650000, 1, 4, 0},
//  {"41M",  SW_BAND_TYPE, AM,   7200000,   7500000,   7300000, 1, 4, 0},
//  {"49M",  SW_BAND_TYPE, AM,   5900000,   6200000,   6000000, 1, 4, 0},
//  {"60M",  SW_BAND_TYPE, AM,   4700000,   5100000,   4950000, 1, 4, 0},
//  {"75M",  SW_BAND_TYPE, AM,   3900000,   4000000,   3950000, 1, 4, 0},
//  {"90M",  SW_BAND_TYPE, AM,   3200000,   3400000,   3300000, 1, 4, 0},
  {"MW3",  MW_BAND_TYPE, AM,   1700000,   3500000,   2500000, 1, 4, 0, 0},
  {"MW2",  MW_BAND_TYPE, AM,    495000,   1701000,    783000, 2, 4, 0, 0},
  {"MW1",  MW_BAND_TYPE, AM,    150000,   1800000,    810000, 3, 4, 0, 0},
  {"160M", MW_BAND_TYPE, LSB,   1800000,   2000000,   1900000, 5, 4, 0, 0},
  {"80M",  SW_BAND_TYPE, LSB,   3500000,   4000000,   3800000, 5, 4, 0, 0},
  {"40M",  SW_BAND_TYPE, LSB,   7000000,   7300000,   7150000, 5, 4, 0, 0},
  {"30M",  SW_BAND_TYPE, LSB,  10000000,  10200000,  10125000, 5, 4, 0, 0},
  {"20M",  SW_BAND_TYPE, USB,  14000000,  14400000,  14100000, 5, 4, 0, 0},
  {"17M",  SW_BAND_TYPE, USB,  18000000,  18200000,  18115000, 5, 4, 0, 0},
  {"15M",  SW_BAND_TYPE, USB,  21000000,  21500000,  21225000, 5, 4, 0, 0},
  {"12M",  SW_BAND_TYPE, USB,  24800000,  25000000,  24940000, 5, 4, 0, 0},
  {"10M",  SW_BAND_TYPE, USB,  28000000,  29700000,  28500000, 5, 4, 0, 0},
  // https://www.hfunderground.com/wiki/CB
  // Also see MIN_CB_FREQUENCY and MAX_CB_FREQUENCY
  {"CB",   SW_BAND_TYPE, AM,  25000000,  28000000,  27135000, 0, 4, 0, 0},
};

int getTotalBands() { return(ITEM_COUNT(bands)); }
Band *getCurrentBand() { return(&bands[bandIdx]); }

//
// Main Menu
//

#define MENU_MODE         0
#define MENU_BAND         1
#define MENU_VFO          2
#define MENU_STEP         3
#define MENU_SEEK         4
#define MENU_SCAN         5
#define MENU_FREQENTRY    6
#define MENU_MEMORY       7
#define MENU_HELP         8
#define MENU_SQUELCH      9
#define MENU_BW          10
#define MENU_AGC_ATT     11
#define MENU_AVC         12
#define MENU_SOFTMUTE    13
#define MENU_SETTINGS    14
// 软重启（R151）：原来在「设置」列表最后一项，现在提到主菜单、紧跟设置。
#define MENU_REBOOT      15
// R577: 立即休眠——紧跟「软重启」下面；后面几项顺延，menu[] 数组同序。
#define MENU_SLEEPNOW    16
#define MENU_RADIO       17
#define MENU_NETPLAY     18
// R359: 默认启动（紧跟网络播放下面），原 MENU_VOLUME 18 顺延为 19；R577 再顺延为 19→20。
#define MENU_DEFAULT_BOOT 19
#define MENU_VOLUME      20

int8_t menuIdx = MENU_VOLUME;

static const char *menu[] =
{
  "模式",
  "波段",
  "VFO A/B",
  "步进",
  "搜台",
  "扫频",
  "输入频率",
  "存储电台",
  "存储说明",
  "静噪",
  "带宽",
  "AGC/ATTN",
  "AVC",
  "软静音",
  "设置",
  "软重启",
  "立即休眠",   // R577: MENU_SLEEPNOW，点确认直接深睡（关 CPU，长按唤醒）
  "收音机",
  "网络播放",
  "默认启动",   // R359: MENU_DEFAULT_BOOT，点选弹出「网络播放 / 收音机」
  "音量",
};

// 一级菜单里的「收音机」快捷项：0 = 隐藏（其它项都不动），1 = 显示。
// 以后要恢复，把它改成 1 重新编译即可。
#define RADIO_SHORTCUT_MENU 0

static bool menuHidden(int idx)
{
  return(idx == MENU_RADIO && !RADIO_SHORTCUT_MENU);
}

//
// Settings Menu
//

#define MENU_BRIGHTNESS   0
#define MENU_DATETIME     1
#define MENU_UTCOFFSET    2
#define MENU_SLEEP        3
#define MENU_SLEEPMODE    4
#define MENU_STANDBYTIMER 5
#define MENU_OFFTIMER     6
#define MENU_THEME        7
#define MENU_UI           8
#define MENU_ZOOM         9
// The encoder entry keeps an even index on purpose: if the wrong decoder is
// active a 30-detent encoder steps the list by two, and an even index is still
// reachable so the setting can always be switched back from the device.
#define MENU_ENCODER      10
#define MENU_SCROLL       11
#define MENU_RDS          12
#define MENU_FM_STEREO    13
#define MENU_FM_REGION    14
#define MENU_CALIBRATION  15
#define MENU_BATTERYCAL   16
#define MENU_DSP_PATCHES  17
#define MENU_LOADEIBI     18
#define MENU_EIBI_MANUAL  19
// 在线固件升级菜单项：0 = 屏蔽（不显示、不可选），1 = 恢复显示。
// 只做编译期开关，代码全部保留，改回 1 即可恢复。
#ifndef RADIO_FW_UPDATE_MENU
#define RADIO_FW_UPDATE_MENU 0
#endif
#if RADIO_FW_UPDATE_MENU
#define MENU_UPDATEFW     20
#define MENU_USBMODE      21
#define MENU_TCPMODE      22
#define MENU_BLEMODE      23
#define MENU_WIFIMODE     24
#define MENU_ABOUT        25
#else
#define MENU_USBMODE      20
#define MENU_TCPMODE      21
#define MENU_BLEMODE      22
#define MENU_WIFIMODE     23
#define MENU_ABOUT        24
#endif


static uint8_t updateFwIdx = 0;
static const char *const updateFwActions[] = {"检查", "升级"};

int8_t settingsIdx = MENU_BRIGHTNESS;

static const char *settings[] =
{
  "亮度",
  "日期时间",
  "UTC 时区",
  "休眠定时",
  "休眠方式",
  "定时待机",
  "关机定时",
  "主题",
  "界面布局",
  "放大菜单",
  "编码器",
  "滚动方向",
  "RDS",
  "FM 立体声",
  "FM 地区",
  "校准",
  "电池校准",
  "DSP 补丁",
  "下载 EiBi",
  "手动 EiBi",
#if RADIO_FW_UPDATE_MENU
  "固件升级",
#endif
  "USB 串口",
  "TCP 端口",
  "蓝牙",
  "Wi-Fi",
  "关于",
};

//
// Radio shortcuts under the main-menu 收音机 entry. These reuse the menu items;
// the trailing sentinel shows the 返回 entry (see radioMenuNames below).
//
#define RADIO_MENU_BACK 0xFF
static const uint8_t radioMenuIds[] =
{
  MENU_MODE, MENU_BAND, MENU_VOLUME, MENU_VFO, MENU_STEP, MENU_SEEK, MENU_SCAN,
  MENU_MEMORY, MENU_HELP, MENU_SQUELCH, MENU_BW, MENU_AGC_ATT, MENU_AVC,
  MENU_SOFTMUTE, RADIO_MENU_BACK,
};

static const char *const radioMenuNames[] =
{
  "模式", "波段", "音量", "VFO A/B", "步进", "搜台", "扫频",
  "存储电台", "存储说明", "静噪", "带宽", "AGC/ATTN", "AVC", "软静音", "返回",
};

//
// 网络播放 desktop: a fixed list of sources. Drawn as a dedicated full-screen
// UI from drawScreen(), outside the radio layout and side bar.
//
//   0 最近播放   最近放过的台/文件（进桌面默认停在这一行）
//   1 我的收藏    (placeholder)
//   2 电台搜索    拼音/首字母搜索本站电台列表
//   3 网络收音机  opens the station list overlay
//   4 蜻蜓FM     网台列表（分类 -> 电台），台表缓存在 /qtfm.txt
//   5 播客        RSS feed list
//   6 Samba       7 WebDAV   file browsers
//   8 Subsonic    歌单 -> 曲目 -> 播放
//   9 网络电视    R191: 全屏 MJPEG 电视画面（tools/iptv-stream.sh 推流）
//  10 全球通      R210: 占位菜单（点击弹「全球通 敬请期待」）
//  11 提示        使用说明（和长按菜单里的说明同一张表）
//
// 用户 2026-11-25 定：最近播放排第一行，打开网络播放先看到的就是它。
#define NETPLAY_RECENT_ROW  0
#define NETPLAY_EXTRA_ROW   1          // 我的收藏（占位行，见 netPlayExtras）
#define NETPLAY_EXTRA_COUNT 1
#define NETPLAY_SEARCH_ROW  2
#define NETPLAY_RADIO_ROW   3
#define NETPLAY_QTMFM_ROW   4
#define NETPLAY_PODCAST_ROW 5
#define NETPLAY_SMB_ROW     6
#define NETPLAY_DAV_ROW     7
#define NETPLAY_SUB_ROW     8
#define NETPLAY_TV_ROW      9   // R191: 网络电视（MJPEG 全屏画面）
#define NETPLAY_GLOBAL_ROW  10  // R210: 全球通（占位菜单）
#define NETPLAY_HINT_ROW    11  // R210: 提示顺延一行

static const char *const netPlayExtras[] =
{
  "我的收藏",
};

int8_t radioMenuIdx = 0;
int8_t netPlayDeskIdx = 0;

// Samba/WebDAV file-browser overlay on the 网络播放 desktop (NetShare).
static bool shareUi = false;
// 目录正在后台读取:界面显示「读取中…」,并拒绝进入/返回等会动列表的操作。
static bool shareLoading = false;
// 播客订阅后台拉取的界面状态（R92）。podMode: 0 = 打开订阅, 1 = 重新读当前订阅。
static bool podLoading = false;
static int podMode = 0;
static bool podHadOld = false;
static int shareCursor = 0;

// 网络收音机 station list, drawn in the right pane under the stream details.
static bool stationUi = false;
static int stationCursor = 0;
// Two-level list: 0 = groups, 1 = the stations of stationGroup.
static int stationLevel = 0;
static int stationGroup = 0;

// R191k: 网络电视列表（像网络收音机一样两级：分组 -> 频道），画在右 pane；
// 点频道进入「正在播放」窗口（playerUi），窗口内显示视频。
static bool tvUi = false;
static int tvCursor = 0;
static int tvLevel = 0;      // 0 = 分组, 1 = 该组频道
static int tvGroup = 0;

// Subsonic browser (playlists -> tracks) in the right pane.
static bool subsonicUi = false;
static int subsonicLevel = 0;      // 0 = 歌单, 1 = 曲目
static int subsonicCursor = 0;
static int subsonicPlaylist = -1;  // playlist currently opened
// R647 审查修复（M11）：歌单后台读取的界面状态（与上面播客 podLoading 同款）。
// 点击歌单只登记（subsonicOpenPlaylistStart），DNS+TLS+响应都在后台任务里做，
// netShareLoadingTick() 轮询到结果后再切进曲目列表，主循环绝不同步等网络。
static bool subOpenLoading = false;   // 后台正在读歌单曲目
static int subOpenIdx = -1;            // 正在读取的歌单号（结果就绪时切它）

// 最近播放 (Recent): last 15 items from all network sources, replay by URL.
static bool recentUi = false;
static int recentCursor = 0;
// 我的收藏: /fav.txt 里的条目，桌面预览 + 打开的列表（和最近播放同一套画法）。
static bool favUi = false;
static int favCursor = 0;
// 网络共享的多连接选择（-1 = 没在选）。左侧菜单仍是三行协议不变。
static int ncUiKind = -1;
static int ncCursor = 0;
// R155：从哪个协议的分组点进来的（Samba/WebDAV），用来让文件浏览里的「返回」
// 在根目录时回到分组，而不是直接跳回桌面。进入时记录，回到分组后清 -1。
static int shareConnKind = -1;

// Row colours: unselected entries are yellow, the selected one is the normal
// text colour; the row whose source is streaming turns green and a failed
// radio station turns its row red (see netPlayRowColor).
#define NET_ROW_GREEN 0x07E0
#define NET_ROW_RED   0xF800
// R421: 全站播放/暂停图标统一配色——「在播放」绿、「已暂停」黄，
// 与是否选中/所在列表无关（以前各页不一致：绿/白/高亮文字混用）。
#define NET_ICON_PLAY  0x07E0   // 绿：正在播放
#define NET_ICON_PAUSE 0xFFE0   // 黄：暂停中
#define NET_ICON_STOP  0xF800   // 红：已停止（g106：搜索列表最后起播的台）
// 并发路数数字配色（直连版恒不显示数字，仅保留绘制分支兼容）
#define NET_LANE_DIRECT 0xFFFF   // 白：直连并发数字
#define NET_LANE_TUNNEL 0x07E0   // 保留值（未使用）
// Every prompt / hint text of the 网络播放 screens (transient overlays, the
// "旋转/点击" lines and the sheet footers) is drawn in this green.
#define NET_HINT      NET_ROW_GREEN

// 主题: border colour of the 网络播放 screens, 赤橙黄绿青蓝紫.
static const uint16_t netThemeColor[NETRADIO_THEME_COUNT] =
{
  0xF800, 0xFD20, 0xFFE0, 0x07E0, 0x07FF, 0x001F, 0xF81F,
};
static const char *const netThemeName[NETRADIO_THEME_COUNT] =
{
  "赤", "橙", "黄", "绿", "青", "蓝", "紫",
};

static uint16_t netBorder()
{
  int t = netRadioTheme();
  if(t < 0 || t >= NETRADIO_THEME_COUNT) t = 0;
  return(netThemeColor[t]);
}

static const char *netThemeLabel()
{
  int t = netRadioTheme();
  if(t < 0 || t >= NETRADIO_THEME_COUNT) t = 0;
  return(netThemeName[t]);
}

// Half-brightness theme colour: used for the list scroll-bar track so it
// follows the 主题 instead of staying red.
static uint16_t netBorderDim()
{
  return((uint16_t)((netBorder() >> 1) & 0x7BEF));
}

// Samba/WebDAV now-playing screen (MP3-player style) and its control menu.
static bool playerUi = false;
// R191ar: 电视播放窗左侧栏光标（索引与屏幕从上到下一致）：
// 0=换台 1=音量 2=亮度 3=偏 4=返回 5=主页（R191au 六项，熄屏已删）；
// -1 表示不在侧栏交互（普通音频播放）。tvBarEditing: 选中「换/音量/亮度/偏」后短按
// 进入的编辑态，此时转编码器调数值或换台（数值/代号变绿），再短按退出编辑态。
static int8_t tvBarSel = 0;
static bool tvBarEditing = false;
static bool playerMenuUi = false;
static int playerMenuIdx = 0;
static int playerMenuTop = 0;
static bool playerVolUi = false;   // menu sub-mode: the knob adjusts volume
static uint8_t netBleSel = 0;      // R696: 蓝牙选择框当前项（索引 bleModeDesc[]）
static uint32_t playerMenuAt = 0;  // last menu interaction (auto-close timer)
#define PLAYER_MENU_TIMEOUT 3000     // g4: ms without input before the menu closes (was 5000)
static bool helpUi = false;        // 使用说明 overlay opened from the menu
static uint8_t helpPage = 0;       // 使用说明 page: 0 = 操作, 1 = 网络播放
static bool playerInfoUi = false;  // 文件属性: stays up until the knob is clicked
// 播放页的“上一级”：进播放页时记住当时在哪一层，返回时只退一层（全局规则：
// 所有返回都只回上一级，不能直接跳回网络播放桌面）。
static uint8_t playerBackMask = 0; // bit0 share, bit1 station, bit2 podcast, bit3 subsonic
static void netPlayerEnter();

// R166：播放信息条（编码/码率/信号/音量）只显示在「点了播放的那个列表页」和
// 播放器页：在台表里点台就显示（暂停也照常显示），退回上一级分组就看不见；
// 最近播放、我的收藏同理。这里记下点播来自哪一页、哪个分组（蜻蜓/收音机台表）。
#define STRIP_SRC_NONE        0
#define STRIP_SRC_QT_STATION  1   // 蜻蜓FM 台表
#define STRIP_SRC_RADIO_ST    2   // 网络收音机 台表
#define STRIP_SRC_RECENT      3   // 最近播放
#define STRIP_SRC_FAV         4   // 我的收藏
static uint8_t stripSrc = STRIP_SRC_NONE;
static int stripSrcGroup = -1;
static int fileInfoTop = 0;        // first 文件属性 row on screen (knob scrolls)
static int fileInfoCount = 0;      // rows built by the last draw (scroll limit)
static bool playerSysUi = false;   // 系统信息: live readout, click to close
static int sysInfoTop = 0;         // first 系统信息 row on screen (knob scrolls)
static int sysInfoCount = 0;       // rows built by the last draw
static bool playerLogUi = false;   // 运行日志: error log readout, click to close
static int logTop = 0;             // first log row on screen (knob scrolls)
static bool failInfoUi = false;    // 播放失败 sheet (file details, click to close)
// 快进快退 popup. Opening it snapshots the position; every detent moves the
// target by 5 s (clamped to "duration - 5" ... 0), and a click or 5 s without
// input hands the target to the player task. Stations have no file position,
// so the popup only says that they are not supported.
static bool playerSeekUi = false;
static bool seekUnsupported = false;
static uint32_t seekTarget = 0;    // seconds
static uint32_t seekDuration = 0;  // seconds, snapshot when the popup opened
static uint32_t seekAt = 0;        // last input, for the 5 s auto-apply
static bool seekMoved = false;     // the knob was turned: a seek is worth doing
static char seekNote[40] = "";     // "到最后了" / the unsupported reason
static bool podcastUi = false;     // 播客 list
static int podcastCursor = 0;     // level 1: a row of the episode page
static int podcastLevel = 0;       // 0 = 订阅（分组）, 1 = 节目列表
static int podcastPage = 0;
#define PODCAST_PAGE_SIZE 100

// 蜻蜓FM: level 0 = 下载行 + 分类, level 1 = 该分类的电台。
// qtfmCursor: level 0 -> 0 = 下载行, 1..N = 组; level 1 -> 组内位置。
static bool qtfmUi = false;
static int qtfmLevel = 0;
static int qtfmCursor = 0;
static int qtfmGroup = 0;

// R272: 全球通面板（右半屏）
// globalCursor 0=国内 1=WIFI
static bool globalUi = false;
static int  globalLevel = 0;        // 0=测速面板 2=WIFI 列表页
static int  globalCursor = 0;       // 测速面板顶部按钮：0=国内 1=WIFI
static int  globalWifiCursor = 0;   // WIFI 页光标：0..已存 WiFi 个数-1
static int  globalMs[8] = {-1,-1,-1,-1,-1,-1,-1,-1};  // 测速结果：-1 未测，-2 失败
static int  globalTesting = 0;      // 0=空闲 1=国内测速中
static char globalResult[40] = {};  // 测速结果
static uint32_t globalHoldAt = 0;   // 编码器按住计时：0=未按，else=按住起始时间戳（globalUi 内才计时）

// R-20261202: 播客章节正序/倒序切换。节目页从上往下依次是：
//   第 0 行 = 上一页（继续往上转翻到上一页最后一集）
//   第 1 行 = 排序按钮（仿蜻蜓FM「下载电台列表」整行文字按钮），点一下换序
//   第 2 行起 = 章节，最后一行 = 下一页
// 上一页必须在按钮前面：这样从第一条章节往上转，先到按钮、再到上一页，
// 按钮永远够得着（R207 修正：原先按钮在第 0 行、上一页在第 1 行，
// 从第一条往上转会被翻页逻辑直接跳过按钮，永远选不中）。
// 默认进入时光标落在按钮下方第一条章节，不停在按钮上。
// R208：排序状态按订阅独立保存——按钮只改当前订阅的章节顺序，
// 不影响其他订阅。R234：状态本身挪进播客模块（Podcast.cpp 的 feedDesc[]），
// 菜单按钮和「播完自动切集」共用同一份方向，界面显示与播放顺序不再各算各的。
static bool podcastIsDesc()
{
  return podcastFeedIsDesc(podcastFeedIndex());
}

// Episode rows of one page: 上一页, 排序按钮, the episodes, 下一页.
// Both page rows stay on screen and wrap around, the same way the file browser pages.
static int podcastEpisodeRowCount()
{
  const int total = podcastCount();
  if(total <= 0) return(0);
  int n = total - podcastPage * PODCAST_PAGE_SIZE;
  if(n > PODCAST_PAGE_SIZE) n = PODCAST_PAGE_SIZE;
  return(n > 0 ? n : 0) + 3;
}

// 1 = 上一页, 3 = 排序按钮, 0 = episode (index in *item), 2 = 下一页.
static int podcastEpisodeRowKind(int row, int *item)
{
  const int n = podcastEpisodeRowCount() - 3;
  if(row <= 0) { if(item) *item = -1; return(1); }
  if(row == 1) { if(item) *item = -1; return(3); }
  if(row - 2 < n)
  {
    const int pos = podcastPage * PODCAST_PAGE_SIZE + (row - 2);
    if(item) *item = podcastIsDesc() ? (podcastCount() - 1 - pos) : pos;
    return(0);
  }
  if(item) *item = -1;
  return(2);
}

// Switch episode page; the cursor lands on the first episode. Pages wrap.
static void podcastGotoPage(int page)
{
  const int total = podcastCount();
  const int pages = (total + PODCAST_PAGE_SIZE - 1) / PODCAST_PAGE_SIZE;
  if(pages <= 0)
  {
    podcastPage = 0;
    podcastCursor = 2;
    return;
  }
  if(page < 0) page = pages - 1;
  if(page >= pages) page = 0;
  podcastPage = page;
  podcastCursor = 2;
}

//
// 电台搜索: three focus levels, joined into one loop by the encoder.
//   0 = the 5 px bar on the left (row select)
//   1 = the letter keyboard in the middle
//   2 = the 5 px bar on the right (result list)
// Clockwise (enc > 0) walks the rows UP in level 0, the columns RIGHT in
// level 1 and the result cursor UP in level 2. 三个层各自夹在边界停住，
// 转动永远不跨半屏；进右侧只认「选」键，短按是唯一回流通道。键盘的
// 左右键不受"上/下"规则影响，顺时针仍然是向右。
//
bool searchUi = false;  // g64：导出到 Menu.h——变频判据要读「搜索页打开」
static int  searchRowLevel = 0;
static int  searchRow = 0;          // 0..5, current keyboard row
static int  searchCol = 0;          // 0..4, valid in level 1 only
static int  searchListCursor = 0;   // result cursor; also the virtual cursor
                                    // (0..5) when nothing matches
static int  searchMatchCount = 0;
static int  searchListScroll = 0;   // first result row on screen (0..count-6)
static uint32_t searchEnterMs = 0;  // 按「选」进右侧的时刻，用来吞掉按键误触脉冲
// 搜索结果表：先按台名拼音排好序，再画、再点。以前是"配置文件里的先后
// 顺序"，同一开头的台（厦门…）会散在列表各处。flat = 两源平铺后的序号。
struct SearchHit
{
  uint16_t flat;
  char key[28];      // 台名全拼，只用来排序
};
static SearchHit *searchHits = nullptr;   // PSRAM
static int searchHitCap = 0;
// R683: 外部堆空闲回收用——告诉 NetRadio 这些列表界面是否还开着。
bool menuPodcastEpisodesOpen() { return(podcastUi && podcastLevel == 1); }
bool menuQtfmPaneOpen()        { return(qtfmUi || (netPlayDeskIdx == NETPLAY_QTMFM_ROW)); }
bool menuSubsonicPaneOpen()    { return(subsonicUi); }
bool menuSearchPaneOpen()      { return(searchUi); }
// R683: 搜索结束时归还命中表（两源全量时约 240KB PSRAM），下次搜索重建。
void menuReleaseSearchCache()
{
  if(searchHits) { free(searchHits); searchHits = nullptr; }
  searchHitCap = 0;
  searchMatchCount = 0;
}
// 桌面上「电台搜索」那一行的说明框：
//   searchHelpFocus=false → 光标还在菜单列，转编码器换菜单行；
//   点击一下 → focus=true，光标进入说明框，转编码器在框内上下选；
//   searchHelpSel: -2=还没进过这一行、-1=顶部按钮（进这一行默认就选中）、
//                  0..COUNT-1=说明条目、COUNT=底部按钮。
static bool searchHelpFocus = false;
static int  searchHelpSel = -2;
static char searchQuery[16] = "";   // lower-case pinyin, at most 15 chars
// g16：已上屏的汉字（点候选 1-4 后进这里），搜索按台名包含匹配。
static char searchCommitted[24] = "";
// g16：联想词组（选字上屏后刷新，点数字上屏双字词）。
static char searchAssoc[24] = "";   // g84：4→6 字（18 字节+尾零），支持联想翻页
static uint8_t searchAssocPage = 0;  // g84：联想行分页（与候选行同一套逻辑）
// g18：搜索页三态状态机——按钮行（0本地/1网络/2重搜）/输入/列表。
static uint8_t searchTab = 0;       // 当前高亮按钮
static bool searchListMode = false;  // 列表浏览态（点按钮/搜完进入）
static bool searchSearching = false; // 网络搜索中（显示「搜索中」）
static bool searchDid = false;        // g18：本次有搜索动作（区分没搜过 vs 搜了没结果）
static bool searchResearched = false; // g95：重搜跑过（重搜档显示两行搜索状态）
static int  searchResLocalN = 0;      // g95：重搜时本地命中数（状态行「本地搜索完成 N 台」）
static uint8_t searchCandPage = 0;      // g21：候选分页（0=第一页）
static bool searchEnglishMode = false;  // g39：英文纯字母模式（候选行不显示）
char g_netCommitted[24] = "";          // g49：网络搜索关键词（= searchCommitted）
static bool searchDigitMode = false; // true: 键盘切成 0-9（「数」/「英」切换）

// 桌面「电台搜索」预览窗格里的说明条目：窗格只有 5 行可视，靠转编码器滚动，
// 滚到末尾才出现第二个「点击进入搜索」按钮——等于"说明到底了"的信号，所以
// 说明可以随便加，不会再把字挤出屏幕。每行压到 10 个汉字以内（真机 16 px/字）。
static const char *const searchHelpLines[] =
{
  "左条：转=换行",
  "左条按一下=进本行",
  "键盘：转=换字母",
  "键盘按一下=输入",
  "到最右格再顺转",
  "就进右侧电台框",
  "右条：转=选台",
  "右条按一下=回键盘",
  "按住0.4秒松手",
  "等于按了「选」",
  "删=删掉一个字",
  "数英=切数字键盘",
  "退=离开搜索页",
  "空查询也进得去",
  "右侧只显示台名",
};
#define SEARCH_HELP_COUNT (int)(sizeof(searchHelpLines) / sizeof(searchHelpLines[0]))
#define SEARCH_HELP_ROWS  5
static int netPlayHelpScroll = 0;    // 说明的滚动位置 0..(COUNT-ROWS)

// 电台搜索页硬约束（动这块代码前先逐条核对，对应项目记忆第 90-92 条）：
//   1. 左右彻底不联动：右半屏只显示台名（不画高亮框）；**整行高亮只在
//      光标停在左侧滚动条（level 0）时出现**；按进键盘后整行熄灭、只亮
//      光标那一格的绿框；进右侧后左侧全灭。这是用户 2026-11-25 最终定的
//      口径，别再改成"键盘里也整行亮"或"点击后熄灭"。
//   2. 三层闭环不许改成“右侧自闭环”：右侧滚过最后一条回到左侧最下一
//      行，滚过第一条回到左侧最上一行，否则光标再也回不到左侧。
//   3. 末行按键固定为 z / 删 / 数·英 / 退 / 选；「数」整盘切成 0-9，
//      再点「英」切回字母盘，切换不清空已输入的查询。
//   4. 点击/返回规则：光标在右侧时单击 = 跳回同一行最右一格字母（col 4，离
//      右侧最近）；「返回」手势 = 退一步回到左侧「选」键，不关整页；光标在
//      左侧栏单击 = 进本行最左格（col 0）；光标在左侧时「返回」才离开搜索页。
//      都不播放。搜索页的点击必须在 clickNetPlay 里最先处理
//      （clickNetPlaySearch），不许被播放器设置面板等浮层先吃掉。
//   5. 匹配按台名第一个字的完整拼音前缀比较，台名里的数字也算（958、993…）。
//   6. 顶部只有查询框；说明文字放在结果框上方，与查询框同一水平线。
// 26 lowercase letters, six per row over five rows (the last row also holds
// the backspace and clear keys).  g11: 一行 6 个字母。
static const char *const searchKeys = "abcdefghijklmnopqrstuvwxyz";
#define SEARCH_KEY_LETTERS 26
#define SEARCH_KEY_COLS 6   // g11: 一行 6 个字母
#define SEARCH_KEY_ROWS 6   // g11: 6 列 x 6 行 = 36 格（26 字母+删英退选+底部行←1234→）
#define SEARCH_KEY_W    22   // g11/g14: 6 列一行，键加高拉满（g101 后底边贴屏底 y=169）
#define SEARCH_KEY_STEP 23   // 撤回 g24：恢复 23
#define SEARCH_AREA_W   (SEARCH_KEY_COLS * SEARCH_KEY_STEP)   // 120

// 输入按"第一个字的完整拼音"做前缀匹配：日照… 首字=ri，输入 r / ri 都能
// 命中；日本NHK 首字也是 ri，同样命中。不再用每个字的首字母串，
// 因为那样输入 ri 匹配不到"日本"（首字母串是 rbhk）。扫描和列表绘制共用
// 这一个判断，结果、"共 N 台"、滚动条与光标不会互相打架。
static bool searchNameHit(const char *name, int qlen)
{
  char py[32];
  pinyinFirstName(name, py, sizeof(py));
  if(py[0] && strncmp(py, searchQuery, qlen) == 0) return(true);

  // g45：全拼匹配——输入 rizhao 命中「日照」、zhongguozhisheng 命中「中国之声」
  //（台名全拼前缀）。
  char full[64];
  pinyinOfName(name, full, sizeof(full));
  if(full[0] && strncmp(full, searchQuery, qlen) == 0) return(true);

  // g16：首字母缩写匹配——输入 zgzs / rz 命中「中国之声」/「日照」。
  char heads[32];
  pinyinHeads(name, heads, sizeof(heads));
  if(heads[0] && strncmp(heads, searchQuery, qlen) == 0) return(true);

  // 多音字：主读音没命中时再试一次另一种常见读音，例如「厦」主读音是 sha，
  // 但台名里几乎都读 xia（厦门），输入 xia 也要能搜到。
  char alt[16];
  pinyinFirstAlt(name, alt, sizeof(alt));
  if(alt[0] && strncmp(alt, searchQuery, qlen) == 0) return(true);
  return(false);
}

// 搜索的数据源：网络电台（/netradio.txt）+ 蜻蜓FM（/qtfm.txt）平铺成一个
// 连续序号，0..netRadioCount()-1 是网络电台，后面接蜻蜓FM 的全部台；
// g90：光标在「网络」档时再追加 Radio Browser 网搜结果（netSearchHits）。
static int searchItemCount()
{
  return(netRadioCount() + qtfmCount() +
         (searchTab == 1 ? netSearchResultCount : 0));
}

static const char *searchItemName(int flat)
{
  if(flat < 0) return("");
  const int nr = netRadioCount();
  if(flat < nr) return(netRadioName(flat));
  const int q = flat - nr;
  if(q < qtfmCount()) return(qtfmStationName(q));
  // g90：第三路——网搜结果（只在网络档出现在列表里）。
  const int ns = q - qtfmCount();
  if(searchTab == 1 && ns >= 0 && ns < netSearchResultCount && netSearchHits)
    return(netSearchHits[ns].name);
  return("");
}

static bool searchItemOnAir(int flat);
static int buildStreamText(char *line, size_t len, int maxW, bool forCompare = false);

// g106：最后一次从搜索页起播的台（flat 扁平序号）。播放引擎停止时
// playerStation/fileLabel 全被清掉，停止后无法从引擎反查是哪一台，所以
// 起播时由搜索页自己记下来——停止后据此在该行画红■。播放中别处起了新
// 播放时由 drawSearchListArea 的惰性失效把它作废。
static int searchPlayFlat = -1;

static bool searchItemPlay(int flat)
{
  if(flat < 0) return(false);
  // g9：电台在播时点任何搜索结果 = 立即停止（杀后台、清外部堆），光标界面不动。
  if(netRadioState() != NETRADIO_IDLE) { netRadioStopNow(); return(true); }
  const int nr = netRadioCount();
  if(flat < nr)
  {
    searchPlayFlat = flat;   // g106：记下起播台，停止后该行画红■
    netRadioPlay(flat);
    return(true);
  }
  if(flat - nr < qtfmCount())
  {
    // g20：搜索页点蜻蜓台 = 后台播（不弹播放页，和电台一致，留在搜索页看台名）。
    char url[96];
    snprintf(url, sizeof(url), "http://lhttp.qtfm.cn/live/%lu/64k.mp3",
             (unsigned long)qtfmStationId(flat - nr));
    searchPlayFlat = flat;   // g106
    netRadioPlayUrl(url, nullptr, nullptr, qtfmStationName(flat - nr), 0, false,
                    NETRADIO_OWNER_QTMFM);
    return(true);
  }
  // g90：网搜结果——直接播结果里的流地址。
  const int ns = flat - nr - qtfmCount();
  if(searchTab == 1 && ns >= 0 && ns < netSearchResultCount && netSearchHits)
  {
    searchPlayFlat = flat;   // g106
    netRadioPlayUrl(netSearchHits[ns].url, nullptr, nullptr,
                    netSearchHits[ns].name, 0, false, NETRADIO_OWNER_NONE);
    return(true);
  }
  return(false);
}

// 这一台是不是正在播（列表里据此在台名前画播放图标、台名画绿）。
// g106：三源全认——内置台表按 netRadioCurrent、蜻蜓按 qtfmOnAir、
// 网搜台按「无主(owner=NONE)URL 播放 + 台名对上」。旧版把网搜行的序号
// 错喂给 qtfmOnAir（永远认不出），网搜台从来没画过播放标记。
static bool searchItemOnAir(int flat)
{
  if(flat < 0 || netRadioState() == NETRADIO_IDLE) return(false);
  const int nr = netRadioCount();
  if(flat < nr)
    return(netRadioCurrent() == flat);
  if(flat - nr < qtfmCount())
    return(qtfmOnAir(flat - nr));
  // 网搜台是 URL 直播（playerStation=-1、owner=NONE、label=台名）。
  // netRadioCurrent()<0 排除内置台在播时旧 fileLabel 残留导致的同名误认。
  const int ns = flat - nr - qtfmCount();
  return(netRadioCurrent() < 0 && ns >= 0 && ns < netSearchResultCount &&
         netSearchHits && netRadioFileOwner() == NETRADIO_OWNER_NONE &&
         strcmp(netSearchHits[ns].name, netRadioFileLabel()) == 0);
}

// 排序：台名全拼升序（a→z），拼音一样的按台名再比一次，保证顺序稳定。
static int searchHitCmp(const void *a, const void *b)
{
  const SearchHit *x = (const SearchHit *)a;
  const SearchHit *y = (const SearchHit *)b;
  const int c = strcmp(x->key, y->key);
  if(c) return(c);
  return(strcmp(searchItemName(x->flat), searchItemName(y->flat)));
}

// g18：搜索页是否在列表浏览态（供 ats-mini.ino 释放处理用）。
bool netSearchListActive()
{
  return(searchListMode);
}

// g18：列表态短按「←返回」提示后松手 → 回输入态（键盘）。
void netSearchListBack()
{
  searchListMode = false;
  searchRowLevel = 1;   // 回键盘输入
  searchRow = 0;        // 光标回键盘左上第一格（q）——不回残留位置
  searchCol = 0;
  searchDigitMode = false;
}



// g18：结果框内顶部按钮行「本地」「网络」「重搜」（当前高亮）。
static void drawSearchTabs(int listX, int listY, int listW)
{
  // 三个独立字符串字面量（String() 会读到 \0，连续内存+分隔符会串字重叠）。
  static const char *const tabNames[3] = {"本地", "网络", "重搜"};
  const int n = 3;
  const int bw = (listW - 10) / 3;
  for(int i = 0; i < n; i++)
  {
    const int tx = listX + 5 + i * (bw + 0);
    // g34：高亮只在光标转到按钮行（level 4）时——打字/列表态不高亮任何按钮。
    const bool active = (searchRowLevel == 4) && (searchTab == i);
    spr.fillRoundRect(tx, listY, bw, 16, 2, active ? TH.menu_hl_bg : TH.menu_bg);
    spr.drawRoundRect(tx, listY, bw, 16, 2, active ? NET_HINT : netBorderDim());
    spr.setTextDatum(MC_DATUM);
    spr.setTextColor(active ? TH.text : TH.menu_item, active ? TH.menu_hl_bg : TH.menu_bg);
    spr.drawString(tabNames[i], tx + bw / 2, listY + 8, FONT_SMALL);
  }
}

// g94：网搜「正在搜索」即时上屏。netSearchApi() 是同步阻塞调用（最多
// 3 镜像 × 8s 超时），searchSearching 置位后主循环还没来得及重画就进了
// 阻塞、出来时标志已清——阿龙转到「网络」档看到的是屏幕停上一帧、像
// 没反应（2026-12-20 报「不显示东西」）。发网搜前先把列表区重画成
// 「正在搜索全球电台库」（写明数据源）并整屏 push，阻塞期间屏幕上有
// 明确的搜索提示。
static void drawSearchNetBusy()
{
  const int keyX = 12;
  const int rightX = keyX + SEARCH_AREA_W + 6;
  const int listX = rightX + 5 + 6;
  const int listY = 23;   // g101：随键盘整体下移 5px，底边贴屏底
  const int listW = DISPLAY_WIDTH - listX - 4;
  const int listH = (33 + (SEARCH_KEY_ROWS - 1) * SEARCH_KEY_STEP + SEARCH_KEY_W) - listY;   // g101：键盘底边基准 28→33

  spr.fillRect(listX + 2, listY + 2, listW - 4, listH - 4, TH.menu_bg);
  spr.drawRoundRect(listX, listY, listW, listH, 3, NET_HINT);
  drawSearchTabs(listX, listY + 2, listW);
  spr.setTextDatum(MC_DATUM);
  spr.setTextColor(NET_HINT, TH.menu_bg);
  spr.drawString("正在搜索全球电台库", listX + listW / 2, listY + 34, FONT_SMALL);
  spr.pushSprite(0, 0);
}

static void searchRescan()
{
  searchMatchCount = 0;
  searchListCursor = 0;
  searchListScroll = 0;

  // g16：拼音或已上屏汉字任一为空就不出结果（以前空查询会命中全部电台）。
  const int qlen = (int)strlen(searchQuery);
  if(qlen == 0 && searchCommitted[0] == '\0') return;

  const int total = searchItemCount();
  if(total <= 0) return;

  // 结果表放 PSRAM：上限是两源台数之和，扁平序号用 uint16_t 装得下。
  if(searchHitCap < total)
  {
    if(searchHits)
    {
      free(searchHits);
      searchHits = nullptr;
      searchHitCap = 0;
    }
    searchHits = (SearchHit *)ps_malloc((size_t)total * sizeof(SearchHit));
    if(!searchHits) return;   // 分配不到就先不排序，宁可不显示也不崩
    searchHitCap = total;
  }

  for(int i = 0; i < total; i++)
  {
    const char *name = searchItemName(i);
    if(!name || !name[0]) continue;
    // g16：已上屏汉字 → 台名包含匹配；未上屏 → 拼音前缀匹配（旧逻辑）。
    const int clen = (int)strlen(searchCommitted);
    // g90：网搜结果是「按关键词真搜回来的」，不按名字再筛一遍（英文台名
    //  strstr 匹配不上中文关键词，但那就是这次网搜的合法结果）。
    const bool isNetHit = (i >= netRadioCount() + qtfmCount());
    // g91：网络档只出网搜结果——本地台（netradio+蜻蜓）不再混进来
    //（阿龙：转到网络按钮，本地搜出来的台不要显示）。
    // g94：本地台一律跳过——原两行按 clen/netSearchResultCount 组合条件，
    // 字母查询（clen=0）时本地拼音命中会漏进网络档。
    const int localN = netRadioCount() + qtfmCount();
    if(searchTab == 1 && i < localN) continue;
    bool hit = false;
    // g94：网搜结果是 API 按关键词真搜回来的，不按名字再筛（原来要求
    // clen>0，字母查询时英文台名会被拼音匹配误伤漏掉）。
    if(isNetHit) hit = true;
    else if(clen > 0) hit = (strstr(name, searchCommitted) != nullptr);
    else if(qlen > 0) hit = searchNameHit(name, qlen);
    if(!hit) continue;

    SearchHit &h = searchHits[searchMatchCount];
    h.flat = (uint16_t)i;
    pinyinOfName(name, h.key, sizeof(h.key));

    // 靠异读才命中的台，排序键也用异读开头，否则「厦门」会被排到 sha 那
    // 一段去（它的主读音是 sha）。
    char alt[16];
    pinyinFirstAlt(name, alt, sizeof(alt));
    if(alt[0] && strncmp(alt, searchQuery, qlen) == 0)
    {
      char py[32];
      pinyinFirstName(name, py, sizeof(py));
      if(!(py[0] && strncmp(py, searchQuery, qlen) == 0) &&
         strlen(py) < strlen(h.key))
      {
        char k2[sizeof(h.key)];
        snprintf(k2, sizeof(k2), "%s%s", alt, h.key + strlen(py));
        strncpy(h.key, k2, sizeof(h.key) - 1);
        h.key[sizeof(h.key) - 1] = '\0';
      }
    }
    searchMatchCount++;
  }

  // g18：本次有搜索动作（有查询词）。
  if(qlen > 0 || searchCommitted[0]) searchDid = true;

  if(searchMatchCount > 1)
    qsort(searchHits, (size_t)searchMatchCount, sizeof(SearchHit), searchHitCmp);
}

static void searchReset()
{
  searchRowLevel = 0;
  searchRow = 0;
  searchCol = 0;
  searchListCursor = 0;
  searchMatchCount = 0;
  searchListScroll = 0;
  searchQuery[0] = '\0';
  searchCommitted[0] = '\0';   // g16
  searchAssoc[0] = '\0';      // g16
  searchAssocPage = 0;        // g84
  searchTab = 0;             // g18
  searchListMode = false;
  searchSearching = false;
  searchDid = false;
  searchResearched = false;   // g95
  searchResLocalN = 0;        // g95
  searchCandPage = 0;   // g21
  searchDigitMode = false;
}

static uint8_t holdHintUi = 0;     // centred hold prompt: 0 none, 1 "←返回", 2 "设置"

// 熄屏 / 休眠 timers of the hold menu. 熄屏 blanks the panel and keeps the
// stream running; 休眠 stops the stream and drops the unit into the lowest
// power state (deep sleep, woken by a long knob press).
static uint16_t netBlankSec = 0;   // 熄屏: 0 = off, otherwise 5..90 seconds
static uint32_t netBlankDue = 0;   // millis deadline, restarted by any input
static uint16_t netSleepMin = 0;   // 休眠: 0 = off, otherwise 1..300 minutes
static uint32_t netSleepDue = 0;
static bool netPanelOff = false;   // the 熄屏 timer blanked the panel
static bool netWakeRedraw = false; // panel came back: force one full redraw
// 网络播放's own panel brightness (0 = follow the radio's). It is applied while
// the desktop is up and the radio brightness is restored when leaving, so the
// two sides never share the value.
static uint8_t netBrightness = 0;
static int8_t playerCfgUi = 0;     // 0 none, 1 熄屏, 2 休眠, 3 亮度, 4 循环, 5 主题, 6 板型, 7 WIFI开关, 8 蓝牙选择框
// R360d: 默认启动复用 drawNetValueBox 那个中央小窗口；前向声明供其显示分支使用。
static bool defaultBootAskUi = false;
static bool wifiAutoState = true;  // WIFI 自动巡检开关, 开着时每10秒查连接状态
// Entering 网络播放 from the radio menu waits for the Wi-Fi link: a centred
// prompt is shown until the link is up or five seconds have passed.
static bool enterWaitUi = false;
static uint32_t enterWaitAt = 0;

bool netPlayScreenOff()
{
  return(netPanelOff);
}

// Store whatever the knob edited live (音量 / 亮度 / 熄屏 / 休眠 / 循环) before
// the sheet closes or the panel blanks. Applying per detent and writing once
// here keeps flash wear down without losing the value.
static void netPersistEdit()
{
  if(playerVolUi)
    netRadioSetVolume(netRadioVolume());
  else if(playerCfgUi == 3)
  {
    netRadioSetBrightness(netBrightness);
  }
  else if(playerCfgUi == 1 || playerCfgUi == 2)
  {
    netRadioSetTimers(netBlankSec, netSleepMin);
  }
  else if(playerCfgUi == 4)
    netShareSetLoopMode(netShareLoopMode());
  else if(playerCfgUi == 5)
    netRadioSetTheme(netRadioTheme());   // persist the border colour
  else if(playerCfgUi == 6)
    netRadioSetBoard(netRadioBoard());   // persist the audio output board
  else if(playerCfgUi == 7)
    netWifiSetAuto(wifiAutoState);       // persist WIFI auto-poll toggle
}

static void netPanelSet(bool off)
{
  if(off == netPanelOff) return;
  netPanelOff = off;
  if(off)
  {
    // The 设置 sheet (and the value box it owns) is closed together with the
    // panel. Left open, the knob kept editing it after the wake and only the
    // 5 s idle timeout brought the list back -- the "cannot use the menu for
    // 5 seconds" the listener saw. A wake now lands directly on the list.
    netPersistEdit();       // an edit in progress is stored before it closes
    playerMenuUi = false;
    playerVolUi = false;
    playerCfgUi = 0;
    holdHintUi = 0;
    ledcWrite(PIN_LCD_BL, 0);
    spr.fillSprite(TFT_BLACK);
    spr.pushSprite(0, 0);
    tft.sleep();
  }
  else
  {
    // g59：唤醒帧先升满频再画——熄屏期间 idle 变频把 CPU 压在 80MHz，
    // 唤醒重画（搜索页动态区 ~300ms@240MHz）在 80MHz 下要 ~1s+，而搜索
    // 页 idle 的变频判据不会自动升频，亮屏总要卡一段（阿龙报「搜索页
    // 息屏后亮屏还是要一段时间」）。画完唤醒帧后变频机制下一 tick 自
    // 行调回（播放中按占用率、空闲回 80），不打架。
    setCpuFrequencyMhz(240);
    const uint32_t wakeT0 = millis();          // g69：亮屏分段取证
    tft.wakeup();
    const uint32_t wakeT1 = millis();
    delay(120);   // let the panel stabilize before the backlight returns
    ledcWrite(PIN_LCD_BL, netBrightness ? netBrightness : currentBrt);
    netWakeRedraw = true;   // the sprite was blanked: redraw once
    g_wakeFrameMark = wakeT0;                  // g69：首帧画完时由 Draw 打总耗时
    sysLog("dbg", "亮屏 面板wakeup=%ums 稳定延时=%ums",
           (unsigned)(wakeT1 - wakeT0), (unsigned)(millis() - wakeT1));
    // Count the idle interval again from the wake, not from the blank.
    if(netBlankSec) netBlankDue = millis() + (uint32_t)netBlankSec * 1000UL;
  }
}

// Any knob / click counts as activity: restart the 熄屏 countdown.
// g69：顺手记下时刻——PSRAM 空闲回收一次要 800~900ms（设备日志实测），正好把
// 转动那一下吃掉（阿龙「静置后转一下不动」）。拉取回收前先看这个时刻。
static uint32_t netActMs = 0;
uint32_t netUiIdleMs()
{
  return(netActMs ? (uint32_t)(millis() - netActMs) : 0xFFFFFFFFu);
}
static void netBlankKick()
{
  netActMs = millis();
  // g70：每次转动/点击给 3 秒 UI boost——搜索页窗口内 240MHz 保证转动跟手，
  // 手停下来 3 秒后回 80MHz 省电（撤掉 g64 的恒 240）。
  netRadioBoostCpu(3000);
  if(netBlankSec && !netPanelOff)
    netBlankDue = millis() + (uint32_t)netBlankSec * 1000UL;
}

// Waking the panel on its own, without running any of the click / hold
// actions. The main loop uses it so the gesture that brings a blanked screen
// back never doubles as a command (no 设置 sheet, no step back).
bool netPlayWakePanel()
{
  if(!netPanelOff) return(false);
  netPanelSet(false);
  return(true);
}

bool netPlayerUiActive()
{
  return(playerUi);
}

// 播放失败详情页：静态内容，没有动画，界面循环不该按播放页的 700 ms 节奏重画。
bool netPlayFailSheetActive()
{
  return(failInfoUi);
}

// Browser paging: 100 entries per page, circular. The 上一页 row sits above the
// first file and the 下一页 row below the last one on every page; turning past
// either edge wraps to the other end of the list.
#define SHARE_PAGE_SIZE 100
static int sharePage = 0;

// 网络播放 borrows Wi-Fi without touching the radio's setting: remember what
// the receiver had and put it back when the desktop is left.
static uint8_t netPlaySavedWifiMode = NET_OFF;
static bool netPlayWifiForced = false;

static bool shareAtRoot()
{
  return(netShareCurPath()[0] == '\0' || strcmp(netShareCurPath(), "/") == 0);
}

static int sharePageItems()
{
  const int total = netShareEntryCount();
  const int first = sharePage * SHARE_PAGE_SIZE;
  if(first >= total) return(0);
  const int n = total - first;
  return(n > SHARE_PAGE_SIZE ? SHARE_PAGE_SIZE : n);
}

static bool shareHasPrevPage() { return(sharePage > 0); }

static bool shareHasNextPage()
{
  return((sharePage + 1) * SHARE_PAGE_SIZE < netShareEntryCount());
}

// Rows in the browser: ".." (not at the root), 上一页, this page's files,
// 下一页. Both page rows exist on every page so the list wraps around.
static int shareRowCount()
{
  const int items = sharePageItems();
  if(items <= 0 && netShareEntryCount() <= 0) return(shareAtRoot() ? 0 : 1);
  return((shareAtRoot() ? 0 : 1) + 1 + items + 1);
}

// What a row is: 0 = file/folder (index in *entry), 1 = "..", 2 = 上一页,
// 3 = 下一页.
static int shareRowKind(int row, int *entry)
{
  int r = row;
  if(!shareAtRoot())
  {
    if(r == 0) { if(entry) *entry = -1; return(1); }
    r--;
  }
  if(r == 0) { if(entry) *entry = -1; return(2); }
  r--;
  if(r < sharePageItems())
  {
    if(entry) *entry = sharePage * SHARE_PAGE_SIZE + r;
    return(0);
  }
  if(entry) *entry = -1;
  return(3);
}

// Switch page; the cursor lands on the first file of the new page. Pages wrap:
// one before the first is the last page, one past the last is the first.
static void shareGotoPage(int page)
{
  const int total = netShareEntryCount();
  const int pages = (total + SHARE_PAGE_SIZE - 1) / SHARE_PAGE_SIZE;
  if(pages <= 0)
  {
    sharePage = 0;
    shareCursor = 0;
    return;
  }
  if(page < 0) page = pages - 1;
  if(page >= pages) page = 0;
  sharePage = page;
  shareCursor = (shareAtRoot() ? 0 : 1) + 1;
}

// Last real file row of the current page (the 下一页 row trails it).
static int shareLastFileRow()
{
  const int rows = shareRowCount();
  int row = rows - 1;
  int entry = -1;
  while(row > 0 && shareRowKind(row, &entry) == 3) row--;
  return(row < 0 ? 0 : row);
}

// Transient hint shown in the desktop status bar (set from the main task only).
static char deskHint[64] = "";
static uint32_t deskHintUntil = 0;

static void setDeskHint(const char *text, uint32_t ms)
{
  strlcpy(deskHint, text, sizeof(deskHint));
  deskHintUntil = millis() + ms;
}

static void setDeskHint(const char *text)
{
  setDeskHint(text, 2500);
}

// Queue an async directory change. The worker task owns the shared listing
// while it runs, so the screen only shows 「读取中…」 until the poll in
// netShareLoadingTick() returns. False = worker could not be created, the
// caller falls back to the old blocking open.
static bool shareRequestOpen(const String &path)
{
  shareLoading = true;                 // set first: the worker may start at once
  if(netShareBrowseStart(path.c_str())) return(true);
  shareLoading = false;
  // 后台正在读另一个目录:本次点击直接忽略,绝不从界面任务并发碰 SMB。
  if(netShareBrowseBusy()) return(true);
  return(false);
}

// Total selectable rows: 网络收音机 + 播客 + Samba + WebDAV + Subsonic +
// placeholders + 提示.
static int netPlayDeskCount()
{
  return NETPLAY_HINT_ROW + 1;
}

static int netPlayExtraIndex(int idx)
{
  int rel = idx - NETPLAY_EXTRA_ROW;
  return (rel >= 0 && rel < NETPLAY_EXTRA_COUNT) ? rel : -1;
}

  // Reset every 网络播放 overlay (called when the desktop is left).
void netPlayDesktopReset()
{
  // R144：连接列表也算覆盖层，离开桌面/回主页时必须收起，否则它会一直压在
  // 播放页和桌面概述前面（补 R134 引入的连接选择页）。
  ncUiKind = -1;
  shareConnKind = -1;
  shareUi = false;
  shareLoading = false;   // 离开桌面时放弃挂起的异步读取状态
  podLoading = false;     // 订阅后台拉取的结果不再理会
  // 浏览器关闭后不再需要目录列表和空闲的列目录任务，直接归还内存。
  netShareTrimMemory(false);
  stationUi = false;
  stationLevel = 0;
  stationGroup = 0;
  // R191k: 离开网络播放桌面时停掉电视并收起电视列表。
  if(netTvActive()) netTvExit();
  tvUi = false;
  tvLevel = 0;
  tvGroup = 0;
  subsonicUi = false;
  subsonicLevel = 0;
  subsonicCursor = 0;
  subsonicPlaylist = -1;
  subOpenLoading = false;   // R647（M11）：离开桌面时不再理会后台歌单结果
  playerUi = false;
  sharePage = 0;
  playerMenuUi = false;
  playerVolUi = false;
  playerCfgUi = 0;
  playerInfoUi = false;
  playerSysUi = false;
  playerLogUi = false;
  failInfoUi = false;
  playerSeekUi = false;
  seekMoved = false;
  seekNote[0] = '\0';
  podcastUi = false;
  podcastLevel = 0;
  qtfmUi = false;
  qtfmLevel = 0;
  qtfmCursor = 0;
  qtfmGroup = 0;
  recentUi = false;
  recentCursor = 0;
  favUi = false;
  favCursor = 0;
  searchUi = false;
  searchReset();
  // 「主页」是从设置面板直接回桌面，说明框必须一起收起：否则回到桌面时
  // 「电台搜索」这一行的说明还张着，看着像没离开搜索页，还得再按一次返回。
  searchHelpFocus = false;
  searchHelpSel = -2;
  netPlayHelpScroll = 0;
  helpUi = false;
  holdHintUi = 0;
  playerMenuTop = 0;
  // Both hold-menu timers are stored in /netradio.cfg (and editable from the
  // web page), so every entry restores them and counts from now; a panel
  // blanked by 熄屏 comes back on.
  netBlankSec = (uint16_t)netRadioBlankSeconds();
  netSleepMin = (uint16_t)netRadioSleepMinutes();
  netPanelSet(false);
  netBlankDue = millis() + (uint32_t)netBlankSec * 1000UL;
  netSleepDue = millis() + (uint32_t)netSleepMin * 60000UL;
}

// Entering 网络播放 from the radio menu: start the Wi-Fi connection and hold
// the desktop behind a prompt until the link is up or five seconds pass. If
// Wi-Fi is already switched on the desktop opens straight away, without any
// prompt; the prompt is only for the case where it has to be raised first.
void netPlayEnterStart()
{
  netPlayDesktopReset();
  // The network player (playlist in RAM + audio task) is not started at boot:
  // it comes up here, the first time 网络播放 is opened.
  netRadioStart();
  // The desktop uses its own brightness; 0 in the config means "follow the
  // radio's", so an untouched unit looks exactly like the receiver.
  netBrightness = (uint8_t)netRadioBrightness();
  ledcWrite(PIN_LCD_BL, netBrightness ? netBrightness : currentBrt);
  const bool wifiWasOn = (WiFi.getMode() != WIFI_MODE_NULL);
  // Remember the radio's Wi-Fi choice (关 / AP / 连接 ...) and restore it
  // untouched when 网络播放 is left; the two sides never overwrite each other.
  if(!netPlayWifiForced)
  {
    netPlaySavedWifiMode = wifiModeIdx;
    netPlayWifiForced = true;
  }
  // R502: 恢复「进网络播放主动启动 WiFi」——从收音机主菜单点进网络播放、或开机
  // 默认进网络播放，都是一次明确的「我要用网络」动作，必须把 WiFi 拉起来，
  // 否则网络播放根本放不了（R500 删掉这两行导致点进去 WiFi 起不来）。
  // 这与 R500 不冲突：R500 要的是 PM_WIFI 选「关」后不被巡检/睡眠唤醒偷偷开回来；
  // 进播放是新的主动动作，播放中点「关」依然真关、巡检不掰回（R500 逻辑保留）。
  netWifiSetAuto(true);
  netAutoConnect();
  // 进入网络播放时不再把所有订阅的集数都塞进后台下载队列：那会让 48KB 的探测
  // 任务常驻、并在播放 SMB/网络文件时反复做 TLS 握手，内部堆被压到 20KB 级。
  // 分组列表打开时按“当前可见行”请求数量（drawPodcastFeedList），足够用。
  enterWaitUi = !wifiWasOn && (WiFi.status() != WL_CONNECTED);
  enterWaitAt = millis();
}

//
// FM Region Menu
//
const FMRegion fmRegions[] = {
  // 50uS de-emphasis
  { 0x1, "EU/JP/AU" },
  // 75uS de-emphasis
  { 0x2, "US" },
};

int getTotalFMRegions() { return(ITEM_COUNT(fmRegions)); }

//
// Mode Menu
//

const char *bandModeDesc[] = { "FM", "LSB", "USB", "AM" };

int getTotalModes() { return(ITEM_COUNT(bandModeDesc)); }

//
// FM Stereo Menu
//

uint8_t fmStereoIdx = FM_STEREO_AUTO;
const char *const fmStereoDesc[] = { "自动", "立体声", "单声道" };

int getTotalFMStereoModes() { return(ITEM_COUNT(fmStereoDesc)); }

bool audioClamp = true;

uint8_t dspPatchesIdx = DSP_PATCHES_DEFAULT;

//
// Memory Menu
//

uint8_t memoryIdx = 0;
Memory newMemory;

// 存储电台 view: the popup menu that a 0.3 s hold opens to the right of the box
// and the "save" / "move" sub-modes. The view returns to the menu it was
// entered from after five seconds without any input. (使用说明 is not part of
// this popup any more: it sits in the first-level menu, see MENU_HELP.)
static bool memMenuUi = false;
static int memMenuIdx = 0;
static bool memSaveUi = false;      // 保存当前频率: cursor parked on an empty slot
static bool memMoveUi = false;      // 移动电台: rotating carries the station
static int memMoveFrom = -1;
static bool memConfirmUi = false;   // 删除电台: 确认 / 取消 dialog
static int memConfirmIdx = 1;       // 0 = 确认, 1 = 取消 (default: cancel)
static uint16_t memParentCmd = CMD_MENU;
static uint32_t memActivityAt = 0;
// Menu the 使用说明 page returns to (main menu or the 收音机 shortcut list).
static uint16_t helpParentCmd = CMD_MENU;

static const char *const memMenuItems[] =
{
  "保存当前频率",
  "删除电台",
  "移动电台",
  "关闭菜单",
};
#define MEM_MENU_COUNT ITEM_COUNT(memMenuItems)

//
// RDS Menu
//

uint8_t rdsModeIdx = 0;
const RDSMode rdsMode[] =
{
  { RDS_PS, "PS"},
  { RDS_PS | RDS_CT, "PS+CT" },
  { RDS_PS | RDS_PI, "PS+PI" },
  { RDS_PS | RDS_PI | RDS_CT, "PS+PI+CT" },
  { RDS_PS | RDS_PI | RDS_RT | RDS_PT, "ALL-CT (EU)" },
  { RDS_PS | RDS_PI | RDS_RT | RDS_PT | RDS_RBDS, "ALL-CT (US)" },
  { RDS_PS | RDS_PI | RDS_RT | RDS_PT | RDS_CT, "ALL (EU)" },
  { RDS_PS | RDS_PI | RDS_RT | RDS_PT | RDS_CT | RDS_RBDS, "ALL (US)" },
  { RDS_OFF, "OFF"},
};

uint8_t getRDSMode() { return(rdsMode[rdsModeIdx].mode); }
int getTotalRDSModes() { return(ITEM_COUNT(rdsMode)); }

//
// Sleep Mode Menu
//

uint8_t sleepModeIdx = SLEEP_LOCKED;
const char *const sleepModeDesc[] =
{ "锁定", "CPU 关闭", "CPU 睡眠", "BLE 待机" };

int getTotalSleepModes() { return(ITEM_COUNT(sleepModeDesc)); }

//
// UTC Offset Menu
// https://en.wikipedia.org/wiki/List_of_UTC_offsets
// https://www.timeanddate.com/time/time-zones-interesting.html
//
// UTC+8 is index 28. The default used to be 8 (UTC-5, upstream's zone), which
// made a freshly flashed unit show a clock 13 hours behind Beijing time until
// the zone was picked by hand.
uint8_t utcOffsetIdx = 28;
const UTCOffset utcOffsets[] =
{
  { -12 * 4, "UTC-12" },
  { -11 * 4, "UTC-11" },
  { -10 * 4, "UTC-10" },
  { -9 * 4 - 2, "UTC-9:30" },
  { -9 * 4, "UTC-9" },
  { -8 * 4, "UTC-8" },
  { -7 * 4, "UTC-7" },
  { -6 * 4, "UTC-6" },
  { -5 * 4, "UTC-5" },
  { -4 * 4, "UTC-4" },
  { -3 * 4 - 2, "UTC-3:30" },
  { -3 * 4, "UTC-3" },
  { -2 * 4 - 2, "UTC-2:30" },
  { -2 * 4, "UTC-2" },
  { -1 * 4, "UTC-1" },
  {  0 * 4, "UTC+0" },
  {  1 * 4, "UTC+1" },
  {  2 * 4, "UTC+2" },
  {  3 * 4, "UTC+3" },
  {  3 * 4 + 2, "UTC+3:30" },
  {  4 * 4, "UTC+4" },
  {  4 * 4 + 2, "UTC+4:30" },
  {  5 * 4, "UTC+5" },
  {  5 * 4 + 2, "UTC+5:30" },
  {  5 * 4 + 3, "UTC+5:45" },
  {  6 * 4, "UTC+6" },
  {  6 * 4 + 2, "UTC+6:30" },
  {  7 * 4, "UTC+7" },
  {  8 * 4, "UTC+8" },
  {  8 * 4 + 3, "UTC+8:45" },
  {  9 * 4, "UTC+9" },
  {  9 * 4 + 2, "UTC+9:30" },
  { 10 * 4, "UTC+10" },
  { 10 * 4 + 2, "UTC+10:30" },
  { 11 * 4, "UTC+11" },
  { 12 * 4, "UTC+12" },
  { 12 * 4 + 3, "UTC+12:45" },
  { 13 * 4, "UTC+13" },
  { 13 * 4 + 3, "UTC+13:45" },
  { 14 * 4, "UTC+14" },
};

int8_t getCurrentUTCOffset() { return(utcOffsets[utcOffsetIdx].offset); }
int getTotalUTCOffsets() { return(ITEM_COUNT(utcOffsets)); }

//
// Date/Time Menu
//
enum DateTimeField
{
  DATETIME_YEAR,
  DATETIME_MONTH,
  DATETIME_DAY,
  DATETIME_HOUR,
  DATETIME_MINUTE,
  DATETIME_SECOND,
  DATETIME_FIELD_COUNT,
};

static const uint16_t dateTimeMaxYear = 2105;
static uint8_t dateTimeField;
static uint16_t dateTimeYear;
static uint8_t dateTimeMonth;
static uint8_t dateTimeDay;
static uint8_t dateTimeHour;
static uint8_t dateTimeMinute;
static uint8_t dateTimeSecond;

//
// UI Layout Menu
//
uint8_t uiLayoutIdx = 0;
const char *const uiLayoutDesc[] =
{ "默认", "S-Meter" };

int getTotalUILayouts() { return(ITEM_COUNT(uiLayoutDesc)); }

//
// USB Port Mode Menu
//

uint8_t usbModeIdx = USB_OFF;
const char *const usbModeDesc[] =
{ "关", "Ad hoc" };

int getTotalUSBModes() { return(ITEM_COUNT(usbModeDesc)); }

//
// TCP Port Mode Menu
//

uint8_t tcpModeIdx = TCP_OFF;
const char *const tcpModeDesc[] =
{ "关", "Ad hoc" };

int getTotalTCPModes() { return(ITEM_COUNT(tcpModeDesc)); }

//
// Bluetooth Mode Menu
//

uint8_t bleModeIdx = BLE_OFF;
uint8_t bleModeMenuIdx = BLE_OFF;
const char *const bleModeDesc[] =
{ "关", "Ad hoc", "HID", "清除配对" };

int getTotalBluetoothModes() { return(ITEM_COUNT(bleModeDesc)); }

//
// WiFi Mode Menu
//

uint8_t wifiModeIdx = NET_AP_CONNECT;
const char *const wifiModeDesc[] =
{ "关", "仅 AP", "AP+连接", "连接", "仅对时" };

int getTotalWiFiModes() { return(ITEM_COUNT(wifiModeDesc)); }

// Wi-Fi 菜单：先列五种模式，再是两个临时动作。两个临时动作都不会写进
// wifiModeIdx，超时后由 Network.cpp 的看门狗恢复原来的模式。
#define WIFI_MENU_TEMP_AP   5
#define WIFI_MENU_TEMP_STA  6
#define WIFI_MENU_BACK      7

static const char *const wifiMenuNames[] =
{
  "关", "仅 AP", "AP+连接", "连接", "仅对时",
  "临时热点", "临时连接", "返回",
};

static int8_t wifiMenuIdx = 0;

//
// Step Menu
//

// FM (Hz)
static const Step fmSteps[] =
{
  {   10000, "10k",   1 },
  {   50000, "50k",   5 },
  {  100000, "100k", 10 },
  {  200000, "200k", 20 },
  { 1000000, "1M",   10 },
};

// SSB (Hz)
static const Step ssbSteps[] =
{
  {    10, "10",  1  },
  {    25, "25",  1  },
  {    50, "50",  1  },
  {   100, "100", 1  },
  {   500, "500", 1  },
  {  1000, "1k",  1  },
  {  5000, "5k",  5  },
  {  9000, "9k",  9  },
  { 10000, "10k", 10 },
};

// AM (Hz)
static const Step amSteps[] =
{
  {    1000, "1k",    1 },
  {    5000, "5k",    5 },
  {    9000, "9k",    9 },
  {   10000, "10k",  10 },
  {   50000, "50k",  10 },
  {  100000, "100k", 10 },
  { 1000000, "1M",   10 },
};

static const Step *steps[4] = { fmSteps, ssbSteps, ssbSteps, amSteps };
static const uint8_t defaultStepIdx[4] = { 2, 5, 5, 1 };

static int getLastStep(int mode)
{
  switch(mode)
  {
    case FM:  return(LAST_ITEM(fmSteps));
    case LSB: return(LAST_ITEM(ssbSteps));
    case USB: return(LAST_ITEM(ssbSteps));
    case AM:  return(LAST_ITEM(amSteps));
  }

  return(0);
}

const Step *getCurrentStep()
{
  // Both indexes can come from NVS, so bound them before indexing steps[][]:
  // a negative step (int8_t) was previously accepted here and read past the
  // end of the row, and an unknown mode indexed past the mode dimension.
  uint8_t mode = currentMode < getTotalModes() ? currentMode : FM;
  int8_t  idx  = bands[bandIdx].currentStepIdx;
  if(idx < 0 || idx > getLastStep(mode)) idx = defaultStepIdx[mode];

  return(&steps[mode][idx]);
}

static uint8_t freqInputPos = 0;

static uint8_t getDefaultFreqInputPos(int step)
{
  return (uint8_t)(log10(step) * 2);
}

void resetFreqInputPos()
{
  freqInputPos = getDefaultFreqInputPos(getCurrentStep()->step);
}

uint8_t getFreqInputPos()
{
  // FM highlighting starts at 10 kHz; AM/SSB highlighting starts at 1 Hz.
  return freqInputPos - (currentMode == FM ? 8 : 0);
}

int getFreqInputStep()
{
  return (freqInputPos % 2 ? 5 : 1) * pow(10, freqInputPos / 2);
}

static uint8_t getMinFreqInputPos()
{
  return getDefaultFreqInputPos(steps[currentMode][0].step);
}

static uint8_t getMaxFreqInputPos()
{
  return (uint8_t)log10(getCurrentBand()->maximumFreq) * 2 - (currentMode == FM ? 2 : 0);
}

//
// Bandwidth Menu
//

static const Bandwidth fmBandwidths[] =
{
  { 0, "Auto" }, // Automatic - default
  { 1, "110k" }, // Force wide (110 kHz) channel filter.
  { 2, "84k"  },
  { 3, "60k"  },
  { 4, "40k"  }
};

static const Bandwidth ssbBandwidths[] =
{
  { 4, "0.5k" },
  { 5, "1.0k" },
  { 0, "1.2k" },
  { 1, "2.2k" },
  { 2, "3.0k" },
  { 3, "4.0k" }
};

static const Bandwidth amBandwidths[] =
{
  { 4, "1.0k" },
  { 5, "1.8k" },
  { 3, "2.0k" },
  { 6, "2.5k" },
  { 2, "3.0k" },
  { 1, "4.0k" },
  { 0, "6.0k" }
};

static const Bandwidth *bandwidths[4] =
{
  fmBandwidths, ssbBandwidths, ssbBandwidths, amBandwidths
};

static const uint8_t defaultBwIdx[4] = { 0, 4, 4, 4 };

static int getLastBandwidth(int mode)
{
  switch(mode)
  {
    case FM:  return(LAST_ITEM(fmBandwidths));
    case LSB: return(LAST_ITEM(ssbBandwidths));
    case USB: return(LAST_ITEM(ssbBandwidths));
    case AM:  return(LAST_ITEM(amBandwidths));
  }

  return(0);
}

static int8_t getCurrentBandwidthIdx()
{
  int8_t idx = bands[bandIdx].bandwidthIdx;
  return(idx<0 || idx>getLastBandwidth(currentMode)? defaultBwIdx[currentMode] : idx);
}

const Bandwidth *getCurrentBandwidth()
{
  return(&bandwidths[currentMode][getCurrentBandwidthIdx()]);
}

static void setBandwidth()
{
  uint8_t idx = getCurrentBandwidth()->idx;

  switch(currentMode)
  {
    case FM:
      rx.setFmBandwidth(idx);
      break;
    case AM:
      rx.setBandwidth(idx, 1);
      break;
    case LSB:
    case USB:
      // Set Audio
      rx.setSSBAudioBandwidth(idx);
      // If audio bandwidth selected is about 2 kHz or below, it is
      // recommended to set Sideband Cutoff Filter to 0.
      rx.setSSBSidebandCutoffFilter(idx==0 || idx==4 || idx==5? 0 : 1);
      break;
  }
}

// Seek mode. Pass true to toggle, false to return the current one
uint8_t seekMode(bool toggle)
{
  static uint8_t mode = SEEK_DEFAULT;

  mode = toggle ? (mode == SEEK_DEFAULT ? SEEK_SCHEDULE : SEEK_DEFAULT) : mode;

  // Use normal seek on FM or if there is no schedule loaded
  if(currentMode == FM || !eibiAvailable() || !clockAvailable())
    return(SEEK_DEFAULT);

  return(mode);
}

//
// Utility functions to change menu values
//

static inline int min(int x, int y) { return(x<y? x:y); }

static inline int wrap_range(int v, int enc, int vMin, int vMax)
{
  v += enc;
  v  = v>vMax? vMin + (v - vMax - 1) % (vMax - vMin + 1) : v<vMin? vMax - (vMin - v - 1) % (vMax - vMin + 1) : v;
  return(v);
}

static inline int clamp_range(int v, int enc, int vMin, int vMax)
{
  v += enc;
  v  = v>vMax? vMax : v<vMin? vMin : v;
  return(v);
}

static uint8_t dateTimeDaysInMonth(uint16_t year, uint8_t month)
{
  struct tm fields = {};
  fields.tm_year = year - 1900;
  // tm_mon is 0-based and the caller passes 1-based months, which is exactly
  // what this needs: month N with mday 0 normalises to the last day of month
  // N-1, i.e. the number of days in the requested month. Do not "fix" the
  // off-by-one by subtracting elsewhere.
  fields.tm_mon = month;
  fields.tm_mday = 0;
  mktime(&fields);
  return(fields.tm_mday);
}

static void dateTimeInit()
{
  dateTimeField = DATETIME_YEAR;
  dateTimeYear = dateTimeMonth = dateTimeDay = 0;
  dateTimeHour = dateTimeMinute = dateTimeSecond = 0;

  if(!clockAvailable()) return;

  // Show local time, not UTC: the footer clock applies the same offset, so the
  // two numbers on screen must agree. This page used to print gmtime_r() raw
  // (UTC) next to a date that clockGetDate() had already shifted, which read
  // 8 hours behind the footer and could even pair a local date with the
  // previous day's UTC hour.
  time_t now = time(NULL) + getCurrentUTCOffset() * 15 * 60;
  struct tm fields;
  gmtime_r(&now, &fields);
  dateTimeHour = fields.tm_hour;
  dateTimeMinute = fields.tm_min;
  dateTimeSecond = fields.tm_sec;

  // A time-only RDS update does not provide a usable date.
  if(!clockGetDate(NULL, NULL, NULL, NULL)) return;

  dateTimeYear = min(fields.tm_year + 1900, dateTimeMaxYear);
  dateTimeMonth = fields.tm_mon + 1;
  dateTimeDay = fields.tm_mday;
}

static void doDateTime(int16_t enc)
{
  bool dateMissing = dateTimeYear < CLOCK_MIN_YEAR || !dateTimeMonth || !dateTimeDay;
  if(dateMissing)
  {
    dateTimeYear = CLOCK_MIN_YEAR;
    dateTimeMonth = 1;
    dateTimeDay = 1;
    // The first step toward a higher value selects the minimum date value.
    if(dateTimeField <= DATETIME_DAY && enc > 0) enc--;
  }

  switch(dateTimeField)
  {
    case DATETIME_YEAR:   dateTimeYear   = clamp_range(dateTimeYear,   enc, CLOCK_MIN_YEAR, dateTimeMaxYear);break;
    case DATETIME_MONTH:  dateTimeMonth  = wrap_range(dateTimeMonth,  enc, 1, 12);break;
    case DATETIME_DAY:    dateTimeDay    = wrap_range(dateTimeDay,    enc, 1, dateTimeDaysInMonth(dateTimeYear, dateTimeMonth));break;
    case DATETIME_HOUR:   dateTimeHour   = wrap_range(dateTimeHour,   enc, 0, 23);break;
    case DATETIME_MINUTE: dateTimeMinute = wrap_range(dateTimeMinute, enc, 0, 59);break;
    case DATETIME_SECOND: dateTimeSecond = wrap_range(dateTimeSecond, enc, 0, 59);break;
  }

  // Keep the day valid when the month or year changes.
  if(dateTimeField <= DATETIME_MONTH)
    dateTimeDay = min(dateTimeDay, dateTimeDaysInMonth(dateTimeYear, dateTimeMonth));
}

static void clickDateTime(bool shortPress)
{
  if(!shortPress)
  {
    dateTimeField = (dateTimeField + 1) % DATETIME_FIELD_COUNT;
    return;
  }

  uint32_t epoch;
  if(clockUTCDateTimeToEpoch(dateTimeYear, dateTimeMonth, dateTimeDay,
                            dateTimeHour, dateTimeMinute, dateTimeSecond, &epoch))
  {
    // The page edits local time now, so undo the offset before handing the
    // value to the RTC, which always stores UTC. The offset is a whole number
    // of quarter hours, so seconds are never rounded away.
    int64_t utc = (int64_t)epoch - (int64_t)getCurrentUTCOffset() * 15 * 60;
    if(utc > 0) clockSetEpoch((uint32_t)utc);
  }

  currentCmd = CMD_NONE;
}

//
// Encoder input handlers
//

void doSelectDigit(int16_t enc)
{
  freqInputPos = clamp_range(freqInputPos, -enc, getMinFreqInputPos(), getMaxFreqInputPos());
}

//
// 输入频率 小键盘：0..8 = 1..9，9 = 0，10 = 删除，11 = 确认，12 = 关闭菜单。
//
static char freqEntryBuf[8] = "";
static uint8_t freqEntrySel = 0;
static bool freqEntryReopen = false;    // 第一格逆时针关面板后，等一拍回开
static uint32_t freqEntryReopenAt = 0;
#define FREQ_ENTRY_CELLS 13

static void doFreqEntry(int16_t enc)
{
  // R186：光标在框内 13 个格子间首尾循环（1..9 / 0 / 删 / 确 / 关闭菜单）。
  // 旧逻辑用 clamp 到头停住，且"第一格逆时针"会关掉整个面板、顺时针一格
  // 又重开，表现为光标"跑出框外、再点又跑回框内"。改为纯循环。
  // 退出仍可用"关闭菜单"格、点"确"、或 5 秒无输入自动退出。
  freqEntrySel = (uint8_t)wrap_range(freqEntrySel, enc, 0, FREQ_ENTRY_CELLS - 1);
}

// 频率输入面板刚在第一格被逆时针关掉后，1.5 秒内的顺时针一格重新打开
// 面板并回到第一格；其余情况返回 false，交给正常的调谐处理。
bool menuFreqEntryReopen(int16_t enc)
{
  if(!freqEntryReopen) return(false);
  freqEntryReopen = false;
  if(enc <= 0 || millis() - freqEntryReopenAt > 1500) return(false);
  freqEntryBuf[0] = 0;
  freqEntrySel = 0;
  currentCmd = CMD_FREQENTRY;
  return(true);
}

// 把输入的数字解释成频率（Hz）。输入不带小数点，所以按常用单位换算：
// FM 用 10 kHz 为单位（8810 = 88.10 MHz），AM/SSB 用 kHz 为单位。
// 当前波段不匹配时再试另一种换算并搜索所有波段，实现跨波段输入
// （例如在 FM 下输入 14270 得到 14.270 MHz）。命中时 bandOut 返回目标
// 波段下标，越界返回 0。
static uint32_t freqEntryResolve(uint8_t *bandOut)
{
  if(bandOut) *bandOut = 0xFF;
  if(!freqEntryBuf[0]) return 0;

  const uint32_t v = (uint32_t)strtoul(freqEntryBuf, nullptr, 10);
  if(!v) return 0;

  const uint64_t cand[2] =
  {
    (currentMode == FM) ? (uint64_t)v * 10000ULL : (uint64_t)v * 1000ULL,
    (currentMode == FM) ? (uint64_t)v * 1000ULL  : (uint64_t)v * 10000ULL
  };

  // 先看当前波段，两种换算都试。
  const uint8_t cur = (uint8_t)min(bandIdx, getTotalBands() - 1);
  for(uint8_t c = 0; c < 2; c++)
  {
    if(cand[c] < bands[cur].minimumFreq || cand[c] > bands[cur].maximumFreq) continue;
    if(bandOut) *bandOut = cur;
    return (uint32_t)cand[c];
  }

  // 再看其它波段，取范围最窄的那个（避免总是落到 ALL 宽波段）。
  uint8_t best = 0xFF;
  uint64_t bestSpan = 0, bestHz = 0;
  for(uint8_t c = 0; c < 2; c++)
  {
    if(cand[c] > 0xFFFFFFFFULL) continue;
    for(uint8_t i = 0; i < getTotalBands(); i++)
    {
      if(cand[c] < bands[i].minimumFreq || cand[c] > bands[i].maximumFreq) continue;
      const uint64_t span = (uint64_t)bands[i].maximumFreq - bands[i].minimumFreq;
      if(best == 0xFF || span < bestSpan)
      {
        best = i;
        bestSpan = span;
        bestHz = cand[c];
      }
    }
  }
  if(best == 0xFF) return 0;
  if(bandOut) *bandOut = best;
  return (uint32_t)bestHz;
}

// 输入过程中显示的解析结果，例如 8810 -> "88.10M"、14270 -> "14.270M"。
static void freqEntryPreview(char *buf, size_t len)
{
  if(!freqEntryBuf[0])
  {
    snprintf(buf, len, " ");
    return;
  }

  uint8_t idx = 0xFF;
  uint32_t hz = freqEntryResolve(&idx);
  if(!hz)
  {
    // 还组不成合法频率：按当前模式的单位先估一个，边输入边显示。
    const uint32_t v = (uint32_t)strtoul(freqEntryBuf, nullptr, 10);
    const uint64_t t = (currentMode == FM) ? (uint64_t)v * 10000ULL
                                           : (uint64_t)v * 1000ULL;
    hz = (t > 0xFFFFFFFFULL) ? 0xFFFFFFFFU : (uint32_t)t;
  }

  const bool fm = (idx != 0xFF) ? (bands[idx].bandMode == FM) : (currentMode == FM);
  if(fm)
    snprintf(buf, len, "%u.%02uM", (unsigned)(hz / 1000000),
             (unsigned)((hz % 1000000) / 10000));
  else if(hz >= 1000000)
    snprintf(buf, len, "%u.%03uM", (unsigned)(hz / 1000000),
             (unsigned)((hz % 1000000) / 1000));
  else
    snprintf(buf, len, "%uk", (unsigned)(hz / 1000));
}

static void applyFreqEntry()
{
  if(!freqEntryBuf[0])
  {
    statusShow("请输入频率", nullptr, 2000);
    return;
  }

  uint8_t idx = 0xFF;
  const uint32_t hz = freqEntryResolve(&idx);
  if(!hz || idx == 0xFF)
  {
    statusShow("超出频率范围", nullptr, 2500);
    return;
  }

  // 跨波段输入：先记住目标频率，再切换波段（会同步模式、带宽）。
  if(idx != bandIdx)
  {
    bands[idx].currentFreq = hz;
    selectBand(idx);
  }
  if(!updateFrequency(hz, false))
  {
    statusShow("超出频率范围", nullptr, 2500);
    return;
  }

  prefsRequestSave(SAVE_SETTINGS | SAVE_BANDS);
  freqEntryBuf[0] = 0;
  freqEntrySel = 0;
  currentCmd = CMD_NONE;
}

static void clickFreqEntry()
{
  if(freqEntrySel <= 9)
  {
    const char d = (freqEntrySel == 9) ? '0' : (char)('1' + freqEntrySel);
    const size_t n = strlen(freqEntryBuf);
    if(n < sizeof(freqEntryBuf) - 1)
    {
      freqEntryBuf[n] = d;
      freqEntryBuf[n + 1] = 0;
    }
  }
  else if(freqEntrySel == 10)
  {
    const size_t n = strlen(freqEntryBuf);
    if(n) freqEntryBuf[n - 1] = 0;
  }
  else if(freqEntrySel == 11)
    applyFreqEntry();
  else
  {
    freqEntryBuf[0] = 0;
    freqEntrySel = 0;
    currentCmd = CMD_NONE;
  }
}

void doVolume(int16_t enc)
{
  volume = clamp_range(volume, enc, 0, 63);
  // R132：静音时转动编码器（或遥控器音量键）调音量，自动解除静音。
  // 先更新 volume 再解除，muteOn() 内部的 volumeFade(volume) 会淡入到新音量。
  if(enc && muteOn(MUTE_MAIN)) muteOn(MUTE_MAIN, false);
  rx.setVolume(volume);
  if(enc) prefsRequestSave(SAVE_SETTINGS);
}

static void clickVolume(bool shortPress)
{
  if(shortPress) muteOn(MUTE_MAIN, !muteOn(MUTE_MAIN)); else currentCmd = CMD_NONE;
}

static void clickSquelch(bool shortPress)
{
  if(shortPress)
  {
    if(currentSquelch[currentMode] & 0x7f)
      currentSquelch[currentMode] &= 0x80;
    else
      currentSquelch[currentMode] ^= 0x80;
    prefsRequestSave(SAVE_SETTINGS);
  }
  else
  {
    currentCmd = CMD_NONE;
  }
}

static void clickSeek(bool shortPress)
{
  if(shortPress) seekMode(true); else currentCmd = CMD_NONE;
}

static void clickScan(bool shortPress)
{
  if(shortPress)
  {
    // Clear stale parameters
    clearStationInfo();
    rssi = snr = 0;
    drawScreen();
    drawMessage("扫频中...");
    scanRun(currentFrequency, currentMode == FM ? 100000 : 10000);
  }
  else currentCmd = CMD_NONE;
}

static void doTheme(int16_t enc)
{
  themeIdx = wrap_range(themeIdx, enc, 0, getTotalThemes() - 1);
  prefsRequestSave(SAVE_SETTINGS);
}

static void doUILayout(int16_t enc)
{
  uiLayoutIdx = uiLayoutIdx > LAST_ITEM(uiLayoutDesc) ? UI_DEFAULT : wrap_range(uiLayoutIdx, enc, 0, LAST_ITEM(uiLayoutDesc));
  prefsRequestSave(SAVE_SETTINGS);
}

void doAvc(int16_t enc)
{
  // Only allow for AM and SSB modes
  if(currentMode==FM) return;

  // wrap_range expects to wrap a range of incremental numbers. avc instead is a range of all even numbers
  int8_t newAvcIdx = wrap_range((isSSB() ? SsbAvcIdx : AmAvcIdx) / 2, enc, 12 / 2, 90 / 2) * 2;
  if(isSSB())
  {
    SsbAvcIdx = newAvcIdx;
    if(enc && ssbAvcHold)
    {
      ssbAvcHold = false;
      rx.setSSBAutomaticVolumeControl(1);
    }
  }
  else
  {
    AmAvcIdx = newAvcIdx;
  }
  rx.setAvcAmMaxGain(newAvcIdx);
  if(enc) prefsRequestSave(SAVE_SETTINGS);
}

static void clickAvc(bool shortPress)
{
  if(shortPress && isSSB())
  {
    ssbAvcHold = !ssbAvcHold;
    rx.setSSBAutomaticVolumeControl(!ssbAvcHold);
  }
  else currentCmd = CMD_NONE;
}

void doFmRegion(int16_t enc)
{
  FmRegionIdx = wrap_range(FmRegionIdx, enc, 0, LAST_ITEM(fmRegions));
  if(currentMode==FM)
    rx.setFMDeEmphasis(fmRegions[FmRegionIdx].value);
  if(enc) prefsRequestSave(SAVE_SETTINGS);
}

//
// Apply the stereo setting. The receiver blends down to mono on its
// own as the signal gets worse, so forcing mono is a matter of moving
// the blend thresholds out of reach. This has to run again after every
// band change, because the FM tuner starts up with the defaults.
//
void applyFmStereo()
{
  if(currentMode!=FM) return;

  if(fmStereoIdx==FM_STEREO_MONO)
    rx.setFmStereoOff();
  else if(fmStereoIdx==FM_STEREO_STEREO)
    rx.setFmStereoForced();
  else
    rx.setFmStereoOn();
}

void doFmStereo(int16_t enc)
{
  fmStereoIdx = wrap_range(fmStereoIdx, enc, 0, LAST_ITEM(fmStereoDesc));
  applyFmStereo();
  if(enc) prefsRequestSave(SAVE_SETTINGS);
}

static uint8_t dspPatchSlots(uint8_t slots[PATCH_SET_COUNT + 1], uint8_t &selected)
{
  uint8_t count = 1;
  slots[0] = DSP_PATCHES_DEFAULT;
  selected = 0;
  for(uint8_t slot = 1; slot <= PATCH_SET_COUNT; slot++)
    if(patchesModes(slot))
    {
      if(slot == dspPatchesIdx) selected = count;
      slots[count++] = slot;
    }
  return count;
}

static void doDspPatches(int16_t enc)
{
  uint8_t slots[PATCH_SET_COUNT + 1], selected;
  uint8_t count = dspPatchSlots(slots, selected);
  if(!patchesSelect(slots[wrap_range(selected, enc, 0, count - 1)]))
    statusShow("补丁请求处理中", "请稍后再试");
}

void doCal(int16_t enc)
{
  if (currentMode == USB)
    bands[bandIdx].usbCal = clamp_range(bands[bandIdx].usbCal, 10*enc, -MAX_CAL, MAX_CAL);
  else if (currentMode == LSB)
    bands[bandIdx].lsbCal = clamp_range(bands[bandIdx].lsbCal, 10*enc, -MAX_CAL, MAX_CAL);
  // else: no calibration change for other modes

  // If in SSB mode set the SI4732/5 BFO value
  // This adjusts the BFO while in the calibration menu
  if(isSSB())
  {
    updateFrequency(currentFrequency, true);
    if(enc) prefsRequestSave(SAVE_CUR_BAND);
  }
}

// Battery divider factor, in 0.01 steps. The measured voltage is shown below
// the factor so the owner can trim it against a meter without leaving the menu.
static void doBattCal(int16_t enc)
{
  if(!enc) return;
  batterySetCalibration(batteryCalibration() + 0.01f * enc);
  prefsRequestSave(SAVE_SETTINGS);
}

void doBrt(int16_t enc)
{
  currentBrt = clamp_range(currentBrt, 5*enc, 10, 255);
  if(!sleepOn()) ledcWrite(PIN_LCD_BL, currentBrt);
  if(enc) prefsRequestSave(SAVE_SETTINGS);
}

static void doSleep(int16_t enc)
{
  currentSleep = clamp_range(currentSleep, 5*enc, 0, 255);
  prefsRequestSave(SAVE_SETTINGS);
}

// Both timers display their live countdown, so a turn starts from what the user
// can see instead of from the original duration.
static void doOffTimer(int16_t enc)
{
  if(!enc) return;
  offTimerMinutes = clamp_range(offTimerRemainingMinutes(), 5 * enc, 0, 240);
  offTimerRestart();
  prefsRequestSave(SAVE_SETTINGS);
}

static void doStandbyTimer(int16_t enc)
{
  if(!enc) return;
  standbyTimerMinutes = clamp_range(standbyTimerRemainingMinutes(), 5 * enc, 0, 240);
  standbyTimerRestart();
  prefsRequestSave(SAVE_SETTINGS);
}

static void doSleepMode(int16_t enc)
{
  sleepModeIdx = wrap_range(sleepModeIdx, enc, 0, LAST_ITEM(sleepModeDesc));
  prefsRequestSave(SAVE_SETTINGS);
}

static void doUSBMode(int16_t enc)
{
  usbModeIdx = wrap_range(usbModeIdx, enc, 0, LAST_ITEM(usbModeDesc));
  prefsRequestSave(SAVE_SETTINGS);
}

static void doTCPMode(int16_t enc)
{
  tcpModeIdx = wrap_range(tcpModeIdx, enc, 0, LAST_ITEM(tcpModeDesc));
  prefsRequestSave(SAVE_SETTINGS);
}

static void doBleMode(int16_t enc)
{
  bleModeMenuIdx = wrap_range(bleModeMenuIdx, enc, 0, LAST_ITEM(bleModeDesc));
}

// Wi-Fi 菜单里旋转只移动光标，点按才执行（选模式或开临时连接）。
static void doWiFiMode(int16_t enc)
{
  wifiMenuIdx = wrap_range(wifiMenuIdx, enc, 0, LAST_ITEM(wifiMenuNames));
}

static void clickBleMode(uint8_t mode, bool shortPress)
{
  currentCmd = CMD_NONE;
  bleModeIdx = mode;
  prefsRequestSave(SAVE_SETTINGS);
  bleInit(mode);
}

static void clickWiFiMode(uint8_t item, bool shortPress)
{
  (void)shortPress;
  // R191aw: 配置导入解析中或已写完等重启时不切 Wi-Fi 模式——netInit() 会
  // 重建网络断开 AP，可能把正在导入的临时配置文件删掉。
  if(backupImportBusy()) return;
  currentCmd = CMD_NONE;

  if(item <= NET_SYNC)
  {
    // 普通模式：存起来并立即生效，和原来的 Wi-Fi 行一致。
    wifiModeIdx = item;
    prefsRequestSave(SAVE_SETTINGS);
    netInit(wifiModeIdx);
    return;
  }

  if(item == WIFI_MENU_TEMP_AP)
  {
    netOpenAP();          // 90 秒无客户端恢复原模式
    apInfoShow();         // 同时打开配网手册页，热点关闭时自动收起
  }
  else if(item == WIFI_MENU_TEMP_STA)
    netTempConnect();     // 90 秒连不上网恢复原模式
  // WIFI_MENU_BACK: currentCmd is already CMD_NONE, back to the settings list.
}

void doRDSMode(int16_t enc)
{
  rdsModeIdx = wrap_range(rdsModeIdx, enc, 0, LAST_ITEM(rdsMode));
  if(currentMode==FM) rx.setRdsConfig(getRDSMode()!=RDS_OFF, 2, 2, 2, 2);
  if(!(getRDSMode() & RDS_CT) && !ntpIsAvailable()) clockReset();
  prefsRequestSave(SAVE_SETTINGS);
}

static void doUTCOffset(int16_t enc)
{
  utcOffsetIdx = wrap_range(utcOffsetIdx, enc, 0, LAST_ITEM(utcOffsets));
  prefsRequestSave(SAVE_SETTINGS);
}

static void doZoom(int16_t enc)
{
  zoomMenu = !zoomMenu;
  prefsRequestSave(SAVE_SETTINGS);
}

static void doScrollDir(int16_t enc)
{
  if(!enc) return;
  // Follow the turn direction instead of toggling: a fast turn reports two
  // counts at once, and toggling twice would leave the setting unchanged.
  scrollDirection = enc > 0 ? 1 : -1;
  prefsRequestSave(SAVE_SETTINGS);
}

// Two decoder tables cover the common mechanical encoders. Both are tuned so
// that one mechanical detent produces exactly one step:
//   half-step -> 30 detents / 15 pulses (stock encoder)
//   full-step -> 20 detents / 20 pulses (e.g. EC11)
static void doEncoderMode(int16_t enc)
{
  if(!enc) return;
  // Same reason as doScrollDir(): step one entry towards the turn direction so
  // a fast turn cannot toggle twice and end up back where it started.
  int idx = encoderHalfStep ? 1 : 0;
  idx = wrap_range(idx, (scrollDirection * enc) > 0 ? 1 : -1, 0, 1);
  setEncoderHalfStep(idx == 1);
  prefsRequestSave(SAVE_SETTINGS);
}

uint8_t doAbout(int16_t enc)
{
  static uint8_t aboutScreen = 0;
  aboutScreen = clamp_range(aboutScreen, enc, 0, 2);
  return aboutScreen;
}

bool tuneToMemory(const Memory *memory)
{
  // Must have frequency
  if(!memory->freq) return(false);

  // Must have valid band index
  if(memory->band>=getTotalBands()) return(false);

  // Band must contain frequency and modulation
  if(!isMemoryInBand(&bands[memory->band], memory)) return(false);

  // Must differ from the current band, frequency and modulation
  if(memory->band==bandIdx && memory->freq==bands[bandIdx].currentFreq && memory->mode==bands[bandIdx].bandMode)
    return(true);

  // Use default step when changing modes
  if(bands[memory->band].bandMode != memory->mode)
    bands[memory->band].currentStepIdx = defaultStepIdx[memory->mode];

  // Load frequency and modulation from memory slot
  bands[memory->band].currentFreq = memory->freq;
  bands[memory->band].bandMode    = memory->mode;

  // Enable the new band
  selectBand(memory->band);

  // Switching bands must also save pending edits to the previous band.
  prefsRequestSave(SAVE_SETTINGS | SAVE_BANDS);
  return(true);
}

// The active VFO follows live tuning; capture it before saving or switching.
VfoState vfos[2] = {};
uint8_t vfoIdx = 0;
bool vfoInitialized = false;

VfoState captureVfo()
{
  const Band *band = getCurrentBand();
  return {
    currentFrequency,
    (uint8_t)bandIdx, currentMode, band->currentStepIdx, getCurrentBandwidthIdx()
  };
}

static bool validVfo(const VfoState &vfo)
{
  if(vfo.band>=getTotalBands() || vfo.mode>=getTotalModes()) return(false);
  const Band &band = bands[vfo.band];
  if((vfo.mode==FM) != (band.bandType==FM_BAND_TYPE)) return(false);
  if(!isFreqInBand(&band, vfo.freq)) return(false);
  return(vfo.stepIdx>=0 && vfo.stepIdx<=getLastStep(vfo.mode) &&
         vfo.bandwidthIdx>=0 && vfo.bandwidthIdx<=getLastBandwidth(vfo.mode));
}

static void restoreVfo(bool drawLoadingPatch = true)
{
  const VfoState &vfo = vfos[vfoIdx];
  Band &band = bands[vfo.band];
  band.currentFreq = vfo.freq;
  band.bandMode = vfo.mode;
  band.currentStepIdx = vfo.stepIdx;
  band.bandwidthIdx = vfo.bandwidthIdx;
  selectBand(vfo.band, drawLoadingPatch);
}

void initVfo()
{
  if(vfoIdx<2 && validVfo(vfos[0]) && validVfo(vfos[1]))
    restoreVfo(false);
  else
  {
    selectBand(bandIdx, false);
    vfoIdx = 0;
    vfos[0] = vfos[1] = captureVfo();
    prefsRequestSave(SAVE_CUR_BAND);
  }
  vfoInitialized = true;
}

static void clickVfo(bool shortPress)
{
  vfos[vfoIdx] = captureVfo();
  if(shortPress)
    vfos[vfoIdx ^ 1] = vfos[vfoIdx];
  else
  {
    vfoIdx ^= 1;
    restoreVfo();
  }
  // Save both bands: they may contain pending edits from before the switch.
  prefsRequestSave(SAVE_SETTINGS | SAVE_BANDS);
}

// Nearest empty slot walking from `from` in direction `step` (wrapping).
// Returns -1 when every slot holds a station.
static int memoryEmptySlot(int from, int step)
{
  const int total = getTotalMemories();
  for(int n = 0; n < total; n++)
  {
    const int idx = ((from + n * step) % total + total) % total;
    if(!getMemory(idx).freq) return(idx);
  }
  return(-1);
}

static void doMemory(int16_t enc)
{
  memActivityAt = millis();

  // The 删除 dialog, 保存 and 移动 only ever land on an empty slot, so a
  // station can never be overwritten by accident.
  if(memConfirmUi)
  {
    if(enc)
      memConfirmIdx = wrap_range(memConfirmIdx, enc > 0 ? 1 : -1, 0, 1);
    return;
  }

  if(memSaveUi || memMoveUi)
  {
    if(enc)
    {
      const int next = memoryEmptySlot(memoryIdx + (enc > 0 ? 1 : -1),
                                       enc > 0 ? 1 : -1);
      if(next >= 0) memoryIdx = next;
    }
    return;
  }

  if(memMenuUi)
  {
    if(enc)
      memMenuIdx = wrap_range(memMenuIdx, enc > 0 ? 1 : -1, 0,
                              MEM_MENU_COUNT - 1);
    return;
  }

  // Station browsing skips empty slots: one used slot per detent, wrapping.
  if(enc)
  {
    const int total = getTotalMemories();
    int idx = memoryIdx;
    for(int n = 0; n < total; n++)
    {
      idx = (idx + (enc > 0 ? 1 : -1) + total) % total;
      if(getMemory(idx).freq)
      {
        memoryIdx = idx;
        break;
      }
    }
  }

  Memory memory = getMemory(memoryIdx);
  if(!tuneToMemory(&memory)) tuneToMemory(&newMemory);
}

// A click on the 存储电台 screen: answer the 删除 dialog, confirm a pending save or
// move, run the selected popup action, or leave the memory view for the radio.
static void clickMemory(uint8_t idx)
{
  memActivityAt = millis();

  // Must have a valid index
  if(idx>=getTotalMemories()) return;

  // 删除 confirm dialog: only 确认 clears the slot, 取消 just closes it.
  if(memConfirmUi)
  {
    if(memConfirmIdx == 0)
    {
      Memory m = getMemory(idx);
      if(m.freq)
      {
        m.freq = 0;
        m.name[0] = '\0';       // drop the label too: the slot is free again
        setMemory(idx, m);
        // Immediate: the card can be powered off right after the operation,
        // and the usual 10 s idle debounce would lose the change.
        prefsRequestSave(SAVE_MEMORIES, true);
      }
    }
    memConfirmUi = false;
    memMenuUi = false;
    return;
  }

  // 保存当前频率: the cursor was parked on an empty slot, this click stores the
  // tuned frequency there.
  if(memSaveUi)
  {
    // The same frequency in another slot would only duplicate an entry: warn
    // and drop the pending save instead of writing it.
    for(int i = 0; i < getTotalMemories(); i++)
    {
      if(i != idx && getMemory(i).freq == currentFrequency)
      {
        char hint[40];
        snprintf(hint, sizeof(hint), "槽 %02d 已存有该频率", i + 1);
        memSaveUi = false;
        statusShow("当前频率已存在", hint, 3000);
        return;
      }
    }

    Memory m = getMemory(idx);
    m.freq = currentFrequency;
    m.mode = currentMode;
    m.band = bandIdx;
    m.name[0] = '\0';          // an empty slot may still hold an old label
    setMemory(idx, m);
    // Immediate save: no 10 s idle wait, so a power-off right after the
    // operation cannot lose it.
    prefsRequestSave(SAVE_MEMORIES, true);
    memSaveUi = false;
    Memory saved = getMemory(idx);
    if(!tuneToMemory(&saved)) tuneToMemory(&newMemory);
    return;
  }

  // 移动电台: the station has been carried to an empty destination slot; this
  // click drops it there (the source slot is left empty) and ends the mode.
  if(memMoveUi)
  {
    if(memMoveFrom >= 0 && idx != memMoveFrom)
    {
      Memory from = getMemory(memMoveFrom);
      setMemory(idx, from);
      from.freq = 0;
      from.name[0] = '\0';
      setMemory(memMoveFrom, from);
      // Immediate save: no 10 s idle wait, so a power-off right after the
      // operation cannot lose it.
      prefsRequestSave(SAVE_MEMORIES, true);
    }
    memMoveUi = false;
    memMoveFrom = -1;
    Memory moved = getMemory(idx);
    if(!tuneToMemory(&moved)) tuneToMemory(&newMemory);
    return;
  }

  if(memMenuUi)
  {
    switch(memMenuIdx)
    {
      case 0:   // 保存当前频率: jump to an empty slot, click there to store it
      {
        const int slot = memoryEmptySlot(idx, 1);
        memMenuUi = false;
        if(slot < 0)
        {
          statusShow("存储电台已满", "先删除一个电台再保存", 3000);
          break;
        }
        memoryIdx = slot;
        memSaveUi = true;
        break;
      }
      case 1:   // 删除电台: ask first, 取消 is the default answer
      {
        if(getMemory(idx).freq)
        {
          memConfirmUi = true;
          memConfirmIdx = 1;
        }
        else memMenuUi = false;
        break;
      }
      case 2:   // 移动电台: rotate to an empty slot, click to drop it there
        if(getMemory(idx).freq)
        {
          memMoveUi = true;
          memMoveFrom = idx;
          memMenuUi = false;
        }
        break;
      default:  // 关闭菜单
        memMenuUi = false;
        break;
    }
    return;
  }

  // Menu closed: a click leaves the memory view for the radio.
  currentCmd = CMD_NONE;
}

// 0.3 s hold on the 存储电台 screen: open the popup to the right of the box.
void memoryMenuOpen()
{
  if(currentCmd != CMD_MEMORY) return;
  memActivityAt = millis();
  // While a save / move / delete dialog is pending the hold is the escape
  // hatch: it cancels that instead of stacking a second menu on top.
  if(memSaveUi || memMoveUi || memConfirmUi)
  {
    memSaveUi = false;
    memMoveUi = false;
    memMoveFrom = -1;
    memConfirmUi = false;
    return;
  }
  if(memMenuUi) return;
  memMenuUi = true;
  memMenuIdx = 0;
}

// Five seconds without input return to the menu the view was entered from.
// Called every loop; `input` is any encoder / button activity this pass.
bool memoryTick(bool input)
{
  if(currentCmd != CMD_MEMORY) return(false);
  if(input)
  {
    memActivityAt = millis();
    return(false);
  }
  if((uint32_t)(millis() - memActivityAt) < 5000) return(false);

  memMenuUi = false;
  memSaveUi = false;
  memMoveUi = false;
  memMoveFrom = -1;
  memConfirmUi = false;
  currentCmd = memParentCmd;
  return(true);
}

// 输入频率：5 秒没有任何操作就自动退回到菜单，不应用输入。
bool freqEntryTick(bool input)
{
  if(currentCmd != CMD_FREQENTRY) return(false);
  static uint32_t lastAt = 0;
  if(input)
  {
    lastAt = millis();
    return(false);
  }
  if(!lastAt)
  {
    lastAt = millis();
    return(false);
  }
  if((uint32_t)(millis() - lastAt) < 5000UL) return(false);

  lastAt = 0;
  freqEntryBuf[0] = 0;
  freqEntrySel = 0;
  currentCmd = CMD_MENU;
  return(true);
}

void doStep(int16_t enc)
{
  uint8_t idx = bands[bandIdx].currentStepIdx;

  idx = wrap_range(idx, enc, 0, getLastStep(currentMode));
  bands[bandIdx].currentStepIdx = idx;

  rx.setFrequencyStep(isSSB()? 0 : freqFromHz(steps[currentMode][idx].step, currentMode));

  // Set seek spacing
  if(currentMode==FM)
    rx.setSeekFmSpacing(steps[currentMode][idx].spacing);
  else
    rx.setSeekAmSpacing(steps[currentMode][idx].spacing);
  if(enc) prefsRequestSave(SAVE_CUR_BAND);
}

void doAgc(int16_t enc)
{
  if(currentMode==FM)
    agcIdx = FmAgcIdx = wrap_range(FmAgcIdx, enc, 0, 27);
  else if(isSSB())
    agcIdx = SsbAgcIdx = wrap_range(SsbAgcIdx, enc, 0, 1);
  else
    agcIdx = AmAgcIdx = wrap_range(AmAgcIdx, enc, 0, 37);

  // Process agcIdx to generate disableAgc and agcIdx
  // agcIdx     0 1 2 3 4 5 6  ..... n    (n:    FM = 27, AM = 37, SSB = 1)
  // agcNdx     0 0 1 2 3 4 5  ..... n -1 (n -1: FM = 26, AM = 36, SSB = 0)
  // disableAgc 0 1 1 1 1 1 1  ..... 1

  // if true, disable AGC; else, AGC is enabled
  disableAgc = agcIdx>0? 1 : 0;
  agcNdx     = agcIdx>1? agcIdx - 1 : 0;

  // Configure SI4732/5 (if agcNdx = 0, no attenuation)
  rx.setAutomaticGainControl(disableAgc, agcNdx);
  if(enc) prefsRequestSave(SAVE_SETTINGS);
}

void doMode(int16_t enc)
{
  // This is our current mode for the current band
  currentMode = bands[bandIdx].bandMode;

  // Cannot change away from FM mode
  if(currentMode==FM) return;

  // Change AM/LSB/USB modes, do not allow FM mode
  do
    currentMode = wrap_range(currentMode, enc, 0, LAST_ITEM(bandModeDesc));
  while(currentMode==FM);

  // Save current band settings
  bands[bandIdx].currentStepIdx = defaultStepIdx[currentMode];
  bands[bandIdx].bandwidthIdx = defaultBwIdx[currentMode];
  bands[bandIdx].bandMode = currentMode;

  // Enable the new band
  selectBand(bandIdx);
  prefsRequestSave(SAVE_CUR_BAND);
}

void doSquelch(int16_t enc)
{
  uint8_t squelchParam = currentSquelch[currentMode] & 0x80;
  uint8_t squelchValue = currentSquelch[currentMode] & 0x7f;
  currentSquelch[currentMode] = squelchParam | clamp_range(squelchValue, enc, 0, 0x7f);
  if(enc) prefsRequestSave(SAVE_SETTINGS);
}

void doSoftMute(int16_t enc)
{
  // Nothing to do if FM mode
  if(currentMode==FM) return;

  if(isSSB())
    softMuteMaxAttIdx = SsbSoftMuteIdx = wrap_range(SsbSoftMuteIdx, enc, 0, 32);
  else
    softMuteMaxAttIdx = AmSoftMuteIdx = wrap_range(AmSoftMuteIdx, enc, 0, 32);

  rx.setAmSoftMuteMaxAttenuation(softMuteMaxAttIdx);
  if(enc) prefsRequestSave(SAVE_SETTINGS);
}

void doBand(int16_t enc)
{
  // Save current band settings
  bands[bandIdx].bandMode = currentMode;

  // Change band
  bandIdx = wrap_range(bandIdx, enc, 0, LAST_ITEM(bands));

  // Enable the new band
  selectBand(bandIdx);
  prefsRequestSave(SAVE_SETTINGS | SAVE_BANDS);
}

void doBandwidth(int16_t enc)
{
  uint8_t idx = bands[bandIdx].bandwidthIdx;

  idx = wrap_range(idx, enc, 0, getLastBandwidth(currentMode));
  bands[bandIdx].bandwidthIdx = idx;
  setBandwidth();
  if(enc) prefsRequestSave(SAVE_CUR_BAND);
}

//
// Handle encoder input in menu
//

static void doMenu(int16_t enc)
{
  // 旋转时跳过被隐藏的项（「收音机」快捷项）。
  const int n = ITEM_COUNT(menu);
  const int step = (enc > 0) ? 1 : -1;
  const int steps = (enc > 0) ? enc : -enc;
  for(int k = 0; k < steps; k++)
  {
    int i = menuIdx;
    for(int tries = 0; tries < n; tries++)
    {
      i = (i + step + n) % n;
      if(!menuHidden(i)) break;
    }
    menuIdx = i;
  }
}

static void clickMenu(int cmd, bool shortPress)
{
  if(menuHidden(cmd)) return;   // 隐藏项不可点击

  // Remember where this menu was opened from: 存储电台 returns here after its
  // five-second idle timeout.
  const uint16_t parentCmd = currentCmd;

  // No command yet
  currentCmd = CMD_NONE;

  switch(cmd)
  {
    case MENU_STEP:     currentCmd = CMD_STEP;      break;
    case MENU_SEEK:     currentCmd = CMD_SEEK;      break;
    case MENU_MODE:     currentCmd = CMD_MODE;      break;
    case MENU_BW:       currentCmd = CMD_BANDWIDTH; break;
    case MENU_AGC_ATT:  currentCmd = CMD_AGC;       break;
    case MENU_BAND:     currentCmd = CMD_BAND;      break;
    case MENU_SETTINGS: currentCmd = CMD_SETTINGS;  break;
    // R151：软重启从「设置」里挪到主菜单，点一下直接弹确认框。
    case MENU_REBOOT:   rebootAskOpen();            break;
    // R577: 立即休眠——确认框同软重启，确定后走 standbySleepEnter() 深睡。
    case MENU_SLEEPNOW: sleepAskOpen();             break;
    case MENU_RADIO:    currentCmd = CMD_RADIO;     break;
    case MENU_NETPLAY:
      // Streaming needs the receiver's own internet connection: entering the
      // desktop auto-switches an off/AP-only Wi-Fi mode to 连接 if credentials
      // are saved (see netAutoConnect). A "正在打开WiFi连接……" prompt holds the
      // screen until the link is up, or for five seconds at most.
      currentCmd = CMD_NETPLAY;
      netPlayEnterStart();
      break;
    // R359: 默认启动二选一弹窗，点选立即写配置。
    case MENU_DEFAULT_BOOT: defaultBootAskOpen();   break;
    case MENU_SQUELCH:  currentCmd = CMD_SQUELCH;   break;
    case MENU_HELP:
      // Full-page document; it returns to the list it was opened from.
      helpParentCmd = (parentCmd == CMD_RADIO) ? CMD_RADIO : CMD_MENU;
      currentCmd = CMD_HELP;
      break;
    case MENU_VOLUME:   currentCmd = CMD_VOLUME;    break;
    // R191: 网络电视已从主菜单移到「网络播放」桌面（NETPLAY_TV_ROW），
    // 入口见 clickNetPlay()；这里不再单独占一行。
    case MENU_VFO:      clickVfo(shortPress);       break;

    case MENU_FREQENTRY:
      freqEntryBuf[0] = 0;
      freqEntrySel = 0;
      currentCmd = CMD_FREQENTRY;
      break;

    case MENU_MEMORY:
      // 存储电台 returns to whichever menu it was opened from (main or 收音机).
      memParentCmd = (parentCmd == CMD_RADIO) ? CMD_RADIO : CMD_MENU;
      memMenuUi = false;
      memSaveUi = false;
      memMoveUi = false;
      memMoveFrom = -1;
      memConfirmUi = false;
      currentCmd = CMD_MEMORY;
      newMemory.freq  = currentFrequency;
      newMemory.mode  = currentMode;
      newMemory.band  = bandIdx;
      doMemory(0);
      break;

    case MENU_SOFTMUTE:
      // No soft mute in FM mode
      if(currentMode!=FM) currentCmd = CMD_SOFTMUTE;
      break;

    case MENU_AVC:
      // No AVC in FM mode
      if(currentMode!=FM) currentCmd = CMD_AVC;
      break;

    case MENU_SCAN:
      // Run a band scan around current frequency with the same
      // step as scale resolution (10kHz for AM, 100kHz for FM)
      currentCmd = CMD_SCAN;
      clickScan(true);
      break;
  }
}

static void doSettings(int16_t enc)
{
  settingsIdx = wrap_range(settingsIdx, enc, 0, LAST_ITEM(settings));
}

static void clickSettings(int cmd, bool shortPress)
{
  // No command yet
  currentCmd = CMD_NONE;

  switch(cmd)
  {
    case MENU_BRIGHTNESS: currentCmd = CMD_BRT; break;
    case MENU_CALIBRATION:
      if(isSSB()) currentCmd = CMD_CAL;
      break;
    case MENU_BATTERYCAL: currentCmd = CMD_BATTCAL; break;
    case MENU_THEME:      currentCmd = CMD_THEME;      break;
    case MENU_UI:         currentCmd = CMD_UI;         break;
    case MENU_RDS:        currentCmd = CMD_RDS;        break;
    case MENU_DATETIME:
      dateTimeInit();
      currentCmd = CMD_DATETIME;
      break;
    case MENU_ZOOM:       currentCmd = CMD_ZOOM;       break;
    case MENU_SCROLL:     currentCmd = CMD_SCROLL;     break;
    case MENU_ENCODER:    currentCmd = CMD_ENCODER;    break;
    case MENU_STANDBYTIMER: currentCmd = CMD_STBYTIMER; break;
    case MENU_OFFTIMER:
      if(shortPress) receiverShutdown();
      else currentCmd = CMD_OFFTIMER;
      break;
    case MENU_SLEEP:      currentCmd = CMD_SLEEP;      break;
    case MENU_SLEEPMODE:  currentCmd = CMD_SLEEPMODE;  break;
    case MENU_UTCOFFSET:  currentCmd = CMD_UTCOFFSET;  break;
    case MENU_USBMODE:    currentCmd = CMD_USBMODE;    break;
    case MENU_TCPMODE:    currentCmd = CMD_TCPMODE;    break;
    case MENU_BLEMODE:
      bleModeMenuIdx = bleModeIdx;
      currentCmd = CMD_BLEMODE;
      break;
    case MENU_WIFIMODE:
      // 光标从当前模式开始，旋转选中，点按执行。
      wifiMenuIdx = wifiModeIdx;
      currentCmd = CMD_WIFIMODE;
      break;
    case MENU_FM_REGION:  currentCmd = CMD_FM_REGION; break;
    case MENU_FM_STEREO:  currentCmd = CMD_FM_STEREO; break;
    case MENU_DSP_PATCHES: currentCmd = CMD_DSP_PATCHES; break;
    case MENU_ABOUT:      currentCmd = CMD_ABOUT;     break;
#if RADIO_FW_UPDATE_MENU
    case MENU_UPDATEFW:
      updateFwIdx = 0;
      currentCmd = CMD_UPDATEFW;
      break;
#endif

    case MENU_LOADEIBI:
      // 没联网就先开临时连接（90 秒连不上自动恢复原设置），联网后由主循环
      // 调用 eibiTick() 开始下载。
      eibiRequestLoad();
      break;

    case MENU_EIBI_MANUAL:
      // 网页上传后立即换代并刷新当前频率；没台名时给出原因。
      eibiManual();
      break;
  }
}

static void doRadioMenu(int16_t enc)
{
  radioMenuIdx = wrap_range(radioMenuIdx, enc, 0, LAST_ITEM(radioMenuIds));
}

static void clickRadioMenu(bool shortPress)
{
  // Navigation is press-length agnostic, like the settings list: any click
  // enters the selected item, with the press length passed through so
  // dual-action items behave exactly as they do from the main menu. Leave
  // the list with the 返回 entry or the 10 s inactivity timeout.
  if(radioMenuIds[radioMenuIdx] == RADIO_MENU_BACK)
  {
    currentCmd = CMD_NONE;
    return;
  }

  clickMenu(radioMenuIds[radioMenuIdx], shortPress);
}

// 设置 sheet of the 网络播放 screens: rotation walks the rows, a click runs
// the selected action. A 1.5 s hold on the knob opens it.
enum
{
  PM_MAIN = 0,    // ←主页: back to the 网络播放 desktop (the source list)
  PM_RADIO,       // ←收音机: leave 网络播放 for the receiver, radio config on
  PM_VOL,         // volume sub-mode: rotate to adjust, click to finish
  PM_BRI,         // 亮度: the network screens' own brightness
  PM_BLANK,       // 熄屏: blank the panel, streaming keeps running
  PM_SLEEP,       // 休眠: stop the stream, deep sleep (long press to wake)
  PM_PLAY,
  PM_PLAYER,      // 播放界面: jump to the now-playing page of the current item
  PM_SEEK,        // 快进快退: ±5 s per detent, click / 5 s idle applies
  PM_LOOP,
  PM_THEME,       // 主题: the border colour of the network screens
  PM_AUDIO,       // 音频输出: MAX98357 直推 / PCM5102+NS4160（0 不驱动附加脚，1 驱动）
  PM_INFO,        // 文件属性: readout of the current file in the right pane
  PM_FAV,         // 收藏当前: add the playing station / track to 我的收藏
  PM_STOP,
  PM_HELP,        // usage / status sheet (the old bottom status bar)
  PM_SYSINFO,     // 系统信息: live resources / hardware readout in the right pane
  PM_LOG,         // 运行日志: last errors / failures in the right pane
  PM_REBOOT,      // 软重启: 确认框，默认「取消」，5 秒不动自动取消
  PM_SLEEPNOW,    // R577: 立即休眠: 确认框同软重启，确定后深睡（关 CPU、长按唤醒）
  PM_WIFI,        // WIFI 开关: 自动巡检连接状态，断了自动拉
  PM_BLE,         // R696: 蓝牙: 弹出选择框，直接调收音机蓝牙底层
  PM_CLOSE,
};
#define PLAYER_MENU_COUNT   23
#define PLAYER_MENU_VISIBLE 5
// R696: playerCfgUi 子模式 8 = 蓝牙选择框（1..7 是原有旋钮编辑态）。
#define PLAYER_CFG_BLE      8

// Hand the 快进快退 target to the player task and close the popup. Nothing is
// seeked for a source the popup reported as unsupported (stations / idle).
static void netSeekApply()
{
  if(playerSeekUi && !seekUnsupported && seekMoved)
    netRadioSeekTo(seekTarget);
  playerSeekUi = false;
  seekMoved = false;
  seekNote[0] = '\0';
}

// Leave 网络播放 for the receiver screen: the overlays are reset and the main
// loop switches the SI4732 back on / stops the stream. Used by the hold-menu's
// 收音机 entry.
void netPlayRestoreRadioWifi()
{
  if(!netPlayWifiForced) return;
  netPlayWifiForced = false;
  wifiModeIdx = netPlaySavedWifiMode;
  sysLog("wifi", "归还网络播放借用 mode=%d linked=%d",
         (int)wifiModeIdx, WiFi.status() == WL_CONNECTED ? 1 : 0);
  if(wifiModeIdx == NET_OFF)
  {
    // R650：恢复收音机「关」配置时同步关自动拉起——进网播时 netWifiSetAuto(true)
    // 设了 wifiAutoEnabled=true 并持久化，退出时若只 netStop() 关 WiFi 硬件，
    // 巡检 tick 见 wifiAutoEnabled=true + activeNetMode==NET_OFF 会强制 netInit
    // 把 WiFi 又拉回来（收音机 WiFi 配置是「关」却显示连接状态）。这里连自动
    // 拉起一起关，和 netWifiSetAuto(false) 一套逻辑：停巡检 + 持久化 + 真关。
    netWifiSetAuto(false);
    netStop();
  }
  // R191d: 原先这里还有 `else if(wifiModeIdx != NET_CONNECT || 未连接) netInit()`。
  // 保存模式默认是 NET_AP_CONNECT，导致每次退出网络播放（含从电视返回再退出）
  // 都 netInit() 把 STA 拆掉重连一次，用户看到「WiFi 断一下」。现在 WiFi 若仍
  // 连着就不动它——AP 热点开不开由 Network 的临时热点看门狗自行管理，不靠
  // 这次恢复。只有 NET_OFF 或真正掉线才需要处理，掉线时 netTick 会自动重连。
}

static void retToRadio()
{
  // Wi-Fi is restored by the main loop right after netRadioStop(), so the
  // stream task is shut down before the link disappears.
  netPlayDesktopReset();
  // The desktop's brightness belongs to the desktop: give the radio its own
  // value back before the radio screen is drawn again.
  ledcWrite(PIN_LCD_BL, currentBrt);
  currentCmd = CMD_NONE;
}

// 网络播放 brightness: 10..255 in steps of 5, applied at once. Stored in
// /netradio.cfg; the radio's own brightness is never touched.
static void netBrightnessStep(int enc)
{
  int value = netBrightness ? netBrightness : currentBrt;
  value = clamp_range(value, 5 * enc, 10, 255);
  netBrightness = (uint8_t)value;
  ledcWrite(PIN_LCD_BL, netBrightness);
}

// 循环 values: 0 一直循环 / 1 单曲循环 / 2 随机播放 / 3 顺序播放, wrapping like the other
// knob-edited rows. Applied per detent; the click at the end stores it.
static void netLoopStep(int enc)
{
  const int mode = wrap_range(netShareLoopMode(), enc, 0, NETSHARE_LOOP_ORDER);
  if(mode != netShareLoopMode()) netShareApplyLoopMode(mode);
}

// 熄屏 values: 0 = off, then 5..90 s in 5 s steps.
static void netBlankStep(int enc)
{
  const int idx = wrap_range(netBlankSec / 5, enc, 0, 18);
  netBlankSec = (uint16_t)idx * 5;
  if(netBlankSec) netBlankDue = millis() + (uint32_t)netBlankSec * 1000UL;
  else netPanelSet(false);
}

// 休眠 values: 0 = off, 1 min, then 5..300 min in 5 min steps.
static uint16_t netSleepValue(int idx)
{
  if(idx <= 0) return(0);
  if(idx == 1) return(1);
  return((uint16_t)(idx - 1) * 5);
}

static int netSleepIndex(uint16_t minutes)
{
  if(!minutes) return(0);
  if(minutes <= 1) return(1);
  return(minutes / 5 + 1);
}

static void netSleepStep(int enc)
{
  const int idx = wrap_range(netSleepIndex(netSleepMin), enc, 0, 61);
  netSleepMin = netSleepValue(idx);
  if(netSleepMin) netSleepDue = millis() + (uint32_t)netSleepMin * 60000UL;
}

// 休眠 expiry: stop the stream and switch the whole unit off into the lowest
// power state the hardware has -- the same deep sleep as a long knob press.
// Waking is a long press and a full restart, so the receiver comes back on the
// stored band and volume. Never returns.
static void netSleepNow()
{
  netPanelSet(false);
  netRadioStop();
  standbySleepEnter();
}

// 异步目录读取的结果:成功时切到第一页,失败时提示。返回 true = 需要重画。
bool netShareLoadingTick()
{
  // R647 审查修复（M11）：Subsonic 歌单后台读取结果轮询（与下面目录读取同一
  // 模式）。返回 true 时 ats-mini.ino 同样置 needRedraw+playUiForceFull，绕过
  // R329/R473 的节流，数据就绪这一帧必上屏（R573 的教训对列表页同样成立）。
  if(subOpenLoading)
  {
    const int sub = subsonicOpenPlaylistPoll();
    if(sub)
    {
      subOpenLoading = false;
      if(sub == 1)
      {
        deskHintUntil = 0;            // 撤掉「读取曲目…」提示
        subsonicPlaylist = subOpenIdx;
        subsonicLevel = 1;
        subsonicCursor = 0;
      }
      else
        setDeskHint("歌单读取失败：详见运行日志", 6000);
      return(true);
    }
  }
  if(!shareLoading) return(false);
  netShareDbgMark(110);
  const int r = netShareBrowsePoll();
  netShareDbgMark(111);
  if(r == 0) return(false);            // 后台还在读取
  shareLoading = false;
  if(r == 1)
  {
    // 目录已经读出来: 立刻撤掉"Samba…（最长约20秒）"这类等待提示,
    // 不再让它挂满 20 多秒.
    deskHintUntil = 0;
    sysLog("dbg", "界面列表 项%d 堆%uKB", netShareEntryCount(),
           (unsigned)(ESP.getFreeHeap() / 1024));
    netShareDbgMark(112);
    shareGotoPage(0);
    netShareDbgMark(113);
  }
  else
    setDeskHint("打开目录失败");
  return(true);
}

// Countdowns of the two timers, ticked from the main loop while the 网络播放
// desktop is up. Returns true when the screen has to be redrawn.
bool netPlayTimersTick()
{
  // A new playback failure opens the 播放失败 sheet once (it then stays up
  // until the knob is clicked). Any open menu is closed so the sheet is not
  // drawn under a half-finished overlay.
  static uint32_t failSeen = 0;
  const uint32_t failNow = netRadioFailSerial();
  if(failNow != failSeen)
  {
    failSeen = failNow;
    failInfoUi = true;
    playerMenuUi = false;
    playerVolUi = false;
    playerCfgUi = 0;
    helpUi = false;
    return(true);
  }
  // R146：播放失败页弹出来之后，如果这次请求最终又出声了（连接慢、重试成功），
  // 把失败页收掉，避免「错误页 + 正在播放」同时出现。
  static uint32_t failClearSeen = 0;
  const uint32_t failClearNow = netRadioFailClearSerial();
  if(failClearNow != failClearSeen)
  {
    failClearSeen = failClearNow;
    if(failInfoUi)
    {
      failInfoUi = false;
      return(true);
    }
  }
  // A podcast episode count arrived from the background probe: the group list
  // shows it immediately, without waiting for the next knob turn.
  static uint32_t podCountSeen = 0;
  const uint32_t podCountNow = podcastCountSerial();
  if(podCountNow != podCountSeen)
  {
    podCountSeen = podCountNow;
    return(true);
  }
  // The 播客 episode list marks the episode on air; a skip or the automatic
  // next episode has to move that marker without waiting for a knob turn.
  static int podPlayingSeen = -1;
  const int podPlayingNow = podcastPlaying();
  if(podPlayingNow != podPlayingSeen)
  {
    podPlayingSeen = podPlayingNow;
    return(true);
  }
  // 快进快退 popup: five seconds without input applies the position.
  if(playerSeekUi && (uint32_t)(millis() - seekAt) >= 5000)
  {
    netSeekApply();
    return(true);
  }
  // Entry prompt: open the desktop as soon as Wi-Fi is up, or after 5 s.
  if(enterWaitUi)
  {
    if(WiFi.status() == WL_CONNECTED ||
       (uint32_t)(millis() - enterWaitAt) >= 5000)
    {
      enterWaitUi = false;
      return(true);
    }
    return(false);
  }
  if(netWakeRedraw)
  {
    netWakeRedraw = false;
    return(true);
  }
  // R191aq: 电视播放期间不自动熄屏——直播画面要一直亮着。这里只挡「熄屏倒
  // 计时到点自动关屏」，侧栏手动选「熄屏」走 netPanelSet(true) 仍然有效。
  // 退出电视后从当前时刻重新起算，避免倒计时在这期间走完、一退出来就黑屏。
  static bool tvBlankGuard = false;
  const bool tvLive = netTvActive();
  if(tvBlankGuard && !tvLive) netBlankKick();
  tvBlankGuard = tvLive;
  if(!tvLive && netBlankSec && !netPanelOff && (int32_t)(millis() - netBlankDue) >= 0)
  {
    netPanelSet(true);       // panel off, the stream keeps playing
    return(true);
  }
  if(netSleepMin && (int32_t)(millis() - netSleepDue) >= 0)
  {
    netSleepMin = 0;
    netSleepNow();
    return(true);
  }
  // R245（2026-12-03）：撤销 R241 的"每秒整屏重绘系统信息页"。
  // R241 靠 return(true) 让主循环整屏重绘这一页，实测这一帧要 600ms（40 个
  // String + 中文逐字折行 + 一堆 WiFi/堆 API，160MHz 下），等于每秒堵播放
  // 主循环 0.6 秒。改由 netSysInfoFastTick() 每秒只局部刷 pane 文字区（tft
  // 直画、不整屏 fillSprite/pushSprite），数据照样实时，但不再卡播放。
  return(false);
}

// 文件属性 / 系统信息 / 运行日志 / 使用说明 互斥：一次只显示一页。
// 如果两页同时为真，返回一步后会露出上一次残留的那一页。
static void closeReadouts()
{
  playerInfoUi = false;
  playerSysUi = false;
  playerLogUi = false;
  helpUi = false;
}

// R656: 网络播放「播放/暂停」那一格的动作，抽成公共函数，供 Web 调试页控制按钮
// 共用同一份实现（网页与设备菜单不再各写一套、行为分叉）。
// 播放中→切换暂停/恢复；电台停了→重启电台；Subsonic→重启曲目；空闲→重启当前文件。
void netPlayerMenuPlay()
{
  if(netRadioState() == NETRADIO_PLAYING)
    netRadioTogglePause();
  else if(netRadioCurrent() >= 0)
    netRadioToggle(netRadioCurrent());   // station stopped: restart it
  else if(subsonicPlayingTrack() >= 0)
    subsonicPlayTrack(subsonicPlayingTrack());  // restart the track
  else
    netShareSkip(0);                     // idle: restart the current file
}

// R656: 网络播放「停止播放」的动作，抽成公共函数供 Web 停止按钮共用。
// 停流 + 关掉播放相关界面 + 回收空闲浏览任务；只清播放状态、保留网盘列表（R54）。
void netPlayerMenuStop()
{
  netRadioStop();
  playerMenuUi = false;
  playerVolUi = false;
  playerUi = false;
  // 停止后回收空闲的浏览任务(8KB 栈)；浏览器已关闭时连列表一起释放。
  // 必须先记住停止前的 shareUi——若当时人在播放页（shareUi 为 false），
  // trim 会把列表一起释放，再置 shareUi=true 会得到「空目录+残留标题」假浏览器（R50）。
  {
    const bool hadShare = shareUi;
    // 停止播放只清播放状态，不动浏览列表：只要网盘还开着就把列表留着（R54）。
    netShareTrimMemory(hadShare || netShareActiveBackend() != 0);
    if(!subsonicUi && !stationUi && !podcastUi && subsonicPlayingTrack() < 0 &&
       hadShare && netShareEntryCount() > 0)
      shareUi = true;
  }
}

static void activatePlayerMenu()
{
  switch(playerMenuIdx)
  {
    case PM_MAIN:
      // Back to the 网络播放 desktop (the screen entered from the main menu);
      // the stream keeps playing, only the overlays are closed.
      netPlayDesktopReset();
      break;
    case PM_VOL:
      playerVolUi = true;
      setDeskHint("旋转调音量，点击完成", 4000);
      break;
    case PM_BLE:
      // R696: 弹出蓝牙选择框（比音量框大、一次列出全部模式），旋转选、
      // 点击执行；执行直接调收音机蓝牙底层 bleInit()，不另写蓝牙底层，
      // 也不把收音机那边的菜单挪过来（那边原样保留）。
      playerCfgUi = PLAYER_CFG_BLE;
      netBleSel = bleModeIdx;
      setDeskHint("旋转选蓝牙，点击执行", 4000);
      break;
    case PM_BRI:
      playerCfgUi = 3;
      setDeskHint("旋转调亮度，点击完成", 4000);
      break;
    case PM_BLANK:
      playerCfgUi = 1;
      setDeskHint("旋转调熄屏秒数，点击完成", 4000);
      break;
    case PM_SLEEP:
      playerCfgUi = 2;
      setDeskHint("旋转调休眠分钟，点击完成", 4000);
      break;
    case PM_RADIO:
      // Back to the receiver: leaving CMD_NETPLAY powers the SI4732 again and
      // stops the stream (see the desktop/radio hand-over in the main loop).
      retToRadio();
      break;
    case PM_PLAY:
      netPlayerMenuPlay();   // R656: 抽成公共函数，菜单与 Web 控制按钮共用同一份
      break;
    case PM_PLAYER:
      // 播放界面: jump straight to the now-playing page of whatever is playing
      // (or paused) — 播客 / 网盘 / 推流 / 电台 all share that page. Closing the
      // list overlays first, because they are drawn before playerUi.
      playerMenuUi = false;
      playerVolUi = false;
      playerCfgUi = 0;
      // R709: 蜻蜓FM 也是网络电台，正在播它时「播放界面」同样不能弹出来。
      if(netRadioState() != NETRADIO_IDLE &&
         netRadioFileOwner() != NETRADIO_OWNER_NONE &&
         netRadioFileOwner() != NETRADIO_OWNER_QTMFM)
      {
        stationUi = false;
        podcastUi = false;
        subsonicUi = false;
        shareUi = false;
        // R144：连接列表（ncUiKind）在 drawNetPlayPane 里比 playerUi 先判断，
        // 只清 shareUi 会让「播放界面」被账号列表挡住，看着像点了没反应。
        ncUiKind = -1;
        // 其余会盖住播放页的覆盖层（蜻蜓、最近、收藏、搜索）一起收起。
        qtfmUi = false;
        recentUi = false;
        favUi = false;
        searchUi = false;
        closeReadouts();
        netPlayerEnter();
      }
      else
        setDeskHint("当前没有播放器在播放", 4000);
      break;
    case PM_SEEK:
    {
      // Snapshot the position; the popup then only moves the target. Stations
      // are live streams without a duration, so explain instead of seeking.
      playerMenuUi = false;
      playerVolUi = false;
      playerCfgUi = 0;
      playerSeekUi = true;
      seekAt = millis();
      seekMoved = false;
      seekUnsupported = true;
      seekTarget = 0;
      seekDuration = 0;
      seekNote[0] = '\0';
      if(netRadioCurrent() >= 0)
        strlcpy(seekNote, "网络电台不支持操作", sizeof(seekNote));
      else if(netRadioState() != NETRADIO_PLAYING ||
              netRadioFileOwner() == NETRADIO_OWNER_NONE)
        strlcpy(seekNote, "没有正在播放的音频", sizeof(seekNote));
      else
      {
        uint32_t dur = netRadioDuration();
        const uint32_t bitrate = netRadioBitRate();
        // Some files carry no duration header; size / bitrate is a good enough
        // upper bound for the popup (the seek itself is byte based).
        if(!dur && bitrate && netRadioFileSize())
          dur = (uint32_t)((uint64_t)netRadioFileSize() * 8 / bitrate);
        if(dur < 5 || bitrate == 0)
          strlcpy(seekNote, "时长未知，无法快进", sizeof(seekNote));
        else
        {
          seekUnsupported = false;
          seekDuration = dur;
          seekTarget = netRadioElapsed();
          if(seekTarget > dur - 5) seekTarget = dur - 5;
        }
      }
      break;
    }
    case PM_LOOP:
      // Knob-edited like 音量 / 亮度: rotate to pick the mode, click to finish.
      playerCfgUi = 4;
      setDeskHint("旋转选循环模式，点击完成", 4000);
      break;
    case PM_THEME:
      // Border colour of the 网络播放 screens: 赤橙黄绿青蓝紫.
      playerCfgUi = 5;
      setDeskHint("旋转选边框颜色，点击完成", 4000);
      break;
    case PM_AUDIO:
      // 音频输出: 两种板型的供电/静音/功放使能脚不同，切换当场生效。
      playerCfgUi = 6;
      setDeskHint("旋转选板型，点击完成", 4000);
      break;
    case PM_INFO:
      // Close the sheet and show the properties in the right pane. They stay
      // there until the knob is clicked again (see clickNetPlay); rotating
      // scrolls when the list is longer than one screen.
      playerMenuUi = false;
      playerVolUi = false;
      playerCfgUi = 0;
      closeReadouts();
      // g108：不再清 searchUi——点击关闭由 clickNetPlay 的浮层分支先收
      //（它排在搜索页分支之前），显示由 drawNetPlayDesktop 的读数页让位处理。
      // 保住 searchUi，关闭属性页后原样回搜索页（阿龙：光标停在搜索结果上
      // 看电台属性，看完还在搜索页）。
      playerInfoUi = true;
      fileInfoTop = 0;
      break;
    case PM_FAV:
    {
      // 收藏当前：电台存台名 + 台 URL；在线曲目存完整 URL（Subsonic 查询串、
      // WebDAV 地址都原样留着）；Samba 文件存共享内路径，重播时由
      // netSharePlayFav() 走 SMB 连接打开。
      playerMenuUi = false;
      playerVolUi = false;
      playerCfgUi = 0;

      const char *label = nullptr;
      const char *path = nullptr;
      int kind = NETRADIO_OWNER_NONE;
      char favLabelBuf[FAV_LABEL_LEN];
      char favPathBuf[FAV_PATH_LEN];   // 共享文件浏览时现拼共享内路径

      // 光标优先：列表里选中的条目不用先播放就能收藏。电台列表、播客节目
      // 列表、最近播放都一样；没有打开的列表时才退回「正在播放的那一路」。
      if(stationUi && stationCursor >= 0 && stationCursor < netRadioCount())
      {
        label = netRadioName(stationCursor);
        path = netRadioUrl(stationCursor);
      }
      else if(podcastUi && podcastLevel == 1)
      {
        // 播客页浏览时也能收藏：光标停在某一集上就存那一集的 RSS 音频地址，
        // 不必先点开播放（原来只认「正在播放的电台/文件」，所以弹
        // 「当前没有可收藏的内容」）。
        int item = -1;
        if(podcastEpisodeRowKind(podcastCursor, &item) == 0)
        {
          label = podcastTitle(item);
          path = podcastItemUrl(item);
          kind = NETRADIO_OWNER_PODCAST;
        }
      }
      else if(recentUi && recentCursor >= 0 && recentCursor < recentCount())
      {
        label = recentLabel(recentCursor);
        path = recentPath(recentCursor);
        kind = recentKind(recentCursor);
        // 共享文件在「最近播放」里存的是共享内路径（没有协议前缀），收藏
        // 要按 Samba 记，回放才走 netSharePlayFav()。
        if(kind == NETRADIO_OWNER_SHARE && path && strncmp(path, "http", 4) != 0)
          kind = FAV_KIND_SMB;
      }
      else if(shareUi)
      {
        // 共享文件浏览：不用先播放就能收藏。Samba 存共享内路径（回放走
        // netSharePlayFav），WebDAV 存拼好的完整 URL（与播放时同一套编码）。
        int item = -1;
        int backend = 0;
        if(shareRowKind(shareCursor, &item) == 0 &&
           netShareEntryFavPath(item, &backend, favPathBuf, sizeof(favPathBuf)))
        {
          const char *nm = netShareEntryName(item);
          if(nm && nm[0] && netShareExtSupported(nm))
          {
            label = nm;
            path = favPathBuf;
            kind = (backend == NETSHARE_SMB) ? FAV_KIND_SMB
                                             : NETRADIO_OWNER_SHARE;
          }
        }
      }
      else if(netRadioCurrent() >= 0)
      {
        label = netRadioName(netRadioCurrent());
        path = netRadioUrl(netRadioCurrent());
      }
      else if(netRadioState() != NETRADIO_IDLE && netRadioFileLabel()[0])
      {
        label = netRadioFileLabel();
        kind = netRadioFileOwner();
        if(kind == NETRADIO_OWNER_SHARE && netRadioFileUrl()[0] == '\0')
        {
          kind = FAV_KIND_SMB;       // Samba 只有共享内路径，没有 http URL
          path = netRadioFilePath();
        }
        else
          path = netRadioFileUrl();
      }

      if(!label || !label[0] || !path || !path[0])
      {
        setDeskHint("当前没有可收藏的内容", 4000);
        break;
      }
      strlcpy(favLabelBuf, label, sizeof(favLabelBuf));
      const int r = favAdd(kind, favLabelBuf, path);
      char hint[80];
      if(r == 0)
      {
        snprintf(hint, sizeof(hint), "已收藏：%s", favLabelBuf);
        setDeskHint(hint, 5000);
      }
      else if(r == 1) setDeskHint("已经在收藏里了", 4000);
      else if(r == 2)
      {
        snprintf(hint, sizeof(hint), "收藏已满（%d 条），先删掉一些", (int)FAV_MAX);
        setDeskHint(hint, 5000);
      }
      else            setDeskHint("这个条目没法收藏", 4000);
      break;
    }
    case PM_HELP:
      playerMenuUi = false;
      playerVolUi = false;
      helpPage = 0;
      closeReadouts();
      helpUi = true;
      break;
    case PM_SYSINFO:
      // Live system readout in the right pane, like 文件属性 but refreshed by
      // the main loop while it is on screen (旋转翻看, 点击关闭).
      playerMenuUi = false;
      playerVolUi = false;
      playerCfgUi = 0;
      closeReadouts();
      // g108：同 PM_INFO——保住 searchUi，系统信息页看关闭后回搜索页。
      playerSysUi = true;
      sysInfoTop = 0;
      break;
    case PM_LOG:
      playerMenuUi = false;
      playerVolUi = false;
      playerCfgUi = 0;
      closeReadouts();
      // g108：同 PM_INFO——保住 searchUi，日志页关闭后回搜索页。
      playerLogUi = true;
      logTop = 0;
      break;
    case PM_REBOOT:
      // 收起面板再弹确认框，避免「设置」盖在框上。
      playerMenuUi = false;
      playerVolUi = false;
      playerCfgUi = 0;
      rebootAskOpen();
      break;
    case PM_SLEEPNOW:
      // R577: 收起面板再弹「立即休眠」确认框，同软重启样式。
      playerMenuUi = false;
      playerVolUi = false;
      playerCfgUi = 0;
      sleepAskOpen();
      break;
    case PM_WIFI:
      // 弹窗口里旋转开关、点击确认。进入时用持久化的状态做初值。
      wifiAutoState = netWifiAutoState();
      playerCfgUi = 7;
      setDeskHint("旋转选开/关，点击完成", 4000);
      break;
    case PM_CLOSE: playerMenuUi = false; break;
    case PM_STOP:
      netPlayerMenuStop();   // R656: 抽成公共函数，菜单与 Web 停止按钮共用同一份
      break;
  }
}

// 进入播放页前记下当前层级，返回时据此只退一级。
static void netPlayerEnter()
{
  playerBackMask = (shareUi ? 1 : 0) | (stationUi ? 2 : 0) |
                   (podcastUi ? 4 : 0) | (subsonicUi ? 8 : 0) |
                   (tvUi ? 16 : 0);   // R191k: bit4 = 电视频道列表
  // R191ai / R191ar: 进入电视播放窗，左侧栏光标默认仍落在「音量」（现为索引 1）。
  if(playerBackMask & 16)
  {
    tvBarSel = 1;
    tvBarEditing = false;
  }
  playerUi = true;
}

// 编码器加速（R82）：enca 是驱动按转速放大后的格数。慢转返回 1 格，快转返回
// 多格；方向一律以 enc 为准，防止回弹时符号不一致把光标顶回去。
static int netStep(int16_t enc, int16_t enca)
{
  const int a = (int)enca;
  if(a == 0 || (a > 0) != (enc > 0) || abs(a) < abs((int)enc)) return(enc);
  return(a);
}

// 只读页（系统信息 / 运行日志 / 文件属性，R81）：慢转逐行，快转一次翻一屏。
static int netPageStep(int16_t enc, int16_t enca, int rows)
{
  if(abs((int)enca) > abs((int)enc)) return(enc > 0 ? rows : -rows);
  return(enc);
}

static void doNetPlay(int16_t enc, int16_t enca)
{
  // Panel blanked by the 熄屏 timer: the first knob movement only wakes it.
  if(netPanelOff)
  {
    netPanelSet(false);
    return;
  }

  // R549: 首次进网播时 WiFi 从关到开，enterWaitUi 会显示"正在打开WiFi连接"
  // 提示页(最多 5 s)。此前旋钮操作其实已经生效，但 drawNetPlayDesktop 在
  // 提示页直接 return、画面不刷新，表现为"第一次进网播要转两下才有动作"。
  // 用户在提示页期间就转旋钮 = 要直接操作，立即结束提示页，让这一下可见。
  if(enterWaitUi)
  {
    enterWaitUi = false;
    enterWaitAt = 0;
  }

  // 播放失败 is read-only; 使用说明 flips between its two pages with the knob.
  if(failInfoUi) return;

  // Knob movement counts as activity for the 熄屏 countdown.
  netBlankKick();

  const int step = netStep(enc, enca);
  // 数值行（音量 / 亮度 / 熄屏 / 休眠 / 循环 / 主题 / 快进快退）不跟随「滚动
  // 方向」：分派处为了让列表和收音机一致取过一次负号，这里再还原一次，得到
  // 物理转向 —— 顺时针永远是加数字、是快进，逆时针永远是减、是快退。
  const int numStep = -scrollDirection * step;

  if(helpUi)
  {
    if(enc) helpPage ^= 1;
    return;
  }

  // 文件属性: rotating scrolls the list, a click closes it (clickNetPlay).
  if(playerInfoUi)
  {
    if(enc)
    {
      // 慢转逐行，快转一次翻一屏（R81）。
      // 顺时针（enc>0）内容往上走，和所有列表方向一致。
      fileInfoTop -= netPageStep(enc, enca, 5);
      if(fileInfoTop < 0) fileInfoTop = 0;
      if(fileInfoTop >= fileInfoCount)
        fileInfoTop = fileInfoCount > 0 ? fileInfoCount - 1 : 0;
    }
    return;
  }

  // 系统信息: the knob scrolls, a click closes it.
  if(playerSysUi)
  {
    if(enc)
    {
      sysInfoTop -= netPageStep(enc, enca, 5);
      if(sysInfoTop < 0) sysInfoTop = 0;
      if(sysInfoTop >= sysInfoCount)
        sysInfoTop = sysInfoCount > 0 ? sysInfoCount - 1 : 0;
    }
    return;
  }

  // 运行日志: the knob scrolls, a click closes it.
  if(playerLogUi)
  {
    const int total = sysLogCount();
    if(enc)
    {
      logTop -= netPageStep(enc, enca, 5);
      if(logTop < 0) logTop = 0;
      if(logTop >= total) logTop = total > 0 ? total - 1 : 0;
    }
    return;
  }

  // 快进快退: ±5 s per detent. Forward stops 5 s before the end (and says so);
  // backward can reach the start. Unsupported sources ignore the knob.
  if(playerSeekUi)
  {
    if(enc && !seekUnsupported)
    {
      // 快进快退是数值调节，不跟随「滚动方向」：顺时针永远是往前。
      const int32_t maxPos = (int32_t)seekDuration - 5;
      int32_t t = (int32_t)seekTarget + (int32_t)numStep * 5;
      if(t > maxPos)
      {
        t = maxPos;
        if(numStep > 0) strlcpy(seekNote, "到最后了", sizeof(seekNote));
      }
      else if(t < 0)
        t = 0;
      if(numStep < 0) seekNote[0] = '\0';
      seekTarget = (uint32_t)(t < 0 ? 0 : t);
      seekMoved = true;
      seekAt = millis();
    }
    return;
  }

  // Control menu: sub-modes first, otherwise the knob walks the rows.
  if(playerMenuUi)
  {
    playerMenuAt = millis();   // any knob movement keeps the menu open
    if(playerVolUi)
    {
      // 音量不跟随「滚动方向」（和收音机一致：顺时针永远是变大）。
      int v = netRadioVolume() + numStep;
      if(v < 0) v = 0;
      if(v > NETRADIO_VOL_MAX) v = NETRADIO_VOL_MAX;
      if(v != netRadioVolume()) netRadioApplyVolume(v);
      return;
    }
    if(playerCfgUi == 1)
    {
      netBlankStep(numStep);
      return;
    }
    if(playerCfgUi == 2)
    {
      netSleepStep(numStep);
      return;
    }
    if(playerCfgUi == 3)
    {
      netBrightnessStep(numStep);
      return;
    }
    if(playerCfgUi == 4)
    {
      netLoopStep(numStep);
      return;
    }
    if(playerCfgUi == 5)
    {
      // 主题: step through 赤橙黄绿青蓝紫, applied on the next draw.
      int t = netRadioTheme() + numStep;
      t %= NETRADIO_THEME_COUNT;
      if(t < 0) t += NETRADIO_THEME_COUNT;
      netRadioSetTheme(t);
      return;
    }
    if(playerCfgUi == 6)
    {
      // 音频输出: 两种板型来回切，立即生效（切到静音态，下一轮按播放状态上电）。
      int b = netRadioBoard() + numStep;
      b %= 2;
      if(b < 0) b += 2;
      netRadioSetBoard(b);
      return;
    }
    if(playerCfgUi == 7)
    {
      // WIFI 开关: 两种状态来回切，旋转立即更新弹窗口显示。
      if(numStep > 0) wifiAutoState = true;
      else if(numStep < 0) wifiAutoState = false;
      return;
    }
    if(playerCfgUi == PLAYER_CFG_BLE)
    {
      // R696: 蓝牙选择框里旋转只在 bleModeDesc[] 内移动光标，不立刻生效。
      const int n = getTotalBluetoothModes();
      int s = (int)netBleSel + numStep;
      s %= n;
      if(s < 0) s += n;
      netBleSel = (uint8_t)s;
      return;
    }

    // 设置菜单的行走方向和外面的列表保持一致：顺时针转，选中项往上走。
    playerMenuIdx = wrap_range(playerMenuIdx, -step, 0, PLAYER_MENU_COUNT - 1);
    // Keep the selected row inside the visible window.
    if(playerMenuIdx < playerMenuTop) playerMenuTop = playerMenuIdx;
    if(playerMenuIdx >= playerMenuTop + PLAYER_MENU_VISIBLE)
      playerMenuTop = playerMenuIdx - PLAYER_MENU_VISIBLE + 1;
    return;
  }

  // R167：最近播放 / 我的收藏这两张列表，在 drawNetPlayPane 里排在 playerUi
  // 之前画（recentUi 5382 / favUi 5384，先于 playerUi 5386），且点播后故意
  // 不清自身 Ui 标志——R166 要留在列表页顶部显示信息条。于是 recentUi/favUi
  // 与 playerUi 会同时为 true：画面是列表，但若旋钮分派把 playerUi 放前面，
  // 一转就走 playerUi 的切歌分支（subsonicPlayTrack / netShareSkip），表现为
  // 「旋到哪首播哪首」。所以这两张列表的光标处理必须排在 playerUi 之前，与
  // 绘制顺序一致——列表可见时旋钮只移光标；进了播放页（recentUi/favUi 已
  // false）才轮到 playerUi 切歌。（蜻蜓台表点播不设 playerUi，播客/网点播
  // 后会清自身标志，都不受影响。）
  // 最近播放: only moves the cursor; a click starts the item.
  if(recentUi)
  {
    const int n = recentCount();
    if(n > 0)
    {
      recentCursor -= step;
      if(recentCursor < 0) recentCursor = 0;
      if(recentCursor >= n) recentCursor = n - 1;
    }
    return;
  }

  // 我的收藏: only moves the cursor; a click starts the item.
  if(favUi)
  {
    const int n = favCount();
    if(n > 0)
    {
      favCursor -= step;
      if(favCursor < 0) favCursor = 0;
      if(favCursor >= n) favCursor = n - 1;
    }
    return;
  }

  // Now-playing screen: the knob skips to the previous / next track, for the
  // Samba/WebDAV queue and for a Subsonic track alike (same behaviour as the
  // 设置 sheet's 上一曲 / 下一曲 rows).
  // (Volume lives in the hold-menu, so the knob is free for track changes.)
  // 搜索页开着时（含刚在结果里点播了一台的情况），转动必须留给搜索页的
  // 光标，不能落到播放页的"上一首/下一首"。退出搜索页后 playerUi 才接管。
  if(playerUi && !searchUi)
  {
    if(enc == 0) return;
    // R191ar: 电视播放窗左侧栏光标交互。非编辑态旋转在六项间移动光标
    // （换台→音量→亮度→偏→返回→主页，与视觉顺序一致）；选中「换台」短按进入
    // 编辑态后，旋转即可在组内切频道（代号变绿表示可调）。「偏」编辑态按 0.1 秒步进调音频偏移。
    if((playerBackMask & 16) && netTvActive())
    {
      if(tvBarEditing)
      {
        // 编辑态：顺时针永远是加数值，和设置面板口径一致。
        if(tvBarSel == 1)   // 音量（R191ar：索引随视觉顺序调整）
        {
          int v = netRadioVolume() + numStep;
          if(v < 0) v = 0;
          if(v > NETRADIO_VOL_MAX) v = NETRADIO_VOL_MAX;
          if(v != netRadioVolume()) netRadioApplyVolume(v);
        }
        else if(tvBarSel == 2)  // 亮度
          netBrightnessStep(numStep);
        else if(tvBarSel == 3)  // 偏：音频偏移，±3.0 秒，0.1 秒一档（R191az）
        {
          int off = netRadioAudioOffset() + numStep;
          if(off < -30) off = -30;
          if(off > 30) off = 30;
          netRadioSetAudioOffset((int8_t)off);
          // R191az: 正偏移=视频延后（等效音频提前），同步视频延迟队列。
          netTvVideoDelayApplyOffset((int8_t)off);
        }
        else if(tvBarSel == 0)  // 换：组内切频道
        {
          const int n = netTvGroupChannelCount(tvGroup);
          if(n <= 0) return;
          int pos = 0;
          for(int i = 0; i < n; i++)
            if(netTvChannelInGroup(tvGroup, i) == netTvCurrentChannel()) { pos = i; break; }
          pos = wrap_range(pos, step, 0, n - 1);
          const int idx = netTvChannelInGroup(tvGroup, pos);
          tvCursor = idx;
          if(idx >= 0 && idx != netTvCurrentChannel()) netTvPlayChannel(idx);
        }
        return;
      }
      tvBarSel = (int8_t)wrap_range(tvBarSel, -step, 0, 5);   // R191au: 六项（删熄屏）
      return;
    }
    // 旋钮动作跟着「这一页是从哪个列表进来的」走，而不是跟着当前有没有声音走。
    // 播客/Subsonic 的节目如果是 HE-AAC 之类解不了，播放失败后 owner 会归零，
    // 老逻辑就掉到最后一行 netShareSkip()，把上次浏览 Samba/WebDAV 留下的
    // 队列翻出来放歌——用户看到的就是「一转就跑到别的音乐上去」。
    const int owner = netRadioFileOwner();
    if(owner == NETRADIO_OWNER_PODCAST ||
       ((playerBackMask & 4) && podcastCount() > 0))
    {
      podcastSkip(-step);
      return;
    }
    if(owner == NETRADIO_OWNER_SUBSONIC || subsonicPlayingTrack() >= 0 ||
       (playerBackMask & 8))
    {
      int next = subsonicPlayingTrack() - step;
      if(subsonicPlayingTrack() < 0) next = subsonicCursor - step;   // 刚播失败
      if(next >= 0 && next < subsonicTrackCount())
      {
        subsonicPlayTrack(next);
        subsonicCursor = subsonicPlayingTrack() >= 0 ? subsonicPlayingTrack()
                                                     : next;
      }
      return;
    }
    // 只有确实是从网盘进来（或网盘文件真的在播）才让旋钮切网盘队列。
    if((playerBackMask & 1) || owner == NETRADIO_OWNER_SHARE)
      netShareSkip(-step);
    return;
  }

  // 选连接：只移动光标，点了才连。
  if(ncUiKind >= 0)
  {
    const int n = ncCount(ncUiKind);
    if(n > 0)
    {
      ncCursor -= step;
      if(ncCursor < 0) ncCursor = 0;
      if(ncCursor >= n) ncCursor = n - 1;
    }
    return;
  }

  // 蜻蜓FM: level 0 walks 下载行 + 分类, level 1 the stations of that group.
  // Turning only moves the cursor; a click starts the station (a live stream
  // should not be switched on every detent).
  // R264: 全球通面板：转旋钮只移动按钮光标，不切换电台
  if(globalUi)
  {
    // R630: WIFI 页——旋转只移动光标，不连接；点击才连
    if(globalLevel == 2)
    {
      const int n = netWifiSavedCount();
      if(n > 0)
      {
        globalWifiCursor -= step;
        if(globalWifiCursor < 0) globalWifiCursor = 0;
        if(globalWifiCursor >= n) globalWifiCursor = n - 1;
      }
      return;
    }
    // 顶部固定两按钮：国内 / WIFI
    globalCursor -= step;
    if(globalCursor < 0) globalCursor = 0;
    if(globalCursor >= 2) globalCursor = 2 - 1;
    return;
  }

  if(qtfmUi)
  {
    if(qtfmLevel == 0)
    {
      const int rows = qtfmGroupCount() + 1;
      qtfmCursor -= step;
      if(qtfmCursor < 0) qtfmCursor = 0;
      if(qtfmCursor >= rows) qtfmCursor = rows - 1;
      return;
    }
    const int n = qtfmGroupStationCount(qtfmGroup);
    if(n <= 0)
    {
      qtfmLevel = 0;
      return;
    }
    qtfmCursor -= step;
    if(qtfmCursor < 0) qtfmCursor = 0;
    if(qtfmCursor >= n) qtfmCursor = n - 1;
    return;
  }

  // 网络收音机: first level = groups, second level = that group's stations.
  // The knob only walks; the station under the cursor starts playing so the
  // list behaves like a radio once a group is open.
  if(stationUi)
  {
    if(stationLevel == 0)
    {
      const int groups = netRadioGroupCount();
      if(groups <= 0) return;
      stationGroup -= step;
      if(stationGroup < 0) stationGroup = 0;
      if(stationGroup >= groups) stationGroup = groups - 1;
      return;
    }

    const int n = netRadioGroupStationCount(stationGroup);
    if(n <= 0)
    {
      stationLevel = 0;
      return;
    }
    int pos = 0;
    for(int i = 0; i < n; i++)
      if(netRadioStationInGroup(stationGroup, i) == stationCursor) { pos = i; break; }
    pos -= step;
    if(pos < 0) pos = 0;
    if(pos >= n) pos = n - 1;
    stationCursor = netRadioStationInGroup(stationGroup, pos);
    if(stationCursor >= 0 && stationCursor != netRadioCurrent())
      netRadioPlay(stationCursor);
    return;
  }

  // R191k: 网络电视列表：分组层移动 tvGroup，频道层移动 tvCursor（不自动起播，
  // 点频道才播）。播放窗里的换台已在上面 playerUi 分支处理。
  if(tvUi)
  {
    if(tvLevel == 0)
    {
      const int groups = netTvGroupCount();
      if(groups <= 0) return;
      tvGroup -= step;
      if(tvGroup < 0) tvGroup = 0;
      if(tvGroup >= groups) tvGroup = groups - 1;
      return;
    }
    const int n = netTvGroupChannelCount(tvGroup);
    if(n <= 0) { tvLevel = 0; return; }
    int pos = 0;
    for(int i = 0; i < n; i++)
      if(netTvChannelInGroup(tvGroup, i) == tvCursor) { pos = i; break; }
    pos -= step;
    if(pos < 0) pos = 0;
    if(pos >= n) pos = n - 1;
    tvCursor = netTvChannelInGroup(tvGroup, pos);
    return;
  }

  // Subsonic: the encoder walks the playlist or track list (clamped).
  if(subsonicUi)
  {
    const int rows = (subsonicLevel == 0) ? subsonicPlaylistCount()
                                          : subsonicTrackCount();
    if(rows > 0)
    {
      subsonicCursor -= step;
      if(subsonicCursor < 0) subsonicCursor = 0;
      if(subsonicCursor >= rows) subsonicCursor = rows - 1;
    }
    return;
  }

  // 播客: level 0 walks the subscriptions, level 1 the episodes (paged).
  if(podcastUi)
  {
    if(podcastLevel == 0)
    {
      const int feeds = podcastFeedCount();
      if(feeds <= 0 || !enc) return;
      int c = podcastCursor - step;
      if(c < 0) c = 0;
      if(c >= feeds) c = feeds - 1;
      podcastCursor = c;
      return;
    }

    const int rows = podcastEpisodeRowCount();
    if(rows <= 0 || !enc) return;
    if(podcastCursor < 0) podcastCursor = 0;
    if(podcastCursor >= rows) podcastCursor = rows - 1;
    int item = -1;
    const int kind = podcastEpisodeRowKind(podcastCursor, &item);
    if(step < 0 && kind == 2)
    {
      podcastGotoPage(podcastPage + 1);   // the last page wraps to the first
      return;
    }
    if(step > 0 && kind == 1)
    {
      podcastGotoPage(podcastPage - 1);   // the first page wraps to the last
      podcastCursor = podcastEpisodeRowCount() - 2;   // last episode
      return;
    }
    podcastCursor -= step;
    if(podcastCursor < 0) podcastCursor = 0;
    if(podcastCursor >= rows) podcastCursor = rows - 1;
    return;
  }

  // Browser overlay: the encoder walks the file list. Continuing to turn on
  // the 下一页 / 上一页 row flips the page, so a click is no longer needed
  // (clicking those rows still works as before).
  if(shareUi)
  {
    if(shareLoading) return;    // 列表正在后台重读,旋钮先不动作
    const int rows = shareRowCount();
    if(rows <= 0) return;
    // Keep the cursor valid before asking what row it is (a reloaded listing
    // can shrink it between two redraws).
    if(shareCursor < 0) shareCursor = 0;
    if(shareCursor >= rows) shareCursor = rows - 1;
    int entry = -1;
    const int kind = shareRowKind(shareCursor, &entry);

    if(step < 0 && kind == 3)
    {
      shareGotoPage(sharePage + 1);   // the last page wraps to the first
      return;
    }
    if(step > 0 && kind == 2)
    {
      shareGotoPage(sharePage - 1);   // the first page wraps to the last
      shareCursor = shareLastFileRow();
      return;
    }

    // Clamp (don't wrap): the list is drawn without wrap-around, so a
    // cyclic cursor would look like the same entries repeating.
    shareCursor -= step;
    if(shareCursor < 0) shareCursor = 0;
    if(shareCursor >= rows) shareCursor = rows - 1;
    return;
  }

  // 电台搜索: the three levels form one closed loop. Turning at a boundary
  // hands the focus to the next level instead of stopping at the edge.
  if(searchUi)
  {
    if(!enc) return;

    // g70b：搜索页转动也走 netBlankKick——补熄屏倒计时 + g70 的 3 秒升频窗。
    // 之前搜索页分支提前 return，旋钮不经过网播那段的 netBlankKick，静置后
    // 第一帧在 80MHz 下跑（日志 uib 为负、80→160 变频出现在卡帧之后）。
    netBlankKick();

    // g18：列表浏览态——转动=列表光标；g105：在第 0 行再往上转 → 回按钮行。
    if(searchListMode)
    {
      if(searchMatchCount > 0)
      {
        // g105：在列表最顶（第 0 行）继续往上转（step>0＝顺时针＝往上）→
        // 回按钮行，不再循环绕到列表底。光标停在进入列表时对应的按钮上
        //（本地列表→「本地」、网络列表→「网络」，searchTab 不再硬编码 0），
        // 并按该档口径重扫（g95 口径：按钮行下方显示各自档的列表）。
        // 旧判据是「移动结果==0 && step<0」——从列表底部往下绕回第 0 行时
        // 误触发（阿龙：「偶尔能回但逻辑不对」，且网络列表也被送回本地按
        // 钮）；顶部往上转反而绕去列表底回不去。删除旧判据，只在顶部往上
        // 这一个手势出列表；底部往下仍是首尾相接循环（转到底回第一台）。
        if(searchListCursor == 0 && step > 0)
        {
          searchListMode = false;
          searchRowLevel = 4;
          searchRescan();   // searchTab 保持进入列表时的档位，重扫成该档口径
          return;
        }
        int c = (searchListCursor - step) % searchMatchCount;
        if(c < 0) c += searchMatchCount;
        searchListCursor = c;
        if(searchListCursor < searchListScroll) searchListScroll = searchListCursor;
        else if(searchListCursor >= searchListScroll + SEARCH_KEY_ROWS)
          searchListScroll = searchListCursor - (SEARCH_KEY_ROWS - 1);
        if(searchListScroll > searchMatchCount - SEARCH_KEY_ROWS)
          searchListScroll = searchMatchCount - SEARCH_KEY_ROWS;
        if(searchListScroll < 0) searchListScroll = 0;
      }
      return;
    }

    // g18：按钮行（level 4）——左右切 tab；到「网络」自动搜；下转进键盘输入。
    if(searchRowLevel == 4)
    {
      const uint8_t prevTab = searchTab;
      if(enc > 0) searchTab = (searchTab + 1) % 3;        // 顺时针下一个按钮
      else if(enc < 0) searchTab = (searchTab + 2) % 3;    // 逆时针上一个
      // g95：转到「本地」档——按本地口径重扫（原来转到本地不重扫，列表
      // 还是上一个档的旧结果，光标停在本地按钮上却显示网络台）。
      if(searchTab == 0 && prevTab != 0)
        searchRescan();
      // g100：转到「网络」档不再自动发网搜——网搜结果常驻外部堆（netSearchHits，
      // PSRAM 永不释放，空闲回收也不清它），转走再转回来直接显示缓存
      //（阿龙：不要转到别处再转回来又重新搜索）；网搜只在点「重搜」时跑
      // 并重写缓存（阿龙 2026-12-20 定：只有点击重搜之后才重新搜索）。
      // 这里只按网络口径重扫显示列表——纯内存操作（毫秒级），零网络请求。
      if(searchTab == 1 && prevTab != 1)
      {
        if(!searchCommitted[0] && !searchQuery[0])
          netSearchResultCount = 0;   // 关键词已清空，旧网搜结果作废
        searchRescan();
      }
      return;
    }

    // 编码器按键在按下/松开时常常带一个误触脉冲（enc=±1）。刚点「选」进右侧
    // 150 ms 内忽略转动，否则那个脉冲会立刻把光标又推回左侧，看起来像"点了没
    // 跳过去"。只在 level 2 生效，键盘区的正常转动不受影响。
    if(searchRowLevel == 2 && (uint32_t)(millis() - searchEnterMs) < 150)
      return;

    // Level 0 左滚动区 ↔ Level 3 右滚动区：两列首尾相接，越出一格就换到
    // 另一列的对应端（转到顶再转从底部接上，反之亦然），一路转下去就在两列
    // 之间来回画圈。键盘只能点击或短按进出，右半屏的电台列表与这里无关。
    if(searchRowLevel == 0 || searchRowLevel == 3)
    {
      const int pos = searchRow - enc;
      int q = pos / SEARCH_KEY_ROWS;
      int r = pos % SEARCH_KEY_ROWS;
      if(r < 0) { r += SEARCH_KEY_ROWS; q -= 1; }
      if(q % 2 != 0)
        searchRowLevel = (searchRowLevel == 0) ? 3 : 0;
      searchRow = r;
      return;
    }

    // Level 1: 键盘行内左右走。左越界钳制在键盘内（g55：阿龙——字母区转动
    // 不得跳按钮行，去右侧只有一条路=短按编码器点「选」）；右越界进左半屏的
    // 右滚动区（还是左半屏内部）；右半屏的电台列表只能点「选」进去。
    if(searchRowLevel == 1)
    {
      const int newCol = searchCol + enc;
      if(newCol >= SEARCH_KEY_COLS)
      {
        searchCol = SEARCH_KEY_COLS - 1;
        searchRowLevel = 3;
      }
      else if(newCol < 0)
        searchRowLevel = 0;   // g56：左越界进左滚动区（g55 误删，恢复）；
                              // 左上角同样进左滚动区，不跳 level 4 按钮行
      else
        searchCol = newCol;
      return;
    }

    // Level 3 已在上面和 Level 0 合并成闭环，这里不再单独处理。

    // Level 2: the result list. 顺时针 = 往上（和左侧滚动区一致）。列表内部
    // 首尾相接循环，转到底会回到第一台；不进左半屏——回左侧只能短按。
  if(searchMatchCount > 0)
  {
      int c = (searchListCursor - step) % searchMatchCount;
      if(c < 0) c += searchMatchCount;
      searchListCursor = c;
      // Follow-window: five rows stay visible, the window moves with the
      // cursor instead of flipping a whole page.
      if(searchListCursor < searchListScroll)
        searchListScroll = searchListCursor;
      else if(searchListCursor >= searchListScroll + SEARCH_KEY_ROWS)
        searchListScroll = searchListCursor - (SEARCH_KEY_ROWS - 1);
      if(searchListScroll > searchMatchCount - SEARCH_KEY_ROWS)
        searchListScroll = searchMatchCount - SEARCH_KEY_ROWS;
      if(searchListScroll < 0) searchListScroll = 0;
      return;
    }

    // No match: six virtual slots. 到头同样夹住，不转回左侧。
    {
      const int c = searchListCursor - step;
      if(c >= SEARCH_KEY_ROWS)
        searchListCursor = SEARCH_KEY_ROWS - 1;
      else if(c < 0)
        searchListCursor = 0;
      else
        searchListCursor = c;
      searchListScroll = 0;
      return;
    }
  }

  int total = netPlayDeskCount();
  if(total > 0)
  {
    // 「电台搜索」这一行：没进说明框时，转动照常换菜单行；点进去以后，
    // 转动只在框内上下移动，可以停在两个「点击进入搜索」按钮上。
    if(netPlayDeskIdx == NETPLAY_SEARCH_ROW && searchHelpFocus)
    {
      int maxScroll = SEARCH_HELP_COUNT - SEARCH_HELP_ROWS;
      if(maxScroll < 0) maxScroll = 0;

      int sel = searchHelpSel - step;          // 顺时针往上
      if(sel < -1) sel = -1;
      if(sel > SEARCH_HELP_COUNT) sel = SEARCH_HELP_COUNT;
      searchHelpSel = sel;

      if(sel == -1)
        netPlayHelpScroll = 0;
      else if(sel == SEARCH_HELP_COUNT)
        netPlayHelpScroll = maxScroll;
      else
      {
        if(sel < netPlayHelpScroll) netPlayHelpScroll = sel;
        if(sel >= netPlayHelpScroll + SEARCH_HELP_ROWS)
          netPlayHelpScroll = sel - (SEARCH_HELP_ROWS - 1);
      }
      return;
    }

    // The left column cycles again, as before: past the bottom row it wraps
    // back to 网络收音机.
    netPlayDeskIdx = wrap_range(netPlayDeskIdx, -step, 0, total - 1);
    // 从别的行转回来时说明从头开始看；「点击进入搜索」按钮默认不选中，
    // 点一下编码器进说明框以后才高亮，这样能看出点没点。
    if(netPlayDeskIdx == NETPLAY_SEARCH_ROW)
    {
      netPlayHelpScroll = 0;
      searchHelpFocus = false;
      searchHelpSel = -2;
    }
  }
}

// 蜻蜓FM 台表下载（阻塞）。先画提示再下载，完成后把光标放回第一组。
static void qtfmDownloadFromUi(const char *what)
{
  if(WiFi.status() != WL_CONNECTED)
  {
    setDeskHint("WiFi 未连上，稍等几秒再试", 6000);
    return;
  }
  setDeskHint(what, 90000);
  drawScreen();
  const bool ok = qtfmDownload();
  deskHintUntil = 0;
  if(!ok)
  {
    setDeskHint("电台列表下载失败：检查网络后重试", 6000);
    return;
  }
  qtfmLevel = 0;
  qtfmCursor = (qtfmGroupCount() > 0) ? 1 : 0;
}

// 电台搜索页的点击：左侧点字母输入，最后一行的「删 / 数英 / 退 / 选」各管
// 一件事；光标在右侧时，点一下只退一步，回到左侧「选」键上（同行的最后一格）。
// 单独成函数，好让 clickNetPlay 在播放器各浮层之前先把它消化掉。
static void clickNetPlaySearch()
{
    const int qlen = (int)strlen(searchQuery);   // g18
    // g18：列表浏览态——点击=选台播放（复用 level 2 既有逻辑）。
    if(searchListMode) searchRowLevel = 2;
    // g18：按钮行——本地点击=立即搜+跳列表；重搜点击=重搜；网络点击=有结果跳列表。
    if(searchRowLevel == 4)
    {
      if(searchTab == 0)
      {
        searchRescan();   // 本地：按台名/拼音立即搜
        if(searchMatchCount > 0)
        {
          searchListMode = true; searchListCursor = 0; searchListScroll = 0;
          searchRowLevel = 2;   // g82：点「本地」进列表——行高亮/点击选台都靠 level 2
        }
        return;
      }
      // g95：重搜=本地+网络都重搜一遍。本地口径先扫（重搜档 tab2=本地扫，
      // 即时），命中数记给状态行；再发网搜（阻塞前先画「正在搜索」）。
      // 搜完不跳列表、不重扫——光标停在「重搜」按钮上，列表区显示
      // 「本地搜索完成 N 台 / 网络搜索完成 M 台」（阿龙 2026-12-20 定）。
      if(searchTab == 2)
      {
        strlcpy(g_netCommitted,
                searchCommitted[0] ? searchCommitted : searchQuery,
                sizeof(g_netCommitted));   // g94：汉字优先，无汉字用字母
        searchRescan();                     // g95：本地口径重扫
        searchResLocalN = searchMatchCount;  // g95：本地命中数记给状态行
        searchSearching = true;
        drawSearchNetBusy();   // g94：阻塞前先画「正在搜索全球电台库」
        netSearchApi();
        searchSearching = false;
        searchResearched = true;   // g95：重搜档改显示两行状态，不跳列表
        return;
      }
      // g95：点「网络」进列表——先按网络口径重扫（matchCount 可能还装着重搜
      // 留下的本地结果），有结果才进；level=2 与点本地一致（g82：行高亮/
      // 再点选台都靠 level 2）。
      if(searchTab == 1)
      {
        searchRescan();
        if(searchMatchCount > 0)
        {
          searchListMode = true; searchListCursor = 0; searchListScroll = 0;
          searchRowLevel = 2;
        }
      }
      return;
    }
    if(searchRowLevel == 0)
    {
      searchRowLevel = 1;
      searchCol = 0;
      return;
    }
    if(searchRowLevel == 3)
    {
      // 点一下右滚动区：退到键盘最右一格，还在左半屏里。
      searchRowLevel = 1;
      searchCol = SEARCH_KEY_COLS - 1;
      return;
    }
    if(searchRowLevel == 2)
    {
      // 右侧选中一台：直接播放并进播放页（网络电台和蜻蜓FM 都走这里）。
      // 没有结果时维持原行为——退回同一行最右一格。
      if(searchMatchCount > 0 && searchListCursor >= 0 &&
         searchListCursor < searchMatchCount)
      {
        // 结果表已经按拼音排好序，光标第几个就是表里第几个。
        const int hit = searchHits ? searchHits[searchListCursor].flat : -1;
        if(hit >= 0)
        {
          if(searchItemPlay(hit))
          {
            // R709: 搜索结果只可能是台表电台(flat < netRadioCount())或
            // 蜻蜓FM(flat - nr < qtfmCount())，两者都是网络电台，一律后台播、
            // 不弹播放器页；与台表点台/旋钮换台/蜻蜓台表页点台行为统一。
            // 非网络电台来源不经过这里。
            return;
          }
          setDeskHint("WiFi 未连上，稍等几秒再试", 5000);
          return;
        }
      }
      int row = searchListCursor - searchListScroll;
      if(row < 0) row = 0;
      if(row >= SEARCH_KEY_ROWS) row = SEARCH_KEY_ROWS - 1;
      searchRow = row;
      searchCol = SEARCH_KEY_COLS - 1;
      searchRowLevel = 1;
      return;
    }

    const int pos = searchRow * SEARCH_KEY_COLS + searchCol;
    const int len = (int)strlen(searchQuery);
    if(pos == SEARCH_KEY_LETTERS)
    {
      // g39 退：退出搜索页回网络播放桌面。
      searchUi = false;
      searchHelpFocus = false;
      searchHelpSel = -2;
      return;
    }
    if(pos < SEARCH_KEY_LETTERS)
    {
      char ch = 0;
      if(searchDigitMode)
      {
        if(pos < 10) ch = (char)('0' + pos);
      }
      else
        ch = searchKeys[pos];

      if(!ch) return;                 // 数字模式下的空格子
      if(len + 1 < (int)sizeof(searchQuery))
      {
        searchQuery[len] = ch;
        searchQuery[len + 1] = '\0';
      }
    }

    else if(pos == SEARCH_KEY_LETTERS + 1)
    {
      // 删：删最后一个字母/汉字。
      if(qlen > 0) searchQuery[len - 1] = '\0';
      else if(searchCommitted[0])
      {
        const int cl = (int)strlen(searchCommitted);
        searchCommitted[cl - 3] = '\0';
        // g74：删字后按剩余末字重算联想，联想行跟着框内容走（g74b：← 已改为
        // 纯翻页，删字只有这一条路）。
        searchAssoc[0] = '\0';
        const int ncl = (int)strlen(searchCommitted);
        searchAssocPage = 0;   // g84
        if(ncl > 0)
        {
          char nextChars2[24];
          stationNextChars(searchCommitted + ncl - 3, nextChars2, sizeof(nextChars2));
          int n = 0;
          for(int i = 0; i < (int)strlen(nextChars2) / 3 && n < 6; i++)
          {
            const int ai = i * 3;
            bool dup = false;
            for(int d = 0; d < ncl; d += 3)
              if(memcmp(searchCommitted + d, nextChars2 + ai, 3) == 0) { dup = true; break; }
            if(!dup)
            {
              memcpy(searchAssoc + n * 3, nextChars2 + ai, 3);
              n++;
            }
          }
          searchAssoc[n * 3] = '\0';
        }
      }
      return;
    }
    else if(pos == SEARCH_KEY_LETTERS + 2)
    {
      // 数：数字/字母键盘切换（保留）。
      searchDigitMode = !searchDigitMode;
      searchRow = 0;
      searchCol = 0;
      return;
    }
    else if(pos == SEARCH_KEY_LETTERS + 3)
    {
      // 英/拼（g39）：英文纯字母模式 vs 拼音候选模式。
      searchEnglishMode = !searchEnglishMode;
      if(searchEnglishMode)
      {
        // 切英文：清掉拼音模式残留的上屏汉字/联想——框里只留累加的字母。
        searchCommitted[0] = '\0';
        searchAssoc[0] = '\0';
        searchCandPage = 0;
      }
      return;
    }
    else if(pos == SEARCH_KEY_LETTERS + 4)
    {
      // g74b：「←」= 上一页。g84：拼音候选行与联想行共用——联想显示时
      // 翻联想页，否则翻候选页。
      if(searchQuery[0] == '\0' && searchCommitted[0] && searchAssoc[0])
      {
        if(searchAssocPage > 0) searchAssocPage--;
      }
      else if(searchCandPage > 0) searchCandPage--;
      return;
    }
    else if(pos >= SEARCH_KEY_LETTERS + 5 && pos <= SEARCH_KEY_LETTERS + 8)
    {
      // g16 候选 1-4：拼音上屏汉字；已上屏时上屏联想词组（双字词）。
      const int ci = pos - (SEARCH_KEY_LETTERS + 5);
      const int assocN = (int)strlen(searchAssoc) / 3;
      const int aIdx = searchAssocPage * 4 + ci;   // g84：当前联想页的第 ci 格
      if(searchCommitted[0] && searchAssoc[0] && aIdx < assocN)
      {
        // g50：联想上屏——单字追加（「日」+联想「X」→「日X」，
        // 不删原来的字）。
        const int cl = (int)strlen(searchCommitted);
        memcpy(searchCommitted + cl, searchAssoc + aIdx * 3, 3);
        searchCommitted[cl + 3] = '\0';
        memcpy(g_netCommitted, searchCommitted, sizeof(g_netCommitted));   // g49
        searchAssoc[0] = '\0';
        searchRescan();
        return;
      }
      char cand[16];
      pinyinCandidates(searchQuery, cand, sizeof(cand));
      if(ci < (int)strlen(cand) / 3)
      {
        const int cl = (int)strlen(searchCommitted);
        memcpy(searchCommitted + cl, cand + ci * 3, 3);
        searchCommitted[cl + 3] = '\0';
        memcpy(g_netCommitted, searchCommitted, sizeof(g_netCommitted));   // g49
        searchQuery[0] = '\0';
        // g52 联想：电台名字序——已上屏末字在真实台名里常连的下一个字（最多 6 个，g84）。
        searchAssoc[0] = '\0';
        searchAssocPage = 0;
        {
          char nextChars[24];
          // g81：末字指针修正——追加后最后一个字从偏移 cl 开始；原来 cl-3
          // 指向追加前的末字（首次选字 cl=0 时甚至指到缓冲外读垃圾），
          // 查不到台名联想 → 掉进兜底，空查询又返回高频表前四「广播台合」
          // （阿龙报「联想永远是固定四个字」的真正根因，g78 日志实证）。
          stationNextChars(searchCommitted + cl, nextChars, sizeof(nextChars));
          if(nextChars[0])
          {
            // 排除已上屏的字（避免重复候选）。
            int n = 0;
            for(int i = 0; i < (int)strlen(nextChars) / 3 && n < 6; i++)
            {
              const int ai = i * 3;
              bool dup = false;
              for(int d = 0; d < cl; d += 3)
                if(memcmp(searchCommitted + d, nextChars + ai, 3) == 0) { dup = true; break; }
              if(!dup)
              {
                memcpy(searchAssoc + n * 3, nextChars + ai, 3);
                n++;
              }
            }
            searchAssoc[n * 3] = '\0';
          }
          else
          {
            // 名字序没数据——退回拼音同音候选（排除已上屏）。
            // g81：searchQuery 已在上面清空，空串会匹配所有字（前缀长度 0）
            // 返回高频表前四——禁止空查询走这条路，assoc 保持空。
            char candAll[64];
            candAll[0] = '\0';
            if(searchQuery[0])
              pinyinCandidates(searchQuery, candAll, sizeof(candAll), 0);
            int n = 0;
            for(int i = 0; i < (int)strlen(candAll) / 3 && n < 4; i++)
            {
              const int ai = i * 3;
              bool dup = false;
              for(int d = 0; d < cl; d += 3)
                if(memcmp(searchCommitted + d, candAll + ai, 3) == 0) { dup = true; break; }
              if(!dup)
              {
                memcpy(searchAssoc + n * 3, candAll + ai, 3);
                n++;
              }
            }
            searchAssoc[n * 3] = '\0';
          }
        }
        searchRescan();
      }
      return;
    }
    else if(pos == SEARCH_KEY_LETTERS + 9)
    {
      // g21 →：下一页。g84：联想显示时翻联想页（同候选行逻辑）。
      if(searchQuery[0] == '\0' && searchCommitted[0] && searchAssoc[0])
      {
        const int assocN = (int)strlen(searchAssoc) / 3;
        if(searchAssocPage * 4 + 4 < assocN) searchAssocPage++;
      }
      else if(pinyinCandidatesHasMore(searchQuery, searchCandPage * 4 + 4))
        searchCandPage++;
      return;
    }
    else if(pos == SEARCH_KEY_LETTERS + 3)
    {
      // g18：选=回「本地」按钮（新流程：进列表走按钮行）。
      searchTab = 0;
      searchRowLevel = 4;
      searchListMode = false;
      return;
      searchEnterMs = millis();
      searchListScroll = 0;
      if(searchMatchCount > 0)
      {
        if(searchListCursor < 0) searchListCursor = 0;
        if(searchListCursor >= searchMatchCount)
          searchListCursor = searchMatchCount - 1;
        if(searchListCursor >= SEARCH_KEY_ROWS)
          searchListScroll = searchListCursor - (SEARCH_KEY_ROWS - 1);
      }
      else
        searchListCursor = SEARCH_KEY_ROWS - 1;   // 空区：绿块停在最后一行
      return;
    }
    else
      return;                      // blank cell in the last row
    searchRescan();
}

// 订阅读完后进入节目列表（成功和「用旧列表」共用）。
static void podcastOpenLoaded()
{
  deskHintUntil = 0;
  podcastLevel = 1;
  podcastPage = 0;
  // R-20261202：默认落在按钮下方第一个章节（row 2），不停在排序按钮上。
  podcastCursor = 2;
  // If this subscription is the one on air, open its page and put the
  // cursor on the episode that is playing instead of episode 1.
  const int playing = podcastPlaying();
  if(netRadioFileOwner() == NETRADIO_OWNER_PODCAST && playing >= 0 &&
     playing < podcastCount() && podcastPlayingFeed() == podcastFeedIndex())
  {
    const int pos = podcastIsDesc() ? (podcastCount() - 1 - playing) : playing;
    podcastPage = pos / PODCAST_PAGE_SIZE;
    podcastCursor = pos % PODCAST_PAGE_SIZE + 2;
  }
}

// 后台订阅拉取的结果轮询；返回 true = 需要重画。
bool netPlayPodcastTick()
{
  if(!podLoading) return(false);
  const int r = podcastFetchTake();
  if(!r) return(false);
  podLoading = false;
  if(r == 1)
  {
    if(podMode == 0)
      podcastOpenLoaded();
    else
    {
      deskHintUntil = 0;
      podcastPage = 0;
      podcastCursor = 2;       // R-20261202：落在排序按钮下方第一个章节
    }
    return(true);
  }
  if(podMode == 0 && podHadOld)
  {
    podcastOpenLoaded();                    // 旧列表还能看，先给它
    return(true);
  }
  setDeskHint("播客读取失败：检查网络或订阅地址，退出重进", 600000);   // R338: 6s→10min，失败要能看见
  return(true);
}

// 网络共享：一个协议下存了多条连接时，先在右侧选连接（R120）。
// 左侧菜单保持 Samba / WebDAV / Subsonic 三行不变。
static void shareGotoPage(int page);

static void netConnOpen(int ncKind)
{
  // R138：现在单条连接也要经过这里（先分组、再点内容），原来桌面路径上的
  // WiFi / 内存闸要一并补上，否则低内存时会直接在界面任务上做网络 + 解析。
  if(!WiFi.isConnected())
  {
    setDeskHint("WiFi 未连上，稍等几秒再试（进入网络播放会自动连）", 6000);
    drawScreen();
    return;
  }
  if(ESP.getFreeHeap() < 20000)
  {
    setDeskHint("内存不足，稍后再试", 6000);
    drawScreen();
    return;
  }

  if(ncKind == NC_KIND_SUB)
  {
    setDeskHint("Subsonic 读取歌单…", 20000);
    drawScreen();
    if(subsonicFetchPlaylists())
    {
      deskHintUntil = 0;
      subsonicUi = true;
      stationUi = false;
      podcastUi = false;
      shareUi = false;
      subsonicLevel = 0;
      subsonicCursor = 0;
      subsonicPlaylist = -1;
    }
    else
      setDeskHint("Subsonic 连接失败：检查服务器/账号", 8000);
    return;
  }

  const int backend = (ncKind == NC_KIND_SMB) ? NETSHARE_SMB : NETSHARE_DAV;
  const char *name = (ncKind == NC_KIND_SMB) ? "Samba" : "WebDAV";
  char wait[48];
  snprintf(wait, sizeof(wait), "%s…（最长约20秒）", name);
  setDeskHint(wait, 25000);
  drawScreen();

  // R155：换连接前先丢掉上一份目录，读失败时也不会把上个账号的列表留在屏上。
  netShareTrimMemory(false);
  if(netShareBrowseBegin(backend))
  {
    shareUi = true;
    stationUi = false;
    podcastUi = false;
    subsonicUi = false;
    shareLoading = netShareBrowsePending();
    if(!shareLoading) deskHintUntil = 0;
    shareGotoPage(0);
    return;
  }
  const char *why = netShareLastError();
  snprintf(wait, sizeof(wait), "%s 连接失败：%s", name,
           (why && why[0]) ? why : "详见运行日志");
  setDeskHint(wait, 6000);
}

static int recentOnAirRow();  // R183: 前向声明，点击与图标绘制共用同一判断

// 全球通面板前向声明（定义在 drawNetScrollBar 前）
static void clickGlobalPane();
static void drawGlobalPane();
static void globalRunSpeedTest();

static void clickNetPlay(bool shortPress)
{
  // Panel blanked by the 熄屏 timer: the click only wakes it.
  if(netPanelOff)
  {
    netPanelSet(false);
    return;
  }

  // A click counts as activity for the 熄屏 countdown.
  netBlankKick();

  // R264: 全球通面板
  if(globalUi)
  {
    clickGlobalPane();
    return;
  }

  // 文件属性 / 系统信息 / 运行日志 是最上层浮层，画在所有页面之上，所以
  // 点击必须先给它们。放在搜索页判断之前：从搜索页点播后进来看日志时
  // searchUi 可能还开着，否则点击会被搜索页吃掉，日志页永远关不掉。
  if(playerInfoUi || playerSysUi || playerLogUi)
  {
    playerInfoUi = false;
    playerSysUi = false;
    playerLogUi = false;
    return;
  }

  // 搜索页是全屏的：它开着时点击默认交给它，否则短按会“没反应/退不回去”。
  // 但长按弹出的设置面板（以及说明/详情页）画在搜索页之上，属于更上层的
  // 浮层，点击必须先给它们，不然菜单里的「主页 / 主菜单」点了也执行不了。
  if(searchUi && !playerMenuUi && !helpUi && !failInfoUi)
  {
    clickNetPlaySearch();
    return;
  }

  // The 使用说明 sheet closes on any click.
  if(helpUi)
  {
    helpUi = false;
    return;
  }

  // 播放失败 details: any click closes the sheet.
  if(failInfoUi)
  {
    failInfoUi = false;
    return;
  }

  // 最近播放: a click on the highlighted entry replays it. 电台 entries are
  // matched by URL against the current playlist (it may have been refreshed);
  // the other sources keep a self-contained URL.
  // R180：设置面板（长按弹出的 playerMenuUi）画在列表之上，打开时点击必须
  // 归它处理；R166 故意让点播后 recentUi 不清，若这里不加守卫，点设置菜单
  // 任何一项都会先被本分支吃掉（重新点播或 return），表现为「菜单点不动」。
  // 转动侧 doNetPlay() 早已把 playerMenuUi 排在 recentUi 之前，这里补上同一
  // 口径；设置关闭时本分支行为完全不变。
  if(recentUi && !playerMenuUi)
  {
    const int n = recentCount();
    if(n <= 0 || recentCursor < 0 || recentCursor >= n) return;
    // g9：点任何条目（含正在播的那条）= 立即停止（杀后台、清外部堆），
    // 光标界面不动——原来是「点正在播的=切换暂停」，按阿龙口径改为直接停止。
    if(netRadioState() != NETRADIO_IDLE)
    {
      netRadioStopNow();
      return;
    }
    const int kind = recentKind(recentCursor);
    const char *path = recentPath(recentCursor);
    const char *label = recentLabel(recentCursor);

    // g9：电台在播时点收藏条目 = 立即停止（杀后台、清外部堆），光标界面不动。
    if(kind == NETRADIO_OWNER_NONE && netRadioState() != NETRADIO_IDLE)
    {
      netRadioStopNow();
      return;
    }
    if(kind == NETRADIO_OWNER_NONE)
    {
      int hit = -1;
      for(int i = 0; i < netRadioCount(); i++)
        if(strcmp(netRadioUrl(i), path) == 0) { hit = i; break; }
      if(hit < 0)
      {
        setDeskHint("这个电台已不在列表里", 3000);
        return;
      }
      netRadioPlay(hit);
      stripSrc = STRIP_SRC_RECENT;      // R166：信息条显示在这张最近播放列表上
      stripSrcGroup = -1;
      // R708: 网络电台后台播，不打开播放器页（与台表点台一致）。
      return;
    }
    if(kind == NETRADIO_OWNER_SHARE && strncmp(path, "http", 4) != 0)
    {
      setDeskHint("Samba 文件请从 Samba 浏览里打开", 3000);
      return;
    }

    const char *user = nullptr, *pass = nullptr;
    if(kind == NETRADIO_OWNER_SHARE)
    {
      user = netShareDavUser();
      pass = netShareDavPass();
    }
    netRadioPlayUrl(path, user, pass, label, 0, true, kind);
    stripSrc = STRIP_SRC_RECENT;        // R166：信息条显示在这张最近播放列表上
    stripSrcGroup = -1;
    // g20：电台（含蜻蜓）一律后台播、不弹播放页；网盘/播客/Subsonic 等
    // 非网络电台来源照旧进播放页。
    if(kind != NETRADIO_OWNER_NONE && kind != NETRADIO_OWNER_QTMFM) netPlayerEnter();
    return;
  }

  // 我的收藏: a click plays the highlighted entry. 电台 still matches by URL
  // so the desktop keeps its station selection; WebDAV keeps the saved URL and
  // picks up the current account; Samba replays through the share connection.
  // R180：同 recentUi，设置面板打开时不要让收藏列表先吞掉点击。
  if(favUi && !playerMenuUi)
  {
    if(favCursor < 0 || favCursor >= favCount()) return;
    const int kind = favKind(favCursor);
    const char *path = favPath(favCursor);
    const char *label = favLabel(favCursor);

    if(kind == FAV_KIND_SMB)
    {
      if(!netSharePlayFav(NETSHARE_SMB, path))
      {
        setDeskHint("Samba 连接失败：检查共享设置", 4000);
        return;
      }
      stripSrc = STRIP_SRC_FAV;         // R166：信息条显示在这张收藏列表上
      stripSrcGroup = -1;
      netPlayerEnter();
      return;
    }
    if(kind == NETRADIO_OWNER_NONE)
    {
      int hit = -1;
      for(int i = 0; i < netRadioCount(); i++)
        if(strcmp(netRadioUrl(i), path) == 0) { hit = i; break; }
      if(hit >= 0)
        netRadioPlay(hit);
      else
        netRadioPlayUrl(path, nullptr, nullptr, label, 0, true, NETRADIO_OWNER_NONE);
      stripSrc = STRIP_SRC_FAV;         // R166：信息条显示在这张收藏列表上
      stripSrcGroup = -1;
      // R708: 网络电台后台播，不打开播放器页（与台表点台一致）。
      return;
    }

    const char *user = nullptr, *pass = nullptr;
    if(kind == NETRADIO_OWNER_SHARE)
    {
      user = netShareDavUser();
      pass = netShareDavPass();
    }
    netRadioPlayUrl(path, user, pass, label, 0, true, kind);
    stripSrc = STRIP_SRC_FAV;           // R166：信息条显示在这张收藏列表上
    stripSrcGroup = -1;
    // g20：电台（含蜻蜓）一律后台播、不弹播放页；网盘/播客/Subsonic 等
    // 非网络电台来源照旧进播放页。
    if(kind != NETRADIO_OWNER_NONE && kind != NETRADIO_OWNER_QTMFM) netPlayerEnter();
    return;
  }

  // 快进快退 popup: a click applies the target and closes it.
  if(playerSeekUi)
  {
    netSeekApply();
    return;
  }

  // A short press toggles the 设置 sheet (volume, play order, seek, stop) on
  // every 网络播放 screen. The physical knob opens it with its 1.2 s
  // hold instead and reaches this path only through the BLE remote.
  if(shortPress)
  {
    playerMenuUi = !playerMenuUi;
    playerVolUi = false;
    playerCfgUi = 0;
    if(playerMenuUi)
    {
      playerMenuIdx = 0;
      playerMenuTop = 0;
      playerMenuAt = millis();
    }
    return;
  }

  // A click inside the menu runs the selected action; the volume and the two
  // timer sub-modes swallow it to return to the row list.
  if(playerMenuUi)
  {
    playerMenuAt = millis();
    if(playerVolUi)
    {
      // The rotation applied the volume live; store it once, now that the knob
      // edit is finished (a per-detent save rewrote the config file 60 times).
      netPersistEdit();
      playerVolUi = false;
      return;
    }
    if(playerCfgUi == PLAYER_CFG_BLE)
    {
      // R696: 点击即执行——直接复用收音机蓝牙底层 bleInit()，不另写一套。
      // 不能调 clickBleMode()：它内部 currentCmd=CMD_NONE 是收音机菜单语义，
      // 在网播界面会把 currentCmd==CMD_NETPLAY 清掉、整屏切回收音机。
      // 这里只做它等价的三步：记模式 + 保存设置 + 起 BLE，UI 状态一概不动。
      playerCfgUi = 0;
      bleModeIdx = netBleSel;
      prefsRequestSave(SAVE_SETTINGS);
      bleInit(netBleSel);
      return;
    }
    if(playerCfgUi)
    {
      // Leaving a sub-mode stores the value, so it survives a reboot and shows
      // up on the web page / in the exported config file.
      netPersistEdit();
      playerCfgUi = 0;
      return;
    }
    activatePlayerMenu();
    return;
  }

  // R191ai: 电视播放窗左侧栏的短按确认。快速点击走这里（0.4–1 s 松开是
  // clickNetPlayBack 的「返回」，1.2 s 长按才是设置面板）。
  // 光标默认在音量：短按一次进入编辑态（数字变绿），旋转调数值，再短按退出。
  // 返回 / 主页是动作项，短按立即执行（R191au：熄屏项已删）。
  if(playerUi && (playerBackMask & 16) && netTvActive())
  {
    if(tvBarEditing)
    {
      // 退出编辑态：把刚调的音量/亮度写回配置，掉电不丢；偏只改运行时音频时序。
      tvBarEditing = false;
      if(tvBarSel == 1) netRadioSetVolume(netRadioVolume());          // R191ar
      else if(tvBarSel == 2) netRadioSetBrightness(netBrightness);
      return;
    }
    switch(tvBarSel)   // R191au：0换台 1音量 2亮度 3偏 4返回 5主页（六项，熄屏已删）
    {
      case 0:  // 换台：进入编辑态（代号变绿后旋转切频道）
      case 1:  // 音量：进入编辑态
      case 2:  // 亮度：进入编辑态
      case 3:  // 偏：进入编辑态（音频偏移 0.1 秒步进）
        tvBarEditing = true;
        break;
      case 4:  // 返回：停视频、回频道列表
        clickNetPlayBack();
        break;
      case 5:  // 主页：停视频、关所有覆盖层，回网络播放主页
        netPlayDesktopReset();
        break;
    }
    return;
  }

  // Now-playing screen: a click pauses / resumes. Only a running stream reacts;
  // CONNECTING and IDLE (including "连接失败") clicks do nothing on purpose —
  // retrying here is what used to allocate again and take the firmware down.
  if(playerUi)
  {
    if(netRadioState() == NETRADIO_PLAYING)
      netRadioTogglePause();
    return;
  }

  // 蜻蜓FM: 第一级点下载行重下台表、点分类进台列表；第二级点台播放，
  // 点正在播的台暂停/继续（直播流本身没有队列）。
  if(qtfmUi)
  {
    if(qtfmLevel == 0)
    {
      if(qtfmCursor <= 0)
      {
        // 提示条可用宽度只有 176 px（PANE_W-44），长句会被 fitText 截断，
        // 所以下载提示固定写成精简的「下载中 最长60秒」。
        qtfmDownloadFromUi("下载中 最长60秒");
        return;
      }
      const int g = qtfmCursor - 1;
      if(g < 0 || g >= qtfmGroupCount()) return;
      const int n = qtfmGroupStationCount(g);
      if(n <= 0)
      {
        setDeskHint("这个分组没有电台", 3000);
        return;
      }
      qtfmGroup = g;
      qtfmLevel = 1;
      // Point at the station on air when it belongs to this group.
      int cur = 0;
      for(int i = 0; i < n; i++)
      {
        const int idx = qtfmStationInGroup(g, i);
        if(idx >= 0 && qtfmOnAir(idx)) { cur = i; break; }
      }
      qtfmCursor = cur;
      return;
    }

    const int idx = qtfmStationInGroup(qtfmGroup, qtfmCursor);
    if(idx < 0) return;
    // g9：播放中点任何蜻蜓台 = 立即停止（杀后台、清外部堆），光标界面不动。
    if(netRadioState() != NETRADIO_IDLE) { netRadioStopNow(); return; }
    if(qtfmPlay(idx))
    {
      // R166：在这张台表点台起播，顶部信息条就属于这张台表。
      stripSrc = STRIP_SRC_QT_STATION;
      stripSrcGroup = qtfmGroup;
    }
    else
      setDeskHint("WiFi 未连上，稍等几秒再试", 5000);
    return;
  }

  // 网络收音机: a click opens the highlighted group, then plays / pauses the
  // selected station.
  if(stationUi)
  {
    if(stationLevel == 0)
    {
      const int groups = netRadioGroupCount();
      if(groups <= 0) return;
      if(stationGroup < 0) stationGroup = 0;
      if(stationGroup >= groups) stationGroup = groups - 1;
      stationLevel = 1;
      // Point at the station on air when it belongs to this group, otherwise
      // at the first one; entering the group starts that station right away.
      const int n = netRadioGroupStationCount(stationGroup);
      if(n <= 0)
      {
        stationCursor = 0;
        setDeskHint("这个分组没有电台", 3000);
        return;
      }
      const int cur = netRadioCurrent();
      bool curHere = false;
      for(int i = 0; i < n; i++)
        if(netRadioStationInGroup(stationGroup, i) == cur) { curHere = true; break; }
      stationCursor = curHere ? cur : netRadioStationInGroup(stationGroup, 0);
      if(stationCursor < 0) stationCursor = 0;
      // Entering the group starts the highlighted station straight away; the
      // station already on air is left alone and a paused one resumes.
      netRadioPlay(stationCursor);
      // R166：进了这张台表就有台在放，顶部信息条属于这张台表。
      stripSrc = STRIP_SRC_RADIO_ST;
      stripSrcGroup = stationGroup;
      return;
    }
    if(stationCursor < 0 || stationCursor >= netRadioCount()) return;
    // g9：播放中点任何台 = 立即停止（杀后台、清外部堆），光标界面不动。
    if(netRadioState() != NETRADIO_IDLE) { netRadioStopNow(); return; }
    netRadioPlay(stationCursor);
    // R166：在这张台表点台起播，顶部信息条就属于这张台表。
    stripSrc = STRIP_SRC_RADIO_ST;
    stripSrcGroup = stationGroup;
    return;
  }

  // R191k: 网络电视两级列表 —— 点分组进频道列表；点频道进入「正在播放」
  // 窗口放视频（像点音乐播放一样），用 netPlayerEnter 记住从频道列表进来。
  if(tvUi)
  {
    if(tvLevel == 0)
    {
      const int groups = netTvGroupCount();
      if(groups <= 0) return;
      if(tvGroup < 0) tvGroup = 0;
      if(tvGroup >= groups) tvGroup = groups - 1;
      tvLevel = 1;
      const int n = netTvGroupChannelCount(tvGroup);
      tvCursor = n > 0 ? netTvChannelInGroup(tvGroup, 0) : -1;
      if(tvCursor < 0) tvCursor = 0;
      if(n <= 0) setDeskHint("这个分组没有频道", 3000);
      return;
    }
    const int count = netTvGroupChannelCount(tvGroup);
    if(count <= 0) return;
    int pos = 0;
    for(int i = 0; i < count; i++)
      if(netTvChannelInGroup(tvGroup, i) == tvCursor) { pos = i; break; }
    const int idx = netTvChannelInGroup(tvGroup, pos);
    if(idx < 0) return;
    // 已在放这一台：短按视为返回（不重复起播）。
    if(netTvActive() && netTvCurrentChannel() == idx) { clickNetPlayBack(); return; }
    if(netTvPlayChannel(idx))
    {
      closeReadouts();
      netPlayerEnter();
    }
    else
      setDeskHint("WiFi 未连上，稍等几秒再试", 4000);
    return;
  }

  // Subsonic: a click opens the highlighted playlist or plays the highlighted
  // track. R647 审查修复（M11）：歌单取数已改后台任务，点击路径不再同步等
  // 网络；点击只登记并显示「读取曲目…」，结果由 netShareLoadingTick() 轮询。
  if(subsonicUi)
  {
    if(subsonicLevel == 0)
    {
      if(subsonicCursor < 0 || subsonicCursor >= subsonicPlaylistCount()) return;
      // R647 审查修复（M11）：subsonicOpenPlaylist 的 DNS+TCP+TLS+响应原来
      // 在点击路径上同步等（审查 M11，与 WebDAV 浏览已后台化的同一结论），
      // 慢服务器/掉线时旋钮/按键/UI 冻结十几秒。改为登记后台任务立即返回，
      // 结果由 netShareLoadingTick() 轮询（与播客 podLoading 同款状态机）。
      if(subOpenLoading) return;               // 后台已在读：忽略重复点击
      if(subsonicOpenPlaylistStart(subsonicCursor))
      {
        subOpenLoading = true;
        subOpenIdx = subsonicCursor;
        setDeskHint("读取曲目…", 15000);         // 就绪后由轮询撤掉
      }
      else
        setDeskHint("歌单读取失败：详见运行日志", 6000);
    }
    else
    {
      if(subsonicCursor < 0 || subsonicCursor >= subsonicTrackCount()) return;
      if(!subsonicPlayTrack(subsonicCursor))
        setDeskHint("播放失败：检查服务器或联网状态", 5000);
      else
      {
        // The pick may have been skipped to the next playable track.
        if(subsonicPlayingTrack() >= 0)
          subsonicCursor = subsonicPlayingTrack();
        // Same MP3-player style now-playing screen as Samba / WebDAV; the
        // music always keeps playing while it is on screen.
        netPlayerEnter();
      }
    }
    return;
  }

  // 播客: level 0 opens the highlighted subscription (fetching it when it has
  // no cache yet), level 1 plays the highlighted episode.
  if(podcastUi)
  {
    if(podLoading) return;               // 订阅还在后台读取，等结果
    if(podcastLevel == 0)
    {
      const int feeds = podcastFeedCount();
      if(feeds <= 0)
      {
        setDeskHint("没有订阅：在网页 /netradio 添加", 5000);
        return;
      }
      if(podcastCursor < 0) podcastCursor = 0;
      if(podcastCursor >= feeds) podcastCursor = feeds - 1;

      // Episode lists live in RAM only: entering a subscription always
      // downloads it again. When the same feed is already loaded, a failed
      // refresh keeps the old list instead of leaving the pane empty.
      const bool have = podcastSelectFeed(podcastCursor);
      setDeskHint("读取节目…", 600000);   // R347: 一直显示到结果返回，失败时被失败提示替换
      // 512 KB 的订阅同步下载会卡 6 秒（日志实测 5998 ms）：先放后台，
      // 界面照常响应，读完后由 netPlayPodcastTick() 进节目列表。
      if(podcastFetchStart())
      {
        podLoading = true;
        podMode = 0;
        podHadOld = have;
        return;
      }
      drawScreen();
      const bool fresh = podcastFetch();
      if(!fresh && !have)
      {
        // R647 审查修复（M15）：兜底版在后台 podfetch 正在下载时直接失败（不再
        // portMAX_DELAY 无限等锁冻住主循环），这里把这种情况明说成「后台正在
        // 下载」，与真正的读取失败区分开。
        setDeskHint(podcastFetchBusy()
                      ? "后台正在下载订阅，请稍候"
                      : "播客读取失败：检查网络或订阅地址，退出重进", 600000);   // R338
        return;                 // stay on the group list
      }
      podcastOpenLoaded();
      return;
    }

    if(podcastCount() <= 0)
    {
      setDeskHint("重新读取播客…", 600000);   // R347: 同上，结果返回后替换
      if(podcastFetchStart())
      {
        podLoading = true;
        podMode = 1;
        podHadOld = false;
        return;
      }
      drawScreen();
      if(podcastFetch())
      {
        deskHintUntil = 0;
        podcastPage = 0;
        podcastCursor = 2;     // R-20261202：落在排序按钮下方第一个章节
      }
      else if(podcastFetchBusy())
        setDeskHint("后台正在下载订阅，请稍候", 600000);   // R647 审查修复（M15）
      return;
    }

    const int rows = podcastEpisodeRowCount();
    if(podcastCursor < 0) podcastCursor = 0;
    if(podcastCursor >= rows && rows > 0) podcastCursor = rows - 1;
    int item = -1;
    const int kind = podcastEpisodeRowKind(podcastCursor, &item);
    if(kind == 3)
    {
      // R208：只翻转当前订阅的顺序，其他订阅保持各自的设置。
      {
        const int f = podcastFeedIndex();
        podcastFeedSetDesc(f, !podcastFeedIsDesc(f));
      }
      podcastPage = 0;
      podcastCursor = 2;
      setDeskHint(podcastIsDesc() ? "章节 倒叙" : "章节 正序", 1800);
      return;
    }
    if(kind == 1)
    {
      podcastGotoPage(podcastPage - 1);
      podcastCursor = podcastEpisodeRowCount() - 2;
      return;
    }
    if(kind == 2) { podcastGotoPage(podcastPage + 1); return; }

    const char *u = podcastItemUrl(item);
    if(u && u[0])
    {
      if(!podcastPlayItem(item))
        setDeskHint("播放请求失败", 4000);
      else
      {
        netPlayerEnter();
        podcastUi = false;
      }
    }
    return;
  }

  // 选连接：点一行就把那份配置设为当前并直接连进去。
  if(ncUiKind >= 0)
  {
    const int n = ncCount(ncUiKind);
    if(n > 0 && ncCursor >= 0 && ncCursor < n)
    {
      if(ncApply(ncUiKind, ncCursor))
      {
        const int k = ncUiKind;
        shareConnKind = k;      // 返回时回到这个分组（R155）
        ncUiKind = -1;
        netConnOpen(k);
      }
      else
        setDeskHint("连接配置无效：检查网页里这一行", 6000);
    }
    return;
  }

  // Browser overlay: click navigates or plays. The 0.4 s hold-release goes
  // back (clickNetPlayBack, dispatched from the main loop).
  if(shareUi)
  {
    if(shareLoading)
    {
      setDeskHint("正在读取目录…", 1500);
      return;
    }
    int entry = -1;
    const int kind = shareRowKind(shareCursor, &entry);
    sysLog("dbg", "列表 行%d 类%d 项%d", shareCursor, kind, entry);

    if(kind == 1)
    {
      // "..": parent directory. The listing runs on the worker task, the
      // screen keeps drawing 「读取中…」 instead of freezing.
      String p = String(netShareCurPath());
      int slash = p.lastIndexOf('/');
      p = (slash <= 0) ? "/" : p.substring(0, slash);
      if(shareRequestOpen(p))
      {
        netShareDbgMark(122);
        drawScreen();
        netShareDbgMark(123);
      }
      else if(netShareBrowseOpen(p.c_str()))
        shareGotoPage(0);
      else
        setDeskHint("打开上级目录失败");
      return;
    }

    // Page rows: 上一页 goes back (landing on that page's last file), 下一页
    // goes forward (landing on the first one); both wrap at the edges.
    if(kind == 2)
    {
      shareGotoPage(sharePage - 1);
      shareCursor = shareLastFileRow();
      return;
    }
    if(kind == 3) { shareGotoPage(sharePage + 1); return; }

    const int idx = entry;
    if(netShareEntryIsDir(idx))
    {
      String p = String(netShareCurPath());
      if(p != "/") p += "/";
      p += netShareEntryName(idx);
      if(shareRequestOpen(p))
      {
        netShareDbgMark(122);
        drawScreen();
        netShareDbgMark(123);
      }
      else if(netShareBrowseOpen(p.c_str()))
        shareGotoPage(0);
      else
        setDeskHint("打开目录失败");
      return;
    }

    // Clicking the file that is currently playing goes to the now-playing
    // screen instead of restarting it; a different file starts as usual.
    const char *fname = netShareEntryName(idx);
    if(netRadioState() == NETRADIO_PLAYING &&
       netRadioFileLabel()[0] && strcmp(fname, netRadioFileLabel()) == 0)
    {
      netPlayerEnter();
      shareUi = false;
      return;
    }

    // The audio library picks the codec purely by file extension. The
    // browser already lists only supported files, this is just a safety net
    // (e.g. extension-less names) with a real message instead of a cryptic
    // "connect failed".
    if(!netShareExtSupported(fname))
    {
      const char *dot = fname ? strrchr(fname, '.') : nullptr;
      char hint[96];
      snprintf(hint, sizeof(hint),
               "%s 格式不支持（支持mp3/m4a/aac/wav/ogg/opus）",
               dot ? dot : (fname ? fname : "?"));
      setDeskHint(hint, 6000);
      drawScreen();
      return;
    }

    const bool req = netSharePlayEntry(idx);
    sysLog("dbg", "播放请求 %d %s", (int)req, fname);
    if(!req)
      setDeskHint("播放请求失败");
    else
    {
      // Switch to the MP3-player style now-playing screen right away.
      netPlayerEnter();
      shareUi = false;
    }
    return;
  }

  // 播客 row: first level = the subscriptions (groups), a click opens one.
  if(netPlayDeskIdx == NETPLAY_PODCAST_ROW)
  {
    podcastUi = true;
    // 同一时间只留一个来源列表:否则返回时会把上一次的网盘浏览翻出来。
    stationUi = false;
    shareUi = false;
    subsonicUi = false;
    podcastLevel = 0;
    podcastCursor = (podcastFeedIndex() >= 0) ? podcastFeedIndex() : 0;
    if(podcastCursor >= podcastFeedCount()) podcastCursor = 0;
    if(podcastFeedCount() == 0)
      setDeskHint("没有订阅：在网页 /netradio 添加", 5000);
    return;
  }

  // R191k: 网络电视 row —— 和网络收音机一样打开两级列表（分组 -> 频道），
  // 不再切 CMD_NETTV 独立全屏。点频道才进「正在播放」窗口放视频。
  if(netPlayDeskIdx == NETPLAY_TV_ROW)
  {
    if(netTvGroupCount() <= 0)
    {
      setDeskHint("没有电视台：在网页 /nettv 添加", 4000);
      return;
    }
    tvUi = true;
    podcastUi = false; shareUi = false; subsonicUi = false; stationUi = false;
    tvLevel = 0;
    tvGroup = 0;
    return;
  }

  // R250.1: 全球通——R272 点击进入测速面板（国内测速/WIFI）
  if(netPlayDeskIdx == NETPLAY_GLOBAL_ROW)
  {
    globalUi      = true;
    globalLevel   = 0;
    globalCursor  = 0;
    // R353: 不清 globalMs——同一次开机内如果已经测速过（globalMs 不全是 -1），
    // 就用内存里的值；loadSpeedResults 再尝试从 LittleFS 恢复，成功就覆盖。
    bool hadInMemory = false;
    for(int i = 0; i < 8; i++) if(globalMs[i] != -1) { hadInMemory = true; break; }
    globalResult[0] = '\0';
    const int ago = NetDirect::loadSpeedResults(globalMs);
    if(ago >= 0)
    {
      if(ago <= 0) snprintf(globalResult, sizeof(globalResult), "上次测速 刚刚");
      else if(ago < 60) snprintf(globalResult, sizeof(globalResult), "上次测速 %d 分钟前", ago);
      else snprintf(globalResult, sizeof(globalResult), "上次测速 %d 小时前", ago / 60);
    }
    else if(hadInMemory)
    {
      // R353: 文件读不到（LittleFS 没挂载 / 第一次没存过 / 时间戳乱了），
      // 但内存里有有效值——同次开机刚测完，兜底显示。
      snprintf(globalResult, sizeof(globalResult), "上次测速 刚刚");
    }
    return;
  }

  // Bottom row: the usage sheet (same one the hold-menu 说明 opens).
  if(netPlayDeskIdx == NETPLAY_HINT_ROW)
  {
    closeReadouts();
    helpUi = true;
    return;
  }

  // 电台搜索 row: 第一次点击把光标送进右侧说明框（不选中任何项），在框里
  // 转到两个「点击进入搜索」按钮上再点一下才进搜索页；点在说明文字上则退回
  // 菜单列。
  if(netPlayDeskIdx == NETPLAY_SEARCH_ROW)
  {
    if(!searchHelpFocus)
    {
      searchHelpFocus = true;
      searchHelpSel = -1;
      netPlayHelpScroll = 0;
      return;
    }
    if(!(searchHelpSel == -1 || searchHelpSel == SEARCH_HELP_COUNT))
    {
      searchHelpFocus = false;
      searchHelpSel = -2;
      return;
    }

    if(searchItemCount() == 0)
    {
      setDeskHint("没有电台：网页添加或先下载蜻蜓FM");
      return;
    }
    stationUi = false;
    podcastUi = false;
    shareUi = false;
    subsonicUi = false;
    playerUi = false;
    searchReset();
    searchUi = true;
    // 空查询不出结果：右侧保持空框 + 提示，输入字母后才列表。
    return;
  }

  // Desktop rows: 0 网络收音机, 3 Samba, 4 WebDAV, 5 Subsonic.
  if(netPlayDeskIdx == NETPLAY_RADIO_ROW)
  {
    if(netRadioCount() == 0)
    {
      setDeskHint("列表为空：在网页 /netradio 添加电台");
      return;
    }

    // First level is the group list. Point it at the group of the station that
    // is on air (if any); nothing starts until a group and a station are
    // picked, so opening the list never interrupts what is playing.
    stationUi = true;
    // 同一时间只留一个来源列表:否则返回时会把上一次的网盘浏览翻出来。
    podcastUi = false;
    shareUi = false;
    subsonicUi = false;
    stationLevel = 0;
    stationGroup = netRadioGroupOfStation(netRadioCurrent());
    if(stationGroup < 0 || stationGroup >= netRadioGroupCount())
      stationGroup = 0;
    return;
  }

  if(netPlayDeskIdx == NETPLAY_QTMFM_ROW)
  {
    qtfmUi = true;
    // 同一时间只留一个来源列表。
    stationUi = false;
    podcastUi = false;
    shareUi = false;
    subsonicUi = false;
    qtfmLevel = 0;
    qtfmCursor = (qtfmGroupCount() > 0) ? 1 : 0;
    // 第一次进入（还没有台表）自动下载；失败就停在下载行，点它可重试。
    if(qtfmGroupCount() == 0)
      qtfmDownloadFromUi("下载中 最长60秒");
    return;
  }

  if(netPlayDeskIdx == NETPLAY_RECENT_ROW)
  {
    if(recentCount() == 0)
    {
      setDeskHint("还没有播放记录");
      return;
    }
    recentUi = true;
    stationUi = false;
    podcastUi = false;
    qtfmUi = false;
    shareUi = false;
    subsonicUi = false;
    playerUi = false;
    recentCursor = 0;
    return;
  }

  if(netPlayDeskIdx == NETPLAY_SMB_ROW || netPlayDeskIdx == NETPLAY_DAV_ROW)
  {
    const char *name =
      (netPlayDeskIdx == NETPLAY_SMB_ROW) ? "Samba" : "WebDAV";
    int backend =
      (netPlayDeskIdx == NETPLAY_SMB_ROW) ? NETSHARE_SMB : NETSHARE_DAV;

    // All the network work below runs on this (UI) task, so the screen
    // would freeze for up to ~10 s with no feedback. Show what is going on
    // and flush it to the panel before starting the blocking call.
    if(!WiFi.isConnected())
    {
      setDeskHint("WiFi 未连上，稍等几秒再试（进入网络播放会自动连）", 6000);
      drawScreen();
      return;
    }
    // 点击只进「分组」（连接列表），哪怕只有一条也先进列表；再点一次某一组
    // 才连进去。R138。
    const int ncK = (netPlayDeskIdx == NETPLAY_SMB_ROW) ? NC_KIND_SMB : NC_KIND_DAV;
    if(ncCount(ncK) >= 1)
    {
      ncUiKind = ncK;
      ncCursor = ncActive(ncK);
      drawScreen();
      return;
    }

    bool configured = (netPlayDeskIdx == NETPLAY_SMB_ROW)
                        ? netShareSmbConfigured() : netShareDavConfigured();
    if(!configured)
    {
      setDeskHint("未配置：先在网页 /netradio 填写服务器并保存", 6000);
      drawScreen();
      return;
    }
    // 内存太低时不要在这条路径上做网络/解析，直接提示，避免崩溃。
    if(ESP.getFreeHeap() < 20000)
    {
      setDeskHint("内存不足，稍后再试", 6000);
      drawScreen();
      return;
    }

    char wait[48];
    // 面板标题只有约 204 px：原来"Samba 连接中…（最长约20秒）"要 224 px，
    // 尾巴会被 fitText 截掉。去掉"连接中"三个字后 176 px，整句完整显示。
    snprintf(wait, sizeof(wait), "%s…（最长约20秒）", name);
    setDeskHint(wait, 25000);
    drawScreen();

    if(netShareBrowseBegin(backend))
    {
      shareUi = true;
      stationUi = false;
      podcastUi = false;
      subsonicUi = false;
      // 根目录现在由后台任务读取，界面先显示“读取中…”。
      shareLoading = netShareBrowsePending();
      // 列表已在缓存里(没有后台任务): 连接算完成, 提示立即撤掉.
      if(!shareLoading) deskHintUntil = 0;
      shareGotoPage(0);
      return;
    }
    const char *why = netShareLastError();
    snprintf(wait, sizeof(wait), "%s 连接失败：%s", name,
             (why && why[0]) ? why : "详见运行日志");
    setDeskHint(wait, 6000);
    return;
  }

  // Subsonic: load the playlist list, then browse it in the right pane.
  if(netPlayDeskIdx == NETPLAY_SUB_ROW)
  {
    // 同 Samba / WebDAV：先点进分组，再点分组才连进去（只有一条也一样）。R138。
    if(ncCount(NC_KIND_SUB) >= 1)
    {
      ncUiKind = NC_KIND_SUB;
      ncCursor = ncActive(NC_KIND_SUB);
      drawScreen();
      return;
    }

    if(!subsonicConfigured())
    {
      setDeskHint("未配置：先在网页 /netradio 填写 Subsonic 服务器", 6000);
      drawScreen();
      return;
    }
    if(!WiFi.isConnected())
    {
      setDeskHint("WiFi 未连上，稍等几秒再试", 6000);
      drawScreen();
      return;
    }

    setDeskHint("Subsonic 读取歌单…", 20000);
    drawScreen();
    if(subsonicFetchPlaylists())
    {
      deskHintUntil = 0;            // drop the "读取歌单…" overlay
      subsonicUi = true;
      stationUi = false;
      podcastUi = false;
      shareUi = false;
      subsonicLevel = 0;
      subsonicCursor = 0;
      subsonicPlaylist = -1;
    }
    else
      setDeskHint("Subsonic 连接失败：检查服务器/账号", 8000);
    return;
  }

  // 我的收藏：有内容就打开列表，空的时候给一句提示（比开一个空页好懂）。
  if(netPlayExtraIndex(netPlayDeskIdx) >= 0)
  {
    if(favCount() <= 0)
    {
      setDeskHint("收藏夹是空的：播放时按住旋钮 1.5 秒，点「收藏当前」");
      return;
    }
    // 和「最近播放」一样，打开列表时把别的东西都收起来。
    stationUi = false;
    podcastUi = false;
    shareUi = false;
    subsonicLevel = 0;
    subsonicCursor = 0;
    subsonicPlaylist = -1;
    qtfmUi = false;
    qtfmLevel = 0;
    searchUi = false;
    recentUi = false;
    favUi = true;
    if(favCursor >= favCount()) favCursor = favCount() - 1;
    if(favCursor < 0) favCursor = 0;
  }
}

// Back gesture (0.4 s hold release) on the 网络播放 desktop or an overlay:
// one step back.
// The control menu / now-playing screen each count as one step; inside the
// station list or the file browser it closes the overlay (playback keeps
// running); on the desktop it leaves the desktop.
void clickNetPlayBack()
{
  if(helpUi)
  {
    helpUi = false;
    return;
  }

  // 快进快退 popup: the back gesture cancels it without seeking.
  if(playerSeekUi)
  {
    playerSeekUi = false;
    seekMoved = false;
    seekNote[0] = '\0';
    return;
  }

  // Read-out overlays are a single step too. A click that lasts a little over
  // 0.4 s is already the "返回" gesture, so without this the 运行日志 page
  // looked stuck: neither the click nor the back gesture closed it.
  if(failInfoUi)
  {
    failInfoUi = false;
    return;
  }
  if(playerInfoUi)
  {
    playerInfoUi = false;
    return;
  }
  if(playerSysUi)
  {
    playerSysUi = false;
    return;
  }
  if(playerLogUi)
  {
    playerLogUi = false;
    return;
  }

  // R264: 全球通面板——先退 WIFI 列表，再退面板
  if(globalUi)
  {
    if(globalLevel == 2) globalLevel = 0;
    else globalUi = false;
    return;
  }

  // 说明框里按「返回」：只把光标退出框、回到菜单列（按钮恢复不选中）。
  if(searchHelpFocus)
  {
    searchHelpFocus = false;
    searchHelpSel = -2;
    return;
  }

  // 电台搜索: 光标在右侧时，「返回」只退一步，回到左侧「选」键上（不是
  // 关掉整个搜索页）；光标在左侧时，「返回」才是离开搜索页回桌面。
  if(searchUi)
  {
    if(searchRowLevel == 2)
    {
      searchRow = SEARCH_KEY_ROWS - 1;
      searchCol = SEARCH_KEY_COLS - 1;
      searchRowLevel = 1;
      return;
    }
    // 右滚动区按「返回」也只退一步，回键盘最右一格。
    if(searchRowLevel == 3)
    {
      searchRowLevel = 1;
      searchCol = SEARCH_KEY_COLS - 1;
      return;
    }
    searchUi = false;
    // 退出搜索页后「点击进入搜索」按钮恢复不选中。
    searchHelpFocus = false;
    searchHelpSel = -2;
    return;
  }

  // 选连接：一步退回桌面。
  if(ncUiKind >= 0)
  {
    ncUiKind = -1;
    return;
  }

  // 我的收藏: one step back to the desktop.
  if(favUi)
  {
    favUi = false;
    return;
  }

  // 最近播放: one step back to the desktop.
  if(recentUi)
  {
    recentUi = false;
    return;
  }

  // 蜻蜓FM: one step back, station list -> groups -> desktop.
  if(qtfmUi)
  {
    if(qtfmLevel == 1)
    {
      qtfmLevel = 0;
      qtfmCursor = qtfmGroup + 1;   // 回到刚才那个组
      if(qtfmCursor <= 0 || qtfmCursor >= qtfmGroupCount() + 1) qtfmCursor = 0;
    }
    else
      qtfmUi = false;
    return;
  }

  // 播客: one step back, episode list -> subscriptions -> desktop.
  if(podcastUi)
  {
    if(podcastLevel == 1)
    {
      podcastLevel = 0;
      podcastCursor = (podcastFeedIndex() >= 0) ? podcastFeedIndex() : 0;
    }
    else
      podcastUi = false;
    return;
  }

  if(playerMenuUi)
  {
    playerMenuUi = false;
    playerVolUi = false;
    return;
  }

  // Now-playing screen: 返回只退一级——回到开始播放时所处的那个列表
  // （Samba/WebDAV 浏览、网络收音机、播客、Subsonic），播放继续。
  if(playerUi)
  {
    playerUi = false;
    // R191k: 从电视播放窗返回——停掉视频（音频由 netTvExit 一并停），回到频道列表。
    if(netTvActive()) netTvExit();
    if(playerBackMask & 16)
    {
      tvUi = true;
      return;   // 回到频道列表（tvLevel/tvGroup/tvCursor 保持不变）
    }
    if((playerBackMask & 8) && !subsonicUi)
      subsonicUi = true;
    else if((playerBackMask & 4) && !podcastUi)
      podcastUi = true;
    else if((playerBackMask & 2) && !stationUi)
      stationUi = true;
    else if((playerBackMask & 1) && !shareUi)
    {
      // R185: 从 Samba/WebDAV 文件浏览进播放页的，返回必须回到那个目录。
      // 原来这里还要求 netShareEntryCount()>0；但播放期间内存紧张时
      // NetRadio.cpp 会 netShareTrimMemory(false)→entriesFree() 把目录列表
      // 回收（日志实测「拒绝播放 堆51/17KB 需24」那次就发生了），entryCnt
      // 变 0，条件不成立 → shareUi 不恢复 → 所有 Ui 都关掉、直接落回网络
      // 播放桌面（用户说的「返回到主页」）。改成：只要是从文件浏览进来的
      // 就恢复 shareUi；列表被回收了就用记住的 curPath 重新异步载入。
      shareUi = true;
      if(netShareEntryCount() <= 0 && netShareActiveBackend() != 0)
      {
        const char *p = netShareCurPath();
        if(p && p[0])
        {
          if(!shareRequestOpen(p))
            netShareBrowseOpen(p);       // 后台任务起不来就退回同步打开
          shareGotoPage(0);
        }
      }
    }
    return;
  }

  if(subsonicUi)
  {
    if(subsonicLevel == 1)
    {
      // Back to the playlist list, keeping the playlist highlighted.
      subsonicLevel = 0;
      if(subsonicPlaylist >= 0 && subsonicPlaylist < subsonicPlaylistCount())
        subsonicCursor = subsonicPlaylist;
    }
    else
    {
      subsonicUi = false;
      subOpenLoading = false;   // R647（M11）：退出歌单列表时不再理会后台结果
    }
    return;
  }

  if(stationUi)
  {
    // One step back: station list -> group list -> desktop.
    if(stationLevel == 1)
      stationLevel = 0;
    else
      stationUi = false;
    return;
  }

  if(tvUi)
  {
    // One step back: channel list -> group list -> desktop.
    if(tvLevel == 1)
      tvLevel = 0;
    else
      tvUi = false;
    return;
  }

  if(shareUi)
  {
    if(shareLoading)
    {
      setDeskHint("正在读取目录…", 1500);
      return;
    }
    if(strcmp(netShareCurPath(), "/") != 0)
    {
      String p = String(netShareCurPath());
      int slash = p.lastIndexOf('/');
      p = (slash <= 0) ? "/" : p.substring(0, slash);
      if(shareRequestOpen(p))
      {
        // 异步读取:完成后由 netShareLoadingTick() 切到第一页
      }
      else if(netShareBrowseOpen(p.c_str()))
        shareGotoPage(0);
      else
        setDeskHint("打开上级目录失败");
    }
    else
    {
      shareUi = false;
      netShareTrimMemory(false);   // 离开文件浏览：回收列表和空闲任务
      // R155：从分组点进来的，根目录按「返回」回到该协议的分组列表。
      if(shareConnKind >= 0)
      {
        ncUiKind = shareConnKind;
        ncCursor = ncActive(shareConnKind);
        shareConnKind = -1;
      }
    }
    return;
  }

  // Already on the desktop: the back gesture stops here. Leaving 网络播放 for
  // the receiver is done from the 设置 sheet's 主菜单 entry.
  setDeskHint("设置→主菜单 退回收音机", 2000);
}

//
// Dedicated 网络播放 desktop: the receiver's sidebar box is kept (same
// geometry, header "网络播放") with the source rows underneath, and the right
// pane shows what the highlighted row contains.
//
static String fitText(const String &text, int maxW, const lgfx::IFont *font);
static int drawTextWrapped(const String &text, int x, int y, int maxW,
                           int lineH, int maxLines, bool center = false);
static void drawNetFailInfo();
static void formatTime(char *buf, size_t len, uint32_t sec);
static String stripAudioExt(String title);

// Right pane of the 网络播放 desktop. The station list, the file browser and
// the now-playing screen all render inside this box, so clicking a row never
// leaves the two-column page. The box fills the full screen height: the usage
// hints that used to sit underneath now live in the hold-menu (使用说明).
#define PANE_X       96
#define PANE_Y        2
#define PANE_W      220
#define PANE_H      166
// Text in the right pane is horizontally centred; too-wide lines are
// ellipsised (paneText) or scrolled (paneMarquee).
#define PANE_CX     (PANE_X + PANE_W / 2)

// Row baselines for the 7-line lists (browser) and other multi-line panes.
static const int paneRows[7] = { 44, 61, 78, 95, 112, 129, 146 };

static void paneText(const String &text, int y, uint16_t color)
{
  spr.setTextDatum(TC_DATUM);
  spr.setTextColor(color, TH.menu_bg);
  spr.drawString(fitText(text, PANE_W - 16, FONT_SMALL).c_str(), PANE_CX,
                 y, FONT_SMALL);
}

// 说明页的行：行首画一个 2 px 圆点再写文字，左对齐，这样哪两行是一句
// 一眼就能对上（换行后也不会串行）。用画点而不是字符，避免中文字库缺字。
static void paneDotLine(const String &text, int y, uint16_t color)
{
  spr.fillCircle(PANE_X + 10, y + 6, 1, color);
  spr.setTextDatum(TL_DATUM);
  spr.setTextColor(color, TH.menu_bg);
  spr.drawString(fitText(text, PANE_W - 34, FONT_SMALL).c_str(),
                 PANE_X + 16, y, FONT_SMALL);
}

static void drawNetPane(const char *title)
{
  spr.fillRoundRect(PANE_X, PANE_Y, PANE_W, PANE_H, 4, TH.menu_bg);
  spr.drawRoundRect(PANE_X, PANE_Y, PANE_W, PANE_H, 4, netBorder());
  spr.setTextDatum(TC_DATUM);
  spr.setTextColor(TH.menu_hdr, TH.menu_bg);
  spr.drawString(title, PANE_CX, PANE_Y + 4, FONT_SMALL);
  spr.drawFastHLine(PANE_X + 4, PANE_Y + 22, PANE_W - 8, netBorder());
}

// R272: 测速站点（国内直连）
static const char *const kCnSites[4]  = {"百度", "阿里", "腾讯", "京东"};
static const char *const kCnUrls[4]   = {"https://www.baidu.com/",
                                         "https://www.taobao.com/",
                                         "https://www.qq.com/",
                                         "https://www.jd.com/"};

// R272: 批量测速（直连测国内站点）
static void globalRunSpeedTest()
{
  // R395(b403): 测速在主循环同步串行跑 4 站，实测堵 13.4s，
  // 播放中测会卡住播放甚至逼近看门狗。正在播放时直接拒绝，杜绝撞车。
  if(netRadioState() != NETRADIO_IDLE || netRadioPaused())
  {
    setDeskHint("播放中不能测速，请先停止播放", 3000);
    return;
  }

  // R275: 先把标题刷成"测速中…"，否则批量阻塞期间屏幕没有任何反馈
  globalTesting = 1;
  drawScreen();

  for(int i = 0; i < 4; i++)
  {
    globalMs[i] = NetDirect::speedProbeDirect(kCnUrls[i]);
    yield();   // R395: 每站后确定性喂狗，不靠 LWIP 内部 delay 碰运气
  }
  globalTesting = 0;
  snprintf(globalResult, sizeof(globalResult), "国内测速完成");
  NetDirect::saveSpeedResults(globalMs);   // R277: 落盘，重启后还能看到
}

// R272: 全球通面板点击
static void clickGlobalPane()
{
  // R630: WIFI 页——点哪个 SSID 就手动连哪个（旋转只移光标，不连接）
  if(globalLevel == 2)
  {
    const char *ssid = netWifiSavedSsid(globalWifiCursor);
    if(ssid && netWifiConnectIndex(globalWifiCursor))
      setDeskHint((String("正在连接：") + ssid).c_str(), 4000);
    else
      setDeskHint("连接失败：无此 WiFi", 3000);
    globalLevel = 0;
    return;
  }

  switch(globalCursor)
  {
    case 0: globalRunSpeedTest();  return;
    case 1: globalLevel = 2; globalWifiCursor = 0; return;   // R630: WIFI 列表页
  }
}

// R264: 面板按钮
static void globalButton(int x, int y, int w, int h, const char *label, bool sel, bool enabled,
                         uint16_t labelColor = 0, const char *tail = nullptr)
{
  spr.fillRoundRect(x, y, w, h, 3, sel ? TH.menu_hl_bg : TH.menu_bg);
  spr.drawRoundRect(x, y, w, h, 3, sel ? TH.freq_hl_sel : netBorderDim());
  spr.setTextDatum(MC_DATUM);
  uint16_t tc;
  if(labelColor != 0) tc = labelColor;                    // R353: 自定义颜色
  else tc = enabled ? (sel ? TH.text : TH.menu_item) : netBorderDim();
  spr.setTextColor(tc, sel ? TH.menu_hl_bg : TH.menu_bg);
  if(tail && *tail)
  {
    // R468: label 与 tail 两段整体居中，间隔固定 10px
    const int gap = 10;
    const int tw = spr.textWidth(label, FONT_SMALL);
    const int tw2 = spr.textWidth(tail, FONT_SMALL);
    const int sx = x + (w - (tw + gap + tw2)) / 2;
    spr.setTextDatum(ML_DATUM);
    spr.drawString(label, sx, y + h / 2, FONT_SMALL);
    spr.drawString(tail, sx + tw + gap, y + h / 2, FONT_SMALL);
  }
  else
    spr.drawString(label, x + w / 2, y + h / 2, FONT_SMALL);
}

// R630: 全球通 WIFI 页——列出已存 WiFi 的 SSID；当前连接的打绿字，光标选中的高亮。
static void drawGlobalWifiList()
{
  drawNetPane("WIFI");

  const int n = netWifiSavedCount();
  const String curSsid = WiFi.SSID();

  if(n <= 0)
  {
    paneText("没有已存 WiFi", PANE_Y + 74, TH.menu_item);
    paneText("在网页设置 → Wi-Fi 添加", PANE_Y + 96, TH.menu_item);
    return;
  }

  const int rows = 5;
  int first = globalWifiCursor - 3;
  if(first > n - rows) first = n - rows;
  if(first < 0) first = 0;
  for(int i = 0; i < rows && first + i < n; i++)
  {
    const int idx = first + i;
    const char *ssid = netWifiSavedSsid(idx);
    if(!ssid) continue;
    const int  y   = PANE_Y + 54 + i * 19;
    const bool sel = idx == globalWifiCursor;
    const bool cur = curSsid.length() && curSsid == ssid;   // R632: 绿字=当前实际连着的
    if(sel) spr.fillRoundRect(PANE_X + 6, y - 3, PANE_W - 12, 18, 2, TH.menu_hl_bg);
    spr.setTextDatum(TL_DATUM);
    spr.setTextColor(sel ? TH.text : (cur ? NET_ROW_GREEN : TH.menu_item),
                     sel ? TH.menu_hl_bg : TH.menu_bg);
    String line = String(cur ? "> " : "   ") + ssid;
    spr.drawString(fitText(line, PANE_W - 34, FONT_SMALL).c_str(), PANE_X + 12, y, FONT_SMALL);
  }
  paneText("旋转=选 · 点击=连 · 返回=退出", PANE_Y + PANE_H - 18, TH.menu_item);
}

// R272/R275/R630: 全球通右半屏——上排两按钮（国内/WIFI）+ 站点测速列表
static void drawGlobalPane()
{
  if(globalLevel == 2) { drawGlobalWifiList(); return; }

  drawNetPane(globalTesting ? "测速中…" : "全球通");

  // R275: 只有点进面板（globalUi）才画按钮高亮；光标停在这行只是预览，不选中
  const bool active = globalUi;
  // 顶部两个按钮：国内 / WIFI
  const int  x0  = PANE_X + 8;
  const int  gap = 3;
  const int  bw  = (PANE_W - 16 - gap) / 2;

  globalButton(x0,                  PANE_Y + 26, bw, 20, "国内", active && globalCursor == 0, true);
  // R632: WIFI 按钮跟实际连接走——连着绿、断开红。不再用手动锁做绿字，
  // 否则重启后锁标记归 -1，会出现“WiFi 明明连上了按钮却一直是红的”。
  const bool wifiOn = WiFi.status() == WL_CONNECTED;
  uint16_t wifiColor = wifiOn ? 0x0400 : NET_ROW_RED;
  globalButton(x0 + (bw + gap),     PANE_Y + 26, bw, 20, "WIFI", active && globalCursor == 1, true, wifiColor);

  // 4 行国内测速结果：名称左对齐、数值右对齐
  const int colW = 102;
  char value[16];
  for(int i = 0; i < 4; i++)
  {
    const int y = PANE_Y + 54 + i * 18;
    const int ms = globalMs[i];
    const int cx = x0;
    uint16_t  vc  = netBorderDim();
    if(ms == -1)      snprintf(value, sizeof(value), "--");
    else if(ms == -2) { snprintf(value, sizeof(value), "不通"); vc = NET_ROW_RED; }
    else              { snprintf(value, sizeof(value), "%dms", ms); vc = TH.text; }

    spr.setTextDatum(TL_DATUM);
    spr.setTextColor(TH.menu_item, TH.menu_bg);
    spr.drawString(kCnSites[i], cx, y, FONT_SMALL);
    spr.setTextDatum(TR_DATUM);
    spr.setTextColor(vc, TH.menu_bg);
    spr.drawString(value, cx + colW - 4, y, FONT_SMALL);
  }

  // 底部文案：测速结果显示；其他情况空白，不给任何操作提示
  if(globalResult[0])
    paneText(globalResult, PANE_Y + 138, TH.freq_hl_sel);
}

// Vertical scroll bar beside a list: gray track plus a yellow thumb, so it is
// obvious both where you are and whether there is more above / below.
static void drawNetScrollBar(int x, int y, int h, int first, int visible,
                             int total)
{
  if(total <= visible || h < 12) return;
  spr.fillRect(x, y, 3, h, netBorderDim());

  int thumbH = h * visible / total;
  if(thumbH < 10) thumbH = 10;

  const int maxFirst = total - visible;
  int thumbY = y;
  if(maxFirst > 0)
    thumbY += (h - thumbH) * first / maxFirst;
  spr.fillRect(x, thumbY, 3, thumbH, TH.freq_hl_sel);
}

// Text too wide for its window: pause at the start, scroll left until the end
// is readable, pause again, then repeat. Centred in the pane and clipped to
// it, so it never spills over the border or the highlighted row.
//
// Scrolling costs a redraw every 40 ms, so list rows only scroll while they
// are the selected one (scroll = false simply truncates with an ellipsis).
// Non-selectable lines (status, hints, now-playing) pass scroll = true.
static bool paneMarqueeWanted(const String &text, int maxW)
{
  return(spr.textWidth(text.c_str(), FONT_SMALL) > maxW);
}

// R708: 列表页稳态局刷用快照。整屏绘制 paneMarquee() 时记下"当前真正在滚动的
// 选中行"参数，稳态不整屏期间 netPlayListFastTick() 用同一套 shift 算法和 clip
// 区把这一行直画到 tft，坐标/颜色/算法与整屏完全一致，不会花屏或打闪。
struct MarqueeSnap
{
  String   text;
  int      y, maxW, leftX, tw;
  uint16_t fg, bg;
  bool     valid;
};
static MarqueeSnap s_marqueeSnap;
// 上一次局刷推到屏幕的 shift（用于在同一块 sprite 里先擦掉旧文字矩形再画新文字，
// 一次 pushSprite 完成"擦旧+画新"，既无擦除空窗也不碰左右图标带）。
static int s_marqueeLastShift = -1;

// 左对齐版（leftX > 0）给 Subsonic 曲目这类长标题用：居中会把左右都裁掉，
// 左对齐后超长则从右往左滚（R78）。
static void paneMarquee(const String &text, int y, int maxW, uint16_t fg,
                        uint16_t bg, bool scroll, int leftX = 0)
{
  const int tw = spr.textWidth(text.c_str(), FONT_SMALL);
  // R708: 只有真正滚动的选中行才记快照；整屏重绘开始时先作废，避免把
  // 上一页的滚动行带到这一页。稳态局刷据此复刻同一行。
  if(scroll && tw > maxW)
  {
    s_marqueeSnap.text  = text;
    s_marqueeSnap.y     = y;
    s_marqueeSnap.maxW  = maxW;
    s_marqueeSnap.leftX = leftX;
    s_marqueeSnap.tw    = tw;
    s_marqueeSnap.fg    = fg;
    s_marqueeSnap.bg    = bg;
    s_marqueeSnap.valid = true;
    s_marqueeLastShift  = -1;   // 整屏已按本帧画好，局刷从干净态接管
  }
  int shift = 0;
  if(tw > maxW && scroll)
  {
    const int dist = tw - maxW + 10;      // a small gap past the last glyph
    const uint32_t speed = 40;            // ms per pixel
    const uint32_t pause = 900;
    const uint32_t cycle = (uint32_t)dist * speed + pause * 2;
    const uint32_t t = millis() % cycle;
    if(t >= pause)
    {
      shift = (t - pause) / speed;
      if(shift > dist) shift = dist;
    }
  }

  if(tw > maxW && !scroll)
  {
    if(leftX > 0)
    {
      spr.setTextDatum(TL_DATUM);
      spr.setTextColor(fg, bg);
      spr.setClipRect(PANE_X + 3, y - 1, PANE_W - 6, 18);
      spr.drawString(fitText(text, maxW, FONT_SMALL).c_str(), leftX, y, FONT_SMALL);
      spr.clearClipRect();
      return;
    }
    paneText(String(fitText(text, maxW, FONT_SMALL)), y, fg);
    return;
  }

  const int x = (leftX > 0) ? (leftX - shift) : (PANE_CX - tw / 2 - shift);
  spr.setTextDatum(TL_DATUM);
  spr.setTextColor(fg, bg);
  spr.setClipRect(PANE_X + 3, y - 1, PANE_W - 6, 18);
  spr.drawString(text.c_str(), x, y, FONT_SMALL);
  spr.clearClipRect();
}

// The header strip flips between the stream details (5 s) and the IP (3 s).
// A redraw is only needed right around those two switches.
static bool stripPageDue()
{
  const uint32_t ph = millis() % 8000;
  return(ph < 400 || (ph >= 5000 && ph < 5400));
}

// R188：起播预热期标志。由主循环（ats-mini.ino）在 netRadioState 变化后置位，
// 预热窗口内为 true。预览层据此跳过频谱柱与滚动标题等纯动画，只画进度条/时间，
// 把 CPU 让给刚起播的 HE-AAC 解码任务，修起播头 1~2 秒卡顿。
// 只影响动画绘制，不改交互/播放/解码；窗口结束由主循环清位。
static bool s_netPlayWarmup = false;
void netPlayWarmupSet(bool on) { s_netPlayWarmup = on; }
bool netPlayWarmup() { return(s_netPlayWarmup); }

// True when the current 网络播放 view shows a line that is being scrolled, so
// the main loop knows it has to refresh the screen.
bool netPlayNeedsAnimation()
{
  // R141：长标题滚动原来每个主循环都请求重画（/log 实测一次 200 ms），
  // HE-AAC 解码任务被拖慢后声音一顿一顿。动画限到 8 帧/秒：滚动速度是
  // 40 ms/像素，8 帧/秒时每帧走 1~2 像素，肉眼看不出差别，界面负载却降一半多。
  static uint32_t lastAnimAt = 0;
  if((uint32_t)(millis() - lastAnimAt) < 120) return(false);
  lastAnimAt = millis();

  // R245: 系统信息/运行日志页是"读数页"，没有滚动动画需求；排除它们，避免
  // 700ms 动画定时器反复触发整屏重绘这两个重页面（实测一帧 600ms 堵播放）。
  if(playerMenuUi || helpUi || playerInfoUi || failInfoUi || searchUi ||
     playerSysUi || playerLogUi)
    return(false);

  const int rowW = PANE_W - 16;

  // 播客: the header strip (codec / bitrate / play-pause icon) rotates while
  // something streams, and the selected episode title scrolls.
  if(podcastUi)
  {
    if(podcastLevel == 1)
    {
      if(netRadioState() == NETRADIO_CONNECTING) return(true);
      if(netRadioState() == NETRADIO_PLAYING && stripPageDue()) return(true);
      int item = -1;
      if(podcastEpisodeRowKind(podcastCursor, &item) == 0 && item >= 0)
        return(paneMarqueeWanted(String(podcastTitle(item)), rowW - 14));
    }
    return(false);
  }
  if(recentUi)
  {
    if(netRadioState() == NETRADIO_CONNECTING) return(true);   // retry count
    if(netRadioState() == NETRADIO_PLAYING && stripPageDue()) return(true);
    if(recentCount() > 0)
      return(paneMarqueeWanted(String(recentLabel(recentCursor)), rowW));
    return(false);
  }
  if(favUi)
  {
    if(netRadioState() == NETRADIO_CONNECTING) return(true);   // retry count
    if(netRadioState() == NETRADIO_PLAYING && stripPageDue()) return(true);
    if(favCount() > 0)
      return(paneMarqueeWanted(String(favLabel(favCursor)), rowW));
    return(false);
  }
  if(qtfmUi)
  {
    if(netRadioState() == NETRADIO_CONNECTING) return(true);   // retry count
    if(netRadioState() == NETRADIO_PLAYING && stripPageDue()) return(true);
    // Only the selected row scrolls (the download row never does).
    if(qtfmLevel == 1)
    {
      const int idx = qtfmStationInGroup(qtfmGroup, qtfmCursor);
      if(idx >= 0 && paneMarqueeWanted(String(qtfmStationName(idx)), rowW))
        return(true);
    }
    else if(qtfmCursor > 0 && qtfmCursor <= qtfmGroupCount())
    {
      if(paneMarqueeWanted(String(qtfmGroupName(qtfmCursor - 1)), rowW))
        return(true);
    }
    return(false);
  }
  if(stationUi)
  {
    if(netRadioState() == NETRADIO_CONNECTING) return(true);  // retry count
    // The playing header rotates between details and IP even when paused.
    if(netRadioState() == NETRADIO_PLAYING && stripPageDue()) return(true);
    if(netRadioState() == NETRADIO_IDLE && netRadioFailed())
    {
      String err = String("连接失败：") + netRadioFailedName();
      if(paneMarqueeWanted(err, rowW)) return(true);
    }
    // Only the selected station scrolls.
    if(stationCursor >= 0 && stationCursor < netRadioCount() &&
       paneMarqueeWanted(String(netRadioName(stationCursor)), rowW))
      return(true);
    return(false);
  }
  if(subsonicUi)
  {
    // Only the selected row scrolls.
    const int rows = (subsonicLevel == 0) ? subsonicPlaylistCount()
                                          : subsonicTrackCount();
    if(subsonicCursor >= 0 && subsonicCursor < rows)
    {
      const char *label = (subsonicLevel == 0)
                            ? subsonicPlaylistName(subsonicCursor)
                            : subsonicTrackTitle(subsonicCursor);
      if(paneMarqueeWanted(String(label), rowW)) return(true);
    }
    return(false);
  }
  if(shareUi)
  {
    if(shareLoading) return(false);
    // Only the selected row scrolls; the "正在播放" line scrolls as well.
    int entry = -1;
    if(shareRowKind(shareCursor, &entry) == 0 && entry >= 0 &&
       entry < netShareEntryCount() &&
       paneMarqueeWanted(String(netShareEntryName(entry)), rowW)) return(true);
    if(netRadioCurrent() < 0 && netRadioFileLabel()[0])
    {
      String line = String("正在播放：") + netRadioFileLabel();
      if(paneMarqueeWanted(line, rowW)) return(true);
    }
    return(false);
  }
  if(playerUi)
  {
    String title = String(netRadioFileLabel());
    const int dot = title.lastIndexOf('.');
    if(dot > 0) title = title.substring(0, dot);
    return(paneMarqueeWanted(title, rowW));
  }
  // Desktop: the radio pane shows the station list; only the top status line
  // needs animation (retry counter / scrolling error).
  if(netPlayDeskIdx == NETPLAY_RADIO_ROW)
  {
    if(netRadioState() == NETRADIO_CONNECTING) return(true);
    if(netRadioState() == NETRADIO_PLAYING && stripPageDue()) return(true);
    if(netRadioState() == NETRADIO_IDLE && netRadioFailed())
      return(paneMarqueeWanted(String("连接失败：") + netRadioFailedName(),
                               rowW));
    return(false);
  }
  if(netRadioCurrent() < 0 && netRadioFileLabel()[0])
  {
    String line = String("正在播放：") + netRadioFileLabel();
    return(spr.textWidth(line.c_str(), FONT_SMALL) > PANE_W - 16);
  }
  return(false);
}

// The sub-views draw into the same right pane.
static void drawNetRadioPane();
static void drawNetStationPane();
static void drawNetSharePane();
static void drawNetPlayerPane();
static void drawPodcastFeedList(bool selectable);
static void drawNetFileInfo();
static void drawNetSystemInfo();
static void drawNetSysLog();
static void drawPodcastPane();
static void drawSubsonicPane();
static void drawSearchPane(bool selectable);
static void drawNetHoldHint(uint8_t mode);   // g82：搜索页末尾也要画短按提示窗
static void drawSearchListArea();   // g53：定义在 drawSearchPane 之后（局刷共用）

// g54b：键盘层 sprite（PSRAM）——36键+左右指示条画进这里，每帧 pushSprite
// 贴回 spr。drawScreen 每帧全局 fillSprite 清屏，「保持 spr 上一帧」不可行。
static LGFX_Sprite sprKeyLayer(&tft);
static void drawQtfmPane();
static void drawQtfmGroupList(bool selectable);
static void drawRecentPane(bool selectable);
static void drawFavPane(bool selectable);
static void drawConnPane(int kind, bool selectable, int cursor);
static void drawStreamStrip(int y, int reserve = 0);
// R191k 网络电视（定义在本文件后部，先声明供 pane 分派/预览调用）
static void drawTvGroupList(bool selectable);
static void drawNetTvPane();
static void drawTvPlayerPane();
static void drawTvFullscreen();

// Right pane: contents / state of the highlighted row.
static void drawConnPanePreview(int kind);

static void drawNetPlayPane()
{
  // A source that was opened from the left column keeps the page: its list
  // or player replaces the summary text inside the pane.
  // 崩溃定位（临时）：每个页面画之前打一个阶段号，panic 后 boot 行能看到。
  if(playerLogUi) { netShareDbgMark(161); drawNetSysLog(); return; }
  if(playerSysUi) { netShareDbgMark(162); drawNetSystemInfo(); return; }
  if(playerInfoUi) { netShareDbgMark(163); drawNetFileInfo(); return; }
  if(searchUi) { netShareDbgMark(164); drawSearchPane(true); return; }
  if(podcastUi) { netShareDbgMark(165); drawPodcastPane(); return; }
  if(recentUi)  { netShareDbgMark(166); drawRecentPane(true); return; }
  if(ncUiKind >= 0) { netShareDbgMark(173); drawConnPane(ncUiKind, true, ncCursor); return; }
  if(favUi)     { netShareDbgMark(172); drawFavPane(true); return; }
  if(qtfmUi)    { netShareDbgMark(167); drawQtfmPane(); return; }
  // R191k: 电视播放时，「正在播放」窗口换成视频窗（边框由 sprite 画，
  // 中间视频由 netTvTick 在 pushSprite 之后直刷覆盖）。
  if(playerUi && netTvActive()) { netShareDbgMark(168); drawTvPlayerPane(); return; }
  if(playerUi)  { netShareDbgMark(168); drawNetPlayerPane();  return; }
  if(subsonicUi) { netShareDbgMark(169); drawSubsonicPane(); return; }
  if(stationUi) { netShareDbgMark(170); drawNetStationPane(); return; }
  if(tvUi)      { netShareDbgMark(174); drawNetTvPane();       return; }
  if(shareUi)   { netShareDbgMark(171); drawNetSharePane();   return; }

  // R264: 全球通面板打开时占满右半屏
  if(globalUi) { drawGlobalPane(); return; }

  if(netPlayDeskIdx == NETPLAY_RADIO_ROW)
  {
    drawNetRadioPane();
    return;
  }

  // 蜻蜓FM: preview is the group list; the opened page adds the selection.
  if(netPlayDeskIdx == NETPLAY_QTMFM_ROW)
  {
    drawQtfmGroupList(false);
    return;
  }

  // 最近播放: preview shows the recent list, like the qtfm group preview.
  if(netPlayDeskIdx == NETPLAY_RECENT_ROW)
  {
    drawRecentPane(false);
    return;
  }

  // 我的收藏: same preview idea, no highlight until the row is opened.
  if(netPlayExtraIndex(netPlayDeskIdx) >= 0)
  {
    drawFavPane(false);
    return;
  }

  // R134：Samba / WebDAV / Subsonic 三行，光标停上去时右侧先按「账号列表」
  // 预览（行首「>」为当前账号），和网络收音机的分组列表同一风格；点进去才出现
  // 光标框，选账号后进入对应的共享 / 服务器。
  {
    int ncK = -1;
    if(netPlayDeskIdx == NETPLAY_SMB_ROW)      ncK = NC_KIND_SMB;
    else if(netPlayDeskIdx == NETPLAY_DAV_ROW) ncK = NC_KIND_DAV;
    else if(netPlayDeskIdx == NETPLAY_SUB_ROW) ncK = NC_KIND_SUB;
    if(ncK >= 0)
    {
      drawConnPanePreview(ncK);
      return;
    }
  }

  // Info lines, spread over the taller pane; the call-to-action sits at the
  // bottom edge.
  static const int rows[5] = { 44, 68, 92, 116, 148 };
  char line[160];

  if(netPlayDeskIdx == NETPLAY_HINT_ROW)
  {
    drawNetPane("提示");
    // The whole block sits 10 px lower than the title rule leaves room for;
    // lift it so the gap above and below the text are the same.
    const int top = rows[0] - 10;
    paneText("旋转：选择  点击：进入", top, NET_HINT);
    paneText("按住0.4秒松开：返回", top + 24, NET_HINT);
    paneText("按住1.2秒：打开设置", top + 48, NET_HINT);
    if(WiFi.isConnected())
      snprintf(line, sizeof(line), "WiFi %d dBm · %s", WiFi.RSSI(),
               WiFi.localIP().toString().c_str());
    else
      strlcpy(line, "WiFi 未连接", sizeof(line));
    // The RSSI + address line is longer than the pane on most networks: wrap
    // it over two rows and push the close hint down by however many it used.
    spr.setTextColor(NET_HINT, TH.menu_bg);
    const int used = drawTextWrapped(String(line), PANE_X + 8, top + 72,
                                     PANE_W - 16, 17, 2, true);
    paneText("点击本行看完整说明", top + 72 + used * 17 + 2, NET_HINT);
    return;
  }

  // 播客: the preview shows the subscription (group) list, just like the
  // opened pane; a click enters a group before the episodes appear.
  if(netPlayDeskIdx == NETPLAY_PODCAST_ROW)
  {
    drawPodcastFeedList(false);
    return;
  }

  // 电台搜索: 预览窗格是一页"可滚动"的操作说明。顶部固定一个
  // 「点击进入搜索」按钮；中间 5 行说明跟着编码器滚动；滚到末尾才在底部
  // 出现同样的按钮——说明没到底就不显示，等于"到底了"的信号。这样说明
  // 条目可以随便加，文字永远在框内。
  if(netPlayDeskIdx == NETPLAY_SEARCH_ROW)
  {
    drawNetPane("电台搜索 用法");

    int maxScroll = SEARCH_HELP_COUNT - SEARCH_HELP_ROWS;
    if(maxScroll < 0) maxScroll = 0;

    // 顶部按钮：光标转进说明框以后才画成选中态（绿边 + 深色底）；停在菜单列
    // 时不亮，这样一眼能看出点没点进去。
    const bool topSel = (searchHelpFocus && searchHelpSel == -1);
    spr.fillRoundRect(PANE_X + 6, 28, PANE_W - 12, 18, 3,
                      topSel ? TH.menu_hl_bg : TH.menu_bg);
    spr.drawRoundRect(PANE_X + 6, 28, PANE_W - 12, 18, 3,
                      topSel ? NET_HINT : netBorderDim());
    spr.setTextDatum(MC_DATUM);
    spr.setTextColor(topSel ? TH.text : TH.menu_item,
                     topSel ? TH.menu_hl_bg : TH.menu_bg);
    spr.drawString("点击进入搜索", PANE_X + PANE_W / 2, 28 + 9, FONT_SMALL);

    for(int i = 0; i < SEARCH_HELP_ROWS; i++)
    {
      const int idx = netPlayHelpScroll + i;
      if(idx >= SEARCH_HELP_COUNT) break;
      const int y = 50 + i * 17;
      if(searchHelpFocus && searchHelpSel == idx)
        spr.fillRoundRect(PANE_X + 4, y - 1, PANE_W - 8, 13, 2, TH.menu_hl_bg);
      uint16_t c = TH.text;
      if(idx == 8) c = NET_HINT;              // 「按住0.4秒松手」那条
      else if(idx >= 11) c = TH.menu_item;    // 删/数英/退/补充说明
      paneDotLine(searchHelpLines[idx], y, c);
    }

    if(netPlayHelpScroll >= maxScroll)
    {
      const bool botSel = (searchHelpFocus && searchHelpSel == SEARCH_HELP_COUNT);
      spr.fillRoundRect(PANE_X + 6, 140, PANE_W - 12, 18, 3,
                        botSel ? TH.menu_hl_bg : TH.menu_bg);
      spr.drawRoundRect(PANE_X + 6, 140, PANE_W - 12, 18, 3,
                        botSel ? NET_HINT : netBorderDim());
      spr.setTextDatum(MC_DATUM);
      spr.setTextColor(botSel ? TH.text : TH.menu_item,
                       botSel ? TH.menu_hl_bg : TH.menu_bg);
      spr.drawString("点击进入搜索", PANE_X + PANE_W / 2, 140 + 9, FONT_SMALL);
    }
    else
    {
      spr.setTextDatum(MR_DATUM);
      spr.setTextColor(TH.menu_item, TH.menu_bg);
      spr.drawString("转到底看更多", PANE_X + PANE_W - 16, 148, FONT_SMALL);
    }
    return;
  }

  // R191k: 网络电视预览——和网络收音机一样，光标停在这行就预览分组列表。
  // R191ao: 预览态不可高亮分组行（radio/蜻蜓的同类函数都带 selectable），
  // 只有点编码器真正进入网络电视（drawNetTvPane）时才画高亮。
  if(netPlayDeskIdx == NETPLAY_TV_ROW)
  {
    drawTvGroupList(false);
    return;
  }

  // R250.1: 全球通预览——R263/R264 改为按钮面板
  if(netPlayDeskIdx == NETPLAY_GLOBAL_ROW)
  {
    drawGlobalPane();
    return;
  }

  const int extra = netPlayExtraIndex(netPlayDeskIdx);
  drawNetPane(extra >= 0 ? netPlayExtras[extra] : "网络播放");
  paneText("该功能暂未实现", rows[0], NET_HINT);
  paneText("以后版本会加入", rows[1], NET_HINT);
}

// One cell of the on-screen keyboard (or any small label button).
// mode: 0 = 普通按键；1 = 光标所在行的其它字母（整行铺底色，不描绿边）；
//       2 = 光标本身（铺底色 + 绿边），这样一整行都亮，仍看得出哪一格是光标。
// g54b：加目标 sprite 参数——键盘层画进独立 PSRAM sprite，不再直写 spr。
static void drawSearchButton(LGFX_Sprite &dst, int x, int y, int w,
                             const char *label, int mode)
{
  dst.fillRoundRect(x, y, w, SEARCH_KEY_W, 2, mode ? TH.menu_hl_bg : TH.menu_bg);
  dst.drawRoundRect(x, y, w, SEARCH_KEY_W, 2,
                    mode == 2 ? NET_HINT : (mode ? TH.menu_hl_bg : netBorderDim()));
  dst.setTextDatum(MC_DATUM);
  dst.setTextColor(mode ? TH.text : TH.menu_item,
                   mode ? TH.menu_hl_bg : TH.menu_bg);
  dst.drawString(label, x + w / 2, y + SEARCH_KEY_W / 2, FONT_SMALL);
}

static void drawSearchButton(int x, int y, int w, const char *label, int mode)
{
  drawSearchButton(spr, x, y, w, label, mode);
}

static void searchKeyLabel(int pos, char *buf, size_t len)
{
  if(pos < SEARCH_KEY_LETTERS)
  {
    if(searchDigitMode)
    {
      // 数字键盘：前两行放 0-9，其余格留空。
      if(pos < 10)
      {
        buf[0] = (char)('0' + pos);
        buf[1] = '\0';
      }
      else
        buf[0] = '\0';
    }
    else
    {
      buf[0] = searchKeys[pos];
      buf[1] = '\0';
    }
  }
  // g39：第 5 行重排——退 删 数 英（数保留；英=英/拼切换；选键消失——进列表走按钮行短按）。
  else if(pos == SEARCH_KEY_LETTERS)
    strlcpy(buf, "退", len);          // 退：回搜索页/退一级
  else if(pos == SEARCH_KEY_LETTERS + 1)
    strlcpy(buf, "删", len);          // 删：删字母/删字
  else if(pos == SEARCH_KEY_LETTERS + 2)
    strlcpy(buf, "数", len);          // 数：数字键盘切换（保留）
  else if(pos == SEARCH_KEY_LETTERS + 3)
    strlcpy(buf, "英", len);          // 英：英/拼切换（英文纯字母 vs 拼音候选）
  else if(pos == SEARCH_KEY_LETTERS + 4)
    strlcpy(buf, "<", len);       // g75: 改成半角 <（阿龙：< > 比 ← → 好判断）；上一页
  else if(pos == SEARCH_KEY_LETTERS + 5)
    strlcpy(buf, "1", len);
  else if(pos == SEARCH_KEY_LETTERS + 6)
    strlcpy(buf, "2", len);
  else if(pos == SEARCH_KEY_LETTERS + 7)
    strlcpy(buf, "3", len);
  else if(pos == SEARCH_KEY_LETTERS + 8)
    strlcpy(buf, "4", len);
  else if(pos == SEARCH_KEY_LETTERS + 9)
    strlcpy(buf, ">", len);       // g75: 改成半角 >（阿龙：< > 比 ← → 好判断）；下一页
  else
    buf[0] = '\0';                    // unused cells
}

// g107 前置声明：定义在文件后面，信息条绘制要用（默认实参只在定义处给一次）。
static bool netLaneDisplay(int &lanesOut, bool &directOut, bool *rangeOkOut);
template <typename G>
static void drawSpeakerGlyph(G &g, int x, int y, uint16_t color);

// g107：搜索页顶栏播放信息条。内容与列表页同款（[并发路数] ▶/⏸
// 编码/码率/信号dB /🔊音量），但画在查询框右侧的搜索页自己的坐标区间——
// 列表页那套 streamStripGeom 按右 pane 区间居中，搜索页是全屏布局，直接
// 复用会压到查询框。宽度不够时 buildStreamText 按「先丢音量、再丢码率、
// 再丢编码」优先保住信号。只在播放时由调用方显示；打字中该区让给候选/
// 联想行（阿龙 2026-12-20：那个地方还有候选区）。
static void drawSearchStreamStrip(int x0, int y)
{
  char line[64];
  char vol[8];
  snprintf(vol, sizeof(vol), "%u", (unsigned)netRadioVolume());
  const int volIconW = 6, volGap = 5;

  int lanes = 0;
  bool laneDirect = false, rangeOk = true;
  const bool showLane = netLaneDisplay(lanes, laneDirect, &rangeOk);
  char laneTxt[3] = {0, 0, 0};
  if(showLane) snprintf(laneTxt, sizeof(laneTxt), "%d", lanes);

  const int iconW = 7;
  const int x1 = DISPLAY_WIDTH - 46;   // 右侧台数与 WiFi 图标（最左沿 ~280）留开
  const int n = buildStreamText(line, sizeof(line), x1 - x0 - 24);
  int tw = spr.textWidth(line, FONT_SMALL);
  if(n == 4)
    tw += spr.textWidth("/", FONT_SMALL) + volIconW + volGap +
          spr.textWidth(vol, FONT_SMALL);
  const int laneW = showLane ? spr.textWidth(laneTxt, FONT_SMALL) : 0;
  const int laneGap = 3, gIcon = 1;
  const int total = laneW + (showLane ? laneGap : 0) + iconW + gIcon + tw;
  const int cx = x0 + (x1 - x0) / 2;
  int x = cx - total / 2;
  if(x < x0) x = x0;

  // 并发路数显示；源不支持分片时红叉压在数字上（同列表页）。
  if(showLane)
  {
    spr.setTextDatum(TR_DATUM);
    spr.setTextColor(laneDirect ? (uint16_t)NET_LANE_DIRECT
                              : (uint16_t)NET_LANE_TUNNEL, TH.bg);
    spr.drawString(laneTxt, x + laneW, y, FONT_SMALL);
    if(!rangeOk)
    {
      const int crossX = x + (laneW > 6 ? (laneW - 6) / 2 : 0);
      const int cy = y + 7;
      spr.drawLine(crossX,     cy - 3, crossX + 6, cy + 3, NET_ROW_RED);
      spr.drawLine(crossX + 6, cy - 3, crossX,     cy + 3, NET_ROW_RED);
    }
  }

  // 播放图标：正在播绿▶；连接中/暂停黄⏸（同列表页口径）。
  const int iconX = x + laneW + (showLane ? laneGap : 0);
  const bool playing = (netRadioState() == NETRADIO_PLAYING) && !netRadioPaused();
  const uint16_t iconColor = playing ? NET_ICON_PLAY : NET_ICON_PAUSE;
  if(playing)
    spr.fillTriangle(iconX, y + 3, iconX, y + 12, iconX + iconW, y + 7, iconColor);
  else
  {
    spr.fillRect(iconX + 1, y + 3, 2, 9, iconColor);
    spr.fillRect(iconX + 4, y + 3, 2, 9, iconColor);
  }

  spr.setTextDatum(TL_DATUM);
  spr.setTextColor(TH.text, TH.bg);
  spr.drawString(line, iconX + iconW + gIcon, y, FONT_SMALL);
  if(n == 4)
  {
    int tx = iconX + iconW + gIcon + spr.textWidth(line, FONT_SMALL);
    spr.drawString("/", tx, y, FONT_SMALL);
    tx += spr.textWidth("/", FONT_SMALL);
    drawSpeakerGlyph(spr, tx, y, TH.text);
    tx += volIconW + volGap;
    spr.drawString(vol, tx, y, FONT_SMALL);
  }
}

// 电台搜索 page. selectable = false draws the same page inside the right
// pane as a preview while the desktop row is highlighted.
//
// Layout (320 px wide):
//   2..32   "说明"                34..174  query box
//   4..9    left bar, 5 px        15..135  keyboard, 5 x 6 cells of 20 px
//   141..146 right bar, 5 px      152..316 result list, 6 rows
static void drawSearchPane(bool selectable)
{
  if(!selectable)
  {
    drawNetPane("电台搜索");
    drawSearchButton(PANE_X + 4, 28, 40, "本地", 0);

    const int bx = PANE_X + 48;
    const int bw = PANE_W - 52;
    spr.fillRoundRect(bx, 28, bw, 20, 2, TH.menu_bg);
    spr.drawRoundRect(bx, 28, bw, 20, 2, netBorderDim());
    spr.setTextDatum(ML_DATUM);
    spr.setTextColor(TH.menu_item, TH.menu_bg);
    spr.drawString(fitText("本地:", bw - 6, FONT_SMALL).c_str(), bx + 3, 38,
                   FONT_SMALL);

    // Compact 5 x 6 keyboard, centred in the pane.
    const int kw = 16;
    const int ks = 18;
    const int totalW = SEARCH_KEY_COLS * ks - (ks - kw);
    const int kx = PANE_X + (PANE_W - totalW) / 2;
    const int ky = 50;
    for(int r = 0; r < SEARCH_KEY_ROWS; r++)
      for(int c = 0; c < SEARCH_KEY_COLS; c++)
      {
        char lbl[4];
        searchKeyLabel(r * SEARCH_KEY_COLS + c, lbl, sizeof(lbl));
        const int x = kx + c * ks;
        const int y = ky + r * ks;
        spr.fillRoundRect(x, y, kw, kw, 2, TH.menu_bg);
        spr.drawRoundRect(x, y, kw, kw, 2, netBorderDim());
        spr.setTextDatum(MC_DATUM);
        spr.setTextColor(TH.menu_item, TH.menu_bg);
        spr.drawString(lbl, x + kw / 2, y + kw / 2, FONT_SMALL);
      }

    return;
  }

  // g54b：键盘层 sprite 缓存——drawScreen 每帧全局清屏（Draw.cpp fillSprite），
  // 旧 g54「净帧保持 spr 上一帧」根本保不住（实测乱屏：键盘区全是桌面
  // 侧栏残影）。改为：键盘层（36键+左右指示条，x0..161/y24..169）画进独立
  // PSRAM sprite sprKeyLayer，每帧 pushSprite 贴回（拷贝 ~47KB <2ms）——
  // 打字帧不再重画 36 键（实测整帧 2.4s，慢点集中在键盘绘制）。
  // 光标行/列/数字模式/英文模式任一变了才重画键盘层（快照对比，不漏点）。
  // 键盘几何（函数级声明——键盘层与动态区都要用）。
  const int keyX = 12;
  const int keyY = 33;   // g101：28→33，键盘整体下移 5px——底边贴屏底（末行键底线 y=169 可见）
  const int rightX = keyX + SEARCH_AREA_W + 6;

  static int s_keyLevel = -1, s_keyRow = -1, s_keyCol = -1;
  static bool s_keyDigit = false, s_keyEng = false;
  static bool s_keyLayerReady = false;
  if(!s_keyLayerReady)
  {
    sprKeyLayer.setPsram(true);
    sprKeyLayer.setColorDepth(16);
    s_keyLayerReady = (sprKeyLayer.createSprite(162, 146) != NULL);
  }
  const bool keyDirty =
      !s_keyLayerReady ||
      (searchRowLevel != s_keyLevel) || (searchRow != s_keyRow) ||
      (searchCol != s_keyCol) || (searchDigitMode != s_keyDigit) ||
      (searchEnglishMode != s_keyEng);
  uint32_t g67_keyMs = 0;   // g67：键盘层重建耗时（diagnose 静置后首帧 600ms）
  if(keyDirty)
  {
    const uint32_t g67_t0 = millis();   // g67
    // 画进键盘层（局部坐标 y-24）；PSRAM 分配失败时兜底直写 spr（旧慢路径）。
    LGFX_Sprite *const kp = s_keyLayerReady ? &sprKeyLayer : &spr;
    const int yoff = s_keyLayerReady ? -24 : 0;
    if(s_keyLayerReady) sprKeyLayer.fillSprite(TH.bg);

    // Left bar: five rows of the keyboard. Green only while level 0 is active.
    // 每格与键盘行同高（20px），上下边对齐。
    for(int r = 0; r < SEARCH_KEY_ROWS; r++)
    {
      const int y = keyY + r * SEARCH_KEY_STEP + yoff;   // g101：与键盘同行基准
      // g11: 指示条贴屏幕最左（x=0）、宽 3px。
      if(searchRowLevel == 0 && searchRow == r)
        kp->fillRect(0, y, 3, SEARCH_KEY_W, NET_ROW_GREEN);
      else
        kp->drawRoundRect(0, y, 3, SEARCH_KEY_W, 1, netBorderDim());
    }

    // 键盘：光标在哪一列就只有那一列亮；右侧只显示台名，不点亮键盘。
    for(int r = 0; r < SEARCH_KEY_ROWS; r++)
    {
      const int y = keyY + r * SEARCH_KEY_STEP + yoff;

      for(int c = 0; c < SEARCH_KEY_COLS; c++)
      {
        char lbl[4];
        searchKeyLabel(r * SEARCH_KEY_COLS + c, lbl, sizeof(lbl));
        const int x = keyX + c * SEARCH_KEY_STEP;

        const bool rowOn =
            ((searchRowLevel == 0 || searchRowLevel == 3) && searchRow == r);

        if(searchRowLevel == 1 && searchRow == r && searchCol == c)
          drawSearchButton(*kp, x, y, SEARCH_KEY_W, lbl, 2);
        else if(rowOn)
          drawSearchButton(*kp, x, y, SEARCH_KEY_W, lbl, 1);
        else
          drawSearchButton(*kp, x, y, SEARCH_KEY_W, lbl, 0);
      }
    }

    // Right bar: the cursor of the left half's third column. 光标在右滚动区
    // 时只有这里亮一格；进右半屏列表以后全暗。
    for(int r = 0; r < SEARCH_KEY_ROWS; r++)
    {
      const int y = keyY + r * SEARCH_KEY_STEP + yoff;   // g101：与键盘同行基准
      // g11: 右滚动区指示条与左条同宽 3px。
      if(searchRowLevel == 3 && searchRow == r)
        kp->fillRect(rightX, y, 3, SEARCH_KEY_W, NET_ROW_GREEN);
      else
        kp->drawRoundRect(rightX, y, 3, SEARCH_KEY_W, 1, netBorderDim());
    }

    s_keyLevel = searchRowLevel; s_keyRow = searchRow; s_keyCol = searchCol;
    s_keyDigit = searchDigitMode; s_keyEng = searchEnglishMode;
    g67_keyMs = millis() - g67_t0;   // g67
  }
  // 每帧把键盘层贴回 spr（drawScreen 已清屏，这里贴回即最新键盘状态）。
  const uint32_t g67_tPush = millis();   // g67
  if(s_keyLayerReady) sprKeyLayer.pushSprite(&spr, 0, 24);
  const uint32_t g67_pushMs = millis() - g67_tPush;   // g67
  const uint32_t g67_tPane = millis();   // g67：动态区起点
  uint32_t g69_candMs = 0;               // g69：dyn 再细分——到候选/联想行画完为止
  const int qlen = (int)strlen(searchQuery);

  // 顶栏只留查询框：去掉「说明」标签和「本地：」前缀，框与下面的键盘
  // 同左边界、同宽度，形成上下对齐。
  // g88：还原查询框到 g63 的原位 x=15（g77 左移到 10、g87 又移到 5，阿龙
  // 看后确认框不对了——左移把框从键盘左边界挪出去了，还原）。
  // 候选/联想/框右侧字仍跟 bx 走，一并还原。
  const int bx = 15;
  const int by = 2;
  // g89：查询框从右侧收窄 10px——左边界不动（键盘对齐），右边界往左挪，
  // 给右边的候选/联想行多让 10px（阿龙：从右边往左边缩小 10 个像素）。
  // 候选/联想/框右侧字定位在 bx+bw+5，bw 变小自动整体右移起点左移。
  const int bw = SEARCH_AREA_W - 10;   // g45：原 130 → 120
  const int bh = 21;   // g52
  spr.fillRoundRect(bx, by, bw, bh, 3, TH.menu_bg);
  spr.drawRoundRect(bx, by, bw, bh, 3,
                    searchRowLevel == 1 ? NET_HINT : netBorder());

  // g16：查询框 = 已选汉字 + 拼音字母（输入法式）。
  char q[40];
  snprintf(q, sizeof(q), "%s%s%s", searchCommitted, searchQuery,
           (strlen(searchQuery) + strlen(searchCommitted)) < 15 ? "_" : "");
  spr.setTextDatum(MC_DATUM);
  spr.setTextColor(TH.text, TH.menu_bg);
  spr.drawString(fitText(String(q), bw - 6, FONT_SMALL).c_str(),
                 bx + bw / 2, by + bh / 2, FONT_SMALL);
  // g107：框右侧不再重复显示已上屏字——已上屏字本来就画在查询框里（阿龙：
  // 现在把它挪到搜索框里面显示了，那个地方就不要显示了；那块要留给
  // 候选/联想行）。正在播时该处改显示播放信息条（▶ 编码/码率/信号/🔊音量
  // ——原来那个地方显示的东西），只有播放的时候显示；打字中（有候选/联想
  // 行占用该区）不画，不叠字。
  if(netRadioState() != NETRADIO_IDLE && qlen == 0 &&
     !(searchCommitted[0] && searchAssoc[0]))
    drawSearchStreamStrip(bx + bw + 5, by + 2);

  // Result list.
  const int listX = rightX + 5 + 6;
  const int listW = DISPLAY_WIDTH - listX - 4;
  const int listY = 23;   // g101：18→23，随键盘整体下移 5px——底边贴屏底（底线 y=169 可见，不被裁）
  // g26：结果框高度 = 键盘底边 - 框顶——左右两区底边对齐（等高，看着舒服）。
  const int listH = (keyY + (SEARCH_KEY_ROWS - 1) * SEARCH_KEY_STEP + SEARCH_KEY_W) - listY;

    // g21：候选分页——有拼音时画「1中 2种 3钟 4忠 ＞」（有更多候选时带 ＞）；
    // 页>0 时行首画「＜」（回上一页）。间距统一 3px（分段绘制）。
    // g22：候选行——一次取全量，分页切片；拼音没变不重算（缓存，省 762 次二分/帧）。
    static char lastCandQuery[16] = "";
    static char lastCandAll[64] = "";
    // g39：英文模式（纯字母拼写）——候选行不显示。
    // g47：候选行水平居中于右半屏（垂直回顶部——by+bh/2）。
    // g56：候选行上移 2px（12→10）。16px 字（font_cn_16）ML_DATUM 在 y12 时
    // 字形跨 y4~19，底部 2px 被列表框顶边框（listY=18，列表块后画）盖住——
    // 阿龙报「1234 显示不全」。y10 → 字形 y2~17，完全避开框顶；左右居中
    // 不变（g47：cx = listX + listW/2 - 104/2）。
    const int candCenterY = by + bh / 2 - 2;
    if(qlen > 0 && !searchEnglishMode)
    {
      char all[64];
      // g79：按页取候选——缓存键加页号，每页都是全局去重后的切片（原来只
      // 缓存 offset=0 那一页，page>0 空白；跨页还会重复）。
      static int lastCandPageCache = -1;
      if(strcmp(searchQuery, lastCandQuery) != 0 || lastCandPageCache != (int)searchCandPage)
      {
        pinyinCandidatesPage(searchQuery, searchCandPage, all, sizeof(all));
        // g56/g79 诊断：拼音或页变时打一条候选状态（q=输入 eng=n=本页字数）。
        sysLog("dbg", "g56 cand q=%s eng=%d n=%d page=%d",
               searchQuery, (int)searchEnglishMode,
               (int)(strlen(all) / 3), (int)searchCandPage);
        memcpy(lastCandAll, all, sizeof(all));
        memcpy(lastCandQuery, searchQuery, sizeof(lastCandQuery));
        lastCandPageCache = (int)searchCandPage;
      }
      memcpy(all, lastCandAll, sizeof(all));
      const int candTotal = (int)strlen(all) / 3;
      // g48：查不到候选（缩写输入 rz/zgzs、生僻拼音）——不画「没有候选字」噪音，
      // 缩写直接走台名搜索（首字母匹配链路已通）。
      if(candTotal == 0)
      {
        // 不画候选行——缩写/无候选时安静，不显示「没有候选字」。
      }
      else
      {
        const int page = searchCandPage;
        // g60：候选区左移+等宽（阿龙：整体往左挪、距搜索框右边框 5px、
        // 格子等宽）。起点 = bx+bw+5 = 158（查询框右边框往右 5px，跟框
        // 走，不写死坐标）；每格 28px = 数字槽 12px（ML at cx）+ 汉字槽
        // 16px（ML at cx+12），内容不越格、四格等宽自然衔接——原来
        // cellW=26 塞不下 12+16=28px，汉字越格 2px 挤下一格，看着挤
        // 「显示不全」；4 格共 112px（158~270），翻页「＞」落 x~285，
        // 不再撞 WiFi 图标（圆心 ~306）。
        // g62：格子紧凑无间隔（阿龙：「1人2融3仁4如 就这样排，不要间隔」）。
        // 每格 26px = 数字槽 10px（ML at cx）+ 汉字槽 16px（ML at cx+10）正好
        // 无缝衔接——数字后直接跟字、字后直接下一数字，去掉原来的空隙。
        const int cellW = 26;
        // g63：候选区整体左移 10px 撤销（阿龙：挪回来）——恢复 bx+bw+5。跟框右边界走。
        // g77：框左移 5px 后，这里跟着 bx 走，自动同步左移，额外保持 5px 间距。
        int cx = bx + bw + 5;
        // g86：行首/行尾符号紧贴数字或汉字——不再占满一格居中，只留 9px
        // 窄槽（ML 对齐、紧跟上一字），阿龙：「< ＞ 符号紧贴着数字或者汉字」。
        const int markW = 9;
        if(page > 0)
        {
          spr.setTextDatum(ML_DATUM);
          spr.setTextColor(NET_HINT, TH.bg);
          spr.drawString("<", cx, candCenterY, FONT_SMALL);
          cx += markW;
        }
        // g41：只画实际存在的候选——1个→只「1中」；2个→不画三四；3个→不画四。
        // g79：本页已切片（all 只装本页 4 个），从 0 开索引。
        for(int i = 0; i < 4; i++)
        {
          const int ai = i * 3;
          if(!all[ai]) break;   // 候选用完就停（不画空格子）
          // g66：显式拷 3 字节单字（同联想行——String 指针构造读到尾，多候选
          // 时同样会堆叠，一并修掉）。
          char one[4] = {all[ai], all[ai + 1], all[ai + 2], 0};
          char num[2] = {(char)('1' + i), 0};
          // 数字在格左半、字在格右半——等宽不挤。
          spr.setTextDatum(ML_DATUM);
          spr.setTextColor(NET_HINT, TH.bg);
          spr.drawString(num, cx, candCenterY, FONT_SMALL);
          spr.setTextDatum(ML_DATUM);
          spr.drawString(one, cx + 10, candCenterY, FONT_SMALL);
          cx += cellW;
        }
        // g79：翻页判据——拿候选总数（全局去重后的真实个数）跟本页末尾比。
        // 末尾 = 本页首字序号 + 本页字数；总数更大 → 还有下一页。
        char probe[16];
        const int totalCand = pinyinCandidatesPage(searchQuery, page, probe, sizeof(probe));
        const int candCount = (int)strlen(all) / 3;
        const bool hasMore = (page * 4 + candCount < totalCand);
        // g83/g86：行尾状态符——有下一页画「>」，末页（含单页）画「<」；
        // 紧贴最后一个字（ML、只占 9px），页码接在它后面。
        if(hasMore)
        {
          spr.setTextDatum(ML_DATUM);
          spr.setTextColor(NET_HINT, TH.bg);
          spr.drawString(">", cx, candCenterY, FONT_SMALL);   // g68：ASCII
        }
        else
        {
          spr.setTextDatum(ML_DATUM);
          spr.setTextColor(NET_HINT, TH.bg);
          spr.drawString("<", cx, candCenterY, FONT_SMALL);
        }
        if(totalCand > 4)
        {
          char pg[12];
          snprintf(pg, sizeof(pg), "%d/%d", page + 1, (totalCand + 3) / 4);
          spr.setTextDatum(ML_DATUM);
          spr.setTextColor(NET_HINT, TH.bg);
          spr.drawString(pg, cx + markW + 2, candCenterY, FONT_SMALL);
        }
      }
    }
    else if(searchCommitted[0] && searchAssoc[0])
    {
      // g84：联想行翻页——与候选行同一套逻辑：4 字/页，页>0 行首「<」，
      // 还有下一页行尾「>」，末页（含单页）行尾「<」，多页带页码 pg/总页；
      // 数字 1-4 选的是当前页的字（选择入口在 clickNetPlaySearch）。
      // 旧版把联想最多 4 个写死且无翻页，是因为台名表后字上限 6、取数处
      // 只取 4（stationNextChars cnt<4），数据本身装得下。
      const int assocN = (int)strlen(searchAssoc) / 3;
      const int apage = searchAssocPage;
      const int acellW = 26;
      int ax = bx + bw + 5;   // 与候选行同起点（查询框右边框+5px）
      const int amarkW = 9;   // g86：行首/行尾符号窄槽，紧贴数字或汉字
      if(apage > 0)
      {
        spr.setTextDatum(ML_DATUM);
        spr.setTextColor(NET_HINT, TH.bg);
        spr.drawString("<", ax, candCenterY, FONT_SMALL);
        ax += amarkW;
      }
      for(int i = 0; i < 4; i++)
      {
        const int idx = apage * 4 + i;
        if(idx >= assocN) break;
        char one[4] = {searchAssoc[idx * 3], searchAssoc[idx * 3 + 1],
                       searchAssoc[idx * 3 + 2], 0};
        char num[2] = {(char)('1' + i), 0};
        spr.setTextDatum(ML_DATUM);
        spr.setTextColor(NET_HINT, TH.bg);
        spr.drawString(num, ax, candCenterY, FONT_SMALL);
        spr.setTextDatum(ML_DATUM);
        spr.drawString(one, ax + 10, candCenterY, FONT_SMALL);
        ax += acellW;
      }
      const bool assocMore = (apage * 4 + 4 < assocN);
      if(assocMore)
      {
        spr.setTextDatum(ML_DATUM);
        spr.setTextColor(NET_HINT, TH.bg);
        spr.drawString(">", ax, candCenterY, FONT_SMALL);
      }
      else
      {
        spr.setTextDatum(ML_DATUM);
        spr.setTextColor(NET_HINT, TH.bg);
        spr.drawString("<", ax, candCenterY, FONT_SMALL);
      }
      if(assocN > 4)
      {
        char pg[12];
        snprintf(pg, sizeof(pg), "%d/%d", apage + 1, (assocN + 3) / 4);
        spr.setTextDatum(ML_DATUM);
        spr.setTextColor(NET_HINT, TH.bg);
        spr.drawString(pg, ax + amarkW + 2, candCenterY, FONT_SMALL);
      }
    }
    else if(searchCommitted[0] && !searchAssoc[0])
    {
      // g78 诊断：有已上屏字但联想空——之前无日志，看不出是谁清的/没填。
      static char lastDiag2[24] = "";
      if(strcmp(searchCommitted, lastDiag2) != 0)
      {
        strlcpy(lastDiag2, searchCommitted, sizeof(lastDiag2));
        sysLog("dbg", "g78 联想空 committed=%s", searchCommitted);
      }
    }
  // g95：重搜档不显示电台列表——只显示两边搜索状态（阿龙：点重搜显示
  // 「本地搜索完成，网络搜索完成」；电台列表只在本地/网络档显示）。
  if(searchTab == 2)
  {
    spr.drawRoundRect(listX, listY, listW, listH, 3, netBorderDim());
    spr.setTextDatum(MC_DATUM);
    spr.setTextColor(NET_HINT, TH.menu_bg);
    if(searchResearched)
    {
      char l1[40];
      snprintf(l1, sizeof(l1), "本地搜索完成 %d 台", searchResLocalN);
      spr.drawString(l1, listX + listW / 2, listY + 34, FONT_SMALL);
      char l2[64];
      if(netSearchDone)   // g95：镜像有响应（含 0 结果）=完成；连不上则报原因
        snprintf(l2, sizeof(l2), "网络搜索完成 %d 台", netSearchResultCount);
      else
        snprintf(l2, sizeof(l2), "网络：%s",
                 netSearchStatus[0] ? netSearchStatus : "未搜");
      spr.drawString(l2, listX + listW / 2, listY + 52, FONT_SMALL);
    }
    else
    {
      spr.drawString("点一下重新搜索", listX + listW / 2, listY + 34, FONT_SMALL);
    }
    drawSearchTabs(listX, listY + 2, listW);
    spr.fillRect(listX + listW - 4, listY, 3, listH, netBorderDim());
  }
  else if(searchMatchCount > 0)
  {
    g69_candMs = millis() - g67_tPane;   // g69：查询框+候选/联想行到此为止
    drawSearchListArea();   // g53：列表区独立成函数，供整屏与转动局刷共用
  }
  else
  {
    // 光标在右侧时把框边画成绿色，明确告诉用户"焦点已经交给右边了"。
    spr.drawRoundRect(listX, listY, listW, listH, 3,
                     (searchRowLevel == 2 || searchListMode) ? NET_HINT : netBorderDim());
    // g18：按钮行在列表行之后画（z 序最上，保证不被台名行盖住）。
    // g18：搜过但 0 结果 → 框内居中显示「没有」（本地档）。
    if(searchDid && !searchSearching && searchMatchCount == 0 &&
       (qlen > 0 || searchCommitted[0]))
    {
      spr.setTextDatum(MC_DATUM);
      spr.setTextColor(NET_HINT, TH.menu_bg);
      // g94：网络档显示网搜具体状态——连不上电台库 / 电台库没有此台 /
      // WiFi 未连接，不再笼统「没有」（分不清没搜到还是源连不上）。
      // g100：网搜只在点「重搜」时跑——网络档**从没搜过**（无状态）时显示
      // 操作引导，不显示「没有」（没搜过不等于没有）。
      const char *zeroTxt = "没有";
      if(searchTab == 1)
        zeroTxt = netSearchStatus[0] ? netSearchStatus : "点「重搜」开始搜索";
      spr.drawString(zeroTxt, listX + listW / 2, listY + 34, FONT_SMALL);
    }
    // 提示放到按钮行下方。
    else if(searchSearching)
    {
      spr.setTextDatum(ML_DATUM);
      spr.setTextColor(NET_HINT, TH.bg);
      spr.drawString("正在搜索全球电台库", listX, by + bh / 2, FONT_SMALL);   // g94：写明数据源
    }
    else
    {
      spr.setTextDatum(ML_DATUM);
      spr.setTextColor(NET_HINT, TH.bg);
      // g94：网络档待机提示写明数据源与前提；g100：网搜改为只认「重搜」
      // 点击，转到本档不再自动搜——提示只引导输入，搜的动作看框内引导。
      // 本地档保持原提示。
      spr.drawString(searchTab == 1 ? "全球电台库·输字"
                                    : "输入电台名称匹配",
                     listX, by + bh / 2, FONT_SMALL);
    }
    // g18：按钮行最后画（z 序最上，不被台名行盖住）。
    drawSearchTabs(listX, listY + 2, listW);
    // Empty scroll-bar track, so the pane does not look broken.
    spr.fillRect(listX + listW - 4, listY, 3, listH, netBorderDim());
  }

  // g67 诊断：搜索页帧分段（>150ms 才打）——定位「静置后首帧 desk 783ms
  // vs 活跃期 182ms」多出的 ~600ms 花在哪段。key=键盘层重建 dyn=动态区
  // （查询框+候选+列表）push=贴回。复现方法：搜索页静置 30s+转动一次。
  {
    const uint32_t g67_dynMs = millis() - g67_tPane;
    if(millis() - (g67_tPane - g67_pushMs - g67_keyMs) > 150)
      sysLog("dbg", "g67 搜索帧 key=%u dyn=%u push=%u total=%u dirty=%d",
             (unsigned)g67_keyMs, (unsigned)g67_dynMs, (unsigned)g67_pushMs,
             (unsigned)(g67_keyMs + g67_pushMs + g67_dynMs), (int)keyDirty);
    // g69：dyn 再细分——cand=查询框+候选/联想行，其余=list 列表区。
    if(g67_dynMs > 150)
      sysLog("dbg", "g69 搜索动态区 细分 cand=%u list=%u",
             (unsigned)g69_candMs, (unsigned)(g67_dynMs - g69_candMs));
  }

  // g82：搜索页也画短按/长按提示窗（0.4s「选择电台→」/「←输入搜台」、1s「设置」）
  // ——提示逻辑一直在跑（g7 HINT shown 日志可见），但搜索页从没画过它，
  // 阿龙报「400ms/1000ms 弹窗没了」。放在最后画，压在列表/按钮行之上。
  if(holdHintUi) drawNetHoldHint(holdHintUi);
}

// g53：搜索页右侧列表区独立绘制（spr）。整屏 drawSearchPane 与转动局刷
// netSearchCursorRedraw() 共用——转动列表光标时只重画这一块（框+按钮行+
// 可见行+滚动条+台数），静态区（键盘/顶栏/左条）保持 spr 上一帧，
// pushSprite 整屏推（push 仅 ~9ms）。80MHz 降频下整屏 desk 段实测 1.2s，
// 局刷后 <100ms——这是「搜索页转动延迟 1-2 秒」的定点修复。
static void drawSearchListArea()
{
  const int keyX = 12;
  const int rightX = keyX + SEARCH_AREA_W + 6;
  const int listX = rightX + 5 + 6;
  const int listY = 23;   // g101：随键盘整体下移 5px，底边贴屏底（底线 y=169 可见）
  const int listW = DISPLAY_WIDTH - listX - 4;
  const int listH = (33 + (SEARCH_KEY_ROWS - 1) * SEARCH_KEY_STEP + SEARCH_KEY_W) - listY;   // g101：键盘底边基准 28→33

  // g104：先把列表框内部整块擦成背景再画——g53 局刷路径 spr 保留上一帧，
  // 旧帧的高亮框/播放图标/台名不擦会一直叠着：转一格旧高亮不消失、再转
  // 又多一行，越转越多（阿龙：「高亮不是当前那个，而是轮流的就高亮下来
  // 了」）。整屏路径刚 fillSprite(TH.bg)，这里重复擦一帧无害。
  spr.fillRoundRect(listX + 1, listY + 1, listW - 2, listH - 2, 2, TH.bg);

  // 光标进右侧时框边变绿，选中台就画在框里面这一行上。
  spr.drawRoundRect(listX, listY, listW, listH, 3,
                   searchRowLevel == 2 ? NET_HINT : netBorderDim());
  drawSearchTabs(listX, listY + 2, listW);   // g27：按钮行两支都画
  drawNetScrollBar(listX + listW - 4, listY, listH,
                   searchListScroll, SEARCH_KEY_ROWS, searchMatchCount);

  // g106：正在播的若已不是记忆的「最后从搜索页起播的台」（别处起了新播放），
  // 作废记忆——防止之后停播时把红■误挂到早已过期的旧台行上。只在 PLAYING
  // 判（CONNECTING 期引擎字段还在铺，别误杀）。
  if(netRadioState() == NETRADIO_PLAYING && searchPlayFlat >= 0 &&
     !searchItemOnAir(searchPlayFlat))
    searchPlayFlat = -1;

  const int rowH = SEARCH_KEY_STEP;   // 与键盘行同距，逐行上下对齐
  const int rowsTop = listY + 20;     // g22：列表行从按钮行下方开始
  const int contentW = listW - 3 - 6;
  for(int matchIdx = searchListScroll;
      matchIdx < searchMatchCount &&
      matchIdx < searchListScroll + SEARCH_KEY_ROWS + 1; matchIdx++)
  {
    const int flat = searchHits ? searchHits[matchIdx].flat : -1;
    const char *name = searchItemName(flat);
    if(!name || !name[0]) continue;

    const int y = rowsTop + (matchIdx - searchListScroll) * rowH;
    if(y + SEARCH_KEY_W > listY + listH) break;
    const int hlX = rightX + 5 + 1;
    const bool picked =
        (searchRowLevel == 2 && matchIdx == searchListCursor);
    if(picked)
    {
      spr.fillRoundRect(listX + 2, y - 1, listW - 8, SEARCH_KEY_W + 2, 2,
                        TH.menu_hl_bg);
      spr.drawRoundRect(listX + 2, y - 1, listW - 8, SEARCH_KEY_W + 2, 2,
                        NET_HINT);
    }
    const bool onAir = searchItemOnAir(flat);
    // g106：正在播 → 绿▶+台名绿；已停止（最后从搜索页起播、现已停）→
    // 红■（阿龙：本地档/网络档一样，只有播放、停止两个图标，不要暂停）。
    const bool stopped =
        (!onAir && netRadioState() == NETRADIO_IDLE && flat == searchPlayFlat);
    // g91：网络档的台名前画小网络图标（小地球，8x8）——与本地台区分
    //（阿龙：搜出来的电台前面都加一个网络图标，小一点）。
    const int nrLocal = netRadioCount() + qtfmCount();
    const bool netTag = (searchTab == 1 && flat >= nrLocal && flat < nrLocal + netSearchResultCount);
    const int iconShift = (netTag ? 12 : 0);
    const String label =
        fitText(String(name), contentW - 4 - ((onAir || stopped) ? 8 : 0) - iconShift, FONT_SMALL);
    spr.setTextDatum(ML_DATUM);
    // g106：正在播的台行字变绿（与最近播放/收藏等列表口径一致：选中行仍白字）。
    spr.setTextColor(picked ? TH.text : (onAir ? NET_ROW_GREEN : TH.text),
                     picked ? TH.menu_hl_bg : TH.menu_bg);
    if(onAir)
      spr.fillTriangle(hlX + 5, y + 6, hlX + 5, y + SEARCH_KEY_W - 6,
                       hlX + 11, y + SEARCH_KEY_W / 2, NET_ICON_PLAY);
    else if(stopped)
      spr.fillRect(hlX + 5, y + SEARCH_KEY_W / 2 - 3, 6, 6, NET_ICON_STOP);
    if(netTag)
    {
      // 小地球：8x8 圓 + 经纬线，NET_HINT 色，中心 (hlX+7, y+W/2)。
      const int cx = hlX + 7 - (onAir ? 0 : 0);
      const int cy = y + SEARCH_KEY_W / 2;
      const int tx = onAir ? 14 : 6;
      spr.drawCircle(tx + cx, cy, 4, NET_HINT);
      spr.drawFastVLine(tx + cx, cy - 4, 8, NET_HINT);
      spr.drawFastHLine(tx + cx - 4, cy, 8, NET_HINT);
      // 上下纬线弧：两个短弧模拟
      spr.drawLine(tx + cx - 3, cy - 2, tx + cx + 3, cy - 2, netBorderDim());
      spr.drawLine(tx + cx - 3, cy + 2, tx + cx + 3, cy + 2, netBorderDim());
    }
    spr.drawString(label.c_str(), hlX + ((onAir || stopped) ? 14 : 6) + iconShift,
                   y + SEARCH_KEY_W / 2, FONT_SMALL);
  }

  char cnt[24];
  snprintf(cnt, sizeof(cnt), "%d", searchMatchCount);
  spr.setTextDatum(MR_DATUM);
  spr.setTextColor(NET_HINT, TH.bg);
  const int numRight = PANE_X + PANE_W - 9 - 7 - 6;   // 台数右端，和 WiFi 左沿留 6px
  spr.drawString(cnt, numRight, 10, FONT_SMALL);
}

// g53：搜索页列表转动局刷的门控。只放行「搜索页打开 + 列表浏览态 +
// 有结果」——此时转动改的是右侧列表的选中行/滚动窗口，键盘/顶栏/左条
// 都没变，可以只重画列表区。其余状态（打字/按钮行/0 结果）照旧整屏。
// g103：覆盖层开着时画面不是纯列表——设置菜单/音量框/失败页/说明/日志/
// 属性/长按提示/快进快退/全球通/电视都画在搜索页之上（与
// netPlaySteadyLocalOk 的覆盖层清单同口径；R712 的转光标局刷靠它排除，
// g53 自查条件时漏了）。此时只刷列表区会把覆盖层留在旧帧：菜单里转/
// 调音量画面全不动——2026-12-20 现场取证实锤的「设置菜单假死」根因
//（g7 MENU opened 后每格旋转都落进 probeSlow"搜索转列表"局刷，菜单
// 那帧永远不重画；输入其实全生效，只是屏幕不刷）。覆盖层开着一律整屏。
bool netSearchCursorRedrawOk()
{
  if(netPlayScreenOff()) return(false);
  if(!searchUi || !searchListMode || searchMatchCount <= 0) return(false);
  if(playerMenuUi || defaultBootAskUi || enterWaitUi || helpUi || failInfoUi ||
     playerInfoUi || playerSysUi || playerLogUi || holdHintUi || playerSeekUi ||
     globalUi || tvUi) return(false);
  return(true);
}

// g53：转光标时只重绘搜索页右侧列表区到 spr，静态区保持上一帧，
// 整屏 pushSprite（push 仅 ~9ms）。与 R712 netPlayCursorRedraw 同范式。
void netSearchCursorRedraw()
{
  if(!netSearchCursorRedrawOk()) return;
  drawSearchListArea();
  spr.pushSprite(0, 0);
}

// One-line live status used by the 使用说明 sheet: playback state, volume,
// Wi-Fi and the I2S wiring (this used to be the bottom status bar).
static void netPlayStatusLine(char *buf, size_t len)
{
  if(netRadioLastError() != 0)
  {
    snprintf(buf, len, "%s：%s",
             netRadioLastError() == 2 ? "音频初始化失败" : "连接失败",
             netRadioLastFailName());
    return;
  }

  char state[80];
  switch(netRadioState())
  {
    case NETRADIO_PLAYING:
      strlcpy(state, netRadioPaused() ? "已暂停" : "播放中", sizeof(state));
      break;
    case NETRADIO_CONNECTING:
      strlcpy(state, "连接中...", sizeof(state));
      break;
    default:
    {
      int bclk, lrc, dout;
      netRadioPins(bclk, lrc, dout);
      snprintf(state, sizeof(state), "%s 音量=%d BCLK=%d LRC=%d DIN=%d",
               WiFi.status() == WL_CONNECTED ? "WiFi已连" : "未连WiFi",
               netRadioVolume(), bclk, lrc, dout);
      break;
    }
  }

  if(netRadioCurrent() >= 0 &&
     (netRadioState() == NETRADIO_PLAYING ||
      netRadioState() == NETRADIO_CONNECTING))
    snprintf(buf, len, "%s：%s", state, netRadioName(netRadioCurrent()));
  else if(netRadioState() != NETRADIO_IDLE && netRadioFileLabel()[0])
    snprintf(buf, len, "%s：%s", state, netRadioFileLabel());
  else
    strlcpy(buf, state, len);
}

// 换行禁断：断点后的首字符若是量词/标点，就不能在这里断（R80：系统信息页
// 曾出现「错误日志：24」+「条（运行日志）」，90 秒 / 5 分 / 30% 同理）。
static bool wrapNoBreakAt(const String &t, unsigned int at)
{
  static const char *const no[] = {
    "条", "分", "秒", "个", "%", "，", "。", "、", "）", ")", "：", "；", "！", "？"
  };
  if(at >= t.length()) return(false);
  const char *s = t.c_str() + at;
  for(unsigned int k = 0; k < sizeof(no) / sizeof(no[0]); k++)
  {
    const size_t l = strlen(no[k]);
    if(at + l <= t.length() && !strncmp(s, no[k], l)) return(true);
  }
  return(false);
}

// Draw a UTF-8 string wrapped to maxW over at most maxLines lines. CJK text
// breaks anywhere, Latin text prefers the last space; a remainder that still
// does not fit on the last line is ellipsised instead of running off the sheet.
static int drawTextWrapped(const String &text, int x, int y, int maxW,
                           int lineH, int maxLines, bool center)
{
  int line = 0;
  unsigned int i = 0;

  spr.setTextDatum(center ? TC_DATUM : TL_DATUM);
  const int tx = center ? x + maxW / 2 : x;

  while(i < text.length() && line < maxLines)
  {
    if(line == maxLines - 1)
    {
      String rest = text.substring(i);
      rest.trim();
      spr.drawString(fitText(rest, maxW, FONT_SMALL).c_str(), tx, y + line * lineH,
                     FONT_SMALL);
      line++;
      break;
    }

    unsigned int fit = i;
    unsigned int brk = 0;
    unsigned int end = i;
    bool overflow = false;
    while(end < text.length())
    {
      unsigned int next = end;
      do { next++; } while(next < text.length() && ((uint8_t)text[next] & 0xC0) == 0x80);
      if(spr.textWidth(text.substring(i, next).c_str(), FONT_SMALL) > maxW)
      {
        overflow = true;
        break;
      }
      fit = next;
      // 只在第 4 个字符之后的空格处断行：说明/属性/日志统一用 "- " 前缀，
      // 它后面那个空格（next==2）绝不能当断点，否则整行只剩一个 "-"，
      // 内容被挤到下一行去（R47）。
      if(text[next - 1] == ' ' && next >= 4) brk = next;
      end = next;
    }
    if(fit == i)
    {
      do { fit++; } while(fit < text.length() && ((uint8_t)text[fit] & 0xC0) == 0x80);
    }
    else if(overflow && brk > i)
      fit = brk;

    // 断点后是量词/标点时往前退：先退过空白，再把前面的 ASCII 数字整体
    // 一起退，保证 "24 条" / "90 秒" / "30%" 不被拆到两行（R80）。
    while(fit > i && wrapNoBreakAt(text, fit))
    {
      unsigned int p = fit;
      do
      {
        p--;
        while(p > i && ((uint8_t)text[p] & 0xC0) == 0x80) p--;
      } while(p > i && text[p] == ' ');
      if(p <= i) break;
      unsigned int q = p;
      while(q > i && ((text[q] >= '0' && text[q] <= '9') || text[q] == '.'))
      {
        q--;
        while(q > i && ((uint8_t)text[q] & 0xC0) == 0x80) q--;
      }
      fit = (q < p) ? (q + 1) : p;
    }

    String part = text.substring(i, fit);
    part.trim();
    spr.drawString(part.c_str(), tx, y + line * lineH, FONT_SMALL);
    i = fit;
    while(i < text.length() && text[i] == ' ') i++;
    line++;
  }
  return(line);
}

// 使用说明 sheet, opened from the hold-menu. It carries the usage hints and
// the live status that used to run along the bottom of the desktop.
static void drawNetHelp()
{
  const int x = 8, y = 2, w = 304, h = 166;

  spr.fillRoundRect(x, y, w, h, 4, TH.menu_bg);
  spr.drawRoundRect(x, y, w, h, 4, netBorder());
  spr.setTextDatum(TC_DATUM);
  spr.setTextColor(TH.menu_hdr, TH.menu_bg);
  spr.drawString("使用说明", x + w / 2, y + 4, FONT_SMALL);
  spr.drawFastHLine(x + 4, y + 22, w - 8, netBorder());

  static const char *const pageOps[] =
  {
    "旋转：选择项目",
    "播放页旋转：上一曲/下一曲",
    "点击：进入、播放、暂停",
    "按住0.4秒松开：返回上一步",
    "按住1.2秒：打开设置",
  };
  static const char *const pagePlay[] =
  {
    "支持格式：mp3 wav ogg opus m4a aac",
    "wma ape flac 等不支持，不显示",
    "设置：音量 亮度 熄屏 休眠 循环 主题 收藏",
    "设置→文件属性：看当前文件详情",
    "设置→收藏当前：不播放也能收藏",
    "手动选的播放失败会弹详情页",
  };

  // Two pages: rotation flips, a click closes (see doNetPlay/clickNetPlay).
  const char *const *lines = helpPage ? pagePlay : pageOps;
  const int count = helpPage ? (int)ITEM_COUNT(pagePlay)
                             : (int)ITEM_COUNT(pageOps);

  // The CN font has yAdvance 16: 17 px leaves a one-pixel gap between rows.
  spr.setTextDatum(TL_DATUM);
  spr.setTextColor(NET_HINT, TH.menu_bg);
  for(int i = 0; i < count; i++)
  {
    spr.fillCircle(x + 8, y + 26 + i * 17 + 6, 1, NET_HINT);
    spr.drawString(lines[i], x + 13, y + 26 + i * 17, FONT_SMALL);
  }

  // Live status: player state, volume, Wi-Fi and the I2S pins. One row here
  // (the six help rows above need the space); 系统信息 shows the rest.
  char status[96];
  netPlayStatusLine(status, sizeof(status));
  spr.setTextColor(NET_HINT, TH.menu_bg);
  drawTextWrapped(String(status), x + 12, y + 130, w - 24, 16, 1);

  char foot[48];
  snprintf(foot, sizeof(foot), "%u/2  旋转翻页  点击关闭",
           (unsigned)(helpPage + 1));
  spr.setTextDatum(TL_DATUM);
  spr.setTextColor(NET_HINT, TH.menu_bg);
  spr.drawString(foot, x + 12, y + 148, FONT_SMALL);
}

// Centred hold prompt: "←返回" from 0.4 s into a hold (releasing now goes one
// step back), turned into "设置" at 1 s while the sheet is about to open. The
// CN font only carries →, so the ← is drawn like the one in the 设置 sheet.
static void drawNetHoldHint(uint8_t mode)
{
  static const char *const backText = "返回";
  static const char *const setText = "设置";
  static const char *const pickText = "选择电台";
  static const char *const typeText = "输入搜台";

  const bool back = (mode == 1);
  const bool pick = (mode == 3);   // 搜索页左侧：选择电台 →
  const bool type = (mode == 4);   // 搜索页右侧：← 输入搜台
  const char *text = back ? backText
                     : pick ? pickText
                     : type ? typeText
                     : setText;
  const bool arrowLeft = back || type;
  const bool arrowRight = pick;
  const bool hasArrow = arrowLeft || arrowRight;

  const int cx = DISPLAY_WIDTH / 2;
  const int cy = DISPLAY_HEIGHT / 2;
  const int tw = spr.textWidth(text, FONT_LARGE);
  const int aw = hasArrow ? 18 : 0;   // arrow shaft
  const int gap = hasArrow ? 8 : 0;
  const int total = aw + gap + tw;
  const int left = cx - total / 2;

  spr.fillRoundRect(left - 10, cy - 19, total + 20, 38, 4, TH.menu_bg);
  spr.drawRoundRect(left - 10, cy - 19, total + 20, 38, 4, netBorder());

  // 箭头在左时文字右移，箭头在右时文字贴着左端。
  const int textOff = arrowLeft ? (aw + gap) : 0;
  spr.setTextDatum(MC_DATUM);
  spr.setTextColor(NET_HINT, TH.menu_bg);
  spr.drawString(text, left + textOff + tw / 2, cy, FONT_LARGE);

  if(arrowLeft)
  {
    spr.drawFastHLine(left, cy, aw, NET_HINT);
    spr.drawLine(left, cy, left + 6, cy - 6, NET_HINT);
    spr.drawLine(left, cy, left + 6, cy + 6, NET_HINT);
  }
  else if(arrowRight)
  {
    const int x0 = left + tw + gap;
    spr.drawFastHLine(x0, cy, aw, NET_HINT);
    spr.drawLine(x0 + aw, cy, x0 + aw - 6, cy - 6, NET_HINT);
    spr.drawLine(x0 + aw, cy, x0 + aw - 6, cy + 6, NET_HINT);
  }
}

// 快进快退 popup: elapsed / remaining of the snapshot, one line for the
// "到最后了" note, or the reason a source cannot seek (stations are live).
static void drawNetSeek()
{
  const int w = 172, h = 80;
  const int x = (DISPLAY_WIDTH - w) / 2;
  const int y = (DISPLAY_HEIGHT - h) / 2;

  spr.fillRoundRect(x, y, w, h, 4, TH.menu_bg);
  spr.drawRoundRect(x, y, w, h, 4, netBorder());
  spr.setTextDatum(TC_DATUM);
  spr.setTextColor(TH.menu_hdr, TH.menu_bg);
  spr.drawString("快进快退", x + w / 2, y + 4, FONT_SMALL);
  spr.drawFastHLine(x + 4, y + 22, w - 8, netBorder());

  if(seekUnsupported)
  {
    spr.setTextColor(NET_HINT, TH.menu_bg);
    spr.drawString(fitText(String(seekNote), w - 12, FONT_SMALL).c_str(),
                   x + w / 2, y + 32, FONT_SMALL);
    spr.drawString("点击关闭", x + w / 2, y + 54, FONT_SMALL);
    return;
  }

  char tbuf[16], cbuf[40];
  formatTime(tbuf, sizeof(tbuf), seekTarget);
  snprintf(cbuf, sizeof(cbuf), "已播放 %s", tbuf);
  spr.setTextColor(TH.text, TH.menu_bg);
  spr.drawString(cbuf, x + w / 2, y + 28, FONT_SMALL);
  formatTime(tbuf, sizeof(tbuf),
             seekDuration > seekTarget ? seekDuration - seekTarget : 0);
  snprintf(cbuf, sizeof(cbuf), "剩余 %s", tbuf);
  spr.drawString(cbuf, x + w / 2, y + 44, FONT_SMALL);
  if(seekNote[0])
  {
    spr.setTextColor(TH.text_warn, TH.menu_bg);
    spr.drawString(seekNote, x + w / 2, y + 60, FONT_SMALL);
  }
}

// Centred prompt while entering 网络播放 with the Wi-Fi link still down. The
// desktop opens as soon as the link is up, or after five seconds either way.
static void drawNetEnterPrompt()
{
  static const char *const text = "正在打开WiFi连接……";
  const int cx = DISPLAY_WIDTH / 2;
  const int cy = DISPLAY_HEIGHT / 2;
  const int w = spr.textWidth(text, FONT_SMALL) + 24;

  spr.fillRoundRect(cx - w / 2, cy - 15, w, 30, 4, TH.menu_bg);
  spr.drawRoundRect(cx - w / 2, cy - 15, w, 30, 4, netBorder());
  spr.setTextDatum(MC_DATUM);
  spr.setTextColor(NET_HINT, TH.menu_bg);
  spr.drawString(text, cx, cy, FONT_SMALL);
}

// Value box of the 设置 sub-modes (音量 / 熄屏 / 休眠): while the knob adjusts
// one of them, a small rounded box in the middle shows the value, the same way
// the receiver's menu shows its zoomed item. Drawn after the sheet (Draw.cpp)
// so it is never covered by it.
void drawNetValueBox()
{
  // Only while the 设置 sheet is open on one of its knob-edited rows,
  // or the 默认启动 小窗口 is up (R360d: same window, opened from the radio menu).
  if(!playerMenuUi && !defaultBootAskUi) return;

  // R696: 蓝牙选择框——借用本中央小框的位置与配色，但比音量框大：
  // 一次把 bleModeDesc[] 全部模式列全，旋转选、点击执行。宽度按最长文本
  // 自适应并封顶 140px（阿龙要求框别弄太宽），高度按条数展开。
  if(playerCfgUi == PLAYER_CFG_BLE)
  {
    const int count = getTotalBluetoothModes();
    const int cx = DISPLAY_WIDTH / 2, cy = DISPLAY_HEIGHT / 2;
    const int rowH = 20, pad = 12;
    int w = 0;
    for(int i = 0; i < count; i++)
    {
      const int tw = spr.textWidth(bleModeDesc[i], FONT_SMALL);
      if(tw > w) w = tw;
    }
    w += 2 * pad + 16;                       // 边框 + 高亮条留白
    if(w > 140) w = 140;
    const int h = count * rowH + 2 * pad;
    const int x0 = cx - w / 2, y0 = cy - h / 2;

    spr.fillRoundRect(x0, y0, w, h, 4, TH.menu_bg);
    spr.drawRoundRect(x0, y0, w, h, 4, netBorder());
    spr.setTextDatum(MC_DATUM);
    for(int i = 0; i < count; i++)
    {
      const int ry = y0 + pad + i * rowH + rowH / 2;
      if(i == netBleSel)
      {
        spr.fillRoundRect(x0 + 4, ry - rowH / 2 + 1, w - 8, rowH - 2, 2, TH.menu_hl_bg);
        spr.setTextColor(TH.menu_hl_text, TH.menu_hl_bg);
      }
      else spr.setTextColor(TH.menu_item, TH.menu_bg);
      spr.drawString(bleModeDesc[i], cx, ry, FONT_SMALL);
    }
    return;
  }

  char text[24];
  if(defaultBootAskUi)
    // R543: 去掉「默认启动」四字前缀，只显示当前选项（网络播放/收音机）。
    // 本框本就用 MC_DATUM 居中、框宽按 textWidth 自适应，剩下的字自动居中。
    snprintf(text, sizeof(text), "%s",
             netDefaultBoot() == 1 ? "网络播放" : "收音机");
  else if(playerVolUi)
    snprintf(text, sizeof(text), "音量 %d", netRadioVolume());
  else if(playerCfgUi == 1)
  {
    if(netBlankSec) snprintf(text, sizeof(text), "熄屏 %u秒", (unsigned)netBlankSec);
    else strlcpy(text, "熄屏 关", sizeof(text));
  }
  else if(playerCfgUi == 2)
  {
    if(netSleepMin) snprintf(text, sizeof(text), "休眠 %u分", (unsigned)netSleepMin);
    else strlcpy(text, "休眠 关", sizeof(text));
  }
  else if(playerCfgUi == 3)
    snprintf(text, sizeof(text), "亮度 %u",
             (unsigned)(netBrightness ? netBrightness : currentBrt));
  else if(playerCfgUi == 4)
    strlcpy(text, netShareLoopName(), sizeof(text));
  else if(playerCfgUi == 5)
    snprintf(text, sizeof(text), "边框 %s", netThemeLabel());
  else if(playerCfgUi == 6)
    snprintf(text, sizeof(text), "音频 %s",
             netRadioBoard() == 0 ? "MAX98357" : "PCM5102");
  else if(playerCfgUi == 7)
    strlcpy(text, wifiAutoState ? "WIFI 开" : "WIFI 关", sizeof(text));
  else return;

  const int cx = DISPLAY_WIDTH / 2;
  const int cy = DISPLAY_HEIGHT / 2;
  const int w = spr.textWidth(text, FONT_LARGE) + 24;
  const int h = 36;

  spr.fillRoundRect(cx - w / 2, cy - h / 2, w, h, 4, TH.menu_bg);
  spr.drawRoundRect(cx - w / 2, cy - h / 2, w, h, 4, netBorder());
  spr.setTextDatum(MC_DATUM);
  spr.setTextColor(NET_HINT, TH.menu_bg);
  spr.drawString(text, cx, cy, FONT_LARGE);
}

// Colour of one source row in the left column, the same rule for every row:
// the row whose source is streaming is green, a failed radio station turns its
// row red, everything else (and the selected row) keeps the normal colours.
static uint16_t netPlayRowColor(int row, bool selected)
{
  if(selected) return(TH.text);

  const bool playing = (netRadioState() == NETRADIO_PLAYING);
  const int owner = netRadioFileOwner();
  switch(row)
  {
    case NETPLAY_RADIO_ROW:
      if(playing && netRadioCurrent() >= 0) return(NET_ROW_GREEN);
      if(netRadioFailed()) return(NET_ROW_RED);
      break;
    case NETPLAY_QTMFM_ROW:
      if(playing && owner == NETRADIO_OWNER_QTMFM) return(NET_ROW_GREEN);
      break;
    case NETPLAY_PODCAST_ROW:
      if(playing && owner == NETRADIO_OWNER_PODCAST) return(NET_ROW_GREEN);
      break;
    case NETPLAY_SUB_ROW:
      if(playing && owner == NETRADIO_OWNER_SUBSONIC) return(NET_ROW_GREEN);
      break;
    case NETPLAY_SMB_ROW:
    case NETPLAY_DAV_ROW:
    {
      if(!playing || owner != NETRADIO_OWNER_SHARE) break;
      // A share file keeps its transport in the path: Samba is a LittleFS-like
      // path, WebDAV is the http URL that was streamed.
      const char *path = netRadioFilePath();
      const bool dav = (path[0] && strncmp(path, "http", 4) == 0);
      if(dav == (row == NETPLAY_DAV_ROW)) return(NET_ROW_GREEN);
      break;
    }
    default:
      break;
  }
  return(TH.freq_hl_sel);
}

// 左上角固定的“下箭头”滚动条：5 宽 × 16 高，窗口一次显示 4 个箭头（每个 4 行）；
// 循环里共 5 色 红→绿→白→蓝→黄，滚动时第 5 色轮流滚进窗口，箭头之间的空隙与面板同底色。
// 播放时每 200ms 整体向下移动 1px，按 20px（5 个箭头）取模循环，不会回弹。
// 网络收音机 / 播客 / Samba / WebDAV / Subsonic 播放时都用同一个位置。
// R443: 暂停时也照常往下走，一眼能看出是暂停态；只有停止/不播放(IDLE)时才定格。
// R445: 用户指出应是“窗口只显示 4 色、5 色轮流往下滚”。H 20→16（窗口 4 箭头），
//       cycle 保持 5 色、ROUND 保持 5×4=20；因 ROUND(20) > 窗口(16)，5 色轮流滚过窗口。
// R446 传送带式相位：播放/暂停/连接时连续累加；只有真正停止(IDLE)才暂停计时，
//       恢复时从停的地方继续，不再归零。修正原先 off 在状态瞬间波动(连接失败/
//       重试)时跳回初始位置、看着像“往下走一点又退回去”的问题。drawScreen 的
//       spr 与 fastTick 的 tft 共用这一路相位，不会各画各的。
static uint32_t s_levelPhaseCnt = 0;    // 连续相位计数：每 200ms 走一格，只增不减
static uint32_t s_levelPrevMs = 0;      // 上次推进的 millis 基准
static uint32_t levelMeterPhase()
{
  const uint32_t now = millis();
  const int st = netRadioState();
  const bool active = (st == NETRADIO_PLAYING || st == NETRADIO_CONNECTING);
  if(active)
  {
    // 只按整 200ms 节拍推进，余数留在基准里，避免漂移；同帧多次调用因余数为 0 而幂等。
    const uint32_t steps = (now - s_levelPrevMs) / 200;
    s_levelPhaseCnt += steps;
    s_levelPrevMs += steps * 200;
  }
  else
  {
    // 停播/连接抖动：冻结计数，并把基准同步到现在，恢复后从停的地方接着走。
    s_levelPrevMs = now;
  }
  return s_levelPhaseCnt;
}

template <typename G>
static void drawLevelMeterOn(G &g, uint32_t phase)
{
  const int W = 5, H = 16, TILE_H = 4, ROUND = TILE_H * 5;  // R445: 窗口16=4箭头, 循环20=5色
  // R434: 用户说这个条太贴屏幕顶边，整体往下移 4px（y=4→8）。
  // R447: 用户说贴左边的侧栏框，往右靠 2px（x=2→4）；箭头 x=4..8、边框擦除 x=3..9，
  //       距侧栏框(x=0)有 3px 间隙，不再贴框。流动间隔 200ms 不变。
  const int x = 4, y = 8;              // 网络播放框内左上角，往右靠离侧栏框
  static const uint16_t cycle[5] =
  {
    0xF800,  // 红
    0x07E0,  // 绿
    0xFFFF,  // 白
    0x001F,  // 蓝
    0xFFE0,  // 黄 (R444 新增)
  };
  // 5×4 的向下箭头：两条斜边在中间汇成尖，最后一行留作空隙。
  static const uint8_t arrow[TILE_H][W] =
  {
    {1, 0, 0, 0, 1},
    {0, 1, 0, 1, 0},
    {0, 0, 1, 0, 0},
    {0, 0, 0, 0, 0},
  };

  // R446: 相位由 levelMeterPhase() 统一算（连续、不归零），这里只按窗口取模。
  // 传送带：一路往下走，到底从顶上接着来；状态波动不再让条子跳回起点。
  const int off = (int)(phase % ROUND);

  // 底色 + 细边框（上下各 1px）
  // R445: 擦除区固定 26 高（y=3..28），盖住旧的 H=20 位置与新高度，不留残影。
  g.fillRect(x - 1, y - 5, W + 2, 26, TH.menu_bg);
  g.drawRect(x - 1, y - 1, W + 2, H + 2, netBorderDim());
  g.fillRect(x, y, W, H, TH.menu_bg);

  for(int row = 0; row < H; row++)
  {
    const int src = (row - off + ROUND) % ROUND;   // 减：图案整体向下滚
    const int tile = src / TILE_H;
    const int ty = src % TILE_H;
    for(int col = 0; col < W; col++)
      if(arrow[ty][col]) g.fillRect(x + col, y + row, 1, 1, cycle[tile]);
  }
}

static void drawLevelMeter()
{
  drawLevelMeterOn(spr, levelMeterPhase());
}

// 只重绘左上角这一小块（擦除区约 7×26 像素）。箭头顺序和颜色都是固定的，所以
// 不做高频快刷：只有下移跨过 1 像素（200ms）或播放/暂停切换时才画。
void netLevelMeterFastTick()
{
  if(netPlayScreenOff()) return;
  if(enterWaitUi || helpUi || failInfoUi || playerSeekUi || playerSysUi ||
     playerLogUi || playerInfoUi || holdHintUi || playerMenuUi) return;
  static uint32_t lastPhase = 0xFFFFFFFFu;
  // R446: 与 drawLevelMeterOn 共用同一个连续相位。播放/暂停一路往下走；
  // 停止(IDLE)时相位冻结在当前位置、画面定格，恢复后接着走（不归零、不跳回起点）。
  const uint32_t phase = levelMeterPhase();
  if(phase == lastPhase) return;
  lastPhase = phase;
  drawLevelMeterOn(tft, phase);
}

// R188F 治本：起播冻结期不重画整屏（drawScreen 整条链实测 200~543 ms，抢 HE-AAC
// 解码核导致"卡卡卡"）。只把进度条 + 时间码两小块直接画到物理屏 tft，绕开 spr 的
// 整屏 fillSprite/中文测量/pushSprite。发射后 6 s 或首声到达即解冻，恢复全量重画。
// 用 tft 直画（与 drawLevelMeterOn 同范式）；只在播放页、无覆盖弹窗时执行。
void netPlayProgressFastTick()
{
  // R191l: 电视播放时视频由 netTvTick 直刷物理屏的 PANE 区(y=28..146)。
  // 本函数每 500ms 用 tft.fillRect(112,107,188,22) 擦进度条+时间码，
  // 正好落在视频区内部，把画面中间周期性擦成黑条 —— 用户看到"打闪"。
  // 电视是直播，没有进度/时长概念，直接跳过；进度条只在音频电台显示。
  if(netTvActive()) return;
  if(netPlayScreenOff()) return;
  if(currentCmd != CMD_NETPLAY || !playerUi) return;
  if(enterWaitUi || helpUi || failInfoUi || playerMenuUi || playerSysUi ||
     playerLogUi || playerInfoUi || holdHintUi || playerSeekUi || searchUi) return;

  // R708: 本函数改由主循环每轮调用（原来是 needRedraw 帧或冻结期 500ms
  // 才调），自带的 500ms 门控保证进度条仍是每半秒一格、不会每轮擦画打闪。
  // 这样切断动画定时器后进度条照常更新，且不依赖任何整屏重绘。
  static uint32_t lastProgressAt = 0;
  if((uint32_t)(millis() - lastProgressAt) < 500) return;
  lastProgressAt = millis();

  const int progW = PANE_W - 40;
  const int progX = PANE_X + 20;
  uint32_t dur = netRadioDuration();
  uint32_t cur = netRadioElapsed();
  if(dur && cur > dur) cur = dur;

  // R405 治闪：原实现每 500ms 用 fillRect(progX-4,107,progW+8,22) 抹掉
  // 整片 22px 高区域再重画，擦除过程肉眼可见（与当年系统信息页 R248 的
  // 「打闪」同源）。改成只擦真正的三条内容：进度条(110~112)、圆点、
  // 时间码(118 一行)，中间空白不碰，擦除面积从 188×22 缩到 ~188×3+一行字。
  int fill = dur ? (int)((uint64_t)cur * progW / dur) : 0;

  // R431(b431) 治残影：局刷只写物理屏 tft、不碰内存 spr，所以物理屏看到的
  // 擦除瑕疵在截图(spr)里根本看不见。原擦除带 y=109..113 只有 5px，而圆点
  // fillCircle(半径3, 圆心 y=111) 实际占 y=108..114 共 7px —— 上下各 1px
  // 永远擦不掉；圆点每 500ms 右移一格，旧位置那 1px 黄色边就留在线条上下，
  // 肉眼就是「进度条右半部分一条淡残影」。整屏绘制(spr)是先 fillSprite 全清
  // 再画，没有这个问题，所以截图干净、屏幕脏。
  // 修法：擦除扩到 y=107..115(9px) 完整包住圆点扫掠区，x 左右各 4px 包住
  // 圆点到两端时的半径。这段 y 与顶部状态条(y≈4..17)不重叠，不会碰到 wifi
  // 图标；时间码 y=118 随后 drawString 自带背景重画，也不受影响。
  tft.fillRect(progX - 4, 107, progW + 8, 9, TH.bg);
  tft.fillRect(progX, 110, progW, 3, TH.scale_line);
  if(fill > 0) tft.fillRect(progX, 110, fill, 3, TH.freq_hl_sel);
  tft.fillCircle(progX + fill, 111, 3, TH.freq_hl_sel);

  char tbuf[16], tline[40];
  formatTime(tbuf, sizeof(tbuf), cur);
  if(dur)
  {
    char rem[16];
    formatTime(rem, sizeof(rem), dur > cur ? dur - cur : 0);
    snprintf(tline, sizeof(tline), "%s / -%s", tbuf, rem);
  }
  else
    snprintf(tline, sizeof(tline), "%s / --:--", tbuf);
  tft.setTextDatum(TC_DATUM);
  tft.setTextColor(TH.text, TH.bg);
  tft.drawString(tline, PANE_CX, 118, FONT_SMALL);
}

// R372（b399）稳态播放页局部重绘的门控：只有"画面静态内容不变、只有进度/
// 时间/频谱/电平条在动"时才允许用局部快刷替代整屏 drawScreen。缺一项就回退
// 整屏，确保切歌、码率变化、滚动标题、弹窗、hint 等静态变化不会被漏掉留残影。
bool netPlayLocalRedrawOk()
{
  if(currentCmd != CMD_NETPLAY || !playerUi) return(false);
  if(netRadioState() != NETRADIO_PLAYING) return(false);
  if(netPlayScreenOff()) return(false);
  if(netTvActive()) return(false);                 // 网络电视必须整屏重画
  if(netPlayWarmup()) return(false);
  // "下一集准备中..." 的滚动点号画在队列信息行，局部快刷不覆盖该行
  if(netRadioNextPreparing()) return(false);
  // 任何覆盖层/子页面开着都要整屏，不能只刷小块
  if(playerMenuUi || defaultBootAskUi || enterWaitUi || helpUi || failInfoUi ||
     playerInfoUi || playerSysUi || playerLogUi || holdHintUi || playerSeekUi ||
     searchUi || podcastUi || recentUi || favUi || qtfmUi || subsonicUi ||
     stationUi || shareUi || globalUi || tvUi) return(false);
  // R375（b400）：长标题滚动已由 netPlayTitleFastTick() 局部刷到 tft，
  // 不再因此回退整屏（这是播客播放全程每 3~4 秒整屏重画的根因）。
  // 顶部 hint（含缺 WiFi 提示）会改写 pane 头行，局部快刷不覆盖
  if((int32_t)(millis() - deskHintUntil) < 0 && deskHint[0]) return(false);   // R513: millis 回绕安全
  return(true);
}

// R708: 稳态网播界面「可完全局刷」总闸。与 netPlayLocalRedrawOk() 的区别：
// 后者只认播放页(playerUi)，而网络电台是留在列表页后台播的（R708 关掉了
// 点播跳播放器页），此时 playerUi=false，自动帧必然落进 drawScreen() 整屏；
// 再叠加 60ms 动画定时器，就是 Web 断联/CPU 77~80%/循环阻塞 2327ms 的根因。
// 本闸门同时覆盖播放页与列表页稳态：只要画面静态内容不变、动态元素都由
// 每轮 FastTick 组直画，主循环就不整屏；弹窗/菜单/提示/电视/预热等一律
// 返回 false 让真实事件照常整屏。内部堆(SRAM)/外部堆(PSRAM) 零新增容量。
bool netPlaySteadyLocalOk()
{
  if(currentCmd != CMD_NETPLAY) return(false);
  if(netRadioState() != NETRADIO_PLAYING) return(false);
  if(netPlayScreenOff()) return(false);
  if(netTvActive()) return(false);                    // 网络电视必须整屏重画
  if(netPlayWarmup()) return(false);
  if(netRadioNextPreparing()) return(false);          // "下一集准备中" 滚动点号不局刷
  // 覆盖层/读数页开着都要整屏，不能只刷小块
  if(playerMenuUi || defaultBootAskUi || enterWaitUi || helpUi || failInfoUi ||
     playerInfoUi || playerSysUi || playerLogUi || holdHintUi || playerSeekUi ||
     searchUi || globalUi || tvUi) return(false);
  if((int32_t)(millis() - deskHintUntil) < 0 && deskHint[0]) return(false);
  // 播放页开着时不能同时按列表页局刷（netPlayerEnter 不清列表页标志）
  if(playerUi && (podcastUi || recentUi || favUi || qtfmUi ||
                  subsonicUi || stationUi || shareUi)) return(false);
  return(true);
}

// R432：V 形音量律动条（播放页底部那条）——用户最终要的形态：17 条 =
// 中间 1 + 左右各 8；V 形中间最矮(2px)、每往外一条加高 1px(最边 10px)，
// 擦除高度 11px 防残影。三态：
//   加载中(warmup) → 整块不画（局刷/整屏调用处跳过）；
//   加载成功/暂停(就绪) → 只有正中间那一点立起(10px)；
//   播放中 → VU 响度(0~255) 决定从中心往左右点亮几格，声大扩得远、声小往回缩。
// 颜色用 (柱号,相位) 哈希随机取色，同一相位整屏(spr)/局刷(tft) 结果一致不闪。
#define NET_SPEC_NBAR   17
#define NET_SPEC_BARW   4
#define NET_SPEC_GAP    4
#define NET_SPEC_BASEY  164
#define NET_SPEC_MAXH   11    // 擦除高度：最边柱 10px + 1px 防残影
#define NET_SPEC_MID    8     // 正中间那条索引（0~16）
static inline uint32_t netSpectrumPhase() { return millis() / 100; }  // 100ms/格
// 随机色：同一 (i,phase) 恒定（整屏/局刷像素级一致不闪），相位推进时换色
static inline uint16_t netSpecColor(int i, uint32_t phase)
{
  static const uint16_t rainbow[7] =
  { 0xF800, 0xFD20, 0xFFE0, 0x07E0, 0x07FF, 0x001F, 0xF81F };
  uint32_t h = (uint32_t)(i + 1) * 2654435761u ^ (phase * 2246822519u);
  h ^= h >> 13;  h *= 1274126177u;  h ^= h >> 16;
  return rainbow[h % 7];
}
// R432 自适应映射：b427 用固定 /160，实测 vu 常在 175~254 → 全顶 8 格不动。
// 这里跟踪滑动 min/max，把「最近这段真实波动」铺满 0~8 格：声一起伏就能
// 看到从中间往两边扩/缩。静音/新开播时 max-min 太小则用 40 的下限防止乱跳。
static inline int netSpecRadius(int vu)
{
  static int lo = 255, hi = 0;
  static uint32_t lastDecay = 0;
  const uint32_t now = millis();
  // 每 2 秒把窗口向中间收一点，避免一次高音把 hi 永久顶在 255
  if(now - lastDecay > 2000)
  {
    lastDecay = now;
    if(lo < 128) lo += 2;
    if(hi > 128) hi -= 2;
  }
  if(vu < lo) lo = vu;
  if(vu > hi) hi = vu;
  int span = hi - lo;
  if(span < 40) span = 40;                 // 波动太小时给个下限，别放大噪声
  int r = (vu - lo) * (NET_SPEC_MID + 1) / span;
  if(r > NET_SPEC_MID) r = NET_SPEC_MID;
  if(r < 0) r = 0;
  return r;
}
template <typename G>
static void drawSpectrumOn(G &g, bool animate)
{
  const int nbars = NET_SPEC_NBAR, barW = NET_SPEC_BARW, gap = NET_SPEC_GAP;
  const int x0 = PANE_X + (PANE_W - (nbars * (barW + gap) - gap)) / 2;
  const uint32_t phase = netSpectrumPhase();
  const int mid = NET_SPEC_MID;

  // 播放中：VU 响度映射成点亮半径 0~8（0=只中间，8=扩到最边）。就绪时半径 0。
  int radius = 0;
  if(animate) radius = netSpecRadius((int)netRadioVuLevel());

  for(int i = 0; i < nbars; i++)
  {
    const int x = x0 + i * (barW + gap);
    // 先擦净这一柱的整条高度，避免柱高变化/叠色残留
    g.fillRect(x, NET_SPEC_BASEY - NET_SPEC_MAXH, barW, NET_SPEC_MAXH, TH.menu_bg);

    const int dist = i > mid ? i - mid : mid - i;   // 离中心距离 0..8
    if(dist > radius) continue;                     // 半径外不画（就绪时只亮中间）

    // V 形高度：中间 2px，每往外一条 +1px；就绪那一点用固定 10px 更显眼。
    const bool readyDot = !animate && dist == 0;
    const int hgt = readyDot ? 10 : (2 + dist);
    // 就绪用固定相位 0（整屏/局刷颜色一致不闪）；播放才让颜色随相位流动
    const uint16_t col = netSpecColor(i, animate ? phase : 0);
    g.fillRect(x, NET_SPEC_BASEY - hgt, barW, hgt, col);
  }
}

// R372（b399）/R400（b403）局部重绘：只把播放页底部律动条直画到物理屏 tft。
void netPlaySpectrumFastTick()
{
  if(netPlayScreenOff()) return;
  if(currentCmd != CMD_NETPLAY || !playerUi) return;
  if(netTvActive()) return;
  if(enterWaitUi || helpUi || failInfoUi || playerMenuUi || playerSysUi ||
     playerLogUi || playerInfoUi || holdHintUi || playerSeekUi || searchUi) return;
  if(netPlayWarmup()) return;   // 预热期不画纯装饰律动条

  const bool playing = (netRadioState() == NETRADIO_PLAYING) && !netRadioPaused();
  // R429: 门控 150ms/格（与 netSpectrumPhase 同源），本函数每轮 loop 都调，
  // 只有跨过一帧或播放/暂停切换时才真画。暂停用固定相位定格只画一次。
  // 整块擦+画一次成型，没有"擦空->再画"的空窗，不会闪。
  static uint32_t lastPhase = 0xFFFFFFFFu;
  static bool lastPlaying = false;
  const uint32_t phase = playing ? netSpectrumPhase() : 0xFFFFFFFEu;
  if(phase == lastPhase && playing == lastPlaying) return;
  lastPhase = phase;
  lastPlaying = playing;
  drawSpectrumOn(tft, playing);
}

static void drawStreamStripToTft(int y, int reserve);  // R399 前向声明
static void drawLaneGlyphToTft(int y, int reserve);    // R404 前向声明

// R433/R671: 国内直连单连接流不显示并发数字（R611 方案A + R671 拍板）。
// 本函数保留接口供各绘制层兼容：直连版恒返回 false（不显示数字/红叉），
// directOut 恒 true。整屏(spr)与局刷(tft)共用本函数，像素一致。
static bool netLaneDisplay(int &lanesOut, bool &directOut, bool *rangeOkOut = nullptr)
{
  (void)rangeOkOut;
  lanesOut  = 0;
  directOut = true;
  if(rangeOkOut) *rangeOkOut = true;
  return false;
}

// R379/R399: 稳态局刷时把"当前几路在跑"的数字及整条状态条刷到物理屏。
// R399(b403) 修复叠字(25/55)：旧实现只用 tft 画一个数字、且 x 依赖动态 tw，
// 与整屏(spr) 画的位置不一致，旧数字没擦掉 + 新数字叠上 = 25/55。现在改成
// 先擦净整条状态条区域、再用与整屏完全相同的模板画整条，两个路径像素一致。
void netPlayLaneFastTick()
{
  if(netPlayScreenOff()) return;
  if(currentCmd != CMD_NETPLAY || !playerUi) return;
  if(netTvActive()) return;
  if(enterWaitUi || helpUi || failInfoUi || playerMenuUi || playerSysUi ||
     playerLogUi || playerInfoUi || holdHintUi || playerSeekUi || searchUi) return;

  // R433: netLaneDisplay() 直连版恒不显示数字；此处仅保持绘制路径不变。
  // lastShowLane 记住「有/无数字」状态：0↔N 切换改变整条居中宽度与起点，
  // 此时整条擦净重画，杜绝旧数字残影/叠字。
  static int lastLanes = -1;
  static bool lastShowLane = false;
  static bool lastLaneDirect = false;   // 并发来源切换(颜色变)也要重画
  static bool lastRangeOk = true;       // R604: 红叉出现/消失也要重画
  int lanes = 0;
  bool laneDirect = false;
  bool rangeOk = true;
  const bool showLane = netLaneDisplay(lanes, laneDirect, &rangeOk);

  const int reserve = 26;   // 与 drawNetPlayerPane() 调 drawStreamStrip 的实参一致
  const int y = PANE_Y + 2;

  // R402(b404): 状态条(编码/码率/信号/音量)原先只在"路数变化"时重画，路数
  // 稳定在 1 就再也不刷 → 起播第一帧的 UNKNOWN/-- 冻住，哪怕底层 br 已经有值。
  // R404(b406): 进一步分两块刷新，治「MP3/码率位置像打闪」：
  //  ①路数变了 → 只擦+重画「数字+播放图标」这一小块，文字区完全不碰；
  //  ②文字(编码/码率/音量)变了 → 才整条擦净重画，比较时忽略 RSSI 抖动
  //    （1~2dB 一跳原本每 2 秒就触发整条擦除，肉眼可见闪）。
  // 没变就完全不动，省资源；整屏重画仍会带上实时信号值。
  static char lastStrip[64] = "";
  static uint32_t lastProbe = 0;
  const bool lanesChanged = (lanes != lastLanes);
  // R596: 有/无数字切换，或并发来源切换都算模式变化→整条擦净重画
  const bool directChanged = (showLane && laneDirect != lastLaneDirect);
  // R604: 红叉出现/消失改变小块宽度 → 必须整条擦净重画
  const bool crossChanged = (showLane && rangeOk != lastRangeOk);
  const bool modeChanged  = (showLane != lastShowLane) || directChanged || crossChanged;
  const uint32_t PROBE_MS = 2000;
  const bool due = (uint32_t)(millis() - lastProbe) >= PROBE_MS;
  if(!lanesChanged && !modeChanged && !due) return;
  lastProbe = millis();

  char cur[64];
  buildStreamText(cur, sizeof(cur), PANE_W - reserve - 16 - 13, true);
  const bool textChanged = (strcmp(cur, lastStrip) != 0);
  if(!lanesChanged && !modeChanged && !textChanged) return;

  // R430: 有/无数字切换整条居中宽度变了，必须整条擦净重画；
  // 只有路数变化(1↔5)才走小块局刷，MP3 文字不闪。
  if(modeChanged)
  {
    lastLanes = lanes;
    lastShowLane = showLane;
    lastLaneDirect = laneDirect;
    lastRangeOk = rangeOk;
    strlcpy(lastStrip, cur, sizeof(lastStrip));
    tft.fillRect(PANE_X + 4, y, PANE_W - 21, 13, TH.menu_bg);
    drawStreamStripToTft(y, reserve);
    return;
  }
  if(lanesChanged)
  {
    lastLanes = lanes;
    lastRangeOk = rangeOk;
    drawLaneGlyphToTft(y, reserve);       // 只动数字+图标，MP3 文字不闪
  }
  if(textChanged)
  {
    strlcpy(lastStrip, cur, sizeof(lastStrip));
    // R407(b411): 擦除右边界止于 PANE_X+PANE_W-17，右上角 WiFi 图标
    // （可见左沿 PANE_X+PANE_W-16）不再被局刷擦掉。文字最右到 -24 左右，够放。
    tft.fillRect(PANE_X + 4, y, PANE_W - 21, 13, TH.menu_bg);
    drawStreamStripToTft(y, reserve);     // 文字真变了才整条重画
  }
}

static void netPlayQueueInfoLine(char *info, size_t cap);  // R375 前向声明

// R375（b400）局部重绘补上标题滚动：播客/长标题音源标题超宽需逐帧滚动，
// 原实现把「滚动中」踢回整屏（netPlayLocalRedrawOk 里的 paneMarqueeWanted），
// 导致播客播放全程每 3~4 秒一次 300~400ms 整屏重画。这里用与 paneMarquee
// 完全一致的 shift 算法把标题行直接刷到 tft，擦除区就是标题那一行的 clip。
void netPlayTitleFastTick()
{
  if(netPlayScreenOff()) return;
  if(currentCmd != CMD_NETPLAY || !playerUi) return;
  if(netTvActive()) return;
  if(enterWaitUi || helpUi || failInfoUi || playerMenuUi || playerSysUi ||
     playerLogUi || playerInfoUi || holdHintUi || playerSeekUi || searchUi ||
     podcastUi || recentUi || favUi || qtfmUi || subsonicUi || stationUi ||
     shareUi || globalUi) return;
  if(netPlayWarmup()) return;               // 预热期标题静态省略，不滚动
  if((int32_t)(millis() - deskHintUntil) < 0 && deskHint[0]) return;  // R513 millis 回绕安全 hint 覆盖头行时不碰

  // R417(b424)：与整屏 paneMarquee 用同一个 stripAudioExt，别用 lastIndexOf('.')
  // 粗暴截断——播客标题里带点号（如 "S.H.E - 不想长大"）会被截成 "S"。
  String title = stripAudioExt(String(netRadioFileLabel()));
  const int ownerNow = netRadioFileOwner();
  if(ownerNow == NETRADIO_OWNER_PODCAST && podcastListFinished()) title = "播放完成";
  else if(!title.length()) title = "未在播放";
  const int maxW = PANE_W - 16;

  // R407(b411) 治「标题/集数打闪」两处根因：
  //  ①本函数原来只在 needRedraw（约 1Hz）里调，而滚动速度是 40ms/格，
  //    结果每秒一跳 20 多像素，肉眼就是闪一下。现在搬到主循环每轮调用，
  //    用 shift/集数内容做门控，按 40ms 一格平滑推进。
  //  ②标题中文字宽 textWidth 不再每帧测（缓存到标题变化才重算）。
  //  ③标题行与集数行分开擦：标题滚动只动标题那 18px，集数行不动就不闪。
  static String lastTitle;
  static int cachedTw = -1, cachedShift = -1;
  if(title != lastTitle)                 // 中文标题可能 >128 字节，用 String 缓存避免截断
  {
    lastTitle = title;
    cachedTw = tft.textWidth(title.c_str(), FONT_SMALL);
    cachedShift = -1;                     // 标题换了，强制重画一次
  }
  const int tw = cachedTw;
  // R417(b424)：短标题原来直接 return，导致切歌后标题行和集数行都停在旧歌
  // （整屏只在点播那一刻画一次，之后靠这里刷）。现在短标题也走下面的内存
  // 缓冲推屏，只是不滚动（shift 固定 0，静态居中），且靠 title/info 变化
  // 门控，不会每帧重画。
  const bool scrolling = (tw > maxW);

  // R409(b413) 无缝循环跑马灯（转圈式）：把「标题 + 50px 空白」当成一个
  // 循环带，shift 对带长取模连续左移，标题滚出左边后紧接着从右边接上，
  // 首尾恒留 50px、永不停止也不跳回。旧的 ping-pong（滚到头停 900ms 再
  // 跳回起点）看着就是一闪一闪，这次换成真正转圈。
  const uint32_t speed = 40;                // 40ms/格
  const int GAP = 50;                       // 首/尾之间的空白像素
  const int band = tw + GAP;                // 一个完整循环带的宽度
  // 短标题不滚动：shift 固定 0，静态居中显示（与整屏 paneMarquee 一致）。
  const int shift = scrolling ? (int)((millis() / speed) % (uint32_t)band) : 0;

  char info[48];
  netPlayQueueInfoLine(info, sizeof(info));
  static char lastInfo[48] = "";
  const bool titleMoved = (shift != cachedShift);
  const bool infoChanged = (strcmp(info, lastInfo) != 0);
  if(!titleMoved && !infoChanged) return;

  const int titleY = paneRows[0];           // 44
  const int infoY = paneRows[1];            // 61
  const int clipX = PANE_X + 3, clipW = PANE_W - 6;
  const int bufY = titleY - 1;              // 43
  const int bufH = infoY - titleY + 16;     // 33，覆盖标题行43..60 + 集数行60..75

  // R408(b412) 治标题打闪的真正根因：b411 把刷新提到 40ms 一次后，每次都在
  // 物理屏上先 fillRect 擦空整行、再 drawString 画字，一秒 25 次「擦空→再画」
  // 空窗，肉眼就是剧烈闪烁。改成先在内存小缓冲里把标题+集数整块画好，再
  // 一次性 pushSprite 推到物理屏——屏幕上永远看不到擦空的中间态。
  static LGFX_Sprite titleBuf(&tft);
  static bool bufReady = false;
  if(!bufReady)
  {
    titleBuf.setPsram(true);
    titleBuf.createSprite(clipW, bufH);
    bufReady = (titleBuf.getBuffer() != nullptr);
  }
  if(!bufReady) return;

  if(titleMoved) cachedShift = shift;
  if(infoChanged) strlcpy(lastInfo, info, sizeof(lastInfo));

  titleBuf.fillSprite(TH.menu_bg);
  titleBuf.setClipRect(0, 0, clipW, 18);
  titleBuf.setTextDatum(scrolling ? TL_DATUM : TC_DATUM);
  titleBuf.setTextColor(TH.text, TH.menu_bg);
  if(scrolling)
  {
    // 两段标题相隔 band 一起左移：第一段尾部离开视窗时，第二段正好从右侧
    // 补进来，视觉上首尾相接、中间恒 50px 空白，形成无缝转圈滚动。
    const int headX = PANE_CX - tw / 2 - shift - clipX;
    titleBuf.drawString(title.c_str(), headX, titleY - bufY, FONT_SMALL);
    titleBuf.drawString(title.c_str(), headX + band, titleY - bufY, FONT_SMALL);
  }
  else
  {
    // 短标题静态居中，与整屏 paneMarquee 的画法一致，切歌时也会重画。
    titleBuf.drawString(title.c_str(), clipW / 2, titleY - bufY, FONT_SMALL);
  }
  titleBuf.clearClipRect();
  titleBuf.setTextDatum(TC_DATUM);
  titleBuf.setTextColor(TH.menu_item, TH.menu_bg);
  titleBuf.drawString(info, clipW / 2, infoY - bufY, FONT_SMALL);

  titleBuf.pushSprite(&tft, clipX, bufY);   // 整块一次推屏，无擦除空窗
}

void drawNetPlayDesktop()
{
  // R708: 整屏重绘开始前先作废上一页的滚动行快照，避免列表局刷把旧页的
  // 选中行画到新页上；本次绘制若真有滚动行，paneMarquee() 会重新登记。
  s_marqueeSnap.valid = false;
  s_marqueeLastShift  = -1;

  if(enterWaitUi)
  {
    drawNetEnterPrompt();
    drawWiFiIndicator(PANE_X + PANE_W - 9, PANE_Y + 1);
    return;
  }

  // R191q: 网络电视点频道起播后，整屏重画成「左 20x170 菜单框 + 右 300x170
  // 视频框」，不再画网络播放桌面的 92px 侧栏——否则视频只能挤在 220px 小窗。
  // 点屏幕任意处返回频道列表（clickNetPlayBack）、旋转换台，逻辑都不变。
  if(playerUi && netTvActive())
  {
    drawTvFullscreen();
    return;
  }

  // g54b：搜索页独占整屏——桌面侧栏/电池不再先画再被盖（搜索页键盘层
  // 每帧 pushSprite 贴回，若先画侧栏会在顶栏区残留边角）。
  // g108：文件属性/系统信息/运行日志开着时例外，不走独占分支——三个
  // 读数页画在 drawNetPlayPane 里（优先级在 searchUi 之前），独占分支
  // 提前 return 会把它们整个跳过：从搜索页菜单点开像「没反应」，只能靠
  // PM_INFO 清 searchUi 把用户踢出搜索页换桌面布局（旧做法，已废除）。
  // 现在读数页开着时落回桌面布局（侧栏+右pane 读数页），点击关闭后
  // 原样回搜索页。
  if(searchUi && !playerInfoUi && !playerSysUi && !playerLogUi)
  {
    netShareDbgMark(164);
    drawSearchPane(true);
    // g56：WiFi 常驻图标与电平条原在 drawNetPlayPane 末尾画（注释明确：
    // 「一直显示，整页覆盖层也压不住它」「电台搜索页同样保留」）——
    // 早退绕过了那里，这里按原顺序补上。
    drawLevelMeter();
    drawWiFiIndicator(PANE_X + PANE_W - 9, PANE_Y + 1);
    return;
  }

  const int total = netPlayDeskCount();
  if(netPlayDeskIdx >= total) netPlayDeskIdx = 0;

  // Left box: the receiver's sidebar menu, stretched to the full height.
  const int bx = MENU_OFFSET_X, by = 2;
  const int bw = 76 + MENU_DELTA_X, bh = 166;
  spr.fillRoundRect(bx, by, bw, bh, 4, TH.menu_bg);
  spr.drawRoundRect(bx, by, bw, bh, 4, netBorder());
  spr.setTextDatum(MC_DATUM);
  spr.setTextColor(TH.menu_hdr, TH.menu_bg);
  spr.drawString("网络播放", bx + bw / 2, by + 12, FONT_SMALL);
  // R696: 蓝牙图标放在"网络播放"标题右边、框内右上角。图形 7x13，
  // x=bx+bw-12 → 80..86，右离框边(92) 6px、左离标题文字右缘(约70) 10px；
  // y=by+5 → 8..20，上离框顶(2) 6px、下离标题分隔线(25) 5px，四边都不压框。
  drawNetBleIndicator(bx + bw - 12, by + 5);
  spr.drawLine(bx + 1, by + 23, bx + bw - 1, by + 23, netBorder());

  // Five source rows, spread down the taller box. The hold-menu paints over
  // this area with the same layout while it is open. They sit a little higher
  // than before to leave room for the battery box underneath.
  for(int i = -2 ; i < 3 ; i++)
  {
    const int idx = abs((netPlayDeskIdx + total + i) % total);
    const bool selected = (i == 0);
    const int cy = by + 88 + i * 20;
    const char *label;

    if(idx == NETPLAY_RADIO_ROW) label = "网络收音机";
    else if(idx == NETPLAY_QTMFM_ROW) label = "蜻蜓FM";
    else if(idx == NETPLAY_SEARCH_ROW) label = "电台搜索";
    else if(idx == NETPLAY_PODCAST_ROW) label = "播客";
    else if(idx == NETPLAY_SMB_ROW) label = "Samba";
    else if(idx == NETPLAY_DAV_ROW) label = "WebDAV";
    else if(idx == NETPLAY_SUB_ROW) label = "Subsonic";
    else if(idx == NETPLAY_TV_ROW) label = "网络电视";
    else if(idx == NETPLAY_GLOBAL_ROW) label = "全球通";
    else if(idx == NETPLAY_RECENT_ROW) label = "最近播放";
    else if(idx == NETPLAY_HINT_ROW) label = "提示";
    else
      label = netPlayExtras[netPlayExtraIndex(idx)];

    if(selected)
      spr.fillRoundRect(bx + 6, cy - 8, bw - 10, 16, 2, TH.menu_hl_bg);

    // Same rule for every source row: green = that source is streaming, red =
    // its radio station failed, otherwise yellow (selected row: normal text).
    uint16_t fg = netPlayRowColor(idx, selected);
    spr.setTextColor(fg, selected ? TH.menu_hl_bg : TH.menu_bg);
    spr.setTextDatum(MC_DATUM);
    spr.drawString(label, bx + bw / 2, cy, FONT_SMALL);
  }

  // Source-list scroll bar: five rows out of six are on screen. It stops above
  // the battery box.
  int deskTop = netPlayDeskIdx - 2;
  if(deskTop < 0) deskTop = 0;
  if(deskTop > total - 5) deskTop = (total > 5) ? total - 5 : 0;
  drawNetScrollBar(bx + bw - 4, by + 26, bh - 32 - 28, deskTop, 5, total);

  // Battery box in the strip under the source list: same width as the 网络播放
  // box, gauge on the left, charge percentage on the right.
  {
    const int bbx = bx + 4, bby = by + 140, bbw = bw - 8, bbh = 24;
    spr.fillRoundRect(bbx, bby, bbw, bbh, 4, TH.menu_bg);
    spr.drawRoundRect(bbx, bby, bbw, bbh, 4, netBorder());
    drawBatteryGauge(bbx + 5, bby + 4, TH.menu_bg);

    char pct[8];
    const int percent = batteryPercent();
    if(percent < 0) strlcpy(pct, "--", sizeof(pct));
    else snprintf(pct, sizeof(pct), "%d%%", percent);
    spr.setTextDatum(MR_DATUM);
    spr.setTextColor(TH.text, TH.menu_bg);
    spr.drawString(pct, bbx + bbw - 5, bby + bbh / 2, FONT_SMALL);
  }

  drawNetPlayPane();

  // No status bar any more: a transient hint (or the missing-Wi-Fi warning)
  // takes over the pane header for as long as it is relevant. The 文件属性
  // readout keeps its own header.
  const char *hint = NULL;
  if(!playerInfoUi && !searchUi)
  {
    if((int32_t)(millis() - deskHintUntil) < 0 && deskHint[0]) hint = deskHint;   // R513 millis 回绕安全
    else if(WiFi.status() != WL_CONNECTED && netRadioState() == NETRADIO_IDLE)
      hint = "未连WiFi 请先在Wi-Fi页联网";
  }

  if(hint)
  {
    spr.fillRect(PANE_X + 2, PANE_Y + 1, PANE_W - 4, 21, TH.menu_bg);
    spr.setTextDatum(TC_DATUM);
    spr.setTextColor(NET_HINT, TH.menu_bg);
    spr.drawString(fitText(String(hint), PANE_W - 44, FONT_SMALL).c_str(),
                   PANE_CX, PANE_Y + 4, FONT_SMALL);
  }

  // 左上角的下箭头滚动条：先画提示条，再画它，提示不会盖住。
  // 电台搜索页同样保留（搜索框从 x=15 起，不重叠），播放时滚、暂停时静止。
  drawLevelMeter();

  if(helpUi) drawNetHelp();
  if(failInfoUi) drawNetFailInfo();
  if(holdHintUi) drawNetHoldHint(holdHintUi);
  if(playerSeekUi) drawNetSeek();


  // 右上角固定的 Wi-Fi 状态图标（圆心距屏幕右边缘 13px、边框内），一直显示：
  // 放在最后画，说明/文件属性/系统信息/日志/搜索等整页覆盖层也压不住它。
  drawWiFiIndicator(PANE_X + PANE_W - 9, PANE_Y + 1);
}

//
// Now-playing view, drawn compactly in the desktop's right pane: title,
// codec/bitrate row, progress bar with times, moving spectrum bars.
//

// Shrink text with a trailing ellipsis until it fits maxW.
static String fitText(const String &text, int maxW, const lgfx::IFont *font)
{
  if(spr.textWidth(text.c_str(), font) <= maxW) return(text);
  String out = text;
  while(out.length())
  {
    // Remove one whole UTF-8 character (its continuation bytes included).
    out.remove(out.length() - 1);
    while(out.length() && ((uint8_t)out[out.length() - 1] & 0xC0) == 0x80)
      out.remove(out.length() - 1);
    if(spr.textWidth((out + "…").c_str(), font) <= maxW)
      return(out + "…");
  }
  return(String("…"));
}

static void formatTime(char *buf, size_t len, uint32_t sec)
{
  snprintf(buf, len, "%u:%02u", (unsigned)(sec / 60), (unsigned)(sec % 60));
}

// File label without a trailing audio extension. Subsonic track titles
// ("S.H.E - 不想长大") must stay intact, so only known extensions are cut.
static String stripAudioExt(String title)
{
  static const char *const exts[] =
  {
    ".mp3", ".flac", ".m4a", ".aac", ".wav", ".ogg", ".opus", ".wma",
    ".ape", ".m3u", ".m3u8", ".mp4", ".aif", ".aiff", ".dsf", ".wv",
  };
  const int dot = title.lastIndexOf('.');
  if(dot <= 0) return(title);
  String ext = title.substring(dot);
  ext.toLowerCase();
  for(int i = 0; i < (int)ITEM_COUNT(exts); i++)
    if(ext == exts[i]) return(title.substring(0, dot));
  return(title);
}

// Menu row label; rows whose text carries live state are built by the
// caller (volume, play order) or right here (熄屏 / 休眠 countdown values).
static const char *playerMenuTitle(int idx)
{
  static char buf[24];
  switch(idx)
  {
    case PM_MAIN: return("主页");
    case PM_RADIO: return("收音机");
    case PM_VOL: return("音量");
    case PM_BRI:
      snprintf(buf, sizeof(buf), "亮度%u",
               (unsigned)(netBrightness ? netBrightness : currentBrt));
      return(buf);
    case PM_BLANK:
      if(!netBlankSec) return("熄屏 关");
      snprintf(buf, sizeof(buf), "熄屏%us", (unsigned)netBlankSec);
      return(buf);
    case PM_SLEEP:
      if(!netSleepMin) return("休眠 关");
      snprintf(buf, sizeof(buf), "休眠%u分", (unsigned)netSleepMin);
      return(buf);
    case PM_PLAY:
      if(netRadioState() == NETRADIO_PLAYING && !netRadioPaused())
        return("暂停");
      return("播放");
    case PM_PLAYER: return("播放界面");
    case PM_SEEK: return("快进快退");
    case PM_THEME: return("主题");
    case PM_AUDIO: return("音频输出");
    case PM_INFO: return("文件属性");
    case PM_FAV: return("收藏当前");
    case PM_STOP: return("停止播放");
    case PM_HELP: return("使用说明");
    case PM_SYSINFO: return("系统信息");
    case PM_LOG: return("运行日志");
    case PM_REBOOT: return("软重启");
    case PM_SLEEPNOW: return("立即休眠");
    case PM_WIFI: return(wifiAutoState ? "WIFI 开" : "WIFI 关");
    case PM_BLE: return("蓝牙");
    default: return("关闭设置");
  }
}

bool netPlayerMenuActive()
{
  return(playerMenuUi);
}

bool netPlaySysInfoActive()
{
  return(playerSysUi || playerLogUi);
}

// 搜索页自己的短按动作（0.4 s 提示后松开触发），和普通播放器的「返回」
// 完全分开：
//   左侧 → 进右侧电台区（和点键盘「选」完全一样，没结果也照样进）
//   右侧 → 回左侧「选」键
// 返回 true 表示这次短按已被搜索页消化，调用方不要再走 clickNetPlayBack()。
bool netPlaySearchShortStep()
{
  if(!searchUi) return(false);
  if(searchRowLevel == 2)
  {
    searchRow = SEARCH_KEY_ROWS - 1;
    searchCol = SEARCH_KEY_COLS - 1;
    searchRowLevel = 1;
    return(true);
  }
  // g82：短按从左侧/别处进右侧 → 落在「本地」按钮上（阿龙：跳到右面应该落在
  // 本地按钮，点击之后才进列表第一台；直接跳进列表是 g39 撤「选」键后断链
  //的残留行为）。同时短按在按钮行上再按一次 = 回键盘输入（与列表态一致）。
  if(searchRowLevel == 4)
  {
    searchRow = 0;
    searchCol = 0;
    searchRowLevel = 1;
    return(true);
  }
  {
    // 进右侧：光标去按钮行（tab=0 本地），列表态收起。
    searchRowLevel = 4;
    searchTab = 0;
    searchListMode = false;
    searchEnterMs = millis();   // 吞掉短按松手的编码器误触脉冲
    return(true);
  }
}

// 搜索页 0.4 s 短按提示：左侧「选择电台→」，右侧「←输入搜台」。
// 0 表示当前不在搜索页，调用方用普通的「←返回」。
uint8_t netPlaySearchHint()
{
  if(!searchUi) return(0);
  // g82：按钮行（level 4）也算右侧——提示「←输入搜台」。
  return((searchRowLevel == 2 || searchRowLevel == 4) ? 4 : 3);
}

// Centred hold prompt, driven by the main loop's knob timing: "←返回" from
// 0.4 s, "设置" from 1 s, taken down on release or when the sheet opens.
void netPlayHoldHint(uint8_t mode)
{
  holdHintUi = mode;
}

// A 2 s hold on a 网络播放 screen opens the 设置 sheet (a release after 2 s
// reports nothing at all). The 1.2 s hold in the main loop already opens it
// while the knob is still down; this stays as the fallback. Idempotent: the
// isolated hold fires every loop until the knob is released.
bool netPlayGlobalUiActive() { return globalUi; }

void netPlayMenuOpen()
{
  // Panel blanked by the 熄屏 timer: the hold only brings the screen back.
  if(netPanelOff)
  {
    netPanelSet(false);
    return;
  }
  if(helpUi)
  {
    helpUi = false;
    return;
  }
  if(playerMenuUi) return;
  // A long press on the 播放失败 sheet dismisses it instead of opening 设置.
  if(failInfoUi)
  {
    failInfoUi = false;
    return;
  }
  playerMenuUi = true;
  playerVolUi = false;
  playerCfgUi = 0;
  // The two timers may have been changed on the web page while the sheet was
  // closed: adopt the stored values when it opens.
  if((int)netBlankSec != netRadioBlankSeconds() ||
     (int)netSleepMin != netRadioSleepMinutes())
  {
    netBlankSec = (uint16_t)netRadioBlankSeconds();
    netSleepMin = (uint16_t)netRadioSleepMinutes();
    netBlankDue = millis() + (uint32_t)netBlankSec * 1000UL;
    netSleepDue = millis() + (uint32_t)netSleepMin * 60000UL;
  }
  playerMenuIdx = 0;
  playerMenuTop = 0;
  playerMenuAt = millis();
}

// Close the hold-menu after three seconds without any knob / click input (g4).
// Returns true when the menu was closed and the screen has to be redrawn.
bool netPlayMenuTick()
{
  if(!playerMenuUi) return(false);
  if(millis() - playerMenuAt < PLAYER_MENU_TIMEOUT) return(false);
  // The idle timeout closes the sheet: store a value that was edited live.
  netPersistEdit();
  playerMenuUi = false;
  playerVolUi = false;
  playerCfgUi = 0;
  return(true);
}

void drawNetPlayerMenu()
{
  // The 设置 sheet lives inside the left box, under its 设置 title, replacing
  // the source list while it is open.
  const int bx = MENU_OFFSET_X, by = 2;
  const int bw = 76 + MENU_DELTA_X, bh = 166;

  spr.fillRoundRect(bx, by, bw, bh, 4, TH.menu_bg);
  spr.drawRoundRect(bx, by, bw, bh, 4, netBorder());
  spr.setTextDatum(MC_DATUM);
  spr.setTextColor(TH.menu_hdr, TH.menu_bg);
  spr.drawString("设置", bx + bw / 2, by + 12, FONT_SMALL);
  spr.drawLine(bx + 1, by + 23, bx + bw - 1, by + 23, netBorder());

  // Five rows, carousel style: the selected item stays in the middle.
  for(int i = -2; i < 3; i++)
  {
    const int item = abs((playerMenuIdx + PLAYER_MENU_COUNT + i) %
                         PLAYER_MENU_COUNT);
    const bool sel = (i == 0);
    const int cy = by + 94 + i * 20;

    if(sel)
      spr.fillRoundRect(bx + 6, cy - 8, bw - 10, 16, 2, TH.menu_hl_bg);

    char label[32];
    if(item == PM_VOL)
      snprintf(label, sizeof(label), "音量 %d", netRadioVolume());
    else if(item == PM_LOOP)
      snprintf(label, sizeof(label), "%s", netShareLoopName());
    else
      strlcpy(label, playerMenuTitle(item), sizeof(label));

    // Same colour rule as the source list: yellow, selected text colour.
    spr.setTextDatum(MC_DATUM);
    spr.setTextColor(sel ? TH.text : TH.freq_hl_sel,
                     sel ? TH.menu_hl_bg : TH.menu_bg);
    if(item == PM_MAIN || item == PM_RADIO)
    {
      // The CN font only carries →, so the ← of "←主页"/"←收音机" is drawn here.
      const int tw = spr.textWidth(label, FONT_SMALL);
      const int tx = bx + bw / 2 + 5;
      const int ax = tx - tw / 2 - 9;
      const uint16_t ac = sel ? TH.text : TH.freq_hl_sel;
      spr.drawFastHLine(ax, cy, 7, ac);
      spr.drawLine(ax, cy, ax + 3, cy - 3, ac);
      spr.drawLine(ax, cy, ax + 3, cy + 3, ac);
      spr.drawString(label, tx, cy, FONT_SMALL);
    }
    else
      spr.drawString(label, bx + bw / 2, cy, FONT_SMALL);
  }

  // Scroll bar on the right edge: where you are in the ten entries.
  int top = playerMenuIdx - 2;
  if(top < 0) top = 0;
  if(top > PLAYER_MENU_COUNT - 5) top = PLAYER_MENU_COUNT - 5;
  drawNetScrollBar(bx + bw - 4, by + 26, bh - 32, top, 5, PLAYER_MENU_COUNT);
}

// R375（b400）：播放页「队列信息行」文案生成，抽出来供整屏与局部快刷共用，
// 保证两条路径显示完全一致（原逻辑内联在 drawNetPlayerPane 中）。
static void netPlayQueueInfoLine(char *info, size_t cap)
{
  const bool playing = (netRadioState() == NETRADIO_PLAYING);
  const bool paused = playing && netRadioPaused();
  const int ownerNow = netRadioFileOwner();
  const bool podFinished = (ownerNow == NETRADIO_OWNER_PODCAST) && podcastListFinished();
  const int subTrack = (ownerNow == NETRADIO_OWNER_SUBSONIC) ? subsonicPlayingTrack() : -1;
  const int pos = (ownerNow == NETRADIO_OWNER_SHARE) ? netShareQueuePos() : -1;
  const int podTrack = (ownerNow == NETRADIO_OWNER_PODCAST) ? podcastPlaying() : -1;
  if(subTrack >= 0)
    snprintf(info, cap, "第 %d 曲", subTrack + 1);
  else if(pos >= 0)
    snprintf(info, cap, "第 %d 曲", pos + 1);
  else if(netRadioNextPreparing())
  {
    static const char *const dots[3] = { ".", "..", "..." };
    const int phase = (millis() / 700) % 3;
    const int ni = netRadioNextPrepareItem();
    if(netRadioNextPrepareStage() >= 2)
      snprintf(info, cap, "下一集连接较慢%s", dots[phase]);
    else if(ni >= 0)
      snprintf(info, cap, "第%d集准备中%s", ni + 1, dots[phase]);
    else
      snprintf(info, cap, "下一集准备中%s", dots[phase]);
  }
  else if(paused)
    strlcpy(info, "已暂停", cap);
  else if(playing && podTrack >= 0)
  {
    const int podFeed = podcastPlayingFeed();
    const int podTotal = (podFeed >= 0) ? podcastFeedItemCount(podFeed) : 0;
    if(podTotal > 0)
      snprintf(info, cap, "第 %d/%d 集", podTrack + 1, podTotal);
    else
      snprintf(info, cap, "第 %d 集", podTrack + 1);
  }
  else if(playing)
    strlcpy(info, "正在播放", cap);
  else if(netRadioState() == NETRADIO_CONNECTING)
  {
    static const char *const dots[3] = { ".", "..", "..." };
    const int phase = (millis() / 700) % 3;
    snprintf(info, cap, "缓冲中%s", dots[phase]);
  }
  else if(podFinished)
    strlcpy(info, "本链接已完结", cap);
  else
    strlcpy(info, "未在播放", cap);
}

static void drawNetPlayerPane()
{
  const bool playing = (netRadioState() == NETRADIO_PLAYING);
  const bool paused = playing && netRadioPaused();
  // Top band: the same codec / bitrate / signal strip the radio list uses, so
  // Samba, WebDAV and Subsonic playback show their stream details as well.
  drawNetPane("");
  if(playing)
    drawStreamStrip(PANE_Y + 2, 26);   // 顶部状态条：编码/码率/信号/音量
  else
  {
    spr.setTextDatum(TC_DATUM);
    spr.setTextColor(TH.menu_hdr, TH.menu_bg);
    spr.drawString("正在播放", PANE_CX, PANE_Y + 4, FONT_SMALL);
  }

  // R235：播客播完该订阅最后一条（屏幕最底）后，curOwner 仍是 PODCAST、
  // 但 fileLabel 在 IDLE 返回空串，原本会落回"未在播放"看着像没点播成功。
  // 这里识别"播客已完结"，标题与副行改显示"播放完成 / 本链接已完结"。
  const int ownerNow = netRadioFileOwner();
  const bool podFinished = (ownerNow == NETRADIO_OWNER_PODCAST) && podcastListFinished();

  // Title: file name without its audio extension, scrolled when too long.
  // R188：起播预热期内不滚动（静态省略显示），省下逐帧 UTF-8 测量/裁剪开销；
  // 窗口结束自动恢复滚动。文字内容不变，仅动画暂缓。
  String title = stripAudioExt(String(netRadioFileLabel()));
  if(podFinished) title = "播放完成";
  else if(!title.length()) title = "未在播放";
  const bool warm = netPlayWarmup();
  paneMarquee(title, paneRows[0], PANE_W - 16, TH.text, TH.menu_bg, !warm);

  // Queue position (the codec / bitrate already sit in the top band).
  // R375（b400）：文案逻辑抽到 netPlayQueueInfoLine()，与局部快刷共用。
  char info[48];
  netPlayQueueInfoLine(info, sizeof(info));
  paneText(info, paneRows[1], TH.menu_item);

  // Progress bar with a round dot, centred, elapsed / remaining under it.
  const int progW = PANE_W - 40;
  const int progX = PANE_X + 20;
  uint32_t dur = netRadioDuration();
  uint32_t cur = netRadioElapsed();
  if(dur && cur > dur) cur = dur;

  spr.fillRect(progX, 110, progW, 3, TH.scale_line);
  int fill = dur ? (int)((uint64_t)cur * progW / dur) : 0;
  if(fill > 0) spr.fillRect(progX, 110, fill, 3, TH.freq_hl_sel);
  spr.fillCircle(progX + fill, 111, 3, TH.freq_hl_sel);

  char tbuf[16], tline[40];
  formatTime(tbuf, sizeof(tbuf), cur);
  if(dur)
  {
    char rem[16];
    formatTime(rem, sizeof(rem), dur > cur ? dur - cur : 0);
    snprintf(tline, sizeof(tline), "%s / -%s", tbuf, rem);
  }
  else
    snprintf(tline, sizeof(tline), "%s / --:--", tbuf);

  spr.setTextDatum(TC_DATUM);
  spr.setTextColor(TH.text, TH.menu_bg);
  spr.drawString(tline, PANE_CX, 118, FONT_SMALL);

  // R400(b403) 律动条：整屏也走统一的七彩流水灯模板，与局刷像素级一致，
  // 消除整屏 pushSprite 用旧相位盖掉 tft 新相位的闪烁。预热期跳过纯装饰动画。
  if(!warm)
    drawSpectrumOn(spr, playing && !paused);

  // g5: 「←返回」提示窗也在播放页显示（桌面早已有；电台搜索页保持自己的
  // 「选择电台→/←输入搜台」逻辑，不在这里画）。
  if(holdHintUi) drawNetHoldHint(holdHintUi);
}

// R191ak: 从频道视频 URL 里取代号（如 .../cctv1/av -> "cctv1"），供侧栏底部
// 「换台」项显示。取不到（非标准 URL）或超长（≥16 字符）才回退到组内序号数字；
// 一般长代号（如 cctv11 / cctv17）由调用方用 setTextSize 水平压缩塞进 40px 框。
// R191am: 侧栏图标。drawSpeakerGlyph 定义在文件后面，这里先给个前置声明。
template <typename G>
static void drawSpeakerGlyph(G &g, int x, int y, uint16_t color);

// 小太阳：中心实心圆 + 8 条短射线，整体约 10x10（R191ap 收紧）。
template <typename G>
static void drawSunGlyph(G &g, int cx, int cy, uint16_t color)
{
  g.fillCircle(cx, cy, 2, color);
  g.drawLine(cx, cy - 3, cx, cy - 5, color);
  g.drawLine(cx, cy + 3, cx, cy + 5, color);
  g.drawLine(cx - 3, cy, cx - 5, cy, color);
  g.drawLine(cx + 3, cy, cx + 5, cy, color);
  g.drawLine(cx - 2, cy - 2, cx - 4, cy - 4, color);
  g.drawLine(cx + 2, cy - 2, cx + 4, cy - 4, color);
  g.drawLine(cx - 2, cy + 2, cx - 4, cy + 4, color);
  g.drawLine(cx + 2, cy + 2, cx + 4, cy + 4, color);
}

// 返回（R191ap 修正方向）：↵ 形——右侧竖线下行，在右下角折向左，箭头朝左。
template <typename G>
static void drawBackGlyph(G &g, int cx, int cy, uint16_t color)
{
  g.drawLine(cx + 4, cy - 5, cx + 4, cy + 3, color);  // 右侧竖线
  g.drawLine(cx - 2, cy + 3, cx + 4, cy + 3, color);  // 底部横线（直角在右下）
  g.drawLine(cx - 2, cy + 3, cx + 1, cy + 1, color);  // 箭头朝左
  g.drawLine(cx - 2, cy + 3, cx + 1, cy + 5, color);
}

// 主页：小房子，屋顶三角 + 房身矩形 + 门洞（用背景色挖空），约 10x10。
template <typename G>
static void drawHomeGlyph(G &g, int cx, int cy, uint16_t color, uint16_t bg)
{
  g.fillTriangle(cx, cy - 5, cx - 5, cy - 1, cx + 5, cy - 1, color);
  g.fillRect(cx - 4, cy - 1, 8, 5, color);
  g.fillRect(cx - 1, cy + 2, 2, 3, bg);
}

// R191ar / R191as / R191at / R191au: 网络电视播放窗——整屏 320x170 画两个框：
//   左 40x170 侧栏，从上到下（R191ax 重排，无「菜单」无「熄屏」，十行等距 17px）：
//     「换台」→ 组内第几条连接（纯数字）→ 频道代号两行（当前频道逗号前的名字
//     如 cctv1，固定一行 4 字符、两行共 8 字符，超长只取前 8 个）→ 小喇叭 + 音量数值 → 小太阳 + 亮度数值
//     → 「偏移」两行（上行标签、下行 +0.5 完整数值）→ 「返回」→「主页」文字行。
//   tvBarSel 与视觉顺序一致：0 换台 / 1 音量 / 2 亮度 / 3 偏 / 4 返回 / 5 主页（六项）。
//   默认光标仍在音量（1）；短按进入换台/音量/亮度/偏移编辑态（数值/代号变绿），
//   旋转调数值/切频道/调偏移，再短按退出；返回/主页是动作项，短按立即执行。
//   R191bg: 代号改取当前频道名（netTvChannelName，配置行逗号前的 cctv1 等），
//   不再取分组名；编辑态旋转换台即时起播，代号随台变化。
//   R191bh: 显示方式恢复「固定两行 4+4」——短名也按 4+4 切（cctv1→cctv/1），
//   删掉 R191bg 的「短代号整串一行」分支；超长只取前 8 个字符，第 9 个往后丢。
//   R191at「偏」显示：上行「偏移」标签，下行完整显示带符号与整数 0 的数值
//   （+0.5 / -1.2 / +9.0，1.0 倍字号）。正值真实延迟音频 N×0.1 秒，
//   负值直播无法提前只显示。
//   右 280x170 视频框：netTvTick 在 pushSprite 之后直刷 tft；视频按 JPEG 实际
//     尺寸等比 fit 进此框并上下左右居中（R191ag，只缩不放，零缩放时最快）。
static void drawTvFullscreen()
{
  const int n = netTvGroupChannelCount(tvGroup);
  const int cur = netTvCurrentChannel();
  int pos = 0;
  for(int i = 0; i < n; i++)
    if(netTvChannelInGroup(tvGroup, i) == cur) { pos = i; break; }

  // 左边侧栏（40x170）：标题贴顶，菜单项依次往下，频道号贴底。
  spr.fillRoundRect(0, 0, 40, 170, 3, TH.menu_bg);
  spr.drawRoundRect(0, 0, 40, 170, 3, netBorder());
  spr.setTextDatum(MC_DATUM);   // 之后所有 drawString 都是水平+垂直居中，x=20 即左右居中
  const bool tvBar = (playerBackMask & 16) && netTvActive();

  char buf[16];
  spr.setTextColor(TH.menu_hdr, TH.menu_bg);

  // 侧栏行：选中项画高亮底 + 高亮字；编辑态时数值用绿色。
  // R191au：删「菜单」「熄屏」，十行等距 17px 占满 40x170 侧栏。
  const int rowY[10] = {9, 26, 43, 60, 77, 94, 111, 128, 145, 162};
  //                   换台 序号 代号1 代号2 音量 亮度 偏移 数值 返回 主页
  auto tvRowColor = [&](int sel)->uint16_t {
    if(!tvBar || sel != tvBarSel) return TH.menu_item;
    return TH.menu_hl_text;
  };
  auto tvRowBg = [&](int sel)->uint16_t {
    if(tvBar && sel == tvBarSel) return TH.menu_hl_bg;
    return TH.menu_bg;
  };

  // 换台（0）：「换台」标签 + 连接序号 + 代号两行，整块高亮（y≈1..69）。
  // R191au：序号为纯数字（用户要求去掉 # 前缀）。R191ax：序号挪到「换台」正下方。
  // R191bg：代号改取当前频道名（配置行逗号前的 cctv1/cctv2…，随换台变化），
  // 不再取分组名「央视」。R191bh：固定两行 4+4 共 8 字符，短名也按 4+4 切，
  // 超长只取前 8 个；每行 >36px 水平压缩（R191ay 行为保留）。
  if(tvBar && tvBarSel == 0) spr.fillRoundRect(1, 1, 38, 68, 2, TH.menu_hl_bg);
  spr.setTextColor(tvRowColor(0), tvRowBg(0));
  spr.drawString("换台", 20, rowY[0], FONT_SMALL);
  snprintf(buf, sizeof(buf), "%d", pos + 1);      // 组内第几条连接，紧贴「换台」下面
  spr.drawString(buf, 20, rowY[1], FONT_SMALL);
  // R191bg/R191bh: 显示当前频道的名字（逗号前，如 cctv1）；当前台无效时回退组内
  // 第 pos 台，再回退分组名。R191ay: 代号按“字符”截取而非字节——中文不会从
  // 字节中间截断成乱码；固定取前 8 个字符、每行 4 个分两行（R191bh 恢复）。
  const char *grp = netTvChannelName(cur);
  if(!grp || !grp[0]) grp = netTvChannelName(netTvChannelInGroup(tvGroup, pos));
  if(!grp || !grp[0]) grp = netTvGroupName(tvGroup);
  if(!grp) grp = "";
  char line1[13], line2[13];                       // 4 个 UTF-8 字符最多 12 字节 + NUL
  {
    int ci = 0, di = 0;
    char *dst = line1;
    const char *p = grp;
    line1[0] = line2[0] = 0;
    while(*p && ci < 8)
    {
      const unsigned char c = (unsigned char)*p;
      int cl = 1;
      if((c & 0xE0) == 0xC0) cl = 2;
      else if((c & 0xF0) == 0xE0) cl = 3;
      else if((c & 0xF8) == 0xF0) cl = 4;
      if(ci == 4) { dst = line2; di = 0; }
      if(di + cl < (int)sizeof(line1)) { memcpy(dst + di, p, cl); di += cl; dst[di] = 0; }
      p += cl; ci++;
    }
  }
  spr.setTextColor((tvBar && tvBarSel == 0 && tvBarEditing) ? NET_ROW_GREEN
                   : (tvBar && tvBarSel == 0) ? TH.menu_hl_text : TH.menu_hdr,
                   tvRowBg(0));
  spr.setTextSize(1.0f, 1.0f);   // 先归位再量宽，避免上次缩放残留
  // R191bh: 固定两行 4+4，短代号也按 4+4 切（cctv1 → cctv / 1），
  // 不再整串挤一行；每行 >36px 时水平压缩到 36px，画完恢复 1.0。
  if(line1[0])
  {
    const int w = spr.textWidth(line1, FONT_SMALL);
    if(w > 36) spr.setTextSize(36.0f / (float)w, 1.0f);
    spr.drawString(line1, 20, rowY[2], FONT_SMALL);
    spr.setTextSize(1.0f, 1.0f);
  }
  if(line2[0])
  {
    const int w = spr.textWidth(line2, FONT_SMALL);
    if(w > 36) spr.setTextSize(36.0f / (float)w, 1.0f);
    spr.drawString(line2, 20, rowY[3], FONT_SMALL);
    spr.setTextSize(1.0f, 1.0f);
  }

  // 音量（1）：小喇叭 + 右侧数字
  if(tvBar && tvBarSel == 1) spr.fillRoundRect(1, rowY[4] - 7, 38, 14, 2, TH.menu_hl_bg);
  snprintf(buf, sizeof(buf), "%d", netRadioVolume());
  const int volNumW = spr.textWidth(buf, FONT_SMALL);
  const int volIconW = 6, volGap = 2;
  const int volX = 20 - (volIconW + volGap + volNumW) / 2;
  drawSpeakerGlyph(spr, volX, rowY[4] - 9, tvRowColor(1));
  spr.setTextColor((tvBar && tvBarSel == 1 && tvBarEditing) ? NET_ROW_GREEN
                   : (tvBar && tvBarSel == 1) ? TH.menu_hl_text : TH.menu_hdr,
                   tvRowBg(1));
  spr.drawString(buf, volX + volIconW + volGap + volNumW / 2, rowY[4], FONT_SMALL);

  // 亮度（2）：小太阳 + 右侧数字
  if(tvBar && tvBarSel == 2) spr.fillRoundRect(1, rowY[5] - 7, 38, 14, 2, TH.menu_hl_bg);
  snprintf(buf, sizeof(buf), "%u", (unsigned)(netBrightness ? netBrightness : currentBrt));
  const int briNumW = spr.textWidth(buf, FONT_SMALL);
  const int briIconW = 10, briGap = 2;
  const int briX = 20 - (briIconW + briGap + briNumW) / 2;
  drawSunGlyph(spr, briX + 5, rowY[5], tvRowColor(2));
  spr.setTextColor((tvBar && tvBarSel == 2 && tvBarEditing) ? NET_ROW_GREEN
                   : (tvBar && tvBarSel == 2) ? TH.menu_hl_text : TH.menu_hdr,
                   tvRowBg(2));
  spr.drawString(buf, briX + briIconW + briGap + briNumW / 2, rowY[5], FONT_SMALL);

  // 偏（3）/ R191at：上行「偏移」标签，下行完整显示 +/- 与整数 0（如 +0.5）。
  if(tvBar && tvBarSel == 3) spr.fillRoundRect(1, rowY[6] - 8, 38, 34, 2, TH.menu_hl_bg);
  const uint16_t offLabelColor = tvRowColor(3);
  spr.setTextColor(offLabelColor, tvRowBg(3));
  spr.drawString("偏移", 20, rowY[6], FONT_SMALL);   // y=111
  const int8_t offNow = netRadioAudioOffset();
  const bool offNeg = offNow < 0;
  const int offMag = abs((int)offNow);
  const uint16_t offColor = (tvBar && tvBarSel == 3 && tvBarEditing) ? NET_ROW_GREEN
                          : (tvBar && tvBarSel == 3) ? TH.menu_hl_text : TH.menu_hdr;
  spr.setTextColor(offColor, tvRowBg(3));
  char offBuf[8];
  snprintf(offBuf, sizeof(offBuf), "%c%d.%d", offNeg ? '-' : '+', offMag / 10, offMag % 10);
  spr.drawString(offBuf, 20, rowY[7], FONT_SMALL);   // y=128

  // 返回（4）/ 主页（5）：文字行（R191ax：返回箭头/小房子图标改「返回」「主页」两字）。
  if(tvBar && tvBarSel == 4) spr.fillRoundRect(1, rowY[8] - 7, 38, 14, 2, TH.menu_hl_bg);
  spr.setTextColor(tvRowColor(4), tvRowBg(4));
  spr.drawString("返回", 20, rowY[8], FONT_SMALL);
  if(tvBar && tvBarSel == 5) spr.fillRoundRect(1, rowY[9] - 7, 38, 14, 2, TH.menu_hl_bg);
  spr.setTextColor(tvRowColor(5), tvRowBg(5));
  spr.drawString("主页", 20, rowY[9], FONT_SMALL);

  // 右边视频框（280x170）：先把当前完整帧画进 sprite，pushSprite 上去就带
  // 画面，首帧未到时是干净背景，不会闪黑。
  spr.fillRoundRect(40, 0, 280, 170, 3, TH.bg);
  spr.drawRoundRect(40, 0, 280, 170, 3, netBorder());
  netTvPaintSprite();
}

// 原 pane 分派路径也统一走全屏布局（画桌面时已提前返回，这里是兜底）。
static void drawTvPlayerPane()
{
  drawTvFullscreen();
}

// Human-readable file size for the 文件属性 readout.
static String formatSize(uint32_t bytes)
{
  char buf[24];
  if(bytes >= 1024UL * 1024UL)
    snprintf(buf, sizeof(buf), "%.1f MB", bytes / 1048576.0);
  else if(bytes >= 1024UL)
    snprintf(buf, sizeof(buf), "%u KB", (unsigned)(bytes / 1024));
  else
    snprintf(buf, sizeof(buf), "%u B", (unsigned)bytes);
  return(String(buf));
}

// 未播放的文件也要能显示码率/音频/时长：读文件头 1 KB 解析（WAV/FLAC/MP3）。
struct MediaHead
{
  bool valid;
  uint32_t kbps, rate, secs;
  uint8_t ch, bits;
};

static uint32_t mhLe32(const uint8_t *p)
{
  return((uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24));
}
static uint16_t mhLe16(const uint8_t *p)
{
  return((uint16_t)(p[0] | (p[1] << 8)));
}

static void parseMediaHead(const uint8_t *b, int n, uint32_t fileSize, MediaHead &m)
{
  m.valid = false; m.kbps = 0; m.rate = 0; m.secs = 0; m.ch = 0; m.bits = 0;
  if(n < 16) return;

  if(!memcmp(b, "RIFF", 4) && !memcmp(b + 8, "WAVE", 4))
  {
    uint32_t dataSize = 0;
    int pos = 12;
    while(pos + 8 <= n)
    {
      const uint32_t csz = mhLe32(b + pos + 4);
      if(!memcmp(b + pos, "fmt ", 4) && pos + 24 <= n)
      {
        m.ch   = (uint8_t)mhLe16(b + pos + 10);
        m.rate = mhLe32(b + pos + 12);
        m.bits = (uint8_t)mhLe16(b + pos + 22);
      }
      else if(!memcmp(b + pos, "data", 4))
      {
        dataSize = csz;
        break;
      }
      pos += 8 + (int)csz + (int)(csz & 1);
    }
    if(!dataSize && fileSize > 44) dataSize = fileSize - 44;
    if(m.rate && m.ch && m.bits)
    {
      m.kbps = (uint32_t)((uint64_t)m.rate * m.ch * m.bits / 1000);
      if(dataSize)
        m.secs = (uint32_t)((uint64_t)dataSize * 8 /
                            ((uint64_t)m.rate * m.ch * m.bits));
      m.valid = true;
    }
    return;
  }

  if(!memcmp(b, "fLaC", 4) && n >= 42)
  {
    const uint8_t *s = b + 8;   // STREAMINFO 负载
    m.rate = ((uint32_t)s[10] << 12) | ((uint32_t)s[11] << 4) | (s[12] >> 4);
    m.ch   = (uint8_t)(((s[12] >> 1) & 7) + 1);
    m.bits = (uint8_t)((((s[12] & 1) << 4) | (s[13] >> 4)) + 1);
    const uint64_t total = ((uint64_t)(s[13] & 0x0F) << 32) |
                           ((uint32_t)s[14] << 24) | ((uint32_t)s[15] << 16) |
                           ((uint32_t)s[16] << 8) | s[17];
    if(m.rate)
    {
      if(total) m.secs = (uint32_t)(total / m.rate);
      if(m.secs) m.kbps = (uint32_t)((uint64_t)fileSize * 8 / m.secs / 1000);
      m.valid = true;
    }
    return;
  }

  // MP3：先跳过 ID3v2 标签（标签填充里常有假同步字，R73 的 16:08 就是
  // 把它当成了首帧），再按帧长跳到下一帧互验；时长按 CBR 估。
  int start = 0;
  if(n >= 10 && !memcmp(b, "ID3", 3))
  {
    // syncsafe 长度：每字节只用低 7 位，10 字节头 + 标签体，footer 再 +10。
    start = 10 + (((int)(b[6] & 0x7F) << 21) | ((int)(b[7] & 0x7F) << 14) |
                  ((int)(b[8] & 0x7F) << 7) | (int)(b[9] & 0x7F));
    if(b[5] & 0x10) start += 10;
    // 标签比 4 KB 探测缓冲还长（常见于带封面的大标签）：读不到真帧，宁可
    // 时长留空，也不要再拿标签里的假同步字算出一个错值。
    if(start < 0 || start + 4 > n) return;
  }
  for(int i = start; i + 4 <= n; i++)
  {
    if(b[i] != 0xFF || (b[i + 1] & 0xE0) != 0xE0) continue;
    if(((b[i + 1] >> 3) & 3) != 3) continue;          // 只认 MPEG1
    const uint8_t brI = (b[i + 2] >> 4) & 15;
    const uint8_t srI = (b[i + 2] >> 2) & 3;
    if(brI == 0 || brI == 15 || srI == 3) continue;
    static const uint16_t brTab[16] = {0, 32, 40, 48, 56, 64, 80, 96,
                                       112, 128, 160, 192, 224, 256, 320, 0};
    static const uint32_t srTab[3]  = {44100, 48000, 32000};
    // 帧长 = 144×码率/采样率 + padding；下一帧必须还是同一个 MPEG1 同步头，
    // 否则这只是标签/填充里的假同步（320 kbps 一帧 1044 B，缓冲必须 ≥ 2 帧）。
    if(i + 4 + 4 <= n)
    {
      const int flen = 144 * (int)brTab[brI] * 1000 / (int)srTab[srI] +
                       (int)((b[i + 2] >> 1) & 1);
      const int nx = i + flen;
      if(nx + 4 <= n &&
         (b[nx] != 0xFF || (b[nx + 1] & 0xE0) != 0xE0 ||
          ((b[nx + 1] >> 3) & 3) != 3 ||
          ((b[nx + 2] >> 4) & 15) != brI))
        continue;
    }
    m.kbps = brTab[brI];
    m.rate = srTab[srI];
    m.ch   = ((b[i + 3] >> 6) == 3) ? 1 : 2;
    if(fileSize && m.kbps)
      m.secs = (uint32_t)((uint64_t)fileSize * 8 / ((uint64_t)m.kbps * 1000));
    m.valid = true;
    return;
  }
}

// R593/R695：码率显示归一化。R695 起统一走 NetRadio.h 的 netRadioDisplayKbps()
// （标准档末位 ±3kbps 吸附：317~323→320），菜单与 Web 状态行共用同一套规则，
// 消除原来 Web 页裸 (br+500)/1000 把 320914 显示成 321 的不一致。
static inline uint32_t displayKbps(uint32_t bps) { return netRadioDisplayKbps(bps); }

// 同一条目只读一次，避免属性页每次重画都发网络请求。
static char mhKeyBuf[192] = "";
static uint32_t mhCachedSize = 0;
static MediaHead mhCachedVal;
// R518（代码审查 H6）：缓存三元组被 mediaHeadTask(core0) 与主循环(core1) 无锁
// 读写，会互相覆盖导致属性页显示错码率/半帧数据。用 mutex 只保护「读命中判断」
// 与「结果提交」两处；下面的网络 peek 是阻塞操作，不放在锁内，避免阻塞主循环。
static SemaphoreHandle_t mhCacheMutex = nullptr;
// R529（第二轮复审中危2）：R518 加的这把锁原来是无保护惰性初始化，而它恰被
// mediaHeadTask(core0) 与主循环(core1) 并发调用——首次各建一把锁会让互斥失效，
// 正是 R520 在 NetShare 修过的同类问题。照 R520 范式加临界区双检。
static portMUX_TYPE mhCacheInitMux = portMUX_INITIALIZER_UNLOCKED;
static void mhCacheLock()
{
  if(!mhCacheMutex)
  {
    taskENTER_CRITICAL(&mhCacheInitMux);
    if(!mhCacheMutex) mhCacheMutex = xSemaphoreCreateMutex();
    taskEXIT_CRITICAL(&mhCacheInitMux);
  }
  if(mhCacheMutex) xSemaphoreTake(mhCacheMutex, portMAX_DELAY);
}
static void mhCacheUnlock()
{
  if(mhCacheMutex) xSemaphoreGive(mhCacheMutex);
}

static MediaHead mediaHeadFor(const char *enc, uint32_t fileSize)
{
  MediaHead m;
  m.valid = false; m.kbps = 0; m.rate = 0; m.secs = 0; m.ch = 0; m.bits = 0;
  mhCacheLock();
  const bool hit = enc && *enc && !strcmp(mhKeyBuf, enc) && mhCachedSize == fileSize;
  if(hit) m = mhCachedVal;
  mhCacheUnlock();
  if(hit) return(m);
  // 4096：320 kbps 一帧 1044 B，至少装两帧才能互验（R73）。
  // R496: 挪到 PSRAM 的 .ext_ram.bss（纯网络 peek 数据，不写 Flash、不在中断访问）。
  static EXT_RAM_BSS_ATTR uint8_t buf[4096];
  int got = netSharePeek(enc, buf, sizeof(buf));
  // 带封面的 MP3 的 ID3v2 标签经常超过 4 KB：按标签长度再取一次，直接读到
  // 真实帧，否则 parseMediaHead 只能放弃，码率/音频/时长会整片空着。
  if(got >= 10 && !memcmp(buf, "ID3", 3))
  {
    uint32_t tagEnd = 10 + (((uint32_t)(buf[6] & 0x7F) << 21) |
                            ((uint32_t)(buf[7] & 0x7F) << 14) |
                            ((uint32_t)(buf[8] & 0x7F) << 7) |
                            (uint32_t)(buf[9] & 0x7F));
    if(buf[5] & 0x10) tagEnd += 10;      // ID3v2.4 footer
    if(tagEnd + 4 > (uint32_t)got && tagEnd + 4 < fileSize)
    {
      const int got2 = netSharePeekAt(enc, tagEnd, buf, sizeof(buf));
      if(got2 > 0) got = got2;
    }
  }
  if(got > 0) parseMediaHead(buf, got, fileSize, m);
  mhCacheLock();                          // R518: 结果提交加锁
  strlcpy(mhKeyBuf, enc ? enc : "", sizeof(mhKeyBuf));
  mhCachedSize = fileSize;
  mhCachedVal = m;
  mhCacheUnlock();
  return(m);                              // R518: 返回局部副本，不暴露共享缓存
}

// 属性页的文件头探测放后台（R86）：打开属性页时不再同步等 1~2 次 Range
// 请求（服务器慢时整机界面卡 700 ms 左右），先显示「读取中…」，探测完
// 由 mediaHeadTick() 触发重画补上。
static char mhAskKey[192];
static uint32_t mhAskSize = 0;
static volatile bool mhBusy = false;
static volatile bool mhDone = false;

static void mediaHeadTask(void *)
{
  mediaHeadFor(mhAskKey, mhAskSize);   // 结果进 mediaHeadFor 的单条缓存
  mhBusy = false;
  mhDone = true;
  vTaskDelete(nullptr);
}

// pending = true 表示后台还在读，调用方先显示「读取中…」。
static MediaHead mediaHeadAsync(const char *enc, uint32_t fileSize, bool &pending)
{
  pending = false;
  mhCacheLock();                          // R518: 主循环侧读命中也加锁
  const bool hit = enc && *enc && !strcmp(mhKeyBuf, enc) && mhCachedSize == fileSize;
  MediaHead cached = hit ? mhCachedVal : MediaHead();
  mhCacheUnlock();
  if(hit) return(cached);
  MediaHead m;
  m.valid = false; m.kbps = 0; m.rate = 0; m.secs = 0; m.ch = 0; m.bits = 0;
  if(!enc || !*enc) return(m);
  mhDone = false;                       // 这一条还没读过，等新结果
  if(mhBusy)
  {
    pending = true;
    return(m);
  }
  strlcpy(mhAskKey, enc, sizeof(mhAskKey));
  mhAskSize = fileSize;
  mhBusy = true;
  if(xTaskCreatePinnedToCore(mediaHeadTask, "mhead", 16384, nullptr, 1,
                             nullptr, 0) != pdPASS)
  {
    mhBusy = false;
    return(mediaHeadFor(enc, fileSize));   // 起不了任务就退回同步读
  }
  pending = true;
  return(m);
}

bool mediaHeadTick()
{
  if(!mhDone) return(false);
  mhDone = false;
  return(true);
}

// 文件属性: the current file/stream (name, type, source, path, size, codec,
// audio, duration), its queue/paging position and the player state (volume,
// loop, playing/paused), wrapped inside the right pane. Device/network
// readouts live on the 系统信息 page. Rotating scrolls when the list is longer
// than one screen; a click closes it.
static void drawNetFileInfo()
{
  drawNetPane("文件属性");

  const int lineH    = 16;
  // Seven rows end at PANE_Y + 142; the footer is at PANE_Y + 150, so eight
  // rows would overlap it.
  const int maxLines = 7;
  const int x        = PANE_X + 10;
  const int maxW     = PANE_W - 20;

  const int station = netRadioCurrent();
  const bool playing = (netRadioState() != NETRADIO_IDLE);
  const bool playingFile = playing && netRadioFileLabel()[0];
  const int fileOwner = playingFile ? netRadioFileOwner() : NETRADIO_OWNER_NONE;

  String name, dir, path, server, conn;
  String source = "—";
  String type = "—";
  uint32_t size = 0;
  bool folder = false;
  MediaHead head = {false, 0, 0, 0, 0, 0};
  bool headPending = false;

  // 文件属性跟随光标：浏览网盘时，光标停在哪个文件/文件夹，就显示它的
  // 属性；只有光标不在具体条目上（空列表等）才回退到正在播放的内容。
  bool fromBrowser = false;
  if(shareUi && netShareActiveBackend())
  {
    int idx = -1;
    const int kind = shareRowKind(shareCursor, &idx);
    if(kind == 0 && idx >= 0 && idx < netShareEntryCount())
    {
      name = netShareEntryName(idx);
      folder = netShareEntryIsDir(idx);
      if(folder) name += "（文件夹）";
      else size = netShareEntrySize(idx);
      // 没在播也读一下文件头，属性页才能显示码率/音频/时长（WebDAV / Samba 都行）。
      if(!folder && size)
      {
        if(netShareActiveBackend() == NETSHARE_DAV)
          head = mediaHeadAsync(netShareEntryEnc(idx), size, headPending);
        else if(netShareActiveBackend() == NETSHARE_SMB)
        {
          // Samba 的 enc 是空串：这里现拼共享内路径给探测用。
          String pk = String(netShareCurPath());
          if(!pk.endsWith("/")) pk += "/";
          pk += netShareEntryName(idx);
          head = mediaHeadAsync(pk.c_str(), size, headPending);
        }
      }
      path = String(netShareCurPath());
      if(!path.endsWith("/")) path += "/";
      path += netShareEntryName(idx);
      type = folder ? "文件夹" : "音频文件";
      fromBrowser = true;
    }
    else if(kind == 1) { name = "..（上级目录）"; type = "上级目录"; fromBrowser = true; }
    else if(kind == 2) { name = "上一页"; type = "翻页"; fromBrowser = true; }
    else if(kind == 3) { name = "下一页"; type = "翻页"; fromBrowser = true; }
    if(fromBrowser)
    {
      source = (netShareActiveBackend() == NETSHARE_DAV) ? "WebDAV" : "Samba";
      dir = netShareCurPath();
      server = (netShareActiveBackend() == NETSHARE_DAV)
                 ? String(netShareDavUrl())
                 : (String(netShareSmbHost()) + " / " + netShareSmbShare());
    }
  }

  // R163：Subsonic 曲目列表 / 播客节目列表里打开属性页时，跟随光标那一条，
  // 不再落到「文件：无」。
  bool fromSubList = false, fromPodList = false;
  bool fromList = false, cursorOnAir = false;
  int podItem = -1;
  if(!fromBrowser && subsonicUi && subsonicLevel == 1 &&
     subsonicCursor >= 0 && subsonicCursor < subsonicTrackCount())
  {
    name = subsonicTrackTitle(subsonicCursor);
    type = "音乐曲目";
    source = "Subsonic";
    char host[96];
    snprintf(host, sizeof(host), "%s:%d%s", subsonicHost(), subsonicPort(),
             subsonicPath());
    server = host;
    fromSubList = true;
  }
  if(!fromBrowser && !fromSubList && podcastUi && podcastLevel == 1 &&
     podcastEpisodeRowKind(podcastCursor, &podItem) == 0 && podItem >= 0)
  {
    name = podcastTitle(podItem);
    type = "播客节目";
    source = "播客";
    server = podcastFeedUrl();
    fromPodList = true;
  }

  // g108：搜索页结果列表里光标停在哪台，属性页就显示哪台（与网盘/Subsonic/
  // 播客列表「属性跟随光标」同一口径——阿龙：光标在正在播放的电台或搜出来
  // 的电台上长按菜单点文件属性，要能看到这台的连接之类的信息；所有网络
  // 电台——内置台表/蜻蜓/网搜——一样）。
  if(!fromBrowser && !fromSubList && !fromPodList && searchUi && searchListMode &&
     searchMatchCount > 0 && searchListCursor >= 0 &&
     searchListCursor < searchMatchCount && searchHits)
  {
    const int nr = netRadioCount();
    const int flat = searchHits[searchListCursor].flat;
    if(flat >= 0 && flat < nr)
    {
      name = netRadioName(flat);
      type = "网络电台";
      source = "内置台表";
      server = "网络电台";
      conn = netRadioUrl(flat);
      cursorOnAir = searchItemOnAir(flat);
      fromList = true;
    }
    else if(flat >= nr && flat - nr < qtfmCount())
    {
      name = qtfmStationName(flat - nr);
      type = "网络电台";
      source = "蜻蜓FM";
      server = "蜻蜓FM";
      char u[96];
      snprintf(u, sizeof(u), "http://lhttp.qtfm.cn/live/%lu/64k.mp3",
               (unsigned long)qtfmStationId(flat - nr));
      conn = u;
      cursorOnAir = searchItemOnAir(flat);
      fromList = true;
    }
    else
    {
      const int ns = flat - nr - qtfmCount();
      if(ns >= 0 && ns < netSearchResultCount)
      {
        name = netSearchHits[ns].name;
        type = "网络电台";
        source = "全球电台库";
        server = "radio-browser";
        conn = netSearchHits[ns].url;
        cursorOnAir = searchItemOnAir(flat);
        fromList = true;
      }
    }
  }

  // g109：网络收音机台表页（stationUi）——光标停在哪个台显示哪个台
  //（stationLevel==1 是电台列表级；分组级上光标是分组不是台，照旧回退）。
  if(!fromBrowser && !fromSubList && !fromPodList && !fromList && stationUi &&
     stationLevel == 1 && stationCursor >= 0 && stationCursor < netRadioCount())
  {
    name = netRadioName(stationCursor);
    type = "网络电台";
    source = "内置台表";
    server = "网络电台";
    conn = netRadioUrl(stationCursor);
    cursorOnAir = searchItemOnAir(stationCursor);
    fromList = true;
  }

  // g109：蜻蜓FM 台表页——光标停在哪个台显示哪个台（分组级不跟）。
  if(!fromBrowser && !fromSubList && !fromPodList && !fromList && qtfmUi &&
     qtfmLevel == 1)
  {
    const int idx = qtfmStationInGroup(qtfmGroup, qtfmCursor);
    if(idx >= 0 && idx < qtfmCount())
    {
      name = qtfmStationName(idx);
      type = "网络电台";
      source = "蜻蜓FM";
      server = "蜻蜓FM";
      char u[96];
      snprintf(u, sizeof(u), "http://lhttp.qtfm.cn/live/%lu/64k.mp3",
               (unsigned long)qtfmStationId(idx));
      conn = u;
      cursorOnAir = qtfmOnAir(idx);
      fromList = true;
    }
  }

  // g109：最近播放——光标停在电台条目（URL 台/蜻蜓台）上显示那台；
  // 文件/播客等条目照旧回退到正在播的内容。
  if(!fromBrowser && !fromSubList && !fromPodList && !fromList && recentUi &&
     recentCursor >= 0 && recentCursor < recentCount())
  {
    const int kind = recentKind(recentCursor);
    if(kind == NETRADIO_OWNER_NONE || kind == NETRADIO_OWNER_QTMFM)
    {
      name = recentLabel(recentCursor);
      type = "网络电台";
      source = (kind == NETRADIO_OWNER_QTMFM) ? "蜻蜓FM" : "网络电台";
      server = source;
      conn = recentPath(recentCursor);
      cursorOnAir = (recentOnAirRow() == recentCursor);
      fromList = true;
    }
  }

  // g109：我的收藏——同最近播放，只跟电台条目。
  if(!fromBrowser && !fromSubList && !fromPodList && !fromList && favUi &&
     favCursor >= 0 && favCursor < favCount())
  {
    const int kind = favKind(favCursor);
    if(kind == NETRADIO_OWNER_NONE || kind == NETRADIO_OWNER_QTMFM)
    {
      name = favLabel(favCursor);
      type = "网络电台";
      source = (kind == NETRADIO_OWNER_QTMFM) ? "蜻蜓FM" : "网络电台";
      server = source;
      conn = favPath(favCursor);
      // 在播判断同 drawFavPane 口径：台表台按 URL 对、URL 台按 netRadioFileUrl 对。
      if(netRadioState() != NETRADIO_IDLE)
      {
        const int cur = netRadioCurrent();
        if(cur >= 0)
          cursorOnAir = (kind == NETRADIO_OWNER_NONE &&
                         strcmp(favPath(favCursor), netRadioUrl(cur)) == 0);
        else
          cursorOnAir = (netRadioFileUrl()[0] &&
                         strcmp(favPath(favCursor), netRadioFileUrl()) == 0);
      }
      fromList = true;
    }
  }

  if(!fromBrowser && !fromSubList && !fromPodList && !fromList && station >= 0)
  {
    name = netRadioName(station);
    source = "网络电台";
    server = "网络电台";
    type = "网络电台";
    conn = netRadioUrl(station);   // g108：内置台也显示连接地址
  }
  else if(!fromBrowser && !fromSubList && !fromPodList && !fromList && playingFile)
  {
    name = netRadioFileLabel();
    size = netRadioFileSize();
    path = netRadioFilePath();
    type = (fileOwner == NETRADIO_OWNER_PODCAST) ? "播客节目"
         : (fileOwner == NETRADIO_OWNER_SUBSONIC) ? "音乐曲目" : "音频文件";
    if(fileOwner == NETRADIO_OWNER_PODCAST)
    {
      source = "播客";
      server = podcastFeedUrl();
    }
    else if(fileOwner == NETRADIO_OWNER_SUBSONIC)
    {
      char host[96];
      snprintf(host, sizeof(host), "%s:%d%s", subsonicHost(), subsonicPort(),
               subsonicPath());
      server = host;
      source = "Subsonic";
    }
    // g108：直播流（蜻蜓/网搜或直连 URL 电台）是网络电台不是「音频文件」
    //——原来落进下面的网盘分支被错标成 Samba/WebDAV；地址改叫「连接」。
    else if(fileOwner == NETRADIO_OWNER_QTMFM)
    {
      type = "网络电台";
      source = "蜻蜓FM";
      server = "蜻蜓FM";
      conn = path;
      path = "";
    }
    else if(fileOwner == NETRADIO_OWNER_NONE)
    {
      type = "网络电台";
      source = "网络电台";
      server = "网络电台";
      conn = path;
      path = "";
    }
    else if(netShareActiveBackend() == NETSHARE_DAV)
    {
      source = "WebDAV";
      server = netShareDavUrl();
    }
    else
    {
      source = "Samba";
      server = String(netShareSmbHost()) + " / " + netShareSmbShare();
    }
    if(fileOwner == NETRADIO_OWNER_SHARE) dir = netShareQueueDir();
  }
  if(!name.length()) name = "无";

  // g108/g109：属性跟随光标时，光标台不在播就没有实时解码值——别把正在播
  // 的别的台的格式/码率/音频错挂到它头上，只显示静态属性（台名/类型/来源/
  // 连接）；光标台在播则正常显示实时值。
  const bool liveRead = !fromList || cursorOnAir;

  // One string per property: a value that is too long wraps onto the next
  // line instead of leaving the box, and the knob scrolls through the list.
  // Everything the firmware can query is listed; values the decoder does not
  // know yet print "—" so the list keeps a stable shape.
  char buf[96];
  String items[40];
  int n = 0;
  items[n++] = String("文件：") + name;
  items[n++] = String("类型：") + type;
  items[n++] = String("来源：") + source;
  if(server.length()) items[n++] = String("服务器：") + server;

  // 这一项在它所在列表里的位置：电台序号、Subsonic 歌单、播客订阅。
  // g108：搜索光标跟随时不显示——那是正在播的台的序号，与光标台无关。
  if(!fromList && station >= 0)
  {
    snprintf(buf, sizeof(buf), "电台：第 %d/%d 台", station + 1,
             netRadioCount());
    items[n++] = String(buf);
  }
  if(fileOwner == NETRADIO_OWNER_SUBSONIC && subsonicPlaylist >= 0 &&
     subsonicPlaylist < subsonicPlaylistCount())
    items[n++] = String("歌单：") + subsonicPlaylistName(subsonicPlaylist);
  if(fileOwner == NETRADIO_OWNER_PODCAST)
  {
    const int feed = podcastPlayingFeed();
    if(feed >= 0 && feed < podcastFeedCount())
      items[n++] = String("订阅：") + podcastFeedName(feed);
  }
  // R163：浏览时补上「在哪个歌单/订阅的第几首（集）」。
  if(fromSubList)
  {
    if(subsonicPlaylist >= 0 && subsonicPlaylist < subsonicPlaylistCount())
      items[n++] = String("歌单：") + subsonicPlaylistName(subsonicPlaylist);
    snprintf(buf, sizeof(buf), "曲目：第 %d/%d 曲", subsonicCursor + 1,
             subsonicTrackCount());
    items[n++] = String(buf);
  }
  if(fromPodList)
  {
    const int feed = podcastFeedIndex();
    if(feed >= 0 && feed < podcastFeedCount())
      items[n++] = String("订阅：") + podcastFeedName(feed);
    snprintf(buf, sizeof(buf), "节目：第 %d/%d 集", podItem + 1, podcastCount());
    items[n++] = String(buf);
  }

  if(conn.length()) items[n++] = String("连接：") + conn;
  if(path.length()) items[n++] = String("路径：") + path;
  if(dir.length() && strcmp(dir.c_str(), "/") != 0)
    items[n++] = String("目录：") + dir;
  if(size) items[n++] = String("大小：") + formatSize(size);

  const char *codec = liveRead ? netRadioCodecName() : nullptr;
  if(codec && *codec)
  {
    char code[16];
    strlcpy(code, codec, sizeof(code));
    for(char *p = code; *p; p++)
      if(*p >= 'a' && *p <= 'z') *p = *p - 'a' + 'A';
    snprintf(buf, sizeof(buf), "格式：%s", code);
    items[n++] = String(buf);
  }
  else if(liveRead && !folder && name.lastIndexOf('.') > 0)
  {
    // Not playing: the extension is all the browser knows about the codec.
    String ext = name.substring(name.lastIndexOf('.') + 1);
    ext.toUpperCase();
    snprintf(buf, sizeof(buf), "格式：%s", ext.c_str());
    items[n++] = String(buf);
  }
  // HE-AAC: the decoder now initialises SBR/PS from the real ASC, so this is
  // informational only.
  if(liveRead && netRadioHeAac())
    items[n++] = String("编码：HE-AAC(SBR/PS)");

  // Bitrate / audio parameters come from the decoder: "—" until it starts.
  const uint32_t showKbps = liveRead ? (netRadioBitRate() ? netRadioBitRate()
                                                        : (head.kbps ? head.kbps * 1000UL : 0))
                                     : 0;
  if(showKbps)
    // R593: 统一走 displayKbps()，标称码率附近吸附回 320/128，避免 320914→321。
    snprintf(buf, sizeof(buf), "码率：%lukbps", (unsigned long)displayKbps(showKbps));
  else if(headPending)
    strlcpy(buf, "码率：读取中…", sizeof(buf));
  else
    strlcpy(buf, "码率：—", sizeof(buf));
  items[n++] = String(buf);

  const uint32_t rate = liveRead ? (netRadioSampleRate() ? netRadioSampleRate()
                                                          : head.rate)
                                 : 0;
  if(rate)
  {
    const uint8_t ch = netRadioChannels() ? netRadioChannels() : head.ch;
    const uint8_t bits = netRadioBitsPerSample() ? netRadioBitsPerSample() : head.bits;
    if(bits)
      snprintf(buf, sizeof(buf), "音频：%.1fkHz %s %ubit", rate / 1000.0,
               ch == 1 ? "单声道" : (ch == 2 ? "立体声" : ""), (unsigned)bits);
    else
      snprintf(buf, sizeof(buf), "音频：%.1fkHz %s", rate / 1000.0,
               ch == 1 ? "单声道" : (ch == 2 ? "立体声" : ""));
    items[n++] = String(buf);
  }
  else
    items[n++] = String(headPending ? "音频：读取中…" : "音频：—");

  char elapsed[16];
  formatTime(elapsed, sizeof(elapsed), netRadioElapsed());
  uint32_t duration = netRadioDuration();
  if(!duration) duration = head.secs;
  // 播客订阅里本来就带每集时长，流还没报出来时先用它。
  if(!duration && fileOwner == NETRADIO_OWNER_PODCAST && podcastPlaying() >= 0)
    duration = podcastDuration(podcastPlaying());
  if(duration)
  {
    char total[16];
    formatTime(total, sizeof(total), duration);
    snprintf(buf, sizeof(buf), "时长：%s", total);
    items[n++] = String(buf);
    const uint32_t cur = netRadioElapsed();
    snprintf(buf, sizeof(buf), "位置：%s (%u%%)", elapsed,
             (unsigned)(cur > duration ? 100 : cur * 100 / duration));
    items[n++] = String(buf);
  }
  else
  {
    items[n++] = String(headPending ? "时长：读取中…" : "时长：—");
    if(playing)
    {
      snprintf(buf, sizeof(buf), "位置：%s（流媒体）", elapsed);
      items[n++] = String(buf);
    }
    else
      items[n++] = String("位置：—");
  }

  // 播放队列里的位置：Subsonic 曲目 / 共享文件夹 / 播客订阅。
  if(fileOwner == NETRADIO_OWNER_SUBSONIC && subsonicPlayingTrack() >= 0)
  {
    snprintf(buf, sizeof(buf), "队列：第 %d/%d 曲",
             subsonicPlayingTrack() + 1, subsonicTrackCount());
    items[n++] = String(buf);
  }
  else if(playingFile && fileOwner == NETRADIO_OWNER_SHARE && netShareQueuePos() >= 0)
  {
    snprintf(buf, sizeof(buf), "队列：第 %d/%d 曲", netShareQueuePos() + 1,
             netShareQueueCount());
    items[n++] = String(buf);
  }
  else if(fileOwner == NETRADIO_OWNER_PODCAST && podcastPlaying() >= 0 &&
          podcastPlayingFeed() >= 0 &&
          podcastFeedItemCount(podcastPlayingFeed()) > 0)
  {
    snprintf(buf, sizeof(buf), "队列：第 %d/%d 集", podcastPlaying() + 1,
             podcastFeedItemCount(podcastPlayingFeed()));
    items[n++] = String(buf);
  }
  else
    items[n++] = String("队列：—");

  // Paging position of the file browser (only while it is open).
  if(shareUi && netShareActiveBackend() && netShareEntryCount() > 0)
  {
    const int pages =
      (netShareEntryCount() + SHARE_PAGE_SIZE - 1) / SHARE_PAGE_SIZE;
    snprintf(buf, sizeof(buf), "页码：第 %d/%d 页", sharePage + 1, pages);
    items[n++] = String(buf);
    int eidx = -1;
    if(shareRowKind(shareCursor, &eidx) == 0 && eidx >= 0)
    {
      snprintf(buf, sizeof(buf), "本页：第 %d/%d 项",
               eidx - sharePage * SHARE_PAGE_SIZE + 1, sharePageItems());
      items[n++] = String(buf);
    }
    snprintf(buf, sizeof(buf), "总数：%d 项", netShareEntryCount());
    items[n++] = String(buf);
  }

  // 播放器状态：音量、循环模式、播放状态（这几项你确认要保留）。
  snprintf(buf, sizeof(buf), "音量：%d", netRadioVolume());
  items[n++] = String(buf);
  items[n++] = String("循环：") + netShareLoopName();

  const char *state = "未播放";
  if(playing) state = netRadioPaused() ? "已暂停" : "播放中";
  items[n++] = String("状态：") + state;

  // 文件属性：文件/流本身的信息 + 队列位置、浏览页码、播放器状态（音量/
  // 循环/播放状态）。WiFi、IP、MAC、固件、CPU、内存、电池这些设备信息不放
  // 在这里，统一去「系统信息」页看。
  //
  // Scroll window: the knob moves fileInfoTop (clamped in doNetPlay).
  fileInfoCount = n;
  if(fileInfoTop >= n) fileInfoTop = n > 0 ? n - 1 : 0;
  if(fileInfoTop < 0) fileInfoTop = 0;

  spr.setTextColor(TH.text, TH.menu_bg);
  int lines = 0;
  for(int i = fileInfoTop; i < n && lines < maxLines; i++)
    lines += drawTextWrapped(String("- ") + items[i], x + 1,
                             PANE_Y + 28 + lines * lineH,
                             maxW - 4, lineH, maxLines - lines);

  char foot[48];
  snprintf(foot, sizeof(foot), "%d/%d  旋转翻看  点击关闭",
           fileInfoTop + 1, n);
  spr.setTextDatum(TL_DATUM);
  spr.setTextColor(NET_HINT, TH.menu_bg);
  spr.drawString(foot, x, PANE_Y + 150, FONT_SMALL);
}

// __DATE__ is the compiler's "Nov 21 2026"; show it as 2026-11-21, the same
// way as the clock. Parsed once, the result is cached.
static const char *buildDateText()
{
  static char text[12] = {0};
  if(!text[0])
  {
    static const char months[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    const char *d = __DATE__;
    int mon = 1;
    for(int i = 0; i < 12; i++)
      if(!strncmp(d, months + i * 3, 3)) { mon = i + 1; break; }
    snprintf(text, sizeof(text), "%04d-%02d-%02d",
             atoi(d + 7), mon, atoi(d + 4));
  }
  return(text);
}

// 系统信息: a live readout of the chip, memory, flash, network, audio path and
// the 网络播放 settings. The main loop redraws it while it is on screen; the
// knob scrolls, a click closes it.
// R245: 采集与绘制分离——慢采集（LittleFS 用量遍历）加缓存，让局部快刷每秒
// 调用也不必反复遍历文件系统。整屏绘制与局部快刷共用同一份 items 数据。
static void sysInfoCollect(String *items, int &n)
{
  char buf[96];
  n = 0;

  snprintf(buf, sizeof(buf), "固件：%s", VER_NAME);
  items[n++] = String(buf);
  snprintf(buf, sizeof(buf), "构建：%s %s", buildDateText(), __TIME__);
  items[n++] = String(buf);
  snprintf(buf, sizeof(buf), "IDF：%s", esp_get_idf_version());
  items[n++] = String(buf);

  snprintf(buf, sizeof(buf), "芯片：%s r%u %u核", ESP.getChipModel(),
           (unsigned)ESP.getChipRevision(), (unsigned)ESP.getChipCores());
  items[n++] = String(buf);
  snprintf(buf, sizeof(buf), "CPU：%uMHz  温度 %.1fC",
           (unsigned)getCpuFrequencyMhz(), temperatureRead());
  items[n++] = String(buf);

  snprintf(buf, sizeof(buf), "堆空闲：%uKB（最低%uKB）",
           (unsigned)(ESP.getFreeHeap() / 1024),
           (unsigned)(ESP.getMinFreeHeap() / 1024));
  items[n++] = String(buf);
  snprintf(buf, sizeof(buf), "堆总/最大块：%u/%uKB",
           (unsigned)(ESP.getHeapSize() / 1024),
           (unsigned)(ESP.getMaxAllocHeap() / 1024));
  items[n++] = String(buf);
  snprintf(buf, sizeof(buf), "PSRAM：%u/%uKB（最低%uKB）",
           (unsigned)(ESP.getFreePsram() / 1024),
           (unsigned)(ESP.getPsramSize() / 1024),
           (unsigned)(ESP.getMinFreePsram() / 1024));
  items[n++] = String(buf);
  snprintf(buf, sizeof(buf), "PSRAM最大块：%uKB",
           (unsigned)(ESP.getMaxAllocPsram() / 1024));
  items[n++] = String(buf);

  snprintf(buf, sizeof(buf), "Flash：%uMB @%uMHz",
           (unsigned)(ESP.getFlashChipSize() / (1024 * 1024)),
           (unsigned)(ESP.getFlashChipSpeed() / 1000000));
  items[n++] = String(buf);
  // R245: usedBytes() 要遍历整棵树，慢；缓存 10 秒，够系统信息页读数用。
  {
    static uint32_t lfsAt = 0;
    static uint32_t lfsUsed = 0, lfsTotal = 0;
    const uint32_t nowMs = millis();
    if(lfsAt == 0 || (uint32_t)(nowMs - lfsAt) >= 10000)
    {
      lfsUsed = LittleFS.usedBytes();
      lfsTotal = LittleFS.totalBytes();
      lfsAt = nowMs;
    }
    snprintf(buf, sizeof(buf), "LittleFS：%u/%uKB",
             (unsigned)(lfsUsed / 1024), (unsigned)(lfsTotal / 1024));
  }
  items[n++] = String(buf);

  {
    const esp_partition_t *running = esp_ota_get_running_partition();
    snprintf(buf, sizeof(buf), "启动分区：%s", running ? running->label : "—");
    items[n++] = String(buf);
  }

  const uint32_t up = millis() / 1000;
  snprintf(buf, sizeof(buf), "运行：%luh%02lum%02lus",
           (unsigned long)(up / 3600), (unsigned long)((up / 60) % 60),
           (unsigned long)(up % 60));
  items[n++] = String(buf);
  items[n++] = String("复位：") + resetReasonText();

  {
    const int offMin = utcOffsets[utcOffsetIdx].offset * 15;
    if(clockAvailable())
    {
      time_t now = time(NULL) + (time_t)offMin * 60;
      struct tm fields;
      gmtime_r(&now, &fields);
      snprintf(buf, sizeof(buf), "日期：%04d-%02d-%02d",
               fields.tm_year + 1900, fields.tm_mon + 1, fields.tm_mday);
      items[n++] = String(buf);
      snprintf(buf, sizeof(buf), "时间：%02d:%02d:%02d",
               fields.tm_hour, fields.tm_min, fields.tm_sec);
      items[n++] = String(buf);
    }
    else
    {
      items[n++] = String("日期：未设置");
      items[n++] = String("时间：--:--:--");
    }

    // 时区按中国人习惯写：UTC+8，半小时时区写 UTC+5:30 / UTC-3:30。
    if(offMin % 60 == 0)
      snprintf(buf, sizeof(buf), "对时：%s  时区 UTC%+d",
               ntpIsAvailable() ? "NTP" : "未同步", offMin / 60);
    else
    {
      int hours = offMin / 60;
      int minutes = offMin % 60;
      if(hours < 0) hours = -hours;
      if(minutes < 0) minutes = -minutes;
      snprintf(buf, sizeof(buf), "对时：%s  时区 UTC%c%d:%02d",
               ntpIsAvailable() ? "NTP" : "未同步",
               offMin < 0 ? '-' : '+', hours, minutes);
    }
    items[n++] = String(buf);
  }

  if(WiFi.status() == WL_CONNECTED)
  {
    snprintf(buf, sizeof(buf), "WiFi：%s", WiFi.SSID().c_str());
    items[n++] = String(buf);
    snprintf(buf, sizeof(buf), "IP：%s", WiFi.localIP().toString().c_str());
    items[n++] = String(buf);
    snprintf(buf, sizeof(buf), "信号：%ddBm 信道%u", WiFi.RSSI(),
             (unsigned)WiFi.channel());
    items[n++] = String(buf);
    snprintf(buf, sizeof(buf), "网关：%s  DNS：%s",
             WiFi.gatewayIP().toString().c_str(),
             WiFi.dnsIP().toString().c_str());
    items[n++] = String(buf);
    snprintf(buf, sizeof(buf), "BSSID：%s", WiFi.BSSIDstr().c_str());
    items[n++] = String(buf);
    snprintf(buf, sizeof(buf), "发射功率：%.1fdBm", WiFi.getTxPower() / 4.0f);
    items[n++] = String(buf);
  }
  else if(WiFi.getMode() == WIFI_MODE_AP || WiFi.getMode() == WIFI_MODE_APSTA)
  {
    snprintf(buf, sizeof(buf), "热点：%u 个客户端",
             (unsigned)WiFi.softAPgetStationNum());
    items[n++] = String(buf);
  }
  else
    items[n++] = String("WiFi：关闭");

  items[n++] = String("MAC：") + getMACAddress();

  // g2: the percent is derived from the same voltage that is printed, so
  // the pair can never disagree (the gauge bars still trail by design).
  const float battV = batteryVoltage();
  const int pct = battV > 0.1f ? batteryPercentForVoltage(battV) : -1;
  if(pct >= 0)
    snprintf(buf, sizeof(buf), "电池：%.2fV %d%%%s", battV, pct,
             batteryCharging() ? " 充电" : "");
  else
    snprintf(buf, sizeof(buf), "电池：%.2fV", battV);
  items[n++] = String(buf);

  if(netRadioState() != NETRADIO_IDLE)
  {
    const char *codec = netRadioCodecName();
    snprintf(buf, sizeof(buf), "解码：%s %lukbps",
             (codec && codec[0]) ? codec : "—",
             (unsigned long)displayKbps(netRadioBitRate()));
    items[n++] = String(buf);
    snprintf(buf, sizeof(buf), "采样：%luHz %u声道",
             (unsigned long)netRadioSampleRate(), (unsigned)netRadioChannels());
    items[n++] = String(buf);
    snprintf(buf, sizeof(buf), "解码失败：%lu 次",
             (unsigned long)netRadioErrorCount());
    items[n++] = String(buf);
    snprintf(buf, sizeof(buf), "音频栈余量：%lu 字",
             (unsigned long)netRadioTaskStack());
    items[n++] = String(buf);
  }
  else
    items[n++] = String("解码：未播放");

  {
    int bclk, lrc, dout;
    netRadioPins(bclk, lrc, dout);
    snprintf(buf, sizeof(buf), "I2S：BCLK%d LRC%d DIN%d", bclk, lrc, dout);
    items[n++] = String(buf);
  }

  snprintf(buf, sizeof(buf), "亮度：%u / 网络%u", (unsigned)currentBrt,
           (unsigned)(netBrightness ? netBrightness : currentBrt));
  items[n++] = String(buf);
  snprintf(buf, sizeof(buf), "熄屏：%us  休眠：%u分",
           (unsigned)netBlankSec, (unsigned)netSleepMin);
  items[n++] = String(buf);
  snprintf(buf, sizeof(buf), "音量：%d  循环：%s", netRadioVolume(),
           netShareLoopName());
  items[n++] = String(buf);
  snprintf(buf, sizeof(buf), "错误日志：%d 条（运行日志）", sysLogCount());
  items[n++] = String(buf);

  sysInfoCount = n;
  if(sysInfoTop >= n) sysInfoTop = n > 0 ? n - 1 : 0;
  if(sysInfoTop < 0) sysInfoTop = 0;
}

// R248（2026-12-03）：系统信息页读数签名（FNV-1a）。按阿龙要求改回 R241 的
// 整屏绘制（一次性 pushSprite，肉眼看不见擦除过程=不闪，温度/时间照旧实时变），
// 但加一道差异门：只有读数真的变了才请求整屏重绘，没变一个像素都不碰。
// 签名只用栈上整数，不额外占堆，符合 PSRAM 硬规矩。
static uint32_t sysInfoHash(const String *items, int n)
{
  uint32_t h = 2166136261u;
  for(int i = 0; i < n; i++)
  {
    const char *p = items[i].c_str();
    while(*p) { h ^= (uint8_t)(*p++); h *= 16777619u; }
    h ^= 0xFF; h *= 16777619u;   // 行分隔，避免 "ab"+"c" 与 "a"+"bc" 同签
  }
  return(h);
}

static uint32_t sysInfoLastSig = 0;
static bool     sysInfoLastSigValid = false;

// 每秒查一次系统信息页读数：变了就返回 true 触发整屏重绘，没变就不刷。
// 只在系统信息页打开时工作；关页清掉签名，下次打开立刻刷第一帧。
bool netSysInfoTick()
{
  if(!playerSysUi) { sysInfoLastSigValid = false; return(false); }
  static uint32_t lastAt = 0;
  const uint32_t now = millis();
  if(lastAt && (uint32_t)(now - lastAt) < 1000) return(false);
  lastAt = now;

  String items[40];
  int n = 0;
  sysInfoCollect(items, n);          // 慢的 LittleFS 用量已缓存 10 秒，这里很轻
  const uint32_t sig = sysInfoHash(items, n);
  if(sysInfoLastSigValid && sig == sysInfoLastSig) return(false);  // 没变：不碰
  sysInfoLastSig = sig;
  sysInfoLastSigValid = true;
  return(true);                      // 变了：整屏重绘这一帧
}

// R245: 整屏绘制版（打开页面/旋转/关闭那几帧才走），保留原样。
static void drawNetSystemInfo()
{
  drawNetPane("系统信息");

  const int lineH    = 16;
  const int maxLines = 7;
  const int x        = PANE_X + 10;
  const int maxW     = PANE_W - 20;

  String items[40];
  int n = 0;
  sysInfoCollect(items, n);

  spr.setTextColor(TH.text, TH.menu_bg);
  int lines = 0;
  for(int i = sysInfoTop; i < n && lines < maxLines; i++)
    lines += drawTextWrapped(String("- ") + items[i], x + 1,
                             PANE_Y + 28 + lines * lineH,
                             maxW - 4, lineH, maxLines - lines);

  char foot[48];
  snprintf(foot, sizeof(foot), "%d/%d  旋转翻看  点击关闭",
           sysInfoTop + 1, n);
  spr.setTextDatum(TL_DATUM);
  spr.setTextColor(NET_HINT, TH.menu_bg);
  spr.drawString(foot, x, PANE_Y + 150, FONT_SMALL);
}

// R245: 系统信息页局部快刷。以前 R241 每秒让主循环整屏重绘这一页，而这一页
// 有 40 个 String + 中文逐字折行测量 + WiFi/堆 API，160MHz 下实测 600ms，
// 等于每秒把播放主循环堵 0.6 秒 —— 用户看到的"卡卡"。这里只重画右侧 pane
// 文字区（物理屏 tft 直画，绕开 spr 整屏 fillSprite/pushSprite），把每次
// 刷新从 ~600ms 压到几十 ms。打开/旋转/关闭仍走整屏 drawNetSystemInfo()。
static int drawTextWrappedTft(const String &text, int x, int y, int maxW,
                              int lineH, int maxLines)
{
  int line = 0;
  unsigned int i = 0;
  tft.setTextDatum(TL_DATUM);
  while(i < text.length() && line < maxLines)
  {
    if(line == maxLines - 1)
    {
      String rest = text.substring(i);
      rest.trim();
      tft.drawString(fitText(rest, maxW, FONT_SMALL).c_str(), x, y + line * lineH,
                     FONT_SMALL);
      line++;
      break;
    }
    unsigned int fit = i, brk = 0, end = i;
    bool overflow = false;
    while(end < text.length())
    {
      unsigned int next = end;
      do { next++; } while(next < text.length() && ((uint8_t)text[next] & 0xC0) == 0x80);
      if(tft.textWidth(text.substring(i, next).c_str(), FONT_SMALL) > maxW)
      {
        overflow = true;
        break;
      }
      fit = next;
      if(text[next - 1] == ' ' && next >= 4) brk = next;
      end = next;
    }
    if(fit == i)
    {
      do { fit++; } while(fit < text.length() && ((uint8_t)text[fit] & 0xC0) == 0x80);
    }
    else if(overflow && brk > i)
      fit = brk;
    while(fit > i && wrapNoBreakAt(text, fit))
    {
      unsigned int p = fit;
      do { p--; } while(p > i && ((uint8_t)text[p] & 0xC0) == 0x80);
      fit = p;
    }
    String seg = text.substring(i, fit);
    seg.trim();
    tft.drawString(seg.c_str(), x, y + line * lineH, FONT_SMALL);
    line++;
    i = fit;
    while(i < text.length() && text[i] == ' ') i++;
  }
  return(line);
}

void netSysInfoFastTick()
{
  if(!playerSysUi) return;
  if(netPlayScreenOff()) return;
  // 有覆盖弹窗时整屏会重画，交给整屏路径，别和它抢。
  if(enterWaitUi || helpUi || failInfoUi || playerSeekUi || playerMenuUi ||
     playerInfoUi || playerLogUi || holdHintUi || rebootAskActive() ||
     defaultBootAskActive()) return;
  static uint32_t lastAt = 0;
  const uint32_t now = millis();
  if(lastAt && (uint32_t)(now - lastAt) < 1000) return;
  lastAt = now;

  String items[40];
  int n = 0;
  sysInfoCollect(items, n);

  const int lineH = 16, maxLines = 7, x = PANE_X + 10, maxW = PANE_W - 20;
  tft.fillRect(x, PANE_Y + 26, PANE_W - 20, maxLines * lineH + 2, TH.menu_bg);
  tft.setTextColor(TH.text, TH.menu_bg);
  int lines = 0;
  for(int i = sysInfoTop; i < n && lines < maxLines; i++)
    lines += drawTextWrappedTft(String("- ") + items[i], x + 1,
                                PANE_Y + 28 + lines * lineH,
                                maxW - 4, lineH, maxLines - lines);

  char foot[48];
  snprintf(foot, sizeof(foot), "%d/%d  旋转翻看  点击关闭", sysInfoTop + 1, n);
  tft.setTextDatum(TL_DATUM);
  tft.setTextColor(NET_HINT, TH.menu_bg);
  tft.drawString(foot, x, PANE_Y + 150, FONT_SMALL);
}

// 运行日志: the last errors / failures, newest first. Rotating the knob walks
// the list, a click closes it. The buffer lives in PSRAM and is cleared by a
// reboot (the reset reason is shown on the 系统信息 page).
static void drawNetSysLog()
{
  drawNetPane("运行日志");

  const int lineH    = 16;
  // Seven rows: the footer sits at PANE_Y + 150 and an eighth row would
  // overlap it (visible as soon as a log entry wrapped onto a second line).
  const int maxLines = 7;
  const int x        = PANE_X + 10;
  const int maxW     = PANE_W - 20;

  const int total = sysLogCount();
  if(logTop >= total) logTop = total > 0 ? total - 1 : 0;
  if(logTop < 0) logTop = 0;

  spr.setTextColor(TH.text, TH.menu_bg);
  if(total <= 0)
    spr.drawString("还没有错误记录", x, PANE_Y + 40, FONT_SMALL);
  else
  {
    int lines = 0;
    for(int i = logTop; i < total && lines < maxLines; i++)
      lines += drawTextWrapped(String("- ") + String(sysLogLine(i)), x + 1,
                               PANE_Y + 28 + lines * lineH,
                               maxW - 4, lineH, maxLines - lines);
  }

  char foot[48];
  snprintf(foot, sizeof(foot), "%d/%d  旋转翻看  点击关闭",
           total > 0 ? logTop + 1 : 0, total);
  spr.setTextDatum(TL_DATUM);
  spr.setTextColor(NET_HINT, TH.menu_bg);
  spr.drawString(foot, x, PANE_Y + 150, FONT_SMALL);
}

// 播放失败: full details of the file that could not be played, laid out on one
// page so it can be photographed for a bug report. Opened by the desktop when
// NetRadio reports a failure; any click closes it (clickNetPlay).
static void drawNetFailInfo()
{
  const int x = 8, y = 2, w = 304, h = 166;

  spr.fillRoundRect(x, y, w, h, 4, TH.menu_bg);
  spr.drawRoundRect(x, y, w, h, 4, netBorder());
  spr.setTextDatum(TC_DATUM);
  spr.setTextColor(NET_HINT, TH.menu_bg);
  spr.drawString("播放失败", x + w / 2, y + 4, FONT_SMALL);
  spr.drawFastHLine(x + 4, y + 22, w - 8, netBorder());

  String items[6];
  int n = 0;
  items[n++] = String("文件：") +
               (netRadioFailName()[0] ? netRadioFailName() : "未知");
  items[n++] = String("来源：") +
               (netRadioFailSource()[0] ? netRadioFailSource() : "—");
  const uint32_t size = netRadioFailSize();
  items[n++] = String("大小：") + (size ? formatSize(size) : String("未知"));
  items[n++] = String("路径：") +
               (netRadioFailPath()[0] ? netRadioFailPath() : "—");
  items[n++] = String("原因：") +
               (netRadioFailReason()[0] ? netRadioFailReason() : "未知");

  const int lineH = 16;
  const int maxLines = 7;
  spr.setTextColor(NET_HINT, TH.menu_bg);
  int lines = 0;
  for(int i = 0; i < n && lines < maxLines; i++)
    lines += drawTextWrapped(String("- ") + items[i], x + 13,
                             y + 28 + lines * lineH,
                             w - 26, lineH, maxLines - lines);

  spr.setTextDatum(TL_DATUM);
  spr.setTextColor(NET_HINT, TH.menu_bg);
  spr.drawString("点击编码器关闭", x + 12, y + 150, FONT_SMALL);
}

//
// Samba/WebDAV file browser, drawn in the desktop's right pane (NetShare).
// Rotation walks the list, a click enters a directory or plays a file, the
// implicit ".." row goes up one level, a 0.4 s hold release
// goes back.
//
// 画列表期间持锁：后台换表会释放旧条目的名字指针，不持锁会偶发 panic，
// 表现就是「进 WebDAV 目录崩一次、重启后又正常」（R93）。
struct NetEntriesGuard
{
  // R647 审查修复（H5）：R461/R511 后 netShareLock() 500ms 超时返回 false
  // （未持锁），构造必须记下结果（R535 只修了 entriesAdopt 一处，这里漏了）。
  // drawNetSharePane 用 ok 判断本帧要不要遍历列表——超时后无锁遍历 entries
  // 撞上后台换表释放旧条目，正是 R93 注释自证的「进 WebDAV 目录偶发 panic」
  // UAF 窗口。
  bool ok;
  NetEntriesGuard() : ok(netShareLock()) {}
  ~NetEntriesGuard() { if(ok) netShareUnlock(); }
};

// R139：三个协议进入浏览后，标题用「分组名（连接名）/目录或歌单」，不再写
// 协议名（WebDAV 浏览）。没选过连接（比如网页直接配的旧单份配置）时返回空串，
// 由调用方退回协议名。
static String ncActiveName(int kind)
{
  const int n = ncCount(kind);
  const int i = ncActive(kind);
  if(n > 0 && i >= 0 && i < n) return(String(ncName(kind, i)));
  return(String(""));
}

static void drawNetSharePane()
{
  NetEntriesGuard lockEntries;
  const bool smb = (netShareActiveBackend() == NETSHARE_SMB);

  // 标题：分组名 + 当前目录；列表被回收时不画残留路径（R54）。
  {
    String title = ncActiveName(smb ? NC_KIND_SMB : NC_KIND_DAV);
    if(!title.length()) title = smb ? "Samba" : "WebDAV";
    if(netShareListValid())
    {
      String p = String(netShareCurPath());
      if(p.length() > 1 && p.endsWith("/")) p.remove(p.length() - 1);
      if(smb)
      {
        // SMB 的 curPath 是相对共享目录的，把共享名补进标题。
        title += "/";
        title += netShareSmbShare();
        if(p != "/") title += p;
      }
      else if(p.length() > 1)
        title += p;
      else
      {
        // WebDAV 根目录：用地址最后一段当文件夹名（…/mp3/ → /mp3）。
        String u = String(netShareDavUrl());
        while(u.endsWith("/")) u.remove(u.length() - 1);
        const int slash = u.lastIndexOf('/');
        String last = (slash >= 0) ? u.substring(slash) : String("");
        if(last.length() > 1) title += last;
        else title += "/";
      }
    }
    drawNetPane(fitText(title, PANE_W - 40, FONT_SMALL).c_str());
  }

  // 后台任务正在重写 entries/curPath:只画提示,绝不并发读取列表。
  if(shareLoading)
  {
    paneText("读取中…", paneRows[2], TH.menu_item);
    return;
  }

  // R647 审查修复（H5）：entriesMutex 500ms 超时未持锁（R511 日志实证真实
  // 出现过），说明另一任务正持锁换表：本帧跳过列表遍历，画一行「…忙」占位
  // 下一帧再试。标题区保持原样（其访问器只读 browseBusy 标志，不碰条目
  // 指针），绝不无锁读 entries。
  if(!lockEntries.ok)
  {
    paneText("…忙", paneRows[2], TH.menu_item);
    return;
  }

  // Keep the page and the cursor inside the listing (the directory may have
  // been reopened since they were set).
  const int pages =
    (netShareEntryCount() + SHARE_PAGE_SIZE - 1) / SHARE_PAGE_SIZE;
  if(pages <= 0) sharePage = 0;
  else if(sharePage >= pages) sharePage = pages - 1;

  const int rows = shareRowCount();
  if(rows <= 0) shareCursor = 0;
  else if(shareCursor >= rows) shareCursor = rows - 1;

  // 诊断：每次列表内容变化只记一行，崩溃在“界面列表”之后时用它定位。
  {
    static uint32_t drawnSerial = 0xFFFFFFFFu;
    const uint32_t s = netShareSerial();
    if(s != drawnSerial)
    {
      drawnSerial = s;
      sysLog("dbg", "画列表 行%d 项%d", rows, netShareEntryCount());
    }
  }

  // Current share path is already part of the title above (R139).

  if(rows == 0)
  {
    // 「载入过但为空」和「列表已被回收」是两回事，别都写成目录为空。
    // R420: 连接失败时直接把原因显示在列表页（以前只有刚点连接时一闪而过的
    // hint，回头看列表页只剩「未打开目录」，查不出是 403 还是别的）。
    const char *why = netShareListValid() ? nullptr : netShareLastError();
    if(why && why[0])
    {
      char whyLine[48];
      snprintf(whyLine, sizeof(whyLine), "连接失败：%s", why);
      paneText(whyLine, paneRows[1], TH.menu_item);
    }
    else
      paneText(netShareListValid() ? "目录为空" : "未打开目录",
               paneRows[1], TH.menu_item);
    return;
  }

  // Seven-row window around the cursor, no wrap-around.
  int first = shareCursor - 3;
  if(first < 0) first = 0;
  if(first + 7 > rows) first = (rows > 7) ? rows - 7 : 0;

  // 正在播放的共享文件（已转为浏览路径形式），每帧只算一次。
  const String playingPath(netSharePlayingPath());

  for(int i = 0; i < 7 && first + i < rows; i++)
  {
    const int idx = first + i;
    const int y = paneRows[i];
    const bool selected = (idx == shareCursor);
    int entry = -1;
    const int kind = shareRowKind(idx, &entry);

    if(selected)
      spr.fillRect(PANE_X + 3, y - 2, PANE_W - 6, 16, TH.menu_hl_bg);

    char label[96];
    if(kind == 1) strlcpy(label, "..", sizeof(label));
    else if(kind == 2)
      strlcpy(label, shareHasPrevPage() ? "上一页（继续旋转）"
                                        : "上一页（转到最后）",
              sizeof(label));
    else if(kind == 3)
      strlcpy(label, shareHasNextPage() ? "下一页（继续旋转）"
                                        : "下一页（转到最前）",
              sizeof(label));
    else snprintf(label, sizeof(label), "%s%s", netShareEntryName(entry),
                  netShareEntryIsDir(entry) ? "/" : "");

    // 正在播放：文件本身和它所在的文件夹显示绿色。
    bool onAir = false;
    if(kind == 0 && entry >= 0 && playingPath.length())
    {
      String full = String(netShareCurPath());
      if(!full.endsWith("/")) full += "/";
      full += netShareEntryName(entry);
      if(netShareEntryIsDir(entry))
        onAir = playingPath.startsWith(full + "/");
      else
        onAir = (playingPath == full);
    }

    // Only the selected row scrolls; the others are truncated (CPU friendly).
    // 文件夹行和文件行都左对齐（和 Subsonic 曲目列表一致）；播放三角占左端
    // PANE_X+6..13，正文从 +16 起，避免色块压住首字。
    const bool tri = (onAir && entry >= 0 && !netShareEntryIsDir(entry));
    paneMarquee(String(label), y, tri ? PANE_W - 30 : PANE_W - 18,
                selected ? TH.text
                         : (onAir ? NET_ROW_GREEN
                                  : (kind >= 2 ? NET_HINT : TH.freq_hl_sel)),
                selected ? TH.menu_hl_bg : TH.menu_bg, selected,
                tri ? PANE_X + 16 : PANE_X + 8);

    // Playing marker: shown as well when the row is selected (its text then
    // uses the normal colour), so the item on air is still recognisable.
    if(tri)
      spr.fillTriangle(PANE_X + 6, y + 3, PANE_X + 6, y + 13, PANE_X + 13,
                       y + 8, netRadioPaused() ? NET_ICON_PAUSE : NET_ICON_PLAY);
  }

  drawNetScrollBar(PANE_X + PANE_W - 6, 42, 112, first, 7, rows);
}

//
// 播客 first level: the subscriptions (groups). selectable=false is the
// desktop preview, where the knob still walks the source column.
//
static void drawPodcastFeedList(bool selectable)
{
  const int total = podcastFeedCount();
  drawNetPane("播客");

  char pg[24];
  snprintf(pg, sizeof(pg), "%d 个订阅", total);
  spr.setTextDatum(TR_DATUM);
  spr.setTextColor(TH.menu_item, TH.menu_bg);
  spr.drawString(pg, PANE_X + PANE_W - 26, PANE_Y + 4, FONT_SMALL);

  if(total == 0)
  {
    paneText("没有订阅", paneRows[3], NET_HINT);
    paneText("在网页 /netradio 添加 组名,URL", paneRows[4], NET_HINT);
    return;
  }

  if(podcastCursor < 0) podcastCursor = 0;
  if(podcastCursor >= total) podcastCursor = total - 1;

  int first = podcastCursor - 3;
  if(first < 0) first = 0;
  if(first + 7 > total) first = (total > 7) ? total - 7 : 0;

  // Ask the background prober for counts. R360: 只探测光标上一条 / 当前条 / 下一条
  // 共 3 条，不再探测整页 7 行——每个探测要下一次 RSS 头或整篇，太多并发任务
  // 抢并发连接会让正在播放的音频卡。其他订阅的集数标记为待探测但不排队，
  // 光标转过去时自然会轮到它们。
  if(selectable)
  {
    int want[3];
    int cnt = 0;
    for(int di = -1; di <= 1; di++)
    {
      const int k = podcastCursor + di;
      if(k >= 0 && k < total && podcastFeedItemCount(k) == -1)
        want[cnt++] = k;
    }
    podcastRequestCounts(want, cnt);
  }

  for(int i = 0; i < 7 && first + i < total; i++)
  {
    const int idx = first + i;
    const int y = paneRows[i];
    const bool sel = selectable && (idx == podcastCursor);
    if(sel)
      spr.fillRect(PANE_X + 3, y - 2, PANE_W - 6, 16, TH.menu_hl_bg);

    // "N集" once known, 读取中… while the background probe downloads it, a
    // retry counter while it fails and retries, 网络或连接不正常 after five
    // failures (no more retries this uptime).
    char label[96];
    const int items = podcastFeedItemCount(idx);
    const int fails = podcastFeedCountFails(idx);
    if(items >= 0)
      snprintf(label, sizeof(label), "%s  %d集", podcastFeedName(idx), items);
    else if(items == -2)
      snprintf(label, sizeof(label), "%s  网络或连接不正常", podcastFeedName(idx));
    else if(podcastFeedCountPending(idx) && fails > 0)
      snprintf(label, sizeof(label), "%s  读取中…（重试 %d/%d）",
               podcastFeedName(idx), fails, PODCAST_COUNT_RETRIES);
    else if(podcastFeedCountPending(idx))
      snprintf(label, sizeof(label), "%s  读取中…", podcastFeedName(idx));
    else
      snprintf(label, sizeof(label), "%s  未读取", podcastFeedName(idx));

    // The subscription that is streaming right now is green, the same way the
    // left source column marks the source in use.
    const bool onAir = (netRadioState() == NETRADIO_PLAYING) &&
                       (netRadioFileOwner() == NETRADIO_OWNER_PODCAST) &&
                       (podcastPlayingFeed() == idx);
    paneMarquee(String(label), y, PANE_W - 16,
                sel ? TH.text : (onAir ? NET_ROW_GREEN : TH.freq_hl_sel),
                sel ? TH.menu_hl_bg : TH.menu_bg, sel);
  }

  drawNetScrollBar(PANE_X + PANE_W - 6, 42, 112, first, 7, total);
}

//
// 播客: a 100-episode page from the selected RSS feed. The 上一页 / 下一页 rows
// sit above and below the episodes and wrap around, the same as the browser.
//
static void drawPodcastPane()
{
  if(podcastLevel == 0)
  {
    drawPodcastFeedList(true);
    return;
  }

  const int total = podcastCount();
  const int pages = (total + PODCAST_PAGE_SIZE - 1) / PODCAST_PAGE_SIZE;
  if(pages <= 0) podcastPage = 0;
  else if(podcastPage >= pages) podcastPage = pages - 1;

  const int rows = podcastEpisodeRowCount();
  if(rows <= 0) podcastCursor = 0;
  else if(podcastCursor >= rows) podcastCursor = rows - 1;
  if(podcastCursor < 0) podcastCursor = 0;

  // R143：列表页只显示自己的标题。播放状态条（编码/码率/信号/音量）属于
  // 播放器页，之前这里在播放时把它顶上来，会把“播客”标题挤掉。
  drawNetPane("播客");

  char pg[16];
  snprintf(pg, sizeof(pg), "%d/%d", podcastPage + 1, pages > 0 ? pages : 1);
  spr.setTextDatum(TR_DATUM);
  spr.setTextColor(TH.menu_item, TH.menu_bg);
  spr.drawString(pg, PANE_X + PANE_W - 26, PANE_Y + 4, FONT_SMALL);

  if(total == 0)
  {
    paneText("没有节目，点按重新拉取", paneRows[3], NET_HINT);
    return;
  }

  int first = podcastCursor - 3;
  if(first < 0) first = 0;
  if(first + 7 > rows) first = (rows > 7) ? rows - 7 : 0;

  for(int i = 0; i < 7 && first + i < rows; i++)
  {
    const int row = first + i;
    const int y = paneRows[i];
    const bool sel = (row == podcastCursor);
    if(sel)
      spr.fillRect(PANE_X + 3, y - 2, PANE_W - 6, 16, TH.menu_hl_bg);

    int item = -1;
    const int kind = podcastEpisodeRowKind(row, &item);
    char label[PODCAST_TITLE_LEN + 32];
    if(kind == 3)
      // R-20261202：排序按钮，文字就是当前顺序，点一下翻转（蜻蜓FM下载列表风格）。
      strlcpy(label, podcastIsDesc() ? "章节 倒叙（点击换序）"
                                     : "章节 正序（点击换序）",
              sizeof(label));
    else if(kind == 1)
      strlcpy(label, podcastPage > 0 ? "上一页（继续旋转）"
                                     : "上一页（转到最后）",
              sizeof(label));
    else if(kind == 2)
      strlcpy(label, podcastPage + 1 < pages ? "下一页（继续旋转）"
                                             : "下一页（转到最前）",
              sizeof(label));
    else
    {
      // 序号跟随排序显示：倒叙时第一集出现在列表末尾，编号也要跟着翻转。
      const int shown = podcastIsDesc() ? (total - item) : (item + 1);
      snprintf(label, sizeof(label), "%d. %s", shown, podcastTitle(item));
    }

    // The episode on air is green with the same play / pause marker as the
    // station list; it follows the queue when the next episode starts.
    const bool episodeOnAir =
      (kind == 0 && item >= 0 && netRadioState() != NETRADIO_IDLE &&
       netRadioFileOwner() == NETRADIO_OWNER_PODCAST &&
       podcastPlaying() == item);

    uint16_t fg = TH.freq_hl_sel;
    if(sel) fg = TH.text;
    else if(episodeOnAir) fg = NET_ROW_GREEN;
    else if(kind) fg = NET_HINT;

    // Wider left margin keeps the marker clear of a long, centred title.
    paneMarquee(String(label), y, kind == 0 ? PANE_W - 30 : PANE_W - 16,
                fg, sel ? TH.menu_hl_bg : TH.menu_bg, sel);

    if(episodeOnAir)
    {
      const uint16_t ic = netRadioPaused() ? NET_ICON_PAUSE : NET_ICON_PLAY;
      if(netRadioPaused())
      {
        spr.fillRect(PANE_X + 7, y + 3, 2, 9, ic);
        spr.fillRect(PANE_X + 11, y + 3, 2, 9, ic);
      }
      else
        spr.fillTriangle(PANE_X + 7, y + 3, PANE_X + 7, y + 12, PANE_X + 14,
                         y + 8, ic);
    }
  }

  drawNetScrollBar(PANE_X + PANE_W - 6, 42, 112, first, 7, rows);
}

//
// Subsonic browser: a 7-row window. Level 0 lists the playlists, level 1 the
// tracks of the playlist that was opened. Rotation walks the rows, a click
// opens the playlist / plays the track, a 0.4 s hold release goes back.
//
static void drawSubsonicPane()
{
  const int rows = (subsonicLevel == 0) ? subsonicPlaylistCount()
                                        : subsonicTrackCount();
  if(subsonicCursor >= rows) subsonicCursor = rows > 0 ? rows - 1 : 0;

  // R139：标题同样是「分组名/歌单」，没选过连接时退回 "Subsonic"。
  String headText = ncActiveName(NC_KIND_SUB);
  if(headText.length()) headText += "/";
  headText += (subsonicLevel == 0) ? String("歌单")
                                   : String(subsonicPlaylistName(subsonicPlaylist));
  // Leave room for the entry count in the header's right corner.
  drawNetPane(fitText(headText, PANE_W - 40, FONT_SMALL).c_str());

  // Entry count in the header's right corner (before the Wi-Fi badge).
  spr.setTextDatum(TR_DATUM);
  spr.setTextColor(TH.menu_item, TH.menu_bg);
  spr.drawString(String(rows).c_str(), PANE_X + PANE_W - 26, PANE_Y + 4,
                 FONT_SMALL);

  if(rows == 0)
  {
    paneText(subsonicLevel == 0 ? "歌单为空" : "曲目为空",
             paneRows[3], NET_HINT);
    return;
  }

  int first = subsonicCursor - 3;
  if(first < 0) first = 0;
  if(first + 7 > rows) first = (rows > 7) ? rows - 7 : 0;

  for(int i = 0; i < 7 && first + i < rows; i++)
  {
    const int idx = first + i;
    const int y = paneRows[i];
    const bool sel = (idx == subsonicCursor);
    if(sel)
      spr.fillRect(PANE_X + 3, y - 1, PANE_W - 6, 16, TH.menu_hl_bg);

    const char *label = (subsonicLevel == 0) ? subsonicPlaylistName(idx)
                                             : subsonicTrackTitle(idx);
    // 正在推流的曲目整行绿色（和另外两处列表规则一致）。
    const bool onAir = (subsonicLevel == 1 && idx == subsonicPlayingTrack() &&
                        netRadioState() != NETRADIO_IDLE && netRadioCurrent() < 0);
    // 曲名左对齐（居中会把长标题左右都裁掉）；onAir 的三角占左端
    // PANE_X+6..13，正文从 +16 起，避免色块压住首字（R78）。
    paneMarquee(String(label), y, onAir ? PANE_W - 30 : PANE_W - 18,
                sel ? TH.text : (onAir ? NET_ROW_GREEN : TH.freq_hl_sel),
                sel ? TH.menu_hl_bg : TH.menu_bg, sel,
                onAir ? PANE_X + 16 : PANE_X + 8);

    if(onAir)
      spr.fillTriangle(PANE_X + 6, y + 3, PANE_X + 6, y + 13, PANE_X + 13,
                       y + 8, netRadioPaused() ? NET_ICON_PAUSE : NET_ICON_PLAY);
  }

  drawNetScrollBar(PANE_X + PANE_W - 6, 42, 112, first, 7, rows);
}

// 6×10 的小喇叭图标：左侧箱体 + 向右张开的号角，颜色跟正文一致。
template <typename G>
static void drawSpeakerGlyph(G &g, int x, int y, uint16_t color)
{
  g.fillRect(x, y + 7, 2, 5, color);                                  // 箱体
  g.fillTriangle(x + 2, y + 9, x + 5, y + 5, x + 5, y + 14, color);   // 号角
}

//
// 网络收音机 station list: the stream details (state, codec/bitrate, Wi-Fi)
// stay in the upper part of the pane, the stations scroll underneath.
// Compact stream strip shown in the pane header: AAC/64k/-55dB/🔊30.
// `reserve` keeps the right-hand corner free (the Wi-Fi icon sits there on the
// player page; the podcast list pins its page number there).
// 生成顶部那条播放信息串（编码/码率/信号/音量），放不下时从右往左丢字段。
// 返回保留的字段数：4 表示音量也在（由调用方单独画小喇叭），其余为 1..3。
static int buildStreamText(char *line, size_t len, int maxW, bool forCompare)
{
  // R401(b403): 重连空窗期（PLAYING 但码率还没解析出来）显示「连接中」，
  // 不再是难看的 UNKNOWN/--。真正在播（br>0）时照常显示 MP3/320k 等。
  const bool inGap = netRadioBitRate() == 0 &&
                     netRadioState() == NETRADIO_PLAYING;
  char codec[16];
  if(inGap)
    strlcpy(codec, "连接中", sizeof(codec));
  else
  {
    const char *c = netRadioCodecName();
    strlcpy(codec, (c && c[0]) ? c : "---", sizeof(codec));
    for(char *p = codec; *p; p++)
      if(*p >= 'a' && *p <= 'z') *p = *p - 'a' + 'A';
  }

  char rate[12] = "---";
  if(netRadioBitRate())
    snprintf(rate, sizeof(rate), "%luk",
             (unsigned long)displayKbps(netRadioBitRate()));

  char db[12] = "";
  // R404(b406): 局刷比较时用固定占位，RSSI 每 1~2dB 的抖动不再被当成
  // 「状态条文字变了」而整条擦掉重画（那是 MP3/码率位置打闪的根因）。
  // 真要画到屏幕上时仍取实时信号；整屏重画也会带上最新值。
  if(forCompare) strlcpy(db, "--dB", sizeof(db));
  else if(WiFi.isConnected()) snprintf(db, sizeof(db), "%ddB", WiFi.RSSI());

  char vol[8];
  snprintf(vol, sizeof(vol), "%u", (unsigned)netRadioVolume());

  // One line with slash separators so each field is easy to tell apart:
  //   AAC/64k/-56dB/🔊30
  // R405: 裁剪优先级改成「音量 → 码率 → 编码」，WiFi 信号(db)最后才丢。
  // 原先从右往左裁，db 第二个就被丢，用户看到「WiFi 图标/信号被挤没了」。
  // 显示顺序仍是 codec/rate/db/vol，只是宽度不够时先牺牲别的字段。
  const char *parts[4] = {codec, rate, db[0] ? db : "--dB", vol};
  const int volIconW = 6, volGap = 5;     // 小喇叭 6px，与数字之间留 5px
  const int dropSeq[3] = {3, 1, 0};       // 依次丢：音量、码率、编码；db(2)保留
  bool keep[4] = {true, true, true, true};
  int tw = 0;
  for(int step = 0; step < 4; step++)
  {
    int l = 0;
    line[0] = 0;
    bool first = true;
    for(int i = 0; i < 4; i++)
    {
      if(!keep[i]) continue;
      if(i == 3) break;              // 音量段不拼字符串，最后单独画图标
      if(!first) line[l++] = '/';
      line[l] = 0;
      l += snprintf(line + l, len - l, "%s", parts[i]);
      first = false;
    }
    tw = spr.textWidth(line, FONT_SMALL);
    if(keep[3])                      // 音量还在：额外算 / + 喇叭 + 间隔 + 数字
      tw += spr.textWidth("/", FONT_SMALL) + volIconW + volGap +
            spr.textWidth(vol, FONT_SMALL);
    if(tw <= maxW || step == 3) break;
    keep[dropSeq[step]] = false;
  }
  return keep[3] ? 4 : 3;            // 4=还要画音量段；3=只画上面的字符串
}

// R399(b403): 整屏(spr)与局刷(tft)共用同一套坐标/文字绘制，
// 杜绝两条路径算出的 x 不一致导致并发数字/文字叠字(25/55)。
// R404(b406): 把「布局计算」与「绘制」拆开——路数升降时只刷数字+图标那一小块，
// MP3/码率文字区不再被整条擦掉重画（那是状态条打闪的根因）。
struct StreamStripGeom
{
  char line[64];       // 编码/码率/信号/音量文字（喇叭单独画）
  char laneTxt[3];     // 并发路数 1~5
  bool showLane;       // R430: 是否画并发数字（有并发流才画；纯直连/未播放不画）
  bool laneDirect;     // 并发来源标记（直连版恒 true）
  bool rangeOk;        // R604/R605: false=源不支持分片，红叉直接覆盖在并发数字上
  int n;               // 4=带音量喇叭，3=不带
  int glyphX;          // 数字+图标这一小块的最左端
  int glyphW;          // 这一小块宽度
  int numRight;        // 数字右端（TR_DATUM）
  int crossX;          // R605: 红叉左端（数字自身宽度内居中）；不画叉时无效
  int iconX;           // 播放/暂停图标左端
  int textX;           // 文字起点
};

template <typename G>
static StreamStripGeom streamStripGeom(G &g, int reserve)
{
  StreamStripGeom s;
  s.n = buildStreamText(s.line, sizeof(s.line), PANE_W - reserve - 16 - 13);

  char vol[8];
  snprintf(vol, sizeof(vol), "%u", (unsigned)netRadioVolume());
  const int volIconW = 6, volGap = 5;
  int tw = g.textWidth(s.line, FONT_SMALL);
  if(s.n == 4)
    tw += g.textWidth("/", FONT_SMALL) + volIconW + volGap +
          g.textWidth(vol, FONT_SMALL);

  const int iconW = 7;
  // R433: 并发数字由 netLaneDisplay() 决定（直连版恒不显示），只留播放图标
  // +文字。整屏(spr)与局刷(tft)共用 netLaneDisplay()，像素一致。
  int lanes = 0;
  bool laneDirect = false;
  bool rangeOk = true;
  s.showLane = netLaneDisplay(lanes, laneDirect, &rangeOk);
  s.laneDirect = laneDirect;
  s.rangeOk = rangeOk;
  if(s.showLane) snprintf(s.laneTxt, sizeof(s.laneTxt), "%d", lanes);
  else           s.laneTxt[0] = '\0';

  // R408(b412): 按真实几何逐段推，数字/图标/文字不再多算 laneW。
  // R420(b420): 数字→播放图标隔 3px；图标→MP3 文字仍保持 1px。
  // R430: 不显示数字时，laneW/laneGap 都按 0 算，整条(图标+文字)仍居中，
  // 且数字区不参与擦除，杜绝「直连时残留旧数字」。
  //   数字左端 = x；数字右端 = x+laneW；(3px) 图标左端 = 数字右端+3；
  //   图标宽 7；(1px) 文字左端 = 图标右端+1。
  const int laneGap = 3, gIcon = 1;
  const int laneW = s.showLane ? g.textWidth(s.laneTxt, FONT_SMALL) : 0;
  // R605/R611: 红叉直接覆盖在并发数字上，不再占右侧额外宽度。
  // glyphW 与没有红叉时完全一致，图标/文字位置不因叉出现而移动。
  const int gap   = s.showLane ? laneGap : 0;
  s.glyphW = laneW + gap + iconW + gIcon;
  const int total = s.glyphW + tw;
  // 在「可用区」里动态居中——左边留 6px 不压框，右边留 17px
  // 给右上角 WiFi 图标（可见左沿 PANE_X+PANE_W-16）。
  const int availX = PANE_X + 6;
  const int availW = PANE_W - 6 - 17;
  const int cx = availX + availW / 2;
  int x = cx - total / 2;
  s.glyphX = x;                         // 小块擦除起点
  s.numRight = x + laneW;               // 数字右端（TR_DATUM）
  // R605/R611: 6px 红叉在数字自身宽度内居中，直接压在并发数字上（1 或 2）。
  s.crossX = s.glyphX + (laneW > 6 ? (laneW - 6) / 2 : 0);
  s.iconX = s.numRight + gap;           // 图标左端（有数字时离 3px）
  s.textX = s.iconX + iconW + gIcon;    // 文字左端，离图标 1px
  return s;
}

// 只画「并发数字 + 播放图标」这一小块；eraseFirst=true 时先擦净这一小块。
// 文字区（MP3/码率/信号）一根手指都不碰，路数升降就不会看到整条状态条闪。
template <typename G>
static void drawLaneGlyphOn(G &g, int y, const StreamStripGeom &s, bool eraseFirst)
{
  const bool playing = (netRadioState() == NETRADIO_PLAYING) &&
                       !netRadioPaused();
  if(eraseFirst) g.fillRect(s.glyphX, y, s.glyphW, 13, TH.menu_bg);

  // R430: 纯直连/未播放(showLane=false)不画并发数字，只留播放图标。
  if(s.showLane)
  {
    g.setTextDatum(TR_DATUM);
    // 并发数字配色（直连版恒不显示，仅保留分支）。
    g.setTextColor(s.laneDirect ? (uint16_t)NET_LANE_DIRECT : (uint16_t)NET_LANE_TUNNEL,
                   TH.menu_bg);
    g.drawString(s.laneTxt, s.numRight, y, FONT_SMALL);
    // R604/R605/R611: 源不支持 Range 分片 → 红叉直接画在并发数字上面
    // 提示该源回整段；叉在数字之后绘制，保证可见。
    if(!s.rangeOk)
    {
      const int cx = s.crossX, cy = y + 7;
      g.drawLine(cx,     cy - 3, cx + 6, cy + 3, (uint16_t)NET_ROW_RED);
      g.drawLine(cx + 6, cy - 3, cx,     cy + 3, (uint16_t)NET_ROW_RED);
    }
  }

  const uint16_t iconColor = playing ? NET_ICON_PLAY : NET_ICON_PAUSE;
  if(playing)
    g.fillTriangle(s.iconX, y + 3, s.iconX, y + 12, s.iconX + 7, y + 7, iconColor);
  else
  {
    g.fillRect(s.iconX + 1, y + 3, 2, 9, iconColor);
    g.fillRect(s.iconX + 4, y + 3, 2, 9, iconColor);
  }
}

template <typename G>
static void drawStreamStripOn(G &g, int y, int reserve)
{
  const StreamStripGeom s = streamStripGeom(g, reserve);
  drawLaneGlyphOn(g, y, s, false);   // 与局刷共用同一套数字/图标坐标

  char vol[8];
  snprintf(vol, sizeof(vol), "%u", (unsigned)netRadioVolume());
  const int volIconW = 6, volGap = 5;

  g.setTextDatum(TL_DATUM);
  g.setTextColor(TH.text, TH.menu_bg);
  g.drawString(s.line, s.textX, y, FONT_SMALL);
  if(s.n == 4)
  {
    int x = s.textX + g.textWidth(s.line, FONT_SMALL);
    g.drawString("/", x, y, FONT_SMALL);
    x += g.textWidth("/", FONT_SMALL);
    drawSpeakerGlyph(g, x, y, TH.text);   // 小喇叭代替原来的“音”字
    x += volIconW + volGap;
    g.drawString(vol, x, y, FONT_SMALL);
  }
}

// R399(b403): 保留原整屏入口（画到 spr）。
static void drawStreamStrip(int y, int reserve)
{
  drawStreamStripOn(spr, y, reserve);
}

// R399(b403): 局刷入口（画到物理屏 tft），与整屏共用 drawStreamStripOn。
static void drawStreamStripToTft(int y, int reserve)
{
  drawStreamStripOn(tft, y, reserve);
}

// R404(b406): 路数变化时只刷「数字+图标」小块，不擦整条状态条。
static void drawLaneGlyphToTft(int y, int reserve)
{
  drawLaneGlyphOn(tft, y, streamStripGeom(tft, reserve), true);
}

// R166：当前这张列表页是不是这次点播的来源页（分组号要一致），并且还在放
// （暂停也算）。不是来源页就不画信息条，列表页继续显示自己的标题。
static bool stripOnListPage(uint8_t src, int group)
{
  if(stripSrc != src) return false;
  if(group >= 0 && stripSrcGroup != group) return false;
  return(netRadioState() != NETRADIO_IDLE);
}

// R708: 列表页稳态局刷。网络电台在列表页后台播（点播不再跳播放器页）时，
// 主循环已切断 60ms 动画定时器 → needRedraw → 整屏 drawScreen 的链路，
// 动态元素全部改由这里直画到 tft，稳态一帧整屏都不画：
//   ① 顶部信息条（编码/码率/信号/音量/并发数）：与整屏共用 drawStreamStripOn，
//      文本/路数变化才整条擦净重画，2s 探测一次，不打闪；
//   ② 选中行长标题滚动：用 paneMarquee() 记下的 MarqueeSnap 复刻同一 shift
//      算法与 clip 区，经 PSRAM 小 sprite 一次 pushSprite 推屏，无擦除空窗。
// 整屏 drawNetPlayDesktop() 开头会作废快照，切页不会把旧行画到新页。
// 内部堆(SRAM) 零新增容量；外部堆(PSRAM) 仅一个 314x18 的小 sprite（约 11KB，
// 与既有 titleBuf 同量级），不碰 InBuff/台表/队列/任务栈/取流。

// 当前这张已进入的列表页是否真画了信息条（预览页不画，局刷也不能画）。
static bool netPlayListStripActive()
{
  if(stationUi) return(stripOnListPage(STRIP_SRC_RADIO_ST, stationGroup));
  if(qtfmUi && qtfmLevel == 1)
    return(stripOnListPage(STRIP_SRC_QT_STATION, qtfmGroup));
  if(recentUi) return(stripOnListPage(STRIP_SRC_RECENT, -1));
  if(favUi)   return(stripOnListPage(STRIP_SRC_FAV, -1));
  return(false);
}

static void netPlayListStripFast()
{
  if(!netPlayListStripActive()) return;
  const int reserve = 26;              // 与列表页 drawStreamStrip(PANE_Y+2, 26) 一致
  const int y = PANE_Y + 2;

  // 与播放页 netPlayLaneFastTick() 同一套门控：路数/文本变化或 2s 探测才刷。
  static int lastLanes = -1;
  static bool lastShowLane = false, lastRangeOk = true;
  static char lastStrip[64] = "";
  static uint32_t lastProbe = 0;
  int lanes = 0;
  bool laneDirect = false, rangeOk = true;
  const bool showLane = netLaneDisplay(lanes, laneDirect, &rangeOk);
  const bool lanesChanged = (lanes != lastLanes);
  const bool modeChanged = (showLane != lastShowLane) ||
                           (showLane && rangeOk != lastRangeOk);
  const bool due = (uint32_t)(millis() - lastProbe) >= 2000;
  if(!lanesChanged && !modeChanged && !due) return;
  lastProbe = millis();

  char cur[64];
  buildStreamText(cur, sizeof(cur), PANE_W - reserve - 16 - 13, true);
  const bool textChanged = (strcmp(cur, lastStrip) != 0);
  if(!lanesChanged && !modeChanged && !textChanged) return;

  lastLanes = lanes;
  lastShowLane = showLane;
  lastRangeOk = rangeOk;
  strlcpy(lastStrip, cur, sizeof(lastStrip));
  // R407: 擦除右边界止于 PANE_X+PANE_W-17，右上角 WiFi 图标不被局刷擦掉。
  tft.fillRect(PANE_X + 4, y, PANE_W - 21, 13, TH.menu_bg);
  drawStreamStripToTft(y, reserve);
}

static void netPlayListMarqueeFast()
{
  if(!s_marqueeSnap.valid) return;
  const MarqueeSnap &s = s_marqueeSnap;
  if(s.tw <= s.maxW) return;

  // 与 paneMarquee() 完全一致的 shift 算法（dist/speed/pause/cycle）
  const int dist = s.tw - s.maxW + 10;
  const uint32_t speed = 40, pause = 900;
  const uint32_t cycle = (uint32_t)dist * speed + pause * 2;
  const uint32_t t = millis() % cycle;
  int shift = 0;
  if(t >= pause)
  {
    shift = (t - pause) / speed;
    if(shift > dist) shift = dist;
  }
  if(shift == s_marqueeLastShift) return;

  const int x = (s.leftX > 0) ? (s.leftX - shift) : (PANE_CX - s.tw / 2 - shift);
  const int clipX = PANE_X + 3, clipY = s.y - 1;
  const int clipW = PANE_W - 6, clipH = 18;
  // R408 范式：先在内存小缓冲里把"擦旧 + 画新"整块做好，再一次 pushSprite
  // 推屏，物理屏上没有擦除空窗。这里用透明色而非整块填 bg —— 列表行左侧
  // PANE_X+6..14 有播放三角、右侧有状态图标，整块覆盖会把它们抹掉；只有
  // "旧文字矩形"和"新文字"两处不透明会被推上去，与整屏 paneMarquee 一致。
  static LGFX_Sprite rowBuf(&tft);
  static bool bufReady = false;
  if(!bufReady)
  {
    rowBuf.setPsram(true);
    rowBuf.createSprite(clipW, clipH);
    bufReady = (rowBuf.getBuffer() != nullptr);
  }
  if(!bufReady) return;
  const uint16_t TRANS = 0x0001;   // RGB565 近黑，主题背景不使用
  rowBuf.fillSprite(TRANS);
  if(s_marqueeLastShift >= 0)
  {
    const int prev = s_marqueeLastShift;
    const int px = (s.leftX > 0) ? (s.leftX - prev)
                                 : (PANE_CX - s.tw / 2 - prev);
    rowBuf.fillRect(px - clipX, 0, s.tw, clipH, s.bg);   // 擦掉上一帧文字
  }
  s_marqueeLastShift = shift;
  rowBuf.setClipRect(0, 0, clipW, clipH);
  rowBuf.setTextDatum(TL_DATUM);
  rowBuf.setTextColor(s.fg, s.bg);
  rowBuf.drawString(s.text.c_str(), x - clipX, s.y - clipY, FONT_SMALL);
  rowBuf.clearClipRect();
  rowBuf.pushSprite(&tft, clipX, clipY, TRANS);
}

void netPlayListFastTick()
{
  if(!netPlaySteadyLocalOk()) return;
  if(playerUi) return;              // 播放页由既有 FastTick 组负责
  netPlayListStripFast();
  netPlayListMarqueeFast();
}

// R712：转光标局部重绘的门控。只放行「已进入某个可滚动列表子页 + 网络电台
// 后台播稳态」这一种情形：此时转动改的是右侧列表的选中行/滚动窗口，左侧
// 来源栏、电池框、提示条、电平条、WiFi 图标都没变，可以只重画右 pane。
// 桌面预览态(无子页)转的是左侧来源菜单，左右都变，必须整屏；播放页转光标
// 是切歌，也整屏；搜索/电视/系统信息/弹窗等覆盖层一律整屏。
bool netPlayCursorRedrawOk()
{
  if(!netPlaySteadyLocalOk()) return(false);   // STATE/熄屏/预热/弹窗/提示条等已排除
  if(playerUi) return(false);                  // 播放页转光标=切歌
  if(!(stationUi || qtfmUi || recentUi || favUi ||
       podcastUi || subsonicUi || shareUi || ncUiKind >= 0)) return(false);
  return(true);
}

// R712：转光标时只重绘右侧列表区。整屏 drawScreen 的 desk 段实测 168~196ms
// （日志 1024~1026s 连转几格=连续 4 次 212~228ms），慢在每次都用中文字体重画
// 左侧栏+列表+电池+电平条。这里只让变化的右 pane 重新绘制到 spr，左栏等静态
// 区保持 spr 上一帧内容不变，再整屏 pushSprite（push 仅 ~9ms）。零新增堆。
void netPlayCursorRedraw()
{
  // R731: 息屏停画闭环——本函数虽只被主循环 !netPlayScreenOff() 块调用，
  // 但函数自身也加门控，保证任何调用路径息屏时都不重画、唤醒后才画。
  if(netPlayScreenOff()) return;
  if(!netPlayCursorRedrawOk()) return;
  // 先作废上一帧选中行的滚动快照（光标已移动到新行），再由 drawNetPlayPane
  // 里的 paneMarquee 登记新行的快照；顺序反了会把新快照抹掉。
  s_marqueeSnap.valid = false;
  s_marqueeLastShift = -1;
  drawNetPlayPane();           // 只重画右侧列表区到 spr（含高亮/滚动条/图标）
  spr.pushSprite(0, 0);        // 整屏推：静态区是 spr 里的上一帧，内容未变
}

//
// 网络收音机 header band, shared by the group and station lists.
// R143：列表页只显示列表标题（或失败原因）；播放状态条只在播放器页显示，
// 之前边放边浏览列表时那条编码/码率/音量会把组名顶掉。
//
static void drawNetRadioBand(const char *fallback)
{
  char line[160];

  if(netRadioFailed())
  {
    snprintf(line, sizeof(line), "连接失败：%s", netRadioFailedName());
    spr.setTextDatum(TC_DATUM);
    spr.setTextColor(NET_ROW_RED, TH.menu_bg);
    spr.drawString(fitText(String(line), PANE_W - 44, FONT_SMALL).c_str(),
                   PANE_CX, PANE_Y + 4, FONT_SMALL);
  }
  else
  {
    spr.setTextDatum(TC_DATUM);
    spr.setTextColor(TH.menu_hdr, TH.menu_bg);
    spr.drawString(fitText(String(fallback), PANE_W - 44, FONT_SMALL).c_str(),
                   PANE_CX, PANE_Y + 4, FONT_SMALL);
  }
}

//
// 网络收音机 first level: the groups ("组名  N台"). The same view serves the
// opened list (selectable) and the desktop preview (the knob still walks the
// source column, so nothing is highlighted).
//
static void drawNetGroupList(bool selectable)
{
  const int count = netRadioGroupCount();
  drawNetPane("");

  if(count == 0)
  {
    paneText("还没有电台", 60, NET_HINT);
    paneText("在网页 /netradio 添加", 84, NET_HINT);
    return;
  }

  char line[160];
  snprintf(line, sizeof(line), "网络收音机 · %d 组", count);
  drawNetRadioBand(line);

  if(stationGroup < 0) stationGroup = 0;
  if(stationGroup >= count) stationGroup = count - 1;

  int first = stationGroup - 4;
  if(first < 0) first = 0;
  if(first + 8 > count) first = (count > 8) ? count - 8 : 0;

  // The group that owns the station on air is drawn green, like the left
  // source column marks 网络收音机 while a station plays.
  const int curStation = netRadioCurrent();
  const int onAirGroup =
    (curStation >= 0 && netRadioState() == NETRADIO_PLAYING)
      ? netRadioGroupOfStation(curStation) : -1;

  for(int i = 0; i < 8 && first + i < count; i++)
  {
    const int idx = first + i;
    const int y = 28 + i * 16;
    const bool sel = selectable && (idx == stationGroup);
    if(sel)
      spr.fillRect(PANE_X + 3, y - 1, PANE_W - 6, 16, TH.menu_hl_bg);

    char label[64];
    snprintf(label, sizeof(label), "%s  %d台", netRadioGroupName(idx),
             netRadioGroupStationCount(idx));
    paneMarquee(String(label), y, PANE_W - 18,
                sel ? TH.text : (idx == onAirGroup ? NET_ROW_GREEN
                                                   : TH.freq_hl_sel),
                sel ? TH.menu_hl_bg : TH.menu_bg, sel);
  }

  drawNetScrollBar(PANE_X + PANE_W - 6, 27, 128, first, 8, count);
}

//
// 网络收音机 second level: the stations of stationGroup, with the play /
// pause marker on the one that is on air.
//
static void drawNetStationList(bool selectable)
{
  // A playlist reload (web save) can shrink the group list under the cursor.
  const int groups = netRadioGroupCount();
  if(stationGroup < 0) stationGroup = 0;
  if(groups > 0 && stationGroup >= groups) stationGroup = groups - 1;

  const int count = netRadioGroupStationCount(stationGroup);
  const int cur = netRadioCurrent();
  const int state = netRadioState();
  char line[160];

  drawNetPane("");

  if(count == 0)
  {
    paneText("这个分组还没有电台", 60, NET_HINT);
    paneText("在网页 /netradio 添加", 84, NET_HINT);
    return;
  }

  // R166：这张台表上点过台，就用播放信息条顶掉顶部那行组名。
  if(stripOnListPage(STRIP_SRC_RADIO_ST, stationGroup))
    drawStreamStrip(PANE_Y + 2, 26);
  else
  {
    snprintf(line, sizeof(line), "%s · %d 台", netRadioGroupName(stationGroup),
             count);
    drawNetRadioBand(line);
  }

  // Cursor position inside the group (station indices are absolute).
  int pos = 0;
  for(int i = 0; i < count; i++)
    if(netRadioStationInGroup(stationGroup, i) == stationCursor) { pos = i; break; }

  int first = pos - 4;
  if(first < 0) first = 0;
  if(first + 8 > count) first = (count > 8) ? count - 8 : 0;

  for(int i = 0; i < 8 && first + i < count; i++)
  {
    const int idx = netRadioStationInGroup(stationGroup, first + i);
    if(idx < 0) break;
    const int y = 28 + i * 16;
    const bool sel = selectable && (idx == stationCursor);
    if(sel)
      spr.fillRect(PANE_X + 3, y - 1, PANE_W - 6, 16, TH.menu_hl_bg);

    paneMarquee(String(netRadioName(idx)), y, PANE_W - 18,
                sel ? TH.text : TH.freq_hl_sel,
                sel ? TH.menu_hl_bg : TH.menu_bg, sel);

    // White play / pause marker on the station that is on air.
    if(idx == cur && state != NETRADIO_IDLE)
    {
      const uint16_t ic = netRadioPaused() ? NET_ICON_PAUSE : NET_ICON_PLAY;
      if(state == NETRADIO_PLAYING && netRadioPaused())
      {
        spr.fillRect(PANE_X + 7, y + 3, 2, 9, ic);
        spr.fillRect(PANE_X + 11, y + 3, 2, 9, ic);
      }
      else
        spr.fillTriangle(PANE_X + 7, y + 3, PANE_X + 7, y + 12, PANE_X + 14,
                         y + 8, ic);
    }
  }

  drawNetScrollBar(PANE_X + PANE_W - 6, 27, 128, first, 8, count);
}

//
static void drawNetStationPane()
{
  if(stationLevel == 0)
    drawNetGroupList(true);
  else
    drawNetStationList(true);
}

// ---- R191k 网络电视：分组 -> 频道两级列表（画法照抄网络收音机）----------
// R191ao: 与 drawNetGroupList(bool selectable) 一致——桌面预览传 false，
// 高亮行只在真正进入列表（tvUi）后画，避免"光标还没点进去就亮"。
static void drawTvGroupList(bool selectable)
{
  const int count = netTvGroupCount();
  drawNetPane("");
  if(count == 0)
  {
    paneText("还没有电视台", 60, NET_HINT);
    paneText("在网页 /nettv 添加", 84, NET_HINT);
    return;
  }
  char line[160];
  snprintf(line, sizeof(line), "网络电视 · %d 组", count);
  drawNetRadioBand(line);

  if(tvGroup < 0) tvGroup = 0;
  if(tvGroup >= count) tvGroup = count - 1;
  int first = tvGroup - 4;
  if(first < 0) first = 0;
  if(first + 8 > count) first = (count > 8) ? count - 8 : 0;

  const int cur = netTvCurrentChannel();
  int onAirG = -1;
  if(cur >= 0)
  {
    for(int g = 0; g < count; g++)
      for(int p = 0; p < netTvGroupChannelCount(g); p++)
        if(netTvChannelInGroup(g, p) == cur) { onAirG = g; break; }
  }

  for(int i = 0; i < 8 && first + i < count; i++)
  {
    const int idx = first + i;
    const int y = 28 + i * 16;
    const bool sel = selectable && (idx == tvGroup);
    if(sel)
      spr.fillRect(PANE_X + 3, y - 1, PANE_W - 6, 16, TH.menu_hl_bg);
    char label[64];
    snprintf(label, sizeof(label), "%s  %d台", netTvGroupName(idx),
             netTvGroupChannelCount(idx));
    paneMarquee(String(label), y, PANE_W - 18,
                sel ? TH.text : (idx == onAirG ? NET_ROW_GREEN : TH.freq_hl_sel),
                sel ? TH.menu_hl_bg : TH.menu_bg, sel);
  }
  drawNetScrollBar(PANE_X + PANE_W - 6, 27, 128, first, 8, count);
}

static void drawTvChannelList()
{
  const int groups = netTvGroupCount();
  if(tvGroup < 0) tvGroup = 0;
  if(groups > 0 && tvGroup >= groups) tvGroup = groups - 1;
  const int count = netTvGroupChannelCount(tvGroup);
  drawNetPane("");
  if(count == 0)
  {
    paneText("这个分组还没有频道", 60, NET_HINT);
    paneText("在网页 /nettv 添加", 84, NET_HINT);
    return;
  }
  char line[160];
  snprintf(line, sizeof(line), "%s · %d 台", netTvGroupName(tvGroup), count);
  drawNetRadioBand(line);

  int pos = 0;
  for(int i = 0; i < count; i++)
    if(netTvChannelInGroup(tvGroup, i) == tvCursor) { pos = i; break; }
  int first = pos - 4;
  if(first < 0) first = 0;
  if(first + 8 > count) first = (count > 8) ? count - 8 : 0;

  const int cur = netTvCurrentChannel();
  const bool tvPlaying = netTvActive();
  for(int i = 0; i < 8 && first + i < count; i++)
  {
    const int idx = netTvChannelInGroup(tvGroup, first + i);
    if(idx < 0) break;
    const int y = 28 + i * 16;
    const bool sel = (idx == tvCursor);
    if(sel)
      spr.fillRect(PANE_X + 3, y - 1, PANE_W - 6, 16, TH.menu_hl_bg);
    paneMarquee(String(netTvChannelName(idx)), y, PANE_W - 18,
                sel ? TH.text : TH.freq_hl_sel,
                sel ? TH.menu_hl_bg : TH.menu_bg, sel);
    if(idx == cur && tvPlaying)
    {
      const uint16_t ic = NET_ICON_PLAY;   // 电视只有播放标记，恒绿
      spr.fillTriangle(PANE_X + 7, y + 3, PANE_X + 7, y + 12, PANE_X + 14, y + 8, ic);
    }
  }
  drawNetScrollBar(PANE_X + PANE_W - 6, 27, 128, first, 8, count);
}

static void drawNetTvPane()
{
  if(tvLevel == 0) drawTvGroupList(true);
  else drawTvChannelList();
}

//
// 蜻蜓FM first level: 下载行 + 分类（组名 N台）. qtfmCursor 0 = 下载行,
// 1..N = 组. selectable = false is the desktop preview.
//
static void drawQtfmGroupList(bool selectable)
{
  const int groups = qtfmGroupCount();
  const int rows = groups + 1;
  drawNetPane("");

  char line[160];
  snprintf(line, sizeof(line), "蜻蜓FM · %d 组 %d 台", groups, qtfmCount());
  drawNetRadioBand(line);

  if(qtfmCursor < 0) qtfmCursor = 0;
  if(qtfmCursor >= rows) qtfmCursor = rows - 1;

  int first = qtfmCursor - 4;
  if(first < 0) first = 0;
  if(first + 8 > rows) first = (rows > 8) ? rows - 8 : 0;

  for(int i = 0; i < 8 && first + i < rows; i++)
  {
    const int row = first + i;
    const int y = 28 + i * 16;
    const bool sel = selectable && (row == qtfmCursor);
    if(sel)
      spr.fillRect(PANE_X + 3, y - 1, PANE_W - 6, 16, TH.menu_hl_bg);

    char label[64];
    if(row == 0)
      strlcpy(label, groups > 0 ? "重新下载电台列表" : "下载电台列表", sizeof(label));
    else
      snprintf(label, sizeof(label), "%s  %d台", qtfmGroupName(row - 1),
               qtfmGroupStationCount(row - 1));

    paneMarquee(String(label), y, PANE_W - 18,
                sel ? TH.text : (row == 0 ? NET_HINT : TH.freq_hl_sel),
                sel ? TH.menu_hl_bg : TH.menu_bg, sel);
  }
  drawNetScrollBar(PANE_X + PANE_W - 6, 27, 128, first, 8, rows);

  if(groups == 0)
  {
    paneText("还没有电台列表", 60, NET_HINT);
    paneText("点第一行下载（约30秒）", 84, NET_HINT);
  }
}

//
// 蜻蜓FM second level: the stations of qtfmGroup, with the play / pause
// marker on the one that is on air.
//
static void drawQtfmStationList(bool selectable)
{
  const int n = qtfmGroupStationCount(qtfmGroup);
  drawNetPane("");

  if(n == 0)
  {
    paneText("这个分组没有电台", 60, NET_HINT);
    paneText("返回上级重新下载电台列表", 84, NET_HINT);
    return;
  }

  // R166：这张台表上点过台，就用播放信息条顶掉顶部那行组名；退回分组即消失。
  if(stripOnListPage(STRIP_SRC_QT_STATION, qtfmGroup))
    drawStreamStrip(PANE_Y + 2, 26);
  else
  {
    char line[160];
    snprintf(line, sizeof(line), "%s · %d 台", qtfmGroupName(qtfmGroup), n);
    drawNetRadioBand(line);
  }

  if(qtfmCursor < 0) qtfmCursor = 0;
  if(qtfmCursor >= n) qtfmCursor = n - 1;

  int first = qtfmCursor - 4;
  if(first < 0) first = 0;
  if(first + 8 > n) first = (n > 8) ? n - 8 : 0;

  for(int i = 0; i < 8 && first + i < n; i++)
  {
    const int pos = first + i;
    const int idx = qtfmStationInGroup(qtfmGroup, pos);
    if(idx < 0) break;
    const int y = 28 + i * 16;
    const bool sel = selectable && (pos == qtfmCursor);
    if(sel)
      spr.fillRect(PANE_X + 3, y - 1, PANE_W - 6, 16, TH.menu_hl_bg);

    const bool onAir = qtfmOnAir(idx);
    paneMarquee(String(qtfmStationName(idx)), y, PANE_W - 18,
                sel ? TH.text : (onAir ? NET_ROW_GREEN : TH.freq_hl_sel),
                sel ? TH.menu_hl_bg : TH.menu_bg, sel);

    // White play / pause marker on the station that is on air.
    if(onAir)
    {
      const uint16_t ic = netRadioPaused() ? NET_ICON_PAUSE : NET_ICON_PLAY;
      if(netRadioState() == NETRADIO_PLAYING && netRadioPaused())
      {
        spr.fillRect(PANE_X + 7, y + 3, 2, 9, ic);
        spr.fillRect(PANE_X + 11, y + 3, 2, 9, ic);
      }
      else
        spr.fillTriangle(PANE_X + 7, y + 3, PANE_X + 7, y + 12, PANE_X + 14,
                         y + 8, ic);
    }
  }

  drawNetScrollBar(PANE_X + PANE_W - 6, 27, 128, first, 8, n);
}

//
static void drawQtfmPane()
{
  if(qtfmLevel == 0)
    drawQtfmGroupList(true);
  else
    drawQtfmStationList(true);
}

//
// 网络收音机 on the desktop: the group list is shown straight away so the
// pane is useful before anything plays. The knob still walks the source
// column, so no row is highlighted here; a click opens the list.
//
static void drawNetRadioPane()
{
  drawNetGroupList(false);
}

//
// 软重启确认框（R125）
//
// 收音机主菜单的「软重启」（R151 从设置里挪出来，紧跟设置）和网络播放长按面板的
// 「软重启」共用一个确认框：
//   「现在重启?」+「确定」「取消」两个按钮，默认停在「取消」；
//   「取消」上显示剩余秒数，5 秒不操作或点「取消」都直接退出，不会重启。
// 转编码器在「确定 / 取消」之间切换，点击执行当前选中的按钮。
//
static bool rebootAskUi = false;
static bool rebootAskOk = false;    // false = 「取消」选中（默认）
// R577: 同一个确认框复用于「立即休眠」——true 时确定走 standbySleepEnter() 深睡（关 CPU、
// 长按唤醒），而非 ESP.restart()。软重启路径仍为 false，两者行为互不影响。
static bool rebootAskSleep = false;
static uint8_t rebootAskLeft = 5;   // 「取消」上显示的剩余秒数
static uint32_t rebootAskSecAt = 0;
static bool rebootAskFresh = false; // 刚打开：下一拍立刻画出来

// R173：只给这两个「软重启」确认框使用的一次性界面返回标记。
// RTC_NOINIT 在 ESP.restart() 后保留；启动读取后立即清除，其他重启路径不受影响。
RTC_NOINIT_ATTR static uint32_t rebootReturnMagic;
RTC_NOINIT_ATTR static uint32_t rebootReturnNetplay;
#define REBOOT_RETURN_MAGIC 0x52333453ul

bool rebootReturnToNetplay()
{
  if(rebootReturnMagic != REBOOT_RETURN_MAGIC)
  {
    rebootReturnMagic = 0;
    rebootReturnNetplay = 0;
    return(false);
  }
  const bool netplay = rebootReturnNetplay != 0;
  rebootReturnMagic = 0;
  rebootReturnNetplay = 0;
  return(netplay);
}

// R229：网络播放内部自愈重启（R228 的堆碎片兜底）走的是 netRadioRequestReboot，
// 不经过上面的「软重启」确认框。ESP.restart() 的复位原因是 software restart，
// 而启动恢复只认 panic/watchdog（rtcScreenNetplay）或这个 magic，所以以前
// 「网络播放崩溃重启回原界面」在自愈重启后失效，会掉回收音机。这里给自愈
// 路径补一个一次性标记；只在调用方确认当时还在网络播放界面时设置。
void rebootReturnMarkNetplay()
{
  rebootReturnNetplay = 1;
  rebootReturnMagic = REBOOT_RETURN_MAGIC;
}

// 真正重启/休眠前先收尾：落盘 → 停网络播放 → 执行。
// 顺序不能反：Flash 正在写的时候被复位/断电，和之前那次崩溃是同一类问题。
static void rebootAskDoIt()
{
  const bool returnNetplay = currentCmd == CMD_NETPLAY;
  const bool doSleep = rebootAskSleep;
  rebootAskUi = false;
  Serial.printf(doSleep ? "[sleep] immediate deep sleep from %s\n"
                        : "[reboot] soft restart from %s\n",
                returnNetplay ? "netplay" : "radio");
  Serial.flush();
  prefsSave(SAVE_SETTINGS | SAVE_CUR_BAND);
  netRadioConfigFlush();
  netRadioStop();
  delay(150);
  // R577: 立即休眠——与收音机长按 2 秒走同一条底层命令 standbySleepEnter()
  //（deep sleep 关 CPU、编码器长按唤醒）。不返回。此处不做 rebootReturn 标记：
  // 深睡是冷启动，不存在「回原界面」的软重启恢复逻辑。
  if(doSleep)
  {
    standbySleepEnter();
    return;
  }
  rebootReturnNetplay = returnNetplay ? 1 : 0;
  rebootReturnMagic = REBOOT_RETURN_MAGIC;
  ESP.restart();
}

void rebootAskOpen()
{
  rebootAskUi = true;
  rebootAskOk = false;
  rebootAskSleep = false;           // 软重启
  rebootAskLeft = 5;
  rebootAskSecAt = millis();
  rebootAskFresh = true;
}

// R577: 立即休眠——复用同一个确认框，只有「确定」执行的动作不同。
void sleepAskOpen()
{
  rebootAskUi = true;
  rebootAskOk = false;
  rebootAskSleep = true;            // 确定 → 深睡
  rebootAskLeft = 5;
  rebootAskSecAt = millis();
  rebootAskFresh = true;
}

bool rebootAskActive()
{
  return(rebootAskUi);
}

// 每秒走一格倒计时，走完自动取消。返回 true 表示界面需要重画。
bool rebootAskTick()
{
  if(!rebootAskUi) return(false);
  if(rebootAskFresh)
  {
    rebootAskFresh = false;
    rebootAskSecAt = millis();
    return(true);
  }
  if((uint32_t)(millis() - rebootAskSecAt) < 1000) return(false);
  rebootAskSecAt += 1000;
  if(rebootAskLeft > 0) rebootAskLeft--;
  if(!rebootAskLeft) rebootAskUi = false;   // 5 秒没操作 = 不重启
  return(true);
}

void rebootAskRotate(int16_t enc)
{
  if(!rebootAskUi || !enc) return;
  rebootAskOk = !rebootAskOk;
}

void rebootAskClick(bool shortPress)
{
  if(!rebootAskUi) return;
  // R145：这里的 shortPress 是「按住 0.5~2 秒」那一档，普通点一下（<0.5 秒）
  // 传进来是 false。以前按 false 直接 return，两边菜单的「软重启」框都点不动。
  // 框本身已经是模态的、默认停在「取消」、5 秒自动取消，缺的是这一下确认。
  (void)shortPress;
  if(rebootAskOk) rebootAskDoIt();
  else rebootAskUi = false;        // 取消
}

// 画在整屏 sprite 上，必须在 pushSprite 之前调用（见 Draw.cpp 两处）。
void rebootAskDraw()
{
  if(!rebootAskUi) return;

  const int w = 236;
  const int h = 92;
  const int x = (DISPLAY_WIDTH - w) / 2;
  const int y = (DISPLAY_HEIGHT - h) / 2;

  spr.fillRoundRect(x, y, w, h, 6, TH.menu_bg);
  spr.drawRoundRect(x, y, w, h, 6, TH.menu_border);

  spr.setTextDatum(MC_DATUM);
  spr.setTextColor(TH.menu_hdr, TH.menu_bg);
  spr.drawString(rebootAskSleep ? "立即休眠?" : "现在重启?",
                 DISPLAY_WIDTH / 2, y + 22, FONT_SMALL);

  // 两个按钮：默认高亮「取消」，并在它上面显示 5 秒倒计时。
  char cancelText[16];
  snprintf(cancelText, sizeof(cancelText), "取消 %u", (unsigned)rebootAskLeft);
  const int bw = 92;
  const int bh = 28;
  const int by = y + 50;
  const int okX = x + 22;
  const int cancelX = x + w - 22 - bw;

  spr.fillRoundRect(okX, by, bw, bh, 4, rebootAskOk ? TH.menu_hl_bg : TH.menu_bg);
  spr.drawRoundRect(okX, by, bw, bh, 4, TH.menu_border);
  spr.setTextColor(rebootAskOk ? TH.menu_hl_text : TH.menu_item, TH.menu_bg);
  spr.drawString("确定", okX + bw / 2, by + bh / 2, FONT_SMALL);

  spr.fillRoundRect(cancelX, by, bw, bh, 4, rebootAskOk ? TH.menu_bg : TH.menu_hl_bg);
  spr.drawRoundRect(cancelX, by, bw, bh, 4, TH.menu_border);
  spr.setTextColor(rebootAskOk ? TH.menu_item : TH.menu_hl_text,
                   rebootAskOk ? TH.menu_bg : TH.menu_hl_bg);
  spr.drawString(cancelText, cancelX + bw / 2, by + bh / 2, FONT_SMALL);
}

// ---------------- R359/R360d: 开机默认启动——复用 drawNetValueBox 小窗口 ----------------
// 收音机主菜单「网络播放」下面的「默认启动」点开：直接进入音量/音频输出那套
// 中央小值框（drawNetValueBox）的显示分支，旋转切换「收音机 / 网络播放」即时
// 写 /netradio.cfg，点击关闭。窗口的绘制完全由 drawNetValueBox 负责，这里只
// 管开关状态与旋转/点击的模态拦截，不再自己画框。
// defaultBootAskUi 已在文件前部（playerCfgUi 旁）前向声明。

void defaultBootAskOpen()
{
  defaultBootAskUi = true;
}

bool defaultBootAskActive()
{
  return(defaultBootAskUi);
}

void defaultBootAskRotate(int16_t enc)
{
  if(!defaultBootAskUi || !enc) return;
  // 与音频输出同款：旋转即时切到 0/1 并写盘（netRadioSetDefaultBoot 内部去重）。
  const int cur = netDefaultBoot();
  const int next = enc > 0 ? 1 : 0;   // 顺时针→网络播放(1)，逆时针→收音机(0)
  if(next != cur) netRadioSetDefaultBoot(next);
}

void defaultBootAskClick(bool shortPress)
{
  if(!defaultBootAskUi) return;
  (void)shortPress;
  defaultBootAskUi = false;   // 值在旋转时已即时写盘，点击只关闭窗口
  setDeskHint(netDefaultBoot() == 1 ? "默认启动 网络播放" : "默认启动 收音机", 3000);
}

void defaultBootAskDraw()
{
  // 真正复用那个小窗口：绘制委托给 drawNetValueBox，它含 defaultBootAskUi 分支。
  drawNetValueBox();
}

bool doSideBar(uint16_t cmd, int16_t enc, int16_t enca)
{
  // Ignore idle encoder
  if(!enc) return(false);

  // 软重启确认框是模态的：转动只在「确定 / 取消」之间切换。
  if(rebootAskActive())
  {
    rebootAskRotate(enc);
    return(true);
  }
  // R359 默认启动框模态：转动只在「网络播放 / 收音机」之间切换。
  if(defaultBootAskActive())
  {
    defaultBootAskRotate(enc);
    return(true);
  }

  switch(cmd)
  {
    // Menus and list-based options must take scrollDirection into account
    case CMD_MENU:       doMenu(scrollDirection * enc);break;
    case CMD_MODE:       doMode(scrollDirection * enc);break;
    case CMD_STEP:       doStep(scrollDirection * enc);break;
    case CMD_AGC:        doAgc(enc);break;
    case CMD_BANDWIDTH:  doBandwidth(scrollDirection * enc);break;
    case CMD_VOLUME:     doVolume(enca);break;
    case CMD_SOFTMUTE:   doSoftMute(enc);break;
    case CMD_BAND:       doBand(scrollDirection * enc);break;
    case CMD_AVC:        doAvc(enc);break;
    case CMD_FM_REGION:  doFmRegion(scrollDirection * enc);break;
    case CMD_FM_STEREO:  doFmStereo(scrollDirection * enc);break;
    case CMD_DSP_PATCHES: doDspPatches(scrollDirection * enc);break;
    case CMD_SETTINGS:   doSettings(scrollDirection * enc);break;
    case CMD_BRT:        doBrt(enca);break;
    case CMD_CAL:        doCal(enca);break;
    case CMD_BATTCAL:    doBattCal(enc);break;
    case CMD_THEME:      doTheme(scrollDirection * enc);break;
    case CMD_UI:         doUILayout(scrollDirection * enc);break;
    case CMD_RDS:        doRDSMode(scrollDirection * enc);break;
    case CMD_MEMORY:     doMemory(scrollDirection * enca);break;
    case CMD_FREQENTRY:  doFreqEntry(scrollDirection * enc);break;
    case CMD_OFFTIMER:   doOffTimer(enca);break;
    case CMD_STBYTIMER:  doStandbyTimer(enca);break;
    case CMD_SLEEP:      doSleep(enca);break;
    case CMD_SLEEPMODE:  doSleepMode(scrollDirection * enc);break;
    case CMD_USBMODE:    doUSBMode(scrollDirection * enc);break;
    case CMD_TCPMODE:    doTCPMode(scrollDirection * enc);break;
    case CMD_BLEMODE:    doBleMode(scrollDirection * enc);break;
    case CMD_WIFIMODE:   doWiFiMode(scrollDirection * enc);break;
    case CMD_RADIO:      doRadioMenu(scrollDirection * enc); break;
    // 网络播放（R121/R122）：方向和收音机对齐。收音机那套是「顺时针 = 往上一
    // 格」，网络播放内部各页写的是「顺时针 = 往下一格」，两边基准相反，所以
    // 这里取一次负号；再乘 scrollDirection，保证设置里翻转时两边一起翻。
    case CMD_NETPLAY:    doNetPlay(-scrollDirection * enc, -scrollDirection * enca);   break;
    case CMD_ZOOM:       doZoom(enc);break;
    case CMD_SCROLL:     doScrollDir(enc);break;
    case CMD_ENCODER:    doEncoderMode(enc);break;
    case CMD_UTCOFFSET:  doUTCOffset(scrollDirection * enc);break;
    case CMD_DATETIME:   doDateTime(enc);break;
    case CMD_SQUELCH:    doSquelch(enca);break;
    case CMD_UPDATEFW:   updateFwIdx = wrap_range(updateFwIdx, scrollDirection * enc, 0, LAST_ITEM(updateFwActions));break;
    case CMD_ABOUT:      doAbout(enc);break;
    default:             return(false);
  }

  // Encoder input handled
  return(true);
}

bool clickHandler(uint16_t cmd, bool shortPress)
{
  // 软重启确认框打开时吃掉所有点击：只有「确定」才真重启。
  if(rebootAskActive())
  {
    rebootAskClick(shortPress);
    return(true);
  }
  // R359 默认启动框吃掉所有点击，点选立即写配置并关闭。
  if(defaultBootAskActive())
  {
    defaultBootAskClick(shortPress);
    return(true);
  }

  switch(cmd)
  {
    case CMD_MENU:     clickMenu(menuIdx, shortPress);break;
    case CMD_SETTINGS: clickSettings(settingsIdx, shortPress);break;
    case CMD_UPDATEFW: otaRequestLatest(updateFwIdx == 1);break;
    case CMD_MEMORY:   clickMemory(memoryIdx);break;
    case CMD_FREQENTRY: clickFreqEntry();break;
    case CMD_HELP:
      // Any click closes the page and returns to the list it was opened from.
      currentCmd = helpParentCmd;
      break;
    case CMD_BLEMODE:  clickBleMode(bleModeMenuIdx, shortPress);break;
    case CMD_WIFIMODE: clickWiFiMode(wifiMenuIdx, shortPress);break;
    case CMD_RADIO:    clickRadioMenu(shortPress);break;
    case CMD_NETPLAY:  clickNetPlay(shortPress);break;
    case CMD_OFFTIMER:
      if(shortPress)
      {
        offTimerMinutes = 0;
        offTimerRestart();
        prefsRequestSave(SAVE_SETTINGS);
      }
      else currentCmd = CMD_NONE;
      break;
    case CMD_STBYTIMER:
      // Both press lengths just close the sidebar. Clearing the timer here made
      // a normal exit wipe the countdown by accident; turning it down to zero
      // is the explicit way to switch it off.
      currentCmd = CMD_NONE;
      break;
    case CMD_VOLUME:   clickVolume(shortPress);break;
    case CMD_AVC:      clickAvc(shortPress);break;
    case CMD_SQUELCH:  clickSquelch(shortPress);break;
    case CMD_SEEK:     clickSeek(shortPress);break;
    case CMD_SCAN:     clickScan(shortPress);break;
    case CMD_FREQ:     return(clickFreq(shortPress));
    case CMD_DATETIME: clickDateTime(shortPress);break;
    default:           return(false);
  }

  // Encoder input handled
  return(true);
}

//
// Selecting given band
//

void selectBand(uint8_t idx, bool drawLoadingPatch)
{
  // Silence clicks during reconfiguration using the configured hardware mute method.
  // https://github.com/esp32-si4732/ats-mini/discussions/103
  muteOn(MUTE_TEMP, true, !audioClamp);

  // Set band and mode
  bandIdx = min(idx, LAST_ITEM(bands));
  currentMode = bands[bandIdx].bandMode;

  // Load the selected DSP patch as needed
  loadDSPPatch(getCurrentBandwidth()->idx, drawLoadingPatch);

  // Switch radio to the selected band
  useBand(&bands[bandIdx]);

  // Set bandwidth for the current mode
  setBandwidth();

  // Clear current station info (RDS/CB)
  clearStationInfo();

  // Check for named frequencies
  identifyFrequency(currentFrequency);

  // Set default digit position based on the current step
  resetFreqInputPos();

  muteOn(MUTE_TEMP, false, !audioClamp);
}

//
// 最近播放: the last 15 items across the network sources, from /recent.txt.
// A click replays the entry (see clickNetPlay); 电台 entries are resolved by
// URL against the current playlist.
//
static const char *recentKindName(int kind)
{
  switch(kind)
  {
    case NETRADIO_OWNER_SHARE:    return "共享";
    case NETRADIO_OWNER_SUBSONIC: return "Subsonic";
    case NETRADIO_OWNER_PODCAST:  return "播客";
    case NETRADIO_OWNER_QTMFM:    return "蜻蜓";
    case FAV_KIND_SMB:            return "Samba";
    default:                      return "电台";
  }
}

// R183：最近播放里「当前正在播/暂停中的那一条」的行号。点击（点当前项要
// 切换暂停）和图标绘制（▶/⏸）共用同一判断，避免两处口径不一致——R180 就是
// 转动/点击两处分派顺序不同出的 bug。返回 -1 表示当前没有在播文件/台。
static int recentOnAirRow()
{
  const int n = recentCount();
  if(netRadioState() == NETRADIO_IDLE) return -1;
  const int station = netRadioCurrent();
  if(station >= 0)
  {
    const char *url = netRadioUrl(station);
    if(url[0])
      for(int i = 0; i < n; i++)
        if(recentKind(i) == NETRADIO_OWNER_NONE &&
           strcmp(recentPath(i), url) == 0)
          return i;
  }
  else if(netRadioFileLabel()[0])
  {
    const int owner = netRadioFileOwner();
    for(int i = 0; i < n; i++)
      if(recentKind(i) == owner &&
         strcmp(recentLabel(i), netRadioFileLabel()) == 0)
        return i;
  }
  return -1;
}

static void drawRecentPane(bool selectable)
{
  const int n = recentCount();
  drawNetPane("");

  // R166：在这张列表里点过播，就用播放信息条顶掉顶部标题（预览时不画）。
  if(selectable && stripOnListPage(STRIP_SRC_RECENT, -1))
    drawStreamStrip(PANE_Y + 2, 26);
  else
  {
    char head[48];
    snprintf(head, sizeof(head), "最近播放 · %d 条", n);
    drawNetRadioBand(head);
  }

  if(n == 0)
  {
    paneText("还没有播放记录", 60, NET_HINT);
    paneText("播过的内容会按时间排在这里", 84, NET_HINT);
    return;
  }

  if(recentCursor < 0) recentCursor = 0;
  if(recentCursor >= n) recentCursor = n - 1;

  int first = recentCursor - 4;
  if(first < 0) first = 0;
  if(first + 8 > n) first = (n > 8) ? n - 8 : 0;

  // 正在播的那一条：图标和「网络收音机」「播客」列表完全一致（▶ / ⏸）。
  // R183：判断抽到 recentOnAirRow()，与点击（点当前项切换暂停）共用同一口径。
  const int onAirRow = recentOnAirRow();

  // 没点进来（桌面预览）时只列台名，不画选中高亮；点进来以后光标行才亮。
  for(int i = 0; i < 8 && first + i < n; i++)
  {
    const int row = first + i;
    const int y = 28 + i * 16;
    const bool sel = selectable && (row == recentCursor);
    const bool onAir = (row == onAirRow);
    if(sel)
      spr.fillRect(PANE_X + 3, y - 1, PANE_W - 6, 16, TH.menu_hl_bg);

    char label[96];
    snprintf(label, sizeof(label), "%s · %s",
             recentKindName(recentKind(row)), recentLabel(row));
    uint16_t fg = sel ? TH.text : TH.freq_hl_sel;
    if(!sel && onAir) fg = NET_ROW_GREEN;
    paneMarquee(String(label), y, onAir ? PANE_W - 30 : PANE_W - 18,
                fg, sel ? TH.menu_hl_bg : TH.menu_bg, sel);

    if(onAir)
    {
      const uint16_t ic = netRadioPaused() ? NET_ICON_PAUSE : NET_ICON_PLAY;
      if(netRadioPaused())
      {
        spr.fillRect(PANE_X + 7, y + 3, 2, 9, ic);
        spr.fillRect(PANE_X + 11, y + 3, 2, 9, ic);
      }
      else
        spr.fillTriangle(PANE_X + 7, y + 3, PANE_X + 7, y + 12, PANE_X + 14,
                         y + 8, ic);
    }
  }
  drawNetScrollBar(PANE_X + PANE_W - 6, 27, 128, first, 8, n);
}

// 我的收藏：和「最近播放」同一套画法（预览不亮、点进来才亮），
// 除了在线地址，还会列 Samba 共享里的本地路径。
static void drawFavPane(bool selectable)
{
  const int n = favCount();
  drawNetPane("");

  // R166：在这张列表里点过播，就用播放信息条顶掉顶部标题（预览时不画）。
  if(selectable && stripOnListPage(STRIP_SRC_FAV, -1))
    drawStreamStrip(PANE_Y + 2, 26);
  else
  {
    char head[48];
    snprintf(head, sizeof(head), "我的收藏 · %d 条", n);
    drawNetRadioBand(head);
  }

  if(n == 0)
  {
    paneText("收藏夹是空的", 60, NET_HINT);
    paneText("播放时按住旋钮 1.5 秒", 84, NET_HINT);
    paneText("点「收藏当前」就加进来", 108, NET_HINT);
    return;
  }

  if(favCursor < 0) favCursor = 0;
  if(favCursor >= n) favCursor = n - 1;

  int first = favCursor - 4;
  if(first < 0) first = 0;
  if(first + 8 > n) first = (n > 8) ? n - 8 : 0;

  int onAirRow = -1;
  if(netRadioState() != NETRADIO_IDLE)
  {
    const int station = netRadioCurrent();
    if(station >= 0)
    {
      const char *url = netRadioUrl(station);
      if(url[0])
        for(int i = 0; i < n && onAirRow < 0; i++)
          if(favKind(i) == NETRADIO_OWNER_NONE && strcmp(favPath(i), url) == 0)
            onAirRow = i;
    }
    else if(netRadioFileUrl()[0])
    {
      const char *url = netRadioFileUrl();
      for(int i = 0; i < n && onAirRow < 0; i++)
        if(favPath(i)[0] && strcmp(favPath(i), url) == 0)
          onAirRow = i;
    }
    else if(netRadioFilePath()[0])
    {
      const char *path = netRadioFilePath();
      for(int i = 0; i < n && onAirRow < 0; i++)
        if(favKind(i) == FAV_KIND_SMB && strcmp(favPath(i), path) == 0)
          onAirRow = i;
    }
  }

  for(int i = 0; i < 8 && first + i < n; i++)
  {
    const int row = first + i;
    const int y = 28 + i * 16;
    const bool sel = selectable && (row == favCursor);
    const bool onAir = (row == onAirRow);
    if(sel)
      spr.fillRect(PANE_X + 3, y - 1, PANE_W - 6, 16, TH.menu_hl_bg);

    char label[96];
    snprintf(label, sizeof(label), "%s · %s",
             recentKindName(favKind(row)), favLabel(row));
    uint16_t fg = sel ? TH.text : TH.freq_hl_sel;
    if(!sel && onAir) fg = NET_ROW_GREEN;
    paneMarquee(String(label), y, onAir ? PANE_W - 30 : PANE_W - 18,
                fg, sel ? TH.menu_hl_bg : TH.menu_bg, sel);

    if(onAir)
    {
      const uint16_t ic = netRadioPaused() ? NET_ICON_PAUSE : NET_ICON_PLAY;
      if(netRadioPaused())
      {
        spr.fillRect(PANE_X + 7, y + 3, 2, 9, ic);
        spr.fillRect(PANE_X + 11, y + 3, 2, 9, ic);
      }
      else
        spr.fillTriangle(PANE_X + 7, y + 3, PANE_X + 7, y + 12, PANE_X + 14,
                         y + 8, ic);
    }
  }
  drawNetScrollBar(PANE_X + PANE_W - 6, 27, 128, first, 8, n);
}

// 网络共享的连接选择页：一个协议下的多条连接（R120）。
static void drawConnPane(int kind, bool selectable, int cursor)
{
  const int n = ncCount(kind);
  static const char *kindName[NC_KIND_COUNT] = { "Samba", "WebDAV", "Subsonic" };
  char title[48];
  snprintf(title, sizeof(title), "%s · %d 个连接", kindName[kind], n);
  // R149: 和播客 / 电台列表一样带圆角边框（原来只在左上角写标题，没有框）。
  drawNetPane(title);

  if(n <= 0)
  {
    spr.setTextDatum(top_left);
    spr.setTextColor(TH.text, TH.menu_bg);
    spr.drawString("还没有连接：去网页 /netradio 填写", PANE_X + 6, 34, FONT_SMALL);
    return;
  }

  const int rows = 8;
  int first = cursor - rows / 2;
  if(first < 0) first = 0;
  if(first > n - rows) first = n - rows;
  if(first < 0) first = 0;

  const int active = ncActive(kind);
  for(int i = 0; i < rows && first + i < n; i++)
  {
    const int row = first + i;
    const int y = 27 + i * 16;
    const bool sel = selectable && (row == cursor);
    const bool isActive = (row == active);
    if(sel)
      spr.fillRect(PANE_X + 3, y - 1, PANE_W - 6, 16, TH.menu_hl_bg);

    char label[96];
    // R149：当前账号用行首「>」标记。原来用的「●」不在中文字库里，屏上会
    // 变成一个竖条；绿色也改成只表示「正在播放」，这里不再用绿。
    snprintf(label, sizeof(label), "%s%s", isActive ? "> " : "", ncName(kind, row));
    uint16_t fg = sel ? TH.text : TH.freq_hl_sel;
    paneMarquee(String(label), y, PANE_W - 18, fg,
                sel ? TH.menu_hl_bg : TH.menu_bg, sel);
  }
  drawNetScrollBar(PANE_X + PANE_W - 6, 27, 128, first, 8, n);
}

// R134：桌面预览版账号列表——光标停在 Samba / WebDAV / Subsonic 行时，
// 右侧直接列该协议下的账号（行首「>」为当前），不带光标框；点进去才由
// drawConnPane(kind, true, ncCursor) 画光标、选账号后进入浏览。
static void drawConnPanePreview(int kind)
{
  drawConnPane(kind, false, ncActive(kind));
}

//
// Draw functions
//

static void drawCommon(const char *title, int x, int y, int sx, bool cursor = false)
{
  spr.setTextDatum(MC_DATUM);

  spr.setTextColor(TH.menu_hdr);
  spr.fillRoundRect(x, 1+y, 76+sx, 110, 4, TH.menu_bg);
  spr.drawRoundRect(x, 1+y, 76+sx, 110, 4, TH.menu_border);

  spr.drawString(title, 40+x+(sx/2), 12+y, FONT_SMALL);
  spr.drawLine(1+x, 23+y, 76+sx, 23+y, TH.menu_border);

  spr.setFont(FONT_DEFAULT);
  spr.setTextColor(TH.menu_item);
  if(cursor)
    spr.fillRoundRect(6+x, 24+y+(2*16), 66+sx, 16, 2, TH.menu_hl_bg);
}

static void drawMenu(int x, int y, int sx)
{
  spr.setTextDatum(MC_DATUM);

  spr.fillRoundRect(x, 1+y, 76+sx, 110, 4, TH.menu_bg);
  spr.drawRoundRect(x, 1+y, 76+sx, 110, 4, TH.menu_border);
  spr.setTextColor(TH.menu_hdr);

  spr.drawString("菜单", 40+x+(sx/2), 12+y, FONT_SMALL);
  spr.drawLine(1+x, 23+y, 76+sx, 23+y, TH.menu_border);

  spr.setFont(FONT_DEFAULT);
  spr.setTextColor(TH.menu_item);
  spr.fillRoundRect(6+x, 24+y+(2*16), 66+sx, 16, 2, TH.menu_hl_bg);

  int count = ITEM_COUNT(menu);
  // 只排可见项：隐藏的「收音机」不占行，其它顺序不变。
  int vis[ITEM_COUNT(menu)];
  int nv = 0;
  for(int i = 0; i < count; i++)
    if(!menuHidden(i)) vis[nv++] = i;
  int pos = 0;
  while(pos < nv && vis[pos] != menuIdx) pos++;
  if(pos >= nv) { pos = 0; menuIdx = vis[0]; }   // 选中的正好被隐藏时回到第一项
  for(int i=-2 ; i<3 ; i++)
  {
    const int item = vis[((pos + i) % nv + nv) % nv];
    // 「网络播放」这一项固定显示绿色，不跟随主题配色。
    const uint16_t itemColor = (item == MENU_NETPLAY) ? (uint16_t)0x07E0
                                                      : TH.menu_item;
    if(i==0) {
      // 「网络播放」：即使关闭了菜单放大，也强制在大号浮层里放大显示，并用绿色字体。
      const bool net = (item == MENU_NETPLAY);
      spr.setTextColor(net ? (uint16_t)0x07E0 : TH.menu_hl_text, TH.menu_hl_bg);
      drawZoomedMenu(menu[item], net, net ? (uint16_t)0x07E0 : 0);
    } else {
      spr.setTextColor(itemColor);
    }
    spr.setTextDatum(MC_DATUM);
    spr.drawString(menu[item], 40+x+(sx/2), 64+y+(i*16), FONT_SMALL);
  }
}

static void drawSettings(int x, int y, int sx)
{
  spr.setTextDatum(MC_DATUM);

  spr.fillRoundRect(x, 1+y, 76+sx, 110, 4, TH.menu_bg);
  spr.drawRoundRect(x, 1+y, 76+sx, 110, 4, TH.menu_border);
  spr.setTextColor(TH.menu_hdr);
  spr.drawString("设置", 40+x+(sx/2), 12+y, FONT_SMALL);
  spr.drawLine(1+x, 23+y, 76+sx, 23+y, TH.menu_border);

  spr.setFont(FONT_DEFAULT);
  spr.setTextColor(TH.menu_item);
  spr.fillRoundRect(6+x, 24+y+(2*16), 66+sx, 16, 2, TH.menu_hl_bg);

  int count = ITEM_COUNT(settings);
  for(int i=-2 ; i<3 ; i++)
  {
    if(i==0) {
      drawZoomedMenu(settings[abs((settingsIdx+count+i)%count)]);
      spr.setTextColor(TH.menu_hl_text, TH.menu_hl_bg);
    } else {
      spr.setTextColor(TH.menu_item);
    }

    spr.setTextDatum(MC_DATUM);
    spr.drawString(settings[abs((settingsIdx+count+i)%count)], 40+x+(sx/2), 64+y+(i*16), FONT_SMALL);
  }
}

static void drawRadioMenu(int x, int y, int sx)
{
  drawCommon("收音机", x, y, sx, true);

  int count = ITEM_COUNT(radioMenuIds);
  for(int i=-2 ; i<3 ; i++)
  {
    const char *item = radioMenuNames[abs((radioMenuIdx+count+i)%count)];
    if(i==0) {
      drawZoomedMenu(item);
      spr.setTextColor(TH.menu_hl_text, TH.menu_hl_bg);
    } else {
      spr.setTextColor(TH.menu_item);
    }

    spr.setTextDatum(MC_DATUM);
    spr.drawString(item, 40+x+(sx/2), 64+y+(i*16), FONT_SMALL);
  }
}

static void drawMode(int x, int y, int sx)
{
  drawCommon(menu[MENU_MODE], x, y, sx, true);

  int count = ITEM_COUNT(bandModeDesc);
  for(int i=-2 ; i<3 ; i++)
  {
    if(i==0) {
      drawZoomedMenu(bandModeDesc[abs((currentMode+count+i)%count)]);
      spr.setTextColor(TH.menu_hl_text, TH.menu_hl_bg);
    } else {
      spr.setTextColor(TH.menu_item);
    }

    spr.setTextDatum(MC_DATUM);
    if((currentMode!=FM) || (i==0))
     spr.drawString(bandModeDesc[abs((currentMode+count+i)%count)], 40+x+(sx/2), 64+y+(i*16), FONT_SMALL);
  }
}

static void drawStep(int x, int y, int sx)
{
  int count = getLastStep(currentMode) + 1;
  int idx   = bands[bandIdx].currentStepIdx + count;

  drawCommon(menu[MENU_STEP], x, y, sx, true);

  for(int i=-2 ; i<3 ; i++)
  {
    if(i==0) {
      drawZoomedMenu(steps[currentMode][abs((idx+i)%count)].desc);
      spr.setTextColor(TH.menu_hl_text, TH.menu_hl_bg);
    } else {
      spr.setTextColor(TH.menu_item);
    }

    spr.setTextDatum(MC_DATUM);
    spr.drawString(steps[currentMode][abs((idx+i)%count)].desc, 40+x+(sx/2), 64+y+(i*16), FONT_SMALL);
  }
}

static void drawSeek(int x, int y, int sx)
{
  drawCommon(menu[MENU_SEEK], x, y, sx);
  spr.fillArc(40+x+(sx/2), 66+y, 30, 27, 135, 270, TH.menu_param);
  spr.fillTriangle(40+x+(sx/2)-5, 66+y-32, 40+x+(sx/2)+5, 66+y-27, 40+x+(sx/2)-5, 66+y-22, TH.menu_param);
  spr.fillArc(40+x+(sx/2), 66+y, 30, 27, 315, 450, TH.menu_param);
  spr.fillTriangle(40+x+(sx/2)+5, 66+y+32, 40+x+(sx/2)-5, 66+y+27, 40+x+(sx/2)+5, 66+y+22, TH.menu_param);

  if(seekMode()==SEEK_SCHEDULE)
  {
    spr.drawCircle(40+x+(sx/2), 66+y, 10, TH.menu_param);
    spr.drawLine(40+x+(sx/2), 66+y, 40+x+(sx/2), 66+y-7, TH.menu_param);
    spr.drawLine(40+x+(sx/2), 66+y, 40+x+(sx/2)+4, 66+y+4, TH.menu_param);
  }
}

static void drawScan(int x, int y, int sx)
{
  drawCommon(menu[MENU_SCAN], x, y, sx);
  spr.setTextDatum(MC_DATUM);
  spr.setTextColor(TH.scan_rssi);
  spr.drawString("S", 40+x+(sx/2)-30, 66+y+30, FONT_SMALL);
  spr.setTextColor(TH.scan_snr);
  spr.drawString("N", 40+x+(sx/2)+30, 66+y+30, FONT_SMALL);

  spr.fillArc(40+x+(sx/2), 66+y, 30, 27, 135, 270, TH.menu_param);
  spr.fillTriangle(40+x+(sx/2)-5, 66+y-32, 40+x+(sx/2)+5, 66+y-27, 40+x+(sx/2)-5, 66+y-22, TH.menu_param);
  spr.fillArc(40+x+(sx/2), 66+y, 30, 27, 315, 450, TH.menu_param);
  spr.fillTriangle(40+x+(sx/2)+5, 66+y+32, 40+x+(sx/2)-5, 66+y+27, 40+x+(sx/2)+5, 66+y+22, TH.menu_param);

  spr.drawLine(40+x+(sx/2)-17, 66+y+5, 40+x+(sx/2)-4, 66+y+5, TH.menu_param);
  spr.drawLine(40+x+(sx/2)-4, 66+y+5, 40+x+(sx/2), 66+y-16+5, TH.menu_param);
  spr.drawLine(40+x+(sx/2), 66+y-16+5, 40+x+(sx/2)+4, 66+y+5, TH.menu_param);
  spr.drawLine(40+x+(sx/2)+4, 66+y+5, 40+x+(sx/2)+17, 66+y+5, TH.menu_param);
}

static void drawBand(int x, int y, int sx)
{
  drawCommon(menu[MENU_BAND], x, y, sx, true);

  int count = ITEM_COUNT(bands);
  for(int i=-2 ; i<3 ; i++)
  {
    if(i==0) {
      drawZoomedMenu(bands[abs((bandIdx+count+i)%count)].bandName);
      spr.setTextColor(TH.menu_hl_text, TH.menu_hl_bg);
    } else {
      spr.setTextColor(TH.menu_item);
    }

    spr.setTextDatum(MC_DATUM);
    spr.drawString(bands[abs((bandIdx+count+i)%count)].bandName, 40+x+(sx/2), 64+y+(i*16), FONT_SMALL);
  }
}

static void drawBandwidth(int x, int y, int sx)
{
  int count = getLastBandwidth(currentMode) + 1;
  int idx   = bands[bandIdx].bandwidthIdx + count;

  drawCommon(menu[MENU_BW], x, y, sx, true);

  for(int i=-2 ; i<3 ; i++)
  {
    if(i==0) {
      drawZoomedMenu(bandwidths[currentMode][abs((idx+i)%count)].desc);
      spr.setTextColor(TH.menu_hl_text, TH.menu_hl_bg);
    } else {
      spr.setTextColor(TH.menu_item);
    }

    spr.setTextDatum(MC_DATUM);
    spr.drawString(bandwidths[currentMode][abs((idx+i)%count)].desc, 40+x+(sx/2), 64+y+(i*16), FONT_SMALL);
  }
}

static void drawSleepMode(int x, int y, int sx)
{
  drawCommon(settings[MENU_SLEEPMODE], x, y, sx, true);

  int count = ITEM_COUNT(sleepModeDesc);
  for(int i=-2 ; i<3 ; i++)
  {
    if(i==0) {
      drawZoomedMenu(sleepModeDesc[abs((sleepModeIdx+count+i)%count)]);
      spr.setTextColor(TH.menu_hl_text, TH.menu_hl_bg);
    } else {
      spr.setTextColor(TH.menu_item);
    }

    spr.setTextDatum(MC_DATUM);
    spr.drawString(sleepModeDesc[abs((sleepModeIdx+count+i)%count)], 40+x+(sx/2), 64+y+(i*16), FONT_SMALL);
  }
}

static void drawUSBMode(int x, int y, int sx)
{
  drawCommon(settings[MENU_USBMODE], x, y, sx, true);

  int count = ITEM_COUNT(usbModeDesc);
  for(int i=-2 ; i<3 ; i++)
  {
    if(i==0) {
      drawZoomedMenu(usbModeDesc[abs((usbModeIdx+count+i)%count)]);
      spr.setTextColor(TH.menu_hl_text, TH.menu_hl_bg);
    } else {
      spr.setTextColor(TH.menu_item);
    }

    // Prevent repeats for short menus
    if (count < 5 && ((usbModeIdx+i) < 0 || (usbModeIdx+i) >= count)) {
      continue;
    }

    spr.setTextDatum(MC_DATUM);
    spr.drawString(usbModeDesc[abs((usbModeIdx+count+i)%count)], 40+x+(sx/2), 64+y+(i*16), FONT_SMALL);
  }
}

static void drawTCPMode(int x, int y, int sx)
{
  drawCommon(settings[MENU_TCPMODE], x, y, sx, true);

  int count = ITEM_COUNT(tcpModeDesc);
  for(int i=0 ; i<count ; i++)
  {
    if(i == tcpModeIdx)
    {
      drawZoomedMenu(tcpModeDesc[i]);
      spr.setTextColor(TH.menu_hl_text, TH.menu_hl_bg);
    }
    else
      spr.setTextColor(TH.menu_item);

    spr.setTextDatum(MC_DATUM);
    spr.drawString(tcpModeDesc[i], 40+x+(sx/2), 64+y+((i-tcpModeIdx)*16), FONT_SMALL);
  }
}

static void drawBleMode(int x, int y, int sx)
{
  drawCommon(settings[MENU_BLEMODE], x, y, sx, true);

  int count = ITEM_COUNT(bleModeDesc);
  for(int i=-2 ; i<3 ; i++)
  {
    if(i==0) {
      drawZoomedMenu(bleModeDesc[abs((bleModeMenuIdx+count+i)%count)]);
      spr.setTextColor(TH.menu_hl_text, TH.menu_hl_bg);
    } else {
      spr.setTextColor(TH.menu_item);
    }

    // Prevent repeats for short menus
    if (count < 5 && ((bleModeMenuIdx+i) < 0 || (bleModeMenuIdx+i) >= count)) {
      continue;
    }

    spr.setTextDatum(MC_DATUM);
    spr.drawString(bleModeDesc[abs((bleModeMenuIdx+count+i)%count)], 40+x+(sx/2), 64+y+(i*16), FONT_SMALL);
  }
}

#if RADIO_FW_UPDATE_MENU
static void drawUpdateFW(int x, int y, int sx)
{
  drawCommon(settings[MENU_UPDATEFW], x, y, sx, true);

  for(int i=0 ; i<ITEM_COUNT(updateFwActions) ; i++)
  {
    if(i == updateFwIdx)
    {
      drawZoomedMenu(updateFwActions[i]);
      spr.setTextColor(TH.menu_hl_text, TH.menu_hl_bg);
    }
    else
      spr.setTextColor(TH.menu_item);

    spr.setTextDatum(MC_DATUM);
    spr.drawString(updateFwActions[i], 40+x+(sx/2), 64+y+((i-updateFwIdx)*16), FONT_SMALL);
  }
}
#endif

static void drawWiFiMode(int x, int y, int sx)
{
  drawCommon(settings[MENU_WIFIMODE], x, y, sx, true);

  int count = ITEM_COUNT(wifiMenuNames);
  for(int i=-2 ; i<3 ; i++)
  {
    const char *item = wifiMenuNames[abs((wifiMenuIdx+count+i)%count)];
    if(i==0) {
      drawZoomedMenu(item);
      spr.setTextColor(TH.menu_hl_text, TH.menu_hl_bg);
    } else {
      spr.setTextColor(TH.menu_item);
    }

    spr.setTextDatum(MC_DATUM);
    spr.drawString(item, 40+x+(sx/2), 64+y+(i*16), FONT_SMALL);
  }
}

static void drawTheme(int x, int y, int sx)
{
  drawCommon(settings[MENU_THEME], x, y, sx, true);

  int count = getTotalThemes();
  for(int i=-2 ; i<3 ; i++)
  {
    if(i==0) {
      drawZoomedMenu(theme[abs((themeIdx+count+i)%count)].name);
      spr.setTextColor(TH.menu_hl_text, TH.menu_hl_bg);
    } else {
      spr.setTextColor(TH.menu_item);
    }

    spr.setTextDatum(MC_DATUM);
    spr.drawString(theme[abs((themeIdx+count+i)%count)].name, 40+x+(sx/2), 64+y+(i*16), FONT_SMALL);
  }
}

static void drawUILayout(int x, int y, int sx)
{
  drawCommon(settings[MENU_UI], x, y, sx, true);

  int count = ITEM_COUNT(uiLayoutDesc);
  for(int i=-2 ; i<3 ; i++)
  {
    if(i==0) {
      drawZoomedMenu(uiLayoutDesc[abs((uiLayoutIdx+count+i)%count)]);
      spr.setTextColor(TH.menu_hl_text, TH.menu_hl_bg);
    } else {
      spr.setTextColor(TH.menu_item);
    }

    // Prevent repeats for short menus
    if (count < 5 && ((uiLayoutIdx+i) < 0 || (uiLayoutIdx+i) >= count)) {
      continue;
    }

    spr.setTextDatum(MC_DATUM);
    spr.drawString(uiLayoutDesc[abs((uiLayoutIdx+count+i)%count)], 40+x+(sx/2), 64+y+(i*16), FONT_SMALL);
  }
}

static void drawRDSMode(int x, int y, int sx)
{
  drawCommon(settings[MENU_RDS], x, y, sx, true);

  int count = ITEM_COUNT(rdsMode);
  for(int i=-2 ; i<3 ; i++)
  {
    if(i==0) {
      drawZoomedMenu(rdsMode[abs((rdsModeIdx+count+i)%count)].desc);
      spr.setTextColor(TH.menu_hl_text, TH.menu_hl_bg);
    } else {
      spr.setTextColor(TH.menu_item);
    }

    spr.setTextDatum(MC_DATUM);
    spr.drawString(rdsMode[abs((rdsModeIdx+count+i)%count)].desc, 40+x+(sx/2), 64+y+(i*16), FONT_SMALL);
  }
}

static void drawUTCOffset(int x, int y, int sx)
{
  drawCommon(settings[MENU_UTCOFFSET], x, y, sx, true);

  int count = ITEM_COUNT(utcOffsets);
  uint8_t idx = utcOffsetIdx;

  for(int i=-2 ; i<3 ; i++)
  {
    if(i==0)
    {
      drawZoomedMenu(utcOffsets[abs((idx+count+i)%count)].desc);
      spr.setTextColor(TH.menu_hl_text, TH.menu_hl_bg);
    }
    else
    {
      spr.setTextColor(TH.menu_item);
    }

    spr.setTextDatum(MC_DATUM);
    spr.drawString(utcOffsets[abs((idx+count+i)%count)].desc, 40+x+(sx/2), 64+y+(i*16), FONT_SMALL);
  }
}

static void drawDateTimeHighlight(const char *text, uint8_t start, uint8_t length, int x, int y)
{
  char prefix[11];
  char value[5];
  snprintf(prefix, sizeof(prefix), "%.*s", start, text);
  snprintf(value, sizeof(value), "%.*s", length, text + start);

  int left = x - spr.textWidth(text, FONT_SMALL) / 2;
  int valueX = left + spr.textWidth(prefix, FONT_SMALL);
  int valueWidth = spr.textWidth(value, FONT_SMALL);

  spr.fillRoundRect(valueX - 1, y - 8, valueWidth + 2, 16, 2, TH.menu_hl_bg);
  spr.setTextDatum(ML_DATUM);
  spr.setTextColor(TH.menu_hl_text, TH.menu_hl_bg);
  spr.drawString(value, valueX, y, FONT_SMALL);
}

static void drawDateTime(int x, int y, int sx)
{
  static const uint8_t starts[] = { 0, 5, 8, 0, 3, 6 };
  static const uint8_t lengths[] = { 4, 2, 2, 2, 2, 2 };
  char date[16];
  char time[16];
  char zone[14];
  int offsetMinutes = getCurrentUTCOffset() * 15;
  int offsetMagnitude = abs(offsetMinutes);

  snprintf(zone, sizeof(zone), "(UTC%c%02d:%02d)",
    offsetMinutes < 0? '-' : '+', offsetMagnitude / 60, offsetMagnitude % 60);
  snprintf(date, sizeof(date), "%04u-%02u-%02u",
    (unsigned)dateTimeYear, (unsigned)dateTimeMonth, (unsigned)dateTimeDay);
  snprintf(time, sizeof(time), "%02u:%02u:%02u",
    (unsigned)dateTimeHour, (unsigned)dateTimeMinute, (unsigned)dateTimeSecond);

  drawCommon(settings[MENU_DATETIME], x, y, sx);
  drawZoomedMenu(settings[MENU_DATETIME]);

  int center = 40 + x + sx / 2;
  spr.setTextDatum(MC_DATUM);
  spr.setTextColor(TH.menu_item);
  spr.drawString(date, center, 41 + y, FONT_SMALL);
  spr.drawString(time, center, 64 + y, FONT_SMALL);
  spr.drawString(zone, center, 91 + y, FONT_SMALL);

  drawDateTimeHighlight(
    dateTimeField <= DATETIME_DAY ? date : time,
    starts[dateTimeField], lengths[dateTimeField], center,
    (dateTimeField <= DATETIME_DAY ? 41 : 64) + y
  );
}

// Popup menu of the 存储电台 screen: it sits to the right of the sidebar box.
static void drawMemoryPopup(int x, int y, int sx)
{
  const int px = x + 76 + sx + 6, py = 1 + y;
  const int pw = 160, ph = 96;

  spr.fillRoundRect(px, py, pw, ph, 4, TH.menu_bg);
  spr.drawRoundRect(px, py, pw, ph, 4, TH.menu_border);

  for(int i = 0; i < MEM_MENU_COUNT; i++)
  {
    const int cy = py + 13 + i * 20;
    const bool sel = (i == memMenuIdx);
    if(sel)
      spr.fillRoundRect(px + 6, cy - 8, pw - 12, 16, 2, TH.menu_hl_bg);
    spr.setTextDatum(MC_DATUM);
    spr.setTextColor(sel ? TH.text : TH.freq_hl_sel,
                     sel ? TH.menu_hl_bg : TH.menu_bg);
    spr.drawString(memMenuItems[i], px + pw / 2, cy, FONT_SMALL);
  }
}

// Sub-mode hint box of 保存 / 移动, to the right of the list box.
static void drawMemoryHint(int x, int y, int sx, const char *title,
                           const char *hint)
{
  const int px = x + 76 + sx + 6, py = 1 + y;
  const int pw = 160, ph = 56;

  spr.fillRoundRect(px, py, pw, ph, 4, TH.menu_bg);
  spr.drawRoundRect(px, py, pw, ph, 4, TH.menu_border);

  spr.setTextDatum(MC_DATUM);
  spr.setTextColor(TH.text, TH.menu_bg);
  spr.drawString(title, px + pw / 2, py + 16, FONT_SMALL);
  spr.setTextColor(TH.freq_hl_sel, TH.menu_bg);
  spr.drawString(hint, px + pw / 2, py + 38, FONT_SMALL);
}

// 删除 confirmation: the knob picks 确认 / 取消, a click answers. 取消 is the
// default selection, so a stray click cannot wipe a station.
static void drawMemoryConfirm()
{
  const int w = 200, h = 74, x = (320 - w) / 2, y = 42;

  spr.fillRoundRect(x, y, w, h, 4, TH.menu_bg);
  spr.drawRoundRect(x, y, w, h, 4, TH.menu_border);

  spr.setTextDatum(TC_DATUM);
  spr.setTextColor(TH.menu_hdr, TH.menu_bg);
  spr.drawString("删除电台", x + w / 2, y + 4, FONT_SMALL);
  spr.drawFastHLine(x + 4, y + 22, w - 8, TH.menu_border);

  char buf[32];
  snprintf(buf, sizeof(buf), "槽 %02d 的电台将被删除", memoryIdx + 1);
  spr.setTextColor(TH.text, TH.menu_bg);
  spr.drawString(buf, x + w / 2, y + 26, FONT_SMALL);

  static const char *const labels[] = { "确认", "取消" };
  const int bw = (w - 3 * 8) / 2, bh = 18;
  for(int i = 0; i < 2; i++)
  {
    const int bx = x + 8 + i * (bw + 8), by = y + 48;
    const bool sel = (i == memConfirmIdx);
    spr.fillRoundRect(bx, by, bw, bh, 3, sel ? TH.menu_hl_bg : TH.menu_bg);
    spr.drawRoundRect(bx, by, bw, bh, 3, TH.menu_border);
    spr.setTextDatum(MC_DATUM);
    spr.setTextColor(sel ? TH.text : TH.menu_item,
                     sel ? TH.menu_hl_bg : TH.menu_bg);
    spr.drawString(labels[i], bx + bw / 2, by + bh / 2, FONT_SMALL);
  }
}

// 存储电台 存储说明: a full-page document. It is drawn *instead of* the radio
// layout (see Draw.cpp), so no frequency, S-meter, scale or status line can
// show around or through it.
void drawMemoryHelp()
{
  const int x = 2, y = 2, w = DISPLAY_WIDTH - 4, h = DISPLAY_HEIGHT - 4;

  spr.fillRoundRect(x, y, w, h, 4, TH.menu_bg);
  spr.drawRoundRect(x, y, w, h, 4, TH.menu_border);
  spr.setTextDatum(TC_DATUM);
  spr.setTextColor(TH.menu_hdr, TH.menu_bg);
  spr.drawString("存储说明", x + w / 2, y + 4, FONT_SMALL);
  spr.drawFastHLine(x + 4, y + 22, w - 8, TH.menu_border);

  static const char *const lines[] =
  {
    "旋转：选择电台，空槽跳过",
    "点击：退回收音机",
    "按住0.3秒：打开右侧菜单",
    "保存：先跳到空槽，点击保存",
    "同频已存会提示，不重复保存",
    "删除：弹确认框，可取消",
    "移动：旋钮换空槽，点击确认",
  };

  spr.setTextDatum(TL_DATUM);
  spr.setTextColor(TH.text, TH.menu_bg);
  // 行距 17 和另外两个说明页一致：18 会让第 7 行压到下面「点击任意处关闭」。
  for(int i = 0; i < (int)ITEM_COUNT(lines); i++)
  {
    spr.fillCircle(x + 8, y + 28 + i * 17 + 6, 1, TH.text);
    spr.drawString(lines[i], x + 14, y + 28 + i * 17, FONT_SMALL);
  }

  spr.setTextColor(TH.menu_item, TH.menu_bg);
  spr.drawString("点击任意处关闭", x + 12, y + h - 16, FONT_SMALL);
}

static void drawFreqEntry(int x, int y, int sx)
{
  const int bx = x + 2, by = y + 2;
  // 高度按屏幕底部收边，保证下边框能画出来（原来固定 166 会超出屏幕被裁掉）。
  const int bw = 76 + sx, bh = DISPLAY_HEIGHT - by - 2;
  spr.fillRoundRect(bx, by, bw, bh, 4, TH.menu_bg);
  spr.drawRoundRect(bx, by, bw, bh, 4, TH.menu_border);
  spr.setTextDatum(MC_DATUM);
  spr.setTextColor(TH.menu_hdr, TH.menu_bg);
  spr.drawString("输入频率", bx + bw / 2, by + 12, FONT_SMALL);
  spr.drawLine(bx + 1, by + 22, bx + bw - 1, by + 22, TH.menu_border);

  // 已输入的数字
  spr.setTextColor(TH.menu_item, TH.menu_bg);
  spr.drawString(freqEntryBuf[0] ? freqEntryBuf : "----",
                 bx + bw / 2, by + 31, FONT_SMALL);

  // 解析后的频率：输入过程中实时显示，如 8810 -> 88.10M、14270 -> 14.270M
  char preview[16];
  freqEntryPreview(preview, sizeof(preview));
  spr.setTextColor(TH.menu_hdr, TH.menu_bg);
  spr.drawString(preview, bx + bw / 2, by + 46, FONT_SMALL);

  const int gx = bx + 3, gy = by + 55, cw = (bw - 6) / 3, ch = 18;
  static const char *const labels[12] =
  { "1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "删", "确" };

  for(int i = 0; i < FREQ_ENTRY_CELLS; i++)
  {
    int cx, cy, cwid;
    if(i < 12)
    {
      cx = gx + (i % 3) * cw;
      cy = gy + (i / 3) * ch;
      cwid = cw - 1;
    }
    else
    {
      cx = gx;
      cy = gy + 4 * ch;
      cwid = cw * 3 - 1;
    }
    const bool sel = (i == freqEntrySel);
    if(sel)
      spr.fillRoundRect(cx + 1, cy + 1, cwid - 2, ch - 2, 2, TH.menu_hl_bg);
    spr.setTextColor(sel ? TH.menu_hl_text : TH.menu_item,
                     sel ? TH.menu_hl_bg : TH.menu_bg);
    spr.drawString(i < 12 ? labels[i] : "关闭菜单",
                   cx + cwid / 2, cy + ch / 2, FONT_SMALL);
  }
}

static void drawMemory(int x, int y, int sx)
{
  char label_memory[16];
  sprintf(label_memory, "%s%02d", menu[MENU_MEMORY], memoryIdx + 1);
  drawCommon(label_memory, x, y, sx, true);

  int count = getTotalMemories();
  for(int i=-2 ; i<3 ; i++)
  {
    int j = abs((memoryIdx+count+i)%count);
    Memory memory = getMemory(j);

    // 移动电台: the station travels with the cursor. It is drawn in red at the
    // destination slot, its old slot looks empty, and only the confirming
    // click writes the change.
    if(memMoveUi && memMoveFrom >= 0 && memMoveFrom != memoryIdx)
    {
      if(j == memMoveFrom) memory.freq = 0;
      else if(j == memoryIdx) memory = getMemory(memMoveFrom);
    }

    char buf[16];
    const char *text = buf;
    const char *name = "";

    // The rows show the frequency only; a station label (when one is stored)
    // is the big text in the zoom window underneath.
    if(!memory.freq)
      text = "- - -";
    else
    {
      if(memory.mode==FM)
        sprintf(buf, "%3.2f %s", memory.freq / 1000000.0, bandModeDesc[memory.mode]);
      else
        sprintf(buf, "%5lu %s", memory.freq / 1000, bandModeDesc[memory.mode]);
      if(memory.name[0]) name = memory.name;
    }

    const bool moving = memMoveUi && j == memoryIdx;

    if(i==0) {
      drawZoomedMenu(name[0] ? name : text);
      spr.setTextColor(moving ? TH.text_warn : TH.menu_hl_text, TH.menu_hl_bg);
    } else {
      spr.setTextColor(TH.menu_item);
    }

    spr.setTextDatum(MC_DATUM);
    spr.drawString(text, 40+x+(sx/2), 64+y+(i*16), FONT_SMALL);
  }

  char buf[24];
  if(memSaveUi)
  {
    snprintf(buf, sizeof(buf), "保存到槽 %02d", memoryIdx + 1);
    drawMemoryHint(x, y, sx, buf, "点击保存，旋钮换空槽");
  }
  else if(memMoveUi)
  {
    snprintf(buf, sizeof(buf), "移动到槽 %02d", memoryIdx + 1);
    drawMemoryHint(x, y, sx, buf, "旋钮换空槽，点击确认");
  }

  if(memMenuUi) drawMemoryPopup(x, y, sx);
  if(memConfirmUi) drawMemoryConfirm();
}

static void drawVolume(int x, int y, int sx)
{
  drawCommon(menu[MENU_VOLUME], x, y, sx);
  drawZoomedMenu(menu[MENU_VOLUME]);
  spr.setTextDatum(MC_DATUM);

  spr.setTextColor(TH.menu_param);
  spr.drawNumber(volume, 40+x+(sx/2), 66+y, FONT_DIGITS);

  // The SI4732 RX_VOLUME register counts 0..63 in ~1 dB steps; show the
  // resulting attenuation next to the raw level.
  char dbBuf[24];
  snprintf(dbBuf, sizeof(dbBuf), "-%d dB (1dB/格)", 63 - volume);
  spr.setTextColor(TH.menu_item);
  spr.drawString(dbBuf, 40+x+(sx/2), 100+y, FONT_SMALL);

  if(muteOn(MUTE_MAIN))
  {
    for(int i=-3; i<4; i++)
    {
      spr.drawLine(40+x+(sx/2) + 30 + i, 66 + y - 30 + i, 40+x+(sx/2) - 30 + i, 66 + y + 30 + i, TH.menu_param);
    }
  }
}

static void drawAgc(int x, int y, int sx)
{
  drawCommon(menu[MENU_AGC_ATT], x, y, sx);
  drawZoomedMenu(menu[MENU_AGC_ATT]);
  spr.setTextDatum(MC_DATUM);
  spr.setTextColor(TH.menu_param);

  // G8PTN: Read back value is not used
  // rx.getAutomaticGainControl();
  if(!agcNdx && !agcIdx)
  {
    spr.setFont(&lgfx::fonts::Orbitron_Light_24);
    spr.drawString("AGC", 40+x+(sx/2), 48+y);
    spr.drawString("开", 40+x+(sx/2), 72+y);
    spr.setFont(FONT_DEFAULT);
  }
  else
  {
    char text[16];
    sprintf(text, "%2.2d", agcNdx);
    spr.drawString(text, 40+x+(sx/2), 60+y, FONT_DIGITS);
  }
}

static void drawSquelch(int x, int y, int sx)
{
  drawCommon(menu[MENU_SQUELCH], x, y, sx);
  drawZoomedMenu(menu[MENU_SQUELCH]);
  spr.setTextDatum(MC_DATUM);

  uint8_t squelchValue = currentSquelch[currentMode] & 0x7f;
  bool squelchParam = currentSquelch[currentMode] & 0x80;
  if(squelchValue)
  {
    spr.drawNumber(squelchValue, 40+x+(sx/2), 60+y, FONT_LARGE);
    spr.drawString(squelchParam? "dB":"dBuV", 40+x+(sx/2), 90+y, FONT_LARGE);
  }
  else
  {
    spr.drawString("关", 40+x+(sx/2), 60+y, FONT_LARGE);
    spr.drawString(squelchParam? "(snr)":"(rssi)", 40+x+(sx/2), 90+y, FONT_LARGE);
  }
}

static void drawSoftMuteMaxAtt(int x, int y, int sx)
{
  drawCommon(menu[MENU_SOFTMUTE], x, y, sx);
  drawZoomedMenu(menu[MENU_SOFTMUTE]);
  spr.setTextDatum(MC_DATUM);

  spr.setTextColor(TH.menu_param);
  spr.drawString("最大衰减", 40+x+(sx/2), 32+y, FONT_SMALL);
  spr.drawNumber(softMuteMaxAttIdx, 40+x+(sx/2), 60+y, FONT_LARGE);
  spr.drawString("dB", 40+x+(sx/2), 90+y, FONT_LARGE);
}

static void drawCal(int x, int y, int sx)
{
  drawCommon(settings[MENU_CALIBRATION], x, y, sx);
  drawZoomedMenu(settings[MENU_CALIBRATION]);
  spr.setTextDatum(MC_DATUM);

  spr.setTextColor(TH.menu_param);
  if (currentMode == USB)
  {
    spr.drawString("USB", 40+x+(sx/2), 35+y, FONT_SMALL);
    spr.drawNumber(getCurrentBand()->usbCal, 40+x+(sx/2), 65+y, FONT_LARGE);
  }
  else if (currentMode == LSB)
  {
    spr.drawString("LSB", 40+x+(sx/2), 35+y, FONT_SMALL);
    spr.drawNumber(getCurrentBand()->lsbCal, 40+x+(sx/2), 65+y, FONT_LARGE);
  }
  else
    spr.drawNumber(0, 40+x+(sx/2), 65+y, FONT_LARGE);  // Display zero or nothing for other modes

  spr.drawString("Hz", 40+x+(sx/2), 95+y, FONT_LARGE);
}

// Battery divider factor, plus the voltage it currently produces so the owner
// can trim it against a meter without leaving this screen.
static void drawBattCal(int x, int y, int sx)
{
  drawCommon(settings[MENU_BATTERYCAL], x, y, sx);
  drawZoomedMenu(settings[MENU_BATTERYCAL]);
  spr.setTextDatum(MC_DATUM);

  char buf[16];
  snprintf(buf, sizeof(buf), "%.2f", batteryCalibration());
  spr.setTextColor(TH.menu_param);
  spr.drawString(buf, 40+x+(sx/2), 58+y, FONT_LARGE);

  snprintf(buf, sizeof(buf), "%.2fV", batteryMonitor());
  spr.setTextColor(TH.menu_item);
  spr.drawString(buf, 40+x+(sx/2), 88+y, FONT_SMALL);
}

static void drawAvc(int x, int y, int sx)
{
  drawCommon(menu[MENU_AVC], x, y, sx);
  drawZoomedMenu(menu[MENU_AVC]);
  spr.setTextDatum(MC_DATUM);

  spr.setTextColor(TH.menu_param);
  if(isSSB() && ssbAvcHold)
  {
    spr.drawString("保持", 40+x+(sx/2), 60+y, FONT_LARGE);
    return;
  }
  spr.drawString("最大增益", 40+x+(sx/2), 32+y, FONT_SMALL);

  // Only show AVC for AM and SSB modes
  if(currentMode!=FM)
  {
    int currentAvc = isSSB()? SsbAvcIdx : AmAvcIdx;
    spr.drawNumber(currentAvc, 40+x+(sx/2), 60+y, FONT_LARGE);
    spr.drawString("dB", 40+x+(sx/2), 90+y, FONT_LARGE);
  }
}

static void drawFmRegion(int x, int y, int sx)
{
  drawCommon(settings[MENU_FM_REGION], x, y, sx, true);

  int count = ITEM_COUNT(fmRegions);
  for(int i=-2 ; i<3 ; i++)
  {
    if(i==0) {
      drawZoomedMenu(fmRegions[abs((FmRegionIdx+count+i)%count)].desc);
      spr.setTextColor(TH.menu_hl_text, TH.menu_hl_bg);
    } else {
      spr.setTextColor(TH.menu_item);
    }

    // Prevent repeats for short menus
    if (count < 5 && ((FmRegionIdx+i) < 0 || (FmRegionIdx+i) >= count)) {
      continue;
    }

    spr.setTextDatum(MC_DATUM);
    spr.drawString(fmRegions[abs((FmRegionIdx+count+i)%count)].desc, 40+x+(sx/2), 64+y+(i*16), FONT_SMALL);
  }
}

static void drawFmStereo(int x, int y, int sx)
{
  drawCommon(settings[MENU_FM_STEREO], x, y, sx, true);

  int count = ITEM_COUNT(fmStereoDesc);
  for(int i=-2 ; i<3 ; i++)
  {
    if(i==0) {
      drawZoomedMenu(fmStereoDesc[abs((fmStereoIdx+count+i)%count)]);
      spr.setTextColor(TH.menu_hl_text, TH.menu_hl_bg);
    } else {
      spr.setTextColor(TH.menu_item);
    }

    // Prevent repeats for short menus
    if (count < 5 && ((fmStereoIdx+i) < 0 || (fmStereoIdx+i) >= count)) {
      continue;
    }

    spr.setTextDatum(MC_DATUM);
    spr.drawString(fmStereoDesc[abs((fmStereoIdx+count+i)%count)], 40+x+(sx/2), 64+y+(i*16), FONT_SMALL);
  }
}

static void drawDspPatches(int x, int y, int sx)
{
  drawCommon(settings[MENU_DSP_PATCHES], x, y, sx, true);
  uint8_t slots[PATCH_SET_COUNT + 1], selected;
  uint8_t count = dspPatchSlots(slots, selected);
  for(int i = -2; i < 3; i++)
  {
    int item = selected + i;
    if(item < 0 || item >= count) continue;
    uint8_t slot = slots[item];
    if(i == 0)
    {
      drawZoomedMenu(patchSetNames[slot]);
      spr.setTextColor(TH.menu_hl_text, TH.menu_hl_bg);
    }
    else spr.setTextColor(TH.menu_item);
    spr.setTextDatum(MC_DATUM);
    spr.drawString(patchSetNames[slot], 40+x+(sx/2), 64+y+(i*16), FONT_SMALL);
  }
}

static void drawBrt(int x, int y, int sx)
{
  drawCommon(settings[MENU_BRIGHTNESS], x, y, sx);
  drawZoomedMenu(settings[MENU_BRIGHTNESS]);
  spr.setTextDatum(MC_DATUM);

  spr.setTextColor(TH.menu_param);
  spr.drawNumber(currentBrt, 40+x+(sx/2), 60+y, FONT_LARGE);
}

static void drawOffTimer(int x, int y, int sx)
{
  drawCommon(settings[MENU_OFFTIMER], x, y, sx);
  drawZoomedMenu(settings[MENU_OFFTIMER]);
  spr.setTextDatum(MC_DATUM);
  spr.setTextColor(TH.menu_param);
  // Show the live countdown, so the menu reads like a clock instead of a
  // fixed duration that never seems to move.
  uint16_t minutes = offTimerRemainingMinutes();
  char text[16];
  if(minutes) snprintf(text, sizeof(text), "%u", minutes);
  else strlcpy(text, "关", sizeof(text));
  spr.drawString(text, 40+x+(sx/2), 60+y, FONT_LARGE);
  if(minutes) spr.drawString("分", 40+x+(sx/2), 88+y, FONT_SMALL);
}

static void drawStandbyTimer(int x, int y, int sx)
{
  drawCommon(settings[MENU_STANDBYTIMER], x, y, sx);
  drawZoomedMenu(settings[MENU_STANDBYTIMER]);
  spr.setTextDatum(MC_DATUM);
  spr.setTextColor(TH.menu_param);
  uint16_t minutes = standbyTimerRemainingMinutes();
  char text[16];
  if(minutes) snprintf(text, sizeof(text), "%u", minutes);
  else strlcpy(text, "关", sizeof(text));
  spr.drawString(text, 40+x+(sx/2), 60+y, FONT_LARGE);
  if(minutes) spr.drawString("分", 40+x+(sx/2), 88+y, FONT_SMALL);
}

static void drawSleep(int x, int y, int sx)
{
  drawCommon(settings[MENU_SLEEP], x, y, sx);
  drawZoomedMenu(settings[MENU_SLEEP]);
  spr.setTextDatum(MC_DATUM);

  spr.setTextColor(TH.menu_param);
  if(currentSleep)
  {
    spr.drawNumber(currentSleep, 40+x+(sx/2), 60+y, FONT_LARGE);
    spr.drawString("秒", 40+x+(sx/2), 88+y, FONT_SMALL);
  }
  else
    spr.drawString("关", 40+x+(sx/2), 60+y, FONT_LARGE);
}

static void drawZoom(int x, int y, int sx)
{
  drawCommon(settings[MENU_ZOOM], x, y, sx);
  drawZoomedMenu(settings[MENU_ZOOM]);
  spr.setTextDatum(MC_DATUM);

  spr.setTextColor(TH.menu_param);
  spr.drawString(zoomMenu ? "开" : "关", 40+x+(sx/2), 60+y, FONT_LARGE);
}

static void drawScrollDir(int x, int y, int sx)
{
  drawCommon(settings[MENU_SCROLL], x, y, sx);
  drawZoomedMenu(settings[MENU_SCROLL]);

  spr.fillRect(37+x+(sx/2), 45+y, 5, 40, TH.menu_param);
  if(scrollDirection>0)
    spr.fillTriangle(39+x+(sx/2)-5, 45+y, 39+x+(sx/2)+5, 45+y, 39+x+(sx/2), 45+y-5, TH.menu_param);
  else
    spr.fillTriangle(39+x+(sx/2)-5, 85+y, 39+x+(sx/2)+5, 85+y, 39+x+(sx/2), 85+y+5, TH.menu_param);
}

static void drawEncoder(int x, int y, int sx)
{
  drawCommon(settings[MENU_ENCODER], x, y, sx);
  drawZoomedMenu(settings[MENU_ENCODER]);

  spr.setTextDatum(MC_DATUM);
  spr.setTextColor(TH.menu_param);
  spr.drawString(encoderHalfStep ? "30定位" : "20定位", 40+x+(sx/2), 58+y, FONT_LARGE);
  spr.setTextColor(TH.menu_item);
  spr.drawString(encoderHalfStep ? "15脉冲" : "20脉冲", 40+x+(sx/2), 88+y, FONT_SMALL);
}

static void drawInfo(int x, int y, int sx)
{
  char text[16];

  // Info box
  spr.setTextDatum(ML_DATUM);
  spr.setTextColor(TH.box_text);
  spr.fillRoundRect(x, 1+y, 76+sx, 110, 4, TH.box_bg);
  spr.drawRoundRect(x, 1+y, 76+sx, 110, 4, TH.box_border);

  spr.drawString("步进:", 6+x, 64+y+(-3*16), FONT_SMALL);
  spr.drawString(getCurrentStep()->desc, 48+x, 64+y+(-3*16), FONT_SMALL);

  spr.drawString("带宽:", 6+x, 64+y+(-2*16), FONT_SMALL);
  spr.drawString(getCurrentBandwidth()->desc, 48+x, 64+y+(-2*16), FONT_SMALL);

  if(!agcNdx && !agcIdx)
  {
    spr.drawString("AGC:", 6+x, 64+y+(-1*16), FONT_SMALL);
    spr.drawString("开", 48+x, 64+y+(-1*16), FONT_SMALL);
  }
  else
  {
    sprintf(text, "%2.2d", agcNdx);
    spr.drawString("衰减:", 6+x, 64+y+(-1*16), FONT_SMALL);
    spr.drawString(text, 48+x, 64+y+(-1*16), FONT_SMALL);
  }

  spr.drawString("音量:", 6+x, 64+y+(0*16), FONT_SMALL);
  if(muteOn(MUTE_MAIN) || muteOn(MUTE_SQUELCH))
  {
    spr.setTextColor(TH.box_off_text, TH.box_off_bg);
    sprintf(text, muteOn(MUTE_MAIN) ? "静音" : "%d/sq", volume);
    spr.drawString(text, 48+x, 64+y+(0*16), FONT_SMALL);
    spr.setTextColor(TH.box_text);
  }
  else
  {
    spr.setTextColor(TH.box_text);
    spr.drawNumber(volume, 48+x, 64+y+(0*16), FONT_SMALL);
  }

  // Draw RDS PI code, if present
  uint16_t piCode = getRdsPiCode();
  if(piCode && currentMode == FM)
  {
    sprintf(text, "%04X", piCode);
    spr.drawString("PI:", 6+x, 64+y + (1*16), FONT_SMALL);
    spr.drawString(text, 48+x, 64+y + (1*16), FONT_SMALL);
  }
  else
  {
    spr.drawString("AVC:", 6+x, 64+y + (1*16), FONT_SMALL);

    if(currentMode==FM)
      sprintf(text, "n/a");
    else if(isSSB() && ssbAvcHold)
      sprintf(text, "保持");
    else if(isSSB())
      sprintf(text, "%2.2ddB", SsbAvcIdx);
    else
      sprintf(text, "%2.2ddB", AmAvcIdx);

    spr.drawString(text, 48+x, 64+y + (1*16), FONT_SMALL);
  }

  // One line only has room for one item, so everything that is running takes
  // turns: both countdowns and the clock. With a single item there is nothing
  // to rotate, so the line stays steady instead of blinking.
  const char *clock = clockGet();
  uint16_t offMinutes = offTimerRemainingMinutes();
  uint16_t stbyMinutes = standbyTimerRemainingMinutes();
  uint8_t slots = (offMinutes ? 1 : 0) + (stbyMinutes ? 1 : 0) + (clock ? 1 : 0);
  uint8_t slot = slots ? (uint8_t)((millis() / BACKGROUND_REFRESH_TIME) % slots) : 0;
  uint8_t pick = 0xFF; // 0xFF: nothing to show
  uint8_t position = 0;
  if(offMinutes)  { if(slot == position) pick = 0; position++; }
  if(stbyMinutes) { if(slot == position) pick = 1; position++; }
  if(clock && slot == position) pick = 2;

  if(pick == 0 || pick == 1)
  {
    uint16_t countdown = pick == 0 ? offMinutes : stbyMinutes;
    snprintf(text, sizeof(text), "%02u:%02u", countdown / 60, countdown % 60);
    spr.drawString(pick == 0 ? "Zzz:" : "待机:", 6+x, 64+y+(2*16), FONT_SMALL);
    spr.drawString(text, 48+x, 64+y+(2*16), FONT_SMALL);
  }
  else if(pick == 2)
  {
    uint16_t year;
    uint8_t month, day, weekday;
    char date[6];
    const char *label = "时间:";

    if(clockGetDate(&year, &month, &day, &weekday))
    {
      if(month > 12 || day > 31) return;
      sprintf(date, "%02d.%02d", month, day);
      label = date;
    }

    spr.drawString(label, 6+x, 64+y+(2*16), FONT_SMALL);
    spr.drawString(clock, 48+x, 64+y+(2*16), FONT_SMALL);
  }
}

//
// Draw side bar (menu or information)
//
void drawSideBar(uint16_t cmd, int x, int y, int sx)
{
  if(sleepOn()) return;

  switch(cmd)
  {
    case CMD_MENU:       drawMenu(x, y, sx);       break;
    case CMD_SETTINGS:   drawSettings(x, y, sx);   break;
    case CMD_MODE:       drawMode(x, y, sx);       break;
    case CMD_STEP:       drawStep(x, y, sx);       break;
    case CMD_SEEK:       drawSeek(x, y, sx);       break;
    case CMD_SCAN:       drawScan(x, y, sx);       break;
    case CMD_BAND:       drawBand(x, y, sx);       break;
    case CMD_BANDWIDTH:  drawBandwidth(x, y, sx);  break;
    case CMD_THEME:      drawTheme(x, y, sx);      break;
    case CMD_UI:         drawUILayout(x, y, sx);   break;
    case CMD_VOLUME:     drawVolume(x, y, sx);     break;
    case CMD_AGC:        drawAgc(x, y, sx);        break;
    case CMD_SOFTMUTE:   drawSoftMuteMaxAtt(x, y, sx);break;
    case CMD_CAL:        drawCal(x, y, sx);        break;
    case CMD_BATTCAL:    drawBattCal(x, y, sx);    break;
    case CMD_AVC:        drawAvc(x, y, sx);        break;
    case CMD_FM_REGION:  drawFmRegion(x, y, sx);   break;
    case CMD_FM_STEREO:  drawFmStereo(x, y, sx);   break;
    case CMD_DSP_PATCHES: drawDspPatches(x, y, sx); break;
    case CMD_BRT:        drawBrt(x, y, sx);        break;
    case CMD_RDS:        drawRDSMode(x, y, sx);    break;
    case CMD_MEMORY:     drawMemory(x, y, sx);     break;
    case CMD_FREQENTRY:  drawFreqEntry(x, y, sx);  break;
    case CMD_OFFTIMER:   drawOffTimer(x, y, sx);   break;
    case CMD_STBYTIMER:  drawStandbyTimer(x, y, sx);break;
    case CMD_SLEEP:      drawSleep(x, y, sx);      break;
    case CMD_SLEEPMODE:  drawSleepMode(x, y, sx);  break;
    case CMD_USBMODE:    drawUSBMode(x, y, sx);    break;
    case CMD_TCPMODE:    drawTCPMode(x, y, sx);    break;
    case CMD_BLEMODE:    drawBleMode(x, y, sx);    break;
    case CMD_WIFIMODE:   drawWiFiMode(x, y, sx);   break;
    case CMD_RADIO:      drawRadioMenu(x, y, sx);  break;
#if RADIO_FW_UPDATE_MENU
    case CMD_UPDATEFW:   drawUpdateFW(x, y, sx);   break;
#endif
    case CMD_ZOOM:       drawZoom(x, y, sx);       break;
    case CMD_SCROLL:     drawScrollDir(x, y, sx);  break;
    case CMD_ENCODER:    drawEncoder(x, y, sx);    break;
    case CMD_UTCOFFSET:  drawUTCOffset(x, y, sx);  break;
    case CMD_DATETIME:   drawDateTime(x, y, sx);   break;
    case CMD_SQUELCH:    drawSquelch(x, y, sx);    break;
    default:             drawInfo(x, y, sx);       break;
  }
}
