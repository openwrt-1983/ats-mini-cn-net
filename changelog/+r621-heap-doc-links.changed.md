# R621 — 堆统计页面文案微调（2026-12-13 15:19）

阿龙三点要求，纯文案/链接位置改动，不动任何堆分配与播放/连接逻辑。

1. `/heap` 报告标题去掉版本号标注：`=== 堆占用逐模块统计 (R560) ===` → `=== 堆占用逐模块统计 ===`。未启用提示与启用报告两处都改（HeapTrace.cpp:281 / :316）。源码注释里的 R560 保留（用户页面不可见）。
2. 调试页 `PageDebug.h` 页尾「相关诊断页：堆占用明细 | 运行日志」整行超链接删除——`/heap` 地址在堆统计说明里已有 `http://设备IP/heap` 文字，链接多余。
3. 「运行日志」入口挪到堆统计勾选框说明末尾（`<A HREF="/log">运行日志</A>`），跟使用说明放在一起，不再孤立在页尾。

## 堆影响
内部堆(SRAM)/外部堆(PSRAM) 均不碰：只改两处字符串常量与一行 HTML。连接 / NetStream / Audio 取流 / InBuff 2MB 零改动。

## 改前备份
`ats-mini/backup_pre_r621_heapdoc_links_20261213_1517/`（HeapTrace.cpp 原 MD5 `ac0af0ad586bb9c796e02b889ff043e6`、PageDebug.h 原 MD5 `b68eddb5f2a04e79254d58e41a52674a`、修改台账.md）。

## 改后确认
改后 MD5：HeapTrace.cpp `277323ab50ebd3772f4871234cb05c56`、PageDebug.h `0b71118b220b2db79b0b62382d9e1300`。`git diff --check` 通过，diff 仅 3 文件 +5/-4；PageDebug.h 8 个占位符与 webDebugPage 渲染 key 逐项配对一致。编译产物与 commit 见台账 R621 行。
