#ifndef PODCAST_H
#define PODCAST_H

#include "Common.h"

// Minimal podcast support: one RSS 2.0 feed (iTunes fields optional) is
// fetched once, parsed into a list and cached in LittleFS, so the list opens
// instantly next time. Items are plain MP3/HTTP URLs and play through the same
// NetRadio file path as Samba/WebDAV.
//
// Config lives in "/podcast.cfg" as one "组名,URL" line per subscription; there
// is no built-in feed, an empty list means no subscription at all.

#define PODCAST_PATH        "/podcast.txt"
#define PODCAST_FEEDS_PATH  "/podcast.cfg"
// R358: 用户喜马拉雅 feed "电影沙龙：电影播客精选" = 1092 集 / 2.2MB XML。
// 原来 200 条 / 512KB 两个硬限同时打爆——RSS 缓冲装不下正文就算 items 扩容
// 也没用。现扩到 1200 条 / 3MB，留余量给类似规模的 feed。
#define PODCAST_MAX_ITEMS   1200
#define PODCAST_MAX_FEEDS    99
// A failed count probe is retried; after this many failures the feed is shown
// as 网络或连接不正常 and not tried again this uptime.
#define PODCAST_COUNT_RETRIES 5
#define PODCAST_GROUP_NAME   40
#define PODCAST_TITLE_LEN    72
// 384 = the same limit the player path uses (NETRADIO_URL_LEN). Signed CDN
// links and Ximalaya-style URLs often pass 200 bytes; 200 silently truncated
// them in parseFeed ("would be truncated").
#define PODCAST_URL_LEN     384

bool podcastInit();                 // boot: read the subscription list only
bool podcastReleaseItems();         // R683: 空闲归还集列表 PSRAM（约552KB，下次进订阅重下）
bool podcastFetch();                // blocking: download + parse (RAM only)
bool podcastFetchStart();           // 后台任务拉订阅（不阻塞界面）
bool podcastFetchBusy();
int  podcastFetchTake();            // 0 无 1 成功 2 失败（取走清零）
int  podcastCount();
const char *podcastTitle(int idx);
const char *podcastItemUrl(int idx);
uint16_t podcastDuration(int idx);  // seconds, 0 when unknown
const char *podcastFeedUrl();

//
// 订阅（分组）: "/podcast.cfg" holds one "组名,URL" line per feed. The web page
// edits that list; the receiver shows the groups first, then the episodes.
//
int  podcastFeedCount();
const char *podcastFeedName(int idx);
int  podcastFeedIndex();            // selected feed, -1 when none
// R234：章节正序/倒序（按订阅独立保存）。状态归播客模块持有，菜单按钮与
// 播完自动切集共用同一份方向，避免显示顺序和播放顺序各算各的。
bool podcastFeedIsDesc(int idx);     // 该订阅是否倒序
void podcastFeedSetDesc(int idx, bool desc);  // 由菜单排序按钮切换
// Episodes known for a subscription: >=0 count, -1 not fetched yet, -2 the
// count probe gave up after five failures. Counts live in PSRAM for this
// uptime only.
int  podcastFeedItemCount(int idx);
// Failed probes so far (0..5); while below 5 the feed is being retried.
int  podcastFeedCountFails(int idx);
// Background preload of the episode counts for the rows currently on screen.
// Each probe downloads that feed once and only keeps the <item> count; the
// queue is filled by the 播客 group list, one probe at a time.
bool podcastFeedCountPending(int idx);       // queued / being downloaded
void podcastRequestCounts(const int *indices, int count);
// Preload every subscription's count (called on entering 网络播放), so the 播客
// group list already shows "N集" when it is opened.
void podcastRequestAllCounts();
// 打开转发/导入新补丁后，把「探测已放弃(-2)」的订阅重新排队，
// 不必重启板子就能刷新境内失败、境外走连接的订阅集数。
void podcastRetryFailedCounts();
uint32_t podcastCountSerial();               // bumped when a count arrives
bool podcastSelectFeed(int idx);    // switch feed + load its cache (true = items)
bool podcastSetFeedText(const char *text);   // web: replace the list
String podcastFeedText();           // "组名,URL" per line (web textarea)
// R224：PSRAM 版文本生成器，返回 PSRAM 缓冲（调用方 free），零内部堆 String。
bool podcastFeedTextTo(char **out, size_t *len);

// Playback: the 播客 list is its own queue (NETRADIO_OWNER_PODCAST), so the
// knob steps episodes and a finished episode continues with the next one.
int  podcastPlaying();             // item index being played, -1 = none
int  podcastPlayingFeed();         // subscription of that item, -1 = none
bool podcastPlayItem(int idx);     // start item idx through NetRadio
void podcastSkip(int step);        // knob next (+1) / previous (-1), clamped; |step|>1 jumps several
void podcastTick();                // auto-advance after an episode ended
void podcastResetPlaying();        // another source took playback over
// R235：播完该订阅最后一条（屏幕最底）后置位，播放窗口据此显示
// "播放完成 / 本链接已完结"；点新集或别的源接管时清除。
bool podcastListFinished();

#endif // PODCAST_H
