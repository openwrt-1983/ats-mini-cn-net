#ifndef NETSHARE_H
#define NETSHARE_H

#include "Common.h"

// Backends for the network file browser on the 网络播放 desktop.
#define NETSHARE_SMB 1
#define NETSHARE_DAV 2

// R152: 部分 WebDAV 服务端（如 CSTCloud 数据胶囊）按客户端类型放行，
// 默认的浏览器 UA 会被 403「Client type mismatch」拒掉，只认 Zotero。
// 列表与取流统一用这个 UA；普通网盘（坚果云等）不校验，无副作用。
// R690：这是内置兜底 UA，值保持不变；连接里填了 UA 时先试连接内 UA，
// 不通（403）再退回这个内置值。
#define NETSHARE_DAV_UA "Zotero/6.0.30"

// Configuration lives in LittleFS "/netplay.cfg", one "key|value|..." line
// per backend; edited from the /netradio web page. Samba playback uses the
// TinySMB library (SMB2, NTLMv2); WebDAV is plain HTTP with basic auth.
// Both support every codec the audio library knows (MP3/AAC/FLAC/OGG/OPUS/
// WAV/...), selected by the file extension.

bool netShareInit();                       // load the config from LittleFS

const char *netShareSmbHost();  const char *netShareSmbShare();
const char *netShareSmbUser();  const char *netShareSmbPass();
const char *netShareDavUrl();   const char *netShareDavUser();
const char *netShareDavPass();
// R690: 当前连接的连接内 UA（未填返回 ""）与实际使用的 UA（列目录探测后
// 连接内可用就用它，否则用内置 NETSHARE_DAV_UA）。
const char *netShareDavUa();
const char *netShareDavActiveUa();
bool netShareSmbConfigured();
bool netShareDavConfigured();

// Persist new settings from the web page. Returns false on invalid input
// (separator characters in values). R690: davUa 可传 nullptr/""。
bool netShareConfigSave(const char *smbHost, const char *smbShare,
                        const char *smbUser, const char *smbPass,
                        const char *davUrl, const char *davUser,
                        const char *davPass, const char *davUa);

// R690: 网页「探测数据胶囊 UA」按钮——后台任务用给定地址/账号依次试候选 UA
// （只读 PROPFIND Depth:0，不改配置）。state: 0 空闲 / 1 探测中 / 2 完成。
bool netShareDavUaProbeStart(const char *url, const char *user,
                             const char *pass, const char *configuredUa);
int  netShareDavUaProbeState();
const char *netShareDavUaProbeResult();

// File browser state (runs on the main task).
int  netShareActiveBackend();              // 0 when the browser is closed
const char *netShareCurPath();
// 正在播放的共享文件路径，形式与 netShareCurPath() 一致（WebDAV 已去掉
// 主机和基础路径并解码）；没有在播放共享文件时返回 ""。供浏览列表做标记。
const char *netSharePlayingPath();
int  netShareEntryCount();
bool netShareListValid();        // 列表真的载入过（区别于「空目录」）
bool netShareLock();             // 画列表期间持锁，防止后台换表释放内存；返回是否真的拿到锁（R511/H2）
void netShareUnlock();           // 只释放「当前任务自己持有」的锁，绝不误放别的任务持有的锁
const char *netShareEntryName(int idx);
bool netShareEntryIsDir(int idx);
uint32_t netShareEntrySize(int idx);       // 0 when the server reports none
const char *netShareEntryEnc(int idx);     // 服务器原始编码路径（WebDAV，SMB 为空）
int netSharePeek(const char *enc, uint8_t *buf, int len); // 取文件头前 len 字节
int netSharePeekAt(const char *enc, uint32_t offset, uint8_t *buf, int len); // 从 offset 起取 len 字节
// Why the last WebDAV listing failed (empty when it worked), for the screen hint.
const char *netShareLastError();
// True for extensions the audio library can decode; the browser lists only
// these (plus directories).
bool netShareExtSupported(const char *name);
bool netShareBrowseBegin(int backend);     // open the share root
bool netShareBrowseOpen(const char *path); // open a directory (blocking)
// Async directory open: the UI queues the path and keeps drawing; the listing
// runs on a low-priority worker so the knob and the screen never freeze.
bool netShareBrowseStart(const char *path);
int  netShareBrowsePoll();                 // 0 busy, 1 ok, 2 failed
bool netShareBrowseBusy();                 // 后台任务正在读目录
bool netShareBrowsePending();              // 根目录/目录读取还在进行
// 停止播放后回收空闲的浏览资源：后台列目录任务的 8KB 栈，以及浏览器已关闭
// 时的目录列表（keepEntries=true 时保留）。读取中调用无效。
void netShareTrimMemory(bool keepEntries);
uint32_t netShareSerial();                 // bumped on listing changes

