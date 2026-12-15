#include "Common.h"
#include "Draw.h"
#include "Menu.h"
#include "Ota.h"
#include "Utils.h"
#include "BleMode.h"   // R647 审查修复（B1）：OTA 入口先停 BLE（bleStop）
#include "SysLog.h"    // R647 审查修复（B1/B8）：sysLog 记录

#include <atomic>
#include <memory>
#include <HTTPClient.h>
#include <NetworkClientSecure.h>
#include <Update.h>
#include <WiFi.h>
#include <esp_app_desc.h>
#include <esp_app_format.h>

#define OTA_HTTP_TIMEOUT_SECONDS 15
// R647 审查修复（B8）：浏览器上传成功后等客户端断开触发重启的兜底时限（ms）。
static constexpr uint32_t OTA_COMPLETE_REBOOT_TIMEOUT_MS = 3000;

enum OtaVariant : uint8_t { OTA_OSPI = 1, OTA_QSPI = 2, OTA_LILYGO = 3 };
static const char *const otaVariantNames[] = {"", "ospi", "qspi", "lilygo-t-embed"};

struct OtaMetadata
{
  uint32_t magic;
  uint16_t version;
  uint8_t format;
  uint8_t generation;
  uint8_t variant;
  uint8_t reserved[3];
};

static constexpr uint32_t OTA_METADATA_MAGIC = 0x4D535441; // "ATSM" in the image
static constexpr uint8_t OTA_METADATA_FORMAT = 1;
static const OtaMetadata otaMetadata __attribute__((section(".rodata_custom_desc"), used, aligned(4))) =
{
  OTA_METADATA_MAGIC, VER_APP, OTA_METADATA_FORMAT, VER_OTA,
#if defined(LILYGO_SI473X)
  OTA_LILYGO,
#elif defined(CONFIG_SPIRAM_MODE_OCT)
  OTA_OSPI,
#else
  OTA_QSPI,
#endif
  {0}
};
static constexpr size_t OTA_METADATA_OFFSET = sizeof(esp_image_header_t) +
  sizeof(esp_image_segment_header_t) + sizeof(esp_app_desc_t);
static_assert(sizeof(OtaMetadata) == 12, "OTA metadata must have a stable layout");
static_assert(OTA_METADATA_OFFSET == 288, "Update the release metadata checker for this image format");
static_assert(VER_OTA > 0 && VER_OTA <= UINT8_MAX, "VER_OTA must fit in the metadata");

static_assert(VER_APP > 0 && VER_APP <= UINT16_MAX, "VER_APP must fit in the metadata");

// Accumulate only the image prefix, even when the transport splits its headers.
static constexpr size_t OTA_PREFIX_SIZE = OTA_METADATA_OFFSET + sizeof(OtaMetadata);

// Use the CA bundle shipped with the ESP32 core, including after redirects.
extern const uint8_t caBundleStart[] asm("_binary_x509_crt_bundle_start");
extern const uint8_t caBundleEnd[] asm("_binary_x509_crt_bundle_end");

struct OtaState
{
  std::atomic<bool> busy{false};
  std::atomic<OtaPhase> phase{OTA_IDLE};
  std::atomic<size_t> received{0};
  std::atomic<size_t> imageSize{0};
  std::atomic<uint16_t> latestVersion{0};
  std::atomic<const char *> error{nullptr};
  std::atomic<bool> resultPending{false};
  std::atomic<bool> cancelRequested{false};

  uint8_t prefix[OTA_PREFIX_SIZE];
};

static OtaState ota;

static bool otaFail(const char *error)
{
  Update.abort();
  ota.error = error;
  ota.phase = OTA_FAILED;
  ota.resultPending = true;
  return false;
}

static void otaPrepare(size_t imageSize)
{
  ota.error = nullptr;
  ota.resultPending = false;
  ota.received = 0;
  ota.imageSize = imageSize;
  ota.phase = OTA_WRITING;
}

