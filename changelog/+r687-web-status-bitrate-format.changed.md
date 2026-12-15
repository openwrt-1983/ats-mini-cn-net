# R687 Web 控制状态行追加播放码率与格式

- 文件：`ats-mini/NetRadio.h`、`ats-mini/NetRadio.cpp`、`ats-mini/Web.cpp`
- 状态行追加两段（仍用 ｜ 分隔）：`｜ 1411kbps ｜ WAV`；未知显示 `--`。
- 新增 `netRadioAudioBitrate()`（Audio::getBitRate，bps）与 `netRadioAudioFormat()`（Audio::getCodecname）；状态缓冲区 160→256。
- 未动堆/连接；未编译。
