#ifndef COMMON_H
#define COMMON_H

#include <stdint.h>
#include "Display.h"
#include <SI4735-fixed.h>

// R539: 可保存的 Wi-Fi 网络数量上限（Network.cpp 数组 + Web 配置表单共用）。
static constexpr int MAX_WIFI_NETWORKS = 9;

static constexpr uint16_t DISPLAY_WIDTH  = 320;
static constexpr uint16_t DISPLAY_HEIGHT = 170;
static constexpr uint32_t BACKGROUND_REFRESH_TIME = 5000; // Fallback screen refresh and date/time alternation interval (ms).
static constexpr uint32_t BMP_FILE_SIZE = 66 + (uint32_t)DISPLAY_WIDTH * DISPLAY_HEIGHT * 2;

// Shorthands for the LovyanGFX fonts used by the UI
// FONT_SMALL / FONT_LARGE are generated subset fonts (ASCII + the Chinese
// characters used by the UI), see FontCN16.h / FontCN24.h and tools/gen_font.py.
#include "FontCN16.h"
#include "FontCN24.h"
static constexpr const lgfx::IFont* FONT_DEFAULT = &lgfx::fonts::Font0;  // 6x8 system font
static constexpr const lgfx::IFont* FONT_SMALL   = &font_cn_16;          // 16px general UI text (含中文)
static constexpr const lgfx::IFont* FONT_LARGE   = &font_cn_24;          // 24px values and titles (含中文)
static constexpr const lgfx::IFont* FONT_DIGITS  = &lgfx::fonts::Font7;  // 48px 7-segment digits

#define RECEIVER_DESC  "ESP32-SI4732 Receiver"
#define RECEIVER_NAME  "ATS-Mini"
#define FIRMWARE_URL   "https://github.com/esp32-si4732/ats-mini"
#define MANUAL_URL     "https://esp32-si4732.github.io/ats-mini/manual.html"
#define AUTHORS_LINE1  "Authors: PU2CLR (Ricardo Caratti),"
#define AUTHORS_LINE2  "Volos Projects, Ralph Xavier, Sunnygold,"
#define AUTHORS_LINE3  "Goshante, G8PTN (Dave), R9UCL (Max Arnold),"
#define AUTHORS_LINE4  "Marat Fayzullin"

// Displayed firmware version. This repository starts over as the first upload:
// the version is exactly "ats-mini-cn-net". Later source updates only add
// the release iteration (-1, -2, ...) to the Git tag / Release title; VER_NAME
// and VER_APP stay unchanged so a new build can never be mistaken for an old one.
#define VER_NAME       "ats-mini-cn-net"
#define VER_APP        245  // Firmware version
#define VER_OTA          2  // OTA compatibility; bump when a full USB flash is required
#define VER_SETTINGS    71  // Settings version
#define VER_MEMORIES    72  // Memories version (72: names grew to MEMORY_NAME_LEN)
#define VER_BANDS       73  // Bands and VFO slots version
#define VER_STORAGE      0  // LittleFS storage version

// Modes
#define FM            0
#define LSB           1
#define USB           2
#define AM            3

// RDS Modes
#define RDS_OFF       0b00000000  // Off
#define RDS_PS        0b00000001  // Station name
#define RDS_CT        0b00000010  // Time
#define RDS_PI        0b00000100  // PI code
#define RDS_RT        0b00001000  // Radio text
#define RDS_PT        0b00010000  // Program type
#define RDS_RBDS      0b00100000  // Use US PTYs

// DSP patch options
#define DSP_PATCHES_DEFAULT      0

// FM stereo modes. The numbers are the order of the settings list (auto /
// stereo / mono), so the stored index, the menu, the web page, the remote
// status and backup files all agree without a translation table. Note that
// mono used to be 1, see the migration in Storage.cpp.
#define FM_STEREO_AUTO   0 // Let the receiver blend down to mono on weak signals
#define FM_STEREO_STEREO 1 // Pin the decoder to stereo, even on weak signals
#define FM_STEREO_MONO   2 // Force mono audio

