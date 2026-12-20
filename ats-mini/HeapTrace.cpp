#include "HeapTrace.h"
#include "NetRadio.h"   // R647: /heap 页显示 netRadioTask 栈高水位（M1）

#include <esp_heap_caps.h>
#include <esp_attr.h>     // R618: RTC_NOINIT_ATTR 临时开关（掉电丢失）
#include <stdio.h>
#include <stdarg.h>
#include <string.h>

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

// ——————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
// R618: 运行时开关。登记簿从"编译期静态数组(约7KB BSS, 不勾也占)"改为"勾选才从内部 SRAM malloc"。
// 关闭态所有函数纯透传，零额外内存、行为与 b584 完全一致。开关存 RTC 临时区，不进 NVS/备份。
// ——————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————————
#define HT_RTC_MAGIC 0x48545452ul  // "HTTR"
RTC_NOINIT_ATTR static uint32_t htRtcMagic;
RTC_NOINIT_ATTR static uint32_t htRtcFlag;

bool htRtcOn()
{
  return (htRtcMagic == HT_RTC_MAGIC) && (htRtcFlag != 0);
}

void htRtcSet(bool on)
{
  htRtcFlag = on ? 1 : 0;
  htRtcMagic = HT_RTC_MAGIC;  // 仅 Web 勾选写这里；永不写 NVS/备份
}

static bool s_htEnabled = false;  // 当前是否真正启用（登记簿已分配）

bool htEnabled()
{
  return s_htEnabled;
}

// 登记簿（原静态数组 → 运行时内部堆分配）。HT_SLOTS=512 够记常驻大头。
static constexpr int HT_SLOTS = 512;
struct HtEntry {
  void   *ptr;
  size_t  size;
  uint8_t tag;
  uint8_t capIdx;   // 0 = internal, 1 = spiram
  bool    used;
};
struct HtStat {
  size_t   cur[2];
  size_t   peak[2];
  uint32_t count[2];
  uint32_t allocs[2];
};
static HtEntry *htEntries = nullptr;  // 约 6144B，勾选才 malloc
static HtStat  *htStats   = nullptr;  // 约  960B，勾选才 malloc
static portMUX_TYPE htMux = portMUX_INITIALIZER_UNLOCKED;
static uint32_t htOverflow = 0;
static uint32_t htUntrackedFree = 0;
// R647 审查修复：M17 —— 空闲槽游标：登记查找从 hint 起最多转一圈（命中即
// 前移），释放时把槽位记成下次优先复用位置。稳定态 O(1~2)，不再每次
// taskENTER_CRITICAL 关中断从 0 全扫 512 槽。登记簿溢出语义不变（满圈
// 扫不到仍计 htOverflow）。始终在 htMux 临界区内读写，无并发问题。
static int s_freeHint = 0;

// R560: 逐模块堆统计实现。见 HeapTrace.h 的设计说明。
// 表容量/登记簿结构见文件顶部（R618 改为运行时内部堆分配）。
static const char *const kTagNames[HT_COUNT] = {
  "未归类",            // HT_UNKNOWN
  "电台台表",          // HT_STATION_TABLE
  "蜻蜓台表",          // HT_QT_FM_TABLE
  "音频延迟队列",      // HT_AUDIO_DELAY
  "视频延迟队列",      // HT_VIDEO_DELAY
  "视频帧/绘制缓冲",   // HT_VIDEO_FRAME
  "显示sprite",        // HT_DISPLAY_SPRITE
  "截图缓冲",          // HT_SCREENSHOT
  "日志环",            // HT_SYSLOG
  "TLS 连接缓冲",      // HT_TLS
  "AAC解码工作区",     // HT_AAC
  "音频InBuff(常驻)",  // HT_AUDIO_INBUF
  "播客数据",          // HT_PODCAST
  "网盘目录列表",      // HT_NETSHARE
  "网络连接条目",      // HT_CONNECTION
  "收藏夹",            // HT_FAVORITES
  "存储电台槽位",      // HT_MEMORIES
  "频率扫描",          // HT_SCAN
  "Web页面缓冲",       // HT_CONFIG_PAGE
  "其他小块",          // HT_MISC
};

