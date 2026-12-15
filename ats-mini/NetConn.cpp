#include "Common.h"
#include <LittleFS.h>
#include <esp_heap_caps.h>
#include <strings.h>
#include <freertos/FreeRTOS.h>    // R647(L16): ncSetText 临界区用 portMUX
#include <freertos/portmacro.h>
#include "NetConn.h"
#include "NetShare.h"
#include "HeapTrace.h"
#include "Subsonic.h"
#include "SysLog.h"

#define NC_ACT_PATH "/netconn.act"

struct NcEntry
{
  char name[32];   // 列表里显示的名字（可中文）
  char a[192];     // SMB:主机  DAV:地址  SUB:主机
  char b[32];      // SMB:共享名  SUB:端口
  char c[48];      // 用户名
  char d[48];      // 密码
  char e[8];       // SUB: https 1/0
  char f[40];      // SUB: 路径前缀
  char g[64];      // R690: DAV 第4段 UA（可空，与 Audio m_httpUserAgent[64] 同长）
};

static NcEntry *ncBuf = nullptr;      // 27 条，PSRAM 约 11 KB
static uint8_t ncUsed[NC_KIND_COUNT];
static uint8_t ncActiveIdx[NC_KIND_COUNT];
static bool ncReady = false;
// R647 审查修复：L16 —— ncSetText 换表/提交/回滚的自旋锁。此前「攒 tmp→提交
// memcpy(→saved)」全程无锁，指针与计数是非原子多步写，读侧能看到
// 「新表指针+旧计数」这类混合态；把切换点包进临界区后窗口缩到切换瞬间
// （读侧不锁，解析期读到半张表属文本级风险，已可接受）。
static portMUX_TYPE ncSetMux = portMUX_INITIALIZER_UNLOCKED;

static NcEntry *ncAt(int kind, int idx)
{
  if(!ncBuf || kind < 0 || kind >= NC_KIND_COUNT) return(nullptr);
  if(idx < 0 || idx >= (int)ncUsed[kind]) return(nullptr);
  return(&ncBuf[kind * NC_PER_KIND + idx]);
}

