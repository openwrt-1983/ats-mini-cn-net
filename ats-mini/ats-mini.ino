// =================================
// 修改前必读
// =================================
// 本工程所有改动必须遵守 ats-mini/实施规划.md（问题台账/实时规划）：
//   1) 先把要改的问题登记进去（编号、现象、验收标准），再动手；
//   2) 一次只改一条，改完问用户「第 N 条解决了吗？」；
//   3) 只有用户明确说“解决了”才能标记为已解决；
//   4) 文末「已否决的方案」不得重做；
//   5) 默认只编 16M（./build.sh 16M），只有用户明确说「全部编译 /
//      8M 也要」才编 8M；编译默认增量，clean 才全量；
//   6) 只向桌面 ~/Desktop 和归档 /mnt/sdc1/xz/ats 复制 16M 整片固件
//      （带 -b<N> 后缀），8M 一律不复制；
//   7) 桌面旧固件用 rm -f 直接永久删除，禁止进回收站；归档旧版不删。
//   8) 编译归档/复制桌面后不自动上传 GitHub Release，只有用户明确说
//      “上传”才传最新能用的一版（实施规划规则 30）。
// 任何 AI 或人接手本工程，先读该文档 + 规则清单再改代码。

// =================================
// INCLUDE FILES
// =================================
// build-tag b87

#include "Common.h"
#include "esp_attr.h"   // R525: DRAM_ATTR/IRAM_ATTR 段属性宏（编码器 ISR 用）
#include <Wire.h>
#include "Rotary.h"
#include "Button.h"
#include "Menu.h"
#include "Memories.h"
#include "Patches.h"
#include "NetDirect.h"
#include "Draw.h"
#include "Storage.h"
#include "Themes.h"
#include "Utils.h"
#include "EIBI.h"
#include "Remote.h"
#include "BleMode.h"
#include "TcpMode.h"
#include "Splash.h"
#include "HeapTrace.h"
#include "NetTraffic.h"   // R624: 页脚网络收发速率 + /log 网速心跳
#include "Web.h"
#include "NetRadio.h"
#include "NetTV.h"
#include "NetShare.h"
#include "SysLog.h"
#include <WiFi.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <freertos/portmacro.h>
#include <stdlib.h>

// =================================
// 崩溃定位钩子（R104）
// =================================
// Arduino 核心已经用 --wrap 接管了 esp_panic_handler，并对外提供
// set_arduino_panic_handler()。用它注册回调：panic 时把 PC、调用链前两级、
// 两个阶段标记写进 RTC 内存（掉电才清，panic 重启后仍在），下次 boot 行打出。
// 回调里只做赋值，不分配、不打印（panic 时堆和串口都不可靠）。
#define PANIC_SNAP_MAGIC 0x504E4331u   // 'PNC1'
RTC_NOINIT_ATTR static uint32_t panicSnapMagic;
RTC_NOINIT_ATTR static uint32_t panicSnapPc;
RTC_NOINIT_ATTR static uint32_t panicSnapCaller;
RTC_NOINIT_ATTR static uint32_t panicSnapCaller2;
RTC_NOINIT_ATTR static int32_t  panicSnapCore;
RTC_NOINIT_ATTR static uint32_t panicSnapSegA;
RTC_NOINIT_ATTR static uint32_t panicSnapSegB;

static void onPanic(arduino_panic_info_t *info, void *arg)
{
  (void)arg;
  panicSnapPc  = info ? (uint32_t)(uintptr_t)info->pc : 0;
  panicSnapCaller  = (info && info->backtrace_len > 0) ? info->backtrace[0] : 0;
  panicSnapCaller2 = (info && info->backtrace_len > 1) ? info->backtrace[1] : 0;
  panicSnapCore = info ? info->core : -1;
  panicSnapSegA = netShareDbgLast();
  panicSnapSegB = netShareDbg2();
  panicSnapMagic = PANIC_SNAP_MAGIC;
}
#include <time.h>

// SI473/5 and UI
#define MIN_ELAPSED_TIME         5  // 300
#define MIN_ELAPSED_RSSI_TIME  200  // RSSI check uses IN_ELAPSED_RSSI_TIME * 6 = 1.2s
#define ELAPSED_COMMAND      10000  // time to turn off the last command controlled by encoder. Time to goes back to the VFO control // G8PTN: Increased time and corrected comment
#define DEFAULT_VOLUME          22  // 电波收音机音量默认值；网络播放音量另存 /netradio.cfg，互不影响
#define DEFAULT_SLEEP            0  // Default sleep interval, range = 0 (off) to 255 in steps of 5
#define RDS_CHECK_TIME         250  // Increased from 90
#define SCHEDULE_CHECK_TIME   2000  // How often to identify the same frequency (ms)
#define RESET_HOLD_TIME       2500  // Encoder hold at power on before a factory reset starts

// =================================
// CONSTANTS AND VARIABLES
// =================================

int8_t agcIdx = 0;
uint8_t disableAgc = 0;
int8_t agcNdx = 0;
int8_t softMuteMaxAttIdx = 4;

volatile bool seekStop = false; // G8PTN: Added flag to abort seeking on rotary encoder detection
bool pushAndRotate = false;   // Combined physical/BLE gesture state for the display

long elapsedRSSI = millis();
long elapsedButton = millis();

long lastStrengthCheck = millis();
long lastRDSCheck = millis();
long lastScheduleCheck = millis();

long elapsedCommand = millis();
volatile int16_t encoderCount = 0;
volatile int16_t encoderCountAccel = 0;
uint32_t currentFrequency;

// AGC/ATTN index per mode (FM/AM/SSB)
int8_t FmAgcIdx = 0;                    // Default FM  AGGON  : Range = 0 to 37, 0 = AGCON, 1 - 27 = ATTN 0 to 26
int8_t AmAgcIdx = 0;                    // Default AM  AGCON  : Range = 0 to 37, 0 = AGCON, 1 - 37 = ATTN 0 to 36
int8_t SsbAgcIdx = 0;                   // Default SSB AGCON  : Range = 0 to 1,  0 = AGCON,      1 = ATTN 0

// AVC index per mode (AM/SSB)
int8_t AmAvcIdx = 48;                   // Default AM  = 48 (as per AN332), range = 12 to 90 in steps of 2
int8_t SsbAvcIdx = 48;                  // Default SSB = 48, range = 12 to 90 in steps of 2
bool ssbAvcHold = false;                // Temporary; cleared when the band/mode is reinitialized

// SoftMute index per mode (AM/SSB)
int8_t AmSoftMuteIdx = 4;               // Default AM  = 4, range = 0 to 32
int8_t SsbSoftMuteIdx = 4;              // Default SSB = 4, range = 0 to 32

// Menu options
uint8_t volume = DEFAULT_VOLUME;        // Volume, range = 0 (muted) - 63
uint8_t currentSquelch[4] = {0};        // Squelch per mode: lower 7 bits = threshold, high bit selects SNR (1) vs RSSI (0)
uint8_t FmRegionIdx = 0;                // FM Region

uint16_t currentBrt = 130;              // Display brightness, range = 10 to 255 in steps of 5
uint16_t currentSleep = DEFAULT_SLEEP;  // Display sleep timeout, range = 0 to 255 in steps of 5
long elapsedSleep = millis();           // Display sleep timer
bool zoomMenu = true;                   // Display zoomed menu item
int8_t scrollDirection = -1;            // Menu scroll direction (default: down arrow)
#if defined(LILYGO_SI473X)
bool encoderHalfStep = true;             // T-Embed defaults to half-step decoding
#else
// Standard hardware ships a 30-detent / 15-pulse encoder: half-step decoding
// produces exactly one count per mechanical detent.
bool encoderHalfStep = true;             // Standard hardware defaults to half-step decoding
#endif

// Background screen refresh
uint32_t background_timer = millis();   // Background screen refresh timer.

//
// Current parameters
//
uint16_t currentCmd  = CMD_NONE;
uint8_t  currentMode = FM;

// R191m: 主循环心跳。独立看门狗任务(见 setup)读它判断 loop 是否卡死。
// loop() 每轮开头 ++；若视频 WiFiClient 在 connect/read 里把 loop 堵死，
// 这个计数就不动，看门狗任务据此强制 ESP.restart() 自恢复。
// 用 volatile 跨任务可见；32 位自增本身原子。
volatile uint32_t gLoopBeat = 0;

// RTC 里记住“上次崩溃时在哪个界面”：1 = 网络播放，0 = 收音机。正常上电会
// 被 magic 校验重置；崩溃/看门狗复位时保留，用来决定重启后回到哪一页。
RTC_NOINIT_ATTR static uint32_t rtcScreenMagic;
RTC_NOINIT_ATTR static uint32_t rtcScreenNetplay;
#define RTC_SCREEN_MAGIC 0x4E505331ul

uint8_t  rssi = 0;
uint8_t  snr  = 0;

//
// Devices
//
Rotary encoder  = Rotary(ENCODER_PIN_B, ENCODER_PIN_A, encoderHalfStep);
ButtonTracker pb1 = ButtonTracker();

// 按键采样（10ms 定时器）: debouncing inside loop() missed whole presses while
// a frame took longer than the press (long marquee redraw; /log showed a raw
// GPIO edge with no 按下). The timer samples the pin at a fixed rate and latches
// the edges; loop() only consumes them, so a slow frame cannot swallow a click.
static portMUX_TYPE btnMux = portMUX_INITIALIZER_UNLOCKED;
static volatile bool btnDownNow = false;
static volatile bool btnClickEv = false;
static volatile bool btnShortEv = false;
static volatile uint32_t btnDownAt = 0;
static bool btnWasDown = false;
// R190: set the instant a detent wakes the panel while the button is still
// physically held. That press is a wake gesture; its release must not become a
// click/short command. Cleared on the up edge (or a timeout for a stuck pad),
// so it is bound to one physical press and can never swallow the next one.
static volatile bool wakePressActive = false;
static uint32_t wakePressAt = 0;
// R190 第六次修复: after the wake press is released, the debounced ButtonTracker
// still needs up to 50 ms (one 10 ms sample past DEBOUNCE_INTERVAL) to emit the
// click from that release. Keep swallowing clicks for that settling window so
// the release can never land as a command after wakePressActive is cleared.
// Set ONLY on the real GPIO release edge; never armed by a timer, so it cannot
// be cleared while the user still holds the knob (that was the fifth fix's bug).
static volatile uint32_t wakeClickMuteUntil = 0;
// R190 第七次修复: loop() has a 3 s safety timeout that clears wakePressActive
// while the knob may STILL be physically held. In that case the sixth fix never
// armed wakeClickMuteUntil (it was armed only when wakePressActive was still
// set), so the eventual release click leaked through as a command. This arm is
// set together with the wake mark and cleared ONLY on the real GPIO release
// edge -- the 3 s timeout deliberately does not touch it -- so a long hold
// keeps its release muted no matter how long the user holds the knob.
static volatile bool wakeReleaseArmed = false;

// Mark the physically held press as a wake gesture. Used by every wake path
// (main-loop detent and the CPU-off self-wake inside cpuOffSleepEnter), so the
// sampler drops the release click no matter which code path noticed the wake.
void wakePressMark()
{
  portENTER_CRITICAL(&btnMux);
  wakePressActive = true;
  wakeReleaseArmed = true;
  wakePressAt = millis();
  portEXIT_CRITICAL(&btnMux);
}

static void buttonPollCb(void *)
{
  // R190 第六次修复: read the RAW pin, not the debounced state. On wake the
  // tracker was just reset (Utils.cpp:1068), so its debounced isPressed stays
  // false for the first 50 ms even while the knob is physically held down.
  // Using that stale flag here cleared wakePressActive before the release
  // click was even generated, so every earlier fix leaked one click. The raw
  // pin is authoritative for "is the wake gesture still in progress".
  const bool rawPressed = digitalRead(ENCODER_PUSH_BUTTON) == LOW;
  // R647 审查修复：H4 pb1 的去抖状态此前在临界区外更新，与主循环/Utils.cpp 侧
  // 无锁的 pb1.update()/pb1.reset() 并发读写同一组去抖变量，会产生幻影/丢失
  // 点击（R190 七连修的根因嫌疑）。pb1 的全部读写从此收进 btnMux 临界区：
  // 主循环侧不再直接摸 pb1（改走 buttonTrackerResetSafe()/buttonDownLatched()）。
  portENTER_CRITICAL(&btnMux);
  const ButtonTracker::State st = pb1.update(rawPressed);
  if(st.isPressed && !btnWasDown) btnDownAt = millis();
  btnWasDown = st.isPressed;
  btnDownNow = st.isPressed;
  // Capture the mute state BEFORE arming/clearing it on the release edge: the
  // release tick is when the debounced tracker finally reports wasClicked,
  // and that click must be dropped. Clearing first would let it through.
  const bool droppingWakeRelease =
      wakePressActive ||
      (wakeClickMuteUntil && (int32_t)(millis() - wakeClickMuteUntil) < 0);
  // Only a genuine GPIO release ends the wake gesture. Do NOT use st.isPressed
  // here (debounce lag): that is exactly what made fix #5 fail.
  // Use wakeReleaseArmed, NOT wakePressActive: loop()'s 3 s timeout clears the
  // latter while the knob is still held, which would skip arming the settle
  // window and leak the eventual release click (the sixth fix's gap).
  if(!rawPressed && wakeReleaseArmed)
  {
    wakeReleaseArmed = false;
    // Arm the settle window on the real release edge. Covers the tracker's
    // 50 ms debounce so a click generated after the flag cleared is still
    // swallowed. 80 ms is short enough not to eat the user's next real click.
    wakeClickMuteUntil = millis() + 80;
    if(wakePressActive) wakePressActive = false;
  }
  if(!droppingWakeRelease)
  {
    if(st.wasClicked) btnClickEv = true;
    if(st.wasShortPressed) btnShortEv = true;
  }
  portEXIT_CRITICAL(&btnMux);
  // R238：采样器是 esp_timer 回调（高优先级任务上下文），这里绝不调用 sysLog。
  // sysLog 内部持自旋锁并做 vsnprintf/memcpy，一旦回调抢占了正持锁的主循环，
  // 就是经典优先级反转/死锁，会让 IDLE 饿死 → interrupt watchdog（PC0）。
  // b317 在这加过诊断日志，正是长按硬崩的嫌疑源，本版移除；诊断留在主循环侧。
  // R190 的诊断日志（evt / handleClick）已删除：R190 已关单，而这两条每点击
  // 打两行，把 24 条日志环刷满，真正的网络电视/连接事件反而被冲掉、排查时
  // 看不到现场。需要时从 SysLog 的其他标签看事件。
}

// R647 审查修复：H4 供主循环侧（Utils.cpp 等）使用的安全接口：pb1 与按键锁存
// 状态只准在 btnMux 临界区内读写。Utils.cpp 原来裸调 pb1.reset() /
// pb1.update()，与 esp_timer 回调并发读写去抖状态，是幻影/丢失点击的根因。
void buttonTrackerResetSafe()
{
  portENTER_CRITICAL(&btnMux);
  pb1.reset();
  portEXIT_CRITICAL(&btnMux);
}

