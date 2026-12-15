#ifndef NETTV_H
#define NETTV_H

#include "Common.h"
#include <Arduino.h>   // R191k: String (netTvListText)

// R191: network TV over MJPEG. The board has no hardware video decoder, so a
// companion host (tools/iptv-stream.sh) transcodes an IPTV source into a tiny
// MJPEG stream the ESP32-S3 can decode frame by frame with TJpgDec. Audio is a
// separate MP3 HTTP stream played by the existing NetRadio/Audio path.

#define NETTV_CFG_PATH "/nettv.cfg"

// The video URL is read from /nettv.cfg (four-field "group|name|video|audio"
// list, or the legacy "video,<url>" / "audio,<url>" pair). When the file is
// absent, these compiled-in defaults are used so the feature works out of the
// box against the v13.1 streamer on the same LAN.
// R191p: 单连接复用 —— 视频+音频走同一条 /av 流（一个 ffmpeg 源头对齐）。
// 默认地址对齐 v13.1 推流包（/opt/esp32-iptv、端口 6666）；仍在用旧 v12 8080
// 的机器请在 /nettv 改成实际端口并保存。
// 板子首次进入或 /nettv.cfg 不存在时直接用这两个值，导入配置页面会自动带出。
#define NETTV_DEFAULT_VIDEO "http://192.168.1.100:6666/cctv1/av"
#define NETTV_DEFAULT_AUDIO ""   // 单连接模式下音频来自 /av 流，不再单独连接

void  netTvInit();                 // boot: load config (never connects)
bool  netTvEnter();                // enter full-screen TV: start video + audio
void  netTvExit();                 // leave: stop both, free buffers
bool  netTvActive();               // true while the TV screen is live
bool  netTvTick();                 // main-loop pump: pull/decode/draw a frame
void  netTvRedraw();               // repaint current frame after sprite push
void  netTvPaintSprite();          // R191o: 把当前完整帧画进 spr，整屏重画时不留黑块
void  netTvRotate(int16_t enc);    // encoder: brightness / future channel steps
bool  netTvScreenOff();            // blanked by its own idle timer
void  netTvWakePanel();            // bring the panel back on a press

const char *netTvVideoUrl();
const char *netTvAudioUrl();
bool  netTvSetUrls(const char *video, const char *audio); // legacy single stream

// R191k: 电视台分台列表（分组 -> 频道），数据来自 Web /nettv 文本域，存 /nettv.cfg。
// 四段现行格式（音频留空，末尾 | 保留）:
//   央视|央视一套|http://192.168.1.100:6666/cctv1/av|
// 旧的两段格式（[央视] 行 + 央视一套,http://...）仍兼容读取。
// 未配置时回退到上面的默认单频道（"央视" / "网络电视"）。
int          netTvGroupCount();
const char * netTvGroupName(int g);
int          netTvGroupChannelCount(int g);
int          netTvChannelInGroup(int g, int pos);   // 返回绝对频道号
const char * netTvChannelName(int idx);
const char * netTvChannelVideo(int idx);
const char * netTvChannelAudio(int idx);
int          netTvCurrentChannel();                 // -1 = 未在放
const char * netTvNowTitle();                        // 当前播放频道名（播放窗标题）
uint32_t     fpsAvgMs();                             // 平均帧间隔 ms（播放窗帧率）
bool         netTvSetList(const char *text);         // 保存整份列表到 /nettv.cfg
String       netTvListText();                        // 回显当前列表文本
// R224：PSRAM 版文本生成器，返回 PSRAM 缓冲（调用方 free），零内部堆 String。
bool         netTvListTextTo(char **out, size_t *len);
void         netTvVideoDelayApplyOffset(int8_t offDeci); // R191az: 偏移变化同步视频延迟队列

// 用第 idx 个频道起播（读取它的两路 URL 后 enter）；-1 用默认流的兼容入口。
bool  netTvPlayChannel(int idx);
bool  netTvEnter();                                  // 兼容: 用当前 videoUrl/audioUrl

#endif // NETTV_H
