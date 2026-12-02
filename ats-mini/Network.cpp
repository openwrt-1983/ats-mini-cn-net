#include "Common.h"
#include "Storage.h"
#include "Utils.h"
#include "Menu.h"
#include "TcpMode.h"
#include "Web.h"
#include "SysLog.h"

#include <atomic>
#include <WiFi.h>
#include <esp_sntp.h>
#include <esp_wifi.h>
#include <ESPmDNS.h>

#define CONNECT_TIME  3000  // Time of inactivity to start connecting WiFi
#define WIFI_TOTAL_TIMEOUT  30000
#define WIFI_ATTEMPT_TIMEOUT  5000
#define WIFI_DISCOVERY_TIMEOUT  15000 // Leave time to connect after probing hidden APs
#define NTP_TIMEOUT  45000 // Allow startup delay and fallback to the third server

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

// Keep the strongest identified AP for each of the three saved networks.
struct WiFiNetwork
{
  String ssid, password;
  int32_t rssi;
  int32_t channel;
  uint8_t bssid[6];
  bool tried;
  bool open;
};
static WiFiNetwork wifiNetworks[3];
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

  if(connectRequested.exchange(false))
  {
    connectTime = now;
    itIsTimeToWiFi = true;
  }
  if(itIsTimeToWiFi && now - connectTime > CONNECT_TIME)
  {
    netInit(wifiModeIdx);
    now = millis();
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
        for(auto &network : wifiNetworks)
        {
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
  for(int i = 0; i < 3; ++i)
  {
    char key[16];
    snprintf(key, sizeof(key), "wifissid%d", i + 1);
    wifiNetworks[i].ssid = prefs.getString(key, "");
    snprintf(key, sizeof(key), "wifipass%d", i + 1);
    wifiNetworks[i].password = prefs.getString(key, "");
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
    if(!wifiNetworks[0].ssid.length() && !wifiNetworks[1].ssid.length() && !wifiNetworks[2].ssid.length())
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
  registered = true;
}

static void wifiPowerLevelOnEvent(WiFiEvent_t event)
{
  (void)event;
  WiFi.setTxPower(WIFI_POWER_LEVEL);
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
      while(probeNetwork < ITEM_COUNT(wifiNetworks))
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
  WiFiNetwork *best = nullptr;
  for(auto &network : wifiNetworks)
    if(network.ssid.length() && !network.tried && network.channel &&
       (!best || network.rssi > best->rssi))
      best = &network;

  if(!best)
  {
    netState = NetState::Retry;
    attemptStarted = millis();
    return;
  }

  best->tried = true;
  attemptStarted = millis();
  netState = NetState::Connecting;
  const char *password = best->open || !best->password.length() ? nullptr : best->password.c_str();
  WiFi.begin(best->ssid.c_str(), password, best->channel, best->bssid);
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
  if(activeNetMode == NET_SYNC)
    statusShow("正在同步时间...", nullptr, 0);
  else
    statusShow(("Connected to WiFi network (" + WiFi.SSID() + ")").c_str(),
               ("IP : " + WiFi.localIP().toString() + " 或 atsmini.local").c_str());
}

static void wifiConnectionFailed()
{
  sysLog("wifi", "连接失败（%d 个已存网络）",
         (wifiNetworks[0].ssid.length() ? 1 : 0) +
         (wifiNetworks[1].ssid.length() ? 1 : 0) +
         (wifiNetworks[2].ssid.length() ? 1 : 0));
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
