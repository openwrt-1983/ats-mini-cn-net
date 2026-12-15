#include "Common.h"
#include "Draw.h"
#include "Utils.h"
#include "EIBI.h"
#include "Button.h"
#include "Storage.h"
#include "SysLog.h"
#include "NetStream.h"

#include <HTTPClient.h>
#include <WiFi.h>
#include <Preferences.h>
#include <LittleFS.h>
#include <FS.h>
#include <esp_heap_caps.h>
#include <freertos/semphr.h>

#include <atomic>
#include <stdlib.h>
#include <ctype.h>
#include <string.h>

// 旧版把编译好的表写在 flash 的 /schedules.bin；现在表放在 PSRAM，导入成功后
// 把这个旧文件删掉，真正腾出 flash 空间。
#define EIBI_OLD_PATH "/schedules.bin"
#ifndef EIBI_URL
#define EIBI_URL  "http://eibispace.de/dx/eibi.txt"
#endif
#define EIBI_HTTP_TIMEOUT_MS  15000  // Abandon the transfer when no data arrives for this long
#define EIBI_MAX_TEXT  (2U * 1024U * 1024U)  // eibi.txt 的上限，防止把 PSRAM 吃光
#define EIBI_RETRIES   3                     // 一个源失败后再重试的次数

extern ButtonTracker pb1;

const BandLabel bandLabels[] =
{
  {  472,   479,  "630m (CW)"     },
  {  500,   518,  "NAVTEX"        },
  {  525,  1705,  "MW Broadcast"  },
  { 1600,  1800,  "Top Band"      },
  { 2300,  2495,  "120m BC"       },
  { 3200,  3400,  "90m BC"        },
  { 3500,  3800,  "80m (Amateur)" },
  { 3700,  3800,  "80m (SSB)"     },
  { 3900,  4000,  "75m BC"        },
  { 4720,  4750,  "60m (Amateur)" },
  { 4750,  4995,  "60m BC"        },
  { 5900,  6200,  "49m BC"        },
  { 7000,  7040,  "40m (CW)"      },
  { 7040,  7100,  "40m (DIGI)"    },
  { 7100,  7200,  "40m (SSB)"     },
  { 7200,  7600,  "41m BC"        },
  { 9400,  9900,  "31m BC"        },
  {10100, 10140,  "30m (CW)"      },
  {10136, 10140,  "30m (FT8)"     },
  {10140, 10150,  "30m (DIGI)"    },
  {11600, 12100,  "25m BC"        },
  {14000, 14070,  "20m (CW)"      },
  {14070, 14100,  "20m (DIGI/FT8)"},
  {14100, 14350,  "20m (SSB)"     },
  {15100, 15800,  "19m BC"        },
  {18068, 18110,  "17m (CW)"      },
  {18100, 18110,  "17m (FT8)"     },
  {18110, 18168,  "17m (SSB)"     },
  {17480, 17900,  "16m BC"        },
  {21000, 21070,  "15m (CW)"      },
  {21070, 21100,  "15m (DIGI/FT8)"},
  {21100, 21450,  "15m (SSB)"     },
  {21450, 21850,  "13m BC"        },
  {24890, 24915,  "12m (CW)"      },
  {24915, 24925,  "12m (FT8)"     },
  {24925, 24990,  "12m (SSB)"     },
  {26960, 27410,  "11m (CB)"      },
  {25670, 26100,  "11m BC"        },
  {28000, 28120,  "10m (CW)"      },
  {28120, 28190,  "10m (DIGI/FT8)"},
  {28200, 29700,  "10m (SSB/FM)"  },
  {26100, 26500,  "11m BC"        },
  {29600, 30000,  "9m BC"         }
};

// 时间表现在放在 PSRAM 里，不写 flash。代价是掉电/重启后清空，需要重新导入
// （网页“导入 EiBi”或菜单“载入 EiBi”）。
static StationSchedule *eibiTable = nullptr;
static size_t eibiTableCount = 0;

