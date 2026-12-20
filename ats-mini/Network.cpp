#include "Common.h"
#include "Storage.h"
#include "Utils.h"
#include "Menu.h"
#include "TcpMode.h"
#include "Web.h"
#include "SysLog.h"
#include "NetRadio.h"   // R647(L15): WAN 探针「播放中跳过」判定用 netRadioState()
#include "NetTV.h"     // R647(L15): 同上，网络电视在播判定用 netTvActive()

#include <atomic>
#include <WiFi.h>
#include <esp_sntp.h>
#include <esp_wifi.h>
#include <esp_netif.h>
#include <ESPmDNS.h>

#define CONNECT_TIME  3000  // Time of inactivity to start connecting WiFi
// R704(2026-12-16): STA 掉线后先给 ESP-IDF setAutoReconnect(true) 与 Arduino
// core 的 DoReconnect 一段自恢复窗口；窗口内不主动 disconnect/begin，避免
// 自己打出 36=STA_LEAVING + 201=NO_AP_FOUND 风暴、按 RSSI 乱换 AP。
// 官方依据：IDF v5.5 Wi-Fi Driver 指南「Event-Handling / Write Error-Recovery
// Routines Correctly at All Times」；原 3 秒(CONNECT_TIME)实测不够（283s 巡检
// →286s 轻量重连），窗口做成有上限常量，只在一轮掉线内生效，不无限等。
#define WIFI_SELF_HEAL_MS  8000
#define WIFI_AUTO_COOLDOWN  30000 // R501: 巡检触发连接操作后冷却 30s，再恢复 10s 巡视
#define WIFI_TOTAL_TIMEOUT  30000
#define WIFI_ATTEMPT_TIMEOUT  5000
#define WIFI_DISCOVERY_TIMEOUT  15000 // Leave time to connect after probing hidden APs
#define NTP_TIMEOUT  45000 // Allow startup delay and fallback to the third server
// R539: 已存 WiFi 数量上限 MAX_WIFI_NETWORKS 定义在 Common.h（Web 表单共用）。
// 实际使用个数由 wifiNetworkCount 变量按"存了几个就算几个"决定，不写死 3。

#ifndef WIFI_POWER_LEVEL
#define WIFI_POWER_LEVEL WIFI_POWER_17dBm
#endif

enum class NetState : uint8_t { Idle, Scanning, Probing, Connecting, Retry, Online };
static NetState netState = NetState::Idle;
static uint8_t activeNetMode = NET_OFF;
static uint32_t netStarted, attemptStarted;
static std::atomic<bool> connectRequested{false};
static std::atomic<bool> timeSynchronized{false};
// Retain NTP precedence over RDS even if the user resets clock validity.
static bool ntpHasTime = false;

// R539: Keep the strongest identified AP for each saved network. Array capacity
// is a compile-time upper bound (9); wifiNetworkCount is how many slots actually
// hold an SSID right now, so scan/probe/switch loops only iterate the live ones.
struct WiFiNetwork
{
  String ssid, password;
  int32_t rssi;
  int32_t channel;
  uint8_t bssid[6];
  bool tried;
  bool open;
};
static WiFiNetwork wifiNetworks[MAX_WIFI_NETWORKS];
static int wifiNetworkCount = 0;   // R539: 实际存了几个 WiFi（变量，非写死 3）
// R630: 全球通 WIFI 页手动连接锁定。>=0 = 用户手动指定连第 N 个已存 WiFi，
// 期间暂停自动巡检抢回、断线也只重连这一个；-1 = 无锁定（正常自动选最强）。
// 纯运行时变量，不写 prefs —— 重启即失效，恢复"开机自动选最强"。
static int wifiManualIndex = -1;
// Scan results stay alive while hidden APs are identified using saved credentials.
static int probeAP = 0;
static uint8_t probeNetwork = 0;

//
// Access Point (AP) mode settings
//
static const char *apSSID    = RECEIVER_NAME;
static const char *apPWD     = 0;       // No password
static const int   apChannel = 10;      // WiFi channel number (1..13)
static const bool  apHideMe  = false;   // TRUE: disable SSID broadcast
static const int   apClients = 3;       // Maximum simultaneous connected clients

static bool itIsTimeToWiFi = false; // TRUE: Need to connect to WiFi
static uint32_t connectTime = 0;
// R704: 自恢复观察窗口截止时刻(millis)，0 = 不在窗口内。
static uint32_t selfHealUntil = 0;
// g58: 本次开机是否连上过 WiFi——首连失败与运行中掉线分开处理。
static bool s_wifiEverConnected = false;

static bool wifiScanHidden = false;

// Boot AP grace period: the hotspot starts by default on every boot (even
// with the configured mode off or STA-only) so the web UI is always reachable;
// if no client connects within AP_GRACE_PERIOD, netTickTime() closes it again.
#define AP_GRACE_PERIOD 60000
static uint32_t apGraceStart = 0;   // boot time of the current AP window, 0 = off
static bool apClosed = false;       // grace period already ran for this window
static bool apClientSeen = false;   // a client connected: keep the AP up
static bool mdnsStarted = false;    // mDNS registered once per power cycle

// 临时热点（设置 → Wi-Fi → 临时热点）：90 秒无客户端就恢复收音机原来的
// Wi-Fi 配置；连接过再断开，也从最后断开时刻重新计 90 秒。
#define AP_TEMP_TIMEOUT 90000
static bool apTempActive = false;
static uint32_t apTempStart = 0;       // opened at
static uint32_t apTempSeen = 0;        // last time a client was connected
static uint8_t apTempRestoreMode = NET_OFF;

// 临时连接（设置 → Wi-Fi → 临时连接）：用保存的账号临时连一次 STA，90 秒
// 没有数据连接就恢复原来的模式。连上以后会话继续（期间不熄屏），链路断开
// 或任务完成时再恢复原模式。全程不改 wifiModeIdx。
#define STA_TEMP_TIMEOUT 90000
#define STA_TEMP_DROP_GRACE 15000   // 连上后掉线多久才算“连接关闭”
static bool staTempActive = false;     // 临时会话进行中（连接中或已连上）
static bool staTempLinked = false;     // 本次会话连上过
static uint32_t staTempStart = 0;
static uint32_t staTempDownAt = 0;     // 连上后第一次发现断线的时刻，0 = 在线
static uint8_t staTempRestoreMode = NET_OFF;

static bool netTempStaEnd(const char *reason);

static void wifiInitAP();
static void wifiStartScan();
static void wifiTryNext();
static void wifiProbeNext();
static void wifiRememberAP(WiFiNetwork &network, int index);
static void wifiConnected(uint32_t now);
static void wifiConnectionFailed();
static void wifiRegisterPowerLevelCallback();
static void wifiPowerLevelOnEvent(WiFiEvent_t event);
// R638: WiFi 掉线/重连只读探针（两参数回调，取 reason 码）。纯日志，不改 WiFi 行为。
static void wifiLinkOnEvent(arduino_event_id_t event, arduino_event_info_t info);

