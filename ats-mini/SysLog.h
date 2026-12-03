#ifndef SYSLOG_H
#define SYSLOG_H

#include <Arduino.h>

// Rotating error log. R233（2026-12-03）：工作环在 PSRAM（R220 规矩），
// 256 条 × 110 字节 ≈ 28KB，掉电/重启都能从 Flash 快照恢复整环；
// RTC 慢内存只放 64 条镜像兜底 panic/看门狗（来不及写 Flash 的场景）。
// 两个容量必须分开：RTC 慢内存总共只有 7680 字节，256 条镜像放不下。
#define SYSLOG_SLOTS     256   // PSRAM 工作环容量
#define SYSLOG_RTC_SLOTS 64    // RTC 镜像容量（7680B 硬限，勿随 256 涨）
#define SYSLOG_LEN       110

void sysLog(const char *tag, const char *fmt, ...);
int  sysLogCount();                 // stored entries (0..SYSLOG_SLOTS)
const char *sysLogLine(int index);  // 0 = newest
int  sysLogRestored();              // lines kept from the previous boot
uint32_t sysLogWrites();            // sysLog calls since boot (diagnostic)
uint32_t sysLogPrevWrites();        // writes in the boot before a restart
int  sysLogBufferOk();              // 1 when the ring is allocated
void sysLogClear();
// R233 两全方案：自愈重启前把整环刷到 LittleFS 快照 / 启动 diskInit() 后读回。
// 快照是一次性的，读完即删；死机/看门狗来不及写 Flash，仍靠 RTC 64 条兜底。
void sysLogSaveFlash();
void sysLogRestoreFlash();

#endif // SYSLOG_H
