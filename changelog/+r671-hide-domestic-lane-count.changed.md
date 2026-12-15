# R671 — 国内直连播放不再显示并发数「1」

- 日期：2026-12-14 22:51
- 阿龙指令：「播放的时候，国内显示的那个并发数 1 就不要显示啦。已经没有意义啦。」
- 改动：`ats-mini/Menu.cpp` 的 `netLaneDisplay()`（整屏 spr 与局刷 tft 共用），在 `raw>=1` 且 `direct=true`（国内直连单连接）时早退返回 `false` 并清会话锁存 —— 国内直连不再把「1」当成可显示并发数。
- 连接并发不受影响：`direct=false` 仍按保底 2 路锁存并显示（2~5）。
- 显示副作用已核对：`showLane=false` 时 `streamStripGeom()` 里 laneW/gap 按 0 算、红叉不画、图标+文字整条居中；局刷 `modeChanged` 走整条擦净重画，不留残影、不叠字。
- 未动：`audioLanes()` 统计本身、LaneStream/NetStream、R670 的 360k 固定限速、WiFi/变频/堆。内部 SRAM、外部 PSRAM 零新增分配。
- 回退：删掉 `if(direct)` 早退块即恢复原行为；或 `git revert <R671 commit>`；改前备份 `ats-mini/backup_pre_r671_hide_direct_lane_20261214_2251/Menu.cpp`。
- 状态：未编译（阿龙未说编译），固件仍 b665。