// WIFI 自动巡检开关状态（持久化到 prefs）
static bool wifiAutoEnabled = true;
static bool wifiAutoProbed = false;   // R350: netInit 首次从 prefs 读 wifiAuto 的标记
static uint32_t wifiAutoNextCheck = 0;

//
// Delayed WiFi connection
//
void netSetScanHidden(bool enabled)
{
  wifiScanHidden = enabled;
}

void netRequestConnect()
{
  // The web callback runs on another task. The main loop owns the deadline.
  connectRequested.store(true);
}

// ---------------------------------------------------------------------------
// WIFI 自动巡检开关
// ---------------------------------------------------------------------------

bool netWifiAutoState()
{
  return(wifiAutoEnabled);
}

// ---------------------------------------------------------------------------
// R630: 全球通 WIFI 页——列出 / 手动连接已存 WiFi
// 纯运行时操作，不写 prefs：重启后 wifiManualIndex 归 -1，恢复自动选最强。
// ---------------------------------------------------------------------------
int netWifiSavedCount()
{
  return(wifiNetworkCount);
}

const char *netWifiSavedSsid(int i)
{
  if(i < 0 || i >= wifiNetworkCount) return(nullptr);
  return(wifiNetworks[i].ssid.length() ? wifiNetworks[i].ssid.c_str() : nullptr);
}

bool netWifiManualLocked()
{
  return(wifiManualIndex >= 0);
}

bool netWifiConnectIndex(int i)
{
  if(i < 0 || i >= wifiNetworkCount) return(false);
  WiFiNetwork &target = wifiNetworks[i];
  if(!target.ssid.length()) return(false);

  // 若 WiFi 硬件没在 STA 模式（关着/纯 AP），先完整拉起来；
  // 否则只断开当前关联，直接连目标 SSID，不重建整个 TCP 栈。
  wifi_mode_t m = WiFi.getMode();
  if(m == WIFI_MODE_NULL || m == WIFI_MODE_AP)
    netInit(NET_CONNECT);

  wifiManualIndex = i;            // 先置锁定：netWifiTickAuto 立刻停手
  WiFi.disconnect(false);
  netStarted = millis();
  attemptStarted = millis();
  netState = NetState::Connecting;
  const char *password = target.open || !target.password.length() ? nullptr : target.password.c_str();
  sysLog("wifi", "手动连接 WiFi: %s (第%d/%d个)", target.ssid.c_str(), i + 1, wifiNetworkCount);
  // R632: 手动切换一律走 SSID+密码标准关联。保存的 channel/bssid 可能已过期
  // （热点换信道/换 BSSID 或重建后），带旧值 begin 会一直连不上且重试永远走同一条路。
  WiFi.begin(target.ssid.c_str(), password);
  return(true);
}

void netWifiSetAuto(bool on)
{
  // R500: PM_WIFI 开关语义——「关」就是真关：停巡检 + 持久化 + 真 netStop()
  // 关掉 WiFi 硬件，网络播放中亦然；「开」才强制拉起。移除 R361 那套
  // 「播放中只停巡检不杀 WiFi」的自动续命逻辑——用户选了关就保持关。
  if(!on)
  {
    // 关 → 停巡检 + 持久化 + 真关 WiFi（无论是否在网络播放）
    wifiAutoEnabled = false;
    Preferences prefs;
    if(prefs.begin("network", false))
    {
      prefs.putUChar("wifiAuto", 0);
      prefs.end();
    }
    wifiAutoNextCheck = 0;   // 下次 tick 立即生效

    if(activeNetMode != NET_OFF)
    {
      sysLog("wifi", "WIFI 开关关闭, 停止 WiFi");
      netStop();
    }
    return;
  }

  // 开 → 持久化 wifiAutoEnabled=true，然后**不管当前 wifiAutoEnabled 是什么值**
  // 都确保 WiFi 硬件在跑并且在连。PM_WIFI "开" 的语义是强制拉起，不是"巡检开关"。
  wifiAutoEnabled = true;
  {
    Preferences prefs;
    if(prefs.begin("network", false))
    {
      prefs.putUChar("wifiAuto", 1);
      prefs.end();
    }
  }
  wifiAutoNextCheck = 0;

  // 如果 WiFi 现在关着或断着就拉起来——这是 PM_WIFI "开" 的核心行为
  if(activeNetMode == NET_OFF || WiFi.status() != WL_CONNECTED)
  {
    uint8_t mode = wifiModeIdx;
    if(mode == NET_OFF || mode == NET_SYNC)
      mode = NET_CONNECT;   // 用户持久化设了关/只对时——网播强制切连接，但不覆写持久化

    sysLog("wifi", "PM_WIFI 开: 拉起 WiFi (mode=%d, wifiModeIdx=%d)",
           (int)mode, (int)wifiModeIdx);
    netInit(mode);
    netRequestConnect();
    // R501: 刚下发连接操作，先冷却 30s 再恢复 10s 巡检——避免 WiFi 还没起来
    // 时就每 10s 重复触发连接，和正在跑的连接状态机打架。
    wifiAutoNextCheck = millis() + WIFI_AUTO_COOLDOWN;
  }
  else
  {
    sysLog("wifi", "PM_WIFI 开: WiFi 已在连, 巡检开启");
  }
}

