# R642 取流循环修「暂时空窗」误判为「流结束」导致的停流

- 日期：2026-12-13 22:39
- 发起人：阿龙「源站没限速，是不是源码有问题，好好查」→ 定位后授权「改好了编译测试」。

## 动机（证据链）

- 本机带真实凭据 + Zotero UA 直连数据胶囊同一 WAV：4.33MB 处 480KB/s、一路到 12MB 无停供（证据 `captures/cstcloud-direct-rate-20261213_2228.txt`）→ **源站无限流，R641 假设被推翻**。
- 官方库 3.3.12（b618 实际编译用）`NetworkClientSecure.cpp:255 read()`：
  ```
  int avail = available();
  if ((!buf && size) || avail <= 0) return -1;   // 缓冲空立刻返回，不等数据
  ```
  `ssl_client.cpp:418 data_to_read()` = `mbedtls_ssl_read(NULL,0)` + `get_bytes_avail()`，只报**当前 1 条 TLS 记录已解密未读字节**，不触发网络读取。
- 源站成批推数据，批间空窗时 `available()=0` → `read()` 返回 -1 → R634 删门后的循环 `if(got<=0) break` 把「暂时无数据」当「流结束」→ 连续 win=0 十秒 →「文件 20 秒没有音频」。
- 历史印证：R594 曾试 `avail==0 等 20ms`，R595 因「阻塞主循环反而更慢」撤销——病根当时就明知是 avail=0 空窗，只是修法选错。

## 改动（仅 Audio.cpp 一处，processWebFile 的 R589 取流循环）

- 原：`len=min(剩余,16KB); got=audioFileRead(...); if(got<=0) break; r589Total+=got;`
- 新：`got>0` 照常累加并清零空窗计时；`got<=0` 时不再无条件 break，而是：
  1. 真 EOF（`m_f_allDataReceived` 或 position 到文件尾）→ break；
  2. 真断连（`!m_client || !m_client->connected()`）→ break；
  3. 否则 `vTaskDelay(10)` 让出 CPU 等下一条 TLS 记录，累计上限 300ms 就 break（防拖垮主循环、避开 R594 坑）。
- `available()` 内部会驱动 mbedtls 拉下一条记录，故重试能等到新数据。

## 不碰的东西

- R634 删门状态、16KB chunk、`r641Target` 限速上限、连接/NetStream/LaneStream、InBuff 2MB、解码、变频、WiFi、堆统计钩子一概不动。
- 内部 SRAM / 外部 PSRAM 零新增分配（仅 1 个 uint32_t 局部变量，复用 connected()/millis()/vTaskDelay）。

## 改前备份 / 回退

- `ats-mini/backup_pre_r642_readstall_retry_20261213_2239/`（Audio.cpp 改前 MD5 `95b01e3ac6fd7c9e4ad965dadaa6c1f9`、修改台账.md）。
- 回退：备份目录 Audio.cpp 覆盖回去重编，或 git revert。

## 状态

- 2026-12-13 22:43 编译 **b619**：本机 SSH `./build.sh 16M` REMOTE_EXIT=0，Sketch 3663699B(21%)、全局 133172B(40%，与上版持平=零新增堆)，0 error（warning 全原有）。
- 16M merged MD5 `a73bff2fbdcab01a107db239f7548cf8`，已复制 `/mnt/sdb1/esp32/bin/ats-mini_16M-b619-readstall-retry.merged.bin`（两端一致）。
- 内嵌 fw 戳以刷机后板上 `/log` 的 `fw=` 行为准。已编译复制、**未刷机**。
