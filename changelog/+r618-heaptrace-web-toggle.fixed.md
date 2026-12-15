# R618 Web 勾选切换堆统计调试钩子（2026-12-13）

## 背景

堆统计钩子（HeapTrace / R560）此前是编译期宏 `HEAP_TRACE_ENABLED`：
R582 阿龙令关闭（0）省内部堆。以前要排查内存占用就得改宏→重编→重烧，很麻烦。
阿龙要求：Web「设置」页加勾选框，勾=启用、默认不勾，重启生效，开关只存临时区不进配置文件/备份。

## 改了什么

### 核心：编译期宏 → 运行时开关（登记簿按需内部堆分配）
- `HeapTrace.h`：删掉 `#define HEAP_TRACE_ENABLED 0`，新增 4 个运行时 API：
  `htEnabled() / htSetEnabled(bool) / htRtcOn() / htRtcSet(bool)`。
- `HeapTrace.cpp`：
  - 登记簿 `htEntries[512]`/`htStats[HT_COUNT]` 从静态 BSS（约 7KB，不勾也占）改为指针，
    `htSetEnabled(true)` 才从**内部 SRAM**（`MALLOC_CAP_INTERNAL`）malloc，`false` 时 free。
  - 全局 `s_htEnabled` 默认 false；`htMalloc/htCalloc/htFree/htTrack/htUntrack/htTrackStatic/htReport`
    关闭态全部纯透传/空操作，零额外内存，行为与 b584 完全一致。
  - 分配失败保持关闭态，绝不因调试钩子影响播放。
  - `htReport` 关闭态返回"未启用"提示文本。
  - RTC 临时开关：`RTC_NOINIT_ATTR uint32_t htRtcMagic/htRtcFlag` + magic `0x48545452`，
    掉电丢失、软件重启保留。
- `ats-mini.ino` setup 早期（initMbedtlsPsramEarly 之后）加 `htSetEnabled(htRtcOn())`。

### Web
- `PageConfig.h`：设置页「调试」组加勾选框 `heaptrace`，默认不勾，详细说明（仅调试用／占约 7KB 内部 SRAM／必须重启／不进配置文件和备份）。
- `Web.cpp`：
  - `webSetConfig` 提交 `htRtcSet(request->hasParam("heaptrace", true))`——刻意不进 `configSettings`，
    不触发 `prefsRequestSave(SAVE_SETTINGS)`，不进 NVS、不进备份/恢复。
  - 渲染加 `{"heaptrace", htRtcOn() ? "CHECKED" : ""}`（读 RTC 意图值，勾选后立即显示）。
  - `/heap` 路由去掉编译期 `#if`，始终注册（关闭时 htReport 返回提示）。

## 堆影响（务必明确）
- **内部堆 SRAM**：不勾→零占用（全局仅多 16B：RTC 两个 uint32 + bool + 指针）；勾选→约 7KB 登记簿按需 malloc。
- **外部堆 PSRAM**：完全不碰（阿龙明确否决搬去 PSRAM）。
- 连接 / NetStream / Audio 取流 / InBuff 2MB 一律零改动。

## 编译与固件
- 本机 SSH `./build.sh 16M clean`（改堆钩子底层，全量重编）→ b585；消一条 HeapTrace 新增 warning 后增量重编 → **b586**。
- 最终 b586：Sketch 3647643B(21%)、全局 133092B(40%)、firmware OK；stderr 只剩既有 gLoopBeat 老告警。
- 16M merged MD5 `74a12db7cd211fffa68899b93785fbcc`，已复制 `/mnt/sdb1/esp32/bin/ats-mini_16M-b586-heaptrace-webtoggle.merged.bin`（两端 MD5 一致，bin 只此固件）。
- 内嵌版本戳以刷机后 `/log` 的 `fw=` 为准（未抓串猜时间）。

## 使用与回退
- 用：Web 设置页勾「堆统计调试钩子」→保存→点「重启设备」→访问 `/heap` 看逐模块统计。平时不勾。
- 回退：`git revert <R618 commit>`，或用 `backup_pre_r618_heaptrace_webtoggle_20261213_1430/` 覆盖回去重编。
- 状态：已改已编译，**未刷机**，待阿龙刷 b586 实测。

## R618b（2026-12-13 14:45）说明补充——纯文字，不动任何逻辑/内存
阿龙要求把设置页说明和使用路径写详细。改两处提示文本：
- `PageConfig.h` 勾选框说明扩成 5 段：能看什么／四步操作路径（设置页勾选→保存→重启设备→浏览器开 `/heap`）／
  **必须软件重启、不要断电**（RTC 开关断电即丢）／约 7KB 内部 SRAM 代价／默认不勾、不进配置文件与备份、不影响播放连接。
- `HeapTrace.cpp` 的 `htReport` 关闭态提示同样补上四步路径与"软件重启不要断电"警告。
- `git diff --check` 干净；HTML 标签闭合、`{{heaptrace}}` 占位符与渲染 key 均完好；无逻辑改动。
- 备份：`backup_pre_r618b_heaptrace_doc_20261213_1445/`；回退：该目录覆盖回去，或 `git revert <R618b commit>`。