void netWifiTickAuto(uint32_t now)
{
  // R630: 全球通 WIFI 页手动锁定了某个 SSID——暂停自动巡检，避免它发现
  // 信号更强的 AP 或断连时自作主张切走。断线由 wifiTryNext() 的锁定分支
  // 只重连这一个；重启后 wifiManualIndex 归 -1，自动巡检照常恢复。
  if(wifiManualIndex >= 0) return;
  // R500: 用户在 PM_WIFI 选了关就保持关——巡检不再自动开回来，睡眠唤醒/重启亦然。
  if(!wifiAutoEnabled) return;
  // R503: PM_WIFI 显示「开」就是真开。旧代码这里是 `activeNetMode==NET_OFF return`，
  // 若之前在「设置→Wi-Fi」选过关（NET_OFF），开机 WiFi 就是关的，巡检又被这道守卫
  // 挡住 → 「显示开、却既不拉网也不巡视」的死状态（阿龙 17:51 报的现象）。
  // 现在改成：显示开 + WiFi 没连 + 模式是 NET_OFF 时，强制切到「连接」把 WiFi
  // 真正拉起来（和点「开」同一套逻辑），随后进入正常巡视。
  // 只有用户真在 PM_WIFI 选了「关」（上面已 return）才不动——R500 的真关保留。
  if(activeNetMode == NET_OFF && WiFi.status() != WL_CONNECTED)
  {
    sysLog("wifi", "巡检: WIFI开但模式NET_OFF, 强制切连接拉起");
    uint8_t mode = wifiModeIdx;
    if(mode == NET_OFF || mode == NET_SYNC) mode = NET_CONNECT;
    netInit(mode);
    netRequestConnect();
    wifiAutoNextCheck = now + WIFI_AUTO_COOLDOWN;
    return;
  }
  if(activeNetMode == NET_OFF) return;

  if(wifiAutoNextCheck == 0) wifiAutoNextCheck = now + 10000;
  if((int32_t)(now - wifiAutoNextCheck) < 0) return;
  wifiAutoNextCheck = now + 10000;

  // N-02 v2: 守卫只挡"已经在连了"的状态。Online 状态 WiFi 理论上该连着，
  // 如果断了（status!=CONNECTED）且 auto-reconnect 没连回去，巡检应该
  // 触发轻量重连帮助恢复。Idle 状态就是 WiFi 还没启动的初始状态，也
  // 允许巡检（等用户进入网络播放）。
  // 唯一需要挡的是：Scanning / Probing / Connecting / Retry —— WiFi 正在
  // 努力连，别添乱。
  switch(netState)
  {
    case NetState::Scanning:
    case NetState::Probing:
    case NetState::Connecting:
    case NetState::Retry:
      return;   // WiFi 正在连，别添乱
    default:
      break;    // Idle / Online 都让巡检跑
  }

  if(WiFi.status() != WL_CONNECTED)
  {
    sysLog("wifi", "WIFI 巡检发现断连(status=%d,netState=%d), 触发重连",
           (int)WiFi.status(), (int)netState);
    // 如果 WiFi 断了但 netState 还卡在 Online（没有 STADISCONNECTED 回调
    // 会把它重置），这里顺便把它清成 Idle，让后续重连链能正常跑。
    if(netState == NetState::Online) netState = NetState::Idle;
    netRequestConnect();
    // R501: 已经下发重连操作，冷却 30s 再恢复 10s 巡检。否则 WiFi 还没连上，
    // 10s 后巡检又触发一次连接，和状态机正在跑的扫描/关联冲突。
    wifiAutoNextCheck = now + WIFI_AUTO_COOLDOWN;
    return;
  }

  // ---- 轻量国内直连诊断 ----
  // WiFi.status() == WL_CONNECTED 只说明 ESP32 ↔ AP 通了，不说明 AP ↔ 互联网通了。
  // 比如路由器 WAN 口断了、或 DHCP 拿到 IP 但网关没路由。
  // 加一个极轻量诊断：TCP 连阿里 DNS (223.5.5.5:53) —— 国内直连最稳定、开销极小
  // （只是 TCP 三次握手，超时 0.8 秒（R647 起，原 1.5 秒），不下载数据，不碰 TLS）。
  // 绝对不测国外源——连不连得上由实际播放/下载过程自己说话。
  // 只在 Online 状态 + 网络播放上下文里测（其他场景省资源）。
  // 策略：5 秒一次，连续失败 3 次才认定 WAN 断了（避免一次偶发抖动误报）。
  // 诊断结果只写日志，不触发重连——重连还是 WiFi 红了才做。
  // R647 审查修复：L15① —— 播放中跳过探测：电台/播客真正出声（netRadioState()
  // == NETRADIO_PLAYING，即 audio.isRunning() 落地的状态）或网络电视在播
  // （netTvActive()）时，流数据还在走就说明 WAN 显然通着，同步 connect 只会
  // 白冻主循环；断流/缓冲失败这些真正需要诊断 WAN 的时刻（状态回落
  // CONNECTING/IDLE、TV 退出）照测。另见下方 L15② 的 800ms 超时。
  {
    static uint32_t diagNext = 0;
    static int diagFailStreak = 0;
    static bool diagPrevOk = true;
    static uint32_t diagGraceUntil = 0;   // 刚连上后 10 秒内不测（等 DHCP 稳定）
    if(netState == NetState::Online
       && currentCmd == CMD_NETPLAY   // R647 审查修复（L3）：CMD_NETTV 全工程无赋值点，死比较删除（电视实际跑 CMD_NETPLAY+netTvActive()）
       && netRadioState() != NETRADIO_PLAYING && !netTvActive())
    {
      if(diagGraceUntil == 0) diagGraceUntil = now + 10000;
      if((int32_t)(now - diagGraceUntil) >= 0)
      {
        if(diagNext == 0) diagNext = now + 5000;
        if((int32_t)(now - diagNext) >= 0)
        {
          diagNext = now + 5000;
          // DHCP 拿不到网关 IP = WiFi 虽然连了但没路由
          IPAddress gw = WiFi.gatewayIP();
          bool ok = true;
          if(gw == IPAddress(0,0,0,0))
          {
            ok = false;
          }
          else
          {
            WiFiClient probe;
            // R516（代码审查 M6）：原 setTimeout(1500) 在 Arduino WiFiClient 里
            // 单位是「秒」且只改读超时，不改建连超时——这条 TCP 探针实际仍用
            // 默认约 3s， WAN 断了要等 3s 才判失败。改用官方带 timeout_ms 的
            // connect 重载，把建连超时真正设为 1500ms（与注释「超时 1.5 秒」一致）。
            // R647 审查修复：L15② —— 建连超时 1500→800ms：探针在主循环里同步
            // 跑，WAN 断开时 1.5 秒冻主循环太久；800ms 足够判断可达性（RST
            // 立即返回，纯黑洞场景等满 800ms 判失败），偶发误判由既有的
            // 「连续 3 次才认定」兑底。
            ok = probe.connect(IPAddress(223, 5, 5, 5), 53, (int32_t)800);
            probe.stop();
          }
          if(ok)
          {
            diagFailStreak = 0;
            if(!diagPrevOk)
            {
              sysLog("wifi", "WAN 诊断恢复: 223.5.5.5:53 可达");
              diagPrevOk = true;
            }
          }
          else
          {
            diagFailStreak++;
            if(diagPrevOk && diagFailStreak >= 3)
            {
              sysLog("wifi", "WAN 诊断失败(%d次): 223.5.5.5:53 不可达 (路由器 WAN 断了?)",
                     diagFailStreak);
              diagPrevOk = false;
            }
          }
        }
      }
    }
  }
}