// 崩溃定位（临时诊断）：把界面/浏览各阶段编号写进 RTC 内存，panic 重启后仍
// 保留，boot 行会写出上一个阶段，用来判断到底崩在哪一步。
void     netShareDbgMark(uint32_t code);
uint32_t netShareDbgLast();
// 第二个槽：专给后台浏览任务用。主循环每圈都写主槽（段102），会把浏览任务
// 写的阶段号立刻盖掉；分开记才能在崩后看出浏览任务停在哪一步。
void     netShareDbgMark2(uint32_t code);
uint32_t netShareDbg2();

// Hand a file to the player (NetRadio). Directories return false.
bool netSharePlayEntry(int idx);
// 收藏回放：按后端（NETSHARE_SMB / NETSHARE_DAV）+ 共享内路径直接播放，
// 不要求浏览器当前停在该目录。Samba 路径形如 "/Music/a.mp3"。
bool netSharePlayFav(int backend, const char *path);
// 收藏用：把浏览列表里的某个文件转成可回放的路径，不需要先播放。
// Samba 给出共享内路径（"/Music/a.mp3"）；WebDAV 给出完整 URL（用 PROPFIND
// 带回的原始编码路径，和播放时同一套拼法）。*backend 返回 NETSHARE_*。
bool netShareEntryFavPath(int idx, int *backend, char *out, size_t len);

//
// Play-order mode for share playback ("/netplay.cfg", line "mode|N").
// The queue is the list of playable files in the directory where the current
// track was started; it survives browsing other directories.
// The numbers match the web page and the exported config exactly:
// 0 = 一直循环, 1 = 单曲循环, 2 = 随机播放, 3 = 顺序播放.
//
#define NETSHARE_LOOP_ALL     0   // 一直循环
#define NETSHARE_LOOP_ONE     1   // 单曲循环
#define NETSHARE_LOOP_SHUFFLE 2   // 随机播放
#define NETSHARE_LOOP_ORDER   3   // 顺序播放：播到最后一个就停
int  netShareLoopMode();
void netShareCycleLoop();
const char *netShareLoopName();    // 一直循环 / 单曲循环 / 随机播放 / 顺序播放
void netShareApplyLoopMode(int mode); // knob: apply now, flash only when done
bool netShareSetLoopMode(int mode); // 0 一直 / 1 单曲 / 2 随机 / 3 顺序, persists

bool netShareSkip(int step);       // manual next (+1) / previous (-1)
void netShareTick();               // auto-advance when a track reached EOF
// Deferred save of the play-order mode (5 s after the last change), polled
// from the main loop; flush() is for deep sleep / restore.
void netShareConfigTick();
void netShareConfigFlush();

// 目录缓存的延迟写入（2026-11-26）：列完目录只登记，等没在播放、没在读目录
// 时由主循环补写 LittleFS，避免写 Flash 与整屏重绘、Wi-Fi 中断撞车。
void nsCacheIdleTick();

int  netShareQueueCount();         // playable files in the queue, 0 when none
int  netShareQueuePos();           // 0-based position, -1 when none
const char *netShareQueueDir();    // folder (or share) name for the album box

#endif // NETSHARE_H
