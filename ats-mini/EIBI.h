#ifndef EIBI_H
#define EIBI_H

struct BandLabel
{
  uint16_t freq_start;  // Starting frequency
  uint16_t freq_end;    // Ending frequency
  const char *name;     // Band name
};

struct StationSchedule
{
  uint16_t freq;        // Frequency in kHz
  int8_t   start_h;     // Starting hour (0..23, -1 = any)
  int8_t   start_m;     // Starting minute
  int8_t   end_h;       // Ending hour
  int8_t   end_m;       // Ending minute
  char     name[32];    // Station name (UTF-8)
};

bool eibiAvailable();
bool eibiLoadSchedule();
void eibiRequestLoad();             // 载入 EiBi：没网时先开临时连接
bool eibiTick();                    // main loop: 联网后执行排队的下载
void eibiManual();                  // 手动 EiBi：刷新/诊断当前表
int  eibiEntryCount();              // 当前 PSRAM 表里的条目数
#define EIBI_URL_COUNT 3            // 网页里可填的自定义下载源数量
#define EIBI_URL_LEN   200
bool eibiGetCustomUrl(int index, char *out, size_t len);   // "" = 未使用
bool eibiSetCustomUrl(int index, const char *url, const char **error);
bool eibiImportBegin(size_t expected);   // 网页导入：开始收文本
bool eibiImportWrite(const uint8_t *data, size_t len);
int  eibiImportCommit();                 // 解析进 PSRAM，返回条目数（0 = 失败）
void eibiImportAbort();
// R647 审查修复：R2 带所有权的导入入口：网页上传传 request 指针作 owner，
// 菜单下载继续用老入口（owner=nullptr）；AbortWeb 只中止属于该 owner 的
// 导入，防网页断线回调误杀别的任务正在进行的导入。
bool eibiImportBeginWeb(size_t expected, void *owner);
bool eibiImportAbortWeb(void *owner);
bool eibiCommitPending();                // 主循环：换上新表
const StationSchedule *eibiLookup(uint16_t freq, uint8_t hour, uint8_t minute, size_t *offset=NULL);
const StationSchedule *eibiPrev(uint16_t freq, uint8_t hour, uint8_t minute, size_t *offset);
const StationSchedule *eibiNext(uint16_t freq, uint8_t hour, uint8_t minute, size_t *offset);
const StationSchedule *eibiAtSameFreq(uint8_t hour, uint8_t minute, size_t *offset, bool same);

#endif // EIBI_H