// R647 审查修复：H4 导出锁存按键状态查询：btnDownNow 是本文件 static，外部
// 不可见，Utils.cpp 的 waitEncoderRelease() 改为轮询本函数（buttonPollCb 已
// 在临界区内更新 btnDownNow），不再另起一个无锁的 pb1.update() 轮询。
bool buttonDownLatched()
{
  portENTER_CRITICAL(&btnMux);
  const bool down = btnDownNow;
  portEXIT_CRITICAL(&btnMux);
  return(down);
}
LGFX tft;
LGFX_Sprite spr(&tft);
SI4735_fixed rx;

//
// Hardware initialization and setup
//
// Build fingerprint printed by /log. The sketch is regenerated and compiled on
// every build, so this string changes with each firmware image even when only a
// library file was edited (__TIME__ in Web.cpp would not).
const char *fwBuildStamp()
{
  // The trailing tag is bumped on every build so the sketch file content always
  // changes: arduino-cli caches by content, and without it the stamp would stay
  // at the previous build's time. Date/time follow the Chinese format:
  // 2026-11-22 21:02:14 (YYYY-MM-DD, 24 h).
  static char stamp[48] = {0};
  if(!stamp[0])
  {
    static const char months[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    const char *d = __DATE__;                     // "Nov 22 2026"
    int mon = 1;
    for(int i = 0; i < 12; i++)
      if(strncmp(d, months + i * 3, 3) == 0) { mon = i + 1; break; }
    snprintf(stamp, sizeof(stamp), "ats-mini-cn-net %04d-%02d-%02d %s",
             atoi(d + 7), mon, atoi(d + 4), __TIME__);
  }
  return stamp;
}

// 界面绘制（中文字库 + 全屏 sprite + String 临时对象）在 Arduino 默认的 8 KB
// 主循环栈上余量很小，WebDAV 浏览页是最深的绘制路径，会把栈打穿（表现为点进
// 目录就 panic，日志停在某个阶段号上）。把主循环栈提到 16 KB。
// R579(2026-12-12): 16KB→13KB(R578)→9KB。实测最大用量约4.0KB，9KB 余量约5KB。
// 注意历史前科：Arduino 默认 8KB 时 WebDAV 深目录绘制曾打穿栈 panic，9KB 仅比 8KB 多 1KB，
// 风险偏高，必须实测 WebDAV 深目录/AAC，若复测出 panic 立即回退 16384。
SET_LOOP_TASK_STACK_SIZE(9216);

void setup()
{
  // R353: 开机第一枪——把 mbedTLS 全局 alloc 切到 PSRAM。
  // 必须在任何 WiFiClientSecure / HTTPClient 调用之前。
  // 这里就定好之后，整机所有 TLS（Subsonic API、Ota、内置播放器）
  // 都统一走 PSRAM，内部堆稳定释放 20~40KB。
  NetDirect::setupMbedtlsPsram();

  // R618: Web「设置」页勾选的堆统计调试钩子，按 RTC 临时标志决定是否启用。
  // 勾选→从内部 SRAM 分配约7KB登记簿（htSetEnabled 内部做）；不勾→纯透传零占用。
  // 开关只在 RTC，不进 NVS/备份；重启才生效，改勾选后必须重启设备。
  htSetEnabled(htRtcOn());

  // Keep the C library clock in UTC; display offsets are applied separately.
  setenv("TZ", "UTC0", 1);
  tzset();

  // Enable serial port
  Serial.begin(115200);
  Serial.printf("\n[boot] reset reason: %s (%d)\n", resetReasonAscii(),
                (int)esp_reset_reason());
  // First line of every boot: proves the log buffer works and leaves a marker
  // in the RTC ring, so a later crash always has at least this entry.
  sysLog("boot", "启动 复位=%s 段%u/%u", resetReasonAscii(),
         (unsigned)netShareDbgLast(), (unsigned)netShareDbg2());
  // R682: 开机打一行钩子实际状态，方便核对：默认关；显示"开"说明 RTC 里还留着
  // 上次在 /debug 勾选的临时标志（软重启/不断电刷机不会清，取消勾选或断电即关）。
  sysLog("boot", "堆统计调试钩子=%s",
         htEnabled() ? "开(上次RTC勾选)" : "关");
  // 上一次是 panic 就把崩溃现场写出来（写进 RTC 日志环，重启后不会丢）。
  // 段A=主循环阶段，段B=后台浏览任务阶段（200 进入 / 201 换表前 / 203 free 前 /
  // 205 http.end 前 / 207 写缓存前）。
  if(panicSnapMagic == PANIC_SNAP_MAGIC)
  {
    sysLog("boot", "崩点 核%d PC0x%08X 调用0x%08X/0x%08X 段A%u 段B%u",
           (int)panicSnapCore, (unsigned)panicSnapPc,
           (unsigned)panicSnapCaller, (unsigned)panicSnapCaller2,
           (unsigned)panicSnapSegA, (unsigned)panicSnapSegB);
    panicSnapMagic = 0;
  }
  set_arduino_panic_handler(onPanic, nullptr);
  // RTC 界面记忆：magic 不对（冷启动的随机值）就重置为“收音机”。
  if(rtcScreenMagic != RTC_SCREEN_MAGIC)
  {
    rtcScreenMagic = RTC_SCREEN_MAGIC;
    rtcScreenNetplay = 0;
  }
  // Encoder pins. Enable internal pull-ups
  pinMode(ENCODER_PUSH_BUTTON, INPUT_PULLUP);
  pinMode(ENCODER_PIN_A, INPUT_PULLUP);
  pinMode(ENCODER_PIN_B, INPUT_PULLUP);

  // Back from long press standby: release the holds that kept the supply rails
  // low. The rest of the wake handling waits until the rails are defined again.
  bool standbyWake = standbyWoke();

  // Initially disable the audio amplifier until the SI4732 has been setup,
  // if the target board exposes a separate amplifier enable pin.
  if(PIN_AMP_EN >= 0)
  {
    pinMode(PIN_AMP_EN, OUTPUT);
    digitalWrite(PIN_AMP_EN, LOW);
  }

  // Firmware owns the mute pin so library power-up cannot release it
  pinMode(AUDIO_MUTE, OUTPUT);
  digitalWrite(AUDIO_MUTE, LOW); // Keep inactive until the hardware setting is loaded.

  // Enable SI4732 VDD
  pinMode(PIN_POWER_ON, OUTPUT);
  digitalWrite(PIN_POWER_ON, HIGH);
  delay(100);

  // Back from standby: the wake press started before this code ran (boot
  // loader, PSRAM, flash), so holding it a little longer is the same two second
  // gesture that put the unit to sleep. A press released too early goes
  // straight back to standby and never returns from here.
  if(standbyWake) standbyWakeConfirm();

  // The line below may be necessary to setup I2C pins on ESP32
  Wire.begin(ESP32_I2C_SDA, ESP32_I2C_SCL);

  // TFT display brightness control (PWM)
  // Note: At brightness levels below 100%, switching from the PWM may cause power spikes and/or RFI
  ledcAttach(PIN_LCD_BL, 20000, 8);  // Pin assignment, 20kHz, 8-bit: fully above the audible range
  ledcWrite(PIN_LCD_BL, 0);          // Default value 0%

  // TFT display setup
  tft.init();
  tft.setRotation(3);

  tft.fillScreen(TH.bg);
  spr.setPsram(true);
  spr.setColorDepth(16);
  spr.createSprite(DISPLAY_WIDTH, DISPLAY_HEIGHT);
  // R560: 库内部 ps_malloc 的整屏 sprite，外部拿不到指针，按固定大小登记统计
  htTrackStatic(HT_DISPLAY_SPRITE, (size_t)DISPLAY_WIDTH * DISPLAY_HEIGHT * 2,
                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  spr.setTextDatum(MC_DATUM);
  spr.setFont(&lgfx::fonts::Orbitron_Light_24);
  spr.setTextColor(TH.text, TH.bg);

  // Factory reset: the encoder button is held down at power on. The press has
  // to survive RESET_HOLD_TIME with a countdown on screen, because a finger
  // resting on the knob while the battery is inserted would otherwise wipe
  // every setting *and* format LittleFS (network-radio config, splash image, DSP
  // patches) on a plain power-up. Releasing early cancels and boots normally.
  // A standby wake arrives with the button down as well; that press is the
  // wake gesture, not a reset request.
  //
  // The gesture is only offered on a genuine power-on. After a watchdog or
  // panic reboot the finger that is still holding the knob (it woke the unit
  // moments before the crash) would sit on this prompt for as long as it stays
  // down, and one crash loop would then wipe every stored setting -- which is
  // exactly what happened while the "CPU off" wake path was still resetting
  // the chip. Any other reset reason boots with the stored settings; the
  // factory reset remains available by holding the button across a power
  // cycle, as documented.
  if(!standbyWake && esp_reset_reason() == ESP_RST_POWERON && digitalRead(ENCODER_PUSH_BUTTON)==LOW)
  {
    ledcWrite(PIN_LCD_BL, 255);       // Default value 255 = 100%
    tft.setTextSize(2);
    tft.setTextColor(TH.text, TH.bg);
    tft.println(getVersion(true));
    tft.println();

    int16_t countdownY = tft.getCursorY();
    tft.setTextSize(1);

    uint32_t holdStart = millis();
    bool confirmed = true;
    while(millis() - holdStart < RESET_HOLD_TIME)
    {
      if(digitalRead(ENCODER_PUSH_BUTTON) != LOW)
      {
        confirmed = false;
        break;
      }
      unsigned left = (RESET_HOLD_TIME - (millis() - holdStart) + 999) / 1000;
      tft.setCursor(0, countdownY);
      tft.setTextColor(TH.text_warn, TH.bg);
      tft.printf("Hold to reset: %us  ", left);
      delay(50);
    }

    if(confirmed)
    {
      nvsErase();
      diskInit(true);

      tft.setCursor(0, countdownY);
      tft.setTextSize(2);
      tft.setTextColor(TH.text_warn, TH.bg);
      tft.print("Resetting Preferences");
    }
    else
    {
      // Released in time: nothing was touched, boot with the stored settings.
      tft.setCursor(0, countdownY);
      tft.setTextColor(TH.text_warn, TH.bg);
      tft.print("Reset canceled.                ");
    }

    // Swallow the release so it is not seen as a click later, but never hang
    // here: a stuck key must not leave the unit on this screen forever.
    uint32_t released = millis();
    while(digitalRead(ENCODER_PUSH_BUTTON) == LOW && (uint32_t)(millis() - released) < 3000) delay(100);
  }

  // Initialize flash file system
  diskInit();

  // R233：diskInit() 挂载 LittleFS 后才能读上一轮自愈重启前刷的日志快照。
  // 恢复整环到工作缓冲（现场优先于本次 boot 行），读完快照即删。
  // 死机/看门狗没写快照，这里什么也不做，仍靠 RTC 64 条镜像兜底。
  sysLogRestoreFlash();

  if(!ESP.getPsramSize() || !memoriesInit()) {
    ledcWrite(PIN_LCD_BL, 255);       // Default value 255 = 100%
    tft.setTextSize(2);
    tft.setTextColor(TH.text_warn, TH.bg);
    tft.println("PSRAM not detected");
#ifdef CONFIG_SPIRAM_MODE_OCT
    tft.println("(try the QSPI f/w version)");
#else
    tft.println("(try the OSPI f/w version)");
#endif
  // R647 审查修复：L2 停机忙等改喂狗延时，让 IDLE/看门狗仍能运行
  while(1){ delay(1000); }
  }

  // Check for SI4732 connected on I2C interface
  // If the SI4732 is not detected, then halt with no further processing
  // R647 审查修复：R4 Si473x 手册 fast-mode 上限 400kHz，原 800kHz 超规格，
  // 偶发 NACK 会与未加固的读路径互相放大；降回 400kHz（补丁下载仅增约 1 秒）
  rx.setI2CFastModeCustom(400000UL);

  // Looks for the I2C bus address and set it.  Returns 0 if error
  int16_t si4735Addr = rx.getDeviceI2CAddress(RESET_PIN);
  if(!si4735Addr)
  {
    ledcWrite(PIN_LCD_BL, 255);       // Default value 255 = 100%
    tft.setTextSize(2);
    tft.setTextColor(TH.text_warn, TH.bg);
    tft.println("Si4732 not detected");
    // R647 审查修复：L2 停机忙等改喂狗延时，让 IDLE/看门狗仍能运行
    while(1){ delay(1000); }
  }

  rx.setup(RESET_PIN, MW_BAND_TYPE);
  // The library leaves the chip unmuted at volume 30 after power up. Force
  // silence now: the amplifier comes on below and the volume only fades in
  // at the end of the setup, once the receiver has been fully configured.
  rx.setVolume(0);
  // Comment the line above and uncomment the three lines below if you are using external ref clock (active crystal or signal generator)
  // rx.setRefClock(32768);
  // rx.setRefClockPrescaler(1);   // will work with 32768
  // rx.setup(RESET_PIN, 0, MW_BAND_TYPE, SI473X_ANALOG_AUDIO, XOSCEN_RCLK);

  // If loading preferences fails...
  if(!prefsLoad(SAVE_SETTINGS|SAVE_VERIFY))
  {
    // Save default preferences
    prefsSave(SAVE_SETTINGS);
    // First-boot provisioning: open the AP hotspot right away so a phone can
    // reach the web config page from this screen (60 s without a client
    // closes it again; reopen with 设置 → Wi-Fi → 临时热点).
    netOpenAP();
    netRadioInit();
    ledcWrite(PIN_LCD_BL, currentBrt);
    drawFirstBoot();
    // Wait for an encoder click. The AP web page is live on this screen, so
    // keep the main-loop work running here: a config restore queued by the
    // page is applied by webTick() on this task, otherwise it would time out
    // with "设备忙" while this loop spins without ever servicing it.
    // 首次开机等同于点一次 设置→Wi-Fi→临时热点：同一套热点会话和配网页。
    // 热点看门狗结束会话（90 秒无连接，或网页写入配置后切换模式）时退出，
    // setup 继续走完，由 drawScreen() 画回收音机界面；中途按键也可提前进入。
    while(digitalRead(ENCODER_PUSH_BUTTON)!=LOW && netTempActive())
    {
      webTick();
      netTickTime();
      delay(10);
    }
    // R647 审查修复：L1 无界等按键加 3 秒本地超时（照 Utils.cpp
    // ENCODER_RELEASE_TIMEOUT_MS 的语义：卡键不再把 setup 永久挂死）
    uint32_t btnHeldAt = millis();
    while(digitalRead(ENCODER_PUSH_BUTTON)==LOW && (uint32_t)(millis() - btnHeldAt) < 3000) delay(10);
  }

  digitalWrite(AUDIO_MUTE, audioClamp ? HIGH : LOW);

  // Start a fresh countdown using the configured duration.
  offTimerRestart();
  standbyTimerRestart();

  // If loading memories fails, save default memories
  if(!prefsLoad(SAVE_MEMORIES|SAVE_VERIFY)) prefsSave(SAVE_MEMORIES);

  // If loading bands fails, save default bands
  if(!prefsLoad(SAVE_BANDS|SAVE_VERIFY)) prefsSave(SAVE_BANDS);

  // Audio Amplifier Enable. G8PTN: Added
  // After the SI4732 has been setup, enable the audio amplifier
  if(PIN_AMP_EN >= 0) digitalWrite(PIN_AMP_EN, HIGH);

  patchesInit();
  NetDirect::cleanupLegacyData();   // 固件变更检测：清除过期数据

  // SI4732 STARTUP!
  initVfo();
  delay(50);
  // Fade the volume in instead of jumping to it, then release the headphone
  // clamp that kept the audio lines quiet during boot. There is no active
  // mute at this point: the mute state always starts off on power up.
  volumeFade(volume);
  digitalWrite(AUDIO_MUTE, LOW);
  rx.setMaxSeekTime(SEEK_TIMEOUT);

  // Draw display for the first time
  // A standby wake goes straight to the receiver screen: the user is holding
  // the knob and expects the radio, not a three second splash.
  if(!standbyWake && splashDraw())
  {
    ledcWrite(PIN_LCD_BL, currentBrt);
    delay(3000);
  }
  drawScreen();
  ledcWrite(PIN_LCD_BL, currentBrt);

  // Interrupt actions for Rotary encoder
  // Note: Moved to end of setup to avoid inital interrupt actions
  // ICACHE_RAM_ATTR void rotaryEncoder(); see rotaryEncoder implementation below.
  // R555: 中断挂载前最后对齐一次解码状态机——此刻上拉电平已完全稳定。首次上电
  // 若旋钮停在 00 相位, 构造期读到的电平可能未稳, 这里复核一次确保第一下就能动。
  encoderSync();
  attachInterrupt(digitalPinToInterrupt(ENCODER_PIN_A), rotaryEncoder, CHANGE);
  attachInterrupt(digitalPinToInterrupt(ENCODER_PIN_B), rotaryEncoder, CHANGE);

  // Connect WiFi, if necessary
  sysLog("boot", "R237 开机: netInit前 堆%uKB", (unsigned)(ESP.getFreeHeap() / 1024));
  netInit(wifiModeIdx);
  sysLog("boot", "R237 开机: netInit完成 WiFi%d 堆%uKB",
         (int)(WiFi.status()), (unsigned)(ESP.getFreeHeap() / 1024));

  // Lower Wi-Fi TX power: full-power TX bursts couple into the audio path
  // (supply ripple + RF) and make the amp crackle. 13 dBm is plenty for a
  // home LAN and noticeably calmer on the speaker.
  WiFi.setTxPower(WIFI_POWER_13dBm);

  // Network radio playlist and player task
  netRadioInit();

  // R191 网络电视：读 /nettv.cfg 并在 PSRAM 里分配一帧缓冲（不联网）。
  netTvInit();
  // R237 开机打点（只开机几次，写 RTC 环，崩了也能看到卡在哪一步）。
  sysLog("boot", "R237 开机: netTvInit完成 堆%uKB 站%d",
         (unsigned)(ESP.getFreeHeap() / 1024), (int)netRadioCount());

  // 崩溃 / 看门狗重启，以及两个「软重启」确认框：回到重启前所属界面。
  // 必须放在 netRadioInit() 之后：netPlayEnterStart() 会加载播放列表并启动
  // 播放器任务，配置还没读就进去会出问题。
  if(!standbyWake)
  {
    const esp_reset_reason_t rr = esp_reset_reason();
    const bool crashed = (rr == ESP_RST_PANIC || rr == ESP_RST_INT_WDT ||
                          rr == ESP_RST_TASK_WDT || rr == ESP_RST_WDT ||
                          rr == ESP_RST_CPU_LOCKUP);
    const bool softReturnNetplay = rebootReturnToNetplay();
    if((crashed && rtcScreenNetplay) || softReturnNetplay)
    {
      sysLog("boot", "R237 开机: 崩溃回网络播放 进入前 crashed%d rtc%d soft%d",
             crashed ? 1 : 0, rtcScreenNetplay ? 1 : 0, softReturnNetplay ? 1 : 0);
      currentCmd = CMD_NETPLAY;
      netPlayEnterStart();
      sysLog("boot", "R237 开机: netPlayEnterStart完成 准备drawScreen");
      drawScreen();
      sysLog("boot", "R237 开机: drawScreen完成");
    }
    // R359: 冷启动（非崩溃/软重启返回）按「默认启动」配置决定进哪个界面。
    // 优先级低于上面的崩溃/软重启返回——那两条要保持回原界面的既有行为。
    // 配置从 /netradio.cfg 读（netRadioInit 已完成），missing/0 = 收音机不动。
    else if(netDefaultBoot() == 1)
    {
      sysLog("boot", "R359 开机: 默认启动=网络播放，自动进入");
      currentCmd = CMD_NETPLAY;
      netPlayEnterStart();
      drawScreen();
    }
  }
  // R703: 长按休眠唤醒同样是冷启动，也必须遵守「默认启动」配置。上面整块被
  // !standbyWake 门控，深睡唤醒时崩溃/软重启返回（含 R359）全被跳过，落回收音机。
  // 这里另开分支只做「默认启动」判断，不参与崩溃/软重启返回，保持原有优先级；
  // netRadioInit() 已完成，/netradio.cfg 的 cfgDefaultBoot 可读。
  else
  {
    if(netDefaultBoot() == 1)
    {
      sysLog("boot", "R703 唤醒: 默认启动=网络播放，自动进入");
      currentCmd = CMD_NETPLAY;
      netPlayEnterStart();
      drawScreen();
    }
    // R703: 深睡时 RTC memory 不掉电（ESP_PD_DOMAIN_RTC_PERIPH=ON），
    // RTC_NOINIT 的一次性标记会残留；而唤醒分支不调 rebootReturnToNetplay()，
    // 那个标记一直留到下一次开机才被误消费。这里按「新会话」清一次：
    //   rebootReturnMagic/Netplay  —— 软重启一次性返回标记（读并清）
    //   htRtcMagic/htRtcFlag       —— R618 堆统计临时开关：关 RTC 标志，
    //                                并释放本次 setup 早期已分配的 7KB 登记簿
    //   dbgMark*/dbgMark2*         —— 崩溃诊断阶段号，清成 0（下次 panic 会覆盖）
    // 保留不清：rtcLog（/log「上次异常重启前的日志」）、nsCacheBootVal（目录
    // 缓存键的 boot 计数，清了会误命中旧缓存）、rtcScreenMagic/Netplay（主循环
    // 首轮 2308-2315 按实际界面重写）、panicSnapMagic（setup 早期 366-373 已清）。
    (void)rebootReturnToNetplay();
    htSetEnabled(false);
    htRtcSet(false);
    netShareDbgMark(0);
    netShareDbgMark2(0);
  }

  // Start Bluetooth LE, if necessary
  sysLog("boot", "R237 开机: bleInit前 堆%uKB", (unsigned)(ESP.getFreeHeap() / 1024));
  bleInit(bleModeIdx);
  sysLog("boot", "R237 开机: bleInit完成");

  // The button that woke the unit is usually still down. Wait for the release
  // and clear the tracker, so it does not arrive as a click on the first pass
  // of the main loop. Bounded: "CPU off" can be woken by a detent with the
  // button untouched, and a pad that never comes up must not park setup() here.
  if(standbyWake)
  {
    uint32_t started = millis();
    while(digitalRead(ENCODER_PUSH_BUTTON) == LOW && millis() - started < 3000) delay(10);
    buttonTrackerResetSafe();  // R647 审查修复：H4 复位也走临界区，pb1 读写全在 btnMux 内
  }

  // R191m: 网络电视主循环卡死看门狗。独立任务绑 core 0，不依赖 loop(core 1)。
  // 视频 WiFiClient 底层 LWIP 损坏时 connect/read 会堵死 loop，但内部 yield
  // 又喂了 TWDT，导致系统既不重启也不响应按键——用户以为"WiFi 关了"。
  // 本任务每 5s 查一次心跳：电视播放中且 loop 连续 25s 不推进 → 强制重启。
  // R517（代码审查建议）：xTaskCreatePinnedToCore 创建失败时保护静默丢失，
  // 记一条日志便于排查（不影响正常工作流）。
  if(xTaskCreatePinnedToCore([](void*){
    uint32_t lastBeat = gLoopBeat;
    uint32_t stuckSince = 0;
    for(;;)
    {
      vTaskDelay(pdMS_TO_TICKS(5000));
      const uint32_t beat = gLoopBeat;
      // 只在网络电视播放期间布防，普通收音机/Ota/配网一律不管。
      const bool tvOn = (currentCmd == CMD_NETPLAY && netTvActive());
      if(beat != lastBeat) { lastBeat = beat; stuckSince = 0; continue; }
      if(!tvOn) { stuckSince = 0; continue; }
      if(stuckSince == 0) stuckSince = millis();
      else if((uint32_t)(millis() - stuckSince) >= 25000)
      {
        // 卡死已 25s（含首次检出的 5s，实际 ~30s）。先写日志再重启。
        // 用 SysLog 的 RTC 镜像，重启后 /log 能看到 restored 现场。
        sysLog("tv", "主循环卡死30s，看门狗强制重启");
        vTaskDelay(pdMS_TO_TICKS(200));
        ESP.restart();
      }
    }
  }, "tvwdg", 2048, nullptr, 1, nullptr, 0) != pdPASS)
    sysLog("tv", "R517 看门狗任务创建失败，保护未生效");

  // R624: 网络收发速率统计初始化（只记状态，真正挂接在 loop 里按秒重试，
  // 因为开机此刻默认 netif 可能尚未建立）。
  netTrafficBegin();
}


// Called from the encoder interrupt, so it must live in RAM as well: a level
// change that arrives while the flash cache is disabled (NVS or LittleFS write,
// OTA) would otherwise call into unmapped code and crash.
ICACHE_RAM_ATTR int16_t accelerateEncoder(int8_t dir)
{
  // R525（代码审查 H4）：本函数在 ISR(IRAM) 内调用，两个查表若留在 .rodata
  // （flash）会在 flash cache 关闭时（NVS/LittleFS 写、OTA）读表崩溃。改
  // static const DRAM_ATTR 放 DRAM，且避免每次进函数栈上重建。
  static const DRAM_ATTR uint32_t speedThresholds[] = {350, 60, 45, 35, 25}; // ms between clicks
  static const DRAM_ATTR uint16_t accelFactors[] =      {1,  2,  4,  8, 16}; // corresponding multipliers
  static uint32_t lastEncoderTime = 0;
  static uint32_t lastSpeed = speedThresholds[0];
  static uint16_t lastAccelFactor = accelFactors[0];
  static int8_t lastEncoderDir = 0;

  uint32_t currentTime = millis();
  lastSpeed = ((currentTime - lastEncoderTime) * 7 + lastSpeed * 3) / 10;

  // Reset acceleration on timeout or direction change
  if (lastSpeed > speedThresholds[0] || lastEncoderDir != dir) {
    lastSpeed = speedThresholds[0];
    lastAccelFactor = accelFactors[0];
  } else {
    // Lookup acceleration factor
    for (int8_t i = LAST_ITEM(speedThresholds); i >= 0; i--) {
      if (lastSpeed <= speedThresholds[i] && lastAccelFactor < accelFactors[i]) {
        lastAccelFactor = accelFactors[i];
        break;
      }
    }
  }
  lastEncoderTime = currentTime;
  lastEncoderDir = dir;

  // Apply acceleration with direction
  return(dir * lastAccelFactor);
}

//
// Reads encoder via interrupt
// Uses Rotary.h and Rotary.cpp implementation to process encoder via
// interrupt. If you do not add ICACHE_RAM_ATTR declaration, the system
// will reboot during attachInterrupt call. The ICACHE_RAM_ATTR macro
// places this function into RAM.
//
ICACHE_RAM_ATTR void rotaryEncoder()
{
  // Rotary encoder events
  uint8_t encoderStatus = encoder.process();
  if(encoderStatus)
  {
    int8_t delta = encoderStatus==DIR_CW? 1 : -1;
    // 机械回弹过滤：EC11 过档时弹簧会过头再弹回，解出来是 2~3 个反向步
    // （半档模式一个档位就发两次，加倍）。反向且距上一步 <80 ms 的整段
    // 都丢掉，直到安静 80 ms 才认；否则往上旋会突然往回蹦两三格。
    static uint32_t lastStepMs = 0;
    static int8_t lastStepDir = 0;
    const uint32_t nowMs = millis();
    if(lastStepDir && delta != lastStepDir &&
       (uint32_t)(nowMs - lastStepMs) < 80)
      return;
    lastStepMs = nowMs;
    lastStepDir = delta;
    int16_t accelDelta = accelerateEncoder(delta);

    // Do not accumulate too many encoder steps if event loop doesn't consume them
    if(abs(encoderCount) < 5)
    {
      encoderCount += delta;
      encoderCountAccel += accelDelta;
    }

    // Reset the seek flag
    seekStop = true;
  }
}

void setEncoderHalfStep(bool enabled)
{
  noInterrupts();
  encoder.setHalfStep(enabled);
  encoderHalfStep = enabled;
  encoderCount = 0;
  encoderCountAccel = 0;
  interrupts();
}

uint32_t consumeEncoderCounts()
{
  int16_t encCount, encCountAccel;
  noInterrupts();
  encCount = encoderCount;
  encCountAccel = encoderCountAccel;
  encoderCount = 0;
  encoderCountAccel = 0;
  interrupts();
  return ((uint32_t)encCountAccel << 16) | ((uint16_t)encCount & 0xFFFF);
}

// R555: 睡眠唤醒 / 初始化后把编码器解码状态机对齐到当前 A/B 引脚电平。
// 旋钮在睡眠期间被转动会改变引脚电平, 但 ISR 已 detach、state 不更新; 唤醒后
// 只 re-attach 中断不清 state, 第一次转动要先花一个 detent 同步 → "转两下才动
// 一格"。此包装让 Utils.cpp 不必直接引用 C++ 对象即可调用。
void encoderSync()
{
  encoder.sync();
}

// Select the nearest point on the 28 kHz SSB tuning grid within the band.
// Return receiver units: 10 kHz for FM, 1 kHz for AM/SSB.
uint16_t getReceiverFrequency(uint32_t freq)
{
  if(isSSB())
  {
    const Band *band = getCurrentBand();
    const uint32_t spacing = 2 * MAX_BFO;
    freq = ((freq + MAX_BFO) / spacing) * spacing;
    freq = constrain(freq, band->minimumFreq, band->maximumFreq);
  }
  return freqFromHz(freq, currentMode);
}

int getCurrentBFO()
{
  return isSSB()? (int32_t)currentFrequency - (int32_t)freqToHz(getReceiverFrequency(currentFrequency), currentMode) : 0;
}

static void applyBFO()
{
  const Band *band = getCurrentBand();
  int calibration = currentMode == USB? band->usbCal : currentMode == LSB? band->lsbCal : 0;
  rx.setSSBBfo(-(getCurrentBFO() + calibration));
}

//
// Switch radio to given band
//
void useBand(Band *band)
{
  // Convert the saved Hz frequency to receiver units and restore SSB fine tuning.
  currentMode = band->bandMode;
  uint16_t receiverFreq = getReceiverFrequency(band->currentFreq);
  currentFrequency = isSSB()? band->currentFreq : freqToHz(receiverFreq, currentMode);
  // AM/FM discard fractions smaller than a receiver unit.
  band->currentFreq = currentFrequency;
  uint16_t minFreq = freqFromHz(band->minimumFreq, currentMode);
  uint16_t maxFreq = freqFromHz(band->maximumFreq, currentMode);
  ssbAvcHold = false;

  if(band->bandMode==FM)
  {
    // rx.setMaxDelaySetFrequency(60);
    rx.setFM(minFreq, maxFreq, receiverFreq, freqFromHz(getCurrentStep()->step, currentMode));
    // rx.setTuneFrequencyAntennaCapacitor(0);
    rx.setSeekFmLimits(minFreq, maxFreq);

    // More sensitive seek thresholds
    // https://github.com/pu2clr/SI4735/issues/7#issuecomment-810963604
    rx.setSeekFmRssiThreshold(5); // default is 20
    rx.setSeekFmSNRThreshold(2); // default is 3

    rx.setFMDeEmphasis(fmRegions[FmRegionIdx].value);
    applyFmStereo();
    rx.RdsInit();
    rx.setRdsConfig(getRDSMode()!=RDS_OFF, 2, 2, 2, 2);
    rx.setGpioCtl(1, 0, 0);   // G8PTN: Enable GPIO1 as output
    rx.setGpio(0, 0, 0);      // G8PTN: Set GPIO1 = 0
  }
  else
  {
    // rx.setMaxDelaySetFrequency(80);
    if(band->bandMode==AM)
    {
      rx.setAM(minFreq, maxFreq, receiverFreq, freqFromHz(getCurrentStep()->step, currentMode));
      // More sensitive seek thresholds
      // https://github.com/pu2clr/SI4735/issues/7#issuecomment-810963604
      rx.setSeekAmRssiThreshold(10); // default is 25
      rx.setSeekAmSNRThreshold(3); // default is 5
    }
    else
    {
      // Configure SI4732 for SSB (SI4732 step not used, set to 0)
      rx.setSSB(minFreq, maxFreq, receiverFreq, 0, currentMode);
      // Initialize SSB with automatic AVC and AFC disabled
      rx.setSSBConfig(getCurrentBandwidth()->idx, 1, 0, 1, 0, 1);
      // G8PTN: Commented out
      //rx.setSsbSoftMuteMaxAttenuation(softMuteMaxAttIdx);
      applyBFO();
    }

    // Set the tuning capacitor for SW or MW/LW
    // rx.setTuneFrequencyAntennaCapacitor((band->bandType == MW_BAND_TYPE || band->bandType == LW_BAND_TYPE) ? 0 : 1);

    // G8PTN: Enable GPIO1 as output
    rx.setGpioCtl(1, 0, 0);
    // G8PTN: Set GPIO1 = 1
    rx.setGpio(1, 0, 0);
    // Consider the range all defined current band
    rx.setSeekAmLimits(minFreq, maxFreq);
  }

  // Set step and spacing based on mode (FM, AM, SSB)
  doStep(0);
  // Set softMuteMaxAttIdx based on mode (AM, SSB)
  doSoftMute(0);
  // Set disableAgc and agcNdx values based on mode (FM, AM , SSB)
  doAgc(0);
  // Set currentAVC values based on mode (AM, SSB)
  doAvc(0);
  // Wait a bit for things to calm down
  delay(100);
  // Clear signal strength readings
  rssi = 0;
  snr  = 0;
}

//
// Tune to a frequency in Hz. SSB uses a fixed tuning grid and a derived BFO.
//
bool updateFrequency(int64_t newFreq, bool wrap)
{
  Band *band = getCurrentBand();
  if(newFreq < band->minimumFreq)
  {
    if(!wrap) return false; else newFreq = band->maximumFreq;
  }
  else if(newFreq > band->maximumFreq)
  {
    if(!wrap) return false; else newFreq = band->minimumFreq;
  }

  uint16_t receiverFreq = getReceiverFrequency(newFreq);
  if(!isSSB() || receiverFreq != getReceiverFrequency(currentFrequency))
  {
    rx.setFrequency(receiverFreq);
    if(isSSB()) doAgc(0);
  }

  currentFrequency = isSSB()? newFreq : freqToHz(rx.getFrequency(), currentMode);
  if(isSSB()) applyBFO();
  band->currentFreq = currentFrequency;
  return true;
}

// This function is called by blocking operations that need a lightweight abort check.
bool consumeAbortPending()
{
  if(seekStop)
  {
    seekStop = false;
    return true;
  }
  if(bleConsumeAbortPending(bleModeIdx)) return true;
  if(serialConsumeAbortPending(usbModeIdx)) return true;
  if(tcpConsumeAbortPending(tcpModeIdx)) return true;

  // Checking isPressed without debouncing because this helper is used from
  // blocking operations that do not run the normal event loop often enough.
  // (Raw pin: the 10ms timer owns the ButtonTracker now.)
  if(digitalRead(ENCODER_PUSH_BUTTON) == LOW)
  {
    // Wait till the button is released, otherwise the main loop will register a click
    // R647 审查修复：L1 无界等按键加 3 秒本地超时（照 Utils.cpp
    // ENCODER_RELEASE_TIMEOUT_MS 的语义：卡键不再把阻塞操作永久挂死）
    uint32_t heldAt = millis();
    while(digitalRead(ENCODER_PUSH_BUTTON) == LOW && (uint32_t)(millis() - heldAt) < 3000)
      delay(100);
    return true;
  }

  return false;
}

// This function is called by the seek function process.
void showFrequencySeek(uint16_t freq)
{
  currentFrequency = freqToHz(freq, currentMode);
  drawScreen();
}

//
// Handle encoder rotation in seek mode
//
bool doSeek(int16_t enc, int16_t enca)
{
  // Silence seek audio using the configured hardware mute method.
  muteOn(MUTE_TEMP, true, !audioClamp);
  if(seekMode() == SEEK_DEFAULT)
  {
    if(isSSB())
    {
      // Deliberately the accelerated count, not the +/-1 direction: an SSB
      // step is 2.4 kHz (or less), so walking a band one detent at a time is
      // impractical. AM/FM use the direction and let the seek do the walking.
      updateFrequency(currentFrequency + (int64_t)enca * getCurrentStep()->step, true);
    }
    else
    {
      // Clear stale parameters
      clearStationInfo();
      rssi = snr = 0;

      // Clear only the encoder latch. Pending remote input cancels the seek
      // and is consumed without executing its command.
      seekStop = false;
      if(!consumeAbortPending())
        rx.seekStationProgress(showFrequencySeek, consumeAbortPending, enc>0? 1 : 0);
      updateFrequency(freqToHz(rx.getFrequency(), currentMode), true);
    }
  }
  else if(seekMode() == SEEK_SCHEDULE && enc)
  {
    uint8_t hour, minute;
    // Clock is valid because the above seekMode() call checks that
    clockGetHM(&hour, &minute);

    // EIBI.cpp reads (size_t)-1 as "no offset yet, look the frequency up".
    // Spelling it out keeps the sentinel from looking like an off-by-one.
    size_t offset = (size_t)-1;
    const StationSchedule *schedule = enc > 0 ?
      eibiNext(freqFromHz(currentFrequency, currentMode), hour, minute, &offset) :
      eibiPrev(freqFromHz(currentFrequency, currentMode), hour, minute, &offset);

    if(schedule) updateFrequency(schedule->freq * 1000, false);
  }

  // Clear current station name and information
  clearStationInfo();
  // Check for named frequencies
  identifyFrequency(currentFrequency);
  // Will need a redraw
  muteOn(MUTE_TEMP, false, !audioClamp);
  return(true);
}

//
// Handle tuning
//
bool doTune(int16_t enc)
{
  int32_t step = getCurrentStep()->step;
  int32_t stepAdjust = currentFrequency % step;
  if(currentMode == FM && step == 200000) stepAdjust = (stepAdjust + 100000) % step;
  step = !stepAdjust? step : enc>0? step - stepAdjust : stepAdjust;
  updateFrequency(currentFrequency + (int64_t)step * enc, true);

  // Clear current station name and information
  clearStationInfo();
  // Check for named frequencies
  identifyFrequency(currentFrequency);
  // Will need a redraw
  return(true);
}

//
// Rotate digit
//
bool doDigit(int16_t enc)
{
  bool updated = updateFrequency(currentFrequency + (int64_t)enc * getFreqInputStep(), false);

  if (updated) {
    // Clear current station name and information
    clearStationInfo();
    // Check for named frequencies
    identifyFrequency(currentFrequency);
  }

  // Will need a redraw
  return(updated);
}


bool clickFreq(bool shortPress)
{
  if (shortPress) {
    bool updated = updateFrequency(currentFrequency - currentFrequency % getFreqInputStep(), false);

    if (updated) {
      prefsRequestSave(SAVE_CUR_BAND);
      // Clear current station name and information
      clearStationInfo();
      // Check for named frequencies
      identifyFrequency(currentFrequency);
    }
    return true;
  }
  return false;
}

bool processRssiSnr()
{
  static uint32_t updateCounter = 0;
  bool needRedraw = false;

  // TV style standby keeps the SI4732 powered down, so nothing may talk to
  // the chip until the receiver has been woken up.
  if(radioInStandby()) return false;

  rx.getCurrentReceivedSignalQuality();
  int newRSSI = rx.getCurrentRSSI();
  int newSNR = rx.getCurrentSNR();

  // Apply squelch if the volume is not muted
  uint8_t squelchValue = currentSquelch[currentMode] & 0x7f;
  uint8_t squelchParam = (currentSquelch[currentMode] & 0x80)? newSNR:newRSSI;
  if(squelchValue)
  {
    if(squelchParam >= squelchValue && muteOn(MUTE_SQUELCH))
    {
      muteOn(MUTE_SQUELCH, false);
    }
    else if(squelchParam < squelchValue && !muteOn(MUTE_SQUELCH))
    {
      muteOn(MUTE_SQUELCH, true);
    }
  }
  else if(muteOn(MUTE_SQUELCH))
  {
    muteOn(MUTE_SQUELCH, false);
  }

  // G8PTN: Based on 1.2s interval, update RSSI & SNR
  if(!(updateCounter++ & 7))
  {
    // Show RSSI status only if this condition has changed
    if(newRSSI != rssi)
    {
      rssi = newRSSI;
      needRedraw = true;
    }
    // Show SNR status only if this condition has changed
    if(newSNR != snr)
    {
      snr = newSNR;
      needRedraw = true;
    }
  }
  return needRedraw;
}

// Shared by the physical encoder, BLE HID, and ad hoc R/r commands.
bool handleRotation(int16_t enc, int16_t accelerated, bool pressed)
{
  if(!enc) return false;
  // In Bluetooth standby or CPU sleep (which keeps BLE alive) any input
  // wakes the receiver and is processed. Locked and "CPU off" sleep accept no
  // command while the panel is dark: on those the detent only wakes the unit,
  // and the main loop has already consumed it by the time we get here.
  if(sleepOn() && sleepKeepsBle()) sleepOn(false);
  else if(sleepOn()) return false;
  bool changed = false;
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
  if(pressed)
  {
    switch(currentCmd)
    {
      case CMD_NONE:
        currentCmd = CMD_FREQ;
        changed = true;
        break;
      case CMD_FREQ:
        doSelectDigit(enc);
        changed = true;
        break;
      case CMD_SEEK:
        changed = doTune(enc);
        prefsRequestSave(SAVE_CUR_BAND);
        break;
    }
  }
  else
  {
    switch(currentCmd)
    {
      case CMD_NONE:
      case CMD_SCAN:
        // 频率输入面板刚在第一格逆时针关掉时，紧接着顺时针一格重新打开。
        if(currentCmd == CMD_NONE && menuFreqEntryReopen(accelerated))
        {
          changed = true;
          break;
        }
        changed = doTune(accelerated);
        prefsRequestSave(SAVE_CUR_BAND);
        break;
      case CMD_FREQ:
        changed = doDigit(enc);
        prefsRequestSave(SAVE_CUR_BAND);
        break;
      case CMD_SEEK:
        changed = doSeek(enc, accelerated);
        prefsRequestSave(SAVE_CUR_BAND);
        break;
      // R647 审查修复：L3 删除 CMD_NETTV 死分派：全工程无 currentCmd=CMD_NETTV
      // 赋值点（仅比较），电视实际跑 CMD_NETPLAY + netTvActive()，此 case 永不命中。
      default:
        changed = doSideBar(currentCmd, enc, accelerated);
        break;
    }
  }
  // A turn of the encoder is user activity, wherever it comes from.
  touchActivity();
  return changed;
}

// Shared by the physical button, BLE HID, and ad hoc e/E commands.
bool handleClick(bool shortPress)
{
  // R190 诊断日志已删（见 buttonPollCb 处说明）：避免刷满日志环。
  touchActivity();
  if(sleepOn())
  {
    // Bluetooth standby and CPU sleep (which keeps BLE alive) wake on any
    // click so the app can control the receiver. "CPU off" never reaches this
    // point: its wake is handled inside sleepOn(), which blocks until the knob
    // is touched and consumes the gesture before returning.
    if(sleepKeepsBle()) sleepOn(false);
    // The display sleep timer blanked the panel: the listener is reaching for
    // the screen, not for a command, so the click only restores it.
    else if(currentSleep)
      sleepOn(false);
    // Encoder locked: while the panel is dark the unit accepts no command.
    else return false;
  }
  else if(apInfoShowing())
  {
    // 临时热点配网页: 点一下回收音机, 热点本身仍按自己的 90 秒看门狗继续.
    apInfoHide();
    return(true);
  }
  else if(!clickHandler(currentCmd, shortPress))
  {
    if(currentCmd != CMD_NONE)
      currentCmd = CMD_NONE;
    else
      currentCmd = shortPress ? CMD_VOLUME : CMD_MENU;
  }
  // Waking the display or loading schedules can take time.
  touchActivity();
  return true;
}

//
// Main event loop
//

// 网络播放 knob gestures: a quick click confirms at once (there is no
// double-click gesture), from 0.4 s a centred "←返回" prompt appears, a
// release before 1 s goes one step back, the prompt turns into "设置" at 1 s,
// and holding to 1.2 s opens the 设置 sheet.
static uint32_t netPressStart = 0;
static bool netHoldOpened = false;
static bool netSwallowRelease = false;
static uint8_t netHintMode = 0;       // 0 none, 1 "←返回", 2 "设置"
static bool netReleaseBack = false;   // this release means "one step back"
// The press began while the 熄屏 timer had the panel blanked: that whole
// gesture only wakes the screen, it must not also fire 设置 / 返回.
static bool netPressWasOff = false;
// This press already brought a blanked panel back (on the press itself). The
// release is swallowed so a wake click never doubles as a command.
static bool netPressWoke = false;
// 存储电台: a 0.3 s hold opens the popup menu to the right of the box; the release
// that follows is swallowed so it does not leave the memory view.
static uint32_t memPressStart = 0;
static bool memHoldOpened = false;
static bool memSwallowClick = false;

// 诊断（临时）: 主循环里哪个调用把整轮拖慢。R48 播放卡顿时靠它定位，
// 修完后连同调用点一起删除。阈值 200 ms（R74：120 ms 一秒刷 3~4 条，
// 会把换曲/断线等关键事件挤出 24 条日志环）。
static void probeSlow(const char *name, uint32_t t0)
{
  const uint32_t d = millis() - t0;
  if(d > 200) sysLog("dbg", "慢 %s %lums 栈%u", name, (unsigned long)d,
                     (unsigned)uxTaskGetStackHighWaterMark(nullptr));
}

// R370: CPU 占用率采集（只读统计，不影响调度）→ R489 改 idle runtime 计数器。
// 旧法 uxTaskGetSystemState() 乐鑫官方明确标注「仅调试用、会让调度器长时间挂起」，
// 每秒调一次在 CPU 95% 的 HE-AAC 播放时会加剧卡顿。改用官方更轻量的
// ulTaskGetIdleRunTimeCounterForCore(core)：直接读该核 IDLE 任务的累计运行计数
// （与旧法 ulRunTimeCounter 同源、微秒级，独立于 CPU 频率，三档变频下不失真），
// 双核 IDLE0/IDLE1 各读一次，不遍历任务、不挂起调度器、不需要 idle hook/临界区。
// 空闲 = 两核 IDLE 增量之和；总量 = 总墙钟计数（用两个核的递增上限近似：每核
// 每秒最多累加 sampleRate 个 run-time 计数，取两者增量的 max 作分母基准）。
// 沿用每秒采样一次、每 5 秒打印一次平均；仅网络源激活时由主循环驱动。
static uint64_t s_cpuLastIdle = 0;    // 上次两核 IDLE 计数之和（基线）
static uint32_t s_cpuLastMs = 0;      // R489: 上次采样时刻，算墙钟增量
static uint64_t s_cpuAccBusy = 0, s_cpuAccAll = 0;   // 本统计周期累计
static bool     s_cpuHasBase = false;
static uint8_t  s_cpuPct = 0;                          // R484: 最近一秒 CPU 占用率(%)，0=尚未采样到
static uint8_t  s_cpuPctSmooth = 0;                    // R549: EMA 平滑占用率，抹平每秒采样在 35~82% 间的尖峰
// R484: 供 NetRadio.cpp 播放变频判据实时读取（替代原"输入缓冲水位"代理信号）。
uint8_t cpuUsagePercent() { return s_cpuPct; }
// R549: 平滑占用率——判据改读它，避免瞬时尖峰反复打断低占用累计导致永不降档。
uint8_t cpuUsagePercentSmooth() { return s_cpuPctSmooth; }
static void cpuUsageSample()
{
  // 双核 IDLE 累计运行计数（configRUN_TIME_COUNTER_TYPE，通常 32/64 位）。
  const uint64_t idle0 = (uint64_t)ulTaskGetIdleRunTimeCounterForCore(0);
  const uint64_t idle1 = (uint64_t)ulTaskGetIdleRunTimeCounterForCore(1);
  const uint64_t sumIdle = idle0 + idle1;
  if(!s_cpuHasBase)
  {
    s_cpuLastIdle = sumIdle;
    s_cpuHasBase = true;
    return;
  }
  // 用墙钟时间换算出「本秒两核最多可累加的 IDLE 计数」作分母。
  // run-time stats 计数频率 = configRUN_TIME_COUNTER 的时钟；乐鑫 ESP-IDF 下
  // 它是 esp_timer 的微秒计数（1 MHz）。故每核每秒最多 1,000,000，双核 2,000,000。
  // 这里按上一拍到本拍的真实毫秒数换算，避免采样节拍抖动带来的误差。
  const uint32_t nowMs = millis();
  const uint32_t dtMs  = s_cpuLastMs ? (nowMs - s_cpuLastMs) : 1000;
  s_cpuLastMs = nowMs;
  const uint64_t dIdle = sumIdle > s_cpuLastIdle ? sumIdle - s_cpuLastIdle : 0;
  s_cpuLastIdle = sumIdle;
  const uint64_t dAll = (uint64_t)dtMs * 2000ULL;   // 2 核 × 1000 计数/ms（1MHz）
  if(dAll > 0 && dAll >= dIdle)
  {
    const uint64_t dBusy = dAll - dIdle;
    s_cpuAccBusy += dBusy;
    s_cpuAccAll  += dAll;
    // 本秒瞬时占用率：用本秒增量，不用累计值（累计是 5 秒平滑会滞后）。
    unsigned pct = (unsigned)((dBusy * 100 + dAll / 2) / dAll);
    if(pct > 100) pct = 100;
    s_cpuPct = (uint8_t)pct;
    // R559（阿龙 2026-12-11 12:00 定）：采样周期由 1s 改 300ms，给 160→240 的
    // 持续性升档判定用（3秒窗口 / 每300ms一拍 / 累计7拍超阈才升，见 NetRadio.cpp）。
    // 采样变快 3.33 倍，EMA 系数必须同步加重补偿，否则降档读的平滑值时间常数会
    // 从 ~4 秒缩到 ~1.2 秒、降档变抖。原 (旧*3+新)/4 在 1s/拍下 τ≈4秒；改
    // (旧*12+新)/13 → α=1/13、τ≈13拍×0.3s≈3.9 秒，与原来 ~4 秒手感一致。
    // 首拍用瞬时值起步，避免从 0 缓慢爬升期间被误判低负载。
    s_cpuPctSmooth = s_cpuPctSmooth ? (uint8_t)((s_cpuPctSmooth * 12 + pct) / 13) : (uint8_t)pct;
  }
  else
  {
    s_cpuPct = 100;   // 理论不可能（IDLE 增量 > 墙钟上限），保守按满负载处理
    s_cpuPctSmooth = 100;
  }
}
static void cpuUsageLogAndReset()
{
  if(s_cpuAccAll == 0) return;
  unsigned pct = (unsigned)((s_cpuAccBusy * 100 + s_cpuAccAll / 2) / s_cpuAccAll);
  if(pct > 100) pct = 100;
  sysLog("cpu", "占用 %u%% (忙%lu/总%lu)", pct,
         (unsigned long)s_cpuAccBusy, (unsigned long)s_cpuAccAll);
  s_cpuAccBusy = 0; s_cpuAccAll = 0;
}

void loop()
{
  gLoopBeat++;                       // R191m: 看门狗心跳，每轮推进
  netTrafficTick();                  // R624: 每秒刷新上传/下载速率 + 挂接/换卡检测（内部节流）
  netShareDbgMark(100);
  // Start the 10ms button sampler once, after setup() has initialised the pins.
  static bool btnPollStarted = false;
  if(!btnPollStarted)
  {
    btnPollStarted = true;
    esp_timer_create_args_t args = {};
    args.callback = &buttonPollCb;
    args.name = "btnpoll";
    esp_timer_handle_t h = nullptr;
    if(esp_timer_create(&args, &h) == ESP_OK) esp_timer_start_periodic(h, 10000);
  }
  // 只留主循环停顿诊断：超过 500 ms 说明有同步操作把主循环堵住了（R95：
  // 按键原始电平/按下/释放/松开那些临时日志已删，免得把 24 条日志环刷满）。
  {
    static uint32_t lastLoop = 0;
    const uint32_t nowMs = millis();
    if(lastLoop && (uint32_t)(nowMs - lastLoop) > 500)
      sysLog("dbg", "循环阻塞 %lums", (unsigned long)(nowMs - lastLoop));
    lastLoop = nowMs;
  }
  { uint32_t t = millis(); webScreenshotTick(); probeSlow("截图", t); }
  // The radio's power timers (关机定时 / 定时待机) belong to the radio
  // configuration. They must not fire while 网络播放/网络电视 is on screen: that
  // side brings its own 熄屏/休眠 timers, and a radio timer firing here would cut
  // the stream. 睡眠定时 is paused the same way further down.
  // R355: 原来只排除了 CMD_NETPLAY 没排除 CMD_NETTV——虽然现在电视实际跑在
  // CMD_NETPLAY + netTvActive()，但 CMD_NETTV 仍是合法命令值，任何远程/网页
  // 路径一设就会让定时器误杀电视流。网播家族统一用 inNetFamily 写法。
  // R647 审查修复：L3 CMD_NETTV 全工程无赋值点，死比较删除；电视实际跑
  // CMD_NETPLAY + netTvActive()。
  const bool inNetFamily = (currentCmd == CMD_NETPLAY);
  if(!inNetFamily)
  {
    offTimerTick();
    standbyTimerTick();
  }
  { uint32_t t = millis(); netRadioTick(); probeSlow("网播", t); }
  // R370/R545: CPU 占用采样——每秒取一次增量，5 秒心跳时打印平均并清零。
  // R545: 人在网播界面时即使没在播（桌面没动弹/空闲/连接中）也采样，供自动
  // 变频判据按占用率升降；收音机/其它界面仍不采样（占用率保持 0，那边固定 80 不看它）。
  if(netRadioState() != NETRADIO_IDLE || currentCmd == CMD_NETPLAY)
  {
    static uint32_t cpuSampleAt = 0;
    // R559：采样周期 1s → 300ms（阿龙定：160→240 持续性判定用 300ms 一拍、
    // 3 秒窗口、累计 7 拍超阈才升，单秒分片尖峰 300ms 网格最多命中 3~4 拍不会误升）。
    if((uint32_t)(millis() - cpuSampleAt) >= 300)
    {
      cpuSampleAt = millis();
      cpuUsageSample();
    }
  }
  else
  {
    s_cpuHasBase = false;   // 回到空闲重置基线，下次起播重新取基准
    s_cpuLastMs = 0;        // R489: 清墙钟基线，避免下次起播首拍 dtMs 跨整个空闲期
    s_cpuAccBusy = s_cpuAccAll = 0;
    s_cpuPct = 0;           // R484: 清占用率，下次起播不读上次残留值
    s_cpuPctSmooth = 0;     // R549: 平滑值一并清零，下次起播从瞬时值重新起步
  }
  // 诊断心跳（临时）: one line every 5 s while a network source is active, so a
  // crash still leaves the state, position and heap right before it.
  if(netRadioState() != NETRADIO_IDLE)
  {
    static uint32_t hbAt = 0;
    if((uint32_t)(millis() - hbAt) >= 5000)
    {
      hbAt = millis();
      cpuUsageLogAndReset();   // R370: 与 hb 同频打印这 5 秒的平均 CPU 占用
      sysLog("hb", "态%d 位%lu/%lu 堆%uKB", (int)netRadioState(),
             (unsigned long)netRadioElapsed(),
             (unsigned long)netRadioDuration(),
             (unsigned)(ESP.getFreeHeap() / 1024));
    }
  }
  bool needRedraw = false;
  // R451: 状态切换/续播时间倒退时，必须有一次完整 drawScreen 把面板的静态
  // 布局（顶部码率条、"缓冲中/正在播放"、标题行）从旧状态整体换掉。原来这里
  // 只置 needRedraw，但 CONNECTING 时 netPlayLocalRedrawOk()=false，局刷不可用，
  // 帧又被 R329 的 3 秒节流丢掉 → 时间码先由局刷跳到续播点、面板内容却最多
  // 滞后 3 秒才被某次整屏重绘画回来（用户看到"时间到了、播放没到"）。
  bool playUiForceFull = false;
  // R191k 网络电视：现在作为网络播放的「正在播放」窗口运行（CMD_NETPLAY），
  // 每轮拉一帧 MJPEG。视频在 pushSprite 之后由 netTvRedraw 直刷覆盖 PANE 区。
  // R647 审查修复：L3 删除 CMD_NETTV 死比较（无赋值点，永不成立）。
  if(currentCmd == CMD_NETPLAY && netTvActive())
  {
    netTvTick();
  }
  // 软重启确认框：打开即画一帧，之后每秒更新「取消」上的倒计时，5 秒自动关。
  // R708: 这些都是「真实内容变化」，置 playUiForceFull 走整屏，不被稳态局刷吞掉。
  if(rebootAskTick()) { needRedraw = true; playUiForceFull = true; }
  // The 网络播放 desktop refreshes itself when the player state changes.
  if(currentCmd == CMD_NETPLAY)
  {
    static uint32_t lastNetRadioSerial = 0;
    if(lastNetRadioSerial != netRadioStateSerial())
    {
      lastNetRadioSerial = netRadioStateSerial();
      needRedraw = true;
      playUiForceFull = true;
    }
    // R451: 库内部重连（src=1/2）不改 NetRadio 状态，但续播点会让时间倒退。
    // 同样强制整屏一次，避免"时间跳到续播点、面板还停在旧帧"。
    static uint32_t lastUiElapsed = 0;
    const uint32_t uiElapsed = netRadioElapsed();
    if(netRadioState() == NETRADIO_PLAYING &&
       netRadioFileOwner() != NETRADIO_OWNER_NONE &&
       lastUiElapsed > uiElapsed + 5)
    {
      needRedraw = true;
      playUiForceFull = true;
    }
    lastUiElapsed = uiElapsed;
    // The Samba/WebDAV browser refreshes on listing changes.
    static uint32_t lastShareSerial = 0;
    if(lastShareSerial != netShareSerial())
    {
      lastShareSerial = netShareSerial();
      needRedraw = true;
      playUiForceFull = true;   // R708: 目录列表变化是静态内容，必须整屏
    }
    // 右上角 Wi-Fi 图标只在连接状态变化时补一帧，静止页面不做无谓重绘。
    static int8_t lastWifiStatus = -2;
    const int8_t wifiStatus = getWiFiStatus();
    if(lastWifiStatus != wifiStatus)
    {
      lastWifiStatus = wifiStatus;
      needRedraw = true;
      playUiForceFull = true;   // R708: 右上角 WiFi 图标是静态内容，局刷不覆盖
    }
    // 异步目录读取完成:切页并重画（读取期间界面保持可操作）。
    // R573（2026-12-12）：目录数据就绪这一帧必须强制整屏重画。原来只置 needRedraw，
    // 但数据 1 秒就绪时用户手已松开、状态 IDLE，这一帧被 R329/R473 的 playUiThrottle
    // （3 秒节流）判为"无输入的自动 tick"丢弃，而网盘浏览页没有像播放页那样的持续
    // 动画重画源 → 屏幕一直挂在"读取中…"，实测要 25s/57s 才被偶发事件刷成列表。
    // Samba/WebDAV 共用此绘制链路，所以两者进入目录一样慢。置 playUiForceFull 让
    // 这一帧绕过节流、走完整 drawScreen；有输入/弹窗的帧本来就不节流，不受影响。
    if(netShareLoadingTick())
    {
      needRedraw = true;
      playUiForceFull = true;
    }
    // The hold-menu disappears on its own after five seconds without input.
    // R708: 以下都是静态内容变化/状态切换，强制整屏（稳态局刷不覆盖这些区域）。
    if(netPlayMenuTick())
    { needRedraw = true; playUiForceFull = true; }
    // 文件属性页的后台文件头探测完成:补上码率/音频/时长。
    if(mediaHeadTick())
    { needRedraw = true; playUiForceFull = true; }
    // 熄屏 / 休眠 countdowns of the hold menu（含唤醒那一帧，不能黑屏）。
    { uint32_t t = millis(); if(netPlayTimersTick()) { needRedraw = true; playUiForceFull = true; } probeSlow("定时", t); }
    // 后台拉完播客订阅:进节目列表（不再阻塞主循环）。
    if(netPlayPodcastTick())
    { needRedraw = true; playUiForceFull = true; }

    // R248（2026-12-03）：按阿龙要求，系统信息页改回 R241 的整屏绘制——
    // 一次性 pushSprite，肉眼看不见擦除过程（不闪），温度/时间照旧实时变。
    // 但不再无脑每秒重画：netSysInfoTick() 每秒比一次读数签名，只有变了才
    // 请求整屏重绘，没变一个像素不碰。R245 的 tft 直画快刷是"擦掉再逐行
    // 写"，肉眼看得见那一闪，已停用。旋转翻页/点击仍走各自重绘路径。
    if(netSysInfoTick())
      needRedraw = true;

    // The MP3-player style now-playing screen animates its spectrum bars and
    // moves the progress dot. Long station / file names scroll in the pane, so
    // those views get a faster frame as well (the scan itself runs rarely).
    static uint32_t lastPlayerAnim = 0;
    static uint32_t lastAnimCheck = 0;
    static bool animNeeded = false;
    if((uint32_t)(millis() - lastAnimCheck) >= 300)
    {
      lastAnimCheck = millis();
      animNeeded = netPlayNeedsAnimation();
    }
    // R191o: 电视直播的视频是 netTvTick 直刷物理屏 tft 的，而 drawScreen()
    // 会先把视频窗 fillRect 成背景再 pushSprite —— 每 700ms 一次整屏重画，
    // 就是用户看到的"打闪"，同时 200~543ms 的重画抢 CPU 把 25fps 拖到 6fps。
    // 这里禁止动画定时器在 TV 期间触发重画；用户按键/切台仍走独立路径重画。
    // R246: 系统信息 / 运行日志读数页已由 netSysInfoFastTick() 局部快刷，
    // 不再参与 700ms 动画整屏重绘（这两页无动画，整屏一帧 600ms 纯属堵播放）。
    // R473: 播放页"动画定时器"原来只看 playerUi 开着就每 700ms 强制一帧整屏，
    // 哪怕已经停播（IDLE）。IDLE 的 pane 是静态的（无频谱/无滚动/进度归零），
    // 这帧既没动画可播、局刷门控又只认 PLAYING → 全打回 desk≈290ms 整屏，
    // 每秒一次，实测 CPU 66%、堆被绘制临时对象切到 11/6KB = 用户说的"停着也卡"。
    // 修法：只有 PLAYING/CONNECTING（真有频谱、滚动标题、重试计数在动）时才让
    // 动画定时器置 needRedraw；IDLE 完全静止，一帧都不请求。状态切换/按键/
    // 弹窗/WiFi/时钟等事件仍走各自独立的 needRedraw 路径，界面照常更新。
    const bool animState = (netRadioState() == NETRADIO_PLAYING ||
                            netRadioState() == NETRADIO_CONNECTING);
    const bool animUi = netPlayerUiActive() && animState &&
                        !netPlayFailSheetActive() &&
                        !netTvActive() && !netPlaySysInfoActive();
    // animNeeded（长标题滚动/失败错误滚动）同样只在真播放/连接状态才驱动整屏，
    // 否则 IDLE 时一个超长"未在播放"标题也会让 60ms 定时器疯狂整屏。
    const bool animWanted = animState && animNeeded;
    const uint32_t animMs = animUi ? 700 : 60;
    // R708: 稳态可完全局刷时，动画定时器不再置 needRedraw —— 原来列表页
    // 后台播网络电台（playerUi=false、owner=NONE 不节流、animWanted 恒真）
    // 每 60ms 就请求一次 needRedraw，全部落进 drawScreen() 整屏 200~360ms，
    // 就是 Web 配置页断联 / CPU 77~80% / 循环阻塞 2327ms 的根因。
    // 频谱/电平/律动/标题/进度/并发数/列表信息条/列表滚动行都由下面每轮
    // FastTick 组直画，不需要任何整屏帧；状态切换、按键、弹窗、目录数据
    // 就绪、WiFi、时钟等真实事件仍走各自独立的 needRedraw 路径。
    if((animUi || animWanted) && !netPlaySteadyLocalOk() &&
       !netTvActive() && !netPlayScreenOff() &&
       (uint32_t)(millis() - lastPlayerAnim) >= animMs)
    {
      lastPlayerAnim = millis();
      needRedraw = true;
    }
  }
  uint32_t encCounts = consumeEncoderCounts();
  int16_t encCount = (int16_t)(encCounts & 0xFFFF);
  int16_t encCountAccel = (int16_t)(encCounts >> 16);
  // Button snapshot: the 10ms timer owns the debouncing, loop() consumes the
  // latched events once (see buttonPollCb).
  ButtonTracker::State button;
  portENTER_CRITICAL(&btnMux);
  button.isPressed = btnDownNow;
  button.wasClicked = btnClickEv;
  button.wasShortPressed = btnShortEv;
  const uint32_t downAt = btnDownAt;
  btnClickEv = false;
  btnShortEv = false;
  portEXIT_CRITICAL(&btnMux);
  button.isLongPressed = button.isPressed && downAt &&
                         (uint32_t)(millis() - downAt) >= 2000;
  // R237 诊断（限频）：主循环实际读到的点击/短按/长按状态与当前界面。
  // 与上面采样器的 btn 日志对照：采样器有、这里没有 = 事件在传递中丢失；
  // 这里也有 = 事件到了 handleClick，问题在网络播放点击分支内部。
  if(button.wasClicked || button.wasShortPressed || button.isLongPressed)
  {
    static uint16_t dgLoopN = 0;
    ++dgLoopN;
    if(dgLoopN <= 12 || dgLoopN % 20 == 0)
      sysLog("btn", "R237主循环 n%u click%d short%d long%d cmd%d",
             (unsigned)dgLoopN, button.wasClicked ? 1 : 0,
             button.wasShortPressed ? 1 : 0, button.isLongPressed ? 1 : 0,
             (int)currentCmd);
  }

  // R190 safety net: if a wake press was marked but its release edge was
  // missed (a jammed or bouncing pad), wakePressActive could otherwise swallow
  // every later click. Drop it after a bounded time; the sampler clears it on
  // the normal up edge long before this. NOTE: wakeReleaseArmed is deliberately
  // NOT cleared here -- if the knob is still held past 3 s, the eventual
  // release must still arm the 80 ms mute. The sampler clears that arm on the
  // real up edge, so a stuck pad cannot mute later presses forever.
  if(wakePressActive && (uint32_t)(millis() - wakePressAt) > 3000)
  {
    portENTER_CRITICAL(&btnMux);
    wakePressActive = false;
    portEXIT_CRITICAL(&btnMux);
  }

  // Physical wake policy. "BLE standby" is the only mode that still demands a
  // 2 s hold: there the receiver has been powered down and the audio path
  // muted, so a brush against the knob must not bring the radio back on.
  // Every other sleep mode (lock, unlocked, CPU sleep) wakes on the first
  // detent -- that is how the knob behaved before the hold-to-wake rule was
  // introduced, and it is what the display-only modes expect.
  // The detent that wakes the unit is consumed by the wake itself, so turning
  // the knob to wake it never retunes or changes the volume on the way in.
  if(encCount && sleepOn())
  {
    if(!sleepIsBleStandby())
    {
      // R190: this detent came from pressing the encoder to wake the panel.
      // The button is physically still down and its release (a fraction of a
      // second later) would be latched as a click and run as a command while
      // sleepOn() is already false. Mark the press as a wake gesture so the
      // sampler drops that release. Also clear any click/short latched earlier
      // in this same frame: it belongs to this same wake press.
      if(digitalRead(ENCODER_PUSH_BUTTON) == LOW)
      {
        wakePressMark();
        portENTER_CRITICAL(&btnMux);
        btnClickEv = false;
        btnShortEv = false;
        portEXIT_CRITICAL(&btnMux);
        button.wasClicked = false;
        button.wasShortPressed = false;
      }
      sleepOn(false);
      touchActivity();
      // Waking takes a couple hundred milliseconds (panel wake + full redraw).
      // Detents that arrive meanwhile belong to the wake gesture, not to a
      // tuning step, so drop them rather than replay them on the next pass.
      consumeEncoderCounts();
    }
    encCount = encCountAccel = 0;
  }
  // Keep gesture ownership separate: releasing one control must not clear
  // a held gesture on the other, or affect physical long-press handling.
  // R238: was a cross-frame sticky static flag — once a press emitted its one
  // detent of mechanical jitter, the flag stayed true for the WHOLE hold
  // (only cleared on !isPressed), so the isLongPressed / wasClicked branches
  // below were gated off for the entire gesture: clicks did nothing and the
  // 2 s hold could not open the 设置 sheet. Rotations were unaffected because
  // they run off the GPIO interrupt — exactly "旋转可以、点不动". Recompute
  // per frame: true only when THIS frame has both a detent and a held press.
  const bool physicalPushAndRotate = (encCount != 0) && button.isPressed;

  // 网络播放: from 0.4 s of hold a centred "←返回" prompt is shown. Releasing
  // before 1 s then goes one step back (handled with the release below); at
  // 1 s the prompt turns into "设置", and holding to 1.2 s fires the
  // long-press action, the 设置 sheet. A release from 1 s on is swallowed so
  // it neither clicks nor closes the sheet.
  if(currentCmd == CMD_NETPLAY && button.isPressed)
  {
    if(!netPressStart)
    {
      netPressStart = millis();
      netSwallowRelease = false;
      netReleaseBack = false;
      netPressWasOff = netPlayScreenOff();
      netPressWoke = false;
      // 熄屏 by the 网络播放 timer: bring the panel back on the press itself.
      // Waiting for the release made a short click feel like "it did not wake";
      // this gesture is then only a wake, no hint and no command.
      if(netPressWasOff && !sleepOn())
      {
        netPressWoke = true;
        netPlayWakePanel();
        // A press usually emits one detent of mechanical jitter: that belongs
        // to the wake gesture, never to a menu step.
        consumeEncoderCounts();
        encCount = encCountAccel = 0;
        needRedraw = true;
      }
    }
    else
    {
      const uint32_t held = millis() - netPressStart;
      // g7 诊断（600ms 打一次 gate 现场，纯日志不改逻辑）：定位「桌面按住不弹
      // 提示窗/设置菜单」到底卡哪个条件。
      if(held == 600 || (held % 1000) == 0)
        sysLog("dbg", "g7 hold gates cmd=%u held=%lu wasOff=%u sleep=%u panelOff=%u opened=%u hint=%u",
               (unsigned)currentCmd, (unsigned long)held,
               (unsigned)netPressWasOff, (unsigned)sleepOn(),
               (unsigned)netPlayScreenOff(), (unsigned)netHoldOpened,
               (unsigned)netHintMode);
      // One gesture per press: once the 设置 sheet has opened, the prompt must
      // not come back while the knob is still down. A new press is required.
      if(!netHoldOpened)
      {
        // R145：软重启确认框打开时不再弹「设置」，否则会盖在确认框上面。
        if(held >= 1200 && !netPressWasOff && !sleepOn() && !netPlayScreenOff() &&
           !rebootAskActive() && !defaultBootAskActive())
        {
          netPlayMenuOpen();
          netHoldOpened = true;
          sysLog("dbg", "g7 MENU opened");
          netSwallowRelease = true;
          if(netHintMode)
          {
            netHintMode = 0;
            netPlayHoldHint(0);
          }
          needRedraw = true;
        }
        else if(held >= 1000 && netHintMode != 2 && !netPressWasOff &&
                !sleepOn() && !netPlayScreenOff())
        {
          netHintMode = 2;
          netSwallowRelease = true;
          netPlayHoldHint(2);
          needRedraw = true;
        }
        // g10: 阈值回到 400ms（g6 试过 200ms，阿龙实测太短，快速点按误触发）。
        else if(netHintMode == 0 && held >= 400 && !netPressWasOff &&
                !sleepOn() && !netPlayScreenOff())
        {
          netHintMode = 1;
          // 搜索页有自己的短按提示：左侧「选择电台→」、右侧「←输入搜台」。
          const uint8_t searchHint = netPlaySearchHint();
          netPlayHoldHint(searchHint ? searchHint : 1);
          sysLog("dbg", "g7 HINT shown search=%u", (unsigned)searchHint);
          needRedraw = true;
        }
      }
    }
  }
  else if(!button.isPressed)
  {
    // Released after the "←返回" prompt came up but before the 1 s mark: that
    // release means "one step back". Any other release only takes the prompt
    // down (a 1 s+ hold is swallowed above).
    netReleaseBack = (netHintMode == 1);
    if(netHintMode)
    {
      netHintMode = 0;
      netPlayHoldHint(0);
      // g18：搜索页列表态短按「←返回」松手 → 回输入态。
      if(netSearchListActive()) netSearchListBack();
      needRedraw = true;
    }
    netPressStart = 0;
    netHoldOpened = false;
    netPressWasOff = false;
  }

  // 存储电台: a 0.3 s hold opens the popup menu on the right of the box while the
  // knob is still down. The release is swallowed so it does not exit the view.
  if(currentCmd == CMD_MEMORY && button.isPressed)
  {
    if(!memPressStart)
    {
      memPressStart = millis();
      memHoldOpened = false;
      memSwallowClick = false;
    }
    else if(!memHoldOpened && (uint32_t)(millis() - memPressStart) >= 300)
    {
      memoryMenuOpen();
      memHoldOpened = true;
      memSwallowClick = true;
      needRedraw = true;
    }
  }
  else if(!button.isPressed)
  {
    memPressStart = 0;
    memHoldOpened = false;
  }

  if(encCount)
    needRedraw |= handleRotation(encCount, encCountAccel, button.isPressed);
  else if(!physicalPushAndRotate && button.isLongPressed)
  {
    // Wake up. If the configured sleep mode is "BLE standby", waking also
    // drops it back to CPU sleep: that mode is entered once on purpose, but
    // leaving it stored meant every later wake muted the radio and powered the
    // SI4732 down. CPU sleep is the display-only state: screen off, radio still
    // playing, Bluetooth still reachable. A standby forced by the app or the
    // timer is one shot already (standbyForced), so it must not touch the
    // setting.
    if(sleepOn())
    {
      if(sleepModeIdx == SLEEP_BLE_KEEPALIVE) sleepWakeLight();
      else sleepOn(false);
      touchActivity();
    }
    else if(currentCmd == CMD_NETPLAY)
    {
      // 网络播放: a hold opens the 设置 sheet, it must never blank the
      // screen. The 1.2 s hold already opens it, but ButtonTracker reports
      // nothing at all for a release after 2 s, so the genuine long press has
      // to open it here as a fallback (a no-op when the sheet is already open).
      // A press that began on a panel blanked by the 熄屏 timer only wakes the
      // screen: opening the sheet there left a box on screen that the next
      // click could not close.
      if(netPressWasOff)
      {
        if(netPlayWakePanel()) { needRedraw = true; playUiForceFull = true; }  // R708: 唤醒必须整屏
      }
      else
      {
        netPlayMenuOpen();
        needRedraw = true;
      }
    }
    else if(currentCmd == CMD_MEMORY)
    {
      // The 0.3 s hold already opened the 存储电台 popup; a longer hold must not
      // drop the unit into standby underneath it.
    }
    else if(currentCmd == CMD_HELP)
    {
      // 使用说明 is a plain document; a hold must not turn the receiver off.
    }
    // R647 审查修复：L3 删除 CMD_NETTV 死分支（R191 长按退出电视回 CMD_NETPLAY；
    // 无赋值点永不命中，现役退出路径在 CMD_NETPLAY/Menu.cpp 的 R191k 逻辑里）。
    else if(currentCmd == CMD_FREQENTRY)
    {
      // 输入频率 uses clicks for the keypad; a long hold must not sleep.
    }
    else
    {
      // A long press with the unit awake used to blank the screen. It now goes
      // to the lowest power state the hardware has: deep sleep with everything
      // shut down except the encoder button. The same press brings the unit
      // back, which is a full reset -- the receiver is set up again and the
      // audio returns with the stored band and volume. Never returns.
#if ENCODER_PUSH_BUTTON == 0
      // On boards where the encoder button doubles as BOOT, holding it at
      // reset enters the ROM download mode instead of running the firmware,
      // so it cannot be the wake source: keep the display-only sleep there.
      sleepOn(true);
#else
      standbySleepEnter();
#endif
    }
  }
  else if(!physicalPushAndRotate && (button.wasClicked || button.wasShortPressed))
  {
    // R647 审查修复：L3 删除 CMD_NETTV 死分支（R191 短按退出电视；无赋值点
    // 永不命中，现役退出路径在 CMD_NETPLAY/Menu.cpp 的 R191k 逻辑里）。
    if(currentCmd == CMD_NETPLAY && !sleepOn() && netPressWoke)
    {
      // The press itself already brought the blanked panel back: the release
      // is swallowed so a wake click never doubles as 设置 / 返回.
      netPressWoke = false;
      netReleaseBack = false;
      netSwallowRelease = false;
      needRedraw = true;
    }
    else if(currentCmd == CMD_NETPLAY && !sleepOn() && netPlayScreenOff())
    {
      // Fallback for a click that arrived without its press edge (BLE remote).
      netReleaseBack = false;
      netSwallowRelease = false;
      netPlayWakePanel();
      needRedraw = true;
    }
    // Only "BLE standby" ignores a short press here -- that mode is woken by
    // the 2 s hold above. In every other sleep mode a click wakes the unit
    // immediately: handleClick's sleep branch restores the panel and returns
    // before any menu or volume handling, so the waking press is swallowed and
    // never doubles as a command.
    else if(!(sleepOn() && sleepIsBleStandby()))
    {
      if(currentCmd == CMD_NETPLAY && netSwallowRelease)
        netSwallowRelease = false;   // release used up by the "设置" hold
      else if(currentCmd == CMD_NETPLAY && netReleaseBack)
      {
        // Released after the "←返回" prompt came up and before the "设置"
        // mark: one navigation step back. 搜索页例外 —— 它有自己的短按
        // 动作（左侧进右侧 / 右侧回「选」），不退出搜索页。
        netReleaseBack = false;
        if(!netPlaySearchShortStep())
          clickNetPlayBack();
        needRedraw = true;
      }
      else if(currentCmd == CMD_NETPLAY && button.wasClicked)
      {
        // A quick click is the confirm gesture (open a row, play or pause).
        // It fires at once; 返回 is the 0.4 s hold-release gesture.
        needRedraw |= handleClick(false);
      }
      else if(currentCmd == CMD_MEMORY && memSwallowClick)
        memSwallowClick = false;   // release used up by the 0.3 s 存储电台 hold
      else
        needRedraw |= handleClick(button.wasShortPressed);
    }
  }

  // 存储电台 view: five seconds without input return to the previous menu.
  if(memoryTick(encCount || button.isPressed ||
                button.wasClicked || button.wasShortPressed))
    needRedraw = true;

  // 输入频率 keypad: five seconds without input exits without applying.
  if(freqEntryTick(encCount || button.isPressed ||
                   button.wasClicked || button.wasShortPressed))
    needRedraw = true;

  // 电波收音机 and 网络播放 are mutually exclusive. Entering the 网络播放
  // desktop powers the SI4732 down: its analog path would only add hiss to
  // the I2S playback and the chip draws current for nothing. The onboard
  // analog amplifier is switched off with it -- a powered-down chip leaves
  // its analog output floating, which the amp would reproduce as hum
  // (same sequence as Bluetooth standby). Leaving the desktop (any command
  // that closes it) stops network playback and wakes the
  // receiver again like TV style standby: tuning, bandwidth and DSP patch
  // state are all restored, and the volume fades back in.
  {
    static bool netplayRadioOff = false;
    // R191b: 网络电视(CMD_NETTV)仍属于「网络播放」家族——它复用同一套 Audio
    // 对象和临时借来的 Wi-Fi。旧代码只认 CMD_NETPLAY，点进电视的瞬间
    // currentCmd 变成 CMD_NETTV 就被误判为"离开网络播放"，于是 netRadioStop()
    // 掐掉刚启动的电视音频、netPlayRestoreRadioWifi() 把借来的 Wi-Fi 还回去
    // (wifiModeIdx=NET_OFF 时直接 netStop 关 WiFi)，表现为电视没声/黑屏/
    // 再点一下就断网。这里把 CMD_NETTV 与 CMD_NETPLAY 一视同仁。
    // R647 审查修复：L3 CMD_NETTV 无赋值点，死比较删除；电视实际跑
    // CMD_NETPLAY + netTvActive()。
    const bool inNetFamily = (currentCmd == CMD_NETPLAY);
    if(inNetFamily && !netplayRadioOff)
    {
      netplayRadioOff = true;
      // Soft entry: fade the volume out, drop the onboard amplifier, then
      // power the chip down (radioStandbyEnter no-ops if already down).
      muteOn(MUTE_TEMP, true, true);
      radioStandbyEnter();
    }
    else if(!inNetFamily && netplayRadioOff)
    {
      netplayRadioOff = false;
      netRadioStop();
      // 网络播放 borrowed Wi-Fi; give the radio its own Wi-Fi setting back
      // (关 stays 关) so the two sides remain independent.
      netPlayRestoreRadioWifi();
      // The radio's power timers were paused while 网络播放 was up: restart them
      // from now instead of firing the moment the radio screen returns.
      elapsedSleep = millis();
      offTimerRestart();
      standbyTimerRestart();
      if(radioInStandby())
      {
        radioStandbyLeave();
        // Unmute with MUTE_TEMP so a mute the user set beforehand survives,
        // then make sure the onboard amplifier is back: the MUTE_TEMP unmute
        // skips the amp while the user mute is still held.
        muteOn(MUTE_TEMP, false, true);
        if(PIN_AMP_EN >= 0 && !sleepOn()) digitalWrite(PIN_AMP_EN, HIGH);
      }
      needRedraw = true;
    }
  }

  // Each source executes independently, so simultaneous inputs are not lost.
  // R708: 串口/BLE/TCP 命令带来的状态变化属真实事件，强制整屏。
  bool cmdChanged = serialLoop(usbModeIdx);
  cmdChanged |= bleLoop(bleModeIdx);
  cmdChanged |= tcpLoop(tcpModeIdx);
  if(cmdChanged) { needRedraw = true; playUiForceFull = true; }
  uint32_t currentTime = millis();
  const bool heldRotation = physicalPushAndRotate || blePushAndRotate();
  needRedraw |= heldRotation != pushAndRotate;
  pushAndRotate = heldRotation;
  // R238: 按住编码器本身也算活动（原来靠粘滞的 physicalPushAndRotate 间接
  // 实现），否则按住不动的 2 秒里熄屏倒计时会走完，长按手势被熄屏打断。
  if(pushAndRotate || button.isPressed) touchActivity();

  // Disable commands control
  if((currentTime - elapsedCommand) > ELAPSED_COMMAND)
  {
    // R647 审查修复：L3 删除 currentCmd != CMD_NETTV 死比较（无赋值点，恒真）。
    if(currentCmd != CMD_NONE && currentCmd != CMD_SEEK && currentCmd != CMD_SCAN && currentCmd != CMD_MEMORY && currentCmd != CMD_FREQENTRY && currentCmd != CMD_NETPLAY)
    {
      currentCmd = CMD_NONE;
      needRedraw = true;
    }

    elapsedCommand = currentTime;
  }

  // Display sleep timeout. The radio's 睡眠定时 is part of the radio config, so
  // it is paused while 网络播放 is up (the network side has its own timers); the
  // idle interval restarts from the moment the radio screen comes back.
  //
  // 临时热点 / 临时连接期间也不会熄屏：轻睡和 CPU 休眠都会 netStop()，屏幕
  // 一黑热点或连接就断了。等看门狗结束会话、恢复原 Wi-Fi 设置后，计时重新开始。
  if(currentCmd == CMD_NETPLAY || netTempActive())   // R647 审查修复：L3 删除 CMD_NETTV 死比较
    elapsedSleep = currentTime;
  else if(currentSleep && !sleepOn() &&
          ((currentTime - elapsedSleep) > currentSleep * 1000))
  {
    sleepOn(true);
    // CPU sleep can take long time, renew the timestamps
    elapsedSleep = elapsedCommand = currentTime = millis();
  }

  if((currentTime - elapsedRSSI) > MIN_ELAPSED_RSSI_TIME)
  {
    needRedraw |= processRssiSnr();
    elapsedRSSI = currentTime;
  }

  // Periodically check received RDS information
  if((currentTime - lastRDSCheck) > RDS_CHECK_TIME)
  {
    needRedraw |= (currentMode == FM) && !radioInStandby() && checkRds();
    lastRDSCheck = currentTime;
  }

  // Periodically check schedule
  if((currentTime - lastScheduleCheck) > SCHEDULE_CHECK_TIME)
  {
    needRedraw |= identifyFrequency(currentFrequency, true);
    lastScheduleCheck = currentTime;
  }

  // Tick preferences time, saving changes when there has
  // been no activity for a while
  prefsTickTime();

  // Apply queued web operations, then advance WiFi and time synchronization.
  // R708: 以下 tick 都是「配置/时钟/状态文字真变了」，置 playUiForceFull 让
  // 这一帧走整屏；稳态无变化时不置位，主循环一帧整屏都不画。
  { uint32_t t = millis(); if(webTick()) { needRedraw = true; playUiForceFull = true; } probeSlow("网页", t); }
  netShareDbgMark(102);
  if(netTickTime()) { needRedraw = true; playUiForceFull = true; }
  netWifiTickAuto(millis());

  // 配网页只跟临时热点会话走：会话结束（看门狗恢复原 Wi-Fi 设置）就收页。
  if(apInfoShowing() && !netTempActive())
  {
    apInfoHide();
    needRedraw = true;
    playUiForceFull = true;
  }
  // 载入 EiBi 等临时连接联网成功后再开始下载。
  if(eibiTick()) { needRedraw = true; playUiForceFull = true; }

  // Update clock display
  if(clockUpdate()) { needRedraw = true; playUiForceFull = true; }

  // Periodically refresh the main screen
  // This covers the case where there is nothing else triggering a refresh
  if(needRedraw) background_timer = currentTime;
  if((currentTime - background_timer) > BACKGROUND_REFRESH_TIME)
  {
    if(currentCmd == CMD_NONE) needRedraw = true;
    background_timer = currentTime;
  }

  // Expire status messages even when no other display content changes.
  if(statusTick(millis())) { needRedraw = true; playUiForceFull = true; }

  // FM 立体声状态单独变化时也要重绘：原来只有 RSSI/SNR 变化才刷新，
  // 弱信号下导频忽有忽无时图标会停在旧状态。
  static bool lastPilot = false;
  bool pilot = (currentMode == FM) && (fmStereoIdx != FM_STEREO_MONO) && rx.getCurrentPilot();
  if(pilot != lastPilot)
  {
    lastPilot = pilot;
    needRedraw = true;
  }

  // Redraw screen if necessary
  // 起播预热（R73 方案 C → R188 收紧）：刚进入播放的几秒，解码任务要先把输出
  // 缓冲填满，这段时间做全屏重画会把开曲拖成断续。b194 实测起播头几秒
  // `慢 重画 287~437ms`（R141 同源、比原来 200ms 更重），旧参数 2500ms 窗口内
  // 每 600ms 一帧 ≈ 4 帧 × 400ms = 1.6s CPU 被重画占用。R188 收紧为：
  // 窗口 3200ms、间隔 1200ms（约 2~3 帧），并把"预热中"标志交给绘制层，
  // 让播放页跳过频谱柱与滚动标题等纯动画（只画进度/时间/状态）。
  // 输入事件照常生效，只是画面最多晚 1.2 秒；窗口结束自动恢复全动画。
  // R188F 治本：起播冻结整屏（b195/b197 实测方案1+2无效——慢重画不降反升，
  // 栈恒为 drawScreen 一条链 200~543ms，抢 HE-AAC 解码核 = "卡卡卡"）。
  // 与旧方案区别：不再"限间隔/跳动画"（治标且无效），而是起播期干脆不画整屏，
  // 只每 500ms 局部刷进度条+时间码（netPlayProgressFastTick 直画 tft），让解码
  // 任务独占 CPU。解冻信号用「首声事件」而非固定秒数；R492 起首声后还要再稳
  // 10 s 才解冻（声音平滑了再全量重画），兜底 40 s，避免慢源进度条一直不动。
  // 只对"文件/播客起播"（owner != NONE）冻结；电台起播 owner=NONE 不冻，
  // 且 currentCmd==CMD_NETPLAY 才冻，收音机页完全不受影响。
  static int8_t warmState = -1;
  static uint32_t warmAt = 0;
  static uint32_t warmAudioAt = 0;   // R492: 首声时刻，首声后再稳 10 秒才解冻
  static bool warmThawed = false;
  static bool wasFrozen = false;
  // R188F: 点播后必须先完整画出播放页一帧再冻结，否则 netPlayProgressFastTick()
  // 会按播放页坐标直接往物理屏画进度/时间，叠在还没换掉的列表页上 -> 花屏。
  static bool wasPlayerUi = false;
  static bool playerPageDrawn = false;
  bool freezeScreen = false;
  {
    const int8_t rs = netRadioState();
    if(rs != warmState)
    {
      warmState = rs;
      if(rs == NETRADIO_CONNECTING || rs == NETRADIO_PLAYING)
      {
        // 新一次起播（CONNECTING 进入）才重置；PLAYING 是首声后状态，不重置
        if(rs == NETRADIO_CONNECTING)
        {
          warmAt = millis();
          warmAudioAt = 0;         // R492: 新一集重新计首声
          warmThawed = false;
        }
      }
      else if(rs == NETRADIO_IDLE)
        warmThawed = false;
    }
    const bool filePlay = netRadioFileOwner() != NETRADIO_OWNER_NONE;
    const uint32_t since = (uint32_t)(millis() - warmAt);
    const bool playerUi = netPlayerUiActive();
    if(playerUi && !wasPlayerUi) playerPageDrawn = false;  // 刚跳进播放页：先画一帧
    wasPlayerUi = playerUi;
    if(!warmThawed && filePlay && playerUi && playerPageDrawn &&
       currentCmd == CMD_NETPLAY &&
       (rs == NETRADIO_CONNECTING || rs == NETRADIO_PLAYING))
    {
      // R354: 首声到达 或 30 s 兜底 → 解冻。
      // 实测慢源（320kbps 播客）首声要 35~65 s，旧 6 s 兜底
      // 过早解冻，起播期每 3 s 一次 300ms 全屏重画抢 HE-AAC 解码 CPU，
      // 反而把首声拖得更久。R492 再改为「首声 + 稳 10 s」才解冻：
      // 正常源首声 1~3 s + 10 s 平滑期；慢源冻结到首声+10 s 或 40 s 兜底；
      // 失败源 40 s 后解冻显示状态，160 s 判死，不会一直静止。
      // R492: 阿龙要求「卡的时候别重画，等声音平滑了再画」——原来首声一到
      // 立刻解冻并全量重画，那一帧实测 200~543ms，正好抢 HE-AAC 解码 CPU，
      // 就是开头几秒卡卡的原因。现在首声后再稳 10 秒才解冻重画；期间只每
      // 500ms 局部刷进度/时间。兜底 30s→40s，给慢源留足「首声+10秒」的余量。
      if(netRadioHadAudio() && !warmAudioAt) warmAudioAt = millis();
      const bool audioSettled = warmAudioAt &&
                                (uint32_t)(millis() - warmAudioAt) >= 10000;
      if(audioSettled || since >= 40000)
        warmThawed = true;
      else
        freezeScreen = true;
    }
    netPlayWarmupSet(freezeScreen);   // 绘制层：冻结期跳过频谱/滚动标题
    // R494: 取消 R188F 留下的「解冻那一帧强制全量重画」。那是当年为了把
    // 冻结期没画的标题/状态条/频谱一次补齐，实测那一帧 drawScreen 200~543ms
    // 正好抢首声后的 HE-AAC 解码 CPU，就是阿龙说的开头卡顿老问题。现在
    // 进度/时间(netPlayProgressFastTick)、并发路数(netPlayLaneFastTick)、
    // 电平条/律动条/标题集数(每轮 FastTick)都已局部直画，静态内容由真正
    // 需要的重画补，不再为「补齐」专门全量画一帧。
    // 解冻帧只置局刷请求，让下面走 canLocalFast 局部路径，不再 drawScreen。
    if(wasFrozen && !freezeScreen && netPlayLocalRedrawOk()) needRedraw = true;
    wasFrozen = freezeScreen;
  }

  if(freezeScreen)
  {
    // 冻结期丢弃一切自动整屏重画；进度/时间由下面每轮 FastTick 组统一局部刷
    // （R708：netPlayProgressFastTick 自带 500ms 门控，效果与原来完全一致）。
    // 用户主动按键触发的 drawScreen 走下面 needRedraw 之外的独立路径，照常响应。
    needRedraw = false;
  }
  // R191v: 回退 b240 的「电视期间跳过整屏重画」改动。该改动基于错误判断
  // （误以为 535ms/黑屏=整屏重画），且会引入新 bug：边框只在进入时画一次，
  // 换台/状态变化时左菜单框不再更新。经逐行比对，能播的 iptv 版本用的就是
  // 下面这个原始写法（每轮 needRedraw 照常 drawScreen，视频由 netTvTick 补刷），
  // 证明整屏重画无害。真正的黑屏/超时根因是 avmux 帧头 off-by-2（见 NetTV.cpp
  // R191v），已单独修复，这里恢复成与能播版一致的写法。
  bool tvUiPushed = false;   // R191o: 本轮是否真有整屏 pushSprite 冲掉视频区
  // R329: 文件/播客播放中把「自动整屏重绘」限到 3 秒一次，给解码让出 CPU。
  // 只拦自动重画（进度秒变化触发）；弹窗/菜单打开时不拦，避免按键反馈延迟。
  static uint32_t playUiRedrawAt = 0;
  // R473: 停播(IDLE)停在播放桌面时也要节流。原来只认 owner!=NONE，播完/未播
  // owner=none 就完全不节流，时钟/状态等每秒 tick 各置一次 needRedraw → 每秒
  // 290ms 整屏。IDLE 的界面是静态的，无输入的自动 tick 节流到 3 秒足够。
  // R474: 但用户操作（编码器/按键）必须即时响应，绝不节流 —— 见下方 hasInput。
  // R474: hasInput 必须算在节流判断之前。R473 把它定义在节流之后，注释声称
  // "输入走独立路径不受节流"其实没生效：IDLE 下转编码器置的 needRedraw 被
  // 3 秒节流吞掉，界面最多 3 秒才动一次 = 用户说的"卡得没法弄"。
  // g8: 按住不放（isPressed）也算用户操作——R473/R708 的 3 秒节流原来只认点击/短按/
  // 长按边沿事件，桌面 IDLE 按住弹提示窗/菜单时 needRedraw 被节流直接丢弃=什么都不弹。
  // 松手后 isPressed 现算回 false，节流自动恢复，无需额外复位代码。
  const bool hasInput = (encCount != 0) || button.isPressed || button.wasClicked ||
                        button.wasShortPressed || button.isLongPressed;

  // R712：纯旋钮转动(无点击)标记。网络播放列表是「居中选中、转一格整列滚动
  // 一行」的画法，转一格 hasInput=true 就强制整屏 drawScreen，desk 段实测
  // 168~196ms（日志 1024~1026s 连转几格=连续 4 次 212~228ms 整屏），这就是
  // 「网络播放菜单下转旋钮特别卡」的根因。这里让列表页的纯转动走「只重绘
  // 右侧列表区」的局刷(netPlayCursorPaneRedraw)，静态的左来源栏/电池框/
  // 提示条/电平条保持 spr 上一帧内容，省掉整屏重画。点击/短按(进菜单、点播、
  // 切歌确认)仍走整屏即时响应；弹窗/播放页/预览页不做局刷，照旧整屏。零新增堆。
  const bool r712EncOnly = (currentCmd == CMD_NETPLAY) && (encCount != 0) &&
                           !button.wasClicked && !button.wasShortPressed &&
                           !button.isLongPressed;
  // R708: CONNECTING（重连/起播中）也纳入 3 秒节流。原来只认 owner!=NONE
  // 或 IDLE，网络电台 CONNECTING 时 owner=NONE 不节流，而动画定时器在
  // CONNECTING 会每 60ms 请求整屏（retry 计数），重连期照样卡死主循环。
  const bool playUiThrottle = (currentCmd == CMD_NETPLAY) &&
                              !netPlayerMenuActive() &&
                              (netRadioFileOwner() != NETRADIO_OWNER_NONE ||
                               netRadioState() == NETRADIO_IDLE ||
                               netRadioState() == NETRADIO_CONNECTING);
  // R372（b399）：稳态可局部化的帧不再走 3 秒节流——它本来就便宜（只刷小块），
  // 让它每秒进度 tick 都能局部更新；只有仍需整屏的帧才保留 3 秒节流。
  // R708: 播放页与列表页稳态统一由 netPlaySteadyLocalOk() 判局刷。
  const bool canLocalFast = needRedraw && !freezeScreen && !playUiForceFull && netPlaySteadyLocalOk();
  // R474: 有用户输入时绝不节流，本帧即时整屏重画（IDLE 局刷门控只认 PLAYING）。
  // R647 审查修复：L3 删除 currentCmd != CMD_NETTV 死比较（无赋值点，恒真；
  // 电视在 CMD_NETPLAY 下由 playUiThrottle/netTvActive() 各自门控）。
  if(needRedraw && playUiThrottle && !canLocalFast &&
     !playUiForceFull && !hasInput &&
     (uint32_t)(millis() - playUiRedrawAt) < 3000)
  {
    needRedraw = false;   // 仅无输入的自动 tick（时钟/进度）才丢弃，下一秒会重新置位
  }
  // R557（阿龙 2026-12-11 09:33）：熄屏（netPanelOff，面板已 sleep + 背光 0）时，
  // 任何绘制都看不见，却白抢 CPU——整屏 drawScreen 实测 300~1500ms，正是
  // "熄屏了还在那里重绘"、熄屏后仍卡的根因。这里统一拦掉整屏 + 局部快刷。
  // 唤醒走 netPlayWakePanel()/netPanelSet(false)：它会置 netWakeRedraw，
  // netPlayTimersTick 消费后置 needRedraw，唤醒那一帧照常整屏重画（不会黑屏）。
  // R647 审查修复：L3 删除 currentCmd != CMD_NETTV 死比较（无赋值点，恒真）。
  if(needRedraw && !netPlayScreenOff())
  {
    if(playUiThrottle) playUiRedrawAt = millis();

    // R372（b399）局部重绘 + R708 彻底版：稳态播放页与列表页后台播网络电台
    // （静态内容不变、仅进度/时间/频谱/滚动标题/信息条在动）且本帧没有用户
    // 输入时，一帧整屏都不画 —— 动态元素全部由下面每轮 FastTick 组直画 tft，
    // 省掉 desk 段 200~360ms 的全量绘制。网络电视/弹窗/切歌/按键/状态切换/
    // 目录就绪/WiFi/时钟等真实事件走下面的整屏，界面照常更新。
    // R712: 纯旋钮转动列表光标时，只重画右侧列表区（静态的左栏/电池/电平条
    // 保持 spr 上一帧），不再整屏 drawScreen —— 这是「网络播放菜单下转旋钮
    // 卡顿」的定点修复。点击/短按(r712EncOnly=false)、播放页切歌、预览态、
    // 弹窗等不满足门控，照旧走整屏，反馈即时不受影响。
    if(r712EncOnly && !freezeScreen && !playUiForceFull && netPlayCursorRedrawOk())
    {
      uint32_t t = millis();
      netPlayCursorRedraw();
      probeSlow("转光标", t);
    }
    else if(r712EncOnly && !freezeScreen && !playUiForceFull && netSearchCursorRedrawOk())
    {
      // g53：搜索页列表转动局刷——只重画右侧列表区（80MHz 降频下整屏 desk
      // 段实测 1.2s，这是「搜索页转动延迟 1-2 秒」的根因；局刷后 <100ms）。
      uint32_t t = millis();
      netSearchCursorRedraw();
      probeSlow("搜索转列表", t);
    }
    else if(!freezeScreen && !hasInput && !playUiForceFull && netPlaySteadyLocalOk())
    {
      // needRedraw 只在此消费，不做绘制；进度/并发数/电平/律动/标题/列表
      // 信息条/列表滚动行都在下面每轮调用组（各自相位或时间门控）。
    }
    else
    {
      uint32_t t = millis();
      netShareDbgMark(120);
      drawScreen();
      netShareDbgMark(121);
      probeSlow("重画", t);
      tvUiPushed = true;
      playUiForceFull = false;   // R451: 强制帧已完成，恢复常规 3 秒节流
      // R188F: 播放页已经完整画过一帧，下一轮起允许起播冻结。
      if(netPlayerUiActive()) playerPageDrawn = true;
    }
  }

  // R191k/o: 只有 UI 真的整屏重画过（sprite 把视频窗填成背景又 push 上屏），
  // 才需要用当前帧补刷一次视频区。旧写法每一轮 loop 都调 netTvRedraw()，
  // 即使没有新帧也白白 drawJpg 解码一次，把 25fps 拖到 6fps。
  // 无重绘的帧由 netTvTick() 收到新帧时自己直刷，无需重复解码。
  if(tvUiPushed && currentCmd == CMD_NETPLAY && netTvActive()) netTvRedraw();

  // R708: 稳态局刷统一调用组——每轮调用、各自带相位/时间门控，完全不依赖
  // needRedraw。切断动画定时器的整屏链后，界面动态元素全靠这里直画到 tft。
  if(currentCmd == CMD_NETPLAY) netPlayProgressFastTick();  // 进度条+时间码(500ms)
  if(currentCmd == CMD_NETPLAY) netPlayLaneFastTick();      // 播放页并发数/信息条(2s)
  if(currentCmd == CMD_NETPLAY) netPlayListFastTick();      // 列表页信息条/滚动行
  // 电平条最后画：整屏推送之后再把这一小块盖上去，不会被旧的一帧覆盖，
  // 即使某次全屏重画很慢，条子也会在这一轮结束时立刻更新。
  if(currentCmd == CMD_NETPLAY) netLevelMeterFastTick();
  // R405: 律动条照电平条范式每轮调用，内部用 90ms 相位门控自己刷，
  // 不再依赖 needRedraw（原先每秒才刷一次、跨 5 格，看着卡顿）。
  if(currentCmd == CMD_NETPLAY) netPlaySpectrumFastTick();
  // R407: 标题/集数也照电平条范式每轮调用，内部用 shift 与集数文字做门控，
  // 40ms 一格平滑推进；放在整屏推送之后，不会被旧帧盖掉。
  if(currentCmd == CMD_NETPLAY) netPlayTitleFastTick();
  // R248: R245 的 tft 直画局部快刷已停用（擦掉再逐行写，肉眼看得见一闪）。
  // 系统信息页改走上面 netSysInfoTick() 的差异门 + 整屏一次性绘制，不闪、
  // 温度实时；此处不再每轮补画。

  // 目录缓存补写：只在没播放、没在读目录、列表没换过时写一次 LittleFS。
  // 绝不能放在后台浏览任务里写（写 Flash 与重绘、Wi-Fi 中断撞车会 panic）。
  nsCacheIdleTick();

  // 记住当前界面（网络播放/网络电视=1 / 收音机=0）；崩溃重启时按它回到
  // 原来那一页。R191: 电视期间也必须记 1，否则电视期间看门狗复位会被
  // 判成「收音机」，一觉醒来跳到收音机界面（用户实测的跳屏 bug）。
  // R647 审查修复：L3 CMD_NETTV 无赋值点，死比较删除；电视实际跑
  // CMD_NETPLAY + netTvActive()，已包含在 == CMD_NETPLAY 里。
  {
    static uint8_t rtcMode = 0xFF;
    const uint8_t mode = (currentCmd == CMD_NETPLAY) ? 1 : 0;
    if(mode != rtcMode)
    {
      rtcMode = mode;
      rtcScreenNetplay = mode;
    }
  }

  // Add a small default delay in the main loop
  delay(5);
}
