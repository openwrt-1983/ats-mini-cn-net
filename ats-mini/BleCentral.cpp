// R647 审查修复（B5）：core 3.3.12 自带 BLE 库（NimBLE 路径）的
// connectTimeout(device, ms) 实际不使用传入的毫秒数（上游移植缺陷：NimBLE 版
// connect 仍按私有 m_connectTimeout=30s 等待），也没有公共 setConnectTimeout。
// 沿用 BleHidCentral.cpp 处理同库缺陷的 confined hack，直写该私有字段把建链等待
// 压到 10 秒。宏窗口内只包含这一个头文件，勿再往里加 include。
#define private public
#include <BLEClient.h>
#undef private
#include "BleCentral.h"

BleCentral* BleCentral::activeScanner = nullptr;
static constexpr uint32_t BLE_DISCONNECT_WAIT_MS = 500;
// R647 审查修复（B5）：HID 建链同步等待上限（ms），见 connectToPeer。
static constexpr uint32_t BLE_CONNECT_TIMEOUT_MS = 10000;

// R647 审查修复（B2）：state_/peer_/peerName_ 被 NimBLE host 任务（onResult 的
// new+String 赋值、handleScanComplete、onDisconnect→recoverFromDisconnect→
// clearPeer 的 delete）与主任务（loop/end/beginScan/connectToPeer）并发读写，
// 曾有 String 堆赋值与 delete 交错、主任务解引用已释放 peer_ 的窗口。照同族
// BleHidCentral.cpp 的 R523/R528 范式加 file-static portMUX 临界区包住这些字段
// 的读写；临界区内只做简单赋值（String 短赋值/delete 可接受），不做耗时操作。
static portMUX_TYPE s_centralMux = portMUX_INITIALIZER_UNLOCKED;

#ifndef BLE_POWER_LEVEL
#define BLE_POWER_LEVEL ESP_PWR_LVL_N0
#endif

static void configureBleCentralPower()
{
  BLEDevice::setPower(BLE_POWER_LEVEL);
}

BleCentral::~BleCentral()
{
  clearPeer();
}

void BleCentral::begin(const char* deviceName)
{
  // R647 审查修复（B2）：state_ 的读写都进临界区（下同，段内只有简单赋值）。
  taskENTER_CRITICAL(&s_centralMux);
  State state = state_;
  taskEXIT_CRITICAL(&s_centralMux);
  if (state != State::Idle) return;

  BLEDevice::init(deviceName);
  configureBleCentralPower();
  configureSecurity();
  clearPeer();
  scanAttempts = 0;
  taskENTER_CRITICAL(&s_centralMux);
  state_ = State::Started;
  taskEXIT_CRITICAL(&s_centralMux);
  enterScanning();
}

void BleCentral::end()
{
  // R647 审查修复（B2）：state_ 读快照进临界区。
  taskENTER_CRITICAL(&s_centralMux);
  State state = state_;
  taskEXIT_CRITICAL(&s_centralMux);
  if (state == State::Idle) return;
  enterIdle();
}

void BleCentral::loop()
{
  // R647 审查修复（B2）：先在临界区读 state_ 快照再分派；PendingConnect 的占位、
  // 连接返回后的复核与迁移各成一段临界区，段间可被 host 回调插入。
  taskENTER_CRITICAL(&s_centralMux);
  State state = state_;
  taskEXIT_CRITICAL(&s_centralMux);

  switch (state)
  {
    case State::PendingScan:
      enterScanning(scanDuration);
      return;

    case State::PendingConnect:
    {
      taskENTER_CRITICAL(&s_centralMux);
      bool reserved = (state_ == State::PendingConnect);
      if (reserved)
        state_ = State::Connecting;
      taskEXIT_CRITICAL(&s_centralMux);
      if (!reserved) return;

      ConnectResult result = connectToPeer();

      // R647 审查修复（B2）：连接等待期间 host 任务可能经 onDisconnect 改掉状态，
      // 复核仍在 Connecting 才迁移（对应原来的 state_ != Connecting 检查）。
      taskENTER_CRITICAL(&s_centralMux);
      bool stillConnecting = (state_ == State::Connecting);
      if (stillConnecting && result == ConnectResult::Connected)
        state_ = State::Connected;
      if (stillConnecting && result == ConnectResult::WaitForDisconnect)
        state_ = State::Disconnecting;
      taskEXIT_CRITICAL(&s_centralMux);

      if (!stillConnecting)
        return;

      if (result == ConnectResult::RetryScan)
      {
        clearPeer();
        onConnectFailed();
        taskENTER_CRITICAL(&s_centralMux);
        if (state_ == State::Connecting)
          state_ = State::PendingScan;
        taskEXIT_CRITICAL(&s_centralMux);
      }
      else if (result == ConnectResult::WaitForDisconnect)
        onConnectFailed();
      return;
    }

    case State::Idle:
    case State::Started:
    case State::Disconnecting:
    case State::Scanning:
    case State::Stopping:
    case State::Connecting:
    case State::Connected:
      return;
  }
}