static void ncEnsure()
{
  if(ncBuf) return;
  ncBuf = (NcEntry *)htMalloc(HT_CONNECTION, sizeof(NcEntry) * NC_KIND_COUNT * NC_PER_KIND,
                              MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if(!ncBuf)
  {
    sysLog("net", "netconn 分配失败（PSRAM）");
    return;
  }
  memset(ncBuf, 0, sizeof(NcEntry) * NC_KIND_COUNT * NC_PER_KIND);
}

static int ncKindFromName(const char *s)
{
  if(!s) return(-1);
  if(!strcasecmp(s, "samba") || !strcasecmp(s, "smb")) return(NC_KIND_SMB);
  if(!strcasecmp(s, "webdav") || !strcasecmp(s, "dav")) return(NC_KIND_DAV);
  if(!strcasecmp(s, "subsonic") || !strcasecmp(s, "sub")) return(NC_KIND_SUB);
  return(-1);
}

static void ncTrim(char *s)
{
  if(!s) return;
  char *p = s;
  while(*p == ' ' || *p == '\t') p++;
  if(p != s) memmove(s, p, strlen(p) + 1);
  int n = (int)strlen(s);
  while(n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r')) s[--n] = '\0';
}

// 备份文件里的分节标题："# ---- Samba ----"（WebDAV / Subsonic 同理）。
// 认不出（包括旧的 "# ---- Samba / WebDAV / Subsonic ----" 合写标题）返回 -1。
int ncKindFromHeader(const char *line)
{
  if(!line || strncmp(line, "# ---- ", 7)) return(-1);
  const char *s = line + 7;
  const char *end = strstr(s, " ----");
  if(!end) return(-1);
  char nm[24];
  const size_t n = (size_t)(end - s);
  if(n >= sizeof(nm)) return(-1);
  memcpy(nm, s, n);
  nm[n] = '\0';
  ncTrim(nm);
  return(ncKindFromName(nm));
}

static bool ncHasScheme(const char *s, const char *scheme)
{
  return(s && !strncasecmp(s, scheme, strlen(scheme)));
}

// 把一行 "名称,字段…" 解析进表里。errLine 为 0 表示成功。
// 备份文件用的是 "名称,字段|字段…"（名称与其余字段之间 ','，字段之间 '|'）；
// 两种写法都认，'|' 在保存时被拒绝，所以不会和值本身混淆。
static bool ncParseLine(int kind, char *line, const char *f[8], int &nf)
{
  nf = 0;
  char *pipe = strchr(line, '|');
  char *comma = strchr(line, ',');
  if(pipe && (!comma || comma > pipe)) return(false);  // 有 '|' 却没先写名称','

  f[nf++] = line;
  if(pipe)
  {
    *comma = '\0';
    f[nf++] = comma + 1;
    for(char *p = comma + 1; *p; p++)
      if(*p == '|') { *p = '\0'; if(nf < 8) f[nf++] = p + 1; }
  }
  else
  {
    for(char *p = line; *p; p++)
      if(*p == ',') { *p = '\0'; if(nf < 8) f[nf++] = p + 1; }
  }
  for(int i = 0; i < nf; i++) ncTrim((char *)f[i]);

  NcEntry *e = (ncBuf && ncUsed[kind] < NC_PER_KIND)
                 ? &ncBuf[kind * NC_PER_KIND + ncUsed[kind]] : nullptr;
  if(!e) return(false);
  memset(e, 0, sizeof(*e));
  strlcpy(e->name, f[0], sizeof(e->name));
  if(!e->name[0]) return(false);

  if(kind == NC_KIND_SMB)
  {
    if(nf < 3) return(false);
    // Samba 只填主机/IP，不允许带任何协议前缀
    if(strstr(f[1], "://") || ncHasScheme(f[1], "smb")) return(false);
    if(strchr(f[1], '/')) return(false);
    strlcpy(e->a, f[1], sizeof(e->a));
    strlcpy(e->b, f[2], sizeof(e->b));
    if(nf > 3) strlcpy(e->c, f[3], sizeof(e->c));
    if(nf > 4) strlcpy(e->d, f[4], sizeof(e->d));
    if(!e->a[0] || !e->b[0]) return(false);
  }
  else if(kind == NC_KIND_DAV)
  {
    if(nf < 2) return(false);
    char url[192];
    strlcpy(url, f[1], sizeof(url));
    if(!strstr(url, "://"))                     // 不带前缀按 http
    {
      char tmp[192];
      snprintf(tmp, sizeof(tmp), "http://%s", url);
      strlcpy(url, tmp, sizeof(url));
    }
    if(!ncHasScheme(url, "http://") && !ncHasScheme(url, "https://")) return(false);
    strlcpy(e->a, url, sizeof(e->a));
    if(nf > 2) strlcpy(e->c, f[2], sizeof(e->c));
    if(nf > 3) strlcpy(e->d, f[3], sizeof(e->d));
    if(nf > 4)
    {
      // R690: 第 4 段是连接内 UA（可省略，最长 63 字，和音频库 UA 缓冲同长）
      if(strlen(f[4]) >= sizeof(e->g)) return(false);
      strlcpy(e->g, f[4], sizeof(e->g));
    }
  }
  else // Subsonic
  {
    if(nf < 3) return(false);
    char host[192];
    strlcpy(host, f[1], sizeof(host));
    bool https = false;
    if(ncHasScheme(host, "https://")) { https = true; memmove(host, host + 8, strlen(host + 8) + 1); }
    else if(ncHasScheme(host, "http://")) { https = false; memmove(host, host + 7, strlen(host + 7) + 1); }
    else if(nf > 5) https = (f[5][0] == '1' || !strcasecmp(f[5], "on") || !strcasecmp(f[5], "true"));
    int port = atoi(f[2]);
    if(port < 1 || port > 65535) port = 4533;
    strlcpy(e->a, host, sizeof(e->a));
    snprintf(e->b, sizeof(e->b), "%d", port);
    if(nf > 3) strlcpy(e->c, f[3], sizeof(e->c));
    if(nf > 4) strlcpy(e->d, f[4], sizeof(e->d));
    strlcpy(e->e, https ? "1" : "0", sizeof(e->e));
    if(nf > 6) strlcpy(e->f, f[6], sizeof(e->f));
  }
  ncUsed[kind]++;
  return(true);
}

static void ncLoadActive()
{
  memset(ncActiveIdx, 0, sizeof(ncActiveIdx));
  if(!LittleFS.exists(NC_ACT_PATH)) return;
  File f = LittleFS.open(NC_ACT_PATH, "r");
  if(!f) return;
  while(f.available())
  {
    String line = f.readStringUntil('\n');
    line.trim();
    int k, i;
    if(sscanf(line.c_str(), "act,%d,%d", &k, &i) == 2 &&
       k >= 0 && k < NC_KIND_COUNT && i >= 0 && i < NC_PER_KIND)
      ncActiveIdx[k] = (uint8_t)i;
  }
  f.close();
}

static void ncSaveActive()
{
  File f = LittleFS.open(NC_ACT_PATH, "w");
  if(!f) return;
  for(int k = 0; k < NC_KIND_COUNT; k++) f.printf("act,%d,%d\n", k, (int)ncActiveIdx[k]);
  f.close();
}

static bool ncSaveFile()
{
  if(!ncBuf) return(false);
  File f = LittleFS.open(NC_PATH, "w");
  if(!f) return(false);
  // 文件、网页框、备份文件三者同一格式："# ---- 协议 ----" 分节 + 竖线字段。
  f.print(ncTextSections());
  f.close();
  return(true);
}

// 首次升级：把现有的单份配置搬成列表第一条。
static void ncMigrate()
{
  ncEnsure();
  if(!ncBuf) return;
  bool any = false;
  if(netShareSmbConfigured())
  {
    NcEntry *e = &ncBuf[NC_KIND_SMB * NC_PER_KIND + 0];
    strlcpy(e->name, "默认", sizeof(e->name));
    strlcpy(e->a, netShareSmbHost(), sizeof(e->a));
    strlcpy(e->b, netShareSmbShare(), sizeof(e->b));
    strlcpy(e->c, netShareSmbUser(), sizeof(e->c));
    strlcpy(e->d, netShareSmbPass(), sizeof(e->d));
    ncUsed[NC_KIND_SMB] = 1;
    any = true;
  }
  if(netShareDavConfigured())
  {
    NcEntry *e = &ncBuf[NC_KIND_DAV * NC_PER_KIND + 0];
    strlcpy(e->name, "默认", sizeof(e->name));
    strlcpy(e->a, netShareDavUrl(), sizeof(e->a));
    strlcpy(e->c, netShareDavUser(), sizeof(e->c));
    strlcpy(e->d, netShareDavPass(), sizeof(e->d));
    strlcpy(e->g, netShareDavUa(), sizeof(e->g));
    ncUsed[NC_KIND_DAV] = 1;
    any = true;
  }
  if(subsonicConfigured())
  {
    NcEntry *e = &ncBuf[NC_KIND_SUB * NC_PER_KIND + 0];
    strlcpy(e->name, "默认", sizeof(e->name));
    strlcpy(e->a, subsonicHost(), sizeof(e->a));
    snprintf(e->b, sizeof(e->b), "%d", subsonicPort());
    strlcpy(e->c, subsonicUser(), sizeof(e->c));
    strlcpy(e->d, subsonicPass(), sizeof(e->d));
    strlcpy(e->e, subsonicUseHttps() ? "1" : "0", sizeof(e->e));
    strlcpy(e->f, subsonicPath(), sizeof(e->f));
    ncUsed[NC_KIND_SUB] = 1;
    any = true;
  }
  if(any)
  {
    ncSaveFile();
    sysLog("net", "网络共享配置已迁移到 %s", NC_PATH);
  }
}

static void ncParseAll()
{
  ncEnsure();
  memset(ncUsed, 0, sizeof(ncUsed));
  if(!ncBuf) return;
  if(!LittleFS.exists(NC_PATH)) return;
  File f = LittleFS.open(NC_PATH, "r");
  if(!f) return;
  int kind = -1;
  while(f.available())
  {
    String line = f.readStringUntil('\n');
    line.trim();
    if(!line.length()) continue;
    if(line[0] == '#')
    {
      // 兼容备份文件那种 "# ---- Samba ----" 分节标题；其它注释忽略。
      const int hk = ncKindFromHeader(line.c_str());
      if(hk >= 0) kind = hk;
      continue;
    }
    if(line[0] == '[')
    {
      int close = line.indexOf(']');
      if(close < 0) continue;
      line = line.substring(1, close);
      line.trim();
      kind = ncKindFromName(line.c_str());
      continue;
    }
    if(kind < 0) continue;
    char buf[448];
    strlcpy(buf, line.c_str(), sizeof(buf));
    const char *fld[8];
    int nf = 0;
    ncParseLine(kind, buf, fld, nf);
  }
  f.close();
}

void ncInit()
{
  if(ncReady) return;
  ncReady = true;
  ncEnsure();
  if(!ncBuf) return;
  if(!LittleFS.exists(NC_PATH)) ncMigrate();
  ncParseAll();
  ncLoadActive();
}

int ncCount(int kind)
{
  if(kind < 0 || kind >= NC_KIND_COUNT) return(0);
  return((int)ncUsed[kind]);
}

const char *ncName(int kind, int idx)
{
  NcEntry *e = ncAt(kind, idx);
  return(e ? e->name : "");
}

int ncActive(int kind)
{
  if(kind < 0 || kind >= NC_KIND_COUNT) return(0);
  int i = ncActiveIdx[kind];
  if(i >= (int)ncUsed[kind]) i = 0;
  return(i);
}

void ncSetActive(int kind, int idx)
{
  if(kind < 0 || kind >= NC_KIND_COUNT) return;
  if(idx < 0 || idx >= (int)ncUsed[kind]) return;
  ncActiveIdx[kind] = (uint8_t)idx;
  ncSaveActive();
}

// R160：地址升级后落盘。ncApply() 每次都拿列表里的地址覆盖 cfg，所以只改
// cfg 是白改，必须把 /netconn.txt 里那一条也改成新地址。
int ncFixUrl(int kind, const char *from, const char *to)
{
  if(kind < 0 || kind >= NC_KIND_COUNT || !from || !*from || !to || !*to) return(0);
  int changed = 0;
  for(int i = 0; i < (int)ncUsed[kind]; i++)
  {
    NcEntry *e = ncAt(kind, i);
    if(e && strcmp(e->a, from) == 0)
    {
      strlcpy(e->a, to, sizeof(e->a));
      changed++;
    }
  }
  if(changed) ncSaveFile();
  return(changed);
}

String ncSubtitle(int kind, int idx)
{
  NcEntry *e = ncAt(kind, idx);
  if(!e) return(String(""));
  String s;
  if(kind == NC_KIND_SMB) s = String(e->a) + " / " + e->b;
  else if(kind == NC_KIND_DAV) s = e->a;
  else s = String(e->a) + ":" + e->b + (e->e[0] == '1' ? " (https)" : "");
  return(s);
}

bool ncApply(int kind, int idx)
{
  NcEntry *e = ncAt(kind, idx);
  if(!e) return(false);
  bool ok = false;
  if(kind == NC_KIND_SMB)
    ok = netShareConfigSave(e->a, e->b, e->c, e->d,
                            netShareDavUrl(), netShareDavUser(), netShareDavPass(),
                            netShareDavUa());
  else if(kind == NC_KIND_DAV)
    ok = netShareConfigSave(netShareSmbHost(), netShareSmbShare(),
                            netShareSmbUser(), netShareSmbPass(),
                            e->a, e->c, e->d, e->g);
  else
    ok = subsonicConfigSave(e->a, atoi(e->b), e->c, e->d, e->e[0] == '1', e->f);
  if(ok) ncSetActive(kind, idx);
  return(ok);
}

String ncText()
{
  // 网页编辑框和配置文件统一用 "# ---- 协议 ----" 分节 + 竖线字段，
  // 和导出的备份完全一致；旧写法（[Samba] + 全逗号）ncSetText 仍能解析。
  return(ncTextSections());
}

String ncTextSections()
{
  String out;
  static const char *sec[NC_KIND_COUNT] = { "Samba", "WebDAV", "Subsonic" };
  for(int k = 0; k < NC_KIND_COUNT; k++)
  {
    out += "# ---- ";
    out += sec[k];
    out += " ----\n";
    for(int i = 0; i < (int)ncUsed[k]; i++)
    {
      NcEntry *e = ncAt(k, i);
      if(!e) continue;
      out += String(e->name) + ",";
      if(k == NC_KIND_SMB)
        out += String(e->a) + "|" + e->b + "|" + e->c + "|" + e->d + "\n";
      else if(k == NC_KIND_DAV)
      {
        out += String(e->a) + "|" + e->c + "|" + e->d;
        if(e->g[0]) out += String("|") + e->g;   // R690: 有 UA 才写第4段，旧行不变
        out += "\n";
      }
      else
        out += String(e->a) + "|" + e->b + "|" + e->c + "|" + e->d +
               "|" + e->e + "|" + e->f + "\n";
    }
  }
  return(out);
}

bool ncTextSectionsTo(char **out, size_t *len)
{
  static const char *sec[NC_KIND_COUNT] = { "Samba", "WebDAV", "Subsonic" };
  size_t need = 1;
  for(int k = 0; k < NC_KIND_COUNT; k++)
  {
    need += strlen("# ---- ") + strlen(sec[k]) + strlen(" ----\n");
    for(int i = 0; i < (int)ncUsed[k]; i++)
    {
      NcEntry *e = ncAt(k, i);
      if(!e) continue;
      need += strlen(e->name) + 1 + strlen(e->a) + 1 + strlen(e->b) + 1 +
              strlen(e->c) + 1 + strlen(e->d) + 1 + strlen(e->e) + 1 +
              strlen(e->f) + strlen(e->g) + 4;
    }
  }
  char *p = (char *)heap_caps_malloc(need, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if(!p) { *out = nullptr; *len = 0; return(false); }
  char *q = p;
  #define NCA(S) do { size_t _n = strlen(S); memcpy(q, (S), _n); q += _n; } while(0)
  for(int k = 0; k < NC_KIND_COUNT; k++)
  {
    NCA("# ---- "); NCA(sec[k]); NCA(" ----\n");
    for(int i = 0; i < (int)ncUsed[k]; i++)
    {
      NcEntry *e = ncAt(k, i);
      if(!e) continue;
      NCA(e->name); *q++ = ',';
      NCA(e->a); *q++ = '|';
      if(k == NC_KIND_SMB)
      {
        NCA(e->b); *q++ = '|'; NCA(e->c); *q++ = '|'; NCA(e->d); *q++ = '\n';
      }
      else if(k == NC_KIND_DAV)
      {
        NCA(e->c); *q++ = '|'; NCA(e->d);
        if(e->g[0]) { *q++ = '|'; NCA(e->g); }   // R690: 可选第4段 UA
        *q++ = '\n';
      }
      else
      {
        NCA(e->b); *q++ = '|'; NCA(e->c); *q++ = '|'; NCA(e->d); *q++ = '|';
        NCA(e->e); *q++ = '|'; NCA(e->f); *q++ = '\n';
      }
    }
  }
  #undef NCA
  *q = 0;
  *out = p; *len = (size_t)(q - p);
  return(true);
}

bool ncSetText(const char *text, String &err)
{
  ncEnsure();
  if(!ncBuf) { err = "内存不足，稍后再试。"; return(false); }

  // 先解析到临时区，全部通过才替换，避免半途出错把原列表弄坏。
  NcEntry *tmp = (NcEntry *)ps_malloc(sizeof(NcEntry) * NC_KIND_COUNT * NC_PER_KIND);
  if(!tmp) { err = "内存不足，稍后再试。"; return(false); }
  memset(tmp, 0, sizeof(NcEntry) * NC_KIND_COUNT * NC_PER_KIND);

  // R647 审查修复：L16 —— 「换入临时区」的指针/计数切换包进临界区，切换
  // 变成原子跳变；解析本身留在锁外（内部堆 String/子串不能关中断跑）。
  portENTER_CRITICAL(&ncSetMux);
  NcEntry *saved = ncBuf;
  uint8_t savedUsed[NC_KIND_COUNT];
  memcpy(savedUsed, ncUsed, sizeof(savedUsed));
  ncBuf = tmp;
  memset(ncUsed, 0, sizeof(ncUsed));
  portEXIT_CRITICAL(&ncSetMux);

  bool ok = true;
  int kind = -1;
  int lineNo = 0;
  String t = text ? String(text) : String("");
  int start = 0;
  while(start <= (int)t.length() && ok)
  {
    int end = t.indexOf('\n', start);
    if(end < 0) end = t.length();
    String line = t.substring(start, end);
    start = end + 1;
    line.trim();
    lineNo++;
    if(!line.length()) continue;
    if(line[0] == '#')
    {
      // 也接受备份文件那种 "# ---- Samba ----" 分节标题；其它注释忽略。
      const int hk = ncKindFromHeader(line.c_str());
      if(hk >= 0) kind = hk;
      continue;
    }
    if(line[0] == '[')
    {
      int close = line.indexOf(']');
      if(close < 0) { err = "第 " + String(lineNo) + " 行分组名缺少右方括号。"; ok = false; break; }
      String nm = line.substring(1, close);
      nm.trim();
      kind = ncKindFromName(nm.c_str());
      if(kind < 0)
      {
        err = "第 " + String(lineNo) + " 行的分组 \"" + nm + "\" 不认识，只能写 [Samba]、[WebDAV]、[Subsonic]。";
        ok = false;
      }
      continue;
    }
    if(kind < 0)
    {
      err = "第 " + String(lineNo) + " 行前面没有 [Samba] / [WebDAV] / [Subsonic]（或 # ---- Samba ----）分组。";
      ok = false;
      break;
    }
    if(ncUsed[kind] >= NC_PER_KIND)
    {
      err = "第 " + String(lineNo) + " 行超出了上限：每个分组最多 " + String(NC_PER_KIND) + " 条连接。";
      ok = false;
      break;
    }
    char buf[448];
    if(line.length() >= (int)sizeof(buf))
    {
      err = "第 " + String(lineNo) + " 行太长，请把地址缩短一些。";
      ok = false;
      break;
    }
    strlcpy(buf, line.c_str(), sizeof(buf));
    const char *fld[8];
    int nf = 0;
    if(!ncParseLine(kind, buf, fld, nf))
    {
      if(kind == NC_KIND_SMB)
        err = "第 " + String(lineNo) + " 行格式不对：Samba 要写 名称,主机或IP,共享名,用户,密码；"
              "主机一栏不能带 http:// 或 smb://。";
      else if(kind == NC_KIND_DAV)
        err = "第 " + String(lineNo) + " 行格式不对：WebDAV 要写 名称,地址|用户|密码|UA；"
              "地址要以 http:// 或 https:// 开头，最后的 UA 可省略（最长 63 字）。";
      else
        err = "第 " + String(lineNo) + " 行格式不对：Subsonic 要写 名称,地址,端口,用户,密码,https(0/1),路径。";
      ok = false;
    }
  }

  if(ok)
  {
    // R647 审查修复：L16 —— 提交段同样进临界区：新表 memcpy 落位 + 活动下标
    // 收敛 + ncBuf 复位是一次原子切换，读侧不会看到半新半旧的表。ncSaveFile()
    // /ncSaveActive() 涉及 LittleFS 擦写，必须留在锁外（擦写期间关中断会卡住
    // 另一核，SysLog R233 同款规矩）；内容此刻已与新表一致，先后无碍。
    portENTER_CRITICAL(&ncSetMux);
    memcpy(saved, tmp, sizeof(NcEntry) * NC_KIND_COUNT * NC_PER_KIND);
    for(int k = 0; k < NC_KIND_COUNT; k++)
      if(ncActiveIdx[k] >= ncUsed[k]) ncActiveIdx[k] = 0;
    ncBuf = saved;
    portEXIT_CRITICAL(&ncSetMux);
    ncSaveFile();
    ncSaveActive();
  }
  else
  {
    // R647 审查修复：L16 —— 失败回滚路径也在临界区内：计数恢复 + 指针复位
    // 原子完成，不留「临时表 + 旧计数」的混合窗口。
    portENTER_CRITICAL(&ncSetMux);
    memcpy(ncUsed, savedUsed, sizeof(ncUsed));  // 失败：保留原列表
    ncBuf = saved;
    portEXIT_CRITICAL(&ncSetMux);
  }
  free(tmp);
  return(ok);
}
