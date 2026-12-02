#ifndef SYSLOG_H
#define SYSLOG_H

#include <Arduino.h>

// Small rotating error log, kept in PSRAM so the internal heap stays free.
// It is lost on reboot (the reset reason is still shown on the 系统信息 page);
// use it to see the last few failures without a serial console.
#define SYSLOG_SLOTS 24
#define SYSLOG_LEN   110

void sysLog(const char *tag, const char *fmt, ...);
int  sysLogCount();                 // stored entries (0..SYSLOG_SLOTS)
const char *sysLogLine(int index);  // 0 = newest
int  sysLogRestored();              // lines kept from a crash-rebooted boot
uint32_t sysLogWrites();            // sysLog calls since boot (diagnostic)
uint32_t sysLogPrevWrites();        // writes in the boot before a crash reset
int  sysLogBufferOk();              // 1 when the ring is allocated
void sysLogClear();

#endif // SYSLOG_H