bool otaBegin(size_t imageSize)
{
  if(ota.busy.exchange(true)) return false;
  // R647 审查修复（B1）：浏览器上传入口。BLE（NimBLE host/controller 常驻）与
  // Wi-Fi + mbedTLS 峰值同开会压爆 ~30KB 内部堆，上传开始前先停 BLE。本函数跑
  // 在 AsyncTCP 任务，跨任务停 BLE 是已知取舍（不停则堆耗尽风险更重）。复核
  // 勘误：otaPrepare() 里才置 OTA_WRITING，bleStop() 执行期间主循环尚未看到
  // WRITING——仍可能短暂进入 BLE 状态机；由 B2 的 Connecting 态复核 +
  // NimBLE busy 检查兜底，最坏是连接空转失败一次，无内存安全问题。
  // OTA 成功重启后按设置自动恢复 BLE；失败也不自动重启，用户重开即可，
  // 避免恢复时序再引入一次堆风险。
  if(bleModeIdx != BLE_OFF)
  {
    sysLog("ota", "upload: stopping BLE (mode %u) before OTA", (unsigned)bleModeIdx);
    bleStop();
  }
  ota.cancelRequested = false;
  otaPrepare(imageSize);
  return true;
}

static bool otaCheckMetadata()
{
  OtaMetadata metadata;
  memcpy(&metadata, ota.prefix + OTA_METADATA_OFFSET, sizeof(metadata));

  if(metadata.magic != OTA_METADATA_MAGIC || metadata.format != OTA_METADATA_FORMAT)
    return otaFail("缺少 OTA 元数据，请用 USB 刷入。");

  // A volatile read retains the embedded descriptor through linker GC/LTO.
  const volatile OtaMetadata &installed = otaMetadata;
  if(metadata.generation != installed.generation)
    return otaFail("固件不兼容，请用 USB 刷入。");
  if(metadata.variant != installed.variant)
    return otaFail("固件版本不符，请选择对应镜像。");
  return true;
}

bool otaWrite(uint8_t *data, size_t size)
{
  if(ota.phase.load() != OTA_WRITING) return false;
  if(ota.cancelRequested.load()) return otaFail("升级已取消。");
  size_t offset = ota.received.load();
  if(size > ota.imageSize.load() - offset)
    return otaFail("固件超出声明大小。");
  size_t chunkSize = size;
  if(offset < OTA_PREFIX_SIZE)
  {
    size_t count = OTA_PREFIX_SIZE - offset;
    if(count > size) count = size;
    memcpy(ota.prefix + offset, data, count);
    data += count;
    size -= count;
    if(offset + count < OTA_PREFIX_SIZE)
    {
      ota.received += chunkSize;
      return true;
    }
    if(!otaCheckMetadata()) return false;
    // Do not touch flash until compatibility has been checked.
    if(!Update.begin(ota.imageSize.load(), U_FLASH))
      return otaFail("无法开始升级。");
    if(Update.write(ota.prefix, OTA_PREFIX_SIZE) != OTA_PREFIX_SIZE)
      return otaFail(Update.errorString());
  }
  if(size && Update.write(data, size) != size)
    return otaFail(Update.errorString());
  ota.received += chunkSize;
  return true;
}

bool otaFinish()
{
  if(ota.cancelRequested.load()) return otaFail("升级已取消。");
  if(ota.phase.load() != OTA_WRITING || ota.received.load() < OTA_PREFIX_SIZE)
    return otaFail("固件不完整。");
  if(!Update.end()) return otaFail(Update.errorString());
  ota.phase = OTA_COMPLETE;
  return true;
}

void otaEndUpload()
{
  if(ota.phase.load() == OTA_COMPLETE || ota.phase.load() == OTA_REBOOT_PENDING)
    ota.phase = OTA_REBOOT_PENDING;
  else
  {
    if(ota.phase.load() == OTA_WRITING)
      otaFail(ota.cancelRequested.load()? "Update canceled." : "上传被中断。");
    ota.busy = false;
  }
}

OtaStatus otaStatus()
{
  OtaPhase phase = ota.phase.load();
  switch(phase)
  {
    case OTA_CHECK_QUEUED: return {phase, "正在检查更新..."};
    case OTA_AVAILABLE:
    {
      unsigned version = ota.latestVersion.load();
      char text[40];
      snprintf(text, sizeof(text), "发现新版本 v%u.%02u。", version / 100, version % 100);
      return {phase, text};
    }
    case OTA_QUEUED:     return {phase, "已请求升级..."};
    case OTA_CONNECTING: return {phase, "正在连接 GitHub..."};
    case OTA_COMPLETE:
    case OTA_REBOOT_PENDING: return {phase, "完成！正在重启..."};
    case OTA_CURRENT:    return {phase, "已经是最新版本。"};
    case OTA_FAILED:
    {
      const char *error = ota.error.load();
      return {phase, String("失败: ") + (error? error : "升级失败。")};
    }
    case OTA_WRITING:
    {
      size_t bytes = ota.received.load(), total = ota.imageSize.load();
      size_t percent = bytes * 100 / total;
      char text[48];
      snprintf(text, sizeof(text), "... %u bytes, %u%% ...",
               unsigned(bytes), unsigned(percent < 100? percent : 99));
      return {phase, text};
    }
    default: return {phase, ""};
  }
}