// Sleep modes
#define SLEEP_LOCKED    0 // Screen off, encoder locked, radio keeps playing
#define SLEEP_CPU_OFF   1 // Light sleep with the receiver left running: the CPU
                          // stops, Wi-Fi and BLE are off, a click or a detent
                          // brings the whole unit back
#define SLEEP_LIGHT     2 // Screen off, radio keeps playing, BLE stays up
#define SLEEP_BLE_KEEPALIVE 3 // TV style standby: screen/audio/receiver off, BLE stays up

// CPU clock. The Arduino core runs setCpuFrequencyMhz(F_CPU / 1000000) before
// setup(), so CPU_FREQ_RUN is whatever the build was configured for (the fqbn's
// CPUFreq in sketch.yaml) -- never a hardcoded number that can drift away from
// it. Sleep drops to CPU_FREQ_SLEEP and wake restores CPU_FREQ_RUN, so the unit
// runs at the same clock for its whole uptime no matter how often it sleeps.
#define CPU_FREQ_RUN   (F_CPU / 1000000UL)
#define CPU_FREQ_SLEEP 80

// R484: 每秒滚动的 CPU 占用率(0~100)，由 ats-mini.ino 的 cpuUsageSample() 更新，
// 供网络播放变频判据读取；仅在网播激活时有效，空闲为 0。
uint8_t cpuUsagePercent();
// R549: EMA 平滑占用率，变频判据改读它，避免瞬时尖峰打断降档累计。
uint8_t cpuUsagePercentSmooth();

// Receiver
#define SEEK_TIMEOUT   600000  // Max seek timeout (ms)

#if defined(LILYGO_SI473X)

// SI4732/5 PINs for LilyGo T-Embed SI473x Shield
#define PIN_POWER_ON  46            // GPIO46   Board/shield power enable (1 = Enable)
#define RESET_PIN     16            // GPIO16   SI4732/5 Reset
#define ESP32_I2C_SCL  8            // GPIO8    SI4732/5 Clock
#define ESP32_I2C_SDA 18            // GPIO18   SI4732/5 Data
#define AUDIO_MUTE    17            // GPIO17   Hardware L/R mute, controlled by firmware (1 = Mute)
#define PIN_AMP_EN    -1            // T-Embed shield has no separate amp enable pin

// Display PINs
#define PIN_LCD_BL    15            // GPIO15   LCD backlight (PWM brightness control)
// All other pins are defined in the LovyanGFX configuration

// Rotary Enconder PINs
#define ENCODER_PIN_A  2            // GPIO02
#define ENCODER_PIN_B  1            // GPIO01
#define ENCODER_PUSH_BUTTON 0       // GPIO0

#else

// SI4732/5 PINs
#define PIN_POWER_ON  15            // GPIO15   External LDO regulator enable (1 = Enable)
#define RESET_PIN     16            // GPIO16   SI4732/5 Reset
#define ESP32_I2C_SCL 17            // GPIO17   SI4732/5 Clock
#define ESP32_I2C_SDA 18            // GPIO18   SI4732/5 Data
#define AUDIO_MUTE     3            // GPIO3    Hardware L/R mute, controlled by firmware (1 = Mute)
#define PIN_AMP_EN    10            // GPIO10   Hardware Audio Amplifer enable (1 = Enable)

// Display PINs
#define PIN_LCD_BL    38            // GPIO38   LCD backlight (PWM brightness control)
// All other pins are defined in the LovyanGFX configuration

// Rotary Enconder PINs
#define ENCODER_PIN_A  2            // GPIO02
#define ENCODER_PIN_B  1            // GPIO01
#define ENCODER_PUSH_BUTTON 21      // GPIO21

#endif

// Compute number of items in an array
#define ITEM_COUNT(array) (sizeof(array) / sizeof((array)[0]))
#define LAST_ITEM(array)  (ITEM_COUNT(array) - 1)

// BFO and Calibration limits (MAX_BFO + MAX_CAL <= 16000)
#define MAX_BFO       14000  // Maximum SSB offset from the receiver frequency, in Hz
#define MAX_CAL       2000   // Maximum range for currentCAL = +/- MAX_CAL

