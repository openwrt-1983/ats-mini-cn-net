#ifndef QTFM_H
#define QTFM_H

#include "Common.h"

// 蜻蜓FM 网络电台: 分类（组）+ 每个分类的全部电台（分页取完，不限每组的
// 台数），电台列表缓存于 LittleFS 的 "/qtfm.txt"。
//
// 新格式（推荐）：可选的 "[组名]" 单独一行，下面每行 "台名,URL"
//   URL 必须是 http://lhttp.qingting.fm/live/<content_id>/64k.mp3
// 旧格式（兼容）：每行 "组名|台名|content_id"（竖线分隔，无 [组名] 行）
// 解析时同时兼容两种格式，旧文件首次启动会自动按新格式输出。
//
// 列表下载后先写 "/qtfm.tmp"，完整成功才替换正式文件，网络失败不会毁掉
// 已有电台列表。
//
// 播放地址是 http://lhttp.qtfm.cn/live/<content_id>/64k.mp3（直播流，
// 无时长），走 NetRadio 的 URL 播放通道，用 NETRADIO_OWNER_QTMFM 标记来源。

#define QTFM_PATH         "/qtfm.txt"
#define QTFM_TEMP_PATH    "/qtfm.tmp"
// R506: 阿龙要求 20 组 / 每组 300 / 共 6000（原 16/1400，且无每组上限）。
#define QTFM_MAX_GROUPS      20
#define QTFM_MAX_STATIONS  6000
#define QTFM_MAX_PER_GROUP  300
#define QTFM_GROUP_NAME   24
#define QTFM_NAME_LEN     48
#define QTFM_PAGE_SIZE    30     // 每页请求的台数（分页直到取完）
#define QTFM_MAX_PAGES    40     // 单个分类的页数上限，防止服务端忽略 page

bool qtfmInit();                 // 开机：只读缓存台表
bool qtfmRelease();              // R683: 空闲归还台表 PSRAM（下次用到自动重读 /qtfm.txt）
bool qtfmDownload();             // 阻塞：分类 + 每组电台 -> 替换台表
int  qtfmGroupCount();
const char *qtfmGroupName(int idx);
int  qtfmGroupStationCount(int idx);
int  qtfmCount();
const char *qtfmStationName(int idx);
int  qtfmStationInGroup(int groupIdx, int pos);  // 绝对索引，-1 = 无

bool qtfmPlay(int idx);
uint32_t qtfmStationId(int idx);   // g20：搜索页点蜻蜓台取 id（后台播不弹页）
// 播放/切到某台（直播流）
bool qtfmOnAir(int idx);         // 该台正在播或已暂停
bool qtfmStreamOnAir();          // 当前播放的是蜻蜓FM（桌面行变绿）

// 网页「蜻蜓FM」分类（与网络收音机的 /netradio.txt 各自独立）：
// 新格式 "[组名]" + "台名,URL"；旧格式 "组名|台名|content_id"（兼容）。
// 最多 20 组 / 每组 300 台 / 共 6000 台，# 开头是注释。
String qtfmTableText();                    // 当前电台列表 -> 文本（兼容包装）
bool   qtfmTableTextTo(char **buf, size_t *len);  // R221：PSRAM 组装，缓冲保留到下次调用
bool   qtfmSetTableText(const char *t);  // 校验 + 写 /qtfm.txt + 重新载入（R221：PSRAM/零堆分配解析）

#endif // QTFM_H