bool netTickTime()
{
  bool changed = false;
  uint32_t now = millis();

  // 临时热点看门狗：无连接（或最后一次断开）满 90 秒就恢复收音机的 Wi-Fi 设置。
  // 如果热点已经被别的模式替换掉（例如随后开了临时连接、或手动换了模式），
  // 这个看门狗必须作废，否则它到点会 netInit()，把正在用的连接一起重启。
  const wifi_mode_t wifiModeNow = WiFi.getMode();
  if(apTempActive && wifiModeNow != WIFI_MODE_AP && wifiModeNow != WIFI_MODE_APSTA)
  {
    apTempActive = false;
    apTempSeen = 0;
  }
  if(apTempActive)
  {
    if(WiFi.softAPgetStationNum() > 0) apTempSeen = now;
    uint32_t since = apTempSeen ? apTempSeen : apTempStart;
    if((uint32_t)(now - since) >= AP_TEMP_TIMEOUT)
    {
      apTempActive = false;
      wifiModeIdx = apTempRestoreMode;   // 原样恢复，不改用户设置
      netInit(wifiModeIdx);
      statusShow("临时热点已关闭", "90 秒无连接，已恢复原 Wi-Fi 设置", 5000);
      changed = true;
    }
  }

  // 临时连接看门狗：连上了就继续会话（期间不熄屏）；连上过之后要连续断开
  // 15 秒才算连接关闭（给自动重连留时间）；一直没连上则从点击起 90 秒。
  if(staTempActive && wifiModeNow != WIFI_MODE_STA && wifiModeNow != WIFI_MODE_APSTA)
    staTempActive = false;               // STA 已经被别的模式替换，会话作废
  if(staTempActive)
  {
    if(getWiFiStatus() >= 2)
    {
      staTempLinked = true;
      staTempDownAt = 0;
    }
    else
    {
      if(!staTempDownAt) staTempDownAt = now;
      const uint32_t since = staTempLinked ? staTempDownAt : staTempStart;
      const uint32_t limit = staTempLinked ? STA_TEMP_DROP_GRACE : STA_TEMP_TIMEOUT;
      if((uint32_t)(now - since) >= limit)
        changed |= netTempStaEnd(staTempLinked ? "连接已断开，已恢复原 Wi-Fi 设置"
                                               : "90 秒未联网，已恢复原 Wi-Fi 设置");
    }
  }

  // Boot AP grace period: close the default-on hotspot when no client ever
  // connects; once a client shows up, keep it until the next reboot.
  if(apGraceStart && !apClosed)
  {
    if(WiFi.softAPgetStationNum() > 0)
    {
      apClientSeen = true;
      apGraceStart = 0;
    }
    else if(now - apGraceStart >= AP_GRACE_PERIOD)
    {
      WiFi.softAPdisconnect(true);
      apClosed = true;
      apGraceStart = 0;
      statusShow("热点已关闭", "60 秒无连接");
    }
  }

  // R704: 窗口过期即归零（0 = 不在窗口），保证下一轮掉线能重新开窗；
  // 有符号差值判 millis 回绕，与本项目既有写法一致。
  if(selfHealUntil && (int32_t)(selfHealUntil - now) <= 0) selfHealUntil = 0;

  if(connectRequested.exchange(false))
  {
    connectTime = now;
    itIsTimeToWiFi = true;
  }
  if(itIsTimeToWiFi && now - connectTime > CONNECT_TIME)
  {
    itIsTimeToWiFi = false;
    // R689（启动/重连连弱 AP 修复）：3 秒兜底只在状态机空闲时接手。
    // Scanning / Probing / Connecting / Retry 由状态机自己的超时
    // （WIFI_ATTEMPT_TIMEOUT / WIFI_TOTAL_TIMEOUT）推进，wifiTryNext() 会按
    // RSSI 选最强已存网络；兜底在这里抢跑只会把刚选中的最强 AP 踢掉、
    // 换成下面轻量重连写死的 wifiNetworks[0]。状态机在跑就直接放手。
    if(netState == NetState::Scanning || netState == NetState::Probing ||
       netState == NetState::Connecting || netState == NetState::Retry)
    {
      sysLog("wifi", "R689 3秒兜底让路: 状态机在跑 netState=%d", (int)netState);
    }
    // N-01 🔴 高：ESP-IDF WiFi 栈 setAutoReconnect(true)，在 CONNECT_TIME=3s 窗口里
    // 可能已经自己连回去了（WiFi 图标已经绿了）。如果我们还执行 disconnect+begin，
    // 就是把一个好好的连接故意搞断再重连——这是用户观察到"红了变绿了又断"的根因。
    // 在进入轻量/完整分支前先查一次 WiFi.status()，已经连上就跳过整个重连链。
    else if(WiFi.status() == WL_CONNECTED)
    {
      sysLog("wifi", "重连跳过: WiFi 已自动恢复连接");
    }
    else if(activeNetMode == NET_OFF)
    {
      // 用户持久化或当前就是关 WiFi——尊重选择，不强行拉
      sysLog("wifi", "重连跳过: activeMode=NET_OFF 尊重用户关WiFi选择");
    }
    // R704: 自恢复观察窗口内不做任何主动重连动作（不 disconnect、不 begin、
    // 不换网）。上面的 R689 / N-01 / NET_OFF 三道原有防护一律优先、原样保留。
    // 只重新 arm 让窗口一过下个 tick 立即走下面的原有重连链，不依赖 30s 巡检
    // 冷却；守卫分支不打日志（wifiLinkOnEvent 掉线时已打一条），避免每 tick 刷屏。
    // 有符号差值判 millis 回绕，与本项目 Network.cpp 既有写法一致。
    else if(selfHealUntil && (int32_t)(selfHealUntil - now) > 0)
    {
      itIsTimeToWiFi = true;
      connectTime = now - CONNECT_TIME;
    }
    else
    {
      // R354/R356: 判断当前 WiFi.mode 是否已经匹配 activeNetMode。
      // 如果匹配 → 轻量重连：只 disconnect + begin，不杀模式、不重建 TCP 栈。
      // 如果不匹配（比如从 NET_OFF 第一次拉起）→ 完整 netInit。
      wifi_mode_t expectedMode = WIFI_STA;
      if(activeNetMode == NET_AP_ONLY) expectedMode = WIFI_AP;
      else if(activeNetMode == NET_AP_CONNECT) expectedMode = WIFI_AP_STA;
      const wifi_mode_t curMode = WiFi.getMode();
      const bool modeMatches = (curMode == expectedMode && curMode != WIFI_MODE_NULL);

      if(modeMatches)
      {
        // R647 审查修复：M18 —— 轻量重连漏了空表守卫：wifiNetworkCount==0 时
        // 下面无条件读 wifiNetworks[0]，拿空 SSID 去做无效关联 → Connecting 5s
        // → wifiTryNext → best=null → Retry → 全量扫描「空转扫描死循环」。
        // 照 netInit() 的同款守卫（一个都没存直接报失败）早退返回。
        if(wifiNetworkCount <= 0)
        {
          wifiConnectionFailed();
          return changed;
        }
        // 轻量重连：WiFi 硬件和模式都对，只是掉线了。
        // ESP-IDF WiFi 栈本来就 setAutoReconnect(true)，WiFi 掉线后自己会重连。
        // 这里手动 disconnect + begin 只是确保它没被某些异常状态（比如 ESP-IDF
        // 内部 association 卡死）卡住。
        // R689：不再写死 wifiNetworks[0]（那会永远优先槽位 1、把扫描选出的
        // 最强 AP 踢掉）。清掉 tried 后交给 wifiTryNext() 统一选网：
        //   ① 全球通 WIFI 页手动锁定的 SSID 优先（wifiManualIndex >= 0）；
        //   ② 否则按 RSSI 选已存网络里最强、且扫描记录有效的那个；
        //   ③ 全部没有有效扫描记录时 wifiTryNext() 会进 Retry，1 秒后由状态机
        //      自动 wifiStartScan() 重扫，再按最强连（不再盲连槽位 1）。
        sysLog("wifi", "轻量重连: mode=%d (netState=%d)",
               (int)curMode, (int)netState);
        // R539（换网 bug 修复）：netStarted 只在 netInit() 里赋值一次，断网后
        // 巡检触发的轻量重连从没重置它。结果下面 `now - netStarted >=
        // WIFI_TOTAL_TIMEOUT(30s)` 用的是开机时的陈旧值，重连刚发起就被判
        // "总超时" -> wifiConnectionFailed() -> Idle + disconnect，5s 后本该
        // 触发的 wifiTryNext()（切第 2/3/...个已存网络）永远轮不到。
        // 现场日志「轻量重连」与「连接失败」同一秒即此因。这里把总超时
        // 计时器一并重置，让连接状态机有完整 5s 窗口去遍历所有已存网络。
        netStarted = now;
        attemptStarted = now;
        WiFi.disconnect(false);
        for(int n = 0; n < wifiNetworkCount; ++n)
          wifiNetworks[n].tried = false;
        wifiTryNext();
        now = millis();
      }
      else
      {
        // 模式不匹配（WIFI_MODE_NULL / WIFI_AP 但要 STA / 等）——完整拉起
        sysLog("wifi", "完整重连: curMode=%d expected=%d activeMode=%d",
               (int)curMode, (int)expectedMode, (int)activeNetMode);
        netInit(activeNetMode);
        now = millis();
      }
    }
  }

  if(timeSynchronized.exchange(false))
  {
    // SNTP has already set system time. Only the main task touches receiver state.
    ntpHasTime = true;
    clockTimeSynchronized();
    changed = true;
    if(netState == NetState::Online && activeNetMode == NET_SYNC)
    {
      netStop();
      statusShow("时间已同步");
    }
  }

  // Accept a completed connection before checking its overall timeout.
  // Probe associations are handled separately and do not start network services.
  if(netState == NetState::Scanning || netState == NetState::Connecting || netState == NetState::Retry)
  {
    if(WiFi.status() == WL_CONNECTED)
    {
      wifiConnected(now);
      return true;
    }
    if(now - netStarted >= WIFI_TOTAL_TIMEOUT)
    {
      wifiConnectionFailed();
      return changed;
    }
  }

  switch(netState)
  {
    case NetState::Idle:
      break;

    case NetState::Scanning:
    {
      int count = WiFi.scanComplete();
      if(count != WIFI_SCAN_RUNNING)
      {
        for(int n = 0; n < wifiNetworkCount; ++n)   // R539: 只遍历实际存的网络
        {
          WiFiNetwork &network = wifiNetworks[n];
          network.rssi = INT32_MIN;
          network.channel = 0;
          network.tried = false;
          network.open = false;
          for(int i = 0; i < count; ++i)
            if(network.ssid.length() && WiFi.SSID(i) == network.ssid && WiFi.RSSI(i) > network.rssi)
              wifiRememberAP(network, i);
        }
        probeAP = probeNetwork = 0;
        wifiProbeNext();
      }
      break;
    }

    case NetState::Probing:
    {
      // Association is enough to identify an AP; do not wait for DHCP during probes.
      bool connected = WiFi.STA.connected();
      bool discoveryExpired = now - netStarted >= WIFI_DISCOVERY_TIMEOUT;
      if(connected || discoveryExpired || now - attemptStarted >= WIFI_ATTEMPT_TIMEOUT)
      {
        if(connected)
        {
          wifiRememberAP(wifiNetworks[probeNetwork], probeAP);
          ++probeAP;
          probeNetwork = 0;
        }
        else
          ++probeNetwork;
        WiFi.disconnect();
        wifiProbeNext();
      }
      break;
    }

    case NetState::Connecting:
      if(now - attemptStarted >= WIFI_ATTEMPT_TIMEOUT)
      {
        WiFi.disconnect();
        wifiTryNext();
      }
      break;

    case NetState::Retry:
      if(now - attemptStarted >= 1000) wifiStartScan();
      break;

    case NetState::Online:
      if(activeNetMode == NET_SYNC && now - attemptStarted >= NTP_TIMEOUT)
      {
        netStop();
        statusShow("NTP 对时失败");
      }
      break;
  }
  return changed;
}

