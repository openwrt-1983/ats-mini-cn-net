// NetDirect: 国内直连网络引擎（ats-mini-cn-net 纯直连版）
// 提供给 NetRadio / Podcast / EIBI / Subsonic / Menu / Web 的统一网络出口：
// 所有请求一律直连。

#ifndef NET_DIRECT_H
#define NET_DIRECT_H

#include <Arduino.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <WiFi.h>

class NetDirect
{
public:
  // 开机最早期调用（setup() 最开头）：把 mbedTLS 全局分配器切到 PSRAM。
  // 必须在任何 WiFiClientSecure / HTTPClient 调用之前。
  static void setupMbedtlsPsram();

  // 开机时调用一次：固件变更后清除过期测速结果。
  static void cleanupLegacyData();

  static const char *lastError();

  // 测速（全球通面板）：成功返回往返毫秒数，失败返回 -2。
  static int  speedProbeDirect(const char *url);
  static bool saveSpeedResults(const int *ms);   // 8 项结果落盘
  static int  loadSpeedResults(int *ms);         // 返回距上次测速分钟数，-1=未知

  // 音频透明取流（LaneStream）：对 Audio.cpp 是标准 NetworkClient 连续字节流，
  // 内部单连接透传 + 源站 Range 能力探测（UI 红叉语义）。
  // bitrateFn 返回当前码率 bit/s；fillFn 返回 Audio 输入缓冲水位 0~100，可为 nullptr。
  static NetworkClient *openAudioStream(const char *host, uint16_t port, bool ssl,
                                         uint32_t (*bitrateFn)(),
                                         uint32_t (*fillFn)() = nullptr);
  static void closeAudioStream(NetworkClient *client);

  // UI 查询：当前并发路数（无流返回 0）；源站是否支持 Range（无流返回 true）；
  // 最近一次透传流捕获的源站响应头快照（无则空串）。
  static int  audioLanes();
  static bool audioLaneRangeOk();
  static const char *audioLaneRespHdr();

  // 起播门槛堆不足时把当前音频流紧急降到 1 路释放内部堆。返回释放的连接条数。
  static int  trimAudioLanesForMemory();

  // 直连 HTTP GET，自动跟随 301/302/303/307/308（最多 4 跳）。
  // 返回最后一次 GET 的状态码（200=成功）；cancelFn 返回 true 时立即放弃（返回 -3）。
  static int  httpGetDirect(HTTPClient &http, const char *url,
                            bool reuse = true, bool (*cancelFn)() = nullptr);
};

#endif // NET_DIRECT_H