bool BleCentral::isStarted() const
{
  // R647 审查修复（B2）：只读接口也进临界区取快照（Web 任务会调 getBleStatus）。
  taskENTER_CRITICAL(&s_centralMux);
  bool started = (state_ != State::Idle);
  taskEXIT_CRITICAL(&s_centralMux);
  return started;
}

bool BleCentral::isConnected() const
{
  taskENTER_CRITICAL(&s_centralMux);
  bool connected = (state_ == State::Connected);
  taskEXIT_CRITICAL(&s_centralMux);
  return connected && client_ && client_->isConnected();
}

bool BleCentral::isConnectPending() const
{
  taskENTER_CRITICAL(&s_centralMux);
  bool pending = (state_ == State::PendingConnect);
  taskEXIT_CRITICAL(&s_centralMux);
  return pending;
}

const char* BleCentral::peerName() const
{
  // R647 审查修复（B2）：锁内取指针，避免与 host 任务的 peerName_ 赋值/清空并发
  // 读到中间态；调用方随即拷贝文本，锁外的短暂撕裂读属可接受的文本级风险。
  taskENTER_CRITICAL(&s_centralMux);
  const char* name = peerName_.length() ? peerName_.c_str() : nullptr;
  taskEXIT_CRITICAL(&s_centralMux);
  return name;
}

BLEClient* BleCentral::client() const
{
  return client_;
}

bool BleCentral::beginScan(uint32_t seconds)
{
  // R647 审查修复（B2）：state_ 读快照进临界区。
  taskENTER_CRITICAL(&s_centralMux);
  State state = state_;
  taskEXIT_CRITICAL(&s_centralMux);
  if (state == State::Idle || state == State::Stopping) return false;
  if (isConnected()) return false;
  if (MAX_SCAN_ATTEMPTS && scanAttempts >= MAX_SCAN_ATTEMPTS) return false;
  if (!BLEDevice::getInitialized()) return false;

  BLEScan* scan = BLEDevice::getScan();
  if (scan == nullptr) return false;
  scan->setAdvertisedDeviceCallbacks(this);
  configureScan(*scan);
  scanDuration = seconds;
  ++scanAttempts;
  onScanStart();
  activeScanner = this;

  if (!scan->start(seconds, scanCompleteCallback, false))
  {
    if (activeScanner == this)
      activeScanner = nullptr;
    return false;
  }
  return true;
}

void BleCentral::stopScan()
{
  if (!BLEDevice::getInitialized()) return;

  BLEScan* scan = BLEDevice::getScan();
  if (scan == nullptr) return;
  scan->stop();
  if (activeScanner == this)
    activeScanner = nullptr;
}

void BleCentral::onDisconnect(BLEClient* client)
{
  // R647 审查修复（B2）：host 任务上下文，state_ 读快照进临界区。
  taskENTER_CRITICAL(&s_centralMux);
  State state = state_;
  taskEXIT_CRITICAL(&s_centralMux);
  if (state == State::Connected || state == State::Connecting || state == State::Disconnecting)
    recoverFromDisconnect();
  (void)client;
}

void BleCentral::onResult(BLEAdvertisedDevice advertisedDevice)
{
  if (!acceptsAdvertisement(advertisedDevice)) return;

  // R647 审查修复（B2）：候选对象与名字在锁外构造完，再进临界区提交，临界区内
  // 只剩状态复核、指针写入和短字符串赋值，防止与主任务 clearPeer 的 delete 交错
  // 破坏堆（原 state_!=Scanning / peer_!=nullptr 两道检查也一并原子化）。
  BLEAdvertisedDevice* candidate = new BLEAdvertisedDevice(advertisedDevice);
  String candidateName = candidate->haveName() ? candidate->getName() : "";

  taskENTER_CRITICAL(&s_centralMux);
  bool accept = (state_ == State::Scanning) && (peer_ == nullptr);
  if (accept)
  {
    peer_ = candidate;
    peerName_ = candidateName;
  }
  taskEXIT_CRITICAL(&s_centralMux);

  if (!accept)
  {
    delete candidate;
    return;
  }
  stopScan();
}

