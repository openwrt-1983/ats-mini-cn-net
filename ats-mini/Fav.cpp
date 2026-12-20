#include "Common.h"
#include <LittleFS.h>
#include <cstring>
#include <esp_heap_caps.h>
#include "NetRadio.h"
#include "Fav.h"
#include "HeapTrace.h"

// R647 审查修复（B3）：收藏表被主任务（Menu 的 favAdd/favRemoveAt/favClear/
// ensureLoaded）与 AsyncTCP 任务（Web.cpp 的 favSetText）并发读写、favorites 文件
// 两侧并发写，原全文件无锁：列表撕裂、存档写一半、ensureLoaded 双跑。按
// Memories.cpp 的静态创建范式加互斥锁包住全部「变更+落盘」段；等锁上限 2 秒，
// 拿不到就放弃本次操作（收藏低频，宁可本次失败也不把 Web 任务拖死在死锁上）。
// 只读访问（favLabel/favPath/favKind/favCount/favText*/favIndexOfPath）不加锁，
// 接受撕裂读的文本级风险——读方只拿去显示/取路径，不参与内存所有权。
#include <freertos/semphr.h>

static StaticSemaphore_t favMutexStorage;
static SemaphoreHandle_t favMutex = xSemaphoreCreateMutexStatic(&favMutexStorage);

// R647 审查修复（B3）：有限等待守卫：构造时拿锁（最多 2 秒），析构时归还。
struct FavLock
{
  bool acquired = xSemaphoreTake(favMutex, pdMS_TO_TICKS(2000));
  ~FavLock() { if(acquired) xSemaphoreGive(favMutex); }
};

// 60 × (40 + 200) bytes ≈ 14 KB：按用户要求放 PSRAM，不占内部 RAM。
static char *labels = nullptr;
static char *paths = nullptr;
static uint8_t kinds[FAV_MAX];
static int count = 0;
static bool loaded = false;

#define LAB(i) (labels + (size_t)(i) * FAV_LABEL_LEN)
#define PTH(i) (paths + (size_t)(i) * FAV_PATH_LEN)

