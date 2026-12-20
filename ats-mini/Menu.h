#ifndef MENU_H
#define MENU_H

#include "Common.h"

// Band Types
#define FM_BAND_TYPE  0
#define MW_BAND_TYPE  1
#define SW_BAND_TYPE  2
#define LW_BAND_TYPE  3

// Commands
#define CMD_NONE       0x0000
#define CMD_FREQ       0x0100
#define CMD_BAND       0x1000 //-MENU MODE starts here
#define CMD_VOLUME     0x1100 // |
#define CMD_AGC        0x1200 // |
#define CMD_BANDWIDTH  0x1300 // |
#define CMD_STEP       0x1400 // |
#define CMD_MODE       0x1500 // |
#define CMD_MENU       0x1600 // |
#define CMD_SOFTMUTE   0x1700 // |
#define CMD_AVC        0x1800 // |
#define CMD_MEMORY     0x1900 // |
#define CMD_SEEK       0x1A00 // |
#define CMD_SCAN       0x1B00 // |
#define CMD_SQUELCH    0x1C00 //-+
#define CMD_SETTINGS   0x2000 //-SETTINGS MODE starts here
#define CMD_BRT        0x2100 // |
#define CMD_CAL        0x2200 // |
#define CMD_RDS        0x2300 // |
#define CMD_UTCOFFSET  0x2400 // |
#define CMD_FM_REGION  0x2500 // |
#define CMD_THEME      0x2600 // |
#define CMD_UI         0x2700 // |
#define CMD_ZOOM       0x2800 // |
#define CMD_SCROLL     0x2900 // |
#define CMD_SLEEP      0x2A00 // |
#define CMD_SLEEPMODE  0x2B00 // |
#define CMD_LOADEIBI   0x2C00 // |
#define CMD_USBMODE    0x2D00 // |
#define CMD_TCPMODE    0x2E00 // |
#define CMD_BLEMODE    0x2F00 // |
#define CMD_WIFIMODE   0x3000 // |
#define CMD_DATETIME   0x3100 // |
#define CMD_UPDATEFW   0x3200 // |
#define CMD_FM_STEREO  0x3300 // |
#define CMD_DSP_PATCHES 0x3400 // |
#define CMD_ABOUT      0x3500 // |
#define CMD_OFFTIMER   0x3600 // |
#define CMD_STBYTIMER  0x3700 // |
#define CMD_ENCODER    0x3800 // |
#define CMD_RADIO      0x3900 //-收音机子菜单
#define CMD_NETPLAY    0x3A00 //-网络播放桌面（全屏专用界面）
#define CMD_BATTCAL    0x3B00 //-电池分压校准
#define CMD_HELP       0x3C00 //-使用说明（主菜单一级项，整页文档）
#define CMD_FREQENTRY  0x3D00 //-输入频率（小键盘）
#define CMD_NETTV      0x3E00 //-网络电视（MJPEG 全屏专用界面，R191）