BleCentral::ConnectResult BleCentral::connectToPeer()
{
  // R647 审查修复（B2）：在临界区内取 peer 的地址快照后再连接；阻塞等待期间
  // host 任务的 onDisconnect→clearPeer 即使释放 peer_ 也不再解引用共享指针。
  BLEAddress peerAddress;
  uint8_t peerAddressType = 0;
  taskENTER_CRITICAL(&s_centralMux);
  bool havePeer = (peer_ != nullptr);
  if (havePeer)
  {
    peerAddress = peer_->getAddress();
    peerAddressType = peer_->getAddressType();
  }
  taskEXIT_CRITICAL(&s_centralMux);
  if (!havePeer) return ConnectResult::RetryScan;

  if (client_ == nullptr)
  {
    client_ = BLEDevice::createClient();
    if (client_ == nullptr)
      return ConnectResult::RetryScan;
  }
  client_->setClientCallbacks(this);

  // R647 审查修复（B5）：见文件头说明——本 core 的 connectTimeout(device, ms) 在
  // NimBLE 路径忽略毫秒参数，直写私有 m_connectTimeout 把同步建链等待压到 10 秒，
  // 对端失联时主循环最坏冻结从 ~30 秒/次降到 ~11 秒/次（BleMode 的连接提示保持不变）。
  client_->m_connectTimeout = BLE_CONNECT_TIMEOUT_MS;

  configureClient();
  if (!client_->connect(peerAddress, peerAddressType))
    return (client_->getConnId() != ESP_GATT_IF_NONE) ? ConnectResult::WaitForDisconnect : ConnectResult::RetryScan;

  // Rebuild the remote tree on each connection so cached services,
  // characteristics, and descriptors do not leak across peers.
  client_->getServices();
  scanAttempts = 0;

  if (!setupConnectedPeer())
  {
    if (client_->disconnect() != 0 && !client_->isConnected())
      return ConnectResult::RetryScan;
    return ConnectResult::WaitForDisconnect;
  }

  return ConnectResult::Connected;
}

void BleCentral::scanCompleteCallback(BLEScanResults results)
{
  if (activeScanner != nullptr)
    activeScanner->handleScanComplete(results);
}

void BleCentral::handleScanComplete(BLEScanResults& results)
{
  if (activeScanner == this)
    activeScanner = nullptr;
  (void)results;

  // R647 审查修复（B2）：host 任务上下文——Scanning 复核、peer_ 判空与
  // PendingConnect/PendingScan 迁移一次进临界区。
  taskENTER_CRITICAL(&s_centralMux);
  if (state_ == State::Scanning)
    state_ = (peer_ != nullptr) ? State::PendingConnect : State::PendingScan;
  taskEXIT_CRITICAL(&s_centralMux);
}

void BleCentral::enterIdle()
{
  // R647 审查修复（B2）：两处状态写入进临界区；停扫/断开/清 peer 等耗时操作在锁外。
  taskENTER_CRITICAL(&s_centralMux);
  state_ = State::Stopping;
  taskEXIT_CRITICAL(&s_centralMux);
  stopScan();
  disconnectClient(true);
  resetConnectedPeerState();
  clearPeer();
  scanAttempts = 0;
  taskENTER_CRITICAL(&s_centralMux);
  state_ = State::Idle;
  taskEXIT_CRITICAL(&s_centralMux);
}

void BleCentral::enterScanning(uint32_t seconds)
{
  // R647 审查修复（B2）：复核与置 Scanning 进临界区；beginScan 的重量操作在锁外，
  // 失败回写时复核仍在 Scanning（等待期间可能已被 host 回调改掉）。
  taskENTER_CRITICAL(&s_centralMux);
  bool proceed = (state_ != State::Idle) && (state_ != State::Stopping);
  if (proceed)
    state_ = State::Scanning;
  taskEXIT_CRITICAL(&s_centralMux);
  if (!proceed) return;

  if (!beginScan(seconds))
  {
    taskENTER_CRITICAL(&s_centralMux);
    if (state_ == State::Scanning)
      state_ = State::Started;
    taskEXIT_CRITICAL(&s_centralMux);
  }
}

void BleCentral::recoverFromDisconnect()
{
  resetConnectedPeerState();
  clearPeer();
  scanAttempts = 0;

  // R647 审查修复（B2）：host 任务上下文——复核与 PendingScan 迁移进临界区。
  taskENTER_CRITICAL(&s_centralMux);
  bool restart = (state_ != State::Stopping) && (state_ != State::Idle);
  if (restart)
    state_ = State::PendingScan;
  taskEXIT_CRITICAL(&s_centralMux);
}

void BleCentral::clearPeer()
{
  // R647 审查修复（B2）：delete 与清空进临界区，与 host 任务 onResult 的提交互斥
  // （free 的堆锁是叶子锁，无反向持锁路径，耗时微秒级）。
  taskENTER_CRITICAL(&s_centralMux);
  delete peer_;
  peer_ = nullptr;
  peerName_ = "";
  taskEXIT_CRITICAL(&s_centralMux);
}

void BleCentral::disconnectClient(bool wait)
{
  if (client_ == nullptr) return;

  if (wait && client_->isConnected())
  {
    client_->disconnect();
    uint32_t disconnectStart = millis();
    while (client_->isConnected() && ((uint32_t)(millis() - disconnectStart) < BLE_DISCONNECT_WAIT_MS))
      delay(10);
  }
}