static void otaDrawProgress()
{
  OtaStatus status = otaStatus();
  statusShow("正在升级固件", status.message.c_str(), 0);
  drawScreen();
}

bool otaRequestLatest(bool install)
{
  if(ota.busy.exchange(true)) return false;
  ota.cancelRequested = false;
  ota.error = nullptr;
  ota.resultPending = false;
  ota.phase = install? OTA_QUEUED : OTA_CHECK_QUEUED;
  return true;
}

static bool otaDownloadLatest(bool install)
{
  // R647 审查修复（B1）：GitHub 检查/下载入口同样会起 Wi-Fi+TLS，先停 BLE
  // （与 otaBegin 对称；本函数跑在主任务，与菜单里停 BLE 同上下文）。恢复取舍同上。
  if(bleModeIdx != BLE_OFF)
  {
    sysLog("ota", "download: stopping BLE (mode %u) before OTA", (unsigned)bleModeIdx);
    bleStop();
  }
  ota.phase = OTA_CONNECTING;
  otaDrawProgress();
  if(WiFi.status() != WL_CONNECTED)
    return otaFail("请先连接 Wi-Fi。");
  if(!clockGetDate(nullptr, nullptr, nullptr, nullptr))
    return otaFail("请先校准时间再升级。");

  NetworkClientSecure client;
  client.setCACertBundle(caBundleStart, caBundleEnd - caBundleStart);
  client.setHandshakeTimeout(OTA_HTTP_TIMEOUT_SECONDS);
  HTTPClient http;
  http.setConnectTimeout(OTA_HTTP_TIMEOUT_SECONDS * 1000);
  http.setTimeout(OTA_HTTP_TIMEOUT_SECONDS * 1000);
  http.useHTTP10(true);
  http.setUserAgent(getUserAgent());

  // The latest-release redirect provides the tag without downloading JSON/HTML.
  if(!http.begin(client, FIRMWARE_URL "/releases/latest"))
    return otaFail("无法连接 GitHub。");
  int code = http.sendRequest("HEAD");
  String location = http.getLocation();
  http.end();

  if(consumeAbortPending()) return otaFail("升级已取消。");

  const String tagPrefix = FIRMWARE_URL "/releases/tag/";
  if((code != 302 && code != 301) || !location.startsWith(tagPrefix))
    return otaFail("找不到最新发行版。");

  String tag = location.substring(tagPrefix.length());
  unsigned major, minor;
  char suffix;
  // A third conversion detects trailing characters, including prerelease suffixes.
  if(tag.length() > 7 || sscanf(tag.c_str(), "v%u.%u%c", &major, &minor, &suffix) != 2 ||
     major > UINT16_MAX / 100 || minor > 99 || major * 100 + minor > UINT16_MAX)
    return otaFail("发行版本号异常。");
  unsigned version = major * 100 + minor;
  ota.latestVersion = version;
  const bool newer = version > VER_APP;
  if(!newer || !install)
  {
    ota.phase = newer? OTA_AVAILABLE : OTA_CURRENT;
    ota.resultPending = true;
    return true;
  }
  String url = String(FIRMWARE_URL) + "/releases/download/" + tag +
               "/ats-mini-" + tag + "-" + otaVariantNames[otaMetadata.variant] + "-ota.bin";

  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  if(!http.begin(client, url)) return otaFail("无法开始固件下载。");
  code = http.GET();
  if(consumeAbortPending()) return otaFail("升级已取消。");
  if(code != HTTP_CODE_OK)
    return otaFail(code == 404? "发行版没有匹配的 OTA 文件。" : "固件下载失败。");
  int total = http.getSize();
  if(total < int(OTA_PREFIX_SIZE)) return otaFail("固件下载大小异常。");
  otaPrepare(total);

  NetworkClient *stream = http.getStreamPtr();
  constexpr size_t bufferSize = 1024;
  std::unique_ptr<uint8_t, decltype(&free)> buffer(
    static_cast<uint8_t *>(ps_malloc(bufferSize)), &free);
  if(!buffer) return otaFail("PSRAM 不足，无法升级。");

  uint32_t lastData = millis(), lastDraw = 0;
  while(ota.received.load() < size_t(total))
  {
    if(consumeAbortPending()) return otaFail("升级已取消。");
    int available = stream->available();
    if(available > 0)
    {
      size_t count = size_t(available);
      if(count > bufferSize) count = bufferSize;
      size_t remaining = total - ota.received.load();
      if(count > remaining) count = remaining;
      int received = stream->read(buffer.get(), count);
      if(received > 0)
      {
        if(!otaWrite(buffer.get(), received)) return false;
        lastData = millis();
      }
    }
    else if(!http.connected())
      return otaFail("固件下载被中断。");
    if(millis() - lastData > OTA_HTTP_TIMEOUT_SECONDS * 1000)
      return otaFail("固件下载超时。");
    if(millis() - lastDraw >= 250)
    {
      otaDrawProgress();
      lastDraw = millis();
    }
    delay(1);
  }
  http.end();

  if(consumeAbortPending()) return otaFail("升级已取消。");
  if(!otaFinish()) return false;
  ota.phase = OTA_REBOOT_PENDING;
  return true;
}