void drawNetPlayDesktop();       // full-screen network playback UI (Draw.cpp)
void drawNetPlayerMenu();        // popup control menu over the desktop
void drawNetValueBox();          // 音量 / 熄屏 / 休眠 value box while adjusting
void drawMemoryHelp();           // full-page 使用说明 (first-level menu item)
bool netPlayerUiActive();        // now-playing pane is showing
bool netPlayFailSheetActive();   // 播放失败详情页盖在播放页上
bool netPlayNeedsAnimation();    // a long line is scrolling, redraw periodically
void netPlayWarmupSet(bool on);  // R188: 主循环置位"起播预热期"，绘制层据此跳过纯动画
bool netPlayWarmup();            // R188: 起播预热期内为 true（频谱/滚动标题暂缓）
void netPlayProgressFastTick();  // R188F: 起播冻结期只刷进度条+时间码两小块到物理屏
void netPlaySpectrumFastTick();  // R372: 稳态播放局部重绘——只刷底部频谱柱到物理屏
void netPlayTitleFastTick();     // R375: 稳态播放局部重绘——只刷滚动标题行到物理屏
void netPlayLaneFastTick();      // R379: 稳态播放局部重绘——刷播放图标左侧的并发路数
bool netPlayLocalRedrawOk();     // R372: 稳态播放能否用局部快刷替代整屏（门控）
bool netPlaySteadyLocalOk();     // R708: 稳态网播界面（含列表页后台播）可完全局刷
void netPlayListFastTick();      // R708: 列表页稳态——信息条轮播/选中行滚动标题局部直画
bool netPlayCursorRedrawOk();    // R712: 转光标时能否只重绘右侧列表区（门控）
void netPlayCursorRedraw();      // R712: 转光标局部重绘——只重画右pane到spr并push，静态区不动
bool netPlayerMenuActive();      // popup control menu is open
void netPlayerMenuPlay();        // R656: 菜单「播放/暂停」动作，Web 控制按钮共用
void netPlayerMenuStop();        // R656: 菜单「停止播放」全套动作，Web 停止按钮共用
bool netPlaySysInfoActive();     // 系统信息 readout is on screen
void netPlayEnterStart();        // entering 网络播放: Wi-Fi prompt, then the desktop
void netPlayRestoreRadioWifi();  // leaving 网络播放: put the radio's Wi-Fi mode back
void netPlayMenuOpen();          // 1.2 s hold: open the 设置 sheet (never blanks on 网络播放)
bool netPlayMenuTick();          // auto-close after 5 s idle; true = redraw
bool netPlayTimersTick();        // 熄屏 / 休眠 countdowns; true = redraw
bool netPlayPodcastTick();       // 播客订阅后台拉取结果; true = redraw
bool netShareLoadingTick();      // async folder listing finished; true = redraw
bool mediaHeadTick();            // async 文件头探测 finished; true = redraw
void netLevelMeterFastTick();    // 只重画右上角电平条那一小块
bool netSysInfoTick();           // R248: 系统信息页差异门——读数变了才请求整屏重绘（不闪）
void netSysInfoFastTick();       // R245 保留未调用：tft 直画擦除重建会闪，已停用
bool netPlayScreenOff();         // the 熄屏 timer blanked the panel
bool netPlayWakePanel();         // wake a blanked panel only (no command); true = it was off
void netPlayHoldHint(uint8_t mode);
bool netSearchListActive();   // g18
void netSearchListBack();     // g18 // centred hold prompt: 0 none, 1 "←返回", 2 "设置", 3 "选择电台→", 4 "←输入搜台"
bool netSearchCursorRedrawOk();   // g53: 搜索页列表转动能否局刷（门控）
void netSearchCursorRedraw();     // g53: 搜索页列表转动局刷——只重画列表区到spr并push
bool netPlayGlobalUiActive();    // 全球通面板是否打开（供主循环长按计时用）
bool netPlaySearchShortStep();   // 搜索页短按：左侧进右侧 / 右侧回「选」；true = 已消化
uint8_t netPlaySearchHint();     // 搜索页短按提示：0 不在搜索页, 3 左侧, 4 右侧
void clickNetPlayBack();         // 0.4–1 s hold release: one step back

// 软重启确认框（收音机主菜单「软重启」/ 网络播放长按面板共用）：
// 打开、判定、转动切换「确定/取消」、点击执行、每秒倒计时、整屏叠加绘制。
void rebootAskOpen();
void sleepAskOpen();             // R577: 立即休眠——复用同一确认框，确定走深睡
bool rebootAskActive();
bool rebootAskTick();            // true = 需要重画（倒计时或自动取消）
void rebootAskRotate(int16_t enc);
void rebootAskClick(bool shortPress);
void rebootAskDraw();            // 画在整屏 sprite 上，pushSprite 之前调用
bool rebootReturnToNetplay();    // 读取并清除软重启的一次性界面返回标记
void rebootReturnMarkNetplay();  // R229：自动重启自愈前打标，重启后回网络播放

// R359 默认启动二选一弹窗（收音机主菜单「默认启动」）：
// 弹出后旋转在「网络播放 / 收音机」之间切换，点击立即写配置并关闭。
void defaultBootAskOpen();
bool defaultBootAskActive();
void defaultBootAskRotate(int16_t enc);
void defaultBootAskClick(bool shortPress);
void defaultBootAskDraw();       // 整屏 sprite 叠加，pushSprite 之前调用

