# R560 — 逐模块堆占用统计（/heap 接口）

日期：2026-12-11

## 背景
阿龙要求列出「当前内部堆/外部堆的详细占用」。现有固件日志只有总量
（`heap=48/28KB psram=...`、首页「已用/空闲」），没有任何按模块的分项，
无法从日志抓出来。本变更在固件里加逐模块堆统计，打开 `/heap` 即可看到板子
实时上报的分项字节数。

## 实现
- 新增 `ats-mini/HeapTrace.h/.cpp`：
  - `htMalloc/htCalloc(tag,size,caps)` 分配时登记 `{指针,tag,大小,堆类型}` 到
    静态表（512 项），`htFree` 销账；按 tag 记当前字节/峰值/块数/累计次数，
    内部堆与 PSRAM 分开。
  - `htTrack/htUntrack` 给库分配的指针补登记；`htTrackStatic` 给拿不到指针的
    常驻块（LovyanGFX 整屏 sprite）按固定大小登记。
  - 不改 malloc 实现、不装 IDF trace hook（本固件 CONFIG_HEAP_USE_HOOKS 关闭）、
    不改库代码；表满只漏记不崩。
- `Web.cpp` 加 `/heap` GET 路由（需鉴权），输出 `htReport()`：系统总量 +
  各 tag 当前/峰值 + 「未归类差额 = 系统已用 - 打tag合计」。
- 打 tag 的分配点：电台台表及索引、音频延迟队列(1MB)、视频帧缓冲、视频延迟
  队列(2MB)、蜻蜓台表、日志环、截图缓冲、TLS/连接 `_buf`/`_reqBuf`、存储电台
  槽位、网络连接条目、收藏夹、播客 feeds/items、整屏 sprite。
  AAC 工作区与库内部 alloc 未打 tag，落在「未归类差额」，报告里明确标注是
  差额推算而非逐笔实测。

## 注意
- 「打tag模块」数字是板子实时实测；「未归类」是差额推算，不冒充实测分项。
- 未网络可用时 TLS 相关 tag 为 0（惰性分配，不预占）。
