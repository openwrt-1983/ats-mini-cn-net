# R678 — Web 调试页音量大/小/静音改为长拉条

日期：2026-12-15 10:19~10:25

## 需求（阿龙）
web 控制页「音量大 / 音量小 / 静音」三个按钮改成拉条式，拉条弄长一些，静音不需要了。

## 改了什么（只动 Web UI，不碰播放/取流/限速/连接）
- `PageDebug.h`：删掉「音高大 / 静音 / 音量小」三个 SUBMIT 按钮，换成一个长 range 拉条
  `<INPUT TYPE="RANGE" NAME="vol" MIN="0" MAX="60" VALUE="{{netvol}}" STYLE="width:320px" ONCHANGE="this.form.submit()">`，
  右侧实时显示 `{{netvol}} / 60`。说明文字同步更新（拉条设定、拉到 0 即静音、松手生效）。播放/暂停/停止三按钮保留。
- `Web.cpp`：
  - 新增 `pendingNetVol`（atomic<int>，-1=无待处理）与命令码 7。
  - `webSetDebug` 解析 POST 参数 `vol=0..60`，钳位后存入 pendingNetVol 并入队命令 7，303 回调试页。
  - `webTick` 的 switch 加 case 7：取 pendingNetVol，清 `webNetMutePrev`（解除静音记忆），调 `netRadioSetVolume(v)`（菜单同款，立即生效并落盘 /netradio.cfg）。
  - `webDebugPage` 加 `netvol` 占位符 = 当前网播音量，`{{netvol}}` 两处均被 pageAppend 全量替换。

## 内存影响
内部堆(SRAM)/外部堆(PSRAM) 零新增静态分配：复用现有 `char[8]` 栈缓冲，仅多 1 个 atomic<int>（.bss，4 字节）。

## 未做（本轮阿龙未授权）
未编译、未分发固件、未动 build-tag。等阿龙明确「编译」再编。

## 附：360K 限速为何没生效（只读取证，未改限速代码）
抓 `/log` 稳态：`R588 f=45056 w=368640 rate=368640 cap=368640 con=1 ava=0`，相邻行间隔约 5 秒。
根因指向 `Audio.cpp:5083` R675 令牌桶 `if(r675Dt>1000) r675Dt=1000`——每轮最多补 1 秒令牌，
取流调用慢于 1 秒时实际速率被压到目标以下（与台账 R669 修过的「单倍 bug」同源，R675 又把 clamp 改回 1000）。
是否修、怎么修等阿龙拍板，本轮不动 Audio.cpp。
