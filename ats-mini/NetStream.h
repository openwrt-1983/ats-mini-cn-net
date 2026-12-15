// Network streaming helpers: direct HTTP fetching, domestic-host detection,
// adaptive multi-lane audio streaming, speed probing and mbedTLS allocator setup.

#ifndef NET_STREAM_H
#define NET_STREAM_H

#include <Arduino.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <WiFi.h>
#include "IpWhiteList.h"

class NetStream
{
public:
  static void init();

  // Switch the global mbedTLS allocator to PSRAM as early as possible in setup().
  static void initMbedtlsPsramEarly();

  // IP whitelist based domestic-host detection, with a hostname heuristic fallback.
  static bool isDomesticHost(const char *host);

  // Lightweight TCP connect probe (connect only, no payload).
  static bool probeDirect(const char *host, uint16_t port, uint32_t timeoutMs);

  // Speed probe result: elapsed ms, or -2 on failure.
  static int speedProbe(const char *url);
  static bool saveSpeedResults(const int *ms);
  static int  loadSpeedResults(int *ms);   // minutes since last probe, -1 = unknown

  // Direct HTTP GET with manual redirect handling and an optional cancel callback.
  static int httpGet(HTTPClient &http, const char *url,
                     bool reuse = true, bool (*cancelFn)() = nullptr);

  // Adaptive multi-lane Range streaming over ordinary direct connections.
  // bitrateFn returns current bitrate (bit/s), fillFn returns input buffer level 0~100.
  static NetworkClient *openDirectAudioStream(const char *host, uint16_t port, bool ssl,
                                              uint32_t (*bitrateFn)(),
                                              uint32_t (*fillFn)() = nullptr);
  static void closeAudioStream(NetworkClient *client);

  // UI queries about the currently active audio stream.
  static int audioLanes();
  static bool audioLanesDirect();
  static bool audioLaneRangeOk();
  static const char *audioLaneRespHdr();
  static int trimAudioLanesForMemory();
};

#endif // NET_STREAM_H
