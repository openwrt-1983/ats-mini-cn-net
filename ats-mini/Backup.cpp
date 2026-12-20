#include "Common.h"
#include "esp_attr.h"   // R496: EXT_RAM_BSS_ATTR 把大缓冲挪到 PSRAM
#include "Storage.h"
#include "Menu.h"
#include "Memories.h"
#include "Themes.h"
#include "Utils.h"
#include "Patches.h"
#include "Backup.h"
#include "NetRadio.h"
#include "NetShare.h"
#include "Subsonic.h"
#include "Podcast.h"
#include "Qtfm.h"
#include "EIBI.h"
#include "NetConn.h"
#include "NetTV.h"
#include "SysLog.h"   // R647 审查修复（H7）：导入结果详情改记 sysLog

#include <LittleFS.h>
#include <atomic>
#include <time.h>

//
// A full configuration dump that survives a complete flash erase.
//
// Everything the receiver stores in NVS is written to one plain text file:
// the global settings, the per-band tuning state including the SSB
// calibration, both VFO slots, the Wi-Fi credentials, the web login and all
// 99 memory channels. Flashing at 0x0 wipes the settings partition along with
// the application, so this file is the only way to get a receiver back to the
// way it was without touching the menus again.
//
// The format is deliberately boring: one "key=value" per line, "#" starts a
// comment, unknown keys are ignored. That way the file stays readable and a
// value can be edited by hand before importing it.
//

#define BACKUP_FORMAT 1

// Set by the web task once the upload finished, cleared by the main task.
static std::atomic<bool> restoreRequested{false};
static std::atomic<bool> restoreActive{false};

// Non-zero once a restart has been scheduled, so the HTTP response can be
// flushed before the device goes down.
// R191aw: 9000ms 只是兜底（浏览器异常断开时保底重启）。结果页真正发出后
// webRestoreComplete() 会调 backupRestoreWebAcked()，把重启提前到握手后约
// 1.5 秒，AP 慢链路下不再靠猜固定时间。重启动作仍在 backupTick() 主循环执行。
static std::atomic<uint32_t> restartAt{0};

// R647 审查修复（H7）：webRestoreComplete() 已改为「提交即回执」——不再在唯一
// AsyncTCP 任务里同步忙等解析结果（原 20 秒阻塞全部 Web 请求）。提交回执页
// 发出后 web 任务调 backupRestoreWebSubmitted() 置本标志，解析完成后无需再
// 等 9 秒握手兑底，直接按已握手处理（~1.5 秒后重启）。
static std::atomic<bool> restoreWebSubmitted{false};

// Filled in by backupTick() so the result page can report what happened.
static int restoreApplied = 0;
static int restoreSkipped = 0;
static const char *restoreError = nullptr;

//
// Helpers
//

// R221（阿龙长期规矩：能放 PSRAM 的就放 PSRAM + 解析不许碎内部堆）：
// 恢复解析的行累积器与导出文本原来全是 String += 渐增扩容——上千行配置
// 会把内部堆留下几十个 4KB~512KB 的碎片块。统一改为 PSRAM 缓冲（heap_caps
// 渐增翻倍扩容），解析结束后一次消费。
struct PsBuf { char *p = nullptr; size_t len = 0, cap = 0; bool fail = false; };