//
// Get current connection status
// (-1 - not connected, 0 - disabled, 1 - connected, 2 - connected to network)
//
int8_t getWiFiStatus()
{
  wifi_mode_t mode = WiFi.getMode();

  switch(mode)
  {
    case WIFI_MODE_NULL:
      return(0);
    case WIFI_AP:
      return(WiFi.softAPgetStationNum()? 1 : -1);
    case WIFI_STA:
      return(WiFi.status()==WL_CONNECTED? 2 : -1);
    case WIFI_AP_STA:
      return((WiFi.status()==WL_CONNECTED)? 2 : WiFi.softAPgetStationNum()? 1 : -1);
    default:
      return(-1);
  }
}

char *getWiFiIPAddress()
{
  static char ip[16];
  return strcpy(ip, WiFi.status()==WL_CONNECTED ? WiFi.localIP().toString().c_str() : "");
}

//
// Stop WiFi hardware
//
void netStop()
{
  // Online owns the SNTP client, including while waiting for the first reply.
  if(netState == NetState::Online) esp_sntp_stop();
  netState = NetState::Idle;
  itIsTimeToWiFi = false;
  connectRequested.store(false);
  timeSynchronized.store(false);
  WiFi.setAutoReconnect(false);
  esp_wifi_scan_stop();
  tcpStop();
  MDNS.end();
  // Disabling WiFi stops both interfaces and any pending connection.
  WiFi.mode(WIFI_MODE_NULL);
  WiFi.scanDelete();
  statusShow(nullptr);
}