const char *htTagName(HeapTag tag)
{
  if(tag >= HT_COUNT) return("?");  // R618: tag 是 uint8_t 恒≥0，去掉 <0 比较消 -Wtype-limits 告警
  return kTagNames[tag];
}

static inline int capIndex(uint32_t caps)
{
  return (caps & MALLOC_CAP_SPIRAM) ? 1 : 0;
}

static void htAdd(HeapTag tag, int ci, size_t size)
{
  HtStat &s = htStats[tag];
  s.cur[ci] += size;
  s.count[ci]++;
  s.allocs[ci]++;
  if(s.cur[ci] > s.peak[ci]) s.peak[ci] = s.cur[ci];
}

static void htRemove(HeapTag tag, int ci, size_t size)
{
  HtStat &s = htStats[tag];
  if(s.cur[ci] >= size) s.cur[ci] -= size; else s.cur[ci] = 0;
  if(s.count[ci]) s.count[ci]--;
}

// R618: 运行时启用——从内部 SRAM 分配登记簿（约7KB），仅勾选时调用一次。
// 分配失败保持关闭态（纯透传），绝不因调试钩子让播放受影响。
void htSetEnabled(bool on)
{
  if(on == s_htEnabled) return;
  if(on)
  {
    HtEntry *e = (HtEntry *)heap_caps_malloc(sizeof(HtEntry) * HT_SLOTS, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    HtStat  *s = (HtStat  *)heap_caps_malloc(sizeof(HtStat)  * HT_COUNT, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if(!e || !s)
    {
      if(e) heap_caps_free(e);
      if(s) heap_caps_free(s);
      return;  // 保持关闭：内部堆不够时不占、不崩
    }
    memset(e, 0, sizeof(HtEntry) * HT_SLOTS);
    memset(s, 0, sizeof(HtStat)  * HT_COUNT);
    s_freeHint = 0;   // R647(M17): 新登记簿全空，游标复位到 0
    htEntries = e;
    htStats = s;
    htOverflow = htUntrackedFree = 0;
    s_htEnabled = true;
  }
  else
  {
    // 运行期关闭：先释放登记簿（内部堆），再关开关。htEntry 里记的指针都只是账，
    // 绝非所有权，free 登记簿不会碰被统计的真实缓冲。
    if(htEntries) { heap_caps_free(htEntries); htEntries = nullptr; }
    if(htStats)   { heap_caps_free(htStats);   htStats   = nullptr; }
    s_htEnabled = false;
  }
}

void *htMalloc(HeapTag tag, size_t size, uint32_t caps)
{
  void *p = heap_caps_malloc(size, caps);
  if(!p || !s_htEnabled) return p;  // R618: 关闭态纯透传
  int ci = capIndex(caps);
  taskENTER_CRITICAL(&htMux);
  bool logged = false;
  // R647 审查修复：M17 —— 空闲槽从 s_freeHint 起转一圈找，命中后游标前移。
  for(int k = 0; k < HT_SLOTS; k++) {
    const int i = (s_freeHint + k) % HT_SLOTS;
    if(!htEntries[i].used) {
      htEntries[i].ptr = p;
      htEntries[i].size = size;
      htEntries[i].tag = (uint8_t)tag;
      htEntries[i].capIdx = (uint8_t)ci;
      htEntries[i].used = true;
      s_freeHint = (i + 1) % HT_SLOTS;
      logged = true;
      break;
    }
  }
  if(logged) htAdd(tag, ci, size); else htOverflow++;
  taskEXIT_CRITICAL(&htMux);
  return p;
}

void *htCalloc(HeapTag tag, size_t n, size_t size, uint32_t caps)
{
  void *p = heap_caps_calloc(n, size, caps);
  if(!p || !s_htEnabled) return p;  // R618: 关闭态纯透传
  int ci = capIndex(caps);
  size_t total = n * size;
  taskENTER_CRITICAL(&htMux);
  bool logged = false;
  // R647 审查修复：M17 —— 同 htMalloc：从 s_freeHint 起转一圈找空闲槽。
  for(int k = 0; k < HT_SLOTS; k++) {
    const int i = (s_freeHint + k) % HT_SLOTS;
    if(!htEntries[i].used) {
      htEntries[i].ptr = p;
      htEntries[i].size = total;
      htEntries[i].tag = (uint8_t)tag;
      htEntries[i].capIdx = (uint8_t)ci;
      htEntries[i].used = true;
      s_freeHint = (i + 1) % HT_SLOTS;
      logged = true;
      break;
    }
  }
  if(logged) htAdd(tag, ci, total); else htOverflow++;
  taskEXIT_CRITICAL(&htMux);
  return p;
}

void htTrack(void *ptr, size_t size, uint32_t caps, HeapTag tag)
{
  if(!ptr) return;
  if(!s_htEnabled) return;  // R618: 关闭态不记账
  int ci = capIndex(caps);
  taskENTER_CRITICAL(&htMux);
  bool logged = false;
  // R647 审查修复：M17 —— 同 htMalloc：从 s_freeHint 起转一圈找空闲槽。
  for(int k = 0; k < HT_SLOTS; k++) {
    const int i = (s_freeHint + k) % HT_SLOTS;
    if(!htEntries[i].used) {
      htEntries[i].ptr = ptr;
      htEntries[i].size = size;
      htEntries[i].tag = (uint8_t)tag;
      htEntries[i].capIdx = (uint8_t)ci;
      htEntries[i].used = true;
      s_freeHint = (i + 1) % HT_SLOTS;
      logged = true;
      break;
    }
  }
  if(logged) htAdd(tag, ci, size); else htOverflow++;
  taskEXIT_CRITICAL(&htMux);
}

void htTrackStatic(HeapTag tag, size_t size, uint32_t caps)
{
  if(!s_htEnabled) return;  // R618: 关闭态不记账
  taskENTER_CRITICAL(&htMux);
  htAdd(tag, capIndex(caps), size);
  taskEXIT_CRITICAL(&htMux);
}

// R569: 音频库 AudioBuffer::init() 回调（extern "C"）。只登记，不接管释放。
extern "C" void htAudioBufferTrack(void *ptr, size_t size)
{
  if(!ptr) return;
  htTrack(ptr, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, HT_AUDIO_INBUF);
}

// R683: AudioBuffer::release() 归还 InBuff 时销账，避免统计里留着幽灵占用。
extern "C" void htAudioBufferUntrack(void *ptr)
{
  if(!ptr) return;
  htUntrack(ptr);
}

void htUntrack(void *ptr)
{
  if(!ptr || !s_htEnabled) return;  // R618: 关闭态不记账
  taskENTER_CRITICAL(&htMux);
  for(int i = 0; i < HT_SLOTS; i++) {
    if(htEntries[i].used && htEntries[i].ptr == ptr) {
      htRemove((HeapTag)htEntries[i].tag, htEntries[i].capIdx, htEntries[i].size);
      htEntries[i].used = false;
      // R647 审查修复：M17 —— 释放的槽位记为下次分配的优先复用位置。
      s_freeHint = i;
      break;
    }
  }
  taskEXIT_CRITICAL(&htMux);
}

void htFree(void *ptr)
{
  if(!ptr || !s_htEnabled) {  // R618: 关闭态纯透传
    if(ptr) heap_caps_free(ptr);
    return;
  }
  taskENTER_CRITICAL(&htMux);
  bool found = false;
  for(int i = 0; i < HT_SLOTS; i++) {
    if(htEntries[i].used && htEntries[i].ptr == ptr) {
      htRemove((HeapTag)htEntries[i].tag, htEntries[i].capIdx, htEntries[i].size);
      htEntries[i].used = false;
      // R647 审查修复：M17 —— 释放的槽位记为下次分配的优先复用位置。
      s_freeHint = i;
      found = true;
      break;
    }
  }
  if(!found) htUntrackedFree++;
  taskEXIT_CRITICAL(&htMux);
  heap_caps_free(ptr);
}

// 追加一行到报告缓冲
static void htAppend(char *buf, size_t cap, size_t &len, const char *fmt, ...)
{
  if(len >= cap - 1) return;
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(buf + len, cap - len, fmt, ap);
  va_end(ap);
  if(n > 0) len += (size_t)n;
  if(len > cap - 1) len = cap - 1;
  buf[len] = 0;
}

size_t htReport(char *buf, size_t cap)
{
  if(!buf || cap < 2) return 0;
  if(!s_htEnabled)
  {
    snprintf(buf, cap,
      "=== 堆占用逐模块统计 ===\n"
      "堆统计调试钩子未启用。\n"
      "启用步骤：Web「设置」页「调试」组勾选「堆统计调试钩子」→ 点「保存并重启」\n"
      "（设置先写设备，约 2 秒后自动软件重启，约 10 秒后回来）→ 重新访问 /heap。\n"
      "务必软件重启，不要断电：开关存 RTC，断电或重刷固件即丢失。\n"
      "仅调试用：启用后占约7KB内部SRAM；查完记得取消勾选并再次「保存并重启」关掉。\n");
    return strlen(buf);
  }
  size_t len = 0;
  buf[0] = 0;

  // 拷统计快照后再格式化，避免在 critical section 里做 snprintf
  HtStat snap[HT_COUNT];
  uint32_t overflow, untrackedFree;
  taskENTER_CRITICAL(&htMux);
  memcpy(snap, htStats, sizeof(htStats));
  overflow = htOverflow;
  untrackedFree = htUntrackedFree;
  taskEXIT_CRITICAL(&htMux);

  multi_heap_info_t hi, hp;
  heap_caps_get_info(&hi, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  heap_caps_get_info(&hp, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);

  // 已登记（打 tag）的合计，用于反推未归类差额
  size_t taggedInt = 0, taggedSpi = 0;
  for(int t = 0; t < HT_COUNT; t++) {
    taggedInt += snap[t].cur[0];
    taggedSpi += snap[t].cur[1];
  }
  size_t sysInt = hi.total_allocated_bytes;
  size_t sysSpi = hp.total_allocated_bytes;
  size_t freeInt = taggedInt > sysInt ? 0 : sysInt - taggedInt;
  size_t freeSpi = taggedSpi > sysSpi ? 0 : sysSpi - taggedSpi;

  htAppend(buf, cap, len, "=== 堆占用逐模块统计 ===\n");
  htAppend(buf, cap, len, "固件 %s\n", "ats-mini-cn-net");
  htAppend(buf, cap, len, "\n[系统总量]\n");
  // R572: 补 multi_heap_info_t 官方 7 字段中此前漏掉的 3 个：
  //   minimum_free_bytes = 生命周期最低空闲水位（判断有没有吃到危险线，关键）
  //   free_blocks / total_blocks = 空闲块数 / 总块数（判断碎片程度）
  // 只改报告输出，不改任何堆分配行为。
  htAppend(buf, cap, len, "内部堆 已用%.1fKB 空闲%.1fKB 最大连续%.1fKB 分配块%u 最低空闲%.1fKB 空闲块%u 总块%u\n",
           hi.total_allocated_bytes / 1024.0, hi.total_free_bytes / 1024.0,
           hi.largest_free_block / 1024.0, (unsigned)hi.allocated_blocks,
           hi.minimum_free_bytes / 1024.0, (unsigned)hi.free_blocks,
           (unsigned)hi.total_blocks);
  htAppend(buf, cap, len, "PSRAM  已用%.1fKB 空闲%.1fKB 最大连续%.1fKB 分配块%u 最低空闲%.1fKB 空闲块%u 总块%u\n",
           hp.total_allocated_bytes / 1024.0, hp.total_free_bytes / 1024.0,
           hp.largest_free_block / 1024.0, (unsigned)hp.allocated_blocks,
           hp.minimum_free_bytes / 1024.0, (unsigned)hp.free_blocks,
           (unsigned)hp.total_blocks);

  htAppend(buf, cap, len, "\n[打tag模块] 当前/峰值/块数/累计次数\n");
  htAppend(buf, cap, len, "%-16s %10s %10s %10s %10s\n",
           "模块", "内部当前", "内部峰值", "PS当前", "PS峰值");
  for(int t = 1; t < HT_COUNT; t++) {
    if(snap[t].cur[0] == 0 && snap[t].cur[1] == 0 &&
       snap[t].peak[0] == 0 && snap[t].peak[1] == 0) continue;  // 没用过的 tag 不显示
    htAppend(buf, cap, len, "%-16s %8.1fK %8.1fK %8.1fK %8.1fK\n",
             kTagNames[t],
             snap[t].cur[0] / 1024.0, snap[t].peak[0] / 1024.0,
             snap[t].cur[1] / 1024.0, snap[t].peak[1] / 1024.0);
  }

  htAppend(buf, cap, len, "\n[未归类差额 = 系统已用 - 打tag合计]\n");
  htAppend(buf, cap, len, "内部堆未归类 %.1fKB（栈/lwIP/库内部alloc/BSS，无法逐笔归因）\n", freeInt / 1024.0);
  htAppend(buf, cap, len, "PSRAM未归类  %.1fKB（同上，含tag之外的大块）\n", freeSpi / 1024.0);
  htAppend(buf, cap, len, "\n登记簿满未记 %u 次; 未配对free %u 次\n", overflow, untrackedFree);
  htAppend(buf, cap, len, "说明: '打tag模块'是板子实时实测; '未归类'是差额推算, 非逐笔实测.\n");

  // R561: 逐任务栈高水位（板子实测）。内部堆大头是任务栈，之前只能源码推算。
  // vTaskList 输出: 名字/状态/优先级/剩余栈(bytes, 因 StackType_t=uint8_t)/序号。
  // 用一个独立 PSRAM 缓冲收集，避免污染报告的 8KB buffer 布局。
  htAppend(buf, cap, len, "\n[逐任务栈 — 板子实测, vTaskList]\n");
  htAppend(buf, cap, len, "格式: 名字 状态 优先级 剩余栈(字节) 序号\n");
  // R647 审查修复：M1 —— 栈水位遥测补一行：netRadioTask 高水位直读。
  // 单位是字节（ESP-IDF 的 StackType_t=uint8_t，返回值即字节，勿按 word
  // 换算）；0 = 解码任务尚未创建。R579 把该任务栈砍到 9216 字节后一直
  // 缺一个实测水位入口，vTaskList 表只在任务存活时列出，这里保证总能看。
  htAppend(buf, cap, len, "netRadioTask 栈高水位(字节, 0=任务未启动): %u\n",
           (unsigned)netRadioTaskStack());
  char *taskBuf = (char *)heap_caps_malloc(3072, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if(!taskBuf) taskBuf = (char *)malloc(3072);
  if(taskBuf) {
    taskBuf[0] = 0;
    vTaskList(taskBuf);
    htAppend(buf, cap, len, "%s", taskBuf);
    free(taskBuf);
  } else {
    htAppend(buf, cap, len, "(无内存生成任务栈表)\n");
  }
  return len;
}
