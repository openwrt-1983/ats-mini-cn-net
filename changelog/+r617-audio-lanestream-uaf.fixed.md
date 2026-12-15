# R617 网络 progressive m4a（gdg.m4a）播到切集时 double-free 崩溃（已修）

## 现象
坚果云网络播放 `gdg.m4a`（progressive + HE-AAC/SBR、头部读到约 120KB 才齐、
要多段 Range 续播）播到往下切集时板子重启。本地播放同一文件完全正常。
两次复现（国内直连 `dav.jianguoyun.com:443` / 连接 `192.168.1.100:8888`）崩点
完全相同：`reset=程序异常 Panic`、`核1 PC0x00000000 调用0x403855FB/0x4038A40D`，
addr2line 落在 `xPortEnterCriticalTimeout` + `multi_heap_internal_lock`（堆锁）。

## 根因（证据链）
崩前序列两次一致：`eof 请求下一集` → 起播 `gdg.m4a` → `m4a continue at 20480`
→ `range ... cannot drain/reuse, reconnect` → 崩。

- 同一个 `LaneStream` 对象被两个任务并发释放：`Audio::releaseStreamClient()`
  被 **netRadioTask 的 stopSong()**（NetRadio.cpp:2901）和 **Audio 任务的
  httpRange()**（Audio.cpp:890）同时调用。
- `releaseStreamClient()` 无锁：`if(!m_streamClient) return → 取出 → 置空 →
  s_streamClose(old)` 两步之间可被另一任务切入，两个任务都通过检查、各调一次
  `closeAudioStream(old)` → 各 `delete s` 一次 → double-free → 崩在堆锁、PC=0。
- `closeAudioStream()` 原来无条件 `delete s`，没有幂等保护。
- `httpRange()` 里 drain 失败时先裸 `m_client->stop()`（只停不删），留下
  "已停但仍登记"的悬空 LaneStream，扩大并发释放窗口。
- R616 换官方 `NetworkClientSecure` 后对象析构要释放 mbedTLS 上下文，把潜伏的
  UAF 引爆（R368 当年只给连接 `close()` 加了延后删除保护，这条 delete 路径没修）。

本地播放走 `AUDIO_LOCALFILE → m_audiofile.read()`，不经过 `httpRange()`/
`releaseStreamClient()`，所以不建不删 LaneStream，自然不崩——印证用户观察。

## 修复（共享释放逻辑，连接传输实现零改动）
- `NetStream.cpp`：新增 `s_audioLaneMux` 临界区。`closeAudioStream()` 改幂等：
  临界区内"比对 `s_audioLaneStream==s` + 置空"，只有一个调用者拿到 `mine=true`
  在临界区外 `delete s`，第二个调用者直接返回；`openStream`/
  `openDirectAudioStream` 的写指针、三个 UI 查询（audioLanes/audioLanesDirect/
  audioLaneRangeOk）的读指针统一进同一临界区。取流热路径 read()/available()
  不碰此指针，吞吐不受影响。
- `Audio.cpp`：`httpRange()` 的 drain 失败分支不再裸 `m_client->stop()`，统一
  进 `!reuseConnection` 分支做 `stop → releaseStreamClient(delete+置空+重指)`
  单一序列，消除悬空中态。

## 验收
- 静态：`git diff --check` 干净，`git diff --stat` 仅 NetStream.cpp +46/-9、
  Audio.cpp 相关 8 行、台账/ino；连接 `DirectClient` 类/pump/connect/close()
  延后删除槽逐行核对零改动。
- 编译：本机 SSH `./build.sh 16M`，REMOTE_EXIT=0，0 error，全部 warning 均为
  项目原有（无一条来自改动的 NetStream.cpp / Audio.cpp）。
- 待板端实测：刷 b584 后播坚果云 gdg.m4a 切下一集不再 Panic 重启；连接播放、
  320k 电台、国内单连接吞吐（R616 行为）均不受影响。

## 固件
b584，16M merged MD5 `1cfd2db8787779898b8fd5f66d839ef4`，
`/mnt/sdb1/esp32/bin/ats-mini_16M-b584-official-uaf-fix.merged.bin`。
内嵌版本戳以刷机后板端 `/log` 的 `fw=` 行为准。
