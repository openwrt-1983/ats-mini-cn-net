#ifndef HEAP_TRACE_H
#define HEAP_TRACE_H

// R618(2026-12-13) 运行时开关，替代原 HEAP_TRACE_ENABLED 编译期宏：
//   默认关闭——登记簿不分配、htMalloc/htFree 全部纯透传给 heap_caps_*,
//   行为与加钩子前完全一致，零额外内存（跟 R582 关闭态一模一样）。
//   Web「设置」页勾选「堆统计调试钩子」→ 写 RTC 临时区（掉电丢失、软件重启保留），
//   重启由 setup 早期 htSetEnabled(htRtcOn()) 生效；**不进 NVS、不进配置备份文件**。
//   仅调试用：勾选后登记簿约 7KB 从内部 SRAM 按需 malloc，平时能不勾就不要勾。
//   历史：R563 加编译期宏 → R569 开 → R582 关 → R618 改运行时 Web 开关免重编重烧。
bool  htEnabled();            // 当前运行时是否启用（登记簿已分配）
void  htSetEnabled(bool on);  // 运行时启用/关闭：分配/释放内部堆登记簿
bool  htRtcOn();              // 读 RTC 临时开关（setup 早期用）
void  htRtcSet(bool on);      // 写 RTC 临时开关（Web 提交用，不落盘）

// R560: 堆占用逐模块统计（阿龙要求"当前内部/外部堆详细占用"）。
//
// 设计（安全优先，绝不把播放搞崩）：
//  1) 不改任何库代码、不改 malloc 实现、不装 IDF 的 trace hook（本固件的
//     CONFIG_HEAP_USE_HOOKS 是关的，用不了）。
//  2) 提供 htMalloc(tag, size, caps)：在真正分配成功后，把 (指针, tag, 大小,
//     caps) 登记进一张静态表；htFree(ptr) 销账。表容量固定，满了就只累计
//     计数、不登记指针（统计略微偏低，但绝不分配失败/崩溃）。
//  3) 没打 tag 的分配（库内部、栈、lwIP 等）拿不到，用"系统总量 - 已登记"
//     反推，标成"未归类/库"，并在报告里说明这是差额、不是实测分项。
//  4) 每个 tag 记录：当前字节、当前块数、峰值字节、累计分配次数。
//     内部堆(MALLOC_CAP_INTERNAL) 和 PSRAM(MALLOC_CAP_SPIRAM) 分开记。
//
// 用法：把某个 ps_malloc(size) 改成
//       htMalloc(HT_STATION_TABLE, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
//       对应的 free(p) 改成 htFree(p)。没配对 free 的常驻块不用改。

#include <stddef.h>
#include <stdint.h>

// tag 列表：大头优先，越细越好。
enum HeapTag : uint8_t {
  HT_UNKNOWN = 0,
  HT_STATION_TABLE,   // 网络电台台表 (NetRadio)
  HT_QT_FM_TABLE,     // 蜻蜓 FM 台表
  HT_AUDIO_DELAY,     // 音频延迟队列 1MB
  HT_VIDEO_DELAY,     // 视频延迟队列 2MB
  HT_VIDEO_FRAME,     // 视频帧缓冲/绘制缓冲
  HT_DISPLAY_SPRITE,  // LovyanGFX 整屏 sprite + 标题缓冲
  HT_SCREENSHOT,      // BMP 截图缓冲
  HT_SYSLOG,          // 日志环
  HT_TLS,             // mbedTLS / TLS 连接缓冲
  HT_AAC,             // AAC 解码器工作区
  HT_AUDIO_INBUF,     // R569: 音频库 InBuff(约2.16MB PSRAM, 首次起播分配后常驻)
  HT_PODCAST,         // 播客 items/feeds
  HT_NETSHARE,        // 网盘目录列表
  HT_CONNECTION,      // 网络连接条目 (ncBuf)
  HT_FAVORITES,       // 收藏夹
  HT_MEMORIES,        // 存储电台槽位
  HT_SCAN,            // 频率扫描
  HT_CONFIG_PAGE,     // Web 页面/配置缓冲
  HT_MISC,            // 其他打过 tag 的小块
  HT_COUNT
};

const char *htTagName(HeapTag tag);

// 带 tag 的分配。caps 传 MALLOC_CAP_* 组合；size 为请求的可用字节数。
// 分配失败返回 nullptr（与 ps_malloc 语义一致）。
void *htMalloc(HeapTag tag, size_t size, uint32_t caps);
void *htCalloc(HeapTag tag, size_t n, size_t size, uint32_t caps);

// 销账并释放。必须配对 htMalloc/htCalloc 返回的指针。
void htFree(void *ptr);

// 给"已经用别的方式分配好"的指针补登记（例如库内部返回的缓冲），
// 只记账不接管释放；对应销毁时用 htUntrack。
void htTrack(void *ptr, size_t size, uint32_t caps, HeapTag tag);
void htUntrack(void *ptr);

// 登记一个"常驻、拿不到指针或不需释放"的固定大小块（例如 LovyanGFX sprite，
// 它的缓冲由库内部 ps_malloc、外部拿不到指针）。只累加统计，不进指针表，
// 因此不能用 htFree 销账——适合开机分配一次、活到重启的缓冲。
void htTrackStatic(HeapTag tag, size_t size, uint32_t caps);

// 生成 /heap 报告。buf 由调用方提供。返回写入字节数（不含结尾 0）。
size_t htReport(char *buf, size_t cap);

#endif // HEAP_TRACE_H
