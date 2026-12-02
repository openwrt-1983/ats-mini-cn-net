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

// Blocking network calls (run on the UI task, like NetShare's WebDAV browse).
bool subsonicFetchPlaylists();
int  subsonicPlaylistCount();
const char *subsonicPlaylistName(int idx);

bool subsonicOpenPlaylist(int idx);  // fetch the tracks of playlist idx
int  subsonicTrackCount();
const char *subsonicTrackTitle(int idx);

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
