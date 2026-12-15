#include "SysLog.h"
#include "HeapTrace.h"

#include <Arduino.h>
#include <esp_attr.h>
#include <esp_heap_caps.h>
#include <esp_system.h>
#include <LittleFS.h>
#include <freertos/FreeRTOS.h>
#include <freertos/portmacro.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static char *logBuf = nullptr;
static portMUX_TYPE logMux = portMUX_INITIALIZER_UNLOCKED;
// R233: 工作环 256 条，索引要能到 255，用 uint16_t（原 uint8_t 不够）。
static uint16_t logCount = 0;
static uint16_t logNext = 0;
static int restoredCount = 0;
// Diagnostics shown by /log: total writes since boot, whether the ring is
// allocated, and how many writes the boot before a crash had.
static uint32_t logWrites = 0;
static uint32_t prevWrites = 0;
static bool logAllocFail = false;

// RTC mirror of the ring. RTC slow memory survives a panic / watchdog reset
// (only a power cycle clears it), so after a crash the lines written just
// before it can still be read from /log. The RAM ring above stays the working
// buffer: every write is copied here as well.
// R230（2026-12-03）：自愈重启（ESP.restart() = ESP_RST_SW）也算「需要保留
// 现场」——网络播放内存门槛失败会安排这种重启，之前 crashReset() 只认
// panic/watchdog，重启后日志环被清空，抓不到触发重启的那几条 net 日志，
// 排障只能靠猜。加上 ESP_RST_SW 后，这类重启也能从 /log 看到重启前现场。
#define SYSLOG_MAGIC 0x534C4F47u   // "SLOG"

typedef struct
{
  uint32_t magic;
  uint32_t writes;               // sysLog calls in the boot that owns this ring
  uint8_t count;
  uint8_t next;
  uint8_t pad[2];
  // R233: RTC 镜像固定 64 条，不随工作环 256 涨（RTC 慢内存只有 7680B）。
  char buf[SYSLOG_RTC_SLOTS][SYSLOG_LEN];
} SysLogMirror;

static RTC_NOINIT_ATTR SysLogMirror rtcLog;

static bool crashReset()
{
  switch(esp_reset_reason())
  {
    case ESP_RST_PANIC:
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT:
    case ESP_RST_CPU_LOCKUP:
      return(true);
    // R230: 软件重启也保留上一轮日志环。网络播放的自愈重启走 ESP.restart()，
    // 是 ESP_RST_SW；不认它就会把触发重启的 net 日志一起清掉，无法排障。
    // 菜单软重启 / 引脚配置变更也走这里，留着旧日志无害（新日志照常追加）。
    case ESP_RST_SW:
      return(true);
    default:
      return(false);
  }
}

// R233: RTC 镜像只有 64 条（SYSLOG_RTC_SLOTS），按时间顺序展开到 PSRAM
// 工作环的尾部，logNext 指向下一条。原来两个环同容量同索引直接 memcpy，
// 现在容量不同，必须逐条按「最旧→最新」重放，否则顺序会乱。
static void restoreRtcMirror()
{
  const uint8_t n = rtcLog.count;
  const int base = SYSLOG_SLOTS - n;   // 展开到工作环尾部
  for(int i = 0; i < n; i++)
  {
    int idx = (rtcLog.next - 1 - (n - 1 - i) + SYSLOG_RTC_SLOTS) % SYSLOG_RTC_SLOTS;
    memcpy(logBuf + (base + i) * SYSLOG_LEN, rtcLog.buf[idx], SYSLOG_LEN);
  }
  logCount = n;
  logNext = (uint16_t)(base + n);      // = SYSLOG_SLOTS，下一拍 sysLog 会取模回 0
  if(logNext >= SYSLOG_SLOTS) logNext = 0;
  restoredCount = n;
  prevWrites = rtcLog.writes;
}

