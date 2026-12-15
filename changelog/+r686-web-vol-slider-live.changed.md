# R686 Web 调试页音量拉条拖动即时更新

- 文件：`ats-mini/PageDebug.h`
- 改动：拉条改为 `ONINPUT` 时本地立即刷新数值显示，并以 150ms 限频用 fetch POST `/debug` 下发 `vol`；松手 `ONCHANGE` 补发最终值，不再等松手整页提交才更新数字。
- 板端逻辑复用 R678 `/debug` vol 分支（pendingNetVol → 主循环 netRadioSetVolume，5s 防抖落盘），未改 Web.cpp/NetRadio.cpp。
- 未动堆/连接；未编译。