// 追加原始文本（不带换行）。PSRAM 渐增翻倍扩容，失败置 fail。
static void psAppendRaw(PsBuf &b, const char *s, size_t maxCap)
{
  const size_t sl = strlen(s);
  if(b.len + sl + 1 > maxCap) { b.fail = true; return; }
  if(b.len + sl + 1 > b.cap)
  {
    size_t nc = b.cap ? b.cap : 4096;
    while(nc < b.len + sl + 1) nc *= 2;
    if(nc > maxCap) nc = maxCap;
    char *nb = (char *)heap_caps_realloc(b.p, nc, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if(!nb) { b.fail = true; return; }
    b.p = nb; b.cap = nc;
  }
  memcpy(b.p + b.len, s, sl);
  b.len += sl;
  b.p[b.len] = 0;
}

// R224：带显式长度的 PSRAM 追加。psAppendRaw 依赖 strlen，不能用来拼
// 非 0 结尾的分块（恢复时按 4KB 读文件、逐块喂给行缓冲）。
static bool psAppendBytes(PsBuf &b, const char *s, size_t n, size_t maxCap)
{
  if(b.fail || !n) return(!b.fail);
  if(b.len + n + 1 > maxCap) { b.fail = true; return(false); }
  if(b.len + n + 1 > b.cap)
  {
    size_t nc = b.cap ? b.cap : 4096;
    while(nc < b.len + n + 1) nc *= 2;
    if(nc > maxCap) nc = maxCap;
    char *nb = (char *)heap_caps_realloc(b.p, nc, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if(!nb) { b.fail = true; return(false); }
    b.p = nb; b.cap = nc;
  }
  memcpy(b.p + b.len, s, n);
  b.len += n; b.p[b.len] = 0;
  return(true);
}

// 追加一行（自动补换行），成功返回 true，容量不足返回 false。
static bool psAppendLine(PsBuf &b, const char *s, size_t maxCap)
{
  const size_t sl = strlen(s);
  if(b.len + sl + 2 > maxCap) { b.fail = true; return false; }
  psAppendRaw(b, s, maxCap);
  if(b.fail) return false;
  // R531（第二轮复审中危4）：psAppendRaw 后保证 b.len+1<=b.cap（末尾已放 NUL），
  // 原判断 b.len+1>b.cap 恒为 false、扩容分支永不执行；当 len==cap-1 时
  // 下面 b.p[b.len]（追加 NUL 后）写到 p[cap]，越界 1 字节。改为预留 2 字节
  //（换行 + 结尾 NUL）再判断，与 psAppendBytes 的 b.len+n+1 口径一致。
  if(b.len + 2 > b.cap)
  {
    size_t nc = b.cap ? b.cap * 2 : 4096;
    while(nc < b.len + 2) nc *= 2;
    if(nc > maxCap) nc = maxCap;
    char *nb = (char *)heap_caps_realloc(b.p, nc, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if(!nb) { b.fail = true; return false; }
    b.p = nb; b.cap = nc;
  }
  b.p[b.len++] = '\n';
  b.p[b.len] = 0;
  return true;
}

// R647 审查修复（M19c）：定长行追加——导入行不再经由 String，直接把
// [s, s+n) + '\n' 攒进 PSRAM 累积器（容量口径与 psAppendLine 完全一致）。
static bool psAppendLineN(PsBuf &b, const char *s, size_t n, size_t maxCap)
{
  if(b.len + n + 2 > maxCap) { b.fail = true; return false; }
  if(n) psAppendBytes(b, s, n, maxCap);
  if(b.fail) return false;
  if(b.len + 2 > b.cap)
  {
    size_t nc = b.cap ? b.cap * 2 : 4096;
    while(nc < b.len + 2) nc *= 2;
    if(nc > maxCap) nc = maxCap;
    char *nb = (char *)heap_caps_realloc(b.p, nc, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if(!nb) { b.fail = true; return false; }
    b.p = nb; b.cap = nc;
  }
  b.p[b.len++] = '\n';
  b.p[b.len] = 0;
  return true;
}

static void psBufReset(PsBuf &b)
{
  if(b.p) { free(b.p); b.p = nullptr; }
  b.len = 0; b.cap = 0; b.fail = false;
}

// 导出文本的渐增累积器。原来 String out 渐增到 96KB = 上千次内部堆
// realloc，碎片遍布全堆；导出走 PSRAM（PsOut 语义与 String += 兼容，
// backupBuildTo 主体无需逐行改动）。
class PsOut
{
public:
  PsBuf b;
  PsOut() { }
  ~PsOut() { }                       // 缓冲交给调用方，不在此释放
  PsOut &operator+=(const char *s)   { psAppendRaw(b, s, 512U * 1024U); return *this; }
  PsOut &operator+=(const String &s) { psAppendRaw(b, s.c_str(), 512U * 1024U); return *this; }
  PsOut &operator+=(char c)          { char t[2] = { c, 0 }; psAppendRaw(b, t, 512U * 1024U); return *this; }
};

// R647 审查修复（M19c）：导出数字统一 snprintf 到栈缓冲再进 PSRAM 输出，
// 替代 String(long)（每次一个内部堆小块；99 条存储电台 ×3 个数字 ≈ 300 次
// 分配，加上波段/VFO/全局设置，一份配置 ≈ 500 次）。
static void psAppendNum(PsOut &out, long value)
{
  char num[24];
  snprintf(num, sizeof(num), "%ld", value);
  out += num;
}

static void backupLine(PsOut &out, const char *key, long value)
{
  out += key;
  out += '=';
  psAppendNum(out, value);   // R647（M19c）：原 String(value) 临时
  out += '\n';
}

// R647（M19c）：backupValue 的 const char* 版本——调用方手里的栈/定长缓冲
// 不再隐式转 String（原来每次一个内部堆分配）。String 版已无调用方，删除。
static void backupValue(PsOut &out, const char *key, const char *value)
{
  out += key;
  out += '=';
  out += value;
  out += '\n';
}

// Decimal only: no signs, no suffixes, no whitespace.
static bool parseNumber(const String &text, long minimum, long maximum, long &result)
{
  if(!text.length() || text.length() > 11) return false;

  size_t start = text[0] == '-' ? 1 : 0;
  if(start >= text.length()) return false;
  for(size_t i = start; i < text.length(); i++)
    if(text[i] < '0' || text[i] > '9') return false;

  long value = strtol(text.c_str(), nullptr, 10);
  if(value < minimum || value > maximum) return false;
  result = value;
  return true;
}

// R647 审查修复（M19c）：parseNumber 的定长版（与 String 版逐行同语义），
// 供导入链在 rawLine 上零 String 解析。strtol 需要 NUL 结尾：数字段最长
// 11 字节，栈缓冲足够。
static bool parseNumberV(const char *s, size_t n, long minimum, long maximum,
                         long &result)
{
  if(!n || n > 11) return false;

  size_t start = (s[0] == '-') ? 1 : 0;
  if(start >= n) return false;
  for(size_t i = start; i < n; i++)
    if(s[i] < '0' || s[i] > '9') return false;

  char nb[12];
  memcpy(nb, s, n);
  nb[n] = '\0';
  long value = strtol(nb, nullptr, 10);
  if(value < minimum || value > maximum) return false;
  result = value;
  return true;
}

// Split "a|b|c" into count numeric fields.
static bool parseFields(const String &line, char separator, long *values, int count)
{
  int start = 0;
  for(int i = 0; i < count; i++)
  {
    int end = i == count - 1 ? (int)line.length() : line.indexOf(separator, start);
    if(end < 0 || end < start) return false;
    if(!parseNumber(line.substring(start, end), LONG_MIN, LONG_MAX, values[i])) return false;
    start = end + 1;
  }
  return true;
}

// R647 审查修复（M19c）：parseFields 的定长版（同语义：最后一段到结尾，
// 其余按分隔符切；找不到分隔符返回 false）。
static bool parseFieldsV(const char *s, size_t n, char separator, long *values,
                         int count)
{
  size_t start = 0;
  for(int i = 0; i < count; i++)
  {
    size_t end = n;
    if(i != count - 1)
    {
      const char *sep = (const char *)memchr(s + start, separator, n - start);
      if(!sep) return false;
      end = (size_t)(sep - s);
    }
    if(!parseNumberV(s + start, end - start, LONG_MIN, LONG_MAX, values[i]))
      return false;
    start = end + 1;
  }
  return true;
}

// R647 审查修复（M19c）：导入解析用的 bounded 比较/查找（String 的 == /
// startsWith / indexOf 的指针版，避免每行 key/value/name 的 String 分配）。
static bool bkEq(const char *s, size_t n, const char *lit)
{
  const size_t k = strlen(lit);
  return(n == k && (k == 0 || memcmp(s, lit, k) == 0));
}

static bool bkStarts(const char *s, size_t n, const char *lit)
{
  const size_t k = strlen(lit);
  return(n >= k && memcmp(s, lit, k) == 0);
}

static bool bkContains(const char *s, size_t n, const char *needle)
{
  const size_t k = strlen(needle);
  if(k == 0) return(true);
  for(size_t i = 0; i + k <= n; i++)
    if(s[i] == needle[0] && memcmp(s + i, needle, k) == 0) return(true);
  return(false);
}

static String backupUnescape(const String &in)
{
  String out;
  out.reserve(in.length());
  for(size_t i = 0; i < in.length(); i++)
  {
    char c = in[i];
    if(c == '\\' && i + 1 < in.length())
    {
      char n = in[++i];
      if(n == 'n') out += '\n';
      else if(n == 'r') out += '\r';
      else if(n == '\\') out += '\\';
      else { out += c; out += n; }
    }
    else out += c;
  }
  return out;
}

// R224：旧格式 playlist=/podfeeds= 的 value 可达 512KB 单行，原版
// readStringUntil + substring + backupUnescape 各造一份内部堆 String
// （峰值 ~1.5MB）。这里直接在 PSRAM 上逐字符反转义，零内部堆。
static bool backupUnescapeToPsram(PsBuf &b, const char *s, size_t n, size_t maxCap)
{
  for(size_t i = 0; i < n; i++)
  {
    char c = s[i];
    if(c == '\\' && i + 1 < n)
    {
      char nx = s[++i];
      if(nx == 'n') c = '\n';
      else if(nx == 'r') c = '\r';
      else if(nx == '\\') c = '\\';
      else
      {
        if(!psAppendBytes(b, &c, 1, maxCap)) return(false);
        c = nx;
      }
    }
    if(!psAppendBytes(b, &c, 1, maxCap)) return(false);
  }
  return(true);
}

// R224：恢复时按 4KB 分块把一行攒进 PSRAM，替代 readStringUntil('\n')。
// 旧格式 playlist= 可达 512KB，原实现让 String 在内部堆翻好几倍。
// R226 修复：块缓冲与块内偏移必须跨调用持久。原实现每次调用 readBytes 读满
// 4096 后一旦遇到 '\n' 就 return，但文件指针已越过整个块——块内换行之后的
// 字节被整段跳过（88KB 配置只读出 ~22 行，format=1 落在被丢弃区，导致误报
// "缺少 format 行"）。改为持久块 + 持久偏移，每次只消费到 '\n'，剩余留给下次。
static PsBuf sRestoreLine;
// R496: 4KB 恢复缓冲挪到 PSRAM 的 .ext_ram.bss（纯 readBytes 数据缓冲，
// 不参与 Flash 写、不在中断中访问），省 4KB 内部连续堆。
static EXT_RAM_BSS_ATTR char sRestoreChunk[4096];
static size_t sRestoreGot = 0;   // 当前块有效字节数
static size_t sRestorePos = 0;   // 当前块内已消费偏移
static bool sRestoreFirstLine = true;  // R227：首行可能带 UTF-8 BOM
static size_t sRestoreSkip = 0;        // 当前行开头需跳过的字节数（BOM=3）
static void backupReadLineReset()
{
  sRestoreGot = 0; sRestorePos = 0;
  sRestoreFirstLine = true; sRestoreSkip = 0;
  psBufReset(sRestoreLine);
}
// R227：首行若带 UTF-8 BOM（EF BB BF），只在输出时跳过，绝不动 sRestoreLine.p
// 指针本身（否则 psBufReset 释放时会崩）。旧版无 BOM 备份同样兼容。
static void backupStripBomOnce()
{
  sRestoreSkip = 0;
  if(sRestoreFirstLine)
  {
    sRestoreFirstLine = false;
    if(sRestoreLine.p && sRestoreLine.len >= 3 &&
       (uint8_t)sRestoreLine.p[0] == 0xEF &&
       (uint8_t)sRestoreLine.p[1] == 0xBB &&
       (uint8_t)sRestoreLine.p[2] == 0xBF)
      sRestoreSkip = 3;
  }
}
static bool backupReadLine(File &file, const char **outLine, size_t *outLen)
{
  psBufReset(sRestoreLine);   // 清空上一行
  while(true)
  {
    if(sRestorePos >= sRestoreGot)
    {
      if(!file.available()) break;
      sRestoreGot = file.readBytes(sRestoreChunk, sizeof(sRestoreChunk));
      sRestorePos = 0;
      if(!sRestoreGot) break;
    }
    size_t i = sRestorePos;
    while(i < sRestoreGot && sRestoreChunk[i] != '\n') i++;
    if(i < sRestoreGot)   // 找到换行：只消费到换行，剩余留待下次调用
    {
      if(i > sRestorePos)
        psAppendBytes(sRestoreLine, sRestoreChunk + sRestorePos, i - sRestorePos, 512U * 1024U);
      sRestorePos = i + 1;
      backupStripBomOnce();
      *outLine = sRestoreLine.p ? (sRestoreLine.p + sRestoreSkip) : "";
      *outLen = sRestoreLine.len - sRestoreSkip;
      return(true);
    }
    // 块内无换行：整块追加，继续读下一块（跨块长行也能正确拼接）
    if(sRestoreGot > sRestorePos)
      psAppendBytes(sRestoreLine, sRestoreChunk + sRestorePos, sRestoreGot - sRestorePos, 512U * 1024U);
    sRestorePos = sRestoreGot;
    if(sRestoreLine.fail) break;
  }
  if(sRestoreLine.len)
  {
    backupStripBomOnce();
    *outLine = sRestoreLine.p + sRestoreSkip; *outLen = sRestoreLine.len - sRestoreSkip;
    return(true);
  }
  return(false);
}

static String backupTimestamp()
{
  time_t now = time(nullptr);
  if(now < 1600000000L) return String("未对时");

  // The header is read by people, so print local time and name the zone it
  // used instead of raw UTC.
  int offsetMinutes = getCurrentUTCOffset() * 15;
  now += offsetMinutes * 60;
  struct tm fields;
  gmtime_r(&now, &fields);
  char text[24];
  strftime(text, sizeof(text), "%Y-%m-%d %H:%M", &fields);

  char zone[16];
  int magnitude = abs(offsetMinutes);
  snprintf(zone, sizeof(zone), " (UTC%c%02d:%02d)",
           offsetMinutes < 0? '-' : '+', magnitude / 60, magnitude % 60);
  return String(text) + zone;
}

//
// Export
//

bool backupBuildTo(char **buf, size_t *len)
{
  // R221：导出文本全部在 PSRAM 组装（原来 String out 渐增 96KB = 上千次
  // 内部堆 realloc 碎遍全堆）。缓冲保留到下次导出（PSRAM 常驻无害）。
  static char *sLastExport = nullptr;
  if(sLastExport) { free(sLastExport); sLastExport = nullptr; }

  PsOut out;

  // R227：写 UTF-8 BOM（EF BB BF），让 Windows 记事本等按 UTF-8 正确识别中文，
  // 否则老版记事本会把无 BOM 的 UTF-8 当 GBK 显示成乱码。导入端会跳过该 BOM。
  out += "\xEF\xBB\xBF";
  out += "# ATS-Mini 配置文件\n";
  out += "# 固件 ";
  out += VER_NAME;
  out += " · 导出时间 ";
  out += backupTimestamp();
  out += "\n";
  out += "#\n";
  out += "# 恢复：浏览器打开 http://<收音机IP>/config ，页面最下方「配置备份」\n";
  out += "#       选择本文件后点「导入并重启」，设备会自动重启并套用配置。\n";
  out += "# 注意：文件里含 Wi-Fi 密码与 Web 登录密码，请勿外传。\n";
  out += "\n";

  backupLine(out, "format", BACKUP_FORMAT);
  backupLine(out, "app", VER_APP);
  backupLine(out, "settings.version", VER_SETTINGS);
  backupLine(out, "bands.version", VER_BANDS);
  backupLine(out, "memories.version", VER_MEMORIES);

  out += "\n# ---- 全局设置 ----\n";
  backupLine(out, "settings.Volume",        volume);
  backupLine(out, "settings.Band",          bandIdx);
  backupLine(out, "settings.WiFiMode",      wifiModeIdx);
  backupLine(out, "settings.Brightness",    currentBrt);
  backupLine(out, "settings.FmAGC",         FmAgcIdx);
  backupLine(out, "settings.AmAGC",         AmAgcIdx);
  backupLine(out, "settings.SsbAGC",        SsbAgcIdx);
  backupLine(out, "settings.AmAVC",         AmAvcIdx);
  backupLine(out, "settings.SsbAVC",        SsbAvcIdx);
  backupLine(out, "settings.AmSoftMute",    AmSoftMuteIdx);
  backupLine(out, "settings.SsbSoftMute",   SsbSoftMuteIdx);
  backupLine(out, "settings.Sleep",         currentSleep);
  backupLine(out, "settings.OffTimer",      offTimerMinutes);
  backupLine(out, "settings.StbyTimer",     standbyTimerMinutes);
  backupLine(out, "settings.Theme",         themeIdx);
  backupLine(out, "settings.RDSMode",       rdsModeIdx);
  backupLine(out, "settings.SleepMode",     sleepModeIdx);
  backupLine(out, "settings.ZoomMenu",      zoomMenu ? 1 : 0);
  backupLine(out, "settings.ScrollReverse", scrollDirection < 0 ? 1 : 0);
  backupLine(out, "settings.EncHalfStep",   encoderHalfStep ? 1 : 0);
  backupLine(out, "settings.UTCOffset",     utcOffsetIdx);
  backupLine(out, "settings.FmRegion",      FmRegionIdx);
  backupLine(out, "settings.FmStereoMode",  fmStereoIdx);
  backupLine(out, "settings.AudioClamp",    audioClamp ? 1 : 0);
  backupLine(out, "settings.DSPPatchset",   dspPatchesIdx);
  backupLine(out, "settings.UILayout",      uiLayoutIdx);
  backupLine(out, "settings.BLEMode",       bleModeIdx);
  backupLine(out, "settings.USBMode",       usbModeIdx);
  backupLine(out, "settings.TCPMode",       tcpModeIdx);
  {
    // Battery divider factor: the only float in the settings block.
    char cal[8];
    snprintf(cal, sizeof(cal), "%.2f", batteryCalibration());
    backupValue(out, "settings.BattCal", cal);
  }

  out += "settings.Squelch=";
  for(int i = 0; i < 4; i++)
  {
    if(i) out += ',';
    psAppendNum(out, (long)currentSquelch[i]);   // R647（M19c）：原 String(...) 临时
  }
  out += '\n';

  out += "\n# ---- Wi-Fi 与 Web 登录 ----\n";
  {
    // backupBuild() runs on the web task while the receiver task owns the
    // global Preferences object, so a private instance is used here.
    static Preferences backupPrefs;
    backupPrefs.begin("network", true, STORAGE_PARTITION);
    // R665：设备实际有 MAX_WIFI_NETWORKS(9) 个 WiFi 槽位（Web 保存 9 个、
    // Network 读取 9 个），原来这里只导出前 3 个，导入也只读 3 个，第 4~9
    // 个槽位在「导出配置→导入」后丢失。改为导出全部 9 个；键号 j+1 与
    // NVS wifissidN/passN（1 基）保持一致，空槽导出空值，导入端原样写回。
    for(int j = 0; j < MAX_WIFI_NETWORKS; j++)
    {
      // R647 审查修复（M19c）：NVS 键名改 snprintf 拼，值用 Preferences 的
      // getString(key, buf, len) 定长重载直接读进栈缓冲，不再
      // String("wifissid")+String(j) 与 getString(String) 各造内部堆临时。
      // 512 字节远大于 Wi-Fi/登录凭据的实际长度；键不存在时输出空值（与
      // 原 getString(key, "") 行为一致）。
      char key[16];
      char pkey[16];
      char val[512];
      snprintf(pkey, sizeof(pkey), "wifissid%d", j + 1);
      snprintf(key, sizeof(key), "network.ssid%d", j + 1);
      val[0] = '\0';
      backupPrefs.getString(pkey, val, sizeof(val));
      val[sizeof(val) - 1] = '\0';
      backupValue(out, key, val);
      snprintf(pkey, sizeof(pkey), "wifipass%d", j + 1);
      snprintf(key, sizeof(key), "network.pass%d", j + 1);
      val[0] = '\0';
      backupPrefs.getString(pkey, val, sizeof(val));
      val[sizeof(val) - 1] = '\0';
      backupValue(out, key, val);
    }
    backupLine(out, "network.scanhidden", backupPrefs.getBool("wifiscanhidden", false) ? 1 : 0);
    // R666：wifiAuto（菜单 PM_WIFI 开关）不写导出配置。临时开关，重启回默认开；详见 R666 台账。
    char cred[512];
    cred[0] = '\0';
    backupPrefs.getString("loginusername", cred, sizeof(cred));
    cred[sizeof(cred) - 1] = '\0';
    backupValue(out, "network.loginusername", cred);
    cred[0] = '\0';
    backupPrefs.getString("loginpassword", cred, sizeof(cred));
    cred[sizeof(cred) - 1] = '\0';
    backupValue(out, "network.loginpassword", cred);
    backupPrefs.end();
  }

  // EiBi 的自定义下载源单独一段：留空的项导入后仍然为空，下载时直接跳过。
  out += "\n# ---- EiBi 自定义下载源（留空跳过，按 1→2→3→内置 顺序尝试） ----\n";
  for(int i = 0; i < EIBI_URL_COUNT; i++)
  {
    char key[16];
    char url[EIBI_URL_LEN];
    eibiGetCustomUrl(i, url, sizeof(url));
    snprintf(key, sizeof(key), "eibi.url%d", i + 1);
    backupValue(out, key, url);
  }

  out += "\n# ---- 波段：频率(Hz)|模式|步进|带宽|USB校准|LSB校准 ----\n";
  for(int i = 0; i < getTotalBands(); i++)
  {
    const Band &band = bands[i];
    // bands[].currentFreq only follows memory/VFO recalls, so the band the
    // receiver is tuned to right now has to come from the live frequency.
    uint32_t freq = i == bandIdx ? currentFrequency : band.currentFreq;
    char key[24];
    snprintf(key, sizeof(key), "band.%d", i);
    out += key;
    out += '=';
    psAppendNum(out, (long)freq);              // R647（M19c）：原 String(...) 临时
    out += '|';
    psAppendNum(out, (long)band.bandMode);
    out += '|';
    psAppendNum(out, (long)band.currentStepIdx);
    out += '|';
    psAppendNum(out, (long)band.bandwidthIdx);
    out += '|';
    psAppendNum(out, (long)band.usbCal);
    out += '|';
    psAppendNum(out, (long)band.lsbCal);
    out += "   # ";
    out += band.bandName;
    out += '\n';
  }

  out += "\n# ---- VFO：频率|波段|模式|步进|带宽 ----\n";
  backupLine(out, "vfo.active", vfoIdx);
  for(int i = 0; i < 2; i++)
  {
    // Same as prefsSave(): the active slot is whatever the receiver shows now.
    VfoState slot = (i == vfoIdx && vfoInitialized) ? captureVfo() : vfos[i];
    char key[16];
    snprintf(key, sizeof(key), "vfo.%d", i);
    out += key;
    out += '=';
    psAppendNum(out, (long)slot.freq);          // R647（M19c）：原 String(...) 临时
    out += '|';
    psAppendNum(out, (long)slot.band);
    out += '|';
    psAppendNum(out, (long)slot.mode);
    out += '|';
    psAppendNum(out, (long)slot.stepIdx);
    out += '|';
    psAppendNum(out, (long)slot.bandwidthIdx);
    out += '\n';
  }

  out += "\n# ---- 存储电台：频率(Hz)|波段|模式|名称 ----\n";
  for(int i = 0; i < getTotalMemories(); i++)
  {
    const Memory mem = getMemory(i);
    char name[sizeof(mem.name) + 1];
    memset(name, 0, sizeof(name));
    memcpy(name, mem.name, sizeof(mem.name));

    // "memory." + up to 10 digits + NUL: 16 bytes is one short, and gcc says so.
    char key[24];
    snprintf(key, sizeof(key), "memory.%d", i);
    out += key;
    out += '=';
    psAppendNum(out, (long)mem.freq);          // R647（M19c）：原 String(...) 临时
    out += '|';
    psAppendNum(out, (long)mem.band);
    out += '|';
    psAppendNum(out, (long)mem.mode);
    out += '|';
    out += name;
    out += '\n';
  }
  out += "\n# ---- 网络播放：I2S接线|音量|循环|板型|电台列表|Samba|WebDAV|Subsonic ----\n";
  {
    int bclk, lrc, dout;
    netRadioPins(bclk, lrc, dout);
    char pins[24];
    snprintf(pins, sizeof(pins), "%d,%d,%d", bclk, lrc, dout);
    backupValue(out, "netradio.pins", pins);
    backupLine(out, "netradio.volume", netRadioVolume());
    backupLine(out, "netradio.loop",   netShareLoopMode());
    backupLine(out, "netradio.blank",  netRadioBlankSeconds());
    backupLine(out, "netradio.sleep",  netRadioSleepMinutes());
    backupLine(out, "netradio.brightness", netRadioBrightness());
    backupLine(out, "netradio.theme",      netRadioTheme());
    // R359: 开机默认启动 0=收音机 1=网络播放，随配置文件导入后开机自动进网络播放。
    backupLine(out, "netradio.boot",       netDefaultBoot());
    // 音频输出板型: 0 = MAX98357 直推, 1 = PCM5102 + NS4160（屏幕和网页同一个值）。
    backupLine(out, "netradio.board",      netRadioBoard());
    // R696: 蓝牙模式也写进配置文件的"网络播放"段，随配置导出/导入。
    // 与 settings.BLEMode 是同一个 bleModeIdx，导入末尾 prefsSave(SAVE_ALL)
    // 统一落盘，开机由收音机既有 bleInit(bleModeIdx) 生效，不另写底层。
    backupLine(out, "netradio.ble",        bleModeIdx);
    // R657: CPU 变频配置（mode + 4 阈值），随配置导出/导入。
    // 用栈缓冲 snprintf + const char* 版 backupValue，避免 String 临时对象
    // （backupLine 第三参数只收 long，传字符串拼接会编译失败）。
    {
      int cm=0, c80=0, c160d=0, c160u=0, c240d=0;
      netRadioCpuConfig(cm, c80, c160d, c160u, c240d);
      char cpuck[48];
      snprintf(cpuck, sizeof(cpuck), "%d,%d,%d,%d,%d", cm, c80, c160d, c160u, c240d);
      backupValue(out, "netradio.cpuck", cpuck);
    }
    // R673：netradio.podcast（老版本单条 RSS 遗留字段）不再导出。
    // 该字段是早期只支持一个播客地址时的残留，网页上已无输入框，网页播客走的是
    // 下方「播客：RSS 订阅地址」订阅表；阿龙要求它不出现在导出的配置文件里。
    // 导入端 applyNetRadioBackup 的 "podcast" 分支保留，老配置 txt 若含此行仍可读回。
    // 原 R665 导出行（恢复时取消注释）：
    // backupValue(out, "netradio.podcast", netRadioPodcastUrl());

    // 播放列表和蜻蜓FM 电台列表统一放到文件最末尾（播客、Samba 之后），
    // 见下面「电台列表」段。

    // 网络电视频道列表：四段 "分组|频道名|视频URL|音频URL" 裸行（音频留空），
    // 放在播客段上方；导入端靠 "# ---- 网络电视" 标题切换分节，避免误当电台。
    out += '\n';
    out += "# ---- 网络电视：频道列表（每行 分组|频道名|视频URL|音频URL；音频留空） ----\n";
    {
      // R224：频道表生成器直接输出 PSRAM 文本，不再 String + substring。
      char *tv = nullptr; size_t tvLen = 0;
      if(netTvListTextTo(&tv, &tvLen)) { out += tv; free(tv); }
    }
    out += '\n';

    // 播客订阅（分组）：只写 "组名,URL"，一行一个，不带 key；上下各留一个空行。
    out += '\n';
    out += "# ---- 播客：RSS 订阅地址 ----\n";
    out += "# 每行一个订阅，格式 组名,URL（最多 99 个订阅）\n";
    {
      // R224：订阅表同样走 PSRAM 生成器，省掉整份 String 与逐行 substring。
      char *fd = nullptr; size_t fdLen = 0;
      if(podcastFeedTextTo(&fd, &fdLen)) { out += fd; free(fd); }
    }
    out += '\n';

    // 网络共享的连接列表：每个协议一节 "# ---- 协议 ----"，每行
    // 名称,主机|共享|用户|密码（Subsonic 是 名称,主机|端口|用户|密码|https|路径）。
    // '|' 在保存时被拒绝，所以字段分隔不会和值本身歧义；空分组也写标题，方便手填。
    {
      char *nc = nullptr; size_t ncLen = 0;
      if(ncTextSectionsTo(&nc, &ncLen)) { out += nc; free(nc); }
    }
    out += '\n';

    // ---- 下面两段是纯列表，统一放到文件最末尾 ----

    // 电台列表（网络收音机）：导出成裸行 "名称,URL"，和 /netradio.txt 一样，
    // 方便手工编辑；导入端仍然兼容旧的 netradio.station= / playlist= 写法。
    // 表头用 "# ----" 标题，导入时靠它切换到列表段，避免把电台行误当播客。
    out += '\n';
    out += "# ---- 电台列表（网络收音机）：每行一台，格式 名称,URL；"
           "单独一行 [分组名] 表示分组（最多 20 个分组，每组最多 300 台） ----\n";
    {
      File f = LittleFS.open(NETRADIO_PATH, "r");
      if(f)
      {
        // R221：行直读栈缓冲，不再 String 中转。
        char lbuf[300];
        while(f.available())
        {
          int ln = f.readBytesUntil('\n', lbuf, sizeof(lbuf) - 1);
          lbuf[ln] = 0;
          char *s = lbuf;
          while(*s == ' ' || *s == '\t' || *s == '\r') s++;
          if(!*s) continue;
          out += s;
          out += '\n';
        }
        f.close();
      }
    }

    // 蜻蜓FM 电台列表：独立分类，新格式 [组名] + 台名,URL；
    // 旧格式 组名|台名|content_id 也兼容。说明行无条件写，空表也看得到格式。
    out += '\n';
    out += "# ---- 蜻蜓FM 电台列表：独立分类（不参与上面的网络收音机列表） ----\n";
    out += "# 每行一台，格式 台名,URL；单独一行 [分组名] 表示分组"
           "（最多 20 组、每组 300 台、共 6000 台）\n";
    {
      // R221：蜻蜓列表文本直接在 PSRAM 组装，指针逐行拷出，零内部堆。
      char *tabs = nullptr; size_t tabsLen = 0;
      if(qtfmTableTextTo(&tabs, &tabsLen) && tabs)
      {
        const char *tp = tabs;
        while(tp && *tp)
        {
          const char *te = strchr(tp, '\n');
          size_t tl = te ? (size_t)(te - tp) : strlen(tp);
          char lbuf[224];
          if(tl >= sizeof(lbuf)) tl = sizeof(lbuf) - 1;
          memcpy(lbuf, tp, tl); lbuf[tl] = 0;
          tp = te ? te + 1 : nullptr;
          char *s = lbuf;
          while(*s == ' ' || *s == '\t' || *s == '\r') s++;
          if(!*s || *s == '#') continue;   // qtfmTableTextTo() 自带的说明行不再重复写
          out += s;
          out += '\n';
        }
        free(tabs);   // R683: 导出文本由本次调用分配，写完即归还 PSRAM
      }
    }
  }

  if(out.b.fail || !out.b.p) { psBufReset(out.b); *buf = nullptr; *len = 0; return false; }
  sLastExport = out.b.p;             // 保留到下次导出（发送期间要活着）
  *buf = out.b.p;
  *len = out.b.len;
  return true;
}

// One parsed line. Returns true when the key was recognised and accepted.
//
// Import
//

//
// 网络播放 section. The values are buffered while the backup file is parsed
// and written to LittleFS after the loop; the device restarts afterwards, so
// the NetRadio/NetShare loaders pick everything up on boot.
//
static bool nrPinsSeen = false;
static int nrBclk = 0, nrLrc = 0, nrDout = 0;
static int nrVolume = -1;
static int nrLoop = -1;
static bool nrBlankSeen = false, nrSleepSeen = false;
static int nrBlankSec = 0, nrSleepMin = 0;
static bool nrBriSeen = false;
static int nrBrightness = 0;
// R657: CPU 变频配置导入缓存（mode + 4 阈值）。
static bool nrCpuSeen = false;
static int nrCpuMode = 0, nrCpuT80up = 0, nrCpuT160dn = 0, nrCpuT160up = 0, nrCpuT240dn = 0;
// R221：五个行累积器走 PSRAM（PsBuf 定义见文件头部 Helpers 区）。
static PsBuf nrPlaylist, nrQtfm, nrPodFeeds, nrTvList, nrConnText;

static bool nrSambaSeen = false, nrDavSeen = false;
static String nrSmbHost, nrSmbShare, nrSmbUser, nrSmbPass;
static String nrDavUrl, nrDavUser, nrDavPass, nrDavUa;   // R690: +连接内 UA（可空）
static bool nrSubSeen = false;
static int nrSubPort = 0;
static bool nrSubHttps = false;
static String nrSubHost, nrSubUser, nrSubPass, nrSubPath;
// 播客订阅: bare "组名,URL" lines under the 播客 section header, collected here
// and written once (podcastSetFeedText replaces the whole list).
static bool nrPodFeedsSeen = false;
// 网络电视频道列表：备份文件中 "# ---- 网络电视" 分节下的裸行攒在这里，
// 解析完一次性交给 netTvSetList()，和播客/电台列表按标题分节互不混淆。
static bool nrTvSeen = false;

// 网络共享的连接列表（R135）：备份文件中 "# ---- Samba ----" 这类分节下的
// 行先原样攒起来，文件读完一次性交给 ncSetText() 校验，避免半截生效。
static int nrConnKind = -1;

static bool applyNetRadioBackup(const String &name, const String &value)
{
  if(name == "pins")
  {
    long p[3];
    if(!parseFields(value, ',', p, 3)) return false;
    if(p[0] < 1 || p[0] > 48 || p[1] < 1 || p[1] > 48 || p[2] < 1 || p[2] > 48 ||
       p[0] == p[1] || p[0] == p[2] || p[1] == p[2]) return false;
    nrBclk = (int)p[0]; nrLrc = (int)p[1]; nrDout = (int)p[2];
    nrPinsSeen = true;
    return true;
  }
  if(name == "volume")
  {
    long v;
    if(!parseNumber(value, 0, NETRADIO_VOL_MAX, v)) return false;
    nrVolume = (int)v;
    return true;
  }
  if(name == "loop")
  {
    long v;
    if(!parseNumber(value, 0, 2, v)) return false;
    nrLoop = (int)v;
    return true;
  }
  if(name == "blank")
  {
    // 熄屏: seconds, 0 = off, 5 s steps.
    long v;
    if(!parseNumber(value, 0, 90, v) || (v % 5)) return false;
    nrBlankSec = (int)v;
    nrBlankSeen = true;
    return true;
  }
  if(name == "sleep")
  {
    // 休眠: minutes, 0 = off, 1 or 5..300 in 5 minute steps.
    long v;
    if(!parseNumber(value, 0, 300, v) || (v && v != 1 && (v % 5))) return false;
    nrSleepMin = (int)v;
    nrSleepSeen = true;
    return true;
  }
  if(name == "brightness")
  {
    // 网络播放 brightness, 0 = follow the radio's.
    long v;
    if(!parseNumber(value, 0, 255, v)) return false;
    nrBrightness = (int)v;
    nrBriSeen = true;
    return true;
  }
  if(name == "theme")
  {
    // 网络播放 border colour: 0 赤 .. 6 紫.
    long v;
    if(!parseNumber(value, 0, NETRADIO_THEME_COUNT - 1, v)) return false;
    return(netRadioSetTheme((int)v));
  }
  if(name == "boot")
  {
    // R359: 开机默认启动 0=收音机 1=网络播放。setter 当场写 /netradio.cfg。
    long v;
    if(!parseNumber(value, 0, 1, v)) return false;
    return(netRadioSetDefaultBoot((int)v));
  }
  if(name == "board")
  {
    // 音频输出板型: 0 = MAX98357 直推, 1 = PCM5102 + NS4160。
    long v;
    if(!parseNumber(value, 0, NETRADIO_BOARD_COUNT - 1, v)) return false;
    return(netRadioSetBoard((int)v));
  }
  if(name == "ble")
  {
    // R696: 蓝牙模式随网络播放配置导入。只恢复既有的 bleModeIdx，
    // 由导入末尾 prefsSave(SAVE_ALL) 落盘、开机 bleInit 生效；
    // 不新写蓝牙底层，也不与 settings.BLEMode 产生第二份状态。
    long v;
    if(!parseNumber(value, 0, getTotalBluetoothModes() - 1, v)) return false;
    bleModeIdx = (uint8_t)v;
    return true;
  }
  if(name == "cpuck")
  {
    // R657: CPU 变频配置 "mode,t80up,t160dn,t160up,t240dn"，先缓存，落地时一次性校验写入。
    long p[5];
    if(!parseFields(value, ',', p, 5)) return false;
    if(!(p[0]==0 || p[0]==1 || p[0]==80 || p[0]==160 || p[0]==240)) return false;
    for(int i=1;i<5;i++) if(p[i] < 5 || p[i] > 95) return false;
    nrCpuMode=(int)p[0]; nrCpuT80up=(int)p[1]; nrCpuT160dn=(int)p[2];
    nrCpuT160up=(int)p[3]; nrCpuT240dn=(int)p[4];
    nrCpuSeen = true;
    return true;
  }
  if(name == "playlist")
  {
    // Old format: the whole list escaped onto one line.
    if(value.length() > 512U * 1024U) return false;
    // R221：追加进 PSRAM 累积器，不再 String += 渐增扩容碎内部堆。
    String un = backupUnescape(value);
    return(psAppendLine(nrPlaylist, un.c_str(), 512U * 1024U));
  }
  if(name == "station")
  {
    // New format: one "name,url" station per line. Appended in file order.
    if(value.length() > 512) return false;
    return(psAppendLine(nrPlaylist, value.c_str(), 512U * 1024U));
  }
  if(name == "qtfmtab")
  {
    // 蜻蜓FM 电台列表：新格式 [组名] + 台名,URL，独立于网络收音机列表。
    if(value.length() > 512) return false;
    return(psAppendLine(nrQtfm, value.c_str(), 200U * 1024U));
  }
  if(name == "samba")
  {
    // host|share|user|pass — exactly four fields, '|' is rejected on save.
    int p1 = value.indexOf('|');
    int p2 = (p1 < 0) ? -1 : value.indexOf('|', p1 + 1);
    int p3 = (p2 < 0) ? -1 : value.indexOf('|', p2 + 1);
    if(p3 < 0 || value.indexOf('|', p3 + 1) >= 0) return false;
    nrSmbHost  = value.substring(0, p1);
    nrSmbShare = value.substring(p1 + 1, p2);
    nrSmbUser  = value.substring(p2 + 1, p3);
    nrSmbPass  = value.substring(p3 + 1);
    nrSambaSeen = true;
    return true;
  }
  if(name == "webdav")
  {
    // url|user|pass — 老朋友备份 3 段；R690 兼容可选第 4 段 UA。
    int p1 = value.indexOf('|');
    int p2 = (p1 < 0) ? -1 : value.indexOf('|', p1 + 1);
    if(p2 < 0) return false;
    int p3 = value.indexOf('|', p2 + 1);
    if(p3 < 0)
    {
      nrDavUrl  = value.substring(0, p1);
      nrDavUser = value.substring(p1 + 1, p2);
      nrDavPass = value.substring(p2 + 1);
      nrDavUa   = "";
    }
    else
    {
      if(value.indexOf('|', p3 + 1) >= 0) return false;
      nrDavUrl  = value.substring(0, p1);
      nrDavUser = value.substring(p1 + 1, p2);
      nrDavPass = value.substring(p2 + 1, p3);
      nrDavUa   = value.substring(p3 + 1);
    }
    nrDavSeen = true;
    return true;
  }
  if(name == "podcast")
  {
    if(value.length() >= PODCAST_URL_LEN) return false;
    netRadioSetPodcastUrl(value.c_str());
    return true;
  }
  if(name == "podfeed")
  {
    // New format: one bare "组名,URL" line per subscription.
    if(value.length() > 512) return false;
    nrPodFeedsSeen = psAppendLine(nrPodFeeds, value.c_str(), 8U * 1024U);
    return(nrPodFeedsSeen);
  }
  if(name == "podfeeds")
  {
    // Subscription list with its groups ("组名,URL" per line, escaped).
    String text = backupUnescape(value);
    return(podcastSetFeedText(text.c_str()));
  }
  if(name == "subsonic")
  {
    // host|port|user|pass|https|path — six fields.
    int p1 = value.indexOf('|');
    int p2 = (p1 < 0) ? -1 : value.indexOf('|', p1 + 1);
    int p3 = (p2 < 0) ? -1 : value.indexOf('|', p2 + 1);
    int p4 = (p3 < 0) ? -1 : value.indexOf('|', p3 + 1);
    int p5 = (p4 < 0) ? -1 : value.indexOf('|', p4 + 1);
    if(p5 < 0 || value.indexOf('|', p5 + 1) >= 0) return false;
    nrSubHost  = value.substring(0, p1);
    nrSubPort  = value.substring(p1 + 1, p2).toInt();
    nrSubUser  = value.substring(p2 + 1, p3);
    nrSubPass  = value.substring(p3 + 1, p4);
    nrSubHttps = value.substring(p4 + 1, p5).toInt() != 0;
    nrSubPath  = value.substring(p5 + 1);
    nrSubSeen = true;
    return true;
  }
  return false;
}

// Write the buffered 网络播放 files, once, after the backup file has been
// parsed. Only the keys that were present in the file are touched, so older
// backups leave the stored network playback configuration as it is.
static void restoreNetRadioFiles()
{
  if(!nrPinsSeen && nrVolume < 0 && nrLoop < 0 && !nrPlaylist.len &&
     !nrQtfm.len &&
     !nrSambaSeen && !nrDavSeen && !nrSubSeen && !nrPodFeedsSeen && !nrTvSeen &&
     !nrBlankSeen && !nrSleepSeen && !nrBriSeen && !nrCpuSeen)
    return;

  // -1 leaves a stored value untouched, so a backup that only carries some of
  // these keys keeps the rest (NetRadio rewrites the whole "cfg3" file).
  if(nrPinsSeen || nrVolume >= 0 || nrBlankSeen || nrSleepSeen)
    netRadioRestoreConfig(nrPinsSeen ? nrBclk : -1, nrPinsSeen ? nrLrc : -1,
                          nrPinsSeen ? nrDout : -1, nrVolume,
                          nrBlankSeen ? nrBlankSec : -1,
                          nrSleepSeen ? nrSleepMin : -1);

  // Brightness is stored by its own setter; it rewrites the same config file.
  if(nrBriSeen) netRadioSetBrightness(nrBrightness);

  // R657: CPU 变频配置由专用 setter 校验后落盘（重写同一 netradio.cfg）。
  if(nrCpuSeen)
    netRadioSetCpuConfig(nrCpuMode, nrCpuT80up, nrCpuT160dn, nrCpuT160up, nrCpuT240dn);

  if(nrPlaylist.len)
  {
    File f = LittleFS.open(NETRADIO_PATH, "w");
    if(f) { f.write((const uint8_t *)nrPlaylist.p, nrPlaylist.len); f.close(); }
  }

  // 蜻蜓FM 电台列表写自己的 /qtfm.txt，和上面的网络收音机列表互不影响。
  if(nrQtfm.len)
    qtfmSetTableText(nrQtfm.p);

  if(nrLoop >= 0)
    netShareSetLoopMode(nrLoop);

  if(nrSambaSeen || nrDavSeen)
  {
    // Preserve the side that the backup file did not contain.
    netShareConfigSave(
      nrSambaSeen ? nrSmbHost.c_str()  : netShareSmbHost(),
      nrSambaSeen ? nrSmbShare.c_str() : netShareSmbShare(),
      nrSambaSeen ? nrSmbUser.c_str()  : netShareSmbUser(),
      nrSambaSeen ? nrSmbPass.c_str()  : netShareSmbPass(),
      nrDavSeen   ? nrDavUrl.c_str()   : netShareDavUrl(),
      nrDavSeen   ? nrDavUser.c_str()  : netShareDavUser(),
      nrDavSeen   ? nrDavPass.c_str()  : netShareDavPass(),
      nrDavSeen   ? nrDavUa.c_str()    : netShareDavUa());
  }

  if(nrSubSeen)
    subsonicConfigSave(nrSubHost.c_str(), nrSubPort, nrSubUser.c_str(),
                       nrSubPass.c_str(), nrSubHttps, nrSubPath.c_str());

  if(nrPodFeedsSeen)
    podcastSetFeedText(nrPodFeeds.p);

  if(nrTvSeen)
  {
    if(netTvSetList(nrTvList.p)) restoreApplied++;
    else restoreSkipped++;
  }

  // The import reboots the unit: the network settings are saved 5 s after a
  // change in normal use, so force them out now or the reboot loses them.
  netRadioConfigFlush();
  netShareConfigFlush();
}

// One parsed line. Returns true when the key was recognised and accepted.
// R647 审查修复（M19c）：导入链改指针+长度解析（配合 backupTick 的行级零
// String 解析），name/value 不再是每行构造的 String；比较用 bkEq、数字用
// parseNumberV，语义与原 String 版逐行一致。
static bool applySetting(const char *nameP, size_t nameN,
                         const char *valP, size_t valN, long &parsed)
{
  if(bkEq(nameP, nameN, "BattCal"))
  {
    // Battery divider: "2.11"-style decimal, 1.50..3.00.
    bool dot = false;
    if(!valN || valN > 6) return false;
    for(size_t i = 0; i < valN; i++)
    {
      const char c = valP[i];
      if(c == '.') { if(dot) return false; dot = true; }
      else if(c < '0' || c > '9') return false;
    }
    char fb[8];                       // ≤6 位数字，栈缓冲足够
    memcpy(fb, valP, valN);
    fb[valN] = '\0';
    const float factor = atof(fb);    // 与 String::toFloat 同源（atof）
    if(factor < 1.50f || factor > 3.00f) return false;
    batterySetCalibration(factor);
    return true;
  }
  if(bkEq(nameP, nameN, "Volume"))        { if(!parseNumberV(valP, valN, 0, 63, parsed)) return false; volume = parsed; return true; }
  if(bkEq(nameP, nameN, "Band"))          { if(!parseNumberV(valP, valN, 0, getTotalBands() - 1, parsed)) return false; bandIdx = parsed; return true; }
  if(bkEq(nameP, nameN, "WiFiMode"))      { if(!parseNumberV(valP, valN, 0, getTotalWiFiModes() - 1, parsed)) return false; wifiModeIdx = parsed; return true; }
  if(bkEq(nameP, nameN, "Brightness"))    { if(!parseNumberV(valP, valN, 10, 255, parsed)) return false; currentBrt = parsed; return true; }
  if(bkEq(nameP, nameN, "FmAGC"))         { if(!parseNumberV(valP, valN, 0, 127, parsed)) return false; FmAgcIdx = parsed; return true; }
  if(bkEq(nameP, nameN, "AmAGC"))         { if(!parseNumberV(valP, valN, 0, 127, parsed)) return false; AmAgcIdx = parsed; return true; }
  if(bkEq(nameP, nameN, "SsbAGC"))        { if(!parseNumberV(valP, valN, 0, 127, parsed)) return false; SsbAgcIdx = parsed; return true; }
  if(bkEq(nameP, nameN, "AmAVC"))         { if(!parseNumberV(valP, valN, 0, 127, parsed)) return false; AmAvcIdx = parsed; return true; }
  if(bkEq(nameP, nameN, "SsbAVC"))        { if(!parseNumberV(valP, valN, 0, 127, parsed)) return false; SsbAvcIdx = parsed; return true; }
  if(bkEq(nameP, nameN, "AmSoftMute"))    { if(!parseNumberV(valP, valN, 0, 127, parsed)) return false; AmSoftMuteIdx = parsed; return true; }
  if(bkEq(nameP, nameN, "SsbSoftMute"))   { if(!parseNumberV(valP, valN, 0, 127, parsed)) return false; SsbSoftMuteIdx = parsed; return true; }
  if(bkEq(nameP, nameN, "Sleep"))         { if(!parseNumberV(valP, valN, 0, 255, parsed)) return false; currentSleep = parsed; return true; }
  if(bkEq(nameP, nameN, "OffTimer"))      { if(!parseNumberV(valP, valN, 0, 240, parsed)) return false; offTimerMinutes = parsed; return true; }
  if(bkEq(nameP, nameN, "StbyTimer"))     { if(!parseNumberV(valP, valN, 0, 240, parsed)) return false; standbyTimerMinutes = parsed; return true; }
  if(bkEq(nameP, nameN, "Theme"))         { if(!parseNumberV(valP, valN, 0, getTotalThemes() - 1, parsed)) return false; themeIdx = parsed; return true; }
  if(bkEq(nameP, nameN, "RDSMode"))       { if(!parseNumberV(valP, valN, 0, getTotalRDSModes() - 1, parsed)) return false; rdsModeIdx = parsed; return true; }
  if(bkEq(nameP, nameN, "SleepMode"))     { if(!parseNumberV(valP, valN, 0, getTotalSleepModes() - 1, parsed)) return false; sleepModeIdx = parsed; return true; }
  if(bkEq(nameP, nameN, "ZoomMenu"))      { if(!parseNumberV(valP, valN, 0, 1, parsed)) return false; zoomMenu = parsed != 0; return true; }
  if(bkEq(nameP, nameN, "ScrollReverse")) { if(!parseNumberV(valP, valN, 0, 1, parsed)) return false; scrollDirection = parsed ? -1 : 1; return true; }
  if(bkEq(nameP, nameN, "EncHalfStep"))   { if(!parseNumberV(valP, valN, 0, 1, parsed)) return false; setEncoderHalfStep(parsed != 0); return true; }
  if(bkEq(nameP, nameN, "UTCOffset"))     { if(!parseNumberV(valP, valN, 0, getTotalUTCOffsets() - 1, parsed)) return false; utcOffsetIdx = parsed; return true; }
  if(bkEq(nameP, nameN, "FmRegion"))      { if(!parseNumberV(valP, valN, 0, getTotalFMRegions() - 1, parsed)) return false; FmRegionIdx = parsed; return true; }
  // Legacy key: the stereo list gained "立体声" in the middle, so an old
  // backup's 1 still means mono. New files use FmStereoMode below.
  if(bkEq(nameP, nameN, "FmStereo"))      { if(!parseNumberV(valP, valN, 0, 1, parsed)) return false; fmStereoIdx = parsed ? FM_STEREO_MONO : FM_STEREO_AUTO; return true; }
  if(bkEq(nameP, nameN, "FmStereoMode"))  { if(!parseNumberV(valP, valN, 0, getTotalFMStereoModes() - 1, parsed)) return false; fmStereoIdx = parsed; return true; }
  // Note: settings.ChargeMono from a v2.45-2 backup lands in the unknown-key
  // path below and is skipped, so restoring an older file still works.
  if(bkEq(nameP, nameN, "AudioClamp"))    { if(!parseNumberV(valP, valN, 0, 1, parsed)) return false; audioClamp = parsed != 0; return true; }
  if(bkEq(nameP, nameN, "DSPPatchset"))   { if(!parseNumberV(valP, valN, 0, PATCH_SET_COUNT, parsed)) return false; dspPatchesIdx = parsed; return true; }
  if(bkEq(nameP, nameN, "UILayout"))      { if(!parseNumberV(valP, valN, 0, getTotalUILayouts() - 1, parsed)) return false; uiLayoutIdx = parsed; return true; }
  if(bkEq(nameP, nameN, "BLEMode"))       { if(!parseNumberV(valP, valN, 0, getTotalBluetoothModes() - 1, parsed)) return false; bleModeIdx = parsed; return true; }
  if(bkEq(nameP, nameN, "USBMode"))       { if(!parseNumberV(valP, valN, 0, getTotalUSBModes() - 1, parsed)) return false; usbModeIdx = parsed; return true; }
  if(bkEq(nameP, nameN, "TCPMode"))       { if(!parseNumberV(valP, valN, 0, getTotalTCPModes() - 1, parsed)) return false; tcpModeIdx = parsed; return true; }
  return false;
}

// R647 审查修复（M19c）：改指针+长度解析（原 String 版每字段 substring 分配）。
static bool applySquelch(const char *valP, size_t valN)
{
  long fields[4];
  size_t start = 0;
  for(int i = 0; i < 4; i++)
  {
    size_t end = valN;
    if(i != 3)
    {
      const char *c = (const char *)memchr(valP + start, ',', valN - start);
      if(!c) return false;
      end = (size_t)(c - valP);
    }
    if(!parseNumberV(valP + start, end - start, 0, 255, fields[i])) return false;
    start = end + 1;
  }
  for(int i = 0; i < 4; i++) currentSquelch[i] = fields[i];
  return true;
}

// R647 审查修复（M19c）：改指针+长度解析；短键先挡（原版靠 substring 越界
// 返回空串达到同一拒绝效果），尾部 '#' 注释与空白直接在缓冲上裁。
static bool applyBand(const char *nameP, size_t nameN,
                      const char *valP, size_t valN)
{
  if(nameN < 6 || !bkStarts(nameP, nameN, "band.")) return false;
  long index;
  if(!parseNumberV(nameP + 5, nameN - 5, 0, getTotalBands() - 1, index)) return false;

  // Trim the trailing comment the export adds after the band name
  const char *fp = valP;
  size_t fn = valN;
  const char *hash = (const char *)memchr(fp, '#', fn);
  if(hash) fn = (size_t)(hash - fp);
  // The export writes "|usbCal|lsbCal   # 波段名": cutting at '#' leaves the
  // spaces that separate the values from the comment, and the numeric parser
  // rejects whitespace, so every band line used to be skipped on import.
  while(fn && isspace((unsigned char)fp[0])) { fp++; fn--; }
  while(fn && isspace((unsigned char)fp[fn - 1])) fn--;

  long values[6];
  if(!parseFieldsV(fp, fn, '|', values, 6)) return false;
  if(values[0] < 0 || values[0] > 1000000000L) return false;
  if(values[1] < 0 || values[1] > getTotalModes() - 1) return false;
  // Step and bandwidth indices are clamped again by selectBand(), but keeping
  // them in a sane window avoids relying on that correction.
  if(values[2] < 0 || values[2] > 31) return false;
  if(values[3] < 0 || values[3] > 15) return false;
  if(values[4] < -MAX_CAL || values[4] > MAX_CAL) return false;
  if(values[5] < -MAX_CAL || values[5] > MAX_CAL) return false;

  // The frequency has to fall inside the band and the modulation has to be one
  // the band can receive. Without this a hand-edited backup file puts an
  // impossible tuning state into the band table, and the receiver is handed it
  // on the next band switch.
  Memory probe = {};
  probe.freq = values[0];
  probe.band = index;
  probe.mode = values[1];
  if(!isMemoryInBand(&bands[index], &probe)) return false;

  Band &band = bands[index];
  band.currentFreq    = values[0];
  band.bandMode       = values[1];
  band.currentStepIdx = values[2];
  band.bandwidthIdx   = values[3];
  band.usbCal         = values[4];
  band.lsbCal         = values[5];
  return true;
}

// R647 审查修复（M19c）：改指针+长度解析（同 applyBand）。
static bool applyVfo(const char *nameP, size_t nameN,
                     const char *valP, size_t valN)
{
  if(nameN < 5 || !bkStarts(nameP, nameN, "vfo.")) return false;
  long index;
  if(!parseNumberV(nameP + 4, nameN - 4, 0, 1, index)) return false;

  long values[5];
  if(!parseFieldsV(valP, valN, '|', values, 5)) return false;
  if(values[0] < 0 || values[0] > 1000000000L) return false;
  if(values[1] < 0 || values[1] > getTotalBands() - 1) return false;
  if(values[2] < 0 || values[2] > getTotalModes() - 1) return false;
  if(values[3] < 0 || values[3] > 31) return false;
  if(values[4] < 0 || values[4] > 15) return false;

  // Same rule as for a band: the stored VFO must be a receivable combination.
  Memory probe = {};
  probe.freq = values[0];
  probe.band = values[1];
  probe.mode = values[2];
  if(probe.freq && !isMemoryInBand(&bands[probe.band], &probe)) return false;

  vfos[index].freq         = values[0];
  vfos[index].band         = values[1];
  vfos[index].mode         = values[2];
  vfos[index].stepIdx      = values[3];
  vfos[index].bandwidthIdx = values[4];
  return true;
}

// R647 审查修复（M19c）：改指针+长度解析——99 条存储电台是导入里最大的
// 一块，原版每行 4-5 个 substring 分配。
static bool applyMemory(const char *nameP, size_t nameN,
                        const char *valP, size_t valN)
{
  if(nameN < 8 || !bkStarts(nameP, nameN, "memory.")) return false;
  long index;
  if(!parseNumberV(nameP + 7, nameN - 7, 0, getTotalMemories() - 1, index)) return false;

  const char *p1 = (const char *)memchr(valP, '|', valN);
  const char *p2 = p1 ? (const char *)memchr(p1 + 1, '|', valN - (size_t)(p1 + 1 - valP)) : nullptr;
  const char *p3 = p2 ? (const char *)memchr(p2 + 1, '|', valN - (size_t)(p2 + 1 - valP)) : nullptr;
  if(!p1 || !p2 || !p3) return false;
  const size_t first = (size_t)(p1 - valP);
  const size_t second = (size_t)(p2 - valP);
  const size_t third = (size_t)(p3 - valP);

  long freq, band, mode;
  if(!parseNumberV(valP, first, 0, 1000000000L, freq)) return false;
  if(!parseNumberV(valP + first + 1, second - first - 1, 0, getTotalBands() - 1, band)) return false;
  if(!parseNumberV(valP + second + 1, third - second - 1, 0, getTotalModes() - 1, mode)) return false;

  Memory mem = {};
  mem.freq = freq;
  mem.band = band;
  mem.mode = mode;

  // Names are UTF-8 and at most MEMORY_NAME_LEN - 1 bytes. Cut on a character
  // boundary so the display never gets half a Chinese character.
  const char *label = valP + third + 1;
  size_t length = valN - third - 1;
  if(length > MEMORY_NAME_LEN - 1) length = MEMORY_NAME_LEN - 1;
  while(length && ((uint8_t)label[length] & 0xc0) == 0x80) length--;

  char text[MEMORY_NAME_LEN] = {};
  size_t used = 0;
  for(size_t i = 0; i < length && used < MEMORY_NAME_LEN - 1; i++)
  {
    uint8_t c = (uint8_t)label[i];
    if(c < 0x20 || c == 0x7f) continue;
    text[used++] = (char)c;
  }
  text[used] = '\0';
  memcpy(mem.name, text, used + 1);

  // A slot that cannot be received is not imported: tuning to it would either
  // be refused at recall time or send an unknown mode to the receiver.
  if(mem.freq && !isMemoryInBand(&bands[mem.band], &mem)) return false;

  setMemory(index, mem);
  return true;
}

// R647 审查修复（M19c）：改指针+长度解析。putString 需要 NUL 结尾的值，
// 由调用方在导入行缓冲上临时截断保证（backupTick 单线程使用私有缓冲）。
static bool applyNetwork(const char *nameP, size_t nameN,
                         const char *valueP, size_t valueN, bool &written)
{
  written = true;
  if(bkEq(nameP, nameN, "loginusername")) { prefs.putString("loginusername", valueP); return true; }
  if(bkEq(nameP, nameN, "loginpassword")) { prefs.putString("loginpassword", valueP); return true; }
  if(bkEq(nameP, nameN, "scanhidden"))
  {
    long parsed;
    if(!parseNumberV(valueP, valueN, 0, 1, parsed)) return false;
    prefs.putBool("wifiscanhidden", parsed != 0);
    return true;
  }
  // R666：wifiauto 不导入（临时开关，重启回默认开；详见 R666 台账）。

  // R665：与导出端配套，导入全部 MAX_WIFI_NETWORKS(9) 个槽位（原来只到 3）。
  // 键名 "ssidN/passN"（N 从 1 起）与导出键 network.ssidN/passN 去前缀后一致。
  for(int j = 1; j <= MAX_WIFI_NETWORKS; j++)
  {
    char ssid[16], pass[16], pkey[16];
    snprintf(ssid, sizeof(ssid), "ssid%d", j);
    snprintf(pass, sizeof(pass), "pass%d", j);
    // R647（M19c）：NVS 键名改 snprintf 拼，不再 String("wifissid")+String(j)。
    if(bkEq(nameP, nameN, ssid))
    {
      snprintf(pkey, sizeof(pkey), "wifissid%d", j);
      prefs.putString(pkey, valueP);
      return true;
    }
    if(bkEq(nameP, nameN, pass))
    {
      snprintf(pkey, sizeof(pkey), "wifipass%d", j);
      prefs.putString(pkey, valueP);
      return true;
    }
  }

  written = false;
  return false;
}

bool backupRequestRestore()
{
  if(restoreRequested || restoreActive) return false;
  restoreRequested = true;
  return true;
}

bool backupTick()
{
  // R191aw: restart is normally pulled in by backupRestoreWebAcked() once the
  // result page has been sent; this timer is only the disconnect fallback.
  if(restartAt && (int32_t)(millis() - restartAt) >= 0)
  {
    restartAt = 0;
    Serial.println("Backup restored, restarting");
    Serial.flush();
    ESP.restart();
  }

  if(!restoreRequested) return false;
  restoreRequested = false;
  restoreActive = true;

  restoreApplied = 0;
  restoreSkipped = 0;
  restoreError = nullptr;
  nrPinsSeen = false; nrVolume = -1;
  nrCpuSeen = false;   // R657
  psBufReset(nrPlaylist);
  psBufReset(nrQtfm);
  nrConnKind = -1;
  psBufReset(nrConnText);
  nrSambaSeen = false; nrDavSeen = false;
  nrBlankSeen = false; nrSleepSeen = false; nrBriSeen = false;
  // R647 审查修复（M13）：补齐上次漏掉的「导入写入类」静态状态——第一次
  // 导入含 subsonic=/podfeed= 等键但整体失败（不重启）时，这些残留会让
  // 第二次导入把旧账号/旧订阅再写回去。对照 restoreNetRadioFiles() 的全部
  // 写入点逐一补上（被 nrPinsSeen/nrBlankSeen 等标志门控的纯数值不补：标志
  // 已在上面复位，旧值不可达）。
  nrLoop = -1;
  nrSmbHost = nrSmbShare = nrSmbUser = nrSmbPass = "";
  nrDavUrl = nrDavUser = nrDavPass = nrDavUa = "";
  nrSubSeen = false; nrSubPort = 0; nrSubHttps = false;
  nrSubHost = nrSubUser = nrSubPass = nrSubPath = "";
  nrPodFeedsSeen = false;
  psBufReset(nrPodFeeds);

  backupReadLineReset();   // R226：每次导入前重置持久块缓冲与偏移

  File file = LittleFS.open(BACKUP_TMP_PATH, "r");
  if(!file)
  {
    restoreError = "找不到上传的配置文件。";
    // R647 审查修复（H7）：结果不再回给网页（提交即回执），改记 sysLog。
    sysLog("bkup", "导入失败：%s", restoreError);
    restoreWebSubmitted = false;
    restoreActive = false;
    return false;
  }

  bool networkOpen = false;
  bool seenFormat = false;
  // The 播客 block writes bare "组名,URL" lines, which would otherwise look
  // like radio stations; a "# ----" header switches the section.
  bool podcastSection = false;
  bool qtfmSection = false;
  bool tvSection = false;

  nrTvSeen = false;
  psBufReset(nrTvList);

  while(true)
  {
    const char *rawLine = nullptr; size_t rawLen = 0;
    if(!backupReadLine(file, &rawLine, &rawLen)) break;

    // R224：超长旧格式行（playlist=/podfeeds=）直接走 PSRAM，不经 String。
    const char *eqRaw = (const char *)memchr(rawLine, '=', rawLen);
    if(eqRaw && rawLen > 1024)
    {
      const size_t klen = (size_t)(eqRaw - rawLine);
      const char *val = eqRaw + 1;
      const size_t vlen = rawLen - klen - 1;
      if(klen == 8 && !strncmp(rawLine, "playlist", 8))
      {
        if(backupUnescapeToPsram(nrPlaylist, val, vlen, 512U * 1024U))
        {
          psAppendBytes(nrPlaylist, "\n", 1, 512U * 1024U);
          restoreApplied++;
        }
        else restoreSkipped++;
        continue;
      }
      if(klen == 8 && !strncmp(rawLine, "podfeeds", 8))
      {
        PsBuf tmp;
        if(backupUnescapeToPsram(tmp, val, vlen, 512U * 1024U) &&
           tmp.p && podcastSetFeedText(tmp.p)) restoreApplied++;
        else restoreSkipped++;
        psBufReset(tmp);
        continue;
      }
    }

    // R647 审查修复（M19c）：普通行不再 String line(rawLine,rawLen)+trim+substring
    // ——千行配置每次导入 ≈4000 次内部堆小分配（审查 M19c），全部改为在
    // rawLine 上手工 trim + memchr/memcmp 解析；行为与 String 版逐行等价。
    // 行缓冲来自 backupReadLine 的私有 PSRAM 块且已 NUL 结尾，trim 只动
    // 指针/长度；需要整行 NUL 结尾的旧接口（ncKindFromHeader / putString /
    // eibiSetCustomUrl）用「暂存字节→写 0→还原」零拷贝截断，用完恢复原样。
    const char *ls = rawLine;
    size_t ll = rawLen;
    while(ll && isspace((unsigned char)*ls)) { ls++; ll--; }
    while(ll && isspace((unsigned char)ls[ll - 1])) ll--;
    if(!ll || ls[0] == '#')
    {
      if(ll >= 5 && memcmp(ls, "# ----", 5) == 0)
      {
        podcastSection = bkContains(ls, ll, "播客");
        qtfmSection    = bkContains(ls, ll, "蜻蜓FM");
        tvSection      = bkContains(ls, ll, "网络电视");
        char *head = (char *)ls;
        const char headSaved = head[ll];
        head[ll] = '\0';
        // 网络共享分节："# ---- Samba ----" 等；其它标题（如旧的合写标题
        // "# ---- Samba / WebDAV / Subsonic ----"）一律不算，保持兼容。
        nrConnKind = ncKindFromHeader(head);
        if(nrConnKind >= 0)
        {
          psAppendLine(nrConnText, head, 64U * 1024U);
        }
        head[ll] = headSaved;
      }
      continue;
    }

    if(nrConnKind >= 0)
    {
      // 连接列表行：名称,字段|字段…，原样攒着，最后统一校验落盘。
      psAppendLineN(nrConnText, ls, ll, 16U * 1024U);
      restoreApplied++;
      continue;
    }

    const char *eqPos = (const char *)memchr(ls, '=', ll);
    const char *cmPos = (const char *)memchr(ls, ',', ll);
    const int equals = eqPos ? (int)(eqPos - ls) : -1;
    const int comma = cmPos ? (int)(cmPos - ls) : -1;
    // A bare "名称,URL" line is a playlist entry: the export writes stations
    // without a key. A URL may contain '=' (query strings), so the comma
    // decides — every key=value line has its '=' before any comma.
    if(equals < 0 || (comma > 0 && comma < equals))
    {
      // 网络电视分节：四段 "分组|频道名|视频URL|音频URL" 裸行原样攒着，最后写 /nettv.cfg。
      // 必须排在播客/电台之前，否则会被当成电台订阅吞掉。
      if(tvSection)
      {
        if(psAppendLineN(nrTvList, ls, ll, 32U * 1024U))
        {
          nrTvSeen = true;
          restoreApplied++;
        }
        else restoreSkipped++;
        continue;
      }
      if(qtfmSection)
      {
        // 原逻辑（applyNetRadioBackup 的 "qtfmtab" 分支）：行 ≤512 字节才收。
        if(ll <= 512 && psAppendLineN(nrQtfm, ls, ll, 200U * 1024U)) restoreApplied++;
        else restoreSkipped++;
        continue;
      }
      if(podcastSection)
      {
        // 原逻辑（"podfeed" 分支）：行超 512 不动 nrPodFeedsSeen；追加结果
        // 决定 nrPodFeedsSeen（与原版逐行覆盖一致）。
        bool ok = false;
        if(comma > 0 && ll <= 512)
          ok = nrPodFeedsSeen = psAppendLineN(nrPodFeeds, ls, ll, 8U * 1024U);
        if(ok) restoreApplied++;
        else restoreSkipped++;
        continue;
      }
      // "[组名]" group lines belong to the playlist block as well, so a backup
      // restores the grouping exactly as it was exported.
      const bool groupLine = ll > 2 && ls[0] == '[' && ls[ll - 1] == ']';
      if((comma > 0 || groupLine) && ll <= 512 &&
         psAppendLineN(nrPlaylist, ls, ll, 512U * 1024U))
        restoreApplied++;
      else restoreSkipped++;
      continue;
    }
    if(equals == 0) { restoreSkipped++; continue; }

    // key = ls[0..equals) 再 trim；value = ls[equals+1..ll) 再 trim（与原
    // key.trim()/value.trim() 一致）。
    const char *ks = ls;
    size_t kn = (size_t)equals;
    while(kn && isspace((unsigned char)ks[0])) { ks++; kn--; }
    while(kn && isspace((unsigned char)ks[kn - 1])) kn--;
    const char *vs = ls + equals + 1;
    size_t vn = ll - (size_t)equals - 1;
    while(vn && isspace((unsigned char)vs[0])) { vs++; vn--; }
    while(vn && isspace((unsigned char)vs[vn - 1])) vn--;

    long parsed = 0;

    if(bkEq(ks, kn, "format"))            { seenFormat = true; restoreApplied++; continue; }
    if(bkEq(ks, kn, "app") ||
       bkEq(ks, kn, "settings.version") ||
       bkEq(ks, kn, "bands.version") ||
       bkEq(ks, kn, "memories.version"))  { restoreApplied++; continue; }

    if(bkStarts(ks, kn, "settings."))
    {
      if(bkEq(ks + 9, kn - 9, "Squelch"))
      {
        if(applySquelch(vs, vn)) restoreApplied++; else restoreSkipped++;
        continue;
      }
      if(applySetting(ks + 9, kn - 9, vs, vn, parsed)) restoreApplied++; else restoreSkipped++;
      continue;
    }

    if(bkStarts(ks, kn, "network."))
    {
      if(!networkOpen) { prefs.begin("network", false, STORAGE_PARTITION); networkOpen = true; }
      // putString 需要 NUL 结尾的值：在行缓冲上临时截断，调完还原。
      char *vbuf = (char *)vs;
      const char vsaved = vbuf[vn];
      vbuf[vn] = '\0';
      bool written = false;
      const bool okNetwork = applyNetwork(ks + 8, kn - 8, vbuf, vn, written);
      vbuf[vn] = vsaved;
      if(okNetwork && written) restoreApplied++;
      else restoreSkipped++;
      continue;
    }

    if(bkStarts(ks, kn, "vfo.active"))
    {
      if(parseNumberV(vs, vn, 0, 1, parsed)) { vfoIdx = parsed; restoreApplied++; }
      else restoreSkipped++;
      continue;
    }

    if(bkStarts(ks, kn, "vfo."))
    {
      if(applyVfo(ks, kn, vs, vn)) restoreApplied++; else restoreSkipped++;
      continue;
    }

    if(bkStarts(ks, kn, "band."))
    {
      if(applyBand(ks, kn, vs, vn)) restoreApplied++; else restoreSkipped++;
      continue;
    }

    if(bkStarts(ks, kn, "memory."))
    {
      if(applyMemory(ks, kn, vs, vn)) restoreApplied++; else restoreSkipped++;
      continue;
    }

    if(bkStarts(ks, kn, "eibi."))
    {
      const char *ename = ks + 5;
      const size_t enameN = kn - 5;
      int index = -1;
      if(bkEq(ename, enameN, "url1")) index = 0;
      else if(bkEq(ename, enameN, "url2")) index = 1;
      else if(bkEq(ename, enameN, "url3")) index = 2;

      // eibiSetCustomUrl 收 const char*：同样用临时 NUL 截断。
      char *vbuf = (char *)vs;
      const char vsaved = vbuf[vn];
      vbuf[vn] = '\0';
      const char *error = nullptr;
      const bool eibiOk = (index >= 0 && eibiSetCustomUrl(index, vbuf, &error));
      vbuf[vn] = vsaved;
      if(eibiOk) restoreApplied++;
      else restoreSkipped++;
      continue;
    }

    if(bkStarts(ks, kn, "netradio."))
    {
      // R647（M19c）：applyNetRadioBackup 是 160 行的旧解析链，保持 String
      // 签名不动，只在边界构造一次 name/value（这类键每份配置通常不到 15
      // 行，剩余分配可忽略）。
      String name(ks + 9, kn - 9);
      String value(vs, vn);
      if(applyNetRadioBackup(name, value)) restoreApplied++;
      else restoreSkipped++;
      continue;
    }

    // Unknown keys are tolerated: a newer firmware may have added settings
    // that this build simply does not know about.
    restoreSkipped++;
  }

  file.close();
  LittleFS.remove(BACKUP_TMP_PATH);

  // 连接列表：整段校验通过才替换 /netconn.txt（顺序不变，已选中的账号也就
  // 不会跑偏），随后把每类当前账号重新写进生效配置。
  if(nrConnText.len)
  {
    String err;
    if(ncSetText(nrConnText.p, err))
    {
      for(int k = 0; k < NC_KIND_COUNT; k++)
        if(ncCount(k) > 0) ncApply(k, ncActive(k));
      restoreApplied++;
    }
    else restoreSkipped++;
  }

  if(networkOpen) prefs.end();

  // Persist the 网络播放 files (playlist / I2S wiring + volume / Samba+WebDAV)
  // from the buffered values; the restart below makes the loaders read them.
  restoreNetRadioFiles();

  if(!seenFormat)
  {
    restoreError = "文件不是 ATS-Mini 配置文件（缺少 format 行）。";
    // R647 审查修复（H7）：结果改记 sysLog。
    sysLog("bkup", "导入失败：%s", restoreError);
    restoreWebSubmitted = false;
    restoreActive = false;
    return false;
  }

  if(restoreApplied < 10)
  {
    restoreError = "配置文件里没有可用的设置项。";
    // R647 审查修复（H7）：结果改记 sysLog。
    sysLog("bkup", "导入失败：%s", restoreError);
    restoreWebSubmitted = false;
    restoreActive = false;
    return false;
  }

  // prefsSave(SAVE_ALL) would overwrite the imported VFO slot with the state
  // the receiver is in right now, so drop that flag for the one save.
  bool wasInitialized = vfoInitialized;
  vfoInitialized = false;
  prefsSave(SAVE_ALL);
  vfoInitialized = wasInitialized;

  Serial.printf("Backup restored: %d applied, %d skipped\n", restoreApplied, restoreSkipped);
  Serial.flush();

  // R647 审查修复（H7）：应用/跳过详情不再回给网页（提交即回执），改记
  // sysLog——浏览器中途断开也不丢，事后 /log 可查。
  sysLog("bkup", "导入完成：应用 %d 项，跳过 %d 项，即将重启", restoreApplied, restoreSkipped);

  restartAt = millis() + 9000;   // R191aw: 兑底；结果页发完握手后提前到 ~1.5s
  // R647 审查修复（H7）：网页提交的导入，回执页早在提交时就已发出（小页，
  // 发送无风险），无需再等 9 秒握手兑底——解析完成即按已握手处理。
  if(restoreWebSubmitted)
  {
    restoreWebSubmitted = false;
    restartAt = millis() + 1500;
  }
  // 先发布完成时间再清除 active：状态查询不会看到「既不运行也未完成」的瞬态。
  restoreActive = false;
  return true;
}

// R647 审查修复（H7）：webRestoreComplete() 改为提交即回执后，在回执页发出
// 后调用本函数（取代原 backupRestoreWebAcked 的握手语义：那时解析尚未开始、
// restartAt 还是 0，旧握手函数是空操作）。置位后解析完成即 ~1.5 秒重启。
void backupRestoreWebSubmitted()
{
  restoreWebSubmitted = true;
}

// R647 审查修复（H7）：backupRestoreDone/Applied/Skipped/Error 四个结果查询
// 函数的唯一调用者 webRestoreComplete() 已改为提交即回执（不再等待解析结果），
// 连同 backupRestoreWebAcked() 一并移除（死代码清理，同 L18/L21 审查精神）。
// backupRestorePending() 保留：Web.cpp onDisconnect 的临时文件门控仍在用。

// R191aw: 导入解析中（pending）或已写完等重启（done）都算导入占用，
// Wi-Fi 模式切换入口用它拦截，避免 netInit() 重建 AP 断链删临时文件。
bool backupImportBusy()
{
  return restoreRequested || restoreActive || restartAt != 0;
}

bool backupRestorePending()
{
  return restoreRequested || restoreActive;
}

// R654（阿龙要求改回）：导入结果查询——webRestoreComplete 等待解析完成后
// 显示「已导入 X 项，跳过 Y 行」给浏览器看。
int  backupRestoreApplied()  { return restoreApplied; }
int  backupRestoreSkipped()  { return restoreSkipped; }
const char *backupRestoreError() { return restoreError; }
bool backupRestoreDone()     { return restartAt != 0; }