void otaTick()
{
  // Display drawing and GitHub downloads run on the main task.
  // Browser uploads and page requests run on the async network task.
  OtaPhase phase = ota.phase.load();
  if(phase == OTA_CHECK_QUEUED || phase == OTA_QUEUED || phase == OTA_WRITING ||
     phase == OTA_COMPLETE || phase == OTA_REBOOT_PENDING)
  {
    currentCmd = CMD_NONE;
    if(phase == OTA_CHECK_QUEUED || phase == OTA_QUEUED)
    {
      // Clear stale cancellation input before starting the operation.
      consumeAbortPending();
      otaDownloadLatest(phase == OTA_QUEUED);
      if(ota.phase.load() != OTA_REBOOT_PENDING) ota.busy = false;
    }
    uint32_t lastDraw = 0;
    // R647 审查修复（B8）：COMPLETE 只等 otaEndUpload（客户端断开回调）触发重启，
    // keep-alive 挂着时会永远停在「完成！正在重启...」。记首见 COMPLETE 时刻，
    // 满 3 秒兜底转 REBOOT_PENDING 照常重启，不等断开。
    uint32_t completeSinceMs = 0;
    bool firstUploadTick = true;
    while((phase = ota.phase.load()) == OTA_WRITING || phase == OTA_COMPLETE || phase == OTA_REBOOT_PENDING)
    {
      // Upload callbacks own Update and the prefix buffer; only signal from here.
      if(phase == OTA_WRITING)
      {
        if(firstUploadTick)
        {
          // Encoder movement before the upload must not cancel it.
          consumeAbortPending();
          firstUploadTick = false;
        }
        else if(consumeAbortPending()) ota.cancelRequested = true;
      }
      if(phase == OTA_COMPLETE)
      {
        if(completeSinceMs == 0)
          completeSinceMs = millis();
        else if(millis() - completeSinceMs >= OTA_COMPLETE_REBOOT_TIMEOUT_MS)
        {
          sysLog("ota", "upload complete; connection kept open, rebooting anyway");
          ota.phase = OTA_REBOOT_PENDING;
        }
      }
      if(millis() - lastDraw >= 250 || phase == OTA_REBOOT_PENDING)
      {
        otaDrawProgress();
        lastDraw = millis();
      }
      if(phase == OTA_REBOOT_PENDING)
      {
        delay(1000);
        ESP.restart();
      }
      delay(20);
    }
  }
  // Show each result once on the receiver, for up to two seconds.
  // Keep the result available to the web page after returning to the radio screen.
  if(ota.resultPending.exchange(false))
  {
    currentCmd = CMD_NONE;
    OtaStatus status = otaStatus();
    statusShow("正在升级固件", status.message.c_str());
  }
}