static bool ensureBuffers()
{
  if(labels && paths) return(true);
  labels = (char *)htMalloc(HT_FAVORITES, (size_t)FAV_MAX * FAV_LABEL_LEN,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  paths  = (char *)htMalloc(HT_FAVORITES, (size_t)FAV_MAX * FAV_PATH_LEN,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if(!labels || !paths)
  {
    htFree(labels);
    htFree(paths);
    labels = paths = nullptr;
    return(false);
  }
  memset(labels, 0, (size_t)FAV_MAX * FAV_LABEL_LEN);
  memset(paths, 0, (size_t)FAV_MAX * FAV_PATH_LEN);
  return(true);
}

// R647 审查修复（B3）：以下 favLoad/favSave 假定调用方已持 favMutex
// （变更路径均持锁后才调它们；FreeRTOS 互斥锁不可重入，切勿在锁内再调公共接口）。
static void favLoad()
{
  count = 0;
  if(!ensureBuffers()) return;
  File f = LittleFS.open(FAV_PATH, "r");
  if(!f) return;
  while(f.available() && count < FAV_MAX)
  {
    String line = f.readStringUntil('\n');
    line.trim();
    if(!line.length() || line[0] == '#') continue;
    const int p1 = line.indexOf('|');
    if(p1 < 0) continue;
    const int p2 = line.indexOf('|', p1 + 1);
    if(p2 < 0) continue;
    strlcpy(LAB(count), line.substring(p1 + 1, p2).c_str(), FAV_LABEL_LEN);
    strlcpy(PTH(count), line.substring(p2 + 1).c_str(), FAV_PATH_LEN);
    if(!PTH(count)[0]) continue;
    kinds[count] = (uint8_t)line.substring(0, p1).toInt();
    count++;
  }
  f.close();
}

static void favSave()
{
  if(!ensureBuffers()) return;
  File f = LittleFS.open(FAV_PATH, "w");
  if(!f) return;
  for(int i = 0; i < count; i++)
    f.printf("%u|%s|%s\n", (unsigned)kinds[i], LAB(i), PTH(i));
  f.close();
}

static void ensureLoaded()
{
  if(loaded) return;
  // R647 审查修复（B3）：只读访问的首载路径——锁内双检加载；2 秒拿不到锁就
  // 保持未加载，按空表处理，下次再试。
  FavLock lock;
  if(!lock.acquired) return;
  if(!loaded)
  {
    loaded = true;
    favLoad();
  }
}

// R647 审查修复（B3）：变更路径专用——调用方已持锁，不再重复拿锁（不可重入）。
static void ensureLoadedLocked()
{
  if(loaded) return;
  loaded = true;
  favLoad();
}

// R647 审查修复（B3）：持锁/已加载前提下的裸扫描。favAdd、favSetText 在锁内
// 调它，避免经 favIndexOfPath→ensureLoaded 对已持的锁重复拿锁自死锁。
static int favScanPath(const char *path)
{
  if(!path || !path[0]) return(-1);
  for(int i = 0; i < count; i++)
    if(strcmp(PTH(i), path) == 0) return(i);
  return(-1);
}

int favAdd(int kind, const char *label, const char *path)
{
  // R647 审查修复（B3）：变更+落盘整段持锁；2 秒拿不到锁放弃本次，复用「无效」
  // 返回码 3（Fav.h 契约不加新码）。
  FavLock lock;
  if(!lock.acquired) return(3);
  ensureLoadedLocked();
  if(!label || !label[0] || !path || !path[0]) return(3);
  if(favScanPath(path) >= 0) return(1);
  if(count >= FAV_MAX) return(2);

  for(int i = count; i > 0; i--)
  {
    strlcpy(LAB(i), LAB(i - 1), FAV_LABEL_LEN);
    strlcpy(PTH(i), PTH(i - 1), FAV_PATH_LEN);
    kinds[i] = kinds[i - 1];
  }
  // 名称里的 '|' 会破坏存档格式，统一换成空格。
  char clean[FAV_LABEL_LEN];
  strlcpy(clean, label, sizeof(clean));
  for(char *p = clean; *p; p++)
    if(*p == '|' || *p == '\n' || *p == '\r') *p = ' ';
  strlcpy(LAB(0), clean, FAV_LABEL_LEN);
  strlcpy(PTH(0), path, FAV_PATH_LEN);
  kinds[0] = (uint8_t)kind;
  count++;
  favSave();
  return(0);
}

bool favRemoveAt(int idx)
{
  // R647 审查修复（B3）：变更+落盘整段持锁；拿不到锁放弃本次删除。
  FavLock lock;
  if(!lock.acquired) return(false);
  ensureLoadedLocked();
  if(idx < 0 || idx >= count) return(false);
  for(int i = idx; i < count - 1; i++)
  {
    strlcpy(LAB(i), LAB(i + 1), FAV_LABEL_LEN);
    strlcpy(PTH(i), PTH(i + 1), FAV_PATH_LEN);
    kinds[i] = kinds[i + 1];
  }
  count--;
  favSave();
  return(true);
}

void favClear()
{
  // R647 审查修复（B3）：清表+删文件持锁；拿不到锁放弃本次（下次再清）。
  FavLock lock;
  if(!lock.acquired) return;
  ensureLoadedLocked();
  count = 0;
  LittleFS.remove(FAV_PATH);
}

int favCount()
{
  ensureLoaded();
  return(count);
}

const char *favLabel(int idx)
{
  ensureLoaded();
  return((idx >= 0 && idx < count) ? LAB(idx) : "");
}

const char *favPath(int idx)
{
  ensureLoaded();
  return((idx >= 0 && idx < count) ? PTH(idx) : "");
}

int favKind(int idx)
{
  ensureLoaded();
  return((idx >= 0 && idx < count) ? (int)kinds[idx] : 0);
}

int favIndexOfPath(const char *path)
{
  // R647 审查修复（B3）：ensureLoaded 在锁内完成首载；扫描本身保持无锁，
  // 与其它只读访问一样接受撕裂读。
  ensureLoaded();
  return(favScanPath(path));
}

bool favTextTo(char **out, size_t *len)
{
  ensureLoaded();
  size_t need = 1;
  for(int i = 0; i < count; i++)
    need += strlen(LAB(i)) + 1 + strlen(PTH(i)) + 1 +
            (kinds[i] == FAV_KIND_SMB ? strlen(FAV_TEXT_SMB_PREFIX) : 0);
  char *p = (char *)heap_caps_malloc(need, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if(!p) { *out = nullptr; *len = 0; return(false); }
  char *q = p;
  for(int i = 0; i < count; i++)
  {
    size_t n = strlen(LAB(i)); memcpy(q, LAB(i), n); q += n; *q++ = ',';
    if(kinds[i] == FAV_KIND_SMB)
    {
      n = strlen(FAV_TEXT_SMB_PREFIX); memcpy(q, FAV_TEXT_SMB_PREFIX, n); q += n;
    }
    n = strlen(PTH(i)); memcpy(q, PTH(i), n); q += n; *q++ = '\n';
  }
  *q = 0;
  *out = p; *len = (size_t)(q - p);
  return(true);
}

String favText()
{
  char *p = nullptr; size_t n = 0;
  if(!favTextTo(&p, &n)) return(String(""));
  String out(p, n);
  free(p);
  return(out);
}

bool favSetText(const char *text, String &err)
{
  // R647 审查修复（B3）：整表重写+落盘是最大的临界段，持锁执行；2 秒拿不到
  // 锁直接报错放弃，不阻塞 Web 任务。锁内用 favScanPath 裸扫描（见上）。
  FavLock lock;
  if(!lock.acquired)
  {
    err = "收藏正忙，请稍后再试。";
    return(false);
  }
  ensureLoadedLocked();
  if(!ensureBuffers())
  {
    err = "内存不足，无法保存收藏。";
    return(false);
  }

  // 先按新文本建一份临时列表，全部合法才替换，避免存一半。
  char *nlab = (char *)ps_malloc((size_t)FAV_MAX * FAV_LABEL_LEN);
  char *npth = (char *)ps_malloc((size_t)FAV_MAX * FAV_PATH_LEN);
  uint8_t *nkind = (uint8_t *)ps_malloc(FAV_MAX);   // R220：PSRAM-only
  if(!nlab || !npth || !nkind)
  {
    free(nlab); free(npth); free(nkind);
    err = "内存不足，无法保存收藏。";
    return(false);
  }
  memset(nlab, 0, (size_t)FAV_MAX * FAV_LABEL_LEN);
  memset(npth, 0, (size_t)FAV_MAX * FAV_PATH_LEN);

  int n = 0;
  const char *p = text ? text : "";
  while(*p && n < FAV_MAX)
  {
    const char *eol = strchr(p, '\n');
    String line = eol ? String(p).substring(0, eol - p) : String(p);
    p = eol ? eol + 1 : p + strlen(p);
    line.trim();
    if(!line.length() || line[0] == '#') continue;
    const int comma = line.indexOf(',');
    if(comma < 0)
    {
      err = "第 " + String(n + 1) + " 行缺少英文逗号：要写成 名称,路径。";
      free(nlab); free(npth); free(nkind);
      return(false);
    }
    String name = line.substring(0, comma);
    String path = line.substring(comma + 1);
    name.trim();
    path.trim();
    if(!name.length() || !path.length())
    {
      err = "第 " + String(n + 1) + " 行的名称或路径是空的。";
      free(nlab); free(npth); free(nkind);
      return(false);
    }
    int kind = NETRADIO_OWNER_NONE;
    bool smb = false;
    if(path.startsWith(FAV_TEXT_SMB_PREFIX))
    {
      smb = true;
      path = path.substring(strlen(FAV_TEXT_SMB_PREFIX));
      path.trim();
    }
    else if(!path.startsWith("http"))
      smb = true;                 // 没写协议的一律当共享内的本地路径
    if(smb)
      kind = FAV_KIND_SMB;
    else
    {
      // 已有的同名路径保留原来的来源（WebDAV 要带账号密码重播）。
      const int old = favScanPath(path.c_str());
      if(old >= 0) kind = kinds[old];
    }
    if(path.length() >= FAV_PATH_LEN || name.length() >= FAV_LABEL_LEN)
    {
      err = "第 " + String(n + 1) + " 行太长：名称最多 39 字，路径最多 199 字节。";
      free(nlab); free(npth); free(nkind);
      return(false);
    }
    strlcpy(nlab + (size_t)n * FAV_LABEL_LEN, name.c_str(), FAV_LABEL_LEN);
    strlcpy(npth + (size_t)n * FAV_PATH_LEN, path.c_str(), FAV_PATH_LEN);
    nkind[n] = (uint8_t)kind;
    n++;
  }
  if(*p && n >= FAV_MAX)
  {
    err = "收藏最多 " + String(FAV_MAX) + " 条，请先删掉一些。";
    free(nlab); free(npth); free(nkind);
    return(false);
  }

  for(int i = 0; i < n; i++)
  {
    strlcpy(LAB(i), nlab + (size_t)i * FAV_LABEL_LEN, FAV_LABEL_LEN);
    strlcpy(PTH(i), npth + (size_t)i * FAV_PATH_LEN, FAV_PATH_LEN);
    kinds[i] = nkind[i];
  }
  count = n;
  free(nlab); free(npth); free(nkind);
  favSave();
  return(true);
}
