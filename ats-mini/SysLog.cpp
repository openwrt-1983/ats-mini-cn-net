#include "SysLog.h"

#include <Arduino.h>
#include <esp_attr.h>
#include <esp_heap_caps.h>
#include <esp_system.h>
#include <freertos/FreeRTOS.h>
#include <freertos/portmacro.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static char *logBuf = nullptr;
static portMUX_TYPE logMux = portMUX_INITIALIZER_UNLOCKED;
static uint8_t logCount = 0;
static uint8_t logNext = 0;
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
#define SYSLOG_MAGIC 0x534C4F47u   // "SLOG"

typedef struct
{
  uint32_t magic;
  uint32_t writes;               // sysLog calls in the boot that owns this ring
  uint8_t count;
  uint8_t next;
  uint8_t pad[2];
  char buf[SYSLOG_SLOTS][SYSLOG_LEN];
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
    default:
      return(false);
  }
}

static void ensureLog()
{
  if(logBuf) return;
  logBuf = (char *)heap_caps_malloc(SYSLOG_SLOTS * SYSLOG_LEN,
                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if(!logBuf) logBuf = (char *)malloc(SYSLOG_SLOTS * SYSLOG_LEN);
  if(!logBuf) { logAllocFail = true; return; }

  const bool valid = (rtcLog.magic == SYSLOG_MAGIC) &&
                     (rtcLog.count <= SYSLOG_SLOTS) &&
                     (rtcLog.next < SYSLOG_SLOTS);
  if(valid && crashReset() && rtcLog.count > 0)
  {
    // The previous boot ended in a crash: start from its ring so /log shows
    // what happened right up to the reset. New entries then continue on top.
    memcpy(logBuf, rtcLog.buf, sizeof(rtcLog.buf));
    logCount = rtcLog.count;
    logNext = rtcLog.next;
    restoredCount = logCount;
    prevWrites = rtcLog.writes;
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

  // The player task, the audio library and the web server all log; serialise
  // the slot write so two entries can never interleave inside one line.
  portENTER_CRITICAL(&logMux);
  char *slot = logBuf + logNext * SYSLOG_LEN;
  snprintf(slot, SYSLOG_LEN, "%lus %s %s",
           (unsigned long)(millis() / 1000), tag, msg);
  memcpy(rtcLog.buf[logNext], slot, SYSLOG_LEN);

  logNext = (uint8_t)((logNext + 1) % SYSLOG_SLOTS);
  if(logCount < SYSLOG_SLOTS) logCount++;
  logWrites++;
  rtcLog.next = logNext;
  rtcLog.count = logCount;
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
