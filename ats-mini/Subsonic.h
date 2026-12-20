#ifndef SUBSONIC_H
#define SUBSONIC_H

#include "Common.h"

//
// Minimal Subsonic / Navidrome / Airsonic client for 网络播放:
//   歌单列表 (getPlaylists) -> 曲目列表 (getPlaylist) -> 播放 (stream)
// The server is configured on the /netradio web page and persisted in
// LittleFS ("/subsonic.cfg"). Auth uses the salt+token scheme of the API, so
// the password itself never travels in a URL.
//
// Limits are deliberately small: the device keeps the first entries of a
// playlist in RAM and shows them in the 7-row pane.
//
#define SUBSONIC_MAX_PLAYLISTS   24
#define SUBSONIC_PLAYLIST_NAME   40
#define SUBSONIC_MAX_TRACKS      128  // 一个歌单最多留 128 首（108 首的歌单完整覆盖）
#define SUBSONIC_TRACK_TITLE     64
#define SUBSONIC_ID_LEN          40   // 曲目 id（Navidrome 是 36 位 UUID）
#define SUBSONIC_PLAYLIST_ID     128  // 歌单 id：gonic 是 "pl-"+base64(歌单名.m3u)，随名字变长

bool subsonicInit();                 // load "/subsonic.cfg" (called at boot)
bool subsonicReleaseTables();        // R683: 空闲归还歌单/曲目表 PSRAM（下次进面板重取）

bool subsonicConfigured();
const char *subsonicHost();
int  subsonicPort();
const char *subsonicUser();
const char *subsonicPass();
bool subsonicUseHttps();
const char *subsonicPath();

// Save the server settings (web page / backup restore). Rejects '|', CR and LF.
bool subsonicConfigSave(const char *host, int port, const char *user,
                        const char *pass, bool https, const char *path);

// Blocking network calls. subsonicFetchPlaylists runs on the UI task (entering
// the pane); opening a playlist is queued to a background worker instead
// (R647 审查修复 M11: the click must never wait on the network).
bool subsonicFetchPlaylists();
int  subsonicPlaylistCount();
const char *subsonicPlaylistName(int idx);

bool subsonicOpenPlaylist(int idx);  // blocking core, called by the worker
int  subsonicTrackCount();
const char *subsonicTrackTitle(int idx);

// R647 审查修复（M11）：歌单取数的后台接口（照 NetShare browseWorker 的
// 协作式自删模式）。Start 登记后立即返回；主循环轮询 Poll 取结果，期间
// 界面照常响应。已在读/任务建不起来时 Start 返回 false。
bool subsonicOpenPlaylistStart(int idx);   // 登记后台读取
int  subsonicOpenPlaylistPoll();           // 0 仍在读 1 成功 2 失败（取走即清）

// Stream a track through NetRadio (label = track title). Entries whose format
// the decoder cannot handle (ape, wma, ...) are skipped: the next playable
// track of the playlist starts instead, with a status-line notice.
bool subsonicPlayTrack(int idx);
int  subsonicPlayingTrack();         // index actually started, -1 when none
// Called by NetRadio when a station / share file starts, so the Subsonic
// transport keys stop targeting the (stale) Subsonic track.
void subsonicResetPlaying();
// Auto-advance after a track ended or was skipped (called from NetRadio's
// main-task tick, once per loop).
void subsonicTick();

#endif // SUBSONIC_H