// Network connection modes
#define NET_OFF        0 // Do not connect to the network
#define NET_AP_ONLY    1 // Create access point, do not connect to network
#define NET_AP_CONNECT 2 // Create access point, connect to a network normally, if possible
#define NET_CONNECT    3 // Connect to a network normally, if possible
#define NET_SYNC       4 // Connect to sync time, then disconnect

// Bluetooth modes
#define BLE_OFF        0 // Bluetooth is disabled
#define BLE_ADHOC      1 // Ad hoc BLE serial protocol
#define BLE_HID        2 // BLE HID central
#define BLE_UNPAIR_ALL 3 // Clear all BLE bonds, then disable Bluetooth

// USB modes
#define USB_OFF        0 // USB is disabled
#define USB_ADHOC      1 // Ad hoc serial protocol

// TCP modes
#define TCP_OFF        0 // TCP control is disabled
#define TCP_ADHOC      1 // Ad hoc protocol over TCP

//
// Data Types
//

typedef struct
{
  const char *bandName;   // Band description
  uint8_t bandType;       // Band type (FM, MW, or SW)
  uint8_t bandMode;       // Band mode (FM, AM, LSB, or USB)
  uint32_t minimumFreq;   // Minimum frequency of the band in Hz
  uint32_t maximumFreq;   // Maximum frequency of the band in Hz
  uint32_t currentFreq;   // Default or current frequency in Hz
  int8_t currentStepIdx;  // Default frequency step
  int8_t bandwidthIdx;    // Index of the table bandwidthFM, bandwidthAM or bandwidthSSB;
  int16_t usbCal;         // USB calibration value
  int16_t lsbCal;         // LSB calibration value
} Band;

// Memory names are UTF-8 so Chinese station names fit. 25 bytes hold either
// 8 CJK characters (3 bytes each) or 24 ASCII ones, plus the terminator.
#define MEMORY_NAME_LEN 25

typedef struct __attribute__((packed))
{
  uint32_t freq;          // Frequency (Hz)
  uint8_t  band;          // Band
  uint8_t  mode;          // Modulation
  char     name[MEMORY_NAME_LEN]; // Name (UTF-8)
} Memory;

typedef struct
{
  uint32_t freq;          // Frequency in Hz
  const char *name;       // Frequency name
} NamedFreq;

typedef struct
{
  int8_t offset;          // UTC offset in 15 minute intervals
  const char *desc;       // Short description
} UTCOffset;

typedef struct
{
  // From https://www.skyworksinc.com/-/media/Skyworks/SL/documents/public/application-notes/AN332.pdf
  // Property 0x1100. FM_DEEMPHASIS
  uint8_t value;
  const char* desc;
} FMRegion;

//
// Global Variables
//

extern SI4735_fixed rx;
extern LGFX_Sprite spr;
extern LGFX tft;

extern bool pushAndRotate;
extern volatile bool seekStop;
extern uint8_t rssi;
extern uint8_t snr;

extern uint8_t volume;
extern uint8_t currentSquelch[];
extern uint32_t currentFrequency;  // Hz
extern uint8_t currentMode;
extern uint16_t currentCmd;
extern uint16_t currentBrt;
extern uint16_t currentSleep;
extern uint8_t sleepModeIdx;
extern bool zoomMenu;
extern int8_t scrollDirection;
extern bool encoderHalfStep;
extern uint8_t utcOffsetIdx;
extern uint8_t uiLayoutIdx;

extern int8_t FmAgcIdx;
extern int8_t AmAgcIdx;
extern int8_t SsbAgcIdx;
extern int8_t AmAvcIdx;
extern int8_t SsbAvcIdx;
extern bool ssbAvcHold;
extern int8_t AmSoftMuteIdx;
extern int8_t SsbSoftMuteIdx;
extern uint8_t rdsModeIdx;
extern uint8_t usbModeIdx;
extern uint8_t tcpModeIdx;
extern uint8_t bleModeIdx;
extern uint8_t wifiModeIdx;
extern uint8_t FmRegionIdx;
extern uint8_t fmStereoIdx;
extern bool audioClamp;
extern uint8_t dspPatchesIdx;