// 网页上传跑在 AsyncTCP 任务，解析好的新表先挂在这里，由主循环换上：直接在
// 上传回调里释放旧表，可能和 Station.cpp 正在做的查询抢同一块内存。
static std::atomic<StationSchedule *> eibiPendingTable{nullptr};
static std::atomic<size_t> eibiPendingCount{0};

// 正在接收的 eibi.txt 文本（PSRAM），解析完立即释放。
static char *eibiText = nullptr;
static size_t eibiTextLen = 0;
static size_t eibiTextCap = 0;
static std::atomic<bool> eibiBuilding{false};
static uint32_t eibiBuildAt = 0;          // 上次收到数据的时间，用来回收半途而废的上传
static char eibiReason[24];               // 最近一次下载失败的原因，显示在屏幕上

// R647 审查修复：R2 网页上传（AsyncTCP 任务）与菜单下载（主任务）曾无锁共享
// eibiBuilding/eibiText，双双通过 if(eibiBuilding) 后各自 realloc/free 会弄坏
// PSRAM 堆；导入四个函数的全部临界操作改走这把互斥。惰性初始化照 IpWhiteList
// （R520）的写法：临界区保护创建，保证只建一次。
static SemaphoreHandle_t eibiImportMux = nullptr;
static portMUX_TYPE eibiImportMuxInit = portMUX_INITIALIZER_UNLOCKED;
// R647 审查修复：R2 导入所有权：网页上传以 request 指针为 owner，菜单下载为
// nullptr；eibiImportAbortWeb() 只中止属于该 owner 的导入，防断线回调误杀。
static void *eibiImportOwner = nullptr;

static bool eibiImportLock()
{
  if(!eibiImportMux)
  {
    taskENTER_CRITICAL(&eibiImportMuxInit);
    if(!eibiImportMux) eibiImportMux = xSemaphoreCreateMutex();
    taskEXIT_CRITICAL(&eibiImportMuxInit);
  }
  if(!eibiImportMux) return(false);  // 内部堆耗尽：拒绝操作，绝不无锁进临界区
  xSemaphoreTake(eibiImportMux, portMAX_DELAY);
  return(true);
}

static void eibiImportUnlock()
{
  if(eibiImportMux) xSemaphoreGive(eibiImportMux);
}

static bool eibiParseLine(const char *line, StationSchedule &entry);

static void eibiTextFree()
{
  if(eibiText) free(eibiText);
  eibiText = nullptr;
  eibiTextLen = eibiTextCap = 0;
}