//
// Initialize WiFi network and services
//
void netInit(uint8_t netMode)
{
  // Always disable WiFi first
  netStop();
  // 任何显式的模式切换都结束两个临时看门狗（netTempConnect / netOpenAP 会在
  // 需要时重新置位），免得它们到点把用户刚选的模式、或正在下载的连接重启。
  staTempActive = false;
  apTempActive = false;
  wifiRegisterPowerLevelCallback();

  // "关" means off: no AP, no station, no web UI. The hotspot stays reachable
  // on demand via 设置 → Wi-Fi → 临时热点 (netOpenAP) and the first-boot provisioning
  // screen; entering 网络播放 switches the mode back automatically
  // (netAutoConnect). Forcing the AP here instead made the 关 selection a
  // no-op that answered with the "请连接热点" prompt.
  if(netMode == NET_OFF)
  {
    activeNetMode = NET_OFF;
    statusShow("Wi-Fi 已关闭", "需要时：设置 → Wi-Fi → 临时热点", 4000);
    return;
  }

  // Boot default: open the AP hotspot on every start (except the lean
  // connect-sync-discover 对时 mode) so the web UI is reachable without
  // navigating menus first. netTickTime() closes it again after the grace
  // period when no client connects. NET_OFF never gets here (early return).
  wifi_mode_t mode = WIFI_STA;
  if(netMode == NET_AP_ONLY) mode = WIFI_AP;
  else if(netMode == NET_AP_CONNECT) mode = WIFI_AP_STA;
  WiFi.mode(mode);
  // Modem power save sleeps the radio in bursts, which shows up as periodic
  // stream buffer underruns (stuttering) while internet radio plays.
  WiFi.setSleep(false);
  // 连接 (NET_CONNECT) is station only: no hotspot is opened, otherwise the
  // menu entry would behave exactly like AP+连接.
  if(netMode == NET_AP_ONLY || netMode == NET_AP_CONNECT)
  {
    wifiInitAP();
    apGraceStart = millis();
    apClosed = false;
    apClientSeen = false;
  }
  else
  {
    // No hotspot in this mode: drop any pending grace-period bookkeeping so
    // netTickTime() cannot report "热点已关闭" for an AP that never ran.
    apGraceStart = 0;
    apClosed = false;
    apClientSeen = false;
  }

  activeNetMode = netMode;

  // Load saved station credentials and scan preferences.
  prefs.begin("network", true, STORAGE_PARTITION);
  wifiScanHidden = prefs.getBool("wifiscanhidden", false);
  // R350: netInit 不再每次重置 wifiAutoEnabled。这个值只在开机时（首次 netInit，
  // wifiAutoProbed=false）从 prefs 读一次，之后由 PM_WIFI 开关单独控制。
  // 如果这里每次都从 prefs 读，用户一旦 PM_WIFI 选过关（prefs 写了 wifiAuto=0），
  // 之后通过设置→Wi-Fi 选"连接"（不是 PM_WIFI）拉网时，netInit 会把 wifiAutoEnabled
  // 又设回 false——WiFi 连上了但巡检永远不开，掉了没人拉。
  if(!wifiAutoProbed)
  {
    wifiAutoEnabled = prefs.getUChar("wifiAuto", 1) != 0;   // 默认开
    wifiAutoProbed = true;
  }
  // R539: 逐个槽位读取，把有 SSID 的紧凑排列到数组前段，wifiNetworkCount
  // 记录真实个数。这样后面所有遍历（扫描/探测/切换）都只走 0..count-1，
  // 用户存 3 个就测 3 个、存 9 个就测 9 个（上限 9）。
  wifiNetworkCount = 0;
  for(int i = 0; i < MAX_WIFI_NETWORKS; ++i)
  {
    char key[16];
    snprintf(key, sizeof(key), "wifissid%d", i + 1);
    String ssid = prefs.getString(key, "");
    snprintf(key, sizeof(key), "wifipass%d", i + 1);
    String pass = prefs.getString(key, "");
    if(!ssid.length()) continue;                 // 空槽跳过，不留洞
    wifiNetworks[wifiNetworkCount].ssid      = ssid;
    wifiNetworks[wifiNetworkCount].password  = pass;
    wifiNetworks[wifiNetworkCount].rssi      = INT32_MIN;
    wifiNetworks[wifiNetworkCount].channel   = 0;
    wifiNetworks[wifiNetworkCount].bssid[0]  = 0;
    wifiNetworks[wifiNetworkCount].tried     = false;
    wifiNetworks[wifiNetworkCount].open      = false;
    ++wifiNetworkCount;
  }
  prefs.end();

  if(netMode != NET_SYNC)
  {
    webInit();
    if(!mdnsStarted)
    {
      MDNS.begin("atsmini");
      MDNS.addService("http", "tcp", 80);
      mdnsStarted = true;
    }
  }

  if(netMode > NET_AP_ONLY)
  {
    if(wifiNetworkCount <= 0)   // R539: 一个都没存，无需扫描直接报失败
    {
      wifiConnectionFailed();
      return;
    }
    netStarted = millis();
    statusShow("正在连接 Wi-Fi 网络...", nullptr, 0);
    wifiStartScan();
  }
  else
    statusShow("请连接热点 " RECEIVER_NAME, "IP : 10.1.1.1 或 atsmini.local");
}

bool ntpIsAvailable()
{
  return ntpHasTime;
}

