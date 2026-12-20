#ifndef BACKUP_H
#define BACKUP_H

#include <Arduino.h>

// Upload target for a restore. Written by the web task, consumed by the main
// task, so the NVS flush never happens from the async web context.
// 上传大小上限不在这里写死：Web.cpp 按 LittleFS 剩余空间动态计算
// （电台列表本身就可能几百 KB，旧的 64 KB 限制会挡住正常配置）。
#define BACKUP_TMP_PATH   "/backup-restore.txt"

//
// Build the complete configuration as a plain text file: global settings,
// bands (frequency / mode / step / bandwidth / SSB calibration), VFO slots,
// Wi-Fi credentials and the web login, plus all 99 memory channels.
//
// R221：导出文本全部在 PSRAM 组装（原来 String 渐增 96KB 碎遍内部堆）。
// 缓冲由固件保留到下次导出，调用方不要 free。
bool backupBuildTo(char **buf, size_t *len);

//
// Called from the web task once an upload has been stored at BACKUP_TMP_PATH.
// Returns false when a restore is already in flight.
//
bool backupRequestRestore();

//
// Called from the main task. Parses and applies the uploaded file, writes it
// to NVS and schedules a restart so every subsystem picks the values up.
// Returns true when a restart has been scheduled.
//
bool backupTick();

// True between backupRequestRestore() and the end of the main task's attempt.
// R647 审查修复（H7）：webRestoreComplete() 改为提交即回执后，本函数只供
// Web.cpp onDisconnect 的临时文件门控使用（解析中不删上传文件）。
bool backupRestorePending();

// R724：导入结果查询。Web 页面异步轮询，不在 HTTP 任务中等待解析完成。
// 调用 backupRestorePending() 确认解析结束后再读取这些结果。
int  backupRestoreApplied();
int  backupRestoreSkipped();
const char *backupRestoreError();
bool backupRestoreDone();

void backupRestoreWebSubmitted();

// R191aw: true while an import is being parsed or is waiting to restart.
// Wi-Fi mode switch entry points check this so netInit() cannot tear down
// the AP (and the temp upload file) mid-import.
bool backupImportBusy();

#endif // BACKUP_H