extern int8_t agcIdx;
extern int8_t agcNdx;
extern int8_t softMuteMaxAttIdx;
extern uint8_t disableAgc;

extern const int CALMax;

static inline bool isSSB() { return(currentMode>FM && currentMode<AM); }

void useBand(Band *band);
void setEncoderHalfStep(bool enabled);
uint16_t getReceiverFrequency(uint32_t freq);
int getCurrentBFO();
bool updateFrequency(int64_t newFreq, bool wrap = true);
bool doSeek(int16_t enc, int16_t enca);
bool clickFreq(bool shortPress);
uint8_t doAbout(int16_t enc);
bool consumeAbortPending();

// Battery.c
float batteryMonitor();
float batteryVoltage();              // cached cell volts, no ADC access (web task)
bool drawBattery(int x, int y);
void drawBatteryGauge(int x, int y, uint16_t bg); // icon only (网络播放 box)
int batteryPercent();                // 0..100, -1 before the first real reading
int batteryPercentForVoltage(float volts);  // g2: percent straight off the voltage (status line, self-consistent with the printed volts)
bool batteryCharging();              // true while the voltage trend says charging
float batteryCalibration();          // divider factor currently in use
void batterySetCalibration(float factor);  // clamped to 1.50 .. 3.00

// Scan.c (frequencies and steps in Hz)
void scanRun(uint32_t centerFreq, uint32_t step);
float scanGetRSSI(uint32_t freq);
float scanGetSNR(uint32_t freq);

// Station.c
const char *getStationName();
const char *getRadioText();
const char *getProgramInfo();
const char *getRdsTime();
uint16_t getRdsPiCode();
void clearStationInfo();
bool checkRds();
bool identifyFrequency(uint32_t freq, bool periodic = false);

// Network.cpp
int8_t getWiFiStatus();
char *getWiFiIPAddress();
void netInit(uint8_t netMode);
void netStop();
void netOpenAP();
void netAutoConnect();
void netTempConnect();               // 临时连接：90 秒连不上恢复原 Wi-Fi 模式
bool netTempConnectActive();         // 临时连接会话还在
bool netTempActive();                // 临时热点或临时连接进行中（禁止熄屏）
bool ntpIsAvailable();

void netSetScanHidden(bool enabled);
void netRequestConnect();
bool netTickTime();
bool netWifiAutoState();
void netWifiSetAuto(bool on);
void netWifiTickAuto(uint32_t now);
// R630: 全球通 WIFI 页——列出/手动连接已存 WiFi（仅本次生效，不写存储）
int  netWifiSavedCount();            // 已存 WiFi 个数（wifiNetworkCount）
const char *netWifiSavedSsid(int i); // 第 i 个已存 WiFi 的 SSID，越界返回 nullptr
bool netWifiConnectIndex(int i);     // 连指定序号的已存 WiFi；运行时锁定，重启恢复自动选最强
bool netWifiManualLocked();          // 是否处于手动锁定（暂停自动巡检抢回）

// Shared receiver control actions. Return whether the display needs updating.
bool handleRotation(int16_t enc, int16_t accelerated, bool pressed = false);
bool handleClick(bool shortPress);

// R683: 外部堆(PSRAM)空闲回收——判断界面是否正显示某列表、释放搜索结果缓存
bool menuPodcastEpisodesOpen();
bool menuQtfmPaneOpen();
bool menuSubsonicPaneOpen();
bool menuSearchPaneOpen();
void menuReleaseSearchCache();
// g69：距最近一次旋钮/点击的毫秒数（从没操作过=0xFFFFFFFF）——回收判据用。
uint32_t netUiIdleMs();
// g69：亮屏首帧取证——亮屏时刻，Draw 画完首帧后打一行并清零。
extern uint32_t g_wakeFrameMark;

#endif // COMMON_H