static void wifiRegisterPowerLevelCallback()
{
  static bool registered = false;

  if(registered) return;

  WiFi.onEvent(wifiPowerLevelOnEvent, ARDUINO_EVENT_WIFI_AP_START);
  WiFi.onEvent(wifiPowerLevelOnEvent, ARDUINO_EVENT_WIFI_STA_START);
  // R638: 追加 STA 掉线/重连事件监听，仅打诊断日志，不改任何 WiFi 行为。
  WiFi.onEvent(wifiLinkOnEvent, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
  WiFi.onEvent(wifiLinkOnEvent, ARDUINO_EVENT_WIFI_STA_CONNECTED);
  registered = true;
}

static void wifiPowerLevelOnEvent(WiFiEvent_t event)
{
  (void)event;
  WiFi.setTxPower(WIFI_POWER_LEVEL);
}

// R638: WiFi 链路掉线/重连只读探针。固件此前只监听 AP_START/STA_START，
// 从不记录 STA 掉线与自动重连，导致「大数据时 WiFi 像重启」抓不到证据。
// 本回调只写日志（reason 码可判断是 beacon 丢失/认证失败/主动断开），
// 不调用任何 WiFi API、不重连、不碰钩子、不改功率，纯观测。
static void wifiLinkOnEvent(arduino_event_id_t event, arduino_event_info_t info)
{
  if (event == ARDUINO_EVENT_WIFI_STA_DISCONNECTED) {
    // R704: 只记窗口截止时刻，不调用任何 WiFi API（保持纯观测性质）。
    // 只在「新一轮掉线」开窗一次；窗口内若再收到掉线事件不续期，
    // 否则风暴里的 201 事件会把窗口无限后延、永远轮不到换网。
    // 连上(STA_CONNECTED)时清 0，下一轮掉线可重新开窗。
    if(!selfHealUntil)
    {
      if(s_wifiEverConnected)
      {
        selfHealUntil = millis() + WIFI_SELF_HEAL_MS;
        sysLog("wifi", "R704 自恢复观察 %dms 内不主动换网", WIFI_SELF_HEAL_MS);
      }
      else
      {
        // g58：启动首连失败不吃 R704 的 8s 干等——从未连上过就没有
        // 「好连接可被打断」（N-01 场景），也没有运行中掉线的风暴场景。
        // 只开 1.5s 短窗给 IDF 栈喘匀，然后原有重连链（R689 状态机 +
        // wifiTryNext 按 RSSI 选网）快速接管。实测启动首连 201/36 失败
        // 后要 ~10s 才绿（阿龙报「进入网络播放变绿太慢」），改后预计
        // 3-5s。运行中掉线的 8s 防风暴窗原样保留。
        selfHealUntil = millis() + 1500;
        sysLog("wifi", "g58 首连短观察窗 1500ms（R704 8s 只管运行中掉线）");
      }
    }
    sysLog("wifi", "R638 STA掉线 reason=%d",
           (int)info.wifi_sta_disconnected.reason);
  } else if (event == ARDUINO_EVENT_WIFI_STA_CONNECTED) {
    selfHealUntil = 0;   // R704: 已连回，窗口提前结束
    s_wifiEverConnected = true;   // g58: 从此掉线才算「运行中掉线」
    sysLog("wifi", "R638 STA重连成功");
  }
}

//
// Initialize WiFi access point (AP)
//
static void wifiInitAP()
{
  // These are our own access point (AP) addresses
  IPAddress ip(10, 1, 1, 1);
  IPAddress gateway(10, 1, 1, 1);
  IPAddress subnet(255, 255, 255, 0);

  // Start as access point (AP)
  WiFi.softAP(apSSID, apPWD, apChannel, apHideMe, apClients);
  WiFi.softAPConfig(ip, gateway, subnet);
}

//
// Open the AP hotspot on demand: on the first-boot provisioning screen and
// from the 设置 → Wi-Fi → 临时热点 menu entry (which doubles as the manual reopen
// after the 60 s no-client watchdog closed it). Repeated calls are safe and
// just restart the grace period.
//
void netOpenAP()
{
  // 临时热点和临时连接不能同时挂看门狗：开热点就放弃临时连接。
  staTempActive = false;

  wifi_mode_t mode = WiFi.getMode();
  if(mode == WIFI_MODE_NULL) WiFi.mode(WIFI_AP);
  else if(mode == WIFI_STA) WiFi.mode(WIFI_AP_STA);

  wifiInitAP();

  // 临时热点：由 90 秒看门狗接管（无连接或断开 90 秒后恢复原 Wi-Fi 设置），
  // 不再走开机用的 60 秒 grace 逻辑。
  apGraceStart = 0;
  apClosed = false;
  apClientSeen = false;
  apTempActive = true;
  apTempStart = millis();
  apTempSeen = 0;
  apTempRestoreMode = wifiModeIdx;

  webInit();
  if(!mdnsStarted)
  {
    MDNS.begin("atsmini");
    MDNS.addService("http", "tcp", 80);
    mdnsStarted = true;
  }
}

//
// 临时连接：用保存的账号立即连一次 STA，不写 wifiModeIdx。90 秒还没有数据
// 连接就由 netTickTime() 的看门狗恢复原来的模式；连上以后就留着用。
//
void netTempConnect()
{
  // 已经在网：不要再重连一次，调用方（载入 EiBi）可以直接用这个连接。
  if(WiFi.status() == WL_CONNECTED)
  {
    statusShow("Wi-Fi 已连接",
               ("IP : " + WiFi.localIP().toString() + " 或 atsmini.local").c_str(),
               4000);
    return;
  }

  // netInit() 会关掉 AP，先把临时热点的看门狗停掉。
  apTempActive = false;

  staTempRestoreMode = wifiModeIdx;
  netInit(NET_CONNECT);      // 站模式，用保存的账号；内部先清 staTempActive
  staTempActive = true;
  staTempLinked = false;
  staTempDownAt = 0;
  staTempStart = millis();
  statusShow("临时连接", "90 秒连不上就恢复原 Wi-Fi 设置", 5000);
}

bool netTempConnectActive()
{
  return(staTempActive);
}

// 临时热点或临时连接会话还在进行：期间禁止熄屏，因为轻睡 / CPU 休眠会
// netStop()，屏幕一黑连接就断了。
bool netTempActive()
{
  return(apTempActive || staTempActive);
}

// 结束临时连接会话并恢复原来的 Wi-Fi 模式（只用运行时变量，不写配置）。
static bool netTempStaEnd(const char *reason)
{
  if(!staTempActive) return(false);

  staTempActive = false;
  staTempLinked = false;
  staTempDownAt = 0;
  wifiModeIdx = staTempRestoreMode;
  if(wifiModeIdx == NET_OFF)
    netStop();
  else
    netInit(wifiModeIdx);
  statusShow("临时连接已结束", reason, 5000);
  return(true);
}

//
// Entering 网络播放: streaming needs an internet connection, so the stack is
// raised here. This is a temporary borrow: the receiver's Wi-Fi setting
// (wifiModeIdx) is left untouched and restored by netPlayRestoreRadioWifi()
// when 网络播放 is left.
//
void netAutoConnect()
{
  const wifi_mode_t m = WiFi.getMode();
  if(m == WIFI_MODE_NULL || m == WIFI_MODE_AP)
  {
    // No station interface yet (Wi-Fi was 关 or AP only): bring up STA without
    // writing NET_CONNECT into the radio's settings.
    netInit(NET_CONNECT);
    return;
  }
  if(WiFi.status() != WL_CONNECTED) netRequestConnect();
}

//
// Connect to a WiFi network
//
static void wifiStartScan()
{
  netState = NetState::Scanning;
  WiFi.scanNetworks(true, wifiScanHidden);
}

static void wifiRememberAP(WiFiNetwork &network, int index)
{
  network.rssi = WiFi.RSSI(index);
  network.channel = WiFi.channel(index);
  network.open = WiFi.encryptionType(index) == WIFI_AUTH_OPEN;
  memcpy(network.bssid, WiFi.BSSID(index), sizeof(network.bssid));
}

static void wifiProbeNext()
{
  int count = WiFi.scanComplete();
  while(wifiScanHidden && probeAP < count && millis() - netStarted < WIFI_DISCOVERY_TIMEOUT)
  {
    if(!WiFi.SSID(probeAP).length())
    {
      while(probeNetwork < wifiNetworkCount)   // R539: 只遍历实际存的网络
      {
        auto &network = wifiNetworks[probeNetwork];
        if(!network.ssid.length() || WiFi.RSSI(probeAP) <= network.rssi)
        {
          ++probeNetwork;
          continue;
        }
        // A successful association identifies this anonymous BSSID before ranking it.
        netState = NetState::Probing;
        attemptStarted = millis();
        const char *password = WiFi.encryptionType(probeAP) == WIFI_AUTH_OPEN || !network.password.length() ?
          nullptr : network.password.c_str();
        WiFi.begin(network.ssid.c_str(), password, WiFi.channel(probeAP), WiFi.BSSID(probeAP));
        return;
      }
    }
    ++probeAP;
    probeNetwork = 0;
  }
  WiFi.scanDelete();
  wifiTryNext();
}

static void wifiTryNext()
{
  // R630: 手动锁定期间只重连用户指定的那个 WiFi，不按信号强度切换到别的。
  // 这样从全球通 WIFI 页选中某个 SSID 后，即使它信号不是最强也不会被抢走。
  if(wifiManualIndex >= 0 && wifiManualIndex < wifiNetworkCount &&
     wifiNetworks[wifiManualIndex].ssid.length())
  {
    WiFiNetwork &manual = wifiNetworks[wifiManualIndex];
    netStarted = millis();
    attemptStarted = millis();
    netState = NetState::Connecting;
    const char *password = manual.open || !manual.password.length() ? nullptr : manual.password.c_str();
    sysLog("wifi", "手动锁定重连: %s", manual.ssid.c_str());
    // R632: 同 netWifiConnectIndex，重试也不带可能过期的 channel/bssid。
    WiFi.begin(manual.ssid.c_str(), password);
    return;
  }

  WiFiNetwork *best = nullptr;
  for(int n = 0; n < wifiNetworkCount; ++n)   // R539: 只遍历实际存的网络
  {
    WiFiNetwork &network = wifiNetworks[n];
    if(network.ssid.length() && !network.tried && network.channel &&
       (!best || network.rssi > best->rssi))
      best = &network;
  }

  if(!best)
  {
    netState = NetState::Retry;
    attemptStarted = millis();
    return;
  }

  best->tried = true;
  // R539: 每换一个网络就重置总超时计时器。否则存了 N 个网络、每个给 5s
  // 探测，N>6 时会在第 30s 被 WIFI_TOTAL_TIMEOUT 判失败，轮不到后面的网络。
  // 重置后每个新网络都有完整的 5s 尝试窗口，"存几个轮流测几个"才成立。
  netStarted = millis();
  attemptStarted = millis();
  netState = NetState::Connecting;
  const char *password = best->open || !best->password.length() ? nullptr : best->password.c_str();
  sysLog("wifi", "换网尝试: %s (共%d个已存, RSSI %d)",
         best->ssid.c_str(), wifiNetworkCount, (int)best->rssi);
  WiFi.begin(best->ssid.c_str(), password, best->channel, best->bssid);
}

// R483 (DNS 污染 P0)：设置 FALLBACK 可信 DNS。
// 依据乐鑫官方文档 esp_netif_set_dns_info()：ESP-IDF 有 MAIN/BACKUP/FALLBACK
// 三档 DNS；DHCP 开启时 MAIN/BACKUP 会被路由器下发的 DNS 覆盖，而 FALLBACK
// 不会被 DHCP 覆盖，专门留给 API 设置。这里设为阿里公共 DNS 223.5.5.5：
// 主 DNS 不响应/超时时 lwIP 会回退到它，让白名单域名判定尽量拿到可信结果。
// 边界：若主 DNS 直接返回假 IP（抢答/缓存投毒），lwIP 采信首答，FALLBACK
// 帮不上——那一层靠 W1（DNS 失败回退域名启发式）+ 三段式自纠正兜底。
static void netSetFallbackDns()
{
  esp_netif_t *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
  if(!sta) return;
  esp_netif_dns_info_t dns = {};
  dns.ip.type = IPADDR_TYPE_V4;
  // R750：lwIP 的 ip4.addr 按网络序存储；IPAddress 的 uint32 强转在小端
  // ESP32 上是字节原样解释（IPAddress(223,5,5,5)→0x050505DF），lwIP 会读成
  // 5.5.5.223——FALLBACK 静默失效。显式拼网络序（223 落最高字节）。
  dns.ip.u_addr.ip4.addr = ((uint32_t)223 << 24) | ((uint32_t)5 << 16) |
                           ((uint32_t)5 << 8) | (uint32_t)5;
  esp_err_t err = esp_netif_set_dns_info(sta, ESP_NETIF_DNS_FALLBACK, &dns);
  sysLog("wifi", "FALLBACK DNS 223.5.5.5 %s (err=%d)",
         err == ESP_OK ? "已设" : "设置失败", (int)err);
}

static void wifiConnected(uint32_t now)
{
  WiFi.scanDelete();
  WiFi.setAutoReconnect(true);
  timeSynchronized.store(false);
  esp_sntp_set_time_sync_notification_cb([](struct timeval *) {
    timeSynchronized.store(true);
  });
  esp_sntp_set_sync_interval(4 * 60 * 60 * 1000);
  configTime(0, 0, "atsmini.pool.ntp.org");
  attemptStarted = now;
  netState = NetState::Online;
  netSetFallbackDns();   // R483: 设 FALLBACK 可信 DNS，DHCP 不会覆盖这一档
  // R633: 记录协商 PHY / AP 能力 / 信道带宽，定位“同板别人 200~300K、本板 76K”
  // 是否卡在 11b/11g（76KB/s≈802.11b 1Mbps 的 TCP 上限）。只打日志，不改 PHY。
  {
    wifi_ap_record_t ap;
    if(esp_wifi_sta_get_ap_info(&ap) == ESP_OK)
    {
      wifi_phy_mode_t pm = WIFI_PHY_MODE_11B;
      esp_wifi_sta_get_negotiated_phymode(&pm);
      sysLog("wifi", "PHY=%d 11b=%d 11g=%d 11n=%d ch=%d sec=%d rssi=%d",
             (int)pm, ap.phy_11b, ap.phy_11g, ap.phy_11n, ap.primary, ap.second, ap.rssi);
    }
  }
  if(activeNetMode == NET_SYNC)
    statusShow("正在同步时间...", nullptr, 0);
  else
    statusShow(("Connected to WiFi network (" + WiFi.SSID() + ")").c_str(),
               ("IP : " + WiFi.localIP().toString() + " 或 atsmini.local").c_str());
}

static void wifiConnectionFailed()
{
  sysLog("wifi", "连接失败（%d 个已存网络）", wifiNetworkCount);   // R539
  if(activeNetMode == NET_SYNC)
    netStop();
  else
  {
    netState = NetState::Idle;
    esp_wifi_scan_stop();
    WiFi.disconnect();
    WiFi.scanDelete();
  }
  if(activeNetMode == NET_AP_CONNECT)
    statusShow("未连接 Wi-Fi", "请连接热点 " RECEIVER_NAME " (10.1.1.1)");
  else
    statusShow("未连接 Wi-Fi");
}