// UI Layouts
#define UI_DEFAULT  0
#define UI_SMETER   1

// Seek modes
#define SEEK_DEFAULT  0
#define SEEK_SCHEDULE 1

//
// Data Types
//

typedef struct
{
  uint8_t idx;      // SI473X device bandwidth index
  const char *desc; // Bandwidth description
} Bandwidth;

typedef struct
{
  uint32_t freq;    // Frequency in Hz
  uint8_t band;
  uint8_t mode;
  int8_t stepIdx;
  int8_t bandwidthIdx;
} VfoState;

typedef struct
{
  int step;         // Tuning step in Hz
  const char *desc; // Step description
  uint8_t spacing;  // Receiver seek spacing: 10 kHz for FM, 1 kHz for AM/SSB
} Step;

typedef struct
{
  uint8_t mode;     // Combination of RDS_* values
  const char *desc; // Mode description
} RDSMode;

//
// Global Variables
//

extern Band bands[];
extern uint8_t memoryIdx;
void memoryMenuOpen();            // 0.3 s hold: popup menu right of the 存储电台 box
bool memoryTick(bool input);      // 5 s idle: back to the parent menu; true = redraw
bool freqEntryTick(bool input);   // 输入频率: 5 s idle exits without applying
// Menu cursors, exported so the remote status line can report where the
// receiver actually is instead of letting the app guess it.
extern int8_t menuIdx;
extern bool searchUi;   // g64：搜索页打开中（变频判据用）
extern int8_t settingsIdx;
extern uint8_t sleepModeIdx;
extern uint8_t fmStereoIdx;
extern uint8_t usbModeIdx;
extern uint8_t tcpModeIdx;
extern uint8_t bleModeMenuIdx;
extern uint8_t wifiModeIdx;
extern uint8_t rdsModeIdx;
extern const UTCOffset utcOffsets[];
extern const char *bandModeDesc[];
extern const FMRegion fmRegions[];
extern const char *const fmStereoDesc[];
extern const char *const sleepModeDesc[];
extern const char *const uiLayoutDesc[];
extern const char *const usbModeDesc[];
extern const char *const tcpModeDesc[];
extern const char *const bleModeDesc[];
extern const char *const wifiModeDesc[];
extern const RDSMode rdsMode[];
extern int bandIdx;
extern VfoState vfos[2];
extern uint8_t vfoIdx;
extern bool vfoInitialized;

void initVfo();
VfoState captureVfo();

uint8_t seekMode(bool toggle = false);
void drawSideBar(uint16_t cmd, int x, int y, int sx);
bool doSideBar(uint16_t cmd, int16_t enc, int16_t enca);
// 频率输入面板刚在第一格被逆时针关掉时，紧接着的顺时针一格重新打开面板。
bool menuFreqEntryReopen(int16_t enc);
void doSelectDigit(int16_t enc);
bool clickHandler(uint16_t cmd, bool shortPress);
void selectBand(uint8_t idx, bool drawLoadingPatch = true);
void applyFmStereo();
int getTotalBands();
int getTotalModes();
int getTotalFMRegions();
int getTotalFMStereoModes();
int getTotalSleepModes();
int getTotalUILayouts();
int getTotalUSBModes();
int getTotalTCPModes();
int getTotalBluetoothModes();
int getTotalWiFiModes();
Band *getCurrentBand();
uint8_t getFreqInputPos();
int getFreqInputStep();
const Step *getCurrentStep();
const Bandwidth *getCurrentBandwidth();
uint8_t getRDSMode();
int getTotalRDSModes();

int8_t getCurrentUTCOffset();
int getTotalUTCOffsets();

void doSoftMute(int16_t enc);
void doAgc(int16_t enc);
void doAvc(int16_t enc);
void doFmRegion(int16_t enc);
void doFmStereo(int16_t enc);
void doRDSMode(int16_t enc);
void doBandwidth(int16_t enc);
void doVolume(int16_t enc);
void doBrt(int16_t enc);
void doCal(int16_t enc);
void doStep(int16_t enc);
void doMode(int16_t enc);
void doBand(int16_t enc);

#endif // MENU_H
