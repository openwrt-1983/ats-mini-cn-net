# R688 Web 控制状态区改两行：上行数据，下行名称，长文本自动折行

- 文件：`ats-mini/Web.cpp`、`ats-mini/PageDebug.h`
- 上行：`音量 43/60 ｜ 播放中 ｜ 1411kbps ｜ WAV`；下行：歌曲/电台/播客名称。
- `#radiostate` 加 pre-line 换行显示、word-break 自动折行、max-width 100%，避免窄屏横向超出。
- 未动堆/连接；未编译。
