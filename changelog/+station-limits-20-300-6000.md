# R506：网络收音机 / 蜻蜓FM 分组与台数上限统一

阿龙要求：网络收音机和蜻蜓FM都改成最多 20 个分组、每组最多 300 台。
因 20×300=6000 与原总数（网络5000/蜻蜓1400）不一致，经确认：**总数也统一改成 6000**。

## 后端（设备端真限制）

- `NetRadio.h`：`NETRADIO_MAX_GROUPS` 16→20，`NETRADIO_MAX_PER_GROUP` 320→300，
  `NETRADIO_MAX_STATIONS` 5000→6000。Web.cpp 保存校验与 NetRadio.cpp 加载分派
  都走这三个宏，自动跟着变。
- `Qtfm.h`：`QTFM_MAX_GROUPS` 16→20，`QTFM_MAX_STATIONS` 1400→6000，
  **新增 `QTFM_MAX_PER_GROUP=300`**（蜻蜓FM 原来只有总组数/总台数，没有每组上限）。
- `Qtfm.cpp`：
  - `qtfmSetTableText()` 解析校验加逐组计数 `gCounts[]`，新旧两种格式
    （`[组名]`+台名,URL / 组名|台名|content_id）都拦每组超 300。
  - `qtfmDownload()` 下载时每个分类最多取 300 台（`got >= QTFM_MAX_PER_GROUP`
    提前 break，不再无效翻页）。
- `NetRadio.cpp` / `Web.cpp`：相关注释与错误提示文案同步为 20/300/6000。

## Web 前端（之前一直没跟后台同步的旧值）

- `PageNetRadio.h`：说明文案 10组/100台/1000台 → 20组/300台/6000台；
  蜻蜓FM 说明 16组/1400台 → 20组/每组300/共6000；JS 校验
  `a.total>1000 / groups>10 / maxPer>100` → `6000 / 20 / 300`，
  实时计数提示与保存拦截文案一并更新。

## 备份/导出

- `Backup.cpp`：备份文件两段旧说明（10组/100台、16组/1400台）同步为 20/300/6000。

## 备注

- 编号说明：仓库已有别的会话用过 R499~R505（R505 起播门槛 6KB），
  本次改动顺延为 **R506**，避免标记冲突。
- 未编译、未复制固件、未发 Release（阿龙本轮只让改源码）。
- 改动前备份：`ats-mini/backup_pre_r499_limits_20261209_2050/`（目录名沿用开工时命名，
  实际内容为 R506 前基线）。
