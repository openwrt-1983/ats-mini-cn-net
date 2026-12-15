#ifndef FAV_H
#define FAV_H

#include "Common.h"

// 我的收藏：用户手动加进来的电台 / 在线曲目 / 共享文件，存在 LittleFS
// "/fav.txt"，一行 "kind|名称|路径"，最新收藏的在前。
// kind 沿用 NETRADIO_OWNER_*，另外用 FAV_KIND_SMB 表示 Samba 共享里的
// 本地路径（重播时按 SMB 后端打开，不是 HTTP URL）。
#define FAV_PATH      "/fav.txt"
#define FAV_MAX       99
#define FAV_LABEL_LEN 40
#define FAV_PATH_LEN  200
#define FAV_KIND_SMB  5

// 网页里用的文本格式：一行 "名称,路径"；Samba 路径写在冒号后，如
// "我的歌,smb:/Music/a.mp3"。
#define FAV_TEXT_SMB_PREFIX "smb:"

int  favAdd(int kind, const char *label, const char *path); // 0 加入 1 已存在 2 已满 3 无效
bool favRemoveAt(int idx);
void favClear();
int  favCount();
const char *favLabel(int idx);
const char *favPath(int idx);
int  favKind(int idx);
int  favIndexOfPath(const char *path);   // -1 when not in the list

String favText();                         // 网页文本框内容（"名称,路径"）
// R224：PSRAM 版文本生成器，返回 PSRAM 缓冲（调用方 free），零内部堆 String。
bool favTextTo(char **out, size_t *len);
bool favSetText(const char *text, String &err);  // 网页保存，失败时 err 带原因

#endif // FAV_H
