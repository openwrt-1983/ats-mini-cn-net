#ifndef RECENT_H
#define RECENT_H

#include "Common.h"

// 最近播放: the last few things played from the 网络播放 sources, kept in
// LittleFS ("/recent.txt", one "kind|name|path" line each, newest first).
// kind uses NETRADIO_OWNER_* so the replay path can be picked without a
// second enum: 0 电台, 2 Subsonic, 3 播客, 4 蜻蜓FM, 1 共享文件.
#define RECENT_PATH      "/recent.txt"
#define RECENT_MAX       15
#define RECENT_LABEL_LEN 40
#define RECENT_PATH_LEN  160

void recentInit();                                  // boot: read the file
void recentAdd(int kind, const char *label, const char *path);
void recentClear();
int  recentCount();
const char *recentLabel(int idx);                  // "" when out of range
const char *recentPath(int idx);
int  recentKind(int idx);

#endif // RECENT_H
