# R498：撤销 podcount 任务的 PSRAM 栈（修复 b470 首开机崩溃）

## 现象
b470 固件（含 R496）第一次开机，点收音机菜单后崩溃：`reset=程序异常 Panic`，核1，段A=102（R247 记载的 "PSRAM 栈 + 写 Flash 关 cache → panic" 特征）。

## 根因
R496 把 podcount 后台任务的 8KB 栈用 `xTaskCreatePinnedToCoreWithCaps(..., MALLOC_CAP_SPIRAM)` 挪到了外部堆 PSRAM，绑核1。任务栈放 PSRAM 有全局性风险：只要**任何**任务写 LittleFS（Flash 写会关 cache），此刻栈在 PSRAM 的任务被调度到就会 panic——跟"这个任务自己写不写 Flash"无关。R247（netbrowse）、R358（自删除）都踩过同类坑。崩点核1 与 podcount 所在核吻合。

## 修复
- Podcast.cpp 三处 `podcastRequestCounts` / `podcastRequestAllCounts` / `podcastRetryFailedCounts` 里的 podcount 创建，撤销 WithCaps，退回普通 `xTaskCreatePinnedToCore`（栈回内部 RAM）。

## 保留（复查确认安全）
- Backup.cpp `sRestoreChunk[4096]`、Menu.cpp `buf[4096]`：EXT_RAM_BSS_ATTR 静态数据缓冲，不是任务栈，不会被"调度切换 + Flash 写关 cache"连累，保留 PSRAM。
- 全局复查其它 WithCaps/MALLOC_CAP_SPIRAM 点：NetStream probe 任务栈也在 PSRAM，但绑核0、且需导入网络补丁才创建（本次未导入，不激活），属既有设计，不在本次范围。

## 范围
只改源码，编译验证。未改版本号字符串，未发 Release。