static bool eibiTextReserve(size_t need)
{
  if(need <= eibiTextCap) return(true);
  if(need > EIBI_MAX_TEXT) return(false);

  // 按 64 KB 取整，避免按 2 倍扩容时把 633 KB 的文本占成 1 MB。
  size_t cap = (need + 0xFFFF) & ~(size_t)0xFFFF;
  if(cap > EIBI_MAX_TEXT) cap = EIBI_MAX_TEXT;

  char *text = (char *)heap_caps_realloc(eibiText, cap,
                                         MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if(!text) return(false);
  eibiText = text;
  eibiTextCap = cap;
  return(true);
}

// 逐行解析文本。out 为空时只数条目；否则最多写 room 条，返回实际条数。
static size_t eibiParseText(const char *text, size_t len,
                            StationSchedule *out, size_t room)
{
  char line[200];
  size_t count = 0;
  size_t pos = 0;

  while(pos < len)
  {
    const size_t start = pos;
    while(pos < len && text[pos] != '\n' && text[pos] != '\r') pos++;
    const size_t n = pos - start;
    while(pos < len && (text[pos] == '\n' || text[pos] == '\r')) pos++;

    if(!n || n >= sizeof(line)) continue;
    memcpy(line, text + start, n);
    line[n] = '\0';

    StationSchedule entry;
    if(!eibiParseLine(line, entry)) continue;
    if(out)
    {
      if(count >= room) break;
      out[count] = entry;
    }
    count++;
  }

  return(count);
}

// R647 审查修复：R2 持锁清理。eibiImportCommit() 内部也要释放文本，但它在
// 调用点已持有 eibiImportMux，再经 eibiImportAbort() 抢同一把非递归互斥会
// 死锁，所以拆出这个只做清理、不再加锁的内部函数。
static void eibiImportCleanupLocked()
{
  eibiTextFree();
  eibiBuilding = false;
  eibiImportOwner = nullptr;
}

// R647 审查修复：R2 带所有权的开始导入：网页上传传 request 指针作 owner，
// 老入口 eibiImportBegin() 转发 owner=nullptr 表示菜单下载路径。
bool eibiImportBeginWeb(size_t expected, void *owner)
{
  if(!eibiImportLock()) return(false);

  bool ok = true;
  if(eibiBuilding)
  {
    // 上一次上传半途而废（浏览器取消、连接断了）：空闲超过 30 秒就回收，
    // 否则会一直占着缓冲，后面的导入和菜单下载都会失败。
    if((uint32_t)(millis() - eibiBuildAt) < 30000)
      ok = false;
    else
    {
      eibiTextFree();
      eibiBuilding = false;
    }
  }

  if(ok)
  {
    eibiBuilding = true;
    eibiBuildAt = millis();
    eibiImportOwner = owner;  // R647 审查修复：R2 记下导入所有权，供 AbortWeb 对号
    eibiTextFree();
    if(expected && expected < EIBI_MAX_TEXT && !eibiTextReserve(expected))
      ok = false;
  }
  if(!ok)
  {
    // R647 审查修复：R2 失败时同步撤标志与所有权（eibiTextReserve 失败时
    // eibiText 已在上面 eibiTextFree() 释放，无需再动）
    eibiBuilding = false;
    eibiImportOwner = nullptr;
  }

  eibiImportUnlock();
  return(ok);
}

bool eibiImportBegin(size_t expected)
{
  // R647 审查修复：R2 老入口保留：菜单下载路径，所有权为 nullptr
  return(eibiImportBeginWeb(expected, nullptr));
}

bool eibiImportWrite(const uint8_t *data, size_t len)
{
  if(!eibiImportLock()) return(false);

  bool ok = eibiBuilding;
  if(ok && len)
  {
    if(len > EIBI_MAX_TEXT - eibiTextLen || !eibiTextReserve(eibiTextLen + len))
      ok = false;
    else
    {
      memcpy(eibiText + eibiTextLen, data, len);
      eibiTextLen += len;
      eibiBuildAt = millis();
    }
  }

  eibiImportUnlock();
  return(ok);
}

void eibiImportAbort()
{
  if(!eibiImportLock()) return;
  eibiImportCleanupLocked();
  eibiImportUnlock();
}

// R647 审查修复：R2 带所有权的中止：仅当当前导入确属该 owner 时才释放，
// 不匹配则忽略。网页上传的 onDisconnect 回调拿自己的 request 对号入座，
// 不再误杀主任务正在进行的菜单下载。
bool eibiImportAbortWeb(void *owner)
{
  if(!eibiImportLock()) return(false);

  bool mine = eibiBuilding && eibiImportOwner == owner;
  if(mine) eibiImportCleanupLocked();

  eibiImportUnlock();
  return(mine);
}

int eibiImportCommit()
{
  if(!eibiImportLock()) return(0);

  int result = 0;
  if(eibiBuilding)
  {
    const size_t count =
      eibiTextLen ? eibiParseText(eibiText, eibiTextLen, nullptr, 0) : 0;
    StationSchedule *table = count ?
      (StationSchedule *)heap_caps_malloc(count * sizeof(StationSchedule),
                                          MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : nullptr;
    if(!table)
    {
      eibiImportCleanupLocked();  // R647 审查修复：R2 已持锁，改调持锁清理防死锁
    }
    else
    {
      const size_t filled = eibiParseText(eibiText, eibiTextLen, table, count);
      eibiImportCleanupLocked();  // 文本已经没用了，先释放（同上，不经 Abort 抢锁）
      if(filled == count)
      {
        StationSchedule *old = eibiPendingTable.exchange(table);
        if(old) free(old);
        eibiPendingCount.store(filled);

        // 旧版留在 flash 里的表不再使用，删掉腾空间。
        LittleFS.remove(EIBI_OLD_PATH);
        result = (int)filled;
      }
      else
      {
        free(table);
      }
    }
  }

  eibiImportUnlock();
  return(result);
}

// 主循环调用：把网页上传解析好的表换成当前表。
bool eibiCommitPending()
{
  StationSchedule *table = eibiPendingTable.exchange(nullptr);
  if(!table) return(false);

  if(eibiTable) free(eibiTable);
  eibiTable = table;
  eibiTableCount = eibiPendingCount.exchange(0);
  return(true);
}

bool eibiAvailable()
{
  return(eibiTableCount > 0);
}

int eibiEntryCount()
{
  // 网页刚上传完、主循环还没换表时，先报排队中的条数，页面上不会显示“未加载”。
  const size_t pending = eibiPendingCount.load();
  return((int)(pending ? pending : eibiTableCount));
}

//
// 自定义下载源：网页里最多填 3 个，按 1→2→3 顺序尝试，全部失败才用内置地址。
// 存在 NVS 的 "eibi" 命名空间里；每次调用自己开关句柄，网页任务和主任务都能用。
//
bool eibiSetCustomUrl(int index, const char *url, const char **error)
{
  if(index < 0 || index >= EIBI_URL_COUNT)
  {
    if(error) *error = "下载源序号错误。";
    return(false);
  }
  if(url && url[0] &&
     ((strncmp(url, "http://", 7) && strncmp(url, "https://", 8)) ||
      strlen(url) >= EIBI_URL_LEN))
  {
    if(error) *error = "下载地址必须以 http:// 或 https:// 开头，且不超过 199 字符。";
    return(false);
  }

  Preferences prefs;
  if(!prefs.begin("eibi", false, STORAGE_PARTITION))
  {
    if(error) *error = "无法保存下载源。";
    return(false);
  }

  char key[8];
  snprintf(key, sizeof(key), "url%d", index + 1);
  prefs.putString(key, url ? url : "");
  prefs.end();
  return(true);
}

bool eibiGetCustomUrl(int index, char *out, size_t len)
{
  if(!out || !len) return(false);
  out[0] = '\0';
  if(index < 0 || index >= EIBI_URL_COUNT) return(false);

  Preferences prefs;
  if(!prefs.begin("eibi", true, STORAGE_PARTITION)) return(false);

  char key[8];
  snprintf(key, sizeof(key), "url%d", index + 1);
  String url = prefs.getString(key, "");
  prefs.end();

  url.trim();
  if(url.length() >= len) url = url.substring(0, len - 1);
  strlcpy(out, url.c_str(), len);
  return(out[0] != '\0');
}

static bool entryIsNow(const StationSchedule *entry, int now)
{
  // Check if entry applies to all hours
  if(entry->start_h < 0 || entry->end_h < 0) return(true);

  // These are starting/ending times in minutes
  int start = entry->start_h * 60 + entry->start_m;
  int end   = entry->end_h * 60 + entry->end_m;

  // Check for inclusive schedule
  if(start <= end && now >= start && now <= end) return(true);

  // Check for exclusive schedule
  if(start > end && (now >= start || now <= end)) return(true);

  // Nope
  return(false);
}

const StationSchedule *eibiNext(uint16_t freq, uint8_t hour, uint8_t minute, size_t *offset)
{
  static StationSchedule entry;

  if(!offset || !eibiTableCount) return(NULL);

  // If no valid offset yet, find some
  if(*offset == (size_t)-1 && !eibiLookup(freq, hour, minute, offset))
    return(NULL);

  size_t start = *offset / sizeof(StationSchedule);
  if(start >= eibiTableCount) start = eibiTableCount - 1;

  int now = hour * 60 + minute;
  for(size_t i = start; i < eibiTableCount; i++)
  {
    if(eibiTable[i].freq > freq && entryIsNow(&eibiTable[i], now))
    {
      *offset = i * sizeof(StationSchedule);
      entry = eibiTable[i];
      return(&entry);
    }
  }

  return(NULL);
}

const StationSchedule *eibiPrev(uint16_t freq, uint8_t hour, uint8_t minute, size_t *offset)
{
  static StationSchedule entry;

  if(!offset || !eibiTableCount) return(NULL);

  // If no valid offset yet, find some
  if(*offset == (size_t)-1 && !eibiLookup(freq, hour, minute, offset))
    return(NULL);

  size_t start = *offset / sizeof(StationSchedule);
  if(start >= eibiTableCount) start = eibiTableCount - 1;

  int now = hour * 60 + minute;
  for(size_t i = start + 1; i-- > 0; )
  {
    if(eibiTable[i].freq < freq && entryIsNow(&eibiTable[i], now))
    {
      *offset = i * sizeof(StationSchedule);
      entry = eibiTable[i];
      return(&entry);
    }
  }

  return(NULL);
}

const StationSchedule *eibiAtSameFreq(uint8_t hour, uint8_t minute, size_t *offset, bool same)
{
  static StationSchedule entry;

  if(!offset || !eibiTableCount || *offset == (size_t)-1) return(NULL);

  size_t i = *offset / sizeof(StationSchedule);
  if(i >= eibiTableCount) return(NULL);

  const uint16_t freq = eibiTable[i].freq;
  int now = hour * 60 + minute;

  if(same && entryIsNow(&eibiTable[i], now))
  {
    entry = eibiTable[i];
    return(&entry);
  }

  for(++i; i < eibiTableCount && eibiTable[i].freq == freq; i++)
  {
    if(entryIsNow(&eibiTable[i], now))
    {
      *offset = i * sizeof(StationSchedule);
      entry = eibiTable[i];
      return(&entry);
    }
  }

  return(NULL);
}

const StationSchedule *eibiLookup(uint16_t freq, uint8_t hour, uint8_t minute, size_t *offset)
{
  static StationSchedule entry;

  if(!eibiTableCount) return(NULL);

  // 二分找第一个频率 >= freq 的条目
  size_t left = 0, right = eibiTableCount;
  while(left < right)
  {
    const size_t mid = (left + right) / 2;
    if(eibiTable[mid].freq < freq) left = mid + 1;
    else right = mid;
  }

  if(left >= eibiTableCount || eibiTable[left].freq != freq) return(NULL);

  // 同一频率里找当前时段有效的条目
  int now = hour * 60 + minute;
  for(size_t i = left; i < eibiTableCount && eibiTable[i].freq == freq; i++)
  {
    if(entryIsNow(&eibiTable[i], now))
    {
      if(offset) *offset = i * sizeof(StationSchedule);
      entry = eibiTable[i];
      return(&entry);
    }
  }

  return(NULL);
}

char replace_accented_char(char c)
{
  switch((unsigned char)c)
  {
    // Lowercase vowels with accents
    case 0xE1: case 0xE0: case 0xE2: case 0xE3: case 0xE4: return 'a'; // á, à, â, ã, ä
    case 0xE9: case 0xE8: case 0xEA: case 0xEB: return 'e';             // é, è, ê, ë
    case 0xED: case 0xEC: case 0xEE: case 0xEF: return 'i';            // í, ì, î, ï
    case 0xF3: case 0xF2: case 0xF4: case 0xF5: case 0xF6: return 'o';  // ó, ò, ô, õ, ö
    case 0xFA: case 0xF9: case 0xFB: case 0xFC: return 'u';             // ú, ù, û, ü
    // Uppercase vowels with accents
    case 0xC1: case 0xC0: case 0xC2: case 0xC3: case 0xC4: return 'A';  // Á, À, Â, Ã, Ä
    case 0xC9: case 0xC8: case 0xCA: case 0xCB: return 'E';             // É, È, Ê, Ë
    case 0xCD: case 0xCC: case 0xCE: case 0xCF: return 'I';             // Í, Ì, Î, Ï
    case 0xD3: case 0xD2: case 0xD4: case 0xD5: case 0xD6: return 'O';  // Ó, Ò, Ô, Õ, Ö
    case 0xDA: case 0xD9: case 0xDB: case 0xDC: return 'U';             // Ú, Ù, Û, Ü
    // Other special chars
    case 0xF1: return 'n';  // ñ
    case 0xD1: return 'N';  // Ñ
    case 0xE7: return 'c';  // ç
    case 0xC7: return 'C';  // Ç
    default: return c;      // No change
  }
}

// Fixed layout of one eibi.txt line: frequency, time and day columns are
// 14 + 9 + 11 characters wide, the station name starts at column 34.
#define EIBI_NAME_COLUMN  34
#define EIBI_NAME_WIDTH   24

static bool eibiParseLine(const char *line, StationSchedule &entry)
{
  // Every buffer starts zeroed: %c does not append a terminator, so a
  // conversion that did not run would otherwise leave stack garbage behind and
  // the name would be validated and displayed as random bytes.
  char nameStr[sizeof(entry.name) + 1] = {0};
  char freqStr[15] = {0};
  char timeStr[10] = {0};
  char tmpCol[12]  = {0};
  char *p, *t;

  // Three fixed columns, then the station name up to the end of the line.
  // Columns are taken individually instead of using a fourth "%24c": that
  // conversion fails on any line whose name column is shorter than 24, and the
  // name would then be left unset even though the line carries one.
  if(strlen(line) < EIBI_NAME_COLUMN) return(false);
  if(sscanf(line, "%14c%9c%11c", freqStr, timeStr, tmpCol) != 3)
    return(false);

  // Terminate found data
  freqStr[14] = '\0';
  timeStr[9] = '\0';
  strncpy(nameStr, line + EIBI_NAME_COLUMN, EIBI_NAME_WIDTH);
  nameStr[EIBI_NAME_WIDTH] = '\0';

  // Parse frequency
  // R647 审查修复：R9 加范围校验：坏值经 (uint16_t) 截断会回绕成错误 kHz 进表，
  // 破坏 eibiLookup 二分查找的「表有序」前提。有效范围按本机 AM 可调范围
  // （ALL 波段 150..30000 kHz）判定；atof<=0/NaN、>300000 kHz 的荒谬值以及
  // 有效频段之外的行一律被该范围覆盖并丢弃。
  const double freqVal = atof(freqStr);
  if(!(freqVal > 0) || freqVal < 150 || freqVal > 30000) return(false);
  entry.freq = (uint16_t)freqVal;

  // Parse time
  int sh, sm, eh, em;
  if(sscanf(timeStr, "%2d%2d-%2d%2d", &sh, &sm, &eh, &em) != 4) return(false);
  entry.start_h = sh;
  entry.start_m = sm;
  entry.end_h   = eh;
  entry.end_m   = em;

  // Remove jammers
  if(strstr(nameStr, "Jammer")) return(false);

  // Remove leading and trailing white space from name
  for(p = nameStr ; *p==' ' || *p=='\t' ; ++p);
  // An all-blank name leaves p at the terminator, where "strlen(p) - 1" would
  // point before the buffer. There is nothing worth storing in that case.
  if(!*p) return(false);
  for(t = p + strlen(p) - 1 ; t>=p && (*t==' ' || *t=='\t') ; *t--='\0');

  // Replace accented characters
  for (t = p; *t != '\0'; t++) {
    *t = replace_accented_char(*t);
  }

  // Copy name
  strncpy(entry.name, p, sizeof(entry.name) - 1);
  entry.name[sizeof(entry.name)-1] = '\0';

  // Done
  return(true);
}

// 屏幕状态行只有 96 字节、宽度约 35 个字符：只显示地址开头，足够认出用的是
// 哪一个源，又不会画出屏幕。
static void eibiStatus(const char *line1, const char *url, uint32_t duration = 0)
{
  char shown[38];
  strlcpy(shown, url, sizeof(shown));
  statusShow(line1, shown, duration);
}

// 状态行同时包含“哪个源/第几次”和已下载的 KB，旧信息不会被新进度顶掉。
static void eibiShowProgress(int src, int count, int attempt, int retries,
                             unsigned kb, const char *url)
{
  char msg[48];
  if(attempt)
    snprintf(msg, sizeof(msg), "源%d/%d 重试%d/%d %uKB",
             src + 1, count, attempt, retries, kb);
  else
    snprintf(msg, sizeof(msg), "源%d/%d %uKB", src + 1, count, kb);
  eibiStatus(msg, url);
}

// 从单个地址下载并解析进 PSRAM。返回条目数（>0）、0 = 失败、-1 = 用户取消。
static int eibiDownloadFrom(const char *url, int src, int count,
                            int attempt, int retries)
{
  HTTPClient http;
  http.setUserAgent(getUserAgent());
  // R255: 直连 → 连接 → 直连，全失败才算失败
  eibiShowProgress(src, count, attempt, retries, 0, url);
  drawScreen();

  const int code = NetStream::httpGet(http, url);
  if(code != HTTP_CODE_OK)
  {
    if(code < 0)
      strlcpy(eibiReason, "连接失败", sizeof(eibiReason));
    else
      snprintf(eibiReason, sizeof(eibiReason), "HTTP %d", code);
    http.end();
    return(0);
  }

  // 直接收进 PSRAM（不写 flash），收完一次性解析。
  const int totalLen = http.getSize();
  if(totalLen > (int)EIBI_MAX_TEXT || !eibiImportBegin(totalLen > 0 ? (size_t)totalLen : 0))
  {
    strlcpy(eibiReason, "内存不足或正忙", sizeof(eibiReason));
    http.end();
    return(0);
  }

  // Start loading data
  WiFiClient *stream = http.getStreamPtr();
  int byteCnt = 0;
  bool ok = true;

  // A half-open connection leaves the stream empty forever while the socket
  // still reports itself as connected, so the loop would never end and the
  // receiver would stay locked up until the battery is pulled. Watch the last
  // byte instead: the server sends the schedule steadily, so a long silence
  // means the link is gone.
  uint32_t lastData = millis();

  while(http.connected() && (totalLen < 0 || byteCnt < totalLen))
  {
    if(consumeAbortPending())
    {
      http.end();
      eibiImportAbort();
      return(-1);
    }

    const int available = stream->available();
    if(available <= 0)
    {
      if((uint32_t)(millis() - lastData) >= EIBI_HTTP_TIMEOUT_MS)
      {
        ok = false;
        strlcpy(eibiReason, "传输超时", sizeof(eibiReason));
        break;
      }
      delay(1);
      continue;
    }

    uint8_t buf[256];
    const int n = available > (int)sizeof(buf) ? (int)sizeof(buf) : available;
    const int received = stream->read(buf, n);
    if(received <= 0) continue;

    if(!eibiImportWrite(buf, received))
    {
      ok = false;
      strlcpy(eibiReason, "内存不足", sizeof(eibiReason));
      break;
    }

    byteCnt += received;
    lastData = millis();

    if(!(byteCnt & 0x3FFF))
    {
      eibiShowProgress(src, count, attempt, retries,
                       (unsigned)(byteCnt / 1024), url);
      drawScreen();
    }
  }

  http.end();
  if(!ok || !byteCnt)
  {
    eibiImportAbort();
    if(!eibiReason[0]) strlcpy(eibiReason, "下载失败", sizeof(eibiReason));
    return(0);
  }

  const int entries = eibiImportCommit();
  if(entries <= 0) strlcpy(eibiReason, "无有效条目", sizeof(eibiReason));
  return(entries);
}

bool eibiLoadSchedule()
{
  consumeAbortPending();
  if(getWiFiStatus() < 2)
    return(false);

  // 自定义源优先，内置地址永远作为最后一个后备。
  static char urls[EIBI_URL_COUNT][EIBI_URL_LEN];
  const char *sources[EIBI_URL_COUNT + 1];
  int count = 0;
  for(int i = 0; i < EIBI_URL_COUNT; i++)
    if(eibiGetCustomUrl(i, urls[i], sizeof(urls[i])))
      sources[count++] = urls[i];
  sources[count++] = EIBI_URL;

  for(int i = 0; i < count; i++)
  {
    // 一个源下载失败（连接/超时/解析不到条目）就重试 EIBI_RETRIES 次，
    // 还不行才换下一个源；空着的自定义项在收集时就已经跳过了。
    int entries = 0;
    for(int attempt = 0; attempt <= EIBI_RETRIES && entries == 0; attempt++)
    {
      eibiReason[0] = 0;
      entries = eibiDownloadFrom(sources[i], i, count, attempt, EIBI_RETRIES);

      if(entries == 0)
      {
        // 把失败原因显示出来，再重试/换源，不再“悄悄失败”。
        sysLog("eibi", "源%d 失败：%s", i + 1, eibiReason);
        char msg[48];
        snprintf(msg, sizeof(msg), "源%d 失败：%s", i + 1, eibiReason);
        eibiStatus(msg, sources[i], 2500);
        drawScreen();
        if(attempt < EIBI_RETRIES) delay(1200);
      }
    }

    if(entries < 0)
    {
      statusShow("载入 EiBi", "已取消", 3000);
      return(false);
    }
    if(entries > 0)
    {
      eibiCommitPending();
      identifyFrequency(currentFrequency);

      char done[24];
      snprintf(done, sizeof(done), "完成 %d 条", entries);
      eibiStatus(done, sources[i], 6000);
      return(true);
    }
  }

  statusShow("载入 EiBi", "所有下载源都失败", 5000);
  return(false);
}

//
// 设置 → 手动 EiBi：网页上传的表立即换上，并按当前频率刷新台名。没有显示
// 台名时，把原因直接说出来（没有数据 / 时钟没设 / 还在 FM 模式）。
//
void eibiManual()
{
  // 正常时 eibiTick() 已经换好表了，这里再兜一次底。
  if(eibiCommitPending()) identifyFrequency(currentFrequency);

  if(!eibiAvailable())
  {
    statusShow("手动 EiBi", "没有数据：先网页导入或下载", 6000);
    return;
  }

  char count[32];
  snprintf(count, sizeof(count), "已加载 %d 条", eibiEntryCount());

  if(!clockAvailable())
  {
    statusShow(count, "时钟未设置：EiBi 按时段匹配", 6000);
    return;
  }

  if(currentMode == FM)
  {
    statusShow(count, "FM 模式不用 EiBi，切到 AM/SSB", 6000);
    return;
  }

  identifyFrequency(currentFrequency);
  statusShow(count, "已按当前频率刷新台名", 4000);
}

//
// 设置 → 载入 EiBi：没联网就先打开临时连接（Network.cpp，90 秒连不上自动
// 恢复原来的 Wi-Fi 模式），等联网成功后由主循环调用 eibiTick() 开始下载。
//
static bool eibiLoadQueued = false;

void eibiRequestLoad()
{
  if(getWiFiStatus() >= 2)
  {
    eibiLoadSchedule();
    return;
  }

  netTempConnect();
  eibiLoadQueued = true;
  statusShow("载入 EiBi", "临时连接中，联网后自动开始下载", 4000);
}

bool eibiTick()
{
  // 网页上传解析好的表在这里换到当前表上（主任务），再刷新台名。
  bool changed = eibiCommitPending();
  if(changed) identifyFrequency(currentFrequency);

  if(!eibiLoadQueued) return(changed);

  if(getWiFiStatus() >= 2)
  {
    eibiLoadQueued = false;
    eibiLoadSchedule();
    // 下载完成（或失败）后不立刻断开临时连接：让“完成 N 条 / 失败原因”留在
    // 屏幕上，连接继续保持。恢复原模式只在两种情况下发生：链路自己断开，
    // 或者用户在 Wi-Fi 菜单里另选模式（见 Network.cpp 的看门狗）。
    return(true);
  }

  // 临时连接已经超时并恢复原设置：这次等待作废，避免以后联网时突然开始下载。
  if(!netTempConnectActive()) eibiLoadQueued = false;
  return(changed);
}