static void ensureLog()
{
  if(logBuf) return;
  logBuf = (char *)htMalloc(HT_SYSLOG, SYSLOG_SLOTS * SYSLOG_LEN,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  // R220（阿龙长期规矩）：日志环只许 PSRAM，删掉内部堆回退。
  if(!logBuf) { logAllocFail = true; return; }

  const bool valid = (rtcLog.magic == SYSLOG_MAGIC) &&
                     (rtcLog.count <= SYSLOG_RTC_SLOTS) &&
                     (rtcLog.next < SYSLOG_RTC_SLOTS);
  if(valid && crashReset() && rtcLog.count > 0)
  {
    // The previous boot ended in a crash: start from its mirror so /log shows
    // what happened right up to the reset. New entries then continue on top.
    restoreRtcMirror();
  }
  else
  {
    memset(logBuf, 0, SYSLOG_SLOTS * SYSLOG_LEN);
    logCount = 0;
    logNext = 0;
    rtcLog.magic = SYSLOG_MAGIC;
    rtcLog.count = 0;
    rtcLog.next = 0;
  }
}

void sysLog(const char *tag, const char *fmt, ...)
{
  ensureLog();
  if(!logBuf) return;

  char msg[SYSLOG_LEN];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(msg, sizeof(msg), fmt, ap);
  va_end(ap);

  // R647 审查修复：M16 —— 整行（含时间戳）先在栈上组装完再进临界区。原来在
  // 自旋锁内做 snprintf + millis()，播放任务/音频库/Web 任务任一持锁格式化时
  // 另一核中断全关（正是 R237「持自旋锁+格式化」的教训）；现在临界区内只剩
  // 两次定长 memcpy（工作环 + RTC 慢内存镜像）和索引推进，日志内容格式不变。
  // 已 grep 确认 sysLog 无 ISR 调用点（编码器 ISR 只累计计数），锁外 snprintf 安全。
  char line[SYSLOG_LEN];
  snprintf(line, sizeof(line), "%lus %s %s",
           (unsigned long)(millis() / 1000), tag, msg);

  // The player task, the audio library and the web server all log; serialise
  // the slot write so two entries can never interleave inside one line.
  portENTER_CRITICAL(&logMux);
  char *slot = logBuf + logNext * SYSLOG_LEN;
  // R647 复核补充：按实际内容长度拷贝（原整块 memcpy 会把 snprintf 未写入的
  // 未初始化栈尾字节带进日志环/RTC 镜像；读取方按 \0 终止，无实际危害，
  // 但读未初始化内存应在静态检查下消除）。
  const size_t lineLen = strnlen(line, SYSLOG_LEN - 1) + 1;
  memcpy(slot, line, lineLen);
  if(lineLen < SYSLOG_LEN) memset(slot + lineLen, 0, SYSLOG_LEN - lineLen);
  // R233: 工作环 256 条索引 + RTC 镜像 64 条索引，各自独立取模。
  memcpy(rtcLog.buf[rtcLog.next], slot, SYSLOG_LEN);

  rtcLog.next = (uint8_t)((rtcLog.next + 1) % SYSLOG_RTC_SLOTS);
  if(rtcLog.count < SYSLOG_RTC_SLOTS) rtcLog.count++;
  logNext = (uint16_t)((logNext + 1) % SYSLOG_SLOTS);
  if(logCount < SYSLOG_SLOTS) logCount++;
  logWrites++;
  rtcLog.writes = logWrites;
  rtcLog.magic = SYSLOG_MAGIC;
  portEXIT_CRITICAL(&logMux);
}

int sysLogCount()
{
  return(logCount);
}

const char *sysLogLine(int index)
{
  if(!logBuf || index < 0 || index >= logCount) return("");
  const int slot = (logNext - 1 - index + SYSLOG_SLOTS * 2) % SYSLOG_SLOTS;
  return(logBuf + slot * SYSLOG_LEN);
}

// R233 两全方案：自愈重启前把整个 PSRAM 工作环写到 LittleFS 快照。
// 文件是一次性的：启动 diskInit() 后 sysLogRestoreFlash() 读回并删除。
// 死机/看门狗来不及写快照，仍靠上面 64 条 RTC 镜像兜底。
#define SYSLOG_FLASH_PATH "/syslog.snap"
#define SYSLOG_FLASH_MAGIC 0x534C4746u   // "SLGF"
#define SYSLOG_FLASH_HDR   16

void sysLogSaveFlash()
{
  if(!logBuf) return;
  File f = LittleFS.open(SYSLOG_FLASH_PATH, "w");
  if(!f) return;

  // 头部：magic / writes / count / 保留。快照写到文件后整环按「最旧→最新」
  // 顺序落盘，每行定长 SYSLOG_LEN，恢复时按同样顺序重放。
  uint32_t magic = SYSLOG_FLASH_MAGIC;
  uint32_t writes = logWrites;
  uint32_t count = logCount;
  uint32_t rsv = 0;
  f.write((uint8_t *)&magic, 4);
  f.write((uint8_t *)&writes, 4);
  f.write((uint8_t *)&count, 4);
  f.write((uint8_t *)&rsv, 4);
  // 不留雷：自旋锁里只拷 110 字节到栈，Flash 写盘在锁外做。
  // 若在临界区内 f.write()，Flash 擦写期间会卡住另一核的中断。
  // LittleFS::File 覆盖了 write(const uint8_t*, size_t)，会隐藏基类 Print 的
  // char* 重载，所以缓冲必须用 uint8_t*（编译期类型匹配，不是可选项）。
  uint8_t line[SYSLOG_LEN];
  for(uint32_t i = 0; i < count; i++)
  {
    int slot = (int)((logNext - count + i + SYSLOG_SLOTS * 2) % SYSLOG_SLOTS);
    portENTER_CRITICAL(&logMux);
    memcpy(line, logBuf + slot * SYSLOG_LEN, SYSLOG_LEN);
    portEXIT_CRITICAL(&logMux);
    f.write(line, SYSLOG_LEN);
  }
  f.close();
}

void sysLogRestoreFlash()
{
  if(!LittleFS.exists(SYSLOG_FLASH_PATH)) return;
  File f = LittleFS.open(SYSLOG_FLASH_PATH, "r");
  if(!f) return;

  uint32_t magic = 0, writes = 0, count = 0, rsv = 0;
  bool ok = (f.read((uint8_t *)&magic, 4) == 4) &&
            (f.read((uint8_t *)&writes, 4) == 4) &&
            (f.read((uint8_t *)&count, 4) == 4) &&
            (f.read((uint8_t *)&rsv, 4) == 4) &&
            (magic == SYSLOG_FLASH_MAGIC) && (count <= SYSLOG_SLOTS);
  if(ok)
  {
    // 恢复必须发生在 ensureLog() 分配工作环之后。按「最旧→最新」顺序
    // 填入工作环，logNext 指向下一条；prevWrites 显示上一轮写入数。
    if(!logBuf) { f.close(); return; }
    size_t need = (size_t)count * SYSLOG_LEN;
    char *tmp = (char *)heap_caps_malloc(need ? need : 1,
                                         MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if(tmp)
    {
      size_t got = f.read((uint8_t *)tmp, need);
      if(got == need)
      {
        portENTER_CRITICAL(&logMux);
        memcpy(logBuf, tmp, need);
        logCount = count;
        logNext = count % SYSLOG_SLOTS;
        restoredCount = (int)count;
        prevWrites = writes;
        portEXIT_CRITICAL(&logMux);
      }
      free(tmp);
    }
  }
  f.close();
  LittleFS.remove(SYSLOG_FLASH_PATH);   // 一次性快照，读完即删
}

// Lines carried over from a boot that ended in a panic / watchdog reset.
int sysLogRestored()
{
  return(restoredCount);
}

uint32_t sysLogWrites()
{
  return(logWrites);
}

uint32_t sysLogPrevWrites()
{
  return(prevWrites);
}

int sysLogBufferOk()
{
  return(logBuf && !logAllocFail ? 1 : 0);
}

void sysLogClear()
{
  logCount = 0;
  logNext = 0;
  restoredCount = 0;
  rtcLog.count = 0;
  rtcLog.next = 0;
}
