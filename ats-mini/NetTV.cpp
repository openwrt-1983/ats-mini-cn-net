#include "NetTV.h"
#include "NetRadio.h"
#include "Utils.h"
#include "SysLog.h"
#include "Common.h"
#include "Themes.h"
#include <WiFi.h>
#include <WiFiClient.h>
#include <WiFiClientSecure.h>   // R191w: https:// 自适应（同一套 avmux 流，TLS 承载）
#include <FS.h>
#include <LittleFS.h>
#include <esp_heap_caps.h>
#include "HeapTrace.h"
#include "PsramBudget.h"

// R191: network TV over MJPEG ------------------------------------------------
//
// The companion host runs tools/iptv-stream.sh: ffmpeg turns an IPTV source
// into a multipart/x-mixed-replace MJPEG stream (320x170 baseline JPEG frames)
// plus a separate MP3 stream. This module walks the multipart body, extracts
// one complete JPEG frame at a time into a PSRAM buffer and hands it to
// LovyanGFX's drawJpg(). Audio is delegated to netRadioPlayUrl() so there is
// only ever one Audio object driving the I2S bus.

namespace {

// R191ag: 网络电视播放窗——左 40x170 菜单框 + 右 280x170 视频框，物理屏 320x170。
// 视频自适应：板端从 JPEG 头解析出实际宽高，等比 fit 进 280x170 可用区并
// 上下左右居中；只缩不放（缩放上限 1.0）。推流端 ffmpeg 已用
// force_original_aspect_ratio=decrease + pad 把 4:3/16:9/16:10 源等比缩放补边，
// 所以板端收到的 JPEG 本身就是目标比例，通常 1:1 居中即可（零缩放零卡顿）。
// 缩小时走 JPEG DCT 域缩放（快）；放大会走软件 affine 插值（b237 实测 535ms/帧
// 黑屏），所以严格禁止放大——若推流尺寸小于 280x170 就 1:1 居中留边。
// 视频框几何：x=40..320（280 宽）、y=0..170（170 高），内缩 1px 清屏防残影。
static const int TV_CLEAR_X = 40;
static const int TV_CLEAR_Y = 1;
static const int TV_CLEAR_W = 280;
static const int TV_CLEAR_H = 168;
static const int TV_FRAME_X = 40;   // 视频框左上角
static const int TV_FRAME_Y = 0;
static const int TV_FRAME_W = 280;  // 自适应可用区（不超过此宽高）
static const int TV_FRAME_H = 170;
// 当前帧的居中绘制参数（由 computeVideoPlacement 在提交 drawBuf 时算好）。
static int   tvDrawX = TV_FRAME_X;
static int   tvDrawY = TV_FRAME_Y;
static float tvScale = 1.0f;

char videoUrl[192] = NETTV_DEFAULT_VIDEO;
char audioUrl[192] = NETTV_DEFAULT_AUDIO;

// R191k: 电视台分台列表。现行四段格式：
//   分组|频道名|视频URL|音频URL（音频留空，末尾 | 保留）
// 旧的两段格式（[分组] 行 + 频道名,视频URL[,音频URL]）仍兼容读取。
struct TvChannel {
  char name[48];
  char video[192];
  char audio[192];
  char group[24];
};
static TvChannel *channels = nullptr;      // 动态分配，条目数随配置
static int        channelCount = 0;
struct TvGroup { char name[24]; int count; int start; };
static TvGroup tvGroups[24];
static int     tvGroupCount = 0;
static int     currentChannel = -1;         // 正在播放的绝对频道号

bool active = false;
bool screenOff = false;
uint32_t lastFrameAt = 0;
uint32_t lastInputAt = 0;
uint32_t frames = 0;

// R191w: http/https 自适应——按视频 URL 的 scheme 选底层客户端。
// 两者都继承 Client，统一用基类指针操作，收流/解析代码完全不用改：
//   http://  -> WiFiClient（明文，局域网 OP 路由器 6666）
//   https:// -> WiFiClientSecure + setInsecure()（跳过证书校验，兼容自签证书，
//               与 NetShare.cpp 的 WebDAV HTTPS 做法一致）
static WiFiClient       plainClient;   // 明文
static WiFiClientSecure secureClient;  // TLS
Client *client = &plainClient;         // 当前生效的客户端（connectVideo 里切换）
bool clientConnected = false;

// One JPEG frame buffer in PSRAM. 320x170 JPEG at q8 is well under 32 KB, but
// allow generous headroom; bytes beyond this are dropped until the next SOI.
constexpr size_t FRAME_CAP = 64 * 1024;
uint8_t *frameBuf = nullptr;   // 收流缓冲：pumpFrameNB 正在写入，绝不能拿去画屏
// R191n 双缓冲：drawBuf 只保存"已收完整"的帧，netTvRedraw 只画它。
// 旧实现直接画 frameBuf，收流进行到一半时 frameLen 已 >64，画出来的是半张
// 截断 JPEG —— 每帧接收期间每个 loop 都被刷一次残图，肉眼就是持续"打闪"。
uint8_t *drawBuf  = nullptr;
size_t   frameLen = 0;
size_t   drawLen  = 0;

// ---------------------------------------------------------------------------
// R191 非阻塞读流: the very first version read headers/frames with blocking
// loops (readLine 1500ms + readJpegFrame 2500ms). With no stream -- which is
// exactly what happens before the host transcoder is up -- one loop() pass
// could stall 4 s+, past the 5 s Task WDT (PANIC=y), so tapping the knob
// "rebooted" the board. Nothing here may ever wait for bytes that have not
// arrived. Every call consumes only what is already in the WiFiClient RX
// buffer and advances a small state machine; a deadline is checked between
// iterations instead of sleeping on it.
// ---------------------------------------------------------------------------

// R191p: 单连接复用帧状态机。服务端 avmux 输出:
//   [AA 55][type][seq][len:4 BE][pts:4 BE][payload len 字节]
//   type 0x56 = 视频 JPEG 帧 -> frameBuf/drawBuf
//   type 0x41 = 音频 MP3 块 -> 直接喂给音频库
enum RxPhase : uint8_t
{
  RX_WAIT_MAGIC0 = 0,  // hunt 0xAA
  RX_WAIT_MAGIC1,      // expect 0x55
  RX_HEADER,           // collecting the 12-byte header
  RX_PAYLOAD,          // collecting 'rxLen' payload bytes
};
static RxPhase phase = RX_WAIT_MAGIC0;
// R191v: avmux 头 = AA55(magic 2) + type(1) + seq(1) + len(4) + pts(4) = 14 字节;
// 状态机在认出 0x55 后只应再收 10 字节(type..pts)，rxHdr[0..9]。
// 旧代码写成 12 字节，把 JPEG 的 FF D8(SOI) 也吞进头里，导致 SOI 校验永远失败、
// 所有视频帧被丢弃（黑屏 + 收流超时）。抓流模拟实证: 12字节=0帧, 10字节=239帧。
static uint8_t  rxHdr[10];      // 10-byte header accumulator (after AA55)
static int      rxHdrIdx = 0;
static uint8_t  rxType = 0;     // 0x56 video / 0x41 audio
static uint32_t rxLen = 0;      // current payload length
static size_t   rxPayloadIdx = 0;
static uint32_t rxDue = 0;      // R191bb: 当前包按 pts 换算的本地到期时刻
// 音频块缓冲（服务端固定 4KB，留 8KB 余量）。视频帧仍用 frameBuf。
// R191be: 改 PSRAM 指针，省 8KB 内部 RAM（现场 heap=46/30KB，缓解 R170/R171 堆压力）。
static constexpr size_t AUDIO_CHUNK_CAP = 8192;
static uint8_t *audioChunk = nullptr;

// Deadline for the current connection. If no complete frame arrives in time
// we drop this socket and reconnect on a later tick; reconnect itself is also
// rate-limited so a dead host cannot spin the loop.
static uint32_t rxDeadline = 0;
static uint32_t reconnectAt = 0;
static bool     httpHeadersDone = false;   // HTTP response headers consumed
static const uint32_t RX_DEADLINE_MS = 4000;   // generously > a 12fps frame gap
static const uint32_t RECONNECT_MS   = 2000;

// R191bk: 「连上却一帧都没有」快速失败。上游 404 / 非法 key 的台会回
// HTTP 200 头但 0 字节，旧逻辑每 4 秒「收流超时，重连」永不停止，界面
// 看起来像死机。统计本连接是否收到过任何完整包，连续 NO_SIGNAL_RETRIES
// 次「0 数据超时」后判无信号：显示提示、停止重连，换台时自动复位。
static uint32_t dataSinceConn  = 0;   // 本连接收到的完整包数（视频帧 + 音频块）
static uint8_t  emptyTimeouts  = 0;   // 连续「0 数据」超时次数
static bool     tvNoSignal     = false;
static const uint8_t NO_SIGNAL_RETRIES = 2;

// Per-call byte budget. Even with a firehose stream we never spend more than
// a few hundred microseconds in here, so loop() always polls buttons/timers.
// R191i (2026-11-30): 8192 was too small — a 220x166 q12 JPEG is typically
// 10-15 KB, so one frame needed 2 ticks just to be read. Raised to 32768 so a
// whole frame is consumed in a single tick. Still non-blocking (bounded by
// client.available()); a 32 KB memcpy costs well under a millisecond and is
// nowhere near the 5 s Task WDT. This was the main reason a 25 fps stream only
// rendered ~11 fps on the panel.
static const size_t MAX_BYTES_PER_TICK = 32768;

// ---------------------------------------------------------------------------
// R191bb: pts 统一时间轴（真正的 A/V sync）。
// 推流端 avmux v13.2 输出「流内相对 pts」——从 1000 起、按包实际到达间隔
// 单调递增，断源回放时同样只增不减。这里建立「首包 pts ↔ 本地 millis」映射，
// 音视频包一律换算到同一本地时间轴，再叠加固定 playout delay，用统一的
// 抖动缓冲吸收网络抖动（实测推流端帧间隔 2~98ms，理想 40ms）与主循环繁忙态
// 阻塞。两条链路按同一 pts 到期播出，偏差不再随负荷/网络漂移。
// ---------------------------------------------------------------------------
static uint32_t avBasePts   = 0;       // 本连接首包 pts
static uint32_t avBaseLocal = 0;       // 首包到达时板端 millis()（可随漂移重校准前移）
static bool     avSyncReady = false;
static constexpr uint32_t AV_PLAYOUT_MS = 220;   // 抖动缓冲
static constexpr uint32_t AV_LATE_MS    = 400;   // 迟到超过此值直接丢，不灌解码器
static constexpr uint32_t AV_RESYNC_MS  = 120;   // R191bj: 落后超过此值开始跟随重校准
static uint32_t avPendingDue = 0;      // 最近一个完整视频帧的到期时刻
static uint32_t avLateVideo  = 0;      // 诊断：迟到丢帧计数
static uint32_t avLastResync = 0;      // R191bj: 上次漂移重校准时刻（限频用）

static void avSyncReset()
{
  avSyncReady = false;
  avBasePts = avBaseLocal = 0;
  avPendingDue = 0;
  avLateVideo = 0;
  avLastResync = 0;
}

// 无符号差值天然处理 32 位回绕。**不要给 rel 设上限**：直播/回放会持续几十
// 分钟，一旦钳位，超过上限后所有包的 due 会变成同一时刻，音画彻底乱掉。
// 推流端重启/换台/超时重连都会 avSyncReset() 重建基准，异常跳变由重连兜底。
//
// R191bj 漂移兜底：推流端 pts 若被上游抖动系统性钳慢（v13.2 实测只走真实
// 墙钟 ~95%），基准只在首包建立会让 (millis - due) 单调发散，约 12 秒后
// 越过 AV_LATE_MS，之后每一帧/每一块都被全量判「迟到」丢弃且永不回正
// （21:30 /log：迟到帧 2261、日志 writes 1084、任务看门狗复位）。
// 这里在落后超过 AV_RESYNC_MS 时把本地基准前移「超出部分」，平滑跟随、
// 限频 100ms，把 behind 压在 120ms 内，永远到不了 400ms 丢弃线。
// 已入队块的 due 存的是旧值，不受影响，只影响新包；AV_PLAYOUT_MS 抖动缓冲保留。
static uint32_t avPtsDue(uint32_t pts)
{
  const uint32_t now = millis();
  if(!avSyncReady)
  {
    avSyncReady = true;
    avBasePts   = pts;
    avBaseLocal = now;
    avLastResync = now;
  }
  uint32_t rel = pts - avBasePts;
  uint32_t due = avBaseLocal + rel + AV_PLAYOUT_MS;
  const int32_t behind = (int32_t)(now - due);
  if(behind > (int32_t)AV_RESYNC_MS && (uint32_t)(now - avLastResync) > 100)
  {
    const uint32_t shift = (uint32_t)(behind - (int32_t)AV_RESYNC_MS) + 1;
    avBaseLocal += shift;
    due         += shift;
    avLastResync = now;
  }
  return due;
}

// Accumulate a line across ticks without waiting. Returns true on '\n'.
// Kept for the HTTP response headers consumed right after connect.
size_t readLineNB(char *out, size_t cap, bool &gotLine)
{
  size_t n = 0;
  gotLine = false;
  while(client->available())
  {
    int c = client->read();
    if(c < 0) break;
    if(c == '\n')
    {
      if(n && out[n-1] == '\r') out[n-1] = 0;
      out[n] = 0;
      gotLine = true;
      return n;
    }
    if(c == '\r') continue;
    if(n + 1 < cap) out[n++] = (char)c;
  }
  out[n] = 0;
  return n;
}

// Non-blocking HTTP response-header skip. Call repeatedly until it returns
// true. No sleeping: a partially received header simply waits for next tick.
bool skipHeadersNB()
{
  char line[160];
  bool got = false;
  while(client->available())
  {
    readLineNB(line, sizeof(line), got);
    if(!got) return false;                        // line not finished yet
    if(line[0] == 0) return true;                 // blank line = end of headers
  }
  return false;
}

// R191p: 解复用状态机。每次最多消费 MAX_BYTES_PER_TICK 字节，非阻塞。
// 返回 true 仅当一帧完整视频 JPEG 已放入 frameBuf；音频块在内部直接喂库。
static uint32_t lastAudioAt = 0;   // 音频块计数（调试/保活用）
static uint32_t lastAudioBytes = 0; // 累计成功喂给解码器的音频字节（/log 验证无声用）
// R191af: 首帧音视频 pts（avmux 同源时间戳），仅诊断用，进台时清零
static uint32_t firstVideoPts = 0;
static uint32_t firstAudioPts = 0;
static bool     avPtsLogged = false;
// R191z: 批量读取。旧版每字节调一次 client->read()，一个 tick 预算 32768 字节
// 就是 32768 次 LWIP 调用，板端 /log 实测「循环阻塞 537ms」——主循环被堵到
// 按键/换台迟钝。改成一次 read(buf,2048) 读进本地缓冲再逐字节解析，
// 每 tick 最多 16 次 socket 调用，收流逻辑完全不变。
static constexpr size_t RX_CHUNK_CAP = 2048;
static uint8_t *rxChunk = nullptr;      // R191be: PSRAM，省 2KB 内部 RAM
static size_t   rxChunkIdx = 0;
static size_t   rxChunkLen = 0;
static int nextByteNB()
{
  if(rxChunkIdx >= rxChunkLen)
  {
    rxChunkLen = client->read(rxChunk, RX_CHUNK_CAP);
    rxChunkIdx = 0;
    if(rxChunkLen == 0) return -1;
  }
  return (int)rxChunk[rxChunkIdx++];
}
static bool pumpFrameNB()
{
  if(!audioChunk || !rxChunk || !frameBuf) return false;   // R191be: PSRAM 未分配则不收流
  size_t budget = MAX_BYTES_PER_TICK;
  while(budget-- > 0)
  {
    int c = nextByteNB();
    if(c < 0) break;
    uint8_t b = (uint8_t)c;

    if(phase == RX_WAIT_MAGIC0)
    {
      if(b == 0xAA) phase = RX_WAIT_MAGIC1;
      continue;
    }
    if(phase == RX_WAIT_MAGIC1)
    {
      if(b == 0x55) { phase = RX_HEADER; rxHdrIdx = 0; }
      else phase = (b == 0xAA) ? RX_WAIT_MAGIC1 : RX_WAIT_MAGIC0;
      continue;
    }
    if(phase == RX_HEADER)
    {
      rxHdr[rxHdrIdx++] = b;
      // R191v: 只收 10 字节(type,seq,len:4,pts:4)。rxHdr[10] 不存在,
      // 若写成 12 会把 payload 的 FF D8 吞进头,SOI 校验必失败 -> 全黑。
      if(rxHdrIdx < 10) continue;
      // 10 字节头收齐: type, seq, len(BE), pts(BE); payload 从 FF D8 起
      rxType = rxHdr[0];
      rxLen  = ((uint32_t)rxHdr[2] << 24) | ((uint32_t)rxHdr[3] << 16) |
               ((uint32_t)rxHdr[4] << 8)  | (uint32_t)rxHdr[5];
      // R191af: pts = 服务端 CLOCK_MONOTONIC 毫秒，音视频同源。原代码把它
      // 和头一起丢弃了。这里解析出来留作诊断：首帧到达时打一条日志，确认
      // 视频帧与音频块的 pts 处于同一时间轴（差值即推流端首帧对齐偏差）。
      uint32_t rxPts = ((uint32_t)rxHdr[6] << 24) | ((uint32_t)rxHdr[7] << 16) |
                       ((uint32_t)rxHdr[8] << 8)  | (uint32_t)rxHdr[9];
      // R191bb: 头一解析出 pts 就换算到统一本地时间轴，payload 收完时取用。
      rxDue = avPtsDue(rxPts);
      if(rxType == 0x56 && !firstVideoPts) firstVideoPts = rxPts;
      if(rxType == 0x41 && !firstAudioPts) firstAudioPts = rxPts;
      if(firstVideoPts && firstAudioPts && !avPtsLogged)
      {
        avPtsLogged = true;
        int32_t skew = (int32_t)(firstVideoPts - firstAudioPts);
        sysLog("tv", "AV时间戳 视频=%u 音频=%u 偏差=%ldms(推流端)",
               (unsigned)firstVideoPts, (unsigned)firstAudioPts, (long)skew);
      }
      rxPayloadIdx = 0;
      // 合法性: 视频帧 64..FRAME_CAP，音频块 16..8192
      bool ok = false;
      if(rxType == 0x56 && rxLen >= 64 && rxLen <= FRAME_CAP) ok = true;
      if(rxType == 0x41 && rxLen >= 16 && rxLen <= AUDIO_CHUNK_CAP) ok = true;
      if(!ok) { phase = RX_WAIT_MAGIC0; continue; }
      phase = RX_PAYLOAD;
      continue;
    }
    // RX_PAYLOAD
    if(rxType == 0x56)
    {
      if(rxPayloadIdx < FRAME_CAP) frameBuf[rxPayloadIdx++] = b;
    }
    else // 0x41 audio
    {
      if(rxPayloadIdx < AUDIO_CHUNK_CAP) audioChunk[rxPayloadIdx++] = b;
    }
    if(rxPayloadIdx >= rxLen)
    {
      phase = RX_WAIT_MAGIC0;
      if(rxType == 0x41)
      {
        // R191ba/R191bb: 不再「收到即喂」。块带 pts 到期时刻入音频队列，
        // 由 netRadioPumpExternalMP3() 每 tick 到期才喂解码器；迟到块直接丢弃，
        // 绝不把主循环阻塞后的积压一次性灌进 InBuff —— 这正是 19:14 日志
        // 「音频已喂 5000→11000 块但字节恒 2293KB」+ MP3 Huffman 断裂的根因。
        lastAudioBytes += netRadioFeedExternalMP3(audioChunk, rxLen, rxDue);
        if(++lastAudioAt % 1000 == 0)
          sysLog("tv", "音频入队 %u 块/%u KB 迟到帧=%u", (unsigned)lastAudioAt,
                 (unsigned)(lastAudioBytes / 1024), (unsigned)avLateVideo);
        rxDeadline = millis();   // 音频块也算流存活，避免瞬时无视频帧误判超时
        dataSinceConn++;          // R191bk: 音频块也算「本连接有数据」
        continue;   // 音频块不算视频帧，继续收
      }
      // 视频帧完成: 校验 SOI，并把长度交给 drawBuf 提交逻辑
      if(frameBuf[0] == 0xFF && frameBuf[1] == 0xD8)
      {
        frameLen = (size_t)rxLen;
        avPendingDue = rxDue;   // R191bb: 该帧按 pts 换算的到期时刻
        return true;
      }
      continue;
    }
  }
  return false;
}

void connectVideo()
{
  if(clientConnected && client->connected()) return;

  // R191c: 重连限频必须放在任何 socket 操作之前。旧代码先 client.stop() 再
  // 检查 reconnectAt，于是断流期间每个 tick 都会 stop 一次 socket——配合后台
  // 音频任务并发访问 LWIP（非线程安全），反复 stop 把 pbuf 引用计数踩坏，
  // 崩在 esp_pbuf_free（日志 0x421A72F9，PC0）。冷却期内这里直接返回，
  // 一次 socket 操作都不做，让上一轮 stop 彻底完成。
  const uint32_t now = millis();
  if((int32_t)(now - reconnectAt) < 0) return;
  // R191w: 两个客户端都先停掉——上一次可能用 http（plainClient），这次换 https，
  // 反之亦然；只停当前指针会漏掉另一个，留下悬挂连接。
  plainClient.stop();
  secureClient.stop();

  char host[96]; uint16_t port = 80; char path[128] = "/";
  // R191w: scheme 自适应。https:// 默认 443，http:// 默认 80；URL 里显式端口优先。
  const char *p = videoUrl;
  bool isHttps = (strncmp(p, "https://", 8) == 0);
  if(isHttps)      { p += 8; port = 443; }
  else if(strncmp(p, "http://", 7) == 0) { p += 7; port = 80; }
  // 选底层客户端。setInsecure 跳过证书链校验：自建服务器常用自签/过期证书，
  // 严格校验会导致连不上；这与 NetShare WebDAV 的 HTTPS 处理一致。
  client = isHttps ? (Client*)&secureClient : (Client*)&plainClient;
  if(isHttps) secureClient.setInsecure();
  // 短超时：连不上时立刻返回，不让 loop() 卡在 TCP/TLS 握手上（日志里
  // 曾出现单次循环阻塞 731ms，逼近 5s Task WDT）。
  client->setTimeout(1200);
  // Parse host:port/path
  const char *slash = strchr(p, '/');
  const char *colon = strchr(p, ':');
  if(slash)
  {
    size_t hostLen = (colon && colon < slash) ? (size_t)(colon - p) : (size_t)(slash - p);
    strlcpy(host, p, hostLen + 1);
    strlcpy(path, slash, sizeof(path));
    if(colon && colon < slash) port = (uint16_t)atoi(colon + 1);
  }
  else strlcpy(host, p, sizeof(host));

  reconnectAt = now + RECONNECT_MS;

  sysLog("tv", "连接 %s://%s:%u%s", isHttps ? "https" : "http", host, port, path);
  if(!client->connect(host, port))
  {
    sysLog("tv", "连接失败");
    clientConnected = false;
    phase = RX_WAIT_MAGIC0;
    rxHdrIdx = 0; rxPayloadIdx = 0; rxChunkIdx = 0; rxChunkLen = 0;
    reconnectAt = millis() + RECONNECT_MS;   // R191c: 失败也冷却，避免风暴
    return;
  }
  // 512 B covers a 128 B path + 96 B host with room to spare (no truncation).
  char req[512];
  snprintf(req, sizeof(req),
           "GET %s HTTP/1.1\r\nHost: %s:%u\r\nConnection: keep-alive\r\n"
           "Accept: application/octet-stream\r\n\r\n",
           path, host, port);
  client->print(req);

  // Do NOT block reading the HTTP response headers here. The non-blocking
  // pump in netTvTick() consumes them over the following ticks.
  httpHeadersDone = false;
  clientConnected = client->connected();
  // R191e: rxDeadline 是"上次收到数据的时间戳"，netTvTick 用
  // millis()-rxDeadline > 4000 判断超时。这里必须设成"现在"，不是"现在+4000"：
  // 设成未来时刻会让无符号差值立刻下溢成巨大值 → 一连上就误判收流超时。
  rxDeadline = millis();
  dataSinceConn = 0;  // R191bk: 新连接从头统计（重连不重置 emptyTimeouts）
  avSyncReset();      // R191bb: 每条新连接重建 pts 时间轴
  rxDue = 0;
  phase = RX_WAIT_MAGIC0;
  rxHdrIdx = 0; rxPayloadIdx = 0; rxChunkIdx = 0; rxChunkLen = 0;
  sysLog("tv", "视频已连接=%d", clientConnected ? 1 : 0);
}

// R191k: 由已填充的 channels[] 重建分组索引（按首次出现顺序分组）。
static void buildTvGroups()
{
  tvGroupCount = 0;
  for(int i = 0; i < channelCount; i++)
  {
    int g = -1;
    for(int j = 0; j < tvGroupCount; j++)
      if(strcmp(tvGroups[j].name, channels[i].group) == 0) { g = j; break; }
    if(g < 0 && tvGroupCount < (int)ITEM_COUNT(tvGroups))
    {
      g = tvGroupCount++;
      strlcpy(tvGroups[g].name, channels[i].group, sizeof(tvGroups[g].name));
      tvGroups[g].count = 0;
      tvGroups[g].start = i;
    }
    if(g >= 0) tvGroups[g].count++;
  }
}

// 解析频道列表，返回条目数。两种格式可混用：
//   四段（现行/推荐）:    "分组|频道名|视频URL|音频URL"（音频留空，末尾 | 保留）
//   两段（旧格式兼容读）: "[分组]" 行 + "频道名,视频URL[,音频URL]"
// 单连接 /av 模式下音频留空即可。不写文件；仅填充 channels[]/分组。
// R221（阿龙长期规矩：能放 PSRAM 的就放 PSRAM + 解析不许碎内部堆）：
// 频道表几百行，旧实现 String s(text) 整体复制 + 每行 6 个 substring，
// 开机一次就是上千次瞬态内部堆分配把堆打成筛子。改为指针扫描 + 栈缓冲，
// 全程零堆分配。
static void tvTrim(char *s)
{
  size_t lead = 0;
  while(s[lead] == ' ' || s[lead] == '\t' || s[lead] == '\r') lead++;
  if(lead) memmove(s, s + lead, strlen(s + lead) + 1);
  size_t len = strlen(s);
  while(len && (s[len - 1] == ' ' || s[len - 1] == '\t' || s[len - 1] == '\r'))
    s[--len] = 0;
}

static int parseChannelList(const char *text)
{
  TvChannel *tmp = nullptr;
  int n = 0;
  if(!text) return 0;
  char curGroup[24] = "";                     // 新格式的当前 [分组]
  char line[512];
  const char *pp = text;
  while(*pp && n < 200)
  {
    const char *nl = strchr(pp, '\n');
    size_t llen = nl ? (size_t)(nl - pp) : strlen(pp);
    if(llen >= sizeof(line)) llen = sizeof(line) - 1;
    memcpy(line, pp, llen); line[llen] = 0;
    pp = nl ? nl + 1 : pp + llen;
    tvTrim(line);
    if(!line[0] || line[0] == '#') continue;

    // 新格式分组行: [央视]
    const size_t raw = strlen(line);
    if(line[0] == '[' && line[raw - 1] == ']')
    {
      line[raw - 1] = 0;
      char *g = line + 1;
      tvTrim(g);
      strlcpy(curGroup, g, sizeof(curGroup));
      continue;
    }

    char grp[32] = "", nm[64] = "", vu[200] = "", au[200] = "";
    if(strchr(line, '|'))
    {
      // 四段现行格式: 分组|频道名|视频URL|音频URL（音频可空）
      char *p1 = strchr(line, '|'), *p2 = strchr(p1 + 1, '|'),
           *p3 = p2 ? strchr(p2 + 1, '|') : nullptr;
      if(p1 <= line || !p2) continue;
      *p1 = 0;
      if(p3) *p3 = 0;
      *p2 = 0;
      strlcpy(grp, line, sizeof(grp)); tvTrim(grp);
      strlcpy(nm, p1 + 1, sizeof(nm)); tvTrim(nm);
      strlcpy(vu, p2 + 1, sizeof(vu)); tvTrim(vu);
      strlcpy(au, p3 ? p3 + 1 : "", sizeof(au)); tvTrim(au);
    }
    else
    {
      // 旧的两段格式（兼容读取）: 频道名,视频URL[,音频URL]
      char *c1 = strchr(line, ',');
      if(c1 <= line || !c1) continue;
      char *c2 = strchr(c1 + 1, ',');
      *c1 = 0;
      if(c2) *c2 = 0;
      strlcpy(nm, line, sizeof(nm)); tvTrim(nm);
      strlcpy(vu, c1 + 1, sizeof(vu)); tvTrim(vu);
      strlcpy(au, c2 ? c2 + 1 : "", sizeof(au)); tvTrim(au);
      strlcpy(grp, curGroup[0] ? curGroup : "央视", sizeof(grp));
    }
    if(!grp[0] || !nm[0]) continue;
    // R191w: 视频 URL 接受 http:// 或 https://（自适应）；其它协议丢弃。
    if(strncmp(vu, "http://", 7) && strncmp(vu, "https://", 8)) continue;
    if(au[0] && strncmp(au, "http://", 7) && strncmp(au, "https://", 8)) au[0] = 0; // 音频非法则当空
    // R220（阿龙长期规矩：能放 PSRAM 的就放 PSRAM）：频道表走 PSRAM realloc，
    // 几百个频道 ~100KB+ 不再占内部堆；heap_caps_realloc 支持 PSRAM 区内扩容。
    TvChannel *more = (TvChannel*)heap_caps_realloc(tmp, (n + 1) * sizeof(TvChannel),
                                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if(!more) break;
    tmp = more;
    memset(&tmp[n], 0, sizeof(TvChannel));
    strlcpy(tmp[n].group, grp, sizeof(tmp[n].group));
    strlcpy(tmp[n].name,  nm,  sizeof(tmp[n].name));
    strlcpy(tmp[n].video, vu,  sizeof(tmp[n].video));
    strlcpy(tmp[n].audio, au,  sizeof(tmp[n].audio));
    n++;
    if(n >= 200) break;                       // 上限，防内存/列表失控
  }
  if(channels) free(channels);
  channels = tmp;
  channelCount = n;
  buildTvGroups();
  return n;
}

void loadConfig()
{
  if(!LittleFS.exists(NETTV_CFG_PATH)) return;
  File f = LittleFS.open(NETTV_CFG_PATH, "r");
  if(!f) return;
  // R221：整文件读进 PSRAM（163 台 ~30KB），不再 String body 一次性打进内部堆。
  const size_t sz = f.size();
  char *body = (char *)ps_malloc(sz + 2);
  if(!body) { f.close(); return; }
  const size_t rd = f.read((uint8_t *)body, sz);
  body[rd] = 0;
  f.close();

  // 频道列表文本：四段格式含 "|"；旧两段格式含 "[分组]" / "名称,URL"。
  // 只要不是明确的 video,/audio, 两行配置，就按列表解析。
  if(strchr(body, '|') || strchr(body, '[') ||
     (strstr(body, "http") && strchr(body, ',')))
  {
    parseChannelList(body);
    free(body);
    return;
  }
  // 旧格式: video,<url> / audio,<url> 两行 -> 保留为单一默认频道。
  const char *pp = body;
  while(pp && *pp)
  {
    const char *nl = strchr(pp, '\n');
    size_t llen = nl ? (size_t)(nl - pp) : strlen(pp);
    char lbuf[256];
    if(llen >= sizeof(lbuf)) llen = sizeof(lbuf) - 1;
    memcpy(lbuf, pp, llen); lbuf[llen] = 0;
    pp = nl ? nl + 1 : nullptr;
    char *comma = strchr(lbuf, ',');
    if(!comma) continue;
    *comma = 0;
    char *key = lbuf, *val = comma + 1;
    tvTrim(key); tvTrim(val);
    if(!strcmp(key, "video")) strlcpy(videoUrl, val, sizeof(videoUrl));
    else if(!strcmp(key, "audio")) strlcpy(audioUrl, val, sizeof(audioUrl));
  }
  free(body);
}

} // namespace

// ---------------------------------------------------------------------------
// R191az: 视频帧延迟队列（方案 B——偏移语义反转后「音频提前」的实现）。
// 直播音频不可能比到达更早播放，所以「加=音频提前」只能等效为「视频延后画」：
// 完整 JPEG 帧入 PSRAM 队列，due = 到达时间 + N×0.1 秒，netTvTick 只画到期帧。
// 缓冲 2MB PSRAM（分配失败降 1MB，全失败则正偏移退化为不延迟）。上限 ±5.0 秒
// （24fps × 5s = 120 帧，常见 10~15KB/帧约 1.2~1.8MB）。偏移为负/0 时视频
// 直画，音频延后由 NetRadio 的音频延迟队列处理。换台/进出电视清队列。
// ---------------------------------------------------------------------------
struct TvVDelayChunk { uint32_t due; uint32_t len; uint32_t off; };
constexpr uint16_t TV_VDELAY_SLOTS = 160;              // ≥ 25fps × 5s，留余量
static TvVDelayChunk tvVDelayChunks[TV_VDELAY_SLOTS];  // 静态 RAM 元数据
static uint8_t *tvVDelayBuf = nullptr;                 // ps_malloc: tvVDelayCap
static size_t   tvVDelayCap = 0;                       // 实际分配的字节数
static uint16_t tvVDelayHead = 0;                      // 写端（新帧入队处）
static uint16_t tvVDelayTail = 0;                      // 读端（最老的帧）
static uint32_t tvVDelayWrOff = 0;                     // 下一帧在 buf 的写入偏移
static size_t   tvVDelayBytes = 0;                     // 当前缓冲字节数

static void tvVDelayClear()
{
  tvVDelayHead = tvVDelayTail = 0;
  tvVDelayWrOff = 0;
  tvVDelayBytes = 0;
}

static void tvVDelayDropOldest()
{
  if(tvVDelayTail == tvVDelayHead) return;
  tvVDelayBytes -= tvVDelayChunks[tvVDelayTail].len;
  tvVDelayTail = (tvVDelayTail + 1) % TV_VDELAY_SLOTS;
}

static void tvVDelayEnqueue(const uint8_t *data, uint32_t len, uint32_t due)
{
  if(!tvVDelayBuf || len == 0 || len > tvVDelayCap) return;
  while(tvVDelayCap - tvVDelayBytes < len && tvVDelayTail != tvVDelayHead)
    tvVDelayDropOldest();                              // 放不下丢最老帧
  // 帧不跨缓冲区末尾：写入点越界时回卷到 0，并清走占据开头区域的最老帧。
  if(tvVDelayWrOff >= tvVDelayCap || tvVDelayWrOff + len > tvVDelayCap)
  {
    tvVDelayWrOff = 0;
    while(tvVDelayTail != tvVDelayHead && tvVDelayChunks[tvVDelayTail].off < len)
      tvVDelayDropOldest();
  }
  if(tvVDelayCap - tvVDelayBytes < len) return;
  TvVDelayChunk &c = tvVDelayChunks[tvVDelayHead];
  c.off = tvVDelayWrOff;
  c.len = len;
  c.due = due;
  memcpy(tvVDelayBuf + tvVDelayWrOff, data, len);
  tvVDelayWrOff += len;
  tvVDelayBytes += len;
  tvVDelayHead = (tvVDelayHead + 1) % TV_VDELAY_SLOTS;
}

// R191az: 偏移变化时同步视频延迟——延迟增加把队内帧 due 后移（画面平滑变慢，
// 不断流），减少则前移（快速追帧）；跨过 0 变非正时 due 压到 0，积压帧逐 tick
// 快进放完。Menu 在 netRadioSetAudioOffset() 之后调用本函数。
void netTvVideoDelayApplyOffset(int8_t offDeci)
{
  static int32_t curMs = 0;
  const int32_t newMs = (tvVDelayBuf && offDeci > 0) ? (int32_t)offDeci * 100 : 0;
  const int32_t deltaMs = newMs - curMs;
  curMs = newMs;
  if(deltaMs == 0 || tvVDelayTail == tvVDelayHead) return;
  for(uint16_t i = tvVDelayTail; i != tvVDelayHead; i = (i + 1) % TV_VDELAY_SLOTS)
  {
    const int64_t due = (int64_t)tvVDelayChunks[i].due + deltaMs;
    tvVDelayChunks[i].due = (uint32_t)(due < 0 ? 0 : due);
  }
}

// R191h 左侧信息栏的帧率统计：用相邻两帧间隔的 EMA，避免逐帧抖动。
static uint32_t frameGapMs   = 0;
static uint32_t panelRefresh = 0;
uint32_t fpsAvgMs() { return frameGapMs ? frameGapMs : 125; }

void netTvInit()
{
  loadConfig();
  // R682: 视频帧/收流缓冲(约138KB) + 视频延迟队列(上限2MB) 不再开机就常驻
  // 外部堆，改为 netTvEnter() 按需分配、netTvExit() 释放；分配前做 PSRAM
  // 预算判断，详见 tvAllocBuffers()。
  sysLog("tv", "init 缓冲按需分配(进入电视才占外部堆)");
}

const char *netTvVideoUrl() { return videoUrl; }
const char *netTvAudioUrl() { return audioUrl; }

bool netTvSetUrls(const char *video, const char *audio)
{
  if(video && *video) strlcpy(videoUrl, video, sizeof(videoUrl));
  if(audio && *audio) strlcpy(audioUrl, audio, sizeof(audioUrl));
  File f = LittleFS.open(NETTV_CFG_PATH, "w");
  if(!f) return false;
  f.printf("video,%s\naudio,%s\n", videoUrl, audioUrl);
  f.close();
  return true;
}

// ---- R191k 频道列表 API ----------------------------------------------------
int netTvGroupCount() { return tvGroupCount; }
const char *netTvGroupName(int g)
{
  if(g < 0 || g >= tvGroupCount) return "";
  return tvGroups[g].name;
}
int netTvGroupChannelCount(int g)
{
  if(g < 0 || g >= tvGroupCount) return 0;
  return tvGroups[g].count;
}
int netTvChannelInGroup(int g, int pos)
{
  if(g < 0 || g >= tvGroupCount || pos < 0 || pos >= tvGroups[g].count) return -1;
  return tvGroups[g].start + pos;
}
const char *netTvChannelName(int idx)
{
  if(idx < 0 || idx >= channelCount) return "";
  return channels[idx].name;
}
const char *netTvChannelVideo(int idx)
{
  if(idx < 0 || idx >= channelCount) return "";
  return channels[idx].video;
}
const char *netTvChannelAudio(int idx)
{
  if(idx < 0 || idx >= channelCount) return "";
  return channels[idx].audio;
}
int netTvCurrentChannel() { return currentChannel; }
const char *netTvNowTitle()
{
  if(currentChannel >= 0 && currentChannel < channelCount)
    return channels[currentChannel].name;
  return "网络电视";
}

bool netTvSetList(const char *text)
{
  if(parseChannelList(text) <= 0) return false;
  File f = LittleFS.open(NETTV_CFG_PATH, "w");
  if(!f) return false;
  f.print(text);
  f.close();
  return true;
}

bool netTvListTextTo(char **out, size_t *len)
{
  // R191ay: 回显改回旧两段格式（[分组] + 频道名,视频URL[,音频URL]），和用户
  // 手写的格式一致，打开配置页不再被悄悄改写成四段。解析两种格式都认。
  // R224: 直接在 PSRAM 一次算长、一次生成，不再 String += 反复 realloc。
  size_t need = 1;
  if(channelCount > 0 && tvGroupCount > 0)
  {
    for(int g = 0; g < tvGroupCount; g++)
    {
      need += strlen(tvGroups[g].name) + 3;
      for(int i = 0; i < channelCount; i++)
      {
        if(strcmp(channels[i].group, tvGroups[g].name) != 0) continue;
        need += strlen(channels[i].name) + 1 + strlen(channels[i].video) + 1;
        if(channels[i].audio[0]) need += strlen(channels[i].audio) + 1;
      }
    }
  }
  else need += strlen("[央视]\n网络电视,") + strlen(videoUrl) + 1;

  char *p = (char *)heap_caps_malloc(need, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if(!p) { *out = nullptr; *len = 0; return(false); }
  char *q = p;
  #define NTVA(S) do { size_t _n = strlen(S); memcpy(q, (S), _n); q += _n; } while(0)
  if(channelCount > 0 && tvGroupCount > 0)
  {
    for(int g = 0; g < tvGroupCount; g++)
    {
      *q++ = '['; NTVA(tvGroups[g].name); *q++ = ']'; *q++ = '\n';
      for(int i = 0; i < channelCount; i++)
      {
        if(strcmp(channels[i].group, tvGroups[g].name) != 0) continue;
        NTVA(channels[i].name); *q++ = ','; NTVA(channels[i].video);
        if(channels[i].audio[0]) { *q++ = ','; NTVA(channels[i].audio); }
        *q++ = '\n';
      }
    }
  }
  else
  {
    NTVA("[央视]\n网络电视,"); NTVA(videoUrl); *q++ = '\n';
  }
  #undef NTVA
  *q = 0;
  *out = p; *len = (size_t)(q - p);
  return(true);
}

String netTvListText()
{
  char *p = nullptr; size_t n = 0;
  if(!netTvListTextTo(&p, &n)) return(String(""));
  String out(p, n);
  free(p);
  return(out);
}

// 用第 idx 个频道起播: 把它的两路 URL 覆盖当前 videoUrl/audioUrl 再 enter。
bool netTvPlayChannel(int idx)
{
  if(idx < 0 || idx >= channelCount) return netTvEnter();
  strlcpy(videoUrl, channels[idx].video, sizeof(videoUrl));
  strlcpy(audioUrl, channels[idx].audio, sizeof(audioUrl));
  currentChannel = idx;
  sysLog("tv", "选台 %s", channels[idx].name);
  return netTvEnter();
}

// R682: 释放电视专用 PSRAM 缓冲（退出电视时调用；指针全清空，防残留解引用）。
static void tvFreeBuffers()
{
  tvVDelayClear();
  if(tvVDelayBuf) { htFree(tvVDelayBuf); tvVDelayBuf = nullptr; }
  tvVDelayCap = 0;
  if(frameBuf)   { htFree(frameBuf);   frameBuf   = nullptr; }
  if(drawBuf)    { htFree(drawBuf);    drawBuf    = nullptr; }
  if(audioChunk) { htFree(audioChunk); audioChunk = nullptr; }
  if(rxChunk)    { htFree(rxChunk);    rxChunk    = nullptr; }
  frameLen = 0;
  drawLen = 0;
}

// R682: 电视缓冲按需分配 + PSRAM 预算判断（上限保护）。
//  · 帧/收流四块共约138KB是进入电视必需；分配前确认 PSRAM 分完还能留
//    PSRAM_SAFETY_RESERVE(512KB)，放不下直接拒绝进入，绝不硬吃导致后续崩。
//  · 视频延迟队列只影响"音频正偏移时的画面延迟"，上限2MB：按当前可用量夹出
//    实际可分配尺寸（最少1MB），放不下1MB就退化为直画（不延迟也能看）。
static bool tvAllocBuffers()
{
  if(frameBuf && drawBuf && audioChunk && rxChunk) return true;   // 换台：已分配

  tvFreeBuffers();   // 防御：清掉上次异常残留的半截分配

  const size_t need = FRAME_CAP * 2 + AUDIO_CHUNK_CAP + RX_CHUNK_CAP;
  if(!psramCanAlloc(need))
  {
    netPsramReclaim();   // R683: 先回收空闲的可重建缓存再判断
  }
  if(!psramCanAlloc(need))
  {
    sysLog("tv", "PSRAM 不足，不进入电视（需%uKB 空闲%uKB）",
           (unsigned)(need / 1024), (unsigned)(psramFreeBytes() / 1024));
    return false;
  }
  frameBuf = (uint8_t*)htMalloc(HT_VIDEO_FRAME, FRAME_CAP, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  drawBuf  = (uint8_t*)htMalloc(HT_VIDEO_FRAME, FRAME_CAP, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  // R191be: 两个收流临时块改 PSRAM，省约 10KB 内部 RAM（现场 heap=46/30KB）。
  audioChunk = (uint8_t*)htMalloc(HT_VIDEO_FRAME, AUDIO_CHUNK_CAP, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  rxChunk    = (uint8_t*)htMalloc(HT_VIDEO_FRAME, RX_CHUNK_CAP, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if(!frameBuf || !drawBuf || !audioChunk || !rxChunk)
  {
    sysLog("tv", "PSRAM 分配失败(缓冲)");
    tvFreeBuffers();
    return false;
  }

  // 视频延迟队列：2MB 上限，按当前可用 PSRAM 夹取（下限 1MB）；失败降 1MB 再试。
  size_t cap = psramClampSize(2UL * 1024UL * 1024UL, 1UL * 1024UL * 1024UL);
  while(cap >= 1UL * 1024UL * 1024UL && !tvVDelayBuf)
  {
    tvVDelayBuf = (uint8_t*)htMalloc(HT_VIDEO_DELAY, cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if(tvVDelayBuf) { tvVDelayCap = cap; break; }
    cap = (cap > 1UL * 1024UL * 1024UL) ? (1UL * 1024UL * 1024UL) : 0;
  }
  sysLog("tv", "缓冲按需分配 帧%uKB 延迟队列%uKB 剩余%uKB",
         (unsigned)(need / 1024),
         (unsigned)(tvVDelayCap / 1024),
         (unsigned)(psramFreeBytes() / 1024));
  return true;
}

bool netTvEnter()
{
  // R191d: 入口日志无条件先打——之前 btn 诊断把日志环刷满，电视到底进没进
  // 都看不到，排查 WiFi 断开时两眼一抹黑。
  sysLog("tv", "请求进入 wifi=%d", WiFi.status() == WL_CONNECTED ? 1 : 0);
  if(WiFi.status() != WL_CONNECTED)
  {
    sysLog("tv", "进入失败：未联网");
    statusShow("网络电视", "需要联网", 4000);
    return false;
  }
  if(!tvAllocBuffers())
  {
    sysLog("tv", "PSRAM 不足，无法进入");
    statusShow("网络电视", "PSRAM 空间不足", 4000);
    return false;
  }
  // R191ac: 换台（编码器/点列表）时旧 socket 还连着，connectVideo() 开头
  // `if(clientConnected && client->connected()) return;` 会直接跳过——新频道 URL
  // 从没被连接，收的还是上一台的流，表现就是"换台没反应/画面卡住不动"。
  // 进入时无条件断开两个客户端、清标志，强制按当前 videoUrl 重新连接。
  // R191ae: 先记下"是否换台"（active 此刻还是旧值），音频侧据此选轻量复位，
  // 避免 stopSong 等解码锁造成秒级主循环阻塞。
  const bool switching = active;
  plainClient.stop();
  secureClient.stop();
  clientConnected = false;
  // R191az: 换台/进入时清视频延迟队列（内容变了，旧帧作废），与音频侧
  // netRadioResetExternalMP3/BeginExternalMP3 的 tvAudioDelayClear 对应。
  tvVDelayClear();

  active = true;
  screenOff = false;
  lastInputAt = millis();
  frames = 0;
  frameLen = 0;
  drawLen  = 0;              // R191n: 丢弃上一台的残帧，首帧前只显示干净背景
  phase = RX_WAIT_MAGIC0;
  rxHdrIdx = 0; rxPayloadIdx = 0; rxChunkIdx = 0; rxChunkLen = 0;
  // R191af: 换台重置 AV 时间戳诊断，重新记录本台首帧
  firstVideoPts = 0; firstAudioPts = 0; avPtsLogged = false;
  // R191bb: 每次进入/换台重建 pts 时间轴，新流不沿用上一台基准。
  avSyncReset();
  rxDue = 0;
  // R191e: 基准必须是"现在"。超时判断是 millis()-rxDeadline > 4000，
  // 设成 millis()+4000 会让差值下溢、进入即误判超时（0 帧退出）。
  rxDeadline = millis();
  reconnectAt = 0;
  // R191bk: 换台/进入时清无信号状态，允许新台重新尝试（否则会一直停在提示上）。
  dataSinceConn = 0;
  emptyTimeouts = 0;
  tvNoSignal = false;
  httpHeadersDone = false;
  // R191ba: 先让外部 MP3 解码器就绪再开收流（见下方 connectVideo 调用），
  // 保证首个音频块到期时 audio.feedExternalMP3 已经能写入。

  // R191x: 视频 1:1 画在右侧 300x170 框内，280x158 居中于 (30,6)。
  // 先把整个可用区 298x168 填成背景等首帧；左菜单/视频框由 Menu 画到 sprite，
  // 帧由 netTvTick 在 pushSprite 之后直刷 tft 覆盖。
  frameGapMs = 0;
  panelRefresh = millis();
  tft.fillRect(TV_CLEAR_X, TV_CLEAR_Y, TV_CLEAR_W, TV_CLEAR_H, TH.bg);

  // R191p: 单连接复用模式 —— 音频随 /av 流一起收，不再单独连音频 URL。
  // 让音频库进入外部喂数据状态；收到 MP3 块时由 pumpFrameNB 直接喂进去。
  // R191j: 保留 tvActive 标志，避免任何残留的 WiFi 重启链影响视频 socket。
  netRadioSetTvActive(true);
  // R191ae: 首次进入才完整初始化 I2S+decoder；换台只做轻量复位（清 InBuff +
  // decoder DSP 状态），绝不重新 stopSong()/destroy_decoder()——后者要等
  // audioTask 的解码锁 1000ms（实测循环阻塞 1109~1495ms），超时还会让上一台的
  // Huffman/IMDCT 状态串进新频道，报 invalid Huffman code words 而破音/卡顿。
  bool extOk;
  if(switching)
  {
    netRadioResetExternalMP3();
    extOk = true;
    sysLog("tv", "换台 轻量复位（无锁）");
  }
  else
  {
    extOk = netRadioBeginExternalMP3();
  }
  connectVideo();   // R191ba: 解码器就绪后才开收流，避免首块被丢
  sysLog("tv", "进入 单连接%s 外部音频=%d", videoUrl, extOk ? 1 : 0);
  return true;
}

void netTvExit()
{
  active = false;
  clientConnected = false;
  // R191az: 退出电视清视频延迟队列（与音频侧 netRadioEndExternalMP3 对应）。
  tvVDelayClear();
  avSyncReset();   // R191bb: 退出也重建时间轴，下次进入从首包重新对齐
  // R191w: 退出时两个都停——释放 TLS 上下文占用的堆（mbedTLS 握手缓存不小）。
  plainClient.stop();
  secureClient.stop();
  // R191j: clear TV audio marker BEFORE stopping, so later radio/stream
  // playback regains the normal "reboot Wi-Fi" reconnect behaviour.
  netRadioSetTvActive(false);
  // R191p: 结束外部喂数据流（清理 decoder，恢复正常电台播放路径）。
  netRadioEndExternalMP3();
  // R682: 退出电视即释放电视专用 PSRAM（帧缓冲/延迟队列），空闲时不再固定占用。
  tvFreeBuffers();
  sysLog("tv", "退出 %lu 帧", (unsigned long)frames);
}

bool netTvActive() { return active; }
bool netTvScreenOff() { return screenOff; }

void netTvWakePanel()
{
  screenOff = false;
  lastInputAt = millis();
  ledcWrite(PIN_LCD_BL, currentBrt);
}

void netTvRotate(int16_t enc)
{
  lastInputAt = millis();
  if(screenOff) { netTvWakePanel(); return; }
  // Placeholder: channel switching will be wired when the stream exposes a
  // playlist. For now rotating just keeps the panel awake.
}

// R191ag: 从 JPEG 的 SOF 标记读原始宽高（baseline/progressive 兼容）。
// 只扫 marker、不解码，几十微秒。用于自适应居中，避免写死坐标。
static bool jpegSize(const uint8_t *d, size_t n, int &w, int &h)
{
  if(n < 4 || d[0] != 0xFF || d[1] != 0xD8) return false;  // 必须有 SOI
  size_t i = 2;
  while(i + 9 < n)
  {
    if(d[i] != 0xFF) { i++; continue; }
    uint8_t m = d[i + 1];
    if(m == 0xD8 || m == 0x01 || (m >= 0xD0 && m <= 0xD7)) { i += 2; continue; } // SOI/TEM/RST
    if(m == 0xD9 || m == 0xDA) break;                        // EOI/SOS: SOF 一定在 SOS 前
    if(i + 4 > n) break;
    uint16_t seglen = ((uint16_t)d[i + 2] << 8) | d[i + 3];
    if(seglen < 2) break;
    // SOF0/1/2/3/5/6/7/9/10/11/13/14/15（排除 DHT=C4、JPG=C8、DAC=CC）
    bool isSof = (m >= 0xC0 && m <= 0xCF) && m != 0xC4 && m != 0xC8 && m != 0xCC;
    if(isSof)
    {
      h = ((int)d[i + 5] << 8) | d[i + 6];
      w = ((int)d[i + 7] << 8) | d[i + 8];
      return w > 0 && h > 0;
    }
    i += 2 + seglen;
  }
  return false;
}

// R191ag: 等比 fit 到视频框并居中。只缩不放（scale<=1）以避开软件放大卡顿。
// 缩放比传给 drawJpg 的 scale_x/scale_y；maxWidth/maxHeight 传 0 表示不额外裁剪
// （drawJpg 内部会按 w*zoom 限制实际绘制区）。
static void computeVideoPlacement()
{
  int w = 0, h = 0;
  tvScale = 1.0f;
  if(jpegSize(drawBuf, drawLen, w, h))
  {
    if(w > TV_FRAME_W || h > TV_FRAME_H)
    {
      float sx = (float)TV_FRAME_W / w;
      float sy = (float)TV_FRAME_H / h;
      tvScale = (sx < sy) ? sx : sy;   // 等比 fit，绝不放大
    }
    int dw = (int)(w * tvScale + 0.5f);
    int dh = (int)(h * tvScale + 0.5f);
    tvDrawX = TV_FRAME_X + (TV_FRAME_W - dw) / 2;
    tvDrawY = TV_FRAME_Y + (TV_FRAME_H - dh) / 2;
  }
  else
  {
    // 解析失败兜底：按框左上角 1:1 画（旧行为），绝不猜尺寸去缩放。
    tvDrawX = TV_FRAME_X;
    tvDrawY = TV_FRAME_Y;
  }
}

// R191q: 把当前已解出的 JPEG 帧画到右侧 280x170 视频框内（自适应居中）。
// 主循环在每次 sprite pushSprite 之后调用一次，确保 UI 重绘不会盖住视频。
void netTvRedraw()
{
  // R191bk: 无信号时视频区改画提示，不画旧帧、不再让界面空转。
  if(!active || screenOff) return;
  if(tvNoSignal)
  {
    tft.setTextDatum(MC_DATUM);
    tft.setTextColor(TH.menu_item, TH.bg);
    tft.drawString("无信号", TV_FRAME_X + TV_FRAME_W / 2,
                   TV_FRAME_Y + TV_FRAME_H / 2 - 12, FONT_SMALL);
    tft.drawString("请换台", TV_FRAME_X + TV_FRAME_W / 2,
                   TV_FRAME_Y + TV_FRAME_H / 2 + 12, FONT_SMALL);
    return;
  }
  // R191n: 只画"已收完整"的 drawBuf。frameBuf 此刻可能正被下一帧写入，
  // 拿它 drawJpg 会画出半张残图 —— 就是用户看到的打闪。
  if(!drawBuf || drawLen < 64) return;
  // R191ag: drawJpg 第 5/6 参 maxWidth/maxHeight=0 不裁剪；第 9/10 参 scale_x/y
  // 传等比缩放比（<=1）。drawJpg 内部按 w*zoom 限制绘制宽高，DCT 缩小时很快。
  uint32_t t0 = millis();
  tft.drawJpg(drawBuf, drawLen, tvDrawX, tvDrawY, 0, 0, 0, 0, tvScale, tvScale);
  // R191u 诊断：确认 535ms 是否来自 drawJpg 软解（>150ms 才打，避免刷屏）。
  uint32_t dt = millis() - t0;
  if(dt > 150) sysLog("tv", "drawJpg %lums len=%u scale=%.2f",
                      (unsigned long)dt, (unsigned)drawLen, tvScale);
}

// R191o: 整屏重画时 drawTvPlayerPane 会把视频区填成背景再 pushSprite，
// 物理屏会黑一瞬（用户看到的"打闪"）。让 Menu 在 push 之前把当前完整帧
// 直接画进 sprite，pushSprite 推上去的就是带画面的图，彻底消除黑块。
void netTvPaintSprite()
{
  // R191bk: 无信号时视频区改画提示，不画旧帧、不再让界面空转。
  if(!active || screenOff) return;
  if(tvNoSignal)
  {
    spr.setTextDatum(MC_DATUM);
    spr.setTextColor(TH.menu_item, TH.bg);
    spr.drawString("无信号", TV_FRAME_X + TV_FRAME_W / 2,
                   TV_FRAME_Y + TV_FRAME_H / 2 - 12, FONT_SMALL);
    spr.drawString("请换台", TV_FRAME_X + TV_FRAME_W / 2,
                   TV_FRAME_Y + TV_FRAME_H / 2 + 12, FONT_SMALL);
    return;
  }
  if(!drawBuf || drawLen < 64) return;
  // R191ag: sprite 内与物理屏 netTvRedraw 同址同缩放（自适应居中）。
  spr.clearClipRect();   // 列表页跑马灯可能留下裁剪区，视频是整框不能有裁剪
  spr.drawJpg(drawBuf, drawLen, tvDrawX, tvDrawY, 0, 0, 0, 0, tvScale, tvScale);
}

// Pump the stream non-blockingly. Called from loop() while CMD_NETTV is
// active. Never waits for missing bytes: consumes at most MAX_BYTES_PER_TICK
// already buffered, checks a deadline between calls, and returns immediately
// when the host is not streaming. This is what keeps loop() under the 5 s Task
// WDT even before the transcoder is running (issue #2 behind the "reboot").
bool netTvTick()
{
  if(!active) return false;
  // R191bk: 已判无信号 -> 不收流、不重连，等用户换台（换台会清 tvNoSignal）。
  if(tvNoSignal) return false;
  // R191ba: 熄屏仍收流（音频按 pts 继续播、视频帧丢弃不画），
  // 旧版直接 return 会停收，亮屏后一次性补收造成音画错位。
  const bool blanked = screenOff;

  if(!clientConnected || !client->connected())
  {
    connectVideo();
    return false;
  }

  // No frame for too long: drop the socket, retry on a later tick.
  if(millis() - rxDeadline > RX_DEADLINE_MS)
  {
    // R191bk: 区分「播放中偶发断流」和「连上却一帧都没有」。后者多为上游
    // 404 / 非法 key，无限重连只会让界面一直转圈，用户以为死机。
    if(dataSinceConn == 0) emptyTimeouts++;
    else                   emptyTimeouts = 0;
    const bool giveUp = (emptyTimeouts >= NO_SIGNAL_RETRIES);
    if(giveUp)
      sysLog("tv", "无信号：本频道无码流，停止重连（换台可重试）");
    else
      sysLog("tv", "收流超时，重连");
    client->stop();
    clientConnected = false;
    frameLen = 0;
    drawLen = 0;                       // R191ba: 丢掉上一路残帧
    phase = RX_WAIT_MAGIC0;
    rxHdrIdx = 0; rxPayloadIdx = 0; rxChunkIdx = 0; rxChunkLen = 0;
    rxDue = 0;
    // R191ba: 重连必须清两条队列 + 复位解码器 + 重建 pts 时间轴。
    // 旧版只 stop socket，InBuff / drawBuf / 两条队列的旧数据会和新流混播。
    tvVDelayClear();
    netRadioResetExternalMP3();
    avSyncReset();
    if(giveUp)
    {
      // R191bk: 不再排重连冷却；netTvStart() 换台时会清 tvNoSignal 重新尝试。
      tvNoSignal = true;
      reconnectAt = 0;
      return true;                    // 请求重绘，画出「无信号 / 请换台」
    }
    // R191c: 断开后进入冷却，别让下一个 tick 立刻重连——否则推流端没起来时
    // 会陷入 stop/connect 高频循环，正是 pbuf 被踩坏、系统 panic 的诱因。
    reconnectAt = millis() + RECONNECT_MS;
    return false;
  }

  // Consume HTTP response headers, then multipart headers, non-blockingly.
  // A partial line simply waits for the next tick -- no sleeping.
  if(!httpHeadersDone)
  {
    if(skipHeadersNB()) httpHeadersDone = true;
    return false;
  }
  // Multipart glue between frames also ends with a blank line. We do not
  // strictly need to parse it -- pumpFrameNB hunts FF D8 through the text --
  // so just drain any header bytes here without blocking.
  const bool newFrame = pumpFrameNB();
  if(newFrame)
  {
    rxDeadline = millis();            // 流存活心跳只看收流，与延迟画无关
    dataSinceConn++;                  // R191bk: 视频帧也算「本连接有数据」
  }

  // R191bb: 音频队列每 tick 驱动（旧版只靠新音频块到达时查到期，
  // 网络一静默队列里的到期块就没人喂，声音会整段停住）。
  netRadioPumpExternalMP3();

  if(blanked) return false;             // 熄屏：收流照做，但不入队不画屏

  // R191bb: 所有帧都入队做 jitter buffer，due 来自 pts 统一时间轴；
  // 用户正偏移仍按原语义叠加（加=画面相对声音变慢＝音频等效提前）。
  // 迟到超过 AV_LATE_MS 的帧直接丢，不再堆积追赶，治 R7 繁忙态累积漂移。
  const int offDeci = netRadioAudioOffset();
  const int32_t vDelayMs = offDeci > 0 ? (int32_t)offDeci * 100 : 0;
  if(newFrame && frameLen < FRAME_CAP && tvVDelayBuf)
  {
    const uint32_t due = avPendingDue + (uint32_t)vDelayMs;
    if((int32_t)(millis() - due) <= (int32_t)AV_LATE_MS)
      tvVDelayEnqueue(frameBuf, (uint32_t)frameLen, due);
    else
      avLateVideo++;
  }

  const uint32_t nowMs = millis();
  const uint8_t *src = nullptr;
  uint32_t srcLen = 0;
  uint32_t srcDue = 0;
  while(tvVDelayTail != tvVDelayHead &&
        (int32_t)(nowMs - tvVDelayChunks[tvVDelayTail].due) >= 0)
  {
    src = tvVDelayBuf + tvVDelayChunks[tvVDelayTail].off;
    srcLen = tvVDelayChunks[tvVDelayTail].len;
    srcDue = tvVDelayChunks[tvVDelayTail].due;
    tvVDelayDropOldest();            // 连续到期只画最新一帧
  }
  // PSRAM 队列没分配到时退化为直画，保证不黑屏
  if(!tvVDelayBuf && newFrame && frameLen < FRAME_CAP)
  {
    src = frameBuf;
    srcLen = (uint32_t)frameLen;
    srcDue = avPendingDue;
  }
  if(!src) return false;               // 无到期帧且无新帧，本轮不画
  if((int32_t)(nowMs - srcDue) > (int32_t)AV_LATE_MS)
  {
    avLateVideo++;                    // 最新帧也迟到太多：整批跳过，快进追帧
    return false;
  }

  // R191n: 只画"已收完整"的帧。提交到 drawBuf（收流/显示分离），之后无论
  // 收流进行到哪，屏上永远是完整帧。
  // R521（代码审查 M6）：PSRAM 分配失败时 drawBuf 可能为 NULL，此前 memcpy
  // 直接解引用会崩。这里先校验，分配失败就跳过提交（绘制侧已有 !drawBuf 保护）。
  if(!drawBuf) return false;
  memcpy(drawBuf, src, srcLen);
  drawLen = srcLen;
  computeVideoPlacement();   // R191ag: 新帧到手即算居中缩放，tft/sprite 共用

  // R191h: 分栏——视频只刷右侧视频区，左侧菜单框由 drawTvFullscreen 负责，
  // 二者 x 范围不重叠（视频从 x=21 起），所以视频绘制不会盖掉左框。服务端输出 298x168，
  // 这里 1:1 绘制（maxWidth=maxHeight=0 = 按 JPEG 原尺寸），不缩放更快。
  netTvRedraw();
  frames++;
  // 帧间隔 EMA：首帧跳过（lastFrameAt=0 时差值无意义）。
  if(lastFrameAt)
  {
    uint32_t gap = millis() - lastFrameAt;
    if(gap < 2000) frameGapMs = frameGapMs ? (frameGapMs * 3 + gap) / 4 : gap;
  }
  lastFrameAt = millis();
  // R191i: 不要在这里把 httpHeadersDone 置回 false！旧写法让每帧之后整整一个
  // tick 只调 skipHeadersNB 跳 multipart header、一帧都不画。实际上 pumpFrameNB
  // 的 RX_WAIT_SOI 阶段 hunt-FF-D8 会跳过所有 --boundary/Content-Type 文本，
  // 根本不需要再跳一次。httpHeadersDone 只在 connectVideo() 新连接时置 false
  // （跳真正的 HTTP 响应头）。这一处是 25fps 被拖成 11fps 的主因之一。
  // R191k: 不再画左栏信息栏——TV 播放现在是网络播放的「正在播放」窗口，
  // 边框与标题由 Menu 的 sprite 绘制，视频只刷 PANE 区，互不覆盖。
  return true;                       // request a redraw tick / input poll
}
